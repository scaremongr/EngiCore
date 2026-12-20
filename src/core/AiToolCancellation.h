#ifndef AITOOLCANCELLATION_H
#define AITOOLCANCELLATION_H

#include "AiCore_global.h"

#include <atomic>

class QProcess;
class QSemaphore;

enum class AiProcWaitResult {
    Finished,
    TimedOut,
    Cancelled
};

class AICORE_EXPORT AiToolCancelScope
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
    AICORE_EXPORT bool isCancelled();
    AICORE_EXPORT std::atomic_bool *currentFlag();
    AICORE_EXPORT AiProcWaitResult waitForProcess(QProcess &proc, int timeoutMs);
    AICORE_EXPORT AiProcWaitResult waitForSemaphore(QSemaphore &sem, int timeoutMs);
}

#endif // AITOOLCANCELLATION_H
