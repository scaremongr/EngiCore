#include "AiAgentService.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "AiLlmClient.h"
#include "AiOoxmlArchive.h"
#include "AiPrivacyShield.h"
#include "AiTestFixtures.h"
#include "AiToolAccessPolicy.h"
#include "AiToolCancellation.h"
#include "contracts/AiContractValidator.h"
#include "contracts/AiCoreContracts.h"
#include "documents/AiOoxmlPackage.h"
#include "runtime/AiModelTransport.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>
#include <atomic>

class tst_AiTestFixtures : public QObject
{
    Q_OBJECT

private slots:
    void testDocxAndXlsxGeneratorsAndDeterminism();
    void testSha256AndCadFixtureCopy();
    void testJsonContractAndR16Fixtures();
    void testToolAccessDescriptorTableCompleteness();
    void testFileBoundaryPathExtractionAndCanonicalChecks();
    void testOoxmlArchiveLimitsSecurityAndCancellation();
    void testLocalPilotProfileAndOutboundBoundary();
    void testVerifySummaryJsonContract();
    void testB01DwgInsertContractSchema();
    void testOff01OoxmlPackageGraphAndCorpusMatrix();
    void testF02ContractAdapterRoundtripAndR15R16();
    void testF05ContractCompatibilitySchemasAndLegacyFixtures();
    void testAg01RecordedTransportAndReplayScenarios();
    void testApp05OfficeChatToolsRedlineExcelPdfAndVolume();
    void testApp06DynamicSnapsF02RevisionXclipAndEllipticIntervals();
    void testW1DeliveryFileBoundaryInputDirAndStylePaths();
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

void tst_AiTestFixtures::testOoxmlArchiveLimitsSecurityAndCancellation()
{
    auto appendLe16 = [](QByteArray &buf, quint16 v) {
        buf.append(static_cast<char>(v & 0xFF));
        buf.append(static_cast<char>((v >> 8) & 0xFF));
    };
    auto appendLe32 = [](QByteArray &buf, quint32 v) {
        buf.append(static_cast<char>(v & 0xFF));
        buf.append(static_cast<char>((v >> 8) & 0xFF));
        buf.append(static_cast<char>((v >> 16) & 0xFF));
        buf.append(static_cast<char>((v >> 24) & 0xFF));
    };
    auto crc32Of = [](const QByteArray &data) -> quint32 {
        quint32 crc = 0xFFFFFFFFu;
        for (const char ch : data) {
            crc ^= static_cast<unsigned char>(ch);
            for (int i = 0; i < 8; ++i) {
                crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
            }
        }
        return crc ^ 0xFFFFFFFFu;
    };
    struct RawZipItem {
        QByteArray name;
        QByteArray payload; // raw bytes placed after LFH (already deflated if method==8)
        quint32 uncompSize = 0;
        quint32 crc = 0;
        quint16 method = 0;
        quint16 gpbf = 0x0800;
        quint16 versionMadeBy = 20;
        quint32 externalAttr = 0;
    };
    auto writeRawZip = [&](const QString &path, const QList<RawZipItem> &items) {
        QByteArray out;
        QByteArray cd;
        quint16 count = 0;
        for (const RawZipItem &it : items) {
            const quint32 off = static_cast<quint32>(out.size());
            appendLe32(out, 0x04034B50u);
            appendLe16(out, 20);
            appendLe16(out, it.gpbf);
            appendLe16(out, it.method);
            appendLe16(out, 0);
            appendLe16(out, 0);
            appendLe32(out, it.crc);
            appendLe32(out, static_cast<quint32>(it.payload.size()));
            appendLe32(out, it.uncompSize);
            appendLe16(out, static_cast<quint16>(it.name.size()));
            appendLe16(out, 0);
            out.append(it.name);
            out.append(it.payload);

            appendLe32(cd, 0x02014B50u);
            appendLe16(cd, it.versionMadeBy);
            appendLe16(cd, 20);
            appendLe16(cd, it.gpbf);
            appendLe16(cd, it.method);
            appendLe16(cd, 0);
            appendLe16(cd, 0);
            appendLe32(cd, it.crc);
            appendLe32(cd, static_cast<quint32>(it.payload.size()));
            appendLe32(cd, it.uncompSize);
            appendLe16(cd, static_cast<quint16>(it.name.size()));
            appendLe16(cd, 0);
            appendLe16(cd, 0);
            appendLe16(cd, 0);
            appendLe16(cd, 0);
            appendLe32(cd, it.externalAttr);
            appendLe32(cd, off);
            cd.append(it.name);
            ++count;
        }
        const quint32 cdOff = static_cast<quint32>(out.size());
        out.append(cd);
        appendLe32(out, 0x06054B50u);
        appendLe16(out, 0);
        appendLe16(out, 0);
        appendLe16(out, count);
        appendLe16(out, count);
        appendLe32(out, static_cast<quint32>(cd.size()));
        appendLe32(out, cdOff);
        appendLe16(out, 0);
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(f.write(out), out.size());
    };

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    // 1. Normal DOCX & XLSX + Unicode + shell metacharacters in filename
    QString r04Old, r04New, r04Copy;
    QVERIFY2(AiTestFixtures::buildR04DocxPair(tmp.path(), r04Old, r04New, r04Copy, &err), qPrintable(err));
    const QString weirdDocx = tmp.filePath(QStringLiteral("Отчёт '№1' & (копия) $test; calc.docx"));
    QVERIFY(QFile::copy(r04New, weirdDocx));

    AiOoxmlArchive archive;
    AiOoxmlErrorCode code = AiOoxmlErrorCode::None;
    QVERIFY2(archive.open(weirdDocx, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code), qPrintable(err));
    QCOMPARE(code, AiOoxmlErrorCode::None);
    QVERIFY(archive.hasPart(QStringLiteral("word/document.xml")));
    QByteArray xmlBytes;
    QVERIFY2(archive.readPart(QStringLiteral("word/document.xml"), xmlBytes, &err, &code), qPrintable(err));
    QVERIFY(xmlBytes.contains("Size 25"));

    const QString weirdUnpack = tmp.filePath(QStringLiteral("unpack_'&$_папка"));
    QVERIFY2(AiOoxmlArchive::extractZipToDir(weirdDocx, weirdUnpack, &err, AiOoxmlArchive::effectiveDefaultLimits(), &code), qPrintable(err));
    QVERIFY(QFileInfo::exists(weirdUnpack + QStringLiteral("/word/document.xml")));

    // 2. Corrupt ZIP / truncated / bad CRC / bad DEFLATE / OLE2 non-ZIP
    {
        const QString olePath = tmp.filePath(QStringLiteral("legacy.doc"));
        QFile f(olePath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        const unsigned char ole[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
        f.write(reinterpret_cast<const char *>(ole), 8);
        f.write(QByteArray(32, '\0'));
        f.close();
        QVERIFY(!archive.open(olePath, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::NotZipArchive);
        QVERIFY(err.contains(QStringLiteral("OLE2")));
    }
    {
        const QString truncZip = tmp.filePath(QStringLiteral("truncated.docx"));
        QFile f(truncZip);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArrayLiteral("PK\x03\x04\x14\x00\x00\x00\x00\x00broken_data_truncated"));
        f.close();
        QVERIFY(!archive.open(truncZip, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::CorruptArchive);
    }
    {
        const QString badCrcZip = tmp.filePath(QStringLiteral("bad_crc.zip"));
        const QByteArray body("hello-crc-check");
        writeRawZip(badCrcZip, {{QByteArray("word/document.xml"), body, static_cast<quint32>(body.size()),
                                 crc32Of(body) ^ 0x12345678u, 0, 0x0800, 20, 0}});
        QVERIFY(archive.open(badCrcZip, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code));
        QByteArray dummy;
        QVERIFY(!archive.readPart(QStringLiteral("word/document.xml"), dummy, &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::CorruptArchive);
    }
    {
        const QString badDeflateZip = tmp.filePath(QStringLiteral("bad_deflate.zip"));
        const QByteArray bogusDeflate("\xFF\xFF\xFF\xFF\xFF", 5);
        writeRawZip(badDeflateZip, {{QByteArray("word/document.xml"), bogusDeflate, 10, crc32Of(QByteArray(10, 'A')),
                                     8, 0x0800, 20, 0}});
        QVERIFY(archive.open(badDeflateZip, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code));
        QByteArray dummy;
        QVERIFY(!archive.readPart(QStringLiteral("word/document.xml"), dummy, &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::CorruptArchive);
    }

    // 3. Zip-Slip and POSIX symlink entries
    for (const QString &badEntry : {QStringLiteral("../escape.txt"), QStringLiteral("word/../../escape.txt"),
                                    QStringLiteral("/abs.txt"), QStringLiteral("C:/abs.txt")}) {
        const QString slipZip = tmp.filePath(QStringLiteral("slip.zip"));
        const QByteArray b("evil");
        writeRawZip(slipZip, {{badEntry.toUtf8(), b, static_cast<quint32>(b.size()), crc32Of(b), 0, 0x0800, 20, 0}});
        QVERIFY2(!archive.open(slipZip, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code), qPrintable(badEntry));
        QCOMPARE(code, AiOoxmlErrorCode::PathTraversal);
    }
    QVERIFY(!QFileInfo::exists(tmp.filePath(QStringLiteral("escape.txt"))));
    {
        const QString symZip = tmp.filePath(QStringLiteral("symlink.zip"));
        const QByteArray b("/etc/passwd");
        writeRawZip(symZip, {{QByteArray("word/link.txt"), b, static_cast<quint32>(b.size()), crc32Of(b),
                              0, 0x0800, static_cast<quint16>((3u << 8) | 20u), (0xA1FFu << 16)}});
        QVERIFY(!archive.open(symZip, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::SymlinkEntry);
    }

    // 4. Encrypted entry and unsupported compression method
    {
        const QString encZip = tmp.filePath(QStringLiteral("enc.zip"));
        const QByteArray b("secret");
        writeRawZip(encZip, {{QByteArray("word/document.xml"), b, static_cast<quint32>(b.size()), crc32Of(b), 0, 0x0801, 20, 0}});
        QVERIFY(archive.open(encZip, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code));
        QByteArray dummy;
        QVERIFY(!archive.readPart(QStringLiteral("word/document.xml"), dummy, &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::EncryptedEntry);
    }
    {
        const QString unsupportedZip = tmp.filePath(QStringLiteral("bzip2.zip"));
        const QByteArray b("data");
        writeRawZip(unsupportedZip, {{QByteArray("word/document.xml"), b, static_cast<quint32>(b.size()), crc32Of(b), 12, 0x0800, 20, 0}});
        QVERIFY(archive.open(unsupportedZip, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code));
        QByteArray dummy;
        QVERIFY(!archive.readPart(QStringLiteral("word/document.xml"), dummy, &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::UnsupportedCompression);
        QVERIFY(err.contains(QStringLiteral("12")));
    }

    // 5. Limits: part count, entry size, total size + rollback, compression ratio, timeout
    {
        AiOoxmlLimits tightParts;
        tightParts.maxParts = 2;
        QVERIFY(!archive.open(r04New, tightParts, &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::PartCountLimitExceeded);
    }
    {
        AiOoxmlLimits tightEntry;
        tightEntry.maxEntryBytes = 32;
        const QString rollbackDir = tmp.filePath(QStringLiteral("rollback_dir"));
        QVERIFY(!AiOoxmlArchive::extractZipToDir(r04New, rollbackDir, &err, tightEntry, &code));
        QCOMPARE(code, AiOoxmlErrorCode::SizeLimitExceeded);
        QVERIFY2(!QFileInfo::exists(rollbackDir + QStringLiteral("/[Content_Types].xml")),
                 "Failed extraction must roll back partial extracted files");
    }
    {
        const QString multiZip = tmp.filePath(QStringLiteral("multi.zip"));
        const QByteArray p1(60, 'A');
        const QByteArray p2(60, 'B');
        writeRawZip(multiZip, {
            {QByteArray("part1.txt"), p1, static_cast<quint32>(p1.size()), crc32Of(p1), 0, 0x0800, 20, 0},
            {QByteArray("part2.txt"), p2, static_cast<quint32>(p2.size()), crc32Of(p2), 0, 0x0800, 20, 0}
        });
        AiOoxmlLimits tightTotal;
        tightTotal.maxTotalBytes = 100;
        const QString rollbackMulti = tmp.filePath(QStringLiteral("rollback_multi"));
        QVERIFY(!AiOoxmlArchive::extractZipToDir(multiZip, rollbackMulti, &err, tightTotal, &code));
        QCOMPARE(code, AiOoxmlErrorCode::SizeLimitExceeded);
        QVERIFY(!QFileInfo::exists(rollbackMulti + QStringLiteral("/part1.txt")));
    }
    {
        // High-ratio DEFLATE bomb test
        const QString ratioZip = tmp.filePath(QStringLiteral("ratio.zip"));
        const QByteArray plain(4096, 'Z');
        const QByteArray z = qCompress(plain, 9);
        const QByteArray rawDeflate = z.mid(6, z.size() - 10);
        writeRawZip(ratioZip, {{QByteArray("bomb.xml"), rawDeflate, static_cast<quint32>(plain.size()), crc32Of(plain), 8, 0x0800, 20, 0}});
        AiOoxmlLimits tightRatio;
        tightRatio.maxCompressionRatio = 5;
        tightRatio.ratioCheckMinBytes = 256;
        QVERIFY(archive.open(ratioZip, tightRatio, &err, &code));
        QByteArray dummy;
        QVERIFY(!archive.readPart(QStringLiteral("bomb.xml"), dummy, &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::CompressionRatioExceeded);
    }
    {
        AiOoxmlLimits zeroTimeout;
        zeroTimeout.maxDurationMs = 0;
        QVERIFY(archive.open(r04New, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code));
        // Reopen under 0ms timeout limit and sleep slightly before read
        QVERIFY(archive.open(r04New, zeroTimeout, &err, &code) || code == AiOoxmlErrorCode::TimeoutExceeded);
        if (archive.isOpen()) {
            QThread::msleep(5);
            QByteArray dummy;
            QVERIFY(!archive.readPart(QStringLiteral("word/document.xml"), dummy, &err, &code));
            QCOMPARE(code, AiOoxmlErrorCode::TimeoutExceeded);
        }
    }

    // 6. Cancellation via AiToolCancelScope
    {
        std::atomic_bool cancel{true};
        AiToolCancelScope scope(&cancel);
        QVERIFY(!archive.open(r04New, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code));
        QCOMPARE(code, AiOoxmlErrorCode::Cancelled);
    }

    // 7. AiOoxmlWorkDir RAII auto-cleanup
    QString createdWorkPath;
    {
        AiOoxmlWorkDir wd(QStringLiteral("a07_unit"), tmp.path());
        QVERIFY(wd.isValid());
        createdWorkPath = wd.path();
        QVERIFY(QFileInfo::exists(createdWorkPath));
    }
    QVERIFY2(!QFileInfo::exists(createdWorkPath), "AiOoxmlWorkDir must clean up temp directory on scope exit");
}

void tst_AiTestFixtures::testLocalPilotProfileAndOutboundBoundary()
{
    // Save & restore global privacy config cleanly
    const AiPrivacyConfig origCfg = AiPrivacyShield::config();
    auto restoreCfg = qScopeGuard([&]() { AiPrivacyShield::setConfig(origCfg); });

    // Intentionally permissive external configuration
    AiPrivacyConfig permissiveCfg;
    permissiveCfg.allowedPolicy = AiAllowedCloudPolicy::All;
    permissiveCfg.blockVisionScope = AiPrivacyScope::Off;
    permissiveCfg.dlpProtectWebTools = false;
    AiPrivacyShield::setConfig(permissiveCfg);

    // Test Vision detection and send-boundary enforcement under Standard profile first
    const QJsonArray openAiImgMsgs{
        QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), QStringLiteral("Inspect")}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("image_url")},
                            {QStringLiteral("image_url"), QJsonObject{{QStringLiteral("url"), QStringLiteral("data:image/png;base64,AAAA")}}}}
            }}
        }
    };
    const QJsonArray anthropicImgMsgs{
        QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("image")},
                            {QStringLiteral("source"), QJsonObject{{QStringLiteral("type"), QStringLiteral("base64")}, {QStringLiteral("data"), QStringLiteral("AAAA")}}}}
            }}
        }
    };
    QVERIFY(AiPrivacyShield::messagesContainVisionImages(openAiImgMsgs));
    QVERIFY(AiPrivacyShield::messagesContainVisionImages(anthropicImgMsgs));

    AiProviderProfile extProfile;
    extProfile.id = QStringLiteral("ext_openrouter");
    extProfile.displayName = QStringLiteral("OpenRouter");
    extProfile.provider = AiProviderType::OpenRouter;
    extProfile.baseUrl = QStringLiteral("https://openrouter.ai/api/v1");
    extProfile.apiKey = QStringLiteral("sk-test-fake");
    extProfile.model = QStringLiteral("deepseek/deepseek-chat");

    {
        AiPrivacyConfig visCfg = permissiveCfg;
        visCfg.blockVisionScope = AiPrivacyScope::AllExternal;
        const AiOutboundSendValidation vImg = AiPrivacyShield::validateOutboundLlmSend(
            extProfile, openAiImgMsgs, QStringLiteral("chat"), {}, visCfg, false);
        QVERIFY(!vImg.allowed);
        QVERIFY(vImg.containsImages);
    }

    // Switch to Forced Local Pilot profile
    {
        AiScopedRuntimeProfile pilotScope(AiRuntimeProfile::LocalPilot);
        QVERIFY(AiPrivacyShield::isLocalPilotProfile());

        const AiPrivacyConfig forcedCfg = AiPrivacyShield::config();
        QCOMPARE(forcedCfg.allowedPolicy, AiAllowedCloudPolicy::LocalOnly);
        QCOMPARE(forcedCfg.blockVisionScope, AiPrivacyScope::AllExternal);
        QVERIFY(forcedCfg.dlpProtectWebTools);
        QVERIFY(forcedCfg.policyLockedByAdmin);
        QVERIFY(forcedCfg.gpoLocks.allowedPolicy);
        QVERIFY(forcedCfg.gpoLocks.webToolsBlocked);
        QVERIFY(forcedCfg.gpoLocks.blockVisionScope);

        AiProviderProfile ruProfile;
        ruProfile.id = QStringLiteral("ru_gigachat");
        ruProfile.displayName = QStringLiteral("GigaChat");
        ruProfile.provider = AiProviderType::GigaChat;
        ruProfile.baseUrl = QStringLiteral("https://gigachat.devices.sberbank.ru/api/v1");

        AiProviderProfile localOllama;
        localOllama.id = QStringLiteral("local_ollama");
        localOllama.displayName = QStringLiteral("Ollama");
        localOllama.provider = AiProviderType::Ollama;
        localOllama.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
        localOllama.model = QStringLiteral("qwen2.5:14b");

        const QJsonArray plainMsgs{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Hi")}}};
        QVERIFY(!AiPrivacyShield::validateOutboundLlmSend(extProfile, plainMsgs, QStringLiteral("chat"), {}, permissiveCfg).allowed);
        QVERIFY(!AiPrivacyShield::validateOutboundLlmSend(ruProfile, plainMsgs, QStringLiteral("chat"), {}, permissiveCfg).allowed);
        QVERIFY(!AiPrivacyShield::validateOutboundLlmSend(localOllama, plainMsgs, QStringLiteral("chat"), {}, permissiveCfg).allowed);
        QVERIFY(!AiPrivacyShield::validateOutboundLlmSend(localOllama, plainMsgs, QStringLiteral("compaction"), {}, permissiveCfg).allowed);
        QVERIFY(!AiPrivacyShield::validateOutboundLlmSend(localOllama, plainMsgs, QStringLiteral("bg_kb"), {}, permissiveCfg).allowed);
        QVERIFY(!AiPrivacyShield::validateOutboundLlmSend(extProfile, openAiImgMsgs, QStringLiteral("chat"), {}, permissiveCfg).allowed);

        QVERIFY(!AiPrivacyShield::validateOutboundWebRequest(QStringLiteral("https://docs.cntd.ru/"), QStringLiteral("fetch_web_page")).allowed);
        QVERIFY(!AiPrivacyShield::validateOutboundWebRequest(QStringLiteral("http://127.0.0.1:8888/search"), QStringLiteral("web_search")).allowed);
        QVERIFY(!AiPrivacyShield::checkWebToolAllowed(
            QStringLiteral("web_search"),
            QJsonObject{{QStringLiteral("query"), QStringLiteral("GOST R 21.101")}},
            {},
            permissiveCfg,
            nullptr,
            true).allowed);

        // Session restore sanitization under LocalPilot
        const QJsonObject dirtySession{
            {QStringLiteral("id"), QStringLiteral("sess_dirty")},
            {QStringLiteral("profile_id"), QStringLiteral("ext_openrouter")},
            {QStringLiteral("execution_mode"), 2},
            {QStringLiteral("attached_local_files"), QJsonArray{
                QStringLiteral("\\\\fileserver\\share\\secret.dwg"),
                QStringLiteral("C:/local/plan.dwg")
            }},
            {QStringLiteral("attached_local_folders"), QJsonArray{
                QStringLiteral("//nas/projects/p1"),
                QStringLiteral("C:/local/folder")
            }},
            {QStringLiteral("staged_actions"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("a1")}, {QStringLiteral("tool_name"), QStringLiteral("upload_document")}, {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("file_path"), QStringLiteral("C:/local/a.pdf")}, {QStringLiteral("project_id"), 1}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("a2")}, {QStringLiteral("tool_name"), QStringLiteral("web_search")}, {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("test")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("a3")}, {QStringLiteral("tool_name"), QStringLiteral("create_dwg_drawing")}, {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("lisp_code"), QStringLiteral("(princ 1)")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("a4")}, {QStringLiteral("tool_name"), QStringLiteral("manage_schedule")}, {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("action"), QStringLiteral("create")}, {QStringLiteral("title"), QStringLiteral("x")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("a5")}, {QStringLiteral("tool_name"), QStringLiteral("build_excel_pro")}, {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("output_path"), QStringLiteral("C:/local/out.xlsx")}, {QStringLiteral("project_id"), 42}, {QStringLiteral("upload_to_db"), true}}}}
            }}
        };
        const QJsonObject cleanSession = AiPrivacyShield::sanitizeSessionPayloadForProfile(dirtySession);
        QVERIFY(cleanSession.value(QStringLiteral("sanitized_for_local_pilot")).toBool());
        QVERIFY(cleanSession.value(QStringLiteral("profile_id")).toString().isEmpty());
        QCOMPARE(cleanSession.value(QStringLiteral("execution_mode")).toInt(), 0);
        QCOMPARE(cleanSession.value(QStringLiteral("attached_local_files")).toArray().size(), 1);
        QCOMPARE(cleanSession.value(QStringLiteral("attached_local_folders")).toArray().size(), 1);
        const QJsonArray cleanStaged = cleanSession.value(QStringLiteral("staged_actions")).toArray();
        QCOMPARE(cleanStaged.size(), 1);
        QCOMPARE(cleanStaged.at(0).toObject().value(QStringLiteral("tool_name")).toString(), QStringLiteral("build_excel_pro"));
        QVERIFY(!cleanStaged.at(0).toObject().value(QStringLiteral("arguments")).toObject().contains(QStringLiteral("project_id")));
        QVERIFY(!cleanStaged.at(0).toObject().value(QStringLiteral("arguments")).toObject().contains(QStringLiteral("upload_to_db")));
        QCOMPARE(cleanSession.value(QStringLiteral("dropped_staged_actions_count")).toInt(), 4);
        QCOMPARE(cleanSession.value(QStringLiteral("dropped_network_attachments_count")).toInt(), 2);
    }

    // Outside scope, Standard profile is restored cleanly
    QVERIFY(!AiPrivacyShield::isLocalPilotProfile());
    QCOMPARE(AiPrivacyShield::config().allowedPolicy, AiAllowedCloudPolicy::All);
}

void tst_AiTestFixtures::testVerifySummaryJsonContract()
{
    QString err;
    const QJsonObject validOk{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("ok"), true},
        {QStringLiteral("mode"), QStringLiteral("All")},
        {QStringLiteral("clean_build"), false},
        {QStringLiteral("duration_sec"), 142.5},
        {QStringLiteral("versions"), QJsonObject{{QStringLiteral("git_short"), QStringLiteral("3cfdd65")}}},
        {QStringLiteral("totals"), QJsonObject{
            {QStringLiteral("cad_groups_passed"), 30},
            {QStringLiteral("qtest_passed"), 61},
            {QStringLiteral("qtest_failed"), 0},
            {QStringLiteral("qtest_skipped"), 0},
            {QStringLiteral("qtest_blacklisted"), 0},
            {QStringLiteral("mandatory_checked"), 38},
            {QStringLiteral("mandatory_missing"), 0}
        }},
        {QStringLiteral("steps"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("cad_self_test")}, {QStringLiteral("ok"), true}, {QStringLiteral("duration_sec"), 1.2}}
        }},
        {QStringLiteral("errors"), QJsonArray{}},
        {QStringLiteral("unavailable_checks"), QJsonArray{QStringLiteral("R14 -> B03")}}
    };
    QVERIFY2(AiTestFixtures::validateVerifySummaryJson(validOk, &err), qPrintable(err));

    QJsonObject validFail = validOk;
    validFail.insert(QStringLiteral("ok"), false);
    validFail.insert(QStringLiteral("errors"), QJsonArray{QStringLiteral("QTest failed")});
    QJsonObject ft = validFail.value(QStringLiteral("totals")).toObject();
    ft.insert(QStringLiteral("qtest_failed"), 1);
    validFail.insert(QStringLiteral("totals"), ft);
    QVERIFY2(AiTestFixtures::validateVerifySummaryJson(validFail, &err), qPrintable(err));

    // Reject ok=true with skipped or missing mandatory tests or failed tests
    for (const QString &badTotalKey : {QStringLiteral("qtest_skipped"), QStringLiteral("qtest_failed"), QStringLiteral("mandatory_missing")}) {
        QJsonObject dishonest = validOk;
        QJsonObject t = dishonest.value(QStringLiteral("totals")).toObject();
        t.insert(badTotalKey, 1);
        dishonest.insert(QStringLiteral("totals"), t);
        QVERIFY2(!AiTestFixtures::validateVerifySummaryJson(dishonest, &err), qPrintable(badTotalKey));
    }

    // Reject missing required structural fields
    QJsonObject missingVersions = validOk;
    missingVersions.remove(QStringLiteral("versions"));
    QVERIFY(!AiTestFixtures::validateVerifySummaryJson(missingVersions, &err));

    QJsonObject missingUnavail = validOk;
    missingUnavail.insert(QStringLiteral("unavailable_checks"), QJsonArray{});
    QVERIFY(!AiTestFixtures::validateVerifySummaryJson(missingUnavail, &err));
}

void tst_AiTestFixtures::testB01DwgInsertContractSchema()
{
    QString err;
    const QJsonObject validB01{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("contract_version"), 1},
        {QStringLiteral("source"), QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("C:/demo/test.dwg")},
            {QStringLiteral("file_name"), QStringLiteral("test.dwg")},
            {QStringLiteral("sha256"), QStringLiteral("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")}
        }},
        {QStringLiteral("blocks"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("EOM_BREAKER")},
                {QStringLiteral("block_name"), QStringLiteral("EOM_BREAKER")},
                {QStringLiteral("layer"), QStringLiteral("E-SYM")},
                {QStringLiteral("layout"), QStringLiteral("Model")},
                {QStringLiteral("space"), QStringLiteral("ModelSpace")},
                {QStringLiteral("is_paper_space"), false},
                {QStringLiteral("is_xref"), false},
                {QStringLiteral("count"), 2},
                {QStringLiteral("insert_handles"), QJsonArray{QStringLiteral("1A"), QStringLiteral("1B")}}
            }
        }},
        {QStringLiteral("block_inserts"), QJsonArray{
            QJsonObject{
                {QStringLiteral("insert_id"), QStringLiteral("Model:1A")},
                {QStringLiteral("handle"), QStringLiteral("1A")},
                {QStringLiteral("name"), QStringLiteral("EOM_BREAKER")},
                {QStringLiteral("block_name"), QStringLiteral("EOM_BREAKER")},
                {QStringLiteral("layer"), QStringLiteral("E-SYM")},
                {QStringLiteral("layout"), QStringLiteral("Model")},
                {QStringLiteral("space"), QStringLiteral("ModelSpace")},
                {QStringLiteral("is_paper_space"), false},
                {QStringLiteral("attributes"), QJsonObject{{QStringLiteral("TAG"), QStringLiteral("QF1")}}},
                {QStringLiteral("source_kind"), QStringLiteral("host")},
                {QStringLiteral("source_file"), QStringLiteral("C:/demo/test.dwg")}
            }
        }},
        {QStringLiteral("blocks_truncated"), false},
        {QStringLiteral("inserts_truncated"), false},
        {QStringLiteral("pagination"), QJsonObject{
            {QStringLiteral("offset"), 0},
            {QStringLiteral("page_size"), 1000},
            {QStringLiteral("total_inserts"), 1},
            {QStringLiteral("returned_inserts"), 1},
            {QStringLiteral("has_more"), false},
            {QStringLiteral("next_offset"), 1}
        }},
        {QStringLiteral("completeness"), QJsonObject{
            {QStringLiteral("complete"), true},
            {QStringLiteral("blocks_complete"), true},
            {QStringLiteral("inserts_complete"), true},
            {QStringLiteral("xrefs_resolved"), true},
            {QStringLiteral("scan_limit_hit"), false},
            {QStringLiteral("unresolved_xrefs"), QJsonArray{}},
            {QStringLiteral("reasons"), QJsonArray{}}
        }}
    };
    QVERIFY2(AiTestFixtures::validateDwgInspectJsonContract(validB01, &err), qPrintable(err));

    // Dishonest complete=true when has_more=true must fail
    QJsonObject dishonestMore = validB01;
    QJsonObject pagMore = dishonestMore.value(QStringLiteral("pagination")).toObject();
    pagMore.insert(QStringLiteral("has_more"), true);
    dishonestMore.insert(QStringLiteral("pagination"), pagMore);
    QVERIFY(!AiTestFixtures::validateDwgInspectJsonContract(dishonestMore, &err));

    // Malformed insert missing space / invalid space must fail
    QJsonObject badInsert = validB01;
    QJsonArray insArr = badInsert.value(QStringLiteral("block_inserts")).toArray();
    QJsonObject ins0 = insArr.at(0).toObject();
    ins0.insert(QStringLiteral("space"), QStringLiteral("UnknownSpace"));
    insArr[0] = ins0;
    badInsert.insert(QStringLiteral("block_inserts"), insArr);
    QVERIFY(!AiTestFixtures::validateDwgInspectJsonContract(badInsert, &err));

    // Unknown contract_version must fail
    QJsonObject badVer = validB01;
    badVer.insert(QStringLiteral("contract_version"), 99);
    QVERIFY(!AiTestFixtures::validateDwgInspectJsonContract(badVer, &err));
}

void tst_AiTestFixtures::testOff01OoxmlPackageGraphAndCorpusMatrix()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString envOutDir = qEnvironmentVariable("AICORE_OFF01_CORPUS_OUT").trimmed();
    const QString matrixDir = envOutDir.isEmpty() ? tmp.filePath(QStringLiteral("matrix")) : envOutDir;
    QDir().mkpath(matrixDir);

    QList<AiOff01DocxCase> validCases;
    QStringList brokenPaths;
    QString err;
    QVERIFY2(AiTestFixtures::buildOff01DocxMatrix(matrixDir, validCases, brokenPaths, &err), qPrintable(err));
    QCOMPARE(validCases.size(), 24);
    QCOMPARE(brokenPaths.size(), 4);

    // 1. Validate all 24 valid corpus documents via independent AiOoxmlPackage graph audit
    for (const AiOff01DocxCase &c : validCases) {
        AiOoxmlPackage pkg;
        AiOoxmlErrorCode code = AiOoxmlErrorCode::None;
        QVERIFY2(pkg.open(c.filePath, AiOoxmlArchive::effectiveDefaultLimits(), &err, &code),
                 qPrintable(QStringLiteral("Case %1 open failed: %2").arg(c.id, err)));
        QCOMPARE(code, AiOoxmlErrorCode::None);

        const AiOoxmlPackageAudit audit = pkg.audit();
        QVERIFY2(audit.ok,
                 qPrintable(QStringLiteral("Case %1 audit errors: %2").arg(c.id, audit.errors.join(QStringLiteral("; ")))));
        QCOMPARE(AiOoxmlPackage::packageKindToString(audit.detectedKind), c.expectedKind);
        QCOMPARE(audit.hasMacros, c.expectMacros);
        QCOMPARE(audit.hasDigitalSignatures, c.expectSigned);
        QCOMPARE(audit.hasExternalLinks, c.expectExternalLinks);
        QCOMPARE(audit.hasUnsupportedParts, c.expectUnsupported);
        QVERIFY(!audit.mainPartPath.isEmpty());
        QVERIFY(audit.totalParts >= 5);
        QVERIFY(audit.totalRelationships >= 2);
        QVERIFY(!audit.toJson().value(QStringLiteral("parts")).toArray().isEmpty());
    }

    // 2. Validate all 4 malformed / broken-graph fixtures fail audit honestly
    for (const QString &badPath : brokenPaths) {
        AiOoxmlPackage pkg;
        QVERIFY2(pkg.open(badPath, AiOoxmlArchive::effectiveDefaultLimits(), &err),
                 qPrintable(QStringLiteral("Broken package '%1' should still open at ZIP level: %2").arg(badPath, err)));
        const AiOoxmlPackageAudit audit = pkg.audit();
        QVERIFY2(!audit.ok && !audit.errors.isEmpty(),
                 qPrintable(QStringLiteral("Broken package '%1' unexpectedly passed audit!").arg(badPath)));
    }

    // 3. Verify independent graph audit on A02 R04-R06 DOCX pairs
    {
        QString r04Old, r04New, r04Copy, r05Old, r05New, r06Old, r06New;
        QVERIFY2(AiTestFixtures::buildR04DocxPair(tmp.path(), r04Old, r04New, r04Copy, &err), qPrintable(err));
        QVERIFY2(AiTestFixtures::buildR05DocxPair(tmp.path(), r05Old, r05New, &err), qPrintable(err));
        QVERIFY2(AiTestFixtures::buildR06DocxPair(tmp.path(), r06Old, r06New, &err), qPrintable(err));
        for (const QString &p : {r04Old, r04New, r05Old, r05New, r06Old, r06New}) {
            AiOoxmlPackage rPkg;
            QVERIFY2(rPkg.open(p, AiOoxmlArchive::effectiveDefaultLimits(), &err), qPrintable(err));
            const AiOoxmlPackageAudit rAudit = rPkg.audit();
            QVERIFY2(rAudit.ok, qPrintable(rAudit.errors.join(QStringLiteral("; "))));
            QCOMPARE(rAudit.detectedKind, AiOoxmlPackageKind::Docx);
        }
    }

    // 4. Verify selective draft commit invariants on case 05 (nested table, bookmark, hyperlink)
    const QString case05Path = validCases.at(4).filePath;
    AiOoxmlPackage srcPkg;
    QVERIFY2(srcPkg.open(case05Path, AiOoxmlArchive::effectiveDefaultLimits(), &err), qPrintable(err));
    const QByteArray origDocXml = srcPkg.partBytes(QStringLiteral("word/document.xml"));
    QVERIFY(origDocXml.contains("OldValue-100"));
    QByteArray editedDocXml = origDocXml;
    editedDocXml.replace("OldValue-100", "NewValue-200");

    // 4a. Happy path: only word/document.xml allowed & modified -> byte-exact SHA-256 for untouched parts
    const QString draftOut = tmp.filePath(QStringLiteral("draft_ok.docx"));
    AiOoxmlDraftCommitReport okReport;
    QVERIFY2(srcPkg.commitDraftToFile(
                 draftOut,
                 QHash<QString, QByteArray>{{QStringLiteral("word/document.xml"), editedDocXml}},
                 QSet<QString>{QStringLiteral("word/document.xml")},
                 QSet<QString>{},
                 false,
                 false,
                 okReport),
             qPrintable(okReport.error));
    QVERIFY(okReport.ok);
    QVERIFY(okReport.unchangedHashMismatches.isEmpty());
    QCOMPARE(okReport.modifiedParts, QStringList{QStringLiteral("word/document.xml")});
    QCOMPARE(okReport.partStatuses.value(QStringLiteral("word/document.xml")), AiOoxmlPartStatus::ModifiedVerified);
    QCOMPARE(okReport.partStatuses.value(QStringLiteral("word/styles.xml")), AiOoxmlPartStatus::PreservedOpaque);

    AiOoxmlPackage reopened;
    QVERIFY2(reopened.open(draftOut, AiOoxmlArchive::effectiveDefaultLimits(), &err), qPrintable(err));
    QVERIFY(reopened.audit().ok);
    QVERIFY(reopened.partBytes(QStringLiteral("word/document.xml")).contains("NewValue-200"));
    QVERIFY(reopened.partBytes(QStringLiteral("word/document.xml")).contains("NestedKeep"));
    QVERIFY(reopened.partBytes(QStringLiteral("word/document.xml")).contains("bmEquip"));
    QCOMPARE(reopened.partSha256(QStringLiteral("word/styles.xml")), srcPkg.partSha256(QStringLiteral("word/styles.xml")));
    QCOMPARE(reopened.partSha256(QStringLiteral("word/_rels/document.xml.rels")),
             srcPkg.partSha256(QStringLiteral("word/_rels/document.xml.rels")));

    // 4b. Unauthorized part modification must fail before creating destination
    const QString unauthOut = tmp.filePath(QStringLiteral("draft_unauth.docx"));
    AiOoxmlDraftCommitReport unauthReport;
    QVERIFY(!srcPkg.commitDraftToFile(
        unauthOut,
        QHash<QString, QByteArray>{{QStringLiteral("word/styles.xml"), srcPkg.partBytes(QStringLiteral("word/styles.xml"))}},
        QSet<QString>{QStringLiteral("word/document.xml")},
        QSet<QString>{},
        false,
        false,
        unauthReport));
    QVERIFY(!QFileInfo::exists(unauthOut));

    // 4c. Overwrite protection preserves existing file
    const QByteArray existingSnapshot = AiTestFixtures::snapshotFile(draftOut).sha256;
    AiOoxmlDraftCommitReport noOverwriteReport;
    QVERIFY(!srcPkg.commitDraftToFile(
        draftOut,
        QHash<QString, QByteArray>{{QStringLiteral("word/document.xml"), editedDocXml}},
        QSet<QString>{QStringLiteral("word/document.xml")},
        QSet<QString>{},
        false,
        false,
        noOverwriteReport));
    QCOMPARE(AiTestFixtures::snapshotFile(draftOut).sha256, existingSnapshot);

    // 4d. Signed document requires explicit allowDropSignatures=true
    const QString signedSrcPath = validCases.at(23).filePath;
    AiOoxmlPackage signedPkg;
    QVERIFY2(signedPkg.open(signedSrcPath, AiOoxmlArchive::effectiveDefaultLimits(), &err), qPrintable(err));
    const QByteArray signedDocMod = signedPkg.partBytes(QStringLiteral("word/document.xml")).replace("Signed official", "Draft unsigned");
    const QString signedBlockedOut = tmp.filePath(QStringLiteral("signed_blocked.docx"));
    AiOoxmlDraftCommitReport signedBlockedRep;
    QVERIFY(!signedPkg.commitDraftToFile(
        signedBlockedOut,
        QHash<QString, QByteArray>{{QStringLiteral("word/document.xml"), signedDocMod}},
        QSet<QString>{QStringLiteral("word/document.xml")},
        QSet<QString>{},
        false,
        false,
        signedBlockedRep));
    QVERIFY(!QFileInfo::exists(signedBlockedOut));

    const QString signedAllowedOut = tmp.filePath(QStringLiteral("signed_allowed.docx"));
    AiOoxmlDraftCommitReport signedAllowedRep;
    QVERIFY2(signedPkg.commitDraftToFile(
                 signedAllowedOut,
                 QHash<QString, QByteArray>{{QStringLiteral("word/document.xml"), signedDocMod}},
                 QSet<QString>{QStringLiteral("word/document.xml")},
                 QSet<QString>{},
                 true,
                 false,
                 signedAllowedRep),
             qPrintable(signedAllowedRep.error));

    // 4e. Corrupt XML write fails validation on reopen and leaves no staging temp files
    const QString corruptOut = tmp.filePath(QStringLiteral("draft_corrupt.docx"));
    AiOoxmlDraftCommitReport corruptRep;
    QVERIFY(!srcPkg.commitDraftToFile(
        corruptOut,
        QHash<QString, QByteArray>{{QStringLiteral("word/document.xml"), QByteArray("<w:document><w:body><w:p>")}},
        QSet<QString>{QStringLiteral("word/document.xml")},
        QSet<QString>{},
        false,
        false,
        corruptRep));
    QVERIFY(!QFileInfo::exists(corruptOut));
    QVERIFY(QDir(tmp.path()).entryList({QStringLiteral(".aicore_ooxml_tmp_*")}, QDir::Files).isEmpty());

    // 4f. Cancellation aborts draft commit cleanly
    std::atomic_bool cancelFlag{true};
    AiToolCancelScope cancelScope(&cancelFlag);
    const QString cancelOut = tmp.filePath(QStringLiteral("draft_cancel.docx"));
    AiOoxmlDraftCommitReport cancelRep;
    QVERIFY(!srcPkg.commitDraftToFile(
        cancelOut,
        QHash<QString, QByteArray>{{QStringLiteral("word/document.xml"), editedDocXml}},
        QSet<QString>{QStringLiteral("word/document.xml")},
        QSet<QString>{},
        false,
        false,
        cancelRep));
    QVERIFY(!QFileInfo::exists(cancelOut));
}

void tst_AiTestFixtures::testF02ContractAdapterRoundtripAndR15R16()
{
    QString err;

    // 1. DocumentRef + all 5 Locator kinds JSON round-trip, unknown optional field tolerance, version invalidation
    AiDocumentRef refDwg;
    refDwg.logicalId = QStringLiteral("plan_01");
    refDwg.sourceKind = QStringLiteral("local_file");
    refDwg.revision = QStringLiteral("rev_2");
    refDwg.sha256 = QStringLiteral("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    refDwg.format = QStringLiteral("dwg");
    refDwg.displayPath = QStringLiteral("plan.dwg");

    QList<AiDocumentLocator> locs;
    {
        AiDocumentLocator l;
        l.kind = AiDocumentLocator::Kind::DwgEntity;
        l.documentRef = refDwg;
        l.space = QStringLiteral("ModelSpace");
        l.layout = QStringLiteral("Model");
        l.insertPath = QStringLiteral("XREF_ARCH>A1");
        l.handle = QStringLiteral("A1");
        locs.append(l);
    }
    {
        AiDocumentLocator l;
        l.kind = AiDocumentLocator::Kind::WordRange;
        l.documentRef = refDwg;
        l.documentRef.format = QStringLiteral("docx");
        l.partPath = QStringLiteral("word/document.xml");
        l.blockId = QStringLiteral("1A2B3C4D");
        l.rangeSpec = QStringLiteral("r[0..12]");
        locs.append(l);
    }
    {
        AiDocumentLocator l;
        l.kind = AiDocumentLocator::Kind::ExcelCell;
        l.documentRef = refDwg;
        l.documentRef.format = QStringLiteral("xlsx");
        l.sheetId = QStringLiteral("1");
        l.sheetName = QStringLiteral("EOM");
        l.cellAddress = QStringLiteral("B2");
        locs.append(l);
    }
    {
        AiDocumentLocator l;
        l.kind = AiDocumentLocator::Kind::IfcEntity;
        l.documentRef = refDwg;
        l.documentRef.format = QStringLiteral("ifc");
        l.ifcGlobalId = QStringLiteral("2O2Fr$t4X7Zf8NOew3FLOH");
        l.ifcModelId = QStringLiteral("MEP");
        locs.append(l);
    }
    {
        AiDocumentLocator l;
        l.kind = AiDocumentLocator::Kind::PdfRegion;
        l.documentRef = refDwg;
        l.documentRef.format = QStringLiteral("pdf");
        l.pageNumber = 2;
        l.normalizedRect = QRectF(0.1, 0.2, 0.3, 0.15);
        l.coordSystem = QStringLiteral("normalized_top_left");
        locs.append(l);
    }

    for (const AiDocumentLocator &orig : locs) {
        QJsonObject json = orig.toJson();
        json.insert(QStringLiteral("unknown_optional_hint"), QStringLiteral("future_v2"));
        AiDocumentLocator round;
        QVERIFY2(AiDocumentLocator::fromJson(json, round, &err), qPrintable(err));
        QCOMPARE(round.kind, orig.kind);
        QVERIFY(round.validateAgainst(orig.documentRef, &err));

        // Version/SHA-256 change MUST invalidate the locator
        AiDocumentRef newerDoc = orig.documentRef;
        newerDoc.revision = QStringLiteral("rev_3");
        newerDoc.sha256 = QStringLiteral("fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210");
        QVERIFY(!round.validateAgainst(newerDoc, &err));
        QVERIFY(!err.isEmpty());
    }

    // 2. OperationResult round-trip & completeness invariants
    AiOperationResult opOrig;
    opOrig.runId = QStringLiteral("demo-17");
    opOrig.execution = QStringLiteral("completed");
    opOrig.requiredAreas = {QStringLiteral("equipment_count")};
    opOrig.coverage.insert(QStringLiteral("equipment_count"), AiCoverageEntry{
        QStringLiteral("equipment_count"), AiCoverageState::Complete, 4, 4, QString(), QString()
    });
    opOrig.coverage.insert(QStringLiteral("recalculation"), AiCoverageEntry{
        QStringLiteral("recalculation"), AiCoverageState::NotApplicable, -1, -1, QStringLiteral("not_requested"), QString()
    });
    opOrig.documentRefs = {refDwg};
    opOrig.locators = locs;
    opOrig.outputTruncated = true; // Truncating display list does NOT break completeness of equipment_count

    QVERIFY(opOrig.isCompleteForRequiredAreas());
    QJsonObject opJson = opOrig.toJson();
    opJson.insert(QStringLiteral("future_optional_meta"), QJsonObject{{QStringLiteral("trace"), 1}});
    AiOperationResult opRound;
    QVERIFY2(AiOperationResult::fromJson(opJson, opRound, &err), qPrintable(err));
    QCOMPARE(opRound.runId, opOrig.runId);
    QCOMPARE(opRound.locators.size(), 5);
    QVERIFY(opRound.isCompleteForRequiredAreas());

    // Partial adjacent area blocks overall completeness
    opRound.coverage.insert(QStringLiteral("geometry"), AiCoverageEntry{
        QStringLiteral("geometry"), AiCoverageState::Partial, 2, 4, QStringLiteral("unsupported_proxy")
    });
    QVERIFY(!opRound.isCompleteForRequiredAreas());

    // NotApplicable without reason fails invariant check
    AiOperationResult badNa = opOrig;
    badNa.coverage[QStringLiteral("recalculation")].reason.clear();
    QVERIFY(!badNa.validateInvariants(&err));

    // 3. Legacy comparison adapter: XLSX no_recalc boundary preservation
    const QJsonObject legacyXlsx{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), QJsonObject{
            {QStringLiteral("comparison_type"), QStringLiteral("excel")},
            {QStringLiteral("complete"), true},
            {QStringLiteral("incomplete"), false},
            {QStringLiteral("input_truncated"), false},
            {QStringLiteral("changes_truncated"), true},
            {QStringLiteral("recalculated"), false},
            {QStringLiteral("comparison_scope"), QStringLiteral("xlsx_cells_values_and_formulas_no_recalc")},
            {QStringLiteral("identical"), true}
        }}
    };
    AiOperationResult xlsxOp;
    QVERIFY2(AiLegacyContractAdapter::fromLegacyComparisonResponse(legacyXlsx, QStringLiteral("run_xlsx"), xlsxOp, &err), qPrintable(err));
    QVERIFY(xlsxOp.isCompleteForRequiredAreas());
    QCOMPARE(xlsxOp.coverage.value(QStringLiteral("recalculation")).state, AiCoverageState::NotApplicable);
    QCOMPARE(xlsxOp.coverage.value(QStringLiteral("recalculation")).reason, QStringLiteral("no_recalc"));
    const QJsonObject backXlsx = AiLegacyContractAdapter::toLegacyToolEnvelope(xlsxOp, &err);
    QCOMPARE(backXlsx.value(QStringLiteral("ok")).toBool(), true);
    QCOMPARE(backXlsx.value(QStringLiteral("result")).toObject().value(QStringLiteral("comparison_scope")).toString(),
             QStringLiteral("xlsx_cells_values_and_formulas_no_recalc"));
    QCOMPARE(backXlsx.value(QStringLiteral("result")).toObject().value(QStringLiteral("recalculated")).toBool(true), false);
    QCOMPARE(backXlsx.value(QStringLiteral("result")).toObject().value(QStringLiteral("complete")).toBool(), true);

    // Contradictory legacy flags MUST return a contract error
    const QJsonObject contradictoryLegacy{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), QJsonObject{
            {QStringLiteral("complete"), true},
            {QStringLiteral("incomplete"), true},
            {QStringLiteral("comparison_scope"), QStringLiteral("dwg_metadata_and_geometry")},
            {QStringLiteral("identical"), true}
        }}
    };
    AiOperationResult badCmp;
    QVERIFY(!AiLegacyContractAdapter::fromLegacyComparisonResponse(contradictoryLegacy, QStringLiteral("run_bad"), badCmp, &err));
    QVERIFY(!err.isEmpty());

    // 4. R15 simulation: DWG metadata complete, geometry failed -> never identical=true
    const QJsonObject r15Legacy{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"), QStringLiteral("Геометрическое сравнение DWG не выполнено: timeout")},
        {QStringLiteral("result"), QJsonObject{
            {QStringLiteral("comparison_type"), QStringLiteral("dwg")},
            {QStringLiteral("complete"), false},
            {QStringLiteral("incomplete"), true},
            {QStringLiteral("input_truncated"), false},
            {QStringLiteral("changes_truncated"), false},
            {QStringLiteral("comparison_scope"), QStringLiteral("dwg_metadata_only")},
            {QStringLiteral("geometric_diff_error"), QStringLiteral("timeout")},
            {QStringLiteral("incomplete_reasons"), QJsonArray{QStringLiteral("geometry timeout")}},
            {QStringLiteral("identical"), QJsonValue::Null}
        }}
    };
    AiOperationResult r15Op;
    QVERIFY2(AiLegacyContractAdapter::fromLegacyComparisonResponse(r15Legacy, QStringLiteral("run_r15"), r15Op, &err), qPrintable(err));
    QVERIFY(!r15Op.isCompleteForRequiredAreas());
    QCOMPARE(r15Op.coverage.value(QStringLiteral("dwg_metadata")).state, AiCoverageState::Complete);
    QCOMPARE(r15Op.coverage.value(QStringLiteral("dwg_geometry")).state, AiCoverageState::Failed);
    QVERIFY(!r15Op.identical.has_value());
    const QJsonObject r15Back = AiLegacyContractAdapter::toLegacyToolEnvelope(r15Op, &err);
    QCOMPARE(r15Back.value(QStringLiteral("ok")).toBool(true), false);
    QVERIFY(!r15Back.value(QStringLiteral("result")).toObject().value(QStringLiteral("identical")).toBool(false));

    // 5. R16 fixtures via legacy DWG inspect adapter
    const QString fxRoot = AiTestFixtures::findTestFixturesDir();
    QVERIFY2(!fxRoot.isEmpty(), "tests/fixtures directory missing");
    const QString r16Dir = QDir(fxRoot).filePath(QStringLiteral("r16"));
    QJsonObject r16Empty, r16Missing, r16Unknown;
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(r16Dir).filePath(QStringLiteral("dwg_inspect_empty_blocks.json")), r16Empty, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(r16Dir).filePath(QStringLiteral("dwg_inspect_missing_blocks.json")), r16Missing, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(r16Dir).filePath(QStringLiteral("dwg_inspect_unknown_version.json")), r16Unknown, &err), qPrintable(err));

    AiOperationResult opEmpty, opMissing, opUnknown;
    QVERIFY2(AiLegacyContractAdapter::fromLegacyDwgInspectResponse(r16Empty, QStringLiteral("r16_empty"), opEmpty, &err), qPrintable(err));
    QVERIFY(opEmpty.isCompleteForRequiredAreas());
    QVERIFY(!AiLegacyContractAdapter::fromLegacyDwgInspectResponse(r16Missing, QStringLiteral("r16_missing"), opMissing, &err));
    QVERIFY(!opMissing.isCompleteForRequiredAreas());
    QVERIFY(!AiLegacyContractAdapter::fromLegacyDwgInspectResponse(r16Unknown, QStringLiteral("r16_unknown"), opUnknown, &err));
    QVERIFY(!opUnknown.isCompleteForRequiredAreas());
}

void tst_AiTestFixtures::testF05ContractCompatibilitySchemasAndLegacyFixtures()
{
    const QString contractsRoot = AiTestFixtures::findContractsDir();
    QVERIFY2(!contractsRoot.isEmpty(), "contracts/ directory not found (set AICORE_CONTRACTS_DIR).");
    const QString v1Dir = QDir(contractsRoot).filePath(QStringLiteral("v1"));
    const QString exDir = QDir(v1Dir).filePath(QStringLiteral("examples"));
    QString err;

    // 1. Schemas present and valid JSON objects
    for (const QString &sch : {QStringLiteral("operation_result.schema.json"),
                               QStringLiteral("dwg_protocol.schema.json"),
                               QStringLiteral("draft_transaction.schema.json")}) {
        QJsonObject sObj;
        QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(v1Dir).filePath(sch), sObj, &err), qPrintable(err));
        QCOMPARE(sObj.value(QStringLiteral("type")).toString(), QStringLiteral("object"));
        QVERIFY(!sObj.value(QStringLiteral("required")).toArray().isEmpty());
    }

    // 2. OperationResult examples (valid + optional unknown field, invalid contradiction, legacy v0 compare)
    QJsonObject opValid, opContra, opLegacyV0;
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(exDir).filePath(QStringLiteral("operation_result.valid.json")), opValid, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(exDir).filePath(QStringLiteral("operation_result.invalid_contradiction.json")), opContra, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(exDir).filePath(QStringLiteral("operation_result.legacy_v0_compare.json")), opLegacyV0, &err), qPrintable(err));

    QVERIFY2(AiContractValidator::validateOperationResultJson(opValid, &err), qPrintable(err));

    // Adding an unknown optional field on read MUST still succeed
    QJsonObject opValidExtra = opValid;
    opValidExtra.insert(QStringLiteral("future_optional_telemetry"), QJsonObject{{QStringLiteral("v"), 2}});
    QVERIFY2(AiContractValidator::validateOperationResultJson(opValidExtra, &err), qPrintable(err));

    // Removing a mandatory field MUST break validation
    for (const QString &reqKey : {QStringLiteral("schema_version"), QStringLiteral("execution"), QStringLiteral("coverage")}) {
        QJsonObject missing = opValid;
        missing.remove(reqKey);
        QVERIFY2(!AiContractValidator::validateOperationResultJson(missing, &err),
                 qPrintable(QStringLiteral("Removing mandatory field '%1' must fail").arg(reqKey)));
    }

    // Contradiction (identical=true while geometry failed) MUST fail
    QVERIFY(!AiContractValidator::validateOperationResultJson(opContra, &err));

    // Legacy v0 comparison fixture translates into valid OperationResult preserving non-recalc
    AiOperationResult legConverted;
    QVERIFY2(AiLegacyContractAdapter::fromLegacyComparisonResponse(opLegacyV0, QStringLiteral("leg_v0"), legConverted, &err), qPrintable(err));
    QVERIFY(AiContractValidator::validateOperationResultJson(legConverted.toJson(), &err));

    // 3. DWG protocol capabilities negotiation (v1 vs legacy v0) & inspect contract
    QJsonObject capV1, capV0, inspValid, inspMissing, badWrite;
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(exDir).filePath(QStringLiteral("dwg_capabilities.v1.json")), capV1, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(exDir).filePath(QStringLiteral("dwg_capabilities.legacy_v0.json")), capV0, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(exDir).filePath(QStringLiteral("dwg_inspect.valid.json")), inspValid, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(exDir).filePath(QStringLiteral("dwg_inspect.missing_required.json")), inspMissing, &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::readJsonObjectFile(QDir(exDir).filePath(QStringLiteral("dwg_write.unknown_action.json")), badWrite, &err), qPrintable(err));

    const AiProcessProtocolNegotiation negV1 = AiProcessProtocolNegotiation::negotiateFromCapabilitiesJson(capV1);
    QCOMPARE(negV1.isLegacyV0, false);
    QCOMPARE(negV1.protocolVersion, QStringLiteral("1.0"));
    QVERIFY(negV1.isOperationSupported(QStringLiteral("inspect_block_inserts"), &err));
    QVERIFY(negV1.isOperationSupported(QStringLiteral("modify_geometry"), &err));
    QVERIFY(!negV1.isOperationSupported(QStringLiteral("write_future_v9"), &err));

    const AiProcessProtocolNegotiation negV0 = AiProcessProtocolNegotiation::negotiateFromCapabilitiesJson(capV0);
    QCOMPARE(negV0.isLegacyV0, true);
    QVERIFY(negV0.isOperationSupported(QStringLiteral("inspect"), &err));
    QVERIFY(!negV0.isOperationSupported(QStringLiteral("inspect_block_inserts"), &err));
    QVERIFY(!negV0.isOperationSupported(QStringLiteral("write_future_v9"), &err));

    QVERIFY2(AiContractValidator::validateDwgInspectJson(inspValid, &err), qPrintable(err));
    QVERIFY(!AiContractValidator::validateDwgInspectJson(inspMissing, &err));

    // Incompatible write action is rejected pre-execution
    QVERIFY(!AiContractValidator::validateWriteActionRequest(
        QStringLiteral("modify_dwg_geometry"), badWrite.value(QStringLiteral("action")).toString(), badWrite, &err));
    QVERIFY(AiContractValidator::validateWriteActionRequest(
        QStringLiteral("modify_dwg_geometry"), QStringLiteral("add"),
        QJsonObject{{QStringLiteral("operations"), QJsonArray{QJsonObject{{QStringLiteral("action"), QStringLiteral("add")}}}}}, &err));

    // 4. Anonymized metrics & exception scrubber removes host paths & usernames
    const QJsonObject fakeRawSummary{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("ok"), true},
        {QStringLiteral("mode"), QStringLiteral("All")},
        {QStringLiteral("duration_sec"), 42.5},
        {QStringLiteral("versions"), QJsonObject{
            {QStringLiteral("git_short"), QStringLiteral("c83095c")},
            {QStringLiteral("git_branch"), QStringLiteral("main")},
            {QStringLiteral("git_dirty"), false},
            {QStringLiteral("os"), QStringLiteral("Microsoft Windows")},
            {QStringLiteral("msbuild"), QStringLiteral("17.14")},
            {QStringLiteral("cmake"), QStringLiteral("3.28.1")},
            {QStringLiteral("qt_root"), QStringLiteral("C:\\Users\\secretuser\\Qt\\6.10.1")},
            {QStringLiteral("qt_version"), QStringLiteral("6.10.1")}
        }},
        {QStringLiteral("totals"), QJsonObject{{QStringLiteral("qtest_passed"), 120}, {QStringLiteral("qtest_failed"), 0}}},
        {QStringLiteral("steps"), QJsonArray{QJsonObject{
            {QStringLiteral("name"), QStringLiteral("desktop_qtest_core")},
            {QStringLiteral("ok"), true},
            {QStringLiteral("duration_sec"), 36.2},
            {QStringLiteral("passed"), 49},
            {QStringLiteral("log_path"), QStringLiteral("C:\\Users\\secretuser\\AiCore\\artifacts\\verify\\build.txt")}
        }}},
        {QStringLiteral("errors"), QJsonArray{}},
        {QStringLiteral("unavailable_checks"), QJsonArray{
            QStringLiteral("LibreOffice missing at C:\\Users\\secretuser\\LibreOffice\\soffice.exe")
        }}
    };
    const QJsonObject anon = AiContractValidator::scrubAnonymizedVerifyReport(fakeRawSummary);
    const QString anonDump = QString::fromUtf8(QJsonDocument(anon).toJson(QJsonDocument::Compact));
    QCOMPARE(anon.value(QStringLiteral("anonymized")).toBool(), true);
    QVERIFY(!anonDump.contains(QStringLiteral("secretuser")));
    QVERIFY(!anonDump.contains(QStringLiteral("qt_root")));
    QVERIFY(!anonDump.contains(QStringLiteral("log_path")));
    QCOMPARE(anon.value(QStringLiteral("versions")).toObject().value(QStringLiteral("qt_version")).toString(),
             QStringLiteral("6.10.1"));
    QVERIFY(!anon.value(QStringLiteral("exceptions")).toArray().isEmpty());
}

void tst_AiTestFixtures::testAg01RecordedTransportAndReplayScenarios()
{
    const AiScopedRuntimeProfile localPilot(AiRuntimeProfile::LocalPilot);
    AiPrivacyShield::resetOutboundCounters();

    const QString fxRoot = AiTestFixtures::findTestFixturesDir();
    QVERIFY2(!fxRoot.isEmpty(), "tests/fixtures directory missing");
    const QString ag01Dir = QDir(fxRoot).filePath(QStringLiteral("ag01"));
    QString err;

    QStringList scenarios = {
        QStringLiteral("read_r12.json"),
        QStringLiteral("error_recovery.json"),
        QStringLiteral("policy_refusal.json"),
        QStringLiteral("waiting_input.json"),
        QStringLiteral("cancel_mid_run.json")
    };

    for (const QString &fname : scenarios) {
        AiReplayScenario sc;
        QVERIFY2(AiReplayScenario::loadFromFile(QDir(ag01Dir).filePath(fname), sc, &err), qPrintable(err));
        QVERIFY(!sc.turns.isEmpty());

        AiRecordedLlmTransport transport(sc);
        QCOMPARE(transport.isOffline(), true);

        QStringList observedTools;
        QStringList observedChunks;
        bool sawInterrupted = false;
        for (int i = 0; i < sc.turns.size(); ++i) {
            AiModelRequest req;
            req.requestId = QStringLiteral("req_%1").arg(i);
            req.turnIndex = i;
            bool finished = false;
            transport.sendRequest(
                req,
                [&](const QString &c) { observedChunks << c; },
                [&](const QString &, const AiLlmResponse &resp) {
                    finished = true;
                    if (!resp.ok) {
                        sawInterrupted = true;
                    }
                    for (const AiToolCall &tc : resp.toolCalls) {
                        observedTools << tc.name;
                    }
                });
            QVERIFY(finished);
        }

        if (fname == QLatin1String("cancel_mid_run.json")) {
            QVERIFY(sawInterrupted);
            QVERIFY(!observedTools.contains(QStringLiteral("modify_dwg_geometry")));
            QCOMPARE(observedTools, sc.expectedToolSequence);
        } else {
            QCOMPARE(observedTools, sc.expectedToolSequence);
        }
    }

    // Replacing one scripted response deterministically changes the emitted next step
    AiReplayScenario r12;
    QVERIFY2(AiReplayScenario::loadFromFile(QDir(ag01Dir).filePath(QStringLiteral("read_r12.json")), r12, &err), qPrintable(err));
    AiRecordedLlmTransport mutTransport(r12);
    AiRecordedTurn altTurn;
    altTurn.responseId = QStringLiteral("resp_replaced");
    altTurn.response.ok = true;
    altTurn.response.content = QStringLiteral("Альтернативный шаг без инструмента");
    mutTransport.replaceTurn(1, altTurn);

    QStringList altTools;
    for (int i = 0; i < r12.turns.size(); ++i) {
        AiModelRequest req;
        req.turnIndex = i;
        mutTransport.sendRequest(req, nullptr, [&](const QString &, const AiLlmResponse &resp) {
            for (const AiToolCall &tc : resp.toolCalls) altTools << tc.name;
        });
    }
    QVERIFY(!altTools.contains(QStringLiteral("inspect_excel_structure")));

    // Cancel stops subsequent recorded requests cleanly
    mutTransport.reset();
    mutTransport.cancel();
    bool gotCancelled = false;
    mutTransport.sendRequest(AiModelRequest{}, nullptr, [&](const QString &, const AiLlmResponse &resp) {
        gotCancelled = !resp.ok;
    });
    QVERIFY(gotCancelled);

    // Semantic replay comparator ignores timestamps and run IDs, catches decision/tool/artifact changes
    AiReplayRunRecord runA;
    runA.runId = QStringLiteral("run_001");
    runA.startedAtUtcMs = 1000;
    runA.finishedAtUtcMs = 2000;
    runA.finalState = QStringLiteral("completed");
    runA.executedTools = {QStringLiteral("inspect_dwg"), QStringLiteral("inspect_excel_structure")};
    runA.normalizedToolArgs = {QJsonObject{{QStringLiteral("view"), QStringLiteral("summary")}}, QJsonObject{}};
    runA.decisions = {QStringLiteral("found_diff_5")};
    runA.artifacts = {QStringLiteral("out_sha_abc")};

    AiReplayRunRecord runB = runA;
    runB.runId = QStringLiteral("run_999");
    runB.startedAtUtcMs = 900000;
    runB.finishedAtUtcMs = 905000;
    QVERIFY2(AiReplayComparator::compareRuns(runA, runB, &err), qPrintable(err));

    AiReplayRunRecord runDiff = runB;
    runDiff.decisions = {QStringLiteral("no_diff")};
    QVERIFY(!AiReplayComparator::compareRuns(runA, runDiff, &err));

    QCOMPARE(AiPrivacyShield::outboundCounters().totalNetworkAttempts(), quint64(0));
}

void tst_AiTestFixtures::testApp05OfficeChatToolsRedlineExcelPdfAndVolume()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    // 1) generate_word_redline via AiAgentService
    QString oldDocx, newDocx, sameDocx;
    QVERIFY2(AiTestFixtures::buildR04DocxPair(tmp.path(), oldDocx, newDocx, sameDocx, &err), qPrintable(err));
    const QString redlineDocx = tmp.filePath(QStringLiteral("redline.docx"));

    AiAgentService svc;
    const AiToolExecutionContext trusted = AiToolExecutionContext::makeTrustedProgrammatic();

    // Schema registration & ReadOnly refusal for mutating Office tools
    const QJsonArray toolDefs = svc.coreToolDefinitions();
    QStringList defNames;
    for (const QJsonValue &v : toolDefs) defNames.append(v.toObject().value(QStringLiteral("name")).toString());
    QVERIFY(defNames.contains(QStringLiteral("generate_word_redline")));
    QVERIFY(defNames.contains(QStringLiteral("recalculate_excel_formulas")));
    QVERIFY(defNames.contains(QStringLiteral("read_pdf_pages")));
    QVERIFY(defNames.contains(QStringLiteral("assemble_volume_release")));

    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly();
    const QJsonObject deniedRedline = svc.executeTool(
        QStringLiteral("generate_word_redline"),
        QJsonObject{{QStringLiteral("old_file_path"), oldDocx},
                    {QStringLiteral("new_file_path"), newDocx},
                    {QStringLiteral("output_path"), redlineDocx}},
        roCtx);
    QVERIFY(!deniedRedline.value(QStringLiteral("ok")).toBool(true));

    const QJsonObject redlineResp = svc.executeTool(
        QStringLiteral("generate_word_redline"),
        QJsonObject{{QStringLiteral("old_file_path"), oldDocx},
                    {QStringLiteral("new_file_path"), newDocx},
                    {QStringLiteral("output_path"), redlineDocx},
                    {QStringLiteral("author"), QStringLiteral("Reviewer")}},
        trusted);
    QVERIFY2(redlineResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(redlineResp).toJson(QJsonDocument::Compact))));
    const QJsonObject redlineRes = redlineResp.value(QStringLiteral("result")).toObject();
    QVERIFY(QFileInfo::exists(redlineDocx));
    QVERIFY(redlineRes.value(QStringLiteral("total_insertions")).toInt() +
                redlineRes.value(QStringLiteral("total_deletions")).toInt() > 0);

    // 2) recalculate_excel_formulas (eval + targeted cell edit recalc)
    const QString xlsxIn = tmp.filePath(QStringLiteral("calc.xlsx"));
    const QString xlsxOut = tmp.filePath(QStringLiteral("calc_edited.xlsx"));
    const QString sheetXml = QStringLiteral(
        "<row r=\"1\"><c r=\"A1\" t=\"inlineStr\"><is><t>Item</t></is></c><c r=\"B1\" t=\"inlineStr\"><is><t>Val</t></is></c></row>"
        "<row r=\"2\"><c r=\"A2\" t=\"inlineStr\"><is><t>X</t></is></c><c r=\"B2\"><v>10</v></c></row>"
        "<row r=\"3\"><c r=\"A3\" t=\"inlineStr\"><is><t>Y</t></is></c><c r=\"B3\"><v>20</v></c></row>"
        "<row r=\"4\"><c r=\"A4\" t=\"inlineStr\"><is><t>Sum</t></is></c><c r=\"B4\"><f>SUM(B2:B3)</f><v>30</v></c></row>");
    QVERIFY2(AiTestFixtures::writeMinimalXlsx(xlsxIn, QStringLiteral("Spec"), sheetXml, &err), qPrintable(err));

    const QJsonObject evalResp = svc.executeTool(
        QStringLiteral("recalculate_excel_formulas"),
        QJsonObject{{QStringLiteral("file_path"), xlsxIn}},
        roCtx);
    QVERIFY2(evalResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(evalResp).toJson(QJsonDocument::Compact))));
    const QJsonObject cells = evalResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("cells")).toObject();
    QVERIFY(!cells.isEmpty());

    const QJsonObject editResp = svc.executeTool(
        QStringLiteral("recalculate_excel_formulas"),
        QJsonObject{
            {QStringLiteral("file_path"), xlsxIn},
            {QStringLiteral("output_path"), xlsxOut},
            {QStringLiteral("edits"), QJsonArray{QJsonObject{
                {QStringLiteral("sheet_name"), QStringLiteral("Spec")},
                {QStringLiteral("cell_ref"), QStringLiteral("B2")},
                {QStringLiteral("number_value"), 50.0}
            }}}
        },
        trusted);
    QVERIFY2(editResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(editResp).toJson(QJsonDocument::Compact))));
    QVERIFY(QFileInfo::exists(xlsxOut));
    const QJsonObject editAfterCells = editResp.value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("after_eval")).toObject()
        .value(QStringLiteral("cells")).toObject();
    bool saw70 = false;
    for (auto it = editAfterCells.constBegin(); it != editAfterCells.constEnd(); ++it) {
        const QJsonObject cObj = it.value().toObject().value(QStringLiteral("computed")).toObject();
        if (qAbs(cObj.value(QStringLiteral("number")).toDouble() - 70.0) < 1e-6) saw70 = true;
    }
    QVERIFY(saw70);

    // 3) read_pdf_pages on synthetic 2-page PDF
    auto writeTextTwoPagePdf = [&](const QString &pdfPath) -> bool {
        QList<QByteArray> objects(6);
        const QByteArray s1("BT /F1 12 Tf 72 720 Td (Page 1 alpha) Tj ET\n");
        const QByteArray s2("BT /F1 12 Tf 72 720 Td (Page 2 beta) Tj ET\n");
        objects[0] = "<< /Type /Catalog /Pages 2 0 R >>";
        objects[1] = "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>";
        objects[2] = "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >> /Contents 5 0 R >>";
        objects[3] = "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >> /Contents 6 0 R >>";
        objects[4] = QByteArray("<< /Length ") + QByteArray::number(s1.size()) + " >>\nstream\n" + s1 + "\nendstream";
        objects[5] = QByteArray("<< /Length ") + QByteArray::number(s2.size()) + " >>\nstream\n" + s2 + "\nendstream";
        QByteArray pdf("%PDF-1.4\n");
        QList<qint64> offs{0};
        for (int i = 0; i < 6; ++i) {
            offs << pdf.size();
            pdf.append(QByteArray::number(i + 1) + " 0 obj\n" + objects.at(i) + "\nendobj\n");
        }
        const qint64 xref = pdf.size();
        pdf.append("xref\n0 7\n0000000000 65535 f \n");
        for (int i = 1; i < offs.size(); ++i) pdf.append(QStringLiteral("%1 00000 n \n").arg(offs.at(i), 10, 10, QLatin1Char('0')).toLatin1());
        pdf.append("trailer\n<< /Size 7 /Root 1 0 R >>\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n");
        QFile f(pdfPath);
        if (!f.open(QIODevice::WriteOnly)) return false;
        f.write(pdf);
        return true;
    };
    const QString samplePdf = tmp.filePath(QStringLiteral("sample2p.pdf"));
    QVERIFY(writeTextTwoPagePdf(samplePdf));

    const QJsonObject pdfResp = svc.executeTool(
        QStringLiteral("read_pdf_pages"),
        QJsonObject{{QStringLiteral("file_path"), samplePdf},
                    {QStringLiteral("page_range"), QStringLiteral("1-2")},
                    {QStringLiteral("enable_ocr"), false}},
        roCtx);
    QVERIFY2(pdfResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(pdfResp).toJson(QJsonDocument::Compact))));
    const QJsonObject pdfRes = pdfResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(pdfRes.value(QStringLiteral("total_pages")).toInt(), 2);
    QCOMPARE(pdfRes.value(QStringLiteral("pages")).toArray().size(), 2);

    // 4) assemble_volume_release via AiAgentService
    const QString deniedVol = svc.executeTool(
        QStringLiteral("assemble_volume_release"),
        QJsonObject{{QStringLiteral("volume_code"), QStringLiteral("KZH-1")},
                    {QStringLiteral("project_name"), QStringLiteral("TestProj")},
                    {QStringLiteral("output_dir"), tmp.filePath(QStringLiteral("vol_ro"))},
                    {QStringLiteral("volume_base_name"), QStringLiteral("vol")}},
        roCtx).value(QStringLiteral("error")).toString();
    QVERIFY(!deniedVol.isEmpty());

    const QString volOutDir = tmp.filePath(QStringLiteral("volume_out"));
    const QJsonObject volResp = svc.executeTool(
        QStringLiteral("assemble_volume_release"),
        QJsonObject{
            {QStringLiteral("volume_code"), QStringLiteral("КЖ-01")},
            {QStringLiteral("project_name"), QStringLiteral("Тестовый том APP05")},
            {QStringLiteral("output_dir"), volOutDir},
            {QStringLiteral("volume_base_name"), QStringLiteral("tom_kzh")},
            {QStringLiteral("entries"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("artifact_id"), QStringLiteral("sheet_pdf")},
                    {QStringLiteral("kind"), QStringLiteral("pdf")},
                    {QStringLiteral("section_code"), QStringLiteral("КЖ")},
                    {QStringLiteral("title"), QStringLiteral("ЛистPdf")},
                    {QStringLiteral("source_path"), samplePdf}
                }
            }}
        },
        trusted);
    QVERIFY2(volResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(volResp).toJson(QJsonDocument::Compact))));
    const QJsonObject volRes = volResp.value(QStringLiteral("result")).toObject();
    QVERIFY(QFileInfo::exists(volRes.value(QStringLiteral("volume_pdf_path")).toString()));
    QVERIFY(QFileInfo::exists(volRes.value(QStringLiteral("manifest_json_path")).toString()));
    QVERIFY(volRes.value(QStringLiteral("total_pages")).toInt() >= 2);
}

void tst_AiTestFixtures::testApp06DynamicSnapsF02RevisionXclipAndEllipticIntervals()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dwgPath = tmp.filePath(QStringLiteral("app06_snaps.dwg"));

    AiAgentService svc;
    const AiToolExecutionContext trusted = AiToolExecutionContext::makeTrustedProgrammatic();
    const QJsonObject built = svc.executeTool(QStringLiteral("build_dwg_drawing"), QJsonObject{
        {QStringLiteral("output_path"), dwgPath},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("blocks"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("ELL_BLK")},
                {QStringLiteral("entities"), QJsonArray{
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("circle")}, {QStringLiteral("center"), QJsonArray{0.0, 0.0}}, {QStringLiteral("radius"), 1.0}}
                }}
            }
        }},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("L_BASE")}, {QStringLiteral("p1"), QJsonArray{0.0, 0.0}}, {QStringLiteral("p2"), QJsonArray{3.0, 4.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("L_CROSS")}, {QStringLiteral("p1"), QJsonArray{1.5, -1.0}}, {QStringLiteral("p2"), QJsonArray{1.5, 2.1}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("insert")}, {QStringLiteral("name"), QStringLiteral("ELL_BLK")}, {QStringLiteral("layer"), QStringLiteral("L_HIDE")}, {QStringLiteral("pos"), QJsonArray{20.0, 0.0}}, {QStringLiteral("x_scale"), 10.0}, {QStringLiteral("y_scale"), 5.0}}
        }}
    }, trusted);
    QVERIFY2(built.value(QStringLiteral("ok")).toBool(),
             qPrintable(QJsonDocument(built).toJson(QJsonDocument::Compact)));

    // 1. query_dwg_spatial mode='snaps' (nearest + perpendicular on (0,0)->(3,4) from (0,5))
    const QJsonObject snapResp = svc.executeTool(QStringLiteral("query_dwg_spatial"), QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("mode"), QStringLiteral("snaps")},
        {QStringLiteral("layout"), QStringLiteral("Model")},
        {QStringLiteral("center"), QJsonArray{0.0, 5.0}},
        {QStringLiteral("radius"), 3.1},
        {QStringLiteral("kinds"), QJsonArray{QStringLiteral("nearest"), QStringLiteral("perpendicular")}}
    }, trusted);
    QVERIFY2(snapResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QJsonDocument(snapResp).toJson(QJsonDocument::Compact)));
    const QJsonObject sr = snapResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(sr.value(QStringLiteral("complete")).toBool(), true);
    const QString docSha = sr.value(QStringLiteral("document_sha256")).toString();
    QCOMPARE(docSha.size(), 64);
    const QJsonArray cands = sr.value(QStringLiteral("candidates")).toArray();
    QCOMPARE(cands.size(), 2);
    const QJsonArray pt0 = cands.first().toObject().value(QStringLiteral("point")).toArray();
    QVERIFY(qAbs(pt0.at(0).toDouble() - 2.4) < 1e-4 && qAbs(pt0.at(1).toDouble() - 3.2) < 1e-4);
    QCOMPARE(cands.first().toObject().value(QStringLiteral("locator")).toObject()
                 .value(QStringLiteral("document_ref")).toObject().value(QStringLiteral("sha256")).toString(),
             docSha);

    // 2. Stale F02 revision guard rejects mismatched expected_sha256
    const QJsonObject staleResp = svc.executeTool(QStringLiteral("query_dwg_spatial"), QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("mode"), QStringLiteral("snaps")},
        {QStringLiteral("center"), QJsonArray{0.0, 5.0}},
        {QStringLiteral("radius"), 4.0},
        {QStringLiteral("expected_sha256"), QString(64, QLatin1Char('a'))}
    }, trusted);
    QCOMPARE(staleResp.value(QStringLiteral("ok")).toBool(), false);
    QVERIFY(staleResp.value(QStringLiteral("error")).toString().contains(QStringLiteral("stale_revision")));

    // 3. Elliptic intervals in query_dwg_spatial
    const QJsonObject ellResp = svc.executeTool(QStringLiteral("query_dwg_spatial"), QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("types"), QJsonArray{QStringLiteral("CIRCLE")}},
        {QStringLiteral("center"), QJsonArray{20.0, 0.0}},
        {QStringLiteral("radius"), 12.0}
    }, trusted);
    QVERIFY2(ellResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QJsonDocument(ellResp).toJson(QJsonDocument::Compact)));
    const QJsonArray ellItems = ellResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("items")).toArray();
    QCOMPARE(ellItems.size(), 1);
    QVERIFY(!ellItems.first().toObject().value(QStringLiteral("visible_elliptic_intervals")).toArray().isEmpty());

    // 4. Interactive scene honors hidden_layers and emits F05 snap completeness
    const QJsonObject sceneResp = AiDwgEngine::renderDwgInteractiveScene(QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("output_dir"), tmp.filePath(QStringLiteral("scene_out"))},
        {QStringLiteral("hidden_layers"), QJsonArray{QStringLiteral("L_HIDE")}},
        {QStringLiteral("max_snap_points"), 2}
    });
    QVERIFY2(sceneResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QJsonDocument(sceneResp).toJson(QJsonDocument::Compact)));
    const QJsonObject scObj = sceneResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(scObj.value(QStringLiteral("document_sha256")).toString(), docSha);
    QCOMPARE(scObj.value(QStringLiteral("snap_points_truncated")).toBool(), true);
    QVERIFY(scObj.value(QStringLiteral("snap_points_total")).toInt() > 2);
}

void tst_AiTestFixtures::testW1DeliveryFileBoundaryInputDirAndStylePaths()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString allowedRoot = tmp.filePath(QStringLiteral("allowed_root"));
    const QString inputDir = allowedRoot + QStringLiteral("/input_dir");
    const QString subDir = inputDir + QStringLiteral("/sub");
    const QString stylesDir = allowedRoot + QStringLiteral("/styles");
    const QString outDir = tmp.filePath(QStringLiteral("workspace_out"));
    const QString outsideRoot = tmp.filePath(QStringLiteral("outside_root"));
    QVERIFY(QDir().mkpath(subDir));
    QVERIFY(QDir().mkpath(stylesDir));
    QVERIFY(QDir().mkpath(outDir));
    QVERIFY(QDir().mkpath(outsideRoot));

    auto writeTiny = [](const QString &p, const QByteArray &data) {
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        return f.write(data) == data.size();
    };
    QVERIFY(writeTiny(subDir + QStringLiteral("/a.dwg"), QByteArray("AC1032dummy")));
    QVERIFY(writeTiny(stylesDir + QStringLiteral("/s.ctb"), QByteArray("ctb")));
    QVERIFY(writeTiny(outsideRoot + QStringLiteral("/secret.dwg"), QByteArray("AC1032secret")));
    QVERIFY(writeTiny(outsideRoot + QStringLiteral("/ext.ctb"), QByteArray("ext")));

    AiFileBoundaryContext bc;
    bc.enforceBoundaries = true;
    bc.blockNetworkPaths = true;
    bc.allowTempReads = false;
    bc.allowTempWrites = false;
    bc.allowedReadRoots = {allowedRoot};
    bc.allowedWriteRoots = {outDir};
    bc.workspaceOutputRoot = outDir;
    bc.allowOverwriteExisting = true;

    // 1. Clean input_dir & style_search_paths inside allowed root pass (non-recursive and recursive)
    {
        const QJsonObject args{
            {QStringLiteral("input_dir"), inputDir},
            {QStringLiteral("recursive"), true},
            {QStringLiteral("style_search_paths"), QJsonArray{stylesDir}},
            {QStringLiteral("output_pdf"), outDir + QStringLiteral("/album.pdf")}
        };
        const auto res = AiFileBoundaryPolicy::validate(QStringLiteral("publish_dwg_album"), args, bc);
        QVERIFY2(res.allowed, qPrintable(res.denialReason));
    }

    // 2. input_dir outside allowed root, traversal, and UNC blocked
    {
        const auto rOut = AiFileBoundaryPolicy::validate(QStringLiteral("publish_dwg_album"), QJsonObject{
            {QStringLiteral("input_dir"), outsideRoot},
            {QStringLiteral("output_pdf"), outDir + QStringLiteral("/album.pdf")}
        }, bc);
        QVERIFY(!rOut.allowed);
        QCOMPARE(rOut.denialCode, QStringLiteral("read_path_outside_boundary"));
        QCOMPARE(rOut.offendingField, QStringLiteral("input_dir"));

        const auto rTrav = AiFileBoundaryPolicy::validate(QStringLiteral("publish_dwg_album"), QJsonObject{
            {QStringLiteral("input_dir"), allowedRoot + QStringLiteral("/../outside_root")},
            {QStringLiteral("output_pdf"), outDir + QStringLiteral("/album.pdf")}
        }, bc);
        QVERIFY(!rTrav.allowed);

        const auto rUnc = AiFileBoundaryPolicy::validate(QStringLiteral("publish_dwg_album"), QJsonObject{
            {QStringLiteral("input_dir"), QStringLiteral("\\\\fileserver\\share\\drawings")},
            {QStringLiteral("output_pdf"), outDir + QStringLiteral("/album.pdf")}
        }, bc);
        QVERIFY(!rUnc.allowed);
        QCOMPARE(rUnc.denialCode, QStringLiteral("network_path_forbidden"));
    }

    // 3. style_search_paths with disallowed element and drawings[].plot_style_path outside root
    {
        const auto rStyle = AiFileBoundaryPolicy::validate(QStringLiteral("publish_dwg_album"), QJsonObject{
            {QStringLiteral("input_dir"), inputDir},
            {QStringLiteral("style_search_paths"), QJsonArray{stylesDir, outsideRoot}},
            {QStringLiteral("output_pdf"), outDir + QStringLiteral("/album.pdf")}
        }, bc);
        QVERIFY(!rStyle.allowed);
        QCOMPARE(rStyle.denialCode, QStringLiteral("read_path_outside_boundary"));
        QCOMPARE(rStyle.offendingField, QStringLiteral("style_search_paths[1]"));

        const auto rPlotStyle = AiFileBoundaryPolicy::validate(QStringLiteral("publish_dwg_album"), QJsonObject{
            {QStringLiteral("drawings"), QJsonArray{QJsonObject{
                {QStringLiteral("file_path"), subDir + QStringLiteral("/a.dwg")},
                {QStringLiteral("plot_style_path"), outsideRoot + QStringLiteral("/ext.ctb")}
            }}},
            {QStringLiteral("output_pdf"), outDir + QStringLiteral("/album.pdf")}
        }, bc);
        QVERIFY(!rPlotStyle.allowed);
        QCOMPARE(rPlotStyle.offendingField, QStringLiteral("drawings[0].plot_style_path"));
    }

#ifdef Q_OS_WIN
    // 4. Nested NTFS junction escaping allowed root inside recursive input_dir must be caught
    {
        const QString juncPath = subDir + QStringLiteral("/escape_link");
        QProcess mk;
        mk.start(QStringLiteral("cmd.exe"), {
            QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
            QDir::toNativeSeparators(juncPath), QDir::toNativeSeparators(outsideRoot)
        });
        QVERIFY(mk.waitForFinished(5000));
        if (mk.exitCode() == 0 && QFileInfo::exists(juncPath)) {
            const auto rRec = AiFileBoundaryPolicy::validate(QStringLiteral("publish_dwg_album"), QJsonObject{
                {QStringLiteral("input_dir"), inputDir},
                {QStringLiteral("recursive"), true},
                {QStringLiteral("output_pdf"), outDir + QStringLiteral("/album.pdf")}
            }, bc);
            QVERIFY(!rRec.allowed);
            QCOMPARE(rRec.denialCode, QStringLiteral("read_path_outside_boundary"));
            QVERIFY(rRec.offendingField.startsWith(QStringLiteral("input_dir/")));
            // Remove junction cleanly without touching outsideRoot
            QProcess rm;
            rm.start(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("rmdir"), QDir::toNativeSeparators(juncPath)});
            rm.waitForFinished(5000);
        }
    }
#endif

    // 5. Cancellation stops boundary check
    {
        std::atomic_bool cancelled{true};
        AiToolCancelScope scope(&cancelled);
        const auto rCancel = AiFileBoundaryPolicy::validate(QStringLiteral("publish_dwg_album"), QJsonObject{
            {QStringLiteral("input_dir"), inputDir},
            {QStringLiteral("output_pdf"), outDir + QStringLiteral("/album.pdf")}
        }, bc);
        QVERIFY(!rCancel.allowed);
        QVERIFY(rCancel.cancelled);
        QCOMPARE(rCancel.denialCode, QStringLiteral("cancelled"));
    }
}

QTEST_MAIN(tst_AiTestFixtures)
#include "tst_AiTestFixtures.moc"
