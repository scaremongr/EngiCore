#include "engineering/AiIfcGeometryProvider.h"
#include "AiToolCancellation.h"

#include "engineering/AiIfcShapeReader.h"
#include "engineering/AiIfcStepFile.h"
#include "engineering/AiSolidMesh.h"

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace
{
struct StyleRgb { double r = 0.0, g = 0.0, b = 0.0; bool valid = false; };

StyleRgb surfaceStyleRgb(const AiStepFile& file, int styleId, int depth = 0)
{
    const AiStepRecord* s = file.find(styleId);
    if (!s || depth > 5) return {};
    if (s->type == QLatin1String("IFCCOLOURRGB")) {
        auto c = [s](int i) { return qBound(0.0, AiStepFile::number(s->arg(i)), 1.0); };
        return StyleRgb{c(1), c(2), c(3), true};
    }
    QList<int> next;
    if (s->type.startsWith(QLatin1String("IFCSURFACESTYLESHADING")) || s->type == QLatin1String("IFCSURFACESTYLERENDERING")) {
        next << AiStepFile::ref(s->arg(0));
    } else if (s->type == QLatin1String("IFCSURFACESTYLE")) {
        next = AiStepFile::refs(s->arg(2));
    } else if (s->type == QLatin1String("IFCPRESENTATIONSTYLEASSIGNMENT")) {
        next = AiStepFile::refs(s->arg(0));
    }
    for (int id : next) {
        const StyleRgb rgb = surfaceStyleRgb(file, id, depth + 1);
        if (rgb.valid) return rgb;
    }
    return {};
}

QHash<int, StyleRgb> itemColours(const AiStepFile& file)
{
    QHash<int, StyleRgb> map;
    for (int id : file.order) {
        const AiStepRecord* r = file.find(id);
        if (r->type != QLatin1String("IFCSTYLEDITEM")) continue;
        const int target = AiStepFile::ref(r->arg(0));
        if (target <= 0) continue;
        for (int sid : AiStepFile::refs(r->arg(1))) {
            const StyleRgb rgb = surfaceStyleRgb(file, sid);
            if (rgb.valid) { map.insert(target, rgb); break; }
        }
    }
    return map;
}

/// The representation that describes the body: Body first, then the other solid ones, a bounding box last.
const AiStepRecord* bodyRepresentation(const AiStepFile& file, const AiStepRecord& product, QString& note)
{
    const AiStepRecord* shape = file.find(product.arg(6));
    const QList<int> reps = shape ? AiStepFile::refs(shape->arg(2)) : QList<int>{};
    if (reps.isEmpty()) { note = QStringLiteral("no_shape_representation"); return nullptr; }
    const AiStepRecord* best = nullptr;
    int bestRank = 100;
    for (int id : reps) {
        const AiStepRecord* r = file.find(id);
        if (!r || r->args.size() < 4) continue;
        const QString ident = AiStepFile::text(r->args.at(1)).toLower(), type = AiStepFile::text(r->args.at(2)).toLower();
        int rank = 3; // no identifier, or an unknown one
        if (ident == QLatin1String("body")) rank = 0;
        else if (ident.startsWith(QLatin1String("body")) || ident == QLatin1String("facetation") || ident == QLatin1String("tessellation")) rank = 1;
        else if (ident == QLatin1String("surface") || ident == QLatin1String("reference")) rank = 4;
        else if (ident == QLatin1String("box") || type == QLatin1String("boundingbox")) rank = 5;
        else if (ident == QLatin1String("axis") || ident == QLatin1String("footprint") || ident == QLatin1String("plan") || ident == QLatin1String("annotation") ||
                 ident == QLatin1String("profile") || ident == QLatin1String("cog") || ident == QLatin1String("clearance") || ident == QLatin1String("lighting") ||
                 type.startsWith(QLatin1String("curve")) || type.startsWith(QLatin1String("geometriccurveset")) || type.startsWith(QLatin1String("annotation")))
            rank = 10;
        if (rank < bestRank) { best = r; bestRank = rank; }
    }
    if (bestRank >= 10) {
        note = best ? QStringLiteral("no_body_representation") : QStringLiteral("invalid_shape_representation");
        return nullptr;
    }
    return best;
}

QString joinCounts(const QMap<QString, int>& counts)
{
    QStringList parts;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) parts << QStringLiteral("%1 x %2").arg(it.key()).arg(it.value());
    return parts.join(QStringLiteral(", "));
}
} // namespace

QString aiIfcGeometryAccuracyToString(AiIfcGeometryAccuracy accuracy)
{
    switch (accuracy) {
    case AiIfcGeometryAccuracy::ExactSubset:
        return QStringLiteral("exact_subset");
    case AiIfcGeometryAccuracy::ApproximatedBounding:
        return QStringLiteral("approximated_bounding");
    case AiIfcGeometryAccuracy::UnsupportedRepresentation:
        return QStringLiteral("unsupported_representation");
    case AiIfcGeometryAccuracy::MissingRepresentation:
        return QStringLiteral("missing_representation");
    }
    return QStringLiteral("unknown");
}

void AiAabb3d::includePoint(const AiVec3d& p)
{
    if (!valid) {
        valid = true;
        min = p;
        max = p;
        return;
    }
    min.x = std::min(min.x, p.x);
    min.y = std::min(min.y, p.y);
    min.z = std::min(min.z, p.z);
    max.x = std::max(max.x, p.x);
    max.y = std::max(max.y, p.y);
    max.z = std::max(max.z, p.z);
}

void AiAabb3d::includeBox(const AiAabb3d& other)
{
    if (!other.valid) {
        return;
    }
    includePoint(other.min);
    includePoint(other.max);
}

double AiAabb3d::volumeM3() const
{
    if (!valid) {
        return 0.0;
    }
    return std::max(0.0, max.x - min.x)
         * std::max(0.0, max.y - min.y)
         * std::max(0.0, max.z - min.z);
}

bool AiAabb3d::intersects(const AiAabb3d& other, double tol) const
{
    if (!valid || !other.valid) {
        return false;
    }
    return (min.x <= other.max.x + tol && max.x + tol >= other.min.x)
        && (min.y <= other.max.y + tol && max.y + tol >= other.min.y)
        && (min.z <= other.max.z + tol && max.z + tol >= other.min.z);
}

bool AiAabb3d::intersectsXY(const AiAabb3d& other, double tol) const
{
    if (!valid || !other.valid) {
        return false;
    }
    return (min.x <= other.max.x + tol && max.x + tol >= other.min.x)
        && (min.y <= other.max.y + tol && max.y + tol >= other.min.y);
}

AiAabb3d AiAabb3d::intersection(const AiAabb3d& other) const
{
    AiAabb3d out;
    if (!intersects(other)) {
        return out;
    }
    out.min = {
        std::max(min.x, other.min.x),
        std::max(min.y, other.min.y),
        std::max(min.z, other.min.z)
    };
    out.max = {
        std::min(max.x, other.max.x),
        std::min(max.y, other.max.y),
        std::min(max.z, other.max.z)
    };
    out.valid = (out.max.x >= out.min.x && out.max.y >= out.min.y && out.max.z >= out.min.z);
    return out;
}

bool AiAabb3d::containsBox(const AiAabb3d& inner, double tol) const
{
    if (!valid || !inner.valid) {
        return false;
    }
    return inner.min.x >= min.x - tol && inner.max.x <= max.x + tol
        && inner.min.y >= min.y - tol && inner.max.y <= max.y + tol
        && inner.min.z >= min.z - tol && inner.max.z <= max.z + tol;
}

QJsonObject AiAabb3d::toJson() const
{
    return QJsonObject{
        {QStringLiteral("valid"), valid},
        {QStringLiteral("min"), QJsonObject{{QStringLiteral("x"), min.x}, {QStringLiteral("y"), min.y}, {QStringLiteral("z"), min.z}}},
        {QStringLiteral("max"), QJsonObject{{QStringLiteral("x"), max.x}, {QStringLiteral("y"), max.y}, {QStringLiteral("z"), max.z}}}
    };
}

QJsonObject AiIfcGeometryOpeningCut::toJson() const
{
    return QJsonObject{
        {QStringLiteral("opening_step_id"), openingStepId},
        {QStringLiteral("opening_global_id"), openingGlobalId},
        {QStringLiteral("subtracted"), subtracted},
        {QStringLiteral("world_box"), worldBox.toJson()},
        {QStringLiteral("cut_volume_m3"), cutVolumeM3}
    };
}

QJsonObject AiIfcElementGeometry::toJson() const
{
    QJsonArray openArr;
    for (const AiIfcGeometryOpeningCut& c : openings) {
        openArr.append(c.toJson());
    }
    return QJsonObject{
        {QStringLiteral("address"), address.toJson()},
        {QStringLiteral("ifc_class"), ifcClass},
        {QStringLiteral("name"), name},
        {QStringLiteral("representation_type"), representationType},
        {QStringLiteral("accuracy"), aiIfcGeometryAccuracyToString(accuracy)},
        {QStringLiteral("is_opening_void"), isOpeningVoid},
        {QStringLiteral("is_mapped_reuse"), isMappedReuse},
        {QStringLiteral("mapped_source_step_id"), mappedSourceStepId},
        {QStringLiteral("has_fallback_placement_marker"), hasFallbackPlacementMarker},
        {QStringLiteral("world_bounds"), worldBounds.toJson()},
        {QStringLiteral("gross_volume_m3"), grossVolumeM3},
        {QStringLiteral("openings_volume_m3"), openingsVolumeM3},
        {QStringLiteral("net_volume_m3"), netVolumeM3},
        {QStringLiteral("has_solid"), hasSolid},
        {QStringLiteral("openings"), openArr},
        {QStringLiteral("approximation_note"), approximationNote}
    };
}

const AiIfcElementGeometry* AiIfcGeometryProviderReport::findByStepId(int stepId) const
{
    const auto it = stepIdToGeomIndex.constFind(stepId);
    if (it == stepIdToGeomIndex.constEnd()) {
        return nullptr;
    }
    return &geometries.at(it.value());
}

const AiIfcElementGeometry* AiIfcGeometryProviderReport::findByGlobalId(const QString& globalId) const
{
    const auto it = globalIdToGeomIndex.constFind(globalId);
    if (it == globalIdToGeomIndex.constEnd()) {
        return nullptr;
    }
    return &geometries.at(it.value());
}

QJsonObject AiIfcGeometryProviderReport::industrialCoverageAssessment() const
{
    const int total = geometries.size();
    const double unsupportedRatio = (total > 0) ? (static_cast<double>(unsupportedCount) / total) : 0.0;
    return QJsonObject{
        {QStringLiteral("builtin_subset_provider"), QJsonObject{
            {QStringLiteral("supported_representations"), QJsonArray{
                QStringLiteral("IFCEXTRUDEDAREASOLID, tapered; IFCREVOLVEDAREASOLID; IFCSWEPTDISKSOLID"),
                QStringLiteral("all standard profiles, voids, composite and derived profiles; arcs and splines"),
                QStringLiteral("IFCMAPPEDITEM with uniform and non-uniform scale"),
                QStringLiteral("IFCBOOLEANRESULT / IFCBOOLEANCLIPPINGRESULT / IFCCSGSOLID with half spaces and CSG primitives"),
                QStringLiteral("IFCFACETEDBREP, tessellated face sets, surface models, planar IFCADVANCEDBREP"),
                QStringLiteral("IFCRELVOIDSELEMENT opening subtraction by the real shape"),
                QStringLiteral("IFCBOUNDINGBOX (approximation)")
            }},
            {QStringLiteral("exact_count"), exactCount},
            {QStringLiteral("approximated_count"), approximatedCount},
            {QStringLiteral("unsupported_count"), unsupportedCount},
            {QStringLiteral("missing_count"), missingCount},
            {QStringLiteral("binary_overhead_mb"), 0.0}
        }},
        {QStringLiteral("external_library_option"), QJsonObject{
            {QStringLiteral("candidate"), QStringLiteral("IfcOpenShell + OpenCASCADE (LGPL)")},
            {QStringLiteral("gains"), QStringLiteral("Curved faces of IFCADVANCEDBREP (NURBS, cylinders), surface sweeps")},
            {QStringLiteral("estimated_footprint_mb"), 65.0},
            {QStringLiteral("upgrade_trigger"), QStringLiteral("Trigger upgrade when unsupported_ratio > 0.15 on target BIM projects or exact curved Boolean clash precision is required.")},
            {QStringLiteral("current_unsupported_ratio"), unsupportedRatio},
            {QStringLiteral("upgrade_recommended"), unsupportedRatio > 0.15}
        }}
    };
}

namespace
{
QJsonObject countsToJson(const QMap<QString, int>& counts)
{
    QJsonObject o;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) o.insert(it.key(), it.value());
    return o;
}
} // namespace

QStringList AiIfcGeometryProviderReport::warnings() const
{
    QStringList out;
    if (!unsupportedByClass.isEmpty()) {
        out << QStringLiteral("Геометрия не поддерживается, элементы не учтены: %1 (%2).")
                   .arg(joinCounts(unsupportedByClass), QStringList(unsupportedNotes.cbegin(), unsupportedNotes.cend()).join(QStringLiteral(", ")));
    }
    if (!approximatedByClass.isEmpty()) {
        out << QStringLiteral("Геометрия прочитана приближённо: %1 (%2).")
                   .arg(joinCounts(approximatedByClass), QStringList(approximatedNotes.cbegin(), approximatedNotes.cend()).join(QStringLiteral(", ")));
    }
    if (openingsNotSubtractedCount > 0) {
        out << QStringLiteral("Проёмы не вычтены из своих элементов: %1.").arg(openingsNotSubtractedCount);
    }
    return out;
}

QJsonObject AiIfcGeometryProviderReport::toJson() const
{
    QJsonArray arr;
    for (const AiIfcElementGeometry& g : geometries) {
        arr.append(g.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error_message"), errorMessage},
        {QStringLiteral("exact_count"), exactCount},
        {QStringLiteral("approximated_count"), approximatedCount},
        {QStringLiteral("unsupported_count"), unsupportedCount},
        {QStringLiteral("missing_count"), missingCount},
        {QStringLiteral("mapped_reuse_count"), mappedReuseCount},
        {QStringLiteral("openings_subtracted_count"), openingsSubtractedCount},
        {QStringLiteral("unsupported_by_class"), countsToJson(unsupportedByClass)},
        {QStringLiteral("approximated_by_class"), countsToJson(approximatedByClass)},
        {QStringLiteral("missing_by_class"), countsToJson(missingByClass)},
        {QStringLiteral("openings_not_subtracted_count"), openingsNotSubtractedCount},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings())},
        {QStringLiteral("geometries"), arr},
        {QStringLiteral("industrial_coverage_assessment"), industrialCoverageAssessment()}
    };
}

AiIfcGeometryProviderReport AiIfcGeometryProvider::extractFromIfcFile(const QString& filePath,
                                                                      const AiIfcModelIndex& index)
{
    Q_UNUSED(filePath); // the index keeps the parsed records, the file is not read twice
    AiIfcGeometryProviderReport report;
    const AiStepFile* file = index.stepFile();
    if (!index.isOk() || !file || !index.units()) {
        report.ok = false;
        report.errorMessage = QStringLiteral("AiIfcModelIndex must be loaded successfully before geometry extraction.");
        return report;
    }

    const QHash<int, StyleRgb> colours = itemColours(*file);
    const QSet<int> styled(colours.keyBegin(), colours.keyEnd());
    AiIfcShapeReader reader(*file, *index.units(), styled);
    AiIfcPlacementResolver placements(*file, index.lengthToMeters());

    auto extract = [&](const AiStepRecord& product, const AiMat4d& world, bool badPlacement, AiIfcElementGeometry& geom) {
        QString note;
        const AiStepRecord* rep = bodyRepresentation(*file, product, note);
        if (!rep) {
            geom.accuracy = AiIfcGeometryAccuracy::MissingRepresentation;
            geom.approximationNote = note;
            return;
        }
        const AiIfcShape shape = reader.items(AiStepFile::refs(rep->arg(3)));
        geom.representationType = AiStepFile::text(rep->arg(2));
        if (geom.representationType.isEmpty()) geom.representationType = shape.type;
        geom.accuracy = shape.accuracy;
        geom.approximationNote = shape.note;
        geom.hasFallbackPlacementMarker = shape.accuracy == AiIfcGeometryAccuracy::UnsupportedRepresentation;
        geom.isMappedReuse = shape.mappedSourceId > 0;
        geom.mappedSourceStepId = shape.mappedSourceId;
        geom.surfaceFaces = AiSolid::transformed(shape.faces, world);
        geom.solidFaces = geom.surfaceFaces;
        geom.worldBounds = AiSolid::bounds(geom.surfaceFaces);
        geom.grossVolumeM3 = shape.volumeM3;
        geom.netVolumeM3 = shape.volumeM3;
        geom.hasSolid = shape.closed && shape.hasBody() && shape.accuracy <= AiIfcGeometryAccuracy::ApproximatedBounding
            && shape.note != QLatin1String("ifc_bounding_box_approximation"); // a box around the element is not its body
        if (shape.styledItemId > 0) {
            const StyleRgb c = colours.value(shape.styledItemId);
            geom.hasStyleColor = c.valid;
            geom.styleR = c.r;
            geom.styleG = c.g;
            geom.styleB = c.b;
        }
        if (badPlacement) {
            // The shape is known, its place in the building is not.
            geom.accuracy = AiIfcGeometryAccuracy::UnsupportedRepresentation;
            geom.approximationNote = QStringLiteral("unsupported_placement");
            geom.hasFallbackPlacementMarker = true;
            geom.hasSolid = false;
        }
    };

    const QVector<AiIfcIndexedElement>& elems = index.elements();
    report.geometries.reserve(elems.size());
    for (const AiIfcIndexedElement& el : elems) {
        if (AiToolCancellation::isCancelled()) {
            report.ok = false;
            report.errorMessage = QStringLiteral("Чтение IFC остановлено пользователем.");
            return report;
        }
        AiIfcElementGeometry geom;
        geom.address = el.address;
        geom.ifcClass = el.ifcClass;
        geom.name = el.name;
        geom.isOpeningVoid = (el.ifcClass == QLatin1String("IFCOPENINGELEMENT"));
        if (const AiStepRecord* product = file->find(el.address.stepId)) extract(*product, el.worldMatrix, el.placementUnsupported, geom);
        if (!geom.worldBounds.valid) geom.worldBounds.includePoint(el.worldOriginMeters);
        if (geom.isMappedReuse) report.mappedReuseCount++;
        const int idx = report.geometries.size();
        report.geometries.append(geom);
        report.stepIdToGeomIndex.insert(geom.address.stepId, idx);
        if (!geom.address.globalId.isEmpty() && !report.globalIdToGeomIndex.contains(geom.address.globalId)) {
            report.globalIdToGeomIndex.insert(geom.address.globalId, idx);
        }
    }

    // Openings: the element's own ones and those of the wholes it is a part of (a voided wall made of layers).
    QHash<int, const AiIfcIndexedElement*> byId;
    for (const AiIfcIndexedElement& el : elems) byId.insert(el.address.stepId, &el);
    QHash<int, AiIfcElementGeometry> voids;
    for (int i = 0; i < elems.size(); ++i) {
        AiIfcElementGeometry& host = report.geometries[i];
        if (host.surfaceFaces.isEmpty() || host.isOpeningVoid) continue;
        QList<int> openingIds;
        QSet<int> seen;
        for (const AiIfcIndexedElement* e = &elems.at(i); e && !seen.contains(e->address.stepId); e = byId.value(e->parentStepId, nullptr)) {
            seen.insert(e->address.stepId);
            const bool own = e == &elems.at(i);
            for (int id : e->voidOpeningIds) if (!openingIds.contains(id) && (own || id != elems.at(i).address.stepId)) openingIds.append(id);
        }
        if (openingIds.isEmpty()) continue;

        const double meshGross = AiSolid::volume(host.surfaceFaces);
        const double hostRatio = host.hasSolid && meshGross > 0.0 ? host.grossVolumeM3 / meshGross : 1.0;
        QStringList failures;
        for (int openingId : openingIds) {
            auto it = voids.find(openingId);
            if (it == voids.end()) {
                AiIfcElementGeometry g;
                const auto known = report.stepIdToGeomIndex.constFind(openingId);
                if (known != report.stepIdToGeomIndex.constEnd()) {
                    g = report.geometries.at(known.value());
                } else if (const AiStepRecord* r = file->find(openingId)) {
                    const int placement = AiStepFile::ref(r->arg(5));
                    const AiMat4d world = placements.resolve(placement);
                    g.address.globalId = AiStepFile::text(r->arg(0));
                    extract(*r, world, placements.isUnsupported(placement), g);
                }
                it = voids.insert(openingId, g);
            }
            const AiIfcElementGeometry& hole = it.value();
            AiIfcGeometryOpeningCut cut;
            cut.openingStepId = openingId;
            cut.openingGlobalId = hole.address.globalId;
            cut.worldBox = hole.surfaceFaces.isEmpty() ? AiAabb3d{} : hole.worldBounds;
            cut.surfaceFaces = hole.surfaceFaces;
            if (hole.surfaceFaces.isEmpty() || !hole.hasSolid || !host.hasSolid) {
                failures << QStringLiteral("#%1").arg(openingId);
                if (cut.worldBox.valid) host.openings.append(cut);
                continue;
            }
            if (!host.worldBounds.intersects(hole.worldBounds)) continue;
            AiSolid::Faces net;
            if (!AiSolid::boolean(host.solidFaces, hole.solidFaces, AiSolid::Op::Subtract, net)) {
                failures << QStringLiteral("#%1").arg(openingId);
                host.openings.append(cut);
                continue;
            }
            const double removed = AiSolid::volume(host.solidFaces) - AiSolid::volume(net);
            if (removed <= 1e-9) continue; // the opening only touches this part
            const double meshHole = AiSolid::volume(hole.solidFaces);
            const double holeRatio = meshHole > 0.0 ? hole.grossVolumeM3 / meshHole : 1.0;
            cut.cutVolumeM3 = removed * (std::fabs(holeRatio - 1.0) > 1e-9 ? holeRatio : hostRatio);
            cut.subtracted = true;
            host.solidFaces = net;
            host.openingsVolumeM3 += cut.cutVolumeM3;
            host.openings.append(cut);
        }
        if (!failures.isEmpty()) {
            report.openingsNotSubtractedCount += failures.size();
            if (host.accuracy == AiIfcGeometryAccuracy::ExactSubset) host.accuracy = AiIfcGeometryAccuracy::ApproximatedBounding;
            host.approximationNote = QStringLiteral("opening_not_subtracted:%1").arg(failures.join(QLatin1Char(',')));
        }
        if (host.openings.isEmpty()) continue;
        host.openingsVolumeM3 = std::min(host.grossVolumeM3, host.openingsVolumeM3);
        host.netVolumeM3 = std::max(0.0, host.grossVolumeM3 - host.openingsVolumeM3);
        if (std::any_of(host.openings.cbegin(), host.openings.cend(), [](const AiIfcGeometryOpeningCut& c) { return c.subtracted; })) {
            report.openingsSubtractedCount++;
        }
    }

    for (const AiIfcElementGeometry& g : std::as_const(report.geometries)) {
        switch (g.accuracy) {
        case AiIfcGeometryAccuracy::ExactSubset:
            report.exactCount++;
            break;
        case AiIfcGeometryAccuracy::ApproximatedBounding:
            report.approximatedCount++;
            report.approximatedByClass[g.ifcClass]++;
            report.approximatedNotes.insert(g.approximationNote.section(QLatin1Char('#'), 0, 0));
            break;
        case AiIfcGeometryAccuracy::UnsupportedRepresentation:
            report.unsupportedCount++;
            report.unsupportedByClass[g.ifcClass]++;
            report.unsupportedNotes.insert(g.approximationNote);
            break;
        case AiIfcGeometryAccuracy::MissingRepresentation:
            report.missingCount++;
            report.missingByClass[g.ifcClass]++;
            break;
        }
    }
    report.ok = true;
    return report;
}

bool AiIfcGeometryProvider::isPointInsideElementSolid(const AiIfcElementGeometry& geom,
                                                      const AiVec3d& pointMeters,
                                                      double tol)
{
    if (geom.isOpeningVoid || !geom.hasSolid || !geom.worldBounds.valid) return false;
    AiAabb3d at;
    at.includePoint(pointMeters);
    if (!geom.worldBounds.intersects(at, tol)) return false;
    if (AiSolid::containsPoint(geom.solidFaces, pointMeters)) return true;
    return AiSolid::distance(geom.solidFaces, pointMeters, 2.0 * tol) <= tol; // the surface belongs to the body
}
