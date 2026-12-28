#include "engineering/AiSpatialClashEngine.h"

#include "engineering/AiSolidMesh.h"

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>

namespace
{

double axisGap(double minA, double maxA, double minB, double maxB)
{
    if (minA > maxB) return minA - maxB;
    if (minB > maxA) return minB - maxA;
    return 0.0;
}

double axisOverlap(double minA, double maxA, double minB, double maxB)
{
    return std::max(0.0, std::min(maxA, maxB) - std::max(minA, minB));
}

AiSolid::Faces boxFaces(const AiAabb3d& b)
{
    const AiVec3d& l = b.min;
    const AiVec3d& h = b.max;
    const AiVec3d v[8] = {{l.x, l.y, l.z}, {h.x, l.y, l.z}, {h.x, h.y, l.z}, {l.x, h.y, l.z},
                          {l.x, l.y, h.z}, {h.x, l.y, h.z}, {h.x, h.y, h.z}, {l.x, h.y, h.z}};
    AiSolid::Faces out;
    for (const auto& f : {std::array<int, 4>{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4}, {2, 3, 7, 6}, {3, 0, 4, 7}, {1, 2, 6, 5}}) {
        AiSolid::appendPolygon({v[f[0]], v[f[1]], v[f[2]], v[f[3]]}, {}, out);
    }
    return out;
}

AiSolid::Faces bodyOf(const AiSpatialElement& e)
{
    if (!e.solidFaces.isEmpty()) return e.solidFaces;
    AiSolid::Faces body = boxFaces(e.worldBounds);
    for (const AiAabb3d& v : e.voidOpenings) {
        AiSolid::Faces cut;
        if (v.valid && AiSolid::boolean(body, boxFaces(v), AiSolid::Op::Subtract, cut)) body = cut;
    }
    return body;
}

/// Thickness of the thickest separate piece: two thin contacts far apart are not one deep intersection.
double overlapDepth(const AiSolid::Faces& common)
{
    if (common.size() > 3000) return AiSolid::thickness(common);
    QList<AiAabb3d> boxes;
    for (const AiFace3d& f : common) boxes.append(AiSolid::bounds({f}));
    QList<int> piece(common.size(), -1);
    double depth = 0.0;
    for (int s = 0; s < common.size(); ++s) {
        if (piece.at(s) >= 0) continue;
        QList<int> queue{s};
        piece[s] = s;
        AiSolid::Faces part;
        for (int k = 0; k < queue.size(); ++k) {
            part.append(common.at(queue.at(k)));
            for (int j = 0; j < common.size(); ++j) {
                if (piece.at(j) < 0 && boxes.at(queue.at(k)).intersects(boxes.at(j), 1e-6)) { piece[j] = s; queue.append(j); }
            }
        }
        depth = std::max(depth, AiSolid::thickness(part));
    }
    return depth;
}

} // namespace

QString aiSpatialClashKindToString(AiSpatialClashKind kind)
{
    switch (kind) {
    case AiSpatialClashKind::NoClashSeparatedZ:
        return QStringLiteral("no_clash_separated_z");
    case AiSpatialClashKind::ConfirmedHardClash:
        return QStringLiteral("confirmed_hard_clash");
    case AiSpatialClashKind::ConfirmedTouchContact:
        return QStringLiteral("confirmed_touch_contact");
    case AiSpatialClashKind::ClearanceViolation:
        return QStringLiteral("clearance_violation");
    case AiSpatialClashKind::CandidateUnknownElevation:
        return QStringLiteral("candidate_unknown_elevation");
    case AiSpatialClashKind::CoordinateSystemMismatch:
        return QStringLiteral("coordinate_system_mismatch");
    case AiSpatialClashKind::CandidateUnverifiedGeometry:
        return QStringLiteral("candidate_unverified_geometry");
    }
    return QStringLiteral("unknown");
}

QJsonObject AiSpatialElement::toJson() const
{
    QJsonArray voidArr;
    for (const AiAabb3d& v : voidOpenings) {
        voidArr.append(v.toJson());
    }
    return QJsonObject{
        {QStringLiteral("element_id"), elementId},
        {QStringLiteral("discipline"), discipline},
        {QStringLiteral("name"), name},
        {QStringLiteral("coordinate_system_id"), coordinateSystemId},
        {QStringLiteral("world_bounds"), worldBounds.toJson()},
        {QStringLiteral("has_known_z"), hasKnownZ},
        {QStringLiteral("void_openings"), voidArr},
        {QStringLiteral("geometry_accuracy"), aiIfcGeometryAccuracyToString(geometryAccuracy)}
    };
}

QJsonObject AiSpatialClashFinding::toJson() const
{
    return QJsonObject{
        {QStringLiteral("element_a_id"), elementAId},
        {QStringLiteral("discipline_a"), disciplineA},
        {QStringLiteral("element_b_id"), elementBId},
        {QStringLiteral("discipline_b"), disciplineB},
        {QStringLiteral("coordinate_system_a"), coordinateSystemA},
        {QStringLiteral("coordinate_system_b"), coordinateSystemB},
        {QStringLiteral("kind"), aiSpatialClashKindToString(kind)},
        {QStringLiteral("is_confirmed_clash"), isConfirmedClash},
        {QStringLiteral("clash_region"), clashRegion.toJson()},
        {QStringLiteral("xy_overlap_area_m2"), xyOverlapAreaM2},
        {QStringLiteral("z_separation_m"), zSeparationMeters},
        {QStringLiteral("penetration_depth_m"), penetrationDepthMeters},
        {QStringLiteral("overlap_volume_m3"), overlapVolumeM3},
        {QStringLiteral("distance_m"), distanceMeters},
        {QStringLiteral("explanation"), explanation}
    };
}

QJsonObject AiSpatialClashReport::toJson() const
{
    QJsonArray arr;
    for (const AiSpatialClashFinding& f : findings) {
        arr.append(f.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error_message"), errorMessage},
        {QStringLiteral("broadphase_candidates_count"), broadphaseCandidatesCount},
        {QStringLiteral("confirmed_hard_clash_count"), confirmedHardClashCount},
        {QStringLiteral("confirmed_touch_count"), confirmedTouchCount},
        {QStringLiteral("clearance_violation_count"), clearanceViolationCount},
        {QStringLiteral("separated_z_count"), separatedZCount},
        {QStringLiteral("unknown_elevation_count"), unknownElevationCount},
        {QStringLiteral("coordinate_mismatch_count"), coordinateMismatchCount},
        {QStringLiteral("unverified_candidate_count"), unverifiedCandidateCount},
        {QStringLiteral("findings"), arr}
    };
}

AiSpatialClashReport AiSpatialClashEngine::checkDisciplines(const QList<AiSpatialElement>& disciplineA,
                                                            const QList<AiSpatialElement>& disciplineB,
                                                            const AiSpatialClashOptions& options)
{
    AiSpatialClashReport report;
    const double contactTol = std::max(0.0, options.contactToleranceMeters);
    const double envelope = std::max(contactTol, options.clearanceMeters);

    for (const AiSpatialElement& a : disciplineA) {
        if (!a.worldBounds.valid) {
            report.ok = false;
            report.errorMessage = QStringLiteral("Invalid worldBounds for element '%1'.").arg(a.elementId);
            return report;
        }
    }
    for (const AiSpatialElement& b : disciplineB) {
        if (!b.worldBounds.valid) {
            report.ok = false;
            report.errorMessage = QStringLiteral("Invalid worldBounds for element '%1'.").arg(b.elementId);
            return report;
        }
    }

    // Sorted by the left side of the box, so that far elements are not visited at all.
    QList<int> order(disciplineB.size());
    QStringList crsB;
    double widest = 0.0;
    for (int i = 0; i < disciplineB.size(); ++i) {
        order[i] = i;
        crsB.append(disciplineB.at(i).coordinateSystemId.trimmed());
        widest = std::max(widest, disciplineB.at(i).worldBounds.max.x - disciplineB.at(i).worldBounds.min.x);
    }
    std::sort(order.begin(), order.end(), [&](int l, int r) { return disciplineB.at(l).worldBounds.min.x < disciplineB.at(r).worldBounds.min.x; });
    const QSet<QString> crsSetB(crsB.cbegin(), crsB.cend());
    QHash<int, AiSolid::Faces> bodiesB;
    QSet<QString> donePairs;

    for (const AiSpatialElement& a : disciplineA) {
        const QString crsA = a.coordinateSystemId.trimmed();
        QList<int> near;
        if (crsSetB.size() > 1 || !crsSetB.contains(crsA)) {
            near.resize(disciplineB.size());
            for (int i = 0; i < near.size(); ++i) near[i] = i;
        } else {
            auto it = std::lower_bound(order.cbegin(), order.cend(), a.worldBounds.min.x - envelope - widest,
                                       [&](int i, double x) { return disciplineB.at(i).worldBounds.min.x < x; });
            for (; it != order.cend() && disciplineB.at(*it).worldBounds.min.x <= a.worldBounds.max.x + envelope; ++it) near.append(*it);
            std::sort(near.begin(), near.end());
        }
        AiSolid::Faces bodyA;
        for (int bi : std::as_const(near)) {
            const AiSpatialElement& b = disciplineB.at(bi);
            AiSpatialClashFinding f;
            f.elementAId = a.elementId;
            f.disciplineA = a.discipline;
            f.elementBId = b.elementId;
            f.disciplineB = b.discipline;
            f.coordinateSystemA = crsA;
            f.coordinateSystemB = crsB.at(bi);
            if (crsA != f.coordinateSystemB) {
                f.kind = AiSpatialClashKind::CoordinateSystemMismatch;
                f.explanation = QStringLiteral("Cannot confirm spatial clash across mismatched coordinate systems '%1' and '%2'.")
                                    .arg(crsA, f.coordinateSystemB);
                report.coordinateMismatchCount++;
                report.findings.append(f);
                continue;
            }

            // Stage 1: XY Broadphase candidate selection
            if (!a.worldBounds.intersectsXY(b.worldBounds, envelope)) continue;
            if (options.singleModel) {
                if (a.elementId == b.elementId) continue;
                const QString pair = a.elementId < b.elementId ? a.elementId + QLatin1Char('|') + b.elementId : b.elementId + QLatin1Char('|') + a.elementId;
                if (donePairs.contains(pair)) continue;
                donePairs.insert(pair);
            }
            report.broadphaseCandidatesCount++;

            const double ox = axisOverlap(a.worldBounds.min.x, a.worldBounds.max.x, b.worldBounds.min.x, b.worldBounds.max.x);
            const double oy = axisOverlap(a.worldBounds.min.y, a.worldBounds.max.y, b.worldBounds.min.y, b.worldBounds.max.y);
            const double oz = axisOverlap(a.worldBounds.min.z, a.worldBounds.max.z, b.worldBounds.min.z, b.worldBounds.max.z);
            f.xyOverlapAreaM2 = ox * oy;

            if (!a.hasKnownZ || !b.hasKnownZ) {
                f.kind = AiSpatialClashKind::CandidateUnknownElevation;
                f.explanation = QStringLiteral("2D/XY candidate only: elevation Z is unknown for at least one element.");
                report.unknownElevationCount++;
                report.findings.append(f);
                continue;
            }

            const double gx = axisGap(a.worldBounds.min.x, a.worldBounds.max.x, b.worldBounds.min.x, b.worldBounds.max.x);
            const double gy = axisGap(a.worldBounds.min.y, a.worldBounds.max.y, b.worldBounds.min.y, b.worldBounds.max.y);
            const double gz = axisGap(a.worldBounds.min.z, a.worldBounds.max.z, b.worldBounds.min.z, b.worldBounds.max.z);
            if (gz > envelope) {
                report.separatedZCount++;
                if (options.includeSeparatedZDiagnostics) {
                    f.kind = AiSpatialClashKind::NoClashSeparatedZ;
                    f.zSeparationMeters = gz;
                    f.explanation = QStringLiteral("Plans overlap in XY (%1 m^2), but elements are separated vertically by %2 m.")
                                        .arg(f.xyOverlapAreaM2, 0, 'f', 3)
                                        .arg(gz, 0, 'f', 3);
                    report.findings.append(f);
                }
                continue;
            }
            if (std::sqrt(gx * gx + gy * gy + gz * gz) > envelope) continue;

            // Stage 2: the bodies themselves. The boxes above only choose the candidates.
            auto unverified = [&](const QString& why) {
                f.kind = AiSpatialClashKind::CandidateUnverifiedGeometry;
                f.clashRegion = a.worldBounds.intersection(b.worldBounds);
                f.explanation = why;
                report.unverifiedCandidateCount++;
                report.findings.append(f);
            };
            if (a.boundsOnly || b.boundsOnly) {
                unverified(QStringLiteral("Bounding boxes meet, but the geometry of element '%1' is unsupported: check by eye.")
                               .arg(a.boundsOnly ? a.elementId : b.elementId));
                continue;
            }
            if (bodyA.isEmpty()) bodyA = bodyOf(a);
            auto bodyB = bodiesB.find(bi);
            if (bodyB == bodiesB.end()) bodyB = bodiesB.insert(bi, bodyOf(b));

            if (ox > contactTol && oy > contactTol && oz > contactTol) {
                AiSolid::Faces common;
                if (!AiSolid::boolean(bodyA, bodyB.value(), AiSolid::Op::Intersect, common)) {
                    unverified(QStringLiteral("The bodies are too detailed for an exact intersection: check by eye."));
                    continue;
                }
                const double volume = AiSolid::volume(common);
                const double depth = volume > 1e-12 ? overlapDepth(common) : 0.0;
                if (depth > contactTol) {
                    f.clashRegion = AiSolid::bounds(common);
                    const auto openGap = [&f, contactTol](const AiSpatialElement& e) {
                        return !e.solidFaces.isEmpty() && std::any_of(e.voidOpenings.cbegin(), e.voidOpenings.cend(),
                                                                      [&](const AiAabb3d& v) { return v.intersects(f.clashRegion, -contactTol); });
                    };
                    if (openGap(a) || openGap(b)) {
                        unverified(QStringLiteral("The intersection lies at an opening that could not be cut out of its element: check by eye."));
                        continue;
                    }
                    f.kind = AiSpatialClashKind::ConfirmedHardClash;
                    f.isConfirmedClash = true;
                    f.penetrationDepthMeters = depth;
                    f.overlapVolumeM3 = volume;
                    f.explanation = QStringLiteral("Confirmed 3D intersection (min penetration %1 m).").arg(depth, 0, 'f', 3);
                    report.confirmedHardClashCount++;
                    report.findings.append(f);
                    continue;
                }
            }

            AiVec3d pa, pb;
            const double limit = envelope + 1e-6;
            const double gap = AiSolid::distance(bodyA, bodyB.value(), limit, &pa, &pb);
            if (gap >= limit) continue;
            f.clashRegion.includePoint(pa);
            f.clashRegion.includePoint(pb);
            f.distanceMeters = gap;
            if (gap <= contactTol) {
                const AiAabb3d region = a.worldBounds.intersection(b.worldBounds);
                if (region.valid) f.clashRegion = region;
                f.kind = AiSpatialClashKind::ConfirmedTouchContact;
                f.isConfirmedClash = true;
                f.explanation = QStringLiteral("Confirmed surface contact within tolerance %1 m.").arg(contactTol);
                report.confirmedTouchCount++;
                report.findings.append(f);
            } else if (options.clearanceMeters > contactTol && gap <= options.clearanceMeters + 1e-9) {
                f.kind = AiSpatialClashKind::ClearanceViolation;
                f.isConfirmedClash = true;
                f.zSeparationMeters = gz;
                f.explanation = QStringLiteral("Clearance violation: gap %1 m is below required %2 m.")
                                    .arg(gap, 0, 'f', 3)
                                    .arg(options.clearanceMeters, 0, 'f', 3);
                report.clearanceViolationCount++;
                report.findings.append(f);
            }
        }
    }

    report.ok = true;
    return report;
}
