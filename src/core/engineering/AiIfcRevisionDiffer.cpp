#include "engineering/AiIfcRevisionDiffer.h"

#include "engineering/AiIfcGeometryProvider.h"
#include "engineering/AiSolidMesh.h"

#include <QJsonArray>
#include <QMap>
#include <QPair>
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

/// Angle of the rotation that takes the old axes to the new ones.
double rotationBetween(const AiMat4d& a, const AiMat4d& b)
{
    double trace = 0.0;
    double worst = 0.0;
    for (int c = 0; c < 3; ++c) {
        for (int r = 0; r < 3; ++r) {
            trace += a.m[r][c] * b.m[r][c];
            worst = std::max(worst, std::fabs(a.m[r][c] - b.m[r][c]));
        }
    }
    if (worst < 1e-5) return 0.0; // rounding of the written directions
    return std::acos(std::clamp((trace - 1.0) * 0.5, -1.0, 1.0)) * 180.0 / 3.14159265358979323846;
}

/// Numbers that describe the body in the coordinates of its element, so that a pure move does not count as a new shape.
struct Fingerprint
{
    AiAabb3d box;
    double volume = 0.0;
    double area = 0.0;
    AiVec3d centre; // of the surface: shows an opening that only moved along the wall
};

Fingerprint fingerprint(const AiIfcElementGeometry& g, const AiMat4d& world)
{
    Fingerprint f;
    const AiVec3d o = world.origin();
    auto local = [&](const AiVec3d& p) {
        const AiVec3d d = AiSolid::sub(p, o);
        return AiVec3d{d.x * world.m[0][0] + d.y * world.m[1][0] + d.z * world.m[2][0],
                       d.x * world.m[0][1] + d.y * world.m[1][1] + d.z * world.m[2][1],
                       d.x * world.m[0][2] + d.y * world.m[1][2] + d.z * world.m[2][2]};
    };
    f.volume = g.netVolumeM3;
    for (const AiFace3d& face : g.solidFaces) {
        AiVec3d a;
        for (int i = 0; i < face.vertices.size(); ++i) {
            const AiVec3d p = local(face.vertices.at(i));
            f.box.includePoint(p);
            if (i == 0) { a = p; continue; }
            if (i + 1 >= face.vertices.size()) continue;
            const AiVec3d b = p, c = local(face.vertices.at(i + 1));
            const double t = 0.5 * AiSolid::length(AiSolid::cross(AiSolid::sub(b, a), AiSolid::sub(c, a)));
            f.area += t;
            f.centre = AiSolid::add(f.centre, AiSolid::mul(AiSolid::add(a, AiSolid::add(b, c)), t / 3.0));
        }
    }
    if (f.area > 0.0) f.centre = AiSolid::mul(f.centre, 1.0 / f.area);
    return f;
}

QString describeChange(const Fingerprint& a, const Fingerprint& b, double tol)
{
    auto sizes = [](const Fingerprint& f) {
        return QStringLiteral("%1 x %2 x %3").arg(f.box.max.x - f.box.min.x, 0, 'f', 3).arg(f.box.max.y - f.box.min.y, 0, 'f', 3)
            .arg(f.box.max.z - f.box.min.z, 0, 'f', 3);
    };
    const double box = std::max(AiSolid::length(AiSolid::sub(a.box.min, b.box.min)), AiSolid::length(AiSolid::sub(a.box.max, b.box.max)));
    if (box > tol) {
        const QString sa = sizes(a), sb = sizes(b);
        return sa == sb ? QStringLiteral("тело сдвинуто относительно своей точки вставки на %1 м").arg(box, 0, 'f', 3)
                        : QStringLiteral("габариты тела: %1 → %2 м").arg(sa, sb);
    }
    if (std::fabs(a.volume - b.volume) > 1e-4 + 1e-6 * std::fabs(a.volume)) {
        return QStringLiteral("объём тела: %1 → %2 м³").arg(a.volume, 0, 'f', 4).arg(b.volume, 0, 'f', 4);
    }
    if (std::fabs(a.area - b.area) > 1e-3 + 1e-6 * a.area) {
        return QStringLiteral("поверхность тела: %1 → %2 м²").arg(a.area, 0, 'f', 3).arg(b.area, 0, 'f', 3);
    }
    if (AiSolid::length(AiSolid::sub(a.centre, b.centre)) > 1e-4) {
        return QStringLiteral("форма тела или положение проёмов");
    }
    return {};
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
    case AiIfcDiffChangeKind::Rotated:
        return QStringLiteral("rotated");
    case AiIfcDiffChangeKind::GeometryChanged:
        return QStringLiteral("geometry_changed");
    }
    return QStringLiteral("unknown");
}

QJsonObject AiIfcPropertyDelta::toJson() const
{
    return QJsonObject{
        {QStringLiteral("key"), key},
        {QStringLiteral("property_set"), propertySet},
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
        {QStringLiteral("rotation_deg"), rotationDegrees},
        {QStringLiteral("geometry_change"), geometryChange},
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
        {QStringLiteral("rotated_count"), rotatedCount},
        {QStringLiteral("geometry_changed_count"), geometryChangedCount},
        {QStringLiteral("geometry_not_compared_count"), geometryNotComparedCount},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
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

    AiIfcGeometryProviderReport oldGeom, newGeom;
    if (options.trackGeometryChanges) {
        oldGeom = AiIfcGeometryProvider::extractFromIfcFile({}, oldRev);
        newGeom = AiIfcGeometryProvider::extractFromIfcFile({}, newRev);
    }
    QMap<QString, int> notCompared;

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
        entry.rotationDegrees = rotationBetween(oldEl->worldMatrix, newEl->worldMatrix);
        if (entry.rotationDegrees > 0.0) entry.changeKinds.append(AiIfcDiffChangeKind::Rotated);

        const AiIfcElementGeometry* og = oldGeom.findByStepId(oldEl->address.stepId);
        const AiIfcElementGeometry* ng = newGeom.findByStepId(newEl->address.stepId);
        if (og && ng) {
            const auto missing = [](const AiIfcElementGeometry* g) { return g->accuracy == AiIfcGeometryAccuracy::MissingRepresentation; };
            if (missing(og) != missing(ng)) {
                entry.geometryChange = missing(og) ? QStringLiteral("у элемента появилась геометрия") : QStringLiteral("у элемента больше нет геометрии");
            } else if (!missing(og)) {
                if (og->accuracy != AiIfcGeometryAccuracy::UnsupportedRepresentation && ng->accuracy != AiIfcGeometryAccuracy::UnsupportedRepresentation) {
                    entry.geometryChange = describeChange(fingerprint(*og, oldEl->worldMatrix), fingerprint(*ng, newEl->worldMatrix), options.positionTolMeters);
                } else {
                    report.geometryNotComparedCount++;
                    notCompared[newEl->ifcClass]++;
                }
            }
            if (!entry.geometryChange.isEmpty()) entry.changeKinds.append(AiIfcDiffChangeKind::GeometryChanged);
        }

        if (oldEl->storeyName != newEl->storeyName) {
            entry.changeKinds.append(AiIfcDiffChangeKind::StoreyChanged);
        }

        if (oldEl->typeName != newEl->typeName || oldEl->ifcClass != newEl->ifcClass) {
            entry.changeKinds.append(AiIfcDiffChangeKind::TypeChanged);
        }

        if (options.trackPropertyChanges) {
            // Keyed by set and name: the same name in another set is another property. Instance values override type values.
            using Key = QPair<QString, QString>;
            const auto effective = [](const AiIfcIndexedElement& e) {
                QMap<Key, QString> out;
                for (const auto* sets : {&e.typePropertySets, &e.propertySets}) {
                    for (auto set = sets->cbegin(); set != sets->cend(); ++set) {
                        for (auto p = set.value().cbegin(); p != set.value().cend(); ++p) out.insert(Key(set.key(), p.key()), p.value());
                    }
                }
                return out;
            };
            const QMap<Key, QString> oldProps = effective(*oldEl);
            const QMap<Key, QString> newProps = effective(*newEl);
            QMap<Key, QString> all = oldProps;
            all.insert(newProps);
            for (auto it = all.cbegin(); it != all.cend(); ++it) {
                const QString oldVal = oldProps.value(it.key());
                const QString newVal = newProps.value(it.key());
                if (oldVal != newVal) {
                    entry.propertyDeltas.append(AiIfcPropertyDelta{it.key().second, oldVal, newVal, it.key().first});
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
            case AiIfcDiffChangeKind::Rotated:
                report.rotatedCount++;
                break;
            case AiIfcDiffChangeKind::GeometryChanged:
                report.geometryChangedCount++;
                break;
            default:
                break;
            }
        }
        report.entries.append(entry);
    }

    if (!notCompared.isEmpty()) {
        QStringList parts;
        for (auto it = notCompared.cbegin(); it != notCompared.cend(); ++it) parts << QStringLiteral("%1 x %2").arg(it.key()).arg(it.value());
        report.warnings << QStringLiteral("Тела этих элементов не поддерживаются и не сравнивались: %1.").arg(parts.join(QStringLiteral(", ")));
    }
    const QSet<QString> ambiguous = oldGrouped.duplicateGlobalIds + newGrouped.duplicateGlobalIds;
    if (!ambiguous.isEmpty()) {
        report.warnings << QStringLiteral("GlobalId повторяется у нескольких элементов, они пропущены при сравнении: %1 (%2).")
                               .arg(ambiguous.size()).arg(QStringList(ambiguous.cbegin(), ambiguous.cend()).mid(0, 5).join(QStringLiteral(", ")));
    }
    const int withoutId = int(std::count_if(report.identityWarnings.cbegin(), report.identityWarnings.cend(),
                                            [](const AiIfcIdentityWarning& w) { return w.code == QLatin1String("missing_global_id"); }));
    if (withoutId > 0) report.warnings << QStringLiteral("Есть элементы без GlobalId, они пропущены при сравнении.");

    report.ok = true;
    return report;
}
