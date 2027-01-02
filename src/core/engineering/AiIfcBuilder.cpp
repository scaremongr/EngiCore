#include "engineering/AiIfcBuilder.h"
#include "../AiFileBoundaryPolicy.h"

#include "engineering/AiIfcStepFile.h"
#include "engineering/AiPlanOutline.h"
#include "engineering/AiSolidMesh.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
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

constexpr double kEps = 1e-6;
constexpr double kPi = 3.14159265358979323846;

using Vec3 = std::array<double, 3>;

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

/// Size as it is written in the texts for people: 1200, 12.5
QString sizeText(double mm) { return QLocale::c().toString(mm, 'g', 8); }

QString normKey(const QString &s)
{
    return s.trimmed().toLower();
}

QString stepStr(const QString &text)
{
    return QLatin1Char('\'') + AiIfcBuilder::encodeStepString(text) + QLatin1Char('\'');
}

/// Optional text attribute: $ when the model says nothing.
QString optStr(const QString &text) { return text.trimmed().isEmpty() ? QStringLiteral("$") : stepStr(text.trimmed()); }

QString ref(int id) { return id > 0 ? QLatin1Char('#') + QString::number(id) : QStringLiteral("$"); }

QString tuple(const QStringList &parts) { return QLatin1Char('(') + parts.join(QLatin1Char(',')) + QLatin1Char(')'); }

QString joinRefs(const QList<int> &ids)
{
    QStringList parts;
    parts.reserve(ids.size());
    for (int id : ids) {
        parts.append(ref(id));
    }
    return tuple(parts);
}

struct Mesh
{
    QList<Vec3> vertices;               // mm
    QList<std::array<int, 3>> triangles;
    bool closed = false;                // closed and wound outwards
};

/// Merges equal vertices, winds the triangles alike and outwards when they enclose a volume.
void orientMesh(Mesh &m)
{
    QHash<QString, int> known;
    QList<int> to;
    QList<Vec3> merged;
    for (const Vec3 &v : std::as_const(m.vertices)) {
        const QString key = fmtNum(v[0]) + QLatin1Char(' ') + fmtNum(v[1]) + QLatin1Char(' ') + fmtNum(v[2]);
        const auto it = known.constFind(key);
        if (it == known.constEnd()) {
            known.insert(key, merged.size());
            to.append(merged.size());
            merged.append(v);
        } else {
            to.append(*it);
        }
    }
    QList<std::array<int, 3>> tris;
    for (const auto &t : std::as_const(m.triangles)) {
        const std::array<int, 3> n{to.at(t[0]), to.at(t[1]), to.at(t[2])};
        if (n[0] != n[1] && n[1] != n[2] && n[0] != n[2]) tris.append(n);
    }
    m.vertices = merged;
    m.triangles = tris;
    m.closed = false;

    QHash<QPair<int, int>, QList<int>> byEdge;
    const auto edge = [](int a, int b) { return QPair<int, int>{std::min(a, b), std::max(a, b)}; };
    for (int i = 0; i < tris.size(); ++i) {
        for (int k = 0; k < 3; ++k) byEdge[edge(tris.at(i)[k], tris.at(i)[(k + 1) % 3])].append(i);
    }
    if (tris.isEmpty() || std::any_of(byEdge.cbegin(), byEdge.cend(), [](const QList<int> &l) { return l.size() != 2; })) return;

    const auto hasDirected = [](const std::array<int, 3> &t, int a, int b) {
        return (t[0] == a && t[1] == b) || (t[1] == a && t[2] == b) || (t[2] == a && t[0] == b);
    };
    QList<bool> done(tris.size(), false);
    for (int start = 0; start < tris.size(); ++start) {
        if (done.at(start)) continue;
        QList<int> part{start};
        done[start] = true;
        for (int at = 0; at < part.size(); ++at) {
            const auto t = tris.at(part.at(at));
            for (int k = 0; k < 3; ++k) {
                const int a = t[k], b = t[(k + 1) % 3];
                for (int other : byEdge.value(edge(a, b))) {
                    if (other == part.at(at)) continue;
                    const bool wrong = hasDirected(tris.at(other), a, b);
                    if (done.at(other)) {
                        if (wrong) return; // one-sided surface
                        continue;
                    }
                    if (wrong) std::swap(tris[other][1], tris[other][2]);
                    done[other] = true;
                    part.append(other);
                }
            }
        }
        double vol = 0.0;
        for (int i : std::as_const(part)) {
            const Vec3 &a = merged.at(tris.at(i)[0]), &b = merged.at(tris.at(i)[1]), &c = merged.at(tris.at(i)[2]);
            vol += a[0] * (b[1] * c[2] - b[2] * c[1]) + a[1] * (b[2] * c[0] - b[0] * c[2]) + a[2] * (b[0] * c[1] - b[1] * c[0]);
        }
        if (vol < 0.0) {
            for (int i : std::as_const(part)) std::swap(tris[i][1], tris[i][2]);
        }
    }
    m.triangles = tris;
    m.closed = true;
}

/// Polygon of a mesh -> triangles; a concave polygon keeps its shape.
void appendFace(Mesh &m, const QList<int> &face)
{
    if (face.size() == 3) {
        m.triangles.append({face.at(0), face.at(1), face.at(2)});
        return;
    }
    AiSolid::Loop loop;
    for (int i : face) loop.append({m.vertices.at(i)[0] * 0.001, m.vertices.at(i)[1] * 0.001, m.vertices.at(i)[2] * 0.001});
    AiSolid::Faces parts;
    if (!AiSolid::appendPolygon(loop, {}, parts)) parts.clear();
    QList<std::array<int, 3>> tris;
    for (const AiFace3d &p : std::as_const(parts)) {
        QList<int> ids;
        for (const AiVec3d &v : p.vertices) {
            int best = 0;
            for (int i = 1; i < loop.size(); ++i) {
                if (AiSolid::length(AiSolid::sub(loop.at(i), v)) < AiSolid::length(AiSolid::sub(loop.at(best), v))) best = i;
            }
            ids.append(face.at(best));
        }
        for (int k = 1; k + 1 < ids.size(); ++k) tris.append({ids.at(0), ids.at(k), ids.at(k + 1)});
    }
    if (tris.isEmpty()) {
        for (int k = 1; k + 1 < face.size(); ++k) tris.append({face.at(0), face.at(k), face.at(k + 1)});
    }
    m.triangles += tris;
}

struct PlanBox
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
    void include(const QList<AiPlanPolygon> &loops)
    {
        for (const AiPlanPolygon &l : loops) {
            for (const AiPoint2dMm &p : l) include(p.xMm, p.yMm);
        }
    }
    AiPlanPolygon polygon(double grow) const
    {
        return {{minX - grow, minY - grow}, {maxX + grow, minY - grow}, {maxX + grow, maxY + grow}, {minX - grow, maxY + grow}};
    }
    double area() const { return (maxX - minX) * (maxY - minY); }
};

class StepWriter
{
public:
    StepWriter(const QString &guidSeed, bool ifc2x3) : m_seed(guidSeed), m_ifc2x3(ifc2x3) {}

    int add(const char *entity, const QStringList &attributes)
    {
        const int id = m_nextId++;
        m_lines.append(QLatin1Char('#') + QString::number(id) + QLatin1Char('=') + QLatin1String(entity) + tuple(attributes) + QLatin1Char(';'));
        return id;
    }

    /// Subtype of IfcRoot. The GlobalId depends on the project and the id of the object in the model, not on the rest of
    /// the model: the same wall keeps its GlobalId after an edit elsewhere.
    int addRoot(const char *entity, const QString &salt, const QStringList &attributes)
    {
        return add(entity, QStringList{stepStr(guid(salt)), ref(m_ownerHistory)} + attributes);
    }

    void setOwnerHistory(int id) { m_ownerHistory = id; }
    void setBodyContext(int id) { m_bodyContext = id; }
    /// The length unit of the project is the millimetre, the quantities are in metres, so they name their unit.
    void setMetreUnit(int id) { m_metreUnit = id; }

    int point(double x, double y, double z) { return add("IFCCARTESIANPOINT", {tuple({fmtNum(x), fmtNum(y), fmtNum(z)})}); }
    int point(double x, double y) { return add("IFCCARTESIANPOINT", {tuple({fmtNum(x), fmtNum(y)})}); }
    int direction(const Vec3 &d) { return add("IFCDIRECTION", {tuple({fmtNum(d[0], 9), fmtNum(d[1], 9), fmtNum(d[2], 9)})}); }

    int axes(const Vec3 &origin) { return add("IFCAXIS2PLACEMENT3D", {ref(point(origin[0], origin[1], origin[2])), QStringLiteral("$"), QStringLiteral("$")}); }
    int axes(const Vec3 &origin, const Vec3 &z, const Vec3 &x)
    {
        const int p = point(origin[0], origin[1], origin[2]);
        const int zd = direction(z);
        const int xd = direction(x);
        return add("IFCAXIS2PLACEMENT3D", {ref(p), ref(zd), ref(xd)});
    }
    int placement(int parent, int axesId) { return add("IFCLOCALPLACEMENT", {ref(parent), ref(axesId)}); }
    int placement(int parent) { return placement(parent, axes({0.0, 0.0, 0.0})); }

    int axes2d(double x, double y) { return add("IFCAXIS2PLACEMENT2D", {ref(point(x, y)), QStringLiteral("$")}); }
    int rectangle(double cx, double cy, double sx, double sy)
    {
        return add("IFCRECTANGLEPROFILEDEF", {QStringLiteral(".AREA."), QStringLiteral("$"), ref(axes2d(cx, cy)), fmtNum(sx), fmtNum(sy)});
    }
    int circle(double radius)
    {
        return add("IFCCIRCLEPROFILEDEF", {QStringLiteral(".AREA."), QStringLiteral("$"), ref(axes2d(0.0, 0.0)), fmtNum(radius)});
    }
    int polygonProfile(const AiPlanPolygon &poly)
    {
        QList<int> pts;
        for (const AiPoint2dMm &p : poly) pts.append(point(p.xMm, p.yMm));
        pts.append(pts.first());
        const int line = add("IFCPOLYLINE", {joinRefs(pts)});
        return add("IFCARBITRARYCLOSEDPROFILEDEF", {QStringLiteral(".AREA."), QStringLiteral("$"), ref(line)});
    }
    int extrusion(int profile, int axesId, double depth)
    {
        return add("IFCEXTRUDEDAREASOLID", {ref(profile), ref(axesId), ref(direction({0.0, 0.0, 1.0})), fmtNum(depth)});
    }

    int box(double minX, double minY, double minZ, double maxX, double maxY, double maxZ)
    {
        const int prof = rectangle(0.5 * (minX + maxX), 0.5 * (minY + maxY), maxX - minX, maxY - minY);
        return extrusion(prof, axes({0.0, 0.0, minZ}), maxZ - minZ);
    }
    int prism(const AiPlanPolygon &poly, double minZ, double height)
    {
        PlanBox b;
        b.include({poly});
        if (std::abs(aiPolygonAreaMm2(poly) - b.area()) < 1e-3) return box(b.minX, b.minY, minZ, b.maxX, b.maxY, minZ + height);
        return extrusion(polygonProfile(poly), axes({0.0, 0.0, minZ}), height);
    }

    int closedMeshAsBrep(const Mesh &m) { return add("IFCFACETEDBREP", {ref(add("IFCCLOSEDSHELL", {joinRefs(faces(m))}))}); }
    int mesh(const Mesh &m)
    {
        if (m_ifc2x3) { // no tessellation in this schema
            if (m.closed) return closedMeshAsBrep(m);
            return add("IFCSHELLBASEDSURFACEMODEL", {joinRefs({add("IFCOPENSHELL", {joinRefs(faces(m))})})});
        }
        QStringList coords, tris;
        for (const Vec3 &v : m.vertices) coords.append(tuple({fmtNum(v[0]), fmtNum(v[1]), fmtNum(v[2])}));
        for (const auto &t : m.triangles) tris.append(tuple({QString::number(t[0] + 1), QString::number(t[1] + 1), QString::number(t[2] + 1)}));
        const int pts = add("IFCCARTESIANPOINTLIST3D", {tuple(coords)});
        return add("IFCTRIANGULATEDFACESET", {ref(pts), QStringLiteral("$"), m.closed ? QStringLiteral(".T.") : QStringLiteral(".F."), tuple(tris), QStringLiteral("$")});
    }
    QString meshRepresentationType(const Mesh &m) const
    {
        return m_ifc2x3 ? (m.closed ? QStringLiteral("Brep") : QStringLiteral("SurfaceModel")) : QStringLiteral("Tessellation");
    }

    int representation(const QString &type, const QList<int> &items)
    {
        return add("IFCSHAPEREPRESENTATION", {ref(m_bodyContext), QStringLiteral("'Body'"), stepStr(type), joinRefs(items)});
    }
    int shape(const QList<int> &representations) { return add("IFCPRODUCTDEFINITIONSHAPE", {QStringLiteral("$"), QStringLiteral("$"), joinRefs(representations)}); }
    int sweptShape(const QList<int> &items) { return shape({representation(QStringLiteral("SweptSolid"), items)}); }

    /// IfcElement: the eight common attributes, then those of the class.
    int element(const char *entity, const QString &salt, const QString &name, const QString &objectType, int placementId, int shapeId,
                const QString &tag, const QStringList &own = {})
    {
        return addRoot(entity, salt, QStringList{optStr(name), QStringLiteral("$"), optStr(objectType), ref(placementId), ref(shapeId), optStr(tag)} + own);
    }

    int boolProp(const QString &name, bool val)
    {
        return property(name, val ? QStringLiteral("IFCBOOLEAN(.T.)") : QStringLiteral("IFCBOOLEAN(.F.)"));
    }
    int labelProp(const QString &name, const QString &val) // IfcLabel holds at most 255 characters
    {
        return property(name, (val.size() > 255 ? QStringLiteral("IFCTEXT(") : QStringLiteral("IFCLABEL(")) + stepStr(val) + QLatin1Char(')'));
    }
    int realProp(const QString &name, double val) { return property(name, QStringLiteral("IFCREAL(") + fmtNum(val, 6) + QLatin1Char(')')); }

    void attachPropertySet(int elemId, const QString &psetName, const QList<int> &propIds, const QString &salt)
    {
        if (propIds.isEmpty()) return;
        const int pset = addRoot("IFCPROPERTYSET", QStringLiteral("pset_") + salt, {stepStr(psetName), QStringLiteral("$"), joinRefs(propIds)});
        define(elemId, pset, QStringLiteral("reldef_") + salt);
    }

    int lengthM(const char *name, double v) { return quantity("IFCQUANTITYLENGTH", name, ref(m_metreUnit), v); }
    int areaM2(const char *name, double v) { return quantity("IFCQUANTITYAREA", name, QStringLiteral("$"), v); }
    int volumeM3(const char *name, double v) { return quantity("IFCQUANTITYVOLUME", name, QStringLiteral("$"), v); }

    void attachQuantities(int elemId, const char *setName, const QList<int> &qtyIds, const QString &salt)
    {
        const int qto = addRoot("IFCELEMENTQUANTITY", QStringLiteral("qto_") + salt,
                                {stepStr(QString::fromLatin1(setName)), QStringLiteral("$"), QStringLiteral("$"), joinRefs(qtyIds)});
        define(elemId, qto, QStringLiteral("relqto_") + salt);
    }

    /// Material and mark. Empty values are not written: a material must not be made up.
    void attachIdentity(int elemId, const QString &material, const QString &mark, const QString &salt)
    {
        QList<int> props;
        if (!material.trimmed().isEmpty()) {
            props.append(labelProp(QStringLiteral("Material"), material.trimmed()));
            m_materialUsers[material.trimmed()].append(elemId);
        }
        if (!mark.trimmed().isEmpty()) {
            props.append(labelProp(QStringLiteral("Mark"), mark.trimmed()));
        }
        attachPropertySet(elemId, QStringLiteral("EngiCore_Identity"), props, QStringLiteral("ident_") + salt);
    }

    void writeMaterials()
    {
        for (auto it = m_materialUsers.constBegin(); it != m_materialUsers.constEnd(); ++it) {
            const int mat = add("IFCMATERIAL", m_ifc2x3 ? QStringList{stepStr(it.key())}
                                                        : QStringList{stepStr(it.key()), QStringLiteral("$"), QStringLiteral("$")});
            addRoot("IFCRELASSOCIATESMATERIAL", QStringLiteral("relmat_") + it.key(),
                    {QStringLiteral("$"), QStringLiteral("$"), joinRefs(it.value()), ref(mat)});
        }
    }

    const QStringList &lines() const { return m_lines; }

private:
    QString guid(const QString &salt)
    {
        for (int attempt = 0;; ++attempt) { // the model may hold two objects with the same id
            const QString g = AiIfcBuilder::deterministicGlobalId(m_seed + QLatin1Char('|') + salt +
                                                                  (attempt ? QLatin1Char('|') + QString::number(attempt) : QString()));
            if (!m_usedGuids.contains(g)) {
                m_usedGuids.insert(g);
                return g;
            }
        }
    }

    int property(const QString &name, const QString &value)
    {
        return add("IFCPROPERTYSINGLEVALUE", {stepStr(name), QStringLiteral("$"), value, QStringLiteral("$")});
    }

    int quantity(const char *entity, const char *name, const QString &unit, double value)
    {
        QStringList a{stepStr(QString::fromLatin1(name)), QStringLiteral("$"), unit, fmtNum(std::max(0.0, value), 6)};
        if (!m_ifc2x3) a.append(QStringLiteral("$")); // Formula
        return add(entity, a);
    }

    void define(int elemId, int setId, const QString &salt)
    {
        addRoot("IFCRELDEFINESBYPROPERTIES", salt, {QStringLiteral("$"), QStringLiteral("$"), joinRefs({elemId}), ref(setId)});
    }

    QList<int> faces(const Mesh &m)
    {
        QList<int> pts, out;
        for (const Vec3 &v : m.vertices) pts.append(point(v[0], v[1], v[2]));
        for (const auto &t : m.triangles) {
            const int loop = add("IFCPOLYLOOP", {joinRefs({pts.at(t[0]), pts.at(t[1]), pts.at(t[2])})});
            out.append(add("IFCFACE", {joinRefs({add("IFCFACEOUTERBOUND", {ref(loop), QStringLiteral(".T.")})})}));
        }
        return out;
    }

    QString m_seed;
    bool m_ifc2x3;
    int m_nextId = 1;
    int m_ownerHistory = 0;
    int m_bodyContext = 0;
    int m_metreUnit = 0;
    QStringList m_lines;
    QSet<QString> m_usedGuids;
    QMap<QString, QList<int>> m_materialUsers;
};

/// The union of the rectangles as rectangles without overlaps.
QList<AiRectMm> disjointRects(const QList<AiRectMm> &rects)
{
    QList<double> xs;
    for (const AiRectMm &r : rects) {
        xs << r.minX << r.maxX;
    }
    std::sort(xs.begin(), xs.end());
    QList<AiRectMm> out;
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
        double upTo = -std::numeric_limits<double>::infinity();
        for (const auto &sp : spans) {
            const double from = std::max(sp.first, upTo);
            if (sp.second > from) out.append(AiRectMm{x0, from, x1, sp.second});
            upTo = std::max(upTo, sp.second);
        }
    }
    return out;
}

/// Overlapping openings are not subtracted twice.
double rectUnionArea(const QList<AiRectMm> &rects)
{
    double area = 0.0;
    for (const AiRectMm &r : disjointRects(rects)) area += (r.maxX - r.minX) * (r.maxY - r.minY);
    return area;
}

double totalArea(const QList<AiPlanPolygon> &loops)
{
    double a = 0.0;
    for (const AiPlanPolygon &l : loops) a += aiPolygonAreaMm2(l);
    return a;
}

AiPlanPolygon rectPolygon(const AiRectMm &r) { return {{r.minX, r.minY}, {r.maxX, r.minY}, {r.maxX, r.maxY}, {r.minX, r.maxY}}; }

/// Up to eight ids for a message, then the number of the rest.
QString idList(const QStringList &ids)
{
    const QString s = QStringList(ids.mid(0, 8)).join(QStringLiteral(", "));
    return ids.size() > 8 ? s + QStringLiteral(" и ещё ") + QString::number(ids.size() - 8) : s;
}

/// A value of the model parameters: plain or {"value": ...}.
QJsonValue parameterValue(const AiBuildingIr &ir, const char *name)
{
    const QJsonValue v = ir.parameters.value(QLatin1String(name));
    return v.isObject() ? v.toObject().value(QStringLiteral("value")) : v;
}

Vec3 readVec3(const QJsonValue &v, const Vec3 &fallback)
{
    const QJsonArray a = v.toArray();
    Vec3 out = fallback;
    for (int i = 0; i < 3 && i < a.size(); ++i) out[static_cast<size_t>(i)] = a.at(i).toDouble(fallback[static_cast<size_t>(i)]);
    return out;
}

Vec3 cross(const Vec3 &a, const Vec3 &b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

double norm(const Vec3 &a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

/// Reference direction for an axis: the given one when it can be used, otherwise X or Y.
Vec3 referenceAxis(const Vec3 &z, const Vec3 &asked = {0.0, 0.0, 0.0})
{
    if (norm(cross(z, asked)) > 1e-6 * norm(z) * std::max(norm(asked), 1e-30)) return asked;
    const Vec3 pick = std::abs(z[0]) > 0.9 * norm(z) ? Vec3{0.0, 1.0, 0.0} : Vec3{1.0, 0.0, 0.0};
    const Vec3 y = cross(z, pick);
    const Vec3 x = cross(y, z);
    const double l = norm(x);
    return {x[0] / l, x[1] / l, x[2] / l};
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
        {QStringLiteral("footing_count"), footingCount},
        {QStringLiteral("column_count"), columnCount},
        {QStringLiteral("beam_count"), beamCount},
        {QStringLiteral("member_count"), memberCount},
        {QStringLiteral("structural_count"), structuralCount},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("assumptions"), QJsonArray::fromStringList(assumptions)}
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

namespace {

struct BuiltLevel
{
    AiBuildingLevel level;
    int storeyId = 0;
    int placementId = 0;
    double topZMm = 0.0;
    double wallHeightMm = 0.0;
    bool hasWalls = false;
    bool hasRooms = false;
    QList<int> containedIds;
    QList<int> spaceIds;
    AiPlanOutline wallOutline; // walls only: which walls are external
    QList<AiPlanPolygon> outer;     // outer faces of the walls and rooms
    QList<AiPlanPolygon> slabEdge;  // the same with the ledge of the slab
};

struct BuiltWall
{
    AiResolvedWall wall;
    int levelIdx = 0;
    int stepId = 0;
    int placementId = 0;
    double thicknessMm = 0.0;
    double heightMm = 0.0;
    int external = -1;    // 1 yes, 0 no, -1 not known
    QList<AiRectMm> cuts; // openings really cut out, in the plane of the wall
};

/// Compiles one model into the records of one file.
class IfcCompiler
{
public:
    IfcCompiler(const AiBuildingIr &ir, const AiIfcBuildOptions &opts, const QString &schema, AiIfcBuildResult &out)
        : m_ir(ir), m_opts(opts), m_schema(schema), m_2x3(schema == QLatin1String("IFC2X3")), m_out(out),
          sw(ir.project.code.trimmed().isEmpty() ? ir.project.name.trimmed() : ir.project.code.trimmed(), m_2x3)
    {
    }

    bool run();
    const StepWriter &writer() const { return sw; }

private:
    void warn(const QString &text) { m_out.warnings.append(text); }
    void assume(const QString &text)
    {
        if (!m_out.assumptions.contains(text)) m_out.assumptions.append(text);
    }

    bool prepareLevels();
    void writeHeaderObjects();
    void writeLevels();
    bool resolveWalls();
    void findOutlines();
    void writeWalls();
    void writeOpenings();
    void writeWallQuantities();
    void writeRooms();
    void writeShafts();
    void writeMep();
    void writeStructural();
    void writeNodesWithoutGeometry();
    void writeSlabs();
    void writeRoof();
    void writeNodesWithGeometry();
    void writeContainment();

    int levelIndex(const QString &id, const QString &owner);
    void contain(BuiltLevel &lvl, int elemId)
    {
        lvl.containedIds.append(elemId);
        ++m_out.totalElementCount;
    }
    QStringList predefined(const char *value) const { return m_2x3 ? QStringList() : QStringList{QLatin1String(value)}; }
    QList<int> nodeProperties(const QJsonObject &node, const QString &id, const QString &kind);

    const AiBuildingIr &m_ir;
    const AiIfcBuildOptions &m_opts;
    const QString m_schema;
    const bool m_2x3;
    AiIfcBuildResult &m_out;
    StepWriter sw;
    int m_projectId = 0;
    int m_buildingId = 0;
    int m_buildingPlacement = 0;
    QList<BuiltLevel> m_levels;
    QHash<QString, int> m_levelIdx;
    QList<BuiltWall> m_walls;
    QHash<QString, int> m_wallIdx;
};

int IfcCompiler::levelIndex(const QString &id, const QString &owner)
{
    const int found = m_levelIdx.value(normKey(id), -1);
    if (found >= 0) return found;
    const QString lowest = m_levels.first().level.id;
    if (id.trimmed().isEmpty()) {
        assume(QStringLiteral("Этаж не указан у части объектов модели: они отнесены к нижнему уровню '%1'.").arg(lowest));
    } else {
        warn(QStringLiteral("%1: уровня '%2' в модели нет, объект отнесён к нижнему уровню '%3'.").arg(owner, id, lowest));
    }
    return 0;
}

bool IfcCompiler::prepareLevels()
{
    QList<AiBuildingLevel> levels = m_ir.levels;
    if (levels.isEmpty()) {
        if (m_ir.nodes.isEmpty()) {
            m_out.error = QStringLiteral("В цифровой модели отсутствуют этажи (levels) и элементы для экспорта в IFC.");
            return false;
        }
        AiBuildingLevel only;
        only.id = QStringLiteral("L1");
        only.name = QStringLiteral("Уровень 1");
        levels.append(only);
        assume(QStringLiteral("В модели нет уровней: все элементы отнесены к одному уровню на отметке 0."));
    }
    std::stable_sort(levels.begin(), levels.end(), [](const AiBuildingLevel &a, const AiBuildingLevel &b) {
        return a.elevationMm < b.elevationMm;
    });
    for (int i = 0; i < levels.size(); ++i) {
        const AiBuildingLevel &lv = levels.at(i);
        BuiltLevel b;
        b.level = lv;
        const double clearH = lv.clearHeightMm > 0.0 ? lv.clearHeightMm : 3000.0;
        b.topZMm = lv.elevationMm + clearH;
        b.wallHeightMm = clearH;
        if (i + 1 < levels.size() && levels.at(i + 1).elevationMm > lv.elevationMm + 200.0) {
            const AiBuildingLevel &next = levels.at(i + 1);
            const double upTo = next.elevationMm - std::max(0.0, next.slabThicknessMm) - lv.elevationMm;
            b.topZMm = next.elevationMm;
            b.wallHeightMm = upTo > 0.0 ? upTo : next.elevationMm - lv.elevationMm;
        } else if (lv.clearHeightMm <= 0.0 && (!m_ir.walls.isEmpty() || !m_ir.rooms.isEmpty())) {
            warn(QStringLiteral("Уровень '%1': не задана высота этажа clear_height_mm, принято 3000 мм.").arg(lv.id));
        }
        m_levels.append(b);
        m_levelIdx.insert(normKey(lv.id), i);
        if (!lv.name.isEmpty() && !m_levelIdx.contains(normKey(lv.name))) m_levelIdx.insert(normKey(lv.name), i);
    }
    return true;
}

void IfcCompiler::writeHeaderObjects()
{
    const QString none = QStringLiteral("$");
    const QString author = m_opts.author.trimmed().isEmpty() ? QStringLiteral("AiCore") : m_opts.author.trimmed();
    const QString org = m_opts.organization.trimmed().isEmpty() ? QStringLiteral("EngiCore") : m_opts.organization.trimmed();
    const int personId = sw.add("IFCPERSON", {none, stepStr(author), none, none, none, none, none, none});
    const int orgId = sw.add("IFCORGANIZATION", {none, stepStr(org), none, none, none});
    const int personOrgId = sw.add("IFCPERSONANDORGANIZATION", {ref(personId), ref(orgId), none});
    const int appId = sw.add("IFCAPPLICATION", {ref(orgId), QStringLiteral("'1.0'"), QStringLiteral("'AiCore IfcBuilder'"), QStringLiteral("'AiCore'")});
    // A fixed date: the same model gives the same file, byte for byte.
    sw.setOwnerHistory(sw.add("IFCOWNERHISTORY", {ref(personOrgId), ref(appId), none, QStringLiteral(".NOCHANGE."), none, none, none, QStringLiteral("1767225600")}));

    const QString star = QStringLiteral("*");
    const int mm = sw.add("IFCSIUNIT", {star, QStringLiteral(".LENGTHUNIT."), QStringLiteral(".MILLI."), QStringLiteral(".METRE.")});
    const int m2 = sw.add("IFCSIUNIT", {star, QStringLiteral(".AREAUNIT."), none, QStringLiteral(".SQUARE_METRE.")});
    const int m3 = sw.add("IFCSIUNIT", {star, QStringLiteral(".VOLUMEUNIT."), none, QStringLiteral(".CUBIC_METRE.")});
    const int rad = sw.add("IFCSIUNIT", {star, QStringLiteral(".PLANEANGLEUNIT."), none, QStringLiteral(".RADIAN.")});
    const int units = sw.add("IFCUNITASSIGNMENT", {joinRefs({mm, m2, m3, rad})});
    const int dims = sw.add("IFCDIMENSIONALEXPONENTS", {QStringLiteral("1,0,0,0,0,0,0")});
    const int metre = sw.add("IFCMEASUREWITHUNIT", {QStringLiteral("IFCLENGTHMEASURE(1000.)"), ref(mm)});
    sw.setMetreUnit(sw.add("IFCCONVERSIONBASEDUNIT", {ref(dims), QStringLiteral(".LENGTHUNIT."), QStringLiteral("'metre'"), ref(metre)}));

    const int world = sw.axes({0.0, 0.0, 0.0});
    const int context = sw.add("IFCGEOMETRICREPRESENTATIONCONTEXT", {none, QStringLiteral("'Model'"), QStringLiteral("3"), QStringLiteral("1.E-05"), ref(world), none});
    sw.setBodyContext(sw.add("IFCGEOMETRICREPRESENTATIONSUBCONTEXT",
                             {QStringLiteral("'Body'"), QStringLiteral("'Model'"), star, star, star, star, ref(context), none, QStringLiteral(".MODEL_VIEW."), none}));

    const QString code = m_ir.project.code.trimmed();
    const QString name = m_ir.project.name.trimmed();
    QString title = name;
    if (!code.isEmpty() && !name.contains(code, Qt::CaseInsensitive)) title = name.isEmpty() ? code : code + QLatin1Char(' ') + name;
    if (title.isEmpty()) title = QStringLiteral("AiCore Project");
    const QString building = !name.isEmpty() ? name : (code.isEmpty() ? QStringLiteral("Building") : code);

    m_projectId = sw.addRoot("IFCPROJECT", QStringLiteral("project"), {stepStr(title), none, none, none, none, joinRefs({context}), ref(units)});
    const int sitePlace = sw.placement(0);
    const int siteId = sw.addRoot("IFCSITE", QStringLiteral("site"),
                                  {QStringLiteral("'Site'"), none, none, ref(sitePlace), none, none, QStringLiteral(".ELEMENT."), none, none, none, none, none});
    m_buildingPlacement = sw.placement(sitePlace);
    m_buildingId = sw.addRoot("IFCBUILDING", QStringLiteral("building"),
                              {stepStr(building), none, none, ref(m_buildingPlacement), none, none, QStringLiteral(".ELEMENT."), none, none, none});
    sw.addRoot("IFCRELAGGREGATES", QStringLiteral("agg_proj_site"), {none, none, ref(m_projectId), joinRefs({siteId})});
    sw.addRoot("IFCRELAGGREGATES", QStringLiteral("agg_site_bldg"), {none, none, ref(siteId), joinRefs({m_buildingId})});
}

void IfcCompiler::writeLevels()
{
    const QString none = QStringLiteral("$");
    QList<int> ids;
    for (BuiltLevel &l : m_levels) {
        l.placementId = sw.placement(m_buildingPlacement, sw.axes({0.0, 0.0, l.level.elevationMm}));
        const QString name = l.level.name.trimmed().isEmpty() ? l.level.id : l.level.name.trimmed();
        l.storeyId = sw.addRoot("IFCBUILDINGSTOREY", QStringLiteral("storey_") + l.level.id,
                                {stepStr(name), none, none, ref(l.placementId), none, stepStr(name), QStringLiteral(".ELEMENT."), fmtNum(l.level.elevationMm)});
        ids.append(l.storeyId);
    }
    sw.addRoot("IFCRELAGGREGATES", QStringLiteral("agg_bldg_storeys"), {none, none, ref(m_buildingId), joinRefs(ids)});
}

bool IfcCompiler::resolveWalls()
{
    for (const AiBuildingWall &w : m_ir.walls) {
        BuiltWall b;
        QString err;
        if (!m_ir.resolveWall(w, b.wall, &err)) {
            m_out.error = err.isEmpty() ? QStringLiteral("Ошибка геометрической привязки стены '%1'.").arg(w.id) : err;
            return false;
        }
        const QString owner = QStringLiteral("Стена '%1'").arg(w.id);
        if (b.wall.lengthMm <= kEps) {
            warn(QStringLiteral("%1 не выгружена: её начало и конец совпадают.").arg(owner));
            continue;
        }
        if (b.wall.thicknessMm <= 0.0) {
            warn(QStringLiteral("%1 не выгружена: у типа '%2' не задана толщина.").arg(owner, b.wall.type));
            continue;
        }
        b.thicknessMm = b.wall.thicknessMm;
        b.levelIdx = levelIndex(b.wall.level, owner);
        BuiltLevel &lvl = m_levels[b.levelIdx];
        lvl.hasWalls = true;
        b.heightMm = lvl.wallHeightMm;
        if (!w.heightToLevel.trimmed().isEmpty()) {
            const int hi = m_levelIdx.value(normKey(w.heightToLevel), -1);
            const double upTo = hi < 0 ? 0.0
                                       : m_levels.at(hi).level.elevationMm - std::max(0.0, m_levels.at(hi).level.slabThicknessMm) - lvl.level.elevationMm;
            if (upTo > 0.0) {
                b.heightMm = upTo;
            } else {
                warn(QStringLiteral("%1: верх стены height_to_level='%2' не выше её этажа, принята высота этажа.").arg(owner, w.heightToLevel));
            }
        }
        m_wallIdx.insert(normKey(b.wall.id), m_walls.size());
        m_walls.append(b);
    }
    return true;
}

void IfcCompiler::findOutlines()
{
    constexpr double kSlabLedgeMm = 100.0;
    for (int i = 0; i < m_levels.size(); ++i) {
        BuiltLevel &lvl = m_levels[i];
        QList<AiPlanEdge> walls, edges;
        PlanBox box;
        for (const BuiltWall &w : std::as_const(m_walls)) {
            if (w.levelIdx != i) continue;
            walls.append({w.wall.startMm, w.wall.endMm, 0.5 * w.thicknessMm});
            const double nx = -(w.wall.endMm.yMm - w.wall.startMm.yMm) / w.wall.lengthMm * 0.5 * w.thicknessMm;
            const double ny = (w.wall.endMm.xMm - w.wall.startMm.xMm) / w.wall.lengthMm * 0.5 * w.thicknessMm;
            for (const AiPoint2dMm &p : {w.wall.startMm, w.wall.endMm}) {
                box.include(p.xMm + nx, p.yMm + ny);
                box.include(p.xMm - nx, p.yMm - ny);
            }
        }
        edges = walls;
        for (const AiBuildingRoom &r : m_ir.rooms) {
            AiRectMm rect;
            if (m_levelIdx.value(normKey(r.level), 0) != i || !m_ir.resolveRoomBounds(r, rect, nullptr) || !rect.isValid()) continue;
            lvl.hasRooms = true;
            const AiPlanPolygon poly = r.hasPolygonMm() ? r.polygonMm : rectPolygon(rect);
            for (int k = 0; k < poly.size(); ++k) {
                edges.append({poly.at(k), poly.at((k + 1) % poly.size()), 0.0});
                box.include(poly.at(k).xMm, poly.at(k).yMm);
            }
        }
        if (edges.isEmpty()) continue;
        lvl.wallOutline = aiPlanOutline(walls, 0.0);
        const AiPlanOutline slab = aiPlanOutline(edges, kSlabLedgeMm);
        lvl.outer = aiPlanOutline(edges, 0.0).faces;
        lvl.slabEdge = slab.faces;
        if (slab.isEmpty() && box.valid) {
            lvl.outer = {box.polygon(0.0)};
            lvl.slabEdge = {box.polygon(kSlabLedgeMm)};
            if (m_opts.includeSlabsAndRoof) {
                warn(QStringLiteral("Уровень '%1': стены не образуют замкнутого контура, плита и крыша взяты по габариту плана.").arg(lvl.level.id));
            }
        }
        for (BuiltWall &w : m_walls) {
            if (w.levelIdx != i) continue;
            const AiWallType *type = m_ir.findWallType(w.wall.type);
            const AiPoint2dMm mid{0.5 * (w.wall.startMm.xMm + w.wall.endMm.xMm), 0.5 * (w.wall.startMm.yMm + w.wall.endMm.yMm)};
            const QList<AiPlanPolygon> &loops = lvl.wallOutline.axes;
            if ((type && type->layer.contains(QStringLiteral("Наруж"), Qt::CaseInsensitive)) || aiLiesOnLoops(loops, w.wall.startMm, w.wall.endMm)) {
                w.external = 1;
            } else if (std::any_of(loops.cbegin(), loops.cend(), [&](const AiPlanPolygon &l) { return aiPolygonContains(l, mid); })) {
                w.external = 0;
            }
        }
    }
}

void IfcCompiler::writeWalls()
{
    for (BuiltWall &b : m_walls) {
        const AiResolvedWall &rw = b.wall;
        BuiltLevel &lvl = m_levels[b.levelIdx];
        const QString salt = QStringLiteral("wall_") + rw.id;
        const Vec3 along{(rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm, (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm, 0.0};
        b.placementId = sw.placement(lvl.placementId, sw.axes({rw.startMm.xMm, rw.startMm.yMm, 0.0}, {0.0, 0.0, 1.0}, along));
        const int shape = sw.sweptShape({sw.box(0.0, -0.5 * b.thicknessMm, 0.0, rw.lengthMm, 0.5 * b.thicknessMm, b.heightMm)});

        const AiWallType *type = m_ir.findWallType(rw.type);
        const QString material = type ? type->material.trimmed() : QString();
        const QString typeText = material.isEmpty() ? rw.type.trimmed() : material;
        b.stepId = sw.element("IFCWALL", salt, QStringLiteral("Стена ") + rw.id, typeText, b.placementId, shape, rw.id, predefined("$"));

        QList<int> props;
        if (!typeText.isEmpty()) props.append(sw.labelProp(QStringLiteral("Reference"), typeText));
        props.append(sw.boolProp(QStringLiteral("LoadBearing"), rw.loadBearing));
        if (b.external >= 0) props.append(sw.boolProp(QStringLiteral("IsExternal"), b.external == 1));
        sw.attachPropertySet(b.stepId, QStringLiteral("Pset_WallCommon"), props, salt);
        sw.attachIdentity(b.stepId, material, rw.id, salt);
        contain(lvl, b.stepId);
        m_out.wallCount++;
    }
}

void IfcCompiler::writeOpenings()
{
    for (const AiBuildingOpening &op : m_ir.openings) {
        const QString owner = QStringLiteral("Проём '%1'").arg(op.id);
        const int wi = m_wallIdx.value(normKey(op.hostWallId), -1);
        if (wi < 0) {
            warn(QStringLiteral("%1 не выгружен: стены '%2' нет в модели.").arg(owner, op.hostWallId));
            continue;
        }
        BuiltWall &w = m_walls[wi];
        const AiRectMm asked{op.offsetMm, op.sillMm, op.offsetMm + op.widthMm, op.sillMm + op.heightMm};
        const AiRectMm cut{std::max(0.0, asked.minX), std::max(0.0, asked.minY), std::min(w.wall.lengthMm, asked.maxX), std::min(w.heightMm, asked.maxY)};
        const double width = cut.maxX - cut.minX, height = cut.maxY - cut.minY;
        if (width < 1.0 || height < 1.0) {
            warn(QStringLiteral("%1 не выгружен: он целиком вне стены '%2' или не имеет размеров.").arg(owner, op.hostWallId));
            continue;
        }
        if (std::abs(width - op.widthMm) > 0.5 || std::abs(height - op.heightMm) > 0.5) {
            warn(QStringLiteral("%1 выходит за стену '%2' и обрезан по ней: %3x%4 мм вместо %5x%6 мм.")
                     .arg(owner, op.hostWallId, sizeText(width), sizeText(height), sizeText(op.widthMm), sizeText(op.heightMm)));
        }

        const double halfT = 0.5 * w.thicknessMm;
        const QString tag = op.mark.trimmed().isEmpty() ? op.id : op.mark.trimmed();
        const int voidPlace = sw.placement(w.placementId);
        const int voidShape = sw.sweptShape({sw.box(cut.minX, -halfT - 10.0, cut.minY, cut.maxX, halfT + 10.0, cut.maxY)});
        const int voidId = sw.element("IFCOPENINGELEMENT", QStringLiteral("open_") + op.id, QStringLiteral("Проём ") + tag, QString(), voidPlace,
                                      voidShape, op.id, predefined(".OPENING."));
        sw.addRoot("IFCRELVOIDSELEMENT", QStringLiteral("relvoid_") + op.id, {QStringLiteral("$"), QStringLiteral("$"), ref(w.stepId), ref(voidId)});
        m_out.openingVoidCount++;
        w.cuts.append(cut);

        const bool isWindow = normKey(op.kind) == QLatin1String("window");
        if (!isWindow && normKey(op.kind) != QLatin1String("door")) {
            warn(QStringLiteral("%1: тип '%2' не окно и не дверь, вырезан только проём.").arg(owner, op.kind));
            continue;
        }
        assume(QStringLiteral("Толщина заполнений в модели не задана: окна показаны телом 90 мм, двери - 100 мм."));
        const double fillHalf = std::min(halfT, isWindow ? 45.0 : 50.0);
        const QString salt = QStringLiteral("fill_") + op.id;
        const int fillPlace = sw.placement(w.placementId);
        const int fillShape = sw.sweptShape({sw.box(cut.minX, -fillHalf, cut.minY, cut.maxX, fillHalf, cut.maxY)});
        QStringList own{fmtNum(height), fmtNum(width)};
        if (!m_2x3) own += {isWindow ? QStringLiteral(".WINDOW.") : QStringLiteral(".DOOR."), QStringLiteral("$"), QStringLiteral("$")};
        const int fillId = sw.element(isWindow ? "IFCWINDOW" : "IFCDOOR", salt, (isWindow ? QStringLiteral("Окно ") : QStringLiteral("Дверь ")) + tag,
                                      tag + QLatin1Char(' ') + sizeText(width) + QLatin1Char('x') + sizeText(height), fillPlace, fillShape, tag, own);
        sw.addRoot("IFCRELFILLSELEMENT", QStringLiteral("relfill_") + op.id, {QStringLiteral("$"), QStringLiteral("$"), ref(voidId), ref(fillId)});

        QList<int> props{sw.labelProp(QStringLiteral("Reference"), tag)};
        if (w.external >= 0) props.append(sw.boolProp(QStringLiteral("IsExternal"), w.external == 1));
        sw.attachPropertySet(fillId, isWindow ? QStringLiteral("Pset_WindowCommon") : QStringLiteral("Pset_DoorCommon"), props, salt);
        sw.attachIdentity(fillId, QString(), tag, salt);
        sw.attachQuantities(fillId, "BaseQuantities", {sw.areaM2("Area", width * height * 1e-6)}, salt);
        contain(m_levels[w.levelIdx], fillId);
        (isWindow ? m_out.windowCount : m_out.doorCount)++;
    }
}

/// After the openings: Net is Gross minus what is really cut out.
void IfcCompiler::writeWallQuantities()
{
    for (const BuiltWall &b : std::as_const(m_walls)) {
        const double lenM = b.wall.lengthMm * 0.001;
        const double hM = b.heightMm * 0.001;
        const double thM = b.thicknessMm * 0.001;
        const double grossM2 = lenM * hM;
        const double netM2 = std::max(0.0, grossM2 - rectUnionArea(b.cuts) * 1e-6);
        sw.attachQuantities(b.stepId, "Qto_WallBaseQuantities",
                            {sw.lengthM("Length", lenM), sw.lengthM("Height", hM), sw.lengthM("Width", thM),
                             sw.areaM2("GrossFootprintArea", lenM * thM), sw.areaM2("GrossSideArea", grossM2), sw.areaM2("NetSideArea", netM2),
                             sw.volumeM3("GrossVolume", grossM2 * thM), sw.volumeM3("NetVolume", netM2 * thM)},
                            QStringLiteral("wall_") + b.wall.id);
    }
}

void IfcCompiler::writeRooms()
{
    const QString none = QStringLiteral("$");
    for (const AiBuildingRoom &rm : m_ir.rooms) {
        const QString owner = QStringLiteral("Помещение '%1'").arg(rm.id);
        AiRectMm rect;
        QString err;
        const bool resolved = m_ir.resolveRoomBounds(rm, rect, &err) && rect.isValid();
        AiPlanPolygon poly = aiSimplifiedPolygon(rm.hasPolygonMm() ? rm.polygonMm : rectPolygon(rect));
        if (!resolved || poly.isEmpty()) {
            warn(QStringLiteral("%1 не выгружено: контур не определён. %2").arg(owner, err).trimmed());
            continue;
        }
        if (!aiPolygonIsSimple(poly)) warn(QStringLiteral("%1: контур polygon_mm пересекает сам себя, тело и объём помещения неверны.").arg(owner));
        if (aiPolygonAreaMm2(poly) < 0.0) std::reverse(poly.begin(), poly.end());

        BuiltLevel &lvl = m_levels[levelIndex(rm.level, owner)];
        const double height = lvl.level.clearHeightMm > 0.0 ? lvl.level.clearHeightMm : lvl.wallHeightMm;
        const int place = sw.placement(lvl.placementId);
        const int shape = sw.sweptShape({sw.prism(poly, 0.0, height)});
        const QString number = rm.number.trimmed().isEmpty() ? rm.id : rm.number.trimmed();
        const QString salt = QStringLiteral("space_") + rm.id;
        const int id = sw.addRoot("IFCSPACE", salt,
                                  {stepStr(number), none, none, ref(place), ref(shape), stepStr(rm.name.trimmed().isEmpty() ? number : rm.name.trimmed()),
                                   QStringLiteral(".ELEMENT."), QStringLiteral(".INTERNAL."), none});

        const double bodyM2 = aiPolygonAreaMm2(poly) * 1e-6;
        const double areaM2 = rm.areaM2 > 0.0 ? rm.areaM2 : bodyM2;
        if (std::abs(areaM2 - bodyM2) > 0.02 * bodyM2) {
            assume(QStringLiteral("Площадь помещений взята из модели (area_m2), а объём - по их контуру; у части помещений они расходятся больше чем на 2 %."));
        }
        sw.attachQuantities(id, "BaseQuantities", {sw.areaM2("NetFloorArea", areaM2), sw.volumeM3("NetVolume", bodyM2 * height * 0.001)}, salt);
        sw.attachPropertySet(id, QStringLiteral("Pset_SpaceCommon"), {sw.labelProp(QStringLiteral("Reference"), number)}, salt);
        lvl.spaceIds.append(id);
        m_out.spaceCount++;
    }
}

/// Sorted indices of the levels a shaft names.
static QList<int> shaftLevels(const AiBuildingShaft &sh, const QHash<QString, int> &levelIdx)
{
    QList<int> out;
    for (const QString &id : sh.levels) {
        const int i = levelIdx.value(normKey(id), -1);
        if (i >= 0 && !out.contains(i)) out.append(i);
    }
    std::sort(out.begin(), out.end());
    return out;
}

void IfcCompiler::writeShafts()
{
    for (const AiBuildingShaft &sh : m_ir.shafts) {
        const bool isStair = normKey(sh.kind) == QLatin1String("stair");
        const QString owner = (isStair ? QStringLiteral("Лестница '%1'") : QStringLiteral("Шахта '%1'")).arg(sh.id);
        AiRectMm rect;
        QString err;
        if (!m_ir.resolveShaftBounds(sh, rect, &err) || !rect.isValid()) {
            warn(QStringLiteral("%1 не выгружена: габарит не определён. %2").arg(owner, err).trimmed());
            continue;
        }
        QList<int> levels = shaftLevels(sh, m_levelIdx);
        for (const QString &id : sh.levels) {
            if (!m_levelIdx.contains(normKey(id))) warn(QStringLiteral("%1: уровня '%2' в модели нет, на нём ничего не построено.").arg(owner, id));
        }
        if (sh.levels.isEmpty()) levels = {levelIndex(QString(), owner)};
        if (isStair && levels.size() >= 2) levels.removeLast(); // the flights end at the floor of the upper storey

        for (int li : std::as_const(levels)) {
            BuiltLevel &lvl = m_levels[li];
            const double height = lvl.wallHeightMm;
            const QString id = sh.id + QLatin1Char('_') + lvl.level.id;
            const int place = sw.placement(lvl.placementId);
            const int shape = sw.sweptShape({sw.box(rect.minX, rect.minY, 0.0, rect.maxX, rect.maxY, height)});
            const double boxM3 = rect.areaM2() * height * 0.001;
            if (isStair) {
                assume(QStringLiteral("Лестницы выгружены габаритом лестничной клетки: марши и ступени в модели не заданы, объём бетона по ним брать нельзя."));
                const QString salt = QStringLiteral("stair_") + id;
                const int stairId = sw.element("IFCSTAIR", salt, QStringLiteral("Лестница ") + sh.id, QStringLiteral("Stair"), place, shape, sh.id,
                                               {QStringLiteral(".NOTDEFINED.")});
                sw.attachPropertySet(stairId, QStringLiteral("Pset_StairCommon"), {sw.labelProp(QStringLiteral("Reference"), sh.id)}, salt);
                sw.attachQuantities(stairId, "BaseQuantities", {sw.areaM2("GrossArea", rect.areaM2()), sw.volumeM3("GrossVolume", boxM3)}, salt);
                contain(lvl, stairId);
                m_out.stairCount++;
            } else {
                assume(QStringLiteral("Шахты выгружены габаритным телом между перекрытиями: ограждения шахт в модели не заданы."));
                const QString salt = QStringLiteral("shaft_") + id;
                const int shaftId = sw.element("IFCFLOWSEGMENT", salt, QStringLiteral("Шахта ") + sh.id,
                                               sh.kind.trimmed().isEmpty() ? QStringLiteral("Shaft") : sh.kind, place, shape, sh.id);
                sw.attachPropertySet(shaftId, QStringLiteral("Pset_FlowSegmentCommon"),
                                     {sw.labelProp(QStringLiteral("Reference"), sh.kind.trimmed().isEmpty() ? sh.id : sh.kind)}, salt);
                sw.attachQuantities(shaftId, "BaseQuantities", {sw.lengthM("Length", height * 0.001), sw.volumeM3("GrossVolume", boxM3)}, salt);
                contain(lvl, shaftId);
                m_out.mepCount++;
            }
        }
    }
}

/// Runs and devices are grouped into IfcSystem; panels stay IfcDistributionElement, which the C++ and the C# reader
/// see in the same way.
void IfcCompiler::writeMep()
{
    struct SystemCtx
    {
        QString id;
        QString name;
        QString kind;
        QList<int> members;
    };
    QList<SystemCtx> systems;
    QHash<QString, int> systemIdx;
    int electrical = -1;
    for (const AiMepSystem &ms : m_ir.mep.systems) {
        if (normKey(ms.kind) == QLatin1String("electrical") && electrical < 0) electrical = systems.size();
        systemIdx.insert(normKey(ms.id), systems.size());
        systems.append({ms.id, ms.name.isEmpty() ? ms.id : ms.name, ms.kind, {}});
    }
    // Puts the element into its system and returns the name of the system.
    const auto joinSystem = [&](const QString &systemRef, const QString &owner, int elemId) {
        const int si = systemIdx.value(normKey(systemRef), -1);
        if (si >= 0) {
            systems[si].members.append(elemId);
        } else if (!systemRef.trimmed().isEmpty()) {
            warn(QStringLiteral("%1: системы '%2' в модели нет, элемент выгружен без системы.").arg(owner, systemRef));
        }
    };
    const auto systemName = [&](const QString &systemRef) {
        const int si = systemIdx.value(normKey(systemRef), -1);
        return si >= 0 ? systems.at(si).name : QString();
    };
    // The storey named in the model, without one - by the lower mark of the element.
    const auto levelOf = [&](const QString &levelRef, double zMm, const QString &owner) {
        int found = m_levelIdx.value(normKey(levelRef), -1);
        if (found >= 0) return found;
        found = 0;
        for (int i = 0; i < m_levels.size(); ++i) {
            if (m_levels.at(i).level.elevationMm <= zMm + 1.0) found = i;
        }
        if (!levelRef.trimmed().isEmpty()) {
            warn(QStringLiteral("%1: уровня '%2' в модели нет, этаж '%3' взят по отметке.").arg(owner, levelRef, m_levels.at(found).level.id));
        }
        return found;
    };

    for (const AiMepSegment &seg : m_ir.mep.segments) {
        const QString owner = QStringLiteral("Участок сети '%1'").arg(seg.id);
        const double lenMm = seg.lengthMm();
        if (lenMm < 1.0 || !(seg.isRound() || (seg.widthMm > 0.0 && seg.heightMm > 0.0))) {
            warn(QStringLiteral("%1 не выгружен: нет длины или сечения.").arg(owner));
            continue;
        }
        BuiltLevel &lvl = m_levels[levelOf(seg.level, std::min(seg.startMm[2], seg.endMm[2]), owner)];
        const Vec3 dir{(seg.endMm[0] - seg.startMm[0]) / lenMm, (seg.endMm[1] - seg.startMm[1]) / lenMm, (seg.endMm[2] - seg.startMm[2]) / lenMm};
        // Local Z runs along the segment, X is the horizontal width of the section, Y its height.
        const double horiz = std::hypot(dir[0], dir[1]);
        const Vec3 across = horiz > 1e-9 ? Vec3{-dir[1] / horiz, dir[0] / horiz, 0.0} : Vec3{1.0, 0.0, 0.0};
        const int place = sw.placement(lvl.placementId, sw.axes({seg.startMm[0], seg.startMm[1], seg.startMm[2] - lvl.level.elevationMm}, dir, across));
        const int profile = seg.isRound() ? sw.circle(0.5 * seg.diameterMm) : sw.rectangle(0.0, 0.0, seg.widthMm, seg.heightMm);
        const int shape = sw.sweptShape({sw.extrusion(profile, sw.axes({0.0, 0.0, 0.0}), lenMm)});

        const bool isPipe = seg.kind == QLatin1String("pipe");
        const bool isTray = seg.kind == QLatin1String("cable_tray");
        const QString size = seg.isRound() ? QStringLiteral("Ø") + sizeText(seg.diameterMm)
                                           : sizeText(seg.widthMm) + QLatin1Char('x') + sizeText(seg.heightMm);
        const QString kindRu = isPipe ? QStringLiteral("Труба") : (isTray ? QStringLiteral("Лоток") : QStringLiteral("Воздуховод"));
        const QString objType = isPipe ? QStringLiteral("PipeSegment")
                                       : (isTray ? QStringLiteral("CableCarrierSegment") : QStringLiteral("DuctSegment"));
        const QString salt = QStringLiteral("seg_") + seg.id;
        const int elemId = sw.element("IFCFLOWSEGMENT", salt, kindRu + QLatin1Char(' ') + seg.id + QLatin1Char(' ') + size, objType, place, shape, seg.id);
        QList<int> props{sw.labelProp(QStringLiteral("Reference"), size)};
        if (!systemName(seg.system).isEmpty()) props.append(sw.labelProp(QStringLiteral("SystemName"), systemName(seg.system)));
        if (seg.isRound()) {
            props.append(sw.realProp(QStringLiteral("DiameterMm"), seg.diameterMm));
        } else {
            props.append(sw.realProp(QStringLiteral("WidthMm"), seg.widthMm));
            props.append(sw.realProp(QStringLiteral("HeightMm"), seg.heightMm));
        }
        sw.attachPropertySet(elemId, QStringLiteral("Pset_FlowSegmentCommon"), props, salt);
        sw.attachIdentity(elemId, seg.material, seg.mark.isEmpty() ? seg.id : seg.mark, salt);

        const double lenM = lenMm * 0.001;
        const double sectionM2 = seg.isRound() ? kPi * 0.25 * seg.diameterMm * seg.diameterMm * 1e-6 : seg.widthMm * seg.heightMm * 1e-6;
        const double girthM = seg.isRound() ? kPi * seg.diameterMm * 0.001 : 2.0 * (seg.widthMm + seg.heightMm) * 0.001;
        // No volume: the wall thickness is unknown, and the volume of the envelope is not the amount of material.
        sw.attachQuantities(elemId,
                            isPipe ? "Qto_PipeSegmentBaseQuantities"
                                   : (isTray ? "Qto_CableCarrierSegmentBaseQuantities" : "Qto_DuctSegmentBaseQuantities"),
                            {sw.lengthM("Length", lenM), sw.areaM2("OuterSurfaceArea", girthM * lenM), sw.areaM2("GrossCrossSectionArea", sectionM2)}, salt);
        joinSystem(seg.system, owner, elemId);
        contain(lvl, elemId);
        m_out.mepCount++;
        m_out.flowSegmentCount++;
    }

    for (const AiTwinRoute3d &rt : m_ir.routes3d) {
        if (rt.waypointsMm.size() < 2) continue;
        if (!(rt.isRound() || (rt.widthMm > 0.0 && rt.heightMm > 0.0))) continue;
        const bool isPipe = rt.kind == QLatin1String("pipe") || rt.kind == QLatin1String("conduit");
        const bool isTray = rt.kind == QLatin1String("cable_tray");
        const QString size = rt.isRound() ? QStringLiteral("Ø") + sizeText(rt.diameterMm)
                                          : sizeText(rt.widthMm) + QLatin1Char('x') + sizeText(rt.heightMm);
        const QString objType = isPipe ? QStringLiteral("PipeSegment")
                                       : (isTray ? QStringLiteral("CableCarrierSegment") : QStringLiteral("DuctSegment"));
        for (int s = 1; s < rt.waypointsMm.size(); ++s) {
            const auto &p0 = rt.waypointsMm[s - 1];
            const auto &p1 = rt.waypointsMm[s];
            const double dx = p1[0] - p0[0], dy = p1[1] - p0[1], dz = p1[2] - p0[2];
            const double lenMm = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (lenMm < 1.0) continue;
            const QString segId = QStringLiteral("%1_%2").arg(rt.id).arg(s);
            const QString owner = QStringLiteral("Трасса '%1'").arg(segId);
            BuiltLevel &lvl = m_levels[levelOf(QString(), std::min(p0[2], p1[2]), owner)];
            const Vec3 dir{dx / lenMm, dy / lenMm, dz / lenMm};
            const double horiz = std::hypot(dir[0], dir[1]);
            const Vec3 across = horiz > 1e-9 ? Vec3{-dir[1] / horiz, dir[0] / horiz, 0.0} : Vec3{1.0, 0.0, 0.0};
            const int place = sw.placement(lvl.placementId, sw.axes({p0[0], p0[1], p0[2] - lvl.level.elevationMm}, dir, across));
            const int profile = rt.isRound() ? sw.circle(0.5 * rt.diameterMm) : sw.rectangle(0.0, 0.0, rt.widthMm, rt.heightMm);
            const int shape = sw.sweptShape({sw.extrusion(profile, sw.axes({0.0, 0.0, 0.0}), lenMm)});
            const QString salt = QStringLiteral("rt3d_") + segId;
            const int elemId = sw.element("IFCFLOWSEGMENT", salt, segId + QLatin1Char(' ') + size, objType, place, shape, segId);
            sw.attachPropertySet(elemId, QStringLiteral("Pset_FlowSegmentCommon"), {sw.labelProp(QStringLiteral("Reference"), size)}, salt);
            joinSystem(rt.system, owner, elemId);
            contain(lvl, elemId);
            m_out.mepCount++;
            m_out.flowSegmentCount++;
        }
    }

    for (const AiMepTerminal &term : m_ir.mep.terminals) {
        const QString owner = QStringLiteral("Устройство '%1'").arg(term.id);
        if (!(term.sizeMm[0] > 0.0 && term.sizeMm[1] > 0.0 && term.sizeMm[2] > 0.0)) {
            warn(QStringLiteral("%1 не выгружено: не заданы размеры.").arg(owner));
            continue;
        }
        const double hx = 0.5 * term.sizeMm[0], hy = 0.5 * term.sizeMm[1], hz = 0.5 * term.sizeMm[2];
        BuiltLevel &lvl = m_levels[levelOf(term.level, term.positionMm[2] - hz, owner)];
        const int place = sw.placement(lvl.placementId, sw.axes({term.positionMm[0], term.positionMm[1], term.positionMm[2] - lvl.level.elevationMm}));
        const int shape = sw.sweptShape({sw.box(-hx, -hy, -hz, hx, hy, hz)});
        const QString salt = QStringLiteral("term_") + term.id;
        const int elemId = sw.element("IFCFLOWTERMINAL", salt, term.name.isEmpty() ? term.id : term.name,
                                      term.kind.isEmpty() ? QStringLiteral("FlowTerminal") : term.kind, place, shape, term.id);
        QList<int> props{sw.labelProp(QStringLiteral("Reference"),
                                      sizeText(term.sizeMm[0]) + QLatin1Char('x') + sizeText(term.sizeMm[1]) + QLatin1Char('x') + sizeText(term.sizeMm[2]))};
        if (!systemName(term.system).isEmpty()) props.append(sw.labelProp(QStringLiteral("SystemName"), systemName(term.system)));
        sw.attachPropertySet(elemId, QStringLiteral("Pset_FlowTerminalCommon"), props, salt);
        sw.attachIdentity(elemId, term.material, term.mark.isEmpty() ? term.id : term.mark, salt);
        joinSystem(term.system, owner, elemId);
        contain(lvl, elemId);
        m_out.mepCount++;
        m_out.flowTerminalCount++;
    }

    for (const AiElectricalPanel &panel : m_ir.mep.electricalPanels) {
        const QString owner = QStringLiteral("Щит '%1'").arg(panel.id);
        const QString salt = QStringLiteral("mep_") + panel.id;
        const int wi = m_wallIdx.value(normKey(panel.hostWallId), -1);
        int li = m_levelIdx.value(normKey(panel.level), -1);
        if (li < 0) li = wi >= 0 ? m_walls.at(wi).levelIdx : levelIndex(panel.level, owner);
        BuiltLevel &lvl = m_levels[li];
        int place = 0, shape = 0;
        if (wi >= 0) {
            const BuiltWall &w = m_walls.at(wi);
            const Vec3 along{(w.wall.endMm.xMm - w.wall.startMm.xMm) / w.wall.lengthMm, (w.wall.endMm.yMm - w.wall.startMm.yMm) / w.wall.lengthMm, 0.0};
            const double off = 0.5 * w.thicknessMm + 90.0;
            place = sw.placement(lvl.placementId, sw.axes({w.wall.startMm.xMm + along[0] * panel.offsetMm - along[1] * off,
                                                           w.wall.startMm.yMm + along[1] * panel.offsetMm + along[0] * off, 0.0},
                                                          {0.0, 0.0, 1.0}, along));
            shape = sw.sweptShape({sw.box(-250.0, -90.0, 1100.0, 250.0, 90.0, 1750.0)});
            assume(QStringLiteral("Размеры, высота установки и сторона стены для щитов в модели не заданы: показаны условным габаритом 500x180x650 мм на высоте 1,1 м слева по ходу стены."));
        } else {
            place = sw.placement(lvl.placementId);
            warn(QStringLiteral("%1 выгружен без тела: не указана стена, место установки неизвестно.").arg(owner));
        }
        const QString label = panel.name.trimmed().isEmpty() ? panel.id : panel.name.trimmed();
        const int elemId = sw.element("IFCDISTRIBUTIONELEMENT", salt, QStringLiteral("Щит ") + label, QStringLiteral("ElectricalPanel"), place, shape, panel.id);
        QList<int> props{sw.labelProp(QStringLiteral("Reference"), label), sw.realProp(QStringLiteral("VoltageV"), panel.voltageV)};
        if (!panel.groups.isEmpty()) props.append(sw.realProp(QStringLiteral("InstalledPowerKw"), panel.totalInstalledPowerKw()));
        if (!panel.mainBreaker.trimmed().isEmpty()) props.append(sw.labelProp(QStringLiteral("MainBreaker"), panel.mainBreaker.trimmed()));
        sw.attachPropertySet(elemId, QStringLiteral("Pset_ElectricalPanel"), props, salt);
        if (electrical < 0) {
            electrical = systems.size();
            systems.append({QStringLiteral("electrical"), QStringLiteral("Электроснабжение"), QStringLiteral("electrical"), {}});
        }
        systems[electrical].members.append(elemId);
        contain(lvl, elemId);
        m_out.mepCount++;
    }

    const QString none = QStringLiteral("$");
    for (const SystemCtx &sys : std::as_const(systems)) {
        if (sys.members.isEmpty()) {
            warn(QStringLiteral("Система '%1' не выгружена: в ней нет ни одного элемента.").arg(sys.name));
            continue;
        }
        const QString salt = QStringLiteral("sys_") + sys.id;
        const int sysId = sw.addRoot("IFCSYSTEM", salt, {stepStr(sys.name), none, optStr(sys.kind)});
        sw.addRoot("IFCRELASSIGNSTOGROUP", salt + QStringLiteral("_members"), {none, none, joinRefs(sys.members), QStringLiteral(".PRODUCT."), ref(sysId)});
        sw.addRoot("IFCRELSERVICESBUILDINGS", salt + QStringLiteral("_building"), {none, none, ref(sysId), joinRefs({m_buildingId})});
        m_out.systemCount++;
    }
}

QList<int> IfcCompiler::nodeProperties(const QJsonObject &node, const QString &id, const QString &kind)
{
    QList<int> out{sw.labelProp(QStringLiteral("NodeId"), id)};
    if (!kind.isEmpty()) out.append(sw.labelProp(QStringLiteral("NodeKind"), kind));
    const QJsonObject props = node.value(QStringLiteral("props")).toObject();
    for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
        const QJsonValue v = it.value();
        if (it.key().trimmed().isEmpty() || v.isNull()) continue;
        if (v.isBool()) {
            out.append(sw.boolProp(it.key(), v.toBool()));
        } else if (v.isDouble()) {
            out.append(sw.realProp(it.key(), v.toDouble()));
        } else if (v.isString()) {
            out.append(sw.labelProp(it.key(), v.toString()));
        } else {
            const QJsonDocument doc = v.isArray() ? QJsonDocument(v.toArray()) : QJsonDocument(v.toObject());
            out.append(sw.labelProp(it.key(), QString::fromUtf8(doc.toJson(QJsonDocument::Compact))));
        }
    }
    return out;
}

static bool hasGeometry3d(const QJsonObject &node)
{
    const QJsonValue g = node.value(QStringLiteral("geometry_3d"));
    return !g.isUndefined() && !g.isNull();
}

/// Models of any subject without walls: a node becomes a proxy, with a body when its size is known.
void IfcCompiler::writeNodesWithoutGeometry()
{
    QStringList skipped, noBody, noPosition;
    double cursorX = 0.0;
    for (int i = 0; i < m_ir.nodes.size(); ++i) {
        const QJsonObject node = m_ir.nodes.at(i).toObject();
        if (hasGeometry3d(node)) continue;
        const QString given = node.value(QStringLiteral("id")).toString().trimmed();
        const QString id = given.isEmpty() ? QStringLiteral("NODE_") + QString::number(i + 1) : given;
        if (!m_ir.walls.isEmpty()) {
            skipped.append(id);
            continue;
        }
        const QString kind = node.value(QStringLiteral("kind")).toString().trimmed();
        const QJsonObject props = node.value(QStringLiteral("props")).toObject();
        const QJsonArray bounds = props.value(QStringLiteral("bounds_mm")).toArray();
        const QJsonArray footprint = props.value(QStringLiteral("footprint_mm")).toArray();
        const double w = footprint.size() >= 2 ? footprint.at(0).toDouble() : props.value(QStringLiteral("width_mm")).toDouble();
        const double d = footprint.size() >= 2 ? footprint.at(1).toDouble() : props.value(QStringLiteral("depth_mm")).toDouble();
        const double h = props.value(QStringLiteral("height_mm")).toDouble();
        AiRectMm rect;
        if (bounds.size() >= 4) {
            rect = AiRectMm{std::min(bounds.at(0).toDouble(), bounds.at(2).toDouble()), std::min(bounds.at(1).toDouble(), bounds.at(3).toDouble()),
                            std::max(bounds.at(0).toDouble(), bounds.at(2).toDouble()), std::max(bounds.at(1).toDouble(), bounds.at(3).toDouble())};
        } else if (w > 0.0 && d > 0.0 && h > 0.0) {
            rect = AiRectMm{cursorX, 0.0, cursorX + w, d};
            cursorX += w + 500.0;
            noPosition.append(id);
        }
        const QString levelRef = node.value(QStringLiteral("level")).toString().isEmpty() ? props.value(QStringLiteral("level")).toString()
                                                                                         : node.value(QStringLiteral("level")).toString();
        BuiltLevel &lvl = m_levels[levelIndex(levelRef, QStringLiteral("Узел '%1'").arg(id))];
        const int place = sw.placement(lvl.placementId);
        const bool body = rect.isValid() && h > 0.0;
        const int shape = body ? sw.sweptShape({sw.box(rect.minX, rect.minY, 0.0, rect.maxX, rect.maxY, h)}) : 0;
        if (!body) noBody.append(id);
        const QString title = kind.isEmpty() ? id : id + QStringLiteral(" (") + kind + QLatin1Char(')');
        const QString salt = QStringLiteral("proxy_") + id;
        const int elemId = sw.element("IFCBUILDINGELEMENTPROXY", salt, title, kind.isEmpty() ? QStringLiteral("Component") : kind, place, shape, id,
                                      {QStringLiteral(".ELEMENT.")});
        sw.attachPropertySet(elemId, QStringLiteral("Pset_BuildingElementProxyCommon"),
                             QList<int>{sw.labelProp(QStringLiteral("Reference"), title)} + nodeProperties(node, id, kind), salt);
        if (body) {
            sw.attachQuantities(elemId, "BaseQuantities",
                                {sw.areaM2("GrossArea", rect.areaM2()), sw.volumeM3("GrossVolume", rect.areaM2() * h * 0.001)}, salt);
        }
        contain(lvl, elemId);
        m_out.proxyCount++;
    }
    if (!skipped.isEmpty()) warn(QStringLiteral("Узлы модели без geometry_3d не выгружены: %1.").arg(idList(skipped)));
    if (!noBody.isEmpty()) warn(QStringLiteral("Узлы без размеров выгружены без тела, только со свойствами: %1.").arg(idList(noBody)));
    if (!noPosition.isEmpty()) warn(QStringLiteral("Положение узлов в модели не задано, они расставлены в ряд: %1.").arg(idList(noPosition)));
}

void IfcCompiler::writeSlabs()
{
    for (int i = 0; i < m_levels.size(); ++i) {
        BuiltLevel &lvl = m_levels[i];
        if (!lvl.hasWalls && !lvl.hasRooms && !m_ir.roof.present) continue;
        const double t = lvl.level.slabThicknessMm;
        if (t <= 0.0) {
            warn(QStringLiteral("Уровень '%1': толщина плиты slab_thickness_mm не задана, плита не выгружена.").arg(lvl.level.id));
            continue;
        }
        QList<AiPlanPolygon> edge = lvl.slabEdge;
        if (edge.isEmpty()) { // a storey without a plan of its own, for example a foundation or an attic
            int from = -1;
            for (int k = i - 1; k >= 0 && from < 0; --k) if (!m_levels.at(k).slabEdge.isEmpty()) from = k;
            for (int k = i + 1; k < m_levels.size() && from < 0; ++k) if (!m_levels.at(k).slabEdge.isEmpty()) from = k;
            if (from < 0) {
                warn(QStringLiteral("Уровень '%1': плита не выгружена, в модели нет стен и помещений, по которым виден её контур.").arg(lvl.level.id));
                continue;
            }
            edge = m_levels.at(from).slabEdge;
            assume(QStringLiteral("На уровне '%1' нет стен и помещений: контур плиты взят с уровня '%2'.").arg(lvl.level.id, m_levels.at(from).level.id));
        }

        const QString tag = QStringLiteral("SLAB-") + lvl.level.id;
        const QString salt = QStringLiteral("slab_") + lvl.level.id;
        const int place = sw.placement(lvl.placementId);
        QList<int> items;
        for (const AiPlanPolygon &p : std::as_const(edge)) items.append(sw.prism(p, -t, t));
        const int slabId = sw.element("IFCSLAB", salt, QStringLiteral("Плита перекрытия ") + lvl.level.id, QStringLiteral("FloorSlab"), place,
                                      sw.sweptShape(items), tag, {QStringLiteral(".FLOOR.")});

        // Shafts and stairs pass through the slabs between their lowest and highest storey. A stair that names one storey leads to the next one.
        PlanBox box;
        box.include(edge);
        QList<AiRectMm> cuts;
        for (const AiBuildingShaft &sh : m_ir.shafts) {
            AiRectMm r;
            const QList<int> levels = shaftLevels(sh, m_levelIdx);
            if (levels.isEmpty() || !m_ir.resolveShaftBounds(sh, r, nullptr) || !r.isValid()) continue;
            const int highest = levels.size() == 1 && normKey(sh.kind) == QLatin1String("stair") ? levels.first() + 1 : levels.last();
            if (i <= levels.first() || i > highest) continue;
            const AiRectMm cut{std::max(box.minX, r.minX), std::max(box.minY, r.minY), std::min(box.maxX, r.maxX), std::min(box.maxY, r.maxY)};
            double cutArea = 0.0;
            for (const AiPlanPolygon &p : std::as_const(edge)) cutArea += cut.isValid() ? aiPolygonAreaMm2(aiClippedByRect(p, cut)) : 0.0;
            if (cutArea < 1.0) continue;
            const QString key = QStringLiteral("slabop_") + lvl.level.id + QLatin1Char('_') + sh.id;
            const int opId = sw.element("IFCOPENINGELEMENT", key, QStringLiteral("Проём ") + sh.id + QStringLiteral(" (") + lvl.level.id + QLatin1Char(')'),
                                        QStringLiteral("SlabOpening"), sw.placement(place),
                                        sw.sweptShape({sw.box(cut.minX, cut.minY, -t - 20.0, cut.maxX, cut.maxY, 20.0)}),
                                        QStringLiteral("SLABOP-") + lvl.level.id + QLatin1Char('-') + sh.id, predefined(".OPENING."));
            sw.addRoot("IFCRELVOIDSELEMENT", key + QStringLiteral("_void"), {QStringLiteral("$"), QStringLiteral("$"), ref(slabId), ref(opId)});
            m_out.openingVoidCount++;
            cuts.append(cut);
        }

        double grossMm2 = totalArea(edge), cutMm2 = 0.0, perimeter = 0.0;
        for (const AiPlanPolygon &p : std::as_const(edge)) {
            perimeter += aiPolygonPerimeterMm(p);
            for (const AiRectMm &r : disjointRects(cuts)) cutMm2 += aiPolygonAreaMm2(aiClippedByRect(p, r));
        }
        const double grossM2 = grossMm2 * 1e-6, netM2 = (grossMm2 - cutMm2) * 1e-6, tM = t * 0.001;
        QList<int> q;
        if (edge.size() == 1 && std::abs(grossMm2 - box.area()) < 1.0) { // length and depth make sense for a rectangle only
            const double x = (box.maxX - box.minX) * 0.001, y = (box.maxY - box.minY) * 0.001;
            q = {sw.lengthM("Length", std::max(x, y)), sw.lengthM("Depth", std::min(x, y))};
        }
        q += {sw.lengthM("Width", tM), sw.lengthM("Perimeter", perimeter * 0.001), sw.areaM2("GrossArea", grossM2), sw.areaM2("NetArea", netM2),
              sw.volumeM3("GrossVolume", grossM2 * tM), sw.volumeM3("NetVolume", netM2 * tM)};
        sw.attachQuantities(slabId, "Qto_SlabBaseQuantities", q, salt);
        sw.attachPropertySet(slabId, QStringLiteral("Pset_SlabCommon"), {sw.labelProp(QStringLiteral("Reference"), tag)}, salt);
        sw.attachIdentity(slabId, parameterValue(m_ir, "slab_material").toString(), tag, salt);
        contain(lvl, slabId);
        m_out.slabCount++;
        assume(QStringLiteral("Плиты построены по наружному контуру стен с выносом 100 мм: контур плит в модели не задан."));
    }
}

void IfcCompiler::writeRoof()
{
    const AiBuildingRoof &roof = m_ir.roof;
    int li = m_levels.size() - 1;
    if (!roof.baseLevel.isEmpty()) {
        if (m_levelIdx.contains(normKey(roof.baseLevel))) li = m_levelIdx.value(normKey(roof.baseLevel));
        else warn(QStringLiteral("Крыша: уровня '%1' в модели нет, взят верхний уровень '%2'.").arg(roof.baseLevel, m_levels.at(li).level.id));
    }
    BuiltLevel &lvl = m_levels[li];
    int planFrom = -1;
    for (int k = li; k >= 0 && planFrom < 0; --k) if (!m_levels.at(k).outer.isEmpty()) planFrom = k;
    for (int k = li + 1; k < m_levels.size() && planFrom < 0; ++k) if (!m_levels.at(k).outer.isEmpty()) planFrom = k;
    if (planFrom < 0) {
        warn(QStringLiteral("Крыша не выгружена: в модели нет стен и помещений, по которым виден её контур."));
        return;
    }
    const QList<AiPlanPolygon> &plan = m_levels.at(planFrom).outer;

    const QString type = roof.type.trimmed().isEmpty() ? QStringLiteral("gable") : roof.type.trimmed();
    const QString typeKey = type.toLower();
    const bool isFlat = typeKey == QLatin1String("flat");
    const bool isHip = typeKey == QLatin1String("hip");
    const bool isGable = typeKey == QLatin1String("gable");
    if (roof.type.trimmed().isEmpty()) warn(QStringLiteral("Крыша: тип не указан, построена двускатная."));
    else if (!isFlat && !isHip && !isGable) {
        warn(QStringLiteral("Крыша: тип '%1' не поддерживается (есть flat, gable, hip), построена двускатная.").arg(type));
    }

    PlanBox box;
    box.include(plan);
    const double overhang = std::max(0.0, roof.overhangMm);
    const double x0 = box.minX - overhang, x1 = box.maxX + overhang, y0 = box.minY - overhang, y1 = box.maxY + overhang;
    const double wX = x1 - x0, wY = y1 - y0;
    if (!isFlat && totalArea(plan) < 0.99 * box.area()) {
        warn(QStringLiteral("Крыша: план здания не прямоугольный, скаты построены над его габаритом %1x%2 м.")
                 .arg(QLocale::c().toString(wX * 0.001, 'f', 2), QLocale::c().toString(wY * 0.001, 'f', 2)));
    }

    // The ridge of a hip roof runs along the long side: only then all four slopes are equally steep.
    const QString askedAxis = normKey(roof.ridgeAxis);
    bool ridgeAlongY = askedAxis == QLatin1String("y");
    double ridgeLenMm = isFlat ? 0.0 : (ridgeAlongY ? wY : wX);
    if (isHip) {
        ridgeLenMm = std::abs(wX - wY);
        if (ridgeLenMm <= std::max(10.0, 0.02 * std::min(wX, wY))) {
            ridgeLenMm = 0.0; // an almost square plan: a pyramid with one top
        } else {
            const bool longIsY = wY > wX;
            if (!askedAxis.isEmpty() && longIsY != ridgeAlongY) {
                warn(QStringLiteral("Вальмовая крыша: в модели задан конёк вдоль оси %1, но длинная сторона плана идёт вдоль %2. "
                                    "Конёк построен вдоль длинной стороны, чтобы все скаты имели одинаковый уклон.")
                         .arg(ridgeAlongY ? QStringLiteral("Y") : QStringLiteral("X"), longIsY ? QStringLiteral("Y") : QStringLiteral("X")));
            }
            ridgeAlongY = longIsY;
        }
    }
    const double halfRunMm = 0.5 * (isHip ? std::min(wX, wY) : (ridgeAlongY ? wX : wY));
    const double eaves = lvl.hasWalls ? lvl.topZMm - lvl.level.elevationMm : 0.0; // above the floor of its storey
    const double eavesWorld = lvl.level.elevationMm + eaves;

    double height = 0.0;
    bool thicknessGuessed = false;
    if (roof.ridgeElevationMm > eavesWorld + 1.0) {
        height = roof.ridgeElevationMm - eavesWorld;
    } else {
        if (roof.ridgeElevationMm > 0.0) {
            warn(QStringLiteral("Крыша: отметка конька %1 мм не выше верха стен %2 мм, она не использована.")
                     .arg(sizeText(roof.ridgeElevationMm), sizeText(eavesWorld)));
        }
        if (isFlat) {
            height = parameterValue(m_ir, "roof_thickness_mm").toDouble();
            if (height <= 0.0) {
                height = 200.0;
                thicknessGuessed = true;
                warn(QStringLiteral("Плоская крыша: толщина в модели не задана (параметр roof_thickness_mm), показана плитой 200 мм без объёма."));
            }
        } else if (roof.slopeDeg > 0.0 && roof.slopeDeg < 89.0) {
            height = halfRunMm * std::tan(roof.slopeDeg * kPi / 180.0); // no ridge elevation: from the slope
        }
    }
    if (height <= 0.0) warn(QStringLiteral("Крыша выгружена без тела: не заданы ни отметка конька, ни уклон."));
    const double slopeDeg = isFlat || height <= 0.0 ? 0.0 : std::atan2(height, halfRunMm) * 180.0 / kPi;
    if (slopeDeg > 0.0 && roof.slopeDeg > 0.0 && std::abs(slopeDeg - roof.slopeDeg) > 1.0) {
        warn(QStringLiteral("Крыша: заявленный уклон %1° не согласуется с отметкой конька; по геометрии получается %2°.")
                 .arg(QLocale::c().toString(roof.slopeDeg, 'f', 1), QLocale::c().toString(slopeDeg, 'f', 1)));
    }

    const double h = height * 0.001;
    const double planM2 = wX * wY * 1e-6;
    int shape = 0;
    double volumeM3 = 0.0, areaM2 = planM2;
    if (height <= 0.0) {
        areaM2 = 0.0;
    } else if (isFlat) {
        QList<int> items;
        areaM2 = 0.0;
        for (const AiPlanPolygon &p : plan) {
            // The overhang is the same on all sides, so the outline is moved as a whole
            QList<AiPlanEdge> sides;
            for (int k = 0; k < p.size(); ++k) sides.append({p.at(k), p.at((k + 1) % p.size()), 0.0});
            for (const AiPlanPolygon &edge : aiPlanOutline(sides, overhang).faces) {
                items.append(sw.prism(edge, eaves, height));
                areaM2 += aiPolygonAreaMm2(edge) * 1e-6;
            }
        }
        shape = sw.sweptShape(items);
        volumeM3 = areaM2 * h;
    } else if (isHip) {
        const double zTop = eaves + height, xm = 0.5 * (x0 + x1), ym = 0.5 * (y0 + y1), r = 0.5 * ridgeLenMm;
        Mesh m;
        m.vertices = {{x0, y0, eaves}, {x1, y0, eaves}, {x1, y1, eaves}, {x0, y1, eaves}}; // counter-clockwise from above
        QList<QList<int>> faces; // the bottom and exactly four slopes
        if (r <= 0.0) {
            m.vertices.append({xm, ym, zTop});
            faces = {{0, 3, 2, 1}, {0, 1, 4}, {1, 2, 4}, {2, 3, 4}, {3, 0, 4}};
        } else if (!ridgeAlongY) {
            m.vertices += {{xm - r, ym, zTop}, {xm + r, ym, zTop}};
            faces = {{0, 3, 2, 1}, {0, 1, 5, 4}, {2, 3, 4, 5}, {3, 0, 4}, {1, 2, 5}};
        } else {
            m.vertices += {{xm, ym - r, zTop}, {xm, ym + r, zTop}};
            faces = {{0, 3, 2, 1}, {1, 2, 5, 4}, {3, 0, 4, 5}, {0, 1, 4}, {2, 3, 5}};
        }
        for (const QList<int> &f : std::as_const(faces)) {
            for (int k = 1; k + 1 < f.size(); ++k) m.triangles.append({f.at(0), f.at(k), f.at(k + 1)});
        }
        m.closed = true;
        shape = sw.shape({sw.representation(sw.meshRepresentationType(m), {sw.mesh(m)})});
        const double alongM = (ridgeAlongY ? wY : wX) * 0.001, acrossM = (ridgeAlongY ? wX : wY) * 0.001, ridgeM = ridgeLenMm * 0.001;
        volumeM3 = h / 6.0 * std::min(wX, wY) * 0.001 * (2.0 * std::max(wX, wY) * 0.001 + ridgeM);
        areaM2 = (alongM + ridgeM) * std::hypot(0.5 * acrossM, h) + acrossM * std::hypot(0.5 * (alongM - ridgeM), h);
    } else {
        const int prof = sw.polygonProfile(ridgeAlongY ? AiPlanPolygon{{-x1, 0.0}, {-x0, 0.0}, {-0.5 * (x0 + x1), height}}
                                                       : AiPlanPolygon{{y0, 0.0}, {y1, 0.0}, {0.5 * (y0 + y1), height}});
        const int axes = ridgeAlongY ? sw.axes({0.0, y0, eaves}, {0.0, 1.0, 0.0}, {-1.0, 0.0, 0.0})
                                     : sw.axes({x0, 0.0, eaves}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0});
        shape = sw.sweptShape({sw.extrusion(prof, axes, ridgeLenMm)});
        volumeM3 = 0.5 * planM2 * h;
        areaM2 = 2.0 * ridgeLenMm * std::hypot(halfRunMm, height) * 1e-6;
    }
    if (!isFlat && height > 0.0) {
        assume(QStringLiteral("Скатная крыша выгружена сплошным телом под скатами: её объём включает чердак, это не расход материала."));
    }

    const QString salt = QStringLiteral("roof");
    const QString shapeType = isFlat ? QStringLiteral(".FLAT_ROOF.")
                                     : (isHip ? QStringLiteral(".HIP_ROOF.") : (isGable ? QStringLiteral(".GABLE_ROOF.") : QStringLiteral(".NOTDEFINED.")));
    const int roofId = sw.element("IFCROOF", salt, QStringLiteral("Крыша (") + type + QLatin1Char(')'), type, sw.placement(lvl.placementId), shape,
                                  QStringLiteral("ROOF-1"), {shapeType});
    QList<int> props{sw.labelProp(QStringLiteral("Reference"), type), sw.boolProp(QStringLiteral("IsExternal"), true)};
    if (roof.slopeDeg > 0.0) props.append(sw.realProp(QStringLiteral("SlopeDeg"), roof.slopeDeg));
    if (height > 0.0 && !isFlat) {
        props += {sw.realProp(QStringLiteral("GeometrySlopeDeg"), slopeDeg), sw.realProp(QStringLiteral("RidgeElevationMm"), eavesWorld + height),
                  sw.realProp(QStringLiteral("RidgeLengthMm"), ridgeLenMm),
                  sw.labelProp(QStringLiteral("RidgeAxis"), ridgeAlongY ? QStringLiteral("y") : QStringLiteral("x"))};
    }
    sw.attachPropertySet(roofId, QStringLiteral("Pset_RoofCommon"), props, salt);
    if (height > 0.0) {
        // The area is the sum of the slopes, not the projection on the plan.
        QList<int> q{sw.areaM2("ProjectedArea", isFlat ? areaM2 : planM2), sw.areaM2("GrossArea", areaM2), sw.areaM2("NetArea", areaM2)};
        if (!thicknessGuessed) q.append(sw.volumeM3("NetVolume", volumeM3));
        sw.attachQuantities(roofId, "Qto_RoofBaseQuantities", q, salt);
    }
    sw.attachIdentity(roofId, parameterValue(m_ir, "roof_material").toString(), QStringLiteral("ROOF-1"), salt);
    contain(lvl, roofId);
    m_out.roofCount++;
}

/// Attributes after Tag for a class named by a node. false: the schema has no such class, or it needs data a node does not have.
static bool nodeClassAttributes(const QString &schema, const QString &cls, QStringList &own)
{
    const int count = aiIfcAttributeCount(schema, cls);
    if (!aiIfcIsElement(cls) || count < 8) return false;
    const bool ifc2x3 = schema == QLatin1String("IFC2X3");
    own = QStringList(count - 8, QStringLiteral("$"));
    if (cls == QLatin1String("IFCBUILDINGELEMENTPROXY")) {
        own[0] = ifc2x3 ? QStringLiteral(".ELEMENT.") : QStringLiteral(".USERDEFINED.");
    } else if (ifc2x3) { // attributes that are optional since IFC4
        if (cls.startsWith(QLatin1String("IFCREINFORCING")) || cls.startsWith(QLatin1String("IFCTENDON"))) return false;
        static const QSet<QString> first = {QStringLiteral("IFCFOOTING"), QStringLiteral("IFCPILE"), QStringLiteral("IFCRAMP"), QStringLiteral("IFCROOF"),
                                            QStringLiteral("IFCSTAIR"), QStringLiteral("IFCELECTRICDISTRIBUTIONPOINT")};
        if (first.contains(cls)) own[0] = QStringLiteral(".NOTDEFINED.");
        if (cls == QLatin1String("IFCELEMENTASSEMBLY")) own[1] = QStringLiteral(".NOTDEFINED.");
    }
    return true;
}

/// Bodies given in nodes[].geometry_3d: extrude_polygon, box, cylinder, mesh.
void IfcCompiler::writeNodesWithGeometry()
{
    QStringList openMeshes;
    for (int ni = 0; ni < m_ir.nodes.size(); ++ni) {
        const QJsonObject node = m_ir.nodes.at(ni).toObject();
        if (!hasGeometry3d(node)) continue;
        const QString given = node.value(QStringLiteral("id")).toString().trimmed();
        const QString id = given.isEmpty() ? QStringLiteral("NODE_") + QString::number(ni + 1) : given;
        const QString owner = QStringLiteral("Узел '%1'").arg(id);

        const QJsonValue geom = node.value(QStringLiteral("geometry_3d"));
        const QJsonArray specs = geom.isArray() ? geom.toArray() : QJsonArray{geom};
        QList<int> solids;
        QList<Mesh> meshes;
        QStringList kinds, bad;
        for (int gi = 0; gi < specs.size(); ++gi) {
            const QJsonObject gs = specs.at(gi).toObject();
            const QString kind = gs.value(QStringLiteral("kind")).toString().trimmed().toLower();
            const Vec3 origin = readVec3(gs.value(QStringLiteral("origin_mm")), {0.0, 0.0, 0.0});
            Vec3 axis = readVec3(gs.value(QStringLiteral("axis_z")), {0.0, 0.0, 1.0});
            if (norm(axis) < 1e-9) axis = {0.0, 0.0, 1.0};
            const double depth = gs.value(QStringLiteral("depth_mm")).toDouble();
            QString problem;
            if (kind == QLatin1String("extrude_polygon")) {
                AiPlanPolygon poly;
                for (const QJsonValue &pv : gs.value(QStringLiteral("polygon")).toArray()) {
                    const QJsonArray p = pv.toArray();
                    if (p.size() >= 2) poly.append({p.at(0).toDouble(), p.at(1).toDouble()});
                }
                poly = aiSimplifiedPolygon(poly);
                if (poly.isEmpty() || depth <= 0.0) {
                    problem = QStringLiteral("нужны polygon не менее чем из 3 точек и depth_mm > 0");
                } else {
                    if (!aiPolygonIsSimple(poly)) warn(QStringLiteral("%1: контур выдавливания пересекает сам себя, объём тела неверен.").arg(owner));
                    const Vec3 x = referenceAxis(axis, readVec3(gs.value(QStringLiteral("axis_x")), {0.0, 0.0, 0.0}));
                    solids.append(sw.extrusion(sw.polygonProfile(poly), sw.axes(origin, axis, x), depth));
                }
            } else if (kind == QLatin1String("box")) {
                Vec3 lo = readVec3(gs.value(QStringLiteral("min_mm")), {0.0, 0.0, 0.0}), hi = readVec3(gs.value(QStringLiteral("max_mm")), {0.0, 0.0, 0.0});
                if (gs.value(QStringLiteral("min_mm")).toArray().size() < 3 || gs.value(QStringLiteral("max_mm")).toArray().size() < 3) {
                    const Vec3 size = readVec3(gs.value(QStringLiteral("size_mm")), {0.0, 0.0, 0.0});
                    lo = origin;
                    hi = {origin[0] + size[0], origin[1] + size[1], origin[2] + size[2]};
                }
                if (hi[0] > lo[0] && hi[1] > lo[1] && hi[2] > lo[2]) solids.append(sw.box(lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]));
                else problem = QStringLiteral("размеры ящика должны быть больше нуля");
            } else if (kind == QLatin1String("cylinder")) {
                const double radius = gs.value(QStringLiteral("radius_mm")).toDouble();
                if (radius > 0.0 && depth > 0.0) solids.append(sw.extrusion(sw.circle(radius), sw.axes(origin, axis, referenceAxis(axis)), depth));
                else problem = QStringLiteral("нужны radius_mm > 0 и depth_mm > 0");
            } else if (kind == QLatin1String("mesh")) {
                Mesh m;
                for (const QJsonValue &v : gs.value(QStringLiteral("vertices_mm")).toArray()) m.vertices.append(readVec3(v, {0.0, 0.0, 0.0}));
                int badFaces = 0;
                for (const QJsonValue &fv : gs.value(QStringLiteral("faces")).toArray()) {
                    QList<int> face;
                    bool ok = true;
                    for (const QJsonValue &iv : fv.toArray()) {
                        face.append(iv.toInt(-1));
                        ok = ok && face.last() >= 0 && face.last() < m.vertices.size();
                    }
                    if (ok && face.size() >= 3) appendFace(m, face);
                    else ++badFaces;
                }
                if (badFaces) warn(QStringLiteral("%1: пропущены грани сетки с неверными номерами вершин: %2 шт.").arg(owner, QString::number(badFaces)));
                orientMesh(m);
                if (m.triangles.isEmpty()) problem = QStringLiteral("в сетке нет ни одной грани");
                else meshes.append(m);
            } else {
                problem = QStringLiteral("вид тела '%1' не поддерживается (есть extrude_polygon, box, cylinder, mesh)").arg(kind);
            }
            if (problem.isEmpty()) kinds.append(kind);
            else bad.append(problem);
        }
        if (!bad.isEmpty()) {
            warn((solids.isEmpty() && meshes.isEmpty() ? QStringLiteral("%1 не выгружен: %2.") : QStringLiteral("%1 выгружен не полностью: %2."))
                     .arg(owner, bad.join(QStringLiteral("; "))));
        }
        if (solids.isEmpty() && meshes.isEmpty()) {
            if (bad.isEmpty()) warn(QStringLiteral("%1 не выгружен: geometry_3d пуст.").arg(owner));
            continue;
        }

        // Readers often take the first body representation only, so solids of different kinds go into one.
        QList<int> reps, meshItems;
        QString meshType;
        for (const Mesh &m : std::as_const(meshes)) {
            if (!m.closed) openMeshes.append(id);
            if (!solids.isEmpty() && m.closed) {
                solids.append(sw.closedMeshAsBrep(m));
                meshType = QStringLiteral("SolidModel");
            }
        }
        if (!solids.isEmpty()) reps.append(sw.representation(meshType.isEmpty() ? QStringLiteral("SweptSolid") : meshType, solids));
        QMap<QString, QList<int>> byType;
        for (const Mesh &m : std::as_const(meshes)) {
            if (solids.isEmpty() || !m.closed) byType[sw.meshRepresentationType(m)].append(sw.mesh(m));
        }
        for (auto it = byType.constBegin(); it != byType.constEnd(); ++it) reps.append(sw.representation(it.key(), it.value()));
        const int shape = sw.shape(reps);

        const QString kindGiven = node.value(QStringLiteral("kind")).toString().trimmed();
        const QString kind = kindGiven.isEmpty() ? QStringLiteral("generic") : kindGiven;
        const QString nameGiven = node.value(QStringLiteral("name")).toString().trimmed();
        const QString material = node.value(QStringLiteral("material")).toString().trimmed();
        QString cls = node.value(QStringLiteral("ifc_class")).toString().trimmed().toUpper();
        QStringList own;
        if (cls.isEmpty() || !nodeClassAttributes(m_schema, cls, own)) {
            if (!cls.isEmpty()) {
                warn(QStringLiteral("%1: класс %2 нельзя записать в схеме %3, выгружен как IfcBuildingElementProxy.").arg(owner, cls, m_schema));
            }
            cls = QStringLiteral("IFCBUILDINGELEMENTPROXY");
            nodeClassAttributes(m_schema, cls, own);
        }

        BuiltLevel &lvl = m_levels[levelIndex(node.value(QStringLiteral("level")).toString(), owner)];
        const QString salt = QStringLiteral("node_") + id;
        const int elemId = sw.element(cls.toLatin1().constData(), salt, nameGiven.isEmpty() ? id : nameGiven, kind, sw.placement(lvl.placementId), shape, id, own);
        kinds.removeDuplicates();
        QList<int> props = nodeProperties(node, id, kind);
        props.append(sw.labelProp(QStringLiteral("GeometryKind"), kinds.join(QLatin1Char(','))));
        sw.attachPropertySet(elemId, QStringLiteral("Pset_GenericElementCommon"), props, salt);
        sw.attachIdentity(elemId, material, QString(), salt);
        contain(lvl, elemId);
        (cls == QLatin1String("IFCROOF") ? m_out.roofCount : m_out.proxyCount)++;
        if (cls == QLatin1String("IFCFOOTING")) { m_out.footingCount++; m_out.structuralCount++; }
        else if (cls == QLatin1String("IFCCOLUMN")) { m_out.columnCount++; m_out.structuralCount++; }
        else if (cls == QLatin1String("IFCBEAM")) { m_out.beamCount++; m_out.structuralCount++; }
        else if (cls == QLatin1String("IFCSLAB")) { m_out.slabCount++; m_out.structuralCount++; }
        else if (cls == QLatin1String("IFCMEMBER")) { m_out.memberCount++; m_out.structuralCount++; }
    }
    openMeshes.removeDuplicates();
    if (!openMeshes.isEmpty()) {
        warn(QStringLiteral("Сетки не замкнуты и выгружены как поверхности, объёма у них нет: %1.").arg(idList(openMeshes)));
    }
}

void IfcCompiler::writeStructural()
{
    if (m_ir.structural.isEmpty()) return;

    auto findLevelIdx = [&](const QString &lvlRef, double zMm) -> int {
        const int idx = m_levelIdx.value(normKey(lvlRef), -1);
        if (idx >= 0) return idx;
        int best = 0;
        for (int i = 0; i < m_levels.size(); ++i) {
            if (m_levels.at(i).level.elevationMm <= zMm + 1.0) best = i;
        }
        return best;
    };

    auto emitBox = [&](const AiStructuralBoxItem &it, const char *ifcClass, const char *objType, const char *psetName, int &counter) {
        if (it.sizeMm[0] <= 0.0 || it.sizeMm[1] <= 0.0 || it.sizeMm[2] <= 0.0) return;
        const double x0 = it.isOriginCorner ? it.positionMm[0] : (it.positionMm[0] - 0.5 * it.sizeMm[0]);
        const double y0 = it.isOriginCorner ? it.positionMm[1] : (it.positionMm[1] - 0.5 * it.sizeMm[1]);
        const double z0 = it.positionMm[2];
        BuiltLevel &lvl = m_levels[findLevelIdx(it.level, z0)];
        const int place = sw.placement(lvl.placementId, sw.axes({x0, y0, z0 - lvl.level.elevationMm}));
        const int shape = sw.sweptShape({sw.box(0.0, 0.0, 0.0, it.sizeMm[0], it.sizeMm[1], it.sizeMm[2])});
        const QString salt = QStringLiteral("struct_") + QLatin1String(ifcClass) + QLatin1Char('_') + it.id;
        QStringList own;
        nodeClassAttributes(m_schema, QLatin1String(ifcClass), own);
        const int elemId = sw.element(ifcClass, salt, it.name.isEmpty() ? it.id : it.name, QLatin1String(objType), place, shape, it.id, own);
        sw.attachPropertySet(elemId, QLatin1String(psetName), {sw.labelProp(QStringLiteral("Reference"), it.id), sw.boolProp(QStringLiteral("LoadBearing"), true)}, salt);
        sw.attachIdentity(elemId, it.material, it.id, salt);
        contain(lvl, elemId);
        ++counter;
        ++m_out.structuralCount;
    };

    auto emitLinear = [&](const AiStructuralLinearItem &it, const char *ifcClass, const char *objType, const char *psetName, int &counter) {
        const double lenMm = it.lengthMm();
        if (lenMm < 1.0 || it.widthMm <= 0.0 || it.heightMm <= 0.0) return;
        BuiltLevel &lvl = m_levels[findLevelIdx(it.level, std::min(it.startMm[2], it.endMm[2]))];
        const Vec3 dir{(it.endMm[0] - it.startMm[0]) / lenMm, (it.endMm[1] - it.startMm[1]) / lenMm, (it.endMm[2] - it.startMm[2]) / lenMm};
        const double horiz = std::hypot(dir[0], dir[1]);
        const Vec3 across = horiz > 1e-9 ? Vec3{-dir[1] / horiz, dir[0] / horiz, 0.0} : Vec3{1.0, 0.0, 0.0};
        const int place = sw.placement(lvl.placementId, sw.axes({it.startMm[0], it.startMm[1], it.startMm[2] - lvl.level.elevationMm}, dir, across));
        const int profile = sw.rectangle(0.0, 0.0, it.widthMm, it.heightMm);
        const int shape = sw.sweptShape({sw.extrusion(profile, sw.axes({0.0, 0.0, 0.0}), lenMm)});
        const QString salt = QStringLiteral("struct_") + QLatin1String(ifcClass) + QLatin1Char('_') + it.id;
        QStringList own;
        nodeClassAttributes(m_schema, QLatin1String(ifcClass), own);
        const int elemId = sw.element(ifcClass, salt, it.name.isEmpty() ? it.id : it.name, QLatin1String(objType), place, shape, it.id, own);
        sw.attachPropertySet(elemId, QLatin1String(psetName), {sw.labelProp(QStringLiteral("Reference"), it.id), sw.boolProp(QStringLiteral("LoadBearing"), true)}, salt);
        sw.attachIdentity(elemId, it.material, it.id, salt);
        contain(lvl, elemId);
        ++counter;
        ++m_out.structuralCount;
    };

    for (const AiStructuralBoxItem &it : m_ir.structural.footings) emitBox(it, "IFCFOOTING", "Footing", "Pset_FootingCommon", m_out.footingCount);
    for (const AiStructuralBoxItem &it : m_ir.structural.columns) emitBox(it, "IFCCOLUMN", "Column", "Pset_ColumnCommon", m_out.columnCount);
    for (const AiStructuralLinearItem &it : m_ir.structural.beams) emitLinear(it, "IFCBEAM", "Beam", "Pset_BeamCommon", m_out.beamCount);
    for (const AiStructuralBoxItem &it : m_ir.structural.slabs) emitBox(it, "IFCSLAB", "Slab", "Pset_SlabCommon", m_out.slabCount);
    for (const AiStructuralLinearItem &it : m_ir.structural.members) emitLinear(it, "IFCMEMBER", "Member", "Pset_MemberCommon", m_out.memberCount);
}

void IfcCompiler::writeContainment()
{
    const QString none = QStringLiteral("$");
    for (const BuiltLevel &lvl : std::as_const(m_levels)) {
        if (!lvl.spaceIds.isEmpty()) {
            sw.addRoot("IFCRELAGGREGATES", QStringLiteral("agg_spaces_") + lvl.level.id, {none, none, ref(lvl.storeyId), joinRefs(lvl.spaceIds)});
        }
        if (!lvl.containedIds.isEmpty()) {
            sw.addRoot("IFCRELCONTAINEDINSPATIALSTRUCTURE", QStringLiteral("contain_") + lvl.level.id,
                       {none, none, joinRefs(lvl.containedIds), ref(lvl.storeyId)});
        }
    }
    sw.writeMaterials();
}

bool IfcCompiler::run()
{
    if (!prepareLevels()) return false;
    writeHeaderObjects();
    writeLevels();
    if (!resolveWalls()) return false;
    findOutlines();
    writeWalls();
    if (m_opts.includeOpenings) writeOpenings();
    writeWallQuantities();
    if (m_opts.includeSpaces) writeRooms();
    writeShafts();
    if (m_opts.includeMep) writeMep();
    writeStructural();
    writeNodesWithoutGeometry();
    if (m_opts.includeSlabsAndRoof) {
        writeSlabs();
        if (m_ir.roof.present) writeRoof();
    }
    writeNodesWithGeometry();
    writeContainment();
    m_out.storeyCount = m_levels.size();
    return true;
}

} // namespace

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

    const QString schema = opts.schema.trimmed().isEmpty() ? QStringLiteral("IFC4") : opts.schema.trimmed().toUpper();
    if (schema != QLatin1String("IFC4") && schema != QLatin1String("IFC2X3")) {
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
                            .arg(QString::number(val.errors.size()), errs.join(QStringLiteral("; ")));
            return false;
        }
    }

    out.irSha256 = ir.computeModelSha256();
    out.schema = schema;
    out.outputPath = QDir::cleanPath(QFileInfo(outPath).absoluteFilePath());

    IfcCompiler compiler(ir, opts, schema, out);
    if (!compiler.run()) return false;

    const QString author = opts.author.trimmed().isEmpty() ? QStringLiteral("AiCore") : opts.author.trimmed();
    const QString org = opts.organization.trimmed().isEmpty() ? QStringLiteral("EngiCore") : opts.organization.trimmed();
    const QString view = schema == QLatin1String("IFC2X3") ? QStringLiteral("CoordinationView_V2.0") : QStringLiteral("ReferenceView_V1.2");
    QStringList doc;
    doc << QStringLiteral("ISO-10303-21;");
    doc << QStringLiteral("HEADER;");
    doc << QStringLiteral("FILE_DESCRIPTION(('ViewDefinition [") + view + QStringLiteral("]'),'2;1');");
    doc << QStringLiteral("FILE_NAME(") + stepStr(QFileInfo(out.outputPath).fileName()) + QStringLiteral(",'2026-01-01T00:00:00',(") + stepStr(author) +
               QStringLiteral("),(") + stepStr(org) + QStringLiteral("),'AiCore IfcBuilder','AiCore 1.0','');");
    doc << QStringLiteral("FILE_SCHEMA((") + stepStr(schema) + QStringLiteral("));");
    doc << QStringLiteral("ENDSEC;");
    doc << QStringLiteral("DATA;");
    doc << compiler.writer().lines();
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
    if (sf.write(payload) != payload.size() || !AiFileBoundaryPolicy::commitChecked(sf)) {
        out.error = QStringLiteral("Ошибка записи IFC файла '%1': %2")
                        .arg(out.outputPath, sf.errorString());
        return false;
    }

    out.stepEntityCount = compiler.writer().lines().size();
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
