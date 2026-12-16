#include "AiAgentService.h"
#include "AiCadOfficeEngine.h"
#include "AiExcelProEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "AiTestFixtures.h"
#include "AiToolAccessPolicy.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

class tst_AiTestFixtures : public QObject
{
    Q_OBJECT

private slots:
    void testDocxAndXlsxGeneratorsAndDeterminism();
    void testSha256AndCadFixtureCopy();
    void testJsonContractAndR16Fixtures();
    void testToolAccessDescriptorTableCompleteness();
    void testFileBoundaryPathExtractionAndCanonicalChecks();
};

void tst_AiTestFixtures::testDocxAndXlsxGeneratorsAndDeterminism()
{
    QTemporaryDir tmp1;
    QTemporaryDir tmp2;
    QVERIFY(tmp1.isValid() && tmp2.isValid());

    QString err;
    QString r04Old1, r04New1, r04Copy1;
    QString r04Old2, r04New2, r04Copy2;
    QVERIFY2(AiTestFixtures::buildR04DocxPair(tmp1.path(), r04Old1, r04New1, r04Copy1, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::buildR04DocxPair(tmp2.path(), r04Old2, r04New2, r04Copy2, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyDocxXmlContains(r04Old1, {QStringLiteral("Size 15")}, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyDocxXmlContains(r04New1, {QStringLiteral("Size 25")}, &err), qPrintable(err));
    QCOMPARE(AiTestFixtures::snapshotFile(r04Old1).sha256, AiTestFixtures::snapshotFile(r04Copy1).sha256);

    // Determinism of semantic text content across two independent temp dirs
    const QJsonObject read1 = AiCadOfficeEngine::readDocumentContent(QJsonObject{{QStringLiteral("file_path"), r04New1}});
    const QJsonObject read2 = AiCadOfficeEngine::readDocumentContent(QJsonObject{{QStringLiteral("file_path"), r04New2}});
    QVERIFY2(AiTestFixtures::validateToolEnvelope(read1, true, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::validateToolEnvelope(read2, true, &err), qPrintable(err));
    QCOMPARE(read1.value(QStringLiteral("result")).toObject().value(QStringLiteral("paragraphs")).toArray(),
             read2.value(QStringLiteral("result")).toObject().value(QStringLiteral("paragraphs")).toArray());

    QString r05Old, r05New;
    QVERIFY2(AiTestFixtures::buildR05DocxPair(tmp1.path(), r05Old, r05New, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyDocxXmlContains(r05Old, {QString(100, QLatin1Char('Q')), QStringLiteral("Size 15")}, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyDocxXmlContains(r05New, {QString(100, QLatin1Char('Q')), QStringLiteral("Size 25")}, &err), qPrintable(err));

    QString r06Old, r06New;
    QVERIFY2(AiTestFixtures::buildR06DocxPair(tmp1.path(), r06Old, r06New, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyDocxXmlContains(r06Old, {QStringLiteral("Item"), QStringLiteral("Size"), QStringLiteral("15")}, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyDocxXmlContains(r06New, {QStringLiteral("Item"), QStringLiteral("Size"), QStringLiteral("15")}, &err), qPrintable(err));

    QString r07Old1, r07New1, r07Copy1;
    QString r07Old2, r07New2, r07Copy2;
    QVERIFY2(AiTestFixtures::buildR07XlsxPair(tmp1.path(), r07Old1, r07New1, r07Copy1, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::buildR07XlsxPair(tmp2.path(), r07Old2, r07New2, r07Copy2, &err), qPrintable(err));
    QCOMPARE(AiTestFixtures::snapshotFile(r07Old1).sha256, AiTestFixtures::snapshotFile(r07Copy1).sha256);

    const QJsonObject xl1 = AiExcelProEngine::inspectExcelStructure(QJsonObject{{QStringLiteral("file_path"), r07New1}});
    const QJsonObject xl2 = AiExcelProEngine::inspectExcelStructure(QJsonObject{{QStringLiteral("file_path"), r07New2}});
    QVERIFY2(AiTestFixtures::validateToolEnvelope(xl1, true, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::validateToolEnvelope(xl2, true, &err), qPrintable(err));
    QCOMPARE(xl1.value(QStringLiteral("result")).toObject().value(QStringLiteral("sheets")).toArray(),
             xl2.value(QStringLiteral("result")).toObject().value(QStringLiteral("sheets")).toArray());

    QString r08OldNo, r08NewNo, r08OldCa, r08NewCa;
    QVERIFY2(AiTestFixtures::buildR08XlsxPairs(tmp1.path(), r08OldNo, r08NewNo, r08OldCa, r08NewCa, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyXlsxSheetXml(r08OldNo, {QStringLiteral("<f>A2*B2</f>")}, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyXlsxSheetXml(r08NewNo, {QStringLiteral("<f>A2+B2</f>")}, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyXlsxSheetXml(r08NewCa, {QStringLiteral("<f>A2+B2</f><v>20</v>")}, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::validateToolEnvelope(
        AiExcelProEngine::inspectExcelStructure(QJsonObject{{QStringLiteral("file_path"), r08OldNo}}), true, &err), qPrintable(err));

    QString r09Old, r09New;
    QVERIFY2(AiTestFixtures::buildR09XlsxPair(tmp1.path(), r09Old, r09New, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyXlsxSheetXml(r09Old, {QStringLiteral("r=\"C2\""), QStringLiteral("r=\"C5\"")}, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::verifyXlsxSheetXml(r09New, {QStringLiteral("r=\"E2\""), QStringLiteral("r=\"E5\"")}, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::validateToolEnvelope(
        AiExcelProEngine::inspectExcelStructure(QJsonObject{{QStringLiteral("file_path"), r09New}}), true, &err), qPrintable(err));
}

void tst_AiTestFixtures::testSha256AndCadFixtureCopy()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString fA = tmp.filePath(QStringLiteral("a.bin"));
    const QString fB = tmp.filePath(QStringLiteral("b.bin"));
    {
        QFile fa(fA), fb(fB);
        QVERIFY(fa.open(QIODevice::WriteOnly));
        QVERIFY(fb.open(QIODevice::WriteOnly));
        fa.write("AiCore-A02-1");
        fb.write("AiCore-A02-2");
    }
    const AiTestFileSnapshot sA = AiTestFixtures::snapshotFile(fA);
    const AiTestFileSnapshot sB = AiTestFixtures::snapshotFile(fB);
    QVERIFY(sA.exists && sB.exists);
    QCOMPARE(sA.size, sB.size);
    QVERIFY(sA.sha256 != sB.sha256);

    const bool required = AiTestFixtures::isDwgFixturesRequired();
    QString err;
    for (const QString &name : {QStringLiteral("m13_raw_plan.dwg"), QStringLiteral("showcase_2_eom_schematic.dwg")}) {
        const QString src = AiTestFixtures::findDwgFixture(name);
        if (required) {
            QVERIFY2(!src.isEmpty(), qPrintable(QStringLiteral(
                "Required DWG fixture '%1' not found. Run `AiDwgCore.exe --self-test --out-dir artifacts/verify/dwg` "
                "or set AICORE_VERIFY_DWG_DIR.").arg(name)));
        }
        if (!src.isEmpty()) {
            const QString dst = tmp.filePath(name);
            QVERIFY2(AiTestFixtures::copyDwgFixture(name, dst, &err), qPrintable(err));
            QCOMPARE(AiTestFixtures::snapshotFile(dst).sha256, AiTestFixtures::snapshotFile(src).sha256);
        } else {
            const QString dst = tmp.filePath(name);
            QVERIFY2(!AiTestFixtures::copyDwgFixture(name, dst, &err), "copyDwgFixture should return false when missing");
            QVERIFY2(err.contains(QStringLiteral("AiDwgCore.exe --self-test")), qPrintable(err));
        }
    }
}

void tst_AiTestFixtures::testJsonContractAndR16Fixtures()
{
    const QString fxRoot = AiTestFixtures::findTestFixturesDir();
    QVERIFY2(!fxRoot.isEmpty(), "tests/fixtures directory not found (set AICORE_TEST_FIXTURES_DIR).");
    const QString r16Dir = QDir(fxRoot).filePath(QStringLiteral("r16"));

    QString err;
    QJsonObject emptyBlocks, missingBlocks, unknownVer;
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(r16Dir).filePath(QStringLiteral("dwg_inspect_empty_blocks.json")), emptyBlocks, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(r16Dir).filePath(QStringLiteral("dwg_inspect_missing_blocks.json")), missingBlocks, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(r16Dir).filePath(QStringLiteral("dwg_inspect_unknown_version.json")), unknownVer, &err), qPrintable(err));

    QVERIFY2(AiTestFixtures::validateDwgInspectJsonContract(emptyBlocks, &err), qPrintable(err));

    QVERIFY2(!AiTestFixtures::validateDwgInspectJsonContract(missingBlocks, &err), "Missing blocks field must fail contract check.");
    QVERIFY(err.contains(QStringLiteral("blocks")));

    err.clear();
    QVERIFY2(!AiTestFixtures::validateDwgInspectJsonContract(unknownVer, &err), "Unknown schema_version must fail contract check.");
    QVERIFY(err.contains(QStringLiteral("999")));

    QJsonObject badType = emptyBlocks;
    badType.insert(QStringLiteral("blocks"), QStringLiteral("not-an-array"));
    QVERIFY(!AiTestFixtures::validateDwgInspectJsonContract(badType, &err));

    QVERIFY(AiTestFixtures::validateToolEnvelope(
        QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), emptyBlocks}}, true, &err));
    QVERIFY(!AiTestFixtures::validateToolEnvelope(
        QJsonObject{{QStringLiteral("ok"), false}}, false, &err));
}

void tst_AiTestFixtures::testToolAccessDescriptorTableCompleteness()
{
    const QJsonArray defs = AiAgentService::coreToolDefinitions();
    QVERIFY(defs.size() >= 52);

    QSet<QString> coreNames;
    for (const QJsonValue &v : defs) {
        const QJsonObject def = v.toObject();
        const QString name = def.value(QStringLiteral("name")).toString();
        QVERIFY(!name.isEmpty());
        coreNames.insert(name);
        QVERIFY2(AiToolAccessPolicy::hasCoreDescriptor(name),
                 qPrintable(QStringLiteral("Missing descriptor in AiToolAccessPolicy for core tool: %1").arg(name)));

        if (name == QLatin1String("manage_schedule")) {
            QCOMPARE(def.value(QStringLiteral("readOnly")).toBool(true), false);
        }
    }

    // Legacy / hidden tools must stay out of core schema exposure yet remain explicitly classified
    for (const QString &hidden : {QStringLiteral("create_dwg_drawing"),
                                  QStringLiteral("extract_dwg_spec_data"),
                                  QStringLiteral("build_gost_xlsx")}) {
        QVERIFY(!coreNames.contains(hidden));
        QVERIFY(AiToolAccessPolicy::hasCoreDescriptor(hidden));
        const AiToolDescriptor hd = AiToolAccessPolicy::descriptorForTool(hidden, defs);
        QVERIFY(hd.hiddenLegacy);
    }

    // Argument-aware side-effect evaluation (including string coercion)
    {
        const QJsonObject norm = AiAgentService::normalizeToolArguments(
            QStringLiteral("manage_schedule"),
            QJsonObject{{QStringLiteral("action"), QStringLiteral("ls")}});
        QCOMPARE(AiToolAccessPolicy::evaluateEffects(QStringLiteral("manage_schedule"), norm, defs),
                 AiToolEffects(AiToolEffect::ScheduleRead));
    }
    for (const QString &mutAct : {QStringLiteral("create"), QStringLiteral("add"), QStringLiteral("update"),
                                  QStringLiteral("pause"), QStringLiteral("resume"), QStringLiteral("delete"),
                                  QStringLiteral("rm"), QStringLiteral("run_now"), QStringLiteral("run")}) {
        const QJsonObject norm = AiAgentService::normalizeToolArguments(
            QStringLiteral("manage_schedule"),
            QJsonObject{{QStringLiteral("action"), mutAct}});
        QVERIFY(AiToolAccessPolicy::evaluateEffects(QStringLiteral("manage_schedule"), norm, defs)
                    .testFlag(AiToolEffect::ScheduleMutate));
    }

    // Analytical tools become ExportFile / Network / ExternalProcess when parameters request them
    {
        const QJsonObject normAudit = AiAgentService::normalizeToolArguments(
            QStringLiteral("audit_project_consistency"),
            QJsonObject{{QStringLiteral("generate_report_docx"), QStringLiteral("true")}});
        QVERIFY(AiToolAccessPolicy::evaluateEffects(QStringLiteral("audit_project_consistency"), normAudit, defs)
                    .testFlag(AiToolEffect::ExportFile));
    }
    {
        const QJsonObject normNorm = AiAgentService::normalizeToolArguments(
            QStringLiteral("audit_normative_references"),
            QJsonObject{{QStringLiteral("verify_online"), QStringLiteral("true")}});
        QVERIFY(AiToolAccessPolicy::evaluateEffects(QStringLiteral("audit_normative_references"), normNorm, defs)
                    .testFlag(AiToolEffect::Network));
    }
    {
        const QJsonObject normRender = AiAgentService::normalizeToolArguments(
            QStringLiteral("render_dwg_preview"),
            QJsonObject{{QStringLiteral("use_autocad_plot"), true}});
        QVERIFY(AiToolAccessPolicy::evaluateEffects(QStringLiteral("render_dwg_preview"), normRender, defs)
                    .testFlag(AiToolEffect::ExternalProcess));
    }
    {
        const QJsonObject normIfc = AiAgentService::normalizeToolArguments(
            QStringLiteral("audit_ifc_model"),
            QJsonObject{{QStringLiteral("export_report_xlsx"), QStringLiteral("C:/tmp/ifc.xlsx")}});
        QVERIFY(AiToolAccessPolicy::evaluateEffects(QStringLiteral("audit_ifc_model"), normIfc, defs)
                    .testFlag(AiToolEffect::ExportFile));
    }
}

void tst_AiTestFixtures::testFileBoundaryPathExtractionAndCanonicalChecks()
{
    QVERIFY(AiFileBoundaryPolicy::isNetworkOrUncPath(QStringLiteral("\\\\server\\share\\plan.dwg")));
    QVERIFY(AiFileBoundaryPolicy::isNetworkOrUncPath(QStringLiteral("//server/share/plan.dwg")));
    QVERIFY(AiFileBoundaryPolicy::isNetworkOrUncPath(QStringLiteral("\\\\?\\UNC\\server\\share\\plan.dwg")));
    QVERIFY(AiFileBoundaryPolicy::isNetworkOrUncPath(QStringLiteral("\\\\.\\pipe\\aicore-pipe")));
    QVERIFY(AiFileBoundaryPolicy::isNetworkOrUncPath(QStringLiteral("file://remote-host/share/spec.xlsx")));
    QVERIFY(!AiFileBoundaryPolicy::isNetworkOrUncPath(QStringLiteral("C:\\Work\\project\\plan.dwg")));
    QVERIFY(!AiFileBoundaryPolicy::isNetworkOrUncPath(QStringLiteral("\\\\?\\C:\\Work\\project\\plan.dwg")));
    QVERIFY(!AiFileBoundaryPolicy::isNetworkOrUncPath(QStringLiteral("sub/relative.dwg")));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString workRoot = tmp.filePath(QStringLiteral("work"));
    const QString siblingEvil = tmp.filePath(QStringLiteral("work_evil"));
    QVERIFY(QDir().mkpath(workRoot));
    QVERIFY(QDir().mkpath(siblingEvil));

    const QStringList roots{workRoot};
    QVERIFY(AiFileBoundaryPolicy::isCanonicalPathInsideRoots(workRoot + QStringLiteral("/a.dwg"), roots));
    QVERIFY(!AiFileBoundaryPolicy::isCanonicalPathInsideRoots(siblingEvil + QStringLiteral("/a.dwg"), roots));
    QVERIFY(!AiFileBoundaryPolicy::isCanonicalPathInsideRoots(
        AiFileBoundaryPolicy::resolveCanonicalPath(workRoot + QStringLiteral("/../work_evil/a.dwg"), false),
        roots));

    const QJsonObject nestedArgs{
        {QStringLiteral("file_path"), QStringLiteral("C:/in/host.dwg")},
        {QStringLiteral("library_paths"), QJsonArray{QStringLiteral("C:/lib/a.dwg"), QStringLiteral("C:/lib/b.dwg")}},
        {QStringLiteral("xrefs"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), QStringLiteral("C:/xref/x1.dwg")}}}},
        {QStringLiteral("sources"), QJsonArray{QJsonObject{{QStringLiteral("path"), QStringLiteral("C:/src/s1.docx")}}}},
        {QStringLiteral("files"), QJsonArray{QStringLiteral("C:/pkg/one.xlsx"), QJsonObject{{QStringLiteral("file_path"), QStringLiteral("C:/pkg/two.dwg")}}}},
        {QStringLiteral("operations"), QJsonArray{QJsonObject{{QStringLiteral("action"), QStringLiteral("attach_xref")}, {QStringLiteral("file_path"), QStringLiteral("C:/ops/op1.dwg")}}}},
        {QStringLiteral("pages"), QJsonArray{QJsonObject{{QStringLiteral("images"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), QStringLiteral("C:/img/pic1.png")}}}}}}},
        {QStringLiteral("blocks"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("image")}, {QStringLiteral("file_path"), QStringLiteral("C:/img/pic2.png")}}}},
        {QStringLiteral("spec_json"), QStringLiteral("{\"template_path\":\"C:/tpl/base.dwg\",\"output_pdf\":\"C:/out/spec.pdf\"}")},
        {QStringLiteral("output_path"), QStringLiteral("C:/out/result.dwg")}
    };
    QList<AiFileBoundaryPathEntry> reads, writes;
    AiFileBoundaryPolicy::extractToolPaths(QStringLiteral("build_dwg_drawing"), nestedArgs, reads, writes);

    auto hasPath = [](const QList<AiFileBoundaryPathEntry> &entries, const QString &p) {
        for (const auto &e : entries) {
            if (e.rawPath == p) return true;
        }
        return false;
    };
    QVERIFY(hasPath(reads, QStringLiteral("C:/in/host.dwg")));
    QVERIFY(hasPath(reads, QStringLiteral("C:/lib/b.dwg")));
    QVERIFY(hasPath(reads, QStringLiteral("C:/xref/x1.dwg")));
    QVERIFY(hasPath(reads, QStringLiteral("C:/src/s1.docx")));
    QVERIFY(hasPath(reads, QStringLiteral("C:/pkg/one.xlsx")));
    QVERIFY(hasPath(reads, QStringLiteral("C:/pkg/two.dwg")));
    QVERIFY(hasPath(reads, QStringLiteral("C:/ops/op1.dwg")));
    QVERIFY(hasPath(reads, QStringLiteral("C:/img/pic1.png")));
    QVERIFY(hasPath(reads, QStringLiteral("C:/img/pic2.png")));
    QVERIFY(hasPath(reads, QStringLiteral("C:/tpl/base.dwg")));
    QVERIFY(hasPath(writes, QStringLiteral("C:/out/result.dwg")));
    QVERIFY(hasPath(writes, QStringLiteral("C:/out/spec.pdf")));
}

QTEST_MAIN(tst_AiTestFixtures)
#include "tst_AiTestFixtures.moc"
