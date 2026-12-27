#ifndef AIWORDPROENGINE_H
#define AIWORDPROENGINE_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>

class QDomDocument;
class QDomElement;

/// Advanced OOXML Word engineering engine for AiLib (zero Python, pure C++/Qt):
///  - inspectWordStructure: indexed outline of headings/sections/paragraphs/tables/images,
///    Custom Properties (DOCPROPERTY), Content Controls (<w:sdt>), and existing comments.
///  - applyAdvancedEdits: targeted in-place table cell/row/table edits, section replacement,
///    positional block insertion, element/section deletion, DOCPROPERTY/SDT updates,
///    margin Word Comments (word/comments.xml), and Track Changes (<w:del>/<w:ins>).
///  - reviewWordDocument: dedicated norm-control & GIP review mode (Comments + Track Changes).
///  - mergeWordDocuments: merges multiple .docx/.doc/.rtf files into a single volume with
///    collision-free media/relationship remapping and section/page breaks.
class AICORE_EXPORT AiWordProEngine
{
public:
    using RenderBlocksCallback = std::function<QString(const QJsonArray &blocks, bool isLandscape)>;

    struct AdvancedEditStats {
        int cellsEdited = 0;
        int tableRowsInserted = 0;
        int tableRowsDeleted = 0;
        int tablesReplaced = 0;
        int sectionsReplaced = 0;
        int insertionsApplied = 0;
        int elementsDeleted = 0;
        int docPropertiesUpdated = 0;
        int commentsAdded = 0;
        int trackedChangesApplied = 0;
        int textRunsFormatted = 0;
        int paragraphsFormatted = 0;
        int tablesFormatted = 0;
        int pageSetupUpdated = 0;
        QStringList warnings;
    };

    static QJsonObject inspectWordStructure(const QJsonObject &args);
    static QJsonObject reviewWordDocument(const QJsonObject &args);
    static QJsonObject mergeWordDocuments(const QJsonObject &args);

    /// Called by AiCadOfficeEngine::editWordDocument on an unpacked .docx work directory.
    static void applyAdvancedEditsToWorkDir(const QString &workDir,
                                            QDomDocument &docDom,
                                            const QJsonObject &args,
                                            bool isLandscape,
                                            const RenderBlocksCallback &renderBlocks,
                                            AdvancedEditStats &statsOut);

    /// Applies tracked-changes replacements (<w:del>/<w:ins>) directly to a DOM.
    static int applyTrackedReplacementsToDom(QDomDocument &dom,
                                             const QJsonObject &replacements,
                                             const QString &author,
                                             int &nextRevId);

    /// Updates docProps/custom.xml (DOCPROPERTY) and matching <w:sdt> Content Controls.
    static int applyDocPropertiesToWorkDir(const QString &workDir,
                                           QDomDocument &docDom,
                                           const QJsonObject &props);

    /// Adds real Word margin comments (word/comments.xml + <w:commentRangeStart/End>).
    static int applyCommentsToWorkDir(const QString &workDir,
                                      QDomDocument &docDom,
                                      const QJsonArray &commentsArr,
                                      const QString &defaultAuthor,
                                      QStringList &warnings);

    /// Schema-valid insertion of <w:trackRevisions/> into word/settings.xml.
    static void enableTrackRevisionsInSettings(const QString &workDir);

    /// Unified table collector matching inspectWordStructure table_index numbering
    /// (top-level <w:tbl> in <w:body> and direct <w:tbl> inside top-level <w:sdt>, excluding nested tables).
    static QList<QDomElement> collectIndexedTables(const QDomElement &body);

    /// Cleans cloned <w:tr> before insertion (strips <w:tblHeader/> and <w:vMerge/>).
    static void prepareClonedTableRow(QDomElement &tr);

    /// Writes the text into the cell at a visual column; false when the table has no such cell.
    static bool setTableCellText(QDomDocument &dom, const QDomElement &tbl, int row, int col, const QString &text);

private:
    static QJsonObject makeOk(const QJsonValue &result);
    static QJsonObject makeError(const QString &message);
};

#endif // AIWORDPROENGINE_H
