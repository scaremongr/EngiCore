#include "intl/AiStandardsPackManager.h"
#include "../AiFileBoundaryPolicy.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <functional>

namespace {

QString sha256Hex(const QByteArray& bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString sha256File(const QString& path, qint64* outSize, QString* outError)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (outError) {
            *outError = QStringLiteral("Cannot open file '%1': %2").arg(path, f.errorString());
        }
        return {};
    }
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    qint64 total = 0;
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(65536);
        if (chunk.isEmpty() && f.error() != QFile::NoError) {
            if (outError) {
                *outError = QStringLiteral("Read error on '%1': %2").arg(path, f.errorString());
            }
            return {};
        }
        total += chunk.size();
        hasher.addData(chunk);
    }
    if (outSize) {
        *outSize = total;
    }
    return QString::fromLatin1(hasher.result().toHex());
}

bool isSafeIdentifier(const QString& value)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$"));
    return re.match(value).hasMatch() && !value.contains(QStringLiteral(".."));
}

struct SemverParts
{
    int major = 0;
    int minor = 0;
    int patch = 0;
    QString preRelease;
    bool valid = false;
};

SemverParts parseSemver(const QString& version)
{
    static const QRegularExpression re(
        QStringLiteral("^v?(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)(?:-([0-9A-Za-z.-]+))?(?:\\+[0-9A-Za-z.-]+)?$"));
    const QRegularExpressionMatch m = re.match(version.trimmed());
    if (!m.hasMatch()) {
        return {};
    }
    SemverParts p;
    p.major = m.captured(1).toInt();
    p.minor = m.captured(2).toInt();
    p.patch = m.captured(3).toInt();
    p.preRelease = m.captured(4);
    p.valid = true;
    return p;
}

bool isForbiddenExecutableKey(const QString& key)
{
    const QString k = key.trimmed().toLower();
    static const QSet<QString> forbidden = {
        QStringLiteral("command"),
        QStringLiteral("cmd"),
        QStringLiteral("script"),
        QStringLiteral("cad_script"),
        QStringLiteral("script_body"),
        QStringLiteral("exec"),
        QStringLiteral("execute"),
        QStringLiteral("shell"),
        QStringLiteral("bash"),
        QStringLiteral("powershell"),
        QStringLiteral("pwsh"),
        QStringLiteral("eval"),
        QStringLiteral("hook"),
        QStringLiteral("hooks"),
        QStringLiteral("pre_hook"),
        QStringLiteral("post_hook"),
        QStringLiteral("binary"),
        QStringLiteral("binary_path"),
        QStringLiteral("executable"),
        QStringLiteral("entrypoint"),
        QStringLiteral("entry_point"),
        QStringLiteral("run_command"),
        QStringLiteral("spawn"),
        QStringLiteral("plugin_entry"),
        QStringLiteral("dll_path"),
        QStringLiteral("wasm_path"),
        QStringLiteral("lambda")
    };
    return forbidden.contains(k);
}

bool isForbiddenAssetExtension(const QString& relPath)
{
    const QString lower = relPath.trimmed().toLower();
    static const QStringList forbiddenExt = {
        QStringLiteral(".exe"), QStringLiteral(".dll"), QStringLiteral(".bat"),
        QStringLiteral(".cmd"), QStringLiteral(".ps1"), QStringLiteral(".sh"),
        QStringLiteral(".vbs"), QStringLiteral(".js"), QStringLiteral(".mjs"),
        QStringLiteral(".py"), QStringLiteral(".wasm"), QStringLiteral(".so"),
        QStringLiteral(".dylib"), QStringLiteral(".com"), QStringLiteral(".scr")
    };
    for (const QString& ext : forbiddenExt) {
        if (lower.endsWith(ext)) {
            return true;
        }
    }
    return false;
}

bool isForbiddenStringValue(const QString& value)
{
    const QString trimmed = value.trimmed();
    const QString lower = trimmed.toLower();
    return lower.startsWith(QStringLiteral("javascript:"))
        || lower.startsWith(QStringLiteral("vbscript:"))
        || lower.startsWith(QStringLiteral("data:text/javascript"))
        || trimmed.startsWith(QStringLiteral("#!/"));
}

bool scanJsonForExecutableParams(const QJsonValue& val, const QString& path, QString* offendingField, QString* reason)
{
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            const QString fieldPath = path.isEmpty() ? it.key() : (path + QLatin1Char('.') + it.key());
            if (isForbiddenExecutableKey(it.key())) {
                if (offendingField) {
                    *offendingField = fieldPath;
                }
                if (reason) {
                    *reason = QStringLiteral("Executable parameter key '%1' is forbidden in declarative standards pack").arg(fieldPath);
                }
                return false;
            }
            if (!scanJsonForExecutableParams(it.value(), fieldPath, offendingField, reason)) {
                return false;
            }
        }
        return true;
    }
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (int i = 0; i < arr.size(); ++i) {
            const QString elemPath = QStringLiteral("%1[%2]").arg(path).arg(i);
            if (!scanJsonForExecutableParams(arr.at(i), elemPath, offendingField, reason)) {
                return false;
            }
        }
        return true;
    }
    if (val.isString()) {
        if (isForbiddenStringValue(val.toString())) {
            if (offendingField) {
                *offendingField = path;
            }
            if (reason) {
                *reason = QStringLiteral("Executable string payload is forbidden at '%1'").arg(path);
            }
            return false;
        }
    }
    return true;
}

AiStandardsPackValidationResult failValidation(AiStandardsPackErrorCode code,
                                               const QString& message,
                                               const QString& field = QString())
{
    AiStandardsPackValidationResult r;
    r.ok = false;
    r.errorCode = code;
    r.errorCodeString = AiStandardsPackManager::errorCodeToString(code);
    r.errorMessage = message;
    r.offendingField = field;
    return r;
}

AiStandardsUpdateStageResult failStage(AiStandardsPackErrorCode code, const QString& message)
{
    AiStandardsUpdateStageResult r;
    r.ok = false;
    r.stagedForNextLaunch = false;
    r.errorCode = code;
    r.errorCodeString = AiStandardsPackManager::errorCodeToString(code);
    r.errorMessage = message;
    return r;
}

AiStandardsSnapshotLoadResult failSnapshot(AiStandardsPackErrorCode code, const QString& message)
{
    AiStandardsSnapshotLoadResult r;
    r.ok = false;
    r.errorCode = code;
    r.errorCodeString = AiStandardsPackManager::errorCodeToString(code);
    r.errorMessage = message;
    return r;
}

bool isValidSha256Hex(const QString& hex)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-fA-F]{64}$"));
    return re.match(hex.trimmed()).hasMatch();
}

bool isWithinDirectory(const QString& rootCanonical, const QString& candidateCanonical)
{
    const QString normRoot = QDir::cleanPath(rootCanonical);
    const QString normCand = QDir::cleanPath(candidateCanonical);
    const QString prefix = normRoot.endsWith(QLatin1Char('/')) ? normRoot : (normRoot + QLatin1Char('/'));
#ifdef Q_OS_WIN
    return normCand.startsWith(prefix, Qt::CaseInsensitive) && normCand.compare(normRoot, Qt::CaseInsensitive) != 0;
#else
    return normCand.startsWith(prefix) && normCand != normRoot;
#endif
}

QString pinnedAssetKey(const QString& packId, const QString& assetKey)
{
    return packId + QLatin1Char('\n') + assetKey;
}

} // namespace

QJsonObject AiStandardsPackValidationResult::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ok"), ok);
    obj.insert(QStringLiteral("error_code"), errorCodeString);
    obj.insert(QStringLiteral("error_message"), errorMessage);
    if (!offendingField.isEmpty()) {
        obj.insert(QStringLiteral("offending_field"), offendingField);
    }
    if (ok) {
        obj.insert(QStringLiteral("pack_id"), descriptor.packId);
        obj.insert(QStringLiteral("version"), descriptor.version);
        obj.insert(QStringLiteral("schema_version"), descriptor.schemaVersion);
        obj.insert(QStringLiteral("fingerprint_sha256"), descriptor.fingerprintSha256);
    }
    return obj;
}

bool AiStandardsPackSnapshot::containsPack(const QString& packId) const
{
    for (const AiStandardsPackDescriptor& d : m_packs) {
        if (d.packId == packId) {
            return true;
        }
    }
    return false;
}

AiStandardsPackDescriptor AiStandardsPackSnapshot::pack(const QString& packId) const
{
    for (const AiStandardsPackDescriptor& d : m_packs) {
        if (d.packId == packId) {
            return d;
        }
    }
    return {};
}

QByteArray AiStandardsPackSnapshot::readPinnedAsset(const QString& packId,
                                                    const QString& assetIdOrRelPath,
                                                    QString* errorMessage) const
{
    const QString key = pinnedAssetKey(packId, assetIdOrRelPath);
    if (!m_pinnedAssetCache.contains(key)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Asset '%1' is not pinned in pack '%2'").arg(assetIdOrRelPath, packId);
        }
        return {};
    }
    return m_pinnedAssetCache.value(key);
}

QJsonObject AiStandardsPackSnapshot::toJson() const
{
    QJsonArray packsArr;
    for (const AiStandardsPackDescriptor& d : m_packs) {
        QJsonObject po;
        po.insert(QStringLiteral("pack_id"), d.packId);
        po.insert(QStringLiteral("version"), d.version);
        po.insert(QStringLiteral("fingerprint_sha256"), d.fingerprintSha256);
        packsArr.append(po);
    }
    QJsonObject out;
    out.insert(QStringLiteral("valid"), m_valid);
    out.insert(QStringLiteral("generation"), m_generation);
    out.insert(QStringLiteral("snapshot_id"), m_snapshotId);
    out.insert(QStringLiteral("fingerprint_sha256"), m_fingerprintSha256);
    out.insert(QStringLiteral("created_at_utc"), m_createdAtUtc);
    out.insert(QStringLiteral("packs"), packsArr);
    return out;
}

AiStandardsPackManager::AiStandardsPackManager(const QString& repositoryRoot)
    : m_repositoryRoot(QDir::cleanPath(repositoryRoot))
{
}

QString AiStandardsPackManager::packsRoot() const
{
    return QDir(m_repositoryRoot).filePath(QStringLiteral("packs"));
}

QString AiStandardsPackManager::activeSnapshotPath() const
{
    return QDir(m_repositoryRoot).filePath(QStringLiteral("active_snapshot.json"));
}

QString AiStandardsPackManager::pendingUpdatePath() const
{
    return QDir(m_repositoryRoot).filePath(QStringLiteral("pending_update.json"));
}

QString AiStandardsPackManager::errorCodeToString(AiStandardsPackErrorCode code)
{
    switch (code) {
    case AiStandardsPackErrorCode::None:
        return {};
    case AiStandardsPackErrorCode::InvalidRootOrLayout:
        return QStringLiteral("invalid_root_or_layout");
    case AiStandardsPackErrorCode::ManifestNotFound:
        return QStringLiteral("manifest_not_found");
    case AiStandardsPackErrorCode::InvalidManifestJson:
        return QStringLiteral("invalid_manifest_json");
    case AiStandardsPackErrorCode::SchemaVersionUnsupported:
        return QStringLiteral("schema_version_unsupported");
    case AiStandardsPackErrorCode::InvalidPackIdentity:
        return QStringLiteral("invalid_pack_identity");
    case AiStandardsPackErrorCode::ExecutableParameterForbidden:
        return QStringLiteral("executable_parameter_forbidden");
    case AiStandardsPackErrorCode::InvalidAssetPath:
        return QStringLiteral("invalid_asset_path");
    case AiStandardsPackErrorCode::MissingAsset:
        return QStringLiteral("missing_asset");
    case AiStandardsPackErrorCode::AssetChecksumMismatch:
        return QStringLiteral("asset_checksum_mismatch");
    case AiStandardsPackErrorCode::MissingDependency:
        return QStringLiteral("missing_dependency");
    case AiStandardsPackErrorCode::DependencyConflict:
        return QStringLiteral("dependency_conflict");
    case AiStandardsPackErrorCode::FingerprintMismatch:
        return QStringLiteral("fingerprint_mismatch");
    case AiStandardsPackErrorCode::PendingUpdateRequiresRestart:
        return QStringLiteral("pending_update_requires_restart");
    }
    return QStringLiteral("unknown_error");
}

bool AiStandardsPackManager::isValidSemver(const QString& version)
{
    return parseSemver(version).valid;
}

int AiStandardsPackManager::compareSemver(const QString& lhs, const QString& rhs)
{
    const SemverParts a = parseSemver(lhs);
    const SemverParts b = parseSemver(rhs);
    if (!a.valid || !b.valid) {
        return QString::compare(lhs, rhs, Qt::CaseSensitive);
    }
    if (a.major != b.major) {
        return a.major < b.major ? -1 : 1;
    }
    if (a.minor != b.minor) {
        return a.minor < b.minor ? -1 : 1;
    }
    if (a.patch != b.patch) {
        return a.patch < b.patch ? -1 : 1;
    }
    if (a.preRelease.isEmpty() != b.preRelease.isEmpty()) {
        return a.preRelease.isEmpty() ? 1 : -1;
    }
    return QString::compare(a.preRelease, b.preRelease, Qt::CaseSensitive);
}

bool AiStandardsPackManager::matchesVersionConstraint(const QString& version,
                                                      const QString& constraint,
                                                      bool* validConstraint)
{
    if (validConstraint) {
        *validConstraint = false;
    }
    const SemverParts cand = parseSemver(version);
    const QString trimmed = constraint.trimmed();
    if (!cand.valid || trimmed.isEmpty()) {
        return false;
    }
    if (trimmed == QStringLiteral("*")) {
        if (validConstraint) {
            *validConstraint = true;
        }
        return true;
    }

    const QStringList clauses = trimmed.split(QRegularExpression(QStringLiteral("[\\s,]+")), Qt::SkipEmptyParts);
    if (clauses.isEmpty()) {
        return false;
    }

    for (const QString& clause : clauses) {
        if (clause.startsWith(QStringLiteral("^"))) {
            const SemverParts base = parseSemver(clause.mid(1));
            if (!base.valid) {
                return false;
            }
            if (compareSemver(version, clause.mid(1)) < 0) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
            if (base.major > 0 && cand.major != base.major) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
            if (base.major == 0 && cand.major != 0) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
            if (base.major == 0 && base.minor > 0 && cand.minor != base.minor) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
        } else if (clause.startsWith(QStringLiteral("~"))) {
            const SemverParts base = parseSemver(clause.mid(1));
            if (!base.valid) {
                return false;
            }
            if (compareSemver(version, clause.mid(1)) < 0 || cand.major != base.major || cand.minor != base.minor) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
        } else if (clause.startsWith(QStringLiteral(">="))) {
            const QString rhs = clause.mid(2);
            if (!parseSemver(rhs).valid) {
                return false;
            }
            if (compareSemver(version, rhs) < 0) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
        } else if (clause.startsWith(QStringLiteral("<="))) {
            const QString rhs = clause.mid(2);
            if (!parseSemver(rhs).valid) {
                return false;
            }
            if (compareSemver(version, rhs) > 0) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
        } else if (clause.startsWith(QStringLiteral(">"))) {
            const QString rhs = clause.mid(1);
            if (!parseSemver(rhs).valid) {
                return false;
            }
            if (compareSemver(version, rhs) <= 0) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
        } else if (clause.startsWith(QStringLiteral("<"))) {
            const QString rhs = clause.mid(1);
            if (!parseSemver(rhs).valid) {
                return false;
            }
            if (compareSemver(version, rhs) >= 0) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
        } else if (clause.startsWith(QStringLiteral("="))) {
            const QString rhs = clause.mid(1);
            if (!parseSemver(rhs).valid) {
                return false;
            }
            if (compareSemver(version, rhs) != 0) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
        } else {
            if (!parseSemver(clause).valid) {
                return false;
            }
            if (compareSemver(version, clause) != 0) {
                if (validConstraint) {
                    *validConstraint = true;
                }
                return false;
            }
        }
    }

    if (validConstraint) {
        *validConstraint = true;
    }
    return true;
}

QString AiStandardsPackManager::computePackFingerprint(const QJsonObject& normalizedManifest,
                                                       const QVector<AiStandardsPackAsset>& assets)
{
    QJsonObject canonical = normalizedManifest;
    canonical.remove(QStringLiteral("fingerprint_sha256"));
    QJsonArray assetDigests;
    QVector<AiStandardsPackAsset> sortedAssets = assets;
    std::sort(sortedAssets.begin(), sortedAssets.end(), [](const AiStandardsPackAsset& a, const AiStandardsPackAsset& b) {
        return a.relativePath < b.relativePath;
    });
    for (const AiStandardsPackAsset& a : sortedAssets) {
        QJsonObject ao;
        ao.insert(QStringLiteral("id"), a.id);
        ao.insert(QStringLiteral("path"), a.relativePath);
        ao.insert(QStringLiteral("sha256"), a.computedSha256);
        assetDigests.append(ao);
    }
    canonical.insert(QStringLiteral("_verified_assets"), assetDigests);
    const QByteArray payload = QJsonDocument(canonical).toJson(QJsonDocument::Compact);
    return sha256Hex(payload);
}

QString AiStandardsPackManager::computeSnapshotFingerprint(int generation, const QVector<AiStandardsPackDescriptor>& packs)
{
    QVector<AiStandardsPackDescriptor> sorted = packs;
    std::sort(sorted.begin(), sorted.end(), [](const AiStandardsPackDescriptor& a, const AiStandardsPackDescriptor& b) {
        return a.packId < b.packId;
    });
    QJsonArray arr;
    for (const AiStandardsPackDescriptor& d : sorted) {
        QJsonObject o;
        o.insert(QStringLiteral("pack_id"), d.packId);
        o.insert(QStringLiteral("version"), d.version);
        o.insert(QStringLiteral("fingerprint_sha256"), d.fingerprintSha256);
        arr.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("generation"), generation);
    root.insert(QStringLiteral("packs"), arr);
    return sha256Hex(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

AiStandardsPackValidationResult AiStandardsPackManager::validatePackDirectory(const QString& packDir)
{
    const QFileInfo dirInfo(packDir);
    if (!dirInfo.exists() || !dirInfo.isDir()) {
        return failValidation(AiStandardsPackErrorCode::InvalidRootOrLayout,
                              QStringLiteral("Pack directory does not exist: %1").arg(packDir));
    }
    const QString packCanonicalDir = AiFileBoundaryPolicy::realPath(dirInfo.absoluteFilePath());
    const QString manifestPath = QDir(packCanonicalDir).filePath(QStringLiteral("manifest.json"));
    QFile manifestFile(manifestPath);
    if (!manifestFile.exists()) {
        return failValidation(AiStandardsPackErrorCode::ManifestNotFound,
                              QStringLiteral("manifest.json missing in '%1'").arg(packCanonicalDir));
    }
    if (!manifestFile.open(QIODevice::ReadOnly)) {
        return failValidation(AiStandardsPackErrorCode::InvalidManifestJson,
                              QStringLiteral("Cannot open manifest.json: %1").arg(manifestFile.errorString()));
    }

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(manifestFile.readAll(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        return failValidation(AiStandardsPackErrorCode::InvalidManifestJson,
                              QStringLiteral("Invalid manifest.json: %1").arg(parseErr.errorString()));
    }

    const QJsonObject manifest = doc.object();
    const int schemaVersion = manifest.value(QStringLiteral("schema_version")).toInt(0);
    if (schemaVersion != kCurrentManifestSchemaVersion) {
        return failValidation(
            AiStandardsPackErrorCode::SchemaVersionUnsupported,
            QStringLiteral("Unsupported manifest schema_version=%1 (expected %2)")
                .arg(schemaVersion)
                .arg(kCurrentManifestSchemaVersion),
            QStringLiteral("schema_version"));
    }

    QString offending;
    QString execReason;
    if (!scanJsonForExecutableParams(manifest, QStringLiteral("manifest"), &offending, &execReason)) {
        return failValidation(AiStandardsPackErrorCode::ExecutableParameterForbidden, execReason, offending);
    }

    const QString packId = manifest.value(QStringLiteral("pack_id")).toString().trimmed();
    const QString version = manifest.value(QStringLiteral("version")).toString().trimmed();
    if (!isSafeIdentifier(packId) || !isValidSemver(version)) {
        return failValidation(
            AiStandardsPackErrorCode::InvalidPackIdentity,
            QStringLiteral("Invalid pack_id ('%1') or version ('%2')").arg(packId, version),
            QStringLiteral("pack_id"));
    }

    if (!manifest.contains(QStringLiteral("assets")) || !manifest.value(QStringLiteral("assets")).isArray()) {
        return failValidation(AiStandardsPackErrorCode::MissingAsset,
                              QStringLiteral("Manifest must declare 'assets' array"),
                              QStringLiteral("assets"));
    }

    QVector<AiStandardsPackAsset> parsedAssets;
    const QJsonArray assetsArr = manifest.value(QStringLiteral("assets")).toArray();
    for (int i = 0; i < assetsArr.size(); ++i) {
        const QJsonValue v = assetsArr.at(i);
        if (!v.isObject()) {
            return failValidation(AiStandardsPackErrorCode::InvalidManifestJson,
                                  QStringLiteral("Asset entry #%1 must be an object").arg(i),
                                  QStringLiteral("assets[%1]").arg(i));
        }
        const QJsonObject ao = v.toObject();
        const QString assetId = ao.value(QStringLiteral("id")).toString().trimmed();
        const QString relPath = QDir::cleanPath(ao.value(QStringLiteral("path")).toString().trimmed()).replace(QLatin1Char('\\'), QLatin1Char('/'));
        const QString declaredSha = ao.value(QStringLiteral("sha256")).toString().trimmed().toLower();
        const QString kind = ao.value(QStringLiteral("kind")).toString().trimmed();

        if (relPath.isEmpty() || QFileInfo(relPath).isAbsolute() || relPath.startsWith(QStringLiteral(".."))
            || relPath.contains(QStringLiteral("/../")) || isForbiddenAssetExtension(relPath)) {
            return failValidation(
                isForbiddenAssetExtension(relPath) ? AiStandardsPackErrorCode::ExecutableParameterForbidden
                                                   : AiStandardsPackErrorCode::InvalidAssetPath,
                QStringLiteral("Unsafe or executable asset path '%1'").arg(relPath),
                QStringLiteral("assets[%1].path").arg(i));
        }
        if (!isValidSha256Hex(declaredSha)) {
            return failValidation(AiStandardsPackErrorCode::AssetChecksumMismatch,
                                  QStringLiteral("Invalid SHA-256 checksum format for asset '%1'").arg(relPath),
                                  QStringLiteral("assets[%1].sha256").arg(i));
        }

        const QString candidatePath = QDir(packCanonicalDir).filePath(relPath);
        const QFileInfo assetInfo(candidatePath);
        if (!assetInfo.exists() || !assetInfo.isFile()) {
            return failValidation(AiStandardsPackErrorCode::MissingAsset,
                                  QStringLiteral("Missing declared asset '%1' in pack '%2@%3'").arg(relPath, packId, version),
                                  QStringLiteral("assets[%1].path").arg(i));
        }
        const QString assetCanonical = AiFileBoundaryPolicy::realPath(assetInfo.absoluteFilePath());
        if (!isWithinDirectory(packCanonicalDir, assetCanonical)) {
            return failValidation(AiStandardsPackErrorCode::InvalidAssetPath,
                                  QStringLiteral("Asset path escapes pack directory: '%1'").arg(relPath),
                                  QStringLiteral("assets[%1].path").arg(i));
        }

        qint64 assetSize = 0;
        QString readErr;
        const QString actualSha = sha256File(assetCanonical, &assetSize, &readErr);
        if (actualSha.isEmpty()) {
            return failValidation(AiStandardsPackErrorCode::MissingAsset, readErr, QStringLiteral("assets[%1].path").arg(i));
        }
        if (actualSha != declaredSha) {
            return failValidation(
                AiStandardsPackErrorCode::AssetChecksumMismatch,
                QStringLiteral("SHA-256 mismatch for asset '%1': declared %2, actual %3").arg(relPath, declaredSha, actualSha),
                QStringLiteral("assets[%1].sha256").arg(i));
        }

        if (relPath.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
            QFile af(assetCanonical);
            if (af.open(QIODevice::ReadOnly)) {
                QJsonParseError aErr;
                const QJsonDocument aDoc = QJsonDocument::fromJson(af.readAll(), &aErr);
                if (aErr.error != QJsonParseError::NoError) {
                    return failValidation(
                        AiStandardsPackErrorCode::InvalidManifestJson,
                        QStringLiteral("JSON asset '%1' failed to parse: %2").arg(relPath, aErr.errorString()),
                        QStringLiteral("assets[%1].path").arg(i));
                }
                const QJsonValue rootVal = aDoc.isObject() ? QJsonValue(aDoc.object()) : QJsonValue(aDoc.array());
                if (!scanJsonForExecutableParams(rootVal, relPath, &offending, &execReason)) {
                    return failValidation(AiStandardsPackErrorCode::ExecutableParameterForbidden, execReason, offending);
                }
            }
        }

        AiStandardsPackAsset item;
        item.id = assetId.isEmpty() ? relPath : assetId;
        item.relativePath = relPath;
        item.absolutePath = assetCanonical;
        item.kind = kind;
        item.declaredSha256 = declaredSha;
        item.computedSha256 = actualSha;
        item.sizeBytes = assetSize;
        parsedAssets.append(item);
    }

    QVector<AiStandardsPackDependency> deps;
    if (manifest.contains(QStringLiteral("dependencies"))) {
        if (!manifest.value(QStringLiteral("dependencies")).isArray()) {
            return failValidation(AiStandardsPackErrorCode::InvalidManifestJson,
                                  QStringLiteral("'dependencies' must be an array"),
                                  QStringLiteral("dependencies"));
        }
        const QJsonArray depsArr = manifest.value(QStringLiteral("dependencies")).toArray();
        for (int i = 0; i < depsArr.size(); ++i) {
            const QJsonObject depObj = depsArr.at(i).toObject();
            const QString depId = depObj.value(QStringLiteral("pack_id")).toString().trimmed();
            QString depConstraint = depObj.value(QStringLiteral("version_range")).toString().trimmed();
            if (depConstraint.isEmpty()) {
                depConstraint = depObj.value(QStringLiteral("version")).toString().trimmed();
            }
            bool validConstraint = false;
            matchesVersionConstraint(QStringLiteral("1.0.0"), depConstraint, &validConstraint);
            if (!isSafeIdentifier(depId) || !validConstraint) {
                return failValidation(
                    AiStandardsPackErrorCode::InvalidManifestJson,
                    QStringLiteral("Invalid dependency declaration #%1 ('%2' -> '%3')").arg(i).arg(depId, depConstraint),
                    QStringLiteral("dependencies[%1]").arg(i));
            }
            deps.append(AiStandardsPackDependency{depId, depConstraint});
        }
    }

    const QString computedFingerprint = computePackFingerprint(manifest, parsedAssets);
    const QString declaredFingerprint = manifest.value(QStringLiteral("fingerprint_sha256")).toString().trimmed().toLower();
    if (!declaredFingerprint.isEmpty()) {
        if (!isValidSha256Hex(declaredFingerprint) || declaredFingerprint != computedFingerprint) {
            return failValidation(
                AiStandardsPackErrorCode::FingerprintMismatch,
                QStringLiteral("Pack fingerprint mismatch: declared %1, computed %2")
                    .arg(declaredFingerprint, computedFingerprint),
                QStringLiteral("fingerprint_sha256"));
        }
    }

    AiStandardsPackValidationResult res;
    res.ok = true;
    res.errorCode = AiStandardsPackErrorCode::None;
    res.descriptor.schemaVersion = schemaVersion;
    res.descriptor.packId = packId;
    res.descriptor.version = version;
    res.descriptor.name = manifest.value(QStringLiteral("name")).toString();
    res.descriptor.region = manifest.value(QStringLiteral("region")).toString();
    res.descriptor.manifestPath = QDir(packCanonicalDir).filePath(QStringLiteral("manifest.json"));
    res.descriptor.packRootDir = packCanonicalDir;
    res.descriptor.fingerprintSha256 = computedFingerprint;
    res.descriptor.dependencies = deps;
    res.descriptor.assets = parsedAssets;
    res.descriptor.localSources = manifest.value(QStringLiteral("local_sources")).toArray();
    res.descriptor.rawManifest = manifest;
    return res;
}

QVector<AiStandardsPackDescriptor> AiStandardsPackManager::listCatalogPacks(QStringList* errors) const
{
    QVector<AiStandardsPackDescriptor> result;
    const QDir root(packsRoot());
    if (!root.exists()) {
        return result;
    }

    const QFileInfoList packDirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& packDirInfo : packDirs) {
        const QDir verRoot(packDirInfo.absoluteFilePath());
        const QFileInfoList verDirs = verRoot.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo& verDirInfo : verDirs) {
            const AiStandardsPackValidationResult vr = validatePackDirectory(verDirInfo.absoluteFilePath());
            if (!vr.ok) {
                if (errors) {
                    errors->append(QStringLiteral("%1: %2").arg(vr.errorCodeString, vr.errorMessage));
                }
                continue;
            }
            if (vr.descriptor.packId != packDirInfo.fileName() || vr.descriptor.version != verDirInfo.fileName()) {
                if (errors) {
                    errors->append(QStringLiteral("layout_mismatch: directory %1/%2 != %3/%4")
                                       .arg(packDirInfo.fileName(), verDirInfo.fileName(),
                                            vr.descriptor.packId, vr.descriptor.version));
                }
                continue;
            }
            result.append(vr.descriptor);
        }
    }

    std::sort(result.begin(), result.end(), [](const AiStandardsPackDescriptor& a, const AiStandardsPackDescriptor& b) {
        if (a.packId != b.packId) {
            return a.packId < b.packId;
        }
        return compareSemver(a.version, b.version) > 0;
    });
    return result;
}

AiStandardsUpdateStageResult AiStandardsPackManager::resolvePackSet(const QVector<AiStandardsPackSelection>& roots) const
{
    if (roots.isEmpty()) {
        return failStage(AiStandardsPackErrorCode::InvalidRootOrLayout, QStringLiteral("No root packs requested"));
    }

    // Load all pack directories under packs/ (preserving validation errors so broken assets fail cleanly)
    QMap<QString, QMap<QString, AiStandardsPackDescriptor>> catalog;
    const QDir pRoot(packsRoot());
    if (!pRoot.exists()) {
        return failStage(AiStandardsPackErrorCode::InvalidRootOrLayout,
                         QStringLiteral("Packs repository root does not exist: %1").arg(packsRoot()));
    }

    for (const AiStandardsPackSelection& sel : roots) {
        const QString explicitDir = QDir(packsRoot()).filePath(sel.packId + QLatin1Char('/') + sel.version);
        if (!sel.version.isEmpty() && QFileInfo::exists(explicitDir)) {
            const AiStandardsPackValidationResult vr = validatePackDirectory(explicitDir);
            if (!vr.ok) {
                return failStage(vr.errorCode, vr.errorMessage);
            }
            catalog[vr.descriptor.packId].insert(vr.descriptor.version, vr.descriptor);
        }
    }

    QStringList scanErrors;
    const QVector<AiStandardsPackDescriptor> allValid = listCatalogPacks(&scanErrors);
    for (const AiStandardsPackDescriptor& d : allValid) {
        catalog[d.packId].insert(d.version, d);
    }

    // Also validate any pack directory referenced by a requested pack even if scan skipped an invalid version
    auto validateCandidate = [&](const QString& packId, const QString& version, AiStandardsPackDescriptor* outDesc) -> AiStandardsPackValidationResult {
        const QString dirPath = QDir(packsRoot()).filePath(packId + QLatin1Char('/') + version);
        const AiStandardsPackValidationResult vr = validatePackDirectory(dirPath);
        if (vr.ok && outDesc) {
            *outDesc = vr.descriptor;
        }
        return vr;
    };

    QMap<QString, AiStandardsPackDescriptor> chosen;
    QMap<QString, QStringList> requiredConstraints;
    QSet<QString> expandingStack;

    std::function<bool(const QString&, const QString&, const QString&, AiStandardsPackErrorCode*, QString*)> visitPack;
    visitPack = [&](const QString& packId,
                    const QString& exactVersion,
                    const QString& constraint,
                    AiStandardsPackErrorCode* outCode,
                    QString* outErr) -> bool {
        if (expandingStack.contains(packId)) {
            *outCode = AiStandardsPackErrorCode::DependencyConflict;
            *outErr = QStringLiteral("Cyclic dependency detected involving pack '%1'").arg(packId);
            return false;
        }

        if (!constraint.isEmpty()) {
            requiredConstraints[packId].append(constraint);
        }
        if (!exactVersion.isEmpty()) {
            requiredConstraints[packId].append(QStringLiteral("=") + exactVersion);
        }

        if (chosen.contains(packId)) {
            const QString pickedVer = chosen.value(packId).version;
            for (const QString& c : requiredConstraints.value(packId)) {
                if (!matchesVersionConstraint(pickedVer, c)) {
                    *outCode = AiStandardsPackErrorCode::DependencyConflict;
                    *outErr = QStringLiteral("Dependency conflict for pack '%1': selected '%2' violates constraint '%3'")
                                  .arg(packId, pickedVer, c);
                    return false;
                }
            }
            return true;
        }

        const QDir idDir(QDir(packsRoot()).filePath(packId));
        if (!idDir.exists()) {
            *outCode = AiStandardsPackErrorCode::MissingDependency;
            *outErr = QStringLiteral("Missing pack '%1' in '%2'").arg(packId, packsRoot());
            return false;
        }

        QVector<AiStandardsPackDescriptor> candidates;
        if (!exactVersion.isEmpty()) {
            const QString targetDir = idDir.filePath(exactVersion);
            if (!QFileInfo::exists(targetDir)) {
                *outCode = AiStandardsPackErrorCode::MissingDependency;
                *outErr = QStringLiteral("Missing pack version '%1@%2'").arg(packId, exactVersion);
                return false;
            }
            AiStandardsPackDescriptor d;
            const AiStandardsPackValidationResult vr = validateCandidate(packId, exactVersion, &d);
            if (!vr.ok) {
                *outCode = vr.errorCode;
                *outErr = vr.errorMessage;
                return false;
            }
            candidates.append(d);
        } else {
            const QFileInfoList verDirs = idDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
            for (const QFileInfo& vInfo : verDirs) {
                const QString verName = vInfo.fileName();
                bool allMatch = true;
                for (const QString& c : requiredConstraints.value(packId)) {
                    if (!matchesVersionConstraint(verName, c)) {
                        allMatch = false;
                        break;
                    }
                }
                if (!allMatch) {
                    continue;
                }
                AiStandardsPackDescriptor d;
                const AiStandardsPackValidationResult vr = validatePackDirectory(vInfo.absoluteFilePath());
                if (!vr.ok) {
                    *outCode = vr.errorCode;
                    *outErr = vr.errorMessage;
                    return false;
                }
                candidates.append(vr.descriptor);
            }
        }

        if (candidates.isEmpty()) {
            *outCode = requiredConstraints.value(packId).size() > 1
                ? AiStandardsPackErrorCode::DependencyConflict
                : AiStandardsPackErrorCode::MissingDependency;
            *outErr = QStringLiteral("No valid version of pack '%1' satisfies constraints [%2]")
                          .arg(packId, requiredConstraints.value(packId).join(QStringLiteral(", ")));
            return false;
        }

        std::sort(candidates.begin(), candidates.end(), [](const AiStandardsPackDescriptor& a, const AiStandardsPackDescriptor& b) {
            return compareSemver(a.version, b.version) > 0;
        });

        AiStandardsPackDescriptor picked;
        bool pickedFound = false;
        for (const AiStandardsPackDescriptor& cand : candidates) {
            bool okAll = true;
            for (const QString& c : requiredConstraints.value(packId)) {
                if (!matchesVersionConstraint(cand.version, c)) {
                    okAll = false;
                    break;
                }
            }
            if (okAll) {
                picked = cand;
                pickedFound = true;
                break;
            }
        }
        if (!pickedFound) {
            *outCode = AiStandardsPackErrorCode::DependencyConflict;
            *outErr = QStringLiteral("Conflicting version constraints for pack '%1': [%2]")
                          .arg(packId, requiredConstraints.value(packId).join(QStringLiteral(", ")));
            return false;
        }

        chosen.insert(packId, picked);
        expandingStack.insert(packId);
        for (const AiStandardsPackDependency& dep : picked.dependencies) {
            if (!visitPack(dep.packId, QString(), dep.versionConstraint, outCode, outErr)) {
                expandingStack.remove(packId);
                return false;
            }
        }
        expandingStack.remove(packId);
        return true;
    };

    for (const AiStandardsPackSelection& root : roots) {
        if (!isSafeIdentifier(root.packId)) {
            return failStage(AiStandardsPackErrorCode::InvalidPackIdentity,
                             QStringLiteral("Invalid root pack_id '%1'").arg(root.packId));
        }
        AiStandardsPackErrorCode errCode = AiStandardsPackErrorCode::None;
        QString errMsg;
        if (!visitPack(root.packId, root.version, QString(), &errCode, &errMsg)) {
            return failStage(errCode, errMsg);
        }
    }

    QVector<AiStandardsPackDescriptor> resolved;
    for (auto it = chosen.constBegin(); it != chosen.constEnd(); ++it) {
        resolved.append(it.value());
    }

    AiStandardsUpdateStageResult okRes;
    okRes.ok = true;
    okRes.resolvedPacks = resolved;
    okRes.pendingSnapshotFingerprint = computeSnapshotFingerprint(1, resolved);
    return okRes;
}

bool AiStandardsPackManager::writeJsonAtomic(const QString& filePath, const QJsonObject& obj, QString* errorMessage)
{
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QSaveFile save(filePath);
    if (!save.open(QIODevice::WriteOnly)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Cannot open '%1' for atomic write: %2").arg(filePath, save.errorString());
        }
        return false;
    }
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (save.write(bytes) != bytes.size()) {
        save.cancelWriting();
        if (errorMessage) {
            *errorMessage = QStringLiteral("Failed writing '%1': %2").arg(filePath, save.errorString());
        }
        return false;
    }
    if (!AiFileBoundaryPolicy::commitChecked(save)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Failed committing '%1': %2").arg(filePath, save.errorString());
        }
        return false;
    }
    return true;
}

QJsonObject AiStandardsPackManager::snapshotPayloadJson(int generation,
                                                        const QString& snapshotId,
                                                        const QString& createdAtUtc,
                                                        const QString& snapshotFingerprint,
                                                        const QVector<AiStandardsPackDescriptor>& packs)
{
    QJsonArray packsArr;
    for (const AiStandardsPackDescriptor& d : packs) {
        QJsonObject po;
        po.insert(QStringLiteral("pack_id"), d.packId);
        po.insert(QStringLiteral("version"), d.version);
        po.insert(QStringLiteral("fingerprint_sha256"), d.fingerprintSha256);
        packsArr.append(po);
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("schema_version"), kCurrentManifestSchemaVersion);
    obj.insert(QStringLiteral("generation"), generation);
    obj.insert(QStringLiteral("snapshot_id"), snapshotId);
    obj.insert(QStringLiteral("created_at_utc"), createdAtUtc);
    obj.insert(QStringLiteral("snapshot_fingerprint_sha256"), snapshotFingerprint);
    obj.insert(QStringLiteral("packs"), packsArr);
    return obj;
}

AiStandardsUpdateStageResult AiStandardsPackManager::activateInitialSnapshot(const QVector<AiStandardsPackSelection>& roots) const
{
    const AiStandardsUpdateStageResult resolved = resolvePackSet(roots);
    if (!resolved.ok) {
        return resolved;
    }

    const int generation = 1;
    const QString fp = computeSnapshotFingerprint(generation, resolved.resolvedPacks);
    const QJsonObject payload = snapshotPayloadJson(
        generation,
        QUuid::createUuid().toString(QUuid::WithoutBraces),
        QDateTime::currentDateTimeUtc().toString(Qt::ISODate),
        fp,
        resolved.resolvedPacks);

    QString writeErr;
    if (!writeJsonAtomic(activeSnapshotPath(), payload, &writeErr)) {
        return failStage(AiStandardsPackErrorCode::InvalidRootOrLayout, writeErr);
    }

    AiStandardsUpdateStageResult out = resolved;
    out.stagedForNextLaunch = false;
    out.pendingSnapshotFingerprint = fp;
    return out;
}

AiStandardsUpdateStageResult AiStandardsPackManager::stageUpdateBetweenLaunches(const QVector<AiStandardsPackSelection>& roots) const
{
    const AiStandardsUpdateStageResult resolved = resolvePackSet(roots);
    if (!resolved.ok) {
        return resolved;
    }

    int nextGeneration = 1;
    const AiStandardsSnapshotLoadResult current = openRuntimeSnapshot();
    if (current.ok) {
        nextGeneration = current.snapshot.generation() + 1;
    }

    const QString fp = computeSnapshotFingerprint(nextGeneration, resolved.resolvedPacks);
    QJsonObject payload = snapshotPayloadJson(
        nextGeneration,
        QUuid::createUuid().toString(QUuid::WithoutBraces),
        QDateTime::currentDateTimeUtc().toString(Qt::ISODate),
        fp,
        resolved.resolvedPacks);
    payload.insert(QStringLiteral("requires_restart"), true);

    QString writeErr;
    if (!writeJsonAtomic(pendingUpdatePath(), payload, &writeErr)) {
        return failStage(AiStandardsPackErrorCode::InvalidRootOrLayout, writeErr);
    }

    // Active snapshot on disk MUST NOT be modified while processes are running.
    AiStandardsUpdateStageResult out = resolved;
    out.stagedForNextLaunch = true;
    out.pendingSnapshotFingerprint = fp;
    return out;
}

bool AiStandardsPackManager::hasPendingUpdate() const
{
    return QFileInfo::exists(pendingUpdatePath());
}

AiStandardsSnapshotLoadResult AiStandardsPackManager::applyPendingUpdateAtStartup() const
{
    const QString pendingPath = pendingUpdatePath();
    QFile f(pendingPath);
    if (!f.exists()) {
        return openRuntimeSnapshot();
    }
    if (!f.open(QIODevice::ReadOnly)) {
        return failSnapshot(AiStandardsPackErrorCode::InvalidManifestJson,
                            QStringLiteral("Cannot open pending_update.json: %1").arg(f.errorString()));
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    f.close();
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return failSnapshot(AiStandardsPackErrorCode::InvalidManifestJson,
                            QStringLiteral("Invalid pending_update.json: %1").arg(err.errorString()));
    }

    const QJsonObject pendingObj = doc.object();
    const AiStandardsSnapshotLoadResult validated = buildSnapshotFromJson(pendingObj);
    if (!validated.ok) {
        return validated;
    }

    QJsonObject activeObj = pendingObj;
    activeObj.remove(QStringLiteral("requires_restart"));
    QString writeErr;
    if (!writeJsonAtomic(activeSnapshotPath(), activeObj, &writeErr)) {
        return failSnapshot(AiStandardsPackErrorCode::InvalidRootOrLayout, writeErr);
    }
    QFile::remove(pendingPath);
    return validated;
}

AiStandardsSnapshotLoadResult AiStandardsPackManager::openRuntimeSnapshot() const
{
    const QString activePath = activeSnapshotPath();
    QFile f(activePath);
    if (!f.exists()) {
        return failSnapshot(AiStandardsPackErrorCode::ManifestNotFound,
                            QStringLiteral("No active_snapshot.json found at '%1'").arg(activePath));
    }
    if (!f.open(QIODevice::ReadOnly)) {
        return failSnapshot(AiStandardsPackErrorCode::InvalidManifestJson,
                            QStringLiteral("Cannot read active_snapshot.json: %1").arg(f.errorString()));
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return failSnapshot(AiStandardsPackErrorCode::InvalidManifestJson,
                            QStringLiteral("Invalid active_snapshot.json: %1").arg(err.errorString()));
    }
    return buildSnapshotFromJson(doc.object());
}

AiStandardsSnapshotLoadResult AiStandardsPackManager::buildSnapshotFromJson(const QJsonObject& obj) const
{
    const int schemaVer = obj.value(QStringLiteral("schema_version")).toInt(0);
    if (schemaVer != kCurrentManifestSchemaVersion) {
        return failSnapshot(AiStandardsPackErrorCode::SchemaVersionUnsupported,
                            QStringLiteral("Unsupported snapshot schema_version=%1").arg(schemaVer));
    }

    const int generation = obj.value(QStringLiteral("generation")).toInt(0);
    const QString snapshotId = obj.value(QStringLiteral("snapshot_id")).toString();
    const QString createdAtUtc = obj.value(QStringLiteral("created_at_utc")).toString();
    const QString expectedFp = obj.value(QStringLiteral("snapshot_fingerprint_sha256")).toString().trimmed().toLower();
    const QJsonArray packsArr = obj.value(QStringLiteral("packs")).toArray();

    QVector<AiStandardsPackDescriptor> descriptors;
    QMap<QString, QByteArray> pinnedAssets;
    for (int i = 0; i < packsArr.size(); ++i) {
        const QJsonObject po = packsArr.at(i).toObject();
        const QString packId = po.value(QStringLiteral("pack_id")).toString().trimmed();
        const QString version = po.value(QStringLiteral("version")).toString().trimmed();
        const QString expectedPackFp = po.value(QStringLiteral("fingerprint_sha256")).toString().trimmed().toLower();

        if (!isSafeIdentifier(packId) || !isValidSemver(version)) {
            return failSnapshot(AiStandardsPackErrorCode::InvalidPackIdentity,
                                QStringLiteral("Invalid pack entry in snapshot: '%1@%2'").arg(packId, version));
        }

        const QString packDir = QDir(packsRoot()).filePath(packId + QLatin1Char('/') + version);
        const AiStandardsPackValidationResult vr = validatePackDirectory(packDir);
        if (!vr.ok) {
            return failSnapshot(vr.errorCode, vr.errorMessage);
        }
        if (vr.descriptor.packId != packId || vr.descriptor.version != version) {
            return failSnapshot(AiStandardsPackErrorCode::InvalidPackIdentity,
                                QStringLiteral("Snapshot pack identity mismatch for '%1@%2'").arg(packId, version));
        }
        if (!expectedPackFp.isEmpty() && vr.descriptor.fingerprintSha256 != expectedPackFp) {
            return failSnapshot(AiStandardsPackErrorCode::FingerprintMismatch,
                                QStringLiteral("Pack '%1@%2' fingerprint mismatch vs pinned snapshot")
                                    .arg(packId, version));
        }

        for (const AiStandardsPackAsset& asset : vr.descriptor.assets) {
            QFile af(asset.absolutePath);
            if (!af.open(QIODevice::ReadOnly)) {
                return failSnapshot(AiStandardsPackErrorCode::MissingAsset,
                                    QStringLiteral("Failed reading pinned asset '%1': %2").arg(asset.absolutePath, af.errorString()));
            }
            const QByteArray bytes = af.readAll();
            if (sha256Hex(bytes) != asset.computedSha256) {
                return failSnapshot(AiStandardsPackErrorCode::AssetChecksumMismatch,
                                    QStringLiteral("Pinned asset '%1' changed on disk during snapshot load").arg(asset.relativePath));
            }
            pinnedAssets.insert(pinnedAssetKey(packId, asset.id), bytes);
            pinnedAssets.insert(pinnedAssetKey(packId, asset.relativePath), bytes);
        }

        descriptors.append(vr.descriptor);
    }

    const QString computedSnapshotFp = computeSnapshotFingerprint(generation, descriptors);
    if (!expectedFp.isEmpty() && computedSnapshotFp != expectedFp) {
        return failSnapshot(AiStandardsPackErrorCode::FingerprintMismatch,
                            QStringLiteral("Snapshot fingerprint mismatch: expected %1, computed %2")
                                .arg(expectedFp, computedSnapshotFp));
    }

    AiStandardsPackSnapshot snap;
    snap.m_valid = true;
    snap.m_generation = generation;
    snap.m_snapshotId = snapshotId;
    snap.m_fingerprintSha256 = computedSnapshotFp;
    snap.m_createdAtUtc = createdAtUtc;
    snap.m_packs = descriptors;
    snap.m_pinnedAssetCache = pinnedAssets;

    AiStandardsSnapshotLoadResult out;
    out.ok = true;
    out.snapshot = snap;
    return out;
}
