#include "engineering/AiIfc3dSceneRenderer.h"

#include "engineering/AiIfcModelIndex.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QJsonArray>
#include <QPainter>
#include <QPen>

#include <algorithm>
#include <cmath>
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

/// General 3D Sutherland-Hodgman polygon clipper against half-space p[axis] <= maxVal.
QList<AiVec3d> clipPolygonMaxAxis(const QList<AiVec3d> &poly, int axis, double maxVal)
{
    const int n = poly.size();
    if (n < 3) {
        return {};
    }
    QList<AiVec3d> out;
    out.reserve(n + 2);
    for (int i = 0; i < n; ++i) {
        const AiVec3d &cur = poly.at(i);
        const AiVec3d &nxt = poly.at((i + 1) % n);
        const double dc = coordAxis(cur, axis) - maxVal;
        const double dn = coordAxis(nxt, axis) - maxVal;
        const bool inC = (dc <= 1e-9);
        const bool inN = (dn <= 1e-9);
        if (inC) {
            out.append(cur);
            if (!inN) {
                const double denom = dn - dc;
                const double t = (std::fabs(denom) > 1e-12) ? qBound(0.0, -dc / denom, 1.0) : 0.0;
                out.append(lerpVec3(cur, nxt, t));
            }
        } else if (inN) {
            const double denom = dn - dc;
            const double t = (std::fabs(denom) > 1e-12) ? qBound(0.0, -dc / denom, 1.0) : 0.0;
            out.append(lerpVec3(cur, nxt, t));
        }
    }
    return (out.size() >= 3) ? out : QList<AiVec3d>{};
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

    // Build visible & clipped 3D geometry: walls (at any angle) and slabs with punched openings
    // use local-frame subdivision; all other elements render directly from their true IFC surface mesh.
    QList<Box3m> boxes;
    QList<MeshFace3m> meshFaces;
    AiAabb3d visibleBounds;
    for (int i = 0; i < m_elements.size(); ++i) {
        const AiIfc3dElementSummary &el = m_elements.at(i);
        if (!opts.showSpaces && el.ifcClass == QLatin1String("IFCSPACE")) continue;
        if (!opts.showRoof && el.ifcClass == QLatin1String("IFCROOF")) continue;
        if (!el.storey.isEmpty() && opts.hiddenStoreys.contains(el.storey)) continue;

        const bool isSel = (!opts.selectedGlobalId.isEmpty() && el.globalId == opts.selectedGlobalId);
        const bool hasPunchedOpenings =
            !el.openingVoids.isEmpty() &&
            (el.ifcClass.startsWith(QLatin1String("IFCWALL")) ||
             el.ifcClass == QLatin1String("IFCCURTAINWALL") ||
             el.ifcClass.startsWith(QLatin1String("IFCSLAB")));

        if (!hasPunchedOpenings && !el.surfaceFaces.isEmpty()) {
            bool translucent = false;
            QColor col = colorForIfcClass(el.ifcClass, translucent);
            if (el.styleColor.isValid()) {
                col = QColor(el.styleColor.red(), el.styleColor.green(), el.styleColor.blue(), col.alpha());
            }
            for (const AiFace3d &f : el.surfaceFaces) {
                QList<AiVec3d> clipped = f.vertices;
                if (opts.clipZEnabled) clipped = clipPolygonMaxAxis(clipped, 2, opts.clipZMaxMeters);
                if (opts.clipXEnabled && !clipped.isEmpty()) clipped = clipPolygonMaxAxis(clipped, 0, opts.clipXMaxMeters);
                if (opts.clipYEnabled && !clipped.isEmpty()) clipped = clipPolygonMaxAxis(clipped, 1, opts.clipYMaxMeters);
                if (clipped.size() < 3) {
                    continue;
                }
                for (const AiVec3d &pt : clipped) {
                    visibleBounds.includePoint(pt);
                }
                MeshFace3m mf;
                mf.vertices = std::move(clipped);
                mf.normal = f.normal;
                mf.elemIndex = i;
                mf.baseColor = col;
                mf.selected = isSel;
                mf.translucent = translucent;
                meshFaces.append(std::move(mf));
            }
            continue;
        }

        QList<MeshFace3m> subFaces = subdivideElementForOpeningsToFaces(el, i, isSel);
        for (MeshFace3m &mf : subFaces) {
            if (opts.clipZEnabled) mf.vertices = clipPolygonMaxAxis(mf.vertices, 2, opts.clipZMaxMeters);
            if (opts.clipXEnabled && !mf.vertices.isEmpty()) mf.vertices = clipPolygonMaxAxis(mf.vertices, 0, opts.clipXMaxMeters);
            if (opts.clipYEnabled && !mf.vertices.isEmpty()) mf.vertices = clipPolygonMaxAxis(mf.vertices, 1, opts.clipYMaxMeters);
            if (mf.vertices.size() < 3) {
                continue;
            }
            for (const AiVec3d &pt : mf.vertices) {
                visibleBounds.includePoint(pt);
            }
            meshFaces.append(std::move(mf));
        }
    }

    if (!visibleBounds.valid) {
        visibleBounds = m_bounds;
    }

    const AiVec3d center{
        (m_bounds.min.x + m_bounds.max.x) * 0.5,
        (m_bounds.min.y + m_bounds.max.y) * 0.5,
        (m_bounds.min.z + m_bounds.max.z) * 0.5
    };
    const double dxSpan = std::max(1e-3, m_bounds.max.x - m_bounds.min.x);
    const double dySpan = std::max(1e-3, m_bounds.max.y - m_bounds.min.y);
    const double dzSpan = std::max(1e-3, m_bounds.max.z - m_bounds.min.z);
    const double radius = std::max(1e-3, 0.5 * std::sqrt(dxSpan * dxSpan + dySpan * dySpan + dzSpan * dzSpan));

    // Camera orthonormal Z-up basis
    const double yaw = opts.camera.yawDeg * kPi / 180.0;
    const double pitch = qBound(-89.8, opts.camera.pitchDeg, 89.8) * kPi / 180.0;
    const double cy = std::cos(yaw), sy = std::sin(yaw);
    const double cp = std::cos(pitch), sp = std::sin(pitch);

    const AiVec3d uRight{cy, sy, 0.0};
    const AiVec3d vEye{sy * cp, -cy * cp, sp}; // vector from target toward camera
    const AiVec3d uUp{
        vEye.y * uRight.z - vEye.z * uRight.y,
        vEye.z * uRight.x - vEye.x * uRight.z,
        vEye.x * uRight.y - vEye.y * uRight.x
    };
    const AiVec3d lightDir{
        0.38 * uRight.x + 0.55 * vEye.x + 0.74 * uUp.x,
        0.38 * uRight.y + 0.55 * vEye.y + 0.74 * uUp.y,
        0.38 * uRight.z + 0.55 * vEye.z + 0.74 * uUp.z
    };

    const double zoom = qBound(0.1, opts.camera.zoom, 25.0);
    const double pxScale = (std::min(w, h) * 0.42 / radius) * zoom;
    const double screenCx = w * 0.5 + opts.camera.panX * w;
    const double screenCy = h * 0.5 + opts.camera.panY * h;
    const double camDist = radius * 3.4;

    auto projectPt = [&](const AiVec3d &pt, double &vzOut) -> QPointF {
        const AiVec3d d{pt.x - center.x, pt.y - center.y, pt.z - center.z};
        const double rx = vecDot3(d, uRight);
        const double ry = vecDot3(d, uUp);
        const double vz = vecDot3(d, vEye);
        vzOut = vz;
        double perspMul = 1.0;
        if (opts.camera.perspective) {
            const double depth = std::max(0.2 * camDist, camDist - vz);
            perspMul = camDist / depth;
        }
        return QPointF(screenCx + rx * pxScale * perspMul,
                       screenCy - ry * pxScale * perspMul);
    };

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
                           bool isCutFace) {
        if (pts.size() < 3) {
            return;
        }
        const AiVec3d n = vecNormalize3(rawNormal);
        const double eyeDot = vecDot3(n, vEye);
        if (eyeDot <= -1e-5) {
            return;
        }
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
        faces.push_back(std::move(pf));
    };

    for (const MeshFace3m &mf : meshFaces) {
        emitPolygon(mf.elemIndex, mf.vertices, mf.normal, mf.baseColor, mf.selected, mf.translucent, false);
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
                        kNormals[fi], bx.baseColor, bx.selected, bx.translucent, isCutFace);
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
