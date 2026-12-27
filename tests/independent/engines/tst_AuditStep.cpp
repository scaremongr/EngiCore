// Independent audit of AiStepExchange and AiParametric3dEngine.
//
// STEP inputs are produced by the small B-rep writer below, not by the engine. Every fixture was read back with
// OpenCascade 8.0 (audit_step_occ.py fixtures): valid closed solids with the volumes used here as expected values.
// Other expected values are closed-form; the formula is written next to the check.
// Set AUDIT_STEP_DUMP=<dir> to keep the generated files for audit_step_occ.py.
#include "engineering/AiParametric3dEngine.h"
#include "engineering/AiStepExchange.h"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct V { double x = 0, y = 0, z = 0; };
V sub(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V unit(V a) { const double l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); return {a.x / l, a.y / l, a.z / l}; }
V neg(V a) { return {-a.x, -a.y, -a.z}; }

using Loop = QList<V>;
/// Planar face: loops[0] runs counter-clockwise around the outward normal n, further loops are holes (clockwise).
struct Face { QList<Loop> loops; V n; };

QList<Face> prism(const Loop &ccw, const QList<Loop> &holesCcw, double z0, double z1)
{
    auto at = [](const Loop &l, double z, bool rev) {
        Loop o;
        for (const V &p : l) o.append({p.x, p.y, z});
        if (rev) std::reverse(o.begin(), o.end());
        return o;
    };
    Face top{{at(ccw, z1, false)}, {0, 0, 1}};
    Face bottom{{at(ccw, z0, true)}, {0, 0, -1}};
    for (const Loop &h : holesCcw) {
        top.loops.append(at(h, z1, true));
        bottom.loops.append(at(h, z0, false));
    }
    QList<Face> f{top, bottom};
    auto walls = [&](const Loop &l) {
        for (int i = 0; i < l.size(); ++i) {
            const V a = l.at(i), b = l.at((i + 1) % l.size());
            f.append(Face{{{{a.x, a.y, z0}, {b.x, b.y, z0}, {b.x, b.y, z1}, {a.x, a.y, z1}}},
                          unit(cross(sub(b, a), {0, 0, 1}))});
        }
    };
    walls(ccw);
    for (Loop h : holesCcw) {
        std::reverse(h.begin(), h.end());
        walls(h);
    }
    return f;
}

Loop rect(double x0, double y0, double x1, double y1) { return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}; }

/// Minimal ISO 10303-21 writer of exact boundary representations (AP214 entity set).
class StepWriter
{
public:
    enum Unit { Mm, InchSiFirst, Foot };
    explicit StepWriter(Unit u = Mm)
    {
        appCtx = add("APPLICATION_CONTEXT('automotive design')");
        add(QStringLiteral("APPLICATION_PROTOCOL_DEFINITION('international standard','automotive_design',2000,#%1)").arg(appCtx));
        pc = add(QStringLiteral("PRODUCT_CONTEXT('',#%1,'mechanical')").arg(appCtx));
        pdc = add(QStringLiteral("PRODUCT_DEFINITION_CONTEXT('part definition',#%1,'design')").arg(appCtx));
        int len = add("(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.))");
        if (u != Mm) {
            // An instance may reference any other instance: the order of units in the file has no meaning.
            const double f = (u == Foot) ? 304.8 : 25.4;
            const int dim = add("DIMENSIONAL_EXPONENTS(1.,0.,0.,0.,0.,0.,0.)");
            const int m = add(QStringLiteral("LENGTH_MEASURE_WITH_UNIT(LENGTH_MEASURE(%1),#%2)").arg(f).arg(len));
            len = add(QStringLiteral("(CONVERSION_BASED_UNIT('%1',#%2)LENGTH_UNIT()NAMED_UNIT(#%3))")
                          .arg(u == Foot ? "FOOT" : "INCH").arg(m).arg(dim));
            scale = 1.0 / f;
        }
        const int ang = add("(NAMED_UNIT(*)PLANE_ANGLE_UNIT()SI_UNIT($,.RADIAN.))");
        const int sol = add("(NAMED_UNIT(*)SI_UNIT($,.STERADIAN.)SOLID_ANGLE_UNIT())");
        const int unc = add(QStringLiteral("UNCERTAINTY_MEASURE_WITH_UNIT(LENGTH_MEASURE(1.E-06),#%1,'distance_accuracy_value','')").arg(len));
        ctx = add(QStringLiteral("(GEOMETRIC_REPRESENTATION_CONTEXT(3)GLOBAL_UNCERTAINTY_ASSIGNED_CONTEXT((#%1))"
                                 "GLOBAL_UNIT_ASSIGNED_CONTEXT((#%2,#%3,#%4))REPRESENTATION_CONTEXT('',''))").arg(unc).arg(len).arg(ang).arg(sol));
        world = axis({0, 0, 0}, {0, 0, 1}, {1, 0, 0});
    }

    int add(const QString &e) { lines.append(QStringLiteral("#%1=%2;").arg(++id).arg(e)); return id; }

    /// Where flip[i] is set, the supporting plane points into the material and same_sense is .F.; the loop is the same
    /// because ISO 10303-42 orients it around the face normal, not the surface normal. OpenCascade writes such faces.
    int shell(const QList<Face> &faces, const QList<bool> &flips = {})
    {
        QHash<QString, int> vert, edge;
        auto key = [](V p) { return QStringLiteral("%1/%2/%3").arg(p.x).arg(p.y).arg(p.z); };
        auto vtx = [&](V p) {
            int &v = vert[key(p)];
            if (!v) v = add(QStringLiteral("VERTEX_POINT('',#%1)").arg(point(p)));
            return v;
        };
        QStringList refs;
        for (int fi = 0; fi < faces.size(); ++fi) {
            const Face &f = faces.at(fi);
            const bool flip = flips.value(fi, false);
            QStringList bounds;
            for (int li = 0; li < f.loops.size(); ++li) {
                const Loop &l = f.loops.at(li);
                QStringList oes;
                for (int i = 0; i < l.size(); ++i) {
                    const V a = l.at(i), b = l.at((i + 1) % l.size());
                    int e = edge.value(key(a) + '>' + key(b));
                    bool same = true;
                    if (!e) { e = edge.value(key(b) + '>' + key(a)); same = !e; }
                    if (!e) {
                        const int vec = add(QStringLiteral("VECTOR('',#%1,1.)").arg(dir(unit(sub(b, a)))));
                        const int line = add(QStringLiteral("LINE('',#%1,#%2)").arg(point(a)).arg(vec));
                        const int va = vtx(a), vb = vtx(b);
                        e = add(QStringLiteral("EDGE_CURVE('',#%1,#%2,#%3,.T.)").arg(va).arg(vb).arg(line));
                        edge.insert(key(a) + '>' + key(b), e);
                    }
                    oes << QStringLiteral("#%1").arg(add(QStringLiteral("ORIENTED_EDGE('',*,*,#%1,%2)").arg(e).arg(same ? ".T." : ".F.")));
                }
                const int loop = add(QStringLiteral("EDGE_LOOP('',(%1))").arg(oes.join(',')));
                bounds << QStringLiteral("#%1").arg(add(QStringLiteral("%1('',#%2,.T.)").arg(li ? "FACE_BOUND" : "FACE_OUTER_BOUND").arg(loop)));
            }
            const Loop &o = f.loops.first();
            const int pl = add(QStringLiteral("PLANE('',#%1)").arg(axis(o.at(0), flip ? neg(f.n) : f.n, unit(sub(o.at(1), o.at(0))))));
            refs << QStringLiteral("#%1").arg(add(QStringLiteral("ADVANCED_FACE('',(%1),#%2,%3)").arg(bounds.join(',')).arg(pl).arg(flip ? ".F." : ".T.")));
        }
        return add(QStringLiteral("CLOSED_SHELL('',(%1))").arg(refs.join(',')));
    }
    int solid(const QList<Face> &f) { return add(QStringLiteral("MANIFOLD_SOLID_BREP('',#%1)").arg(shell(f))); }
    int solidWithVoid(const QList<Face> &outer, const QList<Face> &cavity)
    {
        const int o = shell(outer);
        const int c = add(QStringLiteral("ORIENTED_CLOSED_SHELL('',*,#%1,.F.)").arg(shell(cavity)));
        return add(QStringLiteral("BREP_WITH_VOIDS('',#%1,(#%2))").arg(o).arg(c));
    }

    struct CircleEdge { int edge; int vertex; };
    CircleEdge circle(double cx, double cy, double z, double r)
    {
        const int v = add(QStringLiteral("VERTEX_POINT('',#%1)").arg(point({cx + r, cy, z})));
        const int c = add(QStringLiteral("CIRCLE('',#%1,%2)").arg(axis({cx, cy, z}, {0, 0, 1}, {1, 0, 0})).arg(num(r * scale)));
        return {add(QStringLiteral("EDGE_CURVE('',#%1,#%1,#%2,.T.)").arg(v).arg(c)), v};
    }
    QString oe(int e, bool fwd) { return QStringLiteral("#%1").arg(add(QStringLiteral("ORIENTED_EDGE('',*,*,#%1,%2)").arg(e).arg(fwd ? ".T." : ".F."))); }
    QString bound(const char *kind, const QStringList &oes)
    {
        const int l = add(QStringLiteral("EDGE_LOOP('',(%1))").arg(oes.join(',')));
        return QStringLiteral("#%1").arg(add(QStringLiteral("%1('',#%2,.T.)").arg(kind).arg(l)));
    }
    /// Cylindrical wall between two circles; outward=false for the wall of a hole.
    QString cylWall(double cx, double cy, double z0, double r, CircleEdge lo, CircleEdge hi, bool outward)
    {
        const int vec = add(QStringLiteral("VECTOR('',#%1,1.)").arg(dir({0, 0, 1})));
        const int ln = add(QStringLiteral("LINE('',#%1,#%2)").arg(point({cx + r, cy, z0})).arg(vec));
        const int seam = add(QStringLiteral("EDGE_CURVE('',#%1,#%2,#%3,.T.)").arg(lo.vertex).arg(hi.vertex).arg(ln));
        const QStringList l = outward ? QStringList{oe(lo.edge, true), oe(seam, true), oe(hi.edge, false), oe(seam, false)}
                                      : QStringList{oe(seam, true), oe(hi.edge, true), oe(seam, false), oe(lo.edge, false)};
        const QString b = bound("FACE_OUTER_BOUND", l);
        const int s = add(QStringLiteral("CYLINDRICAL_SURFACE('',#%1,%2)").arg(axis({cx, cy, z0}, {0, 0, 1}, {1, 0, 0})).arg(num(r * scale)));
        return QStringLiteral("#%1").arg(add(QStringLiteral("ADVANCED_FACE('',(%1),#%2,%3)").arg(b).arg(s).arg(outward ? ".T." : ".F.")));
    }
    int cylinder(double r, double h)
    {
        const CircleEdge lo = circle(0, 0, 0, r), hi = circle(0, 0, h, r);
        QStringList f{cylWall(0, 0, 0, r, lo, hi, true)};
        const int pt = add(QStringLiteral("PLANE('',#%1)").arg(axis({0, 0, h}, {0, 0, 1}, {1, 0, 0})));
        f << QStringLiteral("#%1").arg(add(QStringLiteral("ADVANCED_FACE('',(%1),#%2,.T.)").arg(bound("FACE_OUTER_BOUND", {oe(hi.edge, true)})).arg(pt)));
        const int pb = add(QStringLiteral("PLANE('',#%1)").arg(axis({0, 0, 0}, {0, 0, -1}, {1, 0, 0})));
        f << QStringLiteral("#%1").arg(add(QStringLiteral("ADVANCED_FACE('',(%1),#%2,.T.)").arg(bound("FACE_OUTER_BOUND", {oe(lo.edge, false)})).arg(pb)));
        return add(QStringLiteral("MANIFOLD_SOLID_BREP('',#%1)").arg(add(QStringLiteral("CLOSED_SHELL('',(%1))").arg(f.join(',')))));
    }

    struct Part { int pd; int rep; };
    Part part(const QString &name, const QList<int> &items, const QString &desc = QString())
    {
        QStringList it{QStringLiteral("#%1").arg(world)};
        for (int i : items) it << QStringLiteral("#%1").arg(i);
        const int prod = add(QStringLiteral("PRODUCT('%1','%1','%2',(#%3))").arg(name, desc).arg(pc));
        const int pdf = add(QStringLiteral("PRODUCT_DEFINITION_FORMATION('','',#%1)").arg(prod));
        const int pd = add(QStringLiteral("PRODUCT_DEFINITION('design','',#%1,#%2)").arg(pdf).arg(pdc));
        const int pds = add(QStringLiteral("PRODUCT_DEFINITION_SHAPE('','',#%1)").arg(pd));
        const int rep = add(QStringLiteral("%1('%2',(%3),#%4)").arg(items.isEmpty() ? "SHAPE_REPRESENTATION" : "ADVANCED_BREP_SHAPE_REPRESENTATION")
                                .arg(name, it.join(',')).arg(ctx));
        add(QStringLiteral("SHAPE_DEFINITION_REPRESENTATION(#%1,#%2)").arg(pds).arg(rep));
        return {pd, rep};
    }
    /// One occurrence of child in parent: child origin goes to p, child Z to z, child X to x.
    void place(Part parent, Part child, V p, V z = {0, 0, 1}, V x = {1, 0, 0})
    {
        const int to = axis(p, z, x);
        const int nauo = add(QStringLiteral("NEXT_ASSEMBLY_USAGE_OCCURRENCE('%1','','',#%2,#%3,$)").arg(id).arg(parent.pd).arg(child.pd));
        const int pds = add(QStringLiteral("PRODUCT_DEFINITION_SHAPE('','',#%1)").arg(nauo));
        const int idt = add(QStringLiteral("ITEM_DEFINED_TRANSFORMATION('','',#%1,#%2)").arg(world).arg(to));
        const int rr = add(QStringLiteral("(REPRESENTATION_RELATIONSHIP('','',#%1,#%2)REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION(#%3)"
                                          "SHAPE_REPRESENTATION_RELATIONSHIP())").arg(child.rep).arg(parent.rep).arg(idt));
        add(QStringLiteral("CONTEXT_DEPENDENT_SHAPE_REPRESENTATION(#%1,#%2)").arg(rr).arg(pds));
    }
    void color(int item, const QString &colourEntity)
    {
        const int c = add(colourEntity);
        const int a = add(QStringLiteral("FILL_AREA_STYLE_COLOUR('',#%1)").arg(c));
        const int b = add(QStringLiteral("FILL_AREA_STYLE('',(#%1))").arg(a));
        const int d = add(QStringLiteral("SURFACE_STYLE_FILL_AREA(#%1)").arg(b));
        const int e = add(QStringLiteral("SURFACE_SIDE_STYLE('',(#%1))").arg(d));
        const int f = add(QStringLiteral("SURFACE_STYLE_USAGE(.BOTH.,#%1)").arg(e));
        const int g = add(QStringLiteral("PRESENTATION_STYLE_ASSIGNMENT((#%1))").arg(f));
        const int s = add(QStringLiteral("STYLED_ITEM('',(#%1),#%2)").arg(g).arg(item));
        add(QStringLiteral("MECHANICAL_DESIGN_GEOMETRIC_PRESENTATION_REPRESENTATION('',(#%1),#%2)").arg(s).arg(ctx));
    }
    QByteArray text() const
    {
        return ("ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('audit fixture'),'2;1');\nFILE_NAME('f','2026-01-01T00:00:00',(''),(''),'','','');\n"
                "FILE_SCHEMA(('AUTOMOTIVE_DESIGN { 1 0 10303 214 1 1 1 1 }'));\nENDSEC;\nDATA;\n" + lines.join('\n')
                + "\nENDSEC;\nEND-ISO-10303-21;\n").toUtf8();
    }

    int ctx = 0;

private:
    static QString num(double v)
    {
        QString s = QString::number(v, 'g', 15);
        if (!s.contains('.') && !s.contains('e')) s += '.';
        return s;
    }
    int point(V p) { return add(QStringLiteral("CARTESIAN_POINT('',(%1,%2,%3))").arg(num(p.x * scale), num(p.y * scale), num(p.z * scale))); }
    int dir(V d) { return add(QStringLiteral("DIRECTION('',(%1,%2,%3))").arg(num(d.x), num(d.y), num(d.z))); }
    int axis(V p, V z, V x)
    {
        const int a = point(p), b = dir(z), c = dir(x);
        return add(QStringLiteral("AXIS2_PLACEMENT_3D('',#%1,#%2,#%3)").arg(a).arg(b).arg(c));
    }
    int id = 0, appCtx = 0, pc = 0, pdc = 0, world = 0;
    double scale = 1.0;
    QStringList lines;
};

struct Imported { bool ok = false; QString err; AiParametric3dModel m; AiStepInspectSummary s; };

QJsonObject obj(const char *json)
{
    QJsonParseError e;
    const QJsonDocument d = QJsonDocument::fromJson(QByteArray(json), &e);
    if (e.error != QJsonParseError::NoError) qFatal("bad test JSON: %s in %s", qPrintable(e.errorString()), json);
    return d.object();
}

struct Built { bool ok = false; QString err; AiParametric3dModel m; };
Built build(const QJsonObject &spec)
{
    Built b;
    b.ok = AiParametric3dEngine::buildFromJson(spec, b.m, &b.err);
    return b;
}
Built buildPart(const QJsonObject &part) { return build(QJsonObject{{"parts", QJsonArray{part}}}); }

/// Area of the regular n-gon inscribed in a circle of radius r: the engine's documented-by-parameter faceting.
double ngon(int n, double r) { return 0.5 * n * r * r * std::sin(2 * kPi / n); }

bool near(double a, double b, double rel) { return std::abs(a - b) <= rel * std::max(1e-9, std::abs(b)); }

} // namespace

#define NEAR_REL(actual, expected, rel) \
    QVERIFY2(near(actual, expected, rel), qPrintable(QStringLiteral("actual %1, expected %2").arg(actual, 0, 'g', 10).arg(double(expected), 0, 'g', 10)))

class AuditStep : public QObject
{
    Q_OBJECT

    QTemporaryDir tmp;
    QString dump = qEnvironmentVariable("AUDIT_STEP_DUMP");

    Imported read(const QString &name, const QByteArray &text)
    {
        const QString dir = dump.isEmpty() ? tmp.path() : dump;
        QDir().mkpath(dir);
        const QString path = dir + '/' + name + ".step";
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) qFatal("cannot write %s", qPrintable(path));
        f.write(text);
        f.close();
        Imported r;
        r.ok = AiStepExchange::importStep(path, r.m, &r.s, &r.err);
        return r;
    }
    QByteArray exported(const AiParametric3dModel &m, const QString &name)
    {
        const QString path = (dump.isEmpty() ? tmp.path() : dump) + "/export_" + name + ".step";
        QString err;
        if (!AiStepExchange::exportStepAp214(m, path, &err)) qFatal("export failed: %s", qPrintable(err));
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) qFatal("no export");
        return f.readAll();
    }
    static QList<Face> plate() { return prism(rect(0, 0, 100, 60), {}, 0, 10); }

private slots:
    // ----------------------------------------------------------------- STEP reader

    // 100 x 60 x 10 = 60000 mm3. OpenCascade writes half of the faces of any box with same_sense=.F.
    void defect_readerFlipsFacesWithSameSenseFalse()
    {
        QList<Face> f = plate();
        QList<bool> flip;
        for (int i = 0; i < f.size(); ++i) flip << (i % 2 == 0);
        StepWriter w;
        w.part("Plate", {w.add(QStringLiteral("MANIFOLD_SOLID_BREP('',#%1)").arg(w.shell(f, flip)))});
        const Imported r = read("box_same_sense_f", w.text());
        QVERIFY(r.ok);
        QCOMPARE(r.m.parts.size(), 1);
        NEAR_REL(r.m.totalVolumeMm3, 60000.0, 1e-6);
    }

    // Plate 100 x 60 x 10 with a 40 x 20 through window: 60000 - 8000 = 52000 mm3.
    void defect_readerFillsWindowsInPlanarFaces()
    {
        StepWriter w;
        w.part("Plate", {w.solid(prism(rect(0, 0, 100, 60), {rect(30, 20, 70, 40)}, 0, 10))});
        const Imported r = read("plate_window", w.text());
        QVERIFY(r.ok);
        NEAR_REL(r.m.totalVolumeMm3, 52000.0, 1e-6);
    }

    // L-profile 100 x 100, arms 20, height 10: (100*20 + 20*80) * 10 = 36000 mm3; area 2*3600 + 400*10 = 11200 mm2.
    void defect_readerTriangulatesConcaveFacesAsFan()
    {
        StepWriter w;
        w.part("Angle", {w.solid(prism({{100, 0}, {100, 20}, {20, 20}, {20, 100}, {0, 100}, {0, 0}}, {}, 0, 10))});
        const Imported r = read("angle", w.text());
        QVERIFY(r.ok);
        NEAR_REL(r.m.totalAreaMm2, 11200.0, 1e-6);
        NEAR_REL(r.m.totalVolumeMm3, 36000.0, 1e-6);
    }

    // Plate with a round hole d40: 60000 - pi*20^2*10 = 47433.6 mm3. A faceted answer within 1 % or an explicit
    // warning about skipped faces is acceptable; a plain full plate is not.
    void defect_readerDropsRoundHoleWithoutWarning()
    {
        StepWriter w;
        const auto lo = w.circle(50, 30, 0, 20), hi = w.circle(50, 30, 10, 20);
        // six planar faces from shell(), then add the hole to top and bottom and append the wall
        const int sh = w.shell(plate());
        const QString topHole = w.bound("FACE_BOUND", {w.oe(hi.edge, false)});
        const QString botHole = w.bound("FACE_BOUND", {w.oe(lo.edge, true)});
        const QString wall = w.cylWall(50, 30, 0, 20, lo, hi, false);
        w.part("Plate", {w.add(QStringLiteral("MANIFOLD_SOLID_BREP('',#%1)").arg(sh))});
        QString t = QString::fromUtf8(w.text());
        const auto shellM = QRegularExpression("CLOSED_SHELL\\('',\\((#\\d+),(#\\d+),([^)]*)\\)\\)").match(t);
        QVERIFY(shellM.hasMatch());
        t.replace(shellM.captured(0), QStringLiteral("CLOSED_SHELL('',(%1,%2,%3,%4))").arg(shellM.captured(1), shellM.captured(2), shellM.captured(3), wall));
        t.replace(QRegularExpression(shellM.captured(1) + "=ADVANCED_FACE\\('',\\((#\\d+)\\)"), shellM.captured(1) + "=ADVANCED_FACE('',(\\1," + topHole + ")");
        t.replace(QRegularExpression(shellM.captured(2) + "=ADVANCED_FACE\\('',\\((#\\d+)\\)"), shellM.captured(2) + "=ADVANCED_FACE('',(\\1," + botHole + ")");
        const Imported r = read("plate_round_hole", t.toUtf8());
        const double expected = 60000 - kPi * 400 * 10;
        if (r.ok && r.s.warnings.isEmpty()) NEAR_REL(r.m.totalVolumeMm3, expected, 0.01);
    }

    // Box plus solid cylinder d40 x 50 (62831.9 mm3) as two parts: the cylinder must be read or reported.
    void defect_readerDropsCylindricalPartWithoutWarning()
    {
        StepWriter w;
        const auto a = w.part("Asm", {});
        const auto p = w.part("Plate", {w.solid(plate())});
        const auto c = w.part("Shaft", {w.cylinder(20, 50)});
        w.place(a, p, {0, 0, 0});
        w.place(a, c, {0, 0, 0});
        const Imported r = read("asm_with_cylinder", w.text());
        QVERIFY2(!r.ok || r.m.parts.size() == 2 || !r.s.warnings.isEmpty(),
                 qPrintable(QStringLiteral("parts read: %1 of 2, warnings: 0").arg(r.m.parts.size())));
    }

    // Hollow box 40^3 with a closed 20^3 cavity (BREP_WITH_VOIDS): 64000 - 8000 = 56000 mm3.
    void defect_readerDropsSolidsWithVoidsWithoutWarning()
    {
        StepWriter w;
        const auto a = w.part("Asm", {});
        const auto p = w.part("Plate", {w.solid(plate())});
        const auto t = w.part("Tank", {w.solidWithVoid(prism(rect(0, 0, 40, 40), {}, 0, 40), prism(rect(10, 10, 30, 30), {}, 10, 30))});
        w.place(a, p, {0, 0, 0});
        w.place(a, t, {0, 0, 0});
        const Imported r = read("asm_with_void", w.text());
        if (r.ok && r.s.warnings.isEmpty()) NEAR_REL(r.m.totalVolumeMm3, 60000.0 + 56000.0, 1e-6);
    }

    // Three occurrences of one 100 x 60 x 10 plate: at the origin, moved by +500 X, and stood up (child Z -> world -Y,
    // child X -> world X) at Y=300. Volume 3 * 60000; bounding box X 0..600, Y 0..300, Z 0..60.
    void defect_readerIgnoresAssemblyPlacementsAndRepeatedInstances()
    {
        StepWriter w;
        const auto a = w.part("Asm", {});
        const auto p = w.part("Plate", {w.solid(plate())});
        w.place(a, p, {0, 0, 0});
        w.place(a, p, {500, 0, 0});
        w.place(a, p, {0, 300, 0}, {0, -1, 0}, {1, 0, 0});
        const Imported r = read("asm_instances", w.text());
        QVERIFY(r.ok);
        QCOMPARE(r.s.assemblyRelationsCount, 3);
        NEAR_REL(r.m.totalVolumeMm3, 180000.0, 1e-6);
        QCOMPARE(r.m.bboxMax[0], 600.0);
        QCOMPARE(r.m.bboxMax[1], 300.0);
        QCOMPARE(r.m.bboxMax[2], 60.0);
    }

    // 1 ft = 304.8 mm exactly (international foot).
    void defect_readerTreatsFeetAsMillimetres()
    {
        StepWriter w(StepWriter::Foot);
        w.part("Cube", {w.solid(prism(rect(0, 0, 304.8, 304.8), {}, 0, 304.8))});
        const Imported r = read("cube_foot", w.text());
        if (r.ok && r.s.warnings.isEmpty()) NEAR_REL(r.m.bboxMax[0], 304.8, 1e-6);
    }

    // The inch is defined through a millimetre SI unit; entity order in a Part 21 file is arbitrary. The fixture is a 1 in cube.
    void defect_readerTakesInchFileAsMillimetresWhenSiUnitComesFirst()
    {
        StepWriter w(StepWriter::InchSiFirst);
        w.part("Cube", {w.solid(prism(rect(0, 0, 25.4, 25.4), {}, 0, 25.4))});
        const Imported r = read("cube_inch_si_first", w.text());
        QVERIFY(r.ok);
        NEAR_REL(r.m.bboxMax[0], 25.4, 1e-6);
    }

    // ISO 10303-46 draughting_pre_defined_colour 'red' = (1,0,0). OpenCascade writes it for every pure colour.
    void defect_readerLosesPredefinedColours()
    {
        StepWriter w;
        const int s = w.solid(plate());
        w.part("Plate", {s});
        w.color(s, "DRAUGHTING_PRE_DEFINED_COLOUR('red')");
        const Imported r = read("colour_red", w.text());
        QVERIFY(r.ok);
        QCOMPARE(r.m.parts.first().colorHex.toUpper(), QStringLiteral("#FF0000"));
    }

    // File cut after the first of two parts (interrupted download): no ENDSEC / END-ISO-10303-21.
    void defect_readerAcceptsTruncatedFileWithoutWarning()
    {
        StepWriter w;
        const auto a = w.part("Asm", {});
        const auto p = w.part("Plate", {w.solid(plate())});
        const int mark = w.text().size();
        const auto q = w.part("Block", {w.solid(prism(rect(200, 0, 300, 100), {}, 0, 100))});
        w.place(a, p, {0, 0, 0});
        w.place(a, q, {0, 0, 0});
        const Imported r = read("truncated", w.text().left(mark));
        QVERIFY2(!r.ok || !r.s.warnings.isEmpty(), "truncated file reported ok=true with one of two parts and no warning");
    }

    // A redundant relationship of a representation with itself must not multiply geometry. Each such line doubles it:
    // 24 lines run for more than 40 s, 40 lines abort with std::bad_alloc.
    void defect_readerDoublesGeometryOnRepeatedRepresentationRelationships()
    {
        StepWriter w;
        const auto p = w.part("Plate", {w.solid(plate())});
        for (int i = 0; i < 10; ++i)
            w.add(QStringLiteral("SHAPE_REPRESENTATION_RELATIONSHIP('','',#%1,#%1)").arg(p.rep));
        const Imported r = read("self_relationship", w.text());
        QVERIFY(r.ok);
        QCOMPARE(r.s.solidsCount, 1);
    }

    // ISO 10303-21: line breaks inside a string token are not part of its value (writers wrap long names).
    void defect_readerKeepsLineBreakInsideNames()
    {
        StepWriter w;
        w.part("Bracket \nleft", {w.solid(plate())});
        const Imported r = read("wrapped_name", w.text());
        QVERIFY(r.ok);
        QCOMPARE(r.m.parts.first().name, QStringLiteral("Bracket left"));
    }

    // The file has no material. Any mass must be marked as based on an assumption, not as catalogue-resolved St3.
    void defect_readerInventsSteelForFilesWithoutMaterial()
    {
        StepWriter w;
        w.part("Plate", {w.solid(plate())});
        const Imported r = read("no_material", w.text());
        QVERIFY(r.ok);
        QVERIFY2(!r.m.parts.first().materialSpec.resolvedFromCatalog || !r.s.warnings.isEmpty(),
                 qPrintable("material reported as " + r.m.parts.first().material + ", resolved from catalogue"));
    }

    void ok_readerPlanarSolidsWithOutwardPlanes()
    {
        StepWriter w;
        w.part(QStringLiteral("Плита № 5"), {w.solid(plate())});
        const Imported r = read("plate", w.text());
        QVERIFY(r.ok);
        QCOMPARE(r.m.parts.size(), 1);
        QCOMPARE(r.m.parts.first().name, QStringLiteral("Плита № 5"));
        QVERIFY(r.m.parts.first().isManifold);
        NEAR_REL(r.m.totalVolumeMm3, 60000.0, 1e-9);
        NEAR_REL(r.m.totalAreaMm2, 15200.0, 1e-9);
        NEAR_REL(r.m.centerOfMassMm[0], 50.0, 1e-9);
        NEAR_REL(r.m.centerOfMassMm[1], 30.0, 1e-9);
        NEAR_REL(r.m.centerOfMassMm[2], 5.0, 1e-9);
    }

    void ok_readerReportsFileWithOnlyCurvedSolid()
    {
        StepWriter w;
        w.part("Shaft", {w.cylinder(20, 50)});
        const Imported r = read("cylinder_only", w.text());
        QVERIFY(!r.ok || !r.s.warnings.isEmpty() || near(r.m.totalVolumeMm3, kPi * 400 * 50, 0.01));
    }

    void ok_readerRgbColourAndUnicodeEscapes()
    {
        StepWriter w;
        const int s = w.solid(plate());
        w.part("\\X2\\0411044004430441043A\\X0\\ d''x", {s});
        w.color(s, "COLOUR_RGB('',0.2,0.4,0.6)");
        const Imported r = read("colour_rgb", w.text());
        QVERIFY(r.ok);
        QCOMPARE(r.m.parts.first().colorHex.toUpper(), QStringLiteral("#336699"));
        QCOMPARE(r.m.parts.first().name, QStringLiteral("Бруск d'x"));
    }

    void ok_readerRejectsNonStepInput()
    {
        QVERIFY(!read("empty", "").ok);
        QVERIFY(!read("garbage", "hello world").ok);
        QVERIFY(!read("no_data", "ISO-10303-21;\nHEADER;\nENDSEC;\n").ok);
    }

    // ----------------------------------------------------------------- STEP writer

    // AP214 faceted_brep_shape_representation, WHERE rule: every face of a faceted_brep is a face_surface whose
    // geometry is a plane (steptools.com/stds/stp_aim/html/t_faceted_brep_shape_representation.html).
    // OpenCascade rejects each exported face: "Face is not of FaceSurface Type; not mapped to TopoDS", 0 solids.
    void defect_exportedFacesHaveNoSurfaceAndCannotBeOpened()
    {
        const Built b = buildPart(obj(R"({"type":"box","size":[100,60,10]})"));
        QVERIFY(b.ok);
        const QByteArray t = exported(b.m, "box");
        QCOMPARE(t.count("=FACE("), 0);
        QVERIFY(t.contains("PLANE("));
    }

    // ISO 10303-21, external mapping: partial records of a complex instance are in ascending alphabetical order.
    void defect_exportedComplexUnitIsNotAlphabetical()
    {
        const Built b = buildPart(obj(R"({"type":"box","size":[10,10,10]})"));
        const QString t = QString::fromUtf8(exported(b.m, "order"));
        const QRegularExpression complex("=\\((.*)\\);", QRegularExpression::MultilineOption), name("([A-Z][A-Z_0-9]+)\\(");
        auto it = complex.globalMatch(t);
        while (it.hasNext()) {
            const QString body = it.next().captured(1);
            QStringList names;
            int depth = 0;
            for (int i = 0; i < body.size(); ++i) {
                if (depth == 0) {
                    const auto m = name.match(body, i, QRegularExpression::NormalMatch, QRegularExpression::AnchorAtOffsetMatchOption);
                    if (m.hasMatch()) names << m.captured(1);
                }
                if (body[i] == '(') ++depth;
                else if (body[i] == ')') --depth;
                else if (depth == 0) while (i + 1 < body.size() && body[i + 1] != '(') ++i;
            }
            QStringList sorted = names;
            sorted.sort();
            QVERIFY2(names == sorted, qPrintable(names.join(' ')));
        }
    }

    void ok_exportRoundTripKeepsNamesColoursAndPositions()
    {
        const Built b = build(obj(R"({"name":"Сборка","parts":[)"
            R"({"type":"box","name":"Плита 'А' \\ 1","size":[100,60,10],"color":"#336699","material":"Aluminum_6061"},)"
            R"({"type":"box","name":"Pin","size":[10,10,50],"translate":[20,20,10]}]})"));
        QVERIFY(b.ok);
        const Imported r = read("roundtrip", exported(b.m, "assembly"));
        QVERIFY(r.ok);
        QCOMPARE(r.m.parts.size(), 2);
        QStringList names;
        for (const auto &p : r.m.parts) names << p.name;
        QVERIFY(names.contains(QStringLiteral("Плита 'А' \\ 1")));
        QVERIFY(names.contains("Pin"));
        NEAR_REL(r.m.totalVolumeMm3, 65000.0, 1e-9);
        NEAR_REL(r.m.bboxMax[2], 60.0, 1e-9);
    }

    // Volumes and solid counts of these files are checked by audit_step_occ.py.
    void ok_exportedCavityHolesAndSeparateBodies()
    {
        const Built hollow = buildPart(obj(R"({"type":"subtract","base":{"type":"box","size":[40,40,40]},"tool":{"type":"box","size":[20,20,20],"translate":[10,10,10]}})"));
        QVERIFY(hollow.ok);
        const QByteArray t = exported(hollow.m, "hollow");
        QCOMPARE(t.count("BREP_WITH_VOIDS("), 1);
        QCOMPARE(t.count("CARTESIAN_POINT("), 17); // the origin and 8 corners of either box
        const Built drilled = buildPart(obj(R"({"type":"box","size":[100,60,10],"holes":[{"position":[30,30,10],"diameter":20,"segments":24},{"position":[70,30,10],"diameter":10,"depth":5,"segments":24}]})"));
        QVERIFY(drilled.ok);
        QCOMPARE(exported(drilled.m, "drilled").count("FACE_SURFACE("), 6 + 24 + 24 + 1);
        const Built row = buildPart(obj(R"({"type":"array_linear","count":3,"step":[30,0,0],"source":{"type":"box","size":[10,10,10]}})"));
        QVERIFY(row.ok);
        QCOMPARE(exported(row.m, "row").count("=FACETED_BREP("), 3);
    }

    // Box 10.5 mm wide at X = 12 345 678 mm (12 km, site coordinates). ASCII STL has no limit on digits.
    void defect_stlLosesDimensionsFarFromOrigin()
    {
        const Built b = buildPart(obj(R"({"type":"box","size":[10.5,10.5,10.5],"translate":[12345678,0,0]})"));
        QVERIFY(b.ok);
        const QString path = tmp.filePath("far.stl");
        QVERIFY(AiParametric3dEngine::exportAsciiStl(b.m, path));
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        double lo = 1e300, hi = -1e300;
        for (const QByteArray &l : f.readAll().split('\n')) {
            if (!l.trimmed().startsWith("vertex")) continue;
            const double x = l.trimmed().split(' ').at(1).toDouble();
            lo = std::min(lo, x);
            hi = std::max(hi, x);
        }
        QVERIFY2(std::abs((hi - lo) - 10.5) < 0.01, qPrintable(QStringLiteral("width in STL: %1").arg(hi - lo)));
    }

    // ----------------------------------------------------------------- booleans and holes

    // 5 x 5 through holes d8 in a 100 x 100 x 10 plate, 24 segments: V = (10000 - 25*A24(r=4)) * 10.
    void defect_manyHolesGiveWrongVolume()
    {
        QJsonArray holes;
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 5; ++j)
                holes.append(QJsonObject{{"position", QJsonArray{20 * i + 10, 20 * j + 10, 0}}, {"diameter", 8}, {"segments", 24}});
        QJsonObject p = obj(R"({"type":"box","size":[100,100,10]})");
        p["holes"] = holes;
        const Built b = buildPart(p);
        if (!b.ok) return; // an honest refusal is acceptable
        NEAR_REL(b.m.totalVolumeMm3, (10000 - 25 * ngon(24, 4)) * 10, 1e-4);
    }

    // 3 x 2 holes: the volume is right but the mesh is not closed, though the tool promises watertight booleans.
    void defect_sixHolePlateIsNotWatertight()
    {
        QJsonArray holes;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 2; ++j)
                holes.append(QJsonObject{{"position", QJsonArray{20 * i + 10, 20 * j + 10, 0}}, {"diameter", 8}, {"segments", 24}});
        QJsonObject p = obj(R"({"type":"box","size":[60,40,10]})");
        p["holes"] = holes;
        const Built b = buildPart(p);
        QVERIFY(b.ok);
        NEAR_REL(b.m.totalVolumeMm3, (2400 - 6 * ngon(24, 4)) * 10, 1e-4);
        QVERIFY(b.m.parts.first().isManifold);
    }

    // Cube 100^3 minus the lower half of a sphere r25. Half of the inscribed 24 x 16 polyhedron is
    // V = sum over 8 rings of prismatoids = 32041.56 mm3 (true half-sphere 32724.9). Subtraction must not add volume.
    void defect_subtractingSphereIncreasesVolume()
    {
        const Built b = buildPart(obj(R"({"type":"subtract","base":{"type":"box","size":[100,100,100],"center":true},)"
            R"("tool":{"type":"sphere","radius":25,"segments":24,"rings":16,"translate":[0,0,50]}})"));
        QVERIFY(b.ok);
        double half = 0;
        for (int i = 0; i < 8; ++i) {
            const double p = kPi * i / 16, q = kPi * (i + 1) / 16, r0 = 25 * std::cos(p), r1 = 25 * std::cos(q);
            half += ngon(24, 1) * (r0 * r0 + r0 * r1 + r1 * r1) * 25 * (std::sin(q) - std::sin(p)) / 3;
        }
        NEAR_REL(b.m.totalVolumeMm3, 1e6 - half, 1e-4);
    }

    // Stepped block: 100 x 60 x 10 with a 50 x 60 x 30 tower. Blind hole d20 depth 5 starting at the low surface z=10.
    void defect_blindHoleOnLowerStepIsSilentlySkipped()
    {
        QJsonObject p = obj(R"({"type":"union","operands":[{"type":"box","size":[50,60,30]},{"type":"box","size":[100,60,10]}]})");
        p["holes"] = QJsonArray{obj(R"({"position":[75,30,10],"diameter":20,"depth":5,"segments":24})")};
        const Built b = buildPart(p);
        if (!b.ok) return;
        NEAR_REL(b.m.totalVolumeMm3, 50 * 60 * 30 + 50 * 60 * 10 - ngon(24, 10) * 5, 1e-4);
    }

    void defect_holeMissingThePartIsNotReported()
    {
        QJsonObject p = obj(R"({"type":"box","size":[100,60,10]})");
        p["holes"] = QJsonArray{obj(R"({"position":[500,30,0],"diameter":20})")};
        const Built b = buildPart(p);
        QVERIFY2(!b.ok, "hole outside the part: ok=true, nothing was cut, no message");
    }

    // "axis_x" is the spelling required by mates[]; holes[] silently drills along Z instead of X (or refusing).
    void defect_unknownHoleAxisFallsBackToZ()
    {
        QJsonObject p = obj(R"({"type":"box","size":[100,60,20]})");
        p["holes"] = QJsonArray{obj(R"({"position":[0,30,10],"diameter":10,"axis":"axis_x","segments":24})")};
        const Built b = buildPart(p);
        if (!b.ok) return;
        NEAR_REL(b.m.totalVolumeMm3, 120000 - ngon(24, 5) * 100, 1e-4);
    }

    // inscribed n-gon prisms; union, subtract, intersect with coplanar, touching, contained and disjoint operands
    void ok_booleanVolumes_data()
    {
        QTest::addColumn<QByteArray>("part");
        QTest::addColumn<double>("volume");
        const auto two = [](const char *op, const char *a, const char *b) {
            return QByteArray("{\"type\":\"") + op + "\",\"operands\":[" + a + "," + b + "]}";
        };
        const char *c10 = R"({"type":"box","size":[10,10,10]})", *c40 = R"({"type":"box","size":[40,40,40]})";
        const char *in = R"({"type":"box","size":[20,20,20],"translate":[10,10,10]})";
        const char *diag = R"({"type":"box","size":[10,10,10],"translate":[5,5,5]})";
        const char *side = R"({"type":"box","size":[10,10,10],"translate":[10,0,0]})";
        const char *away = R"({"type":"box","size":[10,10,10],"translate":[50,0,0]})";
        QTest::newRow("sub coplanar") << two("subtract", R"({"type":"box","size":[100,60,10]})", R"({"type":"box","size":[40,20,10],"translate":[30,20,0]})") << 52000.0;
        QTest::newRow("sub contained") << two("subtract", c40, in) << 56000.0;
        QTest::newRow("sub touching") << two("subtract", c10, side) << 1000.0;
        QTest::newRow("sub disjoint") << two("subtract", c10, away) << 1000.0;
        QTest::newRow("union overlap") << two("union", c10, diag) << 1875.0;
        QTest::newRow("union touching") << two("union", c10, side) << 2000.0;
        QTest::newRow("union contained") << two("union", c40, in) << 64000.0;
        QTest::newRow("union equal") << two("union", c10, c10) << 1000.0;
        QTest::newRow("intersect overlap") << two("intersect", c10, diag) << 125.0;
        QTest::newRow("intersect contained") << two("intersect", c40, in) << 8000.0;
        QTest::newRow("tube") << two("subtract", R"({"type":"cylinder","radius":20,"height":50,"segments":64})",
                                     R"({"type":"cylinder","radius":15,"height":52,"segments":64,"translate":[0,0,-1]})")
                              << (ngon(64, 20) - ngon(64, 15)) * 50;
    }
    void ok_booleanVolumes()
    {
        QFETCH(QByteArray, part);
        QFETCH(double, volume);
        const Built b = buildPart(obj(part.constData()));
        QVERIFY2(b.ok, qPrintable(b.err));
        QVERIFY(b.m.parts.first().isManifold);
        NEAR_REL(b.m.totalVolumeMm3, volume, 1e-6);
    }
    void ok_emptyBooleanIsRefused()
    {
        QVERIFY(!buildPart(obj(R"({"type":"subtract","base":{"type":"box","size":[10,10,10]},"tool":{"type":"box","size":[20,20,20],"center":true}})")).ok);
        QVERIFY(!buildPart(obj(R"({"type":"intersect","operands":[{"type":"box","size":[10,10,10]},{"type":"box","size":[10,10,10],"translate":[10,0,0]}]})")).ok);
    }

    // ----------------------------------------------------------------- primitives and modifiers

    // L 100 x 100 with 20 mm arms, height 40, wall 2, top open. Cavity in plan: 96 x 16 + 16 x 80 = 2816 mm2, 38 deep.
    // V = 3600*40 - 2816*38 = 36992 mm3. The engine scales the outline about the bounding-box centre instead.
    void defect_shellOfConcavePartHasWrongWalls()
    {
        const Built b = buildPart(obj(R"({"type":"shell","thickness":2,"open_face":"+z","base":{"type":"extrude","height":40,)"
            R"("profile":[[0,0],[100,0],[100,20],[20,20],[20,100],[0,100]]}})"));
        if (!b.ok) return;
        NEAR_REL(b.m.totalVolumeMm3, 36992.0, 1e-3);
    }

    // Bar 200 x 20 x 30, chamfer 2: the end face at z=0 must be 200-4 by 20-4. OpenCascade BRepFilletAPI_MakeChamfer
    // on all 12 edges gives V = 118042.667 mm3. The engine scales the ring about its centre, so the chamfer on the
    // long edges is about 0.2 mm instead of 2 mm.
    void defect_boxChamferIsNotUniform()
    {
        const Built b = buildPart(obj(R"({"type":"box","size":[200,20,30],"chamfer":2})"));
        QVERIFY(b.ok);
        double lo = 1e9, hi = -1e9;
        for (const auto &v : b.m.parts.first().vertices) {
            if (std::abs(v.z) > 1e-6) continue;
            lo = std::min(lo, v.y);
            hi = std::max(hi, v.y);
        }
        NEAR_REL(hi - lo, 16.0, 1e-3);
        NEAR_REL(b.m.totalVolumeMm3, 118042.667, 5e-3);
    }

    // Straight loft between two equal 100 x 2 rectangles, 10 apart: a 2000 mm3 plate. Resampling cuts the corners.
    void defect_loftOfRectanglesCutsCorners()
    {
        const Built b = buildPart(obj(R"({"type":"loft","sections":[{"offset":0,"profile":[[0,0],[100,0],[100,2],[0,2]]},)"
            R"({"offset":10,"profile":[[0,0],[100,0],[100,2],[0,2]]}]})"));
        QVERIFY(b.ok);
        NEAR_REL(b.m.totalVolumeMm3, 2000.0, 1e-3);
    }

    // Quarter of a ring 15..20 mm, 50 high. V = 64 * 0.5*(400-225)*sin(90deg/64) * 50 = 6871.5 mm3 (exact 6872.2).
    void defect_partialRingRevolveHasWrongVolume_data()
    {
        QTest::addColumn<QByteArray>("profile");
        QTest::newRow("closed profile") << QByteArray("[[15,0],[20,0],[20,50],[15,50],[15,0]]");
        QTest::newRow("open profile") << QByteArray("[[15,0],[20,0],[20,50],[15,50]]");
    }
    void defect_partialRingRevolveHasWrongVolume()
    {
        QFETCH(QByteArray, profile);
        const Built b = buildPart(obj((R"({"type":"revolve","angle_deg":90,"segments":64,"profile":)" + profile + "}").constData()));
        if (!b.ok) return;
        NEAR_REL(b.m.totalVolumeMm3, 64 * 0.5 * 175 * std::sin(kPi / 2 / 64) * 50, 1e-3);
    }

    // extrude closes its profile, revolve does not: the inner wall is missing and the volume is that of an open mesh.
    // Tube 15..20 x 50: 175*pi*50 = 27488.9 mm3.
    void defect_revolveOfUnclosedProfileReportsVolumeOfOpenMesh()
    {
        const Built b = buildPart(obj(R"({"type":"revolve","segments":128,"profile":[[15,0],[20,0],[20,50],[15,50]]})"));
        if (!b.ok) return;
        NEAR_REL(b.m.totalVolumeMm3, 175 * kPi * 50, 1e-3);
    }

    // Tool description: "exact mass"; acceptance of S3-04: error below 0.5 %. No tolerance is reported in the result.
    void defect_defaultFacetingErrorIsNotDeclared_data()
    {
        QTest::addColumn<QByteArray>("part");
        QTest::addColumn<double>("exact");
        QTest::newRow("cylinder") << QByteArray(R"({"type":"cylinder","radius":50,"height":100})") << kPi * 2500 * 100;
        QTest::newRow("sphere") << QByteArray(R"({"type":"sphere","radius":25})") << 4.0 / 3.0 * kPi * 15625;
    }
    void defect_defaultFacetingErrorIsNotDeclared()
    {
        QFETCH(QByteArray, part);
        QFETCH(double, exact);
        const Built b = buildPart(obj(part.constData()));
        QVERIFY(b.ok);
        NEAR_REL(b.m.totalVolumeMm3, exact, 0.005);
    }

    // Five 10 mm cubes with a 5 mm step cover 30 x 10 x 10 = 3000 mm3.
    void defect_overlappingArrayCountsMaterialTwice()
    {
        const Built b = buildPart(obj(R"({"type":"array_linear","count":5,"step":[5,0,0],"source":{"type":"box","size":[10,10,10]}})"));
        if (!b.ok) return;
        NEAR_REL(b.m.totalVolumeMm3, 3000.0, 1e-6);
    }

    void defect_arrayCountAndAngleAreClampedSilently()
    {
        const Built a = buildPart(obj(R"({"type":"array_linear","count":200,"step":[2,0,0],"source":{"type":"box","size":[1,1,1]}})"));
        if (a.ok) NEAR_REL(a.m.totalVolumeMm3, 200.0, 1e-6);
        const Built r = buildPart(obj(R"({"type":"revolve","angle_deg":2,"profile":[[0,0],[10,0],[10,10],[0,10]]})"));
        if (r.ok) NEAR_REL(r.m.totalVolumeMm3, kPi * 100 * 10 * 2 / 360, 1e-2);
    }

    // 6061 aluminium is 2700 kg/m3: (1 - 0.008) dm3 * 2.7 = 2.678 kg. The engine answers 7.787 kg of steel St3.
    void defect_materialOfBooleanBaseIsReplacedBySteel()
    {
        const Built b = buildPart(obj(R"({"type":"subtract","base":{"type":"box","size":[100,100,100],"material":"Aluminum_6061"},)"
            R"("tool":{"type":"box","size":[20,20,20]}})"));
        QVERIFY(b.ok);
        NEAR_REL(b.m.totalMassKg, 0.992 * 2.7, 1e-3);
    }

    void ok_primitiveVolumesAndTransforms_data()
    {
        QTest::addColumn<QByteArray>("part");
        QTest::addColumn<double>("volume");
        const QByteArray l = R"("profile":[[0,0],[100,0],[100,20],[20,20],[20,100],[0,100]],"height":10)";
        QTest::newRow("cylinder n32") << QByteArray(R"({"type":"cylinder","radius":50,"height":100,"segments":32})") << ngon(32, 50) * 100;
        QTest::newRow("cone n32") << QByteArray(R"({"type":"cone","radius":20,"height":30,"segments":32})") << ngon(32, 20) * 10;
        QTest::newRow("L") << QByteArray("{\"type\":\"extrude\"," + l + "}") << 36000.0;
        QTest::newRow("L axis x") << QByteArray("{\"type\":\"extrude\",\"axis\":\"x\"," + l + "}") << 36000.0;
        QTest::newRow("L axis y") << QByteArray("{\"type\":\"extrude\",\"axis\":\"y\"," + l + "}") << 36000.0;
        QTest::newRow("L mirrored") << QByteArray("{\"type\":\"extrude\",\"mirror\":\"x\"," + l + "}") << 36000.0;
        QTest::newRow("L scaled -1,2,1") << QByteArray("{\"type\":\"extrude\",\"scale\":[-1,2,1]," + l + "}") << 72000.0;
        QTest::newRow("taper") << QByteArray(R"({"type":"extrude","height":30,"taper_scale":0.5,"profile":[[0,0],[100,0],[100,100],[0,100]]})") << 175000.0;
        QTest::newRow("large box") << QByteArray(R"({"type":"box","size":[1e6,1e6,1e6]})") << 1e18;
        QTest::newRow("small box") << QByteArray(R"({"type":"box","size":[0.01,0.01,0.01]})") << 1e-6;
    }
    void ok_primitiveVolumesAndTransforms()
    {
        QFETCH(QByteArray, part);
        QFETCH(double, volume);
        const Built b = buildPart(obj(part.constData()));
        QVERIFY2(b.ok, qPrintable(b.err));
        const auto &p = b.m.parts.first();
        NEAR_REL(p.volumeMm3, volume, 1e-6);
        // outward orientation: raw signed volume of the mesh is positive
        double v6 = 0;
        for (const auto &t : p.triangles) {
            const auto &a = p.vertices[t[0]], &c = p.vertices[t[1]], &d = p.vertices[t[2]];
            const V k = cross({c.x, c.y, c.z}, {d.x, d.y, d.z});
            v6 += a.x * k.x + a.y * k.y + a.z * k.z;
        }
        QVERIFY(v6 > 0);
    }

    // Cuboid: Ixx = m(b2+c2)/12 etc., m = 0.471 kg. Rotation keeps the principal moments.
    // L: product of inertia by parts: 2000*(17.78)(-22.22) + 1600*(-22.22)(27.78) = -1777777.8 mm4, Ixy = +139.556.
    void ok_massCentreAndInertia()
    {
        const double m = 0.471, i1 = m * 3700 / 12, i2 = m * 10100 / 12, i3 = m * 13600 / 12;
        const Built b = buildPart(obj(R"({"type":"box","size":[100,60,10],"center":true,"rotate_deg":[30,40,50],"translate":[10,20,30]})"));
        QVERIFY(b.ok);
        NEAR_REL(b.m.totalMassKg, m, 1e-9);
        NEAR_REL(b.m.centerOfMassMm[0], 10.0, 1e-9);
        NEAR_REL(b.m.centerOfMassMm[2], 30.0, 1e-9);
        NEAR_REL(b.m.principalMomentsKgMm2[0], i1, 1e-9);
        NEAR_REL(b.m.principalMomentsKgMm2[1], i2, 1e-9);
        NEAR_REL(b.m.principalMomentsKgMm2[2], i3, 1e-9);
        const Built l = buildPart(obj(R"({"type":"extrude","height":10,"profile":[[0,0],[100,0],[100,20],[20,20],[20,100],[0,100]]})"));
        NEAR_REL(l.m.centerOfMassMm[0], (2000.0 * 50 + 1600.0 * 10) / 3600, 1e-9);
        NEAR_REL(l.m.inertiaTensorKgMm2[3], 1777777.7778 * 10 * 7850e-9, 1e-6);
        // two equal 1 kg cubes 200 mm apart: Izz = 2*(m*(100+100)/6... ) by Steiner = 2*(m a2/6 + m 100^2)
        const Built s = build(obj(R"({"density_kg_m3":1000,"parts":[{"type":"box","size":[100,100,100],"center":true},)"
            R"({"type":"box","size":[100,100,100],"center":true,"translate":[200,0,0]}]})"));
        NEAR_REL(s.m.inertiaTensorKgMm2[2], 2 * (10000.0 / 6 + 10000.0), 1e-9);
        NEAR_REL(s.m.inertiaTensorKgMm2[0], 2 * 10000.0 / 6, 1e-9);
    }

    // ----------------------------------------------------------------- mates

    // mates[0]: Top stands on Mid. mates[1]: Mid stands on Base. After solving both must hold.
    void defect_laterMateBreaksEarlierOne()
    {
        const Built b = build(obj(R"({"parts":[{"name":"Base","type":"box","size":[100,100,10]},)"
            R"({"name":"Mid","type":"box","size":[40,40,20]},{"name":"Top","type":"box","size":[10,10,30]}],)"
            R"("mates":[{"type":"coincident_plane","target":"Mid","part":"Top","target_face":"top","part_face":"bottom"},)"
                     R"({"type":"coincident_plane","target":"Base","part":"Mid","target_face":"top","part_face":"bottom"}]})"));
        if (!b.ok) return;
        QCOMPARE(b.m.parts[1].bboxMin[2], b.m.parts[0].bboxMax[2]);
        QCOMPARE(b.m.parts[2].bboxMin[2], b.m.parts[1].bboxMax[2]);
    }

    // Base under Mid and Mid under Base at the same time is impossible.
    void defect_cyclicContradictoryMatesAreAccepted()
    {
        const Built b = build(obj(R"({"parts":[{"name":"Base","type":"box","size":[100,100,10]},{"name":"Mid","type":"box","size":[40,40,20]}],)"
            R"("mates":[{"type":"coincident_plane","target":"Base","part":"Mid","target_face":"top","part_face":"bottom"},)"
                     R"({"type":"coincident_plane","target":"Mid","part":"Base","target_face":"top","part_face":"bottom"}]})"));
        QVERIFY2(!b.ok, "contradictory cycle solved with ok=true; mates[0] is violated");
    }

    // The hub cylinder of the lever has its axis at X=0, Y=0; the pin must share it.
    void defect_coaxialUsesBoundingBoxCentreInsteadOfAxis()
    {
        const Built b = build(obj(R"({"parts":[{"name":"Lever","type":"union","operands":[{"type":"cylinder","radius":20,"height":10},)"
            R"({"type":"box","size":[100,10,10],"translate":[0,-5,0]}]},{"name":"Pin","type":"cylinder","radius":5,"height":30}],)"
            R"("mates":[{"type":"coaxial","target":"Lever","part":"Pin","axis":"axis_z"}]})"));
        if (!b.ok) return;
        const auto &p = b.m.parts[1];
        QVERIFY2(std::abs(p.bboxMin[0] + p.bboxMax[0]) < 1e-3, qPrintable(QStringLiteral("pin axis at X=%1").arg((p.bboxMin[0] + p.bboxMax[0]) / 2)));
    }

    // A shaft lying along Y is declared coaxial with a hub along Z, its axis stays perpendicular.
    void defect_coaxialOfPerpendicularCylindersIsReportedAsApplied()
    {
        const Built b = build(obj(R"({"parts":[{"name":"Hub","type":"cylinder","radius":20,"height":30},)"
            R"({"name":"Shaft","type":"cylinder","radius":10,"height":50,"rotate_deg":[90,0,0]}],)"
            R"("mates":[{"type":"coaxial","target":"Hub","part":"Shaft","axis":"axis_z"}]})"));
        if (!b.ok) return;
        const auto &p = b.m.parts[1];
        QVERIFY2(near(p.bboxMax[2] - p.bboxMin[2], 50, 1e-3), "shaft axis is perpendicular to the hub axis, mate listed as applied");
    }

    void defect_mateToDuplicatedPartNamePicksOneSilently()
    {
        const Built b = build(obj(R"({"parts":[{"name":"Base","type":"box","size":[100,100,10]},{"name":"M","type":"box","size":[40,40,20]},)"
            R"({"name":"M","type":"box","size":[40,40,20],"translate":[600,0,0]}],)"
            R"("mates":[{"type":"coincident_plane","target":"Base","part":"M","target_face":"top","part_face":"bottom"}]})"));
        QVERIFY2(!b.ok, "ambiguous part name accepted");
    }

    void ok_simpleMates()
    {
        auto one = [](const char *mate) {
            QJsonObject s = obj(R"({"parts":[{"name":"A","type":"box","size":[100,100,10]},{"name":"B","type":"box","size":[40,40,20],"translate":[300,7,9]}]})");
            s["mates"] = QJsonArray{obj(mate)};
            return build(s);
        };
        Built b = one(R"({"type":"distance","target":"A","part":"B","target_face":"top","part_face":"bottom","distance_mm":5})");
        QCOMPARE(b.m.parts[1].bboxMin[2], 15.0);
        b = one(R"({"type":"distance","target":"A","part":"B","target_face":"bottom","part_face":"top","distance_mm":5})");
        QCOMPARE(b.m.parts[1].bboxMax[2], -5.0);
        b = one(R"({"type":"coaxial","target":"A","part":"B","axis":"axis_z"})");
        QCOMPARE(b.m.parts[1].bboxMin[0], 30.0);
        QCOMPARE(b.m.parts[1].bboxMin[1], 30.0);
        QVERIFY(!one(R"({"type":"angle","target":"A","part":"B","angle_deg":30})").ok);
        QVERIFY(!one(R"({"type":"distance","target":"A","part":"Nope","target_face":"top","part_face":"bottom"})").ok);
        QVERIFY(!one(R"({"type":"coincident_plane","target":"A","part":"B","target_face":"top","part_face":"left"})").ok);
        QJsonObject s = obj(R"({"parts":[{"name":"A","type":"box","size":[100,100,10]},{"name":"B","type":"box","size":[40,40,20]}],)"
            R"("mates":[{"type":"coincident_plane","target":"A","part":"B","target_face":"top","part_face":"bottom"},)"
                     R"({"type":"distance","target":"A","part":"B","target_face":"top","part_face":"bottom","distance_mm":5}]})");
        QVERIFY(!build(s).ok);
    }
};

QTEST_GUILESS_MAIN(AuditStep)
#include "tst_AuditStep.moc"
