#include "AiArtifactPreviewPane.h"
#include "AiDwgEngine.h"
#include "AiFirstRunWizard.h"
#include "AiHostBridge.h"
#include "AiIfc3dViewerWidget.h"
#include "AiSettingsDialog.h"
#include "AiStandaloneHostBridge.h"
#include "AiStandaloneMainWindow.h"
#include "AiTestFixtures.h"
#include "AiWorkspaceExplorer.h"
#include "engineering/AiStepExchange.h"

#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPdfWriter>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QSplitter>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QtTest>

#include <cmath>
#include <cstring>

namespace {

/// Isolated settings scope: tests never touch the real AiEngineer profile store.
class TestHost : public IAiHostBridge
{
public:
    AiHostAppIdentity appIdentity() const override
    {
        AiHostAppIdentity id;
        id.settingsOrg = QStringLiteral("AiCoreWorkbenchTest");
        id.settingsApp = QStringLiteral("S6_%1").arg(QCoreApplication::applicationPid());
        id.appDataSubdir = QStringLiteral("AiCoreWorkbenchTest");
        return id;
    }
};

class ScopedHost
{
public:
    explicit ScopedHost(IAiHostBridge *host)
        : m_prev(AiHostRegistry::hasCustomHost() ? AiHostRegistry::host() : nullptr)
    {
        AiHostRegistry::setHost(host);
    }
    ~ScopedHost() { AiHostRegistry::setHost(m_prev); }

private:
    IAiHostBridge *m_prev;
};

QSettings testSettings()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    return QSettings(id.settingsOrg, id.settingsApp);
}

/// Minimal Ollama look-alike: /api/tags and OpenAI-compatible /v1/chat/completions.
class MockOllama : public QTcpServer
{
public:
    QStringList requests;
    int chatStatus = 200;

    QString root() const { return QStringLiteral("http://127.0.0.1:%1").arg(serverPort()); }
    void start()
    {
        QVERIFY(listen(QHostAddress::LocalHost, 0));
        connect(this, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, s, [this, s]() { onData(s); });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
    }

private:
    void onData(QTcpSocket *s)
    {
        QByteArray buf = s->property("buf").toByteArray() + s->readAll();
        s->setProperty("buf", buf);
        const int headEnd = buf.indexOf("\r\n\r\n");
        if (headEnd < 0) return;
        int length = 0;
        for (const QByteArray &line : buf.left(headEnd).split('\n')) {
            if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
        }
        if (buf.size() < headEnd + 4 + length) return;
        const QString path = QString::fromLatin1(buf.left(buf.indexOf("\r\n"))).section(QLatin1Char(' '), 1, 1);
        requests << path;
        int status = 404;
        QByteArray body = "{}";
        if (path == QLatin1String("/api/tags")) {
            status = 200;
            body = R"({"models":[{"name":"qwen3:8b"},{"name":"llama3.2:3b"}]})";
        } else if (path == QLatin1String("/v1/chat/completions")) {
            status = chatStatus;
            body = R"({"id":"1","object":"chat.completion","choices":[{"index":0,"finish_reason":"stop",)"
                   R"("message":{"role":"assistant","content":"OK"}}],"usage":{"total_tokens":3}})";
        }
        s->write("HTTP/1.1 " + QByteArray::number(status) + " X\r\nContent-Type: application/json\r\nContent-Length: "
                 + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        s->disconnectFromHost();
    }
};

bool writePdf(const QString &path, const QStringList &pageTexts)
{
    QPdfWriter w(path);
    w.setPageSize(QPageSize(QPageSize::A4));
    w.setResolution(100);
    QPainter p;
    if (!p.begin(&w)) return false;
    for (int i = 0; i < pageTexts.size(); ++i) {
        if (i) w.newPage();
        p.setFont(QFont(QStringLiteral("DejaVu Sans"), 20));
        p.drawText(QRect(60, 80, 600, 60), Qt::AlignLeft, pageTexts.at(i));
        p.fillRect(QRect(60, 700, 200, 100), Qt::black);
    }
    return p.end();
}

bool writeFile(const QString &path, const QByteArray &data)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

struct Box
{
    double x0, y0, z0, x1, y1, z1;

    QList<AiVec3d> corners() const
    {
        return {{x0, y0, z0}, {x1, y0, z0}, {x1, y1, z0}, {x0, y1, z0},
                {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}};
    }
    static QList<QList<int>> quads()
    {
        return {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4}, {3, 7, 6, 2}, {0, 4, 7, 3}, {1, 2, 6, 5}};
    }
    QByteArray obj(int &vertexCount, bool relative = false) const
    {
        QByteArray out;
        const QList<AiVec3d> c = corners();
        for (const AiVec3d &p : c) {
            out += "v " + QByteArray::number(p.x) + ' ' + QByteArray::number(p.y) + ' ' + QByteArray::number(p.z) + '\n';
        }
        for (const QList<int> &q : quads()) {
            out += 'f';
            for (int i : q) out += ' ' + QByteArray::number(relative ? i - 8 : vertexCount + i + 1) + "//1";
            out += '\n';
        }
        vertexCount += 8;
        return out;
    }
    QList<QList<AiVec3d>> triangles() const
    {
        QList<QList<AiVec3d>> out;
        const QList<AiVec3d> c = corners();
        for (const QList<int> &q : quads()) {
            out << QList<AiVec3d>{c.at(q.at(0)), c.at(q.at(1)), c.at(q.at(2))}
                << QList<AiVec3d>{c.at(q.at(0)), c.at(q.at(2)), c.at(q.at(3))};
        }
        return out;
    }
};

QByteArray binaryStl(const QList<Box> &boxes)
{
    QByteArray body;
    quint32 n = 0;
    auto put32 = [](QByteArray &to, quint32 v) {
        for (int i = 0; i < 4; ++i) to += char((v >> (8 * i)) & 0xff);
    };
    auto putF = [&](double d) {
        const float f = float(d);
        quint32 bits = 0;
        std::memcpy(&bits, &f, 4);
        put32(body, bits);
    };
    for (const Box &b : boxes) {
        for (const QList<AiVec3d> &t : b.triangles()) {
            for (int i = 0; i < 3; ++i) putF(0.0); // exporters often leave the normal empty
            for (const AiVec3d &v : t) { putF(v.x); putF(v.y); putF(v.z); }
            body += QByteArray(2, '\0');
            ++n;
        }
    }
    QByteArray head = QByteArray("solid but binary").leftJustified(80, ' ');
    put32(head, n);
    return head + body;
}

QByteArray asciiStl(const QByteArray &name, const Box &b)
{
    QByteArray out = "solid " + name + "\n";
    for (const QList<AiVec3d> &t : b.triangles()) {
        out += " facet normal 0 0 0\n  outer loop\n";
        for (const AiVec3d &v : t) {
            out += "   vertex " + QByteArray::number(v.x) + ' ' + QByteArray::number(v.y) + ' ' + QByteArray::number(v.z) + '\n';
        }
        out += "  endloop\n endfacet\n";
    }
    return out + "endsolid " + name + "\n";
}

/// Minimal IFC4 (metres): a beam 6.0 x 0.3 x 0.5 m and round pipes along +Y.
struct TestPipe { QByteArray name; double x, z, radius; double y0 = -1.0; };
QByteArray ifcBeamAndPipes(const QList<TestPipe> &pipes)
{
    QByteArray d = "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION((''),'2;1');\nFILE_NAME('t','',(''),(''),'','','');\n"
                   "FILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n"
                   "#1=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n#2=IFCUNITASSIGNMENT((#1));\n"
                   "#3=IFCCARTESIANPOINT((0.,0.,0.));\n#4=IFCAXIS2PLACEMENT3D(#3,$,$);\n"
                   "#5=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-05,#4,$);\n"
                   "#6=IFCPROJECT('0000000000000000000001',$,'P',$,$,$,$,(#5),#2);\n"
                   "#7=IFCLOCALPLACEMENT($,#4);\n"
                   "#8=IFCBUILDINGSTOREY('0000000000000000000002',$,'L1',$,$,#7,$,'L1',.ELEMENT.,0.);\n"
                   "#9=IFCDIRECTION((0.,0.,1.));\n"
                   "#10=IFCCARTESIANPOINT((3.,0.));\n#11=IFCAXIS2PLACEMENT2D(#10,$);\n"
                   "#12=IFCRECTANGLEPROFILEDEF(.AREA.,$,#11,6.,0.3);\n"
                   "#13=IFCCARTESIANPOINT((0.,0.,2.5));\n#14=IFCAXIS2PLACEMENT3D(#13,$,$);\n"
                   "#15=IFCEXTRUDEDAREASOLID(#12,#14,#9,0.5);\n"
                   "#16=IFCSHAPEREPRESENTATION(#5,'Body','SweptSolid',(#15));\n"
                   "#17=IFCPRODUCTDEFINITIONSHAPE($,$,(#16));\n"
                   "#18=IFCBEAM('0000000000000000000003',$,'Beam-1',$,$,#7,#17,$,$);\n"
                   "#19=IFCDIRECTION((0.,1.,0.));\n#20=IFCDIRECTION((1.,0.,0.));\n"
                   "#21=IFCCARTESIANPOINT((0.,0.));\n#22=IFCAXIS2PLACEMENT2D(#21,$);\n";
    int id = 30;
    QByteArray contained = "#18";
    auto num = [](double v) { return QByteArray::number(v, 'f', 4); };
    for (int i = 0; i < pipes.size(); ++i) {
        const TestPipe &p = pipes.at(i);
        const auto r = [&](int k) { return '#' + QByteArray::number(id + k); };
        d += r(0) + "=IFCCIRCLEPROFILEDEF(.AREA.,$,#22," + num(p.radius) + ");\n";
        d += r(1) + "=IFCCARTESIANPOINT((" + num(p.x) + ',' + num(p.y0) + ',' + num(p.z) + "));\n";
        d += r(2) + "=IFCAXIS2PLACEMENT3D(" + r(1) + ",#19,#20);\n";
        d += r(3) + "=IFCEXTRUDEDAREASOLID(" + r(0) + ',' + r(2) + ",#9,2.);\n";
        d += r(4) + "=IFCSHAPEREPRESENTATION(#5,'Body','SweptSolid',(" + r(3) + "));\n";
        d += r(5) + "=IFCPRODUCTDEFINITIONSHAPE($,$,(" + r(4) + "));\n";
        d += r(6) + "=IFCFLOWSEGMENT('00000000000000000001" + QByteArray::number(10 + i) + "',$,'" + p.name + "',$,$,#7," + r(5) + ",$);\n";
        contained += ',' + r(6);
        id += 10;
    }
    d += "#900=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000009',$,$,$,(" + contained + "),#8);\n";
    return d + "ENDSEC;\nEND-ISO-10303-21;\n";
}

int countNear(const QImage &img, const QColor &c, int tol)
{
    int n = 0;
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            const QRgb p = img.pixel(x, y);
            if (qAbs(qRed(p) - c.red()) <= tol && qAbs(qGreen(p) - c.green()) <= tol && qAbs(qBlue(p) - c.blue()) <= tol) ++n;
        }
    }
    return n;
}

bool buildDwg(const QString &path, double circleX, QString *err)
{
    const QJsonObject r = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), path},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{"type", "line"}, {"start", QJsonArray{0, 0}}, {"end", QJsonArray{4000, 0}}, {"layer", "AXIS"}},
            QJsonObject{{"type", "line"}, {"start", QJsonArray{0, 3000}}, {"end", QJsonArray{4000, 3000}}, {"layer", "AXIS"}},
            QJsonObject{{"type", "circle"}, {"center", QJsonArray{circleX, 1500}}, {"radius", 300}, {"layer", "HOLES"}}}}});
    if (!r.value(QStringLiteral("ok")).toBool()) *err = QString::fromUtf8(QJsonDocument(r).toJson());
    return r.value(QStringLiteral("ok")).toBool();
}

bool replaceFile(const QString &from, const QString &to)
{
    return (!QFile::exists(to) || QFile::remove(to)) && QFile::copy(from, to);
}

bool isMostlyBlank(const QImage &img)
{
    const QImage g = img.convertToFormat(QImage::Format_RGB32);
    const QRgb first = g.pixel(0, 0);
    for (int y = 0; y < g.height(); y += 2) {
        for (int x = 0; x < g.width(); x += 2) {
            if (qAbs(qGray(g.pixel(x, y)) - qGray(first)) > 60) return false;
        }
    }
    return true;
}

} // namespace

class tst_AiWorkbenchUi : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void testS601WizardNeverBlocksAutomation();
    void testS601WizardFindsOllamaAndTestsConnection();
    void testS601WizardPersistsProfileStandardAndFolder();
    void testS601DemoProjectCopyKeepsExistingWork();
    void testS602PaneIsLazyAndKeepsSplitterOrder();
    void testS602PdfLiveReloadPagesAndRegion();
    void testS602DwgLiveReloadLayoutsAndRegion();
    void testS602OfficeAndMarkdownPreview();
    void testS602FollowsSessionArtifacts();
    void testS603MeshImportObjStlJson();
    void testS603MeshImportRejectsDamagedFiles();
    void testS603ComponentTreeSoloAndDimensions();
    void testS603SectionPlaneAxesAndInversion();
    void testS603MeasureThreeD();
    void testS603ClashPipeThroughBeam();
    void testS603PreviewPaneStlLiveReload();

private:
    TestHost m_host;
};

void tst_AiWorkbenchUi::initTestCase()
{
    AiHostRegistry::setHost(&m_host);
    testSettings().clear();
}

void tst_AiWorkbenchUi::cleanupTestCase()
{
    testSettings().clear();
    AiHostRegistry::setHost(nullptr);
    AiDwgEngine::shutdownServer();
}

void tst_AiWorkbenchUi::testS601WizardNeverBlocksAutomation()
{
    QVERIFY(!AiFirstRunWizard::hasSavedProviderProfile());
    // offscreen platform: never pops up even with empty settings
    QVERIFY(!AiFirstRunWizard::shouldAutoShow());
    qputenv("AICORE_SKIP_FIRST_RUN", "1");
    QVERIFY(!AiFirstRunWizard::shouldAutoShow());
    qunsetenv("AICORE_SKIP_FIRST_RUN");

    ScopedHost host(&AiStandaloneHostBridge::instance());
    AiStandaloneMainWindow win;
    win.show();
    QTest::qWait(600);
    QVERIFY(!win.findChild<AiFirstRunWizard *>());
    QVERIFY(!QApplication::activeModalWidget());

    auto *act = win.findChild<QAction *>(QStringLiteral("aiActionFirstRunWizard"));
    QVERIFY(act);
    act->trigger(); // must return immediately: show(), not exec()
    auto *wiz = win.findChild<AiFirstRunWizard *>();
    QVERIFY(wiz && wiz->isVisible() && !wiz->isModal());
    QCOMPARE(wiz->currentStep(), int(AiFirstRunWizard::StepDiagnostics));
}

void tst_AiWorkbenchUi::testS601WizardFindsOllamaAndTestsConnection()
{
    MockOllama server;
    server.start();
    AiFirstRunWizard wiz;
    wiz.setLocalEndpoints(server.root(), QStringLiteral("http://127.0.0.1:1")); // LM Studio is down

    QSignalSpy probed(&wiz, &AiFirstRunWizard::localServerProbed);
    QSignalSpy cad(&wiz, &AiFirstRunWizard::cadDiagnosticsFinished);
    wiz.startDiagnostics();
    QTRY_COMPARE_WITH_TIMEOUT(probed.count(), 2, 10000);
    for (const QList<QVariant> &sig : probed) {
        const bool ollama = sig.at(0).toString() == QLatin1String("ollama");
        QCOMPARE(sig.at(1).toBool(), ollama);
        QCOMPARE(sig.at(2).toStringList().size(), ollama ? 2 : 0);
    }
    QTRY_COMPARE_WITH_TIMEOUT(cad.count(), 1, 30000);
    QVERIFY2(cad.at(0).at(0).toBool(), qPrintable(cad.at(0).at(1).toString()));

    QVERIFY(wiz.selectCandidate(QStringLiteral("ollama_local")));
    QCOMPARE(wiz.selectedProfile().model, QStringLiteral("qwen3:8b"));
    QCOMPARE(wiz.selectedProfile().baseUrl, server.root() + QStringLiteral("/v1"));

    QSignalSpy tested(&wiz, &AiFirstRunWizard::connectionTested);
    wiz.testSelectedConnection();
    QTRY_COMPARE_WITH_TIMEOUT(tested.count(), 1, 20000);
    QVERIFY2(tested.at(0).at(0).toBool(), qPrintable(tested.at(0).at(1).toString()));
    QVERIFY(server.requests.contains(QStringLiteral("/v1/chat/completions")));

    // A failing server is reported as a failure, not as success
    server.chatStatus = 400;
    wiz.testSelectedConnection();
    QTRY_COMPARE_WITH_TIMEOUT(tested.count(), 2, 20000);
    QVERIFY(!tested.at(1).at(0).toBool());

    // Cloud provider without a key fails locally, without any request
    const int before = server.requests.size();
    QVERIFY(wiz.selectCandidate(QStringLiteral("openai")));
    wiz.testSelectedConnection();
    QCOMPARE(tested.count(), 3);
    QVERIFY(!tested.at(2).at(0).toBool());
    QCOMPARE(server.requests.size(), before);
}

void tst_AiWorkbenchUi::testS601WizardPersistsProfileStandardAndFolder()
{
    testSettings().clear();
    QTemporaryDir dir;
    AiFirstRunWizard wiz;
    wiz.setStandardsProfile(QStringLiteral("ISO_5457"));
    QSignalSpy applied(&wiz, &AiFirstRunWizard::settingsApplied);
    QString err;

    wiz.setWorkspaceFolder(dir.filePath(QStringLiteral("missing")));
    QVERIFY(!wiz.applyAndFinish(&err));
    QVERIFY(!err.isEmpty());
    QCOMPARE(applied.count(), 0);

    // A cloud provider without a key must not become a broken active profile
    QVERIFY(wiz.selectCandidate(QStringLiteral("openai")));
    wiz.setWorkspaceFolder(dir.path());
    QVERIFY(wiz.applyAndFinish(&err));
    QVERIFY(!AiFirstRunWizard::hasSavedProviderProfile());
    QCOMPARE(AiFirstRunWizard::savedStandardsProfile(), QStringLiteral("ISO_5457"));
    QCOMPARE(applied.at(0).at(0).toString(), QDir::cleanPath(dir.path()));

    QVERIFY(wiz.selectCandidate(QStringLiteral("ollama_local")));
    QVERIFY(wiz.applyAndFinish(&err));
    QVERIFY(wiz.applyAndFinish(&err)); // repeated run updates the profile instead of duplicating it
    QSettings st(m_host.appIdentity().settingsOrg, m_host.appIdentity().settingsApp);
    int active = -1, helper = -1;
    const auto profiles = AiSettingsDialog::loadProfilesFromSettings(st, active, helper);
    QCOMPARE(profiles.size(), 1);
    QCOMPARE(active, 0);
    QCOMPARE(profiles.at(0).provider, AiProviderType::Ollama);
}

void tst_AiWorkbenchUi::testS601DemoProjectCopyKeepsExistingWork()
{
    QTemporaryDir src, dst;
    QVERIFY(QDir(src.path()).mkpath(QStringLiteral("00_Brief")));
    QFile f(src.filePath(QStringLiteral("00_Brief/a.md")));
    QVERIFY(f.open(QIODevice::WriteOnly) && f.write("demo") == 4);
    f.close();

    QString err;
    const QString first = AiFirstRunWizard::copyDemoProject(src.path(), dst.path(), &err);
    QVERIFY2(!first.isEmpty(), qPrintable(err));
    QFile edited(first + QStringLiteral("/00_Brief/a.md"));
    QVERIFY(edited.open(QIODevice::WriteOnly) && edited.write("user") == 4);
    edited.close();

    const QString second = AiFirstRunWizard::copyDemoProject(src.path(), dst.path(), &err);
    QVERIFY(!second.isEmpty() && second != first);
    QVERIFY(edited.open(QIODevice::ReadOnly));
    QCOMPARE(edited.readAll(), QByteArray("user"));
    QVERIFY(AiFirstRunWizard::copyDemoProject(QString(), dst.path(), &err).isEmpty());
}

void tst_AiWorkbenchUi::testS602PaneIsLazyAndKeepsSplitterOrder()
{
    QTemporaryDir dir;
    const QString pdf = dir.filePath(QStringLiteral("a.pdf"));
    QVERIFY(writePdf(pdf, {QStringLiteral("One")}));

    ScopedHost host(&AiStandaloneHostBridge::instance());
    AiStandaloneMainWindow win;
    win.show();
    QCOMPARE(win.centralSplitter()->count(), 2);
    QVERIFY(!win.previewPane());

    win.previewFile(pdf);
    QCOMPARE(win.centralSplitter()->count(), 3);
    QCOMPARE(win.centralSplitter()->widget(0), static_cast<QWidget *>(win.workspaceExplorer()));
    QCOMPARE(win.centralSplitter()->widget(2), static_cast<QWidget *>(win.previewPane()));
    QVERIFY(win.previewPane()->isVisible());
    auto *act = win.findChild<QAction *>(QStringLiteral("aiActionTogglePreview"));
    QVERIFY(act && act->isChecked());
    act->trigger();
    QVERIFY(!win.previewPane()->isVisible());
    act->trigger();
    QVERIFY(win.previewPane()->isVisible());
}

void tst_AiWorkbenchUi::testS602PdfLiveReloadPagesAndRegion()
{
    QTemporaryDir dir;
    const QString pdf = dir.filePath(QStringLiteral("Лист.pdf"));
    QVERIFY(writePdf(pdf, {QStringLiteral("ALPHA101"), QStringLiteral("BETA202")}));

    AiArtifactPreviewPane pane;
    pane.resize(700, 800);
    QSignalSpy loaded(&pane, &AiArtifactPreviewPane::previewLoaded);
    pane.showFile(pdf);
    QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
    QVERIFY(loaded.at(0).at(1).toBool());
    QCOMPARE(pane.pageCount(), 2);
    QVERIFY(pane.updatedBadgeText().isEmpty());
    const QImage first = pane.previewImage();
    QVERIFY(!isMostlyBlank(first));

    // Region around the title: PNG crop + page binding + text
    QSignalSpy region(&pane, &AiArtifactPreviewPane::regionReady);
    QSignalSpy prompt(&pane, &AiArtifactPreviewPane::promptRequested);
    const QRectF top(0, 0, first.width(), first.height() * 0.3);
    pane.sendRegionToAgent(top, QStringLiteral("Исправь заголовок"));
    QTRY_COMPARE_WITH_TIMEOUT(region.count(), 1, 20000);
    const auto r = region.at(0).at(0).value<AiPreviewRegion>();
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY(r.contextText.startsWith(QStringLiteral("[ стр. 1, rect=[0.0,0.0,")));
    QVERIFY2(r.contextText.contains(QStringLiteral("ALPHA101")), qPrintable(r.contextText));
    const QImage crop(r.pngPath);
    QVERIFY(crop.width() > 600 && !isMostlyBlank(crop));
    QCOMPARE(prompt.count(), 1);
    QCOMPARE(prompt.at(0).at(0).toStringList(), QStringList({r.pngPath, pane.currentFilePath()}));
    QVERIFY(prompt.at(0).at(1).toString().startsWith(QStringLiteral("Исправь заголовок")));
    QFile::remove(r.pngPath);

    pane.captureRegion(QRectF(-50, -50, 10, 10)); // outside the page
    QTRY_COMPARE_WITH_TIMEOUT(region.count(), 2, 5000);
    QVERIFY(!region.at(1).at(0).value<AiPreviewRegion>().ok);

    pane.setCurrentPage(2);
    QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 15000);
    QCOMPARE(pane.currentPage(), 2);

    // The agent rewrites the file: the pane reloads by itself and clamps the page
    QTest::qWait(50);
    QVERIFY(writePdf(pdf, {QStringLiteral("GAMMA303 revised")}));
    QTRY_VERIFY_WITH_TIMEOUT(loaded.count() >= 3 && pane.pageCount() == 1, 15000);
    QCOMPARE(pane.currentPage(), 1);
    QVERIFY(pane.updatedBadgeText().startsWith(QStringLiteral("Обновлено ")));
    QVERIFY(pane.previewImage() != first);
}

void tst_AiWorkbenchUi::testS602DwgLiveReloadLayoutsAndRegion()
{
    QTemporaryDir dir;
    QString err;
    const QString dwg = dir.filePath(QStringLiteral("plan.dwg"));
    const QString next = dir.filePath(QStringLiteral("next.tmp.dwg"));
    QVERIFY2(buildDwg(dwg, 1000, &err), qPrintable(err));
    QVERIFY2(buildDwg(next, 3000, &err), qPrintable(err));

    AiArtifactPreviewPane pane;
    pane.resize(800, 600);
    QSignalSpy loaded(&pane, &AiArtifactPreviewPane::previewLoaded);
    pane.showFile(dwg);
    QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 60000);
    QVERIFY(loaded.at(0).at(1).toBool());
    QVERIFY(!pane.layoutNames().isEmpty());
    const QImage before = pane.previewImage();
    QVERIFY(!isMostlyBlank(before));

    QSignalSpy region(&pane, &AiArtifactPreviewPane::regionReady);
    pane.captureRegion(QRectF(before.rect()));
    QTRY_COMPARE_WITH_TIMEOUT(region.count(), 1, 60000);
    const auto r = region.at(0).at(0).value<AiPreviewRegion>();
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY2(r.contextText.contains(QStringLiteral("CIRCLE")) && r.contextText.contains(QStringLiteral("HOLES")),
             qPrintable(r.contextText));
    QVERIFY(r.contextText.contains(QStringLiteral("bbox=[")));
    QVERIFY(!isMostlyBlank(QImage(r.pngPath)));
    QFile::remove(r.pngPath);

    // Replace the file the way atomic savers do (remove + new file)
    QVERIFY(replaceFile(next, dwg));
    QTRY_VERIFY_WITH_TIMEOUT(loaded.count() >= 2, 60000);
    QVERIFY(loaded.last().at(1).toBool());
    QVERIFY(!pane.updatedBadgeText().isEmpty());
    QVERIFY(pane.previewImage() != before);
}

void tst_AiWorkbenchUi::testS602OfficeAndMarkdownPreview()
{
    QTemporaryDir dir;
    QString err;
    const QString xlsx = dir.filePath(QStringLiteral("spec.xlsx"));
    const QString docx = dir.filePath(QStringLiteral("note.docx"));
    const QString md = dir.filePath(QStringLiteral("readme.md"));
    auto sheet = [&](const QString &value) {
        return AiTestFixtures::buildXlsxSheet(xlsx, QStringLiteral("Лист1"), QJsonArray{QStringLiteral("Марка")},
                                              QJsonArray{QJsonValue(QJsonArray{value})}, &err);
    };
    QVERIFY2(sheet(QStringLiteral("Балка Б-1")), qPrintable(err));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(docx, QStringLiteral("Записка"), QJsonArray{
        QJsonObject{{"type", "paragraph"}, {"text", "Расход 125 <м3>"}}}, &err), qPrintable(err));
    {
        QFile f(md);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("# Title\n\nBody text\n");
    }

    AiArtifactPreviewPane pane;
    QSignalSpy loaded(&pane, &AiArtifactPreviewPane::previewLoaded);
    pane.showFile(xlsx);
    QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 20000);
    QVERIFY2(pane.previewText().contains(QStringLiteral("Балка Б-1")), qPrintable(pane.previewText()));
    QTest::qWait(50);
    QVERIFY(sheet(QStringLiteral("Балка Б-27")));
    QTRY_VERIFY_WITH_TIMEOUT(pane.previewText().contains(QStringLiteral("Балка Б-27")), 20000);

    pane.showFile(docx);
    QTRY_VERIFY_WITH_TIMEOUT(pane.previewText().contains(QStringLiteral("Расход 125 <м3>")), 20000);
    pane.showFile(md);
    QTRY_VERIFY_WITH_TIMEOUT(pane.previewText().contains(QStringLiteral("Body text")), 20000);

    // Broken file: honest error after bounded retries
    const QString broken = dir.filePath(QStringLiteral("broken.pdf"));
    QFile b(broken);
    QVERIFY(b.open(QIODevice::WriteOnly) && b.write("not a pdf") > 0);
    b.close();
    loaded.clear();
    pane.showFile(broken);
    QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
    QVERIFY(!loaded.at(0).at(1).toBool());
}

void tst_AiWorkbenchUi::testS602FollowsSessionArtifacts()
{
    QTemporaryDir dir;
    auto write = [&](const QString &name, const QByteArray &text) {
        QFile f(dir.filePath(name));
        return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
    };
    QVERIFY(write(QStringLiteral("a.md"), "first"));
    QVERIFY(write(QStringLiteral("b.md"), "second"));
    const QString a = dir.filePath(QStringLiteral("a.md"));
    const QString b = dir.filePath(QStringLiteral("b.md"));

    AiArtifactPreviewPane pane;
    QCOMPARE(pane.setSessionFiles({{a, QString()}}), QDir::cleanPath(a));
    QTRY_VERIFY_WITH_TIMEOUT(pane.previewText().contains(QStringLiteral("first")), 10000);
    QVERIFY(pane.setSessionFiles({{a, QString()}}).isEmpty()); // unchanged: no jump
    QCOMPARE(pane.setSessionFiles({{a, QString()}, {b, QString()}}), QDir::cleanPath(b));
    QTRY_VERIFY_WITH_TIMEOUT(pane.previewText().contains(QStringLiteral("second")), 10000);

    QVERIFY(write(QStringLiteral("a.md"), "first revised")); // background edit of another artifact
    QTRY_VERIFY_WITH_TIMEOUT(pane.previewText().contains(QStringLiteral("first revised")), 10000);
    QCOMPARE(pane.currentFilePath(), QDir::cleanPath(a));
}

void tst_AiWorkbenchUi::testS603MeshImportObjStlJson()
{
    QTemporaryDir dir;
    QString err;
    AiIfc3dScene scene;

    // OBJ: object with two groups, materials, relative indices, concave polygon
    int n = 0;
    QByteArray obj = "# units: cm\nmtllib parts.mtl\no Assembly\ng Plate\nusemtl steel\n";
    obj += Box{0, 0, 0, 20, 10, 2}.obj(n);
    obj += "g Pin\nusemtl brass\n" + Box{5, 5, 2, 6, 6, 8}.obj(n, true);
    obj += "o Bracket\nv 0 0 20\nv 4 0 20\nv 4 1 20\nv 1 1 20\nv 1 4 20\nv 0 4 20\nf -6 -5 -4 -3 -2 -1\n";
    QVERIFY(writeFile(dir.filePath("parts.mtl"), "newmtl steel\nKd 0.2 0.4 0.6\nnewmtl brass\nKd 1 0.5 0\n"));
    const QString objPath = dir.filePath(QStringLiteral("узел.obj"));
    QVERIFY(writeFile(objPath, obj));
    QVERIFY2(scene.loadModelFile(objPath, &err), qPrintable(err));
    QVERIFY(scene.isMeshModel());
    QCOMPARE(scene.sourceKind(), AiIfc3dScene::SourceKind::Obj);
    QCOMPARE(scene.meshUnit(), QStringLiteral("cm"));
    QVERIFY(!scene.meshUnitAssumed());
    QCOMPARE(scene.elementCount(), 3);
    const AiIfc3dElementSummary plate = scene.elements().at(0);
    QCOMPARE(plate.name, QStringLiteral("Plate"));
    QCOMPARE(plate.parentName, QStringLiteral("Assembly"));
    QVERIFY(qAbs(plate.worldBounds.max.x - 0.2) < 1e-9 && qAbs(plate.worldBounds.max.z - 0.02) < 1e-9);
    QCOMPARE(plate.faceColors.first(), QColor::fromRgbF(0.2f, 0.4f, 0.6f));
    QCOMPARE(plate.properties.value(QStringLiteral("Объём, см³")), QStringLiteral("400.000"));
    QCOMPARE(scene.elements().at(1).faceColors.first(), QColor::fromRgbF(1.0f, 0.5f, 0.0f));
    double area = 0.0; // the L-shaped face must not be filled across its notch: 4 + 3 cm2
    for (const AiFace3d &f : scene.elements().at(2).surfaceFaces) {
        for (int k = 1; k + 1 < f.vertices.size(); ++k) {
            const AiVec3d a = f.vertices.at(0), b = f.vertices.at(k), c = f.vertices.at(k + 1);
            area += 0.5 * qAbs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x));
        }
    }
    QVERIFY2(qAbs(area - 7e-4) < 1e-9, qPrintable(QString::number(area)));

    // Binary STL whose header says "solid": two separate bodies, millimetres by convention
    const QString stl = dir.filePath(QStringLiteral("b.stl"));
    QVERIFY(writeFile(stl, binaryStl({Box{0, 0, 0, 100, 50, 10}, Box{200, 0, 0, 230, 30, 30}})));
    QVERIFY2(scene.loadModelFile(stl, &err), qPrintable(err));
    QCOMPARE(scene.elementCount(), 2);
    QVERIFY(scene.meshUnitAssumed());
    QVERIFY(qAbs(scene.bounds().max.x - 0.23) < 1e-6);
    QCOMPARE(scene.elements().at(0).properties.value(QStringLiteral("Замкнутое тело")), QStringLiteral("да"));

    // ASCII STL with named solids, unit forced by the user
    QVERIFY(writeFile(stl, asciiStl("Housing", Box{0, 0, 0, 1, 1, 1}) + asciiStl("Shaft", Box{2, 0, 0, 5, 1, 1})));
    scene.setMeshUnitOverride(QStringLiteral("m"));
    QVERIFY2(scene.loadModelFile(stl, &err), qPrintable(err));
    QCOMPARE(scene.elementCount(), 2);
    QCOMPARE(scene.elements().at(1).name, QStringLiteral("Shaft"));
    QVERIFY(qAbs(scene.bounds().max.x - 5.0) < 1e-9);
    scene.setMeshUnitOverride(QString());

    // JSON assembly: raw mesh next to a parametric body
    const QString json = dir.filePath(QStringLiteral("asm.json"));
    QVERIFY(writeFile(json, R"({"parts":[{"name":"Tri","color":"#ff0000","vertices":[[0,0,0],[100,0,0],[0,100,0]],"faces":[[0,1,2]]},)"
                            R"({"name":"Boss","type":"cylinder","radius":10,"height":40}]})"));
    QVERIFY(AiIfc3dScene::isMeshJsonFile(json));
    QVERIFY2(scene.loadModelFile(json, &err), qPrintable(err));
    QCOMPARE(scene.elementCount(), 2);
    QCOMPARE(scene.elements().at(0).faceColors.first(), QColor(255, 0, 0));
    const AiAabb3d boss = scene.elements().at(1).worldBounds;
    QVERIFY(qAbs(boss.max.z - boss.min.z - 0.04) < 1e-6);

    // Native ISO-10303-21 STEP AP214 assembly (Stream 3 AiStepExchange -> Stream 6 3D Viewer & Preview Pane)
    AiParametric3dModel stepAsm;
    QVERIFY2(AiParametric3dEngine::buildFromJson(
        QJsonObject{{QStringLiteral("parts"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("Flange")},
                        {QStringLiteral("type"), QStringLiteral("cylinder")},
                        {QStringLiteral("radius"), 40.0},
                        {QStringLiteral("height"), 12.0},
                        {QStringLiteral("color"), QStringLiteral("#2563eb")}}}}},
        stepAsm, &err), qPrintable(err));
    const QString stepPath = dir.filePath(QStringLiteral("flange_ap214.step"));
    QVERIFY2(AiStepExchange::exportStepAp214(stepAsm, stepPath, &err), qPrintable(err));
    QCOMPARE(AiArtifactPreviewPane::kindForFile(stepPath), AiArtifactPreviewPane::Kind::Model3d);
    QVERIFY2(scene.loadModelFile(stepPath, &err), qPrintable(err));
    QCOMPARE(scene.sourceKind(), AiIfc3dScene::SourceKind::Step);
    QVERIFY(!scene.meshUnitAssumed());
    QCOMPARE(scene.elementCount(), 1);
    QVERIFY(qAbs(scene.bounds().max.z - scene.bounds().min.z - 0.012) < 1e-5);

    const QString twin = dir.filePath(QStringLiteral("project_twin.json"));
    QVERIFY(writeFile(twin, R"({"schema_version":"1.0","levels":[],"walls":[]})"));
    QVERIFY(!AiIfc3dScene::isMeshJsonFile(twin));
    QCOMPARE(AiArtifactPreviewPane::kindForFile(twin), AiArtifactPreviewPane::Kind::Unsupported);
    QCOMPARE(AiArtifactPreviewPane::kindForFile(json), AiArtifactPreviewPane::Kind::Model3d);
}

void tst_AiWorkbenchUi::testS603MeshImportRejectsDamagedFiles()
{
    QTemporaryDir dir;
    QString err;
    AiIfc3dScene scene;
    const QString good = dir.filePath(QStringLiteral("good.stl"));
    QVERIFY(writeFile(good, binaryStl({Box{0, 0, 0, 10, 10, 10}})));
    QVERIFY(scene.loadModelFile(good, &err));

    const QByteArray whole = binaryStl({Box{0, 0, 0, 10, 10, 10}}).replace("solid but binary", "Exported by CAD ");
    const QList<QPair<QString, QByteArray>> bad = {
        {QStringLiteral("cut.stl"), whole.left(whole.size() - 70)},
        {QStringLiteral("cut_ascii.stl"), asciiStl("A", Box{0, 0, 0, 1, 1, 1}).left(150)},
        {QStringLiteral("text.stl"), "hello"},
        {QStringLiteral("index.obj"), "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 9\n"},
        {QStringLiteral("nan.obj"), "v 0 0 nan\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"},
        {QStringLiteral("empty.obj"), "# nothing\n"},
        {QStringLiteral("data.json"), "{\"a\":1}"},
        {QStringLiteral("model.step"), "ISO-10303-21;"},
        {QStringLiteral("unsupported.brep"), "BREP"}};
    for (const auto &c : bad) {
        const QString path = dir.filePath(c.first);
        QVERIFY(writeFile(path, c.second));
        err.clear();
        QVERIFY2(!scene.loadModelFile(path, &err), qPrintable(c.first));
        QVERIFY2(!err.isEmpty(), qPrintable(c.first));
        QCOMPARE(scene.elementCount(), 1); // the model on screen survives a bad file
        QVERIFY(scene.filePath().endsWith(QStringLiteral("good.stl")));
    }
    QVERIFY(!scene.loadModelFile(dir.filePath(QStringLiteral("missing.obj")), &err));
}

void tst_AiWorkbenchUi::testS603ComponentTreeSoloAndDimensions()
{
    QTemporaryDir dir;
    int n = 0;
    QByteArray obj = "o Frame\ng Left\n" + Box{0, 0, 0, 20, 100, 200}.obj(n);
    obj += "g Right\n" + Box{180, 0, 0, 200, 100, 200}.obj(n);
    obj += "o Cover\n" + Box{0, 0, 200, 200, 100, 212.5}.obj(n);
    const QString path = dir.filePath(QStringLiteral("frame.obj"));
    QVERIFY(writeFile(path, obj));

    AiIfc3dViewerWidget viewer;
    viewer.resize(1000, 640);
    viewer.show();
    QString err;
    QVERIFY2(viewer.loadModelFile(path, &err), qPrintable(err));
    auto *tree = viewer.findChild<QTreeWidget *>(QStringLiteral("aiIfcComponentTree"));
    auto *storeys = viewer.findChild<QGroupBox *>(QStringLiteral("aiIfcStoreysBox"));
    QVERIFY(tree && storeys);
    QVERIFY(tree->isVisible() && !storeys->isVisible());
    QCOMPARE(tree->topLevelItemCount(), 2);
    QTreeWidgetItem *frame = tree->topLevelItem(0);
    QCOMPARE(frame->childCount(), 2);
    QCOMPARE(tree->topLevelItem(1)->text(1), QStringLiteral("200.0 × 100.0 × 12.5 мм"));

    const QImage all = viewer.renderedImage();
    frame->child(0)->setCheckState(0, Qt::Unchecked);
    QCOMPARE(viewer.visibleComponents().size(), 2);
    QCOMPARE(frame->checkState(0), Qt::PartiallyChecked);
    QVERIFY(viewer.renderedImage() != all);
    frame->setCheckState(0, Qt::Unchecked); // the whole object
    QCOMPARE(viewer.visibleComponents(), QStringList{QStringLiteral("BODY-0003")});

    tree->setCurrentItem(frame->child(1));
    QTest::mouseClick(viewer.findChild<QPushButton *>(QStringLiteral("aiIfcComponentSoloBtn")), Qt::LeftButton);
    QCOMPARE(viewer.visibleComponents(), QStringList{QStringLiteral("BODY-0002")});
    QVERIFY(viewer.camera().hasTarget);
    QTest::mouseClick(viewer.findChild<QPushButton *>(QStringLiteral("aiIfcComponentShowAllBtn")), Qt::LeftButton);
    QCOMPARE(viewer.visibleComponents().size(), 3);
    QVERIFY(!viewer.selectComponentSolo(QStringLiteral("BODY-9999")));

    // Unit switch rescales the same file; slicing stays an IFC feature
    QVERIFY(viewer.setMeshUnit(QStringLiteral("cm")));
    QCOMPARE(tree->topLevelItem(1)->text(1), QStringLiteral("2000.0 × 1000.0 × 125.0 мм"));
    QVERIFY(!viewer.exportSlicedDwg(dir.filePath(QStringLiteral("x.dwg")), &err));

    // Back to IFC: storeys return, the tree leaves
    const QString ifc = dir.filePath(QStringLiteral("m.ifc"));
    QVERIFY(writeFile(ifc, ifcBeamAndPipes({{"P1", 1.0, 2.7, 0.05}})));
    QVERIFY2(viewer.loadIfcFile(ifc, &err), qPrintable(err));
    QVERIFY(!tree->isVisible() && storeys->isVisible());
    QVERIFY(!viewer.isMeshModel());
}

void tst_AiWorkbenchUi::testS603SectionPlaneAxesAndInversion()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("two.stl"));
    // Two cubes apart along every axis: a mid plane leaves exactly one of them
    QVERIFY(writeFile(path, binaryStl({Box{0, 0, 0, 100, 100, 100}, Box{300, 300, 300, 400, 400, 400}})));
    AiIfc3dViewerWidget viewer;
    viewer.resize(900, 600);
    viewer.show();
    QVERIFY(viewer.loadModelFile(path));

    auto visibleIds = [&]() {
        QSet<QString> ids;
        AiIfc3dRenderOptions o;
        o.widthPx = viewer.renderedImage().width();
        o.heightPx = viewer.renderedImage().height();
        o.camera = viewer.camera();
        const double pos = viewer.clipPositionMeters();
        o.clipXEnabled = viewer.isClipEnabled() && viewer.clipAxis() == QLatin1String("x");
        o.clipYEnabled = viewer.isClipEnabled() && viewer.clipAxis() == QLatin1String("y");
        o.clipZEnabled = viewer.isClipEnabled() && viewer.clipAxis() == QLatin1String("z");
        o.clipXMaxMeters = o.clipYMaxMeters = o.clipZMaxMeters = pos;
        o.clipXInverted = o.clipYInverted = o.clipZInverted = viewer.isClipInverted();
        for (const AiIfc3dElementSummary &el : viewer.scene().elements()) {
            const AiVec3d top{0.5 * (el.worldBounds.min.x + el.worldBounds.max.x),
                              0.5 * (el.worldBounds.min.y + el.worldBounds.max.y), el.worldBounds.max.z};
            const AiIfc3dSurfacePick pick = viewer.scene().pickSurfacePoint(viewer.scene().projectToViewport(top, o), o);
            if (pick.hit) ids << pick.globalId;
        }
        return ids;
    };
    const QString lower = QStringLiteral("BODY-0001"), upper = QStringLiteral("BODY-0002");
    QCOMPARE(visibleIds(), (QSet<QString>{lower, upper}));
    auto *axis = viewer.findChild<QComboBox *>(QStringLiteral("aiIfcClipAxisCombo"));
    auto *invert = viewer.findChild<QPushButton *>(QStringLiteral("aiIfcClipInvertBtn"));
    QVERIFY(axis && invert);
    viewer.setClipEnabled(true);
    for (const QString &a : {QStringLiteral("x"), QStringLiteral("y"), QStringLiteral("z")}) {
        axis->setCurrentIndex(axis->findData(a));
        QCOMPARE(viewer.clipAxis(), a);
        QVERIFY(viewer.isClipEnabled());
        viewer.setClipPositionMeters(0.2);
        const QImage below = viewer.renderedImage();
        QCOMPARE(visibleIds(), QSet<QString>{lower});
        QTest::mouseClick(invert, Qt::LeftButton);
        QVERIFY(viewer.isClipInverted());
        QVERIFY(viewer.renderedImage() != below);
        QCOMPARE(visibleIds(), QSet<QString>{upper});
        QTest::mouseClick(invert, Qt::LeftButton);
    }
    // The old Z-only interface keeps working
    viewer.setClipAxis(QStringLiteral("x"));
    viewer.setClipZEnabled(true);
    QCOMPARE(viewer.clipAxis(), QStringLiteral("z"));
    viewer.setClipZEnabled(false);
    QVERIFY(!viewer.isClipEnabled());
}

void tst_AiWorkbenchUi::testS603MeasureThreeD()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("block.stl"));
    QVERIFY(writeFile(path, binaryStl({Box{0, 0, 0, 300, 120, 40}})));
    AiIfc3dViewerWidget viewer;
    viewer.resize(1000, 640);
    viewer.show();
    QVERIFY(viewer.loadModelFile(path));
    viewer.setCameraPreset(QStringLiteral("iso_se"));
    QSignalSpy added(&viewer, &AiIfc3dViewerWidget::measurementAdded);
    auto *canvas = viewer.findChild<QWidget *>(QStringLiteral("aiIfc3dCanvas"));
    QTest::mouseClick(viewer.findChild<QPushButton *>(QStringLiteral("aiIfcMeasureBtn")), Qt::LeftButton);
    QVERIFY(viewer.isMeasureMode());

    AiIfc3dRenderOptions o;
    o.widthPx = canvas->width();
    o.heightPx = canvas->height();
    o.camera = viewer.camera();
    auto at = [&](double x, double y, double z) {
        return viewer.scene().projectToViewport({x, y, z}, o).toPoint();
    };
    const QImage before = viewer.renderedImage();
    // Two opposite corners of the top face, clicked a couple of pixels off: vertices attract
    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, at(0.003, 0.003, 0.04));
    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, at(0.297, 0.117, 0.04));
    QCOMPARE(added.count(), 1);
    QCOMPARE(viewer.measurements().size(), 1);
    const AiIfc3dMeasurement m = viewer.measurements().first();
    QVERIFY2(qAbs(m.dx() - 0.3) < 1e-6 && qAbs(m.dy() - 0.12) < 1e-6 && m.dz() < 1e-6, qPrintable(m.toText(true)));
    QVERIFY(qAbs(m.length() - std::hypot(0.3, 0.12)) < 1e-6);
    QVERIFY(m.toText(true).startsWith(QStringLiteral("L = 323.1 мм")));
    QVERIFY(countNear(viewer.renderedImage(), QColor(220, 38, 127), 6) > 200); // the dimension line
    QCOMPARE(countNear(before, QColor(220, 38, 127), 6), 0);

    // A point inside a face stays where it was clicked, orthographic and in perspective
    for (bool perspective : {false, true}) {
        o.camera.perspective = perspective;
        const AiVec3d target{0.15, 0.06, 0.04};
        const AiIfc3dSurfacePick pick = viewer.scene().pickSurfacePoint(viewer.scene().projectToViewport(target, o), o, 8.0);
        QVERIFY(pick.hit && !pick.snappedToVertex);
        QVERIFY(std::hypot(pick.point.x - target.x, pick.point.y - target.y) < 1e-6 && qAbs(pick.point.z - 0.04) < 1e-9);
    }
    QVERIFY(!viewer.addMeasurePoint(QPoint(2, 2))); // background
    viewer.clearMeasurements();
    QCOMPARE(viewer.renderedImage(), before);
}

void tst_AiWorkbenchUi::testS603ClashPipeThroughBeam()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("mep.ifc"));
    // P-hit crosses the beam, P-under runs 100 mm below it, P-side ends before it
    QVERIFY(writeFile(path, ifcBeamAndPipes({{"P-hit", 2.0, 2.75, 0.05}, {"P-under", 4.0, 2.35, 0.05}, {"P-side", 5.0, 2.75, 0.05, -3.0}})));
    AiIfc3dViewerWidget viewer;
    viewer.resize(1000, 700);
    viewer.show();
    QString err;
    QVERIFY2(viewer.loadModelFile(path, &err), qPrintable(err));
    QCOMPARE(viewer.scene().elementCount(), 4);

    const QColor outline(255, 69, 0);
    QCOMPARE(countNear(viewer.renderedImage(), outline, 4), 0);
    auto *send = viewer.findChild<QPushButton *>(QStringLiteral("aiIfcClashSendBtn"));
    QTest::mouseClick(viewer.findChild<QPushButton *>(QStringLiteral("aiIfcClashBtn")), Qt::LeftButton);
    QCOMPARE(viewer.clashReport().clashes.size(), 1);
    QVERIFY(!send->isVisible()); // nobody listens: no dead button
    const AiIfc3dClash c = viewer.clashReport().clashes.first();
    QCOMPARE(c.nameA, QStringLiteral("P-hit"));
    QCOMPARE(c.nameB, QStringLiteral("Beam-1"));
    QVERIFY(c.meshVerified);
    QVERIFY(qAbs(c.center().x - 2.0) < 0.01 && qAbs(c.center().y) < 0.01 && qAbs(c.center().z - 2.75) < 0.01);
    QVERIFY(countNear(viewer.renderedImage(), outline, 4) > 100);

    QSignalSpy sent(&viewer, &AiIfc3dViewerWidget::sendClashToAgentRequested);
    QCOMPARE(viewer.runClashCheck(), 1);
    QVERIFY(send->isVisible());
    const AiIfc3dCamera wide = viewer.camera();
    QVERIFY(viewer.focusClash(0));
    QVERIFY(viewer.camera().hasTarget && viewer.camera().zoom > wide.zoom);
    QTest::mouseClick(send, Qt::LeftButton);
    QCOMPARE(sent.count(), 1);
    const QString summary = sent.first().at(0).toString();
    QVERIFY2(summary.contains(c.globalIdA) && summary.contains(c.globalIdB) && summary.contains(QStringLiteral("X=2.000")),
             qPrintable(summary));
    const QString shot = sent.first().at(1).toString();
    QVERIFY(countNear(QImage(shot), outline, 4) > 100);
    QVERIFY(QFile::remove(shot));
    QVERIFY(!viewer.focusClash(7));

    // Parts: a pin inside a hole overlaps by bounding box only, a plate cut by a rib overlaps for real
    AiIfc3dScene parts;
    const QString json = dir.filePath(QStringLiteral("asm.json"));
    QVERIFY(writeFile(json, R"({"parts":[
        {"name":"Ring","type":"box","size":[100,100,20],"center":true,"holes":[{"diameter":40}]},
        {"name":"Pin","type":"cylinder","radius":15,"height":60,"translate":[0,0,-20]},
        {"name":"Rib","type":"box","size":[10,10,60],"translate":[35,35,-30]}]})"));
    QVERIFY2(parts.loadModelFile(json, &err), qPrintable(err));
    const AiIfc3dClashReport r = parts.findClashes();
    QVERIFY2(r.ok, qPrintable(r.message));
    QStringList pairs;
    for (const AiIfc3dClash &x : r.clashes) pairs << x.nameA + QLatin1Char('/') + x.nameB;
    QCOMPARE(pairs, QStringList{QStringLiteral("Ring/Rib")});
    QVERIFY(r.rejectedByMesh >= 1);

    // No engineering systems: say so instead of "no clashes"
    QVERIFY(writeFile(path, ifcBeamAndPipes({})));
    QVERIFY(viewer.loadModelFile(path));
    QCOMPARE(viewer.runClashCheck(), -1);
    QVERIFY(!viewer.clashReport().message.isEmpty());
}

void tst_AiWorkbenchUi::testS603PreviewPaneStlLiveReload()
{
    QTemporaryDir dir;
    const QString stl = dir.filePath(QStringLiteral("part.stl"));
    QVERIFY(writeFile(stl, binaryStl({Box{0, 0, 0, 100, 50, 10}})));
    AiArtifactPreviewPane pane;
    pane.resize(420, 700);
    pane.show();
    QSignalSpy loaded(&pane, &AiArtifactPreviewPane::previewLoaded);
    pane.showFile(stl);
    QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
    QVERIFY(loaded.first().at(1).toBool());
    AiIfc3dViewerWidget *viewer = pane.modelViewer();
    QVERIFY(viewer && viewer->isMeshModel());
    QVERIFY2(pane.minimumSizeHint().width() <= 520, qPrintable(QString::number(pane.minimumSizeHint().width())));
    viewer->setCameraAngles(20.0, 40.0, 1.7);
    viewer->setClipAxis(QStringLiteral("x"));
    viewer->setClipEnabled(true);

    QTest::qWait(50);
    QVERIFY(writeFile(stl, binaryStl({Box{0, 0, 0, 250, 50, 10}, Box{300, 0, 0, 310, 10, 10}})));
    QTRY_COMPARE_WITH_TIMEOUT(viewer->scene().elementCount(), 2, 10000);
    QVERIFY(qAbs(viewer->scene().bounds().max.x - 0.31) < 1e-6);
    QCOMPARE(viewer->camera().zoom, 1.7); // the view survives the refresh
    QCOMPARE(viewer->clipAxis(), QStringLiteral("x"));
    QVERIFY(viewer->isClipEnabled());
    QVERIFY(pane.updatedBadgeText().startsWith(QStringLiteral("Обновлено")));

    QSignalSpy prompt(&pane, &AiArtifactPreviewPane::promptRequested);
    emit viewer->sendClashToAgentRequested(QStringLiteral("clash"), QStringLiteral("/tmp/x.png"));
    QCOMPARE(prompt.count(), 1);
    QCOMPARE(prompt.first().at(0).toStringList().size(), 2);
}

QTEST_MAIN(tst_AiWorkbenchUi)
#include "tst_AiWorkbenchUi.moc"
