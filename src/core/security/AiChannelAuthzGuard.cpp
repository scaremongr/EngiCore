#include "security/AiChannelAuthzGuard.h"

#include <QDateTime>
#include <QJsonArray>
#include <QSet>

namespace {

qint64 nowMs(qint64 ts)
{
    return ts > 0 ? ts : QDateTime::currentMSecsSinceEpoch();
}

const QSet<QString> &untrustedEscalationKeySet()
{
    static const QSet<QString> keys = {
        QStringLiteral("_allowed_folders"),
        QStringLiteral("_trusted_context"),
        QStringLiteral("_access_override"),
        QStringLiteral("is_trusted"),
        QStringLiteral("trusted"),
        QStringLiteral("trust_level"),
        QStringLiteral("bypass_policy"),
        QStringLiteral("self_approve"),
        QStringLiteral("override_project_id"),
        QStringLiteral("access_override"),
        QStringLiteral("elevate")
    };
    return keys;
}

QJsonValue stripJsonValue(const QJsonValue &val, QStringList *strippedOut)
{
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        QJsonObject cleaned;
        const QSet<QString> &forbidden = untrustedEscalationKeySet();
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            if (forbidden.contains(it.key().trimmed().toLower())) {
                if (strippedOut && !strippedOut->contains(it.key())) {
                    strippedOut->append(it.key());
                }
                continue;
            }
            cleaned.insert(it.key(), stripJsonValue(it.value(), strippedOut));
        }
        return cleaned;
    }
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        QJsonArray cleaned;
        for (const QJsonValue &elem : arr) {
            cleaned.append(stripJsonValue(elem, strippedOut));
        }
        return cleaned;
    }
    return val;
}

} // namespace

QJsonObject AiChannelAuthzDecision::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("allowed"), allowed);
    obj.insert(QStringLiteral("decision_code"), decisionCode);
    obj.insert(QStringLiteral("reason"), reason);
    QJsonArray arr;
    for (const QString &k : strippedUntrustedKeys) {
        arr.append(k);
    }
    obj.insert(QStringLiteral("stripped_untrusted_keys"), arr);
    return obj;
}

AiChannelAuthzGuard::AiChannelAuthzGuard()
{
    mChannelEnabled.insert(static_cast<int>(AiInvocationChannel::BridgeIpc), true);
    mChannelEnabled.insert(static_cast<int>(AiInvocationChannel::ScheduledTask), true);
    mChannelEnabled.insert(static_cast<int>(AiInvocationChannel::BackgroundWorker), true);
}

QString AiChannelAuthzGuard::channelToString(AiInvocationChannel ch)
{
    switch (ch) {
    case AiInvocationChannel::BridgeIpc: return QStringLiteral("bridge_ipc");
    case AiInvocationChannel::ScheduledTask: return QStringLiteral("scheduled_task");
    case AiInvocationChannel::BackgroundWorker: return QStringLiteral("background_worker");
    }
    return QStringLiteral("bridge_ipc");
}

void AiChannelAuthzGuard::setChannelEnabled(AiInvocationChannel ch, bool enabled)
{
    mChannelEnabled.insert(static_cast<int>(ch), enabled);
}

bool AiChannelAuthzGuard::isChannelEnabled(AiInvocationChannel ch) const
{
    return mChannelEnabled.value(static_cast<int>(ch), true);
}

void AiChannelAuthzGuard::issueGrant(const AiChannelGrant &grant)
{
    if (!grant.grantId.trimmed().isEmpty()) {
        mGrants.insert(grant.grantId, grant);
    }
}

void AiChannelAuthzGuard::revokeGrant(const QString &grantId)
{
    auto it = mGrants.find(grantId);
    if (it != mGrants.end()) {
        it.value().revoked = true;
    }
}

QJsonObject AiChannelAuthzGuard::stripUntrustedClientEscalationFields(const QJsonObject &rawParams,
                                                                      QStringList *strippedKeysOut)
{
    if (strippedKeysOut) {
        strippedKeysOut->clear();
    }
    return stripJsonValue(rawParams, strippedKeysOut).toObject();
}

bool AiChannelAuthzGuard::operationMatchesGrant(const QStringList &allowedOps, const QString &operation) const
{
    for (const QString &pattern : allowedOps) {
        if (pattern == QStringLiteral("*") || pattern == operation) {
            return true;
        }
        if (pattern.endsWith(QStringLiteral("*"))) {
            const QString prefix = pattern.left(pattern.size() - 1);
            if (operation.startsWith(prefix)) {
                return true;
            }
        }
    }
    return false;
}

AiChannelAuthzDecision AiChannelAuthzGuard::authorizeOperation(AiInvocationChannel ch,
                                                                 const QString &grantId,
                                                                 const QString &operation,
                                                                 int targetProjectId,
                                                                 bool requiresWrite,
                                                                 qint64 nowUtcMs) const
{
    AiChannelAuthzDecision dec;
    if (!isChannelEnabled(ch)) {
        dec.decisionCode = QStringLiteral("channel_disabled");
        dec.reason = QStringLiteral("Invocation channel '%1' is disabled.").arg(channelToString(ch));
        return dec;
    }

    const auto it = mGrants.constFind(grantId);
    if (grantId.trimmed().isEmpty() || it == mGrants.constEnd()) {
        dec.decisionCode = QStringLiteral("missing_or_unknown_grant");
        dec.reason = QStringLiteral("Client does not present a valid authorization grant.");
        return dec;
    }

    const AiChannelGrant &grant = it.value();
    if (grant.channel != ch) {
        dec.decisionCode = QStringLiteral("grant_channel_mismatch");
        dec.reason = QStringLiteral("Grant was not issued for this channel.");
        return dec;
    }
    if (grant.revoked) {
        dec.decisionCode = QStringLiteral("grant_revoked");
        dec.reason = QStringLiteral("Authorization grant has been revoked.");
        return dec;
    }

    const qint64 ts = nowMs(nowUtcMs);
    if (grant.expiresAtUtcMs > 0 && ts > grant.expiresAtUtcMs) {
        dec.decisionCode = QStringLiteral("grant_expired");
        dec.reason = QStringLiteral("Authorization grant context TTL has expired.");
        return dec;
    }

    if (!operationMatchesGrant(grant.allowedOperations, operation)) {
        dec.decisionCode = QStringLiteral("operation_not_permitted");
        dec.reason = QStringLiteral("Operation '%1' is outside client grant capabilities.").arg(operation);
        return dec;
    }

    if (targetProjectId > 0 && !grant.allowedProjectIds.contains(targetProjectId)) {
        dec.decisionCode = QStringLiteral("project_access_denied");
        dec.reason = QStringLiteral("Grant does not include access to project %1.").arg(targetProjectId);
        return dec;
    }

    if (requiresWrite && !grant.allowWrites) {
        dec.decisionCode = QStringLiteral("write_not_permitted");
        dec.reason = QStringLiteral("Write capability is disabled on this grant.");
        return dec;
    }

    dec.allowed = true;
    dec.decisionCode = QStringLiteral("authorized");
    dec.reason = QStringLiteral("Channel operation authorized.");
    return dec;
}

bool AiChannelAuthzGuard::suspendWaitingTask(const AiSuspendedTaskRecord &task)
{
    if (task.taskId.trimmed().isEmpty()) {
        return false;
    }
    mSuspendedTasks.insert(task.taskId, task);
    return true;
}

AiChannelAuthzDecision AiChannelAuthzGuard::resumeWaitingTask(const QString &taskId,
                                                                const QString &approverPrincipalId,
                                                                bool selfApprovalAttempt,
                                                                qint64 nowUtcMs)
{
    AiChannelAuthzDecision dec;
    const auto it = mSuspendedTasks.constFind(taskId);
    if (it == mSuspendedTasks.constEnd()) {
        dec.decisionCode = QStringLiteral("unknown_waiting_task");
        dec.reason = QStringLiteral("Waiting task not found.");
        return dec;
    }
    const AiSuspendedTaskRecord task = it.value();

    // A suspended/waiting task cannot approve itself, and when external approval is required
    // the approver cannot share the same principal identity as the suspended task originator.
    if (selfApprovalAttempt || approverPrincipalId.trimmed().isEmpty()
        || (task.requiresExternalApproval && approverPrincipalId == task.principalId)) {
        dec.decisionCode = QStringLiteral("waiting_task_self_approval_forbidden");
        dec.reason = QStringLiteral("Waiting scheduled or background task cannot approve itself.");
        return dec;
    }

    const AiChannelAuthzDecision recheck = authorizeOperation(
        task.channel, task.grantId, task.operation, task.targetProjectId, task.requiresWrite, nowUtcMs);
    if (!recheck.allowed) {
        dec.decisionCode = QStringLiteral("reauth_failed_on_resume");
        dec.reason = QStringLiteral("Re-authorization failed on task resume (%1): %2")
                         .arg(recheck.decisionCode, recheck.reason);
        return dec;
    }

    mSuspendedTasks.remove(taskId);
    return recheck;
}
