#include "AiAgentRunner.h"
#include "AiContextCompactor.h"
#include "AiToolAccessPolicy.h"
#include "runtime/AiRunCheckpointStore.h"
#include "runtime/AiSpecialistDelegator.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QThread>
#include <QUuid>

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
    const AiSpecialistProposal prop = AiSpecialistDelegator().runSpecialist(
        request, mExecutionBudget, mDeps.toolService, tx);
    mSpecialistProposalRecords.append(prop.toJson());
    mDecisions.append(prop.denied
        ? QStringLiteral("specialist_denied:%1:%2").arg(roleStr, prop.denialCode)
        : QStringLiteral("specialist_done:%1:%2").arg(roleStr).arg(prop.findingsCount));
    emitEvent(QStringLiteral("specialist_completed"), stepId, prop.toJson());
    return prop;
}

void AiAgentRunner::pumpLoop()
{
    while (!isTerminalState(mState) &&
           mState != AiAgentRunState::WaitingInput &&
           mState != AiAgentRunState::WaitingApproval &&
           !mAwaitingAsyncTransport) {
        const QString stepId = QStringLiteral("step_%1").arg(mStepCount);
        if (!refreshAndValidatePolicy(QStringLiteral("before_model_request"), stepId)) {
            return;
        }
        if (mConfig.maxSteps > 0 && mStepCount >= mConfig.maxSteps) {
            mLastError = QStringLiteral("Достигнут предел шагов агента (%1).").arg(mConfig.maxSteps);
            mIncompleteReport = mExecutionBudget.buildIncompleteReport(&mDependencyPlan, mLastError);
            transitionTo(AiAgentRunState::Failed, QStringLiteral("budget_exhausted"), stepId, mIncompleteReport);
            return;
        }
        QString budgetReason;
        if (mExecutionBudget.isExhausted(&budgetReason)) {
            mLastError = budgetReason;
            mIncompleteReport = mExecutionBudget.buildIncompleteReport(&mDependencyPlan, budgetReason);
            transitionTo(AiAgentRunState::Failed, QStringLiteral("budget_exhausted"), stepId, mIncompleteReport);
            return;
        }

        transitionTo(AiAgentRunState::RequestingModel, QStringLiteral("state_changed"), stepId,
                     QJsonObject{{QStringLiteral("turn"), mStepCount}});

        const QJsonArray toolsForReq = resolveToolsForRequest();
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

        AiModelRequest req;
        req.requestId = QStringLiteral("%1_s%2").arg(mRunCtx.runId).arg(mStepCount);
        req.profile = mConfig.profile;
        req.messages = mMessages;
        req.tools = toolsForReq;
        req.options.reasoningEffort = mConfig.reasoningEffort;
        req.options.enableStreaming = mConfig.enableStreaming;
        req.options.enablePromptCaching = mConfig.enablePromptCaching;
        if (mConfig.maxOutputTokens > 0) {
            req.options.maxOutputTokens = mConfig.maxOutputTokens;
        }
        req.turnIndex = mStepCount;

        mAwaitingAsyncTransport = true;
        auto completedSynchronously = std::make_shared<bool>(false);
        const quint64 dispatchVersion = mStateVersion;

        mDeps.transport->sendRequest(
            req,
            [this, stepId](const QString &chunk) {
                // Streaming chunks are strictly display-only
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

void AiAgentRunner::handleModelResponse(const QString &responseId,
                                        const AiLlmResponse &resp,
                                        const QString &stepId)
{
    if (isTerminalState(mState) || mState == AiAgentRunState::Cancelling) {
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
        mLastError = resp.error.isEmpty() ? QStringLiteral("Сбой ответа модели.") : resp.error;
        const bool cancelledNow = mRunCtx.isCancelled();
        mDecisions.append(cancelledNow ? QStringLiteral("cancelled_on_model_error") : QStringLiteral("model_error"));
        transitionTo(cancelledNow ? AiAgentRunState::Cancelled : AiAgentRunState::Failed,
                     cancelledNow ? QStringLiteral("cancelled") : QStringLiteral("failed"),
                     stepId,
                     QJsonObject{{QStringLiteral("error"), mLastError}});
        return;
    }

    mExecutionBudget.recordModelUsage(resp.usage.promptTokens, resp.usage.completionTokens, resp.usage.costUsd);

    bool hasParseFailedTool = false;
    for (const AiToolCall &tc : resp.toolCalls) {
        if (tc.argumentsParseFailed) {
            hasParseFailedTool = true;
            break;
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

    for (const AiToolCall &tc : resp.toolCalls) {
        if (tc.argumentsParseFailed) {
            mLastError = QStringLiteral("Разорванные аргументы вызова инструмента '%1'.").arg(tc.name);
            mDecisions.append(QStringLiteral("interrupted_arguments_rejected"));
            transitionTo(AiAgentRunState::Failed, QStringLiteral("failed"), stepId,
                         QJsonObject{{QStringLiteral("error"), mLastError}});
            return;
        }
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
        {QStringLiteral("content"), resp.content},
        {QStringLiteral("reasoning"), resp.reasoning},
        {QStringLiteral("has_tool_calls"), !resp.toolCalls.isEmpty()},
        {QStringLiteral("tool_calls_count"), resp.toolCalls.size()}
    });

    if (resp.toolCalls.isEmpty()) {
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
            mLastError = QStringLiteral("Не все правки прошли проверку (%1 ошибок): нельзя объявить успех.")
                             .arg(mVerificationLedger.failedRecords().size());
            mDeliveryStatus = mVerificationLedger.hasAnyVerified()
                ? AiRunDeliveryStatus::PartialResult
                : AiRunDeliveryStatus::Error;
            mDecisions.append(QStringLiteral("edit_self_verification_blocked"));
            transitionTo(AiAgentRunState::Failed, QStringLiteral("edit_verification_failed"), stepId,
                         mVerificationLedger.toJson());
            return;
        }
        if (resp.content.trimmed().isEmpty() && !mVerificationLedger.hasAnyVerified() && !hasStagedPlan()) {
            mLastError = QStringLiteral("Пустая выдача: модель вернула пустой ответ без подтверждённых результатов.");
            mDeliveryStatus = AiRunDeliveryStatus::Error;
            mDecisions.append(QStringLiteral("empty_output_rejected"));
            transitionTo(AiAgentRunState::Failed, QStringLiteral("empty_output"), stepId,
                         QJsonObject{{QStringLiteral("error"), mLastError}});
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
        mDeliveryStatus = AiTargetVerificationLedger::classifyDeliveryStatus(
            mVerificationLedger,
            !mFinalAnswer.trimmed().isEmpty(),
            false,
            hasStagedPlan(),
            mHadAnyMutationAttempt,
            false);
        mDecisions.append(QStringLiteral("final_answer"));
        transitionTo(AiAgentRunState::Completed, QStringLiteral("completed"), stepId,
                     QJsonObject{{QStringLiteral("content"), mFinalAnswer},
                                 {QStringLiteral("reasoning"), resp.reasoning},
                                 {QStringLiteral("delivery_status"), aiRunDeliveryStatusToString(mDeliveryStatus)}});
        return;
    }

    transitionTo(AiAgentRunState::ValidatingCalls, QStringLiteral("state_changed"), stepId,
                 QJsonObject{{QStringLiteral("calls_count"), resp.toolCalls.size()}});

    transitionTo(AiAgentRunState::Executing, QStringLiteral("state_changed"), stepId);

    if (!tryExecuteParallelReadBatch(resp.toolCalls, stepId)) {
        for (const AiToolCall &tc : resp.toolCalls) {
            if (!refreshAndValidatePolicy(QStringLiteral("before_tool:") + tc.name, stepId)) {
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
                    ++mStepCount;
                    transitionTo(AiAgentRunState::WaitingInput, QStringLiteral("waiting_input"), stepId,
                                 QJsonObject{{QStringLiteral("question"), mPendingQuestion},
                                             {QStringLiteral("options"), QJsonArray::fromStringList(mPendingOptions)},
                                             {QStringLiteral("allow_multiple"), allowMultiple},
                                             {QStringLiteral("assistant_content"), resp.content},
                                             {QStringLiteral("reasoning"), resp.reasoning}});
                    return;
                }
                finishExecutedToolRecord(tc, tc.arguments, optRes, 0, stepId);
                continue;
            }

            QElapsedTimer et;
            et.start();
            QJsonObject normArgs = AiAgentService::normalizeToolArguments(tc.name, tc.arguments);
            QJsonObject rawToolResult;

            if (tc.name == QLatin1String("delegate_specialist")) {
                const QString roleRaw = tc.arguments.value(QStringLiteral("role")).toString().trimmed().toLower();
                AiSpecialistRole role = AiSpecialistRole::DrawingAnalyst;
                if (roleRaw == QLatin1String("spec_analyst")) role = AiSpecialistRole::SpecAnalyst;
                else if (roleRaw == QLatin1String("verification_auditor")) role = AiSpecialistRole::VerificationAuditor;

                AiSpecialistTaskRequest specReq;
                specReq.role = role;
                specReq.prompt = tc.arguments.value(QStringLiteral("prompt")).toString();
                specReq.delegationDepth = tc.arguments.value(QStringLiteral("delegation_depth")).toInt(0);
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
            } else {
                const AiToolCatalogValidation catVal = mCatalog
                    ? mCatalog->validateInvocation(tc.name, tc.arguments, mConfig.toolScope, mActiveGroups)
                    : AiToolCatalogValidation{true, QString(), QString(), normArgs};
                if (!catVal.normalizedArgs.isEmpty()) {
                    normArgs = catVal.normalizedArgs;
                }

                AiCycleGuardDecision cycleDec;
                if (mConfig.enableCycleGuard && catVal.ok) {
                    cycleDec = mCycleGuard.checkBeforeExecute(tc.name, normArgs);
                }

                if (cycleDec.blocked) {
                    rawToolResult = QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("denied"), true},
                        {QStringLiteral("denial_code"), cycleDec.denialCode},
                        {QStringLiteral("error"), cycleDec.reason}
                    };
                } else if (!catVal.ok) {
                    rawToolResult = QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("denied"), true},
                        {QStringLiteral("denial_code"), catVal.denialCode},
                        {QStringLiteral("error"), catVal.error}
                    };
                } else {
                    rawToolResult = mDeps.toolService->executeTool(tc.name, tc.arguments, mRunCtx);
                    mCycleGuard.recordResult(tc.name, normArgs, rawToolResult);
                    mExecutionBudget.recordToolCall();
                    const AiToolEffects polEffects = AiToolAccessPolicy::evaluateEffects(tc.name, normArgs);
                    const bool isMutatingTool = isMutatingEffectSet(polEffects);
                    const bool wasDenied = rawToolResult.value(QStringLiteral("denied")).toBool(false);
                    const bool toolOk = rawToolResult.value(QStringLiteral("ok")).toBool(false);
                    const QString targetKey = extractTargetKeyFromTool(tc.name, tc.id, normArgs, rawToolResult);
                    if (!wasDenied && isMutatingTool) {
                        mHadAnyMutationAttempt = true;
                    }
                    if (!wasDenied && !toolOk && isMutatingTool) {
                        mVerificationLedger.recordToolFailure(
                            targetKey, tc.name, QStringLiteral("tool_failed"),
                            rawToolResult.value(QStringLiteral("error")).toString(), nowUtcMs());
                    } else if (toolOk) {
                        if (mDeps.editVerificationGate) {
                            const AiEditVerificationOutcome ver = mDeps.editVerificationGate(tc.name, normArgs, rawToolResult);
                            const QString rev = !ver.afterSha256.isEmpty()
                                ? ver.afterSha256
                                : AiEditSelfVerificationGate::computeFileSha256Hex(targetKey);
                            mVerificationLedger.recordVerification(targetKey, rev, tc.name, ver, nowUtcMs());
                            if (!ver.passed) {
                                rawToolResult.insert(QStringLiteral("ok"), false);
                                rawToolResult.insert(QStringLiteral("denied"), true);
                                rawToolResult.insert(QStringLiteral("denial_code"), ver.status);
                                rawToolResult.insert(QStringLiteral("verification"), ver.toJson());
                                rawToolResult.insert(QStringLiteral("error"),
                                                     QStringLiteral("Самопроверка правки не пройдена: %1").arg(ver.status));
                            } else {
                                registerToolDependencies(mVerificationLedger, targetKey, normArgs);
                                rawToolResult.insert(QStringLiteral("verification"), ver.toJson());
                            }
                        } else if (isMutatingTool && QFileInfo::exists(targetKey) && QFileInfo(targetKey).size() > 0) {
                            AiEditVerificationOutcome autoVer;
                            autoVer.passed = true;
                            autoVer.status = QStringLiteral("verified");
                            autoVer.afterSha256 = AiEditSelfVerificationGate::computeFileSha256Hex(targetKey);
                            autoVer.verifiedChecks << QStringLiteral("output_file_exists_sha256");
                            mVerificationLedger.recordVerification(targetKey, autoVer.afterSha256, tc.name, autoVer, nowUtcMs());
                            registerToolDependencies(mVerificationLedger, targetKey, normArgs);
                        }
                    }
                }
            }
            finishExecutedToolRecord(tc, normArgs, rawToolResult, et.elapsed(), stepId);
        }
    }

    ++mStepCount;
    transitionTo(AiAgentRunState::Checking, QStringLiteral("state_changed"), stepId);

    if (mAwaitingAsyncTransport) {
        return;
    }
    // If handleModelResponse was called asynchronously from live WinHTTP, continue driving next turn:
    if (!mDeps.transport->isOffline()) {
        pumpLoop();
    }
}

void AiAgentRunner::finishExecutedToolRecord(const AiToolCall &tc,
                                             const QJsonObject &normArgs,
                                             const QJsonObject &rawToolResult,
                                             qint64 elapsedMs,
                                             const QString &stepId)
{
    AiAgentToolExecutionRecord rec;
    rec.callId = tc.id;
    rec.stepId = stepId;
    rec.toolName = tc.name;
    rec.rawArgs = tc.arguments;
    rec.normalizedArgs = normArgs;
    rec.ok = rawToolResult.value(QStringLiteral("ok")).toBool(false);
    rec.denied = rawToolResult.value(QStringLiteral("denied")).toBool(false);
    rec.denialCode = rawToolResult.value(QStringLiteral("denial_code")).toString();
    rec.error = rawToolResult.value(QStringLiteral("error")).toString();
    rec.result = rawToolResult.value(QStringLiteral("result")).toObject();
    rec.durationMs = elapsedMs;
    rec.resultSummary = QString::fromUtf8(QJsonDocument(rec.ok ? rec.result : rawToolResult).toJson(QJsonDocument::Compact)).left(600);
    mToolTrace.append(rec);

    if (rec.ok) {
        const QString outPath = rec.result.value(QStringLiteral("output_path")).toString();
        if (!outPath.isEmpty()) mProducedArtifacts << outPath;
        if (tc.name == QLatin1String("enable_tool_group")) {
            for (const QJsonValue &gv : rec.result.value(QStringLiteral("activated_groups")).toArray()) {
                mActiveGroups.insert(gv.toString());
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
    if (leanResult.contains(QStringLiteral("_vision_images"))) {
        const QJsonArray imgs = leanResult.take(QStringLiteral("_vision_images")).toArray();
        strippedImages = imgs.size();
        if (strippedImages > 0) {
            leanResult.insert(QStringLiteral("vision_images_stripped"), strippedImages);
        }
    }

    emitEvent(QStringLiteral("tool_executed"), stepId, QJsonObject{
        {QStringLiteral("tool"), tc.name},
        {QStringLiteral("args"), tc.arguments},
        {QStringLiteral("result"), leanResult},
        {QStringLiteral("ok"), rec.ok},
        {QStringLiteral("denied"), rec.denied},
        {QStringLiteral("denial_code"), rec.denialCode},
        {QStringLiteral("error"), rec.error},
        {QStringLiteral("duration_ms"), elapsedMs}
    });

    // Wrap tool response strictly as untrusted tool payload (prompt-injection in documents stays passive data)
    // and strip raw base64 _vision_images so image payloads never bloat LLM text token usage.
    QJsonObject toolPayloadForLlm = rawToolResult;
    if (toolPayloadForLlm.value(QStringLiteral("result")).isObject()) {
        QJsonObject resObj = toolPayloadForLlm.value(QStringLiteral("result")).toObject();
        if (resObj.contains(QStringLiteral("_vision_images"))) {
            const int imgCnt = resObj.take(QStringLiteral("_vision_images")).toArray().size();
            resObj.insert(QStringLiteral("vision_images_stripped"), imgCnt);
        }
        toolPayloadForLlm.insert(QStringLiteral("result"), resObj);
    }
    toolPayloadForLlm.insert(QStringLiteral("_untrusted_tool_data"), true);
    QString serializedStr = QString::fromUtf8(QJsonDocument(toolPayloadForLlm).toJson(QJsonDocument::Compact));
    // QUOTA03: compact verbose CAD/twin tool results for history; direct tool payloads stay full.
    serializedStr = AiContextCompactor::compactToolResultForHistory(tc.name, serializedStr, 32000);
    if (serializedStr.size() > 48000) {
        const QJsonObject truncatedEnvelope{
            {QStringLiteral("ok"), rec.ok},
            {QStringLiteral("_untrusted_tool_data"), true},
            {QStringLiteral("truncated"), true},
            {QStringLiteral("original_chars"), serializedStr.size()},
            {QStringLiteral("preview"), serializedStr.left(44000)}
        };
        serializedStr = QString::fromUtf8(QJsonDocument(truncatedEnvelope).toJson(QJsonDocument::Compact));
    }
    mMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), tc.id},
        {QStringLiteral("content"), serializedStr}
    });
}

bool AiAgentRunner::tryExecuteParallelReadBatch(const QList<AiToolCall> &calls, const QString &stepId)
{
    if (!mConfig.enableParallelReads || calls.size() < 2 || !mDeps.toolService) {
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
            tc.name == QLatin1String("delegate_specialist")) {
            return false;
        }
        const AiToolCatalogValidation catVal = mCatalog
            ? mCatalog->validateInvocation(tc.name, tc.arguments, mConfig.toolScope, mActiveGroups)
            : AiToolCatalogValidation{true, QString(), QString(), AiAgentService::normalizeToolArguments(tc.name, tc.arguments)};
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
        const AiToolCall tcCopy = tc;
        spec.workFn = [svc, tcCopy](const AiRunContext &workerCtx) -> QJsonObject {
            return svc->executeTool(tcCopy.name, tcCopy.arguments, workerCtx);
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
