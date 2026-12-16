#include "AiSessionStore.h"
#include "AiDbWorker.h"

#include "../VProject/MainWindow.h"
#include "../VProject/oracle.h"
#include "../UsersLib/UserRight.h"
#include "../UsersLib/UserData.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QSettings>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>

namespace {

constexpr const char *kLocalIndexFileName = "_sessions_index.json";

QMutex gSessionCacheMutex;
QMutex gLocalIndexMutex;
bool gSessionCacheValid = false;
bool gSessionCacheFromDb = false;
QElapsedTimer gSessionCacheAge;
QList<AiSessionSummary> gSessionCacheList;
QSet<QString> gKnownDbSessionIds;
QHash<QString, quint64> gLatestSaveGen;
QHash<QString, QJsonObject> gPendingAsyncPayloads;

struct CachedProjectKnowledgeEntry {
    AiProjectKnowledgeRecord rec;
    QElapsedTimer age;
};
QHash<int, CachedProjectKnowledgeEntry> gKbCache;

QString safeSessionFilePathInDir(const QString &dirPath, const QString &sessionId)
{
    QString clean = sessionId;
    clean.remove('/');
    clean.remove('\\');
    clean.remove("..");
    return dirPath + QLatin1Char('/') + clean + QStringLiteral(".json");
}

QString safeSessionFilePath(const QString &sessionId)
{
    return safeSessionFilePathInDir(AiSessionStore::sessionsDir(), sessionId);
}

QString localIndexFilePathInDir(const QString &dirPath)
{
    return dirPath + QLatin1Char('/') + QLatin1String(kLocalIndexFileName);
}

QString localIndexFilePath()
{
    return localIndexFilePathInDir(AiSessionStore::sessionsDir());
}

QJsonObject summaryToIndexObj(const AiSessionSummary &s, qint64 mtimeSecs, qint64 fileSize)
{
    return QJsonObject{
        {"id", s.id},
        {"project_id", s.projectId},
        {"title", s.title},
        {"created_at", s.createdAt.toString(Qt::ISODate)},
        {"updated_at", s.updatedAt.toString(Qt::ISODate)},
        {"user_message_count", s.messageCount},
        {"mtime", mtimeSecs},
        {"size", fileSize}
    };
}

void writeLocalIndexInDir(const QString &dirPath, const QHash<QString, QJsonObject> &entries)
{
    QJsonObject root;
    root.insert("version", 1);
    QJsonObject map;
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        map.insert(it.key(), it.value());
    }
    root.insert("entries", map);
    QFile f(localIndexFilePathInDir(dirPath));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
        f.close();
    }
}

void writeLocalIndex(const QHash<QString, QJsonObject> &entries)
{
    writeLocalIndexInDir(AiSessionStore::sessionsDir(), entries);
}

QHash<QString, QJsonObject> readLocalIndexInDir(const QString &dirPath)
{
    QHash<QString, QJsonObject> out;
    QFile f(localIndexFilePathInDir(dirPath));
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    const QJsonObject map = doc.object().value("entries").toObject();
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        if (it.value().isObject()) out.insert(it.key(), it.value().toObject());
    }
    return out;
}

QHash<QString, QJsonObject> readLocalIndex()
{
    return readLocalIndexInDir(AiSessionStore::sessionsDir());
}

void updateLocalIndexEntryInDir(const QString &dirPath, const QString &sessionId, const QJsonObject &payload, int projectId)
{
    const QFileInfo fi(safeSessionFilePathInDir(dirPath, sessionId));
    if (!fi.exists()) return;
    AiSessionSummary s;
    s.id = sessionId;
    s.projectId = projectId > 0 ? projectId : payload.value("project_id").toInt(0);
    s.title = payload.value("title").toString().trimmed();
    if (s.title.isEmpty()) s.title = QStringLiteral("Сессия без названия");
    s.createdAt = QDateTime::fromString(payload.value("created_at").toString(), Qt::ISODate);
    s.updatedAt = QDateTime::fromString(payload.value("updated_at").toString(), Qt::ISODate);
    if (!s.updatedAt.isValid()) s.updatedAt = fi.lastModified();
    if (!s.createdAt.isValid()) s.createdAt = s.updatedAt;
    s.messageCount = payload.value("user_message_count").toInt(0);

    QHash<QString, QJsonObject> idx = readLocalIndexInDir(dirPath);
    idx.insert(fi.fileName(), summaryToIndexObj(s, fi.lastModified().toSecsSinceEpoch(), fi.size()));
    writeLocalIndexInDir(dirPath, idx);
}

void removeLocalIndexEntry(const QString &sessionId)
{
    QMutexLocker idxLk(&gLocalIndexMutex);
    const QFileInfo fi(safeSessionFilePath(sessionId));
    QHash<QString, QJsonObject> idx = readLocalIndex();
    if (idx.remove(fi.fileName())) {
        writeLocalIndex(idx);
    }
}

bool persistSessionImpl(const QString &sessionId,
                        const QJsonObject &payload,
                        int projectId,
                        bool allowDb,
                        const QString &localDir)
{
    const QByteArray compactJson = QJsonDocument(payload).toJson(QJsonDocument::Compact);

    if (allowDb && dbCon.isOpen()) {
        const QString title = payload.value("title").toString();
        const int msgCount = payload.value("user_message_count").toInt(0);
        const QVariant projVar = projectId > 0 ? QVariant(projectId) : QVariant();
        const QString jsonStr = QString::fromUtf8(compactJson);

        bool knownExisting = false;
        {
            QMutexLocker lk(&gSessionCacheMutex);
            knownExisting = gKnownDbSessionIds.contains(sessionId);
        }

        auto tryUpdate = [&]() -> bool {
            QSqlQuery upd(dbCon);
            upd.prepare(QStringLiteral(
                "UPDATE v_ai_chat_sessions "
                "SET id_project = :pid, title = :title, user_message_count = :cnt, payload_json = :json "
                "WHERE id = :id"));
            upd.bindValue(":pid", projVar);
            upd.bindValue(":title", title);
            upd.bindValue(":cnt", msgCount);
            upd.bindValue(":json", jsonStr);
            upd.bindValue(":id", sessionId);
            return upd.exec() && upd.numRowsAffected() > 0;
        };

        auto tryInsert = [&]() -> bool {
            QSqlQuery ins(dbCon);
            ins.prepare(QStringLiteral(
                "INSERT INTO v_ai_chat_sessions (id, id_project, title, user_message_count, payload_json) "
                "VALUES (:id, :pid, :title, :cnt, :json)"));
            ins.bindValue(":id", sessionId);
            ins.bindValue(":pid", projVar);
            ins.bindValue(":title", title);
            ins.bindValue(":cnt", msgCount);
            ins.bindValue(":json", jsonStr);
            return ins.exec();
        };

        // Avoid double network SQL round-trip on first save of a brand-new session (INSERT first -> 1 query!)
        const bool saved = knownExisting
            ? (tryUpdate() || tryInsert())
            : (tryInsert() || tryUpdate());
        if (saved) {
            {
                QMutexLocker lk(&gSessionCacheMutex);
                gKnownDbSessionIds.insert(sessionId);
            }
            AiSessionStore::invalidateSessionsCache();
            return true;
        }
    }

    // Local fallback
    QMutexLocker idxLk(&gLocalIndexMutex);
    const QString path = safeSessionFilePathInDir(localDir, sessionId);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const bool ok = f.write(compactJson) == compactJson.size();
    f.close();
    if (ok) {
        updateLocalIndexEntryInDir(localDir, sessionId, payload, projectId);
        AiSessionStore::invalidateSessionsCache();
    }
    return ok;
}

QString localKnowledgeFilePath(int projectId)
{
    return AiSessionStore::knowledgeDir() + QString("/project_%1.md").arg(projectId);
}

bool dbViewExistsAndAccessible(const QString &viewName)
{
    if (!MainWindow::IsInitialized() || !dbCon.isOpen() || !gUserRight) return false;
    return gUserRight->CanSelect(viewName) && gUserRight->CanInsert(viewName);
}

} // namespace

// =========================================================================
// Chat Sessions
// =========================================================================

QString AiSessionStore::sessionsDir()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) {
        base = QDir::homePath() + "/.vproject_ai";
    }
    const QString dirPath = base + "/AiSessions";
    QDir().mkpath(dirPath);
    return dirPath;
}

QString AiSessionStore::generateSessionId()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_"))
           + QUuid::createUuid().toString(QUuid::Id128).left(6);
}

bool AiSessionStore::isDbSessionStorageAvailable()
{
    return dbViewExistsAndAccessible(QStringLiteral("v_ai_chat_sessions"));
}

QString AiSessionStore::sessionStorageLabel()
{
    return isDbSessionStorageAvailable()
        ? QStringLiteral("База проектов (PostgreSQL · доступно с любого ПК)")
        : QStringLiteral("Локально на этом ПК (таблица v_ai_chat_sessions ещё не создана в БД)");
}

void AiSessionStore::invalidateSessionsCache()
{
    QMutexLocker lk(&gSessionCacheMutex);
    gSessionCacheValid = false;
    gSessionCacheList.clear();
}

QList<AiSessionSummary> AiSessionStore::listSessions(bool forceRefresh)
{
    const bool useDb = isDbSessionStorageAvailable();
    {
        QMutexLocker lk(&gSessionCacheMutex);
        // Reuse in-memory cache for 30s (invalidated immediately on every save/rename/delete!)
        if (!forceRefresh && gSessionCacheValid && gSessionCacheFromDb == useDb &&
            gSessionCacheAge.isValid() && gSessionCacheAge.elapsed() < 30000) {
            return gSessionCacheList;
        }
    }

    QList<AiSessionSummary> out;

    if (useDb) {
        QSqlQuery q(dbCon);
        if (q.exec(QStringLiteral(
                "SELECT id, COALESCE(id_project, 0), title, user_message_count, created_at, updated_at "
                "FROM v_ai_chat_sessions ORDER BY updated_at DESC LIMIT 150"))) {
            while (q.next()) {
                AiSessionSummary s;
                s.id = q.value(0).toString();
                s.projectId = q.value(1).toInt();
                s.title = q.value(2).toString().trimmed();
                if (s.title.isEmpty()) s.title = QStringLiteral("Сессия без названия");
                s.messageCount = q.value(3).toInt();
                s.createdAt = q.value(4).toDateTime();
                s.updatedAt = q.value(5).toDateTime();
                s.fromDatabase = true;
                out.append(s);
            }
            QMutexLocker lk(&gSessionCacheMutex);
            gSessionCacheList = out;
            gSessionCacheFromDb = true;
            gSessionCacheValid = true;
            gSessionCacheAge.restart();
            gKnownDbSessionIds.clear();
            for (const auto &s : out) {
                gKnownDbSessionIds.insert(s.id);
            }
            return out;
        }
    }

    // Fast indexed local JSON fallback: reads lightweight _sessions_index.json instead of parsing full multi-MB sessions!
    {
    QMutexLocker idxLk(&gLocalIndexMutex);
    QDir dir(sessionsDir());
    const QFileInfoList files = dir.entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files);
    QHash<QString, QJsonObject> indexMap = readLocalIndex();
    QHash<QString, QJsonObject> nextIndexMap;
    bool indexDirty = false;

    for (const QFileInfo &fi : files) {
        const QString fname = fi.fileName();
        if (fname == QLatin1String(kLocalIndexFileName)) continue;

        const qint64 mtimeSecs = fi.lastModified().toSecsSinceEpoch();
        const qint64 fileSize = fi.size();
        const auto cachedIt = indexMap.constFind(fname);
        if (cachedIt != indexMap.constEnd()) {
            const QJsonObject &co = cachedIt.value();
            if (co.value("mtime").toVariant().toLongLong() == mtimeSecs &&
                co.value("size").toVariant().toLongLong() == fileSize) {
                AiSessionSummary s;
                s.id = co.value("id").toString(fi.completeBaseName());
                s.projectId = co.value("project_id").toInt(0);
                s.title = co.value("title").toString().trimmed();
                if (s.title.isEmpty()) s.title = QStringLiteral("Сессия без названия");
                s.createdAt = QDateTime::fromString(co.value("created_at").toString(), Qt::ISODate);
                s.updatedAt = QDateTime::fromString(co.value("updated_at").toString(), Qt::ISODate);
                if (!s.updatedAt.isValid()) s.updatedAt = fi.lastModified();
                if (!s.createdAt.isValid()) s.createdAt = s.updatedAt;
                s.messageCount = co.value("user_message_count").toInt(0);
                s.fromDatabase = false;
                out.append(s);
                nextIndexMap.insert(fname, co);
                continue;
            }
        }

        // Index miss or modified file -> parse once and record into lightweight metadata index
        indexDirty = true;
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        f.close();
        if (!doc.isObject()) continue;

        const QJsonObject obj = doc.object();
        AiSessionSummary s;
        s.id = obj.value("id").toString(fi.completeBaseName());
        s.projectId = obj.value("project_id").toInt(0);
        s.title = obj.value("title").toString().trimmed();
        if (s.title.isEmpty()) s.title = QStringLiteral("Сессия без названия");
        s.createdAt = QDateTime::fromString(obj.value("created_at").toString(), Qt::ISODate);
        s.updatedAt = QDateTime::fromString(obj.value("updated_at").toString(), Qt::ISODate);
        if (!s.updatedAt.isValid()) s.updatedAt = fi.lastModified();
        if (!s.createdAt.isValid()) s.createdAt = s.updatedAt;
        s.messageCount = obj.value("user_message_count").toInt(0);
        s.fromDatabase = false;
        out.append(s);
        nextIndexMap.insert(fname, summaryToIndexObj(s, mtimeSecs, fileSize));
    }

    if (indexDirty || nextIndexMap.size() != indexMap.size()) {
        writeLocalIndex(nextIndexMap);
    }
    }

    std::sort(out.begin(), out.end(), [](const AiSessionSummary &a, const AiSessionSummary &b) {
        return a.updatedAt > b.updatedAt;
    });

    {
        QMutexLocker lk(&gSessionCacheMutex);
        gSessionCacheList = out;
        gSessionCacheFromDb = false;
        gSessionCacheValid = true;
        gSessionCacheAge.restart();
    }
    return out;
}

bool AiSessionStore::saveSession(const QString &sessionId, const QJsonObject &payload, int projectId)
{
    if (sessionId.trimmed().isEmpty()) return false;

    bool hadPendingAsync = false;
    {
        QMutexLocker lk(&gSessionCacheMutex);
        hadPendingAsync = gPendingAsyncPayloads.contains(sessionId);
        ++gLatestSaveGen[sessionId];
        gPendingAsyncPayloads.remove(sessionId);
    }
    if (hadPendingAsync) {
        // Ensure any already-running async DB write for this session finishes before we overwrite synchronously
        AiDbWorker::instance().waitForIdle(2000);
    }
    return persistSessionImpl(sessionId, payload, projectId, isDbSessionStorageAvailable(), sessionsDir());
}

void AiSessionStore::saveSessionAsync(const QString &sessionId,
                                      const QJsonObject &payload,
                                      int projectId,
                                      std::function<void(bool)> onFinishedGui)
{
    if (sessionId.trimmed().isEmpty()) {
        if (onFinishedGui) {
            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [onFinishedGui]() { onFinishedGui(false); }, Qt::QueuedConnection);
            }
        }
        return;
    }

    const bool useDb = MainWindow::IsInitialized() && isDbSessionStorageAvailable();
    const QString localDir = sessionsDir();
    quint64 gen = 0;
    {
        QMutexLocker lk(&gSessionCacheMutex);
        gen = ++gLatestSaveGen[sessionId];
        gPendingAsyncPayloads.insert(sessionId, payload);
    }

    AiDbWorker::instance().enqueue(useDb, nullptr,
        [sessionId, payload, projectId, useDb, localDir, gen, onFinishedGui](bool dbReady) {
            {
                QMutexLocker lk(&gSessionCacheMutex);
                if (gLatestSaveGen.value(sessionId, 0) != gen) {
                    return; // Superseded by a newer save for the same session
                }
            }
            const bool ok = persistSessionImpl(sessionId, payload, projectId, useDb && dbReady, localDir);
            {
                QMutexLocker lk(&gSessionCacheMutex);
                if (gLatestSaveGen.value(sessionId, 0) == gen) {
                    gPendingAsyncPayloads.remove(sessionId);
                }
            }
            if (onFinishedGui) {
                if (QCoreApplication *app = QCoreApplication::instance()) {
                    QMetaObject::invokeMethod(app, [onFinishedGui, ok]() {
                        onFinishedGui(ok);
                    }, Qt::QueuedConnection);
                }
            }
        });
}

bool AiSessionStore::loadSession(const QString &sessionId, QJsonObject &payloadOut)
{
    if (sessionId.trimmed().isEmpty()) return false;

    {
        QMutexLocker lk(&gSessionCacheMutex);
        const auto pendingIt = gPendingAsyncPayloads.constFind(sessionId);
        if (pendingIt != gPendingAsyncPayloads.cend()) {
            payloadOut = pendingIt.value();
            return true;
        }
    }

    if (isDbSessionStorageAvailable()) {
        QSqlQuery q(dbCon);
        q.prepare(QStringLiteral("SELECT payload_json, title FROM v_ai_chat_sessions WHERE id = :id"));
        q.bindValue(":id", sessionId);
        if (q.exec() && q.next()) {
            const QJsonDocument doc = QJsonDocument::fromJson(q.value(0).toString().toUtf8());
            if (doc.isObject()) {
                {
                    QMutexLocker lk(&gSessionCacheMutex);
                    gKnownDbSessionIds.insert(sessionId);
                }
                payloadOut = doc.object();
                const QString dbTitle = q.value(1).toString().trimmed();
                if (!dbTitle.isEmpty()) payloadOut.insert("title", dbTitle);
                return true;
            }
        }
    }

    QFile f(safeSessionFilePath(sessionId));
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    if (!doc.isObject()) {
        return false;
    }
    payloadOut = doc.object();
    return true;
}

bool AiSessionStore::renameSession(const QString &sessionId, const QString &newTitle)
{
    if (sessionId.trimmed().isEmpty() || newTitle.trimmed().isEmpty()) return false;
    if (isDbSessionStorageAvailable()) {
        QSqlQuery q(dbCon);
        q.prepare(QStringLiteral("UPDATE v_ai_chat_sessions SET title = :title WHERE id = :id"));
        q.bindValue(":title", newTitle.trimmed());
        q.bindValue(":id", sessionId);
        if (q.exec() && q.numRowsAffected() > 0) {
            invalidateSessionsCache();
            return true;
        }
    }

    QJsonObject obj;
    if (!loadSession(sessionId, obj)) return false;
    obj.insert("title", newTitle.trimmed());
    return saveSession(sessionId, obj, obj.value("project_id").toInt(0));
}

bool AiSessionStore::deleteSession(const QString &sessionId)
{
    if (sessionId.trimmed().isEmpty()) return false;
    bool hadPendingAsync = false;
    {
        QMutexLocker lk(&gSessionCacheMutex);
        hadPendingAsync = gPendingAsyncPayloads.contains(sessionId);
        ++gLatestSaveGen[sessionId];
        gPendingAsyncPayloads.remove(sessionId);
    }
    if (hadPendingAsync) {
        AiDbWorker::instance().waitForIdle(1500);
    }
    bool removedDb = false;
    if (isDbSessionStorageAvailable()) {
        QSqlQuery q(dbCon);
        q.prepare(QStringLiteral("DELETE FROM v_ai_chat_sessions WHERE id = :id"));
        q.bindValue(":id", sessionId);
        if (q.exec() && q.numRowsAffected() > 0) {
            removedDb = true;
            QMutexLocker lk(&gSessionCacheMutex);
            gKnownDbSessionIds.remove(sessionId);
        }
    }
    const bool removedLocal = QFile::remove(safeSessionFilePath(sessionId));
    if (removedLocal) {
        removeLocalIndexEntry(sessionId);
    }
    if (removedDb || removedLocal) {
        invalidateSessionsCache();
    }
    return removedDb || removedLocal;
}

int AiSessionStore::deleteSessionsOlderThan(int days)
{
    if (days <= 0) return 0;
    const QDateTime cutoff = QDateTime::currentDateTime().addDays(-days);
    int removed = 0;
    const QList<AiSessionSummary> all = listSessions(true);
    for (const auto &s : all) {
        if (s.updatedAt.isValid() && s.updatedAt < cutoff) {
            if (deleteSession(s.id)) ++removed;
        }
    }
    if (removed > 0) invalidateSessionsCache();
    return removed;
}

void AiSessionStore::recordWorkflowUsage(const QString &workflowId)
{
    const QString id = workflowId.trimmed();
    if (id.isEmpty()) return;
    QSettings s(QStringLiteral("VProject"), QStringLiteral("AiAssistant"));
    s.beginGroup(QStringLiteral("workflowUsage"));
    const int prev = s.value(id + QStringLiteral("/count"), 0).toInt();
    s.setValue(id + QStringLiteral("/count"), prev + 1);
    s.setValue(id + QStringLiteral("/lastUsed"), QDateTime::currentSecsSinceEpoch());
    s.endGroup();
}

void AiSessionStore::loadWorkflowUsage(QHash<QString, int> &countsOut, QHash<QString, qint64> &lastUsedOut)
{
    countsOut.clear();
    lastUsedOut.clear();
    QSettings s(QStringLiteral("VProject"), QStringLiteral("AiAssistant"));
    s.beginGroup(QStringLiteral("workflowUsage"));
    for (const QString &id : s.childGroups()) {
        const int c = s.value(id + QStringLiteral("/count"), 0).toInt();
        const qint64 ts = s.value(id + QStringLiteral("/lastUsed"), 0).toLongLong();
        if (c > 0) {
            countsOut.insert(id, c);
            lastUsedOut.insert(id, ts);
        }
    }
    s.endGroup();
}

QStringList AiSessionStore::rankQuickStartIds(const QStringList &candidateIds,
                                              const QHash<QString, int> &counts,
                                              const QHash<QString, qint64> &lastUsed,
                                              const QHash<QString, int> &defaultPriority,
                                              int limit)
{
    QStringList ordered = candidateIds;
    std::stable_sort(ordered.begin(), ordered.end(), [&](const QString &a, const QString &b) {
        const int ca = counts.value(a, 0);
        const int cb = counts.value(b, 0);
        if (ca != cb) return ca > cb;
        if (ca > 0) {
            const qint64 ta = lastUsed.value(a, 0);
            const qint64 tb = lastUsed.value(b, 0);
            if (ta != tb) return ta > tb;
        }
        return defaultPriority.value(a, 0) > defaultPriority.value(b, 0);
    });
    if (limit > 0 && ordered.size() > limit) {
        ordered = ordered.mid(0, limit);
    }
    return ordered;
}

// =========================================================================
// Shared Per-Project Markdown Knowledge Base
// =========================================================================

QString AiSessionStore::knowledgeDir()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) {
        base = QDir::homePath() + "/.vproject_ai";
    }
    const QString dirPath = base + "/AiProjectKnowledge";
    QDir().mkpath(dirPath);
    return dirPath;
}

bool AiSessionStore::isDbKnowledgeAvailable()
{
    return dbViewExistsAndAccessible(QStringLiteral("v_ai_project_knowledge"));
}

QString AiSessionStore::knowledgeStorageLabel()
{
    return isDbKnowledgeAvailable()
        ? QStringLiteral("База проектов (общая для всех сотрудников)")
        : QStringLiteral("Локальный черновик на ПК (таблица v_ai_project_knowledge ещё не создана в БД)");
}

bool AiSessionStore::tryGetCachedProjectKnowledge(int projectId, AiProjectKnowledgeRecord &out)
{
    if (projectId <= 0) return false;
    QMutexLocker lk(&gSessionCacheMutex);
    const auto it = gKbCache.constFind(projectId);
    if (it != gKbCache.cend() && it->age.isValid() && it->age.elapsed() < 60000) {
        out = it->rec;
        return true;
    }
    return false;
}

void AiSessionStore::loadProjectKnowledgeAsync(int projectId,
                                               std::function<void(AiProjectKnowledgeRecord)> onLoadedGui)
{
    if (projectId <= 0) {
        if (onLoadedGui) {
            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [onLoadedGui]() {
                    onLoadedGui(AiProjectKnowledgeRecord{});
                }, Qt::QueuedConnection);
            }
        }
        return;
    }

    AiProjectKnowledgeRecord cached;
    if (tryGetCachedProjectKnowledge(projectId, cached)) {
        if (onLoadedGui) {
            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [onLoadedGui, cached]() {
                    onLoadedGui(cached);
                }, Qt::QueuedConnection);
            }
        }
        return;
    }

    const bool useDb = MainWindow::IsInitialized() && dbCon.isOpen();
    const auto snap = useDb ? AiDbWorker::captureLookupSnapshot() : std::make_shared<AiDbThreadSnapshot>();
    const QString localKbDir = knowledgeDir();

    AiDbWorker::instance().enqueue(useDb, snap,
        [projectId, useDb, localKbDir, onLoadedGui](bool dbReady) {
            AiProjectKnowledgeRecord rec;
            rec.projectId = projectId;

            if (useDb && dbReady && AiDbLookup::canSelectView(QStringLiteral("v_ai_project_knowledge"))) {
                QSqlQuery q(dbCon);
                q.prepare(QStringLiteral(
                    "SELECT content_md, version_num, updated_by, updated_at "
                    "FROM v_ai_project_knowledge WHERE id_project = :pid"));
                q.bindValue(":pid", projectId);
                if (q.exec() && q.next()) {
                    rec.contentMd = q.value(0).toString();
                    rec.versionNum = q.value(1).toInt();
                    rec.updatedBy = AiDbLookup::userDisplayName(q.value(2).toString());
                    rec.updatedAt = q.value(3).toDateTime();
                    rec.fromDatabase = true;
                    rec.exists = true;
                }
            }
            if (!rec.exists) {
                const QString path = localKbDir + QStringLiteral("/project_%1.md").arg(projectId);
                QFile f(path);
                if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
                    rec.contentMd = QString::fromUtf8(f.readAll());
                    rec.versionNum = 1;
                    rec.updatedAt = QFileInfo(path).lastModified();
                    rec.fromDatabase = false;
                    rec.exists = true;
                    f.close();
                }
            }

            {
                QMutexLocker lk(&gSessionCacheMutex);
                CachedProjectKnowledgeEntry entry;
                entry.rec = rec;
                entry.age.start();
                gKbCache.insert(projectId, entry);
            }

            if (onLoadedGui) {
                if (QCoreApplication *app = QCoreApplication::instance()) {
                    QMetaObject::invokeMethod(app, [onLoadedGui, rec]() {
                        onLoadedGui(rec);
                    }, Qt::QueuedConnection);
                }
            }
        });
}

AiProjectKnowledgeRecord AiSessionStore::loadProjectKnowledge(int projectId)
{
    AiProjectKnowledgeRecord rec;
    rec.projectId = projectId;
    if (projectId <= 0) return rec;

    if (tryGetCachedProjectKnowledge(projectId, rec)) {
        return rec;
    }

    const bool canQueryDb = AiDbLookup::hasSnapshot()
        ? (dbCon.isOpen() && AiDbLookup::canSelectView(QStringLiteral("v_ai_project_knowledge")))
        : isDbKnowledgeAvailable();
    if (canQueryDb) {
        QSqlQuery q(dbCon);
        q.prepare(QStringLiteral(
            "SELECT content_md, version_num, updated_by, updated_at "
            "FROM v_ai_project_knowledge WHERE id_project = :pid"));
        q.bindValue(":pid", projectId);
        if (q.exec() && q.next()) {
            rec.contentMd = q.value(0).toString();
            rec.versionNum = q.value(1).toInt();
            rec.updatedBy = AiDbLookup::userDisplayName(q.value(2).toString());
            rec.updatedAt = q.value(3).toDateTime();
            rec.fromDatabase = true;
            rec.exists = true;
            QMutexLocker lk(&gSessionCacheMutex);
            CachedProjectKnowledgeEntry entry;
            entry.rec = rec;
            entry.age.start();
            gKbCache.insert(projectId, entry);
            return rec;
        }
    }

    // Local fallback
    const QString path = localKnowledgeFilePath(projectId);
    QFile f(path);
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        rec.contentMd = QString::fromUtf8(f.readAll());
        rec.versionNum = 1;
        rec.updatedAt = QFileInfo(path).lastModified();
        if (!AiDbLookup::hasSnapshot() && MainWindow::IsInitialized() && gUsers && gUsers->CurrentUser()) {
            rec.updatedBy = gUsers->CurrentUser()->NameConst();
        }
        rec.fromDatabase = false;
        rec.exists = true;
        f.close();
    }
    {
        QMutexLocker lk(&gSessionCacheMutex);
        CachedProjectKnowledgeEntry entry;
        entry.rec = rec;
        entry.age.start();
        gKbCache.insert(projectId, entry);
    }
    return rec;
}

bool AiSessionStore::saveProjectKnowledge(int projectId, const QString &contentMd, QString *errOut)
{
    if (projectId <= 0) {
        if (errOut) *errOut = QStringLiteral("Не указан корректный ID проекта.");
        return false;
    }
    {
        QMutexLocker lk(&gSessionCacheMutex);
        gKbCache.remove(projectId);
    }

    if (isDbKnowledgeAvailable()) {
        QSqlQuery upd(dbCon);
        upd.prepare(QStringLiteral(
            "UPDATE v_ai_project_knowledge SET content_md = :md WHERE id_project = :pid"));
        upd.bindValue(":md", contentMd);
        upd.bindValue(":pid", projectId);
        if (upd.exec() && upd.numRowsAffected() > 0) {
            return true;
        }

        QSqlQuery ins(dbCon);
        ins.prepare(QStringLiteral(
            "INSERT INTO v_ai_project_knowledge (id_project, content_md) VALUES (:pid, :md)"));
        ins.bindValue(":pid", projectId);
        ins.bindValue(":md", contentMd);
        if (ins.exec()) {
            return true;
        }
        if (errOut) {
            *errOut = QStringLiteral("Ошибка сохранения базы знаний в БД: %1").arg(ins.lastError().text());
        }
        return false;
    }

    // Local fallback
    QFile f(localKnowledgeFilePath(projectId));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        if (errOut) *errOut = QStringLiteral("Не удалось сохранить локальный файл базы знаний проекта.");
        return false;
    }
    f.write(contentMd.toUtf8());
    f.close();
    return true;
}

QList<AiKnowledgeHistoryItem> AiSessionStore::listProjectKnowledgeHistory(int projectId)
{
    QList<AiKnowledgeHistoryItem> out;
    if (projectId <= 0 || !MainWindow::IsInitialized() || !dbCon.isOpen() || !gUserRight ||
        !gUserRight->CanSelect(QStringLiteral("v_ai_project_knowledge_history"))) {
        return out;
    }

    QSqlQuery q(dbCon);
    q.prepare(QStringLiteral(
        "SELECT version_num, content_md, updated_by, updated_at "
        "FROM v_ai_project_knowledge_history WHERE id_project = :pid "
        "ORDER BY version_num DESC LIMIT 30"));
    q.bindValue(":pid", projectId);
    if (q.exec()) {
        while (q.next()) {
            AiKnowledgeHistoryItem item;
            item.versionNum = q.value(0).toInt();
            item.contentMd = q.value(1).toString();
            const QString login = q.value(2).toString();
            if (gUsers) {
                if (UserData *u = gUsers->FindByLogin(login)) {
                    item.updatedBy = u->NameConst().isEmpty() ? login : u->NameConst();
                } else {
                    item.updatedBy = login;
                }
            } else {
                item.updatedBy = login;
            }
            item.updatedAt = q.value(3).toDateTime();
            out.append(item);
        }
    }
    return out;
}
