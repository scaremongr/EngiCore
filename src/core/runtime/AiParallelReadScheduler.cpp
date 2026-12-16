#include "AiParallelReadScheduler.h"

#include <QElapsedTimer>
#include <QHash>
#include <QMutex>
#include <QThread>
#include <QWaitCondition>
#include <algorithm>
#include <memory>
#include <vector>

QJsonObject AiScheduledTaskResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("plan_index"), planIndex},
        {QStringLiteral("task_id"), taskId},
        {QStringLiteral("target_key"), targetKey},
        {QStringLiteral("is_write"), isWrite},
        {QStringLiteral("ok"), ok},
        {QStringLiteral("cancelled"), cancelled},
        {QStringLiteral("payload"), payload},
        {QStringLiteral("error"), error},
        {QStringLiteral("duration_ms"), durationMs}
    };
}

QList<AiScheduledTaskResult> AiParallelReadScheduler::executePlan(const QList<AiScheduledTaskSpec> &tasks,
                                                                  const AiParallelScheduleConfig &config,
                                                                  const AiRunContext &runCtx) const
{
    if (tasks.isEmpty()) {
        return {};
    }

    QList<AiScheduledTaskSpec> ordered = tasks;
    std::stable_sort(ordered.begin(), ordered.end(), [](const AiScheduledTaskSpec &a, const AiScheduledTaskSpec &b) {
        return a.planIndex < b.planIndex;
    });

    const int maxGlobal = qMax(1, config.maxConcurrency);
    const int maxCad = qMax(1, config.maxCadConcurrency);
    const quintptr hostThreadId = reinterpret_cast<quintptr>(QThread::currentThreadId());

    QList<AiScheduledTaskResult> results;
    results.resize(ordered.size());

    // Sequential mode (`maxConcurrency == 1`) or single-task fast path preserves exact deterministic behavior.
    if (maxGlobal == 1) {
        const AiScopedRunContext scopedRun(runCtx);
        for (int i = 0; i < ordered.size(); ++i) {
            const AiScheduledTaskSpec &spec = ordered.at(i);
            AiScheduledTaskResult r;
            r.planIndex = spec.planIndex;
            r.taskId = spec.taskId;
            r.targetKey = spec.targetKey;
            r.isWrite = spec.isWrite;
            r.lane = spec.lane;
            r.workerThreadId = hostThreadId;

            if (runCtx.isCancelled()) {
                r.cancelled = true;
                r.ok = false;
                r.error = QStringLiteral("Отменено.");
                results[i] = r;
                continue;
            }
            QElapsedTimer et;
            et.start();
            r.payload = spec.workFn ? spec.workFn(runCtx) : QJsonObject{};
            r.durationMs = et.elapsed();
            r.cancelled = r.payload.value(QStringLiteral("cancelled")).toBool(false) || runCtx.isCancelled();
            r.ok = !r.cancelled && r.payload.value(QStringLiteral("ok")).toBool(true);
            r.error = r.payload.value(QStringLiteral("error")).toString();
            results[i] = r;
        }
        return results;
    }

    struct CoordinatorState {
        QMutex mutex;
        QWaitCondition cv;
        int activeWorkers = 0;
        int activeCad = 0;
        QHash<QString, int> activeReaders;
        QHash<QString, bool> activeWriters;
    };
    auto state = std::make_shared<CoordinatorState>();

    auto canStartTask = [&](const AiScheduledTaskSpec &spec) -> bool {
        if (state->activeWorkers >= maxGlobal) return false;
        if (spec.lane == AiExecutionLane::CadQueue && state->activeCad >= maxCad) return false;
        if (config.serializeWritesPerTarget && !spec.targetKey.isEmpty()) {
            if (state->activeWriters.value(spec.targetKey, false)) return false;
            if (spec.isWrite && state->activeReaders.value(spec.targetKey, 0) > 0) return false;
        }
        return true;
    };

    auto acquireResources = [&](const AiScheduledTaskSpec &spec) {
        ++state->activeWorkers;
        if (spec.lane == AiExecutionLane::CadQueue) ++state->activeCad;
        if (config.serializeWritesPerTarget && !spec.targetKey.isEmpty()) {
            if (spec.isWrite) {
                state->activeWriters.insert(spec.targetKey, true);
            } else {
                state->activeReaders[spec.targetKey] += 1;
            }
        }
    };

    auto releaseResources = [state, serializeWrites = config.serializeWritesPerTarget](const AiScheduledTaskSpec &spec) {
        --state->activeWorkers;
        if (spec.lane == AiExecutionLane::CadQueue) --state->activeCad;
        if (serializeWrites && !spec.targetKey.isEmpty()) {
            if (spec.isWrite) {
                state->activeWriters.remove(spec.targetKey);
            } else {
                const int left = state->activeReaders.value(spec.targetKey, 1) - 1;
                if (left <= 0) state->activeReaders.remove(spec.targetKey);
                else state->activeReaders.insert(spec.targetKey, left);
            }
        }
    };

    std::vector<QThread *> workerThreads;
    workerThreads.reserve(ordered.size());

    for (int i = 0; i < ordered.size(); ++i) {
        const AiScheduledTaskSpec &spec = ordered.at(i);

        // HostThread lane runs directly on the caller/host thread once target lock & concurrency slot allow.
        if (spec.lane == AiExecutionLane::HostThread) {
            QMutexLocker lock(&state->mutex);
            while (!runCtx.isCancelled() && !canStartTask(spec)) {
                state->cv.wait(&state->mutex, 10);
            }
            if (runCtx.isCancelled()) {
                AiScheduledTaskResult cr;
                cr.planIndex = spec.planIndex;
                cr.taskId = spec.taskId;
                cr.targetKey = spec.targetKey;
                cr.isWrite = spec.isWrite;
                cr.lane = spec.lane;
                cr.cancelled = true;
                cr.ok = false;
                cr.error = QStringLiteral("Отменено.");
                results[i] = cr;
                continue;
            }
            acquireResources(spec);
            lock.unlock();

            const AiScopedRunContext scopedRun(runCtx);
            AiScheduledTaskResult r;
            r.planIndex = spec.planIndex;
            r.taskId = spec.taskId;
            r.targetKey = spec.targetKey;
            r.isWrite = spec.isWrite;
            r.lane = spec.lane;
            r.workerThreadId = hostThreadId;
            QElapsedTimer et;
            et.start();
            r.payload = spec.workFn ? spec.workFn(runCtx) : QJsonObject{};
            r.durationMs = et.elapsed();
            r.cancelled = r.payload.value(QStringLiteral("cancelled")).toBool(false) || runCtx.isCancelled();
            r.ok = !r.cancelled && r.payload.value(QStringLiteral("ok")).toBool(true);
            r.error = r.payload.value(QStringLiteral("error")).toString();
            results[i] = r;

            lock.relock();
            releaseResources(spec);
            state->cv.wakeAll();
            continue;
        }

        // Wait until slot is available before spawning worker (keeps bounded active concurrency & writer serialization)
        {
            QMutexLocker lock(&state->mutex);
            while (!runCtx.isCancelled() && !canStartTask(spec)) {
                state->cv.wait(&state->mutex, 10);
            }
            if (runCtx.isCancelled()) {
                AiScheduledTaskResult cr;
                cr.planIndex = spec.planIndex;
                cr.taskId = spec.taskId;
                cr.targetKey = spec.targetKey;
                cr.isWrite = spec.isWrite;
                cr.lane = spec.lane;
                cr.cancelled = true;
                cr.ok = false;
                cr.error = QStringLiteral("Отменено.");
                results[i] = cr;
                continue;
            }
            acquireResources(spec);
        }

        QThread *t = QThread::create([&results, &runCtx, i, spec, state, releaseResources]() {
            const AiScopedRunContext scopedRun(runCtx);
            AiScheduledTaskResult r;
            r.planIndex = spec.planIndex;
            r.taskId = spec.taskId;
            r.targetKey = spec.targetKey;
            r.isWrite = spec.isWrite;
            r.lane = spec.lane;
            r.workerThreadId = reinterpret_cast<quintptr>(QThread::currentThreadId());
            if (runCtx.isCancelled()) {
                r.cancelled = true;
                r.ok = false;
                r.error = QStringLiteral("Отменено.");
            } else {
                QElapsedTimer et;
                et.start();
                r.payload = spec.workFn ? spec.workFn(runCtx) : QJsonObject{};
                r.durationMs = et.elapsed();
                r.cancelled = r.payload.value(QStringLiteral("cancelled")).toBool(false) || runCtx.isCancelled();
                r.ok = !r.cancelled && r.payload.value(QStringLiteral("ok")).toBool(true);
                r.error = r.payload.value(QStringLiteral("error")).toString();
            }
            results[i] = r;

            QMutexLocker lock(&state->mutex);
            releaseResources(spec);
            state->cv.wakeAll();
        });
        workerThreads.push_back(t);
        t->start();
    }

    for (QThread *t : workerThreads) {
        t->wait();
        delete t;
    }

    // Defensive sort guarantee: always ascending `planIndex` regardless of worker completion order
    std::stable_sort(results.begin(), results.end(), [](const AiScheduledTaskResult &a, const AiScheduledTaskResult &b) {
        return a.planIndex < b.planIndex;
    });
    return results;
}
