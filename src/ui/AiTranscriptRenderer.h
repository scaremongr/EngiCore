#ifndef AITRANSCRIPTRENDERER_H
#define AITRANSCRIPTRENDERER_H

#include "AiCoreUi_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>

class QTextDocument;

enum class AiExecutionMode {
    PlanStaging = 0, // Safe default: no DB writes until manual review & approval; files generated in local staging dir
    AskBeforeWrite,  // Prompt QMessageBox before every write action
    Autonomous       // Execute all actions immediately without prompts
};

struct AiChatImageItem {
    QString filePath;
    QString caption;
    QString sourceTool;
    QString targetKey;
    bool isAuxiliaryModel = false;
    QString sourceDwgPath;
    QString sourceLayout;
    int sourcePlotId = 0;
    QString sourceDocumentPath;
};

struct AiChatFileCard {
    QString filePath;
    QString label;
    QString kind; // docx, xlsx, pdf, dwg, md, other
    qint64 sizeBytes = 0;
    QString targetKey; // Logical document/plot identity (e.g. "plot:12345" or canonical path) for iterative superseding
    int versionNum = 0;      // 1, 2, 3... when regenerated across turns
    bool isInput = false;    // the tool only read this file: a link to it is fine, a result it is not
    bool superseded = false; // true when a newer version of the same deliverable exists later in the chat
    QString sourceInputPath; // Canonical path of the input document this file was derived/edited from (cross-turn lineage)
    QString slotId;          // Authoritative AiSessionDeliverables slot ID ("doc_1", "doc_2", ...)
    QString sourceTool;      // Tool that produced this revision
    QString replacesFile;    // Explicit replaces_file hint from tool arguments (if any)
};

struct AiStagedAction {
    QString id;
    QString toolName;
    QJsonObject arguments;
    QString summary;
    QString previewFilePath;
    QList<QPair<QString, QString>> companionImages; // (filePath, caption) e.g. Visual Diff PNG, Composite Coordination PNG
    bool selected = true;
    QString baseFilePath;
    QString draftTxId;
    QString draftJournalPath;
    QString verifiedDraftSha256;
    QJsonObject verificationOutcomeJson;
    QStringList blockReasons;
};

struct AiToolLogEntry {
    QString toolName;
    QString friendlyName;
    QString targetSummary;
    QString outcomeSummary;
    QString argsPretty;
    QString resultPretty;
    bool ok = false;
    bool staged = false;
    QString shortError;
    QList<AiChatImageItem> images;
    QList<AiChatFileCard> files;
};

struct AiTranscriptEntry {
    enum class Kind { Message, SystemNote, ToolLog, Thinking };
    Kind kind = Kind::Message;
    QString roleTitle;
    QString rawText;       // plain/markdown for Message & Thinking, HTML for SystemNote
    bool isUser = false;
    bool isError = false;
    int toolLogIndex = -1;
    int thinkingIndex = -1;
    QList<AiChatImageItem> images;
    QList<AiChatFileCard> files;
};

struct AICOREUI_EXPORT AiCapturedTable {
    QStringList headers;
    QList<QStringList> rows;

    QString toTsv() const;
    QString toHtml() const;
};

struct AiCapturedCodeBlock {
    QString language;
    QString code;
};

struct AiExecutedPlanOutcome {
    QString stagedId;
    QString toolName;
    QString summary;
    bool ok = false;
    QJsonObject resultObj;
    QString error;
};

class AICOREUI_EXPORT AiTranscriptRenderer
{
public:
    static QString friendlyToolName(const QString &toolName);

    static QString documentStyleSheet(bool dark, int fontPointSize);

    static QString formatMarkdownToHtml(const QString &plainOrMarkdown,
                                        bool dark,
                                        QList<AiCapturedTable> *capturedTables = nullptr,
                                        QList<AiCapturedCodeBlock> *capturedCode = nullptr);

    static QString renderEntryHtml(const AiTranscriptEntry &entry,
                                   const QList<AiToolLogEntry> &toolLogs,
                                   bool dark,
                                   QList<AiCapturedTable> *capturedTables = nullptr,
                                   QList<AiCapturedCodeBlock> *capturedCode = nullptr,
                                   int entryIndex = -1);

    /// Creates (and caches) a lightweight base64 data URI thumbnail for inline QTextBrowser display.
    static QString makeThumbnailDataUri(const QString &filePath, int maxW = 210, int maxH = 140);

    /// Renders a responsive row of clickable thumbnail cards wrapped in <a href="linkPrefix/i">.
    static QString renderImageStripHtml(const QList<AiChatImageItem> &images,
                                        const QString &linkPrefix,
                                        bool dark);

    static bool isContextualArtifactExtension(const QString &ext);
    static QString makeArtifactActionUrl(const QString &host, const QString &localPath);

    /// Renders compact clickable cards for generated/exported deliverable files.
    static QString renderFileCardsHtml(const QList<AiChatFileCard> &files,
                                       const QString &openPrefix,
                                       const QString &revealPrefix,
                                       bool dark,
                                       const QString &previewPrefix = QString(),
                                       const QString &editDwgPrefix = QString());

    /// Converts Markdown text (headings, paragraphs, lists, tables, code blocks) into structured
    /// buildGostDocx blocks for 1-click export of any assistant message to Word (.docx).
    static QJsonArray markdownToDocxBlocks(const QString &markdown);

    /// Returns index in `existing` that should be replaced (superseded) by `incoming` staged upload
    /// instead of creating duplicate draft uploads during iterative generation/refinement, or -1 to append.
    static int stagedUploadSupersedeIndex(const QList<AiStagedAction> &existing,
                                          const AiStagedAction &incoming,
                                          const QString &sourceDraftPath = QString(),
                                          const QSet<QString> &currentTurnActionIds = {});

    /// Builds a structured system-context note informing the LLM about user-approved/applied Plan actions
    /// (with real created DB IDs, tree branches, and versions) so the assistant knows what is already saved.
    static QString formatPlanExecutionContextNote(const QList<AiExecutedPlanOutcome> &outcomes,
                                                  const QList<AiStagedAction> &remainingStaged);

    /// Builds a structured system-context note informing the LLM when the user discards/modifies staged Plan items.
    static QString formatPlanDiscardContextNote(const QStringList &discardedSummaries,
                                                const QList<AiStagedAction> &remainingStaged,
                                                bool discardedAll = true);

    static QString renderStreamingPreviewHtml(const QString &roleTitle,
                                              const QString &partialMarkdown,
                                              bool dark,
                                              const QString &partialReasoning = QString());

    /// Returns the farthest offset >= fromOffset ending at a complete top-level Markdown block
    /// (outside fenced code blocks, delimited by a blank line) safe to commit statically during streaming.
    static int findSafeMarkdownCommitEnd(const QString &markdown, int fromOffset = 0);

    static QString renderStreamingHeaderHtml(const QString &roleTitle,
                                             bool dark,
                                             const QString &partialReasoning = QString());

    static QString renderStreamingChunkHtml(const QString &markdownChunk,
                                            bool dark,
                                            bool withCursor = false);

    /// Appends an HTML chat block into `doc` at the root frame end with a completely reset,
    /// left-aligned QTextBlockFormat/QTextCharFormat and detached from any previous QTextList or table cell
    /// (prevents Qt QTextBrowser::append() from leaking text-align:center or list/div indents across blocks).
    static void appendCleanHtml(QTextDocument *doc, const QString &html);

    /// Sanitizes block alignment & margins for all non-table blocks in `doc` starting from `fromBlockNumber`.
    static void sanitizeDocumentBlocks(QTextDocument *doc, int fromBlockNumber = 0);
};

#endif // AITRANSCRIPTRENDERER_H
