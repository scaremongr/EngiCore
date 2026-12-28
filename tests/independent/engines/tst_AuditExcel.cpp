// Independent audit of the Excel engine. Expected values come from Microsoft's function documentation
// (support.microsoft.com), ECMA-376 Part 1 and hand calculation, never from the engine or its own tests.
// Slots named defect_* describe required behaviour that the audited build does not provide; ok_* passed the audit.
#include <QtTest>
#include <QDomDocument>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <functional>
#ifdef Q_OS_UNIX
#include <sys/wait.h>
#include <unistd.h>
#endif
#include "AiCadOfficeEngine.h"
#include "AiExcelProEngine.h"
#include "AiOoxmlArchive.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiExcelWorkbookModel.h"

namespace {
const QString kMain = QStringLiteral("http://schemas.openxmlformats.org/spreadsheetml/2006/main");
const QString kRel = QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships");
const QString kPkgRel = QStringLiteral("http://schemas.openxmlformats.org/package/2006/relationships");
using Cells = QList<QPair<QString, QString>>; // reference, cell XML
struct Sheet { QString name, data, tail, attrs; };

QString esc(const QString &s) { return s.toHtmlEscaped(); }
QPair<QString, QString> num(const QString &r, double v) { return {r, QStringLiteral("<c r=\"%1\"><v>%2</v></c>").arg(r, QString::number(v, 'g', 17))}; }
QPair<QString, QString> str(const QString &r, const QString &v) { return {r, QStringLiteral("<c r=\"%1\" t=\"inlineStr\"><is><t>").arg(r) + esc(v) + QStringLiteral("</t></is></c>")}; }
QPair<QString, QString> fml(const QString &r, const QString &f, const QString &cached = {}, const QString &attrs = {})
{
    return {r, QStringLiteral("<c r=\"") + r + QStringLiteral("\"><f") + attrs + QLatin1Char('>') + esc(f) + QStringLiteral("</f>") +
                   (cached.isEmpty() ? QString() : QStringLiteral("<v>") + cached + QStringLiteral("</v>")) + QStringLiteral("</c>")};
}
int rowOf(const QString &r) { int i = 0; while (r.at(i).isLetter()) ++i; return r.mid(i).toInt(); }
QString data(const Cells &cells, const QSet<int> &hidden = {})
{
    QMap<int, QString> rows;
    for (const auto &c : cells) rows[rowOf(c.first)] += c.second;
    QString out = QStringLiteral("<sheetData>");
    for (auto it = rows.cbegin(); it != rows.cend(); ++it)
        out += QStringLiteral("<row r=\"%1\"%2>").arg(it.key()).arg(hidden.contains(it.key()) ? QStringLiteral(" hidden=\"1\"") : QString()) + it.value() + QStringLiteral("</row>");
    return out + QStringLiteral("</sheetData>");
}
/// Rows of plain values: numbers, text, "=formula" and null for an absent cell.
Cells grid(const QList<QVariantList> &rows)
{
    Cells out;
    for (int r = 0; r < rows.size(); ++r) for (int c = 0; c < rows.at(r).size(); ++c) {
        const QVariant &v = rows.at(r).at(c);
        const QString ref = QChar('A' + c) + QString::number(r + 1);
        if (v.isNull()) continue;
        if (v.typeId() != QMetaType::QString) out << num(ref, v.toDouble());
        else if (v.toString().startsWith(QLatin1Char('='))) out << fml(ref, v.toString().mid(1));
        else out << str(ref, v.toString());
    }
    return out;
}
QString xmlPart(const QString &file, const QString &part)
{
    AiOoxmlArchive a;
    QByteArray b;
    if (!a.open(file) || !a.readPart(part, b)) return {};
    return QString::fromUtf8(b);
}
}

class TstAuditExcel : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;
    int m_n = 0;

    QString path(const QString &ext = QStringLiteral(".xlsx")) { return m_dir.filePath(QStringLiteral("f%1%2").arg(++m_n).arg(ext)); }

    QString book(const QList<Sheet> &sheets, const QString &names = {}, const QString &wbTail = {}, const QList<QPair<QString, QByteArray>> &extra = {}, const QString &extraTypes = {}, const QString &pre = {})
    {
        const QString x = pre.isEmpty() ? QString() : pre + QLatin1Char(':');
        const QString ns = QStringLiteral(" xmlns%1=\"").arg(pre.isEmpty() ? QString() : QLatin1Char(':') + pre) + kMain + QStringLiteral("\" xmlns:r=\"") + kRel + QStringLiteral("\"");
        QString ct = QStringLiteral("<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/><Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>") + extraTypes;
        QString rels, list;
        QList<QPair<QString, QByteArray>> parts;
        for (int i = 0; i < sheets.size(); ++i) {
            const QString n = QString::number(i + 1);
            ct += QStringLiteral("<Override PartName=\"/xl/worksheets/sheet%1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>").arg(n);
            rels += QStringLiteral("<Relationship Id=\"rId%1\" Type=\"%2/worksheet\" Target=\"worksheets/sheet%1.xml\"/>").arg(n, kRel);
            list += QStringLiteral("<") + x + QStringLiteral("sheet name=\"") + esc(sheets.at(i).name) + QStringLiteral("\" sheetId=\"%1\"%2 r:id=\"rId%1\"/>").arg(n, sheets.at(i).attrs);
            parts.append({QStringLiteral("xl/worksheets/sheet%1.xml").arg(n), (QStringLiteral("<") + x + QStringLiteral("worksheet") + ns + QLatin1Char('>') + sheets.at(i).data + sheets.at(i).tail + QStringLiteral("</") + x + QStringLiteral("worksheet>")).toUtf8()});
        }
        parts.prepend({QStringLiteral("[Content_Types].xml"), (ct + QStringLiteral("</Types>")).toUtf8()});
        parts.append({QStringLiteral("_rels/.rels"), QStringLiteral("<Relationships xmlns=\"%1\"><Relationship Id=\"rId1\" Type=\"%2/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>").arg(kPkgRel, kRel).toUtf8()});
        parts.append({QStringLiteral("xl/_rels/workbook.xml.rels"), QStringLiteral("<Relationships xmlns=\"%1\">%2</Relationships>").arg(kPkgRel, rels).toUtf8()});
        parts.append({QStringLiteral("xl/workbook.xml"), (QStringLiteral("<") + x + QStringLiteral("workbook") + ns + QStringLiteral("><") + x + QStringLiteral("sheets>") + list + QStringLiteral("</") + x + QStringLiteral("sheets>") + names + wbTail + QStringLiteral("</") + x + QStringLiteral("workbook>")).toUtf8()});
        parts.append(extra);
        const QString f = path();
        return AiCadOfficeEngine::writeStoreZip(f, parts) ? f : QString();
    }
    QString oneSheet(const Cells &c) { return book({{QStringLiteral("S"), data(c), {}, {}}}); }

    static AiExcelWorkbookEvalReport evalFile(const QString &f)
    {
        AiExcelWorkbookEvalReport r;
        AiExcelFormulaEvaluator::evaluateFile(f, r);
        return r;
    }
    static QString shown(const AiExcelEvalCellResult &c)
    {
        if (c.status == QLatin1String("requires_external_recalc")) return QStringLiteral("<refused>");
        if (c.computed.kind == AiExcelEvalValue::Kind::Empty) return QStringLiteral("<empty>");
        return c.computed.toDisplayString();
    }
    /// Evaluates one formula in Z99 beside the given cells.
    QString calc(const QString &formula, Cells cells = {}, const QSet<int> &hidden = {}, const QString &tail = {})
    {
        cells << fml(QStringLiteral("Z99"), formula);
        return shown(evalFile(book({{QStringLiteral("S"), data(cells, hidden), tail, {}}})).cellsByAddress.value(QStringLiteral("S!Z99")));
    }
    static QJsonObject edit(const QString &src, const QString &dst, QJsonObject a)
    {
        a.insert(QStringLiteral("file_path"), src);
        a.insert(QStringLiteral("output_path"), dst);
        return AiCadOfficeEngine::editExcelDocument(a);
    }
    static AiExcelCellSnapshot cell(const QString &f, const QString &sheet, const QString &ref)
    {
        AiExcelWorkbookModel m;
        AiExcelWorkbookModel::loadFromFile(f, m);
        const AiExcelCellSnapshot *c = m.findCell(sheet, ref);
        return c ? *c : AiExcelCellSnapshot{};
    }
    static QString formulaAt(const QString &f, const QString &sheet, const QString &ref)
    {
        const AiExcelCellSnapshot c = cell(f, sheet, ref);
        return c.expandedFormula.isEmpty() ? c.formula : c.expandedFormula;
    }
    AiExcelSpecExtractResult extract(const QList<QVariantList> &rows, const QString &attrs = {})
    {
        AiExcelSpecExtractResult r;
        AiExcelProEngine::extractSpecificationItems(book({{QStringLiteral("EOM"), data(grid(rows)), {}, attrs}}), {}, r);
        return r;
    }
    static double qtyOf(const AiExcelSpecExtractResult &r, const QString &name)
    {
        double q = 0;
        for (const AiExcelSpecItem &i : r.items) if (i.name == name) q += i.qty;
        return q;
    }
    static QVariantList head() { return {QStringLiteral("Поз."), QStringLiteral("Наименование"), QStringLiteral("Тип, марка"), QStringLiteral("Ед. изм."), QStringLiteral("Кол-во"), QStringLiteral("Примечание")}; }

    struct Merged { QList<QStringList> rows; bool warned = false; bool ok = false; QString text; };
    /// Merges the given book with a constant second source ("Лоток", 10 m) and returns the summary sheet.
    Merged merge(const QString &first)
    {
        const QString second = oneSheet(grid({head(), {1, QStringLiteral("Лоток"), QStringLiteral("Л1"), QStringLiteral("м"), 10}}));
        const QString out = path();
        const QJsonObject r = AiExcelProEngine::mergeExcelSpecs({{QStringLiteral("sources"), QJsonArray{first, second}}, {QStringLiteral("output_path"), out}});
        Merged m;
        m.ok = r.value(QStringLiteral("ok")).toBool();
        m.warned = !r.value(QStringLiteral("result")).toObject().value(QStringLiteral("warnings")).toArray().isEmpty();
        AiExcelWorkbookModel w;
        if (!m.ok || !AiExcelWorkbookModel::loadFromFile(out, w)) return m;
        const AiExcelSheetSnapshot &s = w.sheets.first();
        for (int row = 1; row <= s.maxRow; ++row) {
            QStringList l;
            for (int c = 1; c <= s.maxCol; ++c) l << s.cells.value((qint64(row) << 20) | c).cachedValue;
            m.rows << l;
            m.text += l.join(QLatin1Char('|')) + QLatin1Char('\n');
        }
        return m;
    }
    static QString mergedQty(const Merged &m, const QString &name)
    {
        for (const QStringList &l : m.rows) if (l.value(1) == name) return l.value(3);
        return QStringLiteral("<absent>");
    }
    /// Runs fn in a child process on a thread with a 1 MB stack (the Windows default); true when it did not crash.
    static bool survivesSmallStack(const std::function<void()> &fn)
    {
#ifdef Q_OS_UNIX
        const pid_t pid = fork();
        if (pid == 0) {
            QThread *t = QThread::create(fn);
            t->setStackSize(1024 * 1024);
            t->start();
            t->wait();
            _exit(0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        return WIFEXITED(st) && WEXITSTATUS(st) == 0;
#else
        fn();
        return true;
#endif
    }

private slots:
    // ---- Formula values -------------------------------------------------------------------------------------
    // Microsoft, "Calculation operators and precedence": equal precedence is evaluated left to right, (2^3)^2 = 64.
    void defect_powerIsEvaluatedLeftToRight() { QCOMPARE(calc("2^3^2"), QString("64")); }

    // Microsoft, SUBTOTAL: "nested subtotals are ignored to avoid double counting". 10+20+30+40 = 100.
    void defect_subtotalIgnoresNestedSubtotals()
    {
        QCOMPARE(calc("SUBTOTAL(9,B1:B6)", {num("B1", 10), num("B2", 20), fml("B3", "SUBTOTAL(9,B1:B2)"), num("B4", 30), num("B5", 40), fml("B6", "SUBTOTAL(9,B4:B5)")}), QString("100"));
    }
    // Microsoft, SUBTOTAL: rows not included in the result of a filter are ignored "no matter which function_num". 1+4 = 5.
    void defect_subtotalExcludesFilteredRows()
    {
        const Cells c{str("A1", "n"), str("B1", "q"), str("A2", "a"), num("B2", 1), str("A3", "b"), num("B3", 2), str("A4", "a"), num("B4", 4), str("A5", "b"), num("B5", 8)};
        const QString filter = "<autoFilter ref=\"A1:B5\"><filterColumn colId=\"0\"><filters><filter val=\"a\"/></filters></filterColumn></autoFilter>";
        QCOMPARE(calc("SUBTOTAL(9,B2:B5)", c, {3, 5}, filter), QString("5"));
    }
    // An amount that already has two decimals must stay unchanged; a tie rounds away from zero (Microsoft, ROUND family).
    void defect_roundingKeepsMoneyAmounts()
    {
        QStringList bad;
        const QList<QPair<QString, QString>> t{{"ROUNDUP(9520.79,2)", "9520.79"}, {"ROUNDUP(587721.31,2)", "587721.31"}, {"ROUNDDOWN(285.28,2)", "285.28"}, {"ROUNDDOWN(8478.97,2)", "8478.97"}, {"ROUND(9808.675,2)", "9808.68"}, {"ROUND(533747.065,2)", "533747.07"}};
        for (const auto &x : t) { const QString g = calc(x.first); if (g != x.second) bad << x.first + "=" + g; }
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join("; ")));
    }
    // Excel compares by type: number < text < logical, so a number stored as text never equals the number.
    void defect_comparisonRespectsTypes()
    {
        const Cells c{str("A1", "5")};
        QStringList bad;
        for (const auto &x : QList<QPair<QString, QString>>{{"A1=5", "FALSE"}, {"\"10\">9", "TRUE"}, {"\"10\"<9", "FALSE"}, {"TRUE>\"zzz\"", "TRUE"}, {"A2=FALSE", "TRUE"}})
            if (calc(x.first, c) != x.second) bad << x.first + "=" + calc(x.first, c);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join("; ")));
    }
    // Microsoft, VLOOKUP "Problem: numbers stored as text": a type mismatch gives #N/A, not a value.
    void defect_lookupDoesNotMatchTextWithNumber()
    {
        const Cells c{num("A1", 7), num("B1", 100), str("A2", "8"), num("B2", 200)};
        QCOMPARE(calc("VLOOKUP(\"7\",A1:B2,2,FALSE)", c), QString("#N/A"));
        QCOMPARE(calc("MATCH(8,A1:A2,0)", c), QString("#N/A"));
        QCOMPARE(calc("_xlfn.XLOOKUP(\"7\",A1:A2,B1:B2)", c), QString("#N/A"));
    }
    // A lookup value is not a criterion: only * ? ~ are special (Microsoft, VLOOKUP).
    void defect_lookupKeyWithOperatorSignIsText()
    {
        const Cells c{num("A1", 6), num("B1", 1), str("A2", ">5"), num("B2", 2)};
        QCOMPARE(calc("VLOOKUP(\">5\",A1:B2,2,FALSE)", c), QString("2"));
    }
    void defect_lookupOfEmptyTextDoesNotMatchBlankCell()
    {
        QCOMPARE(calc("VLOOKUP(\"\",A1:B2,2,FALSE)", {num("A1", 6), num("B1", 1), num("B2", 2)}), QString("#N/A"));
    }
    // Microsoft, SUMIF: the added cells start at the first cell of sum_range and have the dimensions of range. 2+4 = 6.
    void defect_sumifUsesShapeOfCriteriaRange()
    {
        const Cells c{num("A1", 1), num("A2", 2), num("A3", 3), num("C1", 1), num("C2", 2), num("C3", 4), num("D1", 70), num("D2", 80), num("D3", 90)};
        QStringList bad;
        for (const char *f : {"SUMIF(A1:A3,\">1\",C1)", "SUMIF(A1:A3,\">1\",C1:C2)", "SUMIF(A1:A3,\">1\",C1:D3)"})
            if (calc(f, c) != "6") bad << QString(f) + "=" + calc(f, c);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join("; ")));
    }
    void defect_countifAcceptsOneCell()
    {
        QCOMPARE(calc("COUNTIF(A1,1)", {num("A1", 1)}), QString("1"));
        QCOMPARE(calc("SUMIF(A1,1,B1)", {num("A1", 1), num("B1", 9)}), QString("9"));
    }
    // Microsoft, COUNTIF/COUNTIFS: a criterion that refers to an empty cell is treated as 0. No zero here.
    void defect_blankCriterionMeansZero() { QCOMPARE(calc("COUNTIF(A1:A3,B1)", {num("A1", 1), num("A3", 3)}), QString("0")); }

    // Excel converts dates and decimal commas in criteria. The engine may refuse, but 0 as "evaluated" is wrong (45292 = 2024-01-01).
    void defect_dateAndCommaCriteriaAreNotSilentlyZero()
    {
        const Cells c{num("A1", 39814), num("A2", 45292), num("B1", 1), num("B2", 2)};
        QStringList bad;
        for (const auto &x : QList<QPair<QString, QString>>{{"COUNTIF(A1:A2,\">=01.01.2020\")", "1"}, {"COUNTIF(A1:A2,\">=2020-01-01\")", "1"}, {"COUNTIF(B1:B2,\">1,5\")", "1"}}) {
            const QString g = calc(x.first, c);
            if (g != x.second && g != "<refused>") bad << x.first + "=" + g;
        }
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join("; ")));
    }
    // Microsoft, COUNTA counts error values; COUNT ignores them.
    void defect_countFunctionsAcceptErrors()
    {
        const Cells c{num("A1", 1), fml("A2", "1/0"), num("A3", 3)};
        QCOMPARE(calc("COUNTA(A1:A3)", c), QString("3"));
        QCOMPARE(calc("COUNT(A1:A3)", c), QString("2"));
    }
    // A formula that points to a blank cell returns the number 0, so it takes part in AVERAGE: (4+0)/2 = 2.
    void defect_referenceToBlankCellIsZero()
    {
        const Cells c{num("A1", 4), fml("A2", "C1")};
        QCOMPARE(calc("AVERAGE(A1:A2)", c), QString("2"));
        QCOMPARE(calc("COUNT(A2)", c), QString("1"));
        QCOMPARE(calc("ISBLANK(A2)", c), QString("FALSE"));
    }
    // Microsoft, AND/OR: text and empty cells in a reference are ignored.
    void defect_andOrIgnoreTextInReferences()
    {
        const Cells c{str("A1", "abc"), {"A2", "<c r=\"A2\" t=\"b\"><v>1</v></c>"}};
        QCOMPARE(calc("AND(A1:A2)", c), QString("TRUE"));
        QCOMPARE(calc("OR(A1:A2)", c), QString("TRUE"));
    }
    // Microsoft, SUM/COUNT/AVERAGE: numbers written as text and logical values typed as arguments are counted.
    void defect_directTextAndLogicalArgumentsCount()
    {
        QCOMPARE(calc("SUM(\"5\",15,TRUE)"), QString("21"));
        QCOMPARE(calc("AVERAGE(1,\"3\")"), QString("2"));
        QCOMPARE(calc("MAX(1,\"7\")"), QString("7"));
    }
    // Microsoft, TEXT examples. 45292 is 1 January 2024.
    void defect_textFormatsAreAppliedOrRefused()
    {
        QStringList bad;
        for (const auto &x : QList<QPair<QString, QString>>{{"TEXT(1234.567,\"#,##0.00\")", "1,234.57"}, {"TEXT(1234,\"0000000\")", "0001234"}, {"TEXT(45292,\"yyyy-mm-dd\")", "2024-01-01"}, {"TEXT(0.5,\"0.0##\")", "0.5"}, {"TEXT(12.5,\"0.00 \"\"kg\"\"\")", "12.50 kg"}}) {
            const QString g = calc(x.first);
            if (g != x.second && g != "<refused>") bad << x.first + "=" + g;
        }
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join("; ")));
    }
    // Boltzmann constant 1.380649E-23 (SI, exact) times 1E23. Values below 1E-15 are replaced with 0.
    void defect_smallConstantsAreNotZero()
    {
        QCOMPARE(calc("A1*1E23", {{"A1", "<c r=\"A1\"><v>1.380649E-23</v></c>"}}), QString("1.380649"));
        QCOMPARE(calc("1E-13=0"), QString("FALSE"));
    }
    // Microsoft, FLOOR/CEILING: number > 0 with significance < 0 is #NUM!; CEILING.MATH(-5.5,2,-1) = -6.
    void defect_floorCeilingSigns()
    {
        QCOMPARE(calc("FLOOR(2.5,-2)"), QString("#NUM!"));
        QCOMPARE(calc("CEILING(2.5,-2)"), QString("#NUM!"));
        QCOMPARE(calc("_xlfn.CEILING.MATH(-5.5,2,-1)"), QString("-6"));
    }
    // Integer arguments are truncated, not rounded.
    void defect_integerArgumentsAreTruncated()
    {
        QCOMPARE(calc("LEFT(\"abc\",1.9)"), QString("a"));
        QCOMPARE(calc("VLOOKUP(3,A1:B1,2.9,FALSE)", {num("A1", 3), num("B1", 30)}), QString("30"));
    }
    // Microsoft, XLOOKUP: without if_not_found a missing match gives #N/A.
    void defect_xlookupWithOmittedNotFoundGivesNA()
    {
        QCOMPARE(calc("_xlfn.XLOOKUP(99,A1:A2,B1:B2,,0)", {num("A1", 1), num("A2", 2), num("B1", 1), num("B2", 2)}), QString("#N/A"));
    }
    // SUM over a whole column of another sheet is valid: 1+2+3 = 6. The engine refuses, which is honest.
    void ok_wholeColumnOfAnotherSheetIsNotWrong()
    {
        const auto r = evalFile(book({{"S", data({fml("A1", "SUM(Data!B:B)", "6")}), {}, {}}, {"Data", data({num("B1", 1), num("B2", 2), num("B3", 3)}), {}, {}}}));
        const QString g = shown(r.cellsByAddress.value("S!A1"));
        QVERIFY2(g == "6" || g == "<refused>", qPrintable(g));
    }
    // B2 and B3 refer to each other and are refused. B1 = B2+1 and the SUM must be refused too, as they are for cells
    // that depend on an unsupported function; here they are computed from the old cache (or from 0) as "evaluated".
    void defect_cellsBehindCycleAreRefused()
    {
        const auto r = evalFile(oneSheet({fml("B1", "B2+1", "8"), fml("B2", "B3", "7"), fml("B3", "B2", "7"), fml("B4", "SUM(B1:B3)", "22"), fml("C1", "INDIRECT(\"D1\")", "9"), fml("C2", "C1+1", "10")})).cellsByAddress;
        QCOMPARE(shown(r.value("S!C2")), QString("<refused>"));
        QCOMPARE(shown(r.value("S!B2")), QString("<refused>"));
        QCOMPARE(shown(r.value("S!B1")), QString("<refused>"));
        QCOMPARE(shown(r.value("S!B4")), QString("<refused>"));
    }
    // ECMA-376 18.18.11: t="d" holds an ISO 8601 date. 2024-01-01 is serial 45292.
    void defect_isoDateCellIsNotTreatedAsBlank()
    {
        const QString g = calc("A1+1", {{"A1", "<c r=\"A1\" t=\"d\"><v>2024-01-01</v></c>"}});
        QVERIFY2(g == "45293" || g == "<refused>", qPrintable(g));
    }
    // ECMA-376 18.3.1.53: <is> may contain rich text runs; the text is "Cable".
    void defect_richInlineStringIsRead()
    {
        QCOMPARE(calc("A1&\"!\"", {{"A1", "<c r=\"A1\" t=\"inlineStr\"><is><r><t>Cab</t></r><r><t>le</t></r></is></c>"}}), QString("Cable!"));
    }
    // ECMA-376 18.3.1.4 and 18.3.1.73: attribute r of <row> and <c> is optional.
    void defect_cellsWithoutReferencesAreRead()
    {
        const QString f = book({{"S", "<sheetData><row><c><v>1</v></c><c><v>2</v></c><c><f>SUM(A1:B1)</f><v>3</v></c></row></sheetData>", {}, {}}});
        AiExcelWorkbookModel m;
        const bool ok = AiExcelWorkbookModel::loadFromFile(f, m);
        QVERIFY2(!ok || !m.complete || m.sheets.first().cells.size() == 3, "model is reported complete although all cells were skipped");
    }
    // A cache written by the engine itself must not be reported as stale.
    void defect_ownCacheIsNotStale()
    {
        AiExcelTargetedEditRequest q;
        AiExcelTargetedEditResult r;
        q.sourcePath = oneSheet({num("A1", 1), fml("B1", "A1/3", "0.33333333333333331")});
        q.outputPath = path();
        AiExcelCellEditOp e;
        e.sheetName = "S"; e.cellRef = "A1"; e.numberValue = 2e7;
        q.edits << e;
        QVERIFY(AiExcelFormulaEvaluator::applyTargetedEdits(q, r));
        QCOMPARE(evalFile(q.outputPath).staleCacheAddresses, QStringList());
    }
    // A column =A1+1, =A2+1 ... with 10000 rows is ordinary. 1 MB is the default thread stack on Windows.
    void defect_longDependencyChainDoesNotCrash()
    {
        const auto chain = [this](int n) {
            Cells c{num("A1", 1)};
            for (int r = 2; r <= n; ++r) c << fml(QString("A%1").arg(r), QString("A%1+1").arg(r - 1));
            return oneSheet(c);
        };
        const QString small = chain(500), f = chain(10000);
        QVERIFY2(survivesSmallStack([small] { evalFile(small); }), "control case");
        QVERIFY2(survivesSmallStack([f] { evalFile(f); }), "crash on 10000 cells");
    }
    // A damaged or hostile file must give an error, not a crash.
    void defect_deeplyNestedFormulaDoesNotCrash()
    {
        const auto nested = [this](int n) { return oneSheet({fml("A1", QString(n, '(') + "1" + QString(n, ')'))}); };
        const QString small = nested(64), f = nested(4000);
        QVERIFY2(survivesSmallStack([small] { evalFile(small); }), "control case");
        QVERIFY2(survivesSmallStack([f] { evalFile(f); }), "crash on 4000 parentheses");
    }
    // Running totals over 2000 rows: the dependency lists use linear search. Measured 11-16 s against 1.3 s for 1000 rows.
    void defect_runningTotalsAreFast()
    {
        Cells c;
        for (int r = 1; r <= 2000; ++r) c << num(QString("A%1").arg(r), r) << fml(QString("B%1").arg(r), QString("SUM($A$1:A%1)").arg(r));
        const QString f = oneSheet(c);
        QElapsedTimer t;
        t.start();
        QCOMPARE(evalFile(f).cellsByAddress.value("S!B2000").computed.numberValue, 2001000.0);
        QVERIFY2(t.elapsed() < 4000, qPrintable(QString::number(t.elapsed()) + " ms"));
    }

    // ---- Editing --------------------------------------------------------------------------------------------
    QString sharedColumn()
    {
        Cells c;
        for (int r = 1; r <= 4; ++r) {
            c << num(QString("A%1").arg(r), r);
            c << (r == 1 ? fml("B1", "A1*10", "10", " t=\"shared\" ref=\"B1:B4\" si=\"0\"") : fml(QString("B%1").arg(r), {}, QString::number(r * 10), " t=\"shared\" si=\"0\""));
        }
        return oneSheet(c << fml("B5", "SUM(B1:B4)", "100"));
    }
    // Replacing B1 must leave =A2*10 .. =A4*10 in place. The definition of the shared formula lives in B1.
    void defect_editingSharedFormulaMasterKeepsOthers()
    {
        const QString out = path();
        QVERIFY(edit(sharedColumn(), out, {{"edit_cells", QJsonArray{QJsonObject{{"cell", "B1"}, {"value", 5}}}}}).value("ok").toBool());
        QCOMPARE(formulaAt(out, "S", "B2"), QString("A2*10"));
        QCOMPARE(cell(out, "S", "B5").cachedValue, QString("95")); // 5+20+30+40
    }
    void defect_recalculateToolKeepsSharedFormulas()
    {
        AiExcelTargetedEditRequest q;
        AiExcelTargetedEditResult r;
        q.sourcePath = sharedColumn();
        q.outputPath = path();
        AiExcelCellEditOp e;
        e.sheetName = "S"; e.cellRef = "B1"; e.numberValue = 5;
        q.edits << e;
        QVERIFY(AiExcelFormulaEvaluator::applyTargetedEdits(q, r));
        QCOMPARE(formulaAt(q.outputPath, "S", "B2"), QString("A2*10"));
    }
    // The sheet name 'KM1' is not a cell reference and must not change when a shared formula is filled down. 2*2 = 4.
    void defect_sharedFormulaKeepsQuotedSheetName()
    {
        const QString f = book({{"S", data({fml("A1", "'KM1'!B1*2", "2", " t=\"shared\" ref=\"A1:A2\" si=\"0\""), fml("A2", {}, "4", " t=\"shared\" si=\"0\"")}), {}, {}},
                                {"KM1", data({num("B1", 1), num("B2", 2)}), {}, {}}, {"KM2", data({num("B2", 777)}), {}, {}}});
        QCOMPARE(formulaAt(f, "S", "A2"), QString("'KM1'!B2*2"));
        QCOMPARE(shown(evalFile(f).cellsByAddress.value("S!A2")), QString("4"));
    }
    // SUM(Data!B:B) filled one column to the right is SUM(Data!C:C). Row insertion writes the expanded text to the file.
    void defect_sharedWholeColumnFormulaMovesWithColumn()
    {
        const QString f = book({{"S", data({num("A1", 1), fml("C2", "SUM(Data!B:B)", "6", " t=\"shared\" ref=\"C2:D2\" si=\"0\""), fml("D2", {}, "60", " t=\"shared\" si=\"0\"")}), {}, {}}, {"Data", data({num("B1", 6), num("C1", 60)}), {}, {}}});
        const QString out = path();
        QVERIFY(edit(f, out, {{"insert_rows", QJsonArray{QJsonObject{{"before_row", 2}, {"rows", QJsonArray{QJsonValue(QJsonArray{"x"})}}}}}}).value("ok").toBool());
        QCOMPARE(formulaAt(out, "S", "D3"), QString("SUM(Data!C:C)"));
    }
    // {=A1:A3*10} in B1:B3; A2 becomes 100, so B2 = 1000 and SUM = 1040. Showing the old 60 as "evaluated" is wrong.
    void defect_arrayFormulaMembersAreRecalculated()
    {
        AiExcelTargetedEditRequest q;
        AiExcelTargetedEditResult r;
        q.sourcePath = oneSheet({num("A1", 1), num("A2", 2), num("A3", 3), fml("B1", "A1:A3*10", "10", " t=\"array\" ref=\"B1:B3\""), num("B2", 20), num("B3", 30), fml("B4", "SUM(B1:B3)", "60")});
        q.outputPath = path();
        AiExcelCellEditOp e;
        e.sheetName = "S"; e.cellRef = "A2"; e.numberValue = 100;
        q.edits << e;
        QVERIFY(AiExcelFormulaEvaluator::applyTargetedEdits(q, r));
        const QString g = shown(r.afterEval.cellsByAddress.value("S!B4"));
        QVERIFY2(g == "1040" || g == "<refused>", qPrintable(g));
    }
    // The tool schema declares edit_cells.value and insert_rows.rows as strings, so "150" is how a number arrives. 10+150+30 = 190.
    void defect_numericStringEditStaysNumber()
    {
        const QString f = oneSheet({num("A1", 10), num("A2", 20), num("A3", 30), fml("A4", "SUM(A1:A3)", "60")});
        const QString out = path(), out2 = path();
        const QJsonObject r = edit(f, out, {{"edit_cells", QJsonArray{QJsonObject{{"cell", "A2"}, {"value", "150"}}}}});
        QVERIFY(r.value("ok").toBool());
        QCOMPARE(cell(out, "S", "A4").cachedValue, QString("190"));
        QVERIFY(edit(f, out2, {{"insert_rows", QJsonArray{QJsonObject{{"before_row", 2}, {"rows", QJsonArray{QJsonValue(QJsonArray{"150"})}}}}}}).value("ok").toBool());
        QCOMPARE(cell(out2, "S", "A5").cachedValue, QString("210"));
    }
    // Files from the Open XML SDK use a prefix (<x:c>). A <v> without a namespace is not a cell value.
    void defect_editKeepsNamespaceOfPrefixedFiles()
    {
        AiExcelTargetedEditRequest q;
        AiExcelTargetedEditResult r;
        q.sourcePath = book({{"S", "<x:sheetData><x:row r=\"1\"><x:c r=\"A1\"><x:v>1</x:v></x:c></x:row></x:sheetData>", {}, {}}}, {}, {}, {}, {}, "x");
        q.outputPath = path();
        AiExcelCellEditOp e;
        e.sheetName = "S"; e.cellRef = "A1"; e.numberValue = 5;
        q.edits << e;
        QVERIFY(AiExcelFormulaEvaluator::applyTargetedEdits(q, r));
        QDomDocument d;
        QVERIFY(bool(d.setContent(xmlPart(q.outputPath, "xl/worksheets/sheet1.xml"), true)));
        QCOMPARE(d.elementsByTagNameNS(kMain, "v").size(), 1);
    }
    void defect_prefixedFilesAreNotReportedEmpty()
    {
        const QString f = book({{"S", "<x:sheetData><x:row r=\"1\"><x:c r=\"A1\"><x:v>1</x:v></x:c></x:row></x:sheetData>", {}, {}}}, {}, {}, {}, {}, "x");
        const QJsonObject r = AiExcelProEngine::inspectExcelStructure({{"file_path", f}});
        QVERIFY2(!r.value("ok").toBool() || r.value("result").toObject().value("sheet_count").toInt() == 1, "ok=true with 0 sheets");
    }
    // ECMA-376 CT_Workbook is a sequence in which calcPr stands before extLst.
    void defect_calcPrIsInsertedInSchemaOrder()
    {
        const QString f = book({{"S", data({num("A1", 1)}), {}, {}}}, {}, "<extLst><ext uri=\"{00000000-0000-0000-0000-000000000001}\"/></extLst>");
        const QString out = path();
        QVERIFY(edit(f, out, {{"edit_cells", QJsonArray{QJsonObject{{"cell", "A1"}, {"value", 2}}}}}).value("ok").toBool());
        const QString w = xmlPart(out, "xl/workbook.xml");
        QVERIFY(w.contains("<calcPr"));
        QVERIFY(w.indexOf("<calcPr") < w.indexOf("<extLst"));
    }
    // Excel moves cell notes with their rows. The engine leaves them (docs/GOAL_W4_S5) but does not tell the user.
    void defect_insertRowsMovesOrReportsComments()
    {
        const QList<QPair<QString, QByteArray>> extra{
            {"xl/comments1.xml", QString("<comments xmlns=\"%1\"><authors><author>a</author></authors><commentList><comment ref=\"A3\" authorId=\"0\"><text><t>note to item 3</t></text></comment></commentList></comments>").arg(kMain).toUtf8()},
            {"xl/worksheets/_rels/sheet1.xml.rels", QString("<Relationships xmlns=\"%1\"><Relationship Id=\"rId1\" Type=\"%2/comments\" Target=\"../comments1.xml\"/></Relationships>").arg(kPkgRel, kRel).toUtf8()}};
        const QString f = book({{"S", data({str("A1", "h"), str("A2", "item 2"), str("A3", "item 3")}), {}, {}}}, {}, {}, extra, "<Override PartName=\"/xl/comments1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.comments+xml\"/>");
        const QString out = path();
        const QJsonObject r = edit(f, out, {{"insert_rows", QJsonArray{QJsonObject{{"before_row", 2}, {"rows", QJsonArray{QJsonValue(QJsonArray{"new"})}}}}}});
        const bool told = !r.value("ok").toBool() || !r.value("result").toObject().value("warnings").toArray().isEmpty();
        QVERIFY2(told || xmlPart(out, "xl/comments1.xml").contains("ref=\"A4\""), "the note stays at A3, now next to item 2, without a warning");
    }
    void defect_insertRowsUpdatesLinksFromOtherSheets()
    {
        const QString f = book({{"M", data({num("A1", 1), num("A2", 2), num("A3", 3), num("A4", 4)}), {}, {}}, {"L", data({num("A1", 1)}), "<hyperlinks><hyperlink ref=\"A1\" location=\"M!A4\"/></hyperlinks>", {}}});
        const QString out = path();
        const QJsonObject r = edit(f, out, {{"insert_rows", QJsonArray{QJsonObject{{"sheet", "M"}, {"before_row", 2}, {"rows", QJsonArray{QJsonValue(QJsonArray{"new"})}}}}}});
        const bool told = !r.value("ok").toBool() || !r.value("result").toObject().value("warnings").toArray().isEmpty();
        QVERIFY(told || xmlPart(out, "xl/worksheets/sheet2.xml").contains("M!A5"));
    }

    // ---- Specification extraction ---------------------------------------------------------------------------
    // ECMA-376 18.2.19: state="visible" is the default and may be written explicitly; openpyxl always writes it.
    void defect_explicitVisibleStateIsNotHidden()
    {
        const auto r = extract({head(), {1, "Кабель", "ВВГ", "м", 100}}, " state=\"visible\"");
        QCOMPARE(qtyOf(r, "Кабель"), 100.0);
    }
    // "всего" in a remark or "Total" in a product name does not make the row a total.
    void defect_wordTotalInRemarkKeepsItem()
    {
        const auto r = extract({head(), {1, "Клапан", "К1", "шт", 3, "всего на объект"}, {2, "Датчик Total Pressure", "TP", "шт", 4}});
        QCOMPARE(qtyOf(r, "Клапан"), 3.0);
        QCOMPARE(qtyOf(r, "Датчик Total Pressure"), 4.0);
    }
    // The first item contains "оборудование" and the unit "ед.", which are also header words.
    void defect_firstItemIsNotTakenForHeader()
    {
        const auto r = extract({head(), {1, "Оборудование вентиляционное", "ВР-80", "ед.", 2}, {2, "Кабель", "ВВГ", "м", 50}});
        QCOMPARE(qtyOf(r, "Оборудование вентиляционное"), 2.0);
    }
    void defect_quantityWithoutNameIsReported()
    {
        const auto r = extract({{"Код", "Наименование", "Ед. изм.", "Кол-во"}, {"A-1", QVariant(), "шт", 7}, {"A-2", "Лоток", "м", 5}});
        QVERIFY2(!r.complete || r.items.size() + r.uncertainItems.size() == 2, "7 pieces of A-1 disappeared, complete=true");
    }
    // A bill of works uses the column "Объем". Not reading it is acceptable, complete=true with 0 items is not.
    void defect_unreadTableIsNotComplete()
    {
        const auto r = extract({{"№ п/п", "Наименование работ", "Ед. изм.", "Объем"}, {1, "Штукатурка", "м2", 120.5}});
        QVERIFY(!r.complete || qtyOf(r, "Штукатурка") == 120.5);
    }
    void defect_massColumnIsNotUnit()
    {
        const auto r = extract({{"Поз.", "Наименование", "Кол.", "Масса единицы, кг"}, {1, "Балка", 2, 12.5}});
        QCOMPARE(r.items.size(), 1);
        QVERIFY2(r.items.first().unit != "12.5", "the unit of measure is 12.5");
    }

    // ---- Merging specifications -----------------------------------------------------------------------------
    void defect_mergeReadsAllSheets()
    {
        const Merged m = merge(book({{"ЭОМ", data(grid({head(), {1, "Кабель", "ВВГ", "м", 100}})), {}, {}}, {"ОВ", data(grid({head(), {1, "Клапан", "К1", "шт", 7}})), {}, {}}}));
        QVERIFY2(m.warned || mergedQty(m, "Клапан") == "7", qPrintable(m.text));
    }
    void defect_mergeKeepsTextQuantities()
    {
        const Merged m = merge(oneSheet(grid({head(), {1, "Кабель", "ВВГ", "м", "12,5"}, {2, "Труба", "Т", "м", "1 250"}})));
        QVERIFY2(m.warned || (mergedQty(m, "Кабель") == "12.5" && mergedQty(m, "Труба") == "1250"), qPrintable(m.text));
    }
    void defect_mergeKeepsUncalculatedFormulas()
    {
        const Merged m = merge(oneSheet(grid({head(), {1, "Кабель", "ВВГ", "м", "=50+50"}})));
        QVERIFY2(m.warned || mergedQty(m, "Кабель") == "100", qPrintable(m.text));
    }
    // 100 m of 3x1.5 and 50 m of 5x16 are different products, not 150 m of one.
    void defect_mergeKeepsDifferentMarksApart()
    {
        const Merged m = merge(oneSheet(grid({head(), {1, "Кабель силовой", "ВВГ 3х1.5", "м", 100}, {2, "Кабель силовой", "ВВГ 5х16", "м", 50}})));
        QVERIFY2(mergedQty(m, "Кабель силовой") != "150", qPrintable(m.text));
    }
    void defect_mergeTakesNameNotPosition()
    {
        const Merged m = merge(oneSheet(grid({{"Позиция", "Наименование", "Ед. изм.", "Кол-во"}, {1, "Кабель", "м", 100}})));
        QCOMPARE(mergedQty(m, "Кабель"), QString("100"));
    }
    // An empty header gets the generated name "Кол.1", which is then taken for the quantity column.
    void defect_mergeWithEmptyHeaderTakesQuantity()
    {
        const Merged m = merge(oneSheet(grid({{QVariant(), "Наименование", "Ед. изм.", "Кол-во"}, {1, "Кабель", "м", 100}})));
        QCOMPARE(mergedQty(m, "Кабель"), QString("100"));
    }
    void defect_mergeSkipsRowsAboveHeader()
    {
        const Merged m = merge(oneSheet(grid({{"Объект:", "ЖК Север"}, head(), {1, "Кабель", "ВВГ", "м", 100}})));
        QCOMPARE(mergedQty(m, "Кабель"), QString("100"));
        // The summary has its own header row with this word; the header of the source must not add a second one.
        QCOMPARE(m.text.count("|Наименование|"), 1);
    }
    void defect_mergeKeepsItemWithWordTotalInRemark()
    {
        const Merged m = merge(oneSheet(grid({head(), {1, "Клапан", "К1", "шт", 3, "всего на объект"}})));
        QCOMPARE(mergedQty(m, "Клапан"), QString("3"));
    }
    // 100 m at 50 per metre cost 5000. The unit price 50 is taken as the sum.
    void defect_mergeSumsTotalCostNotUnitPrice()
    {
        const Merged m = merge(oneSheet(grid({{"Поз.", "Наименование", "Ед. изм.", "Кол-во", "Стоимость ед.", "Стоимость всего"}, {1, "Кабель", "м", 100, 50, 5000}})));
        for (const QStringList &l : m.rows) if (l.value(1) == "Кабель") QCOMPARE(l.value(4), QString("5000"));
    }
    // Extraction skips hidden sheets and rows (docs/EXCEL_SPEC_READER.md); merging sums the hidden draft instead.
    void defect_mergeDoesNotUseHiddenSheet()
    {
        const Merged m = merge(book({{"old", data(grid({head(), {1, "Черновик", "", "шт", 99}})), {}, " state=\"hidden\""}, {"S", data(grid({head(), {1, "Насос", "Н", "шт", 2}})), {}, {}}}));
        QVERIFY2(m.warned || (mergedQty(m, "Черновик") == "<absent>" && mergedQty(m, "Насос") == "2"), qPrintable(m.text));
    }

    // ---- Building and audit ---------------------------------------------------------------------------------
    QString buildRow(const QJsonArray &row)
    {
        const QString out = path();
        return AiExcelProEngine::buildExcelPro({{"output_path", out}, {"headers", QJsonArray{"a", "b", "c"}}, {"rows", QJsonArray{row}}}).value("ok").toBool() ? out : QString();
    }
    // Positions 1.1 and 1.10 are different lines of a specification.
    void defect_buildKeepsPositionNumbers()
    {
        const QString f = buildRow({"1.1", "1.10", "x"});
        QVERIFY(!f.isEmpty());
        QVERIFY2(cell(f, "Спецификация", "A2").cachedValue != cell(f, "Спецификация", "B2").cachedValue, "both positions are the number 1.1");
    }
    void defect_buildKeepsCodes()
    {
        const QString f = buildRow({"40702810900000000001", "12E3", "x"});
        QVERIFY(!f.isEmpty());
        QCOMPARE(cell(f, "Спецификация", "A2").cachedValue, QString("40702810900000000001"));
        QCOMPARE(cell(f, "Спецификация", "B2").cachedValue, QString("12E3"));
    }
    void defect_buildKeepsBooleans()
    {
        const QString f = buildRow({true, "x", "y"});
        QVERIFY(!f.isEmpty());
        QVERIFY2(!cell(f, "Спецификация", "A2").cachedValue.isEmpty(), "true became an empty cell");
    }
    // "inf" and "nan" are texts; <v>inf</v> is not xsd:double as Excel reads it and control characters are not XML 1.0.
    void defect_buildWritesReadableFile()
    {
        const QString f = buildRow({"nan", "inf", "x"});
        QVERIFY(!xmlPart(f, "xl/worksheets/sheet1.xml").contains(QRegularExpression("<v>(nan|inf)</v>")));
        QDomDocument d;
        QVERIFY(!xmlPart(buildRow({QString("a") + QChar(0x0B) + "b", "x", "y"}), "xl/worksheets/sheet1.xml").contains(QChar(0x0B)));
    }
    // The tool description promises "inconsistent column formulas". Row 4 multiplies by the price of row 5.
    void defect_auditFindsInconsistentFormula()
    {
        QList<QVariantList> rows{{"n", "q", "p", "s"}};
        for (int r = 2; r <= 8; ++r) rows << QVariantList{QString("i"), r, 10, r == 4 ? QString("=B4*C5") : QString("=B%1*C%1").arg(r)};
        const QJsonObject r = AiExcelProEngine::auditExcelFormulas({{"file_path", oneSheet(grid(rows))}}).value("result").toObject();
        QCOMPARE(r.value("formulas_checked").toInt(), 7);
        QVERIFY2(!r.value("issues").toArray().isEmpty(), "status ok, no issues");
    }

    // ---- Verified as correct --------------------------------------------------------------------------------
    void ok_formulaValues()
    {
        // Mostly the examples from Microsoft's function pages, the rest by hand.
        const Cells c{num("A1", 1), num("A2", 2), num("A3", 3), str("A5", "abc"), str("B1", "Кабель ВВГ"), str("B2", "кабель NYM"), str("B3", "Труба"), num("C1", 1), num("C2", 2), num("C3", 4), fml("C4", "1/0"),
                      num("E1", 1), str("F1", "one"), num("E2", 3), str("F2", "three"), num("E3", 5), str("F3", "five")};
        QStringList bad;
        const QList<QPair<QString, QString>> t{
            {"-2^2", "4"}, {"0-2^2", "-4"}, {"2^-1", "0.5"}, {"200*10%", "20"}, {"8/2/2", "2"}, {"5--3", "8"}, {"1+2&\"a\"", "3a"}, {"\"abc\"=\"ABC\"", "TRUE"}, {"A4=0", "TRUE"}, {"A4=\"\"", "TRUE"}, {"\"5\"+1", "6"}, {"A5+1", "#VALUE!"}, {"0.1+0.2=0.3", "TRUE"},
            {"SUM(A1:A5)", "6"}, {"COUNTA(A1:A5)", "4"}, {"PRODUCT(A1:A3)", "6"}, {"SUM(A1,,A3)", "4"}, {"ROUND(2.5,0)", "3"}, {"ROUND(-2.5,0)", "-3"}, {"ROUND(-1.475,2)", "-1.48"}, {"ROUND(626.3,-3)", "1000"}, {"ROUND(-50.55,-2)", "-100"}, {"ROUND(1.005,2)", "1.01"}, {"ROUNDUP(31415.92654,-2)", "31500"},
            {"INT(-8.9)", "-9"}, {"TRUNC(-8.9)", "-8"}, {"MROUND(1.3,0.2)", "1.4"}, {"MROUND(5,-2)", "#NUM!"}, {"CEILING(-2.5,-2)", "-4"}, {"CEILING(-2.5,2)", "-2"}, {"FLOOR(-2.5,-2)", "-2"}, {"MOD(-3,2)", "1"}, {"MOD(3,-2)", "-1"}, {"MOD(3,0)", "#DIV/0!"}, {"SQRT(-16)", "#NUM!"},
            {"IF(1>2,1)", "FALSE"}, {"IFERROR(C4,\"e\")", "e"}, {"C4+1", "#DIV/0!"}, {"COUNTIF(B1:B3,\"кабель*\")", "2"}, {"COUNTIF(B1:B3,\"Тру?а\")", "1"}, {"COUNTIF(A1:A3,\"<>2\")", "2"}, {"SUMIF(B1:B3,\"кабель*\",C1:C3)", "3"}, {"SUMIFS(C1:C3,A1:A3,\">1\",A1:A3,\"<3\")", "2"}, {"SUMPRODUCT((A1:A3>1)*C1:C3)", "6"}, {"SUMPRODUCT(A1:A3,C1:C2)", "#VALUE!"},
            {"VLOOKUP(3,E1:F3,2,FALSE)", "three"}, {"VLOOKUP(4,E1:F3,2,TRUE)", "three"}, {"VLOOKUP(0,E1:F3,2)", "#N/A"}, {"MATCH(4,E1:E3)", "2"}, {"INDEX(E1:F3,3,2)", "five"}, {"_xlfn.XLOOKUP(4,E1:E3,F1:F3,\"none\",-1)", "three"}, {"TEXT(0.285,\"0.0%\")", "28.5%"}, {"TRIM(\"  a   b \")", "a b"}, {"MID(\"abcdef\",2,3)", "bcd"}, {"SUBTOTAL(9,A1:A3)", "6"}};
        for (const auto &x : t) { const QString g = calc(x.first, c); if (g != x.second) bad << x.first + "=" + g + " expected " + x.second; }
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join("; ")));
    }
    // 600 random formulas; expected values are written by excel_formula_reference.py, which follows Microsoft's
    // function pages. AICORE_EXCEL_CASES names a larger file made by the same script.
    void ok_randomFormulasMatchReference()
    {
        const QString other = qEnvironmentVariable("AICORE_EXCEL_CASES");
        QFile file(other.isEmpty() ? QFINDTESTDATA("excel_formula_cases.json") : other);
        QVERIFY2(file.open(QIODevice::ReadOnly), "excel_formula_cases.json is missing");
        QStringList bad;
        int checked = 0;
        for (const QJsonValue &b : QJsonDocument::fromJson(file.readAll()).array()) {
            Cells cells;
            const QJsonObject grid = b.toObject().value("cells").toObject();
            for (auto it = grid.begin(); it != grid.end(); ++it) {
                const QJsonValue v = it.value();
                if (v.isDouble()) cells << num(it.key(), v.toDouble());
                else if (v.isBool()) cells << QPair<QString, QString>{it.key(), QStringLiteral("<c r=\"%1\" t=\"b\"><v>%2</v></c>").arg(it.key()).arg(int(v.toBool()))};
                else if (v.isObject()) cells << QPair<QString, QString>{it.key(), QStringLiteral("<c r=\"%1\" t=\"e\"><v>%2</v></c>").arg(it.key(), v.toObject().value("error").toString())};
                else if (v.toString().isEmpty()) cells << fml(it.key(), "\"\"");
                else cells << str(it.key(), v.toString());
            }
            const QJsonArray cases = b.toObject().value("cases").toArray();
            for (int i = 0; i < cases.size(); ++i) cells << fml(QString("Z%1").arg(100 + i), cases.at(i).toArray().at(0).toString());
            const auto results = evalFile(oneSheet(cells)).cellsByAddress;
            for (int i = 0; i < cases.size(); ++i) {
                const QJsonValue want = cases.at(i).toArray().at(1);
                const AiExcelEvalCellResult got = results.value(QString("S!Z%1").arg(100 + i));
                ++checked;
                bool same = false;
                if (want.isDouble()) {
                    const double a = want.toDouble(), x = got.computed.numberValue;
                    same = got.computed.kind == AiExcelEvalValue::Kind::Number && qAbs(a - x) <= 1e-9 * qMax(1.0, qMax(qAbs(a), qAbs(x)));
                } else if (want.isBool()) {
                    same = got.computed.kind == AiExcelEvalValue::Kind::Bool && got.computed.boolValue == want.toBool();
                } else if (want.isObject()) {
                    same = got.computed.kind == AiExcelEvalValue::Kind::Error && got.computed.errorCode == want.toObject().value("error").toString();
                } else {
                    same = want.toString() == "?" ? got.computed.kind == AiExcelEvalValue::Kind::Unknown
                                                  : got.computed.kind == AiExcelEvalValue::Kind::String && got.computed.stringValue == want.toString();
                }
                if (!same) bad << QString("%1 = %2 %3, expected %4").arg(cases.at(i).toArray().at(0).toString(), shown(got), got.reason, QString::fromUtf8(QJsonDocument(QJsonArray{want}).toJson(QJsonDocument::Compact)));
            }
        }
        QVERIFY(checked >= 600);
        QVERIFY2(bad.isEmpty(), qPrintable(QString("%1 of %2 differ\n").arg(bad.size()).arg(checked) + bad.mid(0, 60).join('\n')));
    }
    // No row of a specification may disappear silently: every non-empty row is an item, an uncertain item or a
    // reported skipped row, ordinary quantities are read exactly, and `complete` is false when data was not read.
    void ok_noRowIsLostInRandomLayouts()
    {
        const int layouts = qEnvironmentVariableIntValue("AICORE_EXCEL_LAYOUTS") > 0 ? qEnvironmentVariableIntValue("AICORE_EXCEL_LAYOUTS") : 300;
        QStringList bad;
        const int only = qEnvironmentVariableIntValue("AICORE_EXCEL_LAYOUT"); // prints one layout
        for (int seed = only ? only : 1; seed <= (only ? only : layouts); ++seed) {
            QRandomGenerator rnd(seed);
            const auto any = [&](const QStringList &l) { return l.at(rnd.bounded(int(l.size()))); };
            const auto chance = [&](int percent) { return rnd.bounded(100) < percent; };
            QMap<int, QMap<int, QString>> xml;
            QMap<int, QString> expected; // row -> "item:qty", "uncertain", "total", "other"
            QStringList merges;
            QSet<int> hidden;
            const auto put = [&](int r, int c, const QVariant &v) {
                const QString ref = QChar('A' + c) + QString::number(r);
                const auto cell = v.typeId() == QMetaType::QString ? str(ref, v.toString()) : num(ref, v.toDouble());
                xml[r].insert(c, cell.second);
            };
            int row = 1;
            for (int k = rnd.bounded(4); k > 0; --k) {
                if (chance(70)) { put(row, rnd.bounded(3), any({"Объект: школа на 550 мест", "Ведомость материалов", "Стадия Р", "Составил: Иванов И.И.", "Количество листов в комплекте см. содержание"})); expected[row] = "other"; }
                ++row;
            }
            int serial = 0;
            for (int table = 1 + rnd.bounded(3); table > 0; --table) {
                // Header: any column order, one or two rows, units in the header, a row of column numbers.
                QStringList roles{"name", "qty"};
                for (const char *extra : {"pos", "mark", "unit", "mass", "note"}) if (chance(60)) roles.append(extra);
                std::shuffle(roles.begin(), roles.end(), rnd);
                if (roles.removeOne("note")) roles.append("note"); // remarks stand last
                const int shift = rnd.bounded(2);
                const bool twoRows = chance(30), unitInHeader = !roles.contains("unit") && chance(50);
                const QHash<QString, QStringList> words{
                    {"name", {"Наименование", "Наименование и техническая характеристика", "Наименование работ", "Name"}},
                    {"qty", unitInHeader ? QStringList{"Кол-во, шт", "Количество, м"} : QStringList{"Кол-во", "Количество", "Кол.", "Qty"}},
                    {"pos", {"Поз.", "№ п/п", "№"}}, {"mark", {"Тип, марка", "Марка", "Обозначение"}}, {"unit", {"Ед. изм.", "Единица измерения", "Ед."}},
                    {"mass", {"Масса 1 ед., кг", "Масса, кг"}}, {"note", {"Примечание", "Прим."}}};
                for (int c = 0; c < roles.size(); ++c) {
                    put(row, c + shift, any(words.value(roles.at(c))));
                    if (twoRows) merges << QString("%1%2:%1%3").arg(QChar('A' + c + shift)).arg(row).arg(row + 1);
                }
                expected[row] = "other";
                row += twoRows ? 2 : 1;
                if (chance(25)) {
                    for (int c = 0; c < roles.size(); ++c) put(row, c + shift, c + 1);
                    expected[row++] = "other";
                }
                const auto at = [&](const QString &role) { return int(roles.indexOf(role)) + shift; };
                const bool commas = chance(50);
                for (int k = 2 + rnd.bounded(9); k > 0; --k) {
                    const int what = rnd.bounded(100);
                    if (what < 8) { put(row, at("name"), any({"Раздел: вентиляция", "Электрооборудование", "Крепёж"})); expected[row++] = "other"; continue; }
                    if (what < 13 && serial > 0) { ++row; continue; }
                    ++serial;
                    const double value = chance(50) ? 1 + rnd.bounded(500) : (1 + rnd.bounded(99999)) / 10.0;
                    if (what < 22) {
                        put(row, at("name"), any({"Итого", "Итого по разделу", "Всего:", "ИТОГО"}));
                        put(row, at("qty"), value);
                        expected[row++] = "total";
                        continue;
                    }
                    if (what > 25) put(row, at("name"), QString("Изделие %1").arg(serial));
                    if (roles.contains("pos")) put(row, at("pos"), chance(50) ? QVariant(serial) : QVariant(QString("1.%1").arg(serial)));
                    const bool marked = roles.contains("mark") && chance(70);
                    if (marked) put(row, at("mark"), any({"М-1", "М-1", "ВВГ 3х1,5", "ГОСТ 10704-91"}));
                    if (roles.contains("unit") && chance(85)) put(row, at("unit"), any({"шт", "м", "кг", "м2", "компл."}));
                    if (roles.contains("mass")) put(row, at("mass"), value / 7);
                    if (roles.contains("note") && chance(30)) put(row, at("note"), any({"в том числе запас", "всего по проекту 5", "учтено в разделе ОВ, итого см. лист 3"}));
                    const bool named = what > 25 || marked; // a mark names an item as well
                    const QString ref = QChar('A' + at("qty")) + QString::number(row);
                    const QString exact = QString::number(value, 'g', 15);
                    QString text = exact;
                    if (commas) text.replace('.', ',');
                    const int form = rnd.bounded(100);
                    QString kind = named ? "item:" + exact : QString("uncertain");
                    if (form < 45) put(row, at("qty"), value);
                    else if (form < 60) put(row, at("qty"), text);
                    else if (form < 68) { put(row, at("qty"), QString("%1%2%3").arg(1 + rnd.bounded(9)).arg(chance(50) ? QChar(' ') : QChar(0x00A0)).arg(100 + rnd.bounded(900))); if (named) kind = "spaced"; }
                    else if (form < 78) xml[row].insert(at("qty"), fml(ref, exact + "*1", exact).second);
                    else if (form < 84) { xml[row].insert(at("qty"), fml(ref, exact + "*1").second); kind = "uncertain"; }
                    else if (form < 90) { const QString words = any({"по проекту", "см. прим.", "2 шт + 3 м"}); put(row, at("qty"), words); kind = named || words.startsWith('2') ? "uncertain" : "reported"; }
                    else if (form < 94) { put(row, at("qty"), "#REF!"); xml[row][at("qty")] = QString("<c r=\"%1\" t=\"e\"><v>#REF!</v></c>").arg(ref); kind = "uncertain"; }
                    else kind = "reported"; // no quantity at all
                    if (chance(5)) { hidden.insert(row); kind = "hidden"; }
                    if (xml.contains(row)) expected[row] = kind; // a row can end up without cells
                    ++row;
                }
                if (chance(60)) ++row;
                if (chance(20)) { put(row, 1, "Примечание: размеры уточнить по месту"); expected[row++] = "other"; }
            }
            QString body = "<sheetData>";
            for (auto it = xml.cbegin(); it != xml.cend(); ++it) body += QString("<row r=\"%1\"%2>").arg(it.key()).arg(hidden.contains(it.key()) ? " hidden=\"1\"" : "") + it.value().values().join(QString()) + "</row>";
            QString tail;
            for (const QString &m : merges) tail += QString("<mergeCell ref=\"%1\"/>").arg(m);
            if (!tail.isEmpty()) tail = "<mergeCells>" + tail + "</mergeCells>";
            const QString file = book({{"ОВ", body + "</sheetData>", tail, {}}});
            AiExcelSpecExtractResult x;
            QString err;
            if (!AiExcelProEngine::extractSpecificationItems(file, {}, x, &err)) { bad << QString("%1: %2").arg(seed).arg(err); continue; }
            QMap<int, QStringList> got;
            for (const AiExcelSpecItem &i : x.items) got[i.row] << "item:" + QString::number(i.qty, 'g', 15);
            for (const AiExcelSpecItem &i : x.uncertainItems) got[i.row] << "uncertain";
            for (const AiExcelSpecSkippedRow &s : x.skippedRows) got[s.row] << s.reason;
            if (only) {
                for (auto it = xml.cbegin(); it != xml.cend(); ++it) {
                    QString line = QString::number(it.key()) + ": ";
                    for (auto c = it.value().cbegin(); c != it.value().cend(); ++c) line += QChar('A' + c.key()) + QString("=") + QString(c.value()).remove(QRegularExpression("<[^>]*>")) + " | ";
                    qInfo().noquote() << line << got.value(it.key());
                }
                qInfo().noquote() << merges.join(' ') << x.warnings;
            }
            bool unread = false;
            for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
                const QStringList g = got.value(it.key());
                const QString want = it.value();
                bool ok = g.size() == 1;
                if (ok && want.startsWith("item:")) ok = g.first() == want;
                if (ok && want == "spaced") ok = g.first().startsWith("item:");
                if (ok && (want == "uncertain" || want == "hidden" || want == "total")) ok = g.first() == want;
                if (ok && want == "other") ok = !g.first().startsWith("item:");
                if (ok && want == "reported") ok = !g.first().startsWith("item:");
                unread = unread || g.contains("no_table");
                if (!ok) bad << QString("layout %1 row %2: %3, expected %4 | %5").arg(seed).arg(it.key()).arg(g.join('+'), want, QString(xml.value(it.key()).values().join(' ')).remove(QRegularExpression("<[^>]*>")).simplified());
            }
            for (int r : got.keys()) if (!expected.contains(r)) bad << QString("layout %1: blank row %2 is %3").arg(seed).arg(r).arg(got.value(r).join('+'));
            if (unread && x.complete) bad << QString("layout %1: unread table, but complete").arg(seed);
            if (bad.size() > 60) break;
        }
        QVERIFY2(bad.isEmpty(), qPrintable(QString("%1 problems\n").arg(bad.size()) + bad.mid(0, 40).join('\n')));
    }
    // Used by excel_edit_safety.py: runs the listed engine calls and writes their results. Does nothing otherwise.
    void ok_jobsOfExternalScript()
    {
        QFile jobs(qEnvironmentVariable("AICORE_EXCEL_JOBS"));
        if (jobs.fileName().isEmpty()) return;
        QVERIFY(jobs.open(QIODevice::ReadOnly));
        QJsonArray results;
        for (const QJsonValue &v : QJsonDocument::fromJson(jobs.readAll()).array()) {
            const QString tool = v.toObject().value("tool").toString();
            const QJsonObject args = v.toObject().value("args").toObject();
            QJsonObject r;
            if (tool == "edit") r = AiCadOfficeEngine::editExcelDocument(args);
            if (tool == "build") r = AiExcelProEngine::buildExcelPro(args);
            if (tool == "merge") r = AiExcelProEngine::mergeExcelSpecs(args);
            if (tool == "evaluate") r = evalFile(args.value("file_path").toString()).toJson();
            if (tool == "extract") {
                AiExcelSpecExtractResult x;
                QString err;
                AiExcelProEngine::extractSpecificationItems(args.value("file_path").toString(), args, x, &err);
                QJsonArray rows;
                const auto add = [&](const QString &kind, const QString &sheet, int row, const QString &name, const QString &unit, const QJsonValue &qty) {
                    rows.append(QJsonObject{{"kind", kind}, {"sheet", sheet}, {"row", row}, {"name", name}, {"unit", unit}, {"qty", qty}});
                };
                for (const AiExcelSpecItem &i : x.items) add("item", i.sheet, i.row, i.name, i.unit, i.qty);
                for (const AiExcelSpecItem &i : x.uncertainItems) add("uncertain", i.sheet, i.row, i.name, i.unit, i.qty);
                for (const AiExcelSpecSkippedRow &i : x.skippedRows) add(i.reason, i.sheet, i.row, i.text, {}, {});
                r = {{"ok", err.isEmpty()}, {"error", err}, {"complete", x.complete}, {"rows", rows}, {"warnings", QJsonArray::fromStringList(x.warnings)}};
            }
            results.append(r);
        }
        QFile out(jobs.fileName() + ".out");
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(QJsonDocument(results).toJson(QJsonDocument::Compact));
    }
    void ok_namesSheetsAndCycles()
    {
        const QString names = "<definedNames><definedName name=\"НДС\">0.2</definedName><definedName name=\"Rate\">'Лист 2'!$A$1</definedName><definedName name=\"Rate\" localSheetId=\"1\">'2024'!$A$1</definedName></definedNames>";
        const QString f = book({{"S", data({fml("A1", "НДС*100"), fml("A2", "Rate"), fml("A3", "'лист 2'!A1+'2024'!A1"), fml("A4", "SUM('Лист 2:2024'!A1)"), fml("A5", "A6"), fml("A6", "A5"), fml("A8", "INDIRECT(\"A1\")")}), {}, {}}, {"Лист 2", data({num("A1", 50), fml("B1", "Rate")}), {}, {}}, {"2024", data({num("A1", 500)}), {}, {}}}, names);
        const auto r = evalFile(f).cellsByAddress;
        QCOMPARE(shown(r.value("S!A1")), QString("20"));
        QCOMPARE(shown(r.value("S!A2")), QString("50"));
        QCOMPARE(shown(r.value("Лист 2!B1")), QString("500"));
        QCOMPARE(shown(r.value("S!A3")), QString("550"));
        QCOMPARE(shown(r.value("S!A4")), QString("550"));
        for (const char *a : {"S!A5", "S!A6", "S!A8"}) QCOMPARE(shown(r.value(a)), QString("<refused>"));
    }
    // References after inserting two rows before row 3 and after deleting row 3, by Excel's rules.
    void ok_rowInsertAndDeleteMoveReferences()
    {
        const QString tail = "<mergeCells count=\"1\"><mergeCell ref=\"A6:B7\"/></mergeCells><conditionalFormatting sqref=\"B2:B4\"><cfRule type=\"expression\" priority=\"1\"><formula>$B$4&gt;1</formula></cfRule></conditionalFormatting><dataValidations count=\"1\"><dataValidation type=\"list\" sqref=\"A2:A4\"><formula1>$C$2:$C$4</formula1></dataValidation></dataValidations>";
        const QString f = book({{"Main sheet", data({num("B1", 1), num("B2", 2), num("B3", 3), num("B4", 4), fml("B5", "SUM(B1:B4)&\"B4\"", "10B4"), fml("C1", "$B$4+B$2")}), tail, {}}, {"Other", data({fml("A1", "SUM('Main sheet'!B2:B4)"), fml("A2", "B4")}), {}, {}}},
                               "<definedNames><definedName name=\"_xlnm.Print_Area\" localSheetId=\"0\">'Main sheet'!$A$1:$B$5</definedName><definedName name=\"Tot\">'Main sheet'!$B$5</definedName></definedNames>");
        const QString i = path(), d = path();
        QVERIFY(edit(f, i, {{"insert_rows", QJsonArray{QJsonObject{{"before_row", 3}, {"rows", QJsonArray{QJsonArray{"", 100}, QJsonArray{"", 200}}}}}}}).value("ok").toBool());
        QCOMPARE(formulaAt(i, "Main sheet", "B7"), QString("SUM(B1:B6)&\"B4\""));
        QCOMPARE(cell(i, "Main sheet", "B7").cachedValue, QString("310B4"));
        QCOMPARE(formulaAt(i, "Main sheet", "C1"), QString("$B$6+B$2"));
        QCOMPARE(formulaAt(i, "Other", "A1"), QString("SUM('Main sheet'!B2:B6)"));
        QCOMPARE(formulaAt(i, "Other", "A2"), QString("B4"));
        const QString x = xmlPart(i, "xl/worksheets/sheet1.xml"), w = xmlPart(i, "xl/workbook.xml");
        for (const char *s : {"ref=\"A8:B9\"", "sqref=\"B2:B6\"", "$B$6", "sqref=\"A2:A6\"", "$C$2:$C$6"}) QVERIFY2(x.contains(s), s);
        QVERIFY(w.contains("'Main sheet'!$A$1:$B$7") && w.contains("'Main sheet'!$B$7<"));
        QVERIFY(edit(f, d, {{"delete_rows", QJsonArray{QJsonObject{{"start_row", 3}}}}}).value("ok").toBool());
        QCOMPARE(formulaAt(d, "Main sheet", "B4"), QString("SUM(B1:B3)&\"B4\""));
        QCOMPARE(cell(d, "Main sheet", "B4").cachedValue, QString("7B4"));
        QVERIFY(xmlPart(d, "xl/worksheets/sheet1.xml").contains("ref=\"A5:B6\""));
        QVERIFY(xmlPart(d, "xl/workbook.xml").contains("'Main sheet'!$A$1:$B$4"));
    }
    void ok_deletedReferenceBecomesRefError()
    {
        const QString out = path();
        QVERIFY(edit(oneSheet({num("A1", 1), num("A2", 2), num("A3", 3), fml("B1", "A2+1", "3")}), out, {{"delete_rows", QJsonArray{QJsonObject{{"start_row", 2}}}}}).value("ok").toBool());
        QCOMPARE(formulaAt(out, "S", "B1"), QString("#REF!+1"));
    }
    void ok_untouchedPartsStayByteIdentical()
    {
        const QByteArray blob("<custom>  keep &amp; me </custom>");
        const QString f = book({{"S", data({num("A1", 1)}), {}, {}}, {"T", data({num("A1", 7)}), {}, {}}}, {}, {}, {{"customXml/item1.xml", blob}});
        const QString out = path();
        QVERIFY(edit(f, out, {{"edit_cells", QJsonArray{QJsonObject{{"cell", "A1"}, {"value", 2}}}}}).value("ok").toBool());
        QCOMPARE(xmlPart(out, "customXml/item1.xml"), QString::fromUtf8(blob));
        QCOMPARE(xmlPart(out, "xl/worksheets/sheet2.xml"), xmlPart(f, "xl/worksheets/sheet2.xml"));
    }
    void ok_extractionOfPlainTable()
    {
        const auto r = extract({head(), {QVariant(), "Щит ЩР-1"}, {1, "Кабель", "ВВГ 3х1.5", "м", "1 250,5"}, {2, "Кабель", "ВВГ 3х2.5", "м", 50}, {3, "Лоток", "Л", "м", "10-12"}, {4, "Труба", "Т", "м", "=2+3"}, {QVariant(), "Итого", QVariant(), QVariant(), 1300.5}});
        QCOMPARE(r.items.size(), 2);
        QCOMPARE(qtyOf(r, "Кабель"), 1300.5);
        QCOMPARE(r.items.first().mark, QString("ВВГ 3х1.5"));
        QCOMPARE(r.uncertainItems.size(), 2);
        QCOMPARE(r.totalTotalsRowsSkipped, 1);
    }
    void ok_mergeOfPlainTables()
    {
        const Merged m = merge(oneSheet(grid({head(), {1, "Кабель", "ВВГ", "м", 100}, {2, "Лоток", "Л1", "м", 5}})));
        QCOMPARE(mergedQty(m, "Кабель"), QString("100"));
        QCOMPARE(mergedQty(m, "Лоток"), QString("15"));
        QCOMPARE(mergedQty(m, "ИТОГО:"), QString("115"));
    }
    void ok_buildCalculatesFormulas()
    {
        const QString out = path();
        QVERIFY(AiExcelProEngine::buildExcelPro({{"output_path", out}, {"headers", QJsonArray{"q", "s"}}, {"rows", QJsonArray{QJsonArray{10, "=A2*2"}, QJsonArray{20, "=A3*2"}}}, {"totals_row", QJsonArray{"Итого", "=SUM(B2:B3)"}}}).value("ok").toBool());
        QCOMPARE(cell(out, "Спецификация", "B4").cachedValue, QString("60"));
    }
};

QTEST_GUILESS_MAIN(TstAuditExcel)
#include "tst_AuditExcel.moc"
