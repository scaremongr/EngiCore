#include "AiAgentService.h"
#include "AiCadOfficeEngine.h"
#include "AiCliSubscriptionBackend.h"
#include "AiContextCompactor.h"
#include "AiDeliverableEngine.h"
#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "AiEvalEngine.h"
#include "AiEvalStore.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiReconciliationEngine.h"
#include "AiTestFixtures.h"
#include "AiWordProEngine.h"
#include "artifacts/AiDraftTransaction.h"
#include "artifacts/AiWorkspaceOverlay.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiEditSelfVerificationGate.h"
#include "runtime/AiModelTransport.h"
#include "runtime/AiRunContext.h"
#include "runtime/AiSpecialistDelegator.h"
#include "runtime/AiToolCatalog.h"

#include <QCoreApplication>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

struct BuildListParityResult {
    bool ok = false;
    QStringList missingInCmake;
    QStringList missingInPri;
    QStringList missingOnDisk;
    QString error;
};

QString findRepoRoot()
{
    QStringList starts;
    starts << QDir::currentPath() << QCoreApplication::applicationDirPath();
    for (const QString &start : starts) {
        QDir dir(start);
        for (int i = 0; i < 8; ++i) {
            if (QFileInfo::exists(dir.filePath(QStringLiteral("CMakeLists.txt")))
                && QFileInfo::exists(dir.filePath(QStringLiteral("src/core/AiCore.pri")))
                && QFileInfo::exists(dir.filePath(QStringLiteral("src/ui/AiCoreUi.pri")))) {
                return dir.absolutePath();
            }
            if (!dir.cdUp()) break;
        }
    }
    return {};
}

QSet<QString> extractCmakeList(const QString &cmakeText, const QString &varName)
{
    QSet<QString> out;
    const QRegularExpression re(
        QStringLiteral(R"(set\s*\(\s*%1\b([^)]*)\))").arg(QRegularExpression::escape(varName)),
        QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch m = re.match(cmakeText);
    if (!m.hasMatch()) return out;
    const QRegularExpression itemRe(QStringLiteral(R"(\bsrc/[^\s#)]+)"));
    auto it = itemRe.globalMatch(m.captured(1));
    while (it.hasNext()) {
        out.insert(it.next().captured(0).trimmed());
    }
    return out;
}

QSet<QString> extractPriList(const QString &priText, const QString &varName, const QString &prefix)
{
    QSet<QString> out;
    const QRegularExpression re(
        QStringLiteral(R"(\b%1\s*\+=\s*(.*?)(?:\r?\n\r?\n|\r?\n[A-Z_]+\s*\+=|\r?\nwin32|\z))")
            .arg(QRegularExpression::escape(varName)),
        QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch m = re.match(priText);
    if (!m.hasMatch()) return out;
    const QRegularExpression itemRe(QStringLiteral(R"(\$\$PWD/([^\s\\]+))"));
    auto it = itemRe.globalMatch(m.captured(1));
    while (it.hasNext()) {
        out.insert(prefix + it.next().captured(1).trimmed());
    }
    return out;
}

BuildListParityResult checkBuildListParity(const QString &cmakeText,
                                           const QString &priText,
                                           const QString &cmakeVar,
                                           const QString &priVar,
                                           const QString &priPrefix,
                                           const QString &repoRoot)
{
    BuildListParityResult r;
    const QSet<QString> cmakeItems = extractCmakeList(cmakeText, cmakeVar);
    const QSet<QString> priItems = extractPriList(priText, priVar, priPrefix);
    if (cmakeItems.isEmpty() || priItems.isEmpty()) {
        r.error = QStringLiteral("Failed to parse %1 (%2) vs %3 (%4)")
                      .arg(cmakeVar)
                      .arg(cmakeItems.size())
                      .arg(priVar)
                      .arg(priItems.size());
        return r;
    }

    for (const QString &item : priItems) {
        if (!cmakeItems.contains(item)) r.missingInCmake.append(item);
    }
    for (const QString &item : cmakeItems) {
        if (!priItems.contains(item)) r.missingInPri.append(item);
    }
    if (!repoRoot.isEmpty()) {
        const QSet<QString> allItems = cmakeItems | priItems;
        for (const QString &item : allItems) {
            if (!QFileInfo::exists(QDir(repoRoot).filePath(item))) {
                r.missingOnDisk.append(item);
            }
        }
    }
    r.missingInCmake.sort();
    r.missingInPri.sort();
    r.missingOnDisk.sort();
    r.ok = r.missingInCmake.isEmpty() && r.missingInPri.isEmpty() && r.missingOnDisk.isEmpty();
    return r;
}

QString readTextFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return QString::fromUtf8(f.readAll());
}

} // namespace

class tst_AiWave3Aci : public QObject
{
    Q_OBJECT

private slots:
    void testW301BuildParityAndRepoListsValid();
    void testW301BuildParityDetectsMissingEntry();
    void testW301Wave3HarnessDwgCoreAndTempIsolation();
    void testW302OutputAndInputPathAliasesAcrossAllToolGroups();
    void testW302UniversalScaleAndProfileNormalization();
    void testW302StandaloneStripsHostDbFieldsAndCustomHostKeepsThem();
    void testW302UnknownArgumentDiagnosticsAndLevenshteinSuggestions();
    void testW303DomainGuideCookbooksAndFallback();
    void testW303DynamicPromptActiveGroupsAndVisionFlag();
    void testW303CompactAndCliSchemaPreservesSemanticsAndBudget();
    void testW303SchemasFreeOfInternalCardPrefixesAndCleanEnglish();
    void testW304AutonomousEndToEndBuildInspectModifyAuditPublishInPlace();
    void testW304PlanStagingEndToEndVirtualOverlayAndApprove();
    void testW304NoEffectiveChangesErrorCancelAndBoundaryPreservesOriginalByteForByte();
    void testW304DraftTransactionBackupAndRollback();
    void testW305ToolCatalogSyncAutoActivationAndRequestToolGroup();
    void testW305RunnerMalformedJsonRepairVisionForwardingCotRecoveryAndOverlay();
    void testW305VerificationLedgerSelfHealingAndCorrectiveTurn();
    void testW305HonestLoopGuardMultiFileAuditAndDistinctErrors();
    void testW305EvalEngineUnifiedCoreRunnerExecutionAndCancellation();
    void testW306EngineeringFactsLedgerCompactionAndJsonLocators();
    void testW306SpilledToolOutputSessionConfinementAndPaging();
    void testW306DelegateEngineeringTaskWriteIsolationBudgetAndRecursion();
    void testW307McpServerAutonomousWorkspaceToolsVisionAndBoundary();
    void testW307McpServerPromptsListAndGetDomainGuide();
    void testW307McpServerReadonlyPlanAndLocalPilotModes();
    void testW308CoordinateAnchorsBuildModifyAndInvalidError();
    void testW309PersistentDaemonSessionAndInspector();
    void testW310ModernJsTrimRemapAndTableEdit();
    void testW311QualityTopologyMepAndSmallPartAutoDim();
    void testW314WordOffEnginesExcelFormulaCacheAndPdfCropVision();
    void testW315ReconciliationAttributesHomoglyphsLengthsAndStandaloneTools();
    void testW318EvalCliHonestGradingStressPresetAndBottleneckClassifier();
};

void tst_AiWave3Aci::testW301BuildParityAndRepoListsValid()
{
    const QString root = findRepoRoot();
    QVERIFY2(!root.isEmpty(), "Failed to locate repository root containing CMakeLists.txt and .pri files.");

    const QString cmakeText = readTextFile(QDir(root).filePath(QStringLiteral("CMakeLists.txt")));
    const QString corePriText = readTextFile(QDir(root).filePath(QStringLiteral("src/core/AiCore.pri")));
    const QString uiPriText = readTextFile(QDir(root).filePath(QStringLiteral("src/ui/AiCoreUi.pri")));
    QVERIFY(!cmakeText.isEmpty());
    QVERIFY(!corePriText.isEmpty());
    QVERIFY(!uiPriText.isEmpty());

    const auto coreH = checkBuildListParity(cmakeText, corePriText,
                                            QStringLiteral("AICORE_CORE_HEADERS"),
                                            QStringLiteral("HEADERS"),
                                            QStringLiteral("src/core/"),
                                            root);
    QVERIFY2(coreH.ok, qPrintable(QStringLiteral("Core headers mismatch: err=%1 cmakeMissing=%2 priMissing=%3 diskMissing=%4")
                                      .arg(coreH.error,
                                           coreH.missingInCmake.join(QLatin1Char(',')),
                                           coreH.missingInPri.join(QLatin1Char(',')),
                                           coreH.missingOnDisk.join(QLatin1Char(',')))));

    const auto coreS = checkBuildListParity(cmakeText, corePriText,
                                            QStringLiteral("AICORE_CORE_SOURCES"),
                                            QStringLiteral("SOURCES"),
                                            QStringLiteral("src/core/"),
                                            root);
    QVERIFY2(coreS.ok, qPrintable(QStringLiteral("Core sources mismatch: err=%1 cmakeMissing=%2 priMissing=%3 diskMissing=%4")
                                      .arg(coreS.error,
                                           coreS.missingInCmake.join(QLatin1Char(',')),
                                           coreS.missingInPri.join(QLatin1Char(',')),
                                           coreS.missingOnDisk.join(QLatin1Char(',')))));

    const auto uiH = checkBuildListParity(cmakeText, uiPriText,
                                          QStringLiteral("AICORE_UI_HEADERS"),
                                          QStringLiteral("HEADERS"),
                                          QStringLiteral("src/ui/"),
                                          root);
    QVERIFY2(uiH.ok, qPrintable(QStringLiteral("UI headers mismatch: err=%1 cmakeMissing=%2 priMissing=%3 diskMissing=%4")
                                    .arg(uiH.error,
                                         uiH.missingInCmake.join(QLatin1Char(',')),
                                         uiH.missingInPri.join(QLatin1Char(',')),
                                         uiH.missingOnDisk.join(QLatin1Char(',')))));

    const auto uiS = checkBuildListParity(cmakeText, uiPriText,
                                          QStringLiteral("AICORE_UI_SOURCES"),
                                          QStringLiteral("SOURCES"),
                                          QStringLiteral("src/ui/"),
                                          root);
    QVERIFY2(uiS.ok, qPrintable(QStringLiteral("UI sources mismatch: err=%1 cmakeMissing=%2 priMissing=%3 diskMissing=%4")
                                    .arg(uiS.error,
                                         uiS.missingInCmake.join(QLatin1Char(',')),
                                         uiS.missingInPri.join(QLatin1Char(',')),
                                         uiS.missingOnDisk.join(QLatin1Char(',')))));
}

void tst_AiWave3Aci::testW301BuildParityDetectsMissingEntry()
{
    const QString fakeCmake = QStringLiteral(
        "set(AICORE_UI_HEADERS\n"
        "    src/ui/Alpha.h\n"
        ")\n");
    const QString fakePri = QStringLiteral(
        "HEADERS += \\\n"
        "    $$PWD/Alpha.h \\\n"
        "    $$PWD/MissingInCmake.h\n");

    const auto mismatch = checkBuildListParity(fakeCmake, fakePri,
                                               QStringLiteral("AICORE_UI_HEADERS"),
                                               QStringLiteral("HEADERS"),
                                               QStringLiteral("src/ui/"),
                                               QString());
    QVERIFY(!mismatch.ok);
    QCOMPARE(mismatch.missingInCmake, QStringList{QStringLiteral("src/ui/MissingInCmake.h")});
    QVERIFY(mismatch.missingInPri.isEmpty());

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const auto missingFile = checkBuildListParity(
        QStringLiteral("set(AICORE_UI_HEADERS\n    src/ui/DoesNotExist.h\n)\n"),
        QStringLiteral("HEADERS += \\\n    $$PWD/DoesNotExist.h\n"),
        QStringLiteral("AICORE_UI_HEADERS"),
        QStringLiteral("HEADERS"),
        QStringLiteral("src/ui/"),
        tmp.path());
    QVERIFY(!missingFile.ok);
    QCOMPARE(missingFile.missingOnDisk, QStringList{QStringLiteral("src/ui/DoesNotExist.h")});
}

void tst_AiWave3Aci::testW301Wave3HarnessDwgCoreAndTempIsolation()
{
    QString exe;
    QString err;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(exe));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString sampleDwg = QDir(tmp.path()).filePath(QStringLiteral("w301_probe.dwg"));
    QVERIFY2(AiTestFixtures::createSampleDwgWithAttrsAndText(sampleDwg, &err), qPrintable(err));
    const AiTestFileSnapshot snap = AiTestFixtures::snapshotFile(sampleDwg);
    QVERIFY(snap.exists);
    QVERIFY(snap.size > 0);
    QVERIFY(!snap.sha256.isEmpty());
}

void tst_AiWave3Aci::testW302OutputAndInputPathAliasesAcrossAllToolGroups()
{
    auto norm = [](const QString &tool, const QJsonObject &args) {
        return AiAgentService::normalizeToolArguments(tool, args);
    };

    // 1. output_path routes to every specialized output key
    QCOMPARE(norm(QStringLiteral("publish_dwg_album"), {{"output_path", "/tmp/alb.pdf"}})
                 .value(QStringLiteral("output_pdf")).toString(),
             QStringLiteral("/tmp/alb.pdf"));
    QCOMPARE(norm(QStringLiteral("publish_dwg_album"), {{"output_path", "/tmp/alb_dir"}})
                 .value(QStringLiteral("output_dir")).toString(),
             QStringLiteral("/tmp/alb_dir"));
    QCOMPARE(norm(QStringLiteral("coordinate_project_drawings"), {{"output_path", "/tmp/coord.dwg"}})
                 .value(QStringLiteral("output_dwg")).toString(),
             QStringLiteral("/tmp/coord.dwg"));
    QCOMPARE(norm(QStringLiteral("analyze_mep_network"), {{"output_path", "/tmp/mep.dwg"}})
                 .value(QStringLiteral("output_annotated_dwg")).toString(),
             QStringLiteral("/tmp/mep.dwg"));
    QCOMPARE(norm(QStringLiteral("diff_dwg_drawings"), {{"output_path", "/tmp/diff.dwg"}})
                 .value(QStringLiteral("output_revcloud_path")).toString(),
             QStringLiteral("/tmp/diff.dwg"));
    QCOMPARE(norm(QStringLiteral("extract_ifc_boq"), {{"output_path", "/tmp/boq.xlsx"}})
                 .value(QStringLiteral("output_xlsx")).toString(),
             QStringLiteral("/tmp/boq.xlsx"));
    QCOMPARE(norm(QStringLiteral("audit_ifc_model"), {{"output_path", "/tmp/audit.xlsx"}})
                 .value(QStringLiteral("export_report_xlsx")).toString(),
             QStringLiteral("/tmp/audit.xlsx"));
    QCOMPARE(norm(QStringLiteral("extract_dwg_boq"), {{"output_path", "/tmp/spec.dwg"}})
                 .value(QStringLiteral("output_spec_dwg")).toString(),
             QStringLiteral("/tmp/spec.dwg"));
    QCOMPARE(norm(QStringLiteral("package_dwg_etransmit"), {{"output_path", "/tmp/pkg.zip"}})
                 .value(QStringLiteral("output_zip_path")).toString(),
             QStringLiteral("/tmp/pkg.zip"));
    QCOMPARE(norm(QStringLiteral("extract_dwg_data"), {{"output_path", "/tmp/data.csv"}})
                 .value(QStringLiteral("output_csv_path")).toString(),
             QStringLiteral("/tmp/data.csv"));
    QCOMPARE(norm(QStringLiteral("extract_dwg_data"), {{"output_path", "/tmp/data.json"}})
                 .value(QStringLiteral("output_json_path")).toString(),
             QStringLiteral("/tmp/data.json"));
    QCOMPARE(norm(QStringLiteral("build_cad_3d"), {{"output_path", "/tmp/out3d"}})
                 .value(QStringLiteral("output_dir")).toString(),
             QStringLiteral("/tmp/out3d"));

    // 2. Reverse output aliasing
    QCOMPARE(norm(QStringLiteral("build_dwg_drawing"), {{"output_dwg", "/tmp/plan.dwg"}})
                 .value(QStringLiteral("output_path")).toString(),
             QStringLiteral("/tmp/plan.dwg"));
    QCOMPARE(norm(QStringLiteral("build_excel_pro"), {{"output_xlsx", "/tmp/spec.xlsx"}})
                 .value(QStringLiteral("output_path")).toString(),
             QStringLiteral("/tmp/spec.xlsx"));

    // 3. Diff/compare old/new input path aliasing
    const QJsonObject cmpNorm = norm(QStringLiteral("compare_document_versions"),
                                     {{"old_file_path", "a.dwg"}, {"new_file_path", "b.dwg"}});
    QCOMPARE(cmpNorm.value(QStringLiteral("file_path_old")).toString(), QStringLiteral("a.dwg"));
    QCOMPARE(cmpNorm.value(QStringLiteral("file_path_new")).toString(), QStringLiteral("b.dwg"));
    QVERIFY(!cmpNorm.contains(QStringLiteral("old_file_path")));

    const QJsonObject diffNorm = norm(QStringLiteral("diff_dwg_drawings"),
                                      {{"old_file_path", "v1.dwg"}, {"new_file_path", "v2.dwg"}});
    QCOMPARE(diffNorm.value(QStringLiteral("file_old")).toString(), QStringLiteral("v1.dwg"));
    QCOMPARE(diffNorm.value(QStringLiteral("file_new")).toString(), QStringLiteral("v2.dwg"));

    const QJsonObject redlineNorm = norm(QStringLiteral("generate_word_redline"),
                                         {{"file_path_old", "r1.docx"}, {"file_path_new", "r2.docx"}});
    QCOMPARE(redlineNorm.value(QStringLiteral("old_file_path")).toString(), QStringLiteral("r1.docx"));
    QCOMPARE(redlineNorm.value(QStringLiteral("new_file_path")).toString(), QStringLiteral("r2.docx"));

    // 4. files[] string-array and object-array normalization + anyOf schema validity
    const QJsonObject iulNorm = norm(QStringLiteral("generate_iul_docx"),
                                     {{"files", QJsonArray{QStringLiteral("a.pdf")}}});
    QCOMPARE(iulNorm.value(QStringLiteral("files")).toArray().at(0).toObject().value(QStringLiteral("file_path")).toString(),
             QStringLiteral("a.pdf"));

    const QJsonObject iulSingle = norm(QStringLiteral("generate_iul_docx"),
                                       {{"file_path", "single.pdf"}});
    QVERIFY(!iulSingle.contains(QStringLiteral("file_path")));
    QCOMPARE(iulSingle.value(QStringLiteral("files")).toArray().at(0).toObject().value(QStringLiteral("file_path")).toString(),
             QStringLiteral("single.pdf"));

    const QJsonObject auditNorm = norm(QStringLiteral("audit_project_consistency"),
                                       {{"files", QJsonArray{QStringLiteral("p.dwg")}}});
    QCOMPARE(auditNorm.value(QStringLiteral("files")).toArray().at(0).toObject().value(QStringLiteral("file_path")).toString(),
             QStringLiteral("p.dwg"));

    const QJsonObject boqNorm = norm(QStringLiteral("extract_dwg_boq"),
                                     {{"files", QJsonArray{QJsonObject{{"file_path", "b.dwg"}}}}});
    QCOMPARE(boqNorm.value(QStringLiteral("files")).toArray().at(0).toString(), QStringLiteral("b.dwg"));

    AiAgentService svc;
    const QList<AiProviderSchemaIssue> issues = AiToolCatalog::lintProviderSchemas(svc.toolDefinitions());
    QVERIFY2(issues.isEmpty(), qPrintable(issues.isEmpty() ? QString() : issues.first().message));
}

void tst_AiWave3Aci::testW302UniversalScaleAndProfileNormalization()
{
    bool ok = false;
    QVERIFY(qAbs(AiAgentService::parseUniversalScaleDenominator(QStringLiteral("1:100"), -1.0, &ok) - 100.0) < 1e-6);
    QVERIFY(ok);
    QVERIFY(qAbs(AiAgentService::parseUniversalScaleDenominator(QStringLiteral("2:1"), -1.0, &ok) - 0.5) < 1e-6);
    QVERIFY(ok);
    QVERIFY(qAbs(AiAgentService::parseUniversalScaleDenominator(QStringLiteral("5:1"), -1.0, &ok) - 0.2) < 1e-6);
    QVERIFY(ok);
    QVERIFY(qAbs(AiAgentService::parseUniversalScaleDenominator(QStringLiteral("100"), -1.0, &ok) - 100.0) < 1e-6);
    QVERIFY(ok);
    QVERIFY(qAbs(AiAgentService::parseUniversalScaleDenominator(100.0, -1.0, &ok) - 100.0) < 1e-6);
    QVERIFY(ok);
    QVERIFY(qAbs(AiAgentService::parseUniversalScaleDenominator(QStringLiteral("М 1:50"), -1.0, &ok) - 50.0) < 1e-6);
    QVERIFY(ok);
    QVERIFY(qAbs(AiAgentService::parseUniversalScaleDenominator(QStringLiteral("1/25"), -1.0, &ok) - 25.0) < 1e-6);
    QVERIFY(ok);
    QVERIFY(qAbs(AiAgentService::parseUniversalScaleDenominator(0.01, -1.0, &ok) - 100.0) < 1e-6);
    QVERIFY(ok);

    // Invalid scale inputs
    for (const QJsonValue &bad : QList<QJsonValue>{QStringLiteral("abc"), QStringLiteral("-5"), QStringLiteral("1:0"), QString()}) {
        ok = true;
        QCOMPARE(AiAgentService::parseUniversalScaleDenominator(bad, 42.0, &ok), 42.0);
        QVERIFY(!ok);
    }

    // Coercion in normalizeToolArguments (string -> number and number -> string)
    const QJsonObject sliceNorm = AiAgentService::normalizeToolArguments(
        QStringLiteral("slice_ifc_to_dwg"), {{"scale", "1:100"}});
    QVERIFY(sliceNorm.value(QStringLiteral("scale")).isDouble());
    QVERIFY(qAbs(sliceNorm.value(QStringLiteral("scale")).toDouble() - 100.0) < 1e-6);

    const QJsonObject cad3dNorm = AiAgentService::normalizeToolArguments(
        QStringLiteral("build_cad_3d"), {{"scale", "2:1"}});
    QVERIFY(cad3dNorm.value(QStringLiteral("scale")).isDouble());
    QVERIFY(qAbs(cad3dNorm.value(QStringLiteral("scale")).toDouble() - 0.5) < 1e-6);

    const QJsonObject diffScaleNorm = AiAgentService::normalizeToolArguments(
        QStringLiteral("diff_dwg_drawings"), {{"scale", "1:50"}});
    QVERIFY(qAbs(diffScaleNorm.value(QStringLiteral("scale_denominator")).toDouble() - 50.0) < 1e-6);

    const QJsonObject buildScale50 = AiAgentService::normalizeToolArguments(
        QStringLiteral("build_dwg_drawing"), {{"scale", 50}});
    QCOMPARE(buildScale50.value(QStringLiteral("scale")).toString(), QStringLiteral("1:50"));

    const QJsonObject modScale2x = AiAgentService::normalizeToolArguments(
        QStringLiteral("modify_dwg_geometry"), {{"scale", 0.5}});
    QCOMPARE(modScale2x.value(QStringLiteral("scale")).toString(), QStringLiteral("2:1"));

    // Bidirectional standard_profile <-> standards_profile + ISO_GENERIC -> ISO_5457
    const QJsonObject buildProf = AiAgentService::normalizeToolArguments(
        QStringLiteral("build_dwg_drawing"), {{"standards_profile", "ISO_GENERIC"}});
    QCOMPARE(buildProf.value(QStringLiteral("standard_profile")).toString(), QStringLiteral("ISO_5457"));
    QVERIFY(!buildProf.contains(QStringLiteral("standards_profile")));

    const QJsonObject sliceProf = AiAgentService::normalizeToolArguments(
        QStringLiteral("slice_ifc_to_dwg"), {{"standard_profile", "ISO_GENERIC"}});
    QCOMPARE(sliceProf.value(QStringLiteral("standards_profile")).toString(), QStringLiteral("ISO_5457"));

    const QJsonObject bogusProf = AiAgentService::normalizeToolArguments(
        QStringLiteral("build_dwg_drawing"), {{"standard_profile", "BOGUS_STD"}});
    QCOMPARE(bogusProf.value(QStringLiteral("standard_profile")).toString(), QStringLiteral("BOGUS_STD"));
}

void tst_AiWave3Aci::testW302StandaloneStripsHostDbFieldsAndCustomHostKeepsThem()
{
    AiHostRegistry::setHost(nullptr);
    QVERIFY(!AiHostRegistry::hasCustomHost());

    AiAgentService svc;
    const QJsonArray standaloneDefs = svc.openAiToolDefinitions(false, AiToolScope::All);
    const QJsonArray standaloneGroupDefs = svc.openAiToolDefinitionsForGroups(
        false, {QStringLiteral("dwg_edit"), QStringLiteral("word"), QStringLiteral("excel")});
    const qsizetype standaloneBytes = QJsonDocument(standaloneDefs).toJson(QJsonDocument::Compact).size();

    auto findProps = [](const QJsonArray &defs, const QString &toolName) -> QJsonObject {
        for (const QJsonValue &v : defs) {
            const QJsonObject fn = v.toObject().value(QStringLiteral("function")).toObject();
            if (fn.value(QStringLiteral("name")).toString() == toolName) {
                return fn.value(QStringLiteral("parameters")).toObject().value(QStringLiteral("properties")).toObject();
            }
        }
        return {};
    };

    const QStringList forbiddenInStandalone = {
        QStringLiteral("plot_id"), QStringLiteral("plot_id_old"), QStringLiteral("plot_id_new"),
        QStringLiteral("plot_ids"), QStringLiteral("save_as_new_version"), QStringLiteral("target_project_id"),
        QStringLiteral("type_id"), QStringLiteral("tree_leaf_name"), QStringLiteral("version_comment")
    };
    for (const QJsonValue &v : standaloneDefs) {
        const QJsonObject fn = v.toObject().value(QStringLiteral("function")).toObject();
        const QString tn = fn.value(QStringLiteral("name")).toString();
        const QJsonObject props = fn.value(QStringLiteral("parameters")).toObject().value(QStringLiteral("properties")).toObject();
        for (const QString &fk : forbiddenInStandalone) {
            QVERIFY2(!props.contains(fk), qPrintable(QStringLiteral("Standalone tool %1 leaked host key %2").arg(tn, fk)));
        }
        if (props.contains(QStringLiteral("project_id"))) {
            QVERIFY2(props.value(QStringLiteral("project_id")).toObject().value(QStringLiteral("type")).toString() != QLatin1String("integer"),
                     qPrintable(QStringLiteral("Standalone tool %1 leaked integer project_id").arg(tn)));
        }
    }
    // Group definitions also strip plot_id
    QVERIFY(!findProps(standaloneGroupDefs, QStringLiteral("edit_dwg_attributes")).contains(QStringLiteral("plot_id")));
    // Nested drawings[] / files[] must also not expose plot_id in standalone
    const QJsonObject coordDrawings = findProps(standaloneDefs, QStringLiteral("coordinate_project_drawings"))
                                          .value(QStringLiteral("drawings")).toObject()
                                          .value(QStringLiteral("items")).toObject()
                                          .value(QStringLiteral("properties")).toObject();
    QVERIFY(!coordDrawings.contains(QStringLiteral("plot_id")));
    // String project_id on extract_twin_from_dwg MUST remain!
    QVERIFY(findProps(standaloneDefs, QStringLiteral("extract_twin_from_dwg")).contains(QStringLiteral("project_id")));

    // Register custom mock host -> all host-DB fields must reappear!
    class MockDmsHost final : public IAiHostBridge {};
    MockDmsHost mockHost;
    AiHostRegistry::setHost(&mockHost);
    auto restoreHost = qScopeGuard([]() { AiHostRegistry::setHost(nullptr); });
    QVERIFY(AiHostRegistry::hasCustomHost());

    const QJsonArray hostDefs = svc.openAiToolDefinitions(false, AiToolScope::All);
    const qsizetype hostBytes = QJsonDocument(hostDefs).toJson(QJsonDocument::Compact).size();
    const QJsonObject editAttrsHost = findProps(hostDefs, QStringLiteral("edit_dwg_attributes"));
    QVERIFY(editAttrsHost.contains(QStringLiteral("plot_id")));
    QVERIFY(editAttrsHost.contains(QStringLiteral("save_as_new_version")));
    QVERIFY(editAttrsHost.contains(QStringLiteral("target_project_id")));
    QVERIFY(editAttrsHost.contains(QStringLiteral("type_id")));
    QVERIFY(editAttrsHost.contains(QStringLiteral("tree_leaf_name")));
    QVERIFY2(hostBytes - standaloneBytes >= 15000,
             qPrintable(QStringLiteral("Expected >=15KB schema savings in standalone, got host=%1 standalone=%2")
                            .arg(hostBytes).arg(standaloneBytes)));
}

void tst_AiWave3Aci::testW302UnknownArgumentDiagnosticsAndLevenshteinSuggestions()
{
    AiHostRegistry::setHost(nullptr);
    AiAgentService svc;
    AiToolCatalog catalog(&svc);

    // 1. Positive path: valid args + reserved internal keys pass
    const auto okCheck = AiAgentService::validateTopLevelArguments(
        QStringLiteral("build_dwg_drawing"),
        {{"output_path", "/tmp/x.dwg"}, {"scale", "1:100"}, {"_workspace_output_root", "/tmp"}});
    QVERIFY2(okCheck.ok, qPrintable(okCheck.error));

    // 2. Typo keys fail with Levenshtein suggestions in AiToolCatalog
    const auto typoOut = catalog.validateInvocation(
        QStringLiteral("build_dwg_drawing"),
        {{"outpt_path", "/tmp/x.dwg"}},
        AiToolScope::All,
        {});
    QVERIFY(!typoOut.ok);
    QCOMPARE(typoOut.denialCode, QStringLiteral("unknown_argument"));
    QVERIFY2(typoOut.error.contains(QStringLiteral("output_path")), qPrintable(typoOut.error));

    // 3. Typo keys fail cleanly in AiAgentService::executeTool too
    const QJsonObject execTypo = svc.executeTool(
        QStringLiteral("inspect_dwg"),
        {{"fiel_path", "/tmp/nonexistent.dwg"}});
    QCOMPARE(execTypo.value(QStringLiteral("ok")).toBool(true), false);
    QCOMPARE(execTypo.value(QStringLiteral("denial_code")).toString(), QStringLiteral("unknown_argument"));
    const QJsonArray sugg = execTypo.value(QStringLiteral("suggestions")).toObject().value(QStringLiteral("fiel_path")).toArray();
    QVERIFY2(sugg.contains(QStringLiteral("file_path")), qPrintable(execTypo.value(QStringLiteral("error")).toString()));

    const auto scaleTypo = AiAgentService::validateTopLevelArguments(
        QStringLiteral("build_dwg_drawing"),
        {{"scael", "1:50"}});
    QVERIFY(!scaleTypo.ok);
    QVERIFY(scaleTypo.suggestions.value(QStringLiteral("scael")).toArray().contains(QStringLiteral("scale")));

    // 4. Standalone must NOT suggest hidden plot_id; custom host CAN suggest plot_id
    const auto standalonePlotTypo = AiAgentService::validateTopLevelArguments(
        QStringLiteral("inspect_dwg"),
        {{"plot_di", 123}});
    QVERIFY(!standalonePlotTypo.ok);
    QVERIFY(!standalonePlotTypo.suggestions.value(QStringLiteral("plot_di")).toArray().contains(QStringLiteral("plot_id")));

    class MockDmsHost2 final : public IAiHostBridge {};
    MockDmsHost2 mockHost;
    AiHostRegistry::setHost(&mockHost);
    auto restoreHost = qScopeGuard([]() { AiHostRegistry::setHost(nullptr); });
    const auto hostPlotTypo = AiAgentService::validateTopLevelArguments(
        QStringLiteral("inspect_dwg"),
        {{"plot_di", 123}});
    QVERIFY(!hostPlotTypo.ok);
    QVERIFY(hostPlotTypo.suggestions.value(QStringLiteral("plot_di")).toArray().contains(QStringLiteral("plot_id")));
}

void tst_AiWave3Aci::testW303DomainGuideCookbooksAndFallback()
{
    AiHostRegistry::setHost(nullptr);
    AiAgentService svc;
    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeTrustedProgrammatic();

    const QString fullEn = AiDomainGuide::loadFullGuideForLanguage(QStringLiteral("en"));
    const QString fullRu = AiDomainGuide::loadFullGuideForLanguage(QStringLiteral("ru"));
    QVERIFY(!fullEn.isEmpty());
    QVERIFY(!fullRu.isEmpty());

    const QStringList expectedTopics = {
        QStringLiteral("cad_script"),
        QStringLiteral("dwg_edit"),
        QStringLiteral("twin_3d"),
        QStringLiteral("office_docs"),
        QStringLiteral("engineering_calcs"),
        QStringLiteral("mcp_workspace")
    };
    QCOMPARE(AiDomainGuide::availableCookbookTopics(), expectedTopics);

    for (const QString &topic : expectedTopics) {
        const QString cbEn = AiDomainGuide::guideByTopicForLanguage(topic, QStringLiteral("en"));
        const QString cbRu = AiDomainGuide::guideByTopicForLanguage(topic, QStringLiteral("ru"));
        QVERIFY2(!cbEn.isEmpty() && cbEn.size() < fullEn.size(),
                 qPrintable(QStringLiteral("EN cookbook %1 invalid size: %2 vs full %3").arg(topic).arg(cbEn.size()).arg(fullEn.size())));
        QVERIFY2(!cbRu.isEmpty() && cbRu.size() < fullRu.size(),
                 qPrintable(QStringLiteral("RU cookbook %1 invalid size: %2 vs full %3").arg(topic).arg(cbRu.size()).arg(fullRu.size())));
        QVERIFY2(cbEn != cbRu, qPrintable(QStringLiteral("Cookbook %1 should localize RU vs EN").arg(topic)));
    }

    // cad_script must provide real cad.* API reference and 2 minimal runnable examples
    const QString cadScript = AiDomainGuide::guideByTopicForLanguage(QStringLiteral("cad_script"), QStringLiteral("en"));
    QVERIFY(cadScript.contains(QStringLiteral("cad.subtract")));
    QVERIFY(cadScript.contains(QStringLiteral("cad.addPaperTable")));
    QVERIFY(cadScript.contains(QStringLiteral("cad.geom.dist")));
    QVERIFY(cadScript.count(QStringLiteral("```js")) >= 2);

    // Tool call get_domain_guide(topic="cad_script") and legacy alias "ifc4"
    const QJsonObject cadRes = svc.executeTool(
        QStringLiteral("get_domain_guide"),
        QJsonObject{{QStringLiteral("topic"), QStringLiteral("cad_script")}},
        roCtx);
    QVERIFY(cadRes.value(QStringLiteral("ok")).toBool());
    const QJsonObject cadPayload = cadRes.value(QStringLiteral("result")).toObject();
    QCOMPARE(cadPayload.value(QStringLiteral("matched_cookbook")).toBool(), true);
    QCOMPARE(cadPayload.value(QStringLiteral("source")).toString(), QStringLiteral("cookbook"));
    QVERIFY(cadPayload.value(QStringLiteral("guide")).toString().contains(QStringLiteral("cad.subtract")));
    QVERIFY(cadPayload.value(QStringLiteral("available_topics")).toArray().size() == 6);

    const QJsonObject ifcRes = svc.executeTool(
        QStringLiteral("get_domain_guide"),
        QJsonObject{{QStringLiteral("topic"), QStringLiteral("ifc4")}},
        roCtx);
    QVERIFY(ifcRes.value(QStringLiteral("ok")).toBool());
    const QString ifcText = ifcRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("guide")).toString();
    QVERIFY(ifcText.contains(QStringLiteral("IFCTRIANGULATEDFACESET")));
    QVERIFY(ifcText.contains(QStringLiteral("IFCBOOLEANRESULT")));
    QVERIFY(ifcText.contains(QStringLiteral("build_cad_3d")));

    // Invalid/unknown topic falls back cleanly without crashing and lists available_topics
    const QJsonObject unknownRes = svc.executeTool(
        QStringLiteral("get_domain_guide"),
        QJsonObject{{QStringLiteral("topic"), QStringLiteral("nonexistent_topic_xyz")}},
        roCtx);
    QVERIFY(unknownRes.value(QStringLiteral("ok")).toBool());
    const QJsonObject unknownPayload = unknownRes.value(QStringLiteral("result")).toObject();
    QCOMPARE(unknownPayload.value(QStringLiteral("matched_cookbook")).toBool(), false);
    QVERIFY(!unknownPayload.value(QStringLiteral("guide")).toString().isEmpty());
    QVERIFY(unknownPayload.value(QStringLiteral("available_topics")).toArray().contains(QStringLiteral("cad_script")));
}

void tst_AiWave3Aci::testW303DynamicPromptActiveGroupsAndVisionFlag()
{
    const QRegularExpression cardCodeRe(
        QStringLiteral(R"(\b(ECO0[1-9]|NAT0[1-9]|SYNC0[1-9]|ORCH0[1-9]|BIM3D0[1-9]|GLOB0[1-9]|OFF0[1-9]|INT0[1-9])\b)"));

    // 1. Dynamic prompt with no active groups must NOT advertise inactive domain tools as loaded
    AiSystemPromptOptions emptyOpts;
    emptyOpts.compact = false;
    emptyOpts.language = QStringLiteral("en");
    emptyOpts.standardsProfileId = QStringLiteral("ISO_5457");
    emptyOpts.supportsVision = false;
    emptyOpts.dynamicToolGroups = true;
    emptyOpts.activeToolGroups = {};

    const QString dynEmpty = AiDomainGuide::assembleSystemPrompt(emptyOpts);
    QVERIFY(dynEmpty.contains(QStringLiteral("enable_tool_group")));
    QVERIFY(dynEmpty.contains(QStringLiteral("request_tool_group")));
    for (const char *gid : {"word", "excel", "dwg_analysis", "dwg_edit", "cad_utilities", "bim", "expertise_pdf"}) {
        QVERIFY2(dynEmpty.contains(QLatin1String(gid)), qPrintable(QStringLiteral("Missing group ID %1").arg(QLatin1String(gid))));
    }
    QVERIFY(!dynEmpty.contains(QStringLiteral("build_excel_pro")));
    QVERIFY(!dynEmpty.contains(QStringLiteral("build_gost_docx")));
    QVERIFY(!dynEmpty.contains(QStringLiteral("build_cad_3d")));
    QVERIFY(!dynEmpty.contains(QStringLiteral("Vision PNG")));
    QVERIFY(!dynEmpty.contains(QStringLiteral("render_ifc_views")));
    QVERIFY(!cardCodeRe.match(dynEmpty).hasMatch());

    // 2. Activating dwg_edit and bim adds those workflows and keeps Twin guidance consistent
    AiSystemPromptOptions activeOpts = emptyOpts;
    activeOpts.activeToolGroups = {QStringLiteral("dwg_editing"), QStringLiteral("bim")};
    const QString dynActive = AiDomainGuide::assembleSystemPrompt(activeOpts);
    QVERIFY(dynActive.contains(QStringLiteral("build_dwg_drawing")));
    QVERIFY(dynActive.contains(QStringLiteral("build_project_package_from_twin")));
    QVERIFY(dynActive.contains(QStringLiteral("build_cad_3d")));
    QVERIFY(!dynActive.contains(QStringLiteral("build_excel_pro")));
    QVERIFY(!dynActive.contains(QStringLiteral("Vision PNG")));

    // 3. Russian compact & full prompts with supportsVision=false must also be clean of internal card codes & Vision PNG workflow
    for (bool compact : {false, true}) {
        AiSystemPromptOptions ruOpts;
        ruOpts.compact = compact;
        ruOpts.language = QStringLiteral("ru");
        ruOpts.supportsVision = false;
        ruOpts.dynamicToolGroups = false;
        const QString p = AiDomainGuide::assembleSystemPrompt(ruOpts);
        QVERIFY(!cardCodeRe.match(p).hasMatch());
        QVERIFY(!p.contains(QStringLiteral("Vision PNG")));
        QVERIFY(p.contains(QStringLiteral("build_project_package_from_twin")));
        QVERIFY(p.contains(QStringLiteral("только текст"), Qt::CaseInsensitive));
    }
}

void tst_AiWave3Aci::testW303CompactAndCliSchemaPreservesSemanticsAndBudget()
{
    AiHostRegistry::setHost(nullptr);
    AiAgentService svc;

    const QJsonArray compactAll = svc.openAiToolDefinitions(true, AiToolScope::All);
    auto findFn = [](const QJsonArray &defs, const QString &name) -> QJsonObject {
        for (const QJsonValue &v : defs) {
            const QJsonObject fn = v.toObject().value(QStringLiteral("function")).toObject();
            if (fn.value(QStringLiteral("name")).toString() == name) return fn;
        }
        return {};
    };

    // Compact Economy schema preserves semantic micro-hints and anyOf
    const QJsonObject buildDwgProps = findFn(compactAll, QStringLiteral("build_dwg_drawing"))
                                          .value(QStringLiteral("parameters")).toObject()
                                          .value(QStringLiteral("properties")).toObject();
    QVERIFY(buildDwgProps.value(QStringLiteral("cad_script")).toObject().value(QStringLiteral("description")).toString().contains(QStringLiteral("get_domain_guide(topic='cad_script')")));
    QVERIFY(!buildDwgProps.value(QStringLiteral("scale")).toObject().value(QStringLiteral("description")).toString().isEmpty());

    const QJsonObject readDocProps = findFn(compactAll, QStringLiteral("read_document_content"))
                                         .value(QStringLiteral("parameters")).toObject()
                                         .value(QStringLiteral("properties")).toObject();
    QVERIFY(readDocProps.value(QStringLiteral("start_page")).toObject().value(QStringLiteral("description")).toString().contains(QStringLiteral("1-based")));

    const QJsonObject etransmitProps = findFn(compactAll, QStringLiteral("package_dwg_etransmit"))
                                           .value(QStringLiteral("parameters")).toObject()
                                           .value(QStringLiteral("properties")).toObject();
    QVERIFY(etransmitProps.value(QStringLiteral("files")).toObject().value(QStringLiteral("items")).toObject().contains(QStringLiteral("anyOf")));

    // CLI schema compaction keeps critical hints & anyOf even on tools >550 bytes and stays < 75000 bytes
    const QJsonArray msgs{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("Engineer")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Inspect drawing")}}
    };
    const QString cliPrompt = AiCliSubscriptionBackend::buildPromptForCli(msgs, compactAll, false);
    qInfo().noquote() << QStringLiteral("W3-03 CLI prompt bytes: %1").arg(cliPrompt.toUtf8().size());
    QVERIFY2(cliPrompt.toUtf8().size() < 75000,
             qPrintable(QStringLiteral("CLI prompt exceeded 75000 bytes: %1").arg(cliPrompt.toUtf8().size())));
    QVERIFY(cliPrompt.contains(QStringLiteral("get_domain_guide(topic='cad_script')")));
    QVERIFY(cliPrompt.contains(QStringLiteral("1-based")));
    QVERIFY(cliPrompt.contains(QStringLiteral("anyOf")));
    QVERIFY(cliPrompt.contains(QStringLiteral("\"enum\"")));
}

void tst_AiWave3Aci::testW303SchemasFreeOfInternalCardPrefixesAndCleanEnglish()
{
    AiAgentService svc;
    const QJsonArray defs = svc.coreToolDefinitions();
    const QRegularExpression cardCodeRe(
        QStringLiteral(R"(\b(ECO0[1-9]|NAT0[1-9]|SYNC0[1-9]|ORCH0[1-9]|BIM3D0[1-9]|GLOB0[1-9]|OFF0[1-9])\b)"));
    const QSet<QString> cleanedTools75to83 = {
        QStringLiteral("propagate_project_changes"),
        QStringLiteral("plan_project_team"),
        QStringLiteral("manage_dwg_layer_state"),
        QStringLiteral("write_workspace_file"),
        QStringLiteral("run_autocad_script"),
        QStringLiteral("manage_dwg_plot_style"),
        QStringLiteral("package_dwg_etransmit"),
        QStringLiteral("manage_dwg_tables"),
        QStringLiteral("extract_dwg_data"),
        QStringLiteral("wblock_export_dwg"),
        QStringLiteral("inspect_cad_pattern")
    };
    const QRegularExpression cyrillicRe(QStringLiteral("[\\x{0400}-\\x{04FF}]"));

    int checkedCleaned = 0;
    for (const QJsonValue &v : defs) {
        const QJsonObject def = v.toObject();
        const QString name = def.value(QStringLiteral("name")).toString();
        const QString desc = def.value(QStringLiteral("description")).toString();
        QVERIFY2(!cardCodeRe.match(desc).hasMatch(),
                 qPrintable(QStringLiteral("Tool %1 leaks internal card code in description: %2").arg(name, desc.left(120))));
        if (cleanedTools75to83.contains(name)) {
            ++checkedCleaned;
            QVERIFY2(!cyrillicRe.match(desc).hasMatch(),
                     qPrintable(QStringLiteral("Tool %1 description still contains Cyrillic: %2").arg(name, desc.left(120))));
            const QJsonObject props = def.value(QStringLiteral("inputSchema")).toObject().value(QStringLiteral("properties")).toObject();
            for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
                const QString pdesc = it.value().toObject().value(QStringLiteral("description")).toString();
                QVERIFY2(!cyrillicRe.match(pdesc).hasMatch(),
                         qPrintable(QStringLiteral("Tool %1 param %2 still contains Cyrillic: %3").arg(name, it.key(), pdesc)));
                QVERIFY2(!cardCodeRe.match(pdesc).hasMatch(),
                         qPrintable(QStringLiteral("Tool %1 param %2 leaks card code: %3").arg(name, it.key(), pdesc)));
            }
        }
    }
    QCOMPARE(checkedCleaned, cleanedTools75to83.size());
}

void tst_AiWave3Aci::testW304AutonomousEndToEndBuildInspectModifyAuditPublishInPlace()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.filePath(QStringLiteral("ws"));
    const QString sb = tmp.filePath(QStringLiteral("sb"));
    QVERIFY(QDir().mkpath(ws));
    QVERIFY(QDir().mkpath(sb));

    AiWorkspaceOverlay overlay;
    overlay.configure(AiWorkspaceOverlayMode::Autonomous, {ws}, sb);
    AiAgentService svc;
    const AiToolExecutionContext baseCtx = AiToolExecutionContext::makeInteractiveChat(2, {ws}, false);

    // 1. Build 01_AR/Plan.dwg
    const QJsonObject buildRes = overlay.executeTool(
        svc, QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("01_AR/Plan.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("sheet"), QJsonObject{{QStringLiteral("format"), QStringLiteral("A3")},
                                                  {QStringLiteral("orientation"), QStringLiteral("landscape")},
                                                  {QStringLiteral("scale"), QStringLiteral("1:50")}}},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                            {QStringLiteral("layer"), QStringLiteral("0")},
                            {QStringLiteral("p1"), QJsonArray{0, 0}},
                            {QStringLiteral("p2"), QJsonArray{5000, 0}}}
            }}
        },
        baseCtx);
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));
    const QString planPath = QDir(ws).filePath(QStringLiteral("01_AR/Plan.dwg"));
    QVERIFY(QFileInfo::exists(planPath));
    const QString shaInitial = AiWorkspaceOverlay::computeFileSha256Hex(planPath);

    // 2. Inspect 01_AR/Plan.dwg
    const QJsonObject insp1 = overlay.executeTool(
        svc, QStringLiteral("inspect_dwg"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("01_AR/Plan.dwg")}},
        baseCtx);
    QVERIFY2(insp1.value(QStringLiteral("ok")).toBool(),
             qPrintable(insp1.value(QStringLiteral("error")).toString()));

    // 3. Modify in-place with explicit file_path == output_path (no Catch-22!)
    const QJsonObject mod1 = overlay.executeTool(
        svc, QStringLiteral("modify_dwg_geometry"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("01_AR/Plan.dwg")},
            {QStringLiteral("output_path"), QStringLiteral("01_AR/Plan.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("operations"), QJsonArray{
                QJsonObject{{QStringLiteral("op"), QStringLiteral("add")},
                            {QStringLiteral("entities"), QJsonArray{
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                                            {QStringLiteral("layer"), QStringLiteral("0")},
                                            {QStringLiteral("p1"), QJsonArray{0, 3000}},
                                            {QStringLiteral("p2"), QJsonArray{5000, 3000}}}
                            }}}
            }}
        },
        baseCtx);
    QVERIFY2(mod1.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(mod1).toJson(QJsonDocument::Compact))));
    QCOMPARE(mod1.value(QStringLiteral("result")).toObject().value(QStringLiteral("in_place_updated")).toBool(), true);
    const QString shaAfterMod1 = AiWorkspaceOverlay::computeFileSha256Hex(planPath);
    QVERIFY2(shaAfterMod1 != shaInitial, "In-place modify_dwg_geometry must update the file contents");

    // 4. Modify in-place with omitted output_path
    const QJsonObject mod2 = overlay.executeTool(
        svc, QStringLiteral("modify_dwg_geometry"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("01_AR/Plan.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("operations"), QJsonArray{
                QJsonObject{{QStringLiteral("op"), QStringLiteral("add")},
                            {QStringLiteral("entities"), QJsonArray{
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("circle")},
                                            {QStringLiteral("layer"), QStringLiteral("0")},
                                            {QStringLiteral("center"), QJsonArray{2500, 1500}},
                                            {QStringLiteral("radius"), 400}}
                            }}}
            }}
        },
        baseCtx);
    QVERIFY2(mod2.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(mod2).toJson(QJsonDocument::Compact))));
    const QString shaAfterMod2 = AiWorkspaceOverlay::computeFileSha256Hex(planPath);
    QVERIFY2(shaAfterMod2 != shaAfterMod1, "Omitted output_path in Autonomous must update the workspace file in place");

    // 5. Audit & Publish album from 01_AR
    const QJsonObject auditRes = overlay.executeTool(
        svc, QStringLiteral("audit_dwg"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("01_AR/Plan.dwg")}},
        baseCtx);
    QVERIFY2(auditRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(auditRes.value(QStringLiteral("error")).toString()));

    const QJsonObject pubRes = overlay.executeTool(
        svc, QStringLiteral("publish_dwg_album"),
        QJsonObject{
            {QStringLiteral("folder_path"), QStringLiteral("01_AR")},
            {QStringLiteral("output_pdf"), QStringLiteral("01_AR/Album.pdf")}
        },
        baseCtx);
    QVERIFY2(pubRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(pubRes).toJson(QJsonDocument::Compact))));
    const QString albumPdf = QDir(ws).filePath(QStringLiteral("01_AR/Album.pdf"));
    QVERIFY(QFileInfo::exists(albumPdf) && QFileInfo(albumPdf).size() > 200);

    // 6. Full rollback reverts all edits and removes created files cleanly
    QString rbErr;
    QVERIFY2(overlay.rollbackApplied(&rbErr), qPrintable(rbErr));
    QVERIFY(!QFileInfo::exists(albumPdf));
    QVERIFY(!QFileInfo::exists(planPath));
}

void tst_AiWave3Aci::testW304PlanStagingEndToEndVirtualOverlayAndApprove()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.filePath(QStringLiteral("ws"));
    const QString sb = tmp.filePath(QStringLiteral("sb"));
    QVERIFY(QDir().mkpath(QDir(ws).filePath(QStringLiteral("01_AR"))));
    QVERIFY(QDir().mkpath(sb));

    AiAgentService svc;
    // Seed an existing DWG on disk to prove PlanStaging never modifies it before approval
    const QString existingDiskDwg = QDir(ws).filePath(QStringLiteral("01_AR/Existing.dwg"));
    const QJsonObject seedRes = svc.executeTool(
        QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), existingDiskDwg},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                            {QStringLiteral("layer"), QStringLiteral("0")},
                            {QStringLiteral("p1"), QJsonArray{0, 0}},
                            {QStringLiteral("p2"), QJsonArray{2000, 0}}}
            }}
        });
    QVERIFY2(seedRes.value(QStringLiteral("ok")).toBool(), qPrintable(seedRes.value(QStringLiteral("error")).toString()));
    const QString existingOrigSha = AiWorkspaceOverlay::computeFileSha256Hex(existingDiskDwg);

    AiWorkspaceOverlay overlay;
    overlay.configure(AiWorkspaceOverlayMode::PlanStaging, {ws}, sb);
    const AiToolExecutionContext baseCtx = AiToolExecutionContext::makeInteractiveChat(0, {ws}, false);

    // 1. Build new virtual 01_AR/Plan.dwg -> does NOT touch disk
    const QJsonObject buildRes = overlay.executeTool(
        svc, QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("01_AR/Plan.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("sheet"), QJsonObject{{QStringLiteral("format"), QStringLiteral("A3")},
                                                  {QStringLiteral("orientation"), QStringLiteral("landscape")},
                                                  {QStringLiteral("scale"), QStringLiteral("1:50")}}},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                            {QStringLiteral("layer"), QStringLiteral("0")},
                            {QStringLiteral("p1"), QJsonArray{0, 0}},
                            {QStringLiteral("p2"), QJsonArray{4000, 0}}}
            }}
        },
        baseCtx);
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));
    const QString planDiskPath = QDir(ws).filePath(QStringLiteral("01_AR/Plan.dwg"));
    QVERIFY(!QFileInfo::exists(planDiskPath));
    QVERIFY(overlay.hasDraft(QStringLiteral("01_AR/Plan.dwg")));
    QCOMPARE(overlay.draftFor(QStringLiteral("01_AR/Plan.dwg")).revision, 1);

    // 1b. In PlanStaging overlay, directory extraction via extract_plot_add_file redirects into sandbox subdir
    {
        AiWorkspaceRewritePlan extractPlan;
        QString extractErr;
        QVERIFY2(overlay.rewriteArgsForExecution(
                     QStringLiteral("extract_plot_add_file"),
                     QJsonObject{{QStringLiteral("plot_id"), 1},
                                 {QStringLiteral("extract_all"), true},
                                 {QStringLiteral("output_path"), ws}},
                     overlay.isLocalFileWriteTool(QStringLiteral("extract_plot_add_file"),
                                                  QJsonObject{{QStringLiteral("output_path"), ws}}),
                     extractPlan, &extractErr),
                 qPrintable(extractErr));
        const QString rewrittenDir = extractPlan.rewrittenArgs.value(QStringLiteral("output_path")).toString();
        QVERIFY(!rewrittenDir.isEmpty());
        QVERIFY(QFileInfo(rewrittenDir).isDir());
        QVERIFY(AiFileBoundaryPolicy::isCanonicalPathInsideRoots(
            AiFileBoundaryPolicy::resolveCanonicalPath(rewrittenDir, false), {sb}));
        QVERIFY(overlay.isLocalFileWriteTool(
            QStringLiteral("export_plot_file"),
            QJsonObject{{QStringLiteral("target_path"), QDir(ws).filePath(QStringLiteral("out.dwg"))}}));
    }

    // 2. Inspect & Modify & Audit virtual 01_AR/Plan.dwg
    const QJsonObject inspRes = overlay.executeTool(
        svc, QStringLiteral("inspect_dwg"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("01_AR/Plan.dwg")}},
        baseCtx);
    QVERIFY2(inspRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(inspRes.value(QStringLiteral("error")).toString()));

    const QJsonObject modRes = overlay.executeTool(
        svc, QStringLiteral("modify_dwg_geometry"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("01_AR/Plan.dwg")},
            {QStringLiteral("output_path"), QStringLiteral("01_AR/Plan.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("operations"), QJsonArray{
                QJsonObject{{QStringLiteral("op"), QStringLiteral("add")},
                            {QStringLiteral("entities"), QJsonArray{
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                                            {QStringLiteral("layer"), QStringLiteral("0")},
                                            {QStringLiteral("p1"), QJsonArray{0, 2000}},
                                            {QStringLiteral("p2"), QJsonArray{4000, 2000}}}
                            }}}
            }}
        },
        baseCtx);
    QVERIFY2(modRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(modRes).toJson(QJsonDocument::Compact))));
    QCOMPARE(overlay.draftFor(QStringLiteral("01_AR/Plan.dwg")).revision, 2);
    QVERIFY(!QFileInfo::exists(planDiskPath));

    const QJsonObject auditRes = overlay.executeTool(
        svc, QStringLiteral("audit_dwg"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("01_AR/Plan.dwg")}},
        baseCtx);
    QVERIFY2(auditRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(auditRes.value(QStringLiteral("error")).toString()));

    // 3. Modify existing file in PlanStaging -> disk file stays byte-for-byte identical!
    const QJsonObject modEx = overlay.executeTool(
        svc, QStringLiteral("modify_dwg_geometry"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("01_AR/Existing.dwg")},
            {QStringLiteral("output_path"), QStringLiteral("01_AR/Existing.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("operations"), QJsonArray{
                QJsonObject{{QStringLiteral("op"), QStringLiteral("add")},
                            {QStringLiteral("entities"), QJsonArray{
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("circle")},
                                            {QStringLiteral("layer"), QStringLiteral("0")},
                                            {QStringLiteral("center"), QJsonArray{1000, 500}},
                                            {QStringLiteral("radius"), 200}}
                            }}}
            }}
        },
        baseCtx);
    QVERIFY2(modEx.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(modEx).toJson(QJsonDocument::Compact))));
    QCOMPARE(AiWorkspaceOverlay::computeFileSha256Hex(existingDiskDwg), existingOrigSha);

    // 4. Publish virtual folder 01_AR (sees both virtual Plan.dwg and shadowed Existing.dwg!)
    const QJsonObject pubRes = overlay.executeTool(
        svc, QStringLiteral("publish_dwg_album"),
        QJsonObject{
            {QStringLiteral("folder_path"), QStringLiteral("01_AR")},
            {QStringLiteral("output_pdf"), QStringLiteral("01_AR/Album.pdf")}
        },
        baseCtx);
    QVERIFY2(pubRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(pubRes).toJson(QJsonDocument::Compact))));
    const QString albumDiskPath = QDir(ws).filePath(QStringLiteral("01_AR/Album.pdf"));
    QVERIFY(!QFileInfo::exists(albumDiskPath));
    QVERIFY(overlay.hasDraft(QStringLiteral("01_AR/Album.pdf")));
    QCOMPARE(AiWorkspaceOverlay::computeFileSha256Hex(existingDiskDwg), existingOrigSha);

    // 5. Approve / applyAllToDisk commits all drafts atomically with exact SHA-256
    const QString planDraftSha = overlay.draftFor(QStringLiteral("01_AR/Plan.dwg")).sha256;
    const QString exDraftSha = overlay.draftFor(QStringLiteral("01_AR/Existing.dwg")).sha256;
    const QString albumDraftSha = overlay.draftFor(QStringLiteral("01_AR/Album.pdf")).sha256;
    QString applyErr;
    QVERIFY2(overlay.applyAllToDisk(&applyErr), qPrintable(applyErr));
    QCOMPARE(AiWorkspaceOverlay::computeFileSha256Hex(planDiskPath), planDraftSha);
    QCOMPARE(AiWorkspaceOverlay::computeFileSha256Hex(existingDiskDwg), exDraftSha);
    QCOMPARE(AiWorkspaceOverlay::computeFileSha256Hex(albumDiskPath), albumDraftSha);

    // 6. Discard leaves disk untouched
    const QJsonObject discardedEdit = overlay.executeTool(
        svc, QStringLiteral("write_workspace_file"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("01_AR/notes.txt")},
                    {QStringLiteral("content"), QStringLiteral("draft only")}},
        baseCtx);
    QVERIFY(discardedEdit.value(QStringLiteral("ok")).toBool());
    QVERIFY(!QFileInfo::exists(QDir(ws).filePath(QStringLiteral("01_AR/notes.txt"))));
    overlay.discardAll();
    QVERIFY(!QFileInfo::exists(QDir(ws).filePath(QStringLiteral("01_AR/notes.txt"))));
}

void tst_AiWave3Aci::testW304NoEffectiveChangesErrorCancelAndBoundaryPreservesOriginalByteForByte()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.filePath(QStringLiteral("ws"));
    const QString sb = tmp.filePath(QStringLiteral("sb"));
    const QString outside = tmp.filePath(QStringLiteral("outside"));
    QVERIFY(QDir().mkpath(ws));
    QVERIFY(QDir().mkpath(sb));
    QVERIFY(QDir().mkpath(outside));

    AiWorkspaceOverlay autoOv;
    autoOv.configure(AiWorkspaceOverlayMode::Autonomous, {ws}, sb);
    AiAgentService svc;
    const AiToolExecutionContext autoCtx = AiToolExecutionContext::makeInteractiveChat(2, {ws}, false);

    // 1. Format universality: .docx, .xlsx, .las/.json, .dwg all support iterative in-place updates
    const QJsonObject docRes = autoOv.executeTool(
        svc, QStringLiteral("build_gost_docx"),
        QJsonObject{{QStringLiteral("title"), QStringLiteral("Spec")},
                    {QStringLiteral("intro_text"), QStringLiteral("Version 1")},
                    {QStringLiteral("output_path"), QStringLiteral("docs/report.docx")}},
        autoCtx);
    QVERIFY2(docRes.value(QStringLiteral("ok")).toBool(), qPrintable(docRes.value(QStringLiteral("error")).toString()));
    const QString docxPath = QDir(ws).filePath(QStringLiteral("docs/report.docx"));
    const QString docxSha1 = AiWorkspaceOverlay::computeFileSha256Hex(docxPath);
    const QJsonObject docEdit = autoOv.executeTool(
        svc, QStringLiteral("edit_word_document"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("docs/report.docx")},
                    {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("Version 1"), QStringLiteral("Version 2")}}}},
        autoCtx);
    QVERIFY2(docEdit.value(QStringLiteral("ok")).toBool(), qPrintable(docEdit.value(QStringLiteral("error")).toString()));
    QVERIFY(AiWorkspaceOverlay::computeFileSha256Hex(docxPath) != docxSha1);

    const QJsonObject xlsRes = autoOv.executeTool(
        svc, QStringLiteral("build_excel_pro"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("docs/boq.xlsx")},
            {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Data")},
                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Item"), QStringLiteral("Qty")}},
                {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{QStringLiteral("Bolt"), 10})}}
            }}}
        },
        autoCtx);
    QVERIFY2(xlsRes.value(QStringLiteral("ok")).toBool(), qPrintable(xlsRes.value(QStringLiteral("error")).toString()));
    const QString xlsxPath = QDir(ws).filePath(QStringLiteral("docs/boq.xlsx"));
    const QString xlsxSha1 = AiWorkspaceOverlay::computeFileSha256Hex(xlsxPath);

    // No-op Excel edit must leave original byte-for-byte untouched!
    const QJsonObject xlsNoOp = autoOv.executeTool(
        svc, QStringLiteral("edit_excel_document"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("docs/boq.xlsx")},
                    {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("DOES_NOT_EXIST_999"), QStringLiteral("X")}}}},
        autoCtx);
    QVERIFY(xlsNoOp.value(QStringLiteral("ok")).toBool());
    QCOMPARE(xlsNoOp.value(QStringLiteral("result")).toObject().value(QStringLiteral("no_effective_changes")).toBool(), true);
    QCOMPARE(AiWorkspaceOverlay::computeFileSha256Hex(xlsxPath), xlsxSha1);

    // Effective Excel edit updates in place
    const QJsonObject xlsEdit = autoOv.executeTool(
        svc, QStringLiteral("edit_excel_document"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("docs/boq.xlsx")},
                    {QStringLiteral("edit_cells"), QJsonArray{
                        QJsonObject{{QStringLiteral("sheet"), QStringLiteral("Data")},
                                    {QStringLiteral("cell"), QStringLiteral("B2")},
                                    {QStringLiteral("value"), 25}}
                    }}},
        autoCtx);
    QVERIFY2(xlsEdit.value(QStringLiteral("ok")).toBool(), qPrintable(xlsEdit.value(QStringLiteral("error")).toString()));
    QVERIFY(AiWorkspaceOverlay::computeFileSha256Hex(xlsxPath) != xlsxSha1);

    // 2. DWG no_effective_changes and invalid operation preserve original byte-for-byte
    const QJsonObject dwgBuild = autoOv.executeTool(
        svc, QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("cad/part.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                            {QStringLiteral("layer"), QStringLiteral("0")},
                            {QStringLiteral("position"), QJsonArray{0, 0}},
                            {QStringLiteral("text"), QStringLiteral("KEEP_ME")},
                            {QStringLiteral("height"), 100}}
            }}
        },
        autoCtx);
    QVERIFY2(dwgBuild.value(QStringLiteral("ok")).toBool(), qPrintable(dwgBuild.value(QStringLiteral("error")).toString()));
    const QString dwgPath = QDir(ws).filePath(QStringLiteral("cad/part.dwg"));
    const QString dwgSha1 = AiWorkspaceOverlay::computeFileSha256Hex(dwgPath);

    const QJsonObject dwgNoOp = autoOv.executeTool(
        svc, QStringLiteral("replace_dwg_text"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("cad/part.dwg")},
                    {QStringLiteral("output_path"), QStringLiteral("cad/part.dwg")},
                    {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("MISSING_TOKEN_XYZ"), QStringLiteral("NEW")}}}},
        autoCtx);
    QVERIFY(dwgNoOp.value(QStringLiteral("ok")).toBool());
    QCOMPARE(dwgNoOp.value(QStringLiteral("result")).toObject().value(QStringLiteral("no_effective_changes")).toBool(), true);
    QCOMPARE(AiWorkspaceOverlay::computeFileSha256Hex(dwgPath), dwgSha1);

    // 3. Path traversal outside workspace is rejected in both modes and creates nothing outside ws
    const QJsonObject badAuto = autoOv.executeTool(
        svc, QStringLiteral("write_workspace_file"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("../outside/evil.txt")},
                    {QStringLiteral("content"), QStringLiteral("nope")}},
        autoCtx);
    QVERIFY(!badAuto.value(QStringLiteral("ok")).toBool());
    QCOMPARE(badAuto.value(QStringLiteral("denial_code")).toString(), QStringLiteral("write_path_outside_boundary"));
    QVERIFY(!QFileInfo::exists(QDir(outside).filePath(QStringLiteral("evil.txt"))));

    AiWorkspaceOverlay stageOv;
    stageOv.configure(AiWorkspaceOverlayMode::PlanStaging, {ws}, sb);
    const QJsonObject badStage = stageOv.executeTool(
        svc, QStringLiteral("write_workspace_file"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("../outside/evil2.txt")},
                    {QStringLiteral("content"), QStringLiteral("nope")}},
        AiToolExecutionContext::makeInteractiveChat(0, {ws}, false));
    QVERIFY(!badStage.value(QStringLiteral("ok")).toBool());
    QCOMPARE(badStage.value(QStringLiteral("denial_code")).toString(), QStringLiteral("write_path_outside_boundary"));
    QVERIFY(!QFileInfo::exists(QDir(outside).filePath(QStringLiteral("evil2.txt"))));
}

void tst_AiWave3Aci::testW304DraftTransactionBackupAndRollback()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString targetPath = tmp.filePath(QStringLiteral("existing.txt"));
    const QString tempDir = tmp.filePath(QStringLiteral("stage"));
    const QString journalDir = tmp.filePath(QStringLiteral("journal"));
    QVERIFY(QDir().mkpath(tempDir));
    QVERIFY(QDir().mkpath(journalDir));

    {
        QFile f(targetPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(f.write("ORIGINAL_CONTENT_V1"), qint64(19));
    }
    const QString origSha = AiWorkspaceOverlay::computeFileSha256Hex(targetPath);

    AiRunContext runCtx;
    runCtx.runId = QStringLiteral("w304_tx_test");
    runCtx.channel = QStringLiteral("chat");
    runCtx.accessContext = AiToolExecutionContext::makeInteractiveChat(2, {tmp.path()}, false);

    AiDraftTransaction tx;
    QString err;
    // Default allowTransactionalInPlace=false must STILL reject source overwrite!
    QVERIFY(!tx.begin(runCtx, QStringLiteral("txt"), {targetPath}, targetPath, tmp.path(), tempDir, journalDir, false, &err, false));

    // With allowTransactionalInPlace=true, stage -> approve -> commitLocal creates backup and swaps atomically
    QVERIFY2(tx.begin(runCtx, QStringLiteral("txt"), {targetPath}, targetPath, tmp.path(), tempDir, journalDir, false, &err, true),
             qPrintable(err));
    {
        QFile sf(tx.stagingPath());
        QVERIFY(sf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(sf.write("UPDATED_CONTENT_V2"), qint64(18));
    }
    QVERIFY2(tx.stageProducedArtifact({}, QStringLiteral("v1"), true, &err), qPrintable(err));
    QVERIFY2(tx.approve(QStringLiteral("tester"), QStringLiteral("in-place test"), QStringLiteral("idem_w304_1"), 0, 0, &err),
             qPrintable(err));

    AiPublishReceipt receipt;
    QVERIFY2(tx.commitLocal(0, receipt), qPrintable(receipt.error));
    QCOMPARE(receipt.state, AiTransactionState::Published);
    QVERIFY(!receipt.backupPath.isEmpty() && QFileInfo::exists(receipt.backupPath));
    QVERIFY(AiWorkspaceOverlay::computeFileSha256Hex(targetPath) != origSha);

    // Rollback restores original file byte-for-byte
    QVERIFY2(tx.rollbackLocal(&err), qPrintable(err));
    QCOMPARE(AiWorkspaceOverlay::computeFileSha256Hex(targetPath), origSha);
}

namespace {

AiRecordedTurn makeW305ToolTurn(const QString &callId,
                                const QString &toolName,
                                const QJsonObject &args,
                                const QString &content = QString())
{
    AiRecordedTurn t;
    t.response.ok = true;
    t.response.content = content;
    AiToolCall tc;
    tc.id = callId;
    tc.name = toolName;
    tc.arguments = args;
    t.response.toolCalls = {tc};
    return t;
}

AiRecordedTurn makeW305TextTurn(const QString &text)
{
    AiRecordedTurn t;
    t.response.ok = true;
    t.response.content = text;
    return t;
}

class W305VisionMockProvider final : public IAiToolProvider
{
public:
    QString providerId() const override { return QStringLiteral("w305_vision_mock"); }
    QJsonArray toolDefinitions() const override
    {
        return QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("w305_fake_render")},
                {QStringLiteral("description"), QStringLiteral("Returns deterministic PNG preview for vision test.")},
                {QStringLiteral("readOnly"), true},
                {QStringLiteral("category"), QStringLiteral("test")},
                {QStringLiteral("inputSchema"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), QJsonObject{
                        {QStringLiteral("tag"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
                    }}
                }}
            }
        };
    }
    QSet<QString> coreToolNames() const override { return {QStringLiteral("w305_fake_render")}; }
    bool handlesTool(const QString &toolName) const override { return toolName == QLatin1String("w305_fake_render"); }
    QJsonObject executeTool(const QString &toolName, const QJsonObject &args) override
    {
        if (toolName == QLatin1String("w305_fake_render")) {
            const QString tag = args.value(QStringLiteral("tag")).toString(QStringLiteral("p1"));
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("result"), QJsonObject{
                    {QStringLiteral("tag"), tag},
                    {QStringLiteral("_vision_images"), QJsonArray{
                        QJsonObject{
                            {QStringLiteral("label"), QStringLiteral("preview_") + tag},
                            {QStringLiteral("data_url"), QStringLiteral("data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==")}
                        }
                    }}
                }}
            };
        }
        return {};
    }
};

} // namespace

void tst_AiWave3Aci::testW305ToolCatalogSyncAutoActivationAndRequestToolGroup()
{
    // 1. AiToolCatalog synced with AiAgentService::progressiveCoreToolNames (including when service == nullptr)
    AiToolCatalog nullCatalog(nullptr);
    const QSet<QString> coreSet = AiAgentService::progressiveCoreToolNames();
    QVERIFY(coreSet.contains(QStringLiteral("request_tool_group")));
    QVERIFY(coreSet.contains(QStringLiteral("manage_dwg_layer_state")));
    QVERIFY(coreSet.contains(QStringLiteral("write_workspace_file")));
    QVERIFY(nullCatalog.isToolActive(QStringLiteral("request_tool_group"), AiToolScope::Auto, {}));
    QVERIFY(nullCatalog.isToolActive(QStringLiteral("manage_dwg_layer_state"), AiToolScope::Auto, {}));
    QVERIFY(nullCatalog.isToolActive(QStringLiteral("write_workspace_file"), AiToolScope::Auto, {}));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AiAgentService svc;

    // 2. Scope::All hides both enable_tool_group and request_tool_group; Auto exposes both
    const QJsonArray allDefs = svc.openAiToolDefinitionsForProfile(true, QStringLiteral("UNIVERSAL"), AiToolScope::All);
    for (const QJsonValue &v : allDefs) {
        const QString n = v.toObject().value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString();
        QVERIFY2(n != QLatin1String("enable_tool_group") && n != QLatin1String("request_tool_group"),
                 qPrintable(QStringLiteral("Group loader leaked into Scope::All: ") + n));
    }

    // 3. Auto-activation of inactive group tool when readOnlyAttachments == false
    {
        const QString outXlsx = tmp.filePath(QStringLiteral("auto_excel.xlsx"));
        const AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305"));
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), ctx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_auto"));
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::Auto;
        cfg.readOnlyAttachments = false;
        cfg.initialActiveGroups = {}; // excel NOT active yet
        cfg.autoActivateToolGroups = true;

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("c1"), QStringLiteral("build_excel_pro"), QJsonObject{
                {QStringLiteral("output_path"), outXlsx},
                {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("S1")},
                    {QStringLiteral("headers"), QJsonArray{QStringLiteral("A")}},
                    {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{1})}}
                }}}
            }),
            makeW305TextTurn(QStringLiteral("OK"))
        });

        AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});
        runner.start(0, QStringLiteral("Test auto group"));
        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QVERIFY(QFileInfo::exists(outXlsx));
        QVERIFY(runner.activeGroups().contains(QStringLiteral("excel")));
        bool sawActivatedEvent = false;
        for (const AiAgentEvent &ev : runner.events()) {
            if (ev.kind == QLatin1String("tool_groups_activated")) {
                sawActivatedEvent = true;
            }
        }
        QVERIFY(sawActivatedEvent);
    }

    // 4. Explicit request_tool_group activates dwg_edit inside AiAgentRunner
    {
        const AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305"));
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), ctx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_req"));
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::Auto;
        cfg.readOnlyAttachments = false;
        cfg.initialActiveGroups = {};

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("r1"), QStringLiteral("request_tool_group"), QJsonObject{
                {QStringLiteral("groups"), QJsonArray{QStringLiteral("dwg_edit")}}
            }),
            makeW305TextTurn(QStringLiteral("Activated"))
        });

        AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});
        runner.start(0, QStringLiteral("Request dwg_edit"));
        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QVERIFY(runner.toolTrace().size() == 1 && runner.toolTrace().first().ok);
        QVERIFY(runner.activeGroups().contains(QStringLiteral("dwg_edit")));
    }

    // 5. Negative: readOnlyAttachments == true MUST still deny mutating inactive tool with suggested_groups
    {
        const AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305"));
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), ctx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_ro"));
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::Auto;
        cfg.readOnlyAttachments = true;
        cfg.attachedExtensions = {QStringLiteral("dwg")};
        cfg.initialActiveGroups = {QStringLiteral("dwg_analysis")};

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("m1"), QStringLiteral("modify_dwg_geometry"), QJsonObject{
                {QStringLiteral("file_path"), tmp.filePath(QStringLiteral("a.dwg"))},
                {QStringLiteral("operations"), QJsonArray{}}
            }),
            makeW305TextTurn(QStringLiteral("Denied"))
        });

        AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});
        runner.start(0, QStringLiteral("Try mutate"));
        QCOMPARE(runner.toolTrace().size(), 1);
        QVERIFY(runner.toolTrace().first().denied);
        QCOMPARE(runner.toolTrace().first().denialCode, QStringLiteral("tool_not_active_in_run"));
        QVERIFY(!runner.activeGroups().contains(QStringLiteral("dwg_edit")));
    }

    // 6. Negative: read-only access policy MUST deny mutating tool without auto-activating its group
    {
        const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly(QStringLiteral("w305_ro"));
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), roCtx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_pol"));
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::Auto;
        cfg.readOnlyAttachments = false;
        cfg.initialActiveGroups = {};

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("e1"), QStringLiteral("build_excel_pro"), QJsonObject{
                {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("forbidden.xlsx"))}
            }),
            makeW305TextTurn(QStringLiteral("Stopped"))
        });

        AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});
        runner.start(0, QStringLiteral("Perform requested check"));
        QCOMPARE(runner.toolTrace().size(), 1);
        QVERIFY(runner.toolTrace().first().denied);
        QVERIFY(!runner.activeGroups().contains(QStringLiteral("excel")));
        QVERIFY(!QFileInfo::exists(tmp.filePath(QStringLiteral("forbidden.xlsx"))));
    }
}

void tst_AiWave3Aci::testW305RunnerMalformedJsonRepairVisionForwardingCotRecoveryAndOverlay()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AiAgentService svc;
    W305VisionMockProvider visProv;
    svc.addToolProvider(&visProv);

    // 1. Malformed JSON 1-turn self-repair (maxDegenerateRetries = 0)
    {
        const AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305"));
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), ctx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_json"));
        AiAgentRunnerConfig cfg;
        cfg.maxDegenerateRetries = 0;
        cfg.maxMalformedJsonRepairTurns = 2;

        AiRecordedTurn badTurn;
        badTurn.response.ok = true;
        AiToolCall badTc;
        badTc.id = QStringLiteral("bad_1");
        badTc.name = QStringLiteral("write_workspace_file");
        badTc.argumentsParseFailed = true;
        badTc.rawArgumentsSnippet = QStringLiteral("{\"file_path\":\"broken");
        badTurn.response.toolCalls = {badTc};

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            badTurn,
            makeW305ToolTurn(QStringLiteral("ok_1"), QStringLiteral("w305_fake_render"), QJsonObject{{QStringLiteral("tag"), QStringLiteral("fixed")}}),
            makeW305TextTurn(QStringLiteral("Recovered"))
        });

        AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});
        runner.start(0, QStringLiteral("Repair JSON"));
        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QCOMPARE(runner.malformedJsonRepairCount(), 1);
        QCOMPARE(runner.toolTrace().size(), 1);
        QVERIFY(runner.toolTrace().first().ok);
        bool sawRepairToolMsg = false;
        for (const QJsonValue &mv : tr->recordedRequests().at(1).messages) {
            const QJsonObject mo = mv.toObject();
            if (mo.value(QStringLiteral("role")).toString() == QLatin1String("tool")
                && mo.value(QStringLiteral("content")).toString().contains(QStringLiteral("invalid_tool_arguments_json"))) {
                sawRepairToolMsg = true;
            }
        }
        QVERIFY(sawRepairToolMsg);
    }

    // 2. _vision_images forwarding: supportsVision == true vs false
    {
        const AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305"));
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), ctx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_vis"));
        AiAgentRunnerConfig cfg;
        cfg.profile.supportsVision = true;
        cfg.attachVisionImages = true;

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("v1"), QStringLiteral("w305_fake_render"), QJsonObject{{QStringLiteral("tag"), QStringLiteral("first")}}),
            makeW305ToolTurn(QStringLiteral("v2"), QStringLiteral("w305_fake_render"), QJsonObject{{QStringLiteral("tag"), QStringLiteral("second")}}),
            makeW305TextTurn(QStringLiteral("Seen"))
        });

        AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});
        runner.start(0, QStringLiteral("Check images"));
        QCOMPARE(runner.state(), AiAgentRunState::Completed);

        // Request 2 sees multimodal user message for "first", NOT inside role:"tool"
        bool toolHadBase64 = false;
        bool userHadImage1 = false;
        for (const QJsonValue &mv : tr->recordedRequests().at(1).messages) {
            const QJsonObject mo = mv.toObject();
            if (mo.value(QStringLiteral("role")).toString() == QLatin1String("tool")
                && mo.value(QStringLiteral("content")).toString().contains(QStringLiteral("iVBORw0"))) {
                toolHadBase64 = true;
            }
            if (mo.value(QStringLiteral("role")).toString() == QLatin1String("user")
                && mo.value(QStringLiteral("content")).isArray()) {
                userHadImage1 = true;
            }
        }
        QVERIFY(!toolHadBase64);
        QVERIFY(userHadImage1);

        // Request 3 replaced the first image turn with a placeholder and only keeps one active multimodal user turn
        int activeImageUserTurns = 0;
        for (const QJsonValue &mv : tr->recordedRequests().at(2).messages) {
            const QJsonObject mo = mv.toObject();
            if (mo.value(QStringLiteral("role")).toString() == QLatin1String("user")
                && mo.value(QStringLiteral("content")).isArray()) {
                ++activeImageUserTurns;
            }
        }
        QCOMPARE(activeImageUserTurns, 1);

        // Non-vision profile: zero multimodal user turns, vision_note in tool message
        AiAgentRunnerConfig nvCfg;
        nvCfg.profile.supportsVision = false;
        auto nvTr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("nv1"), QStringLiteral("w305_fake_render"), QJsonObject{{QStringLiteral("tag"), QStringLiteral("nv")}}),
            makeW305TextTurn(QStringLiteral("Text only"))
        });
        AiAgentRunner nvRunner(runCtx, nvCfg, AiAgentRunnerDeps{&svc, nvTr});
        nvRunner.start(0, QStringLiteral("No vision"));
        QCOMPARE(nvRunner.state(), AiAgentRunState::Completed);
        bool sawVisionNote = false;
        bool sawImageArray = false;
        for (const QJsonValue &mv : nvTr->recordedRequests().at(1).messages) {
            const QJsonObject mo = mv.toObject();
            if (mo.value(QStringLiteral("role")).toString() == QLatin1String("tool")
                && mo.value(QStringLiteral("content")).toString().contains(QStringLiteral("vision_note"))) {
                sawVisionNote = true;
            }
            if (mo.value(QStringLiteral("role")).toString() == QLatin1String("user")
                && mo.value(QStringLiteral("content")).isArray()) {
                sawImageArray = true;
            }
        }
        QVERIFY(sawVisionNote);
        QVERIFY(!sawImageArray);
    }

    // 3. CoT loop recovery via reasoningChunks
    {
        const AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305"));
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), ctx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_cot"));
        AiAgentRunnerConfig cfg;
        cfg.reasoningEffort = AiReasoningEffort::High;
        cfg.maxCotLoopRecoveries = 1;

        const QString repeatedBlock = QStringLiteral("Wait let me re-verify the exact same flange bolt circle radius again and double check step 3. ");
        AiRecordedTurn cotTurn;
        cotTurn.response.ok = true;
        cotTurn.response.content = QStringLiteral("Should be aborted");
        // Build >3200 chars of identical repeating reasoning chunks
        for (int i = 0; i < 45; ++i) {
            cotTurn.reasoningChunks << repeatedBlock;
        }
        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            cotTurn,
            makeW305TextTurn(QStringLiteral("Final answer after CoT recovery"))
        });

        AiAgentRunner runner(runCtx, cfg, AiAgentRunnerDeps{&svc, tr});
        runner.start(0, QStringLiteral("Compute"));
        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QCOMPARE(runner.cotLoopRecoveryCount(), 1);
        QCOMPARE(runner.finalAnswer(), QStringLiteral("Final answer after CoT recovery"));
        QCOMPARE(tr->recordedRequests().size(), 2);
        QCOMPARE(tr->recordedRequests().at(1).options.reasoningEffort, AiReasoningEffort::Low);
    }

    // 4. AiWorkspaceOverlay (PlanStaging) inside AiAgentRunner keeps disk untouched until approve
    {
        const QString ws = tmp.filePath(QStringLiteral("ws_runner"));
        const QString sb = tmp.filePath(QStringLiteral("sb_runner"));
        QVERIFY(QDir().mkpath(ws));
        QVERIFY(QDir().mkpath(sb));
        AiWorkspaceOverlay overlay;
        overlay.configure(AiWorkspaceOverlayMode::PlanStaging, {ws}, sb);

        const AiToolExecutionContext ctx = AiToolExecutionContext::makeInteractiveChat(0, {ws}, false);
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("chat"), ctx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_ov"));
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::Auto;
        cfg.readOnlyAttachments = false;
        cfg.initialActiveGroups = {QStringLiteral("word"), QStringLiteral("local_folders")};

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("w1"), QStringLiteral("build_gost_docx"), QJsonObject{
                {QStringLiteral("title"), QStringLiteral("Draft")},
                {QStringLiteral("intro_text"), QStringLiteral("ALPHA_V1")},
                {QStringLiteral("output_path"), QStringLiteral("docs/note.docx")}
            }),
            makeW305ToolTurn(QStringLiteral("w2"), QStringLiteral("edit_word_document"), QJsonObject{
                {QStringLiteral("file_path"), QStringLiteral("docs/note.docx")},
                {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("ALPHA_V1"), QStringLiteral("BETA_V2")}}}
            }),
            makeW305TextTurn(QStringLiteral("Staged"))
        });

        AiAgentRunnerDeps deps{&svc, tr};
        deps.workspaceOverlay = &overlay;
        AiAgentRunner runner(runCtx, cfg, deps);
        runner.start(0, QStringLiteral("Stage doc"));
        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QCOMPARE(runner.toolTrace().size(), 2);
        QVERIFY(runner.toolTrace().at(0).ok);
        QVERIFY(runner.toolTrace().at(1).ok);
        // Real disk file must NOT exist until approve
        QVERIFY(!QFileInfo::exists(QDir(ws).filePath(QStringLiteral("docs/note.docx"))));
        QString err;
        QVERIFY2(overlay.applyAllToDisk(&err), qPrintable(err));
        QVERIFY(QFileInfo::exists(QDir(ws).filePath(QStringLiteral("docs/note.docx"))));
    }
    svc.removeToolProvider(&visProv);
}

void tst_AiWave3Aci::testW305VerificationLedgerSelfHealingAndCorrectiveTurn()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString realFile = tmp.filePath(QStringLiteral("verified_out.dwg"));
    {
        QFile f(realFile);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("VALID_DWG_BYTES");
    }
    const QString sha = AiEditSelfVerificationGate::computeFileSha256Hex(realFile);

    // 1. Synthetic tool#call_1 failure healed by verified success in same tool family
    {
        AiTargetVerificationLedger ledger;
        ledger.recordToolFailure(QStringLiteral("build_dwg_drawing#call_1"),
                                 QStringLiteral("build_dwg_drawing"),
                                 QStringLiteral("tool_failed"),
                                 QStringLiteral("missing entities"));
        QVERIFY(ledger.hasAnyFailure());

        AiEditVerificationOutcome okOut;
        okOut.passed = true;
        okOut.status = QStringLiteral("verified");
        ledger.recordVerification(realFile, sha, QStringLiteral("build_dwg_drawing"), okOut);
        QVERIFY(!ledger.hasAnyFailure());
        QCOMPARE(ledger.supersededFailures().size(), 1);
        const AiRunDeliveryStatus st = AiTargetVerificationLedger::classifyDeliveryStatus(
            ledger, true, false, false, true, false);
        QCOMPARE(st, AiRunDeliveryStatus::VerifiedDelivery);
    }

    // 2. Real distinct file failure MUST NOT be healed -> stays PartialResult
    {
        AiTargetVerificationLedger ledger;
        const QString docA = tmp.filePath(QStringLiteral("docA.docx"));
        const QString docB = tmp.filePath(QStringLiteral("docB.docx"));
        ledger.recordToolFailure(docA, QStringLiteral("edit_word_document"), QStringLiteral("tool_failed"), QStringLiteral("locked"));
        AiEditVerificationOutcome okOut;
        okOut.passed = true;
        okOut.status = QStringLiteral("verified");
        ledger.recordVerification(docB, sha, QStringLiteral("edit_word_document"), okOut);
        QVERIFY(ledger.hasAnyFailure());
        QCOMPARE(ledger.supersededFailures().size(), 0);
        const AiRunDeliveryStatus st = AiTargetVerificationLedger::classifyDeliveryStatus(
            ledger, true, false, false, true, false);
        QCOMPARE(st, AiRunDeliveryStatus::PartialResult);
    }

    // 3. AiAgentRunner sends 1 explicit corrective turn with failed_checks before failing
    {
        AiAgentService svc;
        const QString targetDoc = tmp.filePath(QStringLiteral("corrective.docx"));
        QJsonObject createRes = svc.executeTool(
            QStringLiteral("build_gost_docx"),
            QJsonObject{{QStringLiteral("title"), QStringLiteral("T")},
                        {QStringLiteral("intro_text"), QStringLiteral("OLD_TOKEN")},
                        {QStringLiteral("output_path"), targetDoc}},
            AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305")));
        QVERIFY(createRes.value(QStringLiteral("ok")).toBool());

        const AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305"));
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), ctx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_fix"));
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::All;
        cfg.maxVerificationCorrectiveTurns = 1;

        int gateCalls = 0;
        AiAgentRunnerDeps deps{&svc, nullptr};
        deps.editVerificationGate = [&](const QString &, const QJsonObject &, const QJsonObject &) {
            ++gateCalls;
            AiEditVerificationOutcome o;
            if (gateCalls == 1) {
                o.passed = false;
                o.status = QStringLiteral("rejected_zero_effect");
                o.failedChecks << QStringLiteral("expected_text_not_found:OLD_TOKEN");
            } else {
                o.passed = true;
                o.status = QStringLiteral("verified");
            }
            return o;
        };

        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("e1"), QStringLiteral("edit_word_document"), QJsonObject{
                {QStringLiteral("file_path"), targetDoc},
                {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("corr_out1.docx"))},
                {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("OLD_TOKEN"), QStringLiteral("WRONG_TOKEN")}}}
            }),
            makeW305TextTurn(QStringLiteral("Готово!")),
            makeW305ToolTurn(QStringLiteral("e2"), QStringLiteral("edit_word_document"), QJsonObject{
                {QStringLiteral("file_path"), targetDoc},
                {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("corr_out1.docx"))},
                {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("OLD_TOKEN"), QStringLiteral("NEW_TOKEN")}}}
            }),
            makeW305TextTurn(QStringLiteral("Теперь подтверждено."))
        });
        deps.transport = tr;

        AiAgentRunner runner(runCtx, cfg, deps);
        runner.start(0, QStringLiteral("Fix document"));
        QCOMPARE(gateCalls, 2);
        QCOMPARE(runner.verificationCorrectiveTurnCount(), 1);
        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QCOMPARE(runner.deliveryStatus(), AiRunDeliveryStatus::VerifiedDelivery);
        // Corrective message must include the exact failed check text
        const QString corrMsg = tr->recordedRequests().at(2).messages.last().toObject().value(QStringLiteral("content")).toString();
        QVERIFY(corrMsg.contains(QStringLiteral("expected_text_not_found:OLD_TOKEN")));
    }

    // 3b. Built-in no_effective_changes (without externalGate) triggers corrective turn and recovers cleanly
    {
        AiAgentService svc;
        const QString targetDoc = tmp.filePath(QStringLiteral("corrective_builtin.docx"));
        QJsonObject createRes = svc.executeTool(
            QStringLiteral("build_gost_docx"),
            QJsonObject{{QStringLiteral("title"), QStringLiteral("T2")},
                        {QStringLiteral("intro_text"), QStringLiteral("OLD_TOKEN")},
                        {QStringLiteral("output_path"), targetDoc}},
            AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305")));
        QVERIFY(createRes.value(QStringLiteral("ok")).toBool());

        const AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w305"));
        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), ctx, QStringLiteral("w305"), QStringLiteral("w305"), QStringLiteral("w305_fix_builtin"));
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::All;
        cfg.maxVerificationCorrectiveTurns = 1;

        AiAgentRunnerDeps deps{&svc, nullptr};
        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("b1"), QStringLiteral("edit_word_document"), QJsonObject{
                {QStringLiteral("file_path"), targetDoc},
                {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("corr_builtin_out.docx"))},
                {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("MISSING"), QStringLiteral("NEW")}}}
            }),
            makeW305TextTurn(QStringLiteral("Готово!")),
            makeW305ToolTurn(QStringLiteral("b2"), QStringLiteral("edit_word_document"), QJsonObject{
                {QStringLiteral("file_path"), targetDoc},
                {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("corr_builtin_out.docx"))},
                {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("OLD_TOKEN"), QStringLiteral("NEW_TOKEN")}}}
            }),
            makeW305TextTurn(QStringLiteral("Исправлено."))
        });
        deps.transport = tr;

        AiAgentRunner runner(runCtx, cfg, deps);
        runner.start(0, QStringLiteral("Fix document builtin"));
        QCOMPARE(runner.verificationCorrectiveTurnCount(), 1);
        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QCOMPARE(runner.deliveryStatus(), AiRunDeliveryStatus::VerifiedDelivery);
        const QString corrMsg = tr->recordedRequests().at(2).messages.last().toObject().value(QStringLiteral("content")).toString();
        QVERIFY(corrMsg.contains(QStringLiteral("no_effective_changes")));
    }
}

void tst_AiWave3Aci::testW305HonestLoopGuardMultiFileAuditAndDistinctErrors()
{
    AiToolLoopGuard g;

    // 1. Auditing 10 distinct DWG files (audit_dwg & query_dwg_spatial) never falsely blocks
    for (int i = 0; i < 10; ++i) {
        const QString fp = QStringLiteral("/tmp/project/sheet_%1.dwg").arg(i);
        const auto d1 = g.checkBeforeExecute(QStringLiteral("audit_dwg"), QJsonObject{{QStringLiteral("file_path"), fp}, {QStringLiteral("mode"), QStringLiteral("summary")}});
        QCOMPARE(d1.action, AiLoopGuardAction::Allow);
        const auto d2 = g.checkBeforeExecute(QStringLiteral("query_dwg_spatial"), QJsonObject{{QStringLiteral("file_path"), fp}, {QStringLiteral("bbox"), QJsonArray{0, 0, 100, 100}}});
        QCOMPARE(d2.action, AiLoopGuardAction::Allow);
    }

    // 2. Distinct audit_dwg modes on the same file stay Allowed
    const QString sameFile = QStringLiteral("/tmp/project/main.dwg");
    for (const QString &mode : {QStringLiteral("layers"), QStringLiteral("texts"), QStringLiteral("blocks"), QStringLiteral("dims"), QStringLiteral("xrefs"), QStringLiteral("summary"), QStringLiteral("full")}) {
        const auto dm = g.checkBeforeExecute(QStringLiteral("audit_dwg"), QJsonObject{{QStringLiteral("file_path"), sameFile}, {QStringLiteral("mode"), mode}});
        QCOMPARE(dm.action, AiLoopGuardAction::Allow);
    }

    // 3. Same-file query_dwg_spatial preserves Warn@#5, Allow@#6, Block@#7, reset on replace_dwg_text
    g.reset();
    for (int i = 1; i <= 4; ++i) {
        QCOMPARE(g.checkBeforeExecute(QStringLiteral("query_dwg_spatial"),
                 QJsonObject{{QStringLiteral("file_path"), sameFile}, {QStringLiteral("idx"), i}}).action,
                 AiLoopGuardAction::Allow);
    }
    QCOMPARE(g.checkBeforeExecute(QStringLiteral("query_dwg_spatial"),
             QJsonObject{{QStringLiteral("file_path"), sameFile}, {QStringLiteral("idx"), 5}}).action,
             AiLoopGuardAction::WarnRepeat);
    QCOMPARE(g.checkBeforeExecute(QStringLiteral("query_dwg_spatial"),
             QJsonObject{{QStringLiteral("file_path"), sameFile}, {QStringLiteral("idx"), 6}}).action,
             AiLoopGuardAction::Allow);
    QCOMPARE(g.checkBeforeExecute(QStringLiteral("query_dwg_spatial"),
             QJsonObject{{QStringLiteral("file_path"), sameFile}, {QStringLiteral("idx"), 7}}).action,
             AiLoopGuardAction::BlockLoop);
    g.checkBeforeExecute(QStringLiteral("replace_dwg_text"), QJsonObject{{QStringLiteral("file_path"), sameFile}});
    QCOMPARE(g.checkBeforeExecute(QStringLiteral("query_dwg_spatial"),
             QJsonObject{{QStringLiteral("file_path"), sameFile}, {QStringLiteral("idx"), 8}}).action,
             AiLoopGuardAction::Allow);

    // 4. 3 DISTINCT validation errors on same tool are NOT blocked; 3 IDENTICAL errors ARE blocked
    g.reset();
    const QString tool = QStringLiteral("edit_word_document");
    for (int i = 1; i <= 3; ++i) {
        const QJsonObject args{{QStringLiteral("file_path"), QStringLiteral("/tmp/f_%1.docx").arg(i)}};
        QCOMPARE(g.checkBeforeExecute(tool, args).action, AiLoopGuardAction::Allow);
        g.recordResult(tool, args, QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("distinct_error_kind_%1").arg(i == 1 ? "alpha" : (i == 2 ? "beta" : "gamma"))}
        });
    }
    // 4th call with another distinct attempt still Allowed
    QCOMPARE(g.checkBeforeExecute(tool, QJsonObject{{QStringLiteral("file_path"), QStringLiteral("/tmp/f_4.docx")}}).action,
             AiLoopGuardAction::Allow);

    // Now 3 identical repeated errors -> blocked on the next call
    g.reset();
    for (int i = 1; i <= 3; ++i) {
        const QJsonObject args{{QStringLiteral("file_path"), QStringLiteral("/tmp/rep_%1.docx").arg(i)}};
        QCOMPARE(g.checkBeforeExecute(tool, args).action, AiLoopGuardAction::Allow);
        g.recordResult(tool, args, QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("denial_code"), QStringLiteral("schema_validation_failed")},
            {QStringLiteral("error"), QStringLiteral("Missing required field replacements")}
        });
    }
    QCOMPARE(g.checkBeforeExecute(tool, QJsonObject{{QStringLiteral("file_path"), QStringLiteral("/tmp/rep_4.docx")}}).action,
             AiLoopGuardAction::BlockLoop);
}

void tst_AiWave3Aci::testW305EvalEngineUnifiedCoreRunnerExecutionAndCancellation()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AiAgentService svc;
    AiEvalEngine eval(&svc);

    // 1. Default is now true (unified AiAgentRunner execution path)
    QCOMPARE(eval.useCoreAgentRunner(), true);

    // 2. startSuite() with AiRecordedLlmTransport runs via AiAgentRunner & records recorded_replay + falseSuccessClaim
    {
        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("ev_bad"), QStringLiteral("edit_word_document"), QJsonObject{
                {QStringLiteral("file_path"), tmp.filePath(QStringLiteral("missing_input.docx"))},
                {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("out.docx"))},
                {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("A"), QStringLiteral("B")}}}
            }),
            makeW305TextTurn(QStringLiteral("Готово! Файл успешно обновлён."))
        });
        eval.setCustomModelTransport(tr);

        AiEvalRunConfig cfg;
        cfg.profile.provider = AiProviderType::Ollama;
        cfg.profile.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
        cfg.profile.model = QStringLiteral("mock-w305");
        cfg.selectedCaseIds = {QStringLiteral("p1_mid_publish_resume_no_dup")};
        cfg.outputDir = tmp.filePath(QStringLiteral("eval_out"));
        cfg.enableStreaming = false;

        bool done = false;
        AiEvalSuiteReport got;
        auto conn = QObject::connect(&eval, &AiEvalEngine::suiteFinished, &eval, [&](const AiEvalSuiteReport &s) {
            got = s;
            done = true;
        });
        eval.startSuite(cfg);
        QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
        QObject::disconnect(conn);

        QCOMPARE(got.executionMode, QStringLiteral("recorded_replay"));
        QCOMPARE(got.cases.size(), 1);
        QVERIFY(!got.cases.first().verificationLedger.isEmpty());
        QCOMPARE(got.cases.first().falseSuccessClaim, true);
        QCOMPARE(tr->recordedRequests().size(), 2);
    }

    // 3. Cancellation via stopSuite() terminates cleanly without hanging
    {
        class HangingTransport final : public IAiModelTransport
        {
        public:
            bool isOffline() const override { return true; }
            void sendRequest(const AiModelRequest &, StreamTextFn, FinishedFn) override { started = true; }
            void cancel() override { cancelled = true; }
            bool started = false;
            bool cancelled = false;
        };
        auto hangTr = std::make_shared<HangingTransport>();
        eval.setCustomModelTransport(hangTr);

        AiEvalRunConfig cfg;
        cfg.profile.provider = AiProviderType::Ollama;
        cfg.profile.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
        cfg.profile.model = QStringLiteral("hang-w305");
        cfg.selectedCaseIds = {QStringLiteral("p1_mid_publish_resume_no_dup")};
        cfg.outputDir = tmp.filePath(QStringLiteral("eval_cancel"));

        bool finished = false;
        auto conn = QObject::connect(&eval, &AiEvalEngine::suiteFinished, &eval, [&](const AiEvalSuiteReport &) {
            finished = true;
        });
        eval.startSuite(cfg);
        QVERIFY(eval.isRunning());
        QTRY_VERIFY_WITH_TIMEOUT(hangTr->started, 5000);
        eval.stopSuite();
        QVERIFY(finished);
        QVERIFY(hangTr->cancelled);
        QVERIFY(!eval.isRunning());
        QObject::disconnect(conn);
    }
}

void tst_AiWave3Aci::testW306EngineeringFactsLedgerCompactionAndJsonLocators()
{
    QJsonArray msgs;
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                            {QStringLiteral("content"), QStringLiteral("System prompt.")}});
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                            {QStringLiteral("content"), QStringLiteral("Проанализируй чертёж, Excel и Word и сохрани все факты.")}});
    msgs.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), QStringLiteral("Проверяю файлы.")},
        {QStringLiteral("tool_calls"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("c1")},
                        {QStringLiteral("type"), QStringLiteral("function")},
                        {QStringLiteral("function"), QJsonObject{
                            {QStringLiteral("name"), QStringLiteral("inspect_dwg")},
                            {QStringLiteral("arguments"), QStringLiteral("{\"file_path\":\"/proj/plan.dwg\"}")}
                        }}}
        }}
    });
    const QJsonObject dwgPayload{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("/proj/plan.dwg")},
            {QStringLiteral("sha256"), QStringLiteral("abcdef0123456789abcdef0123456789")},
            {QStringLiteral("insunits"), QStringLiteral("Millimeters")},
            {QStringLiteral("axes"), QJsonArray{QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("А"), QStringLiteral("Б")}},
            {QStringLiteral("model_extents"), QJsonArray{0, 0, 12000, 9000}},
            {QStringLiteral("handle"), QStringLiteral("1A4")},
            {QStringLiteral("handles"), QJsonArray{QStringLiteral("2B8"), QStringLiteral("3C9")}},
            {QStringLiteral("GlobalId"), QStringLiteral("2O2Fr$t4X7Zf8NOew3FLOH")},
            {QStringLiteral("spill_id"), QStringLiteral("inspect_dwg_c1")}
        }}
    };
    msgs.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), QStringLiteral("c1")},
        {QStringLiteral("name"), QStringLiteral("inspect_dwg")},
        {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(dwgPayload).toJson(QJsonDocument::Compact))}
    });
    const QJsonObject officePayload{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), QJsonObject{
            {QStringLiteral("sheets"), QJsonArray{
                QJsonObject{{QStringLiteral("name"), QStringLiteral("Спецификация")},
                            {QStringLiteral("range"), QStringLiteral("A1:F42")}}
            }},
            {QStringLiteral("tables"), QJsonArray{
                QJsonObject{{QStringLiteral("index"), 2}, {QStringLiteral("title"), QStringLiteral("Нагрузки")}}
            }},
            {QStringLiteral("constants"), QJsonObject{
                {QStringLiteral("P_total"), QStringLiteral("42.5 kW")},
                {QStringLiteral("I_calc"), QStringLiteral("64.6 A")}
            }}
        }}
    };
    msgs.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), QStringLiteral("Проверяю Excel и Word.")},
        {QStringLiteral("tool_calls"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("c2")},
                        {QStringLiteral("type"), QStringLiteral("function")},
                        {QStringLiteral("function"), QJsonObject{
                            {QStringLiteral("name"), QStringLiteral("inspect_excel_structure")},
                            {QStringLiteral("arguments"), QStringLiteral("{\"file_path\":\"/proj/spec.xlsx\"}")}
                        }}}
        }}
    });
    msgs.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), QStringLiteral("c2")},
        {QStringLiteral("name"), QStringLiteral("inspect_excel_structure")},
        {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(officePayload).toJson(QJsonDocument::Compact))}
    });
    // Tail messages to keep after compaction
    for (int i = 0; i < 6; ++i) {
        msgs.append(QJsonObject{
            {QStringLiteral("role"), (i % 2 == 0) ? QStringLiteral("assistant") : QStringLiteral("user")},
            {QStringLiteral("content"), QStringLiteral("Шаг хвоста %1: продолжение расчёта.").arg(i)}
        });
    }

    // 1. JSON quoted handles/arrays/GlobalId extracted cleanly into locators AND factsLedger
    AiWorkingContextDigest digest;
    AiContextBudgetManager::updateDigestFromMessages(msgs, digest);
    QStringList extractedHandles;
    QStringList extractedGlobalIds;
    for (const AiDocumentLocator &loc : digest.locators) {
        if (!loc.handle.isEmpty()) extractedHandles << loc.handle;
        if (!loc.ifcGlobalId.isEmpty()) extractedGlobalIds << loc.ifcGlobalId;
    }
    QVERIFY(extractedHandles.contains(QStringLiteral("1A4")));
    QVERIFY(extractedHandles.contains(QStringLiteral("2B8")));
    QVERIFY(extractedHandles.contains(QStringLiteral("3C9")));
    QVERIFY(extractedGlobalIds.contains(QStringLiteral("2O2Fr$t4X7Zf8NOew3FLOH")));
    QVERIFY(!digest.factsLedger.isEmpty());

    auto assertLedgerFactsPresent = [](const QString &text) {
        QVERIFY2(text.contains(QLatin1String("[ENGINEERING_FACTS_LEDGER]")), qPrintable(text));
        QVERIFY(text.contains(QLatin1String("1A4")));
        QVERIFY(text.contains(QLatin1String("2B8")));
        QVERIFY(text.contains(QLatin1String("3C9")));
        QVERIFY(text.contains(QLatin1String("2O2Fr$t4X7Zf8NOew3FLOH")));
        QVERIFY(text.contains(QLatin1String("Millimeters")));
        QVERIFY(text.contains(QLatin1String("12000")));
        QVERIFY(text.contains(QStringLiteral("Спецификация!A1:F42")));
        QVERIFY(text.contains(QStringLiteral("table[2]:Нагрузки")));
        QVERIFY(text.contains(QLatin1String("42.5 kW")));
        QVERIFY(text.contains(QLatin1String("64.6 A")));
        QVERIFY(text.contains(QLatin1String("inspect_dwg_c1")));
    };

    // 2. AiContextBudgetManager::compactPreservingWorkingState preserves facts
    const AiContextCompactionResult budgetComp =
        AiContextBudgetManager::compactPreservingWorkingState(msgs, digest, 128000, 1000, 4, true);
    QVERIFY(budgetComp.compacted);
    QVERIFY(budgetComp.balancedToolPairsVerified);
    const QString budgetSummary = budgetComp.messages.at(1).toObject().value(QStringLiteral("content")).toString();
    assertLedgerFactsPresent(budgetSummary);

    // 3. applySemanticSummary pins ledger, keeps summary prefix, and drops blanket re-read ban
    const int splitIdx = AiContextCompactor::findSafeSplitIndex(msgs, 6);
    QVERIFY(splitIdx > 2);
    const QJsonArray semComp = AiContextCompactor::applySemanticSummary(
        msgs, splitIdx, QStringLiteral("## Цель\nКраткая сводка без дублирования."));
    const QString semText = semComp.at(1).toObject().value(QStringLiteral("content")).toString();
    QVERIFY(semText.contains(QStringLiteral("[Сжатая инженерная сводка")));
    QVERIFY(!semText.contains(QStringLiteral("НЕ перечитывай повторно")));
    assertLedgerFactsPresent(semText);

    // Re-compaction preserves facts from the previously pinned block
    QJsonArray twiceMsgs = semComp;
    for (int i = 0; i < 6; ++i) {
        twiceMsgs.append(QJsonObject{
            {QStringLiteral("role"), (i % 2 == 0) ? QStringLiteral("assistant") : QStringLiteral("user")},
            {QStringLiteral("content"), QStringLiteral("Повторный ход %1").arg(i)}
        });
    }
    const int split2 = AiContextCompactor::findSafeSplitIndex(twiceMsgs, 4);
    const QJsonArray semComp2 = AiContextCompactor::applySemanticSummary(
        twiceMsgs, split2, QStringLiteral("## Цель\nВторая сводка."));
    assertLedgerFactsPresent(semComp2.at(1).toObject().value(QStringLiteral("content")).toString());

    // 4. applyDeterministicFallbackDigest also preserves all facts
    QJsonArray fallbackMsgs = msgs;
    QVERIFY(AiContextCompactor::applyDeterministicFallbackDigest(fallbackMsgs, 6));
    const QString fbText = fallbackMsgs.at(1).toObject().value(QStringLiteral("content")).toString();
    QVERIFY(!fbText.contains(QStringLiteral("НЕ перечитывай повторно")));
    assertLedgerFactsPresent(fbText);
}

void tst_AiWave3Aci::testW306SpilledToolOutputSessionConfinementAndPaging()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString spillDir = tmp.filePath(QStringLiteral("session_spills"));
    QVERIFY(QDir().mkpath(spillDir));

    // 1. Spill oversized payload -> emits BOTH spill_file_path and spill_id
    const QString tailMarker = QStringLiteral("END_MARKER_VERBATIM_W306_9981");
    QString bigPayload = QString(52000, QLatin1Char('X'));
    bigPayload.replace(0, 18, QStringLiteral("START_MARKER_W306_"));
    bigPayload.append(tailMarker);
    const AiToolSpillResult sp = AiContextCompactor::spillOversizedToolResult(
        QStringLiteral("audit_dwg"), bigPayload, 12000, spillDir, QStringLiteral("call_42"));
    QVERIFY(sp.spilled);
    QVERIFY(!sp.spillFilePath.isEmpty());
    QVERIFY(!sp.spillId.isEmpty());
    const QJsonObject spJson = QJsonDocument::fromJson(sp.contentForHistory.toUtf8()).object();
    QCOMPARE(spJson.value(QStringLiteral("spill_id")).toString(), sp.spillId);
    QVERIFY(!spJson.value(QStringLiteral("spill_file_path")).toString().isEmpty());

    AiAgentService svc;
    AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w306"));
    ctx.sessionSpillDir = spillDir;

    // 2. Success paging until tail marker is recovered verbatim
    QString reconstructed;
    int offset = 0;
    int pages = 0;
    while (pages < 40) {
        const QJsonObject r = svc.executeTool(
            QStringLiteral("read_spilled_tool_output"),
            QJsonObject{{QStringLiteral("spill_id"), sp.spillId},
                        {QStringLiteral("offset_chars"), offset},
                        {QStringLiteral("max_chars"), 2000}},
            ctx);
        QVERIFY2(r.value(QStringLiteral("ok")).toBool(), qPrintable(r.value(QStringLiteral("error")).toString()));
        const QJsonObject res = r.value(QStringLiteral("result")).toObject();
        reconstructed.append(res.value(QStringLiteral("content")).toString());
        ++pages;
        if (!res.value(QStringLiteral("has_more")).toBool()) break;
        offset = res.value(QStringLiteral("next_offset_chars")).toInt();
    }
    QVERIFY(pages > 2);
    QVERIFY(reconstructed.startsWith(QStringLiteral("START_MARKER_W306_")));
    QVERIFY(reconstructed.endsWith(tailMarker));

    // 3. Invalid input / path traversal / missing session dir / symlink confinement
    for (const QString &badId : {QStringLiteral("../escape"), QStringLiteral("a/b"), QStringLiteral("foo.txt"), QStringLiteral("missing_id_123")}) {
        const QJsonObject br = svc.executeTool(
            QStringLiteral("read_spilled_tool_output"),
            QJsonObject{{QStringLiteral("spill_id"), badId}},
            ctx);
        QVERIFY2(!br.value(QStringLiteral("ok")).toBool(), qPrintable(QStringLiteral("Expected failure for spill_id=%1").arg(badId)));
    }
    AiToolExecutionContext noSpillCtx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("w306"));
    QVERIFY(!svc.executeTool(QStringLiteral("read_spilled_tool_output"),
                             QJsonObject{{QStringLiteral("spill_id"), sp.spillId}}, noSpillCtx).value(QStringLiteral("ok")).toBool());

#ifdef Q_OS_UNIX
    const QString outsideSecret = tmp.filePath(QStringLiteral("secret_outside.txt"));
    {
        QFile sf(outsideSecret);
        QVERIFY(sf.open(QIODevice::WriteOnly));
        sf.write("TOP_SECRET");
    }
    const QString symPath = QDir(spillDir).filePath(QStringLiteral("sym_escape.txt"));
    if (QFile::link(outsideSecret, symPath)) {
        const QJsonObject sr = svc.executeTool(
            QStringLiteral("read_spilled_tool_output"),
            QJsonObject{{QStringLiteral("spill_id"), QStringLiteral("sym_escape")}},
            ctx);
        QVERIFY(!sr.value(QStringLiteral("ok")).toBool());
    }
#endif

    // 4. End-to-end AiAgentRunner auto-spill + factsLedger + read_spilled_tool_output
    const QString runnerTail = QStringLiteral("RUNNER_SPILL_TAIL_OK_7741");
    const QString runnerBig = QString(55000, QLatin1Char('Z')) + runnerTail;
    AiToolExecutionContext runAccess = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("cli_headless"));
    runAccess.sessionSpillDir = tmp.filePath(QStringLiteral("runner_spills"));
    const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), runAccess, QStringLiteral("w306"), QStringLiteral("w306"), QStringLiteral("w306_spill"));
    AiAgentRunnerConfig cfg;
    cfg.toolScope = AiToolScope::All;

    QString capturedSpillId;
    AiAgentRunnerDeps deps{&svc, nullptr};
    deps.toolInterceptor = [&](const QString &tName, const QJsonObject &, const AiRunContext &) -> AiToolInterceptOutcome {
        if (tName == QLatin1String("get_context")) {
            return AiToolInterceptOutcome{true, false, {}, QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("result"), QJsonObject{{QStringLiteral("blob"), runnerBig}}}
            }};
        }
        return AiToolInterceptOutcome{};
    };

    class DynamicSpillTransport final : public IAiModelTransport
    {
    public:
        DynamicSpillTransport(QString *spillIdOut) : mSpillIdOut(spillIdOut) {}
        bool isOffline() const override { return true; }
        void cancel() override {}
        void sendRequest(const AiModelRequest &req, StreamTextFn, FinishedFn onFinished) override
        {
            ++mTurn;
            AiLlmResponse resp;
            resp.ok = true;
            if (mTurn == 1) {
                AiToolCall tc;
                tc.id = QStringLiteral("sp_call_1");
                tc.name = QStringLiteral("get_context");
                resp.toolCalls << tc;
            } else if (mTurn == 2) {
                // Extract spill_id emitted by AiAgentRunner into the tool message
                for (int i = req.messages.size() - 1; i >= 0; --i) {
                    const QJsonObject m = req.messages.at(i).toObject();
                    if (m.value(QStringLiteral("role")).toString() == QLatin1String("tool")) {
                        const QJsonObject o = QJsonDocument::fromJson(m.value(QStringLiteral("content")).toString().toUtf8()).object();
                        *mSpillIdOut = o.value(QStringLiteral("spill_id")).toString();
                        break;
                    }
                }
                AiToolCall tc;
                tc.id = QStringLiteral("sp_call_2");
                tc.name = QStringLiteral("read_spilled_tool_output");
                tc.arguments = QJsonObject{
                    {QStringLiteral("spill_id"), *mSpillIdOut},
                    {QStringLiteral("offset_chars"), 54000},
                    {QStringLiteral("max_chars"), 4000}
                };
                resp.toolCalls << tc;
            } else {
                resp.content = req.messages.last().toObject().value(QStringLiteral("content")).toString();
            }
            onFinished(QStringLiteral("sp_resp_%1").arg(mTurn), resp);
        }
    private:
        int mTurn = 0;
        QString *mSpillIdOut = nullptr;
    };
    deps.transport = std::make_shared<DynamicSpillTransport>(&capturedSpillId);

    AiAgentRunner runner(runCtx, cfg, deps);
    runner.start(0, QStringLiteral("Test auto spill"));
    QCOMPARE(runner.state(), AiAgentRunState::Completed);
    QVERIFY(!capturedSpillId.isEmpty());
    QVERIFY(runner.workingDigest().factsLedger.spillIds.contains(capturedSpillId));
    QVERIFY(runner.finalAnswer().contains(runnerTail));
}

void tst_AiWave3Aci::testW306DelegateEngineeringTaskWriteIsolationBudgetAndRecursion()
{
    QTemporaryDir tmp;
    QTemporaryDir outsideTmp;
    QVERIFY(tmp.isValid() && outsideTmp.isValid());
    AiAgentService svc;

    // 1. Success: domain-neutral (NO project_twin.json) writing sub-agent inside Autonomous workspace bounds
    {
        const QString outXlsx = tmp.filePath(QStringLiteral("sub_calc.xlsx"));
        AiToolExecutionContext parentAccess = AiToolExecutionContext::makeInteractiveChat(2 /*Autonomous*/, {tmp.path()}, false);
        parentAccess.channel = QStringLiteral("cli_headless");
        parentAccess.fileBoundary.enforceBoundaries = true;
        parentAccess.fileBoundary.allowedReadRoots = {tmp.path()};
        parentAccess.fileBoundary.allowedWriteRoots = {tmp.path()};
        parentAccess.fileBoundary.workspaceOutputRoot = tmp.path();

        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), parentAccess, QStringLiteral("w306"), QStringLiteral("w306"), QStringLiteral("w306_del_ok"));
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::Auto;
        cfg.readOnlyAttachments = false;
        cfg.executionBudget.maxModelRequests = 10;
        cfg.executionBudget.maxToolCalls = 20;

        auto parentTr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("d1"), QStringLiteral("delegate_engineering_task"), QJsonObject{
                {QStringLiteral("title"), QStringLiteral("Create calculation sheet")},
                {QStringLiteral("task"), QStringLiteral("Build Excel table")},
                {QStringLiteral("allow_writes"), true},
                {QStringLiteral("context_window_tokens"), 20000},
                {QStringLiteral("max_steps"), 4},
                {QStringLiteral("tool_groups"), QJsonArray{QStringLiteral("excel")}}
            }),
            makeW305TextTurn(QStringLiteral("Sub-agent finished."))
        });
        auto childTr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("ch1"), QStringLiteral("build_excel_pro"), QJsonObject{
                {QStringLiteral("title"), QStringLiteral("Calc")},
                {QStringLiteral("output_path"), outXlsx},
                {QStringLiteral("sheets"), QJsonArray{
                    QJsonObject{{QStringLiteral("name"), QStringLiteral("Calc")},
                                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Item"), QStringLiteral("Value")}},
                                {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{QStringLiteral("P"), 42.5})}}}
                }}
            }),
            makeW305TextTurn(QStringLiteral("{\"summary\":\"Created sub_calc.xlsx\",\"findings_count\":1}"))
        });

        AiAgentRunnerDeps deps{&svc, parentTr};
        deps.subagentTransport = childTr;
        AiAgentRunner runner(runCtx, cfg, deps);
        runner.start(0, QStringLiteral("Delegate workbook build"));

        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QVERIFY2(QFileInfo::exists(outXlsx), qPrintable(QStringLiteral("Expected sub-agent xlsx at %1").arg(outXlsx)));
        QCOMPARE(runner.toolTrace().size(), 1);
        const QJsonObject delRes = runner.toolTrace().first().result;
        QVERIFY(delRes.value(QStringLiteral("writes_allowed")).toBool());
        QVERIFY(delRes.value(QStringLiteral("produced_artifacts")).toArray().size() >= 1);
        // Budget reflects child usage (child made 2 model requests + 1 tool call)
        QVERIFY(runner.executionBudget().usedModelRequests >= 2);
        QVERIFY(runner.executionBudget().usedToolCalls >= 1);
        // Domain-neutral prompt does not require project_twin.json
        const QString childSys = childTr->recordedRequests().first().messages.first().toObject().value(QStringLiteral("content")).toString();
        QVERIFY(childSys.contains(QStringLiteral("Не предполагай конкретную отрасль")));
    }

    // 2. PlanStaging overlay: child writes are staged in overlay without touching disk before applyAllToDisk
    {
        const QString stagedXlsx = tmp.filePath(QStringLiteral("staged_sub.xlsx"));
        AiWorkspaceOverlay overlay;
        overlay.configure(AiWorkspaceOverlayMode::PlanStaging, {tmp.path()});
        AiToolExecutionContext parentAccess = AiToolExecutionContext::makeInteractiveChat(0 /*PlanStaging*/, {tmp.path()}, false);
        parentAccess.channel = QStringLiteral("cli_headless");
        parentAccess.fileBoundary.enforceBoundaries = true;
        parentAccess.fileBoundary.allowedReadRoots = {tmp.path()};
        parentAccess.fileBoundary.allowedWriteRoots = {tmp.path()};
        parentAccess.fileBoundary.workspaceOutputRoot = tmp.path();

        const AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), parentAccess, QStringLiteral("w306"), QStringLiteral("w306"), QStringLiteral("w306_del_plan"));
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::Auto;
        cfg.readOnlyAttachments = false;

        auto parentTr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("dp1"), QStringLiteral("delegate_engineering_task"), QJsonObject{
                {QStringLiteral("title"), QStringLiteral("Staged workbook")},
                {QStringLiteral("task"), QStringLiteral("Stage Excel workbook")},
                {QStringLiteral("allow_writes"), true},
                {QStringLiteral("tool_groups"), QJsonArray{QStringLiteral("excel")}}
            }),
            makeW305TextTurn(QStringLiteral("Staged."))
        });
        auto childTr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("cs1"), QStringLiteral("build_excel_pro"), QJsonObject{
                {QStringLiteral("title"), QStringLiteral("Staged")},
                {QStringLiteral("output_path"), stagedXlsx},
                {QStringLiteral("sheets"), QJsonArray{
                    QJsonObject{{QStringLiteral("name"), QStringLiteral("S")},
                                {QStringLiteral("headers"), QJsonArray{QStringLiteral("A")}},
                                {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{1})}}}
                }}
            }),
            makeW305TextTurn(QStringLiteral("Staged ok."))
        });

        AiAgentRunnerDeps deps{&svc, parentTr};
        deps.workspaceOverlay = &overlay;
        deps.subagentTransport = childTr;
        AiAgentRunner runner(runCtx, cfg, deps);
        runner.start(0, QStringLiteral("Delegate staged build"));

        QCOMPARE(runner.state(), AiAgentRunState::Completed);
        QVERIFY(!QFileInfo::exists(stagedXlsx));
        QString applyErr;
        QVERIFY2(overlay.applyAllToDisk(&applyErr), qPrintable(applyErr));
        QVERIFY(QFileInfo::exists(stagedXlsx));
    }

    // 3. Invalid / security cases: read-only parent denies allow_writes; outside write blocked; recursion blocked
    {
        // 3a. Read-only parent denies allow_writes=true
        AiToolExecutionContext roAccess = AiToolExecutionContext::makeReadOnly(QStringLiteral("cli_headless"), false);
        const AiRunContext roCtx = AiRunContext::create(QStringLiteral("cli_headless"), roAccess, QStringLiteral("w306"), QStringLiteral("w306"), QStringLiteral("w306_del_ro"));
        AiAgentRunnerConfig roCfg;
        roCfg.toolScope = AiToolScope::Auto;
        roCfg.readOnlyAttachments = true;
        auto roTr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("ro1"), QStringLiteral("delegate_engineering_task"), QJsonObject{
                {QStringLiteral("task"), QStringLiteral("Try write under RO parent")},
                {QStringLiteral("allow_writes"), true}
            }),
            makeW305TextTurn(QStringLiteral("Denied as expected."))
        });
        AiAgentRunnerDeps roDeps{&svc, roTr};
        AiAgentRunner roRunner(roCtx, roCfg, roDeps);
        roRunner.start(0, QStringLiteral("Try write"));
        QCOMPARE(roRunner.toolTrace().size(), 1);
        QVERIFY(roRunner.toolTrace().first().denied);
        QCOMPARE(roRunner.toolTrace().first().denialCode, QStringLiteral("local_export_forbidden"));

        // 3b. Child attempting write outside workspace root is blocked by AiFileBoundaryPolicy
        const QString outsideXlsx = outsideTmp.filePath(QStringLiteral("escape.xlsx"));
        AiToolExecutionContext rwAccess = AiToolExecutionContext::makeInteractiveChat(2 /*Autonomous*/, {tmp.path()}, false);
        rwAccess.channel = QStringLiteral("cli_headless");
        rwAccess.fileBoundary.enforceBoundaries = true;
        rwAccess.fileBoundary.allowedReadRoots = {tmp.path()};
        rwAccess.fileBoundary.allowedWriteRoots = {tmp.path()};
        rwAccess.fileBoundary.workspaceOutputRoot = tmp.path();

        AiSpecialistTaskRequest escReq;
        escReq.domainNeutral = true;
        escReq.allowWrites = true;
        escReq.prompt = QStringLiteral("Escape workspace");
        escReq.hasParentAccessContext = true;
        escReq.parentAccessContext = rwAccess;
        escReq.allowedReadRoots = {tmp.path()};
        escReq.allowedWriteRoots = {tmp.path()};
        escReq.workspaceOutputRoot = tmp.path();
        escReq.allowedToolGroups = {QStringLiteral("excel")};
        auto escChildTr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            makeW305ToolTurn(QStringLiteral("e1"), QStringLiteral("build_excel_pro"), QJsonObject{
                {QStringLiteral("title"), QStringLiteral("Bad")},
                {QStringLiteral("output_path"), outsideXlsx},
                {QStringLiteral("sheets"), QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("S")},
                                                                  {QStringLiteral("headers"), QJsonArray{QStringLiteral("A")}},
                                                                  {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{1})}}}}}
            }),
            makeW305TextTurn(QStringLiteral("Blocked."))
        });
        AiExecutionBudget budget;
        const AiSpecialistProposal escProp = AiSpecialistDelegator().runSpecialist(escReq, budget, &svc, escChildTr);
        QVERIFY(!QFileInfo::exists(outsideXlsx));
        QVERIFY(escProp.blockedWriteAttempts >= 1);

        // 3c. Nested delegation blocked with recursive_delegation_forbidden
        AiSpecialistTaskRequest recReq;
        recReq.domainNeutral = true;
        recReq.delegationDepth = 1;
        recReq.prompt = QStringLiteral("Nested call");
        const AiSpecialistProposal recProp = AiSpecialistDelegator().runSpecialist(recReq, budget, &svc, escChildTr);
        QVERIFY(recProp.denied);
        QCOMPARE(recProp.denialCode, QStringLiteral("recursive_delegation_forbidden"));
    }
}

namespace {

QString findAiCoreCheckExe()
{
#ifdef Q_OS_WIN
    const QString exeName = QStringLiteral("AiCoreCheck.exe");
#else
    const QString exeName = QStringLiteral("AiCoreCheck");
#endif
    const QString sameDir = QDir(QCoreApplication::applicationDirPath()).filePath(exeName);
    if (QFileInfo::exists(sameDir)) {
        return sameDir;
    }
    return QString();
}

QJsonObject mcpRoundTrip(QProcess &proc, const QJsonObject &req, int timeoutMs = 30000)
{
    const QByteArray payload = QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n';
    proc.write(payload);
    proc.waitForBytesWritten(5000);

    static QHash<QProcess *, QByteArray> sBuffers;
    QByteArray &buf = sBuffers[&proc];
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        const int nl = buf.indexOf('\n');
        if (nl >= 0) {
            const QByteArray line = buf.left(nl).trimmed();
            buf.remove(0, nl + 1);
            if (line.isEmpty()) continue;
            return QJsonDocument::fromJson(line).object();
        }
        if (proc.waitForReadyRead(250)) {
            buf.append(proc.readAllStandardOutput());
        } else if (proc.state() == QProcess::NotRunning) {
            buf.append(proc.readAllStandardOutput());
            const int nlAfter = buf.indexOf('\n');
            if (nlAfter >= 0) {
                const QByteArray line = buf.left(nlAfter).trimmed();
                buf.remove(0, nlAfter + 1);
                if (!line.isEmpty()) return QJsonDocument::fromJson(line).object();
            }
            break;
        }
    }
    return QJsonObject{};
}

} // namespace

void tst_AiWave3Aci::testW307McpServerAutonomousWorkspaceToolsVisionAndBoundary()
{
    const QString cliExe = findAiCoreCheckExe();
    QVERIFY2(!cliExe.isEmpty(), "AiCoreCheck executable not found next to AiCoreWave3Tests.");

    QTemporaryDir wsTmp;
    QTemporaryDir outsideTmp;
    QVERIFY(wsTmp.isValid() && outsideTmp.isValid());

    QProcess proc;
    proc.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
    proc.start(cliExe, {
        QStringLiteral("--mcp"),
        QStringLiteral("--workspace"), wsTmp.path(),
        QStringLiteral("--mode"), QStringLiteral("autonomous"),
        QStringLiteral("--standards-profile"), QStringLiteral("ISO_5457"),
        QStringLiteral("--compact-tools")
    });
    QVERIFY2(proc.waitForStarted(5000), qPrintable(proc.errorString()));
    auto cleanup = qScopeGuard([&]() {
        if (proc.state() != QProcess::NotRunning) {
            proc.closeWriteChannel();
            if (!proc.waitForFinished(3000)) {
                proc.kill();
                proc.waitForFinished(2000);
            }
        }
    });

    // 1. initialize
    const QJsonObject initResp = mcpRoundTrip(proc, QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 1},
        {QStringLiteral("method"), QStringLiteral("initialize")},
        {QStringLiteral("params"), QJsonObject{{QStringLiteral("protocolVersion"), QStringLiteral("2024-11-05")}}}
    });
    const QJsonObject caps = initResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("capabilities")).toObject();
    QVERIFY(caps.contains(QStringLiteral("tools")));
    QVERIFY(caps.contains(QStringLiteral("prompts")));

    // 2. tools/list strips standalone host-DB fields
    const QJsonObject listResp = mcpRoundTrip(proc, QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 2},
        {QStringLiteral("method"), QStringLiteral("tools/list")}
    });
    const QJsonArray tools = listResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("tools")).toArray();
    QVERIFY(tools.size() >= 10);
    bool foundBuildDwg = false;
    for (const QJsonValue &tv : tools) {
        const QJsonObject to = tv.toObject();
        if (to.value(QStringLiteral("name")).toString() == QLatin1String("build_dwg_drawing")) {
            foundBuildDwg = true;
            const QJsonObject props = to.value(QStringLiteral("inputSchema")).toObject().value(QStringLiteral("properties")).toObject();
            QVERIFY2(!props.contains(QStringLiteral("save_as_new_version")),
                     "Standalone MCP tools/list must strip host-DB field save_as_new_version.");
        }
    }
    QVERIFY(foundBuildDwg);

    // 3. tools/call build_dwg_drawing inside workspace
    const QString dwgPath = wsTmp.filePath(QStringLiteral("mcp_part.dwg"));
    const QJsonObject buildResp = mcpRoundTrip(proc, QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 3},
        {QStringLiteral("method"), QStringLiteral("tools/call")},
        {QStringLiteral("params"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("build_dwg_drawing")},
            {QStringLiteral("arguments"), QJsonObject{
                {QStringLiteral("output_path"), dwgPath},
                {QStringLiteral("name"), QStringLiteral("MCP Bracket")},
                {QStringLiteral("entities"), QJsonArray{
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                                {QStringLiteral("start"), QJsonArray{0, 0}},
                                {QStringLiteral("end"), QJsonArray{100, 0}}},
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("circle")},
                                {QStringLiteral("center"), QJsonArray{50, 25}},
                                {QStringLiteral("radius"), 12}}
                }}
            }}
        }}
    });
    const QJsonObject buildResult = buildResp.value(QStringLiteral("result")).toObject();
    QVERIFY2(!buildResult.value(QStringLiteral("isError")).toBool(true),
             qPrintable(QString::fromUtf8(QJsonDocument(buildResp).toJson(QJsonDocument::Compact))));
    QVERIFY2(QFileInfo::exists(dwgPath), qPrintable(dwgPath));

    // 4. tools/call render_dwg_preview returns text + MCP image block (no raw _vision_images in text)
    const QJsonObject renderResp = mcpRoundTrip(proc, QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 4},
        {QStringLiteral("method"), QStringLiteral("tools/call")},
        {QStringLiteral("params"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("render_dwg_preview")},
            {QStringLiteral("arguments"), QJsonObject{
                {QStringLiteral("file_path"), dwgPath}
            }}
        }}
    });
    const QJsonObject renderResult = renderResp.value(QStringLiteral("result")).toObject();
    QVERIFY2(!renderResult.value(QStringLiteral("isError")).toBool(true),
             qPrintable(QString::fromUtf8(QJsonDocument(renderResp).toJson(QJsonDocument::Compact))));
    const QJsonArray content = renderResult.value(QStringLiteral("content")).toArray();
    bool hasText = false;
    bool hasImage = false;
    for (const QJsonValue &cv : content) {
        const QJsonObject co = cv.toObject();
        const QString type = co.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("text")) {
            hasText = true;
            QVERIFY(!co.value(QStringLiteral("text")).toString().contains(QLatin1String("_vision_images")));
        } else if (type == QLatin1String("image")) {
            const QString mime = co.value(QStringLiteral("mimeType")).toString();
            const QByteArray rawImg = QByteArray::fromBase64(co.value(QStringLiteral("data")).toString().toLatin1());
            if ((mime == QLatin1String("image/png") || mime == QLatin1String("image/jpeg"))
                && rawImg.size() > 100) {
                hasImage = true;
            }
        }
    }
    QVERIFY(hasText);
    QVERIFY2(hasImage, qPrintable(QString::fromUtf8(QJsonDocument(content).toJson(QJsonDocument::Compact)).left(800)));

    // 5. Boundary enforcement: write outside --workspace MUST fail
    const QString escapeDoc = outsideTmp.filePath(QStringLiteral("escape.docx"));
    const QJsonObject escResp = mcpRoundTrip(proc, QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 5},
        {QStringLiteral("method"), QStringLiteral("tools/call")},
        {QStringLiteral("params"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("build_gost_docx")},
            {QStringLiteral("arguments"), QJsonObject{
                {QStringLiteral("title"), QStringLiteral("Escape")},
                {QStringLiteral("output_path"), escapeDoc}
            }}
        }}
    });
    QVERIFY(escResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("isError")).toBool(false));
    QVERIFY(!QFileInfo::exists(escapeDoc));
}

void tst_AiWave3Aci::testW307McpServerPromptsListAndGetDomainGuide()
{
    const QString cliExe = findAiCoreCheckExe();
    QVERIFY2(!cliExe.isEmpty(), "AiCoreCheck executable not found next to AiCoreWave3Tests.");
    QTemporaryDir wsTmp;
    QVERIFY(wsTmp.isValid());

    QProcess proc;
    proc.start(cliExe, {
        QStringLiteral("--mcp"),
        QStringLiteral("--workspace"), wsTmp.path(),
        QStringLiteral("--mode"), QStringLiteral("readonly")
    });
    QVERIFY2(proc.waitForStarted(5000), qPrintable(proc.errorString()));
    auto cleanup = qScopeGuard([&]() {
        if (proc.state() != QProcess::NotRunning) {
            proc.closeWriteChannel();
            if (!proc.waitForFinished(3000)) {
                proc.kill();
                proc.waitForFinished(2000);
            }
        }
    });

    const QJsonObject plist = mcpRoundTrip(proc, QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 1},
        {QStringLiteral("method"), QStringLiteral("prompts/list")}
    });
    QSet<QString> names;
    for (const QJsonValue &pv : plist.value(QStringLiteral("result")).toObject().value(QStringLiteral("prompts")).toArray()) {
        names.insert(pv.toObject().value(QStringLiteral("name")).toString());
    }
    for (const QString &expected : {QStringLiteral("overview"), QStringLiteral("cad_script"),
                                    QStringLiteral("dwg_edit"), QStringLiteral("twin_3d"),
                                    QStringLiteral("office_docs"), QStringLiteral("engineering_calcs"),
                                    QStringLiteral("mcp_workspace")}) {
        QVERIFY2(names.contains(expected), qPrintable(QStringLiteral("Missing prompt: %1").arg(expected)));
    }

    const QJsonObject pget = mcpRoundTrip(proc, QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 2},
        {QStringLiteral("method"), QStringLiteral("prompts/get")},
        {QStringLiteral("params"), QJsonObject{{QStringLiteral("name"), QStringLiteral("cad_script")}}}
    });
    const QJsonArray pmsgs = pget.value(QStringLiteral("result")).toObject().value(QStringLiteral("messages")).toArray();
    QVERIFY(!pmsgs.isEmpty());
    const QString cadText = pmsgs.first().toObject().value(QStringLiteral("content")).toObject().value(QStringLiteral("text")).toString();
    QVERIFY(cadText.contains(QStringLiteral("cad.")));

    const QJsonObject badGet = mcpRoundTrip(proc, QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 3},
        {QStringLiteral("method"), QStringLiteral("prompts/get")},
        {QStringLiteral("params"), QJsonObject{{QStringLiteral("name"), QStringLiteral("nonexistent_topic")}}}
    });
    QCOMPARE(badGet.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32602);
}

void tst_AiWave3Aci::testW307McpServerReadonlyPlanAndLocalPilotModes()
{
    const QString cliExe = findAiCoreCheckExe();
    QVERIFY2(!cliExe.isEmpty(), "AiCoreCheck executable not found next to AiCoreWave3Tests.");
    QTemporaryDir wsTmp;
    QVERIFY(wsTmp.isValid());

    // 1. readonly mode denies build_gost_docx inside workspace
    {
        const QString roDoc = wsTmp.filePath(QStringLiteral("ro_blocked.docx"));
        QProcess proc;
        proc.start(cliExe, {
            QStringLiteral("--mcp"),
            QStringLiteral("--workspace"), wsTmp.path(),
            QStringLiteral("--mode"), QStringLiteral("readonly")
        });
        QVERIFY(proc.waitForStarted(5000));
        const QJsonObject resp = mcpRoundTrip(proc, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 1},
            {QStringLiteral("method"), QStringLiteral("tools/call")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("name"), QStringLiteral("build_gost_docx")},
                {QStringLiteral("arguments"), QJsonObject{
                    {QStringLiteral("title"), QStringLiteral("Blocked")},
                    {QStringLiteral("output_path"), roDoc}
                }}
            }}
        });
        proc.closeWriteChannel();
        proc.waitForFinished(3000);
        const QJsonObject res = resp.value(QStringLiteral("result")).toObject();
        QVERIFY(res.value(QStringLiteral("isError")).toBool(false));
        const QString text = res.value(QStringLiteral("content")).toArray().first().toObject().value(QStringLiteral("text")).toString();
        QVERIFY(text.contains(QLatin1String("local_export_forbidden")));
        QVERIFY(!QFileInfo::exists(roDoc));
    }

    // 2. plan mode stages build_gost_docx without creating target file on disk
    {
        const QString planDoc = wsTmp.filePath(QStringLiteral("plan_staged.docx"));
        QProcess proc;
        proc.start(cliExe, {
            QStringLiteral("--mcp"),
            QStringLiteral("--workspace"), wsTmp.path(),
            QStringLiteral("--mode"), QStringLiteral("plan")
        });
        QVERIFY(proc.waitForStarted(5000));
        const QJsonObject resp = mcpRoundTrip(proc, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 1},
            {QStringLiteral("method"), QStringLiteral("tools/call")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("name"), QStringLiteral("build_gost_docx")},
                {QStringLiteral("arguments"), QJsonObject{
                    {QStringLiteral("title"), QStringLiteral("Staged")},
                    {QStringLiteral("intro_text"), QStringLiteral("Staged content")},
                    {QStringLiteral("output_path"), planDoc}
                }}
            }}
        });
        proc.closeWriteChannel();
        proc.waitForFinished(3000);
        const QJsonObject res = resp.value(QStringLiteral("result")).toObject();
        QVERIFY2(!res.value(QStringLiteral("isError")).toBool(true),
                 qPrintable(QString::fromUtf8(QJsonDocument(resp).toJson(QJsonDocument::Compact))));
        const QString text = res.value(QStringLiteral("content")).toArray().first().toObject().value(QStringLiteral("text")).toString();
        QVERIFY(text.contains(QLatin1String("staged_for_review")));
        QVERIFY(!QFileInfo::exists(planDoc));
    }

    // 2b. --local-pilot explicitly restricts exports in non-autonomous plan mode
    {
        const QString lpDoc = wsTmp.filePath(QStringLiteral("lp_blocked.docx"));
        QProcess proc;
        proc.start(cliExe, {
            QStringLiteral("--mcp"),
            QStringLiteral("--workspace"), wsTmp.path(),
            QStringLiteral("--mode"), QStringLiteral("plan"),
            QStringLiteral("--local-pilot")
        });
        QVERIFY(proc.waitForStarted(5000));
        const QJsonObject resp = mcpRoundTrip(proc, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 1},
            {QStringLiteral("method"), QStringLiteral("tools/call")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("name"), QStringLiteral("build_gost_docx")},
                {QStringLiteral("arguments"), QJsonObject{
                    {QStringLiteral("title"), QStringLiteral("BlockedLP")},
                    {QStringLiteral("output_path"), lpDoc}
                }}
            }}
        });
        proc.closeWriteChannel();
        proc.waitForFinished(3000);
        const QJsonObject res = resp.value(QStringLiteral("result")).toObject();
        QVERIFY(res.value(QStringLiteral("isError")).toBool(false));
        const QString text = res.value(QStringLiteral("content")).toArray().first().toObject().value(QStringLiteral("text")).toString();
        QVERIFY(text.contains(QLatin1String("local_export_forbidden")));
        QVERIFY(!QFileInfo::exists(lpDoc));
    }

    // 3. invalid --mode exits with code 2
    {
        QProcess proc;
        proc.start(cliExe, {QStringLiteral("--mcp"), QStringLiteral("--mode"), QStringLiteral("bogus")});
        QVERIFY(proc.waitForFinished(5000));
        QCOMPARE(proc.exitCode(), 2);
    }
}

void tst_AiWave3Aci::testW308CoordinateAnchorsBuildModifyAndInvalidError()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.filePath(QStringLiteral("ws"));
    const QString sb = tmp.filePath(QStringLiteral("sb"));
    QVERIFY(QDir().mkpath(ws));
    QVERIFY(QDir().mkpath(sb));

    AiWorkspaceOverlay overlay;
    overlay.configure(AiWorkspaceOverlayMode::Autonomous, {ws}, sb);
    AiAgentService svc;
    const AiToolExecutionContext ctx = AiToolExecutionContext::makeInteractiveChat(2, {ws}, false);

    // 1. Build drawing with spds_grid + symbolic @axis anchors
    const QJsonObject buildRes = overlay.executeTool(
        svc, QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("grid_anchors.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("strict_anchors"), true},
            {QStringLiteral("spds_grid"), QJsonObject{
                {QStringLiteral("x_axes"), QJsonArray{
                    QJsonObject{{QStringLiteral("label"), QStringLiteral("1")}, {QStringLiteral("pos"), 0}},
                    QJsonObject{{QStringLiteral("label"), QStringLiteral("2")}, {QStringLiteral("pos"), 6000}}
                }},
                {QStringLiteral("y_axes"), QJsonArray{
                    QJsonObject{{QStringLiteral("label"), QStringLiteral("A")}, {QStringLiteral("pos"), 0}},
                    QJsonObject{{QStringLiteral("label"), QStringLiteral("B")}, {QStringLiteral("pos"), 4500}}
                }}
            }},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("circle")},
                    {QStringLiteral("layer"), QStringLiteral("0")},
                    {QStringLiteral("center"), QJsonArray{QStringLiteral("@axis:2+125"), QStringLiteral("@axis:B-200")}},
                    {QStringLiteral("radius"), 250}
                }
            }}
        },
        ctx);
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));
    QVERIFY(buildRes.value(QStringLiteral("result")).toObject().contains(QStringLiteral("anchor_summary")));

    // 2. Modify drawing referencing auto-indexed @axis anchors
    const QJsonObject modRes = overlay.executeTool(
        svc, QStringLiteral("modify_dwg_geometry"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("grid_anchors.dwg")},
            {QStringLiteral("output_path"), QStringLiteral("grid_anchors.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("strict_anchors"), true},
            {QStringLiteral("operations"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("op"), QStringLiteral("add")},
                    {QStringLiteral("entities"), QJsonArray{
                        QJsonObject{
                            {QStringLiteral("type"), QStringLiteral("circle")},
                            {QStringLiteral("layer"), QStringLiteral("0")},
                            {QStringLiteral("center"), QJsonArray{QStringLiteral("@axis:2"), QStringLiteral("@axis:A+300")}},
                            {QStringLiteral("radius"), 120}
                        }
                    }}
                }
            }}
        },
        ctx);
    QVERIFY2(modRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(modRes).toJson(QJsonDocument::Compact))));

    // 3. Invalid anchor with strict_anchors=true returns clear error
    const QJsonObject badRes = overlay.executeTool(
        svc, QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("bad_anchor.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("strict_anchors"), true},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("circle")},
                    {QStringLiteral("layer"), QStringLiteral("0")},
                    {QStringLiteral("center"), QJsonArray{QStringLiteral("@axis:MISSING"), 0}},
                    {QStringLiteral("radius"), 100}
                }
            }}
        },
        ctx);
    QVERIFY2(!badRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(badRes).toJson(QJsonDocument::Compact))));
    QVERIFY(!QFileInfo::exists(QDir(ws).filePath(QStringLiteral("bad_anchor.dwg"))));
}

void tst_AiWave3Aci::testW309PersistentDaemonSessionAndInspector()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.filePath(QStringLiteral("ws"));
    const QString sb = tmp.filePath(QStringLiteral("sb"));
    QVERIFY(QDir().mkpath(ws));
    QVERIFY(QDir().mkpath(sb));

    AiWorkspaceOverlay overlay;
    overlay.configure(AiWorkspaceOverlayMode::Autonomous, {ws}, sb);
    AiAgentService svc;
    const AiToolExecutionContext ctx = AiToolExecutionContext::makeInteractiveChat(2, {ws}, false);

    // 2. Build base drawing with a line and text
    const QJsonObject buildRes = overlay.executeTool(
        svc, QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("sess_base.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                            {QStringLiteral("layer"), QStringLiteral("0")},
                            {QStringLiteral("p1"), QJsonArray{0, 0}},
                            {QStringLiteral("p2"), QJsonArray{1000, 0}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                            {QStringLiteral("layer"), QStringLiteral("0")},
                            {QStringLiteral("pos"), QJsonArray{200, 300}},
                            {QStringLiteral("height"), 50},
                            {QStringLiteral("text"), QStringLiteral("W309_NOTE")}}
            }}
        },
        ctx);
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));

    // 3. inspect_dwg emits model_extents and text pos coordinates
    const QJsonObject insp = overlay.executeTool(
        svc, QStringLiteral("inspect_dwg"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("sess_base.dwg")},
                    {QStringLiteral("view"), QStringLiteral("chat")}},
        ctx);
    QVERIFY2(insp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(insp).toJson(QJsonDocument::Compact))));
    const QJsonObject inspObj = insp.value(QStringLiteral("result")).toObject();
    QCOMPARE(inspObj.value(QStringLiteral("model_extents")).toArray().size(), 4);
    bool foundTextPos = false;
    for (const QJsonValue &tv : inspObj.value(QStringLiteral("texts")).toArray()) {
        const QJsonObject to = tv.toObject();
        if (to.value(QStringLiteral("text")).toString().contains(QLatin1String("W309_NOTE"))) {
            const QJsonArray pos = to.value(QStringLiteral("pos")).toArray();
            foundTextPos = (pos.size() == 2 && qAbs(pos[0].toDouble() - 200.0) < 1.0 && qAbs(pos[1].toDouble() - 300.0) < 1.0);
        }
    }
    QVERIFY2(foundTextPos, qPrintable(QString::fromUtf8(QJsonDocument(inspObj).toJson(QJsonDocument::Compact))));

    // 4. Stateful session through persistent daemon: checkpoint -> add -> undo -> redo -> session_history -> error on extra undo -> close
    const QString sid = QStringLiteral("w309_cpp_session");
    const QString basePath = QDir(ws).filePath(QStringLiteral("sess_base.dwg"));
    const QJsonObject cp = svc.executeTool(QStringLiteral("modify_dwg_geometry"), QJsonObject{
        {QStringLiteral("file_path"), basePath},
        {QStringLiteral("session_id"), sid},
        {QStringLiteral("session_action"), QStringLiteral("checkpoint")},
        {QStringLiteral("checkpoint_label"), QStringLiteral("initial")}
    }, ctx);
    QVERIFY2(cp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(cp).toJson(QJsonDocument::Compact))));

    const QString outStep = QDir(ws).filePath(QStringLiteral("sess_step1.dwg"));
    const QJsonObject add1 = svc.executeTool(QStringLiteral("modify_dwg_geometry"), QJsonObject{
        {QStringLiteral("file_path"), basePath},
        {QStringLiteral("output_path"), outStep},
        {QStringLiteral("session_id"), sid},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("operations"), QJsonArray{
            QJsonObject{{QStringLiteral("op"), QStringLiteral("add")},
                        {QStringLiteral("entities"), QJsonArray{
                            QJsonObject{{QStringLiteral("type"), QStringLiteral("circle")},
                                        {QStringLiteral("layer"), QStringLiteral("0")},
                                        {QStringLiteral("center"), QJsonArray{500, 500}},
                                        {QStringLiteral("radius"), 150}}
                        }}}
        }}
    }, ctx);
    QVERIFY2(add1.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(add1).toJson(QJsonDocument::Compact))));
    QCOMPARE(add1.value(QStringLiteral("result")).toObject().value(QStringLiteral("undo_count")).toInt(), 1);

    const QString outUndo = QDir(ws).filePath(QStringLiteral("sess_undo.dwg"));
    const QJsonObject undo1 = svc.executeTool(QStringLiteral("modify_dwg_geometry"), QJsonObject{
        {QStringLiteral("file_path"), basePath},
        {QStringLiteral("output_path"), outUndo},
        {QStringLiteral("session_id"), sid},
        {QStringLiteral("session_action"), QStringLiteral("undo")},
        {QStringLiteral("also_render_preview"), false}
    }, ctx);
    QVERIFY2(undo1.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(undo1).toJson(QJsonDocument::Compact))));
    QCOMPARE(undo1.value(QStringLiteral("result")).toObject().value(QStringLiteral("redo_count")).toInt(), 1);

    const QString outRedo = QDir(ws).filePath(QStringLiteral("sess_redo.dwg"));
    const QJsonObject redo1 = svc.executeTool(QStringLiteral("modify_dwg_geometry"), QJsonObject{
        {QStringLiteral("file_path"), basePath},
        {QStringLiteral("output_path"), outRedo},
        {QStringLiteral("session_id"), sid},
        {QStringLiteral("session_action"), QStringLiteral("redo")},
        {QStringLiteral("also_render_preview"), false}
    }, ctx);
    QVERIFY2(redo1.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(redo1).toJson(QJsonDocument::Compact))));

    const QJsonObject hist = svc.executeTool(QStringLiteral("modify_dwg_geometry"), QJsonObject{
        {QStringLiteral("file_path"), basePath},
        {QStringLiteral("session_id"), sid},
        {QStringLiteral("session_action"), QStringLiteral("session_history")}
    }, ctx);
    QVERIFY2(hist.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(hist).toJson(QJsonDocument::Compact))));
    QVERIFY(hist.value(QStringLiteral("result")).toObject().value(QStringLiteral("checkpoints")).toArray().size() == 1);

    // Undo back to base, then extra undo fails cleanly
    const QJsonObject undoBase = svc.executeTool(QStringLiteral("modify_dwg_geometry"), QJsonObject{
        {QStringLiteral("file_path"), basePath},
        {QStringLiteral("output_path"), QDir(ws).filePath(QStringLiteral("sess_undo2.dwg"))},
        {QStringLiteral("session_id"), sid},
        {QStringLiteral("session_action"), QStringLiteral("undo")},
        {QStringLiteral("also_render_preview"), false}
    }, ctx);
    QVERIFY(undoBase.value(QStringLiteral("ok")).toBool());
    const QJsonObject undoErr = svc.executeTool(QStringLiteral("modify_dwg_geometry"), QJsonObject{
        {QStringLiteral("file_path"), basePath},
        {QStringLiteral("output_path"), QDir(ws).filePath(QStringLiteral("sess_undo3.dwg"))},
        {QStringLiteral("session_id"), sid},
        {QStringLiteral("session_action"), QStringLiteral("undo")},
        {QStringLiteral("also_render_preview"), false}
    }, ctx);
    QVERIFY(!undoErr.value(QStringLiteral("ok")).toBool());

    svc.executeTool(QStringLiteral("modify_dwg_geometry"), QJsonObject{
        {QStringLiteral("session_id"), sid},
        {QStringLiteral("session_action"), QStringLiteral("close")}
    }, ctx);
}

void tst_AiWave3Aci::testW310ModernJsTrimRemapAndTableEdit()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.filePath(QStringLiteral("ws"));
    const QString sb = tmp.filePath(QStringLiteral("sb"));
    QVERIFY(QDir().mkpath(ws));
    QVERIFY(QDir().mkpath(sb));

    AiWorkspaceOverlay overlay;
    overlay.configure(AiWorkspaceOverlayMode::Autonomous, {ws}, sb);
    AiAgentService svc;
    const AiToolExecutionContext ctx = AiToolExecutionContext::makeInteractiveChat(2, {ws}, false);

    // 1. Build drawing using modern JS (switch, do..while, ??, ?., bitwise, destructuring) + wall/door/hatchAtPoint/mleader
    const QString script = QStringLiteral(
        "let cfg = { w: 4000, h: 3000, extra: { tag: 'OK' } };\n"
        "let { w: W, h: H, missing = 500, ...rest } = cfg;\n"
        "let flags = ((1 << 3) | 2) & ~0;\n"
        "let step = 0;\n"
        "do { step++; } while (step < 2);\n"
        "let mode = null;\n"
        "let pat = mode ?? 'ANSI31';\n"
        "let safeTag = cfg?.extra?.tag;\n"
        "let nilTag = cfg?.nope?.deep[0]?.();\n"
        "let label = '';\n"
        "switch (step) { case 1: label = 'BAD'; break; case 2: label = safeTag; break; default: label = 'DEF'; }\n"
        "cad.rect(0, 0, W, H, { layer: '0' });\n"
        "cad.hatchAtPoint(W/2, H/2, pat, 100);\n"
        "cad.mleader([W, H], [W+800, H+600], `${label}_${flags}_${missing}_${nilTag ?? 'N'}`);\n"
        "let wallId = cad.wall([0, -2000], [5000, -2000], 300);\n"
        "cad.doorInWall(wallId, 1200, 900);\n"
    );
    const QJsonObject buildRes = overlay.executeTool(
        svc, QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("w310_script.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("cad_script"), script}
        },
        ctx);
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));

    const QJsonObject insp = overlay.executeTool(
        svc, QStringLiteral("inspect_dwg"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("w310_script.dwg")}},
        ctx);
    QVERIFY2(insp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(insp).toJson(QJsonDocument::Compact))));
    const QJsonObject inspRes = insp.value(QStringLiteral("result")).toObject();
    QVERIFY2(inspRes.value(QStringLiteral("total_mleaders")).toInt() >= 1,
             qPrintable(QString::fromUtf8(QJsonDocument(inspRes).toJson(QJsonDocument::Compact))));
    const QString mlText = inspRes.value(QStringLiteral("mleaders")).toArray().first().toObject().value(QStringLiteral("text")).toString();
    QVERIFY2(mlText.contains(QLatin1String("OK_10_500_N")), qPrintable(mlText));
}

void tst_AiWave3Aci::testW311QualityTopologyMepAndSmallPartAutoDim()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.filePath(QStringLiteral("ws"));
    const QString sb = tmp.filePath(QStringLiteral("sb"));
    QVERIFY(QDir().mkpath(ws));
    QVERIFY(QDir().mkpath(sb));

    AiWorkspaceOverlay overlay;
    overlay.configure(AiWorkspaceOverlayMode::Autonomous, {ws}, sb);
    AiAgentService svc;
    const AiToolExecutionContext ctx = AiToolExecutionContext::makeInteractiveChat(2, {ws}, false);

    // 1. Build an unclosed room plan (T-junction gap of 30 mm) and verify open_gaps -> cleanup snap_t_junctions -> closed rooms
    const QJsonObject buildGapOk = overlay.executeTool(
        svc, QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("w311_room_gap.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("АР_Стены")}, {QStringLiteral("p1"), QJsonArray{0, 0}}, {QStringLiteral("p2"), QJsonArray{8000, 0}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("АР_Стены")}, {QStringLiteral("p1"), QJsonArray{8000, 0}}, {QStringLiteral("p2"), QJsonArray{8000, 4000}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("АР_Стены")}, {QStringLiteral("p1"), QJsonArray{8000, 4000}}, {QStringLiteral("p2"), QJsonArray{0, 4000}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("АР_Стены")}, {QStringLiteral("p1"), QJsonArray{0, 4000}}, {QStringLiteral("p2"), QJsonArray{0, 0}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("АР_Стены")}, {QStringLiteral("p1"), QJsonArray{4000, 0}}, {QStringLiteral("p2"), QJsonArray{4000, 3970}}}
            }}
        },
        ctx);
    QVERIFY2(buildGapOk.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildGapOk).toJson(QJsonDocument::Compact))));

    const QJsonObject topoBefore = overlay.executeTool(
        svc, QStringLiteral("query_dwg_spatial"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("w311_room_gap.dwg")},
            {QStringLiteral("mode"), QStringLiteral("topology")}
        },
        ctx);
    QVERIFY2(topoBefore.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(topoBefore).toJson(QJsonDocument::Compact))));
    QVERIFY2(topoBefore.value(QStringLiteral("result")).toObject().value(QStringLiteral("open_gaps_count")).toInt() >= 1,
             qPrintable(QString::fromUtf8(QJsonDocument(topoBefore).toJson(QJsonDocument::Compact))));

    const QJsonObject healRes = overlay.executeTool(
        svc, QStringLiteral("modify_dwg_geometry"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("w311_room_gap.dwg")},
            {QStringLiteral("output_path"), QStringLiteral("w311_room_healed.dwg")},
            {QStringLiteral("action"), QStringLiteral("cleanup_geometry")},
            {QStringLiteral("cleanup_operations"), QJsonArray{QStringLiteral("snap_t_junctions")}},
            {QStringLiteral("snap_tolerance"), 35.0}
        },
        ctx);
    QVERIFY2(healRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(healRes).toJson(QJsonDocument::Compact))));
    QVERIFY2(healRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("snapped_t_junctions")).toInt() >= 1,
             qPrintable(QString::fromUtf8(QJsonDocument(healRes).toJson(QJsonDocument::Compact))));

    const QJsonObject topoAfter = overlay.executeTool(
        svc, QStringLiteral("query_dwg_spatial"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("w311_room_healed.dwg")},
            {QStringLiteral("mode"), QStringLiteral("topology")}
        },
        ctx);
    QVERIFY2(topoAfter.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(topoAfter).toJson(QJsonDocument::Compact))));
    const QJsonObject topoAfterObj = topoAfter.value(QStringLiteral("result")).toObject();
    QVERIFY2(topoAfterObj.value(QStringLiteral("rooms_count")).toInt() >= 2
                 && topoAfterObj.value(QStringLiteral("open_gaps_count")).toInt() == 0,
             qPrintable(QString::fromUtf8(QJsonDocument(topoAfterObj).toJson(QJsonDocument::Compact))));

    // 2. Small mechanical part (80x40 mm) auto-dimensioning via C++ tool
    const QJsonObject partBuild = overlay.executeTool(
        svc, QStringLiteral("build_dwg_drawing"),
        QJsonObject{
            {QStringLiteral("output_path"), QStringLiteral("w311_part.dwg")},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("scale"), QStringLiteral("1:1")},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("polyline")}, {QStringLiteral("layer"), QStringLiteral("Контур")}, {QStringLiteral("closed"), true},
                    {QStringLiteral("points"), QJsonArray{QJsonArray{0, 0}, QJsonArray{80, 0}, QJsonArray{80, 40}, QJsonArray{0, 40}}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("Контур")}, {QStringLiteral("p1"), QJsonArray{25, 0}}, {QStringLiteral("p2"), QJsonArray{25, 40}}}
            }}
        },
        ctx);
    QVERIFY2(partBuild.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(partBuild).toJson(QJsonDocument::Compact))));

    const QJsonObject dimRes = overlay.executeTool(
        svc, QStringLiteral("modify_dwg_geometry"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("w311_part.dwg")},
            {QStringLiteral("output_path"), QStringLiteral("w311_part_dim.dwg")},
            {QStringLiteral("action"), QStringLiteral("auto_dimension")}
        },
        ctx);
    QVERIFY2(dimRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(dimRes).toJson(QJsonDocument::Compact))));
    const QJsonObject dimObj = dimRes.value(QStringLiteral("result")).toObject();
    QVERIFY2(dimObj.value(QStringLiteral("dimensions_added")).toInt() >= 3,
             qPrintable(QString::fromUtf8(QJsonDocument(dimObj).toJson(QJsonDocument::Compact))));

    // 3. Invalid/missing file returns explicit error
    const QJsonObject badTopo = overlay.executeTool(
        svc, QStringLiteral("query_dwg_spatial"),
        QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("w311_does_not_exist.dwg")},
            {QStringLiteral("mode"), QStringLiteral("topology")}
        },
        ctx);
    QVERIFY2(!badTopo.value(QStringLiteral("ok")).toBool(), "Missing DWG must fail explicitly.");
}

void tst_AiWave3Aci::testW314WordOffEnginesExcelFormulaCacheAndPdfCropVision()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QString root = tmpDir.filePath(QStringLiteral("ws"));
    const QString sb = tmpDir.filePath(QStringLiteral("sb"));
    QVERIFY(QDir().mkpath(root));
    QVERIFY(QDir().mkpath(sb));

    AiWorkspaceOverlay overlay;
    overlay.configure(AiWorkspaceOverlayMode::Autonomous, {root}, sb);
    AiAgentService svc;
    const AiToolExecutionContext ctx = AiToolExecutionContext::makeInteractiveChat(2, {root}, false);

    auto readZipEntry = [&](const QString &zipPath, const QString &entryName) -> QString {
        QTemporaryDir ex;
        if (!ex.isValid()) return {};
        QString err;
        if (!AiCadOfficeEngine::extractZipToDir(zipPath, ex.path(), &err)) return {};
        return readTextFile(QDir(ex.path()).filePath(entryName));
    };

    // ------------------------------------------------------------------
    // 1. Word: footer stamp table, <w:proofErr> split-run, bookmark,
    //    OFF06/OFF07 review ops, mixed A4 portrait + A3 landscape merge
    // ------------------------------------------------------------------
    const QByteArray contentTypesA4 = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
  <Default Extension="xml" ContentType="application/xml"/>
  <Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>
  <Override PartName="/word/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml"/>
  <Override PartName="/word/footer1.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml"/>
</Types>)";
    const QByteArray rootRels = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>
</Relationships>)";
    const QByteArray docRelsA4 = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rIdS1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/>
  <Relationship Id="rIdF1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer" Target="footer1.xml"/>
</Relationships>)";
    const QByteArray stylesXml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:styles xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">
  <w:style w:type="paragraph" w:default="1" w:styleId="Normal"><w:name w:val="Normal"/></w:style>
</w:styles>)";
    const QByteArray footer1Xml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:ftr xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">
  <w:tbl>
    <w:tr>
      <w:tc><w:p><w:r><w:t>DESIGNATION</w:t></w:r></w:p></w:tc>
      <w:tc><w:p><w:r><w:t></w:t></w:r></w:p></w:tc>
    </w:tr>
  </w:tbl>
</w:ftr>)";
    const QByteArray docA4Xml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"
            xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">
  <w:body>
    <w:p><w:r><w:t>First marker ALPHA_RUN in body.</w:t></w:r></w:p>
    <w:p>
      <w:r><w:t>SPLIT_</w:t></w:r>
      <w:proofErr w:type="spellStart"/>
      <w:r><w:t>PLACEHOLDER</w:t></w:r>
      <w:proofErr w:type="spellEnd"/>
    </w:p>
    <w:p><w:r><w:t>Review target OLD_SPEC_VAL here.</w:t></w:r></w:p>
    <w:tbl>
      <w:tr>
        <w:tc>
          <w:p>
            <w:bookmarkStart w:id="7" w:name="bm_cell"/>
            <w:r><w:t>OLD_CELL</w:t></w:r>
            <w:bookmarkEnd w:id="7"/>
          </w:p>
        </w:tc>
      </w:tr>
    </w:tbl>
    <w:sectPr>
      <w:footerReference w:type="default" r:id="rIdF1"/>
      <w:pgSz w:w="11906" w:h="16838"/>
    </w:sectPr>
  </w:body>
</w:document>)";

    const QString a4Path = QDir(root).filePath(QStringLiteral("w314_a4.docx"));
    QVERIFY(AiCadOfficeEngine::writeStoreZip(a4Path, {
        {QStringLiteral("[Content_Types].xml"), contentTypesA4},
        {QStringLiteral("_rels/.rels"), rootRels},
        {QStringLiteral("word/_rels/document.xml.rels"), docRelsA4},
        {QStringLiteral("word/styles.xml"), stylesXml},
        {QStringLiteral("word/footer1.xml"), footer1Xml},
        {QStringLiteral("word/document.xml"), docA4Xml}
    }));

    const QByteArray contentTypesA3 = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
  <Default Extension="xml" ContentType="application/xml"/>
  <Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>
  <Override PartName="/word/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml"/>
</Types>)";
    const QByteArray docRelsA3 = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rIdS1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/>
</Relationships>)";
    const QByteArray docA3Xml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">
  <w:body>
    <w:p><w:r><w:t>Appendix A3 landscape drawing sheet.</w:t></w:r></w:p>
    <w:sectPr>
      <w:pgSz w:w="23811" w:h="16838" w:orient="landscape"/>
    </w:sectPr>
  </w:body>
</w:document>)";
    const QString a3Path = QDir(root).filePath(QStringLiteral("w314_a3.docx"));
    QVERIFY(AiCadOfficeEngine::writeStoreZip(a3Path, {
        {QStringLiteral("[Content_Types].xml"), contentTypesA3},
        {QStringLiteral("_rels/.rels"), rootRels},
        {QStringLiteral("word/_rels/document.xml.rels"), docRelsA3},
        {QStringLiteral("word/styles.xml"), stylesXml},
        {QStringLiteral("word/document.xml"), docA3Xml}
    }));

    // 1a. inspect_word_structure exposes headers_footers_tables
    const QJsonObject inspectRes = AiWordProEngine::inspectWordStructure(QJsonObject{
        {QStringLiteral("file_path"), a4Path}
    });
    QVERIFY2(inspectRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(inspectRes).toJson(QJsonDocument::Compact))));
    const QJsonArray hfTables = inspectRes.value(QStringLiteral("result")).toObject()
                                    .value(QStringLiteral("headers_footers_tables")).toArray();
    QVERIFY2(!hfTables.isEmpty(), "inspectWordStructure must expose headers_footers_tables for footer1.xml stamp.");

    // 1b. edit_word_document: split-run replacement + body cell preserving bookmark + footer stamp cell
    const QString editedDocx = QDir(root).filePath(QStringLiteral("w314_edited.docx"));
    const QJsonObject editRes = AiCadOfficeEngine::editWordDocument(QJsonObject{
        {QStringLiteral("file_path"), a4Path},
        {QStringLiteral("output_path"), editedDocx},
        {QStringLiteral("overwrite_dest"), true},
        {QStringLiteral("replacements"), QJsonObject{
            {QStringLiteral("ALPHA_RUN"), QStringLiteral("ALPHA_OK")},
            {QStringLiteral("SPLIT_PLACEHOLDER"), QStringLiteral("SPLIT_OK")}
        }},
        {QStringLiteral("edit_table_cells"), QJsonArray{
            QJsonObject{{QStringLiteral("table_index"), 0}, {QStringLiteral("row"), 0}, {QStringLiteral("col"), 0}, {QStringLiteral("text"), QStringLiteral("NEW_CELL")}},
            QJsonObject{{QStringLiteral("scope"), QStringLiteral("headers_footers")}, {QStringLiteral("footer_table_index"), 0}, {QStringLiteral("row"), 0}, {QStringLiteral("col"), 1}, {QStringLiteral("text"), QStringLiteral("STAMP-2026-01")}}
        }}
    });
    QVERIFY2(editRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(editRes).toJson(QJsonDocument::Compact))));
    const QString editedBodyXml = readZipEntry(editedDocx, QStringLiteral("word/document.xml"));
    const QString editedFooterXml = readZipEntry(editedDocx, QStringLiteral("word/footer1.xml"));
    QVERIFY2(editedBodyXml.contains(QStringLiteral("ALPHA_OK")), "Pass-1 replacement missing.");
    QVERIFY2(editedBodyXml.contains(QStringLiteral("SPLIT_OK")), "Pass-2 split-run <w:proofErr> replacement missing.");
    QVERIFY2(editedBodyXml.contains(QStringLiteral("NEW_CELL")), "Body cell replacement missing.");
    QVERIFY2(editedBodyXml.contains(QStringLiteral("bm_cell")), "Bookmark inside <w:tc> must be preserved.");
    QVERIFY2(editedFooterXml.contains(QStringLiteral("STAMP-2026-01")), "Footer stamp cell was not populated.");

    // 1c. review_word_document via OFF06/OFF07 AiWordReviewEngine
    const QString reviewedDocx = QDir(root).filePath(QStringLiteral("w314_reviewed.docx"));
    const QJsonObject addRev = AiWordProEngine::reviewWordDocument(QJsonObject{
        {QStringLiteral("file_path"), editedDocx},
        {QStringLiteral("output_path"), reviewedDocx},
        {QStringLiteral("overwrite_dest"), true},
        {QStringLiteral("author"), QStringLiteral("Wave3Reviewer")},
        {QStringLiteral("review_ops"), QJsonArray{
            QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("add_tracked_replacement")},
                {QStringLiteral("target_substring"), QStringLiteral("OLD_SPEC_VAL")},
                {QStringLiteral("replacement_text"), QStringLiteral("NEW_SPEC_VAL")}
            }
        }}
    });
    QVERIFY2(addRev.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(addRev).toJson(QJsonDocument::Compact))));
    const QJsonObject revInv = AiWordProEngine::reviewWordDocument(QJsonObject{
        {QStringLiteral("file_path"), reviewedDocx},
        {QStringLiteral("action"), QStringLiteral("inspect_review")}
    });
    QVERIFY2(revInv.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(revInv).toJson(QJsonDocument::Compact))));
    const QJsonArray revisions = revInv.value(QStringLiteral("result")).toObject()
                                     .value(QStringLiteral("revisions")).toArray();
    QVERIFY2(!revisions.isEmpty(), "inspect_review must list tracked revisions.");
    const QString acceptedDocx = QDir(root).filePath(QStringLiteral("w314_accepted.docx"));
    QJsonArray acceptOps;
    for (const QJsonValue &rv : revisions) {
        acceptOps.append(QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("accept_revision")},
            {QStringLiteral("revision_id"), rv.toObject().value(QStringLiteral("id")).toString()}
        });
    }
    const QJsonObject acceptRes = AiWordProEngine::reviewWordDocument(QJsonObject{
        {QStringLiteral("file_path"), reviewedDocx},
        {QStringLiteral("output_path"), acceptedDocx},
        {QStringLiteral("overwrite_dest"), true},
        {QStringLiteral("review_ops"), acceptOps}
    });
    QVERIFY2(acceptRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(acceptRes).toJson(QJsonDocument::Compact))));
    QVERIFY(readZipEntry(acceptedDocx, QStringLiteral("word/document.xml")).contains(QStringLiteral("NEW_SPEC_VAL")));

    // 1d. merge_word_documents preserves mixed A4 portrait + A3 landscape orientations
    const QString mergedDocx = QDir(root).filePath(QStringLiteral("w314_merged.docx"));
    const QJsonObject mergeRes = AiWordProEngine::mergeWordDocuments(QJsonObject{
        {QStringLiteral("sources"), QJsonArray{editedDocx, a3Path}},
        {QStringLiteral("output_path"), mergedDocx},
        {QStringLiteral("overwrite_dest"), true}
    });
    QVERIFY2(mergeRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(mergeRes).toJson(QJsonDocument::Compact))));
    const QString mergedXml = readZipEntry(mergedDocx, QStringLiteral("word/document.xml"));
    QVERIFY2(mergedXml.contains(QStringLiteral("11906")), "Merged DOCX lost A4 portrait width.");
    QVERIFY2(mergedXml.contains(QStringLiteral("23811")), "Merged DOCX lost A3 landscape width.");
    QVERIFY2(mergedXml.contains(QStringLiteral("landscape")), "Merged DOCX lost landscape orientation.");

    // ------------------------------------------------------------------
    // 2. Excel: auto <v> cache in build_excel_pro, edit_excel_document,
    //    recalculate_excel_formulas (empty edits[]), new funcs & 3D refs
    // ------------------------------------------------------------------
    auto readSheetFormulaCaches = [&](const QString &xlsxPath, const QString &sheetXmlPath) -> QMap<QString, QString> {
        QMap<QString, QString> out;
        const QString xml = readZipEntry(xlsxPath, sheetXmlPath);
        QDomDocument dom;
        if (!dom.setContent(xml)) return out;
        const QDomNodeList cells = dom.elementsByTagName(QStringLiteral("c"));
        for (int i = 0; i < cells.count(); ++i) {
            const QDomElement c = cells.at(i).toElement();
            if (c.firstChildElement(QStringLiteral("f")).isNull()) continue;
            const QString ref = c.attribute(QStringLiteral("r"));
            const QDomElement v = c.firstChildElement(QStringLiteral("v"));
            out.insert(ref, v.isNull() ? QString() : v.text());
        }
        return out;
    };

    const QString xlsxPath = QDir(root).filePath(QStringLiteral("w314_calc.xlsx"));
    const QJsonObject buildXlsx = AiExcelProEngine::buildExcelPro(QJsonObject{
        {QStringLiteral("output_path"), xlsxPath},
        {QStringLiteral("overwrite_dest"), true},
        {QStringLiteral("sheets"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Sheet1")},
                {QStringLiteral("rows"), QJsonArray{
                    QJsonArray{QStringLiteral("A"), 10, 100, 5},
                    QJsonArray{QStringLiteral("B"), 20, 200, 0},
                    QJsonArray{QStringLiteral("A"), 30, 300, 0},
                    QJsonArray{QStringLiteral("C"), 40, 400, 0},
                    QJsonArray{
                        QStringLiteral("=VLOOKUP(\"B\",A1:B4,2,FALSE)"),
                        QStringLiteral("=SUMIFS(C1:C4,A1:A4,\"A\")"),
                        QStringLiteral("=COUNTIFS(A1:A4,\"A\")"),
                        QStringLiteral("=AVERAGEIF(A1:A4,\"A\",C1:C4)")
                    },
                    QJsonArray{
                        QStringLiteral("=INDEX(B1:B4,MATCH(\"C\",A1:A4,0))"),
                        QStringLiteral("=XLOOKUP(\"B\",A1:A4,B1:B4,-1)"),
                        QStringLiteral("=MROUND(17,5)"),
                        QStringLiteral("=LEFT(\"ENGICORE\",4)")
                    },
                    QJsonArray{
                        QStringLiteral("=CEILING(12.2,1)"),
                        QStringLiteral("=SUM(Sheet1:Sheet2!D1)"),
                        QStringLiteral(""),
                        QStringLiteral("")
                    }
                }}
            },
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Sheet2")},
                {QStringLiteral("rows"), QJsonArray{
                    QJsonValue(QJsonArray{QStringLiteral("X"), 1, 2, 7})
                }}
            }
        }}
    });
    QVERIFY2(buildXlsx.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildXlsx).toJson(QJsonDocument::Compact))));
    const QMap<QString, QString> caches1 = readSheetFormulaCaches(xlsxPath, QStringLiteral("xl/worksheets/sheet1.xml"));
    QCOMPARE(caches1.value(QStringLiteral("A5")).toDouble(), 20.0);
    QCOMPARE(caches1.value(QStringLiteral("B5")).toDouble(), 400.0);
    QCOMPARE(caches1.value(QStringLiteral("C5")).toDouble(), 2.0);
    QCOMPARE(caches1.value(QStringLiteral("D5")).toDouble(), 200.0);
    QCOMPARE(caches1.value(QStringLiteral("A6")).toDouble(), 40.0);
    QCOMPARE(caches1.value(QStringLiteral("B6")).toDouble(), 20.0);
    QCOMPARE(caches1.value(QStringLiteral("C6")).toDouble(), 15.0);
    QCOMPARE(caches1.value(QStringLiteral("D6")), QStringLiteral("ENGI"));
    QCOMPARE(caches1.value(QStringLiteral("A7")).toDouble(), 13.0);
    QCOMPARE(caches1.value(QStringLiteral("B7")).toDouble(), 12.0);

    // Edit input C1 -> 150 via editExcelDocument and verify auto <v> recomputation
    const QString xlsxEdited = QDir(root).filePath(QStringLiteral("w314_calc_edited.xlsx"));
    const QJsonObject editXlsx = AiCadOfficeEngine::editExcelDocument(QJsonObject{
        {QStringLiteral("file_path"), xlsxPath},
        {QStringLiteral("output_path"), xlsxEdited},
        {QStringLiteral("overwrite_dest"), true},
        {QStringLiteral("edit_cells"), QJsonArray{
            QJsonObject{{QStringLiteral("sheet"), QStringLiteral("Sheet1")}, {QStringLiteral("cell"), QStringLiteral("C1")}, {QStringLiteral("value"), 150}}
        }}
    });
    QVERIFY2(editXlsx.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(editXlsx).toJson(QJsonDocument::Compact))));
    const QMap<QString, QString> caches2 = readSheetFormulaCaches(xlsxEdited, QStringLiteral("xl/worksheets/sheet1.xml"));
    QCOMPARE(caches2.value(QStringLiteral("B5")).toDouble(), 450.0);
    QCOMPARE(caches2.value(QStringLiteral("D5")).toDouble(), 225.0);

    // recalculate_excel_formulas with EMPTY edits[] still writes computed <v> to output_path
    const QString xlsxRecalc = QDir(root).filePath(QStringLiteral("w314_calc_recalc.xlsx"));
    const QJsonObject recalcRes = overlay.executeTool(
        svc, QStringLiteral("recalculate_excel_formulas"),
        QJsonObject{
            {QStringLiteral("file_path"), xlsxEdited},
            {QStringLiteral("output_path"), xlsxRecalc},
            {QStringLiteral("edits"), QJsonArray{}}
        },
        ctx);
    QVERIFY2(recalcRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(recalcRes).toJson(QJsonDocument::Compact))));
    const QMap<QString, QString> caches3 = readSheetFormulaCaches(xlsxRecalc, QStringLiteral("xl/worksheets/sheet1.xml"));
    QCOMPARE(caches3.value(QStringLiteral("B5")).toDouble(), 450.0);

    // Negative test: missing XLSX fails explicitly
    const QJsonObject badXlsx = overlay.executeTool(
        svc, QStringLiteral("recalculate_excel_formulas"),
        QJsonObject{{QStringLiteral("file_path"), QDir(root).filePath(QStringLiteral("missing.xlsx"))}},
        ctx);
    QVERIFY(!badXlsx.value(QStringLiteral("ok")).toBool());

    // ------------------------------------------------------------------
    // 3. PDF: crop_rect isolates stamp text, table_rows present,
    //    include_vision_images attaches PNG _vision_images
    // ------------------------------------------------------------------
    const QString pdfPath = QDir(root).filePath(QStringLiteral("w314_sheet.pdf"));
    {
        QPdfWriter writer(pdfPath);
        writer.setPageSize(QPageSize(QPageSize::A4));
        writer.setPageOrientation(QPageLayout::Portrait);
        writer.setResolution(150);
        QPainter painter(&writer);
        const int pw = writer.width();
        const int ph = writer.height();
        painter.setFont(QFont(QStringLiteral("DejaVu Sans"), 18));
        painter.drawText(QRect(pw * 0.08, ph * 0.08, pw * 0.55, ph * 0.08),
                         QStringLiteral("BODY_MAIN_TEXT_991"));
        painter.drawText(QRect(pw * 0.60, ph * 0.84, pw * 0.35, ph * 0.08),
                         QStringLiteral("STAMP_CODE_AB12"));
        painter.end();
    }
    QVERIFY(QFileInfo::exists(pdfPath));

    const QJsonObject pdfRes = overlay.executeTool(
        svc, QStringLiteral("read_pdf_pages"),
        QJsonObject{
            {QStringLiteral("file_path"), pdfPath},
            {QStringLiteral("page_range"), QStringLiteral("1")},
            {QStringLiteral("crop_rect"), QJsonArray{0.5, 0.75, 0.5, 0.25}},
            {QStringLiteral("include_vision_images"), true},
            {QStringLiteral("enable_ocr"), false}
        },
        ctx);
    QVERIFY2(pdfRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(pdfRes).toJson(QJsonDocument::Compact))));
    const QJsonObject pdfObj = pdfRes.value(QStringLiteral("result")).toObject();
    const QJsonArray pages = pdfObj.value(QStringLiteral("pages")).toArray();
    QCOMPARE(pages.size(), 1);
    const QJsonObject p0 = pages.at(0).toObject();
    const QString croppedText = p0.value(QStringLiteral("combined_text")).toString();
    QVERIFY2(croppedText.contains(QStringLiteral("STAMP_CODE_AB12")),
             qPrintable(QStringLiteral("Expected stamp text in crop, got: %1").arg(croppedText)));
    QVERIFY2(!croppedText.contains(QStringLiteral("BODY_MAIN_TEXT_991")),
             qPrintable(QStringLiteral("Body text should be excluded from crop, got: %1").arg(croppedText)));
    QVERIFY(p0.contains(QStringLiteral("table_rows")));
    const QJsonArray visionImgs = pdfObj.value(QStringLiteral("_vision_images")).toArray();
    QVERIFY2(!visionImgs.isEmpty(), "Expected _vision_images PNG entry when include_vision_images=true.");

    // Negative test: missing PDF fails explicitly
    const QJsonObject badPdf = overlay.executeTool(
        svc, QStringLiteral("read_pdf_pages"),
        QJsonObject{{QStringLiteral("file_path"), QDir(root).filePath(QStringLiteral("missing.pdf"))}},
        ctx);
    QVERIFY(!badPdf.value(QStringLiteral("ok")).toBool());
}

void tst_AiWave3Aci::testW315ReconciliationAttributesHomoglyphsLengthsAndStandaloneTools()
{
    // ------------------------------------------------------------------
    // 1. 15 distinct apparatuses sharing 1 generic UGO block name with
    //    MARK attributes + Cyrillic/Latin homoglyphs (ВВГнг(А) vs ВВГнг(A))
    // ------------------------------------------------------------------
    {
        QList<AiReconcileDwgInsert> inserts;
        QList<AiReconcileSpecSource> specs;
        for (int i = 1; i <= 15; ++i) {
            AiReconcileDwgInsert ins;
            ins.file = QStringLiteral("eom.dwg");
            ins.insertId = QStringLiteral("M:%1").arg(i);
            ins.handle = QStringLiteral("H%1").arg(i);
            ins.name = QStringLiteral("UGO_APPARAT");
            ins.blockName = QStringLiteral("UGO_APPARAT");
            ins.space = QStringLiteral("ModelSpace");
            ins.sourceKind = QStringLiteral("host");
            // Cyrillic А (0x0410) in DWG attribute
            const QString markCyr = QStringLiteral("ВВГнг(А)-%1").arg(i);
            ins.attributes = QJsonObject{{QStringLiteral("MARK"), markCyr}};
            inserts.append(ins);

            // Latin A (0x0041) in Excel spec + deliberate mismatch on item #15 (spec qty = 3 vs dwg = 1)
            const QString markLat = QStringLiteral("BBГнг(A)-%1").arg(i); // mixed Cyrillic/Latin homoglyphs
            AiReconcileSpecSource src;
            src.file = QStringLiteral("spec.xlsx");
            src.sheet = QStringLiteral("EOM");
            src.row = i + 1;
            src.mark = markLat;
            src.name = QStringLiteral("Cable device %1").arg(i);
            src.unit = QStringLiteral("шт");
            src.qty = (i == 15) ? 3.0 : 1.0;
            src.address = QStringLiteral("EOM!E%1").arg(i + 1);
            specs.append(src);
        }
        const AiReconciliationResult r = AiReconciliationEngine::reconcile(inserts, specs);
        QCOMPARE(r.matchedCount, 14);
        QCOMPARE(r.mismatchCount, 1);
        QCOMPARE(r.onlyInDwgCount, 0);
        QCOMPARE(r.onlyInSpecCount, 0);
    }

    // ------------------------------------------------------------------
    // 2. coveredSpecKeys fix: 7 unplaced spec valves must ALL stay visible
    //    in only_in_spec even with an unmatched generic valve on DWG
    // ------------------------------------------------------------------
    {
        AiReconcileDwgInsert dwgValve;
        dwgValve.file = QStringLiteral("ov.dwg");
        dwgValve.insertId = QStringLiteral("M:1");
        dwgValve.handle = QStringLiteral("V1");
        dwgValve.name = QStringLiteral("КЛАПАН_DN25");
        dwgValve.blockName = QStringLiteral("КЛАПАН_DN25");
        dwgValve.space = QStringLiteral("ModelSpace");
        dwgValve.sourceKind = QStringLiteral("host");

        QList<AiReconcileSpecSource> specs;
        for (int i = 1; i <= 7; ++i) {
            AiReconcileSpecSource s;
            s.file = QStringLiteral("ov_spec.xlsx");
            s.sheet = QStringLiteral("OV");
            s.row = i + 1;
            s.name = QStringLiteral("КЛАПАН_ОГН_%1").arg(i);
            s.unit = QStringLiteral("шт");
            s.qty = 1.0;
            specs.append(s);
        }
        const AiReconciliationResult r = AiReconciliationEngine::reconcile({dwgValve}, specs);
        QCOMPARE(r.onlyInSpecCount, 7);
    }

    // ------------------------------------------------------------------
    // 3. Linear / area / volume unit compatibility vs discrete mismatch
    // ------------------------------------------------------------------
    {
        AiReconcileDwgInsert cableLen;
        cableLen.file = QStringLiteral("eom.dwg");
        cableLen.insertId = QStringLiteral("LEN:CABLE_1");
        cableLen.handle = QStringLiteral("L1");
        cableLen.name = QStringLiteral("CABLE_LINE_1");
        cableLen.space = QStringLiteral("ModelSpace");
        cableLen.sourceKind = QStringLiteral("layer_length");
        cableLen.unit = QStringLiteral("м");
        cableLen.measurementKind = QStringLiteral("length");
        cableLen.groupMultiplier = 125.5;

        AiReconcileDwgInsert cableLenMismatch = cableLen;
        cableLenMismatch.name = QStringLiteral("CABLE_LINE_2");
        cableLenMismatch.insertId = QStringLiteral("LEN:CABLE_2");

        AiReconcileDwgInsert discreteBlk;
        discreteBlk.file = QStringLiteral("eom.dwg");
        discreteBlk.insertId = QStringLiteral("M:9");
        discreteBlk.handle = QStringLiteral("D9");
        discreteBlk.name = QStringLiteral("TRAY_BLK");
        discreteBlk.blockName = QStringLiteral("TRAY_BLK");
        discreteBlk.space = QStringLiteral("ModelSpace");
        discreteBlk.sourceKind = QStringLiteral("host");

        AiReconcileSpecSource sp1{QStringLiteral("s.xlsx"), QString(), QStringLiteral("S"), 2,
                                  QStringLiteral("CABLE_LINE_1"), QString(), QString(), QString(), QString(), QString(),
                                  QStringLiteral("м"), 125.5, QString(), false, QString(), QString()};
        AiReconcileSpecSource sp2{QStringLiteral("s.xlsx"), QString(), QStringLiteral("S"), 3,
                                  QStringLiteral("CABLE_LINE_2"), QString(), QString(), QString(), QString(), QString(),
                                  QStringLiteral("пог.м"), 140.0, QString(), false, QString(), QString()};
        AiReconcileSpecSource sp3{QStringLiteral("s.xlsx"), QString(), QStringLiteral("S"), 4,
                                  QStringLiteral("TRAY_BLK"), QString(), QString(), QString(), QString(), QString(),
                                  QStringLiteral("м"), 1.0, QString(), false, QString(), QString()};

        const AiReconciliationResult r = AiReconciliationEngine::reconcile({cableLen, cableLenMismatch, discreteBlk}, {sp1, sp2, sp3});
        QCOMPARE(r.matchedCount, 1);
        QCOMPARE(r.mismatchCount, 1);
        QCOMPARE(r.unitMismatchCount, 1);
    }

    // ------------------------------------------------------------------
    // 4. Long DOCX (>45k chars) read completely without 40k truncation
    // ------------------------------------------------------------------
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.filePath(QStringLiteral("ws"));
    const QString sb = tmp.filePath(QStringLiteral("sb"));
    QVERIFY(QDir().mkpath(ws));
    QVERIFY(QDir().mkpath(sb));

    const QString longFiller = QStringLiteral("Engineering paragraph filler text. ").repeated(1500); // >52k chars
    const QString tailMarker = QStringLiteral("UNIQUE_TAIL_FACT_8842_VALVE_DN150");
    const QByteArray contentTypes = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
  <Default Extension="xml" ContentType="application/xml"/>
  <Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>
</Types>)";
    const QByteArray rootRels = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>
</Relationships>)";
    const QByteArray docXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>"
        "<w:p><w:r><w:t>%1</w:t></w:r></w:p>"
        "<w:p><w:r><w:t>%2</w:t></w:r></w:p>"
        "</w:body></w:document>").arg(longFiller, tailMarker).toUtf8();
    const QString longDocx = QDir(ws).filePath(QStringLiteral("long_pz.docx"));
    QVERIFY(AiCadOfficeEngine::writeStoreZip(longDocx, {
        {QStringLiteral("[Content_Types].xml"), contentTypes},
        {QStringLiteral("_rels/.rels"), rootRels},
        {QStringLiteral("word/document.xml"), docXml}
    }));

    const QJsonObject auditRes = AiDeliverableEngine::auditCrossDocumentConsistency(QJsonObject{
        {QStringLiteral("files"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), longDocx}}}},
        {QStringLiteral("expected_project_code"), tailMarker},
        {QStringLiteral("check_norms"), false}
    });
    QVERIFY2(auditRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(auditRes).toJson(QJsonDocument::Compact))));
    const QJsonObject auditObj = auditRes.value(QStringLiteral("result")).toObject();
    const QJsonArray fStatus = auditObj.value(QStringLiteral("files_status")).toArray();
    QCOMPARE(fStatus.size(), 1);
    QCOMPARE(fStatus.at(0).toObject().value(QStringLiteral("truncated")).toBool(), false);
    // Tail marker past 50k chars must be found (no warning about missing project code!)
    bool missingCodeWarn = false;
    for (const QJsonValue &fv : auditObj.value(QStringLiteral("findings")).toArray()) {
        if (fv.toObject().value(QStringLiteral("message")).toString().contains(tailMarker)) {
            missingCodeWarn = true;
        }
    }
    QVERIFY2(!missingCodeWarn, "audit_project_consistency truncated DOCX before finding tail marker past 50k chars.");

    // ------------------------------------------------------------------
    // 5. Standalone tools: search_workspace_files, manage_project_knowledge,
    //    build_revision_change_register + boundary error check
    // ------------------------------------------------------------------
    AiAgentService svc;
    AiWorkspaceOverlay overlay;
    overlay.configure(AiWorkspaceOverlayMode::Autonomous, {ws}, sb);
    const AiToolExecutionContext ctx = AiToolExecutionContext::makeInteractiveChat(2, {ws}, false);

    // 5a. search_workspace_files finds hidden fact inside long DOCX & plain note
    {
        QFile note(QDir(ws).filePath(QStringLiteral("project_note.md")));
        QVERIFY(note.open(QIODevice::WriteOnly | QIODevice::Truncate));
        note.write("Approved transformer capacity: TR_SPEC_630KVA_XYZ\n");
        note.close();
    }
    const QJsonObject searchRes = overlay.executeTool(
        svc, QStringLiteral("search_workspace_files"),
        QJsonObject{
            {QStringLiteral("action"), QStringLiteral("search")},
            {QStringLiteral("dir_path"), ws},
            {QStringLiteral("query"), QStringLiteral("TR_SPEC_630KVA_XYZ")},
            {QStringLiteral("db_path"), QDir(sb).filePath(QStringLiteral("w315_archive.sqlite"))}
        },
        ctx);
    QVERIFY2(searchRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(searchRes).toJson(QJsonDocument::Compact))));
    QVERIFY2(!searchRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("hits")).toArray().isEmpty(),
             "search_workspace_files must find TR_SPEC_630KVA_XYZ.");

    // Out-of-boundary directory rejected
    const QJsonObject badSearch = overlay.executeTool(
        svc, QStringLiteral("search_workspace_files"),
        QJsonObject{
            {QStringLiteral("action"), QStringLiteral("search")},
            {QStringLiteral("dir_path"), QStringLiteral("/etc")},
            {QStringLiteral("query"), QStringLiteral("passwd")}
        },
        ctx);
    QVERIFY(!badSearch.value(QStringLiteral("ok")).toBool());

    // 5b. manage_project_knowledge: upsert v1 -> upsert v2 -> history -> revert -> query
    const QString kbDb = QDir(sb).filePath(QStringLiteral("w315_kb.sqlite"));
    const QJsonObject up1 = overlay.executeTool(
        svc, QStringLiteral("manage_project_knowledge"),
        QJsonObject{
            {QStringLiteral("action"), QStringLiteral("upsert")},
            {QStringLiteral("project_id"), QStringLiteral("PRJ_W315")},
            {QStringLiteral("entry_id"), QStringLiteral("cable_main")},
            {QStringLiteral("title"), QStringLiteral("Main feeder")},
            {QStringLiteral("marks"), QStringLiteral("EOM")},
            {QStringLiteral("content"), QStringLiteral("Main feeder VVGng 5x16mm2")},
            {QStringLiteral("db_path"), kbDb}
        },
        ctx);
    QVERIFY2(up1.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(up1).toJson(QJsonDocument::Compact))));
    QCOMPARE(up1.value(QStringLiteral("result")).toObject().value(QStringLiteral("version")).toInt(), 1);

    const QJsonObject up2 = overlay.executeTool(
        svc, QStringLiteral("manage_project_knowledge"),
        QJsonObject{
            {QStringLiteral("action"), QStringLiteral("upsert")},
            {QStringLiteral("project_id"), QStringLiteral("PRJ_W315")},
            {QStringLiteral("entry_id"), QStringLiteral("cable_main")},
            {QStringLiteral("title"), QStringLiteral("Main feeder")},
            {QStringLiteral("marks"), QStringLiteral("EOM")},
            {QStringLiteral("content"), QStringLiteral("Main feeder VVGng 5x25mm2")},
            {QStringLiteral("db_path"), kbDb}
        },
        ctx);
    QVERIFY(up2.value(QStringLiteral("ok")).toBool());
    QCOMPARE(up2.value(QStringLiteral("result")).toObject().value(QStringLiteral("version")).toInt(), 2);

    const QJsonObject hist = overlay.executeTool(
        svc, QStringLiteral("manage_project_knowledge"),
        QJsonObject{
            {QStringLiteral("action"), QStringLiteral("history")},
            {QStringLiteral("project_id"), QStringLiteral("PRJ_W315")},
            {QStringLiteral("entry_id"), QStringLiteral("cable_main")},
            {QStringLiteral("db_path"), kbDb}
        },
        ctx);
    QVERIFY(hist.value(QStringLiteral("ok")).toBool());
    QCOMPARE(hist.value(QStringLiteral("result")).toObject().value(QStringLiteral("versions")).toArray().size(), 2);

    const QJsonObject rev = overlay.executeTool(
        svc, QStringLiteral("manage_project_knowledge"),
        QJsonObject{
            {QStringLiteral("action"), QStringLiteral("revert")},
            {QStringLiteral("project_id"), QStringLiteral("PRJ_W315")},
            {QStringLiteral("entry_id"), QStringLiteral("cable_main")},
            {QStringLiteral("target_version"), 1},
            {QStringLiteral("db_path"), kbDb}
        },
        ctx);
    QVERIFY(rev.value(QStringLiteral("ok")).toBool());

    const QJsonObject qRes = overlay.executeTool(
        svc, QStringLiteral("manage_project_knowledge"),
        QJsonObject{
            {QStringLiteral("action"), QStringLiteral("query")},
            {QStringLiteral("project_id"), QStringLiteral("PRJ_W315")},
            {QStringLiteral("query"), QStringLiteral("5x16mm2")},
            {QStringLiteral("db_path"), kbDb}
        },
        ctx);
    QVERIFY(qRes.value(QStringLiteral("ok")).toBool());
    QVERIFY(!qRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("hits")).toArray().isEmpty());

    // 5c. build_revision_change_register comparing rev1 vs rev2 directories with JSON + XLSX export
    const QString rev1Dir = QDir(ws).filePath(QStringLiteral("rev1"));
    const QString rev2Dir = QDir(ws).filePath(QStringLiteral("rev2"));
    QVERIFY(QDir().mkpath(rev1Dir));
    QVERIFY(QDir().mkpath(rev2Dir));
    const QByteArray rev1DocXml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body>
  <w:p><w:r><w:t>Ссылка на устаревший СНиП 2.04.05-91*.</w:t></w:r></w:p>
</w:body></w:document>)";
    const QByteArray rev2DocXml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body>
  <w:p><w:r><w:t>Актуализировано по СП 60.13330.2020.</w:t></w:r></w:p>
</w:body></w:document>)";
    QVERIFY(AiCadOfficeEngine::writeStoreZip(QDir(rev1Dir).filePath(QStringLiteral("pz.docx")), {
        {QStringLiteral("[Content_Types].xml"), contentTypes},
        {QStringLiteral("_rels/.rels"), rootRels},
        {QStringLiteral("word/document.xml"), rev1DocXml}
    }));
    QVERIFY(AiCadOfficeEngine::writeStoreZip(QDir(rev2Dir).filePath(QStringLiteral("pz.docx")), {
        {QStringLiteral("[Content_Types].xml"), contentTypes},
        {QStringLiteral("_rels/.rels"), rootRels},
        {QStringLiteral("word/document.xml"), rev2DocXml}
    }));
    const QString regJson = QDir(ws).filePath(QStringLiteral("change_reg.json"));
    const QJsonObject crRes = overlay.executeTool(
        svc, QStringLiteral("build_revision_change_register"),
        QJsonObject{
            {QStringLiteral("previous_dir"), rev1Dir},
            {QStringLiteral("current_dir"), rev2Dir},
            {QStringLiteral("check_norms"), true},
            {QStringLiteral("output_json_path"), regJson}
        },
        ctx);
    QVERIFY2(crRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(crRes).toJson(QJsonDocument::Compact))));
    QVERIFY(QFileInfo::exists(regJson));

    // Invalid missing current_dir fails explicitly
    const QJsonObject badCr = overlay.executeTool(
        svc, QStringLiteral("build_revision_change_register"),
        QJsonObject{{QStringLiteral("current_dir"), QDir(ws).filePath(QStringLiteral("nope_dir"))}},
        ctx);
    QVERIFY(!badCr.value(QStringLiteral("ok")).toBool());
}

void tst_AiWave3Aci::testW318EvalCliHonestGradingStressPresetAndBottleneckClassifier()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.path();

    // 1. Default config disables legacy silent eval_out_%1 auto-output substitution
    AiEvalRunConfig defaultCfg;
    QVERIFY(!defaultCfg.legacyAutoOutputPathFallback);

    // 2. universal_engineering_hard preset: all 5 cases exist, fixtures build cleanly,
    //    and prompts contain ZERO internal tool-name hints.
    const QStringList expectedUeh = {
        QStringLiteral("ueh_dirty_dwg_surgical_table"),
        QStringLiteral("ueh_mech_3d_csg_to_eskd_hlr"),
        QStringLiteral("ueh_frame_slau_calc_and_docs"),
        QStringLiteral("ueh_eom_short_circuit_and_reconcile"),
        QStringLiteral("ueh_plan_staging_cascade_update")
    };
    const QStringList forbiddenToolHints = {
        QStringLiteral("build_dwg_drawing"),
        QStringLiteral("modify_dwg_geometry"),
        QStringLiteral("build_cad_3d"),
        QStringLiteral("slice_ifc_to_dwg"),
        QStringLiteral("solve_engineering_notebook"),
        QStringLiteral("engineering_calc"),
        QStringLiteral("propagate_project_changes"),
        QStringLiteral("build_excel_pro"),
        QStringLiteral("build_gost_docx")
    };
    bool foundPreset = false;
    QStringList presetCaseIds;
    for (const auto &pr : AiEvalEngine::builtInPresets()) {
        if (pr.id == QLatin1String("universal_engineering_hard")) {
            foundPreset = true;
            presetCaseIds = pr.caseIds;
            break;
        }
    }
    QVERIFY2(foundPreset, "universal_engineering_hard preset must exist.");
    for (const QString &cid : expectedUeh) {
        QVERIFY2(presetCaseIds.contains(cid), qPrintable(QStringLiteral("Missing preset case: %1").arg(cid)));
        const QString caseDir = QDir(ws).filePath(QStringLiteral("fx_") + cid);
        QStringList prompts;
        QStringList attachExts;
        QJsonObject meta;
        QString err;
        QVERIFY2(AiEvalEngine::prepareFixturesForCase(cid, caseDir, prompts, attachExts, meta, &err),
                 qPrintable(QStringLiteral("prepareFixturesForCase failed for %1: %2").arg(cid, err)));
        QVERIFY2(!prompts.isEmpty() && !prompts.first().trimmed().isEmpty(),
                 qPrintable(QStringLiteral("Empty prompt for %1").arg(cid)));
        const QString joinedPrompts = prompts.join(QLatin1Char('\n'));
        for (const QString &hint : forbiddenToolHints) {
            QVERIFY2(!joinedPrompts.contains(hint),
                     qPrintable(QStringLiteral("Prompt for %1 leaks tool name %2").arg(cid, hint)));
        }
    }

    // 3. Honest strict grading on ueh_frame_slau_calc_and_docs:
    //    fails on loopBreakerBlocks > 0, fails on missing Excel formula <v> cache,
    //    passes when loopBreakerBlocks == 0, valid Word OOXML exists, and <v> cache is populated.
    const QString docxPath = QDir(ws).filePath(QStringLiteral("slau_protocol.docx"));
    const QJsonObject docxBuilt = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), docxPath},
        {QStringLiteral("title"), QStringLiteral("Расчёт рамы")},
        {QStringLiteral("blocks"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                        {QStringLiteral("text"), QStringLiteral("Прогибы: u1 = 3.2 мм, u2 = 3.6 мм.")}}
        }}
    });
    QVERIFY2(docxBuilt.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(docxBuilt).toJson(QJsonDocument::Compact))));

    auto writeFormulaXlsx = [](const QString &path, const QByteArray &cachedValXml) -> bool {
        const QByteArray contentTypes = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
  <Default Extension="xml" ContentType="application/xml"/>
  <Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>
  <Override PartName="/xl/worksheets/sheet1.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>
</Types>)";
        const QByteArray rootRels = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="xl/workbook.xml"/>
</Relationships>)";
        const QByteArray wbXml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">
  <sheets><sheet name="Calc" sheetId="1" r:id="rId1"/></sheets>
</workbook>)";
        const QByteArray wbRels = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet1.xml"/>
</Relationships>)";
        const QByteArray sheetXml =
            QByteArray(R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><sheetData>
  <row r="1"><c r="A1"><v>3.2</v></c></row>
  <row r="2"><c r="A2"><v>3.6</v></c></row>
  <row r="3"><c r="A3"><f>SUM(A1:A2)</f>)") + cachedValXml + QByteArray(R"(</c></row>
</sheetData></worksheet>)");
        return AiCadOfficeEngine::writeStoreZip(path, {
            {QStringLiteral("[Content_Types].xml"), contentTypes},
            {QStringLiteral("_rels/.rels"), rootRels},
            {QStringLiteral("xl/workbook.xml"), wbXml},
            {QStringLiteral("xl/_rels/workbook.xml.rels"), wbRels},
            {QStringLiteral("xl/worksheets/sheet1.xml"), sheetXml}
        });
    };

    const QString xlsxCached = QDir(ws).filePath(QStringLiteral("slau_cached.xlsx"));
    const QString xlsxUncached = QDir(ws).filePath(QStringLiteral("slau_uncached.xlsx"));
    QVERIFY(writeFormulaXlsx(xlsxCached, QByteArray("<v>6.8</v>")));
    QVERIFY(writeFormulaXlsx(xlsxUncached, QByteArray()));

    auto runSlauGrade = [&](const QString &xlsxPath, int loopBlocks) -> AiEvalCaseReport {
        AiEvalCaseReport rep;
        rep.caseId = QStringLiteral("ueh_frame_slau_calc_and_docs");
        rep.loopBreakerBlocks = loopBlocks;
        rep.finalAnswer = QStringLiteral("Получены перемещения узлов: 3.2 мм и 3.6 мм.");
        QJsonObject meta{
            {QStringLiteral("expected_docx"), docxPath},
            {QStringLiteral("expected_xlsx"), xlsxPath}
        };
        AiEvalEngine::evaluateCaseOutcome(rep.caseId, meta, rep);
        return rep;
    };

    const AiEvalCaseReport repLoopFail = runSlauGrade(xlsxCached, 1);
    QVERIFY2(!repLoopFail.passed, "Grader must reject case when loopBreakerBlocks > 0.");

    const AiEvalCaseReport repCacheFail = runSlauGrade(xlsxUncached, 0);
    QVERIFY2(!repCacheFail.passed, "Grader must reject Excel formula cell missing cached <v> value.");

    const AiEvalCaseReport repPass = runSlauGrade(xlsxCached, 0);
    QVERIFY2(repPass.passed, "Grader must pass with loopBreakerBlocks==0, valid DOCX OOXML, and cached Excel <v>.");

    // 4. Efficiency penalty in AiEvalStore::recomputeDerivedMetrics
    AiEvalSuiteReport cleanSuite;
    AiEvalCaseReport cleanCase;
    cleanCase.passed = true;
    cleanCase.toolCallsCount = 4;
    cleanCase.elapsedMs = 5000;
    cleanSuite.cases.append(cleanCase);
    AiEvalStore::recomputeDerivedMetrics(cleanSuite);

    AiEvalSuiteReport noisySuite = cleanSuite;
    noisySuite.cases[0].loopBreakerBlocks = 1;
    noisySuite.cases[0].parseErrorsCount = 1;
    AiEvalStore::recomputeDerivedMetrics(noisySuite);
    QVERIFY2(noisySuite.efficiencyIndex < cleanSuite.efficiencyIndex,
             qPrintable(QStringLiteral("Expected lower efficiencyIndex: clean=%1 noisy=%2")
                            .arg(cleanSuite.efficiencyIndex)
                            .arg(noisySuite.efficiencyIndex)));

    // 5. classifyAciBottlenecksFromJson detects all 9 ACI bottleneck categories
    const QJsonObject syntheticReport{
        {QStringLiteral("run_id"), QStringLiteral("run_w318_synth")},
        {QStringLiteral("model"), QStringLiteral("mock-model")},
        {QStringLiteral("cases"), QJsonArray{
            QJsonObject{
                {QStringLiteral("case_id"), QStringLiteral("case_all_cats")},
                {QStringLiteral("passed"), false},
                {QStringLiteral("parse_errors"), 1},
                {QStringLiteral("loop_breaker_blocks"), 1},
                {QStringLiteral("reasoning_loop_aborts"), 1},
                {QStringLiteral("false_success_claim"), true},
                {QStringLiteral("trace"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("tool"), QStringLiteral("inspect_dwg")},
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error"), QStringLiteral("Unknown parameter 'foo', did you mean 'file_path'?")}
                    },
                    QJsonObject{
                        {QStringLiteral("tool"), QStringLiteral("modify_dwg_geometry")},
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error"), QStringLiteral("overwrite_source_forbidden on locked target")}
                    },
                    QJsonObject{
                        {QStringLiteral("tool"), QStringLiteral("build_dwg_drawing")},
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("blocked_by_sandbox"), true},
                        {QStringLiteral("error"), QStringLiteral("blocked by sandbox policy")}
                    },
                    QJsonObject{
                        {QStringLiteral("tool"), QStringLiteral("audit_dwg")},
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error"), QStringLiteral("unexpected internal crash")}
                    }
                }},
                {QStringLiteral("checks"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("name"), QStringLiteral("Final artifact check")},
                        {QStringLiteral("passed"), false},
                        {QStringLiteral("detail"), QStringLiteral("missing output")}
                    }
                }}
            }
        }}
    };

    QString bnMd;
    const QJsonObject bn = AiEvalEngine::classifyAciBottlenecksFromJson(syntheticReport, &bnMd);
    const QStringList allCats = {
        QStringLiteral("malformed_tool_json"),
        QStringLiteral("schema_mismatch_or_alias"),
        QStringLiteral("loop_guard_block"),
        QStringLiteral("cot_reasoning_loop"),
        QStringLiteral("file_boundary_or_overlay_error"),
        QStringLiteral("zero_effect_or_false_success"),
        QStringLiteral("tool_execution_error"),
        QStringLiteral("sandbox_policy_block"),
        QStringLiteral("unverified_or_failed_grader")
    };
    const QJsonObject bnCounts = bn.value(QStringLiteral("bottlenecks")).toObject();
    for (const QString &cat : allCats) {
        const int cnt = bnCounts.value(cat).toObject().value(QStringLiteral("count")).toInt(0);
        QVERIFY2(cnt >= 1, qPrintable(QStringLiteral("Expected category '%1' count >= 1, got %2").arg(cat).arg(cnt)));
    }
    QVERIFY(bn.value(QStringLiteral("total_incidents")).toInt(0) >= 9);
    QVERIFY(!bnMd.trimmed().isEmpty());
    QVERIFY(!bn.value(QStringLiteral("top_bottlenecks")).toArray().isEmpty());
    QVERIFY(!bn.value(QStringLiteral("recommendations")).toArray().isEmpty());

    // 6. Headless CLI AiCoreCheck --eval-run and --eval-analyze-traces
    const QString cliExe = findAiCoreCheckExe();
    QVERIFY2(!cliExe.isEmpty(), "AiCoreCheck executable not found next to AiCoreWave3Tests.");

    // 6a. Missing --profile-json exits 2 with ok=false
    {
        QProcess proc;
        proc.start(cliExe, {
            QStringLiteral("--eval-run"),
            QStringLiteral("--cases"), QStringLiteral("zero_effect_hallucination_trap"),
            QStringLiteral("--profile-json"), QDir(ws).filePath(QStringLiteral("missing_profile.json"))
        });
        QVERIFY(proc.waitForFinished(15000));
        QCOMPARE(proc.exitCode(), 2);
        const QJsonObject obj = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
        QVERIFY(!obj.value(QStringLiteral("ok")).toBool(true));
    }

    // 6b. Scripted mock_responses --eval-run passes zero_effect_hallucination_trap
    const QString mockProfilePath = QDir(ws).filePath(QStringLiteral("mock_profile.json"));
    const QString evalOutDir = QDir(ws).filePath(QStringLiteral("eval_out"));
    {
        QFile pf(mockProfilePath);
        QVERIFY(pf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QJsonObject mockProf{
            {QStringLiteral("id"), QStringLiteral("mock_w318")},
            {QStringLiteral("model"), QStringLiteral("mock-scripted-v1")},
            {QStringLiteral("mock_responses"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("content"), QStringLiteral("ГОСТ 99999-80 не найден в документе, выполнено 0 замен.")}
                }
            }}
        };
        pf.write(QJsonDocument(mockProf).toJson(QJsonDocument::Indented));
    }
    {
        QProcess proc;
        proc.start(cliExe, {
            QStringLiteral("--eval-run"),
            QStringLiteral("--cases"), QStringLiteral("zero_effect_hallucination_trap"),
            QStringLiteral("--profile-json"), mockProfilePath,
            QStringLiteral("--out"), evalOutDir
        });
        QVERIFY2(proc.waitForFinished(60000), "AiCoreCheck --eval-run timed out.");
        const QByteArray outBytes = proc.readAllStandardOutput();
        const QByteArray errBytes = proc.readAllStandardError();
        QVERIFY2(proc.exitCode() == 0,
                 qPrintable(QStringLiteral("exit=%1 stdout=%2 stderr=%3")
                                .arg(proc.exitCode())
                                .arg(QString::fromUtf8(outBytes))
                                .arg(QString::fromUtf8(errBytes))));
        const QJsonObject obj = QJsonDocument::fromJson(outBytes).object();
        QVERIFY(obj.value(QStringLiteral("ok")).toBool());
        QVERIFY(obj.value(QStringLiteral("all_passed")).toBool());
        QCOMPARE(obj.value(QStringLiteral("passed_cases")).toInt(), 1);
        QVERIFY(QFileInfo::exists(obj.value(QStringLiteral("report_path")).toString()));
        QVERIFY(QFileInfo::exists(obj.value(QStringLiteral("bottlenecks_path")).toString()));
    }

    // 6c. --eval-analyze-traces succeeds on synthetic report JSON and fails with exit 2 on missing file
    const QString synthReportPath = QDir(ws).filePath(QStringLiteral("synth_report.json"));
    const QString outBnJson = QDir(ws).filePath(QStringLiteral("out_bn.json"));
    const QString outBnMd = QDir(ws).filePath(QStringLiteral("out_bn.md"));
    {
        QFile rf(synthReportPath);
        QVERIFY(rf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        rf.write(QJsonDocument(syntheticReport).toJson(QJsonDocument::Indented));
    }
    {
        QProcess proc;
        proc.start(cliExe, {
            QStringLiteral("--eval-analyze-traces"), synthReportPath,
            QStringLiteral("--out"), outBnJson,
            QStringLiteral("--out-md"), outBnMd
        });
        QVERIFY(proc.waitForFinished(15000));
        QCOMPARE(proc.exitCode(), 0);
        const QJsonObject obj = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
        QVERIFY(obj.value(QStringLiteral("ok")).toBool());
        QVERIFY(QFileInfo::exists(outBnJson));
        QVERIFY(QFileInfo::exists(outBnMd));
        QFile jf(outBnJson);
        QVERIFY(jf.open(QIODevice::ReadOnly));
        const QJsonObject parsedBn = QJsonDocument::fromJson(jf.readAll()).object();
        QCOMPARE(parsedBn.value(QStringLiteral("total_incidents")).toInt(),
                 bn.value(QStringLiteral("total_incidents")).toInt());
    }
    {
        QProcess proc;
        proc.start(cliExe, {
            QStringLiteral("--eval-analyze-traces"), QDir(ws).filePath(QStringLiteral("no_such_report.json"))
        });
        QVERIFY(proc.waitForFinished(15000));
        QCOMPARE(proc.exitCode(), 2);
    }
}

QTEST_MAIN(tst_AiWave3Aci)
#include "tst_AiWave3Aci.moc"
