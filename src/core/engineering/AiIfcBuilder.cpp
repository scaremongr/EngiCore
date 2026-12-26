#include "engineering/AiIfcBuilder.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QLocale>
#include <QMap>
#include <QSaveFile>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace {

constexpr double kMinExtentMm = 10.0;
constexpr double kEps = 1e-6;
constexpr double kPi = 3.14159265358979323846;

QString fmtNum(double v, int decimals = 3)
{
    if (!std::isfinite(v) || std::abs(v) < 0.5 * std::pow(10.0, -decimals)) {
        return QStringLiteral("0.");
    }
    QString s = QLocale::c().toString(v, 'f', decimals);
    while (s.contains(QLatin1Char('.')) && s.endsWith(QLatin1Char('0'))) {
        s.chop(1);
    }
    return s;
}

QString normKey(const QString &s)
{
    return s.trimmed().toLower();
}

QString stepStr(const QString &text)
{
    return QLatin1Char('\'') + AiIfcBuilder::encodeStepString(text) + QLatin1Char('\'');
}

QString joinRefs(const QList<int> &ids)
{
    if (ids.isEmpty()) {
        return QStringLiteral("$");
    }
    QStringList parts;
    parts.reserve(ids.size());
    for (int id : ids) {
        parts.append(QStringLiteral("#%1").arg(id));
    }
    return QLatin1Char('(') + parts.join(QLatin1Char(',')) + QLatin1Char(')');
}

class StepWriter
{
public:
    explicit StepWriter(const QString &seedPrefix)
        : m_seedPrefix(seedPrefix)
    {
    }

    int add(const QString &entityName, const QString &argsBody)
    {
        const int id = m_nextId++;
        m_lines.append(QStringLiteral("#%1=%2(%3);").arg(id).arg(entityName, argsBody));
        return id;
    }

    QString nextGuid(const QString &salt)
    {
        for (int attempt = 0; attempt < 64; ++attempt) {
            const QString cand = AiIfcBuilder::deterministicGlobalId(
                QStringLiteral("%1|%2|%3|%4").arg(m_seedPrefix, salt).arg(++m_guidSeq).arg(attempt));
            if (!m_usedGuids.contains(cand)) {
                m_usedGuids.insert(cand);
                return cand;
            }
        }
        return AiIfcBuilder::deterministicGlobalId(QStringLiteral("%1|fallback|%2").arg(m_seedPrefix).arg(++m_guidSeq));
    }

    int addPoint3d(double x, double y, double z)
    {
        return add(QStringLiteral("IFCCARTESIANPOINT"),
                   QStringLiteral("(%1,%2,%3)").arg(fmtNum(x), fmtNum(y), fmtNum(z)));
    }

    int addPoint2d(double x, double y)
    {
        return add(QStringLiteral("IFCCARTESIANPOINT"),
                   QStringLiteral("(%1,%2)").arg(fmtNum(x), fmtNum(y)));
    }

    int addDir3d(double x, double y, double z)
    {
        return add(QStringLiteral("IFCDIRECTION"),
                   QStringLiteral("(%1,%2,%3)").arg(fmtNum(x, 9), fmtNum(y, 9), fmtNum(z, 9)));
    }

    int addAxis2Placement3d(double x, double y, double z,
                            bool customZ = false, double zx = 0.0, double zy = 0.0, double zz = 1.0,
                            bool customX = false, double xx = 1.0, double xy = 0.0, double xz = 0.0)
    {
        const int ptId = addPoint3d(x, y, z);
        const QString zRef = customZ ? QStringLiteral("#%1").arg(addDir3d(zx, zy, zz)) : QStringLiteral("$");
        const QString xRef = customX ? QStringLiteral("#%1").arg(addDir3d(xx, xy, xz)) : QStringLiteral("$");
        return add(QStringLiteral("IFCAXIS2PLACEMENT3D"),
                   QStringLiteral("#%1,%2,%3").arg(ptId).arg(zRef, xRef));
    }

    int addLocalPlacement(int parentPlacementId, int axis3dId)
    {
        const QString parentStr = parentPlacementId > 0
            ? QStringLiteral("#%1").arg(parentPlacementId)
            : QStringLiteral("$");
        return add(QStringLiteral("IFCLOCALPLACEMENT"),
                   QStringLiteral("%1,#%2").arg(parentStr).arg(axis3dId));
    }

    int addBoxProductShape(int bodySubCtxId,
                           double minX, double minY, double minZ,
                           double maxX, double maxY, double maxZ)
    {
        const double sx = std::max(kMinExtentMm, maxX - minX);
        const double sy = std::max(kMinExtentMm, maxY - minY);
        const double sz = std::max(kMinExtentMm, maxZ - minZ);
        const double cx = (minX + maxX) * 0.5;
        const double cy = (minY + maxY) * 0.5;

        const int p2d = addPoint2d(cx, cy);
        const int ax2d = add(QStringLiteral("IFCAXIS2PLACEMENT2D"), QStringLiteral("#%1,$").arg(p2d));
        const int rect = add(QStringLiteral("IFCRECTANGLEPROFILEDEF"),
                             QStringLiteral(".AREA.,$,#%1,%2,%3").arg(ax2d).arg(fmtNum(sx), fmtNum(sy)));
        const int ax3d = addAxis2Placement3d(0.0, 0.0, minZ, true, 0.0, 0.0, 1.0, true, 1.0, 0.0, 0.0);
        const int zDir = addDir3d(0.0, 0.0, 1.0);
        const int solid = add(QStringLiteral("IFCEXTRUDEDAREASOLID"),
                              QStringLiteral("#%1,#%2,#%3,%4").arg(rect).arg(ax3d).arg(zDir).arg(fmtNum(sz)));
        const int shapeRep = add(QStringLiteral("IFCSHAPEREPRESENTATION"),
                                 QStringLiteral("#%1,'Body','SweptSolid',(#%2)").arg(bodySubCtxId).arg(solid));
        return add(QStringLiteral("IFCPRODUCTDEFINITIONSHAPE"), QStringLiteral("$,$,(#%1)").arg(shapeRep));
    }

    int addExtrudedPolygonShapeItem(const QList<QPair<double, double>> &poly2dMm,
                                    double depthMm,
                                    double ox, double oy, double oz,
                                    double zx, double zy, double zz,
                                    double xx, double xy, double xz)
    {
        if (poly2dMm.size() < 3) {
            return 0;
        }
        const double depth = std::max(kMinExtentMm, depthMm);
        QStringList ptRefs;
        ptRefs.reserve(poly2dMm.size() + 1);
        for (const auto &pt : poly2dMm) {
            ptRefs.append(QStringLiteral("#%1").arg(addPoint2d(pt.first, pt.second)));
        }
        const auto &firstPt = poly2dMm.first();
        const auto &lastPt = poly2dMm.last();
        if (std::abs(firstPt.first - lastPt.first) > 1e-6 ||
            std::abs(firstPt.second - lastPt.second) > 1e-6) {
            ptRefs.append(ptRefs.first());
        }
        const int poly = add(QStringLiteral("IFCPOLYLINE"),
                             QStringLiteral("(%1)").arg(ptRefs.join(QLatin1Char(','))));
        const int prof = add(QStringLiteral("IFCARBITRARYCLOSEDPROFILEDEF"),
                             QStringLiteral(".AREA.,$,#%1").arg(poly));
        const int ax3d = addAxis2Placement3d(ox, oy, oz, true, zx, zy, zz, true, xx, xy, xz);
        const int zDir = addDir3d(0.0, 0.0, 1.0);
        return add(QStringLiteral("IFCEXTRUDEDAREASOLID"),
                   QStringLiteral("#%1,#%2,#%3,%4").arg(prof).arg(ax3d).arg(zDir).arg(fmtNum(depth)));
    }

    int addExtrudedPolygonProductShape(int bodySubCtxId,
                                       const QList<QPair<double, double>> &poly2dMm,
                                       double depthMm,
                                       double ox, double oy, double oz,
                                       double zx, double zy, double zz,
                                       double xx, double xy, double xz)
    {
        const int solid = addExtrudedPolygonShapeItem(poly2dMm, depthMm, ox, oy, oz, zx, zy, zz, xx, xy, xz);
        if (solid <= 0) return 0;
        const int shapeRep = add(QStringLiteral("IFCSHAPEREPRESENTATION"),
                                 QStringLiteral("#%1,'Body','SweptSolid',(#%2)").arg(bodySubCtxId).arg(solid));
        return add(QStringLiteral("IFCPRODUCTDEFINITIONSHAPE"), QStringLiteral("$,$,(#%1)").arg(shapeRep));
    }

    int addBoxShapeItem(double minX, double minY, double minZ,
                        double maxX, double maxY, double maxZ)
    {
        const double sx = std::max(kMinExtentMm, maxX - minX);
        const double sy = std::max(kMinExtentMm, maxY - minY);
        const double sz = std::max(kMinExtentMm, maxZ - minZ);
        const double cx = (minX + maxX) * 0.5;
        const double cy = (minY + maxY) * 0.5;
        const int p2d = addPoint2d(cx, cy);
        const int ax2d = add(QStringLiteral("IFCAXIS2PLACEMENT2D"), QStringLiteral("#%1,$").arg(p2d));
        const int rect = add(QStringLiteral("IFCRECTANGLEPROFILEDEF"),
                             QStringLiteral(".AREA.,$,#%1,%2,%3").arg(ax2d).arg(fmtNum(sx), fmtNum(sy)));
        const int ax3d = addAxis2Placement3d(0.0, 0.0, minZ, true, 0.0, 0.0, 1.0, true, 1.0, 0.0, 0.0);
        const int zDir = addDir3d(0.0, 0.0, 1.0);
        return add(QStringLiteral("IFCEXTRUDEDAREASOLID"),
                   QStringLiteral("#%1,#%2,#%3,%4").arg(rect).arg(ax3d).arg(zDir).arg(fmtNum(sz)));
    }

    int addCylinderShapeItem(double radiusMm, double depthMm,
                             double ox, double oy, double oz,
                             double zx, double zy, double zz)
    {
        const double r = std::max(1.0, radiusMm);
        const double d = std::max(kMinExtentMm, depthMm);
        const double zLen = std::sqrt(zx * zx + zy * zy + zz * zz);
        const double nzx = (zLen > 1e-9) ? (zx / zLen) : 0.0;
        const double nzy = (zLen > 1e-9) ? (zy / zLen) : 0.0;
        const double nzz = (zLen > 1e-9) ? (zz / zLen) : 1.0;
        // Choose orthogonal reference X axis
        double xx = 1.0, xy = 0.0, xz = 0.0;
        if (std::abs(nzx) > 0.9) {
            xx = 0.0; xy = 1.0; xz = 0.0;
        }
        const double dotXZ = xx * nzx + xy * nzy + xz * nzz;
        xx -= dotXZ * nzx; xy -= dotXZ * nzy; xz -= dotXZ * nzz;
        const double xLen = std::sqrt(xx * xx + xy * xy + xz * xz);
        if (xLen > 1e-9) { xx /= xLen; xy /= xLen; xz /= xLen; }
        else { xx = 1.0; xy = 0.0; xz = 0.0; }

        const int p2d = addPoint2d(0.0, 0.0);
        const int ax2d = add(QStringLiteral("IFCAXIS2PLACEMENT2D"), QStringLiteral("#%1,$").arg(p2d));
        const int circ = add(QStringLiteral("IFCCIRCLEPROFILEDEF"),
                             QStringLiteral(".AREA.,$,#%1,%2").arg(ax2d).arg(fmtNum(r)));
        const int ax3d = addAxis2Placement3d(ox, oy, oz, true, nzx, nzy, nzz, true, xx, xy, xz);
        const int zDir = addDir3d(0.0, 0.0, 1.0);
        return add(QStringLiteral("IFCEXTRUDEDAREASOLID"),
                   QStringLiteral("#%1,#%2,#%3,%4").arg(circ).arg(ax3d).arg(zDir).arg(fmtNum(d)));
    }

    int addTriangulatedMeshShapeItem(const QList<QPair<QPair<double, double>, double>> &vertsMm,
                                     const QList<std::array<int, 3>> &tris)
    {
        if (vertsMm.size() < 3 || tris.isEmpty()) {
            return 0;
        }
        QStringList coordTuples;
        coordTuples.reserve(vertsMm.size());
        for (const auto &v : vertsMm) {
            coordTuples.append(QStringLiteral("(%1,%2,%3)")
                                   .arg(fmtNum(v.first.first), fmtNum(v.first.second), fmtNum(v.second)));
        }
        QStringList triTuples;
        triTuples.reserve(tris.size());
        const int nVerts = vertsMm.size();
        for (const auto &t : tris) {
            if (t[0] < 0 || t[1] < 0 || t[2] < 0 ||
                t[0] >= nVerts || t[1] >= nVerts || t[2] >= nVerts) {
                continue;
            }
            triTuples.append(QStringLiteral("(%1,%2,%3)").arg(t[0] + 1).arg(t[1] + 1).arg(t[2] + 1));
        }
        if (triTuples.isEmpty()) {
            return 0;
        }
        const int ptListId = add(QStringLiteral("IFCCARTESIANPOINTLIST3D"),
                                 QStringLiteral("(%1)").arg(coordTuples.join(QLatin1Char(','))));
        return add(QStringLiteral("IFCTRIANGULATEDFACESET"),
                   QStringLiteral("#%1,$,.T.,(%2),$").arg(ptListId).arg(triTuples.join(QLatin1Char(','))));
    }

    int addBoolProp(const QString &name, bool val)
    {
        return add(QStringLiteral("IFCPROPERTYSINGLEVALUE"),
                   QStringLiteral("%1,$,IFCBOOLEAN(%2),$")
                       .arg(stepStr(name), val ? QStringLiteral(".T.") : QStringLiteral(".F.")));
    }

    int addLabelProp(const QString &name, const QString &val)
    {
        return add(QStringLiteral("IFCPROPERTYSINGLEVALUE"),
                   QStringLiteral("%1,$,IFCLABEL(%2),$").arg(stepStr(name), stepStr(val)));
    }

    int addRealProp(const QString &name, double val)
    {
        return add(QStringLiteral("IFCPROPERTYSINGLEVALUE"),
                   QStringLiteral("%1,$,IFCREAL(%2),$").arg(stepStr(name), fmtNum(val)));
    }

    void attachPropertySet(int ownerHistoryId, int elemId, const QString &psetName, const QList<int> &propIds, const QString &salt)
    {
        if (propIds.isEmpty() || elemId <= 0) {
            return;
        }
        const int psetId = add(QStringLiteral("IFCPROPERTYSET"),
                               QStringLiteral("%1,#%2,%3,$,%4")
                                   .arg(stepStr(nextGuid(QStringLiteral("pset_") + salt)))
                                   .arg(ownerHistoryId)
                                   .arg(stepStr(psetName), joinRefs(propIds)));
        add(QStringLiteral("IFCRELDEFINESBYPROPERTIES"),
            QStringLiteral("%1,#%2,$,$,(#%3),#%4")
                .arg(stepStr(nextGuid(QStringLiteral("reldef_") + salt)))
                .arg(ownerHistoryId)
                .arg(elemId)
                .arg(psetId));
    }

    /// Проектная единица длины - миллиметр, а количества выгружаются в метрах, поэтому единица
    /// указывается явно. IfcConversionBasedUnit не спутать с проектной IfcSIUnit при чтении.
    void setMetreUnit(int unitId) { m_metreUnitId = unitId; }

    int addQtyLengthM(const QString &name, double valM)
    {
        const QString unit = m_metreUnitId > 0 ? QStringLiteral("#%1").arg(m_metreUnitId) : QStringLiteral("$");
        return add(QStringLiteral("IFCQUANTITYLENGTH"),
                   QStringLiteral("%1,$,%2,%3,$").arg(stepStr(name), unit, fmtNum(std::max(0.0, valM), 6)));
    }

    int addQtyAreaM2(const QString &name, double valM2)
    {
        return add(QStringLiteral("IFCQUANTITYAREA"),
                   QStringLiteral("%1,$,$,%2,$").arg(stepStr(name), fmtNum(std::max(0.0, valM2), 6)));
    }

    int addQtyVolumeM3(const QString &name, double valM3)
    {
        return add(QStringLiteral("IFCQUANTITYVOLUME"),
                   QStringLiteral("%1,$,$,%2,$").arg(stepStr(name), fmtNum(std::max(0.0, valM3), 6)));
    }

    /// Материал и марка элемента. Пустые значения не выгружаются: выдумывать материал нельзя.
    void attachIdentity(int ownerHistoryId, int elemId, const QString &material, const QString &mark, const QString &salt)
    {
        QList<int> props;
        if (!material.trimmed().isEmpty()) {
            props.append(addLabelProp(QStringLiteral("Material"), material.trimmed()));
            m_materialUsers[material.trimmed()].append(elemId);
        }
        if (!mark.trimmed().isEmpty()) {
            props.append(addLabelProp(QStringLiteral("Mark"), mark.trimmed()));
        }
        attachPropertySet(ownerHistoryId, elemId, QStringLiteral("EngiCore_Identity"), props, QStringLiteral("ident_") + salt);
    }

    const QMap<QString, QList<int>> &materialUsers() const { return m_materialUsers; }

    /// Замкнутое тело из плоских граней (IfcFacetedBrep) - для IFC2X3, где нет тесселяции.
    int addFacetedBrepItem(const QList<QPair<QPair<double, double>, double>> &vertsMm,
                           const QList<QList<int>> &faces)
    {
        QList<int> pts;
        for (const auto &v : vertsMm) {
            pts.append(addPoint3d(v.first.first, v.first.second, v.second));
        }
        QList<int> faceIds;
        for (const QList<int> &f : faces) {
            QList<int> loop;
            for (int vi : f) loop.append(pts.at(vi));
            const int loopId = add(QStringLiteral("IFCPOLYLOOP"), joinRefs(loop));
            const int boundId = add(QStringLiteral("IFCFACEOUTERBOUND"), QStringLiteral("#%1,.T.").arg(loopId));
            faceIds.append(add(QStringLiteral("IFCFACE"), QStringLiteral("(#%1)").arg(boundId)));
        }
        const int shellId = add(QStringLiteral("IFCCLOSEDSHELL"), joinRefs(faceIds));
        return add(QStringLiteral("IFCFACETEDBREP"), QStringLiteral("#%1").arg(shellId));
    }

    void attachQuantities(int ownerHistoryId, int elemId, const QString &qtoName, const QList<int> &qtyIds, const QString &salt)
    {
        if (qtyIds.isEmpty() || elemId <= 0) {
            return;
        }
        const int qtoId = add(QStringLiteral("IFCELEMENTQUANTITY"),
                              QStringLiteral("%1,#%2,%3,$,$,%4")
                                  .arg(stepStr(nextGuid(QStringLiteral("qto_") + salt)))
                                  .arg(ownerHistoryId)
                                  .arg(stepStr(qtoName), joinRefs(qtyIds)));
        add(QStringLiteral("IFCRELDEFINESBYPROPERTIES"),
            QStringLiteral("%1,#%2,$,$,(#%3),#%4")
                .arg(stepStr(nextGuid(QStringLiteral("relqto_") + salt)))
                .arg(ownerHistoryId)
                .arg(elemId)
                .arg(qtoId));
    }

    int entityCount() const { return m_lines.size(); }
    const QStringList &lines() const { return m_lines; }

private:
    QString m_seedPrefix;
    int m_nextId = 1;
    int m_guidSeq = 0;
    int m_metreUnitId = 0;
    QStringList m_lines;
    QSet<QString> m_usedGuids;
    QMap<QString, QList<int>> m_materialUsers;
};

/// Площадь объединения прямоугольников: пересекающиеся проёмы не вычитаются дважды.
double rectUnionArea(const QList<AiRectMm> &rects)
{
    QList<double> xs;
    for (const AiRectMm &r : rects) {
        xs << r.minX << r.maxX;
    }
    std::sort(xs.begin(), xs.end());
    double area = 0.0;
    for (int i = 0; i + 1 < xs.size(); ++i) {
        const double x0 = xs.at(i);
        const double x1 = xs.at(i + 1);
        if (x1 - x0 <= kEps) continue;
        QList<QPair<double, double>> spans;
        for (const AiRectMm &r : rects) {
            if (r.minX <= x0 + kEps && r.maxX >= x1 - kEps && r.maxY > r.minY) {
                spans.append({r.minY, r.maxY});
            }
        }
        std::sort(spans.begin(), spans.end());
        double covered = 0.0;
        double upTo = -std::numeric_limits<double>::infinity();
        for (const auto &sp : spans) {
            covered += std::max(0.0, sp.second - std::max(sp.first, upTo));
            upTo = std::max(upTo, sp.second);
        }
        area += (x1 - x0) * covered;
    }
    return area;
}

struct FootPrintBoxMm
{
    bool valid = false;
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;

    void include(double x, double y)
    {
        if (!valid) {
            minX = maxX = x;
            minY = maxY = y;
            valid = true;
        } else {
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
        }
    }

    void includeRect(const AiRectMm &r)
    {
        if (!r.isValid()) return;
        include(r.minX, r.minY);
        include(r.maxX, r.maxY);
    }
};

bool isExteriorWallHeuristic(const AiWallType *wt, const AiResolvedWall &rw, const FootPrintBoxMm &globalFp)
{
    if (wt && wt->layer.contains(QStringLiteral("Наруж"), Qt::CaseInsensitive)) {
        return true;
    }
    if (rw.thicknessMm >= 280.0) {
        return true;
    }
    if (globalFp.valid) {
        const double tol = std::max(150.0, rw.thicknessMm);
        const bool onXEdge = (std::abs(rw.startMm.xMm - globalFp.minX) <= tol && std::abs(rw.endMm.xMm - globalFp.minX) <= tol) ||
                             (std::abs(rw.startMm.xMm - globalFp.maxX) <= tol && std::abs(rw.endMm.xMm - globalFp.maxX) <= tol);
        const bool onYEdge = (std::abs(rw.startMm.yMm - globalFp.minY) <= tol && std::abs(rw.endMm.yMm - globalFp.minY) <= tol) ||
                             (std::abs(rw.startMm.yMm - globalFp.maxY) <= tol && std::abs(rw.endMm.yMm - globalFp.maxY) <= tol);
        if (onXEdge || onYEdge) {
            return true;
        }
    }
    return false;
}

} // namespace

QJsonObject AiIfcBuildResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error"), error},
        {QStringLiteral("output_path"), QDir::toNativeSeparators(outputPath)},
        {QStringLiteral("schema"), schema},
        {QStringLiteral("ir_sha256"), irSha256},
        {QStringLiteral("ifc_sha256"), ifcSha256},
        {QStringLiteral("step_entity_count"), stepEntityCount},
        {QStringLiteral("storey_count"), storeyCount},
        {QStringLiteral("wall_count"), wallCount},
        {QStringLiteral("slab_count"), slabCount},
        {QStringLiteral("opening_void_count"), openingVoidCount},
        {QStringLiteral("window_count"), windowCount},
        {QStringLiteral("door_count"), doorCount},
        {QStringLiteral("stair_count"), stairCount},
        {QStringLiteral("roof_count"), roofCount},
        {QStringLiteral("space_count"), spaceCount},
        {QStringLiteral("mep_count"), mepCount},
        {QStringLiteral("proxy_count"), proxyCount},
        {QStringLiteral("total_element_count"), totalElementCount},
        {QStringLiteral("system_count"), systemCount},
        {QStringLiteral("flow_segment_count"), flowSegmentCount},
        {QStringLiteral("flow_terminal_count"), flowTerminalCount},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)}
    };
}

QString AiIfcBuilder::encodeStepString(const QString &text)
{
    if (text.isEmpty()) {
        return {};
    }
    QString out;
    out.reserve(text.size() * 2);
    const int n = text.size();
    int i = 0;
    while (i < n) {
        const QChar ch = text.at(i);
        const ushort u = ch.unicode();
        if (u == '\'') {
            out.append(QStringLiteral("''"));
            ++i;
        } else if (u == '\\') {
            out.append(QStringLiteral("\\\\"));
            ++i;
        } else if (u >= 32 && u <= 126) {
            out.append(ch);
            ++i;
        } else {
            out.append(QStringLiteral("\\X2\\"));
            while (i < n) {
                const ushort cu = text.at(i).unicode();
                if (cu >= 32 && cu <= 126) {
                    break;
                }
                out.append(QStringLiteral("%1").arg(cu, 4, 16, QLatin1Char('0')).toUpper());
                ++i;
            }
            out.append(QStringLiteral("\\X0\\"));
        }
    }
    return out;
}

QString AiIfcBuilder::deterministicGlobalId(const QString &seed)
{
    static const char kB64[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_$";
    const QByteArray digest = QCryptographicHash::hash(seed.toUtf8(), QCryptographicHash::Sha256);
    const unsigned char *b = reinterpret_cast<const unsigned char *>(digest.constData());

    QString gid(22, QLatin1Char('0'));
    const unsigned int top2 = static_cast<unsigned int>(b[0]) & 0x03U;
    gid[0] = QLatin1Char(kB64[top2]);
    int bitPos = 2;
    for (int grp = 1; grp < 22; ++grp) {
        unsigned int chunk = 0;
        for (int k = 0; k < 6; ++k) {
            const int byteIdx = (bitPos >> 3) & 15;
            const int bitInByte = 7 - (bitPos & 7);
            const unsigned int bit = (b[byteIdx] >> bitInByte) & 1U;
            chunk = (chunk << 1) | bit;
            ++bitPos;
        }
        gid[grp] = QLatin1Char(kB64[chunk & 63U]);
    }
    return gid;
}

bool AiIfcBuilder::buildFromBuildingIr(const AiBuildingIr &ir,
                                       const AiIfcBuildOptions &opts,
                                       AiIfcBuildResult &out)
{
    out = AiIfcBuildResult{};

    const QString outPath = opts.outputPath.trimmed();
    if (outPath.isEmpty()) {
        out.error = QStringLiteral("Не указан путь output_path для экспорта IFC-модели.");
        return false;
    }

    const QString schemaUp = opts.schema.trimmed().isEmpty()
        ? QStringLiteral("IFC4")
        : opts.schema.trimmed().toUpper();
    if (schemaUp != QLatin1String("IFC4") && schemaUp != QLatin1String("IFC2X3")) {
        out.error = QStringLiteral("Неподдерживаемая схема IFC «%1» (допустимы IFC4 и IFC2X3).").arg(opts.schema);
        return false;
    }

    if (opts.failOnValidationErrors) {
        const AiIrValidationReport val = ir.validate();
        if (!val.ok) {
            QStringList errs;
            for (int i = 0; i < std::min<int>(val.errors.size(), 4); ++i) {
                errs.append(val.errors.at(i).message);
            }
            out.error = QStringLiteral("Модель project_twin.json содержит ошибки валидации (%1): %2")
                            .arg(val.errors.size())
                            .arg(errs.join(QStringLiteral("; ")));
            return false;
        }
    }

    QList<AiBuildingLevel> levels = ir.levels;
    if (levels.isEmpty()) {
        if (ir.nodes.isEmpty()) {
            out.error = QStringLiteral("В цифровой модели отсутствуют этажи (levels) и элементы для экспорта в IFC.");
            return false;
        }
        AiBuildingLevel defLv;
        defLv.id = QStringLiteral("L1");
        defLv.name = QStringLiteral("Уровень 1");
        defLv.elevationMm = 0.0;
        defLv.slabThicknessMm = 200.0;
        defLv.clearHeightMm = 3000.0;
        levels.append(defLv);
    }
    std::sort(levels.begin(), levels.end(), [](const AiBuildingLevel &a, const AiBuildingLevel &b) {
        return a.elevationMm < b.elevationMm;
    });

    const QString irSha = ir.computeModelSha256();
    out.irSha256 = irSha;
    out.schema = schemaUp;
    out.outputPath = QDir::cleanPath(QFileInfo(outPath).absoluteFilePath());

    StepWriter sw(irSha + QLatin1Char('|') + schemaUp);

    // 1. Person / Organization / Application / OwnerHistory
    const QString author = opts.author.trimmed().isEmpty() ? QStringLiteral("AiCore") : opts.author.trimmed();
    const QString org = opts.organization.trimmed().isEmpty() ? QStringLiteral("EngiCore") : opts.organization.trimmed();
    const int personId = sw.add(QStringLiteral("IFCPERSON"), QStringLiteral("$,%1,$,$,$,$,$,$").arg(stepStr(author)));
    const int orgId = sw.add(QStringLiteral("IFCORGANIZATION"), QStringLiteral("$,%1,$,$,$").arg(stepStr(org)));
    const int pOrgId = sw.add(QStringLiteral("IFCPERSONANDORGANIZATION"), QStringLiteral("#%1,#%2,$").arg(personId).arg(orgId));
    const int appId = sw.add(QStringLiteral("IFCAPPLICATION"),
                             QStringLiteral("#%1,'1.0','AiCore IfcBuilder','AiCore'").arg(orgId));
    const int ownerHistId = sw.add(QStringLiteral("IFCOWNERHISTORY"),
                                   QStringLiteral("#%1,#%2,$,.NOCHANGE.,$,$,$,1767225600").arg(pOrgId).arg(appId));

    // 2. Units (SI millimetres, m2, m3, radians) + 3D Geometric Context
    const int lenUnitId = sw.add(QStringLiteral("IFCSIUNIT"), QStringLiteral("*,.LENGTHUNIT.,.MILLI.,.METRE."));
    const int areaUnitId = sw.add(QStringLiteral("IFCSIUNIT"), QStringLiteral("*,.AREAUNIT.,$,.SQUARE_METRE."));
    const int volUnitId = sw.add(QStringLiteral("IFCSIUNIT"), QStringLiteral("*,.VOLUMEUNIT.,$,.CUBIC_METRE."));
    const int angUnitId = sw.add(QStringLiteral("IFCSIUNIT"), QStringLiteral("*,.PLANEANGLEUNIT.,$,.RADIAN."));
    const int unitAssignId = sw.add(QStringLiteral("IFCUNITASSIGNMENT"),
                                    QStringLiteral("(#%1,#%2,#%3,#%4)").arg(lenUnitId).arg(areaUnitId).arg(volUnitId).arg(angUnitId));

    const int lenDimsId = sw.add(QStringLiteral("IFCDIMENSIONALEXPONENTS"), QStringLiteral("1,0,0,0,0,0,0"));
    const int metreMeasureId = sw.add(QStringLiteral("IFCMEASUREWITHUNIT"),
                                      QStringLiteral("IFCLENGTHMEASURE(1000.),#%1").arg(lenUnitId));
    sw.setMetreUnit(sw.add(QStringLiteral("IFCCONVERSIONBASEDUNIT"),
                           QStringLiteral("#%1,.LENGTHUNIT.,'metre',#%2").arg(lenDimsId).arg(metreMeasureId)));

    const int worldAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
    const int geomCtxId = sw.add(QStringLiteral("IFCGEOMETRICREPRESENTATIONCONTEXT"),
                                 QStringLiteral("$,'Model',3,1.E-05,#%1,$").arg(worldAxId));
    const int bodySubCtxId = sw.add(QStringLiteral("IFCGEOMETRICREPRESENTATIONSUBCONTEXT"),
                                    QStringLiteral("'Body','Model',*,*,*,*,#%1,$,.MODEL_VIEW.,$").arg(geomCtxId));

    // 3. Spatial hierarchy: IfcProject -> IfcSite -> IfcBuilding -> IfcBuildingStorey
    QString projTitle = ir.project.name.trimmed();
    if (!ir.project.code.trimmed().isEmpty() &&
        !projTitle.contains(ir.project.code.trimmed(), Qt::CaseInsensitive)) {
        projTitle = projTitle.isEmpty()
            ? ir.project.code.trimmed()
            : QStringLiteral("%1 %2").arg(ir.project.code.trimmed(), projTitle);
    }
    if (projTitle.isEmpty()) {
        projTitle = QStringLiteral("AiCore Project");
    }
    const QString bldgTitle = ir.project.name.trimmed().isEmpty()
        ? (ir.project.code.trimmed().isEmpty() ? QStringLiteral("Building") : ir.project.code.trimmed())
        : ir.project.name.trimmed();

    const int projectId = sw.add(QStringLiteral("IFCPROJECT"),
                                 QStringLiteral("%1,#%2,%3,$,$,$,$,(#%4),#%5")
                                     .arg(stepStr(sw.nextGuid(QStringLiteral("project"))))
                                     .arg(ownerHistId)
                                     .arg(stepStr(projTitle))
                                     .arg(geomCtxId)
                                     .arg(unitAssignId));

    const int sitePlaceId = sw.addLocalPlacement(0, sw.addAxis2Placement3d(0.0, 0.0, 0.0));
    const int siteId = sw.add(QStringLiteral("IFCSITE"),
                              QStringLiteral("%1,#%2,'Site',$,$,#%3,$,$,.ELEMENT.,$,$,$,$,$")
                                  .arg(stepStr(sw.nextGuid(QStringLiteral("site"))))
                                  .arg(ownerHistId)
                                  .arg(sitePlaceId));

    const int bldgPlaceId = sw.addLocalPlacement(sitePlaceId, sw.addAxis2Placement3d(0.0, 0.0, 0.0));
    const int bldgId = sw.add(QStringLiteral("IFCBUILDING"),
                              QStringLiteral("%1,#%2,%3,$,$,#%4,$,$,.ELEMENT.,$,$,$")
                                  .arg(stepStr(sw.nextGuid(QStringLiteral("building"))))
                                  .arg(ownerHistId)
                                  .arg(stepStr(bldgTitle))
                                  .arg(bldgPlaceId));

    struct LevelCtx
    {
        AiBuildingLevel level;
        int storeyId = 0;
        int placementId = 0;
        double topZMm = 3000.0;
        double wallHeightMm = 2800.0;
        bool hasWalls = false;
        QList<int> containedElemIds;
        QList<int> spaceIds;
        FootPrintBoxMm footprint;
    };
    QList<LevelCtx> levelCtxs;
    QHash<QString, int> levelKeyToIdx;
    for (int i = 0; i < levels.size(); ++i) {
        const AiBuildingLevel &lv = levels.at(i);
        const double clearH = std::max(2400.0, lv.clearHeightMm > 100.0 ? lv.clearHeightMm : 3000.0);
        double topZ = lv.elevationMm + clearH;
        double wallH = clearH;
        if (i + 1 < levels.size()) {
            const AiBuildingLevel &nextLv = levels.at(i + 1);
            if (nextLv.elevationMm > lv.elevationMm + 200.0) {
                topZ = nextLv.elevationMm;
                const double nextSlab = nextLv.slabThicknessMm > 10.0 ? nextLv.slabThicknessMm : 200.0;
                wallH = std::max(1800.0, nextLv.elevationMm - nextSlab - lv.elevationMm);
            }
        }

        const int stAxId = sw.addAxis2Placement3d(0.0, 0.0, lv.elevationMm);
        const int stPlaceId = sw.addLocalPlacement(bldgPlaceId, stAxId);
        const QString stName = lv.name.trimmed().isEmpty() ? lv.id : lv.name.trimmed();
        const int stId = sw.add(QStringLiteral("IFCBUILDINGSTOREY"),
                                QStringLiteral("%1,#%2,%3,$,$,#%4,$,%5,.ELEMENT.,%6")
                                    .arg(stepStr(sw.nextGuid(QStringLiteral("storey_") + lv.id)))
                                    .arg(ownerHistId)
                                    .arg(stepStr(stName))
                                    .arg(stPlaceId)
                                    .arg(stepStr(stName))
                                    .arg(fmtNum(lv.elevationMm)));

        LevelCtx ctx;
        ctx.level = lv;
        ctx.storeyId = stId;
        ctx.placementId = stPlaceId;
        ctx.topZMm = topZ;
        ctx.wallHeightMm = wallH;
        levelCtxs.append(ctx);
        levelKeyToIdx.insert(normKey(lv.id), i);
        levelKeyToIdx.insert(normKey(stName), i);
    }

    QList<int> storeyIds;
    storeyIds.reserve(levelCtxs.size());
    for (const LevelCtx &lc : levelCtxs) {
        storeyIds.append(lc.storeyId);
    }
    sw.add(QStringLiteral("IFCRELAGGREGATES"),
           QStringLiteral("%1,#%2,$,$,#%3,(#%4)")
               .arg(stepStr(sw.nextGuid(QStringLiteral("agg_proj_site"))))
               .arg(ownerHistId).arg(projectId).arg(siteId));
    sw.add(QStringLiteral("IFCRELAGGREGATES"),
           QStringLiteral("%1,#%2,$,$,#%3,(#%4)")
               .arg(stepStr(sw.nextGuid(QStringLiteral("agg_site_bldg"))))
               .arg(ownerHistId).arg(siteId).arg(bldgId));
    sw.add(QStringLiteral("IFCRELAGGREGATES"),
           QStringLiteral("%1,#%2,$,$,#%3,%4")
               .arg(stepStr(sw.nextGuid(QStringLiteral("agg_bldg_storeys"))))
               .arg(ownerHistId).arg(bldgId).arg(joinRefs(storeyIds)));

    // 4. Resolve walls and global footprint
    FootPrintBoxMm globalFootprint;
    for (const AiGridAxis &ax : ir.grid.x) {
        for (const AiGridAxis &ay : ir.grid.y) {
            globalFootprint.include(ax.coordMm, ay.coordMm);
        }
    }

    struct BuiltWallInfo
    {
        AiBuildingWall raw;
        AiResolvedWall resolved;
        int levelIdx = 0;
        int wallStepId = 0;
        int placementId = 0;
        double heightMm = 2800.0;
        QList<AiRectMm> cuts; // фактически вырезанные проёмы в плоскости стены
    };
    QList<BuiltWallInfo> builtWalls;
    QHash<QString, int> wallKeyToBuiltIdx;
    QList<int> allClassifiedIds;

    // 5. Walls
    for (const AiBuildingWall &w : ir.walls) {
        AiResolvedWall rw;
        QString wErr;
        if (!ir.resolveWall(w, rw, &wErr)) {
            out.error = wErr.isEmpty()
                ? QStringLiteral("Ошибка геометрической привязки стены '%1'.").arg(w.id)
                : wErr;
            return false;
        }
        if (rw.lengthMm <= kEps) {
            continue;
        }

        const int lvlIdx = levelKeyToIdx.value(normKey(rw.level), 0);
        LevelCtx &lvl = levelCtxs[lvlIdx];
        lvl.hasWalls = true;

        double wallHeightMm = lvl.wallHeightMm;
        if (!w.heightToLevel.trimmed().isEmpty()) {
            const int hiIdx = levelKeyToIdx.value(normKey(w.heightToLevel), -1);
            if (hiIdx >= 0 && levelCtxs.at(hiIdx).level.elevationMm > lvl.level.elevationMm + 100.0) {
                const double nextSlab = levelCtxs.at(hiIdx).level.slabThicknessMm > 10.0
                    ? levelCtxs.at(hiIdx).level.slabThicknessMm
                    : 200.0;
                wallHeightMm = std::max(1800.0, levelCtxs.at(hiIdx).level.elevationMm - nextSlab - lvl.level.elevationMm);
            }
        }

        const double ux = (rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm;
        const double uy = (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm;
        const double thickMm = std::max(50.0, rw.thicknessMm);
        const double halfT = thickMm * 0.5;
        const double nx = -uy * halfT;
        const double ny = ux * halfT;
        lvl.footprint.include(rw.startMm.xMm + nx, rw.startMm.yMm + ny);
        lvl.footprint.include(rw.startMm.xMm - nx, rw.startMm.yMm - ny);
        lvl.footprint.include(rw.endMm.xMm + nx, rw.endMm.yMm + ny);
        lvl.footprint.include(rw.endMm.xMm - nx, rw.endMm.yMm - ny);
        globalFootprint.include(rw.startMm.xMm, rw.startMm.yMm);
        globalFootprint.include(rw.endMm.xMm, rw.endMm.yMm);

        const int wAxId = sw.addAxis2Placement3d(rw.startMm.xMm, rw.startMm.yMm, 0.0,
                                                 true, 0.0, 0.0, 1.0,
                                                 true, ux, uy, 0.0);
        const int wPlaceId = sw.addLocalPlacement(lvl.placementId, wAxId);
        const int wShapeId = sw.addBoxProductShape(bodySubCtxId, 0.0, -halfT, 0.0, rw.lengthMm, halfT, wallHeightMm);

        const AiWallType *wt = ir.findWallType(rw.type);
        const QString wtDesc = (wt && !wt->material.trimmed().isEmpty())
            ? wt->material.trimmed()
            : (rw.type.trimmed().isEmpty() ? QStringLiteral("Wall") : rw.type.trimmed());
        const QString wName = QStringLiteral("Стена %1").arg(rw.id);

        const int wStepId = sw.add(QStringLiteral("IFCWALL"),
                                   QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,%7")
                                       .arg(stepStr(sw.nextGuid(QStringLiteral("wall_") + rw.id)))
                                       .arg(ownerHistId)
                                       .arg(stepStr(wName), stepStr(wtDesc))
                                       .arg(wPlaceId)
                                       .arg(wShapeId)
                                       .arg(stepStr(rw.id)));

        const bool isExt = isExteriorWallHeuristic(wt, rw, globalFootprint);
        const QString fireRating = rw.loadBearing ? QStringLiteral("REI 90") : (isExt ? QStringLiteral("REI 60") : QStringLiteral("EI 45"));
        const QList<int> wProps = {
            sw.addLabelProp(QStringLiteral("Reference"), wtDesc),
            sw.addBoolProp(QStringLiteral("LoadBearing"), rw.loadBearing),
            sw.addBoolProp(QStringLiteral("IsExternal"), isExt),
            sw.addLabelProp(QStringLiteral("FireRating"), fireRating)
        };
        sw.attachPropertySet(ownerHistId, wStepId, QStringLiteral("Pset_WallCommon"), wProps, QStringLiteral("wall_") + rw.id);

        sw.attachIdentity(ownerHistId, wStepId, wt ? wt->material : QString(), rw.id, QStringLiteral("wall_") + rw.id);

        lvl.containedElemIds.append(wStepId);
        allClassifiedIds.append(wStepId);
        out.wallCount++;

        BuiltWallInfo bwi;
        bwi.raw = w;
        bwi.resolved = rw;
        bwi.levelIdx = lvlIdx;
        bwi.wallStepId = wStepId;
        bwi.placementId = wPlaceId;
        bwi.heightMm = wallHeightMm;
        wallKeyToBuiltIdx.insert(normKey(rw.id), builtWalls.size());
        builtWalls.append(bwi);
    }

    // 6. Openings -> IFCOPENINGELEMENT (void) + IFCWINDOW / IFCDOOR (fill + contained)
    if (opts.includeOpenings) {
        for (const AiBuildingOpening &op : ir.openings) {
            const int bwIdx = wallKeyToBuiltIdx.value(normKey(op.hostWallId), -1);
            if (bwIdx < 0) {
                continue;
            }
            BuiltWallInfo &bw = builtWalls[bwIdx];
            LevelCtx &lvl = levelCtxs[bw.levelIdx];
            const double halfT = std::max(50.0, bw.resolved.thicknessMm) * 0.5;
            const double opW = std::max(150.0, op.widthMm);
            const double opSill = std::max(0.0, op.sillMm);
            const double opH = std::min(std::max(300.0, op.heightMm), std::max(400.0, bw.heightMm - opSill));
            const double opX0 = std::max(0.0, op.offsetMm);
            const double opX1 = std::min(bw.resolved.lengthMm, opX0 + opW);
            if (opX1 - opX0 < 120.0) {
                continue;
            }

            // Opening void (local to host wall)
            const int ovAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
            const int ovPlaceId = sw.addLocalPlacement(bw.placementId, ovAxId);
            const int ovShapeId = sw.addBoxProductShape(bodySubCtxId, opX0, -halfT - 10.0, opSill, opX1, halfT + 10.0, opSill + opH);
            const QString ovTag = op.mark.trimmed().isEmpty() ? op.id : op.mark.trimmed();
            const int ovStepId = sw.add(QStringLiteral("IFCOPENINGELEMENT"),
                                        QStringLiteral("%1,#%2,%3,$,$,#%4,#%5,%6")
                                            .arg(stepStr(sw.nextGuid(QStringLiteral("open_") + op.id)))
                                            .arg(ownerHistId)
                                            .arg(stepStr(QStringLiteral("Проём %1").arg(ovTag)))
                                            .arg(ovPlaceId)
                                            .arg(ovShapeId)
                                            .arg(stepStr(op.id)));
            sw.add(QStringLiteral("IFCRELVOIDSELEMENT"),
                   QStringLiteral("%1,#%2,$,$,#%3,#%4")
                       .arg(stepStr(sw.nextGuid(QStringLiteral("relvoid_") + op.id)))
                       .arg(ownerHistId)
                       .arg(bw.wallStepId)
                       .arg(ovStepId));
            out.openingVoidCount++;

            bw.cuts.append(AiRectMm{opX0, opSill, opX1, std::min(opSill + opH, bw.heightMm)});

            // Filling Window or Door
            const bool isWindow = (op.kind.trimmed().compare(QLatin1String("window"), Qt::CaseInsensitive) == 0);
            const QString clsName = isWindow ? QStringLiteral("IFCWINDOW") : QStringLiteral("IFCDOOR");
            const double fillHalfT = std::min(halfT, isWindow ? 45.0 : 50.0);
            const int fillAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
            const int fillPlaceId = sw.addLocalPlacement(bw.placementId, fillAxId);
            const int fillShapeId = sw.addBoxProductShape(bodySubCtxId, opX0, -fillHalfT, opSill, opX1, fillHalfT, opSill + opH);
            const QString elemDispName = isWindow
                ? QStringLiteral("Окно %1").arg(ovTag)
                : QStringLiteral("Дверь %1").arg(ovTag);
            const QString objType = QStringLiteral("%1 %2x%3").arg(ovTag).arg(qRound(opX1 - opX0)).arg(qRound(opH));

            const int fillStepId = sw.add(clsName,
                                          QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,%7,%8,%9")
                                              .arg(stepStr(sw.nextGuid(QStringLiteral("fill_") + op.id)))
                                              .arg(ownerHistId)
                                              .arg(stepStr(elemDispName), stepStr(objType))
                                              .arg(fillPlaceId)
                                              .arg(fillShapeId)
                                              .arg(stepStr(ovTag), fmtNum(opH), fmtNum(opX1 - opX0)));
            sw.add(QStringLiteral("IFCRELFILLSELEMENT"),
                   QStringLiteral("%1,#%2,$,$,#%3,#%4")
                       .arg(stepStr(sw.nextGuid(QStringLiteral("relfill_") + op.id)))
                       .arg(ownerHistId)
                       .arg(ovStepId)
                       .arg(fillStepId));

            const QString psetName = isWindow ? QStringLiteral("Pset_WindowCommon") : QStringLiteral("Pset_DoorCommon");
            const bool fillExt = isExteriorWallHeuristic(ir.findWallType(bw.resolved.type), bw.resolved, globalFootprint);
            sw.attachPropertySet(ownerHistId, fillStepId, psetName,
                                 {sw.addLabelProp(QStringLiteral("Reference"), ovTag),
                                  sw.addBoolProp(QStringLiteral("IsExternal"), fillExt),
                                  sw.addLabelProp(QStringLiteral("FireRating"), isWindow ? QStringLiteral("E 30") : QStringLiteral("EI 30"))},
                                 QStringLiteral("fill_") + op.id);
            sw.attachIdentity(ownerHistId, fillStepId, QString(), ovTag, QStringLiteral("fill_") + op.id);
            const double areaM2 = ((opX1 - opX0) * 0.001) * (opH * 0.001);
            sw.attachQuantities(ownerHistId, fillStepId, QStringLiteral("BaseQuantities"),
                                {sw.addQtyAreaM2(QStringLiteral("Area"), areaM2),
                                 sw.addQtyVolumeM3(QStringLiteral("NetVolume"), areaM2 * (fillHalfT * 0.002))},
                                QStringLiteral("fill_") + op.id);

            lvl.containedElemIds.append(fillStepId);
            allClassifiedIds.append(fillStepId);
            if (isWindow) out.windowCount++;
            else out.doorCount++;
        }
    }

    // 6b. Количества стен считаются после проёмов: Net - это Gross минус то, что действительно вырезано.
    for (const BuiltWallInfo &bw : builtWalls) {
        const double lenM = bw.resolved.lengthMm * 0.001;
        const double hM = bw.heightMm * 0.001;
        const double thM = std::max(50.0, bw.resolved.thicknessMm) * 0.001;
        const double grossM2 = lenM * hM;
        const double netM2 = std::max(0.0, grossM2 - rectUnionArea(bw.cuts) * 1e-6);
        sw.attachQuantities(ownerHistId, bw.wallStepId, QStringLiteral("Qto_WallBaseQuantities"),
                            {sw.addQtyLengthM(QStringLiteral("Length"), lenM),
                             sw.addQtyLengthM(QStringLiteral("Height"), hM),
                             sw.addQtyLengthM(QStringLiteral("Width"), thM),
                             sw.addQtyAreaM2(QStringLiteral("GrossFootprintArea"), lenM * thM),
                             sw.addQtyAreaM2(QStringLiteral("GrossSideArea"), grossM2),
                             sw.addQtyAreaM2(QStringLiteral("NetSideArea"), netM2),
                             sw.addQtyVolumeM3(QStringLiteral("GrossVolume"), grossM2 * thM),
                             sw.addQtyVolumeM3(QStringLiteral("NetVolume"), netM2 * thM)},
                            QStringLiteral("wall_") + bw.resolved.id);
    }

    // 7. Rooms (IfcSpace) aggregated under each storey
    if (opts.includeSpaces) {
        for (const AiBuildingRoom &rm : ir.rooms) {
            AiRectMm rBox;
            if (!ir.resolveRoomBounds(rm, rBox, nullptr) || !rBox.isValid()) {
                continue;
            }
            const int lvlIdx = levelKeyToIdx.value(normKey(rm.level), 0);
            LevelCtx &lvl = levelCtxs[lvlIdx];
            lvl.footprint.includeRect(rBox);
            globalFootprint.includeRect(rBox);

            const double clearH = lvl.level.clearHeightMm > 200.0 ? lvl.level.clearHeightMm : lvl.wallHeightMm;
            const int spAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
            const int spPlaceId = sw.addLocalPlacement(lvl.placementId, spAxId);
            const int spShapeId = sw.addBoxProductShape(bodySubCtxId, rBox.minX, rBox.minY, 0.0, rBox.maxX, rBox.maxY, clearH);
            const QString rmNum = rm.number.trimmed().isEmpty() ? rm.id : rm.number.trimmed();
            const QString rmLongName = rm.name.trimmed().isEmpty() ? rmNum : rm.name.trimmed();

            const int spId = sw.add(QStringLiteral("IFCSPACE"),
                                    QStringLiteral("%1,#%2,%3,$,$,#%4,#%5,%6,.ELEMENT.,.INTERNAL.,$")
                                        .arg(stepStr(sw.nextGuid(QStringLiteral("space_") + rm.id)))
                                        .arg(ownerHistId)
                                        .arg(stepStr(rmNum))
                                        .arg(spPlaceId)
                                        .arg(spShapeId)
                                        .arg(stepStr(rmLongName)));

            const double areaM2 = (rm.areaM2 > 0.01) ? rm.areaM2 : rBox.areaM2();
            const double volM3 = areaM2 * (clearH * 0.001);
            sw.attachQuantities(ownerHistId, spId, QStringLiteral("BaseQuantities"),
                                {sw.addQtyAreaM2(QStringLiteral("NetFloorArea"), areaM2),
                                 sw.addQtyVolumeM3(QStringLiteral("NetVolume"), volM3)},
                                QStringLiteral("space_") + rm.id);
            sw.attachPropertySet(ownerHistId, spId, QStringLiteral("Pset_SpaceCommon"),
                                 {sw.addLabelProp(QStringLiteral("Reference"), rmNum),
                                  sw.addBoolProp(QStringLiteral("IsExternal"), false)},
                                 QStringLiteral("space_") + rm.id);

            lvl.spaceIds.append(spId);
            out.spaceCount++;
        }
    }

    // 8. Stairs / Shafts
    for (const AiBuildingShaft &sh : ir.shafts) {
        AiRectMm shBox;
        if (!ir.resolveShaftBounds(sh, shBox, nullptr) || !shBox.isValid()) {
            continue;
        }
        globalFootprint.includeRect(shBox);
        const QStringList shLevels = sh.levels.isEmpty() ? QStringList{levelCtxs.first().level.id} : sh.levels;
        const bool isStair = (sh.kind.trimmed().compare(QLatin1String("stair"), Qt::CaseInsensitive) == 0);

        for (int li = 0; li < shLevels.size(); ++li) {
            const int lvlIdx = levelKeyToIdx.value(normKey(shLevels.at(li)), -1);
            if (lvlIdx < 0) continue;
            // For a multi-storey stair shaft, only stop below upper floor unless single storey
            if (isStair && shLevels.size() >= 2 && li == shLevels.size() - 1) {
                continue;
            }
            LevelCtx &lvl = levelCtxs[lvlIdx];
            lvl.footprint.includeRect(shBox);
            const double flightH = lvl.wallHeightMm;
            const QString salt = QStringLiteral("%1_%2").arg(sh.id, lvl.level.id);

            const int shAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
            const int shPlaceId = sw.addLocalPlacement(lvl.placementId, shAxId);
            const int shShapeId = sw.addBoxProductShape(bodySubCtxId, shBox.minX, shBox.minY, 0.0, shBox.maxX, shBox.maxY, flightH);

            if (isStair) {
                const int stElemId = sw.add(QStringLiteral("IFCSTAIR"),
                                            QStringLiteral("%1,#%2,%3,$,'Stair',#%4,#%5,%6,.STRAIGHT_RUN_STAIR.")
                                                .arg(stepStr(sw.nextGuid(QStringLiteral("stair_") + salt)))
                                                .arg(ownerHistId)
                                                .arg(stepStr(QStringLiteral("Лестница %1").arg(sh.id)))
                                                .arg(shPlaceId)
                                                .arg(shShapeId)
                                                .arg(stepStr(sh.id)));
                sw.attachPropertySet(ownerHistId, stElemId, QStringLiteral("Pset_StairCommon"),
                                     {sw.addLabelProp(QStringLiteral("Reference"), sh.id),
                                      sw.addBoolProp(QStringLiteral("LoadBearing"), true),
                                      sw.addBoolProp(QStringLiteral("IsExternal"), false),
                                      sw.addLabelProp(QStringLiteral("FireRating"), QStringLiteral("R 60"))},
                                     QStringLiteral("stair_") + salt);
                sw.attachQuantities(ownerHistId, stElemId, QStringLiteral("BaseQuantities"),
                                    {sw.addQtyAreaM2(QStringLiteral("NetArea"), shBox.areaM2()),
                                     sw.addQtyVolumeM3(QStringLiteral("NetVolume"), shBox.areaM2() * (flightH * 0.001) * 0.4)},
                                    QStringLiteral("stair_") + salt);
                lvl.containedElemIds.append(stElemId);
                allClassifiedIds.append(stElemId);
                out.stairCount++;
            } else {
                const int flowId = sw.add(QStringLiteral("IFCFLOWSEGMENT"),
                                          QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,%7")
                                              .arg(stepStr(sw.nextGuid(QStringLiteral("shaft_") + salt)))
                                              .arg(ownerHistId)
                                              .arg(stepStr(QStringLiteral("Шахта %1").arg(sh.id)),
                                                   stepStr(sh.kind.isEmpty() ? QStringLiteral("Shaft") : sh.kind))
                                              .arg(shPlaceId)
                                              .arg(shShapeId)
                                              .arg(stepStr(sh.id)));
                sw.attachPropertySet(ownerHistId, flowId, QStringLiteral("Pset_FlowSegmentCommon"),
                                     {sw.addLabelProp(QStringLiteral("Reference"), sh.kind.isEmpty() ? sh.id : sh.kind),
                                      sw.addLabelProp(QStringLiteral("FireRating"), QStringLiteral("EI 45"))},
                                     QStringLiteral("shaft_") + salt);
                sw.attachQuantities(ownerHistId, flowId, QStringLiteral("BaseQuantities"),
                                    {sw.addQtyLengthM(QStringLiteral("Length"), flightH * 0.001),
                                     sw.addQtyVolumeM3(QStringLiteral("NetVolume"), shBox.areaM2() * (flightH * 0.001))},
                                    QStringLiteral("shaft_") + salt);
                lvl.containedElemIds.append(flowId);
                allClassifiedIds.append(flowId);
                out.mepCount++;
            }
        }
    }

    // 9. MEP: трассы и устройства, сгруппированные в IfcSystem; щиты остаются IFCDISTRIBUTIONELEMENT
    // (одинаково читаются C++ и C# анализаторами).
    if (opts.includeMep) {
        struct SystemCtx
        {
            QString name;
            QString kind;
            QList<int> members;
        };
        QList<SystemCtx> systems;
        QHash<QString, int> systemKeyToIdx;
        int electricalIdx = -1;
        for (const AiMepSystem &ms : ir.mep.systems) {
            if (ms.kind == QLatin1String("electrical") && electricalIdx < 0) {
                electricalIdx = systems.size();
            }
            systemKeyToIdx.insert(normKey(ms.id), systems.size());
            systems.append({ms.name.isEmpty() ? ms.id : ms.name, ms.kind, {}});
        }
        const auto systemName = [&](const QString &ref) {
            const int si = systemKeyToIdx.value(normKey(ref), -1);
            return si >= 0 ? systems.at(si).name : QString();
        };
        const auto joinSystem = [&](const QString &ref, int elemId) {
            const int si = systemKeyToIdx.value(normKey(ref), -1);
            if (si >= 0) {
                systems[si].members.append(elemId);
            }
        };
        // Этаж берётся из модели, а без явной ссылки - по нижней отметке элемента.
        const auto mepLevelIdx = [&](const QString &levelRef, double zMm) {
            int found = levelKeyToIdx.value(normKey(levelRef), -1);
            if (found < 0) {
                found = 0;
                for (int i = 0; i < levelCtxs.size(); ++i) {
                    if (levelCtxs.at(i).level.elevationMm <= zMm + 1.0) found = i;
                }
            }
            return found;
        };

        for (const AiMepSegment &seg : ir.mep.segments) {
            const double lenMm = seg.lengthMm();
            if (lenMm < 1.0 || !(seg.isRound() || (seg.widthMm > 0.0 && seg.heightMm > 0.0))) {
                out.warnings.append(QStringLiteral("Участок сети '%1' не выгружен: нет длины или сечения.").arg(seg.id));
                continue;
            }
            LevelCtx &lvl = levelCtxs[mepLevelIdx(seg.level, std::min(seg.startMm[2], seg.endMm[2]))];
            const double dx = (seg.endMm[0] - seg.startMm[0]) / lenMm;
            const double dy = (seg.endMm[1] - seg.startMm[1]) / lenMm;
            const double dz = (seg.endMm[2] - seg.startMm[2]) / lenMm;
            // Локальная Z - вдоль трассы, X - горизонтальная ширина сечения, Y - высота сечения.
            const double horiz = std::hypot(dx, dy);
            const double refX = horiz > 1e-9 ? -dy / horiz : 1.0;
            const double refY = horiz > 1e-9 ? dx / horiz : 0.0;
            const int axId = sw.addAxis2Placement3d(seg.startMm[0], seg.startMm[1], seg.startMm[2] - lvl.level.elevationMm,
                                                    true, dx, dy, dz, true, refX, refY, 0.0);
            const int placeId = sw.addLocalPlacement(lvl.placementId, axId);
            const int prof2dId = sw.add(QStringLiteral("IFCAXIS2PLACEMENT2D"),
                                        QStringLiteral("#%1,$").arg(sw.addPoint2d(0.0, 0.0)));
            const int profId = seg.isRound()
                ? sw.add(QStringLiteral("IFCCIRCLEPROFILEDEF"),
                         QStringLiteral(".AREA.,$,#%1,%2").arg(prof2dId).arg(fmtNum(0.5 * seg.diameterMm)))
                : sw.add(QStringLiteral("IFCRECTANGLEPROFILEDEF"),
                         QStringLiteral(".AREA.,$,#%1,%2,%3").arg(prof2dId).arg(fmtNum(seg.widthMm), fmtNum(seg.heightMm)));
            const int solidPosId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
            const int extrudeDirId = sw.addDir3d(0.0, 0.0, 1.0);
            const int solidId = sw.add(QStringLiteral("IFCEXTRUDEDAREASOLID"),
                                       QStringLiteral("#%1,#%2,#%3,%4").arg(profId).arg(solidPosId).arg(extrudeDirId).arg(fmtNum(lenMm)));
            const int repId = sw.add(QStringLiteral("IFCSHAPEREPRESENTATION"),
                                     QStringLiteral("#%1,'Body','SweptSolid',(#%2)").arg(bodySubCtxId).arg(solidId));
            const int shapeId = sw.add(QStringLiteral("IFCPRODUCTDEFINITIONSHAPE"), QStringLiteral("$,$,(#%1)").arg(repId));

            const bool isPipe = seg.kind == QLatin1String("pipe");
            const bool isTray = seg.kind == QLatin1String("cable_tray");
            const QString sizeText = seg.isRound()
                ? QStringLiteral("Ø%1").arg(seg.diameterMm)
                : QStringLiteral("%1x%2").arg(seg.widthMm).arg(seg.heightMm);
            const QString kindRu = isPipe ? QStringLiteral("Труба") : (isTray ? QStringLiteral("Лоток") : QStringLiteral("Воздуховод"));
            const QString objType = isPipe ? QStringLiteral("PipeSegment")
                                           : (isTray ? QStringLiteral("CableCarrierSegment") : QStringLiteral("DuctSegment"));
            const QString salt = QStringLiteral("seg_") + seg.id;
            const int elemId = sw.add(QStringLiteral("IFCFLOWSEGMENT"),
                                      QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,%7")
                                          .arg(stepStr(sw.nextGuid(salt)))
                                          .arg(ownerHistId)
                                          .arg(stepStr(QStringLiteral("%1 %2 %3").arg(kindRu, seg.id, sizeText)), stepStr(objType))
                                          .arg(placeId)
                                          .arg(shapeId)
                                          .arg(stepStr(seg.id)));
            QList<int> props{sw.addLabelProp(QStringLiteral("Reference"), sizeText)};
            if (!systemName(seg.system).isEmpty()) {
                props.append(sw.addLabelProp(QStringLiteral("SystemName"), systemName(seg.system)));
            }
            if (seg.isRound()) {
                props.append(sw.addRealProp(QStringLiteral("DiameterMm"), seg.diameterMm));
            } else {
                props.append(sw.addRealProp(QStringLiteral("WidthMm"), seg.widthMm));
                props.append(sw.addRealProp(QStringLiteral("HeightMm"), seg.heightMm));
            }
            sw.attachPropertySet(ownerHistId, elemId, QStringLiteral("Pset_FlowSegmentCommon"), props, salt);
            sw.attachIdentity(ownerHistId, elemId, seg.material, seg.mark.isEmpty() ? seg.id : seg.mark, salt);

            const double lenM = lenMm * 0.001;
            const double sectionM2 = seg.isRound() ? kPi * 0.25 * seg.diameterMm * seg.diameterMm * 1e-6
                                                   : seg.widthMm * seg.heightMm * 1e-6;
            const double girthM = seg.isRound() ? kPi * seg.diameterMm * 0.001
                                                : 2.0 * (seg.widthMm + seg.heightMm) * 0.001;
            // Объём не выгружается: толщина стенки неизвестна, а габаритный объём - не расход материала.
            sw.attachQuantities(ownerHistId, elemId,
                                isPipe ? QStringLiteral("Qto_PipeSegmentBaseQuantities")
                                       : (isTray ? QStringLiteral("Qto_CableCarrierSegmentBaseQuantities")
                                                 : QStringLiteral("Qto_DuctSegmentBaseQuantities")),
                                {sw.addQtyLengthM(QStringLiteral("Length"), lenM),
                                 sw.addQtyAreaM2(QStringLiteral("OuterSurfaceArea"), girthM * lenM),
                                 sw.addQtyAreaM2(QStringLiteral("GrossCrossSectionArea"), sectionM2)},
                                salt);
            joinSystem(seg.system, elemId);
            lvl.containedElemIds.append(elemId);
            allClassifiedIds.append(elemId);
            out.mepCount++;
            out.flowSegmentCount++;
        }

        for (const AiMepTerminal &term : ir.mep.terminals) {
            if (!(term.sizeMm[0] > 0.0 && term.sizeMm[1] > 0.0 && term.sizeMm[2] > 0.0)) {
                out.warnings.append(QStringLiteral("Устройство '%1' не выгружено: не заданы размеры.").arg(term.id));
                continue;
            }
            const double hx = 0.5 * term.sizeMm[0];
            const double hy = 0.5 * term.sizeMm[1];
            const double hz = 0.5 * term.sizeMm[2];
            LevelCtx &lvl = levelCtxs[mepLevelIdx(term.level, term.positionMm[2] - hz)];
            const int axId = sw.addAxis2Placement3d(term.positionMm[0], term.positionMm[1],
                                                    term.positionMm[2] - lvl.level.elevationMm);
            const int placeId = sw.addLocalPlacement(lvl.placementId, axId);
            const int shapeId = sw.addBoxProductShape(bodySubCtxId, -hx, -hy, -hz, hx, hy, hz);
            const QString salt = QStringLiteral("term_") + term.id;
            const int elemId = sw.add(QStringLiteral("IFCFLOWTERMINAL"),
                                      QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,%7")
                                          .arg(stepStr(sw.nextGuid(salt)))
                                          .arg(ownerHistId)
                                          .arg(stepStr(term.name.isEmpty() ? term.id : term.name),
                                               stepStr(term.kind.isEmpty() ? QStringLiteral("FlowTerminal") : term.kind))
                                          .arg(placeId)
                                          .arg(shapeId)
                                          .arg(stepStr(term.id)));
            QList<int> props{sw.addLabelProp(QStringLiteral("Reference"),
                                             QStringLiteral("%1x%2x%3").arg(term.sizeMm[0]).arg(term.sizeMm[1]).arg(term.sizeMm[2]))};
            if (!systemName(term.system).isEmpty()) {
                props.append(sw.addLabelProp(QStringLiteral("SystemName"), systemName(term.system)));
            }
            sw.attachPropertySet(ownerHistId, elemId, QStringLiteral("Pset_FlowTerminalCommon"), props, salt);
            sw.attachIdentity(ownerHistId, elemId, term.material, term.mark.isEmpty() ? term.id : term.mark, salt);
            joinSystem(term.system, elemId);
            lvl.containedElemIds.append(elemId);
            allClassifiedIds.append(elemId);
            out.mepCount++;
            out.flowTerminalCount++;
        }

        for (const AiElectricalPanel &panel : ir.mep.electricalPanels) {
            int lvlIdx = levelKeyToIdx.value(normKey(panel.level), -1);
            double px = 500.0;
            double py = 500.0;
            double ux = 1.0;
            double uy = 0.0;

            const int bwIdx = wallKeyToBuiltIdx.value(normKey(panel.hostWallId), -1);
            if (bwIdx >= 0) {
                const BuiltWallInfo &bw = builtWalls.at(bwIdx);
                if (lvlIdx < 0) lvlIdx = bw.levelIdx;
                ux = (bw.resolved.endMm.xMm - bw.resolved.startMm.xMm) / bw.resolved.lengthMm;
                uy = (bw.resolved.endMm.yMm - bw.resolved.startMm.yMm) / bw.resolved.lengthMm;
                const double dist = std::clamp(panel.offsetMm, 300.0, std::max(300.0, bw.resolved.lengthMm - 300.0));
                const double nx = -uy;
                const double ny = ux;
                const double offsetPerp = (bw.resolved.thicknessMm * 0.5) + 90.0;
                px = bw.resolved.startMm.xMm + ux * dist + nx * offsetPerp;
                py = bw.resolved.startMm.yMm + uy * dist + ny * offsetPerp;
            }
            if (lvlIdx < 0) lvlIdx = 0;
            LevelCtx &lvl = levelCtxs[lvlIdx];

            const int pAxId = sw.addAxis2Placement3d(px, py, 0.0,
                                                     true, 0.0, 0.0, 1.0,
                                                     true, ux, uy, 0.0);
            const int pPlaceId = sw.addLocalPlacement(lvl.placementId, pAxId);
            const int pShapeId = sw.addBoxProductShape(bodySubCtxId, -250.0, -90.0, 1100.0, 250.0, 90.0, 1750.0);
            const QString pLabel = panel.name.trimmed().isEmpty() ? panel.id : panel.name.trimmed();

            const int mepId = sw.add(QStringLiteral("IFCDISTRIBUTIONELEMENT"),
                                     QStringLiteral("%1,#%2,%3,$,'ElectricalPanel',#%4,#%5,%6")
                                         .arg(stepStr(sw.nextGuid(QStringLiteral("mep_") + panel.id)))
                                         .arg(ownerHistId)
                                         .arg(stepStr(QStringLiteral("Щит %1").arg(pLabel)))
                                         .arg(pPlaceId)
                                         .arg(pShapeId)
                                         .arg(stepStr(panel.id)));
            sw.attachPropertySet(ownerHistId, mepId, QStringLiteral("Pset_ElectricalPanel"),
                                 {sw.addLabelProp(QStringLiteral("Reference"), pLabel),
                                  sw.addBoolProp(QStringLiteral("IsExternal"), false),
                                  sw.addRealProp(QStringLiteral("VoltageV"), panel.voltageV),
                                  sw.addRealProp(QStringLiteral("InstalledPowerKw"), panel.totalInstalledPowerKw()),
                                  sw.addLabelProp(QStringLiteral("MainBreaker"), panel.mainBreaker.isEmpty() ? QStringLiteral("C32") : panel.mainBreaker)},
                                 QStringLiteral("mep_") + panel.id);
            sw.attachQuantities(ownerHistId, mepId, QStringLiteral("BaseQuantities"),
                                {sw.addQtyVolumeM3(QStringLiteral("NetVolume"), 0.5 * 0.18 * 0.65)},
                                QStringLiteral("mep_") + panel.id);
            if (electricalIdx < 0) {
                electricalIdx = systems.size();
                systems.append({QStringLiteral("Электроснабжение"), QStringLiteral("electrical"), {}});
            }
            systems[electricalIdx].members.append(mepId);
            lvl.containedElemIds.append(mepId);
            allClassifiedIds.append(mepId);
            out.mepCount++;
        }

        for (int si = 0; si < systems.size(); ++si) {
            const SystemCtx &sys = systems.at(si);
            if (sys.members.isEmpty()) {
                out.warnings.append(QStringLiteral("Система '%1' не выгружена: в ней нет ни одного элемента.").arg(sys.name));
                continue;
            }
            const QString salt = QStringLiteral("sys_%1_%2").arg(si).arg(sys.name);
            const int sysId = sw.add(QStringLiteral("IFCSYSTEM"),
                                     QStringLiteral("%1,#%2,%3,$,%4")
                                         .arg(stepStr(sw.nextGuid(salt)))
                                         .arg(ownerHistId)
                                         .arg(stepStr(sys.name), sys.kind.isEmpty() ? QStringLiteral("$") : stepStr(sys.kind)));
            sw.add(QStringLiteral("IFCRELASSIGNSTOGROUP"),
                   QStringLiteral("%1,#%2,$,$,%3,.PRODUCT.,#%4")
                       .arg(stepStr(sw.nextGuid(salt + QStringLiteral("_members"))))
                       .arg(ownerHistId)
                       .arg(joinRefs(sys.members))
                       .arg(sysId));
            sw.add(QStringLiteral("IFCRELSERVICESBUILDINGS"),
                   QStringLiteral("%1,#%2,$,$,#%3,(#%4)")
                       .arg(stepStr(sw.nextGuid(salt + QStringLiteral("_building"))))
                       .arg(ownerHistId)
                       .arg(sysId)
                       .arg(bldgId));
            out.systemCount++;
        }
    }

    // 10. Generic non-AEC nodes fallback (e.g. generic_v1 twins without walls)
    if (ir.walls.isEmpty() && !ir.nodes.isEmpty()) {
        double cursorX = 0.0;
        for (int i = 0; i < ir.nodes.size(); ++i) {
            const QJsonObject node = ir.nodes.at(i).toObject();
            if (node.contains(QStringLiteral("geometry_3d")) && !node.value(QStringLiteral("geometry_3d")).isNull()) {
                continue; // Handled authoritatively by Section 11b (universal geometry_3d exporter)
            }
            const QString nid = node.value(QStringLiteral("id")).toString().trimmed();
            const QString effId = nid.isEmpty() ? QStringLiteral("NODE_%1").arg(i + 1) : nid;
            const QString nKind = node.value(QStringLiteral("kind")).toString().trimmed();
            const QJsonObject props = node.value(QStringLiteral("props")).toObject();

            AiRectMm rect;
            const QJsonArray bArr = props.value(QStringLiteral("bounds_mm")).toArray();
            const QJsonArray fpArr = props.value(QStringLiteral("footprint_mm")).toArray();
            if (bArr.size() >= 4) {
                rect = AiRectMm{
                    std::min(bArr.at(0).toDouble(), bArr.at(2).toDouble()),
                    std::min(bArr.at(1).toDouble(), bArr.at(3).toDouble()),
                    std::max(bArr.at(0).toDouble(), bArr.at(2).toDouble()),
                    std::max(bArr.at(1).toDouble(), bArr.at(3).toDouble())
                };
            } else if (fpArr.size() >= 2 && fpArr.at(0).toDouble() > 1.0 && fpArr.at(1).toDouble() > 1.0) {
                const double w = fpArr.at(0).toDouble();
                const double d = fpArr.at(1).toDouble();
                rect = AiRectMm{cursorX, 0.0, cursorX + w, d};
                cursorX += w + 500.0;
            } else {
                double w = props.value(QStringLiteral("width_mm")).toDouble(1200.0);
                double d = props.value(QStringLiteral("depth_mm")).toDouble(800.0);
                if (w <= 1.0) w = 1200.0;
                if (d <= 1.0) d = 800.0;
                rect = AiRectMm{cursorX, 0.0, cursorX + w, d};
                cursorX += w + 500.0;
            }
            const double h = std::max(200.0, props.value(QStringLiteral("height_mm")).toDouble(1000.0));
            const QString nLevel = props.value(QStringLiteral("level")).toString();
            const int lvlIdx = levelKeyToIdx.value(normKey(nLevel), 0);
            LevelCtx &lvl = levelCtxs[lvlIdx];
            lvl.footprint.includeRect(rect);
            globalFootprint.includeRect(rect);

            const int nAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
            const int nPlaceId = sw.addLocalPlacement(lvl.placementId, nAxId);
            const int nShapeId = sw.addBoxProductShape(bodySubCtxId, rect.minX, rect.minY, 0.0, rect.maxX, rect.maxY, h);
            const QString disp = nKind.isEmpty() ? effId : QStringLiteral("%1 (%2)").arg(effId, nKind);

            const int pxId = sw.add(QStringLiteral("IFCBUILDINGELEMENTPROXY"),
                                    QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,%7,.ELEMENT.")
                                        .arg(stepStr(sw.nextGuid(QStringLiteral("proxy_") + effId)))
                                        .arg(ownerHistId)
                                        .arg(stepStr(disp), stepStr(nKind.isEmpty() ? QStringLiteral("Component") : nKind))
                                        .arg(nPlaceId)
                                        .arg(nShapeId)
                                        .arg(stepStr(effId)));
            sw.attachPropertySet(ownerHistId, pxId, QStringLiteral("Pset_BuildingElementProxyCommon"),
                                 {sw.addLabelProp(QStringLiteral("Reference"), disp),
                                  sw.addBoolProp(QStringLiteral("IsExternal"), false)},
                                 QStringLiteral("proxy_") + effId);
            sw.attachQuantities(ownerHistId, pxId, QStringLiteral("BaseQuantities"),
                                {sw.addQtyAreaM2(QStringLiteral("NetArea"), rect.areaM2()),
                                 sw.addQtyVolumeM3(QStringLiteral("NetVolume"), rect.areaM2() * (h * 0.001))},
                                QStringLiteral("proxy_") + effId);
            lvl.containedElemIds.append(pxId);
            allClassifiedIds.append(pxId);
            out.proxyCount++;
        }
    }

    // 11. Structural Floor Slabs (per storey with footprint or walls) and Roof
    if (opts.includeSlabsAndRoof) {
        if (!globalFootprint.valid) {
            globalFootprint.include(0.0, 0.0);
            globalFootprint.include(6000.0, 6000.0);
        }
        FootPrintBoxMm carryFp = globalFootprint;
        for (int i = 0; i < levelCtxs.size(); ++i) {
            LevelCtx &lvl = levelCtxs[i];
            const FootPrintBoxMm fp = lvl.footprint.valid ? lvl.footprint : carryFp;
            carryFp = fp;
            if (!lvl.hasWalls && lvl.spaceIds.isEmpty() && !ir.roof.present) {
                continue;
            }
            const double slabT = std::max(150.0, lvl.level.slabThicknessMm > 10.0 ? lvl.level.slabThicknessMm : 200.0);
            const double slabMinX = fp.minX - 100.0;
            const double slabMinY = fp.minY - 100.0;
            const double slabMaxX = fp.maxX + 100.0;
            const double slabMaxY = fp.maxY + 100.0;
            const int slAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
            const int slPlaceId = sw.addLocalPlacement(lvl.placementId, slAxId);
            const int slShapeId = sw.addBoxProductShape(bodySubCtxId,
                                                        slabMinX, slabMinY, -slabT,
                                                        slabMaxX, slabMaxY, 0.0);
            const QString sTitle = QStringLiteral("Плита перекрытия %1").arg(lvl.level.id);
            const int slabId = sw.add(QStringLiteral("IFCSLAB"),
                                      QStringLiteral("%1,#%2,%3,$,'FloorSlab',#%4,#%5,%6,.FLOOR.")
                                          .arg(stepStr(sw.nextGuid(QStringLiteral("slab_") + lvl.level.id)))
                                          .arg(ownerHistId)
                                          .arg(stepStr(sTitle))
                                          .arg(slPlaceId)
                                          .arg(slShapeId)
                                          .arg(stepStr(QStringLiteral("SLAB-%1").arg(lvl.level.id))));

            // Cut stair and MEP shaft openings through upper-level floor slabs
            QList<AiRectMm> slabCuts;
            if (i > 0) {
                const QString curLvlKey = normKey(lvl.level.id);
                const QString prevLvlKey = normKey(levelCtxs[i - 1].level.id);
                for (const AiBuildingShaft &sh : ir.shafts) {
                    AiRectMm shBox;
                    if (!ir.resolveShaftBounds(sh, shBox, nullptr) || !shBox.isValid()) {
                        continue;
                    }
                    bool cutsThisSlab = false;
                    if (sh.levels.isEmpty()) {
                        cutsThisSlab = false;
                    } else {
                        for (const QString &lid : sh.levels) {
                            const QString lk = normKey(lid);
                            if (lk == curLvlKey || lk == prevLvlKey) {
                                cutsThisSlab = true;
                                break;
                            }
                        }
                    }
                    if (!cutsThisSlab) continue;

                    const double ox0 = std::max(slabMinX, shBox.minX);
                    const double oy0 = std::max(slabMinY, shBox.minY);
                    const double ox1 = std::min(slabMaxX, shBox.maxX);
                    const double oy1 = std::min(slabMaxY, shBox.maxY);
                    if (ox1 - ox0 <= 50.0 || oy1 - oy0 <= 50.0) continue;
                    const double cutAreaM2 = ((ox1 - ox0) * (oy1 - oy0)) * 1e-6;
                    if (cutAreaM2 <= 0.01) continue;

                    const QString opKey = QStringLiteral("slabop_%1_%2").arg(lvl.level.id, sh.id);
                    const int opAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
                    const int opPlaceId = sw.addLocalPlacement(slPlaceId, opAxId);
                    const int opShapeId = sw.addBoxProductShape(bodySubCtxId,
                                                                ox0, oy0, -slabT - 20.0,
                                                                ox1, oy1, 20.0);
                    const int opId = sw.add(QStringLiteral("IFCOPENINGELEMENT"),
                                            QStringLiteral("%1,#%2,%3,$,'SlabOpening',#%4,#%5,%6,.OPENING.")
                                                .arg(stepStr(sw.nextGuid(opKey)))
                                                .arg(ownerHistId)
                                                .arg(stepStr(QStringLiteral("Проём %1 (%2)").arg(sh.id, lvl.level.id)))
                                                .arg(opPlaceId)
                                                .arg(opShapeId)
                                                .arg(stepStr(QStringLiteral("SLABOP-%1-%2").arg(lvl.level.id, sh.id))));
                    sw.add(QStringLiteral("IFCRELVOIDSELEMENT"),
                           QStringLiteral("%1,#%2,$,$,#%3,#%4")
                               .arg(stepStr(sw.nextGuid(opKey + QStringLiteral("_void"))))
                               .arg(ownerHistId)
                               .arg(slabId)
                               .arg(opId));
                    out.openingVoidCount++;
                    slabCuts.append(AiRectMm{ox0, oy0, ox1, oy1});
                }
            }

            sw.attachPropertySet(ownerHistId, slabId, QStringLiteral("Pset_SlabCommon"),
                                 {sw.addLabelProp(QStringLiteral("Reference"), QStringLiteral("Monolith %1mm").arg(qRound(slabT))),
                                  sw.addBoolProp(QStringLiteral("LoadBearing"), true),
                                  sw.addBoolProp(QStringLiteral("IsExternal"), i == 0),
                                  sw.addLabelProp(QStringLiteral("FireRating"), QStringLiteral("REI 90"))},
                                 QStringLiteral("slab_") + lvl.level.id);
            const double spanX = (slabMaxX - slabMinX) * 0.001;
            const double spanY = (slabMaxY - slabMinY) * 0.001;
            const double slabTm = slabT * 0.001;
            const double grossAreaM2 = spanX * spanY;
            const double netAreaM2 = std::max(0.0, grossAreaM2 - rectUnionArea(slabCuts) * 1e-6);
            sw.attachQuantities(ownerHistId, slabId, QStringLiteral("Qto_SlabBaseQuantities"),
                                {sw.addQtyLengthM(QStringLiteral("Length"), std::max(spanX, spanY)),
                                 sw.addQtyLengthM(QStringLiteral("Depth"), std::min(spanX, spanY)),
                                 sw.addQtyLengthM(QStringLiteral("Width"), slabTm),
                                 sw.addQtyLengthM(QStringLiteral("Perimeter"), 2.0 * (spanX + spanY)),
                                 sw.addQtyAreaM2(QStringLiteral("GrossArea"), grossAreaM2),
                                 sw.addQtyAreaM2(QStringLiteral("NetArea"), netAreaM2),
                                 sw.addQtyVolumeM3(QStringLiteral("GrossVolume"), grossAreaM2 * slabTm),
                                 sw.addQtyVolumeM3(QStringLiteral("NetVolume"), netAreaM2 * slabTm)},
                                QStringLiteral("slab_") + lvl.level.id);
            sw.attachIdentity(ownerHistId, slabId, ir.parameters.value(QStringLiteral("slab_material")).toString(),
                              QStringLiteral("SLAB-%1").arg(lvl.level.id), QStringLiteral("slab_") + lvl.level.id);
            lvl.containedElemIds.append(slabId);
            allClassifiedIds.append(slabId);
            out.slabCount++;
        }

        if (ir.roof.present && !levelCtxs.isEmpty()) {
            int roofLvlIdx = levelKeyToIdx.value(normKey(ir.roof.baseLevel), levelCtxs.size() - 1);
            if (roofLvlIdx < 0 || roofLvlIdx >= levelCtxs.size()) {
                roofLvlIdx = levelCtxs.size() - 1;
            }
            LevelCtx &rLvl = levelCtxs[roofLvlIdx];
            const FootPrintBoxMm fp = rLvl.footprint.valid ? rLvl.footprint : globalFootprint;
            const double oh = std::max(0.0, ir.roof.overhangMm);
            const double x0 = fp.minX - oh, x1 = fp.maxX + oh;
            const double y0 = fp.minY - oh, y1 = fp.maxY + oh;
            const double wX = x1 - x0;
            const double wY = y1 - y0;
            const double spanX = wX * 0.001;
            const double spanY = wY * 0.001;

            const QString rfType = ir.roof.type.trimmed().isEmpty() ? QStringLiteral("Gable") : ir.roof.type.trimmed();
            const QString rfTypeLower = rfType.toLower();
            const bool isFlatRoof = (rfTypeLower == QLatin1String("flat"));
            const bool isHipRoof = (rfTypeLower == QLatin1String("hip"));
            const QString ifcRoofEnum = isFlatRoof
                ? QStringLiteral(".FLAT_ROOF.")
                : (isHipRoof ? QStringLiteral(".HIP_ROOF.") : QStringLiteral(".GABLE_ROOF."));

            // Конёк вальмы идёт вдоль длинной стороны: только так все четыре ската имеют один уклон.
            const QString askedAxis = normKey(ir.roof.ridgeAxis);
            bool ridgeAlongY = (askedAxis == QLatin1String("y"));
            double ridgeLenMm = isFlatRoof ? 0.0 : (ridgeAlongY ? wY : wX);
            if (isHipRoof) {
                const double shortSide = std::min(wX, wY);
                ridgeLenMm = std::abs(wX - wY);
                if (ridgeLenMm <= std::max(10.0, 0.02 * shortSide)) {
                    ridgeLenMm = 0.0; // почти квадратный план - шатёр с одной вершиной
                } else {
                    const bool longIsY = wY > wX;
                    if (!askedAxis.isEmpty() && longIsY != ridgeAlongY) {
                        out.warnings.append(QStringLiteral(
                            "Вальмовая крыша: в модели задан конёк вдоль оси %1, но длинная сторона плана идёт вдоль %2. "
                            "Конёк построен вдоль длинной стороны, чтобы все скаты имели одинаковый уклон.")
                                .arg(ridgeAlongY ? QStringLiteral("Y") : QStringLiteral("X"),
                                     longIsY ? QStringLiteral("Y") : QStringLiteral("X")));
                    }
                    ridgeAlongY = longIsY;
                }
            }
            const double halfRunMm = 0.5 * (isHipRoof ? std::min(wX, wY) : (ridgeAlongY ? wX : wY));

            const double relEavesZ = rLvl.hasWalls ? (rLvl.topZMm - rLvl.level.elevationMm) : 0.0;
            const double zEavesWorld = rLvl.level.elevationMm + relEavesZ;
            double roofH = 1600.0;
            if (ir.roof.ridgeElevationMm > zEavesWorld + 150.0) {
                roofH = ir.roof.ridgeElevationMm - zEavesWorld;
            } else if (!isFlatRoof && ir.roof.slopeDeg > 1.0 && ir.roof.slopeDeg < 80.0) {
                roofH = halfRunMm * std::tan(ir.roof.slopeDeg * kPi / 180.0); // отметки конька нет - высота по уклону
            }
            roofH = std::max(250.0, roofH);
            const double geomSlopeDeg = isFlatRoof ? 0.0 : std::atan2(roofH, halfRunMm) * 180.0 / kPi;
            if (!isFlatRoof && ir.roof.slopeDeg > 0.0 && std::abs(geomSlopeDeg - ir.roof.slopeDeg) > 1.0) {
                out.warnings.append(QStringLiteral(
                    "Крыша: заявленный уклон %1° не согласуется с отметкой конька; по геометрии получается %2°.")
                        .arg(ir.roof.slopeDeg, 0, 'f', 1).arg(geomSlopeDeg, 0, 'f', 1));
            }

            const int rfAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
            const int rfPlaceId = sw.addLocalPlacement(rLvl.placementId, rfAxId);
            int rfShapeId = 0;
            double roofVolM3 = spanX * spanY * (roofH * 0.001) * 0.5;

            if (isFlatRoof) {
                rfShapeId = sw.addBoxProductShape(bodySubCtxId,
                                                  x0, y0, relEavesZ,
                                                  x1, y1, relEavesZ + roofH);
                roofVolM3 = spanX * spanY * (roofH * 0.001);
            } else if (isHipRoof) {
                const double zTop = relEavesZ + roofH;
                const double xm = 0.5 * (x0 + x1);
                const double ym = 0.5 * (y0 + y1);
                QList<QPair<QPair<double, double>, double>> verts;
                // Карниз против часовой стрелки, если смотреть сверху
                verts.append({{x0, y0}, relEavesZ}); // 0
                verts.append({{x1, y0}, relEavesZ}); // 1
                verts.append({{x1, y1}, relEavesZ}); // 2
                verts.append({{x0, y1}, relEavesZ}); // 3
                QList<QList<int>> faces; // низ и ровно четыре ската
                if (ridgeLenMm <= 0.0) {
                    verts.append({{xm, ym}, zTop}); // 4 - вершина шатра
                    faces = {{0, 3, 2, 1}, {0, 1, 4}, {1, 2, 4}, {2, 3, 4}, {3, 0, 4}};
                } else if (!ridgeAlongY) {
                    verts.append({{xm - 0.5 * ridgeLenMm, ym}, zTop}); // 4
                    verts.append({{xm + 0.5 * ridgeLenMm, ym}, zTop}); // 5
                    faces = {{0, 3, 2, 1}, {0, 1, 5, 4}, {2, 3, 4, 5}, {3, 0, 4}, {1, 2, 5}};
                } else {
                    verts.append({{xm, ym - 0.5 * ridgeLenMm}, zTop}); // 4
                    verts.append({{xm, ym + 0.5 * ridgeLenMm}, zTop}); // 5
                    faces = {{0, 3, 2, 1}, {1, 2, 5, 4}, {3, 0, 4, 5}, {0, 1, 4}, {2, 3, 5}};
                }
                const double longM = std::max(spanX, spanY);
                const double shortM = std::min(spanX, spanY);
                // Объём вальмы; у шатра на не вполне квадратном плане слагаемое с коньком равно нулю.
                roofVolM3 = ((roofH * 0.001) / 6.0) * shortM * (2.0 * longM + ridgeLenMm * 0.001);

                int hipItemId = 0;
                QString repType;
                if (schemaUp == QLatin1String("IFC2X3")) {
                    hipItemId = sw.addFacetedBrepItem(verts, faces);
                    repType = QStringLiteral("Brep");
                } else {
                    QList<std::array<int, 3>> tris;
                    for (const QList<int> &f : faces) {
                        for (int k = 1; k + 1 < f.size(); ++k) {
                            tris.append({f.at(0), f.at(k), f.at(k + 1)});
                        }
                    }
                    hipItemId = sw.addTriangulatedMeshShapeItem(verts, tris);
                    repType = QStringLiteral("Tessellation");
                }
                const int hipRepId = sw.add(QStringLiteral("IFCSHAPEREPRESENTATION"),
                                            QStringLiteral("#%1,'Body','%2',(#%3)").arg(bodySubCtxId).arg(repType).arg(hipItemId));
                rfShapeId = sw.add(QStringLiteral("IFCPRODUCTDEFINITIONSHAPE"),
                                   QStringLiteral("$,$,(#%1)").arg(hipRepId));
            } else {
                if (!ridgeAlongY) {
                    const QList<QPair<double, double>> tri{{y0, 0.0}, {y1, 0.0}, {(y0 + y1) * 0.5, roofH}};
                    rfShapeId = sw.addExtrudedPolygonProductShape(bodySubCtxId, tri, x1 - x0,
                                                                  x0, 0.0, relEavesZ,
                                                                  1.0, 0.0, 0.0,
                                                                  0.0, 1.0, 0.0);
                } else {
                    const QList<QPair<double, double>> tri{{-x1, 0.0}, {-x0, 0.0}, {-(x0 + x1) * 0.5, roofH}};
                    rfShapeId = sw.addExtrudedPolygonProductShape(bodySubCtxId, tri, y1 - y0,
                                                                  0.0, y0, relEavesZ,
                                                                  0.0, 1.0, 0.0,
                                                                  -1.0, 0.0, 0.0);
                }
            }
            const int roofId = sw.add(QStringLiteral("IFCROOF"),
                                      QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,'ROOF-1',%7")
                                          .arg(stepStr(sw.nextGuid(QStringLiteral("roof"))))
                                          .arg(ownerHistId)
                                          .arg(stepStr(QStringLiteral("Крыша (%1)").arg(rfType)), stepStr(rfType))
                                          .arg(rfPlaceId)
                                          .arg(rfShapeId)
                                          .arg(ifcRoofEnum));
            sw.attachPropertySet(ownerHistId, roofId, QStringLiteral("Pset_RoofCommon"),
                                 {sw.addLabelProp(QStringLiteral("Reference"), rfType),
                                  sw.addBoolProp(QStringLiteral("LoadBearing"), true),
                                  sw.addBoolProp(QStringLiteral("IsExternal"), true),
                                  sw.addLabelProp(QStringLiteral("FireRating"), QStringLiteral("RE 30")),
                                  sw.addRealProp(QStringLiteral("SlopeDeg"), ir.roof.slopeDeg),
                                  sw.addRealProp(QStringLiteral("GeometrySlopeDeg"), geomSlopeDeg),
                                  sw.addRealProp(QStringLiteral("RidgeElevationMm"), zEavesWorld + roofH),
                                  sw.addRealProp(QStringLiteral("RidgeLengthMm"), ridgeLenMm),
                                  sw.addLabelProp(QStringLiteral("RidgeAxis"), ridgeAlongY ? QStringLiteral("y") : QStringLiteral("x"))},
                                 QStringLiteral("roof"));
            // Площадь кровли: сумма скатов, а не проекция на план.
            double roofAreaM2 = spanX * spanY;
            if (isHipRoof) {
                const double h = roofH * 0.001;
                const double ridgeM = ridgeLenMm * 0.001;
                const double alongM = ridgeAlongY ? spanY : spanX;
                const double acrossM = ridgeAlongY ? spanX : spanY;
                roofAreaM2 = (alongM + ridgeM) * std::hypot(0.5 * acrossM, h) +
                             acrossM * std::hypot(0.5 * (alongM - ridgeM), h);
            } else if (!isFlatRoof) {
                roofAreaM2 = 2.0 * (ridgeLenMm * 0.001) * std::hypot(halfRunMm, roofH) * 0.001;
            }
            sw.attachQuantities(ownerHistId, roofId, QStringLiteral("Qto_RoofBaseQuantities"),
                                {sw.addQtyAreaM2(QStringLiteral("ProjectedArea"), spanX * spanY),
                                 sw.addQtyAreaM2(QStringLiteral("GrossArea"), roofAreaM2),
                                 sw.addQtyAreaM2(QStringLiteral("NetArea"), roofAreaM2),
                                 sw.addQtyVolumeM3(QStringLiteral("NetVolume"), roofVolM3)},
                                QStringLiteral("roof"));
            sw.attachIdentity(ownerHistId, roofId, ir.parameters.value(QStringLiteral("roof_material")).toString(),
                              QStringLiteral("ROOF-1"), QStringLiteral("roof"));
            rLvl.containedElemIds.append(roofId);
            allClassifiedIds.append(roofId);
            out.roofCount++;
        }
    }

    // 11b. Universal Layer 1 nodes[].geometry_3d solids (domain-agnostic: extrude_polygon / box / cylinder / mesh)
    if (!levelCtxs.isEmpty() && !ir.nodes.isEmpty()) {
        auto readVec3Arr = [](const QJsonArray &arr, double dx, double dy, double dz) -> std::array<double, 3> {
            return {
                arr.size() > 0 ? arr.at(0).toDouble(dx) : dx,
                arr.size() > 1 ? arr.at(1).toDouble(dy) : dy,
                arr.size() > 2 ? arr.at(2).toDouble(dz) : dz
            };
        };
        auto orthoXForZ = [](const std::array<double, 3> &zAxis) -> std::array<double, 3> {
            const double zl = std::sqrt(zAxis[0] * zAxis[0] + zAxis[1] * zAxis[1] + zAxis[2] * zAxis[2]);
            const double nzx = zl > 1e-9 ? zAxis[0] / zl : 0.0;
            const double nzy = zl > 1e-9 ? zAxis[1] / zl : 0.0;
            const double nzz = zl > 1e-9 ? zAxis[2] / zl : 1.0;
            double xx = (std::abs(nzx) > 0.9) ? 0.0 : 1.0;
            double xy = (std::abs(nzx) > 0.9) ? 1.0 : 0.0;
            double xz = 0.0;
            const double d = xx * nzx + xy * nzy + xz * nzz;
            xx -= d * nzx; xy -= d * nzy; xz -= d * nzz;
            const double xl = std::sqrt(xx * xx + xy * xy + xz * xz);
            return xl > 1e-9 ? std::array<double, 3>{xx / xl, xy / xl, xz / xl} : std::array<double, 3>{1.0, 0.0, 0.0};
        };
        static const QSet<QString> kAllowedIfcClasses = {
            QStringLiteral("IFCBUILDINGELEMENTPROXY"),
            QStringLiteral("IFCROOF"),
            QStringLiteral("IFCWALL"),
            QStringLiteral("IFCSLAB"),
            QStringLiteral("IFCBEAM"),
            QStringLiteral("IFCCOLUMN"),
            QStringLiteral("IFCMEMBER"),
            QStringLiteral("IFCPLATE"),
            QStringLiteral("IFCMECHANICALFASTENER"),
            QStringLiteral("IFCFURNISHINGELEMENT")
        };

        for (const QJsonValue &nv : ir.nodes) {
            if (!nv.isObject()) continue;
            const QJsonObject nodeObj = nv.toObject();
            const QJsonValue geomVal = nodeObj.value(QStringLiteral("geometry_3d"));
            if (geomVal.isUndefined() || geomVal.isNull()) continue;

            QList<QJsonObject> geomSpecs;
            if (geomVal.isObject()) {
                geomSpecs.append(geomVal.toObject());
            } else if (geomVal.isArray()) {
                for (const QJsonValue &gv : geomVal.toArray()) {
                    if (gv.isObject()) geomSpecs.append(gv.toObject());
                }
            }
            if (geomSpecs.isEmpty()) continue;

            QList<int> solidItems;
            QList<int> meshItems;
            QString lastKind;
            for (const QJsonObject &gs : geomSpecs) {
                const QString kind = gs.value(QStringLiteral("kind")).toString().trimmed().toLower();
                if (kind == QLatin1String("extrude_polygon")) {
                    QList<QPair<double, double>> poly2d;
                    for (const QJsonValue &pv : gs.value(QStringLiteral("polygon")).toArray()) {
                        const QJsonArray pa = pv.toArray();
                        if (pa.size() >= 2) {
                            poly2d.append(qMakePair(pa.at(0).toDouble(), pa.at(1).toDouble()));
                        }
                    }
                    const double depthMm = gs.value(QStringLiteral("depth_mm")).toDouble(0.0);
                    if (poly2d.size() < 3 || depthMm <= 0.0) continue;
                    const auto orig = readVec3Arr(gs.value(QStringLiteral("origin_mm")).toArray(), 0.0, 0.0, 0.0);
                    const auto axZ = readVec3Arr(gs.value(QStringLiteral("axis_z")).toArray(), 0.0, 0.0, 1.0);
                    const QJsonArray axXArr = gs.value(QStringLiteral("axis_x")).toArray();
                    const auto axX = (axXArr.size() >= 3)
                        ? readVec3Arr(axXArr, 1.0, 0.0, 0.0)
                        : orthoXForZ(axZ);
                    const int itId = sw.addExtrudedPolygonShapeItem(poly2d, depthMm,
                                                                    orig[0], orig[1], orig[2],
                                                                    axZ[0], axZ[1], axZ[2],
                                                                    axX[0], axX[1], axX[2]);
                    if (itId > 0) { solidItems.append(itId); lastKind = kind; }
                } else if (kind == QLatin1String("box")) {
                    double minX = 0.0, minY = 0.0, minZ = 0.0, maxX = 0.0, maxY = 0.0, maxZ = 0.0;
                    const QJsonArray minArr = gs.value(QStringLiteral("min_mm")).toArray();
                    const QJsonArray maxArr = gs.value(QStringLiteral("max_mm")).toArray();
                    if (minArr.size() >= 3 && maxArr.size() >= 3) {
                        minX = minArr.at(0).toDouble(); minY = minArr.at(1).toDouble(); minZ = minArr.at(2).toDouble();
                        maxX = maxArr.at(0).toDouble(); maxY = maxArr.at(1).toDouble(); maxZ = maxArr.at(2).toDouble();
                    } else {
                        const auto orig = readVec3Arr(gs.value(QStringLiteral("origin_mm")).toArray(), 0.0, 0.0, 0.0);
                        const auto sz = readVec3Arr(gs.value(QStringLiteral("size_mm")).toArray(), 0.0, 0.0, 0.0);
                        minX = orig[0]; minY = orig[1]; minZ = orig[2];
                        maxX = orig[0] + sz[0]; maxY = orig[1] + sz[1]; maxZ = orig[2] + sz[2];
                    }
                    if (maxX > minX && maxY > minY && maxZ > minZ) {
                        const int itId = sw.addBoxShapeItem(minX, minY, minZ, maxX, maxY, maxZ);
                        if (itId > 0) { solidItems.append(itId); lastKind = kind; }
                    }
                } else if (kind == QLatin1String("cylinder")) {
                    const double radMm = gs.value(QStringLiteral("radius_mm")).toDouble(0.0);
                    const double depthMm = gs.value(QStringLiteral("depth_mm")).toDouble(0.0);
                    if (radMm <= 0.0 || depthMm <= 0.0) continue;
                    const auto orig = readVec3Arr(gs.value(QStringLiteral("origin_mm")).toArray(), 0.0, 0.0, 0.0);
                    const auto axZ = readVec3Arr(gs.value(QStringLiteral("axis_z")).toArray(), 0.0, 0.0, 1.0);
                    const int itId = sw.addCylinderShapeItem(radMm, depthMm, orig[0], orig[1], orig[2], axZ[0], axZ[1], axZ[2]);
                    if (itId > 0) { solidItems.append(itId); lastKind = kind; }
                } else if (kind == QLatin1String("mesh")) {
                    QList<QPair<QPair<double, double>, double>> verts;
                    for (const QJsonValue &vv : gs.value(QStringLiteral("vertices_mm")).toArray()) {
                        const QJsonArray va = vv.toArray();
                        if (va.size() >= 3) {
                            verts.append(qMakePair(qMakePair(va.at(0).toDouble(), va.at(1).toDouble()), va.at(2).toDouble()));
                        }
                    }
                    QList<std::array<int, 3>> tris;
                    for (const QJsonValue &fv : gs.value(QStringLiteral("faces")).toArray()) {
                        const QJsonArray fa = fv.toArray();
                        if (fa.size() < 3) continue;
                        const int i0 = fa.at(0).toInt(-1);
                        for (int k = 1; k + 1 < fa.size(); ++k) {
                            tris.append({i0, fa.at(k).toInt(-1), fa.at(k + 1).toInt(-1)});
                        }
                    }
                    const int itId = sw.addTriangulatedMeshShapeItem(verts, tris);
                    if (itId > 0) { meshItems.append(itId); lastKind = kind; }
                }
            }
            if (solidItems.isEmpty() && meshItems.isEmpty()) continue;

            QList<int> repIds;
            if (!solidItems.isEmpty()) {
                repIds.append(sw.add(QStringLiteral("IFCSHAPEREPRESENTATION"),
                                     QStringLiteral("#%1,'Body','SweptSolid',%2").arg(bodySubCtxId).arg(joinRefs(solidItems))));
            }
            if (!meshItems.isEmpty()) {
                repIds.append(sw.add(QStringLiteral("IFCSHAPEREPRESENTATION"),
                                     QStringLiteral("#%1,'Body','Tessellation',%2").arg(bodySubCtxId).arg(joinRefs(meshItems))));
            }
            const int nodeShapeId = sw.add(QStringLiteral("IFCPRODUCTDEFINITIONSHAPE"),
                                           QStringLiteral("$,$,%1").arg(joinRefs(repIds)));

            const QString nodeId = nodeObj.value(QStringLiteral("id")).toString(QStringLiteral("NODE")).trimmed();
            const QString nodeKind = nodeObj.value(QStringLiteral("kind")).toString(QStringLiteral("generic")).trimmed();
            const QString nodeName = nodeObj.value(QStringLiteral("name")).toString(nodeId).trimmed();
            const QString material = nodeObj.value(QStringLiteral("material")).toString().trimmed();
            const QString reqClass = nodeObj.value(QStringLiteral("ifc_class")).toString().trimmed().toUpper();
            const QString ifcClass = kAllowedIfcClasses.contains(reqClass) ? reqClass : QStringLiteral("IFCBUILDINGELEMENTPROXY");

            const QString reqLvl = nodeObj.value(QStringLiteral("level")).toString().trimmed();
            const int lvlIdx = reqLvl.isEmpty() ? 0 : levelKeyToIdx.value(normKey(reqLvl), 0);
            LevelCtx &nLvl = levelCtxs[qBound(0, lvlIdx, levelCtxs.size() - 1)];

            const int nAxId = sw.addAxis2Placement3d(0.0, 0.0, 0.0);
            const int nPlaceId = sw.addLocalPlacement(nLvl.placementId, nAxId);
            const QString guid = sw.nextGuid(QStringLiteral("node_") + nodeId);
            int elemStepId = 0;
            if (ifcClass == QLatin1String("IFCFURNISHINGELEMENT")) {
                elemStepId = sw.add(ifcClass,
                                    QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,%7")
                                        .arg(stepStr(guid)).arg(ownerHistId)
                                        .arg(stepStr(nodeName), stepStr(nodeKind))
                                        .arg(nPlaceId).arg(nodeShapeId).arg(stepStr(nodeId)));
            } else if (ifcClass == QLatin1String("IFCMECHANICALFASTENER")) {
                elemStepId = sw.add(ifcClass,
                                    QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,%7,$,$,.NOTDEFINED.")
                                        .arg(stepStr(guid)).arg(ownerHistId)
                                        .arg(stepStr(nodeName), stepStr(nodeKind))
                                        .arg(nPlaceId).arg(nodeShapeId).arg(stepStr(nodeId)));
            } else {
                const QString predef = (ifcClass == QLatin1String("IFCBUILDINGELEMENTPROXY"))
                    ? QStringLiteral(".USERDEFINED.")
                    : QStringLiteral(".NOTDEFINED.");
                elemStepId = sw.add(ifcClass,
                                    QStringLiteral("%1,#%2,%3,$,%4,#%5,#%6,%7,%8")
                                        .arg(stepStr(guid)).arg(ownerHistId)
                                        .arg(stepStr(nodeName), stepStr(nodeKind))
                                        .arg(nPlaceId).arg(nodeShapeId).arg(stepStr(nodeId), predef));
            }

            QList<int> psetProps = {
                sw.addLabelProp(QStringLiteral("NodeId"), nodeId),
                sw.addLabelProp(QStringLiteral("NodeKind"), nodeKind),
                sw.addLabelProp(QStringLiteral("GeometryKind"), lastKind)
            };
            if (!material.isEmpty()) {
                psetProps.append(sw.addLabelProp(QStringLiteral("Material"), material));
            }
            const QJsonObject extraProps = nodeObj.value(QStringLiteral("props")).toObject();
            for (auto pit = extraProps.constBegin(); pit != extraProps.constEnd(); ++pit) {
                if (pit.value().isString()) {
                    psetProps.append(sw.addLabelProp(pit.key(), pit.value().toString()));
                } else if (pit.value().isBool()) {
                    psetProps.append(sw.addBoolProp(pit.key(), pit.value().toBool()));
                } else if (pit.value().isDouble()) {
                    psetProps.append(sw.addRealProp(pit.key(), pit.value().toDouble()));
                }
            }
            sw.attachPropertySet(ownerHistId, elemStepId, QStringLiteral("Pset_GenericElementCommon"),
                                 psetProps, QStringLiteral("node_") + nodeId);
            nLvl.containedElemIds.append(elemStepId);
            allClassifiedIds.append(elemStepId);
            if (ifcClass == QLatin1String("IFCROOF")) {
                out.roofCount++;
            } else {
                out.proxyCount++;
            }
        }
    }

    // 12. Containment (IfcRelContainedInSpatialStructure) + Space Aggregation (IfcRelAggregates)
    for (const LevelCtx &lvl : levelCtxs) {
        if (!lvl.spaceIds.isEmpty()) {
            sw.add(QStringLiteral("IFCRELAGGREGATES"),
                   QStringLiteral("%1,#%2,$,$,#%3,%4")
                       .arg(stepStr(sw.nextGuid(QStringLiteral("agg_spaces_") + lvl.level.id)))
                       .arg(ownerHistId)
                       .arg(lvl.storeyId)
                       .arg(joinRefs(lvl.spaceIds)));
        }
        if (!lvl.containedElemIds.isEmpty()) {
            sw.add(QStringLiteral("IFCRELCONTAINEDINSPATIALSTRUCTURE"),
                   QStringLiteral("%1,#%2,$,$,%3,#%4")
                       .arg(stepStr(sw.nextGuid(QStringLiteral("contain_") + lvl.level.id)))
                       .arg(ownerHistId)
                       .arg(joinRefs(lvl.containedElemIds))
                       .arg(lvl.storeyId));
        }
    }

    // 12b. Материалы: одна запись IfcMaterial на наименование
    for (auto it = sw.materialUsers().constBegin(); it != sw.materialUsers().constEnd(); ++it) {
        const int matId = sw.add(QStringLiteral("IFCMATERIAL"),
                                 schemaUp == QLatin1String("IFC2X3") ? stepStr(it.key())
                                                                     : QStringLiteral("%1,$,$").arg(stepStr(it.key())));
        sw.add(QStringLiteral("IFCRELASSOCIATESMATERIAL"),
               QStringLiteral("%1,#%2,$,$,%3,#%4")
                   .arg(stepStr(sw.nextGuid(QStringLiteral("relmat_") + it.key())))
                   .arg(ownerHistId)
                   .arg(joinRefs(it.value()))
                   .arg(matId));
    }

    // 13. KSI Classification assignment covering every element
    if (!allClassifiedIds.isEmpty()) {
        const int clsId = sw.add(QStringLiteral("IFCCLASSIFICATION"),
                                 QStringLiteral("'FAUFCC','1.0',$,'KSI',$,$,$"));
        const int clsRefId = sw.add(QStringLiteral("IFCCLASSIFICATIONREFERENCE"),
                                    QStringLiteral("'https://ksi.faufcc.ru','KSI-AR-01','Architectural and MEP Elements',#%1,$,$").arg(clsId));
        sw.add(QStringLiteral("IFCRELASSOCIATESCLASSIFICATION"),
               QStringLiteral("%1,#%2,$,$,%3,#%4")
                   .arg(stepStr(sw.nextGuid(QStringLiteral("relcls_ksi"))))
                   .arg(ownerHistId)
                   .arg(joinRefs(allClassifiedIds))
                   .arg(clsRefId));
    }

    // 14. Assemble STEP text & write atomically
    QStringList doc;
    doc << QStringLiteral("ISO-10303-21;");
    doc << QStringLiteral("HEADER;");
    doc << QStringLiteral("FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]'),'2;1');");
    doc << QStringLiteral("FILE_NAME(%1,'2026-01-01T00:00:00',(%2),(%3),'AiCore IfcBuilder','AiCore 1.0','');")
               .arg(stepStr(QFileInfo(out.outputPath).fileName()), stepStr(author), stepStr(org));
    doc << QStringLiteral("FILE_SCHEMA((%1));").arg(stepStr(schemaUp));
    doc << QStringLiteral("ENDSEC;");
    doc << QStringLiteral("DATA;");
    doc << sw.lines();
    doc << QStringLiteral("ENDSEC;");
    doc << QStringLiteral("END-ISO-10303-21;");

    const QByteArray payload = (doc.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
    QDir().mkpath(QFileInfo(out.outputPath).absolutePath());
    QSaveFile sf(out.outputPath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        out.error = QStringLiteral("Не удалось открыть файл IFC для записи '%1': %2")
                        .arg(out.outputPath, sf.errorString());
        return false;
    }
    if (sf.write(payload) != payload.size() || !sf.commit()) {
        out.error = QStringLiteral("Ошибка записи IFC файла '%1': %2")
                        .arg(out.outputPath, sf.errorString());
        return false;
    }

    out.stepEntityCount = sw.entityCount();
    out.storeyCount = levelCtxs.size();
    out.totalElementCount = allClassifiedIds.size();
    out.ifcSha256 = QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
    out.ok = true;
    return true;
}

bool AiIfcBuilder::buildFromTwinFile(const QString &twinFilePath,
                                     const AiIfcBuildOptions &opts,
                                     AiIfcBuildResult &out)
{
    out = AiIfcBuildResult{};
    AiBuildingIr ir;
    QString err;
    if (!AiBuildingIr::loadFromFile(twinFilePath, ir, &err)) {
        out.error = err.isEmpty()
            ? QStringLiteral("Не удалось загрузить project_twin.json из '%1'.").arg(twinFilePath)
            : err;
        return false;
    }
    return buildFromBuildingIr(ir, opts, out);
}
