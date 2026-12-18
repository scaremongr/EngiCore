#include "twin/AiTwinDwgProjector.h"
#include "AiDomainGuide.h"

#include <QHash>
#include <QLocale>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEps = 1e-6;

QString normKey(const QString &s)
{
    return s.trimmed().toLower();
}

AiRectMm wallBodyAabb(const AiResolvedWall &rw)
{
    const double halfT = std::max(0.0, rw.thicknessMm) * 0.5;
    if (rw.lengthMm <= kEps) {
        return AiRectMm{};
    }
    const double ux = (rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm;
    const double uy = (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm;
    const double nx = -uy * halfT;
    const double ny = ux * halfT;
    const double xs[4] = {
        rw.startMm.xMm + nx, rw.endMm.xMm + nx,
        rw.endMm.xMm - nx, rw.startMm.xMm - nx
    };
    const double ys[4] = {
        rw.startMm.yMm + ny, rw.endMm.yMm + ny,
        rw.endMm.yMm - ny, rw.startMm.yMm - ny
    };
    return AiRectMm{
        *std::min_element(xs, xs + 4),
        *std::min_element(ys, ys + 4),
        *std::max_element(xs, xs + 4),
        *std::max_element(ys, ys + 4)
    };
}

AiPoint2dMm rectCenter(const AiRectMm &r)
{
    return AiPoint2dMm{(r.minX + r.maxX) * 0.5, (r.minY + r.maxY) * 0.5};
}

void includeRect(AiRectMm &acc, bool &hasAcc, const AiRectMm &r)
{
    if (!r.isValid()) {
        return;
    }
    if (!hasAcc) {
        acc = r;
        hasAcc = true;
        return;
    }
    acc.minX = std::min(acc.minX, r.minX);
    acc.minY = std::min(acc.minY, r.minY);
    acc.maxX = std::max(acc.maxX, r.maxX);
    acc.maxY = std::max(acc.maxY, r.maxY);
}

AiRectMm inflateBox(const AiRectMm &r, double padMm)
{
    return AiRectMm{
        r.minX - padMm,
        r.minY - padMm,
        r.maxX + padMm,
        r.maxY + padMm
    };
}

AiRectMm insetBox(const AiRectMm &r, double padMm, double minSpanMm)
{
    if (!r.isValid()) {
        return r;
    }
    const double effX = (r.widthMm() > minSpanMm + 2.0 * padMm) ? padMm : std::max(0.0, (r.widthMm() - minSpanMm) * 0.5);
    const double effY = (r.depthMm() > minSpanMm + 2.0 * padMm) ? padMm : std::max(0.0, (r.depthMm() - minSpanMm) * 0.5);
    return AiRectMm{
        r.minX + effX,
        r.minY + effY,
        r.maxX - effX,
        r.maxY - effY
    };
}

AiRectMm subtractObstaclesPickLargest(const AiRectMm &roomBox,
                                      const QList<AiRectMm> &obstacles,
                                      double marginMm)
{
    QList<AiRectMm> pieces{roomBox};
    for (const AiRectMm &rawObs : obstacles) {
        if (!rawObs.isValid()) {
            continue;
        }
        const AiRectMm obs = inflateBox(rawObs, marginMm);
        QList<AiRectMm> nextPieces;
        for (const AiRectMm &p : pieces) {
            const double ixMin = std::max(p.minX, obs.minX);
            const double iyMin = std::max(p.minY, obs.minY);
            const double ixMax = std::min(p.maxX, obs.maxX);
            const double iyMax = std::min(p.maxY, obs.maxY);
            if (ixMax <= ixMin + 10.0 || iyMax <= iyMin + 10.0) {
                nextPieces.append(p);
                continue;
            }
            const AiRectMm candidates[4] = {
                AiRectMm{p.minX, p.minY, ixMin, p.maxY},
                AiRectMm{ixMax, p.minY, p.maxX, p.maxY},
                AiRectMm{p.minX, p.minY, p.maxX, iyMin},
                AiRectMm{p.minX, iyMax, p.maxX, p.maxY}
            };
            for (const AiRectMm &c : candidates) {
                if (c.isValid() && c.widthMm() >= 250.0 && c.depthMm() >= 200.0) {
                    nextPieces.append(c);
                }
            }
        }
        if (!nextPieces.isEmpty()) {
            if (nextPieces.size() > 16) {
                std::sort(nextPieces.begin(), nextPieces.end(), [](const AiRectMm &a, const AiRectMm &b) {
                    return a.areaM2() > b.areaM2();
                });
                nextPieces = nextPieces.mid(0, 12);
            }
            pieces = nextPieces;
        }
    }

    if (pieces.isEmpty()) {
        return roomBox;
    }
    const AiPoint2dMm origCenter = rectCenter(roomBox);
    auto bestIt = std::max_element(pieces.begin(), pieces.end(), [&](const AiRectMm &a, const AiRectMm &b) {
        const double areaDiff = a.areaM2() - b.areaM2();
        if (std::abs(areaDiff) > 0.05) {
            return a.areaM2() < b.areaM2();
        }
        const AiPoint2dMm ca = rectCenter(a);
        const AiPoint2dMm cb = rectCenter(b);
        const double dA = std::hypot(ca.xMm - origCenter.xMm, ca.yMm - origCenter.yMm);
        const double dB = std::hypot(cb.xMm - origCenter.xMm, cb.yMm - origCenter.yMm);
        return dA > dB;
    });
    return *bestIt;
}

QList<double> sortedUniqueCoords(const QList<AiGridAxis> &axes)
{
    QList<double> vals;
    vals.reserve(axes.size());
    for (const AiGridAxis &ax : axes) {
        vals.append(ax.coordMm);
    }
    std::sort(vals.begin(), vals.end());
    QList<double> uniq;
    for (double v : vals) {
        if (uniq.isEmpty() || std::abs(v - uniq.last()) > 1.0) {
            uniq.append(v);
        }
    }
    return uniq;
}

void populateCommonSheetMeta(const AiBuildingIr &ir,
                             const AiTwinProjectionOptions &opts,
                             const QString &defaultTitle,
                             AiSheetComposition2d &sheet)
{
    sheet.preferredFormat = opts.sheetFormat.trimmed().isEmpty()
        ? QStringLiteral("AUTO")
        : opts.sheetFormat.trimmed().toUpper();
    sheet.landscape = opts.landscape;
    sheet.requestedScaleDenom = opts.requestedScaleDenom;
    sheet.standardsProfile = AiDomainGuide::normalizeStandardsProfileId(ir.project.standardsProfile);
    sheet.projectName = ir.project.name.trimmed();
    sheet.stage = ir.project.stage.trimmed();
    const QString disc = opts.discipline.trimmed().isEmpty()
        ? QStringLiteral("АР")
        : (opts.discipline.trimmed().compare(QLatin1String("AR"), Qt::CaseInsensitive) == 0
               ? QStringLiteral("АР")
               : opts.discipline.trimmed().toUpper());
    sheet.sheetCode = opts.sheetCode.trimmed().isEmpty()
        ? (ir.project.code.trimmed().isEmpty()
               ? disc
               : QStringLiteral("%1-%2").arg(ir.project.code.trimmed(), disc))
        : opts.sheetCode.trimmed();
    sheet.drawingTitle = opts.drawingTitle.trimmed().isEmpty()
        ? defaultTitle
        : opts.drawingTitle.trimmed();
    sheet.sheetName = opts.sheetName.trimmed().isEmpty()
        ? QStringLiteral("Лист 1")
        : opts.sheetName.trimmed();
    sheet.sheetNumber = opts.sheetNumber.trimmed().isEmpty()
        ? QStringLiteral("1")
        : opts.sheetNumber.trimmed();
}

void appendExteriorDimensionChains(const AiBuildingIr &ir, AiLayout2dScene &scene)
{
    const QList<double> xStations = sortedUniqueCoords(ir.grid.x);
    if (xStations.size() >= 2) {
        AiDimensionChain2d xTier1;
        xTier1.id = QStringLiteral("dim_x_axes");
        xTier1.orientation = QStringLiteral("horizontal");
        xTier1.side = QStringLiteral("bottom");
        xTier1.tier = 1;
        xTier1.stationsMm = xStations;
        xTier1.layer = QStringLiteral("IR_Размеры");
        scene.dimensionChains.append(xTier1);

        if (xStations.size() >= 3) {
            AiDimensionChain2d xOverall;
            xOverall.id = QStringLiteral("dim_x_overall");
            xOverall.orientation = QStringLiteral("horizontal");
            xOverall.side = QStringLiteral("bottom");
            xOverall.tier = 2;
            xOverall.stationsMm = {xStations.first(), xStations.last()};
            xOverall.layer = QStringLiteral("IR_Размеры");
            scene.dimensionChains.append(xOverall);
        }
    }

    const QList<double> yStations = sortedUniqueCoords(ir.grid.y);
    if (yStations.size() >= 2) {
        AiDimensionChain2d yTier1;
        yTier1.id = QStringLiteral("dim_y_axes");
        yTier1.orientation = QStringLiteral("vertical");
        yTier1.side = QStringLiteral("left");
        yTier1.tier = 1;
        yTier1.stationsMm = yStations;
        yTier1.layer = QStringLiteral("IR_Размеры");
        scene.dimensionChains.append(yTier1);

        if (yStations.size() >= 3) {
            AiDimensionChain2d yOverall;
            yOverall.id = QStringLiteral("dim_y_overall");
            yOverall.orientation = QStringLiteral("vertical");
            yOverall.side = QStringLiteral("left");
            yOverall.tier = 2;
            yOverall.stationsMm = {yStations.first(), yStations.last()};
            yOverall.layer = QStringLiteral("IR_Размеры");
            scene.dimensionChains.append(yOverall);
        }
    }
}

bool projectGenericNonAec(const AiBuildingIr &ir,
                          const AiTwinProjectionOptions &opts,
                          AiLayout2dScene &sceneOut,
                          const AiSheetOverrides *overrides,
                          QString *errOut)
{
    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    for (const AiGridAxis &ax : ir.grid.x) {
        sceneOut.datumGrid.xAxes.append(AiDatumLine2d{ax.id, ax.coordMm, ax.id});
    }
    for (const AiGridAxis &ay : ir.grid.y) {
        sceneOut.datumGrid.yAxes.append(AiDatumLine2d{ay.id, ay.coordMm, ay.id});
    }
    for (const AiBuildingLevel &lv : ir.levels) {
        sceneOut.datumGrid.levels.append(AiDatumLevel2d{lv.id, lv.name, lv.elevationMm});
    }

    double cursorX = 0.0;
    for (int i = 0; i < ir.nodes.size(); ++i) {
        const QJsonObject node = ir.nodes.at(i).toObject();
        const QString nid = node.value(QStringLiteral("id")).toString().trimmed();
        const QString nKind = node.value(QStringLiteral("kind")).toString().trimmed();
        const QJsonObject props = node.value(QStringLiteral("props")).toObject();

        AiRectMm rect;
        const QJsonArray bArr = props.value(QStringLiteral("bounds_mm")).toArray();
        const QJsonArray fpArr = props.value(QStringLiteral("footprint_mm")).toArray();
        if (bArr.size() >= 4) {
            rect = AiRectMm{
                std::min(bArr.at(0).toDouble(), bArr.at(2).toDouble()),
                std::min(bArr.at(1).toDouble(), bArr.at(3).toDouble()),
                std::max(bArr.at(0).toDouble(), bArr.at(2).toDouble()),
                std::max(bArr.at(1).toDouble(), bArr.at(3).toDouble())
            };
        } else if (fpArr.size() >= 2 && fpArr.at(0).toDouble() > 1.0 && fpArr.at(1).toDouble() > 1.0) {
            const double w = fpArr.at(0).toDouble();
            const double h = fpArr.at(1).toDouble();
            rect = AiRectMm{cursorX, 0.0, cursorX + w, h};
            cursorX += w + 600.0;
        } else {
            double w = props.value(QStringLiteral("width_mm")).toDouble(0.0);
            double h = props.value(QStringLiteral("height_mm")).toDouble(props.value(QStringLiteral("depth_mm")).toDouble(0.0));
            if (w <= 1.0) w = 1200.0;
            if (h <= 1.0) h = 800.0;
            rect = AiRectMm{cursorX, 0.0, cursorX + w, h};
            cursorX += w + 400.0;
        }

        AiBoundaryElement2d bel;
        bel.id = nid.isEmpty() ? QStringLiteral("NODE_%1").arg(i + 1) : nid;
        bel.kind = QStringLiteral("rect");
        bel.layer = QStringLiteral("IR_Элементы");
        bel.hatchPattern = QStringLiteral("ANSI31");
        bel.hatchLayer = QStringLiteral("IR_Штриховка");
        bel.boundsMm = rect;
        sceneOut.boundaries.append(bel);

        AiAnnotationItem2d ann;
        ann.id = QStringLiteral("node_label:%1").arg(bel.id);
        ann.text = nKind.isEmpty() ? bel.id : QStringLiteral("%1 (%2)").arg(bel.id, nKind);
        ann.style = QStringLiteral("text");
        ann.layer = QStringLiteral("IR_Аннотации");
        ann.preferredPosMm = rectCenter(rect);
        ann.confinementBoundsMm = rect;
        ann.hasConfinement = true;
        ann.textHeightPaperMm = 2.2;
        ann.useLeaderIfMoved = true;
        ann.meta.insert(QStringLiteral("background_mask"), true);
        sceneOut.annotations.append(ann);
    }

    appendExteriorDimensionChains(ir, sceneOut);
    populateCommonSheetMeta(
        ir,
        opts,
        ir.project.name.trimmed().isEmpty() ? QStringLiteral("Компоновочный чертёж") : ir.project.name.trimmed(),
        sceneOut.sheet);
    return AiLayout2dEngine::compose(sceneOut, overrides, errOut);
}

QString resolveWallLayer(const AiWallType *wt, const AiResolvedWall &rw)
{
    if (wt) {
        const QString explicitLayer = wt->layer.trimmed();
        if (explicitLayer.startsWith(QLatin1String("IR_"), Qt::CaseInsensitive)) {
            return explicitLayer;
        }
    }
    if (!rw.loadBearing && rw.thicknessMm < 200.0) {
        return QStringLiteral("IR_Перегородки");
    }
    if (rw.thicknessMm >= 300.0) {
        return QStringLiteral("IR_Стены_Наруж");
    }
    return QStringLiteral("IR_Стены_Несущ");
}

double doorSwingSideFactor(const QString &swingRaw)
{
    const QString s = normKey(swingRaw);
    if (s == QLatin1String("inward") || s == QLatin1String("left") || s == QLatin1String("in")) {
        return 1.0;
    }
    if (s == QLatin1String("outward") || s == QLatin1String("right") || s == QLatin1String("out")) {
        return -1.0;
    }
    return 0.0;
}

} // namespace

QString AiTwinDwgProjector::domainId() const
{
    return QStringLiteral("aec_building_v1");
}

bool AiTwinDwgProjector::project(const AiBuildingIr &ir,
                                 const AiTwinProjectionOptions &opts,
                                 AiLayout2dScene &sceneOut,
                                 const AiSheetOverrides *overrides,
                                 QString *errOut) const
{
    const QString vk = opts.viewKind.trimmed().isEmpty()
        ? QStringLiteral("plan")
        : opts.viewKind.trimmed().toLower();
    if (vk == QLatin1String("plan")) {
        return projectPlan(ir, opts, sceneOut, overrides, errOut);
    }
    if (vk == QLatin1String("section")) {
        return projectSection(ir, opts, sceneOut, overrides, errOut);
    }
    if (vk.startsWith(QLatin1String("facade_"))) {
        return projectFacade(ir, opts, vk.mid(7), sceneOut, overrides, errOut);
    }
    if (errOut) {
        *errOut = QStringLiteral("Неподдерживаемый тип проекции '%1' (ожидается 'plan', 'section', 'facade_south', 'facade_north', 'facade_west' или 'facade_east').")
                      .arg(opts.viewKind);
    }
    return false;
}

QString AiTwinDwgProjector::resolveDefaultLevelId(const AiBuildingIr &ir)
{
    if (!ir.walls.isEmpty()) {
        if (const AiBuildingLevel *l1 = ir.findLevel(QStringLiteral("L1"))) {
            for (const AiBuildingWall &w : ir.walls) {
                if (w.level.compare(l1->id, Qt::CaseInsensitive) == 0) {
                    return l1->id;
                }
            }
        }
        return ir.walls.first().level;
    }
    if (!ir.rooms.isEmpty()) {
        return ir.rooms.first().level;
    }
    if (!ir.levels.isEmpty()) {
        return ir.levels.first().id;
    }
    return QStringLiteral("L1");
}

bool AiTwinDwgProjector::projectPlan(const AiBuildingIr &ir,
                                     const AiTwinProjectionOptions &opts,
                                     AiLayout2dScene &sceneOut,
                                     const AiSheetOverrides *overrides,
                                     QString *errOut)
{
    const QString cleanView = opts.viewKind.trimmed().isEmpty()
        ? QStringLiteral("plan")
        : opts.viewKind.trimmed().toLower();
    if (cleanView != QLatin1String("plan")) {
        if (errOut) {
            *errOut = QStringLiteral("Неподдерживаемый тип проекции '%1' для AiTwinDwgProjector::projectPlan (ожидается 'plan').")
                          .arg(opts.viewKind);
        }
        return false;
    }

    if (opts.failOnValidationErrors) {
        const AiIrValidationReport val = ir.validate();
        if (!val.ok) {
            QStringList msgs;
            for (int i = 0; i < std::min<int>(val.errors.size(), 3); ++i) {
                msgs.append(val.errors.at(i).message);
            }
            if (errOut) {
                *errOut = QStringLiteral("Модель project_twin.json содержит ошибки валидации (%1): %2")
                              .arg(val.errors.size())
                              .arg(msgs.join(QStringLiteral("; ")));
            }
            return false;
        }
    }

    if (!ir.isAecDomain()) {
        return projectGenericNonAec(ir, opts, sceneOut, overrides, errOut);
    }

    const QString reqLevelId = opts.levelId.trimmed().isEmpty()
        ? resolveDefaultLevelId(ir)
        : opts.levelId.trimmed();
    const AiBuildingLevel *targetLevel = ir.findLevel(reqLevelId);
    if (!targetLevel && !ir.levels.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("Уровень '%1' не найден в модели Building IR.").arg(reqLevelId);
        }
        return false;
    }
    const QString effLevelId = targetLevel ? targetLevel->id : reqLevelId;
    const QString effLevelKey = normKey(effLevelId);

    sceneOut = AiLayout2dScene{};

    // 1. Datum grid (axes + level metadata)
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    for (const AiGridAxis &ax : ir.grid.x) {
        sceneOut.datumGrid.xAxes.append(AiDatumLine2d{ax.id, ax.coordMm, ax.id});
    }
    for (const AiGridAxis &ay : ir.grid.y) {
        sceneOut.datumGrid.yAxes.append(AiDatumLine2d{ay.id, ay.coordMm, ay.id});
    }
    for (const AiBuildingLevel &lv : ir.levels) {
        sceneOut.datumGrid.levels.append(AiDatumLevel2d{lv.id, lv.name, lv.elevationMm});
    }
    const double spanX = ir.grid.x.size() >= 2 ? (ir.grid.x.last().coordMm - ir.grid.x.first().coordMm) : 0.0;
    const double spanY = ir.grid.y.size() >= 2 ? (ir.grid.y.last().coordMm - ir.grid.y.first().coordMm) : 0.0;
    sceneOut.datumGrid.bubblesBothSides =
        (ir.grid.x.size() > 2 || ir.grid.y.size() > 2 || spanX > 6000.0 || spanY > 6000.0);

    // 2. Index openings by host wall ID
    QHash<QString, QList<AiBuildingOpening>> openingsByWallKey;
    for (const AiBuildingOpening &o : ir.openings) {
        openingsByWallKey[normKey(o.hostWallId)].append(o);
    }

    // 3. Project walls, cutouts, and door swing clearance envelopes on the target level
    QHash<QString, AiResolvedWall> resolvedWallsByLowerId;
    QList<AiResolvedWall> levelWalls;
    AiRectMm buildingWallBounds;
    bool hasBuildingWallBounds = false;
    QList<AiRectMm> obstacleRects;

    for (const AiBuildingWall &w : ir.walls) {
        if (normKey(w.level) != effLevelKey) {
            continue;
        }
        AiResolvedWall rw;
        if (!ir.resolveWall(w, rw, errOut)) {
            return false;
        }
        if (rw.lengthMm <= kEps) {
            continue;
        }
        resolvedWallsByLowerId.insert(normKey(w.id), rw);
        levelWalls.append(rw);

        const AiRectMm wb = wallBodyAabb(rw);
        if (wb.isValid()) {
            includeRect(buildingWallBounds, hasBuildingWallBounds, wb);
            obstacleRects.append(wb);
        }

        const AiWallType *wt = ir.findWallType(w.type);
        AiBoundaryElement2d b;
        b.id = w.id;
        b.kind = QStringLiteral("segment");
        b.layer = resolveWallLayer(wt, rw);
        b.thicknessMm = rw.thicknessMm;
        b.hatchPattern = (rw.loadBearing || rw.thicknessMm >= 200.0) ? QStringLiteral("ANSI31") : QString();
        b.hatchLayer = QStringLiteral("IR_Штриховка");
        b.startMm = rw.startMm;
        b.endMm = rw.endMm;

        const double ux = (rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm;
        const double uy = (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm;
        const double wallAngleDeg = std::atan2(uy, ux) * 180.0 / kPi;
        const double halfT = std::max(0.0, rw.thicknessMm) * 0.5;

        const QList<AiBuildingOpening> wallOpenings = openingsByWallKey.value(normKey(w.id));
        for (const AiBuildingOpening &o : wallOpenings) {
            AiBoundaryCutout2d cut;
            cut.id = o.id;
            cut.kind = o.kind;
            cut.offsetMm = o.offsetMm;
            cut.widthMm = o.widthMm;
            cut.mark = o.mark;
            cut.swing = o.swing;
            b.cutouts.append(cut);

            if (o.kind == QLatin1String("door") && o.widthMm > 100.0) {
                const double side = doorSwingSideFactor(o.swing);
                if (side != 0.0) {
                    const double nx = -uy * side;
                    const double ny = ux * side;
                    AiClearanceEnvelope2d env;
                    env.id = QStringLiteral("clearance:%1").arg(o.id);
                    env.ownerId = o.id;
                    env.hostBoundaryId = w.id;
                    env.kind = QStringLiteral("arc_sweep");
                    env.layer = QStringLiteral("IR_Двери");
                    env.pivotMm = AiPoint2dMm{
                        rw.startMm.xMm + ux * o.offsetMm + nx * halfT,
                        rw.startMm.yMm + uy * o.offsetMm + ny * halfT
                    };
                    env.radiusMm = o.widthMm;
                    env.startAngleDeg = wallAngleDeg;
                    env.sweepAngleDeg = 90.0 * side;
                    env.leafAngleDeg = wallAngleDeg + 90.0 * side;
                    sceneOut.clearances.append(env);
                }
            }
        }

        sceneOut.boundaries.append(b);
    }

    if (levelWalls.isEmpty()) {
        bool hasRoomsOnLevel = false;
        for (const AiBuildingRoom &r : ir.rooms) {
            if (normKey(r.level) == effLevelKey) {
                hasRoomsOnLevel = true;
                break;
            }
        }
        if (!hasRoomsOnLevel) {
            if (errOut) {
                *errOut = QStringLiteral("На уровне '%1' отсутствуют стены и помещения для построения 2D-плана.").arg(effLevelId);
            }
            return false;
        }
    }

    // 4. Shafts (stairs + vertical engineering shafts)
    for (const AiBuildingShaft &sh : ir.shafts) {
        bool onLevel = sh.levels.isEmpty();
        for (const QString &lv : sh.levels) {
            if (normKey(lv) == effLevelKey) {
                onLevel = true;
                break;
            }
        }
        if (!onLevel) {
            continue;
        }
        AiRectMm shRect;
        if (!ir.resolveShaftBounds(sh, shRect, errOut)) {
            return false;
        }
        obstacleRects.append(shRect);
        includeRect(buildingWallBounds, hasBuildingWallBounds, shRect);

        AiLayoutSpecialElement2d sp;
        sp.id = sh.id;
        sp.boundsMm = shRect;
        if (sh.kind == QLatin1String("stair")) {
            sp.kind = QStringLiteral("stair");
            sp.layer = QStringLiteral("IR_Лестницы");
            sp.props = sh.meta;
            // Suppress centered tread label in UniversalLayout2dRenderer to avoid text/tread crossings
            sp.props.insert(QStringLiteral("mark"), QString());
        } else {
            sp.kind = QStringLiteral("cross_box");
            sp.layer = QStringLiteral("IR_Шахты");
            sp.props = sh.meta;
        }
        sceneOut.specialElements.append(sp);
    }

    // 5. Exterior dimension chains (zero internal dimension chains)
    appendExteriorDimensionChains(ir, sceneOut);

    // 6. Rooms (tags placed safely away from shafts and walls + docked explication table)
    QList<AiBuildingRoom> levelRooms;
    for (const AiBuildingRoom &r : ir.rooms) {
        if (r.level.trimmed().isEmpty() || normKey(r.level) == effLevelKey) {
            levelRooms.append(r);
        }
    }
    std::sort(levelRooms.begin(), levelRooms.end(), [](const AiBuildingRoom &a, const AiBuildingRoom &b) {
        const QString na = a.number.trimmed().isEmpty() ? a.id : a.number;
        const QString nb = b.number.trimmed().isEmpty() ? b.id : b.number;
        if (na != nb) {
            return na < nb;
        }
        return a.id < b.id;
    });

    double totalAreaM2 = 0.0;
    AiSheetTable2d explication;
    explication.title = QStringLiteral("Экспликация помещений");
    explication.headers = {QStringLiteral("№"), QStringLiteral("Наименование"), QStringLiteral("S, м²")};
    explication.colWidthsMm = {14.0, 58.0, 20.0};
    explication.dock = QStringLiteral("top_right");

    const QLocale cLoc = QLocale::c();
    for (const AiBuildingRoom &r : levelRooms) {
        AiRectMm roomBox;
        if (!ir.resolveRoomBounds(r, roomBox, errOut)) {
            return false;
        }
        const AiRectMm clearRect = subtractObstaclesPickLargest(roomBox, obstacleRects, 140.0);
        const double areaVal = (r.areaM2 > 0.0) ? r.areaM2 : roomBox.areaM2();
        totalAreaM2 += areaVal;
        const QString areaText = cLoc.toString(areaVal, 'f', 1).replace(QLatin1Char('.'), QLatin1Char(','));

        AiAnnotationItem2d tag;
        tag.id = QStringLiteral("room_tag:%1").arg(r.id);
        tag.text = r.name.trimmed().isEmpty() ? r.id : r.name.trimmed();
        tag.style = QStringLiteral("room_tag");
        tag.layer = QStringLiteral("IR_Помещения");
        tag.preferredPosMm = rectCenter(clearRect);
        tag.textHeightPaperMm = 2.5;
        tag.confinementBoundsMm = insetBox(clearRect, 150.0, 450.0);
        tag.hasConfinement = tag.confinementBoundsMm.isValid();
        tag.useLeaderIfMoved = false;
        tag.meta = QJsonObject{
            {QStringLiteral("number"), r.number.trimmed().isEmpty() ? r.id : r.number.trimmed()},
            {QStringLiteral("name"), tag.text},
            {QStringLiteral("area_m2"), areaVal},
            {QStringLiteral("area_str"), areaText}
        };
        sceneOut.annotations.append(tag);

        explication.rows.append(QStringList{
            r.number.trimmed().isEmpty() ? r.id : r.number.trimmed(),
            tag.text,
            areaText
        });
    }

    if (opts.includeRoomExplication && !explication.rows.isEmpty()) {
        explication.rows.append(QStringList{
            QString(),
            QStringLiteral("Итого"),
            cLoc.toString(totalAreaM2, 'f', 1).replace(QLatin1Char('.'), QLatin1Char(','))
        });
        sceneOut.sheetTables.append(explication);
    }

    // 7. Opening marks (only for openings with a non-empty mark)
    if (opts.includeOpeningMarks) {
        const AiPoint2dMm bldgCenter = (hasBuildingWallBounds && buildingWallBounds.isValid())
            ? rectCenter(buildingWallBounds)
            : AiPoint2dMm{spanX * 0.5, spanY * 0.5};

        for (const AiBuildingOpening &o : ir.openings) {
            const QString mark = o.mark.trimmed();
            if (mark.isEmpty()) {
                continue;
            }
            const auto wIt = resolvedWallsByLowerId.constFind(normKey(o.hostWallId));
            if (wIt == resolvedWallsByLowerId.constEnd()) {
                continue;
            }
            const AiResolvedWall &rw = wIt.value();
            if (rw.lengthMm <= kEps) {
                continue;
            }
            const double ux = (rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm;
            const double uy = (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm;
            const double midS = o.offsetMm + o.widthMm * 0.5;
            const AiPoint2dMm midPt{rw.startMm.xMm + ux * midS, rw.startMm.yMm + uy * midS};
            const double halfT = std::max(0.0, rw.thicknessMm) * 0.5;

            double nx = -uy;
            double ny = ux;
            if (o.kind == QLatin1String("door")) {
                const double swingSide = doorSwingSideFactor(o.swing);
                if (swingSide != 0.0) {
                    // Place door mark on the side opposite the door swing arc
                    nx = -uy * (-swingSide);
                    ny = ux * (-swingSide);
                }
            } else {
                // Exterior window: push slightly toward outside of building footprint
                const AiPoint2dMm pPlus{midPt.xMm + nx * 100.0, midPt.yMm + ny * 100.0};
                const AiPoint2dMm pMinus{midPt.xMm - nx * 100.0, midPt.yMm - ny * 100.0};
                const double dPlus = std::hypot(pPlus.xMm - bldgCenter.xMm, pPlus.yMm - bldgCenter.yMm);
                const double dMinus = std::hypot(pMinus.xMm - bldgCenter.xMm, pMinus.yMm - bldgCenter.yMm);
                if (dMinus > dPlus) {
                    nx = -nx;
                    ny = -ny;
                }
            }

            const AiPoint2dMm labelPt{
                midPt.xMm + nx * (halfT + 260.0),
                midPt.yMm + ny * (halfT + 260.0)
            };

            AiAnnotationItem2d ann;
            ann.id = QStringLiteral("opening_mark:%1").arg(o.id);
            ann.text = mark;
            ann.style = QStringLiteral("text");
            ann.layer = QStringLiteral("IR_Марки_Проёмов");
            ann.preferredPosMm = labelPt;
            ann.textHeightPaperMm = 2.0;
            ann.useLeaderIfMoved = false;
            ann.meta = QJsonObject{
                {QStringLiteral("background_mask"), true},
                {QStringLiteral("opening_id"), o.id}
            };
            sceneOut.annotations.append(ann);
        }
    }

    // 8. Electrical panel symbols on the target level (avoiding nearby door swings)
    if (opts.includeMepPanels) {
        for (const AiElectricalPanel &p : ir.mep.electricalPanels) {
            if (!p.level.trimmed().isEmpty() && normKey(p.level) != effLevelKey) {
                continue;
            }
            const auto wIt = resolvedWallsByLowerId.constFind(normKey(p.hostWallId));
            if (wIt == resolvedWallsByLowerId.constEnd()) {
                continue;
            }
            const AiResolvedWall &rw = wIt.value();
            if (rw.lengthMm <= kEps) {
                continue;
            }
            const double ux = (rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm;
            const double uy = (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm;
            const double clampedOff = std::max(0.0, std::min(rw.lengthMm, p.offsetMm));
            const AiPoint2dMm basePt{rw.startMm.xMm + ux * clampedOff, rw.startMm.yMm + uy * clampedOff};
            const double halfT = std::max(0.0, rw.thicknessMm) * 0.5;

            double side = 1.0;
            const QList<AiBuildingOpening> wallOpenings = openingsByWallKey.value(normKey(rw.id));
            for (const AiBuildingOpening &o : wallOpenings) {
                if (o.kind != QLatin1String("door")) {
                    continue;
                }
                if (clampedOff >= o.offsetMm - 600.0 && clampedOff <= o.offsetMm + o.widthMm + 600.0) {
                    const double dSide = doorSwingSideFactor(o.swing);
                    if (dSide != 0.0) {
                        side = -dSide;
                        break;
                    }
                }
            }

            const double nx = -uy * side;
            const double ny = ux * side;
            const AiPoint2dMm pos{
                basePt.xMm + nx * (halfT + 220.0),
                basePt.yMm + ny * (halfT + 220.0)
            };

            AiLayoutSpecialElement2d panelSym;
            panelSym.id = p.id;
            panelSym.kind = QStringLiteral("symbol");
            panelSym.layer = QStringLiteral("IR_ЭОМ");
            panelSym.boundsMm = AiRectMm{pos.xMm - 250.0, pos.yMm - 180.0, pos.xMm + 250.0, pos.yMm + 180.0};
            panelSym.props = QJsonObject{
                {QStringLiteral("symbol"), QStringLiteral("EOM_PANEL")},
                {QStringLiteral("pos"), QJsonArray{pos.xMm, pos.yMm}},
                {QStringLiteral("attributes"), QJsonObject{
                     {QStringLiteral("TAG"), p.name.trimmed().isEmpty() ? p.id : p.name.trimmed()}
                 }}
            };
            sceneOut.specialElements.append(panelSym);
        }
    }

    const QString lvlLabel = (targetLevel && !targetLevel->name.trimmed().isEmpty())
        ? targetLevel->name.trimmed()
        : effLevelId;
    populateCommonSheetMeta(
        ir,
        opts,
        QStringLiteral("План (%1)").arg(lvlLabel),
        sceneOut.sheet);

    return AiLayout2dEngine::compose(sceneOut, overrides, errOut);
}

namespace cadx02_detail {

QString formatScaleLabel(double denom)
{
    if (denom >= 1.0) {
        return QStringLiteral("1:%1").arg(qRound(denom));
    }
    const double inv = std::max(1.0, std::round(1.0 / std::max(1e-6, denom)));
    return QStringLiteral("%1:1").arg(qRound(inv));
}

QString formatElevationLabel(double elevationMm, const QString &profileId)
{
    const QString fam = AiDomainGuide::normalizeStandardsProfileId(profileId);
    if (fam == QLatin1String("ASME_Y14")) {
        const bool neg = elevationMm < -0.5;
        const long totalInches = std::lround(std::abs(elevationMm) / 25.4);
        const long feet = totalInches / 12L;
        const long inches = totalInches % 12L;
        if (totalInches == 0L) {
            return QStringLiteral("0'-0\"");
        }
        return QStringLiteral("%1%2'-%3\"")
            .arg(neg ? QStringLiteral("-") : QStringLiteral("+"))
            .arg(feet)
            .arg(inches);
    }

    const double meters = elevationMm / 1000.0;
    QString sign;
    if (elevationMm > 0.5) {
        sign = QStringLiteral("+");
    } else if (elevationMm < -0.5) {
        sign = QStringLiteral("-");
    } else if (fam != QLatin1String("RU_GOST")) {
        sign = QStringLiteral("±");
    }
    QString num = QLocale::c().toString(std::abs(meters), 'f', 3);
    if (fam == QLatin1String("RU_GOST")) {
        num.replace(QLatin1Char('.'), QLatin1Char(','));
    }
    return sign + num;
}

struct BuildingVerticalEnvelope
{
    double zGround = -300.0;
    double zFirstFloor = 0.0;
    double zEaves = 3000.0;
    double zRidge = 3400.0;
    double roofOverhangMm = 0.0;
    double roofSlopeDeg = 0.0;
    QString roofType;
    QString ridgeAxis = QStringLiteral("x");
    QList<AiBuildingLevel> sortedLevels;
    QHash<QString, double> levelTopZByLowerId;
};

BuildingVerticalEnvelope computeVerticalEnvelope(const AiBuildingIr &ir)
{
    BuildingVerticalEnvelope env;
    env.sortedLevels = ir.levels;
    std::sort(env.sortedLevels.begin(), env.sortedLevels.end(), [](const AiBuildingLevel &a, const AiBuildingLevel &b) {
        return a.elevationMm < b.elevationMm;
    });

    if (env.sortedLevels.isEmpty()) {
        return env;
    }

    QSet<QString> levelsWithWalls;
    for (const AiBuildingWall &w : ir.walls) {
        levelsWithWalls.insert(w.level.trimmed().toLower());
    }

    env.zGround = env.sortedLevels.first().elevationMm;
    env.zFirstFloor = env.sortedLevels.first().elevationMm;
    for (const AiBuildingLevel &lv : env.sortedLevels) {
        if (std::abs(lv.elevationMm) < 150.0) {
            env.zFirstFloor = lv.elevationMm;
            break;
        }
    }
    if (std::abs(env.zGround - env.zFirstFloor) < 1.0) {
        env.zGround = env.zFirstFloor - 300.0;
    }

    for (int i = 0; i < env.sortedLevels.size(); ++i) {
        const AiBuildingLevel &lv = env.sortedLevels.at(i);
        double topZ = lv.elevationMm + std::max(2400.0, lv.clearHeightMm + lv.slabThicknessMm);
        if (i + 1 < env.sortedLevels.size()) {
            const double nextElev = env.sortedLevels.at(i + 1).elevationMm;
            if (nextElev > lv.elevationMm + 100.0) {
                topZ = nextElev;
            }
        }
        env.levelTopZByLowerId.insert(lv.id.trimmed().toLower(), topZ);
    }

    double maxWallTop = env.zFirstFloor + 3000.0;
    for (const AiBuildingLevel &lv : env.sortedLevels) {
        if (levelsWithWalls.contains(lv.id.trimmed().toLower())) {
            maxWallTop = std::max(maxWallTop, env.levelTopZByLowerId.value(lv.id.trimmed().toLower(), lv.elevationMm + 3000.0));
        }
    }

    if (ir.roof.present) {
        env.roofType = ir.roof.type.trimmed().toLower();
        if (env.roofType.isEmpty()) env.roofType = QStringLiteral("gable");
        env.roofOverhangMm = std::max(0.0, ir.roof.overhangMm);
        env.roofSlopeDeg = std::max(0.0, ir.roof.slopeDeg);
        env.ridgeAxis = ir.roof.ridgeAxis.trimmed().toLower();
        if (env.ridgeAxis != QLatin1String("y")) {
            env.ridgeAxis = QStringLiteral("x");
        }
        if (const AiBuildingLevel *baseLv = ir.findLevel(ir.roof.baseLevel)) {
            if (levelsWithWalls.contains(baseLv->id.trimmed().toLower())) {
                env.zEaves = env.levelTopZByLowerId.value(baseLv->id.trimmed().toLower(), maxWallTop);
            } else {
                env.zEaves = baseLv->elevationMm;
            }
        } else {
            env.zEaves = maxWallTop;
        }
        env.zRidge = (ir.roof.ridgeElevationMm > env.zEaves + 100.0)
            ? ir.roof.ridgeElevationMm
            : (env.zEaves + 1800.0);
    } else {
        env.roofType = QStringLiteral("flat");
        env.zEaves = maxWallTop;
        env.zRidge = env.zEaves + 400.0;
    }

    return env;
}

struct ResolvedBuildingEnvelope
{
    double minX = 0.0;
    double maxX = 10000.0;
    double minY = 0.0;
    double maxY = 9000.0;
    QList<AiResolvedWall> walls;
    QHash<QString, QList<AiBuildingOpening>> openingsByWallKey;
    QHash<QString, AiBuildingWall> rawWallByKey;
};

bool collectResolvedEnvelope(const AiBuildingIr &ir, ResolvedBuildingEnvelope &out, QString *errOut)
{
    bool hasX = false, hasY = false;
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    auto incX = [&](double x) {
        if (!hasX) { minX = maxX = x; hasX = true; }
        else { minX = std::min(minX, x); maxX = std::max(maxX, x); }
    };
    auto incY = [&](double y) {
        if (!hasY) { minY = maxY = y; hasY = true; }
        else { minY = std::min(minY, y); maxY = std::max(maxY, y); }
    };

    for (const AiGridAxis &ax : ir.grid.x) incX(ax.coordMm);
    for (const AiGridAxis &ay : ir.grid.y) incY(ay.coordMm);

    for (const AiBuildingWall &w : ir.walls) {
        AiResolvedWall rw;
        if (!ir.resolveWall(w, rw, errOut)) {
            return false;
        }
        if (rw.lengthMm <= kEps) {
            continue;
        }
        out.walls.append(rw);
        out.rawWallByKey.insert(normKey(w.id), w);
        const double halfT = std::max(0.0, rw.thicknessMm) * 0.5;
        incX(rw.startMm.xMm - halfT);
        incX(rw.startMm.xMm + halfT);
        incX(rw.endMm.xMm - halfT);
        incX(rw.endMm.xMm + halfT);
        incY(rw.startMm.yMm - halfT);
        incY(rw.startMm.yMm + halfT);
        incY(rw.endMm.yMm - halfT);
        incY(rw.endMm.yMm + halfT);
    }

    for (const AiBuildingOpening &o : ir.openings) {
        out.openingsByWallKey[normKey(o.hostWallId)].append(o);
    }

    if (!hasX || !hasY || maxX - minX < 100.0 || maxY - minY < 100.0) {
        if (errOut) {
            *errOut = QStringLiteral("Недостаточно координат осей или стен в project_twin.json для построения разрезов и фасадов.");
        }
        return false;
    }
    out.minX = minX;
    out.maxX = maxX;
    out.minY = minY;
    out.maxY = maxY;
    return true;
}

void addPolySpecial(AiLayout2dScene &scene,
                    const QString &id,
                    const QString &layer,
                    const QList<AiPoint2dMm> &pts,
                    bool closed,
                    double lwMm,
                    short color,
                    const QString &hatchPattern = QString())
{
    if (pts.size() < 2) {
        return;
    }
    AiRectMm b{pts.first().xMm, pts.first().yMm, pts.first().xMm, pts.first().yMm};
    QJsonArray ptArr;
    for (const AiPoint2dMm &pt : pts) {
        b.minX = std::min(b.minX, pt.xMm);
        b.minY = std::min(b.minY, pt.yMm);
        b.maxX = std::max(b.maxX, pt.xMm);
        b.maxY = std::max(b.maxY, pt.yMm);
        ptArr.append(QJsonArray{pt.xMm, pt.yMm});
    }
    if (std::abs(b.maxX - b.minX) < 1.0) {
        b.minX -= 25.0;
        b.maxX += 25.0;
    }
    if (std::abs(b.maxY - b.minY) < 1.0) {
        b.minY -= 25.0;
        b.maxY += 25.0;
    }

    AiLayoutSpecialElement2d sp;
    sp.id = id;
    sp.kind = QStringLiteral("polyline");
    sp.layer = layer;
    sp.boundsMm = b;
    sp.props = QJsonObject{
        {QStringLiteral("points"), ptArr},
        {QStringLiteral("closed"), closed},
        {QStringLiteral("lineweight_mm"), lwMm},
        {QStringLiteral("color"), color}
    };
    if (!hatchPattern.isEmpty()) {
        sp.props.insert(QStringLiteral("hatch_pattern"), hatchPattern);
    }
    scene.specialElements.append(sp);
}

void addSymbolSpecial(AiLayout2dScene &scene,
                      const QString &id,
                      const QString &layer,
                      const QString &symbolName,
                      const AiRectMm &bounds,
                      const AiPoint2dMm &pos,
                      double xScale,
                      double yScale,
                      const QJsonObject &attrs = QJsonObject())
{
    AiLayoutSpecialElement2d sp;
    sp.id = id;
    sp.kind = QStringLiteral("symbol");
    sp.layer = layer;
    sp.boundsMm = bounds;
    sp.props = QJsonObject{
        {QStringLiteral("symbol"), symbolName},
        {QStringLiteral("pos"), QJsonArray{pos.xMm, pos.yMm}},
        {QStringLiteral("x_scale"), xScale},
        {QStringLiteral("y_scale"), yScale}
    };
    if (!attrs.isEmpty()) {
        sp.props.insert(QStringLiteral("attributes"), attrs);
    }
    scene.specialElements.append(sp);
}

void addLevelMarksRight(AiLayout2dScene &scene,
                        const AiBuildingIr &ir,
                        const BuildingVerticalEnvelope &env,
                        double anchorU,
                        const QString &profileId)
{
    struct ElevTarget {
        double z;
        QString key;
    };
    QList<ElevTarget> targets;
    auto pushZ = [&](double z, const QString &key) {
        for (const ElevTarget &ex : targets) {
            if (std::abs(ex.z - z) < 80.0) {
                return;
            }
        }
        targets.append(ElevTarget{z, key});
    };

    if (env.zGround < env.zFirstFloor - 80.0) {
        pushZ(env.zGround, QStringLiteral("ground"));
    }
    for (const AiBuildingLevel &lv : env.sortedLevels) {
        pushZ(lv.elevationMm, lv.id);
    }
    if (ir.roof.present && env.zRidge > env.zEaves + 100.0) {
        pushZ(env.zRidge, QStringLiteral("ridge"));
    } else if (env.zEaves > env.zFirstFloor + 500.0) {
        pushZ(env.zEaves, QStringLiteral("eaves"));
    }

    std::sort(targets.begin(), targets.end(), [](const ElevTarget &a, const ElevTarget &b) {
        return a.z < b.z;
    });

    const double baseX = anchorU + 1200.0;
    const double leaderX = anchorU + 250.0;
    double prevZ = -1e9;
    bool staggered = false;

    for (int i = 0; i < targets.size(); ++i) {
        const ElevTarget &t = targets.at(i);
        if (i > 0 && std::abs(t.z - prevZ) < 1100.0) {
            staggered = !staggered;
        } else {
            staggered = false;
        }
        prevZ = t.z;

        const double xPos = staggered ? (baseX + 2000.0) : baseX;
        const QString lbl = formatElevationLabel(t.z, profileId);

        AiLayoutSpecialElement2d lm;
        lm.id = QStringLiteral("lvl_%1").arg(t.key);
        lm.kind = QStringLiteral("level_mark");
        lm.layer = QStringLiteral("IR_Отметки");
        lm.boundsMm = AiRectMm{leaderX, t.z, xPos + 1500.0, t.z + 750.0};
        lm.props = QJsonObject{
            {QStringLiteral("pos"), QJsonArray{xPos, t.z}},
            {QStringLiteral("leader_to"), QJsonArray{leaderX, t.z}},
            {QStringLiteral("level"), lbl}
        };
        scene.specialElements.append(lm);
    }
}

void addVerticalElevationDims(AiLayout2dScene &scene,
                              const AiBuildingIr &ir,
                              const BuildingVerticalEnvelope &env)
{
    QList<double> rawZ;
    rawZ.append(env.zGround);
    for (const AiBuildingLevel &lv : env.sortedLevels) {
        rawZ.append(lv.elevationMm);
    }
    rawZ.append(env.zEaves);
    if (ir.roof.present && env.zRidge > env.zEaves + 100.0) {
        rawZ.append(env.zRidge);
    }
    std::sort(rawZ.begin(), rawZ.end());

    QList<double> uniq;
    for (double z : rawZ) {
        if (uniq.isEmpty() || std::abs(z - uniq.last()) >= 120.0) {
            uniq.append(z);
        }
    }
    if (uniq.size() >= 2) {
        AiDimensionChain2d v1;
        v1.id = QStringLiteral("dim_z_levels");
        v1.orientation = QStringLiteral("vertical");
        v1.side = QStringLiteral("left");
        v1.tier = 1;
        v1.stationsMm = uniq;
        v1.layer = QStringLiteral("IR_Размеры");
        scene.dimensionChains.append(v1);

        if (uniq.size() >= 3) {
            AiDimensionChain2d v2;
            v2.id = QStringLiteral("dim_z_overall");
            v2.orientation = QStringLiteral("vertical");
            v2.side = QStringLiteral("left");
            v2.tier = 2;
            v2.stationsMm = {uniq.first(), uniq.last()};
            v2.layer = QStringLiteral("IR_Размеры");
            scene.dimensionChains.append(v2);
        }
    }
}

void addHorizontalAxisDims(AiLayout2dScene &scene)
{
    QList<double> stations;
    for (const AiDatumLine2d &ax : scene.datumGrid.xAxes) {
        stations.append(ax.coordMm);
    }
    std::sort(stations.begin(), stations.end());
    QList<double> uniq;
    for (double s : stations) {
        if (uniq.isEmpty() || std::abs(s - uniq.last()) > 1.0) {
            uniq.append(s);
        }
    }
    if (uniq.size() >= 2) {
        AiDimensionChain2d h1;
        h1.id = QStringLiteral("dim_u_axes");
        h1.orientation = QStringLiteral("horizontal");
        h1.side = QStringLiteral("bottom");
        h1.tier = 1;
        h1.stationsMm = uniq;
        h1.layer = QStringLiteral("IR_Размеры");
        scene.dimensionChains.append(h1);

        if (uniq.size() >= 3) {
            AiDimensionChain2d h2;
            h2.id = QStringLiteral("dim_u_overall");
            h2.orientation = QStringLiteral("horizontal");
            h2.side = QStringLiteral("bottom");
            h2.tier = 2;
            h2.stationsMm = {uniq.first(), uniq.last()};
            h2.layer = QStringLiteral("IR_Размеры");
            scene.dimensionChains.append(h2);
        }
    }
}

void addRoofProfile(AiLayout2dScene &scene,
                    const AiBuildingIr &ir,
                    const BuildingVerticalEnvelope &env,
                    double uMin,
                    double uMax,
                    bool perpendicularToRidge,
                    bool isCut)
{
    const double oh = env.roofOverhangMm;
    const double leftX = uMin - oh;
    const double rightX = uMax + oh;
    const double span = std::max(1000.0, uMax - uMin);
    const double midU = (uMin + uMax) * 0.5;

    if (!ir.roof.present || env.roofType == QLatin1String("flat")) {
        AiBoundaryElement2d slab;
        slab.id = QStringLiteral("roof_flat_slab");
        slab.kind = QStringLiteral("rect");
        slab.layer = isCut ? QStringLiteral("IR_Перекрытия") : QStringLiteral("IR_Кровля");
        slab.hatchPattern = isCut ? QStringLiteral("ANSI31") : QString();
        slab.boundsMm = AiRectMm{uMin - 150.0, env.zEaves - 200.0, uMax + 150.0, env.zRidge};
        scene.boundaries.append(slab);
        return;
    }

    const double slopeTan = env.roofSlopeDeg > 1.0
        ? std::tan(env.roofSlopeDeg * kPi / 180.0)
        : ((env.zRidge - env.zEaves) / (span * 0.5));
    const double eaveDrop = std::min(380.0, std::max(0.0, oh * slopeTan));
    const double zEaveTip = env.zEaves - eaveDrop;
    const double roofThk = 220.0;

    if (perpendicularToRidge || env.roofType == QLatin1String("hip")) {
        const bool showTrapezoid = (!perpendicularToRidge && env.roofType == QLatin1String("hip"));
        const double hipInset = showTrapezoid ? std::min(span * 0.25, 1800.0) : 0.0;

        if (isCut && perpendicularToRidge) {
            QList<AiPoint2dMm> rafterPoly = {
                AiPoint2dMm{leftX, zEaveTip},
                AiPoint2dMm{midU, env.zRidge},
                AiPoint2dMm{rightX, zEaveTip},
                AiPoint2dMm{rightX, zEaveTip + roofThk},
                AiPoint2dMm{midU, env.zRidge + roofThk},
                AiPoint2dMm{leftX, zEaveTip + roofThk}
            };
            addPolySpecial(scene, QStringLiteral("roof_cut_rafters"), QStringLiteral("IR_Кровля"),
                           rafterPoly, true, 0.50, 7, QStringLiteral("ANSI31"));
        } else if (showTrapezoid) {
            QList<AiPoint2dMm> hipPoly = {
                AiPoint2dMm{leftX, zEaveTip},
                AiPoint2dMm{uMin + hipInset, env.zRidge},
                AiPoint2dMm{uMax - hipInset, env.zRidge},
                AiPoint2dMm{rightX, zEaveTip}
            };
            addPolySpecial(scene, QStringLiteral("roof_hip_profile"), QStringLiteral("IR_Кровля"),
                           hipPoly, true, 0.50, 7);
        } else {
            // Triangle gable roof elevation (eave fascia + upper slope + pediment line)
            QList<AiPoint2dMm> gableOuter = {
                AiPoint2dMm{leftX, zEaveTip},
                AiPoint2dMm{midU, env.zRidge + roofThk},
                AiPoint2dMm{rightX, zEaveTip},
                AiPoint2dMm{rightX, zEaveTip + 140.0},
                AiPoint2dMm{midU, env.zRidge + 140.0 + roofThk * 0.35},
                AiPoint2dMm{leftX, zEaveTip + 140.0}
            };
            addPolySpecial(scene, QStringLiteral("roof_gable_fascia"), QStringLiteral("IR_Кровля"),
                           gableOuter, true, 0.50, 7);
            addPolySpecial(scene, QStringLiteral("roof_gable_pediment"), QStringLiteral("IR_Фасад_Контур"),
                           {AiPoint2dMm{uMin, env.zEaves}, AiPoint2dMm{midU, env.zRidge}, AiPoint2dMm{uMax, env.zEaves}},
                           false, 0.35, 7);
        }
    } else {
        // Gable roof seen or cut parallel to ridge: horizontal eave + ridge silhouette
        addPolySpecial(scene, QStringLiteral("roof_eave_band"), QStringLiteral("IR_Кровля"),
                       {
                           AiPoint2dMm{leftX, zEaveTip},
                           AiPoint2dMm{rightX, zEaveTip},
                           AiPoint2dMm{rightX, env.zRidge},
                           AiPoint2dMm{leftX, env.zRidge}
                       },
                       true, 0.50, 7);
        addPolySpecial(scene, QStringLiteral("roof_eave_soffit"), QStringLiteral("IR_Кровля"),
                       {
                           AiPoint2dMm{leftX, zEaveTip + 220.0},
                           AiPoint2dMm{rightX, zEaveTip + 220.0}
                       },
                       false, 0.25, 7);
    }
}

void translatePointX(AiPoint2dMm &pt, double dx)
{
    pt.xMm += dx;
}

void translateRectX(AiRectMm &r, double dx)
{
    if (r.isValid()) {
        r.minX += dx;
        r.maxX += dx;
    }
}

void translateSceneX(AiLayout2dScene &scene, double dx)
{
    if (std::abs(dx) < 1e-6) {
        return;
    }
    for (AiDatumLine2d &ax : scene.datumGrid.xAxes) {
        ax.coordMm += dx;
    }
    for (AiBoundaryElement2d &b : scene.boundaries) {
        translatePointX(b.startMm, dx);
        translatePointX(b.endMm, dx);
        translateRectX(b.boundsMm, dx);
        for (AiPoint2dMm &v : b.verticesMm) {
            translatePointX(v, dx);
        }
        for (QList<AiPoint2dMm> &poly : b.resolvedPolygonsMm) {
            for (AiPoint2dMm &v : poly) {
                translatePointX(v, dx);
            }
        }
    }
    for (AiClearanceEnvelope2d &c : scene.clearances) {
        translatePointX(c.pivotMm, dx);
        translateRectX(c.rectMm, dx);
    }
    for (AiDimensionChain2d &dc : scene.dimensionChains) {
        if (dc.orientation == QLatin1String("vertical")) {
            dc.anchorCoordMm += dx;
            dc.resolvedOffsetCoordMm += dx;
        } else {
            for (double &st : dc.stationsMm) {
                st += dx;
            }
        }
    }
    for (AiAnnotationItem2d &an : scene.annotations) {
        translatePointX(an.preferredPosMm, dx);
        translatePointX(an.placedPosMm, dx);
        if (an.hasConfinement) {
            translateRectX(an.confinementBoundsMm, dx);
        }
    }
    for (AiLayoutSpecialElement2d &sp : scene.specialElements) {
        translateRectX(sp.boundsMm, dx);
        if (sp.props.contains(QStringLiteral("pos"))) {
            const QJsonArray pArr = sp.props.value(QStringLiteral("pos")).toArray();
            if (pArr.size() >= 2) {
                sp.props.insert(QStringLiteral("pos"), QJsonArray{pArr.at(0).toDouble() + dx, pArr.at(1).toDouble()});
            }
        }
        if (sp.props.contains(QStringLiteral("leader_to"))) {
            const QJsonArray lArr = sp.props.value(QStringLiteral("leader_to")).toArray();
            if (lArr.size() >= 2) {
                sp.props.insert(QStringLiteral("leader_to"), QJsonArray{lArr.at(0).toDouble() + dx, lArr.at(1).toDouble()});
            }
        }
        if (sp.props.contains(QStringLiteral("points"))) {
            const QJsonArray pts = sp.props.value(QStringLiteral("points")).toArray();
            QJsonArray shifted;
            for (const QJsonValue &pv : pts) {
                const QJsonArray pa = pv.toArray();
                if (pa.size() >= 2) {
                    shifted.append(QJsonArray{pa.at(0).toDouble() + dx, pa.at(1).toDouble()});
                }
            }
            sp.props.insert(QStringLiteral("points"), shifted);
        }
    }
    translateRectX(scene.contentBoundsMm, dx);
    translateRectX(scene.totalBoundsMm, dx);
    translatePointX(scene.sheet.viewCenterModelMm, dx);
}

QJsonArray paddedBBoxJson(const AiRectMm &b, double padMm = 300.0)
{
    return QJsonArray{
        b.minX - padMm,
        b.minY - padMm,
        b.maxX + padMm,
        b.maxY + padMm
    };
}

} // namespace cadx02_detail

QJsonObject AiTwinProjectedView::toJson() const
{
    return QJsonObject{
        {QStringLiteral("view_kind"), viewKind},
        {QStringLiteral("title"), title},
        {QStringLiteral("sheet_name"), sheetName},
        {QStringLiteral("model_offset_x_mm"), modelOffsetXMm},
        {QStringLiteral("placed_total_bounds_mm"), placedTotalBoundsMm.toJsonArray()},
        {QStringLiteral("scene_summary"), scene.buildSummaryJson()}
    };
}

QJsonObject AiTwinMultiViewBundle::toDwgBuilderRequestJson(const QString &outputPath,
                                                             bool alsoRenderPreview) const
{
    QJsonArray layoutScenesArr;
    for (const AiTwinProjectedView &v : views) {
        layoutScenesArr.append(v.scene.toLayoutSceneJson());
    }

    const QString scaleLabel = cadx02_detail::formatScaleLabel(commonScaleDenom > 0.0 ? commonScaleDenom : 100.0);
    const QString prof = standardsProfile.trimmed().isEmpty() ? QStringLiteral("RU_GOST") : standardsProfile.trimmed();
    const bool singleSheet = (layoutMode.trimmed().compare(QLatin1String("single_sheet"), Qt::CaseInsensitive) == 0);

    QJsonArray sheetsArr;
    if (singleSheet) {
        QJsonArray viewportsArr;
        for (const AiTwinProjectedView &v : views) {
            const AiRectMm b = v.placedTotalBoundsMm.isValid() ? v.placedTotalBoundsMm : v.scene.totalBoundsMm;
            viewportsArr.append(QJsonObject{
                {QStringLiteral("title"), v.title},
                {QStringLiteral("model_bbox"), cadx02_detail::paddedBBoxJson(b)},
                {QStringLiteral("scale"), scaleLabel},
                {QStringLiteral("show_border"), true}
            });
        }
        const QString fmt = (!preferredSheetFormat.trimmed().isEmpty() &&
                             preferredSheetFormat.trimmed().compare(QLatin1String("AUTO"), Qt::CaseInsensitive) != 0)
            ? preferredSheetFormat.trimmed().toUpper()
            : QStringLiteral("A1");
        QJsonObject sh{
            {QStringLiteral("name"), QStringLiteral("Разрез и фасады")},
            {QStringLiteral("sheet"), QStringLiteral("1")},
            {QStringLiteral("format"), fmt},
            {QStringLiteral("landscape"), true},
            {QStringLiteral("scale"), scaleLabel},
            {QStringLiteral("drawing_title"), QStringLiteral("Разрез и фасады")},
            {QStringLiteral("standard_profile"), prof},
            {QStringLiteral("viewports"), viewportsArr}
        };
        if (!projectCode.trimmed().isEmpty()) sh.insert(QStringLiteral("code"), projectCode.trimmed());
        if (!projectName.trimmed().isEmpty()) sh.insert(QStringLiteral("project_name"), projectName.trimmed());
        if (!stage.trimmed().isEmpty()) sh.insert(QStringLiteral("stage"), stage.trimmed());
        sheetsArr.append(sh);
    } else {
        for (int i = 0; i < views.size(); ++i) {
            const AiTwinProjectedView &v = views.at(i);
            const AiRectMm b = v.placedTotalBoundsMm.isValid() ? v.placedTotalBoundsMm : v.scene.totalBoundsMm;
            const QString fmt = (!preferredSheetFormat.trimmed().isEmpty() &&
                                 preferredSheetFormat.trimmed().compare(QLatin1String("AUTO"), Qt::CaseInsensitive) != 0)
                ? preferredSheetFormat.trimmed().toUpper()
                : (v.scene.sheet.resolvedFormat.isEmpty() ? QStringLiteral("A3") : v.scene.sheet.resolvedFormat);
            QJsonObject sh{
                {QStringLiteral("name"), v.sheetName.isEmpty() ? v.title : v.sheetName},
                {QStringLiteral("sheet"), QString::number(i + 1)},
                {QStringLiteral("format"), fmt},
                {QStringLiteral("landscape"), true},
                {QStringLiteral("scale"), scaleLabel},
                {QStringLiteral("drawing_title"), v.title},
                {QStringLiteral("standard_profile"), prof},
                {QStringLiteral("model_bbox"), cadx02_detail::paddedBBoxJson(b)}
            };
            if (!projectCode.trimmed().isEmpty()) sh.insert(QStringLiteral("code"), projectCode.trimmed());
            if (!projectName.trimmed().isEmpty()) sh.insert(QStringLiteral("project_name"), projectName.trimmed());
            if (!stage.trimmed().isEmpty()) sh.insert(QStringLiteral("stage"), stage.trimmed());
            sheetsArr.append(sh);
        }
    }

    QJsonObject req{
        {QStringLiteral("scale"), scaleLabel},
        {QStringLiteral("units"), QStringLiteral("mm")},
        {QStringLiteral("standard_profile"), prof},
        {QStringLiteral("auto_resolve_overlaps"), false},
        {QStringLiteral("also_render_preview"), alsoRenderPreview},
        {QStringLiteral("layout_scenes"), layoutScenesArr},
        {QStringLiteral("sheets"), sheetsArr}
    };
    if (!outputPath.trimmed().isEmpty()) {
        req.insert(QStringLiteral("output_path"), outputPath.trimmed());
    }
    return req;
}

QJsonObject AiTwinMultiViewBundle::buildSummaryJson() const
{
    QJsonArray vArr;
    for (const AiTwinProjectedView &v : views) {
        vArr.append(v.toJson());
    }
    return QJsonObject{
        {QStringLiteral("standards_profile"), standardsProfile},
        {QStringLiteral("layout_mode"), layoutMode},
        {QStringLiteral("common_scale"), cadx02_detail::formatScaleLabel(commonScaleDenom)},
        {QStringLiteral("views_count"), views.size()},
        {QStringLiteral("views"), vArr}
    };
}

bool AiTwinDwgProjector::projectSection(const AiBuildingIr &ir,
                                        const AiTwinProjectionOptions &opts,
                                        AiLayout2dScene &sceneOut,
                                        const AiSheetOverrides *overrides,
                                        QString *errOut)
{
    if (opts.failOnValidationErrors) {
        const AiIrValidationReport val = ir.validate();
        if (!val.ok) {
            if (errOut) {
                *errOut = QStringLiteral("Модель project_twin.json содержит ошибки валидации (%1).").arg(val.errors.size());
            }
            return false;
        }
    }
    if (!ir.isAecDomain()) {
        if (errOut) {
            *errOut = QStringLiteral("Построение архитектурного 2D-разреза доступно только для домена aec_building_v1.");
        }
        return false;
    }
    if (ir.levels.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("В project_twin.json отсутствуют отметки этажей (datums.z) для построения разреза.");
        }
        return false;
    }

    const QString cutAxis = opts.sectionAxis.trimmed().isEmpty()
        ? QStringLiteral("y")
        : opts.sectionAxis.trimmed().toLower();
    if (cutAxis != QLatin1String("x") && cutAxis != QLatin1String("y")) {
        if (errOut) {
            *errOut = QStringLiteral("Некорректная ось разреза section_axis='%1' (допустимы 'x' или 'y').").arg(opts.sectionAxis);
        }
        return false;
    }

    cadx02_detail::ResolvedBuildingEnvelope env2d;
    if (!cadx02_detail::collectResolvedEnvelope(ir, env2d, errOut)) {
        return false;
    }
    const cadx02_detail::BuildingVerticalEnvelope vEnv = cadx02_detail::computeVerticalEnvelope(ir);
    const QString profId = AiDomainGuide::normalizeStandardsProfileId(ir.project.standardsProfile);

    const bool alongX = (cutAxis == QLatin1String("y"));
    double cutCoord = alongX ? (env2d.minY + env2d.maxY) * 0.5 : (env2d.minX + env2d.maxX) * 0.5;
    if (opts.hasSectionCutCoord) {
        cutCoord = opts.sectionCutCoordMm;
    } else {
        for (const AiBuildingShaft &sh : ir.shafts) {
            if (sh.kind == QLatin1String("stair")) {
                AiRectMm r;
                if (ir.resolveShaftBounds(sh, r, nullptr) && r.isValid()) {
                    cutCoord = alongX ? ((r.minY + r.maxY) * 0.5) : ((r.minX + r.maxX) * 0.5);
                    break;
                }
            }
        }
    }

    const double uMin = alongX ? env2d.minX : env2d.minY;
    const double uMax = alongX ? env2d.maxX : env2d.maxY;
    auto coordU = [&](const AiPoint2dMm &pt) { return alongX ? pt.xMm : pt.yMm; };
    auto coordV = [&](const AiPoint2dMm &pt) { return alongX ? pt.yMm : pt.xMm; };

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.bubblesBothSides = false;
    const QList<AiGridAxis> &srcAxes = alongX ? ir.grid.x : ir.grid.y;
    for (const AiGridAxis &ax : srcAxes) {
        sceneOut.datumGrid.xAxes.append(AiDatumLine2d{ax.id, ax.coordMm, ax.id});
    }

    // 1. Ground line
    cadx02_detail::addPolySpecial(
        sceneOut,
        QStringLiteral("sec_ground_line"),
        QStringLiteral("IR_Земля"),
        {AiPoint2dMm{uMin - 1200.0, vEnv.zGround}, AiPoint2dMm{uMax + 1200.0, vEnv.zGround}},
        false, 0.50, 7);

    // 2. Plinth / foundation strip and inter-floor structural slabs
    if (vEnv.zGround < vEnv.zFirstFloor - 20.0) {
        AiBoundaryElement2d plinth;
        plinth.id = QStringLiteral("sec_plinth_slab");
        plinth.kind = QStringLiteral("rect");
        plinth.layer = QStringLiteral("IR_Фундамент");
        plinth.hatchPattern = QStringLiteral("ANSI31");
        plinth.boundsMm = AiRectMm{uMin - 220.0, vEnv.zGround - 300.0, uMax + 220.0, vEnv.zFirstFloor};
        sceneOut.boundaries.append(plinth);
    }
    for (const AiBuildingLevel &lv : vEnv.sortedLevels) {
        if (lv.elevationMm < vEnv.zFirstFloor - 10.0) {
            continue;
        }
        const double slabT = std::max(160.0, lv.slabThicknessMm > 10.0 ? lv.slabThicknessMm : 200.0);
        AiBoundaryElement2d slab;
        slab.id = QStringLiteral("sec_slab_%1").arg(lv.id);
        slab.kind = QStringLiteral("rect");
        slab.layer = QStringLiteral("IR_Перекрытия");
        slab.hatchPattern = QStringLiteral("ANSI31");
        slab.boundsMm = AiRectMm{uMin - 200.0, lv.elevationMm - slabT, uMax + 200.0, lv.elevationMm};
        sceneOut.boundaries.append(slab);
    }

    // 3. Walls intersected by the section cut plane (plus windows/doors in cut or background)
    int cutElemSeq = 0;
    for (const AiResolvedWall &rw : env2d.walls) {
        const AiBuildingLevel *lv = ir.findLevel(rw.level);
        if (!lv) continue;
        const double z0 = lv->elevationMm;
        const double z1 = vEnv.levelTopZByLowerId.value(normKey(lv->id), z0 + 3000.0);
        const double uA = coordU(rw.startMm), uB = coordU(rw.endMm);
        const double vA = coordV(rw.startMm), vB = coordV(rw.endMm);
        const double vMin = std::min(vA, vB), vMax = std::max(vA, vB);
        const double halfT = std::max(60.0, rw.thicknessMm * 0.5);
        const double dv = std::abs(vB - vA);

        if (dv >= 100.0 && cutCoord >= vMin - 50.0 && cutCoord <= vMax + 50.0) {
            const double t = (vB == vA) ? 0.5 : std::max(0.0, std::min(1.0, (cutCoord - vA) / (vB - vA)));
            const double uCut = uA + t * (uB - uA);
            const double sCut = t * rw.lengthMm;
            const double cutHalfU = halfT / std::max(0.3, dv / rw.lengthMm);

            const AiBuildingOpening *cutOpen = nullptr;
            const QList<AiBuildingOpening> wOpens = env2d.openingsByWallKey.value(normKey(rw.id));
            for (const AiBuildingOpening &o : wOpens) {
                if (sCut >= o.offsetMm - 20.0 && sCut <= o.offsetMm + o.widthMm + 20.0) {
                    cutOpen = &o;
                    break;
                }
            }

            if (cutOpen) {
                const double oz0 = z0 + std::max(0.0, cutOpen->sillMm);
                const double oz1 = std::min(z1, oz0 + std::max(300.0, cutOpen->heightMm));
                if (oz0 > z0 + 50.0) {
                    AiBoundaryElement2d sillW;
                    sillW.id = QStringLiteral("sec_wall_%1_sill_%2").arg(rw.id).arg(++cutElemSeq);
                    sillW.kind = QStringLiteral("rect");
                    sillW.layer = QStringLiteral("IR_Стены_Наруж");
                    sillW.hatchPattern = QStringLiteral("ANSI31");
                    sillW.boundsMm = AiRectMm{uCut - cutHalfU, z0, uCut + cutHalfU, oz0};
                    sceneOut.boundaries.append(sillW);
                }
                if (z1 > oz1 + 50.0) {
                    AiBoundaryElement2d lintelW;
                    lintelW.id = QStringLiteral("sec_wall_%1_lint_%2").arg(rw.id).arg(++cutElemSeq);
                    lintelW.kind = QStringLiteral("rect");
                    lintelW.layer = QStringLiteral("IR_Стены_Наруж");
                    lintelW.hatchPattern = QStringLiteral("ANSI31");
                    lintelW.boundsMm = AiRectMm{uCut - cutHalfU, oz1, uCut + cutHalfU, z1};
                    sceneOut.boundaries.append(lintelW);
                }
                cadx02_detail::addPolySpecial(
                    sceneOut,
                    QStringLiteral("sec_open_%1").arg(cutOpen->id),
                    cutOpen->kind == QLatin1String("door") ? QStringLiteral("IR_Двери") : QStringLiteral("IR_Окна"),
                    {
                        AiPoint2dMm{uCut - cutHalfU, oz0},
                        AiPoint2dMm{uCut + cutHalfU, oz0},
                        AiPoint2dMm{uCut + cutHalfU, oz1},
                        AiPoint2dMm{uCut - cutHalfU, oz1}
                    },
                    true, 0.25, 4);
                cadx02_detail::addPolySpecial(
                    sceneOut,
                    QStringLiteral("sec_open_pane_%1").arg(cutOpen->id),
                    cutOpen->kind == QLatin1String("door") ? QStringLiteral("IR_Двери") : QStringLiteral("IR_Окна"),
                    {AiPoint2dMm{uCut, oz0}, AiPoint2dMm{uCut, oz1}},
                    false, 0.20, 4);
            } else {
                AiBoundaryElement2d cutW;
                cutW.id = QStringLiteral("sec_wall_%1_%2").arg(rw.id).arg(++cutElemSeq);
                cutW.kind = QStringLiteral("rect");
                cutW.layer = (!rw.loadBearing && rw.thicknessMm < 200.0)
                    ? QStringLiteral("IR_Перегородки")
                    : QStringLiteral("IR_Стены_Наруж");
                cutW.hatchPattern = (rw.loadBearing || rw.thicknessMm >= 200.0) ? QStringLiteral("ANSI31") : QString();
                cutW.boundsMm = AiRectMm{uCut - cutHalfU, z0, uCut + cutHalfU, z1};
                sceneOut.boundaries.append(cutW);
            }
        } else if (dv < 100.0 && vA >= cutCoord - 300.0) {
            // Background wall parallel to cut plane: show background openings cleanly
            const double ux = (rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm;
            const double uy = (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm;
            for (const AiBuildingOpening &o : env2d.openingsByWallKey.value(normKey(rw.id))) {
                const AiPoint2dMm p0{rw.startMm.xMm + ux * o.offsetMm, rw.startMm.yMm + uy * o.offsetMm};
                const AiPoint2dMm p1{rw.startMm.xMm + ux * (o.offsetMm + o.widthMm), rw.startMm.yMm + uy * (o.offsetMm + o.widthMm)};
                const double ou0 = std::min(coordU(p0), coordU(p1));
                const double ou1 = std::max(coordU(p0), coordU(p1));
                const double oz0 = z0 + std::max(0.0, o.sillMm);
                const double ow = std::max(200.0, ou1 - ou0);
                const double oh = std::max(300.0, o.heightMm);
                const QString sym = (o.kind == QLatin1String("door")) ? QStringLiteral("AR_DOOR_ELEV") : QStringLiteral("AR_WINDOW_ELEV");
                cadx02_detail::addSymbolSpecial(
                    sceneOut,
                    QStringLiteral("sec_bg_%1").arg(o.id),
                    (o.kind == QLatin1String("door")) ? QStringLiteral("IR_Двери") : QStringLiteral("IR_Окна"),
                    sym,
                    AiRectMm{ou0, oz0, ou0 + ow, oz0 + oh},
                    AiPoint2dMm{ou0, oz0},
                    ow, oh);
            }
        }
    }

    // 4. Staircase section flight (connects L1 -> L2 when present)
    for (const AiBuildingShaft &sh : ir.shafts) {
        if (sh.kind != QLatin1String("stair")) continue;
        AiRectMm shR;
        if (!ir.resolveShaftBounds(sh, shR, nullptr) || !shR.isValid()) continue;
        const double shU0 = alongX ? shR.minX : shR.minY;
        const double shU1 = alongX ? shR.maxX : shR.maxY;
        if (shU1 - shU0 < 400.0) continue;

        double zBot = vEnv.zFirstFloor;
        double zTop = vEnv.zFirstFloor + 3000.0;
        if (sh.levels.size() >= 2) {
            if (const AiBuildingLevel *lA = ir.findLevel(sh.levels.first())) zBot = lA->elevationMm;
            if (const AiBuildingLevel *lB = ir.findLevel(sh.levels.last())) zTop = lB->elevationMm;
        }
        const double zMid = (zBot + zTop) * 0.5;
        const int steps = 8;
        QList<AiPoint2dMm> stairPts;
        const double runU = std::max(400.0, (shU1 - shU0) * 0.65);
        for (int s = 0; s < steps; ++s) {
            const double uA = shU0 + (runU * s) / steps;
            const double uB = shU0 + (runU * (s + 1)) / steps;
            const double zA = zBot + ((zMid - zBot) * s) / steps;
            const double zB = zBot + ((zMid - zBot) * (s + 1)) / steps;
            stairPts.append(AiPoint2dMm{uA, zA});
            stairPts.append(AiPoint2dMm{uA, zB});
            stairPts.append(AiPoint2dMm{uB, zB});
        }
        stairPts.append(AiPoint2dMm{shU1, zMid});
        for (int s = 0; s < steps; ++s) {
            const double uA = shU0 + runU - (runU * s) / steps;
            const double uB = shU0 + runU - (runU * (s + 1)) / steps;
            const double zA = zMid + ((zTop - zMid) * s) / steps;
            const double zB = zMid + ((zTop - zMid) * (s + 1)) / steps;
            stairPts.append(AiPoint2dMm{uA, zA});
            stairPts.append(AiPoint2dMm{uA, zB});
            stairPts.append(AiPoint2dMm{uB, zB});
        }
        cadx02_detail::addPolySpecial(sceneOut, QStringLiteral("sec_stair_%1").arg(sh.id),
                                      QStringLiteral("IR_Лестницы"), stairPts, false, 0.35, 3);
    }

    // 5. Roof cut profile
    const bool perpToRidge = (alongX && vEnv.ridgeAxis == QLatin1String("y")) ||
                             (!alongX && vEnv.ridgeAxis == QLatin1String("x"));
    cadx02_detail::addRoofProfile(sceneOut, ir, vEnv, uMin, uMax, perpToRidge, true);

    // 6. Exterior horizontal + vertical dimension chains and staggered right-side level marks
    cadx02_detail::addHorizontalAxisDims(sceneOut);
    cadx02_detail::addVerticalElevationDims(sceneOut, ir, vEnv);
    cadx02_detail::addLevelMarksRight(sceneOut, ir, vEnv, uMax + vEnv.roofOverhangMm, profId);

    const QString secName = opts.sectionName.trimmed().isEmpty() ? QStringLiteral("1-1") : opts.sectionName.trimmed();
    populateCommonSheetMeta(
        ir,
        opts,
        QStringLiteral("Разрез %1").arg(secName),
        sceneOut.sheet);
    if (opts.sheetName.trimmed().isEmpty()) {
        sceneOut.sheet.sheetName = QStringLiteral("Разрез %1").arg(secName);
    }
    return AiLayout2dEngine::compose(sceneOut, overrides, errOut);
}

bool AiTwinDwgProjector::projectFacade(const AiBuildingIr &ir,
                                       const AiTwinProjectionOptions &opts,
                                       const QString &side,
                                       AiLayout2dScene &sceneOut,
                                       const AiSheetOverrides *overrides,
                                       QString *errOut)
{
    if (opts.failOnValidationErrors) {
        const AiIrValidationReport val = ir.validate();
        if (!val.ok) {
            if (errOut) {
                *errOut = QStringLiteral("Модель project_twin.json содержит ошибки валидации (%1).").arg(val.errors.size());
            }
            return false;
        }
    }
    if (!ir.isAecDomain()) {
        if (errOut) {
            *errOut = QStringLiteral("Построение архитектурных фасадов доступно только для домена aec_building_v1.");
        }
        return false;
    }
    if (ir.levels.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("В project_twin.json отсутствуют отметки этажей (datums.z) для построения фасадов.");
        }
        return false;
    }

    const QString sideKey = side.trimmed().toLower();
    if (sideKey != QLatin1String("south") && sideKey != QLatin1String("north") &&
        sideKey != QLatin1String("west") && sideKey != QLatin1String("east")) {
        if (errOut) {
            *errOut = QStringLiteral("Неподдерживаемая сторона фасада '%1' (допустимы: south, north, west, east).").arg(side);
        }
        return false;
    }

    cadx02_detail::ResolvedBuildingEnvelope env2d;
    if (!cadx02_detail::collectResolvedEnvelope(ir, env2d, errOut)) {
        return false;
    }
    const cadx02_detail::BuildingVerticalEnvelope vEnv = cadx02_detail::computeVerticalEnvelope(ir);
    const QString profId = AiDomainGuide::normalizeStandardsProfileId(ir.project.standardsProfile);

    const bool alongX = (sideKey == QLatin1String("south") || sideKey == QLatin1String("north"));
    const bool invertedU = (sideKey == QLatin1String("north") || sideKey == QLatin1String("west"));
    const double targetPerpV = (sideKey == QLatin1String("south"))
        ? env2d.minY
        : (sideKey == QLatin1String("north") ? env2d.maxY : (sideKey == QLatin1String("east") ? env2d.maxX : env2d.minX));

    auto mapU = [&](double x, double y) -> double {
        if (sideKey == QLatin1String("south")) return x;
        if (sideKey == QLatin1String("north")) return env2d.maxX - x;
        if (sideKey == QLatin1String("east")) return y;
        return env2d.maxY - y;
    };
    auto coordPerp = [&](const AiPoint2dMm &pt) -> double {
        return alongX ? pt.yMm : pt.xMm;
    };

    const double uMin = alongX ? (invertedU ? 0.0 : env2d.minX) : (invertedU ? 0.0 : env2d.minY);
    const double uMax = alongX ? (invertedU ? (env2d.maxX - env2d.minX) : env2d.maxX) : (invertedU ? (env2d.maxY - env2d.minY) : env2d.maxY);

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.bubblesBothSides = false;

    const QList<AiGridAxis> &srcAxes = alongX ? ir.grid.x : ir.grid.y;
    QString firstAxisLabel, lastAxisLabel;
    QList<AiDatumLine2d> mappedAxes;
    for (const AiGridAxis &ax : srcAxes) {
        const double u = alongX ? mapU(ax.coordMm, 0.0) : mapU(0.0, ax.coordMm);
        mappedAxes.append(AiDatumLine2d{ax.id, u, ax.id});
    }
    std::sort(mappedAxes.begin(), mappedAxes.end(), [](const AiDatumLine2d &a, const AiDatumLine2d &b) {
        return a.coordMm < b.coordMm;
    });
    sceneOut.datumGrid.xAxes = mappedAxes;
    if (!mappedAxes.isEmpty()) {
        firstAxisLabel = mappedAxes.first().label;
        lastAxisLabel = mappedAxes.last().label;
    }

    // 1. Ground line
    cadx02_detail::addPolySpecial(
        sceneOut,
        QStringLiteral("fac_ground_%1").arg(sideKey),
        QStringLiteral("IR_Земля"),
        {AiPoint2dMm{uMin - 1200.0, vEnv.zGround}, AiPoint2dMm{uMax + 1200.0, vEnv.zGround}},
        false, 0.50, 7);

    // 2. Plinth & main exterior facade wall contour
    if (vEnv.zGround < vEnv.zFirstFloor - 20.0) {
        cadx02_detail::addPolySpecial(
            sceneOut,
            QStringLiteral("fac_plinth_%1").arg(sideKey),
            QStringLiteral("IR_Цоколь"),
            {
                AiPoint2dMm{uMin, vEnv.zGround},
                AiPoint2dMm{uMax, vEnv.zGround},
                AiPoint2dMm{uMax, vEnv.zFirstFloor},
                AiPoint2dMm{uMin, vEnv.zFirstFloor}
            },
            true, 0.35, 8);
    }

    cadx02_detail::addPolySpecial(
        sceneOut,
        QStringLiteral("fac_wall_%1").arg(sideKey),
        QStringLiteral("IR_Фасад_Контур"),
        {
            AiPoint2dMm{uMin, vEnv.zFirstFloor},
            AiPoint2dMm{uMax, vEnv.zFirstFloor},
            AiPoint2dMm{uMax, vEnv.zEaves},
            AiPoint2dMm{uMin, vEnv.zEaves}
        },
        true, 0.45, 7);

    // Intermediate floor beltlines
    for (const AiBuildingLevel &lv : vEnv.sortedLevels) {
        if (lv.elevationMm > vEnv.zFirstFloor + 200.0 && lv.elevationMm < vEnv.zEaves - 200.0) {
            cadx02_detail::addPolySpecial(
                sceneOut,
                QStringLiteral("fac_belt_%1_%2").arg(sideKey, lv.id),
                QStringLiteral("IR_Фасад_Детали"),
                {AiPoint2dMm{uMin, lv.elevationMm}, AiPoint2dMm{uMax, lv.elevationMm}},
                false, 0.18, 8);
        }
    }

    // 3. Exterior openings (windows and doors) projected onto facade plane
    for (const AiResolvedWall &rw : env2d.walls) {
        const AiBuildingLevel *lv = ir.findLevel(rw.level);
        if (!lv) continue;
        const double vA = coordPerp(rw.startMm);
        const double vB = coordPerp(rw.endMm);
        if (std::abs(vA - vB) > 650.0) {
            continue;
        }
        const double vMid = (vA + vB) * 0.5;
        if (std::abs(vMid - targetPerpV) > 650.0) {
            continue;
        }

        const double ux = (rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm;
        const double uy = (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm;
        for (const AiBuildingOpening &o : env2d.openingsByWallKey.value(normKey(rw.id))) {
            const AiPoint2dMm p0{rw.startMm.xMm + ux * o.offsetMm, rw.startMm.yMm + uy * o.offsetMm};
            const AiPoint2dMm p1{rw.startMm.xMm + ux * (o.offsetMm + o.widthMm), rw.startMm.yMm + uy * (o.offsetMm + o.widthMm)};
            const double u0 = mapU(p0.xMm, p0.yMm);
            const double u1 = mapU(p1.xMm, p1.yMm);
            const double uLeft = std::min(u0, u1);
            const double uRight = std::max(u0, u1);
            const double ow = std::max(200.0, uRight - uLeft);
            const double oz0 = lv->elevationMm + std::max(0.0, o.sillMm);
            const double oh = std::max(300.0, o.heightMm);
            const bool isDoor = (o.kind == QLatin1String("door"));

            cadx02_detail::addSymbolSpecial(
                sceneOut,
                QStringLiteral("fac_open_%1").arg(o.id),
                isDoor ? QStringLiteral("IR_Двери") : QStringLiteral("IR_Окна"),
                isDoor ? QStringLiteral("AR_DOOR_ELEV") : QStringLiteral("AR_WINDOW_ELEV"),
                AiRectMm{uLeft, oz0, uLeft + ow, oz0 + oh},
                AiPoint2dMm{uLeft, oz0},
                ow, oh);
        }
    }

    // 4. Roof elevation silhouette
    const bool perpToRidge = (alongX && vEnv.ridgeAxis == QLatin1String("y")) ||
                             (!alongX && vEnv.ridgeAxis == QLatin1String("x"));
    cadx02_detail::addRoofProfile(sceneOut, ir, vEnv, uMin, uMax, perpToRidge, false);

    // 5. Exterior axis + vertical dims and right-side level marks
    cadx02_detail::addHorizontalAxisDims(sceneOut);
    cadx02_detail::addVerticalElevationDims(sceneOut, ir, vEnv);
    cadx02_detail::addLevelMarksRight(sceneOut, ir, vEnv, uMax + vEnv.roofOverhangMm, profId);

    const QString sideRu = (sideKey == QLatin1String("south"))
        ? QStringLiteral("Южный")
        : (sideKey == QLatin1String("north")
               ? QStringLiteral("Северный")
               : (sideKey == QLatin1String("west") ? QStringLiteral("Западный") : QStringLiteral("Восточный")));
    const QString axisSpan = (!firstAxisLabel.isEmpty() && !lastAxisLabel.isEmpty())
        ? QStringLiteral(" %1–%2").arg(firstAxisLabel, lastAxisLabel)
        : QString();
    const QString defaultTitle = QStringLiteral("Фасад%1 (%2)").arg(axisSpan, sideRu);

    populateCommonSheetMeta(ir, opts, defaultTitle, sceneOut.sheet);
    if (opts.sheetName.trimmed().isEmpty()) {
        sceneOut.sheet.sheetName = defaultTitle;
    }
    return AiLayout2dEngine::compose(sceneOut, overrides, errOut);
}

bool AiTwinDwgProjector::projectElevationsAndSections(const AiBuildingIr &ir,
                                                      const AiTwinProjectionOptions &opts,
                                                      AiTwinMultiViewBundle &bundleOut,
                                                      const AiSheetOverrides *overrides,
                                                      QString *errOut)
{
    if (opts.failOnValidationErrors) {
        const AiIrValidationReport val = ir.validate();
        if (!val.ok) {
            if (errOut) {
                *errOut = QStringLiteral("Модель project_twin.json содержит ошибки валидации (%1).").arg(val.errors.size());
            }
            return false;
        }
    }

    const QStringList viewOrder = opts.views.isEmpty()
        ? QStringList{
              QStringLiteral("section"),
              QStringLiteral("facade_south"),
              QStringLiteral("facade_north"),
              QStringLiteral("facade_west"),
              QStringLiteral("facade_east")
          }
        : opts.views;

    bundleOut = AiTwinMultiViewBundle{};
    bundleOut.standardsProfile = AiDomainGuide::normalizeStandardsProfileId(ir.project.standardsProfile);
    bundleOut.projectCode = ir.project.code.trimmed();
    bundleOut.projectName = ir.project.name.trimmed();
    bundleOut.stage = ir.project.stage.trimmed();
    bundleOut.layoutMode = opts.layoutMode.trimmed().isEmpty()
        ? QStringLiteral("multi_sheet")
        : opts.layoutMode.trimmed().toLower();
    if (bundleOut.layoutMode != QLatin1String("multi_sheet") &&
        bundleOut.layoutMode != QLatin1String("single_sheet")) {
        if (errOut) {
            *errOut = QStringLiteral("Некорректный режим компоновки layout_mode='%1' (допустимы 'multi_sheet' или 'single_sheet').")
                          .arg(opts.layoutMode);
        }
        return false;
    }
    bundleOut.preferredSheetFormat = opts.sheetFormat.trimmed().isEmpty()
        ? QStringLiteral("AUTO")
        : opts.sheetFormat.trimmed().toUpper();

    // Pass 1: Project each view to discover a consistent architectural scale
    double maxScale = opts.requestedScaleDenom > 0.0 ? opts.requestedScaleDenom : 0.0;
    QList<AiTwinProjectedView> firstPass;
    for (int i = 0; i < viewOrder.size(); ++i) {
        const QString vk = viewOrder.at(i).trimmed().toLower();
        AiTwinProjectionOptions vOpts = opts;
        vOpts.failOnValidationErrors = false;
        vOpts.viewKind = vk;
        vOpts.sheetNumber = QString::number(i + 1);
        vOpts.sheetName.clear();
        vOpts.drawingTitle.clear();

        AiTwinProjectedView pv;
        pv.viewKind = vk;
        if (!AiTwinDwgProjector().project(ir, vOpts, pv.scene, overrides, errOut)) {
            return false;
        }
        pv.title = pv.scene.sheet.drawingTitle;
        pv.sheetName = pv.scene.sheet.sheetName;
        maxScale = std::max(maxScale, pv.scene.sheet.resolvedScaleDenom);
        firstPass.append(pv);
    }

    const double commonScale = (opts.requestedScaleDenom > 0.0)
        ? opts.requestedScaleDenom
        : std::max(50.0, maxScale);
    bundleOut.commonScaleDenom = commonScale;

    // Pass 2: Normalize scale across all views and translate horizontally with 24 m separation
    double cursorX = 0.0;
    for (int i = 0; i < firstPass.size(); ++i) {
        AiTwinProjectedView pv = firstPass.at(i);
        if (std::abs(pv.scene.sheet.resolvedScaleDenom - commonScale) > 1e-3) {
            AiTwinProjectionOptions vOpts = opts;
            vOpts.failOnValidationErrors = false;
            vOpts.viewKind = pv.viewKind;
            vOpts.requestedScaleDenom = commonScale;
            vOpts.sheetNumber = QString::number(i + 1);
            vOpts.sheetName.clear();
            vOpts.drawingTitle.clear();
            if (!AiTwinDwgProjector().project(ir, vOpts, pv.scene, overrides, errOut)) {
                return false;
            }
            pv.title = pv.scene.sheet.drawingTitle;
            pv.sheetName = pv.scene.sheet.sheetName;
        }

        const AiRectMm b = pv.scene.totalBoundsMm.isValid()
            ? pv.scene.totalBoundsMm
            : AiRectMm{0.0, -2000.0, 12000.0, 9000.0};
        const double dx = cursorX - b.minX;
        cadx02_detail::translateSceneX(pv.scene, dx);
        pv.modelOffsetXMm = dx;
        pv.placedTotalBoundsMm = pv.scene.totalBoundsMm.isValid()
            ? pv.scene.totalBoundsMm
            : AiRectMm{b.minX + dx, b.minY, b.maxX + dx, b.maxY};
        cursorX = pv.placedTotalBoundsMm.maxX + 24000.0;
        bundleOut.views.append(pv);
    }

    return true;
}
