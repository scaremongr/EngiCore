#include "AiDependencyPlan.h"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace {

bool isFinishedStatus(AiPlanStepStatus s)
{
    return s == AiPlanStepStatus::Done || s == AiPlanStepStatus::Skipped;
}

bool isMutatingToolName(const QString &toolName)
{
    return toolName.contains(QLatin1String("modify_")) ||
           toolName.contains(QLatin1String("edit_")) ||
           toolName.contains(QLatin1String("build_")) ||
           toolName.contains(QLatin1String("write_")) ||
           toolName.contains(QLatin1String("update_"));
}

} // namespace

QString AiPlanStep::statusToString(AiPlanStepStatus s)
{
    switch (s) {
    case AiPlanStepStatus::Pending: return QStringLiteral("pending");
    case AiPlanStepStatus::Running: return QStringLiteral("running");
    case AiPlanStepStatus::Done: return QStringLiteral("done");
    case AiPlanStepStatus::Failed: return QStringLiteral("failed");
    case AiPlanStepStatus::Invalidated: return QStringLiteral("invalidated");
    case AiPlanStepStatus::Skipped: return QStringLiteral("skipped");
    }
    return QStringLiteral("pending");
}

QJsonObject AiPlanStep::toJson() const
{
    return QJsonObject{
        {QStringLiteral("step_id"), stepId},
        {QStringLiteral("title"), title},
        {QStringLiteral("depends_on"), QJsonArray::fromStringList(dependsOn)},
        {QStringLiteral("target_key"), targetKey},
        {QStringLiteral("completion_condition"), completionCondition},
        {QStringLiteral("bound_document_ref"), boundDocumentRef.toJson()},
        {QStringLiteral("status"), statusToString(status)},
        {QStringLiteral("result_summary"), resultSummary},
        {QStringLiteral("error"), error}
    };
}

void AiDependencyPlan::addStep(const AiPlanStep &step)
{
    const int idx = indexOfStep(step.stepId);
    if (idx >= 0) {
        mSteps[idx] = step;
    } else {
        mSteps.append(step);
    }
}

bool AiDependencyPlan::hasStep(const QString &stepId) const
{
    return indexOfStep(stepId) >= 0;
}

AiPlanStep AiDependencyPlan::step(const QString &stepId) const
{
    const int idx = indexOfStep(stepId);
    return idx >= 0 ? mSteps.at(idx) : AiPlanStep{};
}

int AiDependencyPlan::indexOfStep(const QString &stepId) const
{
    for (int i = 0; i < mSteps.size(); ++i) {
        if (mSteps.at(i).stepId == stepId) return i;
    }
    return -1;
}

QList<AiPlanStep> AiDependencyPlan::readySteps() const
{
    QList<AiPlanStep> ready;
    for (const AiPlanStep &s : mSteps) {
        if (s.status != AiPlanStepStatus::Pending && s.status != AiPlanStepStatus::Invalidated) {
            continue;
        }
        bool allDepsDone = true;
        for (const QString &depId : s.dependsOn) {
            const int dIdx = indexOfStep(depId);
            if (dIdx < 0 || !isFinishedStatus(mSteps.at(dIdx).status)) {
                allDepsDone = false;
                break;
            }
        }
        if (allDepsDone) {
            ready.append(s);
        }
    }
    return ready;
}

bool AiDependencyPlan::markStepDone(const QString &stepId, const QString &resultSummary)
{
    const int idx = indexOfStep(stepId);
    if (idx < 0) return false;
    mSteps[idx].status = AiPlanStepStatus::Done;
    mSteps[idx].resultSummary = resultSummary;
    mSteps[idx].error.clear();
    return true;
}

bool AiDependencyPlan::markStepFailed(const QString &stepId, const QString &error)
{
    const int idx = indexOfStep(stepId);
    if (idx < 0) return false;
    mSteps[idx].status = AiPlanStepStatus::Failed;
    mSteps[idx].error = error;
    return true;
}

QStringList AiDependencyPlan::invalidateAndReplanTarget(const QString &targetKey,
                                                         const AiDocumentRef *updatedDocRef)
{
    QSet<QString> toInvalidate;
    for (const AiPlanStep &s : mSteps) {
        if (!targetKey.isEmpty() && s.targetKey == targetKey) {
            toInvalidate.insert(s.stepId);
        }
    }

    // Transitively close over dependents
    bool changed = true;
    while (changed) {
        changed = false;
        for (const AiPlanStep &s : mSteps) {
            if (toInvalidate.contains(s.stepId)) continue;
            for (const QString &dep : s.dependsOn) {
                if (toInvalidate.contains(dep)) {
                    toInvalidate.insert(s.stepId);
                    changed = true;
                    break;
                }
            }
        }
    }

    QStringList invalidatedOrdered;
    for (AiPlanStep &s : mSteps) {
        if (toInvalidate.contains(s.stepId)) {
            s.status = AiPlanStepStatus::Invalidated;
            s.resultSummary.clear();
            s.error.clear();
            if (updatedDocRef && s.targetKey == targetKey) {
                s.boundDocumentRef = *updatedDocRef;
            }
            invalidatedOrdered << s.stepId;
        }
    }
    return invalidatedOrdered;
}

int AiDependencyPlan::completedCount() const
{
    int c = 0;
    for (const AiPlanStep &s : mSteps) {
        if (s.status == AiPlanStepStatus::Done) ++c;
    }
    return c;
}

int AiDependencyPlan::incompleteCount() const
{
    int c = 0;
    for (const AiPlanStep &s : mSteps) {
        if (!isFinishedStatus(s.status)) ++c;
    }
    return c;
}

QJsonObject AiDependencyPlan::toJson() const
{
    QJsonArray arr;
    for (const AiPlanStep &s : mSteps) arr.append(s.toJson());
    return QJsonObject{
        {QStringLiteral("completed_count"), completedCount()},
        {QStringLiteral("incomplete_count"), incompleteCount()},
        {QStringLiteral("steps"), arr}
    };
}

void AiExecutionBudget::recordModelUsage(int promptTokens, int completionTokens, double costUsd)
{
    ++usedModelRequests;
    usedTotalTokens += qMax(0, promptTokens) + qMax(0, completionTokens);
    if (costUsd > 0.0) {
        usedCostUsd += costUsd;
    }
}

void AiExecutionBudget::recordToolCall()
{
    ++usedToolCalls;
}

bool AiExecutionBudget::isExhausted(QString *reasonOut) const
{
    if (maxModelRequests > 0 && usedModelRequests >= maxModelRequests) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Превышен лимит запросов к модели (%1/%2).")
                             .arg(usedModelRequests).arg(maxModelRequests);
        }
        return true;
    }
    if (maxToolCalls > 0 && usedToolCalls >= maxToolCalls) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Превышен лимит вызовов инструментов (%1/%2).")
                             .arg(usedToolCalls).arg(maxToolCalls);
        }
        return true;
    }
    if (maxTotalTokens > 0 && usedTotalTokens >= maxTotalTokens) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Превышен бюджет токенов (%1/%2).")
                             .arg(usedTotalTokens).arg(maxTotalTokens);
        }
        return true;
    }
    if (maxCostUsd > 0.0 && usedCostUsd >= maxCostUsd) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Превышен денежный бюджет ($%1/$%2).")
                             .arg(usedCostUsd, 0, 'f', 4)
                             .arg(maxCostUsd, 0, 'f', 4);
        }
        return true;
    }
    return false;
}

QJsonObject AiExecutionBudget::toJson() const
{
    return QJsonObject{
        {QStringLiteral("used_model_requests"), usedModelRequests},
        {QStringLiteral("max_model_requests"), maxModelRequests},
        {QStringLiteral("used_tool_calls"), usedToolCalls},
        {QStringLiteral("max_tool_calls"), maxToolCalls},
        {QStringLiteral("used_total_tokens"), usedTotalTokens},
        {QStringLiteral("max_total_tokens"), maxTotalTokens},
        {QStringLiteral("used_cost_usd"), usedCostUsd},
        {QStringLiteral("max_cost_usd"), maxCostUsd}
    };
}

QJsonObject AiExecutionBudget::buildIncompleteReport(const AiDependencyPlan *plan, const QString &reason) const
{
    QStringList doneIds;
    QStringList remainingIds;
    if (plan) {
        for (const AiPlanStep &s : plan->steps()) {
            if (s.status == AiPlanStepStatus::Done) {
                doneIds << s.stepId;
            } else if (s.status != AiPlanStepStatus::Skipped) {
                remainingIds << s.stepId;
            }
        }
    }
    return QJsonObject{
        {QStringLiteral("status"), QStringLiteral("incomplete_budget_exhausted")},
        {QStringLiteral("reason"), reason},
        {QStringLiteral("budget"), toJson()},
        {QStringLiteral("completed_steps"), QJsonArray::fromStringList(doneIds)},
        {QStringLiteral("remaining_steps"), QJsonArray::fromStringList(remainingIds)}
    };
}

QString AiCycleAndNoOpGuard::extractTargetKey(const QJsonObject &args, const QString &explicitTargetKey)
{
    if (!explicitTargetKey.trimmed().isEmpty()) {
        return explicitTargetKey.trimmed();
    }
    for (const QString &k : {QStringLiteral("file_path"), QStringLiteral("path"),
                             QStringLiteral("output_path"), QStringLiteral("target"),
                             QStringLiteral("dwg_path"), QStringLiteral("workbook_path")}) {
        const QString v = args.value(k).toString().trimmed();
        if (!v.isEmpty()) return v;
    }
    if (args.contains(QStringLiteral("plot_id"))) {
        return QStringLiteral("plot_%1").arg(args.value(QStringLiteral("plot_id")).toInt());
    }
    return QStringLiteral("_global");
}

bool AiCycleAndNoOpGuard::isZeroEffectResult(const QString &toolName, const QJsonObject &res)
{
    if (!isMutatingToolName(toolName)) {
        return false;
    }
    if (res.contains(QStringLiteral("changed")) && !res.value(QStringLiteral("changed")).toBool(true)) {
        return true;
    }
    if (res.contains(QStringLiteral("applied_count")) && res.value(QStringLiteral("applied_count")).toInt(1) == 0) {
        return true;
    }
    const QJsonObject inner = res.value(QStringLiteral("result")).toObject();
    if (inner.contains(QStringLiteral("changed")) && !inner.value(QStringLiteral("changed")).toBool(true)) {
        return true;
    }
    if (inner.contains(QStringLiteral("applied_count")) && inner.value(QStringLiteral("applied_count")).toInt(1) == 0) {
        return true;
    }
    return false;
}

void AiCycleAndNoOpGuard::reset()
{
    mTargetHistory.clear();
    mSameSuccess.clear();
}

AiCycleGuardDecision AiCycleAndNoOpGuard::checkBeforeExecute(const QString &toolName,
                                                             const QJsonObject &normalizedArgs,
                                                             const QString &targetKey)
{
    AiCycleGuardDecision dec;
    const QString tKey = extractTargetKey(normalizedArgs, targetKey);
    const QString argsJson = QString::fromUtf8(QJsonDocument(normalizedArgs).toJson(QJsonDocument::Compact));
    const QString sig = toolName + QLatin1Char('|') + argsJson;
    const QList<HistoryEntry> &hist = mTargetHistory[tKey];

    // 1. Check alternating cross-tool A-B-A-B pattern first so alternating cycles report `abab_cycle_detected`.
    if (hist.size() >= 3) {
        const HistoryEntry &prev1 = hist.at(hist.size() - 1); // B
        const HistoryEntry &prev2 = hist.at(hist.size() - 2); // A
        const HistoryEntry &prev3 = hist.at(hist.size() - 3); // B
        if (prev2.toolName == toolName &&
            prev1.toolName == prev3.toolName &&
            prev1.toolName != toolName &&
            prev2.signature == sig &&
            ((!prev2.ok || prev2.zeroEffect) && (!prev1.ok || prev1.zeroEffect || !prev3.ok || prev3.zeroEffect))) {
            dec.blocked = true;
            dec.isAlternatingAbab = true;
            dec.denialCode = QStringLiteral("abab_cycle_detected");
            dec.reason = QStringLiteral("Обнаружен зацикленный чередующийся переход '%1' <-> '%2' по цели '%3' без продвижения.")
                             .arg(toolName, prev1.toolName, tKey);
            return dec;
        }
    }

    // 2. Count exact unproductive repetitions (errors or zero-effect) for this signature
    int exactUnproductive = 0;
    for (const HistoryEntry &h : hist) {
        if (h.signature == sig && (!h.ok || h.zeroEffect)) {
            ++exactUnproductive;
        }
    }
    if (exactUnproductive >= 2) {
        dec.blocked = true;
        dec.denialCode = QStringLiteral("repeat_error_loop");
        dec.reason = QStringLiteral("Повторный вызов '%1' по цели '%2' с теми же параметрами после %3 безуспешных попыток заблокирован.")
                         .arg(toolName, tKey).arg(exactUnproductive);
        return dec;
    }

    // 3. The same successful call with the same result: the model does not see that it has the answer already.
    const int same = mSameSuccess.value(sig).count;
    if (same >= 3) {
        dec.blocked = true;
        dec.denialCode = QStringLiteral("repeat_same_call");
        dec.reason = QStringLiteral("Вызов '%1' с теми же параметрами уже выполнен %2 раза с тем же результатом, он есть выше. "
                                    "Используйте его и переходите к следующему шагу или дайте итоговый ответ.").arg(toolName).arg(same);
        return dec;
    }

    // If the last failure was on the same toolName, but the caller changed arguments (fixed input), allow retry cleanly!
    return dec;
}

void AiCycleAndNoOpGuard::recordResult(const QString &toolName,
                                       const QJsonObject &normalizedArgs,
                                       const QJsonObject &toolResult,
                                       const QString &targetKey)
{
    const QString tKey = extractTargetKey(normalizedArgs, targetKey);
    const QString argsJson = QString::fromUtf8(QJsonDocument(normalizedArgs).toJson(QJsonDocument::Compact));
    HistoryEntry entry;
    entry.toolName = toolName;
    entry.canonicalArgs = argsJson;
    entry.signature = toolName + QLatin1Char('|') + argsJson;
    entry.ok = toolResult.value(QStringLiteral("ok")).toBool(false);
    entry.zeroEffect = entry.ok && isZeroEffectResult(toolName, toolResult);
    mTargetHistory[tKey].append(entry);

    // The same "undo" several times in a row is not a loop.
    if (!entry.ok || !normalizedArgs.value(QStringLiteral("session_action")).toString().isEmpty()) return;
    static const QRegularExpression kWriter(QStringLiteral(
        "(^|_)(run|execute|fix|replace|save|assemble|merge|apply|propagate|create|generate|convert|export|insert|delete)(_|$)"));
    const bool writes = isMutatingToolName(toolName) || kWriter.match(toolName).hasMatch();
    SameSuccess same = mSameSuccess.value(entry.signature);
    if (writes) mSameSuccess.clear(); // after a write the same read can be useful again
    const QByteArray result = writes ? QByteArray() : QJsonDocument(toolResult).toJson(QJsonDocument::Compact);
    same.count = same.result == result ? same.count + 1 : 1;
    same.result = result;
    mSameSuccess.insert(entry.signature, same);
}
