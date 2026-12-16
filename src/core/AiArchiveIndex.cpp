#include "AiArchiveIndex.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

namespace {

class ScopedSqliteDb
{
public:
    explicit ScopedSqliteDb(const QString &dbPath)
        : mConnName(QStringLiteral("vp_ai_fts_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(12)))
    {
        const QString resolved = dbPath.trimmed().isEmpty() ? AiArchiveIndex::defaultDbPath() : dbPath.trimmed();
        QDir().mkpath(QFileInfo(resolved).absolutePath());

        mDb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), mConnName);
        mDb.setDatabaseName(resolved);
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

    ~ScopedSqliteDb()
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

bool initSchema(QSqlDatabase &db, bool *fts5Out, QString *errOut)
{
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS indexed_docs ("
            "  doc_key TEXT PRIMARY KEY,"
            "  source_type TEXT NOT NULL,"
            "  source_id INTEGER NOT NULL,"
            "  project_id INTEGER NOT NULL,"
            "  project_name TEXT,"
            "  version_tag TEXT,"
            "  code TEXT,"
            "  sheet TEXT,"
            "  section TEXT,"
            "  title TEXT,"
            "  extension TEXT,"
            "  indexed_at TEXT,"
            "  char_count INTEGER DEFAULT 0,"
            "  content TEXT"
            ");"))) {
        if (errOut) *errOut = q.lastError().text();
        return false;
    }
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_indexed_docs_proj ON indexed_docs(project_id, source_type);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_indexed_docs_ext ON indexed_docs(extension);"));

    bool hasFts5 = false;
    {
        QSqlQuery fq(db);
        if (fq.exec(QStringLiteral(
                "CREATE VIRTUAL TABLE IF NOT EXISTS docs_fts USING fts5("
                "  doc_key UNINDEXED,"
                "  project_id UNINDEXED,"
                "  title,"
                "  code,"
                "  section,"
                "  content,"
                "  tokenize='unicode61'"
                ");"))) {
            hasFts5 = true;
        }
    }
    if (fts5Out) *fts5Out = hasFts5;
    return true;
}

QStringList extractQueryTokens(const QString &query)
{
    static const QRegularExpression tokenRe(QStringLiteral(R"([\p{L}\p{N}_\-./]+)"));
    QStringList tokens;
    auto it = tokenRe.globalMatch(query.trimmed());
    while (it.hasNext()) {
        const QString tok = it.next().captured(0).trimmed();
        if (tok.size() >= 2 && !tokens.contains(tok, Qt::CaseInsensitive)) {
            tokens.append(tok);
        }
        if (tokens.size() >= 10) break;
    }
    return tokens;
}

QString buildFts5Query(const QStringList &tokens)
{
    QStringList parts;
    for (QString tok : tokens) {
        tok.replace('"', ' ');
        tok = tok.trimmed();
        if (tok.isEmpty()) continue;
        // Quote tokens with punctuation (- / .); append prefix wildcard for Russian stem tolerance
        const bool hasSpecial = tok.contains('-') || tok.contains('/') || tok.contains('.');
        if (hasSpecial) {
            parts.append(QStringLiteral("\"%1\"").arg(tok));
        } else if (tok.size() >= 4) {
            parts.append(QStringLiteral("\"%1\"*").arg(tok));
        } else {
            parts.append(QStringLiteral("\"%1\"").arg(tok));
        }
    }
    return parts.join(QStringLiteral(" "));
}

QString makeManualSnippet(const QString &content, const QStringList &tokens, int maxLen = 280)
{
    if (content.isEmpty()) return {};
    const QString low = content.toLower();
    int bestPos = -1;
    QString matchedTok;
    for (const QString &t : tokens) {
        const int p = low.indexOf(t.toLower());
        if (p >= 0 && (bestPos < 0 || p < bestPos)) {
            bestPos = p;
            matchedTok = t;
        }
    }
    if (bestPos < 0) {
        QString s = content.left(maxLen).simplified();
        if (content.size() > maxLen) s += QStringLiteral("…");
        return s;
    }

    const int start = qMax(0, bestPos - 90);
    const int len = qMin(content.size() - start, maxLen);
    QString snip = content.mid(start, len).simplified();
    if (start > 0) snip.prepend(QStringLiteral("…"));
    if (start + len < content.size()) snip.append(QStringLiteral("…"));

    if (!matchedTok.isEmpty()) {
        QRegularExpression hlRe(QRegularExpression::escape(matchedTok), QRegularExpression::CaseInsensitiveOption);
        snip.replace(hlRe, QStringLiteral("«\\0»"));
    }
    return snip;
}

} // namespace

QString AiArchiveIndex::defaultDbPath()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base.isEmpty()) base = QDir::tempPath();
    return QDir(base).filePath(QStringLiteral("AiArchiveIndex/archive_index.sqlite"));
}

bool AiArchiveIndex::ensureInitialized(const QString &dbPath, bool *fts5Out, QString *errOut)
{
    ScopedSqliteDb conn(dbPath);
    if (!conn.isOpen()) {
        if (errOut) *errOut = conn.lastError();
        return false;
    }
    return initSchema(conn.db(), fts5Out, errOut);
}

QHash<QString, QString> AiArchiveIndex::loadIndexedVersions(int projectId, const QString &dbPath)
{
    QHash<QString, QString> out;
    ScopedSqliteDb conn(dbPath);
    if (!conn.isOpen()) return out;
    if (!initSchema(conn.db(), nullptr, nullptr)) return out;

    QSqlQuery q(conn.db());
    if (projectId > 0) {
        q.prepare(QStringLiteral("SELECT doc_key, coalesce(version_tag,'') FROM indexed_docs WHERE project_id = :pid"));
        q.bindValue(QStringLiteral(":pid"), projectId);
    } else {
        q.prepare(QStringLiteral("SELECT doc_key, coalesce(version_tag,'') FROM indexed_docs"));
    }
    if (q.exec()) {
        while (q.next()) {
            out.insert(q.value(0).toString(), q.value(1).toString());
        }
    }
    return out;
}

bool AiArchiveIndex::upsertDocuments(const QList<AiArchiveDocRecord> &docs,
                                     const QString &dbPath,
                                     QString *errOut)
{
    if (docs.isEmpty()) return true;
    ScopedSqliteDb conn(dbPath);
    if (!conn.isOpen()) {
        if (errOut) *errOut = conn.lastError();
        return false;
    }
    bool hasFts5 = false;
    if (!initSchema(conn.db(), &hasFts5, errOut)) return false;

    if (!conn.db().transaction()) {
        if (errOut) *errOut = conn.db().lastError().text();
        return false;
    }

    const QString nowIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    QSqlQuery qMeta(conn.db());
    if (!qMeta.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO indexed_docs ("
            "  doc_key, source_type, source_id, project_id, project_name, version_tag,"
            "  code, sheet, section, title, extension, indexed_at, char_count, content"
            ") VALUES ("
            "  :doc_key, :source_type, :source_id, :project_id, :project_name, :version_tag,"
            "  :code, :sheet, :section, :title, :extension, :indexed_at, :char_count, :content"
            ")"))) {
        if (errOut) *errOut = qMeta.lastError().text();
        conn.db().rollback();
        return false;
    }

    QSqlQuery qFtsDel(conn.db());
    QSqlQuery qFtsIns(conn.db());
    if (hasFts5) {
        qFtsDel.prepare(QStringLiteral("DELETE FROM docs_fts WHERE doc_key = :k"));
        qFtsIns.prepare(QStringLiteral(
            "INSERT INTO docs_fts (doc_key, project_id, title, code, section, content) "
            "VALUES (:k, :pid, :title, :code, :section, :content)"));
    }

    for (const AiArchiveDocRecord &d : docs) {
        if (d.docKey.trimmed().isEmpty()) continue;
        // Cap individual document stored text at 150 KB to keep local SQLite nimble
        const QString contentClipped = d.content.size() > 150000 ? d.content.left(150000) : d.content;
        qMeta.bindValue(QStringLiteral(":doc_key"), d.docKey);
        qMeta.bindValue(QStringLiteral(":source_type"), d.sourceType);
        qMeta.bindValue(QStringLiteral(":source_id"), d.sourceId);
        qMeta.bindValue(QStringLiteral(":project_id"), d.projectId);
        qMeta.bindValue(QStringLiteral(":project_name"), d.projectName);
        qMeta.bindValue(QStringLiteral(":version_tag"), d.versionTag);
        qMeta.bindValue(QStringLiteral(":code"), d.code);
        qMeta.bindValue(QStringLiteral(":sheet"), d.sheet);
        qMeta.bindValue(QStringLiteral(":section"), d.section);
        qMeta.bindValue(QStringLiteral(":title"), d.title);
        qMeta.bindValue(QStringLiteral(":extension"), d.extension.toLower());
        qMeta.bindValue(QStringLiteral(":indexed_at"), nowIso);
        qMeta.bindValue(QStringLiteral(":char_count"), contentClipped.size());
        qMeta.bindValue(QStringLiteral(":content"), contentClipped);
        if (!qMeta.exec()) {
            if (errOut) *errOut = qMeta.lastError().text();
            conn.db().rollback();
            return false;
        }

        if (hasFts5) {
            qFtsDel.bindValue(QStringLiteral(":k"), d.docKey);
            qFtsDel.exec();
            qFtsIns.bindValue(QStringLiteral(":k"), d.docKey);
            qFtsIns.bindValue(QStringLiteral(":pid"), d.projectId);
            qFtsIns.bindValue(QStringLiteral(":title"), d.title);
            qFtsIns.bindValue(QStringLiteral(":code"), d.code);
            qFtsIns.bindValue(QStringLiteral(":section"), d.section);
            qFtsIns.bindValue(QStringLiteral(":content"), contentClipped);
            qFtsIns.exec();
        }
    }

    if (!conn.db().commit()) {
        if (errOut) *errOut = conn.db().lastError().text();
        conn.db().rollback();
        return false;
    }
    return true;
}

QList<AiArchiveSearchHit> AiArchiveIndex::search(const QString &query,
                                                 int projectId,
                                                 const QString &extensionFilter,
                                                 const QString &sourceTypeFilter,
                                                 int limit,
                                                 const QString &dbPath,
                                                 bool *usedFts5Out,
                                                 QString *errOut)
{
    QList<AiArchiveSearchHit> hits;
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty()) return hits;

    ScopedSqliteDb conn(dbPath);
    if (!conn.isOpen()) {
        if (errOut) *errOut = conn.lastError();
        return hits;
    }
    bool hasFts5 = false;
    if (!initSchema(conn.db(), &hasFts5, errOut)) return hits;

    const int cappedLimit = qBound(1, limit, 50);
    const QStringList tokens = extractQueryTokens(trimmed);
    const QString extNorm = extensionFilter.trimmed().toLower().remove('.');
    const QString srcNorm = sourceTypeFilter.trimmed().toLower();

    // Path 1: SQLite FTS5 BM25 search
    if (hasFts5 && !tokens.isEmpty()) {
        const QString ftsExpr = buildFts5Query(tokens);
        QString sql = QStringLiteral(
            "SELECT d.doc_key, d.source_type, d.source_id, d.project_id, d.project_name, "
            "       d.code, d.sheet, d.section, d.title, d.extension, "
            "       snippet(docs_fts, 5, '«', '»', '…', 24) AS snip, "
            "       bm25(docs_fts, 0.0, 0.0, 2.0, 1.5, 1.2, 1.0) AS rank_score "
            "FROM docs_fts "
            "JOIN indexed_docs d ON d.doc_key = docs_fts.doc_key "
            "WHERE docs_fts MATCH :q");
        if (projectId > 0) sql += QStringLiteral(" AND d.project_id = :pid");
        if (!extNorm.isEmpty()) sql += QStringLiteral(" AND lower(d.extension) = :ext");
        if (!srcNorm.isEmpty()) sql += QStringLiteral(" AND lower(d.source_type) = :src");
        sql += QStringLiteral(" ORDER BY rank_score ASC LIMIT :lim");

        QSqlQuery q(conn.db());
        if (q.prepare(sql)) {
            q.bindValue(QStringLiteral(":q"), ftsExpr);
            if (projectId > 0) q.bindValue(QStringLiteral(":pid"), projectId);
            if (!extNorm.isEmpty()) q.bindValue(QStringLiteral(":ext"), extNorm);
            if (!srcNorm.isEmpty()) q.bindValue(QStringLiteral(":src"), srcNorm);
            q.bindValue(QStringLiteral(":lim"), cappedLimit);
            if (q.exec()) {
                while (q.next()) {
                    AiArchiveSearchHit h;
                    h.docKey = q.value(0).toString();
                    h.sourceType = q.value(1).toString();
                    h.sourceId = q.value(2).toInt();
                    h.projectId = q.value(3).toInt();
                    h.projectName = q.value(4).toString();
                    h.code = q.value(5).toString();
                    h.sheet = q.value(6).toString();
                    h.section = q.value(7).toString();
                    h.title = q.value(8).toString();
                    h.extension = q.value(9).toString();
                    h.snippet = q.value(10).toString().simplified();
                    // BM25 in SQLite is negative (more negative = better); convert to positive score
                    h.score = -q.value(11).toDouble();
                    hits.append(h);
                }
                if (!hits.isEmpty()) {
                    if (usedFts5Out) *usedFts5Out = true;
                    return hits;
                }
            }
        }
    }

    // Path 2: Fallback / exact-substring token matcher (handles non-FTS5 SQLite or Cyrillic/punctuation edge cases)
    if (usedFts5Out) *usedFts5Out = false;
    QString sql = QStringLiteral(
        "SELECT doc_key, source_type, source_id, project_id, project_name, "
        "       code, sheet, section, title, extension, content "
        "FROM indexed_docs WHERE 1=1");
    if (projectId > 0) sql += QStringLiteral(" AND project_id = :pid");
    if (!extNorm.isEmpty()) sql += QStringLiteral(" AND lower(extension) = :ext");
    if (!srcNorm.isEmpty()) sql += QStringLiteral(" AND lower(source_type) = :src");

    QSqlQuery q(conn.db());
    if (!q.prepare(sql)) {
        if (errOut) *errOut = q.lastError().text();
        return hits;
    }
    if (projectId > 0) q.bindValue(QStringLiteral(":pid"), projectId);
    if (!extNorm.isEmpty()) q.bindValue(QStringLiteral(":ext"), extNorm);
    if (!srcNorm.isEmpty()) q.bindValue(QStringLiteral(":src"), srcNorm);
    if (!q.exec()) {
        if (errOut) *errOut = q.lastError().text();
        return hits;
    }

    const QStringList searchTerms = tokens.isEmpty() ? QStringList{trimmed} : tokens;
    const QString phraseLow = trimmed.toLower();

    while (q.next()) {
        const QString title = q.value(8).toString();
        const QString code = q.value(5).toString();
        const QString section = q.value(7).toString();
        const QString content = q.value(10).toString();

        const QString titleLow = title.toLower();
        const QString codeLow = code.toLower();
        const QString secLow = section.toLower();
        const QString contentLow = content.toLower();

        double score = 0.0;
        int matchedTokens = 0;
        if (contentLow.contains(phraseLow) || titleLow.contains(phraseLow) || codeLow.contains(phraseLow)) {
            score += 8.0;
        }
        for (const QString &tok : searchTerms) {
            const QString tl = tok.toLower();
            bool found = false;
            if (titleLow.contains(tl)) { score += 3.0; found = true; }
            if (codeLow.contains(tl)) { score += 2.5; found = true; }
            if (secLow.contains(tl)) { score += 1.5; found = true; }
            const int cnt = contentLow.count(tl);
            if (cnt > 0) {
                score += qMin(6.0, 1.0 + cnt * 0.5);
                found = true;
            }
            if (found) ++matchedTokens;
        }
        if (matchedTokens == 0) continue;
        if (matchedTokens == searchTerms.size()) score += 4.0;

        AiArchiveSearchHit h;
        h.docKey = q.value(0).toString();
        h.sourceType = q.value(1).toString();
        h.sourceId = q.value(2).toInt();
        h.projectId = q.value(3).toInt();
        h.projectName = q.value(4).toString();
        h.code = code;
        h.sheet = q.value(6).toString();
        h.section = section;
        h.title = title;
        h.extension = q.value(9).toString();
        h.snippet = makeManualSnippet(content, searchTerms);
        h.score = score;
        hits.append(h);
    }

    std::sort(hits.begin(), hits.end(), [](const AiArchiveSearchHit &a, const AiArchiveSearchHit &b) {
        return a.score > b.score;
    });
    if (hits.size() > cappedLimit) hits = hits.mid(0, cappedLimit);
    return hits;
}

AiArchiveStats AiArchiveIndex::stats(int projectId, const QString &dbPath)
{
    AiArchiveStats st;
    st.dbPath = dbPath.trimmed().isEmpty() ? defaultDbPath() : dbPath.trimmed();
    ScopedSqliteDb conn(st.dbPath);
    if (!conn.isOpen()) return st;
    if (!initSchema(conn.db(), &st.fts5Available, nullptr)) return st;

    QString sql = QStringLiteral(
        "SELECT source_type, count(*), coalesce(sum(char_count), 0) FROM indexed_docs");
    if (projectId > 0) sql += QStringLiteral(" WHERE project_id = :pid");
    sql += QStringLiteral(" GROUP BY source_type");

    QSqlQuery q(conn.db());
    if (!q.prepare(sql)) return st;
    if (projectId > 0) q.bindValue(QStringLiteral(":pid"), projectId);
    if (q.exec()) {
        while (q.next()) {
            const QString type = q.value(0).toString();
            const int cnt = q.value(1).toInt();
            const qint64 chars = q.value(2).toLongLong();
            st.totalDocs += cnt;
            st.totalChars += chars;
            if (type == QStringLiteral("plot")) st.plotDocs += cnt;
            else if (type == QStringLiteral("letter_in") || type == QStringLiteral("letter_out")) st.correspondenceDocs += cnt;
            else if (type == QStringLiteral("knowledge")) st.knowledgeDocs += cnt;
        }
    }
    return st;
}

QString AiArchiveIndex::flattenReadResultToText(const QJsonObject &readResult)
{
    const QJsonObject r = readResult.contains("result") ? readResult.value("result").toObject() : readResult;
    QStringList parts;

    if (!r.value("text").toString().isEmpty()) {
        parts.append(r.value("text").toString());
    }
    if (!r.value("text_preview").toString().isEmpty()) {
        parts.append(r.value("text_preview").toString());
    }
    for (const QJsonValue &pv : r.value("paragraphs").toArray()) {
        const QString s = pv.toString().trimmed();
        if (!s.isEmpty()) parts.append(s);
    }
    for (const QJsonValue &tv : r.value("tables").toArray()) {
        for (const QJsonValue &rv : tv.toArray()) {
            QStringList cells;
            for (const QJsonValue &cv : rv.toArray()) {
                const QString s = cv.toString().simplified();
                if (!s.isEmpty()) cells.append(s);
            }
            if (!cells.isEmpty()) parts.append(cells.join(QStringLiteral(" | ")));
        }
    }
    for (const QJsonValue &hf : r.value("headers_footers").toArray()) {
        const QString t = hf.toObject().value("text").toString().trimmed();
        if (!t.isEmpty()) parts.append(t);
    }
    for (const QJsonValue &sv : r.value("sheets").toArray()) {
        const QJsonObject so = sv.toObject();
        const QString sname = so.value("name").toString().trimmed();
        if (!sname.isEmpty()) parts.append(QStringLiteral("[Лист: %1]").arg(sname));
        for (const QJsonValue &rv : so.value("rows").toArray()) {
            QStringList cells;
            for (const QJsonValue &cv : rv.toArray()) {
                const QString s = cv.toString().simplified();
                if (!s.isEmpty()) cells.append(s);
            }
            if (!cells.isEmpty()) parts.append(cells.join(QStringLiteral(" | ")));
        }
    }
    for (const QJsonValue &pg : r.value("pages").toArray()) {
        const QJsonObject po = pg.toObject();
        const QString t = po.value("text").toString().trimmed();
        if (!t.isEmpty()) parts.append(t);
    }
    // DWG inspect output
    for (const QJsonValue &tx : r.value("texts").toArray()) {
        const QJsonObject to = tx.toObject();
        const QString t = to.value("text").toString().trimmed();
        if (!t.isEmpty()) parts.append(t);
    }
    for (const QJsonValue &ab : r.value("attributed_blocks").toArray()) {
        const QJsonObject bo = ab.toObject();
        const QJsonObject attrs = bo.value("attributes").toObject();
        QStringList kv;
        for (auto it = attrs.constBegin(); it != attrs.constEnd(); ++it) {
            const QString v = it.value().toString().trimmed();
            if (!v.isEmpty()) kv.append(it.key() + "=" + v);
        }
        if (!kv.isEmpty()) parts.append(kv.join(QStringLiteral("; ")));
    }

    return parts.join(QStringLiteral("\n"));
}
