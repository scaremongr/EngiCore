#ifndef AIEVALBENCHMARK_H
#define AIEVALBENCHMARK_H

#include "AiCore_global.h"
#include "AiChangeRegisterService.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiEvalBenchmarkCase {
    QString caseId;
    QString projectId;
    QString split = QStringLiteral("tuning"); // "tuning" | "holdout"
    QString category;                         // e.g. "quantity_mismatch" | "coordinated_change" | "closed_remark" | "incomplete_or_unconfirmed" | "ambiguous_or_unit"
    AiChangeRegisterRequest request;

    bool expectComplete = true;
    int expectOpenRemarks = 0;
    int expectClosedRemarks = 0;
    int expectUnknownRemarks = 0;
    bool expectDiscrepancy = false;
    bool expectAmbiguousOrUnit = false;
};

struct AICORE_EXPORT AiEvalClassMetrics {
    QString category;
    int totalCases = 0;
    int tp = 0;
    int fp = 0;
    int fn = 0;
    int uncertain = 0;

    double precision() const;
    double recall() const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiEvalBenchmarkReport {
    int schemaVersion = 1;
    QString sampleLimitationNote;
    int totalPackages = 0;
    int tuningPackages = 0;
    int holdoutPackages = 0;
    int failedOrIncompletePackages = 0;
    int falseCompleteOnIncomplete = 0;
    QStringList splitLeakErrors;
    QMap<QString, AiEvalClassMetrics> byClass;
    QMap<QString, AiEvalClassMetrics> bySplit;
    QJsonArray caseResults;
    QString metricsDigest;

    QJsonObject toJson() const;
};

/// Reproducible project-split evaluation harness for two-revision verification (C02).
/// Never excludes failed or incomplete packages and always publishes raw counts + shares.
class AICORE_EXPORT AiEvalBenchmark
{
public:
    static AiEvalBenchmarkReport evaluate(const QList<AiEvalBenchmarkCase> &cases);
};

#endif // AIEVALBENCHMARK_H
