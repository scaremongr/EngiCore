#include "AiToolCancellation.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QProcess>
#include <QRegularExpression>
#include <QSemaphore>
#include <QStringConverter>
#include <QStringList>

namespace {
thread_local std::atomic_bool *t_cancelFlag = nullptr;
thread_local std::function<void(const QString &)> t_progressCallback;

QString normalizeConsoleText(QString s)
{
    s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    s.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    s.remove(QLatin1Char('\0'));
    return s;
}

bool isValidStrictUtf8(const QByteArray &raw)
{
    QStringDecoder dec(QStringConverter::Utf8, QStringConverter::Flag::Stateless);
    (void)dec(raw);
    return !dec.hasError();
}

QString extractLastMeaningfulLine(const QString &text)
{
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = lines.size() - 1; i >= 0; --i) {
        const QString trimmed = lines.at(i).trimmed();
        if (!trimmed.isEmpty()) {
            return trimmed.left(240);
        }
    }
    return QString();
}

void killProcessTree(QProcess &proc)
{
#ifdef Q_OS_WIN
    const qint64 pid = proc.processId();
    if (pid > 0) {
        // Kill the entire process tree so wrapper scripts or AutoCAD helper subprocesses
        // never stay alive holding stdout/stderr/log handles open after timeout or cancel.
        QProcess::execute(QStringLiteral("taskkill.exe"),
                          {QStringLiteral("/T"), QStringLiteral("/F"),
                           QStringLiteral("/PID"), QString::number(pid)});
    }
#endif
    if (proc.state() != QProcess::NotRunning) {
        proc.kill();
    }
}
} // namespace

AiToolCancelScope::AiToolCancelScope(std::atomic_bool *flag)
    : mPrev(t_cancelFlag)
{
    t_cancelFlag = flag;
}

AiToolCancelScope::~AiToolCancelScope()
{
    t_cancelFlag = mPrev;
}

AiToolProgressScope::AiToolProgressScope(std::function<void(const QString &statusText)> callback)
    : mPrev(std::move(t_progressCallback))
{
    t_progressCallback = std::move(callback);
}

AiToolProgressScope::~AiToolProgressScope()
{
    t_progressCallback = std::move(mPrev);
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

void reportProgress(const QString &statusText)
{
    if (t_progressCallback && !statusText.trimmed().isEmpty()) {
        t_progressCallback(statusText.trimmed());
    }
}

QString decodeConsoleOutput(const QByteArray &raw)
{
    if (raw.isEmpty()) {
        return QString();
    }

    // 1. Explicit BOM checks
    if (raw.size() >= 2 &&
        static_cast<unsigned char>(raw[0]) == 0xFF &&
        static_cast<unsigned char>(raw[1]) == 0xFE) {
        QStringDecoder dec(QStringConverter::Utf16LE);
        return normalizeConsoleText(dec(raw.mid(2)));
    }
    if (raw.size() >= 2 &&
        static_cast<unsigned char>(raw[0]) == 0xFE &&
        static_cast<unsigned char>(raw[1]) == 0xFF) {
        QStringDecoder dec(QStringConverter::Utf16BE);
        return normalizeConsoleText(dec(raw.mid(2)));
    }
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
        return normalizeConsoleText(QString::fromUtf8(raw.mid(3)));
    }

    // 2. BOM-less UTF-16LE heuristic (standard output format of Windows accoreconsole.exe!)
    //    Check the sample window (up to 4 KB) for NUL bytes on odd indices (ASCII/Latin/digits/punctuation)
    //    or Cyrillic UTF-16LE high bytes (0x04 on odd indices).
    if (raw.size() >= 4) {
        const int sampleBytes = qMin(raw.size() & ~1, 4096);
        int oddZero = 0;
        int oddCyr = 0;
        int evenZero = 0;
        const int pairs = sampleBytes / 2;
        for (int i = 0; i < pairs; ++i) {
            const unsigned char lo = static_cast<unsigned char>(raw[i * 2]);
            const unsigned char hi = static_cast<unsigned char>(raw[i * 2 + 1]);
            if (hi == 0x00) ++oddZero;
            else if (hi == 0x04) ++oddCyr;
            if (lo == 0x00) ++evenZero;
        }
        if (pairs >= 2 && (oddZero + oddCyr) * 4 >= pairs * 3 && evenZero * 4 < pairs) {
            const QByteArray evenBuf = (raw.size() % 2 == 0) ? raw : raw.left(raw.size() - 1);
            QStringDecoder dec(QStringConverter::Utf16LE);
            return normalizeConsoleText(dec(evenBuf));
        }
    }

    // 3. Clean UTF-8 vs Windows/local 8-bit fallback
    if (isValidStrictUtf8(raw)) {
        return normalizeConsoleText(QString::fromUtf8(raw));
    }
    return normalizeConsoleText(QString::fromLocal8Bit(raw));
}

bool looksLikeInteractiveConsolePrompt(const QString &line)
{
    const QString t = line.trimmed();
    if (t.isEmpty() || t.size() > 260) {
        return false;
    }

    // Reject obvious informational timestamp/status lines unless they end with a prompt pattern
    static const QRegularExpression kPromptRe(
        QStringLiteral(
            "("
            "(?:^|\\s)(?:specify|enter|select|pick|choose|input|type|overwrite|replace|save\\s+changes|"
            "proceed|continue|delete|purge|rename|accept|confirm|do\\s+you\\s+want|are\\s+you\\s+sure)\\b[^\\n]{0,160}[:?]\\s*$"
            "|press\\s+(?:enter|return|esc|any\\s+key)"
            "|\\[\\s*(?:yes\\s*/\\s*no|y\\s*/\\s*n|да\\s*/\\s*нет|д\\s*/\\s*н)\\s*\\]"
            "|\\[[^\\]]{2,80}\\]\\s*[:?]\\s*$"
            "|\\b(?:укажите|введите|выберите|задайте|уточните|подтвердите|перезаписать|заменить|"
            "сохранить\\s+изменения|продолжить|удалить|вы\\s+уверены|хотите|"
            "новое\\s+значение|имя\\s+файла|имя\\s+листа|имя\\s+устройства|имя\\s+блока|имя\\s+слоя|"
            "формат|масштаб|точка|угол|высота|радиус|базовая\\s+точка)\\b[^\\n]{0,160}[:?]\\s*$"
            "|нажмите\\s+(?:enter|ввод|esc|любую\\s+клавишу)"
            "|^(?:command|команда|lisp\\s*>|\\(\\s*>\\s*|_[a-z]+\\s*>)\\s*:?\\s*$"
            "|^\\s*(?:_?\\d+>|_\\(>|\\(_>)\\s*$"
            "|\\?\\s*<[^>]{1,60}>\\s*[:?]?\\s*$"
            "|<[^>]{1,60}>\\s*:\\s*$"
            ")"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (kPromptRe.match(t).hasMatch()) {
        return true;
    }
    return false;
}

AiStreamingProcessResult runStreamingProcess(QProcess &proc,
                                             const AiStreamingProcessOptions &opts)
{
    AiStreamingProcessResult out;
    QElapsedTimer totalTimer;
    totalTimer.start();
    QElapsedTimer idleTimer;
    idleTimer.start();
    QElapsedTimer lastProgressEmit;
    lastProgressEmit.start();

    if (opts.closeStdinImmediately) {
        proc.closeWriteChannel();
    }

    QByteArray stdoutRaw;
    QByteArray stderrRaw;
    int seenDecodedChars = 0;

    auto drainPipes = [&]() -> bool {
        const QByteArray chunkOut = proc.readAllStandardOutput();
        const QByteArray chunkErr = proc.readAllStandardError();
        if (chunkOut.isEmpty() && chunkErr.isEmpty()) {
            return false;
        }
        if (!chunkOut.isEmpty()) stdoutRaw.append(chunkOut);
        if (!chunkErr.isEmpty()) stderrRaw.append(chunkErr);
        idleTimer.restart();

        const QString combined = opts.autoDecodeConsoleText
            ? decodeConsoleOutput(!chunkOut.isEmpty() ? stdoutRaw : stderrRaw)
            : normalizeConsoleText(QString::fromLocal8Bit(!chunkOut.isEmpty() ? stdoutRaw : stderrRaw));
        const QString tailLine = extractLastMeaningfulLine(combined);
        if (!tailLine.isEmpty()) {
            out.lastMeaningfulLine = tailLine;
        }
        if (opts.onLine && combined.size() > seenDecodedChars) {
            const QString fresh = combined.mid(seenDecodedChars);
            seenDecodedChars = combined.size();
            const QStringList parts = fresh.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (const QString &ln : parts) {
                const QString tr = ln.trimmed();
                if (!tr.isEmpty()) opts.onLine(tr);
            }
        }
        return true;
    };

    auto emitProgress = [&](bool force) {
        if (!force && lastProgressEmit.elapsed() < 1200) return;
        lastProgressEmit.restart();
        const qint64 secs = totalTimer.elapsed() / 1000;
        const QString prefix = opts.progressPrefix.isEmpty() ? QStringLiteral("Процесс") : opts.progressPrefix;
        QString msg = QStringLiteral("%1 (%2 с)").arg(prefix).arg(secs);
        if (!out.lastMeaningfulLine.isEmpty()) {
            msg += QStringLiteral(" — %1").arg(out.lastMeaningfulLine.left(72));
        }
        reportProgress(msg);
    };

    emitProgress(true);

    while (proc.state() != QProcess::NotRunning) {
        if (isCancelled()) {
            killProcessTree(proc);
            proc.waitForFinished(1500);
            drainPipes();
            out.waitResult = AiProcWaitResult::Cancelled;
            break;
        }

        const bool gotOutput = drainPipes();
        if (gotOutput) {
            emitProgress(false);
        }

        const qint64 elapsed = totalTimer.elapsed();
        if (opts.timeoutMs >= 0 && elapsed >= opts.timeoutMs) {
            killProcessTree(proc);
            proc.waitForFinished(2000);
            drainPipes();
            out.waitResult = AiProcWaitResult::TimedOut;
            break;
        }

        const qint64 idleMs = idleTimer.elapsed();
        if (opts.idlePromptTimeoutMs > 0 && idleMs >= opts.idlePromptTimeoutMs &&
            !out.lastMeaningfulLine.isEmpty() &&
            looksLikeInteractiveConsolePrompt(out.lastMeaningfulLine)) {
            killProcessTree(proc);
            proc.waitForFinished(2000);
            drainPipes();
            out.promptStalled = true;
            out.lastPromptLine = out.lastMeaningfulLine;
            out.waitResult = AiProcWaitResult::TimedOut;
            break;
        }
        if (opts.idleSilentTimeoutMs > 0 && idleMs >= opts.idleSilentTimeoutMs) {
            killProcessTree(proc);
            proc.waitForFinished(2000);
            drainPipes();
            out.waitResult = AiProcWaitResult::TimedOut;
            break;
        }

        if (lastProgressEmit.elapsed() >= 2000) {
            emitProgress(true);
        }

        // Wait briefly for readyRead or exit so we drain pipes continuously without busy-spinning.
        const int slice = (opts.timeoutMs >= 0)
            ? static_cast<int>(qMin<qint64>(80, qMax<qint64>(10, opts.timeoutMs - elapsed)))
            : 80;
        if (!proc.waitForReadyRead(slice)) {
            drainPipes();
            if (proc.state() == QProcess::NotRunning) {
                break;
            }
        }
    }

    drainPipes();
    if (out.waitResult == AiProcWaitResult::Finished && isCancelled()) {
        out.waitResult = AiProcWaitResult::Cancelled;
    }

    out.stdoutText = opts.autoDecodeConsoleText
        ? decodeConsoleOutput(stdoutRaw)
        : normalizeConsoleText(QString::fromLocal8Bit(stdoutRaw));
    out.stderrText = opts.autoDecodeConsoleText
        ? decodeConsoleOutput(stderrRaw)
        : normalizeConsoleText(QString::fromLocal8Bit(stderrRaw));
    if (out.lastMeaningfulLine.isEmpty()) {
        out.lastMeaningfulLine = extractLastMeaningfulLine(out.stdoutText);
        if (out.lastMeaningfulLine.isEmpty()) {
            out.lastMeaningfulLine = extractLastMeaningfulLine(out.stderrText);
        }
    }
    out.exitCode = proc.exitCode();
    out.durationMs = totalTimer.elapsed();
    return out;
}

AiProcWaitResult waitForProcess(QProcess &proc, int timeoutMs)
{
    AiStreamingProcessOptions opts;
    opts.timeoutMs = timeoutMs;
    opts.idlePromptTimeoutMs = 0; // preserve legacy caller behavior
    opts.closeStdinImmediately = false;
    opts.autoDecodeConsoleText = false;
    QElapsedTimer timer;
    timer.start();

    while (proc.state() != QProcess::NotRunning) {
        if (isCancelled()) {
            killProcessTree(proc);
            proc.waitForFinished(1500);
            return AiProcWaitResult::Cancelled;
        }
        const qint64 elapsed = timer.elapsed();
        if (timeoutMs >= 0 && elapsed >= timeoutMs) {
            killProcessTree(proc);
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
