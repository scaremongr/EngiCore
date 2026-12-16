#ifndef AITOOLCANCELLATION_H
#define AITOOLCANCELLATION_H

#include "AiLib_global.h"

#include <atomic>

class QProcess;
class QSemaphore;

enum class AiProcWaitResult {
    Finished,
    TimedOut,
    Cancelled
};

class AILIB_EXPIMP AiToolCancelScope
{
public:
    explicit AiToolCancelScope(std::atomic_bool *flag);
    ~AiToolCancelScope();

    AiToolCancelScope(const AiToolCancelScope &) = delete;
    AiToolCancelScope &operator=(const AiToolCancelScope &) = delete;

private:
    std::atomic_bool *mPrev = nullptr;
};

namespace AiToolCancellation
{
    AILIB_EXPIMP bool isCancelled();
    AILIB_EXPIMP AiProcWaitResult waitForProcess(QProcess &proc, int timeoutMs);
    AILIB_EXPIMP AiProcWaitResult waitForSemaphore(QSemaphore &sem, int timeoutMs);
}

#endif // AITOOLCANCELLATION_H
