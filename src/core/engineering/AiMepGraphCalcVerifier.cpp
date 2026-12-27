#include "engineering/AiMepGraphCalcVerifier.h"

#include "engineering/AiCalcInputReader.h"
#include "intl/AiUnitCatalog.h"

#include <QDateTime>
#include <QJsonArray>

#include <cmath>

QString aiMepVerificationVerdictToString(AiMepVerificationVerdict verdict)
{
    switch (verdict) {
    case AiMepVerificationVerdict::Pass:
        return QStringLiteral("pass");
    case AiMepVerificationVerdict::FailDeviation:
        return QStringLiteral("fail_deviation");
    case AiMepVerificationVerdict::UnverifiableMissingInputs:
        return QStringLiteral("unverifiable_missing_inputs");
    case AiMepVerificationVerdict::UnverifiableOutOfDomain:
        return QStringLiteral("unverifiable_out_of_domain");
    case AiMepVerificationVerdict::UnverifiableStaleNorm:
        return QStringLiteral("unverifiable_stale_norm");
    case AiMepVerificationVerdict::FailLimit:
        return QStringLiteral("fail_limit");
    }
    return QStringLiteral("unknown");
}

QJsonObject AiMepBranchProtocolEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("component_id"), componentId},
        {QStringLiteral("branch_label"), branchLabel},
        {QStringLiteral("verdict"), aiMepVerificationVerdictToString(verdict)},
        {QStringLiteral("passed"), passed},
        {QStringLiteral("calc_result"), calcResult.toJson()},
        {QStringLiteral("norm_check"), normCheck.toJson()},
        {QStringLiteral("computed_value"), computedValue},
        {QStringLiteral("reference_value"), referenceValue},
        {QStringLiteral("abs_deviation"), absDeviation},
        {QStringLiteral("allowed_abs_tolerance"), allowedAbsTolerance},
        {QStringLiteral("unit"), unit},
        {QStringLiteral("reference_source"), referenceSource},
        {QStringLiteral("highlight_handles"), QJsonArray::fromStringList(highlightHandles)},
        {QStringLiteral("reasons"), QJsonArray::fromStringList(reasons)}
    };
}

QJsonObject AiMepVerificationProtocol::toJson() const
{
    QJsonArray arr;
    for (const AiMepBranchProtocolEntry& e : entries) {
        arr.append(e.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("all_branches_verified_passed"), allBranchesVerifiedPassed},
        {QStringLiteral("pass_count"), passCount},
        {QStringLiteral("fail_count"), failCount},
        {QStringLiteral("unverifiable_count"), unverifiableCount},
        {QStringLiteral("generated_at_utc_iso"), generatedAtUtcIso},
        {QStringLiteral("norm_evaluation"), normEvaluation.toJson()},
        {QStringLiteral("entries"), arr}
    };
}

QString AiMepVerificationProtocol::toMarkdownReport() const
{
    QString md;
    md += QStringLiteral("# Протокол верификации расчётов инженерной сети (ENG09)\n\n");
    md += QStringLiteral("- Сформирован: `%1`\n").arg(generatedAtUtcIso);
    md += QStringLiteral("- Нормативный документ: **%1** (%2) — статус `%3`\n")
              .arg(normEvaluation.record.normId,
                   normEvaluation.record.edition,
                   normEvaluation.statusCode);
    md += QStringLiteral("- Итого веток: %1 (Pass: %2, Fail: %3, Unverifiable: %4)\n\n")
              .arg(entries.size())
              .arg(passCount)
              .arg(failCount)
              .arg(unverifiableCount);
    md += QStringLiteral("| Ветка | Вердикт | Расчёт | Эталон | Откл. | Допуск | Ед. | Источник | Хэндлы |\n");
    md += QStringLiteral("|---|---|---:|---:|---:|---:|---|---|---|\n");
    for (const AiMepBranchProtocolEntry& e : entries) {
        md += QStringLiteral("| %1 | `%2` | %3 | %4 | %5 | ±%6 | %7 | %8 | `%9` |\n")
                  .arg(e.branchLabel,
                       aiMepVerificationVerdictToString(e.verdict))
                  .arg(e.computedValue, 0, 'f', 3)
                  .arg(e.referenceValue, 0, 'f', 3)
                  .arg(e.absDeviation, 0, 'f', 3)
                  .arg(e.allowedAbsTolerance, 0, 'f', 3)
                  .arg(e.unit,
                       e.referenceSource.isEmpty() ? QStringLiteral("—") : e.referenceSource,
                       e.highlightHandles.join(QStringLiteral(",")));
    }
    for (const AiMepBranchProtocolEntry& e : entries) {
        for (const QString& reason : e.reasons) {
            md += QStringLiteral("\n- **%1**: %2").arg(e.branchLabel, reason);
        }
    }
    return md;
}

namespace
{

// Brings a reference value and its tolerance into the unit of the calculated output.
bool convertReference(const QString& fromUnit, const QString& toUnit, double* value, double* tolerance)
{
    if (fromUnit.trimmed().isEmpty() || fromUnit.trimmed().compare(toUnit.trimmed(), Qt::CaseInsensitive) == 0) {
        return true;
    }
    if (AiCalcInput::convertUnitSuffix(*value, fromUnit, toUnit, value)) {
        return AiCalcInput::convertUnitSuffix(*tolerance, fromUnit, toUnit, tolerance);
    }
    const AiUnitConversionResult v = AiUnitCatalog::convert(*value, fromUnit, toUnit, AiUnitProfile::MetricIso);
    const AiUnitConversionResult upper = AiUnitCatalog::convert(*value + *tolerance, fromUnit, toUnit, AiUnitProfile::MetricIso);
    if (!v.ok || !upper.ok) {
        return false;
    }
    *value = v.value;
    *tolerance = std::fabs(upper.value - v.value);
    return true;
}

} // namespace

AiMepVerificationProtocol AiMepGraphCalcVerifier::verifyGraph(const AiMepGraphResult& graph,
                                                              const QList<AiMepBranchCalcInput>& branchInputs,
                                                              const AiNormReferenceRecord& normRecord,
                                                              qint64 nowUtcMs)
{
    AiMepVerificationProtocol protocol;
    const qint64 effNow = (nowUtcMs > 0) ? nowUtcMs : QDateTime::currentMSecsSinceEpoch();
    protocol.generatedAtUtcIso = QDateTime::fromMSecsSinceEpoch(effNow, Qt::UTC).toString(Qt::ISODate);
    protocol.normEvaluation = AiProfileSeparationGuard::evaluateNormReference(normRecord, effNow);

    if (!graph.ok) {
        protocol.ok = false;
        return protocol;
    }

    for (const AiMepBranchCalcInput& in : branchInputs) {
        AiMepBranchProtocolEntry entry;
        entry.componentId = in.componentId;
        entry.branchLabel = in.branchLabel.isEmpty()
            ? QStringLiteral("Branch #%1").arg(in.componentId)
            : in.branchLabel;
        entry.normCheck = protocol.normEvaluation;
        entry.allowedAbsTolerance = in.allowedAbsTolerance;
        entry.unit = in.referenceUnit;
        entry.referenceSource = in.referenceSource;

        const AiMepGraphComponent* comp = graph.findComponent(in.componentId);
        if (comp) {
            entry.highlightHandles = comp->highlightHandles;
        } else {
            entry.verdict = AiMepVerificationVerdict::UnverifiableMissingInputs;
            entry.passed = false;
            entry.reasons.append(QStringLiteral("Graph component #%1 not found.").arg(in.componentId));
            protocol.unverifiableCount++;
            protocol.entries.append(entry);
            continue;
        }

        if (!protocol.normEvaluation.canUseAsCurrentConclusion) {
            entry.verdict = AiMepVerificationVerdict::UnverifiableStaleNorm;
            entry.passed = false;
            entry.reasons.append(QStringLiteral("Norm check blocked current conclusion: %1 (%2)")
                                     .arg(protocol.normEvaluation.statusCode, protocol.normEvaluation.reason));
            protocol.unverifiableCount++;
            protocol.entries.append(entry);
            continue;
        }

        QJsonObject effectiveParams = in.parameters;
        QMap<QString, QString> effectiveSources = in.inputSources;
        if (!effectiveParams.contains(QStringLiteral("L_m"))
            && !effectiveParams.contains(QStringLiteral("l_m"))
            && !effectiveParams.contains(QStringLiteral("L_mm"))
            && !effectiveParams.contains(QStringLiteral("l_mm"))
            && comp->roundedDesignLengthM > 0.0) {
            effectiveParams.insert(QStringLiteral("L_m"), comp->roundedDesignLengthM);
            effectiveSources.insert(QStringLiteral("L_m"), QStringLiteral("mep_graph_extracted"));
        }

        entry.calcResult = AiCalcRegistry::execute(
            in.procedureId, effectiveParams, in.calcProfileId, effectiveSources);

        if (!entry.calcResult.ok) {
            if (entry.calcResult.status == AiCalcStatus::IncompleteInputs) {
                entry.verdict = AiMepVerificationVerdict::UnverifiableMissingInputs;
            } else {
                entry.verdict = AiMepVerificationVerdict::UnverifiableOutOfDomain;
            }
            entry.passed = false;
            entry.reasons.append(entry.calcResult.errorMessage);
            protocol.unverifiableCount++;
            protocol.entries.append(entry);
            continue;
        }

        if (!in.hasReferenceValue || !entry.calcResult.outputs.contains(in.referenceOutputKey)) {
            entry.verdict = AiMepVerificationVerdict::UnverifiableMissingInputs;
            entry.passed = false;
            entry.reasons.append(QStringLiteral("Missing engineer reference benchmark or output key '%1'.")
                                     .arg(in.referenceOutputKey));
            protocol.unverifiableCount++;
            protocol.entries.append(entry);
            continue;
        }

        entry.computedValue = entry.calcResult.outputs.value(in.referenceOutputKey);
        entry.referenceValue = in.referenceValue;
        const QString computedUnit = entry.calcResult.outputUnits.value(in.referenceOutputKey);
        if (!convertReference(in.referenceUnit, computedUnit, &entry.referenceValue, &entry.allowedAbsTolerance)) {
            entry.verdict = AiMepVerificationVerdict::UnverifiableMissingInputs;
            entry.reasons.append(QStringLiteral("Reference is given in '%1' but %2 is calculated in '%3': the values cannot be compared.")
                                     .arg(in.referenceUnit, in.referenceOutputKey, computedUnit));
            protocol.unverifiableCount++;
            protocol.entries.append(entry);
            continue;
        }
        entry.unit = computedUnit;
        entry.absDeviation = std::fabs(entry.computedValue - entry.referenceValue);
        entry.reasons = entry.calcResult.warnings;

        if (entry.absDeviation <= entry.allowedAbsTolerance && !entry.calcResult.limitViolations.isEmpty()) {
            entry.verdict = AiMepVerificationVerdict::FailLimit;
            protocol.failCount++;
        } else if (entry.absDeviation <= entry.allowedAbsTolerance) {
            entry.verdict = AiMepVerificationVerdict::Pass;
            entry.passed = true;
            protocol.passCount++;
        } else {
            entry.verdict = AiMepVerificationVerdict::FailDeviation;
            entry.passed = false;
            entry.reasons.append(QStringLiteral("Deviation %1 %2 exceeds tolerance ±%3 %2 (source: %4).")
                                     .arg(entry.absDeviation, 0, 'f', 3)
                                     .arg(entry.unit)
                                     .arg(entry.allowedAbsTolerance, 0, 'f', 3)
                                     .arg(in.referenceSource));
            protocol.failCount++;
        }
        protocol.entries.append(entry);
    }

    protocol.ok = true;
    protocol.allBranchesVerifiedPassed = (!protocol.entries.isEmpty()
        && protocol.failCount == 0
        && protocol.unverifiableCount == 0
        && protocol.passCount == protocol.entries.size());
    return protocol;
}
