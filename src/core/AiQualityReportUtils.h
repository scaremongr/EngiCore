#ifndef AIQUALITYREPORTUTILS_H
#define AIQUALITYREPORTUTILS_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

/// Daily aggregated quality + runtime point for trend charts and HTML reports.
struct AiQualityDailyPoint {
    QString dayUtc;
    qint64 positive = 0;
    qint64 unrated = 0;
    qint64 negativeAfterSuccess = 0;
    qint64 negativeOther = 0;
    qint64 guiStalls = 0;
};

/// Build-level summary used for "Build A vs Build B" regression comparison.
struct AiQualityBuildSummary {
    QString buildId;
    qint64 totalAnswers = 0;
    qint64 ratedAnswers = 0;
    qint64 positiveAnswers = 0;
    qint64 negativeAnswers = 0;
    qint64 unratedAnswers = 0;
    qint64 negativeAfterSuccess = 0;
    qint64 fileDeliveries = 0;
    qint64 verifiedDeliveries = 0;
    qint64 guiStalls = 0;
    qint64 technicalErrors = 0;
};

/// Per-model zero-PII aggregate summary combining ratings, plan fate, speed, and tool reliability.
struct AiQualityModelSummary {
    QString modelTag;
    QString providerType;
    qint64 totalAnswers = 0;
    qint64 ratedAnswers = 0;
    qint64 positiveAnswers = 0;
    qint64 negativeAnswers = 0;
    qint64 unratedAnswers = 0;
    qint64 negativeAfterSuccess = 0;
    qint64 verifiedAnswers = 0;
    qint64 plansStaged = 0;
    qint64 plansApproved = 0;
    qint64 plansDiscarded = 0;
    qint64 plansAbandoned = 0;
    qint64 artifactsOpened = 0;
    qint64 turnsUndone = 0;
    qint64 timedAnswers = 0;
    qint64 sumTurnMs = 0;
    qint64 ttftAnswers = 0;
    qint64 sumTtftMs = 0;
    qint64 toolCalls = 0;
    qint64 toolErrors = 0;
    qint64 peakGuiStallMs = 0;

    qint64 avgTurnMs() const { return timedAnswers > 0 ? (sumTurnMs / timedAnswers) : 0; }
    qint64 avgTtftMs() const { return ttftAnswers > 0 ? (sumTtftMs / ttftAnswers) : 0; }
};

/// Tier-2 detailed incident record for Admin / Standalone Incident Inspector.
struct AiQualityIncidentItem {
    QString answerId;
    QString dayUtc;
    QString receivedAtUtc;
    int revision = 1;
    QString buildId;
    QString aicoreBuildId;
    QString operationClass;
    QString providerType;
    QString runnerType;
    QString delivery;
    QString verificationStatus;
    QString rating;
    QString reason;
    QString modelTag;
    QString outcomeSignal;
    QString userLogin;
    QString modelId;
    QString executionMode;
    QString reasoningEffort;
    int projectId = 0;
    int plotId = 0;
    QString fileName;
    QString sessionId;
    bool dlpRedacted = false;
    QString userComment;
    QString promptExcerpt;
    QString answerExcerpt;
    QJsonArray toolTrace;
    QString w7RunId;
    int turnMs = 0;
    int ttftMs = 0;
    int promptTokens = 0;
    int completionTokens = 0;
    int compactionCount = 0;
    int maxGuiStallMs = 0;
    QJsonObject diagnosticJson;
};

/// Input bundle for generating a self-contained static HTML quality report.
struct AiQualityHtmlReportInput {
    QString title;
    QString subtitle;
    QString generatedUtc;
    int periodDays = 7;
    qint64 totalAnswers = 0;
    qint64 ratedAnswers = 0;
    qint64 positiveAnswers = 0;
    qint64 negativeAnswers = 0;
    qint64 unratedAnswers = 0;
    qint64 negativeAfterSuccess = 0;
    bool smallSample = true;
    bool includeRuntime = false;
    qint64 turns = 0;
    qint64 modelRequests = 0;
    qint64 toolAttempts = 0;
    qint64 technicalFailed = 0;
    qint64 guiStalls = 0;
    qint64 observedGuiMs = 0;
    qint64 anomalyCount = 0;
    QString comparisonText;
    QList<AiQualityDailyPoint> dailyPoints;
    QList<AiQualityModelSummary> models;
    struct ComplaintEntry {
        QString dayUtc;
        QString buildId;
        QString operationClass;
        QString delivery;
        QString verificationStatus;
        QString reason;
        qint64 count = 0;
    };
    QList<ComplaintEntry> complaints;
    /// MUST stay false for redacted external exports (guarantees zero UUIDs, logins, comments, or texts).
    bool includeIncidents = false;
    QList<AiQualityIncidentItem> incidents;
};

/// Shared pure-Qt formatting, comparison, incident inspector HTML, Eval case export, and static HTML report utilities
/// used identically by VProject AiAdminDialog and standalone AiEngineer.
class AICORE_EXPORT AiQualityReportUtils
{
public:
    static QString sanitizeModelTag(const QString &rawModelId);
    static QString reasonLabelRu(const QString &reasonCode);
    static QString deliveryBadgeRu(const QString &delivery, const QString &verificationStatus);
    static QString operationLabelRu(const QString &opClass);
    static QString outcomeSignalLabelRu(const QString &outcomeCode);

    /// Formats "Build A vs Build B" deltas with small-sample protection (<10 rated).
    /// calloutKindOut: 0 = Info, 1 = Success, 2 = Warn, 3 = Danger.
    static QString formatBuildComparison(const AiQualityBuildSummary &buildA,
                                         const AiQualityBuildSummary &buildB,
                                         bool includeRuntime,
                                         int *calloutKindOut = nullptr);

    /// Renders a clean Light/Dark HTML card for the Tier-2 Incident Inspector pane.
    static QString formatIncidentDetailHtml(const AiQualityIncidentItem &item, bool dark);

    /// Converts a Tier-2 incident record into a ready-to-import AiEvalCustomCaseSpec JSON object.
    static QJsonObject buildEvalCaseJsonFromIncident(const AiQualityIncidentItem &item);

    /// Exports the full diagnostic Blackbox package (metadata, tool input/output JSONs, full messages,
    /// verification ledger, deliverables, and GUI stalls) as a standalone JSON object for root-cause analysis.
    static QJsonObject buildFullDiagnosticPackageJson(const AiQualityIncidentItem &item);

    /// Renders a standalone UTF-8 HTML report with inline CSS and SVG daily stacked bar chart.
    static QString buildSelfContainedHtmlReport(const AiQualityHtmlReportInput &input);
};

#endif // AIQUALITYREPORTUTILS_H
