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
    double avgVz = 0.0;
    int elemIndex = -1;
    QColor fillColor;
    QColor edgeColor;
    double edgeWidth = 1.0;
};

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

QList<Box3m> subdivideWallForOpenings(const AiIfc3dElementSummary &el, int elemIndex, bool selected)
{
    bool translucent = false;
    const QColor col = colorForIfcClass(el.ifcClass, translucent);
    const AiAabb3d &b = el.worldBounds;
    Box3m full{b.min.x, b.min.y, b.min.z, b.max.x, b.max.y, b.max.z,
               elemIndex, col, false, false, false, selected, translucent};

    if (el.openingVoids.isEmpty() ||
        (!el.ifcClass.startsWith(QLatin1String("IFCWALL")) && el.ifcClass != QLatin1String("IFCCURTAINWALL"))) {
        return {full};
    }

    const double spanX = b.max.x - b.min.x;
    const double spanY = b.max.y - b.min.y;
    const bool alongX = (spanX >= spanY);
    const double wallMinU = alongX ? b.min.x : b.min.y;
    const double wallMaxU = alongX ? b.max.x : b.max.y;

    struct USpan { double u0; double u1; double z0; double z1; };
    QList<USpan> ops;
    for (const AiAabb3d &ob : el.openingVoids) {
        const AiAabb3d inter = b.intersection(ob);
        if (!inter.valid) continue;
        const double u0 = alongX ? inter.min.x : inter.min.y;
        const double u1 = alongX ? inter.max.x : inter.max.y;
        if (u1 - u0 > 0.05 && inter.max.z - inter.min.z > 0.05) {
            ops.append(USpan{u0, u1, inter.min.z, inter.max.z});
        }
    }
    if (ops.isEmpty()) {
        return {full};
    }
    std::sort(ops.begin(), ops.end(), [](const USpan &a, const USpan &c) { return a.u0 < c.u0; });

    QList<Box3m> pieces;
    auto pushSub = [&](double u0, double u1, double z0, double z1) {
        if (u1 - u0 <= 0.02 || z1 - z0 <= 0.02) return;
        Box3m sub = full;
        if (alongX) { sub.x0 = u0; sub.x1 = u1; }
        else { sub.y0 = u0; sub.y1 = u1; }
        sub.z0 = z0;
        sub.z1 = z1;
        pieces.append(sub);
    };

    double cursorU = wallMinU;
    for (const USpan &op : ops) {
        const double uStart = std::max(cursorU, op.u0);
        const double uEnd = std::min(wallMaxU, op.u1);
        if (uStart > cursorU + 0.02) {
            pushSub(cursorU, uStart, b.min.z, b.max.z);
        }
        if (uEnd > uStart + 0.02) {
            // Sill below opening + lintel above opening
            if (op.z0 > b.min.z + 0.02) {
                pushSub(uStart, uEnd, b.min.z, std::min(op.z0, b.max.z));
            }
            if (op.z1 < b.max.z - 0.02) {
                pushSub(uStart, uEnd, std::max(op.z1, b.min.z), b.max.z);
            }
        }
        cursorU = std::max(cursorU, uEnd);
    }
    if (wallMaxU > cursorU + 0.02) {
        pushSub(cursorU, wallMaxU, b.min.z, b.max.z);
    }
    return pieces.isEmpty() ? QList<Box3m>{full} : pieces;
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
        for (const AiIfcGeometryOpeningCut &oc : g->openings) {
            if (oc.worldBox.valid) s.openingVoids.append(oc.worldBox);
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
    if (hitPolygonsOut) hitPolygonsOut->clear();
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

    // Build visible & clipped 3D geometry: walls with punched openings use box subdivision;
    // all other elements render directly from their true IFC surface mesh (zero domain heuristics).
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
            (el.ifcClass.startsWith(QLatin1String("IFCWALL")) || el.ifcClass == QLatin1String("IFCCURTAINWALL"));

        if (!hasPunchedOpenings && !el.surfaceFaces.isEmpty()) {
            bool translucent = false;
            const QColor col = colorForIfcClass(el.ifcClass, translucent);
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

        QList<Box3m> subBoxes = subdivideWallForOpenings(el, i, isSel);
        for (Box3m &bx : subBoxes) {
            if (opts.clipZEnabled && bx.z1 > opts.clipZMaxMeters) {
                bx.z1 = opts.clipZMaxMeters;
                bx.clippedTop = true;
            }
            if (opts.clipXEnabled && bx.x1 > opts.clipXMaxMeters) {
                bx.x1 = opts.clipXMaxMeters;
                bx.clippedEast = true;
            }
            if (opts.clipYEnabled && bx.y1 > opts.clipYMaxMeters) {
                bx.y1 = opts.clipYMaxMeters;
                bx.clippedNorth = true;
            }
            if (bx.x1 - bx.x0 <= 1e-4 || bx.y1 - bx.y0 <= 1e-4 || bx.z1 - bx.z0 <= 1e-4) {
                continue;
            }
            visibleBounds.includePoint({bx.x0, bx.y0, bx.z0});
            visibleBounds.includePoint({bx.x1, bx.y1, bx.z1});
            boxes.append(bx);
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
    const double dxSpan = std::max(1.0, m_bounds.max.x - m_bounds.min.x);
    const double dySpan = std::max(1.0, m_bounds.max.y - m_bounds.min.y);
    const double dzSpan = std::max(1.0, m_bounds.max.z - m_bounds.min.z);
    const double radius = std::max(1.0, 0.5 * std::sqrt(dxSpan * dxSpan + dySpan * dySpan + dzSpan * dzSpan));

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

    // Draw reference ground grid lines at minimum building Z
    {
        const double gz = m_bounds.min.z;
        const double pad = radius * 0.25;
        const int gx0 = static_cast<int>(std::floor(m_bounds.min.x - pad));
        const int gx1 = static_cast<int>(std::ceil(m_bounds.max.x + pad));
        const int gy0 = static_cast<int>(std::floor(m_bounds.min.y - pad));
        const int gy1 = static_cast<int>(std::ceil(m_bounds.max.y + pad));
        const int step = std::max(1, static_cast<int>(std::round(radius / 5.0)));

        p.setPen(QPen(opts.darkBackground ? QColor(51, 65, 85, 110) : QColor(148, 163, 184, 100), 1.0));
        double dummyVz = 0.0;
        for (int gx = gx0; gx <= gx1; gx += step) {
            p.drawLine(projectPt({double(gx), double(gy0), gz}, dummyVz),
                       projectPt({double(gx), double(gy1), gz}, dummyVz));
        }
        for (int gy = gy0; gy <= gy1; gy += step) {
            p.drawLine(projectPt({double(gx0), double(gy), gz}, dummyVz),
                       projectPt({double(gx1), double(gy), gz}, dummyVz));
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

    auto emitPolygon = [&](int elemIndex,
                           const QList<AiVec3d> &pts,
                           const AiVec3d &rawNormal,
                           const QColor &customColor,
                           bool selected,
                           bool translucent,
                           bool isCutFace) {
        const AiVec3d n = vecNormalize3(rawNormal);
        const double eyeDot = vecDot3(n, vEye);
        if (eyeDot <= -1e-5) {
            return;
        }
        QPolygonF poly;
        poly.reserve(pts.size());
        double sumVz = 0.0;
        for (const AiVec3d &pt : pts) {
            double vz = 0.0;
            poly.append(projectPt(pt, vz));
            sumVz += vz;
        }
        const double avgVz = pts.isEmpty() ? 0.0 : (sumVz / static_cast<double>(pts.size()));

        QColor baseCol = isCutFace ? QColor(51, 65, 85) : customColor;
        if (selected) {
            baseCol = QColor(249, 115, 22, translucent ? 190 : 255);
        }

        const double diff = std::max(0.0, vecDot3(n, lightDir));
        const double shade = isCutFace ? 0.95 : (0.58 + 0.42 * diff);
        const int rCol = qBound(0, static_cast<int>(std::round(baseCol.red() * shade)), 255);
        const int gCol = qBound(0, static_cast<int>(std::round(baseCol.green() * shade)), 255);
        const int bCol = qBound(0, static_cast<int>(std::round(baseCol.blue() * shade)), 255);

        ProjFace pf;
        pf.poly = std::move(poly);
        pf.avgVz = avgVz;
        pf.elemIndex = elemIndex;
        pf.fillColor = QColor(rCol, gCol, bCol, baseCol.alpha());
        pf.edgeColor = selected
            ? QColor(154, 52, 18)
            : (opts.darkBackground ? QColor(15, 23, 42, 190) : QColor(51, 65, 85, 165));
        pf.edgeWidth = selected ? 2.2 : (opts.showWireframeEdges ? 0.9 : 0.0);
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

    // Painter's algorithm sort: back-to-front (smaller avgVz first -> larger avgVz closest to eye last)
    std::stable_sort(faces.begin(), faces.end(), [](const ProjFace &a, const ProjFace &b) {
        return a.avgVz < b.avgVz;
    });

    for (const ProjFace &pf : faces) {
        p.setBrush(pf.fillColor);
        if (pf.edgeWidth > 0.05) {
            p.setPen(QPen(pf.edgeColor, pf.edgeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        } else {
            p.setPen(Qt::NoPen);
        }
        p.drawPolygon(pf.poly);
    }

    // Record front-to-back hit polygons if requested
    if (hitPolygonsOut) {
        hitPolygonsOut->reserve(static_cast<int>(faces.size()));
        for (int i = static_cast<int>(faces.size()) - 1; i >= 0; --i) {
            hitPolygonsOut->append(qMakePair(faces[static_cast<size_t>(i)].poly,
                                             faces[static_cast<size_t>(i)].elemIndex));
        }
    }

    // Draw compass axes + HUD overlay
    if (opts.showAxesAndLegend) {
        const QPointF gizmoC(52.0, h - 46.0);
        const double gizmoLen = 28.0;
        auto drawAxis = [&](const AiVec3d &ax, const QColor &col, const QString &lbl) {
            const double rx = vecDot3(ax, uRight);
            const double ry = vecDot3(ax, uUp);
            const QPointF endPt(gizmoC.x() + rx * gizmoLen, gizmoC.y() - ry * gizmoLen);
            p.setPen(QPen(col, 2.2));
            p.drawLine(gizmoC, endPt);
            if (hasGuiFontSupport) {
                p.setFont(QFont(QStringLiteral("Arial"), 8, QFont::Bold));
                p.drawText(QRectF(endPt.x() - 10, endPt.y() - 10, 20, 20), Qt::AlignCenter, lbl);
            }
        };
        drawAxis({1.0, 0.0, 0.0}, QColor(239, 68, 68), QStringLiteral("X"));
        drawAxis({0.0, 1.0, 0.0}, QColor(34, 197, 94), QStringLiteral("Y"));
        drawAxis({0.0, 0.0, 1.0}, QColor(59, 130, 246), QStringLiteral("Z"));

        if (hasGuiFontSupport) {
            const QString header = opts.overlayTitle.trimmed().isEmpty()
                ? QStringLiteral("%1 · %2 | Элементов: %3").arg(m_projectName, opts.camera.preset).arg(m_elements.size())
                : opts.overlayTitle.trimmed();
            p.setBrush(opts.darkBackground ? QColor(15, 23, 42, 185) : QColor(255, 255, 255, 210));
            p.setPen(opts.darkBackground ? QColor(51, 65, 85) : QColor(203, 213, 225));
            p.drawRoundedRect(QRectF(12, 12, std::min<double>(w - 24, 520.0), 30), 6, 6);
            p.setPen(opts.darkBackground ? QColor(241, 245, 249) : QColor(15, 23, 42));
            p.setFont(QFont(QStringLiteral("Arial"), 9, QFont::DemiBold));
            p.drawText(QRectF(20, 12, std::min<double>(w - 40, 504.0), 30),
                       Qt::AlignVCenter | Qt::AlignLeft, header);
        }
    }

    return img;
}

AiIfc3dHitResult AiIfc3dScene::hitTest(const QPointF &pixelPos,
                                       const AiIfc3dRenderOptions &opts) const
{
    AiIfc3dHitResult res;
    QList<QPair<QPolygonF, int>> hitPolys;
    render(opts, &hitPolys);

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
