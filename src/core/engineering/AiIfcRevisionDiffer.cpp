#include "engineering/AiIfcRevisionDiffer.h"

#include <QJsonArray>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace
{

QJsonObject vec3ToJson(const AiVec3d& v)
{
    return QJsonObject{
        {QStringLiteral("x"), v.x},
        {QStringLiteral("y"), v.y},
        {QStringLiteral("z"), v.z}
    };
}

QJsonArray intListToJson(const QList<int>& values)
{
    QJsonArray arr;
    for (int v : values) {
        arr.append(v);
    }
    return arr;
}

struct GroupedSide
{
    QMap<QString, const AiIfcIndexedElement*> uniqueByGlobalId;
    QSet<QString> duplicateGlobalIds;
};

GroupedSide groupSideByGlobalId(const AiIfcModelIndex& index,
                                  const QString& revisionSide,
                                  QList<AiIfcIdentityWarning>& warnings)
{
    GroupedSide out;
    QList<int> missingStepIds;
    QMap<QString, QList<const AiIfcIndexedElement*>> grouped;

    for (const AiIfcIndexedElement& el : index.elements()) {
        const QString gid = el.address.globalId.trimmed();
        if (gid.isEmpty()) {
            missingStepIds.append(el.address.stepId);
            continue;
        }
        grouped[gid].append(&el);
    }

    if (!missingStepIds.isEmpty()) {
        std::sort(missingStepIds.begin(), missingStepIds.end());
        AiIfcIdentityWarning warn;
        warn.code = QStringLiteral("missing_global_id");
        warn.revisionSide = revisionSide;
        warn.stepIds = missingStepIds;
        warn.message = QStringLiteral("Revision '%1' contains %2 element(s) without GlobalId.")
                           .arg(revisionSide)
                           .arg(missingStepIds.size());
        warnings.append(warn);
    }

    for (auto it = grouped.cbegin(); it != grouped.cend(); ++it) {
        const QString& gid = it.key();
        const QList<const AiIfcIndexedElement*>& matches = it.value();
        if (matches.size() == 1) {
            out.uniqueByGlobalId.insert(gid, matches.first());
        } else {
            out.duplicateGlobalIds.insert(gid);
            QList<int> stepIds;
            for (const AiIfcIndexedElement* el : matches) {
                stepIds.append(el->address.stepId);
            }
            std::sort(stepIds.begin(), stepIds.end());
            AiIfcIdentityWarning warn;
            warn.code = QStringLiteral("duplicate_global_id");
            warn.revisionSide = revisionSide;
            warn.globalId = gid;
            warn.stepIds = stepIds;
            warn.message = QStringLiteral("Duplicate GlobalId '%1' in '%2' revision (%3 instances); skipped to avoid overwrite.")
                               .arg(gid, revisionSide)
                               .arg(matches.size());
            warnings.append(warn);
        }
    }

    return out;
}

void appendQuantityDeltaIfChanged(const QString& name,
                                  const QString& unit,
                                  double oldVal,
                                  double newVal,
                                  double tol,
                                  QList<AiIfcQuantityDelta>& deltas)
{
    const double diff = newVal - oldVal;
    if (std::fabs(diff) > tol) {
        AiIfcQuantityDelta q;
        q.quantityName = name;
        q.oldValue = oldVal;
        q.newValue = newVal;
        q.delta = diff;
        q.unit = unit;
        deltas.append(q);
    }
}

} // namespace

QString aiIfcDiffChangeKindToString(AiIfcDiffChangeKind kind)
{
    switch (kind) {
    case AiIfcDiffChangeKind::Added:
        return QStringLiteral("added");
    case AiIfcDiffChangeKind::Removed:
        return QStringLiteral("removed");
    case AiIfcDiffChangeKind::Moved:
        return QStringLiteral("moved");
    case AiIfcDiffChangeKind::StoreyChanged:
        return QStringLiteral("storey_changed");
    case AiIfcDiffChangeKind::TypeChanged:
        return QStringLiteral("type_changed");
    case AiIfcDiffChangeKind::PropertyChanged:
        return QStringLiteral("property_changed");
    case AiIfcDiffChangeKind::QuantityChanged:
        return QStringLiteral("quantity_changed");
    }
    return QStringLiteral("unknown");
}

QJsonObject AiIfcPropertyDelta::toJson() const
{
    return QJsonObject{
        {QStringLiteral("key"), key},
        {QStringLiteral("old_value"), oldValue},
        {QStringLiteral("new_value"), newValue}
    };
}

QJsonObject AiIfcQuantityDelta::toJson() const
{
    return QJsonObject{
        {QStringLiteral("quantity_name"), quantityName},
        {QStringLiteral("old_value"), oldValue},
        {QStringLiteral("new_value"), newValue},
        {QStringLiteral("delta"), delta},
        {QStringLiteral("unit"), unit}
    };
}

QJsonObject AiIfcIdentityWarning::toJson() const
{
    return QJsonObject{
        {QStringLiteral("code"), code},
        {QStringLiteral("revision_side"), revisionSide},
        {QStringLiteral("global_id"), globalId},
        {QStringLiteral("step_ids"), intListToJson(stepIds)},
        {QStringLiteral("message"), message}
    };
}

QJsonObject AiIfcDiffEntry::toJson() const
{
    QJsonArray kindsJson;
    for (AiIfcDiffChangeKind k : changeKinds) {
        kindsJson.append(aiIfcDiffChangeKindToString(k));
    }
    QJsonArray propJson;
    for (const AiIfcPropertyDelta& p : propertyDeltas) {
        propJson.append(p.toJson());
    }
    QJsonArray qtyJson;
    for (const AiIfcQuantityDelta& q : quantityDeltas) {
        qtyJson.append(q.toJson());
    }

    QJsonObject obj{
        {QStringLiteral("global_id"), globalId},
        {QStringLiteral("ifc_class"), ifcClass},
        {QStringLiteral("name"), name},
        {QStringLiteral("primary_kind"), aiIfcDiffChangeKindToString(primaryKind)},
        {QStringLiteral("change_kinds"), kindsJson},
        {QStringLiteral("step_id_renumbered"), stepIdRenumbered},
        {QStringLiteral("old_origin_m"), vec3ToJson(oldOriginMeters)},
        {QStringLiteral("new_origin_m"), vec3ToJson(newOriginMeters)},
        {QStringLiteral("move_distance_m"), moveDistanceMeters},
        {QStringLiteral("old_storey"), oldStorey},
        {QStringLiteral("new_storey"), newStorey},
        {QStringLiteral("old_type"), oldType},
        {QStringLiteral("new_type"), newType},
        {QStringLiteral("property_deltas"), propJson},
        {QStringLiteral("quantity_deltas"), qtyJson}
    };
    if (hasOldAddress) {
        obj.insert(QStringLiteral("old_address"), oldAddress.toJson());
    }
    if (hasNewAddress) {
        obj.insert(QStringLiteral("new_address"), newAddress.toJson());
    }
    return obj;
}

QJsonObject AiIfcDiffReport::toJson() const
{
    QJsonArray entriesJson;
    for (const AiIfcDiffEntry& e : entries) {
        entriesJson.append(e.toJson());
    }
    QJsonArray warningsJson;
    for (const AiIfcIdentityWarning& w : identityWarnings) {
        warningsJson.append(w.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error_message"), errorMessage},
        {QStringLiteral("old_file_id"), oldFileId},
        {QStringLiteral("old_revision_id"), oldRevisionId},
        {QStringLiteral("new_file_id"), newFileId},
        {QStringLiteral("new_revision_id"), newRevisionId},
        {QStringLiteral("matched_count"), matchedCount},
        {QStringLiteral("unchanged_count"), unchangedCount},
        {QStringLiteral("step_renumbered_count"), stepRenumberedCount},
        {QStringLiteral("added_count"), addedCount},
        {QStringLiteral("removed_count"), removedCount},
        {QStringLiteral("moved_count"), movedCount},
        {QStringLiteral("storey_changed_count"), storeyChangedCount},
        {QStringLiteral("type_changed_count"), typeChangedCount},
        {QStringLiteral("property_changed_count"), propertyChangedCount},
        {QStringLiteral("quantity_changed_count"), quantityChangedCount},
        {QStringLiteral("entries"), entriesJson},
        {QStringLiteral("identity_warnings"), warningsJson}
    };
}

AiIfcDiffReport AiIfcRevisionDiffer::compare(const AiIfcModelIndex& oldRev,
                                             const AiIfcModelIndex& newRev,
                                             const AiIfcDiffOptions& options)
{
    AiIfcDiffReport report;
    report.oldFileId = oldRev.fileId();
    report.oldRevisionId = oldRev.revisionId();
    report.newFileId = newRev.fileId();
    report.newRevisionId = newRev.revisionId();

    if (!oldRev.isOk() || !newRev.isOk()) {
        report.ok = false;
        report.errorMessage = QStringLiteral("Both IFC revisions must be loaded successfully before diffing (old=%1, new=%2).")
                                  .arg(oldRev.isOk() ? QStringLiteral("ok") : oldRev.diagnostics().errorMessage,
                                       newRev.isOk() ? QStringLiteral("ok") : newRev.diagnostics().errorMessage);
        return report;
    }

    const GroupedSide oldGrouped = groupSideByGlobalId(oldRev, QStringLiteral("old"), report.identityWarnings);
    const GroupedSide newGrouped = groupSideByGlobalId(newRev, QStringLiteral("new"), report.identityWarnings);

    QSet<QString> allKeys;
    for (auto it = oldGrouped.uniqueByGlobalId.cbegin(); it != oldGrouped.uniqueByGlobalId.cend(); ++it) {
        allKeys.insert(it.key());
    }
    for (auto it = newGrouped.uniqueByGlobalId.cbegin(); it != newGrouped.uniqueByGlobalId.cend(); ++it) {
        allKeys.insert(it.key());
    }

    QStringList sortedIds = allKeys.values();
    std::sort(sortedIds.begin(), sortedIds.end());

    for (const QString& gid : sortedIds) {
        // Never pair a unique GlobalId on one side against an ambiguous duplicate GlobalId on the other side
        if (oldGrouped.duplicateGlobalIds.contains(gid) || newGrouped.duplicateGlobalIds.contains(gid)) {
            continue;
        }

        const AiIfcIndexedElement* oldEl = oldGrouped.uniqueByGlobalId.value(gid, nullptr);
        const AiIfcIndexedElement* newEl = newGrouped.uniqueByGlobalId.value(gid, nullptr);

        if (!oldEl && newEl) {
            AiIfcDiffEntry entry;
            entry.globalId = gid;
            entry.ifcClass = newEl->ifcClass;
            entry.name = newEl->name;
            entry.changeKinds.append(AiIfcDiffChangeKind::Added);
            entry.primaryKind = AiIfcDiffChangeKind::Added;
            entry.hasNewAddress = true;
            entry.newAddress = newEl->address;
            entry.newOriginMeters = newEl->worldOriginMeters;
            entry.newStorey = newEl->storeyName;
            entry.newType = newEl->typeName;
            report.addedCount++;
            report.entries.append(entry);
            continue;
        }

        if (oldEl && !newEl) {
            AiIfcDiffEntry entry;
            entry.globalId = gid;
            entry.ifcClass = oldEl->ifcClass;
            entry.name = oldEl->name;
            entry.changeKinds.append(AiIfcDiffChangeKind::Removed);
            entry.primaryKind = AiIfcDiffChangeKind::Removed;
            entry.hasOldAddress = true;
            entry.oldAddress = oldEl->address;
            entry.oldOriginMeters = oldEl->worldOriginMeters;
            entry.oldStorey = oldEl->storeyName;
            entry.oldType = oldEl->typeName;
            report.removedCount++;
            report.entries.append(entry);
            continue;
        }

        if (!oldEl || !newEl) {
            continue;
        }

        report.matchedCount++;
        const bool stepRenumbered = (oldEl->address.stepId != newEl->address.stepId);
        if (stepRenumbered) {
            report.stepRenumberedCount++;
        }

        AiIfcDiffEntry entry;
        entry.globalId = gid;
        entry.ifcClass = newEl->ifcClass;
        entry.name = newEl->name.isEmpty() ? oldEl->name : newEl->name;
        entry.hasOldAddress = true;
        entry.oldAddress = oldEl->address;
        entry.hasNewAddress = true;
        entry.newAddress = newEl->address;
        entry.oldOriginMeters = oldEl->worldOriginMeters;
        entry.newOriginMeters = newEl->worldOriginMeters;
        entry.oldStorey = oldEl->storeyName;
        entry.newStorey = newEl->storeyName;
        entry.oldType = oldEl->typeName;
        entry.newType = newEl->typeName;
        entry.stepIdRenumbered = stepRenumbered;

        const double dx = newEl->worldOriginMeters.x - oldEl->worldOriginMeters.x;
        const double dy = newEl->worldOriginMeters.y - oldEl->worldOriginMeters.y;
        const double dz = newEl->worldOriginMeters.z - oldEl->worldOriginMeters.z;
        entry.moveDistanceMeters = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (entry.moveDistanceMeters > options.positionTolMeters) {
            entry.changeKinds.append(AiIfcDiffChangeKind::Moved);
        }

        if (oldEl->storeyName != newEl->storeyName) {
            entry.changeKinds.append(AiIfcDiffChangeKind::StoreyChanged);
        }

        if (oldEl->typeName != newEl->typeName || oldEl->ifcClass != newEl->ifcClass) {
            entry.changeKinds.append(AiIfcDiffChangeKind::TypeChanged);
        }

        if (options.trackPropertyChanges) {
            const QMap<QString, QString> oldProps = oldEl->effectiveProperties();
            const QMap<QString, QString> newProps = newEl->effectiveProperties();
            QSet<QString> propKeys;
            for (auto it = oldProps.cbegin(); it != oldProps.cend(); ++it) {
                propKeys.insert(it.key());
            }
            for (auto it = newProps.cbegin(); it != newProps.cend(); ++it) {
                propKeys.insert(it.key());
            }
            QStringList sortedPropKeys = propKeys.values();
            std::sort(sortedPropKeys.begin(), sortedPropKeys.end());
            for (const QString& key : sortedPropKeys) {
                const QString oldVal = oldProps.value(key);
                const QString newVal = newProps.value(key);
                if (oldVal != newVal) {
                    entry.propertyDeltas.append(AiIfcPropertyDelta{key, oldVal, newVal});
                }
            }
            if (!entry.propertyDeltas.isEmpty()) {
                entry.changeKinds.append(AiIfcDiffChangeKind::PropertyChanged);
            }
        }

        if (options.trackQuantityChanges) {
            appendQuantityDeltaIfChanged(QStringLiteral("length_m"), QStringLiteral("m"),
                                         oldEl->lengthM, newEl->lengthM, options.quantityTol, entry.quantityDeltas);
            appendQuantityDeltaIfChanged(QStringLiteral("area_m2"), QStringLiteral("m2"),
                                         oldEl->areaM2, newEl->areaM2, options.quantityTol, entry.quantityDeltas);
            appendQuantityDeltaIfChanged(QStringLiteral("volume_m3"), QStringLiteral("m3"),
                                         oldEl->volumeM3, newEl->volumeM3, options.quantityTol, entry.quantityDeltas);
            appendQuantityDeltaIfChanged(QStringLiteral("weight_kg"), QStringLiteral("kg"),
                                         oldEl->weightKg, newEl->weightKg, options.quantityTol, entry.quantityDeltas);
            if (!entry.quantityDeltas.isEmpty()) {
                entry.changeKinds.append(AiIfcDiffChangeKind::QuantityChanged);
            }
        }

        if (entry.changeKinds.isEmpty()) {
            report.unchangedCount++;
            continue;
        }

        entry.primaryKind = entry.changeKinds.first();
        for (AiIfcDiffChangeKind kind : entry.changeKinds) {
            switch (kind) {
            case AiIfcDiffChangeKind::Moved:
                report.movedCount++;
                break;
            case AiIfcDiffChangeKind::StoreyChanged:
                report.storeyChangedCount++;
                break;
            case AiIfcDiffChangeKind::TypeChanged:
                report.typeChangedCount++;
                break;
            case AiIfcDiffChangeKind::PropertyChanged:
                report.propertyChangedCount++;
                break;
            case AiIfcDiffChangeKind::QuantityChanged:
                report.quantityChangedCount++;
                break;
            default:
                break;
            }
        }
        report.entries.append(entry);
    }

    report.ok = true;
    return report;
}
