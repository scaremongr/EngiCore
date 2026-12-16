#ifndef AIRUNCHECKPOINTSTORE_H
#define AIRUNCHECKPOINTSTORE_H

#include "AiCore_global.h"
#include "AiSchedulerManager.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiPlanStagingService.h"
#include "runtime/AiRunContext.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <functional>
#include <memory>

/// Versioned, secret-stripped persistent checkpoint of a single AiAgentRunner execution (AG06).
/// Explicitly separates plan, completed tool results, pending wait state, and publish receipts.
struct AICORE_EXPORT AiRunCheckpoint {
    static constexpr int kCurrentCheckpointVersion = 2;

    int checkpointVersion = kCurrentCheckpointVersion;
    QString runId;
    QString sessionId;
    QString channel = QStringLiteral("interactive_chat");
    QString scheduledTaskId;
    QString triggerKey;

    AiAgentRunState state = AiAgentRunState::Created;
    quint64 stateVersion = 0;
    int stepCount = 0;

    // Separated sections
    AiStagedPlanSnapshot planSnapshot;
    QJsonArray completedToolTrace;
    QString pendingChoiceCallId;
    QString pendingQuestion;
    QStringList pendingOptions;
    QHash<QString, QString> receiptsByActionId;

    QJsonArray sanitizedMessages;
    AiWorkingContextDigest workingDigest;
    QStringList decisions;
    QStringList producedArtifacts;
    QString finalAnswer;
    QString lastError;
    QSet<QString> activeGroups;
    qint64 savedAtUtcMs = 0;

    // Read-only fallback payload when loading an unknown future schema version
    bool readOnlyUnknownVersion = false;
    QJsonObject rawUnknownJson;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj,
                         AiRunCheckpoint &out,
                         bool *readOnlyUnknownVersionOut = nullptr,
                         QString *errOut = nullptr);

    /// Migrates a legacy v1 AiSessionStore JSON object to schema v2 without keeping secrets.
    static AiRunCheckpoint migrateLegacySessionV1ToV2(const QJsonObject &v1Json);

    /// Recursively strips hidden reasoning, API keys, passwords, DLP maps, and raw HTTP payloads.
    static QJsonValue stripSensitiveFields(const QJsonValue &val);
};

/// Atomic filesystem store for AiRunCheckpoint (v2) with unknown-version read-only protection (AG06).
class AICORE_EXPORT AiRunCheckpointStore
{
public:
    explicit AiRunCheckpointStore(const QString &storageDir);

    QString storageDir() const { return mStorageDir; }
    QString checkpointFilePath(const QString &runId) const;

    bool saveCheckpointAtomic(const AiRunCheckpoint &checkpoint, QString *errOut = nullptr) const;
    bool loadCheckpoint(const QString &runId,
                        AiRunCheckpoint &out,
                        bool *readOnlyUnknownVersionOut = nullptr,
                        QString *errOut = nullptr) const;
    QList<AiRunCheckpoint> listWaitingCheckpoints() const;
    QList<AiRunCheckpoint> listAllCheckpoints() const;

private:
    QString mStorageDir;
};

/// Headless unified coordinator connecting AiSchedulerManager::taskTriggered to AiAgentRunner (AG06).
/// - Zero modal UI dialogs and zero QtWidgets dependencies.
/// - Deduplicates `(taskId, triggerTimestamp)` so one trigger creates exactly one run.
/// - Saves durable checkpoint BEFORE entering any wait state (`WaitingInput`/`WaitingApproval`),
///   and never marks waiting runs as completed across restarts.
class AICORE_EXPORT AiScheduledRunCoordinator : public QObject
{
    Q_OBJECT
public:
    using RunnerFactoryFn = std::function<std::shared_ptr<AiAgentRunner>(const AiScheduledTask &task,
                                                                         const QString &triggerKey,
                                                                         const AiRunContext &runCtx)>;

    AiScheduledRunCoordinator(AiSchedulerManager *scheduler,
                              AiRunCheckpointStore *checkpointStore,
                              QObject *parent = nullptr);

    void setRunnerFactory(RunnerFactoryFn factory) { mRunnerFactory = std::move(factory); }
    void setToolService(AiAgentService *svc) { mToolService = svc; }
    void setTransport(std::shared_ptr<IAiModelTransport> transport) { mTransport = std::move(transport); }

    /// Manually handle a task trigger (or connected automatically to scheduler->taskTriggered).
    std::shared_ptr<AiAgentRunner> handleTaskTriggered(const AiScheduledTask &task,
                                                       const QString &explicitTriggerKey = QString());

    int createdRunCount() const { return mCreatedRunCount; }
    int modalDialogCount() const { return 0; } // Guaranteed headless: always 0
    std::shared_ptr<AiAgentRunner> runForId(const QString &runId) const { return mRunsById.value(runId); }
    QList<AiRunCheckpoint> reloadWaitingRunsAfterRestart() const;

private:
    AiSchedulerManager *mScheduler = nullptr;
    AiRunCheckpointStore *mCheckpointStore = nullptr;
    AiAgentService *mToolService = nullptr;
    std::shared_ptr<IAiModelTransport> mTransport;
    RunnerFactoryFn mRunnerFactory;

    QSet<QString> mSeenTriggerKeys;
    QHash<QString, std::shared_ptr<AiAgentRunner>> mRunsById;
    int mCreatedRunCount = 0;
};

#endif // AIRUNCHECKPOINTSTORE_H
