// Independent audit of the IFC / BIM / BCF engines.
// Expected values come from hand calculation on simple solids; every fixture below was also opened with
// IfcOpenShell 0.9 (geometry kernel OpenCascade), see audit_ifc_reference.py. No expected value comes from AiCore.
// Set AUDIT_IFC_DUMP=<dir> to keep the fixtures and exported files for that script.
#include <QtTest>

#include "AiBimEngine.h"
#include "AiOoxmlArchive.h"
#include "engineering/AiBcfIssueExporter.h"
#include "engineering/AiIfc3dSceneRenderer.h"
#include "engineering/AiIfc2dSlicer.h"
#include "engineering/AiIfcBuilder.h"
#include "engineering/AiIfcGeometryProvider.h"
#include "engineering/AiIfcModelIndex.h"
#include "engineering/AiIfcRevisionDiffer.h"
#include "engineering/AiSpatialClashEngine.h"
#include "twin/AiBuildingIr.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <cmath>

#ifdef Q_OS_UNIX
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

constexpr double kPi = 3.14159265358979323846;

QString n(double v)
{
    QString s = QString::number(v, 'f', 9);
    while (s.endsWith(QLatin1Char('0'))) s.chop(1);
    return s;
}
QString ref(int id) { return id > 0 ? QStringLiteral("#%1").arg(id) : QStringLiteral("$"); }
QString refs(const QList<int> &ids)
{
    QStringList p;
    for (int i : ids) p << ref(i);
    return QLatin1Char('(') + p.join(QLatin1Char(',')) + QLatin1Char(')');
}

enum class Unit { Mm, M, Cm, Foot, Inch };

/// Minimal IFC writer. Coordinates are given in the project unit.
struct Model
{
    QString schema;
    QStringList lines;
    int next = 1;
    int guidSeq = 0;
    int ctx = 0, project = 0, site = 0, building = 0, storey = 0;
    int sitePl = 0, buildingPl = 0, storeyPl = 0;
    QString tail; // extra raw text placed before ENDSEC

    explicit Model(Unit u = Unit::M, const QString &sch = QStringLiteral("IFC4"), int firstId = 1,
                   double storeyZ = 0.0, const QString &storeyElev = QStringLiteral("0."))
        : schema(sch), next(firstId)
    {
        int len = 0;
        if (u == Unit::Mm) len = add("IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.)");
        else if (u == Unit::Cm) len = add("IFCSIUNIT(*,.LENGTHUNIT.,.CENTI.,.METRE.)");
        else if (u == Unit::M) len = add("IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.)");
        else {
            const int m = add("IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.)");
            const int mu = add(QStringLiteral("IFCMEASUREWITHUNIT(IFCRATIOMEASURE(%1),#%2)")
                                   .arg(u == Unit::Foot ? "0.3048" : "0.0254").arg(m));
            const int d = add("IFCDIMENSIONALEXPONENTS(1,0,0,0,0,0,0)");
            len = add(QStringLiteral("IFCCONVERSIONBASEDUNIT(#%1,.LENGTHUNIT.,'%2',#%3)")
                          .arg(d).arg(u == Unit::Foot ? "FOOT" : "INCH").arg(mu));
        }
        QList<int> units{len};
        if (u == Unit::Foot || u == Unit::Inch) {
            // Areas and volumes of such models are in square / cubic feet.
            const int m2 = add("IFCSIUNIT(*,.AREAUNIT.,$,.SQUARE_METRE.)");
            const int m2u = add(QStringLiteral("IFCMEASUREWITHUNIT(IFCRATIOMEASURE(0.09290304),#%1)").arg(m2));
            const int d2 = add("IFCDIMENSIONALEXPONENTS(2,0,0,0,0,0,0)");
            units << add(QStringLiteral("IFCCONVERSIONBASEDUNIT(#%1,.AREAUNIT.,'SQUARE FOOT',#%2)").arg(d2).arg(m2u));
            const int m3 = add("IFCSIUNIT(*,.VOLUMEUNIT.,$,.CUBIC_METRE.)");
            const int m3u = add(QStringLiteral("IFCMEASUREWITHUNIT(IFCRATIOMEASURE(0.028316846592),#%1)").arg(m3));
            const int d3 = add("IFCDIMENSIONALEXPONENTS(3,0,0,0,0,0,0)");
            units << add(QStringLiteral("IFCCONVERSIONBASEDUNIT(#%1,.VOLUMEUNIT.,'CUBIC FOOT',#%2)").arg(d3).arg(m3u));
        } else {
            units << add("IFCSIUNIT(*,.AREAUNIT.,$,.SQUARE_METRE.)") << add("IFCSIUNIT(*,.VOLUMEUNIT.,$,.CUBIC_METRE.)");
        }
        units << add("IFCSIUNIT(*,.PLANEANGLEUNIT.,$,.RADIAN.)");
        const int ua = add(QStringLiteral("IFCUNITASSIGNMENT(%1)").arg(refs(units)));
        ctx = add(QStringLiteral("IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-05,%1,$)").arg(ref(axis3(0, 0, 0))));
        int oh = 0;
        if (schema == QLatin1String("IFC2X3")) {
            const int p = add("IFCPERSON($,'A',$,$,$,$,$,$)");
            const int o = add("IFCORGANIZATION($,'A',$,$,$)");
            const int po = add(QStringLiteral("IFCPERSONANDORGANIZATION(#%1,#%2,$)").arg(p).arg(o));
            const int ap = add(QStringLiteral("IFCAPPLICATION(#%1,'1','Audit','Audit')").arg(o));
            oh = add(QStringLiteral("IFCOWNERHISTORY(#%1,#%2,$,.ADDED.,$,$,$,1700000000)").arg(po).arg(ap));
        }
        owner = oh;
        project = add(QStringLiteral("IFCPROJECT(%1,%2,'P',$,$,$,$,(#%3),#%4)").arg(guid(), ref(oh)).arg(ctx).arg(ua));
        sitePl = place(0, axis3(0, 0, 0));
        site = add(QStringLiteral("IFCSITE(%1,%2,'Site',$,$,%3,$,$,.ELEMENT.,$,$,$,$,$)").arg(guid(), ref(oh), ref(sitePl)));
        buildingPl = place(sitePl, axis3(0, 0, 0));
        building = add(QStringLiteral("IFCBUILDING(%1,%2,'B',$,$,%3,$,$,.ELEMENT.,$,$,$)").arg(guid(), ref(oh), ref(buildingPl)));
        storey = addStorey(QStringLiteral("L1"), storeyZ, storeyElev, &storeyPl);
        aggregate(project, {site});
        aggregate(site, {building});
        aggregate(building, {storey});
    }
    int owner = 0;

    int add(const QString &body)
    {
        lines << QStringLiteral("#%1=%2;").arg(next).arg(body);
        return next++;
    }
    QString guid() { return QStringLiteral("'0%1'").arg(++guidSeq, 21, 10, QLatin1Char('0')); }
    int pt(double x, double y, double z) { return add(QStringLiteral("IFCCARTESIANPOINT((%1,%2,%3))").arg(n(x), n(y), n(z))); }
    int pt2(double x, double y) { return add(QStringLiteral("IFCCARTESIANPOINT((%1,%2))").arg(n(x), n(y))); }
    int dir(double x, double y, double z) { return add(QStringLiteral("IFCDIRECTION((%1,%2,%3))").arg(n(x), n(y), n(z))); }
    int axis3(double x, double y, double z) { return add(QStringLiteral("IFCAXIS2PLACEMENT3D(%1,$,$)").arg(ref(pt(x, y, z)))); }
    int axis3(double x, double y, double z, AiVec3d zd, AiVec3d xd)
    {
        const int p = pt(x, y, z), a = dir(zd.x, zd.y, zd.z), b = dir(xd.x, xd.y, xd.z);
        return add(QStringLiteral("IFCAXIS2PLACEMENT3D(#%1,#%2,#%3)").arg(p).arg(a).arg(b));
    }
    int rotZ(double x, double y, double z, double deg)
    {
        const double a = deg * kPi / 180.0;
        return axis3(x, y, z, {0, 0, 1}, {std::cos(a), std::sin(a), 0});
    }
    int place(int parent, int axis) { return add(QStringLiteral("IFCLOCALPLACEMENT(%1,%2)").arg(ref(parent), ref(axis))); }
    int addStorey(const QString &name, double z, const QString &elev, int *plOut)
    {
        *plOut = place(buildingPl, axis3(0, 0, z));
        return add(QStringLiteral("IFCBUILDINGSTOREY(%1,%2,'%3',$,$,%4,$,$,.ELEMENT.,%5)")
                       .arg(guid(), ref(owner), name, ref(*plOut), elev));
    }
    void aggregate(int parent, const QList<int> &kids)
    {
        add(QStringLiteral("IFCRELAGGREGATES(%1,%2,$,$,#%3,%4)").arg(guid(), ref(owner)).arg(parent).arg(refs(kids)));
    }
    void contain(const QList<int> &els, int inStorey = 0)
    {
        add(QStringLiteral("IFCRELCONTAINEDINSPATIALSTRUCTURE(%1,%2,$,$,%3,#%4)")
                .arg(guid(), ref(owner), refs(els)).arg(inStorey > 0 ? inStorey : storey));
    }
    /// Rectangle [x0,x1]x[y0,y1]
    int rect(double x0, double y0, double x1, double y1)
    {
        const int a = add(QStringLiteral("IFCAXIS2PLACEMENT2D(%1,$)").arg(ref(pt2((x0 + x1) / 2, (y0 + y1) / 2))));
        return add(QStringLiteral("IFCRECTANGLEPROFILEDEF(.AREA.,$,#%1,%2,%3)").arg(a).arg(n(x1 - x0), n(y1 - y0)));
    }
    int circle(double r)
    {
        const int a = add(QStringLiteral("IFCAXIS2PLACEMENT2D(%1,$)").arg(ref(pt2(0, 0))));
        return add(QStringLiteral("IFCCIRCLEPROFILEDEF(.AREA.,$,#%1,%2)").arg(a).arg(n(r)));
    }
    int polyline(const QList<QPair<double, double>> &p)
    {
        QList<int> ids;
        for (const auto &q : p) ids << pt2(q.first, q.second);
        ids << ids.first();
        return add(QStringLiteral("IFCPOLYLINE(%1)").arg(refs(ids)));
    }
    int polyProfile(const QList<QPair<double, double>> &p)
    {
        return add(QStringLiteral("IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,$,%1)").arg(ref(polyline(p))));
    }
    int extrude(int prof, double depth, AiVec3d d = {0, 0, 1}, double z = 0.0, int axis = 0)
    {
        const int a = axis > 0 ? axis : axis3(0, 0, z);
        const int dd = dir(d.x, d.y, d.z);
        return add(QStringLiteral("IFCEXTRUDEDAREASOLID(#%1,#%2,#%3,%4)").arg(prof).arg(a).arg(dd).arg(n(depth)));
    }
    int box(double x0, double y0, double z0, double x1, double y1, double z1)
    {
        return extrude(rect(x0, y0, x1, y1), z1 - z0, {0, 0, 1}, z0);
    }
    int shapeRep(const QList<int> &items, const char *type = "SweptSolid")
    {
        return add(QStringLiteral("IFCSHAPEREPRESENTATION(#%1,'Body','%2',%3)").arg(ctx).arg(type).arg(refs(items)));
    }
    int shape(const QList<int> &items, const char *type = "SweptSolid")
    {
        return add(QStringLiteral("IFCPRODUCTDEFINITIONSHAPE($,$,(%1))").arg(ref(shapeRep(items, type))));
    }
    /// Element with the attribute count required by the schema.
    int element(const QString &cls, const QString &name, int pl, int shp, const QString &gid = QString())
    {
        QString extra;
        const bool ifc4 = schema != QLatin1String("IFC2X3");
        if (cls == QLatin1String("IFCWINDOW") || cls == QLatin1String("IFCDOOR")) extra = ifc4 ? ",$,$,$,$,$" : ",$,$";
        else if (cls == QLatin1String("IFCFLOWSEGMENT") || cls == QLatin1String("IFCFLOWTERMINAL")) extra.clear();
        else if (cls == QLatin1String("IFCROOF") || cls == QLatin1String("IFCSTAIR")) extra = ifc4 ? ",$" : ",.NOTDEFINED.";
        else if (ifc4) extra = ",$";
        else if (cls == QLatin1String("IFCSLAB") || cls == QLatin1String("IFCBUILDINGELEMENTPROXY")) extra = ",$";
        return add(QStringLiteral("%1(%2,%3,'%4',$,$,%5,%6,$%7)")
                       .arg(cls, gid.isEmpty() ? guid() : QLatin1Char('\'') + gid + QLatin1Char('\''), ref(owner), name,
                            ref(pl), ref(shp), extra));
    }
    int opening(int host, int pl, int shp)
    {
        const int o = add(QStringLiteral("IFCOPENINGELEMENT(%1,%2,'O',$,$,%3,%4,$%5)")
                              .arg(guid(), ref(owner), ref(pl), ref(shp), schema == QLatin1String("IFC2X3") ? "" : ",$"));
        add(QStringLiteral("IFCRELVOIDSELEMENT(%1,%2,$,$,#%3,#%4)").arg(guid(), ref(owner)).arg(host).arg(o));
        return o;
    }
    void quantities(int el, const QList<QStringList> &q, const QString &set = QStringLiteral("BaseQuantities"))
    {
        QList<int> ids;
        for (const QStringList &e : q) ids << add(QStringLiteral("IFCQUANTITY%1('%2',$,$,%3,$)").arg(e.at(0), e.at(1), e.at(2)));
        const int qs = add(QStringLiteral("IFCELEMENTQUANTITY(%1,%2,'%3',$,$,%4)").arg(guid(), ref(owner), set, refs(ids)));
        add(QStringLiteral("IFCRELDEFINESBYPROPERTIES(%1,%2,$,$,(#%3),#%4)").arg(guid(), ref(owner)).arg(el).arg(qs));
    }
    void pset(int el, const QString &set, const QList<QPair<QString, QString>> &kv)
    {
        QList<int> ids;
        for (const auto &e : kv) ids << add(QStringLiteral("IFCPROPERTYSINGLEVALUE('%1',$,IFCLABEL('%2'),$)").arg(e.first, e.second));
        const int ps = add(QStringLiteral("IFCPROPERTYSET(%1,%2,'%3',$,%4)").arg(guid(), ref(owner), set, refs(ids)));
        add(QStringLiteral("IFCRELDEFINESBYPROPERTIES(%1,%2,$,$,(#%3),#%4)").arg(guid(), ref(owner)).arg(el).arg(ps));
    }
    QByteArray text() const
    {
        return QStringLiteral("ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('ViewDefinition [CoordinationView]'),'2;1');\n"
                              "FILE_NAME('a.ifc','2026-01-01T00:00:00',('a'),('a'),'audit','audit','');\nFILE_SCHEMA(('%1'));\n"
                              "ENDSEC;\nDATA;\n%2\n%3ENDSEC;\nEND-ISO-10303-21;\n")
            .arg(schema, lines.join(QLatin1Char('\n')), tail).toUtf8();
    }
};

struct TwinOpts
{
    bool lShape = false;      // six walls instead of four
    double northY = 6000.0;   // y of grid axis "2"
    QString roof;             // JSON object body
    QString extra;            // additional domain_data members, each starting with a comma
    QString rooms;
    QString nodes;
    QString openings;
};

/// One storey, walls 200 mm, grid 8000 x 6000 (or an L with a 4000 x 3000 notch).
QByteArray twinJson(const TwinOpts &o)
{
    const QString y2 = QString::number(o.northY);
    QString walls;
    auto w = [&](const char *id, const char *ax, const char *ay, const char *bx, const char *by) {
        if (!walls.isEmpty()) walls += QLatin1Char(',');
        walls += QStringLiteral("{\"id\":\"%1\",\"level\":\"L1\",\"type\":\"T\",\"from\":{\"axis_x\":\"%2\",\"axis_y\":\"%3\"},"
                                "\"to\":{\"axis_x\":\"%4\",\"axis_y\":\"%5\"}}").arg(id, ax, ay, bx, by);
    };
    if (o.lShape) {
        w("W1", "1", "A", "3", "A"); w("W2", "3", "A", "3", "B"); w("W3", "3", "B", "2", "B");
        w("W4", "2", "B", "2", "C"); w("W5", "2", "C", "1", "C"); w("W6", "1", "C", "1", "A");
    } else {
        w("W1", "1", "A", "3", "A"); w("W2", "3", "A", "3", "C"); w("W3", "3", "C", "1", "C"); w("W4", "1", "C", "1", "A");
    }
    return QStringLiteral(
               "{\"schema_version\":1,\"domain\":\"aec_building_v1\",\"project\":{\"code\":\"AUD\",\"name\":\"Audit\",\"stage\":\"P\","
               "\"units\":\"mm\",\"standards_profile\":\"RU_GOST\"},\"datums\":{\"x\":[{\"id\":\"1\",\"coord_mm\":0},"
               "{\"id\":\"2\",\"coord_mm\":4000},{\"id\":\"3\",\"coord_mm\":8000}],\"y\":[{\"id\":\"A\",\"coord_mm\":0},"
               "{\"id\":\"B\",\"coord_mm\":3000},{\"id\":\"C\",\"coord_mm\":%1}],\"z\":[{\"id\":\"L1\",\"name\":\"L1\",\"coord_mm\":0,"
               "\"meta\":{\"slab_thickness_mm\":200,\"clear_height_mm\":3000}}]},\"nodes\":[%2],\"domain_data\":{\"wall_types\":["
               "{\"id\":\"T\",\"thickness_mm\":200,\"load_bearing\":true,\"material\":\"Brick\",\"layer\":\"W\"}],\"walls\":[%3],"
               "\"openings\":[%4],\"rooms\":[%5]%6%7}}")
        .arg(y2, o.nodes, walls, o.openings, o.rooms, o.roof.isEmpty() ? QString() : QStringLiteral(",\"roof\":") + o.roof, o.extra)
        .toUtf8();
}

QStringList stepLines(const QByteArray &ifc, const QString &cls)
{
    QStringList out;
    for (const QString &l : QString::fromUtf8(ifc).split(QLatin1Char('\n')))
        if (l.contains(QLatin1Char('=') + cls + QLatin1Char('('))) out << l;
    return out;
}
/// Number of attributes of a one-line STEP record.
int attributeCount(const QString &line)
{
    int depth = 0, c = 1;
    bool str = false;
    for (int i = line.indexOf(QLatin1Char('(')) + 1; i < line.size(); ++i) {
        const QChar ch = line.at(i);
        if (ch == QLatin1Char('\'')) str = !str;
        if (str) continue;
        if (ch == QLatin1Char('(')) ++depth;
        else if (ch == QLatin1Char(')')) { if (depth-- == 0) break; }
        else if (ch == QLatin1Char(',') && depth == 0) ++c;
    }
    return c;
}

AiAabb3d aabb(double x0, double y0, double z0, double x1, double y1, double z1)
{
    AiAabb3d b;
    b.includePoint({x0, y0, z0});
    b.includePoint({x1, y1, z1});
    return b;
}
AiSpatialElement elem(const char *id, const AiAabb3d &b)
{
    AiSpatialElement e;
    e.elementId = QString::fromLatin1(id);
    e.worldBounds = b;
    return e;
}
} // namespace

#define CLOSE(actual, expected, tol) \
    QVERIFY2(std::fabs(double(actual) - double(expected)) <= (tol), \
             qPrintable(QStringLiteral("actual %1, expected %2").arg(double(actual), 0, 'g', 10).arg(double(expected), 0, 'g', 10)))

class AuditIfc : public QObject
{
    Q_OBJECT

    QTemporaryDir m_tmp;
    QString m_dir;

    QString write(const QString &name, const QByteArray &data)
    {
        const QString p = m_dir + QLatin1Char('/') + name;
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(data) != data.size()) qFatal("cannot write fixture");
        return p;
    }
    QString write(const QString &name, const Model &m) { return write(name, m.text()); }

    AiIfcGeometryProviderReport geometry(const QString &path)
    {
        const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(path);
        return AiIfcGeometryProvider::extractFromIfcFile(path, idx);
    }
    /// Geometry of the element, or an empty record.
    AiIfcElementGeometry geomOf(const QString &path, int stepId)
    {
        const AiIfcGeometryProviderReport r = geometry(path);
        const AiIfcElementGeometry *g = r.findByStepId(stepId);
        return g ? *g : AiIfcElementGeometry{};
    }
    static bool claimsExact(const AiIfcElementGeometry &g) { return g.accuracy == AiIfcGeometryAccuracy::ExactSubset; }

    QByteArray exportTwin(const QString &name, const QByteArray &json, AiIfcBuildResult &res, const QString &schema = QStringLiteral("IFC4"))
    {
        AiBuildingIr ir;
        QString err;
        if (!AiBuildingIr::fromJson(QJsonDocument::fromJson(json).object(), ir, &err)) { res.error = err; return {}; }
        AiIfcBuildOptions o;
        o.schema = schema;
        o.outputPath = m_dir + QLatin1Char('/') + name;
        if (!AiIfcBuilder::buildFromBuildingIr(ir, o, res)) return {};
        QFile f(o.outputPath);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    static QJsonObject result(const QJsonObject &r) { return r.value(QStringLiteral("result")).toObject(); }
    QJsonObject clash(const QString &path, QJsonObject extra = {})
    {
        extra.insert(QStringLiteral("file_path"), path);
        return AiBimEngine::detectIfcClashes(extra);
    }
    /// True if the JSON result says anywhere that part of the model was not processed.
    static bool admitsIncomplete(const QJsonObject &r)
    {
        const QString t = QString::fromUtf8(QJsonDocument(r).toJson()).toLower();
        for (const char *k : {"unsupported", "skipped", "not_checked", "unprocessed", "incomplete", "partial", "missing_quant",
                              "without_quant", "unlisted", "ignored", "не обработ", "не учтен", "не учтён", "без количеств", "пропущ"})
            if (t.contains(QString::fromUtf8(k))) return true;
        return false;
    }
    static double ringArea(const QJsonArray &ring)
    {
        double a = 0;
        for (int i = 0; i < ring.size(); ++i) {
            const QJsonArray p = ring.at(i).toArray(), q = ring.at((i + 1) % ring.size()).toArray();
            a += p.at(0).toDouble() * q.at(1).toDouble() - q.at(0).toDouble() * p.at(1).toDouble();
        }
        return std::fabs(a) / 2e6;
    }
    /// Area of all hatched figures of a view, m2: boundaries and polylines with a hatch, less the islands of the hatch.
    static double cutArea(const AiLayout2dScene &s)
    {
        double a = 0;
        for (const auto &b : s.boundaries)
            for (const auto &poly : b.resolvedPolygonsMm) {
                QJsonArray ring;
                for (const auto &p : poly) ring.append(QJsonArray{p.xMm, p.yMm});
                a += ringArea(ring);
            }
        for (const auto &sp : s.specialElements) {
            if (sp.props.value("hatch_pattern").toString().isEmpty()) continue;
            a += ringArea(sp.props.value("points").toArray());
            for (const QJsonValue &h : sp.props.value("hatch_holes").toArray()) a -= ringArea(h.toArray());
        }
        return a;
    }
    bool slice(const QString &path, const AiIfcSliceOptions &o, AiIfcSliceResult &r, AiLayout2dScene &scene, double &dx)
    {
        if (!AiIfc2dSlicer::sliceIfcToBundle(path, o, r) || r.bundle.views.isEmpty()) return false;
        scene = r.bundle.views.first().scene;
        dx = r.bundle.views.first().modelOffsetXMm;
        return true;
    }

private slots:
    void initTestCase()
    {
        const QString d = qEnvironmentVariable("AUDIT_IFC_DUMP");
        m_dir = d.isEmpty() ? m_tmp.path() : d;
        QVERIFY(QDir().mkpath(m_dir));
    }

    // ------------------------------------------------------------------ geometry reading
    void units_mm_cm_m_giveTheSameVolume()
    {
        // 4.0 x 0.2 x 3.0 m wall = 2.4 m3
        for (auto [u, k, nm] : {std::tuple{Unit::Mm, 1000.0, "mm"}, {Unit::Cm, 100.0, "cm"}, {Unit::M, 1.0, "m"}}) {
            Model m(u);
            const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(1 * k, 2 * k, 0)), m.shape({m.box(0, 0, 0, 4 * k, .2 * k, 3 * k)}));
            m.contain({w});
            const auto g = geomOf(write(QStringLiteral("unit_%1.ifc").arg(nm), m), w);
            CLOSE(g.netVolumeM3, 2.4, 1e-6);
            CLOSE(g.worldBounds.max.x, 5.0, 1e-6);
        }
    }

    void footAndInchProjectsAreConvertedToMetres()
    {
        // 10 ft x 1 ft x 8 ft = 80 ft3 = 80 * 0.3048^3 = 2.265347727 m3 (1 ft = 0.3048 m exactly, 1 in = 0.0254 m)
        for (auto [u, k, nm] : {std::tuple{Unit::Foot, 1.0, "foot"}, {Unit::Inch, 12.0, "inch"}}) {
            Model m(u);
            const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 10 * k, 1 * k, 8 * k)}));
            m.contain({w});
            const auto g = geomOf(write(QStringLiteral("unit_%1.ifc").arg(nm), m), w);
            CLOSE(g.netVolumeM3, 2.265347727, 1e-6);
            CLOSE(g.worldBounds.max.x, 3.048, 1e-6);
        }
    }

    void projectUnitIsTakenFromUnitAssignment()
    {
        // Millimetre project with a metre unit used only as the map unit of IfcProjectedCRS (ordinary georeferenced IFC4).
        // The project unit is the one listed in IfcUnitAssignment. Several numberings are tried because the reader walks a hash.
        int wrong = 0;
        for (int i = 0; i < 40; ++i) {
            Model m(Unit::Mm, QStringLiteral("IFC4"), 1 + i * 37);
            const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4000, 200, 3000)}));
            m.contain({w});
            const int mu = m.add("IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.)");
            const int crs = m.add(QStringLiteral("IFCPROJECTEDCRS('EPSG:32637',$,$,$,$,$,#%1)").arg(mu));
            m.add(QStringLiteral("IFCMAPCONVERSION(#%1,#%2,400000.,6100000.,150.,1.,0.,0.001)").arg(m.ctx).arg(crs));
            const auto g = geomOf(write(QStringLiteral("unit_mapcrs.ifc"), m), w);
            if (std::fabs(g.netVolumeM3 - 2.4) > 1e-6) ++wrong;
        }
        QVERIFY2(wrong == 0, qPrintable(QStringLiteral("%1 of 40 equivalent files were read with a wrong scale").arg(wrong)));
    }

    void nestedRotatedPlacementsGiveCorrectBounds()
    {
        // Parent: at (10,0,0) rotated +90 deg; child at (2,0,0) rotated +90 deg more => local x -> -X, local y -> -Y world.
        // Box 3 x 1 x 2 at world origin (10,2,0): x 7..10, y 1..2, z 0..2; volume 6.
        Model m;
        const int p = m.place(m.storeyPl, m.rotZ(10, 0, 0, 90));
        const int w = m.element("IFCWALL", "W", m.place(p, m.rotZ(2, 0, 0, 90)), m.shape({m.box(0, 0, 0, 3, 1, 2)}));
        // Second element lying on its side: local Z along world X, local X along world Y. Box 1x2x5 => x 0..5, y 0..1, z 0..2
        const int b = m.element("IFCBEAM", "B", m.place(m.storeyPl, m.axis3(0, 0, 0, {1, 0, 0}, {0, 1, 0})), m.shape({m.box(0, 0, 0, 1, 2, 5)}));
        m.contain({w, b});
        const QString f = write("nested.ifc", m);
        const auto g = geomOf(f, w);
        CLOSE(g.worldBounds.min.x, 7, 1e-6); CLOSE(g.worldBounds.max.x, 10, 1e-6);
        CLOSE(g.worldBounds.min.y, 1, 1e-6); CLOSE(g.worldBounds.max.y, 2, 1e-6);
        CLOSE(g.netVolumeM3, 6, 1e-6);
        const auto h = geomOf(f, b);
        CLOSE(h.worldBounds.max.x, 5, 1e-6); CLOSE(h.worldBounds.max.y, 1, 1e-6); CLOSE(h.worldBounds.max.z, 2, 1e-6);
        CLOSE(h.netVolumeM3, 10, 1e-6);
    }

    void profileWithVoidsSubtractsTheHole()
    {
        // 1.0 x 1.0 outline with a 0.6 x 0.6 hole, 2 m high: (1 - 0.36) * 2 = 1.28 m3
        Model m;
        const int outer = m.polyline({{0, 0}, {1, 0}, {1, 1}, {0, 1}});
        const int inner = m.polyline({{.2, .2}, {.8, .2}, {.8, .8}, {.2, .8}});
        const int prof = m.add(QStringLiteral("IFCARBITRARYPROFILEDEFWITHVOIDS(.AREA.,$,#%1,(#%2))").arg(outer).arg(inner));
        const int c = m.element("IFCCOLUMN", "C", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.extrude(prof, 2)}));
        m.contain({c});
        const auto g = geomOf(write("profile_voids.ifc", m), c);
        CLOSE(g.netVolumeM3, 1.28, 1e-6);
    }

    void arcProfileAreaIsExact()
    {
        // Half disc R = 1 m, 1 m high: pi/2 = 1.570796 m3 (tolerance 0.5 %; an approximate result must not be called exact)
        Model m;
        const int pl = m.add("IFCCARTESIANPOINTLIST2D(((1.,0.),(0.,1.),(-1.,0.)))");
        const int cv = m.add(QStringLiteral("IFCINDEXEDPOLYCURVE(#%1,(IFCARCINDEX((1,2,3)),IFCLINEINDEX((3,1))),$)").arg(pl));
        const int prof = m.add(QStringLiteral("IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,$,#%1)").arg(cv));
        const int s = m.element("IFCSLAB", "S", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.extrude(prof, 1)}));
        m.contain({s});
        const auto g = geomOf(write("arc_profile.ifc", m), s);
        QVERIFY2(!claimsExact(g) || std::fabs(g.netVolumeM3 - kPi / 2) < 0.005 * kPi / 2,
                 qPrintable(QStringLiteral("volume %1 reported as exact, expected 1.5708").arg(g.netVolumeM3)));
    }

    void tiltedExtrusionVolume_data()
    {
        QTest::addColumn<double>("dz");
        QTest::newRow("up") << 0.8;
        QTest::newRow("down") << -0.8;
    }
    void tiltedExtrusionVolume()
    {
        // V = A * depth * |cos| = 1 * 2 * 0.8 = 1.6 m3 (Cavalieri)
        QFETCH(double, dz);
        Model m;
        const int b = m.element("IFCMEMBER", "B", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.extrude(m.rect(0, 0, 1, 1), 2, {.6, 0, dz})}));
        m.contain({b});
        const auto g = geomOf(write(QStringLiteral("tilt_%1.ifc").arg(dz > 0 ? "up" : "down"), m), b);
        CLOSE(g.netVolumeM3, 1.6, 1e-6);
    }

    void openingInAxisAlignedWallIsSubtracted()
    {
        // 6 x 0.3 x 3 = 5.4; opening 1.2 x 1.5 through 0.3 = 0.54; net 4.86
        Model m;
        const int wp = m.place(m.storeyPl, m.axis3(0, 0, 0));
        const int w = m.element("IFCWALL", "W", wp, m.shape({m.box(0, 0, 0, 6, .3, 3)}));
        m.opening(w, m.place(wp, m.axis3(2, 0, 1)), m.shape({m.box(0, -.1, 0, 1.2, .4, 1.5)}));
        m.contain({w});
        const auto g = geomOf(write("opening_straight.ifc", m), w);
        CLOSE(g.grossVolumeM3, 5.4, 1e-6);
        CLOSE(g.netVolumeM3, 4.86, 1e-6);
    }

    void nonRectangularOpeningIsSubtractedByItsShape()
    {
        // Slab 6 x 4 x 0.3 = 7.2; triangular opening with legs 2 x 2 => 2 * 0.3 = 0.6; net 6.6 (its bounding box would give 6.0)
        Model m;
        const int sp = m.place(m.storeyPl, m.axis3(0, 0, 0));
        const int s = m.element("IFCSLAB", "S", sp, m.shape({m.box(0, 0, 0, 6, 4, .3)}));
        m.opening(s, m.place(sp, m.axis3(1, 1, 0)), m.shape({m.extrude(m.polyProfile({{0, 0}, {2, 0}, {0, 2}}), .3)}));
        m.contain({s});
        const auto g = geomOf(write("opening_triangle.ifc", m), s);
        CLOSE(g.grossVolumeM3, 7.2, 1e-6);
        CLOSE(g.netVolumeM3, 6.6, 1e-6);
    }

    void openingInRotatedWallIsSubtracted()
    {
        // The same wall turned by 45 deg in plan: rotation does not change the volume, net 4.86
        Model m;
        const int wp = m.place(m.storeyPl, m.rotZ(0, 0, 0, 45));
        const int w = m.element("IFCWALL", "W", wp, m.shape({m.box(0, 0, 0, 6, .3, 3)}));
        m.opening(w, m.place(wp, m.axis3(2, 0, 1)), m.shape({m.box(0, -.1, 0, 1.2, .4, 1.5)}));
        m.contain({w});
        const auto g = geomOf(write("opening_rotated.ifc", m), w);
        CLOSE(g.grossVolumeM3, 5.4, 1e-6);
        CLOSE(g.netVolumeM3, 4.86, 1e-6);
    }

    void overlappingOpeningsAreSubtractedOnce()
    {
        // Two openings 1.2 x 1.5 shifted by 0.6 m: union 1.8 x 1.5 x 0.3 = 0.81; net 4.59
        Model m;
        const int wp = m.place(m.storeyPl, m.axis3(0, 0, 0));
        const int w = m.element("IFCWALL", "W", wp, m.shape({m.box(0, 0, 0, 6, .3, 3)}));
        m.opening(w, m.place(wp, m.axis3(2, 0, 1)), m.shape({m.box(0, -.1, 0, 1.2, .4, 1.5)}));
        m.opening(w, m.place(wp, m.axis3(2.6, 0, 1)), m.shape({m.box(0, -.1, 0, 1.2, .4, 1.5)}));
        m.contain({w});
        const auto g = geomOf(write("opening_overlap.ifc", m), w);
        CLOSE(g.netVolumeM3, 4.59, 1e-6);
    }

    void mappedItemScaleAppliesToVolume()
    {
        // Unit cube mapped with Scale = 2: 8 m3, bounds 2 m
        Model m;
        const int rep = m.shapeRep({m.box(0, 0, 0, 1, 1, 1)});
        const int map = m.add(QStringLiteral("IFCREPRESENTATIONMAP(#%1,#%2)").arg(m.axis3(0, 0, 0)).arg(rep));
        const int op = m.add(QStringLiteral("IFCCARTESIANTRANSFORMATIONOPERATOR3D($,$,#%1,2.,$)").arg(m.pt(0, 0, 0)));
        const int it = m.add(QStringLiteral("IFCMAPPEDITEM(#%1,#%2)").arg(map).arg(op));
        const int p = m.element("IFCBUILDINGELEMENTPROXY", "P", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({it}, "MappedRepresentation"));
        m.contain({p});
        const auto g = geomOf(write("mapped_scale.ifc", m), p);
        CLOSE(g.worldBounds.max.x, 2, 1e-6);
        CLOSE(g.netVolumeM3, 8, 1e-6);
    }

    void mappedItemNonUniformOperatorKeepsPosition()
    {
        // IfcCartesianTransformationOperator3DnonUniform: origin (5,0,0), scales 2 / 3 / 1 => x 5..7, y 0..3, volume 6 m3
        Model m;
        const int rep = m.shapeRep({m.box(0, 0, 0, 1, 1, 1)});
        const int map = m.add(QStringLiteral("IFCREPRESENTATIONMAP(#%1,#%2)").arg(m.axis3(0, 0, 0)).arg(rep));
        const int op = m.add(QStringLiteral("IFCCARTESIANTRANSFORMATIONOPERATOR3DNONUNIFORM($,$,#%1,2.,$,3.,1.)").arg(m.pt(5, 0, 0)));
        const int it = m.add(QStringLiteral("IFCMAPPEDITEM(#%1,#%2)").arg(map).arg(op));
        const int p = m.element("IFCBUILDINGELEMENTPROXY", "P", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({it}, "MappedRepresentation"));
        m.contain({p});
        const auto g = geomOf(write("mapped_nonuniform.ifc", m), p);
        QVERIFY2(!claimsExact(g) || (std::fabs(g.worldBounds.min.x - 5) < 1e-6 && std::fabs(g.netVolumeM3 - 6) < 1e-6),
                 qPrintable(QStringLiteral("claimed exact: x from %1 (expected 5), volume %2 (expected 6)").arg(g.worldBounds.min.x).arg(g.netVolumeM3)));
    }

    void entityWrappedOverSeveralLinesIsRead()
    {
        // ISO 10303-21 allows line breaks between tokens; many exporters wrap long records.
        Model m;
        const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        m.contain({w});
        QByteArray t = m.text();
        const int data = t.indexOf("DATA;") + 6;
        QByteArray body = t.mid(data);
        body.replace(",", ",\n  ");
        const auto g = geomOf(write("wrapped.ifc", t.left(data) + body), w);
        CLOSE(g.netVolumeM3, 2.4, 1e-6);
    }

    void facetedBrepWithHoleInFace()
    {
        // Square tube as IfcFacetedBrep: outer 1 x 1 x 1, through hole 0.5 x 0.5 => 0.75 m3
        Model m;
        QList<int> v;
        for (double z : {0.0, 1.0})
            for (auto [x, y] : {std::pair{0., 0.}, {1., 0.}, {1., 1.}, {0., 1.}, {.25, .25}, {.75, .25}, {.75, .75}, {.25, .75}}) v << m.pt(x, y, z);
        auto loop = [&](const QList<int> &i, const char *cls) {
            QList<int> p;
            for (int k : i) p << v.at(k);
            const int l = m.add(QStringLiteral("IFCPOLYLOOP(%1)").arg(refs(p)));
            return m.add(QStringLiteral("%1(#%2,.T.)").arg(cls).arg(l));
        };
        QList<int> f;
        auto face = [&](const QList<int> &bounds) { f << m.add(QStringLiteral("IFCFACE(%1)").arg(refs(bounds))); };
        face({loop({0, 3, 2, 1}, "IFCFACEOUTERBOUND"), loop({4, 5, 6, 7}, "IFCFACEBOUND")});
        face({loop({8, 9, 10, 11}, "IFCFACEOUTERBOUND"), loop({12, 15, 14, 13}, "IFCFACEBOUND")});
        for (int i = 0; i < 4; ++i) {
            const int j = (i + 1) % 4;
            face({loop({i, j, j + 8, i + 8}, "IFCFACEOUTERBOUND")});
            face({loop({4 + j, 4 + i, 12 + i, 12 + j}, "IFCFACEOUTERBOUND")});
        }
        const int sh = m.add(QStringLiteral("IFCCLOSEDSHELL(%1)").arg(refs(f)));
        const int br = m.add(QStringLiteral("IFCFACETEDBREP(#%1)").arg(sh));
        const int p = m.element("IFCCOLUMN", "P", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({br}, "Brep"));
        m.contain({p});
        const auto g = geomOf(write("brep_hole.ifc", m), p);
        CLOSE(g.netVolumeM3, 0.75, 1e-6);
    }

    void tessellatedCubeVolume()
    {
        // Unit cube as IfcTriangulatedFaceSet => 1 m3 (correct behaviour)
        Model m(Unit::Mm);
        const int pl = m.add("IFCCARTESIANPOINTLIST3D(((0.,0.,0.),(1000.,0.,0.),(1000.,1000.,0.),(0.,1000.,0.),(0.,0.,1000.),(1000.,0.,1000.),(1000.,1000.,1000.),(0.,1000.,1000.)))");
        const int t = m.add(QStringLiteral("IFCTRIANGULATEDFACESET(#%1,$,.T.,((1,3,2),(1,4,3),(5,6,7),(5,7,8),(1,2,6),(1,6,5),(2,3,7),(2,7,6),(3,4,8),(3,8,7),(4,1,5),(4,5,8)),$)").arg(pl));
        const int p = m.element("IFCBUILDINGELEMENTPROXY", "P", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({t}, "Tessellation"));
        m.contain({p});
        CLOSE(geomOf(write("tess_cube.ifc", m), p).netVolumeM3, 1.0, 1e-9);
    }

    void unsupportedGeometryIsReportedByTheProvider()
    {
        // A sphere bounded by one IfcSphericalSurface face: curved faces of advanced breps are not modelled.
        Model m;
        const int sph = m.add(QStringLiteral("IFCSPHERICALSURFACE(#%1,1.)").arg(m.axis3(0, 0, 0)));
        const int v = m.add(QStringLiteral("IFCVERTEXPOINT(#%1)").arg(m.pt(0, 0, 1)));
        const int loop = m.add(QStringLiteral("IFCVERTEXLOOP(#%1)").arg(v));
        const int bound = m.add(QStringLiteral("IFCFACEOUTERBOUND(#%1,.T.)").arg(loop));
        const int face = m.add(QStringLiteral("IFCADVANCEDFACE((#%1),#%2,.T.)").arg(bound).arg(sph));
        const int shell = m.add(QStringLiteral("IFCCLOSEDSHELL((#%1))").arg(face));
        const int brep = m.add(QStringLiteral("IFCADVANCEDBREP(#%1)").arg(shell));
        const int p = m.element("IFCBUILDINGELEMENTPROXY", "Ball", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({brep}, "AdvancedBrep"));
        m.contain({p});
        const AiIfcGeometryProviderReport r = geometry(write("curved_brep.ifc", m));
        QCOMPARE(r.unsupportedCount, 1);
        QVERIFY(r.warnings().join(QLatin1Char(' ')).contains(QLatin1String("IFCBUILDINGELEMENTPROXY x 1")));
    }

    void wallClippedByHalfSpaceIsCut()
    {
        // 4 x 0.2 x 3 wall cut at z = 2.5: 2.0 m3
        const AiIfcGeometryProviderReport r = geometry(clippedWallFile());
        QCOMPARE(r.exactCount, 3);
        CLOSE(r.geometries.first().netVolumeM3, 2.0, 1e-6);
        CLOSE(r.geometries.first().worldBounds.max.z, 2.5, 1e-6);
    }

    void dumpSampleGeometry()
    {
        // Input of audit_ifc_samples.py: every element of the files in AUDIT_IFC_SAMPLES as one line of AUDIT_IFC_SAMPLES_OUT.
        const QString dir = qEnvironmentVariable("AUDIT_IFC_SAMPLES");
        if (dir.isEmpty()) QSKIP("AUDIT_IFC_SAMPLES is not set");
        QFile out(qEnvironmentVariable("AUDIT_IFC_SAMPLES_OUT"));
        QVERIFY(out.open(QIODevice::WriteOnly));
        for (const QString &name : QDir(dir).entryList({QStringLiteral("*.ifc")}, QDir::Files, QDir::Name)) {
            QElapsedTimer t;
            t.start();
            const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(dir + QLatin1Char('/') + name);
            const AiIfcGeometryProviderReport r = AiIfcGeometryProvider::extractFromIfcFile({}, idx);
            out.write(QStringLiteral("F\t%1\t%2\t%3 ms\t%4\n").arg(name).arg(idx.isOk() ? "ok" : "error").arg(t.elapsed())
                          .arg(idx.diagnostics().errorMessage + r.warnings().join(QLatin1Char(' '))).toUtf8());
            QJsonArray classes; // every class against every class: the heaviest clash check of the file
            for (const AiIfcElementGeometry &g : r.geometries) if (!classes.contains(g.ifcClass)) classes.append(g.ifcClass);
            t.restart();
            const QJsonObject c = result(clash(dir + QLatin1Char('/') + name, {{"classes_a", classes}, {"classes_b", classes}, {"clearance_m", 0.05}}));
            out.write(QStringLiteral("C\t%1\t%2 ms\t%3 elements, %4 candidates, %5 hard, %6 touch, %7 clearance, %8 unverified\n").arg(name).arg(t.elapsed())
                          .arg(c.value("discipline_a_elements").toInt()).arg(c.value("broadphase_candidates_count").toInt())
                          .arg(c.value("confirmed_hard_clash_count").toInt()).arg(c.value("confirmed_touch_count").toInt())
                          .arg(c.value("clearance_violation_count").toInt()).arg(c.value("unverified_candidate_count").toInt()).toUtf8());
            // Plan and both sections: cut area to be compared with the section of the reference mesh.
            AiAabb3d all;
            for (const AiIfcElementGeometry &g : r.geometries) if (g.worldBounds.valid) { all.includePoint(g.worldBounds.min); all.includePoint(g.worldBounds.max); }
            // Without storeys the plan starts at the lowest point, rounded to a millimetre.
            const double plan = (idx.indexedStoreys().isEmpty() ? std::round(all.min.z * 1000) / 1000 : idx.indexedStoreys().first().worldZM) + 1.2;
            for (const char *axis : {"z", "y", "x"}) {
                AiIfcSliceOptions o;
                o.views = QStringList{*axis == 'z' ? "plan" : "section"};
                o.sectionAxis = QLatin1String(axis);
                o.hasSectionCutCoordM = true;
                o.sectionCutCoordM = (*axis == 'y' ? 0.47 * all.min.y + 0.53 * all.max.y : 0.47 * all.min.x + 0.53 * all.max.x);
                AiIfcSliceResult sr; AiLayout2dScene sc; double dx = 0;
                t.restart();
                const bool ok = slice(dir + QLatin1Char('/') + name, o, sr, sc, dx);
                out.write(QStringLiteral("S\t%1\t%2\t%3\t%4\t%5\t%6\n").arg(name).arg(axis).arg(*axis == 'z' ? plan : o.sectionCutCoordM, 0, 'g', 12)
                              .arg(ok ? cutArea(sc) : 0.0, 0, 'g', 12).arg(t.elapsed()).arg(ok ? sr.warnings.join(QLatin1Char(' ')) : sr.error).toUtf8());
            }
            for (const AiIfcElementGeometry &g : r.geometries) {
                const AiAabb3d &b = g.worldBounds;
                out.write(QStringLiteral("E\t%1\t%2\t%3\t%4\t%5\t%6").arg(name).arg(g.address.stepId).arg(g.ifcClass, aiIfcGeometryAccuracyToString(g.accuracy), g.approximationNote)
                              .arg(g.netVolumeM3, 0, 'g', 12).toUtf8());
                for (double x : {b.min.x, b.min.y, b.min.z, b.max.x, b.max.y, b.max.z}) out.write("\t" + QByteArray::number(x, 'g', 12));
                out.write("\n");
            }
        }
    }

    // ------------------------------------------------------------------ index, quantities, text
    QString clippedWallFile()
    {
        // Wall 4 x 0.2 x 3 clipped at z = 2.5 (IfcBooleanClippingResult, the usual export of a wall under a roof),
        // and a duct 0.4 x 0.4 crossing it at x = 1.8..2.2, z = 1.0..1.4
        Model m;
        const int plane = m.add(QStringLiteral("IFCPLANE(#%1)").arg(m.axis3(0, 0, 2.5)));
        const int hs = m.add(QStringLiteral("IFCHALFSPACESOLID(#%1,.F.)").arg(plane));
        const int cl = m.add(QStringLiteral("IFCBOOLEANCLIPPINGRESULT(.DIFFERENCE.,#%1,#%2)").arg(m.box(0, 0, 0, 4, .2, 3)).arg(hs));
        const int w = m.element("IFCWALL", "Clipped", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({cl}, "Clipping"));
        const int d = m.element("IFCDUCTSEGMENT", "Duct", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(1.8, -1, 1, 2.2, 1, 1.4)}));
        const int w2 = m.element("IFCWALL", "Plain", m.place(m.storeyPl, m.axis3(0, 5, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        m.contain({w, d, w2});
        return write("clipped_wall.ifc", m);
    }

    void storeyElevationFallsBackToPlacement()
    {
        // IfcBuildingStorey.Elevation is optional; the placement (z = 3 m) is authoritative.
        Model m;
        int pl2 = 0;
        const int s2 = m.addStorey("L2", 3.0, "$", &pl2);
        m.aggregate(m.building, {s2});
        const int a = m.element("IFCWALL", "W1", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 2.8)}));
        const int b = m.element("IFCWALL", "W2", m.place(pl2, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 7, .2, 2.8)}));
        m.contain({a});
        m.contain({b}, s2);
        const QString f = write("storey_no_elevation.ifc", m);
        double z = -1;
        const auto idx = AiIfcModelIndex::loadFromFile(f);
        for (const auto &s : idx.storeys())
            if (s.first == QLatin1String("L2")) z = s.second;
        CLOSE(z, 3.0, 1e-6);
    }

    void truncatedFileIsNotReportedAsComplete()
    {
        // The file ends in the middle of a record, without ENDSEC / END-ISO-10303-21.
        Model m;
        QList<int> w;
        for (int i = 0; i < 20; ++i)
            w << m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, i, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        m.contain(w);
        const QByteArray t = m.text();
        const auto d = AiIfcModelIndex::loadFromFile(write("truncated.ifc", t.left(t.size() * 6 / 10))).diagnostics();
        QVERIFY2(!d.ok || d.partialParse || !d.warnings.isEmpty(), "ok = true, partial_parse = false and no warnings for a truncated file");
    }

    void malformedFilesDoNotCrash()
    {
        // Correct behaviour: no crash or hang on cyclic placements, garbage, missing references and empty data.
        Model m;
        const int a = m.next, b = a + 1;
        m.add(QStringLiteral("IFCLOCALPLACEMENT(#%1,$)").arg(b));
        m.add(QStringLiteral("IFCLOCALPLACEMENT(#%1,$)").arg(a));
        const int self = m.next;
        const int it = m.add(QStringLiteral("IFCMAPPEDITEM(#%1,#%1)").arg(self));
        m.contain({m.element("IFCWALL", "W", a, m.shape({it})), 999999});
        const QByteArray t = m.text();
        for (const QByteArray &x : {t, t.left(300), QByteArray("ISO-10303-21;\nHEADER;\nFILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n#1=IFCWALL('((((',"),
                                    QByteArray(4096, '\0'), t + "#5=;#6=IFCWALL();#=(;'"}) {
            const QString f = write("malformed.ifc", x);
            geometry(f);
            AiBimEngine::auditIfcModel({{"file_path", f}});
            AiBimEngine::extractIfcBoq({{"file_path", f}});
        }
    }

    void deepPlacementChainDoesNotOverflowTheStack()
    {
#ifdef Q_OS_UNIX
        // 200 000 nested IfcLocalPlacement records (about 12 MB). A child process is used so that a crash is visible as a signal.
        Model m;
        int p = m.storeyPl;
        const int ax = m.axis3(0, 0, 0);
        for (int i = 0; i < 200000; ++i) p = m.place(p, ax);
        m.contain({m.element("IFCWALL", "W", p, m.shape({m.box(0, 0, 0, 4, .2, 3)}))});
        const QString f = write("deep_chain.ifc", m);
        const pid_t pid = fork();
        if (pid == 0) {
            signal(SIGSEGV, SIG_DFL);
            alarm(60);
            AiIfcModelIndex::loadFromFile(f);
            _exit(0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        QVERIFY2(WIFEXITED(st), qPrintable(QStringLiteral("reader killed by signal %1").arg(WTERMSIG(st))));
#else
        QSKIP("POSIX only");
#endif
    }

    void cyrillicTextRoundTrip()
    {
        // ISO 10303-21: \X2\ + UTF-16BE hex + \X0\ ; "Стена" = 0421 0442 0435 043D 0430
        QCOMPARE(AiIfcBuilder::encodeStepString(QStringLiteral("Стена")), QStringLiteral("\\X2\\042104420435043D0430\\X0\\"));
        for (const QString &s : {QStringLiteral("Стена №1 'несущая' 100%"), QStringLiteral("a\\b"), QString::fromUtf8("м² 😀"), QStringLiteral("tab\tnl\n")})
            QCOMPARE(AiBimEngine::decodeStepString(AiIfcBuilder::encodeStepString(s)), s);
    }

    void shiftedLatinDirectiveIsDecoded()
    {
        // ISO 10303-21 6.4.3.2: \S\D is the character D + 0x80 of ISO 8859-1 = U+00C4
        QCOMPARE(AiBimEngine::decodeStepString(QStringLiteral("W\\S\\Drme")), QStringLiteral("WÄrme"));
    }

    void boqShortLengthInMillimetreModel()
    {
        // Millimetre project, IfcQuantityLength "Length" = 450 without own unit => project unit => 0.45 m
        Model m(Unit::Mm);
        const int b = m.element("IFCBEAM", "B", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 200, 450, 200)}));
        m.quantities(b, {{"LENGTH", "Length", "450."}});
        m.contain({b});
        const QString f = write("qty_mm_short.ifc", m);
        const QJsonObject row = result(AiBimEngine::extractIfcBoq({{"file_path", f}})).value("elements_boq").toArray().first().toObject();
        CLOSE(row.value("length_m").toDouble(), 0.45, 1e-6);
    }

    void indexShortLengthInMillimetreModel()
    {
        // As above with 40 mm => 0.04 m
        Model m(Unit::Mm);
        const int b = m.element("IFCPLATE", "B", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 200, 40, 200)}));
        m.quantities(b, {{"LENGTH", "Length", "40."}});
        m.contain({b});
        const auto idx = AiIfcModelIndex::loadFromFile(write("qty_mm_40.ifc", m));
        const auto *e = idx.findByStepId(b);
        QVERIFY(e);
        CLOSE(e->lengthM, 0.04, 1e-9);
    }

    void boqOfFootModelIsInMetricUnits()
    {
        // 10 x 1 x 8 ft wall: Length 10 ft = 3.048 m, NetSideArea 80 ft2 = 7.432 m2, NetVolume 80 ft3 = 2.265 m3
        Model m(Unit::Foot);
        const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 10, 1, 8)}));
        m.quantities(w, {{"LENGTH", "Length", "10."}, {"AREA", "NetSideArea", "80."}, {"VOLUME", "NetVolume", "80."}});
        m.contain({w});
        const QJsonObject row = result(AiBimEngine::extractIfcBoq({{"file_path", write("qty_foot.ifc", m)}})).value("elements_boq").toArray().first().toObject();
        CLOSE(row.value("volume_m3").toDouble(), 2.265, 0.001);
        CLOSE(row.value("area_m2").toDouble(), 7.43, 0.005);
        CLOSE(row.value("length_m").toDouble(), 3.05, 0.005);
    }

    void boqMetricQuantitiesAreSummed()
    {
        // Correct behaviour: two metre walls 2.4 + 3.6 m3, 12 + 18 m2, 4 + 6 m
        Model m;
        QList<int> ids;
        for (double l : {4.0, 6.0}) {
            const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, l, 0)), m.shape({m.box(0, 0, 0, l, .2, 3)}));
            m.quantities(w, {{"LENGTH", "Length", n(l)}, {"AREA", "GrossSideArea", n(l * 3 + 1)}, {"AREA", "NetSideArea", n(l * 3)}, {"VOLUME", "NetVolume", n(l * .6)}});
            ids << w;
        }
        m.contain(ids);
        const QJsonObject row = result(AiBimEngine::extractIfcBoq({{"file_path", write("qty_m.ifc", m)}})).value("elements_boq").toArray().first().toObject();
        CLOSE(row.value("volume_m3").toDouble(), 6.0, 1e-6);
        CLOSE(row.value("area_m2").toDouble(), 30.0, 1e-6);
        CLOSE(row.value("length_m").toDouble(), 10.0, 1e-6);
    }

    void boqDoesNotReportWidthAsLength()
    {
        // Slab with Width (= thickness) and Perimeter only: there is no length, 0.2 m must not appear in "Длина, м"
        Model m;
        const int s = m.element("IFCSLAB", "S", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, 5, .2)}));
        m.quantities(s, {{"LENGTH", "Width", "0.2"}, {"LENGTH", "Perimeter", "18."}, {"AREA", "NetArea", "20."}});
        m.contain({s});
        const QJsonObject row = result(AiBimEngine::extractIfcBoq({{"file_path", write("qty_width.ifc", m)}})).value("elements_boq").toArray().first().toObject();
        CLOSE(row.value("length_m").toDouble(), 0.0, 1e-9);
    }

    void boqWithoutQuantitiesIsNotSilentZero()
    {
        // Wall 2.4 m3 and room 20 m2 without Qto sets (the default of several exporters): zero totals need a warning.
        Model m;
        const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        m.contain({w});
        const int sp = m.add(QStringLiteral("IFCSPACE(%1,$,'101',$,$,%2,%3,'Room',.ELEMENT.,$,$)").arg(m.guid(), ref(m.place(m.storeyPl, m.axis3(0, 1, 0))), ref(m.shape({m.box(0, 0, 0, 4, 5, 3)}))));
        m.aggregate(m.storey, {sp});
        const QJsonObject r = AiBimEngine::extractIfcBoq({{"file_path", write("qty_none.ifc", m)}});
        QVERIFY(r.value("ok").toBool());
        const double vol = result(r).value("elements_boq").toArray().first().toObject().value("volume_m3").toDouble();
        const double area = result(r).value("total_room_area_m2").toDouble();
        QVERIFY2((std::fabs(vol - 2.4) < 1e-3 && std::fabs(area - 20) < 1e-3) || admitsIncomplete(r),
                 qPrintable(QStringLiteral("volume %1, room area %2, no warning").arg(vol).arg(area)));
    }

    void boqReportsElementClassesItDoesNotCount()
    {
        // IfcRampFlight, IfcChimney, IfcTank and IfcOutlet are ordinary IfcElement subtypes with quantities.
        Model m;
        QList<int> ids{m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}))};
        for (const char *c : {"IFCRAMPFLIGHT", "IFCCHIMNEY", "IFCTANK", "IFCOUTLET"}) {
            const int e = m.element(c, "X", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 5, 0, 1, 6, 1)}));
            m.quantities(e, {{"VOLUME", "NetVolume", "1."}});
            ids << e;
        }
        m.contain(ids);
        const QJsonObject r = AiBimEngine::extractIfcBoq({{"file_path", write("boq_classes.ifc", m)}});
        const int total = result(r).value("total_elements").toInt();
        QVERIFY2(total == 5 || admitsIncomplete(r), qPrintable(QStringLiteral("%1 of 5 elements counted, nothing reported").arg(total)));
    }

    void systemsAndMembersAreIndexed()
    {
        Model m;
        const int a = m.element("IFCPIPESEGMENT", "P1", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.extrude(m.circle(.05), 3)}));
        const int b = m.element("IFCPIPESEGMENT", "P2", m.place(m.storeyPl, m.axis3(1, 0, 0)), m.shape({m.extrude(m.circle(.05), 3)}));
        m.contain({a, b});
        const int s = m.add(QStringLiteral("IFCDISTRIBUTIONSYSTEM(%1,$,'\\X2\\04120031\\X0\\',$,$,$,.DOMESTICCOLDWATER.)").arg(m.guid()));
        m.add(QStringLiteral("IFCRELASSIGNSTOGROUP(%1,$,$,$,(#%2),$,#%3)").arg(m.guid()).arg(a).arg(s));
        const auto idx = AiIfcModelIndex::loadFromFile(write("systems.ifc", m));
        QCOMPARE(idx.systems().size(), 1);
        QCOMPARE(idx.systems().first().name, QStringLiteral("В1"));
        QCOMPARE(idx.systems().first().memberStepIds, QList<int>{a});
        QVERIFY(idx.findByStepId(b)->systemNames.isEmpty());
    }

    // ------------------------------------------------------------------ entrance audit
    void auditDoesNotFlagPartsOfAnAssembly()
    {
        // IFC: a decomposed element is contained through its whole; its parts must not be contained separately
        // (IfcRelContainedInSpatialStructure, usage "Element Decomposition").
        Model m;
        const int stair = m.element("IFCSTAIR", "S", m.place(m.storeyPl, m.axis3(0, 0, 0)), 0);
        const int fl = m.element("IFCMEMBER", "F", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 1, 3, 1)}));
        m.aggregate(stair, {fl});
        m.contain({stair});
        const QJsonObject r = result(AiBimEngine::auditIfcModel({{"file_path", write("assembly.ifc", m)}}));
        for (const QJsonValue &v : r.value("issues").toArray())
            QVERIFY2(v.toObject().value("code").toString() != QLatin1String("orphan_elements_no_storey"), "part of an assembly reported as an orphan (error)");
    }

    void auditChecksGlobalIdCharacters()
    {
        // IfcGloballyUniqueId: 22 characters of 0-9 A-Z a-z _ $ and the first one is 0..3 (128 bits). "Z-!..." is invalid.
        Model m;
        m.contain({m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}), QStringLiteral("Z-! !000000000000000 0"))});
        const QJsonObject r = result(AiBimEngine::auditIfcModel({{"file_path", write("bad_guid.ifc", m)}}));
        bool found = false;
        for (const QJsonValue &v : r.value("issues").toArray()) found |= v.toObject().value("code").toString() == QLatin1String("invalid_global_id");
        QVERIFY2(found, "GlobalId with forbidden characters accepted");
    }

    void auditFindsDuplicateGlobalIdOfStoreys()
    {
        // GlobalId must be unique over all IfcRoot objects, storeys included.
        Model m;
        int pl2 = 0;
        const int s2 = m.addStorey("L2", 3, "3.", &pl2);
        m.aggregate(m.building, {s2});
        QByteArray t = m.text();
        QStringList st = stepLines(t, "IFCBUILDINGSTOREY");
        const QByteArray g1 = st.at(0).section(QLatin1Char('\''), 1, 1).toUtf8(), g2 = st.at(1).section(QLatin1Char('\''), 1, 1).toUtf8();
        t.replace(g2, g1);
        const QJsonObject r = result(AiBimEngine::auditIfcModel({{"file_path", write("dup_storey.ifc", t)}}));
        bool found = false;
        for (const QJsonValue &v : r.value("issues").toArray()) found |= v.toObject().value("code").toString() == QLatin1String("duplicate_global_id");
        QVERIFY2(found, "two storeys share one GlobalId and the audit does not say so");
    }

    // ------------------------------------------------------------------ clash detection
    void clashBasicCases()
    {
        // Correct behaviour, hand geometry: penetration 0.2; touching faces; full containment; 0.03 gap against 0.05 clearance; apart
        AiSpatialClashOptions o;
        o.clearanceMeters = .05;
        const auto wall = elem("A", aabb(0, 0, 0, 4, .2, 3));
        auto kind = [&](const AiAabb3d &b) {
            const auto r = AiSpatialClashEngine::checkDisciplines({wall}, {elem("B", b)}, o);
            return r.findings.isEmpty() ? QStringLiteral("none") : aiSpatialClashKindToString(r.findings.first().kind);
        };
        QCOMPARE(kind(aabb(1, -1, 1, 1.4, 1, 1.4)), QStringLiteral("confirmed_hard_clash"));
        QCOMPARE(kind(aabb(1, .2, 1, 1.4, 1, 1.4)), QStringLiteral("confirmed_touch_contact"));
        QCOMPARE(kind(aabb(1, .05, 1, 1.4, .15, 1.4)), QStringLiteral("confirmed_hard_clash"));
        QCOMPARE(kind(aabb(1, .23, 1, 1.4, 1, 1.4)), QStringLiteral("clearance_violation"));
        QCOMPARE(kind(aabb(1, .5, 1, 1.4, 1, 1.4)), QStringLiteral("none"));
    }

    void clashDiagonalClearanceUsesDistance()
    {
        // Edge to edge gap 0.04 in x and 0.04 in y: distance 0.0566 m > 0.05 m, no violation
        AiSpatialClashOptions o;
        o.clearanceMeters = .05;
        const auto r = AiSpatialClashEngine::checkDisciplines({elem("A", aabb(0, 0, 0, 1, 1, 1))}, {elem("B", aabb(1.04, 1.04, 0, 2, 2, 1))}, o);
        QCOMPARE(r.clearanceViolationCount, 0);
    }

    void clashRotatedPipeBesideColumnIsNotConfirmed()
    {
        // Pipe D100, axis along y = x from (0,0) to (4,4). Column 0.4 x 0.4 at x 3..3.4, y 0.5..0.9.
        // Nearest point of the column to the axis is (3, 0.9): (3 - 0.9)/sqrt(2) = 1.485 m, minus 0.05 = 1.435 m clear.
        Model m;
        const double c = 1 / std::sqrt(2.0);
        const int p = m.element("IFCPIPESEGMENT", "P", m.place(m.storeyPl, m.axis3(0, 0, 1, {c, c, 0}, {0, 0, 1})), m.shape({m.extrude(m.circle(.05), 4 * std::sqrt(2.0))}));
        const int col = m.element("IFCCOLUMN", "C", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(3, .5, 0, 3.4, .9, 3)}));
        m.contain({p, col});
        const QJsonObject r = result(clash(write("clash_rotated.ifc", m)));
        QVERIFY2(r.value("confirmed_hard_clash_count").toInt() == 0, "bodies 1.4 m apart are a confirmed hard clash");
    }

    void clashPipeThroughRotatedWallBesideOpening()
    {
        // Wall 6 x 0.3 x 3 at 45 deg with an opening 1.2 wide at 2.0..3.2 along the wall. Vertical-plane normal to the wall:
        // pipe D50 crosses it perpendicular at 3.4 along the wall, i.e. 0.2 - 0.025 m beside the opening => real clash.
        Model m;
        const int wp = m.place(m.storeyPl, m.rotZ(0, 0, 0, 45));
        const int w = m.element("IFCWALL", "W", wp, m.shape({m.box(0, 0, 0, 6, .3, 3)}));
        m.opening(w, m.place(wp, m.axis3(2, 0, 1)), m.shape({m.box(0, -1, 0, 1.2, 1.3, 1.5)}));
        const int p = m.element("IFCPIPESEGMENT", "P", m.place(wp, m.axis3(3.4, 0, 1.7, {0, 1, 0}, {1, 0, 0})), m.shape({m.extrude(m.circle(.025), .3)}));
        m.contain({w, p});
        const QJsonObject r = result(clash(write("clash_rotated_opening.ifc", m)));
        QVERIFY2(r.value("confirmed_hard_clash_count").toInt() == 1, "real clash hidden by the bounding box of the opening");
    }

    void clashUnsupportedGeometryIsReported()
    {
        // The duct goes through the clipped wall; the wall geometry cannot be read, so the answer "0 clashes" needs a warning.
        const QJsonObject r = clash(clippedWallFile());
        QVERIFY(r.value("ok").toBool());
        QVERIFY2(result(r).value("confirmed_hard_clash_count").toInt() == 1 || admitsIncomplete(r), "0 clashes, unreadable wall not mentioned");
    }

    void clashMepClassesOutsideTheListAreReported()
    {
        // A pump and a valve inside a column. IfcPump / IfcValve are IFC4 distribution elements.
        Model m;
        const int col = m.element("IFCCOLUMN", "C", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 1, 1, 3)}));
        const int a = m.element("IFCPUMP", "P", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(.5, .5, 0, 2, 2, 1)}));
        const int b = m.element("IFCVALVE", "V", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(-.5, .2, 1, .5, .4, 1.2)}));
        m.contain({col, a, b});
        const QJsonObject r = clash(write("clash_classes.ifc", m));
        QVERIFY2(result(r).value("confirmed_hard_clash_count").toInt() == 2 || admitsIncomplete(r), "pump and valve inside a column: 0 clashes, nothing reported");
    }

    void clashElementDoesNotClashWithItself()
    {
        // Two walls 5 m apart, both class lists = IfcWall: no clash at all
        Model m;
        const int a = m.element("IFCWALL", "A", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        const int b = m.element("IFCWALL", "B", m.place(m.storeyPl, m.axis3(0, 5, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        m.contain({a, b});
        const QJsonObject r = result(clash(write("clash_self.ifc", m), {{"classes_a", QJsonArray{"IFCWALL"}}, {"classes_b", QJsonArray{"IFCWALL"}}}));
        QCOMPARE(r.value("confirmed_hard_clash_count").toInt(), 0);
    }

    void clashPairIsReportedOnce()
    {
        // Two crossing walls with both class lists = IfcWall: one pair
        Model m;
        const int a = m.element("IFCWALL", "A", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        const int b = m.element("IFCWALL", "B", m.place(m.storeyPl, m.axis3(1, -1, 0)), m.shape({m.box(0, 0, 0, .2, 4, 3)}));
        m.contain({a, b});
        const QJsonObject r = result(clash(write("clash_pair.ifc", m), {{"classes_a", QJsonArray{"IFCWALL"}}, {"classes_b", QJsonArray{"IFCWALL"}}}));
        QCOMPARE(r.value("confirmed_hard_clash_count").toInt(), 1);
    }

    // ------------------------------------------------------------------ revision diff
    static Model diffModel(int firstId, double x, double rotDeg, double len, const QStringList &status)
    {
        Model m(Unit::M, QStringLiteral("IFC4"), firstId);
        const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.rotZ(x, 0, 0, rotDeg)), m.shape({m.box(0, 0, 0, len, .2, 3)}));
        for (int i = 0; i < status.size(); ++i) m.pset(w, QStringLiteral("Set%1").arg(i), {{QStringLiteral("Status"), status.at(i)}});
        m.contain({w});
        return m;
    }
    QJsonObject diff(const Model &a, const Model &b)
    {
        return result(AiBimEngine::diffIfcModels({{"file_path_old", write("diff_old.ifc", a)}, {"file_path_new", write("diff_new.ifc", b)}}));
    }

    void diffFindsMoveAndIgnoresRenumbering()
    {
        // Correct behaviour: shift 0.5 m is found; other step ids are not a change
        const QJsonObject r = diff(diffModel(1, 0, 0, 4, {"A"}), diffModel(5000, .5, 0, 4, {"A"}));
        QCOMPARE(r.value("moved_count").toInt(), 1);
        QVERIFY(!diff(diffModel(1, 0, 0, 4, {"A"}), diffModel(5000, 0, 0, 4, {"A"})).value("has_changes").toBool());
    }
    void diffFindsRotationInPlace()
    {
        QVERIFY2(diff(diffModel(1, 0, 0, 4, {}), diffModel(1, 0, 90, 4, {})).value("has_changes").toBool(),
                 "wall turned by 90 deg about its origin: has_changes = false");
    }
    void diffFindsChangedGeometryWithoutQuantities()
    {
        QVERIFY2(diff(diffModel(1, 0, 0, 4, {}), diffModel(1, 0, 0, 6, {})).value("has_changes").toBool(),
                 "wall length 4 m -> 6 m, model without Qto sets: has_changes = false");
    }
    void diffSeesEveryPropertySet()
    {
        // Property "Status" in three sets; the value is changed in one set at a time, each change must be reported
        int found = 0;
        for (int i = 0; i < 3; ++i) {
            QStringList s{"A", "B", "C"};
            const Model a = diffModel(1, 0, 0, 4, s);
            s[i] = QStringLiteral("CHANGED");
            const QJsonObject rd = diff(a, diffModel(1, 0, 0, 4, s)).value("revision_diff").toObject();
            found += rd.value("property_changed_count").toInt();
        }
        QCOMPARE(found, 3);
    }

    // ------------------------------------------------------------------ 2D slices
    void planOfPlainWallAndWindow()
    {
        // Correct behaviour: wall 6 x 0.3 at y 0..0.3, opening from 2.0 m, 1.2 m wide
        Model m;
        const int wp = m.place(m.storeyPl, m.axis3(0, 0, 0));
        const int w = m.element("IFCWALL", "W", wp, m.shape({m.box(0, 0, 0, 6, .3, 3)}));
        m.opening(w, m.place(wp, m.axis3(2, 0, 1)), m.shape({m.box(0, -.1, 0, 1.2, .4, 1.5)}));
        const int w2 = m.element("IFCWALL", "W2", m.place(m.storeyPl, m.axis3(0, 4, 0)), m.shape({m.box(0, 0, 0, 6, .3, 3)}));
        m.contain({w, w2});
        AiIfcSliceOptions o;
        o.views = QStringList{"plan"};
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(write("plan_plain.ifc", m), o, r, s, dx), qPrintable(r.error));
        QCOMPARE(s.boundaries.size(), 2);
        for (const auto &b : s.boundaries) {
            CLOSE(b.thicknessMm, 300, .01);
            CLOSE(std::fabs(b.endMm.xMm - b.startMm.xMm), 6000, .01);
            if (b.startMm.yMm < 1000) {
                QCOMPARE(b.cutouts.size(), 1);
                CLOSE(b.cutouts.first().offsetMm, 2000, .01);
                CLOSE(b.cutouts.first().widthMm, 1200, .01);
            }
        }
    }

    void planDrawsRotatedWallWithItsThickness()
    {
        // Wall 6 x 0.3 m at 45 deg: length 6000, thickness 300. Its bounding box is 4455 x 4455 mm.
        Model m;
        m.contain({m.element("IFCWALL", "W", m.place(m.storeyPl, m.rotZ(0, 0, 0, 45)), m.shape({m.box(0, 0, 0, 6, .3, 3)}))});
        AiIfcSliceOptions o;
        o.views = QStringList{"plan"};
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(write("plan_rotated.ifc", m), o, r, s, dx), qPrintable(r.error));
        double area = 0;
        for (const auto &b : s.boundaries) {
            for (const auto &poly : b.resolvedPolygonsMm) {
                double a = 0;
                for (int i = 0; i < poly.size(); ++i) { const auto &p = poly.at(i), &q = poly.at((i + 1) % poly.size()); a += p.xMm * q.yMm - q.xMm * p.yMm; }
                area += std::fabs(a) / 2e6;
            }
        }
        CLOSE(area, 1.8, 0.02); // cut area 6 x 0.3 m2
    }

    void planDimensionsAreNotAveraged()
    {
        // Room with 100 mm walls, outside 6000 x 4000. Any overall dimension that a plan may show in x is 6000 (faces),
        // 5900 (centre lines) or 5800 (clear). Same in y: 4000 / 3900 / 3800.
        Model m;
        auto wall = [&](double x0, double y0, double x1, double y1) { return m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(x0, y0, 0, x1, y1, 3)})); };
        m.contain({wall(0, 0, 6, .1), wall(0, 3.9, 6, 4), wall(0, 0, .1, 4), wall(5.9, 0, 6, 4)});
        AiIfcSliceOptions o;
        o.views = QStringList{"plan"};
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(write("plan_dims.ifc", m), o, r, s, dx), qPrintable(r.error));
        QVERIFY(!s.dimensionChains.isEmpty());
        for (const auto &c : s.dimensionChains) {
            const double span = c.stationsMm.last() - c.stationsMm.first();
            const QList<double> okVals = c.orientation == QLatin1String("horizontal") ? QList<double>{6000, 5900, 5800} : QList<double>{4000, 3900, 3800};
            bool ok = false;
            for (double v : okVals) ok |= std::fabs(span - v) < 1.5;
            QVERIFY2(ok, qPrintable(QStringLiteral("%1 dimension shows %2 mm").arg(c.orientation).arg(span)));
        }
    }

    void planReportsElementsItCannotDraw()
    {
        AiIfcSliceOptions o;
        o.views = QStringList{"plan"};
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(clippedWallFile(), o, r, s, dx), qPrintable(r.error));
        int walls = 0;
        for (const auto &b : s.boundaries) walls += b.kind == QLatin1String("segment");
        QVERIFY2(walls == 2 || admitsIncomplete(r.toJson()), qPrintable(QStringLiteral("%1 of 2 walls drawn, ok = true, nothing reported").arg(walls)));
    }

    void planOfSecondStoreyWithoutElevationAttribute()
    {
        // File of storeyElevationFallsBackToPlacement(): the wall on L2 is 7 m long, the wall on L1 is 4 m long
        storeyElevationFixtureOnly();
        AiIfcSliceOptions o;
        o.views = QStringList{"plan"};
        o.storeyName = QStringLiteral("L2");
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(m_dir + "/storey_no_elevation2.ifc", o, r, s, dx), qPrintable(r.error));
        QCOMPARE(s.boundaries.size(), 1);
        CLOSE(std::fabs(s.boundaries.first().endMm.xMm - s.boundaries.first().startMm.xMm), 7000, .01);
    }

    void planDrawsRoundColumnRound()
    {
        // Column D400 next to a wall: section area pi/4 * 0.4^2 = 0.12566 m2, not 0.16 (square 400 x 400)
        Model m;
        const int c = m.element("IFCCOLUMN", "C", m.place(m.storeyPl, m.axis3(2, 2, 0)), m.shape({m.extrude(m.circle(.2), 3)}));
        const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 6, .3, 3)}));
        m.contain({c, w});
        AiIfcSliceOptions o;
        o.views = QStringList{"plan"};
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(write("plan_round.ifc", m), o, r, s, dx), qPrintable(r.error));
        for (const auto &b : s.boundaries)
            QVERIFY2(b.kind != QLatin1String("rect"), "round column drawn as a hatched square");
    }

    void sectionAlongWallKeepsMaterialBesideWindow()
    {
        // Section plane y = 0.15 runs inside the wall 6 x 0.3 x 3. Window 1.2 x 1.5 => cut area 18 - 1.8 = 16.2 m2
        Model m;
        const int wp = m.place(m.storeyPl, m.axis3(0, 0, 0));
        const int w = m.element("IFCWALL", "W", wp, m.shape({m.box(0, 0, 0, 6, .3, 3)}));
        m.opening(w, m.place(wp, m.axis3(2, 0, 1)), m.shape({m.box(0, -.1, 0, 1.2, .4, 1.5)}));
        m.contain({w});
        AiIfcSliceOptions o;
        o.views = QStringList{"section"};
        o.hasSectionCutCoordM = true;
        o.sectionCutCoordM = .15;
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(write("section_along.ifc", m), o, r, s, dx), qPrintable(r.error));
        CLOSE(cutArea(s), 16.2, .01);
    }

    void sectionAcrossWallAndPosition()
    {
        // Correct behaviour: section x = 1 across the same wall gives 0.3 x 3 m
        Model m;
        m.contain({m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 6, .3, 3)})),
                   m.element("IFCWALL", "W2", m.place(m.storeyPl, m.axis3(0, 5, 0)), m.shape({m.box(0, 0, 0, 6, .3, 3)}))});
        AiIfcSliceOptions o;
        o.views = QStringList{"section"};
        o.sectionAxis = QStringLiteral("x");
        o.hasSectionCutCoordM = true;
        o.sectionCutCoordM = 1;
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(write("section_across.ifc", m), o, r, s, dx), qPrintable(r.error));
        QCOMPARE(s.boundaries.size(), 2);
        for (const auto &b : s.boundaries) {
            CLOSE(b.boundsMm.widthMm(), 300, .01);
            CLOSE(b.boundsMm.depthMm(), 3000, .01);
        }
    }

    void sectionOfGableRoofIsATriangle()
    {
        // Triangular prism, span 6 m, rise 2 m: cut area 6 * 2 / 2 = 6 m2, bounding box 12 m2
        Model m;
        const int prof = m.polyProfile({{0, 0}, {6, 0}, {3, 2}});
        const int ax = m.axis3(0, 0, 3, {1, 0, 0}, {0, 1, 0});
        const int roof = m.element("IFCROOF", "R", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.extrude(prof, 8, {0, 0, 1}, 0, ax)}));
        const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 8, .3, 3)}));
        m.contain({roof, w});
        AiIfcSliceOptions o;
        o.views = QStringList{"section"};
        o.sectionAxis = QStringLiteral("x");
        o.hasSectionCutCoordM = true;
        o.sectionCutCoordM = 4;
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(write("section_gable.ifc", m), o, r, s, dx), qPrintable(r.error));
        CLOSE(cutArea(s), 6.0 + 0.3 * 3.0, .01); // roof and wall
    }

    void sectionAcrossXIsNotAMirrorImage()
    {
        // y grows to the right on the sheet, so the viewer looks to -x: the box at x = 0 is behind the plane x = 2,
        // the box at x = 4 is behind the viewer.
        Model m;
        m.contain({m.element("IFCBUILDINGELEMENTPROXY", "Seen", m.place(m.storeyPl, m.axis3(0, 1, 0)), m.shape({m.box(0, 0, 0, 1, 1, 1)})),
                   m.element("IFCBUILDINGELEMENTPROXY", "Not seen", m.place(m.storeyPl, m.axis3(4, 6, 0)), m.shape({m.box(0, 0, 0, 1, 1, 1)}))});
        AiIfcSliceOptions o;
        o.views = QStringList{"section"};
        o.sectionAxis = QStringLiteral("x");
        o.hasSectionCutCoordM = true;
        o.sectionCutCoordM = 2;
        AiIfcSliceResult r; AiLayout2dScene s; double dx = 0;
        QVERIFY2(slice(write("section_view_side.ifc", m), o, r, s, dx), qPrintable(r.error));
        int lines = 0;
        for (const auto &sp : s.specialElements) {
            if (!sp.id.startsWith(QLatin1String("ifc_sec_bg"))) continue;
            ++lines;
            QVERIFY(sp.boundsMm.minX - dx > 900 && sp.boundsMm.maxX - dx < 2100);
        }
        QCOMPARE(lines, 4);
        QVERIFY2(!r.warnings.isEmpty(), "the plane cuts nothing, this must be said");
    }

    void meshWithTJointsIsAClosedBody()
    {
        // Unit cube, the top is split in two along x = 0.5, the side faces keep their long edges: closed, 1 m3
        Model m;
        const int pts = m.add(QStringLiteral("IFCCARTESIANPOINTLIST3D(((0.,0.,0.),(1.,0.,0.),(1.,1.,0.),(0.,1.,0.),(0.,0.,1.),(1.,0.,1.),(1.,1.,1.),(0.,1.,1.),(0.5,0.,1.),(0.5,1.,1.)))"));
        QStringList f;
        for (const char *l : {"1,4,3,2", "1,2,6,5", "2,3,7,6", "3,4,8,7", "4,1,5,8", "5,9,10,8", "9,6,7,10"})
            f << QStringLiteral("#%1").arg(m.add(QStringLiteral("IFCINDEXEDPOLYGONALFACE((%1))").arg(QLatin1String(l))));
        const int body = m.add(QStringLiteral("IFCPOLYGONALFACESET(#%1,.T.,(%2),$)").arg(pts).arg(f.join(QLatin1Char(','))));
        m.contain({m.element("IFCBUILDINGELEMENTPROXY", "Cube", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({body}, "Tessellation"))});
        const QString path = write("t_joints.ifc", m);
        const auto idx = AiIfcModelIndex::loadFromFile(path);
        const auto rep = AiIfcGeometryProvider::extractFromIfcFile(path, idx);
        QCOMPARE(rep.geometries.size(), 1);
        QVERIFY(rep.geometries.first().hasSolid);
        CLOSE(rep.geometries.first().netVolumeM3, 1.0, 1e-9);
    }

    void sceneShowsTheRealBody()
    {
        // Wall 6 x 0.3 x 3 with a window 1.2 x 1.5 and a round hole D0.4: V = 0.3 * (18 - 1.8 - pi 0.04) = 4.82230 m3.
        // Drawn lines without the round hole: 12 edges of the wall 37.2 m, two outlines 10.8 m and 4 reveals 1.2 m = 49.2 m.
        for (const bool withRound : {false, true}) {
            Model m;
            const int wp = m.place(m.storeyPl, m.axis3(0, 0, 0));
            const int w = m.element("IFCWALL", "W", wp, m.shape({m.box(0, 0, 0, 6, .3, 3)}));
            m.opening(w, m.place(wp, m.axis3(2, 0, 1)), m.shape({m.box(0, -.1, 0, 1.2, .5, 1.5)}));
            if (withRound) m.opening(w, m.place(wp, m.axis3(5, -.1, 1.5, {0, 1, 0}, {1, 0, 0})), m.shape({m.extrude(m.circle(.2), .5)}));
            // A pipe D0.3 through the round hole does not touch the wall, a light fixture inside the wall does
            const int p = m.element("IFCFLOWSEGMENT", "P", m.place(m.storeyPl, m.axis3(5, -1, 1.5, {0, 1, 0}, {1, 0, 0})), m.shape({m.extrude(m.circle(.15), 2.5)}));
            const int l = m.element("IFCFLOWTERMINAL", "L", m.place(m.storeyPl, m.axis3(1, .1, 2)), m.shape({m.box(0, 0, 0, .1, .1, .1)}));
            m.contain({w, p, l});
            AiIfc3dScene scene;
            QString err;
            QVERIFY2(scene.loadFromIfcFile(write("scene.ifc", m), &err), qPrintable(err));
            double vol = 0, lines = 0;
            for (const auto &e : scene.elements()) {
                if (e.ifcClass != QLatin1String("IFCWALL")) continue;
                QVERIFY(e.hasSolid);
                QCOMPARE(e.faceEdgeMasks.size(), e.surfaceFaces.size());
                for (int i = 0; i < e.surfaceFaces.size(); ++i) {
                    const auto &v = e.surfaceFaces.at(i).vertices;
                    for (int k = 1; k + 1 < v.size(); ++k) {
                        const AiVec3d a = v.at(0), b = v.at(k), c = v.at(k + 1);
                        vol += (a.x * (b.y * c.z - b.z * c.y) + a.y * (b.z * c.x - b.x * c.z) + a.z * (b.x * c.y - b.y * c.x)) / 6;
                    }
                    for (int k = 0; k < v.size(); ++k) {
                        const AiVec3d a = v.at(k), b = v.at((k + 1) % v.size());
                        if (e.faceEdgeMasks.at(i) >> k & 1u) lines += std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)) / 2;
                    }
                }
            }
            CLOSE(vol, withRound ? .3 * (16.2 - M_PI * .04) : .3 * 16.2, withRound ? 1e-3 : 1e-9);
            if (!withRound) CLOSE(lines, 49.2, 1e-6);
            // A horizontal section through the wall is filled, seen from above the pick lands on the cut
            AiIfc3dRenderOptions ro;
            ro.camera = AiIfc3dCamera::fromPreset("top");
            ro.clipZEnabled = true;
            ro.clipZMaxMeters = 1.2;
            const auto pick = scene.pickSurfacePoint(scene.projectToViewport({.5, .15, 1.2}, ro), ro);
            QVERIFY(pick.hit);
            CLOSE(pick.point.z, 1.2, 1e-6);
            const AiIfc3dClashReport rep = scene.findClashes();
            QVERIFY(rep.ok);
            QStringList names;
            for (const auto &c : rep.clashes) names << c.nameA;
            names.sort();
            QCOMPARE(names, withRound ? QStringList{"L"} : (QStringList{"L", "P"}));
        }
    }

    // ------------------------------------------------------------------ export from the Twin
    void exportHasSchemaAttributeCounts_data()
    {
        QTest::addColumn<QString>("schema");
        QTest::newRow("IFC4") << QStringLiteral("IFC4");
        QTest::newRow("IFC2X3") << QStringLiteral("IFC2X3");
    }
    void exportHasSchemaAttributeCounts()
    {
        // Attribute counts of the EXPRESS schemas (buildingSMART IFC2X3 TC1 / IFC4 ADD2 TC1); same numbers from
        // ifcopenshell schema_by_name(). On opening the IFC4 file IfcOpenShell logs VAL016 "Expected 9 attribute values, found 8"
        QFETCH(QString, schema);
        const bool i4 = schema == QLatin1String("IFC4");
        TwinOpts o;
        o.openings = QStringLiteral("{\"id\":\"O1\",\"mark\":\"OK-1\",\"kind\":\"window\",\"host_wall_id\":\"W1\",\"offset_mm\":1000,\"width_mm\":1200,\"height_mm\":1500,\"sill_mm\":900},"
                                    "{\"id\":\"O2\",\"mark\":\"D-1\",\"kind\":\"door\",\"host_wall_id\":\"W1\",\"offset_mm\":5000,\"width_mm\":900,\"height_mm\":2100,\"sill_mm\":0}");
        AiIfcBuildResult r;
        const QByteArray t = exportTwin(QStringLiteral("export_%1.ifc").arg(schema), twinJson(o), r, schema);
        QVERIFY2(!t.isEmpty(), qPrintable(r.error));
        const QList<std::tuple<const char *, int, int>> counts{{"IFCWALL", 9, 8}, {"IFCWINDOW", 13, 10}, {"IFCDOOR", 13, 10}, {"IFCOPENINGELEMENT", 9, 8},
                                                               {"IFCSLAB", 9, 9}, {"IFCCLASSIFICATION", 7, 4}, {"IFCCLASSIFICATIONREFERENCE", 6, 4},
                                                               {"IFCQUANTITYLENGTH", 5, 4}, {"IFCQUANTITYAREA", 5, 4}, {"IFCQUANTITYVOLUME", 5, 4}};
        QStringList bad;
        for (auto [cls, c4, c2] : counts) {
            const QStringList l = stepLines(t, QString::fromLatin1(cls));
            if (l.isEmpty()) continue;
            const int c = attributeCount(l.first());
            if (c != (i4 ? c4 : c2)) bad << QStringLiteral("%1 has %2 attributes, schema %3").arg(cls).arg(c).arg(i4 ? c4 : c2);
        }
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join("; ")));
    }

    void exportWallQuantitiesMatchGeometry()
    {
        // Correct behaviour: W1 8.0 x 0.2 x 3.0, window 1.2 x 1.5 and door 0.9 x 2.1 => net side area 24 - 1.8 - 1.89 = 20.31 m2
        TwinOpts o;
        o.openings = QStringLiteral("{\"id\":\"O1\",\"mark\":\"OK-1\",\"kind\":\"window\",\"host_wall_id\":\"W1\",\"offset_mm\":1000,\"width_mm\":1200,\"height_mm\":1500,\"sill_mm\":900},"
                                    "{\"id\":\"O2\",\"mark\":\"D-1\",\"kind\":\"door\",\"host_wall_id\":\"W1\",\"offset_mm\":5000,\"width_mm\":900,\"height_mm\":2100,\"sill_mm\":0}");
        AiIfcBuildResult r;
        QVERIFY2(!exportTwin("export_qto.ifc", twinJson(o), r).isEmpty(), qPrintable(r.error));
        const auto idx = AiIfcModelIndex::loadFromFile(m_dir + "/export_qto.ifc");
        bool seen = false;
        for (const auto &e : idx.elements()) {
            if (e.tag != QLatin1String("W1")) continue;
            seen = true;
            const auto q = e.quantitySets.value(QStringLiteral("Qto_WallBaseQuantities"));
            CLOSE(q.value("NetSideArea"), 20.31, 1e-4);
            CLOSE(q.value("NetVolume"), 4.062, 1e-4);
            CLOSE(q.value("Length"), 8.0, 1e-6);
        }
        QVERIFY(seen);
    }

    void exportKeepsGlobalIdsBetweenRevisions()
    {
        // IfcGloballyUniqueId identifies an object through its life. Axis C moves by 100 mm; W1 (axis A) is untouched,
        // so its GlobalId must stay, otherwise BCF links and revision diffs break.
        TwinOpts a, b;
        b.northY = 6100;
        AiIfcBuildResult r1, r2;
        const QByteArray t1 = exportTwin("export_rev1.ifc", twinJson(a), r1), t2 = exportTwin("export_rev2.ifc", twinJson(b), r2);
        QVERIFY(!t1.isEmpty() && !t2.isEmpty());
        QSet<QString> g1, g2;
        for (const QString &l : stepLines(t1, "IFCWALL")) g1 << l.section(QLatin1Char('\''), 1, 1);
        for (const QString &l : stepLines(t2, "IFCWALL")) g2 << l.section(QLatin1Char('\''), 1, 1);
        QCOMPARE(g1.size(), 4);
        QVERIFY2(g1 == g2, qPrintable(QStringLiteral("%1 of 4 walls keep their GlobalId").arg((g1 & g2).size())));
    }

    void exportDoesNotInventFireRating()
    {
        // The Twin has no fire data at all. A fire resistance class in the file is a made-up safety value.
        AiIfcBuildResult r;
        const QByteArray t = exportTwin("export_fire.ifc", twinJson({}), r);
        QVERIFY(!t.isEmpty());
        const QStringList l = stepLines(t, "IFCPROPERTYSINGLEVALUE").filter(QStringLiteral("'FireRating'"));
        QVERIFY2(l.isEmpty() || !r.warnings.isEmpty(), qPrintable(QStringLiteral("%1 invented ratings, e.g. %2").arg(l.size()).arg(l.value(0))));
    }

    void exportSlabFollowsLShapedPlan()
    {
        // L-shaped plan, axes 8 x 6 m minus notch 4 x 3 m. Outer faces +0.1 m, slab edge +0.1 m more:
        // 8.4 x 6.4 - 4 x 3 = 41.76 m2 (bounding rectangle 53.76 m2)
        TwinOpts o;
        o.lShape = true;
        AiIfcBuildResult r;
        QVERIFY2(!exportTwin("export_lshape.ifc", twinJson(o), r).isEmpty(), qPrintable(r.error));
        const auto idx = AiIfcModelIndex::loadFromFile(m_dir + "/export_lshape.ifc");
        for (const auto &e : idx.elements()) {
            if (e.ifcClass != QLatin1String("IFCSLAB")) continue;
            const double a = e.quantitySets.value(QStringLiteral("Qto_SlabBaseQuantities")).value("NetArea");
            QVERIFY2(std::fabs(a - 41.76) < 0.5 || !r.warnings.isEmpty(), qPrintable(QStringLiteral("slab NetArea %1 m2, expected 41.76, no warning").arg(a)));
        }
    }

    void exportLShapedRoomBodyMatchesArea()
    {
        // Room polygon 5 x 4 m with a 2 x 2 m notch = 16 m2, height 3 m => 48 m3 body; bounding box would be 60 m3
        TwinOpts o;
        o.rooms = QStringLiteral("{\"id\":\"R1\",\"number\":\"1\",\"name\":\"R\",\"level\":\"L1\",\"bounds_mm\":[200,200,5200,4200],"
                                 "\"polygon_mm\":[[200,200],[5200,200],[5200,2200],[3200,2200],[3200,4200],[200,4200]],\"area_m2\":16}");
        AiIfcBuildResult r;
        QVERIFY2(!exportTwin("export_lroom.ifc", twinJson(o), r).isEmpty(), qPrintable(r.error));
        const auto g = geometry(m_dir + "/export_lroom.ifc");
        bool seen = false;
        for (const auto &e : g.geometries) {
            if (e.ifcClass != QLatin1String("IFCSPACE")) continue;
            seen = true;
            QVERIFY2(std::fabs(e.netVolumeM3 - 48) < .01 || !r.warnings.isEmpty(), qPrintable(QStringLiteral("space body %1 m3, expected 48, no warning").arg(e.netVolumeM3)));
        }
        QVERIFY(seen);
    }

    void exportStairQuantityMatchesBody()
    {
        // The stair is exported as a full box 2.5 x 4.5 x 3.0 = 33.75 m3; the quantity set must describe that body.
        TwinOpts o;
        o.extra = QStringLiteral(",\"shafts\":[{\"id\":\"S1\",\"kind\":\"stair\",\"levels\":[\"L1\"],\"anchor\":{\"axis_x\":\"1\",\"axis_y\":\"A\",\"dx_mm\":200,\"dy_mm\":200},\"width_mm\":2500,\"depth_mm\":4500}]");
        AiIfcBuildResult r;
        QVERIFY2(!exportTwin("export_stair.ifc", twinJson(o), r).isEmpty(), qPrintable(r.error));
        const QString f = m_dir + "/export_stair.ifc";
        const auto idx = AiIfcModelIndex::loadFromFile(f);
        const auto g = geometry(f);
        bool seen = false;
        for (const auto &e : idx.elements()) {
            if (e.ifcClass != QLatin1String("IFCSTAIR")) continue;
            seen = true;
            CLOSE(g.findByStepId(e.address.stepId)->netVolumeM3, 33.75, 1e-3);
            QVERIFY2(std::fabs(e.volumeM3 - 33.75) < 1e-3 || !r.warnings.isEmpty(), qPrintable(QStringLiteral("NetVolume %1 m3 for a body of 33.75 m3, no warning").arg(e.volumeM3)));
        }
        QVERIFY(seen);
    }

    void exportFlatRoofThicknessIsNotInvented()
    {
        // Flat roof without a ridge elevation (it has none). A 1.6 m thick solid needs at least a warning.
        TwinOpts o;
        o.roof = QStringLiteral("{\"type\":\"flat\",\"base_level\":\"L1\",\"overhang_mm\":0}");
        AiIfcBuildResult r;
        QVERIFY2(!exportTwin("export_flat.ifc", twinJson(o), r).isEmpty(), qPrintable(r.error));
        const auto g = geometry(m_dir + "/export_flat.ifc");
        for (const auto &e : g.geometries) {
            if (e.ifcClass != QLatin1String("IFCROOF")) continue;
            const double h = e.worldBounds.max.z - e.worldBounds.min.z;
            QVERIFY2(h < 1.0 || !r.warnings.isEmpty(), qPrintable(QStringLiteral("flat roof is a solid %1 m thick (%2 m3), no warning").arg(h).arg(e.netVolumeM3)));
        }
    }

    void exportHipRoofGeometry()
    {
        // Correct behaviour. Plan 8.2 x 6.2 m, overhang 0, slope 45 deg: h = 3.1; ridge 2.0;
        // V = h * b / 6 * (2 a + r) = 3.1 * 6.2 / 6 * (16.4 + 2) = 58.9413 m3; slope area = plan / cos 45 = 71.8986 m2
        TwinOpts o;
        o.roof = QStringLiteral("{\"type\":\"hip\",\"base_level\":\"L1\",\"slope_deg\":45,\"overhang_mm\":0,\"ridge_axis\":\"x\"}");
        AiIfcBuildResult r;
        QVERIFY2(!exportTwin("export_hip.ifc", twinJson(o), r).isEmpty(), qPrintable(r.error));
        const QString f = m_dir + "/export_hip.ifc";
        const auto idx = AiIfcModelIndex::loadFromFile(f);
        for (const auto &e : idx.elements()) {
            if (e.ifcClass != QLatin1String("IFCROOF")) continue;
            CLOSE(geomOf(f, e.address.stepId).netVolumeM3, 58.9413, .01);
            CLOSE(e.quantitySets.value("Qto_RoofBaseQuantities").value("NetArea"), 71.8986, .01);
            CLOSE(e.volumeM3, 58.9413, .01);
        }
    }

    void exportMeshNodeInIfc2x3UsesExistingEntity()
    {
        // IfcTriangulatedFaceSet / IfcCartesianPointList3D were introduced in IFC4 and do not exist in IFC2X3
        TwinOpts o;
        o.nodes = QStringLiteral("{\"id\":\"N1\",\"kind\":\"part\",\"geometry_3d\":{\"kind\":\"mesh\",\"vertices_mm\":[[0,0,0],[1000,0,0],[0,1000,0],[0,0,1000]],\"faces\":[[0,2,1],[0,1,3],[1,2,3],[2,0,3]]}}");
        AiIfcBuildResult r;
        const QByteArray t = exportTwin("export_mesh2x3.ifc", twinJson(o), r, QStringLiteral("IFC2X3"));
        QVERIFY2(!t.contains("IFCTRIANGULATEDFACESET"), "IFC2X3 file contains IFCTRIANGULATEDFACESET");
    }

    void exportMepSegmentAndSystem()
    {
        // Correct behaviour: pipe D100 from (1,1,1) to (4,5,1) m: length 5 m, box half-width across = 0.05 * 4/5 = 0.04 in x, 0.03 in y
        TwinOpts o;
        o.extra = QStringLiteral(",\"mep\":{\"systems\":[{\"id\":\"V1\",\"name\":\"В1\",\"kind\":\"water\"}],\"segments\":[{\"id\":\"P1\",\"system\":\"V1\","
                                 "\"level\":\"L1\",\"kind\":\"pipe\",\"start_mm\":[1000,1000,1000],\"end_mm\":[4000,5000,1000],\"diameter_mm\":100}]}");
        AiIfcBuildResult r;
        QVERIFY2(!exportTwin("export_mep.ifc", twinJson(o), r).isEmpty(), qPrintable(r.error));
        const QString f = m_dir + "/export_mep.ifc";
        const auto idx = AiIfcModelIndex::loadFromFile(f);
        bool seen = false;
        for (const auto &e : idx.elements()) {
            if (e.tag != QLatin1String("P1")) continue;
            seen = true;
            QCOMPARE(e.ifcClass, QStringLiteral("IFCFLOWSEGMENT"));
            QCOMPARE(e.systemNames, QStringList{QStringLiteral("В1")});
            CLOSE(e.lengthM, 5.0, 1e-6);
            const auto b = geomOf(f, e.address.stepId).worldBounds;
            CLOSE(b.min.x, 0.96, .002); CLOSE(b.max.x, 4.04, .002);
            CLOSE(b.min.y, 0.97, .002); CLOSE(b.max.y, 5.03, .002);
            CLOSE(b.min.z, 0.95, .002); CLOSE(b.max.z, 1.05, .002);
        }
        QVERIFY(seen);
    }

    void exportGlobalIdsAreValidAndUnique()
    {
        // Correct behaviour: 22 characters, base64 alphabet of IFC, first character 0..3, no duplicates
        TwinOpts o;
        o.lShape = true;
        AiIfcBuildResult r;
        const QByteArray t = exportTwin("export_guid.ifc", twinJson(o), r);
        static const QRegularExpression rx(QStringLiteral("^#\\d+=IFC\\w+\\('([^']{22})',#"));
        static const QRegularExpression ok(QStringLiteral("^[0-3][0-9A-Za-z_$]{21}$"));
        QSet<QString> seen;
        for (const QString &l : QString::fromUtf8(t).split(QLatin1Char('\n'))) {
            const auto mt = rx.match(l);
            if (!mt.hasMatch()) continue;
            QVERIFY2(ok.match(mt.captured(1)).hasMatch(), qPrintable(l));
            QVERIFY2(!seen.contains(mt.captured(1)), qPrintable(l));
            seen << mt.captured(1);
        }
        QVERIFY(seen.size() > 30);
    }

    /// A three storey model with everything the exporter knows, in the units of the Twin (mm).
    static QByteArray richTwin()
    {
        return R"T({"schema_version":1,"domain":"aec_building_v1","project":{"code":"RICH","name":"Модель %1 'проба'","units":"mm"},
"parameters":{"slab_material":{"value":"Бетон B25"},"roof_material":"Мембрана","roof_thickness_mm":350},
"datums":{"x":[{"id":"1","coord_mm":0},{"id":"2","coord_mm":4000},{"id":"3","coord_mm":8000}],
"y":[{"id":"A","coord_mm":0},{"id":"B","coord_mm":3000},{"id":"C","coord_mm":6000}],
"z":[{"id":"L1","name":"Этаж 1","coord_mm":0,"meta":{"slab_thickness_mm":200,"clear_height_mm":3000}},
{"id":"L2","name":"Этаж 2","coord_mm":3300,"meta":{"slab_thickness_mm":200,"clear_height_mm":3000}},
{"id":"L3","name":"Этаж 3","coord_mm":6600,"meta":{"slab_thickness_mm":200,"clear_height_mm":2800}}]},
"nodes":[
{"id":"PLATE","kind":"plate","name":"Лист %2 6 мм","ifc_class":"IfcPlate","material":"C245","level":"L1","geometry_3d":{"kind":"box","min_mm":[0,0,0],"max_mm":[200,100,6]},"props":{"mass_kg":0.942,"set":[1,2],"note %1":"текст %3"}},
{"id":"PIPE","kind":"pipe","level":"L2","ifc_class":"IfcPipeSegment","geometry_3d":{"kind":"cylinder","radius_mm":0.8,"depth_mm":500,"origin_mm":[100,100,50],"axis_z":[1,1,0]}},
{"id":"GUSSET","kind":"plate","geometry_3d":{"kind":"extrude_polygon","polygon":[[0,0],[300,0],[300,100],[100,100],[100,300],[0,300]],"depth_mm":8,"origin_mm":[1000,0,0],"axis_z":[0,1,0],"axis_x":[1,0,0]}},
{"id":"LMESH","kind":"part","geometry_3d":{"kind":"mesh","vertices_mm":[[0,0,0],[300,0,0],[300,100,0],[100,100,0],[100,300,0],[0,300,0],[0,0,50],[300,0,50],[300,100,50],[100,100,50],[100,300,50],[0,300,50]],
"faces":[[0,1,2,3,4,5],[6,7,8,9,10,11],[0,1,7,6],[1,2,8,7],[2,3,9,8],[3,4,10,9],[4,5,11,10],[5,0,6,11]]}},
{"id":"SHEET","kind":"membrane","geometry_3d":{"kind":"mesh","vertices_mm":[[0,0,0],[1000,0,0],[1000,1000,200],[0,1000,0]],"faces":[[0,1,2,3]]}},
{"id":"MIXED","kind":"part","ifc_class":"IfcElementAssembly","geometry_3d":[{"kind":"box","min_mm":[0,0,0],"max_mm":[100,100,100]},{"kind":"mesh","vertices_mm":[[0,0,200],[100,0,200],[0,100,200],[0,0,300]],"faces":[[0,2,1],[0,1,3],[1,2,3],[2,0,3]]}]},
{"id":"FOOT","kind":"footing","ifc_class":"IfcFooting","geometry_3d":{"kind":"box","min_mm":[0,0,-900],"max_mm":[500,500,-600]}},
{"id":"BOLT","kind":"bolt","ifc_class":"IfcMechanicalFastener","geometry_3d":{"kind":"cylinder","radius_mm":10,"depth_mm":60}},
{"id":"CHAIR","kind":"chair","ifc_class":"IfcFurnishingElement","geometry_3d":{"kind":"box","origin_mm":[2000,1000,0],"size_mm":[450,450,900]}}],
"domain_data":{"wall_types":[{"id":"T","thickness_mm":200,"load_bearing":true,"material":"Кирпич %1"},{"id":"P","thickness_mm":100,"load_bearing":false}],
"walls":[WALLS],
"openings":[{"id":"O1","mark":"ОК-%1","kind":"window","host_wall_id":"L1_W1","offset_mm":1000,"width_mm":1200,"height_mm":1500,"sill_mm":900},
{"id":"O2","mark":"Д-1","kind":"door","host_wall_id":"L1_W1","offset_mm":5000,"width_mm":900,"height_mm":2100,"sill_mm":0}],
"rooms":[{"id":"R1","number":"101","name":"Кухня","level":"L1","polygon_mm":[[100,100],[7900,100],[7900,2900],[3900,2900],[3900,5900],[100,5900]],"area_m2":33.24}],
"shafts":[{"id":"ST","kind":"stair","levels":["L1","L2"],"anchor":{"axis_x":"1","axis_y":"A","dx_mm":300,"dy_mm":300},"width_mm":2000,"depth_mm":2500},
{"id":"VK","kind":"vent","levels":["L1","L2","L3"],"anchor":{"axis_x":"2","axis_y":"A","dx_mm":300,"dy_mm":300},"width_mm":400,"depth_mm":600}],
"roof":{"type":"flat","base_level":"L3","overhang_mm":300},
"mep":{"systems":[{"id":"V1","name":"В1","kind":"water"}],"segments":[{"id":"P1","system":"V1","level":"L1","kind":"pipe","start_mm":[1000,1000,1000],"end_mm":[4000,5000,1000],"diameter_mm":100}],
"terminals":[{"id":"T1","system":"V1","kind":"sink","position_mm":[1000,1000,900],"size_mm":[600,400,200]}],
"electrical_panels":[{"id":"SCH","name":"ЩР-1","level":"L1","host_wall_id":"L1_W1","offset_mm":3000,"groups":[]}]}}})T";
    }

    void exportedModelsFitTheirSchema_data()
    {
        QTest::addColumn<QString>("twin");
        QTest::addColumn<QString>("schema");
        for (const char *t : {"house", "rich", "generic"})
            for (const char *s : {"IFC4", "IFC2X3"}) QTest::newRow((QByteArray(t) + '_' + s).constData()) << QString::fromLatin1(t) << QString::fromLatin1(s);
    }
    void exportedModelsFitTheirSchema()
    {
        // Every record has the attribute count of its schema and every volume in the file is the volume of the body.
        // audit_ifc_reference.py checks the same files with the validator of IfcOpenShell.
        QFETCH(QString, twin);
        QFETCH(QString, schema);
        QByteArray json;
        if (twin == QLatin1String("house")) {
            QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath() + "/../../../examples/house_2f_pilot/00_Brief/project_twin.example.json");
            if (!f.open(QIODevice::ReadOnly)) QSKIP("the example house is not in this tree");
            json = f.readAll();
        } else if (twin == QLatin1String("rich")) {
            json = richTwin();
            QStringList walls;
            for (const char *lv : {"L1", "L2", "L3"}) {
                const char *w[][5] = {{"W1", "1", "A", "3", "A"}, {"W2", "3", "A", "3", "B"}, {"W3", "3", "B", "2", "B"},
                                      {"W4", "2", "B", "2", "C"}, {"W5", "2", "C", "1", "C"}, {"W6", "1", "C", "1", "A"}, {"IN", "2", "A", "2", "B"}};
                for (const auto &p : w)
                    walls << QStringLiteral("{\"id\":\"%1_%2\",\"level\":\"%1\",\"type\":\"%7\",\"from\":{\"axis_x\":\"%3\",\"axis_y\":\"%4\"},\"to\":{\"axis_x\":\"%5\",\"axis_y\":\"%6\"}}")
                                 .arg(QLatin1String(lv), QLatin1String(p[0]), QLatin1String(p[1]), QLatin1String(p[2]), QLatin1String(p[3]), QLatin1String(p[4]),
                                      QLatin1String(qstrcmp(p[0], "IN") ? "T" : "P"));
            }
            json.replace("WALLS", walls.join(QLatin1Char(',')).toUtf8());
        } else {
            json = R"T({"schema_version":1,"domain":"generic_v1","project":{"code":"GEN","name":"Агрегат"},"nodes":[
{"id":"N1","kind":"cabinet","props":{"width_mm":800,"depth_mm":600,"height_mm":2000}},{"id":"N2","kind":"group"}]})T";
        }
        AiIfcBuildResult r;
        const QString name = QStringLiteral("export_model_%1_%2.ifc").arg(twin, schema);
        const QByteArray t = exportTwin(name, json, r, schema);
        QVERIFY2(!t.isEmpty(), qPrintable(r.error));
        const QString path = m_dir + QLatin1Char('/') + name;
        const QJsonObject audit = result(AiBimEngine::auditIfcModel({{QStringLiteral("file_path"), path}}));
        for (const QJsonValue &v : audit.value(QStringLiteral("issues")).toArray())
            QVERIFY2(v.toObject().value(QStringLiteral("severity")) != QLatin1String("error"), qPrintable(v.toObject().value(QStringLiteral("message")).toString()));

        const auto idx = AiIfcModelIndex::loadFromFile(path);
        const auto g = AiIfcGeometryProvider::extractFromIfcFile(path, idx);
        QVERIFY(g.unsupportedByClass.isEmpty());
        int withVolume = 0;
        for (const auto &e : idx.elements()) {
            if (e.volumeM3 <= 0) continue;
            const auto *b = g.findByStepId(e.address.stepId);
            QVERIFY(b);
            ++withVolume;
            QVERIFY2(std::fabs(e.volumeM3 - b->netVolumeM3) < 1e-4 + 1e-4 * e.volumeM3,
                     qPrintable(QStringLiteral("%1 %2: %3 m3 in the file, body %4").arg(e.ifcClass, e.tag).arg(e.volumeM3).arg(b->netVolumeM3)));
        }
        QVERIFY(withVolume > 0);
        for (const char *made : {"'FireRating'", "IFCCLASSIFICATION", "'C32'", "Monolith"}) QVERIFY2(!t.contains(made), made);
        if (twin != QLatin1String("rich")) return;

        QHash<QString, double> vol;
        for (const auto &e : idx.elements()) {
            const auto *b = g.findByStepId(e.address.stepId);
            vol.insert(e.tag, b ? b->netVolumeM3 : -1);
        }
        CLOSE(vol.value("PLATE"), 0.2 * 0.1 * 0.006, 1e-9); // a 6 mm sheet, not 10 mm
        CLOSE(vol.value("GUSSET"), 0.05 * 0.008, 1e-9);
        CLOSE(vol.value("LMESH"), 0.05 * 0.05, 1e-9);       // concave faces, wound in different directions
        CLOSE(vol.value("MIXED"), 0.001 + 0.001 / 6, 1e-9);
        CLOSE(vol.value("ROOF-1"), (8.8 * 6.8 - 4 * 3) * 0.35, 1e-6); // L-shaped, overhang 0.3 m from the outer faces
        // Slab edge 41.76 m2. The stair passes only the slab of L2, the shaft those of L2 and L3; the lowest slab stays whole
        CLOSE(vol.value("SLAB-L1"), 41.76 * .2, 1e-6);
        CLOSE(vol.value("SLAB-L2"), (41.76 - 5.0 - 0.24) * .2, 1e-6);
        CLOSE(vol.value("SLAB-L3"), (41.76 - 0.24) * .2, 1e-6);
        QVERIFY(t.contains("%1") && !t.contains("IFCPUMP"));
        for (const auto &e : idx.elements())
            if (e.tag == QLatin1String("PLATE")) {
                QCOMPARE(e.name, QStringLiteral("Лист %2 6 мм"));
                QCOMPARE(e.ifcClass, QStringLiteral("IFCPLATE"));
                QCOMPARE(e.effectiveProperties().value("note %1"), QStringLiteral("текст %3"));
                QCOMPARE(e.effectiveProperties().value("set"), QStringLiteral("[1,2]"));
            } else if (e.tag == QLatin1String("L1_IN")) {
                QCOMPARE(e.effectiveProperties().value("IsExternal").toLower(), QStringLiteral("false"));
            } else if (e.tag == QLatin1String("L1_W3")) {
                QCOMPARE(e.effectiveProperties().value("IsExternal").toLower(), QStringLiteral("true"));
            } else if (e.tag == QLatin1String("PIPE")) {
                QCOMPARE(e.ifcClass, schema == QLatin1String("IFC4") ? QStringLiteral("IFCPIPESEGMENT") : QStringLiteral("IFCBUILDINGELEMENTPROXY"));
            }
        const QString said = r.warnings.join(QLatin1Char('|'));
        QVERIFY(said.contains(QLatin1String("SHEET"))); // an open mesh has no volume
        QCOMPARE(said.contains(QLatin1String("IFCPIPESEGMENT")), schema == QLatin1String("IFC2X3"));
    }

    void exportOutlineOfFreePlans()
    {
        // Slab edge = outer wall faces + 0.1 m, walls 0.2 m thick, so 0.2 m from the axes on every side.
        const auto twin = [](const QString &walls) {
            return QStringLiteral("{\"schema_version\":1,\"domain\":\"aec_building_v1\",\"project\":{\"code\":\"P\",\"name\":\"P\"},\"datums\":{"
                                  "\"x\":[{\"id\":\"1\",\"coord_mm\":0},{\"id\":\"2\",\"coord_mm\":90000}],\"y\":[{\"id\":\"A\",\"coord_mm\":0},{\"id\":\"B\",\"coord_mm\":90000}],"
                                  "\"z\":[{\"id\":\"L1\",\"coord_mm\":0,\"meta\":{\"slab_thickness_mm\":200,\"clear_height_mm\":3000}}]},"
                                  "\"domain_data\":{\"wall_types\":[{\"id\":\"T\",\"thickness_mm\":200}],\"walls\":[") + walls + QStringLiteral("],\"openings\":[],\"rooms\":[],\"shafts\":[]}}");
        };
        const auto wall = [](int n, double x0, double y0, double x1, double y1) {
            return QStringLiteral("{\"id\":\"W%1\",\"level\":\"L1\",\"type\":\"T\",\"from\":{\"axis_x\":\"1\",\"axis_y\":\"A\",\"dx_mm\":%2,\"dy_mm\":%3},"
                                  "\"to\":{\"axis_x\":\"1\",\"axis_y\":\"A\",\"dx_mm\":%4,\"dy_mm\":%5}}").arg(n).arg(x0).arg(y0).arg(x1).arg(y1);
        };
        struct Case { const char *name; QStringList walls; double area; bool warns; };
        const QList<Case> cases{
            // Square of 6 m on its corner: side 6.4 m
            {"diamond", {wall(1, 0, 0, 4242.640687, 4242.640687), wall(2, 4242.640687, 4242.640687, 0, 8485.281374),
                         wall(3, 0, 8485.281374, -4242.640687, 4242.640687), wall(4, -4242.640687, 4242.640687, 0, 0)}, 6.4 * 6.4, false},
            // Two walls run through to the outer faces, the other two stop at their inner faces; a free wall sticks out
            {"faces", {wall(1, 0, 0, 6000, 0), wall(2, 0, 4000, 6000, 4000), wall(3, 100, 100, 100, 3900), wall(4, 5900, 100, 5900, 3900),
                       wall(5, 5900, 2000, 9000, 2000)}, 6.2 * 4.4, false},
            // Two houses on one sheet
            {"two", {wall(1, 0, 0, 4000, 0), wall(2, 4000, 0, 4000, 4000), wall(3, 4000, 4000, 0, 4000), wall(4, 0, 4000, 0, 0),
                     wall(5, 10000, 0, 13000, 0), wall(6, 13000, 0, 13000, 3000), wall(7, 13000, 3000, 10000, 3000), wall(8, 10000, 3000, 10000, 0)},
             4.4 * 4.4 + 3.4 * 3.4, false},
            // Not closed: the box of the plan is used and this is said
            {"open", {wall(1, 0, 0, 6000, 0), wall(2, 0, 4000, 6000, 4000)}, 6.2 * 4.4, true}};
        for (const Case &c : cases) {
            AiIfcBuildResult r;
            const QString name = QStringLiteral("export_plan_%1.ifc").arg(QLatin1String(c.name));
            QVERIFY2(!exportTwin(name, twin(c.walls.join(QLatin1Char(','))).toUtf8(), r).isEmpty(), qPrintable(r.error));
            const auto g = geometry(m_dir + QLatin1Char('/') + name);
            double v = 0;
            for (const auto &e : g.geometries) if (e.ifcClass == QLatin1String("IFCSLAB")) v += e.netVolumeM3;
            QVERIFY2(std::fabs(v / .2 - c.area) < 1e-3, qPrintable(QStringLiteral("%1: slab %2 m2, expected %3").arg(QLatin1String(c.name)).arg(v / .2).arg(c.area)));
            QCOMPARE(!r.warnings.isEmpty(), c.warns);
        }
    }

    void exportNamesWhatItLeavesOut()
    {
        // A model with defects exported with fail_on_validation_errors=false: nothing disappears without a word.
        AiBuildingIr ir;
        QString err;
        TwinOpts o;
        o.openings = QStringLiteral("{\"id\":\"LOST\",\"kind\":\"door\",\"host_wall_id\":\"NOPE\",\"offset_mm\":100,\"width_mm\":900,\"height_mm\":2100,\"sill_mm\":0},"
                                    "{\"id\":\"TALL\",\"kind\":\"window\",\"host_wall_id\":\"W1\",\"offset_mm\":1000,\"width_mm\":900,\"height_mm\":2500,\"sill_mm\":900}");
        o.nodes = QStringLiteral("{\"id\":\"PLAIN\",\"kind\":\"thing\"},{\"id\":\"BLOB\",\"kind\":\"thing\",\"geometry_3d\":{\"kind\":\"nurbs\"}},"
                                 "{\"id\":\"FAR\",\"kind\":\"thing\",\"level\":\"L9\",\"ifc_class\":\"IfcSpaceship\",\"geometry_3d\":{\"kind\":\"box\",\"min_mm\":[0,0,0],\"max_mm\":[1,1,1]}}");
        o.roof = QStringLiteral("{\"type\":\"mansard\",\"base_level\":\"L1\"}");
        QVERIFY2(AiBuildingIr::fromJson(QJsonDocument::fromJson(twinJson(o)).object(), ir, &err), qPrintable(err));
        AiIfcBuildOptions opt;
        opt.failOnValidationErrors = false;
        opt.outputPath = m_dir + "/export_defects.ifc";
        AiIfcBuildResult r;
        QVERIFY2(AiIfcBuilder::buildFromBuildingIr(ir, opt, r), qPrintable(r.error));
        const QString said = r.toJson().value(QStringLiteral("warnings")).toVariant().toStringList().join(QLatin1Char('|'));
        for (const char *w : {"LOST", "TALL", "PLAIN", "BLOB", "L9", "IFCSPACESHIP", "mansard", "уклон"})
            QVERIFY2(said.contains(QString::fromUtf8(w)), qPrintable(QString::fromUtf8(w) + QStringLiteral(" is not in: ") + said));
    }

    // ------------------------------------------------------------------ BCF and requirements
    QByteArray bcfPart(const QString &path, const QString &suffix)
    {
        AiOoxmlArchive a;
        QString e;
        if (!a.open(path, AiOoxmlArchive::effectiveDefaultLimits(), &e)) return {};
        const QStringList p = a.matchingParts(QString(), suffix);
        QByteArray b;
        if (!p.isEmpty()) a.readPart(p.first(), b, &e);
        return b;
    }

    void bcf21HasRequiredElements()
    {
        // buildingSMART BCF 2.1: markup.xsd - Topic/CreationDate is mandatory; visinfo.xsd - Components/Visibility is mandatory
        AiBcfTopic t;
        t.title = QStringLiteral("T");
        t.ifcGlobalId = QStringLiteral("0000000000000000000001");
        const QString f = m_dir + "/t21.bcfzip";
        QVERIFY(AiBcfIssueExporter::exportBcfZip(f, {t}, QStringLiteral("2.1")).ok);
        QStringList miss;
        if (!bcfPart(f, "markup.bcf").contains("<CreationDate>")) miss << "Topic/CreationDate";
        if (!bcfPart(f, ".bcfv").contains("<Visibility")) miss << "Components/Visibility";
        QVERIFY2(miss.isEmpty(), qPrintable(QStringLiteral("missing: ") + miss.join(", ")));
    }

    void bcf30HasRequiredParts()
    {
        // BCF 3.0: extensions.xml is a mandatory file; Viewpoints is a child of Topic; PerspectiveCamera/AspectRatio is mandatory
        AiBcfTopic t;
        t.title = QStringLiteral("T");
        const QString f = m_dir + "/t30.bcfzip";
        QVERIFY(AiBcfIssueExporter::exportBcfZip(f, {t}, QStringLiteral("3.0")).ok);
        QStringList miss;
        if (bcfPart(f, "extensions.xml").isEmpty()) miss << "extensions.xml";
        if (!bcfPart(f, ".bcfv").contains("<AspectRatio>")) miss << "PerspectiveCamera/AspectRatio";
        const QByteArray mk = bcfPart(f, "markup.bcf");
        if (mk.indexOf("<Viewpoints") > mk.indexOf("</Topic>")) miss << "Topic/Viewpoints";
        QVERIFY2(miss.isEmpty(), qPrintable(QStringLiteral("missing: ") + miss.join(", ")));
    }

    void bcfCameraLooksAtTheClearanceViolation()
    {
        // Wall at x = 100..104, pipe 0.03 m beside it; the camera must be near x = 100, not near the origin
        Model m;
        const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(100, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        const int p = m.element("IFCPIPESEGMENT", "P", m.place(m.storeyPl, m.axis3(102, .33, 0)), m.shape({m.extrude(m.circle(.1), 3)}));
        m.contain({w, p});
        const QString f = m_dir + "/clearance.bcfzip";
        const QJsonObject r = clash(write("clearance.ifc", m), {{"clearance_m", .05}, {"output_bcf_path", f}});
        QCOMPARE(result(r).value("clearance_violation_count").toInt(), 1);
        const QByteArray v = bcfPart(f, ".bcfv");
        const int i = v.indexOf("<X>", v.indexOf("<CameraViewPoint>")) + 3;
        const double x = v.mid(i, v.indexOf("</X>", i) - i).toDouble();
        QVERIFY2(std::fabs(x - 102) < 20, qPrintable(QStringLiteral("camera x = %1, violation at x = 102").arg(x)));
    }

    void cleanModelWithBcfPathIsNotAnError()
    {
        // No clashes at all is the best possible answer, the call must not fail because of the requested BCF file
        Model m;
        const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        const int p = m.element("IFCPIPESEGMENT", "P", m.place(m.storeyPl, m.axis3(1, 3, 0)), m.shape({m.extrude(m.circle(.1), 3)}));
        m.contain({w, p});
        const QJsonObject r = clash(write("clean.ifc", m), {{"output_bcf_path", m_dir + "/clean.bcfzip"}});
        QVERIFY2(r.value("ok").toBool(), qPrintable(r.value("error").toString()));
    }

    void requirementRulesThatCannotBeEvaluatedAreReported()
    {
        // Unknown quantity name and broken regular expression: the rule is unusable, elements must not be blamed for it
        Model m;
        const int w = m.element("IFCWALL", "W", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 3)}));
        m.pset(w, "Pset_WallCommon", {{"FireRating", "EI 60"}});
        m.quantities(w, {{"LENGTH", "Height", "3."}});
        m.contain({w});
        const auto idx = AiIfcModelIndex::loadFromFile(write("rules.ifc", m));
        AiInfoRequirementRule q, x;
        q.ruleId = "Q"; q.ruleKind = "min_quantity"; q.targetIfcClass = "IFCWALL"; q.propertyName = "Height"; q.minQuantity = 2.5;
        x.ruleId = "X"; x.ruleKind = "property_regex"; x.targetIfcClass = "IFCWALL"; x.propertyName = "FireRating"; x.expectedPattern = "EI (60";
        const auto r = AiBcfIssueExporter::checkModelRequirements(idx, {q, x});
        QVERIFY2(r.findings.isEmpty() && r.unhandledRuleCount >= 1,
                 qPrintable(QStringLiteral("%1 false findings, unhandled %2: %3").arg(r.findings.size()).arg(r.unhandledRuleCount).arg(r.findings.isEmpty() ? QString() : r.findings.first().message)));
    }

private:
    void storeyElevationFixtureOnly()
    {
        Model m;
        int pl2 = 0;
        const int s2 = m.addStorey("L2", 3.0, "$", &pl2);
        m.aggregate(m.building, {s2});
        const int a = m.element("IFCWALL", "W1", m.place(m.storeyPl, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 4, .2, 2.8)}));
        const int b = m.element("IFCWALL", "W2", m.place(pl2, m.axis3(0, 0, 0)), m.shape({m.box(0, 0, 0, 7, .2, 2.8)}));
        m.contain({a});
        m.contain({b}, s2);
        write("storey_no_elevation2.ifc", m);
    }
};

QTEST_GUILESS_MAIN(AuditIfc)
#include "tst_AuditIfc.moc"
