#include "security/AiProviderQualificationController.h"

#include <QDateTime>
#include <algorithm>

namespace {

qint64 nowMs(qint64 ts)
{
    return ts > 0 ? ts : QDateTime::currentMSecsSinceEpoch();
}

} // namespace

bool AiAdminHostingAttestation::isValidAt(qint64 nowUtcMs) const
{
    const qint64 ts = nowMs(nowUtcMs);
    return !adminId.trimmed().isEmpty()
           && hostingJurisdictionConfirmed
           && zeroTrainingRetentionConfirmed
           && !ticketRef.trimmed().isEmpty()
           && (expiresAtUtcMs <= 0 || ts <= expiresAtUtcMs);
}

QJsonObject AiAdminHostingAttestation::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("admin_id"), adminId);
    obj.insert(QStringLiteral("hosting_jurisdiction_confirmed"), hostingJurisdictionConfirmed);
    obj.insert(QStringLiteral("zero_training_retention_confirmed"), zeroTrainingRetentionConfirmed);
    obj.insert(QStringLiteral("attested_at_utc_ms"), attestedAtUtcMs);
    obj.insert(QStringLiteral("expires_at_utc_ms"), expiresAtUtcMs);
    obj.insert(QStringLiteral("ticket_ref"), ticketRef);
    return obj;
}

QJsonObject AiChannelRiskEntry::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("channel_id"), channelId);
    obj.insert(QStringLiteral("enabled"), enabled);
    obj.insert(QStringLiteral("owner_role"), ownerRole);
    obj.insert(QStringLiteral("kill_switch"), killSwitchCommand);
    QJsonArray risks;
    for (const QString &r : residualRisks) {
        risks.append(r);
    }
    obj.insert(QStringLiteral("residual_risks"), risks);
    return obj;
}

QString AiProviderQualificationController::stageToString(AiQualificationStage s)
{
    switch (s) {
    case AiQualificationStage::Disabled: return QStringLiteral("disabled");
    case AiQualificationStage::LocalVerified: return QStringLiteral("local_verified");
    case AiQualificationStage::AnonymizedDatasetTested: return QStringLiteral("anonymized_dataset_tested");
    case AiQualificationStage::AdminApproved: return QStringLiteral("admin_approved");
    case AiQualificationStage::Revoked: return QStringLiteral("revoked");
    }
    return QStringLiteral("disabled");
}

void AiProviderQualificationController::registerProfile(const QString &providerId,
                                                      const QList<AiChannelRiskEntry> &channels)
{
    AiProviderQualificationProfile prof;
    prof.providerId = providerId;
    prof.stage = AiQualificationStage::LocalVerified;
    prof.channels = channels;
    // Ensure new profiles always start with external channels disabled until qualified
    for (AiChannelRiskEntry &ch : prof.channels) {
        ch.enabled = false;
    }
    mProfiles.insert(providerId, prof);
}

bool AiProviderQualificationController::recordAnonymizedDatasetCheck(const QString &providerId,
                                                                   bool passed,
                                                                   const QByteArray &datasetSha256)
{
    auto it = mProfiles.find(providerId);
    if (it == mProfiles.end() || it.value().stage == AiQualificationStage::Revoked) {
        return false;
    }
    it.value().anonymizedDatasetPassed = passed;
    it.value().anonymizedDatasetSha256 = datasetSha256;
    if (passed && it.value().stage == AiQualificationStage::LocalVerified) {
        it.value().stage = AiQualificationStage::AnonymizedDatasetTested;
    }
    return passed;
}

bool AiProviderQualificationController::recordAdminAttestation(const QString &providerId,
                                                               const AiAdminHostingAttestation &attestation,
                                                               qint64 nowUtcMs)
{
    auto it = mProfiles.find(providerId);
    if (it == mProfiles.end() || it.value().stage == AiQualificationStage::Revoked) {
        return false;
    }
    if (!it.value().anonymizedDatasetPassed || !attestation.isValidAt(nowUtcMs)) {
        return false;
    }
    it.value().attestation = attestation;
    it.value().stage = AiQualificationStage::AdminApproved;
    for (AiChannelRiskEntry &ch : it.value().channels) {
        ch.enabled = true;
    }
    return true;
}

bool AiProviderQualificationController::revokeProfile(const QString &providerId,
                                                      const QString &reason,
                                                      qint64 nowUtcMs)
{
    Q_UNUSED(nowUtcMs);
    auto it = mProfiles.find(providerId);
    if (it == mProfiles.end()) {
        return false;
    }
    it.value().stage = AiQualificationStage::Revoked;
    it.value().revokationReason = reason;
    ++it.value().generationEpoch;
    for (AiChannelRiskEntry &ch : it.value().channels) {
        ch.enabled = false;
    }
    return true;
}

bool AiProviderQualificationController::isProfileEnabled(const QString &providerId, qint64 nowUtcMs) const
{
    const auto it = mProfiles.constFind(providerId);
    if (it == mProfiles.constEnd()) {
        return false;
    }
    const AiProviderQualificationProfile &p = it.value();
    return p.stage == AiQualificationStage::AdminApproved
           && p.anonymizedDatasetPassed
           && p.attestation.isValidAt(nowUtcMs);
}

AiActiveProviderSession AiProviderQualificationController::openSession(const QString &providerId,
                                                                       const QString &sessionId,
                                                                       qint64 nowUtcMs) const
{
    AiActiveProviderSession s;
    s.sessionId = sessionId;
    s.providerId = providerId;
    if (isProfileEnabled(providerId, nowUtcMs)) {
        s.boundEpoch = mProfiles.value(providerId).generationEpoch;
    }
    return s;
}

AiProviderRequestGateDecision AiProviderQualificationController::evaluateNextSessionRequest(
    const AiActiveProviderSession &session,
    const QString &channelId,
    qint64 nowUtcMs) const
{
    AiProviderRequestGateDecision dec;
    const auto it = mProfiles.constFind(session.providerId);
    if (it == mProfiles.constEnd()) {
        dec.decisionCode = QStringLiteral("unknown_provider_profile");
        dec.reason = QStringLiteral("Provider profile is not registered.");
        return dec;
    }
    const AiProviderQualificationProfile &p = it.value();
    dec.stage = p.stage;

    if (p.stage == AiQualificationStage::Revoked || session.boundEpoch != p.generationEpoch || session.boundEpoch <= 0) {
        dec.allowed = false;
        dec.decisionCode = (p.stage == AiQualificationStage::Revoked)
            ? QStringLiteral("provider_revoked_mid_session")
            : QStringLiteral("profile_not_qualified");
        dec.reason = (p.stage == AiQualificationStage::Revoked)
            ? QStringLiteral("Provider profile was revoked; active session terminated immediately before next request.")
            : QStringLiteral("Provider profile lacks qualification approval and remains disabled.");
        return dec;
    }

    if (!p.anonymizedDatasetPassed) {
        dec.decisionCode = QStringLiteral("anonymized_eval_required");
        dec.reason = QStringLiteral("Anonymized synthetic dataset verification has not passed.");
        return dec;
    }

    if (!p.attestation.isValidAt(nowUtcMs)) {
        dec.decisionCode = QStringLiteral("admin_attestation_required_or_expired");
        dec.reason = QStringLiteral("Valid administrator hosting/retention attestation is required.");
        return dec;
    }

    for (const AiChannelRiskEntry &ch : p.channels) {
        if (ch.channelId == channelId) {
            if (!ch.enabled) {
                dec.decisionCode = QStringLiteral("channel_disabled_in_matrix");
                dec.reason = QStringLiteral("Channel '%1' is disabled.").arg(channelId);
                return dec;
            }
            dec.allowed = true;
            dec.decisionCode = QStringLiteral("qualified_channel_allowed");
            dec.reason = QStringLiteral("Qualified provider and channel approved.");
            return dec;
        }
    }

    dec.decisionCode = QStringLiteral("unregistered_channel");
    dec.reason = QStringLiteral("Channel '%1' is not declared in qualification matrix.").arg(channelId);
    return dec;
}

QJsonObject AiProviderQualificationController::buildChannelAndRestrictionMatrixJson(
    const QString &providerId,
    qint64 nowUtcMs) const
{
    const auto it = mProfiles.constFind(providerId);
    QJsonObject root;
    root.insert(QStringLiteral("provider_id"), providerId);
    root.insert(QStringLiteral("external_review_status"), QStringLiteral("evaluated_separately"));

    if (it == mProfiles.constEnd()) {
        root.insert(QStringLiteral("stage"), QStringLiteral("disabled"));
        root.insert(QStringLiteral("enabled"), false);
        root.insert(QStringLiteral("channels"), QJsonArray{});
        return root;
    }

    const AiProviderQualificationProfile &p = it.value();
    root.insert(QStringLiteral("stage"), stageToString(p.stage));
    root.insert(QStringLiteral("enabled"), isProfileEnabled(providerId, nowUtcMs));
    root.insert(QStringLiteral("anonymized_dataset_passed"), p.anonymizedDatasetPassed);
    root.insert(QStringLiteral("anonymized_dataset_sha256"), QString::fromLatin1(p.anonymizedDatasetSha256));
    root.insert(QStringLiteral("generation_epoch"), p.generationEpoch);
    root.insert(QStringLiteral("admin_attestation"), p.attestation.toJson());
    if (!p.revokationReason.isEmpty()) {
        root.insert(QStringLiteral("revocation_reason"), p.revokationReason);
    }

    QList<AiChannelRiskEntry> sorted = p.channels;
    std::sort(sorted.begin(), sorted.end(), [](const AiChannelRiskEntry &a, const AiChannelRiskEntry &b) {
        return a.channelId < b.channelId;
    });
    QJsonArray arr;
    for (const AiChannelRiskEntry &ch : sorted) {
        arr.append(ch.toJson());
    }
    root.insert(QStringLiteral("channels"), arr);
    return root;
}
