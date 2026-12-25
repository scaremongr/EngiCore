#include "AiAgentService.h"
#include "AiCliSubscriptionBackend.h"
#include "AiHostBridge.h"
#include "AiLlmClient.h"
#include "AiTestFixtures.h"
#include "artifacts/AiDraftTransaction.h"
#include "artifacts/AiWorkspaceOverlay.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiEditSelfVerificationGate.h"
#include "runtime/AiModelTransport.h"
#include "runtime/AiRunContext.h"
#include "runtime/AiToolCatalog.h"

#ifdef AICORE_HAS_UI
#include "AiAgentTelemetryBar.h"
#include "AiChatSessionPane.h"
#include "AiPlanReviewDialog.h"
#endif

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

namespace {

AiLlmResponse makeTextResponse(const QString &text,
                               const QString &reasoning = QString(),
                               const QString &cliSessionId = QString())
{
    AiLlmResponse r;
    r.ok = true;
    r.content = text;
    r.reasoning = reasoning;
    r.cliSessionId = cliSessionId;
    r.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), text}
    };
    return r;
}

AiLlmResponse makeToolResponse(const QString &callId,
                               const QString &toolName,
                               const QJsonObject &args,
                               const QString &cliSessionId = QString())
{
    AiLlmResponse r;
    r.ok = true;
    r.cliSessionId = cliSessionId;
    AiToolCall tc;
    tc.id = callId;
    tc.name = toolName;
    tc.arguments = args;
    r.toolCalls.append(tc);
    r.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), QString()},
        {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{
            {QStringLiteral("id"), callId},
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"), QJsonObject{
                {QStringLiteral("name"), toolName},
                {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))}
            }}
        }}}
    };
    return r;
}

QByteArray makeTinyPngBytes()
{
    QImage img(16, 16, QImage::Format_ARGB32);
    img.fill(QColor(30, 120, 210));
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return out;
}

/// Mock IAiToolProvider returning a synthetic _vision_images payload for S2-01 tests.
class VisionMockToolProvider final : public IAiToolProvider
{
public:
    QString providerId() const override { return QStringLiteral("wave4_vision_mock"); }
    QSet<QString> coreToolNames() const override { return {QStringLiteral("mock_render_preview")}; }
    QHash<QString, QSet<QString>> toolGroups() const override
    {
        return {{QStringLiteral("vision_mock"), {QStringLiteral("mock_render_preview")}}};
    }
    QJsonArray toolDefinitions() const override
    {
        return QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("mock_render_preview")},
                {QStringLiteral("description"), QStringLiteral("Returns a synthetic PNG vision preview.")},
                {QStringLiteral("readOnly"), true},
                {QStringLiteral("inputSchema"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), QJsonObject{
                        {QStringLiteral("label"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
                    }}
                }}
            }
        };
    }
    bool handlesTool(const QString &toolName) const override
    {
        return toolName == QLatin1String("mock_render_preview");
    }
    QJsonObject executeTool(const QString &toolName, const QJsonObject &arguments) override
    {
        if (toolName != QLatin1String("mock_render_preview")) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("unknown")}};
        }
        const QString b64 = QString::fromLatin1(makeTinyPngBytes().toBase64());
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("label"), arguments.value(QStringLiteral("label")).toString(QStringLiteral("preview"))},
                {QStringLiteral("_vision_images"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("label"), QStringLiteral("Mock CAD Preview")},
                        {QStringLiteral("data_url"), QStringLiteral("data:image/png;base64,") + b64}
                    }
                }}
            }}
        };
    }
};

} // namespace

class tst_AiWave4Product : public QObject
{
    Q_OBJECT

private slots:
    void testS201RunnerVisionImagesCotRecoveryAndDeliveryReason();
    void testS202OverlayConsolidatedStagedChangesAndNoOpFilter();
#ifdef AICORE_HAS_UI
    void testS201LiveChatDefaultCoreRunnerDelegateQuotaAndHonesty();
    void testS202PlanStagingConsolidationLocalAndEdmsHostProvider();
#endif
};

void tst_AiWave4Product::testS201RunnerVisionImagesCotRecoveryAndDeliveryReason()
{
    VisionMockToolProvider provider;
    AiHostRegistry::registerToolProvider(&provider);
    auto unreg = qScopeGuard([&]() { AiHostRegistry::unregisterToolProvider(&provider); });
    AiAgentService svc;

    // 1. Runner emits vision_images in tool_executed payload + delivery_reason on completion
    {
        AiToolExecutionContext ctx = AiToolExecutionContext::makeReadOnly(QStringLiteral("cli_headless"), false);
        const AiRunContext runCtx = AiRunContext::create(
            QStringLiteral("cli_headless"), ctx, QStringLiteral("w4"), QStringLiteral("s201"), QStringLiteral("s201_vis"));

        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::All;
        cfg.profile.supportsVision = true;

        AiRecordedTurn t1;
        t1.responseId = QStringLiteral("s201_t1");
        t1.response = makeToolResponse(QStringLiteral("c_vis"), QStringLiteral("mock_render_preview"),
                                       QJsonObject{{QStringLiteral("label"), QStringLiteral("sheet_1")}});
        AiRecordedTurn t2;
        t2.responseId = QStringLiteral("s201_t2");
        t2.response = makeTextResponse(QStringLiteral("Превью проанализировано."));

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2});
        AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});

        int observedVisionCount = 0;
        QString observedCompletedReason;
        auto guard = std::make_shared<int>(1);
        runner.addObserver(guard, [&](const AiAgentEvent &ev) {
            if (ev.kind == QLatin1String("tool_executed")) {
                observedVisionCount = ev.payload.value(QStringLiteral("vision_images")).toArray().size();
            } else if (ev.kind == QLatin1String("completed")) {
                observedCompletedReason = ev.payload.value(QStringLiteral("delivery_reason")).toString();
            }
        });

        runner.start(0, QStringLiteral("Отрендери превью"));
        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QCOMPARE(observedVisionCount, 1);
        QCOMPARE(runner.deliveryStatus(), AiRunDeliveryStatus::Answer);
        QVERIFY(!runner.lastDeliveryReason().isEmpty());
        QCOMPARE(observedCompletedReason, runner.lastDeliveryReason());
    }

    // 2. Empty response fails honestly with deliveryStatus == Error and non-empty lastDeliveryReason
    {
        AiToolExecutionContext ctx = AiToolExecutionContext::makeReadOnly(QStringLiteral("cli_headless"), false);
        const AiRunContext runCtx = AiRunContext::create(
            QStringLiteral("cli_headless"), ctx, QStringLiteral("w4"), QStringLiteral("s201"), QStringLiteral("s201_empty"));

        AiAgentRunnerConfig cfg;
        cfg.maxDegenerateRetries = 0;

        AiRecordedTurn tEmpty;
        tEmpty.responseId = QStringLiteral("s201_empty_1");
        tEmpty.response = makeTextResponse(QString());

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{tEmpty});
        AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});
        runner.start(0, QStringLiteral("Пустой ответ"));

        QCOMPARE(runner.state(), AiAgentRunState::Failed);
        QCOMPARE(runner.deliveryStatus(), AiRunDeliveryStatus::Error);
        QCOMPARE(runner.lastDeliveryReason(), QStringLiteral("empty_output_rejected"));
    }
}

#ifdef AICORE_HAS_UI
void tst_AiWave4Product::testS201LiveChatDefaultCoreRunnerDelegateQuotaAndHonesty()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    VisionMockToolProvider visProvider;
    AiHostRegistry::registerToolProvider(&visProvider);
    auto unreg = qScopeGuard([&]() { AiHostRegistry::unregisterToolProvider(&visProvider); });
    AiAgentService svc;

    AiProviderProfile prof;
    prof.id = QStringLiteral("s201_live_mock");
    prof.provider = AiProviderType::Ollama;
    prof.baseUrl = QStringLiteral("http://localhost:11434/v1");
    prof.model = QStringLiteral("mock-live");
    prof.supportsVision = true;
    AiSettingsData settings;
    settings.profiles = {prof};
    settings.activeProfileIndex = 0;

    // 1. Default AiChatSessionPane has mForceCoreRunnerOnLiveChat == true, executes delegate_engineering_task
    //    AND forwards vision_images in live chat through AiAgentRunner + AiProtectedChatTransport!
    {
        const QString outXlsx = tmp.filePath(QStringLiteral("live_delegated.xlsx"));
        AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::Autonomous);
        QCOMPARE(pane.useCoreAgentRunner(), true);
        QCOMPARE(pane.forceCoreRunnerOnLiveChat(), true);
        pane.attachLocalFolders({tmp.path()});

        int callCount = 0;
        pane.llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &msgs, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++callCount;
                const QString sysText = msgs.isEmpty()
                    ? QString()
                    : msgs.first().toObject().value(QStringLiteral("content")).toString();
                const bool isSubagent = sysText.contains(QStringLiteral("Не предполагай конкретную отрасль"));
                if (isSubagent) {
                    // Subagent call 1 -> build_excel_pro; call 2 -> summary JSON
                    const bool alreadyHasTool = msgs.size() >= 3 &&
                        msgs.last().toObject().value(QStringLiteral("role")).toString() == QLatin1String("tool");
                    if (!alreadyHasTool) {
                        deliver(makeToolResponse(QStringLiteral("sub_xls_1"), QStringLiteral("build_excel_pro"), QJsonObject{
                            {QStringLiteral("title"), QStringLiteral("Live Subagent Calc")},
                            {QStringLiteral("output_path"), outXlsx},
                            {QStringLiteral("sheets"), QJsonArray{
                                QJsonObject{
                                    {QStringLiteral("name"), QStringLiteral("Calc")},
                                    {QStringLiteral("headers"), QJsonArray{QStringLiteral("Param"), QStringLiteral("Value")}},
                                    {QStringLiteral("rows"), QJsonArray{QJsonArray{QStringLiteral("Load_kW"), 18.5}}}
                                }
                            }}
                        }));
                    } else {
                        deliver(makeTextResponse(QStringLiteral("{\"summary\":\"Создан расчётный файл live_delegated.xlsx\",\"findings_count\":1}")));
                    }
                    return;
                }

                // Parent agent calls: 1 -> mock_render_preview (vision), 2 -> delegate_engineering_task, 3 -> final answer
                if (callCount == 1) {
                    deliver(makeToolResponse(QStringLiteral("p_vis_1"), QStringLiteral("mock_render_preview"),
                                             QJsonObject{{QStringLiteral("label"), QStringLiteral("live_preview")}}));
                } else if (callCount == 2) {
                    deliver(makeToolResponse(QStringLiteral("p_del_1"), QStringLiteral("delegate_engineering_task"), QJsonObject{
                        {QStringLiteral("title"), QStringLiteral("Сборка расчётной таблицы")},
                        {QStringLiteral("task"), QStringLiteral("Создай Excel таблицу расчёта нагрузок")},
                        {QStringLiteral("allow_writes"), true},
                        {QStringLiteral("tool_groups"), QJsonArray{QStringLiteral("excel")}}
                    }));
                } else {
                    deliver(makeTextResponse(QStringLiteral("Делегирование и визуальная проверка завершены успешно.")));
                }
            });

        pane.submitPromptText(QStringLiteral("Сделай превью и делегируй расчёт таблицы"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane.isBusy(), 15000);

        QVERIFY(pane.coreAgentRunner() != nullptr);
        QCOMPARE(pane.coreAgentRunner()->state(), AiAgentRunState::Completed);
        QVERIFY2(QFileInfo::exists(outXlsx), qPrintable(QStringLiteral("Expected delegated xlsx at %1").arg(outXlsx)));

        bool sawVisionLogWithImage = false;
        bool sawDelegateOk = false;
        for (const AiToolLogEntry &entry : pane.toolLogs()) {
            if (entry.toolName == QLatin1String("mock_render_preview")) {
                sawVisionLogWithImage = entry.ok && !entry.images.isEmpty();
            }
            if (entry.toolName == QLatin1String("delegate_engineering_task")) {
                sawDelegateOk = entry.ok;
            }
        }
        QVERIFY2(sawVisionLogWithImage, "vision_images must be forwarded into extractToolVisualsAndFiles");
        QVERIFY2(sawDelegateOk, "delegate_engineering_task must execute cleanly in default live chat");
        QVERIFY(!pane.lastDeliveryReason().isEmpty());
    }

    // 2. QUOTA01 stateful CLI-resume inside AiProtectedChatTransport across multi-turn live chat
    //    (Turn 1 cold-starts and captures cliSessionId; Turn 2 resumes with delta messages; subagent does NOT clobber it;
    //     error turn resets stateful CLI session)
    {
        AiProviderProfile cliProf;
        cliProf.id = QStringLiteral("s201_cli_codex");
        cliProf.provider = AiProviderType::CodexCli;
        cliProf.model = QStringLiteral("gpt-5.4");
        AiSettingsData cliSettings;
        cliSettings.profiles = {cliProf};
        cliSettings.activeProfileIndex = 0;

        AiChatSessionPane cliPane(&svc, nullptr, cliSettings, false, AiExecutionMode::Autonomous);
        cliPane.attachLocalFolders({tmp.path()});

        struct CapturedCliReq {
            bool stateful = false;
            QString resumeId;
            int deltaCount = 0;
        };
        QList<CapturedCliReq> captured;
        int cliStep = 0;

        cliPane.llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &opts,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++cliStep;
                captured.append(CapturedCliReq{opts.cliStatefulSession, opts.cliResumeSessionId, static_cast<int>(opts.cliDeltaMessages.size())});
                if (cliStep == 1) {
                    // Cold-start returns a tool call + cliSessionId
                    deliver(makeToolResponse(QStringLiteral("cli_t1"), QStringLiteral("list_attached_folder"),
                                             QJsonObject{}, QStringLiteral("sess_quota_01")));
                } else if (cliStep == 2) {
                    // Resumed turn inside same runner completes
                    deliver(makeTextResponse(QStringLiteral("Каталог просмотрен."), QString(), QStringLiteral("sess_quota_01")));
                } else if (cliStep == 3) {
                    // Error turn invalidates stateful CLI session
                    AiLlmResponse errResp;
                    errResp.ok = false;
                    errResp.error = QStringLiteral("CLI temporary error");
                    deliver(errResp);
                } else {
                    // Cold-start again after error
                    deliver(makeTextResponse(QStringLiteral("Восстановлено."), QString(), QStringLiteral("sess_quota_02")));
                }
            });

        cliPane.submitPromptText(QStringLiteral("Покажи файлы"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!cliPane.isBusy(), 15000);
        QCOMPARE(captured.size(), 2);
        QVERIFY(captured.at(0).stateful);
        QVERIFY(captured.at(0).resumeId.isEmpty());
        QVERIFY(captured.at(1).stateful);
        QCOMPARE(captured.at(1).resumeId, QStringLiteral("sess_quota_01"));
        QVERIFY(captured.at(1).deltaCount >= 1);

        // Next turn fails -> must reset mCliSessionId so subsequent turn cold-starts cleanly
        cliPane.submitPromptText(QStringLiteral("Вызови ошибку"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!cliPane.isBusy(), 15000);
        QCOMPARE(captured.size(), 3);
        QCOMPARE(captured.at(2).resumeId, QStringLiteral("sess_quota_01"));
        QCOMPARE(cliPane.lastDeliveryStatus(), AiRunDeliveryStatus::Error);

        cliPane.submitPromptText(QStringLiteral("Повторить после ошибки"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!cliPane.isBusy(), 15000);
        QCOMPARE(captured.size(), 4);
        QVERIFY(captured.at(3).stateful);
        QVERIFY2(captured.at(3).resumeId.isEmpty(), "Failed CLI turn must invalidate stateful session id");
    }

    // 3. Streaming reasoning delta + CoT loop recovery + honest failed edit delivery status
    {
        AiChatSessionPane cotPane(&svc, nullptr, settings, false, AiExecutionMode::Autonomous);
        cotPane.attachLocalFolders({tmp.path()});

        int cotStep = 0;
        cotPane.llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++cotStep;
                if (cotStep == 1) {
                    // Emit repeated reasoning loop chunks through AiLlmClient signal -> triggers AiAgentRunner CoT watchdog!
                    const QString repeatedChunk = QStringLiteral("Wait, let me double check the exact same step again without acting. ");
                    for (int i = 0; i < 65; ++i) {
                        emit cotPane.llmClient()->streamReasoningDelta(repeatedChunk);
                    }
                    AiLlmResponse abortedResp;
                    abortedResp.ok = false;
                    abortedResp.error = QStringLiteral("aborted");
                    deliver(abortedResp);
                } else {
                    deliver(makeTextResponse(QStringLiteral("Выход из петли рассуждений выполнен.")));
                }
            });

        cotPane.submitPromptText(QStringLiteral("Проверь защиту от зацикливания CoT"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!cotPane.isBusy(), 15000);
        QVERIFY(cotPane.coreAgentRunner() != nullptr);
        QCOMPARE(cotPane.coreAgentRunner()->state(), AiAgentRunState::Completed);
        QVERIFY(cotPane.coreAgentRunner()->cotLoopRecoveryCount() >= 1);
        QCOMPARE(cotPane.lastDeliveryStatus(), AiRunDeliveryStatus::Answer);
    }
}
#endif

void tst_AiWave4Product::testS202OverlayConsolidatedStagedChangesAndNoOpFilter()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.path();
    const QString existingPath = QDir(ws).filePath(QStringLiteral("existing.txt"));
    {
        QFile f(existingPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("v0_initial");
    }

    AiAgentService svc;
    AiWorkspaceOverlay overlay;
    overlay.configure(AiWorkspaceOverlayMode::PlanStaging, {ws});

    AiToolExecutionContext ctx = AiToolExecutionContext::makeInteractiveChat(0 /*PlanStaging*/, {ws}, false);
    const QString targetPath = QDir(ws).filePath(QStringLiteral("01_AR/PlanNotes.txt"));

    // Create + edit twice in one turn -> must consolidate to 1 staged change with revision == 3
    for (int i = 1; i <= 3; ++i) {
        const QJsonObject res = overlay.executeTool(
            svc, QStringLiteral("write_workspace_file"),
            QJsonObject{
                {QStringLiteral("file_path"), targetPath},
                {QStringLiteral("content"), QStringLiteral("Revision %1 content").arg(i)}
            },
            ctx);
        QVERIFY2(res.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QString::fromUtf8(QJsonDocument(res).toJson(QJsonDocument::Compact))));
    }
    QVERIFY(!QFileInfo::exists(targetPath));

    // Modify existing.txt then revert back to original content -> net no-op
    QVERIFY(overlay.executeTool(
        svc, QStringLiteral("write_workspace_file"),
        QJsonObject{{QStringLiteral("file_path"), existingPath}, {QStringLiteral("content"), QStringLiteral("v1_changed")}},
        ctx).value(QStringLiteral("ok")).toBool());
    QVERIFY(overlay.executeTool(
        svc, QStringLiteral("write_workspace_file"),
        QJsonObject{{QStringLiteral("file_path"), existingPath}, {QStringLiteral("content"), QStringLiteral("v0_initial")}},
        ctx).value(QStringLiteral("ok")).toBool());

    const QList<AiWorkspaceDraftEntry> consolidated = overlay.consolidatedStagedChanges(false);
    QCOMPARE(consolidated.size(), 1);
    QCOMPARE(consolidated.first().revision, 3);
    QCOMPARE(consolidated.first().existedOnDiskBefore, false);
    QCOMPARE(consolidated.first().toolHistory.size(), 3);
    QCOMPARE(consolidated.first().initialSourceToolName, QStringLiteral("write_workspace_file"));

    const QList<AiWorkspaceDraftEntry> withNoOps = overlay.consolidatedStagedChanges(true);
    QCOMPARE(withNoOps.size(), 2);

    // Apply atomically to disk -> targetPath now holds revision 3
    QString err;
    QVERIFY2(overlay.applyTargetToDisk(targetPath, &err), qPrintable(err));
    QFile rf(targetPath);
    QVERIFY(rf.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(rf.readAll()), QStringLiteral("Revision 3 content"));
    rf.close();

    // Rollback deletes newly created file
    QVERIFY2(overlay.rollbackApplied(&err), qPrintable(err));
    QVERIFY(!QFileInfo::exists(targetPath));
}

#ifdef AICORE_HAS_UI
namespace {

class MockEdmsHostBridge final : public IAiHostBridge
{
public:
    bool buildHostPlanDiffRows(const QString &toolName,
                               const QJsonObject &args,
                               QList<AiHostDiffRow> &rowsOut) const override
    {
        if (toolName != QLatin1String("edms_update_document_card")) {
            return false;
        }
        AiHostDiffRow r1;
        r1.field = QStringLiteral("СЭД Документ (plot_id)");
        r1.oldValue = QStringLiteral("#%1").arg(args.value(QStringLiteral("plot_id")).toInt());
        r1.newValue = QStringLiteral("#%1").arg(args.value(QStringLiteral("plot_id")).toInt());
        r1.kind = AiHostDiffRow::Kind::Info;
        AiHostDiffRow r2;
        r2.field = QStringLiteral("Статус согласования");
        r2.oldValue = QStringLiteral("Черновик");
        r2.newValue = args.value(QStringLiteral("status")).toString();
        r2.kind = AiHostDiffRow::Kind::Changed;
        rowsOut << r1 << r2;
        return true;
    }
};

class MockEdmsToolProvider final : public IAiToolProvider
{
public:
    int executedCount = 0;
    QJsonObject lastExecutedArgs;

    QString providerId() const override { return QStringLiteral("wave4_edms_mock"); }
    QSet<QString> coreToolNames() const override { return {QStringLiteral("edms_update_document_card")}; }
    QHash<QString, QSet<QString>> toolGroups() const override
    {
        return {{QStringLiteral("edms_docs"), {QStringLiteral("edms_update_document_card")}}};
    }
    QJsonArray toolDefinitions() const override
    {
        return QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("edms_update_document_card")},
                {QStringLiteral("description"), QStringLiteral("Updates EDMS document card status by plot_id.")},
                {QStringLiteral("readOnly"), false},
                {QStringLiteral("category"), QStringLiteral("host")},
                {QStringLiteral("inputSchema"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), QJsonObject{
                        {QStringLiteral("plot_id"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                        {QStringLiteral("status"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
                    }},
                    {QStringLiteral("required"), QJsonArray{QStringLiteral("plot_id"), QStringLiteral("status")}}
                }}
            }
        };
    }
    bool handlesTool(const QString &toolName) const override
    {
        return toolName == QLatin1String("edms_update_document_card");
    }
    QJsonObject executeTool(const QString &toolName, const QJsonObject &arguments) override
    {
        if (toolName != QLatin1String("edms_update_document_card")) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("unknown")}};
        }
        ++executedCount;
        lastExecutedArgs = arguments;
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("updated"), true},
                {QStringLiteral("plot_id"), arguments.value(QStringLiteral("plot_id")).toInt()},
                {QStringLiteral("status"), arguments.value(QStringLiteral("status")).toString()}
            }}
        };
    }
};

} // namespace

void tst_AiWave4Product::testS202PlanStagingConsolidationLocalAndEdmsHostProvider()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.path();

    MockEdmsHostBridge edmsHost;
    MockEdmsToolProvider edmsProvider;
    AiHostRegistry::setHost(&edmsHost);
    AiHostRegistry::registerToolProvider(&edmsProvider);
    auto cleanupHost = qScopeGuard([&]() {
        AiHostRegistry::unregisterToolProvider(&edmsProvider);
        AiHostRegistry::setHost(nullptr);
    });

    AiAgentService svc;
    AiProviderProfile prof;
    prof.id = QStringLiteral("s202_plan_mock");
    prof.provider = AiProviderType::Ollama;
    prof.baseUrl = QStringLiteral("http://localhost:11434/v1");
    prof.model = QStringLiteral("mock");
    AiSettingsData settings;
    settings.profiles = {prof};
    settings.activeProfileIndex = 0;

    // 1. Multi-step local folder writes + repeated EDMS write in PlanStaging via AiAgentRunner:
    //    - 3 local writes to the same file -> consolidated into 1 save_local_file card
    //    - 2 EDMS writes to plot_id=42 -> consolidated into 1 edms_update_document_card card
    //    - ZERO disk writes and ZERO EDMS executions before Approve!
    const QString localTarget = QDir(ws).filePath(QStringLiteral("01_AR/SheetNotes.txt"));
    {
        AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
        pane.attachLocalFolders({ws});

        int step = 0;
        pane.llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolResponse(QStringLiteral("loc_1"), QStringLiteral("write_workspace_file"), QJsonObject{
                        {QStringLiteral("file_path"), localTarget},
                        {QStringLiteral("content"), QStringLiteral("Draft v1")}
                    }));
                } else if (step == 2) {
                    deliver(makeToolResponse(QStringLiteral("loc_2"), QStringLiteral("write_workspace_file"), QJsonObject{
                        {QStringLiteral("file_path"), localTarget},
                        {QStringLiteral("content"), QStringLiteral("Draft v2")}
                    }));
                } else if (step == 3) {
                    deliver(makeToolResponse(QStringLiteral("loc_3"), QStringLiteral("write_workspace_file"), QJsonObject{
                        {QStringLiteral("file_path"), localTarget},
                        {QStringLiteral("content"), QStringLiteral("Draft v3 FINAL")}
                    }));
                } else if (step == 4) {
                    deliver(makeToolResponse(QStringLiteral("edms_1"), QStringLiteral("edms_update_document_card"), QJsonObject{
                        {QStringLiteral("plot_id"), 42},
                        {QStringLiteral("status"), QStringLiteral("В работе")}
                    }));
                } else if (step == 5) {
                    deliver(makeToolResponse(QStringLiteral("edms_2"), QStringLiteral("edms_update_document_card"), QJsonObject{
                        {QStringLiteral("plot_id"), 42},
                        {QStringLiteral("status"), QStringLiteral("На согласовании")}
                    }));
                } else {
                    deliver(makeTextResponse(QStringLiteral("План изменений подготовлен и ждёт утверждения.")));
                }
            });

        pane.submitPromptText(QStringLiteral("Подготовь файл и обнови карточку документа в СЭД"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane.isBusy(), 15000);

        // Neither disk nor EDMS was mutated before Approve!
        QVERIFY(!QFileInfo::exists(localTarget));
        QCOMPARE(edmsProvider.executedCount, 0);
        QCOMPARE(pane.lastDeliveryStatus(), AiRunDeliveryStatus::Draft);

        // Consolidated into exactly 2 cards: 1 local file (rev 3) + 1 EDMS card (plot_id=42 final status)
        QCOMPARE(pane.stagedActionsCount(), 2);
        const QList<AiStagedAction> actions = pane.stagedActions();
        const AiStagedAction *localCard = nullptr;
        const AiStagedAction *edmsCard = nullptr;
        for (const AiStagedAction &act : actions) {
            if (act.toolName == QLatin1String("save_local_file")) localCard = &act;
            if (act.toolName == QLatin1String("edms_update_document_card")) edmsCard = &act;
        }
        QVERIFY(localCard != nullptr);
        QVERIFY(edmsCard != nullptr);
        QCOMPARE(localCard->arguments.value(QStringLiteral("revision_count")).toInt(), 3);
        QCOMPARE(edmsCard->arguments.value(QStringLiteral("status")).toString(), QStringLiteral("На согласовании"));

        // Verify AiPlanReviewDialog::buildDiffRows renders both local revision summary and host buildHostPlanDiffRows
        const QList<AiDiffRow> localRows = AiPlanReviewDialog::buildDiffRows(*localCard);
        bool sawRev3 = false;
        for (const AiDiffRow &dr : localRows) {
            if (dr.newValue.contains(QStringLiteral("правок за ход: 3"))) sawRev3 = true;
        }
        QVERIFY2(sawRev3, "Local card diff must show consolidated revision count");

        const QList<AiDiffRow> hostRows = AiPlanReviewDialog::buildDiffRows(*edmsCard);
        QCOMPARE(hostRows.size(), 2);
        QCOMPARE(hostRows.at(1).field, QStringLiteral("Статус согласования"));
        QCOMPARE(hostRows.at(1).newValue, QStringLiteral("На согласовании"));

        // Approve all -> atomic disk commit + EDMS execution
        pane.approveStagedActions({0, 1});
        QTRY_VERIFY_WITH_TIMEOUT(!pane.isApplyingPlan(), 15000);
        QCOMPARE(pane.stagedActionsCount(), 0);
        QCOMPARE(edmsProvider.executedCount, 1);
        QCOMPARE(edmsProvider.lastExecutedArgs.value(QStringLiteral("status")).toString(), QStringLiteral("На согласовании"));
        QFile lf(localTarget);
        QVERIFY(lf.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(lf.readAll()), QStringLiteral("Draft v3 FINAL"));
    }

    // 2. Discard clears both overlay drafts (removing sandbox file) and staged EDMS card with zero side effects
    {
        const QString discardTarget = QDir(ws).filePath(QStringLiteral("01_AR/DiscardMe.txt"));
        AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
        pane.attachLocalFolders({ws});

        int step = 0;
        pane.llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolResponse(QStringLiteral("d_loc"), QStringLiteral("write_workspace_file"), QJsonObject{
                        {QStringLiteral("file_path"), discardTarget},
                        {QStringLiteral("content"), QStringLiteral("Should be discarded")}
                    }));
                } else if (step == 2) {
                    deliver(makeToolResponse(QStringLiteral("d_edms"), QStringLiteral("edms_update_document_card"), QJsonObject{
                        {QStringLiteral("plot_id"), 99},
                        {QStringLiteral("status"), QStringLiteral("Отклонено")}
                    }));
                } else {
                    deliver(makeTextResponse(QStringLiteral("Черновик готов.")));
                }
            });

        pane.submitPromptText(QStringLiteral("Создай черновик для отклонения"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane.isBusy(), 15000);
        QCOMPARE(pane.stagedActionsCount(), 2);

        QString sandboxDraftPath;
        for (const AiStagedAction &act : pane.stagedActions()) {
            if (act.toolName == QLatin1String("save_local_file")) {
                sandboxDraftPath = act.previewFilePath;
            }
        }
        QVERIFY(!sandboxDraftPath.isEmpty());
        QVERIFY(QFileInfo::exists(sandboxDraftPath));

        pane.discardAllStagedActions();
        QCOMPARE(pane.stagedActionsCount(), 0);
        QVERIFY(!QFileInfo::exists(discardTarget));
        QVERIFY(!QFileInfo::exists(sandboxDraftPath));
        QCOMPARE(edmsProvider.executedCount, 1); // unchanged from earlier approve!
    }
}
#endif

QTEST_MAIN(tst_AiWave4Product)
#include "tst_AiWave4Product.moc"
