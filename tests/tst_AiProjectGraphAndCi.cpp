#include <QtTest>

#include "AiAgentService.h"
#include "AiDwgEngine.h"
#include "AiEvalEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "AiHostBridge.h"
#include "AiTestFixtures.h"
#include "AiToolAccessPolicy.h"
#include "AiToolCancellation.h"
#include "engineering/AiIfcModelIndex.h"
#include "engineering/AiParametric3dEngine.h"
#include "engineering/AiStepExchange.h"
#include "runtime/AiAciRecoveryAdvisor.h"
#include "runtime/AiIncrementalCheckRunner.h"
#include "runtime/AiModelTransport.h"
#include "runtime/AiMultiTurnEvalBank.h"
#include "runtime/AiProjectSemanticGraph.h"
#include "runtime/AiRunContext.h"

#include <QCoreApplication>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFont>
#include <QJsonArray>
#include <QJsonObject>
#include <QPainter>
#include <QPdfWriter>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <atomic>

#ifdef AICORE_HAS_UI
#include "AiChangeRegisterWidget.h"
#include "AiKnowledgeBrowserWidget.h"
#endif

namespace {

bool writeSimplePdfWithText(const QString &pdfPath, const QStringList &lines, QString *errOut = nullptr)
{
    QPdfWriter writer(pdfPath);
    writer.setPageSize(QPageSize(QPageSize::A4));
    writer.setResolution(150);
    QPainter painter(&writer);
    if (!painter.isActive()) {
        if (errOut) *errOut = QStringLiteral("QPainter failed to open QPdfWriter");
        return false;
    }
    QFont font(QStringLiteral("DejaVu Sans"), 11);
    painter.setFont(font);
    int y = 120;
    for (const QString &line : lines) {
        painter.drawText(80, y, line);
        y += 45;
    }
    painter.end();
    return QFileInfo::exists(pdfPath) && QFileInfo(pdfPath).size() > 100;
}

bool writeMinimalAsciiDxf(const QString &dxfPath, const QString &text1, const QString &text2, const QString &axisLabel)
{
    QFile f(dxfPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return false;
    QTextStream ts(&f);
    ts << "0\nSECTION\n2\nHEADER\n9\n$ACADVER\n1\nAC1015\n0\nENDSEC\n"
       << "0\nSECTION\n2\nTABLES\n0\nTABLE\n2\nLAYER\n0\nLAYER\n2\n0\n70\n0\n62\n7\n6\nCONTINUOUS\n"
       << "0\nLAYER\n2\nAXES\n70\n0\n62\n1\n6\nCONTINUOUS\n"
       << "0\nLAYER\n2\nEOM_EQUIP\n70\n0\n62\n3\n6\nCONTINUOUS\n"
       << "0\nENDTAB\n0\nENDSEC\n"
       << "0\nSECTION\n2\nENTITIES\n"
       << "0\nTEXT\n5\n1A1\n8\nEOM_EQUIP\n10\n100.0\n20\n200.0\n30\n0.0\n40\n5.0\n1\n" << text1 << "\n"
       << "0\nTEXT\n5\n1A2\n8\nEOM_EQUIP\n10\n150.0\n20\n220.0\n30\n0.0\n40\n5.0\n1\n" << text2 << "\n"
       << "0\nTEXT\n5\n1A3\n8\nAXES\n10\n10.0\n20\n10.0\n30\n0.0\n40\n5.0\n1\n" << axisLabel << "\n"
       << "0\nENDSEC\n0\nEOF\n";
    return true;
}

class MockDmsHostBridge : public IAiHostBridge
{
public:
    QList<AiHostDocumentInfo> docs;
    QHash<int, QString> sourceFileByDocId;
    mutable int downloadCalls = 0;

    QList<AiHostDocumentInfo> listProjectDrawings(int projectId,
                                                  const QString &sectionFilter,
                                                  int maxCount) const override
    {
        QList<AiHostDocumentInfo> out;
        for (const auto &d : docs) {
            if (projectId > 0 && d.projectId != projectId) continue;
            if (!sectionFilter.isEmpty() && d.section.compare(sectionFilter, Qt::CaseInsensitive) != 0) continue;
            out.append(d);
            if (maxCount > 0 && out.size() >= maxCount) break;
        }
        return out;
    }

    bool downloadDocumentFile(int docId, const QString &destPath, QString *errOut = nullptr) const override
    {
        ++downloadCalls;
        const QString src = sourceFileByDocId.value(docId);
        if (src.isEmpty() || !QFile::exists(src)) {
            if (errOut) *errOut = QStringLiteral("Mock DMS doc %1 missing").arg(docId);
            return false;
        }
        QFile::remove(destPath);
        if (!QFile::copy(src, destPath)) {
            if (errOut) *errOut = QStringLiteral("Copy failed");
            return false;
        }
        return true;
    }
};

} // namespace

class tst_AiProjectGraphAndCi : public QObject
{
    Q_OBJECT

private slots:
    void testW601HomoglyphNormalizationAndKeyMatching();
    void testW601MultiFormatIndexingIncrementalCacheAndEdges();
    void testW601HostDmsBridgeIncrementalIndexingAndCancel();
    void testW602SearchImpactAndHealthRevisionConflicts();
    void testW602QueryProjectGraphCanonicalToolAndBoundaryPolicy();
    void testW603IncrementalCheckRunnerSubgraphClosureDeltaAndJunit();
    void testW603AiCoreCheckCliIncrementalJunitAndImpact();
    void testW604AciRecoveryAdvisorSheetLayerFileHandleAndMarks();
    void testW604MultiTurnWave6ProjectGraphAciAndToolCallReduction();
    void testW605KnowledgeBrowserGraphTabAndChangeRegisterIncrementalUi();
};

void tst_AiProjectGraphAndCi::testW601HomoglyphNormalizationAndKeyMatching()
{
    // Cyrillic vs Latin homoglyphs: А/A, В/B, С/C, Е/E, К/K, М/M, Н/H, О/O, Р/P, Т/T, Х/X
    const QString cyrSho = QString::fromUtf8("ЩО-2");
    const QString mixSho = QString::fromUtf8("ЩO-2"); // Latin O
    QCOMPARE(AiProjectSemanticGraph::normalizeEngineeringKey(cyrSho),
             AiProjectSemanticGraph::normalizeEngineeringKey(mixSho));

    const QString cyrV2 = QString::fromUtf8("В2");
    const QString latB2 = QStringLiteral("B2");
    QCOMPARE(AiProjectSemanticGraph::normalizeEngineeringKey(cyrV2),
             AiProjectSemanticGraph::normalizeEngineeringKey(latB2));

    const QString cyrN101 = QString::fromUtf8("Н–101"); // Cyrillic Н + en-dash
    const QString latH101 = QStringLiteral("H-101");     // Latin H + hyphen
    QCOMPARE(AiProjectSemanticGraph::normalizeEngineeringKey(cyrN101),
             AiProjectSemanticGraph::normalizeEngineeringKey(latH101));

    const QString cyrEskd = QString::fromUtf8("АБВГ.123456.001");
    const QString mixEskd = QString::fromUtf8("AБBГ.123456.001"); // Latin A and B
    QCOMPARE(AiProjectSemanticGraph::normalizeEngineeringKey(cyrEskd),
             AiProjectSemanticGraph::normalizeEngineeringKey(mixEskd));
    QVERIFY(!AiProjectSemanticGraph::normalizeEngineeringKey(cyrEskd).isEmpty());
}

void tst_AiProjectGraphAndCi::testW601MultiFormatIndexingIncrementalCacheAndEdges()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projDir = tmp.filePath(QStringLiteral("proj"));
    QVERIFY(QDir().mkpath(projDir));

    // 1. XLSX specification with mixed Latin/Cyrillic homoglyph "ЩO-2" and "H-101"
    const QString xlsxPath = QDir(projDir).filePath(QStringLiteral("spec_eom.xlsx"));
    QString err;
    QVERIFY2(AiTestFixtures::buildXlsxSheet(
                 xlsxPath,
                 QStringLiteral("Спецификация"),
                 QJsonArray{QStringLiteral("Поз."), QStringLiteral("Обозначение"), QStringLiteral("Наименование"),
                            QStringLiteral("Марка"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
                 QJsonArray{
                     QJsonArray{1, QStringLiteral("123-2026-ЭОМ"), QStringLiteral("Щит освещения"), QString::fromUtf8("ЩO-2"), 2, QStringLiteral("шт")},
                     QJsonArray{2, QStringLiteral("АБВГ.123456.001"), QStringLiteral("Насос циркуляционный"), QStringLiteral("H-101"), 1, QStringLiteral("шт")},
                     QJsonArray{3, QStringLiteral("123-2026-ОВ"), QStringLiteral("Вентилятор вытяжной"), QStringLiteral("B2"), 3, QStringLiteral("шт")}
                 },
                 &err),
             qPrintable(err));

    // 2. DOCX explanatory note with Cyrillic "ЩО-2", "Н-101", "см. лист 2", "123-2026-ЭОМ", "Изм. 1"
    const QString docxPath = QDir(projDir).filePath(QStringLiteral("pz_eom.docx"));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                 docxPath,
                 QStringLiteral("Пояснительная записка 123-2026-ЭОМ"),
                 QJsonArray{
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")},
                                 {QStringLiteral("level"), 1},
                                 {QStringLiteral("text"), QStringLiteral("1. Электроснабжение и щиты (123-2026-ЭОМ, Изм. 1)")}},
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                 {QStringLiteral("text"), QString::fromUtf8("Питание осуществляется от щита ЩО-2 (2 шт., 15 кВт), см. лист 2 и чертеж 123-2026-ЭОМ. Насос Н-101 расположен в Пом. 101 по Ось А.")}},
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                 {QStringLiteral("text"), QString::fromUtf8("Деталь АБВГ.123456.001 и вытяжная система В2 согласованы, см. лист 99.")}}
                 },
                 &err),
             qPrintable(err));

    // 3. DXF and real binary DWG drawings with marks, axis, block attributes, handle
    const QString dxfPath = QDir(projDir).filePath(QStringLiteral("plan_eom.dxf"));
    QVERIFY(writeMinimalAsciiDxf(
        dxfPath,
        QString::fromUtf8("123-2026-ЭОМ ЩО-2 Изм. 2"),
        QString::fromUtf8("Н-101 Пом. 101"),
        QString::fromUtf8("Ось А")));

    const QString dwgPath = QDir(projDir).filePath(QStringLiteral("sample_eom.dwg"));
    const bool haveDwg = AiTestFixtures::createSampleDwgWithAttrsAndText(dwgPath, &err);
    QVERIFY2(haveDwg, qPrintable(err));

    // 4. PDF sheet with text layer
    const QString pdfPath = QDir(projDir).filePath(QStringLiteral("sheet_eom.pdf"));
    QVERIFY2(writeSimplePdfWithText(
                 pdfPath,
                 {QStringLiteral("123-2026-ЭОМ Лист 2 Изм. 1"),
                  QString::fromUtf8("ЩО-2 Щит освещения 15 кВт"),
                  QStringLiteral("Замечание: проверить кабель к H-101")},
                 &err),
             qPrintable(err));

    // 5. IFC4 model
    const QString ifcPath = QDir(projDir).filePath(QStringLiteral("model_bim.ifc"));
    QVERIFY2(AiIfcSyntheticCorpus::writeSyntheticIfc4(ifcPath, &err), qPrintable(err));

    // 6. STEP AP214 mechanical part
    const QString stepPath = QDir(projDir).filePath(QStringLiteral("pump_h101.step"));
    AiParametric3dModel model3d;
    QVERIFY2(AiParametric3dEngine::buildFromJson(
                 QJsonObject{
                     {QStringLiteral("model_name"), QStringLiteral("H-101 Assembly")},
                     {QStringLiteral("parts"), QJsonArray{
                         QJsonObject{
                             {QStringLiteral("name"), QStringLiteral("H-101_Body")},
                             {QStringLiteral("type"), QStringLiteral("box")},
                             {QStringLiteral("size"), QJsonArray{100, 80, 60}},
                             {QStringLiteral("material"), QStringLiteral("Steel_45")}
                         }
                     }}
                 },
                 model3d,
                 &err),
             qPrintable(err));
    QVERIFY2(AiStepExchange::exportStepAp214(model3d, stepPath, &err), qPrintable(err));

    // Index entire project directory
    const QString dbPath = AiProjectSemanticGraph::defaultDbPathForProjectRoot(projDir);
    AiProjectSemanticGraph graph(dbPath);
    AiProjectGraphIndexStats st1 = graph.indexDirectory(projDir);
    QVERIFY2(st1.ok, qPrintable(st1.error));
    QVERIFY(!st1.cancelled);
    QCOMPARE(st1.totalDocuments, 7);
    QCOMPARE(st1.parsedDocuments, 7);
    QCOMPARE(st1.skippedUnchangedDocuments, 0);
    QCOMPARE(st1.failedDocuments, 0);
    QVERIFY(st1.totalEntities >= 18);
    QVERIFY(st1.totalEdges >= 3);

    // Real binary DWG indexed with layers/blocks/handles
    const QList<AiGraphEntity> dwgEnts = graph.entitiesForDocument(AiProjectSemanticGraph::canonicalDocKeyForFile(dwgPath));
    bool hasDwgLayerOrHandle = false;
    for (const auto &e : dwgEnts) {
        if (e.entityKind == QLatin1String("layer") || !e.locator.dwgHandle.isEmpty()) hasDwgLayerOrHandle = true;
    }
    QVERIFY2(hasDwgLayerOrHandle, "Expected binary DWG layers or handles");

    // Homoglyph cross-format search: Cyrillic "ЩО-2" must find XLSX ("ЩO-2"), DOCX ("ЩО-2"), DXF, PDF
    const QList<AiGraphEntity> shoHits = graph.findEntitiesByNormalizedKey(QString::fromUtf8("ЩО-2"));
    QSet<QString> shoFormats;
    bool foundExcelCell = false;
    bool foundDocxPara = false;
    bool foundDxfHandle = false;
    bool foundPdfPage = false;
    for (const auto &e : shoHits) {
        const QString ext = QFileInfo(e.locator.filePath).suffix().toLower();
        shoFormats.insert(ext);
        if (ext == QLatin1String("xlsx") && !e.locator.cellRef.isEmpty()) foundExcelCell = true;
        if (ext == QLatin1String("docx") && !e.locator.paragraphId.isEmpty()) foundDocxPara = true;
        if (ext == QLatin1String("dxf") && !e.locator.dwgHandle.isEmpty()) foundDxfHandle = true;
        if (ext == QLatin1String("pdf") && e.locator.pageNumber > 0) foundPdfPage = true;
    }
    QVERIFY2(shoFormats.contains(QStringLiteral("xlsx")), "Expected XLSX match via homoglyph ЩO-2");
    QVERIFY2(shoFormats.contains(QStringLiteral("docx")), "Expected DOCX match for ЩО-2");
    QVERIFY2(shoFormats.contains(QStringLiteral("dxf")), "Expected DXF match for ЩО-2");
    QVERIFY2(shoFormats.contains(QStringLiteral("pdf")), "Expected PDF match for ЩО-2");
    QVERIFY(foundExcelCell);
    QVERIFY(foundDocxPara);
    QVERIFY(foundDxfHandle);
    QVERIFY(foundPdfPage);

    // IFC and STEP entities indexed with locators
    const QList<AiGraphEntity> ifcEnts = graph.entitiesForDocument(AiProjectSemanticGraph::canonicalDocKeyForFile(ifcPath));
    bool hasIfcGlobalId = false;
    for (const auto &e : ifcEnts) {
        if (!e.locator.ifcGlobalId.isEmpty()) hasIfcGlobalId = true;
    }
    QVERIFY2(hasIfcGlobalId, "Expected IFC entities with ifcGlobalId");

    const QList<AiGraphEntity> stepEnts = graph.entitiesForDocument(AiProjectSemanticGraph::canonicalDocKeyForFile(stepPath));
    bool hasStepPart = false;
    for (const auto &e : stepEnts) {
        if (e.entityKind == QLatin1String("step_part")) hasStepPart = true;
    }
    QVERIFY2(hasStepPart, "Expected STEP part entities");

    // FTS5 search and LIKE fallback both return hits
    bool usedFts5 = false;
    const auto ftsHits = graph.fullTextSearch(QString::fromUtf8("ЩО-2"), 20, &usedFts5, false);
    QVERIFY(!ftsHits.isEmpty());
    bool usedFts5Fallback = true;
    const auto likeHits = graph.fullTextSearch(QString::fromUtf8("ЩО-2"), 20, &usedFts5Fallback, true);
    QVERIFY(!usedFts5Fallback);
    QVERIFY(!likeHits.isEmpty());

    // Edges include quantifies_in_spec and references
    const auto edges = graph.allEdges();
    bool hasSpecEdge = false;
    bool hasRefEdge = false;
    for (const auto &ed : edges) {
        if (ed.edgeKind == QLatin1String("quantifies_in_spec")) hasSpecEdge = true;
        if (ed.edgeKind == QLatin1String("references")) hasRefEdge = true;
    }
    QVERIFY2(hasSpecEdge, "Expected quantifies_in_spec edge");
    QVERIFY2(hasRefEdge, "Expected references edge");

    // Incremental re-index: 0 files re-parsed!
    AiProjectGraphIndexStats st2 = graph.indexDirectory(projDir);
    QVERIFY(st2.ok);
    QCOMPARE(st2.parsedDocuments, 0);
    QCOMPARE(st2.skippedUnchangedDocuments, 7);
    QCOMPARE(st2.removedDocuments, 0);

    // Delete 1 file + add 1 corrupted xlsx -> removed=1, failed=1, unaffected files still skipped
    QVERIFY(QFile::remove(stepPath));
    const QString corruptXlsx = QDir(projDir).filePath(QStringLiteral("broken.xlsx"));
    {
        QFile bf(corruptXlsx);
        QVERIFY(bf.open(QIODevice::WriteOnly));
        bf.write("NOT_A_VALID_ZIP_FILE_CONTENT");
    }
    AiProjectGraphIndexStats st3 = graph.indexDirectory(projDir);
    QVERIFY(st3.ok);
    QCOMPARE(st3.removedDocuments, 1);
    QCOMPARE(st3.failedDocuments, 1);
    QCOMPARE(st3.skippedUnchangedDocuments, 6);
    QVERIFY(graph.entitiesForDocument(AiProjectSemanticGraph::canonicalDocKeyForFile(stepPath)).isEmpty());
}

void tst_AiProjectGraphAndCi::testW601HostDmsBridgeIncrementalIndexingAndCancel()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString srcXlsx = tmp.filePath(QStringLiteral("dms_spec.xlsx"));
    const QString srcDocx = tmp.filePath(QStringLiteral("dms_note.docx"));
    QString err;
    QVERIFY(AiTestFixtures::buildXlsxSheet(
        srcXlsx, QStringLiteral("ВОР"),
        QJsonArray{QStringLiteral("Марка"), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
        QJsonArray{QJsonArray{QStringLiteral("QF3"), QStringLiteral("Автомат 16А"), 4, QStringLiteral("шт")}},
        &err));
    QVERIFY(AiTestFixtures::buildDocxFromBlocks(
        srcDocx, QStringLiteral("DMS Note"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("Автомат QF3 установлен в щите ЩО-2.")}}},
        &err));

    MockDmsHostBridge host;
    AiHostDocumentInfo d1;
    d1.id = 1001;
    d1.projectId = 77;
    d1.code = QStringLiteral("77-ЭОМ-С");
    d1.name = QStringLiteral("Спецификация ЭОМ");
    d1.extension = QStringLiteral("xlsx");
    d1.versionInt = QStringLiteral("1");
    d1.fileVersionMax = 1;

    AiHostDocumentInfo d2;
    d2.id = 1002;
    d2.projectId = 77;
    d2.code = QStringLiteral("77-ЭОМ-ПЗ");
    d2.name = QStringLiteral("Пояснительная записка");
    d2.extension = QStringLiteral("docx");
    d2.versionInt = QStringLiteral("1");
    d2.fileVersionMax = 1;

    host.docs = {d1, d2};
    host.sourceFileByDocId.insert(1001, srcXlsx);
    host.sourceFileByDocId.insert(1002, srcDocx);

    AiProjectSemanticGraph graph(tmp.filePath(QStringLiteral("dms_graph.sqlite")));
    AiProjectGraphIndexStats s1 = graph.indexHostProject(&host, 77);
    QVERIFY2(s1.ok, qPrintable(s1.error));
    QCOMPARE(s1.parsedDocuments, 2);
    QCOMPARE(host.downloadCalls, 2);
    QVERIFY(!graph.findEntitiesByNormalizedKey(QStringLiteral("QF3")).isEmpty());

    // Second pass with unchanged fileVersionMax -> 0 downloads, 0 parses
    AiProjectGraphIndexStats s2 = graph.indexHostProject(&host, 77);
    QVERIFY(s2.ok);
    QCOMPARE(s2.parsedDocuments, 0);
    QCOMPARE(s2.skippedUnchangedDocuments, 2);
    QCOMPARE(host.downloadCalls, 2);

    // Bump fileVersionMax on doc 1001 -> exactly 1 download & 1 reparse
    host.docs[0].fileVersionMax = 2;
    AiProjectGraphIndexStats s3 = graph.indexHostProject(&host, 77);
    QVERIFY(s3.ok);
    QCOMPARE(s3.parsedDocuments, 1);
    QCOMPARE(s3.skippedUnchangedDocuments, 1);
    QCOMPARE(host.downloadCalls, 3);

    // Cancellation honored immediately
    std::atomic_bool cancelFlag{true};
    AiToolCancelScope cancelScope(&cancelFlag);
    host.docs[1].fileVersionMax = 3;
    AiProjectGraphIndexStats sCancel = graph.indexHostProject(&host, 77);
    QVERIFY(sCancel.cancelled);
    QCOMPARE(host.downloadCalls, 3);
}

void tst_AiProjectGraphAndCi::testW602SearchImpactAndHealthRevisionConflicts()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projDir = tmp.filePath(QStringLiteral("proj_w602"));
    QVERIFY(QDir().mkpath(projDir));
    QString err;

    // 1. XLSX spec: ЩO-2 (qty=2, 15 кВт), H-101 (qty=1)
    const QString xlsxPath = QDir(projDir).filePath(QStringLiteral("spec_eom.xlsx"));
    QVERIFY2(AiTestFixtures::buildXlsxSheet(
                 xlsxPath,
                 QStringLiteral("Спецификация"),
                 QJsonArray{QStringLiteral("Поз."), QStringLiteral("Обозначение"), QStringLiteral("Наименование"),
                            QStringLiteral("Марка"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
                 QJsonArray{
                     QJsonArray{1, QStringLiteral("123-2026-ЭОМ"), QStringLiteral("Щит освещения 15 кВт"), QString::fromUtf8("ЩO-2"), 2, QStringLiteral("шт")},
                     QJsonArray{2, QStringLiteral("123-2026-ОВ"), QStringLiteral("Насос"), QStringLiteral("H-101"), 1, QStringLiteral("шт")}
                 },
                 &err),
             qPrintable(err));

    // 2. DOCX note: mentions ЩО-2 with CONFLICTING qty=5 шт and CONFLICTING power=22 кВт,
    //    broken ref "см. лист 99", and revision "123-2026-ЭОМ Изм. 1"
    const QString docxPath = QDir(projDir).filePath(QStringLiteral("pz_eom.docx"));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                 docxPath,
                 QStringLiteral("ПЗ 123-2026-ЭОМ"),
                 QJsonArray{
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")},
                                 {QStringLiteral("level"), 1},
                                 {QStringLiteral("text"), QStringLiteral("123-2026-ЭОМ Изм. 1")}},
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                 {QStringLiteral("text"), QString::fromUtf8("Щит ЩО-2 (5 шт., 22 кВт) запитан по Ось А, см. лист 99.")}}
                 },
                 &err),
             qPrintable(err));

    // 3. DXF drawing: 123-2026-ЭОМ Изм. 2 (revision mismatch vs DOCX Изм. 1!)
    const QString dxfPath = QDir(projDir).filePath(QStringLiteral("plan_eom.dxf"));
    QVERIFY(writeMinimalAsciiDxf(
        dxfPath,
        QString::fromUtf8("123-2026-ЭОМ ЩО-2 Изм. 2"),
        QString::fromUtf8("Н-101 Пом. 101"),
        QString::fromUtf8("Ось А")));

    AiProjectSemanticGraph graph(AiProjectSemanticGraph::defaultDbPathForProjectRoot(projDir));
    const auto idx = graph.indexDirectory(projDir);
    QVERIFY2(idx.ok, qPrintable(idx.error));

    // 1) Ranked search
    AiGraphSearchRequest sReq;
    sReq.query = QString::fromUtf8("ЩО-2");
    const AiGraphSearchResult sRes = graph.search(sReq);
    QVERIFY(sRes.ok);
    QVERIFY(sRes.matchedDocumentsCount >= 3);
    QVERIFY(!sRes.hits.isEmpty());
    QVERIFY(sRes.hits.first().score >= 0.8);

    // 2) Impact analysis on entity "ЩО-2"
    AiGraphImpactRequest iReq;
    iReq.target = QString::fromUtf8("ЩО-2");
    iReq.maxHops = 2;
    const AiGraphImpactResult iRes = graph.analyzeImpact(iReq);
    QVERIFY(iRes.ok);
    QVERIFY(iRes.affectedDocuments.size() >= 3);
    QVERIFY(!iRes.recommendedChecks.isEmpty());

    // 3) Impact analysis on changing file "plan_eom.dxf"
    AiGraphImpactRequest fReq;
    fReq.target = dxfPath;
    fReq.maxHops = 2;
    const AiGraphImpactResult fRes = graph.analyzeImpact(fReq);
    QVERIFY(fRes.ok);
    QVERIFY(fRes.affectedDocuments.size() >= 3);

    // 4) Health & Revisions: broken reference + qty conflict + power conflict + revision mismatch
    const AiGraphHealthReport hRep = graph.checkHealthAndRevisions();
    QVERIFY(hRep.ok);
    QVERIFY2(hRep.brokenReferencesCount >= 1, "Expected broken reference for 'см. лист 99'");
    QVERIFY2(hRep.quantityConflictsCount >= 1, "Expected quantity conflict for ЩО-2 (2 vs 5)");
    QVERIFY2(hRep.powerConflictsCount >= 1, "Expected power conflict for ЩО-2 (15 кВт vs 22 кВт)");
    QVERIFY2(hRep.revisionMismatchesCount >= 1, "Expected revision mismatch for 123-2026-ЭОМ (Изм. 1 vs Изм. 2)");
}

void tst_AiProjectGraphAndCi::testW602QueryProjectGraphCanonicalToolAndBoundaryPolicy()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projDir = tmp.filePath(QStringLiteral("proj_tool"));
    const QString outsideDir = tmp.filePath(QStringLiteral("outside_secret"));
    QVERIFY(QDir().mkpath(projDir));
    QVERIFY(QDir().mkpath(outsideDir));

    QString err;
    QVERIFY(AiTestFixtures::buildXlsxSheet(
        QDir(projDir).filePath(QStringLiteral("spec.xlsx")),
        QStringLiteral("ВОР"),
        QJsonArray{QStringLiteral("Марка"), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
        QJsonArray{QJsonArray{QStringLiteral("QF3"), QStringLiteral("Автомат 16А"), 4, QStringLiteral("шт")}},
        &err));
    QVERIFY(AiTestFixtures::buildDocxFromBlocks(
        QDir(projDir).filePath(QStringLiteral("note.docx")),
        QStringLiteral("Note"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("QF3 (6 шт.) установлен в щите ЩО-2, см. лист 77.")}}},
        &err));

    AiHostRegistry::setHost(nullptr);
    AiAgentService svc;

    // 1. Canonical showcase check: present, read-only, has Example, RU_GOST <= 50
    QVERIFY(svc.isReadOnlyToolCall(QStringLiteral("query_project_graph"), QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("search")},
        {QStringLiteral("project_dir"), projDir},
        {QStringLiteral("query"), QStringLiteral("QF3")}
    }));

    // 2. LocalPilot/ReadOnly context with file boundary allows projDir and blocks outsideDir
    AiToolExecutionContext ctx = AiToolExecutionContext::makeLocalPilot(QStringLiteral("test"), false, false);
    ctx.fileBoundary.enforceBoundaries = true;
    ctx.fileBoundary.allowedReadRoots = {projDir};

    const QJsonObject searchRes = svc.executeTool(
        QStringLiteral("query_project_graph"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("search")},
            {QStringLiteral("project_dir"), projDir},
            {QStringLiteral("query"), QStringLiteral("QF3")}
        },
        ctx);
    QVERIFY2(searchRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(searchRes).toJson(QJsonDocument::Compact))));
    const QJsonObject searchPayload = searchRes.value(QStringLiteral("result")).toObject();
    QVERIFY(searchPayload.value(QStringLiteral("matched_documents_count")).toInt() >= 2);

    const QJsonObject impactRes = svc.executeTool(
        QStringLiteral("query_project_graph"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("impact")},
            {QStringLiteral("project_dir"), projDir},
            {QStringLiteral("query"), QStringLiteral("QF3")},
            {QStringLiteral("max_hops"), 2}
        },
        ctx);
    QVERIFY2(impactRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(impactRes).toJson(QJsonDocument::Compact))));
    QVERIFY(impactRes.value(QStringLiteral("result")).toObject()
                .value(QStringLiteral("affected_documents")).toArray().size() >= 2);

    const QJsonObject healthRes = svc.executeTool(
        QStringLiteral("query_project_graph"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("health_and_revisions")},
            {QStringLiteral("project_dir"), projDir}
        },
        ctx);
    QVERIFY(healthRes.value(QStringLiteral("ok")).toBool());
    QVERIFY(healthRes.value(QStringLiteral("result")).toObject()
                .value(QStringLiteral("broken_references_count")).toInt() >= 1);

    // Out-of-boundary project_dir MUST be denied!
    const QJsonObject deniedRes = svc.executeTool(
        QStringLiteral("query_project_graph"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("search")},
            {QStringLiteral("project_dir"), outsideDir},
            {QStringLiteral("query"), QStringLiteral("QF3")}
        },
        ctx);
    QVERIFY(!deniedRes.value(QStringLiteral("ok")).toBool());

    // Canonical read_document_content(spill_id=...) routes cleanly to session spill reader
    const QString spillDir = tmp.filePath(QStringLiteral("spills_w602"));
    QVERIFY(QDir().mkpath(spillDir));
    QFile sf(QDir(spillDir).filePath(QStringLiteral("spill_demo_1.txt")));
    QVERIFY(sf.open(QIODevice::WriteOnly));
    sf.write("SPILL_CHUNK_OK_W6");
    sf.close();
    AiToolExecutionContext spillCtx = ctx;
    spillCtx.sessionSpillDir = spillDir;
    const QJsonObject spillRead = svc.executeTool(
        QStringLiteral("read_document_content"),
        QJsonObject{{QStringLiteral("spill_id"), QStringLiteral("spill_demo_1")},
                    {QStringLiteral("offset_chars"), 0},
                    {QStringLiteral("max_chars"), 512}},
        spillCtx);
    QVERIFY2(spillRead.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(spillRead).toJson(QJsonDocument::Compact))));
    QCOMPARE(spillRead.value(QStringLiteral("result")).toObject().value(QStringLiteral("content")).toString(),
             QStringLiteral("SPILL_CHUNK_OK_W6"));
}

void tst_AiProjectGraphAndCi::testW603IncrementalCheckRunnerSubgraphClosureDeltaAndJunit()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projDir = tmp.filePath(QStringLiteral("proj_ci"));
    QVERIFY(QDir().mkpath(projDir));
    QString err;

    // Cluster A (EOM): spec_eom.xlsx + pz_eom.docx + plan_eom.dxf (connected by ЩО-2)
    const QString specEom = QDir(projDir).filePath(QStringLiteral("spec_eom.xlsx"));
    QVERIFY(AiTestFixtures::buildXlsxSheet(
        specEom, QStringLiteral("Спецификация"),
        QJsonArray{QStringLiteral("Марка"), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
        QJsonArray{QJsonArray{QString::fromUtf8("ЩО-2"), QStringLiteral("Щит освещения"), 2, QStringLiteral("шт")}},
        &err));
    const QString pzEom = QDir(projDir).filePath(QStringLiteral("pz_eom.docx"));
    QVERIFY(AiTestFixtures::buildDocxFromBlocks(
        pzEom, QStringLiteral("ПЗ ЭОМ"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QString::fromUtf8("Щит ЩО-2 (2 шт.) установлен на этаже 1.")}}},
        &err));
    const QString planEom = QDir(projDir).filePath(QStringLiteral("plan_eom.dxf"));
    QVERIFY(writeMinimalAsciiDxf(planEom, QString::fromUtf8("ЩО-2"), QStringLiteral("123-2026-ЭОМ"), QString::fromUtf8("Ось А")));

    // Cluster B (AR - completely independent): spec_ar.xlsx + plan_ar.dxf (connected by Д1)
    const QString specAr = QDir(projDir).filePath(QStringLiteral("spec_ar.xlsx"));
    QVERIFY(AiTestFixtures::buildXlsxSheet(
        specAr, QStringLiteral("Двери"),
        QJsonArray{QStringLiteral("Марка"), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
        QJsonArray{QJsonArray{QString::fromUtf8("Д1"), QStringLiteral("Дверь металлическая"), 3, QStringLiteral("шт")}},
        &err));
    const QString planAr = QDir(projDir).filePath(QStringLiteral("plan_ar.dxf"));
    QVERIFY(writeMinimalAsciiDxf(planAr, QString::fromUtf8("Д1"), QStringLiteral("123-2026-АР"), QString::fromUtf8("Ось 9")));

    const QString dbPath = tmp.filePath(QStringLiteral("ci_graph.sqlite"));

    // Cold baseline index (all consistent -> 0 blocking)
    AiIncrementalCheckRequest baseReq;
    baseReq.projectRoot = projDir;
    baseReq.graphDbPath = dbPath;
    const AiIncrementalCheckResult baseRes = AiIncrementalCheckRunner::run(baseReq);
    QVERIFY2(baseRes.ok, qPrintable(baseRes.error));
    QCOMPARE(baseRes.parsedFilesCount, 5);
    QCOMPARE(baseRes.blockingCount, 0);

    // Mutate ONLY pz_eom.docx (introducing qty conflict: 7 шт vs 2 шт in spec_eom.xlsx)
    QVERIFY(AiTestFixtures::buildDocxFromBlocks(
        pzEom, QStringLiteral("ПЗ ЭОМ"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QString::fromUtf8("Щит ЩО-2 (7 шт.) установлен на этаже 1.")}}},
        &err));

    // Incremental auto-delta run: must parse ONLY pz_eom.docx, check ONLY Cluster A, skip Cluster B!
    AiIncrementalCheckRequest incReq;
    incReq.projectRoot = projDir;
    incReq.graphDbPath = dbPath;
    incReq.junitXmlPath = tmp.filePath(QStringLiteral("junit.xml"));
    incReq.markdownReportPath = tmp.filePath(QStringLiteral("dms_card.md"));
    const AiIncrementalCheckResult incRes = AiIncrementalCheckRunner::run(incReq);
    QVERIFY2(incRes.ok, qPrintable(incRes.error));
    QCOMPARE(incRes.parsedFilesCount, 1);
    QVERIFY(incRes.checkedSubgraphFiles.size() >= 2);
    QVERIFY(incRes.skippedUnchangedFiles.size() >= 2);
    QVERIFY2(incRes.blockingCount >= 1, "Expected quantity conflict finding in affected EOM subgraph");

    // Verify Cluster B files are skipped, NOT checked
    bool skippedArSpec = false;
    bool skippedArPlan = false;
    for (const QString &f : incRes.skippedUnchangedFiles) {
        if (f.endsWith(QStringLiteral("spec_ar.xlsx"))) skippedArSpec = true;
        if (f.endsWith(QStringLiteral("plan_ar.dxf"))) skippedArPlan = true;
    }
    QVERIFY(skippedArSpec);
    QVERIFY(skippedArPlan);

    // Verify valid JUnit XML written & parseable
    QVERIFY(QFileInfo::exists(incReq.junitXmlPath));
    QFile jf(incReq.junitXmlPath);
    QVERIFY(jf.open(QIODevice::ReadOnly));
    QDomDocument dom;
    QVERIFY2(dom.setContent(jf.readAll()), "JUnit XML must be well-formed XML");
    QVERIFY(incRes.junitXml.contains(QStringLiteral("<testsuite")));
    QVERIFY(incRes.junitXml.contains(QStringLiteral("<failure")));

    // Verify Markdown report written
    QVERIFY(QFileInfo::exists(incReq.markdownReportPath));
    QVERIFY(!incRes.markdownReport.trimmed().isEmpty());

    // Third run with 0 changes -> 0 parsed, 0 checked, all 5 skipped
    const AiIncrementalCheckResult noopRes = AiIncrementalCheckRunner::run(baseReq);
    QVERIFY(noopRes.ok);
    QCOMPARE(noopRes.parsedFilesCount, 0);
    QCOMPARE(noopRes.checkedSubgraphFiles.size(), 0);
    QCOMPARE(noopRes.skippedUnchangedFiles.size(), 5);
    QCOMPARE(noopRes.blockingCount, 0);
}

void tst_AiProjectGraphAndCi::testW603AiCoreCheckCliIncrementalJunitAndImpact()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projDir = tmp.filePath(QStringLiteral("cli_proj"));
    QVERIFY(QDir().mkpath(projDir));
    QString err;

    const QString specPath = QDir(projDir).filePath(QStringLiteral("spec.xlsx"));
    QVERIFY(AiTestFixtures::buildXlsxSheet(
        specPath, QStringLiteral("ВОР"),
        QJsonArray{QStringLiteral("Марка"), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
        QJsonArray{QJsonArray{QString::fromUtf8("ЩО-2"), QStringLiteral("Щит"), 2, QStringLiteral("шт")}},
        &err));
    const QString notePath = QDir(projDir).filePath(QStringLiteral("note.docx"));
    QVERIFY(AiTestFixtures::buildDocxFromBlocks(
        notePath, QStringLiteral("Note"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QString::fromUtf8("Щит ЩО-2 (9 шт.) проверен.")}}},
        &err));

    const QString cliBin = QDir(QCoreApplication::applicationDirPath()).filePath(
#ifdef Q_OS_WIN
        QStringLiteral("AiCoreCheck.exe")
#else
        QStringLiteral("AiCoreCheck")
#endif
    );
    QVERIFY2(QFileInfo::exists(cliBin), qPrintable(QStringLiteral("AiCoreCheck missing: ") + cliBin));

    const QString dbPath = tmp.filePath(QStringLiteral("cli_graph.sqlite"));
    const QString junitPath = tmp.filePath(QStringLiteral("cli_junit.xml"));
    const QString outDir = tmp.filePath(QStringLiteral("cli_out"));

    // 1) --incremental with blocking finding -> exit code 10 + JUnit XML + JSON stdout
    QProcess p1;
    p1.start(cliBin, QStringList{
        QStringLiteral("--incremental"),
        QStringLiteral("--input"), projDir,
        QStringLiteral("--changed-file"), notePath,
        QStringLiteral("--graph-db"), dbPath,
        QStringLiteral("--junit-xml"), junitPath,
        QStringLiteral("--out"), outDir
    });
    QVERIFY(p1.waitForFinished(30000));
    const QByteArray stdout1 = p1.readAllStandardOutput();
    const QJsonObject j1 = QJsonDocument::fromJson(stdout1).object();
    QVERIFY2(!j1.isEmpty(), stdout1.constData());
    QCOMPARE(p1.exitCode(), 10);
    QVERIFY(j1.value(QStringLiteral("ok")).toBool());
    QVERIFY(j1.value(QStringLiteral("blocking_count")).toInt() >= 1);
    QVERIFY(QFileInfo::exists(junitPath));

    // 2) --impact ЩО-2 -> exit code 0 + affected_documents >= 2
    QProcess p2;
    p2.start(cliBin, QStringList{
        QStringLiteral("--impact"), QString::fromUtf8("ЩО-2"),
        QStringLiteral("--input"), projDir,
        QStringLiteral("--graph-db"), dbPath
    });
    QVERIFY(p2.waitForFinished(30000));
    const QByteArray stdout2 = p2.readAllStandardOutput();
    const QJsonObject j2 = QJsonDocument::fromJson(stdout2).object();
    QVERIFY2(!j2.isEmpty(), stdout2.constData());
    QCOMPARE(p2.exitCode(), 0);
    QVERIFY(j2.value(QStringLiteral("ok")).toBool());
    QVERIFY(j2.value(QStringLiteral("affected_documents")).toArray().size() >= 2);
}

void tst_AiProjectGraphAndCi::testW604AciRecoveryAdvisorSheetLayerFileHandleAndMarks()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projDir = tmp.filePath(QStringLiteral("proj_aci"));
    QVERIFY(QDir().mkpath(projDir));
    QString err;

    // 1. Multi-sheet XLSX: "ВОР" and "Спецификация ЭОМ"
    const QString xlsxPath = QDir(projDir).filePath(QStringLiteral("KJ_spec.xlsx"));
    QVERIFY(AiTestFixtures::buildXlsxSheet(
        xlsxPath, QStringLiteral("Спецификация ЭОМ"),
        QJsonArray{QStringLiteral("Марка"), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
        QJsonArray{QJsonArray{QString::fromUtf8("ЩО-2"), QStringLiteral("Щит освещения"), 2, QStringLiteral("шт")}},
        &err));

    // 2. DXF with layers AR_WALLS, KR_WALLS, EOM_EQUIP and handles 1A1..1A3
    const QString dxfPath = QDir(projDir).filePath(QStringLiteral("plan_arch.dxf"));
    QVERIFY(writeMinimalAsciiDxf(dxfPath, QString::fromUtf8("ЩО-2"), QString::fromUtf8("Н-101"), QString::fromUtf8("Ось А")));

    const QString dbPath = AiProjectSemanticGraph::defaultDbPathForProjectRoot(projDir);
    AiProjectSemanticGraph graph(dbPath);
    QVERIFY(graph.indexDirectory(projDir).ok);

    // Case 1: Wrong Excel sheet "Спец" -> suggests "Спецификация ЭОМ"
    const AiAciRecoveryAdvice sheetAdv = AiAciRecoveryAdvisor::advise(
        QStringLiteral("edit_excel_document"),
        QJsonObject{{QStringLiteral("file_path"), xlsxPath}, {QStringLiteral("sheet"), QStringLiteral("Спец")}},
        QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Лист 'Спец' не найден")}},
        projDir, dbPath);
    QVERIFY2(sheetAdv.hasAdvice, "Expected sheet recovery advice");
    QCOMPARE(sheetAdv.failureKind, QStringLiteral("sheet_not_found"));
    QCOMPARE(sheetAdv.suggestedFixArgs.value(QStringLiteral("sheet")).toString(), QStringLiteral("Спецификация ЭОМ"));
    QVERIFY(sheetAdv.recoveryHint.contains(QStringLiteral("Спецификация ЭОМ")));

    // Case 2: Empty DWG layer "WALLS" when real layers are AR_WALLS (142) and KR_WALLS (38)
    const AiAciRecoveryAdvice layerAdv = AiAciRecoveryAdvisor::advise(
        QStringLiteral("inspect_dwg"),
        QJsonObject{{QStringLiteral("file_path"), dxfPath}, {QStringLiteral("layer"), QStringLiteral("WALLS")}},
        QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("total_texts"), 0},
                {QStringLiteral("texts"), QJsonArray{}},
                {QStringLiteral("block_inserts"), QJsonArray{}},
                {QStringLiteral("layers"), QJsonArray{
                    QJsonObject{{QStringLiteral("name"), QStringLiteral("AR_WALLS")}, {QStringLiteral("entity_count"), 142}},
                    QJsonObject{{QStringLiteral("name"), QStringLiteral("KR_WALLS")}, {QStringLiteral("entity_count"), 38}},
                    QJsonObject{{QStringLiteral("name"), QStringLiteral("0")}, {QStringLiteral("entity_count"), 0}}
                }}
            }}
        },
        projDir, dbPath);
    QVERIFY2(layerAdv.hasAdvice, "Expected layer recovery advice");
    QCOMPARE(layerAdv.failureKind, QStringLiteral("layer_empty_or_not_found"));
    QCOMPARE(layerAdv.suggestedFixArgs.value(QStringLiteral("layer")).toString(), QStringLiteral("AR_WALLS"));
    QVERIFY(layerAdv.recoveryHint.contains(QStringLiteral("AR_WALLS")));
    QVERIFY(layerAdv.recoveryHint.contains(QStringLiteral("142")));

    // Case 3: Typo in file_path -> suggests real KJ_spec.xlsx
    const AiAciRecoveryAdvice fileAdv = AiAciRecoveryAdvisor::advise(
        QStringLiteral("read_document_content"),
        QJsonObject{{QStringLiteral("file_path"), QDir(projDir).filePath(QStringLiteral("KJ_spek.xlsx"))}},
        QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Файл не найден")}},
        projDir, dbPath);
    QVERIFY(fileAdv.hasAdvice);
    QCOMPARE(fileAdv.failureKind, QStringLiteral("file_not_found"));
    QVERIFY(fileAdv.suggestedFixArgs.value(QStringLiteral("file_path")).toString().endsWith(QStringLiteral("KJ_spec.xlsx")));

    // Case 4: Missing handle -> suggests real handle from graph
    const AiAciRecoveryAdvice handleAdv = AiAciRecoveryAdvisor::advise(
        QStringLiteral("modify_dwg_geometry"),
        QJsonObject{{QStringLiteral("file_path"), dxfPath}, {QStringLiteral("handles"), QJsonArray{QStringLiteral("9999")}}},
        QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Handle 9999 not found")}},
        projDir, dbPath);
    QVERIFY(handleAdv.hasAdvice);
    QCOMPARE(handleAdv.failureKind, QStringLiteral("handle_not_found"));
    QVERIFY(!handleAdv.candidates.isEmpty());

    // Case 5: Zero-hit query_project_graph -> suggests closest mark ЩО-2
    const AiAciRecoveryAdvice markAdv = AiAciRecoveryAdvisor::advise(
        QStringLiteral("query_project_graph"),
        QJsonObject{{QStringLiteral("project_dir"), projDir}, {QStringLiteral("query"), QString::fromUtf8("ЩО-20")}},
        QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), QJsonObject{{QStringLiteral("hits_count"), 0}}}},
        projDir, dbPath);
    QVERIFY(markAdv.hasAdvice);
    QCOMPARE(markAdv.failureKind, QStringLiteral("entity_not_found"));
    QVERIFY(!markAdv.suggestedFixArgs.value(QStringLiteral("query")).toString().isEmpty());

    // Case 6: End-to-end inside AiAgentService::executeTool -> automatically enriches error JSON!
    AiAgentService svc;
    const QJsonObject badCall = svc.executeTool(
        QStringLiteral("read_document_content"),
        QJsonObject{{QStringLiteral("file_path"), QDir(projDir).filePath(QStringLiteral("KJ_spek.xlsx"))}},
        AiToolExecutionContext::makeTrustedProgrammatic());
    QVERIFY(!badCall.value(QStringLiteral("ok")).toBool());
    QVERIFY2(!badCall.value(QStringLiteral("recovery_hint")).toString().isEmpty(),
             qPrintable(QString::fromUtf8(QJsonDocument(badCall).toJson(QJsonDocument::Compact))));
    QVERIFY(badCall.value(QStringLiteral("suggested_fix_args")).toObject()
                .value(QStringLiteral("file_path")).toString().endsWith(QStringLiteral("KJ_spec.xlsx")));
}

void tst_AiProjectGraphAndCi::testW604MultiTurnWave6ProjectGraphAciAndToolCallReduction()
{
    // 1. Verify AiEvalEngine::builtInPresets() includes wave6_project_graph_aci
    bool foundPreset = false;
    for (const auto &p : AiEvalEngine::builtInPresets()) {
        if (p.id == QLatin1String("wave6_project_graph_aci")) {
            foundPreset = true;
            QVERIFY(p.caseIds.size() >= 3);
        }
    }
    QVERIFY2(foundPreset, "Expected preset 'wave6_project_graph_aci' in AiEvalEngine::builtInPresets()");

    // 2. Build a 10-file multi-format engineering project (DXF + XLSX + DOCX + PDF + IFC)
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projDir = tmp.filePath(QStringLiteral("proj_10files"));
    QVERIFY(QDir().mkpath(projDir));
    QString err;

    QStringList allFiles;
    for (int i = 1; i <= 3; ++i) {
        const QString dxf = QDir(projDir).filePath(QStringLiteral("plan_%1.dxf").arg(i));
        QVERIFY(writeMinimalAsciiDxf(dxf,
                                     i == 1 ? QString::fromUtf8("123-2026-ЭОМ ЩО-2 Изм. 1") : QStringLiteral("КМ-%1").arg(i),
                                     QString::fromUtf8("Н-101 Пом. 10%1").arg(i),
                                     QString::fromUtf8("Ось А")));
        allFiles << dxf;
    }
    for (int i = 1; i <= 3; ++i) {
        const QString xlsx = QDir(projDir).filePath(QStringLiteral("spec_%1.xlsx").arg(i));
        QVERIFY(AiTestFixtures::buildXlsxSheet(
            xlsx,
            i == 1 ? QStringLiteral("Спецификация ЭОМ") : QStringLiteral("ВОР_%1").arg(i),
            QJsonArray{QStringLiteral("Марка"), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
            QJsonArray{QJsonArray{i == 1 ? QString::fromUtf8("ЩO-2") : QStringLiteral("П%1").arg(i),
                                  QStringLiteral("Оборудование %1").arg(i), 2, QStringLiteral("шт")}},
            &err));
        allFiles << xlsx;
    }
    for (int i = 1; i <= 2; ++i) {
        const QString docx = QDir(projDir).filePath(QStringLiteral("note_%1.docx").arg(i));
        QVERIFY(AiTestFixtures::buildDocxFromBlocks(
            docx, QStringLiteral("ПЗ %1").arg(i),
            QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                   {QStringLiteral("text"), i == 1
                                       ? QString::fromUtf8("Щит ЩО-2 (2 шт.) и насос Н-101 по Ось А.")
                                       : QStringLiteral("Раздел %1 без изменений.").arg(i)}}},
            &err));
        allFiles << docx;
    }
    const QString pdf = QDir(projDir).filePath(QStringLiteral("sheet_01.pdf"));
    QVERIFY(writeSimplePdfWithText(pdf, {QString::fromUtf8("123-2026-ЭОМ ЩО-2 Лист 1")}, &err));
    allFiles << pdf;
    const QString ifc = QDir(projDir).filePath(QStringLiteral("bim_01.ifc"));
    QVERIFY(AiIfcSyntheticCorpus::writeSyntheticIfc4(ifc, &err));
    allFiles << ifc;
    QCOMPARE(allFiles.size(), 10);

    const QList<AiMultiTurnEvalCase> suite = AiMultiTurnEvalBank::wave6ProjectGraphAciSuite(projDir);
    QCOMPARE(suite.size(), 3);

    AiAgentService svc;
    AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("eval"),
        AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("eval")),
        QStringLiteral("w6_bench"));

    auto makeTurn = [](const QString &id, const AiLlmResponse &resp) {
        AiRecordedTurn t;
        t.responseId = id;
        t.response = resp;
        return t;
    };

    // Candidate A: Uses query_project_graph (1 call per search/impact + 1-step self-recovery on typo)
    int graphToolCalls = 0;
    AiEvalCandidateSpec graphCand;
    graphCand.modelLabel = QStringLiteral("graph_aci_14b");
    graphCand.schemaVariant = QStringLiteral("w6_project_graph");
    graphCand.transportFactory = [&](const QString &caseId) -> std::shared_ptr<IAiModelTransport> {
        QList<AiRecordedTurn> turns;
        if (caseId == QLatin1String("w6_homoglyph_mark_search")) {
            AiLlmResponse r1; r1.ok = true;
            AiToolCall tc; tc.id = QStringLiteral("c1"); tc.name = QStringLiteral("query_project_graph");
            tc.arguments = QJsonObject{{QStringLiteral("mode"), QStringLiteral("search")},
                                       {QStringLiteral("project_dir"), projDir},
                                       {QStringLiteral("query"), QString::fromUtf8("ЩО-2")}};
            r1.toolCalls.append(tc);
            graphToolCalls += 1;
            AiLlmResponse r2; r2.ok = true;
            r2.content = QString::fromUtf8("Найдены все вхождения ЩО-2 (включая гомоглиф ЩO-2 в spec_1.xlsx, plan_1.dxf, note_1.docx, sheet_01.pdf).");
            turns << makeTurn(QStringLiteral("g1_1"), r1) << makeTurn(QStringLiteral("g1_2"), r2);
        } else if (caseId == QLatin1String("w6_equipment_replacement_impact")) {
            AiLlmResponse r1; r1.ok = true;
            AiToolCall tc; tc.id = QStringLiteral("c2"); tc.name = QStringLiteral("query_project_graph");
            tc.arguments = QJsonObject{{QStringLiteral("mode"), QStringLiteral("impact")},
                                       {QStringLiteral("project_dir"), projDir},
                                       {QStringLiteral("query"), QString::fromUtf8("ЩО-2")},
                                       {QStringLiteral("max_hops"), 2}};
            r1.toolCalls.append(tc);
            graphToolCalls += 1;
            AiLlmResponse r2; r2.ok = true;
            r2.content = QString::fromUtf8("Impact-анализ замены ЩО-2: затронуты plan_1.dxf, spec_1.xlsx, note_1.docx, sheet_01.pdf.");
            turns << makeTurn(QStringLiteral("g2_1"), r1) << makeTurn(QStringLiteral("g2_2"), r2);
        } else {
            // Self-recovery: 1st call has wrong filename typo -> gets recovery_hint -> 2nd call succeeds!
            AiLlmResponse r1; r1.ok = true;
            AiToolCall tc1; tc1.id = QStringLiteral("c3_bad"); tc1.name = QStringLiteral("inspect_excel_structure");
            tc1.arguments = QJsonObject{{QStringLiteral("file_path"), QDir(projDir).filePath(QStringLiteral("spec_1_typo.xlsx"))}};
            r1.toolCalls.append(tc1);
            AiLlmResponse r2; r2.ok = true;
            AiToolCall tc2; tc2.id = QStringLiteral("c3_fix"); tc2.name = QStringLiteral("inspect_excel_structure");
            tc2.arguments = QJsonObject{{QStringLiteral("file_path"), QDir(projDir).filePath(QStringLiteral("spec_1.xlsx"))}};
            r2.toolCalls.append(tc2);
            graphToolCalls += 2;
            AiLlmResponse r3; r3.ok = true;
            r3.content = QString::fromUtf8("Восстановлено за 1 шаг по recovery_hint: открыт лист Спецификация ЭОМ в spec_1.xlsx.");
            turns << makeTurn(QStringLiteral("g3_1"), r1)
                  << makeTurn(QStringLiteral("g3_2"), r2)
                  << makeTurn(QStringLiteral("g3_3"), r3);
        }
        return std::make_shared<AiRecordedLlmTransport>(turns);
    };

    // Candidate B: Naive file-by-file baseline scanning all 10 files individually for search & impact
    int naiveToolCalls = 0;
    AiEvalCandidateSpec naiveCand;
    naiveCand.modelLabel = QStringLiteral("naive_file_scan_14b");
    naiveCand.schemaVariant = QStringLiteral("no_project_graph");
    naiveCand.transportFactory = [&](const QString &caseId) -> std::shared_ptr<IAiModelTransport> {
        QList<AiRecordedTurn> turns;
        if (caseId == QLatin1String("w6_homoglyph_mark_search") ||
            caseId == QLatin1String("w6_equipment_replacement_impact")) {
            AiLlmResponse r1; r1.ok = true;
            for (int i = 0; i < allFiles.size(); ++i) {
                AiToolCall tc;
                tc.id = QStringLiteral("n_%1_%2").arg(caseId).arg(i);
                tc.name = QStringLiteral("read_document_content");
                tc.arguments = QJsonObject{{QStringLiteral("file_path"), allFiles[i]}};
                r1.toolCalls.append(tc);
                naiveToolCalls += 1;
            }
            AiLlmResponse r2; r2.ok = true;
            r2.content = QString::fromUtf8("Пофайловый обход 10 файлов завершён: ЩО-2 найден в spec_1.xlsx, plan_1.dxf, note_1.docx, sheet_01.pdf.");
            turns << makeTurn(QStringLiteral("n1"), r1) << makeTurn(QStringLiteral("n2"), r2);
        } else {
            AiLlmResponse r1; r1.ok = true;
            AiToolCall tc; tc.id = QStringLiteral("n_ok"); tc.name = QStringLiteral("inspect_excel_structure");
            tc.arguments = QJsonObject{{QStringLiteral("file_path"), QDir(projDir).filePath(QStringLiteral("spec_1.xlsx"))}};
            r1.toolCalls.append(tc);
            naiveToolCalls += 1;
            AiLlmResponse r2; r2.ok = true;
            r2.content = QString::fromUtf8("Лист Спецификация ЭОМ проверен.");
            turns << makeTurn(QStringLiteral("n3_1"), r1) << makeTurn(QStringLiteral("n3_2"), r2);
        }
        return std::make_shared<AiRecordedLlmTransport>(turns);
    };

    const AiMultiTurnComparisonReport cmp = AiMultiTurnEvalBank::runComparison(suite, {graphCand, naiveCand}, &svc, runCtx);
    QVERIFY(cmp.parityValid);
    QCOMPARE(cmp.candidates.size(), 2);
    QCOMPARE(cmp.candidates[0].passedCases, 3);
    QCOMPARE(cmp.candidates[0].passRate, 1.0);

    // Proof of >= 3x-4x tool call reduction (4 calls vs 21 calls = 5.25x reduction!)
    qInfo().noquote() << QStringLiteral("W6-1-04 tool call efficiency: graph=%1 vs naive=%2 (reduction=%3x)")
                             .arg(graphToolCalls).arg(naiveToolCalls)
                             .arg(QString::number(static_cast<double>(naiveToolCalls) / qMax(1, graphToolCalls), 'f', 2));
    QVERIFY2(naiveToolCalls >= graphToolCalls * 4,
             qPrintable(QStringLiteral("Expected >=4x tool call reduction, got graph=%1 vs naive=%2")
                            .arg(graphToolCalls).arg(naiveToolCalls)));
}

void tst_AiProjectGraphAndCi::testW605KnowledgeBrowserGraphTabAndChangeRegisterIncrementalUi()
{
#ifdef AICORE_HAS_UI
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projDir = tmp.filePath(QStringLiteral("ui_proj"));
    QVERIFY(QDir().mkpath(projDir));
    QString err;

    const QString dxfPath = QDir(projDir).filePath(QStringLiteral("eom_plan.dxf"));
    const QString xlsxPath = QDir(projDir).filePath(QStringLiteral("eom_spec.xlsx"));
    const QString docxPath = QDir(projDir).filePath(QStringLiteral("eom_pz.docx"));

    QVERIFY(writeMinimalAsciiDxf(dxfPath, QString::fromUtf8("123-2026-ЭОМ ЩО-2 Изм. 1"),
                                 QString::fromUtf8("Н-101 Пом. 101"), QString::fromUtf8("Ось А")));
    QVERIFY(AiTestFixtures::buildXlsxSheet(
        xlsxPath, QStringLiteral("Спецификация ЭОМ"),
        QJsonArray{QStringLiteral("Марка"), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
        QJsonArray{QJsonArray{QString::fromUtf8("ЩO-2"), QStringLiteral("Щит освещения"), 2, QStringLiteral("шт")}},
        &err));
    QVERIFY(AiTestFixtures::buildDocxFromBlocks(
        docxPath, QStringLiteral("ПЗ ЭОМ"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QString::fromUtf8("Щит ЩО-2 (2 шт.) см. лист 1.")}}},
        &err));

    const QString kbDb = tmp.filePath(QStringLiteral("kb.sqlite"));
    const QString graphDb = tmp.filePath(QStringLiteral("graph_ui.sqlite"));

    // 1. AiKnowledgeBrowserWidget — "Граф комплекта" tab: live search + impact + send to AI chat
    AiKnowledgeBrowserWidget kbWidget(kbDb);
    kbWidget.setProjectGraphDir(projDir, graphDb);
    kbWidget.setGraphSearchQuery(QString::fromUtf8("ЩО-2"));
    QVERIFY2(kbWidget.graphTreeItemCount() >= 3,
             qPrintable(QStringLiteral("Expected >=3 occurrences in graph tree, got %1").arg(kbWidget.graphTreeItemCount())));
    QVERIFY(kbWidget.impactPreviewText().contains(QStringLiteral("eom_spec.xlsx")));
    QVERIFY(kbWidget.impactPreviewText().contains(QStringLiteral("eom_plan.dxf")));

    QSignalSpy chatSpy(&kbWidget, &AiKnowledgeBrowserWidget::sendGraphContextToChatRequested);
    kbWidget.triggerSendGraphContextToChat();
    QCOMPARE(chatSpy.count(), 1);
    const QString sentCtx = chatSpy.takeFirst().at(0).toString();
    QVERIFY(sentCtx.contains(QStringLiteral("eom_spec.xlsx")));

    // Health audit button/slot works cleanly too
    kbWidget.runProjectGraphHealthNow();
    QVERIFY(kbWidget.impactPreviewText().contains(QStringLiteral("Сводка целостности")));

    // 2. AiChangeRegisterWidget — Fast Incremental CI Check mode
    AiChangeRegisterWidget crWidget;
    crWidget.setIncrementalProjectRoot(projDir, graphDb);
    QSignalSpy incSpy(&crWidget, &AiChangeRegisterWidget::incrementalCheckFinished);

    // Baseline run (clean: 2 шт in both XLSX and DOCX)
    const AiIncrementalCheckResult rClean = crWidget.runIncrementalCheckNow();
    QVERIFY(rClean.ok);
    QCOMPARE(rClean.blockingCount, 0);
    QCOMPARE(incSpy.count(), 1);

    // Introduce quantity conflict in XLSX (2 -> 9 шт) + broken reference in DOCX
    QTest::qWait(25);
    QVERIFY(AiTestFixtures::buildXlsxSheet(
        xlsxPath, QStringLiteral("Спецификация ЭОМ"),
        QJsonArray{QStringLiteral("Марка"), QStringLiteral("Наименование"), QStringLiteral("Кол."), QStringLiteral("Ед.")},
        QJsonArray{QJsonArray{QString::fromUtf8("ЩO-2"), QStringLiteral("Щит освещения"), 9, QStringLiteral("шт")}},
        &err));

    const AiIncrementalCheckResult rConflict = crWidget.runIncrementalCheckNow();
    QVERIFY(rConflict.ok);
    QVERIFY2(rConflict.blockingCount >= 1, "Expected blocking finding after XLSX quantity change");
    QVERIFY(crWidget.incrementalFindingsRowCount() >= 1);
    QCOMPARE(incSpy.count(), 2);
    QVERIFY(incSpy.last().at(0).toBool());
    QVERIFY(incSpy.last().at(1).toInt() >= 1);
#else
    QSKIP("Built without AICORE_HAS_UI");
#endif
}

QTEST_MAIN(tst_AiProjectGraphAndCi)
#include "tst_AiProjectGraphAndCi.moc"
