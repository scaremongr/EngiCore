#include "security/AiClassifiedStorageManager.h"
#include "AiFileBoundaryPolicy.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#endif

namespace {

qint64 nowMs(qint64 ts)
{
    return ts > 0 ? ts : QDateTime::currentMSecsSinceEpoch();
}

QByteArray randomBytes(int len)
{
    QByteArray out(len, Qt::Uninitialized);
    for (int i = 0; i < len; ++i) {
        out[i] = static_cast<char>(QRandomGenerator::system()->generate() & 0xFF);
    }
    return out;
}

QString sanitizeToken(const QString &raw)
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
    return out.isEmpty() ? QStringLiteral("item") : out;
}

QByteArray xorKeystream(const QByteArray &key, const QByteArray &nonce, const QByteArray &input)
{
    // RFC 2104 HMAC-SHA256 CTR keystream with precomputed ipad/opad and reused hash contexts
    // (100% byte-for-byte identical to QMessageAuthenticationCode::hash(nonce||ctr, key, Sha256),
    // without allocating thousands of heap objects per 32-byte block on large chat sessions).
    constexpr int kBlockSize = 64;
    QByteArray k = key;
    if (k.size() > kBlockSize) {
        k = QCryptographicHash::hash(k, QCryptographicHash::Sha256);
    }
    if (k.size() < kBlockSize) {
        k.append(QByteArray(kBlockSize - k.size(), '\0'));
    }
    QByteArray ipad(kBlockSize, Qt::Uninitialized);
    QByteArray opad(kBlockSize, Qt::Uninitialized);
    const char *kData = k.constData();
    char *iData = ipad.data();
    char *oData = opad.data();
    for (int i = 0; i < kBlockSize; ++i) {
        iData[i] = static_cast<char>(kData[i] ^ 0x36);
        oData[i] = static_cast<char>(kData[i] ^ 0x5c);
    }

    QByteArray out(input.size(), Qt::Uninitialized);
    QByteArray blockIn(nonce.size() + int(sizeof(quint32)), Qt::Uninitialized);
    if (!nonce.isEmpty()) {
        std::memcpy(blockIn.data(), nonce.constData(), static_cast<size_t>(nonce.size()));
    }
    char *ctrPtr = blockIn.data() + nonce.size();

    QCryptographicHash inner(QCryptographicHash::Sha256);
    QCryptographicHash outer(QCryptographicHash::Sha256);
    const char *inPtr = input.constData();
    char *outPtr = out.data();
    int offset = 0;
    quint32 counter = 0;
    while (offset < input.size()) {
        std::memcpy(ctrPtr, &counter, sizeof(counter));
        inner.reset();
        inner.addData(ipad);
        inner.addData(blockIn);
        const QByteArray ih = inner.result();
        outer.reset();
        outer.addData(opad);
        outer.addData(ih);
        const QByteArray ks = outer.result();
        const int take = qMin(ks.size(), input.size() - offset);
        const char *ksPtr = ks.constData();
        for (int i = 0; i < take; ++i) {
            outPtr[offset + i] = static_cast<char>(inPtr[offset + i] ^ ksPtr[i]);
        }
        offset += take;
        ++counter;
    }
    return out;
}

QJsonObject buildEncryptedEnvelope(const QByteArray &key, const QByteArray &plain)
{
    const QByteArray nonce = randomBytes(16);
    const QByteArray cipher = xorKeystream(key, nonce, plain);
    QByteArray macInput;
    macInput.reserve(nonce.size() + cipher.size());
    macInput.append(nonce);
    macInput.append(cipher);
    const QByteArray mac = QMessageAuthenticationCode::hash(macInput, key, QCryptographicHash::Sha256);

    QJsonObject envelope;
    envelope.insert(QStringLiteral("alg"), QStringLiteral("hmac_sha256_ctr_v1"));
    envelope.insert(QStringLiteral("nonce"), QString::fromLatin1(nonce.toBase64()));
    envelope.insert(QStringLiteral("cipher"), QString::fromLatin1(cipher.toBase64()));
    envelope.insert(QStringLiteral("mac"), QString::fromLatin1(mac.toHex()));
    return envelope;
}

} // namespace

AiDpapiOrMockKeyStore::AiDpapiOrMockKeyStore(bool simulatedAvailable, bool useOsDpapiOnWindows)
    : mAvailable(simulatedAvailable)
    , mUseOsDpapi(useOsDpapiOnWindows)
{
}

QString AiDpapiOrMockKeyStore::backendName() const
{
#ifdef Q_OS_WIN
    if (mUseOsDpapi) {
        return QStringLiteral("windows_dpapi");
    }
#endif
    return QStringLiteral("in_memory_protected_store");
}

bool AiDpapiOrMockKeyStore::putSecret(const QString &keyId, const QByteArray &plain, QString *errOut)
{
    if (!mAvailable) {
        if (errOut) {
            *errOut = QStringLiteral("Protected keystore is unavailable.");
        }
        return false;
    }
    QByteArray stored = plain;
#ifdef Q_OS_WIN
    if (mUseOsDpapi && !plain.isEmpty()) {
        DATA_BLOB inBlob{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE *>(const_cast<char *>(plain.data()))};
        DATA_BLOB outBlob{0, nullptr};
        if (!CryptProtectData(&inBlob, L"AiCoreClassifiedStorage", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
            if (errOut) {
                *errOut = QStringLiteral("CryptProtectData failed.");
            }
            return false;
        }
        stored = QByteArray(reinterpret_cast<const char *>(outBlob.pbData), static_cast<int>(outBlob.cbData));
        LocalFree(outBlob.pbData);
    }
#endif
    mBlobs.insert(keyId, stored);
    return true;
}

bool AiDpapiOrMockKeyStore::getSecret(const QString &keyId, QByteArray &plainOut, QString *errOut) const
{
    plainOut.clear();
    if (!mAvailable) {
        if (errOut) {
            *errOut = QStringLiteral("Protected keystore is unavailable.");
        }
        return false;
    }
    const auto it = mBlobs.constFind(keyId);
    if (it == mBlobs.constEnd()) {
        if (errOut) {
            *errOut = QStringLiteral("Secret key not found in keystore.");
        }
        return false;
    }
    QByteArray raw = it.value();
#ifdef Q_OS_WIN
    if (mUseOsDpapi && !raw.isEmpty()) {
        DATA_BLOB inBlob{static_cast<DWORD>(raw.size()), reinterpret_cast<BYTE *>(const_cast<char *>(raw.data()))};
        DATA_BLOB outBlob{0, nullptr};
        if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
            if (errOut) {
                *errOut = QStringLiteral("CryptUnprotectData failed.");
            }
            return false;
        }
        raw = QByteArray(reinterpret_cast<const char *>(outBlob.pbData), static_cast<int>(outBlob.cbData));
        LocalFree(outBlob.pbData);
    }
#endif
    plainOut = raw;
    return true;
}

bool AiDpapiOrMockKeyStore::removeSecret(const QString &keyId)
{
    return mBlobs.remove(keyId);
}

bool AiDpapiOrMockKeyStore::containsSecret(const QString &keyId) const
{
    return mBlobs.contains(keyId);
}

QJsonObject AiClassifiedSessionMetadata::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("session_id"), sessionId);
    obj.insert(QStringLiteral("project_id"), projectId);
    obj.insert(QStringLiteral("sensitivity"), AiClassifiedStorageManager::sensitivityToString(sensitivity));
    obj.insert(QStringLiteral("created_at_utc_ms"), createdAtUtcMs);
    obj.insert(QStringLiteral("retention_ttl_ms"), retentionTtlMs);
    obj.insert(QStringLiteral("allow_plain_fallback"), allowPlainFallback);
    return obj;
}

AiClassifiedSessionMetadata AiClassifiedSessionMetadata::fromJson(const QJsonObject &obj)
{
    AiClassifiedSessionMetadata m;
    m.sessionId = obj.value(QStringLiteral("session_id")).toString();
    m.projectId = obj.value(QStringLiteral("project_id")).toString();
    m.sensitivity = AiClassifiedStorageManager::sensitivityFromString(
        obj.value(QStringLiteral("sensitivity")).toString());
    m.createdAtUtcMs = static_cast<qint64>(obj.value(QStringLiteral("created_at_utc_ms")).toDouble());
    m.retentionTtlMs = static_cast<qint64>(obj.value(QStringLiteral("retention_ttl_ms")).toDouble());
    if (m.retentionTtlMs <= 0) {
        m.retentionTtlMs = 7LL * 24LL * 3600LL * 1000LL;
    }
    m.allowPlainFallback = obj.value(QStringLiteral("allow_plain_fallback")).toBool(false);
    return m;
}

QJsonObject AiStorageOpResult::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ok"), ok);
    obj.insert(QStringLiteral("decision_code"), decisionCode);
    obj.insert(QStringLiteral("reason"), reason);
    obj.insert(QStringLiteral("storage_path"), storagePath);
    obj.insert(QStringLiteral("payload_sha256"), QString::fromLatin1(payloadSha256));
    return obj;
}

QJsonObject AiMigrationReport::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("completed"), completed);
    obj.insert(QStringLiteral("resumed_from_checkpoint"), resumedFromCheckpoint);
    obj.insert(QStringLiteral("decision_code"), decisionCode);
    obj.insert(QStringLiteral("migrated_count"), migratedCount);
    obj.insert(QStringLiteral("skipped_already_migrated_count"), skippedAlreadyMigratedCount);
    obj.insert(QStringLiteral("remaining_count"), remainingCount);
    obj.insert(QStringLiteral("preserved_draft_count"), preservedDraftCount);
    obj.insert(QStringLiteral("read_verified_count"), readVerifiedCount);
    QJsonArray arr;
    for (const QString &f : failedItems) {
        arr.append(f);
    }
    obj.insert(QStringLiteral("failed_items"), arr);
    return obj;
}

AiClassifiedStorageManager::AiClassifiedStorageManager(const QString &rootDir, IAiProtectedKeyStore *keyStore)
    : mRootDir(rootDir)
    , mKeyStore(keyStore)
{
    QDir().mkpath(mRootDir + QStringLiteral("/sessions"));
    QDir().mkpath(mRootDir + QStringLiteral("/drafts"));
}

QString AiClassifiedStorageManager::artifactClassToString(AiStorageArtifactClass c)
{
    switch (c) {
    case AiStorageArtifactClass::History: return QStringLiteral("history");
    case AiStorageArtifactClass::Attachment: return QStringLiteral("attachment");
    case AiStorageArtifactClass::Image: return QStringLiteral("image");
    case AiStorageArtifactClass::TempCopy: return QStringLiteral("temp_copy");
    case AiStorageArtifactClass::SecretKey: return QStringLiteral("secret_key");
    }
    return QStringLiteral("history");
}

QString AiClassifiedStorageManager::sensitivityToString(AiDataSensitivityClass s)
{
    switch (s) {
    case AiDataSensitivityClass::Public: return QStringLiteral("public");
    case AiDataSensitivityClass::Internal: return QStringLiteral("internal");
    case AiDataSensitivityClass::Confidential: return QStringLiteral("confidential");
    case AiDataSensitivityClass::Restricted: return QStringLiteral("restricted");
    }
    return QStringLiteral("confidential");
}

AiDataSensitivityClass AiClassifiedStorageManager::sensitivityFromString(const QString &s)
{
    const QString low = s.trimmed().toLower();
    if (low == QStringLiteral("public")) return AiDataSensitivityClass::Public;
    if (low == QStringLiteral("internal")) return AiDataSensitivityClass::Internal;
    if (low == QStringLiteral("restricted")) return AiDataSensitivityClass::Restricted;
    return AiDataSensitivityClass::Confidential;
}

bool AiClassifiedStorageManager::requiresProtectedEncryption(AiStorageArtifactClass cls,
                                                             AiDataSensitivityClass sens) const
{
    if (cls == AiStorageArtifactClass::SecretKey) {
        return true;
    }
    return sens == AiDataSensitivityClass::Confidential || sens == AiDataSensitivityClass::Restricted;
}

QString AiClassifiedStorageManager::keyIdForSession(const QString &sessionId) const
{
    return QStringLiteral("session_key:%1").arg(sanitizeToken(sessionId));
}

QString AiClassifiedStorageManager::keyIdForSecretArtifact(const QString &sessionId, const QString &artifactId) const
{
    return QStringLiteral("secret:%1:%2").arg(sanitizeToken(sessionId), sanitizeToken(artifactId));
}

bool AiClassifiedStorageManager::ensureSessionKey(const QString &sessionId, QByteArray &keyOut, QString *errOut) const
{
    if (!mKeyStore || !mKeyStore->isAvailable()) {
        if (errOut) {
            *errOut = QStringLiteral("Protected keystore is unavailable.");
        }
        return false;
    }
    const QString kId = keyIdForSession(sessionId);
    if (mKeyStore->containsSecret(kId)) {
        return mKeyStore->getSecret(kId, keyOut, errOut);
    }
    keyOut = randomBytes(32);
    return mKeyStore->putSecret(kId, keyOut, errOut);
}

QByteArray AiClassifiedStorageManager::encryptAndMac(const QByteArray &key, const QByteArray &plain) const
{
    return QJsonDocument(buildEncryptedEnvelope(key, plain)).toJson(QJsonDocument::Compact);
}

bool AiClassifiedStorageManager::verifyAndDecrypt(const QByteArray &key,
                                                  const QByteArray &cipherBlob,
                                                  QByteArray &plainOut) const
{
    plainOut.clear();
    const QJsonDocument doc = QJsonDocument::fromJson(cipherBlob);
    if (!doc.isObject()) {
        return false;
    }
    const QJsonObject env = doc.object();
    if (env.value(QStringLiteral("alg")).toString() != QStringLiteral("hmac_sha256_ctr_v1")) {
        return false;
    }
    const QByteArray nonce = QByteArray::fromBase64(env.value(QStringLiteral("nonce")).toString().toLatin1());
    const QByteArray cipher = QByteArray::fromBase64(env.value(QStringLiteral("cipher")).toString().toLatin1());
    const QByteArray expectedMac = QByteArray::fromHex(env.value(QStringLiteral("mac")).toString().toLatin1());
    const QByteArray actualMac = QMessageAuthenticationCode::hash(nonce + cipher, key, QCryptographicHash::Sha256);
    if (nonce.size() != 16 || actualMac != expectedMac) {
        return false;
    }
    plainOut = xorKeystream(key, nonce, cipher);
    return true;
}

bool AiClassifiedStorageManager::createOrUpdateSession(const AiClassifiedSessionMetadata &meta, QString *errOut)
{
    if (meta.sessionId.trimmed().isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("Session ID cannot be empty.");
        }
        return false;
    }
    AiClassifiedSessionMetadata normalized = meta;
    if (normalized.createdAtUtcMs <= 0) {
        normalized.createdAtUtcMs = nowMs(0);
    }
    if (normalized.sensitivity == AiDataSensitivityClass::Confidential ||
        normalized.sensitivity == AiDataSensitivityClass::Restricted) {
        normalized.allowPlainFallback = false;
    }

    const QString sDir = mRootDir + QStringLiteral("/sessions/") + sanitizeToken(normalized.sessionId);
    QDir().mkpath(sDir);
    return AiFileBoundaryPolicy::writeFileAtomic(sDir + QStringLiteral("/meta.json"),
                                                 QJsonDocument(normalized.toJson()).toJson(QJsonDocument::Compact), errOut);
}

bool AiClassifiedStorageManager::loadSessionMetadata(const QString &sessionId, AiClassifiedSessionMetadata &metaOut) const
{
    const QString path = mRootDir + QStringLiteral("/sessions/") + sanitizeToken(sessionId) + QStringLiteral("/meta.json");
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        return false;
    }
    metaOut = AiClassifiedSessionMetadata::fromJson(doc.object());
    return !metaOut.sessionId.isEmpty();
}

QString AiClassifiedStorageManager::artifactPath(const QString &sessionId,
                                                 AiStorageArtifactClass artifactClass,
                                                 const QString &artifactId) const
{
    return mRootDir + QStringLiteral("/sessions/") + sanitizeToken(sessionId)
           + QLatin1Char('/') + artifactClassToString(artifactClass)
           + QLatin1Char('/') + sanitizeToken(artifactId) + QStringLiteral(".dat");
}

AiStorageOpResult AiClassifiedStorageManager::storeArtifact(const QString &sessionId,
                                                            AiStorageArtifactClass artifactClass,
                                                            const QString &artifactId,
                                                            const QByteArray &payload,
                                                            qint64 nowUtcMs)
{
    AiStorageOpResult res;
    res.payloadSha256 = QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();

    AiClassifiedSessionMetadata meta;
    if (!loadSessionMetadata(sessionId, meta)) {
        res.decisionCode = QStringLiteral("unknown_session");
        res.reason = QStringLiteral("Session metadata not found; register classification first.");
        return res;
    }

    const qint64 ts = nowMs(nowUtcMs);
    if (artifactClass == AiStorageArtifactClass::SecretKey) {
        if (!mKeyStore || !mKeyStore->isAvailable()) {
            // Fail closed: write zero bytes to any plaintext file!
            res.decisionCode = QStringLiteral("protected_keystore_unavailable");
            res.reason = QStringLiteral("Protected keystore is unavailable; secret was rejected without writing plaintext to disk.");
            return res;
        }
        QString ksErr;
        if (!mKeyStore->putSecret(keyIdForSecretArtifact(sessionId, artifactId), payload, &ksErr)) {
            res.decisionCode = QStringLiteral("protected_keystore_write_failed");
            res.reason = ksErr;
            return res;
        }
        res.ok = true;
        res.decisionCode = QStringLiteral("stored_in_protected_keystore");
        res.reason = QStringLiteral("Secret material stored solely in protected keystore.");
        return res;
    }

    const bool needEnc = requiresProtectedEncryption(artifactClass, meta.sensitivity);
    QByteArray diskBytes = payload;
    if (needEnc) {
        QByteArray key;
        QString keyErr;
        if (!ensureSessionKey(sessionId, key, &keyErr)) {
            res.decisionCode = QStringLiteral("protected_keystore_unavailable");
            res.reason = QStringLiteral("Protected storage unavailable for Confidential/Restricted session; plaintext fallback is forbidden.");
            return res;
        }
        const QJsonObject encryptedEnv = buildEncryptedEnvelope(key, payload);
        QJsonObject wrapper;
        wrapper.insert(QStringLiteral("artifact_class"), artifactClassToString(artifactClass));
        wrapper.insert(QStringLiteral("sensitivity"), sensitivityToString(meta.sensitivity));
        wrapper.insert(QStringLiteral("stored_at_utc_ms"), ts);
        wrapper.insert(QStringLiteral("ttl_ms"), meta.retentionTtlMs);
        wrapper.insert(QStringLiteral("encrypted"), true);
        wrapper.insert(QStringLiteral("blob"), encryptedEnv);
        diskBytes = QJsonDocument(wrapper).toJson(QJsonDocument::Compact);
    } else {
        QJsonObject wrapper;
        wrapper.insert(QStringLiteral("artifact_class"), artifactClassToString(artifactClass));
        wrapper.insert(QStringLiteral("sensitivity"), sensitivityToString(meta.sensitivity));
        wrapper.insert(QStringLiteral("stored_at_utc_ms"), ts);
        wrapper.insert(QStringLiteral("ttl_ms"), meta.retentionTtlMs);
        wrapper.insert(QStringLiteral("encrypted"), false);
        wrapper.insert(QStringLiteral("payload_b64"), QString::fromLatin1(payload.toBase64()));
        diskBytes = QJsonDocument(wrapper).toJson(QJsonDocument::Compact);
    }

    const QString outPath = artifactPath(sessionId, artifactClass, artifactId);
    QDir().mkpath(QFileInfo(outPath).absolutePath());
    if (QFileInfo::exists(outPath)) {
        QByteArray old;
        const QString state = readArtifact(sessionId, artifactClass, artifactId, old).decisionCode;
        if (state == QLatin1String("corrupted_artifact_envelope") || state == QLatin1String("integrity_check_failed")) {
            AiFileBoundaryPolicy::keepDamagedCopy(outPath);
        }
    }
    if (!AiFileBoundaryPolicy::writeFileAtomic(outPath, diskBytes, &res.reason)) {
        res.decisionCode = QStringLiteral("storage_write_failed");
        return res;
    }
    res.ok = true;
    res.storagePath = outPath;
    res.decisionCode = needEnc ? QStringLiteral("stored_encrypted") : QStringLiteral("stored_classified");
    res.reason = QStringLiteral("Artifact persisted according to session classification.");
    return res;
}

AiStorageOpResult AiClassifiedStorageManager::readArtifact(const QString &sessionId,
                                                           AiStorageArtifactClass artifactClass,
                                                           const QString &artifactId,
                                                           QByteArray &payloadOut,
                                                           qint64 nowUtcMs) const
{
    payloadOut.clear();
    AiStorageOpResult res;
    if (artifactClass == AiStorageArtifactClass::SecretKey) {
        if (!mKeyStore || !mKeyStore->isAvailable()) {
            res.decisionCode = QStringLiteral("protected_keystore_unavailable");
            res.reason = QStringLiteral("Protected keystore is unavailable.");
            return res;
        }
        QString err;
        if (!mKeyStore->getSecret(keyIdForSecretArtifact(sessionId, artifactId), payloadOut, &err)) {
            res.decisionCode = QStringLiteral("secret_not_found");
            res.reason = err;
            return res;
        }
        res.ok = true;
        res.payloadSha256 = QCryptographicHash::hash(payloadOut, QCryptographicHash::Sha256).toHex();
        res.decisionCode = QStringLiteral("read_verified");
        return res;
    }

    const QString inPath = artifactPath(sessionId, artifactClass, artifactId);
    QFile f(inPath);
    if (!f.open(QIODevice::ReadOnly)) {
        res.decisionCode = QStringLiteral("artifact_not_found");
        res.reason = QStringLiteral("Artifact file does not exist.");
        return res;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        res.decisionCode = QStringLiteral("corrupted_artifact_envelope");
        res.reason = QStringLiteral("Artifact envelope is invalid JSON.");
        return res;
    }
    const QJsonObject wrapper = doc.object();
    const qint64 storedAt = static_cast<qint64>(wrapper.value(QStringLiteral("stored_at_utc_ms")).toDouble());
    const qint64 ttlMs = static_cast<qint64>(wrapper.value(QStringLiteral("ttl_ms")).toDouble());
    const qint64 ts = nowMs(nowUtcMs);
    if (ttlMs > 0 && storedAt > 0 && ts > storedAt + ttlMs) {
        res.decisionCode = QStringLiteral("artifact_expired");
        res.reason = QStringLiteral("Artifact exceeded its retention TTL.");
        return res;
    }

    const bool encrypted = wrapper.value(QStringLiteral("encrypted")).toBool(false);
    if (encrypted) {
        if (!mKeyStore || !mKeyStore->isAvailable()) {
            res.decisionCode = QStringLiteral("protected_keystore_unavailable");
            res.reason = QStringLiteral("Cannot decrypt protected artifact while keystore is unavailable.");
            return res;
        }
        QByteArray key;
        QString keyErr;
        if (!mKeyStore->getSecret(keyIdForSession(sessionId), key, &keyErr)) {
            res.decisionCode = QStringLiteral("missing_session_key");
            res.reason = keyErr;
            return res;
        }
        const QByteArray envBytes = QJsonDocument(wrapper.value(QStringLiteral("blob")).toObject()).toJson(QJsonDocument::Compact);
        if (!verifyAndDecrypt(key, envBytes, payloadOut)) {
            res.decisionCode = QStringLiteral("integrity_check_failed");
            res.reason = QStringLiteral("Artifact MAC authentication failed.");
            return res;
        }
    } else {
        payloadOut = QByteArray::fromBase64(wrapper.value(QStringLiteral("payload_b64")).toString().toLatin1());
    }

    res.ok = true;
    res.storagePath = inPath;
    res.payloadSha256 = QCryptographicHash::hash(payloadOut, QCryptographicHash::Sha256).toHex();
    res.decisionCode = QStringLiteral("read_verified");
    return res;
}

AiMigrationReport AiClassifiedStorageManager::runResumableMigration(const QString &legacyDir,
                                                                    AiDataSensitivityClass defaultSensitivity,
                                                                    int failAfterItems,
                                                                    qint64 nowUtcMs)
{
    AiMigrationReport report;
    const QString statePath = mRootDir + QStringLiteral("/migration_state.json");
    QSet<QString> completedItems;
    {
        QFile sf(statePath);
        if (sf.open(QIODevice::ReadOnly)) {
            const QJsonObject st = QJsonDocument::fromJson(sf.readAll()).object();
            if (st.value(QStringLiteral("in_progress")).toBool(false)) {
                report.resumedFromCheckpoint = true;
            }
            for (const QJsonValue &v : st.value(QStringLiteral("completed_items")).toArray()) {
                completedItems.insert(v.toString());
            }
        }
    }

    auto saveState = [&](bool inProgress) {
        QJsonObject st;
        st.insert(QStringLiteral("in_progress"), inProgress);
        st.insert(QStringLiteral("updated_at_utc_ms"), nowMs(nowUtcMs));
        QJsonArray arr;
        for (const QString &k : completedItems) {
            arr.append(k);
        }
        st.insert(QStringLiteral("completed_items"), arr);
        QFile sf(statePath);
        if (sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            sf.write(QJsonDocument(st).toJson(QJsonDocument::Indented));
        }
    };

    // Always preserve unfinished drafts first without deleting or corrupting them.
    const QString draftsSubdir = legacyDir + QStringLiteral("/unfinished_drafts");
    QDir legacyDraftsDir(draftsSubdir);
    if (legacyDraftsDir.exists()) {
        const QFileInfoList draftFiles = legacyDraftsDir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &fi : draftFiles) {
            const QString destDraft = mRootDir + QStringLiteral("/drafts/") + fi.fileName();
            if (!QFile::exists(destDraft)) {
                QFile::copy(fi.absoluteFilePath(), destDraft);
            }
            if (QFile::exists(destDraft)) {
                ++report.preservedDraftCount;
            }
        }
    }

    QDir ldir(legacyDir);
    const QFileInfoList sessionFiles = ldir.entryInfoList(QStringList() << QStringLiteral("*.json"), QDir::Files, QDir::Name);
    int processedInThisRun = 0;
    bool interrupted = false;

    for (const QFileInfo &fi : sessionFiles) {
        const QString itemName = fi.completeBaseName();
        if (completedItems.contains(itemName)) {
            ++report.skippedAlreadyMigratedCount;
            continue;
        }
        if (failAfterItems >= 0 && processedInThisRun >= failAfterItems) {
            interrupted = true;
            break;
        }

        QFile inFile(fi.absoluteFilePath());
        if (!inFile.open(QIODevice::ReadOnly)) {
            report.failedItems.append(itemName);
            continue;
        }
        const QByteArray raw = inFile.readAll();
        const QByteArray origSha = QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex();

        AiClassifiedSessionMetadata meta;
        meta.sessionId = itemName;
        meta.projectId = QStringLiteral("migrated");
        meta.sensitivity = defaultSensitivity;
        meta.createdAtUtcMs = nowMs(nowUtcMs);
        meta.allowPlainFallback = false;
        createOrUpdateSession(meta);

        const AiStorageOpResult stRes = storeArtifact(itemName, AiStorageArtifactClass::History, QStringLiteral("transcript"), raw, nowUtcMs);
        if (!stRes.ok) {
            report.failedItems.append(itemName);
            saveState(true);
            report.completed = false;
            report.decisionCode = stRes.decisionCode;
            return report;
        }

        QByteArray verifyPayload;
        const AiStorageOpResult rdRes = readArtifact(itemName, AiStorageArtifactClass::History, QStringLiteral("transcript"), verifyPayload, nowUtcMs);
        if (!rdRes.ok || rdRes.payloadSha256 != origSha) {
            report.failedItems.append(itemName);
            saveState(true);
            report.completed = false;
            report.decisionCode = QStringLiteral("migration_read_verification_failed");
            return report;
        }

        ++report.readVerifiedCount;
        ++report.migratedCount;
        ++processedInThisRun;
        completedItems.insert(itemName);
        saveState(true);
    }

    int remaining = 0;
    for (const QFileInfo &fi : sessionFiles) {
        if (!completedItems.contains(fi.completeBaseName())) {
            ++remaining;
        }
    }
    report.remainingCount = remaining;

    if (interrupted || remaining > 0) {
        saveState(true);
        report.completed = false;
        report.decisionCode = QStringLiteral("migration_interrupted_resumable");
    } else {
        saveState(false);
        report.completed = true;
        report.decisionCode = report.resumedFromCheckpoint
            ? QStringLiteral("migration_resumed_and_verified")
            : QStringLiteral("migration_completed_and_verified");
    }
    return report;
}

AiPurgeReport AiClassifiedStorageManager::purgeExpired(qint64 nowUtcMs)
{
    AiPurgeReport rep;
    const qint64 ts = nowMs(nowUtcMs);

    const QDir draftsDir(mRootDir + QStringLiteral("/drafts"));
    rep.keptDrafts = draftsDir.entryList(QDir::Files | QDir::NoDotAndDotDot).size();

    QDir sessionsRoot(mRootDir + QStringLiteral("/sessions"));
    const QFileInfoList sDirs = sessionsRoot.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &sInfo : sDirs) {
        const QString sId = sInfo.fileName();
        AiClassifiedSessionMetadata meta;
        const bool hasMeta = loadSessionMetadata(sId, meta);
        const bool sessionExpired = hasMeta && meta.retentionTtlMs > 0 && meta.createdAtUtcMs > 0
                                    && (ts > meta.createdAtUtcMs + meta.retentionTtlMs);

        QDirIterator it(sInfo.absoluteFilePath(), QStringList() << QStringLiteral("*.dat"), QDir::Files, QDirIterator::Subdirectories);
        int survivingInSession = 0;
        while (it.hasNext()) {
            const QString filePath = it.next();
            bool expired = sessionExpired;
            if (!expired) {
                QFile f(filePath);
                if (f.open(QIODevice::ReadOnly)) {
                    const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
                    const qint64 storedAt = static_cast<qint64>(obj.value(QStringLiteral("stored_at_utc_ms")).toDouble());
                    const qint64 ttlMs = static_cast<qint64>(obj.value(QStringLiteral("ttl_ms")).toDouble());
                    if (ttlMs > 0 && storedAt > 0 && ts > storedAt + ttlMs) {
                        expired = true;
                    }
                }
            }
            if (expired) {
                QFile::remove(filePath);
                ++rep.removedArtifacts;
            } else {
                ++survivingInSession;
                ++rep.keptArtifacts;
            }
        }
        if (sessionExpired && survivingInSession == 0) {
            if (mKeyStore && mKeyStore->isAvailable()) {
                mKeyStore->removeSecret(keyIdForSession(sId));
            }
            QDir(sInfo.absoluteFilePath()).removeRecursively();
            ++rep.removedSessions;
        }
    }
    return rep;
}
