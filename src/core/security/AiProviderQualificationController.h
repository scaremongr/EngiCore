#ifndef AIPROVIDERQUALIFICATIONCONTROLLER_H
#define AIPROVIDERQUALIFICATIONCONTROLLER_H

#include "AiCore_global.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

enum class AiQualificationStage {
    Disabled = 0,
    LocalVerified,
    AnonymizedDatasetTested,
    AdminApproved,
    Revoked
};

struct AICORE_EXPORT AiAdminHostingAttestation {
    QString adminId;
    bool hostingJurisdictionConfirmed = false;
    bool zeroTrainingRetentionConfirmed = false;
    qint64 attestedAtUtcMs = 0;
    qint64 expiresAtUtcMs = 0;
    QString ticketRef;

    bool isValidAt(qint64 nowUtcMs) const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiChannelRiskEntry {
    QString channelId; // e.g. "ext_chat_primary", "web_tools", "bridge_ipc", "local_offline_core"
    bool enabled = false;
    QString ownerRole;
    QString killSwitchCommand;
    QStringList residualRisks;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiProviderQualificationProfile {
    QString providerId;
    AiQualificationStage stage = AiQualificationStage::Disabled;
    bool anonymizedDatasetPassed = false;
    QByteArray anonymizedDatasetSha256;
    AiAdminHostingAttestation attestation;
    int generationEpoch = 1;
    QString revokationReason;
    QList<AiChannelRiskEntry> channels;
};

struct AICORE_EXPORT AiActiveProviderSession {
    QString sessionId;
    QString providerId;
    int boundEpoch = 0;
};

struct AICORE_EXPORT AiProviderRequestGateDecision {
    bool allowed = false;
    QString decisionCode;
    QString reason;
    AiQualificationStage stage = AiQualificationStage::Disabled;
};

/// SEC10 external provider qualification lifecycle controller:
///   - Verifies anonymized synthetic dataset pass + admin hosting/retention attestation.
///   - Keeps unqualified profiles disabled by default.
///   - Produces reproducible channel/risk/owner/kill-switch matrix with separate external audit status.
///   - Enforces instant mid-session revocation blocking the very next request of active sessions.
class AICORE_EXPORT AiProviderQualificationController
{
public:
    void registerProfile(const QString &providerId, const QList<AiChannelRiskEntry> &channels);

    bool recordAnonymizedDatasetCheck(const QString &providerId,
                                     bool passed,
                                     const QByteArray &datasetSha256);

    bool recordAdminAttestation(const QString &providerId,
                                const AiAdminHostingAttestation &attestation,
                                qint64 nowUtcMs = 0);

    bool revokeProfile(const QString &providerId,
                       const QString &reason,
                       qint64 nowUtcMs = 0);

    bool isProfileEnabled(const QString &providerId, qint64 nowUtcMs = 0) const;

    AiActiveProviderSession openSession(const QString &providerId,
                                        const QString &sessionId,
                                        qint64 nowUtcMs = 0) const;

    AiProviderRequestGateDecision evaluateNextSessionRequest(const AiActiveProviderSession &session,
                                                             const QString &channelId,
                                                             qint64 nowUtcMs = 0) const;

    QJsonObject buildChannelAndRestrictionMatrixJson(const QString &providerId, qint64 nowUtcMs = 0) const;

    static QString stageToString(AiQualificationStage s);

private:
    QHash<QString, AiProviderQualificationProfile> mProfiles;
};

#endif // AIPROVIDERQUALIFICATIONCONTROLLER_H
