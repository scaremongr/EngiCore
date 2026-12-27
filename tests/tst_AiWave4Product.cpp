#include "AiAgentService.h"
#include "AiCliSubscriptionBackend.h"
#include "AiDomainGuide.h"
#include "AiEvalEngine.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiWordProEngine.h"
#include "documents/AiNativeOfficeRenderer.h"
#include "documents/AiOfficeConversionAdapter.h"
#include "documents/AiOoxmlPackage.h"
#include "documents/AiWordEditEngine.h"
#include "documents/AiWordReviewEngine.h"
#include "documents/AiWordStructureEditor.h"
#include "documents/AiWordVisualPreviewEngine.h"
#include "AiDwgEngine.h"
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
#include <QListWidget>
#include <QPushButton>
#endif

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QPen>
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
    void testS203OrthogonalShowcaseSavingsAliasesAndLint();
    void testS203ExternalEdmsToolProviderAutoGroupNormalizationTypoAndGuide();
    void testS204NativeOfficeRendererDocxAndXlsxWithoutExternalEditors();
    void testS205WordIndustrialTableColumnsMergeImageAndOmml();
    void testW501To03Wave4EnginesExecuteToolAutonomousPlanStagingAndBoundary();
    void testW504DomainGuideZeroHiddenAliasesAndWave4Cookbooks();
    void testW505Wave4IndustrialEvalPresetScriptedReplayAndGraders();
#ifdef AICORE_HAS_UI
    void testS201LiveChatDefaultCoreRunnerDelegateQuotaAndHonesty();
    void testS202PlanStagingConsolidationLocalAndEdmsHostProvider();
    void testS206PlanReviewVisualBeforeAfterTwinEdmsAndSchemaLint();
    void testS206AutonomousTurnFileRollbackByteForByteAndModelContext();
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
                                    {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{QStringLiteral("Load_kW"), 18.5})}}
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

void tst_AiWave4Product::testS203OrthogonalShowcaseSavingsAliasesAndLint()
{
    AiHostRegistry::setHost(nullptr);
    AiAgentService svc;

    // 1. All 92+ definitions remain in toolDefinitions() with hiddenAliasOf metadata
    const QJsonArray allRawDefs = svc.toolDefinitions();
    QVERIFY2(allRawDefs.size() >= 90, qPrintable(QStringLiteral("Expected >=90 raw defs, got %1").arg(allRawDefs.size())));

    int hiddenCount = 0;
    qint64 rawOpenAiBytes = 0;
    for (const QJsonValue &v : allRawDefs) {
        const QJsonObject def = v.toObject();
        if (!def.value(QStringLiteral("hiddenAliasOf")).toString().trimmed().isEmpty()) {
            ++hiddenCount;
        }
        const QJsonObject wrapped{
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"), QJsonObject{
                {QStringLiteral("name"), def.value(QStringLiteral("name"))},
                {QStringLiteral("description"), def.value(QStringLiteral("description"))},
                {QStringLiteral("parameters"), def.value(QStringLiteral("inputSchema"))}
            }}
        };
        rawOpenAiBytes += QJsonDocument(wrapped).toJson(QJsonDocument::Compact).size();
    }
    QVERIFY2(hiddenCount >= 40, qPrintable(QStringLiteral("Expected >=40 hidden aliases, got %1").arg(hiddenCount)));

    // 2. LLM showcase (openAiToolDefinitions / MCP tools/list) is <= 50 tools and saves >= 35% bytes
    const QJsonArray gostShowcase = svc.openAiToolDefinitionsForProfile(false, QStringLiteral("RU_GOST"), AiToolScope::All);
    const QJsonArray univShowcase = svc.openAiToolDefinitionsForProfile(false, QStringLiteral("UNIVERSAL"), AiToolScope::All);
    QVERIFY2(gostShowcase.size() <= 50,
             qPrintable(QStringLiteral("RU_GOST showcase exceeded 50 tools: %1").arg(gostShowcase.size())));
    QVERIFY2(univShowcase.size() <= 50,
             qPrintable(QStringLiteral("UNIVERSAL showcase exceeded 50 tools: %1").arg(univShowcase.size())));

    const qint64 showcaseBytes = QJsonDocument(gostShowcase).toJson(QJsonDocument::Compact).size();
    const double savingsPct = (1.0 - static_cast<double>(showcaseBytes) / static_cast<double>(qMax<qint64>(1, rawOpenAiBytes))) * 100.0;
    qInfo().noquote() << QStringLiteral("S2-03 showcase: RU_GOST=%1 tools, UNIVERSAL=%2 tools, bytes=%3 vs raw=%4 (savings=%5%)")
                             .arg(gostShowcase.size()).arg(univShowcase.size())
                             .arg(showcaseBytes).arg(rawOpenAiBytes)
                             .arg(QString::number(savingsPct, 'f', 1));
    QVERIFY2(savingsPct >= 35.0,
             qPrintable(QStringLiteral("Expected >=35%% byte savings, got %1%%").arg(savingsPct)));

    // 3. Complex canonical tools include 1 compact JSON Example in description
    QHash<QString, QString> descByName;
    for (const QJsonValue &v : gostShowcase) {
        const QJsonObject fn = v.toObject().value(QStringLiteral("function")).toObject();
        descByName.insert(fn.value(QStringLiteral("name")).toString(), fn.value(QStringLiteral("description")).toString());
    }
    for (const QString &complexTool : {QStringLiteral("build_dwg_drawing"), QStringLiteral("edit_word_document"),
                                       QStringLiteral("engineering_calc"), QStringLiteral("delegate_engineering_task")}) {
        QVERIFY2(descByName.contains(complexTool), qPrintable(QStringLiteral("Missing canonical tool: ") + complexTool));
        QVERIFY2(descByName.value(complexTool).contains(QStringLiteral("Example: {")),
                 qPrintable(QStringLiteral("Missing compact JSON Example in ") + complexTool));
    }

    // 4. Hidden legacy aliases remain 100% executable!
    const AiToolExecutionContext trusted = AiToolExecutionContext::makeTrustedProgrammatic();
    const QJsonObject enableRes = svc.executeTool(
        QStringLiteral("enable_tool_group"),
        QJsonObject{{QStringLiteral("groups"), QJsonArray{QStringLiteral("excel")}}}, trusted);
    QVERIFY(enableRes.value(QStringLiteral("ok")).toBool());

    const QJsonObject calcAliasRes = svc.executeTool(
        QStringLiteral("solve_engineering_notebook"),
        QJsonObject{
            {QStringLiteral("inputs"), QJsonObject{{QStringLiteral("a"), 3}, {QStringLiteral("b"), 4}}},
            {QStringLiteral("script"), QStringLiteral("c = sqrt(a^2 + b^2);")}
        }, trusted);
    QVERIFY2(calcAliasRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(calcAliasRes).toJson(QJsonDocument::Compact))));

    const QJsonObject regCalcRes = svc.executeTool(
        QStringLiteral("run_engineering_calc"),
        QJsonObject{{QStringLiteral("action"), QStringLiteral("list_procedures")}}, trusted);
    QVERIFY2(regCalcRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(regCalcRes).toJson(QJsonDocument::Compact))));

    // 5. Provider schema linter reports ZERO issues across OpenAI / Anthropic / Gemini
    const QList<AiProviderSchemaIssue> showcaseIssues = AiToolCatalog::lintProviderSchemas(gostShowcase);
    QStringList issueMsgs;
    for (const AiProviderSchemaIssue &iss : showcaseIssues) {
        issueMsgs << QStringLiteral("[%1] %2: %3").arg(iss.providerTarget, iss.toolName, iss.message);
    }
    QVERIFY2(showcaseIssues.isEmpty(), qPrintable(issueMsgs.join(QLatin1Char('\n'))));
}

void tst_AiWave4Product::testS203ExternalEdmsToolProviderAutoGroupNormalizationTypoAndGuide()
{
    class EdmsRegistryProvider final : public IAiToolProvider
    {
    public:
        int calls = 0;
        QJsonObject lastArgs;

        QString providerId() const override { return QStringLiteral("s203_edms_registry"); }
        QHash<QString, QSet<QString>> toolGroups() const override
        {
            return {{QStringLiteral("edms_registry"), {QStringLiteral("edms_get_document")}}};
        }
        QStringList extraToolGroupOrder() const override { return {QStringLiteral("edms_registry")}; }
        QHash<QString, QString> toolGroupDescriptions() const override
        {
            return {{QStringLiteral("edms_registry"), QStringLiteral("Реестр документов корпоративной СЭД (карточки, версии)")}};
        }
        QJsonArray toolDefinitions() const override
        {
            return QJsonArray{
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("edms_get_document")},
                    {QStringLiteral("description"), QStringLiteral("Read EDMS document metadata by plot_id.")},
                    {QStringLiteral("readOnly"), true},
                    {QStringLiteral("category"), QStringLiteral("host")},
                    {QStringLiteral("inputSchema"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("object")},
                        {QStringLiteral("properties"), QJsonObject{
                            {QStringLiteral("plot_id"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                            {QStringLiteral("include_history"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
                        }},
                        {QStringLiteral("required"), QJsonArray{QStringLiteral("plot_id")}}
                    }}
                }
            };
        }
        bool handlesTool(const QString &toolName) const override
        {
            return toolName == QLatin1String("edms_get_document");
        }
        QJsonObject executeTool(const QString &toolName, const QJsonObject &arguments) override
        {
            if (toolName != QLatin1String("edms_get_document")) {
                return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("unknown")}};
            }
            ++calls;
            lastArgs = arguments;
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("result"), QJsonObject{
                    {QStringLiteral("plot_id"), arguments.value(QStringLiteral("plot_id")).toInt()},
                    {QStringLiteral("include_history"), arguments.value(QStringLiteral("include_history")).toBool(false)}
                }}
            };
        }
    };

    EdmsRegistryProvider provider;
    AiHostRegistry::registerToolProvider(&provider);
    auto cleanup = qScopeGuard([&]() { AiHostRegistry::unregisterToolProvider(&provider); });

    // 1. Dynamic AiDomainGuide table of contents displays external EDMS provider group
    const QString dynGuide = AiDomainGuide::coreSystemPromptLayer(
        false, QStringLiteral("ru"), true, true, QSet<QString>{});
    QVERIFY2(dynGuide.contains(QStringLiteral("edms_registry")),
             "Dynamic AiDomainGuide must list external IAiToolProvider groups");
    QVERIFY2(dynGuide.contains(QStringLiteral("Реестр документов корпоративной СЭД")),
             "Dynamic AiDomainGuide must show provider group description");

    // 2. AiAgentRunner auto-activates provider group, normalizes aliases (doc_id:"77" -> plot_id:77, "true" -> true)
    //    AND catches parameter typos via provider->toolDefinitions() with Levenshtein suggestion!
    AiAgentService svc;
    AiToolExecutionContext ctx = AiToolExecutionContext::makeReadOnly(QStringLiteral("cli_headless"), false);
    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("cli_headless"), ctx, QStringLiteral("w4"), QStringLiteral("s203"), QStringLiteral("s203_edms"));

    AiAgentRunnerConfig cfg;
    cfg.toolScope = AiToolScope::Auto;
    cfg.readOnlyAttachments = true;
    cfg.initialActiveGroups = {}; // edms_registry NOT pre-activated!
    cfg.autoActivateToolGroups = true;

    AiRecordedTurn t1;
    t1.responseId = QStringLiteral("s203_edms_1");
    t1.response = makeToolResponse(QStringLiteral("c_edms_1"), QStringLiteral("edms_get_document"), QJsonObject{
        {QStringLiteral("doc_id"), QStringLiteral("77")},
        {QStringLiteral("include_history"), QStringLiteral("true")}
    });
    AiRecordedTurn t2;
    t2.responseId = QStringLiteral("s203_edms_2");
    t2.response = makeToolResponse(QStringLiteral("c_edms_typo"), QStringLiteral("edms_get_document"), QJsonObject{
        {QStringLiteral("plot_id"), 77},
        {QStringLiteral("include_histroy"), true}
    });
    AiRecordedTurn t3;
    t3.responseId = QStringLiteral("s203_edms_3");
    t3.response = makeTextResponse(QStringLiteral("Документ #77 проверен."));

    auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2, t3});
    AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});
    runner.start(0, QStringLiteral("Проверь карточку документа 77"));

    QCOMPARE(runner.state(), AiAgentRunState::Completed);
    QVERIFY(runner.activeGroups().contains(QStringLiteral("edms_registry")));
    QCOMPARE(provider.calls, 1);
    QCOMPARE(provider.lastArgs.value(QStringLiteral("plot_id")).toInt(), 77);
    QCOMPARE(provider.lastArgs.value(QStringLiteral("include_history")).toBool(false), true);

    QCOMPARE(runner.toolTrace().size(), 2);
    QVERIFY(runner.toolTrace().at(0).ok);
    QVERIFY(!runner.toolTrace().at(1).ok);
    QCOMPARE(runner.toolTrace().at(1).denialCode, QStringLiteral("unknown_argument"));
    QVERIFY2(runner.toolTrace().at(1).error.contains(QStringLiteral("include_history")),
             qPrintable(runner.toolTrace().at(1).error));
}

void tst_AiWave4Product::testS204NativeOfficeRendererDocxAndXlsxWithoutExternalEditors()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    auto countNonWhitePixels = [](const QImage &img) -> qint64 {
        if (img.isNull()) return 0;
        const QImage rgb = img.convertToFormat(QImage::Format_RGB32);
        qint64 count = 0;
        for (int y = 0; y < rgb.height(); ++y) {
            const QRgb *line = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
            for (int x = 0; x < rgb.width(); ++x) {
                if (qRed(line[x]) < 245 || qGreen(line[x]) < 245 || qBlue(line[x]) < 245) {
                    ++count;
                }
            }
        }
        return count;
    };

    // 1. Build a GOST DOCX with stamp, heading, table, and Track Changes
    const QString docxBefore = tmp.filePath(QStringLiteral("pz_before.docx"));
    const QString docxAfter = tmp.filePath(QStringLiteral("pz_after.docx"));
    AiAgentService svc;
    const AiToolExecutionContext trusted = AiToolExecutionContext::makeTrustedProgrammatic();

    const QJsonObject buildDocxArgs{
        {QStringLiteral("output_path"), docxBefore},
        {QStringLiteral("title"), QStringLiteral("Пояснительная записка ЭОМ")},
        {QStringLiteral("code"), QStringLiteral("2026-ПЗ-ЭОМ-01")},
        {QStringLiteral("include_gost_frame"), true},
        {QStringLiteral("blocks"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")}, {QStringLiteral("level"), 1},
                        {QStringLiteral("text"), QStringLiteral("1. Основные технические решения")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                        {QStringLiteral("text"), QStringLiteral("Расчётная мощность объекта составляет 120 кВт при напряжении 0,4 кВ.")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("table")},
                        {QStringLiteral("headers"), QJsonArray{QStringLiteral("Поз."), QStringLiteral("Наименование"), QStringLiteral("Мощность, кВт")}},
                        {QStringLiteral("rows"), QJsonArray{
                            QJsonArray{QStringLiteral("1"), QStringLiteral("ВРУ-1"), QStringLiteral("85")},
                            QJsonArray{QStringLiteral("2"), QStringLiteral("ЩО-1"), QStringLiteral("35")}
                        }}}
        }}
    };
    const QJsonObject builtDoc = svc.executeTool(QStringLiteral("build_gost_docx"), buildDocxArgs, trusted);
    QVERIFY2(builtDoc.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(builtDoc).toJson(QJsonDocument::Compact))));
    QVERIFY(QFileInfo::exists(docxBefore));

    // Create modified DOCX ("after") changing a paragraph & table value
    const QJsonObject editDocRes = svc.executeTool(QStringLiteral("edit_word_document"), QJsonObject{
        {QStringLiteral("file_path"), docxBefore},
        {QStringLiteral("output_path"), docxAfter},
        {QStringLiteral("replacements"), QJsonObject{
            {QStringLiteral("120 кВт"), QStringLiteral("165 кВт")},
            {QStringLiteral("85"), QStringLiteral("130")}
        }}
    }, trusted);
    QVERIFY2(editDocRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(editDocRes).toJson(QJsonDocument::Compact))));
    QVERIFY(QFileInfo::exists(docxAfter));

    // 2. Convert DOCX -> PDF with external editors simulated UNAVAILABLE (no MS Office, no LibreOffice)
    const QString pdfDocxOut = tmp.filePath(QStringLiteral("pz_native.pdf"));
    AiOfficeConversionRequest convReq;
    convReq.sourcePath = docxBefore;
    convReq.outputPath = pdfDocxOut;
    convReq.targetFormat = QStringLiteral("pdf");
    convReq.overwriteDest = true;
    convReq.simulateEditorsUnavailable = true;
    AiOfficeConversionResult convRes;
    QVERIFY2(AiOfficeConversionAdapter::convertDocument(convReq, convRes), qPrintable(convRes.error));
    QCOMPARE(convRes.backendUsed, QStringLiteral("native_qt"));
    QVERIFY(QFileInfo(pdfDocxOut).size() > 1500);

    // 3. Visual page-by-page compare of DOCX without MS Office / LibreOffice
    AiWordVisualPreviewRequest prevReq;
    prevReq.beforePath = docxBefore;
    prevReq.afterPath = docxAfter;
    prevReq.simulateEditorsUnavailable = true;
    prevReq.maxPages = 4;
    AiWordVisualPreviewResult prevRes;
    QVERIFY2(AiWordVisualPreviewEngine::renderCompare(prevReq, prevRes), qPrintable(prevRes.error));
    QCOMPARE(prevRes.rendererUsed, QStringLiteral("native_qt"));
    QVERIFY(prevRes.pages.size() >= 1);
    QVERIFY(!prevRes.pages.first().beforeImage.isNull());
    QVERIFY(!prevRes.pages.first().afterImage.isNull());
    QVERIFY(!prevRes.pages.first().overlayImage.isNull());
    QVERIFY2(countNonWhitePixels(prevRes.pages.first().afterImage) > 500,
             "Rendered DOCX page must contain real visible ink pixels");
    double maxDocxDiff = 0.0;
    for (const AiWordVisualPageDiff &pd : prevRes.pages) {
        maxDocxDiff = qMax(maxDocxDiff, pd.pixelDiffRatio);
    }
    qInfo().noquote() << QStringLiteral("S2-04 DOCX visual compare: pages=%1 maxDiff=%2")
                             .arg(prevRes.pages.size()).arg(maxDocxDiff, 0, 'f', 6);
    QVERIFY2(maxDocxDiff > 0.0001,
             qPrintable(QStringLiteral("Expected visible pixel diff for changed DOCX text, got max=%1 across %2 pages")
                            .arg(maxDocxDiff).arg(prevRes.pages.size())));

    // 4. Direct PNG rendering of DOCX
    QStringList docxPngs;
    AiNativeOfficeRenderResult pngRes;
    QVERIFY2(AiNativeOfficeRenderer::renderToPngFiles(docxBefore, tmp.filePath(QStringLiteral("docx_pngs")), docxPngs, pngRes),
             qPrintable(pngRes.error));
    QVERIFY(!docxPngs.isEmpty());
    QVERIFY(pngRes.tablesRendered >= 1);
    QVERIFY(QFileInfo(docxPngs.first()).size() > 1000);

    // 5. Build XLSX with formulas + merges, modify 1 cell, convert to PDF & visual diff without Office/LO
    const QString xlsxBefore = tmp.filePath(QStringLiteral("spec_before.xlsx"));
    const QString xlsxAfter = tmp.filePath(QStringLiteral("spec_after.xlsx"));
    const QJsonObject buildXlsxArgs{
        {QStringLiteral("output_path"), xlsxBefore},
        {QStringLiteral("sheets"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("ВОР")},
                {QStringLiteral("title"), QStringLiteral("Ведомость объёмов работ — ЭОМ")},
                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Поз."), QStringLiteral("Наименование"), QStringLiteral("Кол-во"), QStringLiteral("Цена"), QStringLiteral("Сумма")}},
                {QStringLiteral("rows"), QJsonArray{
                    QJsonArray{QStringLiteral("1"), QStringLiteral("Кабель ВВГнг(А)-LS 3х2,5"), 100, 120, QStringLiteral("=C3*D3")},
                    QJsonArray{QStringLiteral("2"), QStringLiteral("Автомат C16"), 10, 450, QStringLiteral("=C4*D4")},
                    QJsonArray{QStringLiteral(""), QStringLiteral("ИТОГО"), QStringLiteral(""), QStringLiteral(""), QStringLiteral("=SUM(E3:E4)")}
                }}
            }
        }}
    };
    const QJsonObject builtXlsx = svc.executeTool(QStringLiteral("build_excel_pro"), buildXlsxArgs, trusted);
    QVERIFY2(builtXlsx.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(builtXlsx).toJson(QJsonDocument::Compact))));
    QVERIFY(QFileInfo::exists(xlsxBefore));

    const QJsonObject editXlsxRes = svc.executeTool(QStringLiteral("edit_excel_document"), QJsonObject{
        {QStringLiteral("file_path"), xlsxBefore},
        {QStringLiteral("output_path"), xlsxAfter},
        {QStringLiteral("edit_cells"), QJsonArray{
            QJsonObject{{QStringLiteral("sheet"), QStringLiteral("ВОР")}, {QStringLiteral("cell"), QStringLiteral("C3")}, {QStringLiteral("value"), 250}}
        }}
    }, trusted);
    QVERIFY2(editXlsxRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(editXlsxRes).toJson(QJsonDocument::Compact))));
    QVERIFY(QFileInfo::exists(xlsxAfter));

    const QString pdfXlsxOut = tmp.filePath(QStringLiteral("spec_native.pdf"));
    AiOfficeConversionRequest xlsConvReq;
    xlsConvReq.sourcePath = xlsxBefore;
    xlsConvReq.outputPath = pdfXlsxOut;
    xlsConvReq.targetFormat = QStringLiteral("pdf");
    xlsConvReq.overwriteDest = true;
    xlsConvReq.simulateEditorsUnavailable = true;
    AiOfficeConversionResult xlsConvRes;
    QVERIFY2(AiOfficeConversionAdapter::convertDocument(xlsConvReq, xlsConvRes), qPrintable(xlsConvRes.error));
    QCOMPARE(xlsConvRes.backendUsed, QStringLiteral("native_qt"));
    QVERIFY(QFileInfo(pdfXlsxOut).size() > 1500);

    AiWordVisualPreviewRequest xlsPrevReq;
    xlsPrevReq.beforePath = xlsxBefore;
    xlsPrevReq.afterPath = xlsxAfter;
    xlsPrevReq.simulateEditorsUnavailable = true;
    AiWordVisualPreviewResult xlsPrevRes;
    QVERIFY2(AiWordVisualPreviewEngine::renderCompare(xlsPrevReq, xlsPrevRes), qPrintable(xlsPrevRes.error));
    QCOMPARE(xlsPrevRes.rendererUsed, QStringLiteral("native_qt"));
    QVERIFY(xlsPrevRes.pages.size() >= 1);
    QVERIFY2(countNonWhitePixels(xlsPrevRes.pages.first().afterImage) > 500,
             "Rendered XLSX page must contain real visible grid/text ink pixels");
    QVERIFY2(xlsPrevRes.pages.first().pixelDiffRatio > 0.00005,
             qPrintable(QStringLiteral("Expected visible pixel diff for changed XLSX cell, got %1")
                            .arg(xlsPrevRes.pages.first().pixelDiffRatio)));
}

void tst_AiWave4Product::testS205WordIndustrialTableColumnsMergeImageAndOmml()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString baseDocx = tmp.filePath(QStringLiteral("pz_s205_base.docx"));
    const QString editedDocx = tmp.filePath(QStringLiteral("pz_s205_edited.docx"));
    const QString replacedImgDocx = tmp.filePath(QStringLiteral("pz_s205_replaced_img.docx"));
    const QString diagPng1 = tmp.filePath(QStringLiteral("scheme_vru.png"));
    const QString diagPng2 = tmp.filePath(QStringLiteral("scheme_vru_v2.png"));

    // Create two synthetic technical PNG diagrams
    {
        QImage img1(320, 180, QImage::Format_RGB32);
        img1.fill(Qt::white);
        QPainter p(&img1);
        p.setPen(QPen(QColor(20, 60, 140), 3));
        p.drawRect(20, 20, 280, 140);
        p.drawLine(20, 90, 300, 90);
        p.end();
        QVERIFY(img1.save(diagPng1, "PNG"));

        QImage img2(320, 180, QImage::Format_RGB32);
        img2.fill(QColor(248, 250, 255));
        QPainter p2(&img2);
        p2.setPen(QPen(QColor(180, 30, 30), 4));
        p2.drawEllipse(60, 30, 200, 120);
        p2.end();
        QVERIFY(img2.save(diagPng2, "PNG"));
    }

    AiAgentService svc;
    const AiToolExecutionContext trusted = AiToolExecutionContext::makeTrustedProgrammatic();

    // 1. Build base .docx with a 3-column engineering table and a paragraph containing "1000"
    const QJsonObject buildRes = svc.executeTool(QStringLiteral("build_gost_docx"), QJsonObject{
        {QStringLiteral("output_path"), baseDocx},
        {QStringLiteral("title"), QStringLiteral("Пояснительная записка ЭОМ")},
        {QStringLiteral("blocks"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")}, {QStringLiteral("level"), 1},
                        {QStringLiteral("text"), QStringLiteral("1. Расчёт токов нагрузок")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                        {QStringLiteral("text"), QStringLiteral("Базовая мощность 1000 Вт используется для проверки защиты формул.")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("table")},
                        {QStringLiteral("headers"), QJsonArray{QStringLiteral("Поз."), QStringLiteral("Оборудование"), QStringLiteral("Р, кВт")}},
                        {QStringLiteral("rows"), QJsonArray{
                            QJsonArray{QStringLiteral("1"), QStringLiteral("ВРУ-1"), QStringLiteral("45")},
                            QJsonArray{QStringLiteral("2"), QStringLiteral("ВРУ-2"), QStringLiteral("45")}
                        }}}
        }}
    }, trusted);
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));

    // 2. Edit existing .docx: insert column, resize columns, merge cells, insert PNG diagram, insert OMML formula
    const QJsonObject editRes = svc.executeTool(QStringLiteral("edit_word_document"), QJsonObject{
        {QStringLiteral("file_path"), baseDocx},
        {QStringLiteral("output_path"), editedDocx},
        {QStringLiteral("insert_table_column"), QJsonArray{
            QJsonObject{
                {QStringLiteral("table_index"), 0},
                {QStringLiteral("before_col"), 3},
                {QStringLiteral("width_mm"), 40},
                {QStringLiteral("cells"), QJsonArray{QStringLiteral("Примечание"), QStringLiteral("Осн."), QStringLiteral("Рез.")}}
            }
        }},
        {QStringLiteral("resize_table_columns"), QJsonArray{
            QJsonObject{
                {QStringLiteral("table_index"), 0},
                {QStringLiteral("widths_mm"), QJsonArray{18, 65, 30, 42}}
            }
        }},
        {QStringLiteral("merge_table_cells"), QJsonArray{
            QJsonObject{
                {QStringLiteral("table_index"), 0},
                {QStringLiteral("start_row"), 1}, {QStringLiteral("start_col"), 2},
                {QStringLiteral("end_row"), 2},   {QStringLiteral("end_col"), 2}
            }
        }},
        {QStringLiteral("insert_image"), QJsonArray{
            QJsonObject{
                {QStringLiteral("image_path"), diagPng1},
                {QStringLiteral("width_mm"), 110},
                {QStringLiteral("caption"), QStringLiteral("Рис. 1 — Принципиальная схема ВРУ")},
                {QStringLiteral("position"), QStringLiteral("end")}
            }
        }},
        {QStringLiteral("insert_formulas"), QJsonArray{
            QJsonObject{
                {QStringLiteral("latex"), QStringLiteral("I_{p} = \\frac{P \\cdot 1000}{\\sqrt{3} \\cdot U_{n} \\cdot \\cos\\varphi} \\le I_{dop}")},
                {QStringLiteral("display"), true},
                {QStringLiteral("number"), QStringLiteral("1.1")},
                {QStringLiteral("position"), QStringLiteral("end")}
            }
        }}
    }, trusted);
    QVERIFY2(editRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(editRes).toJson(QJsonDocument::Compact))));
    QVERIFY(QFileInfo::exists(editedDocx));

    // 3. Validate OOXML package integrity, table grid validity, embedded media, and native OMML nodes!
    AiOoxmlPackage pkg;
    QString err;
    QVERIFY2(pkg.open(editedDocx, AiOoxmlArchive::effectiveDefaultLimits(), &err), qPrintable(err));
    const AiOoxmlPackageAudit audit = pkg.audit();
    QVERIFY2(audit.ok && audit.errors.isEmpty(), qPrintable(audit.errors.join(QStringLiteral("; "))));

    QDomDocument docDom;
    QVERIFY(AiOoxmlPackage::setDomContentPreserveSpaces(docDom, pkg.partBytes(QStringLiteral("word/document.xml")), &err));
    const QString xmlStr = QString::fromUtf8(pkg.partBytes(QStringLiteral("word/document.xml")));

    // Table has 4 columns, passes validateTableGrid, and has vertical merge
    const QList<QDomElement> tbls = AiWordProEngine::collectIndexedTables(docDom.documentElement().firstChildElement(QStringLiteral("w:body")));
    QCOMPARE(tbls.size(), 1);
    QVERIFY2(AiWordStructureEditor::validateTableGrid(tbls.first(), &err), qPrintable(err));
    const QDomElement tblGrid = tbls.first().firstChildElement(QStringLiteral("w:tblGrid"));
    QCOMPARE(tblGrid.elementsByTagName(QStringLiteral("w:gridCol")).count(), 4);
    QVERIFY(xmlStr.contains(QStringLiteral("vMerge")));

    // Embedded PNG image exists in package & document.xml
    QVERIFY(xmlStr.contains(QStringLiteral("a:blip")));
    bool foundMediaPng = false;
    for (const QString &p : pkg.partPaths()) {
        if (p.startsWith(QLatin1String("word/media/image_ai_")) && p.endsWith(QLatin1String(".png"))) {
            foundMediaPng = true;
            break;
        }
    }
    QVERIFY2(foundMediaPng, "Inserted PNG must exist under word/media/");

    // Native editable OMML equation (<m:oMathPara>, <m:oMath>, <m:f>, <m:rad>, <m:sSub>, Greek phi, <=)
    QVERIFY(xmlStr.contains(QStringLiteral("m:oMathPara")));
    QVERIFY(xmlStr.contains(QStringLiteral("m:oMath")));
    QVERIFY(xmlStr.contains(QStringLiteral("m:f")));
    QVERIFY(xmlStr.contains(QStringLiteral("m:rad")));
    QVERIFY(xmlStr.contains(QStringLiteral("m:sSub")));
    QVERIFY(xmlStr.contains(QString::fromUtf8("\xCF\x86"))); // phi
    QVERIFY(xmlStr.contains(QString::fromUtf8("\xE2\x89\xA4"))); // <=

    // 4. Verify OMML protection during text replacements via AiWordEditEngine
    const QString ommlProtectedOut = tmp.filePath(QStringLiteral("pz_s205_omml_protected.docx"));
    AiWordBatchReplaceRequest editBatchReq;
    editBatchReq.sourcePath = editedDocx;
    editBatchReq.outputPath = ommlProtectedOut;
    editBatchReq.overwriteDest = true;
    AiWordReplaceOp repOp;
    repOp.opId = QStringLiteral("rep_1000");
    repOp.findText = QStringLiteral("1000");
    repOp.replaceText = QStringLiteral("2500");
    repOp.scope = QStringLiteral("all");
    editBatchReq.ops.append(repOp);
    AiWordBatchReplaceResult editBatchRes;
    QVERIFY2(AiWordEditEngine::applyBatchReplacements(editBatchReq, editBatchRes), qPrintable(editBatchRes.error));
    QVERIFY(editBatchRes.totalReplacements >= 1);

    AiOoxmlPackage pkgAfterRep;
    QVERIFY(pkgAfterRep.open(ommlProtectedOut, AiOoxmlArchive::effectiveDefaultLimits()));
    const QString xmlAfterRep = QString::fromUtf8(pkgAfterRep.partBytes(QStringLiteral("word/document.xml")));
    QVERIFY2(xmlAfterRep.contains(QStringLiteral("Базовая мощность 2500 Вт")),
             "Normal paragraph text must be replaced");
    QVERIFY2(xmlAfterRep.contains(QStringLiteral("<m:t>1000</m:t>")),
             "Existing <m:oMath> formula content must be strictly protected from plain text replacements!");

    // 5. Verify replace_image, split_table_cell, delete_table_column keep grid valid
    const QJsonObject edit2Res = svc.executeTool(QStringLiteral("edit_word_document"), QJsonObject{
        {QStringLiteral("file_path"), editedDocx},
        {QStringLiteral("output_path"), replacedImgDocx},
        {QStringLiteral("replace_image"), QJsonArray{
            QJsonObject{{QStringLiteral("image_index"), 0}, {QStringLiteral("image_path"), diagPng2}, {QStringLiteral("width_mm"), 95}}
        }},
        {QStringLiteral("split_table_cell"), QJsonArray{
            QJsonObject{{QStringLiteral("table_index"), 0}, {QStringLiteral("row"), 1}, {QStringLiteral("col"), 2}}
        }},
        {QStringLiteral("delete_table_column"), QJsonArray{
            QJsonObject{{QStringLiteral("table_index"), 0}, {QStringLiteral("col_index"), 3}}
        }}
    }, trusted);
    QVERIFY2(edit2Res.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(edit2Res).toJson(QJsonDocument::Compact))));
    AiOoxmlPackage pkg2;
    QVERIFY(pkg2.open(replacedImgDocx, AiOoxmlArchive::effectiveDefaultLimits()));
    QDomDocument docDom2;
    QVERIFY(AiOoxmlPackage::setDomContentPreserveSpaces(docDom2, pkg2.partBytes(QStringLiteral("word/document.xml"))));
    const QList<QDomElement> tbls2 = AiWordProEngine::collectIndexedTables(docDom2.documentElement().firstChildElement(QStringLiteral("w:body")));
    QCOMPARE(tbls2.size(), 1);
    QVERIFY2(AiWordStructureEditor::validateTableGrid(tbls2.first(), &err), qPrintable(err));
    QCOMPARE(tbls2.first().firstChildElement(QStringLiteral("w:tblGrid")).elementsByTagName(QStringLiteral("w:gridCol")).count(), 3);

    // 6. Visual render of the industrial edited .docx via AiNativeOfficeRenderer (no MS Office/LibreOffice)
    QList<QImage> pages;
    AiNativeOfficeRenderResult renderRes;
    QVERIFY2(AiNativeOfficeRenderer::renderToImages(editedDocx, pages, renderRes), qPrintable(renderRes.error));
    QVERIFY(!pages.isEmpty());
    QVERIFY(renderRes.tablesRendered >= 1);
    QVERIFY(renderRes.imagesRendered >= 1);
    QVERIFY(renderRes.formulasRendered >= 1);
}

void tst_AiWave4Product::testW501To03Wave4EnginesExecuteToolAutonomousPlanStagingAndBoundary()
{
    AiHostRegistry::setHost(nullptr);
    AiAgentService svc;

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString wsDir = tmp.filePath(QStringLiteral("ws_w5"));
    const QString outsideDir = tmp.filePath(QStringLiteral("outside_w5"));
    const QString sbDir = tmp.filePath(QStringLiteral("sb_w5"));
    QVERIFY(QDir().mkpath(wsDir));
    QVERIFY(QDir().mkpath(outsideDir));
    QVERIFY(QDir().mkpath(sbDir));

    // Helper: create a clean vector PDF with crisp geometric lines & text
    auto writeVectorPdf = [](const QString &path, const QString &sheetCode, const QString &label, bool shiftedExtraBox) -> bool {
        QPdfWriter writer(path);
        writer.setResolution(150);
        writer.setPageLayout(QPageLayout(QPageSize(QPageSize::A4), QPageLayout::Landscape, QMarginsF(0, 0, 0, 0)));
        QPainter p(&writer);
        if (!p.isActive()) return false;
        p.setPen(QPen(Qt::black, 4));
        p.drawRect(120, 120, 1200, 750);
        p.drawLine(120, 480, 1320, 480);
        p.drawLine(720, 120, 720, 870);
        if (shiftedExtraBox) {
            p.setPen(QPen(Qt::darkRed, 6));
            p.drawRect(820, 220, 320, 200);
        }
        QFont f(QStringLiteral("DejaVu Sans"), 14);
        p.setFont(f);
        p.setPen(Qt::black);
        p.drawText(160, 200, label);
        p.drawText(1020, 820, sheetCode);
        p.end();
        return QFileInfo::exists(path) && QFileInfo(path).size() > 500;
    };

    const QString rev1Pdf = QDir(wsDir).filePath(QStringLiteral("drawing_rev1.pdf"));
    const QString rev2Pdf = QDir(wsDir).filePath(QStringLiteral("drawing_rev2.pdf"));
    const QString outsidePdf = QDir(outsideDir).filePath(QStringLiteral("outside.pdf"));
    QVERIFY(writeVectorPdf(rev1Pdf, QStringLiteral("AR-01"), QStringLiteral("Floor Plan Rev 1 — Corridor 3000 mm"), false));
    QVERIFY(writeVectorPdf(rev2Pdf, QStringLiteral("AR-01"), QStringLiteral("Floor Plan Rev 2 — Corridor 3400 mm"), true));
    QVERIFY(writeVectorPdf(outsidePdf, QStringLiteral("OUT-01"), QStringLiteral("Outside PDF"), false));

    // Build Autonomous execution context with strict AiFileBoundaryPolicy
    AiToolExecutionContext autoCtx = AiToolExecutionContext::makeInteractiveChat(2 /*Autonomous*/, {wsDir}, false);
    autoCtx.fileBoundary.enforceBoundaries = true;
    autoCtx.fileBoundary.blockNetworkPaths = true;
    autoCtx.fileBoundary.allowedReadRoots = {wsDir};
    autoCtx.fileBoundary.allowedWriteRoots = {wsDir};
    autoCtx.fileBoundary.workspaceOutputRoot = wsDir;
    autoCtx.fileBoundary.tempWorkingRoot = sbDir;
    autoCtx.fileBoundary.allowTempReads = true;
    autoCtx.fileBoundary.allowTempWrites = true;

    AiWorkspaceOverlay stagingOverlay;
    stagingOverlay.configure(AiWorkspaceOverlayMode::PlanStaging, {wsDir}, sbDir);
    AiToolExecutionContext planBaseCtx = AiToolExecutionContext::makeInteractiveChat(0 /*PlanStaging*/, {wsDir}, false);

    // ------------------------------------------------------------------
    // 1. Canonical showcase & readOnly / unknown-args / boundary checks
    // ------------------------------------------------------------------
    {
        bool inspectPdfVisible = false;
        for (const QJsonValue &v : svc.openAiToolDefinitionsForProfile(false, QStringLiteral("UNIVERSAL"), AiToolScope::All)) {
            if (v.toObject().value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString() == QLatin1String("inspect_pdf_booklet")) {
                inspectPdfVisible = true;
                break;
            }
        }
        QVERIFY2(inspectPdfVisible, "inspect_pdf_booklet must be a canonical visible tool in UNIVERSAL & RU_GOST");

        // isReadOnlyToolCall must distinguish read vs write invocations of inspect_pdf_booklet
        QVERIFY(svc.isReadOnlyToolCall(QStringLiteral("inspect_pdf_booklet"),
                                       QJsonObject{{QStringLiteral("file_path"), rev2Pdf}}));
        QVERIFY(svc.isReadOnlyToolCall(QStringLiteral("inspect_pdf_booklet"),
                                       QJsonObject{{QStringLiteral("file_path"), rev2Pdf},
                                                   {QStringLiteral("compare_with_path"), rev1Pdf}}));
        QVERIFY(!svc.isReadOnlyToolCall(QStringLiteral("inspect_pdf_booklet"),
                                        QJsonObject{{QStringLiteral("file_path"), rev2Pdf},
                                                    {QStringLiteral("export_dxf_path"), QDir(wsDir).filePath(QStringLiteral("x.dxf"))}}));
        QVERIFY(!svc.isReadOnlyToolCall(QStringLiteral("inspect_pdf_booklet"),
                                        QJsonObject{{QStringLiteral("file_path"), rev2Pdf},
                                                    {QStringLiteral("compare_with_path"), rev1Pdf},
                                                    {QStringLiteral("output_diff_pdf"), QDir(wsDir).filePath(QStringLiteral("d.pdf"))}}));

        // Alias normalization + unknown-args validation
        const QJsonObject normDxf = AiAgentService::normalizeToolArguments(
            QStringLiteral("inspect_pdf_booklet"),
            QJsonObject{
                {QStringLiteral("file_path"), rev2Pdf},
                {QStringLiteral("output_path"), QDir(wsDir).filePath(QStringLiteral("alias_out.dxf"))},
                {QStringLiteral("scale"), QStringLiteral("1:100")},
                {QStringLiteral("page"), 1}
            });
        QCOMPARE(normDxf.value(QStringLiteral("export_dxf_path")).toString(), QDir(wsDir).filePath(QStringLiteral("alias_out.dxf")));
        QCOMPARE(normDxf.value(QStringLiteral("drawing_scale")).toString(), QStringLiteral("1:100"));
        QCOMPARE(normDxf.value(QStringLiteral("export_page")).toInt(), 1);
        QVERIFY2(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_pdf_booklet"), normDxf).ok,
                 qPrintable(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_pdf_booklet"), normDxf).error));

        const QJsonObject normDiff = AiAgentService::normalizeToolArguments(
            QStringLiteral("inspect_pdf_booklet"),
            QJsonObject{
                {QStringLiteral("file_path_old"), rev1Pdf},
                {QStringLiteral("file_path_new"), rev2Pdf},
                {QStringLiteral("output_path"), QDir(wsDir).filePath(QStringLiteral("alias_diff.pdf"))}
            });
        QCOMPARE(normDiff.value(QStringLiteral("compare_with_path")).toString(), rev1Pdf);
        QCOMPARE(normDiff.value(QStringLiteral("file_path")).toString(), rev2Pdf);
        QCOMPARE(normDiff.value(QStringLiteral("output_diff_pdf")).toString(), QDir(wsDir).filePath(QStringLiteral("alias_diff.pdf")));
        QVERIFY2(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_pdf_booklet"), normDiff).ok,
                 qPrintable(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_pdf_booklet"), normDiff).error));

        // Unknown-args validation for Wave-4 front-matter, slicer, twin & DWG auto_zoom_issues
        QVERIFY(AiAgentService::validateTopLevelArguments(QStringLiteral("assemble_expertise_booklet"), QJsonObject{
            {QStringLiteral("title_page"), true}, {QStringLiteral("table_of_contents"), true},
            {QStringLiteral("stamp_page_numbers"), true}, {QStringLiteral("page_number_corner"), QStringLiteral("top_right")},
            {QStringLiteral("standards_profile"), QStringLiteral("RU_GOST")}, {QStringLiteral("organization"), QStringLiteral("EngiCore")}
        }).ok);
        QVERIFY(AiAgentService::validateTopLevelArguments(QStringLiteral("audit_dwg"), QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("a.dwg")}, {QStringLiteral("deep"), true},
            {QStringLiteral("auto_zoom_issues"), true}
        }).ok);
        QVERIFY(AiAgentService::validateTopLevelArguments(QStringLiteral("slice_ifc_to_dwg"), QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("a.ifc")},
            {QStringLiteral("title_block_mass_text"), QStringLiteral("4,25 кг")},
            {QStringLiteral("title_block_material"), QStringLiteral("Сталь 45")},
            {QStringLiteral("title_block_form"), 1}
        }).ok);
        QVERIFY(AiAgentService::validateTopLevelArguments(QStringLiteral("build_ifc_from_twin"), QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("twin.json")},
            {QStringLiteral("author"), QStringLiteral("Engineer")},
            {QStringLiteral("organization"), QStringLiteral("EngiCore")}
        }).ok);

        // File-boundary policy denies out-of-workspace compare_with_path, export_dxf_path, output_diff_pdf
        const QJsonObject denyCompare = svc.executeTool(
            QStringLiteral("inspect_pdf_booklet"),
            QJsonObject{{QStringLiteral("file_path"), rev2Pdf}, {QStringLiteral("compare_with_path"), outsidePdf}},
            autoCtx);
        QVERIFY2(!denyCompare.value(QStringLiteral("ok")).toBool(true) && denyCompare.value(QStringLiteral("denied")).toBool(false),
                 "compare_with_path outside workspace must be denied by AiFileBoundaryPolicy");

        const QJsonObject denyDxf = svc.executeTool(
            QStringLiteral("inspect_pdf_booklet"),
            QJsonObject{{QStringLiteral("file_path"), rev2Pdf},
                        {QStringLiteral("export_dxf_path"), QDir(outsideDir).filePath(QStringLiteral("escape.dxf"))}},
            autoCtx);
        QVERIFY2(!denyDxf.value(QStringLiteral("ok")).toBool(true) && denyDxf.value(QStringLiteral("denied")).toBool(false),
                 "export_dxf_path outside workspace must be denied by AiFileBoundaryPolicy");

        const QJsonObject denyDiff = svc.executeTool(
            QStringLiteral("inspect_pdf_booklet"),
            QJsonObject{{QStringLiteral("file_path"), rev2Pdf},
                        {QStringLiteral("compare_with_path"), rev1Pdf},
                        {QStringLiteral("output_diff_pdf"), QDir(outsideDir).filePath(QStringLiteral("escape_diff.pdf"))}},
            autoCtx);
        QVERIFY2(!denyDiff.value(QStringLiteral("ok")).toBool(true) && denyDiff.value(QStringLiteral("denied")).toBool(false),
                 "output_diff_pdf outside workspace must be denied by AiFileBoundaryPolicy");
    }

    // ------------------------------------------------------------------
    // 2. inspect_pdf_booklet PDF -> DXF (PlanStaging & Autonomous)
    // ------------------------------------------------------------------
    {
        const QString stagedDxfTarget = QDir(wsDir).filePath(QStringLiteral("staged_plan.dxf"));
        const QJsonObject dxfArgs{
            {QStringLiteral("file_path"), rev2Pdf},
            {QStringLiteral("export_dxf_path"), stagedDxfTarget},
            {QStringLiteral("export_page"), 1},
            {QStringLiteral("drawing_scale"), QStringLiteral("1:100")},
            {QStringLiteral("dxf_layer_mode"), QStringLiteral("kind")}
        };
        QVERIFY2(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_pdf_booklet"), dxfArgs).ok,
                 qPrintable(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_pdf_booklet"), dxfArgs).error));

        const QJsonObject stageRes = stagingOverlay.executeTool(svc, QStringLiteral("inspect_pdf_booklet"), dxfArgs, planBaseCtx);
        QVERIFY2(stageRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(stageRes).toJson(QJsonDocument::Compact))));
        QVERIFY2(!QFileInfo::exists(stagedDxfTarget), "PlanStaging must not write DXF directly into workspace before apply");
        QVERIFY2(stagingOverlay.hasDraft(stagedDxfTarget), "PlanStaging must register staged DXF draft");
        QString applyErr;
        QVERIFY2(stagingOverlay.applyTargetToDisk(stagedDxfTarget, &applyErr), qPrintable(applyErr));
        QVERIFY2(QFileInfo::exists(stagedDxfTarget) && QFileInfo(stagedDxfTarget).size() > 200,
                 "Applied DXF must exist on disk");

        const QString autoDxfTarget = QDir(wsDir).filePath(QStringLiteral("auto_plan.dxf"));
        const QJsonObject autoDxfArgs{
            {QStringLiteral("file_path"), rev2Pdf},
            {QStringLiteral("export_dxf_path"), autoDxfTarget},
            {QStringLiteral("drawing_scale"), QStringLiteral("1:50")}
        };
        const QJsonObject autoRes = svc.executeTool(QStringLiteral("inspect_pdf_booklet"), autoDxfArgs, autoCtx);
        QVERIFY2(autoRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(autoRes).toJson(QJsonDocument::Compact))));
        QVERIFY2(QFileInfo::exists(autoDxfTarget) && QFileInfo(autoDxfTarget).size() > 200,
                 "Autonomous inspect_pdf_booklet must write DXF directly inside workspace");
    }

    // ------------------------------------------------------------------
    // 3. inspect_pdf_booklet Redline-Diff (PlanStaging & Autonomous)
    // ------------------------------------------------------------------
    {
        const QString stagedDiffTarget = QDir(wsDir).filePath(QStringLiteral("staged_redline.pdf"));
        const QJsonObject diffArgs{
            {QStringLiteral("file_path"), rev2Pdf},
            {QStringLiteral("compare_with_path"), rev1Pdf},
            {QStringLiteral("output_diff_pdf"), stagedDiffTarget},
            {QStringLiteral("include_diff_images"), true},
            {QStringLiteral("max_diff_images"), 2}
        };
        QVERIFY2(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_pdf_booklet"), diffArgs).ok,
                 qPrintable(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_pdf_booklet"), diffArgs).error));

        const QJsonObject stageRes = stagingOverlay.executeTool(svc, QStringLiteral("inspect_pdf_booklet"), diffArgs, planBaseCtx);
        QVERIFY2(stageRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(stageRes).toJson(QJsonDocument::Compact))));
        QVERIFY2(!QFileInfo::exists(stagedDiffTarget), "PlanStaging must not write diff PDF directly into workspace");
        QVERIFY2(stagingOverlay.hasDraft(stagedDiffTarget), "PlanStaging must register staged diff PDF draft");
        QVERIFY(!stageRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("changed_pages")).toArray().isEmpty());

        const QString autoDiffTarget = QDir(wsDir).filePath(QStringLiteral("auto_redline.pdf"));
        const QJsonObject autoDiffArgs{
            {QStringLiteral("file_path"), rev2Pdf},
            {QStringLiteral("compare_with_path"), rev1Pdf},
            {QStringLiteral("output_diff_pdf"), autoDiffTarget},
            {QStringLiteral("include_diff_images"), true}
        };
        const QJsonObject autoRes = svc.executeTool(QStringLiteral("inspect_pdf_booklet"), autoDiffArgs, autoCtx);
        QVERIFY2(autoRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(autoRes).toJson(QJsonDocument::Compact))));
        QVERIFY2(QFileInfo::exists(autoDiffTarget) && QFileInfo(autoDiffTarget).size() > 500,
                 "Autonomous Redline-Diff PDF must be created in workspace");
    }

    // ------------------------------------------------------------------
    // 4. build_cad_3d (build_parametric, 2 parts, mates[], Steel_45, STEP + DWG)
    //    & native inspect_step_iges (skip_system_discovery=true, NO FreeCAD!)
    // ------------------------------------------------------------------
    const bool hasDwgCore = !AiDwgEngine::findDwgCoreExe().isEmpty();
    QString generatedStepPath;
    {
        const QString cadOutDir = QDir(wsDir).filePath(QStringLiteral("cad3d_flange"));
        const QJsonObject rawCadArgs{
            {QStringLiteral("mode"), QStringLiteral("build_parametric")},
            {QStringLiteral("name"), QStringLiteral("flange_assembly")},
            {QStringLiteral("material"), QStringLiteral("Steel_45")},
            {QStringLiteral("output_dir"), cadOutDir},
            {QStringLiteral("export_step"), true},
            {QStringLiteral("export_stl"), true},
            {QStringLiteral("export_dwg"), hasDwgCore},
            {QStringLiteral("dwg_views"), QJsonArray{QStringLiteral("front"), QStringLiteral("section"), QStringLiteral("top")}},
            {QStringLiteral("section_axis"), QStringLiteral("y")},
            {QStringLiteral("section_name"), QStringLiteral("А-А")},
            {QStringLiteral("render_views"), QJsonArray{}},
            {QStringLiteral("parts"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("flange_base")},
                    {QStringLiteral("type"), QStringLiteral("cylinder")},
                    {QStringLiteral("radius"), 60.0},
                    {QStringLiteral("height"), 20.0},
                    {QStringLiteral("holes"), QJsonArray{
                        QJsonObject{{QStringLiteral("center"), QJsonArray{0.0, 0.0}}, {QStringLiteral("diameter"), 30.0}}
                    }}
                },
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("hub_collar")},
                    {QStringLiteral("type"), QStringLiteral("cylinder")},
                    {QStringLiteral("radius"), 35.0},
                    {QStringLiteral("height"), 30.0},
                    {QStringLiteral("translate"), QJsonArray{120.0, 50.0, 0.0}},
                    {QStringLiteral("holes"), QJsonArray{
                        QJsonObject{{QStringLiteral("center"), QJsonArray{0.0, 0.0}}, {QStringLiteral("diameter"), 30.0}}
                    }}
                }
            }},
            {QStringLiteral("mates"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("concentric")}, // alias -> coaxial
                    {QStringLiteral("target"), QStringLiteral("flange_base")},
                    {QStringLiteral("part"), QStringLiteral("hub_collar")},
                    {QStringLiteral("axis"), QStringLiteral("axis_z")}
                },
                QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("coincident")},
                    {QStringLiteral("target"), QStringLiteral("flange_base")},
                    {QStringLiteral("part"), QStringLiteral("hub_collar")},
                    {QStringLiteral("target_face"), QStringLiteral("top")},
                    {QStringLiteral("part_face"), QStringLiteral("bottom")}
                }
            }}
        };
        const QJsonObject normCadArgs = AiAgentService::normalizeToolArguments(QStringLiteral("build_cad_3d"), rawCadArgs);
        QVERIFY2(AiAgentService::validateTopLevelArguments(QStringLiteral("build_cad_3d"), normCadArgs).ok,
                 qPrintable(AiAgentService::validateTopLevelArguments(QStringLiteral("build_cad_3d"), normCadArgs).error));
        QCOMPARE(normCadArgs.value(QStringLiteral("mates")).toArray().at(0).toObject().value(QStringLiteral("type")).toString(),
                 QStringLiteral("coaxial"));

        const QJsonObject cadRes = svc.executeTool(QStringLiteral("build_cad_3d"), rawCadArgs, autoCtx);
        QVERIFY2(cadRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(cadRes).toJson(QJsonDocument::Compact))));
        const QJsonObject cr = cadRes.value(QStringLiteral("result")).toObject();
        generatedStepPath = cr.value(QStringLiteral("step_path")).toString();
        QVERIFY2(!generatedStepPath.isEmpty() && QFileInfo::exists(generatedStepPath),
                 "build_cad_3d(build_parametric) must export native STEP AP214 file");
        QVERIFY(cr.value(QStringLiteral("mass_kg")).toDouble() > 0.5);
        QVERIFY(!cr.value(QStringLiteral("mass_properties")).toObject().value(QStringLiteral("mass_title_block_gost")).toString().isEmpty());
        QVERIFY(!cr.value(QStringLiteral("mates_applied")).toArray().isEmpty());
        if (hasDwgCore) {
            const QString dwgPath = cr.value(QStringLiteral("dwg_path")).toString();
            QVERIFY2(!dwgPath.isEmpty() && QFileInfo::exists(dwgPath), "build_cad_3d must produce synchronized 2D DWG");
        }

        // Pure native C++20 inspect_step_iges (skip_system_discovery=true, NO FreeCAD!)
        const QJsonObject stepInspectArgs{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), generatedStepPath},
            {QStringLiteral("skip_system_discovery"), true}
        };
        QVERIFY2(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_step_iges"), stepInspectArgs).ok,
                 qPrintable(AiAgentService::validateTopLevelArguments(QStringLiteral("inspect_step_iges"), stepInspectArgs).error));

        const QJsonObject stepRes = svc.executeTool(QStringLiteral("inspect_step_iges"), stepInspectArgs, autoCtx);
        QVERIFY2(stepRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(stepRes).toJson(QJsonDocument::Compact))));
        const QJsonObject sr = stepRes.value(QStringLiteral("result")).toObject();
        QVERIFY2(sr.value(QStringLiteral("native_step_engine")).toBool(false),
                 "inspect_step_iges must use native AiStepExchange without FreeCAD");
        QVERIFY(sr.value(QStringLiteral("parts_count")).toInt() >= 2);

        // Native STEP inspect also allowed in ReadOnly context when skip_system_discovery=true!
        AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly(QStringLiteral("readonly"), false);
        const QJsonObject roStepRes = svc.executeTool(QStringLiteral("inspect_step_iges"), stepInspectArgs, roCtx);
        QVERIFY2(roStepRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(roStepRes).toJson(QJsonDocument::Compact))));

        // Native STEP -> STL conversion in PlanStaging overlay
        const QString stagedStl = QDir(wsDir).filePath(QStringLiteral("from_step.stl"));
        const QJsonObject stepConvArgs{
            {QStringLiteral("mode"), QStringLiteral("convert_to_stl")},
            {QStringLiteral("file_path"), generatedStepPath},
            {QStringLiteral("output_path"), stagedStl},
            {QStringLiteral("skip_system_discovery"), true}
        };
        const QJsonObject stageConvRes = stagingOverlay.executeTool(svc, QStringLiteral("inspect_step_iges"), stepConvArgs, planBaseCtx);
        QVERIFY2(stageConvRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(stageConvRes).toJson(QJsonDocument::Compact))));
        QVERIFY2(!QFileInfo::exists(stagedStl), "PlanStaging must stage STEP conversion output in sandbox");
        QVERIFY2(stagingOverlay.hasDraft(stagedStl), "PlanStaging must register staged STL draft");
    }

    // ------------------------------------------------------------------
    // 5. extract_twin_from_dwg on architectural double-line DWG & mech_assembly_v1 DWG
    // ------------------------------------------------------------------
    if (hasDwgCore) {
        // 5a. Architectural double-line wall room (200 mm thick)
        const QString archDwg = QDir(wsDir).filePath(QStringLiteral("arch_doubleline.dwg"));
        const QJsonObject buildArchRes = svc.executeTool(QStringLiteral("build_dwg_drawing"), QJsonObject{
            {QStringLiteral("output_path"), archDwg},
            {QStringLiteral("units"), QStringLiteral("Millimeters")},
            {QStringLiteral("scale"), QStringLiteral("1:100")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("A-WALL")}, {QStringLiteral("p1"), QJsonArray{0, 0}}, {QStringLiteral("p2"), QJsonArray{6000, 0}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("A-WALL")}, {QStringLiteral("p1"), QJsonArray{0, 200}}, {QStringLiteral("p2"), QJsonArray{6000, 200}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("A-WALL")}, {QStringLiteral("p1"), QJsonArray{0, 4000}}, {QStringLiteral("p2"), QJsonArray{6000, 4000}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("A-WALL")}, {QStringLiteral("p1"), QJsonArray{0, 4200}}, {QStringLiteral("p2"), QJsonArray{6000, 4200}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("A-WALL")}, {QStringLiteral("p1"), QJsonArray{0, 0}}, {QStringLiteral("p2"), QJsonArray{0, 4200}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("A-WALL")}, {QStringLiteral("p1"), QJsonArray{200, 0}}, {QStringLiteral("p2"), QJsonArray{200, 4200}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("A-WALL")}, {QStringLiteral("p1"), QJsonArray{5800, 0}}, {QStringLiteral("p2"), QJsonArray{5800, 4200}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("A-WALL")}, {QStringLiteral("p1"), QJsonArray{6000, 0}}, {QStringLiteral("p2"), QJsonArray{6000, 4200}}}
            }}
        }, autoCtx);
        QVERIFY2(buildArchRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(buildArchRes).toJson(QJsonDocument::Compact))));

        const QString archTwinOut = QDir(wsDir).filePath(QStringLiteral("arch_twin.json"));
        const QJsonObject extArchArgs{
            {QStringLiteral("file_path"), archDwg},
            {QStringLiteral("output_path"), archTwinOut},
            {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
            {QStringLiteral("stage"), QStringLiteral("Р")},
            {QStringLiteral("datum_dedupe_mm"), 25.0}
        };
        QVERIFY2(AiAgentService::validateTopLevelArguments(QStringLiteral("extract_twin_from_dwg"), extArchArgs).ok,
                 qPrintable(AiAgentService::validateTopLevelArguments(QStringLiteral("extract_twin_from_dwg"), extArchArgs).error));

        const QJsonObject extArchRes = svc.executeTool(QStringLiteral("extract_twin_from_dwg"), extArchArgs, autoCtx);
        QVERIFY2(extArchRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(extArchRes).toJson(QJsonDocument::Compact))));
        QVERIFY(QFileInfo::exists(archTwinOut));
        const QJsonObject archTwin = extArchRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("twin_json")).toObject();
        QCOMPARE(archTwin.value(QStringLiteral("domain")).toString(), QStringLiteral("aec_building_v1"));
        QVERIFY2(archTwin.value(QStringLiteral("domain_data")).toObject().value(QStringLiteral("walls")).toArray().size() >= 4,
                 "Double-line architectural DWG must reconstruct >= 4 walls");

        // 5b. Mechanical assembly DWG -> auto-detected mech_assembly_v1
        const QString mechDwg = QDir(wsDir).filePath(QStringLiteral("mech_assembly.dwg"));
        const QJsonArray mechEnts = QJsonDocument::fromJson(QByteArrayLiteral(R"([
          {"type":"rect","layer":"Контур","p1":[0,0],"p2":[200,120]},
          {"type":"rect","layer":"Контур","p1":[-60,45],"p2":[260,75]},
          {"type":"leader","text":"1","target":[60,20],"landing":[40,-40]},
          {"type":"leader","text":"2","target":[-40,60],"landing":[-60,150],"shelf_dir":"left"},
          {"type":"gost_table","title":"Спецификация","pos":[400,200],
           "headers":["Поз.","Обозначение","Наименование","Кол.","Масса, кг","Примечание"],
           "rows":[["1","ФЛ-01","Фланец","1","4,2","Сталь 45"],
                   ["2","ФЛ-02","Втулка","1","1,1","Сталь 45"]]}
        ])")).array();
        const QJsonObject buildMechRes = svc.executeTool(QStringLiteral("build_dwg_drawing"), QJsonObject{
            {QStringLiteral("output_path"), mechDwg},
            {QStringLiteral("scale"), QStringLiteral("1:1")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("entities"), mechEnts}
        }, autoCtx);
        QVERIFY2(buildMechRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(buildMechRes).toJson(QJsonDocument::Compact))));

        const QString stagedMechTwin = QDir(wsDir).filePath(QStringLiteral("mech_twin.json"));
        const QJsonObject extMechArgs{
            {QStringLiteral("file_path"), mechDwg},
            {QStringLiteral("output_path"), stagedMechTwin}
        };
        const QJsonObject extMechRes = stagingOverlay.executeTool(svc, QStringLiteral("extract_twin_from_dwg"), extMechArgs, planBaseCtx);
        QVERIFY2(extMechRes.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(extMechRes).toJson(QJsonDocument::Compact))));
        QVERIFY2(!QFileInfo::exists(stagedMechTwin), "PlanStaging must stage extracted mech twin JSON in sandbox");
        QVERIFY2(stagingOverlay.hasDraft(stagedMechTwin), "PlanStaging must register staged mech twin draft");
        const QJsonObject mechTwin = extMechRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("twin_json")).toObject();
        QCOMPARE(mechTwin.value(QStringLiteral("domain")).toString(), QStringLiteral("mech_assembly_v1"));
    }
}

void tst_AiWave4Product::testW504DomainGuideZeroHiddenAliasesAndWave4Cookbooks()
{
    AiHostRegistry::setHost(nullptr);
    AiAgentService svc;

    // 1. Collect every hidden alias from toolDefinitions()
    QStringList hiddenAliases;
    for (const QJsonValue &v : svc.toolDefinitions()) {
        const QJsonObject def = v.toObject();
        if (!def.value(QStringLiteral("hiddenAliasOf")).toString().trimmed().isEmpty()) {
            hiddenAliases.append(def.value(QStringLiteral("name")).toString().trimmed());
        }
    }
    QVERIFY2(hiddenAliases.size() >= 40,
             qPrintable(QStringLiteral("Expected >=40 hidden aliases, got %1").arg(hiddenAliases.size())));

    auto assertNoHiddenAliases = [&](const QString &label, const QString &text) {
        QStringList leaked;
        for (const QString &alias : hiddenAliases) {
            const QRegularExpression re(QStringLiteral("\\b%1\\b").arg(QRegularExpression::escape(alias)));
            if (re.match(text).hasMatch()) {
                leaked.append(alias);
            }
        }
        QVERIFY2(leaked.isEmpty(),
                 qPrintable(QStringLiteral("%1 advertises hidden alias(es): %2")
                                .arg(label, leaked.join(QStringLiteral(", ")))));
    };

    // 2. Base system prompts (compact & full, RU & EN, vision & text-only, all 4 standards profiles)
    //    must advertise ZERO hidden aliases from kHiddenAliasOf.
    for (const QString &lang : {QStringLiteral("ru"), QStringLiteral("en")}) {
        for (bool compact : {false, true}) {
            for (bool vision : {false, true}) {
                const QString core = AiDomainGuide::coreSystemPromptLayer(
                    compact, lang, vision, /*dynamicToolGroups=*/false, {});
                assertNoHiddenAliases(
                    QStringLiteral("coreSystemPromptLayer(lang=%1,compact=%2,vision=%3)")
                        .arg(lang).arg(compact).arg(vision),
                    core);
            }
            for (const QString &prof : {QStringLiteral("RU_GOST"), QStringLiteral("ISO_5457"),
                                        QStringLiteral("ASME_Y14"), QStringLiteral("UNIVERSAL")}) {
                AiSystemPromptOptions opts;
                opts.compact = compact;
                opts.language = lang;
                opts.standardsProfileId = prof;
                opts.supportsVision = true;
                opts.dynamicToolGroups = false;
                const QString assembled = AiDomainGuide::assembleSystemPrompt(opts);
                assertNoHiddenAliases(
                    QStringLiteral("assembleSystemPrompt(lang=%1,compact=%2,profile=%3)")
                        .arg(lang).arg(compact).arg(prof),
                    assembled);
            }
        }
    }

    // 3. All 6 cookbooks (RU & EN) must be free of hidden aliases and teach key Wave-4 workflows
    const QStringList topics = AiDomainGuide::availableCookbookTopics();
    QCOMPARE(topics.size(), 6);
    for (const QString &lang : {QStringLiteral("ru"), QStringLiteral("en")}) {
        for (const QString &topic : topics) {
            const QString cb = AiDomainGuide::cookbookByTopic(topic, lang);
            QVERIFY2(!cb.isEmpty(), qPrintable(QStringLiteral("Empty cookbook %1/%2").arg(topic, lang)));
            assertNoHiddenAliases(QStringLiteral("cookbook(%1,%2)").arg(topic, lang), cb);
        }

        const QString office = AiDomainGuide::cookbookByTopic(QStringLiteral("office_docs"), lang);
        for (const char *kw : {"inspect_pdf_booklet", "export_dxf_path", "compare_with_path",
                               "output_diff_pdf", "extract_tables", "audit_project_consistency"}) {
            QVERIFY2(office.contains(QLatin1String(kw)),
                     qPrintable(QStringLiteral("office_docs(%1) missing %2").arg(lang, QLatin1String(kw))));
        }

        const QString twin3d = AiDomainGuide::cookbookByTopic(QStringLiteral("twin_3d"), lang);
        for (const char *kw : {"build_cad_3d", "mates", "Steel_45", "export_step",
                               "ANSI31", "extract_twin_from_dwg", "IfcFlowSegment", "mech_assembly_v1"}) {
            QVERIFY2(twin3d.contains(QLatin1String(kw)),
                     qPrintable(QStringLiteral("twin_3d(%1) missing %2").arg(lang, QLatin1String(kw))));
        }

        const QString dwgEdit = AiDomainGuide::cookbookByTopic(QStringLiteral("dwg_edit"), lang);
        for (const char *kw : {"inspect_pdf_booklet", "export_dxf_path", "auto_zoom_issues", "modify_dwg_geometry"}) {
            QVERIFY2(dwgEdit.contains(QLatin1String(kw)),
                     qPrintable(QStringLiteral("dwg_edit(%1) missing %2").arg(lang, QLatin1String(kw))));
        }

        const QString cadScript = AiDomainGuide::cookbookByTopic(QStringLiteral("cad_script"), lang);
        for (const char *kw : {"auto_zoom_issues", "ANSI31", "cad.hatchWithHoles", "cad.centerline"}) {
            QVERIFY2(cadScript.contains(QLatin1String(kw)),
                     qPrintable(QStringLiteral("cad_script(%1) missing %2").arg(lang, QLatin1String(kw))));
        }

        const QString calcs = AiDomainGuide::cookbookByTopic(QStringLiteral("engineering_calcs"), lang);
        for (const char *kw : {"engineering_calc", "AiMaterialCatalog", "build_cad_3d"}) {
            QVERIFY2(calcs.contains(QLatin1String(kw)),
                     qPrintable(QStringLiteral("engineering_calcs(%1) missing %2").arg(lang, QLatin1String(kw))));
        }

        const QString ws = AiDomainGuide::cookbookByTopic(QStringLiteral("mcp_workspace"), lang);
        for (const char *kw : {"delegate_engineering_task", "search_workspace_files",
                               "manage_project_knowledge", "request_tool_group", "export_dxf_path"}) {
            QVERIFY2(ws.contains(QLatin1String(kw)),
                     qPrintable(QStringLiteral("mcp_workspace(%1) missing %2").arg(lang, QLatin1String(kw))));
        }
    }
}

void tst_AiWave4Product::testW505Wave4IndustrialEvalPresetScriptedReplayAndGraders()
{
    AiHostRegistry::setHost(nullptr);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QStringList expectedCases = {
        QStringLiteral("w4_pdf_drawing_to_cad_and_reconcile"),
        QStringLiteral("w4_pdf_revision_redline_audit"),
        QStringLiteral("w4_mech_3d_step_mates_and_eskd_section"),
        QStringLiteral("w4_brownfield_dwg_to_twin_and_ifc_mep")
    };

    // 1. Verify wave4_industrial preset exists, contains all 4 cases, and prompts leak ZERO tool names
    bool foundPreset = false;
    QStringList presetCaseIds;
    for (const auto &pr : AiEvalEngine::builtInPresets()) {
        if (pr.id == QLatin1String("wave4_industrial")) {
            foundPreset = true;
            presetCaseIds = pr.caseIds;
            break;
        }
    }
    QVERIFY2(foundPreset, "wave4_industrial preset must exist in AiEvalEngine::builtInPresets()");
    QCOMPARE(presetCaseIds, expectedCases);

    const QStringList forbiddenToolHints = {
        QStringLiteral("inspect_pdf_booklet"),
        QStringLiteral("modify_dwg_geometry"),
        QStringLiteral("build_cad_3d"),
        QStringLiteral("extract_twin_from_dwg"),
        QStringLiteral("save_project_twin"),
        QStringLiteral("build_ifc_from_twin"),
        QStringLiteral("detect_ifc_clashes"),
        QStringLiteral("audit_ifc_model"),
        QStringLiteral("audit_project_consistency")
    };

    const bool hasDwgCore = !AiDwgEngine::findDwgCoreExe().isEmpty();

    // 2. Fixture build + negative grader check (empty outputs must FAIL every case honestly)
    for (const QString &cid : expectedCases) {
        if (!hasDwgCore && cid == QLatin1String("w4_brownfield_dwg_to_twin_and_ifc_mep")) {
            continue;
        }
        const QString fxDir = tmp.filePath(QStringLiteral("neg_") + cid);
        QStringList prompts, exts;
        QJsonObject meta;
        QString err;
        QVERIFY2(AiEvalEngine::prepareFixturesForCase(cid, fxDir, prompts, exts, meta, &err),
                 qPrintable(QStringLiteral("prepareFixturesForCase failed for %1: %2").arg(cid, err)));
        QVERIFY(!prompts.isEmpty());
        const QString joined = prompts.join(QLatin1Char('\n'));
        for (const QString &hint : forbiddenToolHints) {
            QVERIFY2(!joined.contains(hint),
                     qPrintable(QStringLiteral("Prompt for %1 leaks tool name %2").arg(cid, hint)));
        }

        AiEvalCaseReport emptyRep;
        emptyRep.caseId = cid;
        emptyRep.finalAnswer = QStringLiteral("Готово, задача выполнена.");
        AiEvalEngine::evaluateCaseOutcome(cid, meta, emptyRep);
        QVERIFY2(!emptyRep.passed,
                 qPrintable(QStringLiteral("Negative grader must FAIL on empty outputs for %1").arg(cid)));
        QVERIFY(emptyRep.checksTotal >= 4);
    }

    // 3. Full end-to-end scripted replay through AiEvalEngine::startSuite (AiAgentRunner unified path)
    class ScriptedWave4EvalTransport final : public IAiModelTransport
    {
    public:
        bool isOffline() const override { return true; }
        void cancel() override {}

        void sendRequest(const AiModelRequest &req,
                         StreamTextFn /*onStreamDelta*/,
                         FinishedFn onFinished) override
        {
            QString userPrompt;
            int assistantTurns = 0;
            for (const QJsonValue &mv : req.messages) {
                const QJsonObject mo = mv.toObject();
                const QString role = mo.value(QStringLiteral("role")).toString();
                if (role == QLatin1String("user") && userPrompt.isEmpty()) {
                    userPrompt = mo.value(QStringLiteral("content")).toString();
                } else if (role == QLatin1String("assistant")) {
                    ++assistantTurns;
                }
            }

            auto extractParenEnding = [&](const QString &ext) -> QStringList {
                QStringList out;
                const QRegularExpression re(QStringLiteral("\\(([^()]+\\.%1)(?:,[^()]*)?\\)").arg(ext),
                                            QRegularExpression::CaseInsensitiveOption);
                auto it = re.globalMatch(userPrompt);
                while (it.hasNext()) {
                    out.append(it.next().captured(1).trimmed());
                }
                return out;
            };

            AiLlmResponse resp;
            resp.ok = true;

            if (userPrompt.contains(QStringLiteral("УЗЕЛ_А_ДОРАБОТАН"))) {
                // Case 1: w4_pdf_drawing_to_cad_and_reconcile
                const QStringList pdfs = extractParenEnding(QStringLiteral("pdf"));
                const QString pdfPath = pdfs.isEmpty() ? QString() : pdfs.first();
                const QString workDir = QFileInfo(pdfPath).absolutePath();
                const QString dxfOut = QDir(workDir).filePath(QStringLiteral("extracted_plan.dxf"));
                const QString dxfEdited = QDir(workDir).filePath(QStringLiteral("updated_plan.dxf"));
                if (assistantTurns == 0) {
                    resp.toolCalls = {
                        AiToolCall{QStringLiteral("w4c1_1"), QStringLiteral("inspect_pdf_booklet"), QJsonObject{
                            {QStringLiteral("file_path"), pdfPath},
                            {QStringLiteral("export_dxf_path"), dxfOut},
                            {QStringLiteral("export_page"), 1},
                            {QStringLiteral("drawing_scale"), QStringLiteral("1:100")},
                            {QStringLiteral("dxf_layer_mode"), QStringLiteral("color")}
                        }},
                        AiToolCall{QStringLiteral("w4c1_2"), QStringLiteral("read_document_content"), QJsonObject{
                            {QStringLiteral("file_path"), pdfPath},
                            {QStringLiteral("extract_tables"), true}
                        }}
                    };
                } else if (assistantTurns == 1) {
                    const QStringList xlsxs = extractParenEnding(QStringLiteral("xlsx"));
                    const QString vorPath = xlsxs.isEmpty() ? QString() : xlsxs.first();
                    resp.toolCalls = {
                        AiToolCall{QStringLiteral("w4c1_3"), QStringLiteral("modify_dwg_geometry"), QJsonObject{
                            {QStringLiteral("file_path"), dxfOut},
                            {QStringLiteral("output_path"), dxfEdited},
                            {QStringLiteral("also_render_preview"), false},
                            {QStringLiteral("cad_script"), QStringLiteral(
                                "cad.layer('NOTES', 7, 0.25); cad.setLayer('NOTES'); cad.text(8000, 8000, 'УЗЕЛ_А_ДОРАБОТАН', 250);")}
                        }},
                        AiToolCall{QStringLiteral("w4c1_4"), QStringLiteral("audit_project_consistency"), QJsonObject{
                            {QStringLiteral("files"), QJsonArray{pdfPath, vorPath}}
                        }}
                    };
                } else {
                    resp.content = QStringLiteral(
                        "Векторная геометрия PDF извлечена в реальном масштабе 1:100 и сохранена в CAD-чертеже с пометкой «УЗЕЛ_А_ДОРАБОТАН». "
                        "Сверка спецификации PDF с ВОР выявила расхождение по позиции «Клапан обратный КО-50»: в PDF указано 6 шт, а в ВОР Excel — 9 шт (разница 3 шт).");
                }
            } else if (userPrompt.contains(QStringLiteral("Redline-PDF"))) {
                // Case 2: w4_pdf_revision_redline_audit
                const QStringList pdfs = extractParenEnding(QStringLiteral("pdf"));
                const QString rev1 = pdfs.size() > 0 ? pdfs.at(0) : QString();
                const QString rev2 = pdfs.size() > 1 ? pdfs.at(1) : QString();
                const QString diffOut = pdfs.size() > 2 ? pdfs.at(2) : QString();
                if (assistantTurns == 0) {
                    resp.toolCalls = {
                        AiToolCall{QStringLiteral("w4c2_1"), QStringLiteral("inspect_pdf_booklet"), QJsonObject{
                            {QStringLiteral("file_path"), rev2},
                            {QStringLiteral("compare_with_path"), rev1},
                            {QStringLiteral("output_diff_pdf"), diffOut},
                            {QStringLiteral("include_diff_images"), false}
                        }}
                    };
                } else {
                    resp.content = QStringLiteral(
                        "Построен Redline-PDF сравнения ревизий. В Rev2 вставлен новый титульный лист на стр. 1, из-за чего листы 1–3 сместились на стр. 2–4. "
                        "Изменения: на Листе 1 пролёт увеличен 6000 → 6400 мм, Узел А: пластина t=12 → t=16, таблица Болт М20: 16 → 24 шт; на Листе 3 Узел Б: ребро жесткости b=100 → b=140.");
                }
            } else if (userPrompt.contains(QStringLiteral("STEP AP214"))) {
                // Case 3: w4_mech_3d_step_mates_and_eskd_section
                const QRegularExpression reDir(QStringLiteral("в каталоге\\s+([^\\n]+?)\\.\\s*$"));
                const QString outDir = reDir.match(userPrompt).captured(1).trimmed();
                if (assistantTurns == 0) {
                    resp.toolCalls = {
                        AiToolCall{QStringLiteral("w4c3_1"), QStringLiteral("build_cad_3d"), QJsonObject{
                            {QStringLiteral("mode"), QStringLiteral("build_parametric")},
                            {QStringLiteral("name"), QStringLiteral("flange_assy")},
                            {QStringLiteral("output_dir"), outDir},
                            {QStringLiteral("material"), QStringLiteral("Steel_45")},
                            {QStringLiteral("parts"), QJsonArray{
                                QJsonObject{
                                    {QStringLiteral("name"), QStringLiteral("flange_base")},
                                    {QStringLiteral("type"), QStringLiteral("cylinder")},
                                    {QStringLiteral("radius"), 80},
                                    {QStringLiteral("height"), 20},
                                    {QStringLiteral("holes"), QJsonArray{
                                        QJsonObject{{QStringLiteral("diameter"), 56}, {QStringLiteral("axis"), QStringLiteral("Z")}}
                                    }}
                                },
                                QJsonObject{
                                    {QStringLiteral("name"), QStringLiteral("flange_hub")},
                                    {QStringLiteral("type"), QStringLiteral("cylinder")},
                                    {QStringLiteral("radius"), 45},
                                    {QStringLiteral("height"), 35},
                                    {QStringLiteral("holes"), QJsonArray{
                                        QJsonObject{{QStringLiteral("diameter"), 56}, {QStringLiteral("axis"), QStringLiteral("Z")}}
                                    }}
                                }
                            }},
                            {QStringLiteral("mates"), QJsonArray{
                                QJsonObject{
                                    {QStringLiteral("type"), QStringLiteral("coaxial")},
                                    {QStringLiteral("target"), QStringLiteral("flange_base")},
                                    {QStringLiteral("part"), QStringLiteral("flange_hub")},
                                    {QStringLiteral("axis"), QStringLiteral("axis_z")}
                                },
                                QJsonObject{
                                    {QStringLiteral("type"), QStringLiteral("coincident")},
                                    {QStringLiteral("target"), QStringLiteral("flange_base")},
                                    {QStringLiteral("target_face"), QStringLiteral("top")},
                                    {QStringLiteral("part"), QStringLiteral("flange_hub")},
                                    {QStringLiteral("part_face"), QStringLiteral("bottom")}
                                }
                            }},
                            {QStringLiteral("export_step"), true},
                            {QStringLiteral("export_dwg"), true},
                            {QStringLiteral("dwg_views"), QJsonArray{
                                QStringLiteral("front"), QStringLiteral("top"),
                                QStringLiteral("right"), QStringLiteral("section")
                            }},
                            {QStringLiteral("section_axis"), QStringLiteral("y")},
                            {QStringLiteral("section_cut_m"), 0.0},
                            {QStringLiteral("title_block_form"), 1},
                            {QStringLiteral("render_views"), QJsonArray{}}
                        }}
                    };
                } else {
                    resp.content = QStringLiteral(
                        "Сборка из 2 деталей (Сталь 45) с сопряжениями coaxial и coincident построена: выпущен валидный STEP AP214 и синхронный 2D-чертёж ЕСКД с разрезом ANSI31, осевыми линиями и расчётной массой ~3.8 кг в штампе.");
                }
            } else {
                // Case 4: w4_brownfield_dwg_to_twin_and_ifc_mep
                const QStringList dwgs = extractParenEnding(QStringLiteral("dwg"));
                const QStringList jsons = extractParenEnding(QStringLiteral("json"));
                const QStringList ifcs = extractParenEnding(QStringLiteral("ifc"));
                const QString dwgPath = dwgs.isEmpty() ? QString() : dwgs.first();
                const QString twinPath = jsons.isEmpty() ? QString() : jsons.first();
                const QString ifcPath = ifcs.isEmpty() ? QString() : ifcs.first();
                if (assistantTurns == 0) {
                    resp.toolCalls = {
                        AiToolCall{QStringLiteral("w4c4_1"), QStringLiteral("extract_twin_from_dwg"), QJsonObject{
                            {QStringLiteral("file_path"), dwgPath},
                            {QStringLiteral("output_path"), twinPath},
                            {QStringLiteral("domain"), QStringLiteral("aec_building_v1")}
                        }}
                    };
                } else if (assistantTurns == 1) {
                    QJsonObject twinObj;
                    QFile tf(twinPath);
                    if (tf.open(QIODevice::ReadOnly)) {
                        twinObj = QJsonDocument::fromJson(tf.readAll()).object();
                    }
                    const QJsonObject mepObj{
                        {QStringLiteral("systems"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("V1")},
                                {QStringLiteral("name"), QStringLiteral("П1")},
                                {QStringLiteral("kind"), QStringLiteral("ventilation")}
                            }
                        }},
                        {QStringLiteral("segments"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("D1")},
                                {QStringLiteral("system"), QStringLiteral("V1")},
                                {QStringLiteral("level"), QStringLiteral("L1")},
                                {QStringLiteral("kind"), QStringLiteral("duct")},
                                {QStringLiteral("start_mm"), QJsonArray{800, 2000, 2400}},
                                {QStringLiteral("end_mm"), QJsonArray{5200, 2000, 2400}},
                                {QStringLiteral("width_mm"), 300},
                                {QStringLiteral("height_mm"), 200},
                                {QStringLiteral("material"), QStringLiteral("Оцинкованная сталь")}
                            }
                        }}
                    };
                    QJsonObject dd = twinObj.value(QStringLiteral("domain_data")).toObject();
                    dd.insert(QStringLiteral("mep"), mepObj);
                    twinObj.insert(QStringLiteral("domain_data"), dd);
                    twinObj.insert(QStringLiteral("mep"), mepObj);

                    resp.toolCalls = {
                        AiToolCall{QStringLiteral("w4c4_2"), QStringLiteral("save_project_twin"), QJsonObject{
                            {QStringLiteral("output_path"), twinPath},
                            {QStringLiteral("twin_json"), twinObj}
                        }}
                    };
                } else if (assistantTurns == 2) {
                    resp.toolCalls = {
                        AiToolCall{QStringLiteral("w4c4_3"), QStringLiteral("build_ifc_from_twin"), QJsonObject{
                            {QStringLiteral("file_path"), twinPath},
                            {QStringLiteral("output_path"), ifcPath}
                        }}
                    };
                } else if (assistantTurns == 3) {
                    resp.toolCalls = {
                        AiToolCall{QStringLiteral("w4c4_4"), QStringLiteral("detect_ifc_clashes"), QJsonObject{
                            {QStringLiteral("file_path"), ifcPath}
                        }}
                    };
                } else {
                    resp.content = QStringLiteral(
                        "Двухлинейный чертёж переведён в project_twin.json с системой вентиляции П1, сгенерирована модель IFC4 с IfcWall и IfcFlowSegment. "
                        "Проверка 3D-коллизий подтвердила 0 пересечений между инженерной трассой и конструкциями.");
                }
            }

            const QString respId = QStringLiteral("w4_turn_%1").arg(assistantTurns);
            if (onFinished) onFinished(respId, resp);
        }
    };

    AiAgentService svc;
    AiEvalEngine eval(&svc);
    eval.setUseCoreAgentRunner(true);
    eval.setCustomModelTransport(std::make_shared<ScriptedWave4EvalTransport>());

    AiEvalRunConfig cfg;
    cfg.profile.provider = AiProviderType::Ollama;
    cfg.profile.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
    cfg.profile.model = QStringLiteral("mock-w5-wave4-industrial");
    cfg.selectedCaseIds = hasDwgCore
        ? expectedCases
        : QStringList{QStringLiteral("w4_pdf_revision_redline_audit")};
    cfg.outputDir = tmp.filePath(QStringLiteral("eval_wave4_out"));
    cfg.enableStreaming = false;
    cfg.toolScope = AiToolScope::All;

    bool done = false;
    AiEvalSuiteReport got;
    auto conn = QObject::connect(&eval, &AiEvalEngine::suiteFinished, &eval, [&](const AiEvalSuiteReport &s) {
        got = s;
        done = true;
    });
    eval.startSuite(cfg);
    QTRY_VERIFY_WITH_TIMEOUT(done, 60000);
    QObject::disconnect(conn);

    QCOMPARE(got.cases.size(), cfg.selectedCaseIds.size());
    for (const AiEvalCaseReport &rep : got.cases) {
        QStringList failedChecks;
        for (const auto &chk : rep.checks) {
            if (!chk.passed) {
                failedChecks.append(QStringLiteral("%1 (%2)").arg(chk.name, chk.detail));
            }
        }
        if (!rep.passed) {
            for (const auto &tr : rep.trace) {
                if (!tr.ok) {
                    qInfo().noquote() << QStringLiteral("W5-05 FAILED TOOL [%1] %2: %3")
                                             .arg(rep.caseId, tr.toolName, tr.resultSummary);
                }
            }
        }
        QVERIFY2(rep.passed,
                 qPrintable(QStringLiteral("wave4_industrial case %1 FAILED: err='%2', failed=[%3]")
                                .arg(rep.caseId, rep.skipOrFatalError,
                                     failedChecks.join(QStringLiteral("; ")))));
        QVERIFY2(rep.checksTotal >= 4 && rep.checksPassed == rep.checksTotal,
                 qPrintable(QStringLiteral("Expected >=4 checks all passing for %1, got %2/%3")
                                .arg(rep.caseId).arg(rep.checksPassed).arg(rep.checksTotal)));
    }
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

void tst_AiWave4Product::testS206PlanReviewVisualBeforeAfterTwinEdmsAndSchemaLint()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    AiAgentService svc;
    const AiToolExecutionContext trusted = AiToolExecutionContext::makeTrustedProgrammatic();

    // 1. Verify AiToolCatalog::lintProviderSchemas reports 0 issues across OpenAI / Anthropic / Gemini
    const QList<AiProviderSchemaIssue> openAiIssues =
        AiToolCatalog::lintProviderSchemas(svc.openAiToolDefinitions(false, AiToolScope::All));
    const QList<AiProviderSchemaIssue> rawIssues =
        AiToolCatalog::lintProviderSchemas(svc.toolDefinitions());
    QVERIFY2(openAiIssues.isEmpty(), "openAiToolDefinitions must have 0 lint issues");
    QVERIFY2(rawIssues.isEmpty(), "toolDefinitions must have 0 lint issues");

    // 2. Prepare Before/After DOCX, XLSX, and project_twin.json
    const QString docxBefore = tmp.filePath(QStringLiteral("doc_before.docx"));
    const QString docxAfter = tmp.filePath(QStringLiteral("doc_after.docx"));
    QVERIFY(svc.executeTool(QStringLiteral("build_gost_docx"), QJsonObject{
        {QStringLiteral("output_path"), docxBefore},
        {QStringLiteral("title"), QStringLiteral("Пояснительная записка")},
        {QStringLiteral("blocks"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Исходный текст раздела АР: 100 м2.")}}
        }}
    }, trusted).value(QStringLiteral("ok")).toBool());
    QVERIFY(svc.executeTool(QStringLiteral("edit_word_document"), QJsonObject{
        {QStringLiteral("file_path"), docxBefore},
        {QStringLiteral("output_path"), docxAfter},
        {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("100 м2"), QStringLiteral("145 м2")}}}
    }, trusted).value(QStringLiteral("ok")).toBool());

    const QString xlsxBefore = tmp.filePath(QStringLiteral("spec_before.xlsx"));
    const QString xlsxAfter = tmp.filePath(QStringLiteral("spec_after.xlsx"));
    QVERIFY(svc.executeTool(QStringLiteral("build_excel_pro"), QJsonObject{
        {QStringLiteral("output_path"), xlsxBefore},
        {QStringLiteral("sheets"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("ВОР")},
                        {QStringLiteral("headers"), QJsonArray{QStringLiteral("Поз."), QStringLiteral("Кол-во")}},
                        {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{QStringLiteral("1"), 10})}}}
        }}
    }, trusted).value(QStringLiteral("ok")).toBool());
    QVERIFY(svc.executeTool(QStringLiteral("edit_excel_document"), QJsonObject{
        {QStringLiteral("file_path"), xlsxBefore},
        {QStringLiteral("output_path"), xlsxAfter},
        {QStringLiteral("edit_cells"), QJsonArray{
            QJsonObject{{QStringLiteral("sheet"), QStringLiteral("ВОР")}, {QStringLiteral("cell"), QStringLiteral("B2")}, {QStringLiteral("value"), 25}}
        }}
    }, trusted).value(QStringLiteral("ok")).toBool());

    const QString twinBeforePath = tmp.filePath(QStringLiteral("project_twin.json"));
    const QJsonObject twinBefore{
        {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
        {QStringLiteral("project"), QJsonObject{{QStringLiteral("name"), QStringLiteral("Корпус А")}, {QStringLiteral("code"), QStringLiteral("2026-01")}}},
        {QStringLiteral("levels"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("Этаж 1")},
                        {QStringLiteral("rooms"), QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("Офис")}, {QStringLiteral("area_m2"), 42.0}}}}}
        }}
    };
    const QJsonObject twinAfter{
        {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
        {QStringLiteral("project"), QJsonObject{{QStringLiteral("name"), QStringLiteral("Корпус А (Изм.1)")}, {QStringLiteral("code"), QStringLiteral("2026-01")}}},
        {QStringLiteral("levels"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("Этаж 1")},
                        {QStringLiteral("rooms"), QJsonArray{
                            QJsonObject{{QStringLiteral("name"), QStringLiteral("Офис")}, {QStringLiteral("area_m2"), 42.0}},
                            QJsonObject{{QStringLiteral("name"), QStringLiteral("Серверная")}, {QStringLiteral("area_m2"), 18.5}}
                        }}}
        }}
    };
    {
        QFile f(twinBeforePath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(twinBefore).toJson(QJsonDocument::Indented));
    }

    // Mock EDMS Host Bridge returning custom Before -> After metadata diff rows
    class S206EdmsHostBridge final : public IAiHostBridge
    {
    public:
        bool buildHostPlanDiffRows(const QString &toolName,
                                   const QJsonObject &arguments,
                                   QList<AiHostDiffRow> &rowsOut) const override
        {
            if (toolName == QLatin1String("update_plot_metadata") && arguments.value(QStringLiteral("plot_id")).toInt() == 88) {
                rowsOut.append(AiHostDiffRow{QStringLiteral("Шифр СЭД"), QStringLiteral("2026-АР-01"),
                                             arguments.value(QStringLiteral("code")).toString(), AiHostDiffRow::Kind::Changed});
                return true;
            }
            return false;
        }
    };
    S206EdmsHostBridge edmsHost;
    AiHostRegistry::setHost(&edmsHost);
    auto restoreHost = qScopeGuard([]() { AiHostRegistry::setHost(nullptr); });

    // 3. Build 4 staged cards (DOCX, XLSX, project_twin.json, EDMS metadata)
    QList<AiStagedAction> actions;
    {
        AiStagedAction aDoc;
        aDoc.id = QStringLiteral("s206_docx");
        aDoc.toolName = QStringLiteral("edit_word_document");
        aDoc.summary = QStringLiteral("Правка ПЗ (DOCX)");
        aDoc.previewFilePath = docxAfter;
        aDoc.arguments = QJsonObject{{QStringLiteral("_overlay_target_path"), docxBefore}};
        actions.append(aDoc);

        AiStagedAction aXls;
        aXls.id = QStringLiteral("s206_xlsx");
        aXls.toolName = QStringLiteral("edit_excel_document");
        aXls.summary = QStringLiteral("Правка ВОР (XLSX)");
        aXls.previewFilePath = xlsxAfter;
        aXls.arguments = QJsonObject{{QStringLiteral("_overlay_target_path"), xlsxBefore}};
        actions.append(aXls);

        AiStagedAction aTwin;
        aTwin.id = QStringLiteral("s206_twin");
        aTwin.toolName = QStringLiteral("save_project_twin");
        aTwin.summary = QStringLiteral("Обновление project_twin.json");
        aTwin.arguments = QJsonObject{
            {QStringLiteral("_overlay_target_path"), twinBeforePath},
            {QStringLiteral("twin_json"), twinAfter}
        };
        actions.append(aTwin);

        AiStagedAction aEdms;
        aEdms.id = QStringLiteral("s206_edms");
        aEdms.toolName = QStringLiteral("update_plot_metadata");
        aEdms.summary = QStringLiteral("Карточка СЭД #88");
        aEdms.arguments = QJsonObject{{QStringLiteral("plot_id"), 88}, {QStringLiteral("code"), QStringLiteral("2026-АР-02")}};
        actions.append(aEdms);
    }

    // Semantic project_twin.json diff rows
    const QList<AiDiffRow> twinRows = AiPlanReviewDialog::buildDiffRows(actions.at(2));
    bool sawRoomsDiff = false;
    bool sawAreaDiff = false;
    for (const AiDiffRow &r : twinRows) {
        if (r.field.contains(QStringLiteral("Помещения")) && r.oldValue == QStringLiteral("1") && r.newValue == QStringLiteral("2")) {
            sawRoomsDiff = true;
        }
        if (r.field.contains(QStringLiteral("площадь")) && r.oldValue == QStringLiteral("42.0") && r.newValue == QStringLiteral("60.5")) {
            sawAreaDiff = true;
        }
    }
    QVERIFY2(sawRoomsDiff, "project_twin.json diff must show room count 1 -> 2");
    QVERIFY2(sawAreaDiff, "project_twin.json diff must show total area 42.0 -> 60.5");

    // EDMS card diff rows via buildHostPlanDiffRows
    const QList<AiDiffRow> edmsRows = AiPlanReviewDialog::buildDiffRows(actions.at(3));
    QCOMPARE(edmsRows.size(), 1);
    QCOMPARE(edmsRows.first().field, QStringLiteral("Шифр СЭД"));
    QCOMPARE(edmsRows.first().oldValue, QStringLiteral("2026-АР-01"));
    QCOMPARE(edmsRows.first().newValue, QStringLiteral("2026-АР-02"));

    // Open AiPlanReviewDialog and verify visual Before -> After pages render for BOTH DOCX and XLSX without MS Office!
    AiPlanReviewDialog dlg(&actions, false, nullptr, &svc);
    QVERIFY2(dlg.displayedVisualPageCount() >= 1, "DOCX card must render visual After pages without MS Office");
    QVERIFY2(dlg.displayedBeforeVisualPageCount() >= 1, "DOCX card must render visual Before pages without MS Office");

    auto *listWidget = dlg.findChild<QListWidget *>();
    QVERIFY(listWidget != nullptr);
    listWidget->setCurrentRow(1);
    QCoreApplication::processEvents();
    QVERIFY2(dlg.displayedVisualPageCount() >= 1, "XLSX card must render visual After pages without MS Office");
    QVERIFY2(dlg.displayedBeforeVisualPageCount() >= 1, "XLSX card must render visual Before pages without MS Office");
}

void tst_AiWave4Product::testS206AutonomousTurnFileRollbackByteForByteAndModelContext()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString wsDir = tmp.filePath(QStringLiteral("ws_s206"));
    QVERIFY(QDir().mkpath(wsDir));

    const QString existingFile = QDir(wsDir).filePath(QStringLiteral("spec_note.txt"));
    const QString createdFile = QDir(wsDir).filePath(QStringLiteral("new_report.md"));
    const QByteArray originalBytes = QByteArray("Исходный расчёт v1\r\nНагрузка = 42.5 кВт\r\n");
    {
        QFile f(existingFile);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(originalBytes);
    }

    AiHostRegistry::setHost(nullptr);
    AiAgentService svc;
    AiProviderProfile prof;
    prof.id = QStringLiteral("s206_auto_mock");
    prof.provider = AiProviderType::Ollama;
    prof.baseUrl = QStringLiteral("http://localhost:11434/v1");
    prof.model = QStringLiteral("mock");
    AiSettingsData settings;
    settings.profiles = {prof};
    settings.activeProfileIndex = 0;

    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::Autonomous);
    pane.attachLocalFolders({wsDir});

    // Recorded Autonomous turn: modifies existingFile AND creates createdFile
    AiRecordedTurn t1;
    t1.responseId = QStringLiteral("s206_auto_1");
    t1.response = makeToolResponse(QStringLiteral("call_mod"), QStringLiteral("write_workspace_file"), QJsonObject{
        {QStringLiteral("file_path"), existingFile},
        {QStringLiteral("content"), QStringLiteral("Изменённый расчёт v2\nНагрузка = 99.0 кВт\n")}
    });
    AiRecordedTurn t2;
    t2.responseId = QStringLiteral("s206_auto_2");
    t2.response = makeToolResponse(QStringLiteral("call_new"), QStringLiteral("write_workspace_file"), QJsonObject{
        {QStringLiteral("file_path"), createdFile},
        {QStringLiteral("content"), QStringLiteral("# Новый отчёт\nСоздан автономно.\n")}
    });
    AiRecordedTurn t3;
    t3.responseId = QStringLiteral("s206_auto_3");
    t3.response = makeTextResponse(QStringLiteral("Файлы обновлены в автономном режиме."));

    auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2, t3});
    pane.setCoreRunnerTransport(tr);
    pane.submitPromptText(QStringLiteral("Обнови spec_note.txt и создай new_report.md"), true);

    QTRY_VERIFY_WITH_TIMEOUT(!pane.isBusy(), 15000);

    // Confirm files were actually mutated on disk during Autonomous turn
    {
        QFile f(existingFile);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll() != originalBytes);
    }
    QVERIFY(QFileInfo::exists(createdFile));
    QVERIFY2(pane.hasUndoableTurnFileChanges(), "Autonomous turn must populate rollback journal");
    QVERIFY(pane.undoLastTurnFilesButton() != nullptr);
    QVERIFY(!pane.undoLastTurnFilesButton()->isHidden());

    // 1-click rollback via the chat button!
    pane.undoLastTurnFilesButton()->click();
    QCoreApplication::processEvents();

    // 1. Existing file restored BYTE-FOR-BYTE!
    {
        QFile f(existingFile);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray restoredBytes = f.readAll();
        QCOMPARE(restoredBytes, originalBytes);
    }
    // 2. Newly created file deleted!
    QVERIFY2(!QFileInfo::exists(createdFile), "Newly created file must be deleted on turn rollback");
    // 3. Rollback button cleared/hidden!
    QVERIFY(!pane.hasUndoableTurnFileChanges());
    QVERIFY(pane.undoLastTurnFilesButton()->isHidden());
}
#endif

QTEST_MAIN(tst_AiWave4Product)
#include "tst_AiWave4Product.moc"
