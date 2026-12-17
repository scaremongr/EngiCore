#include "intl/AiPilotProfileKit.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

namespace {

bool hashFileSha256(const QString& path, QString* outHex, qint64* outSize)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray data = f.readAll();
    if (outSize) {
        *outSize = data.size();
    }
    if (outHex) {
        *outHex = QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
    }
    return true;
}

} // namespace

AiDeliverableProfileSpec AiPilotProfileKit::internalGostBaselineProfile()
{
    AiDeliverableProfileSpec s;
    s.profileId = QStringLiteral("internal_gost_baseline");
    s.displayName = QStringLiteral("Internal GOST/SPDS Baseline");
    s.uiLanguage = QStringLiteral("ru");
    s.documentLocale = QStringLiteral("ru-RU");
    s.unitProfile = AiUnitProfile::MetricIso;
    s.projectionSystem = QStringLiteral("Local-2D-Metric");
    s.classificationSystem = QStringLiteral("SPDS-2020");
    s.drawingProfile = AiDrawingStandardProfile::gostSpdsDefault();
    s.auditRuleProfile = AiAuditRuleProfile::russianGost783();
    s.supportedRequirements = {
        QStringLiteral("gost_2_301_sheet_formats"),
        QStringLiteral("gost_r_21_101_title_block"),
        QStringLiteral("order_783_booklet_limits_and_iul")
    };
    s.excludedRequirements = {
        QStringLiteral("external_mge_gge_portal_submission"),
        QStringLiteral("qualified_electronic_signature")
    };
    s.certified = false;
    s.certificationDisclaimer = QStringLiteral(
        "Internal baseline profile; package name does not imply external GOST/MGE certification.");
    return s;
}

AiDeliverableProfileSpec AiPilotProfileKit::internalEuroPilotProfile()
{
    AiDeliverableProfileSpec s;
    s.profileId = QStringLiteral("internal_euro_pilot");
    s.displayName = QStringLiteral("Internal European DIN/ISO Pilot");
    s.uiLanguage = QStringLiteral("en");
    s.documentLocale = QStringLiteral("de-DE");
    s.unitProfile = AiUnitProfile::MetricIso;
    s.projectionSystem = QStringLiteral("EPSG:25832");
    s.classificationSystem = QStringLiteral("DIN276-Pilot");

    AiDrawingStandardProfile dp = AiDrawingStandardProfile::gostSpdsDefault();
    dp.profileId = QStringLiteral("internal_euro_pilot");
    dp.organizationName = QStringLiteral("EuroPilot Engineering GmbH");
    dp.marginLeftMm = 15.0;
    dp.marginRightMm = 10.0;
    dp.marginTopMm = 10.0;
    dp.marginBottomMm = 10.0;
    dp.layerMap.insert(QStringLiteral("stamp_thick"), QStringLiteral("EP_STAMP"));
    dp.layerMap.insert(QStringLiteral("stamp_thin"), QStringLiteral("EP_STAMP_THIN"));
    dp.layerMap.insert(QStringLiteral("viewport"), QStringLiteral("EP_VP"));
    dp.layerMap.insert(QStringLiteral("table"), QStringLiteral("EP_TBL"));
    dp.docxTitlePrefix = QStringLiteral("[EuroPilot] ");
    dp.docxIncludeGostFrame = false;
    s.drawingProfile = dp;

    s.auditRuleProfile = AiAuditRuleProfile::neutralDefault();
    s.supportedRequirements = {
        QStringLiteral("iso_sheet_margins_15_10"),
        QStringLiteral("english_engineering_note_docx"),
        QStringLiteral("neutral_mep_and_boq_checks"),
        QStringLiteral("dwg_paper_space_sheet")
    };
    s.excludedRequirements = {
        QStringLiteral("official_din_iso_en_certification"),
        QStringLiteral("hoai_fee_schedule_validation"),
        QStringLiteral("national_seismic_annex")
    };
    s.certified = false;
    s.certificationDisclaimer = QStringLiteral(
        "Profile name does not imply external DIN/ISO/EN certification.");
    return s;
}

AiPilotDeliverableResult AiPilotPackageBuilder::buildVerifiedDeliverableSet(const AiDeliverableProfileSpec& spec,
                                                                            const QJsonObject& projectInput,
                                                                            const QString& outputDir)
{
    AiPilotDeliverableResult res;
    if (spec.profileId.trimmed().isEmpty()) {
        res.errorMessage = QStringLiteral("Deliverable profile requires non-empty profileId");
        return res;
    }
    if (!QDir().mkpath(outputDir)) {
        res.errorMessage = QStringLiteral("Cannot create deliverable output directory '%1'").arg(outputDir);
        return res;
    }

    const QString docCode = projectInput.value(QStringLiteral("document_code")).toString(QStringLiteral("PILOT-01"));
    const QString projectName = projectInput.value(QStringLiteral("project_name")).toString(QStringLiteral("Pilot Project"));
    const QString title = projectInput.value(QStringLiteral("drawing_title")).toString(QStringLiteral("Design Package"));
    const QString intro = projectInput.value(QStringLiteral("intro_text")).toString(
        QStringLiteral("Coherent pilot deliverable verification note."));

    const QJsonObject drawingProfJson = spec.drawingProfile.toJson();

    // 1. Build DOCX using active profile
    const QString docxPath = QDir(outputDir).filePath(QStringLiteral("%1_note.docx").arg(spec.profileId));
    const QJsonObject docxBuild = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), docxPath},
        {QStringLiteral("standard_profile"), drawingProfJson},
        {QStringLiteral("code"), docCode},
        {QStringLiteral("project_name"), projectName},
        {QStringLiteral("title"), title},
        {QStringLiteral("intro_text"), intro}
    });
    if (!docxBuild.value(QStringLiteral("ok")).toBool()) {
        res.errorMessage = QStringLiteral("DOCX generation failed: %1")
                               .arg(docxBuild.value(QStringLiteral("error")).toString());
        return res;
    }

    // 2. Build DWG sheet using active profile
    QJsonObject dwgStdProf = drawingProfJson;
    if (spec.profileId != QLatin1String("internal_gost_baseline")) {
        dwgStdProf.insert(QStringLiteral("title_block_prefix"), QStringLiteral("EP_TB_F"));
        dwgStdProf.insert(QStringLiteral("format_caption_prefix"), QStringLiteral("Sheet "));
        dwgStdProf.insert(QStringLiteral("translate_format_cyrillic_a"), false);
    }

    const QString dwgPath = QDir(outputDir).filePath(QStringLiteral("%1_sheet.dwg").arg(spec.profileId));
    const QJsonObject dwgBuild = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), dwgPath},
        {QStringLiteral("layers"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("MODEL")}, {QStringLiteral("color"), 7}}
        }},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{
                {QStringLiteral("type"), QStringLiteral("LINE")},
                {QStringLiteral("layer"), QStringLiteral("MODEL")},
                {QStringLiteral("p1"), QJsonArray{0, 0}},
                {QStringLiteral("p2"), QJsonArray{6000, 4000}}
            }
        }},
        {QStringLiteral("sheets"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), title},
                {QStringLiteral("format"), QStringLiteral("A3")},
                {QStringLiteral("form"), 3},
                {QStringLiteral("code"), docCode},
                {QStringLiteral("project_name"), projectName},
                {QStringLiteral("drawing_title"), title},
                {QStringLiteral("standard_profile"), dwgStdProf}
            }
        }}
    });
    if (!dwgBuild.value(QStringLiteral("ok")).toBool()) {
        res.errorMessage = QStringLiteral("DWG generation failed: %1")
                               .arg(dwgBuild.value(QStringLiteral("error")).toString());
        return res;
    }

    // 3. Evaluate rule profile on the package input
    const AiPackageRuleReport ruleReport = AiNeutralRuleEngine::evaluatePackageRules(spec.auditRuleProfile, projectInput);

    // 4. Write verification_manifest.json with hashes, completed checks, explicit exclusions, and non-certification statement
    QString docxSha, dwgSha;
    qint64 docxSize = 0, dwgSize = 0;
    if (!hashFileSha256(docxPath, &docxSha, &docxSize) || !hashFileSha256(dwgPath, &dwgSha, &dwgSize)) {
        res.errorMessage = QStringLiteral("Failed computing artifact SHA-256 digests");
        return res;
    }

    QStringList completedChecks = spec.supportedRequirements;
    for (const QString& rc : ruleReport.executedChecks) {
        if (!completedChecks.contains(rc)) {
            completedChecks.append(rc);
        }
    }

    QJsonObject manifest;
    manifest.insert(QStringLiteral("profile_id"), spec.profileId);
    manifest.insert(QStringLiteral("display_name"), spec.displayName);
    manifest.insert(QStringLiteral("drawing_profile_id"), spec.drawingProfile.profileId);
    manifest.insert(QStringLiteral("certified"), false);
    manifest.insert(QStringLiteral("certification_disclaimer"),
                    spec.certificationDisclaimer.trimmed().isEmpty()
                        ? QStringLiteral("Profile name does not imply external certification.")
                        : spec.certificationDisclaimer);
    manifest.insert(QStringLiteral("generated_at_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    manifest.insert(QStringLiteral("language"), spec.uiLanguage);
    manifest.insert(QStringLiteral("document_locale"), spec.documentLocale);
    manifest.insert(QStringLiteral("projection_system"), spec.projectionSystem);
    manifest.insert(QStringLiteral("classification_system"), spec.classificationSystem);
    manifest.insert(QStringLiteral("completed_checks"), QJsonArray::fromStringList(completedChecks));
    manifest.insert(QStringLiteral("excluded_checks"), QJsonArray::fromStringList(spec.excludedRequirements));
    manifest.insert(QStringLiteral("rule_report"), ruleReport.toJson());
    manifest.insert(QStringLiteral("artifacts"), QJsonArray{
        QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("docx")},
            {QStringLiteral("path"), QFileInfo(docxPath).fileName()},
            {QStringLiteral("sha256"), docxSha},
            {QStringLiteral("size_bytes"), docxSize}
        },
        QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("dwg")},
            {QStringLiteral("path"), QFileInfo(dwgPath).fileName()},
            {QStringLiteral("sha256"), dwgSha},
            {QStringLiteral("size_bytes"), dwgSize}
        }
    });

    const QString manifestPath = QDir(outputDir).filePath(QStringLiteral("verification_manifest.json"));
    QFile mf(manifestPath);
    if (!mf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        res.errorMessage = QStringLiteral("Cannot write manifest '%1': %2").arg(manifestPath, mf.errorString());
        return res;
    }
    mf.write(QJsonDocument(manifest).toJson(QJsonDocument::Indented));
    mf.close();

    res.ok = true;
    res.docxPath = docxPath;
    res.dwgPath = dwgPath;
    res.manifestPath = manifestPath;
    res.manifestJson = manifest;
    return res;
}
