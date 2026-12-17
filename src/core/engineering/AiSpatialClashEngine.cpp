#include "engineering/AiSpatialClashEngine.h"

#include <QJsonArray>

#include <algorithm>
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

    for (const AiSpatialElement& a : disciplineA) {
        for (const AiSpatialElement& b : disciplineB) {
            const QString crsA = a.coordinateSystemId.trimmed();
            const QString crsB = b.coordinateSystemId.trimmed();
            if (crsA != crsB) {
                AiSpatialClashFinding f;
                f.elementAId = a.elementId;
                f.disciplineA = a.discipline;
                f.elementBId = b.elementId;
                f.disciplineB = b.discipline;
                f.coordinateSystemA = crsA;
                f.coordinateSystemB = crsB;
                f.kind = AiSpatialClashKind::CoordinateSystemMismatch;
                f.isConfirmedClash = false;
                f.explanation = QStringLiteral("Cannot confirm spatial clash across mismatched coordinate systems '%1' and '%2'.")
                                    .arg(crsA, crsB);
                report.coordinateMismatchCount++;
                report.findings.append(f);
                continue;
            }

            // Stage 1: XY Broadphase candidate selection
            if (!a.worldBounds.intersectsXY(b.worldBounds, envelope)) {
                continue;
            }
            report.broadphaseCandidatesCount++;

            const double xyOverlapX = axisOverlap(a.worldBounds.min.x, a.worldBounds.max.x,
                                                  b.worldBounds.min.x, b.worldBounds.max.x);
            const double xyOverlapY = axisOverlap(a.worldBounds.min.y, a.worldBounds.max.y,
                                                  b.worldBounds.min.y, b.worldBounds.max.y);
            const double xyArea = xyOverlapX * xyOverlapY;

            if (!a.hasKnownZ || !b.hasKnownZ) {
                AiSpatialClashFinding f;
                f.elementAId = a.elementId;
                f.disciplineA = a.discipline;
                f.elementBId = b.elementId;
                f.disciplineB = b.discipline;
                f.coordinateSystemA = crsA;
                f.coordinateSystemB = crsB;
                f.kind = AiSpatialClashKind::CandidateUnknownElevation;
                f.isConfirmedClash = false;
                f.xyOverlapAreaM2 = xyArea;
                f.explanation = QStringLiteral("2D/XY candidate only: elevation Z is unknown for at least one element.");
                report.unknownElevationCount++;
                report.findings.append(f);
                continue;
            }

            // Stage 2: Exact 3D Z & tolerance verification
            const double gx = axisGap(a.worldBounds.min.x, a.worldBounds.max.x, b.worldBounds.min.x, b.worldBounds.max.x);
            const double gy = axisGap(a.worldBounds.min.y, a.worldBounds.max.y, b.worldBounds.min.y, b.worldBounds.max.y);
            const double gz = axisGap(a.worldBounds.min.z, a.worldBounds.max.z, b.worldBounds.min.z, b.worldBounds.max.z);

            if (gz > envelope) {
                report.separatedZCount++;
                if (options.includeSeparatedZDiagnostics) {
                    AiSpatialClashFinding f;
                    f.elementAId = a.elementId;
                    f.disciplineA = a.discipline;
                    f.elementBId = b.elementId;
                    f.disciplineB = b.discipline;
                    f.coordinateSystemA = crsA;
                    f.coordinateSystemB = crsB;
                    f.kind = AiSpatialClashKind::NoClashSeparatedZ;
                    f.isConfirmedClash = false;
                    f.xyOverlapAreaM2 = xyArea;
                    f.zSeparationMeters = gz;
                    f.explanation = QStringLiteral("Plans overlap in XY (%1 m^2), but elements are separated vertically by %2 m.")
                                        .arg(xyArea, 0, 'f', 3)
                                        .arg(gz, 0, 'f', 3);
                    report.findings.append(f);
                }
                continue;
            }

            const double ox = axisOverlap(a.worldBounds.min.x, a.worldBounds.max.x, b.worldBounds.min.x, b.worldBounds.max.x);
            const double oy = axisOverlap(a.worldBounds.min.y, a.worldBounds.max.y, b.worldBounds.min.y, b.worldBounds.max.y);
            const double oz = axisOverlap(a.worldBounds.min.z, a.worldBounds.max.z, b.worldBounds.min.z, b.worldBounds.max.z);

            if (ox > contactTol && oy > contactTol && oz > contactTol) {
                const AiAabb3d ov = a.worldBounds.intersection(b.worldBounds);
                bool insideOpening = false;
                for (const AiAabb3d& voidBox : a.voidOpenings) {
                    if (voidBox.containsBox(ov, contactTol)) {
                        insideOpening = true;
                        break;
                    }
                }
                if (!insideOpening) {
                    for (const AiAabb3d& voidBox : b.voidOpenings) {
                        if (voidBox.containsBox(ov, contactTol)) {
                            insideOpening = true;
                            break;
                        }
                    }
                }
                if (insideOpening) {
                    continue;
                }

                AiSpatialClashFinding f;
                f.elementAId = a.elementId;
                f.disciplineA = a.discipline;
                f.elementBId = b.elementId;
                f.disciplineB = b.discipline;
                f.coordinateSystemA = crsA;
                f.coordinateSystemB = crsB;
                f.kind = AiSpatialClashKind::ConfirmedHardClash;
                f.isConfirmedClash = true;
                f.clashRegion = ov;
                f.xyOverlapAreaM2 = xyArea;
                f.penetrationDepthMeters = std::min(ox, std::min(oy, oz));
                f.explanation = QStringLiteral("Confirmed 3D intersection (min penetration %1 m).")
                                    .arg(f.penetrationDepthMeters, 0, 'f', 3);
                report.confirmedHardClashCount++;
                report.findings.append(f);
                continue;
            }

            const double maxGap = std::max(gx, std::max(gy, gz));
            if (maxGap <= contactTol) {
                AiSpatialClashFinding f;
                f.elementAId = a.elementId;
                f.disciplineA = a.discipline;
                f.elementBId = b.elementId;
                f.disciplineB = b.discipline;
                f.coordinateSystemA = crsA;
                f.coordinateSystemB = crsB;
                f.kind = AiSpatialClashKind::ConfirmedTouchContact;
                f.isConfirmedClash = true;
                f.clashRegion = a.worldBounds.intersection(b.worldBounds);
                f.xyOverlapAreaM2 = xyArea;
                f.explanation = QStringLiteral("Confirmed surface contact within tolerance %1 m.").arg(contactTol);
                report.confirmedTouchCount++;
                report.findings.append(f);
                continue;
            }

            if (options.clearanceMeters > contactTol && maxGap <= options.clearanceMeters) {
                AiSpatialClashFinding f;
                f.elementAId = a.elementId;
                f.disciplineA = a.discipline;
                f.elementBId = b.elementId;
                f.disciplineB = b.discipline;
                f.coordinateSystemA = crsA;
                f.coordinateSystemB = crsB;
                f.kind = AiSpatialClashKind::ClearanceViolation;
                f.isConfirmedClash = true;
                f.xyOverlapAreaM2 = xyArea;
                f.zSeparationMeters = gz;
                f.explanation = QStringLiteral("Clearance violation: gap %1 m is below required %2 m.")
                                    .arg(maxGap, 0, 'f', 3)
                                    .arg(options.clearanceMeters, 0, 'f', 3);
                report.clearanceViolationCount++;
                report.findings.append(f);
            }
        }
    }

    report.ok = true;
    return report;
}
