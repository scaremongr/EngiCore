#include "twin/AiTwinDwgProjector.h"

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
    sheet.standardsProfile = ir.project.standardsProfile.trimmed().isEmpty()
        ? QStringLiteral("RU_GOST")
        : ir.project.standardsProfile.trimmed();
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
    return projectPlan(ir, opts, sceneOut, overrides, errOut);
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
