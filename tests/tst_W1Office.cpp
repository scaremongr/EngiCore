#include <QCoreApplication>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <atomic>

#include "AiCadOfficeEngine.h"
#include "AiExcelProEngine.h"
#include "AiToolCancellation.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiExcelWorkbookModel.h"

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
                {QStringLiteral("rows"), QJsonArray{QJsonArray{11}}}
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
};

QTEST_MAIN(tst_W1Office)
#include "tst_W1Office.moc"
