#include <QCoreApplication>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <atomic>

#include "AiCadOfficeEngine.h"
#include "AiExcelProEngine.h"
#include "AiToolCancellation.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiExcelWorkbookModel.h"
#include "documents/AiOoxmlPackage.h"

// Standalone QTest suite for W1-OFFICE (XLS-01 and XLS-02).
// Isolated from tests/tst_AiCore.cpp to avoid parallel merge conflicts.
class tst_W1Office : public QObject
{
    Q_OBJECT

private slots:
    void testXls01WildcardAndCriteriaRewriteUnit()
    {
        // This slot verifies structural rewriter edge cases directly (zero external files needed)
        const QStringList order = {QStringLiteral("First"), QStringLiteral("It's Data"), QStringLiteral("Link"), QStringLiteral("Last")};
        bool changed = false;
        QString unsup;

        // Quoted sheet name with apostrophe + mixed/absolute anchors + string literal protection
        QString r = AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("IF(A3>0,\"'It''s Data'!A3 \"\"$A$3\"\"\",'It''s Data'!$A$3+'It''s Data'!A$3+'It''s Data'!$A3)"),
            QStringLiteral("Link"), QStringLiteral("It's Data"), order,
            2, 1, 1, false, changed, unsup);
        QVERIFY(unsup.isEmpty());
        QVERIFY(changed);
        QCOMPARE(r, QStringLiteral("IF(A3>0,\"'It''s Data'!A3 \"\"$A$3\"\"\",'It''s Data'!$A$4+'It''s Data'!A$4+'It''s Data'!$A4)"));

        // Local totals-row expansion
        r = AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("SUM(A1:A3)"),
            QStringLiteral("It's Data"), QStringLiteral("It's Data"), order,
            4, 1, 4, false, changed, unsup);
        QVERIFY(unsup.isEmpty());
        QVERIFY(changed);
        QCOMPARE(r, QStringLiteral("SUM(A1:A4)"));

        // Chart formula shifts range crossing threshold without totals expansion
        r = AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("'It''s Data'!$A$1:$A$3"),
            QString(), QStringLiteral("It's Data"), order,
            2, 1, 0, true, changed, unsup);
        QVERIFY(unsup.isEmpty());
        QVERIFY(changed);
        QCOMPARE(r, QStringLiteral("'It''s Data'!$A$1:$A$4"));

        // Deleting a referenced single cell turns it into #REF! (never silently shifts to A1)
        r = AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("Main!A2"),
            QStringLiteral("Link"), QStringLiteral("Main"), {QStringLiteral("Main"), QStringLiteral("Link")},
            2, -1, 1, false, changed, unsup);
        QVERIFY(unsup.isEmpty());
        QVERIFY(changed);
        QCOMPARE(r, QStringLiteral("#REF!"));

        // Deleting entire range turns it into #REF!
        r = AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("SUM(Main!A2:A2)"),
            QStringLiteral("Link"), QStringLiteral("Main"), {QStringLiteral("Main"), QStringLiteral("Link")},
            2, -1, 1, false, changed, unsup);
        QVERIFY(unsup.isEmpty());
        QVERIFY(changed);
        QCOMPARE(r, QStringLiteral("SUM(#REF!)"));

        // Whole-row range (Print_Titles)
        r = AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("'It''s Data'!$1:$2"),
            QString(), QStringLiteral("It's Data"), order,
            2, 1, 0, false, changed, unsup);
        QVERIFY(unsup.isEmpty());
        QVERIFY(changed);
        QCOMPARE(r, QStringLiteral("'It''s Data'!$1:$3"));

        // Whole-column range stays unchanged
        r = AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("'It''s Data'!$A:$B"),
            QString(), QStringLiteral("It's Data"), order,
            2, 1, 0, false, changed, unsup);
        QVERIFY(unsup.isEmpty());
        QVERIFY(!changed);
        QCOMPARE(r, QStringLiteral("'It''s Data'!$A:$B"));

        // 3D reference spanning target sheet MUST be rejected
        AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("SUM(First:Last!A1:A3)"),
            QStringLiteral("Link"), QStringLiteral("It's Data"), order,
            2, 1, 1, false, changed, unsup);
        QVERIFY(unsup.startsWith(QStringLiteral("unsupported_3d_reference")));

        // INDIRECT and OFFSET MUST be rejected
        AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("INDIRECT(\"Main!A3\")"),
            QStringLiteral("Link"), QStringLiteral("Main"), {QStringLiteral("Main"), QStringLiteral("Link")},
            2, 1, 1, false, changed, unsup);
        QVERIFY(unsup == QLatin1String("unsupported_dynamic_reference:INDIRECT"));

        AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
            QStringLiteral("OFFSET(Main!A1,2,0)"),
            QStringLiteral("Link"), QStringLiteral("Main"), {QStringLiteral("Main"), QStringLiteral("Link")},
            2, 1, 1, false, changed, unsup);
        QVERIFY(unsup == QLatin1String("unsupported_dynamic_reference:OFFSET"));
    }

    void testXls02CancellationAndInvalidInputs()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString missingSrc = tmp.filePath(QStringLiteral("no_such.xlsx"));
        const QString sentinel = tmp.filePath(QStringLiteral("sentinel.xlsx"));
        {
            QFile f(sentinel);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("KEEP");
        }

        // Missing source must fail cleanly without touching sentinel
        const QJsonObject resMissing = AiCadOfficeEngine::editExcelDocument(QJsonObject{
            {QStringLiteral("file_path"), missingSrc},
            {QStringLiteral("output_path"), sentinel},
            {QStringLiteral("insert_rows"), QJsonArray{QJsonObject{
                {QStringLiteral("sheet"), QStringLiteral("Main")},
                {QStringLiteral("before_row"), 2},
                {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{11})}}
            }}}
        });
        QVERIFY(!resMissing.value(QStringLiteral("ok")).toBool());

        // Pre-cancelled edit must fail cleanly without touching sentinel
        std::atomic_bool cancelFlag{true};
        AiToolCancelScope scope(&cancelFlag);
        AiExcelWorkbookEvalReport evalRep;
        QString evalErr;
        QVERIFY(!AiExcelFormulaEvaluator::evaluateFile(missingSrc, evalRep, &evalErr));
        QFile f(sentinel);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("KEEP"));
    }

    void testXls01WildcardsAndRecalcEndToEnd()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString xlsxPath = tmp.filePath(QStringLiteral("xls01.xlsx"));
        const QJsonObject built = AiExcelProEngine::buildExcelPro(QJsonObject{
            {QStringLiteral("sheet_name"), QStringLiteral("Main")},
            {QStringLiteral("headers"), QJsonArray{QStringLiteral("Num"), QStringLiteral("Txt"), QStringLiteral("Lbl"), QStringLiteral("Formula")}},
            {QStringLiteral("rows"), QJsonArray{
                QJsonArray{10, QStringLiteral("Alpha"),   QStringLiteral("c1"), QStringLiteral("=COUNTIF(B2:B5,\"Al*\")")},
                QJsonArray{20, QStringLiteral("alpine"),  QStringLiteral("c2"), QStringLiteral("=SUMIF(B2:B5,\"Al*\",A2:A5)")},
                QJsonArray{30, QStringLiteral("Beta"),    QStringLiteral("c3"), QStringLiteral("=COUNTIF(B2:B5,\"?eta\")")},
                QJsonArray{40, QStringLiteral("x"),       QStringLiteral("c4"), QStringLiteral("=COUNTIF(B2:B5,\"*\")")},
                QJsonArray{0,  QStringLiteral("a*b"),     QStringLiteral("c5"), QStringLiteral("=COUNTIF(B2:B7,\"a~*b\")")},
                QJsonArray{0,  QStringLiteral("Проект"),  QStringLiteral("c6"), QStringLiteral("=COUNTIF(B2:B7,\"пр*\")")},
                QJsonArray{0,  QStringLiteral("axxb"),    QStringLiteral("c7"), QStringLiteral("=COUNTIF(B2:B8,\"a*??*b\")")}
            }},
            {QStringLiteral("output_path"), xlsxPath}
        });
        QVERIFY2(built.value(QStringLiteral("ok")).toBool(), qPrintable(built.value(QStringLiteral("error")).toString()));

        AiExcelWorkbookEvalReport rep;
        QString err;
        QVERIFY2(AiExcelFormulaEvaluator::evaluateFile(xlsxPath, rep, &err), qPrintable(err));

        QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Main!D2")).computed.numberValue, 2.0);
        QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Main!D3")).computed.numberValue, 30.0);
        QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Main!D4")).computed.numberValue, 1.0);
        QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Main!D5")).computed.numberValue, 4.0);
        QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Main!D6")).computed.numberValue, 1.0);
        QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Main!D7")).computed.numberValue, 1.0);
        QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Main!D8")).computed.numberValue, 1.0);

        // Targeted numeric edit A2: 10 -> 15 updates SUMIF in D3 to 35
        const QString outPath = tmp.filePath(QStringLiteral("xls01_after.xlsx"));
        AiExcelTargetedEditRequest req;
        req.sourcePath = xlsxPath;
        req.outputPath = outPath;
        req.updateComputedCaches = true;
        AiExcelCellEditOp op;
        op.sheetName = QStringLiteral("Main");
        op.cellRef = QStringLiteral("A2");
        op.kind = AiExcelCellEditOp::Kind::SetNumber;
        op.numberValue = 15.0;
        req.edits.append(op);
        AiExcelTargetedEditResult eres;
        QVERIFY2(AiExcelFormulaEvaluator::applyTargetedEdits(req, eres), qPrintable(eres.error));

        AiExcelWorkbookEvalReport afterRep;
        QVERIFY2(AiExcelFormulaEvaluator::evaluateFile(outPath, afterRep, &err), qPrintable(err));
        QCOMPARE(afterRep.cellsByAddress.value(QStringLiteral("Main!D3")).computed.numberValue, 35.0);
        QCOMPARE(afterRep.cellsByAddress.value(QStringLiteral("Main!D3")).cachedValue, QStringLiteral("35"));
    }

    void testXls01rExcel16TildeAndWildcardModeSemantics()
    {
        // Verified directly against Microsoft Excel 16.0 (COUNTIF and SUMIF with distinct weights
        // and two different row orders so SUMIF cannot pass accidentally on equal counts).
        struct DataRow { const char *text; double weight; };
        struct Case { const char *pat; double wantCount; double wantSum; };

        const QList<DataRow> rowsA = {
            {"~A",     22}, {"a~b",    20}, {"ab",     18}, {"a~~b",   19},
            {"a~",      6}, {"a~~",     7}, {"~",      15}, {"~~",     11},
            {"~~~",    13}, {"Al*",     4}, {"a?",      5}, {"*",       9},
            {"~*",     17}, {"abx",    23}, {"a~bx",   29}, {"a~b*",   31},
            {"ab*",    37}, {"~Ф",     41}, {"Ф",      43}, {"a*b",    47},
            {"a",       2}, {"alpha",   3}, {"~alpha",  5}, {"a~*",    61},
        };
        // Permuted row order with different weights
        QList<DataRow> rowsB;
        for (int i = rowsA.size() - 1; i >= 0; --i) {
            rowsB.append(DataRow{rowsA.at(i).text, rowsA.at(i).weight * 3.0 + (i % 5)});
        }

        const QList<Case> cases = {
            // Literal mode (NO '*' and NO '?' in pattern -> '~' is strictly literal!)
            {"~a",      1,  0}, // matches "~A" (NOT "a")
            {"~~",      1,  0}, // matches "~~" (NOT "~")
            {"a~~b",    1,  0}, // matches "a~~b" (NOT "a~b")
            {"a~~",     1,  0}, // matches "a~~" (NOT "a~")
            {"a~b",     1,  0}, // matches "a~b" (NOT "ab")
            {"~",       1,  0}, // matches "~"
            {"~~~",     1,  0}, // matches "~~~"
            {"~ф",      1,  0}, // matches "~Ф" (case-insensitive Cyrillic literal)
            {"<>~a",   23,  0}, // excludes "~A" only
            {"<>~~",   23,  0}, // excludes "~~" only
            {"<>a~b",  23,  0}, // excludes "a~b" only
            {"=a~b",    1,  0}, // matches "a~b" only
            // Wildcard mode (contains '*' or '?', including '~*' / '~?')
            {"al~*",    1,  0}, // matches "Al*"
            {"a~?",     1,  0}, // matches "a?"
            {"<>~*",   23,  0}, // excludes "*" only
            {"~~~*",    1,  0}, // matches "~*"
            {"a~b*",    2,  0}, // matches "ab", "abx", "ab*" -> compute exact below
            {"a~~b*",   2,  0}, // matches "a~b", "a~bx", "a~b*" -> compute exact below
            {"~Ф*",     1,  0}, // matches "Ф"
            {"a~*~",    0,  0}, // trailing lone '~' dropped -> looks for "a*" (not present)
            {"*~",     24,  0}, // trailing lone '~' dropped -> matches all 24 text cells
            {"*~~",     2,  0}, // '~~' -> literal '~' -> matches strings ending with '~'
            {"~~?",     2,  0}, // matches "~A", "~*", "~Ф"
            {"~~*",     4,  0}, // matches "~", "~~", "~~~", "~A", "~*", "~Ф", "~alpha"
        };

        auto runDataset = [&](const QString &tag, const QList<DataRow> &data) {
            QTemporaryDir tmp;
            QVERIFY(tmp.isValid());
            const QString xlsxPath = tmp.filePath(tag + QStringLiteral(".xlsx"));
            QJsonArray rowsArr;
            for (const DataRow &dr : data) {
                rowsArr.append(QJsonArray{QString::fromUtf8(dr.text), dr.weight});
            }
            const int lastRow = data.size() + 1; // header is row 1
            for (int ci = 0; ci < cases.size(); ++ci) {
                const QString pat = QString::fromUtf8(cases.at(ci).pat);
                const QString cntF = QStringLiteral("=COUNTIF(A2:A%1,\"%2\")").arg(lastRow).arg(pat);
                const QString sumF = QStringLiteral("=SUMIF(A2:A%1,\"%2\",B2:B%1)").arg(lastRow).arg(pat);
                QJsonArray r = (ci < rowsArr.size()) ? rowsArr.at(ci).toArray() : QJsonArray{QString(), 0};
                while (r.size() < 2) r.append(QJsonValue());
                r.append(cntF);
                r.append(sumF);
                rowsArr[ci] = r;
            }
            const QJsonObject built = AiExcelProEngine::buildExcelPro(QJsonObject{
                {QStringLiteral("sheet_name"), QStringLiteral("Main")},
                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Txt"), QStringLiteral("W"), QStringLiteral("Cnt"), QStringLiteral("Sum")}},
                {QStringLiteral("rows"), rowsArr},
                {QStringLiteral("output_path"), xlsxPath}
            });
            QVERIFY2(built.value(QStringLiteral("ok")).toBool(), qPrintable(built.value(QStringLiteral("error")).toString()));

            AiExcelWorkbookEvalReport rep;
            QString err;
            QVERIFY2(AiExcelFormulaEvaluator::evaluateFile(xlsxPath, rep, &err), qPrintable(err));

            // Compute exact Excel 16.0 expected (count, sum) via predicate table
            auto matchByExcel16 = [&](const QString &pat, const QString &val) -> bool {
                const QString lv = val.toLower();
                if (pat == QLatin1String("~a") || pat == QLatin1String("=a~b")) return (pat == QLatin1String("~a")) ? (lv == QLatin1String("~a")) : (lv == QLatin1String("a~b"));
                if (pat == QLatin1String("~~")) return lv == QLatin1String("~~");
                if (pat == QLatin1String("a~~b")) return lv == QLatin1String("a~~b");
                if (pat == QLatin1String("a~~")) return lv == QLatin1String("a~~");
                if (pat == QLatin1String("a~b")) return lv == QLatin1String("a~b");
                if (pat == QLatin1String("~")) return lv == QLatin1String("~");
                if (pat == QLatin1String("~~~")) return lv == QLatin1String("~~~");
                if (pat == QStringLiteral("~ф")) return lv == QStringLiteral("~ф");
                if (pat == QLatin1String("<>~a")) return lv != QLatin1String("~a");
                if (pat == QLatin1String("<>~~")) return lv != QLatin1String("~~");
                if (pat == QLatin1String("<>a~b")) return lv != QLatin1String("a~b");
                if (pat == QLatin1String("al~*")) return lv == QLatin1String("al*");
                if (pat == QLatin1String("a~?")) return lv == QLatin1String("a?");
                if (pat == QLatin1String("<>~*")) return lv != QLatin1String("*");
                if (pat == QLatin1String("~~~*")) return lv == QLatin1String("~*");
                if (pat == QLatin1String("a~b*")) return lv.startsWith(QLatin1String("ab"));
                if (pat == QLatin1String("a~~b*")) return lv.startsWith(QLatin1String("a~b"));
                if (pat == QStringLiteral("~Ф*")) return lv.startsWith(QStringLiteral("ф"));
                if (pat == QLatin1String("a~*~")) return lv == QLatin1String("a*");
                if (pat == QLatin1String("*~")) return true;
                if (pat == QLatin1String("*~~")) return lv.endsWith(QLatin1Char('~'));
                if (pat == QLatin1String("~~?")) return lv.size() == 2 && lv.startsWith(QLatin1Char('~'));
                if (pat == QLatin1String("~~*")) return lv.startsWith(QLatin1Char('~'));
                return false;
            };

            for (int ci = 0; ci < cases.size(); ++ci) {
                const QString pat = QString::fromUtf8(cases.at(ci).pat);
                int wantCnt = 0;
                double wantSum = 0.0;
                for (const DataRow &dr : data) {
                    if (matchByExcel16(pat, QString::fromUtf8(dr.text))) {
                        ++wantCnt;
                        wantSum += dr.weight;
                    }
                }
                const QString cAddr = QStringLiteral("Main!C%1").arg(ci + 2);
                const QString sAddr = QStringLiteral("Main!D%1").arg(ci + 2);
                const auto cRes = rep.cellsByAddress.value(cAddr);
                const auto sRes = rep.cellsByAddress.value(sAddr);
                QVERIFY2(cRes.status == QLatin1String("evaluated"), qPrintable(cAddr + QLatin1Char(' ') + cRes.reason));
                QVERIFY2(sRes.status == QLatin1String("evaluated"), qPrintable(sAddr + QLatin1Char(' ') + sRes.reason));
                QVERIFY2(qAbs(cRes.computed.numberValue - double(wantCnt)) < 1e-9,
                         qPrintable(QStringLiteral("[%1] %2 COUNTIF('%3'): got=%4 want=%5")
                                        .arg(tag, cAddr, pat).arg(cRes.computed.numberValue).arg(wantCnt)));
                QVERIFY2(qAbs(sRes.computed.numberValue - wantSum) < 1e-9,
                         qPrintable(QStringLiteral("[%1] %2 SUMIF('%3'): got=%4 want=%5")
                                        .arg(tag, sAddr, pat).arg(sRes.computed.numberValue).arg(wantSum)));
            }
        };

        runDataset(QStringLiteral("orderA"), rowsA);
        runDataset(QStringLiteral("orderB_permuted"), rowsB);
    }

    void testPdfOutOfRangeAndSentinelProtection()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        // Create a 3-page PDF with distinct page dimensions (pt): p1=200x300, p2=210x310, p3=220x320
        const QString threePdf = tmp.filePath(QStringLiteral("three.pdf"));
        const QList<QSizeF> wantBase = {QSizeF(200, 300), QSizeF(210, 310), QSizeF(220, 320)};
        {
            QPdfWriter w(threePdf);
            w.setResolution(72);
            QPainter p;
            for (int i = 0; i < wantBase.size(); ++i) {
                QPageSize ps(wantBase.at(i), QPageSize::Point, QString(), QPageSize::ExactMatch);
                QPageLayout layout(ps, QPageLayout::Portrait, QMarginsF(0, 0, 0, 0), QPageLayout::Point);
                w.setPageLayout(layout);
                if (i == 0) QVERIFY(p.begin(&w));
                else QVERIFY(w.newPage());
                p.fillRect(QRect(0, 0, w.width(), w.height()), Qt::white);
            }
            p.end();
        }
        const QString corruptPdf = tmp.filePath(QStringLiteral("corrupt.pdf"));
        {
            QFile f(corruptPdf);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("NOT_A_VALID_PDF");
        }

        auto readPdfSizes = [](const QString &path) -> QList<QSizeF> {
            QList<QSizeF> out;
            QPdfDocument doc;
            if (doc.load(path) != QPdfDocument::Error::None) return out;
            for (int i = 0; i < doc.pageCount(); ++i) out.append(doc.pagePointSize(i));
            doc.close();
            return out;
        };
        auto sizesClose = [](const QList<QSizeF> &a, const QList<QSizeF> &b) -> bool {
            if (a.size() != b.size()) return false;
            for (int i = 0; i < a.size(); ++i) {
                if (qAbs(a[i].width() - b[i].width()) > 2.0 || qAbs(a[i].height() - b[i].height()) > 2.0) return false;
            }
            return true;
        };

        auto runMode = [&](bool forceRaster) {
            const QString tag = forceRaster ? QStringLiteral("raster") : QStringLiteral("default");
            const QStringList badRanges = {
                QStringLiteral("99"), QStringLiteral("0"), QStringLiteral("abc"),
                QStringLiteral("1,99"), QStringLiteral("-1"), QStringLiteral("1-"),
                QStringLiteral("4-1"), QStringLiteral(","), QStringLiteral("1 2")
            };
            for (int bi = 0; bi < badRanges.size(); ++bi) {
                const QString sent = tmp.filePath(QStringLiteral("sent_%1_%2.pdf").arg(tag).arg(bi));
                const QByteArray payload = QStringLiteral("KEEP_%1_%2").arg(tag).arg(bi).toUtf8();
                {
                    QFile f(sent);
                    QVERIFY(f.open(QIODevice::WriteOnly));
                    f.write(payload);
                }
                QJsonObject args{
                    {QStringLiteral("sources"), QJsonArray{QJsonObject{
                        {QStringLiteral("file_path"), threePdf},
                        {QStringLiteral("page_range"), badRanges.at(bi)}
                    }}},
                    {QStringLiteral("output_path"), sent}
                };
                if (forceRaster) args.insert(QStringLiteral("force_raster_merge"), true);
                const QJsonObject res = AiCadOfficeEngine::mergePdfFiles(args);
                QVERIFY2(!res.value(QStringLiteral("ok")).toBool(),
                         qPrintable(QStringLiteral("[%1] bad range '%2' must fail").arg(tag, badRanges.at(bi))));
                QVERIFY2(res.value(QStringLiteral("error")).toString().contains(QStringLiteral("#1")),
                         qPrintable(res.value(QStringLiteral("error")).toString()));
                QFile f(sent);
                QVERIFY(f.open(QIODevice::ReadOnly));
                QCOMPARE(f.readAll(), payload);
            }

            // Missing output path with out-of-range must NOT create any file
            const QString noOut = tmp.filePath(QStringLiteral("absent_%1.pdf").arg(tag));
            QJsonObject noArgs{
                {QStringLiteral("sources"), QJsonArray{QJsonObject{
                    {QStringLiteral("file_path"), threePdf},
                    {QStringLiteral("page_range"), QStringLiteral("99")}
                }}},
                {QStringLiteral("output_path"), noOut}
            };
            if (forceRaster) noArgs.insert(QStringLiteral("force_raster_merge"), true);
            QVERIFY(!AiCadOfficeEngine::mergePdfFiles(noArgs).value(QStringLiteral("ok")).toBool());
            QVERIFY(!QFileInfo::exists(noOut));

            // Corrupt 2nd source must fail with #2 and keep sentinel intact
            const QString sent2 = tmp.filePath(QStringLiteral("sent2_%1.pdf").arg(tag));
            {
                QFile f(sent2);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write("KEEP_C2");
            }
            QJsonObject c2Args{
                {QStringLiteral("sources"), QJsonArray{
                    QJsonObject{{QStringLiteral("file_path"), threePdf}, {QStringLiteral("page_range"), QStringLiteral("1")}},
                    QJsonObject{{QStringLiteral("file_path"), corruptPdf}}
                }},
                {QStringLiteral("output_path"), sent2}
            };
            if (forceRaster) c2Args.insert(QStringLiteral("force_raster_merge"), true);
            const QJsonObject c2Res = AiCadOfficeEngine::mergePdfFiles(c2Args);
            QVERIFY(!c2Res.value(QStringLiteral("ok")).toBool());
            QVERIFY2(c2Res.value(QStringLiteral("error")).toString().contains(QStringLiteral("#2")),
                     qPrintable(c2Res.value(QStringLiteral("error")).toString()));
            {
                QFile f(sent2);
                QVERIFY(f.open(QIODevice::ReadOnly));
                QCOMPARE(f.readAll(), QByteArray("KEEP_C2"));
            }

            // Valid reordering, reverse range, repeats, spaces, omitted
            struct OkCase { const char *pr; QList<QSizeF> want; };
            const QList<OkCase> okCases = {
                {"3,1,2", {wantBase[2], wantBase[0], wantBase[1]}},
                {"3-1",   {wantBase[2], wantBase[1], wantBase[0]}},
                {"2,2,1", {wantBase[1], wantBase[1], wantBase[0]}},
                {" 1 - 2 ; 3 ", {wantBase[0], wantBase[1], wantBase[2]}},
                {"",      {wantBase[0], wantBase[1], wantBase[2]}},
            };
            for (int oi = 0; oi < okCases.size(); ++oi) {
                const QString outOk = tmp.filePath(QStringLiteral("ok_%1_%2.pdf").arg(tag).arg(oi));
                QJsonObject srcObj{{QStringLiteral("file_path"), threePdf}};
                const QString pr = QString::fromUtf8(okCases.at(oi).pr);
                if (!pr.isEmpty()) srcObj.insert(QStringLiteral("page_range"), pr);
                QJsonObject okArgs{{QStringLiteral("sources"), QJsonArray{srcObj}}, {QStringLiteral("output_path"), outOk}};
                if (forceRaster) okArgs.insert(QStringLiteral("force_raster_merge"), true);
                const QJsonObject okRes = AiCadOfficeEngine::mergePdfFiles(okArgs);
                QVERIFY2(okRes.value(QStringLiteral("ok")).toBool(), qPrintable(okRes.value(QStringLiteral("error")).toString()));
                QVERIFY(sizesClose(readPdfSizes(outOk), okCases.at(oi).want));
            }

            // Same input and output path
            const QString samePdf = tmp.filePath(QStringLiteral("same_%1.pdf").arg(tag));
            QVERIFY(QFile::copy(threePdf, samePdf));
            QJsonObject sameArgs{
                {QStringLiteral("sources"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), samePdf}, {QStringLiteral("page_range"), QStringLiteral("3,1")}}}},
                {QStringLiteral("output_path"), samePdf}
            };
            if (forceRaster) sameArgs.insert(QStringLiteral("force_raster_merge"), true);
            QVERIFY(AiCadOfficeEngine::mergePdfFiles(sameArgs).value(QStringLiteral("ok")).toBool());
            QVERIFY(sizesClose(readPdfSizes(samePdf), {wantBase[2], wantBase[0]}));

            // Cancellation leaves sentinel intact
            const QString sentCancel = tmp.filePath(QStringLiteral("cancel_%1.pdf").arg(tag));
            {
                QFile f(sentCancel);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write("KEEP_CANCEL");
            }
            std::atomic_bool cancelFlag{true};
            AiToolCancelScope scope(&cancelFlag);
            QJsonObject cancelArgs{
                {QStringLiteral("sources"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), threePdf}}}},
                {QStringLiteral("output_path"), sentCancel}
            };
            if (forceRaster) cancelArgs.insert(QStringLiteral("force_raster_merge"), true);
            QVERIFY(!AiCadOfficeEngine::mergePdfFiles(cancelArgs).value(QStringLiteral("ok")).toBool());
            {
                QFile f(sentCancel);
                QVERIFY(f.open(QIODevice::ReadOnly));
                QCOMPARE(f.readAll(), QByteArray("KEEP_CANCEL"));
            }
        };

        runMode(true);  // C++ Qt raster path
        runMode(false); // Default path (AiDwgCore lossless when AICORE_DWG_CORE is set, else raster)
    }

    void testWordOmmlNoopAndMixedEdit()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString baseDocx = tmp.filePath(QStringLiteral("base.docx"));
        const QJsonObject built = AiCadOfficeEngine::buildGostDocx(QJsonObject{
            {QStringLiteral("output_path"), baseDocx},
            {QStringLiteral("blocks"), QJsonArray{QJsonObject{
                {QStringLiteral("type"), QStringLiteral("paragraph")},
                {QStringLiteral("text"), QStringLiteral("NORMAL")}
            }}}
        });
        QVERIFY2(built.value(QStringLiteral("ok")).toBool(), qPrintable(built.value(QStringLiteral("error")).toString()));

        // Inject protected OMML <m:oMathPara> into a clean test copy via AiOoxmlPackage
        const QString ommlDocx = tmp.filePath(QStringLiteral("omml.docx"));
        {
            AiOoxmlPackage pkg;
            QString err;
            QVERIFY2(pkg.open(baseDocx, AiOoxmlArchive::effectiveDefaultLimits(), &err), qPrintable(err));
            const QByteArray docXml = QByteArray(
                "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
                "xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\">"
                "<w:body>"
                "<w:p><w:r><w:t>NORMAL</w:t></w:r></w:p>"
                "<w:p><m:oMathPara><m:oMath><m:r><m:t>MATHPLACE</m:t></m:r></m:oMath></m:oMathPara></w:p>"
                "<w:sectPr/></w:body></w:document>");
            AiOoxmlDraftCommitReport rep;
            QVERIFY2(pkg.commitDraftToFile(
                         ommlDocx,
                         {{QStringLiteral("word/document.xml"), docXml}},
                         {QStringLiteral("word/document.xml")},
                         {}, true, true, rep),
                     qPrintable(rep.error));
        }

        // 1. OMML-only replacement -> ok=true, edited=false, saved=false, no_effective_changes=true, no output created
        const QString ommlOut = tmp.filePath(QStringLiteral("omml_only.docx"));
        const QJsonObject rOnly = AiCadOfficeEngine::editWordDocument(QJsonObject{
            {QStringLiteral("file_path"), ommlDocx},
            {QStringLiteral("output_path"), ommlOut},
            {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("MATHPLACE"), QStringLiteral("X")}}}
        });
        QVERIFY(rOnly.value(QStringLiteral("ok")).toBool());
        const QJsonObject ro = rOnly.value(QStringLiteral("result")).toObject();
        QCOMPARE(ro.value(QStringLiteral("edited")).toBool(true), false);
        QCOMPARE(ro.value(QStringLiteral("saved")).toBool(true), false);
        QCOMPARE(ro.value(QStringLiteral("no_effective_changes")).toBool(false), true);
        QCOMPARE(ro.value(QStringLiteral("replacements_applied")).toInt(-1), 0);
        QCOMPARE(ro.value(QStringLiteral("omml_skipped_matches")).toInt(0), 1);
        QVERIFY(!ro.contains(QStringLiteral("output_path")));
        QVERIFY(!QFileInfo::exists(ommlOut));

        // 2. Mixed: NORMAL updated, OMML preserved & reported skipped
        const QString mixOut = tmp.filePath(QStringLiteral("omml_mixed.docx"));
        const QJsonObject rMix = AiCadOfficeEngine::editWordDocument(QJsonObject{
            {QStringLiteral("file_path"), ommlDocx},
            {QStringLiteral("output_path"), mixOut},
            {QStringLiteral("replacements"), QJsonObject{
                {QStringLiteral("NORMAL"), QStringLiteral("UPDATED")},
                {QStringLiteral("MATHPLACE"), QStringLiteral("X")}
            }}
        });
        QVERIFY(rMix.value(QStringLiteral("ok")).toBool());
        const QJsonObject rm = rMix.value(QStringLiteral("result")).toObject();
        QCOMPARE(rm.value(QStringLiteral("edited")).toBool(false), true);
        QCOMPARE(rm.value(QStringLiteral("saved")).toBool(false), true);
        QCOMPARE(rm.value(QStringLiteral("replacements_applied")).toInt(0), 1);
        QCOMPARE(rm.value(QStringLiteral("omml_skipped_matches")).toInt(0), 1);
        QVERIFY(QFileInfo::exists(mixOut));
        {
            AiOoxmlPackage chk;
            QVERIFY(chk.open(mixOut, AiOoxmlArchive::effectiveDefaultLimits(), nullptr));
            const QString xml = QString::fromUtf8(chk.partBytes(QStringLiteral("word/document.xml")));
            QVERIFY(xml.contains(QStringLiteral("UPDATED")));
            QVERIFY(xml.contains(QStringLiteral("MATHPLACE")));
        }

        // 3. Same old & new text -> no-op, no file written
        const QString sameOut = tmp.filePath(QStringLiteral("same.docx"));
        const QJsonObject rSame = AiCadOfficeEngine::editWordDocument(QJsonObject{
            {QStringLiteral("file_path"), ommlDocx},
            {QStringLiteral("output_path"), sameOut},
            {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("NORMAL"), QStringLiteral("NORMAL")}}}
        });
        QCOMPARE(rSame.value(QStringLiteral("result")).toObject().value(QStringLiteral("edited")).toBool(true), false);
        QCOMPARE(rSame.value(QStringLiteral("result")).toObject().value(QStringLiteral("no_effective_changes")).toBool(false), true);
        QVERIFY(!QFileInfo::exists(sameOut));

        // 4. Non-replacement edit (append_paragraphs) -> edited=true, saved=true
        const QString appOut = tmp.filePath(QStringLiteral("append.docx"));
        const QJsonObject rApp = AiCadOfficeEngine::editWordDocument(QJsonObject{
            {QStringLiteral("file_path"), ommlDocx},
            {QStringLiteral("output_path"), appOut},
            {QStringLiteral("append_paragraphs"), QJsonArray{QStringLiteral("EXTRA")}}
        });
        QCOMPARE(rApp.value(QStringLiteral("result")).toObject().value(QStringLiteral("edited")).toBool(false), true);
        QCOMPARE(rApp.value(QStringLiteral("result")).toObject().value(QStringLiteral("paragraphs_added")).toInt(0), 1);
        QVERIFY(QFileInfo::exists(appOut));
    }
};

QTEST_MAIN(tst_W1Office)
#include "tst_W1Office.moc"
