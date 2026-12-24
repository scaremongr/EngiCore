#ifndef AITOOLCANCELLATION_H
#define AITOOLCANCELLATION_H

#include "AiCore_global.h"

#include <QString>
#include <atomic>
#include <functional>

class QByteArray;
class QProcess;
class QSemaphore;

enum class AiProcWaitResult {
    Finished,
    TimedOut,
    Cancelled
};

struct AICORE_EXPORT AiStreamingProcessOptions {
    int timeoutMs = 120000;
    int idlePromptTimeoutMs = 20000; // 0 = disabled; kills cleanly if output stops on an interactive prompt
    int idleSilentTimeoutMs = 0;     // 0 = disabled; hard silence timeout even without a matched prompt
    bool closeStdinImmediately = true;
    bool autoDecodeConsoleText = true;
    QString progressPrefix;
    std::function<void(const QString &line)> onLine;
};

struct AICORE_EXPORT AiStreamingProcessResult {
    AiProcWaitResult waitResult = AiProcWaitResult::Finished;
    bool promptStalled = false;
    QString lastPromptLine;
    QString lastMeaningfulLine;
    QString stdoutText;
    QString stderrText;
    int exitCode = -1;
    qint64 durationMs = 0;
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

/// Thread-local RAII hook allowing long-running worker tools (e.g., AutoCAD Core Console)
/// to stream live human-readable status lines back to the UI without coupling to QtWidgets.
class AICORE_EXPORT AiToolProgressScope
{
public:
    explicit AiToolProgressScope(std::function<void(const QString &statusText)> callback);
    ~AiToolProgressScope();

    AiToolProgressScope(const AiToolProgressScope &) = delete;
    AiToolProgressScope &operator=(const AiToolProgressScope &) = delete;

private:
    std::function<void(const QString &statusText)> mPrev;
};

namespace AiToolCancellation
{
    AICORE_EXPORT bool isCancelled();
    AICORE_EXPORT std::atomic_bool *currentFlag();
    AICORE_EXPORT void reportProgress(const QString &statusText);

    /// Decodes raw process stdout/stderr handling UTF-16LE BOM, UTF-16BE BOM, UTF-8 BOM,
    /// BOM-less UTF-16LE (used by Windows accoreconsole.exe!), valid UTF-8, and local 8-bit fallback.
    AICORE_EXPORT QString decodeConsoleOutput(const QByteArray &raw);

    /// Returns true if a console line looks like an interactive prompt waiting for user/stdin input
    /// (AutoCAD EN/RU prompts such as "Specify ...:", "Enter ...:", "Укажите ...:", "[Yes/No]").
    AICORE_EXPORT bool looksLikeInteractiveConsolePrompt(const QString &line);

    /// Runs an already-started QProcess while closing stdin (optional), continuously draining
    /// stdout/stderr (preventing 4 KB pipe deadlocks), emitting throttled live progress updates,
    /// honoring cancellation, and detecting interactive prompt hangs.
    AICORE_EXPORT AiStreamingProcessResult runStreamingProcess(QProcess &proc,
                                                               const AiStreamingProcessOptions &opts);

    AICORE_EXPORT AiProcWaitResult waitForProcess(QProcess &proc, int timeoutMs);
    AICORE_EXPORT AiProcWaitResult waitForSemaphore(QSemaphore &sem, int timeoutMs);
}

#endif // AITOOLCANCELLATION_H
