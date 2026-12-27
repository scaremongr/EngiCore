// Regression tests for the 1.0.1 stabilization release. Every test reproduces a defect found in the
// 1.0.0 audit; synthetic data and temporary folders only.
#include "AiAgentService.h"
#include "AiDwgEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"
#include "AiTestFixtures.h"
#include "artifacts/AiDraftTransaction.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiModelTransport.h"

#ifdef AICORE_HAS_UI
#include "AiChatSessionPane.h"
#include <QAbstractButton>
#include <QApplication>
#include <QMessageBox>
#endif

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

namespace {

[[maybe_unused]] AiRecordedTurn textTurn(const QString &id, const QString &text)
{
    AiRecordedTurn t;
    t.responseId = id;
    t.response.ok = true;
    t.response.content = text;
    t.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                 {QStringLiteral("content"), text}};
    return t;
}

[[maybe_unused]] AiRecordedTurn toolTurn(const QString &id, const QString &tool, const QJsonObject &args)
{
    AiRecordedTurn t;
    t.responseId = id;
    t.response.ok = true;
    AiToolCall tc;
    tc.id = QStringLiteral("call_") + id;
    tc.name = tool;
    tc.arguments = args;
    t.response.toolCalls = {tc};
    t.response.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), QString()},
        {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{
            {QStringLiteral("id"), tc.id},
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"), QJsonObject{
                {QStringLiteral("name"), tool},
                {QStringLiteral("arguments"),
                 QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))}}}}}}};
    return t;
}

bool writeBytes(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(data) == data.size();
}

QByteArray readBytes(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
}

/// Publishes a file through an argument key the undo journal has to discover by itself, and reads a
/// record that carries the confidentiality flag.
class V101ToolProvider final : public IAiToolProvider
{
public:
    QString providerId() const override { return QStringLiteral("v101_provider"); }
    QJsonArray toolDefinitions() const override
    {
        const QJsonObject str{{QStringLiteral("type"), QStringLiteral("string")}};
        return QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("v101_publish_album")},
                        {QStringLiteral("description"), QStringLiteral("Publishes a synthetic album.")},
                        {QStringLiteral("readOnly"), false},
                        {QStringLiteral("category"), QStringLiteral("cad_office")},
                        {QStringLiteral("inputSchema"), QJsonObject{
                            {QStringLiteral("type"), QStringLiteral("object")},
                            {QStringLiteral("properties"), QJsonObject{
                                {QStringLiteral("output_pdf"), str}, {QStringLiteral("output_dir"), str}}}}}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("v101_read_card")},
                        {QStringLiteral("description"), QStringLiteral("Reads a synthetic project card.")},
                        {QStringLiteral("readOnly"), true},
                        {QStringLiteral("category"), QStringLiteral("analysis")},
                        {QStringLiteral("inputSchema"), QJsonObject{
                            {QStringLiteral("type"), QStringLiteral("object")},
                            {QStringLiteral("properties"), QJsonObject{{QStringLiteral("name"), str}}}}}}};
    }
    QHash<QString, QSet<QString>> toolGroups() const override
    {
        return {{QStringLiteral("v101_group"),
                 {QStringLiteral("v101_publish_album"), QStringLiteral("v101_read_card")}}};
    }
    QSet<QString> detectToolGroups(const QString &, const QStringList &) const override
    {
        return {QStringLiteral("v101_group")};
    }
    bool handlesTool(const QString &n) const override
    {
        return n == QLatin1String("v101_publish_album") || n == QLatin1String("v101_read_card");
    }
    QJsonObject executeTool(const QString &n, const QJsonObject &args) override
    {
        if (n == QLatin1String("v101_read_card")) {
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("result"), QJsonObject{{QStringLiteral("is_confidential"), true},
                                                                      {QStringLiteral("title"), QStringLiteral("card")}}}};
        }
        ++publishCalls;
        QString out = args.value(QStringLiteral("output_pdf")).toString();
        if (out.isEmpty()) {
            out = QDir(args.value(QStringLiteral("output_dir")).toString()).filePath(QStringLiteral("sheet_1.pdf"));
        }
        writeBytes(out, "NEW ALBUM");
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("result"), QJsonObject{{QStringLiteral("output_path"), out}}}};
    }
    int publishCalls = 0;
};

#ifdef AICORE_HAS_UI
/// Answers every modal question box and remembers its text.
class ModalAnswerer : public QObject
{
public:
    explicit ModalAnswerer(QMessageBox::StandardButton answer)
    {
        mTimer.setInterval(10);
        connect(&mTimer, &QTimer::timeout, this, [this, answer]() {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            texts.append(box->text() + QLatin1Char('\n') + box->informativeText() + QLatin1Char('\n') + box->detailedText());
            if (QAbstractButton *b = box->button(answer)) b->click();
            else box->reject();
        });
        mTimer.start();
    }
    QStringList texts;

private:
    QTimer mTimer;
};

AiSettingsData mockSettings()
{
    AiProviderProfile prof;
    prof.id = QStringLiteral("v101_mock");
    prof.provider = AiProviderType::Ollama;
    prof.baseUrl = QStringLiteral("http://localhost:11434/v1");
    prof.model = QStringLiteral("mock");
    AiSettingsData settings;
    settings.profiles = {prof};
    settings.activeProfileIndex = 0;
    return settings;
}

bool runTurns(AiChatSessionPane &pane, const QList<AiRecordedTurn> &turns)
{
    pane.setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(turns));
    pane.submitPromptText(QStringLiteral("Выполни задание"), true);
    const bool done = QTest::qWaitFor([&]() { return !pane.isBusy(); }, 20000);
    for (const AiToolLogEntry &e : pane.toolLogs()) {
        if (!e.ok) qInfo().noquote() << "tool refused:" << e.toolName << e.shortError;
    }
    return done;
}

/// A console stand-in that only leaves a mark when it is started.
QString makeMockConsole(const QString &dir, QString &markOut)
{
    markOut = QDir(dir).filePath(QStringLiteral("console_started.txt"));
#ifdef Q_OS_WIN
    const QString exe = QDir(dir).filePath(QStringLiteral("mock_console.cmd"));
    writeBytes(exe, QStringLiteral("@echo off\r\necho started> \"%1\"\r\nexit /b 0\r\n")
                        .arg(QDir::toNativeSeparators(markOut)).toUtf8());
#else
    const QString exe = QDir(dir).filePath(QStringLiteral("mock_console.sh"));
    writeBytes(exe, QStringLiteral("#!/bin/sh\necho started > '%1'\nexit 0\n").arg(markOut).toUtf8());
    QFile::setPermissions(exe, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
#endif
    return QDir::toNativeSeparators(exe);
}
#endif

} // namespace

class tst_AiStabilization101 : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();

    void testJournalNeverDeletesFilesItDidNotSeeCreated();
#ifdef AICORE_HAS_UI
    void testAskModeConfirmsWritesAndHonoursRefusal();
    void testAskModeCoversDelegatedWrites();
    void testUndoRestoresFileOverwrittenThroughAnyOutputKey();
    void testUndoRemovesNewFilesAndKeepsForeignOnes();
    void testConfidentialToolResultStopsCloudRequests();
    void testPlanModeAsksBeforeRunningAutocadScript();
    void testScheduledPlanRunNeverStartsAutocadScript();
    void testModelCannotChooseTheConsoleProgram();
#endif
};

void tst_AiStabilization101::initTestCase()
{
    AiHostRegistry::setHost(nullptr);
}

void tst_AiStabilization101::testJournalNeverDeletesFilesItDidNotSeeCreated()
{
    QTemporaryDir tmp;
    const QString old = tmp.filePath(QStringLiteral("album.pdf"));
    QVERIFY(writeBytes(old, "OVERWRITTEN BY TOOL"));

    // A tool reports an output that was never announced before the write.
    AiTurnFileRollbackJournal j;
    QVERIFY(j.beginTurn(tmp.filePath(QStringLiteral("journal"))));
    j.recordTouchedPath(old, QStringLiteral("publish_dwg_album"));

    QStringList restored, deleted;
    QString err;
    QVERIFY2(!j.rollbackAll(restored, deleted, &err), "an unrecoverable file must be reported, not hidden");
    QVERIFY2(QFileInfo::exists(old), "undo deleted a file that may have existed before the turn");
    QVERIFY(deleted.isEmpty());
    QVERIFY2(err.contains(QStringLiteral("album.pdf")), qPrintable(err));
}

#ifdef AICORE_HAS_UI
void tst_AiStabilization101::testAskModeConfirmsWritesAndHonoursRefusal()
{
    QTemporaryDir tmp;
    const QString note = tmp.filePath(QStringLiteral("note.txt"));
    QVERIFY(writeBytes(note, "ORIGINAL"));
    const QJsonObject args{{QStringLiteral("file_path"), note}, {QStringLiteral("content"), QStringLiteral("CHANGED")}};

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::AskBeforeWrite);
    pane.attachLocalFolders({tmp.path()});
    {
        ModalAnswerer no(QMessageBox::No);
        QVERIFY(runTurns(pane, {toolTurn(QStringLiteral("r1"), QStringLiteral("list_attached_folder"), {}),
                                toolTurn(QStringLiteral("w1"), QStringLiteral("write_workspace_file"), args),
                                textTurn(QStringLiteral("e1"), QStringLiteral("Понял, не меняю."))}));
        QCOMPARE(readBytes(note), QByteArray("ORIGINAL"));
        QCOMPARE(no.texts.size(), 1); // reading asks nothing
        QVERIFY2(no.texts.first().contains(QStringLiteral("note.txt")), qPrintable(no.texts.first()));
        QVERIFY(!pane.toolLogs().isEmpty());
        QVERIFY2(!pane.toolLogs().last().ok, "a refused action must reach the model as a failure");
        QVERIFY(!pane.hasUndoableTurnFileChanges());
    }
    {
        ModalAnswerer yes(QMessageBox::Yes);
        QVERIFY(runTurns(pane, {toolTurn(QStringLiteral("w2"), QStringLiteral("write_workspace_file"), args),
                                textTurn(QStringLiteral("e2"), QStringLiteral("Готово."))}));
        QCOMPARE(yes.texts.size(), 1);
        QCOMPARE(readBytes(note), QByteArray("CHANGED"));
    }
    QVERIFY(pane.undoLastTurnFileChanges());
    QCOMPARE(readBytes(note), QByteArray("ORIGINAL"));
}

void tst_AiStabilization101::testAskModeCoversDelegatedWrites()
{
    QTemporaryDir tmp;
    const QString note = tmp.filePath(QStringLiteral("note.txt"));
    QVERIFY(writeBytes(note, "ORIGINAL"));

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::AskBeforeWrite);
    pane.attachLocalFolders({tmp.path()});
    ModalAnswerer no(QMessageBox::No);
    QVERIFY(runTurns(pane, {
        toolTurn(QStringLiteral("d1"), QStringLiteral("delegate_engineering_task"),
                 QJsonObject{{QStringLiteral("title"), QStringLiteral("Правка")},
                             {QStringLiteral("task"), QStringLiteral("Перепиши note.txt")},
                             {QStringLiteral("allow_writes"), true}}),
        toolTurn(QStringLiteral("d2"), QStringLiteral("write_workspace_file"),
                 QJsonObject{{QStringLiteral("file_path"), note}, {QStringLiteral("content"), QStringLiteral("CHANGED")}}),
        textTurn(QStringLiteral("d3"), QStringLiteral("Подзадача закончена.")),
        textTurn(QStringLiteral("d4"), QStringLiteral("Готово."))}));
    QVERIFY2(!no.texts.isEmpty(), "a write inside a delegated task was not confirmed");
    QCOMPARE(readBytes(note), QByteArray("ORIGINAL"));
}

void tst_AiStabilization101::testUndoRestoresFileOverwrittenThroughAnyOutputKey()
{
    QTemporaryDir tmp;
    const QString album = tmp.filePath(QStringLiteral("album.pdf"));
    QVERIFY(writeBytes(album, "SIGNED ALBUM"));

    AiAgentService svc;
    V101ToolProvider provider;
    svc.addToolProvider(&provider);
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
    pane.attachLocalFolders({tmp.path()});
    QVERIFY(runTurns(pane, {toolTurn(QStringLiteral("p1"), QStringLiteral("v101_publish_album"),
                                     QJsonObject{{QStringLiteral("output_pdf"), album}}),
                            textTurn(QStringLiteral("p2"), QStringLiteral("Готово."))}));
    QCOMPARE(provider.publishCalls, 1);
    QCOMPARE(readBytes(album), QByteArray("NEW ALBUM"));
    pane.undoLastTurnFileChanges();
    QCOMPARE(readBytes(album), QByteArray("SIGNED ALBUM"));
}

void tst_AiStabilization101::testUndoRemovesNewFilesAndKeepsForeignOnes()
{
    QTemporaryDir tmp;
    const QString outDir = tmp.filePath(QStringLiteral("out"));
    const QString sheet = QDir(outDir).filePath(QStringLiteral("sheet_1.pdf"));

    AiAgentService svc;
    V101ToolProvider provider;
    svc.addToolProvider(&provider);
    const QList<AiRecordedTurn> turns{
        toolTurn(QStringLiteral("n1"), QStringLiteral("v101_publish_album"), QJsonObject{{QStringLiteral("output_dir"), outDir}}),
        textTurn(QStringLiteral("n2"), QStringLiteral("Готово."))};
    {
        // New folder, new file: undo removes the file.
        AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
        pane.attachLocalFolders({tmp.path()});
        QVERIFY(runTurns(pane, turns));
        QVERIFY(QFileInfo::exists(sheet));
        QString summary;
        QVERIFY2(pane.undoLastTurnFileChanges(&summary), qPrintable(summary));
        QVERIFY(!QFileInfo::exists(sheet));
    }
    {
        // The folder already held a sheet with that name: undo must not leave the user without a file.
        QVERIFY(writeBytes(sheet, "OLD SHEET"));
        AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
        pane.attachLocalFolders({tmp.path()});
        QVERIFY(runTurns(pane, turns));
        pane.undoLastTurnFileChanges();
        QCOMPARE(readBytes(sheet), QByteArray("OLD SHEET"));
    }
}

void tst_AiStabilization101::testConfidentialToolResultStopsCloudRequests()
{
    AiAgentService svc;
    V101ToolProvider provider;
    svc.addToolProvider(&provider);
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::PlanStaging);

    AiProviderProfile cloud;
    cloud.id = QStringLiteral("v101_cloud");
    cloud.provider = AiProviderType::OpenAI;
    cloud.baseUrl = QStringLiteral("https://llm.example.com/v1");
    cloud.model = QStringLiteral("mock");
    const QJsonArray msgs{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                      {QStringLiteral("content"), QStringLiteral("Привет")}}};
    auto allowed = [&]() {
        QJsonArray out;
        AiChatOptions opts;
        return pane.prepareProtectedOutbound(QStringLiteral("chat"), cloud, msgs, 0, out, opts, nullptr, false);
    };
    const bool before = allowed();
    QVERIFY(runTurns(pane, {toolTurn(QStringLiteral("c1"), QStringLiteral("v101_read_card"), {}),
                            textTurn(QStringLiteral("c2"), QStringLiteral("Прочитал."))}));
    QVERIFY2(pane.mSessionHasConfidentialRecord, "the live route ignored is_confidential in a tool result");
    if (before) {
        QVERIFY2(!allowed(), "a cloud request left after a confidential record had been read");
    }
}

void tst_AiStabilization101::testPlanModeAsksBeforeRunningAutocadScript()
{
    QTemporaryDir tmp;
    QTemporaryDir bin;
    QString mark;
    qputenv("AUTOCAD_CORE_CONSOLE", makeMockConsole(bin.path(), mark).toLocal8Bit());
    const auto restoreEnv = qScopeGuard([]() { qunsetenv("AUTOCAD_CORE_CONSOLE"); });

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::PlanStaging);
    pane.attachLocalFolders({tmp.path()});
    const QList<AiRecordedTurn> turns{
        toolTurn(QStringLiteral("a1"), QStringLiteral("run_autocad_script"),
                 QJsonObject{{QStringLiteral("script_content"), QStringLiteral("(startapp \"cmd\")\n")}}),
        textTurn(QStringLiteral("a2"), QStringLiteral("Готово."))};
    {
        ModalAnswerer no(QMessageBox::No);
        QVERIFY(runTurns(pane, turns));
        QVERIFY2(!QFileInfo::exists(mark), "the script ran before the user approved it");
        QCOMPARE(no.texts.size(), 1);
        QVERIFY2(no.texts.first().contains(QStringLiteral("startapp")), "the user must see the script itself");
    }
    {
        ModalAnswerer yes(QMessageBox::Yes);
        QVERIFY(runTurns(pane, turns));
        QVERIFY(QFileInfo::exists(mark));
    }
}

void tst_AiStabilization101::testScheduledPlanRunNeverStartsAutocadScript()
{
    QTemporaryDir tmp;
    QTemporaryDir bin;
    QString mark;
    qputenv("AUTOCAD_CORE_CONSOLE", makeMockConsole(bin.path(), mark).toLocal8Bit());
    const auto restoreEnv = qScopeGuard([]() { qunsetenv("AUTOCAD_CORE_CONSOLE"); });

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::PlanStaging);
    pane.attachLocalFolders({tmp.path()});
    pane.setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
        toolTurn(QStringLiteral("s1"), QStringLiteral("run_autocad_script"),
                 QJsonObject{{QStringLiteral("script_content"), QStringLiteral("REGEN\n")}}),
        textTurn(QStringLiteral("s2"), QStringLiteral("Готово."))}));
    ModalAnswerer nobody(QMessageBox::Yes);
    QVERIFY(pane.launchScheduledPrompt(QStringLiteral("sch"), QStringLiteral("Ночная проверка"),
                                       QStringLiteral("02:00"), QStringLiteral("Проверь чертежи")));
    QVERIFY(QTest::qWaitFor([&]() { return !pane.isBusy(); }, 20000));
    QVERIFY2(!QFileInfo::exists(mark), "an unattended run started a script nobody approved");
    QVERIFY2(nobody.texts.isEmpty(), "an unattended run must not stop on a dialog");
}

void tst_AiStabilization101::testModelCannotChooseTheConsoleProgram()
{
    QTemporaryDir tmp;
    QString mark;
    const QString program = makeMockConsole(tmp.path(), mark); // a file the model could have written itself

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
    pane.attachLocalFolders({tmp.path()});
    QVERIFY(runTurns(pane, {
        toolTurn(QStringLiteral("x1"), QStringLiteral("run_autocad_script"),
                 QJsonObject{{QStringLiteral("script_content"), QStringLiteral("REGEN\n")},
                             {QStringLiteral("autocad_console_path"), program}}),
        textTurn(QStringLiteral("x2"), QStringLiteral("Готово."))}));
    QVERIFY2(!QFileInfo::exists(mark), "a program chosen by the model was started");
    QVERIFY(!pane.toolLogs().isEmpty());
    QVERIFY(!pane.toolLogs().last().ok);
}
#endif

QTEST_MAIN(tst_AiStabilization101)
#include "tst_AiStabilization101.moc"
