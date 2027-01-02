#include "twin/AiTwinDwgProjector.h"
#include "twin/AiAnnotationDeconflictor.h"
#include "twin/AiTwinGeometryChecks.h"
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

// Marks of the sets of drawings are Cyrillic (GOST R 21.101, table of marks).
QString markOfSet(const QString &discipline)
{
    static const QHash<QString, QString> marks{
        {QStringLiteral("AR"), QStringLiteral("АР")}, {QStringLiteral("AS"), QStringLiteral("АС")}, {QStringLiteral("KR"), QStringLiteral("КР")},
        {QStringLiteral("KJ"), QStringLiteral("КЖ")}, {QStringLiteral("KM"), QStringLiteral("КМ")}, {QStringLiteral("EOM"), QStringLiteral("ЭОМ")},
        {QStringLiteral("OV"), QStringLiteral("ОВ")}, {QStringLiteral("VK"), QStringLiteral("ВК")}, {QStringLiteral("SS"), QStringLiteral("СС")},
        {QStringLiteral("PS"), QStringLiteral("ПС")}, {QStringLiteral("GP"), QStringLiteral("ГП")}, {QStringLiteral("TX"), QStringLiteral("ТХ")}};
    return marks.value(discipline, discipline);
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
        : markOfSet(opts.discipline.trimmed().toUpper());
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
    QHash<QString, AiRectMm> nodeRects;
    double maxNodeX = 0.0;
    double minNodeY = 0.0;
    for (int i = 0; i < ir.nodes.size(); ++i) {
        const QJsonObject node = ir.nodes.at(i).toObject();
        const QString nid = node.value(QStringLiteral("id")).toString().trimmed();
        const QString nKind = node.value(QStringLiteral("kind")).toString().trimmed();
        const QJsonObject props = node.value(QStringLiteral("props")).toObject();

        auto getNum = [&](const QString &key) -> double {
            if (node.contains(key) && node.value(key).isDouble()) return node.value(key).toDouble();
            if (props.contains(key) && props.value(key).isDouble()) return props.value(key).toDouble();
            return 0.0;
        };
        auto getArr = [&](const QString &key) -> QJsonArray {
            if (node.value(key).isArray()) return node.value(key).toArray();
            if (props.value(key).isArray()) return props.value(key).toArray();
            return {};
        };

        AiRectMm rect;
        bool isCircle = false;
        double circleRadiusMm = 0.0;
        QString dimText;
        const QJsonArray bArr = getArr(QStringLiteral("bounds_mm"));
        const QJsonArray fpArr = getArr(QStringLiteral("footprint_mm"));
        const QJsonArray posArr = getArr(QStringLiteral("position_mm")).isEmpty()
            ? getArr(QStringLiteral("center_mm"))
            : getArr(QStringLiteral("position_mm"));
        const double diam = getNum(QStringLiteral("diameter_mm"));
        const double rad = getNum(QStringLiteral("radius_mm"));

        if (bArr.size() >= 4) {
            rect = AiRectMm{
                std::min(bArr.at(0).toDouble(), bArr.at(2).toDouble()),
                std::min(bArr.at(1).toDouble(), bArr.at(3).toDouble()),
                std::max(bArr.at(0).toDouble(), bArr.at(2).toDouble()),
                std::max(bArr.at(1).toDouble(), bArr.at(3).toDouble())
            };
            dimText = QStringLiteral("%1x%2").arg(rect.widthMm(), 0, 'f', 0).arg(rect.depthMm(), 0, 'f', 0);
        } else if (diam > 1.0 || rad > 0.5) {
            isCircle = true;
            circleRadiusMm = (diam > 1.0) ? (diam * 0.5) : rad;
            const double cx = posArr.size() >= 2 ? posArr.at(0).toDouble() : (cursorX + circleRadiusMm);
            const double cy = posArr.size() >= 2 ? posArr.at(1).toDouble() : circleRadiusMm;
            rect = AiRectMm{cx - circleRadiusMm, cy - circleRadiusMm, cx + circleRadiusMm, cy + circleRadiusMm};
            if (posArr.size() < 2) cursorX += circleRadiusMm * 2.0 + 400.0;
            dimText = QStringLiteral("Ø%1").arg(circleRadiusMm * 2.0, 0, 'f', 0);
        } else if (fpArr.size() >= 2 && fpArr.at(0).toDouble() > 1.0 && fpArr.at(1).toDouble() > 1.0) {
            const double w = fpArr.at(0).toDouble();
            const double h = fpArr.at(1).toDouble();
            const double x0 = posArr.size() >= 2 ? (posArr.at(0).toDouble() - w * 0.5) : cursorX;
            const double y0 = posArr.size() >= 2 ? (posArr.at(1).toDouble() - h * 0.5) : 0.0;
            rect = AiRectMm{x0, y0, x0 + w, y0 + h};
            if (posArr.size() < 2) cursorX += w + 600.0;
            dimText = QStringLiteral("%1x%2").arg(w, 0, 'f', 0).arg(h, 0, 'f', 0);
        } else {
            double w = getNum(QStringLiteral("width_mm"));
            if (w <= 1.0) w = getNum(QStringLiteral("dx_mm"));
            double h = getNum(QStringLiteral("height_mm"));
            if (h <= 1.0) h = getNum(QStringLiteral("depth_mm"));
            if (h <= 1.0) h = getNum(QStringLiteral("dy_mm"));
            if (w <= 1.0) w = 1200.0;
            if (h <= 1.0) h = 800.0;
            const double x0 = posArr.size() >= 2 ? (posArr.at(0).toDouble() - w * 0.5) : cursorX;
            const double y0 = posArr.size() >= 2 ? (posArr.at(1).toDouble() - h * 0.5) : 0.0;
            rect = AiRectMm{x0, y0, x0 + w, y0 + h};
            if (posArr.size() < 2) cursorX += w + 400.0;
            dimText = QStringLiteral("%1x%2").arg(w, 0, 'f', 0).arg(h, 0, 'f', 0);
        }

        AiBoundaryElement2d bel;
        bel.id = nid.isEmpty() ? QStringLiteral("NODE_%1").arg(i + 1) : nid;
        bel.layer = QStringLiteral("IR_Элементы");
        bel.hatchPattern = QStringLiteral("ANSI31");
        bel.hatchLayer = QStringLiteral("IR_Штриховка");
        bel.boundsMm = rect;
        if (isCircle) {
            bel.kind = QStringLiteral("polygon");
            const AiPoint2dMm ctr = rectCenter(rect);
            const int segs = 24;
            for (int si = 0; si < segs; ++si) {
                const double ang = (2.0 * kPi * si) / segs;
                bel.verticesMm.append(AiPoint2dMm{
                    ctr.xMm + circleRadiusMm * std::cos(ang),
                    ctr.yMm + circleRadiusMm * std::sin(ang)
                });
            }
        } else {
            bel.kind = QStringLiteral("rect");
        }
        sceneOut.boundaries.append(bel);
        nodeRects.insert(normKey(bel.id), rect);
        maxNodeX = std::max(maxNodeX, rect.maxX);
        minNodeY = std::min(minNodeY, rect.minY);

        // Render explicit ports[] markers when present on node/props
        const QJsonArray ports = getArr(QStringLiteral("ports"));
        for (int pi = 0; pi < ports.size(); ++pi) {
            const QJsonObject po = ports.at(pi).toObject();
            const QString pid = po.value(QStringLiteral("id")).toString(QStringLiteral("P%1").arg(pi + 1));
            const QJsonArray pxy = po.value(QStringLiteral("offset_mm")).toArray();
            const AiPoint2dMm ctr = rectCenter(rect);
            const double px = ctr.xMm + (pxy.size() >= 2 ? pxy.at(0).toDouble() : rect.widthMm() * 0.5);
            const double py = ctr.yMm + (pxy.size() >= 2 ? pxy.at(1).toDouble() : 0.0);
            AiAnnotationItem2d pAnn;
            pAnn.id = QStringLiteral("port:%1:%2").arg(bel.id, pid);
            pAnn.text = pid;
            pAnn.style = QStringLiteral("text");
            pAnn.layer = QStringLiteral("IR_Порты");
            pAnn.preferredPosMm = AiPoint2dMm{px, py};
            pAnn.textHeightPaperMm = 1.6;
            sceneOut.annotations.append(pAnn);
        }

        AiAnnotationItem2d ann;
        ann.id = QStringLiteral("node_label:%1").arg(bel.id);
        ann.text = nKind.isEmpty() ? bel.id : QStringLiteral("%1 (%2)").arg(bel.id, nKind);
        if (!dimText.isEmpty()) ann.text += QStringLiteral(" %1").arg(dimText);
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

    // Universal EOM panel symbols for non-AEC twins: anchor to a matching node when possible,
    // otherwise use the free strip to the right of the node row (compose resolves any collisions).
    if (!ir.mep.electricalPanels.isEmpty()) {
        int panelIdx = 0;
        for (const AiElectricalPanel &p : ir.mep.electricalPanels) {
            if (!p.level.trimmed().isEmpty() && !opts.levelId.trimmed().isEmpty() &&
                normKey(p.level) != normKey(opts.levelId)) {
                continue;
            }
            AiPoint2dMm pos;
            const auto nIt = nodeRects.constFind(normKey(p.hostWallId));
            if (nIt != nodeRects.constEnd()) {
                pos = AiPoint2dMm{nIt.value().maxX + 420.0,
                                  (nIt.value().minY + nIt.value().maxY) * 0.5};
            } else {
                pos = AiPoint2dMm{maxNodeX + 650.0 + 620.0 * panelIdx,
                                  minNodeY + 420.0 + 520.0 * (panelIdx % 3)};
            }
            AiLayoutSpecialElement2d panelSym;
            panelSym.id = p.id.trimmed().isEmpty() ? QStringLiteral("PANEL_%1").arg(panelIdx + 1) : p.id;
            panelSym.kind = QStringLiteral("symbol");
            panelSym.layer = QStringLiteral("IR_ЭОМ");
            panelSym.boundsMm = AiRectMm{pos.xMm - 250.0, pos.yMm - 180.0, pos.xMm + 250.0, pos.yMm + 180.0};
            panelSym.props = QJsonObject{
                {QStringLiteral("symbol"), QStringLiteral("EOM_PANEL")},
                {QStringLiteral("pos"), QJsonArray{pos.xMm, pos.yMm}},
                {QStringLiteral("attributes"), QJsonObject{
                     {QStringLiteral("TAG"), p.name.trimmed().isEmpty() ? panelSym.id : p.name.trimmed()}
                 }}
            };
            sceneOut.specialElements.append(panelSym);
            ++panelIdx;
        }
    }

    // Legend of elements: docked in the free Paper Space zone (never over the drawing viewport).
    if (!ir.nodes.isEmpty()) {
        AiSheetTable2d legend;
        legend.title = QStringLiteral("Легенда элементов");
        legend.headers = {QStringLiteral("Поз."), QStringLiteral("Элемент"), QStringLiteral("Тип")};
        legend.colWidthsMm = {16.0, 52.0, 40.0};
        legend.dock = QStringLiteral("top_right");
        const int maxRows = 40;
        int rowCount = 0;
        for (const QJsonValue &nv : ir.nodes) {
            const QJsonObject no = nv.toObject();
            QString id = no.value(QStringLiteral("id")).toString().trimmed();
            if (id.isEmpty()) id = QStringLiteral("NODE_%1").arg(rowCount + 1);
            const QString kind = no.value(QStringLiteral("kind")).toString().trimmed();
            if (rowCount < maxRows) {
                legend.rows.append(QStringList{id, id, kind});
            }
            ++rowCount;
        }
        if (rowCount > maxRows) {
            legend.rows.append(QStringList{QString(), QStringLiteral("… ещё %1").arg(rowCount - maxRows), QString()});
        }
        if (!legend.rows.isEmpty()) sceneOut.sheetTables.append(legend);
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

QString firstIds(const QStringList &ids)
{
    return ids.mid(0, 15).join(QStringLiteral(", ")) + (ids.size() > 15 ? QStringLiteral(" и ещё %1").arg(ids.size() - 15) : QString());
}

bool shouldProjectMepNetworks(const AiTwinProjectionOptions &opts)
{
    if (opts.includeMepNetworks) {
        return true;
    }
    const QString d = opts.discipline.trimmed().toUpper();
    return d == QLatin1String("VK") || d == QLatin1String("ВК") ||
           d == QLatin1String("OV") || d == QLatin1String("ОВ") ||
           d == QLatin1String("EOM") || d == QLatin1String("ЭОМ") ||
           d == QLatin1String("MEP") ||
           d == QLatin1String("SS") || d == QLatin1String("СС") ||
           d == QLatin1String("TX") || d == QLatin1String("ТХ");
}

bool shouldProjectStructuralOverlay(const AiTwinProjectionOptions &opts)
{
    if (opts.includeStructuralOverlay) {
        return true;
    }
    const QString d = opts.discipline.trimmed().toUpper();
    return d == QLatin1String("KR") || d == QLatin1String("КР") ||
           d == QLatin1String("KJ") || d == QLatin1String("КЖ") ||
           d == QLatin1String("KM") || d == QLatin1String("КМ");
}

int mepColorForKind(const QString &kindLow, const QString &sysLow)
{
    if (sysLow.contains(QLatin1String("sewer")) || sysLow.contains(QLatin1String("k1")) ||
        sysLow.contains(QLatin1String("к1")) || sysLow.contains(QLatin1String("drain"))) {
        return 30;
    }
    if (sysLow.contains(QLatin1String("hot")) || sysLow.contains(QLatin1String("heat")) ||
        sysLow.contains(QLatin1String("t1")) || sysLow.contains(QLatin1String("т1")) ||
        sysLow.contains(QLatin1String("ov"))) {
        return 1;
    }
    if (kindLow == QLatin1String("duct")) {
        return 3;
    }
    if (kindLow == QLatin1String("cable_tray") || kindLow == QLatin1String("conduit")) {
        return 2;
    }
    return 5;
}

void emitLineSp(AiLayout2dScene &scene,
                const QString &id,
                const QString &layer,
                double x0,
                double y0,
                double x1,
                double y1,
                int color,
                double lwMm,
                const QString &linetype = QStringLiteral("Continuous"))
{
    if (std::hypot(x1 - x0, y1 - y0) <= 0.1) {
        return;
    }
    AiLayoutSpecialElement2d sp;
    sp.id = id;
    sp.kind = QStringLiteral("line");
    sp.layer = layer;
    sp.boundsMm = AiRectMm{std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1)};
    sp.props = QJsonObject{
        {QStringLiteral("start"), QJsonArray{x0, y0}},
        {QStringLiteral("end"), QJsonArray{x1, y1}},
        {QStringLiteral("color"), color},
        {QStringLiteral("lineweight_mm"), lwMm},
        {QStringLiteral("linetype"), linetype}
    };
    scene.specialElements.append(sp);
}

void emitRectOutlineSp(AiLayout2dScene &scene,
                       const QString &idPrefix,
                       const QString &layer,
                       const AiRectMm &r,
                       int color,
                       double lwMm,
                       const QString &linetype)
{
    if (!r.isValid()) {
        return;
    }
    emitLineSp(scene, idPrefix + QStringLiteral("_b"), layer, r.minX, r.minY, r.maxX, r.minY, color, lwMm, linetype);
    emitLineSp(scene, idPrefix + QStringLiteral("_r"), layer, r.maxX, r.minY, r.maxX, r.maxY, color, lwMm, linetype);
    emitLineSp(scene, idPrefix + QStringLiteral("_t"), layer, r.maxX, r.maxY, r.minX, r.maxY, color, lwMm, linetype);
    emitLineSp(scene, idPrefix + QStringLiteral("_l"), layer, r.minX, r.maxY, r.minX, r.minY, color, lwMm, linetype);
}

void projectUniversal3dNetworksAndStructuralToPlan(const AiBuildingIr &ir,
                                                   const QString &effLevelKey,
                                                   bool drawMep,
                                                   bool drawStruct,
                                                   AiLayout2dScene &scene)
{
    if (drawMep) {
        QHash<QString, QString> sysKind;
        for (const AiMepSystem &sys : ir.mep.systems) {
            sysKind.insert(normKey(sys.id), normKey(sys.kind));
        }
        for (const AiMepSegment &seg : ir.mep.segments) {
            if (!seg.level.trimmed().isEmpty() && normKey(seg.level) != effLevelKey) {
                continue;
            }
            const QString sKey = normKey(seg.system);
            const QString sk = sysKind.value(sKey, sKey);
            const QString kLow = normKey(seg.kind);
            const int col = mepColorForKind(kLow, sk);
            const double lw = std::max(0.35, std::min(0.70, (seg.diameterMm > 0.0 ? seg.diameterMm : seg.widthMm) / 220.0));
            const QString lt = (kLow == QLatin1String("cable_tray") || kLow == QLatin1String("conduit"))
                ? QStringLiteral("DASHED")
                : QStringLiteral("Continuous");
            emitLineSp(scene,
                       QStringLiteral("mep_seg_%1").arg(seg.id),
                       QStringLiteral("IR_Сети"),
                       seg.startMm[0], seg.startMm[1],
                       seg.endMm[0], seg.endMm[1],
                       col, lw, lt);
        }
        for (const AiMepTerminal &term : ir.mep.terminals) {
            if (!term.level.trimmed().isEmpty() && normKey(term.level) != effLevelKey) {
                continue;
            }
            const double hw = std::max(100.0, term.sizeMm[0] * 0.5);
            const double hd = std::max(100.0, term.sizeMm[1] * 0.5);
            const AiRectMm r{
                term.positionMm[0] - hw, term.positionMm[1] - hd,
                term.positionMm[0] + hw, term.positionMm[1] + hd
            };
            emitRectOutlineSp(scene, QStringLiteral("mep_term_%1").arg(term.id), QStringLiteral("IR_Сети"),
                              r, 5, 0.30, QStringLiteral("Continuous"));
        }
        for (const AiTwinRoute3d &rt : ir.routes3d) {
            const QString kLow = normKey(rt.kind);
            const QString mLow = normKey(rt.medium.isEmpty() ? rt.system : rt.medium);
            const int col = mepColorForKind(kLow, mLow);
            const QString lt = (kLow == QLatin1String("cable_tray") || kLow == QLatin1String("conduit"))
                ? QStringLiteral("DASHED")
                : QStringLiteral("Continuous");
            for (int i = 0; i + 1 < rt.waypointsMm.size(); ++i) {
                emitLineSp(scene,
                           QStringLiteral("route3d_%1_%2").arg(rt.id).arg(i),
                           QStringLiteral("IR_Трассы"),
                           rt.waypointsMm[i][0], rt.waypointsMm[i][1],
                           rt.waypointsMm[i + 1][0], rt.waypointsMm[i + 1][1],
                           col, 0.45, lt);
            }
        }
        for (const AiTwinPort3d &pt : ir.ports) {
            const double r = std::max(45.0, pt.diameterMm > 0.0 ? pt.diameterMm * 0.6 : 60.0);
            AiLayoutSpecialElement2d sp;
            sp.id = QStringLiteral("port_%1").arg(pt.id);
            sp.kind = QStringLiteral("circle");
            sp.layer = QStringLiteral("IR_Трассы");
            sp.boundsMm = AiRectMm{pt.positionMm[0] - r, pt.positionMm[1] - r,
                                   pt.positionMm[0] + r, pt.positionMm[1] + r};
            sp.props = QJsonObject{
                {QStringLiteral("center"), QJsonArray{pt.positionMm[0], pt.positionMm[1]}},
                {QStringLiteral("radius_mm"), r},
                {QStringLiteral("color"), 4},
                {QStringLiteral("lineweight_mm"), 0.25},
                {QStringLiteral("center_mark"), false}
            };
            scene.specialElements.append(sp);
        }
    }

    if (drawStruct) {
        for (const AiStructuralBoxItem &ftg : ir.structural.footings) {
            if (!ftg.level.trimmed().isEmpty() && normKey(ftg.level) != effLevelKey) {
                continue;
            }
            const double hw = std::max(50.0, ftg.sizeMm[0] * 0.5);
            const double hd = std::max(50.0, ftg.sizeMm[1] * 0.5);
            const double cx = ftg.isOriginCorner ? (ftg.positionMm[0] + hw) : ftg.positionMm[0];
            const double cy = ftg.isOriginCorner ? (ftg.positionMm[1] + hd) : ftg.positionMm[1];
            const AiRectMm r{cx - hw, cy - hd, cx + hw, cy + hd};
            emitRectOutlineSp(scene, QStringLiteral("str_ftg_%1").arg(ftg.id), QStringLiteral("IR_Конструкции"),
                              r, 8, 0.30, QStringLiteral("DASHED"));
        }
        for (const AiStructuralBoxItem &col : ir.structural.columns) {
            if (!col.level.trimmed().isEmpty() && normKey(col.level) != effLevelKey) {
                continue;
            }
            const double hw = std::max(50.0, col.sizeMm[0] * 0.5);
            const double hd = std::max(50.0, col.sizeMm[1] * 0.5);
            const double cx = col.isOriginCorner ? (col.positionMm[0] + hw) : col.positionMm[0];
            const double cy = col.isOriginCorner ? (col.positionMm[1] + hd) : col.positionMm[1];
            AiBoundaryElement2d bel;
            bel.id = QStringLiteral("str_col_%1").arg(col.id);
            bel.kind = QStringLiteral("rect");
            bel.layer = QStringLiteral("IR_Конструкции");
            bel.hatchPattern = QStringLiteral("ANSI31");
            bel.hatchLayer = QStringLiteral("IR_Штриховка");
            bel.boundsMm = AiRectMm{cx - hw, cy - hd, cx + hw, cy + hd};
            bel.meta = QJsonObject{{QStringLiteral("lineweight_mm"), 0.50}};
            scene.boundaries.append(bel);
        }
        for (const AiStructuralLinearItem &bm : ir.structural.beams) {
            if (!bm.level.trimmed().isEmpty() && normKey(bm.level) != effLevelKey) {
                continue;
            }
            emitLineSp(scene,
                       QStringLiteral("str_bm_%1").arg(bm.id),
                       QStringLiteral("IR_Конструкции"),
                       bm.startMm[0], bm.startMm[1],
                       bm.endMm[0], bm.endMm[1],
                       1, 0.35, QStringLiteral("DASHED"));
        }
        for (const AiStructuralLinearItem &mb : ir.structural.members) {
            if (!mb.level.trimmed().isEmpty() && normKey(mb.level) != effLevelKey) {
                continue;
            }
            emitLineSp(scene,
                       QStringLiteral("str_mb_%1").arg(mb.id),
                       QStringLiteral("IR_Конструкции"),
                       mb.startMm[0], mb.startMm[1],
                       mb.endMm[0], mb.endMm[1],
                       6, 0.30, QStringLiteral("DASHED"));
        }
    }
}

void addPlanWarnings(const AiBuildingIr &ir,
                     const QString &levelId,
                     bool mepNetworksProjected,
                     AiLayout2dScene &scene)
{
    QStringList segments, terminals, noSwing;
    for (const AiMepSegment &g : ir.mep.segments) {
        if (g.level.trimmed().isEmpty() || normKey(g.level) == normKey(levelId)) segments << g.id;
    }
    for (const AiMepTerminal &t : ir.mep.terminals) {
        if (t.level.trimmed().isEmpty() || normKey(t.level) == normKey(levelId)) terminals << t.id;
    }
    if (!mepNetworksProjected && (!segments.isEmpty() || !terminals.isEmpty())) {
        QStringList parts;
        if (!segments.isEmpty()) parts << QStringLiteral("участки %1").arg(firstIds(segments));
        if (!terminals.isEmpty()) parts << QStringLiteral("приборы %1").arg(firstIds(terminals));
        scene.warnings << QStringLiteral("План уровня '%1': инженерные сети на плане не вычерчиваются, не показаны %2. В IFC они есть.").arg(levelId, parts.join(QStringLiteral("; ")));
    }
    for (const AiBuildingOpening &o : ir.openings) {
        const AiBuildingWall *w = ir.findWall(o.hostWallId);
        if (o.kind == QLatin1String("door") && o.swing.trimmed().isEmpty() && w && normKey(w->level) == normKey(levelId)) noSwing << o.id;
    }
    if (!noSwing.isEmpty()) {
        scene.warnings << QStringLiteral("План уровня '%1': сторона открывания (swing) не задана, полотно не показано у дверей %2.").arg(levelId, firstIds(noSwing));
    }
}

double doorSwingSideFactor(const QString &swingRaw)
{
    return AiTwinGeometryChecks::parseDoorSwing(swingRaw).side;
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
    if (AiMechAssemblyProjector::isMechDomain(ir.effectiveDomain())) {
        if (vk == QLatin1String("plan") && !AiMechAssemblyProjector::hasRichMechanicalFeatures(ir)) {
            return projectPlan(ir, opts, sceneOut, overrides, errOut);
        }
        return AiMechAssemblyProjector().project(ir, opts, sceneOut, overrides, errOut);
    }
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
    if (cleanView != QLatin1String("plan") &&
        !(AiMechAssemblyProjector::isMechDomain(ir.effectiveDomain()) &&
          (cleanView == QLatin1String("assembly") ||
           cleanView == QLatin1String("front") ||
           cleanView == QLatin1String("side") ||
           cleanView == QLatin1String("side_section")))) {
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
        if (AiMechAssemblyProjector::isMechDomain(ir.effectiveDomain()) &&
            AiMechAssemblyProjector::hasRichMechanicalFeatures(ir)) {
            AiTwinProjectionOptions effOpts = opts;
            effOpts.failOnValidationErrors = false;
            return AiMechAssemblyProjector().project(ir, effOpts, sceneOut, overrides, errOut);
        }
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
    const bool drawMep = shouldProjectMepNetworks(opts);
    const bool drawStruct = shouldProjectStructuralOverlay(opts);
    addPlanWarnings(ir, effLevelId, drawMep, sceneOut);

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
                    const bool hingeAtEnd = AiTwinGeometryChecks::parseDoorSwing(o.swing).hingeAtEnd;
                    const double hingeMm = o.offsetMm + (hingeAtEnd ? o.widthMm : 0.0);
                    env.pivotMm = AiPoint2dMm{
                        rw.startMm.xMm + ux * hingeMm + nx * halfT,
                        rw.startMm.yMm + uy * hingeMm + ny * halfT
                    };
                    env.radiusMm = o.widthMm;
                    env.startAngleDeg = wallAngleDeg + (hingeAtEnd ? 180.0 : 0.0);
                    env.sweepAngleDeg = (hingeAtEnd ? -90.0 : 90.0) * side;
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
        if (r.hasPolygonMm()) {
            AiBoundaryElement2d rPoly;
            rPoly.id = QStringLiteral("room_poly:%1").arg(r.id);
            rPoly.kind = QStringLiteral("polygon");
            rPoly.layer = QStringLiteral("IR_Помещения_Контур");
            rPoly.boundsMm = roomBox;
            rPoly.verticesMm = r.polygonMm;
            sceneOut.boundaries.append(rPoly);
        }
        const double areaVal = (r.areaM2 > 0.0) ? r.areaM2 : (r.hasPolygonMm() ? r.polygonAreaM2() : roomBox.areaM2());
        totalAreaM2 += areaVal;
        const QString areaText = cLoc.toString(areaVal, 'f', 1).replace(QLatin1Char('.'), QLatin1Char(','));

        AiPoint2dMm tagPos = rectCenter(clearRect);
        if (r.hasPolygonMm() && obstacleRects.isEmpty()) {
            double cx = 0.0, cy = 0.0;
            for (const AiPoint2dMm &pt : r.polygonMm) { cx += pt.xMm; cy += pt.yMm; }
            const AiPoint2dMm avg{cx / r.polygonMm.size(), cy / r.polygonMm.size()};
            if (avg.xMm >= roomBox.minX && avg.xMm <= roomBox.maxX && avg.yMm >= roomBox.minY && avg.yMm <= roomBox.maxY) {
                tagPos = avg;
            }
        }

        AiAnnotationItem2d tag;
        tag.id = QStringLiteral("room_tag:%1").arg(r.id);
        tag.text = r.name.trimmed().isEmpty() ? r.id : r.name.trimmed();
        tag.style = QStringLiteral("room_tag");
        tag.layer = QStringLiteral("IR_Помещения");
        tag.preferredPosMm = tagPos;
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

    // 8b. Universal 3D MEP networks, routes_3d[], ports[], and structural elements projection (W9-R2-02 / T4 closure)
    if (drawMep || drawStruct) {
        projectUniversal3dNetworksAndStructuralToPlan(ir, effLevelKey, drawMep, drawStruct, sceneOut);
    }

    // Non-architectural disciplines get a docked element/panel schedule in the free sheet zone:
    // a legend of KR/EOM elements and electrical panels placed in Paper Space, never over the plan.
    {
        const QString discUp = opts.discipline.trimmed().toUpper();
        const bool nonArchitectural = !(discUp.isEmpty() || discUp == QLatin1String("AR") ||
                                        discUp == QLatin1String("АР"));
        if (nonArchitectural && (!ir.mep.electricalPanels.isEmpty() || !ir.nodes.isEmpty())) {
            AiSheetTable2d legend;
            legend.title = QStringLiteral("Спецификация щитов и элементов");
            legend.headers = {QStringLiteral("Поз."), QStringLiteral("Обозначение / элемент"),
                              QStringLiteral("Тип"), QStringLiteral("Уровень")};
            legend.colWidthsMm = {14.0, 56.0, 28.0, 20.0};
            legend.dock = QStringLiteral("top_right");
            const int maxRows = 40;
            int total = 0;
            for (const AiElectricalPanel &p : ir.mep.electricalPanels) {
                if (total < maxRows) {
                    legend.rows.append(QStringList{
                        p.id, p.name.trimmed().isEmpty() ? p.id : p.name.trimmed(),
                        QStringLiteral("Щит"), p.level});
                }
                ++total;
            }
            for (const QJsonValue &nv : ir.nodes) {
                const QJsonObject no = nv.toObject();
                const QString nid = no.value(QStringLiteral("id")).toString().trimmed();
                if (nid.isEmpty()) continue;
                if (total < maxRows) {
                    legend.rows.append(QStringList{
                        nid, nid, no.value(QStringLiteral("kind")).toString().trimmed(), QString()});
                }
                ++total;
            }
            if (total > maxRows) {
                legend.rows.append(QStringList{QString(), QStringLiteral("… ещё %1").arg(total - maxRows), QString(), QString()});
            }
            if (!legend.rows.isEmpty()) sceneOut.sheetTables.append(legend);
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
    // 1:2,5 and 2,5:1 are scales of GOST 2.302 too.
    const auto term = [](double v) {
        const double whole = std::round(v);
        return (v >= 100.0 || std::abs(v - whole) < 0.005 * v ? QString::number(whole, 'f', 0) : QString::number(v, 'g', 3)).replace(QLatin1Char('.'), QLatin1Char(','));
    };
    if (denom >= 0.995) {
        return QStringLiteral("1:%1").arg(term(std::max(1.0, denom)));
    }
    return QStringLiteral("%1:1").arg(term(1.0 / std::max(1e-6, denom)));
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
    QStringList warnings;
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
        env.warnings << QStringLiteral("Разрезы и фасады: отметка земли в модели не задана, земля показана на уровне пола, цоколь и фундамент не показаны. Чтобы их показать, добавьте уровень земли ниже первого этажа.");
    }
    QStringList noSlab;
    for (const AiBuildingLevel &lv : env.sortedLevels) {
        if (lv.slabThicknessMm <= 10.0 && lv.elevationMm >= env.zFirstFloor - 10.0) noSlab << lv.id;
    }
    if (!noSlab.isEmpty()) {
        env.warnings << QStringLiteral("Разрезы: толщина плиты (slab_thickness_mm) не задана у уровней %1, условно показано 200 мм.").arg(noSlab.join(QStringLiteral(", ")));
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
        if (i + 1 == env.sortedLevels.size() && lv.clearHeightMm <= 0.0 && levelsWithWalls.contains(lv.id.trimmed().toLower())) {
            env.warnings << QStringLiteral("Разрезы и фасады: высота верхнего этажа '%1' (clear_height_mm) не задана, верх стен показан на %2 мм от пола.").arg(lv.id).arg(topZ - lv.elevationMm, 0, 'f', 0);
        }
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
        {QStringLiteral("y_scale"), yScale},
        {QStringLiteral("fixed_position"), true}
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
        static const char *const kPointKeys[] = {"pos", "leader_to", "center", "start", "end", "target", "shelf"};
        for (const char *pk : kPointKeys) {
            const QString key = QLatin1String(pk);
            if (sp.props.contains(key)) {
                const QJsonArray pArr = sp.props.value(key).toArray();
                if (pArr.size() >= 2) {
                    sp.props.insert(key, QJsonArray{pArr.at(0).toDouble() + dx, pArr.at(1).toDouble()});
                }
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
    const double effPad = (b.isValid() && std::max(b.widthMm(), b.depthMm()) < 2500.0)
        ? std::max(8.0, std::max(b.widthMm(), b.depthMm()) * 0.08)
        : padMm;
    return QJsonArray{
        b.minX - effPad,
        b.minY - effPad,
        b.maxX + effPad,
        b.maxY + effPad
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
    bool hasMechViews = false;
    for (const AiTwinProjectedView &v : views) {
        layoutScenesArr.append(v.scene.toLayoutSceneJson());
        const QString vkLow = v.viewKind.trimmed().toLower();
        if (vkLow == QLatin1String("front") ||
            vkLow == QLatin1String("side") ||
            vkLow == QLatin1String("side_section") ||
            vkLow == QLatin1String("assembly")) {
            hasMechViews = true;
        }
    }

    const QString scaleLabel = cadx02_detail::formatScaleLabel(commonScaleDenom > 0.0 ? commonScaleDenom : 100.0);
    const QString prof = standardsProfile.trimmed().isEmpty() ? QStringLiteral("RU_GOST") : standardsProfile.trimmed();
    const bool singleSheet = (layoutMode.trimmed().compare(QLatin1String("single_sheet"), Qt::CaseInsensitive) == 0);
    const bool isRuProf = prof.startsWith(QLatin1String("RU_"), Qt::CaseInsensitive);
    const bool isAsmeProf = prof.startsWith(QLatin1String("ASME"), Qt::CaseInsensitive);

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
        const QString defaultFmt = hasMechViews
            ? (isAsmeProf ? QStringLiteral("ANSI_B") : QStringLiteral("A3"))
            : QStringLiteral("A1");
        const QString fmt = (!preferredSheetFormat.trimmed().isEmpty() &&
                             preferredSheetFormat.trimmed().compare(QLatin1String("AUTO"), Qt::CaseInsensitive) != 0)
            ? preferredSheetFormat.trimmed().toUpper()
            : defaultFmt;
        const QString sheetTitle = hasMechViews
            ? (isRuProf ? QStringLiteral("Сборочный чертёж") : QStringLiteral("Assembly Drawing"))
            : QStringLiteral("Разрез и фасады");
        QJsonObject sh{
            {QStringLiteral("name"), sheetTitle},
            {QStringLiteral("sheet"), QStringLiteral("1")},
            {QStringLiteral("format"), fmt},
            {QStringLiteral("landscape"), true},
            {QStringLiteral("scale"), scaleLabel},
            {QStringLiteral("drawing_title"), sheetTitle},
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
                {QStringLiteral("sheet"), v.scene.sheet.sheetNumber.isEmpty() ? QString::number(i + 1) : v.scene.sheet.sheetNumber},
                {QStringLiteral("format"), fmt},
                {QStringLiteral("landscape"), true},
                {QStringLiteral("scale"), scaleLabel},
                {QStringLiteral("drawing_title"), v.title},
                {QStringLiteral("standard_profile"), prof},
                {QStringLiteral("model_bbox"), cadx02_detail::paddedBBoxJson(b)}
            };
            const QString code = hasMechViews ? projectCode.trimmed() : v.scene.sheet.sheetCode.trimmed();
            if (!code.isEmpty()) sh.insert(QStringLiteral("code"), code);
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
    if (AiMechAssemblyProjector::isMechDomain(ir.effectiveDomain())) {
        AiTwinProjectionOptions effOpts = opts;
        effOpts.failOnValidationErrors = false;
        return AiMechAssemblyProjector::projectSideSectionView(ir, effOpts, sceneOut, overrides, errOut);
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
    sceneOut.warnings = vEnv.warnings;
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
    sceneOut.warnings = vEnv.warnings;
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

    const bool isMech = AiMechAssemblyProjector::isMechDomain(ir.effectiveDomain());
    const QStringList viewOrder = opts.views.isEmpty()
        ? (isMech
               ? QStringList{QStringLiteral("front"), QStringLiteral("side_section")}
               : QStringList{
                     QStringLiteral("section"),
                     QStringLiteral("facade_south"),
                     QStringLiteral("facade_north"),
                     QStringLiteral("facade_west"),
                     QStringLiteral("facade_east")
                 })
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

    const int firstSheet = std::max(1, opts.sheetNumber.trimmed().toInt());

    // Pass 1: Project each view to discover a consistent scale
    double maxScale = opts.requestedScaleDenom > 0.0 ? opts.requestedScaleDenom : 0.0;
    QList<AiTwinProjectedView> firstPass;
    for (int i = 0; i < viewOrder.size(); ++i) {
        const QString vk = viewOrder.at(i).trimmed().toLower();
        AiTwinProjectionOptions vOpts = opts;
        vOpts.failOnValidationErrors = false;
        vOpts.viewKind = vk;
        vOpts.sheetNumber = QString::number(firstSheet + i);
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
        : (isMech ? std::max(1.0, maxScale) : std::max(50.0, maxScale));
    bundleOut.commonScaleDenom = commonScale;

    // Pass 2: Normalize scale across all views and translate horizontally without overlap
    double cursorX = 0.0;
    for (int i = 0; i < firstPass.size(); ++i) {
        AiTwinProjectedView pv = firstPass.at(i);
        if (std::abs(pv.scene.sheet.resolvedScaleDenom - commonScale) > 1e-3) {
            AiTwinProjectionOptions vOpts = opts;
            vOpts.failOnValidationErrors = false;
            vOpts.viewKind = pv.viewKind;
            vOpts.requestedScaleDenom = commonScale;
            vOpts.sheetNumber = QString::number(firstSheet + i);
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
        const double viewSep = isMech
            ? std::max(100.0, std::max(b.widthMm(), b.depthMm()) * 0.55)
            : 24000.0;
        cursorX = pv.placedTotalBoundsMm.maxX + viewSep;
        bundleOut.views.append(pv);
    }

    return true;
}

namespace mech_detail {

struct MechPart
{
    int pos = 1;
    QString id;
    QString kind;
    QString name;
    QString designation;
    QString material;
    int qty = 1;
    double massKg = 0.0;

    double cx = 0.0;
    double cy = 0.0;
    double cz = 0.0;
    double dx = 0.0;
    double dy = 0.0;
    double dz = 0.0;

    double diameterMm = 0.0;
    double boreDiameterMm = 0.0;
    double boltCircleMm = 0.0;
    double boltHoleMm = 9.0;
    int boltCount = 0;
    double wallThicknessMm = 0.0;
    bool facingFront = false;
    bool isShaftLike = false;
    bool isHousingLike = false;
    bool hasExplicitX = false;
    bool hasExplicitY = false;
    bool hasExplicitZ = false;
    bool hasBounds = false;
    bool isSpatial3d = false;
    QString mountSide;
    QString clearanceSide;
    double serviceClearanceMm = 0.0;
    AiRectMm explicitClearanceRect;
    bool hasExplicitClearanceRect = false;
    double swingRadiusMm = 0.0;
    AiPoint2dMm swingPivotMm;
    bool hasSwingPivot = false;
    double swingStartDeg = 0.0;
    double swingSweepDeg = 90.0;
};

struct MechClearanceSpec
{
    QString id;
    QString ownerId;
    QString hostBoundaryId;
    QString kind = QStringLiteral("rect_zone");
    QString view = QStringLiteral("front"); // "front" | "side_section" | "both"
    AiRectMm rectMm;
    AiPoint2dMm pivotMm;
    double radiusMm = 0.0;
    double startAngleDeg = 0.0;
    double sweepAngleDeg = 90.0;
    double leafAngleDeg = 90.0;
};

bool readOptDouble(const QJsonObject &node, const QJsonObject &props, const char *key, double &outVal)
{
    const QString k = QLatin1String(key);
    const QJsonValue nv = node.value(k);
    if (nv.isDouble()) {
        outVal = nv.toDouble();
        return true;
    }
    const QJsonValue pv = props.value(k);
    if (pv.isDouble()) {
        outVal = pv.toDouble();
        return true;
    }
    return false;
}

double readNumOr(const QJsonObject &node, const QJsonObject &props, const char *key, double fallback = 0.0)
{
    double v = fallback;
    return readOptDouble(node, props, key, v) ? v : fallback;
}

QString readStrOr(const QJsonObject &node, const QJsonObject &props, const char *key, const QString &fallback = QString())
{
    const QString k = QLatin1String(key);
    const QString ns = node.value(k).toString().trimmed();
    if (!ns.isEmpty()) {
        return ns;
    }
    const QString ps = props.value(k).toString().trimmed();
    if (!ps.isEmpty()) {
        return ps;
    }
    return fallback;
}

bool isKindShaftLike(const QString &kindLow)
{
    return kindLow == QLatin1String("shaft") ||
           kindLow == QLatin1String("axle") ||
           kindLow == QLatin1String("spindle") ||
           kindLow == QLatin1String("pin") ||
           kindLow == QLatin1String("bolt") ||
           kindLow == QLatin1String("fastener") ||
           kindLow == QLatin1String("rod") ||
           kindLow == QLatin1String("key");
}

bool isKindHousingLike(const QString &kindLow)
{
    return kindLow == QLatin1String("housing") ||
           kindLow == QLatin1String("casing") ||
           kindLow == QLatin1String("body") ||
           kindLow == QLatin1String("base") ||
           kindLow == QLatin1String("frame") ||
           kindLow == QLatin1String("block") ||
           kindLow == QLatin1String("box") ||
           kindLow == QLatin1String("bracket") ||
           kindLow == QLatin1String("plate") ||
           kindLow == QLatin1String("flange") ||
           kindLow == QLatin1String("cover") ||
           kindLow == QLatin1String("sleeve") ||
           kindLow == QLatin1String("bushing") ||
           kindLow == QLatin1String("bearing") ||
           kindLow == QLatin1String("gear");
}

QList<double> dedupSortedStations(const QList<double> &raw, double minStepMm = 4.0)
{
    QList<double> vals = raw;
    std::sort(vals.begin(), vals.end());
    QList<double> out;
    for (double v : vals) {
        if (!std::isfinite(v)) {
            continue;
        }
        if (out.isEmpty() || std::abs(v - out.last()) >= minStepMm) {
            out.append(v);
        }
    }
    return out;
}

QString truncateForCell(const QString &s, int maxLen)
{
    const QString t = s.trimmed();
    if (t.size() <= maxLen || maxLen <= 3) {
        return t;
    }
    return t.left(maxLen - 1) + QStringLiteral("…");
}

bool parseMechModel(const AiBuildingIr &ir,
                    QList<MechPart> &partsOut,
                    QList<MechClearanceSpec> &clearancesOut,
                    QString *errOut)
{
    partsOut.clear();
    clearancesOut.clear();
    if (ir.nodes.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("Модель mech_assembly_v1 не содержит деталей в массиве nodes.");
        }
        return false;
    }

    static const char *const kPositiveKeys[] = {
        "dx_mm", "dy_mm", "dz_mm", "width_mm", "height_mm", "depth_mm", "length_mm",
        "thickness_mm", "diameter_mm", "outer_diameter_mm", "bore_diameter_mm",
        "bolt_circle_diameter_mm", "bolt_hole_diameter_mm", "mass_kg"
    };

    for (int i = 0; i < ir.nodes.size(); ++i) {
        const QJsonObject node = ir.nodes.at(i).toObject();
        const QJsonObject props = node.value(QStringLiteral("props")).toObject();
        const QString nid = node.value(QStringLiteral("id")).toString().trimmed();
        const QString partLabel = nid.isEmpty() ? QStringLiteral("PART-%1").arg(i + 1) : nid;

        for (const char *pk : kPositiveKeys) {
            double checkVal = 0.0;
            if (readOptDouble(node, props, pk, checkVal) &&
                (!std::isfinite(checkVal) || checkVal <= 0.0)) {
                if (errOut) {
                    *errOut = QStringLiteral("Деталь '%1': некорректный размер '%2' = %3 (должен быть > 0).")
                                  .arg(partLabel, QLatin1String(pk))
                                  .arg(checkVal);
                }
                return false;
            }
        }

        MechPart p;
        p.id = partLabel;
        p.kind = node.value(QStringLiteral("kind")).toString(props.value(QStringLiteral("kind")).toString()).trimmed().toLower();
        p.name = readStrOr(node, props, "name", partLabel);
        p.designation = readStrOr(node, props, "designation", readStrOr(node, props, "code"));
        p.material = readStrOr(node, props, "material", QStringLiteral("Steel 45"));
        p.pos = std::max(1, qRound(readNumOr(node, props, "pos", static_cast<double>(i + 1))));
        p.qty = std::max(1, qRound(readNumOr(node, props, "qty", 1.0)));
        p.massKg = std::max(0.0, readNumOr(node, props, "mass_kg", 0.0));
        p.isShaftLike = isKindShaftLike(p.kind);
        p.isHousingLike = isKindHousingLike(p.kind);

        p.diameterMm = readNumOr(node, props, "diameter_mm", readNumOr(node, props, "outer_diameter_mm", 0.0));
        p.boreDiameterMm = readNumOr(node, props, "bore_diameter_mm", 0.0);
        p.boltCircleMm = readNumOr(node, props, "bolt_circle_diameter_mm", 0.0);
        p.boltHoleMm = readNumOr(node, props, "bolt_hole_diameter_mm", 9.0);
        p.boltCount = qRound(readNumOr(node, props, "bolt_count", 0.0));
        p.wallThicknessMm = readNumOr(node, props, "wall_thickness_mm", 0.0);
        p.facingFront = node.value(QStringLiteral("facing_front")).toBool(
            props.value(QStringLiteral("facing_front")).toBool(false));
        p.mountSide = readStrOr(node, props, "mount_side", readStrOr(node, props, "side")).toLower();
        p.clearanceSide = readStrOr(node, props, "clearance_side", p.mountSide).toLower();
        p.serviceClearanceMm = std::max(0.0, readNumOr(node, props, "service_clearance_mm", 0.0));

        const QJsonArray clrArr = node.contains(QStringLiteral("clearance_rect_mm"))
            ? node.value(QStringLiteral("clearance_rect_mm")).toArray()
            : props.value(QStringLiteral("clearance_rect_mm")).toArray();
        if (clrArr.size() >= 4) {
            p.explicitClearanceRect = AiRectMm{
                std::min(clrArr.at(0).toDouble(), clrArr.at(2).toDouble()),
                std::min(clrArr.at(1).toDouble(), clrArr.at(3).toDouble()),
                std::max(clrArr.at(0).toDouble(), clrArr.at(2).toDouble()),
                std::max(clrArr.at(1).toDouble(), clrArr.at(3).toDouble())
            };
            p.hasExplicitClearanceRect = p.explicitClearanceRect.isValid();
        }

        p.swingRadiusMm = std::max(0.0, readNumOr(node, props, "swing_radius_mm", 0.0));
        const QJsonArray pvArr = node.contains(QStringLiteral("swing_pivot_mm"))
            ? node.value(QStringLiteral("swing_pivot_mm")).toArray()
            : props.value(QStringLiteral("swing_pivot_mm")).toArray();
        if (pvArr.size() >= 2) {
            p.swingPivotMm = AiPoint2dMm{pvArr.at(0).toDouble(), pvArr.at(1).toDouble()};
            p.hasSwingPivot = true;
        }
        p.swingStartDeg = readNumOr(node, props, "swing_start_angle_deg", 0.0);
        p.swingSweepDeg = readNumOr(node, props, "swing_sweep_angle_deg", 90.0);

        const QJsonArray bArr = props.value(QStringLiteral("bounds_mm")).toArray();
        if (bArr.size() >= 4) {
            const double x0 = std::min(bArr.at(0).toDouble(), bArr.at(2).toDouble());
            const double y0 = std::min(bArr.at(1).toDouble(), bArr.at(3).toDouble());
            const double x1 = std::max(bArr.at(0).toDouble(), bArr.at(2).toDouble());
            const double y1 = std::max(bArr.at(1).toDouble(), bArr.at(3).toDouble());
            p.cx = (x0 + x1) * 0.5;
            p.cy = (y0 + y1) * 0.5;
            p.dx = x1 - x0;
            p.dy = y1 - y0;
            p.dz = readNumOr(node, props, "dz_mm",
                             readNumOr(node, props, "depth_mm",
                                       readNumOr(node, props, "thickness_mm", std::max(16.0, std::min(p.dx, p.dy) * 0.65))));
            p.hasExplicitX = true;
            p.hasExplicitY = true;
            p.hasBounds = true;
        } else {
            p.dx = readNumOr(node, props, "dx_mm", readNumOr(node, props, "width_mm", 0.0));
            const double lenVal = readNumOr(node, props, "length_mm", 0.0);
            const double thkVal = readNumOr(node, props, "thickness_mm", 0.0);
            p.dy = readNumOr(node, props, "dy_mm", readNumOr(node, props, "height_mm", 0.0));
            p.dz = readNumOr(node, props, "dz_mm", readNumOr(node, props, "depth_mm", 0.0));

            if (p.isShaftLike) {
                if (p.dx <= 0.0 && lenVal > 0.0) p.dx = lenVal;
                if (p.dy <= 0.0 && p.diameterMm > 0.0) p.dy = p.diameterMm;
                if (p.dz <= 0.0 && p.diameterMm > 0.0) p.dz = p.diameterMm;
            } else {
                if (p.dy <= 0.0 && p.diameterMm > 0.0) p.dy = p.diameterMm;
                if (p.dz <= 0.0 && p.diameterMm > 0.0) p.dz = p.diameterMm;
                if (p.dx <= 0.0) {
                    if (thkVal > 0.0) p.dx = thkVal;
                    else if (lenVal > 0.0) p.dx = lenVal;
                }
            }

            double val = 0.0;
            if (readOptDouble(node, props, "center_x_mm", val) || readOptDouble(node, props, "x_mm", val)) {
                p.cx = val;
                p.hasExplicitX = true;
            }
            if (readOptDouble(node, props, "center_y_mm", val) || readOptDouble(node, props, "y_mm", val)) {
                p.cy = val;
                p.hasExplicitY = true;
            }
            if (readOptDouble(node, props, "center_z_mm", val) || readOptDouble(node, props, "z_mm", val)) {
                p.cz = val;
                p.hasExplicitZ = true;
            }

            const QJsonArray sizeArr = node.contains(QStringLiteral("size_mm"))
                ? node.value(QStringLiteral("size_mm")).toArray()
                : props.value(QStringLiteral("size_mm")).toArray();
            const QJsonArray originArr = node.contains(QStringLiteral("origin_mm"))
                ? node.value(QStringLiteral("origin_mm")).toArray()
                : props.value(QStringLiteral("origin_mm")).toArray();
            const QJsonArray posArr = node.contains(QStringLiteral("position_mm"))
                ? node.value(QStringLiteral("position_mm")).toArray()
                : props.value(QStringLiteral("position_mm")).toArray();

            if (originArr.size() >= 3 || posArr.size() >= 3) {
                const double sx = (sizeArr.size() >= 3 && sizeArr.at(0).toDouble() > 0.0)
                    ? sizeArr.at(0).toDouble()
                    : (p.dx > 0.0 ? p.dx : 160.0);
                const double sy = (sizeArr.size() >= 3 && sizeArr.at(1).toDouble() > 0.0)
                    ? sizeArr.at(1).toDouble()
                    : (p.dy > 0.0 ? p.dy : 120.0);
                const double sz = (sizeArr.size() >= 3 && sizeArr.at(2).toDouble() > 0.0)
                    ? sizeArr.at(2).toDouble()
                    : (p.dz > 0.0 ? p.dz : 100.0);

                const double worldCx = (originArr.size() >= 3)
                    ? (originArr.at(0).toDouble() + sx * 0.5)
                    : posArr.at(0).toDouble();
                const double worldCy = (originArr.size() >= 3)
                    ? (originArr.at(1).toDouble() + sy * 0.5)
                    : posArr.at(1).toDouble();
                const double worldCz = (originArr.size() >= 3)
                    ? (originArr.at(2).toDouble() + sz * 0.5)
                    : posArr.at(2).toDouble();

                // Map world (X, Y, Z) -> Front View (X, Z) and Side View (Y, Z)
                p.cx = worldCx;
                p.cy = worldCz;
                p.cz = worldCy;
                p.dx = sx;
                p.dy = sz;
                p.dz = sy;
                p.hasExplicitX = true;
                p.hasExplicitY = true;
                p.hasExplicitZ = true;
                p.isSpatial3d = true;
            }
        }

        if (p.dx <= 0.0 && p.dy <= 0.0 && p.diameterMm <= 0.0 && p.kind != QLatin1String("shaft")) {
            p.dx = 160.0;
            p.dy = 120.0;
            p.dz = p.dz > 0.0 ? p.dz : 100.0;
        }
        partsOut.append(p);
    }

    // Pass 2: Establish main housing datum & auto-resolve unspecified coordinates / lengths
    int mainIdx = 0;
    double bestScore = -1.0;
    for (int i = 0; i < partsOut.size(); ++i) {
        const MechPart &mp = partsOut.at(i);
        double sc = mp.dx * mp.dy;
        if (mp.kind == QLatin1String("housing") || mp.kind == QLatin1String("casing") || mp.kind == QLatin1String("body")) {
            sc += 1e7;
        } else if (mp.isHousingLike && !mp.isShaftLike) {
            sc += 1e5;
        }
        if (sc > bestScore) {
            bestScore = sc;
            mainIdx = i;
        }
    }

    MechPart &mainPart = partsOut[mainIdx];
    if (mainPart.dx <= 0.0) mainPart.dx = 200.0;
    if (mainPart.dy <= 0.0) mainPart.dy = mainPart.diameterMm > 0.0 ? mainPart.diameterMm : 140.0;
    if (mainPart.dz <= 0.0) mainPart.dz = mainPart.diameterMm > 0.0 ? mainPart.diameterMm : std::max(80.0, mainPart.dy * 0.85);
    if (!mainPart.hasExplicitX) mainPart.cx = mainPart.dx * 0.5;
    if (!mainPart.hasExplicitY) mainPart.cy = mainPart.dy * 0.5;

    const double mainMinX = mainPart.cx - mainPart.dx * 0.5;
    const double mainMaxX = mainPart.cx + mainPart.dx * 0.5;
    const double anchorCx = mainPart.cx;
    const double anchorCy = mainPart.cy;
    const double anchorCz = mainPart.cz;

    double leftCursorX = mainMinX;
    double rightCursorX = mainMaxX;
    int sideToggle = 0;

    for (int i = 0; i < partsOut.size(); ++i) {
        if (i == mainIdx) {
            continue;
        }
        MechPart &p = partsOut[i];
        if (p.isShaftLike) {
            if (p.dy <= 0.0) p.dy = (p.diameterMm > 0.0) ? p.diameterMm : std::max(20.0, mainPart.dy * 0.28);
            if (p.dz <= 0.0) p.dz = p.dy;
            if (p.dx <= 0.0) p.dx = std::max(60.0, mainPart.dx * 1.25);
            if (!p.hasExplicitX) p.cx = anchorCx;
            if (!p.hasExplicitY) p.cy = anchorCy;
            if (!p.hasExplicitZ) p.cz = anchorCz;
        } else {
            if (p.dy <= 0.0) p.dy = (p.diameterMm > 0.0) ? p.diameterMm : std::max(30.0, mainPart.dy * 0.75);
            if (p.dz <= 0.0) p.dz = (p.diameterMm > 0.0) ? p.diameterMm : std::max(30.0, p.dy);
            if (p.dx <= 0.0) p.dx = std::max(14.0, (p.diameterMm > 0.0 ? p.diameterMm * 0.18 : 24.0));
            if (!p.hasExplicitY) p.cy = anchorCy;
            if (!p.hasExplicitZ) p.cz = anchorCz;
            if (!p.hasExplicitX) {
                if (p.kind == QLatin1String("bearing") || p.kind == QLatin1String("sleeve") ||
                    p.kind == QLatin1String("gear") || p.kind == QLatin1String("bushing")) {
                    p.cx = anchorCx;
                } else if (p.mountSide == QLatin1String("left") ||
                           (p.mountSide.isEmpty() && (p.kind == QLatin1String("flange") || (sideToggle % 2 == 0)))) {
                    p.cx = leftCursorX - p.dx * 0.5;
                    leftCursorX -= p.dx;
                    ++sideToggle;
                } else {
                    p.cx = rightCursorX + p.dx * 0.5;
                    rightCursorX += p.dx;
                    ++sideToggle;
                }
            }
        }
    }

    // Derive max passing shaft diameter for bore visualization
    double maxShaftD = 0.0;
    for (const MechPart &p : partsOut) {
        if (p.isShaftLike) {
            maxShaftD = std::max(maxShaftD, std::max(p.diameterMm, p.dy));
        }
    }
    if (mainPart.boreDiameterMm <= 0.0 && maxShaftD > 1.0 && mainPart.dy > maxShaftD + 12.0) {
        mainPart.boreDiameterMm = maxShaftD + std::max(6.0, maxShaftD * 0.15);
    }

    // Ensure unique BOM positions while preserving order
    QSet<int> usedPos;
    int nextAutoPos = 1;
    for (MechPart &p : partsOut) {
        if (usedPos.contains(p.pos)) {
            while (usedPos.contains(nextAutoPos)) {
                ++nextAutoPos;
            }
            p.pos = nextAutoPos;
        }
        usedPos.insert(p.pos);
    }

    // Front View outer bounding box across all parts (used to anchor automatic clearances cleanly outside solids)
    double assyMinX = partsOut.first().cx - partsOut.first().dx * 0.5;
    double assyMaxX = partsOut.first().cx + partsOut.first().dx * 0.5;
    double assyMinY = partsOut.first().cy - partsOut.first().dy * 0.5;
    double assyMaxY = partsOut.first().cy + partsOut.first().dy * 0.5;
    for (const MechPart &p : partsOut) {
        assyMinX = std::min(assyMinX, p.cx - p.dx * 0.5);
        assyMaxX = std::max(assyMaxX, p.cx + p.dx * 0.5);
        assyMinY = std::min(assyMinY, p.cy - p.dy * 0.5);
        assyMaxY = std::max(assyMaxY, p.cy + p.dy * 0.5);
    }

    // Parse domain_data.clearances
    const QJsonArray domClrs = ir.domainDataExtra.value(QStringLiteral("clearances")).toArray();
    for (int ci = 0; ci < domClrs.size(); ++ci) {
        const QJsonObject co = domClrs.at(ci).toObject();
        MechClearanceSpec cs;
        cs.id = co.value(QStringLiteral("id")).toString(QStringLiteral("CLR-%1").arg(ci + 1)).trimmed();
        cs.ownerId = co.value(QStringLiteral("owner_id")).toString().trimmed();
        cs.hostBoundaryId = co.value(QStringLiteral("host_boundary_id")).toString().trimmed();
        cs.kind = co.value(QStringLiteral("kind")).toString(QStringLiteral("rect_zone")).trimmed().toLower();
        cs.view = co.value(QStringLiteral("view")).toString(QStringLiteral("front")).trimmed().toLower();

        if (cs.kind == QLatin1String("rect_zone")) {
            const QJsonArray ra = co.value(QStringLiteral("rect_mm")).toArray();
            if (ra.size() >= 4) {
                cs.rectMm = AiRectMm{
                    std::min(ra.at(0).toDouble(), ra.at(2).toDouble()),
                    std::min(ra.at(1).toDouble(), ra.at(3).toDouble()),
                    std::max(ra.at(0).toDouble(), ra.at(2).toDouble()),
                    std::max(ra.at(1).toDouble(), ra.at(3).toDouble())
                };
                if (cs.rectMm.isValid()) {
                    clearancesOut.append(cs);
                }
            }
        } else if (cs.kind == QLatin1String("arc_sweep")) {
            const QJsonArray pa = co.value(QStringLiteral("pivot_mm")).toArray();
            const double rad = co.value(QStringLiteral("radius_mm")).toDouble(0.0);
            if (pa.size() >= 2 && rad > 1.0) {
                cs.pivotMm = AiPoint2dMm{pa.at(0).toDouble(), pa.at(1).toDouble()};
                cs.radiusMm = rad;
                cs.startAngleDeg = co.value(QStringLiteral("start_angle_deg")).toDouble(0.0);
                cs.sweepAngleDeg = co.value(QStringLiteral("sweep_angle_deg")).toDouble(90.0);
                cs.leafAngleDeg = co.contains(QStringLiteral("leaf_angle_deg"))
                    ? co.value(QStringLiteral("leaf_angle_deg")).toDouble(cs.startAngleDeg + cs.sweepAngleDeg)
                    : (cs.startAngleDeg + cs.sweepAngleDeg);
                clearancesOut.append(cs);
            }
        }
    }

    // Per-node explicit clearances / service clearances / swing arcs
    for (const MechPart &p : partsOut) {
        if (p.hasExplicitClearanceRect) {
            MechClearanceSpec cs;
            cs.id = QStringLiteral("clr_rect_%1").arg(p.id);
            cs.ownerId = p.id;
            cs.hostBoundaryId = QStringLiteral("front_%1").arg(p.id);
            cs.kind = QStringLiteral("rect_zone");
            cs.view = QStringLiteral("front");
            cs.rectMm = p.explicitClearanceRect;
            clearancesOut.append(cs);
        }
        if (p.serviceClearanceMm > 1.0) {
            MechClearanceSpec cs;
            cs.id = QStringLiteral("clr_srv_%1").arg(p.id);
            cs.ownerId = p.id;
            cs.hostBoundaryId = QStringLiteral("front_%1").arg(p.id);
            cs.kind = QStringLiteral("rect_zone");
            cs.view = QStringLiteral("front");
            const double pMinY = p.cy - p.dy * 0.5;
            const double pMaxY = p.cy + p.dy * 0.5;
            const QString cSide = p.clearanceSide.isEmpty()
                ? ((p.cx >= anchorCx) ? QStringLiteral("right") : QStringLiteral("left"))
                : p.clearanceSide;
            if (cSide == QLatin1String("left")) {
                cs.rectMm = AiRectMm{assyMinX - p.serviceClearanceMm - 2.0, pMinY, assyMinX - 2.0, pMaxY};
            } else if (cSide == QLatin1String("top")) {
                cs.rectMm = AiRectMm{p.cx - p.dx * 0.5, assyMaxY + 2.0, p.cx + p.dx * 0.5, assyMaxY + p.serviceClearanceMm + 2.0};
            } else if (cSide == QLatin1String("bottom")) {
                cs.rectMm = AiRectMm{p.cx - p.dx * 0.5, assyMinY - p.serviceClearanceMm - 2.0, p.cx + p.dx * 0.5, assyMinY - 2.0};
            } else {
                cs.rectMm = AiRectMm{assyMaxX + 2.0, pMinY, assyMaxX + 2.0 + p.serviceClearanceMm, pMaxY};
            }
            clearancesOut.append(cs);
        }
        if (p.swingRadiusMm > 2.0) {
            MechClearanceSpec cs;
            cs.id = QStringLiteral("clr_swing_%1").arg(p.id);
            cs.ownerId = p.id;
            cs.hostBoundaryId = QStringLiteral("front_%1").arg(p.id);
            cs.kind = QStringLiteral("arc_sweep");
            cs.view = QStringLiteral("front");
            cs.pivotMm = p.hasSwingPivot
                ? p.swingPivotMm
                : AiPoint2dMm{p.cx + p.dx * 0.5, p.cy + p.dy * 0.5};
            cs.radiusMm = p.swingRadiusMm;
            cs.startAngleDeg = p.swingStartDeg;
            cs.sweepAngleDeg = p.swingSweepDeg;
            cs.leafAngleDeg = p.swingStartDeg + p.swingSweepDeg;
            clearancesOut.append(cs);
        }
    }

    return true;
}

double estimateCompactScale(double spanX, double spanY, double requestedScale)
{
    if (requestedScale > 0.0) {
        return std::max(1.0, requestedScale);
    }
    const double availW = 250.0; // landscape A3 / ANSI_B minus 94mm docked BOM table & dim margins
    const double availH = 180.0;
    const double need = std::max(spanX / availW, spanY / availH);
    static const double kScales[] = {1.0, 2.0, 5.0, 10.0, 20.0, 25.0, 50.0, 100.0};
    for (double s : kScales) {
        if (s >= need * 1.15) {
            return s;
        }
    }
    return std::max(50.0, std::ceil(need / 10.0) * 10.0);
}

bool buildMechScene(const AiBuildingIr &ir,
                    const AiTwinProjectionOptions &opts,
                    bool includeFront,
                    bool includeSideSection,
                    AiLayout2dScene &sceneOut,
                    const AiSheetOverrides *overrides,
                    QString *errOut)
{
    QList<MechPart> parts;
    QList<MechClearanceSpec> clearanceSpecs;
    if (!parseMechModel(ir, parts, clearanceSpecs, errOut)) {
        return false;
    }

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.showBubbles = false;
    for (const AiGridAxis &ax : ir.grid.x) {
        sceneOut.datumGrid.xAxes.append(AiDatumLine2d{ax.id, ax.coordMm, ax.id});
    }
    for (const AiGridAxis &ay : ir.grid.y) {
        sceneOut.datumGrid.yAxes.append(AiDatumLine2d{ay.id, ay.coordMm, ay.id});
    }

    const QString profId = AiDomainGuide::normalizeStandardsProfileId(ir.project.standardsProfile);
    const bool isRu = profId.startsWith(QLatin1String("RU_"), Qt::CaseInsensitive);
    const bool isAsme = profId.startsWith(QLatin1String("ASME"), Qt::CaseInsensitive);

    QString secLetter = isRu ? QStringLiteral("А") : QStringLiteral("A");
    QString secPair = isRu ? QStringLiteral("А–А") : QStringLiteral("A–A");
    if (!opts.sectionName.trimmed().isEmpty()) {
        const QString rawSec = opts.sectionName.trimmed();
        secPair = rawSec;
        const int sepIdx = rawSec.indexOf(QChar('-')) >= 0 ? rawSec.indexOf(QChar('-')) : rawSec.indexOf(QChar(0x2013));
        secLetter = (sepIdx > 0) ? rawSec.left(sepIdx).trimmed() : rawSec;
    }

    // Compute aggregate Front View and Side/Section extents
    bool isSpatial3dAssembly = !ir.routes3d.isEmpty() || !ir.ports.isEmpty();
    double frontMinX = 1e12, frontMaxX = -1e12;
    double frontMinY = 1e12, frontMaxY = -1e12;
    double sideRawMinZ = 1e12, sideRawMaxZ = -1e12;
    double maxDz = 0.0;
    double mainCy = parts.first().cy;
    double mainCx = parts.first().cx;
    double mainCz = parts.first().cz;
    for (int i = 0; i < parts.size(); ++i) {
        const MechPart &p = parts.at(i);
        if (p.isSpatial3d) {
            isSpatial3dAssembly = true;
        }
        frontMinX = std::min(frontMinX, p.cx - p.dx * 0.5);
        frontMaxX = std::max(frontMaxX, p.cx + p.dx * 0.5);
        frontMinY = std::min(frontMinY, p.cy - p.dy * 0.5);
        frontMaxY = std::max(frontMaxY, p.cy + p.dy * 0.5);
        sideRawMinZ = std::min(sideRawMinZ, p.cz - p.dz * 0.5);
        sideRawMaxZ = std::max(sideRawMaxZ, p.cz + p.dz * 0.5);
        maxDz = std::max(maxDz, p.dz);
        if (p.kind == QLatin1String("housing") || p.kind == QLatin1String("casing") || p.kind == QLatin1String("body")) {
            mainCx = p.cx;
            mainCy = p.cy;
            mainCz = p.cz;
        }
    }
    if (isSpatial3dAssembly) {
        mainCz = 0.5 * (sideRawMinZ + sideRawMaxZ);
    }
    const double frontW = std::max(10.0, frontMaxX - frontMinX);
    const double viewH = std::max(10.0, frontMaxY - frontMinY);
    const double sideW = std::max(10.0, isSpatial3dAssembly ? (sideRawMaxZ - sideRawMinZ) : maxDz);
    const double gapX = (includeFront && includeSideSection)
        ? std::max(75.0, std::max(frontW, sideW) * 0.35)
        : 0.0;
    const double sideCenterX = includeFront ? (frontMaxX + gapX + sideW * 0.5) : 0.0;
    const double totalRawSpanX = (includeFront && includeSideSection)
        ? (frontW + gapX + sideW)
        : (includeFront ? frontW : sideW);
    const double estScale = estimateCompactScale(totalRawSpanX, viewH, opts.requestedScaleDenom);

    auto addCenterlineSp = [&](const QString &spId, double x0, double y0, double x1, double y1, double overshoot) {
        AiLayoutSpecialElement2d sp;
        sp.id = spId;
        sp.kind = QStringLiteral("centerline");
        sp.layer = QStringLiteral("IR_Осевые");
        const double minX = std::min(x0, x1);
        const double maxX = std::max(x0, x1);
        const double minY = std::min(y0, y1);
        const double maxY = std::max(y0, y1);
        sp.boundsMm = AiRectMm{minX - 1.0, minY - 1.0, maxX + 1.0, maxY + 1.0};
        sp.props = QJsonObject{
            {QStringLiteral("start"), QJsonArray{x0, y0}},
            {QStringLiteral("end"), QJsonArray{x1, y1}},
            {QStringLiteral("overshoot_mm"), overshoot},
            {QStringLiteral("color"), 1},
            {QStringLiteral("lineweight_mm"), 0.18}
        };
        sceneOut.specialElements.append(sp);
    };

    auto addCircleSp = [&](const QString &spId,
                           double x,
                           double y,
                           double radius,
                           const QString &layer,
                           const QString &linetype,
                           double lw,
                           int color,
                           bool centerMark) {
        if (radius <= 0.15) {
            return;
        }
        AiLayoutSpecialElement2d sp;
        sp.id = spId;
        sp.kind = QStringLiteral("circle");
        sp.layer = layer;
        sp.boundsMm = AiRectMm{x - radius, y - radius, x + radius, y + radius};
        sp.props = QJsonObject{
            {QStringLiteral("center"), QJsonArray{x, y}},
            {QStringLiteral("radius_mm"), radius},
            {QStringLiteral("linetype"), linetype},
            {QStringLiteral("lineweight_mm"), lw},
            {QStringLiteral("color"), color},
            {QStringLiteral("center_mark"), centerMark},
            {QStringLiteral("center_overshoot_mm"), 3.0 * estScale}
        };
        sceneOut.specialElements.append(sp);
    };

    QList<double> frontXRaw, frontYRaw;
    QList<double> sideXRaw, sideYRaw;
    double sideMinX = 1e12, sideMaxX = -1e12;
    double sideMinY = 1e12, sideMaxY = -1e12;

    // 1. Emit Front View (X vs Y)
    if (includeFront) {
        for (const MechPart &p : parts) {
            const double x0 = p.cx - p.dx * 0.5;
            const double x1 = p.cx + p.dx * 0.5;
            const double y0 = p.cy - p.dy * 0.5;
            const double y1 = p.cy + p.dy * 0.5;
            frontXRaw << x0 << x1;
            frontYRaw << y0 << y1;

            AiBoundaryElement2d bel;
            bel.id = QStringLiteral("front_%1").arg(p.id);
            bel.kind = QStringLiteral("rect");
            bel.layer = QStringLiteral("IR_Мех_Контуры");
            bel.boundsMm = AiRectMm{x0, y0, x1, y1};
            bel.hatchPattern.clear();
            bel.meta = QJsonObject{
                {QStringLiteral("lineweight_mm"), 0.50},
                {QStringLiteral("part_id"), p.id},
                {QStringLiteral("pos"), p.pos}
            };
            sceneOut.boundaries.append(bel);

            // If a component faces Z (explicit facing_front, plate/flange without side-only orientation)
            if (p.facingFront && p.diameterMm > 2.0) {
                addCircleSp(QStringLiteral("front_od_%1").arg(p.id), p.cx, p.cy, p.diameterMm * 0.5,
                            QStringLiteral("IR_Мех_Контуры"), QStringLiteral("Continuous"), 0.50, 7, true);
            }
            if (p.facingFront && p.boreDiameterMm > 2.0) {
                addCircleSp(QStringLiteral("front_bore_%1").arg(p.id), p.cx, p.cy, p.boreDiameterMm * 0.5,
                            QStringLiteral("IR_Мех_Контуры"), QStringLiteral("Continuous"), 0.35, 7, false);
            }
            if (p.facingFront && p.boltCircleMm > 2.0) {
                addCircleSp(QStringLiteral("front_bcd_%1").arg(p.id), p.cx, p.cy, p.boltCircleMm * 0.5,
                            QStringLiteral("IR_Осевые"), QStringLiteral("CENTER"), 0.18, 1, false);
                const int bCnt = p.boltCount > 0 ? std::min(24, p.boltCount) : 6;
                const double bRad = std::max(1.5, p.boltHoleMm * 0.5);
                for (int bi = 0; bi < bCnt; ++bi) {
                    const double ang = 2.0 * kPi * static_cast<double>(bi) / static_cast<double>(bCnt);
                    addCircleSp(QStringLiteral("front_bolt_%1_%2").arg(p.id).arg(bi),
                                p.cx + (p.boltCircleMm * 0.5) * std::cos(ang),
                                p.cy + (p.boltCircleMm * 0.5) * std::sin(ang),
                                bRad, QStringLiteral("IR_Мех_Контуры"), QStringLiteral("Continuous"), 0.25, 7, false);
                }
            }
        }

        if (!isSpatial3dAssembly) {
            frontYRaw << mainCy;
            addCenterlineSp(QStringLiteral("cl_front_axis_h"), frontMinX, mainCy, frontMaxX, mainCy, 5.0 * estScale);
            addCenterlineSp(QStringLiteral("cl_front_sym_v"), mainCx, frontMinY, mainCx, frontMaxY, 4.5 * estScale);
        } else {
            for (const AiTwinRoute3d &rt : ir.routes3d) {
                const QString kLow = normKey(rt.kind);
                const QString mLow = normKey(rt.medium.isEmpty() ? rt.system : rt.medium);
                const int col = mepColorForKind(kLow, mLow);
                const QString lt = (kLow == QLatin1String("cable_tray") || kLow == QLatin1String("conduit"))
                    ? QStringLiteral("DASHED")
                    : QStringLiteral("Continuous");
                for (int i = 0; i + 1 < rt.waypointsMm.size(); ++i) {
                    emitLineSp(sceneOut,
                               QStringLiteral("front_route3d_%1_%2").arg(rt.id).arg(i),
                               QStringLiteral("IR_Трассы"),
                               rt.waypointsMm[i][0], rt.waypointsMm[i][2],
                               rt.waypointsMm[i + 1][0], rt.waypointsMm[i + 1][2],
                               col, 0.45, lt);
                }
            }
            for (const AiTwinPort3d &pt : ir.ports) {
                const double r = std::max(18.0, pt.diameterMm > 0.0 ? pt.diameterMm * 0.55 : 22.0);
                addCircleSp(QStringLiteral("front_port_%1").arg(pt.id),
                            pt.positionMm[0], pt.positionMm[2], r,
                            QStringLiteral("IR_Трассы"), QStringLiteral("Continuous"), 0.25, 4, false);
            }
        }
    }

    // 2. Emit Side / Section View A-A (Z vs Y cross-section perpendicular to main X axis)
    if (includeSideSection) {
        for (const MechPart &p : parts) {
            const double zOff = p.cz - mainCz;
            const double sx0 = sideCenterX + zOff - p.dz * 0.5;
            const double sx1 = sideCenterX + zOff + p.dz * 0.5;
            const double sy0 = p.cy - p.dy * 0.5;
            const double sy1 = p.cy + p.dy * 0.5;
            const double partSideCx = sideCenterX + zOff;

            sideMinX = std::min(sideMinX, sx0);
            sideMaxX = std::max(sideMaxX, sx1);
            sideMinY = std::min(sideMinY, sy0);
            sideMaxY = std::max(sideMaxY, sy1);
            sideXRaw << sx0 << sx1;
            sideYRaw << sy0 << sy1;

            if (p.isShaftLike) {
                // Concentric solid shaft shown in end cross-section as solid circle with center_mark (unhatched steel shaft contour)
                const double rShaft = std::max(2.0, (p.diameterMm > 1.0 ? p.diameterMm : p.dy) * 0.5);
                addCircleSp(QStringLiteral("side_shaft_%1").arg(p.id),
                            partSideCx, p.cy, rShaft,
                            QStringLiteral("IR_Мех_Контуры"), QStringLiteral("Continuous"), 0.50, 7, true);
                sideYRaw << (p.cy - rShaft) << (p.cy + rShaft);
                continue;
            }

            if (p.boreDiameterMm > 2.0 && p.dy > p.boreDiameterMm + 4.0) {
                // Cut housing/collar walls split into upper & lower hatched wall bands + bore circle (GOST 2.305)
                const double rBore = p.boreDiameterMm * 0.5;
                const double wallTopMinY = p.cy + rBore;
                const double wallBotMaxY = p.cy - rBore;

                if (sy1 - wallTopMinY > 2.0) {
                    AiBoundaryElement2d topWall;
                    topWall.id = QStringLiteral("sec_top_%1").arg(p.id);
                    topWall.kind = QStringLiteral("rect");
                    topWall.layer = QStringLiteral("IR_Мех_Контуры");
                    topWall.hatchPattern = QStringLiteral("ANSI31");
                    topWall.hatchLayer = QStringLiteral("IR_Мех_Штриховка");
                    topWall.boundsMm = AiRectMm{sx0, wallTopMinY, sx1, sy1};
                    topWall.meta = QJsonObject{{QStringLiteral("lineweight_mm"), 0.50}};
                    sceneOut.boundaries.append(topWall);
                }
                if (wallBotMaxY - sy0 > 2.0) {
                    AiBoundaryElement2d botWall;
                    botWall.id = QStringLiteral("sec_bot_%1").arg(p.id);
                    botWall.kind = QStringLiteral("rect");
                    botWall.layer = QStringLiteral("IR_Мех_Контуры");
                    botWall.hatchPattern = QStringLiteral("ANSI31");
                    botWall.hatchLayer = QStringLiteral("IR_Мех_Штриховка");
                    botWall.boundsMm = AiRectMm{sx0, sy0, sx1, wallBotMaxY};
                    botWall.meta = QJsonObject{{QStringLiteral("lineweight_mm"), 0.50}};
                    sceneOut.boundaries.append(botWall);
                }

                // Outer silhouette + circular bore in cross-section
                AiBoundaryElement2d outerBox;
                outerBox.id = QStringLiteral("sec_outer_%1").arg(p.id);
                outerBox.kind = QStringLiteral("rect");
                outerBox.layer = QStringLiteral("IR_Мех_Контуры");
                outerBox.boundsMm = AiRectMm{sx0, sy0, sx1, sy1};
                outerBox.meta = QJsonObject{{QStringLiteral("lineweight_mm"), 0.50}};
                sceneOut.boundaries.append(outerBox);

                addCircleSp(QStringLiteral("side_bore_%1").arg(p.id), partSideCx, p.cy, rBore,
                            QStringLiteral("IR_Мех_Контуры"), QStringLiteral("Continuous"), 0.50, 7, true);
                sideYRaw << wallBotMaxY << wallTopMinY;
            } else if (p.diameterMm > 2.0) {
                // Circular flange / cover / gear / bearing seen facing along axis
                const double rOut = p.diameterMm * 0.5;
                addCircleSp(QStringLiteral("side_od_%1").arg(p.id), partSideCx, p.cy, rOut,
                            QStringLiteral("IR_Мех_Контуры"), QStringLiteral("Continuous"), 0.50, 7, true);
                sideMinX = std::min(sideMinX, partSideCx - rOut);
                sideMaxX = std::max(sideMaxX, partSideCx + rOut);
                sideMinY = std::min(sideMinY, p.cy - rOut);
                sideMaxY = std::max(sideMaxY, p.cy + rOut);
                sideXRaw << (partSideCx - rOut) << (partSideCx + rOut);
                sideYRaw << (p.cy - rOut) << (p.cy + rOut);
            } else {
                // Solid sectioned housing block / bracket (unhatched exterior silhouette in 3D skid Side View)
                AiBoundaryElement2d secBox;
                secBox.id = QStringLiteral("sec_%1").arg(p.id);
                secBox.kind = QStringLiteral("rect");
                secBox.layer = QStringLiteral("IR_Мех_Контуры");
                if (!isSpatial3dAssembly) {
                    secBox.hatchPattern = QStringLiteral("ANSI31");
                    secBox.hatchLayer = QStringLiteral("IR_Мех_Штриховка");
                }
                secBox.boundsMm = AiRectMm{sx0, sy0, sx1, sy1};
                secBox.meta = QJsonObject{{QStringLiteral("lineweight_mm"), 0.50}};
                sceneOut.boundaries.append(secBox);
            }

            if (p.boltCircleMm > 2.0 && !p.facingFront) {
                addCircleSp(QStringLiteral("side_bcd_%1").arg(p.id), partSideCx, p.cy, p.boltCircleMm * 0.5,
                            QStringLiteral("IR_Осевые"), QStringLiteral("CENTER"), 0.18, 1, false);
                const int bCnt = p.boltCount > 0 ? std::min(24, p.boltCount) : 6;
                const double bRad = std::max(1.5, p.boltHoleMm * 0.5);
                for (int bi = 0; bi < bCnt; ++bi) {
                    const double ang = 2.0 * kPi * static_cast<double>(bi) / static_cast<double>(bCnt);
                    addCircleSp(QStringLiteral("side_bolt_%1_%2").arg(p.id).arg(bi),
                                partSideCx + (p.boltCircleMm * 0.5) * std::cos(ang),
                                p.cy + (p.boltCircleMm * 0.5) * std::sin(ang),
                                bRad, QStringLiteral("IR_Мех_Контуры"), QStringLiteral("Continuous"), 0.25, 7, false);
                }
            }
        }

        if (!isSpatial3dAssembly) {
            addCenterlineSp(QStringLiteral("cl_side_h"), sideMinX, mainCy, sideMaxX, mainCy, 5.0 * estScale);
            addCenterlineSp(QStringLiteral("cl_side_v"), sideCenterX, sideMinY, sideCenterX, sideMaxY, 4.5 * estScale);
        } else {
            for (const AiTwinRoute3d &rt : ir.routes3d) {
                const QString kLow = normKey(rt.kind);
                const QString mLow = normKey(rt.medium.isEmpty() ? rt.system : rt.medium);
                const int col = mepColorForKind(kLow, mLow);
                const QString lt = (kLow == QLatin1String("cable_tray") || kLow == QLatin1String("conduit"))
                    ? QStringLiteral("DASHED")
                    : QStringLiteral("Continuous");
                for (int i = 0; i + 1 < rt.waypointsMm.size(); ++i) {
                    emitLineSp(sceneOut,
                               QStringLiteral("side_route3d_%1_%2").arg(rt.id).arg(i),
                               QStringLiteral("IR_Трассы"),
                               sideCenterX + (rt.waypointsMm[i][1] - mainCz), rt.waypointsMm[i][2],
                               sideCenterX + (rt.waypointsMm[i + 1][1] - mainCz), rt.waypointsMm[i + 1][2],
                               col, 0.45, lt);
                }
            }
            for (const AiTwinPort3d &pt : ir.ports) {
                const double r = std::max(18.0, pt.diameterMm > 0.0 ? pt.diameterMm * 0.55 : 22.0);
                addCircleSp(QStringLiteral("side_port_%1").arg(pt.id),
                            sideCenterX + (pt.positionMm[1] - mainCz), pt.positionMm[2], r,
                            QStringLiteral("IR_Трассы"), QStringLiteral("Continuous"), 0.25, 4, false);
            }
        }
    }

    const double globalMaxY = std::max(includeFront ? frontMaxY : -1e12, includeSideSection ? sideMaxY : -1e12);
    const double globalMinY = std::min(includeFront ? frontMinY : 1e12, includeSideSection ? sideMinY : 1e12);

    // 3. Section Cut plane A-A on Front View when both views are shown (legacy coaxial assemblies only)
    if (includeFront && includeSideSection && !isSpatial3dAssembly) {
        AiLayoutSpecialElement2d cutSp;
        cutSp.id = QStringLiteral("section_cut_A");
        cutSp.kind = QStringLiteral("section_cut");
        cutSp.layer = QStringLiteral("IR_Мех_Контуры");
        const double cutTopY = frontMaxY + 2.0 * estScale;
        const double cutBotY = frontMinY - 1.5 * estScale;
        cutSp.boundsMm = AiRectMm{mainCx - 12.0 * estScale, cutBotY - 6.0 * estScale,
                                  mainCx + 12.0 * estScale, cutTopY + 6.0 * estScale};
        cutSp.props = QJsonObject{
            {QStringLiteral("start"), QJsonArray{mainCx, cutBotY}},
            {QStringLiteral("end"), QJsonArray{mainCx, cutTopY}},
            {QStringLiteral("label"), secLetter},
            {QStringLiteral("direction"), isAsme ? QStringLiteral("right") : QStringLiteral("left")},
            {QStringLiteral("text_height_paper_mm"), 3.5}
        };
        sceneOut.specialElements.append(cutSp);
    }

    // 4. Exterior non-overlapping Dimension Chains (only bottom, left, right so top annotation corridor stays 100% open)
    if (includeFront) {
        const QList<double> fx = dedupSortedStations(frontXRaw);
        if (fx.size() >= 2) {
            AiDimensionChain2d dc;
            dc.id = QStringLiteral("dim_front_x_t1");
            dc.orientation = QStringLiteral("horizontal");
            dc.side = QStringLiteral("bottom");
            dc.tier = 1;
            dc.stationsMm = fx;
            dc.layer = QStringLiteral("IR_Размеры");
            sceneOut.dimensionChains.append(dc);

            if (fx.size() >= 3) {
                AiDimensionChain2d dcTot;
                dcTot.id = QStringLiteral("dim_front_x_total");
                dcTot.orientation = QStringLiteral("horizontal");
                dcTot.side = QStringLiteral("bottom");
                dcTot.tier = 2;
                dcTot.stationsMm = {fx.first(), fx.last()};
                dcTot.layer = QStringLiteral("IR_Размеры");
                sceneOut.dimensionChains.append(dcTot);
            }
        }

        const QList<double> fy = dedupSortedStations(frontYRaw);
        if (fy.size() >= 2) {
            AiDimensionChain2d dc;
            dc.id = QStringLiteral("dim_front_y_t1");
            dc.orientation = QStringLiteral("vertical");
            dc.side = QStringLiteral("left");
            dc.tier = 1;
            dc.stationsMm = fy;
            dc.layer = QStringLiteral("IR_Размеры");
            sceneOut.dimensionChains.append(dc);

            if (fy.size() >= 3) {
                AiDimensionChain2d dcTot;
                dcTot.id = QStringLiteral("dim_front_y_total");
                dcTot.orientation = QStringLiteral("vertical");
                dcTot.side = QStringLiteral("left");
                dcTot.tier = 2;
                dcTot.stationsMm = {fy.first(), fy.last()};
                dcTot.layer = QStringLiteral("IR_Размеры");
                sceneOut.dimensionChains.append(dcTot);
            }
        }
    }

    if (includeSideSection) {
        const QList<double> sx = dedupSortedStations(sideXRaw);
        if (sx.size() >= 2) {
            AiDimensionChain2d dc;
            dc.id = QStringLiteral("dim_side_x");
            dc.orientation = QStringLiteral("horizontal");
            dc.side = QStringLiteral("bottom");
            dc.tier = includeFront ? 3 : 1;
            dc.stationsMm = {sx.first(), sx.last()};
            dc.layer = QStringLiteral("IR_Размеры");
            sceneOut.dimensionChains.append(dc);
        }

        const QList<double> sy = dedupSortedStations(sideYRaw);
        if (sy.size() >= 2) {
            AiDimensionChain2d dc;
            dc.id = QStringLiteral("dim_side_y");
            dc.orientation = QStringLiteral("vertical");
            dc.side = includeFront ? QStringLiteral("right") : QStringLiteral("left");
            dc.tier = 1;
            dc.stationsMm = sy;
            dc.layer = QStringLiteral("IR_Размеры");
            sceneOut.dimensionChains.append(dc);
        }
    }

    // 5. ClearanceEnvelopes mapped to active views
    for (const MechClearanceSpec &cs : clearanceSpecs) {
        const bool matchView =
            (cs.view == QLatin1String("both")) ||
            (includeFront && cs.view == QLatin1String("front")) ||
            (!includeFront && includeSideSection && (cs.view == QLatin1String("side") || cs.view == QLatin1String("side_section")));
        if (!matchView) {
            continue;
        }
        AiClearanceEnvelope2d env;
        env.id = cs.id;
        env.ownerId = cs.ownerId;
        env.hostBoundaryId = cs.hostBoundaryId;
        env.kind = cs.kind;
        env.layer = QStringLiteral("IR_Зазоры");
        if (cs.kind == QLatin1String("rect_zone")) {
            env.rectMm = cs.rectMm;
        } else {
            env.pivotMm = cs.pivotMm;
            env.radiusMm = cs.radiusMm;
            env.startAngleDeg = cs.startAngleDeg;
            env.sweepAngleDeg = cs.sweepAngleDeg;
            env.leafAngleDeg = cs.leafAngleDeg;
        }
        sceneOut.clearances.append(env);
    }

    // 6. Position Callout Leaders (monotonically ordered left->right on top rail, zero crossings)
    struct LeaderAnchor
    {
        int pos = 1;
        QString id;
        double tx = 0.0;
        double ty = 0.0;
    };
    QList<LeaderAnchor> anchors;
    for (int i = 0; i < parts.size(); ++i) {
        const MechPart &p = parts.at(i);
        LeaderAnchor a;
        a.pos = p.pos;
        a.id = p.id;
        if (includeFront) {
            const double frac = (parts.size() > 1) ? (-0.25 + 0.50 * (static_cast<double>(i) / static_cast<double>(parts.size() - 1))) : 0.0;
            a.tx = p.cx + p.dx * 0.25 * frac;
            a.ty = p.cy + (p.isShaftLike ? 0.0 : p.dy * 0.30);
        } else {
            const double frac = (parts.size() > 1) ? (-0.25 + 0.50 * (static_cast<double>(i) / static_cast<double>(parts.size() - 1))) : 0.0;
            a.tx = sideCenterX + (p.cz - mainCz) + frac * p.dz * 0.2;
            a.ty = p.cy + (p.isShaftLike ? 0.0 : p.dy * 0.30);
        }
        anchors.append(a);
    }
    std::sort(anchors.begin(), anchors.end(), [](const LeaderAnchor &a, const LeaderAnchor &b) {
        if (std::abs(a.tx - b.tx) > 1e-3) {
            return a.tx < b.tx;
        }
        return a.pos < b.pos;
    });

    const int nCallouts = anchors.size();
    if (nCallouts > 0) {
        const double railY = globalMaxY + 14.0 * estScale;
        const double minPitch = 13.0 * estScale;
        const double spanStart = includeFront ? frontMinX : sideMinX;
        const double spanEnd = includeSideSection ? sideMaxX : frontMaxX;
        const double centerRailX = (spanStart + spanEnd) * 0.5;
        const double reqWidth = static_cast<double>(std::max(1, nCallouts - 1)) * minPitch;
        const double availSpan = std::max(reqWidth, (spanEnd - spanStart) * 0.85);
        const double startShelfX = centerRailX - availSpan * 0.5;
        const double pitch = (nCallouts > 1) ? (availSpan / static_cast<double>(nCallouts - 1)) : 0.0;
        const double shelfLen = 7.5 * estScale;

        for (int i = 0; i < nCallouts; ++i) {
            const LeaderAnchor &la = anchors.at(i);
            const double sx = (nCallouts > 1) ? (startShelfX + pitch * static_cast<double>(i)) : centerRailX;
            AiLayoutSpecialElement2d sp;
            sp.id = QStringLiteral("pos_leader_%1").arg(la.id);
            sp.kind = QStringLiteral("pos_leader");
            sp.layer = QStringLiteral("IR_Выноски");
            sp.boundsMm = AiRectMm{
                std::min(la.tx, sx),
                std::min(la.ty, railY),
                std::max(la.tx, sx + shelfLen),
                railY + 4.5 * estScale
            };
            sp.props = QJsonObject{
                {QStringLiteral("target"), QJsonArray{la.tx, la.ty}},
                {QStringLiteral("shelf"), QJsonArray{sx, railY}},
                {QStringLiteral("pos"), QString::number(la.pos)},
                {QStringLiteral("shelf_dir"), 1.0},
                {QStringLiteral("shelf_length_mm"), shelfLen},
                {QStringLiteral("text_height_paper_mm"), 3.0}
            };
            sceneOut.specialElements.append(sp);
        }
        AiAnnotationDeconflictor::deconflictLeaderShelves(sceneOut.specialElements, 5.5 * estScale);
    }

    // 7. View Title Annotations strictly above callout shelves
    const double titleY = globalMaxY + 26.0 * estScale;
    const QString frontTitle = isRu
        ? QStringLiteral("Главный вид")
        : (isAsme ? QStringLiteral("FRONT VIEW") : QStringLiteral("Front View"));
    const QString sideTitle = isSpatial3dAssembly
        ? (isRu ? QStringLiteral("Вид слева")
                : (isAsme ? QStringLiteral("SIDE VIEW") : QStringLiteral("Side View")))
        : (isRu ? QStringLiteral("Разрез %1").arg(secPair)
                : (isAsme ? QStringLiteral("SECTION %1").arg(secPair) : QStringLiteral("Section %1").arg(secPair)));

    if (includeFront) {
        AiAnnotationItem2d ann;
        ann.id = QStringLiteral("view_title_front");
        ann.text = frontTitle;
        ann.style = QStringLiteral("text");
        ann.layer = QStringLiteral("IR_Аннотации");
        ann.preferredPosMm = AiPoint2dMm{(frontMinX + frontMaxX) * 0.5, titleY};
        ann.textHeightPaperMm = 3.2;
        ann.hasConfinement = false;
        ann.meta = QJsonObject{{QStringLiteral("background_mask"), true}};
        sceneOut.annotations.append(ann);
    }
    if (includeSideSection) {
        double sideTitleX = (sideMinX + sideMaxX) * 0.5;
        if (includeFront) {
            sideTitleX = std::max(sideTitleX, ((frontMinX + frontMaxX) * 0.5) + 34.0 * estScale);
        }
        AiAnnotationItem2d ann;
        ann.id = QStringLiteral("view_title_side");
        ann.text = sideTitle;
        ann.style = QStringLiteral("text");
        ann.layer = QStringLiteral("IR_Аннотации");
        ann.preferredPosMm = AiPoint2dMm{sideTitleX, titleY};
        ann.textHeightPaperMm = 3.2;
        ann.hasConfinement = false;
        ann.meta = QJsonObject{{QStringLiteral("background_mask"), true}};
        sceneOut.annotations.append(ann);
    }

    // 8. Docked BOM Specification Table (top_right)
    if (opts.includeRoomExplication) {
        AiSheetTable2d bom;
        bom.dock = QStringLiteral("top_right");
        if (isRu) {
            bom.title = QStringLiteral("Спецификация");
            bom.headers = {QStringLiteral("Поз."), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Материал")};
        } else if (isAsme) {
            bom.title = QStringLiteral("BILL OF MATERIALS");
            bom.headers = {QStringLiteral("ITEM"), QStringLiteral("DESCRIPTION"), QStringLiteral("QTY"), QStringLiteral("MATERIAL")};
        } else {
            bom.title = QStringLiteral("Parts List");
            bom.headers = {QStringLiteral("Item"), QStringLiteral("Description"), QStringLiteral("Qty"), QStringLiteral("Material")};
        }
        bom.colWidthsMm = {12.0, 58.0, 12.0, 26.0};
        for (const MechPart &p : parts) {
            bom.rows.append(QStringList{
                QString::number(p.pos),
                truncateForCell(p.name, 32),
                QString::number(p.qty),
                truncateForCell(p.material, 13)
            });
        }
        sceneOut.sheetTables.append(bom);
    }

    // 9. Sheet metadata
    AiTwinProjectionOptions effOpts = opts;
    if (effOpts.discipline.trimmed().isEmpty() ||
        effOpts.discipline.trimmed().compare(QLatin1String("AR"), Qt::CaseInsensitive) == 0) {
        effOpts.discipline = isRu ? QStringLiteral("СБ") : QStringLiteral("ASM");
    }
    if (effOpts.sheetName.trimmed().isEmpty()) {
        if (includeFront && !includeSideSection) {
            effOpts.sheetName = frontTitle;
        } else if (!includeFront && includeSideSection) {
            effOpts.sheetName = sideTitle;
        } else {
            effOpts.sheetName = isRu ? QStringLiteral("Лист 1") : QStringLiteral("Sheet 1");
        }
    }
    const QString defaultTitle = (includeFront && includeSideSection)
        ? (isRu ? QStringLiteral("Сборочный чертёж") : (isAsme ? QStringLiteral("ASSEMBLY DRAWING") : QStringLiteral("Assembly Drawing")))
        : (includeFront ? frontTitle : sideTitle);
    populateCommonSheetMeta(ir, effOpts, defaultTitle, sceneOut.sheet);
    Q_UNUSED(globalMinY);
    return AiLayout2dEngine::compose(sceneOut, overrides, errOut);
}

} // namespace mech_detail

QString AiMechAssemblyProjector::domainId() const
{
    return QStringLiteral("mech_assembly_v1");
}

bool AiMechAssemblyProjector::isMechDomain(const QString &domain)
{
    const QString low = domain.trimmed().toLower();
    return low == QLatin1String("mech_assembly_v1") ||
           low == QLatin1String("mechanical_v1") ||
           low == QLatin1String("industrial_v1");
}

bool AiMechAssemblyProjector::hasRichMechanicalFeatures(const AiBuildingIr &ir)
{
    if (ir.nodes.size() >= 2) {
        return true;
    }
    if (!ir.domainDataExtra.value(QStringLiteral("clearances")).toArray().isEmpty()) {
        return true;
    }
    static const char *const kRichKeys[] = {
        "dx_mm", "dy_mm", "dz_mm", "diameter_mm", "bore_diameter_mm", "depth_mm",
        "length_mm", "thickness_mm", "wall_thickness_mm", "bolt_circle_diameter_mm",
        "bolt_count", "clearance_rect_mm", "service_clearance_mm", "swing_radius_mm",
        "mass_kg", "pos", "material"
    };
    for (const QJsonValue &nv : ir.nodes) {
        const QJsonObject node = nv.toObject();
        const QJsonObject props = node.value(QStringLiteral("props")).toObject();
        for (const char *rk : kRichKeys) {
            const QString k = QLatin1String(rk);
            if (node.contains(k) || props.contains(k)) {
                return true;
            }
        }
    }
    return false;
}

bool AiMechAssemblyProjector::project(const AiBuildingIr &ir,
                                      const AiTwinProjectionOptions &opts,
                                      AiLayout2dScene &sceneOut,
                                      const AiSheetOverrides *overrides,
                                      QString *errOut) const
{
    if (opts.failOnValidationErrors) {
        const AiIrValidationReport val = ir.validate();
        if (!val.ok) {
            QStringList msgs;
            for (int i = 0; i < std::min<int>(val.errors.size(), 3); ++i) {
                msgs.append(val.errors.at(i).message);
            }
            if (errOut) {
                *errOut = QStringLiteral("Модель mech_assembly_v1 содержит ошибки валидации (%1): %2")
                              .arg(val.errors.size())
                              .arg(msgs.join(QStringLiteral("; ")));
            }
            return false;
        }
    }

    const QString vk = opts.viewKind.trimmed().isEmpty()
        ? QStringLiteral("assembly")
        : opts.viewKind.trimmed().toLower();
    if (vk == QLatin1String("plan") || vk == QLatin1String("assembly")) {
        return mech_detail::buildMechScene(ir, opts, true, true, sceneOut, overrides, errOut);
    }
    if (vk == QLatin1String("front")) {
        return mech_detail::buildMechScene(ir, opts, true, false, sceneOut, overrides, errOut);
    }
    if (vk == QLatin1String("side") || vk == QLatin1String("section") || vk == QLatin1String("side_section")) {
        return mech_detail::buildMechScene(ir, opts, false, true, sceneOut, overrides, errOut);
    }

    if (errOut) {
        *errOut = QStringLiteral("Неподдерживаемый тип проекции '%1' для mech_assembly_v1 (ожидается 'assembly', 'plan', 'front' или 'side_section').")
                      .arg(opts.viewKind);
    }
    return false;
}

bool AiMechAssemblyProjector::projectFrontView(const AiBuildingIr &ir,
                                               const AiTwinProjectionOptions &opts,
                                               AiLayout2dScene &sceneOut,
                                               const AiSheetOverrides *overrides,
                                               QString *errOut)
{
    AiTwinProjectionOptions eff = opts;
    eff.viewKind = QStringLiteral("front");
    return AiMechAssemblyProjector().project(ir, eff, sceneOut, overrides, errOut);
}

bool AiMechAssemblyProjector::projectSideSectionView(const AiBuildingIr &ir,
                                                     const AiTwinProjectionOptions &opts,
                                                     AiLayout2dScene &sceneOut,
                                                     const AiSheetOverrides *overrides,
                                                     QString *errOut)
{
    AiTwinProjectionOptions eff = opts;
    eff.viewKind = QStringLiteral("side_section");
    return AiMechAssemblyProjector().project(ir, eff, sceneOut, overrides, errOut);
}

bool AiMechAssemblyProjector::projectAssemblyDrawing(const AiBuildingIr &ir,
                                                     const AiTwinProjectionOptions &opts,
                                                     AiLayout2dScene &sceneOut,
                                                     const AiSheetOverrides *overrides,
                                                     QString *errOut)
{
    AiTwinProjectionOptions eff = opts;
    eff.viewKind = QStringLiteral("assembly");
    return AiMechAssemblyProjector().project(ir, eff, sceneOut, overrides, errOut);
}
