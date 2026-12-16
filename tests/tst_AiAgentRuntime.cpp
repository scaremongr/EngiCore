#include "AiAgentService.h"
#include "AiDwgEngine.h"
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
#include "runtime/AiModelTransport.h"
#include "runtime/AiRunContext.h"
#include "runtime/AiToolCatalog.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

class tst_AiAgentRuntime : public QObject
{
    Q_OBJECT
private slots:
    void testAg04MeasuredSchemaBudgetAndLosslessCompaction();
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

QTEST_MAIN(tst_AiAgentRuntime)
#include "tst_AiAgentRuntime.moc"
