#include "engineering/AiSolidMeshKernel.h"

#include "AiToolCancellation.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace AiSolidMesh {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::uint64_t pairKey(int a, int b)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(a)) << 32) | static_cast<std::uint32_t>(b);
}
std::uint64_t edgeKey(int a, int b) { return a < b ? pairKey(a, b) : pairKey(b, a); }

struct Box
{
    double lo[3] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
    double hi[3] = {std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};

    void include(const Vec3 &p)
    {
        const double c[3] = {p.x, p.y, p.z};
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], c[k]);
            hi[k] = std::max(hi[k], c[k]);
        }
    }
    void include(const Box &b)
    {
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], b.lo[k]);
            hi[k] = std::max(hi[k], b.hi[k]);
        }
    }
    Box grown(double m) const
    {
        Box b = *this;
        for (int k = 0; k < 3; ++k) {
            b.lo[k] -= m;
            b.hi[k] += m;
        }
        return b;
    }
    bool overlaps(const Box &b) const
    {
        for (int k = 0; k < 3; ++k)
            if (hi[k] < b.lo[k] || b.hi[k] < lo[k]) return false;
        return true;
    }
    double diagonal() const { return std::hypot(hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]); }
};

Box triBox(const Mesh &m, int t)
{
    Box b;
    for (int i : m.t[size_t(t)]) b.include(m.v[size_t(i)]);
    return b;
}
Box meshBox(const Mesh &m)
{
    Box b;
    for (const auto &t : m.t)
        for (int i : t) b.include(m.v[size_t(i)]);
    return b;
}

/// Static tree of boxes for overlap queries.
class BoxTree
{
public:
    explicit BoxTree(std::vector<Box> boxes) : m_boxes(std::move(boxes)), m_order(m_boxes.size())
    {
        for (size_t i = 0; i < m_order.size(); ++i) m_order[i] = int(i);
        if (!m_order.empty()) build(0, int(m_order.size()));
    }
    template <class F> void query(const Box &q, F &&f) const
    {
        if (m_nodes.empty()) return;
        std::vector<int> stack{0};
        while (!stack.empty()) {
            const Node n = m_nodes[size_t(stack.back())];
            stack.pop_back();
            if (!n.box.overlaps(q)) continue;
            if (n.right < 0) {
                for (int i = n.first; i < n.last; ++i)
                    if (m_boxes[size_t(m_order[size_t(i)])].overlaps(q)) f(m_order[size_t(i)]);
            } else {
                stack.push_back(n.right);
                stack.push_back(n.left);
            }
        }
    }

private:
    struct Node { Box box; int first = 0, last = 0, left = -1, right = -1; };
    int build(int first, int last)
    {
        const int id = int(m_nodes.size());
        m_nodes.push_back({});
        Node n;
        n.first = first;
        n.last = last;
        for (int i = first; i < last; ++i) n.box.include(m_boxes[size_t(m_order[size_t(i)])]);
        if (last - first > 6) {
            int axis = 0;
            for (int k = 1; k < 3; ++k)
                if (n.box.hi[k] - n.box.lo[k] > n.box.hi[axis] - n.box.lo[axis]) axis = k;
            const int mid = (first + last) / 2;
            std::nth_element(m_order.begin() + first, m_order.begin() + mid, m_order.begin() + last, [&](int a, int b) {
                const Box &p = m_boxes[size_t(a)], &q = m_boxes[size_t(b)];
                return p.lo[axis] + p.hi[axis] < q.lo[axis] + q.hi[axis];
            });
            n.left = build(first, mid);
            n.right = build(mid, last);
        }
        m_nodes[size_t(id)] = n;
        return id;
    }
    std::vector<Box> m_boxes;
    std::vector<int> m_order;
    std::vector<Node> m_nodes;
};

Vec3 triCross(const Mesh &m, const std::array<int, 3> &t)
{
    const Vec3 &a = m.v[size_t(t[0])];
    return cross(sub(m.v[size_t(t[1])], a), sub(m.v[size_t(t[2])], a));
}

double solidAngleTerm(const Vec3 &a, const Vec3 &b, const Vec3 &c)
{
    const double la = length(a), lb = length(b), lc = length(c);
    const double num = dot(a, cross(b, c));
    const double den = la * lb * lc + dot(a, b) * lc + dot(b, c) * la + dot(c, a) * lb;
    return 2.0 * std::atan2(num, den);
}

/// Triangles grouped by undirected edge.
struct EdgeUse { std::uint64_t key; int tri; int corner; };
std::vector<EdgeUse> sortedEdges(const Mesh &m)
{
    std::vector<EdgeUse> e;
    e.reserve(m.t.size() * 3);
    for (size_t i = 0; i < m.t.size(); ++i)
        for (int k = 0; k < 3; ++k)
            e.push_back({edgeKey(m.t[i][size_t(k)], m.t[i][size_t((k + 1) % 3)]), int(i), k});
    std::sort(e.begin(), e.end(), [](const EdgeUse &a, const EdgeUse &b) { return a.key != b.key ? a.key < b.key : a.tri < b.tri; });
    return e;
}

struct FaceGroup
{
    Vec3 n;
    double w = 0.0;
    std::vector<int> tris;
    std::vector<std::pair<int, int>> boundary; // directed, material on the left
};

/// Joins neighbouring triangles that lie in one plane. Only groups that contain a triangle from seeds are built.
void buildGroups(const Mesh &m, const std::vector<EdgeUse> &edges, std::vector<int> seeds, double tol,
                 std::vector<int> &groupOf, std::vector<FaceGroup> &groups)
{
    const size_t n = m.t.size();
    groupOf.assign(n, -1);
    std::vector<std::array<int, 3>> firstUse(n, {{-1, -1, -1}});
    for (size_t i = 0; i < edges.size(); ++i) {
        const size_t first = (i > 0 && edges[i - 1].key == edges[i].key)
            ? size_t(firstUse[size_t(edges[i - 1].tri)][size_t(edges[i - 1].corner)]) : i;
        firstUse[size_t(edges[i].tri)][size_t(edges[i].corner)] = int(first);
    }
    std::vector<double> area(n, 0.0);
    for (int s : seeds) area[size_t(s)] = length(triCross(m, m.t[size_t(s)]));
    std::sort(seeds.begin(), seeds.end(), [&](int a, int b) { return area[size_t(a)] != area[size_t(b)] ? area[size_t(a)] > area[size_t(b)] : a < b; });

    std::vector<int> stack;
    for (int s : seeds) {
        if (groupOf[size_t(s)] >= 0) continue;
        const int id = int(groups.size());
        FaceGroup g;
        g.n = normalized(triCross(m, m.t[size_t(s)]));
        g.w = dot(g.n, m.v[size_t(m.t[size_t(s)][0])]);
        groupOf[size_t(s)] = id;
        stack.assign(1, s);
        while (!stack.empty()) {
            const int t = stack.back();
            stack.pop_back();
            g.tris.push_back(t);
            for (int k = 0; k < 3; ++k) {
                const int a = m.t[size_t(t)][size_t(k)];
                for (size_t e = size_t(firstUse[size_t(t)][size_t(k)]); e < edges.size() && edges[e].key == edges[size_t(firstUse[size_t(t)][size_t(k)])].key; ++e) {
                    const int u = edges[e].tri;
                    if (groupOf[size_t(u)] >= 0 || m.t[size_t(u)][size_t(edges[e].corner)] == a) continue;
                    bool flat = true;
                    for (int v : m.t[size_t(u)]) flat = flat && std::abs(dot(g.n, m.v[size_t(v)]) - g.w) <= tol;
                    if (!flat) continue;
                    const Vec3 c = triCross(m, m.t[size_t(u)]);
                    double longest = 0.0;
                    for (int j = 0; j < 3; ++j) longest = std::max(longest, distance(m.v[size_t(m.t[size_t(u)][size_t(j)])], m.v[size_t(m.t[size_t(u)][size_t((j + 1) % 3)])]));
                    const double l = length(c);
                    if (dot(c, g.n) < 0.5 * l && l > tol * longest) continue; // a sliver has no reliable normal of its own
                    groupOf[size_t(u)] = id;
                    stack.push_back(u);
                }
            }
        }
        groups.push_back(std::move(g));
    }
    for (size_t gi = 0; gi < groups.size(); ++gi) {
        std::unordered_map<std::uint64_t, int> count;
        for (int t : groups[gi].tris)
            for (int k = 0; k < 3; ++k) count[pairKey(m.t[size_t(t)][size_t(k)], m.t[size_t(t)][size_t((k + 1) % 3)])]++;
        for (int t : groups[gi].tris) {
            for (int k = 0; k < 3; ++k) {
                const int a = m.t[size_t(t)][size_t(k)], b = m.t[size_t(t)][size_t((k + 1) % 3)];
                const auto back = count.find(pairKey(b, a));
                if (back != count.end() && back->second > 0) { // used in both directions: inside the face
                    continue;
                }
                groups[gi].boundary.push_back({a, b});
            }
        }
    }
}

} // namespace

double length(const Vec3 &a) { return std::sqrt(dot(a, a)); }
double distance(const Vec3 &a, const Vec3 &b) { return length(sub(a, b)); }
Vec3 normalized(const Vec3 &a, const Vec3 &fallback)
{
    const double l = length(a);
    return (std::isfinite(l) && l > 1e-300) ? mul(a, 1.0 / l) : fallback;
}
void basisFor(const Vec3 &w, Vec3 &u, Vec3 &v)
{
    const Vec3 ref = std::abs(w.z) < 0.9 ? Vec3{0.0, 0.0, 1.0} : Vec3{1.0, 0.0, 0.0};
    u = normalized(cross(ref, w), {1.0, 0.0, 0.0});
    v = cross(w, u);
}

double orient2d(const Vec2 &a, const Vec2 &b, const Vec2 &c)
{
    const double l = (a.x - c.x) * (b.y - c.y), r = (a.y - c.y) * (b.x - c.x);
    const double det = l - r;
    if (std::abs(det) > 3.3306690738754716e-16 * (std::abs(l) + std::abs(r))) return det;
    // Exact sum of the six products (Shewchuk): the sign is that of the largest component.
    const double x[6] = {a.x, -a.x, -c.x, -a.y, a.y, c.y};
    const double y[6] = {b.y, c.y, b.y, b.x, c.x, b.x};
    double e[16];
    int n = 0;
    const auto grow = [&](double q) {
        int m = 0;
        for (int i = 0; i < n; ++i) {
            const double s = q + e[i];
            const double bb = s - q;
            const double err = (q - (s - bb)) + (e[i] - bb);
            q = s;
            if (err != 0.0) e[m++] = err;
        }
        if (q != 0.0) e[m++] = q;
        n = m;
    };
    for (int i = 0; i < 6; ++i) {
        const double p = x[i] * y[i];
        grow(std::fma(x[i], y[i], -p));
        grow(p);
    }
    return n ? e[n - 1] : 0.0;
}

// ---------------------------------------------------------------------------------------------------------------- Cdt2d

Cdt2d::Cdt2d(double minX, double minY, double maxX, double maxY)
{
    m_centre = {0.5 * (minX + maxX), 0.5 * (minY + maxY)};
    const double half = 0.5 * std::max(maxX - minX, maxY - minY);
    m_scale = half > 0.0 ? 1.0 / half : 1.0;
    m_p = {{-200.0, -100.0}, {200.0, -100.0}, {0.0, 200.0}};
    m_vt = {0, 0, 0};
    Tri t;
    t.v = {{0, 1, 2}};
    m_t.push_back(t);
}

Vec2 Cdt2d::point(int i) const
{
    const Vec2 &p = m_p[size_t(i + 3)];
    return {p.x / m_scale + m_centre.x, p.y / m_scale + m_centre.y};
}

double Cdt2d::incircle(int a, int b, int c, int d) const
{
    const Vec2 &pd = m_p[size_t(d)];
    const double adx = m_p[size_t(a)].x - pd.x, ady = m_p[size_t(a)].y - pd.y;
    const double bdx = m_p[size_t(b)].x - pd.x, bdy = m_p[size_t(b)].y - pd.y;
    const double cdx = m_p[size_t(c)].x - pd.x, cdy = m_p[size_t(c)].y - pd.y;
    const double al = adx * adx + ady * ady, bl = bdx * bdx + bdy * bdy, cl = cdx * cdx + cdy * cdy;
    const double det = al * (bdx * cdy - cdx * bdy) + bl * (cdx * ady - adx * cdy) + cl * (adx * bdy - bdx * ady);
    const double size = al * (std::abs(bdx * cdy) + std::abs(cdx * bdy)) + bl * (std::abs(cdx * ady) + std::abs(adx * cdy))
                        + cl * (std::abs(adx * bdy) + std::abs(bdx * ady));
    return det > 1e-14 * size ? det : 0.0; // only certain violations count, so flipping always ends
}

int Cdt2d::locate(const Vec2 &p) const
{
    int t = m_last < int(m_t.size()) ? m_last : 0;
    const size_t limit = m_t.size() + 64;
    for (size_t step = 0; step < limit; ++step) {
        const Tri &tr = m_t[size_t(t)];
        int next = -2;
        for (int k = 0; k < 3; ++k) {
            const int i = int((size_t(k) + step) % 3);
            if (orient2d(m_p[size_t(tr.v[size_t((i + 1) % 3)])], m_p[size_t(tr.v[size_t((i + 2) % 3)])], p) < 0.0) {
                next = tr.n[size_t(i)];
                break;
            }
        }
        if (next == -2) {
            m_last = t;
            return t;
        }
        if (next < 0) return -1;
        t = next;
    }
    for (size_t i = 0; i < m_t.size(); ++i) {
        bool in = true;
        for (int k = 0; k < 3 && in; ++k)
            in = orient2d(m_p[size_t(m_t[i].v[size_t(k)])], m_p[size_t(m_t[i].v[size_t((k + 1) % 3)])], p) >= 0.0;
        if (in) return int(i);
    }
    return -1;
}

void Cdt2d::relink(int t, int oldNeighbour, int newNeighbour)
{
    if (t < 0) return;
    for (int &n : m_t[size_t(t)].n)
        if (n == oldNeighbour) {
            n = newNeighbour;
            return;
        }
}

int Cdt2d::insertAt(int t, const Vec2 &p, bool keepEdges)
{
    const Tri tr = m_t[size_t(t)];
    int zero = -1, zeros = 0;
    for (int i = 0; i < 3; ++i) {
        const Vec2 &a = m_p[size_t(tr.v[size_t((i + 1) % 3)])], &b = m_p[size_t(tr.v[size_t((i + 2) % 3)])];
        if (orient2d(a, b, p) == 0.0) {
            zero = i;
            ++zeros;
        }
    }
    if (zeros >= 2) {
        for (int v : tr.v)
            if (m_p[size_t(v)].x == p.x && m_p[size_t(v)].y == p.y) return v;
        return -1;
    }
    // Ring of outer edges around p, counter-clockwise, and the weights of the edges from p to the ring.
    int q[4], outer[4], outerC[4], spoke[4] = {0, 0, 0, 0}, slot[4];
    int k = 0;
    if (zeros == 1) {
        const int u = tr.n[size_t(zero)], c = tr.c[size_t(zero)];
        if (keepEdges && c) return -1;
        if (u < 0) return -1;
        const Tri tu = m_t[size_t(u)];
        int j = 0;
        while (tu.n[size_t(j)] != t) ++j;
        const int a = tr.v[size_t(zero)], b = tr.v[size_t((zero + 1) % 3)], cc = tr.v[size_t((zero + 2) % 3)], d = tu.v[size_t(j)];
        const int ring[4] = {a, b, d, cc};
        const int nb[4] = {tr.n[size_t((zero + 2) % 3)], tu.n[size_t((j + 1) % 3)], tu.n[size_t((j + 2) % 3)], tr.n[size_t((zero + 1) % 3)]};
        const int nc[4] = {tr.c[size_t((zero + 2) % 3)], tu.c[size_t((j + 1) % 3)], tu.c[size_t((j + 2) % 3)], tr.c[size_t((zero + 1) % 3)]};
        for (; k < 4; ++k) {
            q[k] = ring[k];
            outer[k] = nb[k];
            outerC[k] = nc[k];
        }
        spoke[1] = spoke[3] = c;
        slot[0] = t;
        slot[1] = u;
    } else {
        for (; k < 3; ++k) {
            q[k] = tr.v[size_t(k)];
            outer[k] = tr.n[size_t((k + 2) % 3)];
            outerC[k] = tr.c[size_t((k + 2) % 3)];
        }
        slot[0] = t;
        slot[1] = -1;
    }
    const int oldOf[4] = {t, zeros ? slot[1] : t, zeros ? slot[1] : t, t};
    const bool insideOf[2] = {tr.inside, zeros ? m_t[size_t(slot[1])].inside : tr.inside};
    for (int i = (zeros ? 2 : 1); i < k; ++i) {
        slot[i] = int(m_t.size());
        m_t.push_back({});
    }
    const int id = int(m_p.size());
    m_p.push_back(p);
    m_vt.push_back(t);
    std::vector<int> stack;
    for (int i = 0; i < k; ++i) {
        const int next = (i + 1) % k, prev = (i + k - 1) % k;
        Tri f;
        f.v = {{id, q[i], q[next]}};
        f.n = {{outer[i], slot[next], slot[prev]}};
        f.c = {{outerC[i], spoke[next], spoke[i]}};
        f.inside = oldOf[i] == t ? insideOf[0] : insideOf[1];
        m_t[size_t(slot[i])] = f;
        m_vt[size_t(q[i])] = slot[i];
        relink(outer[i], oldOf[i], slot[i]);
        stack.push_back(slot[i]);
    }
    legalize(stack, id);
    m_last = m_vt[size_t(id)];
    return id;
}

void Cdt2d::flip(int t, int i)
{
    const int u = m_t[size_t(t)].n[size_t(i)];
    const Tri a = m_t[size_t(t)], b = m_t[size_t(u)];
    int j = 0;
    while (b.n[size_t(j)] != t) ++j;
    const int va = a.v[size_t(i)], vb = a.v[size_t((i + 1) % 3)], vc = a.v[size_t((i + 2) % 3)], vd = b.v[size_t(j)];
    const size_t aOppB = size_t((i + 1) % 3), aOppC = size_t((i + 2) % 3), bOppC = size_t((j + 1) % 3), bOppB = size_t((j + 2) % 3);
    Tri p, q;
    p.v = {{va, vb, vd}};
    p.n = {{b.n[bOppC], u, a.n[aOppC]}};
    p.c = {{b.c[bOppC], 0, a.c[aOppC]}};
    q.v = {{va, vd, vc}};
    q.n = {{b.n[bOppB], a.n[aOppB], t}};
    q.c = {{b.c[bOppB], a.c[aOppB], 0}};
    p.inside = q.inside = a.inside;
    m_t[size_t(t)] = p;
    m_t[size_t(u)] = q;
    relink(b.n[bOppC], u, t);
    relink(a.n[aOppB], t, u);
    m_vt[size_t(va)] = m_vt[size_t(vb)] = m_vt[size_t(vd)] = t;
    m_vt[size_t(vc)] = u;
}

void Cdt2d::legalize(std::vector<int> &stack, int p)
{
    while (!stack.empty()) {
        const int t = stack.back();
        stack.pop_back();
        const Tri &tr = m_t[size_t(t)];
        int i = 0;
        while (i < 3 && tr.v[size_t(i)] != p) ++i;
        if (i == 3 || tr.c[size_t(i)] || tr.n[size_t(i)] < 0) continue;
        const int u = tr.n[size_t(i)];
        int d = -1;
        for (int k = 0; k < 3; ++k)
            if (m_t[size_t(u)].n[size_t(k)] == t) d = m_t[size_t(u)].v[size_t(k)];
        if (incircle(tr.v[0], tr.v[1], tr.v[2], d) <= 0.0) continue;
        flip(t, i);
        stack.push_back(t);
        stack.push_back(u);
    }
}

int Cdt2d::addPoint(const Vec2 &world)
{
    const Vec2 p{(world.x - m_centre.x) * m_scale, (world.y - m_centre.y) * m_scale};
    const int t = locate(p);
    if (t < 0) return -1;
    const int id = insertAt(t, p, false);
    return id < 0 ? -1 : id - 3;
}

int Cdt2d::addInteriorPoint(const Vec2 &world, int close)
{
    if (close >= 0) m_last = m_vt[size_t(close + 3)];
    const Vec2 p{(world.x - m_centre.x) * m_scale, (world.y - m_centre.y) * m_scale};
    const int t = locate(p);
    if (t < 0 || !m_t[size_t(t)].inside) return -1;
    const size_t before = m_p.size();
    const int id = insertAt(t, p, true);
    return id >= 0 && m_p.size() > before ? id - 3 : -1;
}

bool Cdt2d::findEdge(int a, int b, int &tOut, int &iOut) const
{
    const int start = m_vt[size_t(a)];
    int t = start;
    do {
        const Tri &tr = m_t[size_t(t)];
        int i = 0;
        while (tr.v[size_t(i)] != a) ++i;
        if (tr.v[size_t((i + 1) % 3)] == b) {
            tOut = t;
            iOut = (i + 2) % 3;
            return true;
        }
        if (tr.v[size_t((i + 2) % 3)] == b) {
            tOut = t;
            iOut = (i + 1) % 3;
            return true;
        }
        t = tr.n[size_t((i + 1) % 3)];
    } while (t >= 0 && t != start);
    return false;
}

bool Cdt2d::addEdge(int from, int to, int weight)
{
    if (from == to) return true;
    if (from < 0 || to < 0) return false;
    int cur = from + 3;
    const int goal = to + 3;
    const Vec2 g = m_p[size_t(goal)];
    size_t guard = m_p.size() + 8;
    while (cur != goal && guard-- > 0) {
        const Vec2 c = m_p[size_t(cur)];
        int t = -1, i = -1;
        int target = -1;
        if (findEdge(cur, goal, t, i)) target = goal;
        int crossT = -1, crossI = -1;
        if (target < 0) {
            const int start = m_vt[size_t(cur)];
            int s = start;
            do {
                const Tri &tr = m_t[size_t(s)];
                int k = 0;
                while (tr.v[size_t(k)] != cur) ++k;
                const int r = tr.v[size_t((k + 1) % 3)], l = tr.v[size_t((k + 2) % 3)];
                const double or_ = orient2d(c, g, m_p[size_t(r)]), ol = orient2d(c, g, m_p[size_t(l)]);
                if (or_ == 0.0 && (m_p[size_t(r)].x - c.x) * (g.x - c.x) + (m_p[size_t(r)].y - c.y) * (g.y - c.y) > 0.0) {
                    target = r;
                    t = s;
                    i = (k + 2) % 3;
                    break;
                }
                if (or_ < 0.0 && ol > 0.0) {
                    crossT = s;
                    crossI = k;
                }
                s = tr.n[size_t((k + 1) % 3)];
            } while (s >= 0 && s != start);
        }
        if (target < 0) {
            if (crossT < 0) return false;
            std::deque<std::pair<int, int>> crossing;
            int s = crossT, k = crossI;
            for (;;) {
                const Tri &tr = m_t[size_t(s)];
                if (tr.c[size_t(k)]) return false;
                const int r = tr.v[size_t((k + 1) % 3)], l = tr.v[size_t((k + 2) % 3)];
                crossing.push_back({r, l});
                const int u = tr.n[size_t(k)];
                if (u < 0) return false;
                const Tri &tu = m_t[size_t(u)];
                int j = 0;
                while (tu.n[size_t(j)] != s) ++j;
                const int d = tu.v[size_t(j)];
                if (d == goal) {
                    target = goal;
                    break;
                }
                const double o = orient2d(c, g, m_p[size_t(d)]);
                if (o == 0.0) {
                    target = d;
                    break;
                }
                // tu = (d, l, r): leave through (d, l) when d is on the right, through (r, d) when it is on the left
                k = o < 0.0 ? (j + 2) % 3 : (j + 1) % 3;
                s = u;
            }
            const Vec2 e = m_p[size_t(target)];
            std::vector<std::pair<int, int>> fresh;
            size_t rounds = crossing.size() * crossing.size() * 4 + 64;
            while (!crossing.empty()) {
                if (rounds-- == 0) return false;
                const auto [p, q] = crossing.front();
                crossing.pop_front();
                int ft = -1, fi = -1;
                if (!findEdge(p, q, ft, fi)) return false;
                const Tri &tr = m_t[size_t(ft)];
                const int u = tr.n[size_t(fi)];
                int j = 0;
                while (m_t[size_t(u)].n[size_t(j)] != ft) ++j;
                const int va = tr.v[size_t(fi)], vb = tr.v[size_t((fi + 1) % 3)], vc = tr.v[size_t((fi + 2) % 3)], vd = m_t[size_t(u)].v[size_t(j)];
                if (orient2d(m_p[size_t(va)], m_p[size_t(vb)], m_p[size_t(vd)]) <= 0.0
                    || orient2d(m_p[size_t(va)], m_p[size_t(vd)], m_p[size_t(vc)]) <= 0.0) {
                    crossing.push_back({p, q});
                    continue;
                }
                flip(ft, fi);
                const double oa = orient2d(c, e, m_p[size_t(va)]), od = orient2d(c, e, m_p[size_t(vd)]);
                if (va != cur && va != target && vd != cur && vd != target && ((oa > 0.0 && od < 0.0) || (oa < 0.0 && od > 0.0)))
                    crossing.push_back({va, vd});
                else
                    fresh.push_back({va, vd});
            }
            if (!findEdge(cur, target, t, i)) return false;
            const int other = m_t[size_t(t)].n[size_t(i)];
            m_t[size_t(t)].c[size_t(i)] += weight;
            for (int j = 0; j < 3; ++j)
                if (other >= 0 && m_t[size_t(other)].n[size_t(j)] == t) m_t[size_t(other)].c[size_t(j)] += weight;
            for (bool changed = true; changed;) {
                changed = false;
                for (auto &f : fresh) {
                    int ft = -1, fi = -1;
                    if (!findEdge(f.first, f.second, ft, fi) || m_t[size_t(ft)].c[size_t(fi)]) continue;
                    const Tri &tr = m_t[size_t(ft)];
                    const int u = tr.n[size_t(fi)];
                    if (u < 0) continue;
                    int j = 0;
                    while (m_t[size_t(u)].n[size_t(j)] != ft) ++j;
                    const int vd = m_t[size_t(u)].v[size_t(j)], va = tr.v[size_t(fi)];
                    if (incircle(tr.v[0], tr.v[1], tr.v[2], vd) <= 0.0) continue;
                    flip(ft, fi);
                    f = {va, vd};
                    changed = true;
                }
            }
        } else {
            const int other = m_t[size_t(t)].n[size_t(i)];
            m_t[size_t(t)].c[size_t(i)] += weight;
            for (int j = 0; j < 3; ++j)
                if (other >= 0 && m_t[size_t(other)].n[size_t(j)] == t) m_t[size_t(other)].c[size_t(j)] += weight;
        }
        cur = target;
    }
    return cur == goal;
}

bool Cdt2d::markInside()
{
    std::vector<signed char> state(m_t.size(), -1);
    std::vector<int> stack{m_vt[0]};
    state[size_t(m_vt[0])] = 0;
    bool ok = true;
    while (!stack.empty()) {
        const int t = stack.back();
        stack.pop_back();
        for (int i = 0; i < 3; ++i) {
            const int u = m_t[size_t(t)].n[size_t(i)];
            if (u < 0) continue;
            const signed char want = static_cast<signed char>(state[size_t(t)] ^ (m_t[size_t(t)].c[size_t(i)] & 1));
            if (state[size_t(u)] < 0) {
                state[size_t(u)] = want;
                stack.push_back(u);
            } else if (state[size_t(u)] != want) {
                ok = false;
            }
        }
    }
    for (size_t i = 0; i < m_t.size(); ++i) m_t[i].inside = state[i] == 1;
    return ok;
}

// ------------------------------------------------------------------------------------------------------------- polygons

double signedArea(const std::vector<Vec2> &poly)
{
    double s = 0.0;
    for (size_t i = 0; i < poly.size(); ++i) {
        const Vec2 &a = poly[i], &b = poly[(i + 1) % poly.size()];
        s += (a.x - poly[0].x) * (b.y - poly[0].y) - (b.x - poly[0].x) * (a.y - poly[0].y);
    }
    return 0.5 * s;
}

bool isSimplePolygon(const std::vector<Vec2> &p)
{
    const size_t n = p.size();
    if (n < 3) return false;
    const auto onSegment = [](const Vec2 &a, const Vec2 &b, const Vec2 &q) {
        return std::min(a.x, b.x) <= q.x && q.x <= std::max(a.x, b.x) && std::min(a.y, b.y) <= q.y && q.y <= std::max(a.y, b.y);
    };
    for (size_t i = 0; i < n; ++i) {
        const Vec2 &a = p[i], &b = p[(i + 1) % n];
        for (size_t j = i + 1; j < n; ++j) {
            const Vec2 &c = p[j], &d = p[(j + 1) % n];
            if (std::max(a.x, b.x) < std::min(c.x, d.x) || std::max(c.x, d.x) < std::min(a.x, b.x)
                || std::max(a.y, b.y) < std::min(c.y, d.y) || std::max(c.y, d.y) < std::min(a.y, b.y)) continue;
            const double o1 = orient2d(a, b, c), o2 = orient2d(a, b, d), o3 = orient2d(c, d, a), o4 = orient2d(c, d, b);
            const bool nextTo = j == i + 1 || (i == 0 && j == n - 1);
            if (nextTo) {
                const Vec2 &shared = j == i + 1 ? b : a, &farA = j == i + 1 ? a : b, &farB = j == i + 1 ? d : c;
                if (orient2d(farA, shared, farB) == 0.0
                    && (farA.x - shared.x) * (farB.x - shared.x) + (farA.y - shared.y) * (farB.y - shared.y) > 0.0) return false;
                continue;
            }
            if (((o1 > 0.0 && o2 < 0.0) || (o1 < 0.0 && o2 > 0.0)) && ((o3 > 0.0 && o4 < 0.0) || (o3 < 0.0 && o4 > 0.0))) return false;
            if ((o1 == 0.0 && onSegment(a, b, c)) || (o2 == 0.0 && onSegment(a, b, d)) || (o3 == 0.0 && onSegment(c, d, a)) || (o4 == 0.0 && onSegment(c, d, b))) return false;
        }
    }
    return true;
}

bool triangulateLoops(const std::vector<std::vector<Vec2>> &loops, std::vector<std::array<int, 3>> &out)
{
    out.clear();
    double lo[2] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
    double hi[2] = {std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
    for (const auto &l : loops)
        for (const Vec2 &p : l) {
            lo[0] = std::min(lo[0], p.x);
            lo[1] = std::min(lo[1], p.y);
            hi[0] = std::max(hi[0], p.x);
            hi[1] = std::max(hi[1], p.y);
        }
    if (!(hi[0] >= lo[0]) || !std::isfinite(hi[0] - lo[0]) || !std::isfinite(hi[1] - lo[1])) return false;
    Cdt2d cdt(lo[0], lo[1], hi[0], hi[1]);
    std::vector<int> original;
    int index = 0;
    std::vector<std::vector<int>> ids;
    for (const auto &l : loops) {
        ids.push_back({});
        for (const Vec2 &p : l) {
            const int id = cdt.addPoint(p);
            if (id < 0) return false;
            if (id == int(original.size())) original.push_back(index);
            ids.back().push_back(id);
            ++index;
        }
    }
    for (const auto &l : ids)
        for (size_t i = 0; i < l.size(); ++i)
            if (!cdt.addEdge(l[i], l[(i + 1) % l.size()])) return false;
    if (!cdt.markInside()) return false;
    for (const auto &t : cdt.triangles())
        if (t.inside) out.push_back({{original[size_t(t.v[0] - 3)], original[size_t(t.v[1] - 3)], original[size_t(t.v[2] - 3)]}});
    return true;
}

// --------------------------------------------------------------------------------------------------------------- meshes

int openEdgeCount(const Mesh &m)
{
    const std::vector<EdgeUse> e = sortedEdges(m);
    int open = 0;
    for (size_t i = 0; i < e.size();) {
        int balance = 0;
        const size_t first = i;
        for (; i < e.size() && e[i].key == e[first].key; ++i)
            balance += m.t[size_t(e[i].tri)][size_t(e[i].corner)] == int(e[i].key >> 32) ? 1 : -1;
        open += std::abs(balance);
    }
    return open;
}
bool isClosed(const Mesh &m) { return m.t.size() >= 4 && openEdgeCount(m) == 0; }
bool isManifold(const Mesh &m)
{
    if (m.t.size() < 4) return false;
    const std::vector<EdgeUse> e = sortedEdges(m);
    for (size_t i = 0; i < e.size(); i += 2) {
        if (i + 1 >= e.size() || e[i].key != e[i + 1].key || (i + 2 < e.size() && e[i + 2].key == e[i].key)) return false;
        if (m.t[size_t(e[i].tri)][size_t(e[i].corner)] == m.t[size_t(e[i + 1].tri)][size_t(e[i + 1].corner)]) return false;
    }
    return true;
}

double signedVolume(const Mesh &m)
{
    if (m.t.empty()) return 0.0;
    const Vec3 o = m.v[size_t(m.t[0][0])];
    double s = 0.0;
    for (const auto &t : m.t) s += dot(sub(m.v[size_t(t[0])], o), cross(sub(m.v[size_t(t[1])], o), sub(m.v[size_t(t[2])], o)));
    return s / 6.0;
}

namespace {

/// Finds an earlier point within tol, or stores the point.
class PointPool
{
public:
    explicit PointPool(double tol) : m_tol(tol), m_cell(tol * 8.0) {}
    int add(const Vec3 &p)
    {
        const std::int64_t c[3] = {std::int64_t(std::floor(p.x / m_cell)), std::int64_t(std::floor(p.y / m_cell)), std::int64_t(std::floor(p.z / m_cell))};
        const double r[3] = {p.x - double(c[0]) * m_cell, p.y - double(c[1]) * m_cell, p.z - double(c[2]) * m_cell};
        for (int dx = r[0] <= m_tol ? -1 : 0; dx <= (r[0] >= m_cell - m_tol ? 1 : 0); ++dx)
            for (int dy = r[1] <= m_tol ? -1 : 0; dy <= (r[1] >= m_cell - m_tol ? 1 : 0); ++dy)
                for (int dz = r[2] <= m_tol ? -1 : 0; dz <= (r[2] >= m_cell - m_tol ? 1 : 0); ++dz) {
                    const auto it = m_first.find(key(c[0] + dx, c[1] + dy, c[2] + dz));
                    for (int i = it == m_first.end() ? -1 : it->second; i >= 0; i = m_next[size_t(i)])
                        if (distance(points[size_t(i)], p) <= m_tol) return i;
                }
        const int id = int(points.size());
        points.push_back(p);
        int &head = m_first.try_emplace(key(c[0], c[1], c[2]), -1).first->second;
        m_next.push_back(head);
        head = id;
        return id;
    }
    std::vector<Vec3> points;

private:
    static std::uint64_t key(std::int64_t x, std::int64_t y, std::int64_t z)
    {
        std::uint64_t h = std::uint64_t(x) * 0x9E3779B97F4A7C15ull;
        h = (h ^ (h >> 32)) + std::uint64_t(y) * 0xC2B2AE3D27D4EB4Full;
        h = (h ^ (h >> 29)) + std::uint64_t(z) * 0x165667B19E3779F9ull;
        return h ^ (h >> 32);
    }
    double m_tol, m_cell;
    std::unordered_map<std::uint64_t, int> m_first;
    std::vector<int> m_next;
};

} // namespace

void weld(Mesh &m, double tol, std::vector<int> *keptOut)
{
    PointPool pool(std::max(tol, 1e-300));
    std::vector<int> map(m.v.size());
    for (size_t i = 0; i < m.v.size(); ++i) map[i] = pool.add(m.v[i]);
    std::vector<std::array<int, 3>> t;
    t.reserve(m.t.size());
    for (size_t i = 0; i < m.t.size(); ++i) {
        const auto &old = m.t[i];
        const std::array<int, 3> n{{map[size_t(old[0])], map[size_t(old[1])], map[size_t(old[2])]}};
        if (n[0] == n[1] || n[1] == n[2] || n[2] == n[0]) continue;
        t.push_back(n);
        if (keptOut) keptOut->push_back(int(i));
    }
    m.v = std::move(pool.points);
    m.t = std::move(t);
}

double windingNumber(const Mesh &m, const Vec3 &p)
{
    double s = 0.0;
    for (const auto &t : m.t) s += solidAngleTerm(sub(m.v[size_t(t[0])], p), sub(m.v[size_t(t[1])], p), sub(m.v[size_t(t[2])], p));
    return s / (4.0 * kPi);
}

std::vector<std::pair<double, bool>> lineHits(const Mesh &m, const Vec3 &origin, const Vec3 &dir)
{
    Vec3 u, v;
    basisFor(dir, u, v);
    std::vector<Vec2> p(m.v.size());
    double size = 0.0;
    for (size_t i = 0; i < m.v.size(); ++i) {
        const Vec3 d = sub(m.v[i], origin);
        p[i] = {dot(d, u), dot(d, v)};
        size = std::max(size, length(d));
    }
    std::vector<std::pair<double, bool>> hits;
    const double eps = 1e-12 * size;
    for (const auto &t : m.t) {
        const Vec2 &a = p[size_t(t[0])], &b = p[size_t(t[1])], &c = p[size_t(t[2])];
        const double area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (std::abs(area) <= eps * eps) continue;
        const double wa = (b.x * c.y - b.y * c.x) / area, wb = (c.x * a.y - c.y * a.x) / area, wc = 1.0 - wa - wb;
        if (wa < -1e-9 || wb < -1e-9 || wc < -1e-9) continue;
        const Vec3 h = add(add(mul(sub(m.v[size_t(t[0])], origin), wa), mul(sub(m.v[size_t(t[1])], origin), wb)), mul(sub(m.v[size_t(t[2])], origin), wc));
        hits.push_back({dot(h, dir), area < 0.0});
    }
    std::sort(hits.begin(), hits.end());
    std::vector<std::pair<double, bool>> out;
    for (const auto &h : hits)
        if (out.empty() || h.first - out.back().first > 1e-9 * size || h.second != out.back().second) out.push_back(h);
    return out;
}

double distanceToTriangle(const Vec3 &p, const Vec3 &a, const Vec3 &b, const Vec3 &c)
{
    const Vec3 n = cross(sub(b, a), sub(c, a));
    const double nn = dot(n, n);
    if (nn > 0.0 && dot(cross(sub(b, a), sub(p, a)), n) >= 0.0 && dot(cross(sub(c, b), sub(p, b)), n) >= 0.0
        && dot(cross(sub(a, c), sub(p, c)), n) >= 0.0) return std::abs(dot(sub(p, a), n)) / std::sqrt(nn);
    const auto toSegment = [&](const Vec3 &q, const Vec3 &r) {
        const Vec3 d = sub(r, q);
        const double dd = dot(d, d);
        const double t = dd > 0.0 ? std::clamp(dot(sub(p, q), d) / dd, 0.0, 1.0) : 0.0;
        return distance(p, add(q, mul(d, t)));
    };
    return std::min({toSegment(a, b), toSegment(b, c), toSegment(c, a)});
}

std::vector<Mesh> connectedParts(const Mesh &m)
{
    const std::vector<EdgeUse> e = sortedEdges(m);
    std::vector<int> root(m.t.size());
    for (size_t i = 0; i < root.size(); ++i) root[i] = int(i);
    const auto find = [&](int i) {
        while (root[size_t(i)] != i) i = root[size_t(i)] = root[size_t(root[size_t(i)])];
        return i;
    };
    for (size_t i = 0; i < e.size();) {
        size_t last = i;
        while (last < e.size() && e[last].key == e[i].key) ++last;
        if (last - i == 2) root[size_t(find(e[i].tri))] = find(e[i + 1].tri); // bodies that touch along an edge stay apart
        i = last;
    }
    std::vector<Mesh> parts;
    std::unordered_map<int, size_t> partOf;
    std::vector<std::unordered_map<int, int>> vertexOf;
    for (size_t i = 0; i < m.t.size(); ++i) {
        const auto [it, fresh] = partOf.try_emplace(find(int(i)), parts.size());
        if (fresh) {
            parts.push_back({});
            vertexOf.push_back({});
        }
        Mesh &p = parts[it->second];
        std::array<int, 3> t;
        for (size_t k = 0; k < 3; ++k) {
            const auto [vi, added] = vertexOf[it->second].try_emplace(m.t[i][k], int(p.v.size()));
            if (added) p.v.push_back(m.v[size_t(m.t[i][k])]);
            t[k] = vi->second;
        }
        p.t.push_back(t);
    }
    return parts;
}

std::vector<PlanarFace> planarFaces(const Mesh &m)
{
    std::vector<int> seeds(m.t.size()), groupOf;
    for (size_t i = 0; i < seeds.size(); ++i) seeds[i] = int(i);
    std::vector<FaceGroup> groups;
    const Box box = meshBox(m);
    double far0 = box.diagonal();
    for (int k = 0; k < 3; ++k) far0 = std::max({far0, std::abs(box.lo[k]), std::abs(box.hi[k])});
    buildGroups(m, sortedEdges(m), seeds, std::max(1e-9 * box.diagonal(), 1e-14 * far0), groupOf, groups);

    std::vector<PlanarFace> faces;
    for (const FaceGroup &g : groups) {
        PlanarFace f;
        f.normal = g.n;
        Vec3 u, v;
        basisFor(g.n, u, v);
        std::unordered_map<int, std::vector<int>> out;
        for (size_t i = 0; i < g.boundary.size(); ++i) out[g.boundary[i].first].push_back(int(i));
        std::vector<char> used(g.boundary.size(), 0);
        double bestArea = -1.0;
        for (size_t s = 0; s < g.boundary.size(); ++s) {
            if (used[s]) continue;
            std::vector<int> loop;
            int e = int(s);
            while (e >= 0 && !used[size_t(e)]) {
                used[size_t(e)] = 1;
                loop.push_back(g.boundary[size_t(e)].first);
                const int at = g.boundary[size_t(e)].second;
                const Vec3 back = sub(m.v[size_t(g.boundary[size_t(e)].first)], m.v[size_t(at)]);
                const double backAngle = std::atan2(dot(back, v), dot(back, u));
                int next = -1;
                double best = 10.0;
                for (int c : out[at]) {
                    if (used[size_t(c)]) continue;
                    const Vec3 d = sub(m.v[size_t(g.boundary[size_t(c)].second)], m.v[size_t(at)]);
                    double turn = backAngle - std::atan2(dot(d, v), dot(d, u)); // clockwise from the way back: stays in one corner
                    while (turn <= 0.0) turn += 2.0 * kPi;
                    if (turn < best) {
                        best = turn;
                        next = c;
                    }
                }
                e = next;
            }
            std::vector<Vec2> poly;
            for (int i : loop) poly.push_back({dot(m.v[size_t(i)], u), dot(m.v[size_t(i)], v)});
            const double a = signedArea(poly);
            f.loops.push_back(std::move(loop));
            if (a > bestArea) {
                bestArea = a;
                std::swap(f.loops.front(), f.loops.back());
            }
        }
        if (!f.loops.empty()) faces.push_back(std::move(f));
    }
    return faces;
}

bool offsetFaces(const Mesh &m, const std::vector<double> &inward, Mesh &out, QString *errOut)
{
    struct Plane { Vec3 n; double d; };
    std::vector<std::vector<Plane>> planes(m.v.size());
    for (size_t i = 0; i < m.t.size(); ++i) {
        const Vec3 c = triCross(m, m.t[i]);
        const double l = length(c);
        double longest = 0.0;
        for (size_t k = 0; k < 3; ++k) longest = std::max(longest, distance(m.v[size_t(m.t[i][k])], m.v[size_t(m.t[i][(k + 1) % 3])]));
        if (l <= 1e-9 * longest * longest) continue;
        const Vec3 n = mul(c, 1.0 / l);
        for (int v : m.t[i]) {
            bool known = false;
            for (const Plane &p : planes[size_t(v)]) known = known || (dot(p.n, n) > 1.0 - 1e-12 && p.d == inward[i]);
            if (!known) planes[size_t(v)].push_back({n, inward[i]});
        }
    }
    out = m;
    for (size_t i = 0; i < m.v.size(); ++i) {
        // Smallest move that shifts every plane at the vertex by its distance (pseudo-inverse of the normal equations).
        double a[3][3] = {}, b[3] = {}, q[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        double largest = 0.0;
        for (const Plane &p : planes[i]) {
            const double n[3] = {p.n.x, p.n.y, p.n.z};
            for (int r = 0; r < 3; ++r) {
                b[r] -= n[r] * p.d;
                for (int c = 0; c < 3; ++c) a[r][c] += n[r] * n[c];
            }
            largest = std::max(largest, std::abs(p.d));
        }
        for (int sweep = 0; sweep < 40; ++sweep) {
            int r = 0, c = 1;
            if (std::abs(a[0][2]) > std::abs(a[r][c])) c = 2;
            if (std::abs(a[1][2]) > std::abs(a[r][c])) { r = 1; c = 2; }
            if (std::abs(a[r][c]) < 1e-15) break;
            const double th = 0.5 * std::atan2(2.0 * a[r][c], a[c][c] - a[r][r]), cs = std::cos(th), sn = std::sin(th);
            for (int k = 0; k < 3; ++k) {
                const double x = a[k][r], y = a[k][c];
                a[k][r] = cs * x - sn * y;
                a[k][c] = sn * x + cs * y;
            }
            for (int k = 0; k < 3; ++k) {
                const double x = a[r][k], y = a[c][k];
                a[r][k] = cs * x - sn * y;
                a[c][k] = sn * x + cs * y;
                const double qx = q[k][r], qy = q[k][c];
                q[k][r] = cs * qx - sn * qy;
                q[k][c] = sn * qx + cs * qy;
            }
        }
        double x[3] = {};
        for (int k = 0; k < 3; ++k) {
            if (a[k][k] < 1e-10) continue;
            const double s = (q[0][k] * b[0] + q[1][k] * b[1] + q[2][k] * b[2]) / a[k][k];
            for (int r = 0; r < 3; ++r) x[r] += q[r][k] * s;
        }
        const Vec3 move{x[0], x[1], x[2]};
        for (const Plane &p : planes[i]) {
            if (std::abs(dot(p.n, move) + p.d) > 0.01 * largest) {
                if (errOut) *errOut = QStringLiteral("стенку постоянной толщины нельзя построить: в одной вершине сходится больше трёх разных граней.");
                return false;
            }
        }
        out.v[i] = add(m.v[i], move);
    }
    for (size_t i = 0; i < m.t.size(); ++i) {
        const Vec3 before = triCross(m, m.t[i]), after = triCross(out, m.t[i]);
        const double l = length(before);
        if (l > 0.0 && dot(before, after) <= 1e-9 * l * l) {
            if (errOut) *errOut = QStringLiteral("толщина стенки слишком велика: одна из граней исчезает.");
            return false;
        }
    }
    return true;
}

// -------------------------------------------------------------------------------------------------------------- boolean

namespace {

struct Side
{
    const Mesh *m = nullptr;
    std::vector<int> pool;                       // pool point of every vertex
    std::vector<int> groupOf;
    std::vector<FaceGroup> groups;
    std::vector<Box> groupBox;
    std::vector<std::vector<std::pair<int, int>>> cuts; // per group: pool point pairs
    std::vector<std::vector<int>> coplanar;      // per group: groups of the other side in the same plane
};

struct Piece { std::array<int, 3> v; int source; int group; };

/// One attempt with a fixed tolerance.
bool booleanAt(const Mesh &a, const Mesh &b, Op op, double tol, Mesh &out, std::vector<int> &source, QString *why)
{
    Side s[2];
    s[0].m = &a;
    s[1].m = &b;
    PointPool pool(2.0 * tol);
    const Box boxes[2] = {meshBox(a).grown(4.0 * tol), meshBox(b).grown(4.0 * tol)};
    std::vector<int> candidates[2];
    for (int k = 0; k < 2; ++k) {
        s[k].pool.resize(s[k].m->v.size());
        for (size_t i = 0; i < s[k].m->v.size(); ++i) s[k].pool[i] = pool.add(s[k].m->v[i]);
        for (size_t i = 0; i < s[k].m->t.size(); ++i)
            if (triBox(*s[k].m, int(i)).overlaps(boxes[1 - k])) candidates[k].push_back(int(i));
        buildGroups(*s[k].m, sortedEdges(*s[k].m), candidates[k], tol, s[k].groupOf, s[k].groups);
        s[k].cuts.resize(s[k].groups.size());
        s[k].coplanar.resize(s[k].groups.size());
    }

    // Where an edge of one solid crosses the plane of a face of the other. Both triangles at the edge get the same point.
    std::unordered_map<std::uint64_t, std::vector<std::pair<int, int>>> pierced[2];
    const auto pierce = [&](int side, int u, int v, int group, double du, double dv) {
        if (u > v) {
            std::swap(u, v);
            std::swap(du, dv);
        }
        auto &list = pierced[side][pairKey(u, v)];
        for (const auto &p : list)
            if (p.first == group) return p.second;
        const Vec3 &p = s[side].m->v[size_t(u)], &q = s[side].m->v[size_t(v)];
        const double t = du / (du - dv);
        const int id = pool.add({p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t, p.z + (q.z - p.z) * t});
        list.push_back({group, id});
        return id;
    };
    // The part of a triangle that lies in the plane of a face of the other solid: 2 points, or none.
    const auto slice = [&](int side, int tri, int group, int pts[2], bool &flat) {
        const FaceGroup &g = s[1 - side].groups[size_t(group)];
        const auto &t = s[side].m->t[size_t(tri)];
        double d[3];
        int sign[3], zeros = 0;
        for (int i = 0; i < 3; ++i) {
            d[i] = dot(g.n, s[side].m->v[size_t(t[size_t(i)])]) - g.w;
            sign[i] = d[i] > tol ? 1 : (d[i] < -tol ? -1 : 0);
            zeros += sign[i] == 0;
        }
        flat = zeros == 3;
        if (flat) return false;
        int n = 0;
        for (int i = 0; i < 3 && n < 2; ++i)
            if (sign[i] == 0) pts[n++] = s[side].pool[size_t(t[size_t(i)])];
        for (int i = 0; i < 3 && n < 2; ++i) {
            const int j = (i + 1) % 3;
            if (sign[i] * sign[j] < 0) pts[n++] = pierce(side, t[size_t(i)], t[size_t(j)], group, d[i], d[j]);
        }
        return n == 2;
    };

    struct Interval { double lo, hi; int idLo, idHi; };
    std::unordered_map<std::uint64_t, std::vector<Interval>> crossings;
    std::unordered_set<std::uint64_t> flatPairs;
    {
        std::vector<Box> bb;
        for (int t : candidates[1]) bb.push_back(triBox(b, t).grown(2.0 * tol));
        const BoxTree tree(std::move(bb));
        for (int ta : candidates[0]) {
            const int ga = s[0].groupOf[size_t(ta)];
            tree.query(triBox(a, ta), [&](int hit) {
                const int tb = candidates[1][size_t(hit)];
                const int gb = s[1].groupOf[size_t(tb)];
                int pa[2], pb[2];
                bool flatA = false, flatB = false;
                const bool cutA = slice(0, ta, gb, pa, flatA);
                const bool cutB = slice(1, tb, ga, pb, flatB);
                if (flatA || flatB) {
                    flatPairs.insert(pairKey(ga, gb));
                    return;
                }
                if (!cutA || !cutB) return;
                const Vec3 dir = normalized(cross(s[0].groups[size_t(ga)].n, s[1].groups[size_t(gb)].n));
                const auto ordered = [&](int p[2]) {
                    double x = dot(dir, pool.points[size_t(p[0])]), y = dot(dir, pool.points[size_t(p[1])]);
                    if (x > y) {
                        std::swap(x, y);
                        std::swap(p[0], p[1]);
                    }
                    return std::pair<double, double>(x, y);
                };
                const auto [a0, a1] = ordered(pa);
                const auto [b0, b1] = ordered(pb);
                Interval iv{std::max(a0, b0), std::min(a1, b1), a0 > b0 ? pa[0] : pb[0], a1 < b1 ? pa[1] : pb[1]};
                if (iv.hi - iv.lo <= tol || iv.idLo == iv.idHi) return;
                crossings[pairKey(ga, gb)].push_back(iv);
            });
        }
    }
    std::unordered_set<int> special; // points at which edges may have to be split
    for (auto &[key, list] : crossings) {
        const int ga = int(key >> 32), gb = int(key & 0xffffffffu);
        std::sort(list.begin(), list.end(), [](const Interval &x, const Interval &y) { return x.lo < y.lo; });
        for (size_t i = 0; i < list.size();) {
            Interval cur = list[i];
            for (++i; i < list.size() && list[i].lo <= cur.hi + 2.0 * tol; ++i) {
                if (list[i].hi > cur.hi) {
                    cur.hi = list[i].hi;
                    cur.idHi = list[i].idHi;
                }
            }
            if (cur.idLo == cur.idHi) continue;
            s[0].cuts[size_t(ga)].push_back({cur.idLo, cur.idHi});
            s[1].cuts[size_t(gb)].push_back({cur.idLo, cur.idHi});
            special.insert(cur.idLo);
            special.insert(cur.idHi);
        }
    }
    for (int k = 0; k < 2; ++k)
        for (const FaceGroup &g : s[k].groups) {
            Box gb;
            for (const auto &e : g.boundary) {
                const Vec3 &p = pool.points[size_t(s[k].pool[size_t(e.first)])];
                gb.include(p);
                Box pb;
                pb.include(p);
                if (pb.overlaps(boxes[1 - k])) special.insert(s[k].pool[size_t(e.first)]);
            }
            s[k].groupBox.push_back(gb.grown(2.0 * tol));
        }
    for (const std::uint64_t key : flatPairs) {
        const int g[2] = {int(key >> 32), int(key & 0xffffffffu)};
        for (int k = 0; k < 2; ++k) {
            s[k].coplanar[size_t(g[k])].push_back(g[1 - k]);
            for (const auto &e : s[1 - k].groups[size_t(g[1 - k])].boundary) {
                const int u = s[1 - k].pool[size_t(e.first)], v = s[1 - k].pool[size_t(e.second)];
                Box eb;
                eb.include(pool.points[size_t(u)]);
                eb.include(pool.points[size_t(v)]);
                if (u != v && eb.overlaps(s[k].groupBox[size_t(g[k])])) {
                    s[k].cuts[size_t(g[k])].push_back({u, v});
                    special.insert(u);
                    special.insert(v);
                }
            }
        }
    }

    const std::vector<int> specials(special.begin(), special.end());
    std::vector<Box> pb;
    for (int id : specials) {
        Box one;
        one.include(pool.points[size_t(id)]);
        pb.push_back(one);
    }
    const BoxTree pointTree(std::move(pb));
    std::unordered_map<std::uint64_t, std::vector<int>> splitCache;
    // The points on the segment u-v in order, ends included. Depends only on the pair, so all faces split it alike.
    const auto split = [&](int u, int v) {
        const bool swapped = u > v;
        if (swapped) std::swap(u, v);
        const auto [it, fresh] = splitCache.try_emplace(pairKey(u, v));
        if (fresh) {
            const Vec3 &p = pool.points[size_t(u)];
            const Vec3 d = sub(pool.points[size_t(v)], p);
            const double len = length(d);
            Box q;
            q.include(p);
            q.include(pool.points[size_t(v)]);
            std::vector<std::pair<double, int>> on;
            pointTree.query(q.grown(3.0 * tol), [&](int hit) {
                const int id = specials[size_t(hit)];
                if (id == u || id == v) return;
                const Vec3 r = sub(pool.points[size_t(id)], p);
                const double t = dot(r, d) / len;
                if (t > 0.0 && t < len && length(sub(r, mul(d, t / len))) <= 3.0 * tol) on.push_back({t, id});
            });
            std::sort(on.begin(), on.end());
            it->second.push_back(u);
            for (const auto &o : on) it->second.push_back(o.second);
            it->second.push_back(v);
        }
        std::vector<int> r = it->second;
        if (swapped) std::reverse(r.begin(), r.end());
        return r;
    };

    std::unordered_set<std::uint64_t> barrier;
    std::vector<Piece> pieces[2];
    for (int k = 0; k < 2; ++k) {
        std::vector<char> redone(s[k].groups.size(), 0);
        for (size_t gi = 0; gi < s[k].groups.size(); ++gi) {
            const FaceGroup &g = s[k].groups[gi];
            std::vector<std::vector<int>> border;
            bool touched = !s[k].cuts[gi].empty();
            for (const auto &e : g.boundary) {
                const int u = s[k].pool[size_t(e.first)], v = s[k].pool[size_t(e.second)];
                if (u == v) continue;
                border.push_back(split(u, v));
                touched = touched || border.back().size() > 2;
            }
            if (!touched) continue;
            redone[gi] = 1;
            Vec3 ux, uy;
            basisFor(g.n, ux, uy);
            const Vec3 o = border.empty() ? Vec3{} : pool.points[size_t(border.front().front())];
            std::vector<std::vector<int>> inner;
            std::unordered_set<std::uint64_t> seen;
            for (const auto &c : s[k].cuts[gi]) {
                const std::vector<int> chain = split(c.first, c.second);
                for (size_t i = 0; i + 1 < chain.size(); ++i)
                    if (seen.insert(edgeKey(chain[i], chain[i + 1])).second) inner.push_back({chain[i], chain[i + 1]});
            }
            std::unordered_map<int, int> local;
            std::vector<int> global;
            std::vector<Vec2> flat;
            double lo[2] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
            double hi[2] = {std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
            for (const auto *set : {&border, &inner})
                for (const auto &chain : *set)
                    for (int id : chain)
                        if (local.try_emplace(id, int(global.size())).second) {
                            const Vec3 d = sub(pool.points[size_t(id)], o);
                            flat.push_back({dot(d, ux), dot(d, uy)});
                            global.push_back(id);
                            lo[0] = std::min(lo[0], flat.back().x);
                            hi[0] = std::max(hi[0], flat.back().x);
                            lo[1] = std::min(lo[1], flat.back().y);
                            hi[1] = std::max(hi[1], flat.back().y);
                        }
            Cdt2d cdt(lo[0], lo[1], hi[0], hi[1]);
            for (size_t i = 0; i < flat.size(); ++i)
                if (cdt.addPoint(flat[i]) != int(i)) {
                    *why = QStringLiteral("совпадающие точки в грани");
                    return false;
                }
            for (const auto &chain : border)
                for (size_t i = 0; i + 1 < chain.size(); ++i)
                    if (!cdt.addEdge(local[chain[i]], local[chain[i + 1]], Cdt2d::kBoundary)) {
                        *why = QStringLiteral("контур грани пересекает сам себя");
                        return false;
                    }
            for (const auto &e : inner)
                if (!cdt.addEdge(local[e[0]], local[e[1]], Cdt2d::kBarrier)) {
                    *why = QStringLiteral("линии пересечения накладываются");
                    return false;
                }
            if (!cdt.markInside()) {
                *why = QStringLiteral("контур грани не замкнут");
                return false;
            }
            double before = 0.0, after = 0.0, border2 = 0.0;
            for (int t : g.tris) before += 0.5 * dot(triCross(*s[k].m, s[k].m->t[size_t(t)]), g.n);
            for (const auto &e : g.boundary) border2 += distance(s[k].m->v[size_t(e.first)], s[k].m->v[size_t(e.second)]);
            for (const auto &t : cdt.triangles()) {
                if (!t.inside) continue;
                const std::array<int, 3> v{{global[size_t(t.v[0] - 3)], global[size_t(t.v[1] - 3)], global[size_t(t.v[2] - 3)]}};
                const Vec3 c = cross(sub(pool.points[size_t(v[1])], pool.points[size_t(v[0])]), sub(pool.points[size_t(v[2])], pool.points[size_t(v[0])]));
                after += 0.5 * dot(c, g.n);
                pieces[k].push_back({v, g.tris.front(), int(gi)});
                for (int i = 0; i < 3; ++i)
                    if (t.c[size_t(i)] >= Cdt2d::kBarrier) barrier.insert(edgeKey(v[size_t((i + 1) % 3)], v[size_t((i + 2) % 3)]));
            }
            if (std::abs(before - after) > 1e-9 * before + 10.0 * tol * border2) {
                *why = QStringLiteral("площадь грани изменилась при разбиении");
                return false;
            }
        }
        for (size_t t = 0; t < s[k].m->t.size(); ++t) {
            const int g = s[k].groupOf[t];
            if (g >= 0 && redone[size_t(g)]) continue;
            std::array<int, 3> v;
            for (size_t i = 0; i < 3; ++i) v[i] = s[k].pool[size_t(s[k].m->t[t][i])];
            if (v[0] != v[1] && v[1] != v[2] && v[2] != v[0]) pieces[k].push_back({v, int(t), g});
        }
    }

    // Patches between intersection lines lie entirely inside, outside or on the other solid.
    out = {};
    source.clear();
    std::vector<int> outVertex(pool.points.size(), -1);
    for (int k = 0; k < 2; ++k) {
        const std::vector<Piece> &p = pieces[k];
        std::vector<EdgeUse> edges;
        edges.reserve(p.size() * 3);
        for (size_t i = 0; i < p.size(); ++i)
            for (int c = 0; c < 3; ++c) {
                const std::uint64_t key = edgeKey(p[i].v[size_t(c)], p[i].v[size_t((c + 1) % 3)]);
                if (!barrier.count(key)) edges.push_back({key, int(i), c});
            }
        std::sort(edges.begin(), edges.end(), [](const EdgeUse &x, const EdgeUse &y) { return x.key != y.key ? x.key < y.key : x.tri < y.tri; });
        std::vector<int> root(p.size());
        for (size_t i = 0; i < root.size(); ++i) root[i] = int(i);
        const auto find = [&](int i) {
            while (root[size_t(i)] != i) i = root[size_t(i)] = root[size_t(root[size_t(i)])];
            return i;
        };
        for (size_t i = 1; i < edges.size(); ++i)
            if (edges[i].key == edges[i - 1].key) root[size_t(find(edges[i].tri))] = find(edges[i - 1].tri);
        std::unordered_map<int, std::pair<double, int>> sample; // patch -> its largest triangle
        for (size_t i = 0; i < p.size(); ++i) {
            const Vec3 &q = pool.points[size_t(p[i].v[0])];
            const double area = length(cross(sub(pool.points[size_t(p[i].v[1])], q), sub(pool.points[size_t(p[i].v[2])], q)));
            auto &best = sample.try_emplace(find(int(i)), std::pair<double, int>(-1.0, -1)).first->second;
            if (area > best.first) best = {area, int(i)};
        }
        std::unordered_map<int, int> keep; // 0 drop, 1 keep, -1 keep reversed
        for (const auto &[patch, best] : sample) {
            const Piece &r = p[size_t(best.second)];
            const Vec3 c = mul(add(add(pool.points[size_t(r.v[0])], pool.points[size_t(r.v[1])]), pool.points[size_t(r.v[2])]), 1.0 / 3.0);
            int onSame = 0; // 1 same direction, -1 opposite
            if (r.group >= 0) {
                for (int og : s[k].coplanar[size_t(r.group)]) {
                    const FaceGroup &g = s[1 - k].groups[size_t(og)];
                    Vec3 ux, uy;
                    basisFor(g.n, ux, uy);
                    const Vec2 q{dot(c, ux), dot(c, uy)};
                    for (int t : g.tris) {
                        Vec2 f[3];
                        for (int i = 0; i < 3; ++i) {
                            const Vec3 &x = s[1 - k].m->v[size_t(s[1 - k].m->t[size_t(t)][size_t(i)])];
                            f[i] = {dot(x, ux), dot(x, uy)};
                        }
                        if (orient2d(f[0], f[1], q) >= 0.0 && orient2d(f[1], f[2], q) >= 0.0 && orient2d(f[2], f[0], q) >= 0.0) {
                            onSame = dot(s[k].groups[size_t(r.group)].n, g.n) > 0.0 ? 1 : -1;
                            break;
                        }
                    }
                    if (onSame) break;
                }
            }
            int decision = 0;
            if (onSame) {
                if (k == 0) decision = (op == Op::Subtract) ? (onSame < 0) : (onSame > 0);
            } else {
                Box cb;
                cb.include(c);
                const bool inside = cb.overlaps(boxes[1 - k]) && windingNumber(*s[1 - k].m, c) > 0.5;
                if (op == Op::Union) decision = !inside;
                else if (op == Op::Intersect) decision = inside;
                else decision = k == 0 ? int(!inside) : (inside ? -1 : 0);
            }
            keep[patch] = decision;
        }
        for (size_t i = 0; i < p.size(); ++i) {
            const int d = keep[find(int(i))];
            if (!d) continue;
            std::array<int, 3> t;
            for (size_t c = 0; c < 3; ++c) {
                int &v = outVertex[size_t(p[i].v[c])];
                if (v < 0) {
                    v = int(out.v.size());
                    out.v.push_back(pool.points[size_t(p[i].v[c])]);
                }
                t[c] = v;
            }
            if (d < 0) std::swap(t[1], t[2]);
            out.t.push_back(t);
            source.push_back(k == 0 ? p[i].source : -1 - p[i].source);
        }
    }
    if (out.t.empty()) return true;
    if (!isClosed(out)) {
        *why = QStringLiteral("результат не замкнут");
        return false;
    }
    const double va = signedVolume(a), vb = signedVolume(b), v = signedVolume(out);
    const double slack = 1e-6 * (va + vb);
    const bool sane = op == Op::Union ? (v >= std::max(va, vb) - slack && v <= va + vb + slack)
        : (op == Op::Subtract ? (v >= va - vb - slack && v <= va + slack && v >= -slack) : (v >= -slack && v <= std::min(va, vb) + slack));
    if (!sane) *why = QStringLiteral("объём результата невозможен");
    return sane;
}

} // namespace

bool boolean(const Mesh &aIn, const Mesh &bIn, Op op, Mesh &out, QString *errOut, std::vector<int> *sourceOut)
{
    const auto fail = [&](const QString &text) {
        if (errOut) *errOut = text;
        return false;
    };
    const Box box[2] = {meshBox(aIn), meshBox(bIn)};
    Box all = box[0];
    all.include(box[1]);
    double farthest = 0.0;
    for (int k = 0; k < 3; ++k) farthest = std::max({farthest, std::abs(all.lo[k]), std::abs(all.hi[k])});
    const double size = std::min(box[0].diagonal(), box[1].diagonal());
    const double base = std::max(std::min(1e-5, 1e-6 * size), 1e-11 * farthest);

    Mesh a = aIn, b = bIn;
    std::vector<int> kept[2];
    weld(a, 0.1 * base, &kept[0]);
    weld(b, 0.1 * base, &kept[1]);
    if (!isClosed(a) || !isClosed(b))
        return fail(QStringLiteral("операнд не является замкнутым телом (открытых рёбер: %1).").arg(openEdgeCount(isClosed(a) ? b : a)));

    QString why;
    std::vector<int> source;
    for (const double factor : {1.0, 0.1, 10.0, 0.01, 50.0}) {
        if (AiToolCancellation::isCancelled()) return fail(QStringLiteral("операция остановлена пользователем."));
        const double tol = base * factor;
        if (tol < 4e-16 * farthest * 8.0) continue;
        if (booleanAt(a, b, op, tol, out, source, &why)) {
            if (sourceOut) {
                for (int &i : source) i = i >= 0 ? kept[0][size_t(i)] : -1 - kept[1][size_t(-1 - i)];
                *sourceOut = std::move(source);
            }
            return true;
        }
    }
    out = {};
    return fail(QStringLiteral("не удалось получить замкнутое тело (%1). Сдвиньте тела на 0,01 мм или упростите форму.").arg(why));
}

QString part21Real(double v)
{
    if (!std::isfinite(v) || v == 0.0) return QStringLiteral("0.");
    QString s = QString::number(v, 'g', 15).toUpper();
    if (!s.contains(QLatin1Char('.'))) {
        const int e = int(s.indexOf(QLatin1Char('E')));
        s.insert(e < 0 ? int(s.size()) : e, QLatin1Char('.'));
    }
    return s;
}

QString part21Text(const QString &text)
{
    QString out;
    for (qsizetype i = 0; i < text.size();) {
        const ushort c = text.at(i).unicode();
        if (c >= 0x7f) {
            out += QStringLiteral("\\X2\\");
            for (; i < text.size() && text.at(i).unicode() >= 0x7f; ++i) out += QStringLiteral("%1").arg(uint(text.at(i).unicode()), 4, 16, QLatin1Char('0')).toUpper();
            out += QStringLiteral("\\X0\\");
            continue;
        }
        if (c == '\'') out += QStringLiteral("''");
        else if (c == '\\') out += QStringLiteral("\\\\");
        else if (c == '%' && i + 1 < text.size() && text.at(i + 1).isDigit()) out += QStringLiteral("\\X\\25"); // would be a place marker for QString::arg
        else out += c < 0x20 ? QChar(QLatin1Char(' ')) : QChar(c);
        ++i;
    }
    return out;
}

} // namespace AiSolidMesh
