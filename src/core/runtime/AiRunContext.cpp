#include "AiRunContext.h"

#include <QDateTime>
#include <QUuid>

namespace {
thread_local const AiRunContext *t_currentRunContext = nullptr;
}

const QStringList &AiRunContext::knownChannels()
{
    return AiToolAccessPolicy::knownChannels();
}

bool AiRunContext::isKnownChannel(const QString &channel)
{
    return AiToolAccessPolicy::isKnownChannel(channel);
}

AiRunContext AiRunContext::create(const QString &channel,
                                  const AiToolExecutionContext &accessCtx,
                                  const QString &hostId,
                                  const QString &projectId,
                                  const QString &userId,
                                  qint64 timeoutMs)
{
    AiRunContext ctx;
    ctx.runId = QStringLiteral("run_") + QUuid::createUuid().toString(QUuid::Id128).left(16);
    ctx.hostId = hostId;
    ctx.projectId = projectId;
    ctx.userId = userId;
    ctx.channel = channel;
    ctx.accessContext = accessCtx;
    ctx.accessContext.channel = channel;
    ctx.accessContext.enforceChannelAllowlist = true;
    ctx.runtimeProfile = AiPrivacyShield::isLocalPilotProfile()
        ? AiRuntimeProfile::LocalPilot
        : AiRuntimeProfile::Standard;
    ctx.policySnapshotId = QStringLiteral("pol_%1").arg(AiToolAccessPolicy::accessModeName(ctx.accessContext.mode));
    ctx.profileSnapshotId = (ctx.runtimeProfile == AiRuntimeProfile::LocalPilot)
        ? QStringLiteral("local_pilot")
        : QStringLiteral("standard");
    ctx.timeoutMs = timeoutMs;
    ctx.createdAtUtcMs = QDateTime::currentMSecsSinceEpoch();
    ctx.cancelToken = std::make_shared<std::atomic_bool>(false);
    return ctx;
}

bool AiRunContext::validate(QString *denialCodeOut,
                            QString *denialReasonOut,
                            qint64 nowUtcMs) const
{
    if (!isKnownChannel(channel)) {
        if (denialCodeOut) *denialCodeOut = QStringLiteral("unknown_channel");
        if (denialReasonOut) {
            *denialReasonOut = QStringLiteral("Неизвестный или неразрешённый канал запуска: '%1'.").arg(channel);
        }
        return false;
    }
    if (paused && requiresReauthOnResume) {
        if (denialCodeOut) *denialCodeOut = QStringLiteral("run_reauth_required");
        if (denialReasonOut) {
            *denialReasonOut = QStringLiteral(
                "Запуск '%1' был приостановлен; для продолжения требуется повторная проверка полномочий.")
                .arg(runId);
        }
        return false;
    }
    if (isCancelled()) {
        if (denialCodeOut) *denialCodeOut = QStringLiteral("run_cancelled");
        if (denialReasonOut) {
            *denialReasonOut = QStringLiteral("Запуск '%1' отменён токеном выполнения.").arg(runId);
        }
        return false;
    }
    if (isExpired(nowUtcMs)) {
        if (denialCodeOut) *denialCodeOut = QStringLiteral("run_timeout_exceeded");
        if (denialReasonOut) {
            *denialReasonOut = QStringLiteral("Превышен допустимый лимит времени выполнения (%1 мс) для запуска '%2'.")
                                   .arg(timeoutMs).arg(runId);
        }
        return false;
    }
    return true;
}

void AiRunContext::cancel()
{
    if (cancelToken) {
        cancelToken->store(true, std::memory_order_release);
    }
}

bool AiRunContext::isCancelled() const
{
    return (cancelToken && cancelToken->load(std::memory_order_acquire)) || AiToolCancellation::isCancelled();
}

bool AiRunContext::isExpired(qint64 nowUtcMs) const
{
    if (timeoutMs <= 0 || createdAtUtcMs <= 0) {
        return false;
    }
    const qint64 now = (nowUtcMs > 0) ? nowUtcMs : QDateTime::currentMSecsSinceEpoch();
    return (now - createdAtUtcMs) > timeoutMs;
}

void AiRunContext::markPaused(bool requireReauth)
{
    paused = true;
    requiresReauthOnResume = requireReauth;
}

bool AiRunContext::reauthorizeForResume(const AiToolExecutionContext &freshPolicy,
                                        const QString &freshPolicySnapshotId,
                                        QString *denialReasonOut)
{
    if (!isKnownChannel(channel)) {
        if (denialReasonOut) *denialReasonOut = QStringLiteral("Неизвестный канал запуска '%1'.").arg(channel);
        return false;
    }
    if (cancelToken && cancelToken->load(std::memory_order_acquire)) {
        if (denialReasonOut) *denialReasonOut = QStringLiteral("Невозможно возобновить отменённый запуск '%1'.").arg(runId);
        return false;
    }
    if (isExpired()) {
        if (denialReasonOut) *denialReasonOut = QStringLiteral("Истёк срок действия запуска '%1'.").arg(runId);
        return false;
    }

    AiToolExecutionContext merged = accessContext.intersectWith(freshPolicy);
    if (AiPrivacyShield::isLocalPilotProfile() || runtimeProfile == AiRuntimeProfile::LocalPilot) {
        merged = merged.intersectWith(AiToolExecutionContext::makeLocalPilot(
            channel, freshPolicy.allowLocalExport, freshPolicy.allowScheduleRead));
    }
    merged.channel = channel;
    merged.enforceChannelAllowlist = true;
    accessContext = merged;

    if (!freshPolicySnapshotId.trimmed().isEmpty()) {
        policySnapshotId = freshPolicySnapshotId.trimmed();
    } else {
        policySnapshotId = QStringLiteral("reauth_%1").arg(AiToolAccessPolicy::accessModeName(accessContext.mode));
    }
    paused = false;
    requiresReauthOnResume = false;
    return true;
}

QJsonObject AiRunContext::toJson() const
{
    return QJsonObject{
        {QStringLiteral("run_id"), runId},
        {QStringLiteral("host_id"), hostId},
        {QStringLiteral("project_id"), projectId},
        {QStringLiteral("user_id"), userId},
        {QStringLiteral("channel"), channel},
        {QStringLiteral("access_mode"), AiToolAccessPolicy::accessModeName(accessContext.mode)},
        {QStringLiteral("runtime_profile"),
         runtimeProfile == AiRuntimeProfile::LocalPilot ? QStringLiteral("local_pilot") : QStringLiteral("standard")},
        {QStringLiteral("policy_snapshot_id"), policySnapshotId},
        {QStringLiteral("profile_snapshot_id"), profileSnapshotId},
        {QStringLiteral("timeout_ms"), timeoutMs},
        {QStringLiteral("created_at_utc_ms"), createdAtUtcMs},
        {QStringLiteral("paused"), paused},
        {QStringLiteral("requires_reauth_on_resume"), requiresReauthOnResume},
        {QStringLiteral("cancelled"), isCancelled()}
    };
}

AiScopedRunContext::AiScopedRunContext(const AiRunContext &ctx)
    : mPrevCtx(t_currentRunContext)
    , mCancelScope(ctx.cancelToken ? ctx.cancelToken.get() : nullptr)
{
    t_currentRunContext = &ctx;
}

AiScopedRunContext::~AiScopedRunContext()
{
    t_currentRunContext = mPrevCtx;
}

const AiRunContext *AiScopedRunContext::current()
{
    return t_currentRunContext;
}
