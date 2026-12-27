// Independent audit of finished sheets (dwg_core through AICORE_DWG_CORE, and the project twin through the public tools).
//
// The engine writes DXF; the small group-code reader below measures it. The same sheets were measured with ezdxf and PyMuPDF
// (sheets_kit.py) and looked at as pictures while the audit was made.
// Expected values were taken from the texts of the standards before the output was looked at:
//   GOST 2.301-68 tables 1 and 2; GOST R 21.101-2026 (in force since 2026-04-01) appendix E, forms 3-6, compared with
//   GOST R 21.101-2020 appendix Zh (the same geometry); GOST 21.110-2013 form 1 and clause 4.11; GOST 2.302-68 scales.
#include "AiAgentService.h"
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

using J = QJsonObject;
using A = QJsonArray;

namespace {

struct Ent {
    QString type;
    QList<QPair<int, QString>> tags;
    QString s(int code) const { for (const auto &t : tags) if (t.first == code) return t.second; return {}; }
    double d(int code, double fallback = 0.0) const { for (const auto &t : tags) if (t.first == code) return t.second.toDouble(); return fallback; }
};

struct Dxf {
    QList<Ent> model, paper;
    QHash<QString, QList<Ent>> blocks;   // *Paper_Space* blocks hold the sheets that are not active
    QHash<QString, QString> header;
    /// Entities of all sheets in one list.
    QString attrib(const QString &tag) const { for (const Ent &e : paper) if (e.type == "ATTRIB" && e.s(2) == tag) return e.s(1); return {}; }
    QStringList attribs(const QString &tag) const { QStringList r; for (const Ent &e : paper) if (e.type == "ATTRIB" && e.s(2) == tag) r << e.s(1); return r; }
    /// Texts of a list together with the blocks inserted there (tables, symbols).
    QStringList texts(const QList<Ent> &from) const
    {
        QStringList r;
        for (const Ent &e : from) {
            if (e.type == "TEXT" || e.type == "MTEXT" || e.type == "ATTRIB") r << e.s(1);
            else if ((e.type == "INSERT" || e.type == "ACAD_TABLE") && blocks.contains(e.s(2))) r << texts(blocks.value(e.s(2)));
        }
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
    Ent cur;
    bool onSheet = false; // attributes follow their INSERT and do not repeat the space
    auto flush = [&] {
        if (cur.type.isEmpty()) return;
        if (cur.type != "ATTRIB" && cur.type != "SEQEND") onSheet = cur.d(67) == 1.0;
        if (section == "ENTITIES") (onSheet ? out.paper : out.model) << cur;
        else if (section == "BLOCKS" && cur.type == "BLOCK") block = cur.s(2);
        else if (section == "BLOCKS" && cur.type != "ENDBLK") {
            out.blocks[block] << cur;
            if (block.startsWith("*Paper_Space", Qt::CaseInsensitive)) out.paper << cur;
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

struct Seg { double x0, y0, x1, y1; };

QList<Seg> segments(const QList<Ent> &from)
{
    QList<Seg> r;
    for (const Ent &e : from) {
        if (e.type == "LINE") r << Seg{e.d(10), e.d(20), e.d(11), e.d(21)};
        if (e.type != "LWPOLYLINE") continue;
        QList<double> x, y;
        for (const auto &t : e.tags) { if (t.first == 10) x << t.second.toDouble(); if (t.first == 20) y << t.second.toDouble(); }
        const int n = int(std::min(x.size(), y.size()));
        for (int i = 0; i + ((e.d(70) == 1.0) ? 0 : 1) < n; ++i) r << Seg{x[i], y[i], x[(i + 1) % n], y[(i + 1) % n]};
    }
    return r;
}

/// True when drawn collinear segments cover [a, b] of the vertical (or horizontal) line at the position.
bool covered(const QList<Seg> &segs, bool vertical, double at, double a, double b)
{
    QList<QPair<double, double>> on;
    for (const Seg &s : segs) {
        const double p0 = vertical ? s.x0 : s.y0, p1 = vertical ? s.x1 : s.y1, q0 = vertical ? s.y0 : s.x0, q1 = vertical ? s.y1 : s.x1;
        if (std::abs(p0 - at) < 0.05 && std::abs(p1 - at) < 0.05) on << qMakePair(std::min(q0, q1), std::max(q0, q1));
    }
    std::sort(on.begin(), on.end());
    double pos = a;
    for (const auto &r : on) if (r.first <= pos + 0.05) pos = std::max(pos, r.second);
    return pos >= b - 0.05;
}

J stamp(J extra = {})
{
    J s{{"name", "S"}, {"format", "A3"}, {"form", 3}, {"code", "2026-14-AR"}, {"project_name", "P"}, {"building_name", QStringLiteral("Секция 1")},
        {"drawing_title", "T"}, {"stage", QStringLiteral("Р")}, {"sheet", "3"}, {"organization", "O"}, {"date", "06.02.26"}};
    for (auto it = extra.begin(); it != extra.end(); ++it) s[it.key()] = it.value();
    return s;
}

const char *kPlate = "cad.rect(0,0,%1,%2); cad.dim(0,0,%1,0,-%3);";

} // namespace

class TestAuditSheets : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    J m_last;

    Dxf build(J req, J *res = nullptr)
    {
        const QString out = m_dir.filePath("b.dxf");
        QFile::remove(out);
        req["op"] = "build_drawing";
        req["output_path"] = out;
        QProcess p;
        p.start(qEnvironmentVariable("AICORE_DWG_CORE"), {});
        p.write(QJsonDocument(req).toJson(QJsonDocument::Compact));
        p.closeWriteChannel();
        p.waitForFinished(60000);
        QByteArray o = p.readAllStandardOutput();
        m_last = QJsonDocument::fromJson(o.mid(qMax(qsizetype(0), o.indexOf('{')))).object();
        if (res) *res = m_last.value("result").toObject();
        return readDxf(out);
    }
    QString told() const { return QString::fromUtf8(QJsonDocument(m_last).toJson(QJsonDocument::Compact)); }
    Dxf plate(double w, double h, double off, J sheet, const J &extra = {}, J *res = nullptr)
    {
        J r{{"cad_script", QString::fromLatin1(kPlate).arg(w).arg(h).arg(off)}, {"sheet", sheet}};
        for (auto it = extra.begin(); it != extra.end(); ++it) r[it.key()] = it.value();
        return build(r, res);
    }
    static QList<Ent> block(const Dxf &d, const QString &part)
    {
        for (auto it = d.blocks.begin(); it != d.blocks.end(); ++it) if (it.key().contains(part)) return it.value();
        return {};
    }
    static double viewScale(const Dxf &d)
    {
        for (const Ent &e : d.paper) if (e.type == "VIEWPORT" && e.d(69) != 1.0 && e.d(41) > 0) return e.d(45) / e.d(41);
        return 0;
    }

private slots:
    void extraFormatsFollowTable2_data()
    {
        // GOST 2.301-68, table 2. Multiples of the exact sides of A0 are rounded there, not multiples of the rounded short side.
        QTest::addColumn<double>("w"); QTest::addColumn<double>("h");
        QTest::newRow("A4x3") << 630. << 297.; QTest::newRow("A4x4") << 841. << 297.; QTest::newRow("A4x5") << 1051. << 297.;
        QTest::newRow("A4x8") << 1682. << 297.; QTest::newRow("A3x3") << 891. << 420.; QTest::newRow("A3x4") << 1189. << 420.;
        QTest::newRow("A3x7") << 2080. << 420.; QTest::newRow("A2x3") << 1261. << 594.; QTest::newRow("A2x5") << 2102. << 594.;
        QTest::newRow("A1x3") << 1783. << 841.; QTest::newRow("A0x2") << 1682. << 1189.; QTest::newRow("A0x3") << 2523. << 1189.;
    }
    void extraFormatsFollowTable2()
    {
        QFETCH(double, w); QFETCH(double, h);
        const Dxf d = plate(1000, 600, 100, stamp({{"format", QTest::currentDataTag()}}), {{"scale", "1:10"}});
        double gotW = 0, gotH = 0;
        for (const Seg &s : segments(d.paper)) { gotW = std::max({gotW, s.x0, s.x1}); gotH = std::max({gotH, s.y0, s.y1}); }
        QCOMPARE(gotW, w); QCOMPARE(gotH, h);
    }

    void multipleOutsideTable2IsReported()
    {
        // Table 2 has no A4x2 (it is A3) and no A3x8.
        J r;
        plate(1000, 600, 100, stamp({{"format", "A3x8"}}), {{"scale", "1:10"}}, &r);
        QVERIFY2(told().contains("A3x8", Qt::CaseInsensitive) && !r["builder_warnings"].toArray().isEmpty(), "A3x8 is not a format of GOST 2.301");
    }

    void titleBlockGrid_data()
    {
        // Appendix E: columns 10+10+10+10+15+10 | 120; names in the lower part 20+20+15+10; heights of the right part per form.
        QTest::addColumn<int>("form"); QTest::addColumn<double>("height"); QTest::addColumn<QList<Seg>>("lines");
        QTest::newRow("form 3") << 3 << 55. << QList<Seg>{{20, 0, 20, 55}, {40, 0, 40, 55}, {55, 0, 55, 55}, {65, 0, 65, 55}, {10, 30, 10, 55}, {30, 30, 30, 55},
            {135, 0, 135, 30}, {150, 15, 150, 30}, {165, 15, 165, 30}, {65, 45, 185, 45}, {65, 30, 185, 30}, {135, 25, 185, 25}, {65, 15, 185, 15}};
        QTest::newRow("form 4") << 4 << 55. << QList<Seg>{{20, 0, 20, 55}, {40, 0, 40, 55}, {55, 0, 55, 55}, {65, 0, 65, 55}, {10, 30, 10, 55}, {30, 30, 30, 55},
            {135, 0, 135, 40}, {150, 20, 150, 40}, {165, 20, 165, 40}, {155, 15, 155, 20}, {65, 40, 185, 40}, {135, 35, 185, 35}, {135, 20, 185, 20}, {65, 15, 185, 15}};
        QTest::newRow("form 5") << 5 << 40. << QList<Seg>{{20, 0, 20, 40}, {40, 0, 40, 40}, {55, 0, 55, 40}, {65, 0, 65, 40}, {10, 20, 10, 40}, {30, 20, 30, 40},
            {135, 0, 135, 25}, {150, 15, 150, 25}, {165, 15, 165, 25}, {65, 25, 185, 25}, {135, 20, 185, 20}, {135, 15, 185, 15}};
        QTest::newRow("form 6") << 6 << 15. << QList<Seg>{{10, 0, 10, 15}, {20, 0, 20, 15}, {30, 0, 30, 15}, {40, 0, 40, 15}, {55, 0, 55, 15}, {65, 0, 65, 15}, {175, 0, 175, 15}, {175, 8, 185, 8}};
    }
    void titleBlockGrid()
    {
        QFETCH(int, form); QFETCH(double, height); QFETCH(QList<Seg>, lines);
        const Dxf d = plate(1000, 600, 100, stamp({{"form", form}}), {{"scale", "1:10"}});
        const QList<Seg> own = segments(block(d, QStringLiteral("Штамп")));
        QVERIFY(!own.isEmpty());
        double top = 0;
        for (const Seg &s : own) top = std::max({top, s.y0, s.y1});
        QCOMPARE(top, height);
        QStringList missing;
        for (const Seg &s : lines) {
            const bool v = s.x0 == s.x1;
            if (!covered(own, v, v ? s.x0 : s.y0, v ? s.y0 : s.x0, v ? s.y1 : s.x1)) missing << QString("%1%2").arg(v ? "x=" : "y=").arg(v ? s.x0 : s.y0);
        }
        // No column of 15 mm for the kind of work: it belongs to no edition of the standard.
        if (covered(own, true, 15, 0, 5)) missing << "extra x=15";
        QVERIFY2(missing.isEmpty(), qPrintable(missing.join(", ")));
    }

    void additionalColumns()
    {
        // Appendix E: 25 + 35 + 25 mm high, 5 + 7 mm wide; "agreed" is a separate table of three 5 mm columns, 65 mm high above them.
        const QList<Seg> s = segments(plate(1000, 600, 100, stamp(), {{"scale", "1:10"}}).paper);
        QVERIFY(covered(s, true, 8, 5, 90)); QVERIFY(covered(s, true, 13, 5, 90));
        for (double y : {30., 65., 90.}) QVERIFY2(covered(s, false, y, 8, 20), qPrintable(QString::number(y)));
        QVERIFY2(!covered(s, true, 8, 90, 120), "the 12 mm strip goes on above 85 mm");
        for (double x : {5., 10., 15.}) QVERIFY2(covered(s, true, x, 90, 155), qPrintable(QString::number(x)));
        for (double y : {110., 130., 145., 155.}) QVERIFY2(covered(s, false, y, 10, 20), qPrintable(QString::number(y)));
    }

    void productDrawingShowsMassMaterialAndScale()
    {
        // Form 4: columns 24 (mass), 25 (scale), 23 (material), 5 (name of the product).
        const Dxf d = plate(1000, 600, 100, stamp({{"form", 4}, {"mass", "850"}, {"material", QStringLiteral("Бетон B25")}}), {{"scale", "1:10"}});
        QCOMPARE(d.attrib(QStringLiteral("МАССА")), QString("850"));
        QCOMPARE(d.attrib(QStringLiteral("МАСШТАБ")), QString("1:10"));
        QCOMPARE(d.attrib(QStringLiteral("МАТЕРИАЛ")), QStringLiteral("Бетон B25"));
        QCOMPARE(d.attrib(QStringLiteral("НАИМ")), QString("T"));
    }

    void columnsThatTheFormLacksAreReported()
    {
        // Form 3 has no place for the mass: the value must not vanish without a word.
        plate(1000, 600, 100, stamp({{"mass", "850"}, {"form", 3}}), {{"scale", "1:10"}});
        QVERIFY2(told().contains("850"), "mass given for form 3 is lost silently");
    }

    void fractionalScale_data()
    {
        // GOST 2.302-68 has 1:2,5 and 2,5:1.
        QTest::addColumn<QString>("scale"); QTest::addColumn<double>("ratio");
        QTest::newRow("1:2.5") << "1:2.5" << 2.5; QTest::newRow("2.5:1") << "2.5:1" << 0.4; QTest::newRow("1:50") << "1:50" << 50.; QTest::newRow("5:1") << "5:1" << 0.2;
    }
    void fractionalScale()
    {
        QFETCH(QString, scale); QFETCH(double, ratio);
        const Dxf d = plate(100 * ratio, 60 * ratio, 12 * ratio, stamp({{"form", 1}}), {{"scale", scale}});
        QCOMPARE(d.attrib(QStringLiteral("МАСШТАБ")).replace(',', '.'), scale);
        QVERIFY(std::abs(viewScale(d) / ratio - 1) < 1e-6);
    }

    void chosenScaleIsOfTheStandardRow()
    {
        // GOST 2.302-68: ... 1:100, 1:200, 1:400, 1:500 ... No 1:250. A 20 mm part is enlarged, not drawn as a dot.
        const QList<double> row{1, 2, 2.5, 4, 5, 10, 15, 20, 25, 40, 50, 75, 100, 200, 400, 500, 800, 1000, 2000, 5000, 10000, 20000, 25000, 50000,
                                1 / 2., 1 / 2.5, 1 / 4., 1 / 5., 1 / 10., 1 / 20., 1 / 40., 1 / 50., 1 / 100.};
        for (double w : {20., 80., 700., 6000., 40000., 75000., 300000., 700000., 2.4e6}) {
            const double s = viewScale(plate(w, w * 0.6, w / 10, stamp({{"format", "A3"}})));
            bool ok = false;
            for (double r : row) ok = ok || std::abs(s / r - 1) < 1e-6;
            QVERIFY2(ok, qPrintable(QString("width %1: 1:%2").arg(w).arg(s)));
            QVERIFY2(w * 1.0 / s > 60, qPrintable(QString("width %1 takes %2 mm of the sheet").arg(w).arg(w / s)));
        }
    }

    void axesAreDashDotOnPaper()
    {
        // GOST 2.303-68: axes are thin dash-dot lines, strokes 5-30 mm. PSLTSCALE 1 keeps the pattern times the entity scale on paper.
        const Dxf d = build({{"scale", "1:100"}, {"spds_grid", J{{"origin", A{0, 0}}, {"x_spacings", A{6000, 6000}}, {"y_spacings", A{5000}}}}, {"sheet", stamp()}});
        const bool perPaper = d.header.value("$PSLTSCALE").toInt() == 1;
        const double view = viewScale(d);
        int n = 0;
        for (const Ent &e : d.model) {
            if (e.type != "LINE" || !e.s(8).contains(QStringLiteral("Оси"))) continue;
            ++n;
            const double stroke = 14.0 * e.d(48, 1.0) * d.header.value("$LTSCALE").toDouble() / (perPaper ? 1.0 : view); // CENTER starts with 14
            QVERIFY2(stroke >= 5 && stroke <= 30, qPrintable(QString("stroke %1 mm on paper").arg(stroke)));
        }
        QVERIFY(n >= 5);
    }

    void dockedTableIsOnTheSheet()
    {
        const Dxf d = build({{"scale", "1:100"}, {"spds_grid", J{{"origin", A{0, 0}}, {"x_spacings", A{6000, 6000}}, {"y_spacings", A{5000}}}},
                             {"tables", A{J{{"title", "SPEC"}, {"dock", "above_stamp"}, {"headers", A{"A", "B"}}, {"rows", A{QJsonValue(A{"1", "ROW1"})}}}}}, {"sheet", stamp()}});
        QVERIFY2(!d.texts(d.model).contains("ROW1"), "the table lies on the plan in the model");
        QVERIFY(d.texts(d.paper).contains("ROW1"));
    }

    /// Models send rows in several shapes. Every value is on the sheet or is named in the answer.
    void tableRowsAreDrawnOrNamed_data()
    {
        QTest::addColumn<QJsonArray>("rows");
        QTest::addColumn<QString>("drawn");
        QTest::addColumn<QString>("said");
        QTest::newRow("rows") << A{QJsonValue(A{"1", "ROW1"}), QJsonValue(A{"2", "ROW2"})} << "ROW1 ROW2" << "";
        QTest::newRow("one row without brackets") << A{"1", "ROW1"} << "ROW1" << "";
        QTest::newRow("named values") << A{J{{"a", 1}, {"b", "ROW1"}}} << "ROW1" << "";
        QTest::newRow("unknown column") << A{J{{"A", 1}, {"mass", "ROW1"}}} << "" << "mass";
        QTest::newRow("all rows in one list") << A{"1", "ROW1", "2", "ROW2"} << "" << QStringLiteral("не выведены");
        QTest::newRow("a stray value") << A{QJsonValue(A{"1", "ROW1"}), "ROW2"} << "ROW1" << QStringLiteral("не выведено строк: 1");
    }
    void tableRowsAreDrawnOrNamed()
    {
        QFETCH(QJsonArray, rows);
        QFETCH(QString, drawn);
        QFETCH(QString, said);
        const Dxf d = build({{"scale", "1:100"}, {"spds_grid", J{{"origin", A{0, 0}}, {"x_spacings", A{6000, 6000}}, {"y_spacings", A{5000}}}},
                             {"tables", A{J{{"title", "SPEC"}, {"dock", "above_stamp"}, {"headers", A{"A", "B"}}, {"rows", rows}}}}, {"sheet", stamp()}});
        const QStringList paper = d.texts(d.paper);
        QVERIFY(paper.contains("SPEC"));
        for (const QString &w : drawn.split(' ', Qt::SkipEmptyParts)) QVERIFY2(paper.contains(w), qPrintable(w));
        if (said.isEmpty()) QVERIFY2(!told().contains("SPEC"), qPrintable(told()));
        else QVERIFY2(told().contains(said), qPrintable(told()));
    }

    void emptyTitleBlockStaysEmptyAndIsNamed()
    {
        // GOST R 21.101, columns 11-13: the date is the day of signing. Nobody signed: the column is empty and the answer says so.
        const Dxf d = plate(1000, 600, 100, J{{"name", "S"}, {"format", "A3"}, {"form", 3}}, {{"scale", "1:10"}});
        for (const char *t : {"ДАТА", "РАЗРАБ", "ГИП", "СТАДИЯ", "ЛИСТОВ", "ОРГАНИЗАЦИЯ", "ШИФР", "НАИМ"})
            QVERIFY2(d.attrib(QString::fromUtf8(t)).isEmpty(), t);
        const QString said = told();
        for (const char *w : {"шифр", "стади", "организац"}) QVERIFY2(said.contains(QString::fromUtf8(w), Qt::CaseInsensitive), w);
    }

    void elementIsNotNamedAfterTheBuilding()
    {
        const Dxf d = build({{"scale", "1:25"}, {"gost_sheet", stamp({{"drawing_title", QStringLiteral("Балка Бм-1")}})},
            {"reinforcement", J{{"mode", "beam"}, {"width_mm", 300}, {"height_mm", 600}, {"length_mm", 6000}, {"top_bars", J{{"count", 2}, {"diameter", 16}}},
                                {"bottom_bars", J{{"count", 4}, {"diameter", 20}}}, {"stirrups", J{{"diameter", 8}, {"step_mm", 200}}}}}});
        QString all = (d.texts(d.model) + d.texts(d.paper)).join('\n');
        QCOMPARE(int(all.count(QStringLiteral("Секция 1"))), 1); // column 3 of the title block only
    }

    void letterOfTheProductIsNotTheStage()
    {
        // GOST 2.104-2006 column 4: the letter by GOST 2.103. The stage of a construction project is another thing.
        QCOMPARE(plate(100, 60, 12, stamp({{"form", 1}}), {{"scale", "1:1"}}).attrib(QStringLiteral("СТАДИЯ")), QString());
        QCOMPARE(plate(100, 60, 12, stamp({{"form", 1}, {"litera", QStringLiteral("О1")}}), {{"scale", "1:1"}}).attrib(QStringLiteral("СТАДИЯ")), QStringLiteral("О1"));
    }

    void cabinetSpecificationHasNoInventedMarks()
    {
        const Dxf d = build({{"scale", "1:10"}, {"sheet", stamp()}, {"equipment_view", J{{"name", "QX-7"}, {"width", 600}, {"depth", 250}, {"height", 1000}, {"build_spec_table", true},
            {"compartments", A{J{{"label", "In"}, {"type", "breaker"}, {"qty", 1}}}}}}});
        const QString all = d.texts(d.paper).join('\n');
        QVERIFY(all.contains("QX-7"));
        QVERIFY2(!all.contains(QStringLiteral("ШР-600")), "a type mark that nobody gave");
        QVERIFY2(!all.contains("breaker"), "internal word in the column of marks");
    }

    void axisLettersAfterTheAlphabet()
    {
        // GOST R 21.101 clause 5.3.2: 21 letters without Ё З Й О Х Ц Ч Щ Ъ Ы Ь, then АА, ББ, ВВ.
        A gaps; for (int i = 0; i < 24; ++i) gaps << 3000;
        const Dxf d = build({{"scale", "1:200"}, {"spds_grid", J{{"origin", A{0, 0}}, {"x_spacings", A{6000}}, {"y_spacings", gaps}}}, {"sheet", stamp({{"format", "A1"}})}});
        const QStringList t = d.texts(d.model);
        for (const char *l : {"Я", "АА", "ББ", "ВВ"}) QVERIFY2(t.contains(QString::fromUtf8(l)), l);
        QVERIFY(!t.contains(QStringLiteral("АБ")));
    }

    void longRoomNameStaysInTheRoom()
    {
        // 45 letters of 2.5 mm are about 80 mm, the room is 59 mm wide at 1:100.
        const Dxf d = build({{"scale", "1:100"}, {"sheet", stamp()}, {"plan_elements", J{{"walls", A{J{{"from", A{0, 0}}, {"to", A{6000, 0}}, {"thickness", 120}}}},
            {"rooms", A{J{{"num", "1"}, {"name", QStringLiteral("Помещение хранения и обработки архивных документов")}, {"rect", A{0, 0, 5900, 4000}}}}}, {"build_explication", false}}}});
        int longest = 0;
        for (const QString &s : d.texts(d.model)) for (const QString &l : s.split(QRegularExpression("\\\\P|\\^J"))) longest = std::max(longest, int(l.size()));
        QVERIFY2(longest > 5 && longest <= 36, qPrintable(QString::number(longest)));
    }

    void specificationOfEquipment()
    {
        // GOST 21.110-2013: columns 20 130 60 35 45 20 20 25 40, header 32 mm, rows of 8 mm or more;
        // clause 4.11: without a title page the first sheet has form 3, the next ones form 6.
        A rows; for (int i = 1; i <= 90; ++i) rows << A{QString::number(i), QString("ITEM%1").arg(i), "M", "C", "S", QStringLiteral("шт."), "1", "0,3", ""};
        const A head{QStringLiteral("Поз."), QStringLiteral("Наименование и техническая характеристика"), QStringLiteral("Тип, марка, обозначение документа, опросного листа"),
                     QStringLiteral("Код продукции"), QStringLiteral("Поставщик"), QStringLiteral("Ед. измерения"), QStringLiteral("Количество"), QStringLiteral("Масса 1 ед., кг"), QStringLiteral("Примечание")};
        J s = stamp({{"drawing_title", QStringLiteral("Спецификация оборудования")}}); s.remove("form");
        const Dxf d = build({{"sheet", s}, {"tables", A{J{{"title", ""}, {"headers", head}, {"rows", rows}, {"preset", "gost_21_110"}, {"paginate", true}}}}});
        const QString all = d.texts(d.paper).join('\n') + '\n';
        for (int i = 1; i <= 90; ++i) QCOMPARE(int(all.count(QString("ITEM%1\n").arg(i))), 1);
        QStringList forms;
        for (const Ent &e : d.paper) if (e.type == "INSERT" && e.s(2).contains(QStringLiteral("Штамп"))) forms << e.s(2).right(1);
        QVERIFY(forms.size() >= 3);
        QCOMPARE(int(forms.count("3")), 1); QCOMPARE(int(forms.count("6")), int(forms.size()) - 1);
        QCOMPARE(d.attribs(QStringLiteral("ЛИСТОВ")), QStringList{QString::number(forms.size())});
        QCOMPARE(int(all.count(QStringLiteral("Поставщик\n"))), int(forms.size()));
        QVERIFY2(!all.contains(QRegularExpression(QStringLiteral("измерени\\\\Pя|Количеств\\\\Pо"))), "a word broken without a hyphen");
        for (auto it = d.blocks.begin(); it != d.blocks.end(); ++it) {
            if (!it.key().startsWith("*T_AIDWG")) continue;
            const QList<Seg> t = segments(it.value());
            double x = 0;
            for (double w : {20., 130., 60., 35., 45., 20., 20., 25.}) { x += w; QVERIFY2(covered(t, true, x, -40, 0), qPrintable(QString::number(x))); }
            QVERIFY(covered(t, false, -32, 0, 395));
        }
    }

    void requestedFormOfTheFirstSheetIsKept()
    {
        const Dxf d = build({{"sheet", stamp({{"form", 5}})}, {"tables", A{J{{"title", "T"}, {"headers", A{"A", "B"}}, {"rows", A{QJsonValue(A{"1", "2"})}}, {"paginate", true}}}}});
        QVERIFY(!block(d, QStringLiteral("Штамп_ГОСТ_Форма_5")).isEmpty());
    }

    void lettersOfAnotherScaleAreReported()
    {
        // 2.5 mm letters made for 1:100 are 12.5 mm high in a view of 1:20.
        const auto view = [this](const char *scale) {
            build({{"scale", "1:100"}, {"cad_script", "cad.rect(0,0,3000,2000); cad.text(500,500,'N',250);"},
                {"sheet", stamp({{"viewports", A{J{{"title", "V"}, {"model_bbox", A{0, 0, 3000, 2000}}, {"scale", scale}}}}})}});
            return told().contains(QStringLiteral("12,5"));
        };
        QVERIFY(view("1:20"));
        QVERIFY(!view("1:100"));
    }

    void outputFormatIsNotAPaperFormat()
    {
        J r;
        build({{"scale", "1:100"}, {"format", "dxf"}, {"auto_sheet", true}, {"spds_grid", J{{"origin", A{0, 0}}, {"x_spacings", A{6000}}, {"y_spacings", A{5000}}}}}, &r);
        QVERIFY2(!told().contains(QStringLiteral("Формат листа «dxf»")), "the file type is read as a paper size");
    }

    void wellNumbersAreNotCrossedByColumnLines()
    {
        A st; for (int i = 0; i < 4; ++i) st << J{{"well", QString("K%1").arg(i + 1)}, {"chainage_m", i * 30.0}, {"ground_elev", 150.0}, {"pipe_elev", 148.0 - i * 0.2}, {"soil", "s"}};
        const Dxf d = build({{"sheet", stamp({{"format", "A2"}})}, {"profile", J{{"network_name", "K"}, {"pipe_diameter_mm", 200}, {"h_scale", 500}, {"v_scale", 100}, {"stations", st}}}});
        const QList<Seg> segs = segments(d.model);
        int seen = 0;
        for (const Ent &e : d.model) {
            if ((e.type != "TEXT" && e.type != "MTEXT") || !QRegularExpression("^K[1-4]$").match(e.s(1)).hasMatch()) continue;
            ++seen;
            const double x = e.d(e.type == "TEXT" && e.d(72) != 0 ? 11 : 10), y = e.d(e.type == "TEXT" && e.d(72) != 0 ? 21 : 20), h = e.d(40);
            if (e.d(72) != 1 && e.d(72) != 4 && e.d(71) != 5) continue; // only centred texts straddle their point
            for (const Seg &s : segs) QVERIFY2(!(std::abs(s.x0 - x) < h && std::abs(s.x1 - x) < h && std::min(s.y0, s.y1) < y - h * 0.3 && std::max(s.y0, s.y1) > y + h * 0.3), qPrintable(e.s(1)));
        }
        QVERIFY(seen >= 4);
    }

    void levelMarksDoNotLieOnEachOther()
    {
        // Marks of 2.5 mm letters: levels closer than 8 mm on paper need another column.
        const Dxf d = build({{"scale", "1:100"}, {"sheet", stamp({{"format", "A2"}})}, {"detail_assembly", J{{"kind", "facade"}, {"floors", A{0, 3300, 6600}}, {"width_mm", 24000}, {"title", "F"}}}});
        QList<QPair<double, double>> at;
        for (const Ent &e : d.model) if (e.type == "INSERT" && e.s(2).contains("LEVEL")) at << qMakePair(e.d(10), e.d(20));
        QVERIFY(at.size() >= 5);
        for (int i = 0; i < at.size(); ++i) for (int k = 0; k < i; ++k)
            QVERIFY2(std::abs(at[i].second - at[k].second) >= 800 || std::abs(at[i].first - at[k].first) >= 1000, qPrintable(QString("%1 and %2").arg(at[i].second).arg(at[k].second)));
    }

    void roomNameIsNotCutInsideAWord()
    {
        // The room is 3.2 m wide, the longest word at 1:100 is about 17 mm: the name fits in two whole lines.
        const QByteArray twin = R"({"schema_version":1,"domain":"aec_building_v1","project":{"code":"T-1","name":"N","stage":"Р","units":"mm","standards_profile":"RU_GOST"},
"datums":{"x":[{"id":"1","coord_mm":0},{"id":"2","coord_mm":6000},{"id":"3","coord_mm":9500}],"y":[{"id":"А","coord_mm":0},{"id":"Б","coord_mm":7800}],
"z":[{"id":"L1","name":"1 этаж","coord_mm":0,"meta":{"slab_thickness_mm":220,"clear_height_mm":2980}}]},
"domain_data":{"wall_types":[{"id":"E","thickness_mm":380},{"id":"I","thickness_mm":250}],"walls":[
{"id":"S","level":"L1","type":"E","from":{"axis_x":"1","axis_y":"А"},"to":{"axis_x":"3","axis_y":"А"}},{"id":"N","level":"L1","type":"E","from":{"axis_x":"1","axis_y":"Б"},"to":{"axis_x":"3","axis_y":"Б"}},
{"id":"W","level":"L1","type":"E","from":{"axis_x":"1","axis_y":"А"},"to":{"axis_x":"1","axis_y":"Б"}},{"id":"O","level":"L1","type":"E","from":{"axis_x":"3","axis_y":"А"},"to":{"axis_x":"3","axis_y":"Б"}},
{"id":"M","level":"L1","type":"I","from":{"axis_x":"2","axis_y":"А"},"to":{"axis_x":"2","axis_y":"Б"}}],
"openings":[{"id":"O2","mark":"Д-1","kind":"door","host_wall_id":"M","offset_mm":1200,"width_mm":910,"height_mm":2100,"sill_mm":0,"swing":"inward"}],
"rooms":[{"id":"R1","number":"101","name":"Гостиная","level":"L1","bounds_mm":[190,190,5875,7610],"area_m2":42.18},{"id":"R2","number":"102","name":"Спальня и гардеробная","level":"L1","bounds_mm":[6125,190,9310,7610],"area_m2":23.63}]}})";
        QFile f(m_dir.filePath("project_twin.json"));
        QVERIFY(f.open(QIODevice::WriteOnly)); f.write(twin); f.close();
        const QString out = m_dir.filePath("room.dxf");
        AiAgentService service;
        const J r = service.executeToolTrusted("build_dwg_from_twin", {{"file_path", f.fileName()}, {"output_path", out}, {"level", "L1"}, {"also_render_preview", false}});
        QVERIFY2(r["ok"].toBool(), QJsonDocument(r).toJson().constData());
        const Dxf d = readDxf(out);
        QStringList lines;
        for (const Ent &e : d.model) if (e.type == "ATTRIB" || e.type == "MTEXT" || e.type == "TEXT") lines << e.s(1).split(QRegularExpression("\\\\P|\\^J"));
        QVERIFY2(!lines.filter(QRegularExpression(QStringLiteral("(^|\\s)гардеробная$"))).isEmpty(), qPrintable(lines.join(" / ")));
    }

    void twinPackageTitleBlocks()
    {
        // GOST R 21.101: marks of the sets are Cyrillic; column 8 is filled on the first sheet only, and these sheets follow the register.
        auto at = [](const char *x, const char *y) { return J{{"axis_x", x}, {"axis_y", QString::fromUtf8(y)}}; };
        A walls, z;
        for (const char *l : {"L1", "L2"}) {
            const QString L = l;
            walls << J{{"id", L + "S"}, {"level", L}, {"type", "E"}, {"from", at("1", "А")}, {"to", at("2", "А")}} << J{{"id", L + "N"}, {"level", L}, {"type", "E"}, {"from", at("1", "Б")}, {"to", at("2", "Б")}}
                  << J{{"id", L + "W"}, {"level", L}, {"type", "E"}, {"from", at("1", "А")}, {"to", at("1", "Б")}} << J{{"id", L + "O"}, {"level", L}, {"type", "E"}, {"from", at("2", "А")}, {"to", at("2", "Б")}};
            z << J{{"id", L}, {"name", L}, {"coord_mm", L == "L1" ? 0 : 3000}, {"meta", J{{"slab_thickness_mm", 200}, {"clear_height_mm", 2800}}}};
        }
        const J twin{{"schema_version", 1}, {"domain", "aec_building_v1"}, {"project", J{{"code", "T-1"}, {"name", "N"}, {"stage", QStringLiteral("Р")}, {"units", "mm"}, {"standards_profile", "RU_GOST"}}},
            {"datums", J{{"x", A{J{{"id", "1"}, {"coord_mm", 0}}, J{{"id", "2"}, {"coord_mm", 6000}}}}, {"y", A{J{{"id", QStringLiteral("А")}, {"coord_mm", 0}}, J{{"id", QStringLiteral("Б")}, {"coord_mm", 5000}}}}, {"z", z}}},
            {"domain_data", J{{"wall_types", A{J{{"id", "E"}, {"thickness_mm", 380}}}}, {"walls", walls}, {"openings", A{}}, {"rooms", A{}}}}};
        QFile f(m_dir.filePath("project_twin.json"));
        QVERIFY(f.open(QIODevice::WriteOnly)); f.write(QJsonDocument(twin).toJson()); f.close();
        AiAgentService service;
        const J r = service.executeToolTrusted("build_project_package_from_twin", {{"twin_path", f.fileName()}, {"output_dir", m_dir.filePath("pkg")}, {"disciplines", A{"AR", "EOM"}},
                                                                                   {"include_ifc", false}, {"include_pdf_album", false}});
        QVERIFY2(r["ok"].toBool(), QJsonDocument(r).toJson().constData());
        QStringList codes, totals;
        QDir dir(m_dir.filePath("pkg"));
        for (const QString &n : dir.entryList({"*.dwg"})) {
            QProcess p;
            p.start(qEnvironmentVariable("AICORE_DWG_CORE"), {});
            p.write(QJsonDocument(J{{"op", "inspect"}, {"file_path", dir.filePath(n)}, {"mode", "full"}}).toJson(QJsonDocument::Compact));
            p.closeWriteChannel(); p.waitForFinished(60000);
            const A found = QJsonDocument::fromJson(p.readAllStandardOutput()).object()["result"].toObject()["attributed_blocks"].toArray();
            for (const QJsonValue &v : found) {
                const J t = v.toObject()["attributes"].toObject();
                if (!t.contains(QStringLiteral("ШИФР"))) continue;
                codes << t[QStringLiteral("ШИФР")].toString();
                totals << t[QStringLiteral("ЛИСТОВ")].toString();
            }
        }
        codes.removeDuplicates(); totals.removeAll(QString());
        QVERIFY2(codes.contains(QStringLiteral("T-1-АР")) && codes.contains(QStringLiteral("T-1-ЭОМ")), qPrintable(codes.join(' ')));
        QVERIFY2(totals.isEmpty(), qPrintable(totals.join(' ')));
    }
};

QTEST_GUILESS_MAIN(TestAuditSheets)
#include "tst_AuditSheets.moc"
