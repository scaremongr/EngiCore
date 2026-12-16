#include "AiPlanStagingService.h"

#include <QSet>

namespace {

QString actionStatusToString(AiStagedActionStatus s)
{
    switch (s) {
    case AiStagedActionStatus::Pending: return QStringLiteral("pending");
    case AiStagedActionStatus::Approved: return QStringLiteral("approved");
    case AiStagedActionStatus::Rejected: return QStringLiteral("rejected");
    case AiStagedActionStatus::Applied: return QStringLiteral("applied");
    case AiStagedActionStatus::ConflictStale: return QStringLiteral("conflict_stale");
    case AiStagedActionStatus::ReconciliationRequired: return QStringLiteral("reconciliation_required");
    case AiStagedActionStatus::Blocked: return QStringLiteral("blocked");
    }
    return QStringLiteral("pending");
}

} // namespace

QJsonObject AiStagedPlanAction::toJson() const
{
    return QJsonObject{
        {QStringLiteral("action_id"), actionId},
        {QStringLiteral("tool_name"), toolName},
        {QStringLiteral("arguments"), arguments},
        {QStringLiteral("base_ref"), baseRef.toJson()},
        {QStringLiteral("draft_tx_id"), draftTxId},
        {QStringLiteral("verified_draft_sha256"), verifiedDraftSha256},
        {QStringLiteral("effects"), AiStagedPlanSnapshot::effectsToSummaryString(effects)},
        {QStringLiteral("block_reasons"), QJsonArray::fromStringList(blockReasons)},
        {QStringLiteral("approved"), approved},
        {QStringLiteral("rejected"), rejected},
        {QStringLiteral("applied"), applied},
        {QStringLiteral("receipt_id"), receiptId},
        {QStringLiteral("status"), actionStatusToString(status)}
    };
}

QString AiStagedPlanSnapshot::effectsToSummaryString(AiToolEffects fx)
{
    QStringList parts;
    if (fx.testFlag(AiToolEffect::ReadInput)) parts << QStringLiteral("ReadInput");
    if (fx.testFlag(AiToolEffect::CreateTempFile)) parts << QStringLiteral("CreateTempFile");
    if (fx.testFlag(AiToolEffect::ExportFile)) parts << QStringLiteral("ExportFile");
    if (fx.testFlag(AiToolEffect::MutateProject)) parts << QStringLiteral("MutateProject");
    if (fx.testFlag(AiToolEffect::ScheduleRead)) parts << QStringLiteral("ScheduleRead");
    if (fx.testFlag(AiToolEffect::ScheduleMutate)) parts << QStringLiteral("ScheduleMutate");
    if (fx.testFlag(AiToolEffect::Network)) parts << QStringLiteral("Network");
    if (fx.testFlag(AiToolEffect::ExternalProcess)) parts << QStringLiteral("ExternalProcess");
    if (fx.testFlag(AiToolEffect::ManagedLocalCad)) parts << QStringLiteral("ManagedLocalCad");
    if (fx.testFlag(AiToolEffect::LegacyArbitraryScript)) parts << QStringLiteral("LegacyArbitraryScript");
    if (fx.testFlag(AiToolEffect::UiInteraction)) parts << QStringLiteral("UiInteraction");
    return parts.isEmpty() ? QStringLiteral("None") : parts.join(QLatin1Char('|'));
}

QJsonObject AiStagedPlanSnapshot::toJson() const
{
    QJsonArray actArr;
    for (const AiStagedPlanAction &a : actions) actArr.append(a.toJson());
    QJsonArray baseArr;
    for (const AiDocumentRef &b : baseRefs) baseArr.append(b.toJson());
    return QJsonObject{
        {QStringLiteral("plan_id"), planId},
        {QStringLiteral("run_id"), runId},
        {QStringLiteral("approval_version"), static_cast<qint64>(approvalVersion)},
        {QStringLiteral("total_effects"), effectsToSummaryString(totalEffects)},
        {QStringLiteral("base_refs"), baseArr},
        {QStringLiteral("verified_draft_sha256s"), QJsonArray::fromStringList(verifiedDraftSha256s)},
        {QStringLiteral("block_reasons"), QJsonArray::fromStringList(blockReasons)},
        {QStringLiteral("requires_reapproval"), requiresReapproval},
        {QStringLiteral("actions"), actArr}
    };
}

QJsonObject AiPlanPublishOutcome::toJson() const
{
    QJsonObject recObj;
    for (auto it = receiptsByActionId.constBegin(); it != receiptsByActionId.constEnd(); ++it) {
        recObj.insert(it.key(), it.value());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("final_state"), finalStateLabel},
        {QStringLiteral("applied_action_ids"), QJsonArray::fromStringList(appliedActionIds)},
        {QStringLiteral("skipped_action_ids"), QJsonArray::fromStringList(skippedActionIds)},
        {QStringLiteral("deduplicated_replay"), deduplicatedReplay},
        {QStringLiteral("conflict_stale"), conflictStale},
        {QStringLiteral("reconciliation_required"), reconciliationRequired},
        {QStringLiteral("denial_code"), denialCode},
        {QStringLiteral("error"), error},
        {QStringLiteral("receipts_by_action_id"), recObj}
    };
}

void AiPlanStagingService::recomputeAggregates(AiStagedPlanSnapshot &plan)
{
    plan.totalEffects = AiToolEffect::None;
    plan.baseRefs.clear();
    plan.verifiedDraftSha256s.clear();
    plan.blockReasons.clear();

    QSet<QString> seenDocKeys;
    for (AiStagedPlanAction &a : plan.actions) {
        if (!a.blockReasons.isEmpty() && a.status == AiStagedActionStatus::Pending) {
            a.status = AiStagedActionStatus::Blocked;
        }
        if (!a.rejected) {
            plan.totalEffects |= a.effects;
        }
        if (!a.baseRef.logicalId.isEmpty() || !a.baseRef.displayPath.isEmpty()) {
            const QString k = a.baseRef.versionKey();
            if (!seenDocKeys.contains(k)) {
                seenDocKeys.insert(k);
                plan.baseRefs.append(a.baseRef);
            }
        }
        if (!a.verifiedDraftSha256.isEmpty() && !plan.verifiedDraftSha256s.contains(a.verifiedDraftSha256)) {
            plan.verifiedDraftSha256s.append(a.verifiedDraftSha256);
        }
        for (const QString &r : a.blockReasons) {
            if (!r.isEmpty() && !plan.blockReasons.contains(r)) {
                plan.blockReasons.append(r);
            }
        }
    }
}

AiStagedPlanSnapshot AiPlanStagingService::stageActions(const QString &runId,
                                                        const QList<AiStagedPlanAction> &actions)
{
    AiStagedPlanSnapshot plan;
    plan.planId = QStringLiteral("plan_%1_%2").arg(runId.isEmpty() ? QStringLiteral("core") : runId).arg(mNextPlanSeq++);
    plan.runId = runId;
    plan.approvalVersion = 1;
    plan.actions = actions;
    for (int i = 0; i < plan.actions.size(); ++i) {
        if (plan.actions[i].actionId.isEmpty()) {
            plan.actions[i].actionId = QStringLiteral("act_%1").arg(i + 1);
        }
        if (!plan.actions[i].blockReasons.isEmpty()) {
            plan.actions[i].status = AiStagedActionStatus::Blocked;
        }
    }
    recomputeAggregates(plan);
    mPlans.insert(plan.planId, plan);
    return plan;
}

bool AiPlanStagingService::hasPlan(const QString &planId) const
{
    return mPlans.contains(planId);
}

AiStagedPlanSnapshot AiPlanStagingService::snapshot(const QString &planId) const
{
    return mPlans.value(planId);
}

bool AiPlanStagingService::applyQuickEdit(const QString &planId,
                                          const QString &actionId,
                                          const QJsonObject &editedArgs,
                                          const QString &editedVerifiedDraftSha256,
                                          QString *errOut)
{
    if (!mPlans.contains(planId)) {
        if (errOut) *errOut = QStringLiteral("План '%1' не найден.").arg(planId);
        return false;
    }
    AiStagedPlanSnapshot &plan = mPlans[planId];
    bool found = false;
    for (AiStagedPlanAction &a : plan.actions) {
        if (a.actionId == actionId) {
            found = true;
            if (a.applied) {
                if (errOut) *errOut = QStringLiteral("Действие '%1' уже применено.").arg(actionId);
                return false;
            }
            a.arguments = editedArgs;
            if (!editedVerifiedDraftSha256.isEmpty()) {
                a.verifiedDraftSha256 = editedVerifiedDraftSha256;
            }
            a.approved = false;
            a.rejected = false;
            a.status = a.blockReasons.isEmpty() ? AiStagedActionStatus::Pending : AiStagedActionStatus::Blocked;
        } else if (!a.applied) {
            // Quick edit invalidates any previous whole-plan approval token cleanly
            a.approved = false;
            if (a.status == AiStagedActionStatus::Approved) {
                a.status = AiStagedActionStatus::Pending;
            }
        }
    }
    if (!found) {
        if (errOut) *errOut = QStringLiteral("Действие '%1' не найдено в плане '%2'.").arg(actionId, planId);
        return false;
    }

    ++plan.approvalVersion;
    plan.requiresReapproval = true;
    recomputeAggregates(plan);
    return true;
}

bool AiPlanStagingService::decideActions(const QString &planId,
                                         quint64 expectedApprovalVersion,
                                         const QStringList &approvedActionIds,
                                         const QStringList &rejectedActionIds,
                                         QString *errOut)
{
    if (!mPlans.contains(planId)) {
        if (errOut) *errOut = QStringLiteral("План '%1' не найден.").arg(planId);
        return false;
    }
    AiStagedPlanSnapshot &plan = mPlans[planId];
    if (expectedApprovalVersion != plan.approvalVersion) {
        if (errOut) {
            *errOut = QStringLiteral("Версия согласования устарела (ожидалась %1, текущая %2): требуется новое подтверждение.")
                          .arg(expectedApprovalVersion)
                          .arg(plan.approvalVersion);
        }
        return false;
    }

    const QSet<QString> approvedSet(approvedActionIds.cbegin(), approvedActionIds.cend());
    const QSet<QString> rejectedSet(rejectedActionIds.cbegin(), rejectedActionIds.cend());

    for (AiStagedPlanAction &a : plan.actions) {
        if (rejectedSet.contains(a.actionId)) {
            a.approved = false;
            a.rejected = true;
            a.status = AiStagedActionStatus::Rejected;
            continue;
        }
        if (approvedSet.contains(a.actionId)) {
            if (!a.blockReasons.isEmpty()) {
                if (errOut) {
                    *errOut = QStringLiteral("Действие '%1' заблокировано: %2")
                                  .arg(a.actionId, a.blockReasons.join(QStringLiteral("; ")));
                }
                return false;
            }
            a.approved = true;
            a.rejected = false;
            a.status = AiStagedActionStatus::Approved;
            continue;
        }
        // Unlisted action during partial decision remains skipped/rejected if other actions were chosen
        if (!approvedSet.isEmpty() || !rejectedSet.isEmpty()) {
            a.approved = false;
            a.rejected = true;
            a.status = AiStagedActionStatus::Rejected;
        }
    }

    plan.requiresReapproval = false;
    ++plan.approvalVersion;
    recomputeAggregates(plan);
    return true;
}

AiPlanPublishOutcome AiPlanStagingService::publishApproved(const QString &planId,
                                                           quint64 expectedApprovalVersion,
                                                           const QString &idempotencyKey,
                                                           const RevisionCheckFn &revisionCheckFn,
                                                           const ApplyActionFn &applyFn)
{
    AiPlanPublishOutcome out;
    const QString cleanKey = idempotencyKey.trimmed();
    if (!cleanKey.isEmpty() && mIdempotencyCache.contains(cleanKey)) {
        out = mIdempotencyCache.value(cleanKey);
        out.deduplicatedReplay = true;
        return out;
    }

    if (!mPlans.contains(planId)) {
        out.finalStateLabel = QStringLiteral("failed");
        out.denialCode = QStringLiteral("plan_not_found");
        out.error = QStringLiteral("План '%1' не найден.").arg(planId);
        return out;
    }

    AiStagedPlanSnapshot &plan = mPlans[planId];
    if (plan.requiresReapproval || expectedApprovalVersion != plan.approvalVersion) {
        out.finalStateLabel = QStringLiteral("waiting_approval");
        out.denialCode = QStringLiteral("reapproval_required");
        out.error = QStringLiteral("Требуется повторное согласование после изменения плана или быстрой правки.");
        return out;
    }

    QList<int> approvedIndices;
    for (int i = 0; i < plan.actions.size(); ++i) {
        const AiStagedPlanAction &a = plan.actions.at(i);
        if (a.rejected || !a.approved) {
            out.skippedActionIds << a.actionId;
            continue;
        }
        if (!a.blockReasons.isEmpty()) {
            out.finalStateLabel = QStringLiteral("waiting_approval");
            out.denialCode = QStringLiteral("action_blocked");
            out.error = QStringLiteral("Нельзя применить заблокированное действие '%1'.").arg(a.actionId);
            return out;
        }
        approvedIndices.append(i);
    }

    if (approvedIndices.isEmpty()) {
        out.ok = true;
        out.finalStateLabel = QStringLiteral("rejected");
        return out;
    }

    // Phase 1: R18 revision / base-SHA check BEFORE publishing anything
    for (int idx : approvedIndices) {
        AiStagedPlanAction &a = plan.actions[idx];
        if (revisionCheckFn) {
            QString conflictReason;
            if (!revisionCheckFn(a, &conflictReason)) {
                a.status = AiStagedActionStatus::ConflictStale;
                out.ok = false;
                out.conflictStale = true;
                out.finalStateLabel = QStringLiteral("stale");
                out.denialCode = QStringLiteral("r18_revision_conflict");
                out.error = conflictReason.isEmpty()
                    ? QStringLiteral("Конфликт базовой ревизии R18 для '%1'.").arg(a.actionId)
                    : conflictReason;
                return out;
            }
        }
    }

    // Phase 2: Execute approved actions and record receipts
    for (int idx : approvedIndices) {
        AiStagedPlanAction &a = plan.actions[idx];
        QString receiptId;
        bool outcomeUnknown = false;
        QString applyErr;
        const bool appliedOk = applyFn ? applyFn(a, &receiptId, &outcomeUnknown, &applyErr) : true;
        if (outcomeUnknown || (appliedOk && receiptId.trimmed().isEmpty())) {
            a.status = AiStagedActionStatus::ReconciliationRequired;
            out.ok = false;
            out.reconciliationRequired = true;
            out.finalStateLabel = QStringLiteral("reconciliation_required");
            out.denialCode = QStringLiteral("lost_receipt_reconciliation_required");
            out.error = applyErr.isEmpty()
                ? QStringLiteral("Квитанция публикации для '%1' потеряна: требуется сверка.").arg(a.actionId)
                : applyErr;
            if (!cleanKey.isEmpty()) {
                mIdempotencyCache.insert(cleanKey, out);
            }
            return out;
        }
        if (!appliedOk) {
            out.ok = false;
            out.finalStateLabel = QStringLiteral("failed");
            out.denialCode = QStringLiteral("apply_failed");
            out.error = applyErr;
            return out;
        }
        a.applied = true;
        a.receiptId = receiptId;
        a.status = AiStagedActionStatus::Applied;
        out.appliedActionIds << a.actionId;
        out.receiptsByActionId.insert(a.actionId, receiptId);
    }

    out.ok = true;
    out.finalStateLabel = QStringLiteral("completed");
    if (!cleanKey.isEmpty()) {
        mIdempotencyCache.insert(cleanKey, out);
    }
    return out;
}
