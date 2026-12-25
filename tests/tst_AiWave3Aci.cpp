#include "AiAgentService.h"
#include "AiCliSubscriptionBackend.h"
#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "AiHostBridge.h"
#include "AiTestFixtures.h"
#include "artifacts/AiDraftTransaction.h"
#include "artifacts/AiWorkspaceOverlay.h"
#include "runtime/AiRunContext.h"
#include "runtime/AiToolCatalog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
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
                {QStringLiteral("rows"), QJsonArray{QJsonArray{QStringLiteral("Bolt"), 10}}}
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

QTEST_MAIN(tst_AiWave3Aci)
#include "tst_AiWave3Aci.moc"
