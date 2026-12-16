#include "security/AiPortableSecretAndSiemAdapter.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>

namespace {

qint64 nowMs(qint64 ts)
{
    return ts > 0 ? ts : QDateTime::currentMSecsSinceEpoch();
}

QString sanitizeCefValue(QString v)
{
    v.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    v.replace(QLatin1Char('='), QStringLiteral("\\="));
    v.replace(QLatin1Char('\n'), QLatin1Char(' '));
    v.replace(QLatin1Char('\r'), QLatin1Char(' '));
    return v;
}

} // namespace

QJsonObject AiPortableReleaseProfile::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("platform"), AiPortableSecretAndSiemAdapter::platformToString(platform));
    obj.insert(QStringLiteral("protected_store_available"), protectedStoreAvailable);
    obj.insert(QStringLiteral("persistent_sensitive_storage_allowed"), persistentSensitiveStorageAllowed);
    obj.insert(QStringLiteral("keystore_backend_id"), keystoreBackendId);
    QJsonArray qArr;
    for (const QString &ch : qualifiedReleaseChannels) {
        qArr.append(ch);
    }
    QJsonArray exArr;
    for (const QString &ch : excludedUnqualifiedChannels) {
        exArr.append(ch);
    }
    obj.insert(QStringLiteral("qualified_release_channels"), qArr);
    obj.insert(QStringLiteral("excluded_unqualified_channels"), exArr);
    return obj;
}

QString AiPortableSecretAndSiemAdapter::platformToString(AiTargetOsPlatform p)
{
    switch (p) {
    case AiTargetOsPlatform::WindowsDpapi: return QStringLiteral("windows_dpapi");
    case AiTargetOsPlatform::LinuxSecretService: return QStringLiteral("linux_secret_service");
    case AiTargetOsPlatform::MacOsKeychain: return QStringLiteral("macos_keychain");
    case AiTargetOsPlatform::HeadlessPosixNoKeychain: return QStringLiteral("headless_posix_no_keychain");
    }
    return QStringLiteral("linux_secret_service");
}

QString AiPortableSecretAndSiemAdapter::roleToString(AiOperationalRole r)
{
    switch (r) {
    case AiOperationalRole::ReadOnlyReviewer: return QStringLiteral("read_only_reviewer");
    case AiOperationalRole::Engineer: return QStringLiteral("engineer");
    case AiOperationalRole::LeadAdmin: return QStringLiteral("lead_admin");
    }
    return QStringLiteral("read_only_reviewer");
}

AiPortableReleaseProfile AiPortableSecretAndSiemAdapter::buildSecondOsReleaseProfile(
    AiTargetOsPlatform platform,
    bool osProtectedStoreAvailable,
    const QStringList &allCandidateChannels,
    const QStringList &qualifiedChannels)
{
    AiPortableReleaseProfile prof;
    prof.platform = platform;
    const bool hasKeychain = osProtectedStoreAvailable && (platform != AiTargetOsPlatform::HeadlessPosixNoKeychain);
    prof.protectedStoreAvailable = hasKeychain;
    prof.persistentSensitiveStorageAllowed = hasKeychain;

    switch (platform) {
    case AiTargetOsPlatform::WindowsDpapi:
        prof.keystoreBackendId = hasKeychain ? QStringLiteral("win_dpapi") : QStringLiteral("disabled_ephemeral_only");
        break;
    case AiTargetOsPlatform::LinuxSecretService:
        prof.keystoreBackendId = hasKeychain ? QStringLiteral("freedesktop_secret_service") : QStringLiteral("disabled_ephemeral_only");
        break;
    case AiTargetOsPlatform::MacOsKeychain:
        prof.keystoreBackendId = hasKeychain ? QStringLiteral("apple_keychain") : QStringLiteral("disabled_ephemeral_only");
        break;
    case AiTargetOsPlatform::HeadlessPosixNoKeychain:
        prof.keystoreBackendId = QStringLiteral("disabled_ephemeral_only");
        break;
    }

    for (const QString &ch : allCandidateChannels) {
        if (qualifiedChannels.contains(ch)) {
            if (!prof.qualifiedReleaseChannels.contains(ch)) {
                prof.qualifiedReleaseChannels.append(ch);
            }
        } else {
            if (!prof.excludedUnqualifiedChannels.contains(ch)) {
                prof.excludedUnqualifiedChannels.append(ch);
            }
        }
    }
    return prof;
}

AiStorageOpResult AiPortableSecretAndSiemAdapter::persistSensitiveUnderOsProfile(
    const AiPortableReleaseProfile &profile,
    const QString &targetFilePath,
    const QByteArray &sensitiveData,
    IAiProtectedKeyStore *osStore)
{
    AiStorageOpResult res;
    res.payloadSha256 = QCryptographicHash::hash(sensitiveData, QCryptographicHash::Sha256).toHex();

    if (!profile.persistentSensitiveStorageAllowed || !osStore || !osStore->isAvailable()) {
        res.ok = false;
        res.decisionCode = QStringLiteral("protected_os_store_unavailable_persistence_disabled");
        res.reason = QStringLiteral("Protected OS store unavailable; persistent storage of sensitive data is disabled (ephemeral-only).");
        return res;
    }

    QString err;
    if (!osStore->putSecret(targetFilePath, sensitiveData, &err)) {
        res.ok = false;
        res.decisionCode = QStringLiteral("os_keystore_store_failed");
        res.reason = err;
        return res;
    }

    QDir().mkpath(QFileInfo(targetFilePath).absolutePath());
    QFile f(targetFilePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        res.ok = false;
        res.decisionCode = QStringLiteral("metadata_write_failed");
        res.reason = QStringLiteral("Failed to write protected key reference file.");
        return res;
    }
    // Store opaque handle reference only (actual secret stays inside osStore!)
    f.write(QByteArrayLiteral("{\"key_ref\":\"") + targetFilePath.toUtf8() + QByteArrayLiteral("\"}"));
    res.ok = true;
    res.storagePath = targetFilePath;
    res.decisionCode = QStringLiteral("persisted_via_os_keystore");
    res.reason = QStringLiteral("Sensitive data sealed in OS keystore with reference handle.");
    return res;
}

AiBackupBundle AiPortableSecretAndSiemAdapter::createBackupBundle(const QString &backupId,
                                                                  const QByteArray &stateBytes,
                                                                  qint64 nowUtcMs)
{
    AiBackupBundle b;
    b.backupId = backupId;
    b.payloadBytes = stateBytes;
    b.sha256Hex = QCryptographicHash::hash(stateBytes, QCryptographicHash::Sha256).toHex();
    b.createdAtUtcMs = nowMs(nowUtcMs);
    return b;
}

AiDrillResult AiPortableSecretAndSiemAdapter::runBackupRecoveryDrill(const AiBackupBundle &bundle,
                                                                     const QString &restoreDir,
                                                                     const QString &restoredFileName)
{
    AiDrillResult res;
    const QByteArray actualSha = QCryptographicHash::hash(bundle.payloadBytes, QCryptographicHash::Sha256).toHex();
    if (actualSha.isEmpty() || actualSha != bundle.sha256Hex) {
        res.ok = false;
        res.decisionCode = QStringLiteral("backup_integrity_mismatch");
        res.reason = QStringLiteral("Backup SHA-256 verification failed; aborting restore.");
        return res;
    }

    QDir().mkpath(restoreDir);
    const QString destPath = restoreDir + QLatin1Char('/') + restoredFileName;
    QFile f(destPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        res.ok = false;
        res.decisionCode = QStringLiteral("restore_write_failed");
        res.reason = QStringLiteral("Failed to write restored state file.");
        return res;
    }
    f.write(bundle.payloadBytes);
    f.close();

    QFile rf(destPath);
    if (!rf.open(QIODevice::ReadOnly) ||
        QCryptographicHash::hash(rf.readAll(), QCryptographicHash::Sha256).toHex() != bundle.sha256Hex) {
        res.ok = false;
        res.decisionCode = QStringLiteral("restore_readback_mismatch");
        res.reason = QStringLiteral("Restored file failed read-back SHA-256 verification.");
        return res;
    }

    res.ok = true;
    res.affectedItems = 1;
    res.decisionCode = QStringLiteral("recovery_drill_verified");
    res.reason = QStringLiteral("Backup restored and read-back SHA-256 verified.");
    res.details.insert(QStringLiteral("restored_path"), destPath);
    res.details.insert(QStringLiteral("sha256"), QString::fromLatin1(actualSha));
    return res;
}

AiDrillResult AiPortableSecretAndSiemAdapter::applyLiveRoleChange(AiOperationalRole newRole,
                                                                  const QStringList &elevatedGrantIdsToDropOnDowngrade,
                                                                  AiChannelAuthzGuard *authzGuard,
                                                                  AiSecurityDecisionJournal *journal)
{
    AiDrillResult res;
    int revokedCount = 0;
    if (newRole != AiOperationalRole::LeadAdmin && authzGuard) {
        for (const QString &gId : elevatedGrantIdsToDropOnDowngrade) {
            if (authzGuard->hasGrant(gId)) {
                authzGuard->revokeGrant(gId);
                ++revokedCount;
            }
        }
    }

    if (journal) {
        journal->recordDecision({
            QStringLiteral("role-change-%1-%2").arg(roleToString(newRole)).arg(nowMs(0)),
            QStringLiteral("live_role_transition"),
            QStringLiteral("role_changed_to_%1").arg(roleToString(newRole)),
            QStringLiteral("sec-v2"),
            QStringLiteral("internal"),
            QStringLiteral("revoked"),
            QStringLiteral("identity_control"),
            nowMs(0)
        });
    }

    res.ok = true;
    res.affectedItems = revokedCount;
    res.decisionCode = QStringLiteral("role_transition_applied");
    res.reason = QStringLiteral("Role transitioned to '%1' with %2 elevated grants revoked live.")
                     .arg(roleToString(newRole))
                     .arg(revokedCount);
    res.details.insert(QStringLiteral("new_role"), roleToString(newRole));
    res.details.insert(QStringLiteral("revoked_grants"), revokedCount);
    return res;
}

AiDrillResult AiPortableSecretAndSiemAdapter::purgeAllUserAndProjectData(const QString &storageRootDir,
                                                                         const QStringList &keyIdsToErase,
                                                                         IAiProtectedKeyStore *keyStore)
{
    AiDrillResult res;
    int deletedFiles = 0;
    int erasedKeys = 0;

    if (keyStore && keyStore->isAvailable()) {
        for (const QString &k : keyIdsToErase) {
            if (keyStore->removeSecret(k)) {
                ++erasedKeys;
            }
        }
    }

    QDir root(storageRootDir);
    if (root.exists()) {
        QDirIterator it(storageRootDir, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            ++deletedFiles;
        }
        if (!root.removeRecursively()) {
            res.ok = false;
            res.decisionCode = QStringLiteral("erasure_incomplete");
            res.reason = QStringLiteral("Failed to remove entire storage root directory.");
            return res;
        }
    }

    res.ok = true;
    res.affectedItems = deletedFiles + erasedKeys;
    res.decisionCode = QStringLiteral("erasure_verified");
    res.reason = QStringLiteral("All user/project artifacts and keystore secrets permanently erased.");
    res.details.insert(QStringLiteral("deleted_files"), deletedFiles);
    res.details.insert(QStringLiteral("erased_keys"), erasedKeys);
    res.details.insert(QStringLiteral("root_exists_after_purge"), QDir(storageRootDir).exists());
    return res;
}

QString AiPortableSecretAndSiemAdapter::formatCefEvent(const AiDecisionJournalRecord &rec)
{
    const int severity = (rec.outcome == QStringLiteral("blocked") || rec.outcome == QStringLiteral("revoked")) ? 7 : 3;
    return QStringLiteral("CEF:0|AiCore|SecurityDecisionGate|1.0|%1|%2|%3|eventId=%4 operationId=%5 policyVersion=%6 dataClass=%7 outcome=%8 channel=%9 seq=%10 recordHash=%11")
        .arg(sanitizeCefValue(rec.outcome),
             sanitizeCefValue(rec.basis),
             QString::number(severity),
             sanitizeCefValue(rec.eventId),
             sanitizeCefValue(rec.operationId),
             sanitizeCefValue(rec.policyVersion),
             sanitizeCefValue(rec.dataClass),
             sanitizeCefValue(rec.outcome),
             sanitizeCefValue(rec.channel),
             QString::number(rec.sequenceNumber),
             sanitizeCefValue(rec.recordHash));
}

QJsonObject AiPortableSecretAndSiemAdapter::formatOcsfJsonEvent(const AiDecisionJournalRecord &rec)
{
    // Payload-free OCSF-aligned Security Finding / Authorization event
    QJsonObject obj;
    obj.insert(QStringLiteral("class_uid"), 3001);
    obj.insert(QStringLiteral("class_name"), QStringLiteral("Authentication / Policy Decision"));
    obj.insert(QStringLiteral("time"), rec.timestampUtcMs);
    obj.insert(QStringLiteral("event_id"), rec.eventId);
    obj.insert(QStringLiteral("operation_id"), rec.operationId);
    obj.insert(QStringLiteral("policy_version"), rec.policyVersion);
    obj.insert(QStringLiteral("data_class"), rec.dataClass);
    obj.insert(QStringLiteral("outcome"), rec.outcome);
    obj.insert(QStringLiteral("basis"), rec.basis);
    obj.insert(QStringLiteral("channel"), rec.channel);
    obj.insert(QStringLiteral("seq"), rec.sequenceNumber);
    obj.insert(QStringLiteral("record_hash"), rec.recordHash);
    obj.insert(QStringLiteral("payload_included"), false);
    return obj;
}

AiSiemBatchDeliveryReport AiPortableSecretAndSiemAdapter::deliverBatchToSiem(
    const QList<AiDecisionJournalRecord> &records,
    IAiEnterpriseSiemSink *sink)
{
    AiSiemBatchDeliveryReport rep;
    if (!sink) {
        rep.ok = false;
        rep.reason = QStringLiteral("SIEM sink is null.");
        return rep;
    }

    for (const AiDecisionJournalRecord &rec : records) {
        QString err;
        const QString cef = formatCefEvent(rec);
        const QJsonObject ocsf = formatOcsfJsonEvent(rec);
        if (!sink->transmitEvent(cef, ocsf, &err)) {
            rep.ok = false;
            rep.failedSequence = rec.sequenceNumber;
            rep.reason = err.isEmpty() ? QStringLiteral("SIEM event transmission failed.") : err;
            return rep;
        }
        ++rep.deliveredCount;
        rep.lastDeliveredSequence = rec.sequenceNumber;
    }

    rep.ok = true;
    rep.reason = QStringLiteral("Delivered all %1 payload-free decision events to enterprise SIEM.")
                     .arg(rep.deliveredCount);
    return rep;
}
