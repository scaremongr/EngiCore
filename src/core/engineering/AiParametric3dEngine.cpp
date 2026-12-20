#include "engineering/AiParametric3dEngine.h"

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <limits>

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

void computeMeshMetrics(AiParametric3dPartMesh &mesh)
{
    if (mesh.vertices.isEmpty()) {
        mesh.volumeMm3 = 0.0;
        mesh.surfaceAreaMm2 = 0.0;
        for (int k = 0; k < 3; ++k) { mesh.bboxMin[k] = 0.0; mesh.bboxMax[k] = 0.0; }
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

    double areaSum = 0.0;
    double signedSum6 = 0.0;
    for (const auto &t : mesh.triangles) {
        const Vec3 &v0 = mesh.vertices.at(t[0]);
        const Vec3 &v1 = mesh.vertices.at(t[1]);
        const Vec3 &v2 = mesh.vertices.at(t[2]);
        areaSum += 0.5 * vLen(vCross(vSub(v1, v0), vSub(v2, v0)));
        signedSum6 += vDot(v0, vCross(v1, v2));
    }
    mesh.surfaceAreaMm2 = areaSum;
    mesh.volumeMm3 = std::abs(signedSum6) / 6.0;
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

} // namespace

QJsonObject AiParametric3dModel::toSummaryJson() const
{
    QJsonArray partsArr;
    for (const AiParametric3dPartMesh &p : parts) {
        partsArr.append(QJsonObject{
            {QStringLiteral("name"), p.name},
            {QStringLiteral("material"), p.material},
            {QStringLiteral("color"), p.colorHex},
            {QStringLiteral("ifc_class"), p.ifcClass},
            {QStringLiteral("vertices_count"), p.vertices.size()},
            {QStringLiteral("triangles_count"), p.triangles.size()},
            {QStringLiteral("volume_mm3"), std::round(p.volumeMm3 * 100.0) * 0.01},
            {QStringLiteral("surface_area_mm2"), std::round(p.surfaceAreaMm2 * 100.0) * 0.01},
            {QStringLiteral("bbox_min_mm"), QJsonArray{p.bboxMin[0], p.bboxMin[1], p.bboxMin[2]}},
            {QStringLiteral("bbox_max_mm"), QJsonArray{p.bboxMax[0], p.bboxMax[1], p.bboxMax[2]}}
        });
    }
    return QJsonObject{
        {QStringLiteral("model_name"), modelName},
        {QStringLiteral("parts_count"), parts.size()},
        {QStringLiteral("parts"), partsArr},
        {QStringLiteral("total_triangles"), totalTriangles},
        {QStringLiteral("volume_mm3"), std::round(totalVolumeMm3 * 100.0) * 0.01},
        {QStringLiteral("surface_area_mm2"), std::round(totalAreaMm2 * 100.0) * 0.01},
        {QStringLiteral("bbox_mm"), QJsonArray{
            std::round((bboxMax[0] - bboxMin[0]) * 1000.0) * 0.001,
            std::round((bboxMax[1] - bboxMin[1]) * 1000.0) * 0.001,
            std::round((bboxMax[2] - bboxMin[2]) * 1000.0) * 0.001
        }},
        {QStringLiteral("bbox_min_mm"), QJsonArray{bboxMin[0], bboxMin[1], bboxMin[2]}},
        {QStringLiteral("bbox_max_mm"), QJsonArray{bboxMax[0], bboxMax[1], bboxMax[2]}}
    };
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

    bool hasBounds = false;
    for (int i = 0; i < partsArr.size(); ++i) {
        if (!partsArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("parts[%1] must be a JSON object.").arg(i);
            return false;
        }
        const QJsonObject po = partsArr.at(i).toObject();
        const QString pType = po.value(QStringLiteral("type")).toString().trimmed().toLower();
        AiParametric3dPartMesh pm;
        pm.name = po.value(QStringLiteral("name")).toString(QStringLiteral("Part_%1").arg(i + 1)).trimmed();
        if (pm.name.isEmpty()) pm.name = QStringLiteral("Part_%1").arg(i + 1);
        pm.material = po.value(QStringLiteral("material")).toString(QStringLiteral("Default")).trimmed();
        pm.colorHex = po.value(QStringLiteral("color")).toString(QStringLiteral("#8A96A3")).trimmed();
        pm.ifcClass = po.value(QStringLiteral("ifc_class")).toString(QStringLiteral("IFCBUILDINGELEMENTPROXY")).trimmed().toUpper();
        if (!pm.ifcClass.startsWith(QLatin1String("IFC"))) {
            pm.ifcClass = QStringLiteral("IFCBUILDINGELEMENTPROXY");
        }

        bool ok = false;
        QString partErr;
        if (pType == QLatin1String("box")) ok = buildBoxPrimitive(po, pm, &partErr);
        else if (pType == QLatin1String("cylinder")) ok = buildCylinderOrFrustum(po, false, pm, &partErr);
        else if (pType == QLatin1String("cone") || pType == QLatin1String("frustum")) ok = buildCylinderOrFrustum(po, true, pm, &partErr);
        else if (pType == QLatin1String("sphere")) ok = buildSpherePrimitive(po, pm, &partErr);
        else if (pType == QLatin1String("extrude")) ok = buildExtrudePrimitive(po, pm, &partErr);
        else if (pType == QLatin1String("loft")) ok = buildLoftPrimitive(po, pm, &partErr);
        else if (pType == QLatin1String("revolve")) ok = buildRevolvePrimitive(po, pm, &partErr);
        else if (pType == QLatin1String("mesh")) ok = buildMeshPrimitive(po, pm, &partErr);
        else {
            partErr = QStringLiteral("Unsupported primitive type '%1' (supported: box, cylinder, cone, frustum, sphere, extrude, loft, revolve, mesh).").arg(pType);
        }
        if (!ok) {
            if (errOut) *errOut = QStringLiteral("parts[%1] ('%2'): %3").arg(i).arg(pm.name, partErr);
            return false;
        }

        applyPartTransforms(po, pm);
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
        if (!hasBounds) {
            for (int k = 0; k < 3; ++k) { outModel.bboxMin[k] = pm.bboxMin[k]; outModel.bboxMax[k] = pm.bboxMax[k]; }
            hasBounds = true;
        } else {
            for (int k = 0; k < 3; ++k) {
                outModel.bboxMin[k] = std::min(outModel.bboxMin[k], pm.bboxMin[k]);
                outModel.bboxMax[k] = std::max(outModel.bboxMax[k], pm.bboxMax[k]);
            }
        }
        outModel.totalVolumeMm3 += pm.volumeMm3;
        outModel.totalAreaMm2 += pm.surfaceAreaMm2;
        outModel.totalTriangles += pm.triangles.size();
        outModel.parts.append(pm);
    }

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
        const QString bboxTxt = QStringLiteral("%1 x %2 x %3")
                                    .arg(fmtStepReal(pm.bboxMax[0] - pm.bboxMin[0]),
                                         fmtStepReal(pm.bboxMax[1] - pm.bboxMin[1]),
                                         fmtStepReal(pm.bboxMax[2] - pm.bboxMin[2]));
        const int pBbox = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('BBox_mm',$,IFCLABEL('%1'),$)").arg(stepEsc(bboxTxt)));
        const int pset = add(QStringLiteral("IFCPROPERTYSET('%1',#%2,'Pset_Parametric3dGeometry',$,(#%3,#%4,#%5,#%6))")
                                 .arg(makeIfcGlobalId()).arg(oh).arg(pMat).arg(pVol).arg(pArea).arg(pBbox));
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
