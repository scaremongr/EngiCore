#ifndef AIWORDDOCUMENTMODEL_H
#define AIWORDDOCUMENTMODEL_H

#include "AiCore_global.h"
#include "AiOoxmlPackage.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiWordLocator
{
    QString revisionSha256;
    QString partPath;
    QString blockPath;
    QString paraId;
    bool paraIdUnique = false;
    QString expectedFragment;
    int startOffset = 0;
    int endOffset = 0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordTextSpan
{
    int textStart = 0;
    int textLength = 0;
    int runIndex = -1;
    QString xmlNodePath;
    QString kind;
    QString text;
    QString hyperlinkRelId;
    QString hyperlinkTarget;
    QString revisionId;
    QString revisionAuthor;
    QString revisionDate;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordField
{
    QString instruction;
    QString cachedResult;
    bool isComplex = false;
    QString partPath;
    QString blockPath;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordTrackedChange
{
    QString id;
    QString kind;
    QString author;
    QString date;
    QString text;
    AiWordLocator locator;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordComment
{
    QString id;
    QString author;
    QString initials;
    QString date;
    QString text;
    QString anchorPartPath;
    QString anchorBlockPath;

    QJsonObject toJson() const;
};

struct AiWordBlock;

struct AICORE_EXPORT AiWordParagraph
{
    AiWordLocator locator;
    QString text;
    QString deletedText;
    QString styleId;
    int headingLevel = 0;
    int sectionIndex = 0;
    QString parentHeadingText;
    int parentHeadingBlockIndex = -1;
    bool hasDrawing = false;
    bool hasMath = false;
    bool hasPageBreak = false;
    bool hasSectionBreak = false;
    QStringList bookmarkNames;
    QStringList footnoteIds;
    QStringList endnoteIds;
    QList<AiWordTextSpan> spans;
    QList<AiWordTextSpan> deletedSpans;
    /// What a reader sees: powers, formulas, symbols, note marks, text boxes and hidden text written out. "text" stays the raw run text for locators.
    QString readable;
    QString numberText; ///< automatic number as Word shows it
    QStringList hiddenTexts;
    QList<QPair<QString, QString>> links; ///< text and external address

    QJsonObject toJson(bool includeSpans = false) const;
};

struct AICORE_EXPORT AiWordTableCell
{
    int rowIndex = 0;
    int colIndex = 0;
    int gridCol = 0; ///< first column on the table grid
    int gridSpan = 1;
    QString vMerge;
    QList<AiWordBlock> blocks;

    QString readableText() const;
    QString plainText() const;
    int nestedTableCount() const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordTableRow
{
    int rowIndex = 0;
    bool isHeader = false;
    QList<AiWordTableCell> cells;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordTable
{
    AiWordLocator locator;
    int tableIndex = -1;
    int nestingDepth = 0;
    int sectionIndex = 0;
    QString parentHeadingText;
    int parentHeadingBlockIndex = -1;
    QList<int> gridColWidthsDxa;
    QList<AiWordTableRow> rows;
    int totalCols = 0;
    bool hasMergedCells = false;
    int nestedTablesCount = 0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordBlock
{
    enum class Kind {
        Paragraph = 0,
        Table,
        ContentControl
    };

    Kind kind = Kind::Paragraph;
    int orderIndex = 0;
    int sectionIndex = 0;
    QString parentHeadingText;
    int parentHeadingBlockIndex = -1;
    QString sdtTag;
    QString sdtAlias;
    AiWordParagraph paragraph;
    AiWordTable table;
    QList<AiWordBlock> sdtBlocks;

    QString readableText() const;
    QString plainText() const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordPartModel
{
    QString partPath;
    QString partRole;
    QList<AiWordBlock> blocks;

    QString plainText() const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordNote
{
    QString id;
    QString noteKind;
    QString noteType;
    int number = 0; ///< place among the notes of the text, from 1
    QString text;
    QList<AiWordBlock> blocks;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiWordDocumentModel
{
public:
    static bool loadFromFile(const QString &docxPath,
                             AiWordDocumentModel &outModel,
                             QString *errOut = nullptr,
                             const AiOoxmlLimits &limits = AiOoxmlArchive::effectiveDefaultLimits());

    static bool loadFromPackage(const AiOoxmlPackage &pkg,
                                AiWordDocumentModel &outModel,
                                QString *errOut = nullptr);

    QString sourcePath;
    QString revisionSha256;
    AiOoxmlPackageAudit packageAudit;
    QHash<QString, int> headingLevelsByStyleId;
    QHash<int, QString> styleIdByHeadingLevel;
    AiWordPartModel mainBody;
    QList<AiWordPartModel> headers;
    QList<AiWordPartModel> footers;
    QList<AiWordNote> footnotes;
    QList<AiWordNote> endnotes;
    QList<AiWordComment> comments;
    QList<AiWordField> fields;
    QList<AiWordTrackedChange> trackedChanges;
    QHash<QString, QString> customProperties;
    int sectionsCount = 1;
    bool complete = false;
    QStringList unsupportedFeatures;
    QStringList limitations;
    QStringList parseErrors;

    QList<const AiWordTable *> topLevelTables() const;
    const AiWordParagraph *findParagraphByLocator(const AiWordLocator &locator,
                                                  bool *ambiguousOut = nullptr) const;
    QJsonObject toSummaryJson() const;
};

#endif // AIWORDDOCUMENTMODEL_H
