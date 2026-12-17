#ifndef AISTANDARDSPACKMANAGER_H
#define AISTANDARDSPACKMANAGER_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

enum class AiStandardsPackErrorCode
{
    None = 0,
    InvalidRootOrLayout,
    ManifestNotFound,
    InvalidManifestJson,
    SchemaVersionUnsupported,
    InvalidPackIdentity,
    ExecutableParameterForbidden,
    InvalidAssetPath,
    MissingAsset,
    AssetChecksumMismatch,
    MissingDependency,
    DependencyConflict,
    FingerprintMismatch,
    PendingUpdateRequiresRestart
};

struct AICORE_EXPORT AiStandardsPackAsset
{
    QString id;
    QString relativePath;
    QString absolutePath;
    QString kind;
    QString declaredSha256;
    QString computedSha256;
    qint64 sizeBytes = 0;
};

struct AICORE_EXPORT AiStandardsPackDependency
{
    QString packId;
    QString versionConstraint;
};

struct AICORE_EXPORT AiStandardsPackDescriptor
{
    int schemaVersion = 0;
    QString packId;
    QString version;
    QString name;
    QString region;
    QString manifestPath;
    QString packRootDir;
    QString fingerprintSha256;
    QVector<AiStandardsPackDependency> dependencies;
    QVector<AiStandardsPackAsset> assets;
    QJsonArray localSources;
    QJsonObject rawManifest;
};

struct AICORE_EXPORT AiStandardsPackValidationResult
{
    bool ok = false;
    AiStandardsPackErrorCode errorCode = AiStandardsPackErrorCode::None;
    QString errorCodeString;
    QString errorMessage;
    QString offendingField;
    AiStandardsPackDescriptor descriptor;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiStandardsPackSelection
{
    QString packId;
    QString version;
};

class AICORE_EXPORT AiStandardsPackSnapshot
{
public:
    bool isValid() const { return m_valid; }
    int generation() const { return m_generation; }
    QString snapshotId() const { return m_snapshotId; }
    QString fingerprintSha256() const { return m_fingerprintSha256; }
    QString createdAtUtc() const { return m_createdAtUtc; }
    QVector<AiStandardsPackDescriptor> packs() const { return m_packs; }
    bool containsPack(const QString& packId) const;
    AiStandardsPackDescriptor pack(const QString& packId) const;
    QByteArray readPinnedAsset(const QString& packId, const QString& assetIdOrRelPath, QString* errorMessage = nullptr) const;
    QJsonObject toJson() const;

private:
    friend class AiStandardsPackManager;
    bool m_valid = false;
    int m_generation = 0;
    QString m_snapshotId;
    QString m_fingerprintSha256;
    QString m_createdAtUtc;
    QVector<AiStandardsPackDescriptor> m_packs;
    QMap<QString, QByteArray> m_pinnedAssetCache;
};

struct AICORE_EXPORT AiStandardsSnapshotLoadResult
{
    bool ok = false;
    AiStandardsPackErrorCode errorCode = AiStandardsPackErrorCode::None;
    QString errorCodeString;
    QString errorMessage;
    AiStandardsPackSnapshot snapshot;
};

struct AICORE_EXPORT AiStandardsUpdateStageResult
{
    bool ok = false;
    bool stagedForNextLaunch = false;
    AiStandardsPackErrorCode errorCode = AiStandardsPackErrorCode::None;
    QString errorCodeString;
    QString errorMessage;
    QString pendingSnapshotFingerprint;
    QVector<AiStandardsPackDescriptor> resolvedPacks;
};

class AICORE_EXPORT AiStandardsPackManager
{
public:
    static constexpr int kCurrentManifestSchemaVersion = 1;

    explicit AiStandardsPackManager(const QString& repositoryRoot);

    QString repositoryRoot() const { return m_repositoryRoot; }
    QString packsRoot() const;
    QString activeSnapshotPath() const;
    QString pendingUpdatePath() const;

    static QString errorCodeToString(AiStandardsPackErrorCode code);
    static bool isValidSemver(const QString& version);
    static int compareSemver(const QString& lhs, const QString& rhs);
    static bool matchesVersionConstraint(const QString& version, const QString& constraint, bool* validConstraint = nullptr);

    static AiStandardsPackValidationResult validatePackDirectory(const QString& packDir);

    QVector<AiStandardsPackDescriptor> listCatalogPacks(QStringList* errors = nullptr) const;

    AiStandardsUpdateStageResult resolvePackSet(const QVector<AiStandardsPackSelection>& roots) const;

    AiStandardsUpdateStageResult activateInitialSnapshot(const QVector<AiStandardsPackSelection>& roots) const;

    AiStandardsUpdateStageResult stageUpdateBetweenLaunches(const QVector<AiStandardsPackSelection>& roots) const;

    bool hasPendingUpdate() const;

    AiStandardsSnapshotLoadResult applyPendingUpdateAtStartup() const;

    AiStandardsSnapshotLoadResult openRuntimeSnapshot() const;

private:
    QString m_repositoryRoot;

    AiStandardsSnapshotLoadResult buildSnapshotFromJson(const QJsonObject& obj) const;
    static QString computePackFingerprint(const QJsonObject& normalizedManifest, const QVector<AiStandardsPackAsset>& assets);
    static QString computeSnapshotFingerprint(int generation, const QVector<AiStandardsPackDescriptor>& packs);
    static bool writeJsonAtomic(const QString& filePath, const QJsonObject& obj, QString* errorMessage);
    static QJsonObject snapshotPayloadJson(int generation,
                                           const QString& snapshotId,
                                           const QString& createdAtUtc,
                                           const QString& snapshotFingerprint,
                                           const QVector<AiStandardsPackDescriptor>& packs);
};

#endif // AISTANDARDSPACKMANAGER_H
