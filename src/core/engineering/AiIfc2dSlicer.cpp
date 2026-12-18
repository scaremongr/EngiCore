#include "engineering/AiIfc2dSlicer.h"

#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "engineering/AiIfcGeometryProvider.h"
#include "engineering/AiIfcModelIndex.h"

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace {

constexpr double kMToMm = 1000.0;
constexpr double kViewGapMm = 24000.0;

struct SlicedGeomItem
{
    const AiIfcIndexedElement *indexElem = nullptr;
    const AiIfcElementGeometry *geom = nullptr;
    double minXMm = 0.0;
    double minYMm = 0.0;
    double minZMm = 0.0;
    double maxXMm = 0.0;
    double maxYMm = 0.0;
    double maxZMm = 0.0;
};

struct SliceModelContext
{
    AiIfcModelIndex index;
    AiIfcGeometryProviderReport geomReport;
    QList<SlicedGeomItem> items;
    QList<SlicedGeomItem> openingsFillers; // IFCWINDOW / IFCDOOR
    double minXMm = 0.0;
    double minYMm = 0.0;
    double minZMm = 0.0;
    double maxXMm = 0.0;
    double maxYMm = 0.0;
    double maxZMm = 0.0;
    double groundZMm = -300.0;
    QList<double> storeyElevsMm;
    QStringList storeyNamesSorted;
};

QString formatElevLabel(double elevationMm, const QString &profileId)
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
    if (elevationMm > 0.5) sign = QStringLiteral("+");
    else if (elevationMm < -0.5) sign = QStringLiteral("-");
    else sign = QStringLiteral("±");
    QString num = QLocale::c().toString(std::abs(meters), 'f', 3);
    if (fam == QLatin1String("RU_GOST")) {
        num.replace(QLatin1Char('.'), QLatin1Char(','));
    }
    return sign + num;
}

QList<double> clusterStationsMm(QList<double> rawVals, double tolMm = 65.0)
{
    std::sort(rawVals.begin(), rawVals.end());
    QList<double> clustered;
    QList<int> counts;
    for (double v : rawVals) {
        if (!std::isfinite(v)) continue;
        if (clustered.isEmpty() || std::abs(v - clustered.last()) > tolMm) {
            clustered.append(v);
            counts.append(1);
        } else {
            const int idx = clustered.size() - 1;
            const int n = counts.at(idx);
            clustered[idx] = (clustered.at(idx) * n + v) / (n + 1);
            counts[idx] = n + 1;
        }
    }
    // Strictly ensure monotonic spacing > 1mm for AiDatumGrid2d::validate
    QList<double> clean;
    for (double v : clustered) {
        if (clean.isEmpty() || v > clean.last() + 5.0) {
            clean.append(std::round(v));
        }
    }
    return clean;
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
    if (std::abs(dx) < 1e-6) return;
    for (AiDatumLine2d &ax : scene.datumGrid.xAxes) ax.coordMm += dx;
    for (AiBoundaryElement2d &b : scene.boundaries) {
        translatePointX(b.startMm, dx);
        translatePointX(b.endMm, dx);
        translateRectX(b.boundsMm, dx);
        for (AiPoint2dMm &v : b.verticesMm) translatePointX(v, dx);
        for (QList<AiPoint2dMm> &poly : b.resolvedPolygonsMm) {
            for (AiPoint2dMm &v : poly) translatePointX(v, dx);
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
            for (double &st : dc.stationsMm) st += dx;
        }
    }
    for (AiAnnotationItem2d &an : scene.annotations) {
        translatePointX(an.preferredPosMm, dx);
        translatePointX(an.placedPosMm, dx);
        if (an.hasConfinement) translateRectX(an.confinementBoundsMm, dx);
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

void addPolySpecial(AiLayout2dScene &scene,
                    const QString &id,
                    const QString &layer,
                    const QList<AiPoint2dMm> &pts,
                    bool closed,
                    double lwMm,
                    short color,
                    const QString &hatchPattern = QString())
{
    if (pts.size() < 2) return;
    AiRectMm b{pts.first().xMm, pts.first().yMm, pts.first().xMm, pts.first().yMm};
    QJsonArray ptArr;
    for (const AiPoint2dMm &pt : pts) {
        b.minX = std::min(b.minX, pt.xMm);
        b.minY = std::min(b.minY, pt.yMm);
        b.maxX = std::max(b.maxX, pt.xMm);
        b.maxY = std::max(b.maxY, pt.yMm);
        ptArr.append(QJsonArray{pt.xMm, pt.yMm});
    }
    if (std::abs(b.maxX - b.minX) < 1.0) { b.minX -= 25.0; b.maxX += 25.0; }
    if (std::abs(b.maxY - b.minY) < 1.0) { b.minY -= 25.0; b.maxY += 25.0; }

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

void addLevelMarkRight(AiLayout2dScene &scene,
                       const QString &key,
                       double anchorU,
                       double zMm,
                       bool staggered,
                       const QString &profileId)
{
    const double baseX = anchorU + 1200.0;
    const double leaderX = anchorU + 250.0;
    const double xPos = staggered ? (baseX + 2000.0) : baseX;
    AiLayoutSpecialElement2d lm;
    lm.id = QStringLiteral("ifc_lvl_%1").arg(key);
    lm.kind = QStringLiteral("level_mark");
    lm.layer = QStringLiteral("IR_Отметки");
    lm.boundsMm = AiRectMm{leaderX, zMm, xPos + 1500.0, zMm + 750.0};
    lm.props = QJsonObject{
        {QStringLiteral("pos"), QJsonArray{xPos, zMm}},
        {QStringLiteral("leader_to"), QJsonArray{leaderX, zMm}},
        {QStringLiteral("level"), formatElevLabel(zMm, profileId)}
    };
    scene.specialElements.append(lm);
}

void populateSheetMeta(const SliceModelContext &ctx,
                       const AiIfcSliceOptions &opts,
                       const QString &defaultTitle,
                       const QString &sheetName,
                       int sheetNumber,
                       AiSheetComposition2d &sheet)
{
    sheet.preferredFormat = opts.sheetFormat.trimmed().isEmpty()
        ? QStringLiteral("AUTO")
        : opts.sheetFormat.trimmed().toUpper();
    sheet.landscape = true;
    sheet.requestedScaleDenom = opts.requestedScaleDenom;
    sheet.standardsProfile = AiDomainGuide::normalizeStandardsProfileId(opts.standardsProfile);
    sheet.projectName = !opts.projectName.trimmed().isEmpty()
        ? opts.projectName.trimmed()
        : (ctx.index.fileId());
    sheet.stage = opts.stage.trimmed();
    sheet.sheetCode = opts.projectCode.trimmed().isEmpty()
        ? QStringLiteral("BIM-АР")
        : opts.projectCode.trimmed();
    sheet.drawingTitle = defaultTitle;
    sheet.sheetName = sheetName.isEmpty() ? defaultTitle : sheetName;
    sheet.sheetNumber = QString::number(sheetNumber);
}

void addExteriorHorizDims(AiLayout2dScene &scene, const QList<double> &stations, const QString &idPrefix)
{
    if (stations.size() < 2) return;
    AiDimensionChain2d d1;
    d1.id = idPrefix + QStringLiteral("_t1");
    d1.orientation = QStringLiteral("horizontal");
    d1.side = QStringLiteral("bottom");
    d1.tier = 1;
    d1.stationsMm = stations;
    d1.layer = QStringLiteral("IR_Размеры");
    scene.dimensionChains.append(d1);
    if (stations.size() >= 3) {
        AiDimensionChain2d d2;
        d2.id = idPrefix + QStringLiteral("_t2");
        d2.orientation = QStringLiteral("horizontal");
        d2.side = QStringLiteral("bottom");
        d2.tier = 2;
        d2.stationsMm = {stations.first(), stations.last()};
        d2.layer = QStringLiteral("IR_Размеры");
        scene.dimensionChains.append(d2);
    }
}

void addExteriorVertDims(AiLayout2dScene &scene, const QList<double> &stations, const QString &idPrefix)
{
    if (stations.size() < 2) return;
    AiDimensionChain2d d1;
    d1.id = idPrefix + QStringLiteral("_t1");
    d1.orientation = QStringLiteral("vertical");
    d1.side = QStringLiteral("left");
    d1.tier = 1;
    d1.stationsMm = stations;
    d1.layer = QStringLiteral("IR_Размеры");
    scene.dimensionChains.append(d1);
    if (stations.size() >= 3) {
        AiDimensionChain2d d2;
        d2.id = idPrefix + QStringLiteral("_t2");
        d2.orientation = QStringLiteral("vertical");
        d2.side = QStringLiteral("left");
        d2.tier = 2;
        d2.stationsMm = {stations.first(), stations.last()};
        d2.layer = QStringLiteral("IR_Размеры");
        scene.dimensionChains.append(d2);
    }
}

bool loadSliceContext(const QString &ifcPath, SliceModelContext &ctx, QString *errOut)
{
    ctx.index = AiIfcModelIndex::loadFromFile(ifcPath);
    if (!ctx.index.isOk()) {
        if (errOut) {
            *errOut = ctx.index.diagnostics().errorMessage.isEmpty()
                ? QStringLiteral("Не удалось разобрать IFC-файл '%1'.").arg(ifcPath)
                : ctx.index.diagnostics().errorMessage;
        }
        return false;
    }

    ctx.geomReport = AiIfcGeometryProvider::extractFromIfcFile(ifcPath, ctx.index);
    if (!ctx.geomReport.ok) {
        if (errOut) {
            *errOut = ctx.geomReport.errorMessage.isEmpty()
                ? QStringLiteral("Не удалось извлечь 3D-геометрию IFC для нарезки 2D-видов.")
                : ctx.geomReport.errorMessage;
        }
        return false;
    }

    bool hasBounds = false;
    for (const AiIfcIndexedElement &el : ctx.index.elements()) {
        const AiIfcElementGeometry *g = ctx.geomReport.findByStepId(el.address.stepId);
        if (!g || g->isOpeningVoid || !g->worldBounds.valid) continue;
        if (g->worldBounds.max.x - g->worldBounds.min.x < 1e-4 &&
            g->worldBounds.max.y - g->worldBounds.min.y < 1e-4 &&
            g->worldBounds.max.z - g->worldBounds.min.z < 1e-4) {
            continue;
        }

        SlicedGeomItem it;
        it.indexElem = &el;
        it.geom = g;
        it.minXMm = g->worldBounds.min.x * kMToMm;
        it.minYMm = g->worldBounds.min.y * kMToMm;
        it.minZMm = g->worldBounds.min.z * kMToMm;
        it.maxXMm = g->worldBounds.max.x * kMToMm;
        it.maxYMm = g->worldBounds.max.y * kMToMm;
        it.maxZMm = g->worldBounds.max.z * kMToMm;

        if (!hasBounds) {
            ctx.minXMm = it.minXMm; ctx.maxXMm = it.maxXMm;
            ctx.minYMm = it.minYMm; ctx.maxYMm = it.maxYMm;
            ctx.minZMm = it.minZMm; ctx.maxZMm = it.maxZMm;
            hasBounds = true;
        } else {
            ctx.minXMm = std::min(ctx.minXMm, it.minXMm);
            ctx.maxXMm = std::max(ctx.maxXMm, it.maxXMm);
            ctx.minYMm = std::min(ctx.minYMm, it.minYMm);
            ctx.maxYMm = std::max(ctx.maxYMm, it.maxYMm);
            ctx.minZMm = std::min(ctx.minZMm, it.minZMm);
            ctx.maxZMm = std::max(ctx.maxZMm, it.maxZMm);
        }

        if (el.ifcClass == QLatin1String("IFCWINDOW") || el.ifcClass == QLatin1String("IFCDOOR")) {
            ctx.openingsFillers.append(it);
        }
        ctx.items.append(it);
    }

    if (!hasBounds || ctx.items.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("В IFC-модели отсутствуют элементы с 3D-геометрией для 2D-нарезки.");
        }
        return false;
    }

    for (const auto &st : ctx.index.storeys()) {
        ctx.storeyNamesSorted.append(st.first);
        ctx.storeyElevsMm.append(st.second * kMToMm);
    }
    if (ctx.storeyElevsMm.isEmpty()) {
        ctx.storeyElevsMm.append(std::round(ctx.minZMm));
        ctx.storeyNamesSorted.append(QStringLiteral("Этаж 1"));
    }
    ctx.groundZMm = std::min(ctx.minZMm, ctx.storeyElevsMm.first() - 300.0);
    return true;
}

bool buildPlanSliceScene(const SliceModelContext &ctx,
                         const AiIfcSliceOptions &opts,
                         int storeyIdx,
                         int sheetNum,
                         AiLayout2dScene &sceneOut,
                         int &slicedCountOut,
                         QString *errOut)
{
    slicedCountOut = 0;
    const double storeyZMm = ctx.storeyElevsMm.value(storeyIdx, 0.0);
    const QString storeyLabel = ctx.storeyNamesSorted.value(storeyIdx, QStringLiteral("Этаж 1"));
    const double cutZMm = storeyZMm + std::max(0.1, opts.planCutHeightAboveStoreyM) * kMToMm;
    const double storeyTopMm = (storeyIdx + 1 < ctx.storeyElevsMm.size())
        ? ctx.storeyElevsMm.at(storeyIdx + 1)
        : (storeyZMm + 4000.0);

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.bubblesBothSides = true;

    QList<double> rawXCoords;
    QList<double> rawYCoords;
    QList<QStringList> roomTableRows;
    int elemSeq = 0;

    for (const SlicedGeomItem &it : ctx.items) {
        const QString &cls = it.indexElem->ifcClass;
        if (cls == QLatin1String("IFCSLAB") || cls == QLatin1String("IFCROOF") ||
            cls == QLatin1String("IFCWINDOW") || cls == QLatin1String("IFCDOOR")) {
            continue;
        }

        if (cls == QLatin1String("IFCSPACE")) {
            const bool onStorey = (!it.indexElem->storeyName.isEmpty() &&
                                   it.indexElem->storeyName.compare(storeyLabel, Qt::CaseInsensitive) == 0) ||
                                  (cutZMm >= it.minZMm - 50.0 && cutZMm <= it.maxZMm + 50.0);
            if (!onStorey) continue;

            const double cx = (it.minXMm + it.maxXMm) * 0.5;
            const double cy = (it.minYMm + it.maxYMm) * 0.5;
            const double areaM2 = it.indexElem->areaM2 > 0.01
                ? it.indexElem->areaM2
                : (((it.maxXMm - it.minXMm) * 0.001) * ((it.maxYMm - it.minYMm) * 0.001));
            const QString num = it.indexElem->name.trimmed().isEmpty() ? it.indexElem->address.globalId.left(6) : it.indexElem->name.trimmed();
            const QString rname = it.indexElem->longName.trimmed().isEmpty() ? num : it.indexElem->longName.trimmed();

            AiAnnotationItem2d ann;
            ann.id = QStringLiteral("ifc_room_%1").arg(num);
            ann.text = QStringLiteral("%1\\P%2\\P%3 м²").arg(num, rname, QString::number(areaM2, 'f', 1));
            ann.style = QStringLiteral("room_tag");
            ann.layer = QStringLiteral("IR_Помещения");
            ann.preferredPosMm = AiPoint2dMm{cx, cy};
            ann.confinementBoundsMm = AiRectMm{it.minXMm, it.minYMm, it.maxXMm, it.maxYMm};
            ann.hasConfinement = true;
            ann.textHeightPaperMm = 2.4;
            sceneOut.annotations.append(ann);

            roomTableRows.append(QStringList{num, rname, QString::number(areaM2, 'f', 1)});
            slicedCountOut++;
            continue;
        }

        const bool cutsPlane = (it.minZMm <= cutZMm + 50.0 && it.maxZMm >= cutZMm - 50.0);
        const bool sameStoreySpecial = (cls == QLatin1String("IFCSTAIR") || cls == QLatin1String("IFCDISTRIBUTIONELEMENT") || cls == QLatin1String("IFCFLOWSEGMENT")) &&
                                       ((!it.indexElem->storeyName.isEmpty() && it.indexElem->storeyName.compare(storeyLabel, Qt::CaseInsensitive) == 0) ||
                                        (it.maxZMm > storeyZMm - 50.0 && it.minZMm < storeyTopMm));
        if (!cutsPlane && !sameStoreySpecial) {
            continue;
        }

        if (cls.startsWith(QLatin1String("IFCWALL")) || cls == QLatin1String("IFCCURTAINWALL")) {
            const double spanX = it.maxXMm - it.minXMm;
            const double spanY = it.maxYMm - it.minYMm;
            const bool horizX = (spanX >= spanY);
            const double thickMm = std::max(60.0, horizX ? spanY : spanX);

            AiBoundaryElement2d bw;
            bw.id = QStringLiteral("ifc_wall_%1").arg(++elemSeq);
            bw.kind = QStringLiteral("segment");
            bw.thicknessMm = thickMm;
            bw.layer = (thickMm >= 280.0) ? QStringLiteral("IR_Стены_Наруж") : QStringLiteral("IR_Стены_Несущ");
            bw.hatchPattern = QStringLiteral("ANSI31");
            bw.hatchLayer = QStringLiteral("IR_Штриховка");

            if (horizX) {
                const double ym = (it.minYMm + it.maxYMm) * 0.5;
                bw.startMm = AiPoint2dMm{it.minXMm, ym};
                bw.endMm = AiPoint2dMm{it.maxXMm, ym};
                rawYCoords.append(ym);
                rawXCoords.append(it.minXMm);
                rawXCoords.append(it.maxXMm);
            } else {
                const double xm = (it.minXMm + it.maxXMm) * 0.5;
                bw.startMm = AiPoint2dMm{xm, it.minYMm};
                bw.endMm = AiPoint2dMm{xm, it.maxYMm};
                rawXCoords.append(xm);
                rawYCoords.append(it.minYMm);
                rawYCoords.append(it.maxYMm);
            }

            // Slice opening cutouts intersecting cutZMm
            for (const AiIfcGeometryOpeningCut &op : it.geom->openings) {
                const double oz0 = op.worldBox.min.z * kMToMm;
                const double oz1 = op.worldBox.max.z * kMToMm;
                if (cutZMm < oz0 - 50.0 || cutZMm > oz1 + 50.0) {
                    continue;
                }
                const double ox0 = op.worldBox.min.x * kMToMm;
                const double ox1 = op.worldBox.max.x * kMToMm;
                const double oy0 = op.worldBox.min.y * kMToMm;
                const double oy1 = op.worldBox.max.y * kMToMm;

                const double offsetMm = horizX ? (ox0 - it.minXMm) : (oy0 - it.minYMm);
                const double widthMm = horizX ? (ox1 - ox0) : (oy1 - oy0);
                if (widthMm < 120.0) continue;

                // Classify window vs door by matching filling element
                QString cutKind = (oz0 <= storeyZMm + 250.0) ? QStringLiteral("door") : QStringLiteral("window");
                QString mark;
                for (const SlicedGeomItem &fl : ctx.openingsFillers) {
                    const double ix0 = std::max(ox0, fl.minXMm), ix1 = std::min(ox1, fl.maxXMm);
                    const double iy0 = std::max(oy0, fl.minYMm), iy1 = std::min(oy1, fl.maxYMm);
                    const double iz0 = std::max(oz0, fl.minZMm), iz1 = std::min(oz1, fl.maxZMm);
                    if (ix1 > ix0 + 50.0 && iy1 > iy0 + 50.0 && iz1 > iz0 + 50.0) {
                        cutKind = (fl.indexElem->ifcClass == QLatin1String("IFCDOOR"))
                            ? QStringLiteral("door")
                            : QStringLiteral("window");
                        mark = fl.indexElem->tag;
                        break;
                    }
                }

                AiBoundaryCutout2d cut;
                cut.id = op.openingGlobalId.isEmpty() ? QStringLiteral("cut_%1").arg(bw.cutouts.size() + 1) : op.openingGlobalId;
                cut.kind = cutKind;
                cut.offsetMm = std::max(0.0, offsetMm);
                cut.widthMm = widthMm;
                cut.mark = mark;
                bw.cutouts.append(cut);
            }

            sceneOut.boundaries.append(bw);
            slicedCountOut++;
        } else if (cls == QLatin1String("IFCSTAIR") || cls == QLatin1String("IFCSTAIRFLIGHT")) {
            if (it.maxXMm - it.minXMm < 10.0 || it.maxYMm - it.minYMm < 10.0) continue;
            AiLayoutSpecialElement2d st;
            st.id = QStringLiteral("ifc_stair_%1").arg(++elemSeq);
            st.kind = QStringLiteral("stair");
            st.layer = QStringLiteral("IR_Лестницы");
            st.boundsMm = AiRectMm{it.minXMm, it.minYMm, it.maxXMm, it.maxYMm};
            st.props = QJsonObject{{QStringLiteral("steps"), 10}};
            sceneOut.specialElements.append(st);
            slicedCountOut++;
        } else {
            if (it.maxXMm - it.minXMm < 10.0 || it.maxYMm - it.minYMm < 10.0) continue;
            AiBoundaryElement2d rectEl;
            rectEl.id = QStringLiteral("ifc_elem_%1").arg(++elemSeq);
            rectEl.kind = QStringLiteral("rect");
            rectEl.layer = (cls == QLatin1String("IFCDISTRIBUTIONELEMENT") || cls == QLatin1String("IFCFLOWSEGMENT"))
                ? QStringLiteral("IR_ЭОМ")
                : QStringLiteral("IR_Элементы");
            rectEl.hatchPattern = QStringLiteral("ANSI31");
            rectEl.boundsMm = AiRectMm{it.minXMm, it.minYMm, it.maxXMm, it.maxYMm};
            sceneOut.boundaries.append(rectEl);
            rawXCoords.append(it.minXMm);
            rawXCoords.append(it.maxXMm);
            rawYCoords.append(it.minYMm);
            rawYCoords.append(it.maxYMm);
            slicedCountOut++;
        }
    }

    if (sceneOut.boundaries.isEmpty() && sceneOut.specialElements.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("Сечение плана по этажу '%1' (отм. cut=%2 м) не пересекло ни одного элемента.")
                          .arg(storeyLabel)
                          .arg(cutZMm * 0.001, 0, 'f', 2);
        }
        return false;
    }

    const QList<double> xStations = clusterStationsMm(rawXCoords);
    const QList<double> yStations = clusterStationsMm(rawYCoords);
    for (int i = 0; i < xStations.size(); ++i) {
        const QString lbl = QString::number(i + 1);
        sceneOut.datumGrid.xAxes.append(AiDatumLine2d{lbl, xStations.at(i), lbl});
    }
    const QString cyrAxes = QStringLiteral("АБВГДЕЖЗИКЛМНПРСТ");
    for (int i = 0; i < yStations.size(); ++i) {
        const QString lbl = (i < cyrAxes.size())
            ? QString(cyrAxes.at(i))
            : QStringLiteral("Y%1").arg(i + 1);
        sceneOut.datumGrid.yAxes.append(AiDatumLine2d{lbl, yStations.at(i), lbl});
    }

    addExteriorHorizDims(sceneOut, xStations, QStringLiteral("plan_x"));
    addExteriorVertDims(sceneOut, yStations, QStringLiteral("plan_y"));

    if (!roomTableRows.isEmpty()) {
        AiSheetTable2d tbl;
        tbl.title = QStringLiteral("Экспликация помещений");
        tbl.headers = QStringList{QStringLiteral("№"), QStringLiteral("Наименование"), QStringLiteral("S, м²")};
        tbl.colWidthsMm = QList<double>{16.0, 48.0, 18.0};
        tbl.rows = roomTableRows;
        tbl.dock = QStringLiteral("top_right");
        sceneOut.sheetTables.append(tbl);
    }

    const QString title = QStringLiteral("План (%1, разрез +%2 м)")
                              .arg(storeyLabel)
                              .arg(opts.planCutHeightAboveStoreyM, 0, 'f', 1);
    const QString shName = QStringLiteral("План %1").arg(storeyLabel);
    populateSheetMeta(ctx, opts, title, shName, sheetNum, sceneOut.sheet);
    return AiLayout2dEngine::compose(sceneOut, nullptr, errOut);
}

bool buildSectionSliceScene(const SliceModelContext &ctx,
                            const AiIfcSliceOptions &opts,
                            int sheetNum,
                            AiLayout2dScene &sceneOut,
                            int &slicedCountOut,
                            QString *errOut)
{
    slicedCountOut = 0;
    const QString cutAxis = opts.sectionAxis.trimmed().isEmpty()
        ? QStringLiteral("y")
        : opts.sectionAxis.trimmed().toLower();
    if (cutAxis != QLatin1String("x") && cutAxis != QLatin1String("y")) {
        if (errOut) {
            *errOut = QStringLiteral("Некорректная ось разреза section_axis='%1' (допустимы 'x' или 'y').").arg(opts.sectionAxis);
        }
        return false;
    }

    const bool alongX = (cutAxis == QLatin1String("y"));
    double cutCoordMm = alongX ? (ctx.minYMm + ctx.maxYMm) * 0.5 : (ctx.minXMm + ctx.maxXMm) * 0.5;
    if (opts.hasSectionCutCoordM) {
        cutCoordMm = opts.sectionCutCoordM * kMToMm;
    } else {
        for (const SlicedGeomItem &it : ctx.items) {
            if (it.indexElem->ifcClass == QLatin1String("IFCSTAIR")) {
                cutCoordMm = alongX ? ((it.minYMm + it.maxYMm) * 0.5) : ((it.minXMm + it.maxXMm) * 0.5);
                break;
            }
        }
    }

    const double uMin = alongX ? ctx.minXMm : ctx.minYMm;
    const double uMax = alongX ? ctx.maxXMm : ctx.maxYMm;

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.bubblesBothSides = false;

    QList<double> rawUStations;
    QList<double> rawZStations{ctx.groundZMm};
    for (double ez : ctx.storeyElevsMm) rawZStations.append(ez);
    rawZStations.append(ctx.maxZMm);

    // Ground line
    addPolySpecial(sceneOut, QStringLiteral("ifc_sec_ground"), QStringLiteral("IR_Земля"),
                   {AiPoint2dMm{uMin - 1200.0, ctx.groundZMm}, AiPoint2dMm{uMax + 1200.0, ctx.groundZMm}},
                   false, 0.50, 7);

    int seq = 0;
    for (const SlicedGeomItem &it : ctx.items) {
        const QString &cls = it.indexElem->ifcClass;
        if (cls == QLatin1String("IFCSPACE")) continue;

        const double itemUMin = alongX ? it.minXMm : it.minYMm;
        const double itemUMax = alongX ? it.maxXMm : it.maxYMm;
        const double itemVMin = alongX ? it.minYMm : it.minXMm;
        const double itemVMax = alongX ? it.maxYMm : it.maxXMm;
        if (itemUMax - itemUMin < 50.0 || it.maxZMm - it.minZMm < 50.0) continue;

        const bool intersectsCut = (cutCoordMm >= itemVMin - 60.0 && cutCoordMm <= itemVMax + 60.0);
        if (intersectsCut) {
            // Collect any opening voids intersecting the cut plane and item U span
            QList<QPair<double, double>> zVoids;
            if (it.geom) {
                for (const AiIfcGeometryOpeningCut &op : it.geom->openings) {
                    const double oV0 = (alongX ? op.worldBox.min.y : op.worldBox.min.x) * kMToMm;
                    const double oV1 = (alongX ? op.worldBox.max.y : op.worldBox.max.x) * kMToMm;
                    if (cutCoordMm >= oV0 - 40.0 && cutCoordMm <= oV1 + 40.0) {
                        zVoids.append(qMakePair(op.worldBox.min.z * kMToMm, op.worldBox.max.z * kMToMm));
                    }
                }
            }
            if (!zVoids.isEmpty()) {
                std::sort(zVoids.begin(), zVoids.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
                double cursorZ = it.minZMm;
                for (const auto &zv : zVoids) {
                    if (zv.first > cursorZ + 40.0) {
                        AiBoundaryElement2d seg;
                        seg.id = QStringLiteral("ifc_sec_%1").arg(++seq);
                        seg.kind = QStringLiteral("rect");
                        seg.layer = QStringLiteral("IR_Разрез_Контур");
                        seg.hatchPattern = QStringLiteral("ANSI31");
                        seg.boundsMm = AiRectMm{itemUMin, cursorZ, itemUMax, zv.first};
                        sceneOut.boundaries.append(seg);
                    }
                    cursorZ = std::max(cursorZ, zv.second);
                }
                if (it.maxZMm > cursorZ + 40.0) {
                    AiBoundaryElement2d seg;
                    seg.id = QStringLiteral("ifc_sec_%1").arg(++seq);
                    seg.kind = QStringLiteral("rect");
                    seg.layer = QStringLiteral("IR_Разрез_Контур");
                    seg.hatchPattern = QStringLiteral("ANSI31");
                    seg.boundsMm = AiRectMm{itemUMin, cursorZ, itemUMax, it.maxZMm};
                    sceneOut.boundaries.append(seg);
                }
            } else {
                AiBoundaryElement2d cutRect;
                cutRect.id = QStringLiteral("ifc_sec_%1").arg(++seq);
                cutRect.kind = QStringLiteral("rect");
                cutRect.layer = (cls.startsWith(QLatin1String("IFCSLAB")) || cls == QLatin1String("IFCROOF"))
                    ? QStringLiteral("IR_Перекрытия")
                    : QStringLiteral("IR_Разрез_Контур");
                cutRect.hatchPattern = QStringLiteral("ANSI31");
                cutRect.boundsMm = AiRectMm{itemUMin, it.minZMm, itemUMax, it.maxZMm};
                sceneOut.boundaries.append(cutRect);
            }
            if (cls.startsWith(QLatin1String("IFCWALL"))) {
                rawUStations.append(itemUMin);
                rawUStations.append(itemUMax);
            }
            slicedCountOut++;
        } else if (itemVMin >= cutCoordMm - 200.0) {
            // Visible background contours behind section cut plane
            addPolySpecial(sceneOut,
                           QStringLiteral("ifc_sec_bg_%1").arg(++seq),
                           (cls == QLatin1String("IFCWINDOW")) ? QStringLiteral("IR_Окна")
                           : ((cls == QLatin1String("IFCDOOR")) ? QStringLiteral("IR_Двери") : QStringLiteral("IR_Фасад_Линии")),
                           {
                               AiPoint2dMm{itemUMin, it.minZMm},
                               AiPoint2dMm{itemUMax, it.minZMm},
                               AiPoint2dMm{itemUMax, it.maxZMm},
                               AiPoint2dMm{itemUMin, it.maxZMm}
                           },
                           true, 0.18, (cls == QLatin1String("IFCWINDOW") ? 4 : 8));
            slicedCountOut++;
        }
    }

    if (rawUStations.size() < 2) {
        rawUStations << uMin << uMax;
    }
    const QList<double> uStations = clusterStationsMm(rawUStations);
    for (int i = 0; i < uStations.size(); ++i) {
        const QString lbl = alongX ? QString::number(i + 1) : QStringLiteral("Y%1").arg(i + 1);
        sceneOut.datumGrid.xAxes.append(AiDatumLine2d{lbl, uStations.at(i), lbl});
    }

    const QList<double> zStations = clusterStationsMm(rawZStations, 120.0);
    addExteriorHorizDims(sceneOut, uStations, QStringLiteral("sec_u"));
    addExteriorVertDims(sceneOut, zStations, QStringLiteral("sec_z"));

    const QString profId = AiDomainGuide::normalizeStandardsProfileId(opts.standardsProfile);
    double prevZ = -1e9;
    bool stag = false;
    for (int i = 0; i < zStations.size(); ++i) {
        const double z = zStations.at(i);
        stag = (i > 0 && std::abs(z - prevZ) < 1100.0) ? !stag : false;
        prevZ = z;
        addLevelMarkRight(sceneOut, QStringLiteral("sec_%1").arg(i), uMax, z, stag, profId);
    }

    const QString secName = opts.sectionName.trimmed().isEmpty() ? QStringLiteral("1-1") : opts.sectionName.trimmed();
    const QString title = QStringLiteral("Разрез %1 (из IFC)").arg(secName);
    populateSheetMeta(ctx, opts, title, QStringLiteral("Разрез %1").arg(secName), sheetNum, sceneOut.sheet);
    return AiLayout2dEngine::compose(sceneOut, nullptr, errOut);
}

bool buildFacadeSliceScene(const SliceModelContext &ctx,
                           const AiIfcSliceOptions &opts,
                           const QString &sideKey,
                           int sheetNum,
                           AiLayout2dScene &sceneOut,
                           int &slicedCountOut,
                           QString *errOut)
{
    slicedCountOut = 0;
    const bool alongX = (sideKey == QLatin1String("south") || sideKey == QLatin1String("north"));
    auto mapU = [&](double x, double y) -> double {
        if (sideKey == QLatin1String("south")) return x;
        if (sideKey == QLatin1String("north")) return ctx.maxXMm - x;
        if (sideKey == QLatin1String("east")) return y;
        return ctx.maxYMm - y;
    };

    const double uMin = alongX
        ? ((sideKey == QLatin1String("north")) ? 0.0 : ctx.minXMm)
        : ((sideKey == QLatin1String("west")) ? 0.0 : ctx.minYMm);
    const double uMax = alongX
        ? ((sideKey == QLatin1String("north")) ? (ctx.maxXMm - ctx.minXMm) : ctx.maxXMm)
        : ((sideKey == QLatin1String("west")) ? (ctx.maxYMm - ctx.minYMm) : ctx.maxYMm);

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.bubblesBothSides = false;

    addPolySpecial(sceneOut, QStringLiteral("ifc_fac_ground_%1").arg(sideKey), QStringLiteral("IR_Земля"),
                   {AiPoint2dMm{uMin - 1200.0, ctx.groundZMm}, AiPoint2dMm{uMax + 1200.0, ctx.groundZMm}},
                   false, 0.50, 7);

    const double facePerpTarget = (sideKey == QLatin1String("south")) ? ctx.minYMm
        : (sideKey == QLatin1String("north") ? ctx.maxYMm
        : (sideKey == QLatin1String("east") ? ctx.maxXMm : ctx.minXMm));

    QList<double> rawUStations{uMin, uMax};
    QList<double> rawZStations{ctx.groundZMm};
    for (double ez : ctx.storeyElevsMm) rawZStations.append(ez);
    rawZStations.append(ctx.maxZMm);

    int seq = 0;
    for (const SlicedGeomItem &it : ctx.items) {
        const QString &cls = it.indexElem->ifcClass;
        if (cls == QLatin1String("IFCSPACE")) continue;

        const double itemUMin = alongX
            ? std::min(mapU(it.minXMm, 0.0), mapU(it.maxXMm, 0.0))
            : std::min(mapU(0.0, it.minYMm), mapU(0.0, it.maxYMm));
        const double itemUMax = alongX
            ? std::max(mapU(it.minXMm, 0.0), mapU(it.maxXMm, 0.0))
            : std::max(mapU(0.0, it.minYMm), mapU(0.0, it.maxYMm));
        const double itemVMin = alongX ? it.minYMm : it.minXMm;
        const double itemVMax = alongX ? it.maxYMm : it.maxXMm;
        if (itemUMax - itemUMin < 50.0 || it.maxZMm - it.minZMm < 50.0) continue;

        const bool isOpeningFiller = (cls == QLatin1String("IFCWINDOW") || cls == QLatin1String("IFCDOOR"));
        if (isOpeningFiller) {
            const double distToFace = std::min(std::abs(itemVMin - facePerpTarget), std::abs(itemVMax - facePerpTarget));
            if (distToFace > 950.0) continue; // only show openings on the viewed exterior facade!
            addPolySpecial(sceneOut,
                           QStringLiteral("ifc_fac_open_%1").arg(++seq),
                           (cls == QLatin1String("IFCDOOR")) ? QStringLiteral("IR_Двери") : QStringLiteral("IR_Окна"),
                           {
                               AiPoint2dMm{itemUMin, it.minZMm},
                               AiPoint2dMm{itemUMax, it.minZMm},
                               AiPoint2dMm{itemUMax, it.maxZMm},
                               AiPoint2dMm{itemUMin, it.maxZMm}
                           },
                           true, 0.25, 4);
            slicedCountOut++;
            continue;
        }

        if (cls.startsWith(QLatin1String("IFCWALL")) || cls == QLatin1String("IFCSLAB") || cls == QLatin1String("IFCROOF")) {
            AiBoundaryElement2d facEl;
            facEl.id = QStringLiteral("ifc_fac_%1").arg(++seq);
            facEl.kind = QStringLiteral("rect");
            facEl.layer = (cls == QLatin1String("IFCROOF")) ? QStringLiteral("IR_Кровля") : QStringLiteral("IR_Фасад_Контур");
            facEl.boundsMm = AiRectMm{itemUMin, it.minZMm, itemUMax, it.maxZMm};
            sceneOut.boundaries.append(facEl);
            rawUStations.append(itemUMin);
            rawUStations.append(itemUMax);
            slicedCountOut++;
        }
    }

    const QList<double> uStations = clusterStationsMm(rawUStations);
    for (int i = 0; i < uStations.size(); ++i) {
        const QString lbl = alongX ? QString::number(i + 1) : QStringLiteral("Y%1").arg(i + 1);
        sceneOut.datumGrid.xAxes.append(AiDatumLine2d{lbl, uStations.at(i), lbl});
    }
    const QList<double> zStations = clusterStationsMm(rawZStations, 120.0);
    addExteriorHorizDims(sceneOut, uStations, QStringLiteral("fac_u_%1").arg(sideKey));
    addExteriorVertDims(sceneOut, zStations, QStringLiteral("fac_z_%1").arg(sideKey));

    const QString profId = AiDomainGuide::normalizeStandardsProfileId(opts.standardsProfile);
    double prevZ = -1e9;
    bool stag = false;
    for (int i = 0; i < zStations.size(); ++i) {
        const double z = zStations.at(i);
        stag = (i > 0 && std::abs(z - prevZ) < 1100.0) ? !stag : false;
        prevZ = z;
        addLevelMarkRight(sceneOut, QStringLiteral("fac_%1_%2").arg(sideKey).arg(i), uMax, z, stag, profId);
    }

    const QString sideRu = (sideKey == QLatin1String("south")) ? QStringLiteral("Южный")
        : (sideKey == QLatin1String("north") ? QStringLiteral("Северный")
        : (sideKey == QLatin1String("west") ? QStringLiteral("Западный") : QStringLiteral("Восточный")));
    const QString title = QStringLiteral("Фасад %1 (из IFC)").arg(sideRu);
    populateSheetMeta(ctx, opts, title, QStringLiteral("Фасад %1").arg(sideRu), sheetNum, sceneOut.sheet);
    return AiLayout2dEngine::compose(sceneOut, nullptr, errOut);
}

} // namespace

QJsonObject AiIfcSliceResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error"), error},
        {QStringLiteral("ifc_path"), QDir::toNativeSeparators(ifcPath)},
        {QStringLiteral("dwg_path"), QDir::toNativeSeparators(dwgPath)},
        {QStringLiteral("total_sliced_elements"), totalSlicedElements},
        {QStringLiteral("sliced_plans_count"), slicedPlansCount},
        {QStringLiteral("sliced_sections_count"), slicedSectionsCount},
        {QStringLiteral("sliced_facades_count"), slicedFacadesCount},
        {QStringLiteral("bundle"), bundle.buildSummaryJson()},
        {QStringLiteral("dwg_result"), dwgBuildResult}
    };
}

bool AiIfc2dSlicer::sliceIfcToBundle(const QString &ifcFilePath,
                                     const AiIfcSliceOptions &opts,
                                     AiIfcSliceResult &out)
{
    out = AiIfcSliceResult{};
    out.ifcPath = QDir::cleanPath(QFileInfo(ifcFilePath).absoluteFilePath());

    if (ifcFilePath.trimmed().isEmpty()) {
        out.error = QStringLiteral("Не указан путь к IFC-файлу (file_path) для 2D-нарезки.");
        return false;
    }

    const QString effLayout = opts.layoutMode.trimmed().isEmpty()
        ? QStringLiteral("multi_sheet")
        : opts.layoutMode.trimmed().toLower();
    if (effLayout != QLatin1String("multi_sheet") && effLayout != QLatin1String("single_sheet")) {
        out.error = QStringLiteral("Некорректный режим компоновки layout_mode='%1' (допустимы multi_sheet или single_sheet).")
                        .arg(opts.layoutMode);
        return false;
    }

    SliceModelContext ctx;
    if (!loadSliceContext(ifcFilePath, ctx, &out.error)) {
        return false;
    }

    const QStringList requestedViews = opts.views.isEmpty()
        ? QStringList{
              QStringLiteral("plan"),
              QStringLiteral("section"),
              QStringLiteral("facade_south"),
              QStringLiteral("facade_north"),
              QStringLiteral("facade_west"),
              QStringLiteral("facade_east")
          }
        : opts.views;

    QList<int> planStoreyIndices;
    if (opts.storeyName.trimmed().compare(QLatin1String("ALL"), Qt::CaseInsensitive) == 0) {
        for (int i = 0; i < ctx.storeyNamesSorted.size(); ++i) planStoreyIndices.append(i);
    } else if (!opts.storeyName.trimmed().isEmpty()) {
        int foundIdx = -1;
        for (int i = 0; i < ctx.storeyNamesSorted.size(); ++i) {
            if (ctx.storeyNamesSorted.at(i).compare(opts.storeyName.trimmed(), Qt::CaseInsensitive) == 0) {
                foundIdx = i;
                break;
            }
        }
        if (foundIdx < 0) {
            out.error = QStringLiteral("Этаж '%1' не найден в IFC-модели (доступны: %2).")
                            .arg(opts.storeyName, ctx.storeyNamesSorted.join(QStringLiteral(", ")));
            return false;
        }
        planStoreyIndices.append(foundIdx);
    } else {
        planStoreyIndices.append(0);
    }

    out.bundle = AiTwinMultiViewBundle{};
    out.bundle.standardsProfile = AiDomainGuide::normalizeStandardsProfileId(opts.standardsProfile);
    out.bundle.projectCode = opts.projectCode.trimmed();
    out.bundle.projectName = !opts.projectName.trimmed().isEmpty() ? opts.projectName.trimmed() : ctx.index.fileId();
    out.bundle.stage = opts.stage.trimmed();
    out.bundle.layoutMode = effLayout;
    out.bundle.preferredSheetFormat = opts.sheetFormat.trimmed().isEmpty() ? QStringLiteral("AUTO") : opts.sheetFormat.trimmed().toUpper();

    struct PendingViewSpec
    {
        QString kind;
        int storeyIdx = 0;
    };
    QList<PendingViewSpec> specs;
    for (const QString &rawV : requestedViews) {
        const QString vk = rawV.trimmed().toLower();
        if (vk == QLatin1String("plan")) {
            for (int si : planStoreyIndices) {
                specs.append(PendingViewSpec{QStringLiteral("plan"), si});
            }
        } else if (vk == QLatin1String("section") ||
                   vk == QLatin1String("facade_south") || vk == QLatin1String("facade_north") ||
                   vk == QLatin1String("facade_west") || vk == QLatin1String("facade_east")) {
            specs.append(PendingViewSpec{vk, 0});
        } else {
            out.error = QStringLiteral("Неподдерживаемый тип 2D-нарезки IFC view='%1' "
                                       "(допустимы: plan, section, facade_south, facade_north, facade_west, facade_east).")
                            .arg(rawV);
            return false;
        }
    }

    double maxScale = (opts.requestedScaleDenom > 0.0) ? opts.requestedScaleDenom : 0.0;
    QList<AiTwinProjectedView> builtViews;
    for (int i = 0; i < specs.size(); ++i) {
        const PendingViewSpec &sp = specs.at(i);
        AiTwinProjectedView pv;
        pv.viewKind = sp.kind;
        int count = 0;
        bool ok = false;
        if (sp.kind == QLatin1String("plan")) {
            ok = buildPlanSliceScene(ctx, opts, sp.storeyIdx, i + 1, pv.scene, count, &out.error);
            if (ok) out.slicedPlansCount++;
        } else if (sp.kind == QLatin1String("section")) {
            ok = buildSectionSliceScene(ctx, opts, i + 1, pv.scene, count, &out.error);
            if (ok) out.slicedSectionsCount++;
        } else {
            const QString side = sp.kind.mid(7); // after "facade_"
            ok = buildFacadeSliceScene(ctx, opts, side, i + 1, pv.scene, count, &out.error);
            if (ok) out.slicedFacadesCount++;
        }
        if (!ok) return false;
        out.totalSlicedElements += count;
        pv.title = pv.scene.sheet.drawingTitle;
        pv.sheetName = pv.scene.sheet.sheetName;
        maxScale = std::max(maxScale, pv.scene.sheet.resolvedScaleDenom);
        builtViews.append(pv);
    }

    const double commonScale = (opts.requestedScaleDenom > 0.0)
        ? opts.requestedScaleDenom
        : std::max(50.0, maxScale);
    out.bundle.commonScaleDenom = commonScale;

    double cursorX = 0.0;
    for (int i = 0; i < builtViews.size(); ++i) {
        AiTwinProjectedView pv = builtViews.at(i);
        if (std::abs(pv.scene.sheet.resolvedScaleDenom - commonScale) > 1e-3) {
            AiIfcSliceOptions pass2Opts = opts;
            pass2Opts.requestedScaleDenom = commonScale;
            int unusedCount = 0;
            bool ok = false;
            if (specs.at(i).kind == QLatin1String("plan")) {
                ok = buildPlanSliceScene(ctx, pass2Opts, specs.at(i).storeyIdx, i + 1, pv.scene, unusedCount, &out.error);
            } else if (specs.at(i).kind == QLatin1String("section")) {
                ok = buildSectionSliceScene(ctx, pass2Opts, i + 1, pv.scene, unusedCount, &out.error);
            } else {
                ok = buildFacadeSliceScene(ctx, pass2Opts, specs.at(i).kind.mid(7), i + 1, pv.scene, unusedCount, &out.error);
            }
            if (!ok) return false;
            pv.title = pv.scene.sheet.drawingTitle;
            pv.sheetName = pv.scene.sheet.sheetName;
        }

        const AiRectMm b = pv.scene.totalBoundsMm.isValid()
            ? pv.scene.totalBoundsMm
            : AiRectMm{0.0, -2000.0, 12000.0, 9000.0};
        const double dx = cursorX - b.minX;
        translateSceneX(pv.scene, dx);
        pv.modelOffsetXMm = dx;
        pv.placedTotalBoundsMm = pv.scene.totalBoundsMm.isValid()
            ? pv.scene.totalBoundsMm
            : AiRectMm{b.minX + dx, b.minY, b.maxX + dx, b.maxY};
        cursorX = pv.placedTotalBoundsMm.maxX + kViewGapMm;
        out.bundle.views.append(pv);
    }

    out.ok = !out.bundle.views.isEmpty();
    return out.ok;
}

bool AiIfc2dSlicer::sliceIfcToDwg(const QString &ifcFilePath,
                                  const QString &outputDwgPath,
                                  const AiIfcSliceOptions &opts,
                                  AiIfcSliceResult &out,
                                  bool alsoRenderPreview)
{
    if (!sliceIfcToBundle(ifcFilePath, opts, out)) {
        return false;
    }

    const QString cleanOut = outputDwgPath.trimmed();
    if (cleanOut.isEmpty()) {
        out.ok = false;
        out.error = QStringLiteral("Не указан путь output_path для сохранения нарезанного DWG.");
        return false;
    }
    QDir().mkpath(QFileInfo(cleanOut).absolutePath());
    out.dwgPath = QDir::cleanPath(QFileInfo(cleanOut).absoluteFilePath());

    const QJsonObject dwgReq = out.bundle.toDwgBuilderRequestJson(out.dwgPath, alsoRenderPreview);
    const QJsonObject dwgResp = AiDwgEngine::buildDwgDrawing(dwgReq);
    if (!dwgResp.value(QStringLiteral("ok")).toBool()) {
        out.ok = false;
        out.error = dwgResp.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка построения DWG из 2D-нарезки IFC."));
        out.dwgBuildResult = dwgResp;
        return false;
    }
    out.dwgBuildResult = dwgResp.value(QStringLiteral("result")).toObject();
    if (!out.dwgBuildResult.value(QStringLiteral("output_path")).toString().isEmpty()) {
        out.dwgPath = QDir::cleanPath(out.dwgBuildResult.value(QStringLiteral("output_path")).toString());
    }
    out.ok = true;
    return true;
}
