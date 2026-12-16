#include "AiEvalBenchmark.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>

double AiEvalClassMetrics::precision() const
{
    const int denom = tp + fp;
    return denom > 0 ? (static_cast<double>(tp) / static_cast<double>(denom)) : 1.0;
}

double AiEvalClassMetrics::recall() const
{
    const int denom = tp + fn;
    return denom > 0 ? (static_cast<double>(tp) / static_cast<double>(denom)) : 1.0;
}

QJsonObject AiEvalClassMetrics::toJson() const
{
    return QJsonObject{
        {QStringLiteral("category"), category},
        {QStringLiteral("total_cases"), totalCases},
        {QStringLiteral("tp"), tp},
        {QStringLiteral("fp"), fp},
        {QStringLiteral("fn"), fn},
        {QStringLiteral("uncertain"), uncertain},
        {QStringLiteral("precision"), precision()},
        {QStringLiteral("recall"), recall()}
    };
}

QJsonObject AiEvalBenchmarkReport::toJson() const
{
    QJsonArray clsArr, splitArr;
    for (auto it = byClass.constBegin(); it != byClass.constEnd(); ++it) {
        clsArr.append(it.value().toJson());
    }
    for (auto it = bySplit.constBegin(); it != bySplit.constEnd(); ++it) {
        splitArr.append(it.value().toJson());
    }
    return QJsonObject{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("sample_limitation_note"), sampleLimitationNote},
        {QStringLiteral("total_packages"), totalPackages},
        {QStringLiteral("tuning_packages"), tuningPackages},
        {QStringLiteral("holdout_packages"), holdoutPackages},
        {QStringLiteral("failed_or_incomplete_packages"), failedOrIncompletePackages},
        {QStringLiteral("false_complete_on_incomplete"), falseCompleteOnIncomplete},
        {QStringLiteral("split_leak_errors"), QJsonArray::fromStringList(splitLeakErrors)},
        {QStringLiteral("by_class"), clsArr},
        {QStringLiteral("by_split"), splitArr},
        {QStringLiteral("metrics_digest"), metricsDigest},
        {QStringLiteral("cases"), caseResults}
    };
}

AiEvalBenchmarkReport AiEvalBenchmark::evaluate(const QList<AiEvalBenchmarkCase> &cases)
{
    AiEvalBenchmarkReport report;
    report.sampleLimitationNote = cases.size() < 20
        ? QStringLiteral("Синтетическая/малая выборка (%1 комплектов < 20): итоговая промышленная оценка требует 20–30 разрешённых пар вне Git.")
              .arg(cases.size())
        : QStringLiteral("Полная контрольная выборка (%1 комплектов).").arg(cases.size());

    // Canonical deterministic ordering before evaluation
    QList<AiEvalBenchmarkCase> sorted = cases;
    std::sort(sorted.begin(), sorted.end(), [](const AiEvalBenchmarkCase &a, const AiEvalBenchmarkCase &b) {
        if (a.split != b.split) return a.split < b.split;
        if (a.projectId != b.projectId) return a.projectId < b.projectId;
        return a.caseId < b.caseId;
    });

    // Check strict project split isolation between tuning and holdout
    QSet<QString> tuningProjects, holdoutProjects;
    for (const AiEvalBenchmarkCase &c : sorted) {
        if (c.split == QLatin1String("tuning")) tuningProjects.insert(c.projectId);
        else if (c.split == QLatin1String("holdout")) holdoutProjects.insert(c.projectId);
    }
    const QSet<QString> overlap = tuningProjects.intersect(holdoutProjects);
    for (const QString &p : overlap) {
        report.splitLeakErrors.append(QStringLiteral("Проект '%1' присутствует одновременно в tuning и holdout.").arg(p));
    }

    for (const AiEvalBenchmarkCase &c : sorted) {
        ++report.totalPackages;
        if (c.split == QLatin1String("tuning")) ++report.tuningPackages;
        else if (c.split == QLatin1String("holdout")) ++report.holdoutPackages;

        const AiChangeRegisterResult res = AiChangeRegisterService::run(c.request);
        const bool complete = res.ok && res.complete;
        if (!complete || !res.ok) {
            ++report.failedOrIncompletePackages;
        }
        if (!c.expectComplete && complete) {
            ++report.falseCompleteOnIncomplete;
        }

        // Compare actual outcome strictly against annotated ground truth
        const bool isUncertainOutcome = (!res.ok) || (res.unknownRemarksCount > 0) || (!complete && c.expectComplete);
        bool countsMatch = res.ok &&
                                 (complete == c.expectComplete) &&
                                 (res.openRemarksCount == c.expectOpenRemarks) &&
                                 (res.closedRemarksCount == c.expectClosedRemarks) &&
                                 (res.unknownRemarksCount == c.expectUnknownRemarks);

        if (c.expectAmbiguousOrUnit) {
            const int ambPairs = res.registerJson.value(QStringLiteral("summary")).toObject()
                                     .value(QStringLiteral("ambiguous_pairs_count")).toInt(0);
            bool hasAmbOrUnitRec = ambPairs > 0;
            if (!hasAmbOrUnitRec) {
                for (const QJsonValue &rv : res.registerJson.value(QStringLiteral("remarks")).toArray()) {
                    const QString rule = rv.toObject().value(QStringLiteral("rule_id")).toString();
                    const QString cur = rv.toObject().value(QStringLiteral("current_state")).toString();
                    if (rule == QLatin1String("ambiguous_candidates") || cur == QLatin1String("unit_mismatch")) {
                        hasAmbOrUnitRec = true;
                        break;
                    }
                }
            }
            countsMatch = countsMatch && hasAmbOrUnitRec;
        }

        AiEvalClassMetrics &cls = report.byClass[c.category];
        cls.category = c.category;
        ++cls.totalCases;

        AiEvalClassMetrics &sp = report.bySplit[c.split];
        sp.category = c.split;
        ++sp.totalCases;

        QString outcome = QStringLiteral("tp");
        if (countsMatch) {
            ++cls.tp;
            ++sp.tp;
        } else if (isUncertainOutcome && !c.expectComplete && c.expectUnknownRemarks == 0) {
            ++cls.uncertain;
            ++sp.uncertain;
            outcome = QStringLiteral("uncertain");
        } else if (c.expectDiscrepancy && res.openRemarksCount < c.expectOpenRemarks) {
            ++cls.fn;
            ++sp.fn;
            outcome = QStringLiteral("fn");
        } else if (!c.expectDiscrepancy && res.openRemarksCount > c.expectOpenRemarks) {
            ++cls.fp;
            ++sp.fp;
            outcome = QStringLiteral("fp");
        } else {
            ++cls.fn;
            ++sp.fn;
            outcome = QStringLiteral("fn");
        }

        report.caseResults.append(QJsonObject{
            {QStringLiteral("case_id"), c.caseId},
            {QStringLiteral("project_id"), c.projectId},
            {QStringLiteral("split"), c.split},
            {QStringLiteral("category"), c.category},
            {QStringLiteral("outcome"), outcome},
            {QStringLiteral("ok"), res.ok},
            {QStringLiteral("complete"), complete},
            {QStringLiteral("open_remarks"), res.openRemarksCount},
            {QStringLiteral("closed_remarks"), res.closedRemarksCount},
            {QStringLiteral("unknown_remarks"), res.unknownRemarksCount},
            {QStringLiteral("unchecked_count"), res.uncheckedCount}
        });
    }

    // Deterministic canonical digest independent of wall-clock time
    QJsonObject digestPayload{
        {QStringLiteral("total_packages"), report.totalPackages},
        {QStringLiteral("tuning_packages"), report.tuningPackages},
        {QStringLiteral("holdout_packages"), report.holdoutPackages},
        {QStringLiteral("failed_or_incomplete_packages"), report.failedOrIncompletePackages},
        {QStringLiteral("false_complete_on_incomplete"), report.falseCompleteOnIncomplete},
        {QStringLiteral("cases"), report.caseResults}
    };
    const QByteArray rawDigest = QCryptographicHash::hash(
        QJsonDocument(digestPayload).toJson(QJsonDocument::Compact),
        QCryptographicHash::Sha256);
    report.metricsDigest = QString::fromLatin1(rawDigest.toHex());
    return report;
}
