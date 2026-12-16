#ifndef AICLASSIFIEDSTORAGEMANAGER_H
#define AICLASSIFIEDSTORAGEMANAGER_H

#include "AiCore_global.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

enum class AiStorageArtifactClass {
    History = 0,
    Attachment,
    Image,
    TempCopy,
    SecretKey
};

enum class AiDataSensitivityClass {
    Public = 0,
    Internal,
    Confidential,
    Restricted
};

class AICORE_EXPORT IAiProtectedKeyStore
{
public:
    virtual ~IAiProtectedKeyStore() = default;
    virtual bool isAvailable() const = 0;
    virtual QString backendName() const = 0;
    virtual bool putSecret(const QString &keyId, const QByteArray &plain, QString *errOut = nullptr) = 0;
    virtual bool getSecret(const QString &keyId, QByteArray &plainOut, QString *errOut = nullptr) const = 0;
    virtual bool removeSecret(const QString &keyId) = 0;
    virtual bool containsSecret(const QString &keyId) const = 0;
};

/// Protected key store backed by Windows DPAPI (when enabled) or process-memory store,
/// with an explicit availability toggle to test fail-closed behavior when OS keystore is down.
class AICORE_EXPORT AiDpapiOrMockKeyStore : public IAiProtectedKeyStore
{
public:
    explicit AiDpapiOrMockKeyStore(bool simulatedAvailable = true, bool useOsDpapiOnWindows = false);

    void setSimulatedAvailable(bool available) { mAvailable = available; }
    bool isAvailable() const override { return mAvailable; }
    QString backendName() const override;

    bool putSecret(const QString &keyId, const QByteArray &plain, QString *errOut = nullptr) override;
    bool getSecret(const QString &keyId, QByteArray &plainOut, QString *errOut = nullptr) const override;
    bool removeSecret(const QString &keyId) override;
    bool containsSecret(const QString &keyId) const override;

private:
    bool mAvailable = true;
    bool mUseOsDpapi = false;
    QHash<QString, QByteArray> mBlobs;
};

struct AICORE_EXPORT AiClassifiedSessionMetadata {
    QString sessionId;
    QString projectId;
    AiDataSensitivityClass sensitivity = AiDataSensitivityClass::Confidential;
    qint64 createdAtUtcMs = 0;
    qint64 retentionTtlMs = 7LL * 24LL * 3600LL * 1000LL;
    bool allowPlainFallback = false;

    QJsonObject toJson() const;
    static AiClassifiedSessionMetadata fromJson(const QJsonObject &obj);
};

struct AICORE_EXPORT AiStorageOpResult {
    bool ok = false;
    QString decisionCode;
    QString reason;
    QString storagePath;
    QByteArray payloadSha256;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiMigrationReport {
    bool completed = false;
    bool resumedFromCheckpoint = false;
    QString decisionCode;
    int migratedCount = 0;
    int skippedAlreadyMigratedCount = 0;
    int remainingCount = 0;
    int preservedDraftCount = 0;
    int readVerifiedCount = 0;
    QStringList failedItems;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiPurgeReport {
    int removedArtifacts = 0;
    int removedSessions = 0;
    int keptArtifacts = 0;
    int keptDrafts = 0;
};

/// SEC04 classified local storage manager separating History, Attachment, Image, TempCopy,
/// and SecretKey artifacts, enforcing session sensitivity across restarts, failing closed when
/// protected keystore is unavailable, running resumable read-verified migrations preserving
/// unfinished drafts, and expiring aged artifacts by TTL.
class AICORE_EXPORT AiClassifiedStorageManager
{
public:
    AiClassifiedStorageManager(const QString &rootDir, IAiProtectedKeyStore *keyStore);

    QString rootDir() const { return mRootDir; }

    bool createOrUpdateSession(const AiClassifiedSessionMetadata &meta, QString *errOut = nullptr);
    bool loadSessionMetadata(const QString &sessionId, AiClassifiedSessionMetadata &metaOut) const;

    AiStorageOpResult storeArtifact(const QString &sessionId,
                                    AiStorageArtifactClass artifactClass,
                                    const QString &artifactId,
                                    const QByteArray &payload,
                                    qint64 nowUtcMs = 0);

    AiStorageOpResult readArtifact(const QString &sessionId,
                                   AiStorageArtifactClass artifactClass,
                                   const QString &artifactId,
                                   QByteArray &payloadOut,
                                   qint64 nowUtcMs = 0) const;

    AiMigrationReport runResumableMigration(const QString &legacyDir,
                                            AiDataSensitivityClass defaultSensitivity = AiDataSensitivityClass::Confidential,
                                            int failAfterItems = -1,
                                            qint64 nowUtcMs = 0);

    AiPurgeReport purgeExpired(qint64 nowUtcMs);

    QString artifactPath(const QString &sessionId,
                         AiStorageArtifactClass artifactClass,
                         const QString &artifactId) const;

    static QString artifactClassToString(AiStorageArtifactClass c);
    static QString sensitivityToString(AiDataSensitivityClass s);
    static AiDataSensitivityClass sensitivityFromString(const QString &s);

private:
    bool requiresProtectedEncryption(AiStorageArtifactClass cls, AiDataSensitivityClass sens) const;
    QString keyIdForSession(const QString &sessionId) const;
    QString keyIdForSecretArtifact(const QString &sessionId, const QString &artifactId) const;
    bool ensureSessionKey(const QString &sessionId, QByteArray &keyOut, QString *errOut) const;
    QByteArray encryptAndMac(const QByteArray &key, const QByteArray &plain) const;
    bool verifyAndDecrypt(const QByteArray &key, const QByteArray &cipherBlob, QByteArray &plainOut) const;

    QString mRootDir;
    IAiProtectedKeyStore *mKeyStore = nullptr;
};

#endif // AICLASSIFIEDSTORAGEMANAGER_H
