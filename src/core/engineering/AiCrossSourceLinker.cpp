#include "engineering/AiCrossSourceLinker.h"
#include "AiReconciliationEngine.h"

#include <QHash>
#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <cmath>

QString aiSourceKindToString(AiSourceKind kind)
{
    switch (kind) {
    case AiSourceKind::IfcElement:
        return QStringLiteral("ifc_element");
    case AiSourceKind::DwgBlockInsert:
        return QStringLiteral("dwg_block_insert");
    case AiSourceKind::XlsxRow:
        return QStringLiteral("xlsx_row");
    case AiSourceKind::PdfFragment:
        return QStringLiteral("pdf_fragment");
    }
    return QStringLiteral("unknown");
}

QString aiLinkMatchMethodToString(AiLinkMatchMethod method)
{
    switch (method) {
    case AiLinkMatchMethod::ExplicitKey:
        return QStringLiteral("explicit_key");
    case AiLinkMatchMethod::DictionaryAlias:
        return QStringLiteral("dictionary_alias");
    case AiLinkMatchMethod::ConfirmedMapping:
        return QStringLiteral("confirmed_mapping");
    case AiLinkMatchMethod::Unmatched:
        return QStringLiteral("unmatched");
    }
    return QStringLiteral("unknown");
}

QString aiLinkFreshnessToString(AiLinkFreshness freshness)
{
    switch (freshness) {
    case AiLinkFreshness::Current:
        return QStringLiteral("current");
    case AiLinkFreshness::StaleRevision:
        return QStringLiteral("stale_revision");
    case AiLinkFreshness::AmbiguousConflict:
        return QStringLiteral("ambiguous_conflict");
    }
    return QStringLiteral("unknown");
}

QJsonObject AiCrossSourceRecord::toJson() const
{
    QJsonObject attrObj;
    for (auto it = attributes.cbegin(); it != attributes.cend(); ++it) {
        attrObj.insert(it.key(), it.value());
    }
    return QJsonObject{
        {QStringLiteral("source_kind"), aiSourceKindToString(sourceKind)},
        {QStringLiteral("source_id"), sourceId},
        {QStringLiteral("revision_id"), revisionId},
        {QStringLiteral("instance_key"), instanceKey},
        {QStringLiteral("canonical_key"), canonicalKey},
        {QStringLiteral("display_name"), displayName},
        {QStringLiteral("quantity"), quantity},
        {QStringLiteral("unit"), unit},
        {QStringLiteral("is_xref_mirror"), isXrefMirror},
        {QStringLiteral("xref_origin_source_id"), xrefOriginSourceId},
        {QStringLiteral("attributes"), attrObj}
    };
}

QJsonObject AiConfirmedLinkMapping::toJson() const
{
    return QJsonObject{
        {QStringLiteral("source_instance_key"), sourceInstanceKey},
        {QStringLiteral("target_canonical_key"), targetCanonicalKey},
        {QStringLiteral("bound_revision_id"), boundRevisionId},
        {QStringLiteral("confirmed_by"), confirmedBy}
    };
}

QJsonObject AiQuantityExplanationItem::toJson() const
{
    return QJsonObject{
        {QStringLiteral("source_kind"), aiSourceKindToString(sourceKind)},
        {QStringLiteral("source_id"), sourceId},
        {QStringLiteral("revision_id"), revisionId},
        {QStringLiteral("instance_key"), instanceKey},
        {QStringLiteral("quantity"), quantity},
        {QStringLiteral("unit"), unit},
        {QStringLiteral("included_in_total"), includedInTotal},
        {QStringLiteral("reason"), reason},
        {QStringLiteral("match_method"), aiLinkMatchMethodToString(matchMethod)},
        {QStringLiteral("freshness"), aiLinkFreshnessToString(freshness)}
    };
}

QJsonObject AiCrossSourcePositionReport::toJson() const
{
    QJsonArray provArr;
    for (const AiQuantityExplanationItem& p : provenance) {
        provArr.append(p.toJson());
    }
    return QJsonObject{
        {QStringLiteral("canonical_key"), canonicalKey},
        {QStringLiteral("reconciled_quantity"), reconciledQuantity},
        {QStringLiteral("unit"), unit},
        {QStringLiteral("ifc_total"), ifcTotal},
        {QStringLiteral("dwg_total"), dwgTotal},
        {QStringLiteral("xlsx_total"), xlsxTotal},
        {QStringLiteral("pdf_total"), pdfTotal},
        {QStringLiteral("has_quantity_mismatch"), hasQuantityMismatch},
        {QStringLiteral("has_stale_binding"), hasStaleBinding},
        {QStringLiteral("has_ambiguity"), hasAmbiguity},
        {QStringLiteral("source_kind_count"), sourceKindCount},
        {QStringLiteral("excluded_duplicate_count"), excludedDuplicateCount},
        {QStringLiteral("excluded_xref_mirror_count"), excludedXrefMirrorCount},
        {QStringLiteral("provenance"), provArr},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)}
    };
}

const AiCrossSourcePositionReport* AiCrossSourceReconcileReport::findPosition(const QString& canonicalKey) const
{
    for (const AiCrossSourcePositionReport& pos : positions) {
        if (pos.canonicalKey == canonicalKey) {
            return &pos;
        }
    }
    return nullptr;
}

QJsonObject AiCrossSourceReconcileReport::toJson() const
{
    QJsonArray posArr;
    for (const AiCrossSourcePositionReport& p : positions) {
        posArr.append(p.toJson());
    }
    QJsonArray unmArr;
    for (const AiCrossSourceRecord& u : unmatchedRecords) {
        unmArr.append(u.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error_message"), errorMessage},
        {QStringLiteral("position_count"), positionCount},
        {QStringLiteral("stale_binding_count"), staleBindingCount},
        {QStringLiteral("ambiguity_count"), ambiguityCount},
        {QStringLiteral("mismatch_count"), mismatchCount},
        {QStringLiteral("single_source_count"), singleSourceCount},
        {QStringLiteral("positions"), posArr},
        {QStringLiteral("unmatched_records"), unmArr},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)}
    };
}

AiCrossSourceReconcileReport AiCrossSourceLinker::reconcile(const QList<AiCrossSourceRecord>& records,
                                                            const AiCrossSourceLinkConfig& config)
{
    AiCrossSourceReconcileReport report;
    if (records.isEmpty()) {
        report.ok = true;
        return report;
    }

    QMap<QString, QString> normDict;
    for (auto it = config.aliasDictionary.cbegin(); it != config.aliasDictionary.cend(); ++it) {
        normDict.insert(it.key().trimmed().toLower(), it.value().trimmed());
    }

    QHash<QString, QList<AiConfirmedLinkMapping>> confirmedByInst;
    for (const AiConfirmedLinkMapping& m : config.confirmedMappings) {
        const QString key = m.sourceInstanceKey.trimmed();
        if (!key.isEmpty()) {
            confirmedByInst[key].append(m);
        }
    }

    QSet<QString> activePrimarySources;
    for (const AiCrossSourceRecord& r : records) {
        if (!r.isXrefMirror && !r.sourceId.trimmed().isEmpty()) {
            activePrimarySources.insert(r.sourceId.trimmed());
        }
    }

    // Totals per kind of source and per base unit; "А500С" and "A500C", "12,5 м" and "12500 мм" are the same.
    struct Totals { QMap<int, QMap<QString, double>> byKind; double factor = 1.0; QString base; bool unitKnown = false; };
    QMap<QString, AiCrossSourcePositionReport> byKey;
    QMap<QString, Totals> totals;
    QHash<QString, double> seenInstances;

    for (const AiCrossSourceRecord& rec : records) {
        QString resolvedKey;
        AiLinkMatchMethod matchMethod = AiLinkMatchMethod::Unmatched;
        AiLinkFreshness freshness = AiLinkFreshness::Current;
        bool ambiguous = false;
        QString exclusionReason;

        const QString instTrim = rec.instanceKey.trimmed();
        const QList<AiConfirmedLinkMapping> mappings = instTrim.isEmpty() ? QList<AiConfirmedLinkMapping>() : confirmedByInst.value(instTrim);
        if (!mappings.isEmpty()) {
            QSet<QString> distinctTargets;
            for (const AiConfirmedLinkMapping& m : mappings) {
                if (!m.targetCanonicalKey.trimmed().isEmpty()) {
                    distinctTargets.insert(m.targetCanonicalKey.trimmed());
                }
            }
            if (distinctTargets.size() >= 2) {
                ambiguous = true;
                resolvedKey = mappings.first().targetCanonicalKey.trimmed();
                matchMethod = AiLinkMatchMethod::ConfirmedMapping;
                freshness = AiLinkFreshness::AmbiguousConflict;
                exclusionReason = QStringLiteral("excluded_ambiguous_mapping");
            } else if (distinctTargets.size() == 1) {
                resolvedKey = *distinctTargets.cbegin();
                matchMethod = AiLinkMatchMethod::ConfirmedMapping;
                const QString boundRev = mappings.first().boundRevisionId.trimmed();
                if (!boundRev.isEmpty() && !rec.revisionId.trimmed().isEmpty() && boundRev != rec.revisionId.trimmed()) {
                    freshness = AiLinkFreshness::StaleRevision;
                }
            }
        }

        if (resolvedKey.isEmpty() && !rec.canonicalKey.trimmed().isEmpty()) {
            const QString rawKey = rec.canonicalKey.trimmed();
            resolvedKey = normDict.contains(rawKey.toLower()) ? normDict.value(rawKey.toLower()) : rawKey;
            matchMethod = AiLinkMatchMethod::ExplicitKey;
        }

        if (resolvedKey.isEmpty() && !rec.displayName.trimmed().isEmpty()) {
            const QString dispLow = rec.displayName.trimmed().toLower();
            if (normDict.contains(dispLow)) {
                resolvedKey = normDict.value(dispLow);
                matchMethod = AiLinkMatchMethod::DictionaryAlias;
            }
        }

        if (resolvedKey.isEmpty()) {
            report.unmatchedRecords.append(rec);
            continue;
        }

        const QString srcTrim = rec.sourceId.trimmed();
        if (freshness == AiLinkFreshness::Current && !srcTrim.isEmpty() && config.expectedRevisionsBySourceId.contains(srcTrim)) {
            const QString expectedRev = config.expectedRevisionsBySourceId.value(srcTrim).trimmed();
            if (!expectedRev.isEmpty() && rec.revisionId.trimmed() != expectedRev) {
                freshness = AiLinkFreshness::StaleRevision;
            }
        }

        const QString foldedKey = AiReconciliationEngine::normalizeKey(resolvedKey);
        const QString groupKey = foldedKey.isEmpty() ? resolvedKey : foldedKey;
        AiCrossSourcePositionReport& pos = byKey[groupKey];
        Totals& sum = totals[groupKey];
        if (pos.canonicalKey.isEmpty()) pos.canonicalKey = resolvedKey;
        QString base;
        const double factor = AiReconciliationEngine::unitToBase(rec.unit, base);
        if (!sum.unitKnown && !rec.unit.trimmed().isEmpty()) {
            pos.unit = rec.unit.trimmed();
            sum.factor = factor;
            sum.base = base;
            sum.unitKnown = true;
        }

        bool included = true;
        QString reason = QStringLiteral("included_primary_instance");

        if (ambiguous) {
            included = false;
            reason = exclusionReason;
            pos.hasAmbiguity = true;
            pos.warnings.append(QStringLiteral("Ambiguous confirmed mapping for instance '%1'.").arg(instTrim));
        } else if (!instTrim.isEmpty()) {
            const QString dedupKey = QStringLiteral("%1|%2|%3|%4")
                .arg(static_cast<int>(rec.sourceKind))
                .arg(srcTrim, instTrim, groupKey);
            if (seenInstances.contains(dedupKey)) {
                included = false;
                reason = QStringLiteral("excluded_duplicate_instance");
                pos.excludedDuplicateCount++;
                if (qAbs(seenInstances.value(dedupKey) - rec.quantity * factor) > 1e-9) {
                    pos.warnings.append(QStringLiteral("Экземпляр «%1» передан повторно с другим количеством (%2 %3); учтена первая запись.")
                                            .arg(instTrim).arg(rec.quantity).arg(rec.unit));
                }
            } else {
                seenInstances.insert(dedupKey, rec.quantity * factor);
            }
        }

        if (included && rec.isXrefMirror && activePrimarySources.contains(rec.xrefOriginSourceId.trimmed())) {
            included = false;
            reason = QStringLiteral("excluded_xref_already_counted");
            pos.excludedXrefMirrorCount++;
        }

        if (freshness == AiLinkFreshness::StaleRevision) {
            pos.hasStaleBinding = true;
            pos.warnings.append(QStringLiteral("Stale revision binding for source '%1' (rev '%2').")
                                    .arg(srcTrim, rec.revisionId));
        }

        if (included) {
            sum.byKind[static_cast<int>(rec.sourceKind)][base] += rec.quantity * factor;
        }

        pos.provenance.append(AiQuantityExplanationItem{
            rec.sourceKind,
            rec.sourceId,
            rec.revisionId,
            rec.instanceKey,
            rec.quantity,
            rec.unit,
            included,
            reason,
            matchMethod,
            freshness
        });
    }

    for (auto it = byKey.begin(); it != byKey.end(); ++it) {
        AiCrossSourcePositionReport& pos = it.value();
        const Totals& sum = totals[it.key()];
        const auto totalOf = [&](AiSourceKind kind) { return sum.byKind.value(static_cast<int>(kind)).value(sum.base) / sum.factor; };
        pos.ifcTotal = totalOf(AiSourceKind::IfcElement);
        pos.dwgTotal = totalOf(AiSourceKind::DwgBlockInsert);
        pos.xlsxTotal = totalOf(AiSourceKind::XlsxRow);
        pos.pdfTotal = totalOf(AiSourceKind::PdfFragment);
        pos.sourceKindCount = int(sum.byKind.size());

        QList<double> present; // a total of 0 is a value: "5 and 0" is a contradiction
        QStringList otherUnits;
        for (auto k = sum.byKind.cbegin(); k != sum.byKind.cend(); ++k) {
            if (k->contains(sum.base)) present.append(k->value(sum.base) / sum.factor);
            for (auto u = k->cbegin(); u != k->cend(); ++u) {
                if (u.key() != sum.base) {
                    otherUnits << QStringLiteral("%1: %2 %3").arg(aiSourceKindToString(static_cast<AiSourceKind>(k.key())), QString::number(u.value(), 'g', 10), u.key());
                }
            }
        }
        if (!present.isEmpty()) {
            pos.reconciledQuantity = present.first();
            const auto mm = std::minmax_element(present.cbegin(), present.cend());
            if ((*mm.second - *mm.first) > config.quantityTolerance) {
                pos.hasQuantityMismatch = true;
                pos.warnings.append(QStringLiteral("Quantity mismatch across sources (min=%1, max=%2).")
                                        .arg(QString::number(*mm.first, 'g', 10), QString::number(*mm.second, 'g', 10)));
            }
        }
        if (!otherUnits.isEmpty()) {
            pos.hasQuantityMismatch = true;
            pos.warnings.append(QStringLiteral("Единицы несопоставимы с «%1», в итоги не вошло: %2.").arg(pos.unit, otherUnits.join(QStringLiteral("; "))));
        }
        if (pos.hasQuantityMismatch) report.mismatchCount++;
        if (pos.sourceKindCount == 1) {
            report.singleSourceCount++;
            pos.warnings.append(QStringLiteral("Позиция есть только в одном виде источников: сравнивать не с чем."));
        }

        if (pos.hasStaleBinding) report.staleBindingCount++;
        if (pos.hasAmbiguity) report.ambiguityCount++;
        report.positions.append(pos);
    }

    if (report.singleSourceCount > 0) {
        report.warnings << QStringLiteral("Позиций только в одном виде источников: %1. Для них совпадение не проверено.").arg(report.singleSourceCount);
    }
    if (!report.unmatchedRecords.isEmpty()) {
        report.warnings << QStringLiteral("Записей без ключа позиции: %1. Они не сопоставлены.").arg(report.unmatchedRecords.size());
    }
    report.positionCount = report.positions.size();
    report.ok = true;
    return report;
}
