#include "AiArtifactPreviewPane.h"
#include "AiDwgEngine.h"
#include "AiFirstRunWizard.h"
#include "AiHostBridge.h"
#include "AiSettingsDialog.h"
#include "AiStandaloneHostBridge.h"
#include "AiStandaloneMainWindow.h"
#include "AiTestFixtures.h"
#include "AiWorkspaceExplorer.h"

#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPdfWriter>
#include <QSettings>
#include <QSignalSpy>
#include <QSplitter>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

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
                                              QJsonArray{QJsonArray{value}}, &err);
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

QTEST_MAIN(tst_AiWorkbenchUi)
#include "tst_AiWorkbenchUi.moc"
