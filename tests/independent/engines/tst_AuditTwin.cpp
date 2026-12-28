// Independent audit of the project twin: validation, comparison, saving, twin -> DWG/IFC, DWG -> twin.
//
// The house below is laid out by hand: axes 0/6000/9500 and 0/4500/7800, outer walls 380, inner 250, partition 120, so
// every length, clear size and area in the checks follows from these numbers. Drawings for extraction are written by the
// plain DXF writer in this file, not by EngiCore; results are read with the plain DXF reader below. The same cases were
// first run on files of ezdxf 1.4 and on public drawings (docs/audit/TWIN.md).
#include "AiAgentService.h"
#include "AiDwgEngine.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <functional>

using J = QJsonObject;
using A = QJsonArray;

namespace {

J anchor(const QString &x, const QString &y, double dx = 0, double dy = 0)
{
    J a{{"axis_x", x}, {"axis_y", y}};
    if (dx != 0) a["dx_mm"] = dx;
    if (dy != 0) a["dy_mm"] = dy;
    return a;
}

J room(const QString &id, const QString &num, const QString &name, const QString &level, double x0, double y0, double x1, double y1)
{
    return {{"id", id}, {"number", num}, {"name", name}, {"level", level}, {"bounds_mm", A{x0, y0, x1, y1}},
            {"area_m2", std::round((x1 - x0) * (y1 - y0) / 1e4) / 100}};
}

// Two storeys of 3200 mm and a gable roof. Clear rooms: 5685 x 4550, 5685 x 2750, 3185 x 7420 mm.
J house()
{
    A walls, ops, rooms;
    for (const QString &n : {QString("1"), QString("2")}) {
        const QString L = "L" + n;
        auto w = [&](const char *id, const char *type, const J &a, const J &b) {
            walls << J{{"id", "W" + n + "_" + id}, {"level", L}, {"type", type}, {"from", a}, {"to", b}};
        };
        w("S", "E", anchor("1", "А"), anchor("3", "А"));
        w("N", "E", anchor("1", "В"), anchor("3", "В"));
        w("W", "E", anchor("1", "А"), anchor("1", "В"));
        w("O", "E", anchor("3", "А"), anchor("3", "В"));
        w("M", "I", anchor("2", "А"), anchor("2", "В"));
        w("P", "P", anchor("1", "Б", 0, 300), anchor("2", "Б", 0, 300));
        ops << J{{"id", "O" + n + "_1"}, {"mark", "ОК-1"}, {"kind", "window"}, {"host_wall_id", "W" + n + "_S"}, {"offset_mm", 1000},
                 {"width_mm", 1510}, {"height_mm", 1500}, {"sill_mm", 900}}
            << J{{"id", "O" + n + "_2"}, {"mark", "Д-1"}, {"kind", "door"}, {"host_wall_id", "W" + n + "_M"}, {"offset_mm", 1200},
                 {"width_mm", 910}, {"height_mm", 2100}, {"sill_mm", 0}, {"swing", "inward"}}
            << J{{"id", "O" + n + "_3"}, {"mark", "ОК-2"}, {"kind", "window"}, {"host_wall_id", "W" + n + "_O"}, {"offset_mm", 3000},
                 {"width_mm", 1810}, {"height_mm", 1500}, {"sill_mm", 900}};
        rooms << room("R" + n + "_1", n + "01", "Гостиная", L, 190, 190, 5875, 4740)
              << room("R" + n + "_2", n + "02", "Кухня", L, 190, 4860, 5875, 7610)
              << room("R" + n + "_3", n + "03", "Спальня", L, 6125, 190, 9310, 7610);
    }
    auto lvl = [](const char *id, const char *name, double z, double slab, double clear) {
        J l{{"id", id}, {"name", name}, {"coord_mm", z}};
        if (slab > 0) l["meta"] = J{{"slab_thickness_mm", slab}, {"clear_height_mm", clear}};
        return l;
    };
    return {{"schema_version", 1}, {"domain", "aec_building_v1"},
            {"project", J{{"code", "T-1"}, {"name", "Дом"}, {"stage", "Р"}, {"units", "mm"}, {"standards_profile", "RU_GOST"}}},
            {"datums", J{{"x", A{J{{"id", "1"}, {"coord_mm", 0}}, J{{"id", "2"}, {"coord_mm", 6000}}, J{{"id", "3"}, {"coord_mm", 9500}}}},
                         {"y", A{J{{"id", "А"}, {"coord_mm", 0}}, J{{"id", "Б"}, {"coord_mm", 4500}}, J{{"id", "В"}, {"coord_mm", 7800}}}},
                         {"z", A{lvl("L1", "1 этаж", 0, 220, 2980), lvl("L2", "2 этаж", 3200, 220, 2980), lvl("L3", "Кровля", 6400, 0, 0)}}}},
            {"domain_data", J{{"wall_types", A{J{{"id", "E"}, {"thickness_mm", 380}, {"load_bearing", true}, {"material", "Кирпич"}},
                                               J{{"id", "I"}, {"thickness_mm", 250}, {"load_bearing", true}}, J{{"id", "P"}, {"thickness_mm", 120}}}},
                              {"walls", walls}, {"openings", ops}, {"rooms", rooms},
                              {"roof", J{{"type", "gable"}, {"base_level", "L3"}, {"ridge_elevation_mm", 9000}, {"overhang_mm", 500}}}}}};
}

J mepPart()
{
    return {{"systems", A{J{{"id", "B1"}, {"name", "В1"}, {"kind", "water_supply"}}}},
            {"segments", A{J{{"id", "P1"}, {"system", "B1"}, {"level", "L1"}, {"kind", "pipe"}, {"diameter_mm", 25},
                             {"start_mm", A{500, 500, 300}}, {"end_mm", A{5500, 500, 300}}}}},
            {"terminals", A{J{{"id", "T1"}, {"system", "B1"}, {"level", "L1"}, {"kind", "sink"}, {"name", "Мойка"},
                              {"position_mm", A{5000, 900, 800}}, {"size_mm", A{600, 500, 200}}}}}};
}

J houseWithMep()
{
    J t = house();
    J d = t["domain_data"].toObject();
    d["mep"] = mepPart();
    d["bom"] = A{J{{"pos", 1}, {"qty", 2}}};
    t["domain_data"] = d;
    A nodes;
    for (int i = 0; i < 8; ++i) nodes << J{{"id", QString("N%1").arg(i)}, {"kind", "k"}};
    t["nodes"] = nodes;
    return t;
}

// Change one element of an array inside domain_data (or datums) by id.
void edit(J &t, const char *part, const char *list, const QString &id, const std::function<void(J &)> &f)
{
    J d = t[part].toObject();
    A a = d[list].toArray();
    for (int i = 0; i < a.size(); ++i) {
        J o = a[i].toObject();
        if (o["id"].toString() == id) { f(o); a[i] = o; }
    }
    d[list] = a;
    t[part] = d;
}
void el(J &t, const char *list, const QString &id, const std::function<void(J &)> &f) { edit(t, "domain_data", list, id, f); }
void domain(J &t, const std::function<void(J &)> &f) { J d = t["domain_data"].toObject(); f(d); t["domain_data"] = d; }
void nest(J &o, const char *key, const std::function<void(J &)> &f) { J n = o[key].toObject(); f(n); o[key] = n; }

J tool(const char *name, const J &args)
{
    static AiAgentService s;
    return s.executeToolTrusted(name, args);
}

QByteArray text(const QJsonValue &v) { return QJsonDocument(v.isArray() ? QJsonDocument(v.toArray()) : QJsonDocument(v.toObject())).toJson(QJsonDocument::Compact); }

// ---- plain DXF ----
struct Ent {
    QString type;
    QList<QPair<int, QString>> tags;
    QString s(int c) const { for (const auto &t : tags) if (t.first == c) return t.second; return {}; }
    double d(int c) const { return s(c).toDouble(); }
};

QList<Ent> readDxf(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QList<QByteArray> l = f.readAll().split('\n');
    QList<Ent> out;
    for (int i = 0; i + 1 < l.size(); i += 2) {
        const int c = l[i].trimmed().toInt();
        const QString v = QString::fromUtf8(l[i + 1]).trimmed();
        if (c == 0) out << Ent{v, {}};
        else if (!out.isEmpty()) out.last().tags << qMakePair(c, v);
    }
    return out;
}

struct Dxf {
    QByteArray body;
    double k = 1;      // drawing units per millimetre
    void put(int c, const QByteArray &v) { body += QByteArray::number(c) + "\n" + v + "\n"; }
    void num(int c, double v) { put(c, QByteArray::number(v, 'f', 8)); }
    void line(const char *layer, double x0, double y0, double x1, double y1)
    {
        put(0, "LINE"); put(8, layer);
        num(10, x0 * k); num(20, y0 * k); num(30, 0); num(11, x1 * k); num(21, y1 * k); num(31, 0);
    }
    void circle(const char *layer, double x, double y, double r) { put(0, "CIRCLE"); put(8, layer); num(10, x * k); num(20, y * k); num(30, 0); num(40, r * k); }
    void label(const char *layer, double x, double y, double h, const char *t)
    {
        put(0, "TEXT"); put(8, layer); num(10, x * k); num(20, y * k); num(30, 0); num(40, h * k); put(1, t);
    }
    bool save(const QString &path, int insUnits) const
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return false;
        f.write("0\nSECTION\n2\nHEADER\n9\n$ACADVER\n1\nAC1015\n");
        if (insUnits >= 0) f.write("9\n$INSUNITS\n70\n" + QByteArray::number(insUnits) + "\n");
        f.write("0\nENDSEC\n0\nSECTION\n2\nENTITIES\n" + body + "0\nENDSEC\n0\nEOF\n");
        return true;
    }
};

// Outer size 8600 x 5600, walls 300 (axes 8300 x 5300), partition 150 at x = 5300..5450 with a door 900 at y = 2000..2900.
Dxf planDxf(double unitsPerMm, bool labels = true)
{
    Dxf d;
    d.k = unitsPerMm;
    const char *W = "A-WALL";
    d.line(W, 0, 0, 8600, 0); d.line(W, 8600, 0, 8600, 5600); d.line(W, 8600, 5600, 0, 5600); d.line(W, 0, 5600, 0, 0);
    d.line(W, 300, 300, 5300, 300); d.line(W, 5450, 300, 8300, 300); d.line(W, 8300, 300, 8300, 5300);
    d.line(W, 8300, 5300, 5450, 5300); d.line(W, 5300, 5300, 300, 5300); d.line(W, 300, 5300, 300, 300);
    for (double x : {5300.0, 5450.0}) { d.line(W, x, 300, x, 2000); d.line(W, x, 2900, x, 5300); }
    d.line(W, 5300, 2000, 5450, 2000); d.line(W, 5300, 2900, 5450, 2900);
    if (labels) {
        const QList<QPair<double, const char *>> xs{{150, "5"}, {5375, "7"}, {8450, "9"}}, ys{{150, "C"}, {5450, "D"}};
        for (const auto &x : xs) { d.line("A-GRID", x.first, -1500, x.first, 6500); d.circle("A-GRID", x.first, -1900, 400); d.label("A-GRID", x.first - 100, -2000, 300, x.second); }
        for (const auto &y : ys) { d.line("A-GRID", -1500, y.first, 9500, y.first); d.circle("A-GRID", -1900, y.first, 400); d.label("A-GRID", -2000, y.first - 100, 300, y.second); }
    }
    return d;
}

// Length between the measured points along the dimension line (DXF groups 13/23, 14/24 and rotation 50).
double measured(const Ent &e)
{
    const double a = e.d(50) * 3.14159265358979323846 / 180;
    return std::round(std::abs((e.d(14) - e.d(13)) * std::cos(a) + (e.d(24) - e.d(23)) * std::sin(a)) * 1000) / 1000;
}

double wallLen(const J &w)
{
    const J a = w["from"].toObject(), b = w["to"].toObject(); // extraction anchors all walls to the first axes
    return std::hypot(b["dx_mm"].toDouble() - a["dx_mm"].toDouble(), b["dy_mm"].toDouble() - a["dy_mm"].toDouble());
}

using Edit = std::function<void(J &)>;

} // namespace
Q_DECLARE_METATYPE(Edit)

class TstAuditTwin : public QObject
{
    Q_OBJECT

    QTemporaryDir tmp;
    QString p(const QString &n) const { return tmp.filePath(n); }
    QString put(const QString &n, const J &t) const
    {
        QFile f(p(n));
        if (f.open(QIODevice::WriteOnly)) f.write(QJsonDocument(t).toJson());
        return p(n);
    }
    static J validate(const J &t) { return tool("validate_project_twin", {{"twin_json", t}}); }

private slots:
    void initTestCase()
    {
        QVERIFY(tmp.isValid());
        QVERIFY2(QFile::exists(qEnvironmentVariable("AICORE_DWG_CORE")), "set AICORE_DWG_CORE to the engine");
    }

    // ---- validation ----
    void validateNamesContradiction_data()
    {
        QTest::addColumn<Edit>("change");
        QTest::addColumn<QString>("id"); // the element that has to be named
        auto row = [](const char *n, const QString &id, const Edit &e) { QTest::newRow(n) << e << id; };
        row("project units metres", "project.units", [](J &t) { nest(t, "project", [](J &o) { o["units"] = "m"; }); });
        row("project units inches", "project.units", [](J &t) { nest(t, "project", [](J &o) { o["units"] = "inch"; }); });
        row("two rooms in one place", "R1_2", [](J &t) { el(t, "rooms", "R1_2", [](J &o) { o["bounds_mm"] = A{190, 190, 5875, 4740}; o["area_m2"] = 25.87; }); });
        row("rooms overlap", "R1_2", [](J &t) { el(t, "rooms", "R1_2", [](J &o) { o["bounds_mm"] = A{190, 3000, 5875, 7610}; o["area_m2"] = 26.21; }); });
        row("room outside the building", "R1_2", [](J &t) { el(t, "rooms", "R1_2", [](J &o) { o["bounds_mm"] = A{50190, 4860, 55875, 7610}; }); });
        row("wall runs through a room", "R1_1", [](J &t) { el(t, "rooms", "R1_1", [](J &o) { o["bounds_mm"] = A{190, 190, 9310, 4740}; o["area_m2"] = 41.5; }); });
        row("same room number twice", "R1_2", [](J &t) { el(t, "rooms", "R1_2", [](J &o) { o["number"] = "101"; }); });
        row("contour crosses itself", "R1_1", [](J &t) { el(t, "rooms", "R1_1", [](J &o) { o["polygon_mm"] = A{A{190, 190}, A{5875, 4740}, A{5875, 190}, A{190, 4740}}; o.remove("bounds_mm"); o["area_m2"] = 12.93; }); });
        row("contour point is text", "R1_1", [](J &t) { el(t, "rooms", "R1_1", [](J &o) { o["polygon_mm"] = A{A{190, 190}, A{5875, "190"}, A{5875, 4740}, A{190, 4740}}; }); });
        row("outer walls do not close", "W1_S", [](J &t) { el(t, "walls", "W1_S", [](J &o) { o["to"] = anchor("3", "А", -2500); }); });
        row("outer wall missing", "W1_", [](J &t) { domain(t, [](J &d) { A a; for (const auto &w : d["walls"].toArray()) if (w.toObject()["id"] != "W1_N") a << w; d["walls"] = a; }); });
        row("same wall twice", "W1_S2", [](J &t) { domain(t, [](J &d) { A a = d["walls"].toArray(); J w = a[0].toObject(); w["id"] = "W1_S2"; a << w; d["walls"] = a; }); });
        row("parallel walls inside each other", "W1_M2", [](J &t) { domain(t, [](J &d) { A a = d["walls"].toArray(); a << J{{"id", "W1_M2"}, {"level", "L1"}, {"type", "I"}, {"from", anchor("2", "А", 100)}, {"to", anchor("2", "В", 100)}}; d["walls"] = a; }); });
        row("opening taller than the storey", "O1_1", [](J &t) { el(t, "openings", "O1_1", [](J &o) { o["height_mm"] = 4000; }); });
        row("sill plus height above the storey", "O1_1", [](J &t) { el(t, "openings", "O1_1", [](J &o) { o["sill_mm"] = 2500; }); });
        row("window where another wall joins", "O1_1", [](J &t) { el(t, "openings", "O1_1", [](J &o) { o["offset_mm"] = 5200; }); });
        row("opening wider than its wall", "O1_3", [](J &t) { el(t, "openings", "O1_3", [](J &o) { o["width_mm"] = 9000; }); });
        row("door swing is not understood", "O1_2", [](J &t) { el(t, "openings", "O1_2", [](J &o) { o["swing"] = "по часовой"; }); });
        row("wall 38 m thick", "E", [](J &t) { el(t, "wall_types", "E", [](J &o) { o["thickness_mm"] = 38000; }); });
        row("axis at 1e300", "3", [](J &t) { edit(t, "datums", "x", "3", [](J &o) { o["coord_mm"] = 1e300; }); });
        row("negative slab", "L1", [](J &t) { edit(t, "datums", "z", "L1", [](J &o) { nest(o, "meta", [](J &m) { m["slab_thickness_mm"] = -220; }); }); });
        row("clear height above the storey", "L1", [](J &t) { edit(t, "datums", "z", "L1", [](J &o) { nest(o, "meta", [](J &m) { m["clear_height_mm"] = 3500; }); }); });
        row("wall ends below its floor", "W2_S", [](J &t) { el(t, "walls", "W2_S", [](J &o) { o["height_to_level"] = "L1"; }); });
        row("ridge below the roof base", "roof", [](J &t) { domain(t, [](J &d) { nest(d, "roof", [](J &r) { r["ridge_elevation_mm"] = 5000; }); }); });
        // Half span 3900 mm at 60 degrees rises 6755 mm, the ridge is 2600 mm above the base.
        row("slope contradicts the ridge", "roof", [](J &t) { domain(t, [](J &d) { nest(d, "roof", [](J &r) { r["slope_deg"] = 60; }); }); });
        row("unknown roof type", "roof", [](J &t) { domain(t, [](J &d) { nest(d, "roof", [](J &r) { r["type"] = "dome"; }); }); });
        row("ids differ in letter case only", "w1_s", [](J &t) { el(t, "walls", "W1_N", [](J &o) { o["id"] = "w1_s"; }); });
        row("host wall missing", "O1_1", [](J &t) { el(t, "openings", "O1_1", [](J &o) { o["host_wall_id"] = "NOPE"; }); });
        row("zero opening", "O1_1", [](J &t) { el(t, "openings", "O1_1", [](J &o) { o["width_mm"] = 0; }); });
    }
    void validateNamesContradiction()
    {
        QFETCH(Edit, change);
        QFETCH(QString, id);
        J t = house();
        change(t);
        const J r = validate(t);
        const J q = r["result"].toObject();
        const QByteArray said = r["ok"].toBool() ? text(q["errors"]) + text(q["warnings"]) : r["error"].toString().toUtf8();
        QVERIFY2(said.contains(id.toUtf8()), said.left(400).constData());
    }

    // No false alarms: each of these is a normal building.
    void validateAcceptsCorrectTwin_data()
    {
        QTest::addColumn<Edit>("change");
        auto row = [](const char *n, const Edit &e) { QTest::newRow(n) << e; };
        row("the house", [](J &) {});
        row("rooms measured to the axes", [](J &t) {
            domain(t, [](J &d) {
                A a;
                for (const QString &n : {QString("1"), QString("2")}) {
                    a << room("R" + n + "_1", n + "01", "А", "L" + n, 0, 0, 6000, 4800) << room("R" + n + "_2", n + "02", "Б", "L" + n, 0, 4800, 6000, 7800)
                      << room("R" + n + "_3", n + "03", "В", "L" + n, 6000, 0, 9500, 7800);
                }
                d["rooms"] = a;
            });
        });
        // L-shaped room around a corner room: bounding boxes overlap, the rooms do not.
        row("L-shaped room", [](J &t) {
            domain(t, [](J &d) {
                A walls;
                for (const auto &w : d["walls"].toArray()) if (w.toObject()["id"] != "W1_P") walls << w;
                walls << J{{"id", "W1_P1"}, {"level", "L1"}, {"type", "P"}, {"from", anchor("1", "А", 2000)}, {"to", anchor("1", "А", 2000, 2000)}}
                      << J{{"id", "W1_P2"}, {"level", "L1"}, {"type", "P"}, {"from", anchor("1", "А", 0, 2000)}, {"to", anchor("1", "А", 2000, 2000)}};
                d["walls"] = walls;
                A rooms;
                for (const auto &r : d["rooms"].toArray()) if (r.toObject()["id"] != "R1_1" && r.toObject()["id"] != "R1_2") rooms << r;
                rooms << room("R1_1", "101", "Тамбур", "L1", 190, 190, 1940, 1940)
                      << J{{"id", "R1_2"}, {"number", "102"}, {"name", "Зал"}, {"level", "L1"}, {"area_m2", 38.59},
                           {"polygon_mm", A{A{2060, 190}, A{5875, 190}, A{5875, 7610}, A{190, 7610}, A{190, 2060}, A{2060, 2060}}}};
                d["rooms"] = rooms;
                d["openings"] = A{};
            });
        });
        row("outer wall in two pieces", [](J &t) {
            domain(t, [](J &d) {
                A a;
                for (const auto &v : d["walls"].toArray()) {
                    J w = v.toObject();
                    if (w["id"] == "W1_N") { w["to"] = anchor("2", "В"); a << w; a << J{{"id", "W1_N2"}, {"level", "L1"}, {"type", "E"}, {"from", anchor("2", "В")}, {"to", anchor("3", "В")}}; }
                    else a << w;
                }
                d["walls"] = a;
            });
        });
        row("walls through two storeys", [](J &t) { for (const char *w : {"W1_S", "W1_N"}) el(t, "walls", w, [](J &o) { o["height_to_level"] = "L2"; }); });
        row("open plan, no wall between rooms", [](J &t) { domain(t, [](J &d) { A a; for (const auto &w : d["walls"].toArray()) if (w.toObject()["id"] != "W1_P") a << w; d["walls"] = a; }); });
        row("rotated wing", [](J &t) { // the east wall leans by 1000 mm; the bedroom becomes a trapezium of (3185 + 4185) / 2 x 7420
            el(t, "walls", "W1_O", [](J &o) { o["to"] = anchor("3", "В", 1000); });
            el(t, "walls", "W1_N", [](J &o) { o["to"] = anchor("3", "В", 1000); });
            el(t, "rooms", "R1_3", [](J &o) { o["polygon_mm"] = A{A{6125, 190}, A{9310, 190}, A{10261, 7610}, A{6125, 7610}}; o.remove("bounds_mm"); o["area_m2"] = 27.16; });
        });
        row("stair opening in the floor", [](J &t) { domain(t, [](J &d) { d["shafts"] = A{J{{"id", "ST"}, {"kind", "stair"}, {"levels", A{"L1", "L2"}}, {"anchor", anchor("2", "А", 400, 4000)}, {"width_mm", 2400}, {"depth_mm", 3000}}}; }); });
        row("site with ground level", [](J &t) { nest(t, "datums", [](J &d) { A z = d["z"].toArray(); z.prepend(J{{"id", "L0"}, {"name", "Земля"}, {"coord_mm", -600}}); d["z"] = z; }); });
    }
    void validateAcceptsCorrectTwin()
    {
        QFETCH(Edit, change);
        J t = house();
        change(t);
        const J r = validate(t), q = r["result"].toObject();
        QVERIFY2(q["ok"].toBool() && q["warnings"].toArray().isEmpty(), text(r).left(700).constData());
    }

    // ---- comparison ----
    void diffReportsChange_data()
    {
        QTest::addColumn<Edit>("change");
        QTest::addColumn<QString>("named");
        auto row = [](const char *n, const QString &named, const Edit &e) { QTest::newRow(n) << e << named; };
        auto mep = [](J &t, const char *list, const std::function<void(J &)> &f) {
            domain(t, [&](J &d) { nest(d, "mep", [&](J &m) { A a = m[list].toArray(); J o = a[0].toObject(); f(o); if (o.isEmpty()) a.removeAt(0); else a[0] = o; m[list] = a; }); });
        };
        row("pipe is longer", "P1", [mep](J &t) { mep(t, "segments", [](J &o) { o["end_mm"] = A{9000, 500, 300}; }); });
        row("pipe is gone", "P1", [mep](J &t) { mep(t, "segments", [](J &o) { o = J(); }); });
        row("appliance moved", "T1", [mep](J &t) { mep(t, "terminals", [](J &o) { o["position_mm"] = A{1000, 900, 800}; }); });
        row("system became heating", "B1", [mep](J &t) { mep(t, "systems", [](J &o) { o["kind"] = "heating"; }); });
        row("wall type is thicker", "wall_type:E", [](J &t) { el(t, "wall_types", "E", [](J &o) { o["thickness_mm"] = 510; }); });
        row("wall type added", "wall_type:Z", [](J &t) { domain(t, [](J &d) { A a = d["wall_types"].toArray(); a << J{{"id", "Z"}, {"thickness_mm", 200}}; d["wall_types"] = a; }); });
        row("own section of the model", "bom", [](J &t) { domain(t, [](J &d) { d["bom"] = A{J{{"pos", 1}, {"qty", 5}}}; }); });
        row("kind of model", "domain", [](J &t) { t["domain"] = "generic"; });
        row("room contour, same declared area", "R1_1", [](J &t) { el(t, "rooms", "R1_1", [](J &o) { o["bounds_mm"] = A{190, 190, 5800, 4740}; }); });
        row("field the model does not know", "R1_1", [](J &t) { el(t, "rooms", "R1_1", [](J &o) { o["finish"] = "паркет"; }); });
        row("door width", "O1_2", [](J &t) { el(t, "openings", "O1_2", [](J &o) { o["width_mm"] = 1010; }); });
        row("wall renamed", "W1_P", [](J &t) { el(t, "walls", "W1_P", [](J &o) { o["id"] = "WX"; }); });
    }
    void diffReportsChange()
    {
        QFETCH(Edit, change);
        QFETCH(QString, named);
        J b = houseWithMep();
        change(b);
        const J q = tool("diff_project_twin", {{"old_twin", houseWithMep()}, {"new_twin", b}})["result"].toObject();
        QVERIFY(q["has_changes"].toBool());
        const QByteArray lists = text(q["elements_added"]) + text(q["elements_removed"]) + text(q["elements_modified"]);
        QVERIFY2(lists.contains(named.toUtf8()), lists.constData());
    }

    void diffIgnoresWhatIsNotAChange_data()
    {
        QTest::addColumn<Edit>("change");
        QTest::newRow("same twin") << Edit([](J &) {});
        QTest::newRow("elements in another order") << Edit([](J &t) {
            auto rev = [](const A &a) { A r; for (const auto &v : a) r.prepend(v); return r; };
            domain(t, [&](J &d) { for (const char *k : {"walls", "openings", "rooms", "wall_types"}) d[k] = rev(d[k].toArray()); });
            t["nodes"] = rev(t["nodes"].toArray());
        });
        QTest::newRow("a ten-millionth of a millimetre") << Edit([](J &t) {
            edit(t, "datums", "x", "2", [](J &o) { o["coord_mm"] = 6000.0000001; });
            el(t, "openings", "O1_1", [](J &o) { o["width_mm"] = 1510.0000001; });
        });
        QTest::newRow("zero offset written out") << Edit([](J &t) { el(t, "walls", "W1_S", [](J &o) { J a = o["from"].toObject(); a["dx_mm"] = 0; o["from"] = a; }); });
    }
    void diffIgnoresWhatIsNotAChange()
    {
        QFETCH(Edit, change);
        J b = houseWithMep();
        change(b);
        const J q = tool("diff_project_twin", {{"old_twin", houseWithMep()}, {"new_twin", b}})["result"].toObject();
        QVERIFY2(!q["has_changes"].toBool() && q["elements_modified"].toArray().isEmpty(), text(q).left(500).constData());
    }

    // Qt hashes are seeded per process, so an order taken from a hash changes from run to run.
    void diffListsNodesInModelOrder()
    {
        J b = houseWithMep();
        A n = b["nodes"].toArray();
        QStringList want;
        for (int i = 0; i < 12; ++i) { n << J{{"id", QString("M%1").arg(i, 2, 10, QChar('0'))}, {"kind", "k"}}; want << QString("node:M%1").arg(i, 2, 10, QChar('0')); }
        b["nodes"] = n;
        QStringList got;
        for (const auto &v : tool("diff_project_twin", {{"old_twin", houseWithMep()}, {"new_twin", b}})["result"].toObject()["elements_added"].toArray()) got << v.toString();
        QCOMPARE(got, want);
    }

    // ---- saving ----
    void saveKeepsUnknownFields()
    {
        J t = house();
        el(t, "rooms", "R1_1", [](J &o) { o["finish"] = "паркет-42"; });
        el(t, "openings", "O1_1", [](J &o) { o["fire_rating"] = "EI30"; });
        el(t, "walls", "W1_S", [](J &o) { o["note"] = "стена-42"; });
        el(t, "wall_types", "E", [](J &o) { o["u_value"] = 0.31; });
        edit(t, "datums", "z", "L1", [](J &o) { nest(o, "meta", [](J &m) { m["use"] = "жильё-42"; }); });
        edit(t, "datums", "x", "1", [](J &o) { o["survey"] = "ось-42"; });
        nest(t, "project", [](J &o) { o["customer"] = "ООО-42"; });
        t["site"] = J{{"address", "адрес-42"}};
        const QString f = put("extra.json", t);
        QVERIFY(tool("save_project_twin", {{"file_path", f}, {"register_artifacts", A{J{{"logical_id", "a"}, {"path", "a.dwg"}}}}})["ok"].toBool());
        QFile in(f);
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray s = in.readAll();
        for (const char *w : {"паркет-42", "EI30", "стена-42", "u_value", "жильё-42", "ось-42", "ООО-42", "адрес-42"}) QVERIFY2(s.contains(w), w);
    }

    void saveDoesNotReplaceForeignFile_data()
    {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<QString>("name");
        QTest::newRow("newer schema") << QJsonDocument([] { J t = house(); t["schema_version"] = 2; return t; }()).toJson() << "newer.json";
        QTest::newRow("notes") << QByteArray("мои заметки") << "notes.json";
        QTest::newRow("damaged twin") << QJsonDocument(house()).toJson().left(900) << "damaged.json";
        QTest::newRow("drawing") << QByteArray("AC1032 drawing of the user") << "plan.dwg";
        QTest::newRow("another project") << QJsonDocument([] { J t = house(); nest(t, "project", [](J &o) { o["code"] = "OTHER"; }); return t; }()).toJson() << "other.json";
    }
    void saveDoesNotReplaceForeignFile()
    {
        QFETCH(QByteArray, content);
        QFETCH(QString, name);
        QFile f(p(name));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(content);
        f.close();
        const J r = tool("save_project_twin", {{"twin_json", house()}, {"output_path", f.fileName()}});
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY2(!r["ok"].toBool() && f.readAll() == content, text(r).left(200).constData());
    }

    // ---- twin -> DWG ----
    void planMatchesTwin()
    {
        const J r = tool("build_dwg_from_twin", {{"twin_json", house()}, {"level", "L1"}, {"output_path", p("plan.dxf")}, {"also_render_preview", false}});
        QVERIFY2(r["ok"].toBool(), text(r).constData());
        double left = 1e9, right = -1e9, top = -1e9;
        QList<double> dims, windows;
        QString texts;
        for (const Ent &e : readDxf(p("plan.dxf"))) {
            if (e.type == "LWPOLYLINE" && e.s(8) == "IR_Стены_Наруж")
                for (const auto &t : e.tags) { if (t.first == 10) { left = qMin(left, t.second.toDouble()); right = qMax(right, t.second.toDouble()); } if (t.first == 20) top = qMax(top, t.second.toDouble()); }
            if (e.type == "DIMENSION") dims << measured(e);
            if (e.type == "INSERT" && e.s(2) == "AR_WINDOW") windows << e.d(41);
            if (e.type == "ATTRIB") texts += e.s(1) + "|";
        }
        QCOMPARE(left, -190.0); QCOMPARE(right, 9690.0); QCOMPARE(top, 7990.0); // axes 9500 x 7800 plus half of 380
        for (double d : {6000.0, 3500.0, 9500.0, 4500.0, 3300.0, 7800.0}) QVERIFY2(dims.contains(d), qPrintable(QString::number(d)));
        QCOMPARE(windows, (QList<double>{1510, 1810}));
        for (const char *a : {"25,9", "15,6", "23,6"}) QVERIFY2(texts.contains(a), a);
    }

    // The swing words written by our own extractor and common ones draw a leaf; a word nobody knows is named.
    void doorLeafIsDrawnOrNamed_data()
    {
        QTest::addColumn<QString>("swing");
        for (const char *s : {"inward", "outward", "left_in", "in_left", "right_out", "по часовой", ""}) QTest::newRow(*s ? s : "empty") << s;
    }
    void doorLeafIsDrawnOrNamed()
    {
        QFETCH(QString, swing);
        J t = house();
        el(t, "openings", "O1_2", [&](J &o) { o["swing"] = swing; });
        const J r = tool("build_dwg_from_twin", {{"twin_json", t}, {"level", "L1"}, {"output_path", p("door.dxf")}, {"also_render_preview", false}});
        bool leaf = false;
        for (const Ent &e : readDxf(p("door.dxf"))) leaf = leaf || e.type == "ARC" || (e.type == "INSERT" && e.s(8) == "IR_Двери");
        const QByteArray warn = text(r["result"].toObject()["warnings"]);
        QVERIFY2(leaf || warn.contains("O1_2"), text(r).left(300).constData());
    }

    void planSaysThatNetworksAreMissing()
    {
        const J r = tool("build_dwg_from_twin", {{"twin_json", houseWithMep()}, {"level", "L1"}, {"discipline", "VK"}, {"output_path", p("vk.dxf")}, {"also_render_preview", false}});
        bool pipe = false;
        for (const Ent &e : readDxf(p("vk.dxf"))) // 5000 mm long pipe at y = 500
            pipe = pipe || (e.type == "LINE" && qAbs(qAbs(e.d(11) - e.d(10)) - 5000) < 1 && qAbs(e.d(20) - 500) < 1);
        QVERIFY2(pipe || text(r["result"].toObject()["warnings"]).contains("P1"), text(r).left(400).constData());
    }

    void planCarriesModelWarnings()
    {
        J t = house();
        el(t, "rooms", "R1_1", [](J &o) { o["area_m2"] = 33.0; }); // contour gives 25.87
        const J r = tool("build_dwg_from_twin", {{"twin_json", t}, {"level", "L1"}, {"output_path", p("warn.dxf")}, {"also_render_preview", false}});
        QVERIFY2(text(r["result"].toObject()["warnings"]).contains("R1_1"), text(r).left(300).constData());
    }

    // The twin has no ground level, so a ground mark of -0,300 and a 300 mm dimension would be invented facts.
    void facadeDoesNotInventGroundLevel()
    {
        const J r = tool("build_dwg_from_twin", {{"twin_json", house()}, {"view_kind", "facade_south"}, {"output_path", p("facade.dxf")}, {"also_render_preview", false}});
        QVERIFY(r["ok"].toBool());
        QStringList marks;
        QList<double> dims;
        for (const Ent &e : readDxf(p("facade.dxf"))) {
            if (e.type == "ATTRIB") marks << e.s(1);
            if (e.type == "DIMENSION") dims << measured(e);
        }
        for (const char *m : {"0,000", "+3,200", "+6,400", "+9,000"}) QVERIFY2(marks.contains(m), m);
        QVERIFY2(!marks.contains("-0,300") && !dims.contains(300.0) && !dims.contains(9300.0), qPrintable(marks.join(' ')));
    }

    void packageAgreesAndPassesWarnings()
    {
        const QString f = put("pkg.json", houseWithMep());
        const J r = tool("build_project_package_from_twin", {{"twin_path", f}, {"output_dir", p("pkg")}, {"disciplines", A{"AR", "VK"}}});
        QVERIFY2(r["ok"].toBool(), text(r).constData());
        const J q = r["result"].toObject();
        const QByteArray warn = text(q["warnings"]);
        QVERIFY2(warn.contains("clear_height_mm"), warn.constData()); // the IFC builder assumed 3000 mm for L3
        QVERIFY2(warn.contains("P1"), warn.constData());              // the pipe is on no sheet
        // One album, one number per sheet.
        QStringList numbers;
        for (const auto &v : q["generated_files"].toArray()) {
            if (!v.toString().endsWith(".dwg")) continue;
            const J x = AiDwgEngine::extractDwgData({{"file_path", v}, {"entity_types", A{"insert"}}, {"fields", A{"attributes"}}});
            for (const auto &row : x["result"].toObject()["rows"].toArray()) {
                const QString n = QJsonDocument::fromJson(row.toObject()["attributes"].toString().toUtf8()).object()["ЛИСТ"].toString(); // a JSON text
                if (!n.isEmpty()) numbers << n;
            }
        }
        QCOMPARE(numbers.size(), 9); // 2 storeys x 2 disciplines + section + 4 facades
        QStringList uniq = numbers;
        uniq.removeDuplicates();
        QVERIFY2(uniq.size() == numbers.size(), qPrintable(numbers.join(' ')));
    }

    // ---- DWG -> twin ----
    void extractKeepsRealSize_data()
    {
        QTest::addColumn<double>("perMm");
        QTest::addColumn<int>("insunits"); // AutoCAD system variable INSUNITS: 1 in, 2 ft, 4 mm, 5 cm, 6 m
        QTest::newRow("millimetres") << 1.0 << 4;
        QTest::newRow("centimetres") << 0.1 << 5;
        QTest::newRow("metres") << 0.001 << 6;
        QTest::newRow("inches") << 1 / 25.4 << 1;
        QTest::newRow("feet") << 1 / 304.8 << 2;
    }
    void extractKeepsRealSize()
    {
        QFETCH(double, perMm);
        QFETCH(int, insunits);
        const QString f = p(QString("u%1.dxf").arg(insunits));
        QVERIFY(planDxf(perMm).save(f, insunits));
        const J r = tool("extract_twin_from_dwg", {{"file_path", f}});
        QVERIFY2(r["ok"].toBool(), text(r).left(300).constData());
        const J d = r["result"].toObject()["twin_json"].toObject()["domain_data"].toObject();
        QList<double> len, thick;
        for (const auto &w : d["walls"].toArray()) len << std::round(wallLen(w.toObject()));
        for (const auto &w : d["wall_types"].toArray()) thick << std::round(w.toObject()["thickness_mm"].toDouble());
        std::sort(len.begin(), len.end());
        std::sort(thick.begin(), thick.end());
        QCOMPARE(thick, (QList<double>{150, 300}));
        QCOMPARE(len, (QList<double>{5300, 5300, 5300, 8300, 8300}));
        QCOMPARE(d["openings"].toArray().size(), 1);
        const J o = d["openings"].toArray()[0].toObject();
        QCOMPARE(std::round(o["width_mm"].toDouble()), 900.0);
        QCOMPARE(std::round(o["offset_mm"].toDouble()), 1850.0); // 2000 minus the axis of the lower wall at 150
    }

    // The template says inches, feet or metres, the plan is drawn in millimetres: a wall 300 mm thick cannot be 7.6 m thick.
    void extractDoubtsWrongFileUnits_data()
    {
        QTest::addColumn<int>("insunits");
        QTest::newRow("inches") << 1;
        QTest::newRow("feet") << 2;
        QTest::newRow("metres") << 6;
    }
    void extractDoubtsWrongFileUnits()
    {
        QFETCH(int, insunits);
        const QString f = p(QString("wrong%1.dxf").arg(insunits));
        QVERIFY(planDxf(1.0).save(f, insunits));
        const J r = tool("extract_twin_from_dwg", {{"file_path", f}})["result"].toObject();
        QList<double> thick;
        for (const auto &w : r["twin_json"].toObject()["domain_data"].toObject()["wall_types"].toArray())
            thick << std::round(w.toObject()["thickness_mm"].toDouble());
        std::sort(thick.begin(), thick.end());
        QCOMPARE(thick, (QList<double>{150, 300}));
        QVERIFY2(text(r["warnings"]).contains("units"), text(r["warnings"]).constData());
        // The user can still insist on the units of the file.
        const J forced = tool("extract_twin_from_dwg", {{"file_path", f}, {"units", "in"}})["result"].toObject();
        QVERIFY(text(forced["warnings"]).contains("25.4"));
    }

    // The drawing the model came from belongs to the user: an update of the project must not touch it.
    void propagationKeepsTheSourceDrawing_data()
    {
        QTest::addColumn<bool>("oldTwin"); // made before the role of the file was stored
        QTest::newRow("new twin") << false;
        QTest::newRow("old twin") << true;
    }
    void propagationKeepsTheSourceDrawing()
    {
        QFETCH(bool, oldTwin);
        const QString dir = p(oldTwin ? "prop_old" : "prop_new"), f = dir + "/plan.dxf", twin = dir + "/project_twin.json";
        QVERIFY(QDir().mkpath(dir) && planDxf(1.0).save(f, 4));
        QVERIFY(tool("extract_twin_from_dwg", {{"file_path", f}, {"output_path", twin}})["ok"].toBool());
        const auto bytes = [](const QString &path) { QFile x(path); return x.open(QIODevice::ReadOnly) ? x.readAll() : QByteArray(); };
        const QByteArray before = bytes(f);
        J t = QJsonDocument::fromJson(bytes(twin)).object();
        QVERIFY(!t.isEmpty());
        nest(t, "project", [](J &o) { o["name"] = "Changed"; });
        QJsonArray arts = t["artifacts"].toArray();
        QCOMPARE(arts.size(), 1);
        J a = arts[0].toObject();
        const QString id = a["logical_id"].toString();
        if (oldTwin) { a.remove("role"); arts[0] = a; t["artifacts"] = arts; }
        QFile out(twin);
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(QJsonDocument(t).toJson());
        out.close();
        const J all = tool("propagate_project_changes", {{"file_path", twin}, {"apply", true}});
        QCOMPARE(bytes(f), before);
        QVERIFY2(text(all).contains("plan.dxf"), text(all).left(400).constData());
        const J named = tool("propagate_project_changes", {{"file_path", twin}, {"apply", true}, {"logical_ids", QJsonArray{id}}});
        QVERIFY(!named["ok"].toBool());
        QCOMPARE(bytes(f), before);
    }

    void extractAsksForUnknownUnits()
    {
        const QString f = p("nounits.dxf");
        QVERIFY(planDxf(0.001).save(f, 0)); // metres, but the file does not say so
        const J q = tool("extract_twin_from_dwg", {{"file_path", f}})["result"].toObject();
        QVERIFY2(text(q["warnings"]).contains("units"), text(q["warnings"]).constData());
        const J fixed = tool("extract_twin_from_dwg", {{"file_path", f}, {"units", "m"}})["result"].toObject();
        QCOMPARE(fixed["stats"].toObject()["walls_count"].toInt(), 5);
    }

    void extractKeepsAxisNames()
    {
        const QString f = p("axes.dxf");
        QVERIFY(planDxf(1).save(f, 4));
        const J d = tool("extract_twin_from_dwg", {{"file_path", f}})["result"].toObject()["twin_json"].toObject()["datums"].toObject();
        QStringList x, y;
        for (const auto &v : d["x"].toArray()) x << v.toObject()["id"].toString();
        for (const auto &v : d["y"].toArray()) y << v.toObject()["id"].toString();
        QCOMPARE(x, (QStringList{"5", "7", "9"}));
        QCOMPARE(y, (QStringList{"C", "D"}));
    }

    // A room label without an area and without a contour gives no area. The engine used to write 1 m2.
    void extractDoesNotInventRoomArea()
    {
        Dxf d = planDxf(1);
        d.label("ROOMS", 2000, 3000, 200, "LIVING ROOM");
        const QString f = p("room.dxf");
        QVERIFY(d.save(f, 4));
        const J q = tool("extract_twin_from_dwg", {{"file_path", f}})["result"].toObject();
        for (const auto &v : q["twin_json"].toObject()["domain_data"].toObject()["rooms"].toArray()) QVERIFY2(v.toObject()["area_m2"].toDouble() != 1.0, text(v).constData());
        QVERIFY2(text(q["warnings"]).contains("LIVING ROOM"), text(q["warnings"]).constData());
    }

    // A plan shows no heights: values that had to be filled in are listed as assumptions and stay with the twin.
    void extractListsAssumptions()
    {
        const QString f = p("assume.dxf");
        QVERIFY(planDxf(1).save(f, 4));
        const J q = tool("extract_twin_from_dwg", {{"file_path", f}})["result"].toObject();
        const QByteArray said = text(q["assumptions"]);
        QVERIFY2(said.contains("2100"), said.constData()); // door height
        QVERIFY2(!q["twin_json"].toObject()["parameters"].toObject()["extraction_assumptions"].toArray().isEmpty(), "not kept in the twin");
        const J l = q["twin_json"].toObject()["datums"].toObject()["z"].toArray()[0].toObject()["meta"].toObject();
        QCOMPARE(l["clear_height_mm"].toDouble(), 0.0); // 0 = not given, as in every other reader of the twin
        QCOMPARE(l["slab_thickness_mm"].toDouble(), 0.0);
    }

    void extractSaysNothingWasRecognised()
    {
        Dxf d;
        d.line("0", 0, 0, 5000, 0);
        d.circle("0", 100, 100, 50);
        const QString f = p("empty.dxf");
        QVERIFY(d.save(f, 4));
        const J q = tool("extract_twin_from_dwg", {{"file_path", f}})["result"].toObject();
        QVERIFY2(text(q["warnings"]).contains("не распознан"), text(q["warnings"]).constData());
    }

    // Marks and areas on our own sheet are read back as printed. The first window is ОК-1, not «OK-2».
    void ownPlanSurvivesTheWayBack()
    {
        QVERIFY(tool("build_dwg_from_twin", {{"twin_json", house()}, {"level", "L1"}, {"output_path", p("own.dwg")}, {"also_render_preview", false}})["ok"].toBool());
        const J d = tool("extract_twin_from_dwg", {{"file_path", p("own.dwg")}})["result"].toObject()["twin_json"].toObject()["domain_data"].toObject();
        QCOMPARE(d["walls"].toArray().size(), 6);
        QStringList ops;
        for (const auto &v : d["openings"].toArray()) {
            const J o = v.toObject();
            ops << QString("%1 %2 %3").arg(o["mark"].toString()).arg(o["offset_mm"].toDouble()).arg(o["width_mm"].toDouble());
        }
        ops.sort();
        QCOMPARE(ops, (QStringList{"Д-1 1200 910", "ОК-1 1000 1510", "ОК-2 3000 1810"}));
        QCOMPARE(d["rooms"].toArray().size(), 3);
    }

    void extractDoesNotReplaceForeignFile()
    {
        const QString f = p("own2.dxf"), out = p("user_notes.json");
        QVERIFY(planDxf(1).save(f, 4));
        QFile u(out);
        QVERIFY(u.open(QIODevice::WriteOnly));
        u.write("мои заметки");
        u.close();
        QVERIFY(!tool("extract_twin_from_dwg", {{"file_path", f}, {"output_path", out}})["ok"].toBool());
        QVERIFY(u.open(QIODevice::ReadOnly));
        QCOMPARE(u.readAll(), QByteArray("мои заметки"));
    }

    // The engine-side IFC inspection counted a fixed list of classes and left out the rest without a word.
    void engineIfcInspectionNamesOtherClasses()
    {
        QByteArray s = "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION((''),'2;1');\nFILE_NAME('','',(''),(''),'','','');\nFILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n"
                       "#1=IFCPROJECT('0000000000000000000001',$,'P',$,$,$,$,$,$);\n#2=IFCBUILDINGSTOREY('0000000000000000000002',$,'1',$,$,$,$,$,.ELEMENT.,0.);\n";
        const QList<QByteArray> cls{"IFCWALL", "IFCPIPESEGMENT", "IFCPILE", "IFCRAILING", "IFCRAMP", "IFCCOVERING", "IFCREINFORCINGBAR"};
        for (int i = 0; i < cls.size(); ++i) s += "#" + QByteArray::number(10 + i) + "=" + cls[i] + "('000000000000000000001" + QByteArray::number(i) + "',$,'E" + QByteArray::number(i) + "',$,$,$,$,$);\n";
        s += "ENDSEC;\nEND-ISO-10303-21;\n";
        QFile f(p("cls.ifc"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(s);
        f.close();
        const QByteArray out = text(AiDwgEngine::convertCadBim({{"mode", "ifc_inspect"}, {"input_path", f.fileName()}, {"file_path", f.fileName()}})).toUpper();
        for (const QByteArray &c : cls) QVERIFY2(out.contains(c), c + " in " + out.left(600));
    }
};

QTEST_MAIN(TstAuditTwin)
#include "tst_AuditTwin.moc"
