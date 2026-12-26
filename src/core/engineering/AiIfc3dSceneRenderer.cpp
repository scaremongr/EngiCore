#include "engineering/AiIfc3dSceneRenderer.h"

#include "engineering/AiIfcModelIndex.h"
#include "engineering/AiParametric3dEngine.h"
#include "engineering/AiSpatialClashEngine.h"
#include "engineering/AiStepExchange.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QRegularExpression>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Box3m
{
    double x0 = 0.0, y0 = 0.0, z0 = 0.0;
    double x1 = 0.0, y1 = 0.0, z1 = 0.0;
    int elemIndex = -1;
    QColor baseColor;
    bool clippedTop = false;
    bool clippedEast = false;
    bool clippedNorth = false;
    bool selected = false;
    bool translucent = false;
};

struct MeshFace3m
{
    QList<AiVec3d> vertices;
    AiVec3d normal;
    int elemIndex = -1;
    QColor baseColor;
    bool selected = false;
    bool translucent = false;
    bool doubleSided = false;
    bool highlighted = false;
    std::vector<char> edgeFlags; // empty = every edge is drawn
};

AiVec3d vecNormalize3(const AiVec3d &v)
{
    const double len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (len <= 1e-12) return {0.0, 0.0, 1.0};
    return {v.x / len, v.y / len, v.z / len};
}

double coordAxis(const AiVec3d &p, int axis)
{
    return (axis == 0) ? p.x : ((axis == 1) ? p.y : p.z);
}

AiVec3d lerpVec3(const AiVec3d &a, const AiVec3d &b, double t)
{
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

/// General 3D Sutherland-Hodgman polygon clipper against the half-space p[axis] <= value
/// (or >= value with keepAbove). Edge flags follow their edges; the new cut edge is always drawn.
QList<AiVec3d> clipPolygonAxis(const QList<AiVec3d> &poly, std::vector<char> &edgeFlags,
                               int axis, double value, bool keepAbove)
{
    const int n = poly.size();
    if (n < 3) {
        return {};
    }
    const double sign = keepAbove ? -1.0 : 1.0;
    const bool hasFlags = int(edgeFlags.size()) == n;
    QList<AiVec3d> out;
    std::vector<char> outFlags;
    out.reserve(n + 2);
    for (int i = 0; i < n; ++i) {
        const AiVec3d &cur = poly.at(i);
        const AiVec3d &nxt = poly.at((i + 1) % n);
        const char flag = hasFlags ? edgeFlags[size_t(i)] : char(1);
        const double dc = sign * (coordAxis(cur, axis) - value);
        const double dn = sign * (coordAxis(nxt, axis) - value);
        const bool inC = (dc <= 1e-9);
        const bool inN = (dn <= 1e-9);
        if (inC) {
            out.append(cur);
            outFlags.push_back(flag);
            if (!inN) {
                const double denom = dn - dc;
                const double t = (std::fabs(denom) > 1e-12) ? qBound(0.0, -dc / denom, 1.0) : 0.0;
                out.append(lerpVec3(cur, nxt, t));
                outFlags.push_back(1);
            }
        } else if (inN) {
            const double denom = dn - dc;
            const double t = (std::fabs(denom) > 1e-12) ? qBound(0.0, -dc / denom, 1.0) : 0.0;
            out.append(lerpVec3(cur, nxt, t));
            outFlags.push_back(flag);
        }
    }
    if (out.size() < 3) {
        return {};
    }
    if (hasFlags) edgeFlags = std::move(outFlags);
    return out;
}

struct ProjFace
{
    QPolygonF poly;
    QList<QPointF> screenPts;
    QList<float> depthKeys;
    float avgDepth = 0.0f;
    float depthBias = 0.0f;
    int elemIndex = -1;
    QColor fillColor;
    QColor edgeColor;
    double edgeWidth = 1.0;
    bool translucent = false;
    bool selected = false;
    bool highlighted = false;
    std::vector<char> edgeFlags;
};

QRgb blendPixelArgb32(QRgb dst, const QColor &src)
{
    const int a = src.alpha();
    if (a <= 0) return dst;
    if (a >= 255) return qRgba(src.red(), src.green(), src.blue(), 255);
    const int invA = 255 - a;
    const int r = (src.red() * a + qRed(dst) * invA + 127) / 255;
    const int g = (src.green() * a + qGreen(dst) * invA + 127) / 255;
    const int b = (src.blue() * a + qBlue(dst) * invA + 127) / 255;
    return qRgba(r, g, b, 255);
}

float depthBiasMultiplierForClass(const QString &ifcClass, bool selected)
{
    if (selected) return 6e-4f;
    if (ifcClass.startsWith(QLatin1String("IFCWINDOW")) || ifcClass.startsWith(QLatin1String("IFCDOOR"))) {
        return 4e-4f;
    }
    if (ifcClass.startsWith(QLatin1String("IFCSLAB")) || ifcClass.startsWith(QLatin1String("IFCFOOTING"))) {
        return 0.0f;
    }
    if (ifcClass == QLatin1String("IFCSPACE")) {
        return -1e-4f;
    }
    return 2e-4f;
}

QColor colorForIfcClass(const QString &ifcClass, bool &translucentOut)
{
    translucentOut = false;
    if (ifcClass.startsWith(QLatin1String("IFCWALL")) || ifcClass == QLatin1String("IFCCURTAINWALL")) {
        return QColor(226, 221, 211); // warm stone/plaster
    }
    if (ifcClass.startsWith(QLatin1String("IFCSLAB")) || ifcClass == QLatin1String("IFCFOOTING")) {
        return QColor(156, 163, 175); // concrete grey
    }
    if (ifcClass == QLatin1String("IFCROOF")) {
        return QColor(194, 109, 75); // terracotta roof
    }
    if (ifcClass.startsWith(QLatin1String("IFCWINDOW"))) {
        translucentOut = true;
        return QColor(96, 165, 250, 165); // translucent glass blue
    }
    if (ifcClass.startsWith(QLatin1String("IFCDOOR"))) {
        return QColor(180, 123, 68); // oak wood
    }
    if (ifcClass.startsWith(QLatin1String("IFCSTAIR"))) {
        return QColor(217, 119, 6); // amber stairs
    }
    if (ifcClass == QLatin1String("IFCDISTRIBUTIONELEMENT") || ifcClass.startsWith(QLatin1String("IFCFLOW")) ||
        ifcClass.startsWith(QLatin1String("IFCDUCT")) || ifcClass.startsWith(QLatin1String("IFCPIPE"))) {
        return QColor(14, 165, 233); // MEP cyan-blue
    }
    if (ifcClass == QLatin1String("IFCSPACE")) {
        translucentOut = true;
        return QColor(134, 239, 172, 95); // soft translucent green
    }
    if (ifcClass.startsWith(QLatin1String("IFCCOLUMN")) || ifcClass.startsWith(QLatin1String("IFCBEAM"))) {
        return QColor(120, 130, 145);
    }
    return QColor(168, 162, 158);
}

QList<MeshFace3m> makeLocalBoxMeshFaces(const AiVec3d &origin,
                                        const AiVec3d &uDir,
                                        const AiVec3d &vDir,
                                        const AiVec3d &wDir,
                                        double u0, double u1,
                                        double v0, double v1,
                                        double w0, double w1,
                                        int elemIndex,
                                        const QColor &col,
                                        bool selected,
                                        bool translucent)
{
    auto toWorld = [&](double u, double v, double w) -> AiVec3d {
        return {
            origin.x + uDir.x * u + vDir.x * v + wDir.x * w,
            origin.y + uDir.y * u + vDir.y * v + wDir.y * w,
            origin.z + uDir.z * u + vDir.z * v + wDir.z * w
        };
    };
    const AiVec3d c[8] = {
        toWorld(u0, v0, w0), toWorld(u1, v0, w0), toWorld(u1, v1, w0), toWorld(u0, v1, w0),
        toWorld(u0, v0, w1), toWorld(u1, v0, w1), toWorld(u1, v1, w1), toWorld(u0, v1, w1)
    };
    static const int kIdx[6][4] = {
        {0, 3, 2, 1}, {4, 5, 6, 7},
        {0, 1, 5, 4}, {3, 7, 6, 2},
        {0, 4, 7, 3}, {1, 2, 6, 5}
    };
    const AiVec3d kNorm[6] = {
        {-wDir.x, -wDir.y, -wDir.z}, {wDir.x, wDir.y, wDir.z},
        {-vDir.x, -vDir.y, -vDir.z}, {vDir.x, vDir.y, vDir.z},
        {-uDir.x, -uDir.y, -uDir.z}, {uDir.x, uDir.y, uDir.z}
    };
    QList<MeshFace3m> out;
    out.reserve(6);
    for (int f = 0; f < 6; ++f) {
        MeshFace3m mf;
        mf.vertices = {c[kIdx[f][0]], c[kIdx[f][1]], c[kIdx[f][2]], c[kIdx[f][3]]};
        mf.normal = kNorm[f];
        mf.elemIndex = elemIndex;
        mf.baseColor = col;
        mf.selected = selected;
        mf.translucent = translucent;
        out.append(std::move(mf));
    }
    return out;
}

QList<MeshFace3m> subdivideElementForOpeningsToFaces(const AiIfc3dElementSummary &el,
                                                     int elemIndex,
                                                     bool selected)
{
    bool translucent = false;
    QColor col = colorForIfcClass(el.ifcClass, translucent);
    if (el.styleColor.isValid()) {
        col = QColor(el.styleColor.red(), el.styleColor.green(), el.styleColor.blue(), col.alpha());
    }
    const AiAabb3d &b = el.worldBounds;
    const bool isSlab = el.ifcClass.startsWith(QLatin1String("IFCSLAB"));

    // 1. Slabs: subtract XY opening rectangles iteratively into disjoint sub-slab boxes
    if (isSlab) {
        struct Rect2 { double x0, y0, x1, y1; };
        QList<Rect2> rects{{b.min.x, b.min.y, b.max.x, b.max.y}};
        for (const AiAabb3d &ob : el.openingVoids) {
            const AiAabb3d inter = b.intersection(ob);
            if (!inter.valid) continue;
            const double ox0 = inter.min.x, oy0 = inter.min.y;
            const double ox1 = inter.max.x, oy1 = inter.max.y;
            if (ox1 - ox0 <= 0.03 || oy1 - oy0 <= 0.03) continue;
            QList<Rect2> next;
            for (const Rect2 &r : rects) {
                if (ox1 <= r.x0 + 1e-4 || ox0 >= r.x1 - 1e-4 ||
                    oy1 <= r.y0 + 1e-4 || oy0 >= r.y1 - 1e-4) {
                    next.append(r);
                    continue;
                }
                const double cx0 = std::max(r.x0, ox0);
                const double cx1 = std::min(r.x1, ox1);
                const double cy0 = std::max(r.y0, oy0);
                const double cy1 = std::min(r.y1, oy1);
                if (cx0 - r.x0 > 0.02) next.append({r.x0, r.y0, cx0, r.y1});
                if (r.x1 - cx1 > 0.02) next.append({cx1, r.y0, r.x1, r.y1});
                if (cy0 - r.y0 > 0.02) next.append({cx0, r.y0, cx1, cy0});
                if (r.y1 - cy1 > 0.02) next.append({cx0, cy1, cx1, r.y1});
            }
            rects = std::move(next);
        }
        QList<MeshFace3m> out;
        for (const Rect2 &r : rects) {
            out.append(makeLocalBoxMeshFaces({0.0, 0.0, 0.0},
                                             {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0},
                                             r.x0, r.x1, r.y0, r.y1, b.min.z, b.max.z,
                                             elemIndex, col, selected, translucent));
        }
        return out;
    }

    // 2. Walls (any horizontal orientation angle): derive local orthonormal frame (uDir, vDir, +Z)
    AiVec3d uDir{1.0, 0.0, 0.0};
    double bestHorizLen = 0.0;
    for (const AiFace3d &f : el.surfaceFaces) {
        const int nv = f.vertices.size();
        for (int i = 0; i < nv; ++i) {
            const AiVec3d &p0 = f.vertices.at(i);
            const AiVec3d &p1 = f.vertices.at((i + 1) % nv);
            const double dz = std::abs(p1.z - p0.z);
            const double hLen = std::hypot(p1.x - p0.x, p1.y - p0.y);
            if (dz < 0.05 && hLen > bestHorizLen) {
                bestHorizLen = hLen;
                uDir = {(p1.x - p0.x) / hLen, (p1.y - p0.y) / hLen, 0.0};
            }
        }
    }
    if (bestHorizLen <= 0.05) {
        if ((b.max.y - b.min.y) > (b.max.x - b.min.x)) {
            uDir = {0.0, 1.0, 0.0};
        }
    }
    const AiVec3d wDir{0.0, 0.0, 1.0};
    const AiVec3d vDir{-uDir.y, uDir.x, 0.0};
    const AiVec3d origin{
        0.5 * (b.min.x + b.max.x),
        0.5 * (b.min.y + b.max.y),
        0.0
    };
    auto projU = [&](const AiVec3d &p) { return (p.x - origin.x) * uDir.x + (p.y - origin.y) * uDir.y; };
    auto projV = [&](const AiVec3d &p) { return (p.x - origin.x) * vDir.x + (p.y - origin.y) * vDir.y; };

    double wU0 = 1e30, wU1 = -1e30, wV0 = 1e30, wV1 = -1e30, wZ0 = 1e30, wZ1 = -1e30;
    if (!el.surfaceFaces.isEmpty()) {
        for (const AiFace3d &f : el.surfaceFaces) {
            for (const AiVec3d &p : f.vertices) {
                wU0 = std::min(wU0, projU(p)); wU1 = std::max(wU1, projU(p));
                wV0 = std::min(wV0, projV(p)); wV1 = std::max(wV1, projV(p));
                wZ0 = std::min(wZ0, p.z);      wZ1 = std::max(wZ1, p.z);
            }
        }
    } else {
        for (int ix = 0; ix < 2; ++ix) {
            for (int iy = 0; iy < 2; ++iy) {
                const AiVec3d corner{ix ? b.max.x : b.min.x, iy ? b.max.y : b.min.y, 0.0};
                wU0 = std::min(wU0, projU(corner)); wU1 = std::max(wU1, projU(corner));
                wV0 = std::min(wV0, projV(corner)); wV1 = std::max(wV1, projV(corner));
            }
        }
        wZ0 = b.min.z; wZ1 = b.max.z;
    }

    struct USpan { double u0; double u1; double z0; double z1; };
    QList<USpan> ops;
    const int nOpen = el.openingVoids.size();
    for (int oi = 0; oi < nOpen; ++oi) {
        double oU0 = 1e30, oU1 = -1e30, oV0 = 1e30, oV1 = -1e30, oZ0 = 1e30, oZ1 = -1e30;
        const bool hasFaces = (oi < el.openingFaces.size() && !el.openingFaces.at(oi).isEmpty());
        if (hasFaces) {
            for (const AiFace3d &f : el.openingFaces.at(oi)) {
                for (const AiVec3d &p : f.vertices) {
                    oU0 = std::min(oU0, projU(p)); oU1 = std::max(oU1, projU(p));
                    oV0 = std::min(oV0, projV(p)); oV1 = std::max(oV1, projV(p));
                    oZ0 = std::min(oZ0, p.z);      oZ1 = std::max(oZ1, p.z);
                }
            }
        } else {
            const AiAabb3d &ob = el.openingVoids.at(oi);
            for (int ix = 0; ix < 2; ++ix) {
                for (int iy = 0; iy < 2; ++iy) {
                    const AiVec3d corner{ix ? ob.max.x : ob.min.x, iy ? ob.max.y : ob.min.y, 0.0};
                    oU0 = std::min(oU0, projU(corner)); oU1 = std::max(oU1, projU(corner));
                    oV0 = std::min(oV0, projV(corner)); oV1 = std::max(oV1, projV(corner));
                }
            }
            oZ0 = ob.min.z; oZ1 = ob.max.z;
        }
        if (oV1 < wV0 - 0.05 || oV0 > wV1 + 0.05) continue;
        const double u0 = std::max(wU0, oU0);
        const double u1 = std::min(wU1, oU1);
        const double z0 = std::max(wZ0, oZ0);
        const double z1 = std::min(wZ1, oZ1);
        if (u1 - u0 > 0.05 && z1 - z0 > 0.05) {
            ops.append(USpan{u0, u1, z0, z1});
        }
    }
    if (ops.isEmpty()) {
        return makeLocalBoxMeshFaces(origin, uDir, vDir, wDir, wU0, wU1, wV0, wV1, wZ0, wZ1,
                                     elemIndex, col, selected, translucent);
    }
    std::sort(ops.begin(), ops.end(), [](const USpan &a, const USpan &c) { return a.u0 < c.u0; });

    QList<MeshFace3m> out;
    auto pushSub = [&](double u0, double u1, double z0, double z1) {
        if (u1 - u0 <= 0.02 || z1 - z0 <= 0.02) return;
        out.append(makeLocalBoxMeshFaces(origin, uDir, vDir, wDir, u0, u1, wV0, wV1, z0, z1,
                                         elemIndex, col, selected, translucent));
    };

    double cursorU = wU0;
    for (const USpan &op : ops) {
        const double uStart = std::max(cursorU, op.u0);
        const double uEnd = std::min(wU1, op.u1);
        if (uStart > cursorU + 0.02) pushSub(cursorU, uStart, wZ0, wZ1);
        if (uEnd > uStart + 0.02) {
            if (op.z0 > wZ0 + 0.02) pushSub(uStart, uEnd, wZ0, std::min(op.z0, wZ1));
            if (op.z1 < wZ1 - 0.02) pushSub(uStart, uEnd, std::max(op.z1, wZ0), wZ1);
        }
        cursorU = std::max(cursorU, uEnd);
    }
    if (wU1 > cursorU + 0.02) pushSub(cursorU, wU1, wZ0, wZ1);
    return out;
}

double vecDot3(const AiVec3d &a, const AiVec3d &b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

const QColor kClashColor(255, 69, 0); // red-orange
const QColor kMeasureColor(220, 38, 127);

AiVec3d vecSub3(const AiVec3d &a, const AiVec3d &b)
{
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

AiVec3d vecCross3(const AiVec3d &a, const AiVec3d &b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

double vecLen3(const AiVec3d &v)
{
    return std::sqrt(vecDot3(v, v));
}

/// Camera basis and projection shared by rendering, surface picking and overlay drawing.
struct ViewFrame
{
    AiVec3d center;
    AiVec3d uRight;
    AiVec3d vEye; // from the target toward the camera
    AiVec3d uUp;
    double radius = 1.0;
    double pxScale = 1.0;
    double screenCx = 0.0;
    double screenCy = 0.0;
    double camDist = 1.0;
    bool perspective = false;

    QPointF project(const AiVec3d &pt, double &vzOut) const
    {
        const AiVec3d d = vecSub3(pt, center);
        const double vz = vecDot3(d, vEye);
        vzOut = vz;
        double perspMul = 1.0;
        if (perspective) {
            const double depth = std::max(0.2 * camDist, camDist - vz);
            perspMul = camDist / depth;
        }
        return QPointF(screenCx + vecDot3(d, uRight) * pxScale * perspMul,
                       screenCy - vecDot3(d, uUp) * pxScale * perspMul);
    }

    /// Points seen through a pixel are origin + dir * vz, vz being the depth used by project().
    void ray(const QPointF &px, AiVec3d &origin, AiVec3d &dir) const
    {
        const double rx = (px.x() - screenCx) / pxScale;
        const double ry = (screenCy - px.y()) / pxScale;
        origin = {center.x + uRight.x * rx + uUp.x * ry,
                  center.y + uRight.y * rx + uUp.y * ry,
                  center.z + uRight.z * rx + uUp.z * ry};
        dir = vEye;
        if (perspective) {
            dir.x -= (uRight.x * rx + uUp.x * ry) / camDist;
            dir.y -= (uRight.y * rx + uUp.y * ry) / camDist;
            dir.z -= (uRight.z * rx + uUp.z * ry) / camDist;
        }
    }
};

ViewFrame makeViewFrame(const AiAabb3d &bounds, const AiIfc3dRenderOptions &opts, int w, int h)
{
    ViewFrame v;
    v.center = opts.camera.hasTarget
        ? opts.camera.target
        : AiVec3d{(bounds.min.x + bounds.max.x) * 0.5,
                  (bounds.min.y + bounds.max.y) * 0.5,
                  (bounds.min.z + bounds.max.z) * 0.5};
    const double dxSpan = std::max(1e-3, bounds.max.x - bounds.min.x);
    const double dySpan = std::max(1e-3, bounds.max.y - bounds.min.y);
    const double dzSpan = std::max(1e-3, bounds.max.z - bounds.min.z);
    v.radius = std::max(1e-3, 0.5 * std::sqrt(dxSpan * dxSpan + dySpan * dySpan + dzSpan * dzSpan));

    // Camera orthonormal Z-up basis
    const double yaw = opts.camera.yawDeg * kPi / 180.0;
    const double pitch = qBound(-89.8, opts.camera.pitchDeg, 89.8) * kPi / 180.0;
    const double cy = std::cos(yaw), sy = std::sin(yaw);
    const double cp = std::cos(pitch), sp = std::sin(pitch);
    v.uRight = {cy, sy, 0.0};
    v.vEye = {sy * cp, -cy * cp, sp};
    v.uUp = vecCross3(v.vEye, v.uRight);

    const double zoom = qBound(0.1, opts.camera.zoom, 25.0);
    v.pxScale = (std::min(w, h) * 0.42 / v.radius) * zoom;
    v.screenCx = w * 0.5 + opts.camera.panX * w;
    v.screenCy = h * 0.5 + opts.camera.panY * h;
    v.camDist = v.radius * 3.4;
    v.perspective = opts.camera.perspective;
    return v;
}

bool needsPunchedOpenings(const AiIfc3dElementSummary &el)
{
    return !el.openingVoids.isEmpty() &&
           (el.ifcClass.startsWith(QLatin1String("IFCWALL")) ||
            el.ifcClass == QLatin1String("IFCCURTAINWALL") ||
            el.ifcClass.startsWith(QLatin1String("IFCSLAB")));
}

/// Visible, section-clipped faces. Walls (at any angle) and slabs with openings are subdivided in
/// their local frame; every other element uses its own surface mesh.
QList<MeshFace3m> collectVisibleFaces(const QList<AiIfc3dElementSummary> &elements,
                                      const AiIfc3dRenderOptions &opts)
{
    QList<MeshFace3m> out;
    auto clipAndAppend = [&](MeshFace3m &&mf) {
        if (opts.clipZEnabled) mf.vertices = clipPolygonAxis(mf.vertices, mf.edgeFlags, 2, opts.clipZMaxMeters, opts.clipZInverted);
        if (opts.clipXEnabled) mf.vertices = clipPolygonAxis(mf.vertices, mf.edgeFlags, 0, opts.clipXMaxMeters, opts.clipXInverted);
        if (opts.clipYEnabled) mf.vertices = clipPolygonAxis(mf.vertices, mf.edgeFlags, 1, opts.clipYMaxMeters, opts.clipYInverted);
        if (mf.vertices.size() >= 3) out.append(std::move(mf));
    };

    for (int i = 0; i < elements.size(); ++i) {
        const AiIfc3dElementSummary &el = elements.at(i);
        if (!opts.showSpaces && el.ifcClass == QLatin1String("IFCSPACE")) continue;
        if (!opts.showRoof && el.ifcClass == QLatin1String("IFCROOF")) continue;
        if (!el.storey.isEmpty() && opts.hiddenStoreys.contains(el.storey)) continue;
        if (!opts.hiddenElementIds.isEmpty() && opts.hiddenElementIds.contains(el.globalId)) continue;

        const bool isSel = (!opts.selectedGlobalId.isEmpty() && el.globalId == opts.selectedGlobalId);
        const bool isHighlighted = !opts.highlightElementIds.isEmpty() &&
                                   opts.highlightElementIds.contains(el.globalId);
        if (needsPunchedOpenings(el) || el.surfaceFaces.isEmpty()) {
            QList<MeshFace3m> subFaces = subdivideElementForOpeningsToFaces(el, i, isSel);
            for (MeshFace3m &mf : subFaces) {
                mf.highlighted = isHighlighted;
                clipAndAppend(std::move(mf));
            }
            continue;
        }

        bool translucent = false;
        QColor col = colorForIfcClass(el.ifcClass, translucent);
        if (el.styleColor.isValid()) {
            col = QColor(el.styleColor.red(), el.styleColor.green(), el.styleColor.blue(), col.alpha());
        }
        const bool hasFaceColors = el.faceColors.size() == el.surfaceFaces.size();
        const bool hasEdgeMasks = el.faceEdgeMasks.size() == el.surfaceFaces.size();
        for (int fi = 0; fi < el.surfaceFaces.size(); ++fi) {
            const AiFace3d &f = el.surfaceFaces.at(fi);
            MeshFace3m mf;
            mf.vertices = f.vertices;
            mf.normal = f.normal;
            mf.elemIndex = i;
            mf.baseColor = (hasFaceColors && el.faceColors.at(fi).isValid()) ? el.faceColors.at(fi) : col;
            mf.selected = isSel;
            mf.translucent = translucent;
            mf.doubleSided = el.doubleSided;
            mf.highlighted = isHighlighted;
            if (hasEdgeMasks) {
                const quint32 mask = el.faceEdgeMasks.at(fi);
                for (int k = 0; k < f.vertices.size(); ++k) {
                    mf.edgeFlags.push_back(k >= 32 || ((mask >> k) & 1u) ? 1 : 0);
                }
            }
            clipAndAppend(std::move(mf));
        }
    }
    return out;
}

QString formatLength(double meters, bool millimetres)
{
    return millimetres ? QStringLiteral("%1 мм").arg(meters * 1000.0, 0, 'f', 1)
                       : QStringLiteral("%1 м").arg(meters, 0, 'f', 3);
}

void drawMeasurements(QPainter &p, const ViewFrame &view, const AiIfc3dRenderOptions &opts, bool withText)
{
    if (opts.measurements.isEmpty() && opts.markers.isEmpty()) return;
    p.save();
    double vz = 0.0;
    auto drawPoint = [&](const QPointF &pt) {
        p.setPen(QPen(Qt::white, 1.6));
        p.setBrush(kMeasureColor);
        p.drawEllipse(pt, 4.5, 4.5);
    };
    for (const AiIfc3dMeasurement &m : opts.measurements) {
        const QPointF a = view.project(m.a, vz);
        const QPointF b = view.project(m.b, vz);
        p.setPen(QPen(QColor(255, 255, 255, 230), 5.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(a, b);
        p.setPen(QPen(kMeasureColor, 2.4, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(a, b);
        drawPoint(a);
        drawPoint(b);
        if (withText) {
            p.setFont(QFont(QStringLiteral("Arial"), 9, QFont::Bold));
            const QString text = QStringLiteral("L = %1").arg(formatLength(m.length(), opts.measurementsInMillimetres));
            QRectF box = p.fontMetrics().boundingRect(text);
            box.adjust(-6, -3, 6, 3);
            box.moveCenter((a + b) * 0.5 + QPointF(0, -16));
            p.setPen(QPen(kMeasureColor, 1.0));
            p.setBrush(QColor(255, 255, 255, 235));
            p.drawRoundedRect(box, 4, 4);
            p.setPen(QColor(15, 23, 42));
            p.drawText(box, Qt::AlignCenter, text);
        }
    }
    for (const AiVec3d &m : opts.markers) drawPoint(view.project(m, vz));
    p.restore();
}

// ── Mesh import (OBJ / STL / JSON) ───────────────────────────────────────────

constexpr int kMaxMeshFaces = 1500000;
constexpr int kMaxStlBodies = 500;

struct RawMesh
{
    QString parent;
    QString name;
    QString material;
    QList<AiFace3d> faces;  // file units until finalizeMeshes()
    QList<QColor> colors;   // aligned with faces
};

double unitToMeters(const QString &unit)
{
    if (unit == QLatin1String("mm")) return 0.001;
    if (unit == QLatin1String("cm")) return 0.01;
    if (unit == QLatin1String("m")) return 1.0;
    if (unit == QLatin1String("in")) return 0.0254;
    return 0.0;
}

QString normalizeUnit(const QString &text)
{
    const QString u = text.trimmed().toLower();
    if (u.startsWith(QLatin1String("millim")) || u == QLatin1String("mm")) return QStringLiteral("mm");
    if (u.startsWith(QLatin1String("centim")) || u == QLatin1String("cm")) return QStringLiteral("cm");
    if (u.startsWith(QLatin1String("met")) || u == QLatin1String("m")) return QStringLiteral("m");
    if (u.startsWith(QLatin1String("inch")) || u == QLatin1String("in")) return QStringLiteral("in");
    return {};
}

bool isFinitePoint(const AiVec3d &p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

/// Newell normal; its length is twice the polygon area.
AiVec3d newellNormal(const QList<AiVec3d> &v)
{
    AiVec3d n{0.0, 0.0, 0.0};
    const AiVec3d o = v.isEmpty() ? AiVec3d{} : v.first(); // local origin keeps geodetic coordinates precise
    for (int i = 0; i < v.size(); ++i) {
        const AiVec3d a = vecSub3(v.at(i), o);
        const AiVec3d b = vecSub3(v.at((i + 1) % v.size()), o);
        n.x += (a.y - b.y) * (a.z + b.z);
        n.y += (a.z - b.z) * (a.x + b.x);
        n.z += (a.x - b.x) * (a.y + b.y);
    }
    return n;
}

/// Convex polygons are kept, concave ones are ear-clipped: the rasterizer draws triangle fans.
QList<QList<AiVec3d>> splitConcavePolygon(const QList<AiVec3d> &poly)
{
    if (poly.size() <= 3) return {poly};
    const AiVec3d n = vecNormalize3(newellNormal(poly));
    auto turn = [&](const AiVec3d &a, const AiVec3d &b, const AiVec3d &c) {
        return vecDot3(vecCross3(vecSub3(b, a), vecSub3(c, b)), n);
    };
    bool convex = true;
    for (int i = 0; i < poly.size() && convex; ++i) {
        const AiVec3d &a = poly.at(i), &b = poly.at((i + 1) % poly.size()), &c = poly.at((i + 2) % poly.size());
        convex = turn(a, b, c) >= -1e-9 * vecLen3(vecSub3(b, a)) * vecLen3(vecSub3(c, b));
    }
    if (convex) return {poly};

    QList<QList<AiVec3d>> out;
    QList<AiVec3d> rest = poly;
    while (rest.size() > 3) {
        bool clipped = false;
        for (int i = 0; i < rest.size(); ++i) {
            const int m = rest.size();
            const AiVec3d a = rest.at((i + m - 1) % m), b = rest.at(i), c = rest.at((i + 1) % m);
            if (turn(a, b, c) <= 0.0) continue;
            bool empty = true;
            for (int k = 0; k < m && empty; ++k) {
                if (k == i || k == (i + 1) % m || k == (i + m - 1) % m) continue;
                const AiVec3d &q = rest.at(k);
                const double d0 = vecDot3(vecCross3(vecSub3(b, a), vecSub3(q, a)), n);
                const double d1 = vecDot3(vecCross3(vecSub3(c, b), vecSub3(q, b)), n);
                const double d2 = vecDot3(vecCross3(vecSub3(a, c), vecSub3(q, c)), n);
                if (d0 >= 0.0 && d1 >= 0.0 && d2 >= 0.0) empty = false;
            }
            if (!empty) continue;
            out.append({a, b, c});
            rest.removeAt(i);
            clipped = true;
            break;
        }
        if (!clipped) break; // self-intersecting outline: draw the remainder as a fan
    }
    out.append(rest);
    return out;
}

struct WeldKey
{
    qint64 x = 0, y = 0, z = 0;
    bool operator==(const WeldKey &o) const { return x == o.x && y == o.y && z == o.z; }
};
size_t qHash(const WeldKey &k, size_t seed = 0)
{
    return qHashMulti(seed, k.x, k.y, k.z);
}

/// Vertex ids shared by faces that touch in the same point.
QList<QList<int>> weldFaces(const QList<AiFace3d> &faces, int &vertexCount)
{
    AiAabb3d box;
    for (const AiFace3d &f : faces) {
        for (const AiVec3d &p : f.vertices) box.includePoint(p);
    }
    const double cell = std::max(1e-12, vecLen3(vecSub3(box.max, box.min)) * 1e-7);
    QHash<WeldKey, int> ids;
    QList<QList<int>> out;
    out.reserve(faces.size());
    for (const AiFace3d &f : faces) {
        QList<int> row;
        for (const AiVec3d &p : f.vertices) {
            const WeldKey key{qint64(std::llround((p.x - box.min.x) / cell)),
                              qint64(std::llround((p.y - box.min.y) / cell)),
                              qint64(std::llround((p.z - box.min.z) / cell))};
            const auto it = ids.constFind(key);
            if (it != ids.cend()) row.append(it.value());
            else {
                const int id = ids.size();
                ids.insert(key, id);
                row.append(id);
            }
        }
        out.append(row);
    }
    vertexCount = ids.size();
    return out;
}

/// STL stores a triangle soup without names: solids that share no vertex become separate bodies.
QList<RawMesh> splitIntoBodies(const RawMesh &src)
{
    int nVerts = 0;
    const QList<QList<int>> ids = weldFaces(src.faces, nVerts);
    std::vector<int> root(static_cast<size_t>(nVerts));
    std::iota(root.begin(), root.end(), 0);
    auto find = [&root](int v) {
        while (root[size_t(v)] != v) {
            root[size_t(v)] = root[size_t(root[size_t(v)])];
            v = root[size_t(v)];
        }
        return v;
    };
    for (const QList<int> &row : ids) {
        for (int k = 1; k < row.size(); ++k) root[size_t(find(row.at(k)))] = find(row.at(0));
    }
    QHash<int, int> bodyOf;
    QList<RawMesh> bodies;
    for (int i = 0; i < src.faces.size(); ++i) {
        const int r = find(ids.at(i).at(0));
        auto it = bodyOf.constFind(r);
        if (it == bodyOf.cend()) {
            if (bodies.size() >= kMaxStlBodies) return {src}; // unwelded soup, not separate bodies
            it = bodyOf.insert(r, bodies.size());
            RawMesh b;
            b.parent = src.name;
            b.name = QStringLiteral("Тело %1").arg(bodies.size() + 1);
            bodies.append(b);
        }
        bodies[it.value()].faces.append(src.faces.at(i));
        bodies[it.value()].colors.append(src.colors.value(i));
    }
    return bodies.size() > 1 ? bodies : QList<RawMesh>{src};
}

QColor paletteColor(int index)
{
    static const QColor kPalette[] = {
        QColor(148, 163, 184), QColor(125, 162, 206), QColor(214, 178, 112), QColor(134, 182, 146),
        QColor(196, 144, 160), QColor(160, 150, 200), QColor(120, 184, 188), QColor(205, 160, 130)};
    return kPalette[index % int(std::size(kPalette))];
}

/// Splits a line on blanks without allocating per character class.
QList<QByteArray> tokens(const QByteArray &line)
{
    QList<QByteArray> out;
    int i = 0;
    const int n = line.size();
    while (i < n) {
        while (i < n && uchar(line.at(i)) <= ' ') ++i;
        const int start = i;
        while (i < n && uchar(line.at(i)) > ' ') ++i;
        if (i > start) out.append(line.mid(start, i - start));
    }
    return out;
}

bool readPoint(const QList<QByteArray> &t, int first, AiVec3d &out)
{
    if (t.size() < first + 3) return false;
    bool ox = false, oy = false, oz = false;
    out = {t.at(first).toDouble(&ox), t.at(first + 1).toDouble(&oy), t.at(first + 2).toDouble(&oz)};
    return ox && oy && oz && isFinitePoint(out);
}

QHash<QString, QColor> readMtl(const QString &mtlPath)
{
    QHash<QString, QColor> out;
    QFile f(mtlPath);
    if (!f.open(QIODevice::ReadOnly)) return out;
    QString current;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine().trimmed();
        if (line.startsWith("newmtl")) {
            current = QString::fromUtf8(line.mid(6)).trimmed();
        } else if (line.startsWith("Kd") && !current.isEmpty()) {
            AiVec3d c;
            if (readPoint(tokens(line), 1, c)) {
                out.insert(current, QColor::fromRgbF(qBound(0.0, c.x, 1.0), qBound(0.0, c.y, 1.0), qBound(0.0, c.z, 1.0)));
            }
        }
    }
    return out;
}

bool readObj(const QString &path, QList<RawMesh> &out, QString &unit, QStringList &warnings, QString &err)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        err = QStringLiteral("Не удалось открыть файл: %1").arg(f.errorString());
        return false;
    }
    static const QRegularExpression kUnitRe(
        QStringLiteral("\\bunits?\\s*[:=]?\\s*(mm|millimet\\w+|cm|centimet\\w+|m|met\\w+|in|inch\\w*)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    const QDir dir = QFileInfo(path).dir();
    QList<AiVec3d> verts;
    QHash<QString, QColor> materials;
    QHash<QString, int> meshIndex;
    QSet<QString> unknownMaterials;
    QString object, group, material;
    int current = -1;
    int lineNo = 0, faceCount = 0, freeForm = 0;

    auto isDefault = [](const QString &n) {
        return n.isEmpty() || n.compare(QLatin1String("default"), Qt::CaseInsensitive) == 0 ||
               n.compare(QLatin1String("off"), Qt::CaseInsensitive) == 0;
    };
    while (!f.atEnd()) {
        QByteArray line = f.readLine().trimmed();
        ++lineNo;
        while (line.endsWith('\\') && !f.atEnd()) {
            line.chop(1);
            line += ' ' + f.readLine().trimmed();
            ++lineNo;
        }
        if (line.isEmpty()) continue;
        if (line.startsWith('#')) {
            if (unit.isEmpty()) {
                const auto m = kUnitRe.match(QString::fromUtf8(line));
                if (m.hasMatch()) unit = normalizeUnit(m.captured(1));
            }
            continue;
        }
        const QList<QByteArray> t = tokens(line);
        const QByteArray &key = t.first();
        if (key == "v") {
            AiVec3d p;
            if (!readPoint(t, 1, p)) {
                err = QStringLiteral("OBJ, строка %1: неверные координаты вершины.").arg(lineNo);
                return false;
            }
            verts.append(p);
        } else if (key == "o" || key == "g") {
            const QString name = QString::fromUtf8(line.mid(1)).trimmed();
            if (key == "o") {
                object = name;
                group.clear();
            } else {
                group = isDefault(name) ? QString() : name;
            }
            current = -1;
        } else if (key == "usemtl") {
            material = QString::fromUtf8(line.mid(6)).trimmed();
        } else if (key == "mtllib") {
            // Material libraries are looked up next to the model only.
            const QString name = QFileInfo(QString::fromUtf8(line.mid(6)).trimmed().replace(QLatin1Char('\\'), QLatin1Char('/'))).fileName();
            if (!name.isEmpty() && QFileInfo(dir.filePath(name)).isFile()) {
                materials.insert(readMtl(dir.filePath(name)));
            } else {
                warnings << QStringLiteral("Не найдена библиотека материалов «%1»: цвета условные.").arg(name);
            }
        } else if (key == "f") {
            QList<AiVec3d> poly;
            for (int i = 1; i < t.size(); ++i) {
                bool ok = false;
                const QByteArray &ref = t.at(i);
                const int slash = ref.indexOf('/');
                const qint64 idx = (slash >= 0 ? ref.left(slash) : ref).toLongLong(&ok);
                const qint64 abs = idx < 0 ? qint64(verts.size()) + idx : idx - 1;
                if (!ok || idx == 0 || abs < 0 || abs >= verts.size()) {
                    err = QStringLiteral("OBJ, строка %1: ссылка на несуществующую вершину «%2».")
                              .arg(lineNo).arg(QString::fromUtf8(ref));
                    return false;
                }
                poly.append(verts.at(int(abs)));
            }
            if (poly.size() < 3) {
                err = QStringLiteral("OBJ, строка %1: грань содержит меньше трёх вершин.").arg(lineNo);
                return false;
            }
            if (current < 0) {
                const QString id = object + QChar(0x1f) + group;
                current = meshIndex.value(id, -1);
                if (current < 0) {
                    RawMesh m;
                    m.name = !group.isEmpty() ? group : object;
                    if (!group.isEmpty()) m.parent = object;
                    current = out.size();
                    meshIndex.insert(id, current);
                    out.append(m);
                }
            }
            QColor col = materials.value(material);
            if (!material.isEmpty() && !col.isValid()) {
                unknownMaterials.insert(material);
                col = paletteColor(int(qHash(material) % 8u));
            }
            RawMesh &mesh = out[current];
            if (mesh.material.isEmpty()) mesh.material = material;
            else if (!material.isEmpty() && !mesh.material.split(QStringLiteral(", ")).contains(material)) {
                mesh.material += QStringLiteral(", ") + material;
            }
            const QList<QList<AiVec3d>> parts = splitConcavePolygon(poly);
            for (const QList<AiVec3d> &part : parts) {
                mesh.faces.append(AiFace3d{part, {}});
                mesh.colors.append(col);
            }
            faceCount += parts.size();
            if (faceCount > kMaxMeshFaces) {
                err = QStringLiteral("Модель содержит больше %1 граней: слишком велика для встроенного просмотра.").arg(kMaxMeshFaces);
                return false;
            }
        } else if (key == "curv" || key == "curv2" || key == "surf") {
            ++freeForm;
        }
    }
    if (freeForm > 0) {
        warnings << QStringLiteral("Не показаны кривые и поверхности NURBS: %1.").arg(freeForm);
    }
    if (!unknownMaterials.isEmpty() && !materials.isEmpty()) {
        warnings << QStringLiteral("Материалы без описания цвета: %1.").arg(unknownMaterials.size());
    }
    return true;
}

bool readStl(const QString &path, QList<RawMesh> &out, QStringList &warnings, QString &err)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        err = QStringLiteral("Не удалось открыть файл: %1").arg(f.errorString());
        return false;
    }
    const QByteArray data = f.readAll();
    const QString baseName = QFileInfo(path).completeBaseName();

    // Binary files may also start with "solid": the triangle count decides.
    quint32 count = 0;
    if (data.size() >= 84) {
        const auto *u = reinterpret_cast<const uchar *>(data.constData() + 80);
        count = quint32(u[0]) | (quint32(u[1]) << 8) | (quint32(u[2]) << 16) | (quint32(u[3]) << 24);
    }
    const qint64 expected = 84 + qint64(count) * 50;
    const bool looksAscii = data.trimmed().startsWith("solid") && data.contains("facet");
    if (data.size() >= 84 && (data.size() == expected || !looksAscii)) {
        if (count == 0) {
            err = QStringLiteral("STL не содержит треугольников.");
            return false;
        }
        if (data.size() < expected) {
            err = QStringLiteral("Двоичный STL обрезан: ожидалось %1 байт, в файле %2.").arg(expected).arg(data.size());
            return false;
        }
        if (count > quint32(kMaxMeshFaces)) {
            err = QStringLiteral("Модель содержит больше %1 граней: слишком велика для встроенного просмотра.").arg(kMaxMeshFaces);
            return false;
        }
        RawMesh m;
        m.name = baseName;
        m.faces.reserve(int(count));
        for (quint32 i = 0; i < count; ++i) {
            const auto *rec = reinterpret_cast<const uchar *>(data.constData() + 84 + qint64(i) * 50 + 12);
            float v[9];
            for (int k = 0; k < 9; ++k) {
                const uchar *b = rec + k * 4;
                const quint32 bits = quint32(b[0]) | (quint32(b[1]) << 8) | (quint32(b[2]) << 16) | (quint32(b[3]) << 24);
                std::memcpy(&v[k], &bits, 4);
                if (!std::isfinite(v[k])) {
                    err = QStringLiteral("Двоичный STL: нечисловая координата в треугольнике %1.").arg(i + 1);
                    return false;
                }
            }
            m.faces.append(AiFace3d{{{v[0], v[1], v[2]}, {v[3], v[4], v[5]}, {v[6], v[7], v[8]}}, {}});
            m.colors.append(QColor());
        }
        out = splitIntoBodies(m);
        return true;
    }

    if (!looksAscii) {
        err = QStringLiteral("Файл не является STL (нет заголовка solid и таблицы треугольников).");
        return false;
    }
    RawMesh cur;
    cur.name = baseName;
    QList<AiVec3d> tri;
    int lineNo = 0;
    int faceCount = 0;
    bool closed = false;
    bool inFacet = false;
    auto flush = [&]() {
        if (!cur.faces.isEmpty()) out.append(cur);
        cur = RawMesh{};
        cur.name = baseName;
    };
    qint64 pos = 0;
    while (pos < data.size()) {
        qint64 end = data.indexOf('\n', pos);
        if (end < 0) end = data.size();
        const QByteArray line = data.mid(pos, end - pos).trimmed();
        pos = end + 1;
        ++lineNo;
        if (line.startsWith("vertex")) {
            AiVec3d p;
            if (!readPoint(tokens(line), 1, p)) {
                err = QStringLiteral("STL, строка %1: неверные координаты вершины.").arg(lineNo);
                return false;
            }
            tri.append(p);
        } else if (line.startsWith("facet")) {
            inFacet = true;
        } else if (line.startsWith("endfacet")) {
            inFacet = false;
            if (tri.size() != 3) {
                err = QStringLiteral("STL, строка %1: в грани %2 вершин вместо трёх.").arg(lineNo).arg(tri.size());
                return false;
            }
            cur.faces.append(AiFace3d{tri, {}});
            cur.colors.append(QColor());
            tri.clear();
            if (++faceCount > kMaxMeshFaces) {
                err = QStringLiteral("Модель содержит больше %1 граней: слишком велика для встроенного просмотра.").arg(kMaxMeshFaces);
                return false;
            }
        } else if (line.startsWith("endsolid")) {
            flush();
            closed = true;
        } else if (line.startsWith("solid")) {
            flush();
            closed = false;
            const QString name = QString::fromUtf8(line.mid(5)).trimmed();
            if (!name.isEmpty()) cur.name = name;
        }
    }
    flush();
    if (inFacet || !tri.isEmpty()) {
        err = QStringLiteral("STL обрезан: последняя грань не закончена.");
        return false;
    }
    if (!closed) warnings << QStringLiteral("В STL нет завершающей строки endsolid: файл может быть неполным.");
    if (out.size() == 1) out = splitIntoBodies(out.first());
    return true;
}

QJsonObject meshJsonRoot(const QJsonDocument &doc)
{
    if (doc.isArray()) return QJsonObject{{QStringLiteral("parts"), doc.array()}};
    QJsonObject root = doc.object();
    for (const char *wrapper : {"model", "spec", "assembly", "model_3d"}) {
        const QJsonObject inner = root.value(QLatin1String(wrapper)).toObject();
        if (!root.contains(QStringLiteral("parts")) && inner.contains(QStringLiteral("parts"))) return inner;
    }
    if (!root.contains(QStringLiteral("parts"))) {
        for (const char *alias : {"meshes", "components", "bodies"}) {
            if (root.value(QLatin1String(alias)).isArray()) {
                root.insert(QStringLiteral("parts"), root.value(QLatin1String(alias)));
                break;
            }
        }
    }
    if (!root.contains(QStringLiteral("parts")) && root.value(QStringLiteral("vertices")).isArray()) {
        return QJsonObject{{QStringLiteral("parts"), QJsonArray{root}},
                           {QStringLiteral("units"), root.value(QStringLiteral("units"))}};
    }
    return root;
}

bool isMeshPart(const QJsonObject &part)
{
    static const QSet<QString> kTypes = {
        QStringLiteral("box"), QStringLiteral("cylinder"), QStringLiteral("cone"), QStringLiteral("frustum"),
        QStringLiteral("sphere"), QStringLiteral("extrude"), QStringLiteral("loft"), QStringLiteral("revolve"),
        QStringLiteral("mesh"), QStringLiteral("boolean"), QStringLiteral("csg"), QStringLiteral("union"),
        QStringLiteral("subtract"), QStringLiteral("intersect")};
    return part.value(QStringLiteral("vertices")).isArray() ||
           kTypes.contains(part.value(QStringLiteral("type")).toString().trimmed().toLower());
}

bool readMeshJson(const QString &path, QList<RawMesh> &out, QString &unit, QString &err)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        err = QStringLiteral("Не удалось открыть файл: %1").arg(f.errorString());
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (doc.isNull()) {
        err = QStringLiteral("Ошибка JSON: %1").arg(pe.errorString());
        return false;
    }
    const QJsonObject root = meshJsonRoot(doc);
    unit = normalizeUnit(root.value(QStringLiteral("units")).toString(root.value(QStringLiteral("unit")).toString()));
    const QJsonArray parts = root.value(QStringLiteral("parts")).toArray();
    int faceCount = 0;
    for (int i = 0; i < parts.size(); ++i) {
        const QJsonObject part = parts.at(i).toObject();
        RawMesh m;
        m.name = part.value(QStringLiteral("name")).toString().trimmed();
        m.material = part.value(QStringLiteral("material")).toString().trimmed();
        QColor col(part.value(QStringLiteral("color")).toString().trimmed());
        if (part.contains(QStringLiteral("type"))) { // parametric part, millimetres
            AiParametric3dModel model;
            QString partErr;
            if (!AiParametric3dEngine::buildFromJson(QJsonObject{{QStringLiteral("parts"), QJsonArray{part}}}, model, &partErr)) {
                err = QStringLiteral("Деталь %1: %2").arg(i + 1).arg(partErr);
                return false;
            }
            const AiParametric3dPartMesh &pm = model.parts.first();
            for (const auto &tri : pm.triangles) {
                AiFace3d face;
                for (int k = 0; k < 3; ++k) {
                    const AiParametric3dVec3 &v = pm.vertices.at(tri[size_t(k)]);
                    face.vertices.append({v.x, v.y, v.z});
                }
                m.faces.append(face);
                m.colors.append(col);
            }
        } else {
            QList<AiVec3d> verts;
            const QJsonArray va = part.value(QStringLiteral("vertices")).toArray();
            for (const QJsonValue &v : va) {
                const QJsonArray c = v.toArray();
                const QJsonObject o = v.toObject();
                const bool okArr = c.size() >= 3 && c.at(0).isDouble() && c.at(1).isDouble() && c.at(2).isDouble();
                const bool okObj = o.value(QStringLiteral("x")).isDouble() && o.value(QStringLiteral("y")).isDouble() &&
                                   o.value(QStringLiteral("z")).isDouble();
                if (!okArr && !okObj) {
                    err = QStringLiteral("Деталь %1: неверные координаты вершины %2.").arg(i + 1).arg(verts.size());
                    return false;
                }
                verts.append(okArr ? AiVec3d{c.at(0).toDouble(), c.at(1).toDouble(), c.at(2).toDouble()}
                                   : AiVec3d{o.value(QStringLiteral("x")).toDouble(), o.value(QStringLiteral("y")).toDouble(),
                                             o.value(QStringLiteral("z")).toDouble()});
            }
            const QJsonArray fa = part.value(QStringLiteral("faces")).isArray()
                ? part.value(QStringLiteral("faces")).toArray()
                : part.value(QStringLiteral("triangles")).toArray();
            for (const QJsonValue &fv : fa) {
                QList<AiVec3d> poly;
                const QJsonArray refs = fv.toArray();
                for (const QJsonValue &r : refs) {
                    const int idx = r.toInt(-1);
                    if (idx < 0 || idx >= verts.size()) {
                        err = QStringLiteral("Деталь %1: грань ссылается на несуществующую вершину.").arg(i + 1);
                        return false;
                    }
                    poly.append(verts.at(idx));
                }
                if (poly.size() < 3) {
                    err = QStringLiteral("Деталь %1: грань содержит меньше трёх вершин.").arg(i + 1);
                    return false;
                }
                const QList<QList<AiVec3d>> pieces = splitConcavePolygon(poly);
                for (const QList<AiVec3d> &piece : pieces) {
                    m.faces.append(AiFace3d{piece, {}});
                    m.colors.append(col);
                }
            }
        }
        faceCount += m.faces.size();
        if (faceCount > kMaxMeshFaces) {
            err = QStringLiteral("Модель содержит больше %1 граней: слишком велика для встроенного просмотра.").arg(kMaxMeshFaces);
            return false;
        }
        out.append(m);
    }
    return true;
}

/// Bit k of a face mask: draw the edge k -> k+1. An edge shared by two faces whose normals differ by
/// less than acos(smoothCos) is a tessellation artefact, not a feature edge.
QList<quint32> featureEdgeMasks(const QList<AiFace3d> &faces, double smoothCos, bool *closedOut = nullptr)
{
    struct EdgeUse { int face0 = -1, count = 0; bool feature = true; };
    int nVerts = 0;
    const QList<QList<int>> ids = weldFaces(faces, nVerts);
    QHash<quint64, EdgeUse> edges;
    auto edgeKey = [](int a, int b) { return (quint64(quint32(std::min(a, b))) << 32) | quint32(std::max(a, b)); };
    for (int fi = 0; fi < ids.size(); ++fi) {
        const QList<int> &row = ids.at(fi);
        for (int k = 0; k < row.size(); ++k) {
            EdgeUse &e = edges[edgeKey(row.at(k), row.at((k + 1) % row.size()))];
            ++e.count;
            if (e.count == 1) e.face0 = fi;
            else if (e.count == 2) {
                e.feature = std::fabs(vecDot3(faces.at(e.face0).normal, faces.at(fi).normal)) < smoothCos;
            } else {
                e.feature = true;
            }
        }
    }
    if (closedOut) {
        *closedOut = std::all_of(edges.cbegin(), edges.cend(), [](const EdgeUse &e) { return e.count == 2; });
    }
    QList<quint32> masks;
    masks.reserve(ids.size());
    for (const QList<int> &row : ids) {
        quint32 mask = 0;
        for (int k = 0; k < row.size() && k < 32; ++k) {
            if (edges.value(edgeKey(row.at(k), row.at((k + 1) % row.size()))).feature) mask |= (1u << k);
        }
        masks.append(mask);
    }
    return masks;
}

/// Normals, feature edges, bounds and properties of one component. False when nothing is drawable.
bool finalizeMesh(RawMesh &raw, double toMeters, int index, AiIfc3dElementSummary &s)
{
    s.surfaceFaces.reserve(raw.faces.size());
    int degenerate = 0;
    double volume6 = 0.0;
    for (int i = 0; i < raw.faces.size(); ++i) {
        AiFace3d face = raw.faces.at(i);
        for (AiVec3d &p : face.vertices) p = {p.x * toMeters, p.y * toMeters, p.z * toMeters};
        const AiVec3d n = newellNormal(face.vertices);
        if (vecLen3(n) <= 1e-20) {
            ++degenerate;
            continue;
        }
        face.normal = vecNormalize3(n);
        for (const AiVec3d &p : face.vertices) s.worldBounds.includePoint(p);
        s.surfaceFaces.append(face);
        s.faceColors.append(raw.colors.value(i));
    }
    if (s.surfaceFaces.isEmpty()) return false;

    const AiVec3d o = s.worldBounds.min;
    for (const AiFace3d &f : s.surfaceFaces) {
        for (int k = 1; k + 1 < f.vertices.size(); ++k) {
            volume6 += vecDot3(vecSub3(f.vertices.at(0), o),
                               vecCross3(vecSub3(f.vertices.at(k), o), vecSub3(f.vertices.at(k + 1), o)));
        }
    }

    bool closed = false;
    s.faceEdgeMasks = featureEdgeMasks(s.surfaceFaces, 0.906, &closed);
    closed = closed && degenerate == 0;

    s.stepId = 0;
    s.globalId = QStringLiteral("BODY-%1").arg(index + 1, 4, 10, QLatin1Char('0'));
    s.ifcClass = QStringLiteral("MESH");
    s.name = raw.name.isEmpty() ? QStringLiteral("Тело %1").arg(index + 1) : raw.name;
    s.parentName = raw.parent;
    s.styleColor = paletteColor(index);
    s.doubleSided = true;
    s.properties.insert(QStringLiteral("Граней"), QString::number(s.surfaceFaces.size()));
    if (degenerate > 0) s.properties.insert(QStringLiteral("Вырожденных граней пропущено"), QString::number(degenerate));
    if (!raw.material.isEmpty()) s.properties.insert(QStringLiteral("Материал"), raw.material);
    s.properties.insert(QStringLiteral("Замкнутое тело"), closed ? QStringLiteral("да") : QStringLiteral("нет"));
    if (closed) {
        s.properties.insert(QStringLiteral("Объём, см³"), QString::number(std::fabs(volume6) / 6.0 * 1e6, 'f', 3));
    }
    return true;
}

// ── Clash narrow phase ───────────────────────────────────────────────────────

struct Tri3
{
    AiVec3d a, b, c;
};

QList<Tri3> solidTriangles(const AiIfc3dElementSummary &el)
{
    QList<Tri3> out;
    auto fan = [&out](const QList<AiVec3d> &v) {
        for (int k = 1; k + 1 < v.size(); ++k) out.append({v.at(0), v.at(k), v.at(k + 1)});
    };
    if (needsPunchedOpenings(el) || el.surfaceFaces.isEmpty()) {
        const QList<MeshFace3m> faces = subdivideElementForOpeningsToFaces(el, 0, false);
        for (const MeshFace3m &f : faces) fan(f.vertices);
    } else {
        for (const AiFace3d &f : el.surfaceFaces) fan(f.vertices);
    }
    return out;
}

QList<Tri3> trianglesNear(const QList<Tri3> &tris, const AiAabb3d &region, double tol)
{
    QList<Tri3> out;
    for (const Tri3 &t : tris) {
        AiAabb3d b;
        b.includePoint(t.a);
        b.includePoint(t.b);
        b.includePoint(t.c);
        if (b.intersects(region, tol)) out.append(t);
    }
    return out;
}

/// The segment passes through the interior of the triangle by more than tol on both sides.
bool segmentPierces(const AiVec3d &p, const AiVec3d &q, const Tri3 &t, double tol)
{
    const AiVec3d raw = vecCross3(vecSub3(t.b, t.a), vecSub3(t.c, t.a));
    const double area2 = vecLen3(raw);
    if (area2 < 1e-20) return false;
    const AiVec3d n{raw.x / area2, raw.y / area2, raw.z / area2};
    const double dp = vecDot3(vecSub3(p, t.a), n);
    const double dq = vecDot3(vecSub3(q, t.a), n);
    if (!((dp > tol && dq < -tol) || (dp < -tol && dq > tol))) return false;
    const AiVec3d x = lerpVec3(p, q, dp / (dp - dq));
    const double w0 = vecDot3(vecCross3(vecSub3(t.b, t.a), vecSub3(x, t.a)), n) / area2;
    const double w1 = vecDot3(vecCross3(vecSub3(t.c, t.b), vecSub3(x, t.b)), n) / area2;
    const double w2 = vecDot3(vecCross3(vecSub3(t.a, t.c), vecSub3(x, t.c)), n) / area2;
    return w0 > 1e-6 && w1 > 1e-6 && w2 > 1e-6;
}

/// Ray parity along three skew directions; an open surface gives no unanimous answer.
bool isInsideSolid(const AiVec3d &p, const QList<Tri3> &tris)
{
    static const AiVec3d kDirs[3] = {
        vecNormalize3({0.8123, 0.4311, 0.3927}), vecNormalize3({-0.3719, 0.8457, 0.3829}), vecNormalize3({0.2917, -0.4133, 0.8627})};
    for (const AiVec3d &d : kDirs) {
        int hits = 0;
        for (const Tri3 &t : tris) { // Moller-Trumbore
            const AiVec3d e1 = vecSub3(t.b, t.a), e2 = vecSub3(t.c, t.a);
            const AiVec3d h = vecCross3(d, e2);
            const double det = vecDot3(e1, h);
            if (std::fabs(det) < 1e-18) continue;
            const AiVec3d s = vecSub3(p, t.a);
            const double u = vecDot3(s, h) / det;
            if (u < 0.0 || u > 1.0) continue;
            const AiVec3d q = vecCross3(s, e1);
            const double v = vecDot3(d, q) / det;
            if (v < 0.0 || u + v > 1.0) continue;
            if (vecDot3(e2, q) / det > 0.0) ++hits;
        }
        if (hits % 2 == 0) return false;
    }
    return true;
}

enum class MeshOverlap { Disjoint, Intersecting, TooDense };

MeshOverlap meshOverlap(const QList<Tri3> &a, const QList<Tri3> &b, const AiAabb3d &region,
                        double tol, qint64 maxPairs)
{
    const QList<Tri3> na = trianglesNear(a, region, tol);
    const QList<Tri3> nb = trianglesNear(b, region, tol);
    if (qint64(na.size()) * nb.size() > maxPairs) return MeshOverlap::TooDense;
    for (const Tri3 &ta : na) {
        for (const Tri3 &tb : nb) {
            if (segmentPierces(ta.a, ta.b, tb, tol) || segmentPierces(ta.b, ta.c, tb, tol) ||
                segmentPierces(ta.c, ta.a, tb, tol) || segmentPierces(tb.a, tb.b, ta, tol) ||
                segmentPierces(tb.b, tb.c, ta, tol) || segmentPierces(tb.c, tb.a, ta, tol)) {
                return MeshOverlap::Intersecting;
            }
        }
    }
    // One solid inside the other, or boxes whose side faces coincide: no edge pierces a face.
    const int grid = (a.size() + b.size() > 20000) ? 3 : 5;
    for (int ix = 0; ix < grid; ++ix) {
        for (int iy = 0; iy < grid; ++iy) {
            for (int iz = 0; iz < grid; ++iz) {
                const AiVec3d p{
                    region.min.x + (region.max.x - region.min.x) * (ix + 0.4871) / grid,
                    region.min.y + (region.max.y - region.min.y) * (iy + 0.5137) / grid,
                    region.min.z + (region.max.z - region.min.z) * (iz + 0.4943) / grid};
                if (isInsideSolid(p, a) && isInsideSolid(p, b)) return MeshOverlap::Intersecting;
            }
        }
    }
    return MeshOverlap::Disjoint;
}

bool isMepClass(const QString &c)
{
    for (const char *prefix : {"IFCFLOW", "IFCDISTRIBUTION", "IFCPIPE", "IFCDUCT", "IFCCABLE", "IFCENERGYCONVERSION",
                               "IFCSANITARY", "IFCAIRTERMINAL", "IFCVALVE", "IFCPUMP", "IFCFAN"}) {
        if (c.startsWith(QLatin1String(prefix))) return true;
    }
    return false;
}

} // namespace

AiIfc3dCamera AiIfc3dCamera::fromPreset(const QString &presetName)
{
    const QString k = presetName.trimmed().toLower();
    AiIfc3dCamera cam;
    if (k == QLatin1String("iso_ne")) {
        cam.preset = QStringLiteral("iso_ne"); cam.yawDeg = 135.0; cam.pitchDeg = 30.0;
    } else if (k == QLatin1String("iso_nw")) {
        cam.preset = QStringLiteral("iso_nw"); cam.yawDeg = -135.0; cam.pitchDeg = 30.0;
    } else if (k == QLatin1String("iso_se")) {
        cam.preset = QStringLiteral("iso_se"); cam.yawDeg = 45.0; cam.pitchDeg = 30.0;
    } else if (k == QLatin1String("top") || k == QLatin1String("plan") || k == QLatin1String("section_z")) {
        cam.preset = k.isEmpty() ? QStringLiteral("top") : k; cam.yawDeg = 0.0; cam.pitchDeg = 89.5;
    } else if (k == QLatin1String("south") || k == QLatin1String("front") || k == QLatin1String("facade_south")) {
        cam.preset = QStringLiteral("south"); cam.yawDeg = 0.0; cam.pitchDeg = 2.0;
    } else if (k == QLatin1String("north") || k == QLatin1String("back") || k == QLatin1String("facade_north")) {
        cam.preset = QStringLiteral("north"); cam.yawDeg = 180.0; cam.pitchDeg = 2.0;
    } else if (k == QLatin1String("east") || k == QLatin1String("right") || k == QLatin1String("facade_east") || k == QLatin1String("section_x")) {
        cam.preset = k; cam.yawDeg = 90.0; cam.pitchDeg = 2.0;
    } else if (k == QLatin1String("west") || k == QLatin1String("left") || k == QLatin1String("facade_west") || k == QLatin1String("section_y")) {
        cam.preset = k; cam.yawDeg = -90.0; cam.pitchDeg = 2.0;
    } else {
        cam.preset = QStringLiteral("iso_sw"); cam.yawDeg = -45.0; cam.pitchDeg = 30.0;
    }
    return cam;
}

QJsonObject AiIfc3dCamera::toJson() const
{
    return QJsonObject{
        {QStringLiteral("preset"), preset},
        {QStringLiteral("yaw_deg"), yawDeg},
        {QStringLiteral("pitch_deg"), pitchDeg},
        {QStringLiteral("zoom"), zoom},
        {QStringLiteral("pan_x"), panX},
        {QStringLiteral("pan_y"), panY},
        {QStringLiteral("perspective"), perspective}
    };
}

QJsonObject AiIfc3dElementSummary::toJson() const
{
    QJsonObject pObj;
    for (auto it = properties.cbegin(); it != properties.cend(); ++it) {
        pObj.insert(it.key(), it.value());
    }
    return QJsonObject{
        {QStringLiteral("step_id"), stepId},
        {QStringLiteral("global_id"), globalId},
        {QStringLiteral("ifc_class"), ifcClass},
        {QStringLiteral("name"), name},
        {QStringLiteral("storey"), storey},
        {QStringLiteral("world_bounds"), worldBounds.toJson()},
        {QStringLiteral("opening_voids_count"), openingVoids.size()},
        {QStringLiteral("properties"), pObj}
    };
}

QJsonObject AiIfc3dHitResult::toJson() const
{
    QJsonObject pObj;
    for (auto it = properties.cbegin(); it != properties.cend(); ++it) {
        pObj.insert(it.key(), it.value());
    }
    return QJsonObject{
        {QStringLiteral("hit"), hit},
        {QStringLiteral("element_index"), elementIndex},
        {QStringLiteral("global_id"), globalId},
        {QStringLiteral("ifc_class"), ifcClass},
        {QStringLiteral("name"), name},
        {QStringLiteral("storey"), storey},
        {QStringLiteral("world_bounds"), worldBounds.toJson()},
        {QStringLiteral("properties"), pObj}
    };
}

bool AiIfc3dScene::loadFromIfcFile(const QString &ifcPath, QString *errOut)
{
    m_valid = false;
    m_filePath = QDir::cleanPath(QFileInfo(ifcPath).absoluteFilePath());
    m_schema.clear();
    m_projectName.clear();
    m_storeys.clear();
    m_bounds = AiAabb3d{};
    m_elements.clear();
    m_warnings.clear();
    m_meshUnit.clear();
    m_meshUnitAssumed = false;
    m_sourceKind = SourceKind::Ifc;

    if (ifcPath.trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан путь к IFC-файлу.");
        return false;
    }

    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(ifcPath);
    if (!idx.isOk()) {
        if (errOut) {
            *errOut = idx.diagnostics().errorMessage.isEmpty()
                ? QStringLiteral("Не удалось разобрать IFC-файл '%1'.").arg(ifcPath)
                : idx.diagnostics().errorMessage;
        }
        return false;
    }

    const AiIfcGeometryProviderReport geom = AiIfcGeometryProvider::extractFromIfcFile(ifcPath, idx);
    if (!geom.ok) {
        if (errOut) {
            *errOut = geom.errorMessage.isEmpty()
                ? QStringLiteral("Не удалось извлечь 3D-геометрию IFC-модели.")
                : geom.errorMessage;
        }
        return false;
    }

    m_schema = idx.schema();
    m_projectName = QFileInfo(ifcPath).fileName();
    m_storeys = idx.storeys();

    for (const AiIfcIndexedElement &el : idx.elements()) {
        const AiIfcElementGeometry *g = geom.findByStepId(el.address.stepId);
        if (!g || g->isOpeningVoid || !g->worldBounds.valid) continue;
        if (g->worldBounds.max.x - g->worldBounds.min.x < 1e-4 &&
            g->worldBounds.max.y - g->worldBounds.min.y < 1e-4 &&
            g->worldBounds.max.z - g->worldBounds.min.z < 1e-4) {
            continue;
        }

        AiIfc3dElementSummary s;
        s.stepId = el.address.stepId;
        s.globalId = el.address.globalId;
        s.ifcClass = el.ifcClass;
        s.name = el.name.isEmpty() ? el.ifcClass : el.name;
        s.storey = el.storeyName;
        s.worldBounds = g->worldBounds;
        s.surfaceFaces = g->surfaceFaces;
        if (std::any_of(s.surfaceFaces.cbegin(), s.surfaceFaces.cend(),
                        [](const AiFace3d &f) { return f.vertices.size() == 3; })) {
            s.faceEdgeMasks = featureEdgeMasks(s.surfaceFaces, 0.99999); // hide triangulation diagonals only
        }
        if (g->hasStyleColor) {
            s.styleColor = QColor::fromRgbF(
                qBound(0.0, g->styleR, 1.0),
                qBound(0.0, g->styleG, 1.0),
                qBound(0.0, g->styleB, 1.0));
        }
        for (const AiIfcGeometryOpeningCut &oc : g->openings) {
            if (oc.worldBox.valid) {
                s.openingVoids.append(oc.worldBox);
                s.openingFaces.append(oc.surfaceFaces);
            }
        }
        s.properties = el.effectiveProperties();
        if (!el.systemNames.isEmpty()) {
            s.properties.insert(QStringLiteral("IfcSystem"), el.systemNames.join(QStringLiteral(", ")));
        }
        if (el.ifcClass == QLatin1String("IFCSPACE") && !el.longName.isEmpty()) {
            s.name = QStringLiteral("%1 — %2").arg(el.name, el.longName);
        }

        m_bounds.includeBox(s.worldBounds);
        m_elements.append(std::move(s));
    }

    if (m_elements.isEmpty() || !m_bounds.valid) {
        if (errOut) {
            *errOut = QStringLiteral("В IFC-модели не найдено ни одного 3D-элемента для отображения.");
        }
        return false;
    }

    m_valid = true;
    return true;
}

double AiIfc3dMeasurement::dx() const { return std::fabs(b.x - a.x); }
double AiIfc3dMeasurement::dy() const { return std::fabs(b.y - a.y); }
double AiIfc3dMeasurement::dz() const { return std::fabs(b.z - a.z); }
double AiIfc3dMeasurement::length() const { return vecLen3(vecSub3(b, a)); }

QString AiIfc3dMeasurement::toText(bool millimetres) const
{
    return QStringLiteral("L = %1 · |ΔX| = %2 · |ΔY| = %3 · |ΔZ| = %4")
        .arg(formatLength(length(), millimetres), formatLength(dx(), millimetres),
             formatLength(dy(), millimetres), formatLength(dz(), millimetres));
}

QJsonObject AiIfc3dMeasurement::toJson() const
{
    return QJsonObject{
        {QStringLiteral("a_m"), QJsonArray{a.x, a.y, a.z}},
        {QStringLiteral("b_m"), QJsonArray{b.x, b.y, b.z}},
        {QStringLiteral("length_m"), length()},
        {QStringLiteral("dx_m"), dx()},
        {QStringLiteral("dy_m"), dy()},
        {QStringLiteral("dz_m"), dz()}
    };
}

AiVec3d AiIfc3dClash::center() const
{
    return {0.5 * (region.min.x + region.max.x), 0.5 * (region.min.y + region.max.y),
            0.5 * (region.min.z + region.max.z)};
}

QJsonObject AiIfc3dClash::toJson() const
{
    const AiVec3d c = center();
    return QJsonObject{
        {QStringLiteral("global_id_a"), globalIdA},
        {QStringLiteral("global_id_b"), globalIdB},
        {QStringLiteral("name_a"), nameA},
        {QStringLiteral("name_b"), nameB},
        {QStringLiteral("class_a"), classA},
        {QStringLiteral("class_b"), classB},
        {QStringLiteral("center_m"), QJsonArray{c.x, c.y, c.z}},
        {QStringLiteral("region"), region.toJson()},
        {QStringLiteral("penetration_depth_m"), penetrationDepthMeters},
        {QStringLiteral("mesh_verified"), meshVerified}
    };
}

QJsonObject AiIfc3dClashReport::toJson() const
{
    QJsonArray arr;
    for (const AiIfc3dClash &c : clashes) arr.append(c.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("message"), message},
        {QStringLiteral("scope"), scope},
        {QStringLiteral("bounding_box_hits"), boundingBoxHits},
        {QStringLiteral("rejected_by_mesh"), rejectedByMesh},
        {QStringLiteral("clashes"), arr}
    };
}

bool AiIfc3dScene::isMeshJsonFile(const QString &filePath)
{
    QFile f(filePath);
    if (QFileInfo(filePath).suffix().compare(QLatin1String("json"), Qt::CaseInsensitive) != 0 ||
        !f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonArray parts = meshJsonRoot(QJsonDocument::fromJson(f.readAll())).value(QStringLiteral("parts")).toArray();
    if (parts.isEmpty()) return false;
    for (const QJsonValue &p : parts) {
        if (!isMeshPart(p.toObject())) return false;
    }
    return true;
}

bool AiIfc3dScene::loadModelFile(const QString &filePath, QString *errOut)
{
    auto fail = [errOut](const QString &msg) {
        if (errOut) *errOut = msg;
        return false;
    };
    if (filePath.trimmed().isEmpty()) return fail(QStringLiteral("Не указан путь к 3D-модели."));
    const QFileInfo fi(filePath);
    if (!fi.isFile()) return fail(QStringLiteral("Файл 3D-модели не найден: %1").arg(filePath));

    AiIfc3dScene next;
    next.m_unitOverride = m_unitOverride;
    const QString ext = fi.suffix().toLower();
    if (ext == QLatin1String("ifc")) {
        if (!next.loadFromIfcFile(filePath, errOut)) return false;
        *this = std::move(next);
        return true;
    }

    QList<RawMesh> raw;
    QString unit;
    QString err;
    bool ok = false;
    if (ext == QLatin1String("obj")) {
        next.m_sourceKind = SourceKind::Obj;
        next.m_schema = QStringLiteral("OBJ");
        ok = readObj(filePath, raw, unit, next.m_warnings, err);
    } else if (ext == QLatin1String("stl")) {
        next.m_sourceKind = SourceKind::Stl;
        next.m_schema = QStringLiteral("STL");
        ok = readStl(filePath, raw, next.m_warnings, err);
    } else if (ext == QLatin1String("step") || ext == QLatin1String("stp")) {
        next.m_sourceKind = SourceKind::Step;
        AiParametric3dModel stepModel;
        AiStepInspectSummary stepSum;
        ok = AiStepExchange::importStep(filePath, stepModel, &stepSum, &err);
        if (ok) {
            next.m_schema = stepSum.schema.trimmed().isEmpty() ? QStringLiteral("STEP") : stepSum.schema.trimmed();
            next.m_warnings.append(stepSum.warnings);
            unit = QStringLiteral("mm");
            for (int i = 0; i < stepModel.parts.size(); ++i) {
                const AiParametric3dPartMesh &pm = stepModel.parts.at(i);
                RawMesh m;
                m.name = pm.name.trimmed().isEmpty() ? QStringLiteral("Solid_%1").arg(i + 1) : pm.name.trimmed();
                m.material = pm.material.trimmed();
                const QColor col(pm.colorHex.trimmed());
                for (const auto &tri : pm.triangles) {
                    AiFace3d face;
                    for (int k = 0; k < 3; ++k) {
                        const AiParametric3dVec3 &v = pm.vertices.at(tri[size_t(k)]);
                        face.vertices.append({v.x, v.y, v.z});
                    }
                    m.faces.append(face);
                    m.colors.append(col);
                }
                raw.append(std::move(m));
            }
        }
    } else if (ext == QLatin1String("json")) {
        if (!isMeshJsonFile(filePath)) {
            return fail(QStringLiteral("JSON не содержит 3D-сборки: нужен массив parts с сетками или параметрическими телами."));
        }
        next.m_sourceKind = SourceKind::MeshJson;
        next.m_schema = QStringLiteral("JSON");
        ok = readMeshJson(filePath, raw, unit, err);
    } else {
        return fail(QStringLiteral("Формат .%1 не поддерживается. Доступны IFC, STEP, OBJ, STL и JSON-сборки.").arg(ext));
    }
    if (!ok) return fail(err);

    if (unitToMeters(m_unitOverride) > 0.0) {
        unit = m_unitOverride;
    } else if (unit.isEmpty()) {
        unit = QStringLiteral("mm");
        next.m_meshUnitAssumed = (next.m_sourceKind != SourceKind::MeshJson &&
                                  next.m_sourceKind != SourceKind::Step);
    }
    next.m_meshUnit = unit;
    next.m_filePath = QDir::cleanPath(fi.absoluteFilePath());
    next.m_projectName = fi.fileName();
    for (RawMesh &m : raw) {
        AiIfc3dElementSummary s;
        if (!finalizeMesh(m, unitToMeters(unit), next.m_elements.size(), s)) {
            if (!m.faces.isEmpty()) next.m_warnings << QStringLiteral("Пропущено тело «%1»: все грани вырождены.").arg(m.name);
            continue;
        }
        next.m_bounds.includeBox(s.worldBounds);
        next.m_elements.append(std::move(s));
    }
    if (next.m_elements.isEmpty() || !next.m_bounds.valid) {
        return fail(QStringLiteral("В файле нет ни одной грани для отображения."));
    }
    next.m_valid = true;
    *this = std::move(next);
    return true;
}

int AiIfc3dScene::indexOfGlobalId(const QString &globalId) const
{
    for (int i = 0; i < m_elements.size(); ++i) {
        if (m_elements.at(i).globalId == globalId) return i;
    }
    return -1;
}

QPointF AiIfc3dScene::projectToViewport(const AiVec3d &worldPoint, const AiIfc3dRenderOptions &opts) const
{
    double vz = 0.0;
    return makeViewFrame(m_bounds, opts, qBound(160, opts.widthPx, 4096), qBound(120, opts.heightPx, 4096))
        .project(worldPoint, vz);
}

AiIfc3dSurfacePick AiIfc3dScene::pickSurfacePoint(const QPointF &pixelPos,
                                                  const AiIfc3dRenderOptions &opts,
                                                  double snapPixels) const
{
    AiIfc3dSurfacePick res;
    if (!m_valid) return res;
    const ViewFrame view = makeViewFrame(m_bounds, opts, qBound(160, opts.widthPx, 4096),
                                         qBound(120, opts.heightPx, 4096));
    AiVec3d origin, dir;
    view.ray(pixelPos, origin, dir);

    const QList<MeshFace3m> faces = collectVisibleFaces(m_elements, opts);
    int best = -1;
    double bestVz = -1e30;
    bool bestIsSpace = true;
    for (int fi = 0; fi < faces.size(); ++fi) {
        const MeshFace3m &f = faces.at(fi);
        const double eyeDot = vecDot3(f.normal, view.vEye);
        if (!f.doubleSided && eyeDot <= -1e-5) continue;
        const double denom = vecDot3(f.normal, dir);
        if (std::fabs(denom) < 1e-9) continue;
        const double vz = vecDot3(vecSub3(f.vertices.first(), origin), f.normal) / denom;
        // A room volume is only picked where nothing solid is behind the cursor.
        const bool isSpace = m_elements.at(f.elemIndex).ifcClass == QLatin1String("IFCSPACE");
        if (isSpace == bestIsSpace ? vz <= bestVz : isSpace) continue;
        const AiVec3d p{origin.x + dir.x * vz, origin.y + dir.y * vz, origin.z + dir.z * vz};
        bool inside = false;
        for (int k = 1; k + 1 < f.vertices.size() && !inside; ++k) {
            const AiVec3d &a = f.vertices.at(0), &b = f.vertices.at(k), &c = f.vertices.at(k + 1);
            const double d0 = vecDot3(vecCross3(vecSub3(b, a), vecSub3(p, a)), f.normal);
            const double d1 = vecDot3(vecCross3(vecSub3(c, b), vecSub3(p, b)), f.normal);
            const double d2 = vecDot3(vecCross3(vecSub3(a, c), vecSub3(p, c)), f.normal);
            const double eps = 1e-9 * view.radius * view.radius;
            inside = (d0 >= -eps && d1 >= -eps && d2 >= -eps) || (d0 <= eps && d1 <= eps && d2 <= eps);
        }
        if (!inside) continue;
        best = fi;
        bestVz = vz;
        bestIsSpace = isSpace;
        res.point = p;
    }
    if (best < 0) return res;

    const MeshFace3m &f = faces.at(best);
    res.hit = true;
    res.normal = f.normal;
    res.elementIndex = f.elemIndex;
    res.globalId = m_elements.at(f.elemIndex).globalId;
    double nearest = snapPixels;
    for (const AiVec3d &v : f.vertices) {
        double vz = 0.0;
        const QPointF d = view.project(v, vz) - pixelPos;
        const double dist = std::hypot(d.x(), d.y());
        if (dist < nearest) {
            nearest = dist;
            res.point = v;
            res.snappedToVertex = true;
        }
    }
    return res;
}

AiIfc3dCamera AiIfc3dScene::cameraFocusedOn(const AiAabb3d &region, const AiIfc3dCamera &base) const
{
    AiIfc3dCamera cam = base;
    if (!region.valid || !m_bounds.valid) return cam;
    cam.preset = QStringLiteral("custom");
    cam.hasTarget = true;
    cam.target = {0.5 * (region.min.x + region.max.x), 0.5 * (region.min.y + region.max.y),
                  0.5 * (region.min.z + region.max.z)};
    cam.panX = 0.0;
    cam.panY = 0.0;
    const double sceneR = 0.5 * vecLen3(vecSub3(m_bounds.max, m_bounds.min));
    const double regionR = std::max(0.5 * vecLen3(vecSub3(region.max, region.min)), 1e-6);
    cam.zoom = qBound(0.5, sceneR / regionR, 20.0);
    return cam;
}

AiIfc3dClashReport AiIfc3dScene::findClashes(const AiIfc3dClashOptions &opts) const
{
    AiIfc3dClashReport rep;
    if (!m_valid) {
        rep.message = QStringLiteral("Модель не загружена.");
        return rep;
    }

    QList<int> first, second;
    if (isMeshModel()) {
        rep.scope = QStringLiteral("все пары компонентов");
        for (int i = 0; i < m_elements.size(); ++i) first.append(i);
        second = first;
        if (first.size() < 2) {
            rep.message = QStringLiteral("В модели одно тело: проверять не с чем.");
            return rep;
        }
    } else {
        rep.scope = QStringLiteral("инженерные системы × конструкции и архитектура");
        for (int i = 0; i < m_elements.size(); ++i) {
            const QString &c = m_elements.at(i).ifcClass;
            if (isMepClass(c)) first.append(i);
            else if (c != QLatin1String("IFCSPACE") && c != QLatin1String("IFCOPENINGELEMENT")) second.append(i);
        }
        if (first.isEmpty() || second.isEmpty()) {
            rep.message = first.isEmpty()
                ? QStringLiteral("В модели нет инженерных систем (IfcFlowSegment, IfcFlowTerminal и т. п.): проверять не с чем.")
                : QStringLiteral("В модели нет конструкций: проверять инженерные системы не с чем.");
            return rep;
        }
    }

    auto toSpatial = [this](int i, const QString &discipline) {
        const AiIfc3dElementSummary &el = m_elements.at(i);
        AiSpatialElement s;
        s.elementId = QString::number(i); // globalId may repeat in damaged files
        s.discipline = discipline;
        s.name = el.name;
        s.worldBounds = el.worldBounds;
        s.voidOpenings = el.openingVoids;
        return s;
    };
    AiSpatialClashOptions engineOpts;
    engineOpts.contactToleranceMeters = opts.contactToleranceMeters;
    engineOpts.includeSeparatedZDiagnostics = false;

    QHash<int, QList<Tri3>> triCache;
    auto trisOf = [&](int i) -> const QList<Tri3> & {
        auto it = triCache.find(i);
        if (it == triCache.end()) it = triCache.insert(i, solidTriangles(m_elements.at(i)));
        return it.value();
    };

    const bool sameSet = isMeshModel();
    for (const int i : std::as_const(first)) {
        QList<AiSpatialElement> others;
        for (const int j : std::as_const(second)) {
            if (sameSet && j <= i) continue;
            if (m_elements.at(i).worldBounds.intersects(m_elements.at(j).worldBounds)) {
                others.append(toSpatial(j, QStringLiteral("B")));
            }
        }
        if (others.isEmpty()) continue;
        const AiSpatialClashReport r = AiSpatialClashEngine::checkDisciplines(
            {toSpatial(i, QStringLiteral("A"))}, others, engineOpts);
        if (!r.ok) {
            rep.message = r.errorMessage;
            return rep;
        }
        for (const AiSpatialClashFinding &f : r.findings) {
            if (f.kind != AiSpatialClashKind::ConfirmedHardClash) continue;
            ++rep.boundingBoxHits;
            const int j = f.elementBId.toInt();
            const QList<Tri3> trisA = trisOf(i); // copies: the cache may rehash on the second lookup
            const QList<Tri3> trisB = trisOf(j);
            const MeshOverlap overlap = meshOverlap(trisA, trisB, f.clashRegion,
                                                    opts.contactToleranceMeters, opts.maxTrianglePairs);
            if (overlap == MeshOverlap::Disjoint) {
                ++rep.rejectedByMesh;
                continue;
            }
            const AiIfc3dElementSummary &a = m_elements.at(i);
            const AiIfc3dElementSummary &b = m_elements.at(j);
            AiIfc3dClash c;
            c.elementA = i;
            c.elementB = j;
            c.globalIdA = a.globalId;
            c.globalIdB = b.globalId;
            c.nameA = a.name;
            c.nameB = b.name;
            c.classA = a.ifcClass;
            c.classB = b.ifcClass;
            c.region = f.clashRegion;
            c.penetrationDepthMeters = f.penetrationDepthMeters;
            c.meshVerified = overlap == MeshOverlap::Intersecting;
            rep.clashes.append(c);
        }
    }
    std::stable_sort(rep.clashes.begin(), rep.clashes.end(), [](const AiIfc3dClash &a, const AiIfc3dClash &b) {
        return a.penetrationDepthMeters > b.penetrationDepthMeters;
    });
    rep.ok = true;
    return rep;
}

QImage AiIfc3dScene::render(const AiIfc3dRenderOptions &opts,
                            QList<QPair<QPolygonF, int>> *hitPolygonsOut) const
{
    return renderInternal(opts, hitPolygonsOut, nullptr);
}

QImage AiIfc3dScene::renderInternal(const AiIfc3dRenderOptions &opts,
                                    QList<QPair<QPolygonF, int>> *hitPolygonsOut,
                                    std::vector<int> *elemBufferOut) const
{
    if (hitPolygonsOut) hitPolygonsOut->clear();
    if (elemBufferOut) elemBufferOut->clear();
    const int w = qBound(160, opts.widthPx, 4096);
    const int h = qBound(120, opts.heightPx, 4096);

    QImage img(w, h, QImage::Format_ARGB32);
    const QColor bgTop = opts.darkBackground ? QColor(20, 26, 36) : QColor(244, 247, 251);
    const QColor bgBot = opts.darkBackground ? QColor(30, 41, 59) : QColor(229, 236, 245);
    img.fill(bgTop);

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    QLinearGradient grad(0, 0, 0, h);
    grad.setColorAt(0.0, bgTop);
    grad.setColorAt(1.0, bgBot);
    p.fillRect(0, 0, w, h, grad);

    const bool hasGuiFontSupport = (qobject_cast<QGuiApplication *>(QCoreApplication::instance()) != nullptr);

    if (!m_valid || !m_bounds.valid) {
        if (hasGuiFontSupport) {
            p.setPen(opts.darkBackground ? QColor(203, 213, 225) : QColor(71, 85, 105));
            p.drawText(QRectF(20, 20, w - 40, h - 40), Qt::AlignCenter, QStringLiteral("Нет загруженной 3D IFC-модели"));
        }
        return img;
    }

    QList<Box3m> boxes;
    const QList<MeshFace3m> meshFaces = collectVisibleFaces(m_elements, opts);

    const ViewFrame view = makeViewFrame(m_bounds, opts, w, h);
    const double radius = view.radius;
    const AiVec3d uRight = view.uRight;
    const AiVec3d vEye = view.vEye;
    const AiVec3d uUp = view.uUp;
    const AiVec3d lightDir{
        0.38 * uRight.x + 0.55 * vEye.x + 0.74 * uUp.x,
        0.38 * uRight.y + 0.55 * vEye.y + 0.74 * uUp.y,
        0.38 * uRight.z + 0.55 * vEye.z + 0.74 * uUp.z
    };
    const double camDist = view.camDist;
    auto projectPt = [&view](const AiVec3d &pt, double &vzOut) { return view.project(pt, vzOut); };

    // Draw scale-adaptive reference ground grid lines at minimum object Z
    {
        const double gz = m_bounds.min.z;
        const double pad = radius * 0.25;
        const double rawStep = std::max(1e-3, radius / 4.0);
        const double mag = std::pow(10.0, std::floor(std::log10(rawStep)));
        const double frac = rawStep / mag;
        const double gridStep = (frac <= 1.5) ? (1.0 * mag) : ((frac <= 3.5) ? (2.0 * mag) : ((frac <= 7.5) ? (5.0 * mag) : (10.0 * mag)));

        const double gx0 = std::floor((m_bounds.min.x - pad) / gridStep) * gridStep;
        const double gx1 = std::ceil((m_bounds.max.x + pad) / gridStep) * gridStep;
        const double gy0 = std::floor((m_bounds.min.y - pad) / gridStep) * gridStep;
        const double gy1 = std::ceil((m_bounds.max.y + pad) / gridStep) * gridStep;

        p.setPen(QPen(opts.darkBackground ? QColor(51, 65, 85, 110) : QColor(148, 163, 184, 100), 1.0));
        double dummyVz = 0.0;
        int nLines = 0;
        for (double gx = gx0; gx <= gx1 + gridStep * 0.25 && nLines < 40; gx += gridStep, ++nLines) {
            p.drawLine(projectPt({gx, gy0, gz}, dummyVz),
                       projectPt({gx, gy1, gz}, dummyVz));
        }
        nLines = 0;
        for (double gy = gy0; gy <= gy1 + gridStep * 0.25 && nLines < 40; gy += gridStep, ++nLines) {
            p.drawLine(projectPt({gx0, gy, gz}, dummyVz),
                       projectPt({gx1, gy, gz}, dummyVz));
        }
    }

    // Generate visible faces
    static const int kFaces[6][4] = {
        {0, 3, 2, 1}, // -Z bottom
        {4, 5, 6, 7}, // +Z top
        {0, 1, 5, 4}, // -Y south
        {3, 7, 6, 2}, // +Y north
        {0, 4, 7, 3}, // -X west
        {1, 2, 6, 5}  // +X east
    };
    static const AiVec3d kNormals[6] = {
        {0.0, 0.0, -1.0},
        {0.0, 0.0,  1.0},
        {0.0, -1.0, 0.0},
        {0.0,  1.0, 0.0},
        {-1.0, 0.0, 0.0},
        { 1.0, 0.0, 0.0}
    };

    std::vector<ProjFace> faces;
    faces.reserve(static_cast<size_t>(boxes.size()) * 4 + static_cast<size_t>(meshFaces.size()));
    const float depthScale = opts.camera.perspective
        ? float(1.0 / camDist)
        : float(radius);

    auto emitPolygon = [&](int elemIndex,
                           const QList<AiVec3d> &pts,
                           const AiVec3d &rawNormal,
                           const QColor &customColor,
                           bool selected,
                           bool translucent,
                           bool isCutFace,
                           const MeshFace3m *source) {
        if (pts.size() < 3) {
            return;
        }
        AiVec3d n = vecNormalize3(rawNormal);
        const double eyeDot = vecDot3(n, vEye);
        if (eyeDot <= -1e-5) {
            if (!source || !source->doubleSided) {
                return;
            }
            n = {-n.x, -n.y, -n.z};
        }
        const bool highlighted = source && source->highlighted;
        QPolygonF poly;
        QList<QPointF> screenPts;
        QList<float> depthKeys;
        poly.reserve(pts.size());
        screenPts.reserve(pts.size());
        depthKeys.reserve(pts.size());
        double sumDepth = 0.0;
        for (const AiVec3d &pt : pts) {
            double vz = 0.0;
            const QPointF sp = projectPt(pt, vz);
            const float dk = opts.camera.perspective
                ? float(1.0 / std::max(0.2 * camDist, camDist - vz))
                : float(vz);
            poly.append(sp);
            screenPts.append(sp);
            depthKeys.append(dk);
            sumDepth += dk;
        }
        const float avgDepth = float(sumDepth / static_cast<double>(pts.size()));

        QColor baseCol = isCutFace ? QColor(51, 65, 85) : customColor;
        if (selected) {
            baseCol = QColor(249, 115, 22, translucent ? 190 : 255);
        } else if (highlighted) {
            baseCol = QColor((baseCol.red() + kClashColor.red()) / 2,
                             (baseCol.green() + kClashColor.green()) / 2,
                             (baseCol.blue() + kClashColor.blue()) / 2, baseCol.alpha());
        }

        const double diff = std::max(0.0, vecDot3(n, lightDir));
        const double shade = isCutFace ? 0.95 : (0.58 + 0.42 * diff);
        const int rCol = qBound(0, static_cast<int>(std::round(baseCol.red() * shade)), 255);
        const int gCol = qBound(0, static_cast<int>(std::round(baseCol.green() * shade)), 255);
        const int bCol = qBound(0, static_cast<int>(std::round(baseCol.blue() * shade)), 255);

        const QString &ifcCls = (elemIndex >= 0 && elemIndex < m_elements.size())
            ? m_elements.at(elemIndex).ifcClass
            : QString();

        ProjFace pf;
        pf.poly = std::move(poly);
        pf.screenPts = std::move(screenPts);
        pf.depthKeys = std::move(depthKeys);
        pf.avgDepth = avgDepth;
        pf.depthBias = depthBiasMultiplierForClass(ifcCls, selected) * depthScale + (isCutFace ? 5e-5f * depthScale : 0.0f);
        pf.elemIndex = elemIndex;
        pf.fillColor = QColor(rCol, gCol, bCol, baseCol.alpha());
        pf.edgeColor = selected
            ? QColor(154, 52, 18, 255)
            : (opts.darkBackground ? QColor(15, 23, 42, 195) : QColor(51, 65, 85, 175));
        pf.edgeWidth = selected ? 2.2 : (opts.showWireframeEdges ? 0.9 : 0.0);
        pf.translucent = translucent;
        pf.selected = selected;
        pf.highlighted = highlighted;
        if (source) pf.edgeFlags = source->edgeFlags;
        faces.push_back(std::move(pf));
    };

    for (const MeshFace3m &mf : meshFaces) {
        emitPolygon(mf.elemIndex, mf.vertices, mf.normal, mf.baseColor, mf.selected, mf.translucent, false, &mf);
    }

    for (const Box3m &bx : boxes) {
        const AiVec3d v[8] = {
            {bx.x0, bx.y0, bx.z0}, {bx.x1, bx.y0, bx.z0},
            {bx.x1, bx.y1, bx.z0}, {bx.x0, bx.y1, bx.z0},
            {bx.x0, bx.y0, bx.z1}, {bx.x1, bx.y0, bx.z1},
            {bx.x1, bx.y1, bx.z1}, {bx.x0, bx.y1, bx.z1}
        };

        for (int fi = 0; fi < 6; ++fi) {
            const bool isCutFace = (fi == 1 && bx.clippedTop) ||
                                   (fi == 5 && bx.clippedEast) ||
                                   (fi == 3 && bx.clippedNorth);
            emitPolygon(bx.elemIndex,
                        {v[kFaces[fi][0]], v[kFaces[fi][1]], v[kFaces[fi][2]], v[kFaces[fi][3]]},
                        kNormals[fi], bx.baseColor, bx.selected, bx.translucent, isCutFace, nullptr);
        }
    }

    // End QPainter before writing directly to img.scanLine() during software Z-buffer rasterization
    p.end();

    const size_t totalPx = size_t(w) * size_t(h);
    std::vector<float> zBuf(totalPx, -1e30f);
    std::vector<int> localElemBuf;
    std::vector<int> &elemBuf = elemBufferOut ? *elemBufferOut : localElemBuf;
    elemBuf.assign(totalPx, -1);

    const float zTieEps = 1e-6f * std::max(1e-6f, depthScale);

    auto rasterizeTriangle = [&](const QPointF &p0In, float z0In,
                                 const QPointF &p1In, float z1In,
                                 const QPointF &p2In, float z2In,
                                 const QColor &fillColor,
                                 int elemIndex,
                                 float depthBias,
                                 bool translucent) {
        QPointF p0 = p0In, p1 = p1In, p2 = p2In;
        float z0 = z0In, z1 = z1In, z2 = z2In;

        const double ax = p1.x() - p0.x();
        const double ay = p1.y() - p0.y();
        double area = ax * (p2.y() - p0.y()) - ay * (p2.x() - p0.x());
        if (std::fabs(area) < 1e-4) {
            return;
        }
        if (area < 0.0) {
            std::swap(p1, p2);
            std::swap(z1, z2);
            area = -area;
        }
        const double invArea = 1.0 / area;

        const int minX = std::max(0, static_cast<int>(std::floor(std::min({p0.x(), p1.x(), p2.x()}))));
        const int maxX = std::min(w - 1, static_cast<int>(std::ceil(std::max({p0.x(), p1.x(), p2.x()}))));
        const int minY = std::max(0, static_cast<int>(std::floor(std::min({p0.y(), p1.y(), p2.y()}))));
        const int maxY = std::min(h - 1, static_cast<int>(std::ceil(std::max({p0.y(), p1.y(), p2.y()}))));
        if (minX > maxX || minY > maxY) {
            return;
        }

        const QRgb opaqueRgb = qRgba(fillColor.red(), fillColor.green(), fillColor.blue(), 255);
        const double e0x = p2.x() - p1.x(), e0y = p2.y() - p1.y();
        const double e1x = p0.x() - p2.x(), e1y = p0.y() - p2.y();
        const double e2x = p1.x() - p0.x(), e2y = p1.y() - p0.y();
        const double edgeEps = -1e-5 * area;

        for (int py = minY; py <= maxY; ++py) {
            const double cy = double(py) + 0.5;
            QRgb *row = reinterpret_cast<QRgb *>(img.scanLine(py));
            const size_t rowOff = size_t(py) * size_t(w);
            for (int px = minX; px <= maxX; ++px) {
                const double cx = double(px) + 0.5;
                const double c0 = e0x * (cy - p1.y()) - e0y * (cx - p1.x());
                const double c1 = e1x * (cy - p2.y()) - e1y * (cx - p2.x());
                const double c2 = e2x * (cy - p0.y()) - e2y * (cx - p0.x());
                if (c0 < edgeEps || c1 < edgeEps || c2 < edgeEps) {
                    continue;
                }
                const float w0 = float(c0 * invArea);
                const float w1 = float(c1 * invArea);
                const float w2 = 1.0f - w0 - w1;
                const float z = w0 * z0 + w1 * z1 + w2 * z2 + depthBias;
                const size_t idx = rowOff + size_t(px);
                if (!translucent) {
                    const float curZ = zBuf[idx];
                    if (z > curZ + zTieEps || (std::fabs(z - curZ) <= zTieEps && elemIndex > elemBuf[idx])) {
                        zBuf[idx] = z;
                        elemBuf[idx] = elemIndex;
                        row[px] = opaqueRgb;
                    }
                } else {
                    if (z >= zBuf[idx] - zTieEps) {
                        row[px] = blendPixelArgb32(row[px], fillColor);
                        if (elemBuf[idx] < 0) {
                            elemBuf[idx] = elemIndex;
                        }
                    }
                }
            }
        }
    };

    auto rasterizeDepthTestedEdge = [&](const QPointF &p0, float z0,
                                        const QPointF &p1, float z1,
                                        const QColor &edgeColor,
                                        double edgeWidth,
                                        float edgeBias) {
        const double dx = p1.x() - p0.x();
        const double dy = p1.y() - p0.y();
        const double dist = std::max(std::fabs(dx), std::fabs(dy));
        const int steps = std::max(1, static_cast<int>(std::ceil(dist)));
        if (steps > (w + h) * 8) {
            return;
        }
        const bool thick = (edgeWidth > 1.5);
        for (int s = 0; s <= steps; ++s) {
            const float t = float(s) / float(steps);
            const int px = static_cast<int>(std::round(p0.x() + dx * double(t)));
            const int py = static_cast<int>(std::round(p0.y() + dy * double(t)));
            const float z = z0 + (z1 - z0) * t + edgeBias;
            if (thick) {
                for (int oy = 0; oy <= 1; ++oy) {
                    const int ny = py + oy;
                    if (ny < 0 || ny >= h) continue;
                    QRgb *row = reinterpret_cast<QRgb *>(img.scanLine(ny));
                    const size_t rowOff = size_t(ny) * size_t(w);
                    for (int ox = 0; ox <= 1; ++ox) {
                        const int nx = px + ox;
                        if (nx < 0 || nx >= w) continue;
                        const size_t idx = rowOff + size_t(nx);
                        if (z >= zBuf[idx] - zTieEps) {
                            row[nx] = blendPixelArgb32(row[nx], edgeColor);
                        }
                    }
                }
            } else {
                if (px < 0 || px >= w || py < 0 || py >= h) continue;
                const size_t idx = size_t(py) * size_t(w) + size_t(px);
                if (z >= zBuf[idx] - zTieEps) {
                    QRgb *row = reinterpret_cast<QRgb *>(img.scanLine(py));
                    row[px] = blendPixelArgb32(row[px], edgeColor);
                }
            }
        }
    };

    // Pass 1: Opaque filled triangles into Z-buffer
    for (const ProjFace &pf : faces) {
        if (pf.translucent) continue;
        const int n = pf.screenPts.size();
        for (int k = 1; k + 1 < n; ++k) {
            rasterizeTriangle(pf.screenPts[0], pf.depthKeys[0],
                              pf.screenPts[k], pf.depthKeys[k],
                              pf.screenPts[k + 1], pf.depthKeys[k + 1],
                              pf.fillColor, pf.elemIndex, pf.depthBias, false);
        }
    }

    // Pass 2: Crisp, depth-tested outer boundary edges of opaque faces (zero flicker, no internal diagonals)
    const float edgeBiasScale = 0.004f * depthScale;
    for (const ProjFace &pf : faces) {
        if (pf.translucent || pf.edgeWidth <= 0.05) continue;
        const int n = pf.screenPts.size();
        const float eBias = pf.depthBias + edgeBiasScale;
        for (int k = 0; k < n; ++k) {
            if (int(pf.edgeFlags.size()) == n && !pf.edgeFlags[size_t(k)]) continue;
            const int nk = (k + 1) % n;
            rasterizeDepthTestedEdge(pf.screenPts[k], pf.depthKeys[k],
                                     pf.screenPts[nk], pf.depthKeys[nk],
                                     pf.edgeColor, pf.edgeWidth, eBias);
        }
    }

    // Pass 3: Translucent faces sorted back-to-front against opaque Z-buffer
    std::vector<const ProjFace *> transFaces;
    for (const ProjFace &pf : faces) {
        if (pf.translucent) {
            transFaces.push_back(&pf);
        }
    }
    std::stable_sort(transFaces.begin(), transFaces.end(), [](const ProjFace *a, const ProjFace *b) {
        return a->avgDepth < b->avgDepth;
    });
    for (const ProjFace *pf : transFaces) {
        const int n = pf->screenPts.size();
        for (int k = 1; k + 1 < n; ++k) {
            rasterizeTriangle(pf->screenPts[0], pf->depthKeys[0],
                              pf->screenPts[k], pf->depthKeys[k],
                              pf->screenPts[k + 1], pf->depthKeys[k + 1],
                              pf->fillColor, pf->elemIndex, pf->depthBias, true);
        }
        if (pf->edgeWidth > 0.05) {
            const float eBias = pf->depthBias + edgeBiasScale;
            for (int k = 0; k < n; ++k) {
                if (int(pf->edgeFlags.size()) == n && !pf->edgeFlags[size_t(k)]) continue;
                const int nk = (k + 1) % n;
                rasterizeDepthTestedEdge(pf->screenPts[k], pf->depthKeys[k],
                                         pf->screenPts[nk], pf->depthKeys[nk],
                                         pf->edgeColor, pf->edgeWidth, eBias);
            }
        }
    }

    // Record front-to-back hit polygons for backwards-compatible callers
    if (hitPolygonsOut) {
        std::stable_sort(faces.begin(), faces.end(), [](const ProjFace &a, const ProjFace &b) {
            return a.avgDepth < b.avgDepth;
        });
        hitPolygonsOut->reserve(static_cast<int>(faces.size()));
        for (int i = static_cast<int>(faces.size()) - 1; i >= 0; --i) {
            hitPolygonsOut->append(qMakePair(faces[static_cast<size_t>(i)].poly,
                                             faces[static_cast<size_t>(i)].elemIndex));
        }
    }

    // Re-open QPainter for crisp 2D HUD overlay and compass axes
    QPainter pHud(&img);
    pHud.setRenderHint(QPainter::Antialiasing, true);

    // Clash outlines are drawn over the scene: a pipe inside a beam must stay visible.
    if (!opts.highlightElementIds.isEmpty()) {
        QPainterPath outline;
        for (const ProjFace &pf : faces) {
            if (!pf.highlighted) continue;
            const int n = pf.screenPts.size();
            for (int k = 0; k < n; ++k) {
                if (int(pf.edgeFlags.size()) == n && !pf.edgeFlags[size_t(k)]) continue;
                outline.moveTo(pf.screenPts[k]);
                outline.lineTo(pf.screenPts[(k + 1) % n]);
            }
        }
        pHud.setBrush(Qt::NoBrush);
        pHud.setPen(QPen(kClashColor, 2.4, Qt::SolidLine, Qt::RoundCap));
        pHud.drawPath(outline);
    }
    drawMeasurements(pHud, view, opts, hasGuiFontSupport);

    // Draw compass axes + HUD overlay
    if (opts.showAxesAndLegend) {
        const QPointF gizmoC(52.0, h - 46.0);
        const double gizmoLen = 28.0;
        auto drawAxis = [&](const AiVec3d &ax, const QColor &col, const QString &lbl) {
            const double rx = vecDot3(ax, uRight);
            const double ry = vecDot3(ax, uUp);
            const QPointF endPt(gizmoC.x() + rx * gizmoLen, gizmoC.y() - ry * gizmoLen);
            pHud.setPen(QPen(col, 2.2));
            pHud.drawLine(gizmoC, endPt);
            if (hasGuiFontSupport) {
                pHud.setFont(QFont(QStringLiteral("Arial"), 8, QFont::Bold));
                pHud.drawText(QRectF(endPt.x() - 10, endPt.y() - 10, 20, 20), Qt::AlignCenter, lbl);
            }
        };
        drawAxis({1.0, 0.0, 0.0}, QColor(239, 68, 68), QStringLiteral("X"));
        drawAxis({0.0, 1.0, 0.0}, QColor(34, 197, 94), QStringLiteral("Y"));
        drawAxis({0.0, 0.0, 1.0}, QColor(59, 130, 246), QStringLiteral("Z"));

        if (hasGuiFontSupport) {
            const QString header = opts.overlayTitle.trimmed().isEmpty()
                ? QStringLiteral("%1 · %2 | Элементов: %3").arg(m_projectName, opts.camera.preset).arg(m_elements.size())
                : opts.overlayTitle.trimmed();
            pHud.setBrush(opts.darkBackground ? QColor(15, 23, 42, 185) : QColor(255, 255, 255, 210));
            pHud.setPen(opts.darkBackground ? QColor(51, 65, 85) : QColor(203, 213, 225));
            pHud.drawRoundedRect(QRectF(12, 12, std::min<double>(w - 24, 520.0), 30), 6, 6);
            pHud.setPen(opts.darkBackground ? QColor(241, 245, 249) : QColor(15, 23, 42));
            pHud.setFont(QFont(QStringLiteral("Arial"), 9, QFont::DemiBold));
            pHud.drawText(QRectF(20, 12, std::min<double>(w - 40, 504.0), 30),
                          Qt::AlignVCenter | Qt::AlignLeft, header);
        }
    }

    return img;
}

AiIfc3dHitResult AiIfc3dScene::hitTest(const QPointF &pixelPos,
                                       const AiIfc3dRenderOptions &opts) const
{
    AiIfc3dHitResult res;
    const int w = qBound(160, opts.widthPx, 4096);
    const int h = qBound(120, opts.heightPx, 4096);
    QList<QPair<QPolygonF, int>> hitPolys;
    std::vector<int> elemBuf;
    renderInternal(opts, &hitPolys, &elemBuf);

    const int px = static_cast<int>(std::floor(pixelPos.x()));
    const int py = static_cast<int>(std::floor(pixelPos.y()));
    if (px >= 0 && px < w && py >= 0 && py < h) {
        const size_t bufIdx = size_t(py) * size_t(w) + size_t(px);
        if (bufIdx < elemBuf.size()) {
            const int idx = elemBuf[bufIdx];
            if (idx >= 0 && idx < m_elements.size()) {
                const AiIfc3dElementSummary &el = m_elements.at(idx);
                res.hit = true;
                res.elementIndex = idx;
                res.globalId = el.globalId;
                res.ifcClass = el.ifcClass;
                res.name = el.name;
                res.storey = el.storey;
                res.worldBounds = el.worldBounds;
                res.properties = el.properties;
                return res;
            }
        }
    }

    for (const auto &pair : hitPolys) {
        if (pair.first.containsPoint(pixelPos, Qt::OddEvenFill)) {
            const int idx = pair.second;
            if (idx >= 0 && idx < m_elements.size()) {
                const AiIfc3dElementSummary &el = m_elements.at(idx);
                res.hit = true;
                res.elementIndex = idx;
                res.globalId = el.globalId;
                res.ifcClass = el.ifcClass;
                res.name = el.name;
                res.storey = el.storey;
                res.worldBounds = el.worldBounds;
                res.properties = el.properties;
                return res;
            }
        }
    }
    return res;
}

QJsonObject AiIfc3dScene::renderMultiViewPngs(const QString &ifcPath,
                                              const QString &outputDir,
                                              const QStringList &views,
                                              int widthPx,
                                              int heightPx,
                                              const AiIfc3dRenderOptions &baseOpts)
{
    auto makeErr = [](const QString &msg) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), msg}};
    };

    AiIfc3dScene scene;
    QString err;
    if (!scene.loadFromIfcFile(ifcPath, &err)) {
        return makeErr(err);
    }

    const QString cleanOutDir = outputDir.trimmed().isEmpty()
        ? QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_ifc3d_views"))
        : QDir::cleanPath(QFileInfo(outputDir).absoluteFilePath());
    if (!QDir().mkpath(cleanOutDir)) {
        return makeErr(QStringLiteral("Не удалось создать каталог для PNG-рендеров IFC: '%1'.").arg(cleanOutDir));
    }

    const QStringList requestedViews = views.isEmpty()
        ? QStringList{
              QStringLiteral("iso_sw"),
              QStringLiteral("section_z"),
              QStringLiteral("south"),
              QStringLiteral("north"),
              QStringLiteral("west"),
              QStringLiteral("east")
          }
        : views;

    const int w = qBound(240, widthPx, 2560);
    const int h = qBound(180, heightPx, 2048);
    const QString baseStem = QFileInfo(ifcPath).completeBaseName().isEmpty()
        ? QStringLiteral("model")
        : QFileInfo(ifcPath).completeBaseName();

    static const QSet<QString> kSupportedViews = {
        QStringLiteral("iso"), QStringLiteral("iso_sw"), QStringLiteral("iso_ne"),
        QStringLiteral("iso_nw"), QStringLiteral("iso_se"),
        QStringLiteral("top"), QStringLiteral("plan"),
        QStringLiteral("south"), QStringLiteral("front"),
        QStringLiteral("north"), QStringLiteral("back"),
        QStringLiteral("east"), QStringLiteral("right"),
        QStringLiteral("west"), QStringLiteral("left"),
        QStringLiteral("section_z"), QStringLiteral("section_x"), QStringLiteral("section_y")
    };

    QJsonArray viewResults;
    for (int i = 0; i < requestedViews.size(); ++i) {
        const QString vName = requestedViews.at(i).trimmed().toLower();
        if (vName.isEmpty()) continue;
        if (!kSupportedViews.contains(vName)) {
            return makeErr(QStringLiteral("Неподдерживаемый ракурс IFC view='%1' "
                                          "(допустимы: iso_sw, iso_ne, top, south, north, west, east, section_z, section_x, section_y).")
                               .arg(requestedViews.at(i)));
        }

        AiIfc3dRenderOptions opts = baseOpts;
        opts.widthPx = w;
        opts.heightPx = h;
        opts.camera = AiIfc3dCamera::fromPreset(vName);
        if (vName == QLatin1String("section_z") && !opts.clipZEnabled) {
            opts.clipZEnabled = true;
            const double lowZ = scene.storeys().isEmpty()
                ? scene.bounds().min.z
                : scene.storeys().first().second;
            opts.clipZMaxMeters = lowZ + 1.4;
            opts.camera.yawDeg = -45.0;
            opts.camera.pitchDeg = 42.0;
        } else if (vName == QLatin1String("section_x") && !opts.clipXEnabled) {
            opts.clipXEnabled = true;
            opts.clipXMaxMeters = (scene.bounds().min.x + scene.bounds().max.x) * 0.5;
            opts.camera.yawDeg = 55.0;
            opts.camera.pitchDeg = 22.0;
        } else if (vName == QLatin1String("section_y") && !opts.clipYEnabled) {
            opts.clipYEnabled = true;
            opts.clipYMaxMeters = (scene.bounds().min.y + scene.bounds().max.y) * 0.5;
            opts.camera.yawDeg = 145.0;
            opts.camera.pitchDeg = 22.0;
        }
        opts.overlayTitle = QStringLiteral("%1 · %2").arg(scene.projectName(), vName);

        const QImage img = scene.render(opts);
        const QString pngPath = QDir(cleanOutDir).filePath(QStringLiteral("%1_%2.png").arg(baseStem, vName));
        if (!img.save(pngPath, "PNG")) {
            return makeErr(QStringLiteral("Не удалось сохранить PNG ракурса IFC '%1'.").arg(pngPath));
        }

        const QFileInfo pfi(pngPath);
        viewResults.append(QJsonObject{
            {QStringLiteral("view"), vName},
            {QStringLiteral("png_path"), QDir::toNativeSeparators(pngPath)},
            {QStringLiteral("width"), img.width()},
            {QStringLiteral("height"), img.height()},
            {QStringLiteral("bytes"), static_cast<qint64>(pfi.size())},
            {QStringLiteral("clip_z_enabled"), opts.clipZEnabled},
            {QStringLiteral("clip_z_max_m"), opts.clipZEnabled ? opts.clipZMaxMeters : 0.0}
        });
    }

    QJsonArray storeysArr;
    for (const auto &st : scene.storeys()) {
        storeysArr.append(QJsonObject{{QStringLiteral("name"), st.first}, {QStringLiteral("elevation_m"), st.second}});
    }

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), QJsonObject{
            {QStringLiteral("engine"), QStringLiteral("AiIfc3dSceneRenderer (Pure C++20 / QtGui)")},
            {QStringLiteral("ifc_path"), QDir::toNativeSeparators(scene.filePath())},
            {QStringLiteral("schema"), scene.schema()},
            {QStringLiteral("output_dir"), QDir::toNativeSeparators(cleanOutDir)},
            {QStringLiteral("rendered_count"), viewResults.size()},
            {QStringLiteral("element_count"), scene.elementCount()},
            {QStringLiteral("bounds_m"), scene.bounds().toJson()},
            {QStringLiteral("storeys"), storeysArr},
            {QStringLiteral("views"), viewResults}
        }}
    };
}
