#ifndef AIPARALLELREADSCHEDULER_H
#define AIPARALLELREADSCHEDULER_H

#include "AiCore_global.h"
#include "runtime/AiRunContext.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>

enum class AiExecutionLane {
    GeneralRead = 0,
    HostThread,
    CadQueue
};

/// Work item scheduled in deterministic plan order with lane and write-target constraints (AG08).
struct AICORE_EXPORT AiScheduledTaskSpec {
    int planIndex = 0;
    QString taskId;
    QString targetKey;
    bool isWrite = false;
    AiExecutionLane lane = AiExecutionLane::GeneralRead;
    std::function<QJsonObject(const AiRunContext &runCtx)> workFn;
};

/// Result of a scheduled task, always assembled back in ascending `planIndex` order (AG08).
struct AICORE_EXPORT AiScheduledTaskResult {
    int planIndex = 0;
    QString taskId;
    QString targetKey;
    bool isWrite = false;
    AiExecutionLane lane = AiExecutionLane::GeneralRead;
    bool ok = false;
    bool cancelled = false;
    QJsonObject payload;
    QString error;
    quintptr workerThreadId = 0;
    qint64 durationMs = 0;

    QJsonObject toJson() const;
};

/// Concurrency bounds for parallel read execution and CAD/host/writer serialization (AG08).
struct AICORE_EXPORT AiParallelScheduleConfig {
    int maxConcurrency = 4;     // Clamped >= 1; 1 runs strictly sequentially
    int maxCadConcurrency = 1;  // Bounds concurrent CAD queue jobs
    bool serializeWritesPerTarget = true;
};

/// Executes independent read-only snapshot inspections concurrently within bounds while
/// serializing host-thread tasks, CAD queue limits, per-target writers, and cancellation (AG08).
/// Results are always reassembled strictly in `planIndex` order.
class AICORE_EXPORT AiParallelReadScheduler
{
public:
    QList<AiScheduledTaskResult> executePlan(const QList<AiScheduledTaskSpec> &tasks,
                                             const AiParallelScheduleConfig &config,
                                             const AiRunContext &runCtx) const;
};

#endif // AIPARALLELREADSCHEDULER_H
