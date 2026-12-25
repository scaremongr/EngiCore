#ifndef AIWORDSTRUCTUREEDITOR_H
#define AIWORDSTRUCTUREEDITOR_H

#include "AiCore_global.h"
#include "AiOoxmlPackage.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

class QDomElement;

struct AICORE_EXPORT AiWordStructureOp
{
    enum class Kind {
        DeleteBlock = 0,
        MoveBlock,
        EditCellTextPreservingChildren,
        InsertTableRow,
        DeleteTableRow,
        InsertTableColumn,
        DeleteTableColumn,
        SetColumnWidths,
        MergeCells,
        SplitCell
    };

    QString opId;
    Kind kind = Kind::DeleteBlock;
    QString partPath = QStringLiteral("word/document.xml");
    QString targetBlockPath;
    QString targetParaId;
    QString anchorBlockPath;
    bool insertBefore = true;
    int rowIndex = -1;
    int colIndex = -1;
    int endRowIndex = -1;
    int endColIndex = -1;
    QString cellText;
    QStringList rowTexts;
    QList<int> colWidthsDxa;
    int newColWidthDxa = 2000;
};

struct AICORE_EXPORT AiWordStructureEditRequest
{
    QString sourcePath;
    QString outputPath;
    QString expectedRevisionSha256;
    bool allowDropSignatures = false;
    bool overwriteDest = false;
    QList<AiWordStructureOp> ops;
};

struct AICORE_EXPORT AiWordStructureEditResult
{
    bool ok = false;
    QString outputPath;
    QString sourceRevisionSha256;
    int opsApplied = 0;
    QStringList appliedOpIds;
    AiOoxmlDraftCommitReport commitReport;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiWordStructureEditor
{
public:
    static bool validateTableGrid(const QDomElement &tblEl, QString *errOut = nullptr);
    static bool applyStructuralEdits(const AiWordStructureEditRequest &req,
                                     AiWordStructureEditResult &resOut);

    /// S2-05: Direct DOM-level table structural edit (InsertTableColumn / DeleteTableColumn /
    /// SetColumnWidths / MergeCells / SplitCell) with strict validateTableGrid post-check.
    static bool applyTableOpToDom(QDomDocument &dom,
                                  QDomElement &tblEl,
                                  const AiWordStructureOp &op,
                                  QString *errOut = nullptr);

    /// S2-05: Compiles an engineering/LaTeX formula (\frac, ^, _, \sqrt, \sum, Greek, \le, \ge, \cdot)
    /// into a native editable Word OMML element (<m:oMathPara> if displayBlock else <m:oMath>).
    static QDomElement buildOmmlMathFromLatex(QDomDocument &dom,
                                              const QString &latexOrExpr,
                                              bool displayBlock = true);

    static QString buildOmmlXmlString(const QString &latexOrExpr, bool displayBlock = true);
};

#endif // AIWORDSTRUCTUREEDITOR_H
