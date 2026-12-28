#include "AiRuntimeTelemetry.h"
#include "AiHostBridge.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>

#include <chrono>

namespace {

constexpr int kMaxRingEvents = 256;
constexpr qint64 kMaxLogFileBytes = 2 * 1024 * 1024; // 2 MB per rotated file

QMutex &telemetryMutex()
{
    static QMutex m;
    return m;
}

QElapsedTimer &watchdogClock()
{
    static QElapsedTimer clk;
    return clk;
}

QString sanitizeShortSummary(const QString &s, int maxLen = 280)
{
    QString out = s.simplified();
    if (out.size() > maxLen) out = out.left(maxLen - 1) + QStringLiteral("…");
    return out;
}

} // namespace

AiRuntimeTelemetry &AiRuntimeTelemetry::instance()
{
    static AiRuntimeTelemetry inst;
    return inst;
}

AiRuntimeTelemetry::~AiRuntimeTelemetry()
{
    stopGuiWatchdog();
}

void AiRuntimeTelemetry::setLogFilePath(const QString &path)
{
    QMutexLocker lk(&telemetryMutex());
    mCustomLogPath = path.trimmed();
}

QString AiRuntimeTelemetry::resolveLogPathLocked() const
{
    if (!mCustomLogPath.isEmpty()) return mCustomLogPath;
    const QString env = qEnvironmentVariable("AICORE_TELEMETRY_PATH").trimmed();
    if (!env.isEmpty()) return env;

    QString baseDir;
    if (AiHostRegistry::host()) {
        baseDir = AiHostRegistry::host()->baseDataDir().trimmed();
    }
    if (baseDir.isEmpty()) {
        baseDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    }
    if (baseDir.isEmpty()) {
        baseDir = QDir::tempPath();
    }
    return QDir(baseDir).filePath(QStringLiteral("diagnostics/ai_flight_recorder.jsonl"));
}

QString AiRuntimeTelemetry::logFilePath() const
{
    QMutexLocker lk(&telemetryMutex());
    return resolveLogPathLocked();
}

void AiRuntimeTelemetry::startGuiWatchdog(int beatIntervalMs, int stallThresholdMs)
{
    if (!QCoreApplication::instance()) return;
    if (QThread::currentThread() != QCoreApplication::instance()->thread()) return;
    if (mWatchdogRunning.exchange(true)) return;

    mStallThresholdMs.store(qBound(100, stallThresholdMs, 30000), std::memory_order_relaxed);
    mMaxObservedStallMs.store(0, std::memory_order_relaxed);
    watchdogClock().restart();
    mLastBeatMs.store(0, std::memory_order_relaxed);

    mBeatTimer = new QTimer(QCoreApplication::instance());
    mBeatTimer->setInterval(qBound(15, beatIntervalMs, 250));
    QObject::connect(mBeatTimer, &QTimer::timeout, mBeatTimer, [this]() {
        mLastBeatMs.store(watchdogClock().elapsed(), std::memory_order_relaxed);
    });
    mBeatTimer->start();

    mWatchdogThread = std::thread([this]() {
        bool inStallEpisode = false;
        qint64 episodePeakMs = 0;
        QString episodeOp;
        QString episodeSession;
        qint64 lastBeatObserved = 0;

        while (mWatchdogRunning.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            if (!mWatchdogRunning.load(std::memory_order_relaxed)) break;

            const qint64 now = watchdogClock().elapsed();
            const qint64 beat = mLastBeatMs.load(std::memory_order_relaxed);
            const qint64 stall = now - beat;
            const int thresh = mStallThresholdMs.load(std::memory_order_relaxed);

            qint64 prevMax = mMaxObservedStallMs.load(std::memory_order_relaxed);
            while (stall > prevMax && !mMaxObservedStallMs.compare_exchange_weak(prevMax, stall)) {}

            if (stall >= thresh) {
                if (!inStallEpisode) {
                    inStallEpisode = true;
                    episodePeakMs = stall;
                    lastBeatObserved = beat;
                    QMutexLocker lk(&telemetryMutex());
                    episodeOp = mActiveGuiOp;
                    episodeSession = mActiveSessionId;
                } else {
                    if (stall > episodePeakMs) episodePeakMs = stall;
                    if (episodeOp.isEmpty()) {
                        QMutexLocker lk(&telemetryMutex());
                        if (!mActiveGuiOp.isEmpty()) episodeOp = mActiveGuiOp;
                        if (episodeSession.isEmpty()) episodeSession = mActiveSessionId;
                    }
                }
            } else if (inStallEpisode && beat != lastBeatObserved) {
                // GUI thread recovered — flush ONE consolidated event for the stall episode
                recordGuiStall(episodePeakMs, episodeOp, episodeSession);
                inStallEpisode = false;
                episodePeakMs = 0;
                episodeOp.clear();
                episodeSession.clear();
            }
        }
        if (inStallEpisode && episodePeakMs >= mStallThresholdMs.load(std::memory_order_relaxed)) {
            recordGuiStall(episodePeakMs, episodeOp, episodeSession);
        }
    });
}

void AiRuntimeTelemetry::stopGuiWatchdog()
{
    if (!mWatchdogRunning.exchange(false)) return;
    if (mWatchdogThread.joinable()) {
        mWatchdogThread.join();
    }
    if (mBeatTimer) {
        if (QCoreApplication::instance() &&
            QThread::currentThread() == mBeatTimer->thread()) {
            mBeatTimer->stop();
            delete mBeatTimer;
        }
        mBeatTimer = nullptr;
    }
}

void AiRuntimeTelemetry::setActiveGuiOperation(const QString &opTag, const QString &sessionId)
{
    QMutexLocker lk(&telemetryMutex());
    mActiveGuiOp = opTag.trimmed();
    if (!sessionId.trimmed().isEmpty()) {
        mActiveSessionId = sessionId.trimmed();
    }
}

void AiRuntimeTelemetry::clearActiveGuiOperation(const QString &expectedOpTag)
{
    QMutexLocker lk(&telemetryMutex());
    if (expectedOpTag.isEmpty() || mActiveGuiOp == expectedOpTag.trimmed()) {
        mActiveGuiOp.clear();
    }
}

void AiRuntimeTelemetry::appendJsonLineLocked(const QJsonObject &ev)
{
    const QString path = resolveLogPathLocked();
    if (path.isEmpty()) return;

    const QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());

    if (fi.exists() && fi.size() >= kMaxLogFileBytes) {
        const QString rot2 = path + QStringLiteral(".2");
        const QString rot1 = path + QStringLiteral(".1");
        QFile::remove(rot2);
        if (QFileInfo::exists(rot1)) QFile::rename(rot1, rot2);
        QFile::rename(path, rot1);
    }

    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        f.write(QJsonDocument(ev).toJson(QJsonDocument::Compact));
        f.write("\n");
        f.close();
    }
}

void AiRuntimeTelemetry::recordEvent(const QString &kind, const QJsonObject &fields)
{
    QJsonObject ev = fields;
    ev.insert(QStringLiteral("ts"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    ev.insert(QStringLiteral("kind"), kind);
    const bool isGui = QCoreApplication::instance() &&
                       (QThread::currentThread() == QCoreApplication::instance()->thread());
    if (!ev.contains(QStringLiteral("on_gui_thread"))) {
        ev.insert(QStringLiteral("on_gui_thread"), isGui);
    }

    QMutexLocker lk(&telemetryMutex());
    mRingBuffer.append(ev);
    while (mRingBuffer.size() > kMaxRingEvents) {
        mRingBuffer.removeFirst();
    }
    appendJsonLineLocked(ev);
}

void AiRuntimeTelemetry::recordGuiStall(qint64 stallMs, const QString &activeOp, const QString &sessionId)
{
    QJsonObject o{
        {QStringLiteral("stall_ms"), stallMs},
        {QStringLiteral("active_operation"), activeOp.isEmpty() ? QStringLiteral("unknown") : activeOp},
        {QStringLiteral("on_gui_thread"), true}
    };
    if (!sessionId.isEmpty()) o.insert(QStringLiteral("session_id"), sessionId);
    qWarning().noquote() << QStringLiteral("[AiTelemetry] GUI_STALL %1ms op=%2")
                                .arg(stallMs).arg(o.value(QStringLiteral("active_operation")).toString());
    recordEvent(QStringLiteral("gui_stall"), o);
}

void AiRuntimeTelemetry::recordToolExecution(const QString &toolName,
                                             qint64 durationMs,
                                             bool ok,
                                             bool ranOnGuiThread,
                                             bool isHeavyTool,
                                             const QString &errorCode,
                                             const QString &errorSummary,
                                             const QString &sessionId)
{
    QJsonObject base{
        {QStringLiteral("tool"), toolName},
        {QStringLiteral("duration_ms"), durationMs},
        {QStringLiteral("ok"), ok},
        {QStringLiteral("on_gui_thread"), ranOnGuiThread},
        {QStringLiteral("is_heavy_tool"), isHeavyTool}
    };
    if (!sessionId.isEmpty()) base.insert(QStringLiteral("session_id"), sessionId);
    if (!errorCode.isEmpty()) base.insert(QStringLiteral("error_code"), errorCode);
    if (!errorSummary.isEmpty()) base.insert(QStringLiteral("error"), sanitizeShortSummary(errorSummary));

    if (ranOnGuiThread && (isHeavyTool || durationMs >= 350)) {
        qWarning().noquote() << QStringLiteral("[AiTelemetry] GUI_THREAD_HEAVY_TOOL tool=%1 dur=%2ms")
                                    .arg(toolName).arg(durationMs);
        recordEvent(QStringLiteral("gui_thread_heavy_tool"), base);
    }
    if (!ok) {
        recordEvent(QStringLiteral("tool_error"), base);
    } else if (durationMs >= 15000) {
        recordEvent(QStringLiteral("tool_slow"), base);
    }
}

void AiRuntimeTelemetry::recordChatError(const QString &provider,
                                         const QString &model,
                                         const QString &errorCode,
                                         const QString &errorSummary,
                                         const QString &sessionId)
{
    QJsonObject o{
        {QStringLiteral("provider"), provider},
        {QStringLiteral("model"), model},
        {QStringLiteral("error_code"), errorCode},
        {QStringLiteral("error"), sanitizeShortSummary(errorSummary)}
    };
    if (!sessionId.isEmpty()) o.insert(QStringLiteral("session_id"), sessionId);
    recordEvent(QStringLiteral("chat_error"), o);
}

void AiRuntimeTelemetry::recordDeliverableAnomaly(const QString &sessionId, const QString &details)
{
    QJsonObject o{
        {QStringLiteral("details"), sanitizeShortSummary(details, 400)}
    };
    if (!sessionId.isEmpty()) o.insert(QStringLiteral("session_id"), sessionId);
    recordEvent(QStringLiteral("deliverable_anomaly"), o);
}

void AiRuntimeTelemetry::recordAuditWriteError(const QString &errorSummary)
{
    recordEvent(QStringLiteral("audit_write_error"), QJsonObject{
        {QStringLiteral("error"), sanitizeShortSummary(errorSummary, 320)}
    });
}

void AiRuntimeTelemetry::recordEnterprisePolicyStatus(bool loaded, int corporateProfilesCount, const QString &note)
{
    QJsonObject o{
        {QStringLiteral("loaded"), loaded},
        {QStringLiteral("corporate_profiles_count"), corporateProfilesCount}
    };
    if (!note.isEmpty()) o.insert(QStringLiteral("note"), sanitizeShortSummary(note));
    recordEvent(QStringLiteral("enterprise_policy_status"), o);
}

QList<QJsonObject> AiRuntimeTelemetry::recentEvents(int maxCount, const QString &kindFilter) const
{
    QMutexLocker lk(&telemetryMutex());
    QList<QJsonObject> out;
    for (int i = mRingBuffer.size() - 1; i >= 0; --i) {
        const auto &ev = mRingBuffer.at(i);
        if (!kindFilter.isEmpty() && ev.value(QStringLiteral("kind")).toString() != kindFilter) {
            continue;
        }
        out.prepend(ev);
        if (maxCount > 0 && out.size() >= maxCount) break;
    }
    return out;
}

int AiRuntimeTelemetry::countEventsByKind(const QString &kind) const
{
    QMutexLocker lk(&telemetryMutex());
    int cnt = 0;
    for (const auto &ev : mRingBuffer) {
        if (ev.value(QStringLiteral("kind")).toString() == kind) ++cnt;
    }
    return cnt;
}

QJsonObject AiRuntimeTelemetry::buildDiagnosticSummary() const
{
    QMutexLocker lk(&telemetryMutex());
    QJsonObject counts;
    for (const auto &ev : mRingBuffer) {
        const QString k = ev.value(QStringLiteral("kind")).toString();
        counts.insert(k, counts.value(k).toInt(0) + 1);
    }
    QJsonArray recentArr;
    const int start = qMax(0, mRingBuffer.size() - 50);
    for (int i = start; i < mRingBuffer.size(); ++i) {
        recentArr.append(mRingBuffer.at(i));
    }
    return QJsonObject{
        {QStringLiteral("generated_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {QStringLiteral("log_path"), resolveLogPathLocked()},
        {QStringLiteral("watchdog_running"), mWatchdogRunning.load(std::memory_order_relaxed)},
        {QStringLiteral("max_gui_stall_ms"), mMaxObservedStallMs.load(std::memory_order_relaxed)},
        {QStringLiteral("total_buffered_events"), mRingBuffer.size()},
        {QStringLiteral("counts_by_kind"), counts},
        {QStringLiteral("recent_events"), recentArr}
    };
}

bool AiRuntimeTelemetry::exportDiagnosticReport(const QString &filePath, QString *errOut) const
{
    const QJsonObject summary = buildDiagnosticSummary();
    QFileInfo fi(filePath);
    QDir().mkpath(fi.absolutePath());
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = f.errorString();
        return false;
    }
    f.write(QJsonDocument(summary).toJson(QJsonDocument::Indented));
    f.close();
    return true;
}

void AiRuntimeTelemetry::clearInMemoryEvents()
{
    QMutexLocker lk(&telemetryMutex());
    mRingBuffer.clear();
    mMaxObservedStallMs.store(0, std::memory_order_relaxed);
}
