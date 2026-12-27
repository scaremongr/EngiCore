// Independent audit of document reconciliation, the remark register, normative references and the change register.
//
// Input files in tests/fixtures/recon are written by python-docx, openpyxl, PyMuPDF, ifcopenshell and ezdxf
// (make_recon_fixtures.py), not by EngiCore. The planted differences are listed in that script, so every expected value
// below follows from the input by hand.
#include "AiAgentService.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using J = QJsonObject;
using A = QJsonArray;

namespace {

QString fx(const QString &name) { return QFileInfo(QString::fromUtf8(__FILE__)).absolutePath() + "/../../fixtures/recon/" + name; }

J call(const QString &tool, const J &args)
{
    static AiAgentService s;
    return s.executeToolTrusted(tool, args);
}

QString text(const QJsonValue &v)
{
    return v.isArray() ? QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact))
                       : QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
}

J audit(const QStringList &files, J extra = {})
{
    A list;
    for (const QString &f : files) list << (f.contains('/') ? f : fx(f));
    extra["files"] = list;
    extra["check_dwg_clashes"] = false;
    const J r = call("audit_project_consistency", extra);
    return r["ok"].toBool() ? r["result"].toObject() : J{{"status", "FAILED " + r["error"].toString()}};
}

/// Findings that name `item`, or all of the given severity when it is empty.
QStringList findings(const J &res, const QString &item, const QString &severity = {})
{
    QStringList out;
    for (const QJsonValue &v : res["findings"].toArray()) {
        const J f = v.toObject();
        const QString t = f["document"].toString() + " | " + f["problem"].toString();
        if ((item.isEmpty() || t.contains(item)) && (severity.isEmpty() || f["severity"].toString() == severity)) out << t;
    }
    return out;
}

QByteArray hashOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256) : QByteArray();
}

J norms(const QString &t) { return call("audit_normative_references", J{{"text", t}})["result"].toObject(); }

QString normStatus(const J &res, const QString &cipher)
{
    for (const QJsonValue &v : res["all_references"].toArray()) if (v.toObject()["cipher"].toString() == cipher) return v.toObject()["status"].toString();
    return QStringLiteral("NOT FOUND");
}

J link(const A &records) { return call("link_cross_source_revisions", J{{"records", records}}); }
J record(const QString &kind, const QJsonValue &qty, const QString &unit, const QString &key = "К-1")
{
    return {{"source_kind", kind}, {"source_id", kind}, {"revision_id", "1"}, {"instance_key", kind + key}, {"canonical_key", key}, {"quantity", qty}, {"unit", unit}};
}

J changes(const QStringList &prev, const QStringList &cur, J extra = {})
{
    A p, c;
    for (const QString &f : prev) p << J{{"file_path", f.contains('/') ? f : fx(f)}, {"logical_id", "spec"}};
    for (const QString &f : cur) c << J{{"file_path", f.contains('/') ? f : fx(f)}, {"logical_id", "spec"}};
    extra["previous_entries"] = p;
    extra["current_entries"] = c;
    extra["check_norms"] = false;
    return call("build_revision_change_register", extra);
}

QStringList changedItems(const J &res)
{
    QStringList out;
    for (const QJsonValue &v : res["result"].toObject()["period_changes"].toArray())
        if (v.toObject()["change_kind"].toString() != "unchanged") out << v.toObject()["item_label"].toString();
    return out;
}

J remarks(const QString &file, J extra = {})
{
    extra["file_path"] = fx(file);
    return call("parse_expertise_remarks", extra);
}

QStringList numbers(const J &res)
{
    QStringList out;
    for (const QJsonValue &v : res["result"].toObject()["remarks"].toArray()) out << v.toObject()["remark_num"].toString();
    return out;
}

} // namespace

class tst_AuditRecon : public QObject
{
    Q_OBJECT
private slots:
    // --- quantities between documents ---
    void findsQuantityContradiction_data()
    {
        QTest::addColumn<QStringList>("files");
        QTest::addColumn<QString>("item");
        QTest::addColumn<QString>("a");
        QTest::addColumn<QString>("b");
        QTest::newRow("Word 12, Excel 10") << QStringList{"valve12.docx", "valve10.xlsx"} << "КЛОП-1" << "12" << "10";
        QTest::newRow("Excel 11, Excel 10") << QStringList{"valve11.xlsx", "valve10.xlsx"} << "КЛОП-1" << "11" << "10";
        QTest::newRow("DXF 10, Word 12") << QStringList{"valve10.dxf", "valve12.docx"} << "КЛОП-1" << "10" << "12";
        QTest::newRow("DXF 10, Excel 10, Word 12") << QStringList{"valve10.dxf", "valve10.xlsx", "valve12.docx"} << "КЛОП-1" << "10" << "12";
        QTest::newRow("DXF 10, Excel 11") << QStringList{"valve10.dxf", "valve11.xlsx"} << "КЛОП-1" << "10" << "11";
        QTest::newRow("PDF 10, Word 12") << QStringList{"no_code.pdf", "valve12.docx"} << "КЛОП-1" << "10" << "12";
        // Two pipes share ГОСТ 3262-75 in the mark column; 100 m and 50 m are swapped between them.
        QTest::newRow("PDF and Excel, one standard for two pipes") << QStringList{"gost_swapped.pdf", "gost.xlsx"} << "Ду15" << "50" << "100";
        // 12 mm in the specification, 12 m on the drawing
        QTest::newRow("DXF 12 m, Excel 12 mm") << QStringList{"pipe_mm.dxf", "pipe12mm.xlsx"} << "Т1" << "12000" << "12";
        QTest::newRow("DXF 10 pieces, Excel 10 packs") << QStringList{"valve10.dxf", "valve_pack.xlsx"} << "КЛОП-1" << "уп" << "";
        QTest::newRow("K1.1 is not K11") << QStringList{"marks.dxf", "marks.xlsx"} << "К1.1" << "" << "";
        QTest::newRow("K11 is not K1.1") << QStringList{"marks.dxf", "marks.xlsx"} << "К11" << "" << "";
        QTest::newRow("1 is not 10") << QStringList{"valve10.dxf", "valve_mark10.xlsx"} << "КЛОП-10" << "отсутствует" << "";
    }
    void findsQuantityContradiction()
    {
        QFETCH(QStringList, files);
        QFETCH(QString, item);
        QFETCH(QString, a);
        QFETCH(QString, b);
        const J r = audit(files);
        bool found = false;
        for (const QString &f : findings(r, item)) found = found || (f.contains(a) && f.contains(b));
        QVERIFY2(found, qPrintable(r["status"].toString() + " " + findings(r, {}).join("\n")));
        QVERIFY(r["status"].toString() != "ok");
    }

    void equalValuesRaiseNoAlarm_data()
    {
        QTest::addColumn<QStringList>("files");
        QTest::newRow("DXF, Excel") << QStringList{"valve10.dxf", "valve10.xlsx"};
        QTest::newRow("Word 1 250,5 and Excel 1250.5") << QStringList{"valve1250.docx", "pipe1250.xlsx"};
        // 1,25 t = 1250 kg; 2 x 100 m = 200 m; x, х and ×; Ø and ⌀; ё and е; decimal comma; Cyrillic and Latin letters
        QTest::newRow("PDF and Excel, spelling and units") << QStringList{"spelling.pdf", "spelling.xlsx"};
        // The same 12 m line in drawings of different units ($INSUNITS 4, 5, 6)
        QTest::newRow("DXF in mm, 12 m") << QStringList{"pipe_mm.dxf", "pipe12m.xlsx"};
        QTest::newRow("DXF in cm, 12 m") << QStringList{"pipe_cm.dxf", "pipe12m.xlsx"};
        QTest::newRow("DXF in m, 12 m") << QStringList{"pipe_m.dxf", "pipe12m.xlsx"};
        QTest::newRow("DXF in mm, 0.012 km") << QStringList{"pipe_mm.dxf", "pipe12km.xlsx"};
        // The same specification in two files or on two sheets: 20 is not a fact
        QTest::newRow("DXF, two equal books") << QStringList{"valve10.dxf", "valve10.xlsx", "valve10b.xlsx"};
        QTest::newRow("DXF, two equal sheets") << QStringList{"valve10.dxf", "valve_sheets.xlsx"};
    }
    void equalValuesRaiseNoAlarm()
    {
        QFETCH(QStringList, files);
        const J r = audit(files);
        QVERIFY2(findings(r, {}, "critical").isEmpty(), qPrintable(findings(r, {}).join("\n")));
        for (const char *word : {"отсутств", "Только в", "не найден в спец"})
            QVERIFY2(findings(r, QString::fromUtf8(word)).isEmpty(), qPrintable(findings(r, {}).join("\n")));
    }

    void repeatedSpecificationIsNamed()
    {
        // 10 on the drawing, 10 in each of two books: a repeat gives 10, two parts give 20. The program cannot know which.
        const J r = audit({"valve10.dxf", "valve10.xlsx", "valve10b.xlsx"});
        const QString all = findings(r, "КЛОП-1").join("\n");
        QVERIFY2(all.contains("valve10.xlsx") && all.contains("valve10b.xlsx"), qPrintable(all));
    }

    void unitlessDrawingIsNamed()
    {
        const J r = audit({"pipe_none.dxf", "pipe12m.xlsx"});
        QVERIFY2(text(r).contains("единиц"), qPrintable(findings(r, {}).join("\n")));
        QVERIFY(findings(r, {}, "critical").isEmpty());
    }

    // --- completeness ---
    void nothingComparedIsNotOk_data()
    {
        QTest::addColumn<QStringList>("files");
        QTest::newRow("scan and Excel") << QStringList{"scan.pdf", "valve10.xlsx"};
        QTest::newRow("scan only") << QStringList{"scan.pdf"};
        QTest::newRow("note without a table and Excel") << QStringList{"note.docx", "valve10.xlsx"};
        QTest::newRow("two notes") << QStringList{"note.docx", "code150.docx"};
        QTest::newRow("Excel books without common items") << QStringList{"valve10.xlsx", "gost.xlsx"};
        QTest::newRow("broken book") << QStringList{"broken.xlsx", "valve10.xlsx"};
    }
    void nothingComparedIsNotOk()
    {
        QFETCH(QStringList, files);
        const J r = audit(files);
        QVERIFY2(r["status"].toString() != "ok" && !r["complete"].toBool(), qPrintable(r["status"].toString()));
        QVERIFY(!r["incomplete_reasons"].toArray().isEmpty());
    }

    void saysWhatIsNotCompared()
    {
        // Areas, levels, loads, revisions and sheet numbers are not compared by any rule of the tool.
        const QString t = text(audit({"valve10.dxf", "valve10.xlsx"})["not_compared"].toArray()).toLower();
        for (const char *w : {"площад", "отмет", "нагруз", "редакц", "лист", "шифр"}) QVERIFY2(t.contains(QString::fromUtf8(w)), qPrintable(t));
    }

    void drawingFindingHasText()
    {
        for (const QJsonValue &v : audit({"valve10.dxf"})["findings"].toArray())
            QVERIFY2(!v.toObject()["problem"].toString().trimmed().isEmpty(), qPrintable(text(v)));
    }

    void projectCode_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("alarm");
        QTest::newRow("2024-150 is not 2024-15") << "code150.docx" << true;
        QTest::newRow("Latin AP") << "code_latin.docx" << false;
        QTest::newRow("PDF with 2024-16") << "no_code.pdf" << true;
    }
    void projectCode()
    {
        QFETCH(QString, file);
        QFETCH(bool, alarm);
        const J r = audit({file}, J{{"expected_meta", J{{"code", file == "code150.docx" ? "2024-15" : "2024-15-АР"}}}});
        QCOMPARE(!findings(r, "шифр").isEmpty(), alarm);
    }

    // --- the user's files ---
    void reportDoesNotReplaceItsInput_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<QString>("file");
        QTest::addColumn<QString>("param");
        QTest::newRow("audit docx") << "audit" << "note.docx" << "report_docx_path";
        QTest::newRow("audit xlsx") << "audit" << "valve11.xlsx" << "report_xlsx_path";
        QTest::newRow("register xlsx") << "register" << "rev_b.xlsx" << "output_xlsx_path";
        QTest::newRow("register json") << "register" << "rev_b.xlsx" << "output_json_path";
        QTest::newRow("register output_path") << "register" << "rev_b.xlsx" << "output_path";
        QTest::newRow("BCF over the model") << "bcf" << "walls.ifc" << "output_bcf_path";
    }
    void reportDoesNotReplaceItsInput()
    {
        QFETCH(QString, tool);
        QFETCH(QString, file);
        QFETCH(QString, param);
        QTemporaryDir dir;
        const QString own = dir.filePath(file);
        QVERIFY(QFile::copy(fx(file), own));
        QFile::setPermissions(own, QFile::ReadOwner | QFile::WriteOwner);
        const QByteArray before = hashOf(own);
        J r;
        if (tool == "audit") {
            r = call("audit_project_consistency", J{{"files", A{own, fx("valve10.xlsx")}}, {"generate_report_docx", param.contains("docx")},
                                                    {"generate_report_xlsx", param.contains("xlsx")}, {param, own}});
        } else if (tool == "register") {
            r = changes({"rev_a.xlsx"}, {own}, J{{param, own}});
        } else {
            r = call("detect_ifc_clashes", J{{"file_path", own}, {param, own}});
        }
        QVERIFY2(hashOf(own) == before, "the input file was replaced");
        QVERIFY(!r["ok"].toBool());
        QVERIFY(!r["error"].toString().isEmpty());
    }

    void responseSpreadsheetDoesNotReplaceAnotherFile()
    {
        // The user names answers.docx; answers.xlsx next to it is another file, and nobody asked to replace it.
        QTemporaryDir dir;
        QFile f(dir.filePath("answers.xlsx"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("user data");
        f.close();
        const J r = call("build_expertise_response_docx", J{{"output_path", dir.filePath("answers.docx")}, {"also_build_xlsx", true},
                                                            {"remarks", A{J{{"remark_num", "1"}, {"remark_text", "Т"}, {"response_text", "О"}}}}});
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("user data"));
        QVERIFY(r["ok"].toBool());
        const QString made = r["result"].toObject()["xlsx_output_path"].toString();
        QVERIFY2(QFile::exists(made), qPrintable(text(r)));
    }

    // --- records of several sources ---
    void linkerComparesUnits_data()
    {
        QTest::addColumn<QJsonValue>("a");
        QTest::addColumn<QString>("unitA");
        QTest::addColumn<QJsonValue>("b");
        QTest::addColumn<QString>("unitB");
        QTest::addColumn<bool>("mismatch");
        QTest::newRow("12.5 m = 12500 mm") << QJsonValue(12.5) << "м" << QJsonValue(12500) << "мм" << false;
        QTest::newRow("12 m, 12 mm") << QJsonValue(12) << "м" << QJsonValue(12) << "мм" << true;
        QTest::newRow("1.25 t = 1250 kg") << QJsonValue(1.25) << "т" << QJsonValue(1250) << "кг" << false;
        QTest::newRow("1.5 kW = 1500 W") << QJsonValue(1.5) << "кВт" << QJsonValue(1500) << "Вт" << false;
        QTest::newRow("5 m, 5 pieces") << QJsonValue(5) << "м" << QJsonValue(5) << "шт" << true;
        QTest::newRow("text 12,5") << QJsonValue(12.5) << "м" << QJsonValue("12,5") << "м" << false;
        QTest::newRow("5 and 0") << QJsonValue(5) << "шт" << QJsonValue(0) << "шт" << true;
        QTest::newRow("5 and 7") << QJsonValue(5) << "шт" << QJsonValue(7) << "шт." << true;
    }
    void linkerComparesUnits()
    {
        QFETCH(QJsonValue, a);
        QFETCH(QString, unitA);
        QFETCH(QJsonValue, b);
        QFETCH(QString, unitB);
        QFETCH(bool, mismatch);
        const J r = link({record("ifc", a, unitA), record("xlsx", b, unitB)});
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QCOMPARE(r["result"].toObject()["reconciliation"].toObject()["mismatch_count"].toInt(), mismatch ? 1 : 0);
    }

    void linkerDoesNotInventQuantity()
    {
        J noQty = record("xlsx", 1, "шт");
        noQty.remove("quantity");
        for (const J &bad : {noQty, record("xlsx", "по месту", "шт"), record("docx", 5, "шт")}) {
            const J r = link({record("ifc", 1, "шт"), bad});
            // Either a refusal that names the record, or a result that does not call it equal.
            QVERIFY2(!r["ok"].toBool() || !r["result"].toObject()["reconciliation"].toObject()["warnings"].toArray().isEmpty(), qPrintable(text(r)));
        }
    }

    void linkerNamesOneSidedItems()
    {
        // А500С and A500C are one key; К-2 is present in one source only.
        const J r = link({record("ifc", 5, "шт", "А500С"), record("xlsx", 5, "шт", "A500C"), record("ifc", 3, "шт", "К-2")})["result"].toObject()["reconciliation"].toObject();
        QCOMPARE(r["position_count"].toInt(), 2);
        QCOMPARE(r["mismatch_count"].toInt(), 0);
        QCOMPARE(r["single_source_count"].toInt(), 1);
    }

    // --- change register ---
    void registerListsEveryChangeOnce_data()
    {
        QTest::addColumn<QString>("prev");
        QTest::addColumn<QString>("cur");
        QTest::addColumn<QStringList>("items");
        // Rows are moved, only Н-1 changed: 2 -> 3
        QTest::newRow("xlsx") << "rev_a.xlsx" << "rev_b.xlsx" << QStringList{"Н-1"};
        QTest::newRow("docx") << "rev_a.docx" << "rev_b.docx" << QStringList{"Н-1"};
        QTest::newRow("pdf") << "rev_a.pdf" << "rev_b.pdf" << QStringList{"Н-1"};
        QTest::newRow("30 m became 30 mm") << "rev_a.xlsx" << "rev_unit.xlsx" << QStringList{"Т-1"};
        QTest::newRow("the same") << "rev_a.xlsx" << "rev_a.xlsx" << QStringList{};
    }
    void registerListsEveryChangeOnce()
    {
        QFETCH(QString, prev);
        QFETCH(QString, cur);
        QFETCH(QStringList, items);
        const J r = changes({prev}, {cur});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(changedItems(r), items);
        QCOMPARE(r["result"].toObject()["summary"].toObject()["period_changes_count"].toInt(), int(items.size()));
    }

    // valve10 and valve11 hold the same item with 10 and 11 pieces, valve10b repeats valve10.
    void registerFollowsSpecificationContradiction_data()
    {
        QTest::addColumn<QString>("second"); // the second book of the current revision, empty = removed
        QTest::addColumn<QString>("state");
        QTest::newRow("still there") << "valve11.xlsx" << "recurring";
        QTest::newRow("corrected") << "valve10b.xlsx" << "closed";
        QTest::newRow("book removed") << "" << "unknown_unconfirmed";
    }
    void registerFollowsSpecificationContradiction()
    {
        QFETCH(QString, second);
        QFETCH(QString, state);
        QTemporaryDir d;
        const QString a = d.filePath("prev"), b = d.filePath("curr");
        QVERIFY(QDir().mkpath(a) && QDir().mkpath(b));
        for (const QString &dir : {a, b}) QVERIFY(QFile::copy(fx("valve10.xlsx"), dir + "/one.xlsx"));
        QVERIFY(QFile::copy(fx("valve11.xlsx"), a + "/two.xlsx"));
        if (!second.isEmpty()) QVERIFY(QFile::copy(fx(second), b + "/two.xlsx"));
        const J first = call("build_revision_change_register", {{"previous_dir", a}, {"current_dir", a}})["result"].toObject();
        QCOMPARE(first["summary"].toObject()["open_remarks"].toInt(), 1);
        const auto stateOf = [](const J &r) { const A l = r["remarks"].toArray(); return l.size() == 1 ? l[0].toObject()["lifecycle_state"].toString() : QString("count %1").arg(l.size()); };
        QCOMPARE(stateOf(call("build_revision_change_register", {{"previous_dir", a}, {"current_dir", b}})["result"].toObject()), state);
        QCOMPARE(stateOf(call("build_revision_change_register", {{"previous_register_json", first}, {"current_dir", b}})["result"].toObject()), state);
    }

    // Two outdated standards in one document; the first one is corrected. The register must close that one, not the other.
    void registerClosesTheCorrectedRemark()
    {
        QTemporaryDir d;
        const QString a = d.filePath("a"), b = d.filePath("b");
        QVERIFY(QDir().mkpath(a) && QDir().mkpath(b));
        QVERIFY(QFile::copy(fx("norms_a.docx"), a + "/n.docx") && QFile::copy(fx("norms_b.docx"), b + "/n.docx"));
        const J r = call("build_revision_change_register", {{"previous_dir", a}, {"current_dir", b}})["result"].toObject();
        QStringList closed, open;
        for (const QJsonValue &v : r["remarks"].toArray()) {
            const J o = v.toObject();
            if (o["justification"].toString().contains("СНиП")) (o["lifecycle_state"].toString() == "closed" ? closed : open) << o["justification"].toString();
        }
        QVERIFY2(closed.size() == 1 && closed[0].contains("2.03.01"), qPrintable(closed.join(" / ") + " || " + text(r["summary"])));
        QVERIFY2(open.size() == 1 && open[0].contains("2.01.07"), qPrintable(open.join(" / ")));
    }

    // The same two documents under new file names: the contradiction is neither new nor closed.
    void registerFollowsRenamedFiles()
    {
        QTemporaryDir d;
        const auto entry = [](const QString &path, const char *id) { return J{{"file_path", path}, {"logical_id", id}}; };
        const auto file = [&](const char *source, const QString &name) { const QString p = d.filePath(name); QFile::copy(fx(source), p); return p; };
        const A before{entry(file("valve10.xlsx", "spec_rev1.xlsx"), "spec"), entry(file("valve11.xlsx", "list_rev1.xlsx"), "list")};
        const A after{entry(file("valve10.xlsx", "spec_new2.xlsx"), "spec"), entry(file("valve11.xlsx", "list_new2.xlsx"), "list")};
        const J one = call("build_revision_change_register", {{"previous_entries", before}, {"current_entries", before}})["result"].toObject();
        for (const J &args : {J{{"previous_entries", before}, {"current_entries", after}}, J{{"previous_register_json", one}, {"current_entries", after}}}) {
            const A l = call("build_revision_change_register", args)["result"].toObject()["remarks"].toArray();
            QCOMPARE(l.size(), 1);
            QCOMPARE(l[0].toObject()["lifecycle_state"].toString(), QString("recurring"));
        }
    }

    void registerNamesUnreadablePreviousRevision()
    {
        const J r = changes({"broken.xlsx"}, {"rev_b.xlsx"})["result"].toObject();
        QVERIFY(!r["complete"].toBool());
        QVERIFY(text(r["unchecked_items"].toArray()).contains("broken.xlsx"));
        for (const QJsonValue &v : r["period_changes"].toArray()) QCOMPARE(v.toObject()["change_kind"].toString(), QStringLiteral("read_error_unknown"));
    }

    void registerListsAddedAndRemovedFiles()
    {
        QTemporaryDir dir;
        A p{J{{"file_path", fx("rev_a.xlsx")}}, J{{"file_path", fx("note.docx")}}}, c{J{{"file_path", fx("rev_a.xlsx")}}, J{{"file_path", fx("code150.docx")}}};
        const J r = call("build_revision_change_register", J{{"previous_entries", p}, {"current_entries", c}})["result"].toObject();
        QStringList got;
        for (const QJsonValue &v : r["document_changes"].toArray()) got << v.toObject()["status"].toString();
        got.sort();
        QCOMPARE(got, (QStringList{"added", "removed"}));
    }

    void differentScansAreNotIdentical()
    {
        // The same text layer (none), another picture. The same bytes stay identical.
        const J same = call("compare_document_versions", J{{"file_path_old", fx("scan.pdf")}, {"file_path_new", fx("scan.pdf")}});
        QVERIFY(same["ok"].toBool() && same["result"].toObject()["identical"].toBool());
        const J r = call("compare_document_versions", J{{"file_path_old", fx("scan.pdf")}, {"file_path_new", fx("scan_b.pdf")}})["result"].toObject();
        QVERIFY2(!r["identical"].toBool(), qPrintable(text(r)));
        QVERIFY2(!r["changes"].toArray().isEmpty() || r["incomplete"].toBool(), qPrintable(text(r)));
    }

    void drawingsAloneAreComparedByBlockAndMark()
    {
        // No specification in either revision: ten valves of one mark became one.
        const J r = changes({"valve10.dxf"}, {"marks.dxf"});
        QVERIFY(changedItems(r).contains(QString::fromUtf8("КЛОП-1")));
    }

    // --- remark register ---
    void remarksAreAllFound_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QStringList>("nums");
        auto upTo = [](int n) {
            QStringList l;
            for (int i = 1; i <= n; ++i) l << QString::number(i);
            return l;
        };
        QTest::newRow("Word table") << "remarks_table.docx" << QStringList{"1", "1.1", "1.10", "2"};
        QTest::newRow("Word text") << "remarks_text.docx" << QStringList{"1", "2", "2.1.3", "3", "4", "5"};
        QTest::newRow("Word automatic numbers") << "remarks_auto.docx" << upTo(2);
        QTest::newRow("220 remarks") << "remarks_220.docx" << upTo(220);
        QTest::newRow("PDF table over two pages") << "remarks_table.pdf" << upTo(30);
        QTest::newRow("PDF, a sparse row at the top of a page") << "remarks_sparse.pdf" << upTo(7);
        QTest::newRow("PDF of 25 pages") << "remarks_25_pages.pdf" << upTo(25);
    }
    void remarksAreAllFound()
    {
        QFETCH(QString, file);
        QFETCH(QStringList, nums);
        const J r = remarks(file, J{{"max_remarks", 300}});
        QVERIFY(r["ok"].toBool());
        QCOMPARE(numbers(r), nums);
    }

    void remarkTextIsWhole()
    {
        const A list = remarks("remarks_text.docx")["result"].toObject()["remarks"].toArray();
        QString third;
        for (const QJsonValue &v : list) if (v.toObject()["remark_num"].toString() == "2.1.3") third = v.toObject()["text"].toString();
        for (const char *part : {"марку бетона", "расчёт фундамента", "схему армирования"}) QVERIFY2(third.contains(QString::fromUtf8(part)), qPrintable(third));
        // Sheet references written in the remarks
        const QString all = text(list);
        QVERIFY(all.contains("лист 4") && all.contains("лист КЖ-7"));
        QCOMPARE(list.last().toObject()["section_hint"].toString().contains("Раздел 4"), true);
    }

    void remarkSectionIsNotInvented()
    {
        // The section cell of remark 2 is empty; "КР, лист 5" belongs to the remark above it.
        const A list = remarks("remarks_table.docx")["result"].toObject()["remarks"].toArray();
        const J last = list.last().toObject();
        QVERIFY2(!last["section_hint"].toString().contains("лист 5") || last["section_inherited"].toBool(), qPrintable(text(last)));
    }

    void remarkLimitIsNamed()
    {
        const J r = remarks("remarks_220.docx", J{{"max_remarks", 100}})["result"].toObject();
        QCOMPARE(r["remarks_count"].toInt(), 100);
        QVERIFY(r["truncated"].toBool());
        QVERIFY2(text(r["warnings"].toArray()).contains("220"), qPrintable(text(r["warnings"].toArray())));
    }

    void unreadRemarksAreNamed()
    {
        const J r = remarks("scan.pdf")["result"].toObject();
        QCOMPARE(r["remarks_count"].toInt(), 0);
        QVERIFY(!r["warnings"].toArray().isEmpty());
    }

    void responseCarriesEveryRemark()
    {
        // The output of parse_expertise_remarks goes to build_expertise_response_docx as it is.
        QTemporaryDir dir;
        const A list = remarks("remarks_table.docx")["result"].toObject()["remarks"].toArray();
        const QString out = dir.filePath("answers.docx");
        const J r = call("build_expertise_response_docx", J{{"output_path", out}, {"remarks", list}});
        QVERIFY2(r["ok"].toBool(), qPrintable(text(r)));
        const QString doc = text(call("read_document_content", J{{"file_path", out}}));
        for (const char *t : {"предел огнестойкости", "Нет РЗ.", "на трещины", "Уточнить нагрузки", "АР, лист 3"})
            QCOMPARE(doc.count(QString::fromUtf8(t)) >= 1, true);
        // No answers were given: the document must not contain any, and the result must say so.
        QVERIFY(text(r["result"].toObject()["warnings"].toArray()).contains("1.10"));
        for (const char *t : {"Принято", "Устранено", "Выполнено"}) QVERIFY(!doc.contains(QString::fromUtf8(t)));
    }

    void responseNamesRepeatedNumbers()
    {
        QTemporaryDir dir;
        const J one{{"remark_num", "7"}, {"remark_text", "Первое"}, {"response_text", "О"}}, two{{"remark_num", "7"}, {"remark_text", "Второе"}, {"response_text", "О"}};
        const J r = call("build_expertise_response_docx", J{{"output_path", dir.filePath("a.docx")}, {"remarks", A{one, two}}})["result"].toObject();
        QVERIFY2(text(r["warnings"].toArray()).contains("7"), qPrintable(text(r)));
    }

    // --- normative references ---
    void normStatus_data()
    {
        QTest::addColumn<QString>("sentence");
        QTest::addColumn<QString>("cipher");
        QTest::addColumn<QString>("status");
        // Replaced from 01.04.2026 by ГОСТ Р 21.101-2026 (gostinfo.ru/catalog/gost/8132920)
        QTest::newRow("21.101-2020") << "по ГОСТ Р 21.101-2020" << "ГОСТ Р 21.101-2020" << "outdated";
        // Order 470/пр of 08.08.2025 replaces it by СП 131.13330.2025
        QTest::newRow("SP 131") << "СП 131.13330.2020" << "СП 131.13330.2020" << "outdated";
        // Title page of СП 42.13330.2026: "ВЗАМЕН СП 42.13330.2016", in force from 12.07.2026
        QTest::newRow("SP 42") << "СП 42.13330.2016" << "СП 42.13330.2016" << "outdated";
        QTest::newRow("unknown standard") << "ГОСТ 99999-2031" << "ГОСТ 99999-2031" << "unknown";
        QTest::newRow("no year") << "по СП 63.13330 принято" << "СП 63.13330" << "no_year";
        QTest::newRow("no space") << "по СП60.13330.2016" << "СП 60.13330.2016" << "outdated";
        QTest::newRow("no space after R") << "ГОСТ Р21.1101-2013" << "ГОСТ Р 21.1101-2013" << "outdated";
        QTest::newRow("Latin C") << "CП 5.13130.2009" << "СП 5.13130.2009" << "outdated";
        QTest::newRow("SNiP III") << "СНиП III-18-75" << "СНиП III-18-75" << "legacy_warning";
        QTest::newRow("ISO") << "ISO 9001:2015" << "ISO 9001:2015" << "unknown";
        QTest::newRow("EN") << "EN 1992-1-1:2004" << "EN 1992-1-1:2004" << "unknown";
        QTest::newRow("departmental") << "ВСН 58-88(р)" << "ВСН 58-88(р)" << "unknown";
        QTest::newRow("old SP by a two-digit year") << "СП 31-110-2003" << "СП 31-110-2003" << "outdated";
        QTest::newRow("SNiP 1991 with a star") << "СНиП 2.04.05-91*" << "СНиП 2.04.05-91*" << "outdated";
    }
    void normStatus()
    {
        QFETCH(QString, sentence);
        QFETCH(QString, cipher);
        QFETCH(QString, status);
        const J r = norms(sentence);
        QCOMPARE(::normStatus(r, cipher), status);
    }

    void titleOfNewCodeIsNotAnOldReference()
    {
        // The official title of СП 60.13330.2020 contains the old number.
        const J r = norms("СП 60.13330.2020 «СНиП 41-01-2003 Отопление, вентиляция и кондиционирование воздуха». "
                          "СП 63.13330.2018 Бетонные и железобетонные конструкции. Актуализированная редакция СНиП 52-01-2003.");
        QCOMPARE(r["outdated_count"].toInt(), 0);
        // The same number on its own is an old reference.
        QCOMPARE(norms("Вентиляция запроектирована по СНиП 41-01-2003.")["outdated_count"].toInt(), 1);
    }

    void replacementsAreNotReplacedThemselves()
    {
        // Every replacement the list proposes is looked up in the same list.
        const J r = norms("ГОСТ Р 21.1101-2013 ГОСТ 21.608-84 СП 131.13330.2012 СНиП 2.07.01-89 СП 5.13130.2009 ГОСТ 2.105-95 СП 60.13330.2016");
        QVERIFY(r["outdated_count"].toInt() >= 7);
        for (const QJsonValue &v : r["outdated"].toArray()) {
            const QString repl = v.toObject()["replacement"].toString();
            QVERIFY2(norms(repl)["outdated_count"].toInt() == 0, qPrintable(v.toObject()["cipher"].toString() + " -> " + repl));
        }
    }

    void normBasisIsNamed()
    {
        const J r = norms("СП 63.13330.2018");
        QVERIFY2(r["basis"].toString().contains("2026") && r["basis"].toString().contains("список"), qPrintable(text(r)));
        QVERIFY(r["not_verified_count"].toInt() == 1);
    }

    // --- BCF ---
    void bcfIsWritten()
    {
        // The XML of both versions was checked with the XSD of buildingSMART/BCF-XML (docs/audit/RECON.md).
        QTemporaryDir dir;
        for (const QString &v : {QString("2.1"), QString("3.0")}) {
            const J rule{{"rule_id", "FR"}, {"rule_kind", "required_property"}, {"target_ifc_class", "IfcWall"}, {"property_name", "FireRating"}};
            const J r = call("detect_ifc_clashes", J{{"file_path", fx("walls.ifc")}, {"requirements", A{rule}}, {"bcf_version", v}, {"output_bcf_path", dir.filePath(v + ".bcfzip")}});
            QVERIFY(r["ok"].toBool());
            QCOMPARE(r["result"].toObject()["bcf_export"].toObject()["exported_topic_count"].toInt(), 3);
        }
    }
};

QTEST_MAIN(tst_AuditRecon)
#include "tst_AuditRecon.moc"
