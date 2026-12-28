#ifndef AISOLIDMESHKERNEL_H
#define AISOLIDMESHKERNEL_H

#include "engineering/AiParametric3dEngine.h"

#include <QString>

#include <array>
#include <utility>
#include <vector>

/// Internal geometry shared by the parametric 3D builder and the STEP reader and writer. Not part of the SDK interface.
namespace AiSolidMesh {

using Vec3 = AiParametric3dVec3;
struct Vec2 { double x = 0.0, y = 0.0; };

inline Vec3 add(const Vec3 &a, const Vec3 &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 sub(const Vec3 &a, const Vec3 &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 mul(const Vec3 &a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(const Vec3 &a, const Vec3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3 &a, const Vec3 &b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double length(const Vec3 &a);
double distance(const Vec3 &a, const Vec3 &b);
/// Unit vector, or fallback when a is too short to have a direction.
Vec3 normalized(const Vec3 &a, const Vec3 &fallback = {0.0, 0.0, 1.0});
/// Unit vectors u, v that make (u, v, w) right-handed; w must be a unit vector.
void basisFor(const Vec3 &w, Vec3 &u, Vec3 &v);

/// Sign of the area of (a, b, c), exact for all double input: > 0 when counter-clockwise.
double orient2d(const Vec2 &a, const Vec2 &b, const Vec2 &c);

struct Mesh
{
    std::vector<Vec3> v;
    std::vector<std::array<int, 3>> t;
};

/// Constrained Delaunay triangulation. All points must lie within the bounds given to the constructor.
class Cdt2d
{
public:
    /// Weight of an edge that separates material from emptiness; other edges only separate patches.
    static constexpr int kBoundary = 1;
    static constexpr int kBarrier = 1 << 16;

    Cdt2d(double minX, double minY, double maxX, double maxY);

    /// Returns the vertex index; a point that already exists returns the existing index.
    int addPoint(const Vec2 &p);
    /// Adds an edge that later changes keep. Returns false when it crosses another such edge.
    bool addEdge(int a, int b, int weight = kBoundary);
    /// Marks the triangles inside an odd number of boundary loops. Returns false when a loop is not closed.
    bool markInside();
    /// After markInside(): adds a point strictly inside the marked region. Returns -1 elsewhere or on a kept edge.
    /// close: an existing point close to p, where the search starts.
    int addInteriorPoint(const Vec2 &p, int close = -1);

    struct Tri
    {
        std::array<int, 3> v{{-1, -1, -1}};  // counter-clockwise
        std::array<int, 3> n{{-1, -1, -1}};  // neighbour across the edge opposite to v[i]
        std::array<int, 3> c{{0, 0, 0}};     // summed weight of that edge
        bool inside = false;
    };
    const std::vector<Tri> &triangles() const { return m_t; }
    Vec2 point(int i) const;

private:
    int locate(const Vec2 &p) const;
    int insertAt(int t, const Vec2 &p, bool keepEdges);
    void flip(int t, int i);
    void relink(int t, int oldNeighbour, int newNeighbour);
    bool findEdge(int a, int b, int &t, int &i) const;
    void legalize(std::vector<int> &stack, int p);
    double incircle(int a, int b, int c, int d) const;

    std::vector<Vec2> m_p;
    std::vector<int> m_vt;
    std::vector<Tri> m_t;
    double m_scale = 1.0;
    Vec2 m_centre;
    mutable int m_last = 0;
};

/// Triangulates a planar region given by closed loops (outer contour and holes in any orientation). Triangles are
/// counter-clockwise and index the points of all loops in order. Fails when loops cross each other.
bool triangulateLoops(const std::vector<std::vector<Vec2>> &loops, std::vector<std::array<int, 3>> &out);
/// True when the closed polygon does not cross or touch itself.
bool isSimplePolygon(const std::vector<Vec2> &poly);
double signedArea(const std::vector<Vec2> &poly);

/// Every edge is used equally often in both directions, so the mesh bounds a volume.
bool isClosed(const Mesh &m);
/// Closed, and every edge joins exactly two triangles.
bool isManifold(const Mesh &m);
double signedVolume(const Mesh &m);
/// Number of edges that have no matching opposite edge.
int openEdgeCount(const Mesh &m);
/// Merges vertices closer than tol and drops triangles that collapse. keptOut: former index of every remaining triangle.
void weld(Mesh &m, double tol, std::vector<int> *keptOut = nullptr);
/// Winding number of a closed mesh around p: 1 inside, 0 outside.
double windingNumber(const Mesh &m, const Vec3 &p);
/// Distances along origin + s * dir (dir is a unit vector) at which the line crosses the surface, sorted, with
/// true where the surface faces against dir.
std::vector<std::pair<double, bool>> lineHits(const Mesh &m, const Vec3 &origin, const Vec3 &dir);
/// Distance from a point to the nearest point of a triangle.
double distanceToTriangle(const Vec3 &p, const Vec3 &a, const Vec3 &b, const Vec3 &c);
/// Splits a mesh into parts connected through shared edges.
std::vector<Mesh> connectedParts(const Mesh &m);

enum class Op { Union, Subtract, Intersect };
/// Boolean of two closed solids. sourceOut (optional) gives for every result triangle its triangle in a (index >= 0) or
/// in b (-1 - index). Returns false with a message when the operands are not closed or no closed result was reached:
/// a wrong solid is never returned. An empty result is success with an empty mesh.
bool boolean(const Mesh &a, const Mesh &b, Op op, Mesh &out, QString *errOut, std::vector<int> *sourceOut = nullptr);

/// Planar faces of a mesh: neighbouring triangles in one plane, as loops of vertex indices with the material on the left.
struct PlanarFace
{
    Vec3 normal;
    std::vector<std::vector<int>> loops;   // the first loop is the outer contour
};
std::vector<PlanarFace> planarFaces(const Mesh &m);

/// Moves every face inwards by the distance chosen for its normal. Fails when a face disappears or the vertex cannot
/// keep the distance to all its faces.
bool offsetFaces(const Mesh &m, const std::vector<double> &inwardByTriangle, Mesh &out, QString *errOut);

/// Values of ISO 10303-21 files (STEP, IFC).
QString part21Real(double v);
/// Content of a quoted string: characters outside ASCII become \X2\ sequences.
QString part21Text(const QString &s);

} // namespace AiSolidMesh

#endif // AISOLIDMESHKERNEL_H
