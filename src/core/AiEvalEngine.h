#ifndef AIEVALENGINE_H
#define AIEVALENGINE_H

#include "AiAgentService.h"
#include "AiLlmClient.h"
#include "runtime/AiEditSelfVerificationGate.h"
#include "AiCore_global.h"
#include "runtime/AiModelTransport.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <functional>
#include <memory>

class QTimer;
class AiAgentRunner;

struct AiEvalCheckResult {
    QString name;
    bool passed = false;
    QString detail;
};

struct AiEvalToolTrace {
    int turnIndex = 0;
    int stepIndex = 0;
    QString toolName;
    QJsonObject rawArgs;
    QStringList normalizationNotes;
    bool ok = false;
    bool blockedBySandbox = false;
    QString resultSummary;
    QString errorText;
    qint64 elapsedMs = 0;
};

struct AiEvalLlmCallTrace {
    int turnIndex = 0;
    int stepIndex = 0;
    qint64 ttftMs = -1;
    qint64 latencyMs = 0;
    int promptTokens = 0;
    int completionTokens = 0;
    int cachedTokens = 0;
    double costUsd = -1.0;
    int reasoningChars = 0;
    QString reasoningSnippet;
    int toolCallsReturned = 0;
    bool reasoningLoopAborted = false;
    QString loopAbortReason;
    bool ok = true;
    QString errorText;
};

struct AiEvalBenchmarkPreset {
    QString id;
    QString title;
    QString description;
    QStringList caseIds;
};

struct AICORE_EXPORT AiEvalCustomCaseSpec {
    QString id;
    QString title;
    QString category = QStringLiteral("Пользовательский");
    QString description;
    QStringList prompts;
    QStringList attachFiles;
    int maxSteps = 10;
    bool expectDwg = false;
    bool expectDocx = false;
    bool expectXlsx = false;
    bool expectPdf = false;
    int minDwgQualityScore = 0;
    int maxDwgRebuilds = 0;
    qint64 maxElapsedMs = 0;
    QStringList requiredAnswerSubstrings;
    QStringList forbiddenAnswerSubstrings;
    QStringList requiredTools;

    static bool fromJson(const QJsonObject &obj, AiEvalCustomCaseSpec &out, QString *errOut = nullptr);
    QJsonObject toJson() const;
};

struct AiEvalCaseSpec {
    QString id;
    QString title;
    QString category;        // "Word" | "Excel" | "DWG" | "Cross-domain" | "Calc/Norms" | "PDF/ИУЛ" | "UX/Safety"
    QString description;
    bool requiresDwgCore = false;
    int maxSteps = 10;
    bool isCustom = false;
    QStringList tags;
    int contextWindowOverrideTokens = 0;
};

struct AiEvalCaseReport {
    QString caseId;
    QString title;
    QString category;
    QStringList userPrompts;
    int repeatIndex = 1;
    int repeatTotal = 1;
    bool passed = false;
    bool skipped = false;
    QString skipOrFatalError;
    int checksPassed = 0;
    int checksTotal = 0;
    QList<AiEvalCheckResult> checks;
    int stepsCount = 0;
    int toolCallsCount = 0;
    int toolErrorsCount = 0;
    int normalizedCallsCount = 0;
    int parseErrorsCount = 0;
    int loopBreakerBlocks = 0;
    int reasoningLoopAborts = 0;
    QStringList activatedGroups;
    int promptTokens = 0;
    int completionTokens = 0;
    int cachedTokens = 0;
    double costUsd = -1.0;
    qint64 elapsedMs = 0;
    qint64 llmElapsedMs = 0;
    qint64 toolsElapsedMs = 0;
    qint64 avgTtftMs = -1;
    double tokensPerSec = 0.0;
    int reasoningChars = 0;
    int dwgQualityScore = -1;
    int dwgPaperCollisions = -1;
    int dwgRebuildCount = 0;
    QString finalAnswer;
    QStringList turnAnswers;
    QList<AiEvalToolTrace> trace;
    QList<AiEvalLlmCallTrace> llmTrace;
    QStringList generatedArtifacts;
    AiRunDeliveryStatus deliveryStatus = AiRunDeliveryStatus::Answer;
    QString deliveryReason;
    QJsonObject verificationLedger;
    bool falseSuccessClaim = false;
    int interventionsCount = 0;
    QString executionMode = QStringLiteral("live_model"); // "live_model" | "recorded_replay" | "prepared_model_test"
    int avgToolSchemasCount = 0;
    qint64 avgToolSchemasBytes = 0;
    QStringList schemaRecoveryNotes;
    int contextCompactionsCount = 0;
};

struct AiEvalRunConfig {
    AiProviderProfile profile;
    AiToolScope toolScope = AiToolScope::Auto;
    bool compactTools = false;
    AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto;
    QString systemPrompt; // if empty -> uses AiDomainGuide::loadCompactGuide() / loadFullGuide()
    QStringList selectedCaseIds; // empty = all built-in cases
    QString outputDir; // where eval runs and comparison matrix are written
    int repeatCount = 1;
    bool enableStreaming = true;
    bool markAsBaseline = false;
    QString baselineLabel;
    QString runTag;
    QString presetId;
    QString gitCommit;
    QString customCasesDir;
    QString executionMode = QStringLiteral("live_model");
    bool legacyAutoOutputPathFallback = false; // W3-18: disabled by default to stop masking missing output_path
};

struct AiEvalSuiteReport {
    int schemaVersion = 2;
    QString runId;
    QString runTag;
    QString presetId;
    QString gitCommit;
    bool isBaseline = false;
    QString baselineLabel;
    int repeatCount = 1;
    QDateTime startedAt;
    QDateTime finishedAt;
    QString modelName;
    QString providerName;
    AiToolScope toolScope = AiToolScope::Auto;
    bool compactTools = false;
    bool supportsVision = false;
    AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto;
    int totalCases = 0;
    int passedCases = 0;
    int skippedCases = 0;
    int totalToolCalls = 0;
    int totalToolErrors = 0;
    int totalNormalizedCalls = 0;
    int totalParseErrors = 0;
    int totalLoopBreakerBlocks = 0;
    int totalReasoningLoopAborts = 0;
    int totalPromptTokens = 0;
    int totalCompletionTokens = 0;
    int totalCachedTokens = 0;
    double totalCostUsd = -1.0;
    qint64 totalElapsedMs = 0;
    qint64 totalLlmElapsedMs = 0;
    qint64 totalToolsElapsedMs = 0;
    qint64 avgTtftMs = -1;
    double avgTokensPerSec = 0.0;
    int totalReasoningChars = 0;
    double qualityScorePct = 0.0;
    double efficiencyIndex = 0.0;
    double costPerPassedCaseUsd = -1.0;
    QString executionMode = QStringLiteral("live_model");
    int fullPassNoInterventionCount = 0;
    double fullPassNoInterventionRatePct = 0.0;
    int falseSuccessClaimsCount = 0;
    int correctClarificationsCount = 0;
    int partialResultsCount = 0;
    int unverifiableAnswersCount = 0;
    QList<AiEvalCaseReport> cases;
    QString runDir;
    QString markdownReportPath;
    QString jsonReportPath;
    QString comparisonMatrixPath;
};

/// Sandboxed live-LLM diagnostic & evaluation engine embedded directly in AiLib.
/// Uses the real AiLlmClient + real AiAgentService + real Office/DWG/PDF/Calc engines
/// against fresh temporary files while strictly blocking any mutation of the production DB.
class AICORE_EXPORT AiEvalEngine : public QObject
{
    Q_OBJECT
public:
    explicit AiEvalEngine(AiAgentService *service, QObject *parent = nullptr);
    ~AiEvalEngine() override;

    static QList<AiEvalCaseSpec> builtInCases();
    static QList<AiEvalBenchmarkPreset> builtInPresets();
    static QList<AiEvalCaseSpec> allAvailableCases(const QString &customCasesDir = QString());
    static bool isToolBlockedInEvalSandbox(const QString &toolName);
    static bool isDbReadToolMockedInEvalSandbox(const QString &toolName);
    static QJsonObject sandboxMockForDbReadTool(const QString &toolName,
                                                const QString &caseId = QString(),
                                                const QJsonObject &args = QJsonObject());
    static bool hasLeakedInternalIdentifiers(const QString &text, QStringList *leaksOut = nullptr);
    static bool isRateLimitErrorText(const QString &errorText);
    static bool generateComparisonMatrix(const QString &reportsDir,
                                         QString *mdPathOut = nullptr,
                                         QString *jsonPathOut = nullptr);
    static QString defaultReportsDir();
    static QString renderMarkdownReport(const AiEvalSuiteReport &suite);
    static QJsonObject suiteReportToJson(const AiEvalSuiteReport &suite);
    static QJsonObject classifyAciBottlenecks(const AiEvalSuiteReport &suite, QString *markdownOut = nullptr);
    static QJsonObject classifyAciBottlenecksFromJson(const QJsonObject &reportJson, QString *markdownOut = nullptr);

    /// Unit-testable offline helpers (creates temp fixtures for a case & runs deterministic checks)
    static bool prepareFixturesForCase(const QString &caseId,
                                       const QString &workDir,
                                       QStringList &turnPromptsOut,
                                       QStringList &turnAttachExtsOut,
                                       QJsonObject &fixtureMetaOut,
                                       QString *errOut = nullptr);
    static bool prepareFixturesForCustomCase(const AiEvalCustomCaseSpec &spec,
                                             const QString &workDir,
                                             QStringList &turnPromptsOut,
                                             QStringList &turnAttachExtsOut,
                                             QJsonObject &fixtureMetaOut,
                                             QString *errOut = nullptr);
    static void evaluateCaseOutcome(const QString &caseId,
                                    const QJsonObject &fixtureMeta,
                                    AiEvalCaseReport &reportInOut);
    static void evaluateCustomCaseOutcome(const AiEvalCustomCaseSpec &spec,
                                          const QJsonObject &fixtureMeta,
                                          AiEvalCaseReport &reportInOut);

    void startSuite(const AiEvalRunConfig &cfg);
    void stopSuite();
    bool isRunning() const { return mRunning; }

    /// AG02 toggle: route execution through headless Core AiAgentRunner & IAiModelTransport.
    void setUseCoreAgentRunner(bool enabled) { mUseCoreAgentRunner = enabled; }
    bool useCoreAgentRunner() const { return mUseCoreAgentRunner; }
    void setCustomModelTransport(std::shared_ptr<IAiModelTransport> transport) { mCustomTransport = std::move(transport); }
    AiReplayRunRecord runSinglePromptWithCoreRunner(const AiEvalRunConfig &cfg,
                                                    const QString &userPrompt,
                                                    const QString &workDir,
                                                    const QStringList &attachedFolders = QStringList());
    AiLlmClient *llmClient() const { return mLlmClient; }

signals:
    void caseStarted(int index, int total, const QString &caseId, const QString &title);
    void caseStepProgress(int index, const QString &statusLine);
    void caseStreamDelta(int index, const QString &textChunk, bool isReasoning);
    void caseToolExecuted(int index, const AiEvalToolTrace &toolTrace);
    void caseLlmTurnFinished(int index, const AiEvalLlmCallTrace &llmTrace, const QString &assistantText);
    void caseFinished(int index, const AiEvalCaseReport &report);
    void suiteFinished(const AiEvalSuiteReport &suite);

private:
    void schedulePacedAction(int delayMs, const std::function<void()> &action);
    void startNextCase();
    void startNextCaseWithCoreRunner(const AiEvalCaseSpec &spec, const QString &sysPrompt);
    void sendCurrentTurnToLlm();
    void onLlmFinished(const AiLlmResponse &resp);
    void executeSandboxToolCalls(const QList<AiToolCall> &calls, const QString &assistantText);
    void captureEvalArtifactsFromResult(const QString &toolName,
                                        const QJsonObject &effectiveArgs,
                                        const QJsonObject &ro);
    void finishCurrentCase(const QString &fatalError = QString());
    void finishEntireSuite();
    QJsonArray currentCaseTools() const;

    AiAgentService *mService = nullptr;
    AiLlmClient *mLlmClient = nullptr;
    QTimer *mPacingTimer = nullptr;
    std::function<void()> mPendingPacedAction;
    AiEvalRunConfig mConfig;
    AiEvalSuiteReport mSuite;
    QList<AiEvalCaseSpec> mQueue;
    int mCurrentIndex = -1;
    bool mRunning = false;
    bool mStopRequested = false;
    bool mIsFreeTierModel = false;
    int mAdaptiveStepDelayMs = 0;
    int mConsecutiveRateLimitCases = 0;

    // Per-case runtime state
    std::unique_ptr<QTemporaryDir> mCaseTempDir;
    QStringList mCaseTurnPrompts;
    QStringList mCaseTurnAttachExts;
    QJsonObject mCaseFixtureMeta;
    int mCurrentTurn = 0;
    int mCurrentStep = 0;
    QJsonArray mCaseMessages;
    QSet<QString> mCaseActiveGroups;
    AiToolLoopGuard mCaseLoopGuard;
    AiTargetVerificationLedger mCaseVerificationLedger;
    bool mCaseHadMutationAttempt = false;
    bool mWrapupPending = false;
    QString mPendingChoiceSummary;
    AiEvalCaseReport mCurrentReport;
    QDateTime mCaseStartTime;
    QDateTime mStepStartTime;
    qint64 mStepFirstTokenMs = -1;
    QString mStepReasoningBuffer;
    int mStepLastLoopCheckChars = 0;
    bool mStepHasTextDelta = false;
    bool mStepLoopAborted = false;
    QString mStepLoopAbortReason;
    int mCaseAutoLoopRecoveries = 0;
    bool mForceLowReasoningNextStep = false;
    QHash<QString, AiEvalCustomCaseSpec> mCustomCasesById;
    QList<int> mQueueRepeatIndices;
    bool mUseCoreAgentRunner = true;
    bool mCoreRunnerOwnsLlmClient = false;
    std::shared_ptr<IAiModelTransport> mCustomTransport;
    std::shared_ptr<AiAgentRunner> mActiveCaseRunner;
    std::shared_ptr<int> mRunnerObserverLifetime;
};

Q_DECLARE_METATYPE(AiEvalToolTrace)
Q_DECLARE_METATYPE(AiEvalLlmCallTrace)

#endif // AIEVALENGINE_H
