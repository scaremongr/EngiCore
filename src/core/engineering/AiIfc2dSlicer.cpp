#include "engineering/AiIfc2dSlicer.h"

#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "AiToolCancellation.h"
#include "engineering/AiIfcGeometryProvider.h"
#include "engineering/AiIfcModelIndex.h"
#include "engineering/AiIfcStepFile.h"
#include "engineering/AiSolidMesh.h"

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <tuple>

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
    bool isAecBuilding = true;
    double minXMm = 0.0;
    double minYMm = 0.0;
    double minZMm = 0.0;
    double maxXMm = 0.0;
    double maxYMm = 0.0;
    double maxZMm = 0.0;
    double maxExtentMm = 0.0;
    double groundZMm = -300.0;
    QList<double> storeyElevsMm; // in the coordinates of the geometry
    QStringList storeyNamesSorted;
    double levelZeroMm = 0.0;    // where the level mark 0,000 is in the coordinates of the geometry
    QList<double> axesXMm;       // building axes across x and across y
    QList<double> axesYMm;
    QList<double> dimsXMm;       // the axes and the free ends of walls
    QList<double> dimsYMm;
    AiRectMm wallsMm;            // outline of the walls and columns

    // Step ids by class, a set because a view may be laid out twice.
    using Notes = QMap<QString, QSet<int>>;
    mutable Notes notDrawn;         // crosses the view, but has no surface to draw
    mutable Notes truncated;        // too many edges
    mutable Notes roomsWithoutArea;
    mutable bool sectionCutsNothing = false;
    void note(Notes &notes, const SlicedGeomItem &it) const { notes[it.indexElem->ifcClass].insert(it.indexElem->address.stepId); }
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

struct Station
{
    double coordMm = 0.0;
    double weight = 0.0;
};

/// Picks dimension stations: of several closer than `tolMm` the heaviest stays, then the outermost one.
/// A coordinate is never averaged: every station is a coordinate that exists in the model.
QList<double> pickStationsMm(QList<Station> raw, double tolMm, double minGapMm)
{
    if (raw.isEmpty()) return {};
    double lo = raw.first().coordMm, hi = lo;
    for (const Station &s : raw) {
        lo = std::min(lo, s.coordMm);
        hi = std::max(hi, s.coordMm);
    }
    const double mid = 0.5 * (lo + hi);
    std::stable_sort(raw.begin(), raw.end(), [mid](const Station &a, const Station &b) {
        if (a.weight != b.weight) return a.weight > b.weight;
        return std::abs(a.coordMm - mid) > std::abs(b.coordMm - mid);
    });
    QList<double> picked;
    const double gap = std::max(tolMm, minGapMm);
    for (const Station &s : raw) {
        if (!std::isfinite(s.coordMm)) continue;
        const double v = std::round(s.coordMm * 10.0) * 0.1;
        const bool taken = std::any_of(picked.cbegin(), picked.cend(), [&](double p) { return std::abs(p - v) <= gap; });
        if (!taken) picked.append(v);
    }
    std::sort(picked.begin(), picked.end());
    return picked;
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
        if (sp.props.contains(QStringLiteral("hatch_holes"))) {
            QJsonArray rings;
            for (const QJsonValue &rv : sp.props.value(QStringLiteral("hatch_holes")).toArray()) {
                QJsonArray ring;
                for (const QJsonValue &pv : rv.toArray()) {
                    ring.append(QJsonArray{pv.toArray().at(0).toDouble() + dx, pv.toArray().at(1).toDouble()});
                }
                rings.append(ring);
            }
            sp.props.insert(QStringLiteral("hatch_holes"), rings);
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
                    const QString &hatchPattern = QString(),
                    double padMm = 25.0,
                    const QString &linetype = QString(),
                    double hatchAngleDeg = 0.0,
                    double hatchScaleFactor = 1.0,
                    const QList<QList<AiPoint2dMm>> &hatchHoles = {})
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
    if (std::abs(b.maxX - b.minX) < 1.0) { b.minX -= padMm; b.maxX += padMm; }
    if (std::abs(b.maxY - b.minY) < 1.0) { b.minY -= padMm; b.maxY += padMm; }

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
        if (std::abs(hatchAngleDeg) > 1e-6) {
            sp.props.insert(QStringLiteral("hatch_angle_deg"), hatchAngleDeg);
        }
        if (std::abs(hatchScaleFactor - 1.0) > 1e-6) {
            sp.props.insert(QStringLiteral("hatch_scale_factor"), hatchScaleFactor);
        }
        if (!hatchHoles.isEmpty()) {
            QJsonArray holesArr;
            for (const QList<AiPoint2dMm> &hr : hatchHoles) {
                if (hr.size() < 3) continue;
                QJsonArray ringArr;
                for (const AiPoint2dMm &hp : hr) {
                    ringArr.append(QJsonArray{hp.xMm, hp.yMm});
                }
                holesArr.append(ringArr);
            }
            if (!holesArr.isEmpty()) {
                sp.props.insert(QStringLiteral("hatch_holes"), holesArr);
            }
        }
    }
    if (!linetype.isEmpty()) {
        sp.props.insert(QStringLiteral("linetype"), linetype);
    }
    scene.specialElements.append(sp);
}

using QKey3d = std::tuple<qint64, qint64, qint64>;
using QEdgeKey3d = std::pair<QKey3d, QKey3d>;
using QKey2d = std::pair<qint64, qint64>;
using QSegKey2d = std::pair<QKey2d, QKey2d>;

QKey3d quantize3dMm(const AiVec3d &pMm)
{
    return {
        static_cast<qint64>(std::llround(pMm.x * 20.0)),
        static_cast<qint64>(std::llround(pMm.y * 20.0)),
        static_cast<qint64>(std::llround(pMm.z * 20.0))
    };
}

QKey2d quantize2dMm(const AiPoint2dMm &p)
{
    return {
        static_cast<qint64>(std::llround(p.xMm * 20.0)),
        static_cast<qint64>(std::llround(p.yMm * 20.0))
    };
}

AiVec3d computeFaceUnitNormalMm(const QList<AiVec3d> &vertsMm, bool &okOut)
{
    okOut = false;
    if (vertsMm.size() < 3) return {0.0, 0.0, 1.0};
    double nx = 0.0, ny = 0.0, nz = 0.0;
    const int n = vertsMm.size();
    for (int i = 0; i < n; ++i) {
        const AiVec3d &a = vertsMm.at(i);
        const AiVec3d &b = vertsMm.at((i + 1) % n);
        nx += (a.y - b.y) * (a.z + b.z);
        ny += (a.z - b.z) * (a.x + b.x);
        nz += (a.x - b.x) * (a.y + b.y);
    }
    const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len < 1e-9) return {0.0, 0.0, 1.0};
    okOut = true;
    return {nx / len, ny / len, nz / len};
}

// ---------------------------------------------------------------------------
// BVH-accelerated 3D -> 2D geometric Hidden-Line Removal (HLR)
// ---------------------------------------------------------------------------

/// The body with its openings when it is closed, else the surface as it is.
QList<AiFace3d> facesOf(const AiIfcElementGeometry &geom)
{
    return geom.hasSolid ? geom.solidFaces : geom.surfaceFaces;
}

bool isDrawable(const SlicedGeomItem &it)
{
    return it.indexElem->ifcClass != QLatin1String("IFCSPACE") && it.indexElem->ifcClass != QLatin1String("IFCVIRTUALELEMENT");
}

struct HlrTri2d
{
    double ax = 0.0, ay = 0.0, ad = 0.0;
    double bx = 0.0, by = 0.0, bd = 0.0;
    double cx = 0.0, cy = 0.0, cd = 0.0;
    double uMin = 0.0, uMax = 0.0;
    double vMin = 0.0, vMax = 0.0;
    double maxDepth = 0.0;
    double area2 = 0.0; // signed (b-a)x(c-a) > 0 after normalization
    // Depth plane coefficients d(u,v) = d0 + du * (u - ax) + dv * (v - ay)
    double du = 0.0, dv = 0.0;
};

struct HlrBvhNode
{
    double uMin = 0.0, uMax = 0.0;
    double vMin = 0.0, vMax = 0.0;
    double maxDepth = 0.0;
    int left = -1;
    int right = -1;
    int start = 0;
    int count = 0;
};

class HlrOccluderBvh
{
public:
    double depthEps = 0.25;
    double minSegMm = 0.25;

    /// All bodies of the model as occluders.
    static HlrOccluderBvh buildFromScene(const SliceModelContext &ctx,
                                         const std::function<AiPoint2dMm(const AiVec3d &)> &projectFn,
                                         const AiVec3d &viewDirUnit)
    {
        QList<QList<AiFace3d>> bodies;
        for (const SlicedGeomItem &it : ctx.items) {
            if (isDrawable(it)) bodies.append(facesOf(*it.geom));
        }
        return build(ctx, bodies, projectFn, viewDirUnit);
    }

    static HlrOccluderBvh build(const SliceModelContext &ctx,
                                const QList<QList<AiFace3d>> &bodies,
                                const std::function<AiPoint2dMm(const AiVec3d &)> &projectFn,
                                const AiVec3d &viewDirUnit)
    {
        HlrOccluderBvh bvh;
        bvh.depthEps = ctx.isAecBuilding ? 5.0 : std::max(0.05, ctx.maxExtentMm * 1e-4);
        bvh.minSegMm = ctx.isAecBuilding ? 2.0 : std::max(0.15, ctx.maxExtentMm * 5e-4);

        auto dotView = [&](const AiVec3d &p) {
            return p.x * viewDirUnit.x + p.y * viewDirUnit.y + p.z * viewDirUnit.z;
        };

        for (const QList<AiFace3d> &body : bodies) {
            for (const AiFace3d &f : body) {
                const int nv = f.vertices.size();
                if (nv < 3) continue;
                const AiVec3d aMm{f.vertices.at(0).x * kMToMm, f.vertices.at(0).y * kMToMm, f.vertices.at(0).z * kMToMm};
                const AiPoint2dMm pa = projectFn(aMm);
                const double da = dotView(aMm);
                for (int i = 1; i + 1 < nv; ++i) {
                    const AiVec3d bMm{f.vertices.at(i).x * kMToMm, f.vertices.at(i).y * kMToMm, f.vertices.at(i).z * kMToMm};
                    const AiVec3d cMm{f.vertices.at(i + 1).x * kMToMm, f.vertices.at(i + 1).y * kMToMm, f.vertices.at(i + 1).z * kMToMm};
                    const AiPoint2dMm pb = projectFn(bMm);
                    const AiPoint2dMm pc = projectFn(cMm);
                    const double db = dotView(bMm);
                    const double dc = dotView(cMm);

                    double a2 = (pb.xMm - pa.xMm) * (pc.yMm - pa.yMm) - (pb.yMm - pa.yMm) * (pc.xMm - pa.xMm);
                    if (std::abs(a2) < 1e-3) continue;

                    HlrTri2d tri;
                    tri.ax = pa.xMm; tri.ay = pa.yMm; tri.ad = da;
                    if (a2 > 0.0) {
                        tri.bx = pb.xMm; tri.by = pb.yMm; tri.bd = db;
                        tri.cx = pc.xMm; tri.cy = pc.yMm; tri.cd = dc;
                        tri.area2 = a2;
                    } else {
                        tri.bx = pc.xMm; tri.by = pc.yMm; tri.bd = dc;
                        tri.cx = pb.xMm; tri.cy = pb.yMm; tri.cd = db;
                        tri.area2 = -a2;
                    }
                    tri.uMin = std::min({tri.ax, tri.bx, tri.cx});
                    tri.uMax = std::max({tri.ax, tri.bx, tri.cx});
                    tri.vMin = std::min({tri.ay, tri.by, tri.cy});
                    tri.vMax = std::max({tri.ay, tri.by, tri.cy});
                    tri.maxDepth = std::max({tri.ad, tri.bd, tri.cd});

                    const double bu = tri.bx - tri.ax, bv = tri.by - tri.ay, bd0 = tri.bd - tri.ad;
                    const double cu = tri.cx - tri.ax, cv = tri.cy - tri.ay, cd0 = tri.cd - tri.ad;
                    tri.du = (bd0 * cv - cd0 * bv) / tri.area2;
                    tri.dv = (bu * cd0 - cu * bd0) / tri.area2;
                    bvh.m_tris.append(tri);
                }
            }
        }

        if (!bvh.m_tris.isEmpty()) {
            bvh.m_order.resize(bvh.m_tris.size());
            for (int i = 0; i < bvh.m_order.size(); ++i) bvh.m_order[i] = i;
            bvh.buildNode(0, bvh.m_order.size());
        }
        return bvh;
    }

    bool empty() const { return m_nodes.isEmpty(); }

    // Splits a projected 3D segment (pA->pB) into exact visible and occluded [t0,t1] intervals in [0,1].
    void classifySegment(const AiPoint2dMm &pa, double da,
                         const AiPoint2dMm &pb, double db,
                         QList<QPair<double, double>> &visibleOut,
                         QList<QPair<double, double>> &hiddenOut) const
    {
        visibleOut.clear();
        hiddenOut.clear();
        const double len2d = std::hypot(pb.xMm - pa.xMm, pb.yMm - pa.yMm);
        if (len2d <= 1e-6) return;
        if (m_nodes.isEmpty()) {
            visibleOut.append({0.0, 1.0});
            return;
        }

        const double suMin = std::min(pa.xMm, pb.xMm);
        const double suMax = std::max(pa.xMm, pb.xMm);
        const double svMin = std::min(pa.yMm, pb.yMm);
        const double svMax = std::max(pa.yMm, pb.yMm);
        const double minSegD = std::min(da, db);
        const double dx = pb.xMm - pa.xMm;
        const double dy = pb.yMm - pa.yMm;
        const double dd = db - da;

        QList<QPair<double, double>> occluded;
        QList<int> stack;
        stack.reserve(64);
        stack.append(0);

        while (!stack.isEmpty()) {
            const int ni = stack.takeLast();
            const HlrBvhNode &node = m_nodes.at(ni);
            if (node.uMax < suMin - 1e-4 || node.uMin > suMax + 1e-4 ||
                node.vMax < svMin - 1e-4 || node.vMin > svMax + 1e-4 ||
                node.maxDepth <= minSegD + depthEps) {
                continue;
            }
            if (node.left < 0) {
                for (int k = node.start; k < node.start + node.count; ++k) {
                    const HlrTri2d &tri = m_tris.at(m_order.at(k));
                    if (tri.uMax < suMin - 1e-4 || tri.uMin > suMax + 1e-4 ||
                        tri.vMax < svMin - 1e-4 || tri.vMin > svMax + 1e-4 ||
                        tri.maxDepth <= minSegD + depthEps) {
                        continue;
                    }
                    double t0 = 0.0, t1 = 1.0;
                    // Clip segment against all 3 CCW half-spaces of triangle
                    const double vx[3] = {tri.ax, tri.bx, tri.cx};
                    const double vy[3] = {tri.ay, tri.by, tri.cy};
                    bool inside = true;
                    for (int e = 0; e < 3; ++e) {
                        const int en = (e + 1) % 3;
                        const double ex = vx[en] - vx[e];
                        const double ey = vy[en] - vy[e];
                        const double s0 = ex * (pa.yMm - vy[e]) - ey * (pa.xMm - vx[e]);
                        const double ds = ex * dy - ey * dx;
                        if (std::abs(ds) < 1e-12) {
                            if (s0 < -1e-6) { inside = false; break; }
                        } else {
                            const double tHit = -s0 / ds;
                            if (ds > 0.0) t0 = std::max(t0, tHit);
                            else t1 = std::min(t1, tHit);
                            if (t0 >= t1 - 1e-6) { inside = false; break; }
                        }
                    }
                    if (!inside) continue;

                    // Linear depth inequality: dTri(t) - dSeg(t) > depthEps
                    const double f0 = (tri.ad + tri.du * (pa.xMm - tri.ax) + tri.dv * (pa.yMm - tri.ay)) - da;
                    const double df = (tri.du * dx + tri.dv * dy) - dd;
                    if (std::abs(df) < 1e-12) {
                        if (f0 <= depthEps) continue;
                    } else {
                        const double tEq = (depthEps - f0) / df;
                        if (df > 0.0) t0 = std::max(t0, tEq);
                        else t1 = std::min(t1, tEq);
                        if (t0 >= t1 - 1e-6) continue;
                    }
                    occluded.append({std::clamp(t0, 0.0, 1.0), std::clamp(t1, 0.0, 1.0)});
                }
            } else {
                stack.append(node.left);
                stack.append(node.right);
            }
        }

        if (occluded.isEmpty()) {
            visibleOut.append({0.0, 1.0});
            return;
        }
        std::sort(occluded.begin(), occluded.end(), [](const auto &a, const auto &b) {
            return a.first < b.first;
        });
        QList<QPair<double, double>> merged;
        for (const auto &iv : occluded) {
            if (iv.second <= iv.first + 1e-5) continue;
            if (merged.isEmpty() || iv.first > merged.last().second + 1e-5) {
                merged.append(iv);
            } else {
                merged.last().second = std::max(merged.last().second, iv.second);
            }
        }

        const double tEps = minSegMm / len2d;
        double cur = 0.0;
        for (const auto &iv : merged) {
            if (iv.first - cur > tEps) visibleOut.append({cur, iv.first});
            if (iv.second - iv.first > tEps) hiddenOut.append(iv);
            cur = std::max(cur, iv.second);
        }
        if (1.0 - cur > tEps) visibleOut.append({cur, 1.0});
    }

private:
    QList<HlrTri2d> m_tris;
    QList<int> m_order;
    QList<HlrBvhNode> m_nodes;

    int buildNode(int start, int count)
    {
        const int idx = m_nodes.size();
        m_nodes.append(HlrBvhNode{});
        double uMin = m_tris.at(m_order.at(start)).uMin;
        double uMax = m_tris.at(m_order.at(start)).uMax;
        double vMin = m_tris.at(m_order.at(start)).vMin;
        double vMax = m_tris.at(m_order.at(start)).vMax;
        double maxD = m_tris.at(m_order.at(start)).maxDepth;
        for (int i = start + 1; i < start + count; ++i) {
            const HlrTri2d &t = m_tris.at(m_order.at(i));
            uMin = std::min(uMin, t.uMin);
            uMax = std::max(uMax, t.uMax);
            vMin = std::min(vMin, t.vMin);
            vMax = std::max(vMax, t.vMax);
            maxD = std::max(maxD, t.maxDepth);
        }
        m_nodes[idx].uMin = uMin;
        m_nodes[idx].uMax = uMax;
        m_nodes[idx].vMin = vMin;
        m_nodes[idx].vMax = vMax;
        m_nodes[idx].maxDepth = maxD;

        if (count <= 8) {
            m_nodes[idx].start = start;
            m_nodes[idx].count = count;
            return idx;
        }
        const bool splitU = (uMax - uMin) >= (vMax - vMin);
        const int mid = start + count / 2;
        std::nth_element(m_order.begin() + start, m_order.begin() + mid, m_order.begin() + start + count,
                           [&](int a, int b) {
                               const HlrTri2d &ta = m_tris.at(a);
                               const HlrTri2d &tb = m_tris.at(b);
                               const double ca = splitU ? (ta.uMin + ta.uMax) : (ta.vMin + ta.vMax);
                               const double cb = splitU ? (tb.uMin + tb.uMax) : (tb.vMin + tb.vMax);
                               return ca < cb;
                           });
        const int leftIdx = buildNode(start, mid - start);
        const int rightIdx = buildNode(mid, start + count - mid);
        m_nodes[idx].left = leftIdx;
        m_nodes[idx].right = rightIdx;
        return idx;
    }
};

double polygonSignedArea2dMm(const QList<AiPoint2dMm> &poly)
{
    const int n = poly.size();
    if (n < 3) return 0.0;
    double s = 0.0;
    for (int i = 0; i < n; ++i) {
        const AiPoint2dMm &a = poly.at(i);
        const AiPoint2dMm &b = poly.at((i + 1) % n);
        s += a.xMm * b.yMm - b.xMm * a.yMm;
    }
    return 0.5 * s;
}

bool pointInPolygon2dMm(const AiPoint2dMm &p, const QList<AiPoint2dMm> &poly)
{
    const int n = poly.size();
    if (n < 3) return false;
    bool inside = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        const double xi = poly.at(i).xMm, yi = poly.at(i).yMm;
        const double xj = poly.at(j).xMm, yj = poly.at(j).yMm;
        if (((yi > p.yMm) != (yj > p.yMm)) &&
            (p.xMm < (xj - xi) * (p.yMm - yi) / ((yj - yi) + 1e-18) + xi)) {
            inside = !inside;
        }
    }
    return inside;
}

struct FeatureEdge3d
{
    AiVec3d aMm;
    AiVec3d bMm;
};

/// Edges worth drawing: free edges, outlines and creases. The cut of an opening splits flat faces into parts
/// whose edges meet in T-joints, so edges without an exact partner are compared piece by piece along their line.
QList<FeatureEdge3d> collectFeatureEdgesMm(const QList<AiFace3d> &faces, const AiVec3d &viewDirUnit)
{
    struct EdgeInfo
    {
        AiVec3d aMm;
        AiVec3d bMm;
        int faceCount = 0;
        bool hasFront = false;
        bool hasNonFront = false;
        AiVec3d firstNormal{0.0, 0.0, 1.0};
        bool isCrease = false;
    };
    constexpr double kCreaseCos = 0.927; // ~22 deg

    QMap<QEdgeKey3d, EdgeInfo> edgeMap;
    for (const AiFace3d &f : faces) {
        if (f.vertices.size() < 3) continue;
        QList<AiVec3d> vMm;
        vMm.reserve(f.vertices.size());
        for (const AiVec3d &vm : f.vertices) vMm.append(AiSolid::mul(vm, kMToMm));
        bool normOk = false;
        AiVec3d n = computeFaceUnitNormalMm(vMm, normOk);
        if (!normOk) n = AiSolid::normalized(f.normal);
        const bool isFront = AiSolid::dot(n, viewDirUnit) > 1e-5;
        const int cnt = vMm.size();
        for (int i = 0; i < cnt; ++i) {
            const AiVec3d &p0 = vMm.at(i);
            const AiVec3d &p1 = vMm.at((i + 1) % cnt);
            const QKey3d k0 = quantize3dMm(p0);
            const QKey3d k1 = quantize3dMm(p1);
            if (k0 == k1) continue;
            EdgeInfo &info = edgeMap[(k0 < k1) ? QEdgeKey3d{k0, k1} : QEdgeKey3d{k1, k0}];
            if (info.faceCount++ == 0) {
                info.aMm = p0;
                info.bMm = p1;
                info.firstNormal = n;
            } else if (AiSolid::dot(info.firstNormal, n) < kCreaseCos) {
                info.isCrease = true;
            }
            (isFront ? info.hasFront : info.hasNonFront) = true;
        }
    }

    QList<FeatureEdge3d> out;
    struct LineGroup
    {
        AiVec3d origin;
        AiVec3d dir;
        QList<const EdgeInfo *> members;
    };
    QList<LineGroup> groups;
    for (auto it = edgeMap.constBegin(); it != edgeMap.constEnd(); ++it) {
        const EdgeInfo &info = it.value();
        if (info.faceCount > 1) {
            if (info.isCrease || (info.hasFront && info.hasNonFront)) out.append(FeatureEdge3d{info.aMm, info.bMm});
            continue;
        }
        LineGroup *home = nullptr;
        for (LineGroup &g : groups) {
            const AiVec3d da = AiSolid::sub(info.aMm, g.origin), db = AiSolid::sub(info.bMm, g.origin);
            if (AiSolid::length(AiSolid::cross(da, g.dir)) < 0.05 && AiSolid::length(AiSolid::cross(db, g.dir)) < 0.05) {
                home = &g;
                break;
            }
        }
        if (!home) {
            groups.append(LineGroup{info.aMm, AiSolid::normalized(AiSolid::sub(info.bMm, info.aMm)), {}});
            home = &groups.last();
        }
        home->members.append(&info);
    }
    for (const LineGroup &g : groups) {
        if (g.members.size() == 1) {
            out.append(FeatureEdge3d{g.members.first()->aMm, g.members.first()->bMm});
            continue;
        }
        QList<double> cuts;
        QList<QPair<double, double>> spans;
        for (const EdgeInfo *e : g.members) {
            const double s0 = AiSolid::dot(AiSolid::sub(e->aMm, g.origin), g.dir);
            const double s1 = AiSolid::dot(AiSolid::sub(e->bMm, g.origin), g.dir);
            spans.append({std::min(s0, s1), std::max(s0, s1)});
            cuts << s0 << s1;
        }
        std::sort(cuts.begin(), cuts.end());
        double drawFrom = 0.0, drawTo = 0.0;
        bool drawing = false;
        auto flush = [&]() {
            if (drawing) {
                out.append(FeatureEdge3d{AiSolid::add(g.origin, AiSolid::mul(g.dir, drawFrom)),
                                         AiSolid::add(g.origin, AiSolid::mul(g.dir, drawTo))});
            }
            drawing = false;
        };
        for (int c = 0; c + 1 < cuts.size(); ++c) {
            const double lo = cuts.at(c), hi = cuts.at(c + 1);
            if (hi - lo < 0.05) continue;
            const double mid = 0.5 * (lo + hi);
            const EdgeInfo *first = nullptr;
            int covering = 0;
            bool front = false, nonFront = false, crease = false;
            for (int m = 0; m < spans.size(); ++m) {
                if (mid < spans.at(m).first || mid > spans.at(m).second) continue;
                const EdgeInfo *e = g.members.at(m);
                if (covering++ == 0) first = e;
                else if (AiSolid::dot(first->firstNormal, e->firstNormal) < kCreaseCos) crease = true;
                front |= e->hasFront;
                nonFront |= e->hasNonFront;
            }
            const bool draw = covering == 1 || (covering > 1 && (crease || (front && nonFront)));
            if (!draw) {
                flush();
            } else if (drawing) {
                drawTo = hi;
            } else {
                drawing = true;
                drawFrom = lo;
                drawTo = hi;
            }
        }
        flush();
    }
    return out;
}

using ProjectFn = std::function<AiPoint2dMm(const AiVec3d &)>;

struct Region2d
{
    QList<AiPoint2dMm> outer;
    QList<QList<AiPoint2dMm>> holes;
    double areaMm2 = 0.0;
    AiSolid::Region world; // metres
};

/// Real cut of a body by the plane {originMm, normal}.
QList<Region2d> cutRegionsMm(const AiIfcElementGeometry &geom, const AiVec3d &originMm, const AiVec3d &normal, const ProjectFn &projectFn)
{
    QList<Region2d> out;
    if (!geom.hasSolid) return out;
    QList<AiSolid::Region> regions;
    AiSolid::section(geom.solidFaces, AiSolid::mul(originMm, 1.0 / kMToMm), normal, regions);
    for (const AiSolid::Region &r : regions) {
        Region2d r2;
        r2.world = r;
        for (const AiVec3d &p : r.outer) r2.outer.append(projectFn(AiSolid::mul(p, kMToMm)));
        r2.areaMm2 = std::abs(polygonSignedArea2dMm(r2.outer));
        for (const AiSolid::Loop &h : r.holes) {
            QList<AiPoint2dMm> ring;
            for (const AiVec3d &p : h) ring.append(projectFn(AiSolid::mul(p, kMToMm)));
            r2.areaMm2 -= std::abs(polygonSignedArea2dMm(ring));
            r2.holes.append(ring);
        }
        if (r2.areaMm2 > 1e-3) out.append(r2);
    }
    return out;
}

AiRectMm boundsOfPoints(const QList<AiPoint2dMm> &pts)
{
    AiRectMm b{pts.first().xMm, pts.first().yMm, pts.first().xMm, pts.first().yMm};
    for (const AiPoint2dMm &p : pts) {
        b.minX = std::min(b.minX, p.xMm);
        b.maxX = std::max(b.maxX, p.xMm);
        b.minY = std::min(b.minY, p.yMm);
        b.maxY = std::max(b.maxY, p.yMm);
    }
    return b;
}

/// Hatched figure of cut material: rectangle, polygon, or outline with holes.
void addCutRegion(AiLayout2dScene &scene, const QString &id, const QString &layer, const Region2d &region, double padMm)
{
    const AiRectMm b = boundsOfPoints(region.outer);
    if (!region.holes.isEmpty()) {
        addPolySpecial(scene, id, layer, region.outer, true, 0.50, 7, QStringLiteral("ANSI31"), padMm, QString(), 0.0, 1.0, region.holes);
        for (int h = 0; h < region.holes.size(); ++h) {
            addPolySpecial(scene, QStringLiteral("%1_hole_%2").arg(id).arg(h + 1), layer, region.holes.at(h), true, 0.50, 7, QString(), padMm);
        }
        return;
    }
    AiBoundaryElement2d el;
    el.id = id;
    el.layer = layer;
    el.hatchPattern = QStringLiteral("ANSI31");
    el.boundsMm = b;
    el.thicknessMm = std::max(1.0, std::min(b.widthMm(), b.depthMm()));
    const double boxArea = b.widthMm() * b.depthMm();
    if (region.outer.size() == 4 && std::abs(boxArea - region.areaMm2) <= 1e-6 * boxArea) {
        el.kind = QStringLiteral("rect");
    } else {
        el.kind = QStringLiteral("polygon");
        el.verticesMm = region.outer;
    }
    scene.boundaries.append(el);
}

/// A straight wall in plan: every outline point lies on one of two parallel faces.
struct WallStrip
{
    bool ok = false;
    double dirX = 1.0, dirY = 0.0;       // along the wall
    double u0 = 0.0, u1 = 0.0;           // ends along the wall
    double v0 = 0.0, v1 = 0.0;           // faces across the wall
    QList<QPair<double, double>> gaps;   // cut openings along u

    AiPoint2dMm at(double u, double v) const { return AiPoint2dMm{dirX * u - dirY * v, dirY * u + dirX * v}; }
    double u(double x, double y) const { return dirX * x + dirY * y; }
    double v(double x, double y) const { return -dirY * x + dirX * y; }
};

WallStrip wallStripOf(const QList<Region2d> &regions)
{
    WallStrip best;
    if (regions.isEmpty()) return best;
    double ex = 0.0, ey = 0.0, longest = 0.0;
    for (const Region2d &r : regions) {
        if (!r.holes.isEmpty()) return best;
        for (int i = 0; i < r.outer.size(); ++i) {
            const AiPoint2dMm &a = r.outer.at(i), &b = r.outer.at((i + 1) % r.outer.size());
            const double len = std::hypot(b.xMm - a.xMm, b.yMm - a.yMm);
            if (len > longest) {
                longest = len;
                ex = (b.xMm - a.xMm) / len;
                ey = (b.yMm - a.yMm) / len;
            }
        }
    }
    if (longest <= 0.0) return best;
    // The longest edge may run across a short piece of wall between two openings: try both directions.
    for (int turn = 0; turn < 2; ++turn) {
        WallStrip s;
        s.dirX = turn ? -ey : ex;
        s.dirY = turn ? ex : ey;
        if (std::abs(s.dirX) < 1e-7) s.dirX = 0.0;
        if (std::abs(s.dirY) < 1e-7) s.dirY = 0.0;
        if (s.dirX < 0.0 || (s.dirX == 0.0 && s.dirY < 0.0)) {
            s.dirX = -s.dirX;
            s.dirY = -s.dirY;
        }
        QList<QPair<double, double>> spans;
        bool first = true;
        for (const Region2d &r : regions) {
            double lo = 1e300, hi = -1e300;
            for (const AiPoint2dMm &p : r.outer) {
                const double u = s.u(p.xMm, p.yMm), v = s.v(p.xMm, p.yMm);
                lo = std::min(lo, u);
                hi = std::max(hi, u);
                s.v0 = first ? v : std::min(s.v0, v);
                s.v1 = first ? v : std::max(s.v1, v);
                first = false;
            }
            spans.append({lo, hi});
        }
        bool strip = true;
        for (const Region2d &r : regions) {
            for (const AiPoint2dMm &p : r.outer) {
                const double v = s.v(p.xMm, p.yMm);
                strip = strip && (std::abs(v - s.v0) < 1.0 || std::abs(v - s.v1) < 1.0);
            }
        }
        std::sort(spans.begin(), spans.end());
        for (int i = 1; i < spans.size(); ++i) {
            if (spans.at(i).first < spans.at(i - 1).second - 1.0) strip = false; // layers, not pieces
            else if (spans.at(i).first > spans.at(i - 1).second + 1.0) s.gaps.append({spans.at(i - 1).second, spans.at(i).first});
        }
        s.u0 = spans.first().first;
        s.u1 = spans.last().second;
        s.ok = strip && s.v1 - s.v0 > 0.5 && s.u1 - s.u0 > 1.0;
        if (s.ok && (!best.ok || s.u1 - s.u0 > best.u1 - best.u0)) best = s;
    }
    return best;
}

bool projectItemFacesTo2d(const SliceModelContext &ctx,
                          AiLayout2dScene &scene,
                          const SlicedGeomItem &it,
                          const QList<AiFace3d> &faces,
                          const QString &idPrefix,
                          const QString &layer,
                          const ProjectFn &projectFn,
                          const AiVec3d &viewDirUnit,
                          double lwMm,
                          short color,
                          double padMm,
                          const HlrOccluderBvh *hlrBvh = nullptr,
                          bool emitHiddenLines = false,
                          QSet<QSegKey2d> *globalVisibleSeen = nullptr,
                          const AiVec3d *cutPointMm = nullptr, // edges in this plane belong to the outline of the cut
                          const AiVec3d *cutNormal = nullptr)
{
    struct CandEdge
    {
        AiPoint2dMm pa;
        AiPoint2dMm pb;
        double da = 0.0;
        double db = 0.0;
    };
    QList<CandEdge> candidates;
    for (const FeatureEdge3d &e : collectFeatureEdgesMm(faces, viewDirUnit)) {
        if (cutPointMm && cutNormal &&
            std::abs(AiSolid::dot(AiSolid::sub(e.aMm, *cutPointMm), *cutNormal)) < 0.01 &&
            std::abs(AiSolid::dot(AiSolid::sub(e.bMm, *cutPointMm), *cutNormal)) < 0.01) {
            continue;
        }
        const AiPoint2dMm pa = projectFn(e.aMm);
        const AiPoint2dMm pb = projectFn(e.bMm);
        if (quantize2dMm(pa) == quantize2dMm(pb)) continue;
        candidates.append(CandEdge{pa, pb, AiSolid::dot(e.aMm, viewDirUnit), AiSolid::dot(e.bMm, viewDirUnit)});
    }
    // Sort front-to-back so visible front segments claim seenVisible before hidden rear edges
    std::sort(candidates.begin(), candidates.end(), [](const CandEdge &a, const CandEdge &b) {
        return std::max(a.da, a.db) > std::max(b.da, b.db);
    });

    QSet<QSegKey2d> localVis;
    QSet<QSegKey2d> &seenVis = globalVisibleSeen ? *globalVisibleSeen : localVis;
    QSet<QSegKey2d> seenHid;
    int emitted = 0;
    constexpr int kMaxEdgesPerItem = 4000;

    auto lerpPt = [](const AiPoint2dMm &a, const AiPoint2dMm &b, double t) {
        return AiPoint2dMm{a.xMm + (b.xMm - a.xMm) * t, a.yMm + (b.yMm - a.yMm) * t};
    };

    QList<QPair<double, double>> visIvs;
    QList<QPair<double, double>> hidIvs;
    for (const CandEdge &ce : candidates) {
        if (emitted >= kMaxEdgesPerItem) {
            ctx.note(ctx.truncated, it);
            break;
        }
        if (hlrBvh && !hlrBvh->empty()) {
            hlrBvh->classifySegment(ce.pa, ce.da, ce.pb, ce.db, visIvs, hidIvs);
        } else {
            visIvs = {{0.0, 1.0}};
            hidIvs.clear();
        }
        for (const auto &iv : visIvs) {
            if (emitted >= kMaxEdgesPerItem) break;
            const AiPoint2dMm p0 = lerpPt(ce.pa, ce.pb, iv.first);
            const AiPoint2dMm p1 = lerpPt(ce.pa, ce.pb, iv.second);
            const QKey2d q0 = quantize2dMm(p0);
            const QKey2d q1 = quantize2dMm(p1);
            if (q0 == q1) continue;
            const QSegKey2d sk = (q0 < q1) ? QSegKey2d{q0, q1} : QSegKey2d{q1, q0};
            if (seenVis.contains(sk)) continue;
            seenVis.insert(sk);
            addPolySpecial(scene,
                           QStringLiteral("%1_%2").arg(idPrefix).arg(++emitted),
                           layer,
                           {p0, p1},
                           false,
                           lwMm,
                           color,
                           QString(),
                           padMm);
        }
        if (emitHiddenLines) {
            for (const auto &iv : hidIvs) {
                if (emitted >= kMaxEdgesPerItem) break;
                const AiPoint2dMm p0 = lerpPt(ce.pa, ce.pb, iv.first);
                const AiPoint2dMm p1 = lerpPt(ce.pa, ce.pb, iv.second);
                const QKey2d q0 = quantize2dMm(p0);
                const QKey2d q1 = quantize2dMm(p1);
                if (q0 == q1) continue;
                const QSegKey2d sk = (q0 < q1) ? QSegKey2d{q0, q1} : QSegKey2d{q1, q0};
                if (seenVis.contains(sk) || seenHid.contains(sk)) continue;
                seenHid.insert(sk);
                addPolySpecial(scene,
                               QStringLiteral("%1_h_%2").arg(idPrefix).arg(++emitted),
                               QStringLiteral("IR_Невидимые"),
                               {p0, p1},
                               false,
                               0.13,
                               8,
                               QString(),
                               padMm,
                               QStringLiteral("DASHED"));
            }
        }
    }
    return emitted > 0;
}

bool sliceItemFacesByPlane(const SliceModelContext &ctx,
                           AiLayout2dScene &scene,
                           const SlicedGeomItem &it,
                           const QString &idPrefix,
                           const QString &layer,
                           const AiVec3d &planeNormal,
                           double planeDMm,
                           const std::function<AiPoint2dMm(const AiVec3d &)> &projectFn,
                           double lwMm,
                           short color,
                           double padMm,
                           int partHatchIdx = -1)
{
    if (!it.geom || it.geom->surfaceFaces.isEmpty()) {
        return false;
    }

    // Simulation of Simplicity (SoS) tiny plane perturbation avoids slicing right along
    // coplanar triangle edges/vertices, yielding clean 2-manifold closed 2D loops for hatching!
    double effPlaneD = planeDMm;
    bool nearVertex = false;
    for (const AiFace3d &f : it.geom->surfaceFaces) {
        for (const AiVec3d &vm : f.vertices) {
            const double d = (vm.x * planeNormal.x + vm.y * planeNormal.y + vm.z * planeNormal.z) * kMToMm - planeDMm;
            if (std::abs(d) < 2e-3) {
                nearVertex = true;
                break;
            }
        }
        if (nearVertex) break;
    }
    if (nearVertex) {
        effPlaneD += 0.00137;
    }

    QSet<QSegKey2d> seen2d;
    QList<QPair<AiPoint2dMm, AiPoint2dMm>> rawSegs;
    constexpr int kMaxSegsPerItem = 4000;
    constexpr double kEps = 1e-5;

    auto signedDist = [&](const AiVec3d &p) -> double {
        return p.x * planeNormal.x + p.y * planeNormal.y + p.z * planeNormal.z - effPlaneD;
    };

    for (const AiFace3d &f : it.geom->surfaceFaces) {
        if (rawSegs.size() >= kMaxSegsPerItem) {
            ctx.note(ctx.truncated, it);
            break;
        }
        if (f.vertices.size() < 3) continue;
        QList<AiVec3d> vMm;
        vMm.reserve(f.vertices.size());
        for (const AiVec3d &vm : f.vertices) {
            vMm.append(AiVec3d{vm.x * kMToMm, vm.y * kMToMm, vm.z * kMToMm});
        }

        QList<AiPoint2dMm> hits;
        const int n = vMm.size();
        for (int i = 0; i < n; ++i) {
            const AiVec3d &a = vMm.at(i);
            const AiVec3d &b = vMm.at((i + 1) % n);
            const double da = signedDist(a);
            const double db = signedDist(b);
            if (std::abs(da) <= kEps) {
                hits.append(projectFn(a));
            }
            if ((da > kEps && db < -kEps) || (da < -kEps && db > kEps)) {
                const double t = da / (da - db);
                const AiVec3d p{
                    a.x + (b.x - a.x) * t,
                    a.y + (b.y - a.y) * t,
                    a.z + (b.z - a.z) * t
                };
                hits.append(projectFn(p));
            }
        }

        QList<AiPoint2dMm> uniq;
        for (const AiPoint2dMm &hp : hits) {
            bool dup = false;
            for (const AiPoint2dMm &up : uniq) {
                if (std::hypot(hp.xMm - up.xMm, hp.yMm - up.yMm) < 0.05) {
                    dup = true;
                    break;
                }
            }
            if (!dup) uniq.append(hp);
        }
        if (uniq.size() < 2) continue;

        for (int i = 0; i + 1 < uniq.size(); ++i) {
            if (rawSegs.size() >= kMaxSegsPerItem) break;
            const AiPoint2dMm &pa = uniq.at(i);
            const AiPoint2dMm &pb = uniq.at(i + 1);
            const QKey2d q0 = quantize2dMm(pa);
            const QKey2d q1 = quantize2dMm(pb);
            if (q0 == q1) continue;
            const QSegKey2d sk = (q0 < q1) ? QSegKey2d{q0, q1} : QSegKey2d{q1, q0};
            if (seen2d.contains(sk)) continue;
            seen2d.insert(sk);
            rawSegs.append(qMakePair(pa, pb));
        }
    }

    if (rawSegs.isEmpty()) return false;

    // Chain intersection segments into closed 2D loops for true ANSI31 section hatching with island hole exclusion!
    QList<bool> used(rawSegs.size(), false);
    QList<QList<AiPoint2dMm>> closedLoops;
    QList<QList<AiPoint2dMm>> openChains;
    constexpr double kSnapTol = 0.45;
    constexpr double kCloseTol = 1.0;

    for (int startIdx = 0; startIdx < rawSegs.size(); ++startIdx) {
        if (used.at(startIdx)) continue;
        used[startIdx] = true;
        QList<AiPoint2dMm> chain{rawSegs.at(startIdx).first, rawSegs.at(startIdx).second};

        bool grew = true;
        while (grew) {
            grew = false;
            // Try extending tail
            int bestIdx = -1;
            bool bestFlip = false;
            double bestDist = kSnapTol;
            const AiPoint2dMm tail = chain.last();
            for (int j = 0; j < rawSegs.size(); ++j) {
                if (used.at(j)) continue;
                const double d0 = std::hypot(rawSegs.at(j).first.xMm - tail.xMm, rawSegs.at(j).first.yMm - tail.yMm);
                const double d1 = std::hypot(rawSegs.at(j).second.xMm - tail.xMm, rawSegs.at(j).second.yMm - tail.yMm);
                if (d0 < bestDist) { bestDist = d0; bestIdx = j; bestFlip = false; }
                if (d1 < bestDist) { bestDist = d1; bestIdx = j; bestFlip = true; }
            }
            if (bestIdx >= 0) {
                used[bestIdx] = true;
                chain.append(bestFlip ? rawSegs.at(bestIdx).first : rawSegs.at(bestIdx).second);
                grew = true;
                if (chain.size() >= 4 &&
                    std::hypot(chain.first().xMm - chain.last().xMm, chain.first().yMm - chain.last().yMm) <= kSnapTol) {
                    break;
                }
                continue;
            }
            // Try extending head
            const AiPoint2dMm head = chain.first();
            bestIdx = -1; bestDist = kSnapTol;
            for (int j = 0; j < rawSegs.size(); ++j) {
                if (used.at(j)) continue;
                const double d0 = std::hypot(rawSegs.at(j).first.xMm - head.xMm, rawSegs.at(j).first.yMm - head.yMm);
                const double d1 = std::hypot(rawSegs.at(j).second.xMm - head.xMm, rawSegs.at(j).second.yMm - head.yMm);
                if (d1 < bestDist) { bestDist = d1; bestIdx = j; bestFlip = false; }
                if (d0 < bestDist) { bestDist = d0; bestIdx = j; bestFlip = true; }
            }
            if (bestIdx >= 0) {
                used[bestIdx] = true;
                chain.prepend(bestFlip ? rawSegs.at(bestIdx).second : rawSegs.at(bestIdx).first);
                grew = true;
            }
        }

        if (chain.size() >= 3 &&
            std::hypot(chain.first().xMm - chain.last().xMm, chain.first().yMm - chain.last().yMm) <= kCloseTol) {
            if (std::hypot(chain.first().xMm - chain.last().xMm, chain.first().yMm - chain.last().yMm) <= kCloseTol &&
                chain.size() >= 4) {
                chain.removeLast();
            }
            if (chain.size() >= 3 && std::abs(polygonSignedArea2dMm(chain)) > 0.25) {
                closedLoops.append(chain);
            }
        } else {
            openChains.append(chain);
        }
    }

    int emitted = 0;
    if (!closedLoops.isEmpty() && partHatchIdx >= 0) {
        // Classify outer solid contours (even nesting depth) vs inner cavity holes (odd nesting depth)
        const int nLoops = closedLoops.size();
        QList<double> absAreas(nLoops, 0.0);
        for (int i = 0; i < nLoops; ++i) {
            absAreas[i] = std::abs(polygonSignedArea2dMm(closedLoops.at(i)));
        }

        QList<int> parentIdx(nLoops, -1);
        QList<int> depth(nLoops, 0);
        for (int i = 0; i < nLoops; ++i) {
            // Test sample point (first vertex) of loop i inside larger loops
            const AiPoint2dMm sample = closedLoops.at(i).first();
            double bestParentArea = std::numeric_limits<double>::max();
            int enclosingCount = 0;
            for (int j = 0; j < nLoops; ++j) {
                if (i == j || absAreas.at(j) <= absAreas.at(i) + 0.1) continue;
                if (pointInPolygon2dMm(sample, closedLoops.at(j))) {
                    enclosingCount++;
                    if (absAreas.at(j) < bestParentArea) {
                        bestParentArea = absAreas.at(j);
                        parentIdx[i] = j;
                    }
                }
            }
            depth[i] = enclosingCount;
        }

        // GOST 2.306 / ISO 128: alternate 45 deg (0 deg on ANSI31) vs 135 deg (+90 deg on ANSI31)
        // and vary pitch slightly for 3rd/4th touching parts in an assembly!
        const double hatchAngleDeg = (partHatchIdx % 2 == 0) ? 0.0 : 90.0;
        const double hatchScaleMul = ((partHatchIdx / 2) % 2 == 0) ? 1.0 : 0.72;

        for (int i = 0; i < nLoops; ++i) {
            if (depth.at(i) % 2 == 0) {
                // Solid cross-section outer boundary: attach all immediate odd-depth inner cavities as island holes!
                QList<QList<AiPoint2dMm>> holes;
                for (int h = 0; h < nLoops; ++h) {
                    if (depth.at(h) == depth.at(i) + 1 && parentIdx.at(h) == i) {
                        holes.append(closedLoops.at(h));
                    }
                }
                addPolySpecial(scene,
                               QStringLiteral("%1_solid_%2").arg(idPrefix).arg(++emitted),
                               layer,
                               closedLoops.at(i),
                               true,
                               lwMm,
                               color,
                               QStringLiteral("ANSI31"),
                               padMm,
                               QString(),
                               hatchAngleDeg,
                               hatchScaleMul,
                               holes);
            } else {
                // Inner cavity / hole boundary: crisp contour only, NO hatch inside the void!
                addPolySpecial(scene,
                               QStringLiteral("%1_hole_%2").arg(idPrefix).arg(++emitted),
                               layer,
                               closedLoops.at(i),
                               true,
                               lwMm,
                               color,
                               QString(),
                               padMm);
            }
        }
    } else {
        for (const QList<AiPoint2dMm> &lp : closedLoops) {
            addPolySpecial(scene, QStringLiteral("%1_loop_%2").arg(idPrefix).arg(++emitted),
                           layer, lp, true, lwMm, color, QString(), padMm);
        }
    }

    for (const QList<AiPoint2dMm> &oc : openChains) {
        addPolySpecial(scene, QStringLiteral("%1_seg_%2").arg(idPrefix).arg(++emitted),
                       layer, oc, false, lwMm, color, QString(), padMm);
    }
    return emitted > 0;
}

/// Detects circular holes/bosses (face-on) and axisymmetric cylindrical bodies/bores (side-on)
/// on 2D orthographic projections and emits thin dash-dot centerlines & center marks on IR_Осевые
/// extending +2.5 mm in sheet scale (GOST 2.303 / ISO 128).
void emitMechanicalCenterlines(AiLayout2dScene &scene,
                               const SliceModelContext &ctx,
                               const std::function<AiPoint2dMm(const AiVec3d &)> &projectFn,
                               const AiVec3d &viewDirUnit,
                               double scaleDenomHint,
                               double padMm)
{
    if (ctx.isAecBuilding) return;
    const double overshootMm = 2.5 * std::max(0.25, scaleDenomHint);

    struct DetectedCircle3d
    {
        AiVec3d centerMm;
        AiVec3d normalUnit;
        double radiusMm = 0.0;
    };
    QList<DetectedCircle3d> allCircles;

    // 1. Collect circular boundary edge loops on each planar face orientation (Z, X, Y) of every 3D solid
    const AiVec3d kAxes[3] = { {0.0, 0.0, 1.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0} };

    for (const SlicedGeomItem &it : ctx.items) {
        if (!isDrawable(it)) continue;
        const QList<AiFace3d> faces = facesOf(*it.geom);

        for (int axIdx = 0; axIdx < 3; ++axIdx) {
            const AiVec3d axN = kAxes[axIdx];
            const AiVec3d axU = kAxes[(axIdx + 1) % 3];
            const AiVec3d axV = kAxes[(axIdx + 2) % 3];
            auto dot3 = [](const AiVec3d &a, const AiVec3d &b) { return a.x * b.x + a.y * b.y + a.z * b.z; };

            // Collect rim edges lying in planes perpendicular to axN from cylindrical/side wall faces
            // (|dot(fn, axN)| < 0.25). This is 100% immune to BSP cap triangulation T-junctions!
            QMap<qint64, QList<QPair<AiVec3d, AiVec3d>>> planeEdges;
            for (const AiFace3d &f : faces) {
                if (f.vertices.size() < 3) continue;
                QList<AiVec3d> vMm;
                vMm.reserve(f.vertices.size());
                for (const AiVec3d &vm : f.vertices) {
                    vMm.append(AiVec3d{vm.x * kMToMm, vm.y * kMToMm, vm.z * kMToMm});
                }
                bool okN = false;
                const AiVec3d fn = computeFaceUnitNormalMm(vMm, okN);
                if (!okN || std::abs(dot3(fn, axN)) > 0.25) continue;
                const int nv = vMm.size();
                for (int i = 0; i < nv; ++i) {
                    const AiVec3d &p0 = vMm.at(i);
                    const AiVec3d &p1 = vMm.at((i + 1) % nv);
                    const double d0 = dot3(p0, axN);
                    const double d1 = dot3(p1, axN);
                    if (std::abs(d0 - d1) > 0.08) continue; // only rim edges perpendicular to axN
                    const double segLen = std::sqrt((p1.x - p0.x) * (p1.x - p0.x) +
                                                    (p1.y - p0.y) * (p1.y - p0.y) +
                                                    (p1.z - p0.z) * (p1.z - p0.z));
                    if (segLen < 0.05) continue;
                    const qint64 planeKey = qRound64(0.5 * (d0 + d1) * 10.0); // 0.1 mm buckets
                    planeEdges[planeKey].append(qMakePair(p0, p1));
                }
            }

            // On each rim plane, deduplicate rim edges -> chain into closed loops -> fit circle!
            for (auto pIt = planeEdges.constBegin(); pIt != planeEdges.constEnd(); ++pIt) {
                const auto &edges = pIt.value();
                QMap<QEdgeKey3d, QPair<AiVec3d, AiVec3d>> eGeom;
                for (const auto &eg : edges) {
                    const QKey3d k0 = quantize3dMm(eg.first);
                    const QKey3d k1 = quantize3dMm(eg.second);
                    if (k0 == k1) continue;
                    const QEdgeKey3d ek = (k0 < k1) ? QEdgeKey3d{k0, k1} : QEdgeKey3d{k1, k0};
                    if (!eGeom.contains(ek)) eGeom.insert(ek, eg);
                }

                QList<QPair<AiVec3d, AiVec3d>> bEdges = eGeom.values();
                if (bEdges.size() < 8) continue;

                // Chain boundary edges into closed loops
                QList<bool> used(bEdges.size(), false);
                for (int si = 0; si < bEdges.size(); ++si) {
                    if (used.at(si)) continue;
                    used[si] = true;
                    QList<AiVec3d> loop{bEdges.at(si).first, bEdges.at(si).second};
                    bool grew = true;
                    while (grew) {
                        grew = false;
                        const AiVec3d tail = loop.last();
                        for (int j = 0; j < bEdges.size(); ++j) {
                            if (used.at(j)) continue;
                            auto dist = [](const AiVec3d &a, const AiVec3d &b) {
                                return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
                            };
                            if (dist(bEdges.at(j).first, tail) < 0.35) {
                                used[j] = true; loop.append(bEdges.at(j).second); grew = true; break;
                            }
                            if (dist(bEdges.at(j).second, tail) < 0.35) {
                                used[j] = true; loop.append(bEdges.at(j).first); grew = true; break;
                            }
                        }
                    }
                    if (loop.size() < 9) continue; // at least 8 distinct polygon vertices for a circle
                    const AiVec3d &h = loop.first();
                    const AiVec3d &tl = loop.last();
                    if (std::sqrt((h.x - tl.x) * (h.x - tl.x) + (h.y - tl.y) * (h.y - tl.y) + (h.z - tl.z) * (h.z - tl.z)) > 0.6) {
                        continue;
                    }
                    loop.removeLast();

                    // Fit circle in (u, v) plane via bounding-box center (exact for full circles & resilient to non-uniform CSG tessellation)
                    double uMin = 1e18, uMax = -1e18, vMin = 1e18, vMax = -1e18, nSum = 0.0;
                    for (const AiVec3d &p : loop) {
                        const double pu = dot3(p, axU), pv = dot3(p, axV);
                        uMin = std::min(uMin, pu); uMax = std::max(uMax, pu);
                        vMin = std::min(vMin, pv); vMax = std::max(vMax, pv);
                        nSum += dot3(p, axN);
                    }
                    const double spanU = uMax - uMin;
                    const double spanV = vMax - vMin;
                    if (spanU < 3.0 || spanV < 3.0 || std::abs(spanU - spanV) > std::max(1.2, 0.10 * std::max(spanU, spanV))) {
                        continue;
                    }
                    const double cu = 0.5 * (uMin + uMax);
                    const double cv = 0.5 * (vMin + vMax);
                    const double rEst = 0.25 * (spanU + spanV);
                    double maxDev = 0.0;
                    for (const AiVec3d &p : loop) {
                        const double r = std::hypot(dot3(p, axU) - cu, dot3(p, axV) - cv);
                        maxDev = std::max(maxDev, std::abs(r - rEst));
                    }
                    if (maxDev <= std::max(0.45, 0.06 * rEst)) {
                        const double cn = nSum / loop.size();
                        const AiVec3d center3d{
                            axU.x * cu + axV.x * cv + axN.x * cn,
                            axU.y * cu + axV.y * cv + axN.y * cn,
                            axU.z * cu + axV.z * cv + axN.z * cn
                        };
                        allCircles.append(DetectedCircle3d{center3d, axN, rEst});
                    }
                }
            }
        }
    }

    if (allCircles.isEmpty()) return;

    auto dot3 = [](const AiVec3d &a, const AiVec3d &b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    int clSeq = 0;

    // 2A. Face-on circles (circle normal parallel to view direction -> crosshairs with +2.5 mm overshoot)
    struct FaceCircle2d { double cx = 0.0; double cy = 0.0; double r = 0.0; };
    QList<FaceCircle2d> faceCircles;
    for (const DetectedCircle3d &c : allCircles) {
        if (std::abs(dot3(c.normalUnit, viewDirUnit)) < 0.90) continue;
        const AiPoint2dMm p2 = projectFn(c.centerMm);
        bool merged = false;
        for (FaceCircle2d &fc : faceCircles) {
            if (std::hypot(fc.cx - p2.xMm, fc.cy - p2.yMm) < 1.2) {
                fc.r = std::max(fc.r, c.radiusMm);
                merged = true;
                break;
            }
        }
        if (!merged) {
            faceCircles.append(FaceCircle2d{p2.xMm, p2.yMm, c.radiusMm});
        }
    }
    for (const FaceCircle2d &fc : faceCircles) {
        const double arm = fc.r + overshootMm;
        addPolySpecial(scene, QStringLiteral("ifc_cl_h_%1").arg(++clSeq), QStringLiteral("IR_Осевые"),
                       {AiPoint2dMm{fc.cx - arm, fc.cy}, AiPoint2dMm{fc.cx + arm, fc.cy}},
                       false, 0.18, 1, QString(), padMm, QStringLiteral("CENTER"));
        addPolySpecial(scene, QStringLiteral("ifc_cl_v_%1").arg(++clSeq), QStringLiteral("IR_Осевые"),
                       {AiPoint2dMm{fc.cx, fc.cy - arm}, AiPoint2dMm{fc.cx, fc.cy + arm}},
                       false, 0.18, 1, QString(), padMm, QStringLiteral("CENTER"));
    }

    // 2B. Side-viewed cylinders / shafts / through-holes (circle normal perpendicular to view direction -> axis line)
    struct AxisLine2d { AiPoint2dMm a; AiPoint2dMm b; };
    QList<AxisLine2d> sideAxes;
    for (int i = 0; i < allCircles.size(); ++i) {
        const DetectedCircle3d &ci = allCircles.at(i);
        if (std::abs(dot3(ci.normalUnit, viewDirUnit)) > 0.20) continue;
        // Find all circles coaxial with ci along ci.normalUnit
        const AiPoint2dMm pi2 = projectFn(ci.centerMm);
        const AiVec3d stepPt{ci.centerMm.x + ci.normalUnit.x, ci.centerMm.y + ci.normalUnit.y, ci.centerMm.z + ci.normalUnit.z};
        const AiPoint2dMm pStep = projectFn(stepPt);
        double dirX = pStep.xMm - pi2.xMm;
        double dirY = pStep.yMm - pi2.yMm;
        const double dLen = std::hypot(dirX, dirY);
        if (dLen < 1e-6) continue;
        dirX /= dLen; dirY /= dLen;
        const double perp = -dirY * pi2.xMm + dirX * pi2.yMm;

        double sMin = dirX * pi2.xMm + dirY * pi2.yMm;
        double sMax = sMin;
        for (int j = 0; j < allCircles.size(); ++j) {
            const DetectedCircle3d &cj = allCircles.at(j);
            if (std::abs(dot3(ci.normalUnit, cj.normalUnit)) < 0.95) continue;
            const AiPoint2dMm pj2 = projectFn(cj.centerMm);
            const double perpJ = -dirY * pj2.xMm + dirX * pj2.yMm;
            if (std::abs(perpJ - perp) > 1.2) continue;
            const double sj = dirX * pj2.xMm + dirY * pj2.yMm;
            sMin = std::min(sMin, sj);
            sMax = std::max(sMax, sj);
        }
        if (sMax - sMin < 2.0) continue;

        const double s0 = sMin - overshootMm;
        const double s1 = sMax + overshootMm;
        const AiPoint2dMm pa{dirX * s0 - dirY * perp, dirY * s0 + dirX * perp};
        const AiPoint2dMm pb{dirX * s1 - dirY * perp, dirY * s1 + dirX * perp};

        bool dup = false;
        for (AxisLine2d &ex : sideAxes) {
            if ((std::hypot(ex.a.xMm - pa.xMm, ex.a.yMm - pa.yMm) < 1.5 &&
                 std::hypot(ex.b.xMm - pb.xMm, ex.b.yMm - pb.yMm) < 1.5) ||
                (std::hypot(ex.a.xMm - pb.xMm, ex.a.yMm - pb.yMm) < 1.5 &&
                 std::hypot(ex.b.xMm - pa.xMm, ex.b.yMm - pa.yMm) < 1.5)) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            sideAxes.append(AxisLine2d{pa, pb});
        }
    }

    for (const AxisLine2d &ax : sideAxes) {
        addPolySpecial(scene, QStringLiteral("ifc_cl_ax_%1").arg(++clSeq), QStringLiteral("IR_Осевые"),
                       {ax.a, ax.b}, false, 0.18, 1, QString(), padMm, QStringLiteral("CENTER"));
    }
}

void addLevelMarkRight(AiLayout2dScene &scene,
                       const QString &key,
                       double anchorU,
                       double zMm,
                       double levelMm,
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
        {QStringLiteral("level"), formatElevLabel(levelMm, profileId)}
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

/// Part of the surface on the side of the plane the normal looks to.
AiSolid::Faces facesBeyond(const AiSolid::Faces &faces, const AiVec3d &originMm, const AiVec3d &normal)
{
    const AiVec3d origin = AiSolid::mul(originMm, 1.0 / kMToMm);
    AiSolid::Faces out;
    for (const AiFace3d &f : faces) {
        AiFace3d part;
        part.normal = f.normal;
        const int n = f.vertices.size();
        for (int i = 0; i < n; ++i) {
            const AiVec3d &p = f.vertices.at(i), &q = f.vertices.at((i + 1) % n);
            const double dp = AiSolid::dot(AiSolid::sub(p, origin), normal), dq = AiSolid::dot(AiSolid::sub(q, origin), normal);
            if (dp >= 0.0) part.vertices.append(p);
            if ((dp > 0.0 && dq < 0.0) || (dp < 0.0 && dq > 0.0)) {
                part.vertices.append(AiSolid::add(p, AiSolid::mul(AiSolid::sub(q, p), dp / (dp - dq))));
            }
        }
        if (part.vertices.size() >= 3) out.append(part);
    }
    return out;
}

AiPoint2dMm projectXY(const AiVec3d &p) { return AiPoint2dMm{p.x, p.y}; }

QString systemsLayer(const QString &cls)
{
    if (cls == QLatin1String("IFCDISTRIBUTIONELEMENT")) return QStringLiteral("IR_ЭОМ");
    for (const char *mark : {"CABLE", "ELECTRIC", "LIGHT", "LAMP", "OUTLET", "SWITCHING", "PROTECTIVE", "JUNCTIONBOX", "DISTRIBUTIONBOARD"}) {
        if (cls.contains(QLatin1String(mark))) return QStringLiteral("IR_ЭОМ");
    }
    return QStringLiteral("IR_Инженерные_сети");
}

QString elementLayer(const QString &cls, const QString &fallback)
{
    if (cls == QLatin1String("IFCWINDOW")) return QStringLiteral("IR_Окна");
    if (cls == QLatin1String("IFCDOOR")) return QStringLiteral("IR_Двери");
    if (cls.startsWith(QLatin1String("IFCSLAB"))) return QStringLiteral("IR_Перекрытия");
    if (cls == QLatin1String("IFCROOF")) return QStringLiteral("IR_Кровля");
    if (aiIfcClassKind(cls) == AiIfcClassKind::Distribution) return systemsLayer(cls);
    return fallback;
}

bool isWallClass(const QString &cls)
{
    return cls.startsWith(QLatin1String("IFCWALL"));
}

QString axisLetter(int index, const QString &profileId)
{
    // GOST R 21.101: without Ё, З, Й, О, Х, Ц, Ч, Щ, Ъ, Ы, Ь; ISO 128 / ASME: without I and O.
    const QString letters = AiDomainGuide::normalizeStandardsProfileId(profileId) == QLatin1String("RU_GOST")
        ? QStringLiteral("АБВГДЕЖИКЛМНПРСТУФШЭЮЯ")
        : QStringLiteral("ABCDEFGHJKLMNPQRSTUVWXYZ");
    const int n = letters.size();
    return QString(index / n + 1, letters.at(index % n));
}

/// Building axes from the walls and columns of the whole model, so an axis has one name on every sheet.
void findBuildingAxes(SliceModelContext &ctx)
{
    struct Body { AiRectMm rect; bool alongX; };
    double thickest = 0.0;
    struct Axis { bool acrossX; Station at; double thickness; };
    QList<Axis> axes;
    QList<Body> bodies;
    QList<Station> xs, ys;
    for (const SlicedGeomItem &it : ctx.items) {
        const QString &cls = it.indexElem->ifcClass;
        const bool column = cls.startsWith(QLatin1String("IFCCOLUMN"));
        if (!isWallClass(cls) && !column) continue;
        const AiVec3d at{0.0, 0.0, 0.5 * (it.minZMm + it.maxZMm)};
        const QList<Region2d> regions = cutRegionsMm(*it.geom, at, AiVec3d{0.0, 0.0, 1.0}, projectXY);
        if (regions.isEmpty()) continue;
        for (const Region2d &r : regions) {
            const AiRectMm b = boundsOfPoints(r.outer);
            if (!ctx.wallsMm.isValid()) ctx.wallsMm = b;
            ctx.wallsMm = AiRectMm{std::min(ctx.wallsMm.minX, b.minX), std::min(ctx.wallsMm.minY, b.minY),
                                   std::max(ctx.wallsMm.maxX, b.maxX), std::max(ctx.wallsMm.maxY, b.maxY)};
        }
        if (column) {
            const AiRectMm b = boundsOfPoints(regions.first().outer);
            axes.append(Axis{true, Station{0.5 * (b.minX + b.maxX), regions.first().areaMm2}, 1e9});
            axes.append(Axis{false, Station{0.5 * (b.minY + b.maxY), regions.first().areaMm2}, 1e9});
            continue;
        }
        const WallStrip s = wallStripOf(regions);
        if (!s.ok || std::min(std::abs(s.dirX), std::abs(s.dirY)) > 1e-4) continue;
        const double weight = (s.u1 - s.u0) * (s.v1 - s.v0);
        const AiPoint2dMm a = s.at(s.u0, 0.5 * (s.v0 + s.v1)), b = s.at(s.u1, 0.5 * (s.v0 + s.v1));
        const bool alongX = s.dirY == 0.0 || std::abs(s.dirX) > 0.5;
        axes.append(Axis{!alongX, Station{alongX ? 0.5 * (a.yMm + b.yMm) : 0.5 * (a.xMm + b.xMm), weight}, s.v1 - s.v0});
        thickest = std::max(thickest, s.v1 - s.v0);
        const QList<AiPoint2dMm> corners{s.at(s.u0, s.v0), s.at(s.u0, s.v1), s.at(s.u1, s.v0), s.at(s.u1, s.v1)};
        bodies.append(Body{boundsOfPoints(corners), alongX});
    }
    // Lining and thin partitions get no axis when the building has proper walls.
    const double axisFromMm = std::min(80.0, thickest);
    for (const Axis &a : axes) {
        if (a.thickness >= axisFromMm) (a.acrossX ? xs : ys).append(a.at);
    }
    ctx.axesXMm = pickStationsMm(xs, 65.0, 5.0);
    ctx.axesYMm = pickStationsMm(ys, 65.0, 5.0);
    // An end of a wall that does not meet a crossing wall is a place to measure to as well.
    for (const Body &w : bodies) {
        for (int end = 0; end < 2; ++end) {
            const double x = w.alongX ? (end ? w.rect.maxX : w.rect.minX) : 0.5 * (w.rect.minX + w.rect.maxX);
            const double y = w.alongX ? 0.5 * (w.rect.minY + w.rect.maxY) : (end ? w.rect.maxY : w.rect.minY);
            bool meets = false;
            for (const Body &o : bodies) {
                if (o.alongX == w.alongX) continue;
                const double reach = 0.5 * std::min(w.rect.widthMm(), w.rect.depthMm()) + 5.0;
                meets = meets || (x >= o.rect.minX - reach && x <= o.rect.maxX + reach && y >= o.rect.minY - reach && y <= o.rect.maxY + reach);
            }
            if (!meets) (w.alongX ? xs : ys).append(Station{w.alongX ? x : y, 0.0});
        }
    }
    ctx.dimsXMm = pickStationsMm(xs, 65.0, 5.0);
    ctx.dimsYMm = pickStationsMm(ys, 65.0, 5.0);
}

/// Stations for the dimensions of a building, or its outside when there are fewer than two of them.
QList<double> buildingStations(const QList<double> &stations, double lo, double hi)
{
    if (stations.size() >= 2) return stations;
    return hi - lo > 5.0 ? QList<double>{std::round(lo * 10.0) * 0.1, std::round(hi * 10.0) * 0.1} : QList<double>{};
}

/// Cut of an element without a closed body: the lines where the surface meets the plane.
bool addOpenSurfaceCut(const SliceModelContext &ctx, AiLayout2dScene &scene, const SlicedGeomItem &it, const QString &id,
                       const QString &layer, const AiVec3d &normal, double planeDMm, const ProjectFn &projectFn, double padMm, int partHatchIdx = -1)
{
    if (it.geom->hasSolid) return false;
    if (!it.geom->surfaceFaces.isEmpty()) {
        return sliceItemFacesByPlane(ctx, scene, it, id, layer, normal, planeDMm, projectFn, 0.30, 7, padMm, partHatchIdx);
    }
    return false;
}

QString areaText(double areaM2, const QString &profileId)
{
    if (areaM2 <= 0.0) return QStringLiteral("—");
    QString t = QString::number(areaM2, 'f', 1);
    if (AiDomainGuide::normalizeStandardsProfileId(profileId) == QLatin1String("RU_GOST")) t.replace(QLatin1Char('.'), QLatin1Char(','));
    return t;
}

/// Middle of the widest place of a room: the centre of the bounding box of an L-shaped room may be outside it.
AiPoint2dMm labelPoint(const Region2d &room)
{
    const AiRectMm b = boundsOfPoints(room.outer);
    AiPoint2dMm best{0.5 * (b.minX + b.maxX), 0.5 * (b.minY + b.maxY)};
    double bestWidth = 0.0;
    for (int step : {5, 4, 6, 3, 7, 2, 8, 1, 9}) {
        const double y = b.minY + b.depthMm() * step * 0.1 + 0.013;
        QList<double> xs;
        QList<QList<AiPoint2dMm>> rings{room.outer};
        rings.append(room.holes);
        for (const QList<AiPoint2dMm> &ring : rings) {
            for (int i = 0; i < ring.size(); ++i) {
                const AiPoint2dMm &p = ring.at(i), &q = ring.at((i + 1) % ring.size());
                if ((p.yMm > y) != (q.yMm > y)) xs.append(p.xMm + (q.xMm - p.xMm) * (y - p.yMm) / (q.yMm - p.yMm));
            }
        }
        std::sort(xs.begin(), xs.end());
        for (int i = 0; i + 1 < xs.size(); i += 2) {
            if (xs.at(i + 1) - xs.at(i) > bestWidth * 1.1) {
                bestWidth = xs.at(i + 1) - xs.at(i);
                best = AiPoint2dMm{0.5 * (xs.at(i) + xs.at(i + 1)), y};
            }
        }
    }
    return best;
}

/// Levels of a building for the vertical dimensions: storeys first, then the top and the bottom of the model.
QList<Station> levelStations(const SliceModelContext &ctx)
{
    QList<Station> z{Station{ctx.minZMm, 1.0}, Station{ctx.maxZMm, 1.0}};
    for (double ez : ctx.storeyElevsMm) z.append(Station{ez, 2.0});
    return z;
}

void addLevelMarks(const SliceModelContext &ctx, const AiIfcSliceOptions &opts, AiLayout2dScene &scene,
                   const QList<double> &zStations, double uMax, const QString &key)
{
    const QString profId = AiDomainGuide::normalizeStandardsProfileId(opts.standardsProfile);
    double prevZ = -1e9;
    bool stag = false;
    for (int i = 0; i < zStations.size(); ++i) {
        const double z = zStations.at(i);
        stag = (i > 0 && std::abs(z - prevZ) < 1100.0) ? !stag : false;
        prevZ = z;
        addLevelMarkRight(scene, QStringLiteral("%1_%2").arg(key).arg(i), uMax, z, z - ctx.levelZeroMm, stag, profId);
    }
}

/// Building axes that cross the view, with the names they have on the plans.
void addAxesAcross(const SliceModelContext &ctx, const AiIfcSliceOptions &opts, bool alongX,
                   const std::function<double(double)> &mapU, AiLayout2dScene &scene)
{
    const QList<double> &axes = alongX ? ctx.axesXMm : ctx.axesYMm;
    for (int i = 0; i < axes.size(); ++i) {
        const QString lbl = alongX ? QString::number(i + 1) : axisLetter(i, opts.standardsProfile);
        scene.datumGrid.xAxes.append(AiDatumLine2d{lbl, mapU(axes.at(i)), lbl});
    }
    std::sort(scene.datumGrid.xAxes.begin(), scene.datumGrid.xAxes.end(), [](const AiDatumLine2d &a, const AiDatumLine2d &b) {
        return a.coordMm < b.coordMm;
    });
}

bool stopped(QString *errOut)
{
    if (!AiToolCancellation::isCancelled()) return false;
    if (errOut) *errOut = QStringLiteral("Нарезка IFC остановлена пользователем.");
    return true;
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

        // No building or site is larger than a million kilometres; NaN fails the comparison too.
        const AiAabb3d &box = g->worldBounds;
        const double far1 = 1e9;
        if (!(std::abs(box.min.x) < far1 && std::abs(box.min.y) < far1 && std::abs(box.min.z) < far1 &&
              std::abs(box.max.x) < far1 && std::abs(box.max.y) < far1 && std::abs(box.max.z) < far1)) {
            if (errOut) {
                *errOut = QStringLiteral("Файл IFC повреждён: у элемента #%1 «%2» (%3) недопустимые координаты или размеры. Виды не построены.")
                              .arg(el.address.stepId).arg(el.name, el.ifcClass);
            }
            return false;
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
            *errOut = QStringLiteral("В IFC-модели нет элементов с читаемой 3D-геометрией: её нет или она повреждена. Виды не построены.");
        }
        return false;
    }

    for (const AiIfcIndexedStorey &st : ctx.index.indexedStoreys()) {
        ctx.storeyNamesSorted.append(st.name);
        ctx.storeyElevsMm.append(st.worldZM * kMToMm);
        if (ctx.storeyElevsMm.size() == 1) ctx.levelZeroMm = (st.worldZM - st.elevationM) * kMToMm;
    }
    if (ctx.storeyElevsMm.isEmpty()) {
        ctx.storeyElevsMm.append(std::round(ctx.minZMm));
        ctx.storeyNamesSorted.append(QStringLiteral("Этаж 1"));
    }

    ctx.maxExtentMm = std::max({ctx.maxXMm - ctx.minXMm, ctx.maxYMm - ctx.minYMm, ctx.maxZMm - ctx.minZMm});
    bool hasArchClass = false;
    for (const SlicedGeomItem &it : ctx.items) {
        const QString &cls = it.indexElem->ifcClass;
        if (cls.startsWith(QLatin1String("IFCWALL")) ||
            cls == QLatin1String("IFCSLAB") ||
            cls == QLatin1String("IFCROOF") ||
            cls == QLatin1String("IFCSPACE") ||
            cls == QLatin1String("IFCDOOR") ||
            cls == QLatin1String("IFCWINDOW") ||
            cls == QLatin1String("IFCSTAIR") ||
            cls == QLatin1String("IFCSTAIRFLIGHT") ||
            cls == QLatin1String("IFCCURTAINWALL")) {
            hasArchClass = true;
            break;
        }
    }
    ctx.isAecBuilding = hasArchClass || (ctx.maxExtentMm >= 2000.0);
    ctx.groundZMm = ctx.isAecBuilding
        ? std::min(ctx.minZMm, ctx.storeyElevsMm.first() - 300.0)
        : ctx.minZMm;
    if (ctx.isAecBuilding) findBuildingAxes(ctx);
    return true;
}

bool buildTopProjectionScene(const SliceModelContext &ctx,
                             const AiIfcSliceOptions &opts,
                             int sheetNum,
                             AiLayout2dScene &sceneOut,
                             int &slicedCountOut,
                             QString *errOut)
{
    slicedCountOut = 0;
    const double padMm = ctx.isAecBuilding ? 25.0 : 0.5;
    const double minSpanMm = ctx.isAecBuilding ? 10.0 : 0.05;
    const double partTolMm = std::max(0.5, ctx.maxExtentMm * 0.015);

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.bubblesBothSides = false;

    QList<Station> rawXStations{Station{ctx.minXMm, 0.0}, Station{ctx.maxXMm, 0.0}};
    QList<Station> rawYStations{Station{ctx.minYMm, 0.0}, Station{ctx.maxYMm, 0.0}};
    int seq = 0;

    const bool emitHidden = opts.hasIncludeHiddenLines ? opts.includeHiddenLines : (!ctx.isAecBuilding);
    auto topProjFn = [](const AiVec3d &p) { return AiPoint2dMm{p.x, p.y}; };
    const AiVec3d topViewDir{0.0, 0.0, 1.0};
    const HlrOccluderBvh topHlr = HlrOccluderBvh::buildFromScene(ctx, topProjFn, topViewDir);
    QSet<QSegKey2d> topVisSeen;

    for (const SlicedGeomItem &it : ctx.items) {
        if (stopped(errOut)) return false;
        if (!isDrawable(it)) continue;
        if (it.maxXMm - it.minXMm < minSpanMm && it.maxYMm - it.minYMm < minSpanMm) continue;
        const AiSolid::Faces faces = facesOf(*it.geom);
        if (faces.isEmpty()) {
            ctx.note(ctx.notDrawn, it);
            continue;
        }
        projectItemFacesTo2d(ctx, sceneOut, it, faces, QStringLiteral("ifc_top_%1").arg(++seq), QStringLiteral("IR_Элементы"),
                             topProjFn, topViewDir, 0.25, 7, padMm, &topHlr, emitHidden, &topVisSeen);
        rawXStations << Station{it.minXMm, 0.0} << Station{it.maxXMm, 0.0};
        rawYStations << Station{it.minYMm, 0.0} << Station{it.maxYMm, 0.0};
        slicedCountOut++;
    }

    if (slicedCountOut == 0) {
        if (errOut) {
            *errOut = QStringLiteral("Вид сверху не содержит видимых 3D-элементов.");
        }
        return false;
    }

    if (!ctx.isAecBuilding) {
        const double scHint = (opts.requestedScaleDenom > 0.0)
            ? opts.requestedScaleDenom
            : std::max(1.0, std::ceil(ctx.maxExtentMm / 120.0));
        emitMechanicalCenterlines(sceneOut, ctx, topProjFn, topViewDir, scHint, padMm);
    }

    const QList<double> xStations = ctx.isAecBuilding ? buildingStations(ctx.dimsXMm, ctx.minXMm, ctx.maxXMm)
                                                      : pickStationsMm(rawXStations, partTolMm, partTolMm * 0.1);
    const QList<double> yStations = ctx.isAecBuilding ? buildingStations(ctx.dimsYMm, ctx.minYMm, ctx.maxYMm)
                                                      : pickStationsMm(rawYStations, partTolMm, partTolMm * 0.1);
    addExteriorHorizDims(sceneOut, xStations, QStringLiteral("top_x"));
    addExteriorVertDims(sceneOut, yStations, QStringLiteral("top_y"));

    populateSheetMeta(ctx, opts, QStringLiteral("Вид сверху (из 3D)"), QStringLiteral("Вид сверху"), sheetNum, sceneOut.sheet);
    return AiLayout2dEngine::compose(sceneOut, nullptr, errOut);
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
    double cutZMm = storeyZMm + 1200.0;
    if (opts.hasPlanCutHeightM) {
        cutZMm = storeyZMm + opts.planCutHeightAboveStoreyM * kMToMm;
    } else if (!ctx.isAecBuilding) {
        cutZMm = (ctx.minZMm + ctx.maxZMm) * 0.5;
    }
    const double minSpanMm = ctx.isAecBuilding ? 10.0 : 0.05;
    const double padMm = ctx.isAecBuilding ? 25.0 : 0.5;
    const double storeyTopMm = (storeyIdx + 1 < ctx.storeyElevsMm.size())
        ? ctx.storeyElevsMm.at(storeyIdx + 1)
        : (storeyZMm + 4000.0);
    const AiVec3d cutPoint{0.0, 0.0, cutZMm};
    const AiVec3d up{0.0, 0.0, 1.0};

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.bubblesBothSides = true;

    QList<Station> rawX, rawY; // machine parts only
    QHash<QString, QList<QList<AiPoint2dMm>>> wallOutlines;
    QSet<int> markedFillers;
    QList<QStringList> roomTableRows;
    int elemSeq = 0;

    const auto onStorey = [&](const SlicedGeomItem &it) {
        if (!it.indexElem->storeyName.isEmpty()) return it.indexElem->storeyName.compare(storeyLabel, Qt::CaseInsensitive) == 0;
        return it.maxZMm > storeyZMm + 50.0 && it.minZMm < storeyTopMm - 50.0;
    };
    // Visible edges seen from above.
    const auto drawFromAbove = [&](const SlicedGeomItem &it, const AiSolid::Faces &faces, const QString &id, const QString &layer, bool hidden) {
        const HlrOccluderBvh hlr = HlrOccluderBvh::build(ctx, {faces}, projectXY, up);
        return projectItemFacesTo2d(ctx, sceneOut, it, faces, id, layer, projectXY, up, 0.25, 7, padMm, &hlr, hidden);
    };

    // Doors and windows go last: most of them are marks in the openings of the walls.
    QList<const SlicedGeomItem *> order;
    for (const SlicedGeomItem &it : ctx.items) order.append(&it);
    std::stable_partition(order.begin(), order.end(), [](const SlicedGeomItem *it) {
        return it->indexElem->ifcClass != QLatin1String("IFCWINDOW") && it->indexElem->ifcClass != QLatin1String("IFCDOOR");
    });

    for (const SlicedGeomItem *itp : order) {
        if (stopped(errOut)) return false;
        const SlicedGeomItem &it = *itp;
        const QString &cls = it.indexElem->ifcClass;

        if (cls == QLatin1String("IFCSPACE")) {
            const bool cut = cutZMm >= it.minZMm && cutZMm <= it.maxZMm;
            if (!(it.indexElem->storeyName.isEmpty() ? cut : onStorey(it))) continue;

            const AiVec3d at{0.0, 0.0, cut ? cutZMm : 0.5 * (it.minZMm + it.maxZMm)};
            const QList<Region2d> regions = cutRegionsMm(*it.geom, at, up, projectXY);
            double areaM2 = it.indexElem->areaM2;
            AiPoint2dMm pos{(it.minXMm + it.maxXMm) * 0.5, (it.minYMm + it.maxYMm) * 0.5};
            if (!regions.isEmpty()) {
                const Region2d &largest = *std::max_element(regions.cbegin(), regions.cend(), [](const Region2d &a, const Region2d &b) {
                    return a.areaMm2 < b.areaMm2;
                });
                pos = labelPoint(largest);
                if (areaM2 <= 0.0) {
                    for (const Region2d &r : regions) areaM2 += r.areaMm2 * 1e-6;
                }
            }
            if (areaM2 <= 0.0) ctx.note(ctx.roomsWithoutArea, it);
            // Name is the number and LongName the name of a room; some programs write the name into Name.
            QString num = it.indexElem->name.trimmed();
            QString rname = it.indexElem->longName.trimmed();
            if (rname.isEmpty()) {
                rname = num.isEmpty() ? QStringLiteral("Помещение") : num;
                if (num.size() > 6) num.clear();
            }

            AiAnnotationItem2d ann;
            ann.id = QStringLiteral("ifc_room_%1").arg(it.indexElem->address.stepId);
            ann.text = rname;
            ann.meta = QJsonObject{{QStringLiteral("number"), num}, {QStringLiteral("name"), rname}, {QStringLiteral("area_str"), areaText(areaM2, opts.standardsProfile)}};
            ann.style = QStringLiteral("room_tag");
            ann.layer = QStringLiteral("IR_Помещения");
            ann.preferredPosMm = pos;
            ann.confinementBoundsMm = AiRectMm{it.minXMm, it.minYMm, it.maxXMm, it.maxYMm};
            ann.hasConfinement = true;
            ann.textHeightPaperMm = 2.4;
            sceneOut.annotations.append(ann);

            roomTableRows.append(QStringList{num, rname, areaText(areaM2, opts.standardsProfile)});
            slicedCountOut++;
            continue;
        }
        if (!isDrawable(it)) continue;

        const bool filler = cls == QLatin1String("IFCWINDOW") || cls == QLatin1String("IFCDOOR");
        if (filler && markedFillers.contains(it.indexElem->address.stepId)) {
            slicedCountOut++;
            continue;
        }
        const bool stairs = cls.startsWith(QLatin1String("IFCSTAIR")) || cls.startsWith(QLatin1String("IFCRAMP"));
        const bool systems = aiIfcClassKind(cls) == AiIfcClassKind::Distribution;
        const bool showsUncut = ctx.isAecBuilding && (stairs || systems) && onStorey(it);
        const bool nearCut = it.minZMm <= cutZMm && it.maxZMm >= cutZMm;
        if (!nearCut && !showsUncut) continue;
        if (!ctx.isAecBuilding && (it.maxXMm - it.minXMm < minSpanMm || it.maxYMm - it.minYMm < minSpanMm)) continue;

        const QString id = QStringLiteral("ifc_plan_%1").arg(++elemSeq);
        const QList<Region2d> regions = nearCut ? cutRegionsMm(*it.geom, cutPoint, up, projectXY) : QList<Region2d>{};
        bool drawn = false;

        if (ctx.isAecBuilding && isWallClass(cls)) {
            const WallStrip strip = wallStripOf(regions);
            if (strip.ok) {
                AiBoundaryElement2d bw;
                bw.id = QStringLiteral("ifc_wall_%1").arg(elemSeq);
                bw.kind = QStringLiteral("segment");
                bw.thicknessMm = strip.v1 - strip.v0;
                bw.layer = (bw.thicknessMm >= 280.0) ? QStringLiteral("IR_Стены_Наруж") : QStringLiteral("IR_Стены_Несущ");
                bw.hatchPattern = QStringLiteral("ANSI31");
                bw.hatchLayer = QStringLiteral("IR_Штриховка");
                bw.startMm = strip.at(strip.u0, 0.5 * (strip.v0 + strip.v1));
                bw.endMm = strip.at(strip.u1, 0.5 * (strip.v0 + strip.v1));
                for (const QPair<double, double> &gap : strip.gaps) {
                    AiBoundaryCutout2d cut;
                    cut.id = QStringLiteral("cut_%1").arg(bw.cutouts.size() + 1);
                    cut.kind = QStringLiteral("opening");
                    cut.offsetMm = gap.first - strip.u0;
                    cut.widthMm = gap.second - gap.first;
                    for (const AiIfcGeometryOpeningCut &op : it.geom->openings) {
                        const double cx = 0.5 * (op.worldBox.min.x + op.worldBox.max.x) * kMToMm;
                        const double cy = 0.5 * (op.worldBox.min.y + op.worldBox.max.y) * kMToMm;
                        const double u = strip.u(cx, cy);
                        if (u < gap.first || u > gap.second || cutZMm < op.worldBox.min.z * kMToMm || cutZMm > op.worldBox.max.z * kMToMm) continue;
                        if (!op.openingGlobalId.isEmpty()) cut.id = op.openingGlobalId;
                        for (const SlicedGeomItem &fl : ctx.openingsFillers) {
                            if (!fl.indexElem->filledByIds.contains(op.openingStepId)) continue;
                            cut.kind = (fl.indexElem->ifcClass == QLatin1String("IFCDOOR")) ? QStringLiteral("door") : QStringLiteral("window");
                            cut.mark = fl.indexElem->tag;
                            markedFillers.insert(fl.indexElem->address.stepId);
                        }
                        break;
                    }
                    bw.cutouts.append(cut);
                }
                for (const Region2d &r : regions) wallOutlines[bw.id].append(r.outer);
                sceneOut.boundaries.append(bw);
                drawn = true;
            }
        }
        if (!drawn && !regions.isEmpty()) {
            const QString layer = isWallClass(cls) || cls == QLatin1String("IFCCURTAINWALL")
                ? QStringLiteral("IR_Стены_Несущ")
                : elementLayer(cls, QStringLiteral("IR_Элементы"));
            for (int r = 0; r < regions.size(); ++r) {
                const QString rid = QStringLiteral("%1_%2").arg(id).arg(r + 1);
                if (ctx.isAecBuilding && !filler) {
                    addCutRegion(sceneOut, rid, layer, regions.at(r), padMm);
                    continue;
                }
                QList<QList<AiPoint2dMm>> rings{regions.at(r).outer};
                rings.append(regions.at(r).holes);
                for (int k = 0; k < rings.size(); ++k) {
                    addPolySpecial(sceneOut, QStringLiteral("%1_%2").arg(rid).arg(k + 1), layer, rings.at(k), true, 0.30, 7, QString(), padMm);
                }
            }
            drawn = true;
        }
        if (nearCut && !drawn) {
            drawn = addOpenSurfaceCut(ctx, sceneOut, it, id, elementLayer(cls, QStringLiteral("IR_Элементы")), up, cutZMm, projectXY, padMm);
        }
        if (showsUncut) {
            // Steps are seen up to the cut, pipes and ducts of the storey over the whole height.
            const AiSolid::Faces faces = stairs ? facesBeyond(facesOf(*it.geom), cutPoint, AiVec3d{0.0, 0.0, -1.0}) : facesOf(*it.geom);
            if (stairs || !drawn) {
                const QString layer = stairs ? QStringLiteral("IR_Лестницы") : systemsLayer(cls);
                drawn = drawFromAbove(it, faces, id + QStringLiteral("_top"), layer, false) || drawn;
            }
        } else if (!drawn && !ctx.isAecBuilding) {
            const bool emitHidden = opts.hasIncludeHiddenLines ? opts.includeHiddenLines : true;
            drawn = drawFromAbove(it, facesOf(*it.geom), id, QStringLiteral("IR_Элементы"), emitHidden);
        }
        if (!drawn) {
            if (nearCut && facesOf(*it.geom).isEmpty()) ctx.note(ctx.notDrawn, it);
            continue;
        }
        if (!ctx.isAecBuilding) {
            rawX << Station{it.minXMm, 0.0} << Station{it.maxXMm, 0.0};
            rawY << Station{it.minYMm, 0.0} << Station{it.maxYMm, 0.0};
        }
        slicedCountOut++;
    }

    if (slicedCountOut == 0) {
        if (errOut) {
            *errOut = ctx.isAecBuilding
                ? QStringLiteral("Сечение плана по этажу '%1' (отм. cut=%2 м) не пересекло ни одного элемента.")
                      .arg(storeyLabel, QString::number(cutZMm * 0.001, 'f', 2))
                : QStringLiteral("Горизонтальное сечение (отм. cut=%1 мм) не пересекло ни одного элемента.")
                      .arg(cutZMm, 0, 'f', 2);
        }
        return false;
    }

    const double partTolMm = std::max(0.5, ctx.maxExtentMm * 0.015);
    if (ctx.isAecBuilding) {
        for (int i = 0; i < ctx.axesXMm.size(); ++i) {
            const QString lbl = QString::number(i + 1);
            sceneOut.datumGrid.xAxes.append(AiDatumLine2d{lbl, ctx.axesXMm.at(i), lbl});
        }
        for (int i = 0; i < ctx.axesYMm.size(); ++i) {
            const QString lbl = axisLetter(i, opts.standardsProfile);
            sceneOut.datumGrid.yAxes.append(AiDatumLine2d{lbl, ctx.axesYMm.at(i), lbl});
        }
    }
    addExteriorHorizDims(sceneOut, ctx.isAecBuilding ? buildingStations(ctx.dimsXMm, ctx.minXMm, ctx.maxXMm)
                                                     : pickStationsMm(rawX, partTolMm, partTolMm * 0.1), QStringLiteral("plan_x"));
    addExteriorVertDims(sceneOut, ctx.isAecBuilding ? buildingStations(ctx.dimsYMm, ctx.minYMm, ctx.maxYMm)
                                                    : pickStationsMm(rawY, partTolMm, partTolMm * 0.1), QStringLiteral("plan_y"));

    if (!roomTableRows.isEmpty()) {
        AiSheetTable2d tbl;
        tbl.title = QStringLiteral("Экспликация помещений");
        tbl.headers = QStringList{QStringLiteral("№"), QStringLiteral("Наименование"), QStringLiteral("S, м²")};
        tbl.colWidthsMm = QList<double>{16.0, 48.0, 18.0};
        tbl.rows = roomTableRows;
        tbl.dock = QStringLiteral("top_right");
        sceneOut.sheetTables.append(tbl);
    }

    const double cutAboveM = opts.hasPlanCutHeightM ? opts.planCutHeightAboveStoreyM : 1.2;
    const QString title = ctx.isAecBuilding
        ? QStringLiteral("План (%1, разрез %2 м)")
              .arg(storeyLabel, (cutAboveM < 0.0 ? QStringLiteral("-") : QStringLiteral("+")) + QString::number(std::abs(cutAboveM), 'f', 1))
        : QStringLiteral("Сечение Z=%1 мм (из 3D)").arg(cutZMm, 0, 'f', 1);
    const QString shName = ctx.isAecBuilding ? QStringLiteral("План %1").arg(storeyLabel) : QStringLiteral("Сечение Z");
    populateSheetMeta(ctx, opts, title, shName, sheetNum, sceneOut.sheet);
    if (!AiLayout2dEngine::compose(sceneOut, nullptr, errOut)) return false;
    // The layout joins the ends of drawn walls; here the outlines are known from the model.
    for (AiBoundaryElement2d &b : sceneOut.boundaries) {
        if (wallOutlines.contains(b.id)) b.resolvedPolygonsMm = wallOutlines.value(b.id);
    }
    return true;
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
        // Trees, roads or survey marks around the building must not pull the section out of it.
        if (ctx.isAecBuilding && ctx.wallsMm.isValid()) {
            cutCoordMm = alongX ? 0.5 * (ctx.wallsMm.minY + ctx.wallsMm.maxY) : 0.5 * (ctx.wallsMm.minX + ctx.wallsMm.maxX);
        }
        for (const SlicedGeomItem &it : ctx.items) {
            if (stopped(errOut)) return false;
            if (it.indexElem->ifcClass.startsWith(QLatin1String("IFCSTAIR"))) {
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

    const double minSpanMm = ctx.isAecBuilding ? 10.0 : 0.05;
    const double padMm = ctx.isAecBuilding ? 25.0 : 0.5;
    const double partTolMm = std::max(0.5, ctx.maxExtentMm * 0.015);

    // The sheet shows x or y growing to the right, so the view goes to +y or to -x: anything else would be a mirror image.
    const AiVec3d beyond = alongX ? AiVec3d{0.0, 1.0, 0.0} : AiVec3d{-1.0, 0.0, 0.0};
    const AiVec3d viewDir = AiSolid::mul(beyond, -1.0);
    const AiVec3d cutPoint = alongX ? AiVec3d{0.0, cutCoordMm, 0.0} : AiVec3d{cutCoordMm, 0.0, 0.0};
    const ProjectFn projFn = [alongX](const AiVec3d &p) { return AiPoint2dMm{alongX ? p.x : p.y, p.z}; };

    if (ctx.isAecBuilding) {
        addPolySpecial(sceneOut, QStringLiteral("ifc_sec_ground"), QStringLiteral("IR_Земля"),
                       {AiPoint2dMm{uMin - 1200.0, ctx.groundZMm}, AiPoint2dMm{uMax + 1200.0, ctx.groundZMm}},
                       false, 0.50, 7, QString(), padMm);
    }

    // 1. Cut material
    struct Part { const SlicedGeomItem *item; AiSolid::Faces behind; bool cut; bool drawn; };
    QList<Part> parts;
    QList<AiSolid::Faces> occluders;
    AiSolid::Faces caps;
    QList<Station> rawU, rawZ;
    int seq = 0;
    int mechHatchPartIdx = 0;
    for (const SlicedGeomItem &it : ctx.items) {
        if (stopped(errOut)) return false;
        if (!isDrawable(it)) continue;
        const QString &cls = it.indexElem->ifcClass;
        const double itemUMin = alongX ? it.minXMm : it.minYMm;
        const double itemUMax = alongX ? it.maxXMm : it.maxYMm;
        const double itemVMin = alongX ? it.minYMm : it.minXMm;
        const double itemVMax = alongX ? it.maxYMm : it.maxXMm;
        if (itemUMax - itemUMin < minSpanMm && it.maxZMm - it.minZMm < minSpanMm) continue;

        Part part{&it, {}, false, false};
        if (cutCoordMm >= itemVMin && cutCoordMm <= itemVMax) {
            const QString id = QStringLiteral("ifc_sec_%1").arg(++seq);
            const bool filler = cls == QLatin1String("IFCWINDOW") || cls == QLatin1String("IFCDOOR");
            const QList<Region2d> regions = cutRegionsMm(*it.geom, cutPoint, beyond, projFn);
            for (const Region2d &r : regions) AiSolid::appendPolygon(r.world.outer, r.world.holes, caps);
            if (!regions.isEmpty() && !ctx.isAecBuilding) {
                // GOST 2.306 / ISO 128: neighbouring parts are hatched to the other side, then with another pitch.
                const double angle = (mechHatchPartIdx % 2 == 0) ? 0.0 : 90.0;
                const double pitch = ((mechHatchPartIdx / 2) % 2 == 0) ? 1.0 : 0.72;
                for (int r = 0; r < regions.size(); ++r) {
                    addPolySpecial(sceneOut, QStringLiteral("%1_solid_%2").arg(id).arg(r + 1), QStringLiteral("IR_Разрез_Контур"),
                                   regions.at(r).outer, true, 0.35, 7, QStringLiteral("ANSI31"), padMm, QString(), angle, pitch, regions.at(r).holes);
                    for (int h = 0; h < regions.at(r).holes.size(); ++h) {
                        addPolySpecial(sceneOut, QStringLiteral("%1_hole_%2_%3").arg(id).arg(r + 1).arg(h + 1), QStringLiteral("IR_Разрез_Контур"),
                                       regions.at(r).holes.at(h), true, 0.35, 7, QString(), padMm);
                    }
                }
                mechHatchPartIdx++;
                part.cut = true;
            } else if (!regions.isEmpty()) {
                const QString layer = cls.startsWith(QLatin1String("IFCSLAB")) || cls == QLatin1String("IFCROOF")
                    ? QStringLiteral("IR_Перекрытия")
                    : (filler ? elementLayer(cls, QString()) : QStringLiteral("IR_Разрез_Контур"));
                for (int r = 0; r < regions.size(); ++r) {
                    const QString rid = QStringLiteral("%1_%2").arg(id).arg(r + 1);
                    if (filler) addPolySpecial(sceneOut, rid, layer, regions.at(r).outer, true, 0.30, 4, QString(), padMm);
                    else addCutRegion(sceneOut, rid, layer, regions.at(r), padMm);
                }
                part.cut = true;
            } else {
                part.cut = addOpenSurfaceCut(ctx, sceneOut, it, id, QStringLiteral("IR_Разрез_Контур"),
                                             alongX ? AiVec3d{0.0, 1.0, 0.0} : AiVec3d{1.0, 0.0, 0.0}, cutCoordMm, projFn, padMm,
                                             ctx.isAecBuilding ? -1 : mechHatchPartIdx++);
            }
            if (!part.cut && facesOf(*it.geom).isEmpty()) ctx.note(ctx.notDrawn, it);
        }
        part.drawn = part.cut;
        const bool hasBehind = alongX ? itemVMax > cutCoordMm : itemVMin < cutCoordMm;
        if (hasBehind) part.behind = facesBeyond(facesOf(*it.geom), cutPoint, beyond);
        if (!part.behind.isEmpty()) occluders.append(part.behind);
        parts.append(part);
        if (part.cut && !ctx.isAecBuilding) {
            rawU << Station{itemUMin, 0.0} << Station{itemUMax, 0.0};
            rawZ << Station{it.minZMm, 0.0} << Station{it.maxZMm, 0.0};
        }
    }

    ctx.sectionCutsNothing = std::none_of(parts.cbegin(), parts.cend(), [](const Part &p) { return p.cut; });

    // 2. Everything seen behind the plane, hidden by the cut material and by nearer elements
    occluders.append(caps);
    const bool emitHidden = opts.hasIncludeHiddenLines ? opts.includeHiddenLines : (!ctx.isAecBuilding);
    const HlrOccluderBvh hlr = HlrOccluderBvh::build(ctx, occluders, projFn, viewDir);
    QSet<QSegKey2d> seen;
    for (Part &part : parts) {
        const QString layer = part.item->indexElem->ifcClass == QLatin1String("IFCWINDOW") || part.item->indexElem->ifcClass == QLatin1String("IFCDOOR")
            ? elementLayer(part.item->indexElem->ifcClass, QString())
            : QStringLiteral("IR_Фасад_Линии");
        if (!part.behind.isEmpty() &&
            projectItemFacesTo2d(ctx, sceneOut, *part.item, part.behind, QStringLiteral("ifc_sec_bg_%1").arg(++seq), layer, projFn, viewDir,
                                 0.18, 8, padMm, &hlr, emitHidden && !part.cut, &seen, &cutPoint, &beyond)) {
            part.drawn = true;
        }
        if (part.drawn) slicedCountOut++;
    }
    if (slicedCountOut == 0) {
        if (errOut) {
            *errOut = QStringLiteral("Плоскость разреза %1=%2 м не пересекает модель, и за ней ничего нет.")
                          .arg(cutAxis, QString::number(cutCoordMm * 0.001, 'f', 2));
        }
        return false;
    }

    if (!ctx.isAecBuilding) {
        const double scHint = (opts.requestedScaleDenom > 0.0)
            ? opts.requestedScaleDenom
            : std::max(1.0, std::ceil(ctx.maxExtentMm / 120.0));
        emitMechanicalCenterlines(sceneOut, ctx, projFn, viewDir, scHint, padMm);
    }

    QList<double> uStations, zStations;
    if (ctx.isAecBuilding) {
        uStations = buildingStations(alongX ? ctx.dimsXMm : ctx.dimsYMm, uMin, uMax);
        zStations = pickStationsMm(levelStations(ctx), 120.0, 5.0);
        addAxesAcross(ctx, opts, alongX, [](double c) { return c; }, sceneOut);
    } else {
        if (rawU.size() < 2) rawU << Station{uMin, 0.0} << Station{uMax, 0.0};
        rawZ << Station{ctx.minZMm, 0.0} << Station{ctx.maxZMm, 0.0};
        uStations = pickStationsMm(rawU, partTolMm, partTolMm * 0.1);
        zStations = pickStationsMm(rawZ, partTolMm, partTolMm * 0.1);
    }
    addExteriorHorizDims(sceneOut, uStations, QStringLiteral("sec_u"));
    addExteriorVertDims(sceneOut, zStations, QStringLiteral("sec_z"));
    if (ctx.isAecBuilding) addLevelMarks(ctx, opts, sceneOut, zStations, uMax, QStringLiteral("sec"));

    QString secName = opts.sectionName.trimmed();
    if (secName.isEmpty() || (!ctx.isAecBuilding && secName == QLatin1String("1-1"))) {
        const bool isRu = opts.standardsProfile.startsWith(QLatin1String("RU_"), Qt::CaseInsensitive) ||
                          opts.standardsProfile.contains(QLatin1String("GOST"), Qt::CaseInsensitive);
        secName = ctx.isAecBuilding ? QStringLiteral("1-1") : (isRu ? QStringLiteral("А-А") : QStringLiteral("A-A"));
    }
    const QString title = ctx.isAecBuilding
        ? QStringLiteral("Разрез %1 (из IFC)").arg(secName)
        : QStringLiteral("Разрез %1").arg(secName);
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

    const double minSpanMm = ctx.isAecBuilding ? 10.0 : 0.05;
    const double padMm = ctx.isAecBuilding ? 25.0 : 0.5;
    const double partTolMm = std::max(0.5, ctx.maxExtentMm * 0.015);
    const AiVec3d viewDirUnit = (sideKey == QLatin1String("south")) ? AiVec3d{0.0, -1.0, 0.0}
        : (sideKey == QLatin1String("north") ? AiVec3d{0.0, 1.0, 0.0}
        : (sideKey == QLatin1String("east") ? AiVec3d{1.0, 0.0, 0.0} : AiVec3d{-1.0, 0.0, 0.0}));

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.bubblesBothSides = false;

    if (ctx.isAecBuilding) {
        addPolySpecial(sceneOut, QStringLiteral("ifc_fac_ground_%1").arg(sideKey), QStringLiteral("IR_Земля"),
                       {AiPoint2dMm{uMin - 1200.0, ctx.groundZMm}, AiPoint2dMm{uMax + 1200.0, ctx.groundZMm}},
                       false, 0.50, 7, QString(), padMm);
    }

    QList<Station> rawUStations{Station{uMin, 0.0}, Station{uMax, 0.0}};
    QList<Station> rawZStations{Station{ctx.minZMm, 0.0}, Station{ctx.maxZMm, 0.0}};

    const bool emitHidden = opts.hasIncludeHiddenLines ? opts.includeHiddenLines : (!ctx.isAecBuilding);
    const ProjectFn facProjFn = [&](const AiVec3d &p) { return AiPoint2dMm{mapU(p.x, p.y), p.z}; };
    const HlrOccluderBvh facHlr = HlrOccluderBvh::buildFromScene(ctx, facProjFn, viewDirUnit);
    QSet<QSegKey2d> facVisSeen;

    int seq = 0;
    for (const SlicedGeomItem &it : ctx.items) {
        if (stopped(errOut)) return false;
        if (!isDrawable(it)) continue;
        const QString &cls = it.indexElem->ifcClass;
        const double itemUMin = alongX
            ? std::min(mapU(it.minXMm, 0.0), mapU(it.maxXMm, 0.0))
            : std::min(mapU(0.0, it.minYMm), mapU(0.0, it.maxYMm));
        const double itemUMax = alongX
            ? std::max(mapU(it.minXMm, 0.0), mapU(it.maxXMm, 0.0))
            : std::max(mapU(0.0, it.minYMm), mapU(0.0, it.maxYMm));
        if (itemUMax - itemUMin < minSpanMm && it.maxZMm - it.minZMm < minSpanMm) continue;

        const bool opening = cls == QLatin1String("IFCWINDOW") || cls == QLatin1String("IFCDOOR");
        const QString layer = opening || cls == QLatin1String("IFCROOF") ? elementLayer(cls, QString()) : QStringLiteral("IR_Фасад_Контур");
        const AiSolid::Faces faces = facesOf(*it.geom);
        if (faces.isEmpty()) {
            ctx.note(ctx.notDrawn, it);
            continue;
        }
        if (projectItemFacesTo2d(ctx, sceneOut, it, faces, QStringLiteral("ifc_fac_%1").arg(++seq), layer, facProjFn, viewDirUnit,
                                 0.25, opening ? 4 : 7, padMm, &facHlr, emitHidden, &facVisSeen)) {
            slicedCountOut++;
        }
        rawUStations << Station{itemUMin, 0.0} << Station{itemUMax, 0.0};
        rawZStations << Station{it.minZMm, 0.0} << Station{it.maxZMm, 0.0};
    }

    if (!ctx.isAecBuilding) {
        const double scHint = (opts.requestedScaleDenom > 0.0)
            ? opts.requestedScaleDenom
            : std::max(1.0, std::ceil(ctx.maxExtentMm / 120.0));
        emitMechanicalCenterlines(sceneOut, ctx, facProjFn, viewDirUnit, scHint, padMm);
    }

    QList<double> uStations, zStations;
    if (ctx.isAecBuilding) {
        addAxesAcross(ctx, opts, alongX, [&](double c) { return alongX ? mapU(c, 0.0) : mapU(0.0, c); }, sceneOut);
        for (double c : alongX ? ctx.dimsXMm : ctx.dimsYMm) uStations.append(alongX ? mapU(c, 0.0) : mapU(0.0, c));
        std::sort(uStations.begin(), uStations.end());
        uStations = buildingStations(uStations, uMin, uMax);
        zStations = pickStationsMm(levelStations(ctx), 120.0, 5.0);
    } else {
        uStations = pickStationsMm(rawUStations, partTolMm, partTolMm * 0.1);
        zStations = pickStationsMm(rawZStations, partTolMm, partTolMm * 0.1);
    }
    addExteriorHorizDims(sceneOut, uStations, QStringLiteral("fac_u_%1").arg(sideKey));
    addExteriorVertDims(sceneOut, zStations, QStringLiteral("fac_z_%1").arg(sideKey));
    if (ctx.isAecBuilding) addLevelMarks(ctx, opts, sceneOut, zStations, uMax, QStringLiteral("fac_%1").arg(sideKey));

    QString title;
    QString shName;
    if (ctx.isAecBuilding) {
        const QString sideRu = (sideKey == QLatin1String("south")) ? QStringLiteral("Южный")
            : (sideKey == QLatin1String("north") ? QStringLiteral("Северный")
            : (sideKey == QLatin1String("west") ? QStringLiteral("Западный") : QStringLiteral("Восточный")));
        title = QStringLiteral("Фасад %1 (из IFC)").arg(sideRu);
        shName = QStringLiteral("Фасад %1").arg(sideRu);
    } else {
        const QString viewRu = (sideKey == QLatin1String("south")) ? QStringLiteral("спереди")
            : (sideKey == QLatin1String("north") ? QStringLiteral("сзади")
            : (sideKey == QLatin1String("west") ? QStringLiteral("слева") : QStringLiteral("справа")));
        title = QStringLiteral("Вид %1 (из 3D)").arg(viewRu);
        shName = QStringLiteral("Вид %1").arg(viewRu);
    }
    populateSheetMeta(ctx, opts, title, shName, sheetNum, sceneOut.sheet);
    return AiLayout2dEngine::compose(sceneOut, nullptr, errOut);
}

QJsonObject countsJson(const QMap<QString, int> &counts)
{
    QJsonObject o;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) o.insert(it.key(), it.value());
    return o;
}

QString countsText(const SliceModelContext::Notes &notes)
{
    QStringList parts;
    for (auto it = notes.cbegin(); it != notes.cend(); ++it) parts << QStringLiteral("%1: %2").arg(it.key()).arg(it.value().size());
    return parts.join(QStringLiteral(", "));
}

void reportOmissions(const SliceModelContext &ctx, AiIfcSliceResult &out)
{
    out.warnings = ctx.index.diagnostics().warnings;
    out.warnings.append(ctx.geomReport.warnings());
    out.unsupportedByClass = ctx.geomReport.unsupportedByClass;
    out.approximatedByClass = ctx.geomReport.approximatedByClass;
    out.withoutBodyByClass = ctx.geomReport.missingByClass;
    for (auto it = ctx.notDrawn.cbegin(); it != ctx.notDrawn.cend(); ++it) out.notDrawnByClass.insert(it.key(), it.value().size());
    if (!ctx.notDrawn.isEmpty()) {
        out.warnings.append(QStringLiteral("Элементы без поверхности не показаны на видах: ") + countsText(ctx.notDrawn));
    }
    if (!ctx.truncated.isEmpty()) {
        out.warnings.append(QStringLiteral("Слишком много линий, элементы показаны не полностью: ") + countsText(ctx.truncated));
    }
    if (ctx.sectionCutsNothing) {
        out.warnings.append(QStringLiteral("Плоскость разреза не пересекает ни одного элемента: на разрезе показано только то, что за ней."));
    }
    if (!ctx.roomsWithoutArea.isEmpty()) {
        out.warnings.append(QStringLiteral("Площадь не задана и не определяется по геометрии, помещений: %1.")
                                .arg(ctx.roomsWithoutArea.value(QStringLiteral("IFCSPACE")).size()));
    }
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
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("unsupported_by_class"), countsJson(unsupportedByClass)},
        {QStringLiteral("approximated_by_class"), countsJson(approximatedByClass)},
        {QStringLiteral("without_body_by_class"), countsJson(withoutBodyByClass)},
        {QStringLiteral("not_drawn_by_class"), countsJson(notDrawnByClass)},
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
        } else if (vk == QLatin1String("top")) {
            specs.append(PendingViewSpec{QStringLiteral("top"), 0});
        } else if (vk == QLatin1String("section")) {
            specs.append(PendingViewSpec{QStringLiteral("section"), 0});
        } else if (vk == QLatin1String("facade_south") || vk == QLatin1String("south") || vk == QLatin1String("front")) {
            specs.append(PendingViewSpec{QStringLiteral("facade_south"), 0});
        } else if (vk == QLatin1String("facade_north") || vk == QLatin1String("north") || vk == QLatin1String("back")) {
            specs.append(PendingViewSpec{QStringLiteral("facade_north"), 0});
        } else if (vk == QLatin1String("facade_east") || vk == QLatin1String("east") || vk == QLatin1String("right")) {
            specs.append(PendingViewSpec{QStringLiteral("facade_east"), 0});
        } else if (vk == QLatin1String("facade_west") || vk == QLatin1String("west") || vk == QLatin1String("left")) {
            specs.append(PendingViewSpec{QStringLiteral("facade_west"), 0});
        } else {
            out.error = QStringLiteral("Неподдерживаемый тип 2D-нарезки IFC view='%1' "
                                       "(допустимы: plan, top, section, front/south/facade_south, back/north/facade_north, right/east/facade_east, left/west/facade_west).")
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
        } else if (sp.kind == QLatin1String("top")) {
            ok = buildTopProjectionScene(ctx, opts, i + 1, pv.scene, count, &out.error);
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

    const double minAutoScale = ctx.isAecBuilding ? 50.0 : 1.0;
    double commonScale = (opts.requestedScaleDenom > 0.0)
        ? opts.requestedScaleDenom
        : std::max(minAutoScale, maxScale);

    // S3-06: On single_sheet multi-view layouts, pick a common standard GOST/ISO scale
    // that fits EVERY view's geometry + exterior dimension tiers inside its paper sub-viewport
    // with guaranteed breathing margin (zero viewport clipping, zero scale mismatches!).
    if (opts.requestedScaleDenom <= 0.0 && effLayout == QLatin1String("single_sheet") && builtViews.size() >= 2) {
        const QString fmt = out.bundle.preferredSheetFormat.trimmed().toUpper();
        double sheetW = 420.0, sheetH = 297.0; // A3 default for mechanical
        if (fmt == QLatin1String("A4")) { sheetW = 297.0; sheetH = 210.0; }
        else if (fmt == QLatin1String("A2")) { sheetW = 594.0; sheetH = 420.0; }
        else if (fmt == QLatin1String("A1")) { sheetW = 841.0; sheetH = 594.0; }
        else if (fmt == QLatin1String("A0")) { sheetW = 1189.0; sheetH = 841.0; }
        else if (fmt == QLatin1String("AUTO") && ctx.isAecBuilding) { sheetW = 841.0; sheetH = 594.0; }

        const double workW = std::max(80.0, sheetW - 31.0);
        const double workH = std::max(80.0, sheetH - 72.0); // frame margins + 55 mm GOST stamp
        const int nViews = builtViews.size();
        const double slotW = (nViews == 2) ? (workW * 0.40 - 10.0)
                           : (nViews == 3) ? (workW * 0.44 - 10.0)
                           : (workW / std::ceil(std::sqrt(double(nViews))) - 12.0);
        const double slotH = (nViews == 2) ? (workH - 12.0)
                           : (nViews == 3) ? (workH * 0.50 - 16.0)
                           : (workH / std::ceil(double(nViews) / std::ceil(std::sqrt(double(nViews)))) - 16.0);

        double neededDenom = commonScale;
        for (const AiTwinProjectedView &bv : builtViews) {
            const AiRectMm tb = bv.scene.totalBoundsMm;
            if (!tb.isValid()) continue;
            const double reqW = ((tb.maxX - tb.minX) * 1.18) / std::max(30.0, slotW);
            const double reqH = ((tb.maxY - tb.minY) * 1.18) / std::max(30.0, slotH);
            neededDenom = std::max({neededDenom, reqW, reqH});
        }
        static const double kStdScales[] = {1, 2, 2.5, 4, 5, 10, 15, 20, 25, 50, 100, 200, 250, 500, 1000};
        double picked = kStdScales[sizeof(kStdScales) / sizeof(kStdScales[0]) - 1];
        for (double s : kStdScales) {
            if (s >= neededDenom - 1e-6) {
                picked = s;
                break;
            }
        }
        commonScale = std::max(commonScale, picked);
    }
    out.bundle.commonScaleDenom = commonScale;

    const double baseViewGapMm = ctx.isAecBuilding ? kViewGapMm : std::max(60.0, ctx.maxExtentMm * 0.45);
    const double viewGapMm = (effLayout == QLatin1String("single_sheet"))
        ? std::max(baseViewGapMm, commonScale * 520.0)
        : baseViewGapMm;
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
            } else if (specs.at(i).kind == QLatin1String("top")) {
                ok = buildTopProjectionScene(ctx, pass2Opts, i + 1, pv.scene, unusedCount, &out.error);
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
        cursorX = pv.placedTotalBoundsMm.maxX + viewGapMm;
        out.bundle.views.append(pv);
    }

    reportOmissions(ctx, out);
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

    QJsonObject dwgReq = out.bundle.toDwgBuilderRequestJson(out.dwgPath, alsoRenderPreview);
    if (!opts.titleBlockMassText.trimmed().isEmpty() ||
        !opts.titleBlockMaterial.trimmed().isEmpty() ||
        opts.titleBlockForm > 0) {
        QJsonArray sheets = dwgReq.value(QStringLiteral("sheets")).toArray();
        for (int i = 0; i < sheets.size(); ++i) {
            QJsonObject sh = sheets.at(i).toObject();
            if (!opts.titleBlockMassText.trimmed().isEmpty()) {
                sh.insert(QStringLiteral("mass"), opts.titleBlockMassText.trimmed());
            }
            if (!opts.titleBlockMaterial.trimmed().isEmpty()) {
                sh.insert(QStringLiteral("material"), opts.titleBlockMaterial.trimmed());
            }
            if (opts.titleBlockForm > 0) {
                sh.insert(QStringLiteral("stamp_form"), opts.titleBlockForm);
            }
            sheets.replace(i, sh);
        }
        dwgReq.insert(QStringLiteral("sheets"), sheets);
    }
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
