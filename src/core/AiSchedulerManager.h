#ifndef AISCHEDULERMANAGER_H
#define AISCHEDULERMANAGER_H

#include "AiCronSchedule.h"
#include "AiCore_global.h"

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>

class QTimer;
struct AiRunCheckpoint;
struct AiRunContext;

/// Persistent cron & one-shot scheduler daemon + agent tool executor for VProject AI.
/// Lives in AiModule for the entire lifetime of VProject (even while AiChatDockWidget is closed),
/// evaluates schedules on a lightweight QTimer, persists state atomically to JSON, and emits
/// taskTriggered() when a schedule fires so the UI presentation layer can open the chat and execute it.
class AICORE_EXPORT AiSchedulerManager : public QObject
{
    Q_OBJECT
public:
    explicit AiSchedulerManager(QObject *parent = nullptr,
                                const QString &customStoragePath = QString());
    ~AiSchedulerManager() override;

    static QString defaultStoragePath();
    QString storagePath() const { return mStoragePath; }
    /// Why the saved tasks were not loaded, or an empty string. The damaged file is kept as a copy.
    QString loadError() const { return mLoadError; }

    void start(int pollIntervalMs = 5000);
    void stop();
    bool isRunning() const;

    bool load();
    bool save() const;

    // --- Schedule CRUD ---
    QList<AiScheduledTask> tasks() const { return mTasks; }
    int totalTaskCount() const { return mTasks.size(); }
    int activeTaskCount() const;
    bool findTask(const QString &id, AiScheduledTask &out) const;
    bool nextUpcomingTask(AiScheduledTask &taskOut,
                          QDateTime &whenOut,
                          const QDateTime &now = QDateTime::currentDateTime()) const;

    bool addTask(AiScheduledTask task, QString *errOut = nullptr, QString *createdIdOut = nullptr);
    bool updateTask(const AiScheduledTask &task, QString *errOut = nullptr);
    bool setTaskEnabled(const QString &id, bool enabled, QString *errOut = nullptr);
    bool removeTask(const QString &id, QString *errOut = nullptr);

    /// Manually trigger an existing schedule right now (e.g. from UI "Запустить сейчас" or agent `run_now`).
    bool triggerTaskNow(const QString &id, QString *errOut = nullptr);

    /// Runtime lifecycle callbacks invoked by AiChatDockWidget / AiChatSessionPane.
    bool isTaskCurrentlyRunning(const QString &id) const { return mRunningTaskIds.contains(id); }
    void markTaskRunBoundSession(const QString &id, const QString &sessionId);
    void markTaskRunFinished(const QString &id,
                             const QString &sessionId,
                             bool ok,
                             const QString &previewOrError = QString());

    /// Evaluates due schedules at `now`. Returns number of tasks triggered.
    /// Public for deterministic unit testing without real wall-clock waits.
    int evaluateAt(const QDateTime &now);
    void setLastCheckTime(const QDateTime &dt) { mLastCheckTime = dt; }
    QDateTime lastCheckTime() const { return mLastCheckTime; }

    /// Agent tool handler for `manage_schedule`.
    /// Returns { "ok": true, "result": ... } or { "ok": false, "error": "..." }.
    QJsonObject executeTool(const QJsonObject &args);

    static QString generateTaskId();

    /// Persistent RunCheckpointStore integration (APP03 / AG06)
    QString checkpointStorageDir() const { return mCheckpointDir; }
    void setCheckpointStorageDir(const QString &dirPath);
    bool saveRunCheckpoint(const AiRunCheckpoint &checkpoint, QString *errOut = nullptr);
    bool loadRunCheckpoint(const QString &runId,
                           AiRunCheckpoint &out,
                           bool *readOnlyUnknownOut = nullptr,
                           QString *errOut = nullptr) const;
    QList<AiRunCheckpoint> listWaitingCheckpoints() const;
    QList<AiRunCheckpoint> listAllCheckpoints() const;
    bool resumeWaitingCheckpoint(const QString &runId,
                                 const AiRunContext &reauthorizedCtx,
                                 AiRunCheckpoint *resumedOut = nullptr,
                                 QString *errOut = nullptr);

signals:
    void schedulesChanged();
    void taskTriggered(const AiScheduledTask &task);
    void taskRunCompleted(const AiScheduledTask &task, bool ok, const QString &previewOrError);
    void checkpointsChanged();
    void checkpointResumeRequested(const QString &runId, const QString &sessionId);

private slots:
    void onPollTimeout();

private:
    int indexOfTask(const QString &id) const;
    int resolveTaskIndexFromArgs(const QJsonObject &args, QString *errOut) const;
    bool validateTask(AiScheduledTask &task, const QDateTime &now, QString *errOut) const;
    QJsonObject taskToToolJson(const AiScheduledTask &task, const QDateTime &now) const;
    void fireTaskInternal(int idx, const QDateTime &fireTime, bool manualTrigger);
    /// False while the saved tasks cannot be read and have no copy: nothing may be saved over them.
    bool savedTasksAvailable();

    QString mStoragePath;
    QString mLoadError;
    bool mKeepStoredFile = false;
    QString mCheckpointDir;
    QList<AiScheduledTask> mTasks;
    QSet<QString> mRunningTaskIds;
    QTimer *mTimer = nullptr;
    QDateTime mLastCheckTime;
};

#endif // AISCHEDULERMANAGER_H
