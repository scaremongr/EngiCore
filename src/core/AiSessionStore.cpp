#include "AiSessionStore.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"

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
                        bool allowRemote,
                        const QString &localDir)
{
    if (allowRemote && AiHostRegistry::host()->saveRemoteSession(sessionId, payload, projectId)) {
        AiSessionStore::invalidateSessionsCache();
        return true;
    }

    const QByteArray compactJson = QJsonDocument(payload).toJson(QJsonDocument::Compact);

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
    return AiSessionStore::knowledgeDir() + QStringLiteral("/project_%1.md").arg(projectId);
}

} // namespace

// =========================================================================
// Chat Sessions
// =========================================================================

QString AiSessionStore::sessionsDir()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) {
        base = QDir::homePath() + QStringLiteral("/.") + AiHostRegistry::host()->appIdentity().tempSubdir;
    }
    const QString dirPath = base + QStringLiteral("/AiSessions");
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
    return AiHostRegistry::host()->isRemoteSessionStorageAvailable();
}

QString AiSessionStore::sessionStorageLabel()
{
    auto *host = AiHostRegistry::host();
    const QString custom = host->remoteSessionStorageLabel();
    if (!custom.isEmpty()) {
        return custom;
    }
    return QStringLiteral("Локально на этом ПК (JSON)");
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
        if (!forceRefresh && gSessionCacheValid && gSessionCacheFromDb == useDb &&
            gSessionCacheAge.isValid() && gSessionCacheAge.elapsed() < 30000) {
            return gSessionCacheList;
        }
    }

    QList<AiSessionSummary> out;

    if (useDb && AiHostRegistry::host()->listRemoteSessions(out)) {
        QMutexLocker lk(&gSessionCacheMutex);
        gSessionCacheList = out;
        gSessionCacheFromDb = true;
        gSessionCacheValid = true;
        gSessionCacheAge.restart();
        return out;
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
        AiHostRegistry::host()->waitBackgroundIoIdle(2000);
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

    auto *host = AiHostRegistry::host();
    const bool useDb = host->isHostReady() && host->isRemoteSessionStorageAvailable();
    const QString localDir = sessionsDir();
    quint64 gen = 0;
    {
        QMutexLocker lk(&gSessionCacheMutex);
        gen = ++gLatestSaveGen[sessionId];
        gPendingAsyncPayloads.insert(sessionId, payload);
    }

    host->enqueueBackgroundIo(useDb, [sessionId, payload, projectId, useDb, localDir, gen, onFinishedGui]() {
        {
            QMutexLocker lk(&gSessionCacheMutex);
            if (gLatestSaveGen.value(sessionId, 0) != gen) {
                return;
            }
        }
        const bool ok = persistSessionImpl(sessionId, payload, projectId, useDb, localDir);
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

    const bool localPilot = AiPrivacyShield::isLocalPilotProfile();
    auto finishLoaded = [localPilot, &payloadOut]() -> bool {
        if (localPilot) {
            payloadOut = AiPrivacyShield::sanitizeSessionPayloadForProfile(payloadOut, AiRuntimeProfile::LocalPilot);
        }
        return true;
    };

    {
        QMutexLocker lk(&gSessionCacheMutex);
        const auto pendingIt = gPendingAsyncPayloads.constFind(sessionId);
        if (pendingIt != gPendingAsyncPayloads.cend()) {
            payloadOut = pendingIt.value();
            return finishLoaded();
        }
    }

    if (!localPilot && isDbSessionStorageAvailable() && AiHostRegistry::host()->loadRemoteSession(sessionId, payloadOut)) {
        return finishLoaded();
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
    return finishLoaded();
}

bool AiSessionStore::renameSession(const QString &sessionId, const QString &newTitle)
{
    if (sessionId.trimmed().isEmpty() || newTitle.trimmed().isEmpty()) return false;
    if (isDbSessionStorageAvailable() && AiHostRegistry::host()->renameRemoteSession(sessionId, newTitle.trimmed())) {
        invalidateSessionsCache();
        return true;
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
        AiHostRegistry::host()->waitBackgroundIoIdle(1500);
    }
    bool removedDb = false;
    if (isDbSessionStorageAvailable()) {
        removedDb = AiHostRegistry::host()->deleteRemoteSession(sessionId);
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
    const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
    QSettings s(appId.settingsOrg, appId.settingsApp);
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
    const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
    QSettings s(appId.settingsOrg, appId.settingsApp);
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
        base = QDir::homePath() + QStringLiteral("/.") + AiHostRegistry::host()->appIdentity().tempSubdir;
    }
    const QString dirPath = base + QStringLiteral("/AiProjectKnowledge");
    QDir().mkpath(dirPath);
    return dirPath;
}

bool AiSessionStore::isDbKnowledgeAvailable()
{
    return AiHostRegistry::host()->isRemoteKnowledgeAvailable();
}

QString AiSessionStore::knowledgeStorageLabel()
{
    const QString custom = AiHostRegistry::host()->remoteKnowledgeStorageLabel();
    if (!custom.isEmpty()) {
        return custom;
    }
    return QStringLiteral("Локальная база знаний (Markdown)");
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

    auto *host = AiHostRegistry::host();
    const bool useDb = host->isHostReady() && host->isRemoteKnowledgeAvailable();
    const QString localKbDir = knowledgeDir();

    host->enqueueBackgroundIo(useDb, [projectId, useDb, localKbDir, onLoadedGui]() {
        AiProjectKnowledgeRecord rec;
        rec.projectId = projectId;

        if (useDb) {
            AiHostRegistry::host()->loadRemoteKnowledge(projectId, rec);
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

    auto *host = AiHostRegistry::host();
    if (host->loadRemoteKnowledge(projectId, rec) && rec.exists) {
        QMutexLocker lk(&gSessionCacheMutex);
        CachedProjectKnowledgeEntry entry;
        entry.rec = rec;
        entry.age.start();
        gKbCache.insert(projectId, entry);
        return rec;
    }

    // Local fallback
    const QString path = localKnowledgeFilePath(projectId);
    QFile f(path);
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        rec.contentMd = QString::fromUtf8(f.readAll());
        rec.versionNum = 1;
        rec.updatedAt = QFileInfo(path).lastModified();
        rec.updatedBy = host->currentUserDisplayName();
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

    auto *host = AiHostRegistry::host();
    if (host->isRemoteKnowledgeAvailable()) {
        return host->saveRemoteKnowledge(projectId, contentMd, errOut);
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
    if (projectId <= 0) return {};
    return AiHostRegistry::host()->listRemoteKnowledgeHistory(projectId);
}
