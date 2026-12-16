#ifndef AIPROJECTKNOWLEDGEINDEX_H
#define AIPROJECTKNOWLEDGEINDEX_H

#include "AiCore_global.h"
#include "contracts/AiCoreContracts.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

/// Versioned, source-bound, confirmed project knowledge record stored in SQLite + FTS5 (AG09).
struct AICORE_EXPORT AiVersionedKnowledgeEntry {
    QString entryId;
    QString projectId;
    int version = 1;
    QString title;
    QString marks;   // e.g. "КЖ-1 ОВиК HVAC"
    QString content;
    AiDocumentRef sourceRef;
    bool confirmed = true;
    qint64 expiresAtUtcMs = 0; // <= 0 means no expiration
    bool superseded = false;
    int supersededByVersion = 0;
    qint64 updatedAtUtcMs = 0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiKnowledgeQueryHit {
    AiVersionedKnowledgeEntry entry;
    double score = 0.0;
    bool matchedViaFts5 = false;
    QString snippet;
};

struct AICORE_EXPORT AiKnowledgeQueryStats {
    bool usedFts5 = false;
    int fallbackRowsScanned = 0;
    double latencyMs = 0.0;
    int excludedWrongProject = 0;
    int excludedWrongDocVersion = 0;
    int excludedExpired = 0;
};

struct AICORE_EXPORT AiKnowledgeBenchmarkCase {
    QString queryText;
    QString expectedEntryId;
};

struct AICORE_EXPORT AiRetrievalBenchmarkMetrics {
    int topK = 5;
    int totalQueries = 0;
    int hitsInTopK = 0;
    double recallAtK = 0.0;
    double mrrAtK = 0.0;
    double avgLatencyMs = 0.0;
    double p95LatencyMs = 0.0;
    int fts5Queries = 0;
    int fallbackScansUsed = 0;

    QJsonObject toJson() const;
};

/// SQLite FTS5 index of versioned project knowledge enforcing strict project isolation,
/// document revision matching, expiration, rollback, and bounded fallback scanning (AG09).
class AICORE_EXPORT AiProjectKnowledgeIndex
{
public:
    explicit AiProjectKnowledgeIndex(const QString &dbPath);

    QString dbPath() const { return mDbPath; }
    bool ensureInitialized(QString *errOut = nullptr) const;

    /// Inserts or updates `entryId` with a monotonically increasing version, superseding prior
    /// active versions and updating the FTS5 index atomically.
    bool upsertEntry(const AiVersionedKnowledgeEntry &entry,
                     int *assignedVersionOut = nullptr,
                     QString *errOut = nullptr);

    /// Rolls back `entryId` in `projectId` to `targetVersion` as the active non-superseded version.
    bool revertKnowledgeVersion(const QString &projectId,
                                const QString &entryId,
                                int targetVersion,
                                QString *errOut = nullptr);

    QList<AiVersionedKnowledgeEntry> historyForEntry(const QString &projectId,
                                                     const QString &entryId) const;

    /// Queries FTS5 index with strict project isolation, revision matching, and capped fallback scan.
    QList<AiKnowledgeQueryHit> query(const QString &projectId,
                                     const QString &queryText,
                                     const QList<AiDocumentRef> &activeDocRevisions,
                                     qint64 nowUtcMs = 0,
                                     int maxResults = 5,
                                     int maxFallbackScan = 50,
                                     AiKnowledgeQueryStats *statsOut = nullptr) const;

    /// Measures Top-K recall, MRR@K, and latency over a set of multilingual engineering queries.
    AiRetrievalBenchmarkMetrics benchmarkRetrievalTopK(const QString &projectId,
                                                       const QList<AiKnowledgeBenchmarkCase> &cases,
                                                       const QList<AiDocumentRef> &activeDocRevisions,
                                                       qint64 nowUtcMs = 0,
                                                       int topK = 5,
                                                       int maxFallbackScan = 50) const;

private:
    QString mDbPath;
};

#endif // AIPROJECTKNOWLEDGEINDEX_H
