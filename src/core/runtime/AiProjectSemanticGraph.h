#ifndef AIPROJECTSEMANTICGRAPH_H
#define AIPROJECTSEMANTICGRAPH_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

class IAiHostBridge;

/// Exact source locator for an entity inside a multi-format engineering project package.
struct AICORE_EXPORT AiGraphLocator {
    QString filePath;
    int hostDocId = 0;
    QString sheetOrLayout;
    int pageNumber = 0;
    QString dwgHandle;
    QString cellRef;
    QString paragraphId;
    QString ifcGlobalId;
    QString layerName;
    QList<double> bbox;

    QJsonObject toJson() const;
    static AiGraphLocator fromJson(const QJsonObject &obj);
    QString humanLabel() const;
};

/// Indexed engineering entity (equipment mark, ESKD code, title block, spec item, axis, room,
/// XRef, IFC element/system/storey, STEP part, DOCX section, PDF remark, DWG layer, etc.).
struct AICORE_EXPORT AiGraphEntity {
    QString entityId;
    QString docKey;
    QString entityKind;
    QString rawKey;
    QString normalizedKey;
    QString displayName;
    QString textSnippet;
    bool hasQuantity = false;
    double quantity = 0.0;
    QString unit;
    QString revisionTag;
    QJsonObject extra;
    AiGraphLocator locator;

    QJsonObject toJson() const;
};

/// Directed semantic edge between entities/documents in the project graph:
/// "defines" | "references" | "quantifies_in_spec" | "xref_depends_on" |
/// "supersedes_rev" | "located_on_axis_or_room".
struct AICORE_EXPORT AiGraphEdge {
    QString fromEntityId;
    QString toEntityId;
    QString fromDocKey;
    QString toDocKey;
    QString edgeKind;
    QString linkKey;
    double confidence = 1.0;
    QString evidence;
    bool resolved = true;

    QJsonObject toJson() const;
};

/// Metadata & incremental cache record for one indexed file or DMS document.
struct AICORE_EXPORT AiGraphDocumentRecord {
    QString docKey;
    QString sourceKind; // "local_file" | "host_dms"
    QString filePath;
    int hostDocId = 0;
    int projectId = 0;
    QString format;     // "dwg" | "dxf" | "xlsx" | "docx" | "pdf" | "ifc" | "step" | "json"
    qint64 fileSize = 0;
    qint64 mtimeMs = 0;
    int fileVersionMax = 0;
    QString sha256;
    QString docCode;
    QString docTitle;
    QString docStage;
    QString docSheet;
    QString docRevision;
    QString status;     // "ok" | "error" | "skipped"
    QString errorText;
    qint64 indexedAtMs = 0;
    qint64 parseMs = 0;

    QJsonObject toJson() const;
};

/// Controls incremental indexing bounds and feature toggles.
struct AICORE_EXPORT AiProjectGraphIndexOptions {
    int maxFiles = 500;
    qint64 maxFileBytes = 64LL * 1024LL * 1024LL;
    int maxElapsedMs = 120000;
    int maxEntitiesPerFile = 4000;
    bool enablePdfOcr = false;
    bool forceDisableFts5 = false;
    QStringList allowedExtensions;
    QStringList onlyFiles;
};

/// Result summary of an incremental indexing pass.
struct AICORE_EXPORT AiProjectGraphIndexStats {
    bool ok = false;
    bool cancelled = false;
    bool usedFts5 = false;
    bool limitHit = false;
    int totalDocuments = 0;
    int parsedDocuments = 0;
    int skippedUnchangedDocuments = 0;
    int removedDocuments = 0;
    int failedDocuments = 0;
    int totalEntities = 0;
    int totalEdges = 0;
    qint64 elapsedMs = 0;
    QStringList updatedDocKeys;
    QStringList removedDocKeys;
    QStringList warnings;
    QString error;

    QJsonObject toJson() const;
};

/// Parameters for ranked cross-project entity search.
struct AICORE_EXPORT AiGraphSearchRequest {
    QString query;
    QStringList entityKinds;
    QStringList formats;
    int limit = 30;
    bool forceLikeFallback = false;
};

struct AICORE_EXPORT AiGraphSearchHit {
    AiGraphEntity entity;
    double score = 0.0;
    QString matchReason;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiGraphSearchResult {
    bool ok = false;
    bool usedFts5 = false;
    QString query;
    QString normalizedQuery;
    int totalDocumentsIndexed = 0;
    int matchedDocumentsCount = 0;
    QList<AiGraphSearchHit> hits;
    qint64 elapsedMs = 0;
    QString error;

    QJsonObject toJson() const;
};

/// Parameters & result for 1..N-hop Impact Analysis ("what is affected if entity/file changes").
struct AICORE_EXPORT AiGraphImpactRequest {
    QString target;       // entity mark, ESKD code, axis, doc code, or file path/name
    int maxHops = 2;      // clamped to 1..4
    int maxNodes = 200;
};

struct AICORE_EXPORT AiGraphAffectedDocument {
    QString docKey;
    QString filePath;
    int hostDocId = 0;
    QString format;
    QString docCode;
    QString docRevision;
    int hopDistance = 0;
    QStringList reasons;
    QList<AiGraphEntity> matchedEntities;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiGraphImpactResult {
    bool ok = false;
    QString target;
    QString normalizedTarget;
    int maxHops = 2;
    QList<AiGraphEntity> seedEntities;
    QList<AiGraphAffectedDocument> affectedDocuments;
    QList<AiGraphEdge> traversedEdges;
    QStringList recommendedChecks;
    qint64 elapsedMs = 0;
    QString error;

    QJsonObject toJson() const;
};

/// Single integrity / revision / consistency finding from health_and_revisions.
struct AICORE_EXPORT AiGraphHealthIssue {
    QString code;        // "broken_reference" | "unresolved_xref" | "quantity_conflict" | "power_conflict" | "revision_mismatch"
    QString severity;    // "error" | "warning" | "info"
    QString linkKey;
    QString summary;
    AiGraphLocator locatorA;
    AiGraphLocator locatorB;
    QJsonObject details;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiGraphHealthReport {
    bool ok = false;
    int totalDocuments = 0;
    int totalEntities = 0;
    int totalEdges = 0;
    int brokenReferencesCount = 0;
    int unresolvedXrefsCount = 0;
    int quantityConflictsCount = 0;
    int powerConflictsCount = 0;
    int revisionMismatchesCount = 0;
    QList<AiGraphHealthIssue> issues;
    qint64 elapsedMs = 0;
    QString error;

    QJsonObject toJson() const;
};

/// Incremental SQLite + FTS5 semantic graph ("LSP for an engineering project")
/// across DWG/DXF, XLSX, DOCX, PDF, and IFC/STEP documents (local folder or DMS via IAiHostBridge).
class AICORE_EXPORT AiProjectSemanticGraph
{
public:
    explicit AiProjectSemanticGraph(const QString &dbPath);

    QString dbPath() const { return mDbPath; }
    bool ensureInitialized(bool forceDisableFts5 = false,
                           bool *fts5AvailableOut = nullptr,
                           QString *errOut = nullptr) const;

    /// Normalizes engineering marks, ESKD decimal designations, sheet codes, axes, and rooms
    /// with Cyrillic/Latin visual homoglyph folding (А/A, В/B, С/C, Е/E, К/K, М/M, Н/H, О/O, Р/P, Т/T, Х/X).
    static QString normalizeEngineeringKey(const QString &raw);
    static QString canonicalDocKeyForFile(const QString &filePath);
    static QString canonicalDocKeyForHostDoc(int hostDocId);
    static QString defaultDbPathForProjectRoot(const QString &projectRoot);

    AiProjectGraphIndexStats indexDirectory(const QString &rootDir,
                                            const AiProjectGraphIndexOptions &opts = {});
    AiProjectGraphIndexStats indexFiles(const QStringList &filePaths,
                                        const AiProjectGraphIndexOptions &opts = {},
                                        bool pruneMissing = false);
    AiProjectGraphIndexStats indexHostProject(IAiHostBridge *host,
                                              int projectId,
                                              const QString &sectionFilter = QString(),
                                              const AiProjectGraphIndexOptions &opts = {});

    QList<AiGraphDocumentRecord> listDocuments() const;
    QList<AiGraphEntity> entitiesForDocument(const QString &docKey) const;
    QList<AiGraphEdge> edgesForDocument(const QString &docKey) const;
    QList<AiGraphEdge> allEdges() const;
    QList<AiGraphEntity> findEntitiesByNormalizedKey(const QString &key) const;
    QList<AiGraphEntity> fullTextSearch(const QString &queryText,
                                        int limit = 50,
                                        bool *usedFts5Out = nullptr,
                                        bool forceLikeFallback = false) const;

    AiGraphSearchResult search(const AiGraphSearchRequest &req) const;
    AiGraphImpactResult analyzeImpact(const AiGraphImpactRequest &req) const;
    AiGraphHealthReport checkHealthAndRevisions() const;

private:
    QString mDbPath;
};

#endif // AIPROJECTSEMANTICGRAPH_H
