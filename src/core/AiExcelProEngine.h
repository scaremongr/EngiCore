#ifndef AIEXCELPROENGINE_H
#define AIEXCELPROENGINE_H

#include "AiCore_global.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiExcelCellSnapshot {
    int row = 0;
    int col = 0;
    QString ref;
    QString type;
    QString formula;
    bool hasCachedValue = false;
    QString cachedValue;
    bool hasNumeric = false;
    double numericValue = 0.0;
    bool isDate = false;       // readWorkbookForCompare: the number is shown as a date or time
    bool isError = false;
    QString mergedRange;
    bool isHiddenRow = false;
    // OFF13 additive formula/recalculation/dependency metadata
    QString valueType;
    QString recalcState;
    bool isSharedFormula = false;
    int sharedFormulaIndex = -1;
    QString sharedFormulaRef;
    QString expandedFormula;
    QString resolvedFormula;   // Structured references replaced with A1 ranges; empty = same as above
    bool isArrayFormula = false;
    QString arrayRef;          // range of the {=...} formula or data table the cell belongs to
    int arrayRow = 0;          // position inside arrayRef
    int arrayCol = 0;
    bool hasSubtotal = false;  // the formula calls SUBTOTAL or AGGREGATE
    QStringList directDependencies;
    QStringList valueHistory;
};

struct AICORE_EXPORT AiExcelSheetSnapshot {
    QString name;
    bool hidden = false;
    int maxRow = 0;
    int maxCol = 0;
    QStringList merges;
    QSet<int> hiddenRows;
    QSet<int> filteredRows; // hidden rows that a filter has removed
    QHash<qint64, AiExcelCellSnapshot> cells; // key = (qint64(row) << 20) | col
    // OFF13 additive sheet metadata
    QString sheetId;
    QString partPath; // "xl/worksheets/sheet1.xml"
    QHash<QString, QString> definedNames;
};

struct AICORE_EXPORT AiExcelSpecItem {
    QString sheet;
    bool sheetHidden = false;
    int row = 0;
    QString name;
    QString mark;
    QString code;
    QString unit;
    QString nameRef;
    QString qtyRef;
    QString unitRef;
    QString qtyAddress;     // e.g. "EOM!B2"
    QString qtyFormula;
    bool qtyHasCachedValue = false;
    QString qtyCachedValue;
    QString qtyValueType;   // "number" | "formula_cached" | "formula_uncertain" | "error" | "text" | "empty"
    bool hasReliableQty = false;
    double qty = 0.0;
    QString uncertaintyReason;
    bool isHiddenRow = false;
    QString templateKind;   // "simple_spec" | "gost_21_110"
    QString position;       // "Поз."
    QString fullName;       // name with "то же" replaced by the item it refers to
    bool hasUnitCost = false;
    double unitCost = 0.0;
    bool hasTotalCost = false;
    double totalCost = 0.0;
};

/// A non-empty row that is neither an item nor an uncertain item, and why.
struct AICORE_EXPORT AiExcelSpecSkippedRow {
    QString sheet;
    int row = 0;
    QString reason; // "header" | "above_table" | "total" | "section" | "column_numbers" | "hidden" | "no_table"
    QString text;
};

struct AICORE_EXPORT AiExcelSpecSheetSummary {
    QString name;
    bool hidden = false;
    int totalRows = 0;
    int totalCols = 0;
    QString templateKind;
    int headerRowStart = 0;
    int headerRowEnd = 0;
    int itemsCount = 0;
    int uncertainCount = 0;
    int skippedHiddenRows = 0;
    int skippedTotalsRows = 0;
    int skippedSectionRows = 0;
    int tablesCount = 0;
};

struct AICORE_EXPORT AiExcelSpecExtractResult {
    QString filePath;
    QList<AiExcelSpecSheetSummary> sheets;
    QList<AiExcelSpecItem> items;
    QList<AiExcelSpecItem> uncertainItems;
    QString allText;
    bool complete = false;
    bool hasUncertainQuantities = false;
    int totalRowsScanned = 0;
    int totalHiddenRowsSkipped = 0;
    int totalTotalsRowsSkipped = 0;
    QList<AiExcelSpecSkippedRow> skippedRows;
    QStringList warnings;   // what the user should check; complete = false when data was not read
};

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
        QStringList changedAddresses; // "Sheet!B4" of every cell written
        bool cellsMoved = false;      // rows were inserted or deleted, or shared texts replaced
    };

    static QJsonObject inspectExcelStructure(const QJsonObject &args);
    static QJsonObject auditExcelFormulas(const QJsonObject &args);
    static QJsonObject buildExcelPro(const QJsonObject &args);
    static QJsonObject mergeExcelSpecs(const QJsonObject &args);

    /// Neutralize Excel formula-injection prefixes ('=', '+', '-', '@', '\\t', '\\r') on literal string cells.
    static QString sanitizeLiteralCellText(const QString &text);

    /// Read full workbook structure (all rows/columns, formulas, and cached-value presence) for comparison.
    static bool readWorkbookForCompare(const QString &filePath,
                                       QList<AiExcelSheetSnapshot> &sheetsOut,
                                       QString *errOut = nullptr);

    /// Role of a specification column by its lower-case header: "name" | "mark" | "qty" | "unit" |
    /// "code" | "pos" or empty. Shared by the Excel and PDF readers so both build the same item keys.
    static QString classifySpecHeader(const QString &headerLower);

    /// Read full-range engineering specification/BOQ items across all rows/sheets without truncation,
    /// preserving exact cell coordinates, units, formulas vs cached values, and template rules (B02).
    static bool extractSpecificationItems(const QString &filePath,
                                          const QJsonObject &options,
                                          AiExcelSpecExtractResult &out,
                                          QString *errOut = nullptr);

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
