#include "engineering/AiSpatial3dRouter.h"

#include <QHash>
#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <vector>

namespace {

using Vec3 = std::array<double, 3>;

QString normKey(const QString &s) { return s.trimmed().toLower(); }

bool readVec3Json(const QJsonValue &v, Vec3 &out)
{
    if (!v.isArray()) return false;
    const QJsonArray a = v.toArray();
    if (a.size() < 3) return false;
    for (int i = 0; i < 3; ++i) {
        if (!a.at(i).isDouble() || !std::isfinite(a.at(i).toDouble())) return false;
        out[static_cast<size_t>(i)] = a.at(i).toDouble();
    }
    return true;
}

Vec3 vSub(const Vec3 &a, const Vec3 &b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3 vAdd(const Vec3 &a, const Vec3 &b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec3 vScale(const Vec3 &a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double vLen(const Vec3 &a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }
Vec3 vNorm(const Vec3 &a)
{
    const double l = vLen(a);
    return l > 1e-9 ? Vec3{a[0] / l, a[1] / l, a[2] / l} : Vec3{1.0, 0.0, 0.0};
}

double halfWidthOf(const AiSpatial3dConnectionSpec &c)
{
    return (c.diameterMm > 0.0) ? 0.5 * c.diameterMm : 0.5 * std::max(c.widthMm, 20.0);
}
double halfHeightOf(const AiSpatial3dConnectionSpec &c)
{
    return (c.diameterMm > 0.0) ? 0.5 * c.diameterMm : 0.5 * std::max(c.heightMm, 20.0);
}

QString lookupScopeOwner(const QJsonObject &ownerScopes, const QStringList &keys, const QString &fallback)
{
    const QJsonObject owners = ownerScopes.value(QStringLiteral("owners")).toObject();
    for (const QString &k : keys) {
        for (auto it = owners.constBegin(); it != owners.constEnd(); ++it) {
            if (it.key().trimmed().compare(k, Qt::CaseInsensitive) == 0 && it.value().isString()) {
                const QString val = it.value().toString().trimmed();
                if (!val.isEmpty()) return val;
            }
        }
    }
    return fallback;
}

bool segmentIntersectsAabb(const Vec3 &a, const Vec3 &b, const Vec3 &lo, const Vec3 &hi, double eps = 0.0, Vec3 *hitMidOut = nullptr)
{
    const double tMinInit = 0.0;
    const double tMaxInit = 1.0;
    double t0 = tMinInit;
    double t1 = tMaxInit;
    const double loArr[3] = {lo[0] + eps, lo[1] + eps, lo[2] + eps};
    const double hiArr[3] = {hi[0] - eps, hi[1] - eps, hi[2] - eps};
    if (loArr[0] > hiArr[0] || loArr[1] > hiArr[1] || loArr[2] > hiArr[2]) return false;

    for (int i = 0; i < 3; ++i) {
        const double d = b[static_cast<size_t>(i)] - a[static_cast<size_t>(i)];
        if (std::abs(d) < 1e-9) {
            if (a[static_cast<size_t>(i)] <= loArr[i] || a[static_cast<size_t>(i)] >= hiArr[i]) return false;
        } else {
            double ood = 1.0 / d;
            double nearT = (loArr[i] - a[static_cast<size_t>(i)]) * ood;
            double farT = (hiArr[i] - a[static_cast<size_t>(i)]) * ood;
            if (nearT > farT) std::swap(nearT, farT);
            t0 = std::max(t0, nearT);
            t1 = std::min(t1, farT);
            if (t0 > t1) return false;
        }
    }
    if (t1 - t0 <= 1e-6) return false;
    if (hitMidOut) {
        const double tm = 0.5 * (t0 + t1);
        *hitMidOut = vAdd(a, vScale(vSub(b, a), tm));
    }
    return true;
}

bool pointInsideAabb(const Vec3 &p, const Vec3 &lo, const Vec3 &hi)
{
    return p[0] > lo[0] && p[0] < hi[0] &&
           p[1] > lo[1] && p[1] < hi[1] &&
           p[2] > lo[2] && p[2] < hi[2];
}

void pushUniqueSorted(std::vector<double> &vals, double tol = 2.0)
{
    if (vals.empty()) return;
    std::sort(vals.begin(), vals.end());
    std::vector<double> out;
    out.reserve(vals.size());
    out.push_back(vals.front());
    for (size_t i = 1; i < vals.size(); ++i) {
        if (vals[i] - out.back() >= tol) out.push_back(vals[i]);
    }
    if (out.size() > 38) {
        std::vector<double> reduced;
        reduced.reserve(38);
        for (int i = 0; i < 38; ++i) {
            const size_t idx = (i * (out.size() - 1)) / 37;
            reduced.push_back(out[idx]);
        }
        vals = std::move(reduced);
        return;
    }
    vals = std::move(out);
}

QList<Vec3> simplifyCollinear(const QList<Vec3> &pts)
{
    if (pts.size() <= 2) return pts;
    QList<Vec3> out;
    out.append(pts.first());
    for (int i = 1; i + 1 < pts.size(); ++i) {
        const Vec3 d1 = vSub(pts[i], out.last());
        const Vec3 d2 = vSub(pts[i + 1], pts[i]);
        const double l1 = vLen(d1), l2 = vLen(d2);
        if (l1 < 0.5) continue;
        if (l2 < 0.5) continue;
        const Vec3 n1 = vScale(d1, 1.0 / l1);
        const Vec3 n2 = vScale(d2, 1.0 / l2);
        const double dot = n1[0] * n2[0] + n1[1] * n2[1] + n1[2] * n2[2];
        if (dot > 0.999) continue; // collinear
        out.append(pts[i]);
    }
    if (vLen(vSub(pts.last(), out.last())) > 0.5 || out.size() == 1) {
        out.append(pts.last());
    }
    return out;
}

double corridorMultiplierForSegment(const Vec3 &a, const Vec3 &b, const QList<AiSpatial3dCorridor> &corridors)
{
    const Vec3 mid = vScale(vAdd(a, b), 0.5);
    double best = 1.0;
    for (const AiSpatial3dCorridor &c : corridors) {
        if (pointInsideAabb(mid, c.minMm, c.maxMm) && c.costMultiplier > 0.05) {
            best = std::min(best, c.costMultiplier);
        }
    }
    return best;
}

AiTwinRoute3d buildRouteObject(const AiSpatial3dConnectionSpec &spec, const QList<Vec3> &wps)
{
    AiTwinRoute3d rt;
    rt.id = spec.id;
    rt.fromPortId = spec.fromPortId;
    rt.toPortId = spec.toPortId;
    rt.system = spec.system;
    rt.medium = spec.medium;
    rt.kind = spec.kind.isEmpty() ? QStringLiteral("pipe") : spec.kind;
    rt.diameterMm = spec.diameterMm;
    rt.widthMm = spec.widthMm;
    rt.heightMm = spec.heightMm;
    rt.minBendRadiusMm = spec.minBendRadiusMm;
    rt.slopePct = spec.slopePct;
    rt.waypointsMm = wps;
    return rt;
}

bool aabbOverlap(const Vec3 &aLo, const Vec3 &aHi, const Vec3 &bLo, const Vec3 &bHi, double eps = 0.5)
{
    return (aHi[0] - bLo[0] > eps) && (bHi[0] - aLo[0] > eps) &&
           (aHi[1] - bLo[1] > eps) && (bHi[1] - aLo[1] > eps) &&
           (aHi[2] - bLo[2] > eps) && (bHi[2] - aLo[2] > eps);
}

} // namespace

QJsonObject AiSpatial3dRouterReport::toJson() const
{
    QJsonArray rArr;
    for (const AiTwinRoute3d &r : routes) rArr.append(r.toJson());
    QJsonArray reqArr;
    for (const AiInterfaceRequest &req : generatedRequests) reqArr.append(req.toJson());
    QJsonObject o{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("routed_count"), routedCount},
        {QStringLiteral("failed_count"), failedCount},
        {QStringLiteral("hard_clashes_count"), hardClashesCount},
        {QStringLiteral("routes_3d"), rArr},
        {QStringLiteral("interface_requests"), reqArr},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)}
    };
    if (!errorCode.isEmpty()) o.insert(QStringLiteral("error_code"), errorCode);
    if (!error.isEmpty()) o.insert(QStringLiteral("error"), error);
    return o;
}

void AiSpatial3dRouter::extractEnvironmentFromTwin(const AiBuildingIr &ir,
                                                   QList<AiSpatial3dObstacle> &obstaclesOut,
                                                   const QString &defaultBarrierOwner,
                                                   bool includeExistingRoutes)
{
    obstaclesOut.clear();

    // 1. Generic Layer 1 nodes[]
    for (const QJsonValue &nv : ir.nodes) {
        const QJsonObject no = nv.toObject();
        const QString id = no.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty()) continue;
        Vec3 orig{0.0, 0.0, 0.0}, pos{0.0, 0.0, 0.0}, sz{0.0, 0.0, 0.0};
        const bool hasOrig = readVec3Json(no.value(QStringLiteral("origin_mm")), orig);
        const bool hasPos = readVec3Json(no.value(QStringLiteral("position_mm")), pos);
        const bool hasSz = readVec3Json(no.value(QStringLiteral("size_mm")), sz);
        const double sx = hasSz ? sz[0] : no.value(QStringLiteral("dx_mm")).toDouble(0.0);
        const double sy = hasSz ? sz[1] : no.value(QStringLiteral("dy_mm")).toDouble(0.0);
        const double szVal = hasSz ? sz[2] : no.value(QStringLiteral("dz_mm")).toDouble(0.0);
        if (sx <= 0.0 || sy <= 0.0 || szVal <= 0.0) continue;
        if (hasOrig) {
            obstaclesOut.append(AiSpatial3dObstacle{
                id, orig, {orig[0] + sx, orig[1] + sy, orig[2] + szVal},
                lookupScopeOwner(ir.ownerScopes, {QStringLiteral("nodes:%1").arg(id), QStringLiteral("section:nodes")}, QStringLiteral("coord")),
                false, 0.0
            });
        } else if (hasPos) {
            obstaclesOut.append(AiSpatial3dObstacle{
                id,
                {pos[0] - 0.5 * sx, pos[1] - 0.5 * sy, pos[2] - 0.5 * szVal},
                {pos[0] + 0.5 * sx, pos[1] + 0.5 * sy, pos[2] + 0.5 * szVal},
                lookupScopeOwner(ir.ownerScopes, {QStringLiteral("nodes:%1").arg(id), QStringLiteral("section:nodes")}, QStringLiteral("coord")),
                false, 0.0
            });
        }
    }

    // 2. AEC walls (penetrable barriers so router can cross when allowed and emit opening requests)
    for (const AiBuildingWall &w : ir.walls) {
        AiResolvedWall rw;
        if (!ir.resolveWall(w, rw)) continue;
        const AiBuildingLevel *lvl = ir.findLevel(w.level);
        const double z0 = lvl ? lvl->elevationMm : 0.0;
        const double h = (lvl && lvl->clearHeightMm > 0.0) ? lvl->clearHeightMm : 2800.0;
        double z1 = z0 + h;
        if (!w.heightToLevel.isEmpty()) {
            if (const AiBuildingLevel *topLvl = ir.findLevel(w.heightToLevel)) {
                if (topLvl->elevationMm > z0) z1 = topLvl->elevationMm;
            }
        }
        const double ht = 0.5 * std::max(rw.thicknessMm, 80.0);
        const Vec3 lo{std::min(rw.startMm.xMm, rw.endMm.xMm) - ht, std::min(rw.startMm.yMm, rw.endMm.yMm) - ht, z0};
        const Vec3 hi{std::max(rw.startMm.xMm, rw.endMm.xMm) + ht, std::max(rw.startMm.yMm, rw.endMm.yMm) + ht, z1};
        const QString owner = lookupScopeOwner(
            ir.ownerScopes,
            {QStringLiteral("walls:%1").arg(w.id),
             QStringLiteral("domain_data.walls:%1").arg(w.id),
             QStringLiteral("section:domain_data.walls"),
             QStringLiteral("section:walls")},
            defaultBarrierOwner);
        obstaclesOut.append(AiSpatial3dObstacle{w.id, lo, hi, owner, true, 25000.0});
    }

    // 3. Structural columns, beams, footings (hard obstacles) & slabs (penetrable barriers)
    auto addBox = [&](const AiStructuralBoxItem &it, bool barrier) {
        const double hx = 0.5 * it.sizeMm[0], hy = 0.5 * it.sizeMm[1];
        const Vec3 lo = it.isOriginCorner
            ? it.positionMm
            : Vec3{it.positionMm[0] - hx, it.positionMm[1] - hy, it.positionMm[2]};
        const Vec3 hi = {lo[0] + it.sizeMm[0], lo[1] + it.sizeMm[1], lo[2] + it.sizeMm[2]};
        const QString owner = lookupScopeOwner(
            ir.ownerScopes,
            {QStringLiteral("structural:%1").arg(it.id), QStringLiteral("section:structural")},
            defaultBarrierOwner);
        obstaclesOut.append(AiSpatial3dObstacle{it.id, lo, hi, owner, barrier, barrier ? 30000.0 : 0.0});
    };
    for (const AiStructuralBoxItem &it : ir.structural.footings) addBox(it, false);
    for (const AiStructuralBoxItem &it : ir.structural.columns) addBox(it, false);
    for (const AiStructuralBoxItem &it : ir.structural.slabs) addBox(it, true);
    for (const AiStructuralLinearItem &it : ir.structural.beams) {
        const double hw = 0.5 * it.widthMm, hh = 0.5 * it.heightMm;
        obstaclesOut.append(AiSpatial3dObstacle{
            it.id,
            {std::min(it.startMm[0], it.endMm[0]) - hw, std::min(it.startMm[1], it.endMm[1]) - hw, std::min(it.startMm[2], it.endMm[2]) - hh},
            {std::max(it.startMm[0], it.endMm[0]) + hw, std::max(it.startMm[1], it.endMm[1]) + hw, std::max(it.startMm[2], it.endMm[2]) + hh},
            defaultBarrierOwner, false, 0.0
        });
    }

    // 4. Existing routes as hard obstacles so new routes avoid them
    if (includeExistingRoutes) {
        for (const AiTwinRoute3d &rt : ir.routes3d) {
            const double hw = rt.isRound() ? 0.5 * rt.diameterMm : 0.5 * std::max(rt.widthMm, 20.0);
            const double hh = rt.isRound() ? 0.5 * rt.diameterMm : 0.5 * std::max(rt.heightMm, 20.0);
            for (int i = 1; i < rt.waypointsMm.size(); ++i) {
                const Vec3 &a = rt.waypointsMm[i - 1];
                const Vec3 &b = rt.waypointsMm[i];
                obstaclesOut.append(AiSpatial3dObstacle{
                    QStringLiteral("%1_s%2").arg(rt.id).arg(i),
                    {std::min(a[0], b[0]) - hw, std::min(a[1], b[1]) - hw, std::min(a[2], b[2]) - hh},
                    {std::max(a[0], b[0]) + hw, std::max(a[1], b[1]) + hw, std::max(a[2], b[2]) + hh},
                    QStringLiteral("routing"), false, 0.0
                });
            }
        }
    }
}

AiSpatial3dRouterReport AiSpatial3dRouter::routeConnections(const AiSpatial3dRouterRequest &request)
{
    AiSpatial3dRouterReport report;
    QHash<QString, const AiTwinPort3d *> portMap;
    for (const AiTwinPort3d &p : request.ports) {
        if (!p.id.trimmed().isEmpty()) portMap.insert(normKey(p.id), &p);
    }

    QList<AiSpatial3dObstacle> dynamicObs = request.obstacles;

    for (const AiSpatial3dConnectionSpec &conn : request.connections) {
        const AiTwinPort3d *src = portMap.value(normKey(conn.fromPortId), nullptr);
        const AiTwinPort3d *dst = portMap.value(normKey(conn.toPortId), nullptr);
        if (!src || !dst) {
            report.errorCode = QStringLiteral("unknown_port");
            report.error = QStringLiteral("Connection '%1' references unknown port (%2 -> %3).")
                               .arg(conn.id, conn.fromPortId, conn.toPortId);
            report.failedCount++;
            return report;
        }

        const double hw = halfWidthOf(conn);
        const double hh = halfHeightOf(conn);
        const double clr = std::max(0.0, conn.clearanceMm);
        const double infW = hw + clr;
        const double infH = hh + clr;

        const double breakoutDist = std::max({conn.minBendRadiusMm, infW + 25.0, 50.0});
        const Vec3 srcDir = vNorm(src->direction);
        const Vec3 dstDir = vNorm(dst->direction);
        Vec3 pStart = src->positionMm;
        Vec3 pEnd = dst->positionMm;
        Vec3 boStart = vAdd(pStart, vScale(srcDir, breakoutDist));
        Vec3 boEnd = vAdd(pEnd, vScale(dstDir, breakoutDist));

        // Build inflated obstacles (excluding self host node of start/end ports)
        struct InfObs {
            const AiSpatial3dObstacle *src = nullptr;
            Vec3 lo;
            Vec3 hi;
            bool skip = false;
        };
        std::vector<InfObs> infObs;
        infObs.reserve(static_cast<size_t>(dynamicObs.size()));
        for (const AiSpatial3dObstacle &ob : dynamicObs) {
            InfObs io;
            io.src = &ob;
            io.lo = {ob.minMm[0] - infW, ob.minMm[1] - infW, ob.minMm[2] - infH};
            io.hi = {ob.maxMm[0] + infW, ob.maxMm[1] + infW, ob.maxMm[2] + infH};
            io.skip = false;
            if (!ob.penetrableBarrier &&
                ((!src->nodeId.isEmpty() && normKey(ob.id) == normKey(src->nodeId)) ||
                 (!dst->nodeId.isEmpty() && normKey(ob.id) == normKey(dst->nodeId)))) {
                io.skip = true;
            }
            infObs.push_back(io);
        }

        // If breakout lands inside a hard obstacle, fallback to port point
        auto blockedPoint = [&](const Vec3 &pt) -> bool {
            for (const InfObs &io : infObs) {
                if (!io.skip && !io.src->penetrableBarrier && pointInsideAabb(pt, io.lo, io.hi)) return true;
            }
            return false;
        };
        if (blockedPoint(boStart)) boStart = pStart;
        if (blockedPoint(boEnd)) boEnd = pEnd;

        // Coordinate-compressed 3D orthogonal grid
        std::vector<double> xs{pStart[0], pEnd[0], boStart[0], boEnd[0]};
        std::vector<double> ys{pStart[1], pEnd[1], boStart[1], boEnd[1]};
        std::vector<double> zs{pStart[2], pEnd[2], boStart[2], boEnd[2]};

        double minX = std::min({pStart[0], pEnd[0], boStart[0], boEnd[0]});
        double maxX = std::max({pStart[0], pEnd[0], boStart[0], boEnd[0]});
        double minY = std::min({pStart[1], pEnd[1], boStart[1], boEnd[1]});
        double maxY = std::max({pStart[1], pEnd[1], boStart[1], boEnd[1]});
        double minZ = std::min({pStart[2], pEnd[2], boStart[2], boEnd[2]});
        double maxZ = std::max({pStart[2], pEnd[2], boStart[2], boEnd[2]});

        const double pad = std::max(120.0, breakoutDist + 40.0);
        for (const InfObs &io : infObs) {
            if (io.skip) continue;
            xs.push_back(io.lo[0] - 20.0); xs.push_back(io.hi[0] + 20.0);
            ys.push_back(io.lo[1] - 20.0); ys.push_back(io.hi[1] + 20.0);
            zs.push_back(io.lo[2] - 20.0); zs.push_back(io.hi[2] + 20.0);
            minX = std::min(minX, io.lo[0]); maxX = std::max(maxX, io.hi[0]);
            minY = std::min(minY, io.lo[1]); maxY = std::max(maxY, io.hi[1]);
            minZ = std::min(minZ, io.lo[2]); maxZ = std::max(maxZ, io.hi[2]);
        }
        for (const AiSpatial3dCorridor &c : request.corridors) {
            xs.push_back(c.minMm[0]); xs.push_back(0.5 * (c.minMm[0] + c.maxMm[0])); xs.push_back(c.maxMm[0]);
            ys.push_back(c.minMm[1]); ys.push_back(0.5 * (c.minMm[1] + c.maxMm[1])); ys.push_back(c.maxMm[1]);
            zs.push_back(c.minMm[2]); zs.push_back(0.5 * (c.minMm[2] + c.maxMm[2])); zs.push_back(c.maxMm[2]);
        }
        xs.push_back(minX - pad); xs.push_back(maxX + pad);
        ys.push_back(minY - pad); ys.push_back(maxY + pad);
        zs.push_back(std::max(0.0, minZ - pad)); zs.push_back(maxZ + pad);

        pushUniqueSorted(xs, 2.0);
        pushUniqueSorted(ys, 2.0);
        pushUniqueSorted(zs, 2.0);

        auto nearestIdx = [](const std::vector<double> &arr, double val) -> int {
            int best = 0;
            double bestD = std::abs(arr[0] - val);
            for (size_t i = 1; i < arr.size(); ++i) {
                const double d = std::abs(arr[i] - val);
                if (d < bestD) { bestD = d; best = static_cast<int>(i); }
            }
            return best;
        };

        const int nx = static_cast<int>(xs.size());
        const int ny = static_cast<int>(ys.size());
        const int nz = static_cast<int>(zs.size());
        const int sIx = nearestIdx(xs, boStart[0]), sIy = nearestIdx(ys, boStart[1]), sIz = nearestIdx(zs, boStart[2]);
        const int eIx = nearestIdx(xs, boEnd[0]), eIy = nearestIdx(ys, boEnd[1]), eIz = nearestIdx(zs, boEnd[2]);

        auto cellToIdx = [nx, ny, nz](int x, int y, int z, int dir) -> int {
            return (((x * ny + y) * nz + z) * 7) + dir;
        };
        const int totalStates = nx * ny * nz * 7;
        const double kInf = std::numeric_limits<double>::infinity();
        std::vector<double> dist(static_cast<size_t>(totalStates), kInf);
        std::vector<int> prev(static_cast<size_t>(totalStates), -1);

        struct QNode {
            double f;
            double g;
            int state;
            bool operator>(const QNode &o) const { return f > o.f; }
        };
        auto heuristic = [&](int x, int y, int z) -> double {
            return (std::abs(xs[x] - xs[eIx]) + std::abs(ys[y] - ys[eIy]) + std::abs(zs[z] - zs[eIz])) * 0.35;
        };

        std::priority_queue<QNode, std::vector<QNode>, std::greater<QNode>> pq;
        const int startState = cellToIdx(sIx, sIy, sIz, 6);
        dist[static_cast<size_t>(startState)] = 0.0;
        pq.push({heuristic(sIx, sIy, sIz), 0.0, startState});

        static const int kDx[6] = {1, -1, 0, 0, 0, 0};
        static const int kDy[6] = {0, 0, 1, -1, 0, 0};
        static const int kDz[6] = {0, 0, 0, 0, 1, -1};

        int goalState = -1;
        while (!pq.empty()) {
            const QNode cur = pq.top();
            pq.pop();
            if (cur.g > dist[static_cast<size_t>(cur.state)] + 1e-6) continue;

            const int dir = cur.state % 7;
            int rem = cur.state / 7;
            const int cz = rem % nz; rem /= nz;
            const int cy = rem % ny; rem /= ny;
            const int cx = rem;

            if (cx == eIx && cy == eIy && cz == eIz) {
                goalState = cur.state;
                break;
            }

            const Vec3 a{xs[cx], ys[cy], zs[cz]};
            for (int nd = 0; nd < 6; ++nd) {
                const int nxp = cx + kDx[nd];
                const int nyp = cy + kDy[nd];
                const int nzp = cz + kDz[nd];
                if (nxp < 0 || nxp >= nx || nyp < 0 || nyp >= ny || nzp < 0 || nzp >= nz) continue;
                const Vec3 b{xs[nxp], ys[nyp], zs[nzp]};

                bool blocked = false;
                double barrierCost = 0.0;
                for (const InfObs &io : infObs) {
                    if (io.skip) continue;
                    if (segmentIntersectsAabb(a, b, io.lo, io.hi, 0.5)) {
                        if (io.src->penetrableBarrier && conn.allowBarrierPenetration) {
                            barrierCost += io.src->barrierPenalty;
                        } else {
                            blocked = true;
                            break;
                        }
                    }
                }
                if (blocked) continue;

                const double segLen = vLen(vSub(b, a));
                const double mult = corridorMultiplierForSegment(a, b, request.corridors);
                const double turnPen = (dir != 6 && dir != nd) ? 150.0 : 0.0;
                const double ng = cur.g + segLen * mult + turnPen + barrierCost;
                const int nState = cellToIdx(nxp, nyp, nzp, nd);
                if (ng + 1e-6 < dist[static_cast<size_t>(nState)]) {
                    dist[static_cast<size_t>(nState)] = ng;
                    prev[static_cast<size_t>(nState)] = cur.state;
                    pq.push({ng + heuristic(nxp, nyp, nzp), ng, nState});
                }
            }
        }

        if (goalState < 0) {
            report.errorCode = QStringLiteral("route_blocked");
            report.error = QStringLiteral("Could not find clash-free path for connection '%1' (%2 -> %3).")
                               .arg(conn.id, conn.fromPortId, conn.toPortId);
            report.failedCount++;
            return report;
        }

        QList<Vec3> path;
        for (int st = goalState; st != -1; st = prev[static_cast<size_t>(st)]) {
            int rem = st / 7;
            const int cz = rem % nz; rem /= nz;
            const int cy = rem % ny; rem /= ny;
            const int cx = rem;
            path.prepend(Vec3{xs[cx], ys[cy], zs[cz]});
        }
        // Attach exact start & end port coordinates
        if (vLen(vSub(path.first(), pStart)) > 0.5) path.prepend(pStart);
        if (vLen(vSub(path.last(), pEnd)) > 0.5) path.append(pEnd);
        path = simplifyCollinear(path);

        // Apply optional gravity slope smoothly along horizontal run
        if (conn.slopePct > 0.0 && path.size() >= 2) {
            double totalHoriz = 0.0;
            for (int i = 1; i < path.size(); ++i) {
                totalHoriz += std::hypot(path[i][0] - path[i - 1][0], path[i][1] - path[i - 1][1]);
            }
            if (totalHoriz > 1.0) {
                double accumH = 0.0;
                const double z0 = path.first()[2];
                const double zEnd = path.last()[2];
                const double maxDrop = std::max(0.0, z0 - zEnd);
                const double requiredDrop = totalHoriz * conn.slopePct * 0.01;
                const double effectiveSlope = (requiredDrop <= maxDrop + 1.0) ? (conn.slopePct * 0.01) : (maxDrop / totalHoriz);
                for (int i = 1; i + 1 < path.size(); ++i) {
                    accumH += std::hypot(path[i][0] - path[i - 1][0], path[i][1] - path[i - 1][1]);
                    path[i][2] = z0 - accumH * effectiveSlope;
                }
            }
        }

        // Verify hard clashes against non-barrier obstacles and generate interface_requests for barriers
        QSet<QString> emittedBarriers;
        for (int i = 1; i < path.size(); ++i) {
            const Vec3 &a = path[i - 1];
            const Vec3 &b = path[i];
            for (const InfObs &io : infObs) {
                if (io.skip) continue;
                Vec3 hitMid{0.0, 0.0, 0.0};
                if (io.src->penetrableBarrier) {
                    if (segmentIntersectsAabb(a, b, io.src->minMm, io.src->maxMm, 0.0, &hitMid)) {
                        const QString bk = normKey(io.src->id);
                        if (!emittedBarriers.contains(bk)) {
                            emittedBarriers.insert(bk);
                            AiInterfaceRequest req;
                            req.id = QStringLiteral("IR_OPEN_%1_%2").arg(conn.id, io.src->id);
                            req.fromScope = conn.callerScope.isEmpty() ? QStringLiteral("routing") : conn.callerScope;
                            req.toScope = io.src->ownerScope.isEmpty() ? QStringLiteral("struct") : io.src->ownerScope;
                            req.kind = QStringLiteral("opening");
                            req.targetElementId = io.src->id;
                            req.hasLocation = true;
                            req.locationMm = hitMid;
                            req.hasSize = true;
                            const double sleeve = std::max(hw, hh) * 2.0 + 2.0 * clr + 40.0;
                            req.sizeMm = {sleeve, sleeve, sleeve};
                            req.status = QStringLiteral("open");
                            req.reason = QStringLiteral("Auto-generated penetration opening for route '%1' through '%2'.")
                                             .arg(conn.id, io.src->id);
                            report.generatedRequests.append(req);
                        }
                    }
                } else {
                    const Vec3 rawLo{io.src->minMm[0] + 0.5, io.src->minMm[1] + 0.5, io.src->minMm[2] + 0.5};
                    const Vec3 rawHi{io.src->maxMm[0] - 0.5, io.src->maxMm[1] - 0.5, io.src->maxMm[2] - 0.5};
                    if (segmentIntersectsAabb(a, b, rawLo, rawHi, 0.0)) {
                        report.hardClashesCount++;
                    }
                }
            }
        }

        report.routes.append(buildRouteObject(conn, path));
        report.routedCount++;

        // Add routed segments as obstacles for subsequent connections in the same batch
        for (int i = 1; i < path.size(); ++i) {
            const Vec3 &a = path[i - 1];
            const Vec3 &b = path[i];
            dynamicObs.append(AiSpatial3dObstacle{
                QStringLiteral("%1_seg%2").arg(conn.id).arg(i),
                {std::min(a[0], b[0]) - hw, std::min(a[1], b[1]) - hw, std::min(a[2], b[2]) - hh},
                {std::max(a[0], b[0]) + hw, std::max(a[1], b[1]) + hw, std::max(a[2], b[2]) + hh},
                conn.callerScope, false, 0.0
            });
        }
    }

    report.ok = (report.failedCount == 0 && report.hardClashesCount == 0);
    return report;
}

AiSpatial3dRouterReport AiSpatial3dRouter::routeTwinConnections(const AiBuildingIr &ir,
                                                                const QList<AiSpatial3dConnectionSpec> &connections,
                                                                const QList<AiSpatial3dCorridor> &corridors,
                                                                bool allowBarrierPenetration,
                                                                const QString &callerScope)
{
    AiSpatial3dRouterRequest req;
    req.ports = ir.ports;
    req.corridors = corridors;
    extractEnvironmentFromTwin(ir, req.obstacles, QStringLiteral("struct/walls"), true);
    for (AiSpatial3dConnectionSpec c : connections) {
        c.allowBarrierPenetration = allowBarrierPenetration;
        if (c.callerScope.isEmpty()) c.callerScope = callerScope;
        req.connections.append(c);
    }
    return routeConnections(req);
}
