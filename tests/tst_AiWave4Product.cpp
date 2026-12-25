#include "AiAgentService.h"
#include "AiCliSubscriptionBackend.h"
#include "AiDomainGuide.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiWordProEngine.h"
#include "documents/AiNativeOfficeRenderer.h"
#include "documents/AiOfficeConversionAdapter.h"
#include "documents/AiWordReviewEngine.h"
#include "documents/AiWordVisualPreviewEngine.h"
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
    void testS203OrthogonalShowcaseSavingsAliasesAndLint();
    void testS203ExternalEdmsToolProviderAutoGroupNormalizationTypoAndGuide();
    void testS204NativeOfficeRendererDocxAndXlsxWithoutExternalEditors();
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
