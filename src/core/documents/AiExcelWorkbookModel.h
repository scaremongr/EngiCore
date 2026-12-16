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

#endif // AIEXCELWORKBOOKMODEL_H
