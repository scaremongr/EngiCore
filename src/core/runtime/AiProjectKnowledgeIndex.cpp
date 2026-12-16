#include "AiProjectKnowledgeIndex.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace {

class ScopedKnowledgeDb
{
public:
    explicit ScopedKnowledgeDb(const QString &dbPath)
        : mConnName(QStringLiteral("ag09_pk_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(12)))
    {
        QDir().mkpath(QFileInfo(dbPath).absolutePath());
        mDb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), mConnName);
        mDb.setDatabaseName(dbPath);
        mOpen = mDb.open();
        if (mOpen) {
            QSqlQuery pq(mDb);
            pq.exec(QStringLiteral("PRAGMA journal_mode=WAL;"));
            pq.exec(QStringLiteral("PRAGMA synchronous=NORMAL;"));
            pq.exec(QStringLiteral("PRAGMA busy_timeout=5000;"));
        } else {
            mErr = mDb.lastError().text();
        }
    }

    ~ScopedKnowledgeDb()
    {
        if (mDb.isOpen()) mDb.close();
        mDb = QSqlDatabase();
        QSqlDatabase::removeDatabase(mConnName);
    }

    bool isOpen() const { return mOpen; }
    QSqlDatabase &db() { return mDb; }
    QString lastError() const { return mErr; }

private:
    QString mConnName;
    QSqlDatabase mDb;
    bool mOpen = false;
    QString mErr;
};

bool ensureSchema(QSqlDatabase &db, bool *fts5Out, QString *errOut)
{
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS project_knowledge_versions ("
            "  row_key TEXT PRIMARY KEY,"
            "  entry_id TEXT NOT NULL,"
            "  project_id TEXT NOT NULL,"
            "  version INTEGER NOT NULL,"
            "  title TEXT NOT NULL,"
            "  marks TEXT,"
            "  content TEXT NOT NULL,"
            "  doc_logical_id TEXT,"
            "  doc_revision TEXT,"
            "  doc_sha256 TEXT,"
            "  doc_display_path TEXT,"
            "  confirmed INTEGER NOT NULL DEFAULT 1,"
            "  expires_at_utc_ms INTEGER NOT NULL DEFAULT 0,"
            "  superseded INTEGER NOT NULL DEFAULT 0,"
            "  superseded_by_version INTEGER NOT NULL DEFAULT 0,"
            "  updated_at_utc_ms INTEGER NOT NULL DEFAULT 0"
            ");"))) {
        if (errOut) *errOut = q.lastError().text();
        return false;
    }
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_pk_proj_active ON project_knowledge_versions(project_id, superseded, confirmed);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_pk_entry_ver ON project_knowledge_versions(project_id, entry_id, version);"));

    bool hasFts5 = false;
    {
        QSqlQuery fq(db);
        if (fq.exec(QStringLiteral(
                "CREATE VIRTUAL TABLE IF NOT EXISTS project_knowledge_fts USING fts5("
                "  row_key UNINDEXED,"
                "  project_id UNINDEXED,"
                "  title,"
                "  marks,"
                "  content,"
                "  tokenize='unicode61'"
                ");"))) {
            hasFts5 = true;
        }
    }
    if (fts5Out) *fts5Out = hasFts5;
    return true;
}

QString rowKeyFor(const QString &projectId, const QString &entryId, int version)
{
    return QStringLiteral("%1::%2::v%3").arg(projectId, entryId).arg(version);
}

QStringList extractTokens(const QString &queryText)
{
    static const QRegularExpression tokRe(QStringLiteral("[\\p{L}\\p{N}_]+"));
    QStringList tokens;
    QRegularExpressionMatchIterator it = tokRe.globalMatch(queryText);
    while (it.hasNext()) {
        const QString tok = it.next().captured(0).trimmed();
        if (!tok.isEmpty() && !tokens.contains(tok, Qt::CaseInsensitive)) {
            tokens << tok;
        }
    }
    return tokens;
}

QString buildFts5MatchExpr(const QStringList &tokens)
{
    QStringList parts;
    for (const QString &t : tokens) {
        QString escaped = t;
        escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        parts << QStringLiteral("\"%1\"*").arg(escaped);
    }
    return parts.join(QStringLiteral(" AND "));
}

bool docMatchesRevisionFilter(const AiDocumentRef &sourceRef, const QList<AiDocumentRef> &activeDocRevisions)
{
    if (activeDocRevisions.isEmpty()) return true;
    for (const AiDocumentRef &active : activeDocRevisions) {
        const bool sameLogical = !sourceRef.logicalId.isEmpty() && !active.logicalId.isEmpty() &&
                                 sourceRef.logicalId == active.logicalId;
        const bool samePath = !sourceRef.displayPath.isEmpty() && !active.displayPath.isEmpty() &&
                              sourceRef.displayPath.compare(active.displayPath, Qt::CaseInsensitive) == 0;
        if (sameLogical || samePath) {
            return sourceRef.matchesVersion(active);
        }
    }
    // If activeDocRevisions is constrained cleanly and sourceRef is unpinned or refers to a non-active doc, exclude if pinned to wrong revision
    return sourceRef.logicalId.isEmpty() && sourceRef.revision.isEmpty() && sourceRef.sha256.isEmpty();
}

AiVersionedKnowledgeEntry readEntryFromQuery(const QSqlQuery &q, int startCol = 0)
{
    AiVersionedKnowledgeEntry e;
    e.entryId = q.value(startCol + 0).toString();
    e.projectId = q.value(startCol + 1).toString();
    e.version = q.value(startCol + 2).toInt();
    e.title = q.value(startCol + 3).toString();
    e.marks = q.value(startCol + 4).toString();
    e.content = q.value(startCol + 5).toString();
    e.sourceRef.logicalId = q.value(startCol + 6).toString();
    e.sourceRef.revision = q.value(startCol + 7).toString();
    e.sourceRef.sha256 = q.value(startCol + 8).toString();
    e.sourceRef.displayPath = q.value(startCol + 9).toString();
    e.confirmed = q.value(startCol + 10).toInt() != 0;
    e.expiresAtUtcMs = q.value(startCol + 11).toLongLong();
    e.superseded = q.value(startCol + 12).toInt() != 0;
    e.supersededByVersion = q.value(startCol + 13).toInt();
    e.updatedAtUtcMs = q.value(startCol + 14).toLongLong();
    return e;
}

} // namespace

QJsonObject AiVersionedKnowledgeEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("entry_id"), entryId},
        {QStringLiteral("project_id"), projectId},
        {QStringLiteral("version"), version},
        {QStringLiteral("title"), title},
        {QStringLiteral("marks"), marks},
        {QStringLiteral("content"), content},
        {QStringLiteral("source_ref"), sourceRef.toJson()},
        {QStringLiteral("confirmed"), confirmed},
        {QStringLiteral("expires_at_utc_ms"), expiresAtUtcMs},
        {QStringLiteral("superseded"), superseded},
        {QStringLiteral("superseded_by_version"), supersededByVersion},
        {QStringLiteral("updated_at_utc_ms"), updatedAtUtcMs}
    };
}

QJsonObject AiRetrievalBenchmarkMetrics::toJson() const
{
    return QJsonObject{
        {QStringLiteral("top_k"), topK},
        {QStringLiteral("total_queries"), totalQueries},
        {QStringLiteral("hits_in_top_k"), hitsInTopK},
        {QStringLiteral("recall_at_k"), recallAtK},
        {QStringLiteral("mrr_at_k"), mrrAtK},
        {QStringLiteral("avg_latency_ms"), avgLatencyMs},
        {QStringLiteral("p95_latency_ms"), p95LatencyMs},
        {QStringLiteral("fts5_queries"), fts5Queries},
        {QStringLiteral("fallback_scans_used"), fallbackScansUsed}
    };
}

AiProjectKnowledgeIndex::AiProjectKnowledgeIndex(const QString &dbPath)
    : mDbPath(dbPath)
{
}

bool AiProjectKnowledgeIndex::ensureInitialized(QString *errOut) const
{
    ScopedKnowledgeDb conn(mDbPath);
    if (!conn.isOpen()) {
        if (errOut) *errOut = conn.lastError();
        return false;
    }
    bool fts = false;
    return ensureSchema(conn.db(), &fts, errOut);
}

bool AiProjectKnowledgeIndex::upsertEntry(const AiVersionedKnowledgeEntry &entry,
                                          int *assignedVersionOut,
                                          QString *errOut)
{
    if (entry.projectId.trimmed().isEmpty() || entry.entryId.trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Требуются непустые project_id и entry_id.");
        return false;
    }
    ScopedKnowledgeDb conn(mDbPath);
    if (!conn.isOpen()) {
        if (errOut) *errOut = conn.lastError();
        return false;
    }
    bool hasFts5 = false;
    if (!ensureSchema(conn.db(), &hasFts5, errOut)) return false;

    if (!conn.db().transaction()) {
        if (errOut) *errOut = conn.db().lastError().text();
        return false;
    }

    int maxVer = 0;
    {
        QSqlQuery qMax(conn.db());
        qMax.prepare(QStringLiteral(
            "SELECT COALESCE(MAX(version), 0) FROM project_knowledge_versions "
            "WHERE project_id = :pid AND entry_id = :eid;"));
        qMax.bindValue(QStringLiteral(":pid"), entry.projectId);
        qMax.bindValue(QStringLiteral(":eid"), entry.entryId);
        if (qMax.exec() && qMax.next()) {
            maxVer = qMax.value(0).toInt();
        }
    }
    const int newVer = entry.version > maxVer ? entry.version : (maxVer + 1);
    const QString rk = rowKeyFor(entry.projectId, entry.entryId, newVer);
    const qint64 nowMs = entry.updatedAtUtcMs > 0 ? entry.updatedAtUtcMs : QDateTime::currentMSecsSinceEpoch();

    // Mark previous versions superseded
    {
        QSqlQuery qSup(conn.db());
        qSup.prepare(QStringLiteral(
            "UPDATE project_knowledge_versions "
            "SET superseded = 1, superseded_by_version = :nver "
            "WHERE project_id = :pid AND entry_id = :eid AND version <> :nver;"));
        qSup.bindValue(QStringLiteral(":nver"), newVer);
        qSup.bindValue(QStringLiteral(":pid"), entry.projectId);
        qSup.bindValue(QStringLiteral(":eid"), entry.entryId);
        if (!qSup.exec()) {
            if (errOut) *errOut = qSup.lastError().text();
            conn.db().rollback();
            return false;
        }
    }

    {
        QSqlQuery qIns(conn.db());
        qIns.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO project_knowledge_versions ("
            "  row_key, entry_id, project_id, version, title, marks, content, "
            "  doc_logical_id, doc_revision, doc_sha256, doc_display_path, "
            "  confirmed, expires_at_utc_ms, superseded, superseded_by_version, updated_at_utc_ms"
            ") VALUES ("
            "  :rk, :eid, :pid, :ver, :title, :marks, :content, "
            "  :dlid, :drev, :dsha, :dpath, "
            "  :conf, :exp, :sup, :sup_by, :upd"
            ");"));
        qIns.bindValue(QStringLiteral(":rk"), rk);
        qIns.bindValue(QStringLiteral(":eid"), entry.entryId);
        qIns.bindValue(QStringLiteral(":pid"), entry.projectId);
        qIns.bindValue(QStringLiteral(":ver"), newVer);
        qIns.bindValue(QStringLiteral(":title"), entry.title);
        qIns.bindValue(QStringLiteral(":marks"), entry.marks);
        qIns.bindValue(QStringLiteral(":content"), entry.content);
        qIns.bindValue(QStringLiteral(":dlid"), entry.sourceRef.logicalId);
        qIns.bindValue(QStringLiteral(":drev"), entry.sourceRef.revision);
        qIns.bindValue(QStringLiteral(":dsha"), entry.sourceRef.sha256);
        qIns.bindValue(QStringLiteral(":dpath"), entry.sourceRef.displayPath);
        qIns.bindValue(QStringLiteral(":conf"), entry.confirmed ? 1 : 0);
        qIns.bindValue(QStringLiteral(":exp"), entry.expiresAtUtcMs);
        qIns.bindValue(QStringLiteral(":sup"), entry.superseded ? 1 : 0);
        qIns.bindValue(QStringLiteral(":sup_by"), entry.supersededByVersion);
        qIns.bindValue(QStringLiteral(":upd"), nowMs);
        if (!qIns.exec()) {
            if (errOut) *errOut = qIns.lastError().text();
            conn.db().rollback();
            return false;
        }
    }

    if (hasFts5) {
        // Keep only non-superseded active versions indexed in FTS5 for this (project_id, entry_id)
        QSqlQuery qDelFts(conn.db());
        qDelFts.prepare(QStringLiteral(
            "DELETE FROM project_knowledge_fts WHERE row_key LIKE :prefix;"));
        qDelFts.bindValue(QStringLiteral(":prefix"), QStringLiteral("%1::%2::v%").arg(entry.projectId, entry.entryId));
        qDelFts.exec();

        if (!entry.superseded) {
            QSqlQuery qFts(conn.db());
            qFts.prepare(QStringLiteral(
                "INSERT INTO project_knowledge_fts(row_key, project_id, title, marks, content) "
                "VALUES(:rk, :pid, :title, :marks, :content);"));
            qFts.bindValue(QStringLiteral(":rk"), rk);
            qFts.bindValue(QStringLiteral(":pid"), entry.projectId);
            qFts.bindValue(QStringLiteral(":title"), entry.title);
            qFts.bindValue(QStringLiteral(":marks"), entry.marks);
            qFts.bindValue(QStringLiteral(":content"), entry.content);
            qFts.exec();
        }
    }

    if (!conn.db().commit()) {
        if (errOut) *errOut = conn.db().lastError().text();
        conn.db().rollback();
        return false;
    }
    if (assignedVersionOut) *assignedVersionOut = newVer;
    return true;
}

bool AiProjectKnowledgeIndex::revertKnowledgeVersion(const QString &projectId,
                                                     const QString &entryId,
                                                     int targetVersion,
                                                     QString *errOut)
{
    ScopedKnowledgeDb conn(mDbPath);
    if (!conn.isOpen()) {
        if (errOut) *errOut = conn.lastError();
        return false;
    }
    bool hasFts5 = false;
    if (!ensureSchema(conn.db(), &hasFts5, errOut)) return false;

    const QString targetKey = rowKeyFor(projectId, entryId, targetVersion);
    QSqlQuery qCheck(conn.db());
    qCheck.prepare(QStringLiteral(
        "SELECT title, marks, content FROM project_knowledge_versions WHERE row_key = :rk;"));
    qCheck.bindValue(QStringLiteral(":rk"), targetKey);
    if (!qCheck.exec() || !qCheck.next()) {
        if (errOut) *errOut = QStringLiteral("Версия v%1 записи '%2' не найдена.").arg(targetVersion).arg(entryId);
        return false;
    }
    const QString title = qCheck.value(0).toString();
    const QString marks = qCheck.value(1).toString();
    const QString content = qCheck.value(2).toString();

    if (!conn.db().transaction()) {
        if (errOut) *errOut = conn.db().lastError().text();
        return false;
    }

    {
        QSqlQuery qSupOthers(conn.db());
        qSupOthers.prepare(QStringLiteral(
            "UPDATE project_knowledge_versions SET superseded = 1, superseded_by_version = :tver "
            "WHERE project_id = :pid AND entry_id = :eid AND version <> :tver;"));
        qSupOthers.bindValue(QStringLiteral(":tver"), targetVersion);
        qSupOthers.bindValue(QStringLiteral(":pid"), projectId);
        qSupOthers.bindValue(QStringLiteral(":eid"), entryId);
        qSupOthers.exec();
    }
    {
        QSqlQuery qRestore(conn.db());
        qRestore.prepare(QStringLiteral(
            "UPDATE project_knowledge_versions SET superseded = 0, superseded_by_version = 0, confirmed = 1 "
            "WHERE row_key = :rk;"));
        qRestore.bindValue(QStringLiteral(":rk"), targetKey);
        if (!qRestore.exec()) {
            if (errOut) *errOut = qRestore.lastError().text();
            conn.db().rollback();
            return false;
        }
    }

    if (hasFts5) {
        QSqlQuery qDel(conn.db());
        qDel.prepare(QStringLiteral("DELETE FROM project_knowledge_fts WHERE row_key LIKE :prefix;"));
        qDel.bindValue(QStringLiteral(":prefix"), QStringLiteral("%1::%2::v%").arg(projectId, entryId));
        qDel.exec();

        QSqlQuery qIns(conn.db());
        qIns.prepare(QStringLiteral(
            "INSERT INTO project_knowledge_fts(row_key, project_id, title, marks, content) "
            "VALUES(:rk, :pid, :title, :marks, :content);"));
        qIns.bindValue(QStringLiteral(":rk"), targetKey);
        qIns.bindValue(QStringLiteral(":pid"), projectId);
        qIns.bindValue(QStringLiteral(":title"), title);
        qIns.bindValue(QStringLiteral(":marks"), marks);
        qIns.bindValue(QStringLiteral(":content"), content);
        qIns.exec();
    }

    if (!conn.db().commit()) {
        if (errOut) *errOut = conn.db().lastError().text();
        conn.db().rollback();
        return false;
    }
    return true;
}

QList<AiVersionedKnowledgeEntry> AiProjectKnowledgeIndex::historyForEntry(const QString &projectId,
                                                                          const QString &entryId) const
{
    QList<AiVersionedKnowledgeEntry> res;
    ScopedKnowledgeDb conn(mDbPath);
    if (!conn.isOpen()) return res;
    bool hasFts5 = false;
    if (!ensureSchema(conn.db(), &hasFts5, nullptr)) return res;

    QSqlQuery q(conn.db());
    q.prepare(QStringLiteral(
        "SELECT entry_id, project_id, version, title, marks, content, "
        "       doc_logical_id, doc_revision, doc_sha256, doc_display_path, "
        "       confirmed, expires_at_utc_ms, superseded, superseded_by_version, updated_at_utc_ms "
        "FROM project_knowledge_versions "
        "WHERE project_id = :pid AND entry_id = :eid "
        "ORDER BY version ASC;"));
    q.bindValue(QStringLiteral(":pid"), projectId);
    q.bindValue(QStringLiteral(":eid"), entryId);
    if (q.exec()) {
        while (q.next()) res.append(readEntryFromQuery(q, 0));
    }
    return res;
}

QList<AiKnowledgeQueryHit> AiProjectKnowledgeIndex::query(const QString &projectId,
                                                          const QString &queryText,
                                                          const QList<AiDocumentRef> &activeDocRevisions,
                                                          qint64 nowUtcMs,
                                                          int maxResults,
                                                          int maxFallbackScan,
                                                          AiKnowledgeQueryStats *statsOut) const
{
    QElapsedTimer et;
    et.start();
    AiKnowledgeQueryStats stats;
    QList<AiKnowledgeQueryHit> hits;

    const int cappedMax = qBound(1, maxResults, 50);
    const qint64 effectiveNow = nowUtcMs > 0 ? nowUtcMs : QDateTime::currentMSecsSinceEpoch();
    const QStringList tokens = extractTokens(queryText);

    ScopedKnowledgeDb conn(mDbPath);
    if (!conn.isOpen()) {
        if (statsOut) { stats.latencyMs = static_cast<double>(et.nsecsElapsed()) / 1e6; *statsOut = stats; }
        return hits;
    }
    bool hasFts5 = false;
    if (!ensureSchema(conn.db(), &hasFts5, nullptr)) {
        if (statsOut) { stats.latencyMs = static_cast<double>(et.nsecsElapsed()) / 1e6; *statsOut = stats; }
        return hits;
    }

    if (hasFts5 && !tokens.isEmpty()) {
        const QString ftsExpr = buildFts5MatchExpr(tokens);
        QSqlQuery q(conn.db());
        q.prepare(QStringLiteral(
            "SELECT k.entry_id, k.project_id, k.version, k.title, k.marks, k.content, "
            "       k.doc_logical_id, k.doc_revision, k.doc_sha256, k.doc_display_path, "
            "       k.confirmed, k.expires_at_utc_ms, k.superseded, k.superseded_by_version, k.updated_at_utc_ms, "
            "       bm25(project_knowledge_fts, 0.0, 0.0, 2.5, 3.0, 1.0) AS rank_score "
            "FROM project_knowledge_fts "
            "JOIN project_knowledge_versions k ON k.row_key = project_knowledge_fts.row_key "
            "WHERE project_knowledge_fts MATCH :q "
            "  AND k.project_id = :pid "
            "  AND k.superseded = 0 "
            "  AND k.confirmed = 1 "
            "ORDER BY rank_score ASC "
            "LIMIT :lim;"));
        q.bindValue(QStringLiteral(":q"), ftsExpr);
        q.bindValue(QStringLiteral(":pid"), projectId);
        q.bindValue(QStringLiteral(":lim"), qMax(cappedMax * 4, 20));
        if (q.exec()) {
            stats.usedFts5 = true;
            while (q.next()) {
                const AiVersionedKnowledgeEntry e = readEntryFromQuery(q, 0);
                if (e.projectId != projectId) {
                    ++stats.excludedWrongProject;
                    continue;
                }
                if (e.expiresAtUtcMs > 0 && effectiveNow > e.expiresAtUtcMs) {
                    ++stats.excludedExpired;
                    continue;
                }
                if (!docMatchesRevisionFilter(e.sourceRef, activeDocRevisions)) {
                    ++stats.excludedWrongDocVersion;
                    continue;
                }
                AiKnowledgeQueryHit h;
                h.entry = e;
                h.matchedViaFts5 = true;
                // bm25 is lower-is-better (often negative in SQLite); convert to positive descending utility
                h.score = -q.value(15).toDouble();
                h.snippet = e.content.left(180);
                hits.append(h);
                if (hits.size() >= cappedMax) break;
            }
        }
    }

    // Bounded fallback scan only if FTS5 yielded no active hits
    if (hits.isEmpty() && maxFallbackScan > 0) {
        QSqlQuery qfb(conn.db());
        qfb.prepare(QStringLiteral(
            "SELECT entry_id, project_id, version, title, marks, content, "
            "       doc_logical_id, doc_revision, doc_sha256, doc_display_path, "
            "       confirmed, expires_at_utc_ms, superseded, superseded_by_version, updated_at_utc_ms "
            "FROM project_knowledge_versions "
            "WHERE project_id = :pid AND superseded = 0 AND confirmed = 1 "
            "ORDER BY updated_at_utc_ms DESC "
            "LIMIT :cap;"));
        qfb.bindValue(QStringLiteral(":pid"), projectId);
        qfb.bindValue(QStringLiteral(":cap"), maxFallbackScan);
        if (qfb.exec()) {
            while (qfb.next()) {
                ++stats.fallbackRowsScanned;
                const AiVersionedKnowledgeEntry e = readEntryFromQuery(qfb, 0);
                if (e.expiresAtUtcMs > 0 && effectiveNow > e.expiresAtUtcMs) {
                    ++stats.excludedExpired;
                    continue;
                }
                if (!docMatchesRevisionFilter(e.sourceRef, activeDocRevisions)) {
                    ++stats.excludedWrongDocVersion;
                    continue;
                }
                int tokenHits = 0;
                const QString hay = (e.title + QLatin1Char(' ') + e.marks + QLatin1Char(' ') + e.content).toLower();
                for (const QString &t : tokens) {
                    if (hay.contains(t.toLower())) ++tokenHits;
                }
                if (tokens.isEmpty() || tokenHits > 0) {
                    AiKnowledgeQueryHit h;
                    h.entry = e;
                    h.matchedViaFts5 = false;
                    h.score = static_cast<double>(tokenHits);
                    h.snippet = e.content.left(180);
                    hits.append(h);
                }
            }
            std::stable_sort(hits.begin(), hits.end(), [](const AiKnowledgeQueryHit &a, const AiKnowledgeQueryHit &b) {
                return a.score > b.score;
            });
            if (hits.size() > cappedMax) {
                hits = hits.mid(0, cappedMax);
            }
        }
    }

    stats.latencyMs = static_cast<double>(et.nsecsElapsed()) / 1e6;
    if (statsOut) *statsOut = stats;
    return hits;
}

AiRetrievalBenchmarkMetrics AiProjectKnowledgeIndex::benchmarkRetrievalTopK(
    const QString &projectId,
    const QList<AiKnowledgeBenchmarkCase> &cases,
    const QList<AiDocumentRef> &activeDocRevisions,
    qint64 nowUtcMs,
    int topK,
    int maxFallbackScan) const
{
    AiRetrievalBenchmarkMetrics m;
    m.topK = qBound(1, topK, 20);
    m.totalQueries = cases.size();
    if (cases.isEmpty()) return m;

    QList<double> latencies;
    latencies.reserve(cases.size());
    double sumReciprocalRank = 0.0;
    double sumLatency = 0.0;

    for (const AiKnowledgeBenchmarkCase &bc : cases) {
        AiKnowledgeQueryStats st;
        const QList<AiKnowledgeQueryHit> res = query(
            projectId, bc.queryText, activeDocRevisions, nowUtcMs, m.topK, maxFallbackScan, &st);
        if (st.usedFts5) ++m.fts5Queries;
        if (st.fallbackRowsScanned > 0) ++m.fallbackScansUsed;
        latencies.append(st.latencyMs);
        sumLatency += st.latencyMs;

        for (int rank = 0; rank < res.size(); ++rank) {
            if (res.at(rank).entry.entryId == bc.expectedEntryId) {
                ++m.hitsInTopK;
                sumReciprocalRank += 1.0 / static_cast<double>(rank + 1);
                break;
            }
        }
    }

    std::sort(latencies.begin(), latencies.end());
    const int p95Idx = qBound(0, static_cast<int>(std::ceil(latencies.size() * 0.95)) - 1, latencies.size() - 1);
    m.recallAtK = static_cast<double>(m.hitsInTopK) / static_cast<double>(m.totalQueries);
    m.mrrAtK = sumReciprocalRank / static_cast<double>(m.totalQueries);
    m.avgLatencyMs = sumLatency / static_cast<double>(m.totalQueries);
    m.p95LatencyMs = latencies.at(p95Idx);
    return m;
}
