#include "engineering/AiSolidMesh.h"

#include <QHash>
#include <QSet>
#include <QPair>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace
{
using namespace AiSolid;

constexpr double kPi = 3.14159265358979323846;

AiVec3d newell(const Loop &v)
{
    // Relative to the first vertex: coordinates of georeferenced models would lose digits otherwise.
    AiVec3d n;
    for (int i = 1; i + 1 < v.size(); ++i) n = add(n, cross(sub(v.at(i), v.first()), sub(v.at(i + 1), v.first())));
    return n; // length = 2 * area
}

struct GridCell
{
    qint64 x = 0, y = 0, z = 0;
    bool operator==(const GridCell &o) const { return x == o.x && y == o.y && z == o.z; }
};
size_t qHash(const GridCell &c, size_t seed = 0) { return qHashMulti(seed, c.x, c.y, c.z); }
GridCell cellOf(const AiVec3d &p, double size)
{
    return {qint64(std::floor(p.x / size)), qint64(std::floor(p.y / size)), qint64(std::floor(p.z / size))};
}

struct Box
{
    AiVec3d lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};

    void add(const AiVec3d &p)
    {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    void add(const Box &b) { add(b.lo); add(b.hi); }
    bool touches(const Box &b, double tol) const
    {
        return lo.x <= b.hi.x + tol && b.lo.x <= hi.x + tol && lo.y <= b.hi.y + tol && b.lo.y <= hi.y + tol
            && lo.z <= b.hi.z + tol && b.lo.z <= hi.z + tol;
    }
    double distance(const Box &b) const
    {
        const double dx = std::max({0.0, b.lo.x - hi.x, lo.x - b.hi.x});
        const double dy = std::max({0.0, b.lo.y - hi.y, lo.y - b.hi.y});
        const double dz = std::max({0.0, b.lo.z - hi.z, lo.z - b.hi.z});
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }
};

struct Poly
{
    std::vector<AiVec3d> v;
    AiVec3d n;
    double d = 0.0; // plane: dot(n, p) = d
    Box box;

    void finish()
    {
        box = {};
        for (const AiVec3d &p : v) box.add(p);
    }
    double dist(const AiVec3d &p) const { return dot(n, p) - d; }
};

using Polys = std::vector<Poly>;

Polys toPolys(const Faces &faces, const AiVec3d &origin)
{
    Polys out;
    out.reserve(size_t(faces.size()));
    for (const AiFace3d &f : faces) {
        if (f.vertices.size() < 3) continue;
        Poly p;
        p.v.reserve(size_t(f.vertices.size()));
        for (const AiVec3d &q : f.vertices) p.v.push_back(sub(q, origin));
        p.n = f.normal;
        double d = 0.0;
        for (const AiVec3d &q : p.v) d += dot(p.n, q);
        p.d = d / double(p.v.size());
        p.finish();
        out.push_back(std::move(p));
    }
    return out;
}

/// Cuts a convex polygon by a plane. A polygon that only touches the plane goes to one side whole.
void split(const Poly &p, const AiVec3d &n, double d, Poly *front, Poly *back, bool &hasFront, bool &hasBack)
{
    hasFront = hasBack = false;
    std::vector<double> s;
    s.reserve(p.v.size());
    double lo = 0.0, hi = 0.0;
    for (const AiVec3d &q : p.v) {
        double t = dot(n, q) - d;
        if (std::fabs(t) < kEps) t = 0.0;
        lo = std::min(lo, t);
        hi = std::max(hi, t);
        s.push_back(t);
    }
    if (hi <= 0.0) { *back = p; hasBack = true; return; }
    if (lo >= 0.0) { *front = p; hasFront = true; return; }
    front->v.clear();
    back->v.clear();
    front->n = back->n = p.n;
    front->d = back->d = p.d;
    for (size_t i = 0; i < p.v.size(); ++i) {
        const size_t j = (i + 1) % p.v.size();
        if (s[i] >= 0.0) front->v.push_back(p.v[i]);
        if (s[i] <= 0.0) back->v.push_back(p.v[i]);
        if (s[i] * s[j] < 0.0) {
            const AiVec3d q = add(p.v[i], mul(sub(p.v[j], p.v[i]), s[i] / (s[i] - s[j])));
            front->v.push_back(q);
            back->v.push_back(q);
        }
    }
    hasFront = front->v.size() >= 3;
    hasBack = back->v.size() >= 3;
    if (hasFront) front->finish();
    if (hasBack) back->finish();
}

double polyArea(const Poly &p)
{
    AiVec3d n;
    for (size_t i = 1; i + 1 < p.v.size(); ++i) n = add(n, cross(sub(p.v[i], p.v[0]), sub(p.v[i + 1], p.v[0])));
    return 0.5 * length(n);
}

/// Splits `a` along the parts of `b` that really reach it, so that no fragment crosses the surface of the other body.
bool cutBy(Poly start, const Polys &b, const std::vector<int> &near, Polys &out, size_t limit)
{
    Polys work{std::move(start)}, next;
    for (int bi : near) {
        const Poly &q = b[size_t(bi)];
        next.clear();
        for (Poly &f : work) {
            if (!f.box.touches(q.box, kEps)) { next.push_back(std::move(f)); continue; }
            bool above = false, below = false;
            for (const AiVec3d &p : f.v) {
                const double t = q.dist(p);
                above |= t > kEps;
                below |= t < -kEps;
            }
            const bool coplanar = !above && !below;
            if (!coplanar) {
                if (!(above && below)) { next.push_back(std::move(f)); continue; }
                // The polygon of b must reach the plane of f and overlap f along the common line.
                double qLo = 0.0, qHi = 0.0;
                for (const AiVec3d &p : q.v) {
                    const double t = f.dist(p);
                    qLo = std::min(qLo, t);
                    qHi = std::max(qHi, t);
                }
                if (qHi < kEps && qLo > -kEps) { next.push_back(std::move(f)); continue; }
                const AiVec3d line = normalized(cross(f.n, q.n));
                auto span = [&line](const std::vector<AiVec3d> &v, auto &&dist, double &lo, double &hi) {
                    lo = 1e300; hi = -1e300;
                    for (size_t i = 0; i < v.size(); ++i) {
                        const size_t j = (i + 1) % v.size();
                        const double si = dist(v[i]), sj = dist(v[j]);
                        if (std::fabs(si) <= kEps) { const double t = dot(line, v[i]); lo = std::min(lo, t); hi = std::max(hi, t); }
                        if ((si > kEps && sj < -kEps) || (si < -kEps && sj > kEps)) {
                            const double t = dot(line, add(v[i], mul(sub(v[j], v[i]), si / (si - sj))));
                            lo = std::min(lo, t);
                            hi = std::max(hi, t);
                        }
                    }
                };
                double aLo, aHi, bLo, bHi;
                span(f.v, [&q](const AiVec3d &p) { return q.dist(p); }, aLo, aHi);
                span(q.v, [&f](const AiVec3d &p) { return f.dist(p); }, bLo, bHi);
                if (aLo > aHi || bLo > bHi || std::min(aHi, bHi) - std::max(aLo, bLo) <= kEps) {
                    next.push_back(std::move(f));
                    continue;
                }
                Poly fr, bk;
                bool hf = false, hb = false;
                split(f, q.n, q.d, &fr, &bk, hf, hb);
                if (hf) next.push_back(std::move(fr));
                if (hb) next.push_back(std::move(bk));
                continue;
            }
            // Same plane: cut off everything outside the outline of q.
            Poly rest = std::move(f);
            bool restValid = true;
            Polys outside;
            for (size_t i = 0; i < q.v.size() && restValid; ++i) {
                const AiVec3d &e0 = q.v[i], &e1 = q.v[(i + 1) % q.v.size()];
                const AiVec3d side = normalized(cross(sub(e1, e0), q.n), {}); // looks out of q
                if (length(side) < 0.5) continue;
                Poly fr, bk;
                bool hf = false, hb = false;
                split(rest, side, dot(side, e0), &fr, &bk, hf, hb);
                if (hf) outside.push_back(std::move(fr));
                restValid = hb;
                if (hb) rest = std::move(bk);
            }
            if (!restValid && outside.size() == 1) { next.push_back(std::move(outside.front())); continue; }
            for (Poly &o : outside) next.push_back(std::move(o));
            if (restValid) next.push_back(std::move(rest));
        }
        work.swap(next);
        if (work.size() + out.size() > limit) return false;
    }
    for (Poly &f : work) if (polyArea(f) > 1e-12) out.push_back(std::move(f));
    return true;
}

/// Bounding volume tree over convex polygons for ray casting and neighbour queries.
class Tree
{
public:
    explicit Tree(const Polys &p) : m_p(p)
    {
        m_idx.resize(p.size());
        for (size_t i = 0; i < p.size(); ++i) m_idx[i] = int(i);
        if (!p.empty()) build(0, int(p.size()));
    }

    template <class Fn> void overlapping(const Box &b, double tol, Fn &&fn) const
    {
        if (m_nodes.empty()) return;
        std::vector<int> stack{0};
        while (!stack.empty()) {
            const Node &n = m_nodes[size_t(stack.back())];
            stack.pop_back();
            if (!n.box.touches(b, tol)) continue;
            if (n.left < 0) {
                for (int i = n.from; i < n.to; ++i) if (m_p[size_t(m_idx[size_t(i)])].box.touches(b, tol)) fn(m_idx[size_t(i)]);
            } else {
                stack.push_back(n.left);
                stack.push_back(n.right);
            }
        }
    }

    /// Winding number of the surface around the point.
    int winding(const AiVec3d &p) const
    {
        static const AiVec3d dirs[] = {{0.8317, 0.5321, 0.1592}, {-0.2713, 0.6917, 0.6693}, {0.1973, -0.4139, 0.8887},
                                       {-0.6143, -0.3571, -0.7036}};
        for (const AiVec3d &dir : dirs) {
            int w = 0;
            if (cast(p, normalized(dir), w)) return w;
        }
        // Every ray went through an edge: the solid angle has no such cases.
        double omega = 0.0;
        for (const Poly &q : m_p) {
            for (size_t i = 1; i + 1 < q.v.size(); ++i) {
                const AiVec3d a = sub(q.v[0], p), b = sub(q.v[i], p), c = sub(q.v[i + 1], p);
                const double la = length(a), lb = length(b), lc = length(c);
                omega += 2.0 * std::atan2(dot(a, cross(b, c)), la * lb * lc + dot(a, b) * lc + dot(b, c) * la + dot(c, a) * lb);
            }
        }
        return int(std::lround(omega / (4.0 * kPi)));
    }

private:
    struct Node { Box box; int left = -1, right = -1, from = 0, to = 0; };

    int build(int from, int to)
    {
        const int id = int(m_nodes.size());
        m_nodes.emplace_back();
        Box box;
        for (int i = from; i < to; ++i) box.add(m_p[size_t(m_idx[size_t(i)])].box);
        Node n;
        n.box = box;
        n.from = from;
        n.to = to;
        if (to - from > 4) {
            const double ex = box.hi.x - box.lo.x, ey = box.hi.y - box.lo.y, ez = box.hi.z - box.lo.z;
            const int axis = ex >= ey && ex >= ez ? 0 : (ey >= ez ? 1 : 2);
            auto key = [this, axis](int i) {
                const Box &b = m_p[size_t(i)].box;
                return axis == 0 ? b.lo.x + b.hi.x : (axis == 1 ? b.lo.y + b.hi.y : b.lo.z + b.hi.z);
            };
            const int mid = (from + to) / 2;
            std::nth_element(m_idx.begin() + from, m_idx.begin() + mid, m_idx.begin() + to,
                             [&key](int a, int b) { return key(a) < key(b); });
            n.left = build(from, mid);
            n.right = build(mid, to);
        }
        m_nodes[size_t(id)] = n;
        return id;
    }

    static bool rayHitsBox(const AiVec3d &o, const AiVec3d &d, const Box &b)
    {
        double t0 = 0.0, t1 = 1e300;
        const double os[3] = {o.x, o.y, o.z}, ds[3] = {d.x, d.y, d.z};
        const double lo[3] = {b.lo.x, b.lo.y, b.lo.z}, hi[3] = {b.hi.x, b.hi.y, b.hi.z};
        for (int k = 0; k < 3; ++k) {
            double a = (lo[k] - kEps - os[k]) / ds[k], c = (hi[k] + kEps - os[k]) / ds[k];
            if (a > c) std::swap(a, c);
            t0 = std::max(t0, a);
            t1 = std::min(t1, c);
            if (t0 > t1) return false;
        }
        return true;
    }

    /// false = the ray passes too close to an edge and the count is not reliable.
    bool cast(const AiVec3d &o, const AiVec3d &d, int &w) const
    {
        if (m_nodes.empty()) return true;
        std::vector<int> stack{0};
        while (!stack.empty()) {
            const Node &n = m_nodes[size_t(stack.back())];
            stack.pop_back();
            if (!rayHitsBox(o, d, n.box)) continue;
            if (n.left >= 0) {
                stack.push_back(n.left);
                stack.push_back(n.right);
                continue;
            }
            for (int i = n.from; i < n.to; ++i) {
                const Poly &q = m_p[size_t(m_idx[size_t(i)])];
                const double den = dot(q.n, d), num = -q.dist(o);
                if (std::fabs(den) < 1e-9) {
                    if (std::fabs(num) < 1e-7) return false;
                    continue;
                }
                const double t = num / den;
                if (t <= 0.0) continue;
                const AiVec3d hit = add(o, mul(d, t));
                bool inside = true;
                for (size_t k = 0; k < q.v.size() && inside; ++k) {
                    const AiVec3d e = sub(q.v[(k + 1) % q.v.size()], q.v[k]);
                    const double len = length(e);
                    if (len < 1e-12) continue;
                    const double s = dot(cross(e, sub(hit, q.v[k])), q.n) / len;
                    if (std::fabs(s) < 1e-9) return false;
                    inside = s > 0.0;
                }
                if (inside) w += den > 0.0 ? 1 : -1;
            }
        }
        return true;
    }

    const Polys &m_p;
    std::vector<int> m_idx;
    std::vector<Node> m_nodes;
};

enum class Side { In, Out, OnSame, OnOpposite };

Side classify(const Poly &f, const Polys &b, const Tree &tree, const Box &bBox)
{
    AiVec3d c;
    for (const AiVec3d &p : f.v) c = add(c, p);
    c = mul(c, 1.0 / double(f.v.size()));
    Box at;
    at.add(c);
    if (!at.touches(bBox, kEps)) return Side::Out;
    Side on = Side::In;
    bool isOn = false;
    tree.overlapping(at, 2 * kEps, [&](int i) {
        const Poly &q = b[size_t(i)];
        if (isOn || std::fabs(q.dist(c)) > 2 * kEps) return;
        const double cs = dot(q.n, f.n);
        if (std::fabs(cs) < 0.9999) return;
        for (size_t k = 0; k < q.v.size(); ++k) {
            const AiVec3d e = sub(q.v[(k + 1) % q.v.size()], q.v[k]);
            if (dot(cross(e, sub(c, q.v[k])), q.n) < -kEps * length(e)) return;
        }
        isOn = true;
        on = cs > 0.0 ? Side::OnSame : Side::OnOpposite;
    });
    if (isOn) return on;
    return tree.winding(c) > 0 ? Side::In : Side::Out;
}

AiVec3d centreOf(const Faces &a, const Faces &b)
{
    Box box;
    for (const Faces *fs : {&a, &b}) for (const AiFace3d &f : *fs) for (const AiVec3d &p : f.vertices) box.add(p);
    return box.lo.x > box.hi.x ? AiVec3d{} : mul(add(box.lo, box.hi), 0.5);
}

double pointSegment(const AiVec3d &p, const AiVec3d &a, const AiVec3d &b, AiVec3d &q)
{
    const AiVec3d ab = sub(b, a);
    const double l2 = dot(ab, ab);
    const double t = l2 > 0.0 ? std::clamp(dot(sub(p, a), ab) / l2, 0.0, 1.0) : 0.0;
    q = add(a, mul(ab, t));
    return length(sub(p, q));
}

double segmentSegment(const AiVec3d &p1, const AiVec3d &q1, const AiVec3d &p2, const AiVec3d &q2, AiVec3d &c1, AiVec3d &c2)
{
    const AiVec3d d1 = sub(q1, p1), d2 = sub(q2, p2), r = sub(p1, p2);
    const double a = dot(d1, d1), e = dot(d2, d2), b = dot(d1, d2), c = dot(d1, r), f = dot(d2, r);
    const double den = a * e - b * b;
    double best = 1e300;
    auto consider = [&](double s, double t) {
        const AiVec3d x = add(p1, mul(d1, s)), y = add(p2, mul(d2, t));
        const double d = length(sub(x, y));
        if (d < best) { best = d; c1 = x; c2 = y; }
    };
    if (den > 1e-12 * a * e) {
        const double s = (b * f - c * e) / den, t = (a * f - b * c) / den;
        if (s >= 0.0 && s <= 1.0 && t >= 0.0 && t <= 1.0) { consider(s, t); return best; }
    }
    AiVec3d q;
    if (e > 0.0) for (double s : {0.0, 1.0}) { pointSegment(add(p1, mul(d1, s)), p2, q2, q); consider(s, std::clamp(dot(sub(q, p2), d2) / e, 0.0, 1.0)); }
    if (a > 0.0) for (double t : {0.0, 1.0}) { pointSegment(add(p2, mul(d2, t)), p1, q1, q); consider(std::clamp(dot(sub(q, p1), d1) / a, 0.0, 1.0), t); }
    return best;
}

bool insideOutline(const Poly &q, const AiVec3d &p)
{
    for (size_t k = 0; k < q.v.size(); ++k) {
        if (dot(cross(sub(q.v[(k + 1) % q.v.size()], q.v[k]), sub(p, q.v[k])), q.n) < 0.0) return false;
    }
    return true;
}

double polyDistance(const Poly &a, const Poly &b, double best, AiVec3d &atA, AiVec3d &atB)
{
    auto vertices = [&best](const Poly &from, const Poly &to, AiVec3d &x, AiVec3d &y) {
        for (const AiVec3d &p : from.v) {
            const double d = to.dist(p);
            if (std::fabs(d) >= best) continue;
            const AiVec3d foot = sub(p, mul(to.n, d));
            if (insideOutline(to, foot)) { best = std::fabs(d); x = p; y = foot; }
        }
    };
    vertices(a, b, atA, atB);
    vertices(b, a, atB, atA);
    for (size_t i = 0; i < a.v.size(); ++i) {
        for (size_t j = 0; j < b.v.size(); ++j) {
            AiVec3d c1, c2;
            const double d = segmentSegment(a.v[i], a.v[(i + 1) % a.v.size()], b.v[j], b.v[(j + 1) % b.v.size()], c1, c2);
            if (d < best) { best = d; atA = c1; atB = c2; }
        }
    }
    // An edge of one polygon may pierce the inside of the other one.
    auto pierces = [](const Poly &e, const Poly &f, AiVec3d &at) {
        for (size_t i = 0; i < e.v.size(); ++i) {
            const AiVec3d &p = e.v[i], &q = e.v[(i + 1) % e.v.size()];
            const double dp = f.dist(p), dq = f.dist(q);
            if (dp * dq >= 0.0) continue;
            at = add(p, mul(sub(q, p), dp / (dp - dq)));
            if (insideOutline(f, at)) return true;
        }
        return false;
    };
    AiVec3d at;
    if (best > 0.0 && (pierces(a, b, at) || pierces(b, a, at))) { atA = atB = at; return 0.0; }
    return best;
}
} // namespace

namespace AiSolid
{
double length(const AiVec3d &a) { return std::sqrt(dot(a, a)); }

AiVec3d normalized(const AiVec3d &a, const AiVec3d &fallback)
{
    const double l = length(a);
    return l > 1e-15 ? mul(a, 1.0 / l) : fallback;
}

double determinant(const AiMat4d &t)
{
    const auto &m = t.m;
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
         + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

namespace
{
AiFace3d faceOf(Loop v)
{
    AiFace3d f;
    f.normal = normalized(newell(v));
    f.vertices = std::move(v);
    return f;
}

struct P2 { double x, y; int id; };

double cross2(const P2 &o, const P2 &a, const P2 &b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }

double area2(const std::vector<P2> &l)
{
    double s = 0.0;
    for (size_t i = 0; i < l.size(); ++i) {
        const P2 &a = l[i], &b = l[(i + 1) % l.size()];
        s += (a.x - l[0].x) * (b.y - l[0].y) - (b.x - l[0].x) * (a.y - l[0].y);
    }
    return s;
}

bool earClip(std::vector<P2> l, std::vector<std::array<int, 3>> &out)
{
    while (l.size() > 3) {
        const size_t n = l.size();
        int ear = -1;
        double bestQuality = -1.0;
        bool flat = false;
        for (size_t i = 0; i < n; ++i) {
            const P2 &a = l[(i + n - 1) % n], &b = l[i], &c = l[(i + 1) % n];
            const double ab = std::hypot(b.x - a.x, b.y - a.y), bc = std::hypot(c.x - b.x, c.y - b.y), ca = std::hypot(a.x - c.x, a.y - c.y);
            const double cr = cross2(a, b, c), longest = std::max({ab, bc, ca});
            if (std::fabs(cr) <= 1e-9 * longest || longest <= 0.0) { ear = int(i); flat = true; break; }
            if (cr < 0.0) continue;
            const double quality = cr / (longest * longest);
            if (quality <= bestQuality) continue;
            bool empty = true;
            for (size_t k = 0; k < n && empty; ++k) {
                if (k == i || k == (i + 1) % n || k == (i + n - 1) % n) continue;
                const P2 &p = l[k];
                auto same = [&p](const P2 &q) { return std::fabs(p.x - q.x) < 1e-12 && std::fabs(p.y - q.y) < 1e-12; };
                if (same(a) || same(b) || same(c)) continue; // the bridge to a hole repeats its two points
                empty = !(cross2(a, b, p) >= 0.0 && cross2(b, c, p) >= 0.0 && cross2(c, a, p) >= 0.0);
            }
            if (empty) {
                bestQuality = quality;
                ear = int(i);
                if (quality > 0.5 || n > 400) break; // good enough; long outlines must stay fast
            }
        }
        if (ear < 0) return false;
        const size_t i = size_t(ear);
        if (!flat) out.push_back({l[(i + n - 1) % n].id, l[i].id, l[(i + 1) % n].id});
        l.erase(l.begin() + ear);
    }
    if (l.size() == 3 && cross2(l[0], l[1], l[2]) > 0.0) out.push_back({l[0].id, l[1].id, l[2].id});
    return true;
}
} // namespace

bool appendPolygon(const Loop &outerIn, const QList<Loop> &holesIn, Faces &out)
{
    auto clean = [](const Loop &l) {
        Loop r;
        for (const AiVec3d &p : l) if (r.isEmpty() || length(sub(r.last(), p)) > 1e-9) r.append(p);
        while (r.size() > 1 && length(sub(r.first(), r.last())) <= 1e-9) r.removeLast();
        return r;
    };
    const Loop outer = clean(outerIn);
    if (outer.size() < 3) return true; // degenerate, nothing to draw
    const AiVec3d raw = newell(outer);
    if (length(raw) < 1e-14) return true;
    const AiVec3d n = normalized(raw);
    double off = 0.0;
    for (const AiVec3d &p : outer) off = std::max(off, std::fabs(dot(n, sub(p, outer.first()))));

    const AiVec3d u = normalized(std::fabs(n.z) < 0.9 ? cross({0, 0, 1}, n) : cross({0, 1, 0}, n)), v = cross(n, u);
    QList<AiVec3d> pts;
    auto project = [&](const Loop &l) {
        std::vector<P2> r;
        for (const AiVec3d &p : l) {
            const AiVec3d q = sub(p, outer.first());
            r.push_back({dot(q, u), dot(q, v), int(pts.size())});
            pts.append(p);
        }
        return r;
    };
    std::vector<P2> loop = project(outer);
    std::vector<std::vector<P2>> holes;
    for (const Loop &h : holesIn) {
        const Loop c = clean(h);
        if (c.size() < 3) continue;
        std::vector<P2> l = project(c);
        if (area2(l) > 0.0) std::reverse(l.begin(), l.end());
        holes.push_back(std::move(l));
    }

    // 32 is the limit of the edge masks used by the 3D view.
    if (holes.empty() && (outer.size() == 3 || (outer.size() <= 31 && off < kEps))) {
        bool convex = true;
        double turn = 0.0;
        for (size_t i = 0; i < loop.size() && convex; ++i) {
            const P2 &a = loop[i], &b = loop[(i + 1) % loop.size()], &c = loop[(i + 2) % loop.size()];
            const double cr = cross2(a, b, c);
            convex = cr >= -1e-12;
            turn += std::atan2(cr, (b.x - a.x) * (c.x - b.x) + (b.y - a.y) * (c.y - b.y));
        }
        if (convex && turn < 3.0 * kPi) { // a star polygon turns more than once
            out.append(faceOf(outer));
            return true;
        }
    }

    // Join each hole to the outline through the closest visible pair of points, from the rightmost hole to the left.
    std::sort(holes.begin(), holes.end(), [](const std::vector<P2> &a, const std::vector<P2> &b) {
        auto maxX = [](const std::vector<P2> &l) { double m = -1e300; for (const P2 &p : l) m = std::max(m, p.x); return m; };
        return maxX(a) > maxX(b);
    });
    for (size_t h = 0; h < holes.size(); ++h) {
        const std::vector<P2> &hole = holes[h];
        auto blocked = [&](const P2 &a, const P2 &b) {
            auto crosses = [&](const std::vector<P2> &l) {
                for (size_t i = 0; i < l.size(); ++i) {
                    const P2 &c = l[i], &d = l[(i + 1) % l.size()];
                    const double s1 = cross2(a, b, c), s2 = cross2(a, b, d), s3 = cross2(c, d, a), s4 = cross2(c, d, b);
                    if (((s1 > 1e-12 && s2 < -1e-12) || (s1 < -1e-12 && s2 > 1e-12)) &&
                        ((s3 > 1e-12 && s4 < -1e-12) || (s3 < -1e-12 && s4 > 1e-12))) return true;
                    // A vertex lying strictly on the bridge.
                    const double len2 = (b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y);
                    const double t = ((c.x - a.x) * (b.x - a.x) + (c.y - a.y) * (b.y - a.y)) / len2;
                    if (std::fabs(s1) <= 1e-12 && t > 1e-9 && t < 1.0 - 1e-9) return true;
                }
                return false;
            };
            if (crosses(loop)) return true;
            for (size_t k = h; k < holes.size(); ++k) if (crosses(holes[k])) return true;
            return false;
        };
        struct Pair { double d; size_t i, j; };
        std::vector<Pair> pairs;
        for (size_t i = 0; i < loop.size(); ++i)
            for (size_t j = 0; j < hole.size(); ++j) pairs.push_back({std::hypot(loop[i].x - hole[j].x, loop[i].y - hole[j].y), i, j});
        std::sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) { return a.d < b.d; });
        bool joined = false;
        for (const Pair &p : pairs) {
            const P2 a = loop[p.i], b = hole[p.j];
            if (p.d > 1e-12) {
                // The bridge must start inside the angle of the outline: its vertices may repeat after earlier bridges.
                const P2 &prev = loop[(p.i + loop.size() - 1) % loop.size()], &nxt = loop[(p.i + 1) % loop.size()];
                const bool reflex = cross2(prev, a, nxt) < 0.0;
                const bool l1 = cross2(prev, a, b) >= 0.0, l2 = cross2(a, nxt, b) >= 0.0;
                if (reflex ? !(l1 || l2) : !(l1 && l2)) continue;
                if (blocked(a, b)) continue;
            }
            std::vector<P2> joinedLoop(loop.begin(), loop.begin() + ptrdiff_t(p.i) + 1);
            for (size_t k = 0; k <= hole.size(); ++k) joinedLoop.push_back(hole[(p.j + k) % hole.size()]);
            joinedLoop.insert(joinedLoop.end(), loop.begin() + ptrdiff_t(p.i), loop.end());
            loop = std::move(joinedLoop);
            joined = true;
            break;
        }
        if (!joined) return false;
    }

    std::vector<std::array<int, 3>> tris;
    const bool ok = earClip(loop, tris);
    for (const auto &t : tris) out.append(faceOf({pts.at(t[0]), pts.at(t[1]), pts.at(t[2])}));
    return ok;
}

double faceArea(const AiFace3d &f) { return 0.5 * length(newell(f.vertices)); }

double area(const Faces &faces)
{
    double s = 0.0;
    for (const AiFace3d &f : faces) s += faceArea(f);
    return s;
}

double volume(const Faces &faces)
{
    if (faces.isEmpty() || faces.first().vertices.isEmpty()) return 0.0;
    const AiVec3d o = faces.first().vertices.first();
    double v = 0.0;
    for (const AiFace3d &f : faces) {
        if (f.vertices.size() >= 3) v += dot(sub(f.vertices.first(), o), newell(f.vertices));
    }
    return v / 6.0;
}

AiAabb3d bounds(const Faces &faces)
{
    AiAabb3d b;
    for (const AiFace3d &f : faces) for (const AiVec3d &p : f.vertices) b.includePoint(p);
    return b;
}

Faces flipped(const Faces &faces)
{
    Faces out = faces;
    for (AiFace3d &f : out) {
        std::reverse(f.vertices.begin(), f.vertices.end());
        f.normal = mul(f.normal, -1.0);
    }
    return out;
}

Faces transformed(const Faces &faces, const AiMat4d &m)
{
    const bool mirror = determinant(m) < 0.0;
    Faces out;
    out.reserve(faces.size());
    for (const AiFace3d &f : faces) {
        Loop v;
        v.reserve(f.vertices.size());
        for (const AiVec3d &p : f.vertices) v.append(m.transformPoint(p));
        if (mirror) std::reverse(v.begin(), v.end());
        out.append(faceOf(std::move(v)));
    }
    return out;
}

bool closeAndOrient(QList<QList<Loop>> &fs)
{
    // Welded vertex numbers.
    QHash<GridCell, int> grid;
    AiVec3d origin;
    for (const QList<Loop> &f : fs) if (!f.isEmpty() && !f.first().isEmpty()) { origin = f.first().first(); break; }
    QList<AiVec3d> welded;
    auto idOf = [&](const AiVec3d &p) {
        const AiVec3d q = sub(p, origin);
        const GridCell c = cellOf(q, 1e-5);
        for (int dx = -1; dx <= 1; ++dx) for (int dy = -1; dy <= 1; ++dy) for (int dz = -1; dz <= 1; ++dz) {
            const auto it = grid.constFind(GridCell{c.x + dx, c.y + dy, c.z + dz});
            if (it != grid.constEnd() && length(sub(welded.at(it.value()), q)) < 1e-5) return it.value();
        }
        const int id = int(welded.size());
        welded.append(q);
        grid.insert(c, id);
        return id;
    };
    QList<QList<int>> rings;
    QList<int> faceOfRing;
    for (int fi = 0; fi < fs.size(); ++fi) {
        for (const Loop &l : fs.at(fi)) {
            QList<int> ids;
            for (const AiVec3d &p : l) {
                const int id = idOf(p);
                if (ids.isEmpty() || ids.last() != id) ids.append(id);
            }
            while (ids.size() > 1 && ids.first() == ids.last()) ids.removeLast();
            if (ids.size() < 3) continue;
            rings.append(ids);
            faceOfRing.append(fi);
        }
    }
    struct Use { int face; bool forward; };
    QHash<QPair<int, int>, QList<Use>> edges;
    bool closed = false, consistent = true;
    auto countEdges = [&]() {
        edges.clear();
        for (int r = 0; r < rings.size(); ++r) {
            const QList<int> &ids = rings.at(r);
            for (int i = 0; i < ids.size(); ++i) {
                const int a = ids.at(i), b = ids.at((i + 1) % ids.size());
                if (a != b) edges[qMakePair(std::min(a, b), std::max(a, b))].append(Use{faceOfRing.at(r), a < b});
            }
        }
        closed = !edges.isEmpty();
        consistent = true;
        for (const QList<Use> &u : std::as_const(edges)) {
            if (u.size() % 2 != 0) closed = false;
            int sum = 0;
            for (const Use &x : u) sum += x.forward ? 1 : -1;
            if (sum != 0) consistent = false;
        }
    };
    countEdges();
    if (!closed) {
        // A long edge may lie against several short ones (T-joints): put the corners of the short ones on it.
        QSet<int> freeVertices;
        QSet<QPair<int, int>> freeEdges;
        for (auto it = edges.cbegin(); it != edges.cend(); ++it) {
            if (it.value().size() % 2 == 0) continue;
            freeEdges.insert(it.key());
            freeVertices << it.key().first << it.key().second;
        }
        QHash<QPair<int, int>, QList<int>> inner;
        if (double(freeVertices.size()) * double(freeEdges.size()) < 2e7) {
            for (const QPair<int, int> &e : std::as_const(freeEdges)) {
                const AiVec3d a = welded.at(e.first), d = sub(welded.at(e.second), a);
                const double len2 = dot(d, d);
                QList<QPair<double, int>> on;
                for (int v : std::as_const(freeVertices)) {
                    if (v == e.first || v == e.second) continue;
                    const AiVec3d q = sub(welded.at(v), a);
                    const double t = dot(q, d) / len2;
                    if (t > 0.0 && t < 1.0 && length(sub(q, mul(d, t))) < 1e-5) on.append(qMakePair(t, v));
                }
                std::sort(on.begin(), on.end());
                for (const auto &p : on) inner[e].append(p.second);
            }
        }
        if (!inner.isEmpty()) {
            for (QList<int> &ids : rings) {
                QList<int> full;
                for (int i = 0; i < ids.size(); ++i) {
                    const int a = ids.at(i), b = ids.at((i + 1) % ids.size());
                    full.append(a);
                    const QList<int> more = inner.value(qMakePair(std::min(a, b), std::max(a, b)));
                    if (a < b) full.append(more);
                    else for (int k = int(more.size()) - 1; k >= 0; --k) full.append(more.at(k));
                }
                ids = full;
            }
            countEdges();
        }
    }
    if (!consistent) {
        // Turn neighbours so that a common edge is walked in opposite directions.
        QList<QList<QPair<int, bool>>> next(fs.size()); // face, same direction
        for (const QList<Use> &u : std::as_const(edges)) {
            if (u.size() != 2 || u.at(0).face == u.at(1).face) continue;
            const bool same = u.at(0).forward == u.at(1).forward;
            next[u.at(0).face].append(qMakePair(u.at(1).face, same));
            next[u.at(1).face].append(qMakePair(u.at(0).face, same));
        }
        QList<int> state(fs.size(), 0); // 1 = keep, 2 = turn
        for (int s = 0; s < fs.size(); ++s) {
            if (state.at(s) != 0) continue;
            state[s] = 1;
            QList<int> queue{s};
            double vol = 0.0;
            for (int k = 0; k < queue.size(); ++k) {
                const int f = queue.at(k);
                for (const auto &nb : next.at(f)) {
                    const int want = nb.second ? 3 - state.at(f) : state.at(f);
                    if (state.at(nb.first) == 0) {
                        state[nb.first] = want;
                        queue.append(nb.first);
                    } else if (state.at(nb.first) != want) {
                        closed = false; // one-sided surface
                    }
                }
                for (const Loop &l : fs.at(f)) if (l.size() >= 3) vol += (state.at(f) == 1 ? 1.0 : -1.0) * dot(sub(l.first(), origin), newell(l));
            }
            if (vol < 0.0) for (int f : queue) state[f] = 3 - state.at(f);
        }
        for (int f = 0; f < fs.size(); ++f) {
            if (state.at(f) == 2) for (Loop &l : fs[f]) std::reverse(l.begin(), l.end());
        }
    }
    double vol = 0.0;
    for (const QList<Loop> &f : std::as_const(fs)) for (const Loop &l : f) if (l.size() >= 3) vol += dot(sub(l.first(), origin), newell(l));
    if (closed && vol < 0.0) for (QList<Loop> &f : fs) for (Loop &l : f) std::reverse(l.begin(), l.end());
    return closed;
}

bool containsPoint(const Faces &faces, const AiVec3d &p)
{
    const Polys polys = toPolys(faces, p);
    return Tree(polys).winding({}) > 0;
}

bool boolean(const Faces &a, const Faces &b, Op op, Faces &out)
{
    out.clear();
    const AiAabb3d ba = bounds(a), bb = bounds(b);
    if (!ba.valid || !bb.valid || !ba.intersects(bb, kEps)) {
        if (op != Op::Intersect) out = a;
        if (op == Op::Unite) out.append(b);
        return true;
    }
    constexpr size_t kLimit = 400000;
    const AiVec3d origin = centreOf(a, b);
    const Polys pa = toPolys(a, origin), pb = toPolys(b, origin);
    const Tree ta(pa), tb(pb);
    Box boxA, boxB;
    for (const Poly &p : pa) boxA.add(p.box);
    for (const Poly &p : pb) boxB.add(p.box);

    Polys keep;
    auto run = [&](const Polys &from, const Polys &other, const Tree &tree, const Box &otherBox, bool isA) {
        std::vector<int> near;
        Polys parts;
        for (const Poly &p : from) {
            parts.clear();
            near.clear();
            if (p.box.touches(otherBox, kEps)) {
                tree.overlapping(p.box, kEps, [&near](int i) { near.push_back(i); });
                std::sort(near.begin(), near.end());
                if (near.empty()) parts.push_back(p);
                else if (!cutBy(p, other, near, parts, kLimit)) return false;
            } else {
                parts.push_back(p);
            }
            for (Poly &f : parts) {
                const Side s = classify(f, other, tree, otherBox);
                bool use = false;
                if (isA) {
                    use = op == Op::Subtract ? (s == Side::Out || s == Side::OnOpposite)
                        : op == Op::Intersect ? (s == Side::In || s == Side::OnSame)
                                              : (s == Side::Out || s == Side::OnSame);
                } else {
                    use = op == Op::Unite ? s == Side::Out : s == Side::In;
                }
                if (!use) continue;
                if (!isA && op == Op::Subtract) {
                    std::reverse(f.v.begin(), f.v.end());
                    f.n = mul(f.n, -1.0);
                }
                keep.push_back(std::move(f));
            }
            if (keep.size() > kLimit) return false;
        }
        return true;
    };
    if (!run(pa, pb, tb, boxB, true) || !run(pb, pa, ta, boxA, false)) return false;
    out.reserve(qsizetype(keep.size()));
    for (const Poly &p : keep) {
        AiFace3d f;
        f.normal = p.n;
        f.vertices.reserve(qsizetype(p.v.size()));
        for (const AiVec3d &q : p.v) f.vertices.append(add(q, origin));
        out.append(std::move(f));
    }
    return true;
}

double thickness(const Faces &faces)
{
    if (faces.isEmpty()) return 0.0;
    double best = 1e300;
    QList<AiVec3d> done;
    for (const AiFace3d &f : faces) {
        const bool known = std::any_of(done.cbegin(), done.cend(), [&f](const AiVec3d &n) { return std::fabs(dot(n, f.normal)) > 0.99999; });
        if (known) continue;
        done.append(f.normal);
        const AiVec3d o = faces.first().vertices.first();
        double lo = 1e300, hi = -1e300;
        for (const AiFace3d &g : faces) for (const AiVec3d &p : g.vertices) {
            const double t = dot(f.normal, sub(p, o));
            lo = std::min(lo, t);
            hi = std::max(hi, t);
        }
        best = std::min(best, hi - lo);
        if (done.size() >= 64) break; // finely meshed bodies: the direction is found closely enough
    }
    return best;
}

double distance(const Faces &a, const Faces &b, double limit, AiVec3d *atA, AiVec3d *atB)
{
    const AiVec3d origin = centreOf(a, b);
    const Polys pa = toPolys(a, origin), pb = toPolys(b, origin);
    const Tree tb(pb);
    double best = limit;
    AiVec3d ca, cb;
    for (const Poly &p : pa) {
        std::vector<QPair<double, int>> near;
        tb.overlapping(p.box, best, [&](int i) { near.push_back(qMakePair(p.box.distance(pb[size_t(i)].box), i)); });
        std::sort(near.begin(), near.end());
        for (const auto &c : near) {
            if (c.first >= best) break;
            AiVec3d x, y;
            const double d = polyDistance(p, pb[size_t(c.second)], best, x, y);
            if (d < best) { best = d; ca = x; cb = y; }
        }
        if (best <= 0.0) break;
    }
    if (atA) *atA = add(ca, origin);
    if (atB) *atB = add(cb, origin);
    return best;
}

double distance(const Faces &faces, const AiVec3d &p, double limit)
{
    double best = limit;
    for (const Poly &q : toPolys(faces, p)) { // the point is the origin
        const double d = q.dist({});
        if (std::fabs(d) >= best) continue;
        if (insideOutline(q, mul(q.n, -d))) { best = std::fabs(d); continue; }
        AiVec3d at;
        for (size_t i = 0; i < q.v.size(); ++i) best = std::min(best, pointSegment({}, q.v[i], q.v[(i + 1) % q.v.size()], at));
    }
    return best;
}

double loopArea(const Loop &loop, const AiVec3d &normal) { return loop.size() < 3 ? 0.0 : 0.5 * dot(newell(loop), normal); }

bool section(const Faces &faces, const AiVec3d &origin, const AiVec3d &normalIn, QList<Region> &out)
{
    const AiVec3d n = normalized(normalIn);
    struct Seg { AiVec3d a, b; bool used = false; };
    QList<Seg> segs;
    for (const AiFace3d &f : faces) {
        // A vertex on the plane counts as above it, the same way for every face, so the cut of a closed body is closed.
        const int m = f.vertices.size();
        AiVec3d down, up;
        int found = 0;
        for (int i = 0; i < m; ++i) {
            const AiVec3d &p = f.vertices.at(i), &q = f.vertices.at((i + 1) % m);
            double sp = dot(n, sub(p, origin)), sq = dot(n, sub(q, origin));
            if (std::fabs(sp) < 1e-7) sp = 0.0;
            if (std::fabs(sq) < 1e-7) sq = 0.0;
            if ((sp >= 0.0) == (sq >= 0.0)) continue;
            const AiVec3d x = add(p, mul(sub(q, p), sp / (sp - sq)));
            (sp >= 0.0 ? down : up) = x;
            ++found;
        }
        if (found != 2 || length(sub(up, down)) < 1e-9) continue;
        segs.append(Seg{down, up, false}); // the body stays on the left when looking against n
    }
    // Chain the pieces: the next one starts where the last one ends.
    constexpr double kCell = 1e-4;
    QHash<GridCell, QList<int>> starts;
    auto cell = [&](const AiVec3d &p) { return cellOf(sub(p, origin), kCell); };
    for (int i = 0; i < segs.size(); ++i) starts[cell(segs.at(i).a)].append(i);
    QList<Loop> loops;
    bool ok = true;
    for (int s = 0; s < segs.size(); ++s) {
        if (segs.at(s).used) continue;
        Loop l{segs.at(s).a};
        segs[s].used = true;
        AiVec3d end = segs.at(s).b;
        AiVec3d dir = normalized(sub(segs.at(s).b, segs.at(s).a));
        while (length(sub(end, l.first())) > 1e-5) {
            const auto c = cell(end);
            int best = -1;
            double bestScore = 1e300;
            for (int dx = -1; dx <= 1; ++dx) for (int dy = -1; dy <= 1; ++dy) for (int dz = -1; dz <= 1; ++dz) {
                const auto it = starts.constFind(GridCell{c.x + dx, c.y + dy, c.z + dz});
                if (it == starts.constEnd()) continue;
                for (int i : it.value()) {
                    const double d = length(sub(segs.at(i).a, end));
                    if (segs.at(i).used || d > 1e-5) continue;
                    // Where two outlines touch, turn as far left as possible: they stay separate.
                    const AiVec3d nd = normalized(sub(segs.at(i).b, segs.at(i).a));
                    const double score = -std::atan2(dot(n, cross(dir, nd)), dot(dir, nd));
                    if (score < bestScore) { bestScore = score; best = i; }
                }
            }
            if (best < 0) { ok = false; break; }
            l.append(end);
            segs[best].used = true;
            dir = normalized(sub(segs.at(best).b, segs.at(best).a));
            end = segs.at(best).b;
        }
        // Drop the points on straight runs.
        bool changed = true;
        while (changed && l.size() > 3) {
            changed = false;
            for (int i = 0; i < l.size() && l.size() > 3; ++i) {
                const AiVec3d &a = l.at((i + l.size() - 1) % l.size()), &b = l.at(i), &c = l.at((i + 1) % l.size());
                AiVec3d q;
                if (pointSegment(b, a, c, q) < 1e-6) { l.removeAt(i); changed = true; --i; if (i < -1) i = -1; }
            }
        }
        if (l.size() >= 3 && std::fabs(loopArea(l, n)) > 1e-9) loops.append(l);
    }
    // Outer outlines first, then each hole goes to the smallest outline around it.
    QList<Loop> holes;
    for (const Loop &l : loops) {
        if (loopArea(l, n) > 0.0) out.append(Region{l, {}});
        else holes.append(l);
    }
    const AiVec3d u = normalized(std::fabs(n.z) < 0.9 ? cross({0, 0, 1}, n) : cross({0, 1, 0}, n)), v = cross(n, u);
    for (const Loop &h : holes) {
        const AiVec3d q = mul(add(h.at(0), h.at(1)), 0.5);
        const double px = dot(sub(q, origin), u), py = dot(sub(q, origin), v);
        int owner = -1;
        double ownerArea = 1e300;
        for (int r = 0; r < out.size(); ++r) {
            bool in = false;
            const Loop &l = out.at(r).outer;
            for (int i = 0, j = l.size() - 1; i < l.size(); j = i++) {
                const double xi = dot(sub(l.at(i), origin), u), yi = dot(sub(l.at(i), origin), v);
                const double xj = dot(sub(l.at(j), origin), u), yj = dot(sub(l.at(j), origin), v);
                if ((yi > py) != (yj > py) && px < (xj - xi) * (py - yi) / (yj - yi) + xi) in = !in;
            }
            const double a = loopArea(l, n);
            if (in && a < ownerArea) { ownerArea = a; owner = r; }
        }
        if (owner >= 0) out[owner].holes.append(h);
        else ok = false;
    }
    return ok;
}
} // namespace AiSolid
