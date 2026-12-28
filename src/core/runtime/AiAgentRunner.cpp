#include "AiAgentRunner.h"
#include "AiContextCompactor.h"
#include "AiRuntimeTelemetry.h"
#include "AiToolAccessPolicy.h"
#include "AiToolCancellation.h"
#include "artifacts/AiWorkspaceOverlay.h"
#include "runtime/AiRunCheckpointStore.h"
#include "runtime/AiSpecialistDelegator.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>
#include <QUuid>

#ifdef Q_OS_WIN
#include <objbase.h>
#endif

namespace {

bool isMutatingEffectSet(AiToolEffects effects)
{
    return effects.testFlag(AiToolEffect::ExportFile) ||
           effects.testFlag(AiToolEffect::MutateProject) ||
           effects.testFlag(AiToolEffect::ScheduleMutate);
}

QString extractTargetKeyFromTool(const QString &toolName,
                                 const QString &callId,
                                 const QJsonObject &normArgs,
                                 const QJsonObject &rawToolResult)
{
    const QJsonObject resObj = rawToolResult.value(QStringLiteral("result")).toObject();
    for (const QString &k : {QStringLiteral("output_path"), QStringLiteral("pdf_album_path"), QStringLiteral("output_pdf"),
                             QStringLiteral("staged_target_path"), QStringLiteral("file_path")}) {
        const QString v = resObj.value(k).toString().trimmed();
        if (!v.isEmpty()) return v;
    }
    for (const QString &k : {QStringLiteral("output_path"), QStringLiteral("output_pdf"),
                             QStringLiteral("file_path"), QStringLiteral("path")}) {
        const QString v = normArgs.value(k).toString().trimmed();
        if (!v.isEmpty()) return v;
    }
    return QStringLiteral("%1#%2").arg(toolName, callId);
}

void registerToolDependencies(AiTargetVerificationLedger &ledger,
                              const QString &derivedKey,
                              const QJsonObject &normArgs)
{
    if (derivedKey.isEmpty() || !QFileInfo::exists(derivedKey)) {
        return;
    }
    const QString srcFile = normArgs.value(QStringLiteral("file_path")).toString().trimmed();
    if (!srcFile.isEmpty() && AiTargetVerificationLedger::normalizeTargetKey(srcFile) !=
                                  AiTargetVerificationLedger::normalizeTargetKey(derivedKey)) {
        ledger.registerDependency(derivedKey, srcFile);
    }
    for (const QJsonValue &dv : normArgs.value(QStringLiteral("drawings")).toArray()) {
        const QString dp = dv.isObject()
            ? dv.toObject().value(QStringLiteral("file_path")).toString().trimmed()
            : dv.toString().trimmed();
        if (!dp.isEmpty()) {
            ledger.registerDependency(derivedKey, dp);
        }
    }
}

} // namespace

// ============================================================================
// AiAgentEvent
// ============================================================================

QJsonObject AiAgentEvent::toJson() const
{
    return QJsonObject{
        {QStringLiteral("seq"), seq},
        {QStringLiteral("step_id"), stepId},
        {QStringLiteral("run_id"), runId},
        {QStringLiteral("state"), AiAgentRunner::stateToString(state)},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("payload"), payload},
        {QStringLiteral("timestamp_utc_ms"), timestampUtcMs}
    };
}

// ============================================================================
// AiAgentRunner
// ============================================================================

AiAgentRunner::AiAgentRunner(const AiRunContext &runCtx,
                             const AiAgentRunnerConfig &config,
                             const AiAgentRunnerDeps &deps)
    : mRunCtx(runCtx)
    , mConfig(config)
    , mDeps(deps)
    , mExecutionBudget(config.executionBudget)
{
    mCatalog = deps.toolCatalog ? deps.toolCatalog : std::make_shared<AiToolCatalog>(deps.toolService);
    mActiveGroups = mConfig.initialActiveGroups;
    if (!mConfig.attachedExtensions.isEmpty()) {
        mActiveGroups.unite(mCatalog->detectGroups(QString(), mConfig.attachedExtensions, mConfig.readOnlyAttachments));
    }
    if (mConfig.readOnlyAttachments) {
        mActiveGroups.remove(QStringLiteral("dwg_edit"));
    }
    ensureSessionSpillDir();
}

QString AiAgentRunner::ensureSessionSpillDir()
{
    if (!mConfig.sessionSpillDir.trimmed().isEmpty()) {
        if (mRunCtx.accessContext.sessionSpillDir.trimmed().isEmpty()) {
            mRunCtx.accessContext.sessionSpillDir = mConfig.sessionSpillDir.trimmed();
        }
        return mConfig.sessionSpillDir.trimmed();
    }
    if (!mRunCtx.accessContext.sessionSpillDir.trimmed().isEmpty()) {
        return mRunCtx.accessContext.sessionSpillDir.trimmed();
    }
    QString safeRunId = mRunCtx.runId;
    safeRunId.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]")), QStringLiteral("_"));
    safeRunId = safeRunId.left(64);
    if (safeRunId.isEmpty()) {
        safeRunId = QUuid::createUuid().toString(QUuid::Id128).left(12);
    }
    const QString dirPath = QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_spills/%1").arg(safeRunId));
    mRunCtx.accessContext.sessionSpillDir = dirPath;
    return dirPath;
}

QString AiAgentRunner::stateToString(AiAgentRunState state)
{
    switch (state) {
    case AiAgentRunState::Created: return QStringLiteral("created");
    case AiAgentRunState::Planning: return QStringLiteral("planning");
    case AiAgentRunState::RequestingModel: return QStringLiteral("requesting_model");
    case AiAgentRunState::ValidatingCalls: return QStringLiteral("validating_calls");
    case AiAgentRunState::Executing: return QStringLiteral("executing");
    case AiAgentRunState::Checking: return QStringLiteral("checking");
    case AiAgentRunState::WaitingInput: return QStringLiteral("waiting_input");
    case AiAgentRunState::WaitingApproval: return QStringLiteral("waiting_approval");
    case AiAgentRunState::Publishing: return QStringLiteral("publishing");
    case AiAgentRunState::Completed: return QStringLiteral("completed");
    case AiAgentRunState::Rejected: return QStringLiteral("rejected");
    case AiAgentRunState::Stale: return QStringLiteral("stale");
    case AiAgentRunState::Cancelling: return QStringLiteral("cancelling");
    case AiAgentRunState::Cancelled: return QStringLiteral("cancelled");
    case AiAgentRunState::ReconciliationRequired: return QStringLiteral("reconciliation_required");
    case AiAgentRunState::Failed: return QStringLiteral("failed");
    }
    return QStringLiteral("failed");
}

bool AiAgentRunner::isTerminalState(AiAgentRunState state)
{
    return state == AiAgentRunState::Completed ||
           state == AiAgentRunState::Rejected ||
           state == AiAgentRunState::Stale ||
           state == AiAgentRunState::Cancelled ||
           state == AiAgentRunState::ReconciliationRequired ||
           state == AiAgentRunState::Failed;
}

qint64 AiAgentRunner::nowUtcMs() const
{
    return mDeps.clock ? mDeps.clock() : QDateTime::currentMSecsSinceEpoch();
}

int AiAgentRunner::addObserver(std::weak_ptr<void> guard, ObserverFn observer)
{
    if (!observer) return 0;
    const int id = mNextObserverId++;
    mObservers.append(ObserverEntry{id, std::move(guard), std::move(observer)});
    return id;
}

void AiAgentRunner::removeObserver(int observerId)
{
    for (int i = mObservers.size() - 1; i >= 0; --i) {
        if (mObservers.at(i).id == observerId) {
            mObservers.removeAt(i);
        }
    }
}

void AiAgentRunner::emitEvent(const QString &kind, const QString &stepId, const QJsonObject &payload)
{
    AiAgentEvent ev;
    ev.seq = ++mEventSeq;
    ev.stepId = stepId;
    ev.runId = mRunCtx.runId;
    ev.state = mState;
    ev.kind = kind;
    ev.payload = payload;
    ev.timestampUtcMs = nowUtcMs();
    mEvents.append(ev);

    // Invoke only observers whose weak lifetime guard is still alive (UI close safety)
    QList<ObserverFn> liveFns;
    for (int i = mObservers.size() - 1; i >= 0; --i) {
        auto locked = mObservers.at(i).guard.lock();
        if (!locked) {
            mObservers.removeAt(i);
            continue;
        }
        liveFns.prepend(mObservers.at(i).fn);
    }
    for (const ObserverFn &fn : liveFns) {
        fn(ev);
    }
}

void AiAgentRunner::registerArtifactDependency(const QString &derivedPath, const QString &upstreamPath)
{
    mVerificationLedger.registerDependency(derivedPath, upstreamPath);
}

void AiAgentRunner::transitionTo(AiAgentRunState next,
                                 const QString &kind,
                                 const QString &stepId,
                                 const QJsonObject &payload)
{
    mState = next;
    ++mStateVersion;
    if (next == AiAgentRunState::WaitingInput) {
        mDeliveryStatus = AiRunDeliveryStatus::Waiting;
    } else if (next == AiAgentRunState::WaitingApproval) {
        mDeliveryStatus = hasStagedPlan() ? AiRunDeliveryStatus::Draft : AiRunDeliveryStatus::Waiting;
    } else if (next == AiAgentRunState::Failed || next == AiAgentRunState::Rejected ||
               next == AiAgentRunState::Cancelled || next == AiAgentRunState::Stale) {
        mDeliveryStatus = mVerificationLedger.hasAnyVerified()
            ? AiRunDeliveryStatus::PartialResult
            : AiRunDeliveryStatus::Error;
    }
    if (isTerminalState(next) && mFinishedAtUtcMs == 0) {
        mFinishedAtUtcMs = nowUtcMs();
    }
    emitEvent(kind, stepId, payload);
}

AiAgentCommandResult AiAgentRunner::makeConflictResult() const
{
    AiAgentCommandResult res;
    res.accepted = false;
    res.denialCode = QStringLiteral("state_version_conflict");
    res.error = QStringLiteral("Конфликт версии состояния AiAgentRunner (текущая версия=%1).")
                    .arg(mStateVersion);
    res.stateVersion = mStateVersion;
    res.state = mState;
    return res;
}

bool AiAgentRunner::refreshAndValidatePolicy(const QString &stageLabel, const QString &stepId)
{
    QString code, reason;
    if (mDeps.policyRefresh) {
        if (!mDeps.policyRefresh(mRunCtx, &code, &reason)) {
            mLastError = reason.isEmpty()
                ? QStringLiteral("Политика запуска отклонила выполнение на этапе '%1'.").arg(stageLabel)
                : reason;
            mDecisions.append(QStringLiteral("policy_blocked:%1").arg(code));
            transitionTo(AiAgentRunState::Failed, QStringLiteral("policy_blocked"), stepId,
                         QJsonObject{{QStringLiteral("stage"), stageLabel},
                                     {QStringLiteral("denial_code"), code},
                                     {QStringLiteral("error"), mLastError}});
            return false;
        }
    }
    if (!mRunCtx.validate(&code, &reason, nowUtcMs())) {
        mLastError = reason;
        mDecisions.append(QStringLiteral("run_ctx_denied:%1").arg(code));
        const AiAgentRunState nextState = (code == QLatin1String("run_cancelled"))
            ? AiAgentRunState::Cancelled
            : AiAgentRunState::Failed;
        transitionTo(nextState,
                     nextState == AiAgentRunState::Cancelled ? QStringLiteral("cancelled") : QStringLiteral("policy_blocked"),
                     stepId,
                     QJsonObject{{QStringLiteral("stage"), stageLabel},
                                 {QStringLiteral("denial_code"), code},
                                 {QStringLiteral("error"), mLastError}});
        return false;
    }
    return true;
}

QJsonArray AiAgentRunner::resolveToolsForRequest() const
{
    if (mCatalog) {
        return mCatalog->openAiDefinitions(mConfig.compactTools, mConfig.toolScope, mActiveGroups);
    }
    if (!mDeps.toolService) return {};
    if (mConfig.toolScope == AiToolScope::Auto) {
        return mDeps.toolService->openAiToolDefinitionsForGroups(mConfig.compactTools, mActiveGroups);
    }
    return mDeps.toolService->openAiToolDefinitions(mConfig.compactTools, AiToolScope::All);
}

AiAgentCommandResult AiAgentRunner::start(quint64 expectedStateVersion, const QString &userPrompt)
{
    if (expectedStateVersion != mStateVersion || mState != AiAgentRunState::Created) {
        return makeConflictResult();
    }
    if (!mDeps.toolService || !mDeps.transport) {
        AiAgentCommandResult err;
        err.accepted = false;
        err.denialCode = QStringLiteral("missing_dependencies");
        err.error = QStringLiteral("Не заданы toolService или transport для AiAgentRunner.");
        err.stateVersion = mStateVersion;
        err.state = mState;
        return err;
    }

    mStartedAtUtcMs = nowUtcMs();
    const QString stepId = QStringLiteral("step_0");
    if (!refreshAndValidatePolicy(QStringLiteral("start"), stepId)) {
        return AiAgentCommandResult{false, QStringLiteral("policy_denied"), mLastError, mStateVersion, mState};
    }

    if (!mConfig.initialMessages.isEmpty()) {
        mMessages = mConfig.initialMessages;
        if (!mConfig.systemPrompt.trimmed().isEmpty()) {
            const bool hasSysAt0 = !mMessages.isEmpty() &&
                mMessages.first().toObject().value(QStringLiteral("role")).toString() == QLatin1String("system");
            if (!hasSysAt0) {
                mMessages.prepend(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                                              {QStringLiteral("content"), mConfig.systemPrompt}});
            }
        }
        bool appendUser = !userPrompt.isEmpty();
        if (appendUser && !mMessages.isEmpty()) {
            const QJsonObject tail = mMessages.last().toObject();
            if (tail.value(QStringLiteral("role")).toString() == QLatin1String("user") &&
                tail.value(QStringLiteral("content")).toString() == userPrompt) {
                appendUser = false;
            }
        }
        if (appendUser) {
            // User prompt is untrusted text data, isolated from trusted AiRunContext capabilities
            mMessages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                         {QStringLiteral("content"), userPrompt}});
        }
    } else {
        mMessages = QJsonArray{};
        if (!mConfig.systemPrompt.trimmed().isEmpty()) {
            mMessages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                                         {QStringLiteral("content"), mConfig.systemPrompt}});
        }
        // User prompt is untrusted text data, isolated from trusted AiRunContext capabilities
        mMessages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                     {QStringLiteral("content"), userPrompt}});
    }

    const QSet<QString> ctxGroups = mCatalog
        ? mCatalog->detectGroups(userPrompt, mConfig.attachedExtensions, mConfig.readOnlyAttachments)
        : AiAgentService::detectToolGroupsForContext(userPrompt, mConfig.attachedExtensions);
    mActiveGroups.unite(ctxGroups);
    if (mConfig.readOnlyAttachments) {
        mActiveGroups.remove(QStringLiteral("dwg_edit"));
    }

    transitionTo(AiAgentRunState::Planning, QStringLiteral("state_changed"), stepId,
                 QJsonObject{{QStringLiteral("prompt_length"), userPrompt.size()}});

    AiAgentCommandResult accepted{true, QString(), QString(), mStateVersion, mState};
    pumpLoop();
    return accepted;
}

AiAgentCommandResult AiAgentRunner::answer(quint64 expectedStateVersion, const QString &userAnswer)
{
    if (expectedStateVersion != mStateVersion || mState != AiAgentRunState::WaitingInput) {
        return makeConflictResult();
    }
    const QString stepId = QStringLiteral("step_%1_answer").arg(mStepCount);
    if (!refreshAndValidatePolicy(QStringLiteral("answer"), stepId)) {
        return AiAgentCommandResult{false, QStringLiteral("policy_denied"), mLastError, mStateVersion, mState};
    }

    if (!mPendingChoiceCallId.isEmpty()) {
        mMessages.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("tool")},
            {QStringLiteral("tool_call_id"), mPendingChoiceCallId},
            {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(QJsonObject{
                {QStringLiteral("selected_answer"), userAnswer}
            }).toJson(QJsonDocument::Compact))}
        });
        mPendingChoiceCallId.clear();
    } else {
        mMessages.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), userAnswer}
        });
    }
    mPendingQuestion.clear();
    mPendingOptions.clear();
    mDecisions.append(QStringLiteral("user_answered:%1").arg(userAnswer.left(64)));

    transitionTo(AiAgentRunState::Checking, QStringLiteral("state_changed"), stepId);
    AiAgentCommandResult accepted{true, QString(), QString(), mStateVersion, mState};
    pumpLoop();
    return accepted;
}

AiAgentCommandResult AiAgentRunner::continueTurn(quint64 expectedStateVersion,
                                                 const QString &nextUserPrompt,
                                                 const QStringList &attachedExtensions)
{
    if (expectedStateVersion != mStateVersion
        || (mState != AiAgentRunState::Completed && mState != AiAgentRunState::WaitingInput)) {
        return makeConflictResult();
    }
    const QString stepId = QStringLiteral("step_%1_continue").arg(mStepCount);
    if (!refreshAndValidatePolicy(QStringLiteral("continue_turn"), stepId)) {
        return AiAgentCommandResult{false, QStringLiteral("policy_denied"), mLastError, mStateVersion, mState};
    }

    if (mState == AiAgentRunState::WaitingInput && !mPendingChoiceCallId.isEmpty()) {
        mMessages.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("tool")},
            {QStringLiteral("tool_call_id"), mPendingChoiceCallId},
            {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(QJsonObject{
                {QStringLiteral("continued_with_user_turn"), true}
            }).toJson(QJsonDocument::Compact))}
        });
        mPendingChoiceCallId.clear();
    }
    mPendingQuestion.clear();
    mPendingOptions.clear();
    mTurnPendingVisionImages = QJsonArray{};
    mStepLimitWrapupSent = false;
    mAwaitingStepLimitWrapup = false;
    mAwaitingVerificationCorrectiveTurn = false;
    mAwaitingMalformedJsonRepair = false;
    mStepCotLoopAborted = false;
    mCycleGuard.reset();
    if (mDeps.loopGuard) {
        mDeps.loopGuard->reset();
    }

    for (const QString &ext : attachedExtensions) {
        if (!ext.isEmpty() && !mConfig.attachedExtensions.contains(ext)) {
            mConfig.attachedExtensions.append(ext);
        }
    }
    if (mCatalog) {
        mActiveGroups.unite(mCatalog->detectGroups(nextUserPrompt, attachedExtensions, mConfig.readOnlyAttachments));
    } else {
        mActiveGroups.unite(AiAgentService::detectToolGroupsForContext(nextUserPrompt, attachedExtensions));
    }
    mMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), nextUserPrompt}
    });
    mDecisions.append(QStringLiteral("continue_turn"));

    transitionTo(AiAgentRunState::Planning, QStringLiteral("state_changed"), stepId);
    AiAgentCommandResult accepted{true, QString(), QString(), mStateVersion, mState};
    pumpLoop();
    return accepted;
}

AiStagedPlanSnapshot AiAgentRunner::stagePlanForApproval(const QList<AiStagedPlanAction> &actions,
                                                               const QString &summaryText)
{
    const AiStagedPlanSnapshot snap = mPlanStaging.stageActions(mRunCtx.runId, actions);
    mStagedPlanId = snap.planId;
    if (!summaryText.isEmpty()) {
        mPendingQuestion = summaryText;
    }
    const QString stepId = QStringLiteral("step_%1_stage").arg(mStepCount);
    mDecisions.append(QStringLiteral("plan_staged:%1").arg(snap.planId));
    transitionTo(AiAgentRunState::WaitingApproval, QStringLiteral("plan_staged"), stepId, snap.toJson());
    return snap;
}

bool AiAgentRunner::applyPlanQuickEdit(const QString &actionId,
                                         const QJsonObject &editedArgs,
                                         const QString &editedVerifiedDraftSha256,
                                         QString *errOut)
{
    if (mStagedPlanId.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В текущем запуске нет подготовленного плана.");
        return false;
    }
    if (!mPlanStaging.applyQuickEdit(mStagedPlanId, actionId, editedArgs, editedVerifiedDraftSha256, errOut)) {
        return false;
    }
    const AiStagedPlanSnapshot snap = mPlanStaging.snapshot(mStagedPlanId);
    const QString stepId = QStringLiteral("step_%1_quick_edit").arg(mStepCount);
    mDecisions.append(QStringLiteral("plan_quick_edited:%1").arg(actionId));
    // Bump state version & return to WaitingApproval so any earlier approval token is invalidated
    transitionTo(AiAgentRunState::WaitingApproval, QStringLiteral("plan_quick_edited"), stepId, snap.toJson());
    return true;
}

AiAgentCommandResult AiAgentRunner::approve(quint64 expectedStateVersion, const QJsonObject &approvalMeta)
{
    if (expectedStateVersion != mStateVersion || mState != AiAgentRunState::WaitingApproval) {
        return makeConflictResult();
    }
    const QString stepId = QStringLiteral("step_%1_approve").arg(mStepCount);
    if (!refreshAndValidatePolicy(QStringLiteral("approve"), stepId)) {
        return AiAgentCommandResult{false, QStringLiteral("policy_denied"), mLastError, mStateVersion, mState};
    }

    if (mStagedPlanId.isEmpty()) {
        transitionTo(AiAgentRunState::Publishing, QStringLiteral("state_changed"), stepId, approvalMeta);
        mDecisions.append(QStringLiteral("approved"));
        transitionTo(AiAgentRunState::Completed, QStringLiteral("completed"), stepId, approvalMeta);
        return AiAgentCommandResult{true, QString(), QString(), mStateVersion, mState};
    }

    const AiStagedPlanSnapshot currentSnap = mPlanStaging.snapshot(mStagedPlanId);
    QStringList approvedIds;
    for (const QJsonValue &v : approvalMeta.value(QStringLiteral("approved_action_ids")).toArray()) {
        approvedIds << v.toString();
    }
    QStringList rejectedIds;
    for (const QJsonValue &v : approvalMeta.value(QStringLiteral("rejected_action_ids")).toArray()) {
        rejectedIds << v.toString();
    }
    if (approvedIds.isEmpty() && rejectedIds.isEmpty()) {
        for (const AiStagedPlanAction &a : currentSnap.actions) {
            if (a.blockReasons.isEmpty()) {
                approvedIds << a.actionId;
            }
        }
    }

    QString decideErr;
    if (!mPlanStaging.decideActions(mStagedPlanId, currentSnap.approvalVersion, approvedIds, rejectedIds, &decideErr)) {
        mLastError = decideErr;
        return AiAgentCommandResult{false, QStringLiteral("plan_decide_failed"), decideErr, mStateVersion, mState};
    }

    const quint64 postDecideVer = mPlanStaging.snapshot(mStagedPlanId).approvalVersion;
    const QString idempotencyKey = approvalMeta.value(QStringLiteral("idempotency_key")).toString().trimmed().isEmpty()
        ? QStringLiteral("%1_%2_v%3").arg(mRunCtx.runId, mStagedPlanId).arg(expectedStateVersion)
        : approvalMeta.value(QStringLiteral("idempotency_key")).toString().trimmed();

    transitionTo(AiAgentRunState::Publishing, QStringLiteral("state_changed"), stepId, approvalMeta);
    mLastPublishOutcome = mPlanStaging.publishApproved(
        mStagedPlanId,
        postDecideVer,
        idempotencyKey,
        mDeps.planRevisionCheck,
        mDeps.planApplyAction);

    if (mLastPublishOutcome.conflictStale) {
        mLastError = mLastPublishOutcome.error;
        mDecisions.append(QStringLiteral("plan_stale_r18"));
        transitionTo(AiAgentRunState::Stale, QStringLiteral("conflict_stale"), stepId, mLastPublishOutcome.toJson());
        return AiAgentCommandResult{false, mLastPublishOutcome.denialCode, mLastError, mStateVersion, mState};
    }
    if (mLastPublishOutcome.reconciliationRequired) {
        mLastError = mLastPublishOutcome.error;
        mDecisions.append(QStringLiteral("plan_reconciliation_required"));
        transitionTo(AiAgentRunState::ReconciliationRequired, QStringLiteral("reconciliation_required"), stepId, mLastPublishOutcome.toJson());
        return AiAgentCommandResult{false, mLastPublishOutcome.denialCode, mLastError, mStateVersion, mState};
    }
    if (mLastPublishOutcome.finalStateLabel == QLatin1String("rejected")) {
        mDecisions.append(QStringLiteral("plan_rejected"));
        transitionTo(AiAgentRunState::Rejected, QStringLiteral("rejected"), stepId, mLastPublishOutcome.toJson());
        return AiAgentCommandResult{true, QString(), QString(), mStateVersion, mState};
    }
    if (!mLastPublishOutcome.ok) {
        mLastError = mLastPublishOutcome.error;
        transitionTo(AiAgentRunState::Failed, QStringLiteral("failed"), stepId, mLastPublishOutcome.toJson());
        return AiAgentCommandResult{false, mLastPublishOutcome.denialCode, mLastError, mStateVersion, mState};
    }

    mDecisions.append(QStringLiteral("approved"));
    transitionTo(AiAgentRunState::Completed, QStringLiteral("completed"), stepId, mLastPublishOutcome.toJson());
    return AiAgentCommandResult{true, QString(), QString(), mStateVersion, mState};
}

AiAgentCommandResult AiAgentRunner::reject(quint64 expectedStateVersion, const QString &reason)
{
    if (expectedStateVersion != mStateVersion ||
        (mState != AiAgentRunState::WaitingApproval && mState != AiAgentRunState::WaitingInput)) {
        return makeConflictResult();
    }
    const QString stepId = QStringLiteral("step_%1_reject").arg(mStepCount);
    mLastError = reason.isEmpty() ? QStringLiteral("Отклонено пользователем.") : reason;
    mDecisions.append(QStringLiteral("rejected"));
    transitionTo(AiAgentRunState::Rejected, QStringLiteral("rejected"), stepId,
                 QJsonObject{{QStringLiteral("reason"), mLastError}});
    return AiAgentCommandResult{true, QString(), QString(), mStateVersion, mState};
}

AiAgentCommandResult AiAgentRunner::cancel(quint64 expectedStateVersion)
{
    if (expectedStateVersion != mStateVersion || isTerminalState(mState)) {
        return makeConflictResult();
    }
    const QString stepId = QStringLiteral("step_%1_cancel").arg(mStepCount);
    transitionTo(AiAgentRunState::Cancelling, QStringLiteral("cancelling"), stepId);
    mPendingToolCalls.clear();
    mPendingToolIndex = 0;
    mPendingToolStepId.clear();
    mAsyncToolInFlight = false;
    mRunCtx.cancel();
    if (mDeps.transport) {
        mDeps.transport->cancel();
    }
    mLastError = QStringLiteral("Выполнение агента отменено.");
    mDecisions.append(QStringLiteral("cancelled"));
    transitionTo(AiAgentRunState::Cancelled, QStringLiteral("cancelled"), stepId);
    return AiAgentCommandResult{true, QString(), QString(), mStateVersion, mState};
}

AiAgentCommandResult AiAgentRunner::resume(quint64 expectedStateVersion, const AiRunContext *reauthorizedCtx)
{
    if (expectedStateVersion != mStateVersion || isTerminalState(mState)) {
        return makeConflictResult();
    }
    const QString stepId = QStringLiteral("step_%1_resume").arg(mStepCount);
    if (reauthorizedCtx) {
        QString reason;
        if (!mRunCtx.reauthorizeForResume(reauthorizedCtx->accessContext,
                                          reauthorizedCtx->policySnapshotId,
                                          &reason)) {
            return AiAgentCommandResult{false, QStringLiteral("reauth_failed"), reason, mStateVersion, mState};
        }
    }
    if (!refreshAndValidatePolicy(QStringLiteral("resume"), stepId)) {
        return AiAgentCommandResult{false, QStringLiteral("policy_denied"), mLastError, mStateVersion, mState};
    }
    transitionTo(AiAgentRunState::Planning, QStringLiteral("state_changed"), stepId);
    AiAgentCommandResult accepted{true, QString(), QString(), mStateVersion, mState};
    pumpLoop();
    return accepted;
}

void AiAgentRunner::setDependencyPlanSteps(const QList<AiPlanStep> &steps)
{
    mDependencyPlan = AiDependencyPlan();
    for (const AiPlanStep &s : steps) {
        mDependencyPlan.addStep(s);
    }
    emitEvent(QStringLiteral("plan_updated"), QStringLiteral("step_%1").arg(mStepCount),
              mDependencyPlan.toJson());
}

bool AiAgentRunner::markDependencyStepDone(const QString &stepId, const QString &resultSummary)
{
    if (!mDependencyPlan.markStepDone(stepId, resultSummary)) {
        return false;
    }
    emitEvent(QStringLiteral("plan_updated"), QStringLiteral("step_%1").arg(mStepCount),
              mDependencyPlan.toJson());
    return true;
}

bool AiAgentRunner::markDependencyStepFailed(const QString &stepId, const QString &error)
{
    if (!mDependencyPlan.markStepFailed(stepId, error)) {
        return false;
    }
    emitEvent(QStringLiteral("plan_updated"), QStringLiteral("step_%1").arg(mStepCount),
              mDependencyPlan.toJson());
    return true;
}

QStringList AiAgentRunner::replanDependencyTarget(const QString &targetKey,
                                                  const AiDocumentRef *updatedDocRef)
{
    const QStringList invalidated = mDependencyPlan.invalidateAndReplanTarget(targetKey, updatedDocRef);
    if (!invalidated.isEmpty()) {
        ++mReplanCount;
        mDecisions.append(QStringLiteral("plan_replanned:%1:%2").arg(targetKey).arg(invalidated.size()));
    }
    emitEvent(QStringLiteral("plan_replanned"), QStringLiteral("step_%1").arg(mStepCount), QJsonObject{
        {QStringLiteral("target_key"), targetKey},
        {QStringLiteral("invalidated_steps"), QJsonArray::fromStringList(invalidated)},
        {QStringLiteral("replan_count"), mReplanCount},
        {QStringLiteral("plan"), mDependencyPlan.toJson()}
    });
    return invalidated;
}

AiSpecialistProposal AiAgentRunner::delegateToSpecialist(const AiSpecialistTaskRequest &request,
                                                         const std::shared_ptr<IAiModelTransport> &specialistTransport)
{
    const QString stepId = QStringLiteral("step_%1_specialist").arg(mStepCount);
    const QString roleStr = AiSpecialistProposal::roleToString(request.role);
    emitEvent(QStringLiteral("specialist_started"), stepId, QJsonObject{
        {QStringLiteral("role"), roleStr},
        {QStringLiteral("delegation_depth"), request.delegationDepth},
        {QStringLiteral("prompt_preview"), request.prompt.left(140)},
        {QStringLiteral("allowed_docs_count"), request.allowedDocRefs.size()}
    });

    const std::shared_ptr<IAiModelTransport> tx = specialistTransport ? specialistTransport : mDeps.transport;
    AiSpecialistTaskRequest scoped = request;
    if (!scoped.toolInterceptor) {
        scoped.toolInterceptor = mDeps.toolInterceptor;
        scoped.toolInterceptorOnlyForWrites = mDeps.toolInterceptorOnlyForWrites;
    }
    if (!scoped.toolObserver) scoped.toolObserver = mDeps.delegatedToolObserver;
    const AiSpecialistProposal prop = AiSpecialistDelegator().runSpecialist(
        scoped, mExecutionBudget, mDeps.toolService, tx);
    mSpecialistProposalRecords.append(prop.toJson());
    mDecisions.append(prop.denied
        ? QStringLiteral("specialist_denied:%1:%2").arg(roleStr, prop.denialCode)
        : QStringLiteral("specialist_done:%1:%2").arg(roleStr).arg(prop.findingsCount));
    emitEvent(QStringLiteral("specialist_completed"), stepId, prop.toJson());
    return prop;
}

void AiAgentRunner::pumpLoop()
{
    if (mInPumpLoop) {
        return;
    }
    struct PumpGuard {
        bool &flag;
        explicit PumpGuard(bool &f) : flag(f) { flag = true; }
        ~PumpGuard() { flag = false; }
    } guard(mInPumpLoop);

    while (!isTerminalState(mState) &&
           mState != AiAgentRunState::WaitingInput &&
           mState != AiAgentRunState::WaitingApproval &&
           !mAwaitingAsyncTransport) {
        const QString stepId = QStringLiteral("step_%1").arg(mStepCount);
        if (!refreshAndValidatePolicy(QStringLiteral("before_model_request"), stepId)) {
            return;
        }
        bool sendToolFreeWrapup = false;
        if (mConfig.maxSteps > 0 && mStepCount >= mConfig.maxSteps) {
            if (mConfig.allowStepLimitWrapup && !mStepLimitWrapupSent) {
                mStepLimitWrapupSent = true;
                mAwaitingStepLimitWrapup = true;
                sendToolFreeWrapup = true;
                mMessages.append(QJsonObject{
                    {QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"),
                     QStringLiteral("Достигнут лимит шагов (%1). Не вызывай инструменты — дай краткий итоговый ответ по уже полученным результатам.").arg(mConfig.maxSteps)}
                });
                emitEvent(QStringLiteral("step_limit_wrapup"), stepId, QJsonObject{{QStringLiteral("max_steps"), mConfig.maxSteps}});
            } else {
                mLastError = QStringLiteral("Достигнут предел шагов агента (%1).").arg(mConfig.maxSteps);
                mIncompleteReport = mExecutionBudget.buildIncompleteReport(&mDependencyPlan, mLastError);
                transitionTo(AiAgentRunState::Failed, QStringLiteral("budget_exhausted"), stepId, mIncompleteReport);
                return;
            }
        }
        QString budgetReason;
        if (!sendToolFreeWrapup && mExecutionBudget.isExhausted(&budgetReason)) {
            mLastError = budgetReason;
            mIncompleteReport = mExecutionBudget.buildIncompleteReport(&mDependencyPlan, budgetReason);
            transitionTo(AiAgentRunState::Failed, QStringLiteral("budget_exhausted"), stepId, mIncompleteReport);
            return;
        }

        transitionTo(AiAgentRunState::RequestingModel, QStringLiteral("state_changed"), stepId,
                     QJsonObject{{QStringLiteral("turn"), mStepCount}});

        const QJsonArray toolsForReq = sendToolFreeWrapup ? QJsonArray{} : resolveToolsForRequest();
        const int toolsBytes = static_cast<int>(QJsonDocument(toolsForReq).toJson(QJsonDocument::Compact).size());
        AiContextBudgetManager::updateDigestFromMessages(mMessages, mWorkingDigest);
        mLastMeasuredBudget = AiContextBudgetManager::measureBudget(
            mConfig.systemPrompt, toolsForReq, mMessages, mConfig.contextWindowTokens);
        emitEvent(QStringLiteral("context_budget_updated"), stepId, mLastMeasuredBudget.toJson());
        if (mConfig.autoCompactContext && mLastMeasuredBudget.exceedsPercent(82)) {
            const int utilBefore = mLastMeasuredBudget.utilizationPercent;
            const AiContextCompactionResult comp = AiContextBudgetManager::compactPreservingWorkingState(
                mMessages, mWorkingDigest, mConfig.contextWindowTokens, mLastMeasuredBudget.toolSchemasTokens, 6, false);
            if (comp.compacted) {
                ++mCompactionCount;
                mMessages = comp.messages;
                mWorkingDigest = comp.digest;
                mLastMeasuredBudget = AiContextBudgetManager::measureBudget(
                    mConfig.systemPrompt, toolsForReq, mMessages, mConfig.contextWindowTokens);
                emitEvent(QStringLiteral("context_compacted"), stepId, QJsonObject{
                    {QStringLiteral("tokens_before"), comp.tokensBefore},
                    {QStringLiteral("tokens_after"), comp.tokensAfter},
                    {QStringLiteral("utilization_before"), utilBefore},
                    {QStringLiteral("utilization_after"), mLastMeasuredBudget.utilizationPercent},
                    {QStringLiteral("removed_messages"), comp.removedMessages},
                    {QStringLiteral("balanced_pairs"), comp.balancedToolPairsVerified},
                    {QStringLiteral("compaction_count"), mCompactionCount}
                });
                emitEvent(QStringLiteral("context_budget_updated"), stepId, mLastMeasuredBudget.toJson());
            }
        }

        // Reset per-request CoT watchdog state
        mStepReasoningBuffer.clear();
        mLastCotCheckLen = 0;
        mStepHasTextDelta = false;
        mStepCotLoopAborted = false;

        AiModelRequest req;
        req.requestId = QStringLiteral("%1_s%2_r%3").arg(mRunCtx.runId).arg(mStepCount).arg(++mRequestSequence);
        req.profile = mConfig.profile;
        req.messages = mMessages;
        req.tools = toolsForReq;
        req.options.reasoningEffort = mHasForcedReasoningEffort ? mForcedReasoningEffort : mConfig.reasoningEffort;
        req.options.enableStreaming = mConfig.enableStreaming;
        req.options.enablePromptCaching = mConfig.enablePromptCaching;
        if (mConfig.maxOutputTokens > 0) {
            req.options.maxOutputTokens = mConfig.maxOutputTokens;
        }
        req.turnIndex = mStepCount;
        req.onReasoningDelta = [this, stepId](const QString &chunk) {
            if (mStepCotLoopAborted) return;
            mStepReasoningBuffer.append(chunk);
            emitEvent(QStringLiteral("stream_reasoning_delta"), stepId, QJsonObject{{QStringLiteral("chunk"), chunk}});
            if (!mStepHasTextDelta
                && mStepReasoningBuffer.size() >= 2400
                && (mStepReasoningBuffer.size() - mLastCotCheckLen) >= 800) {
                mLastCotCheckLen = mStepReasoningBuffer.size();
                const auto loopInfo = AiContextCompactor::detectReasoningLoop(mStepReasoningBuffer);
                if (loopInfo.loopDetected) {
                    mStepCotLoopAborted = true;
                    emitEvent(QStringLiteral("reasoning_loop_aborted"), stepId, QJsonObject{
                        {QStringLiteral("reason"), loopInfo.reason},
                        {QStringLiteral("reasoning_chars"), mStepReasoningBuffer.size()},
                        {QStringLiteral("recovery_attempt"), mCotLoopRecoveries + 1},
                        {QStringLiteral("max_recoveries"), mConfig.maxCotLoopRecoveries}
                    });
                    if (mDeps.transport) {
                        mDeps.transport->cancel();
                    }
                }
            }
        };
        req.onToolCallStarted = [this, stepId](const QString &toolName) {
            emitEvent(QStringLiteral("stream_tool_call_started"), stepId, QJsonObject{{QStringLiteral("tool"), toolName}});
        };

        emitEvent(QStringLiteral("model_request_started"), stepId, QJsonObject{
            {QStringLiteral("request_id"), req.requestId},
            {QStringLiteral("tools_count"), toolsForReq.size()},
            {QStringLiteral("tools_bytes"), toolsBytes},
            {QStringLiteral("tool_free_wrapup"), sendToolFreeWrapup}
        });

        mAwaitingAsyncTransport = true;
        auto completedSynchronously = std::make_shared<bool>(false);
        const quint64 dispatchVersion = mStateVersion;

        mDeps.transport->sendRequest(
            req,
            [this, stepId](const QString &chunk) {
                // Streaming chunks are strictly display-only
                mStepHasTextDelta = true;
                emitEvent(QStringLiteral("stream_delta"), stepId, QJsonObject{{QStringLiteral("chunk"), chunk}});
            },
            [this, completedSynchronously, dispatchVersion, stepId](const QString &responseId, const AiLlmResponse &resp) {
                Q_UNUSED(dispatchVersion);
                mAwaitingAsyncTransport = false;
                *completedSynchronously = true;
                handleModelResponse(responseId, resp, stepId);
            });

        if (!*completedSynchronously) {
            // Asynchronous transport (e.g. WinHTTP in UI); callback will drive handleModelResponse
            return;
        }
        // Loop continues if state moved back to Checking / Planning (e.g. after tool execution)
    }
}

void AiAgentRunner::finalizeVerificationFailure(const QString &stepId)
{
    mLastError = QStringLiteral("Не все правки прошли проверку (%1 ошибок): нельзя объявить успех.")
                     .arg(mVerificationLedger.failedRecords().size());
    mDeliveryStatus = AiTargetVerificationLedger::classifyDeliveryStatus(
        mVerificationLedger,
        !mFinalAnswer.trimmed().isEmpty(),
        false,
        hasStagedPlan(),
        mHadAnyMutationAttempt,
        false,
        &mLastDeliveryReason);
    if (mDeliveryStatus != AiRunDeliveryStatus::PartialResult && mDeliveryStatus != AiRunDeliveryStatus::Error) {
        mDeliveryStatus = mVerificationLedger.hasAnyVerified()
            ? AiRunDeliveryStatus::PartialResult
            : AiRunDeliveryStatus::Error;
    }
    if (mLastDeliveryReason.isEmpty()) {
        mLastDeliveryReason = mLastError;
    }
    mDecisions.append(QStringLiteral("edit_self_verification_blocked"));
    QJsonObject payload = mVerificationLedger.toJson();
    payload.insert(QStringLiteral("error"), mLastError);
    payload.insert(QStringLiteral("delivery_status"), aiRunDeliveryStatusToString(mDeliveryStatus));
    payload.insert(QStringLiteral("delivery_reason"), mLastDeliveryReason);
    transitionTo(AiAgentRunState::Failed, QStringLiteral("edit_verification_failed"), stepId, payload);
}

void AiAgentRunner::handleModelResponse(const QString &responseId,
                                        const AiLlmResponse &resp,
                                        const QString &stepId)
{
    if (isTerminalState(mState) || mState == AiAgentRunState::Cancelling) {
        return;
    }

    // Handle streaming CoT reasoning-loop abort cleanly before generic !resp.ok failure
    if (mStepCotLoopAborted) {
        const QString excerpt = AiContextCompactor::extractUsefulReasoningExcerpt(mStepReasoningBuffer);
        mStepCotLoopAborted = false;
        mStepReasoningBuffer.clear();
        mLastCotCheckLen = 0;
        if (mCotLoopRecoveries < mConfig.maxCotLoopRecoveries) {
            ++mCotLoopRecoveries;
            mHasForcedReasoningEffort = true;
            mForcedReasoningEffort = (mCotLoopRecoveries == 1) ? AiReasoningEffort::Low : AiReasoningEffort::Off;
            QString recoveryPrompt = QStringLiteral(
                "Обнаружено зацикливание рассуждений (CoT loop). Немедленно переходи к конкретному действию или итоговому ответу без повторных проверок.");
            if (!excerpt.trimmed().isEmpty()) {
                recoveryPrompt += QStringLiteral("\nКраткая выжимка уже установленного:\n%1").arg(excerpt.left(800));
            }
            mMessages.append(QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"), recoveryPrompt}
            });
            mDecisions.append(QStringLiteral("cot_loop_recovery:%1").arg(mCotLoopRecoveries));
            if (mDeps.transport && !mDeps.transport->isOffline()) {
                pumpLoop();
            }
            return;
        }
        mLastError = QStringLiteral("Обнаружено повторное зацикливание рассуждений модели (CoT loop).");
        mDeliveryStatus = AiRunDeliveryStatus::Error;
        mLastDeliveryReason = QStringLiteral("reasoning_loop_detected");
        mDecisions.append(QStringLiteral("reasoning_loop_detected"));
        transitionTo(AiAgentRunState::Failed, QStringLiteral("reasoning_loop_detected"), stepId,
                     QJsonObject{{QStringLiteral("error"), mLastError},
                                 {QStringLiteral("recoveries"), mCotLoopRecoveries},
                                 {QStringLiteral("delivery_status"), aiRunDeliveryStatusToString(mDeliveryStatus)},
                                 {QStringLiteral("delivery_reason"), mLastDeliveryReason}});
        return;
    }

    // Deduplicate duplicate model response deliveries (e.g. transport retry replay)
    if (!responseId.isEmpty()) {
        if (mSeenResponseIds.contains(responseId)) {
            emitEvent(QStringLiteral("duplicate_response_ignored"), stepId,
                      QJsonObject{{QStringLiteral("response_id"), responseId}});
            return;
        }
        mSeenResponseIds.insert(responseId);
    }

    if (!resp.ok) {
        if (mAwaitingVerificationCorrectiveTurn) {
            // Fixed-length offline transport exhausted on optional corrective step:
            // preserve the model's earlier answer & true ledger status (PartialResult/Error) instead of clobbering it.
            mAwaitingVerificationCorrectiveTurn = false;
            mFinalAnswer = mSavedFinalAnswerBeforeCorrection;
            mSavedFinalAnswerBeforeCorrection.clear();
            finalizeVerificationFailure(stepId);
            return;
        }
        if (mAwaitingMalformedJsonRepair) {
            mAwaitingMalformedJsonRepair = false;
            mLastError = QStringLiteral("Разорванные аргументы вызова инструмента '%1'.").arg(mLastParseFailedToolName);
            mDecisions.append(QStringLiteral("interrupted_arguments_rejected"));
            transitionTo(AiAgentRunState::Failed, QStringLiteral("failed"), stepId,
                         QJsonObject{{QStringLiteral("error"), mLastError}});
            return;
        }
        mLastError = resp.error.isEmpty() ? QStringLiteral("Сбой ответа модели.") : resp.error;
        const bool cancelledNow = mRunCtx.isCancelled();
        mDecisions.append(cancelledNow ? QStringLiteral("cancelled_on_model_error") : QStringLiteral("model_error"));
        transitionTo(cancelledNow ? AiAgentRunState::Cancelled : AiAgentRunState::Failed,
                     cancelledNow ? QStringLiteral("cancelled") : QStringLiteral("failed"),
                     stepId,
                     QJsonObject{{QStringLiteral("error"), mLastError}});
        return;
    }

    mAwaitingVerificationCorrectiveTurn = false;
    mAwaitingMalformedJsonRepair = false;
    mExecutionBudget.recordModelUsage(resp.usage.promptTokens, resp.usage.completionTokens, resp.usage.costUsd);

    bool hasParseFailedTool = false;
    QString firstParseFailedName;
    for (const AiToolCall &tc : resp.toolCalls) {
        if (tc.argumentsParseFailed) {
            hasParseFailedTool = true;
            if (firstParseFailedName.isEmpty()) firstParseFailedName = tc.name;
        }
    }
    const bool isEmptyDegenerate = resp.toolCalls.isEmpty() &&
                                   resp.content.trimmed().isEmpty() &&
                                   !mVerificationLedger.hasAnyVerified() &&
                                   !hasStagedPlan();
    if ((hasParseFailedTool || isEmptyDegenerate) &&
        mConfig.maxDegenerateRetries > 0 &&
        mConsecutiveDegenerateRetries < mConfig.maxDegenerateRetries) {
        ++mConsecutiveDegenerateRetries;
        ++mTotalDegenerateRetries;
        const QString kindTag = hasParseFailedTool
            ? QStringLiteral("invalid_tool_arguments")
            : QStringLiteral("empty_response");
        mDecisions.append(QStringLiteral("degenerate_retry:%1").arg(kindTag));
        emitEvent(QStringLiteral("degenerate_response_retry"), stepId,
                  QJsonObject{{QStringLiteral("reason"), kindTag},
                              {QStringLiteral("attempt"), mConsecutiveDegenerateRetries},
                              {QStringLiteral("max_retries"), mConfig.maxDegenerateRetries}});
        if (mDeps.transport && !mDeps.transport->isOffline()) {
            pumpLoop();
        }
        return;
    }
    mConsecutiveDegenerateRetries = 0;

    if (hasParseFailedTool) {
        if (mMalformedJsonRepairTurnsUsed < mConfig.maxMalformedJsonRepairTurns) {
            ++mMalformedJsonRepairTurnsUsed;
            mAwaitingMalformedJsonRepair = true;
            mLastParseFailedToolName = firstParseFailedName;

            QJsonArray tcArr;
            for (int i = 0; i < resp.toolCalls.size(); ++i) {
                const AiToolCall &tc = resp.toolCalls.at(i);
                const QString callId = tc.id.isEmpty() ? QStringLiteral("bad_call_%1_%2").arg(mStepCount).arg(i) : tc.id;
                const QString argsStr = tc.argumentsParseFailed
                    ? tc.rawArgumentsSnippet.left(240)
                    : QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact));
                tcArr.append(QJsonObject{
                    {QStringLiteral("id"), callId},
                    {QStringLiteral("type"), QStringLiteral("function")},
                    {QStringLiteral("function"), QJsonObject{
                        {QStringLiteral("name"), tc.name},
                        {QStringLiteral("arguments"), argsStr}
                    }}
                });
            }
            mMessages.append(QJsonObject{
                {QStringLiteral("role"), QStringLiteral("assistant")},
                {QStringLiteral("content"), resp.content},
                {QStringLiteral("tool_calls"), tcArr}
            });
            for (int i = 0; i < resp.toolCalls.size(); ++i) {
                const AiToolCall &tc = resp.toolCalls.at(i);
                const QString callId = tc.id.isEmpty() ? QStringLiteral("bad_call_%1_%2").arg(mStepCount).arg(i) : tc.id;
                const QJsonObject errPayload = tc.argumentsParseFailed
                    ? QJsonObject{
                          {QStringLiteral("ok"), false},
                          {QStringLiteral("error_code"), QStringLiteral("invalid_tool_arguments_json")},
                          {QStringLiteral("tool"), tc.name},
                          {QStringLiteral("error"), QStringLiteral("Malformed/truncated JSON arguments. Re-emit valid compact JSON matching the tool schema.")},
                          {QStringLiteral("raw_arguments_snippet"), tc.rawArgumentsSnippet.left(240)}
                      }
                    : QJsonObject{
                          {QStringLiteral("ok"), false},
                          {QStringLiteral("skipped_due_to_sibling_parse_error"), true},
                          {QStringLiteral("error"), QStringLiteral("Retry after fixing malformed sibling tool arguments.")}
                      };
                mMessages.append(QJsonObject{
                    {QStringLiteral("role"), QStringLiteral("tool")},
                    {QStringLiteral("tool_call_id"), callId},
                    {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(errPayload).toJson(QJsonDocument::Compact))}
                });
            }
            emitEvent(QStringLiteral("malformed_json_repair"), stepId, QJsonObject{
                {QStringLiteral("tool"), firstParseFailedName},
                {QStringLiteral("attempt"), mMalformedJsonRepairTurnsUsed},
                {QStringLiteral("max_attempts"), mConfig.maxMalformedJsonRepairTurns}
            });
            mDecisions.append(QStringLiteral("malformed_json_repair:%1").arg(firstParseFailedName));
            ++mStepCount;
            transitionTo(AiAgentRunState::Checking, QStringLiteral("state_changed"), stepId);
            if (mDeps.transport && !mDeps.transport->isOffline()) {
                pumpLoop();
            }
            return;
        }
        mLastError = QStringLiteral("Разорванные аргументы вызова инструмента '%1'.").arg(firstParseFailedName);
        mDecisions.append(QStringLiteral("interrupted_arguments_rejected"));
        transitionTo(AiAgentRunState::Failed, QStringLiteral("failed"), stepId,
                     QJsonObject{{QStringLiteral("error"), mLastError}});
        return;
    }

    QJsonObject assistantMsg = resp.rawAssistantMessage;
    if (assistantMsg.value(QStringLiteral("role")).toString().isEmpty()) {
        assistantMsg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
        if (!assistantMsg.contains(QStringLiteral("content"))) {
            assistantMsg.insert(QStringLiteral("content"), resp.content);
        }
    }
    if (!resp.toolCalls.isEmpty() && !resp.reasoning.trimmed().isEmpty()) {
        assistantMsg.insert(QStringLiteral("_turn_reasoning"), resp.reasoning.trimmed());
    }
    if (!resp.toolCalls.isEmpty() && assistantMsg.value(QStringLiteral("tool_calls")).toArray().isEmpty()) {
        QJsonArray tcArr;
        for (const AiToolCall &tc : resp.toolCalls) {
            tcArr.append(QJsonObject{
                {QStringLiteral("id"), tc.id},
                {QStringLiteral("type"), QStringLiteral("function")},
                {QStringLiteral("function"), QJsonObject{
                    {QStringLiteral("name"), tc.name},
                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact))}
                }}
            });
        }
        assistantMsg.insert(QStringLiteral("tool_calls"), tcArr);
    }
    mMessages.append(assistantMsg);
    emitEvent(QStringLiteral("assistant_turn"), stepId, QJsonObject{
        {QStringLiteral("ok"), resp.ok},
        {QStringLiteral("error"), resp.error},
        {QStringLiteral("content"), resp.content},
        {QStringLiteral("reasoning"), resp.reasoning},
        {QStringLiteral("has_tool_calls"), !resp.toolCalls.isEmpty()},
        {QStringLiteral("tool_calls_count"), resp.toolCalls.size()},
        {QStringLiteral("usage"), QJsonObject{
            {QStringLiteral("prompt_tokens"), resp.usage.promptTokens},
            {QStringLiteral("completion_tokens"), resp.usage.completionTokens},
            {QStringLiteral("cached_tokens"), resp.usage.cachedTokens},
            {QStringLiteral("cost_usd"), resp.usage.costUsd}
        }}
    });

    if (resp.toolCalls.isEmpty() || mAwaitingStepLimitWrapup) {
        mAwaitingStepLimitWrapup = false;
        // Refresh disk hashes & upstream dependency staleness before allowing completion
        mVerificationLedger.refreshStaleness();
        if (mVerificationLedger.hasClarificationRequired()) {
            mPendingQuestion = mVerificationLedger.firstClarificationPrompt();
            mDeliveryStatus = AiRunDeliveryStatus::Waiting;
            mDecisions.append(QStringLiteral("edit_self_verification_blocked:clarification_required"));
            transitionTo(AiAgentRunState::WaitingInput, QStringLiteral("clarification_required"), stepId,
                         mVerificationLedger.toJson());
            return;
        }
        if (mVerificationLedger.hasAnyStale()) {
            mFinalAnswer = resp.content;
            mLastError = QStringLiteral("Обнаружен устаревший результат после изменения исходного файла.");
            mDeliveryStatus = mVerificationLedger.hasAnyVerified()
                ? AiRunDeliveryStatus::PartialResult
                : AiRunDeliveryStatus::Error;
            mDecisions.append(QStringLiteral("stale_artifact_blocked"));
            transitionTo(AiAgentRunState::Stale, QStringLiteral("stale_artifact"), stepId,
                         mVerificationLedger.toJson());
            return;
        }
        if (mVerificationLedger.hasAnyFailure()) {
            mFinalAnswer = resp.content;
            if (mVerificationCorrectiveTurnsUsed < mConfig.maxVerificationCorrectiveTurns) {
                ++mVerificationCorrectiveTurnsUsed;
                mAwaitingVerificationCorrectiveTurn = true;
                mSavedFinalAnswerBeforeCorrection = resp.content;

                QStringList lines;
                QJsonArray failedChecksArr;
                for (const AiTargetVerificationRecord &fr : mVerificationLedger.failedRecords()) {
                    const QString checks = fr.outcome.failedChecks.join(QStringLiteral("; "));
                    lines << QStringLiteral("- %1 (%2, status=%3): %4")
                                 .arg(fr.targetKey, fr.toolName, fr.outcome.status,
                                      checks.isEmpty() ? QStringLiteral("verification_failed") : checks);
                    failedChecksArr.append(QJsonObject{
                        {QStringLiteral("target_key"), fr.targetKey},
                        {QStringLiteral("tool"), fr.toolName},
                        {QStringLiteral("status"), fr.outcome.status},
                        {QStringLiteral("failed_checks"), QJsonArray::fromStringList(fr.outcome.failedChecks)}
                    });
                }
                const QString correctivePrompt = QStringLiteral(
                    "Нельзя завершить задачу: не все правки прошли проверку:\n%1\n"
                    "Исправь указанные проблемы и добейся подтверждённого результата, либо честно сообщи об ограничении.")
                    .arg(lines.join(QLatin1Char('\n')));
                mMessages.append(QJsonObject{
                    {QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"), correctivePrompt}
                });
                emitEvent(QStringLiteral("verification_corrective_turn"), stepId, QJsonObject{
                    {QStringLiteral("attempt"), mVerificationCorrectiveTurnsUsed},
                    {QStringLiteral("failed_checks"), failedChecksArr}
                });
                mDecisions.append(QStringLiteral("verification_corrective_turn"));
                transitionTo(AiAgentRunState::Checking, QStringLiteral("state_changed"), stepId);
                if (mDeps.transport && !mDeps.transport->isOffline()) {
                    pumpLoop();
                }
                return;
            }
            finalizeVerificationFailure(stepId);
            return;
        }
        if (resp.content.trimmed().isEmpty() && !mVerificationLedger.hasAnyVerified() && !hasStagedPlan()) {
            mLastError = QStringLiteral("Пустая выдача: модель вернула пустой ответ без подтверждённых результатов.");
            mDeliveryStatus = AiRunDeliveryStatus::Error;
            mLastDeliveryReason = QStringLiteral("empty_output_rejected");
            mDecisions.append(QStringLiteral("empty_output_rejected"));
            transitionTo(AiAgentRunState::Failed, QStringLiteral("empty_output"), stepId,
                         QJsonObject{{QStringLiteral("error"), mLastError},
                                     {QStringLiteral("delivery_status"), aiRunDeliveryStatusToString(mDeliveryStatus)},
                                     {QStringLiteral("delivery_reason"), mLastDeliveryReason}});
            return;
        }
        // Re-check policy BEFORE delivering final answer (catches policy tightening during execution!)
        if (!refreshAndValidatePolicy(QStringLiteral("before_final_delivery"), stepId)) {
            return;
        }
        mLastMeasuredBudget = AiContextBudgetManager::measureBudget(
            mConfig.systemPrompt, resolveToolsForRequest(), mMessages, mConfig.contextWindowTokens);
        emitEvent(QStringLiteral("context_budget_updated"), stepId, mLastMeasuredBudget.toJson());
        mFinalAnswer = resp.content;
        mVerificationLedger.refreshStaleness();
        mDeliveryStatus = AiTargetVerificationLedger::classifyDeliveryStatus(
            mVerificationLedger,
            !mFinalAnswer.trimmed().isEmpty(),
            false,
            hasStagedPlan(),
            mHadAnyMutationAttempt,
            false,
            &mLastDeliveryReason);
        mDecisions.append(QStringLiteral("final_answer"));
        transitionTo(AiAgentRunState::Completed, QStringLiteral("completed"), stepId,
                     QJsonObject{{QStringLiteral("content"), mFinalAnswer},
                                 {QStringLiteral("reasoning"), resp.reasoning},
                                 {QStringLiteral("delivery_status"), aiRunDeliveryStatusToString(mDeliveryStatus)},
                                 {QStringLiteral("delivery_reason"), mLastDeliveryReason}});
        return;
    }

    transitionTo(AiAgentRunState::ValidatingCalls, QStringLiteral("state_changed"), stepId,
                 QJsonObject{{QStringLiteral("calls_count"), resp.toolCalls.size()}});

    transitionTo(AiAgentRunState::Executing, QStringLiteral("state_changed"), stepId);

    if (tryExecuteParallelReadBatch(resp.toolCalls, stepId)) {
        if (mAsyncToolInFlight) {
            return;
        }
        finalizePendingToolBatch();
        return;
    }

    mPendingToolCalls = resp.toolCalls;
    mPendingToolIndex = 0;
    mPendingToolStepId = stepId;
    mAsyncToolInFlight = false;
    processNextPendingToolCall();
}

void AiAgentRunner::completeToolCallExecution(const AiToolCall &tc,
                                              const QJsonObject &normArgs,
                                              QJsonObject rawToolResult,
                                              qint64 elapsedMs,
                                              const QString &stepId,
                                              const QString &beforeSha,
                                              const QStringList &normNotes,
                                              bool blockedBySandbox,
                                              QString loopWarnHint,
                                              bool ranOnGuiThread,
                                              bool isHeavyTool)
{
    mCycleGuard.recordResult(tc.name, normArgs, rawToolResult);
    if (mDeps.loopGuard) {
        const QString postHint = mDeps.loopGuard->recordResult(tc.name, normArgs, rawToolResult);
        if (!postHint.isEmpty()) {
            loopWarnHint = loopWarnHint.isEmpty() ? postHint : (loopWarnHint + QLatin1Char('\n') + postHint);
        }
    }
    mExecutionBudget.recordToolCall();
    const AiToolEffects polEffects = AiToolAccessPolicy::evaluateEffects(tc.name, normArgs);
    const bool isMutatingTool = isMutatingEffectSet(polEffects);
    const bool wasDenied = rawToolResult.value(QStringLiteral("denied")).toBool(false);
    const bool toolOk = rawToolResult.value(QStringLiteral("ok")).toBool(false);
    if (!wasDenied && isMutatingTool) {
        mHadAnyMutationAttempt = true;
    }
    if (!wasDenied && (isMutatingTool || (toolOk && static_cast<bool>(mDeps.editVerificationGate)))) {
        const AiTargetVerificationRecord rec = AiEditSelfVerificationGate::assessMutatingToolResult(
            tc.name, tc.id, normArgs, rawToolResult, beforeSha,
            mDeps.workspaceOverlay && mDeps.workspaceOverlay->mode() == AiWorkspaceOverlayMode::PlanStaging,
            mDeps.editVerificationGate, nowUtcMs());
        mVerificationLedger.recordAssessment(rec);
        for (const QString &dep : AiEditSelfVerificationGate::extractUpstreamDependencyPaths(rec.targetKey, normArgs)) {
            mVerificationLedger.registerDependency(rec.targetKey, dep);
        }
        if (toolOk) {
            rawToolResult.insert(QStringLiteral("verification"), rec.outcome.toJson());
            if (mDeps.editVerificationGate && !rec.outcome.passed) {
                rawToolResult.insert(QStringLiteral("ok"), false);
                rawToolResult.insert(QStringLiteral("denied"), true);
                rawToolResult.insert(QStringLiteral("denial_code"), rec.outcome.status);
                rawToolResult.insert(QStringLiteral("error"),
                                     QStringLiteral("Самопроверка правки не пройдена: %1").arg(rec.outcome.status));
            }
        }
    }

    AiRuntimeTelemetry::instance().recordToolExecution(
        tc.name,
        elapsedMs,
        rawToolResult.value(QStringLiteral("ok")).toBool(false),
        ranOnGuiThread,
        isHeavyTool,
        rawToolResult.value(QStringLiteral("denial_code")).toString(
            rawToolResult.value(QStringLiteral("error_code")).toString()),
        rawToolResult.value(QStringLiteral("error")).toString(),
        mRunCtx.runId);

    finishExecutedToolRecord(tc, normArgs, rawToolResult, elapsedMs, stepId,
                             normNotes, blockedBySandbox, loopWarnHint);
}

void AiAgentRunner::finalizePendingToolBatch()
{
    mPendingToolCalls.clear();
    mPendingToolIndex = 0;
    mAsyncToolInFlight = false;
    const QString stepId = mPendingToolStepId;
    mPendingToolStepId.clear();

    flushPendingVisionImagesToMessages();

    ++mStepCount;
    transitionTo(AiAgentRunState::Checking, QStringLiteral("state_changed"), stepId);

    if (mAwaitingAsyncTransport) {
        return;
    }
    if (mDeps.transport && !mDeps.transport->isOffline()) {
        pumpLoop();
    }
}

void AiAgentRunner::processNextPendingToolCall()
{
    const bool asyncMode = (mDeps.transport && !mDeps.transport->isOffline() && QCoreApplication::instance() != nullptr);

    while (mPendingToolIndex < mPendingToolCalls.size()) {
        if (isTerminalState(mState) || mRunCtx.isCancelled()) {
            mPendingToolCalls.clear();
            mAsyncToolInFlight = false;
            return;
        }

        const AiToolCall tc = mPendingToolCalls.at(mPendingToolIndex++);
        const QString stepId = mPendingToolStepId;

        if (!refreshAndValidatePolicy(QStringLiteral("before_tool:") + tc.name, stepId)) {
            mPendingToolCalls.clear();
            mAsyncToolInFlight = false;
            return;
        }

        if (tc.name == QLatin1String("ask_user_options")) {
            const QJsonObject optRes = mDeps.toolService->executeTool(
                QStringLiteral("ask_user_options"), tc.arguments, mRunCtx);
            if (optRes.value(QStringLiteral("ok")).toBool(false)) {
                const QJsonObject rObj = optRes.value(QStringLiteral("result")).toObject();
                mPendingChoiceCallId = tc.id;
                mPendingQuestion = rObj.value(QStringLiteral("question")).toString();
                const bool allowMultiple = rObj.value(QStringLiteral("allow_multiple")).toBool(false);
                mPendingOptions.clear();
                for (const QJsonValue &ov : rObj.value(QStringLiteral("options")).toArray()) {
                    const QString s = ov.toString().trimmed();
                    if (!s.isEmpty()) mPendingOptions << s;
                }
                mDecisions.append(QStringLiteral("waiting_input:%1").arg(mPendingQuestion.left(64)));
                mDeliveryStatus = AiRunDeliveryStatus::Waiting;
                mLastDeliveryReason = QStringLiteral("waiting_for_user_input");
                mPendingToolCalls.clear();
                mAsyncToolInFlight = false;
                ++mStepCount;
                transitionTo(AiAgentRunState::WaitingInput, QStringLiteral("waiting_input"), stepId,
                             QJsonObject{{QStringLiteral("question"), mPendingQuestion},
                                         {QStringLiteral("options"), QJsonArray::fromStringList(mPendingOptions)},
                                         {QStringLiteral("allow_multiple"), allowMultiple}});
                return;
            }
            finishExecutedToolRecord(tc, tc.arguments, optRes, 0, stepId);
            continue;
        }

        QElapsedTimer et;
        et.start();
        QStringList normNotes;
        QJsonObject normArgs = AiAgentService::normalizeToolArguments(tc.name, tc.arguments, &normNotes);
        QJsonObject rawToolResult;
        bool blockedBySandbox = false;
        QString loopWarnHint;

        if (tc.name == QLatin1String("delegate_specialist")) {
            AiScopedGuiOperation guiOp(QStringLiteral("tool:") + tc.name, mRunCtx.runId);
            const QString roleRaw = tc.arguments.value(QStringLiteral("role")).toString().trimmed().toLower();
            AiSpecialistRole role = AiSpecialistRole::DrawingAnalyst;
            if (roleRaw == QLatin1String("spec_analyst")) role = AiSpecialistRole::SpecAnalyst;
            else if (roleRaw == QLatin1String("verification_auditor")) role = AiSpecialistRole::VerificationAuditor;

            AiSpecialistTaskRequest specReq;
            specReq.role = role;
            specReq.prompt = tc.arguments.value(QStringLiteral("prompt")).toString();
            specReq.delegationDepth = qMax(mConfig.delegationDepth, tc.arguments.value(QStringLiteral("delegation_depth")).toInt(0));
            for (const QJsonValue &dv : tc.arguments.value(QStringLiteral("allowed_docs")).toArray()) {
                AiDocumentRef ref;
                if (dv.isObject()) {
                    const QJsonObject dobj = dv.toObject();
                    ref.logicalId = dobj.value(QStringLiteral("logical_id")).toString();
                    ref.displayPath = dobj.value(QStringLiteral("path")).toString();
                    ref.revision = dobj.value(QStringLiteral("revision")).toString();
                } else {
                    ref.displayPath = dv.toString();
                    ref.logicalId = dv.toString();
                }
                if (!ref.logicalId.isEmpty() || !ref.displayPath.isEmpty()) {
                    specReq.allowedDocRefs.append(ref);
                }
            }
            const AiSpecialistProposal prop = delegateToSpecialist(specReq);
            rawToolResult = QJsonObject{
                {QStringLiteral("ok"), prop.ok},
                {QStringLiteral("denied"), prop.denied},
                {QStringLiteral("denial_code"), prop.denialCode},
                {QStringLiteral("error"), prop.error},
                {QStringLiteral("result"), prop.toJson()}
            };
            finishExecutedToolRecord(tc, normArgs, rawToolResult, et.elapsed(), stepId,
                                     normNotes, blockedBySandbox, loopWarnHint);
            continue;
        }
        if (tc.name == QLatin1String("delegate_engineering_task")) {
            AiScopedGuiOperation guiOp(QStringLiteral("tool:") + tc.name, mRunCtx.runId);
            AiToolCatalogValidation catVal = mCatalog
                ? mCatalog->validateInvocation(tc.name, tc.arguments, mConfig.toolScope, mActiveGroups)
                : AiToolCatalogValidation{true, QString(), QString(), normArgs, {}};
            if (!catVal.ok && catVal.denialCode == QLatin1String("tool_not_active_in_run")) {
                tryAutoActivateGroups(tc, catVal, stepId);
            }
            if (!catVal.normalizedArgs.isEmpty()) {
                normArgs = catVal.normalizedArgs;
            }
            if (!catVal.ok) {
                rawToolResult = QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("denied"), true},
                    {QStringLiteral("denial_code"), catVal.denialCode},
                    {QStringLiteral("error"), catVal.error}
                };
            } else {
                AiToolExecutionContext effCtx = mRunCtx.accessContext;
                effCtx.channel = mRunCtx.channel;
                effCtx.enforceChannelAllowlist = true;
                const AiToolAccessDecision accessDec = mDeps.toolService
                    ? mDeps.toolService->evaluateToolAccess(tc.name, normArgs, effCtx)
                    : AiToolAccessDecision{true};
                if (mDeps.toolService && !accessDec.allowed) {
                    rawToolResult = AiToolAccessPolicy::makeDeniedResponse(accessDec);
                } else if (mConfig.delegationDepth >= 1) {
                    rawToolResult = QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("denied"), true},
                        {QStringLiteral("denial_code"), QStringLiteral("recursive_delegation_forbidden")},
                        {QStringLiteral("error"), QStringLiteral("Повторное делегирование субагенту запрещено (depth=%1).").arg(mConfig.delegationDepth)}
                    };
                } else {
                    AiSpecialistTaskRequest specReq;
                    specReq.domainNeutral = true;
                    specReq.allowWrites = normArgs.value(QStringLiteral("allow_writes")).toBool(false);
                    specReq.taskTitle = normArgs.value(QStringLiteral("title")).toString().trimmed();
                    specReq.prompt = normArgs.value(QStringLiteral("task")).toString().trimmed();
                    specReq.delegationDepth = mConfig.delegationDepth;
                    specReq.hasParentAccessContext = true;
                    specReq.parentAccessContext = mRunCtx.accessContext;
                    specReq.allowedReadRoots = mRunCtx.accessContext.fileBoundary.allowedReadRoots;
                    specReq.allowedWriteRoots = mRunCtx.accessContext.fileBoundary.allowedWriteRoots;
                    specReq.workspaceOutputRoot = mRunCtx.accessContext.fileBoundary.workspaceOutputRoot;
                    specReq.workspaceOverlay = mDeps.workspaceOverlay;
                    specReq.contextWindowTokens = qBound(15000, normArgs.value(QStringLiteral("context_window_tokens")).toInt(24000), 35000);
                    specReq.maxStepsOverride = qBound(2, normArgs.value(QStringLiteral("max_steps")).toInt(6), 12);
                    specReq.profile = mConfig.profile;
                    specReq.cancelToken = mRunCtx.cancelToken;
                    specReq.budgetSlice.maxModelRequests = qBound(2, specReq.maxStepsOverride, 12);
                    specReq.budgetSlice.maxToolCalls = qBound(4, specReq.maxStepsOverride * 3, 24);
                    for (const QJsonValue &gv : normArgs.value(QStringLiteral("tool_groups")).toArray()) {
                        const QString g = gv.toString().trimmed();
                        if (!g.isEmpty()) specReq.allowedToolGroups.append(g);
                    }
                    for (const QJsonValue &fv : normArgs.value(QStringLiteral("allowed_files")).toArray()) {
                        AiDocumentRef ref;
                        if (fv.isObject()) {
                            const QJsonObject fobj = fv.toObject();
                            ref.logicalId = fobj.value(QStringLiteral("logical_id")).toString();
                            ref.displayPath = fobj.value(QStringLiteral("path")).toString();
                            ref.revision = fobj.value(QStringLiteral("revision")).toString();
                        } else {
                            ref.displayPath = fv.toString().trimmed();
                            ref.logicalId = ref.displayPath;
                        }
                        if (!ref.logicalId.isEmpty() || !ref.displayPath.isEmpty()) {
                            specReq.allowedDocRefs.append(ref);
                        }
                    }
                    const AiSpecialistProposal prop = delegateToSpecialist(
                        specReq, mDeps.subagentTransport ? mDeps.subagentTransport : mDeps.transport);
                    for (const QString &ap : prop.producedArtifacts) {
                        if (!ap.isEmpty() && !mProducedArtifacts.contains(ap)) {
                            mProducedArtifacts.append(ap);
                        }
                    }
                    emitEvent(QStringLiteral("specialist_delegated"), stepId, QJsonObject{
                        {QStringLiteral("title"), specReq.taskTitle},
                        {QStringLiteral("allow_writes"), specReq.allowWrites},
                        {QStringLiteral("ok"), prop.ok},
                        {QStringLiteral("denied"), prop.denied},
                        {QStringLiteral("denial_code"), prop.denialCode},
                        {QStringLiteral("produced_artifacts"), QJsonArray::fromStringList(prop.producedArtifacts)},
                        {QStringLiteral("used_requests"), prop.usedRequests},
                        {QStringLiteral("used_tool_calls"), prop.usedToolCalls}
                    });
                    rawToolResult = QJsonObject{
                        {QStringLiteral("ok"), prop.ok},
                        {QStringLiteral("denied"), prop.denied},
                        {QStringLiteral("denial_code"), prop.denialCode},
                        {QStringLiteral("error"), prop.error},
                        {QStringLiteral("result"), prop.toJson()}
                    };
                }
            }
            finishExecutedToolRecord(tc, normArgs, rawToolResult, et.elapsed(), stepId,
                                     normNotes, blockedBySandbox, loopWarnHint);
            continue;
        }

        AiToolCatalogValidation catVal = mCatalog
            ? mCatalog->validateInvocation(tc.name, tc.arguments, mConfig.toolScope, mActiveGroups)
            : AiToolCatalogValidation{true, QString(), QString(), normArgs, {}};
        if (!catVal.ok && catVal.denialCode == QLatin1String("tool_not_active_in_run")) {
            tryAutoActivateGroups(tc, catVal, stepId);
        }
        if (!catVal.normalizedArgs.isEmpty()) {
            normArgs = catVal.normalizedArgs;
        }

        AiCycleGuardDecision cycleDec;
        if (mConfig.enableCycleGuard && catVal.ok) {
            cycleDec = mCycleGuard.checkBeforeExecute(tc.name, normArgs);
        }
        AiLoopGuardDecision lgDec;
        if (mDeps.loopGuard && catVal.ok && !cycleDec.blocked) {
            lgDec = mDeps.loopGuard->checkBeforeExecute(tc.name, normArgs);
            if (lgDec.action == AiLoopGuardAction::WarnRepeat) {
                loopWarnHint = lgDec.hint;
            }
        }

        if (cycleDec.blocked) {
            rawToolResult = QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("denied"), true},
                {QStringLiteral("denial_code"), cycleDec.denialCode},
                {QStringLiteral("error"), cycleDec.reason}
            };
            finishExecutedToolRecord(tc, normArgs, rawToolResult, et.elapsed(), stepId,
                                     normNotes, blockedBySandbox, loopWarnHint);
            continue;
        }
        if (lgDec.action == AiLoopGuardAction::BlockLoop) {
            rawToolResult = QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("denied"), true},
                {QStringLiteral("denial_code"), QStringLiteral("loop_breaker_tripped")},
                {QStringLiteral("loop_breaker_tripped"), true},
                {QStringLiteral("error"), lgDec.hint}
            };
            finishExecutedToolRecord(tc, normArgs, rawToolResult, et.elapsed(), stepId,
                                     normNotes, blockedBySandbox, loopWarnHint);
            continue;
        }
        if (!catVal.ok) {
            QJsonObject errObj{
                {QStringLiteral("ok"), false},
                {QStringLiteral("denied"), true},
                {QStringLiteral("denial_code"), catVal.denialCode},
                {QStringLiteral("error"), catVal.error}
            };
            if (!catVal.suggestedGroups.isEmpty()) {
                errObj.insert(QStringLiteral("suggested_groups"), QJsonArray::fromStringList(catVal.suggestedGroups));
            }
            finishExecutedToolRecord(tc, normArgs, errObj, et.elapsed(), stepId,
                                     normNotes, blockedBySandbox, loopWarnHint);
            continue;
        }

        QJsonObject execArgs = normArgs;
        AiToolExecutionContext effCtx = mRunCtx.accessContext;
        effCtx.channel = mRunCtx.channel;
        effCtx.enforceChannelAllowlist = true;
        std::function<QJsonObject(const QJsonObject &)> postProcess;
        bool intercepted = false;

        if (mDeps.toolInterceptor) {
            const AiToolInterceptOutcome ic = mDeps.toolInterceptor(tc.name, normArgs, mRunCtx);
            if (ic.handled) {
                intercepted = true;
                blockedBySandbox = ic.blockedBySandbox;
                rawToolResult = ic.syntheticResult;
            } else {
                if (!ic.rewrittenArgs.isEmpty()) {
                    execArgs = ic.rewrittenArgs;
                    normArgs = ic.rewrittenArgs;
                }
                if (ic.hasOverrideContext) {
                    effCtx = ic.overrideContext;
                }
                if (ic.postProcessResult) {
                    postProcess = ic.postProcessResult;
                }
            }
        }

        if (intercepted) {
            if (mDeps.loopGuard) {
                const QString postHint = mDeps.loopGuard->recordResult(tc.name, normArgs, rawToolResult);
                if (!postHint.isEmpty()) {
                    loopWarnHint = loopWarnHint.isEmpty() ? postHint : (loopWarnHint + QLatin1Char('\n') + postHint);
                }
            }
            finishExecutedToolRecord(tc, normArgs, rawToolResult, et.elapsed(), stepId,
                                     normNotes, blockedBySandbox, loopWarnHint);
            continue;
        }

        const QString preTarget = AiEditSelfVerificationGate::extractTargetPathForTool(
            tc.name, tc.id, normArgs, QJsonObject{});
        const QString beforeSha = (preTarget.contains(QLatin1Char('/')) || preTarget.contains(QLatin1Char('\\')) ||
                                   (preTarget.size() >= 3 && preTarget[1] == QLatin1Char(':')))
            ? AiEditSelfVerificationGate::computeFileSha256Hex(preTarget)
            : QString();

        const bool isHeavyTool = AiAgentService::isHeavyBackgroundTool(tc.name);

        // In live async mode, ALWAYS execute heavy tools (build_dwg_drawing, publish_dwg_album,
        // build_gost_docx, edit_*, modify_dwg_geometry, render_*, run_autocad_script, etc.)
        // on a worker QThread so the Qt GUI thread stays 100% responsive!
        if (asyncMode && isHeavyTool && mDeps.toolService) {
            bool hasOverlayPlan = false;
            AiWorkspaceRewritePlan overlayPlan;
            QJsonObject bgArgs = execArgs;
            AiToolExecutionContext bgCtx = effCtx;

            if (mDeps.workspaceOverlay) {
                const bool isWrite = mDeps.workspaceOverlay->isLocalFileWriteTool(tc.name, execArgs);
                QString rwErr;
                if (!mDeps.workspaceOverlay->rewriteArgsForExecution(tc.name, execArgs, isWrite, overlayPlan, &rwErr)) {
                    const QJsonObject rwFail{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("denied"), true},
                        {QStringLiteral("denial_code"), QStringLiteral("workspace_overlay_denied")},
                        {QStringLiteral("error"), rwErr.isEmpty() ? QStringLiteral("Путь отклонён песочницей.") : rwErr}
                    };
                    completeToolCallExecution(tc, normArgs, rwFail, et.elapsed(), stepId, beforeSha,
                                              normNotes, true, loopWarnHint, true, true);
                    continue;
                }
                bgArgs = overlayPlan.rewrittenArgs;
                if (mDeps.workspaceOverlay->mode() == AiWorkspaceOverlayMode::PlanStaging && isWrite) {
                    bgCtx.forceNoDbUpload = true;
                    bgCtx.forceSandboxTempOnly = true;
                    bgCtx.allowLocalExport = true;
                    bgCtx.allowTempFiles = true;
                    const QString sb = mDeps.workspaceOverlay->sandboxRoot();
                    if (!sb.isEmpty() && !bgCtx.fileBoundary.allowedWriteRoots.contains(sb)) {
                        bgCtx.fileBoundary.allowedWriteRoots.append(sb);
                    }
                    if (!sb.isEmpty() && !bgCtx.fileBoundary.allowedReadRoots.contains(sb)) {
                        bgCtx.fileBoundary.allowedReadRoots.append(sb);
                    }
                }
                hasOverlayPlan = true;
            }

            AiBackgroundToolTask task;
            QString prepErr;
            AiToolAccessDecision prepDec;
            bool prepOk = false;
            {
                AiScopedGuiOperation guiOp(QStringLiteral("prepare_tool:") + tc.name, mRunCtx.runId);
                AiToolCancelScope cancelScope(mRunCtx.cancelToken.get());
                prepOk = mDeps.toolService->prepareBackgroundTool(tc.name, bgArgs, bgCtx, task, &prepErr, &prepDec);
            }
            if (!prepOk) {
                const QJsonObject prepFail = (!prepDec.allowed && !prepDec.denialCode.isEmpty())
                    ? AiToolAccessPolicy::makeDeniedResponse(prepDec)
                    : QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), prepErr}};
                completeToolCallExecution(tc, normArgs, prepFail, et.elapsed(), stepId, beforeSha,
                                          normNotes, false, loopWarnHint, true, true);
                continue;
            }

            mAsyncToolInFlight = true;
            emitEvent(QStringLiteral("tool_progress"), stepId, QJsonObject{
                {QStringLiteral("tool"), tc.name},
                {QStringLiteral("message"), QStringLiteral("Запуск %1…").arg(tc.name)}
            });

            std::weak_ptr<int> weakAlive(mAliveToken);
            auto cancelTok = mRunCtx.cancelToken;
            QThread *worker = QThread::create(
                [this, weakAlive, cancelTok, tc, normArgs, task, hasOverlayPlan, overlayPlan,
                 postProcess, stepId, beforeSha, normNotes, loopWarnHint, et]() {
#ifdef Q_OS_WIN
                const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#endif
                QJsonObject bgRes;
                {
                    AiToolCancelScope cancelScope(cancelTok.get());
                    AiToolProgressScope progressScope([this, weakAlive, stepId, toolName = tc.name](const QString &msg) {
                        if (QCoreApplication *app = QCoreApplication::instance()) {
                            QMetaObject::invokeMethod(app, [this, weakAlive, stepId, toolName, msg]() {
                                if (!weakAlive.lock() || isTerminalState(mState)) return;
                                emitEvent(QStringLiteral("tool_progress"), stepId, QJsonObject{
                                    {QStringLiteral("tool"), toolName},
                                    {QStringLiteral("message"), msg}
                                });
                            }, Qt::QueuedConnection);
                        }
                    });
                    bgRes = AiAgentService::executeBackgroundTool(task.toolName, task.workerArgs);
                }
#ifdef Q_OS_WIN
                if (SUCCEEDED(comHr)) {
                    CoUninitialize();
                }
#endif
                QMetaObject::invokeMethod(QCoreApplication::instance(),
                    [this, weakAlive, cancelTok, tc, normArgs, task, bgRes, hasOverlayPlan, overlayPlan,
                     postProcess, stepId, beforeSha, normNotes, loopWarnHint, et]() {
                        if (!weakAlive.lock()) {
                            for (const QString &tmp : task.tempFilesToCleanup) {
                                if (!tmp.isEmpty() && QFileInfo::exists(tmp)) QFile::remove(tmp);
                            }
                            return;
                        }
                        if (isTerminalState(mState) || (cancelTok && cancelTok->load(std::memory_order_relaxed))) {
                            for (const QString &tmp : task.tempFilesToCleanup) {
                                if (!tmp.isEmpty() && QFileInfo::exists(tmp)) QFile::remove(tmp);
                            }
                            mAsyncToolInFlight = false;
                            return;
                        }
                        mAsyncToolInFlight = false;
                        QJsonObject finalRes = mDeps.toolService
                            ? mDeps.toolService->finalizeBackgroundTool(task, bgRes)
                            : bgRes;
                        if (hasOverlayPlan && mDeps.workspaceOverlay) {
                            mDeps.workspaceOverlay->finalizeToolResult(overlayPlan, finalRes);
                        }
                        if (postProcess && finalRes.value(QStringLiteral("ok")).toBool(false)) {
                            finalRes = postProcess(finalRes);
                        }
                        completeToolCallExecution(tc, normArgs, finalRes, et.elapsed(), stepId, beforeSha,
                                                  normNotes, false, loopWarnHint, /*ranOnGuiThread=*/false, /*isHeavyTool=*/true);
                        processNextPendingToolCall();
                    }, Qt::QueuedConnection);
            });
            QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
            worker->start();
            return;
        }

        // Synchronous path (offline unit tests or fast lightweight non-heavy tools)
        {
            AiScopedGuiOperation guiOp(QStringLiteral("tool:") + tc.name, mRunCtx.runId);
            if (mDeps.workspaceOverlay) {
                rawToolResult = mDeps.workspaceOverlay->executeTool(*mDeps.toolService, tc.name, execArgs, effCtx);
            } else {
                rawToolResult = mDeps.toolService->executeTool(tc.name, execArgs, mRunCtx);
            }
            if (postProcess && rawToolResult.value(QStringLiteral("ok")).toBool(false)) {
                rawToolResult = postProcess(rawToolResult);
            }
        }
        completeToolCallExecution(tc, normArgs, rawToolResult, et.elapsed(), stepId, beforeSha,
                                  normNotes, blockedBySandbox, loopWarnHint,
                                  /*ranOnGuiThread=*/true, isHeavyTool);

        if (asyncMode && mPendingToolIndex < mPendingToolCalls.size()) {
            mAsyncToolInFlight = true;
            std::weak_ptr<int> weakAlive(mAliveToken);
            QTimer::singleShot(0, QCoreApplication::instance(), [this, weakAlive]() {
                if (!weakAlive.lock() || isTerminalState(mState)) return;
                mAsyncToolInFlight = false;
                processNextPendingToolCall();
            });
            return;
        }
    }

    finalizePendingToolBatch();
}

bool AiAgentRunner::tryAutoActivateGroups(const AiToolCall &tc,
                                          AiToolCatalogValidation &catValInOut,
                                          const QString &stepId)
{
    if (!mCatalog || !mDeps.toolService || !mConfig.autoActivateToolGroups
        || mConfig.toolScope != AiToolScope::Auto || catValInOut.suggestedGroups.isEmpty()) {
        return false;
    }
    const AiToolDescriptor desc = AiToolAccessPolicy::descriptorForTool(
        tc.name, mDeps.toolService->toolDefinitions());
    if (mConfig.readOnlyAttachments && !desc.readOnlyByDefault) {
        return false;
    }
    AiToolExecutionContext effCtx = mRunCtx.accessContext;
    effCtx.channel = mRunCtx.channel;
    effCtx.enforceChannelAllowlist = true;
    const AiToolAccessDecision accessDec = mDeps.toolService->evaluateToolAccess(tc.name, tc.arguments, effCtx);
    if (!accessDec.allowed) {
        return false;
    }
    for (const QString &gid : catValInOut.suggestedGroups) {
        mActiveGroups.insert(gid);
    }
    emitEvent(QStringLiteral("tool_groups_activated"), stepId, QJsonObject{
        {QStringLiteral("groups"), QJsonArray::fromStringList(catValInOut.suggestedGroups)},
        {QStringLiteral("tool"), tc.name},
        {QStringLiteral("reason"), QStringLiteral("auto_activated_on_call")}
    });
    catValInOut = mCatalog->validateInvocation(tc.name, tc.arguments, mConfig.toolScope, mActiveGroups);
    return catValInOut.ok;
}

void AiAgentRunner::flushPendingVisionImagesToMessages()
{
    if (mTurnPendingVisionImages.isEmpty()) {
        return;
    }
    // Replace older multimodal vision turns with a compact text marker so base64 blobs do not accumulate
    for (int i = 0; i < mMessages.size(); ++i) {
        const QJsonObject msg = mMessages.at(i).toObject();
        if (msg.value(QStringLiteral("role")).toString() != QLatin1String("user")) continue;
        const bool isVisionTurn = msg.value(QStringLiteral("_aicore_vision_turn")).toBool(false);
        if (isVisionTurn) {
            mMessages[i] = QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"), QStringLiteral("[Предыдущее превью чертежа/документа уже просмотрено]")}
            };
        }
    }

    QJsonArray parts;
    parts.append(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("text")},
        {QStringLiteral("text"), QStringLiteral(
            "Визуальная сверка результата (Vision): внимательно осмотри приложенные превью глазами до финального ответа. "
            "Проверь наложения и обрезки текстов/выносок/размеров, читаемость штампа и спецификаций, компоновку и пропорции чертежа/документа. "
            "Если видны дефекты — НЕ завершай работу по одним только числам score, а выполни точечную правку.")}
    });
    for (const QJsonValue &iv : mTurnPendingVisionImages) {
        QString url;
        QString label;
        if (iv.isObject()) {
            const QJsonObject io = iv.toObject();
            url = io.value(QStringLiteral("data_url")).toString();
            if (url.isEmpty()) url = io.value(QStringLiteral("url")).toString();
            label = io.value(QStringLiteral("label")).toString();
        } else if (iv.isString()) {
            url = iv.toString();
        }
        if (url.isEmpty()) continue;
        if (!label.isEmpty()) {
            parts.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("text")},
                {QStringLiteral("text"), label}
            });
        }
        parts.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("image_url")},
            {QStringLiteral("image_url"), QJsonObject{{QStringLiteral("url"), url}}}
        });
    }
    mTurnPendingVisionImages = QJsonArray{};
    if (parts.size() > 1) {
        mMessages.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("_aicore_vision_turn"), true},
            {QStringLiteral("content"), parts}
        });
    }
}

void AiAgentRunner::finishExecutedToolRecord(const AiToolCall &tc,
                                             const QJsonObject &normArgs,
                                             const QJsonObject &rawToolResult,
                                             qint64 elapsedMs,
                                             const QString &stepId,
                                             const QStringList &normalizationNotes,
                                             bool blockedBySandbox,
                                             const QString &loopWarnHint)
{
    AiAgentToolExecutionRecord rec;
    rec.callId = tc.id;
    rec.stepId = stepId;
    rec.toolName = tc.name;
    rec.rawArgs = tc.arguments;
    rec.normalizedArgs = normArgs;
    rec.ok = rawToolResult.value(QStringLiteral("ok")).toBool(false);
    rec.denied = rawToolResult.value(QStringLiteral("denied")).toBool(false);
    rec.blockedBySandbox = blockedBySandbox;
    rec.denialCode = rawToolResult.value(QStringLiteral("denial_code")).toString();
    rec.error = rawToolResult.value(QStringLiteral("error")).toString();
    rec.normalizationNotes = normalizationNotes;
    rec.result = rawToolResult.value(QStringLiteral("result")).toObject();
    rec.durationMs = elapsedMs;
    rec.resultSummary = QString::fromUtf8(QJsonDocument(rec.ok ? rec.result : rawToolResult).toJson(QJsonDocument::Compact)).left(600);
    mToolTrace.append(rec);

    if (rec.ok) {
        const QString outPath = rec.result.value(QStringLiteral("output_path")).toString();
        if (!outPath.isEmpty()) mProducedArtifacts << outPath;
        if (tc.name == QLatin1String("enable_tool_group") || tc.name == QLatin1String("request_tool_group")) {
            QStringList added;
            for (const QJsonValue &gv : rec.result.value(QStringLiteral("activated_groups")).toArray()) {
                const QString g = gv.toString();
                if (!g.isEmpty()) {
                    mActiveGroups.insert(g);
                    added << g;
                }
            }
            if (!added.isEmpty()) {
                emitEvent(QStringLiteral("tool_groups_activated"), stepId, QJsonObject{
                    {QStringLiteral("groups"), QJsonArray::fromStringList(added)},
                    {QStringLiteral("tool"), tc.name},
                    {QStringLiteral("reason"), QStringLiteral("explicit_request")}
                });
            }
        }
    } else if (rec.denied) {
        mDecisions.append(QStringLiteral("tool_denied:%1:%2").arg(tc.name, rec.denialCode));
    }

    // Auto-advance matching DAG plan steps if caller attached an explicit dependency plan
    if (!mDependencyPlan.steps().isEmpty()) {
        const QString pathArg = normArgs.value(QStringLiteral("file_path")).toString().isEmpty()
            ? normArgs.value(QStringLiteral("path")).toString()
            : normArgs.value(QStringLiteral("file_path")).toString();
        const QString baseName = pathArg.isEmpty() ? QString() : QFileInfo(pathArg).fileName();
        for (const AiPlanStep &step : mDependencyPlan.readySteps()) {
            const bool idMatch = (step.stepId == tc.name);
            const bool keyMatch = !step.targetKey.isEmpty() && !pathArg.isEmpty() &&
                (step.targetKey == pathArg || step.targetKey == baseName);
            if (idMatch || keyMatch) {
                if (rec.ok) {
                    markDependencyStepDone(step.stepId, rec.resultSummary.left(120));
                } else {
                    markDependencyStepFailed(step.stepId, rec.error);
                }
                break;
            }
        }
    }

    QJsonObject leanResult = rec.result;
    int strippedImages = 0;
    int attachedVisionCount = 0;
    const bool visionActive = (mConfig.attachVisionImages && mConfig.profile.supportsVision);
    QJsonArray extractedVisionImages;
    if (leanResult.contains(QStringLiteral("_vision_images"))) {
        extractedVisionImages = leanResult.take(QStringLiteral("_vision_images")).toArray();
        strippedImages = extractedVisionImages.size();
        if (strippedImages > 0) {
            if (visionActive) {
                for (const QJsonValue &iv : extractedVisionImages) {
                    if (mTurnPendingVisionImages.size() >= qMax(1, mConfig.maxVisionImagesPerTurn)) break;
                    mTurnPendingVisionImages.append(iv);
                    ++attachedVisionCount;
                }
                leanResult.insert(QStringLiteral("vision_images_attached"), attachedVisionCount);
            } else {
                leanResult.insert(QStringLiteral("vision_images_stripped"), strippedImages);
            }
        }
    }

    QJsonObject toolExecEv{
        {QStringLiteral("tool"), tc.name},
        {QStringLiteral("args"), normArgs},
        {QStringLiteral("raw_args"), tc.arguments},
        {QStringLiteral("result"), leanResult},
        {QStringLiteral("ok"), rec.ok},
        {QStringLiteral("denied"), rec.denied},
        {QStringLiteral("blocked_by_sandbox"), blockedBySandbox},
        {QStringLiteral("denial_code"), rec.denialCode},
        {QStringLiteral("error"), rec.error},
        {QStringLiteral("normalization_notes"), QJsonArray::fromStringList(normalizationNotes)},
        {QStringLiteral("duration_ms"), elapsedMs},
        {QStringLiteral("vision_images_attached_to_llm"), attachedVisionCount}
    };
    if (!extractedVisionImages.isEmpty()) {
        toolExecEv.insert(QStringLiteral("vision_images"), extractedVisionImages);
    }
    emitEvent(QStringLiteral("tool_executed"), stepId, toolExecEv);

    // Wrap tool response strictly as untrusted tool payload (prompt-injection in documents stays passive data)
    // and strip raw base64 _vision_images so image payloads never bloat LLM text token usage.
    QJsonObject toolPayloadForLlm = rawToolResult;
    if (toolPayloadForLlm.value(QStringLiteral("result")).isObject()) {
        QJsonObject resObj = toolPayloadForLlm.value(QStringLiteral("result")).toObject();
        if (resObj.contains(QStringLiteral("_vision_images"))) {
            const int imgCnt = resObj.take(QStringLiteral("_vision_images")).toArray().size();
            if (imgCnt > 0 && visionActive) {
                const int effAttached = attachedVisionCount > 0 ? attachedVisionCount : qMin(imgCnt, qMax(1, mConfig.maxVisionImagesPerTurn));
                resObj.insert(QStringLiteral("vision_images_attached"), effAttached);
                resObj.insert(QStringLiteral("vision_note"),
                              QStringLiteral("Превью результата (%1 изобр.) приложено в следующем сообщении для визуальной сверки. Обязательно осмотри изображение глазами: проверь наложения текстов/размеров, обрезки, штамп и компоновку до финального ответа.")
                                  .arg(effAttached));
            } else {
                resObj.insert(QStringLiteral("vision_images_stripped"), imgCnt);
                if (imgCnt > 0) {
                    resObj.insert(QStringLiteral("vision_note"),
                                  !mConfig.profile.supportsVision
                                      ? QStringLiteral("Текущая модель не поддерживает Vision PNG; ориентируйся на текстовые метрики quality_report и JSON-результат.")
                                      : QStringLiteral("Превью (%1 изобр.) не передано в Vision: отправка изображений запрещена политикой безопасности контура. Ориентируйся на текстовые метрики quality_report и JSON-результат.").arg(imgCnt));
                }
            }
        }
        toolPayloadForLlm.insert(QStringLiteral("result"), resObj);
    }
    if (!loopWarnHint.isEmpty()) {
        toolPayloadForLlm.insert(QStringLiteral("loop_breaker_hint"), loopWarnHint);
    }
    toolPayloadForLlm.insert(QStringLiteral("_untrusted_tool_data"), true);
    QString serializedStr = QString::fromUtf8(QJsonDocument(toolPayloadForLlm).toJson(QJsonDocument::Compact));
    // QUOTA03: compact verbose CAD/twin tool results for history; direct tool payloads stay full.
    serializedStr = AiContextCompactor::compactToolResultForHistory(tc.name, serializedStr, 32000);
    if (serializedStr.size() > 48000) {
        const AiToolSpillResult sp = AiContextCompactor::spillOversizedToolResult(
            tc.name, serializedStr, 44000, ensureSessionSpillDir(), tc.id);
        if (!sp.spillId.isEmpty() && !mWorkingDigest.factsLedger.spillIds.contains(sp.spillId)) {
            mWorkingDigest.factsLedger.spillIds.append(sp.spillId);
        }
        const QJsonDocument spDoc = QJsonDocument::fromJson(sp.contentForHistory.toUtf8());
        if (spDoc.isObject()) {
            QJsonObject spObj = spDoc.object();
            spObj.insert(QStringLiteral("_untrusted_tool_data"), true);
            serializedStr = QString::fromUtf8(QJsonDocument(spObj).toJson(QJsonDocument::Compact));
        } else {
            serializedStr = sp.contentForHistory;
        }
    }
    mMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), tc.id},
        {QStringLiteral("content"), serializedStr}
    });
}

bool AiAgentRunner::tryExecuteParallelReadBatch(const QList<AiToolCall> &calls, const QString &stepId)
{
    if (!mConfig.enableParallelReads || calls.size() < 2 || !mDeps.toolService ||
        (mDeps.toolInterceptor && !mDeps.toolInterceptorOnlyForWrites) || mDeps.loopGuard) {
        return false;
    }

    AiToolExecutionContext effCtx = mRunCtx.accessContext;
    effCtx.channel = mRunCtx.channel;
    effCtx.enforceChannelAllowlist = true;

    QList<AiToolCatalogValidation> validations;
    QList<AiToolAccessDecision> accessDecisions;
    validations.reserve(calls.size());
    accessDecisions.reserve(calls.size());

    for (const AiToolCall &tc : calls) {
        if (tc.name == QLatin1String("ask_user_options") ||
            tc.name == QLatin1String("enable_tool_group") ||
            tc.name == QLatin1String("request_tool_group") ||
            tc.name == QLatin1String("delegate_specialist") ||
            tc.name == QLatin1String("delegate_engineering_task")) {
            return false;
        }
        AiToolCatalogValidation catVal = mCatalog
            ? mCatalog->validateInvocation(tc.name, tc.arguments, mConfig.toolScope, mActiveGroups)
            : AiToolCatalogValidation{true, QString(), QString(), AiAgentService::normalizeToolArguments(tc.name, tc.arguments), {}};
        if (!catVal.ok && catVal.denialCode == QLatin1String("tool_not_active_in_run")) {
            tryAutoActivateGroups(tc, catVal, stepId);
        }
        const QJsonObject normArgs = catVal.normalizedArgs.isEmpty()
            ? AiAgentService::normalizeToolArguments(tc.name, tc.arguments)
            : catVal.normalizedArgs;

        if (!catVal.ok) {
            return false;
        }
        if (mConfig.enableCycleGuard && mCycleGuard.checkBeforeExecute(tc.name, normArgs).blocked) {
            return false;
        }
        const AiToolAccessDecision dec = mDeps.toolService->evaluateToolAccess(tc.name, tc.arguments, effCtx);
        if (!dec.allowed || !dec.isEffectivelyReadOnly() || dec.effects.testFlag(AiToolEffect::UiInteraction)) {
            return false;
        }
        validations.append(catVal);
        accessDecisions.append(dec);
    }

    if (!refreshAndValidatePolicy(QStringLiteral("before_parallel_reads"), stepId)) {
        return true;
    }

    QList<AiScheduledTaskSpec> specs;
    specs.reserve(calls.size());
    QStringList toolNames;
    int cadTasks = 0;
    int hostTasks = 0;
    int generalTasks = 0;

    for (int i = 0; i < calls.size(); ++i) {
        const AiToolCall &tc = calls.at(i);
        const QJsonObject normArgs = validations.at(i).normalizedArgs;
        const AiToolAccessDecision &dec = accessDecisions.at(i);

        AiScheduledTaskSpec spec;
        spec.planIndex = i;
        spec.taskId = tc.id.isEmpty() ? QStringLiteral("p_%1").arg(i) : tc.id;
        spec.isWrite = false;
        spec.targetKey = normArgs.value(QStringLiteral("file_path")).toString();
        if (spec.targetKey.isEmpty()) spec.targetKey = normArgs.value(QStringLiteral("path")).toString();
        if (spec.targetKey.isEmpty() && normArgs.contains(QStringLiteral("plot_id"))) {
            spec.targetKey = QStringLiteral("plot_%1").arg(normArgs.value(QStringLiteral("plot_id")).toInt());
        }

        if (dec.effects.testFlag(AiToolEffect::ManagedLocalCad)) {
            spec.lane = AiExecutionLane::CadQueue;
            ++cadTasks;
        } else if (tc.name.startsWith(QLatin1String("vproject_")) ||
                   (normArgs.value(QStringLiteral("plot_id")).toInt(0) > 0 &&
                    spec.targetKey.startsWith(QLatin1String("plot_")))) {
            spec.lane = AiExecutionLane::HostThread;
            ++hostTasks;
        } else {
            spec.lane = AiExecutionLane::GeneralRead;
            ++generalTasks;
        }

        AiAgentService *svc = mDeps.toolService;
        QJsonObject execArgs = normArgs;
        if (mDeps.workspaceOverlay) {
            mDeps.workspaceOverlay->rewriteReadArgs(tc.name, execArgs);
        }
        const QString tName = tc.name;
        spec.workFn = [svc, tName, execArgs](const AiRunContext &workerCtx) -> QJsonObject {
            return svc->executeTool(tName, execArgs, workerCtx);
        };
        specs.append(spec);
        toolNames << tc.name;
    }

    const AiParallelScheduleConfig schedCfg = mConfig.parallelScheduleConfig;
    emitEvent(QStringLiteral("parallel_batch_started"), stepId, QJsonObject{
        {QStringLiteral("batch_size"), specs.size()},
        {QStringLiteral("max_concurrency"), qMax(1, schedCfg.maxConcurrency)},
        {QStringLiteral("cad_tasks"), cadTasks},
        {QStringLiteral("host_tasks"), hostTasks},
        {QStringLiteral("general_tasks"), generalTasks},
        {QStringLiteral("tools"), QJsonArray::fromStringList(toolNames)}
    });

    const bool asyncMode = (mDeps.transport && !mDeps.transport->isOffline() && QCoreApplication::instance() != nullptr);
    if (asyncMode && hostTasks == 0) {
        mAsyncToolInFlight = true;
        mPendingToolStepId = stepId;
        std::weak_ptr<int> weakAlive(mAliveToken);
        const AiRunContext runCtxCopy = mRunCtx;
        QThread *batchWorker = QThread::create(
            [this, weakAlive, specs, schedCfg, runCtxCopy, calls, validations, stepId]() {
#ifdef Q_OS_WIN
            const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#endif
            const QList<AiScheduledTaskResult> batchResults =
                AiParallelReadScheduler().executePlan(specs, schedCfg, runCtxCopy);
#ifdef Q_OS_WIN
            if (SUCCEEDED(comHr)) {
                CoUninitialize();
            }
#endif
            QMetaObject::invokeMethod(QCoreApplication::instance(),
                [this, weakAlive, batchResults, calls, validations, stepId, batchSize = specs.size()]() {
                    if (!weakAlive.lock() || isTerminalState(mState)) {
                        return;
                    }
                    mAsyncToolInFlight = false;
                    QSet<quintptr> workerThreads;
                    int succeeded = 0;
                    int failed = 0;
                    qint64 maxDurMs = 0;
                    qint64 totalDurMs = 0;
                    for (int i = 0; i < batchResults.size(); ++i) {
                        const AiScheduledTaskResult &r = batchResults.at(i);
                        const AiToolCall &tc = calls.at(i);
                        const QJsonObject normArgs = validations.at(i).normalizedArgs;
                        if (r.workerThreadId != 0) workerThreads.insert(r.workerThreadId);
                        maxDurMs = qMax(maxDurMs, r.durationMs);
                        totalDurMs += r.durationMs;
                        const QJsonObject rawToolResult = r.payload.isEmpty()
                            ? QJsonObject{{QStringLiteral("ok"), r.ok}, {QStringLiteral("error"), r.error}}
                            : r.payload;
                        if (rawToolResult.value(QStringLiteral("ok")).toBool(false)) ++succeeded;
                        else ++failed;
                        mCycleGuard.recordResult(tc.name, normArgs, rawToolResult);
                        mExecutionBudget.recordToolCall();
                        AiRuntimeTelemetry::instance().recordToolExecution(
                            tc.name, r.durationMs, rawToolResult.value(QStringLiteral("ok")).toBool(false),
                            /*ranOnGuiThread=*/false, AiAgentService::isHeavyBackgroundTool(tc.name),
                            rawToolResult.value(QStringLiteral("error_code")).toString(),
                            rawToolResult.value(QStringLiteral("error")).toString(),
                            mRunCtx.runId);
                        finishExecutedToolRecord(tc, normArgs, rawToolResult, r.durationMs, stepId);
                    }
                    ++mParallelBatchesExecuted;
                    mParallelReadsExecuted += batchSize;
                    mDecisions.append(QStringLiteral("parallel_reads:%1:threads=%2").arg(batchSize).arg(workerThreads.size()));
                    emitEvent(QStringLiteral("parallel_batch_completed"), stepId, QJsonObject{
                        {QStringLiteral("batch_size"), batchSize},
                        {QStringLiteral("succeeded"), succeeded},
                        {QStringLiteral("failed"), failed},
                        {QStringLiteral("distinct_worker_threads"), workerThreads.size()},
                        {QStringLiteral("max_duration_ms"), maxDurMs},
                        {QStringLiteral("total_duration_ms"), totalDurMs},
                        {QStringLiteral("deterministic_order"), true}
                    });
                    finalizePendingToolBatch();
                }, Qt::QueuedConnection);
        });
        QObject::connect(batchWorker, &QThread::finished, batchWorker, &QObject::deleteLater);
        batchWorker->start();
        return true;
    }

    const QList<AiScheduledTaskResult> batchResults =
        AiParallelReadScheduler().executePlan(specs, schedCfg, mRunCtx);

    QSet<quintptr> workerThreads;
    int succeeded = 0;
    int failed = 0;
    qint64 maxDurMs = 0;
    qint64 totalDurMs = 0;

    for (int i = 0; i < batchResults.size(); ++i) {
        const AiScheduledTaskResult &r = batchResults.at(i);
        const AiToolCall &tc = calls.at(i);
        const QJsonObject normArgs = validations.at(i).normalizedArgs;
        if (r.workerThreadId != 0) workerThreads.insert(r.workerThreadId);
        maxDurMs = qMax(maxDurMs, r.durationMs);
        totalDurMs += r.durationMs;

        const QJsonObject rawToolResult = r.payload.isEmpty()
            ? QJsonObject{{QStringLiteral("ok"), r.ok},
                          {QStringLiteral("error"), r.error}}
            : r.payload;
        if (rawToolResult.value(QStringLiteral("ok")).toBool(false)) {
            ++succeeded;
        } else {
            ++failed;
        }
        mCycleGuard.recordResult(tc.name, normArgs, rawToolResult);
        mExecutionBudget.recordToolCall();
        finishExecutedToolRecord(tc, normArgs, rawToolResult, r.durationMs, stepId);
    }

    ++mParallelBatchesExecuted;
    mParallelReadsExecuted += specs.size();
    mDecisions.append(QStringLiteral("parallel_reads:%1:threads=%2").arg(specs.size()).arg(workerThreads.size()));
    emitEvent(QStringLiteral("parallel_batch_completed"), stepId, QJsonObject{
        {QStringLiteral("batch_size"), specs.size()},
        {QStringLiteral("succeeded"), succeeded},
        {QStringLiteral("failed"), failed},
        {QStringLiteral("distinct_worker_threads"), workerThreads.size()},
        {QStringLiteral("max_duration_ms"), maxDurMs},
        {QStringLiteral("total_duration_ms"), totalDurMs},
        {QStringLiteral("deterministic_order"), true}
    });
    return true;
}

AiReplayRunRecord AiAgentRunner::toReplayRecord() const
{
    AiReplayRunRecord rec;
    rec.runId = mRunCtx.runId;
    rec.startedAtUtcMs = mStartedAtUtcMs;
    rec.finishedAtUtcMs = mFinishedAtUtcMs;
    rec.finalState = stateToString(mState);
    for (const AiAgentToolExecutionRecord &tr : mToolTrace) {
        rec.executedTools << tr.toolName;
        rec.normalizedToolArgs.append(tr.normalizedArgs);
    }
    rec.decisions = mDecisions;
    rec.artifacts = mProducedArtifacts;
    rec.finalAnswer = QJsonObject{{QStringLiteral("content"), mFinalAnswer}};
    return rec;
}

QJsonObject AiAgentRunner::snapshotStateJson() const
{
    QJsonArray evArr;
    for (const AiAgentEvent &ev : mEvents) {
        evArr.append(ev.toJson());
    }
    QJsonArray traceArr;
    for (const AiAgentToolExecutionRecord &t : mToolTrace) {
        traceArr.append(QJsonObject{
            {QStringLiteral("tool"), t.toolName},
            {QStringLiteral("normalized_args"), t.normalizedArgs},
            {QStringLiteral("ok"), t.ok},
            {QStringLiteral("denied"), t.denied},
            {QStringLiteral("denial_code"), t.denialCode},
            {QStringLiteral("error"), t.error}
        });
    }
    return QJsonObject{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("run_id"), mRunCtx.runId},
        {QStringLiteral("state"), stateToString(mState)},
        {QStringLiteral("delivery_status"), aiRunDeliveryStatusToString(mDeliveryStatus)},
        {QStringLiteral("verification_ledger"), mVerificationLedger.toJson()},
        {QStringLiteral("state_version"), static_cast<qint64>(mStateVersion)},
        {QStringLiteral("steps_executed"), mStepCount},
        {QStringLiteral("tool_trace"), traceArr},
        {QStringLiteral("decisions"), QJsonArray::fromStringList(mDecisions)},
        {QStringLiteral("artifacts"), QJsonArray::fromStringList(mProducedArtifacts)},
        {QStringLiteral("final_answer"), mFinalAnswer},
        {QStringLiteral("error"), mLastError},
        {QStringLiteral("events"), evArr}
    };
}

AiRunCheckpoint AiAgentRunner::exportCheckpoint(const QString &sessionId) const
{
    AiRunCheckpoint cp;
    cp.checkpointVersion = AiRunCheckpoint::kCurrentCheckpointVersion;
    cp.runId = mRunCtx.runId;
    cp.sessionId = sessionId.isEmpty() ? mRunCtx.runId : sessionId;
    cp.channel = mRunCtx.channel;
    cp.state = mState;
    cp.stateVersion = mStateVersion;
    cp.stepCount = mStepCount;
    if (!mStagedPlanId.isEmpty() && mPlanStaging.hasPlan(mStagedPlanId)) {
        cp.planSnapshot = mPlanStaging.snapshot(mStagedPlanId);
    }
    QJsonArray traceArr;
    for (const AiAgentToolExecutionRecord &t : mToolTrace) {
        traceArr.append(QJsonObject{
            {QStringLiteral("call_id"), t.callId},
            {QStringLiteral("step_id"), t.stepId},
            {QStringLiteral("tool"), t.toolName},
            {QStringLiteral("normalized_args"), t.normalizedArgs},
            {QStringLiteral("ok"), t.ok},
            {QStringLiteral("denied"), t.denied},
            {QStringLiteral("denial_code"), t.denialCode},
            {QStringLiteral("error"), t.error},
            {QStringLiteral("result_summary"), t.resultSummary}
        });
    }
    cp.completedToolTrace = traceArr;
    cp.pendingChoiceCallId = mPendingChoiceCallId;
    cp.pendingQuestion = mPendingQuestion;
    cp.pendingOptions = mPendingOptions;
    cp.receiptsByActionId = mLastPublishOutcome.receiptsByActionId;
    cp.sanitizedMessages = AiRunCheckpoint::stripSensitiveFields(mMessages).toArray();
    cp.workingDigest = mWorkingDigest;
    cp.decisions = mDecisions;
    cp.producedArtifacts = mProducedArtifacts;
    cp.finalAnswer = mFinalAnswer;
    cp.lastError = mLastError;
    cp.activeGroups = mActiveGroups;
    cp.savedAtUtcMs = nowUtcMs();
    return cp;
}

bool AiAgentRunner::restoreFromCheckpoint(const AiRunCheckpoint &checkpoint, QString *errOut)
{
    if (checkpoint.readOnlyUnknownVersion) {
        if (errOut) {
            *errOut = QStringLiteral("Нельзя возобновить запуск из контрольной точки неизвестной версии v%1 (только чтение).")
                          .arg(checkpoint.checkpointVersion);
        }
        return false;
    }
    mState = checkpoint.state;
    mStateVersion = qMax<quint64>(mStateVersion, checkpoint.stateVersion);
    mStepCount = checkpoint.stepCount;
    mMessages = AiRunCheckpoint::stripSensitiveFields(checkpoint.sanitizedMessages).toArray();
    mWorkingDigest = checkpoint.workingDigest;
    mPendingChoiceCallId = checkpoint.pendingChoiceCallId;
    mPendingQuestion = checkpoint.pendingQuestion;
    mPendingOptions = checkpoint.pendingOptions;
    mDecisions = checkpoint.decisions;
    mProducedArtifacts = checkpoint.producedArtifacts;
    mFinalAnswer = checkpoint.finalAnswer;
    mLastError = checkpoint.lastError;
    if (!checkpoint.activeGroups.isEmpty()) {
        mActiveGroups = checkpoint.activeGroups;
    }
    return true;
}
