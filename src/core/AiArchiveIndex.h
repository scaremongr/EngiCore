#ifndef AIARCHIVEINDEX_H
#define AIARCHIVEINDEX_H

#include "AiCore_global.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

struct AiArchiveDocRecord {
    QString docKey;         // e.g. "plot:12345", "letter_in:99", "letter_out:100", "kb:42"
    QString sourceType;     // "plot" | "letter_in" | "letter_out" | "knowledge"
    int sourceId = 0;
    int projectId = 0;
    QString projectName;
    QString versionTag;     // dwg_version or updated_at for incremental skip
    QString code;
    QString sheet;
    QString section;
    QString title;
    QString extension;
    QString content;
};

struct AiArchiveSearchHit {
    QString docKey;
    QString sourceType;
    int sourceId = 0;
    int projectId = 0;
    QString projectName;
    QString code;
    QString sheet;
    QString section;
    QString title;
    QString extension;
    QString snippet;
    double score = 0.0;
};

struct AiArchiveStats {
    int totalDocs = 0;
    int plotDocs = 0;
    int correspondenceDocs = 0;
    int knowledgeDocs = 0;
    qint64 totalChars = 0;
    bool fts5Available = false;
    QString dbPath;
};

/// Local incremental SQLite FTS5 (with automatic pure-SQL fallback) full-text archive search index.
/// Thread-safe: opens an isolated named QSQLITE connection per operation in WAL mode.
/// Zero dependency on VProject GUI or PostgreSQL, so it runs freely on background worker threads and unit tests.
class AICORE_EXPORT AiArchiveIndex
{
public:
    static QString defaultDbPath();

    /// Ensures the SQLite database & schema exist. Sets *fts5Out if FTS5 virtual table is available.
    static bool ensureInitialized(const QString &dbPath = QString(), bool *fts5Out = nullptr, QString *errOut = nullptr);

    /// Returns map { docKey -> versionTag } for all already-indexed docs in a project (for incremental indexing).
    static QHash<QString, QString> loadIndexedVersions(int projectId, const QString &dbPath = QString());

    /// Upsert one or more documents into the index (updates both metadata table and FTS5 table).
    static bool upsertDocuments(const QList<AiArchiveDocRecord> &docs,
                                const QString &dbPath = QString(),
                                QString *errOut = nullptr);

    /// Full-text search across indexed contents with BM25 ranking and contextual snippets.
    static QList<AiArchiveSearchHit> search(const QString &query,
                                            int projectId = 0,
                                            const QString &extensionFilter = QString(),
                                            const QString &sourceTypeFilter = QString(),
                                            int limit = 15,
                                            const QString &dbPath = QString(),
                                            bool *usedFts5Out = nullptr,
                                            QString *errOut = nullptr);

    /// Returns summary statistics (all projects if projectId <= 0, or a specific project).
    static AiArchiveStats stats(int projectId = 0, const QString &dbPath = QString());

    /// Helper: flatten structured JSON from AiCadOfficeEngine::readDocumentContent into plain searchable text.
    static QString flattenReadResultToText(const QJsonObject &readResult);
};

#endif // AIARCHIVEINDEX_H
