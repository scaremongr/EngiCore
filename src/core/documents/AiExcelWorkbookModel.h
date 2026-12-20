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

struct AICORE_EXPORT AiExcelDefinedName
{
    QString name;
    QString localSheetName;
    QString formulaRef;
    bool isExternal = false;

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
    AiExcelDependencyGraph graph;
    bool complete = false;
    QStringList limitations;
    QStringList parseErrors;

    const AiExcelSheetSnapshot *findSheet(const QString &sheetName) const;
    const AiExcelCellSnapshot *findCell(const QString &sheetName, const QString &cellRef) const;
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
    QStringList touchedSheets;
    QStringList touchedCharts;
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

    /// Expand all shared formulas (t="shared") in a worksheet DOM into standalone <f> formulas.
    /// Returns false if a slave shared formula references a missing master si.
    static bool expandSharedFormulasInWorksheet(QDomDocument &wsDom,
                                                const QString &sheetName,
                                                int *expandedCountOut,
                                                QString *errOut = nullptr);
};

#endif // AIEXCELWORKBOOKMODEL_H
