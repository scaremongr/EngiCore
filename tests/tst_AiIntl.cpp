#include "AiAgentService.h"
#include "AiCadOfficeEngine.h"
#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "AiHostBridge.h"
#include "AiTestFixtures.h"
#include "AiToolAccessPolicy.h"
#include "AiWebTools.h"
#include "intl/AiComplexScriptEngine.h"
#include "intl/AiDrawingProfile.h"
#include "intl/AiLocalizationCatalog.h"
#include "intl/AiPilotProfileKit.h"
#include "intl/AiProfileSdkKit.h"
#include "intl/AiProfileSeparationGuard.h"
#include "intl/AiRegionalRuleProvider.h"
#include "intl/AiStandardsPackManager.h"
#include "intl/AiSymbolTemplateCatalog.h"
#include "intl/AiUnitCatalog.h"
#include "security/AiUnifiedPolicyEngine.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

class tst_AiIntl : public QObject
{
    Q_OBJECT

private slots:
    void testInt01UnitCatalogParityAmbiguityTemperaturesAndFractionalFeet();
    void testInt02StandardsPackSchemaValidationSnapshotsAndNoExec();
    void testInt03LanguageStandardsNormSourcesAndSec01ChannelIsolation();
    void testInt04GostSpdsProfileAliasesDwgAndDocxOrgSwitching();
    void testInt05LocalizationQtCsharpCodesBilingualRoutingNumbersAndOcr();
    void testInt06NeutralRulesPluggableRussianProviderAndProfileIsolation();
    void testInt07SymbolTemplateProviderRoleSwapImportValidationAndNoSilentFallback();
    void testInt08TwoInternalProfilesDeliverableSetAndNonCertificationManifest();
    void testInt09ComplexScriptsBidiCjkLegacyEncodingsFontFallbackAndDocxRoundtrip();
    void testInt10ProfileSdkScaffoldConflictDiffRollbackAndReproducibility();
    void testGlob01To05LayeredPromptToolFilteringHostContractAndIsoAsmeBridge();
    void testCadx03ParametricSymbolCatalogGostIsoAsmeAndDwgBridge();
};

void tst_AiIntl::testInt01UnitCatalogParityAmbiguityTemperaturesAndFractionalFeet()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    auto runCSharpConvert = [&](const QJsonObject &reqBody) -> QJsonObject {
        QJsonObject step = reqBody;
        step.insert(QStringLiteral("op"), QStringLiteral("convert_units"));
        const QJsonObject batchResp = AiDwgEngine::runDwgBatch(QJsonArray{step});
        if (!batchResp.value(QStringLiteral("ok")).toBool()) return batchResp;
        const QJsonArray results = batchResp.value(QStringLiteral("result")).toObject()
            .value(QStringLiteral("results")).toArray();
        if (results.isEmpty()) return QJsonObject{{QStringLiteral("ok"), false}};
        const QJsonObject stepRes = results.first().toObject();
        return stepRes.value(QStringLiteral("ok")).toBool()
            ? stepRes.value(QStringLiteral("result")).toObject()
            : stepRes;
    };

    // 1. Cross-language C++ vs C# control vectors (negative temps, area, volume, compound, mass, power)
    struct VectorCase {
        double value;
        QString fromUnit;
        QString toUnit;
        AiUnitProfile profile;
        double expected;
        double tol;
    };
    const QList<VectorCase> vectors = {
        {-40.0, QStringLiteral("degC"), QStringLiteral("degF"), AiUnitProfile::StrictUnambiguous, -40.0, 1e-6},
        {-20.0, QStringLiteral("degC"), QStringLiteral("degF"), AiUnitProfile::StrictUnambiguous, -4.0, 1e-6},
        {10.0, QStringLiteral("delta_C"), QStringLiteral("delta_F"), AiUnitProfile::StrictUnambiguous, 18.0, 1e-6},
        {100.0, QStringLiteral("sq_ft"), QStringLiteral("m2"), AiUnitProfile::StrictUnambiguous, 9.290304, 1e-6},
        {10.0, QStringLiteral("gal_us"), QStringLiteral("gal_uk"), AiUnitProfile::StrictUnambiguous, 8.326741846, 1e-6},
        {10.0, QStringLiteral("hp_metric"), QStringLiteral("W"), AiUnitProfile::StrictUnambiguous, 7354.9875, 1e-4},
        {10.0, QStringLiteral("hp_mech"), QStringLiteral("W"), AiUnitProfile::StrictUnambiguous, 7456.9987158, 1e-4},
        {10.0, QStringLiteral("hp_elec"), QStringLiteral("W"), AiUnitProfile::StrictUnambiguous, 7460.0, 1e-4},
        {2.0, QStringLiteral("ton_short"), QStringLiteral("kg"), AiUnitProfile::StrictUnambiguous, 1814.36948, 1e-5},
        {2.0, QStringLiteral("ton_long"), QStringLiteral("kg"), AiUnitProfile::StrictUnambiguous, 2032.0938176, 1e-5},
        {1.0, QStringLiteral("ton_refrig"), QStringLiteral("kW"), AiUnitProfile::StrictUnambiguous, 3.516852842, 1e-6},
        {1.0, QStringLiteral("kW_m2"), QStringLiteral("btu_h_ft2"), AiUnitProfile::StrictUnambiguous, 316.99833, 1e-4},
        {1.0, QStringLiteral("W_mK"), QStringLiteral("btu_h_ft_F"), AiUnitProfile::StrictUnambiguous, 0.5777893, 1e-5}
    };

    for (const VectorCase &vc : vectors) {
        const AiUnitConversionResult cppRes = AiUnitCatalog::convert(vc.value, vc.fromUnit, vc.toUnit, vc.profile);
        QVERIFY2(cppRes.ok, qPrintable(cppRes.error));
        QVERIFY2(qAbs(cppRes.value - vc.expected) <= vc.tol,
                 qPrintable(QStringLiteral("%1 -> %2: got %3 expected %4").arg(vc.fromUnit, vc.toUnit).arg(cppRes.value).arg(vc.expected)));

        const QJsonObject csRes = runCSharpConvert(QJsonObject{
            {QStringLiteral("value"), vc.value},
            {QStringLiteral("from_unit"), vc.fromUnit},
            {QStringLiteral("to_unit"), vc.toUnit},
            {QStringLiteral("profile"), AiUnitCatalog::profileName(vc.profile)}
        });
        QVERIFY2(csRes.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(csRes).toJson(QJsonDocument::Compact)));
        const double csVal = csRes.value(QStringLiteral("value")).toDouble();
        QVERIFY2(qAbs(csVal - cppRes.value) <= 1e-6,
                 qPrintable(QStringLiteral("C++/C# drift on %1 -> %2: %3 vs %4").arg(vc.fromUnit, vc.toUnit).arg(cppRes.value).arg(csVal)));
    }

    // 2. Absolute vs relative temperature mismatch & incompatible dimension refusal
    const AiUnitConversionResult tempMix = AiUnitCatalog::convert(10.0, QStringLiteral("delta_C"), QStringLiteral("degC"), AiUnitProfile::StrictUnambiguous);
    QCOMPARE(tempMix.ok, false);
    const QJsonObject csTempMix = runCSharpConvert(QJsonObject{
        {QStringLiteral("value"), 10.0}, {QStringLiteral("from_unit"), QStringLiteral("delta_C")}, {QStringLiteral("to_unit"), QStringLiteral("degC")}, {QStringLiteral("profile"), QStringLiteral("strict")}
    });
    QCOMPARE(csTempMix.value(QStringLiteral("ok")).toBool(), false);

    const AiUnitConversionResult badDim = AiUnitCatalog::convert(5.0, QStringLiteral("m"), QStringLiteral("kg"), AiUnitProfile::StrictUnambiguous);
    QCOMPARE(badDim.ok, false);

    const AiUnitConversionResult subZero = AiUnitCatalog::convert(-300.0, QStringLiteral("degC"), QStringLiteral("K"), AiUnitProfile::StrictUnambiguous);
    QCOMPARE(subZero.ok, false);

    // 3. Ambiguous units (hp, ton, gal, gpm, oz) & CAD Unitless trigger clarification in Strict mode,
    //    while explicit profiles resolve deterministically.
    for (const QString &amb : {QStringLiteral("hp"), QStringLiteral("ton"), QStringLiteral("gal"), QStringLiteral("gpm"), QStringLiteral("oz")}) {
        const AiUnitResolution sr = AiUnitCatalog::resolve(amb, AiUnitProfile::StrictUnambiguous);
        QCOMPARE(sr.ok, false);
        QCOMPARE(sr.ambiguous, true);
        QCOMPARE(sr.clarificationRequired, true);
        QVERIFY(sr.candidateIds.size() >= 2);
    }
    const AiUnitConversionResult hpMetric = AiUnitCatalog::convert(1.0, QStringLiteral("hp"), QStringLiteral("W"), AiUnitProfile::MetricIso);
    QVERIFY(hpMetric.ok);
    QCOMPARE(hpMetric.fromCanonicalId, QStringLiteral("hp_metric"));
    const AiUnitConversionResult hpUs = AiUnitCatalog::convert(1.0, QStringLiteral("hp"), QStringLiteral("W"), AiUnitProfile::ImperialUs);
    QVERIFY(hpUs.ok);
    QCOMPARE(hpUs.fromCanonicalId, QStringLiteral("hp_mech"));

    const AiUnitResolution cadUnitless = AiUnitCatalog::resolveCadInsUnits(QStringLiteral("Unitless"), AiUnitProfile::StrictUnambiguous);
    QCOMPARE(cadUnitless.ok, false);
    QCOMPARE(cadUnitless.clarificationRequired, true);

    const AiUnitResolution ifcMm = AiUnitCatalog::resolveIfcUnit(QStringLiteral("METRE"), QStringLiteral("MILLI"));
    QVERIFY(ifcMm.ok);
    QCOMPARE(ifcMm.canonicalId, QStringLiteral("mm"));

    // 4. Fractional feet-inches parity across C++, AiEngineeringTools tool, and C# UnitCatalog
    double m1 = 0.0;
    QVERIFY2(AiUnitCatalog::parseArchitecturalLength(QStringLiteral("10'-6 1/2\""), &m1, &err), qPrintable(err));
    QVERIFY(qAbs(m1 - 3.2131) < 1e-6);

    const QJsonObject csFt = runCSharpConvert(QJsonObject{
        {QStringLiteral("architectural_length"), QStringLiteral("10'-6 1/2\"")},
        {QStringLiteral("to_unit"), QStringLiteral("mm")}
    });
    QVERIFY2(csFt.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(csFt).toJson(QJsonDocument::Compact)));
    QVERIFY(qAbs(csFt.value(QStringLiteral("meters")).toDouble() - m1) < 1e-6);
    QVERIFY(qAbs(csFt.value(QStringLiteral("value")).toDouble() - 3213.1) < 1e-4);

    // Prefix case: the strict profile asks, IFC prefixes are scaled or refused, never dropped.
    QVERIFY(AiUnitCatalog::resolve(QStringLiteral("mw"), AiUnitProfile::StrictUnambiguous).ambiguous);
    QCOMPARE(AiUnitCatalog::resolve(QStringLiteral("mPa"), AiUnitProfile::StrictUnambiguous).toBaseScale, 1e-3);
    QCOMPARE(AiUnitCatalog::resolve(QStringLiteral("МПа"), AiUnitProfile::StrictUnambiguous).toBaseScale, 1e6);
    QCOMPARE(AiUnitCatalog::resolveIfcUnit(QStringLiteral(".METRE."), QStringLiteral(".DECI."), AiUnitProfile::StrictUnambiguous).toBaseScale, 0.1);
    QCOMPARE(AiUnitCatalog::resolveIfcUnit(QStringLiteral("SQUARE_METRE"), QStringLiteral("CENTI"), AiUnitProfile::StrictUnambiguous).toBaseScale, 1e-4);
    QCOMPARE(AiUnitCatalog::resolveIfcUnit(QStringLiteral("GRAM"), QStringLiteral("KILO"), AiUnitProfile::StrictUnambiguous).toBaseScale, 1.0);
    QVERIFY(!AiUnitCatalog::resolveIfcUnit(QStringLiteral("METRE"), QStringLiteral("MEGA"), AiUnitProfile::StrictUnambiguous).ok);
    QVERIFY(!AiUnitCatalog::resolveIfcUnit(QStringLiteral("METRE"), QStringLiteral("MICRO"), AiUnitProfile::StrictUnambiguous).ok);

    // 5. AiEngineeringTools::engineeringCalc integrates strict clarification & architectural_length
    const QJsonObject strictTool = AiEngineeringTools::engineeringCalc(QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("convert")},
        {QStringLiteral("value"), 10.0},
        {QStringLiteral("from_unit"), QStringLiteral("ton")},
        {QStringLiteral("to_unit"), QStringLiteral("kg")},
        {QStringLiteral("strict_units"), true}
    });
    QCOMPARE(strictTool.value(QStringLiteral("ok")).toBool(), false);
    QCOMPARE(strictTool.value(QStringLiteral("clarification_required")).toBool(), true);
}

namespace {

bool writePackFile(const QString& path, const QByteArray& bytes, QString* outSha256 = nullptr)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    if (f.write(bytes) != bytes.size()) {
        return false;
    }
    f.close();
    if (outSha256) {
        *outSha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    }
    return true;
}

bool createSyntheticPack(const QString& repoRoot,
                         const QString& packId,
                         const QString& version,
                         const QJsonArray& deps,
                         const QByteArray& normsJsonBytes,
                         int schemaVersion = 1,
                         const QJsonObject& extraManifestFields = {})
{
    const QString packDir = QDir(repoRoot).filePath(QStringLiteral("packs/%1/%2").arg(packId, version));
    QString assetSha;
    if (!writePackFile(QDir(packDir).filePath(QStringLiteral("assets/norms.json")), normsJsonBytes, &assetSha)) {
        return false;
    }
    QJsonObject assetEntry;
    assetEntry.insert(QStringLiteral("id"), QStringLiteral("norms"));
    assetEntry.insert(QStringLiteral("path"), QStringLiteral("assets/norms.json"));
    assetEntry.insert(QStringLiteral("kind"), QStringLiteral("norms"));
    assetEntry.insert(QStringLiteral("sha256"), assetSha);

    QJsonObject manifest;
    manifest.insert(QStringLiteral("schema_version"), schemaVersion);
    manifest.insert(QStringLiteral("pack_id"), packId);
    manifest.insert(QStringLiteral("version"), version);
    manifest.insert(QStringLiteral("name"), QStringLiteral("%1 %2").arg(packId, version));
    manifest.insert(QStringLiteral("dependencies"), deps);
    manifest.insert(QStringLiteral("assets"), QJsonArray{assetEntry});
    for (auto it = extraManifestFields.constBegin(); it != extraManifestFields.constEnd(); ++it) {
        manifest.insert(it.key(), it.value());
    }
    return writePackFile(QDir(packDir).filePath(QStringLiteral("manifest.json")),
                         QJsonDocument(manifest).toJson(QJsonDocument::Indented));
}

} // namespace

void tst_AiIntl::testInt02StandardsPackSchemaValidationSnapshotsAndNoExec()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString root = tmp.path();

    // 1. Valid base + dependent pack
    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("core-units"),
                                QStringLiteral("1.0.0"),
                                QJsonArray{},
                                R"({"unit_profile":"metric_iso","revision":1})"));

    QJsonObject depCore1;
    depCore1.insert(QStringLiteral("pack_id"), QStringLiteral("core-units"));
    depCore1.insert(QStringLiteral("version_range"), QStringLiteral("^1.0.0"));
    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("ru-gost"),
                                QStringLiteral("1.0.0"),
                                QJsonArray{depCore1},
                                R"({"edition":"GOST-2026-v1","norms":["SP 20.13330"]})"));

    const AiStandardsPackValidationResult validCheck =
        AiStandardsPackManager::validatePackDirectory(QDir(root).filePath(QStringLiteral("packs/ru-gost/1.0.0")));
    QVERIFY2(validCheck.ok, qPrintable(validCheck.errorMessage));
    QCOMPARE(validCheck.descriptor.fingerprintSha256.size(), 64);

    // 2. Foreign schema version -> SchemaVersionUnsupported
    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("bad-schema"),
                                QStringLiteral("1.0.0"),
                                QJsonArray{},
                                R"({"ok":true})",
                                99));
    const AiStandardsPackValidationResult badSchemaCheck =
        AiStandardsPackManager::validatePackDirectory(QDir(root).filePath(QStringLiteral("packs/bad-schema/1.0.0")));
    QVERIFY(!badSchemaCheck.ok);
    QCOMPARE(badSchemaCheck.errorCode, AiStandardsPackErrorCode::SchemaVersionUnsupported);
    QCOMPARE(badSchemaCheck.errorCodeString, QStringLiteral("schema_version_unsupported"));

    // 3. Executable parameter forbidden in declarative manifest AND inside JSON assets
    QJsonObject execManifestField;
    execManifestField.insert(QStringLiteral("post_hook"), QStringLiteral("calc.exe"));
    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("exec-manifest"),
                                QStringLiteral("1.0.0"),
                                QJsonArray{},
                                R"({"safe":true})",
                                1,
                                execManifestField));
    const AiStandardsPackValidationResult execManifestCheck =
        AiStandardsPackManager::validatePackDirectory(QDir(root).filePath(QStringLiteral("packs/exec-manifest/1.0.0")));
    QVERIFY(!execManifestCheck.ok);
    QCOMPARE(execManifestCheck.errorCode, AiStandardsPackErrorCode::ExecutableParameterForbidden);

    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("exec-asset"),
                                QStringLiteral("1.0.0"),
                                QJsonArray{},
                                R"({"nested":{"cad_script":"LINE 0,0 1,1"}})"));
    const AiStandardsPackValidationResult execAssetCheck =
        AiStandardsPackManager::validatePackDirectory(QDir(root).filePath(QStringLiteral("packs/exec-asset/1.0.0")));
    QVERIFY(!execAssetCheck.ok);
    QCOMPARE(execAssetCheck.errorCode, AiStandardsPackErrorCode::ExecutableParameterForbidden);

    // 4. Missing asset & checksum mismatch -> explicit error codes
    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("missing-asset-pack"),
                                QStringLiteral("1.0.0"),
                                QJsonArray{},
                                R"({"ok":true})"));
    QVERIFY(QFile::remove(QDir(root).filePath(QStringLiteral("packs/missing-asset-pack/1.0.0/assets/norms.json"))));
    const AiStandardsPackValidationResult missingCheck =
        AiStandardsPackManager::validatePackDirectory(QDir(root).filePath(QStringLiteral("packs/missing-asset-pack/1.0.0")));
    QVERIFY(!missingCheck.ok);
    QCOMPARE(missingCheck.errorCode, AiStandardsPackErrorCode::MissingAsset);
    QCOMPARE(missingCheck.errorCodeString, QStringLiteral("missing_asset"));

    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("tampered-asset-pack"),
                                QStringLiteral("1.0.0"),
                                QJsonArray{},
                                R"({"ok":true})"));
    QVERIFY(writePackFile(QDir(root).filePath(QStringLiteral("packs/tampered-asset-pack/1.0.0/assets/norms.json")),
                          R"({"ok":false})"));
    const AiStandardsPackValidationResult tamperCheck =
        AiStandardsPackManager::validatePackDirectory(QDir(root).filePath(QStringLiteral("packs/tampered-asset-pack/1.0.0")));
    QVERIFY(!tamperCheck.ok);
    QCOMPARE(tamperCheck.errorCode, AiStandardsPackErrorCode::AssetChecksumMismatch);

    // 5. Dependency conflict across requested packs
    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("core-units"),
                                QStringLiteral("2.0.0"),
                                QJsonArray{},
                                R"({"unit_profile":"imperial_us","revision":2})"));
    QJsonObject depCore2;
    depCore2.insert(QStringLiteral("pack_id"), QStringLiteral("core-units"));
    depCore2.insert(QStringLiteral("version_range"), QStringLiteral("^2.0.0"));
    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("us-asce"),
                                QStringLiteral("1.0.0"),
                                QJsonArray{depCore2},
                                R"({"edition":"ASCE7-22"})"));

    AiStandardsPackManager mgr(root);
    const AiStandardsUpdateStageResult conflictRes = mgr.resolvePackSet({
        {QStringLiteral("ru-gost"), QStringLiteral("1.0.0")},
        {QStringLiteral("us-asce"), QStringLiteral("1.0.0")}
    });
    QVERIFY(!conflictRes.ok);
    QCOMPARE(conflictRes.errorCode, AiStandardsPackErrorCode::DependencyConflict);
    QCOMPARE(conflictRes.errorCodeString, QStringLiteral("dependency_conflict"));

    // 6. Two processes read consistent active snapshot and keep reading it when update is staged;
    //    update applies only between launches.
    const AiStandardsUpdateStageResult initRes = mgr.activateInitialSnapshot({
        {QStringLiteral("ru-gost"), QStringLiteral("1.0.0")}
    });
    QVERIFY2(initRes.ok, qPrintable(initRes.errorMessage));

    AiStandardsPackManager proc1(root);
    AiStandardsPackManager proc2(root);
    const AiStandardsSnapshotLoadResult snap1 = proc1.openRuntimeSnapshot();
    const AiStandardsSnapshotLoadResult snap2 = proc2.openRuntimeSnapshot();
    QVERIFY(snap1.ok && snap2.ok);
    QCOMPARE(snap1.snapshot.generation(), 1);
    QCOMPARE(snap1.snapshot.fingerprintSha256(), snap2.snapshot.fingerprintSha256());
    QCOMPARE(snap1.snapshot.pack(QStringLiteral("ru-gost")).version, QStringLiteral("1.0.0"));
    QVERIFY(snap1.snapshot.readPinnedAsset(QStringLiteral("ru-gost"), QStringLiteral("norms")).contains("GOST-2026-v1"));

    // Stage 1.1.0 update while proc1 & proc2 are active
    QVERIFY(createSyntheticPack(root,
                                QStringLiteral("ru-gost"),
                                QStringLiteral("1.1.0"),
                                QJsonArray{depCore1},
                                R"({"edition":"GOST-2026-v2","norms":["SP 20.13330","SP 63.13330"]})"));
    const AiStandardsUpdateStageResult staged = mgr.stageUpdateBetweenLaunches({
        {QStringLiteral("ru-gost"), QStringLiteral("1.1.0")}
    });
    QVERIFY2(staged.ok, qPrintable(staged.errorMessage));
    QVERIFY(staged.stagedForNextLaunch);
    QVERIFY(mgr.hasPendingUpdate());

    // During current launch, reopening from disk in proc2 STILL sees consistent v1.0.0 snapshot!
    const AiStandardsSnapshotLoadResult snap2MidRun = proc2.openRuntimeSnapshot();
    QVERIFY(snap2MidRun.ok);
    QCOMPARE(snap2MidRun.snapshot.generation(), 1);
    QCOMPARE(snap2MidRun.snapshot.fingerprintSha256(), snap1.snapshot.fingerprintSha256());
    QCOMPARE(snap2MidRun.snapshot.pack(QStringLiteral("ru-gost")).version, QStringLiteral("1.0.0"));

    // Simulate restart boundary: apply pending update at next startup
    const AiStandardsSnapshotLoadResult applied = proc2.applyPendingUpdateAtStartup();
    QVERIFY2(applied.ok, qPrintable(applied.errorMessage));
    QCOMPARE(applied.snapshot.generation(), 2);
    QCOMPARE(applied.snapshot.pack(QStringLiteral("ru-gost")).version, QStringLiteral("1.1.0"));
    QVERIFY(applied.snapshot.readPinnedAsset(QStringLiteral("ru-gost"), QStringLiteral("norms")).contains("GOST-2026-v2"));
    QVERIFY(!mgr.hasPendingUpdate());

    // Already-open snapshot in proc1 stays immutable and consistent with v1.0.0
    QCOMPARE(snap1.snapshot.pack(QStringLiteral("ru-gost")).version, QStringLiteral("1.0.0"));
    QVERIFY(snap1.snapshot.readPinnedAsset(QStringLiteral("ru-gost"), QStringLiteral("norms")).contains("GOST-2026-v1"));
}

void tst_AiIntl::testInt03LanguageStandardsNormSourcesAndSec01ChannelIsolation()
{
    // 1. Switching UI language never switches residency zone, standards pack, or DLP categories
    AiExecutionLocaleProfile baseProfile;
    baseProfile.uiLanguage = QStringLiteral("ru");
    baseProfile.sourceDocumentLocale = QStringLiteral("ru-RU");
    baseProfile.unitProfile = AiUnitProfile::MetricIso;
    baseProfile.standardsPackId = QStringLiteral("ru-gost");
    baseProfile.standardsPackVersion = QStringLiteral("1.0.0");
    baseProfile.calculationProfileId = QStringLiteral("sp-calc-2026");
    baseProfile.dlpCategoryPackId = QStringLiteral("dlp-ru-std");
    baseProfile.residencyPolicy.profileId = QStringLiteral("ru-only");
    baseProfile.residencyPolicy.allowedZones = {QStringLiteral("RU-LOCAL")};
    baseProfile.residencyPolicy.allowedCategories = {QStringLiteral("PII"), QStringLiteral("PROJECT_MARK")};
    baseProfile.residencyPolicy.maxRetentionHours = 0;

    const AiResidencyTransferDecision ruBefore = AiProfileSeparationGuard::evaluateResidencyTransfer(
        baseProfile, QStringLiteral("local-llama"), QStringLiteral("RU-LOCAL"), 0, {QStringLiteral("PROJECT_MARK")});
    const AiResidencyTransferDecision foreignBefore = AiProfileSeparationGuard::evaluateResidencyTransfer(
        baseProfile, QStringLiteral("openai-us"), QStringLiteral("US-CLOUD"), 0, {QStringLiteral("PROJECT_MARK")});
    QVERIFY(ruBefore.allowed);
    QVERIFY(!foreignBefore.allowed);

    const AiExecutionLocaleProfile enProfile = AiProfileSeparationGuard::switchUiLanguage(baseProfile, QStringLiteral("en"));
    QCOMPARE(enProfile.uiLanguage, QStringLiteral("en"));
    QCOMPARE(enProfile.sourceDocumentLocale, baseProfile.sourceDocumentLocale);
    QCOMPARE(enProfile.standardsPackId, baseProfile.standardsPackId);
    QCOMPARE(enProfile.dlpCategoryPackId, baseProfile.dlpCategoryPackId);
    QCOMPARE(enProfile.residencyPolicy.allowedZones, baseProfile.residencyPolicy.allowedZones);

    const AiResidencyTransferDecision ruAfterEn = AiProfileSeparationGuard::evaluateResidencyTransfer(
        enProfile, QStringLiteral("local-llama"), QStringLiteral("RU-LOCAL"), 0, {QStringLiteral("PROJECT_MARK")});
    const AiResidencyTransferDecision foreignAfterEn = AiProfileSeparationGuard::evaluateResidencyTransfer(
        enProfile, QStringLiteral("openai-us"), QStringLiteral("US-CLOUD"), 0, {QStringLiteral("PROJECT_MARK")});
    QVERIFY(ruAfterEn.allowed);
    QVERIFY(ruAfterEn.localeIgnoredForPolicy);
    QVERIFY(!foreignAfterEn.allowed);
    QVERIFY(foreignAfterEn.localeIgnoredForPolicy);

    // 2. Norm provenance evaluation: VerifiedCurrent vs Unverified vs StaleCache
    const qint64 nowMs = QDateTime::fromString(QStringLiteral("2026-06-01T12:00:00Z"), Qt::ISODate).toMSecsSinceEpoch();

    AiNormReferenceRecord currentNorm;
    currentNorm.normId = QStringLiteral("SP 60.13330.2020");
    currentNorm.publisher = QStringLiteral("Minstroy Russia");
    currentNorm.edition = QStringLiteral("2020 (izm. 4)");
    currentNorm.verifiedAtUtcIso = QStringLiteral("2026-05-15T10:00:00Z");
    currentNorm.scope = QStringLiteral("HVAC indoor microclimate");
    currentNorm.sourceRef = QStringLiteral("local://norms/sp60_2020_izm4.json");
    currentNorm.confirmedSource = true;
    currentNorm.maxCacheAgeDays = 90;

    const AiNormEvaluationResult currentRes = AiProfileSeparationGuard::evaluateNormReference(currentNorm, nowMs);
    QCOMPARE(currentRes.status, AiNormVerificationStatus::VerifiedCurrent);
    QCOMPARE(currentRes.statusCode, QStringLiteral("verified_current"));
    QVERIFY(currentRes.canUseAsCurrentConclusion);
    QVERIFY(!currentRes.isStaleCache);

    AiNormReferenceRecord unverifiedNorm = currentNorm;
    unverifiedNorm.confirmedSource = false;
    const AiNormEvaluationResult unverifiedRes = AiProfileSeparationGuard::evaluateNormReference(unverifiedNorm, nowMs);
    QCOMPARE(unverifiedRes.status, AiNormVerificationStatus::Unverified);
    QCOMPARE(unverifiedRes.statusCode, QStringLiteral("unverified"));
    QCOMPARE(unverifiedRes.statusLabelRu, QStringLiteral("не проверено"));
    QVERIFY(!unverifiedRes.canUseAsCurrentConclusion);

    AiNormReferenceRecord staleNorm = currentNorm;
    staleNorm.fromCache = true;
    staleNorm.verifiedAtUtcIso = QStringLiteral("2025-11-01T10:00:00Z"); // > 90 days before 2026-06-01
    const AiNormEvaluationResult staleRes = AiProfileSeparationGuard::evaluateNormReference(staleNorm, nowMs);
    QCOMPARE(staleRes.status, AiNormVerificationStatus::StaleCache);
    QCOMPARE(staleRes.statusCode, QStringLiteral("stale_cache"));
    QVERIFY(staleRes.isStaleCache);
    QVERIFY(!staleRes.canUseAsCurrentConclusion);

    // 3. Project pack CANNOT reopen closed channels (SEC01 monotonic intersection), can only tighten further
    AiPolicyRequest closedBase;
    closedBase.runtimeProfile = AiRuntimeProfile::LocalPilot;
    closedBase.orgAllowMcpBridge = false;
    closedBase.userAllowMcpBridge = false;
    closedBase.requiresExternalNetwork = true;
    closedBase.isMcpBridge = true;
    closedBase.channel = QStringLiteral("mcp_bridge");
    closedBase.providerProfile.provider = AiProviderType::OpenAI;
    closedBase.providerProfile.baseUrl = QStringLiteral("https://api.example.invalid/v1");

    QJsonObject permissivePack;
    permissivePack.insert(QStringLiteral("allow_external_network"), true);
    permissivePack.insert(QStringLiteral("allow_cloud"), true);
    permissivePack.insert(QStringLiteral("allow_mcp_bridge"), true);
    permissivePack.insert(QStringLiteral("untrusted_claim_safe"), true);
    permissivePack.insert(QStringLiteral("allowed_residency_zones"),
                          QJsonArray{QStringLiteral("RU-LOCAL"), QStringLiteral("US-CLOUD")});
    permissivePack.insert(QStringLiteral("max_retention_hours"), 24);

    const AiPackPolicyMergeResult isolated =
        AiProfileSeparationGuard::applyProjectPackPolicy(closedBase, baseProfile.residencyPolicy, permissivePack, nowMs);
    QVERIFY(!isolated.decision.allowed);
    QVERIFY(isolated.packAttemptedChannelRelaxation);
    QVERIFY(!isolated.rejectedRelaxations.isEmpty());
    QCOMPARE(isolated.effectiveRequest.runtimeProfile, AiRuntimeProfile::LocalPilot);
    QVERIFY(!isolated.effectiveRequest.orgAllowMcpBridge);
    QVERIFY(!isolated.effectiveRequest.untrustedClaimSafe);
    QCOMPARE(isolated.effectiveResidency.allowedZones, QStringList{QStringLiteral("RU-LOCAL")});
    QCOMPARE(isolated.effectiveResidency.maxRetentionHours, 0);

    // Valid pack tightening on an open base closes autonomous execution
    AiPolicyRequest openBase;
    openBase.runtimeProfile = AiRuntimeProfile::Standard;
    openBase.userAllowAutonomous = true;
    openBase.orgAllowAutonomous = true;
    openBase.isAutonomousRun = true;
    openBase.channel = QStringLiteral("autonomous_run");

    QJsonObject strictPack;
    strictPack.insert(QStringLiteral("allow_autonomous"), false);
    const AiPackPolicyMergeResult tightened =
        AiProfileSeparationGuard::applyProjectPackPolicy(openBase, baseProfile.residencyPolicy, strictPack, nowMs);
    QVERIFY(!tightened.packAttemptedChannelRelaxation);
    QVERIFY(!tightened.effectiveRequest.userAllowAutonomous);
    QVERIFY(!tightened.decision.allowed);
}

void tst_AiIntl::testInt04GostSpdsProfileAliasesDwgAndDocxOrgSwitching()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Build a reference GOST DOCX using legacy aliases, read back canonical fields, and re-issue
    const QString refDocx = QDir(tmp.path()).filePath(QStringLiteral("ref_gost.docx"));
    const QJsonObject build1 = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), refDocx},
        {QStringLiteral("cipher"), QStringLiteral("42-OV-PZ")},
        {QStringLiteral("object_name"), QStringLiteral("Корпус Северный")},
        {QStringLiteral("company"), QStringLiteral("ООО Проектный Дом")},
        {QStringLiteral("stage"), QStringLiteral("П")},
        {QStringLiteral("section"), QStringLiteral("ОВ")},
        {QStringLiteral("author"), QStringLiteral("Иванов А.А.")},
        {QStringLiteral("checked_by"), QStringLiteral("Петров Б.Б.")},
        {QStringLiteral("chief_engineer"), QStringLiteral("Сидоров В.В.")},
        {QStringLiteral("n_kontr"), QStringLiteral("Кузнецов Г.Г.")},
        {QStringLiteral("title"), QStringLiteral("Пояснительная записка ОВ")},
        {QStringLiteral("intro_text"), QStringLiteral("Раздел выполнен в соответствии с СП 60.13330.")}
    });
    QVERIFY2(build1.value(QStringLiteral("ok")).toBool(), qPrintable(build1.value(QStringLiteral("error")).toString()));
    QCOMPARE(build1.value(QStringLiteral("result")).toObject().value(QStringLiteral("profile_id")).toString(),
             QStringLiteral("gost_spds_2020"));

    QString readErr;
    const QJsonObject extracted1 = AiDrawingStandardProfile::extractCanonicalStampFieldsFromDocx(refDocx, &readErr);
    QVERIFY2(readErr.isEmpty(), qPrintable(readErr));
    QCOMPARE(extracted1.value(QStringLiteral("document_code")).toString(), QStringLiteral("42-OV-PZ"));
    QCOMPARE(extracted1.value(QStringLiteral("project_name")).toString(), QStringLiteral("Корпус Северный"));
    QCOMPARE(extracted1.value(QStringLiteral("organization")).toString(), QStringLiteral("ООО Проектный Дом"));
    QCOMPARE(extracted1.value(QStringLiteral("chief_engineer")).toString(), QStringLiteral("Сидоров В.В."));
    QCOMPARE(extracted1.value(QStringLiteral("norm_control")).toString(), QStringLiteral("Кузнецов Г.Г."));

    // Re-issue second DOCX purely from extracted canonical fields
    const QString reissuedDocx = QDir(tmp.path()).filePath(QStringLiteral("reissued_gost.docx"));
    QJsonObject reissueArgs = extracted1;
    reissueArgs.insert(QStringLiteral("output_path"), reissuedDocx);
    reissueArgs.insert(QStringLiteral("intro_text"), QStringLiteral("Раздел выполнен в соответствии с СП 60.13330."));
    const QJsonObject build2 = AiCadOfficeEngine::buildGostDocx(reissueArgs);
    QVERIFY2(build2.value(QStringLiteral("ok")).toBool(), qPrintable(build2.value(QStringLiteral("error")).toString()));
    const QJsonObject extracted2 = AiDrawingStandardProfile::extractCanonicalStampFieldsFromDocx(reissuedDocx, &readErr);
    QCOMPARE(extracted2.value(QStringLiteral("document_code")).toString(), extracted1.value(QStringLiteral("document_code")).toString());
    QCOMPARE(extracted2.value(QStringLiteral("project_name")).toString(), extracted1.value(QStringLiteral("project_name")).toString());
    QCOMPARE(extracted2.value(QStringLiteral("organization")).toString(), extracted1.value(QStringLiteral("organization")).toString());
    QCOMPARE(extracted2.value(QStringLiteral("chief_engineer")).toString(), extracted1.value(QStringLiteral("chief_engineer")).toString());

    // 2. Switch to a test organization profile on DOCX without modifying generator
    const QJsonObject orgProfileJson{
        {QStringLiteral("profile_id"), QStringLiteral("test_org_euro")},
        {QStringLiteral("organization_name"), QStringLiteral("TestOrg GmbH")},
        {QStringLiteral("docx_title_prefix"), QStringLiteral("[TestOrg] ")},
        {QStringLiteral("docx_include_gost_frame"), false},
        {QStringLiteral("stamp_field_aliases"), QJsonObject{
            {QStringLiteral("document_code"), QJsonArray{QStringLiteral("org_ref")}}
        }}
    };
    const QString orgDocx = QDir(tmp.path()).filePath(QStringLiteral("org_switched.docx"));
    const QJsonObject orgBuild = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), orgDocx},
        {QStringLiteral("standard_profile"), orgProfileJson},
        {QStringLiteral("org_ref"), QStringLiteral("EURO-77-HVAC")},
        {QStringLiteral("project_name"), QStringLiteral("Berlin Office Hub")},
        {QStringLiteral("title"), QStringLiteral("HVAC Design Note")},
        {QStringLiteral("intro_text"), QStringLiteral("Compliance overview.")}
    });
    QVERIFY2(orgBuild.value(QStringLiteral("ok")).toBool(), qPrintable(orgBuild.value(QStringLiteral("error")).toString()));
    const QJsonObject orgResult = orgBuild.value(QStringLiteral("result")).toObject();
    QCOMPARE(orgResult.value(QStringLiteral("profile_id")).toString(), QStringLiteral("test_org_euro"));
    QCOMPARE(orgResult.value(QStringLiteral("gost_frame")).toBool(), false);
    const QJsonObject orgExtracted = AiDrawingStandardProfile::extractCanonicalStampFieldsFromDocx(orgDocx, &readErr);
    QCOMPARE(orgExtracted.value(QStringLiteral("document_code")).toString(), QStringLiteral("EURO-77-HVAC"));
    QCOMPARE(orgExtracted.value(QStringLiteral("organization")).toString(), QStringLiteral("TestOrg GmbH"));
    QCOMPARE(orgExtracted.value(QStringLiteral("drawing_title")).toString(), QStringLiteral("[TestOrg] HVAC Design Note"));

    // 3. End-to-end C# AiDwgEngine build_dwg_drawing with org-switched standard_profile
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    const QString orgDwg = QDir(tmp.path()).filePath(QStringLiteral("org_sheet.dwg"));
    const QJsonObject dwgBuildRes = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), orgDwg},
        {QStringLiteral("layers"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("MODEL")}, {QStringLiteral("color"), 7}}
        }},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("LINE")}, {QStringLiteral("layer"), QStringLiteral("MODEL")}, {QStringLiteral("p1"), QJsonArray{0, 0}}, {QStringLiteral("p2"), QJsonArray{5000, 3000}}}
        }},
        {QStringLiteral("sheets"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Sheet 1")},
                {QStringLiteral("format"), QStringLiteral("A3")},
                {QStringLiteral("form"), 3},
                {QStringLiteral("acme_doc_no"), QStringLiteral("ACME-DWG-01")},
                {QStringLiteral("drawing_title"), QStringLiteral("Ventilation Plan")},
                {QStringLiteral("standard_profile"), QJsonObject{
                    {QStringLiteral("profile_id"), QStringLiteral("acme_eng_org")},
                    {QStringLiteral("organization_name"), QStringLiteral("ACME Engineering Ltd.")},
                    {QStringLiteral("layers"), QJsonObject{
                        {QStringLiteral("stamp_thick"), QStringLiteral("ACME_STAMP")},
                        {QStringLiteral("stamp_thin"), QStringLiteral("ACME_STAMP_THIN")},
                        {QStringLiteral("viewport"), QStringLiteral("ACME_VP")}
                    }},
                    {QStringLiteral("title_block_prefix"), QStringLiteral("ACME_TB_F")},
                    {QStringLiteral("format_caption_prefix"), QStringLiteral("Sheet ")},
                    {QStringLiteral("translate_format_cyrillic_a"), false},
                    {QStringLiteral("stamp_field_aliases"), QJsonObject{
                        {QStringLiteral("document_code"), QJsonArray{QStringLiteral("acme_doc_no")}}
                    }}
                }}
            }
        }}
    });
    QVERIFY2(dwgBuildRes.value(QStringLiteral("ok")).toBool(), qPrintable(QString::fromUtf8(QJsonDocument(dwgBuildRes).toJson())));

    const QJsonObject dwgInspect = AiDwgEngine::extractAllBlockInserts(QJsonObject{{QStringLiteral("file_path"), orgDwg}});
    QVERIFY2(dwgInspect.value(QStringLiteral("ok")).toBool(), qPrintable(dwgInspect.value(QStringLiteral("error")).toString()));
    const QJsonArray inserts = dwgInspect.value(QStringLiteral("result")).toObject().value(QStringLiteral("block_inserts")).toArray();
    bool foundAcmeBlock = false;
    for (const QJsonValue& iv : inserts) {
        const QJsonObject io = iv.toObject();
        const QString blkName = io.contains(QStringLiteral("block_name"))
            ? io.value(QStringLiteral("block_name")).toString()
            : io.value(QStringLiteral("block")).toString();
        if (blkName == QStringLiteral("ACME_TB_F3")) {
            foundAcmeBlock = true;
            const QJsonObject attrs = io.value(QStringLiteral("attributes")).toObject();
            QCOMPARE(attrs.value(QStringLiteral("ШИФР")).toString(), QStringLiteral("ACME-DWG-01"));
            QCOMPARE(attrs.value(QStringLiteral("ОРГАНИЗАЦИЯ")).toString(), QStringLiteral("ACME Engineering Ltd."));
        }
    }
    QVERIFY2(foundAcmeBlock, "Expected org-switched DWG sheet to contain ACME_TB_F3 title block insert");
}

void tst_AiIntl::testInt05LocalizationQtCsharpCodesBilingualRoutingNumbersAndOcr()
{
    // 1. Missing translation key detection
    QVERIFY(AiLocalizationCatalog::findMissingKeys(QStringLiteral("ru")).isEmpty());
    QVERIFY(AiLocalizationCatalog::findMissingKeys(QStringLiteral("en")).isEmpty());
    bool foundMissing = true;
    const QString unknownRes = AiLocalizationCatalog::translateCode(
        QStringLiteral("nonexistent.test.key"), QStringLiteral("en"), {}, &foundMissing);
    QVERIFY(!foundMissing);
    QCOMPARE(unknownRes, QStringLiteral("nonexistent.test.key"));

    // 2. C# -> C++ message_code roundtrip localization
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));
    const QJsonObject batchResp = AiDwgEngine::runDwgBatch(QJsonArray{
        QJsonObject{
            {QStringLiteral("op"), QStringLiteral("convert_units")},
            {QStringLiteral("value"), 10.0},
            {QStringLiteral("from_unit"), QStringLiteral("hp")},
            {QStringLiteral("to_unit"), QStringLiteral("W")},
            {QStringLiteral("profile"), QStringLiteral("strict")}
        }
    });
    QVERIFY(batchResp.value(QStringLiteral("ok")).toBool());
    const QJsonArray results = batchResp.value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("results")).toArray();
    QVERIFY(!results.isEmpty());
    const QJsonObject csharpPayload = results.first().toObject().value(QStringLiteral("result")).toObject().isEmpty()
        ? results.first().toObject()
        : results.first().toObject().value(QStringLiteral("result")).toObject();
    const QString msgCode = csharpPayload.value(QStringLiteral("message_code")).toString();
    QCOMPARE(msgCode, QStringLiteral("cad.error.ambiguous_unit"));

    bool foundRu = false;
    bool foundEn = false;
    const QVariantMap msgParams{
        {QStringLiteral("unit"), QStringLiteral("hp")},
        {QStringLiteral("candidates"), QStringLiteral("hp_metric, hp_mech, hp_elec")}
    };
    const QString locRu = AiLocalizationCatalog::translateCode(msgCode, QStringLiteral("ru"), msgParams, &foundRu);
    const QString locEn = AiLocalizationCatalog::translateCode(msgCode, QStringLiteral("en"), msgParams, &foundEn);
    QVERIFY(foundRu && foundEn);
    QVERIFY(locRu != locEn);
    QVERIFY(locRu.contains(QStringLiteral("hp_mech")));
    QVERIFY(locEn.contains(QStringLiteral("hp_mech")));

    // 3. Bilingual equivalent request routing, SEC01 policy parity & DomainGuide separation
    const AiCanonicalToolRoute excelRu = AiLocalizationCatalog::resolveCanonicalToolRoute(
        QStringLiteral("Проверь формулы в таблице Excel"), QStringLiteral("ru"));
    const AiCanonicalToolRoute excelEn = AiLocalizationCatalog::resolveCanonicalToolRoute(
        QStringLiteral("Audit formulas in Excel spreadsheet"), QStringLiteral("en"));
    QVERIFY(excelRu.matched && excelEn.matched);
    QCOMPARE(excelRu.toolName, QStringLiteral("audit_excel_formulas"));
    QCOMPARE(excelEn.toolName, excelRu.toolName);
    QCOMPARE(excelEn.normalizedAction, excelRu.normalizedAction);
    QCOMPARE(excelEn.requiredEffects, excelRu.requiredEffects);

    const AiCanonicalToolRoute dwgRu = AiLocalizationCatalog::resolveCanonicalToolRoute(
        QStringLiteral("Проверь чертёж DWG"), QStringLiteral("ru"));
    const AiCanonicalToolRoute dwgEn = AiLocalizationCatalog::resolveCanonicalToolRoute(
        QStringLiteral("Audit the DWG drawing"), QStringLiteral("en"));
    QVERIFY(dwgRu.matched && dwgEn.matched);
    QCOMPARE(dwgRu.toolName, QStringLiteral("audit_dwg"));
    QCOMPARE(dwgEn.toolName, dwgRu.toolName);
    QCOMPARE(dwgEn.requiredEffects, dwgRu.requiredEffects);

    AiPolicyRequest reqRu;
    reqRu.toolName = dwgRu.toolName;
    reqRu.actionEffects = dwgRu.requiredEffects;
    AiPolicyRequest reqEn = reqRu;
    reqEn.toolName = dwgEn.toolName;
    reqEn.actionEffects = dwgEn.requiredEffects;
    const AiPolicyDecision polRu = AiUnifiedPolicyEngine::evaluateAction(reqRu);
    const AiPolicyDecision polEn = AiUnifiedPolicyEngine::evaluateAction(reqEn);
    QCOMPARE(polRu.allowed, polEn.allowed);
    QCOMPARE(polRu.decisionCode, polEn.decisionCode);

    const QString guideRu = AiDomainGuide::loadCompactGuideForLanguage(QStringLiteral("ru"));
    const QString guideEn = AiDomainGuide::loadCompactGuideForLanguage(QStringLiteral("en"));
    QVERIFY(guideRu != guideEn);
    QVERIFY(guideRu.contains(QStringLiteral("audit_excel_formulas")) && guideEn.contains(QStringLiteral("audit_excel_formulas")));
    QVERIFY(guideRu.contains(QStringLiteral("build_dwg_drawing")) && guideEn.contains(QStringLiteral("build_dwg_drawing")));
    QVERIFY(guideRu.contains(QStringLiteral("build_gost_docx")) && guideEn.contains(QStringLiteral("build_gost_docx")));

    // 4. Source-locale number parsing (strictly obeys source document locale)
    double parsed = 0.0;
    QString parseErr;
    QVERIFY2(AiLocalizationCatalog::parseLocalizedNumber(QStringLiteral("1 234,56"), QStringLiteral("ru-RU"), &parsed, &parseErr),
             qPrintable(parseErr));
    QCOMPARE(parsed, 1234.56);

    QVERIFY2(AiLocalizationCatalog::parseLocalizedNumber(QStringLiteral("1,234.56"), QStringLiteral("en-US"), &parsed, &parseErr),
             qPrintable(parseErr));
    QCOMPARE(parsed, 1234.56);

    QVERIFY(AiLocalizationCatalog::parseLocalizedNumber(QStringLiteral("1,234"), QStringLiteral("ru-RU"), &parsed, &parseErr));
    QCOMPARE(parsed, 1.234);
    QVERIFY(AiLocalizationCatalog::parseLocalizedNumber(QStringLiteral("1,234"), QStringLiteral("en-US"), &parsed, &parseErr));
    QCOMPARE(parsed, 1234.0);

    QVERIFY(!AiLocalizationCatalog::parseLocalizedNumber(QStringLiteral("1,234.56"), QStringLiteral("ru-RU"), &parsed, &parseErr));
    QVERIFY(!parseErr.isEmpty());
    QVERIFY(!AiLocalizationCatalog::parseLocalizedNumber(QStringLiteral("1 234,56"), QStringLiteral("en-US"), &parsed, &parseErr));

    // 5. Web domain & OCR language decoupling
    const QString domainsRu = AiWebTools::defaultNormativeDomainsForLanguage(QStringLiteral("ru"));
    const QString domainsEn = AiWebTools::defaultNormativeDomainsForLanguage(QStringLiteral("en"));
    QVERIFY(domainsRu.contains(QStringLiteral("gost.ru")));
    QVERIFY(domainsEn.contains(QStringLiteral("iso.org")));
    QVERIFY(domainsRu != domainsEn);

    const QStringList ocrRuUnderEnUi = AiLocalizationCatalog::resolveOcrLanguages(
        QStringLiteral("ru-RU"), QStringLiteral("en"));
    QCOMPARE(ocrRuUnderEnUi, (QStringList{QStringLiteral("rus"), QStringLiteral("eng")}));
    const QStringList ocrEnUnderRuUi = AiLocalizationCatalog::resolveOcrLanguages(
        QStringLiteral("en-US"), QStringLiteral("ru"));
    QCOMPARE(ocrEnUnderRuUi, (QStringList{QStringLiteral("eng")}));
}

void tst_AiIntl::testInt06NeutralRulesPluggableRussianProviderAndProfileIsolation()
{
    // 1. Neutral check runs cleanly WITHOUT regional provider registered
    const AiAuditRuleProfile neutral = AiAuditRuleProfile::neutralDefault();
    const AiAuditRuleProfile ruGost = AiAuditRuleProfile::russianGost783();

    const QJsonObject samplePkg{
        {QStringLiteral("stamp_fields"), QJsonObject{
            {QStringLiteral("document_code"), QStringLiteral("ISO-01")},
            {QStringLiteral("drawing_title"), QStringLiteral("Ventilation Diagram")}
        }},
        {QStringLiteral("booklet_size_mb"), 95.0},
        {QStringLiteral("has_iul_sheet"), false},
        {QStringLiteral("boq_columns"), QJsonArray{
            QStringLiteral("Item"), QStringLiteral("Description"), QStringLiteral("Unit"), QStringLiteral("Qty")
        }},
        {QStringLiteral("mep_segments"), QJsonArray{
            QJsonObject{{QStringLiteral("kind"), QStringLiteral("air_duct")}, {QStringLiteral("velocity_ms"), 7.0}}
        }}
    };

    const AiPackageRuleReport repNeutral1 = AiNeutralRuleEngine::evaluatePackageRules(neutral, samplePkg);
    QVERIFY2(repNeutral1.ok, "Neutral profile must pass 95 MB booklet without RU IUL and at 7.0 m/s duct velocity");
    QCOMPARE(repNeutral1.profileId, QStringLiteral("neutral_iso"));
    QVERIFY(repNeutral1.findings.isEmpty());

    // 2. Russian GOST 783 profile flags 80MB cap, missing IUL, missing RU stamp fields & BOQ, and >6.0 m/s duct
    const AiPackageRuleReport repRu = AiNeutralRuleEngine::evaluatePackageRules(ruGost, samplePkg);
    QVERIFY(!repRu.ok);
    QCOMPARE(repRu.profileId, QStringLiteral("ru_gost_783"));
    QVERIFY(repRu.findings.size() >= 4);

    // Re-running neutral in the same process stays completely unaffected by RU profile
    const AiPackageRuleReport repNeutral2 = AiNeutralRuleEngine::evaluatePackageRules(neutral, samplePkg);
    QVERIFY(repNeutral2.ok);
    QCOMPARE(repNeutral2.toJson(), repNeutral1.toJson());

    // 3. Pluggable Russian Deliverables Provider via IAiToolProvider & AiHostRegistry
    AiRussianDeliverablesToolProvider ruProv;
    struct UnregGuard {
        IAiToolProvider* p;
        ~UnregGuard() { AiHostRegistry::unregisterToolProvider(p); }
    } guard{&ruProv};

    AiHostRegistry::registerToolProvider(&ruProv);
    const QList<IAiToolProvider*> providers = AiHostRegistry::globalToolProviders();
    bool foundProv = false;
    for (IAiToolProvider* p : providers) {
        if (p && p->providerId() == QStringLiteral("intl.ru_deliverables")) {
            foundProv = true;
        }
    }
    QVERIFY(foundProv);
    QVERIFY(ruProv.handlesTool(QStringLiteral("generate_iul_docx")));
    QVERIFY(ruProv.handlesTool(QStringLiteral("build_expertise_response_docx")));
    QVERIFY(ruProv.supportedTemplates().contains(QStringLiteral("iul_gost_2_051")));

    // Execute generate_iul_docx through the pluggable provider on a synthetic input file
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString srcFile = QDir(tmp.path()).filePath(QStringLiteral("spec_input.txt"));
    QFile sf(srcFile);
    QVERIFY(sf.open(QIODevice::WriteOnly | QIODevice::Truncate));
    sf.write("GOST 2.051 sample input");
    sf.close();

    const QString iulDocx = QDir(tmp.path()).filePath(QStringLiteral("iul_out.docx"));
    const QJsonObject iulRes = ruProv.executeTool(QStringLiteral("generate_iul_docx"), QJsonObject{
        {QStringLiteral("output_path"), iulDocx},
        {QStringLiteral("code"), QStringLiteral("42-OV")},
        {QStringLiteral("project_name"), QStringLiteral("Синтетический объект")},
        {QStringLiteral("files"), QJsonArray{srcFile}}
    });
    QVERIFY2(iulRes.value(QStringLiteral("ok")).toBool(), qPrintable(iulRes.value(QStringLiteral("error")).toString()));
    QVERIFY(QFileInfo::exists(iulDocx));
}

void tst_AiIntl::testInt07SymbolTemplateProviderRoleSwapImportValidationAndNoSilentFallback()
{
    AiLocalSymbolTemplateProvider provA(QStringLiteral("gost.symbols"));
    AiLocalSymbolTemplateProvider provB(QStringLiteral("ashrae.symbols"));

    // Symbol A authored in mm, Symbol B authored in inches (same physical anchor equivalence!)
    AiSymbolDescriptor symA;
    symA.symbolId = QStringLiteral("sym_gost_diffuser_round");
    symA.role = QStringLiteral("hvac.supply_diffuser");
    symA.version = QStringLiteral("1.0.0");
    symA.unitId = QStringLiteral("mm");
    symA.anchorPoint = QPointF(254.0, 0.0); // 0.254 m
    symA.blockName = QStringLiteral("GOST_DIFF_R");
    symA.graphicsTag = QStringLiteral("circle_cross_gost");
    symA.licenseTerms = QStringLiteral("MIT-Internal");
    QVERIFY(provA.registerSymbol(symA));

    AiSymbolDescriptor symB;
    symB.symbolId = QStringLiteral("sym_ashrae_diffuser_square");
    symB.role = QStringLiteral("hvac.supply_diffuser");
    symB.version = QStringLiteral("1.0.0");
    symB.unitId = QStringLiteral("in");
    symB.anchorPoint = QPointF(10.0, 0.0); // 10 in = 0.254 m exact parity!
    symB.blockName = QStringLiteral("ASHRAE_DIFF_SQ");
    symB.graphicsTag = QStringLiteral("square_cross_ashrae");
    symB.licenseTerms = QStringLiteral("BSD-2-Partner");
    QVERIFY(provB.registerSymbol(symB));

    const QVector<AiSymbolPlacement> placements = {
        {QStringLiteral("p1"), QStringLiteral("hvac.supply_diffuser"), QString(), QPointF(2.0, 3.0), 0.0, {}, true},
        {QStringLiteral("p2"), QStringLiteral("hvac.supply_diffuser"), QString(), QPointF(5.0, 3.0), 0.0, {}, true},
        {QStringLiteral("p3"), QStringLiteral("hvac.supply_diffuser"), QString(), QPointF(8.0, 3.0), 0.0, {}, true}
    };

    QVector<AiSymbolResolveResult> resA, resB;
    for (const AiSymbolPlacement& pl : placements) {
        resA.append(AiSymbolCatalogResolver::resolvePlacement(provA, pl));
        resB.append(AiSymbolCatalogResolver::resolvePlacement(provB, pl));
        QVERIFY(resA.last().ok && resB.last().ok);
        QVERIFY(resA.last().symbol.blockName != resB.last().symbol.blockName);
        QVERIFY(resA.last().symbol.graphicsTag != resB.last().symbol.graphicsTag);
        // Physical world anchor matches across mm vs in authoring
        QVERIFY(std::abs(resA.last().resolvedWorldAnchorMeters.x() - resB.last().resolvedWorldAnchorMeters.x()) < 1e-6);
        QVERIFY(std::abs(resA.last().resolvedWorldAnchorMeters.y() - resB.last().resolvedWorldAnchorMeters.y()) < 1e-6);
    }

    const QMap<QString, int> boqA = AiSymbolCatalogResolver::extractRoleBoq(resA);
    const QMap<QString, int> boqB = AiSymbolCatalogResolver::extractRoleBoq(resB);
    QCOMPARE(boqA.value(QStringLiteral("hvac.supply_diffuser")), 3);
    QCOMPARE(boqB.value(QStringLiteral("hvac.supply_diffuser")), 3);

    // Missing mandatory block MUST NOT silently substitute sym_gost_diffuser_round
    AiSymbolPlacement missingPl;
    missingPl.placementId = QStringLiteral("p_fire");
    missingPl.role = QStringLiteral("hvac.supply_diffuser");
    missingPl.preferredSymbolId = QStringLiteral("sym_gost_diffuser_fire");
    missingPl.mandatory = true;
    const AiSymbolResolveResult missingRes = AiSymbolCatalogResolver::resolvePlacement(provA, missingPl);
    QVERIFY(!missingRes.ok);
    QCOMPARE(missingRes.errorCode, QStringLiteral("missing_mandatory_symbol"));
    QVERIFY(!missingRes.silentFallbackUsed);

    // Template asset import validation: DXF, DOCX succeed; invalid magic, semver, unit, license fail
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dxfPath = QDir(tmp.path()).filePath(QStringLiteral("valid_tpl.dxf"));
    QFile df(dxfPath);
    QVERIFY(df.open(QIODevice::WriteOnly | QIODevice::Truncate));
    df.write("0\r\nSECTION\r\n2\r\nENTITIES\r\n0\r\nENDSEC\r\n0\r\nEOF\r\n");
    df.close();

    AiSymbolDescriptor tplMeta = symA;
    tplMeta.symbolId = QStringLiteral("tpl_dxf_1");
    const AiTemplateImportResult okDxf = provA.importTemplateAsset(dxfPath, tplMeta);
    QVERIFY2(okDxf.ok, qPrintable(okDxf.errorMessage));
    QCOMPARE(okDxf.detectedFormat, QStringLiteral("dxf"));

    const QString docxPath = QDir(tmp.path()).filePath(QStringLiteral("valid_tpl.docx"));
    const QJsonObject builtDocx = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), docxPath},
        {QStringLiteral("code"), QStringLiteral("TPL-1")},
        {QStringLiteral("intro_text"), QStringLiteral("Template validation stub")}
    });
    QVERIFY(builtDocx.value(QStringLiteral("ok")).toBool());
    AiSymbolDescriptor docxMeta = symA;
    docxMeta.symbolId = QStringLiteral("tpl_docx_1");
    const AiTemplateImportResult okDocx = provA.importTemplateAsset(docxPath, docxMeta);
    QVERIFY2(okDocx.ok, qPrintable(okDocx.errorMessage));
    QCOMPARE(okDocx.detectedFormat, QStringLiteral("docx"));

    // Corrupted DWT magic header -> invalid_asset_format
    const QString badDwt = QDir(tmp.path()).filePath(QStringLiteral("bad_tpl.dwt"));
    QFile bf(badDwt);
    QVERIFY(bf.open(QIODevice::WriteOnly | QIODevice::Truncate));
    bf.write("NOT_A_DWG_MAGIC");
    bf.close();
    AiSymbolDescriptor dwtMeta = symA;
    dwtMeta.symbolId = QStringLiteral("tpl_dwt_bad");
    const AiTemplateImportResult failMagic = provA.importTemplateAsset(badDwt, dwtMeta);
    QVERIFY(!failMagic.ok);
    QCOMPARE(failMagic.errorCode, QStringLiteral("invalid_asset_format"));

    // Invalid semver / ambiguous unit / missing license
    AiSymbolDescriptor badUnitMeta = symA;
    badUnitMeta.symbolId = QStringLiteral("bad_unit_sym");
    badUnitMeta.unitId = QStringLiteral("oz"); // ambiguous mass, not Length
    QVERIFY(!provA.registerSymbol(badUnitMeta));

    AiSymbolDescriptor badLicMeta = symA;
    badLicMeta.symbolId = QStringLiteral("bad_lic_sym");
    badLicMeta.licenseTerms = QStringLiteral("restricted_prohibited");
    QVERIFY(!provA.registerSymbol(badLicMeta));
}

void tst_AiIntl::testInt08TwoInternalProfilesDeliverableSetAndNonCertificationManifest()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QJsonObject projectInput{
        {QStringLiteral("document_code"), QStringLiteral("EP-2026-HVAC")},
        {QStringLiteral("project_name"), QStringLiteral("Pilot Engineering Hub")},
        {QStringLiteral("drawing_title"), QStringLiteral("Ventilation Plan L1")},
        {QStringLiteral("intro_text"), QStringLiteral("Coherent deliverable set generated under internal verification profile.")},
        {QStringLiteral("stamp_fields"), QJsonObject{
            {QStringLiteral("document_code"), QStringLiteral("EP-2026-HVAC")},
            {QStringLiteral("drawing_title"), QStringLiteral("Ventilation Plan L1")},
            {QStringLiteral("project_name"), QStringLiteral("Pilot Engineering Hub")},
            {QStringLiteral("organization"), QStringLiteral("Pilot Org")},
            {QStringLiteral("chief_engineer"), QStringLiteral("Lead Eng")}
        }},
        {QStringLiteral("has_iul_sheet"), true},
        {QStringLiteral("booklet_size_mb"), 24.5}
    };

    const AiDeliverableProfileSpec gostSpec = AiPilotProfileKit::internalGostBaselineProfile();
    const AiDeliverableProfileSpec euroSpec = AiPilotProfileKit::internalEuroPilotProfile();

    const AiPilotDeliverableResult gostRes = AiPilotPackageBuilder::buildVerifiedDeliverableSet(
        gostSpec, projectInput, QDir(tmp.path()).filePath(QStringLiteral("gost_pkg")));
    QVERIFY2(gostRes.ok, qPrintable(gostRes.errorMessage));
    QVERIFY(QFileInfo::exists(gostRes.docxPath));
    QVERIFY(QFileInfo::exists(gostRes.dwgPath));
    QVERIFY(QFileInfo::exists(gostRes.manifestPath));
    QCOMPARE(gostRes.manifestJson.value(QStringLiteral("drawing_profile_id")).toString(), QStringLiteral("gost_spds_2020"));
    QCOMPARE(gostRes.manifestJson.value(QStringLiteral("certified")).toBool(), false);
    QVERIFY(!gostRes.manifestJson.value(QStringLiteral("completed_checks")).toArray().isEmpty());
    QVERIFY(!gostRes.manifestJson.value(QStringLiteral("excluded_checks")).toArray().isEmpty());

    const AiPilotDeliverableResult euroRes = AiPilotPackageBuilder::buildVerifiedDeliverableSet(
        euroSpec, projectInput, QDir(tmp.path()).filePath(QStringLiteral("euro_pkg")));
    QVERIFY2(euroRes.ok, qPrintable(euroRes.errorMessage));
    QVERIFY(QFileInfo::exists(euroRes.docxPath));
    QVERIFY(QFileInfo::exists(euroRes.dwgPath));
    QVERIFY(QFileInfo::exists(euroRes.manifestPath));
    QCOMPARE(euroRes.manifestJson.value(QStringLiteral("profile_id")).toString(), QStringLiteral("internal_euro_pilot"));
    QCOMPARE(euroRes.manifestJson.value(QStringLiteral("drawing_profile_id")).toString(), QStringLiteral("internal_euro_pilot"));
    QCOMPARE(euroRes.manifestJson.value(QStringLiteral("projection_system")).toString(), QStringLiteral("EPSG:25832"));
    QCOMPARE(euroRes.manifestJson.value(QStringLiteral("classification_system")).toString(), QStringLiteral("DIN276-Pilot"));
    QCOMPARE(euroRes.manifestJson.value(QStringLiteral("certified")).toBool(), false);
    QVERIFY(euroRes.manifestJson.value(QStringLiteral("certification_disclaimer")).toString().contains(QStringLiteral("certification")));
    QCOMPARE(euroRes.manifestJson.value(QStringLiteral("artifacts")).toArray().size(), 2);
}

void tst_AiIntl::testInt09ComplexScriptsBidiCjkLegacyEncodingsFontFallbackAndDocxRoundtrip()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Bilingual RU/EN table + RTL Arabic with numbers + CJK DOCX roundtrip without lost chars
    const QString docxPath = QDir(tmp.path()).filePath(QStringLiteral("int09_multilingual.docx"));
    const AiMultilingualDocxCheck docxCheck = AiComplexScriptEngine::verifyMultilingualDocxRoundtrip(docxPath);
    QVERIFY2(docxCheck.ok, qPrintable(docxCheck.errorMessage));
    QVERIFY(!docxCheck.hasCharacterLoss);
    QVERIFY(docxCheck.bilingualTablePreserved);
    QVERIFY(docxCheck.rtlWithNumbersPreserved);
    QVERIFY(docxCheck.cjkPreserved);
    QVERIFY(docxCheck.diagnostics.hasRtl);
    QVERIFY(docxCheck.diagnostics.hasCjk);
    QVERIFY(docxCheck.diagnostics.hasCyrillic);
    QVERIFY(docxCheck.diagnostics.needsBiDiLayout);

    // BiDi control stripping for PDF/text search
    const QString pdfWithBidiMarks = QString::fromUtf8("\xE2\x80\x8Fمخطط 250 م3\xE2\x80\x8E");
    const QString searchNorm = AiComplexScriptEngine::extractSearchableTextFromPdfLiteral(pdfWithBidiMarks);
    QVERIFY(searchNorm.contains(QStringLiteral("مخطط 250")));

    // 2. Font substitution diagnostics & vertical metrics
    const AiFontSubstitutionDiagnostics gostOnCjk =
        AiComplexScriptEngine::diagnoseFontCoverage(QStringLiteral("GOST type A"), QStringLiteral("暖通空调 3500"));
    QVERIFY(gostOnCjk.substitutionOccurred);
    QVERIFY(gostOnCjk.missingScripts.contains(QStringLiteral("CJK")));
    QCOMPARE(gostOnCjk.fallbackFont, QStringLiteral("Noto Sans CJK SC"));
    QVERIFY(gostOnCjk.diagnosticMessage.contains(QStringLiteral("substitution")));

    const AiFontSubstitutionDiagnostics gostOnRtl =
        AiComplexScriptEngine::diagnoseFontCoverage(QStringLiteral("GOST type A"), QStringLiteral("مخطط 250"));
    QVERIFY(gostOnRtl.substitutionOccurred);
    QVERIFY(gostOnRtl.missingScripts.contains(QStringLiteral("RTL")));
    QCOMPARE(gostOnRtl.fallbackFont, QStringLiteral("Noto Naskh Arabic"));

    const AiFontSubstitutionDiagnostics notoOnCjk =
        AiComplexScriptEngine::diagnoseFontCoverage(QStringLiteral("Noto Sans CJK SC"), QStringLiteral("暖通空调 3500"));
    QVERIFY(!notoOnCjk.substitutionOccurred);
    QVERIFY(notoOnCjk.missingScripts.isEmpty());

    const AiScriptDiagnostics cjkMetrics = AiComplexScriptEngine::analyzeText(QStringLiteral("暖通空调平面图"));
    const AiScriptDiagnostics latinMetrics = AiComplexScriptEngine::analyzeText(QStringLiteral("HVAC Plan"));
    QVERIFY(cjkMetrics.recommendedLineHeightFactor > latinMetrics.recommendedLineHeightFactor);

    // 3. Legacy encodings: CP1251, CP1252, and UTF-16LE CJK
    // "Чертёж №1" in Windows-1251: Ч=0xD7 е=0xE5 р=0xF0 т=0xF2 ё=0xB8 ж=0xE6 ' '=0x20 №=0xB9 1=0x31
    const QByteArray cp1251Bytes("\xD7\xE5\xF0\xF2\xB8\xE6 \xB9" "1");
    const AiLegacyDecodeResult ruLegacy =
        AiComplexScriptEngine::decodeLegacyBytes(cp1251Bytes, QStringLiteral("windows-1251"));
    QVERIFY(ruLegacy.lossless);
    QCOMPARE(ruLegacy.decodedText, QStringLiteral("Чертёж №1"));

    // "Maßstab — €" in Windows-1252: ß=0xDF, —=0x97, €=0x80
    const QByteArray cp1252Bytes("Ma\xDFstab \x97 \x80");
    const AiLegacyDecodeResult deLegacy =
        AiComplexScriptEngine::decodeLegacyBytes(cp1252Bytes, QStringLiteral("cp1252"));
    QVERIFY(deLegacy.lossless);
    QCOMPARE(deLegacy.decodedText, QStringLiteral("Maßstab — €"));

    // UTF-16LE CJK "风量" (U+98CE U+91CF -> CE 98 CF 91)
    const QByteArray utf16CjkBytes("\xCE\x98\xCF\x91", 4);
    const AiLegacyDecodeResult cjkLegacy =
        AiComplexScriptEngine::decodeLegacyBytes(utf16CjkBytes, QStringLiteral("utf-16le"));
    QVERIFY(cjkLegacy.lossless);
    QCOMPARE(cjkLegacy.decodedText, QStringLiteral("风量"));
}

void tst_AiIntl::testInt10ProfileSdkScaffoldConflictDiffRollbackAndReproducibility()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString repoRoot = tmp.path();

    // 1. Independent engineer scaffolds v1.0.0 custom profile pack without modifying Core
    AiProfileScaffoldRequest reqV1;
    reqV1.packId = QStringLiteral("partner-nordic");
    reqV1.version = QStringLiteral("1.0.0");
    reqV1.displayName = QStringLiteral("Nordic Partner Profile v1");
    reqV1.organizationName = QStringLiteral("Nordic Design AS");
    reqV1.targetMarket = QStringLiteral("NO-SE");
    reqV1.unitSystem = QStringLiteral("metric_iso");
    reqV1.classificationSystem = QStringLiteral("NS3451");
    reqV1.drawingProfileJson = QJsonObject{
        {QStringLiteral("margins_mm"), QJsonObject{{QStringLiteral("left"), 18.0}, {QStringLiteral("right"), 8.0}, {QStringLiteral("top"), 8.0}, {QStringLiteral("bottom"), 8.0}}},
        {QStringLiteral("docx_include_gost_frame"), false},
        {QStringLiteral("docx_title_prefix"), QStringLiteral("[Nordic-v1] ")}
    };
    reqV1.auditRulesJson = QJsonObject{
        {QStringLiteral("max_booklet_file_size_mb"), 50.0}
    };

    const AiProfileScaffoldResult scaf1 = AiProfileSdkKit::scaffoldProfilePack(repoRoot, reqV1);
    QVERIFY2(scaf1.ok, qPrintable(scaf1.errorMessage));
    QCOMPARE(scaf1.fingerprintSha256.size(), 64);

    AiStandardsPackManager mgr(repoRoot);
    const AiStandardsUpdateStageResult act1 = mgr.activateInitialSnapshot({
        {QStringLiteral("partner-nordic"), QStringLiteral("1.0.0")}
    });
    QVERIFY2(act1.ok, qPrintable(act1.errorMessage));
    const AiStandardsSnapshotLoadResult snapV1 = mgr.openRuntimeSnapshot();
    QVERIFY(snapV1.ok);

    // Build v1 deliverable DOCX from pinned drawing_profile asset
    const QJsonObject profObjV1 = QJsonDocument::fromJson(
        snapV1.snapshot.readPinnedAsset(QStringLiteral("partner-nordic"), QStringLiteral("drawing_profile"))).object();
    const QString docxV1 = QDir(repoRoot).filePath(QStringLiteral("nordic_v1.docx"));
    const QJsonObject builtV1 = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), docxV1},
        {QStringLiteral("standard_profile"), profObjV1},
        {QStringLiteral("code"), QStringLiteral("ND-100")},
        {QStringLiteral("title"), QStringLiteral("Ventilation Basis")},
        {QStringLiteral("intro_text"), QStringLiteral("Nordic edition v1.")}
    });
    QVERIFY(builtV1.value(QStringLiteral("ok")).toBool());
    QString err;
    const QJsonObject canonV1 = AiDrawingStandardProfile::extractCanonicalStampFieldsFromDocx(docxV1, &err);
    QCOMPARE(canonV1.value(QStringLiteral("organization")).toString(), QStringLiteral("Nordic Design AS"));
    QCOMPARE(canonV1.value(QStringLiteral("drawing_title")).toString(), QStringLiteral("[Nordic-v1] Ventilation Basis"));

    // 2. Scaffold edition v2.0.0 with changed org, margins, and max_booklet_file_size_mb, install between launches
    AiProfileScaffoldRequest reqV2 = reqV1;
    reqV2.version = QStringLiteral("2.0.0");
    reqV2.displayName = QStringLiteral("Nordic Partner Profile v2");
    reqV2.organizationName = QStringLiteral("Nordic Design Group ASA");
    reqV2.drawingProfileJson = QJsonObject{
        {QStringLiteral("margins_mm"), QJsonObject{{QStringLiteral("left"), 20.0}, {QStringLiteral("right"), 10.0}, {QStringLiteral("top"), 10.0}, {QStringLiteral("bottom"), 10.0}}},
        {QStringLiteral("docx_include_gost_frame"), false},
        {QStringLiteral("docx_title_prefix"), QStringLiteral("[Nordic-v2] ")}
    };
    reqV2.auditRulesJson = QJsonObject{
        {QStringLiteral("max_booklet_file_size_mb"), 120.0}
    };
    const AiProfileScaffoldResult scaf2 = AiProfileSdkKit::scaffoldProfilePack(repoRoot, reqV2);
    QVERIFY2(scaf2.ok, qPrintable(scaf2.errorMessage));

    QVERIFY(mgr.stageUpdateBetweenLaunches({{QStringLiteral("partner-nordic"), QStringLiteral("2.0.0")}}).ok);
    const AiStandardsSnapshotLoadResult snapV2 = mgr.applyPendingUpdateAtStartup();
    QVERIFY(snapV2.ok);
    QCOMPARE(snapV2.snapshot.pack(QStringLiteral("partner-nordic")).version, QStringLiteral("2.0.0"));

    // 3. Diff v1.0.0 vs v2.0.0 detects modified assets and exact changed fields
    const AiPackEditionDiff diffRes = AiProfileSdkKit::diffPackEditions(
        repoRoot, QStringLiteral("partner-nordic"), QStringLiteral("1.0.0"), QStringLiteral("2.0.0"));
    QVERIFY2(diffRes.ok, qPrintable(diffRes.errorMessage));
    QVERIFY(diffRes.modifiedAssets.contains(QStringLiteral("assets/drawing_profile.json")));
    QVERIFY(diffRes.modifiedAssets.contains(QStringLiteral("assets/audit_rules.json")));
    QVERIFY(diffRes.changedDrawingFields.contains(QStringLiteral("organization_name")));
    QVERIFY(diffRes.changedDrawingFields.contains(QStringLiteral("margins_mm")));
    QVERIFY(diffRes.changedRuleFields.contains(QStringLiteral("max_booklet_file_size_mb")));

    // 4. Rollback to local v1.0.0 reproduces identical pack fingerprint and identical DOCX stamp output
    const AiStandardsSnapshotLoadResult rolled = AiProfileSdkKit::rollbackToLocalVersion(
        repoRoot, {{QStringLiteral("partner-nordic"), QStringLiteral("1.0.0")}});
    QVERIFY2(rolled.ok, qPrintable(rolled.errorMessage));
    QCOMPARE(rolled.snapshot.pack(QStringLiteral("partner-nordic")).version, QStringLiteral("1.0.0"));
    QCOMPARE(rolled.snapshot.pack(QStringLiteral("partner-nordic")).fingerprintSha256, scaf1.fingerprintSha256);

    const QJsonObject profObjRolled = QJsonDocument::fromJson(
        rolled.snapshot.readPinnedAsset(QStringLiteral("partner-nordic"), QStringLiteral("drawing_profile"))).object();
    const QString docxRolled = QDir(repoRoot).filePath(QStringLiteral("nordic_v1_reproduced.docx"));
    QVERIFY(AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), docxRolled},
        {QStringLiteral("standard_profile"), profObjRolled},
        {QStringLiteral("code"), QStringLiteral("ND-100")},
        {QStringLiteral("title"), QStringLiteral("Ventilation Basis")},
        {QStringLiteral("intro_text"), QStringLiteral("Nordic edition v1.")}
    }).value(QStringLiteral("ok")).toBool());
    const QJsonObject canonRolled = AiDrawingStandardProfile::extractCanonicalStampFieldsFromDocx(docxRolled, &err);
    QCOMPARE(canonRolled, canonV1);

    // 5. Conflict check across incompatible dependency versions
    AiProfileScaffoldRequest baseV1, baseV2, dep1, dep2;
    baseV1.packId = QStringLiteral("sdk-base"); baseV1.version = QStringLiteral("1.0.0");
    baseV2.packId = QStringLiteral("sdk-base"); baseV2.version = QStringLiteral("2.0.0");
    QVERIFY(AiProfileSdkKit::scaffoldProfilePack(repoRoot, baseV1).ok);
    QVERIFY(AiProfileSdkKit::scaffoldProfilePack(repoRoot, baseV2).ok);

    dep1.packId = QStringLiteral("addon-a"); dep1.version = QStringLiteral("1.0.0");
    dep1.dependencies = {{QStringLiteral("sdk-base"), QStringLiteral("^1.0.0")}};
    dep2.packId = QStringLiteral("addon-b"); dep2.version = QStringLiteral("1.0.0");
    dep2.dependencies = {{QStringLiteral("sdk-base"), QStringLiteral("^2.0.0")}};
    QVERIFY(AiProfileSdkKit::scaffoldProfilePack(repoRoot, dep1).ok);
    QVERIFY(AiProfileSdkKit::scaffoldProfilePack(repoRoot, dep2).ok);

    const AiStandardsUpdateStageResult conflict = AiProfileSdkKit::checkPackConflicts(repoRoot, {
        {QStringLiteral("addon-a"), QStringLiteral("1.0.0")},
        {QStringLiteral("addon-b"), QStringLiteral("1.0.0")}
    });
    QVERIFY(!conflict.ok);
    QCOMPARE(conflict.errorCode, AiStandardsPackErrorCode::DependencyConflict);
}

void tst_AiIntl::testGlob01To05LayeredPromptToolFilteringHostContractAndIsoAsmeBridge()
{
    struct MockGlobHost final : public IAiHostBridge {
        QString profile = QStringLiteral("RU_GOST");
        QString lang = QStringLiteral("ru");
        QString addendum;
        QSet<QString> hidden;
        QString activeStandardsProfileId() const override { return profile; }
        QString activeLocaleLanguage() const override { return lang; }
        QString hostSystemPromptAddendum() const override { return addendum; }
        QSet<QString> hiddenToolNamesForProfile(const QString &standardsProfileId) const override
        {
            Q_UNUSED(standardsProfileId);
            return hidden;
        }
    };

    auto extractToolNames = [](const QJsonArray &openAiTools) -> QSet<QString> {
        QSet<QString> names;
        for (const QJsonValue &v : openAiTools) {
            const QString n = v.toObject().value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString();
            if (!n.isEmpty()) names.insert(n);
        }
        return names;
    };

    // 1. GLOB01: Neutral Core layer has NO VProject / 783/pr; standards layer varies by profile
    const QString coreEn = AiDomainGuide::coreSystemPromptLayer(false, QStringLiteral("en"));
    const QString coreRu = AiDomainGuide::coreSystemPromptLayer(false, QStringLiteral("ru"));
    QVERIFY(!coreEn.contains(QStringLiteral("VProject"), Qt::CaseInsensitive));
    QVERIFY(!coreRu.contains(QStringLiteral("VProject"), Qt::CaseInsensitive));
    QVERIFY(!coreEn.contains(QStringLiteral("783/"), Qt::CaseInsensitive));
    QVERIFY(!coreRu.contains(QStringLiteral("783/"), Qt::CaseInsensitive));

    const QString layerIso = AiDomainGuide::standardsSystemPromptLayer(QStringLiteral("ISO_5457"), false, QStringLiteral("en"));
    const QString layerAsme = AiDomainGuide::standardsSystemPromptLayer(QStringLiteral("ASME_Y14"), false, QStringLiteral("en"));
    const QString layerGost = AiDomainGuide::standardsSystemPromptLayer(QStringLiteral("RU_GOST"), false, QStringLiteral("en"));
    const QString layerUniv = AiDomainGuide::standardsSystemPromptLayer(QStringLiteral("UNIVERSAL"), false, QStringLiteral("en"));
    QVERIFY(layerIso.contains(QStringLiteral("ISO 5457")));
    QVERIFY(layerAsme.contains(QStringLiteral("ASME Y14")));
    QVERIFY(layerGost.contains(QStringLiteral("RU_GOST")));
    QVERIFY(layerUniv.contains(QStringLiteral("Universal")));

    bool rec = false;
    QCOMPARE(AiDomainGuide::normalizeStandardsProfileId(QStringLiteral("iso-5457"), &rec), QStringLiteral("ISO_5457"));
    QVERIFY(rec);
    QCOMPARE(AiDomainGuide::normalizeStandardsProfileId(QStringLiteral("UNKNOWN_X"), &rec), QStringLiteral("RU_GOST"));
    QVERIFY(!rec);

    IAiHostBridge *prevHost = AiHostRegistry::host();
    MockGlobHost mockHost;
    mockHost.profile = QStringLiteral("ISO_5457");
    mockHost.lang = QStringLiteral("en");
    mockHost.addendum = QStringLiteral("CUSTOM_HOST_ADDENDUM_GLOB01");
    mockHost.hidden = {QStringLiteral("check_web_norms")};
    AiHostRegistry::setHost(&mockHost);
    auto restoreHost = qScopeGuard([prevHost]() {
        AiHostRegistry::setHost(prevHost);
    });

    const QString assembled = AiDomainGuide::assembleLayeredSystemPrompt(false);
    QVERIFY(assembled.contains(QStringLiteral("ISO 5457")));
    QVERIFY(assembled.contains(QStringLiteral("CUSTOM_HOST_ADDENDUM_GLOB01")));
    QVERIFY(AiDomainGuide::builtInGuide().contains(QStringLiteral("CUSTOM_HOST_ADDENDUM_GLOB01")));

    // 2. GLOB02: Tool filtering excludes RU-only expertise/IUL tools & host-hidden tools outside RU_GOST,
    //    while keeping toolDefinitions() and coreToolDescriptors() unfiltered, and neutralizes schema descriptions.
    AiAgentService svc;
    const QSet<QString> isoNames = extractToolNames(svc.openAiToolDefinitions(false));
    QVERIFY(isoNames.contains(QStringLiteral("build_dwg_drawing")));
    QVERIFY(!isoNames.contains(QStringLiteral("generate_iul_docx")));
    QVERIFY(!isoNames.contains(QStringLiteral("assemble_expertise_booklet")));
    QVERIFY(!isoNames.contains(QStringLiteral("parse_expertise_remarks")));
    QVERIFY(!isoNames.contains(QStringLiteral("build_expertise_response_docx")));
    QVERIFY(!isoNames.contains(QStringLiteral("check_web_norms")));

    const QSet<QString> isoGroupNames = extractToolNames(
        svc.openAiToolDefinitionsForGroups(false, {QStringLiteral("expertise_pdf")}));
    QVERIFY(!isoGroupNames.contains(QStringLiteral("generate_iul_docx")));
    QVERIFY(!isoGroupNames.contains(QStringLiteral("assemble_expertise_booklet")));

    const QSet<QString> gostNames = extractToolNames(
        svc.openAiToolDefinitionsForProfile(false, QStringLiteral("RU_GOST")));
    QVERIFY(gostNames.contains(QStringLiteral("generate_iul_docx")));
    QVERIFY(gostNames.contains(QStringLiteral("assemble_expertise_booklet")));
    QVERIFY(gostNames.contains(QStringLiteral("parse_expertise_remarks")));
    QVERIFY(gostNames.contains(QStringLiteral("build_expertise_response_docx")));
    QVERIFY(!gostNames.contains(QStringLiteral("check_web_norms")));

    // Raw definitions and access descriptor table remain intact
    bool rawHasIul = false;
    for (const QJsonValue &v : svc.toolDefinitions()) {
        if (v.toObject().value(QStringLiteral("name")).toString() == QLatin1String("generate_iul_docx")) {
            rawHasIul = true;
            break;
        }
    }
    QVERIFY(rawHasIul);
    bool policyHasIul = false;
    for (const AiToolDescriptor &td : AiToolAccessPolicy::coreToolDescriptors()) {
        if (td.name == QLatin1String("generate_iul_docx")) {
            policyHasIul = true;
            break;
        }
    }
    QVERIFY(policyHasIul);

    // Zero hardcoded VProject wording inside core tool schema descriptions
    for (const QJsonValue &v : AiAgentService::coreToolDefinitions()) {
        const QString serialized = QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
        QVERIFY2(!serialized.contains(QStringLiteral("VProject"), Qt::CaseSensitive),
                 qPrintable(serialized));
    }

    // 3. GLOB03-05: AiDrawingStandardProfile factories, roundtrip, and AiDwgEngine bridge
    const AiDrawingStandardProfile isoProf = AiDrawingStandardProfile::iso5457Default();
    QCOMPARE(isoProf.standardFamily, QStringLiteral("ISO_5457"));
    QCOMPARE(isoProf.projectionAngle, QStringLiteral("first_angle"));
    QCOMPARE(isoProf.marginRightMm, 10.0);
    QVERIFY(!isoProf.docxIncludeGostFrame);

    const AiDrawingStandardProfile asmeProf = AiDrawingStandardProfile::asmeY14Default(true);
    QCOMPARE(asmeProf.standardFamily, QStringLiteral("ASME_Y14"));
    QCOMPARE(asmeProf.projectionAngle, QStringLiteral("third_angle"));
    QCOMPARE(asmeProf.unitSystem, QStringLiteral("imperial_arch"));
    QCOMPARE(asmeProf.marginLeftMm, 12.7);
    QVERIFY(asmeProf.paperFormats.contains(QStringLiteral("ANSI_B")));

    AiDrawingStandardProfile parsedAsme;
    QString parseErr;
    QVERIFY2(AiDrawingStandardProfile::fromJson(asmeProf.toJson(), parsedAsme, &parseErr), qPrintable(parseErr));
    QCOMPARE(parsedAsme.standardFamily, QStringLiteral("ASME_Y14"));
    QCOMPARE(parsedAsme.unitSystem, QStringLiteral("imperial_arch"));
    QCOMPARE(parsedAsme.projectionAngle, QStringLiteral("third_angle"));

    bool recInvalid = true;
    AiDrawingStandardProfile::forStandardId(QStringLiteral("UNKNOWN_STD_77"), &recInvalid);
    QVERIFY(!recInvalid);

    // Error case: unknown standard_profile rejected by AiDwgEngine
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    const QJsonObject badRes = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), QDir(tmp.path()).filePath(QStringLiteral("bad_std.dwg"))},
        {QStringLiteral("standard_profile"), QStringLiteral("BAD_PROFILE_XYZ")},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("from"), QJsonArray{0, 0}}, {QStringLiteral("to"), QJsonArray{1000, 0}}}
        }}
    });
    QVERIFY(!badRes.value(QStringLiteral("ok")).toBool());

    // Success case: neutral 'sheet' + ISO_5457 profile propagated end-to-end
    const QString isoDwgPath = QDir(tmp.path()).filePath(QStringLiteral("bridge_iso5457.dwg"));
    const QJsonObject isoBuild = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), isoDwgPath},
        {QStringLiteral("standard_profile"), QStringLiteral("ISO_5457")},
        {QStringLiteral("scale"), QStringLiteral("1:50")},
        {QStringLiteral("code"), QStringLiteral("BR-5457")},
        {QStringLiteral("name"), QStringLiteral("Frame Sample")},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("rect")}, {QStringLiteral("x"), 0}, {QStringLiteral("y"), 0}, {QStringLiteral("width"), 3000}, {QStringLiteral("height"), 2000}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("dimension")}, {QStringLiteral("kind"), QStringLiteral("linear")}, {QStringLiteral("p1"), QJsonArray{0, 0}}, {QStringLiteral("p2"), QJsonArray{3000, 0}}, {QStringLiteral("offset"), -500}}
        }},
        {QStringLiteral("sheet"), QJsonObject{
            {QStringLiteral("format"), QStringLiteral("A3")},
            {QStringLiteral("landscape"), true}
        }}
    });
    QVERIFY2(isoBuild.value(QStringLiteral("ok")).toBool(),
             qPrintable(isoBuild.value(QStringLiteral("error")).toString()));
    const QJsonObject isoBuildRes = isoBuild.value(QStringLiteral("result")).toObject();
    QCOMPARE(isoBuildRes.value(QStringLiteral("standard_profile")).toObject().value(QStringLiteral("standard_family")).toString(),
             QStringLiteral("ISO_5457"));
}

void tst_AiIntl::testCadx03ParametricSymbolCatalogGostIsoAsmeAndDwgBridge()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    // 1. Built-in catalogs and profile symbol resolution across RU_GOST, ISO_5457, ASME_Y14, UNIVERSAL
    AiSymbolPlacement lmPlace;
    lmPlace.role = QStringLiteral("level_mark");
    lmPlace.worldPositionMeters = QPointF(1.0, 2.0);

    const AiSymbolResolveResult gostLm = AiSymbolCatalogResolver::resolveForProfile(QStringLiteral("RU_GOST"), lmPlace);
    QVERIFY2(gostLm.ok, qPrintable(gostLm.errorMessage));
    QCOMPARE(gostLm.symbol.blockName, QStringLiteral("SPDS_LEVEL_MARK"));
    QCOMPARE(gostLm.symbol.unitId, QStringLiteral("mm"));

    AiSymbolPlacement lmIsoPlace = lmPlace;
    lmIsoPlace.worldPositionMeters = QPointF(4.0, 2.0);
    const AiSymbolResolveResult isoLm = AiSymbolCatalogResolver::resolveForProfile(QStringLiteral("ISO_5457"), lmIsoPlace);
    QVERIFY2(isoLm.ok, qPrintable(isoLm.errorMessage));
    QCOMPARE(isoLm.symbol.blockName, QStringLiteral("ISO_LEVEL_MARK"));
    QCOMPARE(isoLm.symbol.unitId, QStringLiteral("mm"));

    const AiSymbolResolveResult univLm = AiSymbolCatalogResolver::resolveForProfile(QStringLiteral("UNIVERSAL"), lmIsoPlace);
    QVERIFY2(univLm.ok, qPrintable(univLm.errorMessage));
    QCOMPARE(univLm.symbol.blockName, QStringLiteral("ISO_LEVEL_MARK"));
    QCOMPARE(univLm.symbol.unitId, QStringLiteral("mm"));

    AiSymbolPlacement lmAsmePlace = lmPlace;
    lmAsmePlace.worldPositionMeters = QPointF(7.0, 2.0);
    const AiSymbolResolveResult asmeLm = AiSymbolCatalogResolver::resolveForProfile(QStringLiteral("ASME_Y14"), lmAsmePlace);
    QVERIFY2(asmeLm.ok, qPrintable(asmeLm.errorMessage));
    QCOMPARE(asmeLm.symbol.blockName, QStringLiteral("ASME_LEVEL_MARK"));
    QCOMPARE(asmeLm.symbol.unitId, QStringLiteral("in"));

    AiSymbolPlacement axAsmePlace;
    axAsmePlace.role = QStringLiteral("axis_bubble");
    axAsmePlace.worldPositionMeters = QPointF(10.0, 2.0);
    const AiSymbolResolveResult asmeAx = AiSymbolCatalogResolver::resolveForProfile(QStringLiteral("ASME_Y14"), axAsmePlace);
    QVERIFY2(asmeAx.ok, qPrintable(asmeAx.errorMessage));
    QCOMPARE(asmeAx.symbol.blockName, QStringLiteral("ASME_AXIS_BUBBLE"));

    const QJsonObject gostSpec = AiSymbolCatalogResolver::toDwgInsertSpec(gostLm, 100.0, QStringLiteral("IR_Отметки"));
    const QJsonObject isoSpec = AiSymbolCatalogResolver::toDwgInsertSpec(isoLm, 100.0, QStringLiteral("SYM_ISO"));
    const QJsonObject asmeSpec = AiSymbolCatalogResolver::toDwgInsertSpec(asmeLm, 100.0, QStringLiteral("SYM_ASME"));
    const QJsonObject asmeAxSpec = AiSymbolCatalogResolver::toDwgInsertSpec(asmeAx, 100.0, QStringLiteral("SYM_ASME"));
    QVERIFY(!gostSpec.isEmpty() && !isoSpec.isEmpty() && !asmeSpec.isEmpty() && !asmeAxSpec.isEmpty());
    QCOMPARE(gostSpec.value(QStringLiteral("pos")).toArray().at(0).toDouble(), 1000.0);

    // 2. Error case: unknown symbol role rejects cleanly (no silent substitution)
    AiSymbolPlacement badPlace;
    badPlace.role = QStringLiteral("nonexistent_symbol_role_999");
    badPlace.worldPositionMeters = QPointF(0.0, 0.0);
    const AiSymbolResolveResult badRes = AiSymbolCatalogResolver::resolveForProfile(QStringLiteral("ISO_5457"), badPlace);
    QVERIFY(!badRes.ok);
    QVERIFY(AiSymbolCatalogResolver::toDwgInsertSpec(badRes).isEmpty());

    // 3. Bridge into DwgBuilder and verify all standard-specific blocks exist in DWG
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString symDwgPath = QDir(tmp.path()).filePath(QStringLiteral("cadx03_symbol_bridge.dwg"));
    const QJsonObject buildResp = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), symDwgPath},
        {QStringLiteral("units"), QStringLiteral("mm")},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("entities"), QJsonArray{gostSpec, isoSpec, asmeSpec, asmeAxSpec}}
    });
    QVERIFY2(buildResp.value(QStringLiteral("ok")).toBool(false),
             qPrintable(buildResp.value(QStringLiteral("error")).toString()));

    const QJsonObject inspResp = AiDwgEngine::inspectDwg(QJsonObject{
        {QStringLiteral("file_path"), symDwgPath}
    });
    QVERIFY2(inspResp.value(QStringLiteral("ok")).toBool(false),
             qPrintable(inspResp.value(QStringLiteral("error")).toString()));
    const QByteArray inspBytes = QJsonDocument(inspResp).toJson(QJsonDocument::Compact);
    QVERIFY(inspBytes.contains("SPDS_LEVEL_MARK"));
    QVERIFY(inspBytes.contains("ISO_LEVEL_MARK"));
    QVERIFY(inspBytes.contains("ASME_LEVEL_MARK"));
    QVERIFY(inspBytes.contains("ASME_AXIS_BUBBLE"));
}

QTEST_MAIN(tst_AiIntl)
#include "tst_AiIntl.moc"
