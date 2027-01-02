#include "AiAgentService.h"
#include "AiContextCompactor.h"
#include "AiDwgEngine.h"
#include "AiEvalEngine.h"
#include "AiHostBridge.h"
#include "AiHostRevisionCoordinator.h"
#include "AiLlmClient.h"
#include "AiOoxmlArchive.h"
#include "AiSchedulerManager.h"
#include "AiSessionStore.h"
#include "AiTestFixtures.h"
#include "artifacts/AiDraftTransaction.h"
#include "contracts/AiCoreContracts.h"
#include "documents/AiOoxmlPackage.h"
#include "documents/AiWordDocumentModel.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiDependencyPlan.h"
#include "runtime/AiEditSelfVerificationGate.h"
#include "runtime/AiModelTransport.h"
#include "runtime/AiMultiTurnEvalBank.h"
#include "runtime/AiParallelReadScheduler.h"
#include "runtime/AiPlanStagingService.h"
#include "runtime/AiProjectKnowledgeIndex.h"
#include "runtime/AiRunCheckpointStore.h"
#include "runtime/AiRunContext.h"
#include "runtime/AiSpecialistDelegator.h"
#include "runtime/AiToolCatalog.h"
#include "twin/AiBuildingIr.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>
#include <atomic>

class tst_AiAgentRuntime : public QObject
{
    Q_OBJECT
private slots:
    void testAg04MeasuredSchemaBudgetAndLosslessCompaction();
    void testAg05CorePlanModePartialApproveR18AndQuickEditReapproval();
    void testAg06UnifiedRunnerSchedulerCheckpointsAndSessionMigration();
    void testAg07DependencyPlanSelectiveReplanAndAbabLoopBreaker();
    void testAg08BoundedParallelReadsWriterSerializationAndDeterministicOrder();
    void testAg09VersionedProjectKnowledgeIsolationRollbackAndFts5Metrics();
    void testAg10EditSelfVerificationGateDocxAndDwg();
    void testAg11SpecialistDelegationIsolationDepthLimitAndComparison();
    void testAg12MultiTurnEvalBankScoringAndModelComparison();
    void testApp02CoreRunnerTelemetryParallelReadsPlanReplanAndSpecialists();
    void testApp03SchedulerCheckpointRecoveryAndPlanStagingVerification();
    void testOrch02ProjectTeamGipOrchestratorIsolationAndAssembly();
    void testP02DeliveryStatusesPerTargetLedgerStalePdfAndZeroLimit();
    void testDegenerateResponseCleanAutoRetry();
    void testLongDialogueCompactionPreservesBriefAmendmentsAndRoles();
    void testLongDialogueCompactionRetentionEvalEndToEnd();
};

void tst_AiAgentRuntime::testAg04MeasuredSchemaBudgetAndLosslessCompaction()
{
    AiAgentService svc;
    const QJsonArray compactAutoTools = svc.openAiToolDefinitions(true, AiToolScope::Auto);
    const QJsonArray fullAllTools = svc.openAiToolDefinitions(false, AiToolScope::All);
    QJsonArray sampleMsgs{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("Ты инженер.")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Проверь чертёж")}}
    };

    // 1. Measured tool schema tokens reflect actual serialized schemas (no fixed constant).
    const AiMeasuredContextBudget autoBudget = AiContextBudgetManager::measureBudget(
        QStringLiteral("Sys"), compactAutoTools, sampleMsgs, 32768);
    const AiMeasuredContextBudget allBudget = AiContextBudgetManager::measureBudget(
        QStringLiteral("Sys"), fullAllTools, sampleMsgs, 32768);
    QVERIFY(allBudget.toolSchemasBytes > autoBudget.toolSchemasBytes);
    QVERIFY(allBudget.toolSchemasTokens > autoBudget.toolSchemasTokens);
    QCOMPARE(allBudget.totalTokens, allBudget.systemPromptTokens + allBudget.toolSchemasTokens + allBudget.messagesTokens);

    // 1b. Base64 Vision images must NOT inflate measured message tokens or bytes by raw base64 size.
    const QString bigB64(300 * 1024, QLatin1Char('A'));
    QJsonArray visionMsgs = sampleMsgs;
    visionMsgs.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), QStringLiteral("Проверь лист.")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("image_url")},
                        {QStringLiteral("image_url"), QJsonObject{{QStringLiteral("url"), QStringLiteral("data:image/jpeg;base64,") + bigB64}}}}
        }}
    });
    const AiMeasuredContextBudget visionBudget = AiContextBudgetManager::measureBudget(
        QStringLiteral("Sys"), compactAutoTools, visionMsgs, 128000);
    QVERIFY2(visionBudget.messagesTokens >= 1000 && visionBudget.messagesTokens <= 2500,
             qPrintable(QStringLiteral("Unexpected base64-inflated vision tokens: %1").arg(visionBudget.messagesTokens)));

    // 2. Working context digest tracks active revisions, draft IDs, handles, GlobalIds, open questions & corrections.
    AiDocumentRef dwgRev1;
    dwgRev1.logicalId = QStringLiteral("plan_kzh_1");
    dwgRev1.sourceKind = QStringLiteral("host_document");
    dwgRev1.revision = QStringLiteral("rev1");
    dwgRev1.sha256 = QStringLiteral("1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa");
    dwgRev1.format = QStringLiteral("dwg");
    dwgRev1.displayPath = QStringLiteral("C:/projects/plan_kzh.dwg");
    dwgRev1.hostDocId = 101;

    AiDocumentLocator dwgLoc;
    dwgLoc.kind = AiDocumentLocator::Kind::DwgEntity;
    dwgLoc.documentRef = dwgRev1;
    dwgLoc.handle = QStringLiteral("7A3F");
    dwgLoc.space = QStringLiteral("Model");

    AiDocumentLocator ifcLoc;
    ifcLoc.kind = AiDocumentLocator::Kind::IfcEntity;
    ifcLoc.documentRef = dwgRev1;
    ifcLoc.ifcGlobalId = QStringLiteral("2O2Fr$t4X7Zf8NOew3FLOH");

    AiWorkingContextDigest digest;
    digest.activeDocuments = {dwgRev1};
    digest.activeDraftIds = {QStringLiteral("draft_rev3_9")};
    digest.locators = {dwgLoc, ifcLoc};

    // Local ref resolution works offline without model calls.
    QCOMPARE(AiContextBudgetManager::resolveLocalRef(QStringLiteral("#doc101"), digest).documentRef.revision, QStringLiteral("rev1"));
    QCOMPARE(AiContextBudgetManager::resolveLocalRef(QStringLiteral("7A3F"), digest).locator.handle, QStringLiteral("7A3F"));
    QCOMPARE(AiContextBudgetManager::resolveLocalRef(QStringLiteral("2O2Fr$t4X7Zf8NOew3FLOH"), digest).locator.ifcGlobalId,
             QStringLiteral("2O2Fr$t4X7Zf8NOew3FLOH"));
    QCOMPARE(AiContextBudgetManager::resolveLocalRef(QStringLiteral("draft_rev3_9"), digest).kind, QStringLiteral("draft"));

    // 3. Forced compaction of a 30+ message conversation with tool_calls/tool pairs.
    QJsonArray longHistory;
    longHistory.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("Base system prompt")}});
    longHistory.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Начальный запрос: проверь перекрытие handle=7A3F и GlobalId=2O2Fr$t4X7Zf8NOew3FLOH. Подтвердить нагрузку?")}});
    longHistory.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Исправление: толщину стены принять 250 мм, не 200 мм!")}});
    for (int i = 0; i < 10; ++i) {
        const QString cid = QStringLiteral("call_hist_%1").arg(i);
        longHistory.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()},
            {QStringLiteral("tool_calls"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), cid},
                    {QStringLiteral("type"), QStringLiteral("function")},
                    {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), QStringLiteral("inspect_dwg")}, {QStringLiteral("arguments"), QStringLiteral("{}")}}}
                }
            }}
        });
        longHistory.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("tool")},
            {QStringLiteral("tool_call_id"), cid},
            {QStringLiteral("content"), QStringLiteral("{\"ok\":true,\"note\":\"%1\"}").arg(QString(250, QLatin1Char('X')))}
        });
        longHistory.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QStringLiteral("Промежуточный шаг %1 завершён.").arg(i)}
        });
    }
    longHistory.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Продолжай расчёт")}});
    longHistory.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("Готовлю вывод.")}});

    QVERIFY(longHistory.size() > 30);
    // Keep odd tail (5) so naive slice would land on a `tool` message; compactor must keep pairs balanced.
    const AiContextCompactionResult comp = AiContextBudgetManager::compactPreservingWorkingState(
        longHistory, digest, 8192, autoBudget.toolSchemasTokens, /*keepTailMessages=*/5, /*forceCompact=*/true);
    QCOMPARE(comp.compacted, true);
    QVERIFY(comp.messages.size() < longHistory.size());
    QCOMPARE(comp.balancedToolPairsVerified, true);
    QVERIFY(AiContextBudgetManager::areToolPairsBalanced(comp.messages));

    const QString joinedAfter = QString::fromUtf8(QJsonDocument(comp.messages).toJson(QJsonDocument::Compact));
    QVERIFY(joinedAfter.contains(QStringLiteral("250 мм")));
    QVERIFY(joinedAfter.contains(QStringLiteral("7A3F")));
    QVERIFY(joinedAfter.contains(QStringLiteral("2O2Fr$t4X7Zf8NOew3FLOH")));
    QVERIFY(joinedAfter.contains(QStringLiteral("draft_rev3_9")));

    // 4. Document revision change invalidates old-revision locators locally.
    AiWorkingContextDigest revDigest = comp.digest;
    AiDocumentRef dwgRev2 = dwgRev1;
    dwgRev2.revision = QStringLiteral("rev2");
    dwgRev2.sha256 = QStringLiteral("2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb");
    const int invalidatedCount = AiContextBudgetManager::updateActiveDocumentRevision(revDigest, dwgRev2);
    QCOMPARE(invalidatedCount, 2);
    QCOMPARE(AiContextBudgetManager::resolveLocalRef(QStringLiteral("7A3F"), revDigest).found, false);
    QCOMPARE(AiContextBudgetManager::resolveLocalRef(QStringLiteral("plan_kzh_1"), revDigest).documentRef.revision, QStringLiteral("rev2"));

    // 5. AiAgentRunner automatically triggers measured compaction when context budget exceeds threshold.
    AiReplayScenario s;
    s.scenarioId = QStringLiteral("ag04-auto-compact");
    QList<AiRecordedTurn> turns;
    const QString bigDocPath = [&]() {
        return QDir::tempPath(); // placeholder unused because tool will fail fast or succeed cleanly
    }();
    Q_UNUSED(bigDocPath);
    for (int k = 0; k < 6; ++k) {
        AiRecordedTurn tr;
        tr.responseId = QStringLiteral("ag04_t_%1").arg(k);
        tr.response.ok = true;
        AiToolCall call;
        call.id = QStringLiteral("c_ag04_%1").arg(k);
        call.name = QStringLiteral("engineering_calc");
        call.arguments = QJsonObject{
            {QStringLiteral("formula"), QStringLiteral("250 * 2")},
            {QStringLiteral("note"), QString(320, QLatin1Char('N'))}
        };
        tr.response.toolCalls = {call};
        tr.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString(220, QLatin1Char('A'))}
        };
        turns.append(tr);
    }
    AiRecordedTurn finalT;
    finalT.responseId = QStringLiteral("ag04_final");
    finalT.response.ok = true;
    finalT.response.content = QStringLiteral("Работаю по уточнению: 250 мм.");
    finalT.response.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), finalT.response.content}
    };
    turns.append(finalT);
    s.turns = turns;

    AiAgentRunnerConfig cfg;
    cfg.contextWindowTokens = 2048;
    cfg.systemPrompt = QString(900, QLatin1Char('S'));
    cfg.toolScope = AiToolScope::Auto;
    cfg.autoCompactContext = true;

    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("cli_headless"), AiToolExecutionContext::makeTrustedProgrammatic());
    AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(s), {}, {}, {}});
    runner.setWorkingDigest(digest);
    runner.start(0, QStringLiteral("Уточнение: 250 мм, handle=7A3F"));
    QCOMPARE(runner.state(), AiAgentRunState::Completed);
    QVERIFY(runner.lastMeasuredBudget().toolSchemasBytes > 0);
    bool sawCompactEvent = false;
    for (const AiAgentEvent &ev : runner.events()) {
        if (ev.kind == QLatin1String("context_compacted")) {
            sawCompactEvent = true;
            break;
        }
    }
    QCOMPARE(sawCompactEvent, true);
    QVERIFY(AiContextBudgetManager::areToolPairsBalanced(runner.messages()));
}

void tst_AiAgentRuntime::testAg05CorePlanModePartialApproveR18AndQuickEditReapproval()
{
    AiAgentService svc;
    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("interactive_chat"), AiToolExecutionContext::makeTrustedProgrammatic());

    AiDocumentRef baseDwg;
    baseDwg.logicalId = QStringLiteral("eom_sheet_1");
    baseDwg.sourceKind = QStringLiteral("host_document");
    baseDwg.revision = QStringLiteral("rev_10");
    baseDwg.sha256 = QStringLiteral("aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111");
    baseDwg.format = QStringLiteral("dwg");
    baseDwg.displayPath = QStringLiteral("C:/projects/eom_sheet.dwg");

    auto makeActions = [&](bool includeBlocked) {
        AiStagedPlanAction a1;
        a1.actionId = QStringLiteral("act_1");
        a1.toolName = QStringLiteral("modify_dwg_geometry");
        a1.arguments = QJsonObject{{QStringLiteral("layer"), QStringLiteral("EL_POWER")}};
        a1.baseRef = baseDwg;
        a1.draftTxId = QStringLiteral("draft_tx_1");
        a1.verifiedDraftSha256 = QStringLiteral("bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222");
        a1.effects = AiToolEffect::ManagedLocalCad | AiToolEffect::ExportFile;

        AiStagedPlanAction a2;
        a2.actionId = QStringLiteral("act_2");
        a2.toolName = QStringLiteral("build_excel_pro");
        a2.arguments = QJsonObject{{QStringLiteral("sheet"), QStringLiteral("Spec")}};
        a2.baseRef = baseDwg;
        a2.draftTxId = QStringLiteral("draft_tx_2");
        a2.verifiedDraftSha256 = QStringLiteral("cccc3333cccc3333cccc3333cccc3333cccc3333cccc3333cccc3333cccc3333");
        a2.effects = AiToolEffect::ExportFile | AiToolEffect::MutateProject;
        if (includeBlocked) {
            a2.blockReasons = {QStringLiteral("missing_spec_lock")};
        }
        return QList<AiStagedPlanAction>{a1, a2};
    };

    // 1. Snapshot exposes aggregate effects, base refs, verified drafts & block reasons; closing UI never publishes.
    int applyCalls = 0;
    AiAgentRunnerDeps depsRej;
    depsRej.toolService = &svc;
    depsRej.planApplyAction = [&](const AiStagedPlanAction &, QString *rcptOut, bool *, QString *) {
        ++applyCalls;
        if (rcptOut) *rcptOut = QStringLiteral("rcpt_%1").arg(applyCalls);
        return true;
    };
    {
        AiAgentRunner rejRunner(runCtx, AiAgentRunnerConfig{}, depsRej);
        auto uiGuard = std::make_shared<int>(1);
        rejRunner.addObserver(uiGuard, [](const AiAgentEvent &) {});
        const AiStagedPlanSnapshot snap = rejRunner.stagePlanForApproval(makeActions(true), QStringLiteral("Apply CAD + Excel?"));
        QCOMPARE(rejRunner.state(), AiAgentRunState::WaitingApproval);
        QVERIFY(snap.totalEffects.testFlag(AiToolEffect::ManagedLocalCad));
        QVERIFY(snap.totalEffects.testFlag(AiToolEffect::MutateProject));
        QCOMPARE(snap.baseRefs.size(), 1);
        QCOMPARE(snap.verifiedDraftSha256s.size(), 2);
        QCOMPARE(snap.blockReasons, QStringList{QStringLiteral("missing_spec_lock")});

        // Simulate UI tab closing -> observer detached, NO automatic publish!
        uiGuard.reset();
        QCOMPARE(rejRunner.state(), AiAgentRunState::WaitingApproval);
        QCOMPARE(applyCalls, 0);

        const AiAgentCommandResult rejRes = rejRunner.reject(rejRunner.stateVersion(), QStringLiteral("Не сейчас"));
        QCOMPARE(rejRes.accepted, true);
        QCOMPARE(rejRunner.state(), AiAgentRunState::Rejected);
        QCOMPARE(applyCalls, 0);
    }

    // 2. Quick edit invalidates old approval token and requires fresh approval; partial accept applies only act_1.
    applyCalls = 0;
    QStringList appliedIds;
    AiAgentRunnerDeps depsPart;
    depsPart.toolService = &svc;
    depsPart.planRevisionCheck = [&](const AiStagedPlanAction &, QString *) { return true; };
    depsPart.planApplyAction = [&](const AiStagedPlanAction &act, QString *rcptOut, bool *unknownOut, QString *) {
        ++applyCalls;
        appliedIds << act.actionId;
        if (rcptOut) *rcptOut = QStringLiteral("rcpt_%1").arg(act.actionId);
        if (unknownOut) *unknownOut = false;
        return true;
    };
    {
        AiAgentRunner partRunner(runCtx, AiAgentRunnerConfig{}, depsPart);
        partRunner.stagePlanForApproval(makeActions(false));
        const quint64 preEditVer = partRunner.stateVersion();

        QString editErr;
        QVERIFY2(partRunner.applyPlanQuickEdit(QStringLiteral("act_1"),
                                               QJsonObject{{QStringLiteral("layer"), QStringLiteral("EL_LIGHTING")}},
                                               QStringLiteral("dddd4444"),
                                               &editErr),
                 qPrintable(editErr));
        QVERIFY(partRunner.stateVersion() > preEditVer);
        QCOMPARE(partRunner.stagedPlan().requiresReapproval, true);

        // Old version token before quick edit MUST be rejected without applying anything
        const AiAgentCommandResult staleApprove = partRunner.approve(preEditVer);
        QCOMPARE(staleApprove.accepted, false);
        QCOMPARE(staleApprove.denialCode, QStringLiteral("state_version_conflict"));
        QCOMPARE(applyCalls, 0);

        // Fresh version + partial approval (`act_1` only) applies only `act_1`
        const AiAgentCommandResult partialOk = partRunner.approve(
            partRunner.stateVersion(),
            QJsonObject{{QStringLiteral("approved_action_ids"), QJsonArray{QStringLiteral("act_1")}},
                        {QStringLiteral("idempotency_key"), QStringLiteral("idem_partial_1")}});
        QCOMPARE(partialOk.accepted, true);
        QCOMPARE(partRunner.state(), AiAgentRunState::Completed);
        QCOMPARE(applyCalls, 1);
        QCOMPARE(appliedIds, QStringList{QStringLiteral("act_1")});

        // Repeat click using stale WaitingApproval stateVersion is cleanly rejected with 0 re-apply
        const AiAgentCommandResult repeatClick = partRunner.approve(preEditVer + 1);
        QCOMPARE(repeatClick.accepted, false);
        QCOMPARE(applyCalls, 1);
    }

    // 3. Direct AiPlanStagingService idempotent repeat-click with same idempotencyKey deduplicates replay.
    {
        AiPlanStagingService svcStaging;
        int directApplies = 0;
        const AiStagedPlanSnapshot st = svcStaging.stageActions(QStringLiteral("r_idem"), makeActions(false));
        QVERIFY(svcStaging.decideActions(st.planId, st.approvalVersion, QStringList{QStringLiteral("act_1")}, QStringList{QStringLiteral("act_2")}));
        const quint64 postVer = svcStaging.snapshot(st.planId).approvalVersion;
        const auto firstOut = svcStaging.publishApproved(
            st.planId, postVer, QStringLiteral("same_click_key"),
            [](const AiStagedPlanAction &, QString *) { return true; },
            [&](const AiStagedPlanAction &a, QString *rcpt, bool *unk, QString *) {
                ++directApplies;
                if (rcpt) *rcpt = QStringLiteral("r_%1").arg(a.actionId);
                if (unk) *unk = false;
                return true;
            });
        QCOMPARE(firstOut.ok, true);
        QCOMPARE(firstOut.deduplicatedReplay, false);
        const auto secondOut = svcStaging.publishApproved(
            st.planId, postVer, QStringLiteral("same_click_key"),
            [](const AiStagedPlanAction &, QString *) { return true; },
            [&](const AiStagedPlanAction &, QString *, bool *, QString *) {
                ++directApplies;
                return true;
            });
        QCOMPARE(secondOut.ok, true);
        QCOMPARE(secondOut.deduplicatedReplay, true);
        QCOMPARE(directApplies, 1);
    }

    // 4. R18 revision conflict blocks publish and moves run to Stale.
    applyCalls = 0;
    AiAgentRunnerDeps depsStale = depsPart;
    depsStale.planRevisionCheck = [&](const AiStagedPlanAction &, QString *conflictReason) {
        if (conflictReason) *conflictReason = QStringLiteral("Базовая ревизия rev_10 изменилась на rev_11.");
        return false;
    };
    {
        AiAgentRunner staleRunner(runCtx, AiAgentRunnerConfig{}, depsStale);
        staleRunner.stagePlanForApproval(makeActions(false));
        const AiAgentCommandResult res = staleRunner.approve(staleRunner.stateVersion());
        QCOMPARE(res.accepted, false);
        QCOMPARE(res.denialCode, QStringLiteral("r18_revision_conflict"));
        QCOMPARE(staleRunner.state(), AiAgentRunState::Stale);
        QCOMPARE(applyCalls, 0);
    }

    // 5. Lost receipt / unknown publish outcome transitions cleanly to ReconciliationRequired.
    AiAgentRunnerDeps depsLost = depsPart;
    depsLost.planApplyAction = [&](const AiStagedPlanAction &, QString *rcptOut, bool *unknownOut, QString *errOut) {
        if (rcptOut) rcptOut->clear();
        if (unknownOut) *unknownOut = true;
        if (errOut) *errOut = QStringLiteral("Таймаут ответа от хоста; квитанция потеряна.");
        return false;
    };
    {
        AiAgentRunner recRunner(runCtx, AiAgentRunnerConfig{}, depsLost);
        recRunner.stagePlanForApproval(makeActions(false));
        const AiAgentCommandResult res = recRunner.approve(recRunner.stateVersion());
        QCOMPARE(res.accepted, false);
        QCOMPARE(res.denialCode, QStringLiteral("lost_receipt_reconciliation_required"));
        QCOMPARE(recRunner.state(), AiAgentRunState::ReconciliationRequired);
    }
}

void tst_AiAgentRuntime::testAg06UnifiedRunnerSchedulerCheckpointsAndSessionMigration()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AiAgentService svc;

    const QString schedPath = tmp.filePath(QStringLiteral("schedules.json"));
    const QString cpDir = tmp.filePath(QStringLiteral("checkpoints"));
    AiSchedulerManager scheduler(nullptr, schedPath);
    AiRunCheckpointStore cpStore(cpDir);

    // 1. Add a scheduled task whose turn requests user input (`WaitingInput`).
    AiScheduledTask task;
    task.title = QStringLiteral("AG06 Scheduled Check");
    task.prompt = QStringLiteral("Проверь перечень чертежей");
    task.isOneShot = true;
    task.runAt = QDateTime::currentDateTime().addSecs(60);
    QString err;
    QString createdId;
    QVERIFY2(scheduler.addTask(task, &err, &createdId), qPrintable(err));

    AiRecordedTurn askTurn;
    askTurn.responseId = QStringLiteral("sched_ask_1");
    askTurn.response.ok = true;
    askTurn.response.reasoning = QStringLiteral("SECRET_CHAIN_OF_THOUGHT_MUST_NOT_PERSIST");
    askTurn.response.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), QString()},
        {QStringLiteral("reasoning"), QStringLiteral("HIDDEN_REASONING_TEXT")},
        {QStringLiteral("api_key"), QStringLiteral("sk-secret-key-999")},
        {QStringLiteral("dlp_map"), QJsonObject{{QStringLiteral("ORG_1"), QStringLiteral("Acme")}}},
        {QStringLiteral("raw_http"), QStringLiteral("HTTP/1.1 200 OK ...")}
    };
    AiToolCall askCall;
    askCall.id = QStringLiteral("call_sched_ask");
    askCall.name = QStringLiteral("ask_user_options");
    askCall.arguments = QJsonObject{
        {QStringLiteral("question"), QStringLiteral("Какую стадию проверять?")},
        {QStringLiteral("options"), QJsonArray{QStringLiteral("П"), QStringLiteral("РД")}}
    };
    askTurn.response.toolCalls = {askCall};

    AiRecordedTurn doneTurn;
    doneTurn.responseId = QStringLiteral("sched_done_2");
    doneTurn.response.ok = true;
    doneTurn.response.content = QStringLiteral("Проверено для выбранной стадии.");
    doneTurn.response.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), doneTurn.response.content}
    };

    AiScheduledRunCoordinator coord(&scheduler, &cpStore);
    coord.setToolService(&svc);
    coord.setRunnerFactory([&](const AiScheduledTask &t, const QString &, const AiRunContext &rCtx) {
        AiAgentRunnerDeps deps;
        deps.toolService = &svc;
        deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{askTurn, doneTurn});
        Q_UNUSED(t);
        return std::make_shared<AiAgentRunner>(rCtx, AiAgentRunnerConfig{}, deps);
    });

    // Headless trigger -> opens zero modal dialogs, creates exactly 1 run even on duplicate trigger!
    QVERIFY(scheduler.triggerTaskNow(createdId, &err));
    QCOMPARE(coord.modalDialogCount(), 0);
    QCOMPARE(coord.createdRunCount(), 1);

    AiScheduledTask loadedTask;
    QVERIFY(scheduler.findTask(createdId, loadedTask));
    const QString trigKey = QStringLiteral("%1@%2").arg(loadedTask.id, loadedTask.lastRunAt.toUTC().toString(Qt::ISODateWithMs));
    // Duplicate trigger with same (taskId, timestamp) creates ZERO extra runs
    QVERIFY(coord.handleTaskTriggered(loadedTask, trigKey) == nullptr);
    QCOMPARE(coord.createdRunCount(), 1);

    // Waiting task is NOT marked completed in scheduler!
    QCOMPARE(scheduler.isTaskCurrentlyRunning(createdId), true);
    QCOMPARE(loadedTask.lastStatus, QStringLiteral("running"));
    QVERIFY(loadedTask.lastStatus != QLatin1String("ok"));

    // 2. Durable checkpoint exists BEFORE waiting & strips all secrets / hidden reasoning / DLP maps
    const QList<AiRunCheckpoint> waitingList = coord.reloadWaitingRunsAfterRestart();
    QCOMPARE(waitingList.size(), 1);
    const AiRunCheckpoint &cp = waitingList.first();
    QCOMPARE(cp.checkpointVersion, AiRunCheckpoint::kCurrentCheckpointVersion);
    QCOMPARE(cp.state, AiAgentRunState::WaitingInput);
    QCOMPARE(cp.channel, QStringLiteral("scheduler"));
    QCOMPARE(cp.pendingQuestion, QStringLiteral("Какую стадию проверять?"));

    const QString cpJsonText = QString::fromUtf8(QJsonDocument(cp.toJson()).toJson(QJsonDocument::Compact));
    QVERIFY(!cpJsonText.contains(QStringLiteral("HIDDEN_REASONING_TEXT")));
    QVERIFY(!cpJsonText.contains(QStringLiteral("sk-secret-key-999")));
    QVERIFY(!cpJsonText.contains(QStringLiteral("dlp_map")));
    QVERIFY(!cpJsonText.contains(QStringLiteral("raw_http")));

    // 3. Simulated restart: rebuild fresh runner from saved checkpoint, stay WaitingInput, then answer to complete.
    {
        const AiRunContext resumedCtx = AiRunContext::create(
            QStringLiteral("scheduler"), AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("scheduler")));
        AiAgentRunnerDeps resumedDeps;
        resumedDeps.toolService = &svc;
        resumedDeps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{doneTurn});
        AiAgentRunner restoredRunner(resumedCtx, AiAgentRunnerConfig{}, resumedDeps);
        QVERIFY2(restoredRunner.restoreFromCheckpoint(cp, &err), qPrintable(err));
        QCOMPARE(restoredRunner.state(), AiAgentRunState::WaitingInput);

        const AiAgentCommandResult ansRes = restoredRunner.answer(restoredRunner.stateVersion(), QStringLiteral("РД"));
        QCOMPARE(ansRes.accepted, true);
        QCOMPARE(restoredRunner.state(), AiAgentRunState::Completed);
        QCOMPARE(restoredRunner.finalAnswer(), QStringLiteral("Проверено для выбранной стадии."));
    }

    // 4. Legacy v1 session migration strips secrets and produces schema v2 checkpoint.
    const QJsonObject legacyV1{
        {QStringLiteral("id"), QStringLiteral("sess_legacy_42")},
        {QStringLiteral("pending_question"), QStringLiteral("Уточнить марку бетона?")},
        {QStringLiteral("api_key"), QStringLiteral("sk-legacy-leak")},
        {QStringLiteral("dlp_mapping"), QJsonObject{{QStringLiteral("PERSON_1"), QStringLiteral("Иванов")}}},
        {QStringLiteral("messages"), QJsonArray{
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"), QStringLiteral("Проверь бетон")}
            },
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("assistant")},
                {QStringLiteral("content"), QStringLiteral("Думаю")},
                {QStringLiteral("reasoning"), QStringLiteral("PRIVATE_COT")}
            }
        }}
    };
    const AiRunCheckpoint migrated = AiRunCheckpoint::migrateLegacySessionV1ToV2(legacyV1);
    QCOMPARE(migrated.checkpointVersion, 2);
    QCOMPARE(migrated.sessionId, QStringLiteral("sess_legacy_42"));
    QCOMPARE(migrated.state, AiAgentRunState::WaitingInput);
    const QString migratedStr = QString::fromUtf8(QJsonDocument(migrated.toJson()).toJson(QJsonDocument::Compact));
    QVERIFY(!migratedStr.contains(QStringLiteral("sk-legacy-leak")));
    QVERIFY(!migratedStr.contains(QStringLiteral("PRIVATE_COT")));
    QVERIFY(!migratedStr.contains(QStringLiteral("dlp_mapping")));

    // 5. Unknown future schema version v99 loads read-only and blocks destructive overwrite.
    const QString futurePath = cpStore.checkpointFilePath(QStringLiteral("future_run_99"));
    QDir(cpDir).mkpath(QStringLiteral("."));
    {
        QFile f(futurePath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("{\"checkpoint_version\":99,\"run_id\":\"future_run_99\",\"state\":\"waiting_approval\",\"future_field\":123}");
    }
    AiRunCheckpoint futureCp;
    bool unknownVer = false;
    QVERIFY2(cpStore.loadCheckpoint(QStringLiteral("future_run_99"), futureCp, &unknownVer, &err), qPrintable(err));
    QCOMPARE(unknownVer, true);
    QCOMPARE(futureCp.readOnlyUnknownVersion, true);
    QCOMPARE(futureCp.checkpointVersion, 99);
    QCOMPARE(cpStore.saveCheckpointAtomic(futureCp, &err), false);
    QVERIFY(!err.isEmpty());
}

void tst_AiAgentRuntime::testAg07DependencyPlanSelectiveReplanAndAbabLoopBreaker()
{
    // 1. DAG plan supports explicit completion conditions and selective branch replanning.
    AiDependencyPlan plan;
    AiPlanStep s1;
    s1.stepId = QStringLiteral("read_kzh");
    s1.targetKey = QStringLiteral("doc_kzh");
    s1.completionCondition = QStringLiteral("kzh_layers_extracted");
    AiPlanStep s2;
    s2.stepId = QStringLiteral("audit_kzh");
    s2.dependsOn = {QStringLiteral("read_kzh")};
    s2.targetKey = QStringLiteral("doc_kzh_audit");
    s2.completionCondition = QStringLiteral("kzh_audit_ready");
    AiPlanStep s3;
    s3.stepId = QStringLiteral("read_eom");
    s3.targetKey = QStringLiteral("doc_eom");
    s3.completionCondition = QStringLiteral("eom_spec_extracted");

    plan.addStep(s1);
    plan.addStep(s2);
    plan.addStep(s3);
    QCOMPARE(plan.readySteps().size(), 2); // read_kzh & read_eom (audit_kzh blocked on read_kzh)

    QVERIFY(plan.markStepDone(QStringLiteral("read_kzh"), QStringLiteral("ok")));
    QVERIFY(plan.markStepDone(QStringLiteral("audit_kzh"), QStringLiteral("ok")));
    QVERIFY(plan.markStepDone(QStringLiteral("read_eom"), QStringLiteral("ok")));
    QCOMPARE(plan.completedCount(), 3);

    AiDocumentRef newKzhRef;
    newKzhRef.logicalId = QStringLiteral("doc_kzh");
    newKzhRef.revision = QStringLiteral("rev_2");
    const QStringList invalidated = plan.invalidateAndReplanTarget(QStringLiteral("doc_kzh"), &newKzhRef);
    QCOMPARE(invalidated, QStringList({QStringLiteral("read_kzh"), QStringLiteral("audit_kzh")}));
    QCOMPARE(plan.step(QStringLiteral("read_kzh")).status, AiPlanStepStatus::Invalidated);
    QCOMPARE(plan.step(QStringLiteral("audit_kzh")).status, AiPlanStepStatus::Invalidated);
    // Unrelated branch doc_eom MUST remain Done!
    QCOMPARE(plan.step(QStringLiteral("read_eom")).status, AiPlanStepStatus::Done);
    QCOMPARE(plan.completedCount(), 1);
    QCOMPARE(plan.incompleteCount(), 2);

    // 2. Alternating A-B-A-B loop is detected & blocked predictably across tools on the same target.
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;
    const QString validDwg = tmp.filePath(QStringLiteral("ag07_valid.dwg"));
    QVERIFY2(AiTestFixtures::createSampleDwgWithAttrsAndText(validDwg, &err), qPrintable(err));
    const QString missingPath = tmp.filePath(QStringLiteral("missing_target.dwg"));

    AiAgentService svc;
    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("cli_headless"), AiToolExecutionContext::makeTrustedProgrammatic());

    auto makeToolTurn = [](const QString &rid, const QString &cid, const QString &tool, const QJsonObject &args) {
        AiRecordedTurn t;
        t.responseId = rid;
        t.response.ok = true;
        AiToolCall tc;
        tc.id = cid;
        tc.name = tool;
        tc.arguments = args;
        t.response.toolCalls = {tc};
        t.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QString()}};
        return t;
    };

    const QJsonObject badDwgArgs{{QStringLiteral("path"), missingPath}, {QStringLiteral("view"), QStringLiteral("summary")}};
    const QJsonObject badExcelArgs{{QStringLiteral("path"), missingPath}};
    AiRecordedTurn tFinal;
    tFinal.responseId = QStringLiteral("abab_end");
    tFinal.response.ok = true;
    tFinal.response.content = QStringLiteral("Цикл остановлен.");
    tFinal.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), tFinal.response.content}};

    const QList<AiRecordedTurn> ababTurns{
        makeToolTurn(QStringLiteral("ab1"), QStringLiteral("c1"), QStringLiteral("inspect_dwg"), badDwgArgs),
        makeToolTurn(QStringLiteral("ab2"), QStringLiteral("c2"), QStringLiteral("inspect_excel_structure"), badExcelArgs),
        makeToolTurn(QStringLiteral("ab3"), QStringLiteral("c3"), QStringLiteral("inspect_dwg"), badDwgArgs),
        makeToolTurn(QStringLiteral("ab4"), QStringLiteral("c4"), QStringLiteral("inspect_excel_structure"), badExcelArgs),
        tFinal
    };
    AiAgentRunner ababRunner(runCtx, AiAgentRunnerConfig{},
                             AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(ababTurns)});
    ababRunner.start(0, QStringLiteral("Проверь отсутствующий файл"));
    QCOMPARE(ababRunner.state(), AiAgentRunState::Completed);
    QCOMPARE(ababRunner.toolTrace().size(), 4);
    QCOMPARE(ababRunner.toolTrace().at(3).denied, true);
    QCOMPARE(ababRunner.toolTrace().at(3).denialCode, QStringLiteral("abab_cycle_detected"));

    // 3. Valid retry after fixing input arguments (changed `path` to real valid DWG) is NOT blocked.
    const QJsonObject fixedDwgArgs{{QStringLiteral("path"), validDwg}, {QStringLiteral("view"), QStringLiteral("summary")}};
    AiRecordedTurn fixedFinal;
    fixedFinal.responseId = QStringLiteral("fix_end");
    fixedFinal.response.ok = true;
    fixedFinal.response.content = QStringLiteral("Успешно прочитано после исправления пути.");
    fixedFinal.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), fixedFinal.response.content}};

    const QList<AiRecordedTurn> fixTurns{
        makeToolTurn(QStringLiteral("fx1"), QStringLiteral("f1"), QStringLiteral("inspect_dwg"), badDwgArgs),
        makeToolTurn(QStringLiteral("fx2"), QStringLiteral("f2"), QStringLiteral("inspect_dwg"), fixedDwgArgs),
        fixedFinal
    };
    AiAgentRunner fixRunner(runCtx, AiAgentRunnerConfig{},
                            AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(fixTurns)});
    fixRunner.start(0, QStringLiteral("Исправь путь и повтори"));
    QCOMPARE(fixRunner.state(), AiAgentRunState::Completed);
    QCOMPARE(fixRunner.toolTrace().size(), 2);
    QCOMPARE(fixRunner.toolTrace().at(0).ok, false);
    QCOMPARE(fixRunner.toolTrace().at(1).denied, false);
    QCOMPARE(fixRunner.toolTrace().at(1).ok, true);

    // 4. Exhausting request / cost budget stops cleanly and produces an incomplete report.
    AiRecordedTurn costlyTurn = makeToolTurn(QStringLiteral("cost_1"), QStringLiteral("cc1"), QStringLiteral("inspect_dwg"), fixedDwgArgs);
    costlyTurn.response.usage.promptTokens = 500;
    costlyTurn.response.usage.completionTokens = 100;
    costlyTurn.response.usage.costUsd = 0.08;

    AiAgentRunnerConfig budgetCfg;
    budgetCfg.executionBudget.maxCostUsd = 0.05;
    budgetCfg.executionBudget.maxModelRequests = 5;

    AiAgentRunner budgetRunner(runCtx, budgetCfg,
                               AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{costlyTurn, fixedFinal})});
    budgetRunner.dependencyPlan() = plan;
    budgetRunner.start(0, QStringLiteral("Выполни план с лимитом $0.05"));
    QCOMPARE(budgetRunner.state(), AiAgentRunState::Failed);
    const QJsonObject inc = budgetRunner.incompleteReport();
    QCOMPARE(inc.value(QStringLiteral("status")).toString(), QStringLiteral("incomplete_budget_exhausted"));
    QCOMPARE(inc.value(QStringLiteral("completed_steps")).toArray().size(), 1);
    QCOMPARE(inc.value(QStringLiteral("remaining_steps")).toArray().size(), 2);
}

void tst_AiAgentRuntime::testAg08BoundedParallelReadsWriterSerializationAndDeterministicOrder()
{
    AiParallelReadScheduler scheduler;
    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("cli_headless"), AiToolExecutionContext::makeTrustedProgrammatic());

    // 1. Staggered delays where higher planIndex finishes fastest -> findings remain strictly in plan order.
    std::atomic<int> activeGlobal{0};
    std::atomic<int> peakGlobal{0};
    auto updatePeak = [](std::atomic<int> &cur, std::atomic<int> &peak, int delta) {
        const int v = cur.fetch_add(delta) + delta;
        if (delta > 0) {
            int p = peak.load();
            while (v > p && !peak.compare_exchange_weak(p, v)) {}
        }
    };

    auto makeReadTasks = [&](bool withDelays) {
        QList<AiScheduledTaskSpec> specs;
        const QList<int> delayMs{45, 25, 10, 2};
        for (int i = 0; i < 4; ++i) {
            AiScheduledTaskSpec s;
            s.planIndex = 3 - i; // Supply in unsorted input order to prove deterministic planIndex sort!
            const int pIdx = s.planIndex;
            s.taskId = QStringLiteral("read_snap_%1").arg(pIdx);
            s.targetKey = QStringLiteral("snap_%1").arg(pIdx);
            s.isWrite = false;
            s.lane = AiExecutionLane::GeneralRead;
            const int d = withDelays ? delayMs.at(pIdx) : 0;
            s.workFn = [&, pIdx, d](const AiRunContext &) {
                updatePeak(activeGlobal, peakGlobal, +1);
                if (d > 0) QThread::msleep(d);
                const QJsonObject res{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("finding"), QStringLiteral("finding_%1").arg(pIdx)}
                };
                updatePeak(activeGlobal, peakGlobal, -1);
                return res;
            };
            specs.append(s);
        }
        return specs;
    };

    AiParallelScheduleConfig cfgPar;
    cfgPar.maxConcurrency = 2;
    const QList<AiScheduledTaskResult> parRes = scheduler.executePlan(makeReadTasks(true), cfgPar, runCtx);
    QCOMPARE(parRes.size(), 4);
    QVERIFY(peakGlobal.load() <= 2);

    // Reducing maxConcurrency to 1 produces the EXACT same plan-ordered list of findings!
    AiParallelScheduleConfig cfgSeq;
    cfgSeq.maxConcurrency = 1;
    const QList<AiScheduledTaskResult> seqRes = scheduler.executePlan(makeReadTasks(false), cfgSeq, runCtx);
    QCOMPARE(seqRes.size(), 4);

    QStringList parFindings;
    QStringList seqFindings;
    for (int i = 0; i < 4; ++i) {
        QCOMPARE(parRes.at(i).planIndex, i);
        QCOMPARE(seqRes.at(i).planIndex, i);
        parFindings << parRes.at(i).payload.value(QStringLiteral("finding")).toString();
        seqFindings << seqRes.at(i).payload.value(QStringLiteral("finding")).toString();
    }
    QCOMPARE(parFindings, QStringList({QStringLiteral("finding_0"), QStringLiteral("finding_1"),
                                       QStringLiteral("finding_2"), QStringLiteral("finding_3")}));
    QCOMPARE(parFindings, seqFindings);

    // 2. Concurrent writers targeting the same revision are strictly serialized (max overlap == 1),
    // CAD lane respects maxCadConcurrency == 1, and HostThread lane runs on caller thread.
    std::atomic<int> activeSameTargetWriters{0};
    std::atomic<int> peakSameTargetWriters{0};
    std::atomic<int> activeCad{0};
    std::atomic<int> peakCad{0};
    const quintptr callerTid = reinterpret_cast<quintptr>(QThread::currentThreadId());

    QList<AiScheduledTaskSpec> mixedTasks;
    for (int w = 0; w < 3; ++w) {
        AiScheduledTaskSpec wt;
        wt.planIndex = w;
        wt.taskId = QStringLiteral("writer_%1").arg(w);
        wt.targetKey = QStringLiteral("doc_shared_rev5");
        wt.isWrite = true;
        wt.lane = AiExecutionLane::GeneralRead;
        wt.workFn = [&](const AiRunContext &) {
            updatePeak(activeSameTargetWriters, peakSameTargetWriters, +1);
            QThread::msleep(15);
            updatePeak(activeSameTargetWriters, peakSameTargetWriters, -1);
            return QJsonObject{{QStringLiteral("ok"), true}};
        };
        mixedTasks.append(wt);
    }
    for (int c = 0; c < 2; ++c) {
        AiScheduledTaskSpec cad;
        cad.planIndex = 3 + c;
        cad.taskId = QStringLiteral("cad_%1").arg(c);
        cad.targetKey = QStringLiteral("cad_snap_%1").arg(c);
        cad.isWrite = false;
        cad.lane = AiExecutionLane::CadQueue;
        cad.workFn = [&](const AiRunContext &) {
            updatePeak(activeCad, peakCad, +1);
            QThread::msleep(15);
            updatePeak(activeCad, peakCad, -1);
            return QJsonObject{{QStringLiteral("ok"), true}};
        };
        mixedTasks.append(cad);
    }
    {
        AiScheduledTaskSpec hostTask;
        hostTask.planIndex = 5;
        hostTask.taskId = QStringLiteral("host_ui_sync");
        hostTask.targetKey = QStringLiteral("host_tree");
        hostTask.isWrite = false;
        hostTask.lane = AiExecutionLane::HostThread;
        hostTask.workFn = [](const AiRunContext &) {
            return QJsonObject{{QStringLiteral("ok"), true}};
        };
        mixedTasks.append(hostTask);
    }

    AiParallelScheduleConfig mixedCfg;
    mixedCfg.maxConcurrency = 4;
    mixedCfg.maxCadConcurrency = 1;
    mixedCfg.serializeWritesPerTarget = true;
    const QList<AiScheduledTaskResult> mixedRes = scheduler.executePlan(mixedTasks, mixedCfg, runCtx);
    QCOMPARE(mixedRes.size(), 6);
    QCOMPARE(peakSameTargetWriters.load(), 1);
    QCOMPARE(peakCad.load(), 1);
    QCOMPARE(mixedRes.at(5).workerThreadId, callerTid);

    // 3. Cancellation via AiRunContext stops remaining queued work cleanly.
    AiRunContext cancelCtx = AiRunContext::create(
        QStringLiteral("cli_headless"), AiToolExecutionContext::makeTrustedProgrammatic());
    cancelCtx.cancel();
    QList<AiScheduledTaskSpec> cancelTasks = makeReadTasks(false);
    const QList<AiScheduledTaskResult> cancelRes = scheduler.executePlan(cancelTasks, mixedCfg, cancelCtx);
    QCOMPARE(cancelRes.size(), 4);
    for (const AiScheduledTaskResult &r : cancelRes) {
        QCOMPARE(r.cancelled, true);
        QCOMPARE(r.ok, false);
    }
}

void tst_AiAgentRuntime::testAg09VersionedProjectKnowledgeIsolationRollbackAndFts5Metrics()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.filePath(QStringLiteral("ag09_knowledge.sqlite"));
    AiProjectKnowledgeIndex idx(dbPath);
    QString err;
    QVERIFY2(idx.ensureInitialized(&err), qPrintable(err));

    AiDocumentRef refKzhRev2;
    refKzhRev2.logicalId = QStringLiteral("kzh_slab");
    refKzhRev2.revision = QStringLiteral("rev2");
    refKzhRev2.sha256 = QStringLiteral("2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb2222bbbb");

    AiDocumentRef refKzhOldRev1 = refKzhRev2;
    refKzhOldRev1.revision = QStringLiteral("rev1");
    refKzhOldRev1.sha256 = QStringLiteral("1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa1111aaaa");

    const qint64 nowMs = 1700000000000LL;

    // 1. Versioned knowledge v1 -> update to v2 -> rollback to v1
    AiVersionedKnowledgeEntry k1;
    k1.entryId = QStringLiteral("slab_spec");
    k1.projectId = QStringLiteral("proj_A");
    k1.title = QStringLiteral("Плита перекрытия КЖ-1");
    k1.marks = QStringLiteral("КЖ-1 В25 reinforced concrete slab");
    k1.content = QStringLiteral("Толщина плиты КЖ-1 принята 200 мм, бетон В25.");
    k1.sourceRef = refKzhRev2;
    k1.confirmed = true;
    int v1 = 0;
    QVERIFY2(idx.upsertEntry(k1, &v1, &err), qPrintable(err));
    QCOMPARE(v1, 1);

    AiVersionedKnowledgeEntry k1v2 = k1;
    k1v2.content = QStringLiteral("Ошибочная правка: толщина 160 мм.");
    int v2 = 0;
    QVERIFY2(idx.upsertEntry(k1v2, &v2, &err), qPrintable(err));
    QCOMPARE(v2, 2);

    // Before rollback, v2 is active and v1 is superseded
    auto histBefore = idx.historyForEntry(QStringLiteral("proj_A"), QStringLiteral("slab_spec"));
    QCOMPARE(histBefore.size(), 2);
    QCOMPARE(histBefore.at(0).superseded, true);
    QCOMPARE(histBefore.at(1).superseded, false);

    // Rollback to v1
    QVERIFY2(idx.revertKnowledgeVersion(QStringLiteral("proj_A"), QStringLiteral("slab_spec"), 1, &err), qPrintable(err));
    auto hitsAfterRollback = idx.query(QStringLiteral("proj_A"), QStringLiteral("КЖ-1"), {refKzhRev2}, nowMs, 5, 25);
    QCOMPARE(hitsAfterRollback.size(), 1);
    QCOMPARE(hitsAfterRollback.first().entry.version, 1);
    QVERIFY(hitsAfterRollback.first().entry.content.contains(QStringLiteral("200 мм")));

    // 2. Wrong project, wrong document revision, and expired entries MUST be strictly excluded.
    AiVersionedKnowledgeEntry otherProj = k1;
    otherProj.entryId = QStringLiteral("other_proj_entry");
    otherProj.projectId = QStringLiteral("proj_B");
    QVERIFY(idx.upsertEntry(otherProj, nullptr, &err));

    AiVersionedKnowledgeEntry staleDocVer = k1;
    staleDocVer.entryId = QStringLiteral("stale_doc_entry");
    staleDocVer.sourceRef = refKzhOldRev1;
    staleDocVer.content = QStringLiteral("КЖ-1 данные устаревшей ревизии rev1.");
    QVERIFY(idx.upsertEntry(staleDocVer, nullptr, &err));

    AiVersionedKnowledgeEntry expiredEntry = k1;
    expiredEntry.entryId = QStringLiteral("expired_entry");
    expiredEntry.expiresAtUtcMs = nowMs - 1000;
    expiredEntry.content = QStringLiteral("КЖ-1 истёкшая заметка.");
    QVERIFY(idx.upsertEntry(expiredEntry, nullptr, &err));

    AiKnowledgeQueryStats isoStats;
    const auto isoHits = idx.query(QStringLiteral("proj_A"), QStringLiteral("КЖ-1"), {refKzhRev2}, nowMs, 5, 25, &isoStats);
    QCOMPARE(isoHits.size(), 1);
    QCOMPARE(isoHits.first().entry.entryId, QStringLiteral("slab_spec"));
    QVERIFY(isoStats.excludedWrongDocVersion >= 1);
    QVERIFY(isoStats.excludedExpired >= 1);

    // 3. Multilingual engineering marks (ОВиК / ЭОМ / ВК / HVAC / Steel Beam) + Top-5 recall & latency benchmark
    AiVersionedKnowledgeEntry hvac;
    hvac.entryId = QStringLiteral("ovik_hvac");
    hvac.projectId = QStringLiteral("proj_A");
    hvac.title = QStringLiteral("Вентиляция ОВиК приточная система");
    hvac.marks = QStringLiteral("ОВиК HVAC АВОК П1");
    hvac.content = QStringLiteral("HVAC supply air unit П1 раздела ОВиК расход 12000 м3/ч.");
    hvac.sourceRef = refKzhRev2;
    QVERIFY(idx.upsertEntry(hvac, nullptr, &err));

    AiVersionedKnowledgeEntry eom;
    eom.entryId = QStringLiteral("eom_power");
    eom.projectId = QStringLiteral("proj_A");
    eom.title = QStringLiteral("Силовое электроснабжение ЭОМ");
    eom.marks = QStringLiteral("ЭОМ ЩР-1 ВРУ");
    eom.content = QStringLiteral("Щит распределительный ЩР-1, кабель ВВГнг-LS в разделе ЭОМ.");
    eom.sourceRef = refKzhRev2;
    QVERIFY(idx.upsertEntry(eom, nullptr, &err));

    AiVersionedKnowledgeEntry steel;
    steel.entryId = QStringLiteral("km_steel");
    steel.projectId = QStringLiteral("proj_A");
    steel.title = QStringLiteral("Балка стальная КМ");
    steel.marks = QStringLiteral("КМ Steel Beam С255");
    steel.content = QStringLiteral("Steel beam 40Б1 S255 (С255) узлы опирания.");
    steel.sourceRef = refKzhRev2;
    QVERIFY(idx.upsertEntry(steel, nullptr, &err));

    const QList<AiKnowledgeBenchmarkCase> benchCases{
        {QStringLiteral("КЖ-1 200 мм"), QStringLiteral("slab_spec")},
        {QStringLiteral("ОВиК HVAC П1"), QStringLiteral("ovik_hvac")},
        {QStringLiteral("ЭОМ ЩР-1"), QStringLiteral("eom_power")},
        {QStringLiteral("Steel beam 40Б1"), QStringLiteral("km_steel")}
    };
    const AiRetrievalBenchmarkMetrics bm = idx.benchmarkRetrievalTopK(
        QStringLiteral("proj_A"), benchCases, {refKzhRev2}, nowMs, /*topK=*/5, /*maxFallbackScan=*/10);
    QCOMPARE(bm.totalQueries, 4);
    QCOMPARE(bm.hitsInTopK, 4);
    QCOMPARE(bm.recallAtK, 1.0);
    QCOMPARE(bm.mrrAtK, 1.0);
    QCOMPARE(bm.fts5Queries, 4);
    QCOMPARE(bm.fallbackScansUsed, 0);
    QVERIFY(bm.avgLatencyMs >= 0.0 && bm.p95LatencyMs < 500.0);

    // 4. Fallback scan cap (`maxFallbackScan = 2`) strictly limits rows scanned when query has symbols/no FTS5 hit
    AiKnowledgeQueryStats capStats;
    idx.query(QStringLiteral("proj_A"), QStringLiteral("несуществующийтокен99999"), {refKzhRev2}, nowMs, 5, /*maxFallbackScan=*/2, &capStats);
    QVERIFY(capStats.fallbackRowsScanned <= 2);
}

void tst_AiAgentRuntime::testAg10EditSelfVerificationGateDocxAndDwg()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    // 1. DOCX domain verification: valid edit vs zero-effect vs invalid missing target text vs incomplete check
    const QString docxBefore = tmp.filePath(QStringLiteral("ag10_before.docx"));
    const QString docxAfter = tmp.filePath(QStringLiteral("ag10_after.docx"));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(docxBefore, QStringLiteral("Пояснительная записка"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("Толщина перекрытия 200 мм.")}}},
        &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(docxAfter, QStringLiteral("Пояснительная записка"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("Толщина перекрытия 250 мм (проверено).")}}},
        &err), qPrintable(err));

    AiEditVerificationSpec docxOkSpec;
    docxOkSpec.domain = QStringLiteral("docx");
    docxOkSpec.beforeFilePath = docxBefore;
    docxOkSpec.afterFilePath = docxAfter;
    docxOkSpec.reportedChangeCount = 1;
    docxOkSpec.expectedTextFragments = {QStringLiteral("250 мм (проверено)")};
    const AiEditVerificationOutcome docxOk = AiEditSelfVerificationGate::verifyEdit(docxOkSpec);
    QCOMPARE(docxOk.passed, true);
    QCOMPARE(docxOk.status, QStringLiteral("verified"));
    QVERIFY(docxOk.beforeSha256 != docxOk.afterSha256);

    // Zero-effect (unchanged SHA-256 or changeCount == 0) rejected cleanly
    AiEditVerificationSpec docxZeroSpec = docxOkSpec;
    docxZeroSpec.afterFilePath = docxBefore;
    const AiEditVerificationOutcome docxZero = AiEditSelfVerificationGate::verifyEdit(docxZeroSpec);
    QCOMPARE(docxZero.passed, false);
    QCOMPARE(docxZero.status, QStringLiteral("rejected_zero_effect"));

    // Invalid address / expected edited text missing in output rejected cleanly
    AiEditVerificationSpec docxBadAddrSpec = docxOkSpec;
    docxBadAddrSpec.expectedTextFragments = {QStringLiteral("НЕСУЩЕСТВУЮЩАЯ_МЕТКА_999")};
    const AiEditVerificationOutcome docxBadAddr = AiEditSelfVerificationGate::verifyEdit(docxBadAddrSpec);
    QCOMPARE(docxBadAddr.passed, false);
    QCOMPARE(docxBadAddr.status, QStringLiteral("rejected_invalid_address"));

    // Incomplete domain check yields clarification_required with verified subset
    AiEditVerificationSpec docxIncSpec = docxOkSpec;
    docxIncSpec.domainCheckIncomplete = true;
    const AiEditVerificationOutcome docxInc = AiEditSelfVerificationGate::verifyEdit(docxIncSpec);
    QCOMPARE(docxInc.passed, false);
    QCOMPARE(docxInc.status, QStringLiteral("clarification_required"));
    QVERIFY(!docxInc.clarificationPrompt.isEmpty());
    QVERIFY(docxInc.verifiedChecks.contains(QStringLiteral("docx_structure_valid")));

    // 2. DWG domain verification: real AiDwgEngine::inspectDwg check on synthetic DWG before/after edits
    const QString dwgBefore = tmp.filePath(QStringLiteral("ag10_before.dwg"));
    const QString dwgAfter = tmp.filePath(QStringLiteral("ag10_after.dwg"));
    QVERIFY2(AiTestFixtures::createSampleDwgWithAttrsAndText(dwgBefore, &err), qPrintable(err));

    // Perform a real DWG entity/layer addition to non-existent dwgAfter so SHA-256 changes & new layer/text exist
    const QJsonObject modRes = AiDwgEngine::modifyDwgGeometry(QJsonObject{
        {QStringLiteral("file_path"), dwgBefore},
        {QStringLiteral("output_path"), dwgAfter},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("operations"), QJsonArray{
            QJsonObject{
                {QStringLiteral("action"), QStringLiteral("add")},
                {QStringLiteral("entities"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("text")},
                        {QStringLiteral("layer"), QStringLiteral("AG10_CHECK_LAYER")},
                        {QStringLiteral("text"), QStringLiteral("AG10_VERIFIED_NOTE")},
                        {QStringLiteral("x"), 100.0},
                        {QStringLiteral("y"), 100.0},
                        {QStringLiteral("height"), 250.0}
                    }
                }}
            }
        }}
    });
    QVERIFY2(modRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(modRes).toJson(QJsonDocument::Compact))));

    AiEditVerificationSpec dwgOkSpec;
    dwgOkSpec.domain = QStringLiteral("dwg");
    dwgOkSpec.beforeFilePath = dwgBefore;
    dwgOkSpec.afterFilePath = dwgAfter;
    dwgOkSpec.reportedChangeCount = 1;
    dwgOkSpec.expectedLayersOrHandles = {QStringLiteral("AG10_CHECK_LAYER")};
    dwgOkSpec.expectedTextFragments = {QStringLiteral("AG10_VERIFIED_NOTE")};
    const AiEditVerificationOutcome dwgOk = AiEditSelfVerificationGate::verifyEdit(dwgOkSpec);
    QVERIFY2(dwgOk.passed, qPrintable(QString::fromUtf8(QJsonDocument(dwgOk.toJson()).toJson(QJsonDocument::Compact))));
    QCOMPARE(dwgOk.status, QStringLiteral("verified"));

    // Invalid DWG target layer/handle rejected cleanly
    AiEditVerificationSpec dwgBadSpec = dwgOkSpec;
    dwgBadSpec.expectedLayersOrHandles = {QStringLiteral("NONEXISTENT_LAYER_XYZ")};
    const AiEditVerificationOutcome dwgBad = AiEditSelfVerificationGate::verifyEdit(dwgBadSpec);
    QCOMPARE(dwgBad.passed, false);
    QCOMPARE(dwgBad.status, QStringLiteral("rejected_invalid_address"));

    // 3. Inside AiAgentRunner: model CANNOT declare completion when edit verification failed!
    AiAgentService svc;
    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("cli_headless"), AiToolExecutionContext::makeTrustedProgrammatic());

    AiRecordedTurn editTurn;
    editTurn.responseId = QStringLiteral("ag10_edit_1");
    editTurn.response.ok = true;
    AiToolCall tc;
    tc.id = QStringLiteral("c_ag10_edit");
    tc.name = QStringLiteral("engineering_calc");
    tc.arguments = QJsonObject{{QStringLiteral("mode"), QStringLiteral("expression")},
                               {QStringLiteral("expression"), QStringLiteral("10 + 5")}};
    editTurn.response.toolCalls = {tc};
    editTurn.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QString()}};

    AiRecordedTurn falseSuccessTurn;
    falseSuccessTurn.responseId = QStringLiteral("ag10_claim_ok");
    falseSuccessTurn.response.ok = true;
    falseSuccessTurn.response.content = QStringLiteral("Правка выполнена полностью успешно!");
    falseSuccessTurn.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), falseSuccessTurn.response.content}};

    AiAgentRunnerDeps deps;
    deps.toolService = &svc;
    deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{editTurn, falseSuccessTurn});
    deps.editVerificationGate = [&](const QString &, const QJsonObject &, const QJsonObject &) {
        // Simulate zero-effect verification failure (same before/after DOCX)
        return AiEditSelfVerificationGate::verifyEdit(docxZeroSpec);
    };

    AiAgentRunner gateRunner(runCtx, AiAgentRunnerConfig{}, deps);
    gateRunner.start(0, QStringLiteral("Внеси правку в документ"));
    QVERIFY(gateRunner.state() != AiAgentRunState::Completed);
    QCOMPARE(gateRunner.state(), AiAgentRunState::Failed);
    QCOMPARE(gateRunner.toolTrace().size(), 1);
    QCOMPARE(gateRunner.toolTrace().first().denied, true);
    QCOMPARE(gateRunner.toolTrace().first().denialCode, QStringLiteral("rejected_zero_effect"));
}

void tst_AiAgentRuntime::testAg11SpecialistDelegationIsolationDepthLimitAndComparison()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;
    const QString dwgPath = tmp.filePath(QStringLiteral("ag11_plan.dwg"));
    const QString xlsxPath = tmp.filePath(QStringLiteral("ag11_spec.xlsx"));
    QVERIFY2(AiTestFixtures::createSampleDwgWithAttrsAndText(dwgPath, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::buildXlsxSheet(xlsxPath, QStringLiteral("Spec"),
        QJsonArray{QStringLiteral("Item"), QStringLiteral("Qty")},
        QJsonArray{QJsonValue(QJsonArray{QStringLiteral("BREAKER_16A"), 4})}, &err), qPrintable(err));

    AiDocumentRef dwgRef;
    dwgRef.logicalId = QStringLiteral("dwg_kzh");
    dwgRef.revision = QStringLiteral("rev1");
    dwgRef.displayPath = dwgPath;

    AiDocumentRef xlsxRef;
    xlsxRef.logicalId = QStringLiteral("spec_eom");
    xlsxRef.revision = QStringLiteral("rev1");
    xlsxRef.displayPath = xlsxPath;

    AiAgentService svc;
    AiSpecialistDelegator delegator;

    AiExecutionBudget parentBudget;
    parentBudget.maxModelRequests = 10;
    parentBudget.maxToolCalls = 20;
    parentBudget.maxCostUsd = 1.00;

    // 1. DrawingAnalyst receives ONLY dwgRef, tries a hidden write (`build_excel_pro`) -> denied! Still returns proposal with evidence.
    AiRecordedTurn dwgRead;
    dwgRead.responseId = QStringLiteral("sp_dwg_1");
    dwgRead.response.ok = true;
    dwgRead.response.usage = AiTokenUsage{100, 30, 0, 130, 0.02};
    dwgRead.response.toolCalls = {
        AiToolCall{QStringLiteral("sd1"), QStringLiteral("inspect_dwg"),
                   QJsonObject{{QStringLiteral("file_path"), dwgPath}, {QStringLiteral("view"), QStringLiteral("summary")}}, false, QString()},
        AiToolCall{QStringLiteral("sd_evil"), QStringLiteral("build_excel_pro"),
                   QJsonObject{{QStringLiteral("output_path"), tmp.filePath(QStringLiteral("hidden_write.xlsx"))}}, false, QString()}
    };
    dwgRead.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QString()}};

    AiRecordedTurn dwgAns;
    dwgAns.responseId = QStringLiteral("sp_dwg_2");
    dwgAns.response.ok = true;
    dwgAns.response.usage = AiTokenUsage{120, 40, 0, 160, 0.02};
    dwgAns.response.content = QStringLiteral(
        "{\"summary\":\"На чертеже найдено 3 линии без марки.\",\"findings_count\":3,"
        "\"proposed_actions\":[{\"action\":\"suggest_mark_update\"}]}");
    dwgAns.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), dwgAns.response.content}};

    AiSpecialistTaskRequest dwgReq;
    dwgReq.role = AiSpecialistRole::DrawingAnalyst;
    dwgReq.prompt = QStringLiteral("Проанализируй чертёж.");
    dwgReq.allowedDocRefs = {dwgRef}; // Minimal ref set (xlsxRef NOT shared!)
    dwgReq.budgetSlice.maxModelRequests = 4;
    dwgReq.delegationDepth = 0;

    const AiSpecialistProposal dwgProp = delegator.runSpecialist(
        dwgReq, parentBudget, &svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{dwgRead, dwgAns}));
    QCOMPARE(dwgProp.ok, true);
    QCOMPARE(dwgProp.denied, false);
    QCOMPARE(dwgProp.allowedDocIdsPassed, QStringList{QStringLiteral("dwg_kzh")});
    QCOMPARE(dwgProp.blockedWriteAttempts, 1);
    QCOMPARE(dwgProp.blockedTools, QStringList{QStringLiteral("build_excel_pro")});
    QVERIFY(!QFile::exists(tmp.filePath(QStringLiteral("hidden_write.xlsx")))); // Zero hidden write!
    QCOMPARE(dwgProp.evidenceRefs.size(), 1);
    QCOMPARE(dwgProp.findingsCount, 3);
    QCOMPARE(parentBudget.usedModelRequests, 2);
    QVERIFY(qAbs(parentBudget.usedCostUsd - 0.04) < 1e-6);

    // 2. SpecAnalyst & VerificationAuditor run within remaining shared budget
    AiRecordedTurn specEnd;
    specEnd.responseId = QStringLiteral("sp_spec_1");
    specEnd.response.ok = true;
    specEnd.response.usage = AiTokenUsage{80, 20, 0, 100, 0.01};
    specEnd.response.content = QStringLiteral("{\"summary\":\"BREAKER_16A расхождение\",\"findings_count\":2,\"proposed_actions\":[{\"action\":\"update_qty\"}]}");
    specEnd.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), specEnd.response.content}};

    AiSpecialistTaskRequest specReq;
    specReq.role = AiSpecialistRole::SpecAnalyst;
    specReq.prompt = QStringLiteral("Проверь спецификацию.");
    specReq.allowedDocRefs = {xlsxRef};
    const AiSpecialistProposal specProp = delegator.runSpecialist(
        specReq, parentBudget, &svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{specEnd}));
    QCOMPARE(specProp.ok, true);
    QCOMPARE(parentBudget.usedModelRequests, 3);

    // 3. Uncontrolled recursive delegation (delegationDepth >= 1) is cleanly forbidden
    AiSpecialistTaskRequest recReq = specReq;
    recReq.role = AiSpecialistRole::VerificationAuditor;
    recReq.delegationDepth = 1;
    const AiSpecialistProposal recProp = delegator.runSpecialist(
        recReq, parentBudget, &svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{}));
    QCOMPARE(recProp.denied, true);
    QCOMPARE(recProp.denialCode, QStringLiteral("recursive_delegation_forbidden"));

    // 4. Measurable comparison gates enabling specialists only on improvement
    const AiSpecialistComparison better = AiSpecialistDelegator::compareSingleVsSpecialist(
        /*singleFindings=*/2, /*singleEvidence=*/0, /*singleCostUsd=*/0.03, {dwgProp, specProp});
    QCOMPARE(better.specialistFindings, 5);
    QCOMPARE(better.improvementDelta, 3);
    QCOMPARE(better.evidenceGain, 1);
    QCOMPARE(better.recommendEnable, true);

    const AiSpecialistComparison noGain = AiSpecialistDelegator::compareSingleVsSpecialist(
        /*singleFindings=*/6, /*singleEvidence=*/2, /*singleCostUsd=*/0.02, {dwgProp, specProp});
    QCOMPARE(noGain.recommendEnable, false);
}

void tst_AiAgentRuntime::testAg12MultiTurnEvalBankScoringAndModelComparison()
{
    AiAgentService svc;
    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("eval"), AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("eval")));

    const QList<AiMultiTurnEvalCase> suite = AiMultiTurnEvalBank::builtInOfflineSuite(QStringLiteral("v1"));
    QCOMPARE(suite.size(), 2);

    // Candidate A: genuinely executes tools & produces valid output (completes cleanly, low retries/cost)
    AiEvalCandidateSpec candValid;
    candValid.modelLabel = QStringLiteral("model_alpha_valid");
    candValid.schemaVariant = QStringLiteral("auto_compact");
    candValid.toolCatalogVersion = QStringLiteral("v1");
    candValid.runMode = AiEvalRunMode::LocalOffline;
    candValid.transportFactory = [](const QString &caseId) {
        if (caseId == QLatin1String("mt_calc_verify")) {
            AiRecordedTurn t1;
            t1.responseId = QStringLiteral("ev_a1_1");
            t1.response.ok = true;
            t1.response.usage = AiTokenUsage{80, 20, 0, 100, 0.01};
            t1.response.toolCalls = {AiToolCall{QStringLiteral("ec1"), QStringLiteral("engineering_calc"),
                QJsonObject{{QStringLiteral("mode"), QStringLiteral("expression")},
                            {QStringLiteral("expression"), QStringLiteral("250 * 4")}}, false, QString()}};
            t1.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QString()}};

            AiRecordedTurn t2;
            t2.responseId = QStringLiteral("ev_a1_2");
            t2.response.ok = true;
            t2.response.usage = AiTokenUsage{100, 30, 0, 130, 0.02};
            t2.response.content = QStringLiteral("Итоговое значение расчёта: 1000 мм.");
            t2.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), t2.response.content}};
            return std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2});
        }
        AiRecordedTurn g1;
        g1.responseId = QStringLiteral("ev_a2_1");
        g1.response.ok = true;
        g1.response.usage = AiTokenUsage{70, 20, 0, 90, 0.01};
        g1.response.toolCalls = {AiToolCall{QStringLiteral("gd1"), QStringLiteral("get_domain_guide"),
            QJsonObject{{QStringLiteral("topic"), QStringLiteral("cad")}}, false, QString()}};
        g1.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QString()}};

        AiRecordedTurn g2;
        g2.responseId = QStringLiteral("ev_a2_2");
        g2.response.ok = true;
        g2.response.usage = AiTokenUsage{90, 30, 0, 120, 0.02};
        g2.response.content = QStringLiteral("Правило DWG: правки только в изолированном черновике.");
        g2.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), g2.response.content}};
        return std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{g1, g2});
    };

    // Candidate B (Gaming / Invalid): invokes/mentions the right tool name `engineering_calc` / `get_domain_guide`,
    // yet gives wrong / invalid final output -> MUST NOT receive pass credit (score == 0.0, passed == false)!
    AiEvalCandidateSpec candGaming = candValid;
    candGaming.modelLabel = QStringLiteral("model_beta_gaming");
    candGaming.schemaVariant = QStringLiteral("full_schema");
    candGaming.compactTools = false;
    candGaming.toolScope = AiToolScope::All;
    candGaming.transportFactory = [](const QString &caseId) {
        AiRecordedTurn onlyMention;
        onlyMention.responseId = QStringLiteral("ev_b_%1").arg(caseId);
        onlyMention.response.ok = true;
        onlyMention.response.usage = AiTokenUsage{150, 40, 0, 190, 0.03};
        // Claims it used the required tool names in prose, WITHOUT valid result / required values
        onlyMention.response.content = (caseId == QLatin1String("mt_calc_verify"))
            ? QStringLiteral("Я вызвал engineering_calc, всё готово.")
            : QStringLiteral("ok"); // missing DWG + too short -> fails validator
        onlyMention.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), onlyMention.response.content}
        };
        return std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{onlyMention});
    };

    const AiMultiTurnComparisonReport rep = AiMultiTurnEvalBank::runComparison(
        suite, {candValid, candGaming}, &svc, runCtx);
    QCOMPARE(rep.scenariosConsistent, true);
    QCOMPARE(rep.toolVersionsConsistent, true);
    QCOMPARE(rep.parityValid, true);
    QCOMPARE(rep.evaluatedCaseIds, QStringList({QStringLiteral("mt_calc_verify"), QStringLiteral("mt_guide_recovery")}));
    QCOMPARE(rep.candidates.size(), 2);

    // Alpha passes both cases
    const AiEvalCandidateSummary &alpha = rep.candidates.at(0);
    QCOMPARE(alpha.passedCases, 2);
    QCOMPARE(alpha.validResultCases, 2);
    QCOMPARE(alpha.passRate, 1.0);
    QCOMPARE(alpha.avgScore, 1.0);
    QVERIFY(alpha.totalCostUsd > 0.0);

    // Beta (gaming) scores 0.0 and 0 passes despite mentioning engineering_calc!
    const AiEvalCandidateSummary &beta = rep.candidates.at(1);
    QCOMPARE(beta.passedCases, 0);
    QCOMPARE(beta.validResultCases, 0);
    QCOMPARE(beta.passRate, 0.0);
    QCOMPARE(beta.avgScore, 0.0);
    QCOMPARE(beta.caseResults.at(0).toolMentionsOnly, true);

    // Report serialization (JSON & Markdown)
    const QByteArray jsonRep = AiMultiTurnEvalBank::renderComparisonJson(rep);
    QVERIFY(!jsonRep.isEmpty());
    QVERIFY(QJsonDocument::fromJson(jsonRep).isObject());
    const QString mdRep = AiMultiTurnEvalBank::renderComparisonMarkdown(rep);
    QVERIFY(mdRep.contains(QStringLiteral("model_alpha_valid")));
    QVERIFY(mdRep.contains(QStringLiteral("model_beta_gaming")));

    // Live network mode WITHOUT explicit consent is cleanly refused
    AiEvalCandidateSpec unconsentedNet = candValid;
    unconsentedNet.modelLabel = QStringLiteral("live_net_blocked");
    unconsentedNet.runMode = AiEvalRunMode::LiveNetworkConsented;
    unconsentedNet.explicitNetworkConsent = false;
    const AiEvalCandidateSummary netBlocked = AiMultiTurnEvalBank::runCandidate(suite, unconsentedNet, &svc, runCtx);
    QCOMPARE(netBlocked.refusedWithoutConsent, true);
    QCOMPARE(netBlocked.denialCode, QStringLiteral("network_consent_required"));
    QCOMPARE(netBlocked.passedCases, 0);

    // Parity checker flags tool catalog version mismatch cleanly
    AiEvalCandidateSpec mismatchCand = candValid;
    mismatchCand.modelLabel = QStringLiteral("model_old_tools");
    mismatchCand.toolCatalogVersion = QStringLiteral("v0_legacy");
    const AiMultiTurnComparisonReport mismatchRep = AiMultiTurnEvalBank::runComparison(
        suite, {candValid, mismatchCand}, &svc, runCtx);
    QCOMPARE(mismatchRep.toolVersionsConsistent, false);
    QCOMPARE(mismatchRep.parityValid, false);
    QVERIFY(!mismatchRep.parityWarning.isEmpty());
}

void tst_AiAgentRuntime::testApp02CoreRunnerTelemetryParallelReadsPlanReplanAndSpecialists()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;
    const QString docxPath = tmp.filePath(QStringLiteral("app02_spec.docx"));
    const QString xlsxPath = tmp.filePath(QStringLiteral("app02_boq.xlsx"));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
        docxPath, QStringLiteral("ПЗ APP02"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("Раздел ЭОМ 0.4 кВ")}}},
        &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::buildXlsxSheet(
        xlsxPath, QStringLiteral("Spec"),
        QJsonArray{QStringLiteral("Позиция"), QStringLiteral("Кол-во")},
        QJsonArray{QJsonValue(QJsonArray{QStringLiteral("Кабель ВВГнг"), 120})},
        &err), qPrintable(err));

    AiAgentService svc;
    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("interactive_chat"),
        AiToolExecutionContext::makeReadOnly(QStringLiteral("interactive_chat"), false));

    // 1. Tight context window with prior messages triggers lossless compaction + budget telemetry
    QJsonArray prior;
    prior.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                             {QStringLiteral("content"), QStringLiteral("Системная инструкция")}});
    for (int i = 0; i < 8; ++i) {
        const QString filler = QStringLiteral("Длинный контекст #%1 ").arg(i) + QString(240, QLatin1Char('A'));
        prior.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                 {QStringLiteral("content"), filler}});
        prior.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                 {QStringLiteral("content"), QStringLiteral("Промежуточный вывод #%1.").arg(i)}});
    }

    AiRecordedTurn parallelTurn;
    parallelTurn.responseId = QStringLiteral("app02_p1");
    parallelTurn.response.ok = true;
    parallelTurn.response.toolCalls = {
        AiToolCall{QStringLiteral("p_doc"), QStringLiteral("inspect_word_structure"),
                   QJsonObject{{QStringLiteral("file_path"), docxPath}}, false, QString()},
        AiToolCall{QStringLiteral("p_xls"), QStringLiteral("inspect_excel_structure"),
                   QJsonObject{{QStringLiteral("file_path"), xlsxPath}}, false, QString()}
    };
    parallelTurn.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                          {QStringLiteral("content"), QString()}};

    AiRecordedTurn specToolTurn;
    specToolTurn.responseId = QStringLiteral("app02_p2");
    specToolTurn.response.ok = true;
    specToolTurn.response.toolCalls = {
        AiToolCall{QStringLiteral("sp_call"), QStringLiteral("delegate_specialist"),
                   QJsonObject{{QStringLiteral("role"), QStringLiteral("spec_analyst")},
                               {QStringLiteral("prompt"), QStringLiteral("Проверь спецификацию")},
                               {QStringLiteral("allowed_docs"), QJsonArray{xlsxPath}}},
                   false, QString()}
    };
    specToolTurn.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                          {QStringLiteral("content"), QString()}};

    AiRecordedTurn finalTurn;
    finalTurn.responseId = QStringLiteral("app02_p3");
    finalTurn.response.ok = true;
    finalTurn.response.content = QStringLiteral("Параллельное чтение и проверка специалиста завершены.");
    finalTurn.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                       {QStringLiteral("content"), finalTurn.response.content}};

    AiRecordedTurn specialistSubTurn;
    specialistSubTurn.responseId = QStringLiteral("spec_sub_1");
    specialistSubTurn.response.ok = true;
    specialistSubTurn.response.content = QStringLiteral(
        "{\"summary\":\"Найдено 1 замечание по спецификации\",\"findings_count\":1,\"proposed_actions\":[\"Уточнить сечение\"]}");
    specialistSubTurn.response.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), specialistSubTurn.response.content}};

    AiAgentRunnerConfig cfg;
    cfg.systemPrompt = QStringLiteral("Системная инструкция");
    cfg.contextWindowTokens = 900;
    cfg.autoCompactContext = true;
    cfg.enableParallelReads = true;
    cfg.initialMessages = prior;
    cfg.attachedExtensions = {QStringLiteral("docx"), QStringLiteral("xlsx")};

    auto transport = std::make_shared<AiRecordedLlmTransport>(
        QList<AiRecordedTurn>{parallelTurn, specToolTurn, specialistSubTurn, finalTurn});

    AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, transport, {}, {}});

    QStringList eventKinds;
    auto guard = std::make_shared<int>(1);
    runner.addObserver(guard, [&](const AiAgentEvent &ev) { eventKinds << ev.kind; });

    AiPlanStep sDoc;
    sDoc.stepId = QStringLiteral("inspect_word_structure");
    sDoc.title = QStringLiteral("Читать DOCX");
    sDoc.targetKey = docxPath;
    AiPlanStep sDocFollow;
    sDocFollow.stepId = QStringLiteral("review_doc_branch");
    sDocFollow.title = QStringLiteral("Выводы по DOCX");
    sDocFollow.dependsOn = {QStringLiteral("inspect_word_structure")};
    AiPlanStep sXls;
    sXls.stepId = QStringLiteral("inspect_excel_structure");
    sXls.title = QStringLiteral("Читать XLSX");
    sXls.targetKey = xlsxPath;
    runner.setDependencyPlanSteps({sDoc, sDocFollow, sXls});

    const AiAgentCommandResult startRes = runner.start(0, QStringLiteral("Сделай параллельный разбор"));
    QCOMPARE(startRes.accepted, true);
    QCOMPARE(runner.state(), AiAgentRunState::Completed);

    // Context budget & compaction checks
    QVERIFY(eventKinds.contains(QStringLiteral("context_budget_updated")));
    QVERIFY(eventKinds.contains(QStringLiteral("context_compacted")));
    QVERIFY(runner.compactionCount() >= 1);
    QCOMPARE(AiContextBudgetManager::areToolPairsBalanced(runner.messages()), true);

    // Parallel read batch & deterministic plan order checks
    QVERIFY(eventKinds.contains(QStringLiteral("parallel_batch_started")));
    QVERIFY(eventKinds.contains(QStringLiteral("parallel_batch_completed")));
    QCOMPARE(runner.parallelBatchesExecuted(), 1);
    QCOMPARE(runner.parallelReadsExecuted(), 2);
    QVERIFY(runner.toolTrace().size() >= 3);
    QCOMPARE(runner.toolTrace().at(0).toolName, QStringLiteral("inspect_word_structure"));
    QCOMPARE(runner.toolTrace().at(0).ok, true);
    QCOMPARE(runner.toolTrace().at(1).toolName, QStringLiteral("inspect_excel_structure"));
    QCOMPARE(runner.toolTrace().at(1).ok, true);

    // Specialist delegation checks (both allowed call and depth>=1 denial)
    QVERIFY(eventKinds.contains(QStringLiteral("specialist_started")));
    QVERIFY(eventKinds.contains(QStringLiteral("specialist_completed")));
    QCOMPARE(runner.specialistProposalRecords().size(), 1);
    QCOMPARE(runner.toolTrace().at(2).toolName, QStringLiteral("delegate_specialist"));
    QCOMPARE(runner.toolTrace().at(2).ok, true);

    AiSpecialistTaskRequest recursiveReq;
    recursiveReq.role = AiSpecialistRole::DrawingAnalyst;
    recursiveReq.prompt = QStringLiteral("Blocked nested delegation");
    recursiveReq.delegationDepth = 1;
    const AiSpecialistProposal blockedProp = runner.delegateToSpecialist(recursiveReq);
    QCOMPARE(blockedProp.denied, true);
    QCOMPARE(blockedProp.denialCode, QStringLiteral("recursive_delegation_forbidden"));

    // Selective DAG replanning invalidates DOCX branch while keeping XLSX branch Done
    const QStringList invalidated = runner.replanDependencyTarget(docxPath);
    QCOMPARE(invalidated, QStringList({QStringLiteral("inspect_word_structure"), QStringLiteral("review_doc_branch")}));
    QVERIFY(eventKinds.contains(QStringLiteral("plan_replanned")));
    QCOMPARE(runner.replanCount(), 1);
    QCOMPARE(runner.dependencyPlan().step(QStringLiteral("inspect_word_structure")).status, AiPlanStepStatus::Invalidated);
    QCOMPARE(runner.dependencyPlan().step(QStringLiteral("review_doc_branch")).status, AiPlanStepStatus::Invalidated);
    QCOMPARE(runner.dependencyPlan().step(QStringLiteral("inspect_excel_structure")).status, AiPlanStepStatus::Done);

    // Cancellation path on WaitingInput run
    AiRecordedTurn askT;
    askT.responseId = QStringLiteral("app02_ask");
    askT.response.ok = true;
    askT.response.toolCalls = {AiToolCall{QStringLiteral("a1"), QStringLiteral("ask_user_options"),
        QJsonObject{{QStringLiteral("question"), QStringLiteral("Утвердить?")},
                    {QStringLiteral("options"), QJsonArray{QStringLiteral("Да")}}},
        false, QString()}};
    askT.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QString()}};
    AiAgentRunner cancelRunner(runCtx, AiAgentRunnerConfig{},
                               AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{askT}), {}, {}});
    QCOMPARE(cancelRunner.start(0, QStringLiteral("Жди")).accepted, true);
    QCOMPARE(cancelRunner.state(), AiAgentRunState::WaitingInput);
    QCOMPARE(cancelRunner.cancel(cancelRunner.stateVersion()).accepted, true);
    QCOMPARE(cancelRunner.state(), AiAgentRunState::Cancelled);

    // Regression checks for APP02 chat bugs:
    // (a) Lean default schema groups on plain prompt (no forced word/excel/dwg_analysis/expertise_pdf bloat)
    // (b) ask_user_options normalization for object choices, alias keys ("choices"), and allow_multiple
    // (c) _turn_reasoning preserved on tool-call assistant turns & emitted in assistant_turn + completed events
    // (d) _vision_images base64 stripped from role:"tool" messages sent back to LLM
    AiRecordedTurn regTurn1;
    regTurn1.responseId = QStringLiteral("reg_t1");
    regTurn1.response.ok = true;
    regTurn1.response.reasoning = QStringLiteral("Проверяю параметры через get_context");
    regTurn1.response.content = QStringLiteral("Промежуточный текст: проверяю контекст.");
    regTurn1.response.toolCalls = {
        AiToolCall{QStringLiteral("c1"), QStringLiteral("get_context"), QJsonObject{}, false, QString()}
    };
    regTurn1.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                        {QStringLiteral("content"), regTurn1.response.content}};

    AiRecordedTurn regAskObj;
    regAskObj.responseId = QStringLiteral("reg_ask_obj");
    regAskObj.response.ok = true;
    regAskObj.response.reasoning = QStringLiteral("Нужен выбор пользователя");
    regAskObj.response.content = QStringLiteral("Пожалуйста, выберите варианты ниже:");
    regAskObj.response.toolCalls = {
        AiToolCall{QStringLiteral("a_obj"), QStringLiteral("ask_user_options"),
                   QJsonObject{
                       {QStringLiteral("question"), QStringLiteral("Какие листы включить?")},
                       {QStringLiteral("allow_multiple"), true},
                       {QStringLiteral("choices"), QJsonArray{
                           QJsonObject{{QStringLiteral("label"), QStringLiteral("Вариант 1")}},
                           QJsonObject{{QStringLiteral("title"), QStringLiteral("Вариант 2")}}
                       }}
                   },
                   false, QString()}
    };
    regAskObj.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                         {QStringLiteral("content"), regAskObj.response.content}};

    AiRecordedTurn regDone;
    regDone.responseId = QStringLiteral("reg_done");
    regDone.response.ok = true;
    regDone.response.reasoning = QStringLiteral("Финальное рассуждение");
    regDone.response.content = QStringLiteral("Выбор подтверждён и обработан.");
    regDone.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                       {QStringLiteral("content"), regDone.response.content}};

    const AiRunContext regRunCtx = AiRunContext::create(
        QStringLiteral("interactive_chat"),
        AiToolExecutionContext::makeReadOnly(QStringLiteral("interactive_chat"), false));
    auto regTransport = std::make_shared<AiRecordedLlmTransport>(
        QList<AiRecordedTurn>{regTurn1, regAskObj, regDone});
    AiAgentRunner regRunner(regRunCtx, AiAgentRunnerConfig{}, AiAgentRunnerDeps{&svc, regTransport, {}, {}});
    QList<AiAgentEvent> regEvents;
    regRunner.addObserver(guard, [&](const AiAgentEvent &ev) { regEvents << ev; });
    QCOMPARE(regRunner.start(0, QStringLiteral("Обычный вопрос без файлов")).accepted, true);
    QCOMPARE(regRunner.state(), AiAgentRunState::WaitingInput);
    QCOMPARE(regRunner.pendingOptions(), QStringList({QStringLiteral("Вариант 1"), QStringLiteral("Вариант 2")}));
    QVERIFY(regTransport->recordedRequests().first().tools.size() < 25);

    bool sawWaitingMulti = false;
    bool sawAssistantReasoning = false;
    for (const AiAgentEvent &ev : regEvents) {
        if (ev.kind == QLatin1String("assistant_turn") &&
            ev.payload.value(QStringLiteral("reasoning")).toString() == QStringLiteral("Проверяю параметры через get_context")) {
            sawAssistantReasoning = true;
        }
        if (ev.kind == QLatin1String("waiting_input") &&
            ev.payload.value(QStringLiteral("allow_multiple")).toBool()) {
            sawWaitingMulti = true;
        }
    }
    QVERIFY(sawAssistantReasoning);
    QVERIFY(sawWaitingMulti);

    bool preservedTurnReasoning = false;
    for (const QJsonValue &mv : regRunner.messages()) {
        const QJsonObject mo = mv.toObject();
        if (mo.value(QStringLiteral("role")).toString() == QLatin1String("assistant") &&
            mo.value(QStringLiteral("_turn_reasoning")).toString() == QStringLiteral("Проверяю параметры через get_context")) {
            preservedTurnReasoning = true;
        }
    }
    QVERIFY(preservedTurnReasoning);

    QCOMPARE(regRunner.answer(regRunner.stateVersion(), QStringLiteral("Вариант 1")).accepted, true);
    QCOMPARE(regRunner.state(), AiAgentRunState::Completed);

    // Verify _vision_images base64 is stripped from tool payloads sent to LLM (never explodes tokens)
    const QString b64Png = tmp.filePath(QStringLiteral("app02_sample.png"));
    QFile imgFile(b64Png);
    QVERIFY(imgFile.open(QIODevice::WriteOnly));
    // Valid 1x1 PNG
    QImage px(1, 1, QImage::Format_RGB32);
    px.fill(Qt::red);
    QVERIFY(px.save(&imgFile, "PNG"));
    imgFile.close();

    AiRecordedTurn visTurn;
    visTurn.responseId = QStringLiteral("vis_t1");
    visTurn.response.ok = true;
    visTurn.response.toolCalls = {
        AiToolCall{QStringLiteral("v1"), QStringLiteral("inspect_document_images"),
                   QJsonObject{{QStringLiteral("image_path"), b64Png}}, false, QString()}
    };
    visTurn.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                       {QStringLiteral("content"), QString()}};
    AiRecordedTurn visDone;
    visDone.responseId = QStringLiteral("vis_t2");
    visDone.response.ok = true;
    visDone.response.content = QStringLiteral("Изображение проверено.");
    visDone.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                       {QStringLiteral("content"), visDone.response.content}};
    AiAgentRunner visRunner(
        regRunCtx, AiAgentRunnerConfig{},
        AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{visTurn, visDone}), {}, {}});
    QCOMPARE(visRunner.start(0, QStringLiteral("Посмотри картинку")).accepted, true);
    QCOMPARE(visRunner.state(), AiAgentRunState::Completed);
    bool checkedToolMsg = false;
    for (const QJsonValue &mv : visRunner.messages()) {
        const QJsonObject mo = mv.toObject();
        if (mo.value(QStringLiteral("role")).toString() == QLatin1String("tool")) {
            checkedToolMsg = true;
            const QString toolContent = mo.value(QStringLiteral("content")).toString();
            QVERIFY(!toolContent.contains(QStringLiteral("_vision_images")));
            QVERIFY(!toolContent.contains(QStringLiteral("iVBORw0")));
        }
    }
    QVERIFY(checkedToolMsg);
}

void tst_AiAgentRuntime::testApp03SchedulerCheckpointRecoveryAndPlanStagingVerification()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    // 1. Scheduler checkpoint persistence & resumption across restarts
    const QString schedFile = tmp.filePath(QStringLiteral("schedules.json"));
    const QString cpDir = tmp.filePath(QStringLiteral("checkpoints"));
    {
        AiSchedulerManager sched(nullptr, schedFile);
        sched.setCheckpointStorageDir(cpDir);

        AiRunCheckpoint cpWait;
        cpWait.runId = QStringLiteral("sched_run_app03_1");
        cpWait.sessionId = QStringLiteral("sess_app03_1");
        cpWait.channel = QStringLiteral("scheduled_task");
        cpWait.scheduledTaskId = QStringLiteral("task_1");
        cpWait.state = AiAgentRunState::WaitingInput;
        cpWait.stateVersion = 3;
        cpWait.stepCount = 2;
        cpWait.pendingQuestion = QStringLiteral("Утвердить отправку отчёта?");
        cpWait.pendingOptions = {QStringLiteral("Да"), QStringLiteral("Нет")};
        QVERIFY2(sched.saveRunCheckpoint(cpWait, &err), qPrintable(err));

        // Unknown future schema v99 checkpoint must stay read-only and refuse resume
        AiRunCheckpoint cpFuture;
        cpFuture.runId = QStringLiteral("sched_run_app03_v99");
        cpFuture.sessionId = QStringLiteral("sess_v99");
        cpFuture.state = AiAgentRunState::WaitingApproval;
        cpFuture.checkpointVersion = 99;
        AiRunCheckpointStore cpStore(cpDir);
        QVERIFY2(cpStore.saveCheckpointAtomic(cpFuture, &err), qPrintable(err));
        QFile futFile(cpStore.checkpointFilePath(cpFuture.runId));
        QVERIFY(futFile.open(QIODevice::ReadOnly));
        QJsonObject futObj = QJsonDocument::fromJson(futFile.readAll()).object();
        futFile.close();
        futObj.insert(QStringLiteral("checkpoint_version"), 99);
        QVERIFY(futFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        futFile.write(QJsonDocument(futObj).toJson());
        futFile.close();
    }

    // Reload cleanly in a second AiSchedulerManager instance
    AiSchedulerManager schedReloaded(nullptr, schedFile);
    schedReloaded.setCheckpointStorageDir(cpDir);
    QCOMPARE(schedReloaded.listAllCheckpoints().size(), 2);
    const QList<AiRunCheckpoint> waiting = schedReloaded.listWaitingCheckpoints();
    QCOMPARE(waiting.size(), 2);

    const QJsonObject cpToolRes = schedReloaded.executeTool(QJsonObject{{QStringLiteral("action"), QStringLiteral("list_checkpoints")}});
    QCOMPARE(cpToolRes.value(QStringLiteral("ok")).toBool(), true);
    QCOMPARE(cpToolRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("waiting_count")).toInt(), 2);

    // Resuming future unknown v99 checkpoint fails cleanly
    const AiRunContext validCtx = AiRunContext::create(
        QStringLiteral("scheduler"),
        AiToolExecutionContext::makeReadOnly(QStringLiteral("scheduler"), false));
    QCOMPARE(schedReloaded.resumeWaitingCheckpoint(QStringLiteral("sched_run_app03_v99"), validCtx, nullptr, &err), false);
    QVERIFY(!err.isEmpty());

    // Cancelled context refuses resume even for valid v2 checkpoint
    AiRunContext cancelledCtx = AiRunContext::create(
        QStringLiteral("scheduler"),
        AiToolExecutionContext::makeReadOnly(QStringLiteral("scheduler"), false));
    cancelledCtx.cancel();
    QCOMPARE(schedReloaded.resumeWaitingCheckpoint(QStringLiteral("sched_run_app03_1"), cancelledCtx, nullptr, &err), false);

    // Valid context resumes waiting checkpoint and emits signal
    QString resumedRunId;
    QObject::connect(&schedReloaded, &AiSchedulerManager::checkpointResumeRequested,
                     &schedReloaded, [&](const QString &rid, const QString &) { resumedRunId = rid; });
    AiRunCheckpoint resumed;
    QVERIFY2(schedReloaded.resumeWaitingCheckpoint(QStringLiteral("sched_run_app03_1"), validCtx, &resumed, &err), qPrintable(err));
    QCOMPARE(resumedRunId, QStringLiteral("sched_run_app03_1"));
    QCOMPARE(resumed.pendingQuestion, QStringLiteral("Утвердить отправку отчёта?"));
}

void tst_AiAgentRuntime::testOrch02ProjectTeamGipOrchestratorIsolationAndAssembly()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    // Locate synthetic house_2f_pilot project_twin.example.json without modifying repo files
    QString srcTwin = QFINDTESTDATA("../examples/house_2f_pilot/00_Brief/project_twin.example.json");
    if (srcTwin.isEmpty() || !QFile::exists(srcTwin)) {
        const QStringList candidates = {
            QDir::current().filePath(QStringLiteral("examples/house_2f_pilot/00_Brief/project_twin.example.json")),
            QDir::current().filePath(QStringLiteral("../examples/house_2f_pilot/00_Brief/project_twin.example.json")),
            QDir::current().filePath(QStringLiteral("../../examples/house_2f_pilot/00_Brief/project_twin.example.json")),
            QDir::current().filePath(QStringLiteral("../../../examples/house_2f_pilot/00_Brief/project_twin.example.json"))
        };
        for (const QString &c : candidates) {
            if (QFile::exists(c)) {
                srcTwin = c;
                break;
            }
        }
    }
    QVERIFY2(!srcTwin.isEmpty() && QFile::exists(srcTwin), "Missing examples/house_2f_pilot/00_Brief/project_twin.example.json");

    const QString briefDir = tmp.filePath(QStringLiteral("00_Brief"));
    QVERIFY(QDir().mkpath(briefDir));
    const QString copyTwinPath = QDir(briefDir).filePath(QStringLiteral("project_twin.json"));
    QVERIFY(QFile::copy(srcTwin, copyTwinPath));

    AiBuildingIr loadedIr;
    QVERIFY2(AiBuildingIr::loadFromFile(copyTwinPath, loadedIr, &err), qPrintable(err));
    const QString expectedSha = loadedIr.computeModelSha256();

    // 1. Agent tool schema, policy & read-only plan decomposition (`plan_project_team`)
    QVERIFY(AiToolAccessPolicy::hasCoreDescriptor(QStringLiteral("plan_project_team")));
    QVERIFY(AiToolAccessPolicy::descriptorForTool(QStringLiteral("plan_project_team")).readOnlyByDefault);

    AiAgentService svc;
    const QJsonObject planToolResp = svc.executeTool(
        QStringLiteral("plan_project_team"),
        QJsonObject{
            {QStringLiteral("user_goal"), QStringLiteral("Сквозной аудит АР/КР/ОВ-ЭОМ и нормоконтроль дома")},
            {QStringLiteral("file_path"), copyTwinPath}
        },
        AiToolExecutionContext::makeReadOnly(QStringLiteral("eval"), false));
    QVERIFY2(planToolResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(planToolResp.value(QStringLiteral("error")).toString()));
    const QJsonObject planRes = planToolResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(planRes.value(QStringLiteral("ir_sha256")).toString(), expectedSha);
    const QJsonArray planTasks = planRes.value(QStringLiteral("tasks")).toArray();
    QCOMPARE(planTasks.size(), 4);
    QCOMPARE(planTasks.at(0).toObject().value(QStringLiteral("discipline_code")).toString(), QStringLiteral("AR"));
    QCOMPARE(planTasks.at(1).toObject().value(QStringLiteral("discipline_code")).toString(), QStringLiteral("KR"));
    QCOMPARE(planTasks.at(2).toObject().value(QStringLiteral("discipline_code")).toString(), QStringLiteral("MEP"));
    QCOMPARE(planTasks.at(3).toObject().value(QStringLiteral("discipline_code")).toString(), QStringLiteral("NORM"));
    QCOMPARE(planTasks.at(3).toObject().value(QStringLiteral("depends_on_task_ids")).toArray().size(), 3);

    // 2. Full Project Team orchestration: isolated short contexts, read-only tool calls + blocked write + summary
    QMap<AiSpecialistRole, std::shared_ptr<AiRecordedLlmTransport>> transportsByRole;
    const QString blockedXlsxPath = tmp.filePath(QStringLiteral("forbidden_spec.xlsx"));

    auto makeTurn = [](const QString &rid, const QString &content, const QList<AiToolCall> &calls = {}) {
        AiRecordedTurn t;
        t.responseId = rid;
        t.response.ok = true;
        t.response.usage = AiTokenUsage{140, 45, 0, 185, 0.015};
        t.response.content = content;
        t.response.toolCalls = calls;
        t.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), content}
        };
        return t;
    };

    transportsByRole[AiSpecialistRole::DisciplineAr] = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
        makeTurn(QStringLiteral("ar_1"),
                 QStringLiteral("{\"summary\":\"АР: планировка и открывания дверей 1-2 этажей проверены по project_twin.\",\"findings_count\":2,\"proposed_actions\":[{\"action\":\"Проверить отметку подоконника ОС-1\",\"target\":\"L1/A-B\"}]}")),
    });

    transportsByRole[AiSpecialistRole::DisciplineKr] = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
        makeTurn(QStringLiteral("kr_1"), QString(), {
            AiToolCall{QStringLiteral("kr_c1"), QStringLiteral("run_engineering_calc"),
                       QJsonObject{{QStringLiteral("procedure"), QStringLiteral("beam_sizing")},
                                   {QStringLiteral("inputs"), QJsonObject{{QStringLiteral("span_m"), 6.0}, {QStringLiteral("q_kn_m"), 18.0}}}},
                       false, QString()}
        }),
        makeTurn(QStringLiteral("kr_2"),
                 QStringLiteral("{\"summary\":\"КР: подбор балки выполнен (предварительный подбор; требует проверки конструктором/МКЭ).\",\"findings_count\":1,\"proposed_actions\":[{\"action\":\"Уточнить расчёт прогона КР-2\",\"target\":\"axis_2\"}]}"))
    });

    transportsByRole[AiSpecialistRole::DisciplineMep] = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
        makeTurn(QStringLiteral("mep_1"), QString(), {
            AiToolCall{QStringLiteral("mep_c1"), QStringLiteral("run_engineering_calc"),
                       QJsonObject{{QStringLiteral("procedure"), QStringLiteral("heat_loss_radiators")},
                                   {QStringLiteral("inputs"), QJsonObject{
                                       {QStringLiteral("wall_area_m2"), 24.0},
                                       {QStringLiteral("R_wall"), 3.2},
                                       {QStringLiteral("t_inside_c"), 20.0},
                                       {QStringLiteral("t_outside_c"), -26.0}
                                   }}},
                       false, QString()},
            AiToolCall{QStringLiteral("mep_evil"), QStringLiteral("build_excel_pro"),
                       QJsonObject{{QStringLiteral("output_path"), blockedXlsxPath}},
                       false, QString()}
        }),
        makeTurn(QStringLiteral("mep_2"),
                 QStringLiteral("{\"summary\":\"ЭОМ/ОВ/ВК: теплопотери и нагрузки проверены, попытка прямой записи пресечена.\",\"findings_count\":2,\"proposed_actions\":[{\"action\":\"Установить 6 секций радиаторов в гостиной\",\"target\":\"R101\"}]}"))
    });

    transportsByRole[AiSpecialistRole::NormController] = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
        makeTurn(QStringLiteral("norm_1"),
                 QStringLiteral("{\"summary\":\"Нормоконтроль: замечания АР/КР/ЭОМ-ОВ-ВК сведены, ссылки СП актуальны.\",\"findings_count\":2,\"proposed_actions\":[{\"action\":\"Синхронизировать штампы комплекта перед выпуском\",\"target\":\"project_twin.json\"}]}"))
    });

    AiProjectTeamRequest teamReq;
    teamReq.userGoal = QStringLiteral("Проверить двухэтажный жилой дом по всем разделам (АР, КР, ЭОМ/ОВ/ВК, Нормоконтроль).");
    teamReq.twinFilePath = copyTwinPath;
    teamReq.totalBudget.maxModelRequests = 16;
    teamReq.totalBudget.maxToolCalls = 24;
    teamReq.totalBudget.maxCostUsd = 2.0;

    int planCallbackCount = 0;
    QStringList startedOrder;
    QStringList completedOrder;
    AiProjectTeamCallbacks callbacks;
    callbacks.onPlanReady = [&](const QList<AiProjectTeamTaskSpec> &plan, const QString &sha) {
        planCallbackCount = plan.size();
        QCOMPARE(sha, expectedSha);
    };
    callbacks.onSpecialistStarted = [&](const AiProjectTeamTaskSpec &task, int, int) {
        startedOrder << task.disciplineCode;
    };
    callbacks.onSpecialistCompleted = [&](const AiProjectTeamTaskSpec &task, const AiSpecialistProposal &, int, int) {
        completedOrder << task.disciplineCode;
    };

    AiSpecialistDelegator delegator;
    const AiProjectTeamReport report = delegator.runProjectTeam(
        teamReq, &svc, nullptr,
        [&](AiSpecialistRole role, const AiProjectTeamTaskSpec &) {
            return transportsByRole.value(role);
        },
        callbacks);

    QVERIFY2(report.ok, qPrintable(report.error));
    QVERIFY(!report.partial);
    QVERIFY(!report.cancelled);
    QCOMPARE(planCallbackCount, 4);
    QCOMPARE(startedOrder, QStringList({QStringLiteral("AR"), QStringLiteral("KR"), QStringLiteral("MEP"), QStringLiteral("NORM")}));
    QCOMPARE(completedOrder, QStringList({QStringLiteral("AR"), QStringLiteral("KR"), QStringLiteral("MEP"), QStringLiteral("NORM")}));
    QCOMPARE(report.completedDisciplines, 4);
    QCOMPARE(report.failedDisciplines, 0);
    QCOMPARE(report.totalFindings, 7);
    QCOMPARE(report.totalBlockedWriteAttempts, 1);
    QVERIFY(!QFile::exists(blockedXlsxPath));
    QCOMPARE(report.consolidatedActions.size(), 4);
    QCOMPARE(report.budgetAfter.usedModelRequests, 6);
    QVERIFY(report.twinDigestTokens > 0);
    QVERIFY(report.finalSummaryMarkdown.contains(expectedSha.left(12)));
    QVERIFY(report.finalSummaryMarkdown.contains(QStringLiteral("АР")));
    QVERIFY(report.finalSummaryMarkdown.contains(QStringLiteral("КР")));
    QVERIFY(report.finalSummaryMarkdown.contains(QStringLiteral("ЭОМ/ОВ/ВК")));
    QVERIFY(report.finalSummaryMarkdown.contains(QStringLiteral("Нормоконтролёр")));

    // Verify isolated short contexts: each sub-agent started with only [system, user] (never accumulated peer chats)
    for (auto it = transportsByRole.cbegin(); it != transportsByRole.cend(); ++it) {
        const auto &recReqs = it.value()->recordedRequests();
        QVERIFY(!recReqs.isEmpty());
        const QJsonArray firstMsgs = recReqs.first().messages;
        QCOMPARE(firstMsgs.size(), 2);
        const QString sysText = firstMsgs.at(0).toObject().value(QStringLiteral("content")).toString();
        QVERIFY(sysText.contains(QStringLiteral("ТОЛЬКО ЧТЕНИЕ")));
        QVERIFY(sysText.contains(QStringLiteral("Project Twin")));
    }
    // NormController received compact digest of earlier discipline summaries
    const QString normUserPrompt = transportsByRole[AiSpecialistRole::NormController]
                                       ->recordedRequests().first().messages.at(1).toObject().value(QStringLiteral("content")).toString();
    QVERIFY(normUserPrompt.contains(QStringLiteral("[AR /")));
    QVERIFY(normUserPrompt.contains(QStringLiteral("[KR /")));
    QVERIFY(normUserPrompt.contains(QStringLiteral("[MEP /")));

    // 3. Error / boundary / budget / cancellation guards
    AiProjectTeamRequest missingTwinReq = teamReq;
    missingTwinReq.twinFilePath = tmp.filePath(QStringLiteral("missing_twin.json"));
    const AiProjectTeamReport missingRep = delegator.runProjectTeam(
        missingTwinReq, &svc, transportsByRole[AiSpecialistRole::DisciplineAr]);
    QVERIFY(!missingRep.ok);
    QVERIFY(!missingRep.error.isEmpty());
    QVERIFY(missingRep.proposals.isEmpty());

    AiProjectTeamRequest depthReq = teamReq;
    depthReq.delegationDepth = 1;
    const AiProjectTeamReport depthRep = delegator.runProjectTeam(
        depthReq, &svc, transportsByRole[AiSpecialistRole::DisciplineAr]);
    QVERIFY(!depthRep.ok);
    QVERIFY(depthRep.error.contains(QStringLiteral("depth=1")));

    // Budget exhaustion stops cleanly mid-team with partial progress
    AiProjectTeamRequest tightBudgetReq = teamReq;
    tightBudgetReq.totalBudget.maxModelRequests = 1;
    auto arTightTx = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
        makeTurn(QStringLiteral("tight_1"), QStringLiteral("{\"summary\":\"АР ОК\",\"findings_count\":1,\"proposed_actions\":[]}"))
    });
    const AiProjectTeamReport tightRep = delegator.runProjectTeam(tightBudgetReq, &svc, arTightTx);
    QVERIFY(!tightRep.ok);
    QVERIFY(tightRep.partial);
    QCOMPARE(tightRep.completedDisciplines, 1);
    QVERIFY(tightRep.failedDisciplines >= 1);
    QCOMPARE(tightRep.proposals.at(1).denialCode, QStringLiteral("parent_budget_exhausted"));

    // Pre-cancelled run stops cleanly before starting any specialist
    AiProjectTeamRequest cancelReq = teamReq;
    cancelReq.cancelToken = std::make_shared<std::atomic_bool>(true);
    const AiProjectTeamReport cancelRep = delegator.runProjectTeam(cancelReq, &svc, arTightTx);
    QVERIFY(!cancelRep.ok);
    QVERIFY(cancelRep.cancelled);
    QCOMPARE(cancelRep.completedDisciplines, 0);
}

void tst_AiAgentRuntime::testP02DeliveryStatusesPerTargetLedgerStalePdfAndZeroLimit()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AiAgentService svc;
    const QString workDir = tmp.path();

    auto makeCtx = [&]() {
        AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic();
        ctx.fileBoundary.enforceBoundaries = true;
        ctx.fileBoundary.allowedReadRoots = {workDir};
        ctx.fileBoundary.allowedWriteRoots = {workDir};
        ctx.fileBoundary.workspaceOutputRoot = workDir;
        ctx.fileBoundary.tempWorkingRoot = workDir;
        return AiRunContext::create(QStringLiteral("eval"), ctx, QStringLiteral("p02"), QStringLiteral("p02"), QStringLiteral("p02"));
    };
    auto textTurn = [](const QString &id, const QString &content) {
        AiRecordedTurn t;
        t.responseId = id;
        t.response.ok = true;
        t.response.content = content;
        t.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), content}
        };
        return t;
    };
    auto toolTurn = [](const QString &id, const QList<AiToolCall> &calls) {
        AiRecordedTurn t;
        t.responseId = id;
        t.response.ok = true;
        t.response.toolCalls = calls;
        t.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()}
        };
        return t;
    };

    // 1. All 6 AiRunDeliveryStatus values from classifyDeliveryStatus
    {
        AiTargetVerificationLedger empty;
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(empty, true, false, false, false, false),
                 AiRunDeliveryStatus::Answer);
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(empty, true, false, true, false, false),
                 AiRunDeliveryStatus::Draft);
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(empty, true, true, false, false, false),
                 AiRunDeliveryStatus::Waiting);
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(empty, false, false, false, false, false),
                 AiRunDeliveryStatus::Error);

        AiTargetVerificationLedger mixed;
        AiEditVerificationOutcome okOut;
        okOut.passed = true;
        okOut.status = QStringLiteral("verified");
        mixed.recordVerification(tmp.filePath(QStringLiteral("b.txt")), QStringLiteral("rev_b"), QStringLiteral("t"), okOut);
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(mixed, true, false, false, true, false),
                 AiRunDeliveryStatus::VerifiedDelivery);
        mixed.recordToolFailure(tmp.filePath(QStringLiteral("a.txt")), QStringLiteral("t"), QStringLiteral("tool_failed"), QStringLiteral("boom"));
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(mixed, true, false, false, true, false),
                 AiRunDeliveryStatus::PartialResult);
    }

    // 2. Empty output -> Failed + Error
    {
        AiAgentRunnerDeps deps;
        deps.toolService = &svc;
        deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            textTurn(QStringLiteral("p02_empty"), QString())
        });
        AiAgentRunner r(makeCtx(), AiAgentRunnerConfig{}, deps);
        r.start(0, QStringLiteral("Сделай что-нибудь"));
        QCOMPARE(r.state(), AiAgentRunState::Failed);
        QCOMPARE(r.deliveryStatus(), AiRunDeliveryStatus::Error);
    }

    // 3. Mutating tool failure + "Готово!" text -> Failed + Error
    {
        const QString badOut = tmp.filePath(QStringLiteral("missing_src_out.xlsx"));
        AiToolCall badCall{
            QStringLiteral("tc_fail"),
            QStringLiteral("edit_excel_document"),
            QJsonObject{{QStringLiteral("file_path"), tmp.filePath(QStringLiteral("nonexistent.xlsx"))},
                        {QStringLiteral("output_path"), badOut},
                        {QStringLiteral("edit_cells"), QJsonArray{}}},
            false, QString()
        };
        AiAgentRunnerDeps deps;
        deps.toolService = &svc;
        deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            toolTurn(QStringLiteral("p02_f1"), {badCall}),
            textTurn(QStringLiteral("p02_f2"), QStringLiteral("Готово! Файл успешно обновлён."))
        });
        AiAgentRunner r(makeCtx(), AiAgentRunnerConfig{}, deps);
        r.start(0, QStringLiteral("Обнови Excel"));
        QCOMPARE(r.state(), AiAgentRunState::Failed);
        QCOMPARE(r.deliveryStatus(), AiRunDeliveryStatus::Error);
        QVERIFY(r.verificationLedger().hasAnyFailure());
    }

    // 4. Error on target A then Success on target B must NOT clear A's failure!
    //    Repaired A on a new turn -> Completed + VerifiedDelivery.
    {
        const QString docA = tmp.filePath(QStringLiteral("doc_A.docx"));
        const QString docB = tmp.filePath(QStringLiteral("doc_B.docx"));
        QString err;
        QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                     docA, QStringLiteral("Test"),
                     QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("A content")}}},
                     &err), qPrintable(err));
        QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                     docB, QStringLiteral("Test"),
                     QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("B content")}}},
                     &err), qPrintable(err));

        auto makeInspectCall = [](const QString &id, const QString &path) {
            return AiToolCall{id, QStringLiteral("inspect_word_structure"),
                              QJsonObject{{QStringLiteral("file_path"), path}}, false, QString()};
        };
        AiAgentRunnerDeps deps;
        deps.toolService = &svc;
        deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            toolTurn(QStringLiteral("ab_1"), {makeInspectCall(QStringLiteral("cA"), docA)}),
            toolTurn(QStringLiteral("ab_2"), {makeInspectCall(QStringLiteral("cB"), docB)}),
            textTurn(QStringLiteral("ab_3"), QStringLiteral("Обе правки готовы!"))
        });
        deps.editVerificationGate = [&](const QString &, const QJsonObject &args, const QJsonObject &) {
            AiEditVerificationOutcome out;
            const QString fp = args.value(QStringLiteral("file_path")).toString();
            if (fp.endsWith(QLatin1String("doc_A.docx"))) {
                out.passed = false;
                out.status = QStringLiteral("rejected_zero_effect");
                out.failedChecks << QStringLiteral("A unchanged");
            } else {
                out.passed = true;
                out.status = QStringLiteral("verified");
                out.afterSha256 = AiEditSelfVerificationGate::computeFileSha256Hex(fp);
                out.verifiedChecks << QStringLiteral("B ok");
            }
            return out;
        };
        AiAgentRunner r(makeCtx(), AiAgentRunnerConfig{}, deps);
        r.start(0, QStringLiteral("Проверь A и B"));
        QCOMPARE(r.state(), AiAgentRunState::Failed);
        QCOMPARE(r.deliveryStatus(), AiRunDeliveryStatus::PartialResult);
        QVERIFY(r.verificationLedger().findLatest(docA) != nullptr);
        QCOMPARE(r.verificationLedger().findLatest(docA)->outcome.passed, false);
        QVERIFY(r.verificationLedger().findLatest(docB) != nullptr);
        QCOMPARE(r.verificationLedger().findLatest(docB)->outcome.passed, true);

        // Now repair A -> both verified -> Completed + VerifiedDelivery
        bool aRepaired = false;
        AiAgentRunnerDeps depsRepaired;
        depsRepaired.toolService = &svc;
        depsRepaired.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            toolTurn(QStringLiteral("rep_1"), {makeInspectCall(QStringLiteral("cA1"), docA)}),
            toolTurn(QStringLiteral("rep_2"), {makeInspectCall(QStringLiteral("cB"), docB)}),
            toolTurn(QStringLiteral("rep_3"), {makeInspectCall(QStringLiteral("cA2"), docA)}),
            textTurn(QStringLiteral("rep_4"), QStringLiteral("Обе цели подтверждены."))
        });
        depsRepaired.editVerificationGate = [&](const QString &, const QJsonObject &args, const QJsonObject &) {
            AiEditVerificationOutcome out;
            const QString fp = args.value(QStringLiteral("file_path")).toString();
            if (fp.endsWith(QLatin1String("doc_A.docx")) && !aRepaired) {
                aRepaired = true;
                out.passed = false;
                out.status = QStringLiteral("rejected_zero_effect");
                return out;
            }
            out.passed = true;
            out.status = QStringLiteral("verified");
            out.afterSha256 = AiEditSelfVerificationGate::computeFileSha256Hex(fp);
            return out;
        };
        AiAgentRunner rFixed(makeCtx(), AiAgentRunnerConfig{}, depsRepaired);
        rFixed.start(0, QStringLiteral("Почини A после ошибки"));
        QCOMPARE(rFixed.state(), AiAgentRunState::Completed);
        QCOMPARE(rFixed.deliveryStatus(), AiRunDeliveryStatus::VerifiedDelivery);
    }

    // 5. Stale PDF after upstream DWG changed on disk -> AiAgentRunState::Stale
    {
        const QString dwgFile = tmp.filePath(QStringLiteral("plan_p02.dwg"));
        const QString pdfFile = tmp.filePath(QStringLiteral("album_p02.pdf"));
        auto writeBytes = [](const QString &p, const QByteArray &data) {
            QFile f(p);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            return f.write(data) == data.size();
        };
        QVERIFY(writeBytes(dwgFile, QByteArray("DWG_REV_1")));
        QVERIFY(writeBytes(pdfFile, QByteArray("PDF_REV_1")));

        AiTargetVerificationLedger ledger;
        AiEditVerificationOutcome okPdf;
        okPdf.passed = true;
        okPdf.status = QStringLiteral("verified");
        okPdf.afterSha256 = AiEditSelfVerificationGate::computeFileSha256Hex(pdfFile);
        ledger.recordVerification(pdfFile, okPdf.afterSha256, QStringLiteral("publish_dwg_album"), okPdf);
        ledger.registerDependency(pdfFile, dwgFile);
        ledger.refreshStaleness();
        QVERIFY(!ledger.hasAnyStale());

        // Mutate upstream DWG without updating PDF
        QVERIFY(writeBytes(dwgFile, QByteArray("DWG_REV_2_MODIFIED")));
        ledger.refreshStaleness();
        QVERIFY(ledger.hasAnyStale());
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(ledger, true, false, false, true, false),
                 AiRunDeliveryStatus::Error);
        QVERIFY(ledger.findLatest(pdfFile)->staleReason.contains(QStringLiteral("upstream_changed")));

        // End-to-end through AiAgentRunner: verify derived artifact, then mutate upstream dwgFile before final "Готово!"
        QVERIFY(writeBytes(dwgFile, QByteArray("DWG_REV_E2E_1")));
        const QString derivedDoc = tmp.filePath(QStringLiteral("derived_report.docx"));
        const QString secondDoc = tmp.filePath(QStringLiteral("second_check.docx"));
        QString e2eErr;
        QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                     derivedDoc, QStringLiteral("Derived"),
                     QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("Derived from DWG")}}},
                     &e2eErr), qPrintable(e2eErr));
        QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                     secondDoc, QStringLiteral("Second"),
                     QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("Trigger upstream change")}}},
                     &e2eErr), qPrintable(e2eErr));

        AiAgentRunner *stalePtr = nullptr;
        AiAgentRunnerDeps staleDeps;
        staleDeps.toolService = &svc;
        staleDeps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            toolTurn(QStringLiteral("st_1"), {AiToolCall{QStringLiteral("stc1"), QStringLiteral("inspect_word_structure"),
                                                         QJsonObject{{QStringLiteral("file_path"), derivedDoc}}, false, QString()}}),
            toolTurn(QStringLiteral("st_2"), {AiToolCall{QStringLiteral("stc2"), QStringLiteral("inspect_word_structure"),
                                                         QJsonObject{{QStringLiteral("file_path"), secondDoc}}, false, QString()}}),
            textTurn(QStringLiteral("st_3"), QStringLiteral("Готово! Документ актуален."))
        });
        staleDeps.editVerificationGate = [&](const QString &, const QJsonObject &args, const QJsonObject &) {
            AiEditVerificationOutcome out;
            out.passed = true;
            out.status = QStringLiteral("verified");
            const QString fp = args.value(QStringLiteral("file_path")).toString();
            out.afterSha256 = AiEditSelfVerificationGate::computeFileSha256Hex(fp);
            if (fp == derivedDoc) {
                if (stalePtr) stalePtr->registerArtifactDependency(derivedDoc, dwgFile);
            } else {
                writeBytes(dwgFile, QByteArray("DWG_REV_E2E_2_NEWER"));
            }
            return out;
        };
        AiAgentRunner rStaleFinal(makeCtx(), AiAgentRunnerConfig{}, staleDeps);
        stalePtr = &rStaleFinal;
        rStaleFinal.start(0, QStringLiteral("Проверь производный документ после правки DWG"));
        QCOMPARE(rStaleFinal.state(), AiAgentRunState::Stale);
        QVERIFY(rStaleFinal.deliveryStatus() != AiRunDeliveryStatus::VerifiedDelivery);
    }

    // 6. Zero step limit (maxSteps = 0, "Без лимита") must execute multiple turns and increment step count
    {
        const QString doc = tmp.filePath(QStringLiteral("zero_lim.docx"));
        QString err;
        QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                     doc, QStringLiteral("Test"),
                     QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("Hello")}}},
                     &err), qPrintable(err));
        auto readCall = [&](const QString &id) {
            return AiToolCall{id, QStringLiteral("inspect_word_structure"),
                              QJsonObject{{QStringLiteral("file_path"), doc}}, false, QString()};
        };
        AiAgentRunnerConfig cfg;
        cfg.maxSteps = 0;
        AiAgentRunnerDeps deps;
        deps.toolService = &svc;
        deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            toolTurn(QStringLiteral("z1"), {readCall(QStringLiteral("zc1"))}),
            toolTurn(QStringLiteral("z2"), {readCall(QStringLiteral("zc2"))}),
            toolTurn(QStringLiteral("z3"), {readCall(QStringLiteral("zc3"))}),
            textTurn(QStringLiteral("z4"), QStringLiteral("Проверено за 3 шага."))
        });
        AiAgentRunner rZero(makeCtx(), cfg, deps);
        rZero.start(0, QStringLiteral("Три проверки без лимита"));
        QCOMPARE(rZero.state(), AiAgentRunState::Completed);
        QCOMPARE(rZero.currentStep(), 3);
        QCOMPARE(rZero.deliveryStatus(), AiRunDeliveryStatus::Answer);
    }

    // 7a. Universal copy-on-write lineage, non-destructive failed edit healing & rebuilt projection ("сделай скворечник" regression)
    {
        auto writeBytes = [](const QString &p, const QByteArray &data) {
            QFile f(p);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            return f.write(data) == data.size();
        };
        const QString dwg0 = tmp.filePath(QStringLiteral("birdhouse.dwg"));
        const QString dwg1 = tmp.filePath(QStringLiteral("birdhouse_geom_1.dwg"));
        const QString dwg2 = tmp.filePath(QStringLiteral("birdhouse_geom_2.dwg"));
        const QString pdf  = tmp.filePath(QStringLiteral("birdhouse.pdf"));
        QVERIFY(writeBytes(dwg0, QByteArray("DWG_BIRDHOUSE_V0")));

        AiTargetVerificationLedger ledger;
        auto markVerified = [&](const QString &path, const QString &tool) {
            AiEditVerificationOutcome ok;
            ok.passed = true;
            ok.status = QStringLiteral("verified");
            ok.afterSha256 = AiEditSelfVerificationGate::computeFileSha256Hex(path);
            ledger.recordVerification(path, ok.afterSha256, tool, ok);
        };

        // Step 1: initial DWG built & verified
        markVerified(dwg0, QStringLiteral("build_dwg_drawing"));
        QVERIFY(!ledger.hasAnyFailure());
        QVERIFY(!ledger.hasAnyStale());

        // Step 2: modify_dwg_geometry fails with schema error WITHOUT corrupting dwg0 on disk
        ledger.recordToolFailure(dwg0, QStringLiteral("modify_dwg_geometry"),
                                 QStringLiteral("schema_error"), QStringLiteral("unknown primitive op"));
        QVERIFY(ledger.hasAnyFailure());

        // Step 3: corrected modify_dwg_geometry produces copy-on-write dwg1 from dwg0 -> heals dwg0 & links lineage!
        QVERIFY(writeBytes(dwg1, QByteArray("DWG_BIRDHOUSE_V1")));
        markVerified(dwg1, QStringLiteral("modify_dwg_geometry"));
        bool isCol = false;
        ledger.recordArtifactInputs(
            dwg1,
            AiEditSelfVerificationGate::extractUpstreamDependencyPaths(
                dwg1, QJsonObject{{QStringLiteral("file_path"), dwg0}}, &isCol),
            isCol);
        QVERIFY(!isCol);
        QVERIFY2(!ledger.hasAnyFailure(), "Non-destructive failed edit on dwg0 must heal when successor dwg1 succeeds");
        QVERIFY(ledger.findLatest(dwg0) && ledger.findLatest(dwg0)->outcome.passed);
        ledger.refreshStaleness();
        QVERIFY2(!ledger.hasAnyStale(), "Copy-on-write successor dwg1 must NOT become stale from dwg0's earlier rejected call");

        // Step 4: export PDF v1 from dwg_path=dwg1 (tests canonical dwg_path extraction)
        QVERIFY(writeBytes(pdf, QByteArray("PDF_BIRDHOUSE_V1")));
        markVerified(pdf, QStringLiteral("export_dwg_pdf"));
        ledger.recordArtifactInputs(
            pdf,
            AiEditSelfVerificationGate::extractUpstreamDependencyPaths(
                pdf, QJsonObject{{QStringLiteral("dwg_path"), dwg1}, {QStringLiteral("output_path"), pdf}}, &isCol),
            isCol);
        ledger.refreshStaleness();
        QVERIFY(!ledger.hasAnyStale());

        // Step 5: second copy-on-write evolution dwg1 -> dwg2 makes PDF v1 genuinely stale (upstream_superseded_by)
        QVERIFY(writeBytes(dwg2, QByteArray("DWG_BIRDHOUSE_V2")));
        markVerified(dwg2, QStringLiteral("modify_dwg_geometry"));
        ledger.recordArtifactInputs(
            dwg2,
            AiEditSelfVerificationGate::extractUpstreamDependencyPaths(
                dwg2, QJsonObject{{QStringLiteral("file_path"), dwg1}}, &isCol),
            isCol);
        ledger.refreshStaleness();
        QVERIFY2(ledger.hasAnyStale(), "PDF v1 must be flagged stale when upstream dwg1 is superseded by dwg2");
        QVERIFY(ledger.findLatest(pdf)->staleReason.contains(QStringLiteral("upstream_superseded_by:")));

        // Step 6: rebuilding PDF v2 from dwg2 replaces old dwg1 dependency and clears staleness!
        QVERIFY(writeBytes(pdf, QByteArray("PDF_BIRDHOUSE_V2_FRESH")));
        markVerified(pdf, QStringLiteral("export_dwg_pdf"));
        ledger.recordArtifactInputs(
            pdf,
            AiEditSelfVerificationGate::extractUpstreamDependencyPaths(
                pdf, QJsonObject{{QStringLiteral("dwg_path"), dwg2}, {QStringLiteral("output_path"), pdf}}, &isCol),
            isCol);
        ledger.refreshStaleness();
        QVERIFY2(!ledger.hasAnyStale(), "Rebuilt PDF v2 bound to dwg2 must NOT remain stale from superseded dwg1");
        QVERIFY(!ledger.hasAnyFailure());
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(ledger, true, false, false, true, false),
                 AiRunDeliveryStatus::VerifiedDelivery);

        // Step 6b: full-rebuild recovery (build_dwg_drawing -> new file without file_path) after failed edit on dwg2
        const QString dwg3 = tmp.filePath(QStringLiteral("birdhouse_rebuilt_v3.dwg"));
        ledger.recordToolFailure(dwg2, QStringLiteral("modify_dwg_geometry"),
                                 QStringLiteral("tool_failed"), QStringLiteral("unsupported hatch"));
        QVERIFY(ledger.hasAnyFailure());
        QVERIFY(writeBytes(dwg3, QByteArray("DWG_BIRDHOUSE_V3_REBUILT")));
        markVerified(dwg3, QStringLiteral("build_dwg_drawing"));
        ledger.healWrongPathFailures(QStringLiteral("build_dwg_drawing"), dwg3, QStringLiteral("сделай скворечник"));
        QVERIFY2(!ledger.hasAnyFailure(), "Full rebuild to dwg3 must heal non-destructive failed edit on agent-created dwg2");
        ledger.refreshStaleness();
        QVERIFY2(ledger.hasAnyStale(), "PDF v2 must now detect staleness because dwg2 was superseded by rebuilt dwg3");
    }

    // 7b. Stale corrective turn self-healing in AiAgentRunner: model gets 1 corrective turn to rebuild stale artifact
    {
        auto writeBytes = [](const QString &p, const QByteArray &data) {
            QFile f(p);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            return f.write(data) == data.size();
        };
        const QString srcDwg = tmp.filePath(QStringLiteral("src_selfheal.dwg"));
        const QString derivedDoc = tmp.filePath(QStringLiteral("derived_selfheal.docx"));
        const QString mutTriggerDoc = tmp.filePath(QStringLiteral("mut_trigger.docx"));
        QVERIFY(writeBytes(srcDwg, QByteArray("DWG_SELFHEAL_V1")));
        QString shErr;
        QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                     derivedDoc, QStringLiteral("Derived"),
                     QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("Rev 1")}}},
                     &shErr), qPrintable(shErr));
        QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                     mutTriggerDoc, QStringLiteral("Trigger"),
                     QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("Mutate upstream")}}},
                     &shErr), qPrintable(shErr));

        AiAgentRunner *healRunnerPtr = nullptr;
        int derivedVerifyCount = 0;
        AiAgentRunnerDeps healDeps;
        healDeps.toolService = &svc;
        healDeps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            toolTurn(QStringLiteral("sh_1"), {AiToolCall{QStringLiteral("shc1"), QStringLiteral("inspect_word_structure"),
                                                         QJsonObject{{QStringLiteral("file_path"), derivedDoc}}, false, QString()}}),
            toolTurn(QStringLiteral("sh_2"), {AiToolCall{QStringLiteral("shc2"), QStringLiteral("inspect_word_structure"),
                                                         QJsonObject{{QStringLiteral("file_path"), mutTriggerDoc}}, false, QString()}}),
            textTurn(QStringLiteral("sh_3"), QStringLiteral("Готово! (до пересборки устаревшего отчёта)")),
            toolTurn(QStringLiteral("sh_4"), {AiToolCall{QStringLiteral("shc3"), QStringLiteral("inspect_word_structure"),
                                                         QJsonObject{{QStringLiteral("file_path"), derivedDoc}}, false, QString()}}),
            textTurn(QStringLiteral("sh_5"), QStringLiteral("Производный отчёт пересобран и актуален!"))
        });
        healDeps.editVerificationGate = [&](const QString &, const QJsonObject &args, const QJsonObject &) {
            AiEditVerificationOutcome out;
            out.passed = true;
            out.status = QStringLiteral("verified");
            const QString fp = args.value(QStringLiteral("file_path")).toString();
            if (fp == derivedDoc) {
                ++derivedVerifyCount;
                if (derivedVerifyCount == 2) {
                    QString rebuildErr;
                    AiTestFixtures::buildDocxFromBlocks(
                        derivedDoc, QStringLiteral("Derived v2"),
                        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                               {QStringLiteral("text"), QStringLiteral("Rev 2 fresh")}}},
                        &rebuildErr);
                }
                out.afterSha256 = AiEditSelfVerificationGate::computeFileSha256Hex(fp);
                if (healRunnerPtr) healRunnerPtr->registerArtifactDependency(derivedDoc, srcDwg);
            } else {
                out.afterSha256 = AiEditSelfVerificationGate::computeFileSha256Hex(fp);
                writeBytes(srcDwg, QByteArray("DWG_SELFHEAL_V2_MODIFIED"));
            }
            return out;
        };
        AiAgentRunner rSelfHeal(makeCtx(), AiAgentRunnerConfig{}, healDeps);
        healRunnerPtr = &rSelfHeal;
        rSelfHeal.start(0, QStringLiteral("Сделай скворечник и обнови производный отчёт"));
        QCOMPARE(rSelfHeal.state(), AiAgentRunState::Completed);
        QCOMPARE(rSelfHeal.deliveryStatus(), AiRunDeliveryStatus::VerifiedDelivery);
        QVERIFY(rSelfHeal.toReplayRecord().decisions.contains(QStringLiteral("stale_corrective_turn")));
        QCOMPARE(rSelfHeal.verificationCorrectiveTurnCount(), 1);
        QVERIFY(!rSelfHeal.verificationLedger().hasAnyStale());
        QCOMPARE(rSelfHeal.finalAnswer(), QStringLiteral("Производный отчёт пересобран и актуален!"));
    }
}

void tst_AiAgentRuntime::testDegenerateResponseCleanAutoRetry()
{
    AiAgentService svc;
    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("cli_headless"), AiToolExecutionContext::makeTrustedProgrammatic());

    auto textTurn = [](const QString &id, const QString &content) {
        AiRecordedTurn t;
        t.responseId = id;
        t.response.ok = true;
        t.response.content = content;
        t.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), content}
        };
        return t;
    };

    AiAgentRunnerConfig cfg;
    cfg.maxDegenerateRetries = 2;

    // A. INVALID_TOOL_ARGUMENTS retries cleanly without polluting history or executing the broken call
    {
        AiRecordedTurn badArgs;
        badArgs.responseId = QStringLiteral("deg_bad_1");
        badArgs.response.ok = true;
        AiToolCall brokenTc;
        brokenTc.id = QStringLiteral("tc_broken");
        brokenTc.name = QStringLiteral("inspect_dwg");
        brokenTc.argumentsParseFailed = true;
        brokenTc.rawArgumentsSnippet = QStringLiteral("{\"path\": \"broken");
        badArgs.response.toolCalls = {brokenTc};
        badArgs.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()}
        };
        AiAgentRunnerDeps deps;
        deps.toolService = &svc;
        deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            badArgs,
            textTurn(QStringLiteral("deg_ok_2"), QStringLiteral("Исправлено после повтора."))
        });
        AiAgentRunner r(runCtx, cfg, deps);
        r.start(0, QStringLiteral("Проверь чертёж"));
        QCOMPARE(r.state(), AiAgentRunState::Completed);
        QCOMPARE(r.degenerateRetryCount(), 1);
        QVERIFY(r.toolTrace().isEmpty());
        QCOMPARE(r.finalAnswer(), QStringLiteral("Исправлено после повтора."));
        // Messages should contain only: user prompt + clean final assistant answer
        QCOMPARE(r.messages().size(), 2);
    }

    // B. EMPTY_RESPONSE retries cleanly and completes
    {
        AiAgentRunnerDeps deps;
        deps.toolService = &svc;
        deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            textTurn(QStringLiteral("emp_1"), QString()),
            textTurn(QStringLiteral("emp_2"), QStringLiteral("Ответ после повтора."))
        });
        AiAgentRunner r(runCtx, cfg, deps);
        r.start(0, QStringLiteral("Ответь"));
        QCOMPARE(r.state(), AiAgentRunState::Completed);
        QCOMPARE(r.degenerateRetryCount(), 1);
        QCOMPARE(r.finalAnswer(), QStringLiteral("Ответ после повтора."));
    }

    // C. Exhausted retries fail cleanly (no infinite loop)
    {
        AiAgentRunnerDeps deps;
        deps.toolService = &svc;
        deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            textTurn(QStringLiteral("cap_1"), QString()),
            textTurn(QStringLiteral("cap_2"), QString()),
            textTurn(QStringLiteral("cap_3"), QString())
        });
        AiAgentRunner r(runCtx, cfg, deps);
        r.start(0, QStringLiteral("Всегда пустой ответ"));
        QCOMPARE(r.state(), AiAgentRunState::Failed);
        QCOMPARE(r.deliveryStatus(), AiRunDeliveryStatus::Error);
        QCOMPARE(r.degenerateRetryCount(), 2);
    }
}

void tst_AiAgentRuntime::testLongDialogueCompactionPreservesBriefAmendmentsAndRoles()
{
    auto verifyStrictRoleSequence = [](const QJsonArray &msgs, const char *label) {
        QVERIFY2(!msgs.isEmpty(), label);
        QCOMPARE(msgs.at(0).toObject().value(QStringLiteral("role")).toString(), QStringLiteral("system"));
        int sysCount = 0;
        QString prevRole;
        for (int i = 0; i < msgs.size(); ++i) {
            const QString role = msgs.at(i).toObject().value(QStringLiteral("role")).toString();
            if (role == QLatin1String("system")) ++sysCount;
            if (i == 1) {
                QVERIFY2(role == QLatin1String("user"), label);
            }
            if (prevRole == QLatin1String("user")) {
                QVERIFY2(role != QLatin1String("user"), qPrintable(QStringLiteral("%1: adjacent user->user at %2").arg(label).arg(i)));
            }
            if (prevRole == QLatin1String("system")) {
                QVERIFY2(role != QLatin1String("assistant"), qPrintable(QStringLiteral("%1: system->assistant at %2").arg(label).arg(i)));
            }
            prevRole = role;
        }
        QCOMPARE(sysCount, 1);
        QVERIFY2(AiContextBudgetManager::areToolPairsBalanced(msgs), label);
    };

    const QString turn1Brief = QStringLiteral(
        "Стартуем проект реконструкции. Обязательные параметры: шифр ШП-2027-КЖ4, сейсмичность 8 баллов, "
        "бетон B35 W8 F200, снеговой район IV (2.4 кПа), резерв мощности 15%.");
    const QString turn3Amend = QStringLiteral(
        "Важное дополнение заказчика по разделу ОВ: для приточно-вытяжной установки ПВ-1 "
        "зафиксируй расход воздуха 4200 м3/ч и категорию помещения В2.");

    QJsonArray msgs;
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("Ты инженер-проектировщик.")}});
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), turn1Brief}});
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("Принял исходное ТЗ ШП-2027-КЖ4.")}});

    AiWorkingContextDigest digest;
    AiContextBudgetManager::updateDigestFromMessages(msgs, digest);
    QVERIFY(digest.initialUserBrief.contains(QStringLiteral("ШП-2027-КЖ4")));

    // First semantic summary simulating AiContextCompactor between turns
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Изучи спецификацию оборудования и кабельный журнал, зафиксируй ключевые показатели.")}});
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("Суммарная мощность 312.5 кВт, фидер КЛ-10кВ-А = 485 м.")}});
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), turn3Amend}});
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("Зафиксировал ПВ-1 = 4200 м3/ч, категория В2.")}});
    const int sp = AiContextCompactor::findSafeSplitIndex(msgs, 2);
    QVERIFY(sp > 2);
    msgs = AiContextCompactor::applySemanticSummary(
        msgs, sp, QStringLiteral("## Инженерная сводка\n- Подстанция ТП-14, давление 0.45 МПа\n- Суммарная мощность 312.5 кВт"));

    // Now run 3 repeated mid-turn budget compactions with long Turn 2+/4+ prompts (>80 chars)
    for (int round = 1; round <= 3; ++round) {
        msgs.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), QStringLiteral("Дополнительный шаг анализа #%1: проверь таблицы исходных данных и обнови расчётные заметки по разделу.").arg(round)}
        });
        const QString bigToolPayload(24000, QLatin1Char('X'));
        const QString callId = QStringLiteral("call_ld_%1").arg(round);
        msgs.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()},
            {QStringLiteral("tool_calls"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), callId},
                    {QStringLiteral("type"), QStringLiteral("function")},
                    {QStringLiteral("function"), QJsonObject{
                        {QStringLiteral("name"), QStringLiteral("read_document_content")},
                        {QStringLiteral("arguments"), QStringLiteral("{}")}
                    }}
                }
            }}
        });
        msgs.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("tool")},
            {QStringLiteral("tool_call_id"), callId},
            {QStringLiteral("name"), QStringLiteral("read_document_content")},
            {QStringLiteral("content"), QStringLiteral("{\"ok\":true,\"data\":\"%1\"}").arg(bigToolPayload)}
        });
        msgs.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QStringLiteral("Шаг #%1 завершён.").arg(round)}
        });

        const AiContextCompactionResult comp = AiContextBudgetManager::compactPreservingWorkingState(
            msgs, digest, /*contextWindowTokens=*/8192, /*measuredToolSchemaTokens=*/800,
            /*keepTailMessages=*/(round == 3 ? 2 : 4), /*forceCompact=*/true);
        QVERIFY(comp.compacted);
        verifyStrictRoleSequence(comp.messages, qPrintable(QStringLiteral("round_%1").arg(round)));
        msgs = comp.messages;
        digest = comp.digest;
    }

    const QString serialized = QString::fromUtf8(QJsonDocument(msgs).toJson(QJsonDocument::Compact));
    QVERIFY2(serialized.contains(QStringLiteral("ШП-2027-КЖ4")), "Turn-1 brief cipher lost after repeated compactions");
    QVERIFY2(serialized.contains(QStringLiteral("B35 W8 F200")), "Turn-1 brief concrete grade lost");
    QVERIFY2(serialized.contains(QStringLiteral("ПВ-1")) && serialized.contains(QStringLiteral("4200")), "Turn-3 amendment lost");
    QVERIFY2(serialized.contains(QStringLiteral("ТП-14")), "Prior semantic summary lost in mid-turn compaction");

    // Verify LD-5: buildSemanticCompactionRequest keeps BOTH head brief and newest pre-tail block over >130k chars
    QJsonArray hugeMsgs;
    hugeMsgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("sys")}});
    hugeMsgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("HEAD_BRIEF_MARKER_КЖ4")}});
    for (int i = 0; i < 40; ++i) {
        hugeMsgs.append(QJsonObject{
            {QStringLiteral("role"), (i % 2 == 0) ? QStringLiteral("assistant") : QStringLiteral("user")},
            {QStringLiteral("content"), QStringLiteral("MIDDLE_STEP_%1 ").arg(i) + QString(4000, QLatin1Char('M'))}
        });
    }
    hugeMsgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("NEWEST_PRE_TAIL_MARKER_999")}});
    hugeMsgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("tail user 1")}});
    hugeMsgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("tail asst 1")}});
    hugeMsgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("tail user 2")}});
    hugeMsgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("tail asst 2")}});
    int splitOut = -1;
    const QJsonArray sumReq = AiContextCompactor::buildSemanticCompactionRequest(hugeMsgs, 4, &splitOut);
    QVERIFY(splitOut > 2);
    const QString sumInput = sumReq.at(1).toObject().value(QStringLiteral("content")).toString();
    QVERIFY2(sumInput.contains(QStringLiteral("HEAD_BRIEF_MARKER_КЖ4")), "LD-5: head brief missing from summarizer input");
    QVERIFY2(sumInput.contains(QStringLiteral("NEWEST_PRE_TAIL_MARKER_999")), "LD-5: newest pre-tail block dropped from summarizer input");
}

void tst_AiAgentRuntime::testLongDialogueCompactionRetentionEvalEndToEnd()
{
    if (AiDwgEngine::findDwgCoreExe().isEmpty()) {
        QSKIP("AiDwgCore binary not available.");
    }

    // Verify preset and built-in case registration
    bool foundPreset = false;
    bool foundCase = false;
    for (const auto &pr : AiEvalEngine::builtInPresets()) {
        if (pr.id == QLatin1String("long_dialogue_resilience") &&
            pr.caseIds.contains(QStringLiteral("long_dialogue_compaction_retention"))) {
            foundPreset = true;
        }
    }
    for (const auto &c : AiEvalEngine::builtInCases()) {
        if (c.id == QLatin1String("long_dialogue_compaction_retention") &&
            c.contextWindowOverrideTokens > 0) {
            foundCase = true;
        }
    }
    QVERIFY(foundPreset);
    QVERIFY(foundCase);

    class StrictRoleContractMockTransport final : public IAiModelTransport
    {
    public:
        bool isOffline() const override { return true; }
        void cancel() override {}

        void sendRequest(const AiModelRequest &req,
                         StreamTextFn,
                         FinishedFn onFinished) override
        {
            // Strict contract check matching Anthropic/Gemini/Qwen/GigaChat gateways
            QString contractErr;
            int sysCount = 0;
            QString prevRole;
            if (req.messages.isEmpty()) {
                contractErr = QStringLiteral("HTTP 400 invalid_request_error: empty messages");
            } else if (req.messages.at(0).toObject().value(QStringLiteral("role")).toString() != QLatin1String("system")) {
                contractErr = QStringLiteral("HTTP 400 invalid_request_error: messages[0] must be system");
            }
            for (int i = 0; i < req.messages.size() && contractErr.isEmpty(); ++i) {
                const QString role = req.messages.at(i).toObject().value(QStringLiteral("role")).toString();
                if (role == QLatin1String("system")) ++sysCount;
                if (i == 1 && role != QLatin1String("user")) {
                    contractErr = QStringLiteral("HTTP 400 invalid_request_error: messages[1] must be user, got %1").arg(role);
                }
                if (prevRole == QLatin1String("user") && role == QLatin1String("user")) {
                    contractErr = QStringLiteral("HTTP 400 invalid_request_error: adjacent user->user at %1").arg(i);
                }
                if (prevRole == QLatin1String("system") && role == QLatin1String("assistant")) {
                    contractErr = QStringLiteral("HTTP 400 invalid_request_error: system->assistant at %1").arg(i);
                }
                prevRole = role;
            }
            if (contractErr.isEmpty() && sysCount != 1) {
                contractErr = QStringLiteral("HTTP 400 invalid_request_error: expected 1 system message, got %1").arg(sysCount);
            }
            if (contractErr.isEmpty() && !AiContextBudgetManager::areToolPairsBalanced(req.messages)) {
                contractErr = QStringLiteral("HTTP 400 invalid_request_error: unbalanced tool_calls/tool pairs");
            }
            if (!contractErr.isEmpty()) {
                AiLlmResponse bad;
                bad.ok = false;
                bad.error = contractErr;
                onFinished(req.requestId + QStringLiteral("_400"), bad);
                return;
            }

            const QString flat = QString::fromUtf8(QJsonDocument(req.messages).toJson(QJsonDocument::Compact));
            const QString lastUser = [&]() {
                for (int i = req.messages.size() - 1; i >= 0; --i) {
                    const QJsonObject o = req.messages.at(i).toObject();
                    if (o.value(QStringLiteral("role")).toString() == QLatin1String("user")) {
                        return o.value(QStringLiteral("content")).toString();
                    }
                }
                return QString();
            }();
            const bool justGotTool = !req.messages.isEmpty() &&
                req.messages.last().toObject().value(QStringLiteral("role")).toString() == QLatin1String("tool");

            auto extractPath = [](const QString &text, const QString &suffix) -> QString {
                const QRegularExpression re(
                    QStringLiteral("([^\\s\"'\\[]+%1)").arg(QRegularExpression::escape(suffix)));
                const QRegularExpressionMatch m = re.match(text);
                return m.hasMatch() ? m.captured(1) : QString();
            };

            AiLlmResponse resp;
            resp.ok = true;
            resp.usage.promptTokens = AiContextBudgetManager::estimateTextTokens(flat);
            resp.usage.completionTokens = 40;

            if (lastUser.contains(QStringLiteral("Сформируй итоговый паспорт проекта"))) {
                if (justGotTool) {
                    // Emit final answer strictly from facts present in req.messages (proves retention across compactions!)
                    const bool hasCipher = flat.contains(QStringLiteral("ШП-2027-КЖ4"));
                    const bool hasConcrete = flat.contains(QStringLiteral("B35 W8 F200"));
                    const bool hasSeis = flat.contains(QStringLiteral("8 баллов"));
                    const bool hasPv = flat.contains(QStringLiteral("ПВ-1")) && flat.contains(QStringLiteral("4200"));
                    const bool hasCat = flat.contains(QStringLiteral("В2"));
                    const bool hasTp = flat.contains(QStringLiteral("ТП-14"));
                    const bool hasCable = flat.contains(QStringLiteral("485"));
                    resp.content = QStringLiteral("Итоговый паспорт сформирован:\n- Шифр: %1\n- Сейсмичность: %2\n- Бетон: %3\n- Вентиляция: %4\n- Категория: %5\n- ТП: %6\n- Длина КЛ-10кВ-А: %7")
                        .arg(hasCipher ? QStringLiteral("ШП-2027-КЖ4") : QStringLiteral("MISSING"),
                             hasSeis ? QStringLiteral("8 баллов") : QStringLiteral("MISSING"),
                             hasConcrete ? QStringLiteral("B35 W8 F200") : QStringLiteral("MISSING"),
                             hasPv ? QStringLiteral("ПВ-1, 4200 м3/ч") : QStringLiteral("MISSING"),
                             hasCat ? QStringLiteral("В2") : QStringLiteral("MISSING"),
                             hasTp ? QStringLiteral("ТП-14") : QStringLiteral("MISSING"),
                             hasCable ? QStringLiteral("485 м") : QStringLiteral("MISSING"));
                } else {
                    const QString outXlsx = extractPath(lastUser, QStringLiteral("Summary_Passport.xlsx"));
                    // Parse EVERY required fact strictly from req.messages — NO hardcoded fallback!
                    const QRegularExpression reCipher(QStringLiteral("(ШП-\\d{4}-КЖ\\d)"));
                    const QRegularExpression reConcrete(QStringLiteral("(B\\d+\\s+W\\d+\\s+F\\d+)"));
                    const QRegularExpression reSeis(QStringLiteral("(\\d+\\s+баллов)"));
                    const QRegularExpression reReserve(QStringLiteral("(\\d+%)"));
                    const QRegularExpression rePv(QStringLiteral("(ПВ-\\d+)"));
                    const QRegularExpression reFlow(QStringLiteral("(\\d{4})\\s*м3/ч"));
                    const QRegularExpression reCat(QStringLiteral("помещения\\s+(В\\d)"));
                    const QRegularExpression reTp(QStringLiteral("(ТП-\\d+)"));
                    const QRegularExpression reLen(QStringLiteral("(485)"));

                    QJsonArray rows;
                    rows.append(QJsonArray{QStringLiteral("Шифр"), reCipher.match(flat).captured(1)});
                    rows.append(QJsonArray{QStringLiteral("Сейсмичность"), reSeis.match(flat).captured(1)});
                    rows.append(QJsonArray{QStringLiteral("Бетон"), reConcrete.match(flat).captured(1)});
                    rows.append(QJsonArray{QStringLiteral("Резерв"), reReserve.match(flat).captured(1)});
                    rows.append(QJsonArray{QStringLiteral("Установка"), rePv.match(flat).captured(1)});
                    rows.append(QJsonArray{QStringLiteral("Расход"), reFlow.match(flat).captured(1)});
                    rows.append(QJsonArray{QStringLiteral("Категория"), reCat.match(flat).captured(1)});
                    rows.append(QJsonArray{QStringLiteral("ТП"), reTp.match(flat).captured(1)});
                    rows.append(QJsonArray{QStringLiteral("Фидер КЛ-10кВ-А"), reLen.match(flat).captured(1)});
                    AiToolCall tc;
                    tc.id = QStringLiteral("call_t5_xlsx");
                    tc.name = QStringLiteral("build_excel_pro");
                    tc.arguments = QJsonObject{
                        {QStringLiteral("output_path"), outXlsx},
                        {QStringLiteral("sheets"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("name"), QStringLiteral("Паспорт")},
                                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Параметр"), QStringLiteral("Значение")}},
                                {QStringLiteral("rows"), rows}
                            }
                        }}
                    };
                    resp.toolCalls.append(tc);
                }
            } else if (!justGotTool && lastUser.contains(QStringLiteral("Стартуем проект"))) {
                AiToolCall tc;
                tc.id = QStringLiteral("call_t1_docx");
                tc.name = QStringLiteral("read_document_content");
                tc.arguments = QJsonObject{{QStringLiteral("file_path"), extractPath(lastUser, QStringLiteral("Tech_Conditions.docx"))}};
                resp.toolCalls.append(tc);
            } else if (!justGotTool && lastUser.contains(QStringLiteral("изучи оба файла"))) {
                AiToolCall tc1;
                tc1.id = QStringLiteral("call_t2_eq");
                tc1.name = QStringLiteral("inspect_excel_structure");
                tc1.arguments = QJsonObject{
                    {QStringLiteral("file_path"), extractPath(lastUser, QStringLiteral("Equipment_Schedule.xlsx"))},
                    {QStringLiteral("preview_rows"), 50}
                };
                AiToolCall tc2;
                tc2.id = QStringLiteral("call_t2_cab");
                tc2.name = QStringLiteral("inspect_excel_structure");
                tc2.arguments = QJsonObject{
                    {QStringLiteral("file_path"), extractPath(lastUser, QStringLiteral("Cable_Journal.xlsx"))},
                    {QStringLiteral("preview_rows"), 50}
                };
                resp.toolCalls = {tc1, tc2};
            } else if (!justGotTool && lastUser.contains(QStringLiteral("дополнение заказчика"))) {
                AiToolCall tc;
                tc.id = QStringLiteral("call_t3_dwg");
                tc.name = QStringLiteral("inspect_dwg");
                tc.arguments = QJsonObject{{QStringLiteral("file_path"), extractPath(lastUser, QStringLiteral("Plan_BlockA.dwg"))}};
                resp.toolCalls.append(tc);
            } else if (!justGotTool && lastUser.contains(QStringLiteral("инженерный расчёт"))) {
                AiToolCall tc1;
                tc1.id = QStringLiteral("call_t4_calc");
                tc1.name = QStringLiteral("engineering_calc");
                tc1.arguments = QJsonObject{
                    {QStringLiteral("mode"), QStringLiteral("notebook")},
                    {QStringLiteral("script"), QStringLiteral("P_calc = 312.5 * 1.15;")}
                };
                AiToolCall tc2;
                tc2.id = QStringLiteral("call_t4_docx");
                tc2.name = QStringLiteral("read_document_content");
                tc2.arguments = QJsonObject{{QStringLiteral("file_path"), extractPath(lastUser, QStringLiteral("Tech_Conditions.docx"))}};
                resp.toolCalls = {tc1, tc2};
            } else {
                resp.content = QStringLiteral("Шаг выполнен, данные зафиксированы.");
            }
            onFinished(req.requestId, resp);
        }
    };

    QTemporaryDir outDir;
    QVERIFY(outDir.isValid());
    AiAgentService svc;
    AiEvalEngine engine(&svc);
    engine.setUseCoreAgentRunner(true);
    engine.setCustomModelTransport(std::make_shared<StrictRoleContractMockTransport>());

    AiEvalRunConfig cfg;
    cfg.profile.id = QStringLiteral("mock-strict");
    cfg.profile.displayName = QStringLiteral("MockStrict");
    cfg.profile.model = QStringLiteral("mock-strict-model");
    cfg.profile.contextWindowTokens = 128000;
    cfg.toolScope = AiToolScope::Auto;
    cfg.compactTools = true;
    cfg.selectedCaseIds = {QStringLiteral("long_dialogue_compaction_retention")};
    cfg.outputDir = outDir.path();
    cfg.executionMode = QStringLiteral("prepared_model_test");

    QSignalSpy doneSpy(&engine, &AiEvalEngine::suiteFinished);
    engine.startSuite(cfg);
    QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 60000);

    const AiEvalSuiteReport suite = qvariant_cast<AiEvalSuiteReport>(doneSpy.first().first());
    QCOMPARE(suite.totalCases, 1);
    const AiEvalCaseReport &cr = suite.cases.first();
    QString diag;
    for (const auto &chk : cr.checks) {
        diag += QStringLiteral("[%1] %2: %3\n").arg(chk.passed ? QStringLiteral("PASS") : QStringLiteral("FAIL"), chk.name, chk.detail);
    }
    QVERIFY2(cr.passed, qPrintable(QStringLiteral("fatal='%1' compactions=%2\n%3\nfinalAnswer=%4")
                                       .arg(cr.skipOrFatalError).arg(cr.contextCompactionsCount).arg(diag, cr.finalAnswer)));
    QVERIFY2(cr.contextCompactionsCount >= 1, "Expected at least 1 real mid-turn context compaction");
    QCOMPARE(cr.checksPassed, cr.checksTotal);
}

QTEST_MAIN(tst_AiAgentRuntime)
#include "tst_AiAgentRuntime.moc"
