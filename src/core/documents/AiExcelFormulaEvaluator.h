#ifndef AIEXCELFORMULAEVALUATOR_H
#define AIEXCELFORMULAEVALUATOR_H

#include "AiCore_global.h"
#include "AiExcelWorkbookModel.h"
#include "AiOoxmlPackage.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiExcelEvalValue
{
    enum class Kind {
        Empty = 0,
        Number,
        String,
        Bool,
        Error,
        Unknown
    };

    Kind kind = Kind::Empty;
    double numberValue = 0.0;
    QString stringValue;
    bool boolValue = false;
    QString errorCode;
    QString unknownReason;

    QString toDisplayString() const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiExcelEvalCellResult
{
    QString address;
    QString sheetName;
    QString cellRef;
    QString formula;
    QString status; // "evaluated" | "error" | "requires_external_recalc"
    AiExcelEvalValue computed;
    bool hadCachedValue = false;
    QString cachedValue;
    bool staleCache = false;
    bool dependsOnHiddenRows = false;
    QStringList hiddenRowCells;
    QString reason;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiExcelWorkbookEvalReport
{
    bool ok = false;
    QString sourcePath;
    QString revisionSha256;
    QHash<QString, AiExcelEvalCellResult> cellsByAddress;
    QStringList staleCacheAddresses;
    QStringList requiresExternalRecalcAddresses;
    QStringList errorAddresses;
    QStringList hiddenRowDependentAddresses;
    QString error;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiExcelCellEditOp
{
    enum class Kind {
        SetNumber = 0,
        SetText,
        SetFormula,
        ClearCell
    };

    QString sheetName;
    QString cellRef;
    Kind kind = Kind::SetNumber;
    double numberValue = 0.0;
    QString textValue;
    QString formula;
    bool hasExpectedOldValue = false;
    QString expectedOldValue;
    bool hasExpectedOldFormula = false;
    QString expectedOldFormula;
};

struct AICORE_EXPORT AiExcelDependentDelta
{
    QString address;
    QString formula;
    QString oldDisplayValue;
    QString newDisplayValue;
    QString status;
    QString reason;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiExcelTargetedEditRequest
{
    QString sourcePath;
    QString outputPath;
    QString expectedRevisionSha256;
    bool allowDropSignatures = false;
    bool overwriteDest = false;
    bool updateComputedCaches = true;
    QList<AiExcelCellEditOp> edits;
};

struct AICORE_EXPORT AiExcelTargetedEditResult
{
    bool ok = false;
    QString outputPath;
    QString sourceRevisionSha256;
    int cellsEdited = 0;
    int dependentCellsRecalculated = 0;
    int dependentCellsRequiringExternalRecalc = 0;
    QList<AiExcelDependentDelta> dependentChanges;
    AiExcelWorkbookEvalReport afterEval;
    AiOoxmlDraftCommitReport commitReport;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiExcelFormulaEvaluator
{
public:
    static bool evaluateWorkbook(const AiExcelWorkbookModel &model,
                                 AiExcelWorkbookEvalReport &reportOut);

    static bool evaluateFile(const QString &xlsxPath,
                             AiExcelWorkbookEvalReport &reportOut,
                             QString *errOut = nullptr);

    static bool applyTargetedEdits(const AiExcelTargetedEditRequest &req,
                                   AiExcelTargetedEditResult &resOut);
};

#endif // AIEXCELFORMULAEVALUATOR_H
