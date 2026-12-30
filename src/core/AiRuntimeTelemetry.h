#ifndef AIRUNTIMETELEMETRY_H
#define AIRUNTIMETELEMETRY_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <atomic>
#include <functional>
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

    /// Cross-repo W7 telemetry SDK contract (optional host sink; zero Qt SQL / Widgets in src/core).
    using AnomalySinkFn = std::function<void(const QJsonObject &anomalyRecord)>;
    using MetricsDeltaSinkFn = std::function<void(const QJsonObject &metricsBatch)>;

    /// Register optional remote telemetry callbacks (returns generation token for safe unregister).
    /// Callbacks are invoked outside internal locks and MUST NOT recursively trigger telemetry.
    quint64 registerTelemetrySink(AnomalySinkFn anomalySink, MetricsDeltaSinkFn metricsSink = {});
    void unregisterTelemetrySink(quint64 token);

    /// Update telemetry context metadata (env, host_kind, build_id, aicore_build_id, dwg_build_id,
    /// app_version, aicore_version, dwg_core_version, qt_version, installation_id, remote_enabled).
    /// Changing context or disabling remote_enabled closes/clears unsent state of the previous context.
    void setTelemetryContext(const QJsonObject &ctx);

    /// Flush closed/eligible anomaly groups and daily metrics deltas to registered sinks.
    /// Set forceCloseWindows=true on session/context end or shutdown to close open 60s windows.
    void flushPendingTelemetry(bool forceCloseWindows = false);

    /// Notify delivery acknowledgement from host: "accepted" | "duplicate" | "rejected" | "failed".
    void notifyTelemetryAck(const QString &eventIdOrBatchId,
                            const QString &status,
                            bool isMetricsBatch = false);

    /// RFC 4122 UUID v4 identity management (strictly separate from logical chat sessionId / runId).
    QString rotateSession(const QString &reason = QString());
    QString beginRunUuid(const QString &logicalRunId = QString());
    void endRunUuid(const QString &logicalRunId = QString());
    QString processUuid() const;
    QString currentSessionUuid() const;
    QString currentRunUuid(const QString &logicalRunId = QString()) const;

    /// Daily metrics v1 delta recording (independent of anomaly deduplication and quotas).
    void recordMetricsDelta(const QString &unit,
                            const QString &outcome,
                            qint64 durationMs = -1,
                            const QJsonObject &dims = QJsonObject{});

    /// Pre-execution admission denial counter (unit='admission', outcome='denied'; never tool_attempt).
    void recordAdmissionDecision(const QString &toolName,
                                 const QString &denialCode,
                                 const QJsonObject &dims = QJsonObject{});

    /// Canonical SHA-256 fingerprint matching qa/contracts/fingerprint_test_vectors.json.
    static QString computeFingerprintV1(int fpVersion,
                                        const QString &kind,
                                        const QString &stage,
                                        const QString &toolName,
                                        const QString &providerType,
                                        const QString &errorCode,
                                        const QString &runnerType,
                                        const QString &executionMode);

    /// Deterministic clock injection for automated tests.
    void setClockOverride(std::function<qint64()> monotonicMsFn,
                          std::function<qint64()> wallUtcMsFn = {});
    void clearClockOverride();

    /// Reset remote aggregation, quotas, metrics, drop counters, and clock overrides (tests only).
    void resetTelemetryStateForTests();

    /// Snapshot of pipeline counters (open, pending, in_flight, acked, dropped_by_reason, etc.).
    QJsonObject telemetryPipelineStats() const;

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
    std::atomic<qint64> mPendingObservedMs{0};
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
