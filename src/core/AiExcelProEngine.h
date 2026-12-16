#ifndef AIEXCELPROENGINE_H
#define AIEXCELPROENGINE_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

/// Advanced OOXML Excel engineering engine for AiLib (pure C++/Qt, zero Python):
///  - inspectExcelStructure: full structural map (sheets, hidden state, merged cells,
///    formulas vs cached values, formula errors, print setup / Print_Titles, preview).
///  - auditExcelFormulas: engineering audit of ВОР / specifications / estimates (errors
///    #REF!/#DIV/0!/#VALUE!/#NAME?, hardcoded totals instead of =SUM, SUM range off-by-one
///    & stale cache checks, inconsistent column formulas, hidden sheets/rows with data).
///  - buildExcelPro: multi-sheet GOST Excel builder with live formulas, merged cells,
///    number formats, alignments, fills, auto column widths & wrapped row heights,
///    A4/A3 print setup, fit-to-width, freeze panes, and repeating Print_Titles headers.
///  - mergeExcelSpecs: consolidates multiple section specifications / ВОР into one
///    multi-sheet workbook with a live Сводная sheet or unified GOST table.
///  - applyAdvancedEditsToWorkDir: targeted cell/formula edits, row insertion/deletion,
///    sheet-scoped text replacements, calcChain invalidation, and fullCalcOnLoad.
class AICORE_EXPORT AiExcelProEngine
{
public:
    struct ExcelEditStats {
        int replacementsApplied = 0;
        int cellsEdited = 0;
        int rowsInserted = 0;
        int rowsDeleted = 0;
        QStringList editedSheets;
        QStringList warnings;
    };

    static QJsonObject inspectExcelStructure(const QJsonObject &args);
    static QJsonObject auditExcelFormulas(const QJsonObject &args);
    static QJsonObject buildExcelPro(const QJsonObject &args);
    static QJsonObject mergeExcelSpecs(const QJsonObject &args);

    /// Targeted OOXML Excel editing on an unpacked .xlsx work directory (used by editExcelDocument).
    static void applyAdvancedEditsToWorkDir(const QString &workDir,
                                            const QJsonObject &args,
                                            ExcelEditStats &statsOut);

    /// Lightweight HTML preview of first sheet(s) for inline display inside AiPlanReviewDialog.
    static QString renderHtmlPreview(const QString &xlsxPath, bool darkTheme, int maxRows = 18, int maxCols = 10);

private:
    static QJsonObject makeOk(const QJsonValue &result);
    static QJsonObject makeError(const QString &message);
};

#endif // AIEXCELPROENGINE_H
