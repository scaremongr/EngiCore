// Independent audit of drawing building, editing and measuring (dwg_core, reached through AICORE_DWG_CORE).
//
// The engine writes DXF; the small group-code reader below measures it. The same files were opened with ezdxf 1.4
// (audit() finds no errors), and areas were compared with shapely while the audit was made.
// Input drawings in tests/fixtures/drawing are written by ezdxf (make_draw_fixtures.py), not by EngiCore.
// Expected values are hand calculations; the formula or the standard is written next to the check.
#include "AiDomainGuide.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Entity {
    QString type;
    QList<QPair<int, QString>> tags;
    QString s(int code) const { for (const auto &t : tags) if (t.first == code) return t.second; return {}; }
    double d(int code, double fallback = 0.0) const { for (const auto &t : tags) if (t.first == code) return t.second.toDouble(); return fallback; }
    QList<double> all(int code) const { QList<double> r; for (const auto &t : tags) if (t.first == code) r << t.second.toDouble(); return r; }
    QString layer() const { return s(8); }
};

struct Dxf {
    QList<Entity> model, paper;
    QHash<QString, QList<Entity>> blocks;
    QHash<QString, QString> header;
    QList<Entity> of(const QString &type, const QString &layer = {}) const
    {
        QList<Entity> r;
        for (const Entity &e : model) if (e.type == type && (layer.isEmpty() || e.layer() == layer)) r << e;
        return r;
    }
};

Dxf readDxf(const QString &path)
{
    Dxf out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QList<QByteArray> lines = f.readAll().split('\n');
    QString section, block, var;
    Entity cur;
    auto flush = [&] {
        if (cur.type.isEmpty()) return;
        if (section == "ENTITIES") (cur.d(67) == 1.0 ? out.paper : out.model) << cur;
        else if (section == "BLOCKS" && cur.type == "BLOCK") block = cur.s(2);
        else if (section == "BLOCKS" && cur.type != "ENDBLK") {
            out.blocks[block] << cur;
            if (block.compare("*Paper_Space", Qt::CaseInsensitive) == 0 || block.startsWith("*Paper_Space", Qt::CaseInsensitive)) out.paper << cur;
        }
        cur = {};
    };
    for (qsizetype i = 0; i + 1 < lines.size(); i += 2) {
        const int code = lines[i].trimmed().toInt();
        const QString v = QString::fromUtf8(lines[i + 1]).remove('\r').trimmed();
        if (code == 0) {
            flush();
            if (v == "SECTION" || v == "ENDSEC") { section.clear(); continue; }
            cur.type = v;
        } else if (cur.type.isEmpty() && section.isEmpty() && code == 2) {
            section = v;
        } else if (section == "HEADER") {
            if (code == 9) var = v; else if (!out.header.contains(var)) out.header[var] = v;
        } else {
            cur.tags << qMakePair(code, v);
        }
    }
    flush();
    return out;
}

struct P { double x, y, b; };

/// Shoelace formula plus circular segments: r^2/2 (theta - sin theta), theta = 4 atan(bulge).
double ringArea(const QList<P> &p)
{
    double a = 0;
    for (int i = 0; i < p.size(); ++i) {
        const P u = p[i], v = p[(i + 1) % p.size()];
        a += (u.x * v.y - v.x * u.y) / 2;
        if (u.b != 0) {
            const double t = 4 * std::atan(u.b), c = std::hypot(v.x - u.x, v.y - u.y), r = c / 2 / std::sin(std::abs(t) / 2);
            a += std::copysign(r * r / 2 * (std::abs(t) - std::sin(std::abs(t))), t);
        }
    }
    return std::abs(a);
}

QList<P> vertices(const Entity &pl)
{
    QList<P> r;
    for (const auto &t : pl.tags) {
        if (t.first == 10) r << P{t.second.toDouble(), 0, 0};
        else if (t.first == 20 && !r.isEmpty()) r.last().y = t.second.toDouble();
        else if (t.first == 42 && !r.isEmpty()) r.last().b = t.second.toDouble();
    }
    return r;
}

/// Area of the first boundary path of a hatch minus the others; polyline, line and arc edges.
double hatchArea(const Entity &h)
{
    double total = 0;
    int path = -1;
    bool poly = false;
    QList<P> ring;
    int edge = 0;
    double cx = 0, cy = 0, r = 0, a0 = 0, a1 = 0, x = 0;
    auto close = [&] { if (path >= 0) total += (path == 0 ? 1 : -1) * ringArea(ring); ring.clear(); };
    for (const auto &t : h.tags) {
        const double v = t.second.toDouble();
        if (t.first == 92) { close(); ++path; poly = (t.second.toInt() & 2) != 0; edge = 0; continue; }
        if (path < 0) continue;
        if (t.first == 97 || t.first == 75) { if (t.first == 75) break; continue; }
        if (poly) {
            if (t.first == 10) ring << P{v, 0, 0};
            else if (t.first == 20 && !ring.isEmpty()) ring.last().y = v;
            else if (t.first == 42 && !ring.isEmpty()) ring.last().b = v;
            continue;
        }
        if (t.first == 72) edge = int(v);
        else if (edge == 1 && t.first == 10) x = v;
        else if (edge == 1 && t.first == 20) ring << P{x, v, 0};
        else if (edge == 2) {
            if (t.first == 10) cx = v; else if (t.first == 20) cy = v; else if (t.first == 40) r = v;
            else if (t.first == 50) a0 = v; else if (t.first == 51) a1 = v;
            else if (t.first == 73) {
                const double s = v != 0 ? 1 : -1, sweep = (a1 - a0) * kPi / 180;
                ring << P{cx + r * std::cos(a0 * kPi / 180), cy + s * r * std::sin(a0 * kPi / 180), s * std::tan(sweep / 4)};
            }
        }
    }
    close();
    return std::abs(total);
}

QString allText(const QJsonValue &v) { return QString::fromUtf8(QJsonDocument(QJsonObject{{"v", v}}).toJson(QJsonDocument::Compact)); }
QJsonArray arr(std::initializer_list<double> l) { QJsonArray a; for (double d : l) a << d; return a; }
QJsonArray pts(std::initializer_list<std::initializer_list<double>> l) { QJsonArray a; for (auto &p : l) a << arr(p); return a; }

} // namespace

class TestAuditDraw : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_fix;
    QJsonObject m_last;   // last raw reply: {ok, result|error}

    QJsonObject call(const QJsonObject &req)
    {
        QProcess p;
        p.start(qEnvironmentVariable("AICORE_DWG_CORE"), {});
        p.write(QJsonDocument(req).toJson(QJsonDocument::Compact));
        p.closeWriteChannel();
        p.waitForFinished(60000);
        QByteArray out = p.readAllStandardOutput();
        out = out.mid(qMax(qsizetype(0), out.indexOf('{')));
        m_last = QJsonDocument::fromJson(out).object();
        return m_last.value("result").toObject();
    }
    bool failed() const { return !m_last.value("ok").toBool() || m_last.value("result").toObject().value("created") == QJsonValue(false); }
    /// Everything the caller is told besides the numbers: error text, warnings, assumptions, quality issues.
    QString told() const { return allText(m_last); }
    static int warningCount(const QJsonObject &r) { return int(r.value("builder_warnings").toArray().size()); }

    Dxf build(QJsonObject req, QJsonObject *res = nullptr)
    {
        const QString out = m_dir.filePath("b.dxf");
        QFile::remove(out);
        req["op"] = "build_drawing";
        req["output_path"] = out;
        const QJsonObject r = call(req);
        if (res) *res = r;
        return readDxf(out);
    }
    Dxf draw(const QJsonArray &entities, const QString &scale = "1:1", const QString &units = "Millimeters", QJsonObject *res = nullptr)
    {
        return build({{"units", units}, {"scale", scale}, {"entities", entities}, {"auto_resolve_overlaps", false}}, res);
    }
    Dxf script(const QString &code, const QString &scale = "1:1", QJsonObject *res = nullptr, QJsonObject extra = {})
    {
        extra["units"] = "Millimeters"; extra["scale"] = scale; extra["cad_script"] = code; extra["auto_resolve_overlaps"] = false;
        return build(extra, res);
    }
    Dxf edit(const QString &file, const QJsonObject &operation, QJsonObject *res = nullptr)
    {
        const QString out = m_dir.filePath("e.dxf");
        QFile::remove(out);
        const QJsonObject r = call({{"op", "modify_geometry"}, {"file_path", m_fix + "/" + file}, {"output_path", out}, {"operations", QJsonArray{operation}}});
        if (res) *res = r;
        return readDxf(out);
    }
    /// Text drawn in the anonymous block of a dimension.
    static QString shown(const Dxf &d, const Entity &dim)
    {
        for (const Entity &e : d.blocks.value(dim.s(2)))
            if (e.type == "MTEXT" || e.type == "TEXT") return e.s(1);
        return {};
    }
    static QString cell(const QJsonObject &r, const QString &key) { return allText(r.value(key)); }

private slots:
    void initTestCase()
    {
        QVERIFY2(QFile::exists(qEnvironmentVariable("AICORE_DWG_CORE")), "set AICORE_DWG_CORE to the engine");
        m_fix = QFileInfo(QString::fromUtf8(__FILE__)).absolutePath() + "/../../fixtures/drawing";
        QVERIFY(QFile::exists(m_fix + "/edit.dxf"));
    }

    // ---------------------------------------------------------------- building: primitives

    void customBlockIsInsertedAtRealSize()
    {
        // A 900 mm door leaf defined in drawing units and inserted without a scale is 900 mm long on a 1:100 plan.
        const Dxf d = build({{"units", "Millimeters"}, {"scale", "1:100"},
            {"blocks", QJsonArray{QJsonObject{{"name", "DOOR900"}, {"entities", QJsonArray{QJsonObject{{"type", "rect"}, {"pos", arr({0, 0})}, {"width", 900}, {"height", 50}}}}}}},
            {"entities", QJsonArray{QJsonObject{{"type", "insert"}, {"block", "DOOR900"}, {"pos", arr({0, 0})}}}}});
        QCOMPARE(d.of("INSERT").size(), 1);
        QCOMPARE(d.of("INSERT").first().d(41, 1.0), 1.0);
    }

    void dimensionShowsTheMeasuredValue_data()
    {
        QTest::addColumn<double>("length"); QTest::addColumn<QString>("text");
        QTest::newRow("12.5") << 12.5 << "12,5";
        QTest::newRow("10.5") << 10.5 << "10,5";
        QTest::newRow("25.4") << 25.4 << "25,4";
        QTest::newRow("150.5") << 150.5 << "150,5";
        QTest::newRow("0.35") << 0.35 << "0,35";
        QTest::newRow("6000") << 6000.0 << "6000";
    }
    void dimensionShowsTheMeasuredValue()
    {
        // GOST 2.307-2011: the dimension number is the real size of the object. 12.5 mm was shown as 12.
        QFETCH(double, length); QFETCH(QString, text);
        const Dxf d = draw({QJsonObject{{"type", "dimension"}, {"p1", arr({0, 0})}, {"p2", arr({length, 0})}}});
        QCOMPARE(d.of("DIMENSION").size(), 1);
        QCOMPARE(shown(d, d.of("DIMENSION").first()), text);
    }

    void angularAndOrdinateDimensionsAreDrawn()
    {
        // A DIMENSION without its geometry block is invisible in other programs; ezdxf audit() deletes it.
        const Dxf d = draw({QJsonObject{{"type", "dimension"}, {"kind", "angular"}, {"vertex", arr({0, 0})}, {"p1", arr({-100, 30})}, {"p2", arr({-100, -30})}},
                            QJsonObject{{"type", "dimension"}, {"kind", "ordinate"}, {"point", arr({1234, 500})}}});
        QCOMPARE(d.of("DIMENSION").size(), 2);
        // 2 atan(30/100) = 33.4 degrees, the arc lies on the side of the points (x < 0)
        QVERIFY2(shown(d, d.of("DIMENSION")[0]).startsWith("33,4"), qPrintable(shown(d, d.of("DIMENSION")[0])));
        QVERIFY(d.of("DIMENSION")[0].d(10) < 0);
        QCOMPARE(shown(d, d.of("DIMENSION")[1]), QString("1234"));
    }

    void hatchAreaEqualsItsOutline()
    {
        const Dxf c = draw({QJsonObject{{"type", "circle"}, {"center", arr({0, 0})}, {"radius", 1000}, {"hatch", "ANSI31"}}});
        QCOMPARE(c.of("HATCH").size(), 1);
        QVERIFY2(std::abs(hatchArea(c.of("HATCH")[0]) / (kPi * 1e6) - 1) < 1e-4, "36 chords lose 0.51 % of a circle");
        // Rectangle 1000 x 500 with a semicircle of radius 500 on its lower side
        const Dxf b = draw({QJsonObject{{"type", "polyline"}, {"closed", true}, {"points", pts({{0, 0, 1}, {1000, 0, 0}, {1000, 500}, {0, 500}})}, {"hatch", "ANSI31"}}});
        QCOMPARE(b.of("HATCH").size(), 1);
        QVERIFY(std::abs(hatchArea(b.of("HATCH")[0]) - (5e5 + kPi * 125000)) < 50);
        // 100 x 100 with corner radius 10: 10000 - (4 - pi) 100
        const Dxf f = draw({QJsonObject{{"type", "fillet_polyline"}, {"closed", true}, {"radius", 10}, {"points", pts({{0, 0}, {100, 0}, {100, 100}, {0, 100}})}, {"hatch", "ANSI31"}}});
        QCOMPARE(f.of("HATCH").size(), 1);
        QVERIFY(std::abs(hatchArea(f.of("HATCH")[0]) - (10000 - (4 - kPi) * 100)) < 1);
    }

    void ellipseArcCoversTheRequestedAngles()
    {
        // rx = 10, ry = 20, 0..90 degrees runs from (10, 0) to (0, 20)
        const Dxf d = draw({QJsonObject{{"type", "ellipse"}, {"center", arr({0, 0})}, {"rx", 10}, {"ry", 20}, {"start_angle_deg", 0}, {"end_angle_deg", 90}}});
        const Entity e = d.of("ELLIPSE").value(0);
        auto at = [&](double t) {
            const double mx = e.d(11), my = e.d(21), k = e.d(40);
            return QPointF(mx * std::cos(t) - my * k * std::sin(t), my * std::cos(t) + mx * k * std::sin(t));
        };
        QVERIFY(QLineF(at(e.d(41)), QPointF(10, 0)).length() < 1e-6);
        QVERIFY(QLineF(at(e.d(42)), QPointF(0, 20)).length() < 1e-6);
    }

    void annotationsKeepPaperSizeInMetreDrawings()
    {
        // At 1:100 a 10 mm cut stroke is 1 m long; in a metre drawing that is 1 unit, not 1000.
        const Dxf d = draw({QJsonObject{{"type", "section_mark"}, {"p1", arr({0, 0})}, {"p2", arr({5, 0})}, {"label", "1"}},
                            QJsonObject{{"type", "mleader"}, {"target", arr({0, 0})}, {"text", "A"}},
                            QJsonObject{{"type", "dimension"}, {"p1", arr({0, 0})}, {"p2", arr({5, 0})}},
                            QJsonObject{{"type", "elevation_mark"}, {"pos", arr({0, 2})}, {"value", "+3,300"}}}, "1:100", "Meters");
        QVERIFY(!d.of("LINE").isEmpty());
        for (const Entity &e : d.of("LINE"))
            QVERIFY2(std::hypot(e.d(11) - e.d(10), e.d(21) - e.d(20)) < 3.0, "annotation line is longer than 30 mm on paper");
        for (const Entity &e : d.of("DIMENSION")) QVERIFY(std::abs(e.d(20)) < 3.0);
        for (const Entity &e : d.of("INSERT")) QCOMPARE(e.d(41, 1.0), 0.1);
    }

    void thirdCoordinateOfAPolylineIsNotAGiantArc()
    {
        // [x, y, z] with z = 300: a bulge of 300 would be a full circle bulging out of the drawing.
        QJsonObject r;
        const Dxf d = draw({QJsonObject{{"type", "polyline"}, {"points", pts({{0, 0, 300}, {1000, 0, 300}, {1000, 500, 300}})}}}, "1:1", "Millimeters", &r);
        QCOMPARE(d.of("LWPOLYLINE").size(), 1);
        for (const P &p : vertices(d.of("LWPOLYLINE")[0])) QCOMPARE(p.b, 0.0);
        QCOMPARE(d.of("LWPOLYLINE")[0].d(38), 300.0);
    }

    void rectangleHonoursRotationAndFillet()
    {
        QJsonObject r;
        const Dxf d = draw({QJsonObject{{"type", "rect"}, {"pos", arr({0, 0})}, {"width", 1000}, {"height", 500}, {"rotation_deg", 30}},
                            QJsonObject{{"type", "rect"}, {"pos", arr({0, 0})}, {"width", 1000}, {"height", 500}, {"fillet", 100}}}, "1:1", "Millimeters", &r);
        QCOMPARE(d.of("LWPOLYLINE").size(), 2);
        const P p = vertices(d.of("LWPOLYLINE")[0])[1];
        QVERIFY(std::abs(p.x - 1000 * std::cos(kPi / 6)) < 1e-6 && std::abs(p.y - 500) < 1e-6);
        QVERIFY(std::abs(ringArea(vertices(d.of("LWPOLYLINE")[1])) - (5e5 - (4 - kPi) * 1e4)) < 1e-3);
    }

    void skippedPrimitivesAreReported()
    {
        const QJsonArray bad{QJsonObject{{"type", "hatch"}, {"points", pts({{0, 0}, {1, 1}})}}, QJsonObject{{"type", "text"}, {"pos", arr({0, 0})}},
                             QJsonObject{{"type", "spline"}}, QJsonObject{{"type", "mleader"}, {"text", "x"}},
                             QJsonObject{{"type", "arc"}, {"center", arr({0, 0})}, {"radius", 0}},
                             QJsonObject{{"type", "dim_chain"}, {"points", pts({{0, 0}})}}, QJsonObject{{"type", "wipeout"}},
                             QJsonObject{{"type", "revision_cloud"}}, QJsonObject{{"type", "break_line"}, {"p1", arr({0, 0})}, {"p2", arr({0, 0})}}};
        QJsonObject r;
        const Dxf d = draw(bad, "1:1", "Millimeters", &r);
        QCOMPARE(d.model.size(), 0);
        QCOMPARE(warningCount(r), int(bad.size()));
    }

    void missingCoordinatesAreNotZero_data()
    {
        QTest::addColumn<QJsonObject>("entity");
        QTest::newRow("line from text") << QJsonObject{{"type", "line"}, {"p1", "abc"}, {"p2", arr({100, 0})}};
        QTest::newRow("circle, misspelt centre") << QJsonObject{{"type", "circle"}, {"centre", arr({500, 500})}, {"radius", 10}};
        QTest::newRow("circle without radius") << QJsonObject{{"type", "circle"}, {"center", arr({500, 500})}};
        QTest::newRow("text without position") << QJsonObject{{"type", "text"}, {"text", "x"}, {"at", arr({5, 5})}};
        QTest::newRow("insert without position") << QJsonObject{{"type", "insert"}, {"block", "SPDS_AXIS_BUBBLE"}};
        QTest::newRow("dimension without p2") << QJsonObject{{"type", "dimension"}, {"p1", arr({500, 500})}};
        QTest::newRow("unreadable radius") << QJsonObject{{"type", "circle"}, {"center", arr({0, 0})}, {"radius", "ten"}};
    }
    void missingCoordinatesAreNotZero()
    {
        QFETCH(QJsonObject, entity);
        QJsonObject r;
        draw({entity}, "1:1", "Millimeters", &r);
        QVERIFY2(failed() || warningCount(r) > 0, "a coordinate or a size was invented without a word");
    }

    void unknownUnitsAndScaleAreRefused()
    {
        const QJsonArray line{QJsonObject{{"type", "line"}, {"p1", arr({0, 0})}, {"p2", arr({100, 0})}}};
        QJsonObject r;
        const Dxf dm = draw(line, "1:1", "dm", &r);
        QVERIFY2(failed() || dm.header.value("$INSUNITS").toInt() == 14, "decimetres silently became millimetres");   // DXF: 14 = dm
        draw(line, "1:1", "parsec", &r);
        QVERIFY(failed());
        draw(line, "abc", "Millimeters", &r);
        QVERIFY2(failed() || warningCount(r) > 0, "an unreadable scale silently became 1:100");
    }

    void unknownLayoutIsReported()
    {
        QJsonObject r;
        draw({QJsonObject{{"type", "line"}, {"p1", arr({0, 0})}, {"p2", arr({100, 0})}, {"layout", QStringLiteral("Лист 9")}}}, "1:1", "Millimeters", &r);
        QVERIFY2(failed() || told().contains(QStringLiteral("Лист 9")), "an object for a missing sheet went to model space");
    }

    void arraysAreCompleteOrReported()
    {
        QJsonObject r;
        const Dxf d = draw({QJsonObject{{"type", "linear_array"}, {"count", 600}, {"dx", 10}, {"entities", QJsonArray{QJsonObject{{"type", "line"}, {"p1", arr({0, 0})}, {"p2", arr({0, 5})}}}}}}, "1:1", "Millimeters", &r);
        QVERIFY2(d.of("LINE").size() == 600 || failed() || warningCount(r) > 0, "600 copies asked, 500 made, nothing said");
    }

    void mirroredGroupKeepsDimensions()
    {
        QJsonObject r;
        const Dxf d = draw({QJsonObject{{"type", "mirror_group"}, {"axis_x", 0}, {"entities", QJsonArray{QJsonObject{{"type", "dimension"}, {"p1", arr({10, 0})}, {"p2", arr({30, 0})}}}}}}, "1:1", "Millimeters", &r);
        QVERIFY2(d.of("DIMENSION").size() == 2 || warningCount(r) > 0, "a dimension was left out of the mirrored half");
    }

    void booleanWithCirclesAndArcs()
    {
        // 100 x 100 minus a circle of radius 25: hole area pi 625
        const QJsonArray sq = pts({{0, 0}, {100, 0}, {100, 100}, {0, 100}});
        auto hole = [&](const QJsonValue &b) {
            QJsonObject r;
            const Dxf d = draw({QJsonObject{{"type", "boolean_subtract"}, {"a", sq}, {"b", b}}}, "1:1", "Millimeters", &r);
            if (failed() || warningCount(r) > 0) return kPi * 625;
            double a = 0;
            for (const Entity &e : d.of("LWPOLYLINE")) { const double v = ringArea(vertices(e)); if (v < 9000) a += v; }
            return a;
        };
        QVERIFY(std::abs(hole(QJsonArray{pts({{25, 50, 1}, {75, 50, 1}})}) - kPi * 625) < 0.5);
        QVERIFY(std::abs(hole(QJsonArray{QJsonObject{{"center", arr({50, 50})}, {"radius", 25}}}) - kPi * 625) < 0.5);
    }

    void revisionCloudBulgesOutwards()
    {
        // The arcs of a revision cloud are convex: the cloud covers the marked rectangle.
        const Dxf d = draw({QJsonObject{{"type", "revision_cloud"}, {"bbox", arr({0, 0, 5000, 3000})}}}, "1:100");
        QVERIFY(!d.of("LWPOLYLINE").isEmpty());
        QVERIFY(ringArea(vertices(d.of("LWPOLYLINE")[0])) > 5000.0 * 3000.0);
    }

    // ---------------------------------------------------------------- building: cad_script

    void circleOfTheScriptKeepsItsArea()
    {
        const Dxf d = script("cad.subtract(cad.rectPoly(0,0,100,100),cad.circlePoly(50,50,20)); cad.setLayer('H'); cad.hatchCircle(0,0,10);");
        double hole = 0;
        for (const Entity &e : d.of("LWPOLYLINE")) { const double a = ringArea(vertices(e)); if (a < 9000) hole = a; }
        QVERIFY2(std::abs(hole / (kPi * 400) - 1) < 1e-3, qPrintable(QString::number(hole)));
        QVERIFY(std::abs(hatchArea(d.of("HATCH").value(0)) / (kPi * 100) - 1) < 1e-3);
    }

    void cookbookExamplesDrawWhatTheySay_data()
    {
        QTest::addColumn<QString>("language");
        QTest::newRow("en") << "en"; QTest::newRow("ru") << "ru";
    }
    void cookbookExamplesDrawWhatTheySay()
    {
        QFETCH(QString, language);
        const QStringList parts = AiDomainGuide::cookbookByTopic("cad_script", language).split("```js\n").mid(1);
        QVERIFY(parts.size() >= 2);
        // Flange: outside diameter 160, bore 56 (from the table of the example itself)
        QJsonObject r;
        const Dxf a = script(parts[0].section("```", 0, 0), "1:1", &r, {{"sheet", QJsonObject{{"name", "S1"}, {"format", "A3"}, {"scale", "1:1"}}}});
        QStringList dims;
        for (const Entity &e : a.of("DIMENSION")) dims << shown(a, e);
        QVERIFY2(dims.contains(QStringLiteral("Ø160")) && dims.contains(QStringLiteral("Ø56")), qPrintable(dims.join(' ')));
        QVERIFY2(!a.paper.isEmpty(), "sheet");
        // Enclosure 6000 x 4000: the outline exists
        const Dxf b = script(parts[1].section("```", 0, 0), "1:50");
        bool outline = false;
        for (const Entity &e : b.of("LWPOLYLINE")) outline = outline || std::abs(ringArea(vertices(e)) - 24e6) < 1;
        QVERIFY2(outline, "the wall outline of the example is not drawn");
    }

    void documentedArraySignaturesWork()
    {
        // Run exactly the argument order the cookbook documents.
        const QString doc = AiDomainGuide::cookbookByTopic("cad_script", "en");
        auto callOf = [&](const QString &name, QHash<QString, QString> values) {
            const QString args = QRegularExpression("cad\\." + name + "\\(([^)]*)\\)").match(doc).captured(1);
            QStringList out;
            for (QString a : args.split(',')) { a = a.trimmed().remove('?'); out << values.value(a, "undefined_" + a); }
            return "cad." + name + "(" + out.join(',') + ");";
        };
        const Dxf l = script("let i=cad.circle(10,0,2);" + callOf("arrayLinear", {{"ids", "i"}, {"dx", "5"}, {"dy", "0"}, {"count", "3"}}));
        QCOMPARE(l.of("CIRCLE").size(), 3);
        QCOMPARE(l.of("CIRCLE")[2].d(10), 20.0);
        const Dxf p = script("let i=cad.circle(10,0,2);" + callOf("arrayPolar", {{"ids", "i"}, {"cx", "0"}, {"cy", "0"}, {"count", "4"}, {"totalDeg", "360"}}));
        QCOMPARE(p.of("CIRCLE").size(), 4);
        QVERIFY(std::abs(p.of("CIRCLE")[2].d(10) + 10) < 1e-9);
    }

    void swappedArrayArgumentsAreRefused()
    {
        script("let i=cad.circle(10,0,2); cad.arrayPolar(i,0,0,4);");
        QVERIFY2(failed(), "count = 0 silently made no copies");
    }

    void scriptInsertTakesAnOptionsObject()
    {
        const Dxf d = script("cad.blockDef('DB',()=>{cad.rect(0,0,900,50)}); cad.insert('DB',0,0,{scale:2,rotation:90});", "1:100");
        QCOMPARE(d.of("INSERT").size(), 1);
        QCOMPARE(d.of("INSERT")[0].d(41, 1.0), 2.0);
        QCOMPARE(d.of("INSERT")[0].d(50), 90.0);
    }

    void scriptMirrorTakesPoints()
    {
        const Dxf d = script("let i=cad.circle(10,0,2); cad.mirror(i,[0,0],[0,100]);");
        QCOMPARE(d.of("CIRCLE").size(), 2);
        QCOMPARE(d.of("CIRCLE")[1].d(10), -10.0);
    }

    void scriptArgumentsThatAreNotNumbersAreErrors_data()
    {
        QTest::addColumn<QString>("code");
        QTest::newRow("text radius") << "cad.circle(0,0,'abc');";
        QTest::newRow("missing end") << "cad.line(0,0,100);";
        QTest::newRow("undefined property") << "let p={x:1}; cad.line(0,0,p.width,10);";
        QTest::newRow("profile object without sizes") << "cad.steelProfile('I',{height:300});";
        QTest::newRow("polygon of nothing") << "cad.polygon(null);";
    }
    void scriptArgumentsThatAreNotNumbersAreErrors()
    {
        QFETCH(QString, code);
        QJsonObject r;
        script(code, "1:1", &r);
        QVERIFY2(failed() || warningCount(r) > 0, "drawn with zeros instead of an error");
    }

    void scriptOffsetOfAnEntityWorksOrFails()
    {
        QJsonObject r;
        const Dxf d = script("let c=cad.circle(0,0,10); cad.offset(c,3);", "1:1", &r);
        QVERIFY2(d.of("CIRCLE").size() == 2 || failed() || warningCount(r) > 0, "nothing drawn, nothing said");
    }

    void scriptKeepsTheChosenLayer()
    {
        const Dxf d = script("cad.layer('CENTER',{color:1}); cad.setLayer('CENTER'); cad.centerline(0,0,100,0); cad.setLayer('DIM'); cad.dim(0,0,100,0);");
        QCOMPARE(d.of("LINE", "CENTER").size(), 1);
        QCOMPARE(d.of("DIMENSION", "DIM").size(), 1);
    }

    // ---------------------------------------------------------------- editing (drawing written by ezdxf)

    void movedHatchKeepsItsArcEdge()
    {
        // Half disc of radius 20: area pi 200, moved 1000 to the right
        const Dxf d = edit("edit.dxf", {{"action", "move"}, {"filter_layer", "HATCH"}, {"delta", arr({1000, 0})}});
        QCOMPARE(d.of("HATCH").size(), 1);
        QVERIFY(std::abs(hatchArea(d.of("HATCH")[0]) - kPi * 200) < 1e-3);
    }

    void rotatedDimensionKeepsItsValue()
    {
        const Dxf d = edit("edit.dxf", {{"action", "rotate"}, {"filter_layer", "DIM"}, {"angle_deg", 90}, {"base_point", arr({0, 0})}});
        QCOMPARE(d.of("DIMENSION").size(), 1);
        const Entity e = d.of("DIMENSION")[0];
        const double a = e.d(50) * kPi / 180;   // measured along the rotation of the dimension line
        QVERIFY(std::abs(std::abs((e.d(14) - e.d(13)) * std::cos(a) + (e.d(24) - e.d(23)) * std::sin(a)) - 100) < 1e-6);
    }

    void unequalScaleDoesNotMakeAWrongCircle()
    {
        // x2, y1 turns a circle of radius 10 into an ellipse 20 x 10
        QJsonObject r;
        const Dxf d = edit("edit.dxf", {{"action", "scale"}, {"filter_layer", "ROUND"}, {"factor", arr({2, 1})}, {"base_point", arr({0, 0})}}, &r);
        QCOMPARE(d.of("CIRCLE", "ROUND").size() == 1 && d.of("CIRCLE", "ROUND")[0].d(40) == 20.0, false);
        if (!d.of("ELLIPSE").isEmpty()) {
            QCOMPARE(d.of("ELLIPSE")[0].d(11), 20.0);
            QCOMPARE(d.of("ELLIPSE")[0].d(40), 0.5);
        }
    }

    void circleWithReversedNormalMovesTheSameWay()
    {
        // World centre (1200, 0) moved by +1000 is (2200, 0), that is (-2200, 0) in its own coordinate system
        const Dxf d = edit("edit.dxf", {{"action", "move"}, {"filter_layer", "OCS"}, {"delta", arr({1000, 0})}});
        const Entity e = d.of("CIRCLE", "OCS").value(0);
        QCOMPARE(e.d(10) * (e.d(230, 1.0) < 0 ? -1 : 1), 2200.0);
    }

    void typeFilterMatchesOnlyThatType()
    {
        // MIX holds one LINE and one LWPOLYLINE
        const Dxf d = edit("edit.dxf", {{"action", "set_properties"}, {"filter_layer", "MIX"}, {"filter_type", "LINE"}, {"properties", QJsonObject{{"layer", "A"}}}, {"layer", "A"}});
        QCOMPARE(d.of("LINE", "MIX").size(), 0);
        QCOMPARE(d.of("LWPOLYLINE", "MIX").size(), 1);
    }

    void lockedLayerIsNotEdited()
    {
        // As in AutoCAD: objects on a locked layer cannot be changed, and the command says so.
        QJsonObject r;
        const Dxf d = edit("edit.dxf", {{"action", "move"}, {"select_all", true}, {"delta", arr({1000, 0})}}, &r);
        QCOMPARE(d.of("LINE", "LOCKED")[0].d(10), 0.0);
        QVERIFY(allText(r).contains(QStringLiteral("LOCKED")));
    }

    void modelFilterDoesNotTouchSheets()
    {
        // Layer A also has a line on Layout1; moving model objects by 1 m must not push the sheet line off the paper.
        QJsonObject r;
        const Dxf d = edit("edit.dxf", {{"action", "move"}, {"filter_layer", "A"}, {"delta", arr({1000, 0})}}, &r);
        QCOMPARE(d.of("LINE", "A")[0].d(10), 1000.0);
        bool found = false;
        for (const Entity &e : d.paper) if (e.type == "LINE" && e.layer() == "A") { found = true; QCOMPARE(e.d(10), 10.0); }
        QVERIFY(found);
    }

    void mirrorReportsWhatItSkipped()
    {
        QJsonObject r;
        const Dxf d = edit("edit.dxf", {{"action", "mirror"}, {"filter_layer", "DIM"}, {"p1", arr({0, 0})}, {"p2", arr({0, 100})}}, &r);
        QVERIFY2(d.of("DIMENSION").size() == 2 || warningCount(r) > 0 || !m_last.value("ok").toBool(), "the dimension was skipped silently");
    }

    void attributesOfOtherProgramsStayOnTheBlock()
    {
        const Dxf d = edit("edit.dxf", {{"action", "move"}, {"filter_layer", "MIX"}, {"delta", arr({1, 0})}});
        QCOMPARE(d.of("INSERT").size(), 1);
        QCOMPARE(d.of("INSERT")[0].d(66), 1.0);      // "attributes follow"
        bool follows = false;
        for (int i = 1; i < d.model.size(); ++i)
            follows = follows || (d.model[i].type == "ATTRIB" && d.model[i - 1].type == "INSERT" && d.model[i].s(1) == "K-17");
        QVERIFY(follows);
    }

    void templateIsNotChangedByAddingToIt()
    {
        QJsonObject r;
        const Dxf d = build({{"template_path", m_fix + "/template.dxf"}, {"scale", "1:100"}, {"entities", QJsonArray{QJsonObject{{"type", "line"}, {"p1", arr({0, 5})}, {"p2", arr({10, 5})}}}}}, &r);
        QCOMPARE(d.of("LINE").size(), 2);
        QCOMPARE(d.header.value("$INSUNITS").toInt(), 6);          // metres
        QCOMPARE(d.header.value("$LTSCALE").toDouble(), 0.5);
        const QList<Entity> t = d.of("TEXT", "USER");
        QCOMPARE(t.size(), 2);
        QCOMPARE(t[1].d(10), 1.1);                                  // the author's text was not moved
        QCOMPARE(t[1].d(20), 1.05);
    }

    // ---------------------------------------------------------------- generators and sheets

    void slabBarsFollowTheStep()
    {
        // 3000 mm wide slab, cover 20, step 200: floor((3000 - 40) / 200) + 1 = 15 bars at least, not 3 and 4
        QJsonObject r;
        const Dxf d = build({{"scale", "1:20"}, {"reinforcement", QJsonObject{{"mode", "slab"}, {"width_mm", 3000}, {"height_mm", 200}, {"length_mm", 6000}, {"cover_mm", 20},
            {"top_bars", QJsonObject{{"diameter", 10}, {"step_mm", 200}}}, {"bottom_bars", QJsonObject{{"diameter", 12}, {"step_mm", 200}}}}}}, &r);
        QString text;
        for (const Entity &e : d.model) if (e.type == "MTEXT" || e.type == "TEXT") text += e.s(1) + "|";
        const auto m = QRegularExpression(QStringLiteral("(\\d+)Ø10")).match(text);
        QVERIFY2(m.hasMatch() && m.captured(1).toInt() >= 15 && m.captured(1).toInt() <= 16, qPrintable(text));
    }

    void clippedViewIsReported()
    {
        // 20 x 9 m at 1:10 needs a sheet of 2 m; the view shows a part of it.
        QJsonObject r;
        build({{"scale", "1:10"}, {"entities", QJsonArray{QJsonObject{{"type", "rect"}, {"pos", arr({0, 0})}, {"width", 20000}, {"height", 9000}}}},
               {"gost_sheet", QJsonObject{{"name", "S"}, {"format", "A3"}, {"scale", "1:10"}}}}, &r);
        QVERIFY2(warningCount(r) > 0, "the drawing is cut off by the viewport and nothing is said");
        QVERIFY(r.value("quality_report").toObject().value("score").toInt() < 90);
    }

    void sheetUsesTheScaleOfTheDrawing()
    {
        // Texts are sized for 1:10 (25 mm = 2.5 mm on paper), so the view must be 1:10 when no other scale is asked.
        QJsonObject r;
        const Dxf d = build({{"scale", "1:10"}, {"entities", QJsonArray{QJsonObject{{"type", "rect"}, {"pos", arr({0, 0})}, {"width", 1000}, {"height", 1000}}, QJsonObject{{"type", "text"}, {"pos", arr({0, 0})}, {"text", "A"}}}},
               {"gost_sheet", QJsonObject{{"name", "S"}, {"format", "A3"}}}}, &r);
        double scale = 0;
        for (const Entity &e : d.paper) if (e.type == "VIEWPORT" && e.d(69) != 1.0 && e.d(41) > 0) scale = e.d(45) / e.d(41);
        QVERIFY2(std::abs(scale - 10) < 1e-6, qPrintable(QString::number(scale)));
    }

    void unknownFormatAndFormAreReported()
    {
        const QJsonArray line{QJsonObject{{"type", "line"}, {"p1", arr({0, 0})}, {"p2", arr({1000, 0})}}};
        QJsonObject r;
        build({{"scale", "1:10"}, {"entities", line}, {"gost_sheet", QJsonObject{{"name", "S"}, {"format", "B2"}}}}, &r);
        QVERIFY2(failed() || warningCount(r) > 0, "B2 silently became A3");
        build({{"scale", "1:10"}, {"entities", line}, {"gost_sheet", QJsonObject{{"name", "S"}, {"format", "A3"}, {"form", 7}}}}, &r);
        QVERIFY2(failed() || warningCount(r) > 0, "form 7 silently became form 3");
    }

    void sheetGeometryFollowsGost()
    {
        // GOST 2.301-68: A3 420 x 297. GOST R 21.101-2020: margins 20 left, 5 other sides; main title block, form 3, 185 x 55.
        const Dxf d = build({{"scale", "1:10"}, {"entities", QJsonArray{QJsonObject{{"type", "line"}, {"p1", arr({0, 0})}, {"p2", arr({1000, 0})}}}}, {"gost_sheet", QJsonObject{{"name", "S"}, {"format", "A3"}, {"form", 3}}}});
        bool sheet = false, frame = false;
        for (const Entity &e : d.paper) {
            if (e.type != "LWPOLYLINE") continue;
            const QList<P> v = vertices(e);
            if (v.size() != 4) continue;
            const double w = std::abs(v[2].x - v[0].x), h = std::abs(v[2].y - v[0].y);
            sheet = sheet || (w == 420 && h == 297);
            frame = frame || (w == 395 && h == 287 && std::min(v[0].x, v[2].x) == 20 && std::min(v[0].y, v[2].y) == 5);
        }
        QVERIFY(sheet); QVERIFY(frame);
    }

    void axonometricSpecificationHasNoHiddenReserve()
    {
        // Two pipes of 3 m and 4 m are 7.0 m; the table said 7.4.
        QJsonObject r;
        build({{"scale", "1:100"}, {"gost_sheet", QJsonObject{{"name", "S"}, {"format", "A3"}}}, {"axonometric", QJsonObject{{"system", QStringLiteral("В1")},
            {"nodes", QJsonArray{QJsonObject{{"id", "a"}, {"x", 0}, {"y", 0}, {"z", 0}}, QJsonObject{{"id", "b"}, {"x", 3000}, {"y", 0}, {"z", 0}}, QJsonObject{{"id", "c"}, {"x", 3000}, {"y", 4000}, {"z", 0}}}},
            {"pipes", QJsonArray{QJsonObject{{"from", "a"}, {"to", "b"}, {"diameter", 20}}, QJsonObject{{"from", "b"}, {"to", "c"}, {"diameter", 20}}}}}}}, &r);
        QFile f(m_dir.filePath("b.dxf"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString all = QString::fromUtf8(f.readAll());
        QVERIFY2(!QRegularExpression("\\n7,4\\r?\\n").match(all).hasMatch(), "length with an unmarked 5 % reserve");
        QVERIFY(QRegularExpression("7,0").match(all).hasMatch());
    }

    void inventedValuesAreListed_data()
    {
        QTest::addColumn<QJsonObject>("req"); QTest::addColumn<QString>("word");
        QTest::newRow("truss sections") << QJsonObject{{"steel_truss", QJsonObject{{"mark", "F1"}, {"span_mm", 18000}, {"height_mm", 2000}}}} << QStringLiteral("140");
        QTest::newRow("concrete and stirrup class") << QJsonObject{{"reinforcement", QJsonObject{{"mode", "beam"}, {"width_mm", 300}, {"height_mm", 500}, {"length_mm", 6000}, {"top_bars", QJsonObject{{"count", 2}, {"diameter", 12}}}, {"bottom_bars", QJsonObject{{"count", 2}, {"diameter", 16}}}, {"stirrups", QJsonObject{{"diameter", 8}, {"step_mm", 200}}}}}} << "B25";
        QTest::newRow("facade levels") << QJsonObject{{"detail_assembly", QJsonObject{{"kind", "facade"}, {"floors", arr({0, 3300, 6600})}, {"width_mm", 12000}}}} << QStringLiteral("0,450");
    }
    void inventedValuesAreListed()
    {
        QFETCH(QJsonObject, req); QFETCH(QString, word);
        QJsonObject r;
        build(req, &r);
        const QString w = allText(r.value("assumptions")) + allText(r.value("builder_warnings"));
        QVERIFY2(w.contains(word), qPrintable("not declared as an assumption: " + word));
    }

    void scoreSeesObviousErrors_data()
    {
        QTest::addColumn<QJsonObject>("req");
        const QJsonObject rect{{"type", "rect"}, {"pos", arr({0, 0})}, {"width", 3000}, {"height", 2000}};
        QTest::newRow("dimension 3000 says 5000") << QJsonObject{{"entities", QJsonArray{rect, QJsonObject{{"type", "dimension"}, {"p1", arr({0, 0})}, {"p2", arr({3000, 0})}, {"text", "5000"}, {"offset", -500}}}}};
        QTest::newRow("empty sheet") << QJsonObject{{"entities", QJsonArray{}}, {"gost_sheet", QJsonObject{{"name", "S"}, {"format", "A3"}}}};
        QTest::newRow("view of an empty place") << QJsonObject{{"entities", QJsonArray{rect}}, {"gost_sheet", QJsonObject{{"name", "S"}, {"format", "A3"}, {"viewports", QJsonArray{QJsonObject{{"model_bbox", arr({100000, 100000, 103000, 102000})}, {"scale", "1:20"}}}}}}};
        QJsonArray same;
        for (int i = 0; i < 20; ++i) same << QJsonObject{{"type", "line"}, {"p1", arr({0, 0})}, {"p2", arr({1000, 0})}};
        QTest::newRow("20 lines on top of each other") << QJsonObject{{"entities", same}};
    }
    void scoreSeesObviousErrors()
    {
        QFETCH(QJsonObject, req);
        QJsonObject r;
        build(req, &r);
        const int score = r.value("quality_report").toObject().value("score").toInt();
        QVERIFY2(score < 90, qPrintable("score " + QString::number(score)));
    }

    // ---------------------------------------------------------------- measuring

    QJsonObject boq() { return call({{"op", "extract_boq_takeoff"}, {"file_path", m_fix + "/takeoff.dxf"}}); }
    static QJsonObject network(const QJsonObject &r, const QString &layer)
    {
        for (const QJsonValue &v : r.value("linear_networks").toArray()) if (v.toObject().value("layer") == layer) return v.toObject();
        return {};
    }

    void takeoffCountsVerticalPipes()
    {
        // 5 m along the floor and a 3 m riser
        QCOMPARE(network(boq(), "PIPE").value("raw_length_m").toDouble(), 8.0);
    }

    void takeoffRoundsTheReserveCorrectly()
    {
        // 7.0 m x 1.10 = 7.7 m, not 7.8
        QCOMPARE(network(boq(), "CABLE").value("design_length_m").toDouble(), 7.7);
    }

    void takeoffReportsWhatItDidNotCount()
    {
        const QString t = allText(boq());
        QVERIFY2(t.contains("FROZEN"), "9 m on a frozen layer were dropped silently");
        QVERIFY2(t.contains("INBLOCK"), "lengths inside blocks were dropped silently");
    }

    void takeoffCountsNestedBlocks()
    {
        // Two UNIT on the plan and two more inside NEST
        double n = 0;
        for (const QJsonValue &v : boq().value("equipment").toArray()) if (v.toObject().value("block_name") == "UNIT") n += v.toObject().value("quantity").toDouble();
        QVERIFY2(n == 4 || told().contains("nested"), qPrintable(QString::number(n)));
    }

    void takeoffReportsOverlappingHatches()
    {
        // Two 1 x 1 m hatches overlap by half: 1.5 m2 covered, 2.0 m2 in sum
        const QJsonObject r = boq();
        QVERIFY2(allText(r.value("warnings")).contains("OVERLAP"), "0.5 m2 is counted twice without a word");
    }

    // ---------------------------------------------------------------- electrical line sizing

    QJsonObject feeder(QJsonObject extra)
    {
        extra["op"] = "analyze_mep_network"; extra["mode"] = "electrical"; extra["file_path"] = m_fix + "/panel.dxf";
        return call(extra).value("branches").toArray().at(0).toObject();
    }
    void feederUsesThePueTable()
    {
        // 4.6 kW, 230 V, cos phi 1: I = 20 A, with 10 % margin 22 A -> breaker 25 A. PUE table 1.3.4 (three-core cable in a
        // conduit): 2.5 mm2 carries 21 A, 4 mm2 carries 27 A -> 4 mm2.
        const QJsonObject b = feeder({{"power_kw", 4.6}, {"cos_phi", 1.0}, {"voltage_v", 230}, {"phases", 1}, {"max_voltage_drop_pct", 20}});
        QCOMPARE(b.value("current_a").toDouble(), 20.0);
        QCOMPARE(b.value("recommended_breaker_a").toDouble(), 25.0);
        QCOMPARE(b.value("section_mm2").toDouble(), 4.0);
    }
    void feederDoesNotClampPowerFactor()
    {
        // 1 kW, 230 V, cos phi 0.4: I = 1000 / (230 x 0.4) = 10.87 A
        const QJsonObject b = feeder({{"power_kw", 1.0}, {"cos_phi", 0.4}, {"voltage_v", 230}, {"phases", 1}});
        QCOMPARE(b.value("current_a").toDouble(), 10.87);
    }
    void feederListsItsAssumptions()
    {
        feeder({});
        const QString t = told();
        for (const char *word : {"power_kw", "cos_phi", "phases"})
            QVERIFY2(QRegularExpression(QString("assum[^\\]]*") + word).match(t).hasMatch(), word);
    }
};

QTEST_GUILESS_MAIN(TestAuditDraw)
#include "tst_AuditDraw.moc"
