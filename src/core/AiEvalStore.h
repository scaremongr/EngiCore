#ifndef AIEVALSTORE_H
#define AIEVALSTORE_H

#include "AiCore_global.h"
#include "AiEvalEngine.h"

#include <QJsonObject>
#include <QList>
#include <QString>

struct AICORE_EXPORT AiEvalRunIndexEntry {
    QString runId;
    QString jsonPath;
    QString markdownPath;
    QString runDir;
    QString startedAt;
    QString finishedAt;
    QString modelName;
    QString providerName;
    QString toolScope;
    bool compactTools = false;
    QString reasoningEffort;
    QString runTag;
    QString presetId;
    QString gitCommit;
    bool isBaseline = false;
    QString baselineLabel;
    int repeatCount = 1;
    int totalCases = 0;
    int passedCases = 0;
    int skippedCases = 0;
    double passRatePct = 0.0;
    double qualityScorePct = 0.0;
    double efficiencyIndex = 0.0;
    qint64 totalElapsedMs = 0;
    qint64 totalLlmElapsedMs = 0;
    qint64 totalToolsElapsedMs = 0;
    qint64 avgTtftMs = -1;
    double avgTokensPerSec = 0.0;
    int totalPromptTokens = 0;
    int totalCompletionTokens = 0;
    int totalCachedTokens = 0;
    double totalCostUsd = -1.0;
    double costPerPassedCaseUsd = -1.0;
    int totalToolCalls = 0;
    int totalToolErrors = 0;
    int totalLoopBreakerBlocks = 0;
    int totalReasoningLoopAborts = 0;

    QJsonObject toJson() const;
    static AiEvalRunIndexEntry fromJson(const QJsonObject &obj);
    static AiEvalRunIndexEntry fromSuiteReport(const AiEvalSuiteReport &suite);
};

struct AICORE_EXPORT AiEvalCaseDelta {
    QString caseId;
    QString title;
    QString category;
    bool candidatePassed = false;
    bool baselinePassed = false;
    bool isRegression = false;
    bool isImprovement = false;
    double candidateCheckPct = 0.0;
    double baselineCheckPct = 0.0;
    qint64 candidateElapsedMs = 0;
    qint64 baselineElapsedMs = 0;
    double speedRatio = 0.0;
    int candidateSteps = 0;
    int baselineSteps = 0;
    int candidateToolErrors = 0;
    int baselineToolErrors = 0;
    int candidateTokens = 0;
    int baselineTokens = 0;
    double candidateCostUsd = -1.0;
    double baselineCostUsd = -1.0;
    int candidateDwgScore = -1;
    int baselineDwgScore = -1;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiEvalBaselineComparison {
    QString candidateRunId;
    QString candidateModel;
    QString baselineRunId;
    QString baselineLabel;
    QString baselineModel;
    int commonCasesCount = 0;
    int regressionsCount = 0;
    int improvementsCount = 0;
    double candidatePassRatePct = 0.0;
    double baselinePassRatePct = 0.0;
    double deltaPassRatePct = 0.0;
    double candidateQualityPct = 0.0;
    double baselineQualityPct = 0.0;
    double deltaQualityPct = 0.0;
    double speedRatioVsBaseline = 0.0;
    double stepsRatioVsBaseline = 0.0;
    double tokensRatioVsBaseline = 0.0;
    double candidateCostUsd = -1.0;
    double baselineCostUsd = -1.0;
    double costDeltaUsd = 0.0;
    double candidateEfficiencyIndex = 0.0;
    double baselineEfficiencyIndex = 0.0;
    double deltaEfficiencyIndex = 0.0;
    QList<AiEvalCaseDelta> caseDeltas;

    QJsonObject toJson() const;
};

/// Persistent run & golden baseline storage, custom case repository, derived metrics
/// computation, and baseline comparison helpers for Model Diagnostics (EVAL01).
class AICORE_EXPORT AiEvalStore
{
public:
    static QString defaultCustomCasesDir();
    static QList<AiEvalCustomCaseSpec> loadCustomCases(const QString &dir = QString());
    static bool saveCustomCase(const AiEvalCustomCaseSpec &spec,
                               const QString &dir = QString(),
                               QString *pathOut = nullptr,
                               QString *errOut = nullptr);
    static bool deleteCustomCase(const QString &caseId, const QString &dir = QString());

    static void recomputeDerivedMetrics(AiEvalSuiteReport &suite);
    static AiEvalSuiteReport suiteReportFromJson(const QJsonObject &obj,
                                                 const QString &sourceJsonPath = QString());

    static bool saveRun(AiEvalSuiteReport &suite,
                        const QString &reportsDir,
                        QString *errOut = nullptr);
    static QList<AiEvalRunIndexEntry> listRuns(const QString &reportsDir);
    static bool loadRun(const QString &jsonPath,
                        AiEvalSuiteReport &out,
                        QString *errOut = nullptr);
    static bool setRunBaseline(const QString &jsonPath,
                               bool isBaseline,
                               const QString &baselineLabel = QString(),
                               QString *errOut = nullptr);
    static bool deleteRun(const QString &jsonPath,
                          const QString &reportsDir = QString(),
                          QString *errOut = nullptr);

    static AiEvalBaselineComparison compareAgainstBaseline(const AiEvalSuiteReport &candidate,
                                                           const AiEvalSuiteReport &baseline);
    static QString renderBaselineComparisonMarkdown(const AiEvalBaselineComparison &cmp);
    static QString exportRunsCsv(const QList<AiEvalRunIndexEntry> &runs);
};

#endif // AIEVALSTORE_H
