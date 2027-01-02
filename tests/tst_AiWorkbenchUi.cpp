#include "AiArtifactPreviewPane.h"
#include "AiChatDockWidget.h"
#include "AiChatSessionPane.h"
#include "AiDwgEngine.h"
#include "AiEvalEngine.h"
#include "AiFirstRunWizard.h"
#include "AiHostBridge.h"
#include "AiIfc3dViewerWidget.h"
#include "AiQualityBar.h"
#include "AiRuntimeTelemetry.h"
#include "AiSettingsDialog.h"
#include "AiStageProgressPanel.h"
#include "AiStandaloneHostBridge.h"
#include "AiStandaloneMainWindow.h"
#include "AiStandaloneQualityMonitor.h"
#include "AiStandaloneQualityWidget.h"
#include "AiTestFixtures.h"
#include "AiUiAuditKit.h"
#include "AiWorkspaceExplorer.h"
#include "engineering/AiStepExchange.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPainter>
#include <QPdfWriter>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QUuid>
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
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);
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
    void testW8StandaloneQualityMonitoringUserJourneyAndVisualAudit();
    void testW9R303DomainNeutralStageProgressPanelLightDarkAndWatchdog();
    void testW9StageProgressPanelLiveSyncInChatPane();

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
    QSettings st(QSettings::defaultFormat(), QSettings::UserScope,
                 m_host.appIdentity().settingsOrg, m_host.appIdentity().settingsApp);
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

void tst_AiWorkbenchUi::testW8StandaloneQualityMonitoringUserJourneyAndVisualAudit()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QSettings::Format prevFmt = QSettings::defaultFormat();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.filePath(QStringLiteral("ini")));
    auto restoreFmt = qScopeGuard([prevFmt]() { QSettings::setDefaultFormat(prevFmt); });

    AiRuntimeTelemetry::instance().resetTelemetryStateForTests();
    AiRuntimeTelemetry::instance().setLogFilePath(tmp.filePath(QStringLiteral("flight.jsonl")));

    const QString demoWs = tmp.filePath(QStringLiteral("demo_workspace"));
    QVERIFY(QDir().mkpath(demoWs));
    QVERIFY(writeFile(QDir(demoWs).filePath(QStringLiteral("01_ПЗ_Раздел_АР.docx")), "stub"));
    QVERIFY(writeFile(QDir(demoWs).filePath(QStringLiteral("02_План_этажа.dxf")), "stub"));
    QVERIFY(writeFile(QDir(demoWs).filePath(QStringLiteral("03_Ведомость_объёмов.xlsx")), "stub"));

    const QString qualityDir = tmp.filePath(QStringLiteral("quality_store"));
    ScopedHost host(&AiStandaloneHostBridge::instance());
    testSettings().clear();
    testSettings().setValue(QStringLiteral("standalone/workspace_folder"), demoWs);
    // Ensure light theme initially
    AiStandaloneHostBridge::instance().setThemeMode(AiStandaloneHostBridge::LightTheme);

    // 1. Default-off cold start: 0 snapshots written, bar stays hidden
    {
        AiStandaloneMainWindow win;
        win.resize(1340, 860);
        win.show();
        QTest::qWait(40);

        QVERIFY(win.qualityMonitor() != nullptr);
        QVERIFY(!win.qualityMonitor()->isEnabled());
        QVERIFY(win.qualityStatusButton() != nullptr);
        QVERIFY(win.qualityStatusButton()->text().contains(QStringLiteral("выкл.")));

        AiChatSessionPane *pane = win.chatDock()->activeSessionPane();
        QVERIFY(pane != nullptr);
        auto *bar = static_cast<AiQualityBar *>(pane->findChild<QFrame *>(QStringLiteral("aiQualityBar")));
        QVERIFY(bar != nullptr);
        bar->notifyTurnStarted();
        bar->beginAnswer(QStringLiteral("answer"),
                         QJsonObject{{QStringLiteral("operation_class"), QStringLiteral("dwg")}});
        QVERIFY(bar->isHidden());
        QVERIFY(!QDir(qualityDir).exists());

        // 2. Open monitor dialog once for cold creation, then start watchdog across interactive journey
        QTest::mouseClick(win.qualityStatusButton(), Qt::LeftButton);
        QTest::qWait(40);
        QDialog *dlg = win.qualityMonitorDialog();
        QVERIFY(dlg && dlg->isVisible());

        AiUiFreezeWatchdog watchdog(25);
        watchdog.start();
        auto stopWatchdog = qScopeGuard([&watchdog]() { watchdog.stop(); });

        // Verify dismiss & interactive reopen stays responsive (<350ms)
        dlg->close();
        QTest::qWait(20);
        QVERIFY(!dlg->isVisible());
        QTest::mouseClick(win.qualityStatusButton(), Qt::LeftButton);
        QTest::qWait(30);
        QVERIFY(dlg->isVisible());

        auto *enableCheck = dlg->findChild<QCheckBox *>(QStringLiteral("standaloneQualityEnableCheck"));
        QVERIFY(enableCheck && !enableCheck->isChecked());
        win.qualityMonitor()->setDirectory(qualityDir);
        enableCheck->setChecked(true);
        QTest::qWait(30);
        QCOMPARE(AiQualitySink::current(), static_cast<AiQualitySink *>(win.qualityMonitor()));
        QVERIFY(win.qualityMonitor()->isEnabled());

        auto *goodBtn = bar->findChild<QPushButton *>(QStringLiteral("aiQualityGood"));
        auto *badBtn = bar->findChild<QPushButton *>(QStringLiteral("aiQualityBad"));
        auto *reasonCombo = bar->findChild<QComboBox *>(QStringLiteral("aiQualityReason"));
        QVERIFY(goodBtn && badBtn && reasonCombo);

        auto pickReason = [badBtn, reasonCombo](const QString &code) {
            QTest::mouseClick(badBtn, Qt::LeftButton);
            const int idx = reasonCombo->findData(code);
            QVERIFY(idx > 0);
            reasonCombo->setCurrentIndex(idx);
            emit reasonCombo->activated(idx);
            QTest::qWait(25);
        };

        // 3. Six-turn stateful workflow + W7 runtime telemetry events
        // Turn 1: positive (dwg, verified_delivery) + plan_staged -> plan_approved preserving turn timings
        bar->notifyTurnStarted();
        bar->beginAnswer(QStringLiteral("verified_delivery"),
                         QJsonObject{{QStringLiteral("runner_type"), QStringLiteral("agent_runner")},
                                     {QStringLiteral("operation_class"), QStringLiteral("dwg")},
                                     {QStringLiteral("provider_type"), QStringLiteral("ollama")},
                                     {QStringLiteral("model_tag"), QStringLiteral("qwen3-32b")},
                                     {QStringLiteral("execution_mode"), QStringLiteral("plan_staging")},
                                     {QStringLiteral("reasoning_effort"), QStringLiteral("medium")},
                                     {QStringLiteral("outcome_signal"), QStringLiteral("plan_staged")},
                                     {QStringLiteral("turn_ms"), 1850},
                                     {QStringLiteral("ttft_ms"), 320},
                                     {QStringLiteral("tool_calls"), 2},
                                     {QStringLiteral("tool_errors"), 0},
                                     {QStringLiteral("verification_status"), QStringLiteral("verified")}});
        QTest::qWait(25);
        QVERIFY(bar->isVisible());
        QTest::mouseClick(goodBtn, Qt::LeftButton);
        QTest::qWait(20);
        bar->updateOutcomeSignal(QStringLiteral("plan_approved"));
        QTest::qWait(25);

        // Turn 2: negative 'incorrect' after success WITH Tier-2 comment, W7 run correlation & turn context details (pdf)
        AiQualityTurnContext pdfCtx;
        pdfCtx.modelId = QStringLiteral("qwen3:32b");
        pdfCtx.executionMode = QStringLiteral("autonomous");
        pdfCtx.reasoningEffort = QStringLiteral("medium");
        pdfCtx.fileName = QStringLiteral("album_p1.pdf");
        pdfCtx.promptExcerpt = QStringLiteral("Сформируй спецификацию в PDF");
        pdfCtx.answerExcerpt = QStringLiteral("Готово, файл сохранён");
        pdfCtx.w7RunId = QStringLiteral("run-w7-pdf-01");
        pdfCtx.turnMs = 4200;
        pdfCtx.ttftMs = 610;
        pdfCtx.promptTokens = 1400;
        pdfCtx.completionTokens = 380;
        pdfCtx.compactionCount = 1;
        pdfCtx.maxGuiStallMs = 45;
        pdfCtx.toolTrace = QJsonArray{QJsonObject{
            {QStringLiteral("tool"), QStringLiteral("merge_pdf_booklet")},
            {QStringLiteral("ok"), true},
            {QStringLiteral("ms"), 142},
            {QStringLiteral("input_args"), QJsonObject{{QStringLiteral("pdf_files"), QJsonArray{QStringLiteral("sheet1.pdf")}},
                                                       {QStringLiteral("output_path"), QStringLiteral("album_p1.pdf")}}},
            {QStringLiteral("output_result"), QJsonObject{{QStringLiteral("pages"), 1}, {QStringLiteral("output_path"), QStringLiteral("album_p1.pdf")}}}
        }};
        pdfCtx.diagnosticJson = QJsonObject{
            {QStringLiteral("schema"), QStringLiteral("ai_turn_blackbox_v1")},
            {QStringLiteral("capture_trigger"), QStringLiteral("user_negative_feedback")},
            {QStringLiteral("terminal_state"), QStringLiteral("completed")},
            {QStringLiteral("messages"), QJsonArray{
                QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                            {QStringLiteral("content"), QStringLiteral("Сформируй спецификацию в PDF")}},
                QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                            {QStringLiteral("content"), QStringLiteral("Готово, файл сохранён")}}
            }}
        };
        QString lastRecoveryAction;
        QObject::connect(bar, &AiQualityBar::recoveryActionRequested, bar,
                         [&lastRecoveryAction](const QString &act, const QString &) { lastRecoveryAction = act; });
        bar->notifyTurnStarted();
        bar->beginAnswer(QStringLiteral("answer"),
                         QJsonObject{{QStringLiteral("runner_type"), QStringLiteral("agent_runner")},
                                     {QStringLiteral("operation_class"), QStringLiteral("pdf")},
                                     {QStringLiteral("provider_type"), QStringLiteral("ollama")},
                                     {QStringLiteral("model_tag"), QStringLiteral("qwen3-32b")},
                                     {QStringLiteral("turn_ms"), 4200},
                                     {QStringLiteral("ttft_ms"), 610},
                                     {QStringLiteral("tool_calls"), 1},
                                     {QStringLiteral("tool_errors"), 0},
                                     {QStringLiteral("verification_status"), QStringLiteral("unverified")}},
                         pdfCtx);
        QTest::qWait(25);
        badBtn->click();
        if (auto *cmt = bar->findChild<QLineEdit *>(QStringLiteral("aiQualityComment"))) {
            cmt->setText(QStringLiteral("Неверный масштаб на листе 1"));
        }
        {
            const int idx = reasonCombo->findData(QStringLiteral("incorrect"));
            QVERIFY(idx > 0);
            reasonCombo->setCurrentIndex(idx);
            emit reasonCombo->activated(idx);
            QTest::qWait(25);
        }
        if (auto *recBtn = bar->findChild<QPushButton *>(QStringLiteral("aiQualityRecoveryBtn"))) {
            QVERIFY(recBtn->isVisible());
            recBtn->click();
            QCOMPARE(lastRecoveryAction, QStringLiteral("refine_prompt"));
        }

        // Turn 3: negative 'missing_files' then revise to positive (word, qwen3-32b)
        bar->notifyTurnStarted();
        bar->beginAnswer(QStringLiteral("answer"),
                         QJsonObject{{QStringLiteral("runner_type"), QStringLiteral("agent_runner")},
                                     {QStringLiteral("operation_class"), QStringLiteral("word")},
                                     {QStringLiteral("provider_type"), QStringLiteral("ollama")},
                                     {QStringLiteral("model_tag"), QStringLiteral("qwen3-32b")},
                                     {QStringLiteral("turn_ms"), 2150},
                                     {QStringLiteral("verification_status"), QStringLiteral("verified")}});
        QTest::qWait(25);
        pickReason(QStringLiteral("missing_files"));
        QTest::mouseClick(goodBtn, Qt::LeftButton);
        QTest::qWait(25);

        // Turn 4: negative 'slow' (excel, deepseek-v3)
        bar->notifyTurnStarted();
        bar->beginAnswer(QStringLiteral("answer"),
                         QJsonObject{{QStringLiteral("runner_type"), QStringLiteral("legacy_chat")},
                                     {QStringLiteral("operation_class"), QStringLiteral("excel")},
                                     {QStringLiteral("provider_type"), QStringLiteral("openrouter")},
                                     {QStringLiteral("model_tag"), QStringLiteral("deepseek-v3")},
                                     {QStringLiteral("turn_ms"), 8400},
                                     {QStringLiteral("ttft_ms"), 1200},
                                     {QStringLiteral("tool_calls"), 3},
                                     {QStringLiteral("tool_errors"), 1},
                                     {QStringLiteral("verification_status"), QStringLiteral("not_applicable")}});
        QTest::qWait(25);
        pickReason(QStringLiteral("slow"));

        // Turn 5: silent background mode (no thumbs prompt shown!) + staged plan abandoned
        auto *showPromptCheck = dlg->findChild<QCheckBox *>(QStringLiteral("standaloneQualityShowPromptCheck"));
        QVERIFY(showPromptCheck && showPromptCheck->isChecked());
        showPromptCheck->setChecked(false);
        QTest::qWait(20);
        QVERIFY(!win.qualityMonitor()->allowsInteractivePrompt());

        bar->notifyTurnStarted();
        bar->beginAnswer(QStringLiteral("answer"),
                         QJsonObject{{QStringLiteral("runner_type"), QStringLiteral("agent_runner")},
                                     {QStringLiteral("operation_class"), QStringLiteral("chat_only")},
                                     {QStringLiteral("provider_type"), QStringLiteral("openrouter")},
                                     {QStringLiteral("model_tag"), QStringLiteral("deepseek-v3")},
                                     {QStringLiteral("outcome_signal"), QStringLiteral("plan_staged")},
                                     {QStringLiteral("turn_ms"), 3600},
                                     {QStringLiteral("verification_status"), QStringLiteral("not_applicable")}});
        QTest::qWait(25);
        QVERIFY2(bar->isHidden(), "In silent mode AiQualityBar must never pop up in chat");
        bar->updateOutcomeSignal(QStringLiteral("plan_abandoned"));
        QTest::qWait(25);
        QVERIFY(bar->isHidden());

        // Restore monitor prompt policy, then test engineer's personal mute toggle ("Больше не показывать")
        showPromptCheck->setChecked(true);
        QTest::qWait(20);
        QVERIFY(win.qualityMonitor()->allowsInteractivePrompt());
        QVERIFY(bar->isUserPromptVisible());
        emit bar->mutePromptBarRequested();
        QTest::qWait(20);
        QVERIFY(!bar->isUserPromptVisible());
        auto *toggleBarAct = win.chatDock()->findChild<QAction *>(QStringLiteral("aiActionToggleQualityFeedbackBar"));
        QVERIFY(toggleBarAct && !toggleBarAct->isChecked());

        // Turn 6: W7 tool failure + metrics deltas + GUI stall + forced flush
        AiRuntimeTelemetry::instance().recordToolExecution(
            QStringLiteral("build_dwg"), 180, false, false, true,
            QStringLiteral("dwg_core_failed"), QStringLiteral("synthetic standalone error"));
        AiRuntimeTelemetry::instance().recordMetricsDelta(
            QStringLiteral("turn"), QStringLiteral("completed"), 650,
            QJsonObject{{QStringLiteral("runner_type"), QStringLiteral("agent_runner")}});
        AiRuntimeTelemetry::instance().recordMetricsDelta(
            QStringLiteral("tool_attempt"), QStringLiteral("technical_failed"), 180,
            QJsonObject{{QStringLiteral("tool_name"), QStringLiteral("build_dwg")}});
        AiRuntimeTelemetry::instance().recordGuiStall(650, QStringLiteral("dwg_render"));
        AiRuntimeTelemetry::instance().flushPendingTelemetry(true);
        QTest::qWait(60);

        // Verify dashboard KPIs, guided questions, operation filter, exports & purge
        auto *widget = dlg->findChild<AiStandaloneQualityWidget *>();
        QVERIFY(widget != nullptr);
        widget->refreshNow();
        QTest::qWait(30);

        const AiStandaloneQualityDashboard d = win.qualityMonitor()->queryDashboard({});
        QCOMPARE(d.totalAnswers, 5LL);
        QCOMPARE(d.positiveAnswers, 2LL);
        QCOMPARE(d.negativeAnswers, 2LL);
        QCOMPARE(d.unratedAnswers, 1LL);
        QCOMPARE(d.negativeAfterSuccess, 2LL);
        QVERIFY(d.smallSample);
        QVERIFY(d.toolAttempts >= 1);
        QVERIFY(d.technicalFailed >= 1);
        QVERIFY(d.guiStalls >= 1);
        QVERIFY(d.anomalyCount >= 1);
        QCOMPARE(d.complaintRows.size(), 2);
        QVERIFY2(d.incidents.size() >= 1, "Expected Tier-2 incident detail stored for Turn 2");
        bool foundPdfIncident = false;
        int pdfIncIdx = -1;
        for (int ii = 0; ii < d.incidents.size(); ++ii) {
            const auto &it = d.incidents.at(ii);
            if (it.userComment.contains(QStringLiteral("Неверный масштаб"))) {
                foundPdfIncident = (it.modelId == QLatin1String("qwen3:32b")
                                    && it.w7RunId == QLatin1String("run-w7-pdf-01")
                                    && it.turnMs == 4200
                                    && !it.toolTrace.isEmpty());
                if (foundPdfIncident) pdfIncIdx = ii;
            }
        }
        QVERIFY2(foundPdfIncident && pdfIncIdx >= 0, "Tier-2 incident must preserve comment, modelId, w7RunId, turnMs, and toolTrace");

        // Verify per-model comparison summary & plan fate tracking (qwen3-32b vs deepseek-v3)
        QCOMPARE(d.modelRows.size(), 2);
        bool sawQwen = false;
        bool sawDeepSeek = false;
        for (const auto &ms : d.modelRows) {
            if (ms.modelTag == QLatin1String("qwen3-32b")) {
                sawQwen = true;
                QCOMPARE(ms.totalAnswers, 3LL);
                QCOMPARE(ms.positiveAnswers, 2LL);
                QCOMPARE(ms.negativeAnswers, 1LL);
                QCOMPARE(ms.plansApproved, 1LL);
                QVERIFY(ms.avgTurnMs() > 1500);
            } else if (ms.modelTag == QLatin1String("deepseek-v3")) {
                sawDeepSeek = true;
                QCOMPARE(ms.totalAnswers, 2LL);
                QCOMPARE(ms.negativeAnswers, 1LL);
                QCOMPARE(ms.unratedAnswers, 1LL);
                QCOMPARE(ms.plansAbandoned, 1LL);
                QCOMPARE(ms.toolErrors, 1LL);
            }
        }
        QVERIFY(sawQwen && sawDeepSeek);
        auto *modelsTbl = widget->findChild<QTableWidget *>(QStringLiteral("standaloneQualityModelsTable"));
        QVERIFY(modelsTbl && modelsTbl->rowCount() == 2);

        // Verify model filter ("deepseek-v3")
        AiStandaloneQualityFilter dsFlt;
        dsFlt.modelTag = QStringLiteral("deepseek-v3");
        const AiStandaloneQualityDashboard dsDash = win.qualityMonitor()->queryDashboard(dsFlt);
        QCOMPARE(dsDash.totalAnswers, 2LL);
        QCOMPARE(dsDash.negativeAnswers, 1LL);

        // Verify 1-click Incident -> Regression Eval Case (.json) round-trip into AiEvalCustomCaseSpec
        const QString evalCasePath = tmp.filePath(QStringLiteral("incident_eval_case.json"));
        QString evalErr;
        QVERIFY2(widget->exportIncidentToEvalFile(pdfIncIdx, evalCasePath, &evalErr), qPrintable(evalErr));
        QFile ef(evalCasePath);
        QVERIFY(ef.open(QIODevice::ReadOnly));
        const QJsonObject evalObj = QJsonDocument::fromJson(ef.readAll()).object();
        AiEvalCustomCaseSpec parsedEval;
        QVERIFY2(AiEvalCustomCaseSpec::fromJson(evalObj, parsedEval, &evalErr), qPrintable(evalErr));
        QVERIFY(parsedEval.expectPdf);
        QVERIFY(parsedEval.requiredTools.contains(QStringLiteral("merge_pdf_booklet")));
        QVERIFY(!parsedEval.prompts.isEmpty());

        // Verify 1-click Full Diagnostic Package (.json) export & Pilot captureAllTurns checkbox persistence
        const QString diagPkgPath = tmp.filePath(QStringLiteral("incident_diag_pkg.json"));
        QString diagPkgErr;
        QVERIFY2(widget->exportIncidentToDiagnosticFile(pdfIncIdx, diagPkgPath, &diagPkgErr), qPrintable(diagPkgErr));
        QFile dpf(diagPkgPath);
        QVERIFY(dpf.open(QIODevice::ReadOnly));
        const QJsonObject diagPkgObj = QJsonDocument::fromJson(dpf.readAll()).object();
        QCOMPARE(diagPkgObj.value(QStringLiteral("schema")).toString(),
                 QStringLiteral("ai_incident_diagnostic_package_v1"));
        QCOMPARE(diagPkgObj.value(QStringLiteral("diagnostic_blackbox")).toObject()
                     .value(QStringLiteral("terminal_state")).toString(),
                 QStringLiteral("completed"));

        auto *capAllChk = widget->findChild<QCheckBox *>(QStringLiteral("standaloneQualityCaptureAllCheck"));
        QVERIFY(capAllChk != nullptr && !capAllChk->isChecked());
        capAllChk->setChecked(true);
        QVERIFY(win.qualityMonitor()->captureAllTurns());
        capAllChk->setChecked(false);
        QVERIFY(!win.qualityMonitor()->captureAllTurns());

        // Export full HTML & JSON incidents and confirm details are present only there
        const QString fullHtmlPath = tmp.filePath(QStringLiteral("full_incidents.html"));
        const QString fullJsonPath = tmp.filePath(QStringLiteral("full_incidents.json"));
        QString fullErr;
        QVERIFY2(win.qualityMonitor()->exportReport({}, fullHtmlPath, AiStandaloneQualityMonitor::ExportFormat::HtmlFullIncidents, &fullErr), qPrintable(fullErr));
        QVERIFY2(win.qualityMonitor()->exportReport({}, fullJsonPath, AiStandaloneQualityMonitor::ExportFormat::JsonFullIncidents, &fullErr), qPrintable(fullErr));
        QFile fh(fullHtmlPath);
        QVERIFY(fh.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(fh.readAll()).contains(QStringLiteral("Неверный масштаб")));
        QFile fj(fullJsonPath);
        QVERIFY(fj.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(fj.readAll()).contains(QStringLiteral("merge_pdf_booklet")));

        // Verify expanding combo policies across entire standalone quality widget
        for (QComboBox *cb : widget->findChildren<QComboBox *>()) {
            QVERIFY2(cb->sizePolicy().horizontalPolicy() == QSizePolicy::Expanding,
                     qPrintable(cb->objectName()));
            QCOMPARE(cb->sizeAdjustPolicy(), QComboBox::AdjustToMinimumContentsLengthWithIcon);
        }

        // Cycle all 4 guided questions
        auto *qCombo = widget->findChild<QComboBox *>(QStringLiteral("standaloneQualityQuestionCombo"));
        auto *qAns = widget->findChild<QLabel *>(QStringLiteral("standaloneQualityQuestionAnswer"));
        QVERIFY(qCombo && qAns);
        QCOMPARE(qCombo->count(), 4);
        for (int qi = 0; qi < 4; ++qi) {
            qCombo->setCurrentIndex(qi);
            QTest::qWait(10);
            QVERIFY2(!qAns->text().trimmed().isEmpty(), qPrintable(QString::number(qi)));
        }

        // Test operation filter ("pdf")
        AiStandaloneQualityFilter pdfFlt;
        pdfFlt.operationClass = QStringLiteral("pdf");
        const AiStandaloneQualityDashboard pdfDash = win.qualityMonitor()->queryDashboard(pdfFlt);
        QCOMPARE(pdfDash.totalAnswers, 1LL);
        QCOMPARE(pdfDash.negativeAnswers, 1LL);

        // Export CSV, JSON (check zero answer_id UUID leaks!), and HTML bundle
        const QString csvPath = tmp.filePath(QStringLiteral("export.csv"));
        const QString jsonPath = tmp.filePath(QStringLiteral("export.json"));
        const QString htmlDir = tmp.filePath(QStringLiteral("html_bundle"));
        QString err;
        QVERIFY2(win.qualityMonitor()->exportReport({}, csvPath, AiStandaloneQualityMonitor::ExportFormat::CsvAggregates, &err), qPrintable(err));
        QVERIFY2(win.qualityMonitor()->exportReport({}, jsonPath, AiStandaloneQualityMonitor::ExportFormat::JsonAggregates, &err), qPrintable(err));
        QVERIFY2(win.qualityMonitor()->exportReport({}, htmlDir, AiStandaloneQualityMonitor::ExportFormat::HtmlBundle, &err), qPrintable(err));

        QFile jf(jsonPath);
        QVERIFY(jf.open(QIODevice::ReadOnly));
        const QString jsonText = QString::fromUtf8(jf.readAll());
        static const QRegularExpression kUuidRe(QStringLiteral("[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}"));
        QVERIFY2(!kUuidRe.match(jsonText).hasMatch(), "Exported JSON must not leak answer_id UUIDs");
        QFile cf(csvPath);
        QVERIFY(cf.open(QIODevice::ReadOnly));
        QVERIFY2(!kUuidRe.match(QString::fromUtf8(cf.readAll())).hasMatch(), "Exported CSV must not leak answer_id UUIDs");
        QVERIFY(QFileInfo(QDir(htmlDir).filePath(QStringLiteral("index.html"))).size() > 100);
        QVERIFY(QFileInfo(QDir(htmlDir).filePath(QStringLiteral("runtime.html"))).size() > 100);
        QVERIFY(QFileInfo(QDir(htmlDir).filePath(QStringLiteral("tasks.md"))).size() > 20);

        // Seed expired snapshot (120 days old) and verify purgeExpired() deletes only the expired one
        const QString expiredId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString expiredPath = QDir(qualityDir).filePath(expiredId + QStringLiteral(".json"));
        const QJsonObject expiredObj{
            {QStringLiteral("schema_version"), 1},
            {QStringLiteral("answer_id"), expiredId},
            {QStringLiteral("revision"), 1},
            {QStringLiteral("day"), QDateTime::currentDateTimeUtc().date().addDays(-120).toString(Qt::ISODate)},
            {QStringLiteral("build_id"), QStringLiteral("old-build")},
            {QStringLiteral("delivery"), QStringLiteral("answer")},
            {QStringLiteral("rating"), QStringLiteral("unrated")},
            {QStringLiteral("reason"), QStringLiteral("none")}
        };
        QVERIFY(writeFile(expiredPath, QJsonDocument(expiredObj).toJson(QJsonDocument::Compact)));
        QCOMPARE(win.qualityMonitor()->purgeExpired(), 1);
        QVERIFY(!QFileInfo::exists(expiredPath));
        QCOMPARE(win.qualityMonitor()->queryDashboard({}).totalAnswers, 5LL);

        // Stop watchdog BEFORE synchronous screenshot capture / pixel uniformity checks
        const qint64 maxStall = watchdog.stop();
        QVERIFY2(maxStall < 350,
                 qPrintable(QStringLiteral("GUI stall detected during interactive W8 journey: %1ms").arg(maxStall)));

        // Capture Light/Dark multi-size screenshots + geometry lint
        const AiUiLintReport mainLint = AiUiGeometryLinter::auditWidget(&win, QStringLiteral("standalone_w8_main_bar_light"));
        QVERIFY2(mainLint.ok, qPrintable(mainLint.summary()));
        AiUiScreenshotRecorder::capture(&win, QStringLiteral("standalone_w8_main_bar_light"), mainLint);

        for (bool dark : {false, true}) {
            AiStandaloneHostBridge::instance().setThemeMode(
                dark ? AiStandaloneHostBridge::DarkTheme : AiStandaloneHostBridge::LightTheme);
            QTest::qWait(30);
            for (const QSize sz : {QSize(760, 540), QSize(1080, 740)}) {
                dlg->resize(sz);
                dlg->show();
                QTest::qWait(40);
                const QString name = QStringLiteral("standalone_w8_quality_%1x%2_%3")
                                         .arg(sz.width()).arg(sz.height())
                                         .arg(dark ? QStringLiteral("dark") : QStringLiteral("light"));
                const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(dlg, name);
                QVERIFY2(lint.ok, qPrintable(lint.summary()));
                AiUiScreenshotRecorder::capture(dlg, name, lint);
            }
            if (auto *tabs = dlg->findChild<QTabWidget *>(QStringLiteral("standaloneQualityTabs"))) {
                tabs->setCurrentIndex(2); // Детали инцидентов (W8)
                dlg->resize(1080, 740);
                QTest::qWait(35);
                const QString incName = QStringLiteral("standalone_w8_incidents_1080x740_%1")
                                            .arg(dark ? QStringLiteral("dark") : QStringLiteral("light"));
                const AiUiLintReport incLint = AiUiGeometryLinter::auditWidget(dlg, incName);
                QVERIFY2(incLint.ok, qPrintable(incLint.summary()));
                AiUiScreenshotRecorder::capture(dlg, incName, incLint);

                tabs->setCurrentIndex(3); // Модели (W8)
                QTest::qWait(35);
                const QString modName = QStringLiteral("standalone_w8_models_1080x740_%1")
                                            .arg(dark ? QStringLiteral("dark") : QStringLiteral("light"));
                const AiUiLintReport modLint = AiUiGeometryLinter::auditWidget(dlg, modName);
                QVERIFY2(modLint.ok, qPrintable(modLint.summary()));
                AiUiScreenshotRecorder::capture(dlg, modName, modLint);
                tabs->setCurrentIndex(0);
            }
        }
        AiStandaloneHostBridge::instance().setThemeMode(AiStandaloneHostBridge::LightTheme);

        // Clear recovery-inserted starter draft so win.close() does not open modal confirm dialog in headless test
        if (auto *inp = pane->findChild<QPlainTextEdit *>(QStringLiteral("aiComposerInput"))) {
            QVERIFY(!inp->toPlainText().trimmed().isEmpty());
            inp->clear();
        }
        // Dismiss dialog & close window (test restart persistence next)
        dlg->close();
        win.close();
    }

    // 4. Restart persistence: new main window restores enabled state & counts without opening dialog
    {
        AiStandaloneMainWindow win2;
        win2.resize(1160, 720);
        win2.show();
        QTest::qWait(40);
        QVERIFY(win2.qualityMonitor()->isEnabled());
        QCOMPARE(QDir::cleanPath(win2.qualityMonitor()->directory()), QDir::cleanPath(qualityDir));
        QCOMPARE(win2.qualityMonitor()->queryDashboard({}).totalAnswers, 5LL);

        // Reopen via menu action aiActionStandaloneQuality
        auto *act = win2.findChild<QAction *>(QStringLiteral("aiActionStandaloneQuality"));
        QVERIFY(act != nullptr);
        act->trigger();
        QTest::qWait(30);
        QVERIFY(win2.qualityMonitorDialog() && win2.qualityMonitorDialog()->isVisible());

        // Mid-turn disable drops bar and increments contextDropped; personal mute also survived restart
        AiChatSessionPane *pane2 = win2.chatDock()->activeSessionPane();
        auto *bar2 = static_cast<AiQualityBar *>(pane2->findChild<QFrame *>(QStringLiteral("aiQualityBar")));
        QVERIFY(bar2 != nullptr);
        QVERIFY2(!bar2->isUserPromptVisible(), "Engineer's personal mute of rating bar must survive restart");
        if (auto *toggleAct2 = win2.chatDock()->findChild<QAction *>(QStringLiteral("aiActionToggleQualityFeedbackBar"))) {
            QVERIFY(!toggleAct2->isChecked());
            toggleAct2->trigger();
            QTest::qWait(20);
            QVERIFY(toggleAct2->isChecked());
            QVERIFY(bar2->isUserPromptVisible());
        }
        bar2->notifyTurnStarted();
        win2.qualityMonitor()->setEnabled(false);
        QTest::qWait(20);
        bar2->beginAnswer(QStringLiteral("answer"), {});
        QVERIFY(bar2->isHidden());

        // Also verify context drop when re-enabled mid-turn (new generation)
        win2.qualityMonitor()->setEnabled(true);
        bar2->notifyTurnStarted();
        win2.qualityMonitor()->setDirectory(tmp.filePath(QStringLiteral("quality_store_2")));
        bar2->beginAnswer(QStringLiteral("answer"), {});
        QVERIFY(bar2->isHidden());
        QVERIFY(win2.qualityMonitor()->deliveryStats().contextDropped >= 1);

        win2.close();
    }

    AiRuntimeTelemetry::instance().resetTelemetryStateForTests();
}

void tst_AiWorkbenchUi::testW9R303DomainNeutralStageProgressPanelLightDarkAndWatchdog()
{
    const QString qaDir = QDir(QStringLiteral(QT_TESTCASE_SOURCEDIR)).filePath(QStringLiteral("artifacts/qa/w9_r3_03"));
    QDir().mkpath(qaDir);

    // 1. Source hygiene: zero hardcoded construction discipline labels in AiStageProgressPanel
    const QString hdrPath = QDir(QStringLiteral(QT_TESTCASE_SOURCEDIR)).filePath(QStringLiteral("src/ui/AiStageProgressPanel.h"));
    const QString cppPath = QDir(QStringLiteral(QT_TESTCASE_SOURCEDIR)).filePath(QStringLiteral("src/ui/AiStageProgressPanel.cpp"));
    for (const QString &fp : {hdrPath, cppPath}) {
        QFile f(fp);
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(fp));
        const QString src = QString::fromUtf8(f.readAll());
        for (const QString &forbidden : {QStringLiteral("\"АР\""), QStringLiteral("\"КР\""),
                                         QStringLiteral("\"ОВ\""), QStringLiteral("\"ВК\""),
                                         QStringLiteral("\"ЭОМ\"")}) {
            QVERIFY2(!src.contains(forbidden),
                     qPrintable(QStringLiteral("%1 contains hardcoded AEC label %2").arg(fp, forbidden)));
        }
    }

    // Helper: B1 & B2 synthetic work_packages[] covering all 6 statuses
    auto makePackages = [](bool isB2) -> QList<AiWorkPackageSpec> {
        QList<AiWorkPackageSpec> pkgs;
        const QStringList statuses{
            QStringLiteral("verified"),
            QStringLiteral("running"),
            QStringLiteral("needs_fix"),
            QStringLiteral("clash"),
            QStringLiteral("stale"),
            QStringLiteral("pending")
        };
        const QStringList titles = isB2
            ? QStringList{QStringLiteral("Base Frame"), QStringLiteral("Equipment Placement"),
                          QStringLiteral("3D Piping Routes"), QStringLiteral("Thermal Envelope"),
                          QStringLiteral("ESKD Assembly Sheet"), QStringLiteral("STEP & BOM Export")}
            : QStringList{QStringLiteral("Envelope & Levels"), QStringLiteral("Load-Bearing Grid"),
                          QStringLiteral("Water & Drain Loops"), QStringLiteral("Thermal & Airflow"),
                          QStringLiteral("Power Distribution"), QStringLiteral("IFC4 & Album Pack")};
        for (int i = 0; i < statuses.size(); ++i) {
            AiWorkPackageSpec wp;
            wp.id = QStringLiteral("pkg_%1").arg(i + 1);
            wp.title = titles.at(i);
            wp.ownerScope = isB2 ? QStringLiteral("module/s%1").arg(i + 1) : QStringLiteral("stage/s%1").arg(i + 1);
            wp.status = statuses.at(i);
            wp.openRequestsCount = (statuses.at(i) == QLatin1String("needs_fix") || statuses.at(i) == QLatin1String("clash")) ? (i) : 0;
            pkgs.append(wp);
        }
        return pkgs;
    };

    // 2. Light theme (B1) + restart signal + collapsible toggle
    {
        QWidget host;
        host.setWindowTitle(QStringLiteral("W9-R3-03 Light"));
        auto *lay = new QVBoxLayout(&host);
        lay->setContentsMargins(8, 8, 8, 8);
        auto *panel = new AiStageProgressPanel(&host);
        panel->applyTheme(false);
        panel->setWorkPackages(makePackages(false), 5);
        lay->addWidget(panel);
        lay->addStretch(1);
        host.resize(640, 420);
        host.show();
        QTest::qWait(30);

        QVERIFY(!panel->isCollapsed());
        QCOMPARE(panel->packageCount(), 6);
        QCOMPARE(panel->openRequestsTotal(), 5);

        QSignalSpy spy(panel, &AiStageProgressPanel::restartStageRequested);
        auto *restartBtn = panel->findChild<QPushButton *>(QStringLiteral("aiStageRestartBtn_pkg_3"));
        QVERIFY(restartBtn != nullptr);
        restartBtn->click();
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toString(), QStringLiteral("pkg_3"));

        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&host, QStringLiteral("stage_panel_b1_light"));
        QVERIFY2(lint.ok, qPrintable(lint.summary()));
        QVERIFY(host.grab().save(QDir(qaDir).filePath(QStringLiteral("stage_panel_b1_light.png"))));

        panel->setCollapsed(true);
        QTest::qWait(20);
        QVERIFY(panel->isCollapsed());
        panel->setCollapsed(false);
        QTest::qWait(20);
        QVERIFY(!panel->isCollapsed());
    }

    // 3. Dark theme (B2)
    {
        QWidget host;
        host.setStyleSheet(QStringLiteral("background-color: #181a20;"));
        auto *lay = new QVBoxLayout(&host);
        lay->setContentsMargins(8, 8, 8, 8);
        auto *panel = new AiStageProgressPanel(&host);
        panel->applyTheme(true);
        panel->setWorkPackages(makePackages(true), 5);
        lay->addWidget(panel);
        lay->addStretch(1);
        host.resize(640, 420);
        host.show();
        QTest::qWait(30);

        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&host, QStringLiteral("stage_panel_b2_dark"));
        QVERIFY2(lint.ok, qPrintable(lint.summary()));
        QVERIFY(host.grab().save(QDir(qaDir).filePath(QStringLiteral("stage_panel_b2_dark.png"))));
    }

    // 4. Narrow 480x720 + rapid update watchdog (maxStallMs < 350) + AiChatSessionPane hidden-by-default check
    {
        QWidget host;
        auto *lay = new QVBoxLayout(&host);
        lay->setContentsMargins(6, 6, 6, 6);
        auto *panel = new AiStageProgressPanel(&host);
        panel->applyTheme(false);
        auto pkgs = makePackages(true);
        panel->setWorkPackages(pkgs, 5);
        lay->addWidget(panel);
        lay->addStretch(1);
        host.resize(480, 720);
        host.show();
        QTest::qWait(30);

        qint64 maxStallMs = 0;
        const QStringList cycle{QStringLiteral("pending"), QStringLiteral("running"), QStringLiteral("verified"),
                                QStringLiteral("needs_fix"), QStringLiteral("clash"), QStringLiteral("stale")};
        for (int i = 0; i < 50; ++i) {
            QElapsedTimer t;
            t.start();
            pkgs[i % pkgs.size()].status = cycle.at(i % cycle.size());
            panel->setWorkPackages(pkgs, i % 7);
            QCoreApplication::processEvents();
            maxStallMs = std::max(maxStallMs, t.elapsed());
        }
        QVERIFY2(maxStallMs < 350, qPrintable(QStringLiteral("maxStallMs=%1").arg(maxStallMs)));

        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&host, QStringLiteral("stage_panel_narrow_480x720"));
        QVERIFY2(lint.ok, qPrintable(lint.summary()));
        QVERIFY(host.grab().save(QDir(qaDir).filePath(QStringLiteral("stage_panel_narrow_480x720.png"))));
    }

    // Verify optional panel inside AiChatSessionPane is hidden when no work_packages[] exist
    {
        AiStandaloneMainWindow win;
        win.resize(960, 720);
        win.show();
        QTest::qWait(30);
        AiChatSessionPane *pane = win.chatDock()->activeSessionPane();
        QVERIFY(pane != nullptr);
        QVERIFY(pane->stageProgressPanel() != nullptr);
        QVERIFY(!pane->stageProgressPanel()->isVisible());
        win.close();
    }
}

void tst_AiWorkbenchUi::testW9StageProgressPanelLiveSyncInChatPane()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString briefDir = tmp.filePath(QStringLiteral("00_Brief"));
    QDir().mkpath(briefDir);
    const QString twinPath = QDir(briefDir).filePath(QStringLiteral("project_twin.json"));

    AiBuildingIr ir;
    ir.schemaVersion = 1;
    ir.domain = QStringLiteral("mech_assembly_v1");
    ir.project.code = QStringLiteral("UI-SYNC");
    ir.project.name = QStringLiteral("Stage Sync Test");
    AiWorkPackageSpec p1;
    p1.id = QStringLiteral("pkg_frame");
    p1.title = QStringLiteral("Frame");
    p1.ownerScope = QStringLiteral("frame");
    p1.status = QStringLiteral("verified");
    AiWorkPackageSpec p2;
    p2.id = QStringLiteral("pkg_docs");
    p2.title = QStringLiteral("Docs");
    p2.ownerScope = QStringLiteral("docs");
    p2.dependsOn = {QStringLiteral("pkg_frame")};
    p2.status = QStringLiteral("verified");
    ir.workPackages = {p1, p2};
    QVERIFY(ir.saveToFile(twinPath));

    AiStandaloneMainWindow win;
    win.resize(960, 720);
    win.show();
    QTest::qWait(30);
    AiChatSessionPane *pane = win.chatDock()->activeSessionPane();
    QVERIFY(pane != nullptr);
    QVERIFY(pane->stageProgressPanel() != nullptr);
    QVERIFY(!pane->stageProgressPanel()->isVisible());

    pane->attachLocalFolders(QStringList{tmp.path()});
    QTest::qWait(40);
    QCOMPARE(pane->stageProgressPanel()->packageCount(), 2);
    QVERIFY(pane->stageProgressPanel()->isVisible());

    emit pane->stageProgressPanel()->restartStageRequested(QStringLiteral("pkg_frame"));
    QTest::qWait(30);

    AiBuildingIr after;
    QVERIFY(AiBuildingIr::loadFromFile(twinPath, after));
    QCOMPARE(after.workPackages.at(0).status, QStringLiteral("stale"));
    QCOMPARE(after.workPackages.at(1).status, QStringLiteral("stale"));
    bool foundPrefill = false;
    for (QPlainTextEdit *ed : pane->findChildren<QPlainTextEdit *>()) {
        if (ed->toPlainText().contains(QStringLiteral("pkg_frame"))) {
            foundPrefill = true;
            ed->clear();
        }
    }
    for (QTextEdit *ed : pane->findChildren<QTextEdit *>()) {
        if (ed->toPlainText().contains(QStringLiteral("pkg_frame"))) {
            foundPrefill = true;
            ed->clear();
        }
    }
    QVERIFY(foundPrefill);
    win.close();
}

QTEST_MAIN(tst_AiWorkbenchUi)
#include "tst_AiWorkbenchUi.moc"
