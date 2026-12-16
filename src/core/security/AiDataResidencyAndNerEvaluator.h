#ifndef AIDATARESIDENCYANDNEREVALUATOR_H
#define AIDATARESIDENCYANDNEREVALUATOR_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

enum class AiNerCategory {
    Pii = 0,
    Secret,
    Coordinate,
    ProjectMark
};

struct AICORE_EXPORT AiResidencyPolicyProfile {
    QString profileId;
    QStringList allowedZones;      // e.g. {"RU-LOCAL", "CORP-ONPREM"}
    QStringList allowedCategories; // e.g. {"PII", "PROJECT_MARK"}
    int maxRetentionHours = 0;     // 0 = ephemeral zero-retention
};

struct AICORE_EXPORT AiResidencyTransferRequest {
    QString providerId;
    QString providerZone;            // e.g. "RU-LOCAL", "UNKNOWN", ""
    int providerRetentionHours = 0;
    QStringList dataCategories;
    QString uiLanguage;              // Ignored for transfer policy decisions (SEC09)
    QString documentCountryStandard; // Ignored for transfer policy decisions (SEC09)
};

struct AICORE_EXPORT AiResidencyTransferDecision {
    bool allowed = false;
    QString decisionCode;
    QString reason;
    bool localeIgnoredForPolicy = true;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiNerMatch {
    AiNerCategory category = AiNerCategory::Pii;
    QString matchedText;
    int startOffset = 0;
    int length = 0;
};

struct AICORE_EXPORT AiNerGoldSpan {
    AiNerCategory category = AiNerCategory::Pii;
    QString exactText;
};

struct AICORE_EXPORT AiNerLabeledSample {
    QString sampleId;
    QString text;
    QList<AiNerGoldSpan> expectedSpans;
};

struct AICORE_EXPORT AiNerCategoryMetrics {
    AiNerCategory category = AiNerCategory::Pii;
    int truePositives = 0;
    int falseNegatives = 0; // misses
    int falsePositives = 0;
    double precision = 0.0;
    double recall = 0.0;
    QStringList missedExamples;
    QStringList falsePositiveExamples;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiNerCorpusEvaluationReport {
    int totalSamples = 0;
    QList<AiNerCategoryMetrics> perCategory;
    double macroPrecision = 0.0;
    double macroRecall = 0.0;

    QJsonObject toJson() const;
};

/// SEC09 data category & residency-zone policy evaluator + expanded local synthetic NER
/// evaluation harness across PII, secrets, coordinates, and project marks.
class AICORE_EXPORT AiDataResidencyAndNerEvaluator
{
public:
    static QString categoryToString(AiNerCategory c);

    static AiResidencyTransferDecision evaluateTransferResidency(
        const AiResidencyTransferRequest &req,
        const AiResidencyPolicyProfile &policy);

    static QList<AiNerMatch> recognizeEntities(const QString &text,
                                               const QStringList &customDictionaryTerms = {});

    static QList<AiNerLabeledSample> buildBuiltInIndependentCorpus();

    static AiNerCorpusEvaluationReport evaluateIndependentCorpus(
        const QList<AiNerLabeledSample> &samples,
        const QStringList &customDictionaryTerms = {});
};

#endif // AIDATARESIDENCYANDNEREVALUATOR_H
