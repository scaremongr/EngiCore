#include "AiSchedulerManager.h"
#include "AiFileBoundaryPolicy.h"
#include "AiPrivacyShield.h"
#include "AiToolAccessPolicy.h"
#include "AiHostBridge.h"
#include "runtime/AiRunCheckpointStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <algorithm>

namespace {

constexpr int kMaxCatchUpSecs = 300; // 5-minute window to survive brief UI stalls without firing stale offline runs

QJsonObject makeOk(const QJsonValue &res)
{
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), res}};
}

QJsonObject makeErr(const QString &msg)
{
    return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), msg}};
}

QDateTime parseFlexibleDateTime(const QString &raw)
{
    const QString s = raw.trimmed();
    if (s.isEmpty()) return {};

    QDateTime dt = QDateTime::fromString(s, Qt::ISODate);
    if (dt.isValid()) return dt;

    static const QStringList kFormats = {
        QStringLiteral("yyyy-MM-dd HH:mm:ss"),
        QStringLiteral("yyyy-MM-dd HH:mm"),
        QStringLiteral("dd.MM.yyyy HH:mm:ss"),
        QStringLiteral("dd.MM.yyyy HH:mm"),
        QStringLiteral("dd/MM/yyyy HH:mm")
    };
    for (const QString &fmt : kFormats) {
        dt = QDateTime::fromString(s, fmt);
        if (dt.isValid()) return dt;
    }
    return {};
}

QString deriveDefaultTitle(const QString &prompt)
{
    QString line = prompt.trimmed().section(QLatin1Char('\n'), 0, 0).simplified();
    if (line.size() > 64) {
        line = line.left(61).trimmed() + QStringLiteral("…");
    }
    return line.isEmpty() ? QStringLiteral("Запланированная задача ИИ") : line;
}

} // namespace

AiSchedulerManager::AiSchedulerManager(QObject *parent, const QString &customStoragePath)
    : QObject(parent)
    , mStoragePath(customStoragePath.trimmed().isEmpty() ? defaultStoragePath() : customStoragePath.trimmed())
{
    mCheckpointDir = QFileInfo(mStoragePath).absolutePath() + QStringLiteral("/checkpoints");
    mTimer = new QTimer(this);
    connect(mTimer, &QTimer::timeout, this, &AiSchedulerManager::onPollTimeout);
    load();
}

AiSchedulerManager::~AiSchedulerManager()
{
    stop();
}

QString AiSchedulerManager::defaultStoragePath()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) {
        base = QDir::homePath() + QStringLiteral("/.") + AiHostRegistry::host()->appIdentity().tempSubdir;
    }
    const QString dirPath = base + QStringLiteral("/AiSchedules");
    QDir().mkpath(dirPath);
    return dirPath + QStringLiteral("/schedules.json");
}

QString AiSchedulerManager::generateTaskId()
{
    return QStringLiteral("sch_")
           + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_"))
           + QUuid::createUuid().toString(QUuid::Id128).left(6);
}

void AiSchedulerManager::start(int pollIntervalMs)
{
    if (AiPrivacyShield::isLocalPilotProfile() || !AiPrivacyShield::config().allowScheduledTasks) {
        stop();
        AiPrivacyShield::recordPolicyBlock(QStringLiteral("scheduler"));
        return;
    }
    // Initialize baseline to now so we never retroactively trigger schedules from while VProject was closed.
    if (!mLastCheckTime.isValid()) {
        mLastCheckTime = QDateTime::currentDateTime();
    }
    mTimer->start(qBound(1000, pollIntervalMs, 60000));
}

void AiSchedulerManager::stop()
{
    if (mTimer && mTimer->isActive()) {
        mTimer->stop();
    }
}

bool AiSchedulerManager::isRunning() const
{
    return mTimer && mTimer->isActive();
}

bool AiSchedulerManager::load()
{
    mTasks.clear();
    mRunningTaskIds.clear();

    mLoadError.clear();
    QJsonDocument doc;
    if (!AiFileBoundaryPolicy::readStateJson(mStoragePath, doc, &mLoadError, &mKeepStoredFile)) {
        qWarning("%s", qPrintable(mLoadError));
        return false;
    }
    if (doc.isNull()) {
        return true;
    }

    const QJsonArray arr = doc.object().value(QStringLiteral("schedules")).toArray();
    bool recoveredInterrupted = false;
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) continue;
        AiScheduledTask t = AiScheduledTask::fromJson(v.toObject());
        if (t.id.isEmpty()) t.id = generateTaskId();
        // Recover cleanly if VProject exited unexpectedly while a scheduled run was active
        if (t.lastStatus == QLatin1String("running")) {
            t.lastStatus = QStringLiteral("interrupted");
            recoveredInterrupted = true;
        }
        mTasks.append(t);
    }

    if (recoveredInterrupted) {
        save();
    }
    return true;
}

bool AiSchedulerManager::savedTasksAvailable()
{
    if (!mKeepStoredFile) return true;
    load();
    if (mKeepStoredFile) return false;
    emit schedulesChanged();
    return true;
}

bool AiSchedulerManager::save() const
{
    if (mKeepStoredFile) return false;
    const QFileInfo fi(mStoragePath);
    QDir().mkpath(fi.absolutePath());

    QJsonArray arr;
    for (const AiScheduledTask &t : mTasks) {
        arr.append(t.toJson());
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("saved_at"), QDateTime::currentDateTime().toString(Qt::ISODate));
    root.insert(QStringLiteral("schedules"), arr);

    QSaveFile sf(mStoragePath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const QByteArray data = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (sf.write(data) != data.size()) {
        sf.cancelWriting();
        return false;
    }
    return AiFileBoundaryPolicy::commitChecked(sf);
}

int AiSchedulerManager::activeTaskCount() const
{
    int cnt = 0;
    for (const AiScheduledTask &t : mTasks) {
        if (t.enabled) ++cnt;
    }
    return cnt;
}

int AiSchedulerManager::indexOfTask(const QString &id) const
{
    const QString key = id.trimmed();
    for (int i = 0; i < mTasks.size(); ++i) {
        if (mTasks[i].id == key) return i;
    }
    return -1;
}

bool AiSchedulerManager::findTask(const QString &id, AiScheduledTask &out) const
{
    const int idx = indexOfTask(id);
    if (idx < 0) return false;
    out = mTasks[idx];
    return true;
}

bool AiSchedulerManager::nextUpcomingTask(AiScheduledTask &taskOut,
                                          QDateTime &whenOut,
                                          const QDateTime &now) const
{
    bool found = false;
    QDateTime bestWhen;
    int bestIdx = -1;
    for (int i = 0; i < mTasks.size(); ++i) {
        if (!mTasks[i].enabled) continue;
        const QDateTime nxt = mTasks[i].nextRunAt(now);
        if (!nxt.isValid()) continue;
        if (!found || nxt < bestWhen) {
            found = true;
            bestWhen = nxt;
            bestIdx = i;
        }
    }
    if (found && bestIdx >= 0) {
        taskOut = mTasks[bestIdx];
        whenOut = bestWhen;
    }
    return found;
}

bool AiSchedulerManager::validateTask(AiScheduledTask &task, const QDateTime &now, QString *errOut) const
{
    task.prompt = task.prompt.trimmed();
    if (task.prompt.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан текст задания (prompt), который агент должен выполнить по расписанию.");
        return false;
    }
    task.title = task.title.trimmed();
    if (task.title.isEmpty()) {
        task.title = deriveDefaultTitle(task.prompt);
    }

    if (task.isOneShot) {
        if (!task.runAt.isValid()) {
            if (errOut) *errOut = QStringLiteral("Для однократного расписания укажите корректные дату и время run_at (например, «2026-12-14 12:00»).");
            return false;
        }
        if (task.enabled && task.runAt <= now.addSecs(-5)) {
            if (errOut) {
                *errOut = QStringLiteral("Указанное время однократного запуска (%1) уже в прошлом (сейчас %2).")
                              .arg(task.runAt.toString(QStringLiteral("dd.MM.yyyy HH:mm")),
                                   now.toString(QStringLiteral("dd.MM.yyyy HH:mm")));
            }
            return false;
        }
        task.cronExpr.clear();
    } else {
        QString cronErr;
        const AiCronExpression parsed = AiCronExpression::parse(task.cronExpr, &cronErr);
        if (!parsed.isValid()) {
            if (errOut) *errOut = cronErr;
            return false;
        }
        if (!parsed.nextOccurrenceAfter(now).isValid()) {
            if (errOut) {
                *errOut = QStringLiteral("Cron-выражение «%1» никогда не сработает (например, 31 февраля). Проверьте день и месяц.")
                              .arg(task.cronExpr);
            }
            return false;
        }
        task.cronExpr = parsed.normalized();
        task.runAt = QDateTime();
    }
    return true;
}

bool AiSchedulerManager::addTask(AiScheduledTask task, QString *errOut, QString *createdIdOut)
{
    const QDateTime now = QDateTime::currentDateTime();
    if (!validateTask(task, now, errOut)) {
        return false;
    }
    if (!savedTasksAvailable()) {
        if (errOut) *errOut = QStringLiteral("Задача не добавлена, чтобы не потерять сохранённые. %1").arg(mLoadError);
        return false;
    }
    if (task.id.trimmed().isEmpty() || indexOfTask(task.id) >= 0) {
        task.id = generateTaskId();
    }
    if (!task.createdAt.isValid()) task.createdAt = now;
    task.updatedAt = now;
    if (task.lastStatus.isEmpty()) task.lastStatus = QStringLiteral("idle");

    mTasks.append(task);
    save();
    if (createdIdOut) *createdIdOut = task.id;
    emit schedulesChanged();
    return true;
}

bool AiSchedulerManager::updateTask(const AiScheduledTask &updated, QString *errOut)
{
    const int idx = indexOfTask(updated.id);
    if (idx < 0) {
        if (errOut) *errOut = QStringLiteral("Расписание с ID «%1» не найдено.").arg(updated.id);
        return false;
    }
    AiScheduledTask next = updated;
    const QDateTime now = QDateTime::currentDateTime();
    if (!validateTask(next, now, errOut)) {
        return false;
    }
    next.createdAt = mTasks[idx].createdAt.isValid() ? mTasks[idx].createdAt : now;
    next.updatedAt = now;
    // If schedule timing changed, clear lastRunMinuteKey so an updated schedule for the next minute can fire cleanly.
    if (next.cronExpr != mTasks[idx].cronExpr || next.runAt != mTasks[idx].runAt || next.isOneShot != mTasks[idx].isOneShot) {
        next.lastRunMinuteKey.clear();
    }
    mTasks[idx] = next;
    save();
    emit schedulesChanged();
    return true;
}

bool AiSchedulerManager::setTaskEnabled(const QString &id, bool enabled, QString *errOut)
{
    const int idx = indexOfTask(id);
    if (idx < 0) {
        if (errOut) *errOut = QStringLiteral("Расписание с ID «%1» не найдено.").arg(id);
        return false;
    }
    if (enabled && mTasks[idx].isOneShot && mTasks[idx].runAt.isValid() && mTasks[idx].runAt <= QDateTime::currentDateTime()) {
        if (errOut) {
            *errOut = QStringLiteral("Нельзя снова включить однократное расписание с прошедшим временем (%1). Измените время запуска.")
                          .arg(mTasks[idx].runAt.toString(QStringLiteral("dd.MM.yyyy HH:mm")));
        }
        return false;
    }
    if (mTasks[idx].enabled == enabled) return true;
    mTasks[idx].enabled = enabled;
    mTasks[idx].updatedAt = QDateTime::currentDateTime();
    save();
    emit schedulesChanged();
    return true;
}

bool AiSchedulerManager::removeTask(const QString &id, QString *errOut)
{
    const int idx = indexOfTask(id);
    if (idx < 0) {
        if (errOut) *errOut = QStringLiteral("Расписание с ID «%1» не найдено.").arg(id);
        return false;
    }
    mRunningTaskIds.remove(mTasks[idx].id);
    mTasks.removeAt(idx);
    save();
    emit schedulesChanged();
    return true;
}

bool AiSchedulerManager::triggerTaskNow(const QString &id, QString *errOut)
{
    if (AiPrivacyShield::isLocalPilotProfile()) {
        AiPrivacyShield::recordPolicyBlock(QStringLiteral("scheduler"));
        if (errOut) {
            *errOut = QStringLiteral("Запуск расписаний отключён в принудительном локальном профиле (LocalPilot).");
        }
        return false;
    }
    const int idx = indexOfTask(id);
    if (idx < 0) {
        if (errOut) *errOut = QStringLiteral("Расписание с ID «%1» не найдено.").arg(id);
        return false;
    }
    if (mRunningTaskIds.contains(mTasks[idx].id)) {
        if (errOut) *errOut = QStringLiteral("Расписание «%1» уже выполняется прямо сейчас.").arg(mTasks[idx].title);
        return false;
    }
    fireTaskInternal(idx, QDateTime::currentDateTime(), /*manualTrigger=*/true);
    return true;
}

void AiSchedulerManager::markTaskRunBoundSession(const QString &id, const QString &sessionId)
{
    const int idx = indexOfTask(id);
    if (idx < 0 || sessionId.trimmed().isEmpty()) return;
    if (mTasks[idx].lastSessionId == sessionId.trimmed()) return;
    mTasks[idx].lastSessionId = sessionId.trimmed();
    save();
    emit schedulesChanged();
}

void AiSchedulerManager::markTaskRunFinished(const QString &id,
                                             const QString &sessionId,
                                             bool ok,
                                             const QString &previewOrError)
{
    const int idx = indexOfTask(id);
    mRunningTaskIds.remove(id.trimmed());
    if (idx < 0) return;

    AiScheduledTask &t = mTasks[idx];
    if (!sessionId.trimmed().isEmpty()) {
        t.lastSessionId = sessionId.trimmed();
    }
    t.lastStatus = ok ? QStringLiteral("ok") : QStringLiteral("error");
    if (ok) {
        t.lastError.clear();
        t.lastPreview = previewOrError.trimmed().left(320);
    } else {
        t.lastError = previewOrError.trimmed().left(320);
    }
    t.updatedAt = QDateTime::currentDateTime();
    save();

    const AiScheduledTask snapshot = t;
    emit schedulesChanged();
    emit taskRunCompleted(snapshot, ok, previewOrError);
}

void AiSchedulerManager::onPollTimeout()
{
    evaluateAt(QDateTime::currentDateTime());
}

void AiSchedulerManager::fireTaskInternal(int idx, const QDateTime &fireTime, bool manualTrigger)
{
    if (AiPrivacyShield::isLocalPilotProfile()) {
        AiPrivacyShield::recordPolicyBlock(QStringLiteral("scheduler"));
        return;
    }
    if (idx < 0 || idx >= mTasks.size()) return;
    AiScheduledTask &t = mTasks[idx];
    t.lastRunAt = fireTime;
    if (!manualTrigger) {
        t.lastRunMinuteKey = AiScheduledTask::minuteKeyFor(fireTime);
        if (t.isOneShot) {
            t.enabled = false;
        }
    }
    t.lastStatus = QStringLiteral("running");
    t.lastError.clear();
    t.runCount += 1;
    t.updatedAt = fireTime;
    mRunningTaskIds.insert(t.id);

    const AiScheduledTask snapshot = t;
    save();
    emit schedulesChanged();
    emit taskTriggered(snapshot);
}

int AiSchedulerManager::evaluateAt(const QDateTime &now)
{
    if (AiPrivacyShield::isLocalPilotProfile()) {
        return 0;
    }
    if (!now.isValid() || !savedTasksAvailable()) return 0;

    if (!mLastCheckTime.isValid() || now < mLastCheckTime) {
        mLastCheckTime = now;
        return 0;
    }

    const QDateTime lookbackLimit = now.addSecs(-kMaxCatchUpSecs);
    const QDateTime windowStart = (mLastCheckTime > lookbackLimit) ? mLastCheckTime : lookbackLimit;

    // Collect candidate indices first so signal handlers modifying mTasks cannot invalidate iteration.
    QList<QPair<QString, QDateTime>> toFire;

    for (const AiScheduledTask &t : mTasks) {
        if (!t.enabled) continue;
        if (mRunningTaskIds.contains(t.id)) continue;

        if (t.isOneShot) {
            if (t.runAt.isValid() && t.runAt > windowStart && t.runAt <= now) {
                const QString mKey = AiScheduledTask::minuteKeyFor(t.runAt);
                if (t.lastRunMinuteKey != mKey) {
                    toFire.append({t.id, t.runAt});
                }
            }
            continue;
        }

        const AiCronExpression parsed = AiCronExpression::parse(t.cronExpr);
        if (!parsed.isValid()) continue;

        // Guard against firing a minute boundary that already passed before this schedule was created
        // (while still allowing deterministic tests using synthetic past timestamps where now < createdAt).
        const QDateTime effectiveStart =
            (t.createdAt.isValid() && t.createdAt <= now && t.createdAt > windowStart)
                ? t.createdAt
                : windowStart;

        // Check every whole minute boundary strictly after effectiveStart and <= now.
        QDateTime minuteCursor(effectiveStart.date(), QTime(effectiveStart.time().hour(), effectiveStart.time().minute(), 0));
        if (minuteCursor <= effectiveStart) {
            minuteCursor = minuteCursor.addSecs(60);
        }
        QDateTime matchedMinute;
        while (minuteCursor <= now) {
            if (parsed.matches(minuteCursor)) {
                const QString mKey = AiScheduledTask::minuteKeyFor(minuteCursor);
                if (t.lastRunMinuteKey != mKey) {
                    matchedMinute = minuteCursor;
                    break;
                }
            }
            minuteCursor = minuteCursor.addSecs(60);
        }
        if (matchedMinute.isValid()) {
            toFire.append({t.id, matchedMinute});
        }
    }

    mLastCheckTime = now;

    int fired = 0;
    for (const auto &entry : toFire) {
        const int idx = indexOfTask(entry.first);
        if (idx >= 0 && mTasks[idx].enabled && !mRunningTaskIds.contains(mTasks[idx].id)) {
            fireTaskInternal(idx, entry.second, /*manualTrigger=*/false);
            ++fired;
        }
    }
    return fired;
}

int AiSchedulerManager::resolveTaskIndexFromArgs(const QJsonObject &args, QString *errOut) const
{
    QString id = args.value(QStringLiteral("schedule_id")).toString().trimmed();
    if (id.isEmpty()) id = args.value(QStringLiteral("id")).toString().trimmed();
    if (!id.isEmpty()) {
        const int idx = indexOfTask(id);
        if (idx >= 0) return idx;
        if (errOut) {
            QStringList available;
            for (const auto &t : mTasks) {
                available << QStringLiteral("%1 («%2»)").arg(t.id, t.title);
            }
            *errOut = available.isEmpty()
                ? QStringLiteral("Расписание с ID «%1» не найдено (список расписаний пуст).").arg(id)
                : QStringLiteral("Расписание с ID «%1» не найдено. Существующие: %2.").arg(id, available.join(QStringLiteral("; ")));
        }
        return -1;
    }

    const QString titleQuery = args.value(QStringLiteral("title")).toString().trimmed();
    if (!titleQuery.isEmpty()) {
        QList<int> matches;
        for (int i = 0; i < mTasks.size(); ++i) {
            if (mTasks[i].title.contains(titleQuery, Qt::CaseInsensitive)) {
                matches.append(i);
            }
        }
        if (matches.size() == 1) return matches.first();
        if (matches.size() > 1) {
            if (errOut) {
                QStringList amb;
                for (int idx : matches) amb << QStringLiteral("%1 («%2»)").arg(mTasks[idx].id, mTasks[idx].title);
                *errOut = QStringLiteral("Найдено несколько расписаний по названию «%1»: %2. Уточните schedule_id.")
                              .arg(titleQuery, amb.join(QStringLiteral("; ")));
            }
            return -1;
        }
    }

    if (errOut) {
        *errOut = QStringLiteral("Укажите schedule_id (вызовите manage_schedule с action=\"list\", чтобы узнать список ID).");
    }
    return -1;
}

QJsonObject AiSchedulerManager::taskToToolJson(const AiScheduledTask &t, const QDateTime &now) const
{
    QJsonObject o;
    o.insert(QStringLiteral("schedule_id"), t.id);
    o.insert(QStringLiteral("title"), t.title);
    o.insert(QStringLiteral("prompt"), t.prompt);
    o.insert(QStringLiteral("type"), t.isOneShot ? QStringLiteral("one_shot") : QStringLiteral("cron"));
    if (!t.isOneShot) o.insert(QStringLiteral("cron"), t.cronExpr);
    if (t.isOneShot && t.runAt.isValid()) o.insert(QStringLiteral("run_at"), t.runAt.toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    o.insert(QStringLiteral("human_schedule"), t.humanSchedule());
    o.insert(QStringLiteral("project_id"), t.projectId);
    o.insert(QStringLiteral("enabled"), t.enabled);
    o.insert(QStringLiteral("session_mode"), AiScheduledTask::sessionModeToString(t.sessionMode));
    o.insert(QStringLiteral("reveal_mode"), AiScheduledTask::revealModeToString(t.revealMode));
    const QDateTime nxt = t.nextRunAt(now);
    if (nxt.isValid()) {
        o.insert(QStringLiteral("next_run"), nxt.toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    }
    o.insert(QStringLiteral("human_next_run"), t.humanNextRun(now));
    if (t.lastRunAt.isValid()) {
        o.insert(QStringLiteral("last_run_at"), t.lastRunAt.toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    }
    o.insert(QStringLiteral("last_status"), t.lastStatus);
    if (!t.lastSessionId.isEmpty()) o.insert(QStringLiteral("last_session_id"), t.lastSessionId);
    if (!t.lastError.isEmpty()) o.insert(QStringLiteral("last_error"), t.lastError);
    o.insert(QStringLiteral("run_count"), t.runCount);
    return o;
}

QJsonObject AiSchedulerManager::executeTool(const QJsonObject &args)
{
    const QDateTime now = QDateTime::currentDateTime();
    bool validAction = false;
    bool implicitEnableSet = false;
    bool implicitEnableVal = true;
    const QString action = AiToolAccessPolicy::normalizeScheduleAction(
        args.value(QStringLiteral("action")).toString(),
        &validAction,
        &implicitEnableSet,
        &implicitEnableVal);
    if (!validAction) {
        return makeErr(QStringLiteral("Неизвестное действие «%1». Используйте: create, list, update, delete, run_now.").arg(action));
    }

    if (action == QLatin1String("list")) {
        QJsonArray arr;
        for (const AiScheduledTask &t : mTasks) {
            arr.append(taskToToolJson(t, now));
        }
        return makeOk(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("list")},
            {QStringLiteral("current_local_time"), now.toString(QStringLiteral("yyyy-MM-dd HH:mm"))},
            {QStringLiteral("total_count"), mTasks.size()},
            {QStringLiteral("active_count"), activeTaskCount()},
            {QStringLiteral("waiting_checkpoints_count"), listWaitingCheckpoints().size()},
            {QStringLiteral("schedules"), arr}
        });
    }

    if (action == QLatin1String("list_checkpoints")) {
        const QList<AiRunCheckpoint> all = listAllCheckpoints();
        const QList<AiRunCheckpoint> waiting = listWaitingCheckpoints();
        QJsonArray arr;
        for (const AiRunCheckpoint &cp : all) {
            arr.append(QJsonObject{
                {QStringLiteral("run_id"), cp.runId},
                {QStringLiteral("session_id"), cp.sessionId},
                {QStringLiteral("channel"), cp.channel},
                {QStringLiteral("scheduled_task_id"), cp.scheduledTaskId},
                {QStringLiteral("state"), AiAgentRunner::stateToString(cp.state)},
                {QStringLiteral("state_version"), static_cast<qint64>(cp.stateVersion)},
                {QStringLiteral("step_count"), cp.stepCount},
                {QStringLiteral("pending_question"), cp.pendingQuestion},
                {QStringLiteral("read_only_unknown_version"), cp.readOnlyUnknownVersion},
                {QStringLiteral("checkpoint_version"), cp.checkpointVersion}
            });
        }
        return makeOk(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("list_checkpoints")},
            {QStringLiteral("count"), all.size()},
            {QStringLiteral("waiting_count"), waiting.size()},
            {QStringLiteral("checkpoints"), arr}
        });
    }

    if (action == QLatin1String("create")) {
        AiScheduledTask t;
        t.title = args.value(QStringLiteral("title")).toString().trimmed();
        t.prompt = args.value(QStringLiteral("prompt")).toString().trimmed();
        t.projectId = args.value(QStringLiteral("project_id")).toInt(0);
        t.enabled = args.value(QStringLiteral("enabled")).toBool(true);
        t.sessionMode = AiScheduledTask::sessionModeFromString(args.value(QStringLiteral("session_mode")).toString());
        t.revealMode = AiScheduledTask::revealModeFromString(args.value(QStringLiteral("reveal_mode")).toString());

        const QString cronStr = args.value(QStringLiteral("cron")).toString().trimmed();
        const QString runAtStr = args.value(QStringLiteral("run_at")).toString().trimmed();
        const int delayMinutes = args.value(QStringLiteral("delay_minutes")).toInt(0);

        if (delayMinutes > 0) {
            t.isOneShot = true;
            QDateTime target = now.addSecs(static_cast<qint64>(delayMinutes) * 60);
            t.runAt = QDateTime(target.date(), QTime(target.time().hour(), target.time().minute(), 0));
            if (t.runAt <= now) t.runAt = t.runAt.addSecs(60);
        } else if (!runAtStr.isEmpty()) {
            t.isOneShot = true;
            t.runAt = parseFlexibleDateTime(runAtStr);
            if (!t.runAt.isValid()) {
                return makeErr(QStringLiteral("Не удалось распознать дату/время run_at=«%1». Используйте формат «YYYY-MM-DD HH:MM» (например «%2»).")
                                   .arg(runAtStr, now.addSecs(3600).toString(QStringLiteral("yyyy-MM-dd HH:mm"))));
            }
        } else if (!cronStr.isEmpty()) {
            t.isOneShot = false;
            t.cronExpr = cronStr;
        } else {
            return makeErr(QStringLiteral("Укажите расписание: либо 5-польный cron (например «0 12 * * *» для ежедневного запуска в 12:00), либо run_at («YYYY-MM-DD HH:MM»), либо delay_minutes (целое число минут)."));
        }

        QString err;
        QString createdId;
        if (!addTask(t, &err, &createdId)) {
            return makeErr(err);
        }

        AiScheduledTask saved;
        findTask(createdId, saved);
        return makeOk(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("create")},
            {QStringLiteral("current_local_time"), now.toString(QStringLiteral("yyyy-MM-dd HH:mm"))},
            {QStringLiteral("active_count"), activeTaskCount()},
            {QStringLiteral("schedule"), taskToToolJson(saved, now)},
            {QStringLiteral("note"), QStringLiteral("Расписание создано и отображается в интерфейсе окна ИИ-Инженера (кнопка «⏰»)%1 В назначенное время чат откроется автоматически.")
                .arg(AiHostRegistry::host()->isHostReady()
                    ? QStringLiteral(" и в строке состояния %1.").arg(AiHostRegistry::identity().storageLabelGen)
                    : QStringLiteral("."))}
        });
    }

    if (action == QLatin1String("update")) {
        QString err;
        const int idx = resolveTaskIndexFromArgs(args, &err);
        if (idx < 0) return makeErr(err);

        AiScheduledTask t = mTasks[idx];
        if (args.contains(QStringLiteral("title"))) t.title = args.value(QStringLiteral("title")).toString().trimmed();
        if (args.contains(QStringLiteral("prompt"))) t.prompt = args.value(QStringLiteral("prompt")).toString().trimmed();
        if (args.contains(QStringLiteral("project_id"))) t.projectId = args.value(QStringLiteral("project_id")).toInt(0);
        if (args.contains(QStringLiteral("enabled"))) {
            t.enabled = args.value(QStringLiteral("enabled")).toBool(true);
        } else if (implicitEnableSet) {
            t.enabled = implicitEnableVal;
        }
        if (args.contains(QStringLiteral("session_mode"))) {
            t.sessionMode = AiScheduledTask::sessionModeFromString(args.value(QStringLiteral("session_mode")).toString());
        }
        if (args.contains(QStringLiteral("reveal_mode"))) {
            t.revealMode = AiScheduledTask::revealModeFromString(args.value(QStringLiteral("reveal_mode")).toString());
        }
        if (args.contains(QStringLiteral("delay_minutes")) && args.value(QStringLiteral("delay_minutes")).toInt(0) > 0) {
            t.isOneShot = true;
            QDateTime target = now.addSecs(static_cast<qint64>(args.value(QStringLiteral("delay_minutes")).toInt()) * 60);
            t.runAt = QDateTime(target.date(), QTime(target.time().hour(), target.time().minute(), 0));
            if (t.runAt <= now) t.runAt = t.runAt.addSecs(60);
            t.cronExpr.clear();
        } else if (args.contains(QStringLiteral("run_at")) && !args.value(QStringLiteral("run_at")).toString().trimmed().isEmpty()) {
            t.isOneShot = true;
            t.runAt = parseFlexibleDateTime(args.value(QStringLiteral("run_at")).toString());
            if (!t.runAt.isValid()) {
                return makeErr(QStringLiteral("Некорректный формат run_at. Используйте «YYYY-MM-DD HH:MM»."));
            }
            t.cronExpr.clear();
        } else if (args.contains(QStringLiteral("cron")) && !args.value(QStringLiteral("cron")).toString().trimmed().isEmpty()) {
            t.isOneShot = false;
            t.cronExpr = args.value(QStringLiteral("cron")).toString().trimmed();
            t.runAt = QDateTime();
        }

        if (!updateTask(t, &err)) {
            return makeErr(err);
        }

        AiScheduledTask saved;
        findTask(t.id, saved);
        return makeOk(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("update")},
            {QStringLiteral("current_local_time"), now.toString(QStringLiteral("yyyy-MM-dd HH:mm"))},
            {QStringLiteral("active_count"), activeTaskCount()},
            {QStringLiteral("schedule"), taskToToolJson(saved, now)}
        });
    }

    if (action == QLatin1String("delete")) {
        QString err;
        const int idx = resolveTaskIndexFromArgs(args, &err);
        if (idx < 0) return makeErr(err);
        const AiScheduledTask removed = mTasks[idx];
        if (!removeTask(removed.id, &err)) {
            return makeErr(err);
        }
        return makeOk(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("delete")},
            {QStringLiteral("deleted_id"), removed.id},
            {QStringLiteral("deleted_title"), removed.title},
            {QStringLiteral("active_count"), activeTaskCount()}
        });
    }

    if (action == QLatin1String("run_now")) {
        QString err;
        const int idx = resolveTaskIndexFromArgs(args, &err);
        if (idx < 0) return makeErr(err);
        const QString tid = mTasks[idx].id;
        if (!triggerTaskNow(tid, &err)) {
            return makeErr(err);
        }
        AiScheduledTask running;
        findTask(tid, running);
        return makeOk(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("run_now")},
            {QStringLiteral("triggered_id"), tid},
            {QStringLiteral("schedule"), taskToToolJson(running, now)}
        });
    }

    return makeErr(QStringLiteral("Неизвестное действие «%1». Используйте: create, list, list_checkpoints, update, delete, run_now.").arg(action));
}

void AiSchedulerManager::setCheckpointStorageDir(const QString &dirPath)
{
    mCheckpointDir = dirPath.trimmed().isEmpty()
        ? (QFileInfo(mStoragePath).absolutePath() + QStringLiteral("/checkpoints"))
        : dirPath.trimmed();
    emit checkpointsChanged();
}

bool AiSchedulerManager::saveRunCheckpoint(const AiRunCheckpoint &checkpoint, QString *errOut)
{
    AiRunCheckpointStore store(mCheckpointDir);
    if (!store.saveCheckpointAtomic(checkpoint, errOut)) {
        return false;
    }
    emit checkpointsChanged();
    return true;
}

bool AiSchedulerManager::loadRunCheckpoint(const QString &runId,
                                           AiRunCheckpoint &out,
                                           bool *readOnlyUnknownOut,
                                           QString *errOut) const
{
    AiRunCheckpointStore store(mCheckpointDir);
    return store.loadCheckpoint(runId, out, readOnlyUnknownOut, errOut);
}

QList<AiRunCheckpoint> AiSchedulerManager::listWaitingCheckpoints() const
{
    AiRunCheckpointStore store(mCheckpointDir);
    return store.listWaitingCheckpoints();
}

QList<AiRunCheckpoint> AiSchedulerManager::listAllCheckpoints() const
{
    AiRunCheckpointStore store(mCheckpointDir);
    return store.listAllCheckpoints();
}

bool AiSchedulerManager::resumeWaitingCheckpoint(const QString &runId,
                                                 const AiRunContext &reauthorizedCtx,
                                                 AiRunCheckpoint *resumedOut,
                                                 QString *errOut)
{
    AiRunCheckpoint cp;
    bool readOnlyUnknown = false;
    if (!loadRunCheckpoint(runId, cp, &readOnlyUnknown, errOut)) {
        return false;
    }
    if (readOnlyUnknown || cp.readOnlyUnknownVersion) {
        if (errOut) {
            *errOut = QStringLiteral("Контрольная точка %1 версии v%2 доступна только для чтения (несовместимая будущая схема).")
                          .arg(cp.runId)
                          .arg(cp.checkpointVersion);
        }
        return false;
    }
    if (cp.state != AiAgentRunState::WaitingInput && cp.state != AiAgentRunState::WaitingApproval) {
        if (errOut) {
            *errOut = QStringLiteral("Запуск %1 находится в состоянии %2 и не ожидает возобновления.")
                          .arg(cp.runId, AiAgentRunner::stateToString(cp.state));
        }
        return false;
    }
    QString code;
    QString reason;
    if (!reauthorizedCtx.validate(&code, &reason)) {
        if (errOut) {
            *errOut = reason.isEmpty()
                ? QStringLiteral("Повторная авторизация контекста не пройдена (%1).").arg(code)
                : reason;
        }
        return false;
    }
    if (resumedOut) {
        *resumedOut = cp;
    }
    emit checkpointResumeRequested(cp.runId, cp.sessionId);
    return true;
}
