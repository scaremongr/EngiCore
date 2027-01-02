#include "twin/AiLayout2dEngine.h"

#include <QHash>
#include <QPair>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kGeomEps = 1e-6;

double degToRad(double deg)
{
    return deg * (kPi / 180.0);
}

double wrapAngle0To2Pi(double rad)
{
    const double twoPi = 2.0 * kPi;
    double a = std::fmod(rad, twoPi);
    if (a < 0.0) {
        a += twoPi;
    }
    return a;
}

double pointDist(const AiPoint2dMm &a, const AiPoint2dMm &b)
{
    return std::hypot(b.xMm - a.xMm, b.yMm - a.yMm);
}

double distPointToSegment(const AiPoint2dMm &p, const AiPoint2dMm &a, const AiPoint2dMm &b)
{
    const double dx = b.xMm - a.xMm;
    const double dy = b.yMm - a.yMm;
    const double len2 = dx * dx + dy * dy;
    if (len2 <= kGeomEps) {
        return pointDist(p, a);
    }
    double t = ((p.xMm - a.xMm) * dx + (p.yMm - a.yMm) * dy) / len2;
    t = std::max(0.0, std::min(1.0, t));
    const AiPoint2dMm proj{a.xMm + dx * t, a.yMm + dy * t};
    return pointDist(p, proj);
}

void includePoint(AiRectMm &box, const AiPoint2dMm &pt, bool &initialized)
{
    if (!initialized) {
        box = AiRectMm{pt.xMm, pt.yMm, pt.xMm, pt.yMm};
        initialized = true;
    } else {
        box.minX = std::min(box.minX, pt.xMm);
        box.minY = std::min(box.minY, pt.yMm);
        box.maxX = std::max(box.maxX, pt.xMm);
        box.maxY = std::max(box.maxY, pt.yMm);
    }
}

void includeRect(AiRectMm &box, const AiRectMm &r, bool &initialized)
{
    if (!r.isValid()) {
        return;
    }
    if (!initialized) {
        box = r;
        initialized = true;
    } else {
        box.minX = std::min(box.minX, r.minX);
        box.minY = std::min(box.minY, r.minY);
        box.maxX = std::max(box.maxX, r.maxX);
        box.maxY = std::max(box.maxY, r.maxY);
    }
}

AiRectMm polygonBounds(const QList<AiPoint2dMm> &poly)
{
    AiRectMm box{};
    bool init = false;
    for (const AiPoint2dMm &p : poly) {
        includePoint(box, p, init);
    }
    return init ? box : AiRectMm{};
}

double rectOverlapArea(const AiRectMm &a, const AiRectMm &b)
{
    const double ox = std::min(a.maxX, b.maxX) - std::max(a.minX, b.minX);
    const double oy = std::min(a.maxY, b.maxY) - std::max(a.minY, b.minY);
    if (ox <= 0.0 || oy <= 0.0) {
        return 0.0;
    }
    return ox * oy;
}

AiRectMm rectIntersection(const AiRectMm &a, const AiRectMm &b)
{
    return AiRectMm{
        std::max(a.minX, b.minX),
        std::max(a.minY, b.minY),
        std::min(a.maxX, b.maxX),
        std::min(a.maxY, b.maxY)
    };
}

AiRectMm inflateRect(const AiRectMm &r, double pad)
{
    return AiRectMm{r.minX - pad, r.minY - pad, r.maxX + pad, r.maxY + pad};
}

bool pointInPolygon(const AiPoint2dMm &pt, const QList<AiPoint2dMm> &poly)
{
    const int n = poly.size();
    if (n < 3) {
        return false;
    }
    bool inside = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        const AiPoint2dMm &a = poly.at(i);
        const AiPoint2dMm &b = poly.at(j);
        const bool intersect = ((a.yMm > pt.yMm) != (b.yMm > pt.yMm)) &&
                               (pt.xMm < (b.xMm - a.xMm) * (pt.yMm - a.yMm) / ((b.yMm - a.yMm) + 1e-12) + a.xMm);
        if (intersect) {
            inside = !inside;
        }
    }
    return inside;
}

bool pointInArcSectorInterior(const AiPoint2dMm &pt,
                              const AiClearanceEnvelope2d &env,
                              double minPenetrationMm,
                              double angleMarginRad)
{
    if (env.kind != QLatin1String("arc_sweep") || env.radiusMm <= 1.0 || std::abs(env.sweepAngleDeg) <= 1.0) {
        return false;
    }
    const double dx = pt.xMm - env.pivotMm.xMm;
    const double dy = pt.yMm - env.pivotMm.yMm;
    const double dist = std::hypot(dx, dy);
    const double rMin = (env.radiusMm >= 300.0)
        ? std::max(30.0, env.radiusMm * 0.16)
        : std::max(2.0, env.radiusMm * 0.16);
    const double rMax = env.radiusMm - minPenetrationMm;
    if (rMax <= rMin || dist < rMin || dist > rMax) {
        return false;
    }

    const double ptAng = std::atan2(dy, dx);
    const double a0 = degToRad(env.startAngleDeg);
    const double sweepAbs = degToRad(std::abs(env.sweepAngleDeg));
    const double rel = (env.sweepAngleDeg >= 0.0)
        ? wrapAngle0To2Pi(ptAng - a0)
        : wrapAngle0To2Pi(a0 - ptAng);
    const double effMargin = std::min(angleMarginRad, sweepAbs * 0.25);
    return rel >= effMargin && rel <= (sweepAbs - effMargin);
}

QList<AiPoint2dMm> sampleArcSectorInteriorPoints(const AiClearanceEnvelope2d &env)
{
    QList<AiPoint2dMm> pts;
    if (env.kind != QLatin1String("arc_sweep") || env.radiusMm <= 1.0 || std::abs(env.sweepAngleDeg) <= 1.0) {
        return pts;
    }
    const double a0 = degToRad(env.startAngleDeg);
    const double sw = degToRad(env.sweepAngleDeg);
    const double margin = std::min(0.14, std::abs(sw) * 0.20);
    const double rFactors[] = {0.35, 0.55, 0.75, 0.90};
    constexpr int kAngSteps = 7;
    for (double rf : rFactors) {
        const double r = env.radiusMm * rf;
        for (int ai = 0; ai < kAngSteps; ++ai) {
            const double frac = static_cast<double>(ai) / static_cast<double>(kAngSteps - 1);
            const double ang = (sw >= 0.0)
                ? (a0 + margin + (sw - 2.0 * margin) * frac)
                : (a0 - margin + (sw + 2.0 * margin) * frac);
            pts.append(AiPoint2dMm{
                env.pivotMm.xMm + r * std::cos(ang),
                env.pivotMm.yMm + r * std::sin(ang)
            });
        }
    }
    return pts;
}

double computeSegmentEndAdjustment(const AiPoint2dMm &endpoint,
                                   const AiBoundaryElement2d &self,
                                   int selfIdx,
                                   const QList<AiBoundaryElement2d> &all)
{
    const double selfLen = pointDist(self.startMm, self.endMm);
    if (selfLen < 1.0) {
        return 0.0;
    }
    const double sux = (self.endMm.xMm - self.startMm.xMm) / selfLen;
    const double suy = (self.endMm.yMm - self.startMm.yMm) / selfLen;

    double maxExtend = 0.0;
    double maxRetract = 0.0;

    for (int j = 0; j < all.size(); ++j) {
        if (j == selfIdx) {
            continue;
        }
        const AiBoundaryElement2d &other = all.at(j);
        if (other.kind != QLatin1String("segment")) {
            continue;
        }
        const double oLen = pointDist(other.startMm, other.endMm);
        if (oLen < 1.0) {
            continue;
        }
        const double oux = (other.endMm.xMm - other.startMm.xMm) / oLen;
        const double ouy = (other.endMm.yMm - other.startMm.yMm) / oLen;
        if (std::abs(sux * oux + suy * ouy) >= 0.35) {
            continue;
        }

        const double dStart = pointDist(endpoint, other.startMm);
        const double dEnd = pointDist(endpoint, other.endMm);
        const bool hitsEndpoint = (dStart <= other.thicknessMm * 0.6 || dEnd <= other.thicknessMm * 0.6);

        if (hitsEndpoint) {
            if (self.thicknessMm > other.thicknessMm + 1.0 ||
                (std::abs(self.thicknessMm - other.thicknessMm) <= 1.0 && selfIdx < j)) {
                maxExtend = std::max(maxExtend, other.thicknessMm * 0.5);
            } else {
                maxRetract = std::max(maxRetract, other.thicknessMm * 0.5);
            }
        } else {
            const double dSeg = distPointToSegment(endpoint, other.startMm, other.endMm);
            if (dSeg <= other.thicknessMm * 0.6) {
                maxRetract = std::max(maxRetract, other.thicknessMm * 0.5);
            }
        }
    }

    if (maxRetract > 0.0) {
        return -maxRetract;
    }
    return maxExtend;
}

QString formatScaleText(double denom)
{
    if (denom >= 1.0) {
        return QStringLiteral("1:%1").arg(qRound(denom));
    }
    const double inv = std::max(1.0, std::round(1.0 / std::max(1e-6, denom)));
    return QStringLiteral("%1:1").arg(qRound(inv));
}

struct PaperFormatDef
{
    const char *name;
    double shortMm;
    double longMm;
};

constexpr PaperFormatDef kGostFormats[] = {
    {"A4", 210.0, 297.0},
    {"A3", 297.0, 420.0},
    {"A2", 420.0, 594.0},
    {"A1", 594.0, 841.0},
    {"A0", 841.0, 1189.0},
    {"ANSI_A", 215.9, 279.4},
    {"ANSI_B", 279.4, 431.8},
    {"ANSI_C", 431.8, 558.8},
    {"ANSI_D", 558.8, 863.6},
    {"ANSI_E", 863.6, 1117.6}
};

constexpr double kStandardScales[] = {
    1.0, 2.0, 5.0, 10.0, 20.0, 25.0, 50.0, 100.0, 200.0, 400.0, 500.0, 1000.0, 2000.0
};

void resolveFormatDimensions(const QString &formatName,
                             bool landscape,
                             QString &resolvedOut,
                             double &widthMmOut,
                             double &heightMmOut)
{
    QString key = formatName.trimmed().toUpper();
    key.replace(QChar(0x0410), QLatin1Char('A')); // Cyrillic А -> Latin A
    key.replace(QLatin1Char('-'), QLatin1Char('_'));
    key.replace(QLatin1Char(' '), QLatin1Char('_'));
    for (const PaperFormatDef &f : kGostFormats) {
        if (key == QLatin1String(f.name)) {
            resolvedOut = QLatin1String(f.name);
            widthMmOut = landscape ? f.longMm : f.shortMm;
            heightMmOut = landscape ? f.shortMm : f.longMm;
            return;
        }
    }
    resolvedOut = QStringLiteral("A3");
    widthMmOut = landscape ? 420.0 : 297.0;
    heightMmOut = landscape ? 297.0 : 420.0;
}

void computeSheetZones(double paperW,
                       double paperH,
                       int titleForm,
                       double dockedTableW,
                       double &stampX,
                       double &stampY,
                       double &stampW,
                       double &stampH,
                       AiRectMm &viewportRect)
{
    const double leftM = 20.0;
    const double rightM = 5.0;
    const double topM = 5.0;
    const double botM = 5.0;

    stampW = 185.0;
    stampH = (titleForm == 5) ? 40.0 : ((titleForm == 6) ? 15.0 : 55.0); // GOST R 21.101, forms 3 to 6
    stampX = paperW - rightM - stampW;
    stampY = botM;

    const double workLeft = leftM + 3.0;
    double workRight = paperW - rightM - 3.0;
    if (dockedTableW > 1.0) {
        workRight = std::max(workLeft + 60.0, (paperW - rightM - dockedTableW) - 5.0);
    }
    const double workTop = paperH - topM - 3.0;
    const double workBot = (workRight <= stampX - 2.0)
        ? (botM + 4.0)
        : (botM + stampH + 4.0);

    viewportRect = AiRectMm{
        workLeft,
        workBot,
        std::max(workLeft + 40.0, workRight),
        std::max(workBot + 40.0, workTop)
    };
}

double pickStandardScale(double modelW, double modelH, double vpW, double vpH)
{
    const double needed = std::max(modelW / std::max(1.0, vpW), modelH / std::max(1.0, vpH));
    if (needed <= 1e-6) {
        return 100.0;
    }
    for (double s : kStandardScales) {
        if (s >= needed * 1.03) {
            return s;
        }
    }
    return std::ceil((needed * 1.03) / 100.0) * 100.0;
}

double estimateAnnotationWidthMm(const AiAnnotationItem2d &ann, double scaleDenom)
{
    if (ann.estimatedWidthMm > 1.0) {
        return ann.estimatedWidthMm;
    }
    const double hMm = std::max(1.8, ann.textHeightPaperMm) * scaleDenom;
    if (ann.style == QLatin1String("room_tag")) {
        const QString nameStr = ann.meta.value(QStringLiteral("name")).toString(ann.text);
        const double nameW = std::max(11.0 * scaleDenom, static_cast<double>(nameStr.size()) * hMm * 0.68);
        return std::max(nameW, 13.0 * scaleDenom);
    }
    const QStringList lines = ann.text.split(QLatin1Char('\n'));
    qsizetype maxChars = 1;
    for (const QString &l : lines) {
        maxChars = std::max(maxChars, l.trimmed().size());
    }
    return std::max(4.0 * scaleDenom, static_cast<double>(maxChars) * hMm * 0.72);
}

double estimateAnnotationHeightMm(const AiAnnotationItem2d &ann, double scaleDenom)
{
    if (ann.estimatedHeightMm > 1.0) {
        return ann.estimatedHeightMm;
    }
    const double hMm = std::max(1.8, ann.textHeightPaperMm) * scaleDenom;
    if (ann.style == QLatin1String("room_tag")) {
        // SPDS_ROOM_TAG block spans roughly Y=[-10..+8] mm on paper
        return 18.0 * scaleDenom;
    }
    const int lineCount = std::max(1, static_cast<int>(ann.text.split(QLatin1Char('\n')).size()));
    return std::max(3.5 * scaleDenom, static_cast<double>(lineCount) * hMm * 1.35);
}

AiRectMm annotationBoxAt(const AiPoint2dMm &center, double wMm, double hMm, const QString &style)
{
    if (style == QLatin1String("room_tag")) {
        // Circle at +3.5, underline at -9.2 relative to insert point
        return AiRectMm{
            center.xMm - wMm * 0.5,
            center.yMm - hMm * 0.58,
            center.xMm + wMm * 0.5,
            center.yMm + hMm * 0.45
        };
    }
    return AiRectMm{
        center.xMm - wMm * 0.5,
        center.yMm - hMm * 0.5,
        center.xMm + wMm * 0.5,
        center.yMm + hMm * 0.5
    };
}

void resolveSpecialSymbolOverlaps(AiLayout2dScene &scene, double scaleDenom)
{
    const double effScale = std::max(1.0, scaleDenom);
    QList<AiRectMm> fixedObstacles;
    for (const AiBoundaryElement2d &b : scene.boundaries) {
        for (const QList<AiPoint2dMm> &poly : b.resolvedPolygonsMm) {
            const AiRectMm r = polygonBounds(poly);
            if (r.isValid()) fixedObstacles.append(inflateRect(r, 0.8 * effScale));
        }
    }
    for (const AiDimensionChain2d &dc : scene.dimensionChains) {
        if (dc.stationsMm.size() < 2) continue;
        const double s0 = dc.stationsMm.first();
        const double s1 = dc.stationsMm.last();
        const double halfBand = 2.5 * effScale;
        if (dc.orientation == QLatin1String("horizontal")) {
            fixedObstacles.append(AiRectMm{s0, dc.resolvedOffsetCoordMm - halfBand, s1, dc.resolvedOffsetCoordMm + halfBand});
        } else {
            fixedObstacles.append(AiRectMm{dc.resolvedOffsetCoordMm - halfBand, s0, dc.resolvedOffsetCoordMm + halfBand, s1});
        }
    }
    for (const AiLayoutSpecialElement2d &sp : scene.specialElements) {
        if (sp.kind != QLatin1String("symbol") && sp.boundsMm.isValid()) {
            fixedObstacles.append(sp.boundsMm);
        }
    }

    const double pad = 0.8 * effScale;
    QList<AiRectMm> placedSymbolBoxes;
    for (AiLayoutSpecialElement2d &sp : scene.specialElements) {
        if (sp.kind != QLatin1String("symbol") || !sp.boundsMm.isValid()) continue;
        // Hosted architectural openings (e.g. facade/section windows and doors) are anchored
        // directly to their wall geometry and must never be pushed outside the building envelope.
        if (sp.props.value(QStringLiteral("fixed_position")).toBool(false)) continue;
        const AiRectMm origBox = sp.boundsMm;
        const AiPoint2dMm origCenter{(origBox.minX + origBox.maxX) * 0.5, (origBox.minY + origBox.maxY) * 0.5};
        AiPoint2dMm basePos = origCenter;
        const QJsonArray posArr = sp.props.value(QStringLiteral("pos")).toArray();
        if (posArr.size() >= 2) {
            basePos = AiPoint2dMm{posArr.at(0).toDouble(), posArr.at(1).toDouble()};
        }
        const double dx0 = basePos.xMm - origCenter.xMm;
        const double dy0 = basePos.yMm - origCenter.yMm;
        const double wMm = origBox.widthMm();
        const double hMm = origBox.depthMm();

        auto boxFor = [&](const AiPoint2dMm &pos) {
            return AiRectMm{pos.xMm - dx0 + origBox.minX - origCenter.xMm,
                            pos.yMm - dy0 + origBox.minY - origCenter.yMm,
                            pos.xMm - dx0 + origBox.maxX - origCenter.xMm,
                            pos.yMm - dy0 + origBox.maxY - origCenter.yMm};
        };
        auto penaltyFor = [&](const AiPoint2dMm &pos) {
            const AiRectMm box = boxFor(pos);
            double fixedArea = 0.0;
            for (const AiRectMm &obs : fixedObstacles) fixedArea += rectOverlapArea(box, obs);
            double symbolArea = 0.0;
            for (const AiRectMm &pb : placedSymbolBoxes) symbolArea += rectOverlapArea(box, inflateRect(pb, pad));
            return fixedArea * 1.0e9 + symbolArea * 2.0e9 + pointDist(pos, basePos) * 0.001;
        };

        AiPoint2dMm bestPos = basePos;
        double bestPenalty = penaltyFor(basePos);
        if (bestPenalty > 1e-3) {
            const double baseStep = std::max(1.6 * effScale, std::max(wMm, hMm) * 0.45);
            const int dirCount = 16;
            double dirs[16][2];
            for (int d = 0; d < dirCount; ++d) {
                const double ang = (2.0 * 3.14159265358979323846 * d) / dirCount;
                dirs[d][0] = std::cos(ang);
                dirs[d][1] = std::sin(ang);
            }
            for (int ring = 1; ring <= 64; ++ring) {
                const double rDist = baseStep * static_cast<double>(ring);
                for (int d = 0; d < dirCount; ++d) {
                    const AiPoint2dMm cand{basePos.xMm + dirs[d][0] * rDist, basePos.yMm + dirs[d][1] * rDist};
                    const AiRectMm candBox = boxFor(cand);
                    bool hits = false;
                    for (const AiRectMm &obs : fixedObstacles) {
                        if (rectOverlapArea(candBox, obs) > 0.01) { hits = true; break; }
                    }
                    if (!hits) {
                        for (const AiRectMm &pb : placedSymbolBoxes) {
                            if (rectOverlapArea(candBox, inflateRect(pb, pad)) > 0.01) { hits = true; break; }
                        }
                    }
                    if (!hits) {
                        const double pen = penaltyFor(cand);
                        if (pen + 1e-6 < bestPenalty) {
                            bestPenalty = pen;
                            bestPos = cand;
                        }
                    }
                }
            }
        }
        if (pointDist(bestPos, basePos) > 0.5) {
            const double dx = bestPos.xMm - basePos.xMm;
            const double dy = bestPos.yMm - basePos.yMm;
            if (!sp.props.contains(QStringLiteral("leader_from"))) {
                sp.props.insert(QStringLiteral("leader_from"), QJsonArray{basePos.xMm, basePos.yMm});
            }
            sp.props.insert(QStringLiteral("pos"), QJsonArray{bestPos.xMm, bestPos.yMm});
            sp.props.insert(QStringLiteral("auto_repositioned"), true);
            sp.boundsMm = AiRectMm{origBox.minX + dx, origBox.minY + dy, origBox.maxX + dx, origBox.maxY + dy};
        }
        placedSymbolBoxes.append(sp.boundsMm);
    }
    bool init = scene.contentBoundsMm.isValid();
    for (const AiLayoutSpecialElement2d &sp : scene.specialElements) {
        if (sp.boundsMm.isValid()) includeRect(scene.contentBoundsMm, sp.boundsMm, init);
    }
}

} // namespace

QJsonObject AiDatumLine2d::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("coord_mm"), coordMm},
        {QStringLiteral("label"), label.isEmpty() ? id : label}
    };
}

QJsonObject AiDatumLevel2d::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("elevation_mm"), elevationMm}
    };
}

bool AiDatumGrid2d::validate(QString *errOut) const
{
    auto checkAxisList = [&](const QList<AiDatumLine2d> &axes, const QString &axisName) -> bool {
        QSet<QString> seen;
        double prev = -std::numeric_limits<double>::infinity();
        for (int i = 0; i < axes.size(); ++i) {
            const AiDatumLine2d &ax = axes.at(i);
            const QString idTrim = ax.id.trimmed();
            if (idTrim.isEmpty()) {
                if (errOut) {
                    *errOut = QStringLiteral("Сетка %1[%2]: отсутствует идентификатор оси.").arg(axisName).arg(i);
                }
                return false;
            }
            const QString low = idTrim.toLower();
            if (seen.contains(low)) {
                if (errOut) {
                    *errOut = QStringLiteral("Дублирующийся идентификатор оси '%1' в сетке %2.").arg(idTrim, axisName);
                }
                return false;
            }
            seen.insert(low);
            if (!std::isfinite(ax.coordMm)) {
                if (errOut) {
                    *errOut = QStringLiteral("Ось '%1': некорректная координата.").arg(idTrim);
                }
                return false;
            }
            if (i > 0 && ax.coordMm <= prev + 1e-3) {
                if (errOut) {
                    *errOut = QStringLiteral("Координаты осей %1 должны строго возрастать (ось '%2': %3 <= %4).")
                                  .arg(axisName, idTrim)
                                  .arg(ax.coordMm)
                                  .arg(prev);
                }
                return false;
            }
            prev = ax.coordMm;
        }
        return true;
    };

    if (!checkAxisList(xAxes, QStringLiteral("datums.x"))) {
        return false;
    }
    if (!checkAxisList(yAxes, QStringLiteral("datums.y"))) {
        return false;
    }

    QSet<QString> seenLevels;
    double prevElev = -std::numeric_limits<double>::infinity();
    for (int i = 0; i < levels.size(); ++i) {
        const AiDatumLevel2d &lvl = levels.at(i);
        const QString idTrim = lvl.id.trimmed();
        if (idTrim.isEmpty()) {
            if (errOut) {
                *errOut = QStringLiteral("Уровень[%1]: отсутствует идентификатор.").arg(i);
            }
            return false;
        }
        const QString low = idTrim.toLower();
        if (seenLevels.contains(low)) {
            if (errOut) {
                *errOut = QStringLiteral("Дублирующийся уровень '%1'.").arg(idTrim);
            }
            return false;
        }
        seenLevels.insert(low);
        if (i > 0 && lvl.elevationMm <= prevElev + 1e-3) {
            if (errOut) {
                *errOut = QStringLiteral("Отметки уровней должны строго возрастать ('%1').").arg(idTrim);
            }
            return false;
        }
        prevElev = lvl.elevationMm;
    }

    return true;
}

QJsonObject AiDatumGrid2d::toJson() const
{
    QJsonArray xArr, yArr, lvlArr;
    for (const AiDatumLine2d &x : xAxes) {
        xArr.append(x.toJson());
    }
    for (const AiDatumLine2d &y : yAxes) {
        yArr.append(y.toJson());
    }
    for (const AiDatumLevel2d &l : levels) {
        lvlArr.append(l.toJson());
    }
    return QJsonObject{
        {QStringLiteral("x_axes"), xArr},
        {QStringLiteral("y_axes"), yArr},
        {QStringLiteral("levels"), lvlArr},
        {QStringLiteral("layer"), layer},
        {QStringLiteral("show_bubbles"), showBubbles},
        {QStringLiteral("bubbles_both_sides"), bubblesBothSides},
        {QStringLiteral("bubble_radius_paper_mm"), bubbleRadiusPaperMm}
    };
}

QJsonObject AiBoundaryCutout2d::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("offset_mm"), offsetMm},
        {QStringLiteral("width_mm"), widthMm},
        {QStringLiteral("mark"), mark},
        {QStringLiteral("swing"), swing}
    };
    if (!meta.isEmpty()) {
        obj.insert(QStringLiteral("meta"), meta);
    }
    return obj;
}

QJsonObject AiBoundaryElement2d::toJson() const
{
    QJsonArray cutoutsArr;
    for (const AiBoundaryCutout2d &c : cutouts) {
        cutoutsArr.append(c.toJson());
    }
    QJsonArray polysArr;
    for (const QList<AiPoint2dMm> &poly : resolvedPolygonsMm) {
        QJsonArray pts;
        for (const AiPoint2dMm &p : poly) {
            pts.append(QJsonArray{p.xMm, p.yMm});
        }
        polysArr.append(pts);
    }
    QJsonArray vertsArr;
    for (const AiPoint2dMm &v : verticesMm) {
        vertsArr.append(QJsonArray{v.xMm, v.yMm});
    }

    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("layer"), layer},
        {QStringLiteral("thickness_mm"), thicknessMm},
        {QStringLiteral("hatch_pattern"), hatchPattern},
        {QStringLiteral("hatch_layer"), hatchLayer},
        {QStringLiteral("solid_fill"), solidFill},
        {QStringLiteral("start_mm"), QJsonArray{startMm.xMm, startMm.yMm}},
        {QStringLiteral("end_mm"), QJsonArray{endMm.xMm, endMm.yMm}},
        {QStringLiteral("bounds_mm"), boundsMm.toJsonArray()},
        {QStringLiteral("vertices_mm"), vertsArr},
        {QStringLiteral("cutouts"), cutoutsArr},
        {QStringLiteral("resolved_polygons_mm"), polysArr}
    };
    if (!meta.isEmpty()) {
        obj.insert(QStringLiteral("meta"), meta);
    }
    return obj;
}

AiRectMm AiClearanceEnvelope2d::boundingBoxMm() const
{
    if (kind == QLatin1String("rect_zone")) {
        return rectMm;
    }
    if (radiusMm <= 0.0) {
        return AiRectMm{};
    }
    AiRectMm box{pivotMm.xMm, pivotMm.yMm, pivotMm.xMm, pivotMm.yMm};
    bool init = true;
    const int steps = 16;
    const double a0 = degToRad(startAngleDeg);
    const double sw = degToRad(sweepAngleDeg);
    for (int i = 0; i <= steps; ++i) {
        const double ang = a0 + sw * (static_cast<double>(i) / static_cast<double>(steps));
        includePoint(box, AiPoint2dMm{
            pivotMm.xMm + radiusMm * std::cos(ang),
            pivotMm.yMm + radiusMm * std::sin(ang)
        }, init);
    }
    return box;
}

QJsonObject AiClearanceEnvelope2d::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("owner_id"), ownerId},
        {QStringLiteral("host_boundary_id"), hostBoundaryId},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("layer"), layer},
        {QStringLiteral("pivot_mm"), QJsonArray{pivotMm.xMm, pivotMm.yMm}},
        {QStringLiteral("radius_mm"), radiusMm},
        {QStringLiteral("start_angle_deg"), startAngleDeg},
        {QStringLiteral("sweep_angle_deg"), sweepAngleDeg},
        {QStringLiteral("leaf_angle_deg"), leafAngleDeg},
        {QStringLiteral("rect_mm"), rectMm.toJsonArray()}
    };
    if (!meta.isEmpty()) {
        obj.insert(QStringLiteral("meta"), meta);
    }
    return obj;
}

QJsonObject AiClearanceClash2d::toJson() const
{
    return QJsonObject{
        {QStringLiteral("envelope_a_id"), envelopeAId},
        {QStringLiteral("target_b_id"), targetBId},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("message"), message},
        {QStringLiteral("intersection_mm"), intersectionMm.toJsonArray()}
    };
}

QJsonObject AiDimensionChain2d::toJson() const
{
    QJsonArray stArr;
    for (double s : stationsMm) {
        stArr.append(s);
    }
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("orientation"), orientation},
        {QStringLiteral("side"), side},
        {QStringLiteral("tier"), tier},
        {QStringLiteral("stations_mm"), stArr},
        {QStringLiteral("layer"), layer},
        {QStringLiteral("resolved_offset_coord_mm"), resolvedOffsetCoordMm},
        {QStringLiteral("anchor_coord_mm"), anchorCoordMm}
    };
}

QJsonObject AiAnnotationItem2d::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("text"), text},
        {QStringLiteral("style"), style},
        {QStringLiteral("layer"), layer},
        {QStringLiteral("preferred_pos_mm"), QJsonArray{preferredPosMm.xMm, preferredPosMm.yMm}},
        {QStringLiteral("placed_pos_mm"), QJsonArray{placedPosMm.xMm, placedPosMm.yMm}},
        {QStringLiteral("text_height_paper_mm"), textHeightPaperMm},
        {QStringLiteral("use_leader_if_moved"), useLeaderIfMoved},
        {QStringLiteral("moved"), moved},
        {QStringLiteral("collision_free"), collisionFree},
        {QStringLiteral("estimated_width_mm"), estimatedWidthMm},
        {QStringLiteral("estimated_height_mm"), estimatedHeightMm},
        {QStringLiteral("hidden"), hidden}
    };
    if (hasConfinement && confinementBoundsMm.isValid()) {
        const AiRectMm &c = confinementBoundsMm;
        obj.insert(QStringLiteral("confinement_mm"), QJsonArray{c.minX, c.minY, c.maxX, c.maxY});
    }
    if (!meta.isEmpty()) {
        obj.insert(QStringLiteral("meta"), meta);
    }
    return obj;
}

QJsonObject AiLayoutSpecialElement2d::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("layer"), layer},
        {QStringLiteral("bounds_mm"), boundsMm.toJsonArray()},
        {QStringLiteral("props"), props}
    };
}

double AiSheetTable2d::estimatedWidthPaperMm() const
{
    double w = 0.0;
    for (double cw : colWidthsMm) {
        w += cw;
    }
    if (w > 1.0) {
        return w;
    }
    return std::max(60.0, static_cast<double>(headers.size()) * 25.0);
}

double AiSheetTable2d::estimatedHeightPaperMm() const
{
    const double titlePad = title.trimmed().isEmpty() ? 0.0 : 8.5;
    const double headerH = headers.isEmpty() ? 0.0 : 8.0;
    const double rowsH = static_cast<double>(rows.size()) * 7.5;
    return titlePad + headerH + rowsH;
}

QJsonObject AiSheetTable2d::toJson(const QString &layoutName) const
{
    QJsonArray cwArr;
    for (double cw : colWidthsMm) {
        cwArr.append(cw);
    }
    QJsonArray rowsArr;
    for (const QStringList &r : rows) {
        rowsArr.append(QJsonArray::fromStringList(r));
    }
    return QJsonObject{
        {QStringLiteral("title"), title},
        {QStringLiteral("layout"), layoutName},
        {QStringLiteral("dock"), dock.isEmpty() ? QStringLiteral("top_right") : dock},
        {QStringLiteral("headers"), QJsonArray::fromStringList(headers)},
        {QStringLiteral("col_widths"), cwArr},
        {QStringLiteral("rows"), rowsArr}
    };
}

QJsonObject AiSheetComposition2d::toGostSheetJson() const
{
    QJsonObject obj{
        {QStringLiteral("name"), sheetName.isEmpty() ? QStringLiteral("Лист 1") : sheetName},
        {QStringLiteral("format"), resolvedFormat.isEmpty() ? QStringLiteral("A3") : resolvedFormat},
        {QStringLiteral("landscape"), landscape},
        {QStringLiteral("form"), titleBlockForm},
        {QStringLiteral("scale"), formatScaleText(resolvedScaleDenom)}
    };
    if (!sheetNumber.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("sheet"), sheetNumber);
    }
    if (!sheetCode.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("code"), sheetCode);
    }
    if (!drawingTitle.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("drawing_title"), drawingTitle);
    }
    if (!projectName.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("project_name"), projectName);
    }
    if (!buildingName.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("building_name"), buildingName);
    }
    if (!stage.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("stage"), stage);
    }
    if (!standardsProfile.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("standard_profile"), standardsProfile.trimmed());
    }
    return obj;
}

QJsonObject AiSheetComposition2d::toJson() const
{
    return QJsonObject{
        {QStringLiteral("preferred_format"), preferredFormat},
        {QStringLiteral("resolved_format"), resolvedFormat},
        {QStringLiteral("landscape"), landscape},
        {QStringLiteral("standards_profile"), standardsProfile},
        {QStringLiteral("paper_width_mm"), paperWidthMm},
        {QStringLiteral("paper_height_mm"), paperHeightMm},
        {QStringLiteral("scale"), formatScaleText(resolvedScaleDenom)},
        {QStringLiteral("scale_denom"), resolvedScaleDenom},
        {QStringLiteral("viewport_paper_rect_mm"), viewportPaperRectMm.toJsonArray()},
        {QStringLiteral("view_center_model_mm"), QJsonArray{viewCenterModelMm.xMm, viewCenterModelMm.yMm}},
        {QStringLiteral("title_block_paper_rect_mm"), titleBlockPaperRectMm.toJsonArray()}
    };
}

QJsonObject AiLayout2dScene::toLayoutSceneJson() const
{
    QJsonArray bArr, cArr, dArr, aArr, spArr, tblArr;
    for (const AiBoundaryElement2d &b : boundaries) {
        bArr.append(b.toJson());
    }
    for (const AiClearanceEnvelope2d &c : clearances) {
        cArr.append(c.toJson());
    }
    for (const AiDimensionChain2d &d : dimensionChains) {
        dArr.append(d.toJson());
    }
    for (const AiAnnotationItem2d &a : annotations) {
        if (!a.hidden) {
            aArr.append(a.toJson());
        }
    }
    for (const AiLayoutSpecialElement2d &sp : specialElements) {
        spArr.append(sp.toJson());
    }
    const QString layName = sheet.sheetName.isEmpty() ? QStringLiteral("Лист 1") : sheet.sheetName;
    for (const AiSheetTable2d &t : sheetTables) {
        tblArr.append(t.toJson(layName));
    }

    QJsonObject lsObj{
        {QStringLiteral("scale_denom"), sheet.resolvedScaleDenom},
        {QStringLiteral("sheet_name"), layName},
        {QStringLiteral("datum_grid"), datumGrid.toJson()},
        {QStringLiteral("boundary_elements"), bArr},
        {QStringLiteral("clearance_envelopes"), cArr},
        {QStringLiteral("dimension_chains"), dArr},
        {QStringLiteral("annotations"), aArr},
        {QStringLiteral("special_elements"), spArr},
        {QStringLiteral("tables"), tblArr},
        {QStringLiteral("content_bounds_mm"), contentBoundsMm.toJsonArray()},
        {QStringLiteral("total_bounds_mm"), totalBoundsMm.toJsonArray()}
    };
    if (!sheet.standardsProfile.trimmed().isEmpty()) {
        lsObj.insert(QStringLiteral("standard_profile"), sheet.standardsProfile.trimmed());
    }
    return lsObj;
}

QJsonObject AiLayout2dScene::toDwgBuilderRequestJson(const QString &outputPath,
                                                     bool alsoRenderPreview) const
{
    QJsonObject req{
        {QStringLiteral("scale"), formatScaleText(sheet.resolvedScaleDenom)},
        {QStringLiteral("units"), QStringLiteral("mm")},
        {QStringLiteral("auto_resolve_overlaps"), false},
        {QStringLiteral("also_render_preview"), alsoRenderPreview},
        {QStringLiteral("layout_scene"), toLayoutSceneJson()},
        {QStringLiteral("gost_sheet"), sheet.toGostSheetJson()}
    };
    if (!sheet.standardsProfile.trimmed().isEmpty()) {
        req.insert(QStringLiteral("standard_profile"), sheet.standardsProfile.trimmed());
    }
    if (!outputPath.trimmed().isEmpty()) {
        req.insert(QStringLiteral("output_path"), outputPath.trimmed());
    }
    return req;
}

QJsonObject AiLayout2dScene::buildSummaryJson() const
{
    QJsonArray clashArr;
    for (const AiClearanceClash2d &c : clearanceClashes) {
        clashArr.append(c.toJson());
    }
    return QJsonObject{
        {QStringLiteral("boundaries_count"), boundaries.size()},
        {QStringLiteral("clearances_count"), clearances.size()},
        {QStringLiteral("clearance_clashes_count"), clearanceClashes.size()},
        {QStringLiteral("clearance_clashes"), clashArr},
        {QStringLiteral("dimension_chains_count"), dimensionChains.size()},
        {QStringLiteral("annotations_count"), annotations.size()},
        {QStringLiteral("moved_annotations_count"), movedAnnotationsCount},
        {QStringLiteral("unresolved_annotations_count"), unresolvedAnnotationsCount},
        {QStringLiteral("sheet"), sheet.toJson()},
        {QStringLiteral("content_bounds_mm"), contentBoundsMm.toJsonArray()},
        {QStringLiteral("total_bounds_mm"), totalBoundsMm.toJsonArray()}
    };
}

bool AiLayout2dEngine::validateSceneInputs(const AiLayout2dScene &scene, QString *errOut)
{
    if (scene.datumGrid.isEmpty() &&
        scene.boundaries.isEmpty() &&
        scene.clearances.isEmpty() &&
        scene.annotations.isEmpty() &&
        scene.specialElements.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("Сцена 2D-компоновки пуста: задайте хотя бы сетку осей, контуры или элементы.");
        }
        return false;
    }

    if (!scene.datumGrid.validate(errOut)) {
        return false;
    }

    for (int i = 0; i < scene.boundaries.size(); ++i) {
        const AiBoundaryElement2d &b = scene.boundaries.at(i);
        if (b.kind == QLatin1String("segment")) {
            if (b.thicknessMm <= 0.0 || !std::isfinite(b.thicknessMm)) {
                if (errOut) {
                    *errOut = QStringLiteral("Контур '%1': толщина должна быть > 0.").arg(b.id);
                }
                return false;
            }
            if (pointDist(b.startMm, b.endMm) < 1.0) {
                if (errOut) {
                    *errOut = QStringLiteral("Контур '%1': нулевая длина сегмента.").arg(b.id);
                }
                return false;
            }
        } else if (b.kind == QLatin1String("rect")) {
            if (!b.boundsMm.isValid()) {
                if (errOut) {
                    *errOut = QStringLiteral("Контур '%1': некорректный прямоугольник bounds_mm.").arg(b.id);
                }
                return false;
            }
        } else if (b.kind == QLatin1String("polygon")) {
            if (b.verticesMm.size() < 3) {
                if (errOut) {
                    *errOut = QStringLiteral("Контур '%1': полигон должен содержать минимум 3 вершины.").arg(b.id);
                }
                return false;
            }
        } else {
            if (errOut) {
                *errOut = QStringLiteral("Контур '%1': неизвестный тип '%2'.").arg(b.id, b.kind);
            }
            return false;
        }
    }

    for (int i = 0; i < scene.clearances.size(); ++i) {
        const AiClearanceEnvelope2d &c = scene.clearances.at(i);
        if (c.kind == QLatin1String("arc_sweep")) {
            if (c.radiusMm <= 0.0 || !std::isfinite(c.radiusMm) || std::abs(c.sweepAngleDeg) <= 1.0) {
                if (errOut) {
                    *errOut = QStringLiteral("Зона зазора '%1': радиус должен быть > 0 и угол дуги > 1°.").arg(c.id);
                }
                return false;
            }
        } else if (c.kind == QLatin1String("rect_zone")) {
            if (!c.rectMm.isValid()) {
                if (errOut) {
                    *errOut = QStringLiteral("Зона зазора '%1': некорректный прямоугольник rect_mm.").arg(c.id);
                }
                return false;
            }
        } else {
            if (errOut) {
                *errOut = QStringLiteral("Зона зазора '%1': неизвестный тип '%2'.").arg(c.id, c.kind);
            }
            return false;
        }
    }

    for (const AiDimensionChain2d &dc : scene.dimensionChains) {
        if (dc.stationsMm.size() < 2) {
            if (errOut) {
                *errOut = QStringLiteral("Размерная цепь '%1' должна содержать минимум 2 станции.").arg(dc.id);
            }
            return false;
        }
    }

    return true;
}

void AiLayout2dEngine::resolveBoundaries(QList<AiBoundaryElement2d> &boundaries,
                                         AiRectMm &contentBoundsOut)
{
    bool boundsInit = false;
    contentBoundsOut = AiRectMm{};

    for (int i = 0; i < boundaries.size(); ++i) {
        AiBoundaryElement2d &b = boundaries[i];
        b.resolvedPolygonsMm.clear();

        if (b.kind == QLatin1String("rect")) {
            const QList<AiPoint2dMm> poly{
                {b.boundsMm.minX, b.boundsMm.minY},
                {b.boundsMm.maxX, b.boundsMm.minY},
                {b.boundsMm.maxX, b.boundsMm.maxY},
                {b.boundsMm.minX, b.boundsMm.maxY}
            };
            b.resolvedPolygonsMm.append(poly);
            includeRect(contentBoundsOut, b.boundsMm, boundsInit);
            continue;
        }

        if (b.kind == QLatin1String("polygon")) {
            if (b.verticesMm.size() >= 3) {
                b.resolvedPolygonsMm.append(b.verticesMm);
                includeRect(contentBoundsOut, polygonBounds(b.verticesMm), boundsInit);
            }
            continue;
        }

        // Segment with optional cutouts + L/T corner extension/retraction
        const double len = pointDist(b.startMm, b.endMm);
        if (len < 1.0) {
            continue;
        }
        const double ux = (b.endMm.xMm - b.startMm.xMm) / len;
        const double uy = (b.endMm.yMm - b.startMm.yMm) / len;
        const double nx = -uy;
        const double ny = ux;
        const double halfT = b.thicknessMm * 0.5;

        const double startAdj = computeSegmentEndAdjustment(b.startMm, b, i, boundaries);
        const double endAdj = computeSegmentEndAdjustment(b.endMm, b, i, boundaries);

        QList<QPair<double, double>> cutoutSpans;
        for (const AiBoundaryCutout2d &c : b.cutouts) {
            if (c.widthMm <= 1.0) {
                continue;
            }
            const double t0 = std::max(0.0, c.offsetMm);
            const double t1 = std::min(len, c.offsetMm + c.widthMm);
            if (t1 - t0 >= 50.0) {
                cutoutSpans.append(qMakePair(t0, t1));
            }
        }
        std::sort(cutoutSpans.begin(), cutoutSpans.end(),
                  [](const QPair<double, double> &a, const QPair<double, double> &c) {
                      return a.first < c.first;
                  });

        QList<QPair<double, double>> solidSpans;
        double cursor = -startAdj;
        for (const QPair<double, double> &cs : cutoutSpans) {
            if (cs.first > cursor + 1.0) {
                solidSpans.append(qMakePair(cursor, cs.first));
            }
            cursor = std::max(cursor, cs.second);
        }
        if (len + endAdj > cursor + 1.0) {
            solidSpans.append(qMakePair(cursor, len + endAdj));
        }

        for (const QPair<double, double> &sp : solidSpans) {
            const AiPoint2dMm pA{b.startMm.xMm + ux * sp.first, b.startMm.yMm + uy * sp.first};
            const AiPoint2dMm pB{b.startMm.xMm + ux * sp.second, b.startMm.yMm + uy * sp.second};
            const QList<AiPoint2dMm> poly{
                {pA.xMm + nx * halfT, pA.yMm + ny * halfT},
                {pB.xMm + nx * halfT, pB.yMm + ny * halfT},
                {pB.xMm - nx * halfT, pB.yMm - ny * halfT},
                {pA.xMm - nx * halfT, pA.yMm - ny * halfT}
            };
            b.resolvedPolygonsMm.append(poly);
            includeRect(contentBoundsOut, polygonBounds(poly), boundsInit);
        }
    }
}

QList<AiClearanceClash2d> AiLayout2dEngine::detectClearanceClashes(
    const QList<AiClearanceEnvelope2d> &envelopes,
    const QList<AiBoundaryElement2d> &boundaries,
    double minPenetrationMm)
{
    QList<AiClearanceClash2d> clashes;
    const double pen = std::max(1.5, minPenetrationMm);

    // 1. Pairwise envelope-vs-envelope overlap
    for (int i = 0; i < envelopes.size(); ++i) {
        const AiClearanceEnvelope2d &a = envelopes.at(i);
        const AiRectMm boxA = a.boundingBoxMm();
        if (!boxA.isValid()) {
            continue;
        }
        for (int j = i + 1; j < envelopes.size(); ++j) {
            const AiClearanceEnvelope2d &b = envelopes.at(j);
            if (!a.ownerId.isEmpty() && !b.ownerId.isEmpty() &&
                a.ownerId.compare(b.ownerId, Qt::CaseInsensitive) == 0) {
                continue;
            }
            const AiRectMm boxB = b.boundingBoxMm();
            if (!boxB.isValid()) {
                continue;
            }
            const AiRectMm inter = rectIntersection(boxA, boxB);
            if (!inter.isValid() || inter.widthMm() < pen || inter.depthMm() < pen) {
                continue;
            }

            bool hit = false;
            if (a.kind == QLatin1String("rect_zone") && b.kind == QLatin1String("rect_zone")) {
                hit = true;
            } else if (a.kind == QLatin1String("arc_sweep") && b.kind == QLatin1String("arc_sweep")) {
                const QList<AiPoint2dMm> ptsA = sampleArcSectorInteriorPoints(a);
                for (const AiPoint2dMm &pt : ptsA) {
                    if (pointInArcSectorInterior(pt, b, pen, 0.10)) {
                        hit = true;
                        break;
                    }
                }
                if (!hit) {
                    const QList<AiPoint2dMm> ptsB = sampleArcSectorInteriorPoints(b);
                    for (const AiPoint2dMm &pt : ptsB) {
                        if (pointInArcSectorInterior(pt, a, pen, 0.10)) {
                            hit = true;
                            break;
                        }
                    }
                }
            } else {
                const AiClearanceEnvelope2d &arcEnv = (a.kind == QLatin1String("arc_sweep")) ? a : b;
                const AiClearanceEnvelope2d &rectEnv = (a.kind == QLatin1String("rect_zone")) ? a : b;
                const AiRectMm shrunk = inflateRect(rectEnv.rectMm, -pen * 0.5);
                if (shrunk.isValid()) {
                    for (const AiPoint2dMm &pt : sampleArcSectorInteriorPoints(arcEnv)) {
                        if (pt.xMm >= shrunk.minX && pt.xMm <= shrunk.maxX &&
                            pt.yMm >= shrunk.minY && pt.yMm <= shrunk.maxY) {
                            hit = true;
                            break;
                        }
                    }
                }
            }

            if (hit) {
                clashes.append(AiClearanceClash2d{
                    a.id,
                    b.id,
                    QStringLiteral("envelope_overlap"),
                    QStringLiteral("Пересечение зон зазора '%1' и '%2'.").arg(a.id, b.id),
                    inter
                });
            }
        }
    }

    // 2. Envelope vs solid boundary polygons (excluding own hostBoundaryId)
    for (const AiClearanceEnvelope2d &env : envelopes) {
        const AiRectMm envBox = env.boundingBoxMm();
        if (!envBox.isValid()) {
            continue;
        }
        const QList<AiPoint2dMm> sectorPts = (env.kind == QLatin1String("arc_sweep"))
            ? sampleArcSectorInteriorPoints(env)
            : QList<AiPoint2dMm>();

        for (const AiBoundaryElement2d &b : boundaries) {
            if (!env.hostBoundaryId.isEmpty() &&
                b.id.compare(env.hostBoundaryId, Qt::CaseInsensitive) == 0) {
                continue;
            }
            bool hitBoundary = false;
            AiRectMm hitInter{};

            for (const QList<AiPoint2dMm> &poly : b.resolvedPolygonsMm) {
                if (poly.size() < 3) {
                    continue;
                }
                const AiRectMm pBox = polygonBounds(poly);
                const AiRectMm inter = rectIntersection(envBox, pBox);
                const double minBoxOverlap = std::min(10.0, pen * 0.5);
                if (!inter.isValid() || inter.widthMm() < minBoxOverlap || inter.depthMm() < minBoxOverlap) {
                    continue;
                }

                if (env.kind == QLatin1String("rect_zone")) {
                    if (inter.widthMm() >= pen && inter.depthMm() >= pen) {
                        hitBoundary = true;
                        hitInter = inter;
                        break;
                    }
                    continue;
                }

                // Check sector interior sample points against boundary polygon interior
                for (const AiPoint2dMm &pt : sectorPts) {
                    if (pointInPolygon(pt, poly)) {
                        hitBoundary = true;
                        hitInter = inter;
                        break;
                    }
                }
                if (hitBoundary) {
                    break;
                }

                // Also check polygon edges sampled into sector interior (catches thin walls!)
                const int vc = poly.size();
                for (int vi = 0; vi < vc && !hitBoundary; ++vi) {
                    const AiPoint2dMm &pa = poly.at(vi);
                    const AiPoint2dMm &pb = poly.at((vi + 1) % vc);
                    const double eLen = pointDist(pa, pb);
                    const int steps = std::max(8, std::min(64, static_cast<int>(std::ceil(eLen / 25.0))));
                    for (int si = 1; si < steps; ++si) {
                        const double t = static_cast<double>(si) / static_cast<double>(steps);
                        const AiPoint2dMm sp{pa.xMm + (pb.xMm - pa.xMm) * t, pa.yMm + (pb.yMm - pa.yMm) * t};
                        if (pointInArcSectorInterior(sp, env, pen, 0.12)) {
                            hitBoundary = true;
                            hitInter = inter;
                            break;
                        }
                    }
                }
                if (hitBoundary) {
                    break;
                }
            }

            if (hitBoundary) {
                clashes.append(AiClearanceClash2d{
                    env.id,
                    b.id,
                    QStringLiteral("envelope_vs_boundary"),
                    QStringLiteral("Зона зазора '%1' пересекает твёрдый контур '%2'.").arg(env.id, b.id),
                    hitInter
                });
            }
        }
    }

    return clashes;
}

void AiLayout2dEngine::layoutDimensionChains(QList<AiDimensionChain2d> &chains,
                                             const AiRectMm &contentBoundsMm,
                                             double scaleDenom,
                                             double firstOffsetPaperMm,
                                             double tierStepPaperMm)
{
    if (chains.isEmpty()) {
        return;
    }
    const AiRectMm bounds = contentBoundsMm.isValid()
        ? contentBoundsMm
        : AiRectMm{0.0, 0.0, 10000.0, 6000.0};
    const double effScale = std::max(1.0, scaleDenom);

    QHash<QString, QList<int>> indicesBySide;
    for (int i = 0; i < chains.size(); ++i) {
        AiDimensionChain2d &dc = chains[i];
        QString side = dc.side.trimmed().toLower();
        if (side.isEmpty()) {
            side = (dc.orientation == QLatin1String("vertical"))
                ? QStringLiteral("left")
                : QStringLiteral("bottom");
            dc.side = side;
        }
        if (side == QLatin1String("bottom") || side == QLatin1String("top")) {
            dc.orientation = QStringLiteral("horizontal");
        } else if (side == QLatin1String("left") || side == QLatin1String("right")) {
            dc.orientation = QStringLiteral("vertical");
        }
        std::sort(dc.stationsMm.begin(), dc.stationsMm.end());
        indicesBySide[side].append(i);
    }

    for (auto it = indicesBySide.begin(); it != indicesBySide.end(); ++it) {
        const QString &side = it.key();
        QList<int> &idxs = it.value();
        std::sort(idxs.begin(), idxs.end(), [&](int a, int b) {
            if (chains.at(a).tier != chains.at(b).tier) {
                return chains.at(a).tier < chains.at(b).tier;
            }
            return a < b;
        });

        int prevTier = 0;
        for (int idx : idxs) {
            AiDimensionChain2d &dc = chains[idx];
            const int assignedTier = std::max(dc.tier, prevTier + 1);
            dc.tier = assignedTier;
            prevTier = assignedTier;

            const double distOut = (firstOffsetPaperMm + static_cast<double>(assignedTier - 1) * tierStepPaperMm) * effScale;
            if (side == QLatin1String("bottom")) {
                dc.anchorCoordMm = bounds.minY;
                dc.resolvedOffsetCoordMm = bounds.minY - distOut;
            } else if (side == QLatin1String("top")) {
                dc.anchorCoordMm = bounds.maxY;
                dc.resolvedOffsetCoordMm = bounds.maxY + distOut;
            } else if (side == QLatin1String("left")) {
                dc.anchorCoordMm = bounds.minX;
                dc.resolvedOffsetCoordMm = bounds.minX - distOut;
            } else {
                dc.anchorCoordMm = bounds.maxX;
                dc.resolvedOffsetCoordMm = bounds.maxX + distOut;
            }
        }
    }
}

void AiLayout2dEngine::placeAnnotations(QList<AiAnnotationItem2d> &annotations,
                                        const QList<AiBoundaryElement2d> &boundaries,
                                        const QList<AiClearanceEnvelope2d> &clearances,
                                        const QList<AiDimensionChain2d> &dimChains,
                                        double scaleDenom,
                                        const AiSheetOverrides *overrides,
                                        const QString &sheetLayoutName,
                                        int *movedCountOut,
                                        int *unresolvedCountOut,
                                        const QList<AiLayoutSpecialElement2d> *specialElements)
{
    int movedCount = 0;
    int unresolvedCount = 0;
    const double effScale = std::max(1.0, scaleDenom);

    QList<AiRectMm> hardObstacles;
    for (const AiBoundaryElement2d &b : boundaries) {
        for (const QList<AiPoint2dMm> &poly : b.resolvedPolygonsMm) {
            const AiRectMm r = polygonBounds(poly);
            if (r.isValid()) {
                hardObstacles.append(inflateRect(r, 0.8 * effScale));
            }
        }
    }
    for (const AiDimensionChain2d &dc : dimChains) {
        if (dc.stationsMm.size() < 2) {
            continue;
        }
        const double s0 = dc.stationsMm.first();
        const double s1 = dc.stationsMm.last();
        const double halfBand = 2.5 * effScale;
        if (dc.orientation == QLatin1String("horizontal")) {
            hardObstacles.append(AiRectMm{s0, dc.resolvedOffsetCoordMm - halfBand, s1, dc.resolvedOffsetCoordMm + halfBand});
        } else {
            hardObstacles.append(AiRectMm{dc.resolvedOffsetCoordMm - halfBand, s0, dc.resolvedOffsetCoordMm + halfBand, s1});
        }
    }
    if (specialElements) {
        for (const AiLayoutSpecialElement2d &sp : *specialElements) {
            if (sp.boundsMm.isValid()) {
                hardObstacles.append(inflateRect(sp.boundsMm, 0.4 * effScale));
            }
        }
    }

    QList<AiRectMm> softObstacles;
    for (const AiClearanceEnvelope2d &c : clearances) {
        const AiRectMm r = c.boundingBoxMm();
        if (r.isValid()) {
            softObstacles.append(r);
        }
    }

    QList<AiRectMm> placedLabelBoxes;
    const double pad = 0.8 * effScale;

    for (AiAnnotationItem2d &ann : annotations) {
        ann.hidden = false;
        ann.moved = false;
        ann.collisionFree = true;
        AiPoint2dMm basePt = ann.preferredPosMm;

        if (overrides && !ann.id.trimmed().isEmpty()) {
            const AiSheetAnnotationOverride *ov = overrides->findOverride(ann.id, sheetLayoutName);
            if (!ov && !sheetLayoutName.isEmpty()) {
                ov = overrides->findOverride(ann.id, QString());
            }
            if (ov) {
                if (ov->hidden) {
                    ann.hidden = true;
                    ann.placedPosMm = basePt;
                    continue;
                }
                if (ov->hasLabelOverride) {
                    ann.text = ov->labelOverride;
                }
                basePt.xMm += ov->offsetDxMm;
                basePt.yMm += ov->offsetDyMm;
            }
        }

        const double wMm = estimateAnnotationWidthMm(ann, effScale);
        const double hMm = estimateAnnotationHeightMm(ann, effScale);
        // Persist the estimated bbox so downstream consumers/tests use the same geometry as the placer.
        ann.estimatedWidthMm = wMm;
        ann.estimatedHeightMm = hMm;

        auto hardOverlap = [&](const AiRectMm &box) {
            for (const AiRectMm &obs : hardObstacles) {
                if (rectOverlapArea(box, obs) > 0.01) return true;
            }
            return false;
        };
        auto labelOverlap = [&](const AiRectMm &box) {
            for (const AiRectMm &pb : placedLabelBoxes) {
                if (rectOverlapArea(box, inflateRect(pb, pad)) > 0.01) return true;
            }
            return false;
        };
        auto scoreCandidate = [&](const AiPoint2dMm &cand) {
            const AiRectMm box = annotationBoxAt(cand, wMm, hMm, ann.style);
            double hardArea = 0.0;
            for (const AiRectMm &obs : hardObstacles) hardArea += rectOverlapArea(box, obs);
            double labelArea = 0.0;
            for (const AiRectMm &pb : placedLabelBoxes) labelArea += rectOverlapArea(box, inflateRect(pb, pad));
            double softArea = 0.0;
            for (const AiRectMm &so : softObstacles) softArea += rectOverlapArea(box, so);
            double confOverflow = 0.0;
            if (ann.hasConfinement && ann.confinementBoundsMm.isValid()) {
                const AiRectMm &conf = ann.confinementBoundsMm;
                confOverflow += std::max(0.0, conf.minX - box.minX);
                confOverflow += std::max(0.0, box.maxX - conf.maxX);
                confOverflow += std::max(0.0, conf.minY - box.minY);
                confOverflow += std::max(0.0, box.maxY - conf.maxY);
            }
            // Collision avoidance strictly dominates: any overlap with geometry or another label is
            // orders of magnitude worse than leaving the soft confinement area or a clearance zone.
            return hardArea * 1.0e9 + labelArea * 2.0e9 + softArea * 1.0 +
                   confOverflow * 100.0 + pointDist(cand, basePt) * 0.001;
        };

        const bool strictConfinement =
            ann.hasConfinement && ann.confinementBoundsMm.isValid() && !ann.useLeaderIfMoved;
        auto isInsideConfinement = [&](const AiPoint2dMm &pt) {
            if (!strictConfinement) return true;
            const AiRectMm &conf = ann.confinementBoundsMm;
            return pt.xMm >= conf.minX - 1e-6 && pt.xMm <= conf.maxX + 1e-6 &&
                   pt.yMm >= conf.minY - 1e-6 && pt.yMm <= conf.maxY + 1e-6;
        };
        if (strictConfinement) {
            const AiRectMm &conf = ann.confinementBoundsMm;
            basePt.xMm = std::max(conf.minX, std::min(conf.maxX, basePt.xMm));
            basePt.yMm = std::max(conf.minY, std::min(conf.maxY, basePt.yMm));
        }

        AiPoint2dMm bestPt = basePt;
        double bestPenalty = scoreCandidate(basePt);
        const bool baseFree = !hardOverlap(annotationBoxAt(basePt, wMm, hMm, ann.style)) &&
                              !labelOverlap(annotationBoxAt(basePt, wMm, hMm, ann.style));

        if (!baseFree) {
            // Deterministic 16-direction spiral through nearest free positions. The step scales with
            // label height (not its full width), so dense sheets get many compact candidates.
            const double baseStep = std::max(1.6 * effScale, std::max(1.0, hMm) * 0.55);
            const int dirCount = 16;
            double dirs[16][2];
            for (int d = 0; d < dirCount; ++d) {
                const double ang = (2.0 * 3.14159265358979323846 * d) / dirCount;
                dirs[d][0] = std::cos(ang);
                dirs[d][1] = std::sin(ang);
            }
            for (int ring = 1; ring <= 72; ++ring) {
                const double rDist = baseStep * static_cast<double>(ring);
                for (int d = 0; d < dirCount; ++d) {
                    const AiPoint2dMm cand{basePt.xMm + dirs[d][0] * rDist, basePt.yMm + dirs[d][1] * rDist};
                    if (strictConfinement && !isInsideConfinement(cand)) continue;
                    const AiRectMm candBox = annotationBoxAt(cand, wMm, hMm, ann.style);
                    const bool free = !hardOverlap(candBox) && !labelOverlap(candBox);
                    if (!strictConfinement && !free && ring > 8) continue; // only track colliding fallbacks near the base
                    const double pen = scoreCandidate(cand);
                    if (pen + 1e-6 < bestPenalty) {
                        bestPenalty = pen;
                        bestPt = cand;
                    }
                }
            }
            if (strictConfinement) {
                const AiRectMm &conf = ann.confinementBoundsMm;
                auto evalGrid = [&](double minX, double maxX, double minY, double maxY) {
                    if (maxX < minX || maxY < minY) return;
                    const int n = 5;
                    for (int ix = 0; ix < n; ++ix) {
                        const double tx = (maxX > minX) ? static_cast<double>(ix) / (n - 1) : 0.5;
                        const double cx = minX + (maxX - minX) * tx;
                        for (int iy = 0; iy < n; ++iy) {
                            const double ty = (maxY > minY) ? static_cast<double>(iy) / (n - 1) : 0.5;
                            const double cy = minY + (maxY - minY) * ty;
                            const AiPoint2dMm cand{cx, cy};
                            if (!isInsideConfinement(cand)) continue;
                            const double pen = scoreCandidate(cand);
                            if (pen + 1e-6 < bestPenalty) {
                                bestPenalty = pen;
                                bestPt = cand;
                            }
                        }
                    }
                };
                evalGrid(conf.minX, conf.maxX, conf.minY, conf.maxY);
                const double halfW = std::min(wMm * 0.5, conf.widthMm() * 0.45);
                const double halfH = std::min(hMm * 0.5, conf.depthMm() * 0.45);
                evalGrid(conf.minX + halfW, conf.maxX - halfW, conf.minY + halfH, conf.maxY - halfH);
            }
        }

        const AiRectMm finalBox = annotationBoxAt(bestPt, wMm, hMm, ann.style);
        ann.placedPosMm = bestPt;
        ann.moved = (pointDist(bestPt, basePt) > 1.0);
        ann.collisionFree = !hardOverlap(finalBox) && !labelOverlap(finalBox);
        if (ann.moved) {
            ++movedCount;
            if (ann.useLeaderIfMoved) {
                // Tight placement: keep the callout anchored at preferredPosMm and emit a short leader.
                ann.meta.insert(QStringLiteral("leader_short"),
                                pointDist(bestPt, basePt) > 1.6 * std::max(wMm, hMm));
            }
        }
        if (!ann.collisionFree) {
            ++unresolvedCount;
        }
        placedLabelBoxes.append(finalBox);
    }

    if (movedCountOut) {
        *movedCountOut = movedCount;
    }
    if (unresolvedCountOut) {
        *unresolvedCountOut = unresolvedCount;
    }
}

AiRectMm AiLayout2dEngine::annotationBoundsMm(const AiAnnotationItem2d &ann, double scaleDenom)
{
    const double effScale = std::max(1.0, scaleDenom);
    return annotationBoxAt(ann.placedPosMm,
                           estimateAnnotationWidthMm(ann, effScale),
                           estimateAnnotationHeightMm(ann, effScale),
                           ann.style);
}

void AiLayout2dEngine::computeSheetComposition(const AiRectMm &totalModelBoundsMm,
                                             AiSheetComposition2d &sheet)
{
    const AiRectMm bounds = totalModelBoundsMm.isValid()
        ? totalModelBoundsMm
        : AiRectMm{0.0, 0.0, 10000.0, 6000.0};

    const double modelW = std::max(10.0, bounds.widthMm());
    const double modelH = std::max(10.0, bounds.depthMm());

    QString chosenFormat = sheet.preferredFormat.trimmed().toUpper();
    if (chosenFormat.isEmpty() || chosenFormat == QLatin1String("AUTO")) {
        const bool isAsme = sheet.standardsProfile.trimmed().startsWith(QLatin1String("ASME"), Qt::CaseInsensitive);
        chosenFormat = isAsme ? QStringLiteral("ANSI_B") : QStringLiteral("A3");
        const QStringList candidates = isAsme
            ? QStringList{QStringLiteral("ANSI_B"), QStringLiteral("ANSI_C"), QStringLiteral("ANSI_D"), QStringLiteral("ANSI_E")}
            : QStringList{QStringLiteral("A3"), QStringLiteral("A2"), QStringLiteral("A1"), QStringLiteral("A0")};
        for (const QString &cand : candidates) {
            QString rf;
            double pw = 0.0, ph = 0.0;
            resolveFormatDimensions(cand, sheet.landscape, rf, pw, ph);
            double sx = 0.0, sy = 0.0, sw = 0.0, sh = 0.0;
            AiRectMm vp{};
            computeSheetZones(pw, ph, sheet.titleBlockForm, sheet.dockedTableWidthPaperMm, sx, sy, sw, sh, vp);
            const double sc = sheet.requestedScaleDenom > 0.0
                ? sheet.requestedScaleDenom
                : pickStandardScale(modelW, modelH, vp.widthMm(), vp.depthMm());
            if ((modelW / sc) <= vp.widthMm() * 0.94 && (modelH / sc) <= vp.depthMm() * 0.94 && sc <= 100.0) {
                chosenFormat = cand;
                break;
            }
            if (cand == candidates.last()) {
                chosenFormat = isAsme ? QStringLiteral("ANSI_D") : QStringLiteral("A1");
            }
        }
    }

    resolveFormatDimensions(chosenFormat, sheet.landscape, sheet.resolvedFormat, sheet.paperWidthMm, sheet.paperHeightMm);

    double stampX = 0.0, stampY = 0.0, stampW = 0.0, stampH = 0.0;
    AiRectMm vpRect{};
    computeSheetZones(sheet.paperWidthMm,
                      sheet.paperHeightMm,
                      sheet.titleBlockForm,
                      sheet.dockedTableWidthPaperMm,
                      stampX, stampY, stampW, stampH,
                      vpRect);

    sheet.titleBlockPaperRectMm = AiRectMm{stampX, stampY, stampX + stampW, stampY + stampH};
    sheet.viewportPaperRectMm = vpRect;
    sheet.viewCenterModelMm = AiPoint2dMm{
        (bounds.minX + bounds.maxX) * 0.5,
        (bounds.minY + bounds.maxY) * 0.5
    };
    sheet.resolvedScaleDenom = sheet.requestedScaleDenom > 0.0
        ? sheet.requestedScaleDenom
        : pickStandardScale(modelW, modelH, vpRect.widthMm(), vpRect.depthMm());
}

bool AiLayout2dEngine::compose(AiLayout2dScene &scene,
                               const AiSheetOverrides *overrides,
                               QString *errOut)
{
    if (!validateSceneInputs(scene, errOut)) {
        return false;
    }

    // 1. Resolve solid boundary polygons & initial content envelope
    resolveBoundaries(scene.boundaries, scene.contentBoundsMm);
    bool contentInit = scene.contentBoundsMm.isValid();
    for (const AiLayoutSpecialElement2d &sp : scene.specialElements) {
        if (sp.boundsMm.isValid()) {
            includeRect(scene.contentBoundsMm, sp.boundsMm, contentInit);
        }
    }
    if (!contentInit) {
        if (!scene.datumGrid.isEmpty()) {
            const double minX = scene.datumGrid.xAxes.isEmpty() ? 0.0 : scene.datumGrid.xAxes.first().coordMm;
            const double maxX = scene.datumGrid.xAxes.isEmpty() ? 4000.0 : scene.datumGrid.xAxes.last().coordMm;
            const double minY = scene.datumGrid.yAxes.isEmpty() ? 0.0 : scene.datumGrid.yAxes.first().coordMm;
            const double maxY = scene.datumGrid.yAxes.isEmpty() ? 4000.0 : scene.datumGrid.yAxes.last().coordMm;
            scene.contentBoundsMm = AiRectMm{minX, minY, std::max(minX + 1000.0, maxX), std::max(minY + 1000.0, maxY)};
        } else {
            scene.contentBoundsMm = AiRectMm{0.0, 0.0, 5000.0, 5000.0};
        }
    }

    // Auto-reserve Paper Space docked table size if sheetTables present
    if (!scene.sheetTables.isEmpty() && scene.sheet.dockedTableWidthPaperMm <= 1.0) {
        double maxTblW = 0.0;
        double sumTblH = 0.0;
        for (const AiSheetTable2d &t : scene.sheetTables) {
            if (t.dock.isEmpty() || t.dock == QLatin1String("top_right") || t.dock == QLatin1String("above_stamp")) {
                maxTblW = std::max(maxTblW, t.estimatedWidthPaperMm());
                sumTblH += t.estimatedHeightPaperMm() + 5.0;
            }
        }
        scene.sheet.dockedTableWidthPaperMm = maxTblW;
        scene.sheet.dockedTableHeightPaperMm = sumTblH;
    }

    // 2. Clearance envelope clash detection
    const double contentSpan = std::max(scene.contentBoundsMm.widthMm(), scene.contentBoundsMm.depthMm());
    const double clashPen = (contentSpan > 0.0 && contentSpan < 2000.0)
        ? std::max(2.0, contentSpan * 0.015)
        : 35.0;
    scene.clearanceClashes = detectClearanceClashes(scene.clearances, scene.boundaries, clashPen);

    // Helper to compute total model bounds including datum bubbles, dim chains, clearances & annotations
    auto computeTotalBounds = [&](double effScale) -> AiRectMm {
        AiRectMm total = scene.contentBoundsMm;
        bool init = total.isValid();
        for (const AiClearanceEnvelope2d &c : scene.clearances) {
            includeRect(total, c.boundingBoxMm(), init);
        }
        double minBottomY = scene.contentBoundsMm.minY;
        double maxTopY = scene.contentBoundsMm.maxY;
        double minLeftX = scene.contentBoundsMm.minX;
        double maxRightX = scene.contentBoundsMm.maxX;
        bool hasBottomDims = false, hasTopDims = false, hasLeftDims = false, hasRightDims = false;

        for (const AiDimensionChain2d &dc : scene.dimensionChains) {
            if (dc.stationsMm.size() < 2) {
                continue;
            }
            const double s0 = dc.stationsMm.first();
            const double s1 = dc.stationsMm.last();
            if (dc.orientation == QLatin1String("horizontal")) {
                includePoint(total, AiPoint2dMm{s0, dc.resolvedOffsetCoordMm}, init);
                includePoint(total, AiPoint2dMm{s1, dc.resolvedOffsetCoordMm}, init);
                if (dc.side == QLatin1String("bottom")) {
                    hasBottomDims = true;
                    minBottomY = std::min(minBottomY, dc.resolvedOffsetCoordMm);
                } else {
                    hasTopDims = true;
                    maxTopY = std::max(maxTopY, dc.resolvedOffsetCoordMm);
                }
            } else {
                includePoint(total, AiPoint2dMm{dc.resolvedOffsetCoordMm, s0}, init);
                includePoint(total, AiPoint2dMm{dc.resolvedOffsetCoordMm, s1}, init);
                if (dc.side == QLatin1String("left")) {
                    hasLeftDims = true;
                    minLeftX = std::min(minLeftX, dc.resolvedOffsetCoordMm);
                } else {
                    hasRightDims = true;
                    maxRightX = std::max(maxRightX, dc.resolvedOffsetCoordMm);
                }
            }
        }

        if (!scene.datumGrid.isEmpty()) {
            const double plainExt = 5.0 * effScale;
            if (!scene.datumGrid.showBubbles) {
                includeRect(total, AiRectMm{
                    scene.contentBoundsMm.minX - plainExt,
                    scene.contentBoundsMm.minY - plainExt,
                    scene.contentBoundsMm.maxX + plainExt,
                    scene.contentBoundsMm.maxY + plainExt
                }, init);
            } else {
                const double bubbleR = std::max(2.0, scene.datumGrid.bubbleRadiusPaperMm) * effScale;
                const double bubblePad = 8.0 * effScale + 2.0 * bubbleR;
                const double yBot = (hasBottomDims ? (minBottomY - bubblePad) : (scene.contentBoundsMm.minY - 14.0 * effScale - 2.0 * bubbleR));
                const double yTop = (scene.datumGrid.bubblesBothSides
                    ? (hasTopDims ? (maxTopY + bubblePad) : (scene.contentBoundsMm.maxY + 14.0 * effScale + 2.0 * bubbleR))
                    : (scene.contentBoundsMm.maxY + plainExt));
                const double xLeft = (hasLeftDims ? (minLeftX - bubblePad) : (scene.contentBoundsMm.minX - 14.0 * effScale - 2.0 * bubbleR));
                const double xRight = (scene.datumGrid.bubblesBothSides
                    ? (hasRightDims ? (maxRightX + bubblePad) : (scene.contentBoundsMm.maxX + 14.0 * effScale + 2.0 * bubbleR))
                    : (scene.contentBoundsMm.maxX + plainExt));
                includeRect(total, AiRectMm{xLeft, yBot, xRight, yTop}, init);
            }
        }

        for (const AiAnnotationItem2d &a : scene.annotations) {
            if (a.hidden) {
                continue;
            }
            const double aw = estimateAnnotationWidthMm(a, effScale);
            const double ah = estimateAnnotationHeightMm(a, effScale);
            includeRect(total, annotationBoxAt(a.placedPosMm, aw, ah, a.style), init);
        }
        return total;
    };

    // 3. Pass 1 scale estimate -> layoutDimensionChains -> placeAnnotations -> SheetComposer -> Pass 2 converge
    AiSheetComposition2d probeSheet = scene.sheet;
    const double maxSpan = std::max(scene.contentBoundsMm.widthMm(), scene.contentBoundsMm.depthMm());
    const double probePad = (maxSpan >= 3000.0)
        ? std::max(1500.0, maxSpan * 0.22)
        : std::max(25.0, maxSpan * 0.25);
    const AiRectMm paddedContent = inflateRect(scene.contentBoundsMm, probePad);
    computeSheetComposition(paddedContent, probeSheet);
    double passScale = probeSheet.resolvedScaleDenom;

    layoutDimensionChains(scene.dimensionChains, scene.contentBoundsMm, passScale);
    resolveSpecialSymbolOverlaps(scene, passScale);
    layoutDimensionChains(scene.dimensionChains, scene.contentBoundsMm, passScale);
    placeAnnotations(scene.annotations,
                     scene.boundaries,
                     scene.clearances,
                     scene.dimensionChains,
                     passScale,
                     overrides,
                     scene.sheet.sheetName,
                     &scene.movedAnnotationsCount,
                     &scene.unresolvedAnnotationsCount,
                     &scene.specialElements);
    scene.totalBoundsMm = computeTotalBounds(passScale);
    computeSheetComposition(scene.totalBoundsMm, scene.sheet);

    if (scene.sheet.requestedScaleDenom <= 0.0 &&
        std::abs(scene.sheet.resolvedScaleDenom - passScale) > 1e-3) {
        const double finalScale = scene.sheet.resolvedScaleDenom;
        layoutDimensionChains(scene.dimensionChains, scene.contentBoundsMm, finalScale);
        resolveSpecialSymbolOverlaps(scene, finalScale);
        layoutDimensionChains(scene.dimensionChains, scene.contentBoundsMm, finalScale);
        placeAnnotations(scene.annotations,
                         scene.boundaries,
                         scene.clearances,
                         scene.dimensionChains,
                         finalScale,
                         overrides,
                         scene.sheet.sheetName,
                         &scene.movedAnnotationsCount,
                         &scene.unresolvedAnnotationsCount,
                         &scene.specialElements);
        scene.totalBoundsMm = computeTotalBounds(finalScale);
        computeSheetComposition(scene.totalBoundsMm, scene.sheet);
    }

    return true;
}

bool AiLayout2dEngine::solveZonePlacement(QList<AiLayoutZoneSpec2d> &zones,
                                          const AiRectMm &container,
                                          double defaultGapMm,
                                          QString *errOut)
{
    if (!container.isValid() || container.widthMm() <= kGeomEps || container.depthMm() <= kGeomEps) {
        if (errOut) {
            *errOut = QStringLiteral("solveZonePlacement: некорректные границы контейнера.");
        }
        return false;
    }
    if (zones.isEmpty()) {
        return true;
    }

    const double baseGap = std::max(0.0, defaultGapMm);
    QList<int> order;
    order.reserve(zones.size());
    for (int i = 0; i < zones.size(); ++i) {
        if (zones[i].widthMm <= 0.0 || zones[i].heightMm <= 0.0) {
            if (errOut) {
                *errOut = QStringLiteral("solveZonePlacement: зона '%1' имеет неположительные размеры.")
                              .arg(zones[i].id);
            }
            return false;
        }
        order.append(i);
    }

    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        if (zones[a].rowHint != zones[b].rowHint) {
            return zones[a].rowHint < zones[b].rowHint;
        }
        return a < b;
    });

    double cursorX = container.minX;
    double cursorY = container.minY;
    double rowHeight = 0.0;
    double prevRowClear = 0.0;
    int prevIdxInRow = -1;
    int prevRowHint = zones[order.first()].rowHint;

    for (int oi = 0; oi < order.size(); ++oi) {
        const int idx = order[oi];
        AiLayoutZoneSpec2d &z = zones[idx];
        const double zClear = std::max(0.0, z.clearanceMm);

        if (z.widthMm > container.widthMm() + kGeomEps || z.heightMm > container.depthMm() + kGeomEps) {
            if (errOut) {
                *errOut = QStringLiteral("solveZonePlacement: зона '%1' (%2x%3) превышает контейнер (%4x%5).")
                              .arg(z.id)
                              .arg(z.widthMm)
                              .arg(z.heightMm)
                              .arg(container.widthMm())
                              .arg(container.depthMm());
            }
            return false;
        }

        const bool forceNewRow = (prevIdxInRow >= 0 && z.rowHint != prevRowHint);
        const double gapX = (prevIdxInRow >= 0 && !forceNewRow)
            ? std::max(baseGap, std::max(zClear, std::max(0.0, zones[prevIdxInRow].clearanceMm)))
            : 0.0;

        if (forceNewRow || (prevIdxInRow >= 0 && cursorX + gapX + z.widthMm > container.maxX + kGeomEps)) {
            const double gapY = std::max(baseGap, std::max(prevRowClear, zClear));
            cursorX = container.minX;
            cursorY += rowHeight + gapY;
            rowHeight = 0.0;
            prevRowClear = 0.0;
            prevIdxInRow = -1;
        }

        const double placeX = (prevIdxInRow >= 0) ? (cursorX + gapX) : cursorX;
        if (placeX + z.widthMm > container.maxX + kGeomEps ||
            cursorY + z.heightMm > container.maxY + kGeomEps) {
            if (errOut) {
                *errOut = QStringLiteral("solveZonePlacement: зона '%1' не помещается в контейнер с заданными зазорами.")
                              .arg(z.id);
            }
            return false;
        }

        z.placedBoundsMm = AiRectMm{placeX, cursorY, placeX + z.widthMm, cursorY + z.heightMm};
        cursorX = placeX + z.widthMm;
        rowHeight = std::max(rowHeight, z.heightMm);
        prevRowClear = std::max(prevRowClear, zClear);
        prevIdxInRow = idx;
        prevRowHint = z.rowHint;
    }

    return true;
}
