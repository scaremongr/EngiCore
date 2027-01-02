#ifndef AIAGENTRUNNER_H
#define AIAGENTRUNNER_H

#include "AiAgentService.h"
#include "AiCore_global.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiDependencyPlan.h"
#include "runtime/AiEditSelfVerificationGate.h"
#include "runtime/AiModelTransport.h"
#include "runtime/AiParallelReadScheduler.h"
#include "runtime/AiPlanStagingService.h"
#include "runtime/AiRunContext.h"
#include "runtime/AiToolCatalog.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

class AiWorkspaceOverlay;
struct AiRunCheckpoint;
struct AiSpecialistTaskRequest;
struct AiSpecialistProposal;

/// Explicit lifecycle states of a headless agent run (AG02).
enum class AiAgentRunState {
    Created = 0,
    Planning,
    RequestingModel,
    ValidatingCalls,
    Executing,
    Checking,
    WaitingInput,
    WaitingApproval,
    Publishing,
    Completed,
    Rejected,
    Stale,
    Cancelling,
    Cancelled,
    ReconciliationRequired,
    Failed
};

/// Ordered telemetry event emitted by AiAgentRunner (AG02).
struct AICORE_EXPORT AiAgentEvent {
    qint64 seq = 0;
    QString stepId;
    QString runId;
    AiAgentRunState state = AiAgentRunState::Created;
    QString kind;
    QJsonObject payload;
    qint64 timestampUtcMs = 0;

    QJsonObject toJson() const;
};

/// Single normalized & executed tool trace record inside a run (AG02).
struct AICORE_EXPORT AiAgentToolExecutionRecord {
    QString callId;
    QString stepId;
    QString toolName;
    QJsonObject rawArgs;
    QJsonObject normalizedArgs;
    bool ok = false;
    bool denied = false;
    bool blockedBySandbox = false;
    QString denialCode;
    QString error;
    QStringList normalizationNotes;
    QJsonObject result;
    QString resultSummary;
    qint64 durationMs = 0;
};

/// Optional interception result returned before invoking toolService->executeTool (W3-05).
struct AICORE_EXPORT AiToolInterceptOutcome {
    bool handled = false;
    bool blockedBySandbox = false;
    QJsonObject rewrittenArgs;
    QJsonObject syntheticResult;
    bool hasOverrideContext = false;
    AiToolExecutionContext overrideContext;
    std::function<QJsonObject(const QJsonObject &rawToolResult)> postProcessResult;
};

/// Result of issuing a state-version-checked command to AiAgentRunner.
struct AICORE_EXPORT AiAgentCommandResult {
    bool accepted = false;
    QString denialCode;
    QString error;
    quint64 stateVersion = 0;
    AiAgentRunState state = AiAgentRunState::Created;
};

/// Injectable dependencies keeping AiAgentRunner independent of UI, WinHTTP, and wall-clock time.
struct AICORE_EXPORT AiAgentRunnerDeps {
    using ClockFn = std::function<qint64()>;
    using PolicyRefreshFn = std::function<bool(AiRunContext &runCtxInOut, QString *denialCodeOut, QString *denialReasonOut)>;
    using EditVerifyFn = std::function<AiEditVerificationOutcome(const QString &toolName,
                                                                 const QJsonObject &normalizedArgs,
                                                                 const QJsonObject &toolResult)>;
    using ToolInterceptFn = std::function<AiToolInterceptOutcome(const QString &toolName,
                                                                 const QJsonObject &normalizedArgs,
                                                                 const AiRunContext &ctx)>;

    AiAgentService *toolService = nullptr;
    std::shared_ptr<IAiModelTransport> transport;
    std::shared_ptr<AiToolCatalog> toolCatalog;
    ClockFn clock;
    PolicyRefreshFn policyRefresh;
    AiPlanStagingService::RevisionCheckFn planRevisionCheck;
    AiPlanStagingService::ApplyActionFn planApplyAction;
    EditVerifyFn editVerificationGate;
    AiWorkspaceOverlay *workspaceOverlay = nullptr;
    ToolInterceptFn toolInterceptor;
    bool toolInterceptorOnlyForWrites = false;
    /// Reports every tool executed inside a delegated task (tool, args, result).
    std::function<void(const QString &, const QJsonObject &, const QJsonObject &)> delegatedToolObserver;
    AiToolLoopGuard *loopGuard = nullptr;
    std::shared_ptr<IAiModelTransport> subagentTransport;
};

/// Configuration for a single AiAgentRunner execution.
struct AICORE_EXPORT AiAgentRunnerConfig {
    AiProviderProfile profile;
    QString systemPrompt;
    AiToolScope toolScope = AiToolScope::Auto;
    bool compactTools = false;
    AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto;
    int maxSteps = 12;
    bool stopOnDeniedWrite = false;
    QStringList attachedExtensions;
    bool readOnlyAttachments = true;
    QSet<QString> initialActiveGroups;
    int contextWindowTokens = 128000;
    bool autoCompactContext = true;
    AiExecutionBudget executionBudget;
    bool enableCycleGuard = true;
    QJsonArray initialMessages;
    bool enableParallelReads = true;
    AiParallelScheduleConfig parallelScheduleConfig;
    bool enableStreaming = true;
    bool enablePromptCaching = true;
    int maxOutputTokens = 0;
    int maxDegenerateRetries = 0; // >0 retries INVALID_TOOL_ARGUMENTS / EMPTY_RESPONSE before mutating history
    bool autoActivateToolGroups = true;
    bool attachVisionImages = true;
    int maxVisionImagesPerTurn = 4;
    int maxMalformedJsonRepairTurns = 2;
    int maxCotLoopRecoveries = 2;
    int maxVerificationCorrectiveTurns = 1;
    bool allowStepLimitWrapup = false;
    int delegationDepth = 0;
    QString userRequestText; // what the user typed; the prompt of the first turn can also hold attached context
    QString sessionSpillDir;
};

/// Headless unified agent loop & state machine (AG02).
/// Zero QtWidgets dependencies. Observers attach with weak lifetime guards so closed UI tabs
/// cannot be invoked after destruction.
class AICORE_EXPORT AiAgentRunner : public std::enable_shared_from_this<AiAgentRunner>
{
public:
    using ObserverFn = std::function<void(const AiAgentEvent &)>;

    AiAgentRunner(const AiRunContext &runCtx,
                  const AiAgentRunnerConfig &config,
                  const AiAgentRunnerDeps &deps);

    static QString stateToString(AiAgentRunState state);
    static bool isTerminalState(AiAgentRunState state);

    QString runId() const { return mRunCtx.runId; }
    const AiRunContext &runContext() const { return mRunCtx; }
    AiAgentRunState state() const { return mState; }
    AiRunDeliveryStatus deliveryStatus() const { return mDeliveryStatus; }
    QString lastDeliveryReason() const { return mLastDeliveryReason; }
    const AiTargetVerificationLedger &verificationLedger() const { return mVerificationLedger; }
    void registerArtifactDependency(const QString &derivedPath, const QString &upstreamPath);
    quint64 stateVersion() const { return mStateVersion; }
    int currentStep() const { return mStepCount; }
    const QJsonArray &messages() const { return mMessages; }
    const QList<AiAgentEvent> &events() const { return mEvents; }
    const QList<AiAgentToolExecutionRecord> &toolTrace() const { return mToolTrace; }
    const QSet<QString> &activeGroups() const { return mActiveGroups; }
    QString finalAnswer() const { return mFinalAnswer; }
    QString lastError() const { return mLastError; }
    QString pendingQuestion() const { return mPendingQuestion; }
    QStringList pendingOptions() const { return mPendingOptions; }
    const AiWorkingContextDigest &workingDigest() const { return mWorkingDigest; }
    void setWorkingDigest(const AiWorkingContextDigest &digest) { mWorkingDigest = digest; }
    const AiMeasuredContextBudget &lastMeasuredBudget() const { return mLastMeasuredBudget; }

    /// Core Plan Mode staging & quick-edit re-approval helpers (AG05).
    AiStagedPlanSnapshot stagePlanForApproval(const QList<AiStagedPlanAction> &actions,
                                              const QString &summaryText = QString());
    bool applyPlanQuickEdit(const QString &actionId,
                            const QJsonObject &editedArgs,
                            const QString &editedVerifiedDraftSha256 = QString(),
                            QString *errOut = nullptr);
    bool hasStagedPlan() const { return !mStagedPlanId.isEmpty() && mPlanStaging.hasPlan(mStagedPlanId); }
    AiStagedPlanSnapshot stagedPlan() const { return mPlanStaging.snapshot(mStagedPlanId); }
    const AiPlanPublishOutcome &lastPublishOutcome() const { return mLastPublishOutcome; }
    const AiExecutionBudget &executionBudget() const { return mExecutionBudget; }
    AiDependencyPlan &dependencyPlan() { return mDependencyPlan; }
    const AiDependencyPlan &dependencyPlan() const { return mDependencyPlan; }
    const QJsonObject &incompleteReport() const { return mIncompleteReport; }

    /// Live DAG dependency plan, selective replanning & specialist telemetry helpers (APP02).
    void setDependencyPlanSteps(const QList<AiPlanStep> &steps);
    bool markDependencyStepDone(const QString &stepId, const QString &resultSummary = QString());
    bool markDependencyStepFailed(const QString &stepId, const QString &error);
    QStringList replanDependencyTarget(const QString &targetKey,
                                       const AiDocumentRef *updatedDocRef = nullptr);
    AiSpecialistProposal delegateToSpecialist(const AiSpecialistTaskRequest &request,
                                              const std::shared_ptr<IAiModelTransport> &specialistTransport = nullptr);

    int compactionCount() const { return mCompactionCount; }
    int degenerateRetryCount() const { return mTotalDegenerateRetries; }
    int malformedJsonRepairCount() const { return mMalformedJsonRepairTurnsUsed; }
    int cotLoopRecoveryCount() const { return mCotLoopRecoveries; }
    int verificationCorrectiveTurnCount() const { return mVerificationCorrectiveTurnsUsed; }
    int parallelBatchesExecuted() const { return mParallelBatchesExecuted; }
    int parallelReadsExecuted() const { return mParallelReadsExecuted; }
    int replanCount() const { return mReplanCount; }
    /// Steps that failed in spite of the final answer, see unfinishedWorkNote(). Empty when everything was done.
    const QString &unfinishedNote() const { return mUnfinishedNote; }
    const QJsonArray &specialistProposalRecords() const { return mSpecialistProposalRecords; }

    /// Registers an event listener protected by a weak lifetime token (expired guards are skipped).
    int addObserver(std::weak_ptr<void> guard, ObserverFn observer);
    void removeObserver(int observerId);

    /// Commands checked against `expectedStateVersion` to prevent stale/duplicate transitions.
    AiAgentCommandResult start(quint64 expectedStateVersion, const QString &userPrompt);
    AiAgentCommandResult answer(quint64 expectedStateVersion, const QString &userAnswer);
    AiAgentCommandResult continueTurn(quint64 expectedStateVersion,
                                      const QString &nextUserPrompt,
                                      const QStringList &attachedExtensions = QStringList());
    AiAgentCommandResult approve(quint64 expectedStateVersion, const QJsonObject &approvalMeta = QJsonObject{});
    AiAgentCommandResult reject(quint64 expectedStateVersion, const QString &reason = QString());
    AiAgentCommandResult cancel(quint64 expectedStateVersion);
    AiAgentCommandResult resume(quint64 expectedStateVersion, const AiRunContext *reauthorizedCtx = nullptr);

    AiReplayRunRecord toReplayRecord() const;
    QJsonObject snapshotStateJson() const;
    AiRunCheckpoint exportCheckpoint(const QString &sessionId = QString()) const;
    bool restoreFromCheckpoint(const AiRunCheckpoint &checkpoint, QString *errOut = nullptr);

private:
    struct ObserverEntry {
        int id = 0;
        std::weak_ptr<void> guard;
        ObserverFn fn;
    };

    qint64 nowUtcMs() const;
    void emitEvent(const QString &kind, const QString &stepId, const QJsonObject &payload = QJsonObject{});
    void transitionTo(AiAgentRunState next, const QString &kind, const QString &stepId, const QJsonObject &payload = QJsonObject{});
    bool refreshAndValidatePolicy(const QString &stageLabel, const QString &stepId);
    void pumpLoop();
    void handleModelResponse(const QString &responseId, const AiLlmResponse &resp, const QString &stepId);
    void finishExecutedToolRecord(const AiToolCall &tc,
                                  const QJsonObject &normArgs,
                                  const QJsonObject &rawToolResult,
                                  qint64 elapsedMs,
                                  const QString &stepId,
                                  const QStringList &normalizationNotes = QStringList(),
                                  bool blockedBySandbox = false,
                                  const QString &loopWarnHint = QString());
    void completeToolCallExecution(const AiToolCall &tc,
                                   const QJsonObject &normArgs,
                                   QJsonObject rawToolResult,
                                   qint64 elapsedMs,
                                   const QString &stepId,
                                   const QString &beforeSha,
                                   const QStringList &normNotes,
                                   bool blockedBySandbox,
                                   QString loopWarnHint,
                                   bool ranOnGuiThread,
                                   bool isHeavyTool);
    void processNextPendingToolCall();
    void finalizePendingToolBatch();
    void flushPendingVisionImagesToMessages();
    bool tryAutoActivateGroups(const AiToolCall &tc,
                               AiToolCatalogValidation &catValInOut,
                               const QString &stepId);
    bool tryExecuteParallelReadBatch(const QList<AiToolCall> &calls, const QString &stepId);
    void finalizeVerificationFailure(const QString &stepId);
    void finalizeStaleFailure(const QString &stepId);
    QString ensureSessionSpillDir();
    QJsonArray resolveToolsForRequest(bool compactTools, AiToolScope scope, const QSet<QString> &groups) const;
    QJsonArray toolsOfForm(int form) const; // see mRequestForm
    QJsonArray messagesOfForm(int form) const;
    /// What the user must know in spite of the words of the model: a step that failed and was not done in another way,
    /// or a requested file that does not exist. Empty when there is nothing to say.
    QString unfinishedWorkNote(const QString &answer) const;
    QString userRequest() const { return mConfig.userRequestText.isEmpty() ? mTurnPrompt : mConfig.userRequestText; }
    AiAgentCommandResult makeConflictResult() const;

    AiRunContext mRunCtx;
    AiAgentRunnerConfig mConfig;
    AiAgentRunnerDeps mDeps;
    std::shared_ptr<AiToolCatalog> mCatalog;

    AiAgentRunState mState = AiAgentRunState::Created;
    quint64 mStateVersion = 0;
    qint64 mEventSeq = 0;
    qint64 mStartedAtUtcMs = 0;
    qint64 mFinishedAtUtcMs = 0;
    int mStepCount = 0;
    int mRequestSequence = 0;
    int mNextObserverId = 1;

    QJsonArray mMessages;
    QSet<QString> mActiveGroups;
    QSet<QString> mSeenResponseIds;
    bool mLastResponseWasDuplicate = false;
    QList<AiAgentEvent> mEvents;
    QList<AiAgentToolExecutionRecord> mToolTrace;
    QList<ObserverEntry> mObservers;

    QString mPendingChoiceCallId;
    QString mPendingQuestion;
    QStringList mPendingOptions;
    QString mFinalAnswer;
    QString mLastError;
    QStringList mDecisions;
    QStringList mProducedArtifacts;
    AiWorkingContextDigest mWorkingDigest;
    AiMeasuredContextBudget mLastMeasuredBudget;

    // The request in the form that fits the window of the model.
    struct FittedRequest {
        QJsonArray messages;
        QJsonArray tools;
        QString refusal; // not empty: even the smallest form does not fit
    };
    /// Chooses the shortest necessary form (as configured, economy, active tool groups only), compacts the history
    /// and measures the result.
    FittedRequest fitRequestToWindow(const QString &stepId, bool withoutTools);
    /// Shortens the request after the server reported an overflow. False when nothing can be shortened any more.
    bool recoverFromContextOverflow(const AiLlmResponse &resp, const QString &stepId);
    bool compactHistory(const QString &stepId, int keepTail, bool force, int toolTokens);
    int effectiveWindow() const;
    int calibrated(int estimatedTokens) const;
    /// Tells the observers once per run what was switched off or reduced for this model.
    void notifyCapability(const QString &id, const QString &text, const QString &stepId);

    int mRequestForm = 0;              // 0 as configured, 1 economy, 2 economy with the active tool groups only,
                                       // 3 only the groups named by the request and by the model, 4 only by the model
    QSet<QString> mRequestedGroups;    // groups the model asked for or used in this run
    QString mTurnPrompt;
    QString mUnfinishedNote;
    int mTurnTraceStart = 0;           // first tool record of the current user turn
    int mBlockedRepeatsInRow = 0;
    std::shared_ptr<int> mAlive = std::make_shared<int>(0); // callbacks of the transport can outlive the runner
    QString mEconomyPrompt;
    double mTokenCalibration = 1.0;    // tokens reported by the server / own estimate
    int mLastEstimatedTokens = 0;
    int mOverflowRecoveries = 0;
    int mUnofferedCallCorrections = 0;
    QSet<QString> mCapabilityNotices;
    AiPlanStagingService mPlanStaging;
    QString mStagedPlanId;
    AiPlanPublishOutcome mLastPublishOutcome;
    AiExecutionBudget mExecutionBudget;
    AiDependencyPlan mDependencyPlan;
    AiCycleAndNoOpGuard mCycleGuard;
    QJsonObject mIncompleteReport;
    AiTargetVerificationLedger mVerificationLedger;
    AiRunDeliveryStatus mDeliveryStatus = AiRunDeliveryStatus::Answer;
    QString mLastDeliveryReason;
    bool mHadAnyMutationAttempt = false;
    bool mAwaitingAsyncTransport = false;
    bool mInPumpLoop = false;
    int mCompactionCount = 0;
    int mConsecutiveDegenerateRetries = 0;
    int mTotalDegenerateRetries = 0;
    int mMalformedJsonRepairTurnsUsed = 0;
    bool mAwaitingMalformedJsonRepair = false;
    QString mLastParseFailedToolName;
    QString mStepReasoningBuffer;
    int mLastCotCheckLen = 0;
    bool mStepHasTextDelta = false;
    bool mStepCotLoopAborted = false;
    int mCotLoopRecoveries = 0;
    bool mHasForcedReasoningEffort = false;
    AiReasoningEffort mForcedReasoningEffort = AiReasoningEffort::Auto;
    int mVerificationCorrectiveTurnsUsed = 0;
    bool mAwaitingVerificationCorrectiveTurn = false;
    bool mAwaitingStaleCorrectiveTurn = false;
    QString mSavedFinalAnswerBeforeCorrection;
    bool mStepLimitWrapupSent = false;
    bool mAwaitingStepLimitWrapup = false;
    QJsonArray mTurnPendingVisionImages;
    int mParallelBatchesExecuted = 0;
    int mParallelReadsExecuted = 0;
    int mReplanCount = 0;
    QJsonArray mSpecialistProposalRecords;
    std::shared_ptr<int> mAliveToken = std::make_shared<int>(1);
    QList<AiToolCall> mPendingToolCalls;
    int mPendingToolIndex = 0;
    QString mPendingToolStepId;
    bool mAsyncToolInFlight = false;
};

#endif // AIAGENTRUNNER_H
