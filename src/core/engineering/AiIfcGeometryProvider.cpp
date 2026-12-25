#include "engineering/AiIfcGeometryProvider.h"

#include <QFile>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace
{

constexpr double kPi = 3.14159265358979323846;

struct RawGeomStepEntity
{
    int id = 0;
    QString type;
    QStringList args;
};

QStringList splitTopArgs(const QString& body)
{
    QStringList out;
    QString cur;
    int depth = 0;
    bool inStr = false;
    const int n = body.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = body.at(i);
        if (inStr) {
            cur.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < n && body.at(i + 1) == QLatin1Char('\'')) {
                    cur.append(body.at(++i));
                } else {
                    inStr = false;
                }
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
            cur.append(ch);
        } else if (ch == QLatin1Char('(')) {
            ++depth;
            cur.append(ch);
        } else if (ch == QLatin1Char(')')) {
            if (depth > 0) --depth;
            cur.append(ch);
        } else if (ch == QLatin1Char(',') && depth == 0) {
            out.append(cur.trimmed());
            cur.clear();
        } else {
            cur.append(ch);
        }
    }
    if (!cur.trimmed().isEmpty() || !out.isEmpty()) {
        out.append(cur.trimmed());
    }
    return out;
}

QString unquoteStepStr(const QString& arg)
{
    QString t = arg.trimmed();
    if (t == QLatin1String("$") || t == QLatin1String("*")) {
        return {};
    }
    if (t.startsWith(QLatin1Char('\'')) && t.endsWith(QLatin1Char('\'')) && t.size() >= 2) {
        t = t.mid(1, t.size() - 2);
    }
    return t.trimmed();
}

int refId(const QString& arg)
{
    const QString t = arg.trimmed();
    if (!t.startsWith(QLatin1Char('#'))) {
        return 0;
    }
    bool ok = false;
    const int id = t.mid(1).toInt(&ok);
    return ok ? id : 0;
}

QList<int> refIds(const QString& arg)
{
    QList<int> out;
    QString t = arg.trimmed();
    if (t.startsWith(QLatin1Char('(')) && t.endsWith(QLatin1Char(')'))) {
        t = t.mid(1, t.size() - 2);
    }
    for (const QString& p : t.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const int id = refId(p);
        if (id > 0) out.append(id);
    }
    return out;
}

double stepNum(const QString& arg, double fallback = 0.0)
{
    QString t = arg.trimmed();
    if (t == QLatin1String("$") || t == QLatin1String("*") || t.isEmpty()) {
        return fallback;
    }
    const int lp = t.indexOf(QLatin1Char('('));
    const int rp = t.lastIndexOf(QLatin1Char(')'));
    if (lp > 0 && rp > lp) {
        t = t.mid(lp + 1, rp - lp - 1).trimmed();
    }
    bool ok = false;
    const double v = t.toDouble(&ok);
    return ok ? v : fallback;
}

AiVec3d readCartesianOrDir(const QHash<int, RawGeomStepEntity>& ents, int id, double scale, const AiVec3d& def, bool* okOut = nullptr)
{
    if (okOut) *okOut = false;
    const auto it = ents.constFind(id);
    if (it == ents.constEnd() || it->args.isEmpty()) {
        return def;
    }
    QString c = it->args.first().trimmed();
    if (c.startsWith(QLatin1Char('(')) && c.endsWith(QLatin1Char(')'))) {
        c = c.mid(1, c.size() - 2);
    }
    const QStringList parts = c.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (parts.size() < 2) {
        return def;
    }
    AiVec3d v;
    v.x = stepNum(parts.at(0)) * scale;
    v.y = stepNum(parts.at(1)) * scale;
    v.z = (parts.size() >= 3) ? stepNum(parts.at(2)) * scale : 0.0;
    if (okOut) *okOut = true;
    return v;
}

AiMat4d readAxis2Placement3D(const QHash<int, RawGeomStepEntity>& ents, int placementId, double scaleToM)
{
    if (placementId <= 0) {
        return AiMat4d::identity();
    }
    const auto it = ents.constFind(placementId);
    if (it == ents.constEnd()) {
        return AiMat4d::identity();
    }
    if (it->type == QLatin1String("IFCAXIS2PLACEMENT3D") && !it->args.isEmpty()) {
        const AiVec3d origin = readCartesianOrDir(ents, refId(it->args.at(0)), scaleToM, {0.0, 0.0, 0.0});
        bool hasZ = false;
        const AiVec3d z = (it->args.size() >= 2) ? readCartesianOrDir(ents, refId(it->args.at(1)), 1.0, {0.0, 0.0, 1.0}, &hasZ) : AiVec3d{0.0, 0.0, 1.0};
        bool hasX = false;
        const AiVec3d x = (it->args.size() >= 3) ? readCartesianOrDir(ents, refId(it->args.at(2)), 1.0, {1.0, 0.0, 0.0}, &hasX) : AiVec3d{1.0, 0.0, 0.0};
        return AiMat4d::fromAxis2Placement3D(origin, z, x, hasZ, hasX);
    }
    if (it->type == QLatin1String("IFCCARTESIANTRANSFORMATIONOPERATOR3D") && it->args.size() >= 4) {
        bool h1 = false, h2 = false, h3 = false;
        const AiVec3d a1 = readCartesianOrDir(ents, refId(it->args.at(0)), 1.0, {1.0, 0.0, 0.0}, &h1);
        const AiVec3d a2 = readCartesianOrDir(ents, refId(it->args.at(1)), 1.0, {0.0, 1.0, 0.0}, &h2);
        const AiVec3d origin = readCartesianOrDir(ents, refId(it->args.at(2)), scaleToM, {0.0, 0.0, 0.0});
        const double sc = stepNum(it->args.at(3), 1.0);
        const AiVec3d a3 = (it->args.size() >= 5) ? readCartesianOrDir(ents, refId(it->args.at(4)), 1.0, {0.0, 0.0, 1.0}, &h3) : AiVec3d{0.0, 0.0, 1.0};
        return AiMat4d::fromCartesianTransformOp3D(a1, a2, a3, origin, sc, h1, h2, h3);
    }
    return AiMat4d::identity();
}

struct Profile2DResult
{
    bool ok = false;
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
    double areaM2 = 0.0;
    QList<AiVec3d> polygon2d; // CCW 2D boundary loop without duplicate closing point
    QString note;
};

AiVec3d computeNewellNormal(const QList<AiVec3d>& verts)
{
    double nx = 0.0, ny = 0.0, nz = 0.0;
    const int n = verts.size();
    for (int i = 0; i < n; ++i) {
        const AiVec3d& c = verts.at(i);
        const AiVec3d& nxPt = verts.at((i + 1) % n);
        nx += (c.y - nxPt.y) * (c.z + nxPt.z);
        ny += (c.z - nxPt.z) * (c.x + nxPt.x);
        nz += (c.x - nxPt.x) * (c.y + nxPt.y);
    }
    const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len <= 1e-12) {
        return AiVec3d{0.0, 0.0, 1.0};
    }
    return AiVec3d{nx / len, ny / len, nz / len};
}

double mat3Det(const AiMat4d& mat)
{
    const auto& m = mat.m;
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
         - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
         + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

AiFace3d makeFace3d(QList<AiVec3d> verts, bool flip = false)
{
    if (flip) {
        std::reverse(verts.begin(), verts.end());
    }
    AiFace3d f;
    f.normal = computeNewellNormal(verts);
    f.vertices = std::move(verts);
    return f;
}

struct TriIndex { int a, b, c; };

QList<TriIndex> triangulatePolygon2dEarClip(const QList<AiVec3d>& poly2d)
{
    QList<TriIndex> tris;
    const int n = poly2d.size();
    if (n < 3) return tris;
    if (n == 3) {
        tris.append(TriIndex{0, 1, 2});
        return tris;
    }

    auto cross2d = [](const AiVec3d& o, const AiVec3d& a, const AiVec3d& b) -> double {
        return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
    };
    auto pointInTri = [&](const AiVec3d& p, const AiVec3d& a, const AiVec3d& b, const AiVec3d& c) -> bool {
        const double d1 = cross2d(a, b, p);
        const double d2 = cross2d(b, c, p);
        const double d3 = cross2d(c, a, p);
        const bool hasNeg = (d1 < -1e-12) || (d2 < -1e-12) || (d3 < -1e-12);
        const bool hasPos = (d1 > 1e-12) || (d2 > 1e-12) || (d3 > 1e-12);
        return !(hasNeg && hasPos);
    };

    // Ensure working index list follows CCW order
    double area2 = 0.0;
    for (int i = 0; i < n; ++i) {
        const AiVec3d& p = poly2d.at(i);
        const AiVec3d& q = poly2d.at((i + 1) % n);
        area2 += p.x * q.y - q.x * p.y;
    }
    const bool ccw = (area2 >= 0.0);
    QList<int> idx;
    idx.reserve(n);
    for (int i = 0; i < n; ++i) idx.append(ccw ? i : (n - 1 - i));

    int guard = n * n + 8;
    while (idx.size() > 3 && guard-- > 0) {
        bool clipped = false;
        const int m = idx.size();
        for (int i = 0; i < m; ++i) {
            const int iPrev = idx.at((i + m - 1) % m);
            const int iCur = idx.at(i);
            const int iNext = idx.at((i + 1) % m);
            const AiVec3d& a = poly2d.at(iPrev);
            const AiVec3d& b = poly2d.at(iCur);
            const AiVec3d& c = poly2d.at(iNext);
            if (cross2d(a, b, c) <= 1e-12) {
                continue; // reflex or collinear
            }
            bool containsOther = false;
            for (int k = 0; k < m; ++k) {
                const int ik = idx.at(k);
                if (ik == iPrev || ik == iCur || ik == iNext) continue;
                if (pointInTri(poly2d.at(ik), a, b, c)) {
                    containsOther = true;
                    break;
                }
            }
            if (containsOther) continue;
            if (ccw) {
                tris.append(TriIndex{iPrev, iCur, iNext});
            } else {
                tris.append(TriIndex{iPrev, iNext, iCur});
            }
            idx.removeAt(i);
            clipped = true;
            break;
        }
        if (!clipped) {
            break; // degenerate self-intersecting fallback
        }
    }
    if (idx.size() == 3) {
        if (ccw) {
            tris.append(TriIndex{idx.at(0), idx.at(1), idx.at(2)});
        } else {
            tris.append(TriIndex{idx.at(0), idx.at(2), idx.at(1)});
        }
    }
    if (tris.size() < n - 2) {
        tris.clear();
        for (int i = 1; i + 1 < n; ++i) {
            tris.append(TriIndex{0, i, i + 1});
        }
    }
    return tris;
}

bool isConvexPolygon2d(const QList<AiVec3d>& poly2d)
{
    const int n = poly2d.size();
    if (n <= 3) return true;
    int sign = 0;
    for (int i = 0; i < n; ++i) {
        const AiVec3d& a = poly2d.at(i);
        const AiVec3d& b = poly2d.at((i + 1) % n);
        const AiVec3d& c = poly2d.at((i + 2) % n);
        const double cross = (b.x - a.x) * (c.y - b.y) - (b.y - a.y) * (c.x - b.x);
        if (std::fabs(cross) <= 1e-12) continue;
        const int s = (cross > 0.0) ? 1 : -1;
        if (sign == 0) sign = s;
        else if (s != sign) return false;
    }
    return true;
}

QList<AiFace3d> buildExtrudedSolidFaces(const QList<AiVec3d>& poly2d,
                                        const AiVec3d& uDir,
                                        double depthM,
                                        const AiMat4d& itemWorld)
{
    QList<AiFace3d> faces;
    const int n = poly2d.size();
    if (n < 3 || depthM <= 0.0) {
        return faces;
    }
    QList<AiVec3d> basePts;
    QList<AiVec3d> topPts;
    basePts.reserve(n);
    topPts.reserve(n);
    for (const AiVec3d& p : poly2d) {
        basePts.append(itemWorld.transformPoint(AiVec3d{p.x, p.y, 0.0}));
        topPts.append(itemWorld.transformPoint(AiVec3d{
            p.x + uDir.x * depthM,
            p.y + uDir.y * depthM,
            uDir.z * depthM
        }));
    }
    const bool flip = (uDir.z < 0.0) ^ (mat3Det(itemWorld) < 0.0);
    if (n <= 4 || isConvexPolygon2d(poly2d)) {
        faces.reserve(n + 2);
        // Top cap (+uDir)
        faces.append(makeFace3d(topPts, flip));
        // Bottom cap (-uDir)
        QList<AiVec3d> botVerts = basePts;
        std::reverse(botVerts.begin(), botVerts.end());
        faces.append(makeFace3d(std::move(botVerts), flip));
    } else {
        const QList<TriIndex> tris = triangulatePolygon2dEarClip(poly2d);
        faces.reserve(n + tris.size() * 2);
        for (const TriIndex& t : tris) {
            faces.append(makeFace3d({topPts.at(t.a), topPts.at(t.b), topPts.at(t.c)}, flip));
            faces.append(makeFace3d({basePts.at(t.c), basePts.at(t.b), basePts.at(t.a)}, flip));
        }
    }
    // Side quads
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        faces.append(makeFace3d({basePts.at(i), basePts.at(j), topPts.at(j), topPts.at(i)}, flip));
    }
    return faces;
}

QList<AiFace3d> buildBoxFaces(const AiVec3d& corner,
                              double dx, double dy, double dz,
                              const AiMat4d& parentToWorld)
{
    const AiVec3d v[8] = {
        parentToWorld.transformPoint({corner.x,      corner.y,      corner.z}),
        parentToWorld.transformPoint({corner.x + dx, corner.y,      corner.z}),
        parentToWorld.transformPoint({corner.x + dx, corner.y + dy, corner.z}),
        parentToWorld.transformPoint({corner.x,      corner.y + dy, corner.z}),
        parentToWorld.transformPoint({corner.x,      corner.y,      corner.z + dz}),
        parentToWorld.transformPoint({corner.x + dx, corner.y,      corner.z + dz}),
        parentToWorld.transformPoint({corner.x + dx, corner.y + dy, corner.z + dz}),
        parentToWorld.transformPoint({corner.x,      corner.y + dy, corner.z + dz})
    };
    const bool flip = (mat3Det(parentToWorld) < 0.0);
    return {
        makeFace3d({v[0], v[3], v[2], v[1]}, flip), // -Z
        makeFace3d({v[4], v[5], v[6], v[7]}, flip), // +Z
        makeFace3d({v[0], v[1], v[5], v[4]}, flip), // -Y
        makeFace3d({v[2], v[3], v[7], v[6]}, flip), // +Y
        makeFace3d({v[3], v[0], v[4], v[7]}, flip), // -X
        makeFace3d({v[1], v[2], v[6], v[5]}, flip)  // +X
    };
}

QList<AiVec3d> readPointList2D(const QHash<int, RawGeomStepEntity>& ents, int listId, double scaleToM)
{
    QList<AiVec3d> pts;
    const auto it = ents.constFind(listId);
    if (it == ents.constEnd() || it->type != QLatin1String("IFCCARTESIANPOINTLIST2D") || it->args.isEmpty()) {
        return pts;
    }
    static const QRegularExpression tupleRe(QStringLiteral("\\(([^()]+)\\)"));
    auto matchIt = tupleRe.globalMatch(it->args.first());
    while (matchIt.hasNext()) {
        const QStringList nums = matchIt.next().captured(1).split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (nums.size() >= 2) {
            pts.append(AiVec3d{
                stepNum(nums.at(0)) * scaleToM,
                stepNum(nums.at(1)) * scaleToM,
                0.0
            });
        }
    }
    return pts;
}

void appendArc3Pt2D(const AiVec3d& p1, const AiVec3d& p2, const AiVec3d& p3, QList<AiVec3d>& outPts)
{
    const double ax = p1.x, ay = p1.y;
    const double bx = p2.x, by = p2.y;
    const double cx = p3.x, cy = p3.y;
    const double d = 2.0 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
    if (std::fabs(d) < 1e-12) {
        outPts.append(p2);
        outPts.append(p3);
        return;
    }
    const double a2 = ax * ax + ay * ay;
    const double b2 = bx * bx + by * by;
    const double c2 = cx * cx + cy * cy;
    const double ux = (a2 * (by - cy) + b2 * (cy - ay) + c2 * (ay - by)) / d;
    const double uy = (a2 * (cx - bx) + b2 * (ax - cx) + c2 * (bx - ax)) / d;
    const double r = std::hypot(ax - ux, ay - uy);
    if (r <= 1e-12) {
        outPts.append(p2);
        outPts.append(p3);
        return;
    }
    const double t1 = std::atan2(ay - uy, ax - ux);
    const double t2 = std::atan2(by - uy, bx - ux);
    const double t3 = std::atan2(cy - uy, cx - ux);
    auto normPos = [](double a) {
        while (a < 0.0) a += 2.0 * kPi;
        while (a >= 2.0 * kPi) a -= 2.0 * kPi;
        return a;
    };
    const double d2Pos = normPos(t2 - t1);
    const double d3Pos = normPos(t3 - t1);
    const double sweep = (d2Pos < d3Pos) ? d3Pos : -(2.0 * kPi - d3Pos);
    constexpr int kSegs = 6;
    for (int s = 1; s <= kSegs; ++s) {
        const double ang = t1 + sweep * (double(s) / double(kSegs));
        outPts.append(AiVec3d{ux + r * std::cos(ang), uy + r * std::sin(ang), 0.0});
    }
}

QList<AiVec3d> readIndexedPolyCurve2D(const QHash<int, RawGeomStepEntity>& ents, int curveId, double scaleToM)
{
    QList<AiVec3d> out;
    const auto it = ents.constFind(curveId);
    if (it == ents.constEnd() || it->type != QLatin1String("IFCINDEXEDPOLYCURVE") || it->args.isEmpty()) {
        return out;
    }
    const QList<AiVec3d> coordList = readPointList2D(ents, refId(it->args.at(0)), scaleToM);
    if (coordList.isEmpty()) {
        return out;
    }
    const QString segsArg = (it->args.size() >= 2) ? it->args.at(1).trimmed() : QString();
    if (segsArg.isEmpty() || segsArg == QLatin1String("$") || segsArg == QLatin1String("*")) {
        return coordList;
    }

    static const QRegularExpression segRe(
        QStringLiteral("(IFCLINEINDEX|IFCARCINDEX)\\s*\\(\\s*\\(([^()]*)\\)\\s*\\)"),
        QRegularExpression::CaseInsensitiveOption);
    auto mIt = segRe.globalMatch(segsArg);
    bool matchedAny = false;
    while (mIt.hasNext()) {
        matchedAny = true;
        const auto m = mIt.next();
        const QString kind = m.captured(1).toUpper();
        const QStringList toks = m.captured(2).split(QLatin1Char(','), Qt::SkipEmptyParts);
        QList<int> indices;
        for (const QString& tk : toks) {
            bool ok = false;
            const int idx1 = tk.trimmed().toInt(&ok);
            if (ok && idx1 >= 1 && idx1 <= coordList.size()) {
                indices.append(idx1 - 1);
            }
        }
        if (indices.isEmpty()) continue;
        if (kind == QLatin1String("IFCLINEINDEX")) {
            for (int id0 : indices) {
                const AiVec3d& pt = coordList.at(id0);
                if (out.isEmpty() ||
                    std::fabs(out.last().x - pt.x) > 1e-9 ||
                    std::fabs(out.last().y - pt.y) > 1e-9) {
                    out.append(pt);
                }
            }
        } else if (kind == QLatin1String("IFCARCINDEX") && indices.size() >= 3) {
            const AiVec3d& p1 = coordList.at(indices.at(0));
            const AiVec3d& p2 = coordList.at(indices.at(1));
            const AiVec3d& p3 = coordList.at(indices.at(2));
            if (out.isEmpty() ||
                std::fabs(out.last().x - p1.x) > 1e-9 ||
                std::fabs(out.last().y - p1.y) > 1e-9) {
                out.append(p1);
            }
            appendArc3Pt2D(p1, p2, p3, out);
        }
    }
    return matchedAny ? out : coordList;
}

bool finalizeArbitraryClosedProfile(QList<AiVec3d> pts, Profile2DResult& res)
{
    QList<AiVec3d> clean;
    clean.reserve(pts.size());
    for (const AiVec3d& p : pts) {
        if (clean.isEmpty() ||
            std::fabs(clean.last().x - p.x) > 1e-9 ||
            std::fabs(clean.last().y - p.y) > 1e-9) {
            clean.append(p);
        }
    }
    if (clean.size() >= 4) {
        const AiVec3d& a = clean.first();
        const AiVec3d& b = clean.last();
        if (std::fabs(a.x - b.x) < 1e-9 && std::fabs(a.y - b.y) < 1e-9) {
            clean.removeLast();
        }
    }
    if (clean.size() < 3) {
        return false;
    }
    res.minX = 1e18; res.minY = 1e18;
    res.maxX = -1e18; res.maxY = -1e18;
    double area2 = 0.0;
    for (int i = 0; i < clean.size(); ++i) {
        const AiVec3d& a = clean.at(i);
        const AiVec3d& b = clean.at((i + 1) % clean.size());
        res.minX = std::min(res.minX, a.x);
        res.minY = std::min(res.minY, a.y);
        res.maxX = std::max(res.maxX, a.x);
        res.maxY = std::max(res.maxY, a.y);
        area2 += (a.x * b.y - b.x * a.y);
    }
    if (area2 < 0.0) {
        std::reverse(clean.begin(), clean.end());
    }
    res.polygon2d = std::move(clean);
    res.areaM2 = std::fabs(area2) * 0.5;
    res.ok = (res.areaM2 > 1e-12);
    return res.ok;
}

struct StyleRgb { double r = 0.0, g = 0.0, b = 0.0; bool valid = false; };

StyleRgb resolveSurfaceStyleRgb(const QHash<int, RawGeomStepEntity>& ents, int styleId, int depth = 0)
{
    if (styleId <= 0 || depth > 5) return {};
    const auto it = ents.constFind(styleId);
    if (it == ents.constEnd()) return {};
    if (it->type == QLatin1String("IFCCOLOURRGB") && it->args.size() >= 4) {
        return StyleRgb{
            qBound(0.0, stepNum(it->args.at(1)), 1.0),
            qBound(0.0, stepNum(it->args.at(2)), 1.0),
            qBound(0.0, stepNum(it->args.at(3)), 1.0),
            true
        };
    }
    if (it->type == QLatin1String("IFCSURFACESTYLESHADING") ||
        it->type == QLatin1String("IFCSURFACESTYLERENDERING")) {
        if (!it->args.isEmpty()) {
            return resolveSurfaceStyleRgb(ents, refId(it->args.at(0)), depth + 1);
        }
        return {};
    }
    if (it->type == QLatin1String("IFCSURFACESTYLE") && it->args.size() >= 3) {
        for (int sid : refIds(it->args.at(2))) {
            const StyleRgb rgb = resolveSurfaceStyleRgb(ents, sid, depth + 1);
            if (rgb.valid) return rgb;
        }
        return {};
    }
    if (it->type == QLatin1String("IFCPRESENTATIONSTYLEASSIGNMENT") && !it->args.isEmpty()) {
        for (int sid : refIds(it->args.at(0))) {
            const StyleRgb rgb = resolveSurfaceStyleRgb(ents, sid, depth + 1);
            if (rgb.valid) return rgb;
        }
        return {};
    }
    return {};
}

QHash<int, StyleRgb> buildItemStyleRgbMap(const QHash<int, RawGeomStepEntity>& ents)
{
    QHash<int, StyleRgb> map;
    for (auto it = ents.constBegin(); it != ents.constEnd(); ++it) {
        if (it->type != QLatin1String("IFCSTYLEDITEM") || it->args.size() < 2) continue;
        const int targetItemId = refId(it->args.at(0));
        if (targetItemId <= 0) continue;
        for (int sid : refIds(it->args.at(1))) {
            const StyleRgb rgb = resolveSurfaceStyleRgb(ents, sid);
            if (rgb.valid) {
                map.insert(targetItemId, rgb);
                break;
            }
        }
    }
    return map;
}

QList<AiFace3d> extractFacetedBrepFaces(const QHash<int, RawGeomStepEntity>& ents,
                                        int itemId,
                                        const AiMat4d& parentToWorld,
                                        double scaleToM)
{
    QList<AiFace3d> faces;
    const auto brepIt = ents.constFind(itemId);
    if (brepIt == ents.constEnd() || brepIt->args.isEmpty()) {
        return faces;
    }
    const bool flipMat = (mat3Det(parentToWorld) < 0.0);
    const int shellId = refId(brepIt->args.first());
    const auto shellIt = ents.constFind(shellId);
    if (shellIt == ents.constEnd() || shellIt->args.isEmpty()) {
        return faces;
    }
    for (int faceId : refIds(shellIt->args.first())) {
        const auto faceIt = ents.constFind(faceId);
        if (faceIt == ents.constEnd() || faceIt->args.isEmpty()) continue;
        for (int boundId : refIds(faceIt->args.first())) {
            const auto bIt = ents.constFind(boundId);
            if (bIt == ents.constEnd() || bIt->args.isEmpty()) continue;
            if (bIt->type != QLatin1String("IFCFACEOUTERBOUND") && bIt->type != QLatin1String("IFCFACEBOUND")) {
                continue;
            }
            const bool sameSense = (bIt->args.size() < 2) ||
                                   (bIt->args.at(1).trimmed().compare(QLatin1String(".F."), Qt::CaseInsensitive) != 0);
            const auto loopIt = ents.constFind(refId(bIt->args.first()));
            if (loopIt == ents.constEnd() || loopIt->type != QLatin1String("IFCPOLYLOOP") || loopIt->args.isEmpty()) {
                continue;
            }
            QList<AiVec3d> verts;
            for (int pid : refIds(loopIt->args.first())) {
                bool ok = false;
                const AiVec3d pt = readCartesianOrDir(ents, pid, scaleToM, {}, &ok);
                if (ok) verts.append(parentToWorld.transformPoint(pt));
            }
            if (verts.size() >= 3) {
                faces.append(makeFace3d(std::move(verts), (!sameSense) ^ flipMat));
            }
            if (bIt->type == QLatin1String("IFCFACEOUTERBOUND")) {
                break;
            }
        }
    }
    return faces;
}

QList<AiFace3d> extractTriangulatedFaceSetFaces(const QHash<int, RawGeomStepEntity>& ents,
                                                int itemId,
                                                const AiMat4d& parentToWorld,
                                                double scaleToM)
{
    QList<AiFace3d> faces;
    const auto tfsIt = ents.constFind(itemId);
    if (tfsIt == ents.constEnd() || tfsIt->args.size() < 4) {
        return faces;
    }
    const auto coordIt = ents.constFind(refId(tfsIt->args.first()));
    if (coordIt == ents.constEnd() || coordIt->type != QLatin1String("IFCCARTESIANPOINTLIST3D") || coordIt->args.isEmpty()) {
        return faces;
    }
    QList<AiVec3d> pts;
    static const QRegularExpression tupleRe(QStringLiteral("\\(([^()]+)\\)"));
    auto ptMatchIt = tupleRe.globalMatch(coordIt->args.first());
    while (ptMatchIt.hasNext()) {
        const QStringList nums = ptMatchIt.next().captured(1).split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (nums.size() >= 3) {
            const AiVec3d lp{
                stepNum(nums.at(0)) * scaleToM,
                stepNum(nums.at(1)) * scaleToM,
                stepNum(nums.at(2)) * scaleToM
            };
            pts.append(parentToWorld.transformPoint(lp));
        }
    }
    if (pts.size() < 3) {
        return faces;
    }
    const bool flipMat = (mat3Det(parentToWorld) < 0.0);
    // IFC4: IfcTriangulatedFaceSet(Coordinates, Normals, Closed, CoordIndex, PnIndex)
    int coordIdxArg = -1;
    if (tfsIt->args.size() >= 4 && tfsIt->args.at(3).contains(QStringLiteral("(("))) {
        coordIdxArg = 3;
    } else {
        for (int ai = 2; ai < std::min<int>(tfsIt->args.size(), 5); ++ai) {
            if (tfsIt->args.at(ai).contains(QStringLiteral("(("))) {
                coordIdxArg = ai;
                break;
            }
        }
    }
    if (coordIdxArg < 0) {
        return faces;
    }
    auto triMatchIt = tupleRe.globalMatch(tfsIt->args.at(coordIdxArg));
    while (triMatchIt.hasNext()) {
        const QStringList idxParts = triMatchIt.next().captured(1).split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (idxParts.size() < 3) continue;
        bool ok0 = false, ok1 = false, ok2 = false;
        const int i0 = idxParts.at(0).trimmed().toInt(&ok0) - 1;
        const int i1 = idxParts.at(1).trimmed().toInt(&ok1) - 1;
        const int i2 = idxParts.at(2).trimmed().toInt(&ok2) - 1;
        if (!ok0 || !ok1 || !ok2) continue;
        if (i0 < 0 || i1 < 0 || i2 < 0 || i0 >= pts.size() || i1 >= pts.size() || i2 >= pts.size()) continue;
        faces.append(makeFace3d({pts.at(i0), pts.at(i1), pts.at(i2)}, flipMat));
    }
    return faces;
}

QList<AiFace3d> extractPolygonalFaceSetFaces(const QHash<int, RawGeomStepEntity>& ents,
                                             int itemId,
                                             const AiMat4d& parentToWorld,
                                             double scaleToM)
{
    QList<AiFace3d> faces;
    const auto pfsIt = ents.constFind(itemId);
    // IFC4: IfcPolygonalFaceSet(Coordinates, Closed, Faces, PnIndex)
    if (pfsIt == ents.constEnd() || pfsIt->args.size() < 3) {
        return faces;
    }
    const auto coordIt = ents.constFind(refId(pfsIt->args.first()));
    if (coordIt == ents.constEnd() || coordIt->type != QLatin1String("IFCCARTESIANPOINTLIST3D") || coordIt->args.isEmpty()) {
        return faces;
    }
    QList<AiVec3d> pts;
    static const QRegularExpression tupleRe(QStringLiteral("\\(([^()]+)\\)"));
    auto ptMatchIt = tupleRe.globalMatch(coordIt->args.first());
    while (ptMatchIt.hasNext()) {
        const QStringList nums = ptMatchIt.next().captured(1).split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (nums.size() >= 3) {
            const AiVec3d lp{
                stepNum(nums.at(0)) * scaleToM,
                stepNum(nums.at(1)) * scaleToM,
                stepNum(nums.at(2)) * scaleToM
            };
            pts.append(parentToWorld.transformPoint(lp));
        }
    }
    if (pts.size() < 3) {
        return faces;
    }
    QList<int> pnIndex;
    if (pfsIt->args.size() >= 4) {
        QString pnRaw = pfsIt->args.at(3).trimmed();
        if (pnRaw.startsWith(QLatin1Char('(')) && pnRaw.endsWith(QLatin1Char(')'))) {
            pnRaw = pnRaw.mid(1, pnRaw.size() - 2);
            for (const QString& tok : pnRaw.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                bool ok = false;
                const int idx = tok.trimmed().toInt(&ok) - 1;
                pnIndex.append(ok ? idx : -1);
            }
        }
    }
    const bool flipMat = (mat3Det(parentToWorld) < 0.0);
    for (int faceEntId : refIds(pfsIt->args.at(2))) {
        const auto fIt = ents.constFind(faceEntId);
        if (fIt == ents.constEnd() || fIt->args.isEmpty()) continue;
        if (fIt->type != QLatin1String("IFCINDEXEDPOLYGONALFACE") &&
            fIt->type != QLatin1String("IFCINDEXEDPOLYGONALFACEWITHVOIDS")) {
            continue;
        }
        QString idxRaw = fIt->args.first().trimmed();
        if (idxRaw.startsWith(QLatin1Char('(')) && idxRaw.endsWith(QLatin1Char(')'))) {
            idxRaw = idxRaw.mid(1, idxRaw.size() - 2);
        }
        QList<AiVec3d> verts;
        for (const QString& tok : idxRaw.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            bool ok = false;
            int idx = tok.trimmed().toInt(&ok) - 1;
            if (!ok) continue;
            if (!pnIndex.isEmpty()) {
                if (idx < 0 || idx >= pnIndex.size()) continue;
                idx = pnIndex.at(idx);
            }
            if (idx >= 0 && idx < pts.size()) {
                verts.append(pts.at(idx));
            }
        }
        if (verts.size() >= 3) {
            faces.append(makeFace3d(std::move(verts), flipMat));
        }
    }
    return faces;
}

double computeSignedMeshVolumeM3(const QList<AiFace3d>& faces)
{
    double signedSum6 = 0.0;
    for (const AiFace3d& f : faces) {
        if (f.vertices.size() < 3) continue;
        const AiVec3d& v0 = f.vertices.at(0);
        for (int i = 1; i + 1 < f.vertices.size(); ++i) {
            const AiVec3d& v1 = f.vertices.at(i);
            const AiVec3d& v2 = f.vertices.at(i + 1);
            const double cx = v1.y * v2.z - v1.z * v2.y;
            const double cy = v1.z * v2.x - v1.x * v2.z;
            const double cz = v1.x * v2.y - v1.y * v2.x;
            signedSum6 += v0.x * cx + v0.y * cy + v0.z * cz;
        }
    }
    return std::abs(signedSum6) / 6.0;
}

Profile2DResult readProfile2D(const QHash<int, RawGeomStepEntity>& ents, int profileId, double scaleToM)
{
    Profile2DResult res;
    const auto it = ents.constFind(profileId);
    if (it == ents.constEnd()) {
        res.note = QStringLiteral("missing_profile_%1").arg(profileId);
        return res;
    }

    auto readAxis2D = [&](int posId, AiVec3d* offsetOut, double* angleRadOut) {
        *offsetOut = {0.0, 0.0, 0.0};
        *angleRadOut = 0.0;
        const auto pit = ents.constFind(posId);
        if (pit != ents.constEnd() && pit->type == QLatin1String("IFCAXIS2PLACEMENT2D") && !pit->args.isEmpty()) {
            *offsetOut = readCartesianOrDir(ents, refId(pit->args.at(0)), scaleToM, {0.0, 0.0, 0.0});
            if (pit->args.size() >= 2) {
                bool hasDir = false;
                const AiVec3d dir = readCartesianOrDir(ents, refId(pit->args.at(1)), 1.0, {1.0, 0.0, 0.0}, &hasDir);
                if (hasDir) {
                    *angleRadOut = std::atan2(dir.y, dir.x);
                }
            }
        }
    };

    if (it->type == QLatin1String("IFCRECTANGLEPROFILEDEF") && it->args.size() >= 5) {
        const double xDim = stepNum(it->args.at(3)) * scaleToM;
        const double yDim = stepNum(it->args.at(4)) * scaleToM;
        if (xDim <= 0.0 || yDim <= 0.0) {
            res.note = QStringLiteral("invalid_rectangle_dims");
            return res;
        }
        AiVec3d off;
        double ang = 0.0;
        readAxis2D(refId(it->args.at(2)), &off, &ang);
        const double hx = xDim * 0.5;
        const double hy = yDim * 0.5;
        const double c = std::cos(ang);
        const double s = std::sin(ang);
        const double xs[4] = {-hx, hx, hx, -hx};
        const double ys[4] = {-hy, -hy, hy, hy};
        res.minX = 1e18; res.minY = 1e18;
        res.maxX = -1e18; res.maxY = -1e18;
        res.polygon2d.reserve(4);
        for (int i = 0; i < 4; ++i) {
            const double px = off.x + xs[i] * c - ys[i] * s;
            const double py = off.y + xs[i] * s + ys[i] * c;
            res.polygon2d.append(AiVec3d{px, py, 0.0});
            res.minX = std::min(res.minX, px);
            res.minY = std::min(res.minY, py);
            res.maxX = std::max(res.maxX, px);
            res.maxY = std::max(res.maxY, py);
        }
        res.areaM2 = xDim * yDim;
        res.ok = true;
        return res;
    }

    if (it->type == QLatin1String("IFCCIRCLEPROFILEDEF") && it->args.size() >= 4) {
        const double r = stepNum(it->args.at(3)) * scaleToM;
        if (r <= 0.0) {
            res.note = QStringLiteral("invalid_circle_radius");
            return res;
        }
        AiVec3d off;
        double ang = 0.0;
        readAxis2D(refId(it->args.at(2)), &off, &ang);
        constexpr int kCircleSegs = 16;
        res.polygon2d.reserve(kCircleSegs);
        for (int i = 0; i < kCircleSegs; ++i) {
            const double a = ang + (2.0 * kPi * i) / kCircleSegs;
            res.polygon2d.append(AiVec3d{off.x + r * std::cos(a), off.y + r * std::sin(a), 0.0});
        }
        res.minX = off.x - r;
        res.minY = off.y - r;
        res.maxX = off.x + r;
        res.maxY = off.y + r;
        res.areaM2 = kPi * r * r;
        res.ok = true;
        return res;
    }

    if ((it->type == QLatin1String("IFCARBITRARYCLOSEDPROFILEDEF") ||
         it->type == QLatin1String("IFCARBITRARYPROFILEDEFWITHVOIDS")) &&
        it->args.size() >= 3) {
        const int curveId = refId(it->args.at(2));
        const auto polyIt = ents.constFind(curveId);
        if (polyIt != ents.constEnd() && polyIt->type == QLatin1String("IFCPOLYLINE") && !polyIt->args.isEmpty()) {
            const QList<int> ptIds = refIds(polyIt->args.first());
            QList<AiVec3d> pts;
            for (int pid : ptIds) {
                bool ptOk = false;
                const AiVec3d p = readCartesianOrDir(ents, pid, scaleToM, {}, &ptOk);
                if (ptOk) pts.append(p);
            }
            if (finalizeArbitraryClosedProfile(std::move(pts), res)) {
                return res;
            }
        } else if (polyIt != ents.constEnd() && polyIt->type == QLatin1String("IFCINDEXEDPOLYCURVE")) {
            QList<AiVec3d> pts = readIndexedPolyCurve2D(ents, curveId, scaleToM);
            if (finalizeArbitraryClosedProfile(std::move(pts), res)) {
                return res;
            }
        }
    }

    res.note = QStringLiteral("unsupported_profile:%1").arg(it->type);
    return res;
}

void collectCartesianPointsRecursive(const QHash<int, RawGeomStepEntity>& ents,
                                     int entityId,
                                     double scaleToM,
                                     QSet<int>& visited,
                                     QList<AiVec3d>& outPts,
                                     int depth = 0)
{
    if (entityId <= 0 || depth > 8 || visited.contains(entityId)) {
        return;
    }
    visited.insert(entityId);
    const auto it = ents.constFind(entityId);
    if (it == ents.constEnd()) {
        return;
    }
    if (it->type == QLatin1String("IFCCARTESIANPOINT")) {
        bool ok = false;
        const AiVec3d pt = readCartesianOrDir(ents, entityId, scaleToM, {}, &ok);
        if (ok) outPts.append(pt);
        return;
    }
    if (it->type == QLatin1String("IFCCARTESIANPOINTLIST2D") && !it->args.isEmpty()) {
        outPts.append(readPointList2D(ents, entityId, scaleToM));
        return;
    }
    if (it->type == QLatin1String("IFCCARTESIANPOINTLIST3D") && !it->args.isEmpty()) {
        const QString raw = it->args.first();
        static const QRegularExpression re(QStringLiteral("\\(([^()]+)\\)"));
        auto matchIt = re.globalMatch(raw);
        while (matchIt.hasNext()) {
            const QStringList nums = matchIt.next().captured(1).split(QLatin1Char(','), Qt::SkipEmptyParts);
            if (nums.size() >= 3) {
                outPts.append(AiVec3d{
                    stepNum(nums.at(0)) * scaleToM,
                    stepNum(nums.at(1)) * scaleToM,
                    stepNum(nums.at(2)) * scaleToM
                });
            }
        }
        return;
    }
    for (const QString& arg : it->args) {
        if (!arg.contains(QLatin1Char('#'))) continue;
        for (int childId : refIds(arg)) {
            collectCartesianPointsRecursive(ents, childId, scaleToM, visited, outPts, depth + 1);
        }
    }
}

struct ItemGeomExtract
{
    AiIfcGeometryAccuracy accuracy = AiIfcGeometryAccuracy::UnsupportedRepresentation;
    QString repType;
    AiAabb3d worldBounds;
    double grossVolumeM3 = 0.0;
    bool isMappedReuse = false;
    int mappedSourceStepId = 0;
    bool hasFallbackMarker = false;
    QList<AiFace3d> surfaceFaces;
    QString note;
};

ItemGeomExtract extractRepresentationItem(const QHash<int, RawGeomStepEntity>& ents,
                                          int itemId,
                                          const AiMat4d& parentToWorld,
                                          double scaleToM,
                                          int depth = 0)
{
    ItemGeomExtract res;
    if (depth > 8) {
        res.accuracy = AiIfcGeometryAccuracy::UnsupportedRepresentation;
        res.hasFallbackMarker = true;
        res.note = QStringLiteral("representation_depth_limit");
        return res;
    }
    const auto it = ents.constFind(itemId);
    if (it == ents.constEnd()) {
        res.accuracy = AiIfcGeometryAccuracy::MissingRepresentation;
        res.note = QStringLiteral("missing_rep_entity_%1").arg(itemId);
        return res;
    }
    res.repType = it->type;

    if (it->type == QLatin1String("IFCEXTRUDEDAREASOLID") && it->args.size() >= 4) {
        const Profile2DResult prof = readProfile2D(ents, refId(it->args.at(0)), scaleToM);
        if (!prof.ok) {
            res.accuracy = AiIfcGeometryAccuracy::UnsupportedRepresentation;
            res.hasFallbackMarker = true;
            res.note = prof.note;
            return res;
        }
        const AiMat4d localMat = readAxis2Placement3D(ents, refId(it->args.at(1)), scaleToM);
        bool hasDir = false;
        const AiVec3d dir = readCartesianOrDir(ents, refId(it->args.at(2)), 1.0, {0.0, 0.0, 1.0}, &hasDir);
        const double depthM = stepNum(it->args.at(3)) * scaleToM;
        if (depthM <= 0.0 || !hasDir) {
            res.accuracy = AiIfcGeometryAccuracy::UnsupportedRepresentation;
            res.hasFallbackMarker = true;
            res.note = QStringLiteral("invalid_extrusion_depth_or_direction");
            return res;
        }
        const double dirLen = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
        const AiVec3d uDir = (dirLen > 1e-12)
            ? AiVec3d{dir.x / dirLen, dir.y / dirLen, dir.z / dirLen}
            : AiVec3d{0.0, 0.0, 1.0};

        const AiMat4d itemWorld = AiMat4d::multiply(parentToWorld, localMat);
        res.surfaceFaces = buildExtrudedSolidFaces(prof.polygon2d, uDir, depthM, itemWorld);
        if (!res.surfaceFaces.isEmpty()) {
            for (const AiFace3d& f : res.surfaceFaces) {
                for (const AiVec3d& pt : f.vertices) {
                    res.worldBounds.includePoint(pt);
                }
            }
        } else {
            const double px[2] = {prof.minX, prof.maxX};
            const double py[2] = {prof.minY, prof.maxY};
            for (int ix = 0; ix < 2; ++ix) {
                for (int iy = 0; iy < 2; ++iy) {
                    const AiVec3d basePt{px[ix], py[iy], 0.0};
                    const AiVec3d topPt{
                        px[ix] + uDir.x * depthM,
                        py[iy] + uDir.y * depthM,
                        uDir.z * depthM
                    };
                    res.worldBounds.includePoint(itemWorld.transformPoint(basePt));
                    res.worldBounds.includePoint(itemWorld.transformPoint(topPt));
                }
            }
        }
        res.grossVolumeM3 = prof.areaM2 * depthM * std::fabs(uDir.z > 1e-6 ? uDir.z : 1.0);
        if (res.grossVolumeM3 <= 0.0) {
            res.grossVolumeM3 = prof.areaM2 * depthM;
        }
        res.accuracy = AiIfcGeometryAccuracy::ExactSubset;
        res.note = QStringLiteral("exact_extruded_area_solid");
        return res;
    }

    if (it->type == QLatin1String("IFCMAPPEDITEM") && it->args.size() >= 2) {
        const int repMapId = refId(it->args.at(0));
        const auto mapIt = ents.constFind(repMapId);
        if (mapIt == ents.constEnd() || mapIt->type != QLatin1String("IFCREPRESENTATIONMAP") || mapIt->args.size() < 2) {
            res.accuracy = AiIfcGeometryAccuracy::UnsupportedRepresentation;
            res.hasFallbackMarker = true;
            res.note = QStringLiteral("invalid_representation_map");
            return res;
        }
        const AiMat4d mapOriginMat = readAxis2Placement3D(ents, refId(mapIt->args.at(0)), scaleToM);
        const AiMat4d targetMat = readAxis2Placement3D(ents, refId(it->args.at(1)), scaleToM);
        const AiMat4d combinedWorld = AiMat4d::multiply(parentToWorld, AiMat4d::multiply(targetMat, mapOriginMat));

        const int mappedRepId = refId(mapIt->args.at(1));
        const auto mappedRepIt = ents.constFind(mappedRepId);
        if (mappedRepIt == ents.constEnd() || mappedRepIt->args.size() < 4) {
            res.accuracy = AiIfcGeometryAccuracy::UnsupportedRepresentation;
            res.hasFallbackMarker = true;
            res.note = QStringLiteral("missing_mapped_shape_representation");
            return res;
        }
        const QList<int> subItems = refIds(mappedRepIt->args.at(3));
        if (subItems.isEmpty()) {
            res.accuracy = AiIfcGeometryAccuracy::MissingRepresentation;
            res.note = QStringLiteral("empty_mapped_representation");
            return res;
        }

        res.accuracy = AiIfcGeometryAccuracy::ExactSubset;
        res.isMappedReuse = true;
        res.mappedSourceStepId = repMapId;
        res.repType = QStringLiteral("MappedRepresentation");
        for (int subId : subItems) {
            const ItemGeomExtract sub = extractRepresentationItem(ents, subId, combinedWorld, scaleToM, depth + 1);
            if (sub.worldBounds.valid) {
                res.worldBounds.includeBox(sub.worldBounds);
                res.grossVolumeM3 += sub.grossVolumeM3;
            }
            res.surfaceFaces.append(sub.surfaceFaces);
            if (static_cast<int>(sub.accuracy) > static_cast<int>(res.accuracy)) {
                res.accuracy = sub.accuracy;
            }
            if (sub.hasFallbackMarker) res.hasFallbackMarker = true;
            res.note = sub.note;
        }
        return res;
    }

    if (it->type == QLatin1String("IFCBOUNDINGBOX") && it->args.size() >= 4) {
        const AiVec3d corner = readCartesianOrDir(ents, refId(it->args.at(0)), scaleToM, {0.0, 0.0, 0.0});
        const double dx = stepNum(it->args.at(1)) * scaleToM;
        const double dy = stepNum(it->args.at(2)) * scaleToM;
        const double dz = stepNum(it->args.at(3)) * scaleToM;
        if (dx > 0.0 && dy > 0.0 && dz > 0.0) {
            for (int ix = 0; ix < 2; ++ix) {
                for (int iy = 0; iy < 2; ++iy) {
                    for (int iz = 0; iz < 2; ++iz) {
                        res.worldBounds.includePoint(parentToWorld.transformPoint(AiVec3d{
                            corner.x + (ix ? dx : 0.0),
                            corner.y + (iy ? dy : 0.0),
                            corner.z + (iz ? dz : 0.0)
                        }));
                    }
                }
            }
            res.surfaceFaces = buildBoxFaces(corner, dx, dy, dz, parentToWorld);
            res.grossVolumeM3 = dx * dy * dz;
            res.accuracy = AiIfcGeometryAccuracy::ApproximatedBounding;
            res.note = QStringLiteral("ifc_bounding_box_approximation");
            return res;
        }
    }

    if (it->type == QLatin1String("IFCFACETEDBREP") ||
        it->type == QLatin1String("IFCTRIANGULATEDFACESET") ||
        it->type == QLatin1String("IFCPOLYGONALFACESET")) {
        QList<AiFace3d> meshFaces;
        if (it->type == QLatin1String("IFCFACETEDBREP")) {
            meshFaces = extractFacetedBrepFaces(ents, itemId, parentToWorld, scaleToM);
        } else if (it->type == QLatin1String("IFCTRIANGULATEDFACESET")) {
            meshFaces = extractTriangulatedFaceSetFaces(ents, itemId, parentToWorld, scaleToM);
        } else {
            meshFaces = extractPolygonalFaceSetFaces(ents, itemId, parentToWorld, scaleToM);
        }
        if (!meshFaces.isEmpty()) {
            res.surfaceFaces = meshFaces;
            for (const AiFace3d& f : meshFaces) {
                for (const AiVec3d& p : f.vertices) {
                    res.worldBounds.includePoint(p);
                }
            }
            const double signedVol = computeSignedMeshVolumeM3(meshFaces);
            res.grossVolumeM3 = (signedVol > 1e-12) ? signedVol : res.worldBounds.volumeM3();
            res.accuracy = AiIfcGeometryAccuracy::ApproximatedBounding;
            res.note = QStringLiteral("tessellated_aabb_approximation");
            return res;
        }
        QSet<int> visited;
        QList<AiVec3d> pts;
        collectCartesianPointsRecursive(ents, itemId, scaleToM, visited, pts);
        if (!pts.isEmpty()) {
            for (const AiVec3d& p : pts) {
                res.worldBounds.includePoint(parentToWorld.transformPoint(p));
            }
            res.grossVolumeM3 = res.worldBounds.volumeM3();
            res.accuracy = AiIfcGeometryAccuracy::ApproximatedBounding;
            res.note = QStringLiteral("tessellated_aabb_approximation");
            return res;
        }
    }

    // Explicitly flag unsupported representations rather than faking a silent empty solid
    res.accuracy = AiIfcGeometryAccuracy::UnsupportedRepresentation;
    res.hasFallbackMarker = true;
    res.note = QStringLiteral("unsupported_representation:%1").arg(it->type);
    return res;
}

AiMat4d resolveLocalPlacementWorld(const QHash<int, RawGeomStepEntity>& ents,
                                   int placementId,
                                   double scaleToM,
                                   QHash<int, AiMat4d>& cache,
                                   QSet<int>& visiting)
{
    if (placementId <= 0) {
        return AiMat4d::identity();
    }
    if (cache.contains(placementId)) {
        return cache.value(placementId);
    }
    if (visiting.contains(placementId)) {
        return AiMat4d::identity();
    }
    const auto it = ents.constFind(placementId);
    if (it == ents.constEnd() || it->type != QLatin1String("IFCLOCALPLACEMENT") || it->args.size() < 2) {
        return AiMat4d::identity();
    }
    visiting.insert(placementId);
    const AiMat4d parentMat = resolveLocalPlacementWorld(ents, refId(it->args.at(0)), scaleToM, cache, visiting);
    const AiMat4d localMat = readAxis2Placement3D(ents, refId(it->args.at(1)), scaleToM);
    const AiMat4d combined = AiMat4d::multiply(parentMat, localMat);
    visiting.remove(placementId);
    cache.insert(placementId, combined);
    return combined;
}

void extractEntityShapeFromRaw(const QHash<int, RawGeomStepEntity>& ents,
                               int stepId,
                               const AiMat4d& worldMatrix,
                               double scaleToM,
                               AiIfcElementGeometry& geom,
                               const QHash<int, StyleRgb>* itemStyles = nullptr)
{
    const auto entIt = ents.constFind(stepId);
    int prodShapeId = 0;
    if (entIt != ents.constEnd() && entIt->args.size() >= 7) {
        prodShapeId = refId(entIt->args.at(6));
    }

    QList<int> shapeRepIds;
    if (prodShapeId > 0) {
        const auto psIt = ents.constFind(prodShapeId);
        if (psIt != ents.constEnd() && psIt->type == QLatin1String("IFCPRODUCTDEFINITIONSHAPE") && psIt->args.size() >= 3) {
            shapeRepIds = refIds(psIt->args.at(2));
        }
    }

    if (shapeRepIds.isEmpty()) {
        geom.accuracy = AiIfcGeometryAccuracy::MissingRepresentation;
        geom.approximationNote = QStringLiteral("no_shape_representation");
        return;
    }

    int chosenRepId = shapeRepIds.first();
    for (int rid : shapeRepIds) {
        const auto rIt = ents.constFind(rid);
        if (rIt != ents.constEnd() && rIt->args.size() >= 4) {
            const QString ident = unquoteStepStr(rIt->args.at(1)).toLower();
            if (ident == QLatin1String("body")) {
                chosenRepId = rid;
                break;
            }
        }
    }
    const auto rIt = ents.constFind(chosenRepId);
    if (rIt == ents.constEnd() || rIt->args.size() < 4) {
        geom.accuracy = AiIfcGeometryAccuracy::MissingRepresentation;
        geom.approximationNote = QStringLiteral("invalid_shape_representation");
        return;
    }
    geom.representationType = unquoteStepStr(rIt->args.at(2));
    const QList<int> itemIds = refIds(rIt->args.at(3));
    if (itemIds.isEmpty()) {
        geom.accuracy = AiIfcGeometryAccuracy::MissingRepresentation;
        geom.approximationNote = QStringLiteral("empty_shape_items");
        return;
    }

    geom.accuracy = AiIfcGeometryAccuracy::ExactSubset;
    for (int iid : itemIds) {
        const ItemGeomExtract ex = extractRepresentationItem(ents, iid, worldMatrix, scaleToM);
        if (geom.representationType.isEmpty() && !ex.repType.isEmpty()) {
            geom.representationType = ex.repType;
        }
        if (ex.worldBounds.valid) {
            geom.worldBounds.includeBox(ex.worldBounds);
            geom.grossVolumeM3 += ex.grossVolumeM3;
        }
        geom.surfaceFaces.append(ex.surfaceFaces);
        if (ex.isMappedReuse) {
            geom.isMappedReuse = true;
            geom.mappedSourceStepId = ex.mappedSourceStepId;
        }
        if (ex.hasFallbackMarker) {
            geom.hasFallbackPlacementMarker = true;
        }
        if (itemStyles && !geom.hasStyleColor) {
            const auto stIt = itemStyles->constFind(iid);
            if (stIt != itemStyles->constEnd() && stIt->valid) {
                geom.hasStyleColor = true;
                geom.styleR = stIt->r;
                geom.styleG = stIt->g;
                geom.styleB = stIt->b;
            }
        }
        if (static_cast<int>(ex.accuracy) > static_cast<int>(geom.accuracy)) {
            geom.accuracy = ex.accuracy;
        }
        if (geom.approximationNote.isEmpty()) {
            geom.approximationNote = ex.note;
        }
    }
}

QHash<int, RawGeomStepEntity> parseStepFileEntities(const QString& filePath, QString* errOut)
{
    QHash<int, RawGeomStepEntity> ents;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) {
            *errOut = QStringLiteral("Cannot open IFC file '%1': %2").arg(filePath, f.errorString());
        }
        return ents;
    }

    QString content = QString::fromUtf8(f.readAll());
    // Remove STEP /* ... */ comments
    content.replace(QRegularExpression(QStringLiteral("/\\*.*?\\*/"), QRegularExpression::DotMatchesEverythingOption), QString());

    const int dataIdx = content.indexOf(QStringLiteral("DATA;"), 0, Qt::CaseInsensitive);
    const QString dataSection = (dataIdx >= 0) ? content.mid(dataIdx + 5) : content;

    static const QRegularExpression recRe(QStringLiteral("#(\\d+)\\s*=\\s*([A-Z0-9_]+)\\s*\\((.*)\\)\\s*;"),
                                          QRegularExpression::CaseInsensitiveOption);

    // Split on ';' outside string literals
    QString current;
    bool inStr = false;
    for (int i = 0; i < dataSection.size(); ++i) {
        const QChar ch = dataSection.at(i);
        if (ch == QLatin1Char('\'')) {
            inStr = !inStr;
        }
        current.append(ch);
        if (ch == QLatin1Char(';') && !inStr) {
            const QString stmt = current.trimmed();
            current.clear();
            if (stmt.isEmpty() || !stmt.startsWith(QLatin1Char('#'))) {
                continue;
            }
            const QRegularExpressionMatch m = recRe.match(stmt);
            if (!m.hasMatch()) {
                continue;
            }
            RawGeomStepEntity e;
            e.id = m.captured(1).toInt();
            e.type = m.captured(2).trimmed().toUpper();
            e.args = splitTopArgs(m.captured(3));
            if (e.id > 0) {
                ents.insert(e.id, e);
            }
        }
    }
    return ents;
}

} // namespace

QString aiIfcGeometryAccuracyToString(AiIfcGeometryAccuracy accuracy)
{
    switch (accuracy) {
    case AiIfcGeometryAccuracy::ExactSubset:
        return QStringLiteral("exact_subset");
    case AiIfcGeometryAccuracy::ApproximatedBounding:
        return QStringLiteral("approximated_bounding");
    case AiIfcGeometryAccuracy::UnsupportedRepresentation:
        return QStringLiteral("unsupported_representation");
    case AiIfcGeometryAccuracy::MissingRepresentation:
        return QStringLiteral("missing_representation");
    }
    return QStringLiteral("unknown");
}

void AiAabb3d::includePoint(const AiVec3d& p)
{
    if (!valid) {
        valid = true;
        min = p;
        max = p;
        return;
    }
    min.x = std::min(min.x, p.x);
    min.y = std::min(min.y, p.y);
    min.z = std::min(min.z, p.z);
    max.x = std::max(max.x, p.x);
    max.y = std::max(max.y, p.y);
    max.z = std::max(max.z, p.z);
}

void AiAabb3d::includeBox(const AiAabb3d& other)
{
    if (!other.valid) {
        return;
    }
    includePoint(other.min);
    includePoint(other.max);
}

double AiAabb3d::volumeM3() const
{
    if (!valid) {
        return 0.0;
    }
    return std::max(0.0, max.x - min.x)
         * std::max(0.0, max.y - min.y)
         * std::max(0.0, max.z - min.z);
}

bool AiAabb3d::intersects(const AiAabb3d& other, double tol) const
{
    if (!valid || !other.valid) {
        return false;
    }
    return (min.x <= other.max.x + tol && max.x + tol >= other.min.x)
        && (min.y <= other.max.y + tol && max.y + tol >= other.min.y)
        && (min.z <= other.max.z + tol && max.z + tol >= other.min.z);
}

bool AiAabb3d::intersectsXY(const AiAabb3d& other, double tol) const
{
    if (!valid || !other.valid) {
        return false;
    }
    return (min.x <= other.max.x + tol && max.x + tol >= other.min.x)
        && (min.y <= other.max.y + tol && max.y + tol >= other.min.y);
}

AiAabb3d AiAabb3d::intersection(const AiAabb3d& other) const
{
    AiAabb3d out;
    if (!intersects(other)) {
        return out;
    }
    out.min = {
        std::max(min.x, other.min.x),
        std::max(min.y, other.min.y),
        std::max(min.z, other.min.z)
    };
    out.max = {
        std::min(max.x, other.max.x),
        std::min(max.y, other.max.y),
        std::min(max.z, other.max.z)
    };
    out.valid = (out.max.x >= out.min.x && out.max.y >= out.min.y && out.max.z >= out.min.z);
    return out;
}

bool AiAabb3d::containsBox(const AiAabb3d& inner, double tol) const
{
    if (!valid || !inner.valid) {
        return false;
    }
    return inner.min.x >= min.x - tol && inner.max.x <= max.x + tol
        && inner.min.y >= min.y - tol && inner.max.y <= max.y + tol
        && inner.min.z >= min.z - tol && inner.max.z <= max.z + tol;
}

QJsonObject AiAabb3d::toJson() const
{
    return QJsonObject{
        {QStringLiteral("valid"), valid},
        {QStringLiteral("min"), QJsonObject{{QStringLiteral("x"), min.x}, {QStringLiteral("y"), min.y}, {QStringLiteral("z"), min.z}}},
        {QStringLiteral("max"), QJsonObject{{QStringLiteral("x"), max.x}, {QStringLiteral("y"), max.y}, {QStringLiteral("z"), max.z}}}
    };
}

QJsonObject AiIfcGeometryOpeningCut::toJson() const
{
    return QJsonObject{
        {QStringLiteral("opening_step_id"), openingStepId},
        {QStringLiteral("opening_global_id"), openingGlobalId},
        {QStringLiteral("world_box"), worldBox.toJson()},
        {QStringLiteral("cut_volume_m3"), cutVolumeM3}
    };
}

QJsonObject AiIfcElementGeometry::toJson() const
{
    QJsonArray openArr;
    for (const AiIfcGeometryOpeningCut& c : openings) {
        openArr.append(c.toJson());
    }
    return QJsonObject{
        {QStringLiteral("address"), address.toJson()},
        {QStringLiteral("ifc_class"), ifcClass},
        {QStringLiteral("name"), name},
        {QStringLiteral("representation_type"), representationType},
        {QStringLiteral("accuracy"), aiIfcGeometryAccuracyToString(accuracy)},
        {QStringLiteral("is_opening_void"), isOpeningVoid},
        {QStringLiteral("is_mapped_reuse"), isMappedReuse},
        {QStringLiteral("mapped_source_step_id"), mappedSourceStepId},
        {QStringLiteral("has_fallback_placement_marker"), hasFallbackPlacementMarker},
        {QStringLiteral("world_bounds"), worldBounds.toJson()},
        {QStringLiteral("gross_volume_m3"), grossVolumeM3},
        {QStringLiteral("openings_volume_m3"), openingsVolumeM3},
        {QStringLiteral("net_volume_m3"), netVolumeM3},
        {QStringLiteral("openings"), openArr},
        {QStringLiteral("approximation_note"), approximationNote}
    };
}

const AiIfcElementGeometry* AiIfcGeometryProviderReport::findByStepId(int stepId) const
{
    const auto it = stepIdToGeomIndex.constFind(stepId);
    if (it == stepIdToGeomIndex.constEnd()) {
        return nullptr;
    }
    return &geometries.at(it.value());
}

const AiIfcElementGeometry* AiIfcGeometryProviderReport::findByGlobalId(const QString& globalId) const
{
    const auto it = globalIdToGeomIndex.constFind(globalId);
    if (it == globalIdToGeomIndex.constEnd()) {
        return nullptr;
    }
    return &geometries.at(it.value());
}

QJsonObject AiIfcGeometryProviderReport::industrialCoverageAssessment() const
{
    const int total = geometries.size();
    const double unsupportedRatio = (total > 0) ? (static_cast<double>(unsupportedCount) / total) : 0.0;
    return QJsonObject{
        {QStringLiteral("builtin_subset_provider"), QJsonObject{
            {QStringLiteral("supported_representations"), QJsonArray{
                QStringLiteral("IFCEXTRUDEDAREASOLID (Rectangle/Circle/ArbitraryPolyline/IndexedPolyCurve)"),
                QStringLiteral("IFCMAPPEDITEM"),
                QStringLiteral("IFCBOUNDINGBOX"),
                QStringLiteral("IFCFACETEDBREP / IFCTRIANGULATEDFACESET (AABB approx)"),
                QStringLiteral("IFCRELVOIDSELEMENT opening subtraction")
            }},
            {QStringLiteral("exact_count"), exactCount},
            {QStringLiteral("approximated_count"), approximatedCount},
            {QStringLiteral("unsupported_count"), unsupportedCount},
            {QStringLiteral("missing_count"), missingCount},
            {QStringLiteral("binary_overhead_mb"), 0.0}
        }},
        {QStringLiteral("external_library_option"), QJsonObject{
            {QStringLiteral("candidate"), QStringLiteral("IfcOpenShell + OpenCASCADE (LGPL)")},
            {QStringLiteral("gains"), QStringLiteral("Full NURBS, BooleanClippingResult, RevolvedAreaSolid, SweptDiskSolid mesh B-Rep")},
            {QStringLiteral("estimated_footprint_mb"), 65.0},
            {QStringLiteral("upgrade_trigger"), QStringLiteral("Trigger upgrade when unsupported_ratio > 0.15 on target BIM projects or exact curved Boolean clash precision is required.")},
            {QStringLiteral("current_unsupported_ratio"), unsupportedRatio},
            {QStringLiteral("upgrade_recommended"), unsupportedRatio > 0.15}
        }}
    };
}

QJsonObject AiIfcGeometryProviderReport::toJson() const
{
    QJsonArray arr;
    for (const AiIfcElementGeometry& g : geometries) {
        arr.append(g.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error_message"), errorMessage},
        {QStringLiteral("exact_count"), exactCount},
        {QStringLiteral("approximated_count"), approximatedCount},
        {QStringLiteral("unsupported_count"), unsupportedCount},
        {QStringLiteral("missing_count"), missingCount},
        {QStringLiteral("mapped_reuse_count"), mappedReuseCount},
        {QStringLiteral("openings_subtracted_count"), openingsSubtractedCount},
        {QStringLiteral("geometries"), arr},
        {QStringLiteral("industrial_coverage_assessment"), industrialCoverageAssessment()}
    };
}

AiIfcGeometryProviderReport AiIfcGeometryProvider::extractFromIfcFile(const QString& filePath,
                                                                      const AiIfcModelIndex& index)
{
    AiIfcGeometryProviderReport report;
    if (!index.isOk()) {
        report.ok = false;
        report.errorMessage = QStringLiteral("AiIfcModelIndex must be loaded successfully before geometry extraction.");
        return report;
    }

    QString ioErr;
    const QHash<int, RawGeomStepEntity> ents = parseStepFileEntities(filePath, &ioErr);
    if (!ioErr.isEmpty()) {
        report.ok = false;
        report.errorMessage = ioErr;
        return report;
    }

    const double scaleToM = index.lengthToMeters();
    const QHash<int, StyleRgb> itemStyles = buildItemStyleRgbMap(ents);
    const QVector<AiIfcIndexedElement>& elems = index.elements();
    report.geometries.reserve(elems.size());

    for (const AiIfcIndexedElement& el : elems) {
        AiIfcElementGeometry geom;
        geom.address = el.address;
        geom.ifcClass = el.ifcClass;
        geom.name = el.name;
        geom.isOpeningVoid = (el.ifcClass == QLatin1String("IFCOPENINGELEMENT"));

        extractEntityShapeFromRaw(ents, el.address.stepId, el.worldMatrix, scaleToM, geom, &itemStyles);
        if (!geom.worldBounds.valid &&
            (geom.accuracy == AiIfcGeometryAccuracy::UnsupportedRepresentation ||
             geom.accuracy == AiIfcGeometryAccuracy::MissingRepresentation)) {
            geom.worldBounds.includePoint(el.worldOriginMeters);
        }
        if (geom.isMappedReuse) {
            report.mappedReuseCount++;
        }
        switch (geom.accuracy) {
        case AiIfcGeometryAccuracy::ExactSubset:
            report.exactCount++;
            break;
        case AiIfcGeometryAccuracy::ApproximatedBounding:
            report.approximatedCount++;
            break;
        case AiIfcGeometryAccuracy::UnsupportedRepresentation:
            report.unsupportedCount++;
            break;
        case AiIfcGeometryAccuracy::MissingRepresentation:
            report.missingCount++;
            break;
        }

        geom.netVolumeM3 = geom.grossVolumeM3;
        const int idx = report.geometries.size();
        report.geometries.append(geom);
        report.stepIdToGeomIndex.insert(geom.address.stepId, idx);
        if (!geom.address.globalId.isEmpty() && !report.globalIdToGeomIndex.contains(geom.address.globalId)) {
            report.globalIdToGeomIndex.insert(geom.address.globalId, idx);
        }
    }

    // Second pass: subtract IFCRELVOIDSELEMENT openings from host elements
    QHash<int, AiMat4d> openingPlacementCache;
    for (int i = 0; i < elems.size(); ++i) {
        const AiIfcIndexedElement& el = elems.at(i);
        if (el.voidOpeningIds.isEmpty()) {
            continue;
        }
        AiIfcElementGeometry& host = report.geometries[i];
        if (!host.worldBounds.valid) {
            continue;
        }
        for (int openStepId : el.voidOpeningIds) {
            AiAabb3d openBox;
            QString openGid;
            const auto oIdxIt = report.stepIdToGeomIndex.constFind(openStepId);
            QList<AiFace3d> openFaces;
            if (oIdxIt != report.stepIdToGeomIndex.constEnd()) {
                const AiIfcElementGeometry& openGeom = report.geometries.at(oIdxIt.value());
                openBox = openGeom.worldBounds;
                openGid = openGeom.address.globalId;
                openFaces = openGeom.surfaceFaces;
            } else {
                const auto oEntIt = ents.constFind(openStepId);
                if (oEntIt != ents.constEnd()) {
                    if (!oEntIt->args.isEmpty()) {
                        openGid = unquoteStepStr(oEntIt->args.at(0));
                    }
                    const int openPlacementId = (oEntIt->args.size() > 5) ? refId(oEntIt->args.at(5)) : 0;
                    QSet<int> visiting;
                    const AiMat4d openMat = resolveLocalPlacementWorld(
                        ents, openPlacementId, scaleToM, openingPlacementCache, visiting);
                    AiIfcElementGeometry tempOpen;
                    extractEntityShapeFromRaw(ents, openStepId, openMat, scaleToM, tempOpen);
                    openBox = tempOpen.worldBounds;
                    openFaces = std::move(tempOpen.surfaceFaces);
                }
            }
            if (!openBox.valid) {
                continue;
            }
            const AiAabb3d inter = host.worldBounds.intersection(openBox);
            if (!inter.valid) {
                continue;
            }
            const double cutVol = inter.volumeM3();
            host.openings.append(AiIfcGeometryOpeningCut{
                openStepId,
                openGid,
                openBox,
                cutVol,
                std::move(openFaces)
            });
            host.openingsVolumeM3 += cutVol;
        }
        if (!host.openings.isEmpty()) {
            host.openingsVolumeM3 = std::min(host.grossVolumeM3, host.openingsVolumeM3);
            host.netVolumeM3 = std::max(0.0, host.grossVolumeM3 - host.openingsVolumeM3);
            report.openingsSubtractedCount++;
        }
    }

    report.ok = true;
    return report;
}

bool AiIfcGeometryProvider::isPointInsideElementSolid(const AiIfcElementGeometry& geom,
                                                      const AiVec3d& pointMeters,
                                                      double tol)
{
    if (geom.isOpeningVoid
        || geom.accuracy == AiIfcGeometryAccuracy::UnsupportedRepresentation
        || geom.accuracy == AiIfcGeometryAccuracy::MissingRepresentation
        || !geom.worldBounds.valid) {
        return false;
    }

    const bool inOuter = (pointMeters.x >= geom.worldBounds.min.x - tol && pointMeters.x <= geom.worldBounds.max.x + tol)
        && (pointMeters.y >= geom.worldBounds.min.y - tol && pointMeters.y <= geom.worldBounds.max.y + tol)
        && (pointMeters.z >= geom.worldBounds.min.z - tol && pointMeters.z <= geom.worldBounds.max.z + tol);
    if (!inOuter) {
        return false;
    }

    for (const AiIfcGeometryOpeningCut& cut : geom.openings) {
        if (!cut.worldBox.valid) continue;
        const bool inVoid = (pointMeters.x > cut.worldBox.min.x + tol && pointMeters.x < cut.worldBox.max.x - tol)
            && (pointMeters.y > cut.worldBox.min.y + tol && pointMeters.y < cut.worldBox.max.y - tol)
            && (pointMeters.z > cut.worldBox.min.z + tol && pointMeters.z < cut.worldBox.max.z - tol);
        if (inVoid) {
            return false;
        }
    }
    return true;
}
