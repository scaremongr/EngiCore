#ifndef AIEXCELWORKBOOKMODEL_H
#define AIEXCELWORKBOOKMODEL_H

#include "AiCore_global.h"
#include "AiExcelProEngine.h"
#include "AiOoxmlPackage.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

class QDomDocument;
class QDomElement;

struct AICORE_EXPORT AiExcelDefinedName
{
    QString name;
    QString localSheetName;
    QString formulaRef;
    QString resolvedRef;       // formulaRef with structured references replaced with A1 ranges
    bool isExternal = false;

    QJsonObject toJson() const;
};

/// A structured table (ListObject) from xl/tables/table*.xml.
struct AICORE_EXPORT AiExcelTable
{
    QString name;
    QString sheetName;
    QString partPath;
    int row1 = 0;
    int col1 = 0;
    int row2 = 0;
    int col2 = 0;
    int headerRows = 1;
    int totalsRows = 0;
    bool filterActive = false;
    QStringList columns;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiExcelDependencyEdge
{
    QString fromAddress;
    QString toTarget;
    QString kind; // "cell", "range", "defined_name", "external", "unknown"

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiExcelDependencyGraph
{
    QList<AiExcelDependencyEdge> edges;
    QHash<QString, QStringList> dependenciesByCell;
    QHash<QString, QStringList> dependentsByCell;
    QSet<QString> cyclicCells;
    QSet<QString> externalDependencyCells;
    QSet<QString> unknownDependencyCells;
    QStringList topologicalOrder;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiExcelFormulaDiffItem
{
    QString address;
    QString oldFormula;
    QString newFormula;
    QString oldCached;
    QString newCached;
    bool identicalCacheFormulaChanged = false;
    QString recalcStateNew;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiExcelWorkbookModel
{
public:
    static bool loadFromFile(const QString &xlsxPath,
                             AiExcelWorkbookModel &outModel,
                             QString *errOut = nullptr,
                             const AiOoxmlLimits &limits = AiOoxmlArchive::effectiveDefaultLimits());

    static bool loadFromPackage(const AiOoxmlPackage &pkg,
                                AiExcelWorkbookModel &outModel,
                                QString *errOut = nullptr);

    QString sourcePath;
    QString revisionSha256;
    AiOoxmlPackageAudit packageAudit;
    QList<AiExcelSheetSnapshot> sheets;
    QList<AiExcelDefinedName> definedNames;
    QList<AiExcelTable> tables;
    AiExcelDependencyGraph graph;
    bool complete = false;
    bool date1904 = false;
    QStringList limitations;
    QStringList parseErrors;

    const AiExcelSheetSnapshot *findSheet(const QString &sheetName) const;
    const AiExcelCellSnapshot *findCell(const QString &sheetName, const QString &cellRef) const;
    /// Sheet-scoped names win over workbook-scoped ones, as in Excel.
    const AiExcelDefinedName *findDefinedName(const QString &name, const QString &sheetName) const;

    /// Reads any SpreadsheetML part: prefixed files (<x:c>) become unprefixed, and rows and cells
    /// without a position get the one implied by their order. Used for reading and for editing.
    static bool parseSpreadsheetXml(const QByteArray &xml, QDomDocument &domOut, QString *errOut = nullptr);
    /// "2024-01-01" or "2024-01-01T12:00:00" as an Excel date number.
    static bool isoDateToSerial(const QString &text, bool date1904, double &serialOut);
    /// Text of <si> or <is>: a plain <t> or the runs of a rich text. Phonetic hints (<rPh>) are not text.
    static QString richText(const QDomElement &el);
    /// The formula as it reads after filling it dRow rows down and dCol columns right.
    static QString shiftFormula(const QString &formula, int dRow, int dCol);
    /// The formula with offsets instead of relative addresses: equal for cells filled from each other.
    static QString relativeFormula(const QString &formula, int row, int col);

    /// Replaces Table1[Col], Table1[[#Totals],[Col]], [@Col] and bare table names with absolute
    /// A1 references for the formula stored in the given cell. External books stay untouched.
    static QString resolveStructuredRefs(const QString &formula,
                                         const QString &sheetName,
                                         int row1,
                                         int col1,
                                         const QList<AiExcelTable> &tables);
    QList<AiExcelFormulaDiffItem> diffFormulasAgainst(const AiExcelWorkbookModel &newer) const;
    QJsonObject toSummaryJson() const;
};

struct AICORE_EXPORT AiExcelStructuralEditOp
{
    enum class Kind {
        InsertRows = 0,
        DeleteRows
    };

    Kind kind = Kind::InsertRows;
    QString sheetName;
    int sheetIndex = -1;
    int startRow1 = 0; // before_row (insert) or deleted row (delete), 1-based
    int count = 1;     // number of rows inserted or deleted (>= 1)
};

struct AICORE_EXPORT AiExcelStructuralRefStats
{
    int localFormulasRewritten = 0;
    int crossSheetFormulasRewritten = 0;
    int chartFormulasRewritten = 0;
    int definedNamesRewritten = 0;
    int sharedFormulasExpanded = 0;
    int autoFiltersUpdated = 0;
    int chartCachesInvalidated = 0;
    int tablesUpdated = 0;
    QStringList touchedSheets;
    QStringList touchedCharts;
    QStringList warnings;
    bool workbookXmlModified = false;
};

/// Unified pre-flight validator and OOXML reference rewriter for row insert/delete
/// operations on an unpacked .xlsx directory (XLS-02).
class AICORE_EXPORT AiExcelStructuralRefPlan
{
public:
    QList<AiExcelStructuralEditOp> ops;
    QStringList sheetOrder;
    QHash<QString, QString> sheetPartByName; // exact sheet name -> "xl/worksheets/sheetN.xml"
    QStringList chartPartPaths;              // discovered via relationships + xl/charts/*.xml
    QHash<QString, QString> tableSheetByPart; // "xl/tables/tableN.xml" -> exact sheet name
    QSet<QString> sheetsNeedingSharedExpand;
    QString error;

    /// Rewrite a single Excel formula expression for one row shift on targetSheetName.
    /// Preserves string literals (with "" escaping), quoted sheet names (with '' escaping),
    /// and $ anchors. Fails cleanly via unsupportedReasonOut on 3D refs spanning target,
    /// INDIRECT/OFFSET dynamic addressing, row overflow, or malformed literals.
    static QString rewriteFormulaForRowShift(const QString &formula,
                                             const QString &currentSheetName,
                                             const QString &targetSheetName,
                                             const QStringList &sheetOrder,
                                             int thresholdRow1,
                                             int delta,
                                             int formulaOriginalRow1,
                                             bool isChartFormula,
                                             bool &changedOut,
                                             QString &unsupportedReasonOut);

    /// Build and validate a structural reference transformation plan from edit_excel_document args
    /// against an unmodified unpacked .xlsx directory. Returns false with a clear error message
    /// before any file is mutated if unsupported dependencies or invalid references are detected.
    static bool buildAndValidateFromArgs(const QString &workDir,
                                         const QJsonObject &args,
                                         AiExcelStructuralRefPlan &planOut,
                                         QString *errOut = nullptr);

    /// Apply cross-sheet formula rewrites, chart <c:f> updates (clearing stale caches),
    /// and workbook <definedName> updates for all validated ops in this plan.
    /// Also expands shared formulas on any sheet whose formulas reference shifted sheets.
    /// Note: target-sheet row/cell/merge shifts are performed alongside row insertion/deletion.
    static bool applyExternalDependents(const QString &workDir,
                                        const AiExcelStructuralRefPlan &plan,
                                        AiExcelStructuralRefStats &statsOut,
                                        QString *errOut = nullptr);

    /// Move conditional formatting, data validation, sort and other sqref-based metadata of one
    /// worksheet (including its x14 extensions) for a single row operation. With
    /// currentSheetName != targetSheetName only the formulas inside the rules are rewritten.
    static bool shiftWorksheetMetadata(QDomDocument &wsDom,
                                       const QString &currentSheetName,
                                       const QString &targetSheetName,
                                       const QStringList &sheetOrder,
                                       int thresholdRow1,
                                       int delta,
                                       bool *changedOut = nullptr,
                                       QString *errOut = nullptr);

    /// The same for xl/tables/tableN.xml: ref, autoFilter, sortState and stored formulas.
    static bool shiftTablePart(QDomDocument &tableDom,
                               const QString &tableSheetName,
                               const QString &targetSheetName,
                               const QStringList &sheetOrder,
                               int thresholdRow1,
                               int delta,
                               bool *changedOut = nullptr,
                               QString *errOut = nullptr);

    /// Expand all shared formulas (t="shared") in a worksheet DOM into standalone <f> formulas.
    /// Returns false if a slave shared formula references a missing master si.
    static bool expandSharedFormulasInWorksheet(QDomDocument &wsDom,
                                                const QString &sheetName,
                                                int *expandedCountOut,
                                                QString *errOut = nullptr,
                                                const QSet<int> *onlyGroups = nullptr);
};

#endif // AIEXCELWORKBOOKMODEL_H
