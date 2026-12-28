#ifndef AIRUNTIMETELEMETRY_H
#define AIRUNTIMETELEMETRY_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <atomic>
#include <thread>

class QTimer;

/// Privacy-safe runtime flight recorder & GUI-thread stall watchdog.
/// Records structured JSONL diagnostic events (GUI stalls, heavy tools running on GUI thread,
/// tool/LLM errors, deliverable anomalies, audit/policy failures) to
/// `<appDataDir>/diagnostics/ai_flight_recorder.jsonl` and an in-memory ring buffer.
/// NEVER stores user prompts, document contents, or API keys.
class AICORE_EXPORT AiRuntimeTelemetry
{
public:
    static AiRuntimeTelemetry &instance();

    /// Override output JSONL path (used by automated tests or AICORE_TELEMETRY_PATH).
    void setLogFilePath(const QString &path);
    QString logFilePath() const;

    /// Start/stop lightweight background GUI-thread stall detector (must be called on GUI thread).
    void startGuiWatchdog(int beatIntervalMs = 40, int stallThresholdMs = 400);
    void stopGuiWatchdog();
    bool isGuiWatchdogRunning() const { return mWatchdogRunning.load(std::memory_order_relaxed); }

    /// Annotate what the GUI thread is currently executing so any stall event pinpoints the culprit.
    void setActiveGuiOperation(const QString &opTag, const QString &sessionId = QString());
    void clearActiveGuiOperation(const QString &expectedOpTag = QString());

    /// Core event recording (thread-safe, non-blocking bounded ring buffer + JSONL append).
    void recordEvent(const QString &kind, const QJsonObject &fields = QJsonObject{});

    /// Typed convenience recorders for key failure modes.
    void recordGuiStall(qint64 stallMs, const QString &activeOp, const QString &sessionId = QString());
    void recordToolExecution(const QString &toolName,
                             qint64 durationMs,
                             bool ok,
                             bool ranOnGuiThread,
                             bool isHeavyTool,
                             const QString &errorCode = QString(),
                             const QString &errorSummary = QString(),
                             const QString &sessionId = QString());
    void recordChatError(const QString &provider,
                         const QString &model,
                         const QString &errorCode,
                         const QString &errorSummary,
                         const QString &sessionId = QString());
    void recordDeliverableAnomaly(const QString &sessionId, const QString &details);
    void recordAuditWriteError(const QString &errorSummary);
    void recordEnterprisePolicyStatus(bool loaded, int corporateProfilesCount, const QString &note = QString());

    /// Query & diagnostic export helpers for tests, UI diagnostics, and AI debugging agents.
    QList<QJsonObject> recentEvents(int maxCount = 128, const QString &kindFilter = QString()) const;
    int countEventsByKind(const QString &kind) const;
    qint64 maxObservedGuiStallMs() const { return mMaxObservedStallMs.load(std::memory_order_relaxed); }
    QJsonObject buildDiagnosticSummary() const;
    bool exportDiagnosticReport(const QString &filePath, QString *errOut = nullptr) const;
    void clearInMemoryEvents();

private:
    AiRuntimeTelemetry() = default;
    ~AiRuntimeTelemetry();
    AiRuntimeTelemetry(const AiRuntimeTelemetry &) = delete;
    AiRuntimeTelemetry &operator=(const AiRuntimeTelemetry &) = delete;

    QString resolveLogPathLocked() const;
    void appendJsonLineLocked(const QJsonObject &ev);

    QString mCustomLogPath;
    QList<QJsonObject> mRingBuffer;

    QString mActiveGuiOp;
    QString mActiveSessionId;

    std::atomic<bool> mWatchdogRunning{false};
    std::atomic<qint64> mLastBeatMs{0};
    std::atomic<qint64> mMaxObservedStallMs{0};
    std::atomic<int> mStallThresholdMs{400};
    QTimer *mBeatTimer = nullptr;
    std::thread mWatchdogThread;
};

/// RAII helper to tag the active GUI-thread operation for stall diagnostics.
class AICORE_EXPORT AiScopedGuiOperation
{
public:
    explicit AiScopedGuiOperation(const QString &opTag, const QString &sessionId = QString())
        : mTag(opTag)
    {
        AiRuntimeTelemetry::instance().setActiveGuiOperation(mTag, sessionId);
    }
    ~AiScopedGuiOperation()
    {
        AiRuntimeTelemetry::instance().clearActiveGuiOperation(mTag);
    }

private:
    QString mTag;
};

#endif // AIRUNTIMETELEMETRY_H
