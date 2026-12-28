#include "engineering/AiParametric3dEngine.h"
#include "../AiFileBoundaryPolicy.h"

#include "AiToolCancellation.h"
#include "engineering/AiCalcInputReader.h"
#include "engineering/AiSolidMeshKernel.h"

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr double kPi = 3.14159265358979323846;
using AiSolidMesh::Mesh;
using AiSolidMesh::Vec2;
using Vec3 = AiParametric3dVec3;
using Poly = std::vector<Vec2>;

constexpr int kDefaultSegments = 64;      // 0.16 % less volume than the true cylinder
constexpr int kMaxSegments = 720;
constexpr int kMaxInstances = 10000;
constexpr int kMaxTriangles = 4000000;

bool fail(QString *errOut, const QString &text)
{
    if (errOut) *errOut = text;
    return false;
}

bool isFiniteVec3(const Vec3 &v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

Mesh toMesh(const AiParametric3dPartMesh &p)
{
    Mesh m;
    m.v.assign(p.vertices.begin(), p.vertices.end());
    m.t.assign(p.triangles.begin(), p.triangles.end());
    return m;
}
void setMesh(AiParametric3dPartMesh &p, const Mesh &m)
{
    p.vertices = QList<Vec3>(m.v.begin(), m.v.end());
    p.triangles = QList<std::array<int, 3>>(m.t.begin(), m.t.end());
}

// ------------------------------------------------------------------------------------------------------------ input

/// A field that is present but unreadable is an error: building with a default instead would give a wrong part.
bool readNumber(const QJsonValue &v, double &out)
{
    const AiCalcInput::ParsedNumber n = AiCalcInput::parseNumber(v);
    if (n.status != AiCalcInput::ParsedNumber::Ok || !std::isfinite(n.value)) return false;
    const QString unit = n.suffix.trimmed().toLower();
    if (!unit.isEmpty() && unit != QStringLiteral("мм") && unit != QLatin1String("mm") && unit != QStringLiteral("°") && unit != QLatin1String("deg")) return false;
    out = n.value;
    return true;
}
bool isAbsent(const QJsonValue &v) { return v.isUndefined() || v.isNull(); }

bool numberField(const QJsonObject &o, const char *key, double &out, QString *errOut)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (isAbsent(v)) return true;
    if (readNumber(v, out)) return true;
    return fail(errOut, QStringLiteral("поле '%1' не является числом в миллиметрах или градусах: %2.").arg(QLatin1String(key), v.toVariant().toString()));
}
bool vectorField(const QJsonObject &o, const char *key, Vec3 &out, QString *errOut)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (isAbsent(v)) return true;
    const QJsonArray a = v.toArray();
    double c[3];
    if (a.size() != 3 || !readNumber(a.at(0), c[0]) || !readNumber(a.at(1), c[1]) || !readNumber(a.at(2), c[2]))
        return fail(errOut, QStringLiteral("поле '%1' должно быть массивом из трёх чисел [x, y, z].").arg(QLatin1String(key)));
    out = {c[0], c[1], c[2]};
    return true;
}
bool segmentsField(const QJsonObject &o, const char *key, int &out, QString *errOut)
{
    double v = out;
    if (!numberField(o, key, v, errOut)) return false;
    if (v < 3.0 || v > kMaxSegments || v != std::floor(v))
        return fail(errOut, QStringLiteral("'%1' = %2: нужно целое число от 3 до %3.").arg(QLatin1String(key)).arg(v).arg(kMaxSegments));
    out = int(v);
    return true;
}
bool parsePoints2d(const QJsonValue &val, const QString &what, Poly &out, QString *errOut)
{
    out.clear();
    const QJsonArray arr = val.toArray();
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonArray p = arr.at(i).toArray();
        Vec2 q;
        if (p.size() < 2 || !readNumber(p.at(0), q.x) || !readNumber(p.at(1), q.y))
            return fail(errOut, QStringLiteral("%1: точка %2 не читается, нужна пара чисел.").arg(what).arg(i + 1));
        out.push_back(q);
    }
    if (out.empty()) return fail(errOut, QStringLiteral("%1 requires a non-empty array of [x, y] points.").arg(what));
    return true;
}

/// Accepts x, +x, -x, axis_x and a vector.
bool parseAxis(const QJsonValue &val, Vec3 &out, QString *errOut)
{
    if (isAbsent(val)) return true;
    if (val.isString()) {
        QString s = val.toString().trimmed().toLower();
        if (s.startsWith(QLatin1String("axis_"))) s = s.mid(5);
        const double sign = s.startsWith(QLatin1Char('-')) ? -1.0 : 1.0;
        if (s.startsWith(QLatin1Char('-')) || s.startsWith(QLatin1Char('+'))) s = s.mid(1);
        if (s == QLatin1String("x")) { out = {sign, 0.0, 0.0}; return true; }
        if (s == QLatin1String("y")) { out = {0.0, sign, 0.0}; return true; }
        if (s == QLatin1String("z")) { out = {0.0, 0.0, sign}; return true; }
    } else {
        const QJsonArray a = val.toArray();
        double c[3];
        if (a.size() == 3 && readNumber(a.at(0), c[0]) && readNumber(a.at(1), c[1]) && readNumber(a.at(2), c[2])
            && std::hypot(c[0], c[1], c[2]) > 1e-12) {
            out = AiSolidMesh::normalized({c[0], c[1], c[2]});
            return true;
        }
    }
    return fail(errOut, QStringLiteral("неизвестная ось '%1': допустимы x, y, z, -x, -y, -z, axis_x, axis_y, axis_z или вектор [x, y, z].")
                            .arg(val.isString() ? val.toString() : QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact))));
}
/// Axis of an extrusion or loft: 0, 1 or 2.
bool parseMainAxis(const QJsonObject &o, int &axis, QString *errOut)
{
    Vec3 d{0.0, 0.0, 1.0};
    if (!parseAxis(o.value(QStringLiteral("axis")), d, errOut)) return false;
    axis = d.x == 1.0 ? 0 : (d.y == 1.0 ? 1 : (d.z == 1.0 ? 2 : -1));
    if (axis < 0) return fail(errOut, QStringLiteral("axis: для этого тела допустимы только x, y или z."));
    return true;
}

// -------------------------------------------------------------------------------------------------------- profiles

Poly withoutRepeats(const Poly &raw)
{
    double size = 0.0;
    for (const Vec2 &p : raw) size = std::max({size, std::abs(p.x - raw[0].x), std::abs(p.y - raw[0].y)});
    const double eps = std::min(1e-6, 1e-7 * size);
    Poly out;
    for (const Vec2 &p : raw)
        if (out.empty() || std::hypot(p.x - out.back().x, p.y - out.back().y) > eps) out.push_back(p);
    while (out.size() >= 2 && std::hypot(out.front().x - out.back().x, out.front().y - out.back().y) <= eps) out.pop_back();
    return out;
}

Vec2 centroid(const Poly &p)
{
    double a = 0.0, x = 0.0, y = 0.0;
    for (size_t i = 0; i < p.size(); ++i) {
        const Vec2 &q = p[i], &r = p[(i + 1) % p.size()];
        const double qx = q.x - p[0].x, qy = q.y - p[0].y, rx = r.x - p[0].x, ry = r.y - p[0].y;
        const double w = qx * ry - rx * qy;
        a += w;
        x += (qx + rx) * w;
        y += (qy + ry) * w;
    }
    return a != 0.0 ? Vec2{p[0].x + x / (3.0 * a), p[0].y + y / (3.0 * a)} : p[0];
}

/// Rounds the corners of a counter-clockwise polygon. arcLength returns the summed length of the arcs.
Poly roundCorners(const Poly &p, double radius, double &arcLength, bool &reduced)
{
    const size_t n = p.size();
    std::vector<double> tangent(n, 0.0), half(n, 0.0), scale(n, 1.0);
    for (size_t i = 0; i < n; ++i) {
        const Vec2 &a = p[(i + n - 1) % n], &b = p[i], &c = p[(i + 1) % n];
        const double x1 = a.x - b.x, y1 = a.y - b.y, x2 = c.x - b.x, y2 = c.y - b.y;
        half[i] = 0.5 * std::abs(std::atan2(x1 * y2 - y1 * x2, x1 * x2 + y1 * y2));
        if (half[i] < 0.5 * kPi - 0.01 && half[i] > 0.01) tangent[i] = radius / std::tan(half[i]);
    }
    for (size_t i = 0; i < n; ++i) {
        const size_t j = (i + 1) % n;
        const double len = std::hypot(p[j].x - p[i].x, p[j].y - p[i].y), need = tangent[i] + tangent[j];
        if (need <= len * (1.0 + 1e-9)) continue;
        reduced = true;
        scale[i] = std::min(scale[i], len / need);
        scale[j] = std::min(scale[j], len / need);
    }
    Poly out;
    for (size_t i = 0; i < n; ++i) {
        const Vec2 &b = p[i];
        const double t = tangent[i] * scale[i];
        if (t <= 0.0) {
            out.push_back(b);
            continue;
        }
        const Vec2 &a = p[(i + n - 1) % n], &c = p[(i + 1) % n];
        const double l1 = std::hypot(a.x - b.x, a.y - b.y), l2 = std::hypot(c.x - b.x, c.y - b.y);
        const Vec2 u1{(a.x - b.x) / l1, (a.y - b.y) / l1}, u2{(c.x - b.x) / l2, (c.y - b.y) / l2};
        const double r = radius * scale[i];
        const double bl = std::hypot(u1.x + u2.x, u1.y + u2.y), cd = r / std::sin(half[i]);
        const Vec2 o{b.x + (u1.x + u2.x) / bl * cd, b.y + (u1.y + u2.y) / bl * cd};
        const double a1 = std::atan2(b.y + u1.y * t - o.y, b.x + u1.x * t - o.x);
        const double a2 = std::atan2(b.y + u2.y * t - o.y, b.x + u2.x * t - o.x);
        const double turn = std::remainder(a2 - a1, 2.0 * kPi);
        const int steps = std::max(2, int(std::ceil(std::abs(turn) * kDefaultSegments / (2.0 * kPi) - 1e-9)));
        for (int s = 0; s <= steps; ++s) {
            const double ang = a1 + turn * s / steps;
            out.push_back({o.x + r * std::cos(ang), o.y + r * std::sin(ang)});
        }
        arcLength += r * std::abs(turn);
    }
    return withoutRepeats(out);
}

/// Moves every side of a counter-clockwise polygon inwards by d; the corner count stays the same.
bool insetPolygon(const Poly &p, double d, Poly &out)
{
    const size_t n = p.size();
    out.assign(n, {});
    for (size_t i = 0; i < n; ++i) {
        const Vec2 &a = p[(i + n - 1) % n], &b = p[i], &c = p[(i + 1) % n];
        const double l1 = std::hypot(b.x - a.x, b.y - a.y), l2 = std::hypot(c.x - b.x, c.y - b.y);
        const Vec2 n1{-(b.y - a.y) / l1, (b.x - a.x) / l1}, n2{-(c.y - b.y) / l2, (c.x - b.x) / l2};
        const double k = 1.0 + n1.x * n2.x + n1.y * n2.y;
        if (k < 1e-6) return false;
        out[i] = {b.x + (n1.x + n2.x) * d / k, b.y + (n1.y + n2.y) * d / k};
    }
    for (size_t i = 0; i < n; ++i) {
        const size_t j = (i + 1) % n;
        if ((out[j].x - out[i].x) * (p[j].x - p[i].x) + (out[j].y - out[i].y) * (p[j].y - p[i].y) <= 0.0) return false;
    }
    return AiSolidMesh::isSimplePolygon(out);
}

Vec3 mapLocalUvTo3d(const Vec2 &uv, double offset, int axis)
{
    if (axis == 0) return {offset, uv.x, uv.y};
    if (axis == 1) return {uv.x, offset, uv.y};
    return {uv.x, uv.y, offset};
}

void orientOutwards(AiParametric3dPartMesh &mesh)
{
    if (AiSolidMesh::signedVolume(toMesh(mesh)) < 0.0)
        for (auto &t : mesh.triangles) std::swap(t[1], t[2]);
}

void addQuad(AiParametric3dPartMesh &mesh, int a, int b, int c, int d)
{
    mesh.triangles.append({a, b, c});
    mesh.triangles.append({a, c, d});
}

/// Joins rings with equal corner count and closes both ends.
bool buildRings(const std::vector<std::pair<double, Poly>> &rings, int axis, bool caps, AiParametric3dPartMesh &mesh, QString *errOut)
{
    const int n = int(rings.front().second.size());
    const int first = int(mesh.vertices.size());
    for (const auto &r : rings)
        for (const Vec2 &p : r.second) mesh.vertices.append(mapLocalUvTo3d(p, r.first, axis));
    for (int r = 0; r + 1 < int(rings.size()); ++r)
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n, s0 = first + r * n, s1 = s0 + n;
            addQuad(mesh, s0 + i, s0 + j, s1 + j, s1 + i);
        }
    if (caps) {
        std::vector<std::array<int, 3>> t;
        const int last = first + int(rings.size() - 1) * n;
        if (!AiSolidMesh::triangulateLoops({rings.front().second}, t)) return fail(errOut, QStringLiteral("контур пересекает сам себя."));
        for (const auto &c : t) mesh.triangles.append({first + c[0], first + c[2], first + c[1]});
        if (!AiSolidMesh::triangulateLoops({rings.back().second}, t)) return fail(errOut, QStringLiteral("контур пересекает сам себя."));
        for (const auto &c : t) mesh.triangles.append({last + c[0], last + c[1], last + c[2]});
    }
    orientOutwards(mesh);
    return true;
}

// ------------------------------------------------------------------------------------------------------ primitives

bool buildExtrudePrimitive(const QJsonObject &o, AiParametric3dPartMesh &mesh, QString *errOut)
{
    Poly poly;
    if (!parsePoints2d(o.value(QStringLiteral("profile")), QStringLiteral("extrude 'profile'"), poly, errOut)) return false;
    poly = withoutRepeats(poly);
    if (poly.size() < 3) return fail(errOut, QStringLiteral("extrude 'profile' must contain at least 3 distinct vertices."));
    if (!AiSolidMesh::isSimplePolygon(poly)) return fail(errOut, QStringLiteral("extrude: контур profile пересекает сам себя."));
    double height = 0.0, fillet = 0.0, taper = 1.0, bevel = 0.0;
    int axis = 2;
    if (!numberField(o, "height", height, errOut) || !numberField(o, "fillet_radius", fillet, errOut) || !numberField(o, "taper_scale", taper, errOut)
        || !numberField(o, "bevel", bevel, errOut) || !parseMainAxis(o, axis, errOut)) return false;
    if (height <= 1e-9) return fail(errOut, QStringLiteral("extrude 'height' must be > 0."));
    if (fillet < 0.0 || bevel < 0.0) return fail(errOut, QStringLiteral("extrude: fillet_radius и bevel не могут быть отрицательными."));
    if (taper < 1e-3) return fail(errOut, QStringLiteral("extrude: taper_scale должен быть больше 0.001; для острия используйте loft."));
    if (2.0 * bevel >= height) return fail(errOut, QStringLiteral("extrude: две фаски bevel = %1 не помещаются по высоте %2.").arg(bevel).arg(height));

    if (AiSolidMesh::signedArea(poly) < 0.0) std::reverse(poly.begin(), poly.end());
    if (fillet > 0.0) {
        double arcs = 0.0;
        bool reduced = false;
        poly = roundCorners(poly, fillet, arcs, reduced);
        if (reduced) mesh.warnings.append(QStringLiteral("extrude: скругление %1 мм не помещается на части углов и уменьшено там до наибольшего возможного.").arg(fillet));
        const double dev = fillet * (1.0 - std::cos(kPi / kDefaultSegments));
        mesh.facetingToleranceMm = dev;
        mesh.volumeToleranceMm3 = dev * arcs * height * std::max(1.0, taper);
    }
    const Vec2 c = centroid(poly);
    const auto scaled = [&](double s) {
        Poly r;
        for (const Vec2 &p : poly) r.push_back({c.x + (p.x - c.x) * s, c.y + (p.y - c.y) * s});
        return r;
    };
    const double z0 = o.value(QStringLiteral("center")).toBool(false) ? -0.5 * height : 0.0;
    std::vector<std::pair<double, Poly>> rings;
    if (bevel > 0.0) {
        Poly bottom, top;
        if (!insetPolygon(poly, bevel, bottom) || !insetPolygon(scaled(taper), bevel, top))
            return fail(errOut, QStringLiteral("extrude: фаска bevel = %1 не помещается на контуре.").arg(bevel));
        rings = {{z0, bottom}, {z0 + bevel, scaled(1.0 + (taper - 1.0) * bevel / height)},
                 {z0 + height - bevel, scaled(1.0 + (taper - 1.0) * (height - bevel) / height)}, {z0 + height, top}};
    } else {
        rings = {{z0, poly}, {z0 + height, scaled(taper)}};
    }
    return buildRings(rings, axis, true, mesh, errOut);
}

bool buildBoxPrimitive(const QJsonObject &o, AiParametric3dPartMesh &mesh, QString *errOut)
{
    Vec3 size;
    double c = 0.0;
    if (!vectorField(o, "size", size, errOut) || !numberField(o, "chamfer", c, errOut)) return false;
    if (!(size.x > 1e-9 && size.y > 1e-9 && size.z > 1e-9)) return fail(errOut, QStringLiteral("box requires 'size': [dx, dy, dz] with positive values."));
    if (c < 0.0 || 2.0 * c >= std::min({size.x, size.y, size.z})) return fail(errOut, QStringLiteral("box: фаска chamfer = %1 не помещается на наименьшем размере.").arg(c));
    const bool center = o.value(QStringLiteral("center")).toBool(false);
    const Vec3 lo = center ? AiSolidMesh::mul(size, -0.5) : Vec3{};
    const Vec3 hi = AiSolidMesh::add(lo, size);
    if (c == 0.0) return buildRings({{lo.z, {{lo.x, lo.y}, {hi.x, lo.y}, {hi.x, hi.y}, {lo.x, hi.y}}}, {hi.z, {{lo.x, lo.y}, {hi.x, lo.y}, {hi.x, hi.y}, {lo.x, hi.y}}}}, 2, true, mesh, errOut);

    // Every corner of the box becomes three vertices, one on each of its faces.
    const double l[3] = {lo.x, lo.y, lo.z}, h[3] = {hi.x, hi.y, hi.z};
    const auto id = [](int corner, int face) { return corner * 3 + face; };
    for (int k = 0; k < 8; ++k)
        for (int f = 0; f < 3; ++f) {
            double p[3];
            for (int a = 0; a < 3; ++a) {
                const bool up = (k >> a) & 1;
                p[a] = (up ? h[a] : l[a]) + (a == f ? 0.0 : (up ? -c : c));
            }
            mesh.vertices.append({p[0], p[1], p[2]});
        }
    const auto add = [&](const QList<int> &ring, const Vec3 &outward) {
        const Vec3 &p = mesh.vertices.at(ring.at(0));
        const Vec3 n = AiSolidMesh::cross(AiSolidMesh::sub(mesh.vertices.at(ring.at(1)), p), AiSolidMesh::sub(mesh.vertices.at(ring.at(2)), p));
        const bool turn = AiSolidMesh::dot(n, outward) < 0.0;
        for (int i = 1; i + 1 < ring.size(); ++i) {
            if (turn) mesh.triangles.append({ring.at(0), ring.at(i + 1), ring.at(i)});
            else mesh.triangles.append({ring.at(0), ring.at(i), ring.at(i + 1)});
        }
    };
    const auto unit = [](int axis, bool up) { return Vec3{axis == 0 ? (up ? 1.0 : -1.0) : 0.0, axis == 1 ? (up ? 1.0 : -1.0) : 0.0, axis == 2 ? (up ? 1.0 : -1.0) : 0.0}; };
    for (int f = 0; f < 3; ++f) {
        const int u = 1 << ((f + 1) % 3), v = 1 << ((f + 2) % 3);
        for (int up = 0; up < 2; ++up) {
            const int k = up << f;
            add({id(k, f), id(k | u, f), id(k | u | v, f), id(k | v, f)}, unit(f, up));
        }
        // Chamfers of the four edges parallel to axis f.
        const int a = (f + 1) % 3, b = (f + 2) % 3;
        for (int i = 0; i < 4; ++i) {
            const int k = ((i & 1) << a) | ((i >> 1) << b), e = k | (1 << f);
            add({id(k, a), id(e, a), id(e, b), id(k, b)}, AiSolidMesh::add(unit(a, i & 1), unit(b, i >> 1)));
        }
    }
    for (int k = 0; k < 8; ++k) add({id(k, 0), id(k, 1), id(k, 2)}, AiSolidMesh::add(AiSolidMesh::add(unit(0, k & 1), unit(1, k & 2)), unit(2, k & 4)));
    return true;
}

/// Revolves a closed [r, z] profile around Z.
bool revolveProfile(const Poly &raw, double angleDeg, int segments, bool caps, AiParametric3dPartMesh &mesh, QString *errOut)
{
    const Poly prof = withoutRepeats(raw);
    double rMax = 0.0;
    for (const Vec2 &p : prof) rMax = std::max(rMax, p.x);
    if (prof.size() < 3 || rMax <= 0.0) return fail(errOut, QStringLiteral("revolve: профиль не ограничивает площадь."));
    for (const Vec2 &p : prof)
        if (p.x < -1e-9 * rMax) return fail(errOut, QStringLiteral("revolve: радиус в точке профиля отрицательный (%1).").arg(p.x));
    if (!AiSolidMesh::isSimplePolygon(prof)) return fail(errOut, QStringLiteral("revolve: профиль пересекает сам себя."));

    const bool full = angleDeg >= 360.0 - 1e-9;
    const int cols = full ? segments : segments + 1;
    const double step = angleDeg * kPi / 180.0 / segments;
    std::vector<int> start;
    std::vector<bool> pole;
    for (const Vec2 &p : prof) {
        start.push_back(int(mesh.vertices.size()));
        pole.push_back(p.x <= 1e-9 * rMax);
        if (pole.back()) mesh.vertices.append({0.0, 0.0, p.y});
        else
            for (int c = 0; c < cols; ++c) mesh.vertices.append({p.x * std::cos(step * c), p.x * std::sin(step * c), p.y});
    }
    const double dev = 1.0 - std::cos(0.5 * step);
    mesh.facetingToleranceMm = rMax * dev;
    for (size_t i = 0; i < prof.size(); ++i) {
        const size_t j = (i + 1) % prof.size();
        if (pole[i] && pole[j]) continue;
        for (int c = 0; c < segments; ++c) {
            const int n = full ? (c + 1) % segments : c + 1;
            if (pole[i]) mesh.triangles.append({start[i], start[j] + n, start[j] + c});
            else if (pole[j]) mesh.triangles.append({start[i] + c, start[i] + n, start[j]});
            else addQuad(mesh, start[i] + c, start[i] + n, start[j] + n, start[j] + c);
        }
        if (prof[i].y == prof[j].y) continue; // a flat ring only loses area, which the walls already count
        const double r = 0.5 * (prof[i].x + prof[j].x);
        mesh.volumeToleranceMm3 += r * dev * r * step * segments * std::hypot(prof[i].x - prof[j].x, prof[i].y - prof[j].y);
    }
    if (!full && caps) {
        std::vector<std::array<int, 3>> t;
        if (!AiSolidMesh::triangulateLoops({prof}, t)) return fail(errOut, QStringLiteral("revolve: профиль пересекает сам себя."));
        const bool ccw = AiSolidMesh::signedArea(prof) > 0.0;
        const auto end = [&](int i) { return start[size_t(i)] + (pole[size_t(i)] ? 0 : segments); };
        for (const auto &c : t) {
            // walls run against the profile direction, so a clockwise profile swaps the caps
            const int a = c[0], b = ccw ? c[1] : c[2], d = ccw ? c[2] : c[1];
            mesh.triangles.append({start[size_t(a)], start[size_t(b)], start[size_t(d)]});
            mesh.triangles.append({end(a), end(d), end(b)});
        }
    }
    AiParametric3dAxis axis;
    axis.radiusMm = rMax;
    mesh.axes.append(axis);
    orientOutwards(mesh);
    return true;
}

bool radiusField(const QJsonObject &o, const char *radiusKey, const char *diameterKey, double &r, QString *errOut)
{
    double d = 0.0;
    if (!numberField(o, radiusKey, r, errOut) || !numberField(o, diameterKey, d, errOut)) return false;
    if (d > 0.0 && isAbsent(o.value(QLatin1String(radiusKey)))) r = 0.5 * d;
    else if (d > 0.0 && std::abs(d - 2.0 * r) > 1e-6 * d) return fail(errOut, QStringLiteral("%1 и %2 противоречат друг другу.").arg(QLatin1String(radiusKey), QLatin1String(diameterKey)));
    return true;
}

bool buildCylinderOrFrustum(const QJsonObject &o, bool cone, AiParametric3dPartMesh &mesh, QString *errOut)
{
    double height = 0.0, r = 0.0, bevelBottom = 0.0, bevelTop = 0.0;
    int segments = kDefaultSegments;
    if (!numberField(o, "height", height, errOut) || !segmentsField(o, "segments", segments, errOut) || !radiusField(o, "radius", "diameter", r, errOut)) return false;
    if (height <= 1e-9) return fail(errOut, QStringLiteral("cylinder/cone/frustum requires 'height' > 0."));
    double bottom = r, top = r;
    if (cone) {
        top = 0.0;
        if (!radiusField(o, "radius_bottom", "diameter_bottom", bottom, errOut) || !radiusField(o, "radius_top", "diameter_top", top, errOut)) return false;
    } else if (!numberField(o, "bevel_bottom", bevelBottom, errOut) || !numberField(o, "bevel_top", bevelTop, errOut)) {
        return false;
    }
    if (bottom < 0.0 || top < 0.0 || std::max(bottom, top) <= 1e-9) return fail(errOut, QStringLiteral("cylinder/cone/frustum requires positive radius."));
    if (bevelBottom < 0.0 || bevelTop < 0.0 || bevelBottom >= r + (cone ? 1.0 : 0.0) || bevelTop >= r + (cone ? 1.0 : 0.0) || bevelBottom + bevelTop >= height)
        return fail(errOut, QStringLiteral("cylinder: фаски bevel_bottom/bevel_top не помещаются на радиусе или высоте."));
    const double z0 = o.value(QStringLiteral("center")).toBool(false) ? -0.5 * height : 0.0, z1 = z0 + height;
    Poly p{{0.0, z0}, {bottom - bevelBottom, z0}, {bottom, z0 + bevelBottom}, {top, z1 - bevelTop}, {top - bevelTop, z1}, {0.0, z1}};
    return revolveProfile(p, 360.0, segments, true, mesh, errOut);
}

bool buildSpherePrimitive(const QJsonObject &o, AiParametric3dPartMesh &mesh, QString *errOut)
{
    double radius = 0.0;
    int segments = kDefaultSegments;
    if (!radiusField(o, "radius", "diameter", radius, errOut) || !segmentsField(o, "segments", segments, errOut)) return false;
    if (radius <= 1e-9) return fail(errOut, QStringLiteral("sphere requires 'radius' > 0."));
    int rings = std::max(16, segments / 2);
    if (!segmentsField(o, "rings", rings, errOut)) return false;
    Poly p;
    for (int i = 0; i <= rings; ++i) {
        const double a = kPi * i / rings;
        p.push_back({i == 0 || i == rings ? 0.0 : radius * std::sin(a), -radius * std::cos(a)});
    }
    if (!revolveProfile(p, 360.0, segments, true, mesh, errOut)) return false;
    mesh.axes.clear(); // every direction is an axis; the centre is that of the bounding box
    const double dev = radius * (1.0 - std::cos(kPi / segments) * std::cos(0.5 * kPi / rings));
    mesh.facetingToleranceMm = dev;
    mesh.volumeToleranceMm3 = dev * 4.0 * kPi * radius * radius;
    return true;
}

bool buildRevolvePrimitive(const QJsonObject &o, AiParametric3dPartMesh &mesh, QString *errOut)
{
    Poly prof;
    double angle = 360.0;
    if (!parsePoints2d(o.value(QStringLiteral("profile")), QStringLiteral("revolve 'profile'"), prof, errOut) || !numberField(o, "angle_deg", angle, errOut)) return false;
    if (!(angle > 0.0 && angle <= 360.0)) return fail(errOut, QStringLiteral("revolve: angle_deg = %1, нужно больше 0 и не больше 360.").arg(angle));
    int segments = std::max(1, int(std::ceil(kDefaultSegments * angle / 360.0 - 1e-9)));
    if (o.contains(QStringLiteral("segments")) && !segmentsField(o, "segments", segments, errOut)) return false;
    // The outline is closed like that of an extrusion; along the axis the closing line adds no surface.
    const bool caps = o.value(QStringLiteral("closed_caps")).toBool(true);
    return revolveProfile(prof, angle, segments, caps, mesh, errOut);
}

bool buildLoftPrimitive(const QJsonObject &o, AiParametric3dPartMesh &mesh, QString *errOut)
{
    const QJsonArray sections = o.value(QStringLiteral("sections")).toArray();
    if (sections.size() < 2) return fail(errOut, QStringLiteral("loft requires 'sections' array with at least 2 stations."));
    int axis = 2;
    if (!parseMainAxis(o, axis, errOut)) return false;
    static const char *const kAxisNames[3] = {"x", "y", "z"};

    std::vector<std::vector<Vec3>> rings;
    for (int si = 0; si < sections.size(); ++si) {
        std::vector<Vec3> ring;
        const QString where = QStringLiteral("loft: сечение %1").arg(si + 1);
        if (sections.at(si).isObject()) {
            const QJsonObject so = sections.at(si).toObject();
            const char *key = "offset";
            if (!so.contains(QStringLiteral("offset"))) {
                key = kAxisNames[axis];
                for (const char *other : {"z", "x", "y"})
                    if (!so.contains(QLatin1String(key))) key = other;
            }
            double off = 0.0;
            Poly p;
            if (!numberField(so, key, off, errOut) || !parsePoints2d(so.value(QStringLiteral("profile")), where, p, errOut)) return false;
            p = withoutRepeats(p);
            if (p.size() > 2) {
                if (!AiSolidMesh::isSimplePolygon(p)) return fail(errOut, where + QStringLiteral(": контур пересекает сам себя."));
                if (AiSolidMesh::signedArea(p) < 0.0) std::reverse(p.begin(), p.end());
            }
            for (const Vec2 &q : p) ring.push_back(mapLocalUvTo3d(q, off, axis));
        } else {
            for (const QJsonValue &pv : sections.at(si).toArray()) {
                const QJsonArray a = pv.toArray();
                double c[3];
                if (a.size() != 3 || !readNumber(a.at(0), c[0]) || !readNumber(a.at(1), c[1]) || !readNumber(a.at(2), c[2]))
                    return fail(errOut, where + QStringLiteral(": нужны точки [x, y, z]."));
                const Vec3 p{c[0], c[1], c[2]};
                if (ring.empty() || AiSolidMesh::distance(ring.back(), p) > 1e-9) ring.push_back(p);
            }
            while (ring.size() > 1 && AiSolidMesh::distance(ring.front(), ring.back()) <= 1e-9) ring.pop_back();
            if (ring.empty()) return fail(errOut, where + QStringLiteral(": нет точек."));
        }
        rings.push_back(std::move(ring));
    }

    // Corners of neighbouring sections are joined by their share of the perimeter, or one to one when the counts agree.
    // Every section gets a point at each share used by any other, so no corner is ever cut.
    size_t corners = 0;
    bool sameCount = true;
    for (const auto &r : rings) {
        if (r.size() < 3) continue;
        sameCount = sameCount && (corners == 0 || corners == r.size());
        corners = std::max(corners, r.size());
    }
    if (corners == 0) return fail(errOut, QStringLiteral("loft: нужно хотя бы одно сечение с тремя точками."));
    const auto shares = [&](const std::vector<Vec3> &r) {
        std::vector<double> s;
        double total = 0.0;
        for (size_t i = 0; i < r.size(); ++i) total += AiSolidMesh::distance(r[i], r[(i + 1) % r.size()]);
        double at = 0.0;
        for (size_t i = 0; i < r.size(); ++i) {
            s.push_back(sameCount && r.size() >= 3 ? double(i) / double(r.size()) : (total > 0.0 ? at / total : 0.0));
            at += AiSolidMesh::distance(r[i], r[(i + 1) % r.size()]);
        }
        return s;
    };
    const auto pointAt = [](const std::vector<Vec3> &r, const std::vector<double> &s, double u) {
        size_t i = size_t(std::upper_bound(s.begin(), s.end(), u + 1e-12) - s.begin());
        i = i ? i - 1 : 0;
        const double s1 = i + 1 < s.size() ? s[i + 1] : 1.0;
        const double f = s1 > s[i] ? std::clamp((u - s[i]) / (s1 - s[i]), 0.0, 1.0) : 0.0;
        if (f < 1e-9) return r[i];
        const Vec3 &a = r[i], &b = r[(i + 1) % r.size()];
        return AiSolidMesh::add(a, AiSolidMesh::mul(AiSolidMesh::sub(b, a), f));
    };
    const auto areaVector = [](const std::vector<Vec3> &r) {
        Vec3 n;
        for (size_t i = 0; i < r.size(); ++i) n = AiSolidMesh::add(n, AiSolidMesh::cross(AiSolidMesh::sub(r[i], r[0]), AiSolidMesh::sub(r[(i + 1) % r.size()], r[0])));
        return n;
    };
    int previous = -1; // last section with an area
    for (size_t k = 0; k < rings.size(); ++k) {
        std::vector<Vec3> &r = rings[k];
        if (r.size() < 3) continue;
        if (previous >= 0) {
            const std::vector<Vec3> &q = rings[size_t(previous)];
            if (AiSolidMesh::dot(areaVector(q), areaVector(r)) < 0.0) std::reverse(r.begin(), r.end());
            // Start at the corner that twists the walls least.
            const std::vector<double> sq = shares(q);
            double best = std::numeric_limits<double>::max();
            std::vector<Vec3> chosen = r;
            Vec3 cq, cr;
            for (const Vec3 &p : q) cq = AiSolidMesh::add(cq, AiSolidMesh::mul(p, 1.0 / double(q.size())));
            for (const Vec3 &p : r) cr = AiSolidMesh::add(cr, AiSolidMesh::mul(p, 1.0 / double(r.size())));
            for (size_t shift = 0; shift < r.size(); ++shift) {
                std::vector<Vec3> t = r;
                std::rotate(t.begin(), t.begin() + std::ptrdiff_t(shift), t.end());
                const std::vector<double> st = shares(t);
                double cost = 0.0;
                for (int i = 0; i < 48; ++i) {
                    const double u = i / 48.0;
                    const double d = AiSolidMesh::distance(AiSolidMesh::sub(pointAt(q, sq, u), cq), AiSolidMesh::sub(pointAt(t, st, u), cr));
                    cost += d * d;
                }
                if (cost < best * (1.0 - 1e-9)) {
                    best = cost;
                    chosen = std::move(t);
                }
            }
            r = std::move(chosen);
        }
        previous = int(k);
    }
    std::vector<double> all;
    for (const auto &r : rings) {
        const std::vector<double> s = shares(r);
        all.insert(all.end(), s.begin(), s.end());
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end(), [](double a, double b) { return b - a < 1e-9; }), all.end());

    const int n = int(all.size());
    std::vector<std::vector<Vec3>> full;
    for (auto &r : rings) {
        if (r.size() == 2) {
            // A sharp edge: walk it in the direction that follows the neighbouring section.
            const std::vector<Vec3> *near0 = nullptr;
            for (const auto &q : rings)
                if (q.size() >= 3) { near0 = &q; break; }
            const std::vector<double> sq = shares(*near0);
            double best = std::numeric_limits<double>::max(), shift = 0.0;
            for (int i = 0; i < n; ++i) {
                double cost = 0.0;
                for (int j = 0; j < 48; ++j) {
                    const double u = j / 48.0, w = u - all[size_t(i)] + (u < all[size_t(i)] ? 1.0 : 0.0);
                    const double d = AiSolidMesh::distance(pointAt(*near0, sq, u), pointAt(r, {0.0, 0.5}, w));
                    cost += d * d;
                }
                if (cost < best) { best = cost; shift = all[size_t(i)]; }
            }
            std::vector<Vec3> f;
            for (double u : all) f.push_back(pointAt(r, {0.0, 0.5}, u - shift + (u < shift ? 1.0 : 0.0)));
            // Both ends of the edge must be vertices.
            for (const Vec3 &e : r) {
                size_t closest = 0;
                for (size_t i = 1; i < f.size(); ++i)
                    if (AiSolidMesh::distance(f[i], e) < AiSolidMesh::distance(f[closest], e)) closest = i;
                f[closest] = e;
            }
            full.push_back(std::move(f));
            continue;
        }
        const std::vector<double> s = shares(r);
        std::vector<Vec3> f;
        for (double u : all) f.push_back(pointAt(r, s, u));
        full.push_back(std::move(f));
    }

    Mesh m;
    for (const auto &r : full) m.v.insert(m.v.end(), r.begin(), r.end());
    for (int k = 0; k + 1 < int(full.size()); ++k)
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n, a = k * n + i, b = k * n + j, c = b + n, d = a + n;
            m.t.push_back({{a, b, c}});
            m.t.push_back({{a, c, d}});
            // Two triangles stand for a twisted wall: its middle lies between the diagonals.
            const Vec3 twist = AiSolidMesh::mul(AiSolidMesh::sub(AiSolidMesh::add(m.v[size_t(a)], m.v[size_t(c)]), AiSolidMesh::add(m.v[size_t(b)], m.v[size_t(d)])), 0.25);
            const Vec3 area = AiSolidMesh::cross(AiSolidMesh::sub(m.v[size_t(c)], m.v[size_t(a)]), AiSolidMesh::sub(m.v[size_t(d)], m.v[size_t(b)]));
            const double l = AiSolidMesh::length(area);
            if (l <= 0.0) continue;
            const double dev = std::abs(AiSolidMesh::dot(twist, area)) / l;
            mesh.facetingToleranceMm = std::max(mesh.facetingToleranceMm, dev);
            mesh.volumeToleranceMm3 += dev * 0.5 * l;
        }
    if (o.value(QStringLiteral("closed_caps")).toBool(true)) {
        for (const bool top : {false, true}) {
            const size_t k = top ? rings.size() - 1 : 0;
            if (rings[k].size() < 3) continue;
            Vec3 u, v;
            const Vec3 normal = AiSolidMesh::normalized(areaVector(full[k]));
            AiSolidMesh::basisFor(normal, u, v);
            Poly flat;
            double off = 0.0;
            for (const Vec3 &p : full[k]) {
                const Vec3 d = AiSolidMesh::sub(p, full[k][0]);
                flat.push_back({AiSolidMesh::dot(d, u), AiSolidMesh::dot(d, v)});
                off = std::max(off, std::abs(AiSolidMesh::dot(d, normal)));
            }
            std::vector<std::array<int, 3>> t;
            if (!AiSolidMesh::triangulateLoops({flat}, t)) return fail(errOut, QStringLiteral("loft: крайнее сечение пересекает само себя."));
            if (off > 1e-6) mesh.warnings.append(QStringLiteral("loft: крайнее сечение не плоское (отклонение до %1 мм), торец закрыт треугольниками.").arg(off, 0, 'g', 3));
            const int s = int(k) * n;
            for (const auto &c : t) {
                if (top) m.t.push_back({{s + c[0], s + c[1], s + c[2]}});
                else m.t.push_back({{s + c[0], s + c[2], s + c[1]}});
            }
        }
    }
    AiSolidMesh::weld(m, 1e-9);
    setMesh(mesh, m);
    orientOutwards(mesh);
    return !mesh.triangles.isEmpty() || fail(errOut, QStringLiteral("loft: тело не имеет объёма."));
}

bool buildMeshPrimitive(const QJsonObject &o, AiParametric3dPartMesh &mesh, QString *errOut)
{
    const QJsonArray verts = o.value(QStringLiteral("vertices")).toArray();
    const QJsonArray tris = o.value(QStringLiteral("triangles")).toArray();
    if (verts.size() < 3 || tris.isEmpty()) return fail(errOut, QStringLiteral("mesh requires 'vertices' (>=3) and non-empty 'triangles'."));
    Mesh m;
    for (const QJsonValue &vv : verts) {
        const QJsonArray a = vv.toArray();
        double c[3];
        if (a.size() < 3 || !readNumber(a.at(0), c[0]) || !readNumber(a.at(1), c[1]) || !readNumber(a.at(2), c[2]))
            return fail(errOut, QStringLiteral("mesh contains invalid or non-finite vertex coordinate."));
        m.v.push_back({c[0], c[1], c[2]});
    }
    for (int i = 0; i < tris.size(); ++i) {
        const QJsonArray a = tris.at(i).toArray();
        if (a.size() != 3) return fail(errOut, QStringLiteral("mesh: triangles[%1] должен содержать три индекса.").arg(i));
        std::array<int, 3> t;
        for (int k = 0; k < 3; ++k) {
            t[size_t(k)] = a.at(k).toInt(-1);
            if (t[size_t(k)] < 0 || t[size_t(k)] >= int(m.v.size())) return fail(errOut, QStringLiteral("mesh triangle index out of bounds."));
        }
        m.t.push_back(t);
    }
    if (!AiSolidMesh::isClosed(m)) { // triangle soup: every triangle brings its own corners
        double size = 0.0;
        for (const Vec3 &p : m.v) size = std::max(size, AiSolidMesh::distance(p, m.v[0]));
        AiSolidMesh::weld(m, std::min(1e-4, 1e-6 * size));
    }
    setMesh(mesh, m);
    if (AiSolidMesh::isClosed(m)) orientOutwards(mesh);
    return !mesh.triangles.isEmpty() || fail(errOut, QStringLiteral("mesh: все треугольники вырождены."));
}

// ------------------------------------------------------------------------------------------- transforms and booleans

bool applyPartTransforms(const QJsonObject &o, AiParametric3dPartMesh &mesh, QString *errOut)
{
    Vec3 scale{1.0, 1.0, 1.0}, rot, move;
    const QJsonValue sv = o.value(QStringLiteral("scale"));
    double uniform = 1.0;
    if (!sv.isArray() && !isAbsent(sv)) {
        if (!numberField(o, "scale", uniform, errOut)) return false;
        scale = {uniform, uniform, uniform};
    } else if (!vectorField(o, "scale", scale, errOut)) {
        return false;
    }
    if (!vectorField(o, "rotate_deg", rot, errOut) || !vectorField(o, "translate", move, errOut)) return false;
    if (scale.x == 0.0 || scale.y == 0.0 || scale.z == 0.0) return fail(errOut, QStringLiteral("scale не может быть нулевым."));
    const QString mirror = o.value(QStringLiteral("mirror")).toString().trimmed().toLower();
    for (const QChar c : mirror)
        if (!QStringLiteral("xyz, +").contains(c)) return fail(errOut, QStringLiteral("mirror: '%1' не читается, допустимы x, y, z.").arg(mirror));
    if (mirror.contains(QLatin1Char('x'))) scale.x = -scale.x;
    if (mirror.contains(QLatin1Char('y'))) scale.y = -scale.y;
    if (mirror.contains(QLatin1Char('z'))) scale.z = -scale.z;

    // Exact values at multiples of 90 degrees keep faces parallel to the axes.
    const auto trig = [](double deg, double &c, double &s) {
        const double q = std::remainder(deg, 360.0);
        if (q == 0.0) { c = 1.0; s = 0.0; }
        else if (q == 90.0 || q == -90.0) { c = 0.0; s = q > 0.0 ? 1.0 : -1.0; }
        else if (q == 180.0 || q == -180.0) { c = -1.0; s = 0.0; }
        else { c = std::cos(q * kPi / 180.0); s = std::sin(q * kPi / 180.0); }
    };
    double cx, sx, cy, sy, cz, sz;
    trig(rot.x, cx, sx);
    trig(rot.y, cy, sy);
    trig(rot.z, cz, sz);
    const auto rotate = [&](const Vec3 &p) {
        const double y1 = p.y * cx - p.z * sx, z1 = p.y * sx + p.z * cx;
        const double x2 = p.x * cy + z1 * sy, z2 = -p.x * sy + z1 * cy;
        return Vec3{x2 * cz - y1 * sz, x2 * sz + y1 * cz, z2};
    };
    const auto linear = [&](const Vec3 &p) { return rotate({p.x * scale.x, p.y * scale.y, p.z * scale.z}); };
    for (Vec3 &p : mesh.vertices) p = AiSolidMesh::add(linear(p), move);
    const double det = scale.x * scale.y * scale.z;
    if (det < 0.0)
        for (auto &t : mesh.triangles) std::swap(t[1], t[2]);
    const double largest = std::max({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)});
    const double smallest = std::min({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)});
    mesh.facetingToleranceMm *= largest;
    mesh.volumeToleranceMm3 *= std::abs(det);
    if (largest - smallest > 1e-12 * largest && !mesh.axes.isEmpty()) {
        // A stretched cylinder keeps its axis only along or across the stretch.
        QList<AiParametric3dAxis> kept;
        for (AiParametric3dAxis a : std::as_const(mesh.axes)) {
            const double c[3] = {std::abs(a.direction.x), std::abs(a.direction.y), std::abs(a.direction.z)};
            if (std::max({c[0], c[1], c[2]}) > 1.0 - 1e-12) kept.append(a);
        }
        mesh.axes = kept;
    }
    for (AiParametric3dAxis &a : mesh.axes) {
        a.point = AiSolidMesh::add(linear(a.point), move);
        a.direction = AiSolidMesh::normalized(linear(a.direction));
        a.radiusMm *= largest;
    }
    return true;
}

struct Bounds { double lo[3]; double hi[3]; };
Bounds boundsOf(const Mesh &m)
{
    Bounds b;
    for (int k = 0; k < 3; ++k) {
        b.lo[k] = std::numeric_limits<double>::max();
        b.hi[k] = std::numeric_limits<double>::lowest();
    }
    for (const Vec3 &p : m.v) {
        const double c[3] = {p.x, p.y, p.z};
        for (int k = 0; k < 3; ++k) {
            b.lo[k] = std::min(b.lo[k], c[k]);
            b.hi[k] = std::max(b.hi[k], c[k]);
        }
    }
    return b;
}
bool overlap(const Bounds &a, const Bounds &b, double margin)
{
    for (int k = 0; k < 3; ++k)
        if (a.hi[k] + margin < b.lo[k] || b.hi[k] + margin < a.lo[k]) return false;
    return true;
}
void append(Mesh &m, const Mesh &other)
{
    const int first = int(m.v.size());
    m.v.insert(m.v.end(), other.v.begin(), other.v.end());
    for (const auto &t : other.t) m.t.push_back({{t[0] + first, t[1] + first, t[2] + first}});
}

/// Boolean of part meshes; keeps the data of a. The caller handles an empty result.
bool combine(AiParametric3dPartMesh &a, const AiParametric3dPartMesh &b, AiSolidMesh::Op op, QString *errOut)
{
    Mesh out;
    QString err;
    if (!AiSolidMesh::boolean(toMesh(a), toMesh(b), op, out, &err)) return fail(errOut, err);
    setMesh(a, out);
    a.facetingToleranceMm = std::max(a.facetingToleranceMm, b.facetingToleranceMm);
    a.volumeToleranceMm3 += b.volumeToleranceMm3;
    a.axes.append(b.axes);
    for (const QString &w : b.warnings)
        if (!a.warnings.contains(w)) a.warnings.append(w);
    return true;
}

/// Drills holes in order. Cutters that cannot meet are subtracted together.
bool applyHoles(AiParametric3dPartMesh &target, const QJsonArray &holes, QString *errOut)
{
    struct Pending { int index; int firstTriangle; };
    std::vector<Pending> pending;
    std::vector<Bounds> pendingBounds;
    Mesh cutters;
    Mesh solid = toMesh(target);
    const auto flush = [&]() {
        if (pending.empty()) return true;
        Mesh out;
        std::vector<int> source;
        QString err;
        if (!AiSolidMesh::boolean(solid, cutters, AiSolidMesh::Op::Subtract, out, &err, &source))
            return fail(errOut, QStringLiteral("holes[%1]: %2").arg(pending.front().index).arg(err));
        std::vector<char> cut(pending.size(), 0);
        for (int s : source) {
            if (s >= 0) continue;
            size_t k = pending.size();
            while (k > 0 && pending[k - 1].firstTriangle > -1 - s) --k;
            cut[k - 1] = 1;
        }
        for (size_t k = 0; k < cut.size(); ++k)
            if (!cut[k]) return fail(errOut, QStringLiteral("holes[%1]: отверстие не задевает деталь, проверьте position, axis и depth.").arg(pending[k].index));
        solid = std::move(out);
        cutters = {};
        pending.clear();
        pendingBounds.clear();
        return true;
    };

    for (int hi = 0; hi < holes.size(); ++hi) {
        const auto wrong = [&](const QString &text) { return fail(errOut, QStringLiteral("holes[%1]: %2").arg(hi).arg(text)); };
        if (!holes.at(hi).isObject()) return wrong(QStringLiteral("must be an object."));
        const QJsonObject h = holes.at(hi).toObject();
        double r = 0.0, depth = 0.0, chamfer = 0.0, cbR = 0.0, cbDepth = 0.0;
        int segments = kDefaultSegments;
        QString err;
        if (!radiusField(h, "radius", "diameter", r, &err) || !numberField(h, "depth", depth, &err) || !numberField(h, "chamfer", chamfer, &err)
            || !radiusField(h, "counterbore_radius", "counterbore_diameter", cbR, &err) || !numberField(h, "counterbore_depth", cbDepth, &err)
            || !segmentsField(h, "segments", segments, &err)) return wrong(err);
        if (r <= 1e-9) return wrong(QStringLiteral("hole requires positive 'diameter' or 'radius'."));
        if (depth < 0.0 || chamfer < 0.0 || cbDepth < 0.0) return wrong(QStringLiteral("глубины и фаска не могут быть отрицательными."));
        if ((cbR > 0.0) != (cbDepth > 0.0)) return wrong(QStringLiteral("для цековки нужны и counterbore_diameter, и counterbore_depth."));
        if (cbR > 0.0 && cbR <= r) return wrong(QStringLiteral("цековка должна быть шире отверстия."));
        const Bounds part = boundsOf(solid);
        Vec3 pos{0.5 * (part.lo[0] + part.hi[0]), 0.5 * (part.lo[1] + part.hi[1]), 0.5 * (part.lo[2] + part.hi[2])};
        const char *const positionKey = h.contains(QStringLiteral("position")) ? "position" : "center";
        const QJsonArray flat = h.value(QLatin1String(positionKey)).toArray();
        Vec3 axis{0.0, 0.0, 1.0};
        if (!parseAxis(h.value(h.contains(QStringLiteral("direction")) ? QStringLiteral("direction") : QStringLiteral("axis")), axis, &err)) return wrong(err);
        if (flat.size() == 2 && std::abs(axis.z) == 1.0) { // [x, y] is complete for a vertical hole
            if (!readNumber(flat.at(0), pos.x) || !readNumber(flat.at(1), pos.y)) return wrong(QStringLiteral("поле '%1' должно содержать числа.").arg(QLatin1String(positionKey)));
        } else if (!vectorField(h, positionKey, pos, &err)) {
            return wrong(err);
        }

        const double diag = std::hypot(part.hi[0] - part.lo[0], part.hi[1] - part.lo[1], part.hi[2] - part.lo[2]);
        const bool through = depth <= 0.0 || h.value(QStringLiteral("through")).toBool(false);
        const double widest = std::max(cbR, r) + chamfer;
        // Anything this hole could meet along its line; an earlier hole there must be drilled first.
        {
            Mesh line;
            for (const double s : {-1.0, 1.0}) line.v.push_back(AiSolidMesh::add(pos, AiSolidMesh::mul(axis, s * 1e3 * (diag + AiSolidMesh::length(pos) + depth))));
            Bounds lane = boundsOf(line);
            for (const Bounds &p : pendingBounds)
                if (overlap(lane, p, widest + 1e-3)) {
                    if (!flush()) return false;
                    break;
                }
        }
        double lowest = std::numeric_limits<double>::max(), highest = std::numeric_limits<double>::lowest();
        for (const Vec3 &p : solid.v) {
            const double s = AiSolidMesh::dot(AiSolidMesh::sub(p, pos), axis);
            lowest = std::min(lowest, s);
            highest = std::max(highest, s);
        }
        // The hole starts at the surface that position lies on, otherwise at the first surface met from outside.
        const double margin = std::max(2.0, 0.01 * diag);
        double entry = highest, top = highest + margin;
        const auto hits = AiSolidMesh::lineHits(solid, pos, axis);
        bool onSurface = false;
        for (size_t k = 0; k < hits.size(); ++k) {
            if (hits[k].second || std::abs(hits[k].first) > 1e-6 * diag) continue;
            onSurface = true;
            entry = hits[k].first;
            if (k + 1 < hits.size()) top = entry + std::min(margin, 0.5 * (hits[k + 1].first - entry));
        }
        if (!onSurface && !hits.empty() && !hits.back().second) entry = hits.back().first;
        const double bottom = through ? lowest - margin : entry - depth;
        if (!through && (chamfer >= depth || cbDepth >= depth)) return wrong(QStringLiteral("фаска или цековка не меньше глубины отверстия."));
        if (chamfer > 0.0 && cbR > 0.0 && chamfer >= cbDepth) return wrong(QStringLiteral("фаска не меньше глубины цековки."));
        if (top <= entry) top = entry + margin;

        Poly p{{0.0, bottom}, {r, bottom}};
        double rim = r;
        if (cbR > 0.0) {
            p.push_back({r, entry - cbDepth});
            p.push_back({cbR, entry - cbDepth});
            rim = cbR;
        }
        if (chamfer > 0.0) {
            p.push_back({rim, entry - chamfer});
            p.push_back({rim + chamfer, entry});
            rim += chamfer;
        }
        p.push_back({rim, top});
        p.push_back({0.0, top});
        AiParametric3dPartMesh cutter;
        if (!revolveProfile(p, 360.0, segments, true, cutter, &err)) return wrong(err);
        Vec3 u, v;
        AiSolidMesh::basisFor(axis, u, v);
        for (Vec3 &q : cutter.vertices)
            q = AiSolidMesh::add(pos, AiSolidMesh::add(AiSolidMesh::add(AiSolidMesh::mul(u, q.x), AiSolidMesh::mul(v, q.y)), AiSolidMesh::mul(axis, q.z)));
        const Mesh c = toMesh(cutter);
        pending.push_back({hi, int(cutters.t.size())});
        pendingBounds.push_back(boundsOf(c));
        append(cutters, c);
        const double dev = 1.0 - std::cos(kPi / segments);
        target.facetingToleranceMm = std::max(target.facetingToleranceMm, r * dev);
        target.volumeToleranceMm3 += dev * 2.0 * kPi * (r * r * std::min(through ? highest - lowest : depth, highest - lowest) + (cbR > 0.0 ? cbR * cbR * cbDepth : 0.0));
        target.axes.append(AiParametric3dAxis{pos, axis, r});
    }
    if (!flush()) return false;
    if (solid.t.empty()) return fail(errOut, QStringLiteral("holes: от детали ничего не осталось."));
    setMesh(target, solid);
    return true;
}

bool parseOpenFace(const QString &raw, Vec3 &dir, QString *errOut)
{
    const QString s = raw.trimmed().toLower();
    if (s.isEmpty() || s == QLatin1String("none")) return true;
    static const struct { const char *name; Vec3 dir; } kFaces[] = {
        {"top", {0, 0, 1}}, {"bottom", {0, 0, -1}}, {"right", {1, 0, 0}}, {"left", {-1, 0, 0}}, {"back", {0, 1, 0}}, {"front", {0, -1, 0}},
        {"z_max", {0, 0, 1}}, {"z_min", {0, 0, -1}}, {"x_max", {1, 0, 0}}, {"x_min", {-1, 0, 0}}, {"y_max", {0, 1, 0}}, {"y_min", {0, -1, 0}}};
    for (const auto &f : kFaces)
        if (s == QLatin1String(f.name)) {
            dir = f.dir;
            return true;
        }
    if (s.size() == 2 && parseAxis(QJsonValue(s), dir, nullptr)) return true;
    return fail(errOut, QStringLiteral("open_face '%1' не распознана: допустимы +x, -x, +y, -y, +z, -z, top, bottom, left, right, front, back.").arg(raw));
}

/// Hollows a solid: every wall has the given thickness, measured square to the outer face.
bool applyShellModifier(AiParametric3dPartMesh &target, double thickness, const QString &openFace, QString *errOut)
{
    if (!(thickness > 1e-9)) return fail(errOut, QStringLiteral("shell requires positive 'thickness'."));
    Vec3 open;
    if (!parseOpenFace(openFace, open, errOut)) return false;
    Mesh outer = toMesh(target);
    AiSolidMesh::weld(outer, std::min(1e-6, 1e-3 * thickness));
    if (!AiSolidMesh::isClosed(outer)) return fail(errOut, QStringLiteral("shell: исходная сетка не замкнута."));
    std::vector<double> inward(outer.t.size(), thickness);
    const bool hasOpen = AiSolidMesh::dot(open, open) > 0.0;
    std::vector<char> isOpen(outer.t.size(), 0);
    if (hasOpen) {
        double limit = std::numeric_limits<double>::lowest();
        for (const Vec3 &p : outer.v) limit = std::max(limit, AiSolidMesh::dot(p, open));
        bool found = false;
        for (size_t i = 0; i < outer.t.size(); ++i) {
            bool flat = true;
            for (int v : outer.t[i]) flat = flat && limit - AiSolidMesh::dot(outer.v[size_t(v)], open) < 1e-6 * std::max(1.0, thickness);
            if (!flat) continue;
            isOpen[i] = 1;
            inward[i] = -std::max(1.0, thickness);
            found = true;
        }
        if (!found) return fail(errOut, QStringLiteral("shell: со стороны open_face '%1' нет плоской грани.").arg(openFace));
    }
    Mesh inner;
    QString err;
    if (!AiSolidMesh::offsetFaces(outer, inward, inner, &err)) return fail(errOut, QStringLiteral("shell: ") + err);
    // Walls that would run into each other leave some inner corner closer than the thickness to the outside.
    if (double(inner.v.size()) * double(outer.t.size()) > 4e8) return fail(errOut, QStringLiteral("shell: деталь слишком подробная для проверки толщины."));
    for (const Vec3 &p : inner.v) {
        double closest = std::numeric_limits<double>::max();
        for (size_t i = 0; i < outer.t.size() && closest >= thickness * (1.0 - 1e-6); ++i)
            if (!isOpen[i]) closest = std::min(closest, AiSolidMesh::distanceToTriangle(p, outer.v[size_t(outer.t[i][0])], outer.v[size_t(outer.t[i][1])], outer.v[size_t(outer.t[i][2])]));
        if (closest < thickness * (1.0 - 1e-6)) return fail(errOut, QStringLiteral("shell thickness exceeds half of part dimensions: стенки толщиной %1 мм пересекаются.").arg(thickness));
    }
    AiParametric3dPartMesh cavity;
    setMesh(cavity, inner);
    cavity.volumeToleranceMm3 = target.volumeToleranceMm3;
    if (!combine(target, cavity, AiSolidMesh::Op::Subtract, &err)) return fail(errOut, QStringLiteral("shell: ") + err);
    return !target.triangles.isEmpty() || fail(errOut, QStringLiteral("shell: от детали ничего не осталось."));
}

// --------------------------------------------------------------------------------------------------------- recursion

bool namesMaterial(const QJsonObject &o)
{
    for (const char *key : {"material", "density_kg_m3", "density", "density_g_cm3", "E_gpa", "yield_mpa", "lambda_w_mk"})
        if (o.contains(QLatin1String(key))) return true;
    return false;
}
bool hasMaterial(const AiParametric3dPartMesh &p) { return !p.material.isEmpty() && p.material != QLatin1String("Default"); }

/// A modifier keeps the material, colour and class of the body it modifies unless it names its own.
void inheritFrom(const QJsonObject &po, const AiParametric3dPartMesh &body, AiParametric3dPartMesh &pm)
{
    if (!namesMaterial(po) && hasMaterial(body)) {
        pm.material = body.material;
        pm.materialSpec = body.materialSpec;
        pm.densityKgM3 = body.densityKgM3;
    }
    if (!po.contains(QStringLiteral("color")) && !body.colorHex.isEmpty()) pm.colorHex = body.colorHex;
    if (!po.contains(QStringLiteral("ifc_class")) && !body.ifcClass.isEmpty()) pm.ifcClass = body.ifcClass;
}
void takeGeometry(AiParametric3dPartMesh &pm, AiParametric3dPartMesh &body)
{
    pm.vertices = std::move(body.vertices);
    pm.triangles = std::move(body.triangles);
    pm.axes = std::move(body.axes);
    pm.warnings.append(body.warnings);
    pm.facetingToleranceMm = body.facetingToleranceMm;
    pm.volumeToleranceMm3 = body.volumeToleranceMm3;
}

void warnUnknownFields(const QJsonObject &o, AiParametric3dPartMesh &pm)
{
    static const QSet<QString> known = [] {
        QSet<QString> s;
        for (const char *k : {"type", "name", "id", "tag", "description", "comment", "note", "notes", "material", "density_kg_m3", "density_g_cm3", "density", "E_gpa", "e_gpa",
                              "youngs_modulus_gpa", "yield_mpa", "yield_strength_mpa", "lambda_w_mk", "thermal_conductivity_w_mk", "poisson_ratio", "color", "ifc_class", "translate", "rotate_deg",
                              "scale", "mirror", "holes", "shell_thickness_mm", "open_face", "center", "size", "chamfer", "radius", "diameter", "radius_bottom", "radius_top", "diameter_bottom",
                              "diameter_top", "height", "segments", "rings", "bevel_bottom", "bevel_top", "bevel", "profile", "axis", "angle_deg", "closed_caps", "fillet_radius", "taper_scale",
                              "sections", "samples", "vertices", "triangles", "op", "operation", "base", "tool", "cutter", "tools", "cutters", "operands", "thickness", "wall_thickness",
                              "part", "source", "count", "step", "offset", "start_angle_deg", "total_angle_deg", "rotate_items"})
            s.insert(QLatin1String(k));
        return s;
    }();
    QStringList unknown;
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!known.contains(it.key()) && !it.key().startsWith(QLatin1Char('_'))) unknown.append(it.key());
    if (!unknown.isEmpty())
        pm.warnings.append(QStringLiteral("Деталь '%1': поля %2 не поддерживаются и не учтены.").arg(pm.name, unknown.join(QStringLiteral(", "))));
}

bool buildPartRecursive(const QJsonObject &po, int depth, AiParametric3dPartMesh &pm, QString *errOut);

bool buildBoolean(const QJsonObject &po, const QString &pType, int depth, AiParametric3dPartMesh &pm, QString *errOut)
{
    QString op = po.value(QStringLiteral("op")).toString(po.value(QStringLiteral("operation")).toString()).trimmed().toLower();
    if (op.isEmpty()) op = (pType == QLatin1String("boolean") || pType == QLatin1String("csg")) ? QStringLiteral("subtract") : pType;
    AiSolidMesh::Op kind;
    if (op == QLatin1String("union")) kind = AiSolidMesh::Op::Union;
    else if (op == QLatin1String("subtract")) kind = AiSolidMesh::Op::Subtract;
    else if (op == QLatin1String("intersect")) kind = AiSolidMesh::Op::Intersect;
    else return fail(errOut, QStringLiteral("Unsupported CSG op '%1' (expected: union, subtract, intersect).").arg(op));

    QList<QJsonValue> operands;
    if (po.value(QStringLiteral("base")).isObject()) {
        operands.append(po.value(QStringLiteral("base")));
        for (const char *key : {"tool", "cutter"})
            if (po.contains(QLatin1String(key))) operands.append(po.value(QLatin1String(key)));
        for (const char *key : {"tools", "cutters"})
            for (const QJsonValue &v : po.value(QLatin1String(key)).toArray()) operands.append(v);
    } else {
        for (const QJsonValue &v : po.value(QStringLiteral("operands")).toArray()) operands.append(v);
    }
    if (operands.size() < 2) return fail(errOut, QStringLiteral("CSG '%1' requires 'base'+'tool(s)' or at least 2 'operands'.").arg(op));

    AiParametric3dPartMesh acc;
    for (int i = 0; i < operands.size(); ++i) {
        if (!operands.at(i).isObject()) return fail(errOut, QStringLiteral("CSG operand[%1] must be an object.").arg(i));
        AiParametric3dPartMesh body;
        if (!buildPartRecursive(operands.at(i).toObject(), depth + 1, body, errOut)) return false;
        if (i == 0) {
            acc = std::move(body);
            continue;
        }
        if (kind == AiSolidMesh::Op::Union && hasMaterial(body) && hasMaterial(acc) && body.material != acc.material)
            acc.warnings.append(QStringLiteral("Деталь '%1': объединены тела из разных материалов ('%2' и '%3'), масса посчитана для первого.").arg(pm.name, acc.material, body.material));
        const double before = AiSolidMesh::signedVolume(toMesh(acc));
        QString err;
        if (!combine(acc, body, kind, &err)) return fail(errOut, QStringLiteral("CSG '%1' (операнд %2): %3").arg(op).arg(i + 1).arg(err));
        if (acc.triangles.isEmpty()) return fail(errOut, QStringLiteral("CSG '%1' produced an empty solid.").arg(op));
        if (kind == AiSolidMesh::Op::Subtract && before - AiSolidMesh::signedVolume(toMesh(acc)) <= 1e-9 * before)
            acc.warnings.append(QStringLiteral("Деталь '%1': вычитаемое тело %2 не задевает деталь, ничего не вырезано.").arg(pm.name).arg(i));
    }
    inheritFrom(po, acc, pm);
    takeGeometry(pm, acc);
    return true;
}

bool buildArray(const QJsonObject &po, bool circular, int depth, AiParametric3dPartMesh &pm, QString *errOut)
{
    const QString kind = circular ? QStringLiteral("array_circular") : QStringLiteral("array_linear");
    const QJsonObject src = po.value(po.contains(QStringLiteral("source")) ? QStringLiteral("source") : QStringLiteral("part")).toObject();
    double count = 0.0;
    if (!numberField(po, "count", count, errOut)) return false;
    if (src.isEmpty() || count < 1.0 || count != std::floor(count)) return fail(errOut, QStringLiteral("%1 requires 'source'/'part' and 'count' > 0.").arg(kind));
    if (count > kMaxInstances) return fail(errOut, QStringLiteral("%1: count = %2, допускается не больше %3.").arg(kind).arg(count).arg(kMaxInstances));
    AiParametric3dPartMesh proto;
    if (!buildPartRecursive(src, depth + 1, proto, errOut)) return false;
    if (count * double(proto.triangles.size()) > kMaxTriangles) return fail(errOut, QStringLiteral("%1: получится больше %2 треугольников.").arg(kind).arg(kMaxTriangles));
    const int n = int(count);

    std::vector<std::pair<std::array<Vec3, 3>, Vec3>> places; // columns of the rotation, translation
    if (circular) {
        double radius = 0.0, start = 0.0, total = 360.0;
        Vec3 axis{0.0, 0.0, 1.0}, center;
        if (!numberField(po, "radius", radius, errOut) || !numberField(po, "start_angle_deg", start, errOut) || !numberField(po, "total_angle_deg", total, errOut)
            || !parseAxis(po.value(QStringLiteral("axis")), axis, errOut) || !vectorField(po, "center", center, errOut)) return false;
        const bool full = std::abs(std::abs(total) - 360.0) < 1e-3;
        const bool turnItems = po.value(QStringLiteral("rotate_items")).toBool(true);
        Vec3 u, v;
        AiSolidMesh::basisFor(axis, u, v);
        for (int i = 0; i < n; ++i) {
            const double a = (start + (n == 1 ? 0.0 : total * i / (full ? n : n - 1))) * kPi / 180.0;
            const Vec3 ur = AiSolidMesh::add(AiSolidMesh::mul(u, std::cos(a)), AiSolidMesh::mul(v, std::sin(a)));
            const Vec3 vr = AiSolidMesh::cross(axis, ur);
            const auto turn = [&](const Vec3 &e) {
                if (!turnItems) return e;
                return AiSolidMesh::add(AiSolidMesh::add(AiSolidMesh::mul(ur, AiSolidMesh::dot(e, u)), AiSolidMesh::mul(vr, AiSolidMesh::dot(e, v))),
                                        AiSolidMesh::mul(axis, AiSolidMesh::dot(e, axis)));
            };
            places.push_back({{{turn({1, 0, 0}), turn({0, 1, 0}), turn({0, 0, 1})}}, AiSolidMesh::add(center, AiSolidMesh::mul(ur, radius))});
        }
    } else {
        Vec3 step;
        if (!vectorField(po, po.contains(QStringLiteral("step")) ? "step" : "offset", step, errOut)) return false;
        if (n > 1 && AiSolidMesh::length(step) <= 0.0) return fail(errOut, QStringLiteral("array_linear: нужен ненулевой шаг step [x, y, z]."));
        for (int i = 0; i < n; ++i) places.push_back({{{Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}}}, AiSolidMesh::mul(step, i)});
    }

    const Mesh one = toMesh(proto);
    const bool solid = AiSolidMesh::isClosed(one);
    Mesh acc;
    std::vector<Bounds> taken;
    int merged = 0;
    for (const auto &[r, move] : places) {
        const auto turn = [&r = r](const Vec3 &p) {
            return AiSolidMesh::add(AiSolidMesh::add(AiSolidMesh::mul(r[0], p.x), AiSolidMesh::mul(r[1], p.y)), AiSolidMesh::mul(r[2], p.z));
        };
        Mesh inst = one;
        for (Vec3 &p : inst.v) p = AiSolidMesh::add(turn(p), move);
        const Bounds b = boundsOf(inst);
        bool meets = false;
        for (const Bounds &t : taken) meets = meets || overlap(t, b, 1e-4);
        taken.push_back(b);
        for (AiParametric3dAxis a : std::as_const(proto.axes)) {
            a.point = AiSolidMesh::add(turn(a.point), move);
            a.direction = turn(a.direction);
            pm.axes.append(a);
        }
        if (!meets || !solid) {
            append(acc, inst);
            continue;
        }
        ++merged;
        Mesh out;
        QString err;
        if (!AiSolidMesh::boolean(acc, inst, AiSolidMesh::Op::Union, out, &err)) return fail(errOut, QStringLiteral("%1: копии касаются друг друга: %2").arg(kind, err));
        acc = std::move(out);
    }
    if (!solid && n > 1) pm.warnings.append(QStringLiteral("%1: исходное тело не замкнуто, копии не объединены.").arg(kind));
    inheritFrom(po, proto, pm);
    QList<AiParametric3dAxis> axes = pm.axes;
    proto.volumeToleranceMm3 *= n;
    takeGeometry(pm, proto);
    pm.axes = axes;
    setMesh(pm, acc);
    return true;
}

bool buildPartRecursive(const QJsonObject &po, int depth, AiParametric3dPartMesh &pm, QString *errOut)
{
    if (depth > 16) return fail(errOut, QStringLiteral("Parametric 3D CSG nesting depth exceeded."));
    if (AiToolCancellation::isCancelled()) return fail(errOut, QStringLiteral("построение остановлено пользователем."));

    const QString pType = po.value(QStringLiteral("type")).toString().trimmed().toLower();
    pm.name = po.value(QStringLiteral("name")).toString(pm.name.isEmpty() ? QStringLiteral("Part") : pm.name).trimmed();
    if (namesMaterial(po)) {
        pm.materialSpec = AiMaterialCatalog::resolveFromJson(po, pm.material);
        pm.material = pm.materialSpec.displayName;
        pm.densityKgM3 = pm.materialSpec.densityKgM3;
    } else if (pm.material.isEmpty()) {
        pm.material = QStringLiteral("Default");
    }
    pm.colorHex = po.value(QStringLiteral("color")).toString(pm.colorHex).trimmed();
    pm.ifcClass = po.value(QStringLiteral("ifc_class")).toString(pm.ifcClass).trimmed().toUpper();
    warnUnknownFields(po, pm);

    bool ok = false;
    if (pType == QLatin1String("box")) ok = buildBoxPrimitive(po, pm, errOut);
    else if (pType == QLatin1String("cylinder")) ok = buildCylinderOrFrustum(po, false, pm, errOut);
    else if (pType == QLatin1String("cone") || pType == QLatin1String("frustum")) ok = buildCylinderOrFrustum(po, true, pm, errOut);
    else if (pType == QLatin1String("sphere")) ok = buildSpherePrimitive(po, pm, errOut);
    else if (pType == QLatin1String("extrude")) ok = buildExtrudePrimitive(po, pm, errOut);
    else if (pType == QLatin1String("loft")) ok = buildLoftPrimitive(po, pm, errOut);
    else if (pType == QLatin1String("revolve")) ok = buildRevolvePrimitive(po, pm, errOut);
    else if (pType == QLatin1String("mesh")) ok = buildMeshPrimitive(po, pm, errOut);
    else if (pType == QLatin1String("boolean") || pType == QLatin1String("csg") || pType == QLatin1String("union") || pType == QLatin1String("subtract") || pType == QLatin1String("intersect"))
        ok = buildBoolean(po, pType, depth, pm, errOut);
    else if (pType == QLatin1String("array_linear")) ok = buildArray(po, false, depth, pm, errOut);
    else if (pType == QLatin1String("array_circular")) ok = buildArray(po, true, depth, pm, errOut);
    else if (pType == QLatin1String("shell")) {
        const QJsonObject src = po.value(po.contains(QStringLiteral("base")) ? QStringLiteral("base") : QStringLiteral("part")).toObject();
        if (src.isEmpty()) return fail(errOut, QStringLiteral("shell requires 'base' or 'part' object."));
        AiParametric3dPartMesh body;
        double thickness = 0.0;
        if (!buildPartRecursive(src, depth + 1, body, errOut) || !numberField(po, po.contains(QStringLiteral("thickness")) ? "thickness" : "wall_thickness", thickness, errOut)
            || !applyShellModifier(body, thickness, po.value(QStringLiteral("open_face")).toString(), errOut)) return false;
        inheritFrom(po, body, pm);
        takeGeometry(pm, body);
        ok = true;
    } else {
        return fail(errOut, QStringLiteral("Unsupported primitive type '%1' (supported: box, cylinder, cone, frustum, sphere, extrude, loft, revolve, mesh, boolean/union/subtract/intersect, shell, array_linear, array_circular).").arg(pType));
    }
    if (!ok) return false;

    double shell = 0.0;
    if (!numberField(po, "shell_thickness_mm", shell, errOut)) return false;
    if (shell < 0.0) return fail(errOut, QStringLiteral("shell_thickness_mm не может быть отрицательной."));
    if (shell > 0.0 && pType != QLatin1String("shell") && !applyShellModifier(pm, shell, po.value(QStringLiteral("open_face")).toString(), errOut)) return false;
    const QJsonValue holes = po.value(QStringLiteral("holes"));
    if (!isAbsent(holes)) {
        if (!holes.isArray()) return fail(errOut, QStringLiteral("holes должно быть массивом."));
        if (!holes.toArray().isEmpty() && !applyHoles(pm, holes.toArray(), errOut)) return false;
    }
    return applyPartTransforms(po, pm, errOut);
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
        const Vec3 p0 = AiSolidMesh::sub(mesh.vertices.at(t[0]), origin);
        const Vec3 p1 = AiSolidMesh::sub(mesh.vertices.at(t[1]), origin);
        const Vec3 p2 = AiSolidMesh::sub(mesh.vertices.at(t[2]), origin);
        areaSum += 0.5 * AiSolidMesh::length(AiSolidMesh::cross(AiSolidMesh::sub(p1, p0), AiSolidMesh::sub(p2, p0)));

        const double v6 = AiSolidMesh::dot(p0, AiSolidMesh::cross(p1, p2));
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

    if (!mesh.isClosed) vol6 = 0.0; // an open surface bounds no volume
    mesh.volumeMm3 = vol6 / 6.0;
    const double density = (std::isfinite(mesh.densityKgM3) && mesh.densityKgM3 > 0.0)
        ? mesh.densityKgM3
        : (mesh.materialSpec.densityKgM3 > 0.0 ? mesh.materialSpec.densityKgM3 : 7850.0);
    mesh.densityKgM3 = density;
    const double rhoKgPerMm3 = density * 1e-9;
    mesh.massKg = mesh.volumeMm3 * rhoKgPerMm3;

    if (vol6 > 0.0) {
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

struct MateRef { int axis = 2; int side = 0; }; // side: +1 face with the largest coordinate, -1 smallest, 0 centre

bool parseMateRef(const QString &raw, MateRef &out)
{
    static const struct { const char *name; int axis; int side; } kRefs[] = {
        {"top", 2, 1}, {"+z", 2, 1}, {"z_max", 2, 1}, {"bottom", 2, -1}, {"-z", 2, -1}, {"z_min", 2, -1},
        {"right", 0, 1}, {"+x", 0, 1}, {"x_max", 0, 1}, {"left", 0, -1}, {"-x", 0, -1}, {"x_min", 0, -1},
        {"back", 1, 1}, {"+y", 1, 1}, {"y_max", 1, 1}, {"front", 1, -1}, {"-y", 1, -1}, {"y_min", 1, -1},
        {"axis_x", 0, 0}, {"x", 0, 0}, {"center_x", 0, 0}, {"axis_y", 1, 0}, {"y", 1, 0}, {"center_y", 1, 0},
        {"axis_z", 2, 0}, {"z", 2, 0}, {"center_z", 2, 0}};
    const QString s = raw.trimmed().toLower();
    for (const auto &r : kRefs)
        if (s == QLatin1String(r.name)) {
            out = {r.axis, r.side};
            return true;
        }
    return false;
}
double coordinate(const Vec3 &p, int axis) { return axis == 0 ? p.x : (axis == 1 ? p.y : p.z); }
double faceCoordinate(const AiParametric3dPartMesh &p, const MateRef &r)
{
    return r.side > 0 ? p.bboxMax[r.axis] : (r.side < 0 ? p.bboxMin[r.axis] : 0.5 * (p.bboxMin[r.axis] + p.bboxMax[r.axis]));
}

/// Point of the axis of a part that runs along the given main axis.
bool findPartAxis(const AiParametric3dPartMesh &p, int mainAxis, Vec3 &out, QString &source, QString *errOut)
{
    const Vec3 centre{0.5 * (p.bboxMin[0] + p.bboxMax[0]), 0.5 * (p.bboxMin[1] + p.bboxMax[1]), 0.5 * (p.bboxMin[2] + p.bboxMax[2])};
    const auto apart = [mainAxis](const Vec3 &a, const Vec3 &b) {
        double d = 0.0;
        for (int k = 0; k < 3; ++k)
            if (k != mainAxis) d = std::hypot(d, coordinate(a, k) - coordinate(b, k));
        return d;
    };
    out = centre;
    source = QStringLiteral("bbox_center");
    if (p.axes.isEmpty()) return true;
    std::vector<Vec3> found;
    for (const AiParametric3dAxis &a : p.axes) {
        if (std::abs(coordinate(a.direction, mainAxis)) < 1.0 - 1e-9) continue;
        if (std::none_of(found.begin(), found.end(), [&](const Vec3 &f) { return apart(f, a.point) < 1e-4; })) found.push_back(a.point);
    }
    static const char *const kNames[3] = {"X", "Y", "Z"};
    if (found.empty())
        return fail(errOut, QStringLiteral("у детали '%1' нет цилиндрической поверхности с осью вдоль %2; поверните деталь или задайте точку оси target_axis_point / part_axis_point.")
                                .arg(p.name, QLatin1String(kNames[mainAxis])));
    source = QStringLiteral("cylinder");
    if (found.size() == 1) {
        out = found[0];
        return true;
    }
    Vec3 mean;
    for (const Vec3 &f : found) {
        if (apart(f, centre) < 1e-4) {
            out = f;
            return true;
        }
        mean = AiSolidMesh::add(mean, AiSolidMesh::mul(f, 1.0 / double(found.size())));
    }
    if (apart(mean, centre) < 1e-4) { // holes placed evenly around the middle
        source = QStringLiteral("hole_pattern_center");
        return true;
    }
    QStringList points;
    for (size_t i = 0; i < found.size() && i < 6; ++i)
        points.append(QStringLiteral("[%1, %2, %3]").arg(found[i].x, 0, 'g', 6).arg(found[i].y, 0, 'g', 6).arg(found[i].z, 0, 'g', 6));
    return fail(errOut, QStringLiteral("у детали '%1' несколько осей вдоль %2 (%3); укажите нужную через target_axis_point / part_axis_point.")
                            .arg(p.name, QLatin1String(kNames[mainAxis]), points.join(QStringLiteral(", "))));
}

/// Finds the shifts that satisfy every mate at once. Parts that no mate moves stay where they are.
bool solveMates(const QJsonArray &mates, AiParametric3dModel &model, QString *errOut)
{
    struct Equation { int mate; int target; int part; int axis; double gap; }; // shift(part) - shift(target) = gap
    static const char *const kNames[3] = {"X", "Y", "Z"};
    const int n = int(model.parts.size());
    std::vector<Equation> equations;
    std::vector<QJsonObject> reports;
    std::vector<int> moved; // part of every mate

    const auto text = [](const QJsonObject &o, std::initializer_list<const char *> keys, const QString &fallback = QString()) {
        for (const char *k : keys)
            if (o.value(QLatin1String(k)).isString()) return o.value(QLatin1String(k)).toString().trimmed();
        return fallback;
    };
    for (int mi = 0; mi < mates.size(); ++mi) {
        const QJsonObject mo = mates.at(mi).toObject();
        if (mo.isEmpty()) return fail(errOut, QStringLiteral("mates[%1] must be a JSON object.").arg(mi));
        const QString type = mo.value(QStringLiteral("type")).toString().trimmed().toLower();
        const auto wrong = [&](const QString &t) { return fail(errOut, QStringLiteral("mates[%1] (%2): %3").arg(mi).arg(type, t)); };
        const QString names[2] = {text(mo, {"target", "part_a", "anchor"}), text(mo, {"part", "part_b", "moving"})};
        int index[2] = {-1, -1};
        for (int k = 0; k < 2; ++k)
            for (int i = 0; i < n; ++i) {
                if (model.parts.at(i).name.compare(names[k], Qt::CaseInsensitive) != 0) continue;
                if (index[k] >= 0) return wrong(QStringLiteral("имя '%1' носят несколько деталей, сопряжение неоднозначно; дайте деталям разные имена.").arg(names[k]));
                index[k] = i;
            }
        if (index[0] < 0 || index[1] < 0) return wrong(QStringLiteral("unknown part name (target='%1', part='%2').").arg(names[0], names[1]));
        if (index[0] == index[1]) return fail(errOut, QStringLiteral("mates[%1]: cannot mate part '%2' with itself.").arg(mi).arg(names[1]));
        const AiParametric3dPartMesh &target = model.parts.at(index[0]), &part = model.parts.at(index[1]);
        double offset = 0.0;
        QString err;
        if (!numberField(mo, isAbsent(mo.value(QStringLiteral("offset_mm"))) ? "distance_mm" : "offset_mm", offset, &err)) return wrong(err);
        QJsonObject report{{QStringLiteral("index"), mi}, {QStringLiteral("type"), type}, {QStringLiteral("target"), target.name},
                           {QStringLiteral("part"), part.name}, {QStringLiteral("offset_mm"), offset}};

        if (type == QLatin1String("coaxial")) {
            const QString axisText = text(mo, {"axis", "face"}, QStringLiteral("axis_z"));
            MateRef ref;
            if (!parseMateRef(axisText, ref)) return wrong(QStringLiteral("invalid axis '%1'.").arg(axisText));
            Vec3 at[2];
            QString source[2];
            for (int k = 0; k < 2; ++k) {
                const char *key = k == 0 ? "target_axis_point" : "part_axis_point";
                if (!isAbsent(mo.value(QLatin1String(key)))) {
                    if (!vectorField(mo, key, at[k], &err)) return wrong(err);
                    source[k] = QStringLiteral("given_point");
                } else if (!findPartAxis(k == 0 ? target : part, ref.axis, at[k], source[k], &err)) {
                    return wrong(err);
                }
            }
            report.insert(QStringLiteral("target_axis_source"), source[0]);
            report.insert(QStringLiteral("part_axis_source"), source[1]);
            for (int a = 0; a < 3; ++a)
                if (a != ref.axis) equations.push_back({mi, index[0], index[1], a, coordinate(at[0], a) - coordinate(at[1], a)});
            const MateRef centre{ref.axis, 0};
            if (offset != 0.0) equations.push_back({mi, index[0], index[1], ref.axis, faceCoordinate(target, centre) + offset - faceCoordinate(part, centre)});
        } else if (type == QLatin1String("coincident_plane") || type == QLatin1String("coincident") || type == QLatin1String("distance")) {
            const QString tFace = text(mo, {"target_face", "face_a", "target_plane"}), pFace = text(mo, {"part_face", "face_b", "face", "plane"});
            MateRef t, p;
            if (!parseMateRef(tFace, t) || !parseMateRef(pFace, p)) return wrong(QStringLiteral("invalid face specification (target_face='%1', part_face='%2').").arg(tFace, pFace));
            if (t.axis != p.axis) return wrong(QStringLiteral("incompatible non-parallel faces '%1' and '%2'.").arg(tFace, pFace));
            // A positive distance leads outwards from the face of the target.
            equations.push_back({mi, index[0], index[1], t.axis, faceCoordinate(target, t) + (t.side < 0 ? -offset : offset) - faceCoordinate(part, p)});
        } else if (type == QLatin1String("align_axes") || type == QLatin1String("align")) {
            const QString axisText = text(mo, {"axis", "part_face", "face"}, QStringLiteral("axis_z"));
            MateRef ref;
            if (!parseMateRef(axisText, ref)) return wrong(QStringLiteral("invalid axis '%1'.").arg(axisText));
            ref.side = 0;
            equations.push_back({mi, index[0], index[1], ref.axis, faceCoordinate(target, ref) + offset - faceCoordinate(part, ref)});
        } else {
            return fail(errOut, QStringLiteral("mates[%1]: unsupported mate type '%2' (supported: coaxial, coincident_plane, distance, align_axes).").arg(mi).arg(type));
        }
        reports.push_back(report);
        moved.push_back(index[1]);
    }

    std::vector<std::array<double, 3>> shift(size_t(n), {{0.0, 0.0, 0.0}});
    for (int axis = 0; axis < 3; ++axis) {
        std::vector<char> known(size_t(n), 1);
        for (const Equation &e : equations)
            if (e.axis == axis) known[size_t(e.part)] = 0;
        const auto spread = [&](bool backwards) {
            bool any = false;
            for (bool more = true; more;) {
                more = false;
                for (const Equation &e : equations) {
                    if (e.axis != axis || known[size_t(e.part)] == known[size_t(e.target)]) continue;
                    if (known[size_t(e.target)]) shift[size_t(e.part)][size_t(axis)] = shift[size_t(e.target)][size_t(axis)] + e.gap;
                    else if (backwards) shift[size_t(e.target)][size_t(axis)] = shift[size_t(e.part)][size_t(axis)] - e.gap;
                    else continue;
                    known[size_t(e.part)] = known[size_t(e.target)] = 1;
                    any = more = true;
                }
            }
            return any;
        };
        spread(false);
        while (std::find(known.begin(), known.end(), 0) != known.end()) {
            if (spread(true)) continue;
            *std::find(known.begin(), known.end(), 0) = 1; // a ring of mates: its first part stays
        }
        for (const Equation &e : equations) {
            if (e.axis != axis) continue;
            const double miss = shift[size_t(e.part)][size_t(axis)] - shift[size_t(e.target)][size_t(axis)] - e.gap;
            if (std::abs(miss) > 1e-3)
                return fail(errOut, QStringLiteral("Conflicting mate[%1] (%2) on part '%3': axis %4 is already fixed by other mates, they disagree by %5 mm.")
                                        .arg(e.mate).arg(reports[size_t(e.mate)].value(QStringLiteral("type")).toString(), model.parts.at(e.part).name, QLatin1String(kNames[axis]))
                                        .arg(std::abs(miss), 0, 'f', 3));
        }
    }

    for (int i = 0; i < n; ++i) {
        const Vec3 d{shift[size_t(i)][0], shift[size_t(i)][1], shift[size_t(i)][2]};
        AiParametric3dPartMesh &p = model.parts[i];
        for (Vec3 &v : p.vertices) v = AiSolidMesh::add(v, d);
        for (AiParametric3dAxis &a : p.axes) a.point = AiSolidMesh::add(a.point, d);
        computeMeshMetrics(p);
    }
    for (size_t i = 0; i < reports.size(); ++i) {
        QJsonObject &r = reports[i];
        const std::array<double, 3> &d = shift[size_t(moved[i])];
        r.insert(QStringLiteral("applied_delta_mm"), QJsonArray{std::round(d[0] * 1000.0) * 0.001, std::round(d[1] * 1000.0) * 0.001, std::round(d[2] * 1000.0) * 0.001});
        r.insert(QStringLiteral("verified"), true);
        model.appliedMates.append(r);
    }
    return true;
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

QStringList AiParametric3dModel::allWarnings() const
{
    QStringList out = warnings;
    for (const AiParametric3dPartMesh &p : parts) {
        out.append(p.warnings);
        out.append(p.materialSpec.warnings);
    }
    out.removeDuplicates();
    return out;
}

QJsonObject AiParametric3dModel::massPropertiesJson() const
{
    // Small parts keep three significant digits.
    auto r4 = [](double v) { return AiCalcInput::roundKeepingSignificance(v, 4); };
    auto r6 = [](double v) { return AiCalcInput::roundKeepingSignificance(v, 6); };
    auto r2 = [](double v) { return AiCalcInput::roundKeepingSignificance(v, 2); };
    auto r3 = [](double v) { return std::round(v * 1000.0) * 0.001; };
    const bool known = std::all_of(parts.begin(), parts.end(), [](const AiParametric3dPartMesh &p) { return p.isClosed; });

    QJsonArray partsMassArr;
    for (const AiParametric3dPartMesh &p : parts) {
        partsMassArr.append(QJsonObject{
            {QStringLiteral("name"), p.name},
            {QStringLiteral("material"), p.material},
            {QStringLiteral("material_spec"), p.materialSpec.toJson()},
            {QStringLiteral("density_kg_m3"), r2(p.densityKgM3)},
            {QStringLiteral("volume_known"), p.isClosed},
            {QStringLiteral("volume_mm3"), r2(p.volumeMm3)},
            {QStringLiteral("volume_tolerance_mm3"), r2(p.volumeToleranceMm3)},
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

    // The mass of a model with an open part or a guessed material must not reach a title block.
    const bool massKnown = known && std::all_of(parts.begin(), parts.end(), [](const AiParametric3dPartMesh &p) { return p.materialSpec.resolvedFromCatalog || p.materialSpec.isCustom; });
    const QString massGost = massKnown ? AiMaterialCatalog::formatMassForTitleBlock(totalMassKg, true) : QString();
    const QString massIso = massKnown ? AiMaterialCatalog::formatMassForTitleBlock(totalMassKg, false) : QString();
    QJsonObject matObj;
    if (!parts.isEmpty()) {
        matObj = parts.first().materialSpec.toJson();
    }

    return QJsonObject{
        {QStringLiteral("primary_material"), primaryMaterialLabel},
        {QStringLiteral("primary_material_spec"), matObj},
        {QStringLiteral("volume_known"), known},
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
    const auto rounded = [](double v, int decimals) { return AiCalcInput::roundKeepingSignificance(v, decimals); };
    QJsonArray partsArr;
    bool known = true;
    double tolerance = 0.0, volumeTolerance = 0.0;
    for (const AiParametric3dPartMesh &p : parts) {
        known = known && p.isClosed;
        tolerance = std::max(tolerance, p.facetingToleranceMm);
        volumeTolerance += p.volumeToleranceMm3;
        partsArr.append(QJsonObject{
            {QStringLiteral("name"), p.name},
            {QStringLiteral("material"), p.material},
            {QStringLiteral("density_kg_m3"), rounded(p.densityKgM3, 2)},
            {QStringLiteral("mass_kg"), rounded(p.massKg, 4)},
            {QStringLiteral("center_of_mass_mm"), QJsonArray{
                std::round(p.centerOfMassMm[0] * 1000.0) * 0.001,
                std::round(p.centerOfMassMm[1] * 1000.0) * 0.001,
                std::round(p.centerOfMassMm[2] * 1000.0) * 0.001}},
            {QStringLiteral("color"), p.colorHex},
            {QStringLiteral("ifc_class"), p.ifcClass},
            {QStringLiteral("vertices_count"), p.vertices.size()},
            {QStringLiteral("triangles_count"), p.triangles.size()},
            {QStringLiteral("volume_mm3"), rounded(p.volumeMm3, 2)},
            {QStringLiteral("surface_area_mm2"), rounded(p.surfaceAreaMm2, 2)},
            {QStringLiteral("volume_known"), p.isClosed},
            {QStringLiteral("solids_count"), p.isClosed ? p.solidCount : 0},
            {QStringLiteral("faceting_tolerance_mm"), rounded(p.facetingToleranceMm, 3)},
            {QStringLiteral("volume_tolerance_mm3"), rounded(p.volumeToleranceMm3, 2)},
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
        {QStringLiteral("volume_mm3"), rounded(totalVolumeMm3, 2)},
        {QStringLiteral("surface_area_mm2"), rounded(totalAreaMm2, 2)},
        {QStringLiteral("mass_kg"), rounded(totalMassKg, 4)},
        {QStringLiteral("volume_known"), known},
        {QStringLiteral("faceting_tolerance_mm"), rounded(tolerance, 3)},
        {QStringLiteral("volume_tolerance_mm3"), rounded(volumeTolerance, 2)},
        {QStringLiteral("volume_tolerance_percent"), totalVolumeMm3 > 0.0 ? rounded(100.0 * volumeTolerance / totalVolumeMm3, 3) : 0.0},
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
    const QStringList notes = allWarnings();
    if (!notes.isEmpty()) summary.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(notes));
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
    Mesh m = toMesh(mesh);
    if (!AiSolidMesh::isManifold(m)) AiSolidMesh::weld(m, 1e-6); // vertices given separately for every triangle
    return AiSolidMesh::isManifold(m) && AiSolidMesh::signedVolume(m) > 0.0;
}

bool AiParametric3dEngine::csgBoolean(const AiParametric3dPartMesh &aIn,
                                      const AiParametric3dPartMesh &bIn,
                                      const QString &opRaw,
                                      AiParametric3dPartMesh &outMesh,
                                      QString *errOut)
{
    const QString op = opRaw.trimmed().toLower();
    AiSolidMesh::Op kind;
    if (op == QLatin1String("union")) kind = AiSolidMesh::Op::Union;
    else if (op == QLatin1String("subtract")) kind = AiSolidMesh::Op::Subtract;
    else if (op == QLatin1String("intersect")) kind = AiSolidMesh::Op::Intersect;
    else return fail(errOut, QStringLiteral("Unsupported CSG op '%1' (expected: union, subtract, intersect).").arg(opRaw));
    if (aIn.triangles.isEmpty() || bIn.triangles.isEmpty()) return fail(errOut, QStringLiteral("CSG operands must have non-empty triangle meshes."));

    AiParametric3dPartMesh result = aIn;
    if (!combine(result, bIn, kind, errOut)) return false;
    if (result.triangles.isEmpty()) return fail(errOut, QStringLiteral("CSG '%1' produced an empty solid.").arg(op));
    result.isClosed = true;
    computeMeshMetrics(result);
    result.isManifold = isWatertightManifold(result);
    outMesh = result;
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
        pm.name = po.value(QStringLiteral("name")).toString().trimmed();
        if (pm.name.isEmpty()) pm.name = QStringLiteral("Part_%1").arg(i + 1);
        const QString partName = pm.name;
        const auto wrong = [&](const QString &text) { return fail(errOut, QStringLiteral("parts[%1] ('%2'): %3").arg(i).arg(partName, text)); };

        QString partErr;
        if (!buildPartRecursive(po, 0, pm, &partErr)) return wrong(partErr);
        pm.name = partName;
        if (!hasMaterial(pm)) {
            pm.materialSpec = defaultModelMat;
            pm.material = defaultModelMat.displayName;
            pm.densityKgM3 = defaultModelMat.densityKgM3;
        }
        for (const Vec3 &v : pm.vertices)
            if (!isFiniteVec3(v)) return wrong(QStringLiteral("produced non-finite coordinates."));
        if (pm.triangles.isEmpty()) return wrong(QStringLiteral("produced zero triangles."));
        if (!pm.colorHex.isEmpty() && !QColor(pm.colorHex).isValid())
            pm.warnings.append(QStringLiteral("Деталь '%1': цвет '%2' не распознан, использован серый.").arg(pm.name, pm.colorHex));

        const Mesh m = toMesh(pm);
        pm.isClosed = AiSolidMesh::isClosed(m);
        if (pm.isClosed) {
            const std::vector<Mesh> bodies = AiSolidMesh::connectedParts(m);
            pm.solidCount = int(std::count_if(bodies.begin(), bodies.end(), [](const Mesh &b) { return AiSolidMesh::signedVolume(b) > 0.0; })); // the others are cavities
        } else {
            pm.volumeToleranceMm3 = 0.0;
            pm.warnings.append(QStringLiteral("Деталь '%1': поверхность не замкнута (рёбер без пары: %2), объём и масса неизвестны.").arg(pm.name).arg(AiSolidMesh::openEdgeCount(m)));
        }
        computeMeshMetrics(pm);
        pm.isManifold = isWatertightManifold(pm);
        outModel.parts.append(pm);
    }

    const QJsonValue mates = spec.value(QStringLiteral("mates"));
    if (!isAbsent(mates)) {
        if (!mates.isArray()) return fail(errOut, QStringLiteral("mates должно быть массивом."));
        if (!mates.toArray().isEmpty() && !solveMates(mates.toArray(), outModel, errOut)) return false;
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
                             .arg(makeIfcGlobalId()).arg(oh).arg(AiSolidMesh::part21Text(model.modelName)).arg(ctx).arg(units));
    const int sitePlace = add(QStringLiteral("IFCLOCALPLACEMENT($,#%1)").arg(worldAx));
    const int site = add(QStringLiteral("IFCSITE('%1',#%2,'Site',$,$,#%3,$,$,.ELEMENT.,$,$,$,$,$)")
                             .arg(makeIfcGlobalId()).arg(oh).arg(sitePlace));
    const int bldgPlace = add(QStringLiteral("IFCLOCALPLACEMENT(#%1,#%2)").arg(sitePlace).arg(worldAx));
    const int bldg = add(QStringLiteral("IFCBUILDING('%1',#%2,'%3',$,$,#%4,$,$,.ELEMENT.,$,$,$)")
                             .arg(makeIfcGlobalId()).arg(oh).arg(AiSolidMesh::part21Text(model.modelName)).arg(bldgPlace));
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
            ptTuples.append(QStringLiteral("(%1,%2,%3)").arg(AiSolidMesh::part21Real(v.x), AiSolidMesh::part21Real(v.y), AiSolidMesh::part21Real(v.z)));
        }
        const int ptList = add(QStringLiteral("IFCCARTESIANPOINTLIST3D((%1))").arg(ptTuples.join(QLatin1Char(','))));

        QStringList triTuples;
        triTuples.reserve(pm.triangles.size());
        for (const auto &t : pm.triangles) {
            triTuples.append(QStringLiteral("(%1,%2,%3)").arg(t[0] + 1).arg(t[1] + 1).arg(t[2] + 1));
        }
        const int tfs = add(QStringLiteral("IFCTRIANGULATEDFACESET(#%1,$,%2,(%3),$)")
                                .arg(ptList).arg(pm.isClosed ? QStringLiteral(".T.") : QStringLiteral(".F.")).arg(triTuples.join(QLatin1Char(','))));

        const QColor col = parsePartColor(pm.colorHex);
        const int rgb = add(QStringLiteral("IFCCOLOURRGB('%1',%2,%3,%4)")
                                .arg(AiSolidMesh::part21Text(pm.material))
                                .arg(AiSolidMesh::part21Real(col.redF()), AiSolidMesh::part21Real(col.greenF()), AiSolidMesh::part21Real(col.blueF())));
        const int rend = add(QStringLiteral("IFCSURFACESTYLERENDERING(#%1,0.,$,$,$,$,$,$,.NOTDEFINED.)").arg(rgb));
        const int surfStyle = add(QStringLiteral("IFCSURFACESTYLE('%1',.BOTH.,(#%2))").arg(AiSolidMesh::part21Text(pm.material)).arg(rend));
        add(QStringLiteral("IFCSTYLEDITEM(#%1,(#%2),$)").arg(tfs).arg(surfStyle));

        const int shapeRep = add(QStringLiteral("IFCSHAPEREPRESENTATION(#%1,'Body','Tessellation',(#%2))").arg(subCtx).arg(tfs));
        const int prodShape = add(QStringLiteral("IFCPRODUCTDEFINITIONSHAPE($,$,(#%1))").arg(shapeRep));
        const int elPlace = add(QStringLiteral("IFCLOCALPLACEMENT(#%1,#%2)").arg(storeyPlace).arg(worldAx));

        // The classes differ in the number of their attributes.
        static const QHash<QString, int> kExtra{
            {QStringLiteral("IFCCIVILELEMENT"), 0}, {QStringLiteral("IFCDISTRIBUTIONELEMENT"), 0}, {QStringLiteral("IFCDISTRIBUTIONCONTROLELEMENT"), 0},
            {QStringLiteral("IFCDISTRIBUTIONFLOWELEMENT"), 0}, {QStringLiteral("IFCENERGYCONVERSIONDEVICE"), 0}, {QStringLiteral("IFCFLOWCONTROLLER"), 0},
            {QStringLiteral("IFCFLOWFITTING"), 0}, {QStringLiteral("IFCFLOWMOVINGDEVICE"), 0}, {QStringLiteral("IFCFLOWSEGMENT"), 0},
            {QStringLiteral("IFCFLOWSTORAGEDEVICE"), 0}, {QStringLiteral("IFCFLOWTERMINAL"), 0}, {QStringLiteral("IFCFLOWTREATMENTDEVICE"), 0},
            {QStringLiteral("IFCFURNISHINGELEMENT"), 0}, {QStringLiteral("IFCVIRTUALELEMENT"), 0}, {QStringLiteral("IFCPILE"), 2},
            {QStringLiteral("IFCELEMENTASSEMBLY"), 2}, {QStringLiteral("IFCTENDONANCHOR"), 2}, {QStringLiteral("IFCMECHANICALFASTENER"), 3},
            {QStringLiteral("IFCDOOR"), 5}, {QStringLiteral("IFCDOORSTANDARDCASE"), 5}, {QStringLiteral("IFCSTAIRFLIGHT"), 5}, {QStringLiteral("IFCWINDOW"), 5},
            {QStringLiteral("IFCWINDOWSTANDARDCASE"), 5}, {QStringLiteral("IFCREINFORCINGBAR"), 6}, {QStringLiteral("IFCTENDON"), 9}, {QStringLiteral("IFCREINFORCINGMESH"), 10}};
        const int extra = kExtra.value(pm.ifcClass, 1);
        const int elId = add(QStringLiteral("%1('%2',#%3,'%4','%5',$,#%6,#%7,$%8)")
                                 .arg(pm.ifcClass.isEmpty() ? QStringLiteral("IFCBUILDINGELEMENTPROXY") : pm.ifcClass)
                                 .arg(makeIfcGlobalId())
                                 .arg(oh)
                                 .arg(AiSolidMesh::part21Text(pm.name))
                                 .arg(AiSolidMesh::part21Text(pm.material))
                                 .arg(elPlace)
                                 .arg(prodShape)
                                 .arg(QStringLiteral(",$").repeated(extra)));
        partRefs.append(QStringLiteral("#%1").arg(elId));

        const int matId = add(QStringLiteral("IFCMATERIAL('%1',$,$)").arg(AiSolidMesh::part21Text(pm.material)));
        add(QStringLiteral("IFCRELASSOCIATESMATERIAL('%1',#%2,$,$,(#%3),#%4)")
                .arg(makeIfcGlobalId()).arg(oh).arg(elId).arg(matId));

        const int pMat = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('Material',$,IFCLABEL('%1'),$)").arg(AiSolidMesh::part21Text(pm.material)));
        const int pVol = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('Volume_mm3',$,IFCREAL(%1),$)").arg(AiSolidMesh::part21Real(pm.volumeMm3)));
        const int pArea = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('SurfaceArea_mm2',$,IFCREAL(%1),$)").arg(AiSolidMesh::part21Real(pm.surfaceAreaMm2)));
        const int pDens = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('Density_kg_m3',$,IFCREAL(%1),$)").arg(AiSolidMesh::part21Real(pm.densityKgM3)));
        const int pMass = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('Mass_kg',$,IFCREAL(%1),$)").arg(AiSolidMesh::part21Real(pm.massKg)));
        const QString bboxTxt = QStringLiteral("%1 x %2 x %3")
                                    .arg(AiSolidMesh::part21Real(pm.bboxMax[0] - pm.bboxMin[0]),
                                         AiSolidMesh::part21Real(pm.bboxMax[1] - pm.bboxMin[1]),
                                         AiSolidMesh::part21Real(pm.bboxMax[2] - pm.bboxMin[2]));
        const int pBbox = add(QStringLiteral("IFCPROPERTYSINGLEVALUE('BBox_mm',$,IFCLABEL('%1'),$)").arg(AiSolidMesh::part21Text(bboxTxt)));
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
    content += QStringLiteral("FILE_NAME('%1','',('AiCore'),('AiCore'),'AiParametric3dEngine','AiCore','');\n").arg(AiSolidMesh::part21Text(fi.fileName()));
    content += QStringLiteral("FILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n");
    content += lines.join(QLatin1Char('\n'));
    content += QStringLiteral("\nENDSEC;\nEND-ISO-10303-21;\n");

    QSaveFile sf(fi.absoluteFilePath());
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Failed to open IFC output file for writing: %1").arg(fi.absoluteFilePath());
        return false;
    }
    sf.write(content.toUtf8());
    if (!AiFileBoundaryPolicy::commitChecked(sf)) {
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
            Vec3 n = AiSolidMesh::cross(AiSolidMesh::sub(b, a), AiSolidMesh::sub(c, a));
            const double len = AiSolidMesh::length(n);
            if (len > 0.0) {
                n.x /= len; n.y /= len; n.z /= len;
            } else {
                n = {0.0, 0.0, 1.0};
            }
            out += QStringLiteral("  facet normal %1 %2 %3\n    outer loop\n")
                       .arg(n.x, 0, 'g', 12).arg(n.y, 0, 'g', 12).arg(n.z, 0, 'g', 12);
            out += QStringLiteral("      vertex %1 %2 %3\n").arg(a.x, 0, 'g', 12).arg(a.y, 0, 'g', 12).arg(a.z, 0, 'g', 12);
            out += QStringLiteral("      vertex %1 %2 %3\n").arg(b.x, 0, 'g', 12).arg(b.y, 0, 'g', 12).arg(b.z, 0, 'g', 12);
            out += QStringLiteral("      vertex %1 %2 %3\n").arg(c.x, 0, 'g', 12).arg(c.y, 0, 'g', 12).arg(c.z, 0, 'g', 12);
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
    if (!AiFileBoundaryPolicy::commitChecked(sf)) {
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
                       .arg(v.x, 0, 'f', 6).arg(v.y, 0, 'f', 6).arg(v.z, 0, 'f', 6);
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
    if (!AiFileBoundaryPolicy::commitChecked(sf)) {
        if (errOut) *errOut = QStringLiteral("Failed to commit OBJ output file: %1").arg(fi.absoluteFilePath());
        return false;
    }
    return true;
}
