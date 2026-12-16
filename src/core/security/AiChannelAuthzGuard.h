#ifndef AICHANNELAUTHZGUARD_H
#define AICHANNELAUTHZGUARD_H

#include "AiCore_global.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

enum class AiInvocationChannel {
    BridgeIpc = 0,
    ScheduledTask,
    BackgroundWorker
};

struct AICORE_EXPORT AiChannelGrant {
    QString grantId;
    QString principalId;
    AiInvocationChannel channel = AiInvocationChannel::BridgeIpc;
    QStringList allowedOperations; // e.g. "ping", "tools/list", "tools/call:get_app_info", "tools/call:*"
    QList<int> allowedProjectIds;
    bool allowWrites = false;
    qint64 issuedAtUtcMs = 0;
    qint64 expiresAtUtcMs = 0;
    bool revoked = false;
};

struct AICORE_EXPORT AiSuspendedTaskRecord {
    QString taskId;
    AiInvocationChannel channel = AiInvocationChannel::ScheduledTask;
    QString grantId;
    QString principalId;
    QString operation;
    int targetProjectId = 0;
    bool requiresWrite = false;
    bool requiresExternalApproval = true;
    qint64 suspendedAtUtcMs = 0;
};

struct AICORE_EXPORT AiChannelAuthzDecision {
    bool allowed = false;
    QString decisionCode;
    QString reason;
    QStringList strippedUntrustedKeys;

    QJsonObject toJson() const;
};

/// SEC05 unified capability, project, operation, TTL, and anti-escalation guard
/// shared across AiBridgeServer (IPC), ScheduledTask runs, and BackgroundWorker invocations.
class AICORE_EXPORT AiChannelAuthzGuard
{
public:
    AiChannelAuthzGuard();

    void setChannelEnabled(AiInvocationChannel ch, bool enabled);
    bool isChannelEnabled(AiInvocationChannel ch) const;

    void issueGrant(const AiChannelGrant &grant);
    void revokeGrant(const QString &grantId);
    bool hasGrant(const QString &grantId) const { return mGrants.contains(grantId); }

    /// Recursively strips client-supplied privilege/trust escalation fields
    /// (_allowed_folders, _trusted_context, is_trusted, bypass_policy, self_approve, etc.)
    /// so external client parameters can never establish a trusted execution context.
    static QJsonObject stripUntrustedClientEscalationFields(const QJsonObject &rawParams,
                                                            QStringList *strippedKeysOut = nullptr);

    AiChannelAuthzDecision authorizeOperation(AiInvocationChannel ch,
                                              const QString &grantId,
                                              const QString &operation,
                                              int targetProjectId,
                                              bool requiresWrite,
                                              qint64 nowUtcMs = 0) const;

    bool suspendWaitingTask(const AiSuspendedTaskRecord &task);
    AiChannelAuthzDecision resumeWaitingTask(const QString &taskId,
                                             const QString &approverPrincipalId,
                                             bool selfApprovalAttempt,
                                             qint64 nowUtcMs = 0);

    static QString channelToString(AiInvocationChannel ch);

private:
    bool operationMatchesGrant(const QStringList &allowedOps, const QString &operation) const;

    QHash<int, bool> mChannelEnabled;
    QHash<QString, AiChannelGrant> mGrants;
    QHash<QString, AiSuspendedTaskRecord> mSuspendedTasks;
};

#endif // AICHANNELAUTHZGUARD_H
