#ifndef AISTANDALONEQUALITYMONITOR_H
#define AISTANDALONEQUALITYMONITOR_H

#include "AiQualityBar.h"
#include "AiQualityReportUtils.h"

#include <QJsonObject>
#include <QList>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>

class QTimer;

struct AiStandaloneDeliveryStats {
    qint64 accepted = 0;
    qint64 duplicates = 0;
    qint64 stale = 0;
    qint64 conflicts = 0;
    qint64 rateLimited = 0;
    qint64 invalid = 0;
    qint64 contextDropped = 0;
    qint64 ioErrors = 0;
    qint64 metricsBatchesSaved = 0;
    qint64 anomaliesSaved = 0;
};

struct AiStandaloneQualityFilter {
    int periodDays = 7;
    QString buildA;
    QString buildB;
    QString operationClass;
    QString modelTag;
    QString reason;
};

struct AiStandaloneComplaintRow {
    QString dayUtc;
    QString buildId;
    QString delivery;
    QString operationClass;
    QString verificationStatus;
    QString reason;
    qint64 count = 0;
};

struct AiStandaloneRuntimeRow {
    QString dateOrKind;
    QString buildId;
    QString unitOrTool;
    QString outcomeOrError;
    qint64 count = 0;
    qint64 stalls = 0;
    qint64 observedMs = 0;
    qint64 dropped = 0;
    bool isAnomaly = false;
};

struct AiStandaloneQualityDashboard {
    bool enabled = false;
    QString directory;
    int retentionDays = 90;
    QStringList observedBuilds;
    QStringList observedOperations;
    QStringList observedModels;
    QString lastEventUtc;

    // W8 Feedback KPIs
    qint64 totalAnswers = 0;
    qint64 ratedAnswers = 0;
    qint64 positiveAnswers = 0;
    qint64 negativeAnswers = 0;
    qint64 unratedAnswers = 0;
    qint64 negativeAfterSuccess = 0;
    qint64 deliveryErrors = 0;
    bool smallSample = true;

    // W7 Runtime KPIs
    qint64 turns = 0;
    qint64 modelRequests = 0;
    qint64 toolAttempts = 0;
    qint64 technicalFailed = 0;
    qint64 guiStalls = 0;
    qint64 observedGuiMs = 0;
    qint64 deniedCount = 0;
    qint64 droppedCount = 0;
    qint64 anomalyCount = 0;
    qint64 verifiedCount = 0;
    qint64 unverifiedCount = 0;
    qint64 verificationFailedCount = 0;

    // 4 Guided questions
    QString qCoverage;
    QString qWrongAfterSuccess;
    QString qComparison;
    QString qRuntimeBottlenecks;

    // Daily trend & Build A vs Build B comparison & Tier-2 incidents
    QList<AiQualityDailyPoint> dailyPoints;
    AiQualityBuildSummary buildASummary;
    AiQualityBuildSummary buildBSummary;
    QString comparisonSummary;
    int comparisonCalloutKind = 0;
    QList<AiQualityModelSummary> modelRows;
    QList<AiQualityIncidentItem> incidents;

    QList<AiStandaloneComplaintRow> complaintRows;
    QList<AiStandaloneRuntimeRow> runtimeRows;
    AiStandaloneDeliveryStats stats;
};

/// Local-only W7/W8 quality & runtime telemetry monitor for standalone AiEngineer.
/// Zero PostgreSQL / VProject dependency: stores privacy-safe aggregates and ratings
/// exclusively in a user-selected local directory with the exact same W8 contract.
class AiStandaloneQualityMonitor final : public AiQualitySink
{
    Q_OBJECT
public:
    enum class ExportFormat {
        CsvAggregates,
        JsonAggregates,
        HtmlBundle,
        HtmlFullIncidents,
        JsonFullIncidents
    };

    explicit AiStandaloneQualityMonitor(QObject *parent = nullptr);
    ~AiStandaloneQualityMonitor() override;

    // AiQualitySink interface
    bool available() const override;
    QString buildId() const override;
    quint64 contextGeneration() const override;
    QJsonObject metadata() const override;
    bool allowsIncidentDetails() const override { return mEnabled && mAllowDetails; }
    bool captureAllTurns() const override { return mEnabled && mAllowDetails && mCaptureAllTurns; }
    bool allowsInteractivePrompt() const override { return mEnabled && mShowInteractivePrompt; }
    void recordContextDrop() override;
    void submit(const QJsonObject &item) override;

    // Configuration (persisted in QSettings using QSettings::defaultFormat())
    bool isEnabled() const { return mEnabled; }
    bool allowDetails() const { return mAllowDetails; }
    bool captureAllTurnsEnabled() const { return mCaptureAllTurns; }
    bool showInteractivePrompt() const { return mShowInteractivePrompt; }
    QString directory() const { return mDirectory; }
    int retentionDays() const { return mRetentionDays; }
    static QString defaultDirectory();

    void configure(bool enabled, const QString &dirPath, int retentionDays, bool persist = true);
    void setEnabled(bool enabled);
    void setAllowDetails(bool allow);
    void setCaptureAllTurns(bool allow);
    void setShowInteractivePrompt(bool show);
    void setDirectory(const QString &dirPath);
    void setRetentionDays(int days);
    void shutdown();

    AiStandaloneDeliveryStats deliveryStats() const;
    AiStandaloneQualityDashboard queryDashboard(const AiStandaloneQualityFilter &filter) const;
    int purgeExpired();
    bool exportReport(const AiStandaloneQualityFilter &filter,
                      const QString &targetPath,
                      ExportFormat format,
                      QString *errorOut = nullptr) const;

signals:
    void dataChanged();
    void configChanged();

private:
    void loadConfig();
    void saveConfig() const;
    void activateSinks();
    void deactivateSinks(bool flushTelemetry);
    void buildIdentityMetadata();
    bool validateSnapshot(const QJsonObject &item, QString *errOut) const;
    void handleMetricsBatch(const QJsonObject &batch);
    void handleAnomalyRecord(const QJsonObject &record);
    void flushTimerTick();

    static QString sanitizeDim(const QString &raw, const QString &fallback);

    bool mEnabled = false;
    bool mAllowDetails = true;
    bool mCaptureAllTurns = false;
    bool mShowInteractivePrompt = true;
    bool mShutdownDone = false;
    QString mDirectory;
    int mRetentionDays = 90;
    quint64 mGeneration = 1;
    quint64 mTelemetryToken = 0;

    QString mBuildId;
    QJsonObject mMetadata;
    QTimer *mFlushTimer = nullptr;

    mutable QMutex mMutex;
    AiStandaloneDeliveryStats mStats;
    QSet<QString> mSeenBatchIds;
    QStringList mBatchIdOrder;
    QSet<QString> mSeenEventIds;
    QStringList mEventIdOrder;
    qint64 mRateWindowStartMs = 0;
    int mRateWindowCount = 0;
};

#endif // AISTANDALONEQUALITYMONITOR_H
