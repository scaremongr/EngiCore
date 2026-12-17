#include "intl/AiProfileSdkKit.h"
#include "intl/AiDrawingProfile.h"
#include "intl/AiRegionalRuleProvider.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QSet>

namespace {

bool writeAssetFile(const QString& filePath, const QByteArray& bytes, QString* shaOut, QString* errOut)
{
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) {
            *errOut = QStringLiteral("Cannot write asset '%1': %2").arg(filePath, f.errorString());
        }
        return false;
    }
    if (f.write(bytes) != bytes.size()) {
        if (errOut) {
            *errOut = QStringLiteral("Failed writing full asset '%1'").arg(filePath);
        }
        return false;
    }
    f.close();
    if (shaOut) {
        *shaOut = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    }
    return true;
}

QJsonObject readJsonObjectFile(const QString& filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QJsonDocument::fromJson(f.readAll()).object();
}

QStringList diffTopLevelKeys(const QJsonObject& a, const QJsonObject& b)
{
    QSet<QString> keys;
    for (auto it = a.constBegin(); it != a.constEnd(); ++it) keys.insert(it.key());
    for (auto it = b.constBegin(); it != b.constEnd(); ++it) keys.insert(it.key());
    QStringList changed;
    for (const QString& k : keys) {
        if (a.value(k) != b.value(k)) {
            changed.append(k);
        }
    }
    changed.sort();
    return changed;
}

QJsonObject makeAssetEntry(const QString& id, const QString& relPath, const QString& kind, const QString& sha256)
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("path"), relPath},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("sha256"), sha256}
    };
}

} // namespace

QJsonObject AiProfileScaffoldResult::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("pack_dir"), packDir);
    o.insert(QStringLiteral("fingerprint_sha256"), fingerprintSha256);
    o.insert(QStringLiteral("validation"), validation.toJson());
    o.insert(QStringLiteral("error_message"), errorMessage);
    return o;
}

QJsonObject AiPackEditionDiff::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("pack_id"), packId);
    o.insert(QStringLiteral("from_version"), fromVersion);
    o.insert(QStringLiteral("to_version"), toVersion);
    o.insert(QStringLiteral("added_assets"), QJsonArray::fromStringList(addedAssets));
    o.insert(QStringLiteral("removed_assets"), QJsonArray::fromStringList(removedAssets));
    o.insert(QStringLiteral("modified_assets"), QJsonArray::fromStringList(modifiedAssets));
    o.insert(QStringLiteral("changed_drawing_fields"), QJsonArray::fromStringList(changedDrawingFields));
    o.insert(QStringLiteral("changed_rule_fields"), QJsonArray::fromStringList(changedRuleFields));
    o.insert(QStringLiteral("error_message"), errorMessage);
    return o;
}

AiProfileScaffoldResult AiProfileSdkKit::scaffoldProfilePack(const QString& repoRoot,
                                                               const AiProfileScaffoldRequest& req)
{
    AiProfileScaffoldResult out;
    const QString packId = req.packId.trimmed();
    const QString version = req.version.trimmed();
    if (packId.isEmpty() || !AiStandardsPackManager::isValidSemver(version)) {
        out.errorMessage = QStringLiteral("Invalid pack_id ('%1') or version ('%2')").arg(packId, version);
        return out;
    }

    const QString packDir = QDir(repoRoot).filePath(QStringLiteral("packs/%1/%2").arg(packId, version));

    // 1. Drawing profile JSON asset
    QJsonObject drawingObj = AiDrawingStandardProfile::gostSpdsDefault().toJson();
    drawingObj.insert(QStringLiteral("profile_id"), QStringLiteral("%1_%2").arg(packId, version));
    if (!req.organizationName.trimmed().isEmpty()) {
        drawingObj.insert(QStringLiteral("organization_name"), req.organizationName.trimmed());
    }
    for (auto it = req.drawingProfileJson.constBegin(); it != req.drawingProfileJson.constEnd(); ++it) {
        drawingObj.insert(it.key(), it.value());
    }

    // 2. Declarative audit rules JSON asset
    const AiAuditRuleProfile neutral = AiAuditRuleProfile::neutralDefault();
    QJsonObject rulesObj{
        {QStringLiteral("profile_id"), QStringLiteral("%1_rules").arg(packId)},
        {QStringLiteral("max_booklet_file_size_mb"), neutral.maxBookletFileSizeMb},
        {QStringLiteral("require_iul_sheet"), neutral.requireIulSheet},
        {QStringLiteral("required_stamp_fields"), QJsonArray::fromStringList(neutral.requiredStampFields)},
        {QStringLiteral("boq_columns"), QJsonArray::fromStringList(neutral.boqColumns)},
        {QStringLiteral("mep_velocity_limits_ms"), QJsonObject{
            {QStringLiteral("water_pipe"), 2.0},
            {QStringLiteral("air_duct"), 8.0}
        }}
    };
    for (auto it = req.auditRulesJson.constBegin(); it != req.auditRulesJson.constEnd(); ++it) {
        rulesObj.insert(it.key(), it.value());
    }

    // 3. Minimal ASCII DXF template sheet
    const QByteArray dxfBytes("0\r\nSECTION\r\n2\r\nENTITIES\r\n0\r\nENDSEC\r\n0\r\nEOF\r\n");

    // 4. Second-market evaluation readiness metadata
    const QJsonObject marketEvalObj{
        {QStringLiteral("target_market"), req.targetMarket.trimmed().isEmpty() ? QStringLiteral("unspecified") : req.targetMarket.trimmed()},
        {QStringLiteral("unit_system"), req.unitSystem.trimmed().isEmpty() ? QStringLiteral("metric_iso") : req.unitSystem.trimmed()},
        {QStringLiteral("classification_system"), req.classificationSystem.trimmed()},
        {QStringLiteral("certified"), false},
        {QStringLiteral("pending_partner_checks"), QJsonArray{
            QStringLiteral("partner_template_signoff"),
            QStringLiteral("partner_norm_edition_review")
        }}
    };

    QString shaDrawing, shaRules, shaDxf, shaMarket, writeErr;
    if (!writeAssetFile(QDir(packDir).filePath(QStringLiteral("assets/drawing_profile.json")),
                        QJsonDocument(drawingObj).toJson(QJsonDocument::Indented), &shaDrawing, &writeErr)
        || !writeAssetFile(QDir(packDir).filePath(QStringLiteral("assets/audit_rules.json")),
                           QJsonDocument(rulesObj).toJson(QJsonDocument::Indented), &shaRules, &writeErr)
        || !writeAssetFile(QDir(packDir).filePath(QStringLiteral("assets/template_sheet.dxf")),
                           dxfBytes, &shaDxf, &writeErr)
        || !writeAssetFile(QDir(packDir).filePath(QStringLiteral("assets/market_evaluation.json")),
                           QJsonDocument(marketEvalObj).toJson(QJsonDocument::Indented), &shaMarket, &writeErr)) {
        out.errorMessage = writeErr;
        return out;
    }

    QJsonArray depsArr;
    for (const AiStandardsPackDependency& dep : req.dependencies) {
        depsArr.append(QJsonObject{
            {QStringLiteral("pack_id"), dep.packId},
            {QStringLiteral("version_range"), dep.versionConstraint}
        });
    }

    const QJsonObject manifest{
        {QStringLiteral("schema_version"), AiStandardsPackManager::kCurrentManifestSchemaVersion},
        {QStringLiteral("pack_id"), packId},
        {QStringLiteral("version"), version},
        {QStringLiteral("name"), req.displayName.trimmed().isEmpty() ? packId : req.displayName.trimmed()},
        {QStringLiteral("region"), req.targetMarket.trimmed()},
        {QStringLiteral("dependencies"), depsArr},
        {QStringLiteral("assets"), QJsonArray{
            makeAssetEntry(QStringLiteral("drawing_profile"), QStringLiteral("assets/drawing_profile.json"), QStringLiteral("cad_standards"), shaDrawing),
            makeAssetEntry(QStringLiteral("audit_rules"), QStringLiteral("assets/audit_rules.json"), QStringLiteral("norms"), shaRules),
            makeAssetEntry(QStringLiteral("template_sheet"), QStringLiteral("assets/template_sheet.dxf"), QStringLiteral("templates"), shaDxf),
            makeAssetEntry(QStringLiteral("market_evaluation"), QStringLiteral("assets/market_evaluation.json"), QStringLiteral("glossary"), shaMarket)
        }}
    };

    if (!writeAssetFile(QDir(packDir).filePath(QStringLiteral("manifest.json")),
                        QJsonDocument(manifest).toJson(QJsonDocument::Indented), nullptr, &writeErr)) {
        out.errorMessage = writeErr;
        return out;
    }

    out.packDir = QDir(packDir).absolutePath();
    out.validation = AiStandardsPackManager::validatePackDirectory(packDir);
    out.ok = out.validation.ok;
    out.fingerprintSha256 = out.validation.descriptor.fingerprintSha256;
    out.errorMessage = out.validation.errorMessage;
    return out;
}

AiStandardsUpdateStageResult AiProfileSdkKit::checkPackConflicts(const QString& repoRoot,
                                                                 const QVector<AiStandardsPackSelection>& selections)
{
    AiStandardsPackManager mgr(repoRoot);
    return mgr.resolvePackSet(selections);
}

AiPackEditionDiff AiProfileSdkKit::diffPackEditions(const QString& repoRoot,
                                                    const QString& packId,
                                                    const QString& fromVersion,
                                                    const QString& toVersion)
{
    AiPackEditionDiff diff;
    diff.packId = packId;
    diff.fromVersion = fromVersion;
    diff.toVersion = toVersion;

    const QString fromDir = QDir(repoRoot).filePath(QStringLiteral("packs/%1/%2").arg(packId, fromVersion));
    const QString toDir = QDir(repoRoot).filePath(QStringLiteral("packs/%1/%2").arg(packId, toVersion));
    const AiStandardsPackValidationResult vFrom = AiStandardsPackManager::validatePackDirectory(fromDir);
    if (!vFrom.ok) {
        diff.errorMessage = vFrom.errorMessage;
        return diff;
    }
    const AiStandardsPackValidationResult vTo = AiStandardsPackManager::validatePackDirectory(toDir);
    if (!vTo.ok) {
        diff.errorMessage = vTo.errorMessage;
        return diff;
    }

    QMap<QString, QString> fromHashes, toHashes;
    for (const AiStandardsPackAsset& a : vFrom.descriptor.assets) {
        fromHashes.insert(a.relativePath, a.computedSha256);
    }
    for (const AiStandardsPackAsset& a : vTo.descriptor.assets) {
        toHashes.insert(a.relativePath, a.computedSha256);
    }

    for (auto it = toHashes.constBegin(); it != toHashes.constEnd(); ++it) {
        if (!fromHashes.contains(it.key())) {
            diff.addedAssets.append(it.key());
        } else if (fromHashes.value(it.key()) != it.value()) {
            diff.modifiedAssets.append(it.key());
        }
    }
    for (auto it = fromHashes.constBegin(); it != fromHashes.constEnd(); ++it) {
        if (!toHashes.contains(it.key())) {
            diff.removedAssets.append(it.key());
        }
    }

    const QJsonObject drawFrom = readJsonObjectFile(QDir(fromDir).filePath(QStringLiteral("assets/drawing_profile.json")));
    const QJsonObject drawTo = readJsonObjectFile(QDir(toDir).filePath(QStringLiteral("assets/drawing_profile.json")));
    diff.changedDrawingFields = diffTopLevelKeys(drawFrom, drawTo);

    const QJsonObject ruleFrom = readJsonObjectFile(QDir(fromDir).filePath(QStringLiteral("assets/audit_rules.json")));
    const QJsonObject ruleTo = readJsonObjectFile(QDir(toDir).filePath(QStringLiteral("assets/audit_rules.json")));
    diff.changedRuleFields = diffTopLevelKeys(ruleFrom, ruleTo);

    diff.ok = true;
    return diff;
}

AiStandardsSnapshotLoadResult AiProfileSdkKit::rollbackToLocalVersion(const QString& repoRoot,
                                                                      const QVector<AiStandardsPackSelection>& targetSelections)
{
    AiStandardsPackManager mgr(repoRoot);
    const AiStandardsUpdateStageResult staged = mgr.stageUpdateBetweenLaunches(targetSelections);
    if (!staged.ok) {
        AiStandardsSnapshotLoadResult fail;
        fail.ok = false;
        fail.errorCode = staged.errorCode;
        fail.errorCodeString = staged.errorCodeString;
        fail.errorMessage = staged.errorMessage;
        return fail;
    }
    return mgr.applyPendingUpdateAtStartup();
}
