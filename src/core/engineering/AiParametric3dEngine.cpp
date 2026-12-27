#include "engineering/AiParametric3dEngine.h"

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Vec2
{
    double x = 0.0;
    double y = 0.0;
};

using Vec3 = AiParametric3dVec3;

Vec3 vSub(const Vec3 &a, const Vec3 &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 vCross(const Vec3 &a, const Vec3 &b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double vDot(const Vec3 &a, const Vec3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double vLen(const Vec3 &a) { return std::sqrt(vDot(a, a)); }
double vDistSq(const Vec3 &a, const Vec3 &b)
{
    const double dx = a.x - b.x;
    const double dy = a.y - b.y;
    const double dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

bool isFiniteVec3(const Vec3 &v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

double signedArea2d(const QList<Vec2> &poly)
{
    double sum = 0.0;
    const int n = poly.size();
    for (int i = 0; i < n; ++i) {
        const Vec2 &a = poly.at(i);
        const Vec2 &b = poly.at((i + 1) % n);
        sum += (a.x * b.y - b.x * a.y);
    }
    return 0.5 * sum;
}

Vec2 centroid2d(const QList<Vec2> &poly)
{
    if (poly.isEmpty()) return {};
    double sx = 0.0, sy = 0.0;
    for (const Vec2 &p : poly) { sx += p.x; sy += p.y; }
    return {sx / poly.size(), sy / poly.size()};
}

QList<Vec2> stripClosingAndDup2d(const QList<Vec2> &raw)
{
    QList<Vec2> out;
    for (const Vec2 &p : raw) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y)) continue;
        if (out.isEmpty() || std::hypot(p.x - out.last().x, p.y - out.last().y) > 1e-6) {
            out.append(p);
        }
    }
    while (out.size() >= 2 &&
           std::hypot(out.first().x - out.last().x, out.first().y - out.last().y) <= 1e-6) {
        out.removeLast();
    }
    return out;
}

QList<Vec2> applyCornerFillet2d(const QList<Vec2> &polyIn, double filletRadius, int arcSteps = 4)
{
    if (filletRadius <= 1e-5 || polyIn.size() < 3) {
        return polyIn;
    }
    QList<Vec2> out;
    const int n = polyIn.size();
    for (int i = 0; i < n; ++i) {
        const Vec2 &prev = polyIn.at((i + n - 1) % n);
        const Vec2 &curr = polyIn.at(i);
        const Vec2 &next = polyIn.at((i + 1) % n);

        const double v1x = prev.x - curr.x;
        const double v1y = prev.y - curr.y;
        const double v2x = next.x - curr.x;
        const double v2y = next.y - curr.y;
        const double len1 = std::hypot(v1x, v1y);
        const double len2 = std::hypot(v2x, v2y);
        if (len1 < 1e-5 || len2 < 1e-5) {
            out.append(curr);
            continue;
        }
        const double u1x = v1x / len1, u1y = v1y / len1;
        const double u2x = v2x / len2, u2y = v2y / len2;
        const double dot = std::clamp(u1x * u2x + u1y * u2y, -1.0, 1.0);
        const double angle = std::acos(dot);
        if (angle > kPi - 0.03 || angle < 0.03) {
            out.append(curr);
            continue;
        }
        const double halfAngle = 0.5 * angle;
        const double maxTan = 0.45 * std::min(len1, len2);
        double tanDist = filletRadius / std::tan(halfAngle);
        double effR = filletRadius;
        if (tanDist > maxTan) {
            tanDist = maxTan;
            effR = tanDist * std::tan(halfAngle);
        }
        if (effR <= 1e-4) {
            out.append(curr);
            continue;
        }

        const Vec2 p1{curr.x + u1x * tanDist, curr.y + u1y * tanDist};
        const Vec2 p2{curr.x + u2x * tanDist, curr.y + u2y * tanDist};
        double bx = u1x + u2x;
        double by = u1y + u2y;
        const double bLen = std::hypot(bx, by);
        if (bLen < 1e-6) {
            out.append(curr);
            continue;
        }
        bx /= bLen;
        by /= bLen;
        const double centerDist = effR / std::sin(halfAngle);
        const Vec2 center{curr.x + bx * centerDist, curr.y + by * centerDist};

        const double a1 = std::atan2(p1.y - center.y, p1.x - center.x);
        double a2 = std::atan2(p2.y - center.y, p2.x - center.x);
        double delta = a2 - a1;
        while (delta > kPi) delta -= 2.0 * kPi;
        while (delta < -kPi) delta += 2.0 * kPi;

        const int steps = std::max(2, arcSteps);
        for (int s = 0; s <= steps; ++s) {
            const double t = static_cast<double>(s) / static_cast<double>(steps);
            const double a = a1 + delta * t;
            out.append(Vec2{center.x + std::cos(a) * effR, center.y + std::sin(a) * effR});
        }
    }
    return stripClosingAndDup2d(out);
}

QList<Vec2> offsetInset2d(const QList<Vec2> &poly, double inset)
{
    if (inset <= 1e-6 || poly.size() < 3) return poly;
    const Vec2 c = centroid2d(poly);
    double avgDist = 0.0;
    for (const Vec2 &p : poly) avgDist += std::hypot(p.x - c.x, p.y - c.y);
    avgDist /= poly.size();
    if (avgDist <= 1e-5) return poly;
    const double factor = std::max(0.05, (avgDist - inset) / avgDist);
    QList<Vec2> out;
    out.reserve(poly.size());
    for (const Vec2 &p : poly) {
        out.append(Vec2{c.x + (p.x - c.x) * factor, c.y + (p.y - c.y) * factor});
    }
    return out;
}

bool pointInTriangle2d(const Vec2 &p, const Vec2 &a, const Vec2 &b, const Vec2 &c)
{
    auto cross = [](const Vec2 &o, const Vec2 &u, const Vec2 &v) {
        return (u.x - o.x) * (v.y - o.y) - (u.y - o.y) * (v.x - o.x);
    };
    const double c1 = cross(a, b, p);
    const double c2 = cross(b, c, p);
    const double c3 = cross(c, a, p);
    return (c1 >= -1e-9 && c2 >= -1e-9 && c3 >= -1e-9);
}

/// Ear-clipping triangulation of a simple CCW 2D polygon.
/// Returns local triangle index triples [0..poly.size()-1].
QList<std::array<int, 3>> triangulatePolygon2d(const QList<Vec2> &polyIn)
{
    QList<std::array<int, 3>> tris;
    const int n = polyIn.size();
    if (n < 3) return tris;
    if (n == 3) {
        tris.append({0, 1, 2});
        return tris;
    }

    const bool wasCw = (signedArea2d(polyIn) < 0.0);
    QList<int> idx;
    idx.reserve(n);
    if (wasCw) {
        for (int i = n - 1; i >= 0; --i) idx.append(i);
    } else {
        for (int i = 0; i < n; ++i) idx.append(i);
    }

    auto cross2 = [](const Vec2 &a, const Vec2 &b, const Vec2 &c) {
        return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    };

    int guard = n * n + 16;
    while (idx.size() > 3 && guard-- > 0) {
        bool clipped = false;
        const int m = idx.size();
        for (int i = 0; i < m; ++i) {
            const int iPrev = idx.at((i + m - 1) % m);
            const int iCurr = idx.at(i);
            const int iNext = idx.at((i + 1) % m);
            const Vec2 &a = polyIn.at(iPrev);
            const Vec2 &b = polyIn.at(iCurr);
            const Vec2 &c = polyIn.at(iNext);
            if (cross2(a, b, c) <= 1e-9) continue;

            bool containsOther = false;
            for (int j = 0; j < m; ++j) {
                const int iOther = idx.at(j);
                if (iOther == iPrev || iOther == iCurr || iOther == iNext) continue;
                if (pointInTriangle2d(polyIn.at(iOther), a, b, c)) {
                    containsOther = true;
                    break;
                }
            }
            if (containsOther) continue;

            tris.append(wasCw ? std::array<int, 3>{iPrev, iNext, iCurr} : std::array<int, 3>{iPrev, iCurr, iNext});
            idx.removeAt(i);
            clipped = true;
            break;
        }
        if (!clipped) {
            // Fallback fan for nearly-collinear/slightly degenerate contours
            for (int i = 1; i + 1 < idx.size(); ++i) {
                const int a = idx.at(0), b = idx.at(i), c = idx.at(i + 1);
                tris.append(wasCw ? std::array<int, 3>{a, c, b} : std::array<int, 3>{a, b, c});
            }
            return tris;
        }
    }
    if (idx.size() == 3) {
        const int a = idx.at(0), b = idx.at(1), c = idx.at(2);
        tris.append(wasCw ? std::array<int, 3>{a, c, b} : std::array<int, 3>{a, b, c});
    }
    return tris;
}

Vec3 mapLocalUvTo3d(const Vec2 &uv, double offset, const QString &axis)
{
    if (axis == QLatin1String("x")) {
        return {offset, uv.x, uv.y};
    }
    if (axis == QLatin1String("y")) {
        return {uv.x, offset, uv.y};
    }
    return {uv.x, uv.y, offset};
}

void ensureOutwardWindingIfClosed(AiParametric3dPartMesh &mesh)
{
    double signedSum6 = 0.0;
    for (const auto &t : mesh.triangles) {
        const Vec3 &v0 = mesh.vertices.at(t[0]);
        const Vec3 &v1 = mesh.vertices.at(t[1]);
        const Vec3 &v2 = mesh.vertices.at(t[2]);
        signedSum6 += vDot(v0, vCross(v1, v2));
    }
    if (signedSum6 < -1e-9) {
        for (auto &t : mesh.triangles) {
            std::swap(t[1], t[2]);
        }
    }
}

void computeSymmetric3x3Eigenvalues(const double tensor[6], double outSorted[3])
{
    // Symmetric 3x3 matrix: [Ixx, Ixy, Ixz; Ixy, Iyy, Iyz; Ixz, Iyz, Izz]
    double a[3][3] = {
        {tensor[0], tensor[3], tensor[4]},
        {tensor[3], tensor[1], tensor[5]},
        {tensor[4], tensor[5], tensor[2]}
    };
    for (int iter = 0; iter < 32; ++iter) {
        int p = 0, q = 1;
        double maxOff = std::abs(a[0][1]);
        if (std::abs(a[0][2]) > maxOff) { maxOff = std::abs(a[0][2]); p = 0; q = 2; }
        if (std::abs(a[1][2]) > maxOff) { maxOff = std::abs(a[1][2]); p = 1; q = 2; }
        if (maxOff <= 1e-12 * std::max({1.0, std::abs(a[0][0]), std::abs(a[1][1]), std::abs(a[2][2])})) {
            break;
        }
        const double app = a[p][p];
        const double aqq = a[q][q];
        const double apq = a[p][q];
        const double tau = (aqq - app) / (2.0 * apq);
        const double t = (tau >= 0.0)
            ? (1.0 / (tau + std::sqrt(1.0 + tau * tau)))
            : (-1.0 / (-tau + std::sqrt(1.0 + tau * tau)));
        const double c = 1.0 / std::sqrt(1.0 + t * t);
        const double s = t * c;
        const int r = 3 - p - q;
        const double arp = a[r][p];
        const double arq = a[r][q];

        a[p][p] = app - t * apq;
        a[q][q] = aqq + t * apq;
        a[p][q] = a[q][p] = 0.0;
        a[r][p] = a[p][r] = c * arp - s * arq;
        a[r][q] = a[q][r] = s * arp + c * arq;
    }
    outSorted[0] = std::max(0.0, a[0][0]);
    outSorted[1] = std::max(0.0, a[1][1]);
    outSorted[2] = std::max(0.0, a[2][2]);
    std::sort(outSorted, outSorted + 3);
}

void computeMeshMetrics(AiParametric3dPartMesh &mesh)
{
    if (mesh.vertices.isEmpty()) {
        mesh.volumeMm3 = 0.0;
        mesh.surfaceAreaMm2 = 0.0;
        mesh.massKg = 0.0;
        for (int k = 0; k < 3; ++k) {
            mesh.bboxMin[k] = 0.0;
            mesh.bboxMax[k] = 0.0;
            mesh.centerOfMassMm[k] = 0.0;
            mesh.principalMomentsKgMm2[k] = 0.0;
        }
        for (int k = 0; k < 6; ++k) mesh.inertiaTensorKgMm2[k] = 0.0;
        return;
    }
    mesh.bboxMin[0] = mesh.bboxMax[0] = mesh.vertices.first().x;
    mesh.bboxMin[1] = mesh.bboxMax[1] = mesh.vertices.first().y;
    mesh.bboxMin[2] = mesh.bboxMax[2] = mesh.vertices.first().z;
    for (const Vec3 &v : mesh.vertices) {
        mesh.bboxMin[0] = std::min(mesh.bboxMin[0], v.x);
        mesh.bboxMin[1] = std::min(mesh.bboxMin[1], v.y);
        mesh.bboxMin[2] = std::min(mesh.bboxMin[2], v.z);
        mesh.bboxMax[0] = std::max(mesh.bboxMax[0], v.x);
        mesh.bboxMax[1] = std::max(mesh.bboxMax[1], v.y);
        mesh.bboxMax[2] = std::max(mesh.bboxMax[2], v.z);
    }

    // Shift origin to bounding-box center for numerical precision on far-from-origin solids
    const Vec3 origin{
        0.5 * (mesh.bboxMin[0] + mesh.bboxMax[0]),
        0.5 * (mesh.bboxMin[1] + mesh.bboxMax[1]),
        0.5 * (mesh.bboxMin[2] + mesh.bboxMax[2])
    };

    double areaSum = 0.0;
    double vol6 = 0.0;
    double cxSum = 0.0, cySum = 0.0, czSum = 0.0;
    double sxx = 0.0, syy = 0.0, szz = 0.0;
    double sxy = 0.0, sxz = 0.0, syz = 0.0;

    for (const auto &t : mesh.triangles) {
        const Vec3 p0 = vSub(mesh.vertices.at(t[0]), origin);
        const Vec3 p1 = vSub(mesh.vertices.at(t[1]), origin);
        const Vec3 p2 = vSub(mesh.vertices.at(t[2]), origin);
        areaSum += 0.5 * vLen(vCross(vSub(p1, p0), vSub(p2, p0)));

        const double v6 = vDot(p0, vCross(p1, p2));
        vol6 += v6;
        cxSum += v6 * (p0.x + p1.x + p2.x);
        cySum += v6 * (p0.y + p1.y + p2.y);
        czSum += v6 * (p0.z + p1.z + p2.z);

        sxx += v6 * (p0.x * p0.x + p1.x * p1.x + p2.x * p2.x + p0.x * p1.x + p1.x * p2.x + p2.x * p0.x);
        syy += v6 * (p0.y * p0.y + p1.y * p1.y + p2.y * p2.y + p0.y * p1.y + p1.y * p2.y + p2.y * p0.y);
        szz += v6 * (p0.z * p0.z + p1.z * p1.z + p2.z * p2.z + p0.z * p1.z + p1.z * p2.z + p2.z * p0.z);

        sxy += v6 * (2.0 * (p0.x * p0.y + p1.x * p1.y + p2.x * p2.y)
                     + p0.x * p1.y + p1.x * p0.y + p1.x * p2.y + p2.x * p1.y + p2.x * p0.y + p0.x * p2.y);
        sxz += v6 * (2.0 * (p0.x * p0.z + p1.x * p1.z + p2.x * p2.z)
                     + p0.x * p1.z + p1.x * p0.z + p1.x * p2.z + p2.x * p1.z + p2.x * p0.z + p0.x * p2.z);
        syz += v6 * (2.0 * (p0.y * p0.z + p1.y * p1.z + p2.y * p2.z)
                     + p0.y * p1.z + p1.y * p0.z + p1.y * p2.z + p2.y * p1.z + p2.y * p0.z + p0.y * p2.z);
    }

    mesh.surfaceAreaMm2 = areaSum;
    const double sign = (vol6 < 0.0) ? -1.0 : 1.0;
    vol6 *= sign;
    cxSum *= sign; cySum *= sign; czSum *= sign;
    sxx = (sxx * sign) / 60.0;
    syy = (syy * sign) / 60.0;
    szz = (szz * sign) / 60.0;
    sxy = (sxy * sign) / 120.0;
    sxz = (sxz * sign) / 120.0;
    syz = (syz * sign) / 120.0;

    mesh.volumeMm3 = vol6 / 6.0;
    const double density = (std::isfinite(mesh.densityKgM3) && mesh.densityKgM3 > 0.0)
        ? mesh.densityKgM3
        : (mesh.materialSpec.densityKgM3 > 0.0 ? mesh.materialSpec.densityKgM3 : 7850.0);
    mesh.densityKgM3 = density;
    const double rhoKgPerMm3 = density * 1e-9;
    mesh.massKg = mesh.volumeMm3 * rhoKgPerMm3;

    if (vol6 > 1e-9) {
        const double rx = cxSum / (4.0 * vol6);
        const double ry = cySum / (4.0 * vol6);
        const double rz = czSum / (4.0 * vol6);
        mesh.centerOfMassMm[0] = origin.x + rx;
        mesh.centerOfMassMm[1] = origin.y + ry;
        mesh.centerOfMassMm[2] = origin.z + rz;

        // Shift second moments from reference origin to center of mass
        const double v = mesh.volumeMm3;
        const double mxx = std::max(0.0, sxx - v * rx * rx);
        const double myy = std::max(0.0, syy - v * ry * ry);
        const double mzz = std::max(0.0, szz - v * rz * rz);
        const double mxy = sxy - v * rx * ry;
        const double mxz = sxz - v * rx * rz;
        const double myz = syz - v * ry * rz;

        mesh.inertiaTensorKgMm2[0] = rhoKgPerMm3 * (myy + mzz);
        mesh.inertiaTensorKgMm2[1] = rhoKgPerMm3 * (mxx + mzz);
        mesh.inertiaTensorKgMm2[2] = rhoKgPerMm3 * (mxx + myy);
        mesh.inertiaTensorKgMm2[3] = -rhoKgPerMm3 * mxy;
        mesh.inertiaTensorKgMm2[4] = -rhoKgPerMm3 * mxz;
        mesh.inertiaTensorKgMm2[5] = -rhoKgPerMm3 * myz;
        computeSymmetric3x3Eigenvalues(mesh.inertiaTensorKgMm2, mesh.principalMomentsKgMm2);
    } else {
        mesh.centerOfMassMm[0] = origin.x;
        mesh.centerOfMassMm[1] = origin.y;
        mesh.centerOfMassMm[2] = origin.z;
        for (int k = 0; k < 6; ++k) mesh.inertiaTensorKgMm2[k] = 0.0;
        for (int k = 0; k < 3; ++k) mesh.principalMomentsKgMm2[k] = 0.0;
    }
}

bool readVec2Array(const QJsonValue &val, QList<Vec2> &out)
{
    out.clear();
    if (!val.isArray()) return false;
    for (const QJsonValue &pv : val.toArray()) {
        if (!pv.isArray()) continue;
        const QJsonArray pa = pv.toArray();
        if (pa.size() < 2) continue;
        const double x = pa.at(0).toDouble(std::numeric_limits<double>::quiet_NaN());
        const double y = pa.at(1).toDouble(std::numeric_limits<double>::quiet_NaN());
        if (!std::isfinite(x) || !std::isfinite(y)) continue;
        out.append(Vec2{x, y});
    }
    return !out.isEmpty();
}

bool readVec3(const QJsonValue &val, Vec3 &out, const Vec3 &fallback)
{
    out = fallback;
    if (!val.isArray()) return false;
    const QJsonArray arr = val.toArray();
    if (arr.size() < 3) return false;
    const double x = arr.at(0).toDouble(std::numeric_limits<double>::quiet_NaN());
    const double y = arr.at(1).toDouble(std::numeric_limits<double>::quiet_NaN());
    const double z = arr.at(2).toDouble(std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    out = Vec3{x, y, z};
    return true;
}

QList<Vec3> resampleClosedLoop3d(const QList<Vec3> &loopIn, int targetCount)
{
    QList<Vec3> out;
    if (loopIn.isEmpty() || targetCount <= 0) return out;
    if (loopIn.size() == 1) {
        out.fill(loopIn.first(), targetCount);
        return out;
    }
    if (loopIn.size() == 2) {
        // Sharp edge / ridge: sample back-and-forth along segment so closed loft ring has zero NaN
        const Vec3 &a = loopIn.at(0);
        const Vec3 &b = loopIn.at(1);
        for (int i = 0; i < targetCount; ++i) {
            const double u = static_cast<double>(i) / static_cast<double>(targetCount);
            const double t = (u <= 0.5) ? (u * 2.0) : (2.0 - u * 2.0);
            out.append(Vec3{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t});
        }
        return out;
    }

    QList<double> cum;
    cum.reserve(loopIn.size() + 1);
    cum.append(0.0);
    double totalLen = 0.0;
    const int n = loopIn.size();
    for (int i = 0; i < n; ++i) {
        const Vec3 &p0 = loopIn.at(i);
        const Vec3 &p1 = loopIn.at((i + 1) % n);
        totalLen += std::sqrt(vDistSq(p0, p1));
        cum.append(totalLen);
    }
    if (totalLen < 1e-6) {
        out.fill(loopIn.first(), targetCount);
        return out;
    }

    out.reserve(targetCount);
    int seg = 0;
    for (int i = 0; i < targetCount; ++i) {
        const double target = (totalLen * static_cast<double>(i)) / static_cast<double>(targetCount);
        while (seg + 1 < n && cum.at(seg + 1) < target) {
            ++seg;
        }
        const double s0 = cum.at(seg);
        const double s1 = cum.at(seg + 1);
        const double frac = (s1 - s0 > 1e-9) ? ((target - s0) / (s1 - s0)) : 0.0;
        const Vec3 &p0 = loopIn.at(seg);
        const Vec3 &p1 = loopIn.at((seg + 1) % n);
        out.append(Vec3{
            p0.x + (p1.x - p0.x) * frac,
            p0.y + (p1.y - p0.y) * frac,
            p0.z + (p1.z - p0.z) * frac
        });
    }
    return out;
}

bool buildExtrudeRings(const QList<QList<Vec2>> &rings2d,
                       const QList<double> &offsets,
                       const QString &axis,
                       bool closedCaps,
                       AiParametric3dPartMesh &mesh,
                       QString *errOut)
{
    if (rings2d.size() < 2 || rings2d.size() != offsets.size()) {
        if (errOut) *errOut = QStringLiteral("extrude/loft requires at least 2 profile rings.");
        return false;
    }
    const int n = rings2d.first().size();
    if (n < 3) {
        if (errOut) *errOut = QStringLiteral("Profile ring must contain at least 3 vertices.");
        return false;
    }

    QList<int> ringStarts;
    ringStarts.reserve(rings2d.size());
    for (int r = 0; r < rings2d.size(); ++r) {
        if (rings2d.at(r).size() != n) {
            if (errOut) *errOut = QStringLiteral("Inconsistent ring vertex count in loft/extrude.");
            return false;
        }
        ringStarts.append(mesh.vertices.size());
        for (const Vec2 &uv : rings2d.at(r)) {
            mesh.vertices.append(mapLocalUvTo3d(uv, offsets.at(r), axis));
        }
    }

    for (int r = 0; r + 1 < rings2d.size(); ++r) {
        const int s0 = ringStarts.at(r);
        const int s1 = ringStarts.at(r + 1);
        for (int i = 0; i < n; ++i) {
            const int inext = (i + 1) % n;
            mesh.triangles.append({s0 + i, s0 + inext, s1 + inext});
            mesh.triangles.append({s0 + i, s1 + inext, s1 + i});
        }
    }

    if (closedCaps) {
        const QList<std::array<int, 3>> botTris = triangulatePolygon2d(rings2d.first());
        const int bStart = ringStarts.first();
        for (const auto &t : botTris) {
            mesh.triangles.append({bStart + t[0], bStart + t[2], bStart + t[1]});
        }
        const QList<std::array<int, 3>> topTris = triangulatePolygon2d(rings2d.last());
        const int tStart = ringStarts.last();
        for (const auto &t : topTris) {
            mesh.triangles.append({tStart + t[0], tStart + t[1], tStart + t[2]});
        }
    }
    ensureOutwardWindingIfClosed(mesh);
    return true;
}

bool buildExtrudePrimitive(const QJsonObject &partObj, AiParametric3dPartMesh &mesh, QString *errOut)
{
    QList<Vec2> rawPoly;
    if (!readVec2Array(partObj.value(QStringLiteral("profile")), rawPoly)) {
        if (errOut) *errOut = QStringLiteral("extrude requires non-empty 'profile' array of [x, y] points.");
        return false;
    }
    QList<Vec2> poly = stripClosingAndDup2d(rawPoly);
    if (poly.size() < 3) {
        if (errOut) *errOut = QStringLiteral("extrude 'profile' must contain at least 3 distinct vertices.");
        return false;
    }
    const double height = partObj.value(QStringLiteral("height")).toDouble(0.0);
    if (!std::isfinite(height) || height <= 1e-6) {
        if (errOut) *errOut = QStringLiteral("extrude 'height' must be > 0.");
        return false;
    }
    QString axis = partObj.value(QStringLiteral("axis")).toString(QStringLiteral("z")).trimmed().toLower();
    if (axis != QLatin1String("x") && axis != QLatin1String("y") && axis != QLatin1String("z")) {
        axis = QStringLiteral("z");
    }
    const bool center = partObj.value(QStringLiteral("center")).toBool(false);
    const double filletR = std::max(0.0, partObj.value(QStringLiteral("fillet_radius")).toDouble(0.0));
    const double taper = std::max(0.05, partObj.value(QStringLiteral("taper_scale")).toDouble(1.0));
    const double bevel = std::clamp(partObj.value(QStringLiteral("bevel")).toDouble(0.0), 0.0, height * 0.45);

    if (filletR > 1e-5) {
        poly = applyCornerFillet2d(poly, filletR, 4);
    }
    if (signedArea2d(poly) < 0.0) {
        std::reverse(poly.begin(), poly.end());
    }

    const Vec2 c = centroid2d(poly);
    auto scalePoly = [&](const QList<Vec2> &pIn, double s) {
        QList<Vec2> out;
        out.reserve(pIn.size());
        for (const Vec2 &p : pIn) {
            out.append(Vec2{c.x + (p.x - c.x) * s, c.y + (p.y - c.y) * s});
        }
        return out;
    };

    const double z0 = center ? (-0.5 * height) : 0.0;
    const double z1 = z0 + height;

    QList<QList<Vec2>> rings;
    QList<double> offs;
    if (bevel > 1e-5) {
        const double tBot = 1.0 + (taper - 1.0) * (bevel / height);
        const double tTop = 1.0 + (taper - 1.0) * ((height - bevel) / height);
        rings.append(offsetInset2d(poly, bevel));
        offs.append(z0);
        rings.append(scalePoly(poly, tBot));
        offs.append(z0 + bevel);
        rings.append(scalePoly(poly, tTop));
        offs.append(z1 - bevel);
        rings.append(offsetInset2d(scalePoly(poly, taper), bevel));
        offs.append(z1);
    } else {
        rings.append(poly);
        offs.append(z0);
        rings.append(scalePoly(poly, taper));
        offs.append(z1);
    }

    return buildExtrudeRings(rings, offs, axis, true, mesh, errOut);
}

bool buildBoxPrimitive(const QJsonObject &partObj, AiParametric3dPartMesh &mesh, QString *errOut)
{
    Vec3 size{0.0, 0.0, 0.0};
    if (!readVec3(partObj.value(QStringLiteral("size")), size, size) ||
        size.x <= 1e-6 || size.y <= 1e-6 || size.z <= 1e-6) {
        if (errOut) *errOut = QStringLiteral("box requires 'size': [dx, dy, dz] with positive values.");
        return false;
    }
    const bool center = partObj.value(QStringLiteral("center")).toBool(false);
    const double minDim = std::min({size.x, size.y, size.z});
    const double chamfer = std::clamp(partObj.value(QStringLiteral("chamfer")).toDouble(0.0), 0.0, minDim * 0.45);

    const double x0 = center ? (-0.5 * size.x) : 0.0;
    const double y0 = center ? (-0.5 * size.y) : 0.0;
    const double x1 = x0 + size.x;
    const double y1 = y0 + size.y;

    QJsonObject extObj;
    if (chamfer > 1e-5) {
        const QJsonArray prof{
            QJsonArray{x0 + chamfer, y0},
            QJsonArray{x1 - chamfer, y0},
            QJsonArray{x1, y0 + chamfer},
            QJsonArray{x1, y1 - chamfer},
            QJsonArray{x1 - chamfer, y1},
            QJsonArray{x0 + chamfer, y1},
            QJsonArray{x0, y1 - chamfer},
            QJsonArray{x0, y0 + chamfer}
        };
        extObj.insert(QStringLiteral("profile"), prof);
        extObj.insert(QStringLiteral("bevel"), chamfer);
    } else {
        extObj.insert(QStringLiteral("profile"), QJsonArray{
            QJsonArray{x0, y0}, QJsonArray{x1, y0}, QJsonArray{x1, y1}, QJsonArray{x0, y1}
        });
    }
    extObj.insert(QStringLiteral("height"), size.z);
    extObj.insert(QStringLiteral("axis"), QStringLiteral("z"));
    extObj.insert(QStringLiteral("center"), center);
    return buildExtrudePrimitive(extObj, mesh, errOut);
}

bool buildCylinderOrFrustum(const QJsonObject &partObj,
                            bool isConeOrFrustum,
                            AiParametric3dPartMesh &mesh,
                            QString *errOut)
{
    const double height = partObj.value(QStringLiteral("height")).toDouble(0.0);
    if (!std::isfinite(height) || height <= 1e-6) {
        if (errOut) *errOut = QStringLiteral("cylinder/cone/frustum requires 'height' > 0.");
        return false;
    }
    const int segments = std::clamp(partObj.value(QStringLiteral("segments")).toInt(32), 6, 128);
    const bool center = partObj.value(QStringLiteral("center")).toBool(false);

    double rBot = 0.0;
    double rTop = 0.0;
    if (isConeOrFrustum) {
        rBot = partObj.value(QStringLiteral("radius_bottom")).toDouble(partObj.value(QStringLiteral("radius")).toDouble(0.0));
        rTop = partObj.value(QStringLiteral("radius_top")).toDouble(0.0);
    } else {
        rBot = rTop = partObj.value(QStringLiteral("radius")).toDouble(0.0);
    }
    if (!std::isfinite(rBot) || !std::isfinite(rTop) || (rBot <= 1e-6 && rTop <= 1e-6) || rBot < 0.0 || rTop < 0.0) {
        if (errOut) *errOut = QStringLiteral("cylinder/cone/frustum requires positive radius.");
        return false;
    }

    const double z0 = center ? (-0.5 * height) : 0.0;
    const double z1 = z0 + height;
    const double bevelBot = isConeOrFrustum ? 0.0 : std::clamp(partObj.value(QStringLiteral("bevel_bottom")).toDouble(0.0), 0.0, std::min(rBot * 0.45, height * 0.45));
    const double bevelTop = isConeOrFrustum ? 0.0 : std::clamp(partObj.value(QStringLiteral("bevel_top")).toDouble(0.0), 0.0, std::min(rTop * 0.45, height * 0.45));

    // Build via revolve profile
    QJsonArray prof;
    if (rBot > 1e-6) {
        prof.append(QJsonArray{0.0, z0});
        if (bevelBot > 1e-5) {
            prof.append(QJsonArray{rBot - bevelBot, z0});
            prof.append(QJsonArray{rBot, z0 + bevelBot});
        } else {
            prof.append(QJsonArray{rBot, z0});
        }
    } else {
        prof.append(QJsonArray{0.0, z0});
    }
    if (rTop > 1e-6) {
        if (bevelTop > 1e-5) {
            prof.append(QJsonArray{rTop, z1 - bevelTop});
            prof.append(QJsonArray{rTop - bevelTop, z1});
        } else {
            prof.append(QJsonArray{rTop, z1});
        }
        prof.append(QJsonArray{0.0, z1});
    } else {
        prof.append(QJsonArray{0.0, z1});
    }

    // Inline revolve
    QList<Vec2> rz;
    readVec2Array(prof, rz);
    auto appendPoleRing = [&](double zVal) -> int {
        const int idx = mesh.vertices.size();
        mesh.vertices.append(Vec3{0.0, 0.0, zVal});
        return idx;
    };
    auto appendCircleRing = [&](double rVal, double zVal) -> int {
        const int start = mesh.vertices.size();
        for (int s = 0; s < segments; ++s) {
            const double ang = (2.0 * kPi * s) / segments;
            mesh.vertices.append(Vec3{rVal * std::cos(ang), rVal * std::sin(ang), zVal});
        }
        return start;
    };

    QList<int> starts;
    QList<bool> isPole;
    for (const Vec2 &pt : rz) {
        if (pt.x <= 1e-6) {
            starts.append(appendPoleRing(pt.y));
            isPole.append(true);
        } else {
            starts.append(appendCircleRing(pt.x, pt.y));
            isPole.append(false);
        }
    }
    for (int i = 0; i + 1 < rz.size(); ++i) {
        const bool p0 = isPole.at(i);
        const bool p1 = isPole.at(i + 1);
        const int s0 = starts.at(i);
        const int s1 = starts.at(i + 1);
        if (p0 && p1) continue;
        if (p0) {
            for (int s = 0; s < segments; ++s) {
                const int sn = (s + 1) % segments;
                mesh.triangles.append({s0, s1 + sn, s1 + s});
            }
        } else if (p1) {
            for (int s = 0; s < segments; ++s) {
                const int sn = (s + 1) % segments;
                mesh.triangles.append({s0 + s, s0 + sn, s1});
            }
        } else {
            for (int s = 0; s < segments; ++s) {
                const int sn = (s + 1) % segments;
                mesh.triangles.append({s0 + s, s0 + sn, s1 + sn});
                mesh.triangles.append({s0 + s, s1 + sn, s1 + s});
            }
        }
    }
    ensureOutwardWindingIfClosed(mesh);
    return !mesh.triangles.isEmpty();
}

bool buildSpherePrimitive(const QJsonObject &partObj, AiParametric3dPartMesh &mesh, QString *errOut)
{
    const double radius = partObj.value(QStringLiteral("radius")).toDouble(0.0);
    if (!std::isfinite(radius) || radius <= 1e-6) {
        if (errOut) *errOut = QStringLiteral("sphere requires 'radius' > 0.");
        return false;
    }
    const int segments = std::clamp(partObj.value(QStringLiteral("segments")).toInt(24), 8, 128);
    const int rings = std::clamp(partObj.value(QStringLiteral("rings")).toInt(16), 6, 64);

    const int southPole = mesh.vertices.size();
    mesh.vertices.append(Vec3{0.0, 0.0, -radius});
    QList<int> ringStarts;
    for (int r = 1; r < rings; ++r) {
        const double phi = -0.5 * kPi + (kPi * r) / rings;
        const double cosP = std::cos(phi);
        const double z = radius * std::sin(phi);
        const int st = mesh.vertices.size();
        ringStarts.append(st);
        for (int s = 0; s < segments; ++s) {
            const double th = (2.0 * kPi * s) / segments;
            mesh.vertices.append(Vec3{radius * cosP * std::cos(th), radius * cosP * std::sin(th), z});
        }
    }
    const int northPole = mesh.vertices.size();
    mesh.vertices.append(Vec3{0.0, 0.0, radius});

    const int firstRing = ringStarts.first();
    for (int s = 0; s < segments; ++s) {
        const int sn = (s + 1) % segments;
        mesh.triangles.append({southPole, firstRing + sn, firstRing + s});
    }
    for (int r = 0; r + 1 < ringStarts.size(); ++r) {
        const int s0 = ringStarts.at(r);
        const int s1 = ringStarts.at(r + 1);
        for (int s = 0; s < segments; ++s) {
            const int sn = (s + 1) % segments;
            mesh.triangles.append({s0 + s, s0 + sn, s1 + sn});
            mesh.triangles.append({s0 + s, s1 + sn, s1 + s});
        }
    }
    const int lastRing = ringStarts.last();
    for (int s = 0; s < segments; ++s) {
        const int sn = (s + 1) % segments;
        mesh.triangles.append({lastRing + s, lastRing + sn, northPole});
    }
    ensureOutwardWindingIfClosed(mesh);
    return true;
}

bool buildRevolvePrimitive(const QJsonObject &partObj, AiParametric3dPartMesh &mesh, QString *errOut)
{
    QList<Vec2> prof;
    if (!readVec2Array(partObj.value(QStringLiteral("profile")), prof) || prof.size() < 2) {
        if (errOut) *errOut = QStringLiteral("revolve requires 'profile' with at least 2 [r, z] points.");
        return false;
    }
    for (Vec2 &p : prof) {
        p.x = std::max(0.0, p.x);
    }
    const double angleDeg = std::clamp(partObj.value(QStringLiteral("angle_deg")).toDouble(360.0), 5.0, 360.0);
    const int segments = std::clamp(partObj.value(QStringLiteral("segments")).toInt(32), 6, 128);
    const bool closedCaps = partObj.value(QStringLiteral("closed_caps")).toBool(true);
    const bool fullCircle = (angleDeg >= 359.99);
    const double angleRad = angleDeg * (kPi / 180.0);

    const int cols = fullCircle ? segments : (segments + 1);
    QList<int> rowStarts;
    QList<bool> rowIsPole;
    rowStarts.reserve(prof.size());
    rowIsPole.reserve(prof.size());

    for (const Vec2 &rz : prof) {
        if (rz.x <= 1e-6) {
            rowStarts.append(mesh.vertices.size());
            mesh.vertices.append(Vec3{0.0, 0.0, rz.y});
            rowIsPole.append(true);
        } else {
            rowStarts.append(mesh.vertices.size());
            for (int c = 0; c < cols; ++c) {
                const double th = fullCircle ? ((2.0 * kPi * c) / segments) : ((angleRad * c) / segments);
                mesh.vertices.append(Vec3{rz.x * std::cos(th), rz.x * std::sin(th), rz.y});
            }
            rowIsPole.append(false);
        }
    }

    for (int i = 0; i + 1 < prof.size(); ++i) {
        const bool p0 = rowIsPole.at(i);
        const bool p1 = rowIsPole.at(i + 1);
        const int s0 = rowStarts.at(i);
        const int s1 = rowStarts.at(i + 1);
        if (p0 && p1) continue;
        for (int c = 0; c < segments; ++c) {
            const int cn = fullCircle ? ((c + 1) % segments) : (c + 1);
            if (p0) {
                mesh.triangles.append({s0, s1 + cn, s1 + c});
            } else if (p1) {
                mesh.triangles.append({s0 + c, s0 + cn, s1});
            } else {
                mesh.triangles.append({s0 + c, s0 + cn, s1 + cn});
                mesh.triangles.append({s0 + c, s1 + cn, s1 + c});
            }
        }
    }

    // Cap ends for partial revolve if profile defines an area
    if (!fullCircle && closedCaps && prof.size() >= 3) {
        const QList<std::array<int, 3>> capTris = triangulatePolygon2d(prof);
        for (const auto &t : capTris) {
            const int a0 = rowStarts.at(t[0]);
            const int b0 = rowStarts.at(t[1]);
            const int c0 = rowStarts.at(t[2]);
            mesh.triangles.append({a0, c0, b0});

            const int a1 = rowIsPole.at(t[0]) ? rowStarts.at(t[0]) : (rowStarts.at(t[0]) + segments);
            const int b1 = rowIsPole.at(t[1]) ? rowStarts.at(t[1]) : (rowStarts.at(t[1]) + segments);
            const int c1 = rowIsPole.at(t[2]) ? rowStarts.at(t[2]) : (rowStarts.at(t[2]) + segments);
            mesh.triangles.append({a1, b1, c1});
        }
    }

    ensureOutwardWindingIfClosed(mesh);
    return !mesh.triangles.isEmpty();
}

bool buildLoftPrimitive(const QJsonObject &partObj, AiParametric3dPartMesh &mesh, QString *errOut)
{
    const QJsonArray sectionsArr = partObj.value(QStringLiteral("sections")).toArray();
    if (sectionsArr.size() < 2) {
        if (errOut) *errOut = QStringLiteral("loft requires 'sections' array with at least 2 stations.");
        return false;
    }
    QString axis = partObj.value(QStringLiteral("axis")).toString(QStringLiteral("z")).trimmed().toLower();
    if (axis != QLatin1String("x") && axis != QLatin1String("y") && axis != QLatin1String("z")) {
        axis = QStringLiteral("z");
    }
    const bool closedCaps = partObj.value(QStringLiteral("closed_caps")).toBool(true);

    struct Station
    {
        QList<Vec3> pts3d;
        QList<Vec2> pts2d; // populated when defined in 2D plane + offset
        bool has2d = false;
        double offset = 0.0;
        bool isDegenerate = false; // 1 or 2 points (apex or sharp edge)
    };

    QList<Station> stations;
    int maxPts = 0;
    for (const QJsonValue &sv : sectionsArr) {
        Station st;
        if (sv.isObject()) {
            const QJsonObject so = sv.toObject();
            double off = 0.0;
            if (so.contains(QStringLiteral("offset"))) off = so.value(QStringLiteral("offset")).toDouble(0.0);
            else if (so.contains(axis)) off = so.value(axis).toDouble(0.0);
            else if (so.contains(QStringLiteral("z"))) off = so.value(QStringLiteral("z")).toDouble(0.0);
            else if (so.contains(QStringLiteral("x"))) off = so.value(QStringLiteral("x")).toDouble(0.0);
            else if (so.contains(QStringLiteral("y"))) off = so.value(QStringLiteral("y")).toDouble(0.0);
            st.offset = off;

            QList<Vec2> p2;
            if (!readVec2Array(so.value(QStringLiteral("profile")), p2)) {
                if (errOut) *errOut = QStringLiteral("loft station object must contain 'profile' array.");
                return false;
            }
            p2 = stripClosingAndDup2d(p2);
            if (p2.isEmpty()) {
                if (errOut) *errOut = QStringLiteral("loft station 'profile' cannot be empty.");
                return false;
            }
            if (p2.size() <= 2) {
                st.isDegenerate = true;
            } else if (signedArea2d(p2) < 0.0) {
                std::reverse(p2.begin(), p2.end());
            }
            st.pts2d = p2;
            st.has2d = true;
            for (const Vec2 &uv : p2) {
                st.pts3d.append(mapLocalUvTo3d(uv, off, axis));
            }
        } else if (sv.isArray()) {
            for (const QJsonValue &pv : sv.toArray()) {
                Vec3 p3;
                if (readVec3(pv, p3, Vec3{})) {
                    st.pts3d.append(p3);
                }
            }
            if (st.pts3d.isEmpty()) {
                if (errOut) *errOut = QStringLiteral("loft 3D station array must contain [x, y, z] points.");
                return false;
            }
            st.isDegenerate = (st.pts3d.size() <= 2);
        } else {
            if (errOut) *errOut = QStringLiteral("Each loft station must be an object {offset, profile} or array of [x,y,z].");
            return false;
        }
        maxPts = std::max(maxPts, static_cast<int>(st.pts3d.size()));
        stations.append(st);
    }

    int targetN = partObj.value(QStringLiteral("samples")).toInt(0);
    if (targetN <= 0) {
        targetN = std::clamp(std::max(maxPts, 24), 4, 128);
    } else {
        targetN = std::clamp(targetN, 4, 128);
    }

    QList<QList<Vec3>> resampled;
    resampled.reserve(stations.size());
    for (int i = 0; i < stations.size(); ++i) {
        QList<Vec3> ring = resampleClosedLoop3d(stations.at(i).pts3d, targetN);
        // Align starting index with previous ring to minimize twist
        if (i > 0 && !stations.at(i).isDegenerate) {
            const QList<Vec3> &prev = resampled.last();
            int bestShift = 0;
            double bestCost = std::numeric_limits<double>::max();
            for (int shift = 0; shift < targetN; ++shift) {
                double cost = 0.0;
                for (int k = 0; k < targetN; ++k) {
                    cost += vDistSq(prev.at(k), ring.at((k + shift) % targetN));
                }
                if (cost < bestCost) {
                    bestCost = cost;
                    bestShift = shift;
                }
            }
            if (bestShift > 0) {
                QList<Vec3> shifted;
                shifted.reserve(targetN);
                for (int k = 0; k < targetN; ++k) {
                    shifted.append(ring.at((k + bestShift) % targetN));
                }
                ring = shifted;
            }
        }
        resampled.append(ring);
    }

    QList<int> ringStarts;
    ringStarts.reserve(resampled.size());
    for (const QList<Vec3> &ring : resampled) {
        ringStarts.append(mesh.vertices.size());
        for (const Vec3 &p : ring) {
            mesh.vertices.append(p);
        }
    }

    for (int r = 0; r + 1 < resampled.size(); ++r) {
        const int s0 = ringStarts.at(r);
        const int s1 = ringStarts.at(r + 1);
        for (int i = 0; i < targetN; ++i) {
            const int inext = (i + 1) % targetN;
            mesh.triangles.append({s0 + i, s0 + inext, s1 + inext});
            mesh.triangles.append({s0 + i, s1 + inext, s1 + i});
        }
    }

    auto capRingFromCentroid = [&](int ringIdx, bool flip) {
        if (stations.at(ringIdx).isDegenerate) return;
        const int start = ringStarts.at(ringIdx);
        Vec3 c{0.0, 0.0, 0.0};
        for (int i = 0; i < targetN; ++i) {
            const Vec3 &p = resampled.at(ringIdx).at(i);
            c.x += p.x; c.y += p.y; c.z += p.z;
        }
        c.x /= targetN; c.y /= targetN; c.z /= targetN;
        const int cIdx = mesh.vertices.size();
        mesh.vertices.append(c);
        for (int i = 0; i < targetN; ++i) {
            const int inext = (i + 1) % targetN;
            if (flip) {
                mesh.triangles.append({cIdx, start + inext, start + i});
            } else {
                mesh.triangles.append({cIdx, start + i, start + inext});
            }
        }
    };

    if (closedCaps) {
        // Use exact ear-clipping when station is 2D & non-degenerate; centroid fan fallback for general 3D stations
        if (!stations.first().isDegenerate) {
            if (stations.first().has2d) {
                QList<Vec2> p2;
                for (const Vec3 &p : resampled.first()) {
                    if (axis == QLatin1String("x")) p2.append({p.y, p.z});
                    else if (axis == QLatin1String("y")) p2.append({p.x, p.z});
                    else p2.append({p.x, p.y});
                }
                const int bStart = ringStarts.first();
                for (const auto &t : triangulatePolygon2d(p2)) {
                    mesh.triangles.append({bStart + t[0], bStart + t[2], bStart + t[1]});
                }
            } else {
                capRingFromCentroid(0, true);
            }
        }
        if (!stations.last().isDegenerate) {
            if (stations.last().has2d) {
                QList<Vec2> p2;
                for (const Vec3 &p : resampled.last()) {
                    if (axis == QLatin1String("x")) p2.append({p.y, p.z});
                    else if (axis == QLatin1String("y")) p2.append({p.x, p.z});
                    else p2.append({p.x, p.y});
                }
                const int tStart = ringStarts.last();
                for (const auto &t : triangulatePolygon2d(p2)) {
                    mesh.triangles.append({tStart + t[0], tStart + t[1], tStart + t[2]});
                }
            } else {
                capRingFromCentroid(stations.size() - 1, false);
            }
        }
    }

    // Remove zero-area triangles (e.g. from degenerate apex/edge rings)
    QList<std::array<int, 3>> cleanTris;
    cleanTris.reserve(mesh.triangles.size());
    for (const auto &t : mesh.triangles) {
        const Vec3 &a = mesh.vertices.at(t[0]);
        const Vec3 &b = mesh.vertices.at(t[1]);
        const Vec3 &c = mesh.vertices.at(t[2]);
        if (0.5 * vLen(vCross(vSub(b, a), vSub(c, a))) > 1e-9) {
            cleanTris.append(t);
        }
    }
    mesh.triangles = cleanTris;
    ensureOutwardWindingIfClosed(mesh);
    return !mesh.triangles.isEmpty();
}

bool buildMeshPrimitive(const QJsonObject &partObj, AiParametric3dPartMesh &mesh, QString *errOut)
{
    const QJsonArray vertsArr = partObj.value(QStringLiteral("vertices")).toArray();
    const QJsonArray trisArr = partObj.value(QStringLiteral("triangles")).toArray();
    if (vertsArr.size() < 3 || trisArr.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("mesh requires 'vertices' (>=3) and non-empty 'triangles'.");
        return false;
    }
    for (const QJsonValue &vv : vertsArr) {
        Vec3 p;
        if (!readVec3(vv, p, Vec3{})) {
            if (errOut) *errOut = QStringLiteral("mesh contains invalid or non-finite vertex coordinate.");
            return false;
        }
        mesh.vertices.append(p);
    }
    for (const QJsonValue &tv : trisArr) {
        const QJsonArray ta = tv.toArray();
        if (ta.size() < 3) continue;
        const int i0 = ta.at(0).toInt(-1);
        const int i1 = ta.at(1).toInt(-1);
        const int i2 = ta.at(2).toInt(-1);
        if (i0 < 0 || i1 < 0 || i2 < 0 ||
            i0 >= mesh.vertices.size() || i1 >= mesh.vertices.size() || i2 >= mesh.vertices.size()) {
            if (errOut) *errOut = QStringLiteral("mesh triangle index out of bounds.");
            return false;
        }
        mesh.triangles.append({i0, i1, i2});
    }
    return !mesh.triangles.isEmpty();
}

void applyPartTransforms(const QJsonObject &partObj, AiParametric3dPartMesh &mesh)
{
    Vec3 scale{1.0, 1.0, 1.0};
    readVec3(partObj.value(QStringLiteral("scale")), scale, scale);
    const QString mirror = partObj.value(QStringLiteral("mirror")).toString().trimmed().toLower();
    Vec3 rotDeg{0.0, 0.0, 0.0};
    readVec3(partObj.value(QStringLiteral("rotate_deg")), rotDeg, rotDeg);
    Vec3 trans{0.0, 0.0, 0.0};
    readVec3(partObj.value(QStringLiteral("translate")), trans, trans);

    double mx = 1.0, my = 1.0, mz = 1.0;
    if (mirror.contains(QLatin1Char('x'))) mx = -1.0;
    if (mirror.contains(QLatin1Char('y'))) my = -1.0;
    if (mirror.contains(QLatin1Char('z'))) mz = -1.0;

    const double sx = scale.x * mx;
    const double sy = scale.y * my;
    const double sz = scale.z * mz;
    const double detSign = sx * sy * sz;

    const double rx = rotDeg.x * (kPi / 180.0);
    const double ry = rotDeg.y * (kPi / 180.0);
    const double rz = rotDeg.z * (kPi / 180.0);
    const double cx = std::cos(rx), sxr = std::sin(rx);
    const double cy = std::cos(ry), syr = std::sin(ry);
    const double cz = std::cos(rz), szr = std::sin(rz);

    for (Vec3 &p : mesh.vertices) {
        double x = p.x * sx;
        double y = p.y * sy;
        double z = p.z * sz;
        // Rx
        if (std::abs(rotDeg.x) > 1e-9) {
            const double y1 = y * cx - z * sxr;
            const double z1 = y * sxr + z * cx;
            y = y1; z = z1;
        }
        // Ry
        if (std::abs(rotDeg.y) > 1e-9) {
            const double x1 = x * cy + z * syr;
            const double z1 = -x * syr + z * cy;
            x = x1; z = z1;
        }
        // Rz
        if (std::abs(rotDeg.z) > 1e-9) {
            const double x1 = x * cz - y * szr;
            const double y1 = x * szr + y * cz;
            x = x1; y = y1;
        }
        p.x = x + trans.x;
        p.y = y + trans.y;
        p.z = z + trans.z;
    }

    if (detSign < 0.0) {
        for (auto &t : mesh.triangles) {
            std::swap(t[1], t[2]);
        }
    }
}

QString makeIfcGlobalId()
{
    static const char kAlpha[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_$";
    const QByteArray bytes = QUuid::createUuid().toRfc4122(); // 16 bytes
    QString out;
    out.reserve(22);
    unsigned int acc = 0;
    int bits = 0;
    for (unsigned char b : bytes) {
        acc = (acc << 8) | b;
        bits += 8;
        while (bits >= 6 && out.size() < 22) {
            bits -= 6;
            out.append(QLatin1Char(kAlpha[(acc >> bits) & 0x3F]));
        }
    }
    if (out.size() < 22) {
        out.append(QLatin1Char(kAlpha[(acc << (6 - bits)) & 0x3F]));
    }
    return out;
}

QString stepEsc(const QString &s)
{
    QString clean = s;
    clean.replace(QLatin1Char('\''), QStringLiteral("''"));
    clean.replace(QLatin1Char('\n'), QLatin1Char(' '));
    clean.replace(QLatin1Char('\r'), QLatin1Char(' '));
    return clean;
}

QString fmtStepReal(double v)
{
    if (!std::isfinite(v)) return QStringLiteral("0.");
    if (std::abs(v) < 1e-9) return QStringLiteral("0.");
    QString s = QString::number(v, 'f', 4);
    while (s.endsWith(QLatin1Char('0')) && s.contains(QLatin1Char('.'))) {
        s.chop(1);
    }
    return s;
}

QColor parsePartColor(const QString &hex)
{
    const QString t = hex.trimmed();
    if (!t.isEmpty()) {
        QColor c(t);
        if (c.isValid()) return c;
    }
    return QColor(QStringLiteral("#8A96A3"));
}

// ---------------------------------------------------------------------------
// Pure C++20 BSP-tree CSG Boolean Engine (watertight two-manifold solids)
// ---------------------------------------------------------------------------

constexpr double kCsgEps = 1e-5;
constexpr double kCsgWeldScale = 10000.0; // 1e-4 mm quantization grid
constexpr int kMaxBspDepth = 160;
constexpr int kMaxBspPolygons = 60000;

Vec3 vAdd(const Vec3 &a, const Vec3 &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 vScale(const Vec3 &a, double s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 vNeg(const Vec3 &a) { return {-a.x, -a.y, -a.z}; }
Vec3 vLerp(const Vec3 &a, const Vec3 &b, double t)
{
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}
Vec3 vNormalize(const Vec3 &a, bool *ok = nullptr)
{
    const double len = vLen(a);
    if (!std::isfinite(len) || len <= 1e-12) {
        if (ok) *ok = false;
        return {0.0, 0.0, 1.0};
    }
    if (ok) *ok = true;
    return {a.x / len, a.y / len, a.z / len};
}

struct QuantKey
{
    qint64 x = 0;
    qint64 y = 0;
    qint64 z = 0;
    bool operator==(const QuantKey &o) const { return x == o.x && y == o.y && z == o.z; }
};

inline uint qHash(const QuantKey &k, uint seed = 0) noexcept
{
    uint h = seed;
    h ^= ::qHash(k.x, seed + 0x9e3779b9u);
    h ^= ::qHash(k.y, seed + 0x85ebca6bu) + (h << 6) + (h >> 2);
    h ^= ::qHash(k.z, seed + 0xc2b2ae35u) + (h << 6) + (h >> 2);
    return h;
}

inline QuantKey quantizeVec3(const Vec3 &v, double scale = kCsgWeldScale)
{
    return {static_cast<qint64>(std::llround(v.x * scale)),
            static_cast<qint64>(std::llround(v.y * scale)),
            static_cast<qint64>(std::llround(v.z * scale))};
}

void weldAndCleanMesh(AiParametric3dPartMesh &mesh, double scale = kCsgWeldScale)
{
    QList<Vec3> newVerts;
    newVerts.reserve(mesh.vertices.size());
    QHash<QuantKey, int> vertMap;
    vertMap.reserve(mesh.vertices.size());
    QList<int> remap(mesh.vertices.size(), -1);

    for (int i = 0; i < mesh.vertices.size(); ++i) {
        const Vec3 &v = mesh.vertices.at(i);
        if (!isFiniteVec3(v)) continue;
        const QuantKey k = quantizeVec3(v, scale);
        auto it = vertMap.constFind(k);
        if (it != vertMap.constEnd()) {
            remap[i] = it.value();
        } else {
            const int idx = newVerts.size();
            newVerts.append(v);
            vertMap.insert(k, idx);
            remap[i] = idx;
        }
    }

    QList<std::array<int, 3>> newTris;
    newTris.reserve(mesh.triangles.size());
    for (const auto &t : mesh.triangles) {
        if (t[0] < 0 || t[1] < 0 || t[2] < 0 ||
            t[0] >= remap.size() || t[1] >= remap.size() || t[2] >= remap.size()) {
            continue;
        }
        const int a = remap[t[0]];
        const int b = remap[t[1]];
        const int c = remap[t[2]];
        if (a < 0 || b < 0 || c < 0 || a == b || b == c || c == a) continue;
        const Vec3 cross = vCross(vSub(newVerts.at(b), newVerts.at(a)),
                                  vSub(newVerts.at(c), newVerts.at(a)));
        if (vLen(cross) <= 1e-10) continue;
        newTris.append({a, b, c});
    }

    mesh.vertices = std::move(newVerts);
    mesh.triangles = std::move(newTris);
}

void weldTJunctions(AiParametric3dPartMesh &mesh, double tol = 1e-3, int maxPasses = 4)
{
    if (mesh.vertices.isEmpty() || mesh.triangles.isEmpty()) return;
    if (mesh.triangles.size() > 8000) return;

    const double tolSq = tol * tol;
    for (int pass = 0; pass < maxPasses; ++pass) {
        bool anySplit = false;
        // Collect boundary/unmatched directed edges first for fast targeted splitting
        QHash<quint64, int> edgeCounts;
        auto edgeKey = [](int a, int b) -> quint64 {
            return (static_cast<quint64>(static_cast<quint32>(a)) << 32) |
                   static_cast<quint32>(b);
        };
        for (const auto &t : mesh.triangles) {
            edgeCounts[edgeKey(t[0], t[1])] += 1;
            edgeCounts[edgeKey(t[1], t[2])] += 1;
            edgeCounts[edgeKey(t[2], t[0])] += 1;
        }

        // Vertices incident to unmatched edges are the only possible T-junction apexes
        QSet<int> candidateVerts;
        for (auto it = edgeCounts.constBegin(); it != edgeCounts.constEnd(); ++it) {
            const int a = static_cast<int>(it.key() >> 32);
            const int b = static_cast<int>(it.key() & 0xffffffffu);
            if (it.value() != 1 || edgeCounts.value(edgeKey(b, a), 0) != 1) {
                candidateVerts.insert(a);
                candidateVerts.insert(b);
            }
        }
        if (candidateVerts.isEmpty()) break;

        QList<int> candList = candidateVerts.values();
        QList<std::array<int, 3>> nextTris;
        nextTris.reserve(mesh.triangles.size() + 32);

        for (const auto &t : mesh.triangles) {
            bool split = false;
            for (int e = 0; e < 3; ++e) {
                const int ia = t[e];
                const int ib = t[(e + 1) % 3];
                const int ic = t[(e + 2) % 3];
                if (edgeCounts.value(edgeKey(ia, ib), 0) == 1 &&
                    edgeCounts.value(edgeKey(ib, ia), 0) == 1) {
                    continue;
                }
                const Vec3 &pa = mesh.vertices.at(ia);
                const Vec3 &pb = mesh.vertices.at(ib);
                const Vec3 ab = vSub(pb, pa);
                const double abLenSq = vDot(ab, ab);
                if (abLenSq <= tolSq) continue;

                const double minX = std::min(pa.x, pb.x) - tol;
                const double maxX = std::max(pa.x, pb.x) + tol;
                const double minY = std::min(pa.y, pb.y) - tol;
                const double maxY = std::max(pa.y, pb.y) + tol;
                const double minZ = std::min(pa.z, pb.z) - tol;
                const double maxZ = std::max(pa.z, pb.z) + tol;

                int bestV = -1;
                double bestT = 0.5;
                double bestDistSq = tolSq;
                for (int iv : candList) {
                    if (iv == ia || iv == ib || iv == ic) continue;
                    const Vec3 &pv = mesh.vertices.at(iv);
                    if (pv.x < minX || pv.x > maxX ||
                        pv.y < minY || pv.y > maxY ||
                        pv.z < minZ || pv.z > maxZ) {
                        continue;
                    }
                    const double param = vDot(vSub(pv, pa), ab) / abLenSq;
                    if (param <= 1e-4 || param >= 1.0 - 1e-4) continue;
                    const Vec3 proj = vAdd(pa, vScale(ab, param));
                    const double dSq = vDistSq(pv, proj);
                    if (dSq < bestDistSq) {
                        bestDistSq = dSq;
                        bestV = iv;
                        bestT = param;
                    }
                }
                if (bestV >= 0) {
                    Q_UNUSED(bestT);
                    nextTris.append({ia, bestV, ic});
                    nextTris.append({bestV, ib, ic});
                    split = true;
                    anySplit = true;
                    break;
                }
            }
            if (!split) nextTris.append(t);
        }
        mesh.triangles = std::move(nextTris);
        if (!anySplit) break;
    }
    weldAndCleanMesh(mesh, kCsgWeldScale);
}

struct CsgPlane
{
    Vec3 normal{0.0, 0.0, 1.0};
    double w = 0.0;
    bool valid = false;

    static CsgPlane fromPoints(const Vec3 &a, const Vec3 &b, const Vec3 &c)
    {
        CsgPlane p;
        const Vec3 raw = vCross(vSub(b, a), vSub(c, a));
        p.normal = vNormalize(raw, &p.valid);
        if (p.valid) {
            p.w = vDot(p.normal, a);
        }
        return p;
    }

    void flip()
    {
        normal = vNeg(normal);
        w = -w;
    }
};

struct CsgPoly
{
    QList<Vec3> verts;
    CsgPlane plane;

    void flip()
    {
        std::reverse(verts.begin(), verts.end());
        plane.flip();
    }
};

void splitPolygonByPlane(const CsgPlane &plane,
                         const CsgPoly &poly,
                         QList<CsgPoly> &coplanarFront,
                         QList<CsgPoly> &coplanarBack,
                         QList<CsgPoly> &front,
                         QList<CsgPoly> &back)
{
    constexpr int COPLANAR = 0;
    constexpr int FRONT = 1;
    constexpr int BACK = 2;
    constexpr int SPANNING = 3;

    int polyType = 0;
    QList<int> types;
    types.reserve(poly.verts.size());
    for (const Vec3 &v : poly.verts) {
        const double t = vDot(plane.normal, v) - plane.w;
        const int type = (t < -kCsgEps) ? BACK : (t > kCsgEps ? FRONT : COPLANAR);
        polyType |= type;
        types.append(type);
    }

    switch (polyType) {
    case COPLANAR:
        if (vDot(plane.normal, poly.plane.normal) > 0.0) coplanarFront.append(poly);
        else coplanarBack.append(poly);
        break;
    case FRONT:
        front.append(poly);
        break;
    case BACK:
        back.append(poly);
        break;
    case SPANNING: {
        QList<Vec3> f;
        QList<Vec3> b;
        const int n = poly.verts.size();
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            const int ti = types.at(i);
            const int tj = types.at(j);
            const Vec3 &vi = poly.verts.at(i);
            const Vec3 &vj = poly.verts.at(j);
            if (ti != BACK) f.append(vi);
            if (ti != FRONT) b.append(vi);
            if ((ti | tj) == SPANNING) {
                const double denom = vDot(plane.normal, vSub(vj, vi));
                if (std::abs(denom) > 1e-14) {
                    const double t = std::clamp((plane.w - vDot(plane.normal, vi)) / denom, 0.0, 1.0);
                    const Vec3 inter = vLerp(vi, vj, t);
                    f.append(inter);
                    b.append(inter);
                }
            }
        }
        auto compactPoly = [&](QList<Vec3> &pts, QList<CsgPoly> &dest) {
            QList<Vec3> clean;
            clean.reserve(pts.size());
            for (const Vec3 &pt : pts) {
                if (clean.isEmpty() || vDistSq(clean.last(), pt) > 1e-10) {
                    clean.append(pt);
                }
            }
            while (clean.size() >= 2 && vDistSq(clean.first(), clean.last()) <= 1e-10) {
                clean.removeLast();
            }
            if (clean.size() >= 3) {
                dest.append(CsgPoly{std::move(clean), poly.plane});
            }
        };
        compactPoly(f, front);
        compactPoly(b, back);
        break;
    }
    }
}

struct CsgNode
{
    CsgPlane plane;
    bool hasPlane = false;
    std::unique_ptr<CsgNode> front;
    std::unique_ptr<CsgNode> back;
    QList<CsgPoly> polygons;

    void invert()
    {
        for (CsgPoly &p : polygons) p.flip();
        if (hasPlane) plane.flip();
        if (front) front->invert();
        if (back) back->invert();
        std::swap(front, back);
    }

    QList<CsgPoly> clipPolygons(const QList<CsgPoly> &polysIn, int *polyBudget = nullptr) const
    {
        if (!hasPlane) return polysIn;
        QList<CsgPoly> f;
        QList<CsgPoly> b;
        for (const CsgPoly &p : polysIn) {
            splitPolygonByPlane(plane, p, f, b, f, b);
            if (polyBudget && (f.size() + b.size()) > *polyBudget) break;
        }
        if (front) f = front->clipPolygons(f, polyBudget);
        if (back) b = back->clipPolygons(b, polyBudget);
        else b.clear();
        f.append(b);
        return f;
    }

    void clipTo(const CsgNode &bsp)
    {
        int budget = kMaxBspPolygons;
        polygons = bsp.clipPolygons(polygons, &budget);
        if (front) front->clipTo(bsp);
        if (back) back->clipTo(bsp);
    }

    void allPolygons(QList<CsgPoly> &out) const
    {
        out.append(polygons);
        if (front) front->allPolygons(out);
        if (back) back->allPolygons(out);
    }

    void build(const QList<CsgPoly> &polysIn, int depth = 0)
    {
        if (polysIn.isEmpty()) return;
        if (depth >= kMaxBspDepth) {
            polygons.append(polysIn);
            return;
        }
        if (!hasPlane) {
            // Choose middle polygon to keep BSP depth balanced on radial primitives
            const int pivotIdx = polysIn.size() / 2;
            const CsgPoly &piv = polysIn.at(pivotIdx);
            if (!piv.plane.valid) return;
            plane = piv.plane;
            hasPlane = true;
        }
        QList<CsgPoly> f;
        QList<CsgPoly> b;
        for (const CsgPoly &p : polysIn) {
            splitPolygonByPlane(plane, p, polygons, polygons, f, b);
        }
        if (!f.isEmpty()) {
            if (!front) front = std::make_unique<CsgNode>();
            front->build(f, depth + 1);
        }
        if (!b.isEmpty()) {
            if (!back) back = std::make_unique<CsgNode>();
            back->build(b, depth + 1);
        }
    }
};

QList<CsgPoly> meshToCsgPolys(const AiParametric3dPartMesh &mesh)
{
    QList<CsgPoly> out;
    out.reserve(mesh.triangles.size());
    for (const auto &t : mesh.triangles) {
        if (t[0] < 0 || t[1] < 0 || t[2] < 0 ||
            t[0] >= mesh.vertices.size() || t[1] >= mesh.vertices.size() || t[2] >= mesh.vertices.size()) {
            continue;
        }
        const Vec3 &a = mesh.vertices.at(t[0]);
        const Vec3 &b = mesh.vertices.at(t[1]);
        const Vec3 &c = mesh.vertices.at(t[2]);
        const CsgPlane pl = CsgPlane::fromPoints(a, b, c);
        if (!pl.valid) continue;
        out.append(CsgPoly{{a, b, c}, pl});
    }
    return out;
}

AiParametric3dPartMesh csgPolysToMesh(const QList<CsgPoly> &polys,
                                      const AiParametric3dPartMesh &metaTemplate)
{
    AiParametric3dPartMesh out;
    out.name = metaTemplate.name;
    out.material = metaTemplate.material;
    out.colorHex = metaTemplate.colorHex;
    out.ifcClass = metaTemplate.ifcClass;
    for (const CsgPoly &p : polys) {
        if (p.verts.size() < 3) continue;
        const int base = out.vertices.size();
        for (const Vec3 &v : p.verts) out.vertices.append(v);
        for (int i = 2; i < p.verts.size(); ++i) {
            out.triangles.append({base, base + i - 1, base + i});
        }
    }
    weldAndCleanMesh(out, kCsgWeldScale);
    weldTJunctions(out, 1e-3, 8);
    return out;
}

bool bboxesOverlap(const AiParametric3dPartMesh &a, const AiParametric3dPartMesh &b, double margin = 1e-3)
{
    for (int k = 0; k < 3; ++k) {
        if (a.bboxMax[k] + margin < b.bboxMin[k] || b.bboxMax[k] + margin < a.bboxMin[k]) {
            return false;
        }
    }
    return true;
}

void appendMesh(AiParametric3dPartMesh &dst, const AiParametric3dPartMesh &src)
{
    const int offset = dst.vertices.size();
    dst.vertices.append(src.vertices);
    for (const auto &t : src.triangles) {
        dst.triangles.append({t[0] + offset, t[1] + offset, t[2] + offset});
    }
}

void buildOrthoBasis(const Vec3 &dirRaw, Vec3 &uOut, Vec3 &vOut, Vec3 &wOut)
{
    bool ok = false;
    wOut = vNormalize(dirRaw, &ok);
    if (!ok) wOut = {0.0, 0.0, 1.0};
    const Vec3 ref = (std::abs(wOut.z) < 0.9) ? Vec3{0.0, 0.0, 1.0} : Vec3{1.0, 0.0, 0.0};
    uOut = vNormalize(vCross(ref, wOut));
    vOut = vNormalize(vCross(wOut, uOut));
}

void orientMeshAlongAxis(AiParametric3dPartMesh &mesh, const Vec3 &axisDir, const Vec3 &origin)
{
    Vec3 u, v, w;
    buildOrthoBasis(axisDir, u, v, w);
    for (Vec3 &p : mesh.vertices) {
        const Vec3 local = p;
        p = {
            origin.x + u.x * local.x + v.x * local.y + w.x * local.z,
            origin.y + u.y * local.x + v.y * local.y + w.y * local.z,
            origin.z + u.z * local.x + v.z * local.y + w.z * local.z
        };
    }
}

bool makeCsgCylinderZ(double radius, double z0, double z1, int segments,
                      AiParametric3dPartMesh &out, QString *errOut)
{
    QJsonObject cyl;
    cyl.insert(QStringLiteral("radius"), radius);
    cyl.insert(QStringLiteral("height"), z1 - z0);
    cyl.insert(QStringLiteral("segments"), std::clamp(segments, 8, 96));
    cyl.insert(QStringLiteral("center"), false);
    if (!buildCylinderOrFrustum(cyl, false, out, errOut)) return false;
    for (Vec3 &v : out.vertices) v.z += z0;
    return true;
}

bool makeCsgFrustumZ(double rBot, double rTop, double z0, double z1, int segments,
                     AiParametric3dPartMesh &out, QString *errOut)
{
    QJsonObject cone;
    cone.insert(QStringLiteral("radius_bottom"), rBot);
    cone.insert(QStringLiteral("radius_top"), rTop);
    cone.insert(QStringLiteral("height"), z1 - z0);
    cone.insert(QStringLiteral("segments"), std::clamp(segments, 8, 96));
    cone.insert(QStringLiteral("center"), false);
    if (!buildCylinderOrFrustum(cone, true, out, errOut)) return false;
    for (Vec3 &v : out.vertices) v.z += z0;
    return true;
}

Vec3 parseAxisVector(const QJsonValue &val, const Vec3 &fallback)
{
    if (val.isString()) {
        const QString s = val.toString().trimmed().toLower();
        if (s == QLatin1String("x") || s == QLatin1String("+x")) return {1.0, 0.0, 0.0};
        if (s == QLatin1String("-x")) return {-1.0, 0.0, 0.0};
        if (s == QLatin1String("y") || s == QLatin1String("+y")) return {0.0, 1.0, 0.0};
        if (s == QLatin1String("-y")) return {0.0, -1.0, 0.0};
        if (s == QLatin1String("-z")) return {0.0, 0.0, -1.0};
        return {0.0, 0.0, 1.0};
    }
    Vec3 v = fallback;
    if (readVec3(val, v, fallback)) {
        bool ok = false;
        const Vec3 n = vNormalize(v, &ok);
        if (ok) return n;
    }
    return fallback;
}

bool buildPartRecursive(const QJsonObject &po,
                        int depth,
                        AiParametric3dPartMesh &outMesh,
                        QString *errOut);

bool applySingleHole(AiParametric3dPartMesh &target,
                     const QJsonObject &holeObj,
                     QString *errOut)
{
    computeMeshMetrics(target);
    double r = holeObj.value(QStringLiteral("radius")).toDouble(0.0);
    if (r <= 1e-6) {
        const double d = holeObj.value(QStringLiteral("diameter")).toDouble(0.0);
        if (d > 1e-6) r = 0.5 * d;
    }
    if (!std::isfinite(r) || r <= 1e-6) {
        if (errOut) *errOut = QStringLiteral("hole requires positive 'diameter' or 'radius'.");
        return false;
    }
    const int segments = std::clamp(holeObj.value(QStringLiteral("segments")).toInt(24), 8, 96);
    const Vec3 centerFallback{
        0.5 * (target.bboxMin[0] + target.bboxMax[0]),
        0.5 * (target.bboxMin[1] + target.bboxMax[1]),
        0.5 * (target.bboxMin[2] + target.bboxMax[2])
    };
    Vec3 pos = centerFallback;
    if (!readVec3(holeObj.value(QStringLiteral("position")), pos, centerFallback)) {
        readVec3(holeObj.value(QStringLiteral("center")), pos, centerFallback);
    }

    const Vec3 axis = holeObj.contains(QStringLiteral("direction"))
        ? parseAxisVector(holeObj.value(QStringLiteral("direction")), {0.0, 0.0, 1.0})
        : parseAxisVector(holeObj.value(QStringLiteral("axis")), {0.0, 0.0, 1.0});

    // Determine span along axis
    const double diag = std::hypot(target.bboxMax[0] - target.bboxMin[0],
                                   std::hypot(target.bboxMax[1] - target.bboxMin[1],
                                              target.bboxMax[2] - target.bboxMin[2]));
    const double depth = holeObj.value(QStringLiteral("depth")).toDouble(0.0);
    const bool isThrough = (depth <= 1e-6) || holeObj.value(QStringLiteral("through")).toBool(false);
    const double margin = 2.0;

    // Project bbox onto axis to find top/bottom relative to pos
    double minProj = std::numeric_limits<double>::max();
    double maxProj = std::numeric_limits<double>::lowest();
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            for (int iz = 0; iz < 2; ++iz) {
                const Vec3 corner{
                    ix ? target.bboxMax[0] : target.bboxMin[0],
                    iy ? target.bboxMax[1] : target.bboxMin[1],
                    iz ? target.bboxMax[2] : target.bboxMin[2]
                };
                const double pr = vDot(vSub(corner, pos), axis);
                minProj = std::min(minProj, pr);
                maxProj = std::max(maxProj, pr);
            }
        }
    }

    const double z0 = isThrough ? (minProj - margin) : (maxProj - depth);
    const double z1 = isThrough ? (maxProj + margin) : (maxProj + margin);
    if (z1 - z0 <= 1e-5 || diag <= 1e-6) {
        if (errOut) *errOut = QStringLiteral("hole cutter span is degenerate.");
        return false;
    }

    // Build a single watertight revolved cutter solid (bore + optional counterbore + optional chamfer)
    // to eliminate multi-pass coplanar/grazing seams between bore and chamfer/counterbore walls.
    const double chamfer = holeObj.value(QStringLiteral("chamfer")).toDouble(0.0);
    double cbR = holeObj.value(QStringLiteral("counterbore_radius")).toDouble(0.0);
    if (cbR <= 1e-6) {
        const double cbD = holeObj.value(QStringLiteral("counterbore_diameter")).toDouble(0.0);
        if (cbD > 1e-6) cbR = 0.5 * cbD;
    }
    const double cbDepth = holeObj.value(QStringLiteral("counterbore_depth")).toDouble(0.0);
    const bool hasCb = (cbR > r + 1e-4 && cbDepth > 1e-4);
    const bool hasCh = (chamfer > 1e-4);

    QJsonArray prof;
    prof.append(QJsonArray{0.0, z0});
    prof.append(QJsonArray{r, z0});
    if (hasCb) {
        const double cbZ = maxProj - cbDepth;
        if (cbZ > z0 + 1e-4) {
            prof.append(QJsonArray{r, cbZ});
        }
        prof.append(QJsonArray{cbR, cbZ});
        if (hasCh && (maxProj - chamfer) > cbZ + 1e-4) {
            prof.append(QJsonArray{cbR, maxProj - chamfer});
            prof.append(QJsonArray{cbR + chamfer + margin, z1});
        } else {
            prof.append(QJsonArray{cbR, z1});
        }
    } else if (hasCh && (maxProj - chamfer) > z0 + 1e-4) {
        prof.append(QJsonArray{r, maxProj - chamfer});
        prof.append(QJsonArray{r + chamfer + margin, z1});
    } else {
        prof.append(QJsonArray{r, z1});
    }
    prof.append(QJsonArray{0.0, z1});

    QJsonObject revObj;
    revObj.insert(QStringLiteral("profile"), prof);
    revObj.insert(QStringLiteral("angle_deg"), 360.0);
    revObj.insert(QStringLiteral("segments"), segments);

    AiParametric3dPartMesh cutter;
    if (!buildRevolvePrimitive(revObj, cutter, errOut)) return false;
    orientMeshAlongAxis(cutter, axis, pos);
    computeMeshMetrics(cutter);

    AiParametric3dPartMesh res;
    if (!AiParametric3dEngine::csgBoolean(target, cutter, QStringLiteral("subtract"), res, errOut)) {
        return false;
    }
    target = std::move(res);
    return true;
}

bool applyShellModifier(AiParametric3dPartMesh &target,
                        double thickness,
                        const QString &openFaceRaw,
                        QString *errOut)
{
    computeMeshMetrics(target);
    if (!std::isfinite(thickness) || thickness <= 1e-4) {
        if (errOut) *errOut = QStringLiteral("shell requires positive 'thickness'.");
        return false;
    }
    const double sx = target.bboxMax[0] - target.bboxMin[0];
    const double sy = target.bboxMax[1] - target.bboxMin[1];
    const double sz = target.bboxMax[2] - target.bboxMin[2];
    if (sx <= 2.0 * thickness + 1e-3 ||
        sy <= 2.0 * thickness + 1e-3 ||
        sz <= 2.0 * thickness + 1e-3) {
        if (errOut) *errOut = QStringLiteral("shell thickness exceeds half of part dimensions.");
        return false;
    }

    const Vec3 c{
        0.5 * (target.bboxMin[0] + target.bboxMax[0]),
        0.5 * (target.bboxMin[1] + target.bboxMax[1]),
        0.5 * (target.bboxMin[2] + target.bboxMax[2])
    };
    const double fx = (sx - 2.0 * thickness) / sx;
    const double fy = (sy - 2.0 * thickness) / sy;
    const double fz = (sz - 2.0 * thickness) / sz;

    AiParametric3dPartMesh inner = target;
    const QString openFace = openFaceRaw.trimmed().toLower();
    double shiftX = 0.0, shiftY = 0.0, shiftZ = 0.0;
    double scaleX = fx, scaleY = fy, scaleZ = fz;
    if (openFace == QLatin1String("+z") || openFace == QLatin1String("top")) {
        scaleZ = (sz + 2.0) / sz;
        shiftZ = thickness + 1.0;
    } else if (openFace == QLatin1String("-z") || openFace == QLatin1String("bottom")) {
        scaleZ = (sz + 2.0) / sz;
        shiftZ = -(thickness + 1.0);
    } else if (openFace == QLatin1String("+x")) {
        scaleX = (sx + 2.0) / sx;
        shiftX = thickness + 1.0;
    } else if (openFace == QLatin1String("-x")) {
        scaleX = (sx + 2.0) / sx;
        shiftX = -(thickness + 1.0);
    } else if (openFace == QLatin1String("+y")) {
        scaleY = (sy + 2.0) / sy;
        shiftY = thickness + 1.0;
    } else if (openFace == QLatin1String("-y")) {
        scaleY = (sy + 2.0) / sy;
        shiftY = -(thickness + 1.0);
    }

    for (Vec3 &v : inner.vertices) {
        v.x = c.x + (v.x - c.x) * scaleX + shiftX;
        v.y = c.y + (v.y - c.y) * scaleY + shiftY;
        v.z = c.z + (v.z - c.z) * scaleZ + shiftZ;
    }
    computeMeshMetrics(inner);
    AiParametric3dPartMesh res;
    if (!AiParametric3dEngine::csgBoolean(target, inner, QStringLiteral("subtract"), res, errOut)) {
        return false;
    }
    target = std::move(res);
    return true;
}

bool buildPartRecursive(const QJsonObject &po,
                        int depth,
                        AiParametric3dPartMesh &pm,
                        QString *errOut)
{
    if (depth > 16) {
        if (errOut) *errOut = QStringLiteral("Parametric 3D CSG nesting depth exceeded.");
        return false;
    }

    const QString pType = po.value(QStringLiteral("type")).toString().trimmed().toLower();
    pm.name = po.value(QStringLiteral("name")).toString(pm.name.isEmpty() ? QStringLiteral("Part") : pm.name).trimmed();
    if (po.contains(QStringLiteral("material")) || po.contains(QStringLiteral("density_kg_m3")) ||
        po.contains(QStringLiteral("density")) || po.contains(QStringLiteral("E_gpa")) ||
        po.contains(QStringLiteral("yield_mpa")) || po.contains(QStringLiteral("lambda_w_mk"))) {
        pm.materialSpec = AiMaterialCatalog::resolveFromJson(po, pm.material);
        pm.material = pm.materialSpec.displayName;
        pm.densityKgM3 = pm.materialSpec.densityKgM3;
    } else if (pm.material.isEmpty()) {
        pm.material = QStringLiteral("Default");
    }
    pm.colorHex = po.value(QStringLiteral("color")).toString(pm.colorHex.isEmpty() ? QStringLiteral("#8A96A3") : pm.colorHex).trimmed();
    pm.ifcClass = po.value(QStringLiteral("ifc_class")).toString(pm.ifcClass.isEmpty() ? QStringLiteral("IFCBUILDINGELEMENTPROXY") : pm.ifcClass).trimmed().toUpper();
    if (!pm.ifcClass.startsWith(QLatin1String("IFC"))) {
        pm.ifcClass = QStringLiteral("IFCBUILDINGELEMENTPROXY");
    }

    bool ok = false;
    if (pType == QLatin1String("box")) ok = buildBoxPrimitive(po, pm, errOut);
    else if (pType == QLatin1String("cylinder")) ok = buildCylinderOrFrustum(po, false, pm, errOut);
    else if (pType == QLatin1String("cone") || pType == QLatin1String("frustum")) ok = buildCylinderOrFrustum(po, true, pm, errOut);
    else if (pType == QLatin1String("sphere")) ok = buildSpherePrimitive(po, pm, errOut);
    else if (pType == QLatin1String("extrude")) ok = buildExtrudePrimitive(po, pm, errOut);
    else if (pType == QLatin1String("loft")) ok = buildLoftPrimitive(po, pm, errOut);
    else if (pType == QLatin1String("revolve")) ok = buildRevolvePrimitive(po, pm, errOut);
    else if (pType == QLatin1String("mesh")) ok = buildMeshPrimitive(po, pm, errOut);
    else if (pType == QLatin1String("boolean") || pType == QLatin1String("csg") ||
             pType == QLatin1String("union") || pType == QLatin1String("subtract") ||
             pType == QLatin1String("intersect")) {
        QString op = po.value(QStringLiteral("op")).toString(
            po.value(QStringLiteral("operation")).toString()).trimmed().toLower();
        if (op.isEmpty()) {
            op = (pType == QLatin1String("boolean") || pType == QLatin1String("csg"))
                ? QStringLiteral("subtract")
                : pType;
        }
        AiParametric3dPartMesh acc;
        QList<QJsonObject> tools;
        if (po.contains(QStringLiteral("base")) && po.value(QStringLiteral("base")).isObject()) {
            if (!buildPartRecursive(po.value(QStringLiteral("base")).toObject(), depth + 1, acc, errOut)) {
                return false;
            }
            if (po.value(QStringLiteral("tool")).isObject()) tools.append(po.value(QStringLiteral("tool")).toObject());
            if (po.value(QStringLiteral("cutter")).isObject()) tools.append(po.value(QStringLiteral("cutter")).toObject());
            const QJsonArray arr = po.contains(QStringLiteral("tools"))
                ? po.value(QStringLiteral("tools")).toArray()
                : po.value(QStringLiteral("cutters")).toArray();
            for (const QJsonValue &v : arr) {
                if (v.isObject()) tools.append(v.toObject());
            }
        } else {
            const QJsonArray ops = po.value(QStringLiteral("operands")).toArray();
            if (ops.size() < 2) {
                if (errOut) *errOut = QStringLiteral("CSG '%1' requires 'base'+'tool(s)' or at least 2 'operands'.").arg(op);
                return false;
            }
            if (!ops.at(0).isObject() || !buildPartRecursive(ops.at(0).toObject(), depth + 1, acc, errOut)) {
                return false;
            }
            for (int i = 1; i < ops.size(); ++i) {
                if (!ops.at(i).isObject()) {
                    if (errOut) *errOut = QStringLiteral("CSG operand[%1] must be an object.").arg(i);
                    return false;
                }
                tools.append(ops.at(i).toObject());
            }
        }
        if (tools.isEmpty()) {
            if (errOut) *errOut = QStringLiteral("CSG '%1' requires at least one tool/cutter operand.").arg(op);
            return false;
        }
        // Preserve parent metadata if explicitly provided
        acc.name = pm.name;
        acc.material = pm.material;
        acc.colorHex = pm.colorHex;
        acc.ifcClass = pm.ifcClass;
        for (const QJsonObject &toolObj : tools) {
            AiParametric3dPartMesh toolMesh;
            if (!buildPartRecursive(toolObj, depth + 1, toolMesh, errOut)) {
                return false;
            }
            AiParametric3dPartMesh res;
            if (!AiParametric3dEngine::csgBoolean(acc, toolMesh, op, res, errOut)) {
                return false;
            }
            acc = std::move(res);
        }
        pm = std::move(acc);
        ok = true;
    } else if (pType == QLatin1String("shell")) {
        const QJsonObject baseObj = po.contains(QStringLiteral("base"))
            ? po.value(QStringLiteral("base")).toObject()
            : po.value(QStringLiteral("part")).toObject();
        if (baseObj.isEmpty()) {
            if (errOut) *errOut = QStringLiteral("shell requires 'base' or 'part' object.");
            return false;
        }
        AiParametric3dPartMesh baseMesh;
        if (!buildPartRecursive(baseObj, depth + 1, baseMesh, errOut)) return false;
        const double thick = po.value(QStringLiteral("thickness")).toDouble(
            po.value(QStringLiteral("wall_thickness")).toDouble(0.0));
        const QString openFace = po.value(QStringLiteral("open_face")).toString();
        if (!applyShellModifier(baseMesh, thick, openFace, errOut)) return false;
        baseMesh.name = pm.name;
        baseMesh.material = pm.material;
        baseMesh.colorHex = pm.colorHex;
        baseMesh.ifcClass = pm.ifcClass;
        pm = std::move(baseMesh);
        ok = true;
    } else if (pType == QLatin1String("array_linear")) {
        const QJsonObject srcObj = po.contains(QStringLiteral("source"))
            ? po.value(QStringLiteral("source")).toObject()
            : po.value(QStringLiteral("part")).toObject();
        const int count = std::clamp(po.value(QStringLiteral("count")).toInt(0), 0, 128);
        if (srcObj.isEmpty() || count <= 0) {
            if (errOut) *errOut = QStringLiteral("array_linear requires 'source'/'part' and 'count' > 0.");
            return false;
        }
        Vec3 step{0.0, 0.0, 0.0};
        if (!readVec3(po.value(QStringLiteral("step")), step, step)) {
            readVec3(po.value(QStringLiteral("offset")), step, step);
        }
        AiParametric3dPartMesh proto;
        if (!buildPartRecursive(srcObj, depth + 1, proto, errOut)) return false;
        pm.vertices.clear();
        pm.triangles.clear();
        for (int i = 0; i < count; ++i) {
            AiParametric3dPartMesh inst = proto;
            const Vec3 delta = vScale(step, static_cast<double>(i));
            for (Vec3 &v : inst.vertices) v = vAdd(v, delta);
            appendMesh(pm, inst);
        }
        ok = true;
    } else if (pType == QLatin1String("array_circular")) {
        const QJsonObject srcObj = po.contains(QStringLiteral("source"))
            ? po.value(QStringLiteral("source")).toObject()
            : po.value(QStringLiteral("part")).toObject();
        const int count = std::clamp(po.value(QStringLiteral("count")).toInt(0), 0, 128);
        if (srcObj.isEmpty() || count <= 0) {
            if (errOut) *errOut = QStringLiteral("array_circular requires 'source'/'part' and 'count' > 0.");
            return false;
        }
        const double radius = po.value(QStringLiteral("radius")).toDouble(0.0);
        const double startDeg = po.value(QStringLiteral("start_angle_deg")).toDouble(0.0);
        const double totalDeg = po.value(QStringLiteral("total_angle_deg")).toDouble(360.0);
        const bool fullCircle = std::abs(std::abs(totalDeg) - 360.0) < 1e-3;
        const bool rotateItems = po.value(QStringLiteral("rotate_items")).toBool(true);
        const Vec3 axis = parseAxisVector(po.value(QStringLiteral("axis")), {0.0, 0.0, 1.0});
        Vec3 center{0.0, 0.0, 0.0};
        readVec3(po.value(QStringLiteral("center")), center, center);

        AiParametric3dPartMesh proto;
        if (!buildPartRecursive(srcObj, depth + 1, proto, errOut)) return false;
        Vec3 u, v, w;
        buildOrthoBasis(axis, u, v, w);
        pm.vertices.clear();
        pm.triangles.clear();
        for (int i = 0; i < count; ++i) {
            const double frac = (count == 1)
                ? 0.0
                : (fullCircle ? (static_cast<double>(i) / count) : (static_cast<double>(i) / (count - 1)));
            const double angRad = (startDeg + totalDeg * frac) * (kPi / 180.0);
            const double ca = std::cos(angRad);
            const double sa = std::sin(angRad);
            const Vec3 radOffset = vAdd(vScale(u, radius * ca), vScale(v, radius * sa));
            AiParametric3dPartMesh inst = proto;
            for (Vec3 &pt : inst.vertices) {
                Vec3 local = pt;
                if (rotateItems) {
                    const double lx = vDot(local, u);
                    const double ly = vDot(local, v);
                    const double lz = vDot(local, w);
                    const double rx = lx * ca - ly * sa;
                    const double ry = lx * sa + ly * ca;
                    local = vAdd(vAdd(vScale(u, rx), vScale(v, ry)), vScale(w, lz));
                }
                pt = vAdd(vAdd(center, radOffset), local);
            }
            appendMesh(pm, inst);
        }
        ok = true;
    } else {
        if (errOut) {
            *errOut = QStringLiteral("Unsupported primitive type '%1' (supported: box, cylinder, cone, frustum, sphere, extrude, loft, revolve, mesh, boolean/union/subtract/intersect, shell, array_linear, array_circular).").arg(pType);
        }
    }
    if (!ok) return false;

    // Optional inline shell modifier
    const double inlineShell = po.value(QStringLiteral("shell_thickness_mm")).toDouble(0.0);
    if (inlineShell > 1e-4 && pType != QLatin1String("shell")) {
        if (!applyShellModifier(pm, inlineShell, po.value(QStringLiteral("open_face")).toString(), errOut)) {
            return false;
        }
    }

    // Optional inline holes[] modifier (applied in part local coordinates before outer transforms)
    if (po.contains(QStringLiteral("holes")) && po.value(QStringLiteral("holes")).isArray()) {
        const QJsonArray holes = po.value(QStringLiteral("holes")).toArray();
        for (int hi = 0; hi < holes.size(); ++hi) {
            if (!holes.at(hi).isObject()) {
                if (errOut) *errOut = QStringLiteral("holes[%1] must be an object.").arg(hi);
                return false;
            }
            QString holeErr;
            if (!applySingleHole(pm, holes.at(hi).toObject(), &holeErr)) {
                if (errOut) *errOut = QStringLiteral("holes[%1]: %2").arg(hi).arg(holeErr);
                return false;
            }
        }
    }

    applyPartTransforms(po, pm);
    return true;
}

QJsonArray materialWarnings(const AiParametric3dModel &model)
{
    QStringList warnings;
    for (const AiParametric3dPartMesh &p : model.parts)
        for (const QString &w : p.materialSpec.warnings)
            if (!warnings.contains(w)) warnings.append(w);
    return QJsonArray::fromStringList(warnings);
}

} // namespace

QJsonObject AiParametric3dModel::massPropertiesJson() const
{
    auto r4 = [](double v) { return std::round(v * 10000.0) * 0.0001; };
    auto r6 = [](double v) { return std::round(v * 1000000.0) * 0.000001; };
    auto r2 = [](double v) { return std::round(v * 100.0) * 0.01; };
    auto r3 = [](double v) { return std::round(v * 1000.0) * 0.001; };

    QJsonArray partsMassArr;
    for (const AiParametric3dPartMesh &p : parts) {
        partsMassArr.append(QJsonObject{
            {QStringLiteral("name"), p.name},
            {QStringLiteral("material"), p.material},
            {QStringLiteral("material_spec"), p.materialSpec.toJson()},
            {QStringLiteral("density_kg_m3"), r2(p.densityKgM3)},
            {QStringLiteral("volume_mm3"), r2(p.volumeMm3)},
            {QStringLiteral("volume_m3"), r6(p.volumeMm3 * 1e-9)},
            {QStringLiteral("mass_kg"), r4(p.massKg)},
            {QStringLiteral("center_of_mass_mm"), QJsonArray{
                r3(p.centerOfMassMm[0]), r3(p.centerOfMassMm[1]), r3(p.centerOfMassMm[2])}},
            {QStringLiteral("inertia_tensor_kg_mm2"), QJsonObject{
                {QStringLiteral("Ixx"), r2(p.inertiaTensorKgMm2[0])},
                {QStringLiteral("Iyy"), r2(p.inertiaTensorKgMm2[1])},
                {QStringLiteral("Izz"), r2(p.inertiaTensorKgMm2[2])},
                {QStringLiteral("Ixy"), r2(p.inertiaTensorKgMm2[3])},
                {QStringLiteral("Ixz"), r2(p.inertiaTensorKgMm2[4])},
                {QStringLiteral("Iyz"), r2(p.inertiaTensorKgMm2[5])}
            }},
            {QStringLiteral("principal_moments_kg_mm2"), QJsonArray{
                r2(p.principalMomentsKgMm2[0]),
                r2(p.principalMomentsKgMm2[1]),
                r2(p.principalMomentsKgMm2[2])}}
        });
    }

    const QString massGost = AiMaterialCatalog::formatMassForTitleBlock(totalMassKg, true);
    const QString massIso = AiMaterialCatalog::formatMassForTitleBlock(totalMassKg, false);
    QJsonObject matObj;
    if (!parts.isEmpty()) {
        matObj = parts.first().materialSpec.toJson();
    }

    return QJsonObject{
        {QStringLiteral("primary_material"), primaryMaterialLabel},
        {QStringLiteral("primary_material_spec"), matObj},
        {QStringLiteral("volume_mm3"), r2(totalVolumeMm3)},
        {QStringLiteral("volume_m3"), r6(totalVolumeMm3 * 1e-9)},
        {QStringLiteral("surface_area_mm2"), r2(totalAreaMm2)},
        {QStringLiteral("mass_kg"), r4(totalMassKg)},
        {QStringLiteral("mass_title_block_gost"), massGost},
        {QStringLiteral("mass_title_block_iso"), massIso},
        {QStringLiteral("center_of_mass_mm"), QJsonArray{
            r3(centerOfMassMm[0]), r3(centerOfMassMm[1]), r3(centerOfMassMm[2])}},
        {QStringLiteral("inertia_tensor_kg_mm2"), QJsonObject{
            {QStringLiteral("Ixx"), r2(inertiaTensorKgMm2[0])},
            {QStringLiteral("Iyy"), r2(inertiaTensorKgMm2[1])},
            {QStringLiteral("Izz"), r2(inertiaTensorKgMm2[2])},
            {QStringLiteral("Ixy"), r2(inertiaTensorKgMm2[3])},
            {QStringLiteral("Ixz"), r2(inertiaTensorKgMm2[4])},
            {QStringLiteral("Iyz"), r2(inertiaTensorKgMm2[5])}
        }},
        {QStringLiteral("inertia_tensor_kg_m2"), QJsonObject{
            {QStringLiteral("Ixx"), r6(inertiaTensorKgMm2[0] * 1e-6)},
            {QStringLiteral("Iyy"), r6(inertiaTensorKgMm2[1] * 1e-6)},
            {QStringLiteral("Izz"), r6(inertiaTensorKgMm2[2] * 1e-6)},
            {QStringLiteral("Ixy"), r6(inertiaTensorKgMm2[3] * 1e-6)},
            {QStringLiteral("Ixz"), r6(inertiaTensorKgMm2[4] * 1e-6)},
            {QStringLiteral("Iyz"), r6(inertiaTensorKgMm2[5] * 1e-6)}
        }},
        {QStringLiteral("principal_moments_kg_mm2"), QJsonArray{
            r2(principalMomentsKgMm2[0]),
            r2(principalMomentsKgMm2[1]),
            r2(principalMomentsKgMm2[2])}},
        {QStringLiteral("principal_moments_kg_m2"), QJsonArray{
            r6(principalMomentsKgMm2[0] * 1e-6),
            r6(principalMomentsKgMm2[1] * 1e-6),
            r6(principalMomentsKgMm2[2] * 1e-6)}},
        {QStringLiteral("parts"), partsMassArr}
    };
}

QJsonObject AiParametric3dModel::toSummaryJson() const
{
    QJsonArray partsArr;
    for (const AiParametric3dPartMesh &p : parts) {
        partsArr.append(QJsonObject{
            {QStringLiteral("name"), p.name},
            {QStringLiteral("material"), p.material},
            {QStringLiteral("density_kg_m3"), std::round(p.densityKgM3 * 100.0) * 0.01},
            {QStringLiteral("mass_kg"), std::round(p.massKg * 10000.0) * 0.0001},
            {QStringLiteral("center_of_mass_mm"), QJsonArray{
                std::round(p.centerOfMassMm[0] * 1000.0) * 0.001,
                std::round(p.centerOfMassMm[1] * 1000.0) * 0.001,
                std::round(p.centerOfMassMm[2] * 1000.0) * 0.001}},
            {QStringLiteral("color"), p.colorHex},
            {QStringLiteral("ifc_class"), p.ifcClass},
            {QStringLiteral("vertices_count"), p.vertices.size()},
            {QStringLiteral("triangles_count"), p.triangles.size()},
            {QStringLiteral("volume_mm3"), std::round(p.volumeMm3 * 100.0) * 0.01},
            {QStringLiteral("surface_area_mm2"), std::round(p.surfaceAreaMm2 * 100.0) * 0.01},
            {QStringLiteral("is_manifold"), p.isManifold},
            {QStringLiteral("bbox_min_mm"), QJsonArray{p.bboxMin[0], p.bboxMin[1], p.bboxMin[2]}},
            {QStringLiteral("bbox_max_mm"), QJsonArray{p.bboxMax[0], p.bboxMax[1], p.bboxMax[2]}}
        });
    }
    QJsonObject summary{
        {QStringLiteral("model_name"), modelName},
        {QStringLiteral("primary_material"), primaryMaterialLabel},
        {QStringLiteral("parts_count"), parts.size()},
        {QStringLiteral("parts"), partsArr},
        {QStringLiteral("total_triangles"), totalTriangles},
        {QStringLiteral("volume_mm3"), std::round(totalVolumeMm3 * 100.0) * 0.01},
        {QStringLiteral("surface_area_mm2"), std::round(totalAreaMm2 * 100.0) * 0.01},
        {QStringLiteral("mass_kg"), std::round(totalMassKg * 10000.0) * 0.0001},
        {QStringLiteral("mass_properties"), massPropertiesJson()},
        {QStringLiteral("bbox_mm"), QJsonArray{
            std::round((bboxMax[0] - bboxMin[0]) * 1000.0) * 0.001,
            std::round((bboxMax[1] - bboxMin[1]) * 1000.0) * 0.001,
            std::round((bboxMax[2] - bboxMin[2]) * 1000.0) * 0.001
        }},
        {QStringLiteral("bbox_min_mm"), QJsonArray{bboxMin[0], bboxMin[1], bboxMin[2]}},
        {QStringLiteral("bbox_max_mm"), QJsonArray{bboxMax[0], bboxMax[1], bboxMax[2]}},
        {QStringLiteral("mates_applied"), appliedMates}
    };
    const QJsonArray warnings = materialWarnings(*this);
    if (!warnings.isEmpty()) summary.insert(QStringLiteral("warnings"), warnings);
    return summary;
}

void AiParametric3dEngine::recomputePartMassProperties(AiParametric3dPartMesh &mesh)
{
    computeMeshMetrics(mesh);
}

void AiParametric3dEngine::recomputeModelMassProperties(AiParametric3dModel &model)
{
    model.totalVolumeMm3 = 0.0;
    model.totalAreaMm2 = 0.0;
    model.totalMassKg = 0.0;
    model.totalTriangles = 0;
    for (int k = 0; k < 3; ++k) {
        model.bboxMin[k] = 0.0;
        model.bboxMax[k] = 0.0;
        model.centerOfMassMm[k] = 0.0;
        model.principalMomentsKgMm2[k] = 0.0;
    }
    for (int k = 0; k < 6; ++k) model.inertiaTensorKgMm2[k] = 0.0;

    bool hasBounds = false;
    double weightedCom[3] = {0.0, 0.0, 0.0};
    QSet<QString> uniqueMats;
    double heaviestMass = -1.0;
    QString heaviestMat;

    for (AiParametric3dPartMesh &pm : model.parts) {
        computeMeshMetrics(pm);
        if (!hasBounds && !pm.vertices.isEmpty()) {
            for (int k = 0; k < 3; ++k) {
                model.bboxMin[k] = pm.bboxMin[k];
                model.bboxMax[k] = pm.bboxMax[k];
            }
            hasBounds = true;
        } else if (!pm.vertices.isEmpty()) {
            for (int k = 0; k < 3; ++k) {
                model.bboxMin[k] = std::min(model.bboxMin[k], pm.bboxMin[k]);
                model.bboxMax[k] = std::max(model.bboxMax[k], pm.bboxMax[k]);
            }
        }
        model.totalVolumeMm3 += pm.volumeMm3;
        model.totalAreaMm2 += pm.surfaceAreaMm2;
        model.totalMassKg += pm.massKg;
        model.totalTriangles += pm.triangles.size();
        for (int k = 0; k < 3; ++k) {
            weightedCom[k] += pm.massKg * pm.centerOfMassMm[k];
        }
        if (!pm.material.trimmed().isEmpty() && pm.material.compare(QLatin1String("Default"), Qt::CaseInsensitive) != 0) {
            uniqueMats.insert(pm.material.trimmed());
            if (pm.massKg > heaviestMass) {
                heaviestMass = pm.massKg;
                heaviestMat = pm.material.trimmed();
            }
        }
    }

    if (uniqueMats.size() == 1) {
        model.primaryMaterialLabel = *uniqueMats.constBegin();
    } else if (!heaviestMat.isEmpty()) {
        model.primaryMaterialLabel = heaviestMat;
    } else {
        model.primaryMaterialLabel = QStringLiteral("Ст3");
    }

    if (model.totalMassKg > 1e-12) {
        for (int k = 0; k < 3; ++k) {
            model.centerOfMassMm[k] = weightedCom[k] / model.totalMassKg;
        }
        // Parallel-axis (Steiner) theorem for assembly inertia tensor about assembly CoM
        for (const AiParametric3dPartMesh &pm : model.parts) {
            const double dx = pm.centerOfMassMm[0] - model.centerOfMassMm[0];
            const double dy = pm.centerOfMassMm[1] - model.centerOfMassMm[1];
            const double dz = pm.centerOfMassMm[2] - model.centerOfMassMm[2];
            model.inertiaTensorKgMm2[0] += pm.inertiaTensorKgMm2[0] + pm.massKg * (dy * dy + dz * dz);
            model.inertiaTensorKgMm2[1] += pm.inertiaTensorKgMm2[1] + pm.massKg * (dx * dx + dz * dz);
            model.inertiaTensorKgMm2[2] += pm.inertiaTensorKgMm2[2] + pm.massKg * (dx * dx + dy * dy);
            model.inertiaTensorKgMm2[3] += pm.inertiaTensorKgMm2[3] - pm.massKg * (dx * dy);
            model.inertiaTensorKgMm2[4] += pm.inertiaTensorKgMm2[4] - pm.massKg * (dx * dz);
            model.inertiaTensorKgMm2[5] += pm.inertiaTensorKgMm2[5] - pm.massKg * (dy * dz);
        }
        computeSymmetric3x3Eigenvalues(model.inertiaTensorKgMm2, model.principalMomentsKgMm2);
    }
}

bool AiParametric3dEngine::isWatertightManifold(const AiParametric3dPartMesh &mesh)
{
    if (mesh.vertices.size() < 4 || mesh.triangles.size() < 4) return false;
    AiParametric3dPartMesh clean = mesh;
    weldAndCleanMesh(clean, kCsgWeldScale);
    if (clean.triangles.size() < 4) return false;

    QHash<quint64, int> dirEdges;
    dirEdges.reserve(clean.triangles.size() * 3);
    auto ekey = [](int a, int b) -> quint64 {
        return (static_cast<quint64>(static_cast<quint32>(a)) << 32) |
               static_cast<quint32>(b);
    };
    double signedVol6 = 0.0;
    for (const auto &t : clean.triangles) {
        dirEdges[ekey(t[0], t[1])] += 1;
        dirEdges[ekey(t[1], t[2])] += 1;
        dirEdges[ekey(t[2], t[0])] += 1;
        const Vec3 &a = clean.vertices.at(t[0]);
        const Vec3 &b = clean.vertices.at(t[1]);
        const Vec3 &c = clean.vertices.at(t[2]);
        signedVol6 += vDot(a, vCross(b, c));
    }
    if (signedVol6 <= 1e-6) return false;
    for (auto it = dirEdges.constBegin(); it != dirEdges.constEnd(); ++it) {
        if (it.value() != 1) return false;
        const int a = static_cast<int>(it.key() >> 32);
        const int b = static_cast<int>(it.key() & 0xffffffffu);
        if (dirEdges.value(ekey(b, a), 0) != 1) return false;
    }
    return true;
}

bool AiParametric3dEngine::csgBoolean(const AiParametric3dPartMesh &aIn,
                                      const AiParametric3dPartMesh &bIn,
                                      const QString &opRaw,
                                      AiParametric3dPartMesh &outMesh,
                                      QString *errOut)
{
    const QString op = opRaw.trimmed().toLower();
    if (op != QLatin1String("union") &&
        op != QLatin1String("subtract") &&
        op != QLatin1String("intersect")) {
        if (errOut) {
            *errOut = QStringLiteral("Unsupported CSG op '%1' (expected: union, subtract, intersect).").arg(opRaw);
        }
        return false;
    }
    if (aIn.triangles.isEmpty() || bIn.triangles.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("CSG operands must have non-empty triangle meshes.");
        return false;
    }

    AiParametric3dPartMesh aMesh = aIn;
    AiParametric3dPartMesh bMesh = bIn;
    computeMeshMetrics(aMesh);
    computeMeshMetrics(bMesh);

    if (!bboxesOverlap(aMesh, bMesh, 1e-3)) {
        if (op == QLatin1String("union")) {
            outMesh = aMesh;
            appendMesh(outMesh, bMesh);
            weldAndCleanMesh(outMesh, kCsgWeldScale);
            computeMeshMetrics(outMesh);
            outMesh.isManifold = isWatertightManifold(outMesh);
            return true;
        }
        if (op == QLatin1String("subtract")) {
            outMesh = aMesh;
            outMesh.isManifold = isWatertightManifold(outMesh);
            return true;
        }
        if (errOut) *errOut = QStringLiteral("CSG intersect produced an empty solid (disjoint operands).");
        return false;
    }

    const QList<CsgPoly> polysA = meshToCsgPolys(aMesh);
    const QList<CsgPoly> polysB = meshToCsgPolys(bMesh);
    if (polysA.isEmpty() || polysB.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("CSG operands contain no valid non-degenerate faces.");
        return false;
    }

    CsgNode a;
    CsgNode b;
    a.build(polysA);
    b.build(polysB);

    if (op == QLatin1String("union")) {
        a.clipTo(b);
        b.clipTo(a);
        b.invert();
        b.clipTo(a);
        b.invert();
        QList<CsgPoly> all;
        a.allPolygons(all);
        b.allPolygons(all);
        outMesh = csgPolysToMesh(all, aMesh);
    } else if (op == QLatin1String("subtract")) {
        a.invert();
        a.clipTo(b);
        b.clipTo(a);
        b.invert();
        b.clipTo(a);
        b.invert();
        QList<CsgPoly> all;
        a.allPolygons(all);
        b.allPolygons(all);
        // Flip back to outward normals
        for (CsgPoly &p : all) p.flip();
        outMesh = csgPolysToMesh(all, aMesh);
    } else { // intersect
        a.invert();
        b.clipTo(a);
        b.invert();
        a.clipTo(b);
        b.clipTo(a);
        QList<CsgPoly> all;
        a.allPolygons(all);
        b.allPolygons(all);
        for (CsgPoly &p : all) p.flip();
        outMesh = csgPolysToMesh(all, aMesh);
    }

    if (outMesh.triangles.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("CSG '%1' produced an empty solid.").arg(op);
        return false;
    }
    computeMeshMetrics(outMesh);
    outMesh.isManifold = isWatertightManifold(outMesh);
    return true;
}

bool AiParametric3dEngine::buildFromJson(const QJsonObject &spec,
                                         AiParametric3dModel &outModel,
                                         QString *errOut)
{
    outModel = AiParametric3dModel{};
    outModel.modelName = spec.value(QStringLiteral("name")).toString(QStringLiteral("model_3d")).trimmed();
    if (outModel.modelName.isEmpty()) outModel.modelName = QStringLiteral("model_3d");

    const QJsonArray partsArr = spec.value(QStringLiteral("parts")).toArray();
    if (partsArr.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Parametric 3D spec requires a non-empty 'parts' array.");
        return false;
    }

    AiMaterialSpec defaultModelMat = AiMaterialCatalog::resolveFromJson(spec, QStringLiteral("Ст3"));
    if (!spec.contains(QStringLiteral("material")) && !defaultModelMat.isCustom)
        defaultModelMat.warnings.append(QStringLiteral("Материал не задан: масса посчитана для стали Ст3 (7850 кг/м3)."));

    for (int i = 0; i < partsArr.size(); ++i) {
        if (!partsArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("parts[%1] must be a JSON object.").arg(i);
            return false;
        }
        const QJsonObject po = partsArr.at(i).toObject();
        AiParametric3dPartMesh pm;
        pm.name = po.value(QStringLiteral("name")).toString(QStringLiteral("Part_%1").arg(i + 1)).trimmed();
        if (pm.name.isEmpty()) pm.name = QStringLiteral("Part_%1").arg(i + 1);
        pm.materialSpec = defaultModelMat;
        pm.material = defaultModelMat.displayName;
        pm.densityKgM3 = defaultModelMat.densityKgM3;

        QString partErr;
        if (!buildPartRecursive(po, 0, pm, &partErr)) {
            if (errOut) *errOut = QStringLiteral("parts[%1] ('%2'): %3").arg(i).arg(pm.name, partErr);
            return false;
        }

        // Resolve final part material (honoring part overrides or falling back to model-level material)
        if (po.contains(QStringLiteral("material")) || po.contains(QStringLiteral("density_kg_m3")) ||
            po.contains(QStringLiteral("density")) || po.contains(QStringLiteral("E_gpa")) ||
            po.contains(QStringLiteral("yield_mpa")) || po.contains(QStringLiteral("lambda_w_mk"))) {
            pm.materialSpec = AiMaterialCatalog::resolveFromJson(po, defaultModelMat.displayName);
            pm.material = pm.materialSpec.displayName;
            pm.densityKgM3 = pm.materialSpec.densityKgM3;
        } else if (!pm.materialSpec.resolvedFromCatalog && !pm.materialSpec.isCustom) {
            pm.materialSpec = defaultModelMat;
            pm.material = defaultModelMat.displayName;
            pm.densityKgM3 = defaultModelMat.densityKgM3;
        }

        for (const Vec3 &v : pm.vertices) {
            if (!isFiniteVec3(v)) {
                if (errOut) *errOut = QStringLiteral("parts[%1] ('%2') produced non-finite coordinates.").arg(i).arg(pm.name);
                return false;
            }
        }
        if (pm.triangles.isEmpty()) {
            if (errOut) *errOut = QStringLiteral("parts[%1] ('%2') produced zero triangles.").arg(i).arg(pm.name);
            return false;
        }

        computeMeshMetrics(pm);
        pm.isManifold = isWatertightManifold(pm);
        outModel.parts.append(pm);
    }

    // S3-05: Declarative 3D assembly mates[] solver with conflict detection
    if (spec.contains(QStringLiteral("mates")) && spec.value(QStringLiteral("mates")).isArray()) {
        const QJsonArray matesArr = spec.value(QStringLiteral("mates")).toArray();
        QHash<QString, int> nameToIdx;
        for (int i = 0; i < outModel.parts.size(); ++i) {
            nameToIdx.insert(outModel.parts.at(i).name.trimmed().toLower(), i);
        }

        // Track locked translation axes per part to detect contradictory mates
        struct PartLock { bool locked[3] = {false, false, false}; QString reason[3]; };
        QList<PartLock> locks(outModel.parts.size());

        auto parseFaceRef = [](const QString &raw, int &axisOut, int &sideOut) -> bool {
            // sideOut: +1 for max face (right/back/top), -1 for min face (left/front/bottom), 0 for axis center
            const QString s = raw.trimmed().toLower();
            if (s == QLatin1String("top") || s == QLatin1String("+z") || s == QLatin1String("z_max")) { axisOut = 2; sideOut = +1; return true; }
            if (s == QLatin1String("bottom") || s == QLatin1String("-z") || s == QLatin1String("z_min")) { axisOut = 2; sideOut = -1; return true; }
            if (s == QLatin1String("right") || s == QLatin1String("+x") || s == QLatin1String("x_max")) { axisOut = 0; sideOut = +1; return true; }
            if (s == QLatin1String("left") || s == QLatin1String("-x") || s == QLatin1String("x_min")) { axisOut = 0; sideOut = -1; return true; }
            if (s == QLatin1String("back") || s == QLatin1String("+y") || s == QLatin1String("y_max")) { axisOut = 1; sideOut = +1; return true; }
            if (s == QLatin1String("front") || s == QLatin1String("-y") || s == QLatin1String("y_min")) { axisOut = 1; sideOut = -1; return true; }
            if (s == QLatin1String("axis_x") || s == QLatin1String("x") || s == QLatin1String("center_x")) { axisOut = 0; sideOut = 0; return true; }
            if (s == QLatin1String("axis_y") || s == QLatin1String("y") || s == QLatin1String("center_y")) { axisOut = 1; sideOut = 0; return true; }
            if (s == QLatin1String("axis_z") || s == QLatin1String("z") || s == QLatin1String("center_z")) { axisOut = 2; sideOut = 0; return true; }
            return false;
        };

        auto faceCoord = [](const AiParametric3dPartMesh &p, int axis, int side) -> double {
            if (side > 0) return p.bboxMax[axis];
            if (side < 0) return p.bboxMin[axis];
            return 0.5 * (p.bboxMin[axis] + p.bboxMax[axis]);
        };

        auto translatePart = [](AiParametric3dPartMesh &p, double dx, double dy, double dz) {
            if (std::abs(dx) < 1e-12 && std::abs(dy) < 1e-12 && std::abs(dz) < 1e-12) return;
            for (Vec3 &v : p.vertices) {
                v.x += dx;
                v.y += dy;
                v.z += dz;
            }
            p.bboxMin[0] += dx; p.bboxMax[0] += dx;
            p.bboxMin[1] += dy; p.bboxMax[1] += dy;
            p.bboxMin[2] += dz; p.bboxMax[2] += dz;
            p.centerOfMassMm[0] += dx;
            p.centerOfMassMm[1] += dy;
            p.centerOfMassMm[2] += dz;
        };

        auto axisChar = [](int a) -> QString {
            return a == 0 ? QStringLiteral("X") : (a == 1 ? QStringLiteral("Y") : QStringLiteral("Z"));
        };

        for (int mi = 0; mi < matesArr.size(); ++mi) {
            if (!matesArr.at(mi).isObject()) {
                if (errOut) *errOut = QStringLiteral("mates[%1] must be a JSON object.").arg(mi);
                return false;
            }
            const QJsonObject mo = matesArr.at(mi).toObject();
            const QString mType = mo.value(QStringLiteral("type")).toString().trimmed().toLower();
            // Anchor part ("target" / "part_a" / "anchor") and movable part ("part" / "part_b" / "moving")
            const QString targetName = mo.value(QStringLiteral("target")).toString(
                mo.value(QStringLiteral("part_a")).toString(
                    mo.value(QStringLiteral("anchor")).toString())).trimmed();
            const QString partName = mo.value(QStringLiteral("part")).toString(
                mo.value(QStringLiteral("part_b")).toString(
                    mo.value(QStringLiteral("moving")).toString())).trimmed();

            const int tIdx = nameToIdx.value(targetName.toLower(), -1);
            const int pIdx = nameToIdx.value(partName.toLower(), -1);
            if (tIdx < 0 || pIdx < 0) {
                if (errOut) {
                    *errOut = QStringLiteral("mates[%1] (%2): unknown part name (target='%3', part='%4').")
                                  .arg(mi).arg(mType, targetName, partName);
                }
                return false;
            }
            if (tIdx == pIdx) {
                if (errOut) *errOut = QStringLiteral("mates[%1]: cannot mate part '%2' with itself.").arg(mi).arg(partName);
                return false;
            }

            const AiParametric3dPartMesh &anchor = outModel.parts.at(tIdx);
            AiParametric3dPartMesh &moving = outModel.parts[pIdx];
            const double offsetMm = mo.value(QStringLiteral("offset_mm")).toDouble(
                mo.value(QStringLiteral("distance_mm")).toDouble(0.0));
            if (!std::isfinite(offsetMm)) {
                if (errOut) *errOut = QStringLiteral("mates[%1]: non-finite offset_mm/distance_mm.").arg(mi);
                return false;
            }

            double delta[3] = {0.0, 0.0, 0.0};
            bool constrained[3] = {false, false, false};

            if (mType == QLatin1String("coaxial")) {
                const QString axStr = mo.value(QStringLiteral("axis")).toString(
                    mo.value(QStringLiteral("face")).toString(QStringLiteral("axis_z"))).trimmed();
                int mainAx = 2, sideTmp = 0;
                if (!parseFaceRef(axStr, mainAx, sideTmp)) {
                    if (errOut) *errOut = QStringLiteral("mates[%1] coaxial: invalid axis '%2'.").arg(mi).arg(axStr);
                    return false;
                }
                for (int a = 0; a < 3; ++a) {
                    if (a == mainAx) continue;
                    const double targetC = 0.5 * (anchor.bboxMin[a] + anchor.bboxMax[a]);
                    const double movingC = 0.5 * (moving.bboxMin[a] + moving.bboxMax[a]);
                    delta[a] = targetC - movingC;
                    constrained[a] = true;
                }
                if (std::abs(offsetMm) > 1e-9) {
                    const double targetC = 0.5 * (anchor.bboxMin[mainAx] + anchor.bboxMax[mainAx]);
                    const double movingC = 0.5 * (moving.bboxMin[mainAx] + moving.bboxMax[mainAx]);
                    delta[mainAx] = (targetC + offsetMm) - movingC;
                    constrained[mainAx] = true;
                }
            } else if (mType == QLatin1String("coincident_plane") || mType == QLatin1String("coincident") ||
                       mType == QLatin1String("distance")) {
                const QString tFaceStr = mo.value(QStringLiteral("target_face")).toString(
                    mo.value(QStringLiteral("face_a")).toString(
                        mo.value(QStringLiteral("target_plane")).toString())).trimmed();
                const QString pFaceStr = mo.value(QStringLiteral("part_face")).toString(
                    mo.value(QStringLiteral("face_b")).toString(
                        mo.value(QStringLiteral("face")).toString(
                            mo.value(QStringLiteral("plane")).toString()))).trimmed();
                int tAx = 2, tSide = +1;
                int pAx = 2, pSide = -1;
                if (!parseFaceRef(tFaceStr, tAx, tSide) || !parseFaceRef(pFaceStr, pAx, pSide)) {
                    if (errOut) {
                        *errOut = QStringLiteral("mates[%1] (%2): invalid face specification (target_face='%3', part_face='%4').")
                                      .arg(mi).arg(mType, tFaceStr, pFaceStr);
                    }
                    return false;
                }
                if (tAx != pAx) {
                    if (errOut) {
                        *errOut = QStringLiteral("mates[%1] (%2): incompatible non-parallel faces '%3' (%4) and '%5' (%6).")
                                      .arg(mi).arg(mType, tFaceStr, axisChar(tAx), pFaceStr, axisChar(pAx));
                    }
                    return false;
                }
                // Positive distance/offset moves outward along anchor face normal (or +axis if center plane)
                const double dirSign = (tSide != 0) ? static_cast<double>(tSide) : 1.0;
                const double targetCoord = faceCoord(anchor, tAx, tSide) + dirSign * offsetMm;
                const double movingCoord = faceCoord(moving, pAx, pSide);
                delta[tAx] = targetCoord - movingCoord;
                constrained[tAx] = true;
            } else if (mType == QLatin1String("align_axes") || mType == QLatin1String("align")) {
                const QString axStr = mo.value(QStringLiteral("axis")).toString(
                    mo.value(QStringLiteral("part_face")).toString(
                        mo.value(QStringLiteral("face")).toString(QStringLiteral("axis_z")))).trimmed();
                int ax = 2, sideTmp = 0;
                if (!parseFaceRef(axStr, ax, sideTmp)) {
                    if (errOut) *errOut = QStringLiteral("mates[%1] align_axes: invalid axis '%2'.").arg(mi).arg(axStr);
                    return false;
                }
                const double targetC = 0.5 * (anchor.bboxMin[ax] + anchor.bboxMax[ax]) + offsetMm;
                const double movingC = 0.5 * (moving.bboxMin[ax] + moving.bboxMax[ax]);
                delta[ax] = targetC - movingC;
                constrained[ax] = true;
            } else {
                if (errOut) {
                    *errOut = QStringLiteral("mates[%1]: unsupported mate type '%2' (supported: coaxial, coincident_plane, distance, align_axes).")
                                  .arg(mi).arg(mType);
                }
                return false;
            }

            // Conflict / contradiction check against previously locked axes of the same movable part
            for (int a = 0; a < 3; ++a) {
                if (!constrained[a]) continue;
                if (locks[pIdx].locked[a] && std::abs(delta[a]) > 1e-3) {
                    if (errOut) {
                        *errOut = QStringLiteral("Conflicting mate[%1] (%2) on part '%3': axis %4 already locked by %5 (contradiction delta=%6 mm).")
                                      .arg(mi).arg(mType, moving.name, axisChar(a), locks[pIdx].reason[a])
                                      .arg(delta[a], 0, 'f', 3);
                    }
                    return false;
                }
            }

            translatePart(moving, delta[0], delta[1], delta[2]);
            for (int a = 0; a < 3; ++a) {
                if (constrained[a] && !locks[pIdx].locked[a]) {
                    locks[pIdx].locked[a] = true;
                    locks[pIdx].reason[a] = QStringLiteral("mates[%1](%2->%3)").arg(mi).arg(mType, anchor.name);
                }
            }

            outModel.appliedMates.append(QJsonObject{
                {QStringLiteral("index"), mi},
                {QStringLiteral("type"), mType},
                {QStringLiteral("target"), anchor.name},
                {QStringLiteral("part"), moving.name},
                {QStringLiteral("offset_mm"), offsetMm},
                {QStringLiteral("applied_delta_mm"), QJsonArray{
                    std::round(delta[0] * 1000.0) * 0.001,
                    std::round(delta[1] * 1000.0) * 0.001,
                    std::round(delta[2] * 1000.0) * 0.001}}
            });
        }
    }

    recomputeModelMassProperties(outModel);
    return true;
}

bool AiParametric3dEngine::exportIfc4(const AiParametric3dModel &model,
                                      const QString &outputIfcPath,
                                      QString *errOut)
{
    if (model.parts.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Cannot export empty 3D model to IFC4.");
        return false;
    }
    const QFileInfo fi(outputIfcPath);
    QDir().mkpath(fi.absolutePath());

    int nextId = 1;
    QStringList lines;
    auto add = [&](const QString &expr) -> int {
        const int id = nextId++;
        lines.append(QStringLiteral("#%1=%2;").arg(id).arg(expr));
        return id;
    };

    const int origin = add(QStringLiteral("IFCCARTESIANPOINT((0.,0.,0.))"));
    const int dirZ = add(QStringLiteral("IFCDIRECTION((0.,0.,1.))"));
    const int dirX = add(QStringLiteral("IFCDIRECTION((1.,0.,0.))"));
    const int worldAx = add(QStringLiteral("IFCAXIS2PLACEMENT3D(#%1,#%2,#%3)").arg(origin).arg(dirZ).arg(dirX));
    const int ctx = add(QStringLiteral("IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-05,#%1,$)").arg(worldAx));
    const int subCtx = add(QStringLiteral("IFCGEOMETRICREPRESENTATIONSUBCONTEXT('Body','Model',*,*,*,*,#%1,$,.MODEL_VIEW.,$)").arg(ctx));

    const int uLen = add(QStringLiteral("IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.)"));
    const int uArea = add(QStringLiteral("IFCSIUNIT(*,.AREAUNIT.,$,.SQUARE_METRE.)"));
    const int uVol = add(QStringLiteral("IFCSIUNIT(*,.VOLUMEUNIT.,$,.CUBIC_METRE.)"));
    const int uAng = add(QStringLiteral("IFCSIUNIT(*,.PLANEANGLEUNIT.,$,.RADIAN.)"));
    const int units = add(QStringLiteral("IFCUNITASSIGNMENT((#%1,#%2,#%3,#%4))").arg(uLen).arg(uArea).arg(uVol).arg(uAng));

    const int person = add(QStringLiteral("IFCPERSON($,'AiCore',$,$,$,$,$,$)"));
    const int org = add(QStringLiteral("IFCORGANIZATION($,'AiCore Parametric 3D',$,$,$)"));
    const int po = add(QStringLiteral("IFCPERSONANDORGANIZATION(#%1,#%2,$)").arg(person).arg(org));
    const int app = add(QStringLiteral("IFCAPPLICATION(#%1,'1.0','AiParametric3dEngine','AiCore3D')").arg(org));
    const int oh = add(QStringLiteral("IFCOWNERHISTORY(#%1,#%2,$,.NOCHANGE.,$,$,$,0)").arg(po).arg(app));

    const int proj = add(QStringLiteral("IFCPROJECT('%1',#%2,'%3',$,$,$,$,(#%4),#%5)")
                             .arg(makeIfcGlobalId()).arg(oh).arg(stepEsc(model.modelName)).arg(ctx).arg(units));
    const int sitePlace = add(QStringLiteral("IFCLOCALPLACEMENT($,#%1)").arg(worldAx));
    const int site = add(QStringLiteral("IFCSITE('%1',#%2,'Site',$,$,#%3,$,$,.ELEMENT.,$,$,$,$,$)")
                             .arg(makeIfcGlobalId()).arg(oh).arg(sitePlace));
    const int bldgPlace = add(QStringLiteral("IFCLOCALPLACEMENT(#%1,#%2)").arg(sitePlace).arg(worldAx));
    const int bldg = add(QStringLiteral("IFCBUILDING('%1',#%2,'%3',$,$,#%4,$,$,.ELEMENT.,$,$,$)")
                             .arg(makeIfcGlobalId()).arg(oh).arg(stepEsc(model.modelName)).arg(bldgPlace));
    const int storeyPlace = add(QStringLiteral("IFCLOCALPLACEMENT(#%1,#%2)").arg(bldgPlace).arg(worldAx));
    const int storey = add(QStringLiteral("IFCBUILDINGSTOREY('%1',#%2,'Level 0',$,$,#%3,$,$,.ELEMENT.,0.)")
                               .arg(makeIfcGlobalId()).arg(oh).arg(storeyPlace));

    add(QStringLiteral("IFCRELAGGREGATES('%1',#%2,$,$,#%3,(#%4))").arg(makeIfcGlobalId()).arg(oh).arg(proj).arg(site));
    add(QStringLiteral("IFCRELAGGREGATES('%1',#%2,$,$,#%3,(#%4))").arg(makeIfcGlobalId()).arg(oh).arg(site).arg(bldg));
    add(QStringLiteral("IFCRELAGGREGATES('%1',#%2,$,$,#%3,(#%4))").arg(makeIfcGlobalId()).arg(oh).arg(bldg).arg(storey));

    QStringList partRefs;
    for (const AiParametric3dPartMesh &pm : model.parts) {
        QStringList ptTuples;
        ptTuples.reserve(pm.vertices.size());
        for (const Vec3 &v : pm.vertices) {
            ptTuples.append(QStringLiteral("(%1,%2,%3)").arg(fmtStepReal(v.x), fmtStepReal(v.y), fmtStepReal(v.z)));
        }
        const int ptList = add(QStringLiteral("IFCCARTESIANPOINTLIST3D((%1))").arg(ptTuples.join(QLatin1Char(','))));

        QStringList triTuples;
        triTuples.reserve(pm.triangles.size());
        for (const auto &t : pm.triangles) {
            triTuples.append(QStringLiteral("(%1,%2,%3)").arg(t[0] + 1).arg(t[1] + 1).arg(t[2] + 1));
        }
        const int tfs = add(QStringLiteral("IFCTRIANGULATEDFACESET(#%1,$,.T.,(%2),$)")
                                .arg(ptList).arg(triTuples.join(QLatin1Char(','))));

        const QColor col = parsePartColor(pm.colorHex);
        const int rgb = add(QStringLiteral("IFCCOLOURRGB('%1',%2,%3,%4)")
                                .arg(stepEsc(pm.material))
                                .arg(fmtStepReal(col.redF()), fmtStepReal(col.greenF()), fmtStepReal(col.blueF())));
        const int rend = add(QStringLiteral("IFCSURFACESTYLERENDERING(#%1,0.,$,$,$,$,$,$,.NOTDEFINED.)").arg(rgb));
        const int surfStyle = add(QStringLiteral("IFCSURFACESTYLE('%1',.BOTH.,(#%2))").arg(stepEsc(pm.material)).arg(rend));
        add(QStringLiteral("IFCSTYLEDITEM(#%1,(#%2),$)").arg(tfs).arg(surfStyle));

        const int shapeRep = add(QStringLiteral("IFCSHAPEREPRESENTATION(#%1,'Body','Tessellation',(#%2))").arg(subCtx).arg(tfs));
        const int prodShape = add(QStringLiteral("IFCPRODUCTDEFINITIONSHAPE($,$,(#%1))").arg(shapeRep));
        const int elPlace = add(QStringLiteral("IFCLOCALPLACEMENT(#%1,#%2)").arg(storeyPlace).arg(worldAx));

        const int elId = add(QStringLiteral("%1('%2',#%3,'%4','%5',$,#%6,#%7,$,$)")
                                 .arg(pm.ifcClass.isEmpty() ? QStringLiteral("IFCBUILDINGELEMENTPROXY") : pm.ifcClass)
                                 .arg(makeIfcGlobalId())
                                 .arg(oh)
                                 .arg(stepEsc(pm.name))
                                 .arg(stepEsc(pm.material))
                                 .arg(elPlace)
                                 .arg(prodShape));
        partRefs.append(QStringLiteral("#%1").arg(elId));

        const int matId = add(QStringLiteral("IFCMATERIAL('%1',$,$)").arg(stepEsc(pm.material)));
        add(QStringLiteral("IFCRELASSOCIATESMATERIAL('%1',#%2,$,$,(#%3),#%4)")
                .arg(makeIfcGlobalId()).arg(oh).arg(elId).arg(matId));

        const int pMat = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('Material',$,IFCLABEL('%1'),$)").arg(stepEsc(pm.material)));
        const int pVol = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('Volume_mm3',$,IFCREAL(%1),$)").arg(fmtStepReal(pm.volumeMm3)));
        const int pArea = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('SurfaceArea_mm2',$,IFCREAL(%1),$)").arg(fmtStepReal(pm.surfaceAreaMm2)));
        const int pDens = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('Density_kg_m3',$,IFCREAL(%1),$)").arg(fmtStepReal(pm.densityKgM3)));
        const int pMass = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('Mass_kg',$,IFCREAL(%1),$)").arg(fmtStepReal(pm.massKg)));
        const QString bboxTxt = QStringLiteral("%1 x %2 x %3")
                                    .arg(fmtStepReal(pm.bboxMax[0] - pm.bboxMin[0]),
                                         fmtStepReal(pm.bboxMax[1] - pm.bboxMin[1]),
                                         fmtStepReal(pm.bboxMax[2] - pm.bboxMin[2]));
        const int pBbox = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('BBox_mm',$,IFCLABEL('%1'),$)").arg(stepEsc(bboxTxt)));
        const int pset = add(QStringLiteral("IFCPROPERTYSET('%1',#%2,'Pset_Parametric3dGeometry',$,(#%3,#%4,#%5,#%6,#%7,#%8))")
                                 .arg(makeIfcGlobalId()).arg(oh).arg(pMat).arg(pVol).arg(pArea).arg(pDens).arg(pMass).arg(pBbox));
        add(QStringLiteral("IFCRELDEFINESBYPROPERTIES('%1',#%2,$,$,(#%3),#%4)")
                .arg(makeIfcGlobalId()).arg(oh).arg(elId).arg(pset));
    }

    add(QStringLiteral("IFCRELCONTAINEDINSPATIALSTRUCTURE('%1',#%2,$,$,(%3),#%4)")
            .arg(makeIfcGlobalId()).arg(oh).arg(partRefs.join(QLatin1Char(','))).arg(storey));

    QString content;
    content += QStringLiteral("ISO-10303-21;\nHEADER;\n");
    content += QStringLiteral("FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]','AiParametric3dEngine'),'2;1');\n");
    content += QStringLiteral("FILE_NAME('%1','',('AiCore'),('AiCore'),'AiParametric3dEngine','AiCore','');\n").arg(stepEsc(fi.fileName()));
    content += QStringLiteral("FILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n");
    content += lines.join(QLatin1Char('\n'));
    content += QStringLiteral("\nENDSEC;\nEND-ISO-10303-21;\n");

    QSaveFile sf(fi.absoluteFilePath());
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Failed to open IFC output file for writing: %1").arg(fi.absoluteFilePath());
        return false;
    }
    sf.write(content.toUtf8());
    if (!sf.commit()) {
        if (errOut) *errOut = QStringLiteral("Failed to commit IFC output file: %1").arg(fi.absoluteFilePath());
        return false;
    }
    return true;
}

bool AiParametric3dEngine::exportAsciiStl(const AiParametric3dModel &model,
                                          const QString &outputStlPath,
                                          QString *errOut)
{
    if (model.parts.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Cannot export empty 3D model to STL.");
        return false;
    }
    const QFileInfo fi(outputStlPath);
    QDir().mkpath(fi.absolutePath());

    QString solidName = model.modelName;
    solidName.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_]+")), QStringLiteral("_"));
    if (solidName.isEmpty()) solidName = QStringLiteral("model_3d");

    QString out;
    out += QStringLiteral("solid %1\n").arg(solidName);
    for (const AiParametric3dPartMesh &pm : model.parts) {
        for (const auto &t : pm.triangles) {
            const Vec3 &a = pm.vertices.at(t[0]);
            const Vec3 &b = pm.vertices.at(t[1]);
            const Vec3 &c = pm.vertices.at(t[2]);
            Vec3 n = vCross(vSub(b, a), vSub(c, a));
            const double len = vLen(n);
            if (len > 1e-12) {
                n.x /= len; n.y /= len; n.z /= len;
            } else {
                n = {0.0, 0.0, 1.0};
            }
            out += QStringLiteral("  facet normal %1 %2 %3\n    outer loop\n")
                       .arg(n.x, 0, 'g', 7).arg(n.y, 0, 'g', 7).arg(n.z, 0, 'g', 7);
            out += QStringLiteral("      vertex %1 %2 %3\n").arg(a.x, 0, 'g', 7).arg(a.y, 0, 'g', 7).arg(a.z, 0, 'g', 7);
            out += QStringLiteral("      vertex %1 %2 %3\n").arg(b.x, 0, 'g', 7).arg(b.y, 0, 'g', 7).arg(b.z, 0, 'g', 7);
            out += QStringLiteral("      vertex %1 %2 %3\n").arg(c.x, 0, 'g', 7).arg(c.y, 0, 'g', 7).arg(c.z, 0, 'g', 7);
            out += QStringLiteral("    endloop\n  endfacet\n");
        }
    }
    out += QStringLiteral("endsolid %1\n").arg(solidName);

    QSaveFile sf(fi.absoluteFilePath());
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Failed to open STL output file for writing: %1").arg(fi.absoluteFilePath());
        return false;
    }
    sf.write(out.toUtf8());
    if (!sf.commit()) {
        if (errOut) *errOut = QStringLiteral("Failed to commit STL output file: %1").arg(fi.absoluteFilePath());
        return false;
    }
    return true;
}

bool AiParametric3dEngine::exportObj(const AiParametric3dModel &model,
                                     const QString &outputObjPath,
                                     QString *errOut)
{
    if (model.parts.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Cannot export empty 3D model to OBJ.");
        return false;
    }
    const QFileInfo fi(outputObjPath);
    QDir().mkpath(fi.absolutePath());

    QString out;
    out += QStringLiteral("# Exported by AiParametric3dEngine (units: mm)\n");
    int vOffset = 1;
    for (const AiParametric3dPartMesh &pm : model.parts) {
        QString objName = pm.name;
        objName.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral("_"));
        out += QStringLiteral("o %1\n").arg(objName);
        for (const Vec3 &v : pm.vertices) {
            out += QStringLiteral("v %1 %2 %3\n")
                       .arg(v.x, 0, 'f', 4).arg(v.y, 0, 'f', 4).arg(v.z, 0, 'f', 4);
        }
        for (const auto &t : pm.triangles) {
            out += QStringLiteral("f %1 %2 %3\n")
                       .arg(vOffset + t[0]).arg(vOffset + t[1]).arg(vOffset + t[2]);
        }
        vOffset += pm.vertices.size();
    }

    QSaveFile sf(fi.absoluteFilePath());
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Failed to open OBJ output file for writing: %1").arg(fi.absoluteFilePath());
        return false;
    }
    sf.write(out.toUtf8());
    if (!sf.commit()) {
        if (errOut) *errOut = QStringLiteral("Failed to commit OBJ output file: %1").arg(fi.absoluteFilePath());
        return false;
    }
    return true;
}
