#include "engineering/AiIfc2dSlicer.h"

#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "engineering/AiIfcGeometryProvider.h"
#include "engineering/AiIfcModelIndex.h"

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

QList<double> clusterStationsMm(QList<double> rawVals, double tolMm = 65.0, double minGapMm = 5.0)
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
    const bool roundTenth = (tolMm < 5.0);
    // Strictly ensure monotonic spacing > minGapMm for AiDatumGrid2d::validate / dims
    QList<double> clean;
    for (double v : clustered) {
        if (clean.isEmpty() || v > clean.last() + minGapMm) {
            clean.append(roundTenth ? (std::round(v * 10.0) * 0.1) : std::round(v));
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

    static HlrOccluderBvh buildFromScene(
        const SliceModelContext &ctx,
        const std::function<AiPoint2dMm(const AiVec3d &)> &projectFn,
        const AiVec3d &viewDirUnit,
        bool hasCutFilter = false,
        const std::function<bool(const SlicedGeomItem &)> &includeItemFn = {})
    {
        HlrOccluderBvh bvh;
        bvh.depthEps = ctx.isAecBuilding ? 5.0 : std::max(0.05, ctx.maxExtentMm * 1e-4);
        bvh.minSegMm = ctx.isAecBuilding ? 2.0 : std::max(0.15, ctx.maxExtentMm * 5e-4);

        auto dotView = [&](const AiVec3d &p) {
            return p.x * viewDirUnit.x + p.y * viewDirUnit.y + p.z * viewDirUnit.z;
        };

        for (const SlicedGeomItem &it : ctx.items) {
            if (!it.indexElem || it.indexElem->ifcClass == QLatin1String("IFCSPACE")) continue;
            if (hasCutFilter && includeItemFn && !includeItemFn(it)) continue;
            if (!it.geom || it.geom->surfaceFaces.isEmpty()) continue;

            for (const AiFace3d &f : it.geom->surfaceFaces) {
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

bool projectItemFacesTo2d(AiLayout2dScene &scene,
                          const SlicedGeomItem &it,
                          const QString &idPrefix,
                          const QString &layer,
                          const std::function<AiPoint2dMm(const AiVec3d &)> &projectFn,
                          const AiVec3d &viewDirUnit,
                          double lwMm,
                          short color,
                          double padMm,
                          const HlrOccluderBvh *hlrBvh = nullptr,
                          bool emitHiddenLines = false,
                          QSet<QSegKey2d> *globalVisibleSeen = nullptr)
{
    if (!it.geom || it.geom->surfaceFaces.isEmpty()) {
        return false;
    }

    struct EdgeInfo
    {
        AiVec3d aMm;
        AiVec3d bMm;
        int faceCount = 0;
        bool hasFront = false;
        bool hasNonFront = false;
        bool hasNormal = false;
        AiVec3d firstNormal{0.0, 0.0, 1.0};
        bool isCrease = false;
    };

    QMap<QEdgeKey3d, EdgeInfo> edgeMap;
    for (const AiFace3d &f : it.geom->surfaceFaces) {
        if (f.vertices.size() < 3) continue;
        QList<AiVec3d> vMm;
        vMm.reserve(f.vertices.size());
        for (const AiVec3d &vm : f.vertices) {
            vMm.append(AiVec3d{vm.x * kMToMm, vm.y * kMToMm, vm.z * kMToMm});
        }
        bool normOk = false;
        AiVec3d n = computeFaceUnitNormalMm(vMm, normOk);
        if (!normOk) {
            const double fl = std::sqrt(f.normal.x * f.normal.x + f.normal.y * f.normal.y + f.normal.z * f.normal.z);
            if (fl > 1e-9) {
                n = AiVec3d{f.normal.x / fl, f.normal.y / fl, f.normal.z / fl};
                normOk = true;
            }
        }
        const double facing = n.x * viewDirUnit.x + n.y * viewDirUnit.y + n.z * viewDirUnit.z;
        const bool isFront = (facing > 1e-5);

        const int cnt = vMm.size();
        for (int i = 0; i < cnt; ++i) {
            const AiVec3d &p0 = vMm.at(i);
            const AiVec3d &p1 = vMm.at((i + 1) % cnt);
            const QKey3d k0 = quantize3dMm(p0);
            const QKey3d k1 = quantize3dMm(p1);
            if (k0 == k1) continue;
            const QEdgeKey3d ek = (k0 < k1) ? QEdgeKey3d{k0, k1} : QEdgeKey3d{k1, k0};
            EdgeInfo &info = edgeMap[ek];
            if (info.faceCount == 0) {
                info.aMm = p0;
                info.bMm = p1;
            }
            info.faceCount++;
            if (isFront) info.hasFront = true;
            else info.hasNonFront = true;
            if (normOk) {
                if (!info.hasNormal) {
                    info.hasNormal = true;
                    info.firstNormal = n;
                } else {
                    const double dotN = info.firstNormal.x * n.x + info.firstNormal.y * n.y + info.firstNormal.z * n.z;
                    if (dotN < 0.927) { // dihedral angle > ~22 deg
                        info.isCrease = true;
                    }
                }
            }
        }
    }

    struct CandEdge
    {
        AiPoint2dMm pa;
        AiPoint2dMm pb;
        double da = 0.0;
        double db = 0.0;
    };
    QList<CandEdge> candidates;
    candidates.reserve(edgeMap.size());
    auto dotView = [&](const AiVec3d &p) {
        return p.x * viewDirUnit.x + p.y * viewDirUnit.y + p.z * viewDirUnit.z;
    };
    for (auto eIt = edgeMap.constBegin(); eIt != edgeMap.constEnd(); ++eIt) {
        const EdgeInfo &info = eIt.value();
        const bool isBoundary = (info.faceCount == 1);
        const bool isSilhouette = (info.hasFront && info.hasNonFront);
        if (!isBoundary && !isSilhouette && !info.isCrease) continue;
        const AiPoint2dMm pa = projectFn(info.aMm);
        const AiPoint2dMm pb = projectFn(info.bMm);
        if (quantize2dMm(pa) == quantize2dMm(pb)) continue;
        candidates.append(CandEdge{pa, pb, dotView(info.aMm), dotView(info.bMm)});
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
        if (emitted >= kMaxEdgesPerItem) break;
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

bool sliceItemFacesByPlane(AiLayout2dScene &scene,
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
        if (rawSegs.size() >= kMaxSegsPerItem) break;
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
        if (!it.geom || it.geom->surfaceFaces.isEmpty()) continue;

        for (int axIdx = 0; axIdx < 3; ++axIdx) {
            const AiVec3d axN = kAxes[axIdx];
            const AiVec3d axU = kAxes[(axIdx + 1) % 3];
            const AiVec3d axV = kAxes[(axIdx + 2) % 3];
            auto dot3 = [](const AiVec3d &a, const AiVec3d &b) { return a.x * b.x + a.y * b.y + a.z * b.z; };

            // Collect rim edges lying in planes perpendicular to axN from cylindrical/side wall faces
            // (|dot(fn, axN)| < 0.25). This is 100% immune to BSP cap triangulation T-junctions!
            QMap<qint64, QList<QPair<AiVec3d, AiVec3d>>> planeEdges;
            for (const AiFace3d &f : it.geom->surfaceFaces) {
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
    const double stationTolMm = ctx.isAecBuilding ? 65.0 : std::max(0.5, ctx.maxExtentMm * 0.015);
    const double stationMinGapMm = ctx.isAecBuilding ? 5.0 : std::max(0.2, stationTolMm * 0.1);

    sceneOut = AiLayout2dScene{};
    sceneOut.datumGrid.layer = QStringLiteral("IR_Оси");
    sceneOut.datumGrid.bubblesBothSides = false;

    QList<double> rawXStations{ctx.minXMm, ctx.maxXMm};
    QList<double> rawYStations{ctx.minYMm, ctx.maxYMm};
    int seq = 0;

    const bool emitHidden = opts.hasIncludeHiddenLines ? opts.includeHiddenLines : (!ctx.isAecBuilding);
    auto topProjFn = [](const AiVec3d &p) { return AiPoint2dMm{p.x, p.y}; };
    const AiVec3d topViewDir{0.0, 0.0, 1.0};
    const HlrOccluderBvh topHlr = HlrOccluderBvh::buildFromScene(ctx, topProjFn, topViewDir);
    QSet<QSegKey2d> topVisSeen;

    for (const SlicedGeomItem &it : ctx.items) {
        if (it.indexElem->ifcClass == QLatin1String("IFCSPACE")) continue;
        if (it.maxXMm - it.minXMm < minSpanMm && it.maxYMm - it.minYMm < minSpanMm) continue;

        const bool projected = projectItemFacesTo2d(
            sceneOut, it,
            QStringLiteral("ifc_top_%1").arg(++seq),
            QStringLiteral("IR_Элементы"),
            topProjFn,
            topViewDir,
            0.25, 7, padMm,
            &topHlr, emitHidden, &topVisSeen);
        if (!projected) {
            if (it.maxXMm - it.minXMm >= minSpanMm && it.maxYMm - it.minYMm >= minSpanMm) {
                addPolySpecial(sceneOut,
                               QStringLiteral("ifc_top_box_%1").arg(seq),
                               QStringLiteral("IR_Элементы"),
                               {
                                   AiPoint2dMm{it.minXMm, it.minYMm},
                                   AiPoint2dMm{it.maxXMm, it.minYMm},
                                   AiPoint2dMm{it.maxXMm, it.maxYMm},
                                   AiPoint2dMm{it.minXMm, it.maxYMm}
                               },
                               true, 0.25, 7, QString(), padMm);
            }
        }
        rawXStations << it.minXMm << it.maxXMm;
        rawYStations << it.minYMm << it.maxYMm;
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

    const QList<double> xStations = clusterStationsMm(rawXStations, stationTolMm, stationMinGapMm);
    const QList<double> yStations = clusterStationsMm(rawYStations, stationTolMm, stationMinGapMm);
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
    const double cutTolMm = ctx.isAecBuilding ? 50.0 : std::max(0.5, (ctx.maxZMm - ctx.minZMm) * 0.02);
    const double minSpanMm = ctx.isAecBuilding ? 10.0 : 0.05;
    const double padMm = ctx.isAecBuilding ? 25.0 : 0.5;
    const double stationTolMm = ctx.isAecBuilding ? 65.0 : std::max(0.5, ctx.maxExtentMm * 0.015);
    const double stationMinGapMm = ctx.isAecBuilding ? 5.0 : std::max(0.2, stationTolMm * 0.1);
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

        const bool cutsPlane = (it.minZMm <= cutZMm + cutTolMm && it.maxZMm >= cutZMm - cutTolMm);
        const bool sameStoreySpecial = ctx.isAecBuilding &&
                                       (cls == QLatin1String("IFCSTAIR") || cls == QLatin1String("IFCDISTRIBUTIONELEMENT") || cls == QLatin1String("IFCFLOWSEGMENT")) &&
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
            if (it.maxXMm - it.minXMm < minSpanMm || it.maxYMm - it.minYMm < minSpanMm) continue;
            bool drewMesh = false;
            if (!ctx.isAecBuilding && it.geom && !it.geom->surfaceFaces.isEmpty()) {
                const QString idP = QStringLiteral("ifc_plan_%1").arg(++elemSeq);
                drewMesh = sliceItemFacesByPlane(
                    sceneOut, it, idP, QStringLiteral("IR_Элементы"),
                    AiVec3d{0.0, 0.0, 1.0}, cutZMm,
                    [](const AiVec3d &p) { return AiPoint2dMm{p.x, p.y}; },
                    0.30, 7, padMm);
                if (!drewMesh) {
                    const bool emitHidden = opts.hasIncludeHiddenLines ? opts.includeHiddenLines : (!ctx.isAecBuilding);
                    auto planProjFn = [](const AiVec3d &p) { return AiPoint2dMm{p.x, p.y}; };
                    const AiVec3d planViewDir{0.0, 0.0, 1.0};
                    const HlrOccluderBvh planHlr = HlrOccluderBvh::buildFromScene(ctx, planProjFn, planViewDir);
                    drewMesh = projectItemFacesTo2d(
                        sceneOut, it, idP, QStringLiteral("IR_Элементы"),
                        planProjFn,
                        planViewDir,
                        0.25, 7, padMm,
                        &planHlr, emitHidden);
                }
            }
            if (!drewMesh) {
                AiBoundaryElement2d rectEl;
                rectEl.id = QStringLiteral("ifc_elem_%1").arg(++elemSeq);
                rectEl.kind = QStringLiteral("rect");
                rectEl.layer = (cls == QLatin1String("IFCDISTRIBUTIONELEMENT") || cls == QLatin1String("IFCFLOWSEGMENT"))
                    ? QStringLiteral("IR_ЭОМ")
                    : QStringLiteral("IR_Элементы");
                rectEl.hatchPattern = QStringLiteral("ANSI31");
                rectEl.boundsMm = AiRectMm{it.minXMm, it.minYMm, it.maxXMm, it.maxYMm};
                sceneOut.boundaries.append(rectEl);
            }
            rawXCoords.append(it.minXMm);
            rawXCoords.append(it.maxXMm);
            rawYCoords.append(it.minYMm);
            rawYCoords.append(it.maxYMm);
            slicedCountOut++;
        }
    }

    if (slicedCountOut == 0) {
        if (errOut) {
            *errOut = ctx.isAecBuilding
                ? QStringLiteral("Сечение плана по этажу '%1' (отм. cut=%2 м) не пересекло ни одного элемента.")
                      .arg(storeyLabel)
                      .arg(cutZMm * 0.001, 0, 'f', 2)
                : QStringLiteral("Горизонтальное сечение (отм. cut=%1 мм) не пересекло ни одного элемента.")
                      .arg(cutZMm, 0, 'f', 2);
        }
        return false;
    }

    const QList<double> xStations = clusterStationsMm(rawXCoords, stationTolMm, stationMinGapMm);
    const QList<double> yStations = clusterStationsMm(rawYCoords, stationTolMm, stationMinGapMm);
    if (ctx.isAecBuilding) {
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

    const QString title = ctx.isAecBuilding
        ? QStringLiteral("План (%1, разрез +%2 м)")
              .arg(storeyLabel)
              .arg(opts.hasPlanCutHeightM ? opts.planCutHeightAboveStoreyM : 1.2, 0, 'f', 1)
        : QStringLiteral("Сечение Z=%1 мм (из 3D)").arg(cutZMm, 0, 'f', 1);
    const QString shName = ctx.isAecBuilding ? QStringLiteral("План %1").arg(storeyLabel) : QStringLiteral("Сечение Z");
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

    const double minSpanMm = ctx.isAecBuilding ? 50.0 : 0.05;
    const double cutTolMm = ctx.isAecBuilding ? 60.0 : std::max(0.5, ctx.maxExtentMm * 0.01);
    const double padMm = ctx.isAecBuilding ? 25.0 : 0.5;
    const double stationTolMm = ctx.isAecBuilding ? 65.0 : std::max(0.5, ctx.maxExtentMm * 0.015);
    const double stationMinGapMm = ctx.isAecBuilding ? 5.0 : std::max(0.2, stationTolMm * 0.1);

    QList<double> rawUStations;
    QList<double> rawZStations;
    if (ctx.isAecBuilding) {
        rawZStations.append(ctx.groundZMm);
        for (double ez : ctx.storeyElevsMm) rawZStations.append(ez);
    } else {
        rawZStations.append(ctx.minZMm);
    }
    rawZStations.append(ctx.maxZMm);

    // Ground line (buildings only)
    if (ctx.isAecBuilding) {
        addPolySpecial(sceneOut, QStringLiteral("ifc_sec_ground"), QStringLiteral("IR_Земля"),
                       {AiPoint2dMm{uMin - 1200.0, ctx.groundZMm}, AiPoint2dMm{uMax + 1200.0, ctx.groundZMm}},
                       false, 0.50, 7, QString(), padMm);
    }

    int seq = 0;
    int mechHatchPartIdx = 0;
    for (const SlicedGeomItem &it : ctx.items) {
        const QString &cls = it.indexElem->ifcClass;
        if (cls == QLatin1String("IFCSPACE")) continue;

        const double itemUMin = alongX ? it.minXMm : it.minYMm;
        const double itemUMax = alongX ? it.maxXMm : it.maxYMm;
        const double itemVMin = alongX ? it.minYMm : it.minXMm;
        const double itemVMax = alongX ? it.maxYMm : it.maxXMm;
        if (itemUMax - itemUMin < minSpanMm || it.maxZMm - it.minZMm < minSpanMm) continue;

        const bool intersectsCut = (cutCoordMm >= itemVMin - cutTolMm && cutCoordMm <= itemVMax + cutTolMm);
        if (intersectsCut) {
            if (!ctx.isAecBuilding && it.geom && !it.geom->surfaceFaces.isEmpty()) {
                const AiVec3d pNormal = alongX ? AiVec3d{0.0, 1.0, 0.0} : AiVec3d{1.0, 0.0, 0.0};
                auto projFn = [alongX](const AiVec3d &p) {
                    return AiPoint2dMm{alongX ? p.x : p.y, p.z};
                };
                if (sliceItemFacesByPlane(sceneOut, it, QStringLiteral("ifc_sec_%1").arg(++seq),
                                          QStringLiteral("IR_Разрез_Контур"), pNormal, cutCoordMm,
                                          projFn, 0.35, 7, padMm, mechHatchPartIdx)) {
                    mechHatchPartIdx++;
                    rawUStations << itemUMin << itemUMax;
                    rawZStations << it.minZMm << it.maxZMm;
                    slicedCountOut++;
                    continue;
                }
            }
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
        } else if (itemVMin >= cutCoordMm - (ctx.isAecBuilding ? 200.0 : cutTolMm)) {
            if (!ctx.isAecBuilding && it.geom && !it.geom->surfaceFaces.isEmpty()) {
                const bool emitHidden = opts.hasIncludeHiddenLines ? opts.includeHiddenLines : (!ctx.isAecBuilding);
                const AiVec3d viewDir = alongX ? AiVec3d{0.0, -1.0, 0.0} : AiVec3d{-1.0, 0.0, 0.0};
                auto projFn = [alongX](const AiVec3d &p) {
                    return AiPoint2dMm{alongX ? p.x : p.y, p.z};
                };
                const HlrOccluderBvh secHlr = HlrOccluderBvh::buildFromScene(
                    ctx, projFn, viewDir, true,
                    [alongX, cutCoordMm, cutTolMm](const SlicedGeomItem &cand) {
                        const double vMin = alongX ? cand.minYMm : cand.minXMm;
                        return vMin >= cutCoordMm - cutTolMm;
                    });
                if (projectItemFacesTo2d(sceneOut, it, QStringLiteral("ifc_sec_bg_%1").arg(++seq),
                                         QStringLiteral("IR_Фасад_Линии"), projFn, viewDir,
                                         0.18, 8, padMm,
                                         &secHlr, emitHidden)) {
                    slicedCountOut++;
                    continue;
                }
            }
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
                           true, 0.18, (cls == QLatin1String("IFCWINDOW") ? 4 : 8), QString(), padMm);
            slicedCountOut++;
        }
    }

    if (!ctx.isAecBuilding) {
        const double scHint = (opts.requestedScaleDenom > 0.0)
            ? opts.requestedScaleDenom
            : std::max(1.0, std::ceil(ctx.maxExtentMm / 120.0));
        const AiVec3d secViewDir = alongX ? AiVec3d{0.0, -1.0, 0.0} : AiVec3d{-1.0, 0.0, 0.0};
        auto secProjFn = [alongX](const AiVec3d &p) {
            return AiPoint2dMm{alongX ? p.x : p.y, p.z};
        };
        emitMechanicalCenterlines(sceneOut, ctx, secProjFn, secViewDir, scHint, padMm);
    }

    if (rawUStations.size() < 2) {
        rawUStations << uMin << uMax;
    }
    const QList<double> uStations = clusterStationsMm(rawUStations, stationTolMm, stationMinGapMm);
    const QList<double> zStations = clusterStationsMm(rawZStations, ctx.isAecBuilding ? 120.0 : stationTolMm, stationMinGapMm);
    if (ctx.isAecBuilding) {
        for (int i = 0; i < uStations.size(); ++i) {
            const QString lbl = alongX ? QString::number(i + 1) : QStringLiteral("Y%1").arg(i + 1);
            sceneOut.datumGrid.xAxes.append(AiDatumLine2d{lbl, uStations.at(i), lbl});
        }
    }

    addExteriorHorizDims(sceneOut, uStations, QStringLiteral("sec_u"));
    addExteriorVertDims(sceneOut, zStations, QStringLiteral("sec_z"));

    if (ctx.isAecBuilding) {
        const QString profId = AiDomainGuide::normalizeStandardsProfileId(opts.standardsProfile);
        double prevZ = -1e9;
        bool stag = false;
        for (int i = 0; i < zStations.size(); ++i) {
            const double z = zStations.at(i);
            stag = (i > 0 && std::abs(z - prevZ) < 1100.0) ? !stag : false;
            prevZ = z;
            addLevelMarkRight(sceneOut, QStringLiteral("sec_%1").arg(i), uMax, z, stag, profId);
        }
    }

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

    const double minSpanMm = ctx.isAecBuilding ? 50.0 : 0.05;
    const double padMm = ctx.isAecBuilding ? 25.0 : 0.5;
    const double stationTolMm = ctx.isAecBuilding ? 65.0 : std::max(0.5, ctx.maxExtentMm * 0.015);
    const double stationMinGapMm = ctx.isAecBuilding ? 5.0 : std::max(0.2, stationTolMm * 0.1);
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

    const double facePerpTarget = (sideKey == QLatin1String("south")) ? ctx.minYMm
        : (sideKey == QLatin1String("north") ? ctx.maxYMm
        : (sideKey == QLatin1String("east") ? ctx.maxXMm : ctx.minXMm));

    QList<double> rawUStations{uMin, uMax};
    QList<double> rawZStations;
    if (ctx.isAecBuilding) {
        rawZStations.append(ctx.groundZMm);
        for (double ez : ctx.storeyElevsMm) rawZStations.append(ez);
    } else {
        rawZStations.append(ctx.minZMm);
    }
    rawZStations.append(ctx.maxZMm);

    const bool emitHidden = opts.hasIncludeHiddenLines ? opts.includeHiddenLines : (!ctx.isAecBuilding);
    auto facProjFn = [&](const AiVec3d &p) { return AiPoint2dMm{mapU(p.x, p.y), p.z}; };
    const HlrOccluderBvh facHlr = HlrOccluderBvh::buildFromScene(ctx, facProjFn, viewDirUnit);
    QSet<QSegKey2d> facVisSeen;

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
        if (itemUMax - itemUMin < minSpanMm && it.maxZMm - it.minZMm < minSpanMm) continue;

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
                           true, 0.25, 4, QString(), padMm);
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
        } else {
            // Project arbitrary solid/proxy/mechanical elements truthfully via 3D faces with HLR!
            const bool projected = projectItemFacesTo2d(
                sceneOut, it,
                QStringLiteral("ifc_fac_obj_%1").arg(++seq),
                QStringLiteral("IR_Фасад_Контур"),
                facProjFn,
                viewDirUnit,
                0.25, 7, padMm,
                &facHlr, emitHidden, &facVisSeen);
            if (!projected && itemUMax - itemUMin >= minSpanMm && it.maxZMm - it.minZMm >= minSpanMm) {
                addPolySpecial(sceneOut,
                               QStringLiteral("ifc_fac_objbox_%1").arg(seq),
                               QStringLiteral("IR_Фасад_Контур"),
                               {
                                   AiPoint2dMm{itemUMin, it.minZMm},
                                   AiPoint2dMm{itemUMax, it.minZMm},
                                   AiPoint2dMm{itemUMax, it.maxZMm},
                                   AiPoint2dMm{itemUMin, it.maxZMm}
                               },
                               true, 0.25, 7, QString(), padMm);
            }
            rawUStations.append(itemUMin);
            rawUStations.append(itemUMax);
            rawZStations.append(it.minZMm);
            rawZStations.append(it.maxZMm);
            slicedCountOut++;
        }
    }

    if (!ctx.isAecBuilding) {
        const double scHint = (opts.requestedScaleDenom > 0.0)
            ? opts.requestedScaleDenom
            : std::max(1.0, std::ceil(ctx.maxExtentMm / 120.0));
        emitMechanicalCenterlines(sceneOut, ctx, facProjFn, viewDirUnit, scHint, padMm);
    }

    const QList<double> uStations = clusterStationsMm(rawUStations, stationTolMm, stationMinGapMm);
    const QList<double> zStations = clusterStationsMm(rawZStations, ctx.isAecBuilding ? 120.0 : stationTolMm, stationMinGapMm);
    if (ctx.isAecBuilding) {
        for (int i = 0; i < uStations.size(); ++i) {
            const QString lbl = alongX ? QString::number(i + 1) : QStringLiteral("Y%1").arg(i + 1);
            sceneOut.datumGrid.xAxes.append(AiDatumLine2d{lbl, uStations.at(i), lbl});
        }
    }
    addExteriorHorizDims(sceneOut, uStations, QStringLiteral("fac_u_%1").arg(sideKey));
    addExteriorVertDims(sceneOut, zStations, QStringLiteral("fac_z_%1").arg(sideKey));

    if (ctx.isAecBuilding) {
        const QString profId = AiDomainGuide::normalizeStandardsProfileId(opts.standardsProfile);
        double prevZ = -1e9;
        bool stag = false;
        for (int i = 0; i < zStations.size(); ++i) {
            const double z = zStations.at(i);
            stag = (i > 0 && std::abs(z - prevZ) < 1100.0) ? !stag : false;
            prevZ = z;
            addLevelMarkRight(sceneOut, QStringLiteral("fac_%1_%2").arg(sideKey).arg(i), uMax, z, stag, profId);
        }
    }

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
