#include "AiToolCancellation.h"

#include <QElapsedTimer>
#include <QProcess>
#include <QSemaphore>

namespace {
thread_local std::atomic_bool *t_cancelFlag = nullptr;
}

AiToolCancelScope::AiToolCancelScope(std::atomic_bool *flag)
    : mPrev(t_cancelFlag)
{
    t_cancelFlag = flag;
}

AiToolCancelScope::~AiToolCancelScope()
{
    t_cancelFlag = mPrev;
}

namespace AiToolCancellation {

bool isCancelled()
{
    return t_cancelFlag && t_cancelFlag->load(std::memory_order_relaxed);
}

std::atomic_bool *currentFlag()
{
    return t_cancelFlag;
}

AiProcWaitResult waitForProcess(QProcess &proc, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();

    while (proc.state() != QProcess::NotRunning) {
        if (isCancelled()) {
            proc.kill();
            proc.waitForFinished(1500);
            return AiProcWaitResult::Cancelled;
        }
        const qint64 elapsed = timer.elapsed();
        if (timeoutMs >= 0 && elapsed >= timeoutMs) {
            proc.kill();
            proc.waitForFinished(2000);
            return AiProcWaitResult::TimedOut;
        }
        const int slice = (timeoutMs >= 0)
            ? static_cast<int>(qMin<qint64>(100, timeoutMs - elapsed))
            : 100;
        if (proc.waitForFinished(qMax(10, slice))) {
            return AiProcWaitResult::Finished;
        }
    }
    return isCancelled() ? AiProcWaitResult::Cancelled : AiProcWaitResult::Finished;
}

AiProcWaitResult waitForSemaphore(QSemaphore &sem, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();

    while (true) {
        if (isCancelled()) {
            return AiProcWaitResult::Cancelled;
        }
        const qint64 elapsed = timer.elapsed();
        if (timeoutMs >= 0 && elapsed >= timeoutMs) {
            return AiProcWaitResult::TimedOut;
        }
        const int slice = (timeoutMs >= 0)
            ? static_cast<int>(qMin<qint64>(100, timeoutMs - elapsed))
            : 100;
        if (sem.tryAcquire(1, qMax(10, slice))) {
            return AiProcWaitResult::Finished;
        }
    }
}

} // namespace AiToolCancellation
