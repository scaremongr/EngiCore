#include "AiSessionStore.h"
#include "AiFileBoundaryPolicy.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"
#include "runtime/AiProjectKnowledgeIndex.h"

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
QString gLocalStorageRootOverride;
int gDefaultRetentionDays = 30;
AiDataSensitivityClass gDefaultSensitivity = AiDataSensitivityClass::Confidential;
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

QString sanitizeKeyToken(const QString &raw)
{
    QString out;
    out.reserve(raw.size());
    for (QChar ch : raw) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('-') || ch == QLatin1Char('.')) {
            out += ch;
        } else {
            out += QLatin1Char('_');
        }
    }
    return out.isEmpty() ? QStringLiteral("key") : out;
}

/// Persistent file-backed keystore encrypting session symmetric keys via OS DPAPI (AiPrivacyShield::protectSecret).
class AiFileBackedDpapiKeyStore final : public IAiProtectedKeyStore
{
public:
    explicit AiFileBackedDpapiKeyStore(const QString &classifiedRootDir)
        : mKeyDir(classifiedRootDir + QStringLiteral("/keystore"))
    {}

    bool isAvailable() const override { return true; }
    QString backendName() const override
    {
#ifdef Q_OS_WIN
        return QStringLiteral("windows_dpapi_file");
#else
        return QStringLiteral("protected_file_store");
#endif
    }

    QString keyPath(const QString &keyId) const
    {
        return mKeyDir + QLatin1Char('/') + sanitizeKeyToken(keyId) + QStringLiteral(".key");
    }

    bool putSecret(const QString &keyId, const QByteArray &plain, QString *errOut = nullptr) override
    {
        QDir().mkpath(mKeyDir);
        const QString wrapped = AiPrivacyShield::protectSecret(QString::fromLatin1(plain.toBase64()));
        return AiFileBoundaryPolicy::writeFileAtomic(keyPath(keyId), wrapped.toUtf8(), errOut);
    }

    bool getSecret(const QString &keyId, QByteArray &plainOut, QString *errOut = nullptr) const override
    {
        QFile f(keyPath(keyId));
        if (!f.open(QIODevice::ReadOnly)) {
            if (errOut) *errOut = QStringLiteral("Ключ сессии '%1' не найден.").arg(keyId);
            return false;
        }
        const QString wrapped = QString::fromUtf8(f.readAll());
        f.close();
        const QString b64 = AiPrivacyShield::unprotectSecret(wrapped);
        plainOut = QByteArray::fromBase64(b64.toLatin1());
        if (plainOut.isEmpty()) {
            if (errOut) *errOut = QStringLiteral("Не удалось расшифровать ключ сессии '%1'.").arg(keyId);
            return false;
        }
        return true;
    }

    bool removeSecret(const QString &keyId) override
    {
        return QFile::remove(keyPath(keyId));
    }

    bool containsSecret(const QString &keyId) const override
    {
        return QFileInfo::exists(keyPath(keyId));
    }

private:
    QString mKeyDir;
};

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
    AiFileBoundaryPolicy::writeFileAtomic(localIndexFilePathInDir(dirPath), QJsonDocument(root).toJson(QJsonDocument::Compact));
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
                        const QString &localDir,
                        const QString &classifiedDir,
                        int retentionDays,
                        AiDataSensitivityClass sensitivity)
{
    if (allowRemote && AiHostRegistry::host()->saveRemoteSession(sessionId, payload, projectId)) {
        AiSessionStore::invalidateSessionsCache();
        return true;
    }

    const QByteArray compactJson = QJsonDocument(payload).toJson(QJsonDocument::Compact);

    // Local encrypted classified fallback (SEC04 + APP04)
    QMutexLocker idxLk(&gLocalIndexMutex);
    AiFileBackedDpapiKeyStore keyStore(classifiedDir);
    AiClassifiedStorageManager mgr(classifiedDir, &keyStore);
    AiClassifiedSessionMetadata meta;
    const bool hadMeta = mgr.loadSessionMetadata(sessionId, meta);
    const QString targetProjStr = QString::number(projectId > 0 ? projectId : payload.value("project_id").toInt(0));
    const qint64 targetTtlMs = static_cast<qint64>(qMax(1, retentionDays)) * 24LL * 3600LL * 1000LL;
    const bool metaUnchanged = hadMeta &&
                               meta.sessionId == sessionId &&
                               meta.projectId == targetProjStr &&
                               meta.sensitivity == sensitivity &&
                               meta.retentionTtlMs == targetTtlMs &&
                               !meta.allowPlainFallback &&
                               meta.createdAtUtcMs > 0;
    meta.sessionId = sessionId;
    meta.projectId = targetProjStr;
    meta.sensitivity = sensitivity;
    if (meta.createdAtUtcMs <= 0) {
        meta.createdAtUtcMs = QDateTime::currentMSecsSinceEpoch();
    }
    meta.retentionTtlMs = targetTtlMs;
    meta.allowPlainFallback = false;

    if (!metaUnchanged && !mgr.createOrUpdateSession(meta)) {
        return false;
    }
    const AiStorageOpResult stRes = mgr.storeArtifact(
        sessionId,
        AiStorageArtifactClass::History,
        QStringLiteral("transcript"),
        compactJson);
    if (!stRes.ok) {
        // Fail-closed for Confidential/Restricted local storage
        return false;
    }

    // Store non-secret summary metadata in classified dir index; remove any plaintext legacy copy
    AiSessionSummary s;
    s.id = sessionId;
    s.projectId = projectId > 0 ? projectId : payload.value("project_id").toInt(0);
    s.title = payload.value("title").toString().trimmed();
    if (s.title.isEmpty()) s.title = QStringLiteral("Сессия без названия");
    s.createdAt = QDateTime::fromString(payload.value("created_at").toString(), Qt::ISODate);
    s.updatedAt = QDateTime::fromString(payload.value("updated_at").toString(), Qt::ISODate);
    const QDateTime nowDt = QDateTime::currentDateTime();
    if (!s.updatedAt.isValid()) s.updatedAt = nowDt;
    if (!s.createdAt.isValid()) s.createdAt = s.updatedAt;
    s.messageCount = payload.value("user_message_count").toInt(0);

    const QString cIdxPath = classifiedDir + QStringLiteral("/_classified_index.json");
    static QString sCachedClassifiedPath;
    static qint64 sCachedClassifiedSize = -1;
    static qint64 sCachedClassifiedMtimeMs = -1;
    static QJsonObject sCachedClassifiedEntries;

    const QFileInfo cIdxFiBefore(cIdxPath);
    const qint64 curIdxSize = cIdxFiBefore.exists() ? cIdxFiBefore.size() : -1;
    const qint64 curIdxMtime = cIdxFiBefore.exists() ? cIdxFiBefore.lastModified().toMSecsSinceEpoch() : -1;
    if (sCachedClassifiedPath != cIdxPath ||
        sCachedClassifiedSize != curIdxSize ||
        sCachedClassifiedMtimeMs != curIdxMtime) {
        sCachedClassifiedEntries = QJsonObject{};
        QFile cf(cIdxPath);
        if (cf.open(QIODevice::ReadOnly)) {
            sCachedClassifiedEntries = QJsonDocument::fromJson(cf.readAll()).object().value(QStringLiteral("entries")).toObject();
        }
        sCachedClassifiedPath = cIdxPath;
        sCachedClassifiedSize = curIdxSize;
        sCachedClassifiedMtimeMs = curIdxMtime;
    }
    sCachedClassifiedEntries.insert(sessionId, summaryToIndexObj(s, s.updatedAt.toSecsSinceEpoch(), compactJson.size()));
    QJsonObject idxRoot;
    idxRoot.insert(QStringLiteral("version"), 1);
    idxRoot.insert(QStringLiteral("entries"), sCachedClassifiedEntries);
    if (AiFileBoundaryPolicy::writeFileAtomic(cIdxPath, QJsonDocument(idxRoot).toJson(QJsonDocument::Compact))) {
        const QFileInfo cIdxFiAfter(cIdxPath);
        sCachedClassifiedPath = cIdxPath;
        sCachedClassifiedSize = cIdxFiAfter.exists() ? cIdxFiAfter.size() : -1;
        sCachedClassifiedMtimeMs = cIdxFiAfter.exists() ? cIdxFiAfter.lastModified().toMSecsSinceEpoch() : -1;
    } else {
        sCachedClassifiedPath.clear();
        sCachedClassifiedSize = -1;
        sCachedClassifiedMtimeMs = -1;
    }

    const QString legacyFile = safeSessionFilePathInDir(localDir, sessionId);
    if (QFileInfo::exists(legacyFile)) {
        QFile::remove(legacyFile);
    }
    AiSessionStore::invalidateSessionsCache();
    return true;
}

QString localKnowledgeFilePath(int projectId)
{
    return AiSessionStore::knowledgeDir() + QStringLiteral("/project_%1.md").arg(projectId);
}

} // namespace

// =========================================================================
// Chat Sessions
// =========================================================================

void AiSessionStore::setLocalStorageRootOverride(const QString &dirPath)
{
    {
        QMutexLocker lk(&gSessionCacheMutex);
        gLocalStorageRootOverride = dirPath.trimmed();
        gSessionCacheValid = false;
        gSessionCacheList.clear();
        gKbCache.clear();
    }
}

QString AiSessionStore::sessionsDir()
{
    QString dirPath;
    if (!gLocalStorageRootOverride.isEmpty()) {
        dirPath = gLocalStorageRootOverride + QStringLiteral("/AiSessions");
    } else {
        QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        if (base.isEmpty()) {
            base = QDir::homePath() + QStringLiteral("/.") + AiHostRegistry::host()->appIdentity().tempSubdir;
        }
        dirPath = base + QStringLiteral("/AiSessions");
    }
    QDir().mkpath(dirPath);
    return dirPath;
}

QString AiSessionStore::classifiedSessionsDir()
{
    QString dirPath;
    if (!gLocalStorageRootOverride.isEmpty()) {
        dirPath = gLocalStorageRootOverride + QStringLiteral("/AiSessionsClassified");
    } else {
        QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        if (base.isEmpty()) {
            base = QDir::homePath() + QStringLiteral("/.") + AiHostRegistry::host()->appIdentity().tempSubdir;
        }
        dirPath = base + QStringLiteral("/AiSessionsClassified");
    }
    QDir().mkpath(dirPath);
    return dirPath;
}

QString AiSessionStore::knowledgeIndexDbPath()
{
    return knowledgeDir() + QStringLiteral("/knowledge_index.sqlite");
}

int AiSessionStore::defaultRetentionDays()
{
    if (!gLocalStorageRootOverride.isEmpty()) {
        return qBound(1, gDefaultRetentionDays, 3650);
    }
    const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
    QSettings s(appId.settingsOrg, appId.settingsApp);
    return qBound(1, s.value(QStringLiteral("storage/retentionDays"), gDefaultRetentionDays).toInt(), 3650);
}

void AiSessionStore::setDefaultRetentionDays(int days)
{
    const int clamped = qBound(1, days, 3650);
    gDefaultRetentionDays = clamped;
    if (gLocalStorageRootOverride.isEmpty()) {
        const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
        QSettings s(appId.settingsOrg, appId.settingsApp);
        s.setValue(QStringLiteral("storage/retentionDays"), clamped);
    }
}

AiDataSensitivityClass AiSessionStore::defaultSessionSensitivity()
{
    return gDefaultSensitivity;
}

void AiSessionStore::setDefaultSessionSensitivity(AiDataSensitivityClass cls)
{
    gDefaultSensitivity = cls;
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

    // Fast indexed local JSON fallback + classified encrypted session summaries
    {
        QMutexLocker idxLk(&gLocalIndexMutex);
        QSet<QString> seenIds;

        // 1. Read non-secret summaries from classified encrypted sessions store
        const QString cDir = classifiedSessionsDir();
        QJsonObject cIndexEntries;
        {
            QFile cf(cDir + QStringLiteral("/_classified_index.json"));
            if (cf.open(QIODevice::ReadOnly)) {
                cIndexEntries = QJsonDocument::fromJson(cf.readAll()).object().value(QStringLiteral("entries")).toObject();
            }
        }
        const QDir cSessionsRoot(cDir + QStringLiteral("/sessions"));
        const QFileInfoList cDirs = cSessionsRoot.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &sd : cDirs) {
            const QString sid = sd.fileName();
            if (!QFileInfo::exists(sd.absoluteFilePath() + QStringLiteral("/history/transcript.dat"))) {
                continue;
            }
            const QJsonObject co = cIndexEntries.value(sid).toObject();
            AiSessionSummary s;
            s.id = co.value(QStringLiteral("id")).toString(sid);
            s.projectId = co.value(QStringLiteral("project_id")).toInt(0);
            s.title = co.value(QStringLiteral("title")).toString().trimmed();
            if (s.title.isEmpty()) s.title = sid;
            s.createdAt = QDateTime::fromString(co.value(QStringLiteral("created_at")).toString(), Qt::ISODate);
            s.updatedAt = QDateTime::fromString(co.value(QStringLiteral("updated_at")).toString(), Qt::ISODate);
            if (!s.updatedAt.isValid()) s.updatedAt = sd.lastModified();
            if (!s.createdAt.isValid()) s.createdAt = s.updatedAt;
            s.messageCount = co.value(QStringLiteral("user_message_count")).toInt(0);
            s.fromDatabase = false;
            out.append(s);
            seenIds.insert(s.id);
        }

        // 2. Also inspect any legacy JSON sessions not yet migrated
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
                    if (!seenIds.contains(s.id)) {
                        out.append(s);
                        seenIds.insert(s.id);
                    }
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
            if (!seenIds.contains(s.id)) {
                out.append(s);
                seenIds.insert(s.id);
            }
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
    bool pendingMatches = false;
    {
        QMutexLocker lk(&gSessionCacheMutex);
        const auto it = gPendingAsyncPayloads.constFind(sessionId);
        if (it != gPendingAsyncPayloads.constEnd()) {
            hadPendingAsync = true;
            QJsonObject prevNorm = it.value();
            QJsonObject curNorm = payload;
            prevNorm.remove(QStringLiteral("updated_at"));
            curNorm.remove(QStringLiteral("updated_at"));
            pendingMatches = (prevNorm == curNorm);
        }
        if (!pendingMatches) {
            ++gLatestSaveGen[sessionId];
            gPendingAsyncPayloads.remove(sessionId);
        }
    }
    if (hadPendingAsync) {
        AiHostRegistry::host()->waitBackgroundIoIdle(2000);
        if (pendingMatches) {
            QMutexLocker lk(&gSessionCacheMutex);
            if (!gPendingAsyncPayloads.contains(sessionId)) {
                return true;
            }
            ++gLatestSaveGen[sessionId];
            gPendingAsyncPayloads.remove(sessionId);
        }
    }
    return persistSessionImpl(sessionId, payload, projectId,
                              isDbSessionStorageAvailable(), sessionsDir(),
                              classifiedSessionsDir(), defaultRetentionDays(), defaultSessionSensitivity());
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
    const QString classifiedDir = classifiedSessionsDir();
    const int retentionDays = defaultRetentionDays();
    const AiDataSensitivityClass sensitivity = defaultSessionSensitivity();
    quint64 gen = 0;
    {
        QMutexLocker lk(&gSessionCacheMutex);
        gen = ++gLatestSaveGen[sessionId];
        gPendingAsyncPayloads.insert(sessionId, payload);
    }

    host->enqueueBackgroundIo(useDb, [sessionId, payload, projectId, useDb, localDir, classifiedDir, retentionDays, sensitivity, gen, onFinishedGui]() {
        {
            QMutexLocker lk(&gSessionCacheMutex);
            if (gLatestSaveGen.value(sessionId, 0) != gen) {
                return;
            }
        }
        const bool ok = persistSessionImpl(sessionId, payload, projectId, useDb, localDir, classifiedDir, retentionDays, sensitivity);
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

    // Check classified encrypted store first (SEC04 + APP04)
    {
        const QString cDir = classifiedSessionsDir();
        AiFileBackedDpapiKeyStore keyStore(cDir);
        AiClassifiedStorageManager mgr(cDir, &keyStore);
        QByteArray raw;
        const AiStorageOpResult rdRes = mgr.readArtifact(sessionId, AiStorageArtifactClass::History, QStringLiteral("transcript"), raw);
        if (rdRes.ok) {
            const QJsonDocument doc = QJsonDocument::fromJson(raw);
            if (doc.isObject()) {
                payloadOut = doc.object();
                return finishLoaded();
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
    bool removedClassified = false;
    {
        QMutexLocker idxLk(&gLocalIndexMutex);
        const QString cDir = classifiedSessionsDir();
        const QString sessPath = cDir + QStringLiteral("/sessions/") + sanitizeKeyToken(sessionId);
        if (QDir(sessPath).exists()) {
            removedClassified = QDir(sessPath).removeRecursively();
        }
        AiFileBackedDpapiKeyStore keyStore(cDir);
        keyStore.removeSecret(QStringLiteral("session_key:%1").arg(sanitizeKeyToken(sessionId)));
        const QString cIdxPath = cDir + QStringLiteral("/_classified_index.json");
        QFile cf(cIdxPath);
        if (cf.open(QIODevice::ReadOnly)) {
            QJsonObject idxRoot = QJsonDocument::fromJson(cf.readAll()).object();
            cf.close();
            QJsonObject entries = idxRoot.value(QStringLiteral("entries")).toObject();
            if (entries.contains(sessionId)) {
                entries.remove(sessionId);
                idxRoot.insert(QStringLiteral("entries"), entries);
                AiFileBoundaryPolicy::writeFileAtomic(cf.fileName(), QJsonDocument(idxRoot).toJson(QJsonDocument::Compact));
            }
        }
    }
    if (removedDb || removedLocal || removedClassified) {
        invalidateSessionsCache();
    }
    return removedDb || removedLocal || removedClassified;
}

AiMigrationReport AiSessionStore::migrateLegacySessionsToClassified(int failAfterItems)
{
    QMutexLocker idxLk(&gLocalIndexMutex);
    const QString legDir = sessionsDir();
    const QString cDir = classifiedSessionsDir();

    // Ensure metadata cache index doesn't masquerade as a legacy transcript during migration
    const QString legIdx = localIndexFilePathInDir(legDir);
    if (QFileInfo::exists(legIdx)) {
        QFile::remove(legIdx);
    }

    AiFileBackedDpapiKeyStore keyStore(cDir);
    AiClassifiedStorageManager mgr(cDir, &keyStore);
    const AiMigrationReport rep = mgr.runResumableMigration(
        legDir, defaultSessionSensitivity(), failAfterItems);

    // Sync migrated items into classified index and remove plaintext legacy copies that succeeded
    QFile stF(cDir + QStringLiteral("/migration_state.json"));
    if (stF.open(QIODevice::ReadOnly)) {
        const QJsonArray doneArr = QJsonDocument::fromJson(stF.readAll()).object().value(QStringLiteral("completed_items")).toArray();
        QFile cf(cDir + QStringLiteral("/_classified_index.json"));
        QJsonObject idxRoot;
        if (cf.open(QIODevice::ReadOnly)) {
            idxRoot = QJsonDocument::fromJson(cf.readAll()).object();
            cf.close();
        }
        QJsonObject entries = idxRoot.value(QStringLiteral("entries")).toObject();
        for (const QJsonValue &v : doneArr) {
            const QString sid = v.toString();
            if (sid.isEmpty()) continue;
            const QString legFile = legDir + QLatin1Char('/') + sid + QStringLiteral(".json");
            if (QFileInfo::exists(legFile)) {
                QFile lf(legFile);
                if (lf.open(QIODevice::ReadOnly)) {
                    const QJsonObject p = QJsonDocument::fromJson(lf.readAll()).object();
                    lf.close();
                    AiSessionSummary s;
                    s.id = sid;
                    s.projectId = p.value(QStringLiteral("project_id")).toInt(0);
                    s.title = p.value(QStringLiteral("title")).toString().trimmed();
                    if (s.title.isEmpty()) s.title = sid;
                    s.createdAt = QDateTime::fromString(p.value(QStringLiteral("created_at")).toString(), Qt::ISODate);
                    s.updatedAt = QDateTime::fromString(p.value(QStringLiteral("updated_at")).toString(), Qt::ISODate);
                    if (!s.updatedAt.isValid()) s.updatedAt = QDateTime::currentDateTime();
                    if (!s.createdAt.isValid()) s.createdAt = s.updatedAt;
                    s.messageCount = p.value(QStringLiteral("user_message_count")).toInt(0);
                    entries.insert(sid, summaryToIndexObj(s, s.updatedAt.toSecsSinceEpoch(), lf.size()));
                }
                if (rep.completed) {
                    QFile::remove(legFile);
                }
            }
        }
        idxRoot.insert(QStringLiteral("version"), 1);
        idxRoot.insert(QStringLiteral("entries"), entries);
        AiFileBoundaryPolicy::writeFileAtomic(cf.fileName(), QJsonDocument(idxRoot).toJson(QJsonDocument::Compact));
    }
    invalidateSessionsCache();
    return rep;
}

AiPurgeReport AiSessionStore::purgeExpiredClassifiedSessions(qint64 nowUtcMs)
{
    QMutexLocker idxLk(&gLocalIndexMutex);
    const QString cDir = classifiedSessionsDir();
    AiFileBackedDpapiKeyStore keyStore(cDir);
    AiClassifiedStorageManager mgr(cDir, &keyStore);
    const AiPurgeReport rep = mgr.purgeExpired(nowUtcMs > 0 ? nowUtcMs : QDateTime::currentMSecsSinceEpoch());
    if (rep.removedSessions > 0) {
        // Prune index entries whose session dirs were removed
        const QString cIdxPath = cDir + QStringLiteral("/_classified_index.json");
        QFile cf(cIdxPath);
        if (cf.open(QIODevice::ReadOnly)) {
            QJsonObject idxRoot = QJsonDocument::fromJson(cf.readAll()).object();
            cf.close();
            QJsonObject entries = idxRoot.value(QStringLiteral("entries")).toObject();
            QJsonObject nextEntries;
            for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
                if (QFileInfo::exists(cDir + QStringLiteral("/sessions/") + sanitizeKeyToken(it.key()) + QStringLiteral("/history/transcript.dat"))) {
                    nextEntries.insert(it.key(), it.value());
                }
            }
            idxRoot.insert(QStringLiteral("entries"), nextEntries);
            AiFileBoundaryPolicy::writeFileAtomic(cf.fileName(), QJsonDocument(idxRoot).toJson(QJsonDocument::Compact));
        }
        invalidateSessionsCache();
    }
    return rep;
}

QJsonObject AiSessionStore::classifiedStorageSummary()
{
    const QString cDir = classifiedSessionsDir();
    const QString legDir = sessionsDir();
    AiFileBackedDpapiKeyStore keyStore(cDir);

    int classifiedCount = 0;
    const QDir cSessionsRoot(cDir + QStringLiteral("/sessions"));
    for (const QFileInfo &sd : cSessionsRoot.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (QFileInfo::exists(sd.absoluteFilePath() + QStringLiteral("/history/transcript.dat"))) {
            ++classifiedCount;
        }
    }

    int legacyCount = 0;
    for (const QFileInfo &fi : QDir(legDir).entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files)) {
        if (fi.fileName() != QLatin1String(kLocalIndexFileName)) {
            ++legacyCount;
        }
    }

    return QJsonObject{
        {QStringLiteral("backend"), keyStore.backendName()},
        {QStringLiteral("classified_dir"), cDir},
        {QStringLiteral("retention_days"), defaultRetentionDays()},
        {QStringLiteral("sensitivity"), AiClassifiedStorageManager::sensitivityToString(defaultSessionSensitivity())},
        {QStringLiteral("classified_sessions"), classifiedCount},
        {QStringLiteral("legacy_unmigrated"), legacyCount}
    };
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

void AiSessionStore::loadWorkflowPreferences(QSet<QString> &pinnedIdsOut,
                                             QSet<QString> &unpinnedIdsOut,
                                             QSet<QString> &hiddenIdsOut)
{
    pinnedIdsOut.clear();
    unpinnedIdsOut.clear();
    hiddenIdsOut.clear();
    const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
    QSettings s(appId.settingsOrg, appId.settingsApp);
    s.beginGroup(QStringLiteral("workflowPrefs"));
    for (const QString &id : s.value(QStringLiteral("pinned")).toStringList()) {
        if (!id.trimmed().isEmpty()) pinnedIdsOut.insert(id.trimmed());
    }
    for (const QString &id : s.value(QStringLiteral("unpinned")).toStringList()) {
        if (!id.trimmed().isEmpty()) unpinnedIdsOut.insert(id.trimmed());
    }
    for (const QString &id : s.value(QStringLiteral("hidden")).toStringList()) {
        if (!id.trimmed().isEmpty()) hiddenIdsOut.insert(id.trimmed());
    }
    s.endGroup();
}

void AiSessionStore::setWorkflowPinned(const QString &workflowId, bool pinned)
{
    const QString id = workflowId.trimmed();
    if (id.isEmpty()) return;
    QSet<QString> pinnedIds, unpinnedIds, hiddenIds;
    loadWorkflowPreferences(pinnedIds, unpinnedIds, hiddenIds);
    if (pinned) {
        pinnedIds.insert(id);
        unpinnedIds.remove(id);
    } else {
        pinnedIds.remove(id);
        unpinnedIds.insert(id);
    }
    const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
    QSettings s(appId.settingsOrg, appId.settingsApp);
    s.beginGroup(QStringLiteral("workflowPrefs"));
    s.setValue(QStringLiteral("pinned"), QStringList(pinnedIds.cbegin(), pinnedIds.cend()));
    s.setValue(QStringLiteral("unpinned"), QStringList(unpinnedIds.cbegin(), unpinnedIds.cend()));
    s.endGroup();
    s.sync();
}

void AiSessionStore::setWorkflowHidden(const QString &workflowId, bool hidden)
{
    const QString id = workflowId.trimmed();
    if (id.isEmpty()) return;
    QSet<QString> pinnedIds, unpinnedIds, hiddenIds;
    loadWorkflowPreferences(pinnedIds, unpinnedIds, hiddenIds);
    if (hidden) {
        hiddenIds.insert(id);
        pinnedIds.remove(id);
        unpinnedIds.remove(id);
    } else {
        hiddenIds.remove(id);
    }
    const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
    QSettings s(appId.settingsOrg, appId.settingsApp);
    s.beginGroup(QStringLiteral("workflowPrefs"));
    s.setValue(QStringLiteral("hidden"), QStringList(hiddenIds.cbegin(), hiddenIds.cend()));
    s.setValue(QStringLiteral("pinned"), QStringList(pinnedIds.cbegin(), pinnedIds.cend()));
    s.setValue(QStringLiteral("unpinned"), QStringList(unpinnedIds.cbegin(), unpinnedIds.cend()));
    s.endGroup();
    s.sync();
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
    QString dirPath;
    if (!gLocalStorageRootOverride.isEmpty()) {
        dirPath = gLocalStorageRootOverride + QStringLiteral("/AiProjectKnowledge");
    } else {
        QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        if (base.isEmpty()) {
            base = QDir::homePath() + QStringLiteral("/.") + AiHostRegistry::host()->appIdentity().tempSubdir;
        }
        dirPath = base + QStringLiteral("/AiProjectKnowledge");
    }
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
    if (!AiFileBoundaryPolicy::writeFileAtomic(localKnowledgeFilePath(projectId), contentMd.toUtf8(), errOut)) return false;

    // Sync local save into SQLite FTS5 versioned knowledge index (AG09 + APP04)
    AiProjectKnowledgeIndex idx(knowledgeIndexDbPath());
    AiVersionedKnowledgeEntry entry;
    entry.entryId = QStringLiteral("project_%1_main").arg(projectId);
    entry.projectId = QString::number(projectId);
    entry.title = QStringLiteral("База знаний проекта #%1").arg(projectId);
    entry.marks = QStringLiteral("PROJECT.md");
    entry.content = contentMd;
    entry.confirmed = true;
    entry.updatedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
    idx.upsertEntry(entry);
    return true;
}

bool AiSessionStore::rollbackProjectKnowledge(int projectId,
                                              const QString &entryId,
                                              int targetVersion,
                                              QString *errOut)
{
    if (projectId <= 0 || entryId.trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан ID проекта или записи базы знаний.");
        return false;
    }
    AiProjectKnowledgeIndex idx(knowledgeIndexDbPath());
    const QString pidStr = QString::number(projectId);
    if (!idx.revertKnowledgeVersion(pidStr, entryId, targetVersion, errOut)) {
        return false;
    }
    const QList<AiVersionedKnowledgeEntry> hist = idx.historyForEntry(pidStr, entryId);
    for (const AiVersionedKnowledgeEntry &e : hist) {
        if (e.version == targetVersion) {
            QMutexLocker lk(&gSessionCacheMutex);
            gKbCache.remove(projectId);
            if (entryId == QStringLiteral("project_%1_main").arg(projectId)) {
                AiFileBoundaryPolicy::writeFileAtomic(localKnowledgeFilePath(projectId), e.content.toUtf8());
            }
            break;
        }
    }
    return true;
}

QList<AiKnowledgeHistoryItem> AiSessionStore::listProjectKnowledgeHistory(int projectId)
{
    if (projectId <= 0) return {};
    return AiHostRegistry::host()->listRemoteKnowledgeHistory(projectId);
}
