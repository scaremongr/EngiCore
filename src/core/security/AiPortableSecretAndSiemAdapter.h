#ifndef AIPORTABLESECRETANDSIEMADAPTER_H
#define AIPORTABLESECRETANDSIEMADAPTER_H

#include "AiCore_global.h"
#include "security/AiChannelAuthzGuard.h"
#include "security/AiClassifiedStorageManager.h"
#include "security/AiSecurityDecisionJournal.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

enum class AiTargetOsPlatform {
    WindowsDpapi = 0,
    LinuxSecretService,
    MacOsKeychain,
    HeadlessPosixNoKeychain
};

enum class AiOperationalRole {
    ReadOnlyReviewer = 0,
    Engineer,
    LeadAdmin
};

struct AICORE_EXPORT AiPortableReleaseProfile {
    AiTargetOsPlatform platform = AiTargetOsPlatform::LinuxSecretService;
    bool protectedStoreAvailable = false;
    bool persistentSensitiveStorageAllowed = false;
    QStringList qualifiedReleaseChannels;
    QStringList excludedUnqualifiedChannels;
    QString keystoreBackendId;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiBackupBundle {
    QString backupId;
    QByteArray payloadBytes;
    QByteArray sha256Hex;
    qint64 createdAtUtcMs = 0;
};

struct AICORE_EXPORT AiDrillResult {
    bool ok = false;
    QString decisionCode;
    QString reason;
    int affectedItems = 0;
    QJsonObject details;
};

struct AICORE_EXPORT AiSiemBatchDeliveryReport {
    bool ok = false;
    int deliveredCount = 0;
    qint64 lastDeliveredSequence = -1;
    qint64 failedSequence = -1;
    QString reason;
};

class AICORE_EXPORT IAiEnterpriseSiemSink
{
public:
    virtual ~IAiEnterpriseSiemSink() = default;
    virtual bool transmitEvent(const QString &cefLine, const QJsonObject &ocsfJson, QString *errOut = nullptr) = 0;
};

/// SEC11 second-OS key/journal portability, recovery/role-change/erasure drills,
/// ephemeral fallback when protected OS store is missing, and enterprise SIEM exporter.
class AICORE_EXPORT AiPortableSecretAndSiemAdapter
{
public:
    static QString platformToString(AiTargetOsPlatform p);
    static QString roleToString(AiOperationalRole r);

    /// Builds a release profile for a second OS:
    ///   - Includes ONLY qualified channels.
    ///   - Disables persistent storage of sensitive data whenever protected store is unavailable.
    static AiPortableReleaseProfile buildSecondOsReleaseProfile(
        AiTargetOsPlatform platform,
        bool osProtectedStoreAvailable,
        const QStringList &allCandidateChannels,
        const QStringList &qualifiedChannels);

    /// Attempts to persist sensitive material under a target-OS profile (fails closed when
    /// persistentSensitiveStorageAllowed == false, creating zero files on disk).
    static AiStorageOpResult persistSensitiveUnderOsProfile(
        const AiPortableReleaseProfile &profile,
        const QString &targetFilePath,
        const QByteArray &sensitiveData,
        IAiProtectedKeyStore *osStore);

    static AiBackupBundle createBackupBundle(const QString &backupId,
                                             const QByteArray &stateBytes,
                                             qint64 nowUtcMs = 0);

    static AiDrillResult runBackupRecoveryDrill(const AiBackupBundle &bundle,
                                                const QString &restoreDir,
                                                const QString &restoredFileName);

    static AiDrillResult applyLiveRoleChange(AiOperationalRole newRole,
                                             const QStringList &elevatedGrantIdsToDropOnDowngrade,
                                             AiChannelAuthzGuard *authzGuard,
                                             AiSecurityDecisionJournal *journal = nullptr);

    static AiDrillResult purgeAllUserAndProjectData(const QString &storageRootDir,
                                                    const QStringList &keyIdsToErase,
                                                    IAiProtectedKeyStore *keyStore);

    static QString formatCefEvent(const AiDecisionJournalRecord &rec);
    static QJsonObject formatOcsfJsonEvent(const AiDecisionJournalRecord &rec);

    static AiSiemBatchDeliveryReport deliverBatchToSiem(const QList<AiDecisionJournalRecord> &records,
                                                        IAiEnterpriseSiemSink *sink);
};

#endif // AIPORTABLESECRETANDSIEMADAPTER_H
