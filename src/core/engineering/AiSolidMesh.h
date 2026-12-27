#ifndef AISOLIDMESH_H
#define AISOLIDMESH_H

// Solid bodies as closed sets of flat convex polygons: triangulation with holes, boolean operations, sections, distances.
// Used by the IFC geometry reader, slicer and clash check. Coordinates in metres. Internal to AiCore.

#include "engineering/AiIfcGeometryProvider.h"

#include <QList>

namespace AiSolid
{
using Faces = QList<AiFace3d>;
using Loop = QList<AiVec3d>;

constexpr double kEps = 1e-6; // points closer than 1 micrometre are the same point

inline AiVec3d add(const AiVec3d &a, const AiVec3d &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline AiVec3d sub(const AiVec3d &a, const AiVec3d &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline AiVec3d mul(const AiVec3d &a, double k) { return {a.x * k, a.y * k, a.z * k}; }
inline double dot(const AiVec3d &a, const AiVec3d &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline AiVec3d cross(const AiVec3d &a, const AiVec3d &b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double length(const AiVec3d &a);
AiVec3d normalized(const AiVec3d &a, const AiVec3d &fallback = {0.0, 0.0, 1.0});

/// Flat polygon with holes (each loop without a repeated last point) -> convex polygons with the same normal.
/// A loop that is not flat is split into triangles that keep its vertices. false = the outline crosses itself.
bool appendPolygon(const Loop &outer, const QList<Loop> &holes, Faces &out);

double volume(const Faces &faces);              // signed: positive when the normals look outwards
double area(const Faces &faces);
double faceArea(const AiFace3d &face);
AiAabb3d bounds(const Faces &faces);
Faces transformed(const Faces &faces, const AiMat4d &m); // keeps the normals outwards for mirrored matrices
double determinant(const AiMat4d &m);
Faces flipped(const Faces &faces);

/// Checks that every edge has a neighbour and makes the winding consistent with the normals looking outwards.
/// false = the surface has free edges, so it does not enclose a volume.
bool closeAndOrient(QList<QList<Loop>> &loopsOfFaces);

/// Winding number test: true inside a closed body, also when several bodies overlap.
bool containsPoint(const Faces &faces, const AiVec3d &p);

enum class Op { Subtract, Intersect, Unite };
/// Both operands closed with outward normals. false = the work limit was reached and `out` is not valid.
bool boolean(const Faces &a, const Faces &b, Op op, Faces &out);

/// Smallest thickness of the body measured along the normals of its faces.
double thickness(const Faces &faces);

/// Smallest distance between two surfaces, 0 when they touch or cross. Larger than `limit` -> returns `limit`.
double distance(const Faces &a, const Faces &b, double limit, AiVec3d *atA = nullptr, AiVec3d *atB = nullptr);
double distance(const Faces &faces, const AiVec3d &p, double limit);

struct Region { Loop outer; QList<Loop> holes; }; // outer counter-clockwise when looking against the normal of the plane
/// Cut of a closed body by a plane. false when the outline could not be closed (surface with gaps).
bool section(const Faces &faces, const AiVec3d &origin, const AiVec3d &normal, QList<Region> &out);
double loopArea(const Loop &loop, const AiVec3d &normal); // signed
} // namespace AiSolid

#endif // AISOLIDMESH_H
