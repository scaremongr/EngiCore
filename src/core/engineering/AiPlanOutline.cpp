#include "engineering/AiPlanOutline.h"

#include <QHash>
#include <QMap>
#include <QPair>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace {

constexpr double kSnapMm = 1.0;

AiPoint2dMm sub(const AiPoint2dMm &a, const AiPoint2dMm &b) { return {a.xMm - b.xMm, a.yMm - b.yMm}; }
AiPoint2dMm along(const AiPoint2dMm &p, const AiPoint2dMm &d, double k) { return {p.xMm + d.xMm * k, p.yMm + d.yMm * k}; }
double cross(const AiPoint2dMm &a, const AiPoint2dMm &b) { return a.xMm * b.yMm - a.yMm * b.xMm; }
double dot(const AiPoint2dMm &a, const AiPoint2dMm &b) { return a.xMm * b.xMm + a.yMm * b.yMm; }
double len(const AiPoint2dMm &a) { return std::hypot(a.xMm, a.yMm); }

double distanceToSegment(const AiPoint2dMm &p, const AiPoint2dMm &a, const AiPoint2dMm &b)
{
    const AiPoint2dMm d = sub(b, a);
    const double l2 = dot(d, d);
    const double t = l2 > 0.0 ? std::clamp(dot(sub(p, a), d) / l2, 0.0, 1.0) : 0.0;
    return len(sub(p, along(a, d, t)));
}

/// Ends that stop at the face of another wall are moved to its axis.
QList<AiPlanEdge> withJoinedEnds(const QList<AiPlanEdge> &in)
{
    QList<AiPlanEdge> out = in;
    for (int i = 0; i < in.size(); ++i) {
        const double li = len(sub(in.at(i).b, in.at(i).a));
        if (li <= kSnapMm) continue;
        for (int end = 0; end < 2; ++end) {
            const AiPoint2dMm p = end ? in.at(i).b : in.at(i).a;
            const AiPoint2dMm other = end ? in.at(i).a : in.at(i).b;
            const AiPoint2dMm u{(p.xMm - other.xMm) / li, (p.yMm - other.yMm) / li};
            bool joined = false;
            double best = -1.0;
            AiPoint2dMm target;
            for (int j = 0; j < in.size() && !joined; ++j) {
                if (j == i) continue;
                const AiPlanEdge &o = in.at(j);
                if (distanceToSegment(p, o.a, o.b) <= kSnapMm) {
                    joined = true;
                    break;
                }
                const AiPoint2dMm od = sub(o.b, o.a);
                const double lo = len(od);
                if (lo <= kSnapMm) continue;
                const double c = cross(u, od) / lo;
                double gap = 0.0;
                AiPoint2dMm x;
                if (std::abs(c) > 1e-3) {
                    gap = cross(sub(o.a, p), od) / lo / c;
                    x = along(p, u, gap);
                    const double t = dot(sub(x, o.a), od) / lo;
                    if (gap <= 0.0 || gap > o.halfMm / std::abs(c) + kSnapMm || t < -in.at(i).halfMm - kSnapMm ||
                        t > lo + in.at(i).halfMm + kSnapMm) {
                        continue;
                    }
                } else {
                    x = len(sub(o.a, p)) < len(sub(o.b, p)) ? o.a : o.b;
                    gap = len(sub(x, p));
                    if (gap > std::max(in.at(i).halfMm, o.halfMm) + kSnapMm) continue;
                }
                if (best < 0.0 || gap < best) {
                    best = gap;
                    target = x;
                }
            }
            if (!joined && best >= 0.0) (end ? out[i].b : out[i].a) = target;
        }
    }
    return out;
}

struct Graph
{
    QList<AiPoint2dMm> nodes;
    QMap<QPair<int, int>, double> edges; // (smaller, larger node) -> half thickness

    int node(const AiPoint2dMm &p)
    {
        for (int i = 0; i < nodes.size(); ++i) {
            if (len(sub(nodes.at(i), p)) <= kSnapMm) return i;
        }
        nodes.append(p);
        return nodes.size() - 1;
    }
};

Graph buildGraph(const QList<AiPlanEdge> &edges)
{
    Graph g;
    for (int i = 0; i < edges.size(); ++i) {
        const AiPlanEdge &e = edges.at(i);
        const AiPoint2dMm d = sub(e.b, e.a);
        const double l = len(d);
        if (l <= kSnapMm) continue;
        QList<double> cuts{0.0, 1.0};
        for (int j = 0; j < edges.size(); ++j) {
            if (j == i) continue;
            const AiPlanEdge &o = edges.at(j);
            for (const AiPoint2dMm &p : {o.a, o.b}) {
                if (distanceToSegment(p, e.a, e.b) <= kSnapMm) cuts.append(std::clamp(dot(sub(p, e.a), d) / (l * l), 0.0, 1.0));
            }
            const AiPoint2dMm od = sub(o.b, o.a);
            const double c = cross(d, od);
            if (std::abs(c) <= 1e-9 * l * len(od)) continue;
            const double t = cross(sub(o.a, e.a), od) / c;
            const double s = cross(sub(o.a, e.a), d) / c;
            if (t > 0.0 && t < 1.0 && s >= 0.0 && s <= 1.0) cuts.append(t);
        }
        std::sort(cuts.begin(), cuts.end());
        int prev = g.node(e.a);
        for (double t : std::as_const(cuts)) {
            const int n = g.node(along(e.a, d, t));
            if (n == prev) continue;
            double &half = g.edges[{std::min(prev, n), std::max(prev, n)}];
            half = std::max(half, e.halfMm);
            prev = n;
        }
    }
    return g;
}

/// All faces of the planar graph as closed walks, the face is on the left.
QList<QList<int>> faceWalks(const Graph &g)
{
    QHash<int, QList<int>> around; // neighbours counter-clockwise
    for (auto it = g.edges.constBegin(); it != g.edges.constEnd(); ++it) {
        around[it.key().first].append(it.key().second);
        around[it.key().second].append(it.key().first);
    }
    for (auto it = around.begin(); it != around.end(); ++it) {
        const AiPoint2dMm c = g.nodes.at(it.key());
        std::sort(it->begin(), it->end(), [&](int a, int b) {
            const AiPoint2dMm da = sub(g.nodes.at(a), c), db = sub(g.nodes.at(b), c);
            return std::atan2(da.yMm, da.xMm) < std::atan2(db.yMm, db.xMm);
        });
    }
    QList<QList<int>> walks;
    QSet<QPair<int, int>> used;
    for (auto it = g.edges.constBegin(); it != g.edges.constEnd(); ++it) {
        for (const QPair<int, int> &start : {it.key(), qMakePair(it.key().second, it.key().first)}) {
            if (used.contains(start)) continue;
            QList<int> walk;
            QPair<int, int> e = start;
            while (!used.contains(e)) {
                used.insert(e);
                walk.append(e.first);
                const QList<int> &nb = around[e.second];
                const int at = nb.indexOf(e.first);
                e = {e.second, nb.at((at + nb.size() - 1) % nb.size())};
            }
            walks.append(walk);
        }
    }
    return walks;
}

QPair<int, int> edgeKey(int a, int b) { return {std::min(a, b), std::max(a, b)}; }

/// Free ends and links between two closed parts: the same face lies on both sides of such an edge.
void removeBridges(Graph &g)
{
    for (;;) {
        QSet<QPair<int, int>> bridges;
        for (const QList<int> &w : faceWalks(g)) {
            QSet<QPair<int, int>> seen;
            for (int i = 0; i < w.size(); ++i) {
                const auto k = edgeKey(w.at(i), w.at((i + 1) % w.size()));
                if (seen.contains(k)) bridges.insert(k);
                seen.insert(k);
            }
        }
        if (bridges.isEmpty()) return;
        for (const auto &b : std::as_const(bridges)) g.edges.remove(b);
    }
}

/// A walk that touches itself in a node -> loops without repeated nodes.
QList<QList<int>> simpleLoops(const QList<int> &walk)
{
    QList<QList<int>> loops;
    QList<int> path;
    for (int n : walk) {
        const int at = path.indexOf(n);
        if (at >= 0) {
            loops.append(path.mid(at));
            path = path.mid(0, at);
        }
        path.append(n);
    }
    if (path.size() >= 3) loops.append(path);
    return loops;
}

/// halves[i] belongs to the edge from point i to point i + 1.
AiPlanPolygon movedOut(const AiPlanPolygon &poly, const QList<double> &halves, double offsetMm)
{
    AiPlanPolygon out;
    const int n = poly.size();
    for (int i = 0; i < n; ++i) {
        const AiPoint2dMm &p = poly.at(i);
        AiPoint2dMm d1 = sub(p, poly.at((i + n - 1) % n)), d2 = sub(poly.at((i + 1) % n), p);
        const double l1 = len(d1), l2 = len(d2);
        d1 = {d1.xMm / l1, d1.yMm / l1};
        d2 = {d2.xMm / l2, d2.yMm / l2};
        const double h1 = halves.at((i + n - 1) % n) + offsetMm, h2 = halves.at(i) + offsetMm;
        const AiPoint2dMm p1 = along(p, {d1.yMm, -d1.xMm}, h1), p2 = along(p, {d2.yMm, -d2.xMm}, h2);
        const double c = cross(d1, d2);
        if (std::abs(c) < 1e-6) {
            out.append(p1);
            if (len(sub(p2, p1)) > 1e-6) out.append(p2);
            continue;
        }
        const AiPoint2dMm x = along(p1, d1, cross(sub(p2, p1), d2) / c);
        const double limit = 4.0 * std::max(h1, h2);
        if (len(sub(x, p)) > limit) { // very sharp corner: cut it square instead of a long spike
            out.append(along(p1, d1, h1));
            out.append(along(p2, d2, -h2));
        } else {
            out.append(x);
        }
    }
    return aiSimplifiedPolygon(out);
}

} // namespace

double aiPolygonAreaMm2(const AiPlanPolygon &polygon)
{
    double a = 0.0;
    for (int i = 0; i < polygon.size(); ++i) a += cross(sub(polygon.at(i), polygon.first()), sub(polygon.at((i + 1) % polygon.size()), polygon.first()));
    return 0.5 * a;
}

double aiPolygonPerimeterMm(const AiPlanPolygon &polygon)
{
    double p = 0.0;
    for (int i = 0; i < polygon.size(); ++i) p += len(sub(polygon.at((i + 1) % polygon.size()), polygon.at(i)));
    return p;
}

bool aiPolygonContains(const AiPlanPolygon &polygon, const AiPoint2dMm &p)
{
    bool in = false;
    for (int i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
        const AiPoint2dMm &a = polygon.at(i), &b = polygon.at(j);
        if ((a.yMm > p.yMm) != (b.yMm > p.yMm) && p.xMm < (b.xMm - a.xMm) * (p.yMm - a.yMm) / (b.yMm - a.yMm) + a.xMm) in = !in;
    }
    return in;
}

AiPlanPolygon aiClippedByRect(const AiPlanPolygon &polygon, const AiRectMm &rect)
{
    AiPlanPolygon poly = polygon;
    for (int side = 0; side < 4; ++side) {
        // Signed distance to the side, positive inside
        const auto dist = [&](const AiPoint2dMm &p) {
            return side == 0 ? p.xMm - rect.minX : side == 1 ? rect.maxX - p.xMm : side == 2 ? p.yMm - rect.minY : rect.maxY - p.yMm;
        };
        AiPlanPolygon next;
        for (int i = 0; i < poly.size(); ++i) {
            const AiPoint2dMm &a = poly.at(i), &b = poly.at((i + 1) % poly.size());
            const double da = dist(a), db = dist(b);
            if (da >= 0.0) next.append(a);
            if ((da > 0.0 && db < 0.0) || (da < 0.0 && db > 0.0)) next.append(along(a, sub(b, a), da / (da - db)));
        }
        poly = next;
    }
    return poly;
}

AiPlanPolygon aiSimplifiedPolygon(const AiPlanPolygon &polygon)
{
    AiPlanPolygon p = polygon;
    for (bool changed = true; changed && p.size() >= 3;) {
        changed = false;
        for (int i = 0; i < p.size() && p.size() >= 3; ++i) {
            const AiPoint2dMm a = p.at((i + p.size() - 1) % p.size()), b = p.at(i), c = p.at((i + 1) % p.size());
            const AiPoint2dMm d = sub(c, a);
            const bool repeated = len(sub(b, a)) < 1e-3;
            const bool straight = len(d) > 1e-3 && std::abs(cross(sub(b, a), d)) / len(d) < 1e-3 && dot(sub(b, a), sub(c, b)) > 0.0;
            if (repeated || straight) {
                p.removeAt(i--);
                changed = true;
            }
        }
    }
    return p.size() >= 3 ? p : AiPlanPolygon{};
}

bool aiPolygonIsSimple(const AiPlanPolygon &polygon)
{
    const int n = polygon.size();
    if (n < 3) return false;
    for (int i = 0; i < n; ++i) {
        const AiPoint2dMm &a = polygon.at(i), &b = polygon.at((i + 1) % n);
        for (int j = i + 2; j < n; ++j) {
            if (i == 0 && j == n - 1) continue;
            const AiPoint2dMm &c = polygon.at(j), &d = polygon.at((j + 1) % n);
            const double c1 = cross(sub(b, a), sub(c, a)), c2 = cross(sub(b, a), sub(d, a));
            const double c3 = cross(sub(d, c), sub(a, c)), c4 = cross(sub(d, c), sub(b, c));
            if (((c1 > 0.0) != (c2 > 0.0)) && ((c3 > 0.0) != (c4 > 0.0))) return false;
            if (std::min(distanceToSegment(c, a, b), distanceToSegment(a, c, d)) < 1e-3) return false;
        }
    }
    return true;
}

AiPlanOutline aiPlanOutline(const QList<AiPlanEdge> &edges, double offsetMm)
{
    Graph g = buildGraph(withJoinedEnds(edges));
    removeBridges(g);

    struct Loop { AiPlanPolygon poly; QList<double> halves; double area; };
    QList<Loop> loops;
    for (const QList<int> &walk : faceWalks(g)) {
        double area = 0.0;
        for (int i = 0; i < walk.size(); ++i) area += cross(g.nodes.at(walk.at(i)), g.nodes.at(walk.at((i + 1) % walk.size())));
        if (area >= 0.0) continue; // only the outer face of each part runs clockwise
        for (QList<int> nodes : simpleLoops(walk)) {
            std::reverse(nodes.begin(), nodes.end());
            Loop l;
            for (int i = 0; i < nodes.size(); ++i) {
                l.poly.append(g.nodes.at(nodes.at(i)));
                l.halves.append(g.edges.value(edgeKey(nodes.at(i), nodes.at((i + 1) % nodes.size()))));
            }
            l.area = aiPolygonAreaMm2(l.poly);
            if (l.area > 0.0) loops.append(l);
        }
    }
    std::sort(loops.begin(), loops.end(), [](const Loop &a, const Loop &b) { return a.area > b.area; });

    AiPlanOutline out;
    for (const Loop &l : std::as_const(loops)) {
        const AiPoint2dMm c{0.5 * (l.poly.at(0).xMm + l.poly.at(1).xMm), 0.5 * (l.poly.at(0).yMm + l.poly.at(1).yMm)};
        if (std::any_of(out.axes.cbegin(), out.axes.cend(), [&](const AiPlanPolygon &o) { return aiPolygonContains(o, c); })) continue;
        AiPlanPolygon face;
        for (double extra : {offsetMm, 0.0}) {
            face = movedOut(l.poly, l.halves, extra);
            if (aiPolygonIsSimple(face)) break;
        }
        out.axes.append(l.poly);
        out.faces.append(aiPolygonIsSimple(face) ? face : l.poly);
    }
    return out;
}

bool aiLiesOnLoops(const QList<AiPlanPolygon> &loops, const AiPoint2dMm &a, const AiPoint2dMm &b)
{
    constexpr int kSamples = 24;
    for (int s = 0; s < kSamples; ++s) {
        const AiPoint2dMm p = along(a, sub(b, a), (s + 0.5) / kSamples);
        for (const AiPlanPolygon &l : loops) {
            for (int i = 0; i < l.size(); ++i) {
                const AiPoint2dMm &q = l.at(i), &r = l.at((i + 1) % l.size());
                const double lq = len(sub(r, q));
                const bool parallel = lq > 0.0 && std::abs(cross(sub(b, a), sub(r, q))) <= 0.01 * len(sub(b, a)) * lq;
                if (parallel && distanceToSegment(p, q, r) <= kSnapMm) return true;
            }
        }
    }
    return false;
}
