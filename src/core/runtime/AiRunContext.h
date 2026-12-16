#ifndef AIRUNCONTEXT_H
#define AIRUNCONTEXT_H

#include "AiCore_global.h"
#include "AiPrivacyShield.h"
#include "AiToolAccessPolicy.h"
#include "AiToolCancellation.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <memory>

/// Trusted execution envelope carrying run identity, channel, snapshots of
/// policy/profile, deadline, pause/re-auth gate, and thread-safe cancellation (F03).
/// Pure value/handle struct with zero QObject dependencies — safe across worker threads.
struct AICORE_EXPORT AiRunContext {
    QString runId;          // Informational ID ONLY — never grants capabilities by itself
    QString hostId;
    QString projectId;
    QString userId;
    QString channel = QStringLiteral("programmatic");

    AiToolExecutionContext accessContext = AiToolExecutionContext::makeTrustedProgrammatic();
    AiRuntimeProfile runtimeProfile = AiRuntimeProfile::Standard;
    QString policySnapshotId;
    QString profileSnapshotId;

    qint64 timeoutMs = 0;        // <= 0 means no explicit deadline
    qint64 createdAtUtcMs = 0;   // UTC epoch milliseconds

    std::shared_ptr<std::atomic_bool> cancelToken;
    bool paused = false;
    bool requiresReauthOnResume = false;

    static const QStringList &knownChannels();
    static bool isKnownChannel(const QString &channel);

    static AiRunContext create(const QString &channel,
                               const AiToolExecutionContext &accessCtx,
                               const QString &hostId = QString(),
                               const QString &projectId = QString(),
                               const QString &userId = QString(),
                               qint64 timeoutMs = 0);

    bool validate(QString *denialCodeOut = nullptr,
                  QString *denialReasonOut = nullptr,
                  qint64 nowUtcMs = 0) const;

    void cancel();
    bool isCancelled() const;
    bool isExpired(qint64 nowUtcMs = 0) const;

    void markPaused(bool requireReauth = true);
    bool reauthorizeForResume(const AiToolExecutionContext &freshPolicy,
                              const QString &freshPolicySnapshotId = QString(),
                              QString *denialReasonOut = nullptr);

    QJsonObject toJson() const;
};

/// RAII thread-local binder attaching AiRunContext and its AiToolCancelScope
/// to the current execution thread (including worker threads).
class AICORE_EXPORT AiScopedRunContext
{
public:
    explicit AiScopedRunContext(const AiRunContext &ctx);
    ~AiScopedRunContext();

    AiScopedRunContext(const AiScopedRunContext &) = delete;
    AiScopedRunContext &operator=(const AiScopedRunContext &) = delete;

    static const AiRunContext *current();

private:
    const AiRunContext *mPrevCtx = nullptr;
    AiToolCancelScope mCancelScope;
};

#endif // AIRUNCONTEXT_H
