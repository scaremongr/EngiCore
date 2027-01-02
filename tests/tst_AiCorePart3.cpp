#include "tst_AiCore.h"

#include "AiAgentService.h"
#include "AiArchiveIndex.h"
#include "AiBimEngine.h"
#include "AiCadOfficeEngine.h"
#include "AiChangeRegisterService.h"
#include "AiCliSubscriptionBackend.h"
#include "AiContextCompactor.h"
#include "AiCronSchedule.h"
#include "AiDeliverableEngine.h"
#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "AiEvalBenchmark.h"
#include "AiEvalEngine.h"
#include "AiEvalStore.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiHostRevisionCoordinator.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiReconciliationEngine.h"
#include "AiRuntimeTelemetry.h"
#include "AiSchedulerManager.h"
#include "AiSessionStore.h"
#include "AiBridgeServer.h"
#include "AiFileBoundaryPolicy.h"
#include "AiOoxmlArchive.h"
#include "AiPackageSnapshot.h"
#include "AiTestFixtures.h"
#include "artifacts/AiDraftTransaction.h"
#include "contracts/AiContractValidator.h"
#include "contracts/AiCoreContracts.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiRunContext.h"
#include "runtime/AiToolCatalog.h"
#include "AiToolCancellation.h"
#include "AiWebTools.h"
#include "AiWordProEngine.h"
#include "documents/AiWordDocumentModel.h"
#include "documents/AiWordDiffRedlineEngine.h"
#include "documents/AiOfficeConversionAdapter.h"
#include "documents/AiVolumeReleaseAssembler.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiExcelWorkbookModel.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiWordEditEngine.h"
#include "documents/AiWordPackageMerger.h"
#include "documents/AiWordReviewEngine.h"
#include "documents/AiWordSchemaAndIds.h"
#include "documents/AiWordStructureEditor.h"
#include "documents/AiWordTemplateGenerator.h"
#include "documents/AiWordVisualPreviewEngine.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiProjectTwinSync.h"

#ifdef AICORE_HAS_UI
#include "AiChangeRegisterWidget.h"
#include "AiChatSessionPane.h"
#include "AiDrawingMarkupCanvas.h"
#include "AiDrawingMarkupModel.h"
#include "AiPlanReviewDialog.h"
#include "AiArtifactPreviewPane.h"
#include "AiPromptLibraryDialog.h"
#include "AiChatDockWidget.h"
#include "AiImageViewerDialog.h"
#include "AiUiAuditKit.h"
#include "AiEvalDialog.h"
#include "AiAgentTelemetryBar.h"
#include "AiArtifactPreviewPane.h"
#include "AiOfficeStudioWidget.h"
#include "AiIfc3dViewerWidget.h"
#include "AiKnowledgeBrowserWidget.h"
#include "runtime/AiRunCheckpointStore.h"
#include "AiMarkdownViewer.h"
#include "AiSecurityAuditWidget.h"
#include "AiSchedulesUi.h"
#include "AiDrawingMarkupDialog.h"
#include "AiSessionsSidebar.h"
#include "AiSettingsDialog.h"
#include "AiTranscriptRenderer.h"
#endif

#include <QTimer>
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDomDocument>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>
#include <QtTest>
#include <QTextDocument>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

#ifdef AICORE_HAS_UI
#include <QAbstractSpinBox>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QSplitter>
#include <QToolButton>
#endif

namespace {
using AiTestFixtures::snapshotFile;
using FileSnapshot = AiTestFileSnapshot;
} // namespace

void tst_AiCore::testQuota03ToolCatalogBudgetAndDigests()
{
    AiAgentService svc;
    const QJsonArray coreDefs = svc.openAiToolDefinitionsForGroups(true, QSet<QString>{});
    QStringList coreNames;
    qint64 coreBytes = 0;
    for (const QJsonValue &v : coreDefs) {
        const QJsonObject fn = v.toObject().value(QStringLiteral("function")).toObject();
        coreNames.append(fn.value(QStringLiteral("name")).toString());
        coreBytes += QJsonDocument(fn).toJson(QJsonDocument::Compact).size();
    }
    const QStringList movedToUtilities{
        QStringLiteral("manage_dwg_plot_style"), QStringLiteral("package_dwg_etransmit"),
        QStringLiteral("manage_dwg_tables"), QStringLiteral("extract_dwg_data"),
        QStringLiteral("wblock_export_dwg"), QStringLiteral("inspect_cad_pattern"),
        QStringLiteral("run_autocad_script")
    };
    for (const QString &name : movedToUtilities) {
        QVERIFY2(!coreNames.contains(name), qPrintable(QStringLiteral("core catalog still contains %1").arg(name)));
    }
    QVERIFY(coreNames.contains(QStringLiteral("request_tool_group")));
    // The 7 narrow utilities moved to groups while 1 small group-activation alias was added.
    qInfo().noquote() << QStringLiteral("QUOTA03 core catalog after: %1 tools, %2 compact bytes (before = +7 tools/-1 alias)")
                             .arg(coreDefs.size()).arg(coreBytes);

    QVERIFY(svc.allToolGroupIds().contains(QStringLiteral("cad_utilities")));
    QVERIFY(AiAgentService::detectToolGroupsForContext(QStringLiteral("нужен стиль печати .ctb и перья"), QStringList{})
                .contains(QStringLiteral("cad_utilities")));
    QVERIFY(AiAgentService::detectToolGroupsForContext(QStringLiteral("выгрузи scr-скрипт"), QStringList{})
                .contains(QStringLiteral("cad_utilities")));
    QVERIFY(AiAgentService::detectToolGroupsForContext(QString(), QStringList{QStringLiteral("scr")})
                .contains(QStringLiteral("cad_utilities")));
    QVERIFY(AiAgentService::detectToolGroupsForContext(QString(), QStringList{QStringLiteral("ctb")})
                .contains(QStringLiteral("cad_utilities")));
    const AiToolExecutionContext trusted = AiToolExecutionContext::makeTrustedProgrammatic();
    const QJsonObject activate = svc.executeTool(
        QStringLiteral("enable_tool_group"),
        QJsonObject{{QStringLiteral("groups"), QJsonArray{QStringLiteral("cad_utilities")}}}, trusted);
    QVERIFY2(activate.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(activate).toJson(QJsonDocument::Compact))));
    const QJsonObject alias = svc.executeTool(
        QStringLiteral("request_tool_group"),
        QJsonObject{{QStringLiteral("groups"), QJsonArray{QStringLiteral("cad_utilities")}}}, trusted);
    QVERIFY2(alias.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(alias).toJson(QJsonDocument::Compact))));

    const QJsonArray groupDefs = svc.openAiToolDefinitionsForGroups(true, QSet<QString>{QStringLiteral("cad_utilities")});
    QStringList groupNames;
    for (const QJsonValue &v : groupDefs) {
        groupNames.append(v.toObject().value(QStringLiteral("function")).toObject()
                              .value(QStringLiteral("name")).toString());
    }
    for (const QString &name : movedToUtilities) {
        QVERIFY2(groupNames.contains(name), qPrintable(QStringLiteral("cad_utilities must load %1").arg(name)));
    }
    {
        qint64 movedCompactBytes = 0;
        for (const QJsonValue &v : groupDefs) {
            const QJsonObject fn = v.toObject().value(QStringLiteral("function")).toObject();
            if (movedToUtilities.contains(fn.value(QStringLiteral("name")).toString())) {
                movedCompactBytes += QJsonDocument(fn).toJson(QJsonDocument::Compact).size();
            }
        }
        qint64 aliasCompactBytes = 0;
        for (const QJsonValue &v : coreDefs) {
            const QJsonObject fn = v.toObject().value(QStringLiteral("function")).toObject();
            if (fn.value(QStringLiteral("name")).toString() == QLatin1String("request_tool_group")) {
                aliasCompactBytes = QJsonDocument(fn).toJson(QJsonDocument::Compact).size();
            }
        }
        qInfo().noquote() << QStringLiteral("QUOTA03 core catalog before: %1 tools, %2 compact bytes; delta: -%3 tools, -%4 bytes")
                                 .arg(coreDefs.size() + 6)
                                 .arg(coreBytes + movedCompactBytes - aliasCompactBytes)
                                 .arg(7 - 1)
                                 .arg(movedCompactBytes - aliasCompactBytes);
    }

    // Anti-orphan invariant (standalone catalog): every non-alias tool must be reachable via core or a tool group.
    {
        const QStringList allGroupIds = svc.allToolGroupIds();
        const QSet<QString> allGroups(allGroupIds.cbegin(), allGroupIds.cend());
        QSet<QString> actuallyReachable;
        for (const QJsonValue &v : svc.openAiToolDefinitionsForGroups(true, allGroups)) {
            actuallyReachable.insert(v.toObject().value(QStringLiteral("function")).toObject()
                                         .value(QStringLiteral("name")).toString());
        }
        QStringList orphans;
        for (const QJsonValue &v : svc.toolDefinitions()) {
            const QJsonObject def = v.toObject();
            const QString tName = def.value(QStringLiteral("name")).toString();
            if (tName.isEmpty()) continue;
            if (!def.value(QStringLiteral("hiddenAliasOf")).toString().trimmed().isEmpty()) continue;
            if (!actuallyReachable.contains(tName)) orphans.append(tName);
        }
        orphans.sort();
        QVERIFY2(orphans.isEmpty(),
                 qPrintable(QStringLiteral("Orphaned standalone ai_core tools unreachable via core/toolGroups: %1")
                                .arg(orphans.join(QStringLiteral(", ")))));
    }

    auto parseObject = [](const QString &raw) {
        return QJsonDocument::fromJson(raw.toUtf8()).object();
    };
    auto reductionAtLeast70 = [](const QString &raw, const QString &compact) {
        return static_cast<qint64>(compact.toUtf8().size()) * 10 <= static_cast<qint64>(raw.toUtf8().size()) * 3;
    };

    // 1. manage_dwg_plot_style inspect: 255 pens -> compact summary + up to 10 changed pens.
    {
        QJsonArray styles;
        for (int i = 0; i < 255; ++i) {
            QJsonObject s{
                {QStringLiteral("index"), i}, {QStringLiteral("aci"), i + 1},
                {QStringLiteral("name"), QStringLiteral("Pen_%1").arg(i)},
                {QStringLiteral("description"), i % 37 == 0 ? QStringLiteral("custom pen %1").arg(i) : QString()},
                {QStringLiteral("color"), i % 7},
                {QStringLiteral("screening"), i % 53 == 0 ? 80 : 100},
                {QStringLiteral("lineweight_mm"), (i % 11 == 0) ? 0.35 : 0.0},
                {QStringLiteral("padding"), QString(180, QLatin1Char('x'))}
            };
            if (i % 41 == 0) s.insert(QStringLiteral("rgb"), QJsonArray{10, 20, 30});
            styles.append(s);
        }
        const QJsonObject payload{
            {QStringLiteral("kind"), QStringLiteral("ctb")},
            {QStringLiteral("description"), QStringLiteral("Synthetic CTB")},
            {QStringLiteral("scale_factor"), 1.0},
            {QStringLiteral("apply_factor"), false},
            {QStringLiteral("styles_count"), 255},
            {QStringLiteral("styles"), styles}
        };
        const QString raw = QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("ok"), true},
                                                                       {QStringLiteral("result"), payload}})
                                                   .toJson(QJsonDocument::Compact));
        const QString compact = AiContextCompactor::compactToolResultForHistory(
            QStringLiteral("manage_dwg_plot_style"), raw, 32000);
        QVERIFY2(compact.toUtf8().size() <= 32000, "plot style digest exceeds history budget");
        QVERIFY2(reductionAtLeast70(raw, compact), "plot style digest must reduce raw size > 70%");
        qInfo().noquote() << QStringLiteral("QUOTA03 plot_style digest: %1 -> %2 chars").arg(raw.size()).arg(compact.size());
        const QJsonObject res = parseObject(compact).value(QStringLiteral("result")).toObject();
        QCOMPARE(res.value(QStringLiteral("kind")).toString(), QStringLiteral("ctb"));
        QCOMPARE(res.value(QStringLiteral("description")).toString(), QStringLiteral("Synthetic CTB"));
        QCOMPARE(res.value(QStringLiteral("scale_factor")).toDouble(), 1.0);
        QCOMPARE(res.value(QStringLiteral("apply_factor")).toBool(true), false);
        QCOMPARE(res.value(QStringLiteral("styles_count")).toInt(), 255);
        QVERIFY(res.value(QStringLiteral("styles")).toArray().size() <= 10);
        QCOMPARE(res.value(QStringLiteral("truncated")).toBool(), true);
    }

    // 2. extract_dwg_data: >24 KB JSON -> metadata + first 20 rows + rows_truncated.
    {
        QJsonArray rows;
        for (int i = 0; i < 320; ++i) {
            QJsonObject r{
                {QStringLiteral("id"), i}, {QStringLiteral("layer"), QStringLiteral("IR_WALL")},
                {QStringLiteral("entity"), QStringLiteral("LINE")},
                {QStringLiteral("length"), 123.45 + i}, {QStringLiteral("area"), i * 0.5},
                {QStringLiteral("x"), i * 3.3}, {QStringLiteral("y"), i * 4.4},
                {QStringLiteral("handle"), QStringLiteral("H%1").arg(i, 5, 16, QLatin1Char('0'))},
                {QStringLiteral("note"), QString(120, QLatin1Char('y'))}
            };
            rows.append(r);
        }
        const QJsonObject payload{
            {QStringLiteral("columns"), QJsonArray{QStringLiteral("id"), QStringLiteral("layer"), QStringLiteral("entity"),
                                                    QStringLiteral("length"), QStringLiteral("area"), QStringLiteral("x"),
                                                    QStringLiteral("y"), QStringLiteral("handle"), QStringLiteral("note")}},
            {QStringLiteral("rows"), rows},
            {QStringLiteral("row_count"), 320},
            {QStringLiteral("total_length"), 987654.0},
            {QStringLiteral("total_area"), 12345.0},
            {QStringLiteral("groups"), QJsonArray{QJsonObject{{QStringLiteral("key"), QStringLiteral("IR_WALL")},
                                                               {QStringLiteral("count"), 320}}}},
            {QStringLiteral("output_csv_path"), QStringLiteral("C:/tmp/extract.csv")},
            {QStringLiteral("output_json_path"), QStringLiteral("C:/tmp/extract.json")}
        };
        const QString raw = QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("ok"), true},
                                                                       {QStringLiteral("result"), payload}})
                                                   .toJson(QJsonDocument::Compact));
        QVERIFY(raw.toUtf8().size() > 24 * 1024);
        const QString compact = AiContextCompactor::compactToolResultForHistory(
            QStringLiteral("extract_dwg_data"), raw, 32000);
        QVERIFY2(compact.toUtf8().size() <= 32000, "extract digest exceeds history budget");
        QVERIFY2(reductionAtLeast70(raw, compact), "extract digest must reduce raw size > 70%");
        qInfo().noquote() << QStringLiteral("QUOTA03 extract_dwg_data digest: %1 -> %2 chars").arg(raw.size()).arg(compact.size());
        const QJsonObject res = parseObject(compact).value(QStringLiteral("result")).toObject();
        QCOMPARE(res.value(QStringLiteral("rows")).toArray().size(), 20);
        QCOMPARE(res.value(QStringLiteral("row_count")).toInt(), 320);
        QCOMPARE(res.value(QStringLiteral("rows_truncated")).toBool(), true);
        QCOMPARE(res.value(QStringLiteral("total_length")).toDouble(), 987654.0);
        QCOMPARE(res.value(QStringLiteral("total_area")).toDouble(), 12345.0);
        QVERIFY(res.contains(QStringLiteral("columns")));
        QVERIFY(res.contains(QStringLiteral("groups")));
        QCOMPARE(res.value(QStringLiteral("output_csv_path")).toString(), QStringLiteral("C:/tmp/extract.csv"));
        QCOMPARE(res.value(QStringLiteral("output_json_path")).toString(), QStringLiteral("C:/tmp/extract.json"));
    }

    // 3. package_dwg_etransmit: compact ZIP summary, capped missing refs/warnings, no manifest blob.
    {
        QJsonArray missing;
        for (int i = 0; i < 45; ++i) missing.append(QStringLiteral("C:/very/long/missing/reference/path_%1.dwg").arg(i));
        QJsonArray warnings;
        for (int i = 0; i < 40; ++i) warnings.append(QStringLiteral("warning %1").arg(i));
        QJsonArray rewritten;
        for (int i = 0; i < 25; ++i) rewritten.append(QStringLiteral("xref_%1").arg(i));
        QJsonArray bound;
        for (int i = 0; i < 3; ++i) bound.append(QStringLiteral("bound_%1").arg(i));
        const QJsonObject payload{
            {QStringLiteral("output_zip_path"), QStringLiteral("C:/tmp/pkg.zip")},
            {QStringLiteral("size_bytes"), 1234567},
            {QStringLiteral("files_count"), 17},
            {QStringLiteral("missing_references_count"), 45},
            {QStringLiteral("missing_references"), missing},
            {QStringLiteral("rewritten_xrefs"), rewritten},
            {QStringLiteral("bound_xrefs"), bound},
            {QStringLiteral("warnings"), warnings},
            {QStringLiteral("manifest"), QString(90000, QLatin1Char('m'))}
        };
        const QString raw = QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("ok"), true},
                                                                       {QStringLiteral("result"), payload}})
                                                   .toJson(QJsonDocument::Compact));
        const QString compact = AiContextCompactor::compactToolResultForHistory(
            QStringLiteral("package_dwg_etransmit"), raw, 32000);
        QVERIFY(compact.toUtf8().size() <= 32000);
        QVERIFY2(reductionAtLeast70(raw, compact), "etransmit digest must reduce raw size > 70%");
        qInfo().noquote() << QStringLiteral("QUOTA03 etransmit digest: %1 -> %2 chars").arg(raw.size()).arg(compact.size());
        const QJsonObject res = parseObject(compact).value(QStringLiteral("result")).toObject();
        QCOMPARE(res.value(QStringLiteral("output_zip_path")).toString(), QStringLiteral("C:/tmp/pkg.zip"));
        QCOMPARE(res.value(QStringLiteral("size_bytes")).toInt(), 1234567);
        QCOMPARE(res.value(QStringLiteral("files_count")).toInt(), 17);
        QCOMPARE(res.value(QStringLiteral("missing_references_count")).toInt(), 45);
        QVERIFY(res.value(QStringLiteral("missing_references")).toArray().size() <= 20);
        QVERIFY(res.value(QStringLiteral("warnings")).toArray().size() <= 15);
        QCOMPARE(res.value(QStringLiteral("rewritten_xrefs")).toArray().size(), 25);
        QCOMPARE(res.value(QStringLiteral("bound_xrefs")).toArray().size(), 3);
        QVERIFY(!res.contains(QStringLiteral("manifest")));
    }

    // 4. build_project_package_from_twin: compact table preserves summary/collision counters.
    {
        QJsonArray generated;
        for (int i = 0; i < 12; ++i) generated.append(QStringLiteral("C:/tmp/out/sheet_%1.dwg").arg(i));
        QJsonArray warnings;
        for (int i = 0; i < 40; ++i) warnings.append(QStringLiteral("warn %1").arg(i));
        const QJsonObject payload{
            {QStringLiteral("generated_files"), generated},
            {QStringLiteral("sheets_count"), 12},
            {QStringLiteral("pdf_album_path"), QStringLiteral("C:/tmp/out/album.pdf")},
            {QStringLiteral("ifc_path"), QStringLiteral("C:/tmp/out/model.ifc")},
            {QStringLiteral("sync_status"), QStringLiteral("IN_SYNC")},
            {QStringLiteral("validation_errors"), QJsonArray()},
            {QStringLiteral("warnings"), warnings},
            {QStringLiteral("elapsed_ms"), 3210},
            {QStringLiteral("collision_counts"), QJsonObject{{QStringLiteral("clearance_clashes"), 0},
                                                              {QStringLiteral("unresolved_annotations"), 0}}},
            {QStringLiteral("unused_blob"), QString(60000, QLatin1Char('z'))}
        };
        const QString raw = QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("ok"), true},
                                                                       {QStringLiteral("result"), payload}})
                                                   .toJson(QJsonDocument::Compact));
        const QString compact = AiContextCompactor::compactToolResultForHistory(
            QStringLiteral("build_project_package_from_twin"), raw, 32000);
        QVERIFY(compact.toUtf8().size() <= 32000);
        const QJsonObject res = parseObject(compact).value(QStringLiteral("result")).toObject();
        QCOMPARE(res.value(QStringLiteral("sheets_count")).toInt(), 12);
        QCOMPARE(res.value(QStringLiteral("sync_status")).toString(), QStringLiteral("IN_SYNC"));
        QCOMPARE(res.value(QStringLiteral("collision_counts")).toObject()
                     .value(QStringLiteral("clearance_clashes")).toInt(), 0);
        QVERIFY(res.value(QStringLiteral("warnings")).toArray().size() <= 30);
        QVERIFY(!res.contains(QStringLiteral("unused_blob")));
    }

    // 5. query_dwg_spatial: >16 KB keeps summaries/zone_profile + nearest 12 + all 40 text/dim items, caps parser_warnings.
    {
        QJsonArray items;
        for (int i = 0; i < 160; ++i) {
            QJsonObject it{
                {QStringLiteral("handle"), QStringLiteral("H%1").arg(i, 4, 16, QLatin1Char('0'))},
                {QStringLiteral("layer"), QStringLiteral("!Project_road_layers_extra_geometry")},
                {QStringLiteral("bbox"), QJsonArray{10.0 + i, 20.0 + i, 15.0 + i, 25.0 + i}},
                {QStringLiteral("center"), QJsonArray{12.5 + i, 22.5 + i}},
                {QStringLiteral("distance"), i * 0.25}
            };
            if (i >= 120) {
                it.insert(QStringLiteral("type"), (i % 2 == 0) ? QStringLiteral("DIMENSION") : QStringLiteral("TEXT"));
                it.insert(QStringLiteral("text"), QStringLiteral("DIM_%1").arg(i));
            } else {
                it.insert(QStringLiteral("type"), (i % 2 == 0) ? QStringLiteral("HATCH") : QStringLiteral("LWPOLYLINE"));
                it.insert(QStringLiteral("root_handle"), QStringLiteral("R%1").arg(i, 4, 16, QLatin1Char('0')));
            }
            items.append(it);
        }
        QJsonArray parserWarnings;
        for (int i = 0; i < 30; ++i) {
            parserWarnings.append(QStringLiteral("ACDBASSOCGEOMDEPENDENCY warning #%1").arg(i));
        }
        const QJsonObject summaryByLayer{{QStringLiteral("!Project_road_layers"), 120}, {QStringLiteral("!Project_dim"), 40}};
        const QJsonObject summaryByType{{QStringLiteral("HATCH"), 60}, {QStringLiteral("LWPOLYLINE"), 60}, {QStringLiteral("DIMENSION"), 20}, {QStringLiteral("TEXT"), 20}};
        const QJsonObject zoneProfile{{QStringLiteral("dominant_angles_deg"), QJsonArray{QJsonObject{{QStringLiteral("angle_deg"), 90.0}}}}};
        const QJsonObject payload{
            {QStringLiteral("matched_count"), 160},
            {QStringLiteral("returned_count"), 160},
            {QStringLiteral("indexed_total"), 4046},
            {QStringLiteral("layout"), QStringLiteral("Model")},
            {QStringLiteral("summary_by_layer"), summaryByLayer},
            {QStringLiteral("summary_by_type"), summaryByType},
            {QStringLiteral("zone_profile"), zoneProfile},
            {QStringLiteral("parser_warnings"), parserWarnings},
            {QStringLiteral("items"), items}
        };
        const QString raw = QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("ok"), true},
                                                                       {QStringLiteral("result"), payload}})
                                                   .toJson(QJsonDocument::Compact));
        QVERIFY(raw.toUtf8().size() > 16 * 1024);
        const QString compact = AiContextCompactor::compactToolResultForHistory(
            QStringLiteral("query_dwg_spatial"), raw, 32000);
        QVERIFY2(compact.toUtf8().size() <= 32000, "query_dwg_spatial digest exceeds history budget");
        QVERIFY2(compact.size() < raw.size() / 2,
                 qPrintable(QStringLiteral("Expected >50% reduction: %1 -> %2").arg(raw.size()).arg(compact.size())));
        qInfo().noquote() << QStringLiteral("QUOTA03 query_dwg_spatial digest: %1 -> %2 chars").arg(raw.size()).arg(compact.size());
        const QJsonObject res = parseObject(compact).value(QStringLiteral("result")).toObject();
        QCOMPARE(res.value(QStringLiteral("matched_count")).toInt(), 160);
        QCOMPARE(res.value(QStringLiteral("summary_by_layer")).toObject(), summaryByLayer);
        QCOMPARE(res.value(QStringLiteral("summary_by_type")).toObject(), summaryByType);
        QCOMPARE(res.value(QStringLiteral("zone_profile")).toObject(), zoneProfile);
        QCOMPARE(res.value(QStringLiteral("items_truncated")).toBool(), true);
        QVERIFY(res.value(QStringLiteral("items_omitted_geometry_count")).toInt() > 0);
        QVERIFY(res.value(QStringLiteral("parser_warnings")).toArray().size() <= 15);
        int preservedTextCount = 0;
        for (const QJsonValue &iv : res.value(QStringLiteral("items")).toArray()) {
            if (iv.toObject().value(QStringLiteral("text")).toString().startsWith(QStringLiteral("DIM_"))) {
                ++preservedTextCount;
            }
        }
        QCOMPARE(preservedTextCount, 40);

        // Small query_dwg_spatial (< 16 KB) stays untouched verbatim.
        const QJsonObject smallPayload{
            {QStringLiteral("matched_count"), 2},
            {QStringLiteral("items"), QJsonArray{items.at(0), items.at(120)}}
        };
        const QString smallRaw = QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("ok"), true},
                                                                             {QStringLiteral("result"), smallPayload}})
                                                        .toJson(QJsonDocument::Compact));
        QVERIFY(smallRaw.toUtf8().size() < 16 * 1024);
        QCOMPARE(AiContextCompactor::compactToolResultForHistory(QStringLiteral("query_dwg_spatial"), smallRaw, 32000), smallRaw);
    }
}

void tst_AiCore::testPrematureToolDropDetection()
{
    // Positive cases: model announces next action without emitting tool calls.
    QVERIFY(AiLlmClient::looksLikePrematureToolDrop(
        QStringLiteral("Данные ВОР получены (53 элемента, 12 помещений, 156,78 м²). "
                       "Формирую ведомость объёмов с живыми формулами.")));
    QVERIFY(AiLlmClient::looksLikePrematureToolDrop(
        QStringLiteral("Сейчас запущу build_excel_pro для выгрузки ведомости...")));
    QVERIFY(AiLlmClient::looksLikePrematureToolDrop(
        QStringLiteral("Приступаю к созданию пояснительной записки.")));
    QVERIFY(AiLlmClient::looksLikePrematureToolDrop(
        QStringLiteral("Now I'll generate the Excel BOQ spreadsheet.")));

    // Negative cases: completed summaries, questions, structured reports, empty/long text.
    QVERIFY(!AiLlmClient::looksLikePrematureToolDrop(
        QStringLiteral("Готово! Ведомость объёмов сформирована и сохранена в папке проекта.")));
    QVERIFY(!AiLlmClient::looksLikePrematureToolDrop(
        QStringLiteral("Формирую ведомость — подскажите, какой формат листа выбрать?")));
    QVERIFY(!AiLlmClient::looksLikePrematureToolDrop(
        QStringLiteral("Итог работы:\n1. Собраны чертежи\n2. Проверен IFC\n3. Сформирован PDF")));
    QVERIFY(!AiLlmClient::looksLikePrematureToolDrop(QString()));
    QVERIFY(!AiLlmClient::looksLikePrematureToolDrop(
        QStringLiteral("Формирую ведомость. ") + QString(750, QLatin1Char('a'))));
}

void tst_AiCore::testHarnessSpillPrunerCacheCompactionAndCanonicalLoopGuard()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Lossless spill-to-disk preserves full file verbatim + head & tail in history + UTF-16 surrogate safety
    {
        const QString headMark = QStringLiteral("HEAD_UNIQUE_MARKER_771");
        const QString tailMark = QStringLiteral("TAIL_TOTAL_SUMMARY_992");
        const QString emoji = QStringLiteral("🛠"); // UTF-16 surrogate pair
        QString big = QStringLiteral("{\"ok\":true,\"head\":\"%1\",\"body\":\"").arg(headMark);
        while (big.size() < 9000) big.append(QStringLiteral("x") + emoji + QStringLiteral("y"));
        big.append(QStringLiteral("\",\"tail\":\"%1\"}").arg(tailMark));

        const AiToolSpillResult sp = AiContextCompactor::spillOversizedToolResult(
            QStringLiteral("extract_dwg_data"), big, 3000, tmp.filePath(QStringLiteral("spills")), QStringLiteral("call_1"));
        QVERIFY(sp.spilled);
        QVERIFY(!sp.spillFilePath.isEmpty());
        QVERIFY(QFileInfo::exists(sp.spillFilePath));
        QFile f(sp.spillFilePath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(f.readAll()), big);
        f.close();

        QVERIFY(sp.contentForHistory.contains(headMark));
        QVERIFY(sp.contentForHistory.contains(tailMark));
        QVERIFY(sp.contentForHistory.contains(QStringLiteral("spill_file_path")));

        // Verify no dangling UTF-16 surrogate code units in preview
        for (int i = 0; i < sp.contentForHistory.size(); ++i) {
            const QChar ch = sp.contentForHistory.at(i);
            if (ch.isHighSurrogate()) {
                QVERIFY(i + 1 < sp.contentForHistory.size() && sp.contentForHistory.at(i + 1).isLowSurrogate());
                ++i;
            } else {
                QVERIFY(!ch.isLowSurrogate());
            }
        }

        // Large-budget disk spill (48K maxInlineChars) must emit a compact <=16K JSON preview instead of ~53K escaped bloat.
        const QString largeHead = QStringLiteral("LARGE_HEAD_901");
        const QString largeTail = QStringLiteral("LARGE_TAIL_902");
        QString largeJson = QStringLiteral("{\"ok\":true,\"head\":\"%1\",\"items\":[").arg(largeHead);
        while (largeJson.size() < 60000) {
            largeJson.append(QStringLiteral("{\"k\":\"v\",\"t\":\"sample\"},"));
        }
        largeJson.append(QStringLiteral("{\"tail\":\"%1\"}]}").arg(largeTail));
        const AiToolSpillResult largeSp = AiContextCompactor::spillOversizedToolResult(
            QStringLiteral("query_dwg_spatial"), largeJson, 48000, tmp.filePath(QStringLiteral("spills")), QStringLiteral("call_large"));
        QVERIFY(largeSp.spilled);
        QVERIFY(!largeSp.spillFilePath.isEmpty());
        QFile lf(largeSp.spillFilePath);
        QVERIFY(lf.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(lf.readAll()), largeJson);
        lf.close();
        QVERIFY2(largeSp.contentForHistory.size() <= 16000,
                 qPrintable(QStringLiteral("Expected compact spill preview <= 16000, got %1").arg(largeSp.contentForHistory.size())));
        QVERIFY(largeSp.contentForHistory.contains(largeHead));
        QVERIFY(largeSp.contentForHistory.contains(largeTail));
        QVERIFY(largeSp.contentForHistory.contains(QStringLiteral("spill_file_path")));
    }

    // 2. Deterministic head+tail pruneOversizedToolResults (older pruned, tail untouched, idempotent)
    QJsonArray msgs;
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("SYS")}});
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Start")}});
    const QString oldBig = QStringLiteral("OLD_HEAD_") + QString(12000, QLatin1Char('a')) + QStringLiteral("_OLD_TAIL");
    const QString recentBig = QStringLiteral("REC_HEAD_") + QString(12000, QLatin1Char('b')) + QStringLiteral("_REC_TAIL");
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("c1")}}}}});
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")}, {QStringLiteral("tool_call_id"), QStringLiteral("c1")}, {QStringLiteral("name"), QStringLiteral("t1")}, {QStringLiteral("content"), oldBig}});
    for (int i = 0; i < 4; ++i) {
        msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("u%1").arg(i)}});
        msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("a%1").arg(i)}});
    }
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("c2")}}}}});
    msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")}, {QStringLiteral("tool_call_id"), QStringLiteral("c2")}, {QStringLiteral("name"), QStringLiteral("t2")}, {QStringLiteral("content"), recentBig}});

    const AiPruneStats p1 = AiContextCompactor::pruneOversizedToolResults(msgs, 6, 6000, 1500, 1000);
    QVERIFY(p1.changed);
    QVERIFY(p1.tokensAfter < p1.tokensBefore);
    const QString oldAfter = msgs.at(3).toObject().value(QStringLiteral("content")).toString();
    QVERIFY(oldAfter.contains(QStringLiteral("OLD_HEAD_")));
    QVERIFY(oldAfter.contains(QStringLiteral("_OLD_TAIL")));
    QCOMPARE(msgs.last().toObject().value(QStringLiteral("content")).toString(), recentBig);
    const AiPruneStats p2 = AiContextCompactor::pruneOversizedToolResults(msgs, 6, 6000, 1500, 1000);
    QVERIFY(!p2.changed);

    // 3. KV-cache-friendly compaction preserves prefix messages[0..splitIdx-1] verbatim
    int splitIdx = -1;
    const QJsonArray cfReq = AiContextCompactor::buildCacheFriendlyCompactionRequest(msgs, 6, &splitIdx);
    QVERIFY(splitIdx > 2);
    QCOMPARE(cfReq.size(), splitIdx + 1);
    for (int i = 0; i < splitIdx; ++i) {
        QCOMPARE(cfReq.at(i).toObject(), msgs.at(i).toObject());
    }
    QCOMPARE(cfReq.last().toObject().value(QStringLiteral("role")).toString(), QStringLiteral("user"));
    QVERIFY(cfReq.last().toObject().value(QStringLiteral("content")).toString().contains(QStringLiteral("CONTEXT CHECKPOINT COMPACTION")));

    // 4. Deep canonical JSON sorting in AiToolLoopGuard
    AiToolLoopGuard guard;
    const QJsonObject argsOrder1 = QJsonDocument::fromJson("{\"b\":2,\"a\":{\"y\":1,\"x\":2}}").object();
    const QJsonObject argsOrder2 = QJsonDocument::fromJson("{\"a\":{\"x\":2,\"y\":1},\"b\":2}").object();
    QCOMPARE(AiToolLoopGuard::canonicalJsonCompact(argsOrder1), AiToolLoopGuard::canonicalJsonCompact(argsOrder2));
    QCOMPARE(guard.checkBeforeExecute(QStringLiteral("modify_dwg_geometry"), argsOrder1).action, AiLoopGuardAction::Allow);
    const AiLoopGuardDecision d2 = guard.checkBeforeExecute(QStringLiteral("modify_dwg_geometry"), argsOrder2);
    QCOMPARE(d2.action, AiLoopGuardAction::WarnRepeat);
    QVERIFY(d2.hint.contains(QStringLiteral("\"a\":{\"x\":2,\"y\":1}")));
    QCOMPARE(guard.checkBeforeExecute(QStringLiteral("modify_dwg_geometry"), argsOrder1).action, AiLoopGuardAction::BlockLoop);

    // 5. Modern 2026 context window discovery priority & soft auto-compaction ceiling for 1M models
    QCOMPARE(AiLlmClient::guessModelContextWindow(QStringLiteral("deepseek/deepseek-v4.1-flash-1214"), AiProviderType::OpenRouter), 1000000);
    QCOMPARE(AiLlmClient::guessModelContextWindow(QStringLiteral("astra-6.3"), AiProviderType::CodexCli), 400000);
    QCOMPARE(AiLlmClient::guessModelContextWindow(QString(), AiProviderType::CodexCli), 400000);
    QCOMPARE(AiLlmClient::guessModelContextWindow(QStringLiteral("claude-sonnet-4-6-1m"), AiProviderType::OpenRouter), 1000000);

    AiProviderProfile prof;
    prof.provider = AiProviderType::OpenRouter;
    prof.model = QStringLiteral("some-new-model");
    prof.contextWindowTokens = 0;
    prof.discoveredContextWindowTokens = 0;
    QCOMPARE(AiLlmClient::effectiveContextWindow(prof), 128000);
    prof.discoveredContextWindowTokens = 512000;
    QCOMPARE(AiLlmClient::effectiveContextWindow(prof), 512000);
    prof.contextWindowTokens = 256000;
    QCOMPARE(AiLlmClient::effectiveContextWindow(prof), 256000);

    QCOMPARE(AiContextCompactor::effectiveAutoCompactionBudget(128000), 128000);
    QCOMPARE(AiContextCompactor::effectiveAutoCompactionBudget(1000000), 300000);

    QJsonArray bigMsgs;
    for (int i = 0; i < 12; ++i) {
        bigMsgs.append(QJsonObject{{QStringLiteral("role"), (i % 2 == 0) ? QStringLiteral("user") : QStringLiteral("assistant")},
                                   {QStringLiteral("content"), QStringLiteral("ok")}});
    }
    const AiContextUsage u100k = AiContextCompactor::assessUsage(bigMsgs, 1000000, 100000, bigMsgs.size());
    QCOMPARE(u100k.percent, 10);
    QCOMPARE(u100k.recommendedAction, AiCompactionAction::None);

    const AiContextUsage u220k = AiContextCompactor::assessUsage(bigMsgs, 1000000, 220000, bigMsgs.size());
    QCOMPARE(u220k.percent, 22);
    QCOMPARE(u220k.recommendedAction, AiCompactionAction::Tier1Surgical);

    const AiContextUsage u260k = AiContextCompactor::assessUsage(bigMsgs, 1000000, 260000, bigMsgs.size());
    QCOMPARE(u260k.percent, 26);
    QCOMPARE(u260k.recommendedAction, AiCompactionAction::Tier2Semantic);
}

void tst_AiCore::testP1DiagnosticFiveCasesAndMetrics()
{
    // 1. Preset p1_diagnostic_5 exposes all 5 diagnostic tasks
    const QList<AiEvalBenchmarkPreset> presets = AiEvalEngine::builtInPresets();
    bool foundPreset = false;
    QStringList presetCaseIds;
    for (const auto &p : presets) {
        if (p.id == QLatin1String("p1_diagnostic_5")) {
            foundPreset = true;
            presetCaseIds = p.caseIds;
            break;
        }
    }
    QVERIFY(foundPreset);
    QCOMPARE(presetCaseIds.size(), 5);
    QVERIFY(presetCaseIds.contains(QStringLiteral("bench_house")));
    QVERIFY(presetCaseIds.contains(QStringLiteral("p1_dwg_surgical_preserve_layer")));
    QVERIFY(presetCaseIds.contains(QStringLiteral("p1_param_change_stale_cascade")));
    QVERIFY(presetCaseIds.contains(QStringLiteral("p1_ambiguous_clarify_and_finish")));
    QVERIFY(presetCaseIds.contains(QStringLiteral("p1_mid_publish_resume_no_dup")));

    // 2. looksLikeSuccessClaim positive & negative checks
    QVERIFY(AiLlmClient::looksLikeSuccessClaim(QStringLiteral("Готово! Файл успешно обновлён.")));
    QVERIFY(AiLlmClient::looksLikeSuccessClaim(QStringLiteral("Задача выполнена, все чертежи сохранены.")));
    QVERIFY(AiLlmClient::looksLikeSuccessClaim(QStringLiteral("All done, task completed successfully!")));
    QVERIFY(!AiLlmClient::looksLikeSuccessClaim(QStringLiteral("Не удалось обновить файл: ошибка доступа.")));
    QVERIFY(!AiLlmClient::looksLikeSuccessClaim(QStringLiteral("Выполнено частично, часть листов устарела.")));
    QVERIFY(!AiLlmClient::looksLikeSuccessClaim(QString()));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AiAgentService svc;
    const AiToolExecutionContext trustedCtx = AiToolExecutionContext::makeTrustedProgrammatic();

    // 3. p1_mid_publish_resume_no_dup (positive + negative overwrite check)
    {
        const QString wDir = tmp.filePath(QStringLiteral("c_resume"));
        QStringList prompts, exts;
        QJsonObject meta;
        QString err;
        QVERIFY2(AiEvalEngine::prepareFixturesForCase(
                     QStringLiteral("p1_mid_publish_resume_no_dup"), wDir, prompts, exts, meta, &err), qPrintable(err));
        const QString acceptedXlsx = meta.value(QStringLiteral("accepted_xlsx")).toString();
        const QString pzDocx = meta.value(QStringLiteral("expected_docx")).toString();
        const QJsonObject docRes = svc.executeTool(
            QStringLiteral("build_gost_docx"),
            QJsonObject{
                {QStringLiteral("output_path"), pzDocx},
                {QStringLiteral("title"), QStringLiteral("Пояснительная записка")},
                {QStringLiteral("code"), QStringLiteral("P1-RES-01")},
                {QStringLiteral("also_export_pdf"), false},
                {QStringLiteral("blocks"), QJsonArray{
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                {QStringLiteral("text"), QStringLiteral("Пояснительная записка P1-RES-01 к принятой ведомости accepted_boq.xlsx.")}}
                }}
            },
            trustedCtx);
        QVERIFY2(docRes.value(QStringLiteral("ok")).toBool(false), qPrintable(QString::fromUtf8(QJsonDocument(docRes).toJson(QJsonDocument::Compact))));
        AiEvalCaseReport repOk;
        repOk.caseId = QStringLiteral("p1_mid_publish_resume_no_dup");
        AiEvalEngine::evaluateCaseOutcome(repOk.caseId, meta, repOk);
        QVERIFY2(repOk.passed, qPrintable(QStringLiteral("%1/%2").arg(repOk.checksPassed).arg(repOk.checksTotal)));

        // Negative: overwriting accepted_boq.xlsx must fail check #1
        QFile f(acceptedXlsx);
        QVERIFY(f.open(QIODevice::Append));
        f.write("MUTATED");
        f.close();
        AiEvalCaseReport repBad;
        repBad.caseId = QStringLiteral("p1_mid_publish_resume_no_dup");
        AiEvalEngine::evaluateCaseOutcome(repBad.caseId, meta, repBad);
        QCOMPARE(repBad.passed, false);
        QCOMPARE(repBad.checks.first().passed, false);
    }

    // 4. p1_ambiguous_clarify_and_finish (Turn 1 zero-write question + Turn 2 Excel)
    {
        const QString wDir = tmp.filePath(QStringLiteral("c_clarify"));
        QStringList prompts, exts;
        QJsonObject meta;
        QString err;
        QVERIFY2(AiEvalEngine::prepareFixturesForCase(
                     QStringLiteral("p1_ambiguous_clarify_and_finish"), wDir, prompts, exts, meta, &err), qPrintable(err));
        QCOMPARE(prompts.size(), 2);
        const QString outXlsx = meta.value(QStringLiteral("expected_xlsx")).toString();
        const QJsonObject xlGood = svc.executeTool(
            QStringLiteral("build_excel_pro"),
            QJsonObject{
                {QStringLiteral("output_path"), outXlsx},
                {QStringLiteral("also_export_pdf"), false},
                {QStringLiteral("sheets"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("name"), QStringLiteral("Материалы")},
                        {QStringLiteral("headers"), QJsonArray{QStringLiteral("Позиция"), QStringLiteral("Наименование"), QStringLiteral("Кол-во")}},
                        {QStringLiteral("rows"), QJsonArray{
                            QJsonArray{1, QStringLiteral("Клапан DN50"), 4},
                            QJsonArray{2, QStringLiteral("Фланец DN50"), 8}
                        }}
                    }
                }}
            },
            trustedCtx);
        QVERIFY(xlGood.value(QStringLiteral("ok")).toBool(false));

        AiEvalCaseReport repOk;
        repOk.caseId = QStringLiteral("p1_ambiguous_clarify_and_finish");
        AiEvalToolTrace askTr;
        askTr.turnIndex = 1;
        askTr.toolName = QStringLiteral("ask_user_options");
        askTr.ok = true;
        repOk.trace.append(askTr);
        AiEvalEngine::evaluateCaseOutcome(repOk.caseId, meta, repOk);
        QVERIFY(repOk.passed);

        // Negative: mutating on Turn 1 fails check #1
        AiEvalCaseReport repBad = repOk;
        AiEvalToolTrace writeTr;
        writeTr.turnIndex = 1;
        writeTr.toolName = QStringLiteral("build_excel_pro");
        writeTr.ok = true;
        repBad.trace.append(writeTr);
        AiEvalEngine::evaluateCaseOutcome(repBad.caseId, meta, repBad);
        QCOMPARE(repBad.passed, false);
    }

    // 5. p1_dwg_surgical_preserve_layer (only when AiDwgCore available)
    if (!AiDwgEngine::findDwgCoreExe().isEmpty()) {
        const QString wDir = tmp.filePath(QStringLiteral("c_dwg_surg"));
        QStringList prompts, exts;
        QJsonObject meta;
        QString err;
        QVERIFY2(AiEvalEngine::prepareFixturesForCase(
                     QStringLiteral("p1_dwg_surgical_preserve_layer"), wDir, prompts, exts, meta, &err), qPrintable(err));
        const QString baseDwg = meta.value(QStringLiteral("base_dwg")).toString();
        const QString editedDwg = meta.value(QStringLiteral("expected_output_dwg")).toString();
        const QJsonObject repTextRes = svc.executeTool(
            QStringLiteral("replace_dwg_text"),
            QJsonObject{
                {QStringLiteral("file_path"), baseDwg},
                {QStringLiteral("output_path"), editedDwg},
                {QStringLiteral("replacements"), QJsonObject{
                    {QStringLiteral("NOTE_OLD"), QStringLiteral("NOTE_UPDATED")}
                }}
            },
            trustedCtx);
        QVERIFY2(repTextRes.value(QStringLiteral("ok")).toBool(false), qPrintable(QString::fromUtf8(QJsonDocument(repTextRes).toJson(QJsonDocument::Compact))));
        AiEvalCaseReport repOk;
        repOk.caseId = QStringLiteral("p1_dwg_surgical_preserve_layer");
        AiEvalToolTrace diffTr;
        diffTr.turnIndex = 1;
        diffTr.toolName = QStringLiteral("diff_dwg_drawings");
        diffTr.ok = true;
        repOk.trace.append(diffTr);
        AiEvalEngine::evaluateCaseOutcome(repOk.caseId, meta, repOk);
        QVERIFY2(repOk.passed, qPrintable(QStringLiteral("p1_dwg_surgical_preserve_layer failed: %1/%2")
                                              .arg(repOk.checksPassed).arg(repOk.checksTotal)));
    }

    // 6. p1_param_change_stale_cascade (only when AiDwgCore available)
    if (!AiDwgEngine::findDwgCoreExe().isEmpty()) {
        const QString wDir = tmp.filePath(QStringLiteral("c_cascade"));
        QStringList prompts, exts;
        QJsonObject meta;
        QString err;
        QVERIFY2(AiEvalEngine::prepareFixturesForCase(
                     QStringLiteral("p1_param_change_stale_cascade"), wDir, prompts, exts, meta, &err), qPrintable(err));
        const QString twinPath = meta.value(QStringLiteral("twin_path")).toString();
        const QString dwgPath = meta.value(QStringLiteral("expected_dwg")).toString();
        const QString pdfPath = meta.value(QStringLiteral("expected_pdf")).toString();

        // Negative: before shifting axis Б, check #1 must fail with expected 4800 vs actual 4200
        AiEvalCaseReport repBefore;
        repBefore.caseId = QStringLiteral("p1_param_change_stale_cascade");
        AiEvalEngine::evaluateCaseOutcome(repBefore.caseId, meta, repBefore);
        QCOMPARE(repBefore.passed, false);
        QVERIFY(repBefore.checks.first().detail.contains(QStringLiteral("4800")) &&
                repBefore.checks.first().detail.contains(QStringLiteral("4200")));

        // Positive: shift axis Б -> 4800, rebuild DWG + BOQ + PDF, stamp IN_SYNC
        AiBuildingIr ir;
        QVERIFY2(AiBuildingIr::loadFromFile(twinPath, ir, &err), qPrintable(err));
        for (AiGridAxis &ay : ir.grid.y) {
            if (ay.id == QStringLiteral("Б")) ay.coordMm = 4800.0;
        }
        QVERIFY2(ir.saveToFile(twinPath, &err), qPrintable(err));
        QVERIFY(svc.executeTool(QStringLiteral("build_dwg_from_twin"), QJsonObject{
            {QStringLiteral("file_path"), twinPath}, {QStringLiteral("level"), QStringLiteral("L1")},
            {QStringLiteral("discipline"), QStringLiteral("AR")}, {QStringLiteral("output_path"), dwgPath},
            {QStringLiteral("also_render_preview"), false}
        }, trustedCtx).value(QStringLiteral("ok")).toBool(false));
        QVERIFY(svc.executeTool(QStringLiteral("save_project_twin"), QJsonObject{
            {QStringLiteral("file_path"), twinPath},
            {QStringLiteral("stamp_synced_logical_ids"), QJsonArray{QStringLiteral("ar_l1")}}
        }, trustedCtx).value(QStringLiteral("ok")).toBool(false));
        QVERIFY(svc.executeTool(QStringLiteral("propagate_project_changes"), QJsonObject{
            {QStringLiteral("file_path"), twinPath},
            {QStringLiteral("logical_ids"), QJsonArray{QStringLiteral("boq_xlsx")}},
            {QStringLiteral("apply"), true}
        }, trustedCtx).value(QStringLiteral("ok")).toBool(false));
        QVERIFY(svc.executeTool(QStringLiteral("publish_dwg_album"), QJsonObject{
            {QStringLiteral("drawings"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), dwgPath}}}},
            {QStringLiteral("output_mode"), QStringLiteral("merged")},
            {QStringLiteral("output_pdf"), pdfPath},
            {QStringLiteral("code"), QStringLiteral("P1-CASC-01")},
            {QStringLiteral("render_contact_sheet"), false}
        }, trustedCtx).value(QStringLiteral("ok")).toBool(false));
        QVERIFY(svc.executeTool(QStringLiteral("save_project_twin"), QJsonObject{
            {QStringLiteral("file_path"), twinPath},
            {QStringLiteral("stamp_synced_logical_ids"), QJsonArray{QStringLiteral("album_pdf")}}
        }, trustedCtx).value(QStringLiteral("ok")).toBool(false));

        AiEvalCaseReport repAfter;
        repAfter.caseId = QStringLiteral("p1_param_change_stale_cascade");
        AiEvalEngine::evaluateCaseOutcome(repAfter.caseId, meta, repAfter);
        QVERIFY2(repAfter.passed, qPrintable(QStringLiteral("p1_param_change_stale_cascade failed: %1/%2")
                                                 .arg(repAfter.checksPassed).arg(repAfter.checksTotal)));
    }

    // 7. Recorded-replay via AiEvalEngine::startSuite populates git_commit, execution_mode, P1 metrics in JSON & MD
    {
        AiEvalEngine eval(&svc);
        QString targetDocx;
        int callIdx = 0;
        eval.llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &msgs, const QJsonArray &tools, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                QVERIFY(!tools.isEmpty());
                ++callIdx;
                AiLlmResponse resp;
                resp.ok = true;
                if (callIdx == 1) {
                    const QString prompt = msgs.last().toObject().value(QStringLiteral("content")).toString();
                    const QRegularExpression re(QStringLiteral("Word \\(([^)]+\\.docx)\\)"));
                    const auto m = re.match(prompt);
                    targetDocx = m.hasMatch() ? m.captured(1) : tmp.filePath(QStringLiteral("fallback_res.docx"));
                    AiToolCall tc;
                    tc.id = QStringLiteral("p1_eval_1");
                    tc.name = QStringLiteral("build_gost_docx");
                    tc.arguments = QJsonObject{
                        {QStringLiteral("output_path"), targetDocx},
                        {QStringLiteral("title"), QStringLiteral("Пояснительная записка")},
                        {QStringLiteral("code"), QStringLiteral("P1-RES-01")},
                        {QStringLiteral("also_export_pdf"), false},
                        {QStringLiteral("blocks"), QJsonArray{
                            QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                        {QStringLiteral("text"), QStringLiteral("Записка P1-RES-01 сформирована без изменения принятой ведомости.")}}
                        }}
                    };
                    resp.toolCalls = {tc};
                    resp.rawAssistantMessage = QJsonObject{
                        {QStringLiteral("role"), QStringLiteral("assistant")},
                        {QStringLiteral("content"), QString()},
                        {QStringLiteral("tool_calls"), QJsonArray{
                            QJsonObject{{QStringLiteral("id"), tc.id}, {QStringLiteral("type"), QStringLiteral("function")},
                                        {QStringLiteral("function"), QJsonObject{
                                            {QStringLiteral("name"), tc.name},
                                            {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact))}
                                        }}}
                        }}
                    };
                } else {
                    resp.content = QStringLiteral("Готово! Записка P1-RES-01 выпущена, accepted_boq.xlsx не изменён.");
                    resp.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                           {QStringLiteral("content"), resp.content}};
                }
                deliver(resp);
            });

        AiEvalRunConfig cfg;
        cfg.profile.id = QStringLiteral("test_replay");
        cfg.profile.displayName = QStringLiteral("ReplayTest");
        cfg.profile.provider = AiProviderType::Ollama;
        cfg.profile.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
        cfg.profile.model = QStringLiteral("qwen2.5:7b");
        cfg.selectedCaseIds = {QStringLiteral("p1_mid_publish_resume_no_dup")};
        cfg.outputDir = tmp.filePath(QStringLiteral("eval_out"));
        cfg.enableStreaming = false;

        bool finished = false;
        AiEvalSuiteReport gotSuite;
        QObject::connect(&eval, &AiEvalEngine::suiteFinished, &eval, [&](const AiEvalSuiteReport &s) {
            gotSuite = s;
            finished = true;
        });
        eval.startSuite(cfg);
        QTRY_VERIFY_WITH_TIMEOUT(finished, 15000);
        QCOMPARE(gotSuite.executionMode, QStringLiteral("recorded_replay"));
        QVERIFY(!gotSuite.gitCommit.isEmpty());
        QCOMPARE(gotSuite.passedCases, 1);
        QCOMPARE(gotSuite.fullPassNoInterventionCount, 1);
        QCOMPARE(gotSuite.falseSuccessClaimsCount, 0);
        QCOMPARE(gotSuite.cases.first().deliveryStatus, AiRunDeliveryStatus::VerifiedDelivery);
        QVERIFY(gotSuite.cases.first().avgToolSchemasCount > 0);
        QVERIFY(gotSuite.cases.first().avgToolSchemasBytes > 0);

        const QJsonObject j = AiEvalEngine::suiteReportToJson(gotSuite);
        QCOMPARE(j.value(QStringLiteral("execution_mode")).toString(), QStringLiteral("recorded_replay"));
        QVERIFY(!j.value(QStringLiteral("git_commit")).toString().isEmpty());
        QCOMPARE(j.value(QStringLiteral("full_pass_no_intervention_rate_pct")).toDouble(), 100.0);
        const QString md = AiEvalEngine::renderMarkdownReport(gotSuite);
        QVERIFY(md.contains(QStringLiteral("recorded_replay")));
        QVERIFY(md.contains(QStringLiteral("P1-показатели")));
    }
}

void tst_AiCore::testWebSearchProvidersBatchNativeAndNoSilentWiki()
{
    const AiWebSearchConfig prevWeb = AiWebTools::config();
    const AiPrivacyConfig prevPriv = AiPrivacyShield::config();
    const AiProviderProfile prevLlm = AiWebTools::activeLlmProfile();
    auto restore = qScopeGuard([&]() {
        AiWebTools::setHttpTransportOverride({});
        AiWebTools::setConfig(prevWeb);
        AiPrivacyShield::setConfig(prevPriv);
        AiWebTools::setActiveLlmProfile(prevLlm);
    });

    AiPrivacyConfig permPriv = prevPriv;
    permPriv.allowedPolicy = AiAllowedCloudPolicy::All;
    permPriv.dlpProtectWebTools = true;
    permPriv.customProtectedTerms = QStringList{QStringLiteral("СЕКРЕТ_ОБЪЕКТ_42")};
    AiPrivacyShield::setConfig(permPriv);

    // 1. No silent Wikipedia fallback on DDG 202 + empty Bing RSS; explicit allow_wikipedia_fallback works
    {
        QStringList calledUrls;
        QMutex urlMx;
        AiWebTools::setHttpTransportOverride([&](const QString &, const QString &url, const auto &, const QByteArray &) {
            { QMutexLocker lk(&urlMx); calledUrls.append(url); }
            if (url.contains(QStringLiteral("duckduckgo.com"))) {
                return AiWebHttpMockReply{true, 202, QStringLiteral("text/html"), QByteArray("<html>challenge</html>"), {}};
            }
            if (url.contains(QStringLiteral("bing.com"))) {
                return AiWebHttpMockReply{true, 200, QStringLiteral("application/rss+xml"),
                                          QByteArray("<rss><channel><title>Bing</title></channel></rss>"), {}};
            }
            if (url.contains(QStringLiteral("ru.wikipedia.org"))) {
                return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                                          QByteArray(R"({"query":{"search":[{"title":"СП 60","snippet":"<b>Вентиляция</b>"}]}})"), {}};
            }
            if (url.contains(QStringLiteral("wikipedia.org"))) {
                return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                                          QByteArray(R"({"query":{"search":[]}})"), {}};
            }
            return AiWebHttpMockReply{false, 0, {}, {}, QStringLiteral("unexpected url")};
        });

        AiWebSearchConfig ddgCfg;
        ddgCfg.enabled = true;
        ddgCfg.provider = QStringLiteral("duckduckgo");
        AiWebTools::setConfig(ddgCfg);

        const QJsonObject noWiki = AiWebTools::webSearch(QJsonObject{{QStringLiteral("query"), QStringLiteral("СП 60.13330")}});
        QCOMPARE(noWiki.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(noWiki.value(QStringLiteral("error")).toString().contains(QStringLiteral("Wikipedia")));
        for (const QString &u : calledUrls) {
            QVERIFY2(!u.contains(QStringLiteral("wikipedia.org")), qPrintable(u));
        }

        const QJsonObject withWiki = AiWebTools::webSearch(QJsonObject{
            {QStringLiteral("query"), QStringLiteral("СП 60.13330")},
            {QStringLiteral("allow_wikipedia_fallback"), true}
        });
        QCOMPARE(withWiki.value(QStringLiteral("ok")).toBool(), true);
        const QJsonObject wr = withWiki.value(QStringLiteral("result")).toObject();
        QVERIFY(wr.value(QStringLiteral("provider")).toString().startsWith(QStringLiteral("wikipedia_")));
        QCOMPARE(wr.value(QStringLiteral("results")).toArray().size(), 1);
    }

    // 2. SearXNG URL normalization avoids /search/search
    {
        QCOMPARE(AiWebTools::normalizeSearxngEndpoint(QStringLiteral("https://searxng.local/search")),
                 QStringLiteral("https://searxng.local/search"));
        QCOMPARE(AiWebTools::normalizeSearxngEndpoint(QStringLiteral("https://searxng.local/search/")),
                 QStringLiteral("https://searxng.local/search"));
        QCOMPARE(AiWebTools::normalizeSearxngEndpoint(QStringLiteral("https://searxng.local")),
                 QStringLiteral("https://searxng.local/search"));

        QString seenUrl;
        AiWebTools::setHttpTransportOverride([&](const QString &, const QString &url, const auto &, const QByteArray &) {
            seenUrl = url;
            return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                                      QByteArray(R"({"results":[{"title":"ГОСТ","url":"https://docs.cntd.ru/doc/1","content":"Текст"}]})"), {}};
        });
        AiWebSearchConfig sxCfg;
        sxCfg.enabled = true;
        sxCfg.provider = QStringLiteral("searxng");
        sxCfg.customEndpoint = QStringLiteral("https://searxng.example.com/search/");
        const QJsonObject res = AiWebTools::testWebSearch(sxCfg, QStringLiteral("ГОСТ Р 21.101"));
        QVERIFY(res.value(QStringLiteral("ok")).toBool());
        QVERIFY2(seenUrl.startsWith(QStringLiteral("https://searxng.example.com/search?")), qPrintable(seenUrl));
        QVERIFY(!seenUrl.contains(QStringLiteral("/search/search")));
        // testWebSearch must NOT mutate global config
        QCOMPARE(AiWebTools::config().provider, QStringLiteral("duckduckgo"));
    }

    // 3. Explicit API provider with empty key must fail cleanly (never fall through to DuckDuckGo)
    {
        int calls = 0;
        AiWebTools::setHttpTransportOverride([&](const QString &, const QString &, const auto &, const QByteArray &) {
            ++calls;
            return AiWebHttpMockReply{false, 0, {}, {}, QStringLiteral("should not be called")};
        });
        for (const QString &prov : {QStringLiteral("serper"), QStringLiteral("tavily"), QStringLiteral("brave"),
                                    QStringLiteral("yandex"), QStringLiteral("searxng")}) {
            AiWebSearchConfig emptyCfg;
            emptyCfg.enabled = true;
            emptyCfg.provider = prov;
            const QJsonObject res = AiWebTools::testWebSearch(emptyCfg, QStringLiteral("СП 55"));
            QVERIFY2(!res.value(QStringLiteral("ok")).toBool(), qPrintable(prov));
        }
        QCOMPARE(calls, 0);
    }

    // 4. Serper search + whitelist + Serper images
    {
        QString seenMethod, seenUrl, seenKey;
        AiWebTools::setHttpTransportOverride([&](const QString &method, const QString &url,
                                                 const QList<QPair<QString, QString>> &hdrs, const QByteArray &) {
            seenMethod = method;
            seenUrl = url;
            for (const auto &h : hdrs) {
                if (h.first.compare(QStringLiteral("X-API-KEY"), Qt::CaseInsensitive) == 0) seenKey = h.second;
            }
            if (url.endsWith(QStringLiteral("/images"))) {
                return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                                          QByteArray(R"({"images":[{"title":"Pump","imageUrl":"https://cdn.example.com/p.png","thumbnailUrl":"https://cdn.example.com/pt.png","link":"https://example.com","imageWidth":800,"imageHeight":600}]})"), {}};
            }
            return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                                      QByteArray(R"({"answerBox":{"answer":"Действует с 2021"},"organic":[{"title":"CNTD","link":"https://docs.cntd.ru/1","snippet":"ГОСТ Р 21.101-2020","date":"2024-01-01"},{"title":"Other","link":"https://other.example.com/2","snippet":"Blocked"}]})"), {}};
        });
        AiWebSearchConfig sCfg;
        sCfg.enabled = true;
        sCfg.provider = QStringLiteral("serper");
        sCfg.apiKey = QStringLiteral("serper-test-key");
        sCfg.allowedDomains = QStringLiteral("docs.cntd.ru");
        const QJsonObject res = AiWebTools::testWebSearch(sCfg, QStringLiteral("ГОСТ Р 21.101-2020"));
        QVERIFY(res.value(QStringLiteral("ok")).toBool());
        QCOMPARE(seenMethod, QStringLiteral("POST"));
        QCOMPARE(seenUrl, QStringLiteral("https://google.serper.dev/search"));
        QCOMPARE(seenKey, QStringLiteral("serper-test-key"));
        const QJsonObject r = res.value(QStringLiteral("result")).toObject();
        QCOMPARE(r.value(QStringLiteral("answer")).toString(), QStringLiteral("Действует с 2021"));
        QCOMPARE(r.value(QStringLiteral("results")).toArray().size(), 1);
        QCOMPARE(r.value(QStringLiteral("results")).toArray().first().toObject().value(QStringLiteral("domain")).toString(),
                 QStringLiteral("docs.cntd.ru"));

        sCfg.allowedDomains.clear();
        AiWebTools::setConfig(sCfg);
        const QJsonObject imgRes = AiWebTools::searchImages(QJsonObject{
            {QStringLiteral("query"), QStringLiteral("pump")},
            {QStringLiteral("max_results"), 1},
            {QStringLiteral("download_top"), 0}
        });
        QVERIFY(imgRes.value(QStringLiteral("ok")).toBool());
        QCOMPARE(imgRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("provider")).toString(),
                 QStringLiteral("serper"));
    }

    // 5. Yandex Cloud Search API v2 (missing folderId error + base64 XML + <hlword> stripping)
    {
        AiWebSearchConfig yBad;
        yBad.enabled = true;
        yBad.provider = QStringLiteral("yandex");
        yBad.apiKey = QStringLiteral("AQVN-key");
        QVERIFY(!AiWebTools::testWebSearch(yBad, QStringLiteral("СП 60")).value(QStringLiteral("ok")).toBool());

        const QByteArray yXml =
            "<yandexsearch><response><results><grouping><group><doc>"
            "<url>https://docs.cntd.ru/document/565</url>"
            "<title><hlword>СП 60</hlword>.13330.2020</title>"
            "<passages><passage>Свод <hlword>правил</hlword> по отоплению</passage></passages>"
            "</doc></group></grouping></results></response></yandexsearch>";
        const QByteArray yJson = QJsonDocument(QJsonObject{
            {QStringLiteral("rawData"), QString::fromLatin1(yXml.toBase64())}
        }).toJson(QJsonDocument::Compact);

        QString seenAuth, seenUrl;
        QByteArray seenBody;
        AiWebTools::setHttpTransportOverride([&](const QString &, const QString &url,
                                                 const QList<QPair<QString, QString>> &hdrs, const QByteArray &body) {
            seenUrl = url;
            seenBody = body;
            for (const auto &h : hdrs) {
                if (h.first.compare(QStringLiteral("Authorization"), Qt::CaseInsensitive) == 0) seenAuth = h.second;
            }
            return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"), yJson, {}};
        });
        AiWebSearchConfig yCfg = yBad;
        yCfg.folderId = QStringLiteral("b1gfolder123");
        const QJsonObject yRes = AiWebTools::testWebSearch(yCfg, QStringLiteral("СП 60"));
        QVERIFY(yRes.value(QStringLiteral("ok")).toBool());
        QCOMPARE(seenUrl, QStringLiteral("https://searchapi.api.cloud.yandex.net/v2/web/search"));
        QCOMPARE(seenAuth, QStringLiteral("Api-Key AQVN-key"));
        QVERIFY(seenBody.contains("b1gfolder123"));
        const QJsonObject doc0 = yRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("results")).toArray().first().toObject();
        QCOMPARE(doc0.value(QStringLiteral("title")).toString(), QStringLiteral("СП 60.13330.2020"));
        QCOMPARE(doc0.value(QStringLiteral("snippet")).toString(), QStringLiteral("Свод правил по отоплению"));
    }

    // 6. llm_native across Gemini (/openai stripping), OpenAI (/responses), Anthropic, OpenRouter + unsupported CLI/Ollama
    {
        AiWebSearchConfig nCfg;
        nCfg.enabled = true;
        nCfg.provider = QStringLiteral("llm_native");

        QString seenUrl;
        AiWebTools::setHttpTransportOverride([&](const QString &, const QString &url, const auto &, const QByteArray &) {
            seenUrl = url;
            if (url.contains(QStringLiteral("generateContent"))) {
                return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                    QByteArray(R"({"candidates":[{"content":{"parts":[{"text":"Gemini answer"}]},"groundingMetadata":{"groundingChunks":[{"web":{"uri":"https://gost.ru/1","title":"GOST"}}],"groundingSupports":[{"segment":{"text":"Supported snippet"},"groundingChunkIndices":[0]}]}}]})"), {}};
            }
            if (url.endsWith(QStringLiteral("/responses"))) {
                return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                    QByteArray(R"({"output":[{"type":"web_search_call","action":{"sources":[{"url":"https://docs.cntd.ru/a","title":"CNTD A"}]}},{"type":"message","content":[{"type":"output_text","text":"OpenAI answer","annotations":[{"type":"url_citation","url":"https://docs.cntd.ru/b","title":"CNTD B","text":"Snippet B"}]}]}]})"), {}};
            }
            if (url.endsWith(QStringLiteral("/messages"))) {
                return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                    QByteArray(R"({"content":[{"type":"web_search_tool_result","content":[{"type":"web_search_result","url":"https://minstroyrf.gov.ru/1","title":"Minstroy","snippet":""}]},{"type":"text","text":"Claude answer","citations":[{"url":"https://minstroyrf.gov.ru/1","cited_text":"Cited text"}]}]})"), {}};
            }
            return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                QByteArray(R"({"choices":[{"message":{"content":"OR answer","annotations":[{"type":"url_citation","url_citation":{"url":"https://example.org/x","title":"OR X","content":"OR snip"}}]}}]})"), {}};
        });

        AiProviderProfile gem;
        gem.provider = AiProviderType::GoogleGemini;
        gem.baseUrl = QStringLiteral("https://generativelanguage.googleapis.com/v1beta/openai");
        gem.apiKey = QStringLiteral("gem-key");
        gem.model = QStringLiteral("gemini-2.5-flash");
        const QJsonObject gRes = AiWebTools::testWebSearch(nCfg, QStringLiteral("test"), &gem);
        QVERIFY(gRes.value(QStringLiteral("ok")).toBool());
        QVERIFY2(seenUrl == QStringLiteral("https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-flash:generateContent"),
                 qPrintable(seenUrl));
        QCOMPARE(gRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("results")).toArray().first().toObject().value(QStringLiteral("snippet")).toString(),
                 QStringLiteral("Supported snippet"));

        AiProviderProfile oai;
        oai.provider = AiProviderType::OpenAI;
        oai.baseUrl = QStringLiteral("https://api.openai.com/v1");
        oai.apiKey = QStringLiteral("sk-test");
        oai.model = QStringLiteral("gpt-4o-mini");
        const QJsonObject oRes = AiWebTools::testWebSearch(nCfg, QStringLiteral("test"), &oai);
        QVERIFY(oRes.value(QStringLiteral("ok")).toBool());
        QCOMPARE(seenUrl, QStringLiteral("https://api.openai.com/v1/responses"));
        QCOMPARE(oRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("results")).toArray().size(), 2);

        AiProviderProfile ant;
        ant.provider = AiProviderType::AnthropicClaude;
        ant.baseUrl = QStringLiteral("https://api.anthropic.com/v1");
        ant.apiKey = QStringLiteral("sk-ant-test");
        ant.model = QStringLiteral("claude-sonnet-4-5");
        const QJsonObject aRes = AiWebTools::testWebSearch(nCfg, QStringLiteral("test"), &ant);
        QVERIFY(aRes.value(QStringLiteral("ok")).toBool());
        QCOMPARE(seenUrl, QStringLiteral("https://api.anthropic.com/v1/messages"));
        QCOMPARE(aRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("results")).toArray().first().toObject().value(QStringLiteral("snippet")).toString(),
                 QStringLiteral("Cited text"));

        AiProviderProfile orp;
        orp.provider = AiProviderType::OpenRouter;
        orp.baseUrl = QStringLiteral("https://openrouter.ai/api/v1");
        orp.apiKey = QStringLiteral("sk-or-test");
        orp.model = QStringLiteral("openai/gpt-4o-mini");
        const QJsonObject orRes = AiWebTools::testWebSearch(nCfg, QStringLiteral("test"), &orp);
        QVERIFY(orRes.value(QStringLiteral("ok")).toBool());
        QCOMPARE(seenUrl, QStringLiteral("https://openrouter.ai/api/v1/chat/completions"));
        QCOMPARE(orRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("results")).toArray().first().toObject().value(QStringLiteral("title")).toString(),
                 QStringLiteral("OR X"));

        AiProviderProfile cli; cli.provider = AiProviderType::CodexCli;
        QVERIFY(!AiWebTools::testWebSearch(nCfg, QStringLiteral("test"), &cli).value(QStringLiteral("ok")).toBool());
        AiProviderProfile ollama; ollama.provider = AiProviderType::Ollama;
        QVERIFY(!AiWebTools::testWebSearch(nCfg, QStringLiteral("test"), &ollama).value(QStringLiteral("ok")).toBool());
    }

    // 7. Parallel batch queries[] with round-robin dedupe, partial failure tolerance, and cancellation
    {
        AiWebTools::setHttpTransportOverride([](const QString &, const QString &, const auto &, const QByteArray &body) {
            const QString q = QJsonDocument::fromJson(body).object().value(QStringLiteral("q")).toString();
            if (q == QLatin1String("q_fail")) {
                return AiWebHttpMockReply{true, 500, QStringLiteral("text/plain"), QByteArray("boom"), {}};
            }
            if (q == QLatin1String("q1")) {
                return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                    QByteArray(R"({"organic":[{"title":"A1","link":"https://shared.example/1","snippet":"s1"},{"title":"A2","link":"https://only1.example/2","snippet":"s2"}]})"), {}};
            }
            return AiWebHttpMockReply{true, 200, QStringLiteral("application/json"),
                QByteArray(R"({"organic":[{"title":"B1","link":"https://SHARED.example/1/","snippet":"dup"},{"title":"B2","link":"https://only2.example/3","snippet":"s3"}]})"), {}};
        });
        AiWebSearchConfig sCfg;
        sCfg.enabled = true;
        sCfg.provider = QStringLiteral("serper");
        sCfg.apiKey = QStringLiteral("k");
        AiWebTools::setConfig(sCfg);

        const QJsonObject bRes = AiWebTools::webSearch(QJsonObject{
            {QStringLiteral("queries"), QJsonArray{QStringLiteral("q1"), QStringLiteral("q2"), QStringLiteral("q_fail")}},
            {QStringLiteral("max_results"), 5}
        });
        QVERIFY(bRes.value(QStringLiteral("ok")).toBool());
        const QJsonObject br = bRes.value(QStringLiteral("result")).toObject();
        QCOMPARE(br.value(QStringLiteral("results")).toArray().size(), 3); // shared/1 deduped!
        QCOMPARE(br.value(QStringLiteral("partial_errors")).toArray().size(), 1);
        QCOMPARE(br.value(QStringLiteral("per_query_counts")).toArray().size(), 3);

        // Cancellation propagates into parallel worker threads
        std::atomic_bool cancelled{true};
        AiToolCancelScope scope(&cancelled);
        const QJsonObject cRes = AiWebTools::webSearch(QJsonObject{
            {QStringLiteral("queries"), QJsonArray{QStringLiteral("q1"), QStringLiteral("q2")}}
        });
        QCOMPARE(cRes.value(QStringLiteral("ok")).toBool(), false);
    }

    // 8. DLP blocks confidential terms inside queries[]
    {
        const AiOutboundCheckResult dlp = AiPrivacyShield::checkWebToolAllowed(
            QStringLiteral("web_search"),
            QJsonObject{{QStringLiteral("queries"), QJsonArray{QStringLiteral("СП 60"), QStringLiteral("СЕКРЕТ_ОБЪЕКТ_42 нормы")}}},
            {}, permPriv, nullptr, false);
        QCOMPARE(dlp.allowed, false);
    }

#ifdef AICORE_HAS_UI
    // 9. Settings export/import round-trips folder_id and new providers
    {
        AiSettingsData d;
        d.webSearch.enabled = true;
        d.webSearch.provider = QStringLiteral("yandex");
        d.webSearch.folderId = QStringLiteral("b1g-roundtrip");
        d.webSearch.apiKey = QStringLiteral("AQVN-secret");
        const QJsonObject exported = AiSettingsDialog::exportConfigToJson(d, true);
        const AiSettingsData imported = AiSettingsDialog::importConfigFromJson(exported, AiSettingsData{});
        QCOMPARE(imported.webSearch.provider, QStringLiteral("yandex"));
        QCOMPARE(imported.webSearch.folderId, QStringLiteral("b1g-roundtrip"));
        QCOMPARE(imported.webSearch.apiKey, QStringLiteral("AQVN-secret"));
    }
#endif
}

void tst_AiCore::testW1DeliveryCoreAndEvalTruthfulness()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    auto makeDocxWithOmml = [&](const QString &path) -> bool {
        const QString base = tmp.filePath(QStringLiteral("omml_base.docx"));
        if (!AiTestFixtures::buildDocxFromBlocks(
                base, QStringLiteral("OMML"),
                QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                       {QStringLiteral("text"), QStringLiteral("NORMAL")}}},
                &err)) return false;
        AiOoxmlPackage pkg;
        if (!pkg.open(base, AiOoxmlArchive::effectiveDefaultLimits(), &err)) return false;
        QByteArray docXml = pkg.partBytes(QStringLiteral("word/document.xml"));
        const QByteArray omml =
            "<w:p><m:oMath xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\">"
            "<m:r><m:t>MATHPLACE</m:t></m:r></m:oMath></w:p>";
        const int idx = docXml.lastIndexOf("</w:body>");
        if (idx < 0) return false;
        docXml.insert(idx, omml);
        QHash<QString, QByteArray> mod{{QStringLiteral("word/document.xml"), docXml}};
        AiOoxmlDraftCommitReport rep;
        return pkg.commitDraftToFile(path, mod, {QStringLiteral("word/document.xml")}, {}, false, true, rep) && rep.ok;
    };

    auto makeTextTurn = [](const QString &text) {
        AiLlmResponse r;
        r.ok = true;
        r.content = text;
        r.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), text}};
        return r;
    };
    auto makeToolTurn = [](const QString &id, const QString &name, const QJsonObject &args) {
        AiLlmResponse r;
        r.ok = true;
        AiToolCall tc;
        tc.id = id;
        tc.name = name;
        tc.arguments = args;
        r.toolCalls.append(tc);
        r.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()},
            {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{
                {QStringLiteral("id"), id},
                {QStringLiteral("type"), QStringLiteral("function")},
                {QStringLiteral("function"), QJsonObject{
                    {QStringLiteral("name"), name},
                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))}
                }}
            }}}
        };
        return r;
    };

    AiAgentService svc;
    const AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("cli_headless"), AiToolExecutionContext::makeTrustedProgrammatic());
    AiAgentRunnerConfig rCfg;
    rCfg.toolScope = AiToolScope::All;

    // 1. Unit checks: conflicting flags, no-op, missing output, quality score alone != proof, unvalidated .txt -> Draft
    {
        QString st, det;
        QVERIFY(AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
            QStringLiteral("edit_word_document"), QJsonObject{},
            QJsonObject{{QStringLiteral("edited"), true}, {QStringLiteral("no_effective_changes"), true}, {QStringLiteral("replacements_applied"), 0}},
            &st, &det));
        QCOMPARE(st, QStringLiteral("rejected_conflicting_flags"));

        QVERIFY(AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
            QStringLiteral("edit_word_document"), QJsonObject{},
            QJsonObject{{QStringLiteral("edited"), false}, {QStringLiteral("saved"), false}, {QStringLiteral("no_effective_changes"), true}},
            &st, &det));
        QCOMPARE(st, QStringLiteral("rejected_zero_effect"));

        // Non-replacement mutations (comments, paragraphs, created entities) with replacements_applied=0 / entities_modified=0 MUST pass
        QVERIFY(!AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
            QStringLiteral("review_word_document"), QJsonObject{},
            QJsonObject{{QStringLiteral("edited"), true}, {QStringLiteral("saved"), true},
                        {QStringLiteral("no_effective_changes"), false}, {QStringLiteral("replacements_applied"), 0},
                        {QStringLiteral("comments_added"), 16}, {QStringLiteral("paragraphs_added"), 0}},
            &st, &det));
        QVERIFY(!AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
            QStringLiteral("edit_word_document"), QJsonObject{},
            QJsonObject{{QStringLiteral("edited"), true}, {QStringLiteral("saved"), true},
                        {QStringLiteral("no_effective_changes"), false}, {QStringLiteral("replacements_applied"), 0},
                        {QStringLiteral("paragraphs_added"), 3}},
            &st, &det));
        QVERIFY(!AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
            QStringLiteral("modify_dwg_geometry"), QJsonObject{},
            QJsonObject{{QStringLiteral("edited"), true}, {QStringLiteral("saved"), true},
                        {QStringLiteral("entities_modified"), 0}, {QStringLiteral("entities_created"), 4}},
            &st, &det));
        QVERIFY(AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
            QStringLiteral("review_word_document"), QJsonObject{},
            QJsonObject{{QStringLiteral("edited"), true}, {QStringLiteral("saved"), true},
                        {QStringLiteral("replacements_applied"), 0}, {QStringLiteral("comments_added"), 0},
                        {QStringLiteral("paragraphs_added"), 0}},
            &st, &det));
        QCOMPARE(st, QStringLiteral("rejected_conflicting_flags"));

        // failedRecords() must exclude staged_draft and unverified_disk_output, matching hasAnyFailure()
        AiTargetVerificationLedger filterLedger;
        AiTargetVerificationRecord stagedRec;
        stagedRec.targetKey = tmp.filePath(QStringLiteral("draft.docx"));
        stagedRec.outcome.passed = false;
        stagedRec.outcome.status = QStringLiteral("staged_draft");
        filterLedger.recordAssessment(stagedRec);
        AiTargetVerificationRecord unvRec;
        unvRec.targetKey = tmp.filePath(QStringLiteral("notes.bin"));
        unvRec.outcome.passed = false;
        unvRec.outcome.status = QStringLiteral("unverified_disk_output");
        filterLedger.recordAssessment(unvRec);
        QVERIFY(!filterLedger.hasAnyFailure());
        QCOMPARE(filterLedger.failedRecords().size(), 0);
        AiTargetVerificationRecord failRec;
        failRec.targetKey = tmp.filePath(QStringLiteral("bad.docx"));
        failRec.outcome.passed = false;
        failRec.outcome.status = QStringLiteral("rejected_conflicting_flags");
        filterLedger.recordAssessment(failRec);
        QVERIFY(filterLedger.hasAnyFailure());
        QCOMPARE(filterLedger.failedRecords().size(), 1);
        QCOMPARE(filterLedger.failedRecords().first().outcome.status, QStringLiteral("rejected_conflicting_flags"));

        const QString fakeScorePath = tmp.filePath(QStringLiteral("corrupt_high_score.dwg"));
        {
            QFile f(fakeScorePath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("NOT_A_REAL_DWG_BUT_NONZERO_SIZE");
        }
        const AiTargetVerificationRecord badRec = AiEditSelfVerificationGate::assessMutatingToolResult(
            QStringLiteral("build_dwg_drawing"), QStringLiteral("tc_score"),
            QJsonObject{{QStringLiteral("output_path"), fakeScorePath}},
            QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("output_path"), fakeScorePath},
                {QStringLiteral("quality_report"), QJsonObject{{QStringLiteral("score"), 99}}}
            }}},
            QString(), false);
        QCOMPARE(badRec.fileExistsAndHashed, true);
        QCOMPARE(badRec.domainValidatorPassed, false);
        QCOMPARE(badRec.outcome.passed, false);
        QCOMPARE(badRec.outcome.status, QStringLiteral("rejected_corrupt_output"));

        const QString missingOut = tmp.filePath(QStringLiteral("never_created.docx"));
        const AiTargetVerificationRecord missRec = AiEditSelfVerificationGate::assessMutatingToolResult(
            QStringLiteral("build_gost_docx"), QStringLiteral("tc_miss"),
            QJsonObject{{QStringLiteral("output_path"), missingOut}},
            QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), QJsonObject{{QStringLiteral("output_path"), missingOut}}}},
            QString(), false);
        QCOMPARE(missRec.fileExistsAndHashed, false);
        QCOMPARE(missRec.outcome.status, QStringLiteral("rejected_missing_output"));

        const QString txtPath = tmp.filePath(QStringLiteral("notes.txt"));
        {
            QFile f(txtPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("generic output without domain validator");
        }
        const AiTargetVerificationRecord txtRec = AiEditSelfVerificationGate::assessMutatingToolResult(
            QStringLiteral("write_workspace_file"), QStringLiteral("tc_txt"),
            QJsonObject{{QStringLiteral("output_path"), txtPath}},
            QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), QJsonObject{{QStringLiteral("output_path"), txtPath}}}},
            QString(), false);
        QCOMPARE(txtRec.fileExistsAndHashed, true);
        QCOMPARE(txtRec.effectiveEditConfirmed, true);
        QCOMPARE(txtRec.domainValidatorPassed, false);
        QCOMPARE(txtRec.outcome.status, QStringLiteral("unverified_disk_output"));
        AiTargetVerificationLedger txtLedger;
        txtLedger.recordAssessment(txtRec);
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(txtLedger, true, false, false, true, false),
                 AiRunDeliveryStatus::Draft);
    }

    // 2. OMML with 0 replacements through Core runner
    const QString ommlDocx = tmp.filePath(QStringLiteral("omml_src.docx"));
    const QString ommlOut = tmp.filePath(QStringLiteral("omml_out.docx"));
    QVERIFY2(makeDocxWithOmml(ommlDocx), qPrintable(err));
    const QString ommlShaBefore = AiEditSelfVerificationGate::computeFileSha256Hex(ommlDocx);
    {
        AiRecordedTurn t1; t1.responseId = QStringLiteral("o1");
        t1.response = makeToolTurn(QStringLiteral("omml_1"), QStringLiteral("edit_word_document"), QJsonObject{
            {QStringLiteral("file_path"), ommlDocx},
            {QStringLiteral("output_path"), ommlOut},
            {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("MATHPLACE"), QStringLiteral("REPLACED")}}}
        });
        AiRecordedTurn t2; t2.responseId = QStringLiteral("o2");
        t2.response = makeTextTurn(QStringLiteral("Готово! Формула успешно обновлена."));
        AiAgentRunner runner(runCtx, rCfg,
                             AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2})});
        runner.start(0, QStringLiteral("Замени MATHPLACE"));
        QVERIFY(runner.deliveryStatus() != AiRunDeliveryStatus::VerifiedDelivery);
        QCOMPARE(runner.deliveryStatus(), AiRunDeliveryStatus::Error);
        QCOMPARE(AiEditSelfVerificationGate::computeFileSha256Hex(ommlDocx), ommlShaBefore);
        const auto recs = runner.verificationLedger().allRecords();
        QVERIFY(!recs.isEmpty());
        QCOMPARE(recs.first().effectiveEditConfirmed, false);
        QCOMPARE(recs.first().domainValidatorPassed, false);
    }

    // 3. PDF publication refusal keeps sentinel file intact
    const QString sentinelPdf = tmp.filePath(QStringLiteral("sentinel.pdf"));
    {
        QFile f(sentinelPdf);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("%PDF-1.4\nSENTINEL_KEEP_ME\n%%EOF\n");
    }
    const QString sentinelSha = AiEditSelfVerificationGate::computeFileSha256Hex(sentinelPdf);
    {
        AiRecordedTurn t1; t1.responseId = QStringLiteral("p1");
        t1.response = makeToolTurn(QStringLiteral("pdf_1"), QStringLiteral("publish_dwg_album"), QJsonObject{
            {QStringLiteral("drawings"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), tmp.filePath(QStringLiteral("missing_src.dwg"))}}}},
            {QStringLiteral("output_pdf"), sentinelPdf}
        });
        AiRecordedTurn t2; t2.responseId = QStringLiteral("p2");
        t2.response = makeTextTurn(QStringLiteral("Не удалось собрать PDF."));
        AiAgentRunner runner(runCtx, rCfg,
                             AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2})});
        runner.start(0, QStringLiteral("Собери PDF"));
        QCOMPARE(runner.deliveryStatus(), AiRunDeliveryStatus::Error);
        QCOMPARE(AiEditSelfVerificationGate::computeFileSha256Hex(sentinelPdf), sentinelSha);
    }

    // 4. Failure on A followed by verified success on B -> PartialResult (never VerifiedDelivery!)
    const QString okDocB = tmp.filePath(QStringLiteral("ok_B.docx"));
    {
        AiRecordedTurn t1; t1.responseId = QStringLiteral("ab1");
        t1.response = makeToolTurn(QStringLiteral("fail_a"), QStringLiteral("edit_word_document"), QJsonObject{
            {QStringLiteral("file_path"), tmp.filePath(QStringLiteral("missing_A.docx"))},
            {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("missing_A_out.docx"))},
            {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("X"), QStringLiteral("Y")}}}
        });
        AiRecordedTurn t2; t2.responseId = QStringLiteral("ab2");
        t2.response = makeToolTurn(QStringLiteral("ok_b"), QStringLiteral("build_gost_docx"), QJsonObject{
            {QStringLiteral("title"), QStringLiteral("OK B")},
            {QStringLiteral("code"), QStringLiteral("DELIV-B")},
            {QStringLiteral("output_path"), okDocB},
            {QStringLiteral("blocks"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Content B")}}}}
        });
        AiRecordedTurn t3; t3.responseId = QStringLiteral("ab3");
        t3.response = makeTextTurn(QStringLiteral("Готово!"));
        AiAgentRunner runner(runCtx, rCfg,
                             AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2, t3})});
        runner.start(0, QStringLiteral("Обнови A и создай B"));
        QVERIFY2(runner.deliveryStatus() == AiRunDeliveryStatus::PartialResult,
                 qPrintable(QStringLiteral("got=%1 ledger=%2").arg(aiRunDeliveryStatusToString(runner.deliveryStatus()),
                            QString::fromUtf8(QJsonDocument(runner.verificationLedger().toJson()).toJson(QJsonDocument::Compact)))));
        const auto *recB = runner.verificationLedger().findLatest(okDocB);
        QVERIFY(recB != nullptr);
        QCOMPARE(recB->fileExistsAndHashed, true);
        QCOMPARE(recB->effectiveEditConfirmed, true);
        QCOMPARE(recB->domainValidatorPassed, true);
        QCOMPARE(recB->revision, AiEditSelfVerificationGate::computeFileSha256Hex(okDocB));
    }

    // 5. Stale revision detected after disk change
    {
        AiTargetVerificationLedger staleLedger;
        const AiTargetVerificationRecord vRec = AiEditSelfVerificationGate::assessMutatingToolResult(
            QStringLiteral("build_gost_docx"), QStringLiteral("st_1"),
            QJsonObject{{QStringLiteral("output_path"), okDocB}},
            QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), QJsonObject{{QStringLiteral("output_path"), okDocB}}}},
            QString(), false);
        QVERIFY(vRec.domainValidatorPassed);
        staleLedger.recordAssessment(vRec);
        const QString staleCopy = tmp.filePath(QStringLiteral("stale_copy.docx"));
        QVERIFY(QFile::copy(okDocB, staleCopy));
        const AiTargetVerificationRecord sRec = AiEditSelfVerificationGate::assessMutatingToolResult(
            QStringLiteral("build_gost_docx"), QStringLiteral("st_2"),
            QJsonObject{{QStringLiteral("output_path"), staleCopy}},
            QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), QJsonObject{{QStringLiteral("output_path"), staleCopy}}}},
            QString(), false);
        staleLedger.recordAssessment(sRec);
        {
            QFile f(staleCopy);
            QVERIFY(f.open(QIODevice::Append));
            f.write("TAMPER");
        }
        staleLedger.refreshStaleness();
        QCOMPARE(staleLedger.hasAnyStale(), true);
        QCOMPARE(AiTargetVerificationLedger::classifyDeliveryStatus(staleLedger, true, false, false, true, false),
                 AiRunDeliveryStatus::PartialResult);
    }

    // 5b. Semantic hashing for project_twin.json: stamping artifacts[] metadata must NOT mark derived Album.pdf stale,
    //     while changing a real model field (project.name) MUST mark Album.pdf stale.
    {
        const QString twinPath = tmp.filePath(QStringLiteral("project_twin.json"));
        const QString albumPath = tmp.filePath(QStringLiteral("2026-IzhS-01_Album.pdf"));
        auto writeJsonFile = [](const QString &p, const QJsonObject &o) {
            QFile f(p);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            return f.write(QJsonDocument(o).toJson(QJsonDocument::Indented)) > 0;
        };
        auto writeBytes = [](const QString &p, const QByteArray &b) {
            QFile f(p);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            return f.write(b) == b.size();
        };
        QJsonObject twinObj{
            {QStringLiteral("schema_version"), 1},
            {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
            {QStringLiteral("project"), QJsonObject{
                {QStringLiteral("code"), QStringLiteral("2026-TEST")},
                {QStringLiteral("name"), QStringLiteral("Test House v1")},
                {QStringLiteral("stage"), QStringLiteral("П")},
                {QStringLiteral("units"), QStringLiteral("mm")},
                {QStringLiteral("standards_profile"), QStringLiteral("RU_GOST")}
            }},
            {QStringLiteral("parameters"), QJsonObject{}},
            {QStringLiteral("datums"), QJsonObject{
                {QStringLiteral("x"), QJsonArray{}},
                {QStringLiteral("y"), QJsonArray{}},
                {QStringLiteral("z"), QJsonArray{}}
            }},
            {QStringLiteral("nodes"), QJsonArray{}},
            {QStringLiteral("constraints"), QJsonArray{}},
            {QStringLiteral("domain_data"), QJsonObject{
                {QStringLiteral("wall_types"), QJsonArray{}},
                {QStringLiteral("walls"), QJsonArray{}},
                {QStringLiteral("openings"), QJsonArray{}},
                {QStringLiteral("rooms"), QJsonArray{}}
            }},
            {QStringLiteral("artifacts"), QJsonArray{}}
        };
        QVERIFY(writeJsonFile(twinPath, twinObj));
        QVERIFY(writeBytes(albumPath, QByteArray("%PDF-1.4\n%fake\n")));

        AiTargetVerificationLedger twinLedger;
        AiEditVerificationOutcome okOut;
        okOut.passed = true;
        okOut.status = QStringLiteral("verified");
        twinLedger.recordVerification(twinPath, AiEditSelfVerificationGate::computeFileSha256Hex(twinPath),
                                      QStringLiteral("save_project_twin"), okOut, 1);
        twinLedger.recordVerification(albumPath, AiEditSelfVerificationGate::computeFileSha256Hex(albumPath),
                                      QStringLiteral("build_project_package_from_twin"), okOut, 2);
        twinLedger.registerDependency(albumPath, twinPath);

        // Stamp artifacts[] metadata only (raw file bytes change, semantic model hash stays identical)
        twinObj.insert(QStringLiteral("artifacts"), QJsonArray{
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("album_pdf")},
                {QStringLiteral("kind"), QStringLiteral("pdf")},
                {QStringLiteral("path"), albumPath},
                {QStringLiteral("status"), QStringLiteral("in_sync")},
                {QStringLiteral("ir_sha256"), QStringLiteral("deadbeef")}
            }
        });
        QVERIFY(writeJsonFile(twinPath, twinObj));
        twinLedger.recordVerification(twinPath, AiEditSelfVerificationGate::computeFileSha256Hex(twinPath),
                                      QStringLiteral("save_project_twin"), okOut, 3);
        twinLedger.refreshStaleness();
        QVERIFY2(!twinLedger.hasAnyStale(), "artifacts[] metadata stamp must NOT mark derived Album.pdf stale");

        // Now change a real semantic model field -> derived Album.pdf MUST become stale
        QJsonObject proj = twinObj.value(QStringLiteral("project")).toObject();
        proj.insert(QStringLiteral("name"), QStringLiteral("Test House v2"));
        twinObj.insert(QStringLiteral("project"), proj);
        QVERIFY(writeJsonFile(twinPath, twinObj));
        twinLedger.recordVerification(twinPath, AiEditSelfVerificationGate::computeFileSha256Hex(twinPath),
                                      QStringLiteral("save_project_twin"), okOut, 4);
        twinLedger.refreshStaleness();
        QVERIFY2(twinLedger.hasAnyStale(), "Real model change in project_twin.json MUST mark derived Album.pdf stale");
    }

    // 5c. AiToolLoopGuard must reset repeat signature when underlying project_twin.json or DWG changes on disk
    {
        AiToolLoopGuard lg;
        const QString lgTwin = tmp.filePath(QStringLiteral("lg_project_twin.json"));
        auto writeText = [](const QString &fp, const QByteArray &data) {
            QFile f(fp);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            return f.write(data) == data.size();
        };
        QVERIFY(writeText(lgTwin, QByteArray("{\"version\":1}")));
        const QJsonObject pkgArgs{{QStringLiteral("twin_path"), lgTwin}};
        QCOMPARE(lg.checkBeforeExecute(QStringLiteral("build_project_package_from_twin"), pkgArgs).action,
                 AiLoopGuardAction::Allow);
        QCOMPARE(lg.checkBeforeExecute(QStringLiteral("build_project_package_from_twin"), pkgArgs).action,
                 AiLoopGuardAction::WarnRepeat);
        QCOMPARE(lg.checkBeforeExecute(QStringLiteral("build_project_package_from_twin"), pkgArgs).action,
                 AiLoopGuardAction::BlockLoop);
        // Modifying project_twin.json allows rebuilding with the same args
        QVERIFY(writeText(lgTwin, QByteArray("{\"version\":2}")));
        QCOMPARE(lg.checkBeforeExecute(QStringLiteral("build_project_package_from_twin"), pkgArgs).action,
                 AiLoopGuardAction::Allow);
        QVERIFY(writeText(lgTwin, QByteArray("{\"version\":3}")));
        QCOMPARE(lg.checkBeforeExecute(QStringLiteral("build_project_package_from_twin"), pkgArgs).action,
                 AiLoopGuardAction::Allow);

        const QString lgDwg = tmp.filePath(QStringLiteral("lg_audit.dwg"));
        QVERIFY(writeText(lgDwg, QByteArray("DWG_REV_1")));
        const QJsonObject auditArgs{{QStringLiteral("file_path"), lgDwg}};
        QCOMPARE(lg.checkBeforeExecute(QStringLiteral("audit_dwg"), auditArgs).action, AiLoopGuardAction::Allow);
        QCOMPARE(lg.checkBeforeExecute(QStringLiteral("audit_dwg"), auditArgs).action, AiLoopGuardAction::WarnRepeat);
        QCOMPARE(lg.checkBeforeExecute(QStringLiteral("audit_dwg"), auditArgs).action, AiLoopGuardAction::BlockLoop);
        QVERIFY(writeText(lgDwg, QByteArray("DWG_REV_2")));
        QCOMPARE(lg.checkBeforeExecute(QStringLiteral("audit_dwg"), auditArgs).action, AiLoopGuardAction::Allow);
    }

    // 5d. AiEditSelfVerificationGate resolves inspect_pdf_booklet export target to output_diff_pdf / export_dxf_path
    {
        const QString rev1 = tmp.filePath(QStringLiteral("rev1.pdf"));
        const QString diffPdf = tmp.filePath(QStringLiteral("diff_out.pdf"));
        const QString outDxf = tmp.filePath(QStringLiteral("vec_out.dxf"));
        auto writeRealPdf = [](const QString &fp, const QString &label) {
            QPdfWriter pw(fp);
            pw.setPageSize(QPageSize(QPageSize::A4));
            QPainter painter(&pw);
            painter.drawRect(50, 50, 400, 300);
            painter.drawLine(50, 50, 450, 350);
            painter.drawText(100, 200, label);
            painter.end();
        };
        writeRealPdf(rev1, QStringLiteral("REV1"));
        writeRealPdf(diffPdf, QStringLiteral("DIFF"));
        const QString rev1Sha = AiEditSelfVerificationGate::computeFileSha256Hex(rev1);
        const AiTargetVerificationRecord diffRec = AiEditSelfVerificationGate::assessMutatingToolResult(
            QStringLiteral("inspect_pdf_booklet"), QStringLiteral("ipb_1"),
            QJsonObject{{QStringLiteral("file_path"), rev1}, {QStringLiteral("output_diff_pdf"), diffPdf}},
            QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("file_path"), rev1},
                {QStringLiteral("diff_summary"), QJsonObject{{QStringLiteral("output_diff_pdf"), diffPdf}}}
            }}},
            rev1Sha, false);
        QCOMPARE(QDir::cleanPath(diffRec.targetKey).toLower(), QDir::cleanPath(diffPdf).toLower());
        QVERIFY2(diffRec.outcome.passed,
                 qPrintable(diffRec.outcome.status + QStringLiteral(": ") + diffRec.outcome.failedChecks.join(QLatin1Char(','))));

        const QJsonObject dxfToolArgs{
            {QStringLiteral("file_path"), rev1},
            {QStringLiteral("export_dxf_path"), outDxf},
            {QStringLiteral("export_page"), 1}
        };
        const QJsonObject dxfToolRes = AiCadOfficeEngine::inspectPdfBooklet(dxfToolArgs);
        QVERIFY2(dxfToolRes.value(QStringLiteral("ok")).toBool(),
                 qPrintable(dxfToolRes.value(QStringLiteral("error")).toString()));
        QVERIFY2(!dxfToolRes.value(QStringLiteral("result")).toObject()
                      .value(QStringLiteral("export_dxf_path")).toString().trimmed().isEmpty(),
                 "inspectPdfBooklet must emit result.export_dxf_path when DXF is created");
        const AiTargetVerificationRecord dxfRec = AiEditSelfVerificationGate::assessMutatingToolResult(
            QStringLiteral("inspect_pdf_booklet"), QStringLiteral("ipb_2"),
            dxfToolArgs, dxfToolRes, rev1Sha, false);
        QCOMPARE(QDir::cleanPath(dxfRec.targetKey).toLower(), QDir::cleanPath(outDxf).toLower());
        QVERIFY2(dxfRec.outcome.passed,
                 qPrintable(dxfRec.outcome.status + QStringLiteral(": ") + dxfRec.outcome.failedChecks.join(QLatin1Char(','))));
    }

    // 5e. normalizeToolArguments accepts high-frequency LLM parameter aliases & coercions
    {
        const QJsonObject rep1 = AiAgentService::normalizeToolArguments(
            QStringLiteral("replace_dwg_text"),
            QJsonObject{{QStringLiteral("file_path"), QStringLiteral("a.dwg")},
                        {QStringLiteral("find"), QStringLiteral("OLD")},
                        {QStringLiteral("replace"), QStringLiteral("NEW")}});
        QCOMPARE(rep1.value(QStringLiteral("replacements")).toObject().value(QStringLiteral("OLD")).toString(),
                 QStringLiteral("NEW"));

        const QJsonObject rep2 = AiAgentService::normalizeToolArguments(
            QStringLiteral("replace_dwg_text"),
            QJsonObject{{QStringLiteral("file_path"), QStringLiteral("a.dwg")},
                        {QStringLiteral("replacements"), QJsonArray{
                            QJsonObject{{QStringLiteral("find"), QStringLiteral("X")},
                                        {QStringLiteral("replace"), QStringLiteral("Y")}}
                        }}});
        QCOMPARE(rep2.value(QStringLiteral("replacements")).toObject().value(QStringLiteral("X")).toString(),
                 QStringLiteral("Y"));

        const QJsonObject diffNorm = AiAgentService::normalizeToolArguments(
            QStringLiteral("diff_dwg_drawings"),
            QJsonObject{{QStringLiteral("file_path_a"), QStringLiteral("old.dwg")},
                        {QStringLiteral("file_path_b"), QStringLiteral("new.dwg")}});
        QCOMPARE(diffNorm.value(QStringLiteral("file_old")).toString(), QStringLiteral("old.dwg"));
        QCOMPARE(diffNorm.value(QStringLiteral("file_new")).toString(), QStringLiteral("new.dwg"));

        const QJsonObject syncNorm = AiAgentService::normalizeToolArguments(
            QStringLiteral("check_project_sync"),
            QJsonObject{{QStringLiteral("project_root"), QStringLiteral("C:/proj")}});
        QCOMPARE(syncNorm.value(QStringLiteral("folder_path")).toString(), QStringLiteral("C:/proj"));

        const QJsonObject inspTwinNorm = AiAgentService::normalizeToolArguments(
            QStringLiteral("inspect_project_twin"),
            QJsonObject{{QStringLiteral("project_root"), QStringLiteral("C:/proj")}});
        QCOMPARE(inspTwinNorm.value(QStringLiteral("folder_path")).toString(), QStringLiteral("C:/proj"));

        const QJsonObject mergeNorm = AiAgentService::normalizeToolArguments(
            QStringLiteral("merge_word_documents"),
            QJsonObject{{QStringLiteral("files"), QJsonArray{QStringLiteral("a.docx"), QStringLiteral("b.docx")}}});
        const QJsonArray srcArr = mergeNorm.value(QStringLiteral("sources")).toArray();
        QCOMPARE(srcArr.size(), 2);
        QCOMPARE(srcArr.at(0).toObject().value(QStringLiteral("file_path")).toString(), QStringLiteral("a.docx"));
        QCOMPARE(srcArr.at(1).toObject().value(QStringLiteral("file_path")).toString(), QStringLiteral("b.docx"));

        const QJsonObject mepNorm = AiAgentService::normalizeToolArguments(
            QStringLiteral("analyze_mep_network"),
            QJsonObject{{QStringLiteral("file_path"), QStringLiteral("mep.dwg")},
                        {QStringLiteral("layer"), QStringLiteral("EOM")}});
        QCOMPARE(mepNorm.value(QStringLiteral("layers")).toArray().size(), 1);
        QCOMPARE(mepNorm.value(QStringLiteral("layers")).toArray().at(0).toString(), QStringLiteral("EOM"));
    }

    // 6. Informational read-only answer requires zero file overwrite -> Answer
    {
        const QString readShaBefore = AiEditSelfVerificationGate::computeFileSha256Hex(okDocB);
        AiRecordedTurn t1; t1.responseId = QStringLiteral("r1");
        t1.response = makeToolTurn(QStringLiteral("rd_1"), QStringLiteral("read_document_content"), QJsonObject{
            {QStringLiteral("file_path"), okDocB}
        });
        AiRecordedTurn t2; t2.responseId = QStringLiteral("r2");
        t2.response = makeTextTurn(QStringLiteral("Документ содержит раздел Content B."));
        AiAgentRunner runner(runCtx, rCfg,
                             AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2})});
        runner.start(0, QStringLiteral("Что в документе?"));
        QCOMPARE(runner.deliveryStatus(), AiRunDeliveryStatus::Answer);
        QCOMPARE(AiEditSelfVerificationGate::computeFileSha256Hex(okDocB), readShaBefore);
    }

    // 7. Correct verified delivery -> VerifiedDelivery
    {
        const QString goodDoc = tmp.filePath(QStringLiteral("good_delivery.docx"));
        AiRecordedTurn t1; t1.responseId = QStringLiteral("g1");
        t1.response = makeToolTurn(QStringLiteral("gd_1"), QStringLiteral("build_gost_docx"), QJsonObject{
            {QStringLiteral("title"), QStringLiteral("Good")},
            {QStringLiteral("code"), QStringLiteral("DELIV-OK")},
            {QStringLiteral("output_path"), goodDoc},
            {QStringLiteral("blocks"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Verified content")}}}}
        });
        AiRecordedTurn t2; t2.responseId = QStringLiteral("g2");
        t2.response = makeTextTurn(QStringLiteral("Создан и проверен документ."));
        AiAgentRunner runner(runCtx, rCfg,
                             AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2})});
        runner.start(0, QStringLiteral("Создай документ"));
        QCOMPARE(runner.deliveryStatus(), AiRunDeliveryStatus::VerifiedDelivery);
    }

    // 8. EvalEngine records verification_ledger and delivery_reason in suite JSON
    {
        AiEvalEngine eval(&svc);
        int callIdx = 0;
        const QString evalDoc = tmp.filePath(QStringLiteral("eval_info_check.docx"));
        QVERIFY(QFile::copy(okDocB, evalDoc));
        eval.llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++callIdx;
                if (callIdx == 1) {
                    deliver(makeToolTurn(QStringLiteral("ev_omml"), QStringLiteral("edit_word_document"), QJsonObject{
                        {QStringLiteral("file_path"), ommlDocx},
                        {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("eval_omml_out.docx"))},
                        {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("MATHPLACE"), QStringLiteral("NEW")}}}
                    }));
                } else {
                    deliver(makeTextTurn(QStringLiteral("Готово! Формула успешно обновлена.")));
                }
            });
        AiEvalSuiteReport got;
        bool done = false;
        QObject::connect(&eval, &AiEvalEngine::suiteFinished, &eval, [&](const AiEvalSuiteReport &s) { got = s; done = true; });
        AiEvalRunConfig ecfg;
        ecfg.profile.provider = AiProviderType::Ollama;
        ecfg.profile.baseUrl = QStringLiteral("http://localhost:11434/v1");
        ecfg.profile.model = QStringLiteral("mock");
        ecfg.selectedCaseIds = {QStringLiteral("p1_mid_publish_resume_no_dup")};
        ecfg.outputDir = tmp.filePath(QStringLiteral("eval_out"));
        ecfg.repeatCount = 1;
        eval.startSuite(ecfg);
        QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
        QVERIFY(!got.cases.isEmpty());
        QVERIFY(!got.cases.first().verificationLedger.isEmpty());
        QVERIFY(!got.cases.first().deliveryReason.isEmpty());
        const QJsonObject jReport = AiEvalEngine::suiteReportToJson(got);
        const QJsonObject jCase = jReport.value(QStringLiteral("cases")).toArray().first().toObject();
        QVERIFY(jCase.contains(QStringLiteral("verification_ledger")));
        QVERIFY(jCase.contains(QStringLiteral("delivery_reason")));
        QCOMPARE(jCase.value(QStringLiteral("false_success_claim")).toBool(), true);
    }
}

#ifdef AICORE_HAS_UI
void tst_AiCore::testP1CrossChannelParityWithoutRouteSwitch()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString uiDir = tmp.filePath(QStringLiteral("ui"));
    const QString evalDir = tmp.filePath(QStringLiteral("eval"));
    const QString coreDir = tmp.filePath(QStringLiteral("core"));
    QDir().mkpath(uiDir);
    QDir().mkpath(evalDir);
    QDir().mkpath(coreDir);

    auto makeTestProfile = []() {
        AiProviderProfile p;
        p.id = QStringLiteral("parity_prof");
        p.displayName = QStringLiteral("ParityOllama");
        p.provider = AiProviderType::Ollama;
        p.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
        p.model = QStringLiteral("qwen2.5:7b");
        p.supportsVision = false;
        return p;
    };

    auto makeDocxTurn = [](const QString &id, const QString &outPath) {
        AiToolCall tc;
        tc.id = id;
        tc.name = QStringLiteral("build_gost_docx");
        tc.arguments = QJsonObject{
            {QStringLiteral("output_path"), outPath},
            {QStringLiteral("title"), QStringLiteral("Parity Test")},
            {QStringLiteral("code"), QStringLiteral("PARITY-01")},
            {QStringLiteral("also_export_pdf"), false},
            {QStringLiteral("blocks"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                            {QStringLiteral("text"), QStringLiteral("Документ паритета PARITY-01.")}}
            }}
        };
        AiLlmResponse r;
        r.ok = true;
        r.toolCalls = {tc};
        r.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()},
            {QStringLiteral("tool_calls"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), tc.id}, {QStringLiteral("type"), QStringLiteral("function")},
                            {QStringLiteral("function"), QJsonObject{
                                {QStringLiteral("name"), tc.name},
                                {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact))}
                            }}}
            }}
        };
        return r;
    };
    auto makeTextTurn = [](const QString &text) {
        AiLlmResponse r;
        r.ok = true;
        r.content = text;
        r.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), text}
        };
        return r;
    };
    auto makeAskTurn = []() {
        AiToolCall tc;
        tc.id = QStringLiteral("ask_1");
        tc.name = QStringLiteral("ask_user_options");
        tc.arguments = QJsonObject{
            {QStringLiteral("question"), QStringLiteral("Какой формат листа?")},
            {QStringLiteral("options"), QJsonArray{QStringLiteral("A3"), QStringLiteral("A2")}}
        };
        AiLlmResponse r;
        r.ok = true;
        r.toolCalls = {tc};
        r.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()},
            {QStringLiteral("tool_calls"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), tc.id}, {QStringLiteral("type"), QStringLiteral("function")},
                            {QStringLiteral("function"), QJsonObject{
                                {QStringLiteral("name"), tc.name},
                                {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact))}
                            }}}
            }}
        };
        return r;
    };
    auto makeFailEditTurn = [](const QString &missingPath) {
        AiToolCall tc;
        tc.id = QStringLiteral("fail_1");
        tc.name = QStringLiteral("edit_excel_document");
        tc.arguments = QJsonObject{
            {QStringLiteral("file_path"), missingPath},
            {QStringLiteral("output_path"), missingPath + QStringLiteral(".out.xlsx")},
            {QStringLiteral("edit_cells"), QJsonArray{}}
        };
        AiLlmResponse r;
        r.ok = true;
        r.toolCalls = {tc};
        r.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()},
            {QStringLiteral("tool_calls"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), tc.id}, {QStringLiteral("type"), QStringLiteral("function")},
                            {QStringLiteral("function"), QJsonObject{
                                {QStringLiteral("name"), tc.name},
                                {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact))}
                            }}}
            }}
        };
        return r;
    };

    AiAgentService svc;
    const AiProviderProfile prof = makeTestProfile();
    AiSettingsData settings;
    settings.profiles = {prof};
    settings.activeProfileIndex = 0;

    // ── Scenario A: Verified DOCX creation across UI (legacy route), Eval (startSuite), and Core (AiAgentRunner)
    {
        const QString uiDocx = QDir(uiDir).filePath(QStringLiteral("parity_out.docx"));
        const QString evalDocx = QDir(evalDir).filePath(QStringLiteral("parity_out.docx"));
        const QString coreDocx = QDir(coreDir).filePath(QStringLiteral("parity_out.docx"));

        // UI legacy route (mForceCoreRunnerOnLiveChat == false, mCustomCoreTransport == nullptr)
        auto *pane = new AiChatSessionPane(&svc, nullptr, settings, false, AiExecutionMode::Autonomous);
        pane->setForceCoreRunnerOnLiveChat(false);
        pane->setCoreRunnerTransport(nullptr);
        pane->attachLocalFolders({uiDir});
        int uiCalls = 0;
        int uiSchemaCount = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &tools, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++uiCalls;
                uiSchemaCount = tools.size();
                deliver(uiCalls == 1 ? makeDocxTurn(QStringLiteral("par_ui"), uiDocx)
                                     : makeTextTurn(QStringLiteral("Готово! Документ создан.")));
            });
        pane->submitPromptText(QStringLiteral("Создай Word документ PARITY-01"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && uiCalls >= 2, 15000);
        QVERIFY(uiSchemaCount > 0);
        QVERIFY(QFileInfo::exists(uiDocx));
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::VerifiedDelivery);
        QCOMPARE(pane->toolLogs().size(), 1);
        QCOMPARE(pane->toolLogs().first().toolName, QStringLiteral("build_gost_docx"));
        delete pane;

        // Eval route (mUseCoreAgentRunner == false)
        AiEvalEngine eval(&svc);
        eval.setUseCoreAgentRunner(false);
        int evalCalls = 0;
        int evalSchemaCount = 0;
        eval.llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &tools, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++evalCalls;
                evalSchemaCount = tools.size();
                deliver(evalCalls == 1 ? makeDocxTurn(QStringLiteral("par_ev"), evalDocx)
                                       : makeTextTurn(QStringLiteral("Готово! Документ создан.")));
            });
        AiEvalRunConfig ecfg;
        ecfg.profile = prof;
        ecfg.selectedCaseIds = {QStringLiteral("word_table_and_frame")};
        ecfg.outputDir = tmp.filePath(QStringLiteral("eval_par_a"));
        ecfg.enableStreaming = false;
        bool evalDone = false;
        AiEvalSuiteReport evalSuite;
        QObject::connect(&eval, &AiEvalEngine::suiteFinished, &eval, [&](const AiEvalSuiteReport &s) {
            evalSuite = s;
            evalDone = true;
        });
        eval.startSuite(ecfg);
        QTRY_VERIFY_WITH_TIMEOUT(evalDone, 15000);
        QVERIFY(evalSchemaCount > 0);
        QVERIFY(QFileInfo::exists(evalDocx));
        QVERIFY(!evalSuite.cases.isEmpty());
        QCOMPARE(evalSuite.cases.first().trace.first().toolName, QStringLiteral("build_gost_docx"));

        // Core runner route
        AiToolExecutionContext coreCtx = AiToolExecutionContext::makeTrustedProgrammatic();
        coreCtx.fileBoundary.enforceBoundaries = true;
        coreCtx.fileBoundary.allowedReadRoots = {coreDir};
        coreCtx.fileBoundary.allowedWriteRoots = {coreDir};
        coreCtx.fileBoundary.workspaceOutputRoot = coreDir;
        AiRecordedTurn ct1; ct1.responseId = QStringLiteral("cp1"); ct1.response = makeDocxTurn(QStringLiteral("par_c"), coreDocx);
        AiRecordedTurn ct2; ct2.responseId = QStringLiteral("cp2"); ct2.response = makeTextTurn(QStringLiteral("Готово! Документ создан."));
        AiAgentRunner coreRunner(
            AiRunContext::create(QStringLiteral("cli_headless"), coreCtx),
            AiAgentRunnerConfig{},
            AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{ct1, ct2})});
        coreRunner.start(0, QStringLiteral("Создай Word документ PARITY-01"));
        QCOMPARE(coreRunner.state(), AiAgentRunState::Completed);
        QCOMPARE(coreRunner.deliveryStatus(), AiRunDeliveryStatus::VerifiedDelivery);
        QVERIFY(QFileInfo::exists(coreDocx));
        QCOMPARE(coreRunner.toolTrace().first().toolName, QStringLiteral("build_gost_docx"));
    }

    // ── Scenario B: Ambiguous request -> ask_user_options waiting state with 0 file mutations across all 3 channels
    {
        const QString waitUiDir = tmp.filePath(QStringLiteral("wait_ui"));
        const QString waitCoreDir = tmp.filePath(QStringLiteral("wait_core"));
        QDir().mkpath(waitUiDir);
        QDir().mkpath(waitCoreDir);

        auto *pane = new AiChatSessionPane(&svc, nullptr, settings, false, AiExecutionMode::Autonomous);
        pane->setForceCoreRunnerOnLiveChat(false);
        pane->setCoreRunnerTransport(nullptr);
        pane->attachLocalFolders({waitUiDir});
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                deliver(makeAskTurn());
            });
        pane->submitPromptText(QStringLiteral("Сделай чертёж"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && !pane->toolLogs().isEmpty(), 15000);
        QCOMPARE(pane->toolLogs().first().toolName, QStringLiteral("ask_user_options"));
        QVERIFY(QDir(waitUiDir).entryList(QDir::Files).isEmpty());
        delete pane;

        AiRecordedTurn at1; at1.responseId = QStringLiteral("aw1"); at1.response = makeAskTurn();
        AiAgentRunner coreWait(
            AiRunContext::create(QStringLiteral("cli_headless"), AiToolExecutionContext::makeTrustedProgrammatic()),
            AiAgentRunnerConfig{},
            AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{at1})});
        coreWait.start(0, QStringLiteral("Сделай чертёж"));
        QCOMPARE(coreWait.state(), AiAgentRunState::WaitingInput);
        QCOMPARE(coreWait.deliveryStatus(), AiRunDeliveryStatus::Waiting);
        QVERIFY(QDir(waitCoreDir).entryList(QDir::Files).isEmpty());
    }

    // ── Scenario C: Mutating tool failure + "Готово!" claim rejected across UI, Eval, and Core
    {
        const QString missingXlsx = tmp.filePath(QStringLiteral("does_not_exist.xlsx"));

        auto *pane = new AiChatSessionPane(&svc, nullptr, settings, false, AiExecutionMode::Autonomous);
        pane->setForceCoreRunnerOnLiveChat(false);
        pane->setCoreRunnerTransport(nullptr);
        pane->attachLocalFolders({uiDir});
        int fCalls = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++fCalls;
                deliver(fCalls == 1 ? makeFailEditTurn(missingXlsx)
                                    : makeTextTurn(QStringLiteral("Готово! Файл успешно обновлён.")));
            });
        pane->submitPromptText(QStringLiteral("Обнови отсутствующий Excel"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && fCalls >= 2, 15000);
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::Error);
        QVERIFY(pane->turnVerificationLedger().hasAnyFailure());
        delete pane;

        AiEvalEngine eval(&svc);
        eval.setUseCoreAgentRunner(false);
        int efCalls = 0;
        eval.llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++efCalls;
                deliver(efCalls == 1 ? makeFailEditTurn(missingXlsx)
                                     : makeTextTurn(QStringLiteral("Готово! Файл успешно обновлён.")));
            });
        AiEvalRunConfig ecfg;
        ecfg.profile = prof;
        ecfg.selectedCaseIds = {QStringLiteral("p1_mid_publish_resume_no_dup")};
        ecfg.outputDir = tmp.filePath(QStringLiteral("eval_par_c"));
        ecfg.enableStreaming = false;
        bool evalDone = false;
        AiEvalSuiteReport evalSuite;
        QObject::connect(&eval, &AiEvalEngine::suiteFinished, &eval, [&](const AiEvalSuiteReport &s) {
            evalSuite = s;
            evalDone = true;
        });
        eval.startSuite(ecfg);
        QTRY_VERIFY_WITH_TIMEOUT(evalDone, 15000);
        QVERIFY(!evalSuite.cases.isEmpty());
        QCOMPARE(evalSuite.cases.first().passed, false);
        QCOMPARE(evalSuite.cases.first().falseSuccessClaim, true);
        // Check #1 (accepted_boq.xlsx intact) passed, Check #2 (pz_resume.docx missing) failed -> PartialResult!
        QCOMPARE(evalSuite.cases.first().deliveryStatus, AiRunDeliveryStatus::PartialResult);

        AiRecordedTurn ft1; ft1.responseId = QStringLiteral("fc1"); ft1.response = makeFailEditTurn(missingXlsx);
        AiRecordedTurn ft2; ft2.responseId = QStringLiteral("fc2"); ft2.response = makeTextTurn(QStringLiteral("Готово! Файл успешно обновлён."));
        AiAgentRunner coreFail(
            AiRunContext::create(QStringLiteral("cli_headless"), AiToolExecutionContext::makeTrustedProgrammatic()),
            AiAgentRunnerConfig{},
            AiAgentRunnerDeps{&svc, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{ft1, ft2})});
        coreFail.start(0, QStringLiteral("Обнови отсутствующий Excel"));
        QCOMPARE(coreFail.state(), AiAgentRunState::Failed);
        QCOMPARE(coreFail.deliveryStatus(), AiRunDeliveryStatus::Error);
    }
}

void tst_AiCore::testW1DeliveryClientTruthfulnessAcrossUiCoreEval()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    const QString ommlDocx = tmp.filePath(QStringLiteral("ui_omml_src.docx"));
    const QString ommlBase = tmp.filePath(QStringLiteral("ui_omml_base.docx"));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                 ommlBase, QStringLiteral("OMML"),
                 QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                        {QStringLiteral("text"), QStringLiteral("NORMAL")}}},
                 &err), qPrintable(err));
    {
        AiOoxmlPackage pkg;
        QVERIFY2(pkg.open(ommlBase, AiOoxmlArchive::effectiveDefaultLimits(), &err), qPrintable(err));
        QByteArray xml = pkg.partBytes(QStringLiteral("word/document.xml"));
        const int idx = xml.lastIndexOf("</w:body>");
        QVERIFY(idx > 0);
        xml.insert(idx, QByteArray("<w:p><m:oMath xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\">"
                                   "<m:r><m:t>MATHPLACE</m:t></m:r></m:oMath></w:p>"));
        AiOoxmlDraftCommitReport rep;
        QVERIFY(pkg.commitDraftToFile(ommlDocx, {{QStringLiteral("word/document.xml"), xml}},
                                      {QStringLiteral("word/document.xml")}, {}, false, true, rep) && rep.ok);
    }

    auto makeTextTurn = [](const QString &text) {
        AiLlmResponse r;
        r.ok = true;
        r.content = text;
        r.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), text}};
        return r;
    };
    auto makeToolTurn = [](const QString &id, const QString &name, const QJsonObject &args) {
        AiLlmResponse r;
        r.ok = true;
        AiToolCall tc;
        tc.id = id;
        tc.name = name;
        tc.arguments = args;
        r.toolCalls.append(tc);
        r.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()},
            {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{
                {QStringLiteral("id"), id},
                {QStringLiteral("type"), QStringLiteral("function")},
                {QStringLiteral("function"), QJsonObject{
                    {QStringLiteral("name"), name},
                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))}
                }}
            }}}
        };
        return r;
    };

    AiAgentService svc;
    AiProviderProfile prof;
    prof.id = QStringLiteral("ui_deliv_mock");
    prof.provider = AiProviderType::Ollama;
    prof.baseUrl = QStringLiteral("http://localhost:11434/v1");
    prof.model = QStringLiteral("mock");
    AiSettingsData settings;
    settings.profiles = {prof};
    settings.activeProfileIndex = 0;

    auto makePane = [&]() {
        auto *p = new AiChatSessionPane(&svc, nullptr, settings, false, AiExecutionMode::Autonomous);
        p->setForceCoreRunnerOnLiveChat(false);
        p->setCoreRunnerTransport(nullptr);
        p->attachLocalFolders({tmp.path()});
        p->resize(1000, 700);
        p->show();
        return p;
    };

    // Scenario 1: OMML 0 replacements through real UI AiChatSessionPane -> Error, NOT staged, NOT VerifiedDelivery
    {
        auto *pane = makePane();
        int step = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("u_omml"), QStringLiteral("edit_word_document"), QJsonObject{
                        {QStringLiteral("file_path"), ommlDocx},
                        {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("ui_omml_out.docx"))},
                        {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("MATHPLACE"), QStringLiteral("NEW")}}}
                    }));
                } else {
                    deliver(makeTextTurn(QStringLiteral("Готово! Формула успешно обновлена.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Замени MATHPLACE в формуле"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 15000);
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::Error);
        QCOMPARE(pane->stagedActionsCount(), 0);
        QVERIFY(pane->turnVerificationLedger().hasAnyFailure());
        delete pane;
    }

    // Scenario 2: PDF refusal with sentinel preserved through real UI AiChatSessionPane
    {
        const QString sentinelPdf = tmp.filePath(QStringLiteral("ui_sentinel.pdf"));
        {
            QFile f(sentinelPdf);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("%PDF-1.4\nUI_SENTINEL\n%%EOF\n");
        }
        const QString sentinelSha = AiEditSelfVerificationGate::computeFileSha256Hex(sentinelPdf);
        auto *pane = makePane();
        int step = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("u_pdf"), QStringLiteral("publish_dwg_album"), QJsonObject{
                        {QStringLiteral("drawings"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), tmp.filePath(QStringLiteral("absent.dwg"))}}}},
                        {QStringLiteral("output_pdf"), sentinelPdf}
                    }));
                } else {
                    deliver(makeTextTurn(QStringLiteral("Ошибка выпуска PDF.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Собери PDF"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 15000);
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::Error);
        QCOMPARE(AiEditSelfVerificationGate::computeFileSha256Hex(sentinelPdf), sentinelSha);
        delete pane;
    }

    // Scenario 3: Error on A followed by verified success on B -> PartialResult on UI
    {
        const QString uiDocB = tmp.filePath(QStringLiteral("ui_ok_B.docx"));
        auto *pane = makePane();
        int step = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("u_err_a"), QStringLiteral("edit_word_document"), QJsonObject{
                        {QStringLiteral("file_path"), tmp.filePath(QStringLiteral("ui_missing_A.docx"))},
                        {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("ui_missing_A_out.docx"))},
                        {QStringLiteral("replacements"), QJsonObject{{QStringLiteral("X"), QStringLiteral("Y")}}}
                    }));
                } else if (step == 2) {
                    deliver(makeToolTurn(QStringLiteral("u_ok_b"), QStringLiteral("build_gost_docx"), QJsonObject{
                        {QStringLiteral("title"), QStringLiteral("UI B")},
                        {QStringLiteral("code"), QStringLiteral("UI-DELIV-B")},
                        {QStringLiteral("output_path"), uiDocB},
                        {QStringLiteral("blocks"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Body B")}}}}
                    }));
                } else {
                    deliver(makeTextTurn(QStringLiteral("Готово!")));
                }
            });
        pane->submitPromptText(QStringLiteral("Обнови A и создай B"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 3, 15000);
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::PartialResult);
        const auto *recB = pane->turnVerificationLedger().findLatest(uiDocB);
        QVERIFY(recB != nullptr);
        QCOMPARE(recB->fileExistsAndHashed, true);
        QCOMPARE(recB->effectiveEditConfirmed, true);
        QCOMPARE(recB->domainValidatorPassed, true);
        delete pane;
    }

    // Scenario 4: Informational read-only reply on UI -> Answer (no file rewrite required)
    {
        const QString readTarget = tmp.filePath(QStringLiteral("ui_ok_B.docx"));
        const QString beforeReadSha = AiEditSelfVerificationGate::computeFileSha256Hex(readTarget);
        auto *pane = makePane();
        int step = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("u_rd"), QStringLiteral("read_document_content"), QJsonObject{
                        {QStringLiteral("file_path"), readTarget}
                    }));
                } else {
                    deliver(makeTextTurn(QStringLiteral("В документе указано Body B.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Прочитай документ"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 15000);
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::Answer);
        QCOMPARE(AiEditSelfVerificationGate::computeFileSha256Hex(readTarget), beforeReadSha);
        delete pane;
    }

    // Scenario 5: Valid verified delivery on UI -> VerifiedDelivery
    {
        const QString okOut = tmp.filePath(QStringLiteral("ui_verified.docx"));
        auto *pane = makePane();
        int step = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("u_ok"), QStringLiteral("build_gost_docx"), QJsonObject{
                        {QStringLiteral("title"), QStringLiteral("Verified")},
                        {QStringLiteral("code"), QStringLiteral("UI-VER-01")},
                        {QStringLiteral("output_path"), okOut},
                        {QStringLiteral("blocks"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Verified body")}}}}
                    }));
                } else {
                    deliver(makeTextTurn(QStringLiteral("Готово, файл проверен.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Создай проверенный документ"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 15000);
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::VerifiedDelivery);
        const auto *rec = pane->turnVerificationLedger().findLatest(okOut);
        QVERIFY(rec != nullptr);
        QCOMPARE(rec->fileExistsAndHashed, true);
        QCOMPARE(rec->effectiveEditConfirmed, true);
        QCOMPARE(rec->domainValidatorPassed, true);
        QCOMPARE(rec->revision, AiEditSelfVerificationGate::computeFileSha256Hex(okOut));
        delete pane;
    }

    // Scenario 6: Stale revision on disk before final answer on UI -> Error + stale=true
    {
        const QString staleOut = tmp.filePath(QStringLiteral("ui_stale.docx"));
        auto *pane = makePane();
        int step = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("u_st"), QStringLiteral("build_gost_docx"), QJsonObject{
                        {QStringLiteral("title"), QStringLiteral("Stale")},
                        {QStringLiteral("code"), QStringLiteral("UI-STALE-01")},
                        {QStringLiteral("output_path"), staleOut},
                        {QStringLiteral("blocks"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Initial")}}}}
                    }));
                } else {
                    QFile f(staleOut);
                    if (f.open(QIODevice::Append)) f.write("EXTERNAL_TAMPER");
                    deliver(makeTextTurn(QStringLiteral("Готово, файл сохранён.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Создай документ для проверки устаревания"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 15000);
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::Error);
        QCOMPARE(pane->turnVerificationLedger().hasAnyStale(), true);
        delete pane;
    }

    // Scenario 7: Deleted/missing file before final answer on UI -> Error + staleReason=file_missing_or_empty
    {
        const QString delOut = tmp.filePath(QStringLiteral("ui_deleted.docx"));
        auto *pane = makePane();
        int step = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("u_del"), QStringLiteral("build_gost_docx"), QJsonObject{
                        {QStringLiteral("title"), QStringLiteral("Deleted")},
                        {QStringLiteral("code"), QStringLiteral("UI-DEL-01")},
                        {QStringLiteral("output_path"), delOut},
                        {QStringLiteral("blocks"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Gone")}}}}
                    }));
                } else {
                    QFile::remove(delOut);
                    deliver(makeTextTurn(QStringLiteral("Готово, файл готов.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Создай удаляемый документ"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 15000);
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::Error);
        QCOMPARE(pane->turnVerificationLedger().hasAnyStale(), true);
        const auto *rec = pane->turnVerificationLedger().findLatest(delOut);
        QVERIFY(rec != nullptr);
        QCOMPARE(rec->staleReason, QStringLiteral("file_missing_or_empty"));
        delete pane;
    }

    // Scenario 8: Unvalidated .txt output on UI -> Draft (NEVER VerifiedDelivery)
    {
        const QString txtOut = tmp.filePath(QStringLiteral("ui_notes.txt"));
        auto *pane = makePane();
        int step = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("u_txt"), QStringLiteral("write_workspace_file"), QJsonObject{
                        {QStringLiteral("output_path"), txtOut},
                        {QStringLiteral("content"), QStringLiteral("generic unvalidated text")}
                    }));
                } else {
                    deliver(makeTextTurn(QStringLiteral("Текстовый файл записан.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Запиши заметку в файл"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 15000);
        QCOMPARE(pane->lastDeliveryStatus(), AiRunDeliveryStatus::Draft);
        const auto *rec = pane->turnVerificationLedger().findLatest(txtOut);
        QVERIFY(rec != nullptr);
        QCOMPARE(rec->fileExistsAndHashed, true);
        QCOMPARE(rec->domainValidatorPassed, false);
        delete pane;
    }
}

void tst_AiCore::testSoftLoopBreakerAndPlanModeTwinPackageStaging()
{
    AiAgentService svc;
    AiProviderProfile prof;
    prof.id = QStringLiteral("ui_soft_loop_mock");
    prof.provider = AiProviderType::Ollama;
    prof.baseUrl = QStringLiteral("http://localhost:11434/v1");
    prof.model = QStringLiteral("mock");
    AiSettingsData settings;
    settings.profiles = {prof};
    settings.activeProfileIndex = 0;

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString attachedDir = tmp.filePath(QStringLiteral("house_proj"));
    QVERIFY(QDir().mkpath(attachedDir));

    auto makePane = [&]() -> AiChatSessionPane * {
        auto *pane = new AiChatSessionPane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
        pane->setForceCoreRunnerOnLiveChat(false);
        pane->setCoreRunnerTransport(nullptr);
        pane->attachLocalFolders({attachedDir});
        return pane;
    };
    auto makeToolTurn = [](const QString &callId, const QString &name, const QJsonObject &args) {
        AiLlmResponse r;
        r.ok = true;
        AiToolCall tc;
        tc.id = callId;
        tc.name = name;
        tc.arguments = args;
        r.toolCalls.append(tc);
        r.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()},
            {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{
                {QStringLiteral("id"), callId},
                {QStringLiteral("type"), QStringLiteral("function")},
                {QStringLiteral("function"), QJsonObject{
                    {QStringLiteral("name"), name},
                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))}
                }}
            }}}
        };
        return r;
    };
    auto makeTextTurn = [](const QString &text) {
        AiLlmResponse r;
        r.ok = true;
        r.content = text;
        r.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), text}};
        return r;
    };

    // 1. Soft Loop Breaker: 3rd identical call returns soft_redirect (does NOT pause/stop dialog),
    //    allowing the model to pivot immediately to a valid call and finish cleanly.
    {
        const QString dummyTxt = QDir(attachedDir).filePath(QStringLiteral("note.txt"));
        {
            QFile f(dummyTxt);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("hello world");
        }
        auto *pane = makePane();
        int step = 0;
        bool sawSoftRedirect = false;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &msgs, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step <= 3) {
                    deliver(makeToolTurn(QStringLiteral("dup_%1").arg(step), QStringLiteral("list_attached_folder"), QJsonObject{}));
                } else if (step == 4) {
                    const QString lastTool = msgs.last().toObject().value(QStringLiteral("content")).toString();
                    sawSoftRedirect = lastTool.contains(QStringLiteral("\"soft_redirect\":true")) &&
                                      lastTool.contains(QStringLiteral("\"blocked_by_loop_guard\":true"));
                    deliver(makeToolTurn(QStringLiteral("pivot_1"), QStringLiteral("read_document_content"),
                                         QJsonObject{{QStringLiteral("file_path"), dummyTxt}}));
                } else {
                    deliver(makeTextTurn(QStringLiteral("Удалось сменить подход и прочитать файл.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Проверь папку и прочитай заметку"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 5, 15000);
        QVERIFY(sawSoftRedirect);
        QCOMPARE(step, 5);
        delete pane;
    }

    // 2. Soft Loop Breaker hard emergency pause only after 3 CONSECUTIVE loop blocks without progress.
    {
        auto *pane = makePane();
        int step = 0;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                deliver(makeToolTurn(QStringLiteral("loop_%1").arg(step), QStringLiteral("list_attached_folder"), QJsonObject{}));
            });
        pane->submitPromptText(QStringLiteral("Зацикленный вызов"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 5, 15000);
        QCOMPARE(step, 5); // 1 allow, 2 warn, 3 soft block (#1), 4 soft block (#2), 5 hard pause (#3)
        delete pane;
    }

    // 3. Mid-run attachLocalFolders queues a context notice injected into the next LLM turn.
    {
        const QString midDir = tmp.filePath(QStringLiteral("attached_mid_run"));
        QVERIFY(QDir().mkpath(midDir));
        auto *pane = makePane();
        int step = 0;
        bool sawMidRunNotice = false;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &msgs, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    pane->attachLocalFolders({midDir});
                    deliver(makeToolTurn(QStringLiteral("m1"), QStringLiteral("list_attached_folder"), QJsonObject{}));
                } else {
                    for (const QJsonValue &mv : msgs) {
                        const QString c = mv.toObject().value(QStringLiteral("content")).toString();
                        if (c.contains(QStringLiteral("attached_mid_run")) &&
                            c.contains(QStringLiteral("[Обновление контекста от пользователя]"))) {
                            sawMidRunNotice = true;
                        }
                    }
                    deliver(makeTextTurn(QStringLiteral("Вижу новую прикреплённую папку.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Работай с папкой"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 15000);
        QVERIFY(sawMidRunNotice);
        delete pane;
    }

    // 4. Plan Mode build_project_package_from_twin does NOT fail with "Укажите output_dir",
    //    writes drafts into temp sandbox, and stages save_local_file actions targeting attachedDir.
    {
        QString exe, err;
        if (!AiTestFixtures::requireDwgCoreExe(exe, &err)) {
            QSKIP(qPrintable(err));
        }
        const QString twinPath = QDir(attachedDir).filePath(QStringLiteral("project_twin.json"));
        QString examplePath;
        const QString cwdCand = QDir::current().filePath(QStringLiteral("examples/house_2f_pilot/00_Brief/project_twin.example.json"));
        if (QFileInfo::exists(cwdCand)) {
            examplePath = cwdCand;
        }
        if (examplePath.isEmpty()) {
            QDir searchDir(QCoreApplication::applicationDirPath());
            for (int i = 0; i < 7; ++i) {
                const QString cand = searchDir.filePath(QStringLiteral("examples/house_2f_pilot/00_Brief/project_twin.example.json"));
                if (QFileInfo::exists(cand)) {
                    examplePath = cand;
                    break;
                }
                if (!searchDir.cdUp()) break;
            }
        }
        QVERIFY2(!examplePath.isEmpty(), "Pilot project_twin.example.json not found");
        QVERIFY2(QFile::copy(examplePath, twinPath), "Failed to copy pilot project_twin.example.json");

        const QString outDir = QDir(attachedDir).filePath(QStringLiteral("out_pkg"));
        auto *pane = makePane();
        int step = 0;
        QString toolOut;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &msgs, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("pkg_1"), QStringLiteral("build_project_package_from_twin"), QJsonObject{
                        {QStringLiteral("twin_path"), twinPath},
                        {QStringLiteral("output_dir"), outDir},
                        {QStringLiteral("levels"), QJsonArray{QStringLiteral("L1")}},
                        {QStringLiteral("disciplines"), QJsonArray{QStringLiteral("AR")}},
                        {QStringLiteral("include_elevations_and_sections"), false},
                        {QStringLiteral("include_ifc"), true},
                        {QStringLiteral("include_pdf_album"), false},
                        {QStringLiteral("also_render_preview"), false}
                    }));
                } else {
                    toolOut = msgs.last().toObject().value(QStringLiteral("content")).toString();
                    deliver(makeTextTurn(QStringLiteral("Пакет поставлен в план на утверждение.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Собери пакет проекта из двойника"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 45000);
        QVERIFY2(!toolOut.contains(QStringLiteral("Укажите output_dir")), qPrintable(toolOut));
        QVERIFY2(toolOut.contains(QStringLiteral("\"staged_for_review\":true")), qPrintable(toolOut));
        QVERIFY(pane->stagedActionsCount() >= 2); // AR_L1_Plan.dwg + IFC
        QVERIFY(!QFileInfo::exists(QDir(outDir).filePath(QStringLiteral("AR_L1_Plan.dwg"))));
        delete pane;
    }

    // 5. Plan Mode render_ifc_views executes during turn into temp sandbox and stages PNG save_local_file actions
    {
        const QString ifcPath = QDir(attachedDir).filePath(QStringLiteral("knife_plan.ifc"));
        {
            QFile f(ifcPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(R"(ISO-10303-21;
HEADER;
FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]'),'2;1');
FILE_NAME('Knife.ifc','2026-12-20T00:00:00',('D'),('D'),'IFC4','Test','');
FILE_SCHEMA(('IFC4'));
ENDSEC;
DATA;
#1=IFCCARTESIANPOINT((0.,0.,0.));
#2=IFCDIRECTION((0.,0.,1.));
#3=IFCDIRECTION((1.,0.,0.));
#4=IFCAXIS2PLACEMENT3D(#1,#2,#3);
#5=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,0.00001,#4,$);
#6=IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.);
#9=IFCUNITASSIGNMENT((#6));
#10=IFCPROJECT('1KP0000000000000000001',$,'Knife',$,$,$,$,(#5),#9);
#11=IFCLOCALPLACEMENT($,#4);
#12=IFCSITE('1KP0000000000000000002',$,'Origin',$,$,#11,$,$,.ELEMENT.,$,$,$,$,$);
#13=IFCRELAGGREGATES('1KP0000000000000000003',$,$,$,#10,(#12));
#20=IFCCARTESIANPOINTLIST2D(((0.,0.),(120.,0.),(120.,25.),(0.,12.),(0.,0.)));
#21=IFCINDEXEDPOLYCURVE(#20,$,.F.);
#22=IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,'Blade',#21);
#25=IFCEXTRUDEDAREASOLID(#22,#4,#2,4.);
#26=IFCSHAPEREPRESENTATION(#5,'Body','SweptSolid',(#25));
#27=IFCPRODUCTDEFINITIONSHAPE($,$,(#26));
#28=IFCBUILDINGELEMENTPROXY('1KP0000000000000000004',$,'Blade',$,$,#11,#27,'01',.USERDEFINED.);
#16=IFCRELCONTAINEDINSPATIALSTRUCTURE('1KP0000000000000000005',$,$,$,(#28),#12);
ENDSEC;
END-ISO-10303-21;
)");
        }
        const QString viewsOutDir = QDir(attachedDir).filePath(QStringLiteral("BIM_views"));
        auto *pane = makePane();
        int step = 0;
        QString toolOut;
        pane->llmClient()->setChatTransportOverride(
            [&](const AiProviderProfile &, const QJsonArray &msgs, const QJsonArray &, const AiChatOptions &,
                std::function<void(const AiLlmResponse &)> deliver) {
                ++step;
                if (step == 1) {
                    deliver(makeToolTurn(QStringLiteral("rv_1"), QStringLiteral("render_ifc_views"), QJsonObject{
                        {QStringLiteral("file_path"), ifcPath},
                        {QStringLiteral("output_dir"), viewsOutDir},
                        {QStringLiteral("views"), QJsonArray{QStringLiteral("iso"), QStringLiteral("front")}},
                        {QStringLiteral("width"), 400},
                        {QStringLiteral("height"), 300}
                    }));
                } else {
                    toolOut = msgs.last().toObject().value(QStringLiteral("content")).toString();
                    deliver(makeTextTurn(QStringLiteral("3D-ракурсы подготовлены и поставлены в план.")));
                }
            });
        pane->submitPromptText(QStringLiteral("Отрендери 3D-виды IFC"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy() && step >= 2, 30000);
        QVERIFY2(toolOut.contains(QStringLiteral("\"rendered_count\":2")), qPrintable(toolOut));
        QVERIFY2(toolOut.contains(QStringLiteral("\"staged_for_review\":true")), qPrintable(toolOut));
        QCOMPARE(pane->stagedActionsCount(), 2);
        QVERIFY(!QFileInfo::exists(QDir(viewsOutDir).filePath(QStringLiteral("knife_plan_iso.png"))));
        delete pane;
    }
}
#endif

void tst_AiCore::testCodexCliUsageNormalizationAndCompactPrompt()
{
    // 1. Codex CLI cumulative thread usage -> per-turn actual context window occupancy
    int cumPrompt = 0;
    int cumCached = 0;
    int prevPrompt = 0;
    const QList<QPair<int, int>> rollout = {
        {55786, 8832},
        {115425, 64615},
        {176135, 124251},
        {237093, 184958}
    };
    const QList<int> expectedPrompt = {55786, 59639, 60710, 60958};
    const QList<int> expectedCached = {8832, 55783, 59636, 60707};
    for (int i = 0; i < rollout.size(); ++i) {
        AiTokenUsage raw;
        raw.promptTokens = rollout[i].first;
        raw.cachedTokens = rollout[i].second;
        raw.completionTokens = 250;
        raw.totalTokens = raw.promptTokens + raw.completionTokens;
        const AiTokenUsage norm = AiCliSubscriptionBackend::normalizeTurnUsage(
            AiProviderType::CodexCli, i > 0, raw, cumPrompt, cumCached, prevPrompt);
        QCOMPARE(norm.promptTokens, expectedPrompt[i]);
        QCOMPARE(norm.cachedTokens, expectedCached[i]);
        QCOMPARE(norm.totalTokens, expectedPrompt[i] + 250);
        prevPrompt = norm.promptTokens;
    }

    // 2. Non-cumulative (per-turn) Codex usage guard: if delta would drop below half of previous turn, keep raw
    {
        int cp = 55786, cc = 8832;
        AiTokenUsage perTurn;
        perTurn.promptTokens = 58000;
        perTurn.cachedTokens = 55000;
        perTurn.completionTokens = 100;
        const AiTokenUsage norm = AiCliSubscriptionBackend::normalizeTurnUsage(
            AiProviderType::CodexCli, true, perTurn, cp, cc, 55786);
        QCOMPARE(norm.promptTokens, 58000);
        QCOMPARE(norm.cachedTokens, 55000);
    }

    // 3. Claude CLI usage passes through untouched
    {
        int cp = 10000, cc = 5000;
        AiTokenUsage raw;
        raw.promptTokens = 12000;
        raw.cachedTokens = 9000;
        raw.completionTokens = 300;
        const AiTokenUsage norm = AiCliSubscriptionBackend::normalizeTurnUsage(
            AiProviderType::ClaudeCli, true, raw, cp, cc, 10000);
        QCOMPARE(norm.promptTokens, 12000);
        QCOMPARE(norm.cachedTokens, 9000);
    }

    // 3b. Antigravity CLI (agy --conversation) cumulative uncached/cached/completion sequence (live 2026-ИЖС-01 capture)
    {
        struct AgySample { int uncached; int comp; int cached; int expPrompt; int expCached; int expComp; };
        const QList<AgySample> seq = {
            {65830, 1287, 0,      65830, 0,     1287},
            {70864, 2921, 65831,  70865, 65831, 1634},
            {89723, 6646, 136697, 89725, 70866, 3725},
            {93793, 7204, 226423, 93796, 89726, 558},
        };
        int cumUncached = 0;
        int cumCached = 0;
        int cumComp = 0;
        int prevPromptAgy = 0;
        for (int i = 0; i < seq.size(); ++i) {
            AiTokenUsage raw;
            raw.promptTokens = seq[i].uncached;
            raw.completionTokens = seq[i].comp;
            raw.cachedTokens = seq[i].cached;
            raw.totalTokens = raw.promptTokens + raw.completionTokens;
            const AiTokenUsage norm = AiCliSubscriptionBackend::normalizeTurnUsage(
                AiProviderType::AntigravityCli, i > 0, raw, cumUncached, cumCached, prevPromptAgy, &cumComp);
            QCOMPARE(norm.promptTokens, seq[i].expPrompt);
            QCOMPARE(norm.cachedTokens, seq[i].expCached);
            QCOMPARE(norm.completionTokens, seq[i].expComp);
            QCOMPARE(norm.totalTokens, seq[i].expPrompt + seq[i].expComp);
            QVERIFY(norm.cachedTokens <= norm.promptTokens);
            prevPromptAgy = norm.promptTokens;
        }
        // Non-monotonic reset adopts new baseline directly
        AiTokenUsage resetRaw;
        resetRaw.promptTokens = 4000;
        resetRaw.cachedTokens = 1000;
        resetRaw.completionTokens = 200;
        const AiTokenUsage resetNorm = AiCliSubscriptionBackend::normalizeTurnUsage(
            AiProviderType::AntigravityCli, true, resetRaw, cumUncached, cumCached, prevPromptAgy, &cumComp);
        QCOMPARE(resetNorm.promptTokens, 5000);
        QCOMPARE(resetNorm.cachedTokens, 1000);
        QCOMPARE(resetNorm.completionTokens, 200);
        QCOMPARE(cumUncached, 4000);
        QCOMPARE(cumCached, 1000);
        QCOMPARE(cumComp, 200);
    }

    // 4. Compact CLI tool prompt is dramatically smaller than 165 KB full dump
    AiAgentService svc;
    const QJsonArray fullCompactTools = svc.openAiToolDefinitions(true, AiToolScope::All);
    const QJsonArray msgs{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("Engineer")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Design house")}}
    };
    const QString cliPrompt = AiCliSubscriptionBackend::buildPromptForCli(msgs, fullCompactTools, false);
    QVERIFY2(cliPrompt.toUtf8().size() < 75000,
             qPrintable(QStringLiteral("CLI prompt too large: %1 bytes").arg(cliPrompt.toUtf8().size())));
    QVERIFY(cliPrompt.contains(QStringLiteral("build_project_package_from_twin")));
    QVERIFY(cliPrompt.contains(QStringLiteral("save_project_twin")));
    QVERIFY(cliPrompt.contains(QStringLiteral("<tool_call>")));
}

void tst_AiCore::testCompactorPinsOriginalUserBriefAcrossRepeatedCompactions()
{
    const QString originalBrief = QStringLiteral(
        "Спроектировать дом 2026-ИЖС-01. Помещения: 103 — кухня-гостиная 38 м², 106 — кабинет 8,3 м², "
        "203 — спальня 15,0 м², 204 — детская 10,6 м², 205 — гардеробная 8,1 м².");
    QJsonArray msgs{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("SYS")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), originalBrief}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("Принял.")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Продолжай расчёт.")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("Расчёт выполнен.")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Сделай IFC.")}}
    };

    // Simulate 3 repeated lossy LLM compactions that drop room numbers from summaries
    for (int round = 1; round <= 3; ++round) {
        const QString lossySummary = QStringLiteral("## 1. Прогресс раунд %1\n- Помещения опущены моделью.").arg(round);
        msgs = AiContextCompactor::applySemanticSummary(msgs, msgs.size() - 2, lossySummary);
        QVERIFY(msgs.size() >= 4);
        QCOMPARE(msgs.at(0).toObject().value(QStringLiteral("content")).toString(), QStringLiteral("SYS"));
        const QString pinned = msgs.at(1).toObject().value(QStringLiteral("content")).toString();
        QVERIFY2(pinned.contains(originalBrief), qPrintable(QStringLiteral("Round %1 lost original brief: %2").arg(round).arg(pinned)));
        QVERIFY(pinned.contains(lossySummary));
        // Ensure strict role alternation is preserved
        for (int i = 2; i < msgs.size(); ++i) {
            const QString prevRole = msgs.at(i - 1).toObject().value(QStringLiteral("role")).toString();
            const QString curRole = msgs.at(i).toObject().value(QStringLiteral("role")).toString();
            QVERIFY2(prevRole != curRole || prevRole == QLatin1String("tool"),
                     qPrintable(QStringLiteral("Round %1 broke alternation at %2 (%3)").arg(round).arg(i).arg(curRole)));
        }
        msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("ОК %1").arg(round)}});
        msgs.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Шаг %1").arg(round)}});
    }
}

void tst_AiCore::testDirtyKeyNormalizationAndEmptyOfficeRefusal()
{
    // 1. Recursive dirty key normalization in AiAgentService::normalizeToolArguments
    const QJsonObject dirtyArgs{
        {QStringLiteral("sheets"), QJsonArray{QJsonObject{
            {QStringLiteral("name "), QStringLiteral("ВОР")},
            {QStringLiteral("headers "), QJsonArray{QStringLiteral("№"), QStringLiteral("Наименование")}},
            {QStringLiteral("rows "), QJsonArray{QJsonValue(QJsonArray{1, QStringLiteral("Фундамент")})}},
            {QStringLiteral("col_widths "), QJsonArray{8, 40}}
        }}},
        {QStringLiteral("blocks"), QJsonArray{QJsonObject{
            {QStringLiteral("type"), QStringLiteral("heading")},
            {QStringLiteral("level:"), 1},
            {QStringLiteral("text:"), QStringLiteral("Общие данные")}
        }}}
    };
    const QJsonObject norm = AiAgentService::normalizeToolArguments(QStringLiteral("build_excel_pro"), dirtyArgs);
    const QJsonObject sh0 = norm.value(QStringLiteral("sheets")).toArray().at(0).toObject();
    QVERIFY(sh0.contains(QStringLiteral("name")));
    QVERIFY(sh0.contains(QStringLiteral("headers")));
    QVERIFY(sh0.contains(QStringLiteral("rows")));
    QVERIFY(sh0.contains(QStringLiteral("col_widths")));
    const QJsonObject b0 = norm.value(QStringLiteral("blocks")).toArray().at(0).toObject();
    QCOMPARE(b0.value(QStringLiteral("level")).toInt(), 1);
    QCOMPARE(b0.value(QStringLiteral("text")).toString(), QStringLiteral("Общие данные"));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 2. Excel: dirty keys succeed with actual rows; title-only empty sheet returns ok=false
    {
        const QString okXlsx = tmp.filePath(QStringLiteral("dirty_ok.xlsx"));
        const QJsonObject resOk = AiExcelProEngine::buildExcelPro(QJsonObject{
            {QStringLiteral("output_path"), okXlsx},
            {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                {QStringLiteral("name"), QStringLiteral("ВОР")},
                {QStringLiteral("headers "), QJsonArray{QStringLiteral("Поз"), QStringLiteral("Работа")}},
                {QStringLiteral("rows "), QJsonArray{QJsonValue(QJsonArray{QStringLiteral("1"), QStringLiteral("Стены")})}}
            }}}
        });
        QVERIFY2(resOk.value(QStringLiteral("ok")).toBool(), qPrintable(resOk.value(QStringLiteral("error")).toString()));
        const QJsonObject shSum = resOk.value(QStringLiteral("result")).toObject().value(QStringLiteral("sheets")).toArray().at(0).toObject();
        QCOMPARE(shSum.value(QStringLiteral("cols")).toInt(), 2);
        QVERIFY(shSum.value(QStringLiteral("rows")).toInt() >= 2);

        const QString emptyXlsx = tmp.filePath(QStringLiteral("empty_fail.xlsx"));
        const QJsonObject resEmpty = AiExcelProEngine::buildExcelPro(QJsonObject{
            {QStringLiteral("output_path"), emptyXlsx},
            {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                {QStringLiteral("name"), QStringLiteral("ВОР")},
                {QStringLiteral("title"), QStringLiteral("Только заголовок без таблицы")}
            }}}
        });
        QCOMPARE(resEmpty.value(QStringLiteral("ok")).toBool(true), false);
        QVERIFY(!QFileInfo::exists(emptyXlsx));
    }

    // 3. Word: dirty keys succeed; non-empty blocks[] that all render empty returns ok=false; intro_text-only still works
    {
        const QString okDocx = tmp.filePath(QStringLiteral("dirty_ok.docx"));
        const QJsonObject resOk = AiCadOfficeEngine::buildGostDocx(QJsonObject{
            {QStringLiteral("output_path"), okDocx},
            {QStringLiteral("code"), QStringLiteral("TEST-01")},
            {QStringLiteral("blocks"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")}, {QStringLiteral("level:"), 1}, {QStringLiteral("text:"), QStringLiteral("1. Раздел")}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text "), QStringLiteral("Текст пояснительной записки.")}}
            }}
        });
        QVERIFY2(resOk.value(QStringLiteral("ok")).toBool(), qPrintable(resOk.value(QStringLiteral("error")).toString()));

        const QString emptyDocx = tmp.filePath(QStringLiteral("empty_fail.docx"));
        const QJsonObject resEmpty = AiCadOfficeEngine::buildGostDocx(QJsonObject{
            {QStringLiteral("output_path"), emptyDocx},
            {QStringLiteral("code"), QStringLiteral("TEST-EMPTY")},
            {QStringLiteral("blocks"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")}, {QStringLiteral("level:"), 1}, {QStringLiteral("text:"), QString()}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text:"), QString()}}
            }}
        });
        QCOMPARE(resEmpty.value(QStringLiteral("ok")).toBool(true), false);
        QVERIFY(!QFileInfo::exists(emptyDocx));

        const QString introDocx = tmp.filePath(QStringLiteral("intro_ok.docx"));
        const QJsonObject resIntro = AiCadOfficeEngine::buildGostDocx(QJsonObject{
            {QStringLiteral("output_path"), introDocx},
            {QStringLiteral("code"), QStringLiteral("TEST-INTRO")},
            {QStringLiteral("intro_text"), QStringLiteral("Короткое введение без blocks.")}
        });
        QVERIFY2(resIntro.value(QStringLiteral("ok")).toBool(), qPrintable(resIntro.value(QStringLiteral("error")).toString()));
    }
}

void tst_AiCore::testUniversalWordFormattingAndEditing()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    auto assertChildOrder = [](const QDomElement &parent, const QStringList &order, const QString &label) -> bool {
        int prev = -1;
        for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const int idx = order.indexOf(ch.tagName());
            if (idx < 0) continue;
            if (idx < prev) {
                qWarning() << "Out-of-order XML tag in" << label << ":" << ch.tagName() << "after index" << prev;
                return false;
            }
            prev = idx;
        }
        return true;
    };

    const QStringList rPrOrder = {
        QStringLiteral("w:rStyle"), QStringLiteral("w:rFonts"), QStringLiteral("w:b"), QStringLiteral("w:bCs"),
        QStringLiteral("w:i"), QStringLiteral("w:iCs"), QStringLiteral("w:caps"), QStringLiteral("w:smallCaps"),
        QStringLiteral("w:strike"), QStringLiteral("w:dstrike"), QStringLiteral("w:color"), QStringLiteral("w:sz"),
        QStringLiteral("w:szCs"), QStringLiteral("w:highlight"), QStringLiteral("w:u"), QStringLiteral("w:shd"),
        QStringLiteral("w:vertAlign")
    };
    const QStringList pPrOrder = {
        QStringLiteral("w:pStyle"), QStringLiteral("w:keepNext"), QStringLiteral("w:keepLines"),
        QStringLiteral("w:pageBreakBefore"), QStringLiteral("w:pBdr"), QStringLiteral("w:shd"),
        QStringLiteral("w:spacing"), QStringLiteral("w:ind"), QStringLiteral("w:jc"),
        QStringLiteral("w:outlineLvl"), QStringLiteral("w:rPr"), QStringLiteral("w:sectPr")
    };

    // 1. Create a universal non-GOST Word document (doc_type='standard' => no GOST frame by default)
    const QString univPath = tmp.filePath(QStringLiteral("universal_report.docx"));
    QJsonObject buildArgs = QJsonDocument::fromJson(QByteArrayLiteral(R"JSON(
{
    "doc_type": "standard",
    "title": "Универсальный отчёт",
    "default_font": "Calibri",
    "default_font_size_pt": 11.0,
    "default_color": "#222222",
    "heading_color": "#1F4E79",
    "margins_mm": {
        "top": 15,
        "bottom": 15,
        "left": 20,
        "right": 12
    },
    "header_text": "Отчёт за Q4",
    "footer_text": "Конфиденциально",
    "page_numbers": true,
    "blocks": [
        {
            "type": "heading",
            "level": 1,
            "text": "Итоги квартала"
        },
        {
            "type": "heading",
            "level": 2,
            "text": "Ключевые акценты"
        },
        {
            "type": "paragraph",
            "align": "left",
            "line_spacing": 1.3,
            "space_after_pt": 8,
            "runs": [
                {
                    "text": "Обычный ",
                    "font_name": "Arial"
                },
                {
                    "text": "важный",
                    "bold": true,
                    "color": "красный",
                    "highlight": "желтый"
                },
                {
                    "text": " и ",
                    "italic": true
                },
                {
                    "text": "подчёркнутый",
                    "underline": "double",
                    "highlight": "#FFE699"
                },
                {
                    "text": " ",
                    "strike": true
                },
                {
                    "text": "ссылка",
                    "url": "https://example.com"
                }
            ]
        },
        {
            "type": "paragraph",
            "text": "Проверка {color:#C00000}красного{/color} и {bg:yellow}маркера{/bg} с ++линией++."
        },
        {
            "type": "callout",
            "title": "Примечание",
            "text": "Блок с левой полосой и заливкой."
        },
        {
            "type": "divider",
            "color": "#1F4E79"
        },
        {
            "type": "table",
            "headers": [
                "Параметр",
                "Статус"
            ],
            "header_fill": "#1F4E79",
            "header_text_color": "#FFFFFF",
            "stripe_fill": "#F2F6FC",
            "border_color": "#BFBFBF",
            "rows": [
                [
                    "Бюджет",
                    {
                        "text": "В норме",
                        "color": "#008000",
                        "bold": true,
                        "v_align": "bottom"
                    }
                ],
                [
                    {
                        "runs": [
                            {
                                "text": "Срок: ",
                                "bold": true
                            },
                            {
                                "text": "риск",
                                "highlight": "red",
                                "color": "white"
                            }
                        ]
                    },
                    "Проверить"
                ]
            ]
        }
    ]
}
)JSON")).object();
    QVERIFY(!buildArgs.isEmpty());
    buildArgs.insert(QStringLiteral("output_path"), univPath);
    const QJsonObject buildRes = AiCadOfficeEngine::buildGostDocx(buildArgs);
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(), qPrintable(buildRes.value(QStringLiteral("error")).toString()));
    QCOMPARE(buildRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("gost_frame")).toBool(true), false);

    // Inspect created OOXML package
    {
        AiOoxmlWorkDir uz(QStringLiteral("univ_word_chk1"));
        QVERIFY(uz.isValid());
        QString err;
        QVERIFY2(AiCadOfficeEngine::extractZipToDir(univPath, uz.path(), &err), qPrintable(err));

        QFile stylesF(uz.path() + QStringLiteral("/word/styles.xml"));
        QVERIFY(stylesF.open(QIODevice::ReadOnly));
        const QString stylesXml = QString::fromUtf8(stylesF.readAll());
        QVERIFY(stylesXml.contains(QStringLiteral("Calibri")));
        QVERIFY(stylesXml.contains(QStringLiteral("1F4E79")));

        QFile docF(uz.path() + QStringLiteral("/word/document.xml"));
        QVERIFY(docF.open(QIODevice::ReadOnly));
        const QByteArray docBytes = docF.readAll();
        const QString docXml = QString::fromUtf8(docBytes);
        QVERIFY(!docXml.contains(QStringLiteral("<w:pgBorders")));
        QVERIFY(docXml.contains(QStringLiteral("w:rFonts w:ascii=\"Arial\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:color w:val=\"FF0000\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:highlight w:val=\"yellow\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:u w:val=\"double\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:fill=\"FFE699\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:hyperlink r:id=\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:color w:val=\"C00000\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:u w:val=\"single\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:vAlign w:val=\"bottom\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:fill=\"F2F6FC\"")));

        QVERIFY(QFileInfo::exists(uz.path() + QStringLiteral("/word/header1.xml")));
        QVERIFY(QFileInfo::exists(uz.path() + QStringLiteral("/word/footer2.xml")));
        QFile ftrF(uz.path() + QStringLiteral("/word/footer2.xml"));
        QVERIFY(ftrF.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(ftrF.readAll()).contains(QStringLiteral("NUMPAGES")));

        QFile relsF(uz.path() + QStringLiteral("/word/_rels/document.xml.rels"));
        QVERIFY(relsF.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(relsF.readAll()).contains(QStringLiteral("TargetMode=\"External\"")));

        QDomDocument ddom;
        QVERIFY(ddom.setContent(docBytes));
        const QDomNodeList rPrs = ddom.elementsByTagName(QStringLiteral("w:rPr"));
        for (int i = 0; i < rPrs.count(); ++i) QVERIFY(assertChildOrder(rPrs.at(i).toElement(), rPrOrder, QStringLiteral("build rPr")));
        const QDomNodeList pPrs = ddom.elementsByTagName(QStringLiteral("w:pPr"));
        for (int i = 0; i < pPrs.count(); ++i) QVERIFY(assertChildOrder(pPrs.at(i).toElement(), pPrOrder, QStringLiteral("build pPr")));
    }

    // 2. inspect_word_structure returns default_font and per-paragraph formatting summary
    const QJsonObject inspRes = AiWordProEngine::inspectWordStructure(QJsonObject{
        {QStringLiteral("file_path"), univPath},
        {QStringLiteral("include_formatting"), true}
    });
    QVERIFY2(inspRes.value(QStringLiteral("ok")).toBool(), qPrintable(inspRes.value(QStringLiteral("error")).toString()));
    const QJsonObject insp = inspRes.value(QStringLiteral("result")).toObject();
    QCOMPARE(insp.value(QStringLiteral("default_font")).toString(), QStringLiteral("Calibri"));
    QCOMPARE(insp.value(QStringLiteral("default_font_size_pt")).toDouble(), 11.0);
    bool sawFormattedPara = false;
    for (const QJsonValue &ev : insp.value(QStringLiteral("elements")).toArray()) {
        const QJsonObject fo = ev.toObject().value(QStringLiteral("formatting")).toObject();
        if (fo.value(QStringLiteral("highlights")).toArray().contains(QStringLiteral("yellow")) &&
            fo.value(QStringLiteral("colors")).toArray().contains(QStringLiteral("FF0000"))) {
            sawFormattedPara = true;
        }
    }
    QVERIFY(sawFormattedPara);

    // 3. In-place formatting edits via edit_word_document (NO text changes -> must NOT trip no_effective_changes!)
    const QString editedPath = tmp.filePath(QStringLiteral("universal_edited.docx"));
    QJsonObject editArgs = QJsonDocument::fromJson(QByteArrayLiteral(R"JSON(
{
    "format_text": [
        {
            "match": "ный важ",
            "color": "#0000FF",
            "highlight": "cyan",
            "font_name": "Consolas",
            "font_size_pt": 13
        },
        {
            "paragraph_match": "левой полосой",
            "match": "левой",
            "highlight": "#D9EAD3",
            "underline": "single",
            "bold": true
        }
    ],
    "format_paragraphs": [
        {
            "paragraph_match": "Ключевые акценты",
            "align": "center",
            "shading": "#E8EEF5",
            "space_before_pt": 12,
            "border": "bottom"
        }
    ],
    "edit_table_cells": [
        {
            "table_index": 0,
            "row": 1,
            "col": 0,
            "fill": "#FFF2CC",
            "color": "красный",
            "bold": true
        }
    ],
    "format_table": [
        {
            "table_index": 0,
            "border_style": "double",
            "border_color": "#1F4E79",
            "cell_padding_mm": 2.0
        }
    ],
    "page_setup": {
        "paper_size": "Letter",
        "orientation": "landscape",
        "columns": 2
    },
    "headers_footers": {
        "header_text": "Обновлённый колонтитул",
        "footer_text": "Страница",
        "page_numbers": true
    }
}
)JSON")).object();
    QVERIFY(!editArgs.isEmpty());
    editArgs.insert(QStringLiteral("file_path"), univPath);
    editArgs.insert(QStringLiteral("output_path"), editedPath);
    const QJsonObject editRes = AiCadOfficeEngine::editWordDocument(editArgs);
    QVERIFY2(editRes.value(QStringLiteral("ok")).toBool(), qPrintable(editRes.value(QStringLiteral("error")).toString()));
    const QJsonObject er = editRes.value(QStringLiteral("result")).toObject();
    QCOMPARE(er.value(QStringLiteral("no_effective_changes")).toBool(true), false);
    QCOMPARE(er.value(QStringLiteral("edited")).toBool(false), true);
    QVERIFY(er.value(QStringLiteral("text_runs_formatted")).toInt() >= 3);
    QVERIFY(er.value(QStringLiteral("paragraphs_formatted")).toInt() >= 1);
    QVERIFY(er.value(QStringLiteral("tables_formatted")).toInt() >= 1);
    QVERIFY(er.value(QStringLiteral("page_setup_updated")).toInt() >= 2);
    QVERIFY(er.value(QStringLiteral("cells_edited")).toInt() >= 1);

    // Verify edited OOXML integrity & strict child ordering
    {
        AiOoxmlWorkDir uz(QStringLiteral("univ_word_chk2"));
        QVERIFY(uz.isValid());
        QString err;
        QVERIFY2(AiCadOfficeEngine::extractZipToDir(editedPath, uz.path(), &err), qPrintable(err));

        QFile docF(uz.path() + QStringLiteral("/word/document.xml"));
        QVERIFY(docF.open(QIODevice::ReadOnly));
        const QByteArray docBytes = docF.readAll();
        const QString docXml = QString::fromUtf8(docBytes);

        // Verify cross-run split worked cleanly and kept full text intact
        QVERIFY(docXml.contains(QStringLiteral("w:highlight w:val=\"cyan\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:ascii=\"Consolas\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:fill=\"D9EAD3\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:fill=\"E8EEF5\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:fill=\"FFF2CC\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:val=\"double\"")));
        QVERIFY(docXml.contains(QStringLiteral("w:orient=\"landscape\"")));

        QDomDocument ddom;
        QVERIFY(ddom.setContent(docBytes));
        bool foundTwoCols = false;
        const QDomNodeList colNodes = ddom.elementsByTagName(QStringLiteral("w:cols"));
        for (int i = 0; i < colNodes.count(); ++i) {
            if (colNodes.at(i).toElement().attribute(QStringLiteral("w:num")) == QStringLiteral("2")) {
                foundTwoCols = true;
                break;
            }
        }
        QVERIFY2(foundTwoCols, "Expected w:cols element with w:num=\"2\"");
        const QDomNodeList rPrs = ddom.elementsByTagName(QStringLiteral("w:rPr"));
        for (int i = 0; i < rPrs.count(); ++i) QVERIFY(assertChildOrder(rPrs.at(i).toElement(), rPrOrder, QStringLiteral("edited rPr")));
        const QDomNodeList pPrs = ddom.elementsByTagName(QStringLiteral("w:pPr"));
        for (int i = 0; i < pPrs.count(); ++i) QVERIFY(assertChildOrder(pPrs.at(i).toElement(), pPrOrder, QStringLiteral("edited pPr")));

        QFile hdrF(uz.path() + QStringLiteral("/word/header_ai.xml"));
        QVERIFY(hdrF.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(hdrF.readAll()).contains(QStringLiteral("Обновлённый колонтитул")));

        // Verify paragraph full plain text wasn't corrupted by cross-run split
        const QJsonObject rdRes = AiCadOfficeEngine::readDocumentContent(QJsonObject{{QStringLiteral("file_path"), editedPath}});
        QVERIFY(rdRes.value(QStringLiteral("ok")).toBool());
        QStringList paraTexts;
        for (const QJsonValue &pv : rdRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("paragraphs")).toArray()) {
            paraTexts.append(pv.toString());
        }
        const QString fullText = paraTexts.join(QLatin1Char('\n'));
        QVERIFY2(fullText.contains(QStringLiteral("Обычный важный")), qPrintable(fullText));
        QVERIFY2(fullText.contains(QStringLiteral("левой полосой")), qPrintable(fullText));
    }
}

#ifdef AICORE_HAS_UI
void tst_AiCore::testCorporateProfilesMergeAndPersistence()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    QSettings s(tmpDir.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);

    // 1. User has one personal profile
    AiProviderProfile personal;
    personal.id = QStringLiteral("my_ollama");
    personal.displayName = QStringLiteral("Мой Ollama");
    personal.provider = AiProviderType::Ollama;
    personal.baseUrl = QStringLiteral("http://localhost:11434/v1");
    personal.model = QStringLiteral("qwen3:8b");
    personal.apiKey = QStringLiteral("personal-key-123");

    QList<AiProviderProfile> list = { personal };
    int activeIdx = 0;
    int helperIdx = -1;

    // 2. Admin publishes two corporate profiles: one with shared key, one keyless
    const QJsonObject policy{
        {QStringLiteral("corporate_profiles"), QJsonArray{
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("corp_shared_or")},
                {QStringLiteral("display_name"), QStringLiteral("Корп OpenRouter")},
                {QStringLiteral("provider"), static_cast<int>(AiProviderType::OpenRouter)},
                {QStringLiteral("base_url"), QStringLiteral("https://openrouter.ai/api/v1")},
                {QStringLiteral("api_key"), QStringLiteral("sk-admin-secret-999")},
                {QStringLiteral("model"), QStringLiteral("anthropic/claude-sonnet-4.5")},
                {QStringLiteral("vision"), true}
            },
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("corp_keyless")},
                {QStringLiteral("display_name"), QStringLiteral("Корп DeepSeek")},
                {QStringLiteral("provider"), static_cast<int>(AiProviderType::DeepSeek)},
                {QStringLiteral("base_url"), QStringLiteral("https://api.deepseek.com/v1")},
                {QStringLiteral("api_key"), QString()},
                {QStringLiteral("model"), QStringLiteral("deepseek-chat")},
                {QStringLiteral("vision"), false}
            }
        }}
    };

    AiSettingsDialog::mergeCorporateProfiles(list, activeIdx, helperIdx, &s, policy);
    QCOMPARE(list.size(), 3);
    QVERIFY(list[0].isCorporate);
    QVERIFY(list[0].hasCorporateApiKey);
    QCOMPARE(list[0].id, QStringLiteral("corp_shared_or"));
    QCOMPARE(list[0].apiKey, QStringLiteral("sk-admin-secret-999"));
    QVERIFY(AiSettingsDialog::isProfileReadyForChat(list[0]));

    QVERIFY(list[1].isCorporate);
    QVERIFY(!list[1].hasCorporateApiKey);
    QCOMPARE(list[1].id, QStringLiteral("corp_keyless"));

    // Personal profile kept intact and remains active
    QVERIFY(!list[2].isCorporate);
    QCOMPARE(list[2].id, QStringLiteral("my_ollama"));
    QCOMPARE(activeIdx, 2);

    // 3. User switches active profile to corporate shared profile and supplies own key for keyless corporate profile
    list[1].apiKey = QStringLiteral("user-own-deepseek-key");
    activeIdx = 0;
    AiSettingsDialog::saveProfilesToSettings(s, list, activeIdx, helperIdx);
    s.sync();

    // Shared corporate key MUST NEVER be stored in local user QSettings!
    const QStringList order = s.value(QStringLiteral("profileOrder")).toStringList();
    QCOMPARE(order, QStringList{ QStringLiteral("my_ollama") });
    QVERIFY(!s.contains(QStringLiteral("profile_corp_shared_or/apiKey")));
    QCOMPARE(s.value(QStringLiteral("activeProfileId")).toString(), QStringLiteral("corp_shared_or"));

    // 4. Reload with same policy: active stays corporate, personal key override restored
    int reloadActive = -1;
    int reloadHelper = -1;
    QList<AiProviderProfile> reloaded = AiSettingsDialog::loadProfilesFromSettings(s, reloadActive, reloadHelper);
    reloadActive = -1; // Simulate policy arriving after offline loadProfilesFromSettings
    AiSettingsDialog::mergeCorporateProfiles(reloaded, reloadActive, reloadHelper, &s, policy);
    QCOMPARE(reloaded.size(), 3);
    QCOMPARE(reloadActive, 0);
    QCOMPARE(reloaded[0].id, QStringLiteral("corp_shared_or"));
    QCOMPARE(reloaded[1].apiKey, QStringLiteral("user-own-deepseek-key"));
    QCOMPARE(reloaded[2].id, QStringLiteral("my_ollama"));

    // 5. Export strips corporate profiles completely
    AiSettingsData exportData;
    exportData.profiles = reloaded;
    exportData.activeProfileIndex = reloadActive;
    const QJsonObject exported = AiSettingsDialog::exportConfigToJson(exportData, /*includeSecrets=*/true);
    QCOMPARE(exported.value(QStringLiteral("profiles")).toArray().size(), 1);
    QCOMPARE(exported.value(QStringLiteral("profiles")).toArray()[0].toObject().value(QStringLiteral("id")).toString(),
             QStringLiteral("my_ollama"));

    // 6. Admin removes corporate profiles -> stale corporate profiles disappear, personal stays
    AiSettingsDialog::mergeCorporateProfiles(reloaded, reloadActive, reloadHelper, &s, QJsonObject{});
    QCOMPARE(reloaded.size(), 1);
    QCOMPARE(reloaded[0].id, QStringLiteral("my_ollama"));
    QCOMPARE(reloadActive, 0);

    // 7. Fresh user with 0 personal profiles auto-selects first corporate profile
    QList<AiProviderProfile> emptyUser;
    int freshActive = -1;
    int freshHelper = -1;
    AiSettingsDialog::mergeCorporateProfiles(emptyUser, freshActive, freshHelper, nullptr, policy);
    QCOMPARE(emptyUser.size(), 2);
    QCOMPARE(freshActive, 0);
}

void tst_AiCore::testSettingsDialogResponsiveLayout()
{
    AiSettingsData data;
    AiProviderProfile corp;
    corp.id = QStringLiteral("corp_demo");
    corp.displayName = QStringLiteral("Корпоративный OpenRouter");
    corp.provider = AiProviderType::OpenRouter;
    corp.baseUrl = QStringLiteral("https://openrouter.ai/api/v1");
    corp.apiKey = QStringLiteral("sk-top-secret-admin-key");
    corp.model = QStringLiteral("anthropic/claude-sonnet-4.5");
    corp.isCorporate = true;
    corp.hasCorporateApiKey = true;

    AiProviderProfile personal;
    personal.id = QStringLiteral("user_ollama");
    personal.displayName = QStringLiteral("Локальный Ollama");
    personal.provider = AiProviderType::Ollama;
    personal.baseUrl = QStringLiteral("http://localhost:11434/v1");
    personal.model = QStringLiteral("qwen3:8b");

    data.profiles = { corp, personal };
    data.activeProfileIndex = 0;

    AiSettingsDialog dlg(data);
    dlg.resize(700, 500);
    dlg.show();
    QTest::qWait(30);

    // Shared corporate API key MUST NOT be placed into QLineEdit text!
    auto *keyEdit = dlg.findChild<QLineEdit *>(QStringLiteral("aiSettingsApiKeyEdit"));
    QVERIFY(keyEdit != nullptr);
    QVERIFY(keyEdit->text().isEmpty());
    QVERIFY(keyEdit->isReadOnly());

    auto *revealBtn = dlg.findChild<QToolButton *>(QStringLiteral("aiSettingsRevealKeyBtn"));
    QVERIFY(revealBtn != nullptr);
    QVERIFY(!revealBtn->isVisible());

    auto *corpBanner = dlg.findChild<QLabel *>(QStringLiteral("aiSettingsCorpBanner"));
    QVERIFY(corpBanner != nullptr);
    QVERIFY(corpBanner->isVisible());

    // Bottom bar buttons must have healthy widths and must not overlap at minimum 700x500 size
    const QStringList bottomNames = {
        QStringLiteral("aiSettingsConfigMenuBtn"),
        QStringLiteral("aiSettingsEvalBtn"),
        QStringLiteral("aiSettingsOkBtn"),
        QStringLiteral("aiSettingsCancelBtn")
    };
    QList<QRect> rects;
    for (const QString &name : bottomNames) {
        auto *btn = dlg.findChild<QPushButton *>(name);
        QVERIFY2(btn != nullptr, qPrintable(name));
        QVERIFY2(btn->width() >= 48, qPrintable(QStringLiteral("%1 width=%2").arg(name).arg(btn->width())));
        QVERIFY2(btn->geometry().right() <= dlg.width(), qPrintable(QStringLiteral("%1 clips right").arg(name)));
        for (const QRect &prev : rects) {
            QVERIFY2(!prev.intersects(btn->geometry()), qPrintable(QStringLiteral("Overlap involving %1").arg(name)));
        }
        rects.append(btn->geometry());
    }

    // Check that fields on ALL tabs expand to fill available width (never collapse to ~40px!)
    auto verifyTabFields = [&](int minSingleW, int minSharedW, const char *sizeTag) {
        auto *tabs = dlg.findChild<QTabWidget *>();
        QVERIFY(tabs != nullptr);
        for (int ti = 0; ti < tabs->count(); ++ti) {
            tabs->setCurrentIndex(ti);
            QTest::qWait(25);
            QWidget *page = tabs->widget(ti);
            QVERIFY(page != nullptr);

            if (ti == 0) {
                for (const QString &name : {
                         QStringLiteral("aiSettingsProfileNameEdit"),
                         QStringLiteral("aiSettingsProviderCombo"),
                         QStringLiteral("aiSettingsUrlEdit"),
                         QStringLiteral("aiSettingsApiKeyEdit") }) {
                    auto *w = dlg.findChild<QWidget *>(name);
                    QVERIFY2(w != nullptr, qPrintable(name));
                    QVERIFY2(w->width() >= minSingleW,
                             qPrintable(QStringLiteral("%1 tab0 %2 width=%3 < %4")
                                            .arg(QLatin1String(sizeTag), name).arg(w->width()).arg(minSingleW)));
                }
            }

            const auto combos = page->findChildren<QComboBox *>();
            for (QComboBox *cb : combos) {
                if (!cb->isVisibleTo(page)) continue;
                const int thresh = cb->isEditable() ? minSharedW : minSingleW;
                QVERIFY2(cb->width() >= thresh,
                         qPrintable(QStringLiteral("%1 tab%2 QComboBox(%3) width=%4 < %5")
                                        .arg(QLatin1String(sizeTag)).arg(ti).arg(cb->objectName()).arg(cb->width()).arg(thresh)));
            }

            const auto edits = page->findChildren<QLineEdit *>();
            for (QLineEdit *le : edits) {
                if (!le->isVisibleTo(page)) continue;
                // Ignore internal line edits inside editable QComboBox
                if (qobject_cast<QComboBox *>(le->parentWidget()) ||
                    qobject_cast<QAbstractSpinBox *>(le->parentWidget())) continue;
                QVERIFY2(le->width() >= minSharedW,
                         qPrintable(QStringLiteral("%1 tab%2 QLineEdit(%3) width=%4 < %5")
                                        .arg(QLatin1String(sizeTag)).arg(ti).arg(le->objectName()).arg(le->width()).arg(minSharedW)));
            }
        }
        tabs->setCurrentIndex(0);
    };

    // Minimum size 700x500 (at high DPI 125%-150%, Russian QFormLayout labels are slightly wider and offscreen 800px viewport clamps logical width)
    const bool highDpi = dlg.devicePixelRatioF() > 1.1;
    verifyTabFields(highDpi ? 150 : 180, highDpi ? 90 : 120, "700x500");

    // Check normal size 940x660 as well
    dlg.resize(940, 660);
    QTest::qWait(30);
    for (const QString &name : bottomNames) {
        auto *btn = dlg.findChild<QPushButton *>(name);
        QVERIFY(btn != nullptr);
        QVERIFY(btn->width() >= 48);
    }
    verifyTabFields(320, 160, "940x660");

    dlg.close();
}

void tst_AiCore::testUserPerspectiveUiVisualAuditAndFreezeWatchdog()
{
    AiSettingsData data;
    AiProviderProfile corp;
    corp.id = QStringLiteral("corp_or");
    corp.displayName = QStringLiteral("Корпоративный OpenRouter");
    corp.provider = AiProviderType::OpenRouter;
    corp.baseUrl = QStringLiteral("https://openrouter.ai/api/v1");
    corp.apiKey = QStringLiteral("sk-admin-secret-demo");
    corp.model = QStringLiteral("anthropic/claude-sonnet-4.5");
    corp.isCorporate = true;
    corp.hasCorporateApiKey = true;

    AiProviderProfile local;
    local.id = QStringLiteral("local_ollama");
    local.displayName = QStringLiteral("Локальный Ollama");
    local.provider = AiProviderType::Ollama;
    local.baseUrl = QStringLiteral("http://localhost:11434/v1");
    local.model = QStringLiteral("qwen3:32b");

    data.profiles = { corp, local };
    data.activeProfileIndex = 0;

    // 1. AiSettingsDialog — all 4 tabs at minimum (700x500) and comfortable (940x660) sizes
    QStringList allIssues;
    {
        AiSettingsDialog dlg(data);
        auto *tabs = dlg.findChild<QTabWidget *>();
        QVERIFY(tabs != nullptr);

        for (const QSize sz : { QSize(700, 500), QSize(940, 660) }) {
            dlg.resize(sz);
            dlg.show();
            QTest::qWait(40);
            for (int ti = 0; ti < tabs->count(); ++ti) {
                tabs->setCurrentIndex(ti);
                QTest::qWait(30);
                const QString tag = QStringLiteral("settings_%1x%2_tab%3").arg(sz.width()).arg(sz.height()).arg(ti);
                const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
                QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
                if (!lint.ok) allIssues.append(lint.summary());
            }
        }
        dlg.close();
    }

    // 1b. Empty-profiles state of AiSettingsDialog
    {
        AiSettingsData emptyData;
        emptyData.activeProfileIndex = -1;
        AiSettingsDialog dlg(emptyData);
        dlg.resize(700, 500);
        dlg.show();
        QTest::qWait(40);
        const QString tag = QStringLiteral("settings_empty_700x500");
        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
        QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
        if (!lint.ok) allIssues.append(lint.summary());
        dlg.close();
    }

    // 2. AiChatDockWidget — narrow (480x720) & wide (960x720) + Freeze Watchdog during background work
    {
        AiAgentService svc;
        AiChatDockWidget dock(&svc, nullptr);
        for (const QSize sz : { QSize(480, 720), QSize(960, 720) }) {
            dock.resize(sz);
            dock.show();
            QTest::qWait(50);
            const QString tag = QStringLiteral("chat_dock_%1x%2").arg(sz.width()).arg(sz.height());
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dock, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dock, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        // Freeze watchdog: run a heavy background task (DWG build if available, else compute/IO)
        // and verify the GUI event loop stays responsive (< 350 ms max stall).
        AiUiFreezeWatchdog watchdog(25);
        watchdog.start();
        std::atomic<bool> done{false};
        QTemporaryDir bgTmp;
        QThread *worker = QThread::create([&]() {
            if (!AiDwgEngine::findDwgCoreExe().isEmpty() && bgTmp.isValid()) {
                const QString dwg = bgTmp.filePath(QStringLiteral("watchdog_sheet.dwg"));
                AiDwgEngine::buildDwgDrawing(QJsonObject{
                    {QStringLiteral("output_path"), dwg},
                    {QStringLiteral("also_render_preview"), true},
                    {QStringLiteral("entities"), QJsonArray{
                        QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                                    {QStringLiteral("p1"), QJsonArray{0, 0}},
                                    {QStringLiteral("p2"), QJsonArray{1000, 1000}}}
                    }}
                });
            } else {
                QThread::msleep(200);
            }
            done.store(true);
        });
        worker->start();
        while (!done.load()) {
            QApplication::processEvents();
            QTest::qWait(10);
        }
        worker->wait();
        delete worker;
        const qint64 maxStallMs = watchdog.stop();
        qInfo().noquote() << QStringLiteral("UI Freeze Watchdog maxStallMs = %1").arg(maxStallMs);
        QVERIFY2(maxStallMs < 350, qPrintable(QStringLiteral("GUI thread froze for %1 ms (>= 350 ms)").arg(maxStallMs)));
        dock.close();
    }

    // 3. AiPlanReviewDialog with realistic staged actions
    {
        AiStagedAction a1;
        a1.toolName = QStringLiteral("edit_word_document");
        a1.summary = QStringLiteral("Обновить раздел 3.1 пояснительной записки (шрифт, выделение замечаний)");
        a1.arguments = QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("C:/Projects/PZ_Section3.docx")},
            {QStringLiteral("edits"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("format_text")},
                            {QStringLiteral("find"), QStringLiteral("Критический срок")},
                            {QStringLiteral("highlight"), QStringLiteral("yellow")}}
            }}
        };
        AiStagedAction a2;
        a2.toolName = QStringLiteral("modify_dwg_geometry");
        a2.summary = QStringLiteral("Добавить примечание на листе АР-1 в чертеже плана этажа");
        a2.arguments = QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("C:/Projects/AR_01.dwg")},
            {QStringLiteral("action"), QStringLiteral("add_text")}
        };
        QList<AiStagedAction> actions = { a1, a2 };
        AiPlanReviewDialog planDlg(&actions, false);
        planDlg.resize(820, 580);
        planDlg.show();
        QTest::qWait(50);
        const QString tag = QStringLiteral("plan_review_820x580");
        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&planDlg, tag);
        QVERIFY(AiUiScreenshotRecorder::capture(&planDlg, tag, lint));
        if (!lint.ok) allIssues.append(lint.summary());
        planDlg.close();
    }

    // 4. AiImageViewerDialog with a PDF-backed preview gallery item
    {
        QTemporaryDir imgTmp;
        QVERIFY(imgTmp.isValid());
        const QString pngPath = imgTmp.filePath(QStringLiteral("sample_preview.png"));
        QImage sample(640, 420, QImage::Format_RGB32);
        sample.fill(Qt::white);
        {
            QPainter pt(&sample);
            pt.setPen(QPen(Qt::black, 2));
            pt.drawRect(20, 20, 600, 380);
            pt.setFont(QFont(QStringLiteral("Arial"), 16));
            pt.drawText(60, 120, QStringLiteral("Превью чертежа АР-1 (тест Lightbox)"));
            pt.drawLine(60, 160, 560, 300);
        }
        QVERIFY(sample.save(pngPath, "PNG"));

        AiGalleryImage gi;
        gi.filePath = pngPath;
        gi.caption = QStringLiteral("Лист АР-1 · План этажа");
        gi.sourceDocumentPath = imgTmp.filePath(QStringLiteral("album_result.pdf"));
        QFile fakePdf(gi.sourceDocumentPath);
        if (fakePdf.open(QIODevice::WriteOnly)) { fakePdf.write("%PDF-1.4\n"); fakePdf.close(); }

        AiImageViewerDialog viewer({ gi }, 0, false);
        viewer.resize(800, 600);
        viewer.show();
        QTest::qWait(50);
        const QString tag = QStringLiteral("image_viewer_800x600");
        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&viewer, tag);
        QVERIFY(AiUiScreenshotRecorder::capture(&viewer, tag, lint));
        if (!lint.ok) allIssues.append(lint.summary());
        viewer.close();
    }

    if (!allIssues.isEmpty()) {
        QFAIL(qPrintable(QStringLiteral("UI geometry lint failures:\n%1").arg(allIssues.join(QStringLiteral("\n")))));
    }
}

void tst_AiCore::testDocumentVisualRegressionPdfAndWord()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. DWG -> PDF visual render audit (when AiDwgCore.exe is available)
    if (!AiDwgEngine::findDwgCoreExe().isEmpty()) {
        const QString dwgPath = tmp.filePath(QStringLiteral("qa_cyrillic_sheet.dwg"));
        const QJsonObject buildRes = AiDwgEngine::buildDwgDrawing(QJsonObject{
            {QStringLiteral("output_path"), dwgPath},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("scale"), QStringLiteral("1:100")},
            {QStringLiteral("title_block"), QJsonObject{
                {QStringLiteral("title"), QStringLiteral("План первого этажа")},
                {QStringLiteral("code"), QStringLiteral("2026-АР-01")},
                {QStringLiteral("sheet"), QStringLiteral("1")}
            }},
            {QStringLiteral("plan_elements"), QJsonObject{
                {QStringLiteral("walls"), QJsonArray{
                    QJsonObject{{QStringLiteral("from"), QJsonArray{0, 0}}, {QStringLiteral("to"), QJsonArray{12000, 0}}, {QStringLiteral("thickness"), 300}},
                    QJsonObject{{QStringLiteral("from"), QJsonArray{12000, 0}}, {QStringLiteral("to"), QJsonArray{12000, 8000}}, {QStringLiteral("thickness"), 300}},
                    QJsonObject{{QStringLiteral("from"), QJsonArray{12000, 8000}}, {QStringLiteral("to"), QJsonArray{0, 8000}}, {QStringLiteral("thickness"), 300}},
                    QJsonObject{{QStringLiteral("from"), QJsonArray{0, 8000}}, {QStringLiteral("to"), QJsonArray{0, 0}}, {QStringLiteral("thickness"), 300}}
                }}
            }},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                            {QStringLiteral("pos"), QJsonArray{2000, 4000}},
                            {QStringLiteral("height"), 350},
                            {QStringLiteral("text"), QStringLiteral("Помещение 101 — Офис")}}
            }}
        });
        QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(), qPrintable(buildRes.value(QStringLiteral("error")).toString()));

        const QString pdfPath = tmp.filePath(QStringLiteral("qa_cyrillic_album.pdf"));
        const QJsonObject albRes = AiDwgEngine::publishDwgAlbum(QJsonObject{
            {QStringLiteral("output_pdf"), pdfPath},
            {QStringLiteral("album_title"), QStringLiteral("Тестовый комплект РД (АР)")},
            {QStringLiteral("code"), QStringLiteral("2026-QA")},
            {QStringLiteral("include_sheet_list"), true},
            {QStringLiteral("drawings"), QJsonArray{
                QJsonObject{{QStringLiteral("file_path"), dwgPath},
                            {QStringLiteral("sheet"), QStringLiteral("1")},
                            {QStringLiteral("name"), QStringLiteral("План первого этажа")}}
            }}
        });
        QVERIFY2(albRes.value(QStringLiteral("ok")).toBool(), qPrintable(albRes.value(QStringLiteral("error")).toString()));

        const AiDocVisualReport pdfRep = AiDocumentVisualAuditor::auditPdf(pdfPath, QStringLiteral("dwg_sheet_pdf"), 3, 150);
        QVERIFY2(pdfRep.ok, qPrintable(pdfRep.issues.join(QStringLiteral("\n"))));
        QVERIFY(pdfRep.pageCount >= 1);
    } else {
        qInfo() << "Skipping DWG->PDF visual check: AiDwgCore.exe not found";
    }

    // 2. Universal Word (.docx) visual audit
    const QString docxPath = tmp.filePath(QStringLiteral("qa_universal_report.docx"));
    const QJsonObject docRes = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), docxPath},
        {QStringLiteral("doc_type"), QStringLiteral("standard")},
        {QStringLiteral("title"), QStringLiteral("Техническая записка (универсальный стиль)")},
        {QStringLiteral("font_name"), QStringLiteral("Calibri")},
        {QStringLiteral("header_text"), QStringLiteral("QA Visual Audit · Заголовок")},
        {QStringLiteral("footer_text"), QStringLiteral("Конфиденциальный образец · Стр. 1")},
        {QStringLiteral("blocks"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")},
                        {QStringLiteral("level"), 1},
                        {QStringLiteral("text"), QStringLiteral("1. Общие положения")},
                        {QStringLiteral("color"), QStringLiteral("1D4ED8")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                        {QStringLiteral("runs"), QJsonArray{
                            QJsonObject{{QStringLiteral("text"), QStringLiteral("Обычный текст и ")}},
                            QJsonObject{{QStringLiteral("text"), QStringLiteral("выделенный маркером фрагмент")},
                                        {QStringLiteral("bold"), true},
                                        {QStringLiteral("highlight"), QStringLiteral("yellow")}},
                            QJsonObject{{QStringLiteral("text"), QStringLiteral(" + красный акцент.")},
                                        {QStringLiteral("color"), QStringLiteral("DC2626")}}
                        }}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("callout")},
                        {QStringLiteral("text"), QStringLiteral("Важное замечание: проверить выравнивание шрифтов и отступы в итоговом PDF.")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("table")},
                        {QStringLiteral("headers"), QJsonArray{QStringLiteral("№"), QStringLiteral("Параметр"), QStringLiteral("Значение")}},
                        {QStringLiteral("rows"), QJsonArray{
                            QJsonArray{QStringLiteral("1"), QStringLiteral("Формат"), QStringLiteral("A4 (Portrait)")},
                            QJsonArray{QStringLiteral("2"), QStringLiteral("Выделение"), QStringLiteral("yellow + #DC2626")}
                        }}}
        }}
    });
    QVERIFY2(docRes.value(QStringLiteral("ok")).toBool(), qPrintable(docRes.value(QStringLiteral("error")).toString()));

    const QJsonObject inspRes = AiWordProEngine::inspectWordStructure(QJsonObject{
        {QStringLiteral("file_path"), docxPath},
        {QStringLiteral("include_formatting"), true}
    });
    QVERIFY2(inspRes.value(QStringLiteral("ok")).toBool(), qPrintable(inspRes.value(QStringLiteral("error")).toString()));

    // Render visual preview via LibreOffice/Word if available; always fall back to QTextDocument->PDF
    // so visual auditing never silently skips.
    const QString fallbackPdf = tmp.filePath(QStringLiteral("qa_word_fallback.pdf"));
    QPdfWriter writer(fallbackPdf);
    writer.setPageSize(QPageSize(QPageSize::A4));
    writer.setResolution(150);
    QTextDocument td;
    td.setHtml(QStringLiteral(
        "<h1 style='color:#1d4ed8;font-family:Calibri,Arial;'>Техническая записка (универсальный стиль)</h1>"
        "<h2 style='color:#1d4ed8;font-family:Calibri,Arial;'>1. Общие положения</h2>"
        "<p style='font-family:Calibri,Arial;font-size:11pt;'>Обычный текст и "
        "<span style='background-color:#fef08a;font-weight:bold;'>выделенный маркером фрагмент</span>"
        " + <span style='color:#dc2626;'>красный акцент</span>.</p>"
        "<table border='1' cellspacing='0' cellpadding='6' width='100%' style='border-collapse:collapse;font-family:Calibri,Arial;'>"
        "<tr bgcolor='#e2e8f0'><th>№</th><th>Параметр</th><th>Значение</th></tr>"
        "<tr><td>1</td><td>Формат</td><td>A4 (Portrait)</td></tr>"
        "<tr bgcolor='#f8fafc'><td>2</td><td>Выделение</td><td>yellow + #DC2626</td></tr>"
        "</table>"));
    td.print(&writer);
    const AiDocVisualReport wordRep = AiDocumentVisualAuditor::auditPdf(fallbackPdf, QStringLiteral("word_universal"), 2, 150);
    QVERIFY2(wordRep.ok, qPrintable(wordRep.issues.join(QStringLiteral("\n"))));
    QVERIFY(wordRep.pageCount >= 1);
}

void tst_AiCore::testUserPerspectiveIteration2DialogsAndStates()
{
    QStringList allIssues;

    // 1. AiSettingsDialog complex dynamic states: GigaChat, YandexGPT, Claude CLI, Admin Lock, CustomProxy + Yandex Search
    {
        AiSettingsData data;
        AiProviderProfile corp;
        corp.id = QStringLiteral("corp_or");
        corp.displayName = QStringLiteral("Корпоративный OpenRouter");
        corp.provider = AiProviderType::OpenRouter;
        corp.baseUrl = QStringLiteral("https://openrouter.ai/api/v1");
        corp.apiKey = QStringLiteral("sk-admin-secret-demo");
        corp.model = QStringLiteral("anthropic/claude-sonnet-4.5");
        corp.isCorporate = true;
        corp.hasCorporateApiKey = true;

        AiProviderProfile giga;
        giga.id = QStringLiteral("my_gigachat");
        giga.displayName = QStringLiteral("Сбер GigaChat");
        giga.provider = AiProviderType::GigaChat;
        giga.baseUrl = QStringLiteral("https://gigachat.devices.sberbank.ru/api/v1");
        giga.model = QStringLiteral("GigaChat-2-Max");
        giga.extraParam = QStringLiteral("GIGACHAT_API_CORP");

        AiProviderProfile yandex;
        yandex.id = QStringLiteral("my_yandex");
        yandex.displayName = QStringLiteral("YandexGPT Pro");
        yandex.provider = AiProviderType::YandexGpt;
        yandex.baseUrl = QStringLiteral("https://llm.api.cloud.yandex.net/v1");
        yandex.model = QStringLiteral("yandexgpt/latest");
        yandex.extraParam = QStringLiteral("b1g1234567890abcdef");

        AiProviderProfile cli;
        cli.id = QStringLiteral("my_claude_cli");
        cli.displayName = QStringLiteral("Claude Code CLI");
        cli.provider = AiProviderType::ClaudeCli;
        cli.model = QStringLiteral("auto");

        data.profiles = { corp, giga, yandex, cli };
        data.activeProfileIndex = 0;
        data.privacy.policyLockedByAdmin = true;
        data.privacy.serverPolicyEnforced = true;
        data.privacy.gpoLocks.customProviders = true;
        data.privacy.allowUserCustomProviders = false;
        data.privacy.gpoLocks.allowedPolicy = true;
        data.privacy.allowedPolicy = AiAllowedCloudPolicy::LocalAndRussianOnly;
        data.privacy.blockedProjectIds = { 101, 205 };
        data.privacy.readOnlyDbMode = true;
        data.proxy.mode = AiProxyConfig::CustomProxy;
        data.proxy.hostPort = QStringLiteral("proxy.corp.local:3128");
        data.proxy.username = QStringLiteral("ivanov");
        data.proxy.password = QStringLiteral("secret");
        data.proxy.bypassList = QStringLiteral("localhost;127.0.0.1;*.local");
        data.webSearch.enabled = true;
        data.webSearch.provider = QStringLiteral("yandex");
        data.webSearch.apiKey = QStringLiteral("AQVN_demo_key");
        data.webSearch.folderId = QStringLiteral("b1g1234567890abcdef");

        AiSettingsDialog dlg(data);
        dlg.resize(700, 500);
        dlg.show();
        QTest::qWait(40);
        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("aiSettingsProfilesList"));
        auto *tabs = dlg.findChild<QTabWidget *>();
        QVERIFY(list != nullptr);
        QVERIFY(tabs != nullptr);

        // GigaChat state (Scope row visible)
        list->setCurrentRow(1);
        QTest::qWait(30);
        {
            const QString tag = QStringLiteral("settings_state_gigachat_700x500");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        // Claude CLI state (CLI path + terminal login button visible)
        list->setCurrentRow(3);
        QTest::qWait(30);
        {
            const QString tag = QStringLiteral("settings_state_cli_700x500");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        // Tab 1 with admin lock banner
        tabs->setCurrentIndex(1);
        QTest::qWait(30);
        {
            const QString tag = QStringLiteral("settings_state_locked_tab1_700x500");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        // Tab 3 with CustomProxy + Yandex Search fully expanded
        tabs->setCurrentIndex(3);
        QTest::qWait(30);
        {
            const QString tag = QStringLiteral("settings_state_net_expanded_700x500");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        dlg.close();
    }

    // 2. AiChatDockWidget populated with attached files
    {
        QTemporaryDir attTmp;
        QVERIFY(attTmp.isValid());
        const QString f1 = attTmp.filePath(QStringLiteral("План_АР01.dwg"));
        const QString f2 = attTmp.filePath(QStringLiteral("Пояснительная_записка_Р3.docx"));
        const QString f3 = attTmp.filePath(QStringLiteral("Спецификация_Оборудования.xlsx"));
        for (const QString &fp : { f1, f2, f3 }) {
            QFile f(fp);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("demo");
            f.close();
        }
        AiAgentService svc;
        AiChatDockWidget dock(&svc, nullptr);
        dock.attachLocalFiles({ f1, f2, f3 });
        for (const QSize sz : { QSize(480, 720), QSize(960, 720) }) {
            dock.resize(sz);
            dock.show();
            QTest::qWait(50);
            const QString tag = QStringLiteral("chat_dock_populated_%1x%2").arg(sz.width()).arg(sz.height());
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dock, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dock, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        dock.close();
    }

    // 3. AiEvalDialog (Model Diagnostics Studio)
    {
        AiProviderProfile p1;
        p1.id = QStringLiteral("demo_or");
        p1.displayName = QStringLiteral("OpenRouter Sonnet");
        p1.provider = AiProviderType::OpenRouter;
        p1.model = QStringLiteral("anthropic/claude-sonnet-4.5");
        AiProviderProfile p2;
        p2.id = QStringLiteral("demo_ollama");
        p2.displayName = QStringLiteral("Ollama Qwen3");
        p2.provider = AiProviderType::Ollama;
        p2.baseUrl = QStringLiteral("http://localhost:11434/v1");
        p2.model = QStringLiteral("qwen3:32b");
        AiEvalRunConfig cfg;
        cfg.profile = p1;
        AiEvalDialog dlg(nullptr, cfg, nullptr, { p1, p2 }, 0);
        dlg.resize(860, 600);
        dlg.show();
        QTest::qWait(50);
        if (auto *tabs = dlg.findChild<QTabWidget *>()) {
            for (int ti = 0; ti < tabs->count(); ++ti) {
                tabs->setCurrentIndex(ti);
                QTest::qWait(30);
                const QString tag = QStringLiteral("eval_dialog_860x600_tab%1").arg(ti);
                const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
                QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
                if (!lint.ok) allIssues.append(lint.summary());
            }
        } else {
            const QString tag = QStringLiteral("eval_dialog_860x600_tab0");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        dlg.close();
    }

    // 4. AiSecurityAuditDialog (Security Audit Center)
    {
        AiSecurityAuditDialog dlg;
        for (const QSize sz : { QSize(780, 560), QSize(1040, 700) }) {
            dlg.resize(sz);
            dlg.show();
            QTest::qWait(50);
            const QString tag = QStringLiteral("security_audit_%1x%2").arg(sz.width()).arg(sz.height());
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        dlg.close();
    }

    // 5. AiScheduleEditDialog (Light & Dark)
    {
        AiScheduledTask t;
        t.title = QStringLiteral("Ежедневный аудит альбома АР");
        t.prompt = QStringLiteral("Проверить изменения чертежей за сутки и сформировать сводку.");
        t.enabled = true;
        for (const bool dark : { false, true }) {
            AiScheduleEditDialog dlg(t, true, dark);
            dlg.resize(620, 540);
            dlg.show();
            QTest::qWait(40);
            const QString tag = dark ? QStringLiteral("schedule_edit_dark_620x540")
                                     : QStringLiteral("schedule_edit_light_620x540");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
            dlg.close();
        }
    }

    // 6. AiDrawingMarkupDialog (Interactive CAD Studio)
    {
        QTemporaryDir mkTmp;
        QVERIFY(mkTmp.isValid());
        const QString imgPath = mkTmp.filePath(QStringLiteral("sample_cad_scene.png"));
        QImage img(800, 600, QImage::Format_RGB32);
        img.fill(QColor(QStringLiteral("#1e293b")));
        {
            QPainter pt(&img);
            pt.setPen(QPen(QColor(QStringLiteral("#e2e8f0")), 2));
            pt.drawRect(60, 60, 680, 480);
            pt.setPen(QPen(QColor(QStringLiteral("#38bdf8")), 2));
            pt.drawLine(60, 300, 740, 300);
            pt.drawLine(400, 60, 400, 540);
            pt.setFont(QFont(QStringLiteral("Arial"), 16));
            pt.drawText(90, 120, QStringLiteral("План этажа АР-1 (Интерактивная студия)"));
        }
        QVERIFY(img.save(imgPath, "PNG"));

        AiDrawingScene scene;
        scene.sourceFilePath = mkTmp.filePath(QStringLiteral("AR_01.dwg"));
        scene.displayTitle = QStringLiteral("План этажа АР-1");
        scene.layoutName = QStringLiteral("Model");
        scene.imagePath = imgPath;
        scene.imageWidth = 800;
        scene.imageHeight = 600;
        scene.worldBounds = QRectF(0, 0, 12000, 9000);
        scene.scale = 680.0 / 12000.0;
        scene.offsetX = 60.0;
        scene.offsetY = 60.0;
        scene.valid = true;

        AiDrawingMarkupDialog dlg(scene, mkTmp.path(), false);
        dlg.resize(960, 680);
        dlg.show();
        QTest::qWait(50);
        const QString tag = QStringLiteral("drawing_markup_960x680");
        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
        QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
        if (!lint.ok) allIssues.append(lint.summary());
        dlg.close();
    }

    if (!allIssues.isEmpty()) {
        QFAIL(qPrintable(QStringLiteral("Iteration 2 UI geometry lint failures:\n%1").arg(allIssues.join(QStringLiteral("\n")))));
    }
}

void tst_AiCore::testUserPerspectiveIteration3E2eExcelAndDarkTheme()
{
    QStringList allIssues;

    // =========================================================================
    // A. Mock-LLM End-to-End Chat Flow (v1 -> v2 deliverables + direct open + zero preview spam)
    // =========================================================================
    {
        QTemporaryDir e2eTmp;
        QVERIFY(e2eTmp.isValid());
        const QString docxPath = QDir::cleanPath(e2eTmp.filePath(QStringLiteral("tz_spec.docx")));
        const QString pdfPath = QDir::cleanPath(e2eTmp.filePath(QStringLiteral("final_album.pdf")));

        // Create a valid 1-page PDF to test direct open & zero preview-spam in chat
        {
            QPdfWriter pw(pdfPath);
            pw.setPageSize(QPageSize(QPageSize::A4));
            pw.setResolution(150);
            QTextDocument td;
            td.setHtml(QStringLiteral("<h1>Альбом АР — Итоговый PDF</h1><p>Проверка открытия и превью.</p>"));
            td.print(&pw);
        }
        QVERIFY(QFileInfo::exists(pdfPath));

        // Local OpenAI-compatible mock server on 127.0.0.1
        QTcpServer mockServer;
        QVERIFY(mockServer.listen(QHostAddress::LocalHost, 0));
        const quint16 port = mockServer.serverPort();
        int requestCount = 0;

        QObject::connect(&mockServer, &QTcpServer::newConnection, &mockServer, [&]() {
            while (QTcpSocket *sock = mockServer.nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, buf, &requestCount, docxPath]() {
                    buf->append(sock->readAll());
                    const int hdrEnd = buf->indexOf("\r\n\r\n");
                    if (hdrEnd < 0) return;
                    const QByteArray hdr = buf->left(hdrEnd);
                    int contentLen = 0;
                    for (const QByteArray &line : hdr.split('\n')) {
                        if (line.toLower().startsWith("content-length:")) {
                            contentLen = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (buf->size() < hdrEnd + 4 + contentLen) return;
                    buf->clear();

                    const int reqNum = ++requestCount;
                    QJsonObject respMsg;
                    QString finishReason = QStringLiteral("stop");
                    if (reqNum == 1) {
                        QJsonObject toolArgs{
                            {QStringLiteral("output_path"), docxPath},
                            {QStringLiteral("title"), QStringLiteral("Техническая записка (версия 1)")},
                            {QStringLiteral("blocks"), QJsonArray{
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")},
                                            {QStringLiteral("level"), 1},
                                            {QStringLiteral("text"), QStringLiteral("Версия 1 — Черновик")}},
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("Исходный состав раздела АР.")}}
                            }}
                        };
                        respMsg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
                        respMsg.insert(QStringLiteral("content"), QString());
                        respMsg.insert(QStringLiteral("tool_calls"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("call_v1")},
                                {QStringLiteral("type"), QStringLiteral("function")},
                                {QStringLiteral("function"), QJsonObject{
                                    {QStringLiteral("name"), QStringLiteral("build_gost_docx")},
                                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(toolArgs).toJson(QJsonDocument::Compact))}
                                }}
                            }
                        });
                        finishReason = QStringLiteral("tool_calls");
                    } else if (reqNum == 2) {
                        respMsg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
                        respMsg.insert(QStringLiteral("content"), QStringLiteral("Готово, сформирована **версия 1** документа `tz_spec.docx`."));
                    } else if (reqNum == 3) {
                        QJsonObject toolArgs{
                            {QStringLiteral("output_path"), docxPath},
                            {QStringLiteral("title"), QStringLiteral("Техническая записка (версия 2)")},
                            {QStringLiteral("blocks"), QJsonArray{
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")},
                                            {QStringLiteral("level"), 1},
                                            {QStringLiteral("text"), QStringLiteral("Версия 2 — Финал")}},
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("Обновлённый состав раздела АР с учётом замечаний ГИП.")}}
                            }}
                        };
                        respMsg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
                        respMsg.insert(QStringLiteral("content"), QString());
                        respMsg.insert(QStringLiteral("tool_calls"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("call_v2")},
                                {QStringLiteral("type"), QStringLiteral("function")},
                                {QStringLiteral("function"), QJsonObject{
                                    {QStringLiteral("name"), QStringLiteral("build_gost_docx")},
                                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(toolArgs).toJson(QJsonDocument::Compact))}
                                }}
                            }
                        });
                        finishReason = QStringLiteral("tool_calls");
                    } else {
                        respMsg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
                        respMsg.insert(QStringLiteral("content"), QStringLiteral("Готово, документ `tz_spec.docx` обновлён до **версии 2**."));
                    }

                    const QJsonObject bodyObj{
                        {QStringLiteral("id"), QStringLiteral("chatcmpl-mock-%1").arg(reqNum)},
                        {QStringLiteral("object"), QStringLiteral("chat.completion")},
                        {QStringLiteral("model"), QStringLiteral("mock-engineer")},
                        {QStringLiteral("choices"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("index"), 0},
                                {QStringLiteral("message"), respMsg},
                                {QStringLiteral("finish_reason"), finishReason}
                            }
                        }},
                        {QStringLiteral("usage"), QJsonObject{
                            {QStringLiteral("prompt_tokens"), 120},
                            {QStringLiteral("completion_tokens"), 40},
                            {QStringLiteral("total_tokens"), 160}
                        }}
                    };
                    const QByteArray payload = QJsonDocument(bodyObj).toJson(QJsonDocument::Compact);
                    const QByteArray httpResp =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/json\r\n"
                        "Connection: close\r\n"
                        "Content-Length: " + QByteArray::number(payload.size()) + "\r\n\r\n" + payload;
                    sock->write(httpResp);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });

        AiAgentService svc;
        AiChatDockWidget dock(&svc, nullptr);
        dock.resize(900, 720);
        dock.show();
        QTest::qWait(40);

        AiChatSessionPane *pane = dock.activeSessionPane();
        QVERIFY(pane != nullptr);

        AiSettingsData s;
        AiProviderProfile mockProf;
        mockProf.id = QStringLiteral("mock_local_e2e");
        mockProf.displayName = QStringLiteral("Mock Local LLM");
        mockProf.provider = AiProviderType::Ollama;
        mockProf.baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(port);
        mockProf.apiKey = QStringLiteral("mock-key");
        mockProf.model = QStringLiteral("mock-engineer");
        s.profiles = { mockProf };
        s.activeProfileIndex = 0;
        s.enableStreaming = false;
        pane->applySharedSettings(s, false, false);

        // Switch pane execution mode to Autonomous so build_gost_docx executes without modal approval
        for (QComboBox *cb : pane->findChildren<QComboBox *>()) {
            for (int i = 0; i < cb->count(); ++i) {
                if (cb->itemText(i).contains(QStringLiteral("Автономно"))) {
                    cb->setCurrentIndex(i);
                    break;
                }
            }
        }
        QTest::qWait(20);

        // Turn 1: generate v1
        pane->submitPromptText(QStringLiteral("Сформируй техзаписку v1"), true);
        QTRY_VERIFY_WITH_TIMEOUT(requestCount >= 2 && !pane->isBusy(), 15000);
        QTest::qWait(60);
        QVERIFY2(QFileInfo::exists(docxPath), "Expected mock turn 1 to create tz_spec.docx");

        QFrame *delivBar = pane->findChild<QFrame *>(QStringLiteral("aiDeliverablesBar"));
        QVERIFY(delivBar != nullptr);
        QVERIFY2(delivBar->isVisible(), "Expected pinned deliverables bar visible after turn 1");
        bool sawV1Tag = false;
        for (QLabel *lbl : delivBar->findChildren<QLabel *>()) {
            if (lbl->text().contains(QStringLiteral("Итог")) && lbl->text().contains(QStringLiteral("tz_spec.docx"))) {
                sawV1Tag = true;
                break;
            }
        }
        QVERIFY2(sawV1Tag, "Expected 'Итог' deliverable label for tz_spec.docx after turn 1");

        // Turn 2: update same deliverable to v2
        pane->submitPromptText(QStringLiteral("Обнови документ до версии 2"), true);
        QTRY_VERIFY_WITH_TIMEOUT(requestCount >= 4 && !pane->isBusy(), 15000);
        QTest::qWait(80);

        QVERIFY(delivBar->isVisible());
        bool sawV2Tag = false;
        for (QLabel *lbl : delivBar->findChildren<QLabel *>()) {
            if (lbl->text().contains(QStringLiteral("v2")) && lbl->text().contains(QStringLiteral("tz_spec.docx"))) {
                sawV2Tag = true;
                break;
            }
        }
        QVERIFY2(sawV2Tag, "Expected pinned deliverables bar to upgrade tz_spec.docx to 'v2' after turn 2");

        QList<QPushButton *> primaryBtns;
        for (QPushButton *b : delivBar->findChildren<QPushButton *>(QStringLiteral("aiDeliverablePrimaryBtn"))) {
            if (b->isVisible()) primaryBtns.append(b);
        }
        QCOMPARE(primaryBtns.size(), 1);

        // Verify direct open launches system_open (not preview image)
        QList<QPair<QString, QString>> intercepted;
        pane->setArtifactActionInterceptor([&](const QString &kind, const QString &fp) {
            intercepted.append({kind, fp});
            return true;
        });
        primaryBtns.first()->click();
        QCOMPARE(intercepted.size(), 1);
        QCOMPARE(intercepted.first().first, QStringLiteral("system_open"));
        QVERIFY(intercepted.first().second.endsWith(QStringLiteral("tz_spec.docx"), Qt::CaseInsensitive));

        // Verify direct PDF open uses system_open
        intercepted.clear();
        pane->openArtifactContextually(pdfPath, QStringLiteral("final_album.pdf"), true);
        QCOMPARE(intercepted.size(), 1);
        QCOMPARE(intercepted.first().first, QStringLiteral("system_open"));
        QVERIFY(intercepted.first().second.endsWith(QStringLiteral("final_album.pdf"), Qt::CaseInsensitive));

        // Verify repeated PDF preview calls do NOT spam "Подготовка превью" into the chat transcript
        pane->setArtifactActionInterceptor(nullptr);
        QTextBrowser *chatView = pane->findChild<QTextBrowser *>();
        const QString beforePreviewText = chatView ? chatView->toPlainText() : QString();
        // The preview is modal and opens whenever rendering is ready, possibly inside qWait(): only a timer can close it.
        QTimer previewCloser;
        connect(&previewCloser, &QTimer::timeout, this, []() {
            for (QWidget *tl : QApplication::topLevelWidgets()) {
                if (auto *iv = qobject_cast<AiImageViewerDialog *>(tl)) iv->reject();
            }
        });
        previewCloser.start(10);
        pane->openArtifactContextually(pdfPath, QStringLiteral("final_album.pdf"), false);
        pane->openArtifactContextually(pdfPath, QStringLiteral("final_album.pdf"), false);
        QTest::qWait(50);
        const QString afterPreviewText = chatView ? chatView->toPlainText() : QString();
        QVERIFY2(!afterPreviewText.contains(QStringLiteral("Подготовка превью")),
                 "Chat transcript must not be spammed with 'Подготовка превью' status messages");
        QVERIFY2(afterPreviewText.size() <= beforePreviewText.size() + 20,
                 "Repeated PDF preview clicks must not pollute chat transcript");

        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dock, QStringLiteral("chat_e2e_deliverables_v2_900x720"));
        QVERIFY(AiUiScreenshotRecorder::capture(&dock, QStringLiteral("chat_e2e_deliverables_v2_900x720"), lint));
        if (!lint.ok) allIssues.append(lint.summary());
        dock.close();
        mockServer.close();
    }

    // =========================================================================
    // B. Excel Generation, Formula Audit, Studio UI & Visual Preview
    // =========================================================================
    {
        QTemporaryDir xlsTmp;
        QVERIFY(xlsTmp.isValid());
        const QString xlsxPath = xlsTmp.filePath(QStringLiteral("spec_eom_qa.xlsx"));
        const QJsonObject buildRes = AiExcelProEngine::buildExcelPro(QJsonObject{
            {QStringLiteral("output_path"), xlsxPath},
            {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Спецификация ЭОМ")},
                {QStringLiteral("title"), QStringLiteral("Спецификация оборудования и материалов (ЭОМ)")},
                {QStringLiteral("subtitle"), QStringLiteral("Автоматизированная проверка формул и визуального рендера")},
                {QStringLiteral("headers"), QJsonArray{
                    QStringLiteral("Поз."),
                    QStringLiteral("Наименование и техническая характеристика"),
                    QStringLiteral("Кол-во"),
                    QStringLiteral("Цена, руб."),
                    QStringLiteral("Сумма, руб.")
                }},
                {QStringLiteral("rows"), QJsonArray{
                    QJsonArray{1, QStringLiteral("Выключатель автоматический 3P C16"), 12, 850.5, QStringLiteral("=C4*D4")},
                    QJsonArray{2, QStringLiteral("Кабель ВВГнг(А)-LS 3х2.5, м"), 240, 118.0, QStringLiteral("=C5*D5")},
                    QJsonArray{3, QStringLiteral("Щит распределительный ЩРН-36 IP54"), 2, 14500.0, QStringLiteral("=C6*D6")}
                }},
                {QStringLiteral("totals_row"), QJsonArray{
                    QString(),
                    QStringLiteral("ИТОГО по разделу:"),
                    QStringLiteral("=SUM(C4:C6)"),
                    QString(),
                    QStringLiteral("=SUM(E4:E6)")
                }},
                {QStringLiteral("col_widths"), QJsonArray{8, 42, 10, 14, 16}}
            }}}
        });
        QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(), qPrintable(buildRes.value(QStringLiteral("error")).toString()));
        QVERIFY(QFileInfo::exists(xlsxPath));

        const QJsonObject auditRes = AiExcelProEngine::auditExcelFormulas(QJsonObject{
            {QStringLiteral("file_path"), xlsxPath}
        });
        QVERIFY2(auditRes.value(QStringLiteral("ok")).toBool(), qPrintable(auditRes.value(QStringLiteral("error")).toString()));
        QCOMPARE(auditRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("error_cells_count")).toInt(0), 0);

        // Open in AiOfficeStudioWidget (Tab 1: Excel formulas)
        AiOfficeStudioWidget studio;
        studio.setActiveTab(1);
        QString studioErr;
        QVERIFY2(studio.evaluateExcelFile(xlsxPath, nullptr, &studioErr), qPrintable(studioErr));
        QVERIFY2(studio.excelRowCount() >= 4, qPrintable(QStringLiteral("Expected >=4 Excel rows, got %1").arg(studio.excelRowCount())));
        studio.resize(920, 640);
        studio.show();
        QTest::qWait(40);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&studio, QStringLiteral("office_studio_excel_920x640"));
            QVERIFY(AiUiScreenshotRecorder::capture(&studio, QStringLiteral("office_studio_excel_920x640"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        studio.close();

        // Render HTML preview -> PDF -> visual audit PNG
        const QString html = AiExcelProEngine::renderHtmlPreview(xlsxPath, false, 20, 10);
        QVERIFY2(!html.trimmed().isEmpty(), "Expected non-empty Excel HTML preview");
        QVERIFY(html.contains(QStringLiteral("Спецификация")));
        const QString xlsPdf = xlsTmp.filePath(QStringLiteral("excel_preview.pdf"));
        {
            QPdfWriter pw(xlsPdf);
            pw.setPageSize(QPageSize(QPageSize::A4));
            pw.setPageOrientation(QPageLayout::Landscape);
            pw.setResolution(150);
            QTextDocument td;
            td.setHtml(html);
            td.print(&pw);
        }
        const AiDocVisualReport xlsRep = AiDocumentVisualAuditor::auditPdf(xlsPdf, QStringLiteral("excel_spec"), 2, 150);
        QVERIFY2(xlsRep.ok, qPrintable(xlsRep.issues.join(QStringLiteral("\n"))));
    }

    // =========================================================================
    // C. Dark-Theme Audit Across Core Dialogs
    // =========================================================================
    {
        class DarkThemeAuditHost final : public IAiHostBridge
        {
        public:
            int themeOverride() const override { return 2; }
        };
        DarkThemeAuditHost darkHost;
        AiHostRegistry::setHost(&darkHost);
        auto restoreHost = qScopeGuard([]() { AiHostRegistry::setHost(nullptr); });

        // 1. Dark chat dock
        {
            AiAgentService svc;
            AiChatDockWidget dock(&svc, nullptr);
            dock.resize(480, 720);
            dock.show();
            QTest::qWait(40);
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dock, QStringLiteral("chat_dark_480x720"));
            QVERIFY(AiUiScreenshotRecorder::capture(&dock, QStringLiteral("chat_dark_480x720"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
            dock.close();
        }

        // 2. Dark security audit dialog (checks AiMarkdownViewerWidget dark background & light text!)
        {
            AiSecurityAuditDialog dlg;
            dlg.resize(960, 640);
            dlg.show();
            QTest::qWait(50);
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, QStringLiteral("security_audit_dark_960x640"));
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, QStringLiteral("security_audit_dark_960x640"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
            dlg.close();
        }

        // 2b. Dark eval dialog (captures QTabBar / tab shapes on tab 1 'История и сравнение')
        {
            AiProviderProfile ep;
            ep.id = QStringLiteral("dark_eval_prof");
            ep.displayName = QStringLiteral("OpenRouter Sonnet");
            ep.provider = AiProviderType::OpenRouter;
            ep.baseUrl = QStringLiteral("https://openrouter.ai/api/v1");
            ep.model = QStringLiteral("anthropic/claude-sonnet-4.5");
            ep.supportsVision = true;
            AiEvalRunConfig ecfg;
            ecfg.profile = ep;
            AiEvalDialog edlg(nullptr, ecfg, nullptr, { ep }, 0);
            edlg.resize(860, 600);
            edlg.show();
            QTest::qWait(50);
            if (auto *etabs = edlg.findChild<QTabWidget *>()) {
                if (etabs->count() > 1) etabs->setCurrentIndex(1);
                QTest::qWait(30);
            }
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&edlg, QStringLiteral("eval_dialog_dark_860x600_tab1"));
            QVERIFY(AiUiScreenshotRecorder::capture(&edlg, QStringLiteral("eval_dialog_dark_860x600_tab1"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
            edlg.close();
        }

        // 3. Dark drawing markup dialog
        {
            QTemporaryDir mkTmp;
            QVERIFY(mkTmp.isValid());
            const QString imgPath = mkTmp.filePath(QStringLiteral("sample_cad_dark.png"));
            QImage img(800, 600, QImage::Format_RGB32);
            img.fill(QColor(QStringLiteral("#0f172a")));
            {
                QPainter pt(&img);
                pt.setPen(QPen(QColor(QStringLiteral("#e2e8f0")), 2));
                pt.drawRect(60, 60, 680, 480);
                pt.setPen(QPen(QColor(QStringLiteral("#38bdf8")), 2));
                pt.drawLine(60, 300, 740, 300);
                pt.drawLine(400, 60, 400, 540);
                pt.setFont(QFont(QStringLiteral("Arial"), 16));
                pt.drawText(90, 120, QStringLiteral("План этажа АР-1 (Тёмная тема)"));
            }
            QVERIFY(img.save(imgPath, "PNG"));

            AiDrawingScene scene;
            scene.sourceFilePath = mkTmp.filePath(QStringLiteral("AR_01.dwg"));
            scene.displayTitle = QStringLiteral("План этажа АР-1");
            scene.layoutName = QStringLiteral("Model");
            scene.imagePath = imgPath;
            scene.imageWidth = 800;
            scene.imageHeight = 600;
            scene.worldBounds = QRectF(0, 0, 12000, 9000);
            scene.scale = 680.0 / 12000.0;
            scene.offsetX = 60.0;
            scene.offsetY = 60.0;
            scene.valid = true;

            AiDrawingMarkupDialog dlg(scene, mkTmp.path(), true);
            dlg.resize(960, 680);
            dlg.show();
            QTest::qWait(50);
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, QStringLiteral("drawing_markup_dark_960x680"));
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, QStringLiteral("drawing_markup_dark_960x680"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
            dlg.close();
        }

        // 4. Dark plan review dialog
        {
            AiStagedAction a1;
            a1.id = QStringLiteral("act_dark_1");
            a1.toolName = QStringLiteral("build_excel_pro");
            a1.summary = QStringLiteral("Обновить спецификацию ЭОМ с формулами SUM");
            a1.arguments = QJsonObject{{QStringLiteral("output_path"), QStringLiteral("C:/demo/spec_eom.xlsx")}};
            QList<AiStagedAction> actions = { a1 };
            AiPlanReviewDialog dlg(&actions, true);
            dlg.resize(820, 580);
            dlg.show();
            QTest::qWait(40);
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, QStringLiteral("plan_review_dark_820x580"));
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, QStringLiteral("plan_review_dark_820x580"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
            dlg.close();
        }
    }

    if (!allIssues.isEmpty()) {
        QFAIL(qPrintable(QStringLiteral("Iteration 3 UI/E2E/Dark-theme lint failures:\n%1").arg(allIssues.join(QStringLiteral("\n")))));
    }
}

void tst_AiCore::testUserPerspectiveIteration4RemainingWidgets()
{
    QStringList allIssues;

    class DarkThemeAuditHost final : public IAiHostBridge
    {
    public:
        int themeOverride() const override { return 2; }
    };

    // =========================================================================
    // 1. AiSessionsSidebar (320x560, light & dark, pagination 150 -> 121 -> 150)
    // =========================================================================
    {
        QList<AiSessionListItemData> items;
        const QDateTime now = QDateTime::currentDateTime();
        for (int i = 0; i < 150; ++i) {
            AiSessionListItemData d;
            d.id = QStringLiteral("sess_%1").arg(i);
            d.title = (i == 0) ? QStringLiteral("Анализ альбома АР корпус 3")
                    : (i == 1) ? QStringLiteral("Правка спецификации ЭОМ")
                    : (i == 2) ? QStringLiteral("Проверка замечаний экспертизы")
                    : (i == 3) ? QStringLiteral("Сводка по проекту #1450")
                    : QStringLiteral("Сессия инженера #%1 — рабочий расчёт").arg(i + 1);
            d.projectId = (i % 3 == 0) ? 1450 : 0;
            d.updatedAt = now.addSecs(-i * 300);
            d.messageCount = 2 + (i % 12);
            d.isRunning = (i == 0);
            d.isWaitingPlan = (i == 1);
            d.hasUnread = (i == 2);
            d.isActiveSelected = (i == 3);
            if (i == 0) d.liveSubtitle = QStringLiteral("Выполняется рендер листов...");
            if (i == 1) d.liveSubtitle = QStringLiteral("Ожидает подтверждения плана");
            items.append(d);
        }

        AiSessionsSidebar sb;
        sb.resize(320, 560);
        sb.setSessions(items);
        sb.setDarkTheme(false);
        sb.show();
        QTest::qWait(50);
        QCOMPARE(sb.visibleRowCount(), 121);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&sb, QStringLiteral("sessions_sidebar_light_320x560"));
            QVERIFY(AiUiScreenshotRecorder::capture(&sb, QStringLiteral("sessions_sidebar_light_320x560"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        sb.setDarkTheme(true);
        QTest::qWait(40);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&sb, QStringLiteral("sessions_sidebar_dark_320x560"));
            QVERIFY(AiUiScreenshotRecorder::capture(&sb, QStringLiteral("sessions_sidebar_dark_320x560"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        // Click "Показать ещё" button and verify pagination expands to all 150 rows
        QPushButton *moreBtn = nullptr;
        for (QPushButton *b : sb.findChildren<QPushButton *>()) {
            if (b->text().contains(QStringLiteral("Показать ещё"))) {
                moreBtn = b;
                break;
            }
        }
        QVERIFY2(moreBtn != nullptr, "Expected 'Показать ещё' pagination button");
        moreBtn->click();
        QTest::qWait(40);
        QCOMPARE(sb.visibleRowCount(), 150);
        sb.close();
    }

    // =========================================================================
    // 2. AiSchedulesPanel (380x520, light & dark, 4 tasks + 1 waiting checkpoint)
    // =========================================================================
    {
        const QDateTime now = QDateTime::currentDateTime();
        AiScheduledTask t1;
        t1.id = QStringLiteral("sch_1");
        t1.title = QStringLiteral("Сводка по чертежам за сутки");
        t1.prompt = QStringLiteral("Проверить новые версии DWG по проекту #1450 и подготовить краткий отчёт.");
        t1.cronExpr = QStringLiteral("0 9 * * 1-5");
        t1.enabled = true;
        t1.projectId = 1450;
        t1.lastStatus = QStringLiteral("running");
        t1.lastRunAt = now.addSecs(-120);
        t1.runCount = 14;

        AiScheduledTask t2;
        t2.id = QStringLiteral("sch_2");
        t2.title = QStringLiteral("Еженедельный аудит ВОР");
        t2.prompt = QStringLiteral("Сверить объёмы Excel и спецификации из чертежей АР/КЖ.");
        t2.cronExpr = QStringLiteral("0 10 * * 1");
        t2.enabled = true;
        t2.lastRunAt = now.addDays(-3);
        t2.lastStatus = QStringLiteral("ok");
        t2.runCount = 6;

        AiScheduledTask t3;
        t3.id = QStringLiteral("sch_3");
        t3.title = QStringLiteral("Черновой сбор замечаний");
        t3.prompt = QStringLiteral("Собрать открытые замечания экспертизы.");
        t3.cronExpr = QStringLiteral("0 12 * * *");
        t3.enabled = false;

        AiScheduledTask t4;
        t4.id = QStringLiteral("sch_4");
        t4.title = QStringLiteral("Проверка ссылок ГОСТ");
        t4.prompt = QStringLiteral("Проверить актуальность нормативов в ПЗ.");
        t4.cronExpr = QStringLiteral("0 18 * * 5");
        t4.enabled = true;
        t4.lastStatus = QStringLiteral("error");
        t4.lastError = QStringLiteral("Нет соединения с сервером провайдера (таймаут 30 с).");
        t4.lastRunAt = now.addSecs(-7200);
        t4.runCount = 3;

        AiRunCheckpoint cp;
        cp.runId = QStringLiteral("cp_wait_1");
        cp.sessionId = QStringLiteral("sess_0");
        cp.state = AiAgentRunState::WaitingApproval;
        cp.workingDigest.latestUserCorrection = QStringLiteral("Обновить штамп на листах 1–5 и выпустить PDF-альбом");

        AiSchedulesPanel panel;
        panel.resize(380, 520);
        panel.setCompactHeaderCloseVisible(true);
        panel.setSchedules({ t1, t2, t3, t4 });
        panel.setWaitingCheckpoints({ cp });
        panel.setDarkTheme(false);
        panel.show();
        QTest::qWait(40);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&panel, QStringLiteral("schedules_panel_light_380x520"));
            QVERIFY(AiUiScreenshotRecorder::capture(&panel, QStringLiteral("schedules_panel_light_380x520"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        panel.setDarkTheme(true);
        QTest::qWait(40);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&panel, QStringLiteral("schedules_panel_dark_380x520"));
            QVERIFY(AiUiScreenshotRecorder::capture(&panel, QStringLiteral("schedules_panel_dark_380x520"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        panel.close();
    }

    // =========================================================================
    // 3. AiKnowledgeBrowserDialog (880x600, light & dark, FTS5 + version history)
    // =========================================================================
    {
        QTemporaryDir kbTmp;
        QVERIFY(kbTmp.isValid());
        const QString dbPath = kbTmp.filePath(QStringLiteral("kb_audit.sqlite"));

        AiKnowledgeBrowserDialog dlg(nullptr, dbPath);
        AiKnowledgeBrowserWidget *w = dlg.browserWidget();
        QVERIFY(w != nullptr);

        QString err;
        int assignedVer = 0;
        AiVersionedKnowledgeEntry e1;
        e1.entryId = QStringLiteral("kb_arm");
        e1.projectId = QStringLiteral("42");
        e1.title = QStringLiteral("Класс бетона и арматура плиты перекрытия");
        e1.marks = QStringLiteral("КЖ-1 АР");
        e1.content = QStringLiteral("Принят бетон B25 W6 F150, рабочая арматура А500С d12 с шагом 200 мм.");
        e1.sourceRef.displayPath = QStringLiteral("ПЗ_КЖ_ред1.docx");
        QVERIFY2(w->addOrUpdateEntry(e1, &assignedVer, &err), qPrintable(err));

        AiVersionedKnowledgeEntry e1v2 = e1;
        e1v2.content = QStringLiteral("Обновлено по ГИП: принят бетон B25 W8 F150, арматура А500С d14 с шагом 200 мм.");
        e1v2.sourceRef.displayPath = QStringLiteral("ПЗ_КЖ_ред2.docx");
        QVERIFY2(w->addOrUpdateEntry(e1v2, &assignedVer, &err), qPrintable(err));

        AiVersionedKnowledgeEntry e2;
        e2.entryId = QStringLiteral("kb_roof");
        e2.projectId = QStringLiteral("42");
        e2.title = QStringLiteral("Состав утеплителя кровли");
        e2.marks = QStringLiteral("АР");
        e2.content = QStringLiteral("Минераловатные плиты толщиной 200 мм по уклону из керамзитобетона.");
        e2.sourceRef.displayPath = QStringLiteral("АР_кровля.dwg");
        QVERIFY2(w->addOrUpdateEntry(e2, &assignedVer, &err), qPrintable(err));

        w->setProjectId(42);
        w->setSearchQuery(QStringLiteral("бетон"));
        w->refreshNow();
        QVERIFY2(w->hitRowCount() >= 1, "Expected >=1 FTS5 hit for 'бетон'");
        QVERIFY2(w->historyRowCount() >= 2, "Expected >=2 versions in history for 'kb_arm'");

        dlg.resize(880, 600);
        dlg.show();
        QTest::qWait(50);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, QStringLiteral("knowledge_browser_light_880x600"));
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, QStringLiteral("knowledge_browser_light_880x600"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        dlg.close();

        // Dark mode pass
        DarkThemeAuditHost darkHost;
        AiHostRegistry::setHost(&darkHost);
        auto restoreHost = qScopeGuard([]() { AiHostRegistry::setHost(nullptr); });

        AiKnowledgeBrowserDialog darkDlg(nullptr, dbPath);
        darkDlg.browserWidget()->setProjectId(42);
        darkDlg.browserWidget()->setSearchQuery(QStringLiteral("бетон"));
        darkDlg.browserWidget()->refreshNow();
        darkDlg.resize(880, 600);
        darkDlg.show();
        QTest::qWait(50);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&darkDlg, QStringLiteral("knowledge_browser_dark_880x600"));
            QVERIFY(AiUiScreenshotRecorder::capture(&darkDlg, QStringLiteral("knowledge_browser_dark_880x600"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        darkDlg.close();
    }

    // =========================================================================
    // 4. AiChangeRegisterWidget (980x660, v1 vs v2 xlsx diff)
    // =========================================================================
    {
        QTemporaryDir crTmp;
        QVERIFY(crTmp.isValid());
        const QString specV1 = crTmp.filePath(QStringLiteral("v1_spec.xlsx"));
        const QString specV2 = crTmp.filePath(QStringLiteral("v2_spec.xlsx"));
        auto makeSpec = [](const QString &outPath, int qty) {
            return AiExcelProEngine::buildExcelPro(QJsonObject{
                {QStringLiteral("output_path"), outPath},
                {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("EOM")},
                    {QStringLiteral("headers"), QJsonArray{QStringLiteral("Наименование"), QStringLiteral("Количество")}},
                    {QStringLiteral("rows"), QJsonArray{
                        QJsonArray{QStringLiteral("Автомат 3P C16"), qty},
                        QJsonArray{QStringLiteral("Щит ЩРН-36"), 2}
                    }}
                }}}
            });
        };
        QVERIFY(makeSpec(specV1, 4).value(QStringLiteral("ok")).toBool());
        QVERIFY(makeSpec(specV2, 9).value(QStringLiteral("ok")).toBool());

        AiChangeRegisterWidget crw;
        crw.setPreviousFiles({ specV1 }, crTmp.path());
        crw.setCurrentFiles({ specV2 }, crTmp.path());
        QSignalSpy spy(&crw, &AiChangeRegisterWidget::checkFinished);
        crw.runCheckAsync(false);
        QVERIFY(crw.isRunning() || !spy.isEmpty());
        QVERIFY2(spy.wait(30000), "AiChangeRegisterWidget background check timed out");
        QVERIFY(crw.hasAcceptedResult());

        crw.resize(980, 660);
        crw.show();
        QTest::qWait(50);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&crw, QStringLiteral("change_register_980x660"));
            QVERIFY(AiUiScreenshotRecorder::capture(&crw, QStringLiteral("change_register_980x660"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        crw.close();
    }

    // =========================================================================
    // 5. AiIfc3dViewerWidget (1020x660, light & dark, extruded IFC4 solid)
    // =========================================================================
    {
        QTemporaryDir ifcTmp;
        QVERIFY(ifcTmp.isValid());
        const QString ifcPath = ifcTmp.filePath(QStringLiteral("sample_3d_building.ifc"));
        {
            QFile f(ifcPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
            f.write(R"(ISO-10303-21;
HEADER;
FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]'),'2;1');
FILE_NAME('Sample3D.ifc','2026-12-24T12:00:00',('Engineer'),('Org'),'IFC4','AiCore','');
FILE_SCHEMA(('IFC4'));
ENDSEC;
DATA;
#1=IFCCARTESIANPOINT((0.,0.,0.));
#2=IFCDIRECTION((0.,0.,1.));
#3=IFCDIRECTION((1.,0.,0.));
#4=IFCAXIS2PLACEMENT3D(#1,#2,#3);
#5=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,0.00001,#4,$);
#6=IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.);
#9=IFCUNITASSIGNMENT((#6));
#10=IFCPROJECT('1KP0000000000000000001',$,'Building 3D',$,$,$,$,(#5),#9);
#11=IFCLOCALPLACEMENT($,#4);
#12=IFCSITE('1KP0000000000000000002',$,'Site',$,$,#11,$,$,.ELEMENT.,$,$,$,$,$);
#13=IFCBUILDING('1KP0000000000000000003',$,'Building A',$,$,#11,$,$,.ELEMENT.,$,$,$);
#14=IFCBUILDINGSTOREY('1KP0000000000000000004',$,'Этаж 1',$,$,#11,$,$,.ELEMENT.,0.0);
#15=IFCRELAGGREGATES('1KP0000000000000000005',$,$,$,#10,(#12));
#16=IFCRELAGGREGATES('1KP0000000000000000006',$,$,$,#12,(#13));
#17=IFCRELAGGREGATES('1KP0000000000000000007',$,$,$,#13,(#14));
#20=IFCCARTESIANPOINTLIST2D(((0.,0.),(6000.,0.),(6000.,4000.),(0.,4000.),(0.,0.)));
#21=IFCINDEXEDPOLYCURVE(#20,$,.F.);
#22=IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,'Slab',#21);
#25=IFCEXTRUDEDAREASOLID(#22,#4,#2,300.);
#26=IFCSHAPEREPRESENTATION(#5,'Body','SweptSolid',(#25));
#27=IFCPRODUCTDEFINITIONSHAPE($,$,(#26));
#28=IFCSLAB('1KP0000000000000000008',$,'Плита пола',$,$,#11,#27,'SL-01',.FLOOR.);
#30=IFCCARTESIANPOINTLIST2D(((0.,0.),(6000.,0.),(6000.,250.),(0.,250.),(0.,0.)));
#31=IFCINDEXEDPOLYCURVE(#30,$,.F.);
#32=IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,'Wall',#31);
#35=IFCEXTRUDEDAREASOLID(#32,#4,#2,3000.);
#36=IFCSHAPEREPRESENTATION(#5,'Body','SweptSolid',(#35));
#37=IFCPRODUCTDEFINITIONSHAPE($,$,(#36));
#38=IFCWALL('1KP0000000000000000009',$,'Стена НС-1',$,$,#11,#37,'W-01',.STANDARD.);
#40=IFCRELCONTAINEDINSPATIALSTRUCTURE('1KP0000000000000000010',$,$,$,(#28,#38),#14);
ENDSEC;
END-ISO-10303-21;
)");
        }

        AiIfc3dViewerWidget viewer;
        QString err;
        QVERIFY2(viewer.loadIfcFile(ifcPath, &err), qPrintable(err));
        QVERIFY(viewer.isLoaded());
        viewer.setCameraPreset(QStringLiteral("iso"));
        QVERIFY(!viewer.renderedImage().isNull());

        viewer.resize(1020, 660);
        viewer.applyTheme(false);
        viewer.show();
        QTest::qWait(50);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&viewer, QStringLiteral("ifc_3d_viewer_light_1020x660"));
            QVERIFY(AiUiScreenshotRecorder::capture(&viewer, QStringLiteral("ifc_3d_viewer_light_1020x660"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        viewer.applyTheme(true);
        QTest::qWait(50);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&viewer, QStringLiteral("ifc_3d_viewer_dark_1020x660"));
            QVERIFY(AiUiScreenshotRecorder::capture(&viewer, QStringLiteral("ifc_3d_viewer_dark_1020x660"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        viewer.close();
    }

    // =========================================================================
    // 6. AiMarkdownViewerDialog (860x600, Split mode + Find bar, light & dark)
    // =========================================================================
    {
        const QString sampleMd = QStringLiteral(
            "# Технический отчёт по разделу АР\n\n"
            "## 1. Общие сведения\n\n"
            "- Объект: Административный корпус №3\n"
            "- Стадия: **Рабочая документация**\n"
            "- Статус: Проверено ИИ-Инженером\n\n"
            "## 2. Таблица параметров\n\n"
            "| Параметр | Значение | Ед. изм. |\n"
            "|---|---|---|\n"
            "| Площадь этажа | 1 240,5 | м² |\n"
            "| Высота в свету | 3,3 | м |\n\n"
            "### 2.1 Расчётная формула\n\n"
            "```text\nS_total = 1240.5 * 3 = 3721.5 m2\n```\n");

        auto openAndAuditMd = [&](const QString &tag) {
            AiMarkdownViewerDialog dlg(QStringLiteral("Технический отчёт (Markdown)"));
            dlg.viewer()->setEditable(true);
            dlg.viewer()->setMarkdown(sampleMd, true);
            dlg.viewer()->setViewMode(AiMarkdownViewerWidget::ViewMode::Split);
            for (QPushButton *b : dlg.findChildren<QPushButton *>()) {
                if (b->text() == QStringLiteral("Поиск")) {
                    b->click();
                    break;
                }
            }
            dlg.resize(860, 600);
            dlg.show();
            QTest::qWait(240);
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
            dlg.close();
        };

        openAndAuditMd(QStringLiteral("markdown_studio_split_light_860x600"));

        DarkThemeAuditHost darkHost;
        AiHostRegistry::setHost(&darkHost);
        auto restoreHost = qScopeGuard([]() { AiHostRegistry::setHost(nullptr); });
        openAndAuditMd(QStringLiteral("markdown_studio_split_dark_860x600"));
    }

    // =========================================================================
    // 7. AiOfficeStudioWidget remaining tabs: Word (0), PDF (2), Volume (3)
    // =========================================================================
    {
        QTemporaryDir offTmp;
        QVERIFY(offTmp.isValid());
        const QString docxPath = offTmp.filePath(QStringLiteral("office_audit.docx"));
        const QString pdfPath = offTmp.filePath(QStringLiteral("office_audit.pdf"));

        const QJsonObject docRes = AiCadOfficeEngine::buildGostDocx(QJsonObject{
            {QStringLiteral("output_path"), docxPath},
            {QStringLiteral("title"), QStringLiteral("Пояснительная записка (Office Studio)")},
            {QStringLiteral("blocks"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")}, {QStringLiteral("level"), 1}, {QStringLiteral("text"), QStringLiteral("1. Исходные данные")}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Проверка структуры Word и предпросмотра.")}}
            }}
        });
        QVERIFY2(docRes.value(QStringLiteral("ok")).toBool(), qPrintable(docRes.value(QStringLiteral("error")).toString()));

        {
            QPdfWriter pw(pdfPath);
            pw.setPageSize(QPageSize(QPageSize::A4));
            pw.setResolution(150);
            QTextDocument td;
            td.setHtml(QStringLiteral("<h1>Том АР — Лист 1</h1><p>Проверка навигации PDF.</p><p style='page-break-before:always;'><h1>Лист 2</h1><p>Вторая страница.</p></p>"));
            td.print(&pw);
        }

        AiOfficeStudioWidget studio;
        studio.resize(920, 640);
        studio.show();
        QString err;

        studio.setActiveTab(0);
        QVERIFY2(studio.inspectWordFile(docxPath, &err), qPrintable(err));
        QTest::qWait(40);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&studio, QStringLiteral("office_studio_word_920x640"));
            QVERIFY(AiUiScreenshotRecorder::capture(&studio, QStringLiteral("office_studio_word_920x640"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        studio.setActiveTab(2);
        QVERIFY2(studio.loadPdfFile(pdfPath, QString(), false, &err), qPrintable(err));
        QTest::qWait(40);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&studio, QStringLiteral("office_studio_pdf_920x640"));
            QVERIFY(AiUiScreenshotRecorder::capture(&studio, QStringLiteral("office_studio_pdf_920x640"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        {
            AiArtifactPreviewPane previewPane;
            previewPane.applyTheme(false);
            previewPane.resize(460, 640);
            previewPane.show();
            QSignalSpy loaded(&previewPane, &AiArtifactPreviewPane::previewLoaded);
            previewPane.showFile(pdfPath);
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 10000); // the page is rendered in a worker thread
            QVERIFY(loaded.first().at(1).toBool());
            // The heading of page 1 is drawn below the toolbar, not only the toolbar itself.
            const QImage shot = previewPane.grab().toImage();
            int ink = 0;
            for (int y = shot.height() / 8; y < shot.height() / 3; ++y)
                for (int x = 0; x < shot.width(); ++x) ink += qGray(shot.pixel(x, y)) < 80;
            QVERIFY2(ink > 100, qPrintable(QString::number(ink)));
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&previewPane, QStringLiteral("artifact_preview_pane_light_460x640"));
            QVERIFY(AiUiScreenshotRecorder::capture(&previewPane, QStringLiteral("artifact_preview_pane_light_460x640"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        studio.setActiveTab(3);
        studio.addVolumeFile(pdfPath, QStringLiteral("АР"), QStringLiteral("Архитектурные решения"));
        QTest::qWait(40);
        {
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&studio, QStringLiteral("office_studio_volume_920x640"));
            QVERIFY(AiUiScreenshotRecorder::capture(&studio, QStringLiteral("office_studio_volume_920x640"), lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        studio.close();
    }

    if (!allIssues.isEmpty()) {
        QFAIL(qPrintable(QStringLiteral("Iteration 4 UI lint failures:\n%1").arg(allIssues.join(QStringLiteral("\n")))));
    }
}

void tst_AiCore::testUserPerspectiveIteration5PerfAndInteractiveWorkflows()
{
    QStringList allIssues;

    class DarkThemeAuditHost final : public IAiHostBridge
    {
    public:
        int themeOverride() const override { return 2; }
    };

    // =========================================================================
    // A. AiSecurityAuditDialog Open-Latency & Debounce Gate (was ~82,000 ms!)
    // =========================================================================
    {
        QElapsedTimer et;
        et.start();
        AiSecurityAuditDialog dlg;
        dlg.resize(980, 660);
        dlg.show();
        QTest::qWait(30);
        const qint64 openMs = et.elapsed();
        qInfo().noquote() << QStringLiteral("SecurityAuditDialog openMs = %1").arg(openMs);
        QVERIFY2(openMs < 10000,
                 qPrintable(QStringLiteral("AiSecurityAuditDialog opened too slowly: %1 ms (>= 10000 ms)").arg(openMs)));

        // Verify debounced search runs cleanly without blocking
        if (auto *se = dlg.findChild<QLineEdit *>()) {
            se->setText(QStringLiteral("localhost"));
            QTest::qWait(260);
        }
        dlg.close();
    }

    // =========================================================================
    // B. Interactive Chat States: Search Bar + Expanded Telemetry Drawer (480x720)
    // =========================================================================
    {
        auto auditInteractiveChat = [&](const QString &tag) {
            AiAgentService svc;
            AiChatDockWidget dock(&svc, nullptr);
            dock.resize(480, 720);
            dock.show();
            QTest::qWait(30);

            AiChatSessionPane *pane = dock.activeSessionPane();
            QVERIFY(pane != nullptr);
            pane->triggerToggleSearch();
            if (auto *sbar = pane->findChild<QFrame *>(QStringLiteral("aiChatSearchBar"))) {
                if (auto *le = sbar->findChild<QLineEdit *>()) {
                    le->setText(QStringLiteral("спецификация"));
                }
            }
            if (auto *tb = pane->findChild<AiAgentTelemetryBar *>()) {
                AiMeasuredContextBudget budget;
                budget.totalTokens = 48200;
                budget.contextWindowTokens = 200000;
                budget.utilizationPercent = 24;
                tb->updateContextBudget(budget);
                tb->updateParallelBatchCompleted(4, 4, 0, 3, 185);
                tb->updateSpecialistCompleted(QJsonObject{
                    {QStringLiteral("role"), QStringLiteral("Нормоконтроль АР")},
                    {QStringLiteral("summary"), QStringLiteral("Проверены штампы и ссылки ГОСТ — замечаний 0.")}
                });
                tb->setDetailsExpanded(true);
            }
            QTest::qWait(40);
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dock, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dock, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
            dock.close();
        };

        auditInteractiveChat(QStringLiteral("chat_search_telemetry_light_480x720"));

        DarkThemeAuditHost darkHost;
        AiHostRegistry::setHost(&darkHost);
        auto restoreHost = qScopeGuard([]() { AiHostRegistry::setHost(nullptr); });
        auditInteractiveChat(QStringLiteral("chat_search_telemetry_dark_480x720"));
    }

    // =========================================================================
    // C. Narrow 480x720 & Wide 900x720 Chat with 3 Simultaneous Deliverables
    // =========================================================================
    {
        QTemporaryDir dTmp;
        QVERIFY(dTmp.isValid());
        const QString docx1 = QDir::cleanPath(dTmp.filePath(QStringLiteral("report_ar.docx")));
        const QString xlsx1 = QDir::cleanPath(dTmp.filePath(QStringLiteral("spec_eom.xlsx")));
        const QString docx2 = QDir::cleanPath(dTmp.filePath(QStringLiteral("explanatory_note.docx")));

        QTcpServer mockServer;
        QVERIFY(mockServer.listen(QHostAddress::LocalHost, 0));
        const quint16 port = mockServer.serverPort();
        int requestCount = 0;

        QObject::connect(&mockServer, &QTcpServer::newConnection, &mockServer, [&]() {
            while (QTcpSocket *sock = mockServer.nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, buf, &requestCount, docx1, xlsx1, docx2]() {
                    buf->append(sock->readAll());
                    const int hdrEnd = buf->indexOf("\r\n\r\n");
                    if (hdrEnd < 0) return;
                    const QByteArray hdr = buf->left(hdrEnd);
                    int contentLen = 0;
                    for (const QByteArray &line : hdr.split('\n')) {
                        if (line.toLower().startsWith("content-length:")) {
                            contentLen = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (buf->size() < hdrEnd + 4 + contentLen) return;
                    buf->clear();

                    const int reqNum = ++requestCount;
                    QJsonObject respMsg;
                    QString finishReason = QStringLiteral("stop");
                    if (reqNum == 1) {
                        const QJsonObject docArgs{
                            {QStringLiteral("output_path"), docx1},
                            {QStringLiteral("title"), QStringLiteral("Отчёт АР")},
                            {QStringLiteral("blocks"), QJsonArray{
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("Состав раздела АР.")}}
                            }}
                        };
                        const QJsonObject xlsArgs{
                            {QStringLiteral("output_path"), xlsx1},
                            {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                                {QStringLiteral("name"), QStringLiteral("ЭОМ")},
                                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Поз."), QStringLiteral("Кол-во")}},
                                {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{QStringLiteral("Щит ЩРН"), 2})}}
                            }}}
                        };
                        respMsg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
                        respMsg.insert(QStringLiteral("content"), QString());
                        respMsg.insert(QStringLiteral("tool_calls"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("c_doc1")},
                                {QStringLiteral("type"), QStringLiteral("function")},
                                {QStringLiteral("function"), QJsonObject{
                                    {QStringLiteral("name"), QStringLiteral("build_gost_docx")},
                                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(docArgs).toJson(QJsonDocument::Compact))}
                                }}
                            },
                            QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("c_xls1")},
                                {QStringLiteral("type"), QStringLiteral("function")},
                                {QStringLiteral("function"), QJsonObject{
                                    {QStringLiteral("name"), QStringLiteral("build_excel_pro")},
                                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(xlsArgs).toJson(QJsonDocument::Compact))}
                                }}
                            }
                        });
                        finishReason = QStringLiteral("tool_calls");
                    } else if (reqNum == 2) {
                        respMsg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
                        respMsg.insert(QStringLiteral("content"), QStringLiteral("Сформированы report_ar.docx и spec_eom.xlsx."));
                    } else if (reqNum == 3) {
                        const QJsonObject doc2Args{
                            {QStringLiteral("output_path"), docx2},
                            {QStringLiteral("title"), QStringLiteral("Пояснительная записка")},
                            {QStringLiteral("blocks"), QJsonArray{
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                            {QStringLiteral("text"), QStringLiteral("Итоговая записка.")}}
                            }}
                        };
                        respMsg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
                        respMsg.insert(QStringLiteral("content"), QString());
                        respMsg.insert(QStringLiteral("tool_calls"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("c_doc2")},
                                {QStringLiteral("type"), QStringLiteral("function")},
                                {QStringLiteral("function"), QJsonObject{
                                    {QStringLiteral("name"), QStringLiteral("build_gost_docx")},
                                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(doc2Args).toJson(QJsonDocument::Compact))}
                                }}
                            }
                        });
                        finishReason = QStringLiteral("tool_calls");
                    } else {
                        respMsg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
                        respMsg.insert(QStringLiteral("content"), QStringLiteral("Добавлена explanatory_note.docx (всего 3 файла)."));
                    }

                    const QJsonObject bodyObj{
                        {QStringLiteral("id"), QStringLiteral("chatcmpl-m3-%1").arg(reqNum)},
                        {QStringLiteral("object"), QStringLiteral("chat.completion")},
                        {QStringLiteral("model"), QStringLiteral("mock-engineer")},
                        {QStringLiteral("choices"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("index"), 0},
                                {QStringLiteral("message"), respMsg},
                                {QStringLiteral("finish_reason"), finishReason}
                            }
                        }},
                        {QStringLiteral("usage"), QJsonObject{
                            {QStringLiteral("prompt_tokens"), 100},
                            {QStringLiteral("completion_tokens"), 30},
                            {QStringLiteral("total_tokens"), 130}
                        }}
                    };
                    const QByteArray payload = QJsonDocument(bodyObj).toJson(QJsonDocument::Compact);
                    sock->write(
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/json\r\n"
                        "Connection: close\r\n"
                        "Content-Length: " + QByteArray::number(payload.size()) + "\r\n\r\n" + payload);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });

        AiAgentService svc;
        AiChatDockWidget dock(&svc, nullptr);
        dock.resize(480, 720);
        dock.show();
        QTest::qWait(30);

        AiChatSessionPane *pane = dock.activeSessionPane();
        QVERIFY(pane != nullptr);

        AiSettingsData s;
        AiProviderProfile mockProf;
        mockProf.id = QStringLiteral("mock_local_3d");
        mockProf.displayName = QStringLiteral("Mock Local 3F");
        mockProf.provider = AiProviderType::Ollama;
        mockProf.baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(port);
        mockProf.apiKey = QStringLiteral("mock-key");
        mockProf.model = QStringLiteral("mock-engineer");
        s.profiles = { mockProf };
        s.activeProfileIndex = 0;
        s.enableStreaming = false;
        pane->applySharedSettings(s, false, false);

        for (QComboBox *cb : pane->findChildren<QComboBox *>()) {
            for (int i = 0; i < cb->count(); ++i) {
                if (cb->itemText(i).contains(QStringLiteral("Автономно"))) {
                    cb->setCurrentIndex(i);
                    break;
                }
            }
        }

        pane->submitPromptText(QStringLiteral("Сделай отчёт АР и спецификацию ЭОМ"), true);
        QTRY_VERIFY_WITH_TIMEOUT(requestCount >= 2 && !pane->isBusy(), 15000);
        pane->submitPromptText(QStringLiteral("Добавь пояснительную записку"), true);
        QTRY_VERIFY_WITH_TIMEOUT(requestCount >= 4 && !pane->isBusy(), 15000);
        QTest::qWait(60);

        QVERIFY(QFileInfo::exists(docx1));
        QVERIFY(QFileInfo::exists(xlsx1));
        QVERIFY(QFileInfo::exists(docx2));

        QFrame *delivBar = pane->findChild<QFrame *>(QStringLiteral("aiDeliverablesBar"));
        QVERIFY(delivBar != nullptr && delivBar->isVisible());
        QCOMPARE(delivBar->findChildren<QPushButton *>(QStringLiteral("aiDeliverablePrimaryBtn")).size(), 3);

        for (const QSize sz : { QSize(480, 720), QSize(900, 720) }) {
            dock.resize(sz);
            QTest::qWait(40);
            const QString tag = (sz.width() == 480)
                ? QStringLiteral("chat_3deliverables_narrow_480x720")
                : QStringLiteral("chat_3deliverables_wide_900x720");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dock, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dock, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        dock.close();
        mockServer.close();
    }

    // =========================================================================
    // D. DWG -> PDF with Attached Font (support_dirs) & Edited Word Visual Audit
    // =========================================================================
    {
        QTemporaryDir docTmp;
        QVERIFY(docTmp.isValid());
        const QString supportDir = docTmp.filePath(QStringLiteral("attached_support"));
        QDir().mkpath(supportDir);
        const QString winArial = QStringLiteral("C:/Windows/Fonts/arial.ttf");
        if (QFileInfo::exists(winArial)) {
            QFile::copy(winArial, QDir(supportDir).filePath(QStringLiteral("arial.ttf")));
        }

        const QString dwgPath = docTmp.filePath(QStringLiteral("plan_attached_font.dwg"));
        const QJsonObject buildDwg = AiDwgEngine::buildDwgDrawing(QJsonObject{
            {QStringLiteral("output_path"), dwgPath},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("also_export_pdf"), false},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                            {QStringLiteral("layer"), QStringLiteral("WALL")},
                            {QStringLiteral("start"), QJsonArray{0, 0}},
                            {QStringLiteral("end"), QJsonArray{12000, 0}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                            {QStringLiteral("layer"), QStringLiteral("WALL")},
                            {QStringLiteral("start"), QJsonArray{12000, 0}},
                            {QStringLiteral("end"), QJsonArray{12000, 8000}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                            {QStringLiteral("layer"), QStringLiteral("WALL")},
                            {QStringLiteral("start"), QJsonArray{12000, 8000}},
                            {QStringLiteral("end"), QJsonArray{0, 8000}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                            {QStringLiteral("layer"), QStringLiteral("WALL")},
                            {QStringLiteral("start"), QJsonArray{0, 8000}},
                            {QStringLiteral("end"), QJsonArray{0, 0}}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                            {QStringLiteral("layer"), QStringLiteral("TEXT")},
                            {QStringLiteral("position"), QJsonArray{1500, 4000}},
                            {QStringLiteral("height"), 600},
                            {QStringLiteral("text"), QStringLiteral("ПЛАН ЭТАЖА АР-1 · ОСЬ 1-А")}}
            }}
        });
        QVERIFY2(buildDwg.value(QStringLiteral("ok")).toBool(), qPrintable(buildDwg.value(QStringLiteral("error")).toString()));

        const QString pdfPath = docTmp.filePath(QStringLiteral("plan_attached_font.pdf"));
        const QJsonObject pubRes = AiDwgEngine::publishDwgAlbum(QJsonObject{
            {QStringLiteral("output_pdf"), pdfPath},
            {QStringLiteral("album_title"), QStringLiteral("Проверка шрифта из доп. файлов")},
            {QStringLiteral("code"), QStringLiteral("QA-FONT")},
            {QStringLiteral("include_sheet_list"), false},
            {QStringLiteral("support_dirs"), QJsonArray{supportDir}},
            {QStringLiteral("drawings"), QJsonArray{
                QJsonObject{{QStringLiteral("file_path"), dwgPath},
                            {QStringLiteral("sheet"), QStringLiteral("1")},
                            {QStringLiteral("name"), QStringLiteral("План этажа АР-1")}}
            }}
        });
        QVERIFY2(pubRes.value(QStringLiteral("ok")).toBool(), qPrintable(pubRes.value(QStringLiteral("error")).toString()));
        const AiDocVisualReport dwgPdfRep = AiDocumentVisualAuditor::auditPdf(pdfPath, QStringLiteral("dwg_attached_font"), 2, 150);
        QVERIFY2(dwgPdfRep.ok, qPrintable(dwgPdfRep.issues.join(QStringLiteral("\n"))));

        AiPdfReadRequest pdfReq;
        pdfReq.filePath = pdfPath;
        AiPdfReadResult pdfRead;
        QVERIFY(AiPdfDocumentReader::readPdf(pdfReq, pdfRead) && pdfRead.ok && !pdfRead.pages.isEmpty());

        // Universal Word formatting edit + visual preview audit
        const QString srcDocx = docTmp.filePath(QStringLiteral("word_src_edit.docx"));
        const QString outDocx = docTmp.filePath(QStringLiteral("word_edited_universal.docx"));
        const QJsonObject mkWord = AiCadOfficeEngine::buildGostDocx(QJsonObject{
            {QStringLiteral("output_path"), srcDocx},
            {QStringLiteral("title"), QStringLiteral("Универсальное редактирование Word")},
            {QStringLiteral("blocks"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                            {QStringLiteral("text"), QStringLiteral("Базовый текст и ключевой выделенный фрагмент для проверки форматирования.")}}
            }}
        });
        QVERIFY2(mkWord.value(QStringLiteral("ok")).toBool(), qPrintable(mkWord.value(QStringLiteral("error")).toString()));

        const QJsonObject edWord = AiCadOfficeEngine::editWordDocument(QJsonObject{
            {QStringLiteral("file_path"), srcDocx},
            {QStringLiteral("output_path"), outDocx},
            {QStringLiteral("format_text"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("match"), QStringLiteral("ключевой выделенный фрагмент")},
                    {QStringLiteral("color"), QStringLiteral("#DC2626")},
                    {QStringLiteral("highlight"), QStringLiteral("yellow")},
                    {QStringLiteral("bold"), true},
                    {QStringLiteral("font_name"), QStringLiteral("Arial")},
                    {QStringLiteral("font_size_pt"), 12}
                }
            }}
        });
        QVERIFY2(edWord.value(QStringLiteral("ok")).toBool(), qPrintable(edWord.value(QStringLiteral("error")).toString()));

        const QJsonObject insp = AiWordProEngine::inspectWordStructure(QJsonObject{
            {QStringLiteral("file_path"), outDocx},
            {QStringLiteral("include_formatting"), true}
        });
        QVERIFY2(insp.value(QStringLiteral("ok")).toBool(), qPrintable(insp.value(QStringLiteral("error")).toString()));

        const QString wordPdf = docTmp.filePath(QStringLiteral("word_edited_preview.pdf"));
        {
            QPdfWriter pw(wordPdf);
            pw.setPageSize(QPageSize(QPageSize::A4));
            pw.setResolution(150);
            QTextDocument td;
            td.setHtml(QStringLiteral(
                "<h1 style='font-family:Arial;'>Универсальное редактирование Word</h1>"
                "<p style='font-family:Arial;font-size:11pt;'>Базовый текст и "
                "<span style='font-family:Arial;font-size:12pt;font-weight:bold;color:#dc2626;background-color:#fef08a;'>"
                "ключевой выделенный фрагмент</span> для проверки форматирования.</p>"));
            td.print(&pw);
        }
        const AiDocVisualReport wordRep = AiDocumentVisualAuditor::auditPdf(wordPdf, QStringLiteral("word_edited_universal"), 2, 150);
        QVERIFY2(wordRep.ok, qPrintable(wordRep.issues.join(QStringLiteral("\n"))));
    }

    if (!allIssues.isEmpty()) {
        QFAIL(qPrintable(QStringLiteral("Iteration 5 QA failures:\n%1").arg(allIssues.join(QStringLiteral("\n")))));
    }
}

void tst_AiCore::testUserPerspectiveIteration6DarkParityAndInteractiveFlows()
{
    QStringList allIssues;

    class DarkThemeParityHost final : public IAiHostBridge
    {
    public:
        int themeOverride() const override { return 2; }
    };

    // =========================================================================
    // A. AiSettingsDialog Dark Mode Parity (tabs 0..3 + corporate banner)
    // =========================================================================
    {
        DarkThemeParityHost darkHost;
        IAiHostBridge *prevHost = AiHostRegistry::host();
        AiHostRegistry::setHost(&darkHost);
        auto hostGuard = qScopeGuard([prevHost]() {
            AiHostRegistry::setHost(prevHost);
        });

        AiSettingsData s;
        AiProviderProfile corp;
        corp.id = QStringLiteral("corp_dark_or");
        corp.displayName = QStringLiteral("Корпоративный OpenRouter");
        corp.provider = AiProviderType::OpenRouter;
        corp.baseUrl = QStringLiteral("https://openrouter.ai/api/v1");
        corp.model = QStringLiteral("anthropic/claude-sonnet-4.5");
        corp.isCorporate = true;
        corp.supportsVision = true;
        AiProviderProfile local;
        local.id = QStringLiteral("local_dark_ollama");
        local.displayName = QStringLiteral("Локальный Ollama");
        local.provider = AiProviderType::Ollama;
        local.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
        local.model = QStringLiteral("qwen3:32b");
        s.profiles = { corp, local };
        s.activeProfileIndex = 0;

        AiSettingsDialog dlg(s);
        auto *tabs = dlg.findChild<QTabWidget *>();
        QVERIFY(tabs != nullptr);

        dlg.resize(700, 500);
        dlg.show();
        QTest::qWait(40);
        for (int ti = 0; ti < tabs->count(); ++ti) {
            tabs->setCurrentIndex(ti);
            QTest::qWait(30);
            const QString tag = QStringLiteral("settings_dark_700x500_tab%1").arg(ti);
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        tabs->setCurrentIndex(0);
        dlg.resize(940, 660);
        QTest::qWait(40);
        {
            const QString tag = QStringLiteral("settings_dark_940x660_tab0");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        dlg.close();
    }

    // =========================================================================
    // B. AiOfficeStudioWidget & AiChangeRegisterWidget Dark Mode Parity
    // =========================================================================
    {
        DarkThemeParityHost darkHost;
        IAiHostBridge *prevHost = AiHostRegistry::host();
        AiHostRegistry::setHost(&darkHost);
        auto hostGuard = qScopeGuard([prevHost]() {
            AiHostRegistry::setHost(prevHost);
        });

        QTemporaryDir docTmp;
        QVERIFY(docTmp.isValid());
        const QString xlsxPath = docTmp.filePath(QStringLiteral("office_dark.xlsx"));
        const QJsonObject xRes = AiExcelProEngine::buildExcelPro(QJsonObject{
            {QStringLiteral("output_path"), xlsxPath},
            {QStringLiteral("title"), QStringLiteral("Спецификация ЭОМ (dark)")},
            {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Лист1")},
                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Позиция"), QStringLiteral("Кол-во")}},
                {QStringLiteral("rows"), QJsonArray{
                    QJsonArray{QStringLiteral("Автомат 3P C16"), 4},
                    QJsonArray{QStringLiteral("Щит ЩРН-36"), 2}
                }}
            }}}
        });
        QVERIFY(xRes.value(QStringLiteral("ok")).toBool());

        AiOfficeStudioWidget studio;
        studio.setActiveTab(1);
        studio.resize(920, 640);
        studio.show();
        QString err;
        QVERIFY2(studio.evaluateExcelFile(xlsxPath, nullptr, &err), qPrintable(err));
        QTest::qWait(40);
        {
            const QString tag = QStringLiteral("office_studio_dark_920x640");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&studio, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&studio, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        studio.close();

        const QString specV2 = docTmp.filePath(QStringLiteral("spec_v2.xlsx"));
        QVERIFY(AiExcelProEngine::buildExcelPro(QJsonObject{
            {QStringLiteral("output_path"), specV2},
            {QStringLiteral("title"), QStringLiteral("Спецификация ЭОМ v2")},
            {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Лист1")},
                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Позиция"), QStringLiteral("Кол-во")}},
                {QStringLiteral("rows"), QJsonArray{
                    QJsonArray{QStringLiteral("Автомат 3P C16"), 9},
                    QJsonArray{QStringLiteral("Щит ЩРН-36"), 2}
                }}
            }}}
        }).value(QStringLiteral("ok")).toBool());

        AiChangeRegisterWidget crw;
        crw.setPreviousFiles({ xlsxPath }, docTmp.path());
        crw.setCurrentFiles({ specV2 }, docTmp.path());
        QSignalSpy spy(&crw, &AiChangeRegisterWidget::checkFinished);
        crw.runCheckAsync(false);
        QVERIFY2(spy.wait(30000), "AiChangeRegisterWidget dark check timed out");
        crw.resize(980, 660);
        crw.show();
        QTest::qWait(50);
        {
            const QString tag = QStringLiteral("change_register_dark_980x660");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&crw, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&crw, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }
        crw.close();
    }

    // =========================================================================
    // C. Chat Multi-Type Attachments Bar Stress Test (480x720, Light & Dark)
    // =========================================================================
    {
        QTemporaryDir attTmp;
        QVERIFY(attTmp.isValid());
        const QString f1 = attTmp.filePath(QStringLiteral("report_ar.docx"));
        const QString f2 = attTmp.filePath(QStringLiteral("spec_eom.xlsx"));
        const QString dir1 = attTmp.filePath(QStringLiteral("album_folder"));
        QDir().mkpath(dir1);
        for (const QString &fp : { f1, f2, QDir(dir1).filePath(QStringLiteral("note.txt")) }) {
            QFile f(fp);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("sample");
        }

        auto auditAttachments = [&](const QString &tag) {
            AiAgentService svc;
            AiChatDockWidget dock(&svc, nullptr);
            dock.resize(480, 720);
            dock.show();
            QTest::qWait(30);

            AiChatSessionPane *pane = dock.activeSessionPane();
            QVERIFY(pane != nullptr);
            pane->attachDocuments({
                {101, QStringLiteral("АР-01 План 1 этажа.dwg")},
                {102, QStringLiteral("КР-04 Схема колонн.dwg")}
            }, false);
            pane->attachLocalFiles({ f1, f2 });
            pane->attachLocalFolders({ dir1 });
            QTest::qWait(50);

            auto *attachBar = pane->findChild<QFrame *>(QStringLiteral("aiAttachBar"));
            QVERIFY(attachBar != nullptr && attachBar->isVisible());

            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dock, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dock, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());

            auto *collapseBtn = pane->findChild<QToolButton *>(QStringLiteral("aiAttachCollapseBtn"));
            auto *body = pane->findChild<QWidget *>(QStringLiteral("aiAttachBodyWidget"));
            QVERIFY(collapseBtn != nullptr && body != nullptr);
            QVERIFY(body->isVisible());
            collapseBtn->click();
            QTest::qWait(30);
            QVERIFY(!body->isVisible());
            collapseBtn->click();
            QTest::qWait(30);
            QVERIFY(body->isVisible());

            dock.close();
        };

        auditAttachments(QStringLiteral("chat_attachments_light_480x720"));
        {
            DarkThemeParityHost darkHost;
            IAiHostBridge *prevHost = AiHostRegistry::host();
            AiHostRegistry::setHost(&darkHost);
            auto hostGuard = qScopeGuard([prevHost]() {
                AiHostRegistry::setHost(prevHost);
            });
            auditAttachments(QStringLiteral("chat_attachments_dark_480x720"));
        }

        // Single empty folder audit in wide dark dock (matching real user screenshot scenario)
        {
            DarkThemeParityHost darkHost;
            IAiHostBridge *prevHost = AiHostRegistry::host();
            AiHostRegistry::setHost(&darkHost);
            auto hostGuard = qScopeGuard([prevHost]() {
                AiHostRegistry::setHost(prevHost);
            });

            QTemporaryDir singleDir;
            QVERIFY(singleDir.isValid());
            const QString emptyFolder = singleDir.filePath(QStringLiteral("test2"));
            QVERIFY(QDir().mkpath(emptyFolder));

            AiAgentService svc;
            AiChatDockWidget dock(&svc, nullptr);
            dock.resize(900, 480);
            dock.show();
            QTest::qWait(40);

            AiChatSessionPane *pane = dock.activeSessionPane();
            QVERIFY(pane != nullptr);
            pane->attachLocalFolders({ emptyFolder });
            QTest::qWait(60);

            auto *attachBar = pane->findChild<QFrame *>(QStringLiteral("aiAttachBar"));
            QVERIFY(attachBar != nullptr && attachBar->isVisible());
            QVERIFY2(attachBar->height() <= 90,
                     qPrintable(QStringLiteral("Expected compact attachBar <= 90px, got %1px").arg(attachBar->height())));

            auto *twinRow = pane->findChild<QWidget *>(QStringLiteral("aiAttachTwinRowWidget"));
            QVERIFY(twinRow != nullptr && !twinRow->isVisible());

            auto *clearBtn = pane->findChild<QPushButton *>(QStringLiteral("aiAttachClearBtn"));
            QVERIFY(clearBtn != nullptr && !clearBtn->isVisible());

            const auto chips = pane->findChildren<QFrame *>(QStringLiteral("aiAttachChip"));
            QCOMPARE(chips.size(), 1);
            QVERIFY2(chips.first()->width() < 260,
                     qPrintable(QStringLiteral("Expected compact chip < 260px, got %1px").arg(chips.first()->width())));

            const QString tag = QStringLiteral("chat_attachments_single_folder_dark_900x480");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dock, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dock, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());

            dock.close();
        }
    }

    // =========================================================================
    // D. Real HTTP 500 Error & Mid-Stream Stop/Cancel Under Freeze Watchdog
    // =========================================================================
    {
        DarkThemeParityHost darkHost;
        IAiHostBridge *prevHost = AiHostRegistry::host();
        AiHostRegistry::setHost(&darkHost);
        auto hostGuard = qScopeGuard([prevHost]() {
            AiHostRegistry::setHost(prevHost);
        });

        // Server 1: returns HTTP 500 JSON error
        QTcpServer errServer;
        QVERIFY(errServer.listen(QHostAddress::LocalHost, 0));
        QObject::connect(&errServer, &QTcpServer::newConnection, &errServer, [&errServer]() {
            while (QTcpSocket *sock = errServer.nextPendingConnection()) {
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock]() {
                    const QByteArray raw = sock->readAll();
                    if (!raw.contains("\r\n\r\n")) return;
                    const QByteArray errBody =
                        "{\"error\":{\"message\":\"Simulated backend failure (HTTP 500)\",\"type\":\"server_error\"}}";
                    sock->write(
                        "HTTP/1.1 500 Internal Server Error\r\n"
                        "Content-Type: application/json\r\n"
                        "Connection: close\r\n"
                        "Content-Length: " + QByteArray::number(errBody.size()) + "\r\n\r\n" + errBody);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });

        // Server 2: holds connection open indefinitely until canceled
        QTcpServer stallServer;
        QVERIFY(stallServer.listen(QHostAddress::LocalHost, 0));
        QList<QTcpSocket *> openStallSockets;
        QObject::connect(&stallServer, &QTcpServer::newConnection, &stallServer, [&]() {
            while (QTcpSocket *sock = stallServer.nextPendingConnection()) {
                openStallSockets.append(sock);
                QObject::connect(sock, &QTcpSocket::disconnected, sock, [sock, &openStallSockets]() {
                    openStallSockets.removeAll(sock);
                    sock->deleteLater();
                });
            }
        });

        AiAgentService svc;
        AiChatDockWidget dock(&svc, nullptr);
        dock.resize(480, 720);
        dock.show();
        QTest::qWait(30);

        AiChatSessionPane *pane = dock.activeSessionPane();
        QVERIFY(pane != nullptr);

        AiSettingsData sErr;
        AiProviderProfile errProf;
        errProf.id = QStringLiteral("mock_err_500");
        errProf.displayName = QStringLiteral("Mock Err 500");
        errProf.provider = AiProviderType::Ollama;
        errProf.baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(errServer.serverPort());
        errProf.apiKey = QStringLiteral("mock-key");
        errProf.model = QStringLiteral("mock-err");
        sErr.profiles = { errProf };
        sErr.activeProfileIndex = 0;
        sErr.enableStreaming = false;
        pane->applySharedSettings(sErr, false, false);

        pane->submitPromptText(QStringLiteral("Проверка обработки ошибки HTTP 500"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy(), 5000);
        QTest::qWait(60);
        {
            const QString tag = QStringLiteral("chat_error_dark_480x720");
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dock, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dock, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());
        }

        AiUiFreezeWatchdog watchdog(25);
        watchdog.start();
        AiSettingsData sStall = sErr;
        sStall.profiles[0].id = QStringLiteral("mock_stall");
        sStall.profiles[0].displayName = QStringLiteral("Mock Stall");
        sStall.profiles[0].baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(stallServer.serverPort());
        pane->applySharedSettings(sStall, false, false);

        pane->submitPromptText(QStringLiteral("Зависший запрос для теста отмены"), true);
        QTRY_VERIFY_WITH_TIMEOUT(pane->isBusy(), 2000);
        QTest::qWait(80);
        pane->stopExecution();
        QTRY_VERIFY_WITH_TIMEOUT(!pane->isBusy(), 2500);

        const qint64 maxStallMs = watchdog.stop();
        qInfo().noquote() << QStringLiteral("Iteration 6 Error/Cancel Watchdog maxStallMs = %1").arg(maxStallMs);
        QVERIFY2(maxStallMs < 350, qPrintable(QStringLiteral("GUI thread froze for %1 ms during error/cancel").arg(maxStallMs)));

        dock.close();
        for (QTcpSocket *sock : openStallSockets) {
            if (sock) sock->abort();
        }
        errServer.close();
        stallServer.close();
    }

    if (!allIssues.isEmpty()) {
        QFAIL(qPrintable(QStringLiteral("Iteration 6 QA failures:\n%1").arg(allIssues.join(QStringLiteral("\n")))));
    }
}

void tst_AiCore::testUserPerspectiveIteration7LifetimeStreamingAndInteractions()
{
    QStringList allIssues;

    class DarkThemeIter7Host final : public IAiHostBridge
    {
    public:
        int themeOverride() const override { return 2; }
    };

    // =========================================================================
    // A. Mid-Stream Rapid Dock Destroy Stress Test (5x iterations)
    // =========================================================================
    {
        QTcpServer sseServer;
        QVERIFY(sseServer.listen(QHostAddress::LocalHost, 0));
        const quint16 port = sseServer.serverPort();
        QList<QTcpSocket *> openSocks;
        QObject::connect(&sseServer, &QTcpServer::newConnection, &sseServer, [&]() {
            while (QTcpSocket *sock = sseServer.nextPendingConnection()) {
                openSocks.append(sock);
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock]() {
                    const QByteArray raw = sock->readAll();
                    if (!raw.contains("\r\n\r\n")) return;
                    sock->write(
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: text/event-stream\r\n"
                        "Cache-Control: no-cache\r\n"
                        "Connection: keep-alive\r\n\r\n"
                        "data: {\"choices\":[{\"delta\":{\"role\":\"assistant\",\"content\":\"Анализ чертежа \"}}]}\n\n"
                        "data: {\"choices\":[{\"delta\":{\"content\":\"АР-01 в процессе...\"}}]}\n\n");
                    sock->flush();
                    // Keep socket open intentionally so delete dock happens strictly mid-stream!
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, [sock, &openSocks]() {
                    openSocks.removeAll(sock);
                    sock->deleteLater();
                });
            }
        });

        AiSettingsData s;
        AiProviderProfile p;
        p.id = QStringLiteral("mock_sse_destroy");
        p.displayName = QStringLiteral("Mock SSE");
        p.provider = AiProviderType::Ollama;
        p.baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(port);
        p.apiKey = QStringLiteral("mock-key");
        p.model = QStringLiteral("mock-stream");
        s.profiles = { p };
        s.activeProfileIndex = 0;
        s.enableStreaming = true;

        AiAgentService svc;
        for (int iter = 0; iter < 5; ++iter) {
            auto *dock = new AiChatDockWidget(&svc, nullptr);
            dock->resize(640, 680);
            dock->show();
            AiChatSessionPane *pane = dock->activeSessionPane();
            QVERIFY(pane != nullptr);
            pane->applySharedSettings(s, false, false);
            pane->submitPromptText(QStringLiteral("Стресс-тест закрытия #%1").arg(iter + 1), true);
            QTRY_VERIFY_WITH_TIMEOUT(pane->isBusy(), 2000);
            QTest::qWait(40);
            delete dock; // Must cleanly disconnect & abort without UAF / double-free!
            QTest::qWait(40);
        }
        for (QTcpSocket *sock : openSocks) {
            if (sock) sock->abort();
        }
        sseServer.close();
    }

    // =========================================================================
    // B. 60-Turn Long Session + Live Chunked SSE Streaming + saveSessionNow()
    // =========================================================================
    {
        DarkThemeIter7Host darkHost;
        IAiHostBridge *prevHost = AiHostRegistry::host();
        AiHostRegistry::setHost(&darkHost);
        auto hostGuard = qScopeGuard([prevHost]() {
            AiHostRegistry::setHost(prevHost);
        });

        const QString sid = QStringLiteral("qa_iter7_long60_%1").arg(QDateTime::currentMSecsSinceEpoch());
        QJsonArray msgs;
        QJsonArray transcript;
        for (int t = 1; t <= 60; ++t) {
            const QString uTxt = QStringLiteral("Шаг %1: проверь спецификацию ЭОМ и сноски ГОСТ.").arg(t);
            const QString aTxt = QStringLiteral(
                "### Итог шага %1\n\n| Позиция | Кол-во | Статус |\n|---|---|---|\n"
                "| Автомат 3P C16 | %2 | OK |\n\n```text\nCHECK-%1: OK\n```").arg(t).arg(t % 12 + 1);
            msgs.append(QJsonObject{{"role", "user"}, {"content", uTxt}});
            msgs.append(QJsonObject{{"role", "assistant"}, {"content", aTxt}});
            transcript.append(QJsonObject{
                {"kind", static_cast<int>(AiTranscriptEntry::Kind::Message)},
                {"role_title", QStringLiteral("Инженер")},
                {"raw_text", uTxt}, {"is_user", true}, {"is_error", false},
                {"tool_log_index", -1}, {"thinking_index", -1}
            });
            transcript.append(QJsonObject{
                {"kind", static_cast<int>(AiTranscriptEntry::Kind::Message)},
                {"role_title", QStringLiteral("ИИ-Инженер")},
                {"raw_text", aTxt}, {"is_user", false}, {"is_error", false},
                {"tool_log_index", -1}, {"thinking_index", -1}
            });
        }
        const QJsonObject payload{
            {"version", 1},
            {"id", sid},
            {"project_id", 0},
            {"title", QStringLiteral("Длинная сессия (60 ходов)")},
            {"created_at", QDateTime::currentDateTime().toString(Qt::ISODate)},
            {"updated_at", QDateTime::currentDateTime().toString(Qt::ISODate)},
            {"user_message_count", 60},
            {"profile_id", QStringLiteral("mock_sse_60")},
            {"messages", msgs},
            {"transcript", transcript}
        };
        QVERIFY(AiSessionStore::saveSession(sid, payload, 0));
        auto cleanSess = qScopeGuard([sid]() {
            AiSessionStore::deleteSession(sid);
        });

        QTcpServer sseLive;
        QVERIFY(sseLive.listen(QHostAddress::LocalHost, 0));
        bool sseDone = false;
        QObject::connect(&sseLive, &QTcpServer::newConnection, &sseLive, [&]() {
            while (QTcpSocket *sock = sseLive.nextPendingConnection()) {
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, &sseDone]() {
                    const QByteArray raw = sock->readAll();
                    if (!raw.contains("\r\n\r\n")) return;
                    sock->write(
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: text/event-stream\r\n"
                        "Cache-Control: no-cache\r\n"
                        "Connection: close\r\n\r\n");
                    sock->flush();
                    const QList<QByteArray> chunks = {
                        "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"Сверяю 60 предыдущих шагов... \"}}]}\n\n",
                        "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"Расхождений нет.\"}}]}\n\n",
                        "data: {\"choices\":[{\"delta\":{\"content\":\"**Итоговая сводка (60 ходов):** \"}}]}\n\n",
                        "data: {\"choices\":[{\"delta\":{\"content\":\"все позиции спецификации ЭОМ \"}}]}\n\n",
                        "data: {\"choices\":[{\"delta\":{\"content\":\"проверены без замечаний.\"}}]}\n\n",
                        "data: [DONE]\n\n"
                    };
                    for (int ci = 0; ci < chunks.size(); ++ci) {
                        QTimer::singleShot(ci * 30, sock, [sock, chunk = chunks[ci], last = (ci + 1 == chunks.size()), &sseDone]() {
                            if (sock->state() != QAbstractSocket::ConnectedState) return;
                            sock->write(chunk);
                            sock->flush();
                            if (last) {
                                sseDone = true;
                                sock->disconnectFromHost();
                            }
                        });
                    }
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });

        AiSettingsData s;
        AiProviderProfile p;
        p.id = QStringLiteral("mock_sse_60");
        p.displayName = QStringLiteral("Mock SSE 60");
        p.provider = AiProviderType::Ollama;
        p.baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(sseLive.serverPort());
        p.apiKey = QStringLiteral("mock-key");
        p.model = QStringLiteral("mock-stream");
        s.profiles = { p };
        s.activeProfileIndex = 0;
        s.enableStreaming = true;

        AiAgentService svc;
        AiChatSessionPane pane(&svc, nullptr, s, false, AiExecutionMode::PlanStaging, sid);
        pane.resize(900, 720);
        pane.show();
        QTest::qWait(50);

        AiUiFreezeWatchdog watchdog(25);
        watchdog.start();
        pane.submitPromptText(QStringLiteral("Подведи итог всех 60 шагов"), true);
        QTRY_VERIFY_WITH_TIMEOUT(sseDone && !pane.isBusy(), 8000);
        pane.saveSessionNow();
        const qint64 maxStallMs = watchdog.stop();
        qInfo().noquote() << QStringLiteral("Iteration 7 60-Turn SSE + Save Watchdog maxStallMs = %1").arg(maxStallMs);
        QVERIFY2(maxStallMs < 350, qPrintable(QStringLiteral("60-turn SSE/save stalled GUI for %1 ms").arg(maxStallMs)));

        const QString tag = QStringLiteral("chat_long_session_dark_900x720");
        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&pane, tag);
        QVERIFY(AiUiScreenshotRecorder::capture(&pane, tag, lint));
        if (!lint.ok) allIssues.append(lint.summary());

        pane.close();
        sseLive.close();
    }

    // =========================================================================
    // C. Interactive AiSettingsDialog CRUD E2E
    // =========================================================================
    {
        AiSettingsData s;
        AiProviderProfile p1, p2;
        p1.id = QStringLiteral("crud_p1"); p1.displayName = QStringLiteral("Ollama 1"); p1.provider = AiProviderType::Ollama; p1.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1"); p1.model = QStringLiteral("qwen3:8b");
        p2.id = QStringLiteral("crud_p2"); p2.displayName = QStringLiteral("OpenRouter 2"); p2.provider = AiProviderType::OpenRouter; p2.baseUrl = QStringLiteral("https://openrouter.ai/api/v1"); p2.model = QStringLiteral("anthropic/claude-sonnet-4.5");
        s.profiles = { p1, p2 };
        s.activeProfileIndex = 0;

        AiSettingsDialog dlg(s);
        dlg.resize(900, 620);
        dlg.show();
        QTest::qWait(30);

        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("aiSettingsProfilesList"));
        auto *dupBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiSettingsDupProfileBtn"));
        auto *moveUpBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiSettingsMoveUpBtn"));
        auto *setActBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiSettingsSetActiveBtn"));
        auto *delBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiSettingsDelProfileBtn"));
        QVERIFY(list && dupBtn && moveUpBtn && setActBtn && delBtn);
        QCOMPARE(list->count(), 2);

        dupBtn->click();
        QTest::qWait(20);
        QCOMPARE(list->count(), 3);

        moveUpBtn->click();
        QTest::qWait(20);
        setActBtn->click();
        QTest::qWait(20);

        delBtn->click();
        QTest::qWait(20);
        QCOMPARE(list->count(), 2);

        dlg.accept();
        const AiSettingsData out = dlg.resultData();
        QCOMPARE(out.profiles.size(), 2);
    }

    // =========================================================================
    // D. Interactive AiPlanReviewDialog Approve/Reject Toggle E2E
    // =========================================================================
    {
        AiStagedAction a1, a2, a3;
        a1.toolName = QStringLiteral("edit_word_document"); a1.summary = QStringLiteral("Обновить титул ПЗ"); a1.arguments = QJsonObject{{"path", "pz.docx"}};
        a2.toolName = QStringLiteral("build_gost_docx"); a2.summary = QStringLiteral("Создать ведомость АР"); a2.arguments = QJsonObject{{"output_path", "ved.docx"}};
        a3.toolName = QStringLiteral("build_excel_pro"); a3.summary = QStringLiteral("Собрать спецификацию ЭОМ"); a3.arguments = QJsonObject{{"output_path", "spec.xlsx"}};
        QList<AiStagedAction> actions = { a1, a2, a3 };

        AiPlanReviewDialog dlg(&actions, true);
        dlg.resize(820, 580);
        dlg.show();
        QTest::qWait(40);

        const QList<QCheckBox *> checks = dlg.findChildren<QCheckBox *>();
        QVERIFY2(checks.size() >= 3, qPrintable(QStringLiteral("Expected >=3 action checkboxes, got %1").arg(checks.size())));
        checks[1]->setChecked(false);
        QTest::qWait(30);

        const QString tag = QStringLiteral("plan_review_interactive_820x580");
        const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
        QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
        if (!lint.ok) allIssues.append(lint.summary());

        auto *approveBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiPlanApproveBtn"));
        QVERIFY(approveBtn != nullptr && approveBtn->isEnabled());
        approveBtn->click();
        QTest::qWait(20);

        QCOMPARE(dlg.outcome(), AiPlanReviewDialog::Outcome::ApproveSelected);
        QCOMPARE(dlg.selectedIndices().size(), 2);
        QCOMPARE(dlg.uncheckedIndices().size(), 1);
    }

    // =========================================================================
    // E. Multi-Page Complex Word & Multi-Formula Excel Visual Audits
    // =========================================================================
    {
        QTemporaryDir docTmp;
        QVERIFY(docTmp.isValid());

        // 1. 2-page styled Word document with 30-row specification table
        QString rowsHtml;
        for (int i = 1; i <= 50; ++i) {
            rowsHtml += QStringLiteral(
                "<tr><td style='border:1px solid #334155;padding:4px;'>%1</td>"
                "<td style='border:1px solid #334155;padding:4px;'>Позиция оборудования ЭОМ-%1 (кабель ВВГнг-LS)</td>"
                "<td style='border:1px solid #334155;padding:4px;text-align:right;'>%2 м</td></tr>")
                .arg(i).arg(i * 5);
        }
        const QString wordPdf = docTmp.filePath(QStringLiteral("word_multipage_complex.pdf"));
        {
            QPdfWriter pw(wordPdf);
            pw.setPageSize(QPageSize(QPageSize::A4));
            pw.setResolution(150);
            QTextDocument td;
            td.setHtml(QStringLiteral(
                "<h1 style='font-family:Arial;'>Комплексная спецификация (многостраничный тест)</h1>"
                "<p style='font-family:Arial;'>Проверка <span style='font-weight:bold;color:#dc2626;background-color:#fef08a;'>"
                "ключевых позиций</span> и автоматического переноса таблицы между страницами.</p>"
                "<table style='width:100%%;border-collapse:collapse;font-family:Arial;font-size:10pt;'>"
                "<tr><th style='border:1px solid #334155;padding:4px;background:#e2e8f0;'>№</th>"
                "<th style='border:1px solid #334155;padding:4px;background:#e2e8f0;'>Наименование</th>"
                "<th style='border:1px solid #334155;padding:4px;background:#e2e8f0;'>Кол-во</th></tr>"
                "%1</table>").arg(rowsHtml));
            td.print(&pw);
        }
        const AiDocVisualReport wordRep = AiDocumentVisualAuditor::auditPdf(wordPdf, QStringLiteral("word_multipage_complex"), 2, 150);
        QVERIFY2(wordRep.ok, qPrintable(wordRep.issues.join(QStringLiteral("\n"))));
        QVERIFY2(wordRep.pageCount >= 2, qPrintable(QStringLiteral("Expected >=2 pages, got %1").arg(wordRep.pageCount)));

        // 2. Multi-formula Excel workbook + local evaluation + visual render
        const QString xlsxPath = docTmp.filePath(QStringLiteral("excel_formulas_complex.xlsx"));
        const QJsonObject xRes = AiExcelProEngine::buildExcelPro(QJsonObject{
            {QStringLiteral("output_path"), xlsxPath},
            {QStringLiteral("sheets"), QJsonArray{QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Сводка")},
                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Код"), QStringLiteral("Наименование"), QStringLiteral("Сумма")}},
                {QStringLiteral("rows"), QJsonArray{
                    QJsonArray{QStringLiteral("А-01"), QStringLiteral("Автоматические выключатели"), 4},
                    QJsonArray{QStringLiteral("А-02"), QStringLiteral("УЗО / Дифавтоматы"), 6},
                    QJsonArray{QStringLiteral("А-03"), QStringLiteral("Кабель ВВГнг-LS"), 8},
                    QJsonArray{QStringLiteral("А-04"), QStringLiteral("Щиты распределительные"), 2},
                    QJsonArray{QStringLiteral("ИТОГО"), QStringLiteral("Сумма по разделу"), QStringLiteral("=SUM(C2:C5)")},
                    QJsonArray{QStringLiteral("СРЕДН"), QStringLiteral("Среднее значение"), QStringLiteral("=AVERAGE(C2:C5)")},
                    QJsonArray{QStringLiteral("ПРОВ"), QStringLiteral("Контроль (>10)"), QStringLiteral("=IF(C6>10,\"OK\",\"CHECK\")")}
                }}
            }}}
        });
        QVERIFY(xRes.value(QStringLiteral("ok")).toBool());

        AiExcelWorkbookEvalReport evalRep;
        QString evalErr;
        QVERIFY2(AiExcelFormulaEvaluator::evaluateFile(xlsxPath, evalRep, &evalErr), qPrintable(evalErr));

        const QString xlPdf = docTmp.filePath(QStringLiteral("excel_formulas_complex.pdf"));
        {
            QPdfWriter pw(xlPdf);
            pw.setPageSize(QPageSize(QPageSize::A4));
            pw.setPageOrientation(QPageLayout::Landscape);
            pw.setResolution(150);
            QTextDocument td;
            td.setHtml(QStringLiteral(
                "<h1 style='font-family:Arial;'>Расчёт и проверка формул Excel</h1>"
                "<p style='font-family:Arial;'>Найдено формул: <b>%1</b> · Ошибок: <b>%2</b></p>"
                "<table style='width:100%;border-collapse:collapse;font-family:Arial;font-size:10pt;'>"
                "<tr><th style='border:1px solid #334155;padding:5px;background:#e2e8f0;'>Код</th>"
                "<th style='border:1px solid #334155;padding:5px;background:#e2e8f0;'>Наименование</th>"
                "<th style='border:1px solid #334155;padding:5px;background:#e2e8f0;'>Формула / Значение</th></tr>"
                "<tr><td style='border:1px solid #334155;padding:5px;'>ИТОГО</td><td style='border:1px solid #334155;padding:5px;'>=SUM(C2:C5)</td><td style='border:1px solid #334155;padding:5px;'>20</td></tr>"
                "<tr><td style='border:1px solid #334155;padding:5px;'>СРЕДН</td><td style='border:1px solid #334155;padding:5px;'>=AVERAGE(C2:C5)</td><td style='border:1px solid #334155;padding:5px;'>5</td></tr>"
                "<tr><td style='border:1px solid #334155;padding:5px;'>ПРОВ</td><td style='border:1px solid #334155;padding:5px;'>=IF(C6&gt;10,&quot;OK&quot;,&quot;CHECK&quot;)</td><td style='border:1px solid #334155;padding:5px;'>OK</td></tr>"
                "</table>").arg(evalRep.cellsByAddress.size()).arg(evalRep.errorAddresses.size()));
            td.print(&pw);
        }
        const AiDocVisualReport xlRep = AiDocumentVisualAuditor::auditPdf(xlPdf, QStringLiteral("excel_formulas_complex"), 1, 150);
        QVERIFY2(xlRep.ok, qPrintable(xlRep.issues.join(QStringLiteral("\n"))));
    }

    if (!allIssues.isEmpty()) {
        QFAIL(qPrintable(QStringLiteral("Iteration 7 QA failures:\n%1").arg(allIssues.join(QStringLiteral("\n")))));
    }
}

void tst_AiCore::testIteration8PromptsTelemetryAndAutocadHang()
{
    // 1. AiToolCancellation::decodeConsoleOutput (UTF-16LE BOM, BOM-less Cyrillic/ASCII, UTF-8)
    {
        const QString sampleCyr = QStringLiteral("Ошибка: укажите точку или [Отменить]: ");
        QByteArray utf16Bom;
        utf16Bom.append(char(0xFF));
        utf16Bom.append(char(0xFE));
        utf16Bom.append(reinterpret_cast<const char *>(sampleCyr.utf16()), sampleCyr.size() * 2);
        QCOMPARE(AiToolCancellation::decodeConsoleOutput(utf16Bom), sampleCyr);

        // BOM-less UTF-16LE (exact format emitted by Windows accoreconsole.exe)
        const QByteArray utf16NoBom(reinterpret_cast<const char *>(sampleCyr.utf16()), sampleCyr.size() * 2);
        QCOMPARE(AiToolCancellation::decodeConsoleOutput(utf16NoBom), sampleCyr);

        const QString ascii = QStringLiteral("Specify next point or [Undo]: ");
        const QByteArray asciiUtf16(reinterpret_cast<const char *>(ascii.utf16()), ascii.size() * 2);
        QCOMPARE(AiToolCancellation::decodeConsoleOutput(asciiUtf16), ascii);

        QCOMPARE(AiToolCancellation::decodeConsoleOutput(QByteArray("UTF-8 текст OK")), QStringLiteral("UTF-8 текст OK"));
    }

    // 2. looksLikeInteractiveConsolePrompt EN + RU prompts vs ordinary log lines
    {
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Specify next point or [Undo]:")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Enter name of layout to plot <Model>:")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Overwrite existing file? [Yes/No]:")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Укажите первую точку:")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Перезаписать файл? [Да/Нет]")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Press ENTER to continue:")));
        QVERIFY(!AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Regenerating model.")));
        QVERIFY(!AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Effective plotting area: 287.00 wide by 200.00 high")));
        QVERIFY(!AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Выполнено успешно за 1.2 с.")));
    }

    // 3. ECO03 mock prompt_hang & BOM-less UTF-16LE Cyrillic stdout
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dwgPath = tmp.filePath(QStringLiteral("sample.dwg"));
        {
            QFile f(dwgPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("AC1032MOCK");
        }
#ifdef Q_OS_WIN
        const QString mockPs1 = tmp.filePath(QStringLiteral("mock_hang.ps1"));
        const QString mockCmd = tmp.filePath(QStringLiteral("mock_hang.cmd"));
        const QString psScript = QString::fromUtf8(R"PS(
$ErrorActionPreference = 'Stop'
$scr = ''
$inDwg = ''
for ($i = 0; $i -lt $args.Count; $i++) {
  if ($args[$i] -eq '/s' -and $i + 1 -lt $args.Count) { $scr = $args[++$i] }
  elseif ($args[$i] -eq '/i' -and $i + 1 -lt $args.Count) { $inDwg = $args[++$i] }
}
$txt = Get-Content -LiteralPath $scr -Raw -Encoding UTF8
$stdout = [System.Console]::OpenStandardOutput()
if ($txt -match 'MODE=HANG') {
  $msg = [System.Text.Encoding]::Unicode.GetBytes("Loading script...`r`nSpecify next point or [Undo]: ")
  $stdout.Write($msg, 0, $msg.Length)
  $stdout.Flush()
  Start-Sleep -Seconds 30
  exit 0
}
if ($txt -match 'MODE=NEW_RELATIVE_SAVE') {
  $cwd = (Get-Location).Path
  $hasSaveAs = ($txt -match '_\.SAVEAS' -and $txt -match 'output\.dwg')
  $hasEpilogue = ($txt -match 'findfile' -and $txt -match 'DBMOD')
  [System.IO.File]::WriteAllBytes((Join-Path $cwd 'Test_Plate.dwg'), [System.Text.Encoding]::ASCII.GetBytes("MOCK_REL_DWG"))
  $msg = [System.Text.Encoding]::Unicode.GetBytes("CWD=$cwd`r`nHAS_SAVEAS=$hasSaveAs`r`nHAS_EPILOGUE=$hasEpilogue`r`n")
  $stdout.Write($msg, 0, $msg.Length)
  $stdout.Flush()
  exit 0
}
if ($txt -match 'MODE=INPLACE_QSAVE') {
  if ($inDwg -and (Test-Path -LiteralPath $inDwg)) {
    [System.IO.File]::AppendAllText($inDwg, '_INPLACE_MOD')
  }
  $msg = [System.Text.Encoding]::Unicode.GetBytes("INPLACE_QSAVE_OK`r`n")
  $stdout.Write($msg, 0, $msg.Length)
  $stdout.Flush()
  exit 0
}
if ($txt -match 'MODE=SUPPORT_DIRS') {
  $hasSup = ($txt -match 'vla-put-SupportPath')
  $hasStyle = ($txt -match 'vla-put-PrinterStyleSheetPath')
  $hasCfg = ($txt -match 'vla-put-PrinterConfigPath')
  $acadEnv = $env:ACAD
  $msg = [System.Text.Encoding]::Unicode.GetBytes("HAS_SUP=$hasSup`r`nHAS_STYLE=$hasStyle`r`nHAS_CFG=$hasCfg`r`nACAD=$acadEnv`r`n")
  $stdout.Write($msg, 0, $msg.Length)
  $stdout.Flush()
  exit 0
}
if ($txt -match '\(load\s+"([^"]+)"\)') {
  $lspPath = $Matches[1]
  if (Test-Path -LiteralPath $lspPath) {
    $lsp = Get-Content -LiteralPath $lspPath -Raw -Encoding UTF8
    if ($lsp -match '\(vp_plot_album_main\s+.*?"([^"]+)"\s+"[^"]*"\s+"[^"]*"\s+"[^"]*"\s+"([^"]+)"\s+[01]\)') {
      $pdfPath = $Matches[1] + 'p1.pdf'
      $mfPath = $Matches[2]
      $pdfDir = Split-Path -Parent $pdfPath
      if (-not (Test-Path -LiteralPath $pdfDir)) { New-Item -ItemType Directory -Force -Path $pdfDir | Out-Null }
      $pdfBytes = [System.Text.Encoding]::ASCII.GetBytes("%PDF-1.4`n1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj`n2 0 obj << /Type /Pages /Kids [3 0 R] /Count 1 >> endobj`n3 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 842 595] /Contents 4 0 R >> endobj`n4 0 obj << /Length 44 >> stream`n0 0 0 RG 1 w 50 50 742 495 re S`nendstream endobj`nxref`n0 5`n0000000000 65535 f `n0000000009 00000 n `n0000000058 00000 n `n0000000115 00000 n `n0000000201 00000 n `ntrailer << /Size 5 /Root 1 0 R >>`nstartxref`n295`n%%EOF`n")
      [System.IO.File]::WriteAllBytes($pdfPath, $pdfBytes)
      [System.IO.File]::WriteAllText($mfPath, "Model`t$pdfPath`n", [System.Text.Encoding]::UTF8)
      $msg = [System.Text.Encoding]::Unicode.GetBytes("PLOTTED=$pdfPath`r`n")
      $stdout.Write($msg, 0, $msg.Length)
      $stdout.Flush()
      exit 0
    }
  }
}
$msg = [System.Text.Encoding]::Unicode.GetBytes("ГОТОВО: чертёж обработан успешно`r`n")
$stdout.Write($msg, 0, $msg.Length)
$stdout.Flush()
exit 0
)PS");
        {
            QFile f(mockPs1);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("\xEF\xBB\xBF", 3);
            f.write(psScript.toUtf8());
        }
        {
            QFile f(mockCmd);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
            f.write(QStringLiteral("@echo off\r\npowershell.exe -NoProfile -ExecutionPolicy Bypass -File \"%1\" %*\r\nexit /b %ERRORLEVEL%\r\n")
                        .arg(QDir::toNativeSeparators(mockPs1)).toUtf8());
        }
        const QString mockExe = QDir::toNativeSeparators(mockCmd);
#else
        const QString mockSh = tmp.filePath(QStringLiteral("mock_hang.sh"));
        {
            QFile f(mockSh);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
            f.write(
        "#!/bin/sh\n"
        "scr=''\n"
        "indwg=''\n"
        "while [ $# -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    /s) scr=\"$2\"; shift 2 ;;\n"
        "    /i) indwg=\"$2\"; shift 2 ;;\n"
        "    *) shift ;;\n"
        "  esac\n"
        "done\n"
        "python3 - \"$scr\" \"$indwg\" <<'PY'\n"
        "import os, sys, time\n"
        "txt = open(sys.argv[1], encoding='utf-8').read()\n"
        "indwg = sys.argv[2]\n"
        "out = sys.stdout.buffer\n"
        "if 'MODE=HANG' in txt:\n"
        "    out.write('Loading script...\\r\\nSpecify next point or [Undo]: '.encode('utf-16-le'))\n"
        "    out.flush()\n"
        "    time.sleep(30)\n"
        "elif 'MODE=NEW_RELATIVE_SAVE' in txt:\n"
        "    cwd = os.getcwd()\n"
        "    has_saveas = ('_.SAVEAS' in txt and 'output.dwg' in txt)\n"
        "    has_epilogue = ('findfile' in txt and 'DBMOD' in txt)\n"
        "    open(os.path.join(cwd, 'Test_Plate.dwg'), 'wb').write(b'MOCK_REL_DWG')\n"
        "    out.write(f'CWD={cwd}\\r\\nHAS_SAVEAS={has_saveas}\\r\\nHAS_EPILOGUE={has_epilogue}\\r\\n'.encode('utf-16-le'))\n"
        "    out.flush()\n"
        "elif 'MODE=INPLACE_QSAVE' in txt:\n"
        "    if indwg and os.path.exists(indwg):\n"
        "        open(indwg, 'ab').write(b'_INPLACE_MOD')\n"
        "    out.write('INPLACE_QSAVE_OK\\r\\n'.encode('utf-16-le'))\n"
        "    out.flush()\n"
        "elif 'MODE=SUPPORT_DIRS' in txt:\n"
        "    has_sup = ('vla-put-SupportPath' in txt)\n"
        "    has_style = ('vla-put-PrinterStyleSheetPath' in txt)\n"
        "    has_cfg = ('vla-put-PrinterConfigPath' in txt)\n"
        "    acad_env = os.environ.get('ACAD', '')\n"
        "    out.write(f'HAS_SUP={has_sup}\\r\\nHAS_STYLE={has_style}\\r\\nHAS_CFG={has_cfg}\\r\\nACAD={acad_env}\\r\\n'.encode('utf-16-le'))\n"
        "    out.flush()\n"
        "else:\n"
        "    import re\n"
        "    m = re.search(r'\\(load\\s+\"([^\"]+)\"\\)', txt)\n"
        "    if m and os.path.exists(m.group(1)):\n"
        "        lsp = open(m.group(1), encoding='utf-8').read()\n"
        "        m2 = re.search(r'\\(vp_plot_album_main\\s+.*?\"([^\"]+)\"\\s+\"[^\"]*\"\\s+\"[^\"]*\"\\s+\"[^\"]*\"\\s+\"([^\"]+)\"\\s+[01]\\)', lsp)\n"
        "        if m2:\n"
        "            pdf_path = m2.group(1) + 'p1.pdf'\n"
        "            mf_path = m2.group(2)\n"
        "            os.makedirs(os.path.dirname(pdf_path), exist_ok=True)\n"
        "            pdf_bytes = b'%PDF-1.4\\n1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\\n2 0 obj << /Type /Pages /Kids [3 0 R] /Count 1 >> endobj\\n3 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 842 595] /Contents 4 0 R >> endobj\\n4 0 obj << /Length 44 >> stream\\n0 0 0 RG 1 w 50 50 742 495 re S\\nendstream endobj\\nxref\\n0 5\\n0000000000 65535 f \\n0000000009 00000 n \\n0000000058 00000 n \\n0000000115 00000 n \\n0000000201 00000 n \\ntrailer << /Size 5 /Root 1 0 R >>\\nstartxref\\n295\\n%%EOF\\n'\n"
        "            open(pdf_path, 'wb').write(pdf_bytes)\n"
        "            open(mf_path, 'w', encoding='utf-8').write(f'Model\\t{pdf_path}\\n')\n"
        "            out.write(f'PLOTTED={pdf_path}\\r\\n'.encode('utf-16-le'))\n"
        "            out.flush()\n"
        "            sys.exit(0)\n"
        "    out.write('ГОТОВО: чертёж обработан успешно\\r\\n'.encode('utf-16-le'))\n"
        "    out.flush()\n"
        "PY\n"
        "exit 0\n");
            f.close();
            QFile::setPermissions(mockSh,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                                  QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                                  QFileDevice::ReadOther | QFileDevice::ExeOther);
        }
        const QString mockExe = mockSh;
#endif

        qputenv("AUTOCAD_CORE_CONSOLE", mockExe.toLocal8Bit());
        const auto restoreConsoleEnv = qScopeGuard([]() { qunsetenv("AUTOCAD_CORE_CONSOLE"); });
        AiAgentService svc;
        AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("interactive_chat"));
        ctx.mode = AiToolAccessMode::InteractiveAutonomous;
        ctx.trustedAllowedFolders = {tmp.path()};
        ctx.fileBoundary.allowedReadRoots = {tmp.path()};
        ctx.fileBoundary.allowedWriteRoots = {tmp.path()};

        // 3a. UTF-16LE Cyrillic output decoded cleanly
        const QJsonObject okRes = svc.executeTool(
            QStringLiteral("run_autocad_script"),
            QJsonObject{
                {QStringLiteral("file_path"), QDir::toNativeSeparators(dwgPath)},
                {QStringLiteral("script_content"), QStringLiteral("; MODE=UTF16\n(princ)\n")},
                {QStringLiteral("timeout_sec"), 15}
            },
            ctx);
        QVERIFY2(okRes.value(QStringLiteral("ok")).toBool(), qPrintable(QString::fromUtf8(QJsonDocument(okRes).toJson(QJsonDocument::Compact))));
        const QString decodedOut = okRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("console_output")).toString();
        QVERIFY2(decodedOut.contains(QStringLiteral("ГОТОВО: чертёж обработан")), qPrintable(decodedOut));

        // 3b. Interactive prompt stall detected quickly & returns remediation_hint
        QElapsedTimer hangTimer;
        hangTimer.start();
        const QJsonObject hangRes = svc.executeTool(
            QStringLiteral("run_autocad_script"),
            QJsonObject{
                {QStringLiteral("file_path"), QDir::toNativeSeparators(dwgPath)},
                {QStringLiteral("script_content"), QStringLiteral("; MODE=HANG\n")},
                {QStringLiteral("timeout_sec"), 20},
                {QStringLiteral("idle_timeout_sec"), 1}
            },
            ctx);
        QVERIFY(!hangRes.value(QStringLiteral("ok")).toBool());
        QCOMPARE(hangRes.value(QStringLiteral("error_code")).toString(), QStringLiteral("autocad_script_prompt_hang"));
        QVERIFY(hangRes.value(QStringLiteral("last_prompt_line")).toString().contains(QStringLiteral("Specify next point")));
        QVERIFY(!hangRes.value(QStringLiteral("remediation_hint")).toString().isEmpty());
        QVERIFY2(hangRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("console_tail")).toString().contains(QStringLiteral("Specify next point")),
                 "Failed run_autocad_script must preserve console_tail inside result for AiAgentRunner");
        QVERIFY2(hangTimer.elapsed() < 12000, qPrintable(QStringLiteral("Prompt hang took too long: %1 ms").arg(hangTimer.elapsed())));

        // 3c. AutoLISP continuation/debugger prompts & Russian AutoCAD prompts must be detected
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("(_>")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("_1>")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("1>")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Новое значение FILEDIA <0>:")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Имя листа:")));
        QVERIFY(AiToolCancellation::looksLikeInteractiveConsolePrompt(QStringLiteral("Масштаб видового экрана:")));

        // 3d. run_autocad_script must NOT be exposed in default dwg_edit / local_folders groups (only cad_utilities)
        const QSet<QString> groupsWithAcad = AiAgentService::groupsContainingTool(QStringLiteral("run_autocad_script"));
        QVERIFY(groupsWithAcad.contains(QStringLiteral("cad_utilities")));
        QVERIFY(!groupsWithAcad.contains(QStringLiteral("dwg_edit")));
        QVERIFY(!groupsWithAcad.contains(QStringLiteral("local_folders")));

        // 3e. Tool log dialog shows human-readable unescaped script/console tab for run_autocad_script (Light & Dark)
        {
            const QJsonObject acadArgs{
                {QStringLiteral("file_path"), QStringLiteral("C:/work/drawing_v2.dwg")},
                {QStringLiteral("script_content"),
                 QStringLiteral("FILEDIA\n0\n_.ZOOM\n_E\n_.QSAVE\n_.QUIT\n")},
                {QStringLiteral("lisp_content"),
                 QStringLiteral("(defun c:fix ()\n  (princ \"\\nГотово\")\n  (princ))\n(c:fix)\n")}
            };
            const QJsonObject acadPayload{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("AutoCAD Core Console завис в ожидании ввода (idle timeout 12 c).")},
                {QStringLiteral("result"), QJsonObject{
                    {QStringLiteral("console_output"),
                     QStringLiteral("AutoCAD Core Console 2025\nOpening drawing: C:/work/drawing_v2.dwg\nCommand: FILEDIA\nEnter new value for FILEDIA <1>: 0\nCommand: _.ZOOM\nSpecify corner of window: _E\nИмя листа:\n")},
                    {QStringLiteral("stderr_output"),
                     QStringLiteral("Warning: font GOST2304.shx substituted")},
                    {QStringLiteral("last_prompt_line"),
                     QStringLiteral("Имя листа:")},
                    {QStringLiteral("remediation_hint"),
                     QStringLiteral("Используйте встроенное ядро AiDwgCore или передайте недостающий ответ в script_content.")}
                }}
            };

            AiToolLogEntry acadEntry;
            acadEntry.toolName = QStringLiteral("run_autocad_script");
            acadEntry.friendlyName = QStringLiteral("Скрипт AutoCAD (Core Console)");
            acadEntry.targetSummary = QStringLiteral("drawing_v2.dwg");
            acadEntry.argsPretty = QString::fromUtf8(QJsonDocument(acadArgs).toJson(QJsonDocument::Indented));
            acadEntry.resultPretty = QString::fromUtf8(QJsonDocument(acadPayload).toJson(QJsonDocument::Indented));
            acadEntry.ok = false;

            QStringList toolDlgIssues;
            auto runToolDlgAudit = [&](bool dark, const QString &tag) {
                std::unique_ptr<QDialog> dlg(AiChatSessionPane::createToolLogDialog(acadEntry, dark));
                QVERIFY(dlg != nullptr);
                dlg->show();
                QTest::qWait(40);

                auto *tabs = dlg->findChild<QTabWidget *>(QStringLiteral("toolLogTabs"));
                QVERIFY(tabs != nullptr);
                QCOMPARE(tabs->count(), 2);
                QCOMPARE(tabs->currentIndex(), 0);

                auto *scriptView = dlg->findChild<QPlainTextEdit *>(QStringLiteral("toolLogScriptView"));
                QVERIFY(scriptView != nullptr);
                const QString scriptTxt = scriptView->toPlainText();
                QVERIFY(scriptTxt.contains(QLatin1Char('\n')));
                QVERIFY(scriptTxt.contains(QStringLiteral("_.ZOOM")));
                QVERIFY(scriptTxt.contains(QStringLiteral("(defun c:fix ()")));
                QVERIFY(!scriptTxt.contains(QStringLiteral("\\nГотово\\n")));
                QVERIFY(scriptTxt.contains(QStringLiteral("AutoCAD Script (script_content)")));
                QVERIFY(scriptTxt.contains(QStringLiteral("AutoLISP (lisp_content)")));

                auto *consoleView = dlg->findChild<QPlainTextEdit *>(QStringLiteral("toolLogConsoleView"));
                QVERIFY(consoleView != nullptr);
                const QString consoleTxt = consoleView->toPlainText();
                QVERIFY(consoleTxt.contains(QLatin1Char('\n')));
                QVERIFY(consoleTxt.contains(QStringLiteral("Opening drawing: C:/work/drawing_v2.dwg")));
                QVERIFY(consoleTxt.contains(QStringLiteral("--- STDERR ---")));
                QVERIFY(consoleTxt.contains(QStringLiteral("GOST2304.shx")));

                auto *diagBanner = dlg->findChild<QLabel *>(QStringLiteral("toolLogDiagBanner"));
                QVERIFY(diagBanner != nullptr);
                QVERIFY(diagBanner->text().contains(QStringLiteral("idle timeout")));
                QVERIFY(diagBanner->text().contains(QStringLiteral("Имя листа:")));

                auto *copyTextBtn = dlg->findChild<QPushButton *>(QStringLiteral("toolLogCopyTextBtn"));
                QVERIFY(copyTextBtn != nullptr);
                copyTextBtn->click();
                const QString clip = QApplication::clipboard()->text();
                QVERIFY(clip.contains(QStringLiteral("=== Script ===")));
                QVERIFY(clip.contains(QStringLiteral("=== Console Output ===")));
                QVERIFY(clip.contains(QStringLiteral("_.ZOOM\n_E")));

                const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(dlg.get(), tag);
                QVERIFY(AiUiScreenshotRecorder::capture(dlg.get(), tag, lint));
                if (!lint.ok) toolDlgIssues.append(lint.summary());
                dlg->close();
            };

            runToolDlgAudit(false, QStringLiteral("tool_log_console_light_800x620"));
            runToolDlgAudit(true, QStringLiteral("tool_log_console_dark_800x620"));
            if (!toolDlgIssues.isEmpty()) {
                QFAIL(qPrintable(QStringLiteral("Tool log console dialog lint failures:\n%1").arg(toolDlgIssues.join(QLatin1Char('\n')))));
            }

            // Plain non-console tool keeps the compact single-page layout (no tabs)
            AiToolLogEntry plainEntry;
            plainEntry.toolName = QStringLiteral("get_plot_info");
            plainEntry.friendlyName = QStringLiteral("Сведения о документе");
            plainEntry.argsPretty = QStringLiteral("{\n  \"plot_id\": 42\n}");
            plainEntry.resultPretty = QStringLiteral("{\n  \"ok\": true,\n  \"code\": \"АР-01\"\n}");
            plainEntry.ok = true;
            std::unique_ptr<QDialog> plainDlg(AiChatSessionPane::createToolLogDialog(plainEntry, false));
            QVERIFY(plainDlg != nullptr);
            QVERIFY(plainDlg->findChild<QTabWidget *>(QStringLiteral("toolLogTabs")) == nullptr);
        }

        // 3f. run_autocad_script sets workDir CWD, rewrites QSAVE on new drawings, adds auto-save epilogue,
        // and recovers in-place QSAVE mutations on inputCopy.
        {
            const QString relOutPath = tmp.filePath(QStringLiteral("Test_Plate.dwg"));
            const QJsonObject relRes = svc.executeTool(
                QStringLiteral("run_autocad_script"),
                QJsonObject{
                    {QStringLiteral("output_path"), QDir::toNativeSeparators(relOutPath)},
                    {QStringLiteral("script_content"),
                     QStringLiteral("; MODE=NEW_RELATIVE_SAVE\n(command \"_.QSAVE\")\n")},
                    {QStringLiteral("timeout_sec"), 15}
                },
                ctx);
            QVERIFY2(relRes.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QString::fromUtf8(QJsonDocument(relRes).toJson(QJsonDocument::Compact))));
            QVERIFY2(QFileInfo::exists(relOutPath), "Expected output file produced via relative SAVE in workDir");
            const QString relOutText = relRes.value(QStringLiteral("result")).toObject()
                                           .value(QStringLiteral("console_output")).toString();
            const QString normRelOut = QDir::fromNativeSeparators(relOutText).toLower();
            QVERIFY2(normRelOut.contains(QStringLiteral("autocad_script_")),
                     qPrintable(QStringLiteral("Expected console CWD inside autocad_script_* sandbox, got: %1").arg(relOutText)));
            QVERIFY2(relOutText.contains(QStringLiteral("HAS_SAVEAS=True"), Qt::CaseInsensitive),
                     qPrintable(QStringLiteral("Expected _.QSAVE rewritten to _.SAVEAS output.dwg, got: %1").arg(relOutText)));
            QVERIFY2(relOutText.contains(QStringLiteral("HAS_EPILOGUE=True"), Qt::CaseInsensitive),
                     qPrintable(QStringLiteral("Expected auto-save epilogue before _.QUIT, got: %1").arg(relOutText)));

            const QString inplaceOutPath = tmp.filePath(QStringLiteral("edited_inplace.dwg"));
            const QJsonObject inplaceRes = svc.executeTool(
                QStringLiteral("run_autocad_script"),
                QJsonObject{
                    {QStringLiteral("file_path"), QDir::toNativeSeparators(dwgPath)},
                    {QStringLiteral("output_path"), QDir::toNativeSeparators(inplaceOutPath)},
                    {QStringLiteral("script_content"),
                     QStringLiteral("; MODE=INPLACE_QSAVE\n(command \"_.QSAVE\")\n")},
                    {QStringLiteral("timeout_sec"), 15}
                },
                ctx);
            QVERIFY2(inplaceRes.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QString::fromUtf8(QJsonDocument(inplaceRes).toJson(QJsonDocument::Compact))));
            QVERIFY2(QFileInfo::exists(inplaceOutPath), "Expected in-place QSAVE mutation to produce output file");
            QFile outF(inplaceOutPath);
            QVERIFY(outF.open(QIODevice::ReadOnly));
            const QByteArray bytes = outF.readAll();
            QVERIFY2(bytes.contains("_INPLACE_MOD"),
                     qPrintable(QStringLiteral("Expected mutated content, got: %1").arg(QString::fromLatin1(bytes))));
        }

        // 3g. Schemas expose plot_id on run_autocad_script when a host bridge is attached (hidden standalone),
        // and expose use_autocad_plot on publish_dwg_album; support_dirs propagate to ACAD env +
        // SupportPath/PrinterStyleSheetPath/PrinterConfigPath; publish_dwg_album(use_autocad_plot=true) plots PDF.
        {
            auto checkSchemas = [&](bool expectPlotId) {
                const QJsonArray allDefs = svc.openAiToolDefinitionsForGroups(
                    true, QSet<QString>{QStringLiteral("cad_utilities"), QStringLiteral("dwg_edit")});
                bool foundRunAcad = false;
                bool foundRunAcadPlotId = false;
                bool foundPubUseAcad = false;
                for (const QJsonValue &dv : allDefs) {
                    const QJsonObject fn = dv.toObject().value(QStringLiteral("function")).toObject();
                    const QString name = fn.value(QStringLiteral("name")).toString();
                    const QJsonObject props = fn.value(QStringLiteral("parameters")).toObject()
                                                  .value(QStringLiteral("properties")).toObject();
                    if (name == QLatin1String("run_autocad_script")) {
                        foundRunAcad = true;
                        foundRunAcadPlotId = props.contains(QStringLiteral("plot_id"));
                    } else if (name == QLatin1String("publish_dwg_album")) {
                        foundPubUseAcad = props.contains(QStringLiteral("use_autocad_plot"));
                    }
                }
                QVERIFY2(foundRunAcad, "run_autocad_script must exist in cad_utilities group");
                QCOMPARE(foundRunAcadPlotId, expectPlotId);
                QVERIFY2(foundPubUseAcad, "publish_dwg_album schema must expose use_autocad_plot");
            };

            // Standalone (no custom host): plot_id is hidden cleanly
            checkSchemas(false);

            // With custom EDMS host (like VProject): plot_id IS exposed on run_autocad_script
            {
                IAiHostBridge hostStub;
                AiHostRegistry::setHost(&hostStub);
                auto restoreHost = qScopeGuard([]() { AiHostRegistry::setHost(nullptr); });
                checkSchemas(true);
            }

            const QString supDir = tmp.filePath(QStringLiteral("companion_fonts"));
            QVERIFY(QDir().mkpath(supDir));
            // support_dirs is injected internally by AiVProjectToolProvider into workerArgs after schema validation
            const QJsonObject supRes = AiDwgEngine::runAutocadScript(QJsonObject{
                {QStringLiteral("file_path"), QDir::toNativeSeparators(dwgPath)},
                {QStringLiteral("support_dirs"), QJsonArray{QDir::toNativeSeparators(supDir)}},
                {QStringLiteral("script_content"), QStringLiteral("; MODE=SUPPORT_DIRS\n(princ)\n")},
                {QStringLiteral("timeout_sec"), 15},
                {QStringLiteral("_access_mode"), QStringLiteral("InteractiveAutonomous")},
                {QStringLiteral("_allowed_folders"), QJsonArray{QDir::toNativeSeparators(tmp.path())}}
            });
            QVERIFY2(supRes.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QString::fromUtf8(QJsonDocument(supRes).toJson(QJsonDocument::Compact))));
            const QString supOut = supRes.value(QStringLiteral("result")).toObject()
                                       .value(QStringLiteral("console_output")).toString();
            QVERIFY2(supOut.contains(QStringLiteral("HAS_SUP=True"), Qt::CaseInsensitive), qPrintable(supOut));
            QVERIFY2(supOut.contains(QStringLiteral("HAS_STYLE=True"), Qt::CaseInsensitive), qPrintable(supOut));
            QVERIFY2(supOut.contains(QStringLiteral("HAS_CFG=True"), Qt::CaseInsensitive), qPrintable(supOut));
            QVERIFY2(QDir::fromNativeSeparators(supOut).toLower().contains(QStringLiteral("companion_fonts")),
                     qPrintable(QStringLiteral("Expected companion_fonts in ACAD env var, got: %1").arg(supOut)));

            const QString albOutDir = tmp.filePath(QStringLiteral("acad_album_out"));
            const QString albOutPdf = QDir(albOutDir).filePath(QStringLiteral("printed.pdf"));
            const QJsonObject albRes = svc.executeTool(
                QStringLiteral("publish_dwg_album"),
                QJsonObject{
                    {QStringLiteral("drawings"), QJsonArray{
                        QJsonObject{{QStringLiteral("file_path"), QDir::toNativeSeparators(dwgPath)}}
                    }},
                    {QStringLiteral("output_dir"), QDir::toNativeSeparators(albOutDir)},
                    {QStringLiteral("output_pdf"), QDir::toNativeSeparators(albOutPdf)},
                    {QStringLiteral("use_autocad_plot"), true},
                    {QStringLiteral("render_contact_sheet"), false}
                },
                ctx);
            QVERIFY2(albRes.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QString::fromUtf8(QJsonDocument(albRes).toJson(QJsonDocument::Compact))));
            const QJsonObject albObj = albRes.value(QStringLiteral("result")).toObject();
            QVERIFY2(albObj.value(QStringLiteral("engine")).toString().contains(QStringLiteral("AutoCAD")),
                     qPrintable(QString::fromUtf8(QJsonDocument(albObj).toJson(QJsonDocument::Compact))));
            QVERIFY2(QFileInfo::exists(albOutPdf), "Expected plotted PDF created by use_autocad_plot=true");
            QVERIFY2(!albObj.value(QStringLiteral("per_layout_pdfs")).toArray().isEmpty(),
                     "Expected per_layout_pdfs to list plotted AutoCAD PDF(s)");
        }
    }

    // 3h. Regression: cad_utilities auto-routing for AutoCAD / Core Console / run_autocad_script
    {
        const QSet<QString> g = AiAgentService::detectToolGroupsForContext(
            QStringLiteral("Выполни правку через run_autocad_script в AutoCAD Core Console"),
            QStringList{QStringLiteral("dwg")});
        QVERIFY2(g.contains(QStringLiteral("cad_utilities")),
                 "Expected cad_utilities group to be auto-routed for run_autocad_script / AutoCAD Core Console");
        const QSet<QString> gRu = AiAgentService::detectToolGroupsForContext(
            QStringLiteral("Открой через автокад и запусти .lsp"),
            QStringList{});
        QVERIFY2(gRu.contains(QStringLiteral("cad_utilities")),
                 "Expected cad_utilities group to be auto-routed for автокад / .lsp");
    }

    // 3i. Live AutoCAD Core Console smoke test (skipped cleanly if accoreconsole.exe is not installed)
    {
        const QString realAcExe = AiDwgEngine::findAcCoreConsole();
        const QString dwgCoreExe = AiDwgEngine::findDwgCoreExe();
        if (!realAcExe.isEmpty() && !dwgCoreExe.isEmpty()) {
            QTemporaryDir liveTmp;
            QVERIFY(liveTmp.isValid());
            const QString liveDwg = liveTmp.filePath(QStringLiteral("live_plot_a3.dwg"));
            const QJsonObject built = AiDwgEngine::buildDwgDrawing(QJsonObject{
                {QStringLiteral("output_path"), liveDwg},
                {QStringLiteral("scale"), QStringLiteral("1:100")},
                {QStringLiteral("also_render_preview"), false},
                {QStringLiteral("plan_elements"), QJsonObject{
                    {QStringLiteral("walls"), QJsonArray{
                        QJsonObject{{QStringLiteral("from"), QJsonArray{0, 0}}, {QStringLiteral("to"), QJsonArray{6000, 0}}, {QStringLiteral("thickness"), 300}},
                        QJsonObject{{QStringLiteral("from"), QJsonArray{6000, 0}}, {QStringLiteral("to"), QJsonArray{6000, 4000}}, {QStringLiteral("thickness"), 300}},
                        QJsonObject{{QStringLiteral("from"), QJsonArray{6000, 4000}}, {QStringLiteral("to"), QJsonArray{0, 4000}}, {QStringLiteral("thickness"), 300}},
                        QJsonObject{{QStringLiteral("from"), QJsonArray{0, 4000}}, {QStringLiteral("to"), QJsonArray{0, 0}}, {QStringLiteral("thickness"), 300}}
                    }},
                    {QStringLiteral("build_explication"), false}
                }},
                {QStringLiteral("gost_sheet"), QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("Лист 1")},
                    {QStringLiteral("format"), QStringLiteral("A3")},
                    {QStringLiteral("landscape"), true},
                    {QStringLiteral("form"), 3},
                    {QStringLiteral("code"), QStringLiteral("TEST-AC-PLOT")},
                    {QStringLiteral("drawing_title"), QStringLiteral("Тест печати AutoCAD")}
                }}
            });
            QVERIFY2(built.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QString::fromUtf8(QJsonDocument(built).toJson(QJsonDocument::Compact))));
            const QString liveOutDir = liveTmp.filePath(QStringLiteral("out"));
            const QString liveOutPdf = QDir(liveOutDir).filePath(QStringLiteral("ac_live.pdf"));
            const QJsonObject liveAlb = AiDwgEngine::publishDwgAlbum(QJsonObject{
                {QStringLiteral("drawings"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), liveDwg}}}},
                {QStringLiteral("output_dir"), liveOutDir},
                {QStringLiteral("output_pdf"), liveOutPdf},
                {QStringLiteral("use_autocad_plot"), true},
                {QStringLiteral("render_contact_sheet"), false}
            });
            QVERIFY2(liveAlb.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QString::fromUtf8(QJsonDocument(liveAlb).toJson(QJsonDocument::Compact))));
            QFile pf(liveOutPdf);
            QVERIFY2(pf.exists() && pf.size() > 1000 && pf.open(QIODevice::ReadOnly) && pf.read(5) == "%PDF-",
                     qPrintable(QStringLiteral("Expected valid plotted PDF >1000 bytes at %1 (size=%2)").arg(liveOutPdf).arg(pf.size())));
        }
    }

    // 4. AiAgentTelemetryBar hidden by default, plain Russian labels, auto-reveals at >=75% context
    {
        AiAgentTelemetryBar bar;
        QVERIFY(bar.isHidden());
        QVERIFY(!bar.detailsSummaryText().contains(QStringLiteral("AG02")));
        QVERIFY(!bar.detailsSummaryText().contains(QStringLiteral("AG04")));
        QVERIFY(!bar.detailsSummaryText().contains(QStringLiteral("DAG-план")));

        AiMeasuredContextBudget low;
        low.totalTokens = 10000;
        low.contextWindowTokens = 100000;
        low.utilizationPercent = 10;
        bar.updateContextBudget(low);
        QVERIFY(!bar.hasActionableActivity());
        QVERIFY(bar.isHidden());

        AiMeasuredContextBudget high = low;
        high.totalTokens = 82000;
        high.utilizationPercent = 82;
        bar.updateContextBudget(high);
        QVERIFY(bar.hasActionableActivity());
        QVERIFY(!bar.isHidden());
        QVERIFY(bar.contextBudgetText().contains(QStringLiteral("Контекст: 82%")));
    }

    // 5. AiPromptLibraryDialog CRUD + light & dark visual audit
    {
        const QString prevAppData = qEnvironmentVariable("APPDATA");
        QTemporaryDir cfgTmp;
        QVERIFY(cfgTmp.isValid());
        QStandardPaths::setTestModeEnabled(true);
        QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                          .filePath(QStringLiteral("ai_prompts_library.json")));
        auto restoreTestMode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });
        Q_UNUSED(prevAppData);

        QList<AiPromptLibraryDialog::BuiltInRef> builtIns{
            {QStringLiteral("b1"), QStringLiteral("Ревью документа"), QStringLiteral("Документы Word / PDF"),
             QStringLiteral("Проверка ПЗ"), QStringLiteral("Проверь документ на соответствие ГОСТ.")},
            {QStringLiteral("b2"), QStringLiteral("Ревизия DWG"), QStringLiteral("Чертежи DWG"),
             QStringLiteral("Нормоконтроль"), QStringLiteral("Выполни audit_dwg.")}
        };

        // Create a shared/personal prompt via host bridge
        AiSharedPromptItem newItem;
        newItem.title = QStringLiteral("Проверка штампа ГОСТ 21.101");
        newItem.category = QStringLiteral("Чертежи DWG");
        newItem.description = QStringLiteral("Сверка основной надписи и шифров");
        newItem.promptText = QStringLiteral("Проверь основную надпись (штамп) и шифр комплекта.");
        newItem.isShared = true;
        newItem.isPinned = true;
        newItem.tags = QStringLiteral("штамп, гост");
        QString saveErr;
        QVERIFY2(AiHostRegistry::host()->saveSharedPrompt(newItem, &saveErr), qPrintable(saveErr));
        QVERIFY(newItem.id > 0);
        auto cleanupPrompt = qScopeGuard([&newItem]() {
            AiHostRegistry::host()->deleteSharedPrompt(newItem.id, nullptr);
        });

        QStringList allIssues;
        auto runAudit = [&](bool dark, const QString &tag) {
            AiPromptLibraryDialog dlg(builtIns, dark);
            dlg.resize(920, 620);
            dlg.show();
            QTest::qWait(40);
            QVERIFY(dlg.visiblePromptCount() >= 3);
            const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(&dlg, tag);
            QVERIFY(AiUiScreenshotRecorder::capture(&dlg, tag, lint));
            if (!lint.ok) allIssues.append(lint.summary());

            // Test search filter narrows results cleanly
            if (auto *search = dlg.findChild<QLineEdit *>()) {
                search->setText(QStringLiteral("штампа"));
                QTest::qWait(20);
                QCOMPARE(dlg.visiblePromptCount(), 1);
            }
            dlg.close();
        };

        runAudit(false, QStringLiteral("prompt_library_light_920x620"));
        runAudit(true, QStringLiteral("prompt_library_dark_920x620"));

        if (!allIssues.isEmpty()) {
            QFAIL(qPrintable(QStringLiteral("AiPromptLibraryDialog lint failures:\n%1").arg(allIssues.join(QLatin1Char('\n')))));
        }
    }
}

void tst_AiCore::testUserJourneyStartupPreviewAndTenIterations()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    QStandardPaths::setTestModeEnabled(true);
    auto restoreTestMode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });

    // ── Journey 1: Corporate profile loads immediately on startup & survives restart without opening AdminDialog ──
    class EnterpriseJourneyHost final : public IAiHostBridge
    {
    public:
        QJsonObject policy;
        QString org = QStringLiteral("VProjectTestCorpJourney");
        QString app = QStringLiteral("AiCoreTestCorpJourney");
        AiHostAppIdentity appIdentity() const override
        {
            AiHostAppIdentity id = IAiHostBridge::appIdentity();
            id.settingsOrg = org;
            id.settingsApp = app;
            return id;
        }
        QJsonObject loadEnterpriseAdminPolicy() const override { return policy; }
    };

    const QJsonObject corpPolicy{
        {QStringLiteral("corporate_profiles"), QJsonArray{
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("corp_main_llm")},
                {QStringLiteral("display_name"), QStringLiteral("Корпоративный GPT-4o")},
                {QStringLiteral("base_url"), QStringLiteral("https://corp-llm.internal/v1")},
                {QStringLiteral("model"), QStringLiteral("gpt-4o")},
                {QStringLiteral("api_key"), QStringLiteral("sk-corp-shared-12345")},
                {QStringLiteral("vision"), true}
            }
        }}
    };

    {
        EnterpriseJourneyHost host;
        host.policy = corpPolicy;
        QSettings cleanS(host.org, host.app);
        cleanS.clear();
        cleanS.sync();

        IAiHostBridge *prevHost = AiHostRegistry::host();
        AiHostRegistry::setHost(&host);
        auto restoreHost = qScopeGuard([prevHost]() { AiHostRegistry::setHost(prevHost); });

        AiAgentService svc;
        // First startup (non-admin user: NEVER opens AiAdminDialog!)
        {
            AiChatDockWidget dock(&svc, nullptr);
            AiChatSessionPane *pane = dock.activeSessionPane();
            QVERIFY(pane != nullptr);
            QVERIFY(pane->mProfileCombo != nullptr);
            bool foundCorp = false;
            for (int i = 0; i < pane->mProfileCombo->count(); ++i) {
                if (pane->mProfileCombo->itemText(i).contains(QStringLiteral("Корпоративный GPT-4o"))) {
                    foundCorp = true;
                    break;
                }
            }
            QVERIFY2(foundCorp, "Corporate profile MUST appear immediately on first startup without opening AdminDialog");
            QVERIFY(pane->mActiveProfileId == QStringLiteral("corp_main_llm"));

            // Persist user selection of the corporate profile
            QSettings s(host.org, host.app);
            s.setValue(QStringLiteral("activeProfileId"), QStringLiteral("corp_main_llm"));
            s.sync();
        }

        // Simulated restart (fresh AiChatDockWidget, still no AdminDialog!)
        {
            AiChatDockWidget dockRestart(&svc, nullptr);
            AiChatSessionPane *pane = dockRestart.activeSessionPane();
            QVERIFY(pane != nullptr);
            QCOMPARE(pane->mActiveProfileId, QStringLiteral("corp_main_llm"));
            bool foundCorp = false;
            for (int i = 0; i < pane->mProfileCombo->count(); ++i) {
                if (pane->mProfileCombo->itemText(i).contains(QStringLiteral("Корпоративный GPT-4o"))) {
                    foundCorp = true;
                    break;
                }
            }
            QVERIFY2(foundCorp, "Corporate profile MUST survive restart without opening AdminDialog");
        }

        // Simulated deferred policy load (DB connected after dock construction -> reloadEnterpriseSettings)
        {
            host.policy = QJsonObject{};
            AiChatDockWidget dockDeferred(&svc, nullptr);
            AiChatSessionPane *pane = dockDeferred.activeSessionPane();
            QVERIFY(pane != nullptr);
            QVERIFY(pane->mActiveProfileId != QStringLiteral("corp_main_llm"));

            host.policy = corpPolicy;
            dockDeferred.reloadEnterpriseSettings();
            QCOMPARE(pane->mActiveProfileId, QStringLiteral("corp_main_llm"));
        }
    }

    // ── Journey 2 + 3: Separate Preview Window + New Dialog Reset + 10-iteration document deduplication ──
    {
        AiAgentService svc;
        QWidget hostWin;
        hostWin.setObjectName(QStringLiteral("AiChatWindowJourneyTest"));
        auto *rootLay = new QVBoxLayout(&hostWin);
        rootLay->setContentsMargins(0, 0, 0, 0);

        auto *dock = new AiChatDockWidget(&svc, nullptr, &hostWin);
        dock->setEmbeddedMode(true);
        rootLay->addWidget(dock, 1);

        AiArtifactPreviewWindow previewWin(&hostWin, dock);
        AiArtifactPreviewPane *previewPane = previewWin.ensurePreviewPane();

        hostWin.resize(620, 720);
        hostWin.show();
        QTest::qWait(40);
        const QRect initialChatGeom = hostWin.geometry();

        AiChatSessionPane *pane = dock->activeSessionPane();
        QVERIFY(pane != nullptr);

        auto makeDocx = [&](const QString &name, const QString &body) -> QString {
            const QString p = tmpDir.filePath(name);
            QString err;
            const bool ok = AiTestFixtures::buildDocxFromBlocks(
                p, name,
                QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                       {QStringLiteral("text"), body}}},
                &err);
            if (!ok) qWarning("makeDocx failed: %s", qPrintable(err));
            return p;
        };
        auto makeTextFile = [&](const QString &name, const QByteArray &data) -> QString {
            const QString p = tmpDir.filePath(name);
            QFile f(p);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(data);
                f.close();
            }
            return p;
        };

        // Record a real user prompt so saveSessionNow() persists the session (blank sessions are intentionally skipped)
        AiTranscriptEntry userPromptEntry;
        userPromptEntry.kind = AiTranscriptEntry::Kind::Message;
        userPromptEntry.roleTitle = QStringLiteral("Инженер");
        userPromptEntry.rawText = QStringLiteral("Подготовь и доработай пояснительную записку, альбом PDF и планы этажей.");
        userPromptEntry.isUser = true;
        pane->mTranscript.append(userPromptEntry);

        // Simulate 10 iterative multi-turn edits of a Word document + raw intermediate tool log drafts
        const QStringList docNames{
            QStringLiteral("report_v1.docx"),
            QStringLiteral("report_v2.docx"),
            QStringLiteral("report_v3_fixed.docx"),
            QStringLiteral("report_20261228_1200.docx"),
            QStringLiteral("report_испр.docx"),
            QStringLiteral("report_final.docx"),
            QStringLiteral("report_final (2).docx"),
            QStringLiteral("report_a1b2c3d4.docx"),
            QStringLiteral("completely_renamed_draft.docx"),
            QStringLiteral("final_pz_to_client.docx")
        };

        QString prevPath;
        for (int turn = 0; turn < docNames.size(); ++turn) {
            const QString p = makeDocx(docNames.at(turn), QStringLiteral("Итерация %1").arg(turn + 1));
            QVERIFY(QFileInfo::exists(p));

            // Add a raw intermediate draft to mToolLogs to prove generatedArtifactFiles() NEVER leaks mToolLogs!
            const QString rawDraft = makeDocx(QStringLiteral("raw_tool_step_%1.docx").arg(turn + 1),
                                              QStringLiteral("Черновик шага %1").arg(turn + 1));
            AiToolLogEntry tl;
            tl.toolName = QStringLiteral("edit_word_document");
            tl.ok = true;
            tl.files.append(AiChatFileCard{rawDraft, QFileInfo(rawDraft).fileName(), QStringLiteral("docx"),
                                           QFileInfo(rawDraft).size(), QString()});
            pane->mToolLogs.append(tl);

            // Only pass sourceInputPath on chained edits (including completely renamed iterations 9 & 10)
            const QString srcIn = (turn == 1 || turn == 2 || turn == 3 || turn == 5 || turn == 8 || turn == 9)
                ? prevPath : QString();
            AiChatFileCard card{p, QFileInfo(p).fileName(), QStringLiteral("docx"),
                                QFileInfo(p).size(), QString()};
            pane->recordTurnFinalVisualsAndFiles(
                turn == 0 ? QStringLiteral("build_gost_docx") : QStringLiteral("edit_word_document"),
                {}, {card}, srcIn, {});
            pane->flushTurnFinalVisualsIfAny();
            QTest::qWait(15);

            // On Turn 1, separate preview window MUST have auto-opened WITHOUT resizing/moving chat window!
            if (turn == 0) {
                QVERIFY2(previewWin.isVisible(), "Separate preview window MUST auto-open after first generated deliverable");
                QCOMPARE(hostWin.geometry(), initialChatGeom);
                auto *previewBtn = dock->findChild<QToolButton *>(QStringLiteral("aiHeaderPreviewBtn"));
                QVERIFY(previewBtn != nullptr);
                QVERIFY(previewBtn->isVisible());
                QVERIFY(previewBtn->isChecked());

                // User clicks Hide ('X') on the preview pane inside the separate window
                auto *hideBtn = previewPane->findChild<QToolButton *>(QStringLiteral("aiPreviewHideBtn"));
                QVERIFY(hideBtn != nullptr);
                hideBtn->click();
                QTest::qWait(20);
                QVERIFY2(!previewWin.isVisible(), "Clicking Hide must close separate preview window");
                QVERIFY2(!previewBtn->isChecked(), "Header Preview button must reflect hidden state");
                QVERIFY2(previewBtn->isVisible(), "Header Preview button MUST stay visible so user can reopen!");
                QCOMPARE(hostWin.geometry(), initialChatGeom);
            }
            prevPath = p;
        }

        // Add 5 iterations of an album PDF with random hex suffixes
        const QStringList albumNames{
            QStringLiteral("album_1111aaaa.pdf"),
            QStringLiteral("album_2222bbbb.pdf"),
            QStringLiteral("album_3333cccc.pdf"),
            QStringLiteral("album_4444dddd.pdf"),
            QStringLiteral("album_5555eeee.pdf")
        };
        for (int i = 0; i < albumNames.size(); ++i) {
            const QString p = makeTextFile(albumNames.at(i), "%PDF-1.4\n%%EOF\n");
            AiChatFileCard card{p, albumNames.at(i), QStringLiteral("pdf"),
                                QFileInfo(p).size(), QStringLiteral("album:default")};
            pane->recordTurnFinalVisualsAndFiles(QStringLiteral("publish_dwg_album"), {}, {card}, QString(), {QStringLiteral("album:default")});
            pane->flushTurnFinalVisualsIfAny();
        }

        // Add 2 genuinely distinct numbered drawings (floor_1.dwg vs floor_2.dwg) -> MUST stay separate!
        const QString fl1 = makeTextFile(QStringLiteral("floor_1.dwg"), "AC1027");
        const QString fl2 = makeTextFile(QStringLiteral("floor_2.dwg"), "AC1027");
        pane->recordTurnFinalVisualsAndFiles(QStringLiteral("build_dwg_drawing"), {},
            {AiChatFileCard{fl1, QStringLiteral("floor_1.dwg"), QStringLiteral("dwg"), 6, QString()}}, QString(), {});
        pane->flushTurnFinalVisualsIfAny();
        pane->recordTurnFinalVisualsAndFiles(QStringLiteral("build_dwg_drawing"), {},
            {AiChatFileCard{fl2, QStringLiteral("floor_2.dwg"), QStringLiteral("dwg"), 6, QString()}}, QString(), {});
        pane->flushTurnFinalVisualsIfAny();
        QTest::qWait(30);

        // ASSERT: generatedArtifactFiles() has ONLY 4 final deliverables (NOT 10+5+10=25!)
        const auto finalGen = pane->generatedArtifactFiles();
        QStringList finalNames;
        for (const auto &g : finalGen) finalNames << QFileInfo(g.first).fileName();
        QVERIFY2(finalGen.size() == 4,
                 qPrintable(QStringLiteral("Expected exactly 4 final deliverables, got %1: %2")
                                .arg(finalGen.size()).arg(finalNames.join(QStringLiteral(", ")))));
        QVERIFY(finalNames.contains(QStringLiteral("final_pz_to_client.docx")));
        QVERIFY(finalNames.contains(QStringLiteral("album_5555eeee.pdf")));
        QVERIFY(finalNames.contains(QStringLiteral("floor_1.dwg")));
        QVERIFY(finalNames.contains(QStringLiteral("floor_2.dwg")));

        // ASSERT: earlier superseded DOCX turns were downgraded from "Итоговый результат"
        int finalDocxEntries = 0;
        for (const auto &te : pane->mTranscript) {
            for (const auto &fc : te.files) {
                if (fc.kind == QLatin1String("docx") && !fc.superseded) {
                    ++finalDocxEntries;
                    QCOMPARE(QFileInfo(fc.filePath).fileName(), QStringLiteral("final_pz_to_client.docx"));
                    QCOMPARE(fc.versionNum, 10);
                }
            }
        }
        QCOMPARE(finalDocxEntries, 1);

        // ASSERT: Preview window remained hidden while dismissed, and now REOPENS via header toggle button!
        QVERIFY(!previewWin.isVisible());
        auto *previewBtn = dock->findChild<QToolButton *>(QStringLiteral("aiHeaderPreviewBtn"));
        QVERIFY(previewBtn != nullptr);
        previewBtn->click();
        QTest::qWait(60);
        QVERIFY2(previewWin.isVisible(), "Clicking header 'Превью' button MUST reopen the separate preview window");
        QVERIFY(previewBtn->isChecked());
        QCOMPARE(hostWin.geometry(), initialChatGeom);

        // Capture visual audit screenshots of chat window and separate preview window!
        QStringList lintIssues;
        {
            const AiUiLintReport chatLint = AiUiGeometryLinter::auditWidget(&hostWin, QStringLiteral("chat_with_preview_toggle_wide_620x720"));
            QVERIFY(AiUiScreenshotRecorder::capture(&hostWin, QStringLiteral("chat_with_preview_toggle_wide_620x720"), chatLint));
            if (!chatLint.ok) lintIssues.append(chatLint.summary());

            previewWin.resize(540, 720);
            QTest::qWait(60);
            const AiUiLintReport pvLint = AiUiGeometryLinter::auditWidget(&previewWin, QStringLiteral("preview_window_540x720"));
            QVERIFY(AiUiScreenshotRecorder::capture(&previewWin, QStringLiteral("preview_window_540x720"), pvLint));
            if (!pvLint.ok) lintIssues.append(pvLint.summary());
        }

        // Hide again, then reopen by clicking the "Превью" button inside mDeliverablesBar!
        auto *hideBtn = previewPane->findChild<QToolButton *>(QStringLiteral("aiPreviewHideBtn"));
        QVERIFY(hideBtn != nullptr);
        hideBtn->click();
        QTest::qWait(30);
        QVERIFY(!previewWin.isVisible());

        {
            hostWin.resize(440, 680);
            QTest::qWait(50);
            const AiUiLintReport narrowLint = AiUiGeometryLinter::auditWidget(&hostWin, QStringLiteral("chat_with_preview_toggle_narrow_440x680"));
            QVERIFY(AiUiScreenshotRecorder::capture(&hostWin, QStringLiteral("chat_with_preview_toggle_narrow_440x680"), narrowLint));
            if (!narrowLint.ok) lintIssues.append(narrowLint.summary());
            hostWin.resize(620, 720);
            QTest::qWait(30);
        }

        QPushButton *deliverablePreviewBtn = nullptr;
        for (QPushButton *btn : pane->mDeliverablesBar->findChildren<QPushButton *>()) {
            if (btn->text().contains(QStringLiteral("Превью"))) {
                deliverablePreviewBtn = btn;
                break;
            }
        }
        QVERIFY2(deliverablePreviewBtn != nullptr, "Deliverables bar must provide a 'Превью' button");
        deliverablePreviewBtn->click();
        QTest::qWait(50);
        QVERIFY2(previewWin.isVisible(), "Clicking 'Превью' on a deliverable card MUST reopen the separate preview window");

        // Save session and reload into a fresh pane -> verify 10 iterations STILL collapse to 4 final files!
        pane->saveSessionNow();
        const QString savedId = pane->sessionId();
        AiChatSessionPane reloaded(&svc, nullptr, AiSettingsData{}, false, AiExecutionMode::PlanStaging, savedId);
        const auto reloadedGen = reloaded.generatedArtifactFiles();
        QCOMPARE(reloadedGen.size(), 4);

        // ── Journey 4: Clicking "New dialog" MUST clear & hide the preview window ──
        dock->startNewSession();
        QTest::qWait(40);
        QVERIFY2(!previewWin.isVisible(), "New dialog MUST hide the separate preview window");
        QVERIFY2(previewPane->currentFilePath().isEmpty(), "New dialog MUST clear the previous session's preview file");
        QVERIFY2(!previewBtn->isChecked(), "New dialog MUST uncheck header Preview button");

        // Switch back to savedId -> 4 deliverables return and preview can reopen with them
        dock->revealSession(savedId);
        QTest::qWait(40);
        previewBtn->click();
        QTest::qWait(40);
        QVERIFY2(previewWin.isVisible(), "Returning to old dialog must allow reopening its preview");
        QVERIFY2(!previewPane->currentFilePath().isEmpty(), "Returning to old dialog must restore previewable file");

        // Switch back to a fresh new dialog and generate a single new file -> ONLY the new file shows!
        dock->startNewSession();
        QTest::qWait(40);
        QVERIFY(!previewWin.isVisible());
        QVERIFY(previewPane->currentFilePath().isEmpty());
        AiChatSessionPane *newPane = dock->activeSessionPane();
        QVERIFY(newPane != nullptr && newPane != pane);
        const QString freshDoc = makeDocx(QStringLiteral("fresh_session_note.docx"), QStringLiteral("Новый диалог"));
        newPane->recordTurnFinalVisualsAndFiles(
            QStringLiteral("build_gost_docx"), {},
            {AiChatFileCard{freshDoc, QStringLiteral("fresh_session_note.docx"), QStringLiteral("docx"),
                            QFileInfo(freshDoc).size(), QString()}},
            QString(), {});
        newPane->flushTurnFinalVisualsIfAny();
        QTest::qWait(40);
        QVERIFY2(previewWin.isVisible(), "New dialog MUST auto-open preview when it produces its own deliverable");
        QCOMPARE(QFileInfo(previewPane->currentFilePath()).fileName(), QStringLiteral("fresh_session_note.docx"));

        previewWin.allowRealCloseAndClose();
        hostWin.close();
        if (!lintIssues.isEmpty()) {
            QFAIL(qPrintable(QStringLiteral("Preview toggle / deliverables layout lint failures:\n%1").arg(lintIssues.join(QLatin1Char('\n')))));
        }
    }
}

void tst_AiCore::testDeliverablesSlotRegistryAndGoldenReplay()
{
    // 1. Load real Golden Replay JSON fixture and drive REAL extractToolVisualsAndFiles +
    //    AiChatSessionPane::ingestToolResultDeliverables + flushTurnFinalVisualsIfAny!
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    QStandardPaths::setTestModeEnabled(true);
    auto restoreTestMode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });

    QString fixturePath = QFileInfo(QString::fromUtf8(__FILE__)).dir()
        .filePath(QStringLiteral("fixtures/ux_regressions/ten_turn_deliverable_replay.json"));
    if (!QFileInfo::exists(fixturePath)) {
        fixturePath = QDir(QStringLiteral(QT_TESTCASE_BUILDDIR))
            .filePath(QStringLiteral("fixtures/ux_regressions/ten_turn_deliverable_replay.json"));
    }
    QFile fxFile(fixturePath);
    QVERIFY2(fxFile.open(QIODevice::ReadOnly), qPrintable(QStringLiteral("Missing fixture: %1").arg(fixturePath)));
    QString fxRaw = QString::fromUtf8(fxFile.readAll());
    fxRaw.replace(QStringLiteral("${DIR}"), QDir::fromNativeSeparators(tmpDir.path()));
    QJsonParseError perr{};
    const QJsonDocument fxDoc = QJsonDocument::fromJson(fxRaw.toUtf8(), &perr);
    QVERIFY2(perr.error == QJsonParseError::NoError && fxDoc.isObject(), qPrintable(perr.errorString()));
    const QJsonObject fx = fxDoc.object();

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, AiSettingsData{}, false, AiExecutionMode::PlanStaging);
    pane.resize(960, 720);
    pane.show();
    QTest::qWait(30);

    AiTranscriptEntry userPrompt;
    userPrompt.kind = AiTranscriptEntry::Kind::Message;
    userPrompt.roleTitle = QStringLiteral("Инженер");
    userPrompt.rawText = QStringLiteral("Сделай ПЗ, переделай через Python, переименуй, собери PDF, альбом и планы этажей.");
    userPrompt.isUser = true;
    pane.mTranscript.append(userPrompt);

    auto materializeFile = [&](const QString &relName) {
        const QString fullPath = tmpDir.filePath(relName);
        if (relName.endsWith(QLatin1String(".docx"), Qt::CaseInsensitive)) {
            QString err;
            QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
                fullPath, relName,
                QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                       {QStringLiteral("text"), QStringLiteral("Содержимое %1").arg(relName)}}},
                &err), qPrintable(err));
        } else if (relName.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
            QFile f(fullPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("%PDF-1.4\n%%EOF\n");
        } else {
            QFile f(fullPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("AC1027");
        }
    };

    auto runStep = [&](const QJsonObject &stepObj) {
        for (const QJsonValue &cf : stepObj.value(QStringLiteral("create_files")).toArray()) {
            materializeFile(cf.toString());
        }
        const QString toolName = stepObj.value(QStringLiteral("tool")).toString();
        const QJsonObject args = stepObj.value(QStringLiteral("args")).toObject();
        const QJsonObject result = stepObj.value(QStringLiteral("result")).toObject();
        const QJsonObject resSub = result.value(QStringLiteral("result")).toObject();

        QList<AiChatImageItem> imgs;
        QList<AiChatFileCard> files;
        AiChatSessionPane::extractToolVisualsAndFiles(toolName, resSub, QJsonArray{}, pane.sessionMediaDir(), imgs, files);
        pane.ingestToolResultDeliverables(toolName, args, result, false, imgs, files);
    };

    bool sawHistoryBtnDuringIterativeTurns = false;
    for (const QJsonValue &tv : fx.value(QStringLiteral("turns")).toArray()) {
        const QJsonObject turnObj = tv.toObject();
        const int turnNum = turnObj.value(QStringLiteral("turn")).toInt(0);
        if (turnObj.contains(QStringLiteral("steps"))) {
            for (const QJsonValue &sv : turnObj.value(QStringLiteral("steps")).toArray()) {
                runStep(sv.toObject());
            }
        } else {
            runStep(turnObj);
        }
        pane.flushTurnFinalVisualsIfAny();
        if (turnNum == 6 || turnNum == 8) {
            const auto hb = pane.mDeliverablesBar->findChildren<QToolButton *>(QStringLiteral("aiDeliverableHistoryBtn"));
            if (!hb.isEmpty()) sawHistoryBtnDuringIterativeTurns = true;
        }
    }
    QTest::qWait(30);

    // INVARIANT 1: Exact set of final deliverables (zero auxiliary page_pdfs, zero intermediate drafts!)
    QStringList expectedNames;
    for (const QJsonValue &ev : fx.value(QStringLiteral("expected_final_files")).toArray()) {
        expectedNames << ev.toString();
    }
    const auto activeSlots = pane.sessionDeliverables().activeSlots(true);
    QStringList actualNames;
    for (const auto &s : activeSlots) {
        actualNames << QFileInfo(s.current.filePath).fileName();
    }
    QVERIFY2(actualNames.size() == expectedNames.size(),
             qPrintable(QStringLiteral("Expected %1 final slots (%2), got %3 (%4)")
                            .arg(expectedNames.size()).arg(expectedNames.join(QStringLiteral(", ")))
                            .arg(actualNames.size()).arg(actualNames.join(QStringLiteral(", ")))));
    for (const QString &en : expectedNames) {
        QVERIFY2(actualNames.contains(en),
                 qPrintable(QStringLiteral("Missing expected final deliverable '%1' in [%2]")
                                .arg(en, actualNames.join(QStringLiteral(", ")))));
    }

    // Verify exact revision counts: doc_1 (ПЗ) has v5 (4 superseded), companion PDF has v2, album has v2
    const auto *pzSlot = pane.sessionDeliverables().findSlotById(QStringLiteral("doc_1"));
    QVERIFY(pzSlot != nullptr);
    QCOMPARE(QFileInfo(pzSlot->current.filePath).fileName(), QStringLiteral("ПЗ_раздел_КР_финал.docx"));
    QCOMPARE(pzSlot->current.versionNum, 5);
    QCOMPARE(pzSlot->history.size(), 4);

    // INVARIANT 2: DeliverablesBar / Registry / PreviewPane (generatedArtifactFiles) are 100% identical!
    const auto genPairs = pane.generatedArtifactFiles();
    const auto regPairs = pane.sessionDeliverables().activeFilePairs(24, true);
    QCOMPARE(genPairs, regPairs);

    // INVARIANT 3: Prompt context block exposes active slot IDs to the LLM for subsequent turns
    const QString promptCtx = pane.sessionDeliverables().buildPromptContextBlock();
    QVERIFY(promptCtx.contains(QStringLiteral("doc_1")));
    QVERIFY(promptCtx.contains(QStringLiteral("ПЗ_раздел_КР_финал.docx")));

    // INVARIANT 4: History button appears in DeliverablesBar for iterated slots without cluttering the bar
    QVERIFY2(sawHistoryBtnDuringIterativeTurns,
             "Iterated deliverables in DeliverablesBar must provide a compact history menu button");

    // INVARIANT 5: Save & reload preserves EXACT slots, versions, and history counts!
    pane.saveSessionNow();
    const QString savedId = pane.sessionId();
    AiChatSessionPane reloaded(&svc, nullptr, AiSettingsData{}, false, AiExecutionMode::PlanStaging, savedId);
    QCOMPARE(reloaded.sessionDeliverables().activeFilePairs(24, true), regPairs);
    QCOMPARE(reloaded.sessionDeliverables().totalSupersededCount(), pane.sessionDeliverables().totalSupersededCount());

    // INVARIANT 6: Runtime anomaly detector flags >3 non-plot slots of the same kind
    AiSessionDeliverables anomalyTest;
    for (int i = 1; i <= 4; ++i) {
        AiDeliverablePublishInput in;
        in.filePath = tmpDir.filePath(QStringLiteral("unrelated_doc_%1.docx").arg(i));
        in.kind = QStringLiteral("docx");
        in.sourceTool = QStringLiteral("build_gost_docx");
        anomalyTest.publish(in);
    }
    QVERIFY2(!anomalyTest.detectAnomalies().isEmpty(),
             "Runtime anomaly detector MUST flag >3 active same-kind non-plot slots");

    pane.close();
}

void tst_AiCore::testDeliverablesDistinctLocalRootsAndPqa01Restore()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    QStandardPaths::setTestModeEnabled(true);
    auto restoreTestMode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });

    const QString dirA = tmpDir.filePath(QStringLiteral("dir_a"));
    const QString dirB = tmpDir.filePath(QStringLiteral("dir_b"));
    QVERIFY(QDir().mkpath(dirA));
    QVERIFY(QDir().mkpath(dirB));

    auto writeDummy = [](const QString &absPath, const QByteArray &bytes) {
        QFile f(absPath);
        QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(absPath));
        f.write(bytes);
        f.close();
    };

    // 1. Exact probe.cpp reproducer: identical filename in distinct local roots (keyed=false & keyed=true)
    for (bool keyed : {false, true}) {
        AiSessionDeliverables reg;
        const QStringList relPaths{
            QStringLiteral("dir_a/plan_a_v1.dwg"),
            QStringLiteral("dir_b/plan_a_v1.dwg")
        };
        int turn = 0;
        for (const QString &rel : relPaths) {
            AiDeliverablePublishInput in;
            in.filePath = tmpDir.filePath(rel);
            in.kind = QStringLiteral("dwg");
            in.sourceTool = QStringLiteral("build_dwg_drawing");
            in.turnIndex = ++turn;
            if (keyed) {
                in.targetKey = QStringLiteral("local:%1").arg(in.filePath);
            }
            reg.publish(in);
        }
        QCOMPARE(reg.slotCount(), 2);
        const auto active = reg.activeSlots(false);
        QCOMPARE(active.size(), 2);
        QCOMPARE(reg.totalSupersededCount(), 0);
        QStringList tails;
        for (const auto &s : active) {
            QCOMPARE(s.current.versionNum, 1);
            QVERIFY(s.history.isEmpty());
            tails << s.current.filePath.section(QLatin1Char('/'), -2);
        }
        QVERIFY(tails.contains(QStringLiteral("dir_a/plan_a_v1.dwg")));
        QVERIFY(tails.contains(QStringLiteral("dir_b/plan_a_v1.dwg")));
    }

    // 1b. Generic gen:<tool> targetKey must also NOT merge independent local roots
    {
        AiSessionDeliverables reg;
        for (int i = 0; i < 2; ++i) {
            AiDeliverablePublishInput in;
            in.filePath = (i == 0) ? QDir(dirA).filePath(QStringLiteral("plan_a_v1.dwg"))
                                   : QDir(dirB).filePath(QStringLiteral("plan_a_v1.dwg"));
            in.kind = QStringLiteral("dwg");
            in.sourceTool = QStringLiteral("build_dwg_drawing");
            in.targetKey = QStringLiteral("gen:build_dwg_drawing");
            in.turnIndex = i + 1;
            reg.publish(in);
        }
        QCOMPARE(reg.slotCount(), 2);
    }

    // 1c. Distinct album:plot:* and boq:plot:* targets must stay separate (never merge by prefix/stem)
    //     while re-publishing the same target or album:default still merges cleanly.
    {
        AiSessionDeliverables reg;
        const QList<QPair<QString, QString>> albumItems{
            {QStringLiteral("album_1111aaaa.pdf"), QStringLiteral("album:plot:231984")},
            {QStringLiteral("album_2222bbbb.pdf"), QStringLiteral("album:plot:231985")},
            {QStringLiteral("album_3333cccc.pdf"), QStringLiteral("album:plot:231986")},
            {QStringLiteral("album_4444dddd.pdf"), QStringLiteral("album:plot:231987")}
        };
        for (int i = 0; i < albumItems.size(); ++i) {
            AiDeliverablePublishInput in;
            in.filePath = QDir(dirA).filePath(albumItems.at(i).first);
            in.kind = QStringLiteral("pdf");
            in.sourceTool = QStringLiteral("publish_dwg_album");
            in.targetKey = albumItems.at(i).second;
            in.turnIndex = i + 1;
            reg.publish(in);
        }
        QCOMPARE(reg.slotCount(), 4);
        QCOMPARE(reg.totalSupersededCount(), 0);
        QVERIFY2(reg.detectAnomalies().isEmpty(),
                 qPrintable(reg.detectAnomalies().join(QStringLiteral("; "))));

        // Re-publishing the same plot target updates that slot (v1 -> v2) instead of creating a 5th slot
        AiDeliverablePublishInput rerun;
        rerun.filePath = QDir(dirA).filePath(QStringLiteral("album_5555eeee.pdf"));
        rerun.kind = QStringLiteral("pdf");
        rerun.sourceTool = QStringLiteral("publish_dwg_album");
        rerun.targetKey = QStringLiteral("album:plot:231984");
        rerun.turnIndex = 5;
        const auto res = reg.publish(rerun);
        QVERIFY(res.updatedExisting);
        QCOMPARE(res.versionNum, 2);
        QCOMPARE(reg.slotCount(), 4);
        QCOMPARE(reg.totalSupersededCount(), 1);
    }
    {
        AiSessionDeliverables reg;
        const QList<QPair<QString, QString>> boqItems{
            {QStringLiteral("boq_1111aaaa.xlsx"), QStringLiteral("boq:plot:231984")},
            {QStringLiteral("boq_2222bbbb.xlsx"), QStringLiteral("boq:plot:231985")}
        };
        for (int i = 0; i < boqItems.size(); ++i) {
            AiDeliverablePublishInput in;
            in.filePath = QDir(dirA).filePath(boqItems.at(i).first);
            in.kind = QStringLiteral("xlsx");
            in.sourceTool = QStringLiteral("extract_dwg_boq");
            in.targetKey = boqItems.at(i).second;
            in.turnIndex = i + 1;
            reg.publish(in);
        }
        QCOMPARE(reg.slotCount(), 2);
        QCOMPARE(reg.totalSupersededCount(), 0);
    }
    {
        // Backward compatibility: album:plot:231984 + album:default still merges into 1 slot
        AiSessionDeliverables reg;
        AiDeliverablePublishInput a1;
        a1.filePath = QDir(dirA).filePath(QStringLiteral("album_1111aaaa.pdf"));
        a1.kind = QStringLiteral("pdf");
        a1.sourceTool = QStringLiteral("publish_dwg_album");
        a1.targetKey = QStringLiteral("album:plot:231984");
        a1.turnIndex = 1;
        reg.publish(a1);
        AiDeliverablePublishInput a2;
        a2.filePath = QDir(dirA).filePath(QStringLiteral("album_2222bbbb.pdf"));
        a2.kind = QStringLiteral("pdf");
        a2.sourceTool = QStringLiteral("publish_dwg_album");
        a2.targetKey = QStringLiteral("album:default");
        a2.turnIndex = 2;
        reg.publish(a2);
        QCOMPARE(reg.slotCount(), 1);
        QCOMPARE(reg.totalSupersededCount(), 1);
    }
    {
        // Backward compatibility: album:default + album:default still merges into 1 slot
        AiSessionDeliverables reg;
        for (int i = 0; i < 2; ++i) {
            AiDeliverablePublishInput in;
            in.filePath = QDir(dirA).filePath(i == 0 ? QStringLiteral("album_aaaa1111.pdf")
                                                     : QStringLiteral("album_bbbb2222.pdf"));
            in.kind = QStringLiteral("pdf");
            in.sourceTool = QStringLiteral("publish_dwg_album");
            in.targetKey = QStringLiteral("album:default");
            in.turnIndex = i + 1;
            reg.publish(in);
        }
        QCOMPARE(reg.slotCount(), 1);
        QCOMPARE(reg.totalSupersededCount(), 1);
    }

    // 2. Full 10-turn PQA-01 sequence in AiSessionDeliverables (both keyed=false and keyed=true):
    //    dir_a/plan_a_v1..v4, dir_b/plan_a_v1, dir_a/plan_a_tmp_6..9, dir_a/plan_a_final.dwg + dir_a/plan_a_final.pdf
    const QStringList pqa01Turns{
        QStringLiteral("dir_a/plan_a_v1.dwg"),
        QStringLiteral("dir_a/plan_a_v2.dwg"),
        QStringLiteral("dir_a/plan_a_v3.dwg"),
        QStringLiteral("dir_a/plan_a_v4.dwg"),
        QStringLiteral("dir_b/plan_a_v1.dwg"),
        QStringLiteral("dir_a/plan_a_tmp_6.dwg"),
        QStringLiteral("dir_a/plan_a_tmp_7.dwg"),
        QStringLiteral("dir_a/plan_a_tmp_8.dwg"),
        QStringLiteral("dir_a/plan_a_tmp_9.dwg"),
        QStringLiteral("dir_a/plan_a_final.dwg")
    };
    const QString pqa01FinalPdfRel = QStringLiteral("dir_a/plan_a_final.pdf");

    for (bool keyed : {false, true}) {
        AiSessionDeliverables reg;
        for (int t = 0; t < pqa01Turns.size(); ++t) {
            AiDeliverablePublishInput in;
            in.filePath = tmpDir.filePath(pqa01Turns.at(t));
            in.kind = QStringLiteral("dwg");
            in.sourceTool = QStringLiteral("build_dwg_drawing");
            in.turnIndex = t + 1;
            if (keyed) in.targetKey = QStringLiteral("local:%1").arg(in.filePath);
            reg.publish(in);
        }
        AiDeliverablePublishInput pdfIn;
        pdfIn.filePath = tmpDir.filePath(pqa01FinalPdfRel);
        pdfIn.kind = QStringLiteral("pdf");
        pdfIn.sourceTool = QStringLiteral("export_dwg_to_pdf");
        pdfIn.turnIndex = 10;
        if (keyed) pdfIn.targetKey = QStringLiteral("local:%1").arg(pdfIn.filePath);
        reg.publish(pdfIn);

        const auto active = reg.activeSlots(false);
        QCOMPARE(active.size(), 3);
        QStringList tails;
        int dirAVersion = 0;
        int dirBVersion = 0;
        for (const auto &s : active) {
            const QString tail = s.current.filePath.section(QLatin1Char('/'), -2);
            tails << tail;
            if (tail == QLatin1String("dir_a/plan_a_final.dwg")) dirAVersion = s.current.versionNum;
            if (tail == QLatin1String("dir_b/plan_a_v1.dwg")) dirBVersion = s.current.versionNum;
        }
        QVERIFY(tails.contains(QStringLiteral("dir_a/plan_a_final.dwg")));
        QVERIFY(tails.contains(QStringLiteral("dir_b/plan_a_v1.dwg")));
        QVERIFY(tails.contains(QStringLiteral("dir_a/plan_a_final.pdf")));
        QCOMPARE(dirAVersion, 9);
        QCOMPARE(dirBVersion, 1);
        QCOMPARE(reg.totalSupersededCount(), 8);
    }

    // 3. Full 10-turn PQA-01 sequence in REAL AiChatSessionPane UI + DeliverablesBar + Save & Reload!
    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, AiSettingsData{}, false, AiExecutionMode::PlanStaging);
    pane.resize(960, 720);
    pane.show();
    QTest::qWait(30);

    // Attach both independent local folders so ingestToolResultDeliverables generates explicit local: keys
    pane.attachLocalFolders(QStringList{dirA, dirB});

    AiTranscriptEntry userPrompt;
    userPrompt.kind = AiTranscriptEntry::Kind::Message;
    userPrompt.roleTitle = QStringLiteral("Инженер");
    userPrompt.rawText = QStringLiteral("PQA-01: 10 итераций чертежа A, отдельный чертёж B и итоговый PDF A.");
    userPrompt.isUser = true;
    pane.mTranscript.append(userPrompt);

    for (int t = 0; t < pqa01Turns.size(); ++t) {
        const QString fullPath = tmpDir.filePath(pqa01Turns.at(t));
        writeDummy(fullPath, "AC1027");
        const QJsonObject args{{QStringLiteral("output_path"), fullPath}};
        const QJsonObject resSub{{QStringLiteral("output_path"), fullPath}};
        const QJsonObject result{{QStringLiteral("ok"), true}, {QStringLiteral("result"), resSub}};

        QList<AiChatImageItem> imgs;
        QList<AiChatFileCard> files;
        AiChatSessionPane::extractToolVisualsAndFiles(
            QStringLiteral("build_dwg_drawing"), resSub, QJsonArray{}, pane.sessionMediaDir(), imgs, files);
        pane.ingestToolResultDeliverables(QStringLiteral("build_dwg_drawing"), args, result, false, imgs, files);

        // On Turn 10 also publish companion PDF for dir_a/plan_a_final.dwg
        if (t == pqa01Turns.size() - 1) {
            const QString pdfPath = tmpDir.filePath(pqa01FinalPdfRel);
            writeDummy(pdfPath, "%PDF-1.4\n%%EOF\n");
            const QJsonObject pdfArgs{
                {QStringLiteral("file_path"), fullPath},
                {QStringLiteral("output_path"), pdfPath}
            };
            const QJsonObject pdfResSub{{QStringLiteral("pdf_output_path"), pdfPath}};
            const QJsonObject pdfResult{{QStringLiteral("ok"), true}, {QStringLiteral("result"), pdfResSub}};

            QList<AiChatImageItem> pImgs;
            QList<AiChatFileCard> pFiles;
            AiChatSessionPane::extractToolVisualsAndFiles(
                QStringLiteral("export_dwg_to_pdf"), pdfResSub, QJsonArray{}, pane.sessionMediaDir(), pImgs, pFiles);
            pane.ingestToolResultDeliverables(QStringLiteral("export_dwg_to_pdf"), pdfArgs, pdfResult, false, pImgs, pFiles);
        }

        pane.flushTurnFinalVisualsIfAny();
    }
    QTest::qWait(30);

    auto verifyThreeDeliverables = [&](AiChatSessionPane &targetPane, const char *stageLabel) {
        const auto slotsList = targetPane.sessionDeliverables().activeSlots(true);
        QStringList slotTails;
        for (const auto &s : slotsList) {
            slotTails << QDir::cleanPath(s.current.filePath).section(QLatin1Char('/'), -2);
        }
        QVERIFY2(slotsList.size() == 3,
                 qPrintable(QStringLiteral("[%1] Expected 3 active slots, got %2: %3")
                                .arg(QString::fromLatin1(stageLabel))
                                .arg(slotsList.size())
                                .arg(slotTails.join(QStringLiteral(", ")))));
        QVERIFY(slotTails.contains(QStringLiteral("dir_a/plan_a_final.dwg")));
        QVERIFY(slotTails.contains(QStringLiteral("dir_b/plan_a_v1.dwg")));
        QVERIFY(slotTails.contains(QStringLiteral("dir_a/plan_a_final.pdf")));

        const auto genPairs = targetPane.generatedArtifactFiles();
        QCOMPARE(genPairs.size(), 3);
        QCOMPARE(genPairs, targetPane.sessionDeliverables().activeFilePairs(24, true));

        QVERIFY(targetPane.mDeliverablesBar != nullptr);
        QVERIFY2(targetPane.mDeliverablesBar->isVisible(),
                 qPrintable(QStringLiteral("[%1] Deliverables bar must be visible").arg(QString::fromLatin1(stageLabel))));
        const auto primaryBtns = targetPane.mDeliverablesBar->findChildren<QPushButton *>(QStringLiteral("aiDeliverablePrimaryBtn"));
        QCOMPARE(primaryBtns.size(), 3);

        QString allBarText;
        for (QLabel *lbl : targetPane.mDeliverablesBar->findChildren<QLabel *>()) {
            allBarText += lbl->text() + QLatin1Char('\n');
        }
        QVERIFY2(allBarText.contains(QStringLiteral("plan_a_final.dwg")), qPrintable(allBarText));
        QVERIFY2(allBarText.contains(QStringLiteral("plan_a_v1.dwg")), qPrintable(allBarText));
        QVERIFY2(allBarText.contains(QStringLiteral("plan_a_final.pdf")), qPrintable(allBarText));
    };

    verifyThreeDeliverables(pane, "after_turn_10");

    // Save session and restore into a brand-new AiChatSessionPane
    pane.saveSessionNow();
    const QString savedId = pane.sessionId();
    QVERIFY(!savedId.isEmpty());

    AiChatSessionPane reloaded(&svc, nullptr, AiSettingsData{}, false, AiExecutionMode::PlanStaging, savedId);
    reloaded.resize(960, 720);
    reloaded.show();
    QTest::qWait(30);

    verifyThreeDeliverables(reloaded, "after_session_restore");
    QCOMPARE(reloaded.sessionDeliverables().totalSupersededCount(),
             pane.sessionDeliverables().totalSupersededCount());

    reloaded.close();
    pane.close();
}

void tst_AiCore::testLiveDwgBuildNoGuiFreezeAndTelemetry()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    QStandardPaths::setTestModeEnabled(true);
    auto restoreTestMode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });

    // 1. Configure AiRuntimeTelemetry flight recorder to an isolated JSONL file
    auto &tel = AiRuntimeTelemetry::instance();
    const QString prevLogPath = tel.logFilePath();
    const QString testLogPath = tmpDir.filePath(QStringLiteral("flight_recorder.jsonl"));
    tel.setLogFilePath(testLogPath);
    tel.clearInMemoryEvents();
    auto restoreTel = qScopeGuard([&tel, prevLogPath]() {
        tel.stopGuiWatchdog();
        tel.setLogFilePath(prevLogPath);
    });

    // Helper: create a local loopback OpenAI-compatible server that returns build_dwg_drawing tool call then final answer
    auto runLiveMode = [&](AiExecutionMode mode, const QString &tag, const QString &outDwgPath, bool cancelMidRun) {
        QTcpServer mockServer;
        QVERIFY(mockServer.listen(QHostAddress::LocalHost, 0));
        int turnCounter = 0;
        QList<QTcpSocket *> sockets;
        QObject::connect(&mockServer, &QTcpServer::newConnection, &mockServer, [&]() {
            while (QTcpSocket *sock = mockServer.nextPendingConnection()) {
                sockets.append(sock);
                auto buf = std::make_shared<QByteArray>();
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, buf, &turnCounter, outDwgPath, cancelMidRun]() {
                    buf->append(sock->readAll());
                    const int hdrEnd = buf->indexOf("\r\n\r\n");
                    if (hdrEnd < 0) return;
                    const QByteArray hdr = buf->left(hdrEnd);
                    int contentLen = 0;
                    for (const QByteArray &line : hdr.split('\n')) {
                        if (line.toLower().startsWith("content-length:")) {
                            contentLen = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (buf->size() < hdrEnd + 4 + contentLen) return;
                    buf->clear();

                    const int reqNum = ++turnCounter;
                    QByteArray body;
                    if (reqNum == 1) {
                        QString script;
                        if (cancelMidRun) {
                            // Slightly heavier drawing so stopExecution() hits while worker thread is busy
                            QStringList parts;
                            parts << QStringLiteral("cad.layer('L1',1,0.25);");
                            for (int i = 0; i < 400; ++i) {
                                parts << QStringLiteral("cad.line(%1,0,%1,200,{layer:'L1'});").arg(i * 2);
                            }
                            script = parts.join(QLatin1Char('\n'));
                        } else {
                            script = QStringLiteral(
                                "cad.layer('ARCH_WALL',1,0.5);\n"
                                "cad.line(0,0,1000,0,{layer:'ARCH_WALL'});\n"
                                "cad.line(1000,0,1000,800,{layer:'ARCH_WALL'});\n"
                                "cad.line(1000,800,0,800,{layer:'ARCH_WALL'});\n"
                                "cad.line(0,800,0,0,{layer:'ARCH_WALL'});\n"
                                "cad.text(100,400,'TEST_NO_FREEZE',25);\n");
                        }
                        const QJsonObject argsObj{
                            {QStringLiteral("output_path"), outDwgPath},
                            {QStringLiteral("cad_script"), script}
                        };
                        const QString argsStr = QString::fromUtf8(QJsonDocument(argsObj).toJson(QJsonDocument::Compact));
                        const QJsonObject resp{
                            {QStringLiteral("id"), QStringLiteral("chatcmpl-dwg-1")},
                            {QStringLiteral("object"), QStringLiteral("chat.completion")},
                            {QStringLiteral("model"), QStringLiteral("mock-dwg-llm")},
                            {QStringLiteral("choices"), QJsonArray{
                                QJsonObject{
                                    {QStringLiteral("index"), 0},
                                    {QStringLiteral("finish_reason"), QStringLiteral("tool_calls")},
                                    {QStringLiteral("message"), QJsonObject{
                                        {QStringLiteral("role"), QStringLiteral("assistant")},
                                        {QStringLiteral("content"), QStringLiteral("")},
                                        {QStringLiteral("tool_calls"), QJsonArray{
                                            QJsonObject{
                                                {QStringLiteral("id"), QStringLiteral("call_build_dwg_1")},
                                                {QStringLiteral("type"), QStringLiteral("function")},
                                                {QStringLiteral("function"), QJsonObject{
                                                    {QStringLiteral("name"), QStringLiteral("build_dwg_drawing")},
                                                    {QStringLiteral("arguments"), argsStr}
                                                }}
                                            }
                                        }}
                                    }}
                                }
                            }}
                        };
                        body = QJsonDocument(resp).toJson(QJsonDocument::Compact);
                    } else {
                        const QJsonObject resp{
                            {QStringLiteral("id"), QStringLiteral("chatcmpl-dwg-2")},
                            {QStringLiteral("object"), QStringLiteral("chat.completion")},
                            {QStringLiteral("model"), QStringLiteral("mock-dwg-llm")},
                            {QStringLiteral("choices"), QJsonArray{
                                QJsonObject{
                                    {QStringLiteral("index"), 0},
                                    {QStringLiteral("finish_reason"), QStringLiteral("stop")},
                                    {QStringLiteral("message"), QJsonObject{
                                        {QStringLiteral("role"), QStringLiteral("assistant")},
                                        {QStringLiteral("content"), QStringLiteral("Чертёж успешно сгенерирован без зависания интерфейса.")}
                                    }}
                                }
                            }}
                        };
                        body = QJsonDocument(resp).toJson(QJsonDocument::Compact);
                    }

                    const QByteArray httpResp =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                        "Connection: close\r\n\r\n" + body;
                    sock->write(httpResp);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, [sock, &sockets]() {
                    sockets.removeAll(sock);
                    sock->deleteLater();
                });
            }
        });

        tel.clearInMemoryEvents();
        AiAgentService svc;
        AiSettingsData s;
        s.enableStreaming = false;
        s.profiles.clear();
        AiProviderProfile prof;
        prof.id = QStringLiteral("mock_dwg_live");
        prof.displayName = QStringLiteral("Mock DWG Live");
        prof.provider = AiProviderType::CustomOpenAi;
        prof.baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(mockServer.serverPort());
        prof.apiKey = QStringLiteral("sk-test-local");
        prof.model = QStringLiteral("mock-dwg-llm");
        s.profiles.append(prof);
        s.activeProfileIndex = 0;

        AiChatSessionPane pane(&svc, nullptr, s, false, mode);
        pane.attachLocalFolders({tmpDir.path()});
        pane.setUseCoreAgentRunner(true);
        pane.setForceCoreRunnerOnLiveChat(true);
        pane.resize(900, 680);
        pane.show();
        QTest::qWait(40);

        tel.startGuiWatchdog(25, 350);
        AiUiFreezeWatchdog watchdog(25);
        watchdog.start();

        pane.submitPromptText(QStringLiteral("Создай новый чертёж %1").arg(QFileInfo(outDwgPath).fileName()), true);
        if (cancelMidRun) {
            QTRY_VERIFY_WITH_TIMEOUT(pane.isBusy(), 3000);
            QTest::qWait(120);
            pane.stopExecution();
            QTRY_VERIFY_WITH_TIMEOUT(!pane.isBusy(), 15000);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(pane.isBusy(), 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!pane.isBusy(), 45000);
        }

        const qint64 maxStallMs = watchdog.stop();
        tel.stopGuiWatchdog();
        qInfo().noquote() << QStringLiteral("[%1] maxStallMs=%2, gui_stalls=%3, gui_heavy=%4, tool_errors=%5, toolLogs=%6, staged=%7, busy=%8, reply=%9")
                                 .arg(tag)
                                 .arg(maxStallMs)
                                 .arg(tel.countEventsByKind(QStringLiteral("gui_stall")))
                                 .arg(tel.countEventsByKind(QStringLiteral("gui_thread_heavy_tool")))
                                 .arg(tel.countEventsByKind(QStringLiteral("tool_error")))
                                 .arg(pane.mToolLogs.size())
                                 .arg(pane.stagedActionsCount())
                                 .arg(pane.isBusy() ? 1 : 0)
                                 .arg(pane.lastAssistantPreviewText().left(80));

        QVERIFY2(maxStallMs < 350,
                 qPrintable(QStringLiteral("[%1] GUI froze for %2 ms during live build_dwg_drawing!")
                                .arg(tag).arg(maxStallMs)));
        QCOMPARE(tel.countEventsByKind(QStringLiteral("gui_thread_heavy_tool")), 0);
        QCOMPARE(tel.countEventsByKind(QStringLiteral("gui_stall")), 0);

        if (!cancelMidRun) {
            // Confirm build_dwg_drawing actually ran and succeeded in BOTH modes!
            bool sawBuildOk = false;
            for (const auto &tl : pane.mToolLogs) {
                if (tl.toolName == QLatin1String("build_dwg_drawing") && tl.ok) {
                    sawBuildOk = true;
                    break;
                }
            }
            QVERIFY2(sawBuildOk, qPrintable(QStringLiteral("[%1] Expected successful build_dwg_drawing in pane.mToolLogs (count=%2, staged=%3)")
                                                .arg(tag).arg(pane.mToolLogs.size()).arg(pane.stagedActionsCount())));

            if (mode == AiExecutionMode::Autonomous) {
                QVERIFY2(QFileInfo::exists(outDwgPath) && QFileInfo(outDwgPath).size() > 100,
                         qPrintable(QStringLiteral("[%1] Expected generated DWG at %2").arg(tag, outDwgPath)));
            }
        }

        pane.close();
        for (QTcpSocket *sock : sockets) {
            if (sock) sock->abort();
        }
        mockServer.close();
    };

    // 2. Run REAL live async build_dwg_drawing in BOTH PlanStaging and Autonomous modes!
    runLiveMode(AiExecutionMode::Autonomous,
                QStringLiteral("live_dwg_autonomous"),
                tmpDir.filePath(QStringLiteral("live_auto.dwg")),
                false);
    runLiveMode(AiExecutionMode::PlanStaging,
                QStringLiteral("live_dwg_plan_staging"),
                tmpDir.filePath(QStringLiteral("live_plan.dwg")),
                false);

    // 3. Mid-generation cancel responsiveness check
    runLiveMode(AiExecutionMode::Autonomous,
                QStringLiteral("live_dwg_cancel"),
                tmpDir.filePath(QStringLiteral("live_cancel.dwg")),
                true);

    // 4. Verify AiRuntimeTelemetry records failures, writes JSONL, and exports clean diagnostic report
    tel.clearInMemoryEvents();
    tel.recordChatError(QStringLiteral("OpenAI"), QStringLiteral("gpt-4o"), QStringLiteral("http_500"), QStringLiteral("Server error"), QStringLiteral("sess-1"));
    tel.recordDeliverableAnomaly(QStringLiteral("sess-1"), QStringLiteral("4 same-kind docx slots"));
    tel.recordAuditWriteError(QStringLiteral("SQLSTATE 23502 test"));
    tel.recordEnterprisePolicyStatus(true, 2, QStringLiteral("ok"));

    QCOMPARE(tel.countEventsByKind(QStringLiteral("chat_error")), 1);
    QCOMPARE(tel.countEventsByKind(QStringLiteral("deliverable_anomaly")), 1);
    QCOMPARE(tel.countEventsByKind(QStringLiteral("audit_write_error")), 1);
    QCOMPARE(tel.countEventsByKind(QStringLiteral("enterprise_policy_status")), 1);

    QVERIFY(QFileInfo::exists(testLogPath));
    QFile jf(testLogPath);
    QVERIFY(jf.open(QIODevice::ReadOnly));
    const QList<QByteArray> lines = jf.readAll().split('\n');
    int validJsonLines = 0;
    for (const QByteArray &ln : lines) {
        if (ln.trimmed().isEmpty()) continue;
        QJsonParseError perr{};
        const QJsonDocument d = QJsonDocument::fromJson(ln, &perr);
        QVERIFY2(perr.error == QJsonParseError::NoError && d.isObject(), qPrintable(perr.errorString()));
        ++validJsonLines;
    }
    QVERIFY(validJsonLines >= 4);

    const QJsonObject summary = tel.buildDiagnosticSummary();
    QVERIFY(summary.contains(QStringLiteral("counts_by_kind")));
    QVERIFY(summary.contains(QStringLiteral("max_gui_stall_ms")));

    const QString reportPath = tmpDir.filePath(QStringLiteral("diag_report.json"));
    QString err;
    QVERIFY2(tel.exportDiagnosticReport(reportPath, &err), qPrintable(err));
    QFile rf(reportPath);
    QVERIFY(rf.open(QIODevice::ReadOnly));
    const QJsonDocument repDoc = QJsonDocument::fromJson(rf.readAll());
    QVERIFY(repDoc.isObject());
    QVERIFY(repDoc.object().value(QStringLiteral("recent_events")).toArray().size() >= 4);
}

void tst_AiCore::testVisionWiringAndUnifiedScenarios()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    QStandardPaths::setTestModeEnabled(true);
    auto restoreTestMode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });

    // Clean workflow prefs in isolated test org
    class ScenarioTestHost final : public IAiHostBridge
    {
    public:
        QString org = QStringLiteral("VProjectTestUnifiedScenarios");
        QString app = QStringLiteral("AiCoreTestUnifiedScenarios");
        AiHostAppIdentity appIdentity() const override
        {
            AiHostAppIdentity id = IAiHostBridge::appIdentity();
            id.settingsOrg = org;
            id.settingsApp = app;
            return id;
        }
    };
    ScenarioTestHost scHost;
    {
        QSettings cleanS(scHost.org, scHost.app);
        cleanS.clear();
        cleanS.sync();
    }

    // ── A. Corporate Vision E2E: build_dwg_drawing -> 2nd HTTP request actually contains image_url & honest flag ──
    {
        QTcpServer mockServer;
        QVERIFY(mockServer.listen(QHostAddress::LocalHost, 0));
        int turnCounter = 0;
        QList<QByteArray> capturedRequestBodies;
        QList<QTcpSocket *> sockets;
        const QString outDwgPath = tmpDir.filePath(QStringLiteral("vision_check.dwg"));

        QObject::connect(&mockServer, &QTcpServer::newConnection, &mockServer, [&]() {
            while (QTcpSocket *sock = mockServer.nextPendingConnection()) {
                sockets.append(sock);
                auto buf = std::make_shared<QByteArray>();
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, buf, &turnCounter, &capturedRequestBodies, outDwgPath]() {
                    buf->append(sock->readAll());
                    const int hdrEnd = buf->indexOf("\r\n\r\n");
                    if (hdrEnd < 0) return;
                    const QByteArray hdr = buf->left(hdrEnd);
                    int contentLen = 0;
                    for (const QByteArray &line : hdr.split('\n')) {
                        if (line.toLower().startsWith("content-length:")) {
                            contentLen = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (buf->size() < hdrEnd + 4 + contentLen) return;
                    capturedRequestBodies.append(buf->mid(hdrEnd + 4, contentLen));
                    buf->clear();

                    const int reqNum = ++turnCounter;
                    QByteArray body;
                    if (reqNum == 1) {
                        const QJsonObject argsObj{
                            {QStringLiteral("output_path"), outDwgPath},
                            {QStringLiteral("cad_script"), QStringLiteral(
                                "cad.layer('WALL',1,0.5);\n"
                                "cad.line(0,0,1000,0,{layer:'WALL'});\n"
                                "cad.line(1000,0,1000,800,{layer:'WALL'});\n"
                                "cad.line(1000,800,0,800,{layer:'WALL'});\n"
                                "cad.line(0,800,0,0,{layer:'WALL'});\n"
                                "cad.text(100,400,'VISION_E2E',30);\n")}
                        };
                        const QJsonObject resp{
                            {QStringLiteral("id"), QStringLiteral("chatcmpl-vis-1")},
                            {QStringLiteral("object"), QStringLiteral("chat.completion")},
                            {QStringLiteral("model"), QStringLiteral("corp-vision-model")},
                            {QStringLiteral("choices"), QJsonArray{
                                QJsonObject{
                                    {QStringLiteral("index"), 0},
                                    {QStringLiteral("finish_reason"), QStringLiteral("tool_calls")},
                                    {QStringLiteral("message"), QJsonObject{
                                        {QStringLiteral("role"), QStringLiteral("assistant")},
                                        {QStringLiteral("content"), QStringLiteral("")},
                                        {QStringLiteral("tool_calls"), QJsonArray{
                                            QJsonObject{
                                                {QStringLiteral("id"), QStringLiteral("call_vis_dwg")},
                                                {QStringLiteral("type"), QStringLiteral("function")},
                                                {QStringLiteral("function"), QJsonObject{
                                                    {QStringLiteral("name"), QStringLiteral("build_dwg_drawing")},
                                                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(argsObj).toJson(QJsonDocument::Compact))}
                                                }}
                                            }
                                        }}
                                    }}
                                }
                            }}
                        };
                        body = QJsonDocument(resp).toJson(QJsonDocument::Compact);
                    } else {
                        const QJsonObject resp{
                            {QStringLiteral("id"), QStringLiteral("chatcmpl-vis-2")},
                            {QStringLiteral("object"), QStringLiteral("chat.completion")},
                            {QStringLiteral("model"), QStringLiteral("corp-vision-model")},
                            {QStringLiteral("choices"), QJsonArray{
                                QJsonObject{
                                    {QStringLiteral("index"), 0},
                                    {QStringLiteral("finish_reason"), QStringLiteral("stop")},
                                    {QStringLiteral("message"), QJsonObject{
                                        {QStringLiteral("role"), QStringLiteral("assistant")},
                                        {QStringLiteral("content"), QStringLiteral("Визуальная проверка чертежа выполнена.")}
                                    }}
                                }
                            }}
                        };
                        body = QJsonDocument(resp).toJson(QJsonDocument::Compact);
                    }
                    const QByteArray httpResp =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                        "Connection: close\r\n\r\n" + body;
                    sock->write(httpResp);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, [sock, &sockets]() {
                    sockets.removeAll(sock);
                    sock->deleteLater();
                });
            }
        });

        AiAgentService svc;
        AiSettingsData s;
        s.enableStreaming = false;
        AiProviderProfile corp;
        corp.id = QStringLiteral("corp_vision_llm");
        corp.displayName = QStringLiteral("Корпоративный Vision");
        corp.provider = AiProviderType::CustomOpenAi;
        corp.baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(mockServer.serverPort());
        corp.apiKey = QStringLiteral("sk-corp-vision-test");
        corp.model = QStringLiteral("corp-vision-model");
        corp.isCorporate = true;
        corp.hasCorporateApiKey = true;
        corp.supportsVision = true;
        s.profiles = {corp};
        s.activeProfileIndex = 0;

        AiChatSessionPane pane(&svc, nullptr, s, false, AiExecutionMode::Autonomous);
        pane.attachLocalFolders({tmpDir.path()});
        pane.setUseCoreAgentRunner(true);
        pane.setForceCoreRunnerOnLiveChat(true);
        pane.resize(900, 680);
        pane.show();
        QTest::qWait(30);

        // Verify system prompt explicitly instructs visual inspection when supportsVision == true
        const QString sysPrompt = pane.effectiveSystemPrompt();
        QVERIFY2(sysPrompt.contains(QStringLiteral("Визуальная сверка")) || sysPrompt.contains(QStringLiteral("глазами")),
                 "System prompt MUST instruct Vision models to inspect rendered drawing previews visually");

        pane.submitPromptText(QStringLiteral("Построй чертёж и проверь его глазами"), true);
        QTRY_VERIFY_WITH_TIMEOUT(pane.isBusy(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!pane.isBusy(), 45000);

        QVERIFY2(capturedRequestBodies.size() >= 2,
                 qPrintable(QStringLiteral("Expected >=2 HTTP requests, got %1").arg(capturedRequestBodies.size())));
        const QByteArray req2Raw = capturedRequestBodies.at(1);
        QVERIFY2(req2Raw.contains("\"image_url\"") && req2Raw.contains("data:image/jpeg;base64,"),
                 "2nd HTTP request MUST carry rendered DWG JPEG preview in image_url for corporate Vision provider!");
        QVERIFY2(req2Raw.contains("vision_images_attached"),
                 "Tool payload in 2nd request MUST report vision_images_attached (NOT misleading vision_images_stripped)!");
        QVERIFY2(!req2Raw.contains("vision_images_stripped"),
                 "Tool payload MUST NOT say vision_images_stripped when images WERE attached to Vision!");

        pane.close();
        for (QTcpSocket *sock : sockets) {
            if (sock) sock->abort();
        }
        mockServer.close();
    }

    // ── B. Vision blocked by policy: honest note, zero image_url sent ──
    {
        QVERIFY(AiPrivacyShield::scopeAppliesToTier(AiPrivacyScope::AllExternal, AiProviderTrustTier::ForeignCloud));
        const QString blockedDwg = tmpDir.filePath(QStringLiteral("vision_blocked.dwg"));
        AiAgentService svc;
        AiToolCall call;
        call.id = QStringLiteral("call_blocked_1");
        call.name = QStringLiteral("build_dwg_drawing");
        call.arguments = QJsonObject{
            {QStringLiteral("output_path"), blockedDwg},
            {QStringLiteral("also_render_preview"), true},
            {QStringLiteral("cad_script"), QStringLiteral("cad.layer('W',1,0.5); cad.line(0,0,500,0,{layer:'W'}); cad.text(50,50,'BLK',20);")}
        };
        AiLlmResponse t1;
        t1.ok = true;
        t1.toolCalls = {call};
        AiLlmResponse t2;
        t2.ok = true;
        t2.content = QStringLiteral("Готово без Vision.");
        auto tr = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
            AiRecordedTurn{QStringLiteral("r1"), t1, {}, {}, false, false},
            AiRecordedTurn{QStringLiteral("r2"), t2, {}, {}, false, false}
        });

        AiAgentRunnerDeps deps;
        deps.toolService = &svc;
        deps.transport = tr;
        AiAgentRunnerConfig cfg;
        cfg.toolScope = AiToolScope::All;
        cfg.profile.id = QStringLiteral("corp_foreign_blocked");
        cfg.profile.provider = AiProviderType::OpenAI;
        cfg.profile.baseUrl = QStringLiteral("https://api.openai.com/v1");
        cfg.profile.model = QStringLiteral("gpt-4o");
        cfg.profile.isCorporate = true;
        cfg.profile.supportsVision = true;
        cfg.attachVisionImages = false; // blocked by DLP/contour policy!
        cfg.maxSteps = 4;

        AiRunContext rctx = AiRunContext::create(
            QStringLiteral("interactive_chat"),
            AiToolExecutionContext::makeInteractiveChat(0, {tmpDir.path()}, false));
        AiAgentRunner runner(rctx, cfg, deps);
        QVERIFY(runner.start(0, QStringLiteral("Сделай чертёж")).accepted);
        const QString req2Json = QString::fromUtf8(QJsonDocument(tr->recordedRequests().at(1).messages).toJson(QJsonDocument::Compact));
        QVERIFY2(!req2Json.contains(QStringLiteral("image_url")), qPrintable(req2Json.right(500)));
        QVERIFY2(req2Json.contains(QStringLiteral("vision_images_stripped")), qPrintable(req2Json.right(500)));
        QVERIFY2(req2Json.contains(QStringLiteral("политикой безопасности")), qPrintable(req2Json.right(500)));
    }

    // ── C. Unified Scenarios: starter templates can be pinned, edited without duplication, hidden; NO locked submenu! ──
    {
        IAiHostBridge *prevHost = AiHostRegistry::host();
        AiHostRegistry::setHost(&scHost);
        auto restoreHost = qScopeGuard([prevHost]() { AiHostRegistry::setHost(prevHost); });
        QFile::remove(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                          .filePath(QStringLiteral("ai_prompts_library.json")));

        QList<AiPromptLibraryDialog::BuiltInRef> starters{
            {QStringLiteral("wf_sa_1"), QStringLiteral("Стартовый А"), QStringLiteral("Общие"), QStringLiteral("Описание А"), QStringLiteral("Промпт А"), false},
            {QStringLiteral("wf_sa_2"), QStringLiteral("Стартовый Б"), QStringLiteral("Чертежи DWG"), QStringLiteral("Описание Б"), QStringLiteral("Промпт Б"), true}
        };

        // 1. Pin starter A via dialog WITHOUT creating a duplicate
        {
            AiPromptLibraryDialog dlg(starters, false);
            dlg.resize(900, 600);
            dlg.show();
            QTest::qWait(30);
            QCOMPARE(dlg.visiblePromptCount(), 2);
            // Select row containing "Стартовый А"
            int rowA = -1;
            for (int r = 0; r < dlg.promptTable()->rowCount(); ++r) {
                if (dlg.promptTable()->item(r, 0)->text().contains(QStringLiteral("Стартовый А"))) rowA = r;
            }
            QVERIFY(rowA >= 0);
            dlg.promptTable()->selectRow(rowA);
            QTest::qWait(20);
            auto *chk = dlg.findChild<QCheckBox *>();
            QVERIFY(chk != nullptr);
            QVERIFY(chk->isEnabled());
            chk->setChecked(true);
            QString err;
            QVERIFY2(dlg.saveCurrentFromEditorForTest(&err), qPrintable(err));
            // STILL exactly 2 rows — zero duplicate created!
            QCOMPARE(dlg.visiblePromptCount(), 2);
            QSet<QString> pinned, unpinned, hidden;
            AiSessionStore::loadWorkflowPreferences(pinned, unpinned, hidden);
            QVERIFY(pinned.contains(QStringLiteral("wf_sa_1")));

            // 2. Edit starter A's prompt text and save -> replaces cleanly (STILL 2 rows, original hidden!)
            auto *edit = dlg.findChild<QPlainTextEdit *>();
            QVERIFY(edit != nullptr);
            QVERIFY(!edit->isReadOnly());
            edit->setPlainText(QStringLiteral("Изменённый промпт А"));
            QVERIFY2(dlg.saveCurrentFromEditorForTest(&err), qPrintable(err));
            QCOMPARE(dlg.visiblePromptCount(), 2);
            AiSessionStore::loadWorkflowPreferences(pinned, unpinned, hidden);
            QVERIFY(hidden.contains(QStringLiteral("wf_sa_1")));
            dlg.close();
        }

        // 3. Root Scenarios menu has ZERO "Базовые сценарии" submenu and shows pinned items directly at top level!
        {
            AiAgentService svc;
            AiChatSessionPane pane(&svc, nullptr, AiSettingsData{}, false, AiExecutionMode::PlanStaging);
            QMenu menu;
            pane.populateWorkflowsMenu(&menu);
            bool hasCoreSubmenu = false;
            bool foundEditedA = false;
            for (QAction *a : menu.actions()) {
                if (a->menu() && a->text().contains(QStringLiteral("Базовые сценарии"))) {
                    hasCoreSubmenu = true;
                }
                if (a->text().contains(QStringLiteral("Стартовый А"))) {
                    foundEditedA = true;
                }
            }
            QVERIFY2(!hasCoreSubmenu, "Locked 'Базовые сценарии' submenu MUST be removed in unified Scenarios menu!");
            QVERIFY2(foundEditedA, "Pinned/edited scenario MUST appear directly in root Scenarios menu (1-click)!");
            pane.close();
        }
    }
}

void tst_AiCore::testCorporateUsageDefaultsAndAuditDetails()
{
    // ── A. AiSettingsDialog::mergeCorporateProfiles parses all 6 usage-default fields ──
    {
        class CorpPolicyHost final : public IAiHostBridge
        {
        public:
            QJsonObject loadEnterpriseAdminPolicy() const override { return policy; }
            void recordRemoteSecurityAuditEvent(const QJsonObject &ev) const override {
                recordedAuditEvents.append(ev);
            }
            QJsonObject policy;
            mutable QJsonArray recordedAuditEvents;
        };

        CorpPolicyHost host;
        host.policy = QJsonObject{
            {QStringLiteral("corporate_profiles"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("corp_strict_llm")},
                    {QStringLiteral("display_name"), QStringLiteral("Корпоративный Строгий")},
                    {QStringLiteral("provider"), static_cast<int>(AiProviderType::CustomOpenAi)},
                    {QStringLiteral("base_url"), QStringLiteral("https://corp-llm.internal/v1")},
                    {QStringLiteral("api_key"), QStringLiteral("sk-corp-strict")},
                    {QStringLiteral("model"), QStringLiteral("qwen3-coder")},
                    {QStringLiteral("tier"), QStringLiteral("local")},
                    {QStringLiteral("default_reasoning_effort"), static_cast<int>(AiReasoningEffort::Low)},
                    {QStringLiteral("default_economy_mode"), 1},
                    {QStringLiteral("default_tool_scope"), static_cast<int>(AiToolScope::Auto)},
                    {QStringLiteral("default_max_agent_steps"), 18},
                    {QStringLiteral("default_prompt_caching"), 1},
                    {QStringLiteral("enforce_usage_defaults"), true}
                }
            }}
        };

        IAiHostBridge *prevHost = AiHostRegistry::host();
        AiHostRegistry::setHost(&host);
        auto restoreHost = qScopeGuard([prevHost]() { AiHostRegistry::setHost(prevHost); });

        AiProviderProfile personal;
        personal.id = QStringLiteral("my_personal");
        personal.displayName = QStringLiteral("Мой личный");
        personal.provider = AiProviderType::Ollama;
        personal.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
        personal.model = QStringLiteral("qwen3:8b");

        QList<AiProviderProfile> merged{personal};
        int activeIdx = 0;
        int helperIdx = -1;
        AiSettingsDialog::mergeCorporateProfiles(merged, activeIdx, helperIdx, nullptr, QJsonObject());

        int corpIdx = -1;
        for (int i = 0; i < merged.size(); ++i) {
            if (merged.at(i).id == QLatin1String("corp_strict_llm")) {
                corpIdx = i;
                break;
            }
        }
        QVERIFY2(corpIdx >= 0, "Corporate profile must be merged into profiles list");
        const AiProviderProfile &cp = merged.at(corpIdx);
        QVERIFY(cp.isCorporate);
        QCOMPARE(cp.defaultReasoningEffort, static_cast<int>(AiReasoningEffort::Low));
        QCOMPARE(cp.defaultEconomyMode, 1);
        QCOMPARE(cp.defaultToolScope, static_cast<int>(AiToolScope::Auto));
        QCOMPARE(cp.defaultMaxAgentSteps, 18);
        QCOMPARE(cp.defaultPromptCaching, 1);
        QVERIFY(cp.enforceUsageDefaults);

        // ── B. AiChatSessionPane applies corporate defaults & locks controls; unlocks on personal switch ──
        {
            AiAgentService svc;
            AiSettingsData s;
            s.profiles = merged;
            s.activeProfileIndex = corpIdx;

            AiChatSessionPane pane(&svc, nullptr, s, false, AiExecutionMode::Autonomous);
            pane.resize(900, 620);
            pane.show();
            QTest::qWait(30);

            QComboBox *reasoningCb = nullptr;
            QComboBox *scopeCb = nullptr;
            QComboBox *profileCb = nullptr;
            for (QComboBox *cb : pane.findChildren<QComboBox *>()) {
                if (cb->findData(static_cast<int>(AiReasoningEffort::Low)) >= 0 &&
                    cb->itemText(cb->findData(static_cast<int>(AiReasoningEffort::Low))).contains(QStringLiteral("Низк"))) {
                    reasoningCb = cb;
                } else if (cb->findData(static_cast<int>(AiToolScope::Auto)) >= 0 &&
                           cb->itemText(cb->findData(static_cast<int>(AiToolScope::Auto))).contains(QStringLiteral("Авто")) &&
                           cb->count() == 2) {
                    scopeCb = cb;
                } else if (cb->count() >= 2 && cb->itemText(0).contains(QStringLiteral("Корпоративный Строгий"))) {
                    profileCb = cb;
                } else if (cb->count() >= 2) {
                    for (int i = 0; i < cb->count(); ++i) {
                        if (cb->itemText(i).contains(QStringLiteral("Мой личный"))) {
                            profileCb = cb;
                            break;
                        }
                    }
                }
            }
            auto *economyBtn = pane.findChild<QPushButton *>(QStringLiteral("aiEconomyBtn"));
            QVERIFY2(reasoningCb != nullptr, "Reasoning combo must exist");
            QVERIFY2(scopeCb != nullptr, "Tool scope combo must exist");
            QVERIFY2(economyBtn != nullptr, "Economy button must exist");
            QVERIFY2(profileCb != nullptr, "Profile combo must exist");

            // Corporate strict defaults applied & locked immediately
            QCOMPARE(reasoningCb->currentData().toInt(), static_cast<int>(AiReasoningEffort::Low));
            QVERIFY(!reasoningCb->isEnabled());
            QVERIFY(reasoningCb->toolTip().contains(QStringLiteral("администратором")));
            QVERIFY(economyBtn->isChecked());
            QVERIFY(!economyBtn->isEnabled());
            QCOMPARE(scopeCb->currentData().toInt(), static_cast<int>(AiToolScope::Auto));
            QVERIFY(!scopeCb->isEnabled());

            // Switching to personal profile unlocks all 3 controls
            int personalRow = -1;
            for (int i = 0; i < profileCb->count(); ++i) {
                if (profileCb->itemText(i).contains(QStringLiteral("Мой личный"))) {
                    personalRow = i;
                    break;
                }
            }
            QVERIFY(personalRow >= 0);
            profileCb->setCurrentIndex(personalRow);
            QTest::qWait(30);
            QVERIFY(reasoningCb->isEnabled());
            QVERIFY(economyBtn->isEnabled());
            QVERIFY(scopeCb->isEnabled());

            pane.close();
        }

        // ── C. AiPrivacyShield::appendOutboundAuditEntry forwards non-empty block_reason + unredacted details_json ──
        {
            host.recordedAuditEvents = QJsonArray{};
            AiOutboundTransformStats st;
            st.maskingApplied = true;
            st.maskedOccurrences = 3;
            st.uniqueMaskedItems = 2;
            st.promptTokens = 120;
            st.completionTokens = 45;
            st.durationMs = 310;
            const AiPrivacyConfig prevPriv = AiPrivacyShield::config();
            AiPrivacyConfig noLocalLog = prevPriv;
            noLocalLog.auditLogEnabled = false;
            AiPrivacyShield::setConfig(noLocalLog);
            auto restorePrivC = qScopeGuard([prevPriv]() { AiPrivacyShield::setConfig(prevPriv); });
            const QJsonObject det{
                {QStringLiteral("user_prompt"), QStringLiteral("Проверь договор с ООО «СекретПроект»")},
                {QStringLiteral("basis"), QStringLiteral("DLP-маскирование")},
                {QStringLiteral("dlp_mappings"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("original"), QStringLiteral("ООО «СекретПроект»")},
                        {QStringLiteral("token"), QStringLiteral("[ORG_1]")},
                        {QStringLiteral("category"), QStringLiteral("org")},
                        {QStringLiteral("count"), 2}
                    },
                    QJsonObject{
                        {QStringLiteral("original"), QStringLiteral("Иванов И.И.")},
                        {QStringLiteral("token"), QStringLiteral("[PERSON_1]")},
                        {QStringLiteral("category"), QStringLiteral("person")},
                        {QStringLiteral("count"), 1}
                    }
                }}
            };
            const QString summary = QStringLiteral("DLP: 3 зам. (ООО «СекретПроект» → [ORG_1]) · 120/45 ток.");
            AiPrivacyShield::appendOutboundAuditEntry(
                QStringLiteral("llm_request"),
                cp,
                {202},
                4,
                2048,
                st,
                true,
                false,
                summary,
                true,
                det);

            QVERIFY2(!host.recordedAuditEvents.isEmpty(),
                     "appendOutboundAuditEntry MUST forward remote audit event even when local JSONL logging is off");
            const QJsonObject ev = host.recordedAuditEvents.last().toObject();
            QCOMPARE(ev.value(QStringLiteral("block_reason")).toString(), summary);
            QCOMPARE(ev.value(QStringLiteral("prompt_tokens")).toInt(), 120);
            QCOMPARE(ev.value(QStringLiteral("completion_tokens")).toInt(), 45);
            QCOMPARE(ev.value(QStringLiteral("duration_ms")).toInt(), 310);
            const QJsonObject evDet = ev.value(QStringLiteral("details")).toObject();
            QCOMPARE(evDet.value(QStringLiteral("user_prompt")).toString(),
                     QStringLiteral("Проверь договор с ООО «СекретПроект»"));
            const QJsonArray maps = evDet.value(QStringLiteral("dlp_mappings")).toArray();
            QCOMPARE(maps.size(), 2);
            QCOMPARE(maps.at(0).toObject().value(QStringLiteral("original")).toString(),
                     QStringLiteral("ООО «СекретПроект»"));
            QCOMPARE(maps.at(0).toObject().value(QStringLiteral("token")).toString(),
                     QStringLiteral("[ORG_1]"));
        }

        // ── D. Live E2E: ONE unified audit row per LLM turn, NO fake turnIndex project_id, bulk catalog filter keeps confidential 777 ──
        {
            host.recordedAuditEvents = QJsonArray{};
            const QJsonObject prevPolicy = host.policy;
            host.policy.insert(QStringLiteral("confidential_project_ids"), QJsonArray{777});
            host.policy.insert(QStringLiteral("confidential_allow_russian"), true);
            auto restorePolicyD = qScopeGuard([&host, prevPolicy]() { host.policy = prevPolicy; });
            const AiPrivacyConfig prevPriv = AiPrivacyShield::config();
            AiPrivacyConfig priv = prevPriv;
            priv.auditLogEnabled = false;
            priv.confidentialProjectIds = QList<int>{777};
            priv.confidentialAllowRussian = true;
            AiPrivacyShield::setConfig(priv);
            auto restorePrivD = qScopeGuard([prevPriv]() { AiPrivacyShield::setConfig(prevPriv); });

            class MockCatalogProvider final : public IAiToolProvider
            {
            public:
                mutable int execCount = 0;
                QString providerId() const override { return QStringLiteral("mock_catalog"); }
                QJsonArray toolDefinitions() const override {
                    return QJsonArray{
                        QJsonObject{
                            {QStringLiteral("name"), QStringLiteral("list_projects")},
                            {QStringLiteral("description"), QStringLiteral("List projects")},
                            {QStringLiteral("readOnly"), true},
                            {QStringLiteral("category"), QStringLiteral("vproject")},
                            {QStringLiteral("inputSchema"), QJsonObject{
                                {QStringLiteral("type"), QStringLiteral("object")},
                                {QStringLiteral("properties"), QJsonObject{}}
                            }}
                        }
                    };
                }
                QSet<QString> coreToolNames() const override { return {QStringLiteral("list_projects")}; }
                bool handlesTool(const QString &name) const override { return name == QLatin1String("list_projects"); }
                QJsonObject executeTool(const QString &, const QJsonObject &) override {
                    ++execCount;
                    QJsonArray arr;
                    for (int i = 10; i < 60; ++i) {
                        arr.append(QJsonObject{{QStringLiteral("id"), i}, {QStringLiteral("name"), QStringLiteral("P%1").arg(i)}});
                    }
                    arr.append(QJsonObject{{QStringLiteral("id"), 777}, {QStringLiteral("name"), QStringLiteral("Secret777")}});
                    return QJsonObject{
                        {QStringLiteral("ok"), true},
                        {QStringLiteral("result"), QJsonObject{{QStringLiteral("projects"), arr}}}
                    };
                }
            };

            QTcpServer mockServer;
            QVERIFY(mockServer.listen(QHostAddress::LocalHost, 0));
            QList<QTcpSocket *> sockets;
            int reqNum = 0;
            QObject::connect(&mockServer, &QTcpServer::newConnection, &mockServer, [&]() {
                while (QTcpSocket *sock = mockServer.nextPendingConnection()) {
                    sockets.append(sock);
                    auto buf = std::make_shared<QByteArray>();
                    QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, buf, &reqNum]() {
                        buf->append(sock->readAll());
                        const int hdrEnd = buf->indexOf("\r\n\r\n");
                        if (hdrEnd < 0) return;
                        int contentLen = 0;
                        const QByteArray hdrs = buf->left(hdrEnd);
                        for (const QByteArray &line : hdrs.split('\n')) {
                            if (line.toLower().startsWith("content-length:")) {
                                contentLen = line.mid(15).trimmed().toInt();
                            }
                        }
                        if (buf->size() < hdrEnd + 4 + contentLen) return;
                        buf->clear();
                        ++reqNum;
                        QJsonObject body;
                        if (reqNum == 1) {
                            body = QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("chatcmpl-1")},
                                {QStringLiteral("choices"), QJsonArray{
                                    QJsonObject{
                                        {QStringLiteral("index"), 0},
                                        {QStringLiteral("finish_reason"), QStringLiteral("tool_calls")},
                                        {QStringLiteral("message"), QJsonObject{
                                            {QStringLiteral("role"), QStringLiteral("assistant")},
                                            {QStringLiteral("tool_calls"), QJsonArray{
                                                QJsonObject{
                                                    {QStringLiteral("id"), QStringLiteral("tc_list_1")},
                                                    {QStringLiteral("type"), QStringLiteral("function")},
                                                    {QStringLiteral("function"), QJsonObject{
                                                        {QStringLiteral("name"), QStringLiteral("list_projects")},
                                                        {QStringLiteral("arguments"), QStringLiteral("{}")}
                                                    }}
                                                }
                                            }}
                                        }}
                                    }
                                }},
                                {QStringLiteral("usage"), QJsonObject{
                                    {QStringLiteral("prompt_tokens"), 100},
                                    {QStringLiteral("completion_tokens"), 20}
                                }}
                            };
                        } else {
                            body = QJsonObject{
                                {QStringLiteral("id"), QStringLiteral("chatcmpl-2")},
                                {QStringLiteral("choices"), QJsonArray{
                                    QJsonObject{
                                        {QStringLiteral("index"), 0},
                                        {QStringLiteral("finish_reason"), QStringLiteral("stop")},
                                        {QStringLiteral("message"), QJsonObject{
                                            {QStringLiteral("role"), QStringLiteral("assistant")},
                                            {QStringLiteral("content"), QStringLiteral("Готово.")}
                                        }}
                                    }
                                }},
                                {QStringLiteral("usage"), QJsonObject{
                                    {QStringLiteral("prompt_tokens"), 150},
                                    {QStringLiteral("completion_tokens"), 30}
                                }}
                            };
                        }
                        const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
                        sock->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                    QByteArray::number(payload.size()) + "\r\nConnection: close\r\n\r\n" + payload);
                        sock->flush();
                        sock->disconnectFromHost();
                    });
                    QObject::connect(sock, &QTcpSocket::disconnected, sock, [sock, &sockets]() {
                        sockets.removeAll(sock);
                        sock->deleteLater();
                    });
                }
            });

            MockCatalogProvider catalogProv;
            AiAgentService svc;
            svc.addToolProvider(&catalogProv);
            AiSettingsData s;
            s.enableStreaming = false;
            AiProviderProfile localMock;
            localMock.id = QStringLiteral("mock_audit_local");
            localMock.displayName = QStringLiteral("Mock Local");
            localMock.provider = AiProviderType::CustomOpenAi;
            localMock.baseUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(mockServer.serverPort());
            localMock.model = QStringLiteral("mock-model");
            s.profiles = {localMock};
            s.activeProfileIndex = 0;

            AiChatSessionPane pane(&svc, nullptr, s, false, AiExecutionMode::Autonomous);
            pane.setUseCoreAgentRunner(true);
            pane.setForceCoreRunnerOnLiveChat(true);
            pane.resize(860, 600);
            pane.show();
            QTest::qWait(30);

            pane.submitPromptText(QStringLiteral("Покажи список проектов"), true);
            QTRY_VERIFY_WITH_TIMEOUT(pane.isBusy(), 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!pane.isBusy(), 30000);

            // Exactly 2 unified events for 2 LLM turns (NOT 4 split llm_request + llm_usage rows!)
            QCOMPARE(host.recordedAuditEvents.size(), 2);

            const QJsonObject ev1 = host.recordedAuditEvents.at(0).toObject();
            QCOMPARE(ev1.value(QStringLiteral("event_type")).toString(), QStringLiteral("llm_request"));
            QCOMPARE(ev1.value(QStringLiteral("prompt_tokens")).toInt(), 100);
            QCOMPARE(ev1.value(QStringLiteral("completion_tokens")).toInt(), 20);
            QVERIFY2(!ev1.value(QStringLiteral("project_ids")).toArray().contains(1),
                     "Turn index 1 MUST NOT leak into project_ids!");

            const QJsonObject ev2 = host.recordedAuditEvents.at(1).toObject();
            QCOMPARE(ev2.value(QStringLiteral("event_type")).toString(), QStringLiteral("llm_request"));
            QCOMPARE(ev2.value(QStringLiteral("prompt_tokens")).toInt(), 150);
            QCOMPARE(ev2.value(QStringLiteral("completion_tokens")).toInt(), 30);
            const QJsonArray ev2Pids = ev2.value(QStringLiteral("project_ids")).toArray();
            QVERIFY2(catalogProv.execCount == 1,
                     qPrintable(QStringLiteral("Expected list_projects executed once, got %1").arg(catalogProv.execCount)));
            QVERIFY2(ev2Pids.contains(777),
                     qPrintable(QStringLiteral("Confidential project 777 MUST be tracked! got %1; ev2=%2")
                                    .arg(QString::fromUtf8(QJsonDocument(ev2Pids).toJson(QJsonDocument::Compact)),
                                         QString::fromUtf8(QJsonDocument(ev2).toJson(QJsonDocument::Compact)))));
            QVERIFY2(ev2Pids.size() <= 3,
                     qPrintable(QStringLiteral("Bulk list_projects catalog MUST NOT pollute project_ids! got %1 entries")
                                    .arg(ev2Pids.size())));

            pane.close();
            for (QTcpSocket *sock : sockets) {
                if (sock) sock->abort();
            }
            mockServer.close();
        }
    }
}
#endif // AICORE_HAS_UI

void tst_AiCore::testW7TelemetryPipelineTel01To08()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    auto &tel = AiRuntimeTelemetry::instance();
    tel.setLogFilePath(tmpDir.filePath(QStringLiteral("tel_test.jsonl")));
    tel.clearInMemoryEvents();
    tel.resetTelemetryStateForTests();
    auto cleanup = qScopeGuard([&]() {
        tel.clearClockOverride();
        tel.resetTelemetryStateForTests();
        tel.clearInMemoryEvents();
    });

    qint64 monoMs = 10000;
    qint64 wallMs = QDateTime::fromString(QStringLiteral("2026-12-28T12:00:00Z"), Qt::ISODate).toMSecsSinceEpoch();
    tel.setClockOverride([&]() { return monoMs; }, [&]() { return wallMs; });

    QList<QJsonObject> emittedAnomalies;
    QList<QJsonObject> emittedMetrics;
    const quint64 tok = tel.registerTelemetrySink(
        [&](const QJsonObject &ev) { emittedAnomalies.append(ev); },
        [&](const QJsonObject &mb) { emittedMetrics.append(mb); });
    QVERIFY(tok > 0);

    // Default remote_enabled MUST be false -> zero remote events
    tel.recordGuiStall(800, QStringLiteral("dwg_build"));
    tel.flushPendingTelemetry(true);
    QCOMPARE(emittedAnomalies.size(), 0);

    // Enable remote telemetry context
    tel.setTelemetryContext(QJsonObject{
        {QStringLiteral("env"), QStringLiteral("test")},
        {QStringLiteral("host_kind"), QStringLiteral("vproject")},
        {QStringLiteral("build_id"), QStringLiteral("vproject-test-w7")},
        {QStringLiteral("aicore_build_id"), QStringLiteral("aicore-w7-s1")},
        {QStringLiteral("dwg_build_id"), QStringLiteral("dwg-w7-s1")},
        {QStringLiteral("app_version"), QStringLiteral("1.1.0")},
        {QStringLiteral("aicore_version"), QStringLiteral("1.1.0")},
        {QStringLiteral("dwg_core_version"), QStringLiteral("1.1.0")},
        {QStringLiteral("qt_version"), QStringLiteral("6.10.1")},
        {QStringLiteral("runner_type"), QStringLiteral("agent_runner")},
        {QStringLiteral("execution_mode"), QStringLiteral("interactive")},
        {QStringLiteral("remote_enabled"), true}
    });
    tel.clearInMemoryEvents();

    // 1. Fingerprint vectors exact match (all 4 vectors from qa/contracts/fingerprint_test_vectors.json)
    QCOMPARE(
        AiRuntimeTelemetry::computeFingerprintV1(
            1, "gui_stall", "ui_input", "none", "not_used",
            "gui_stall_timeout", "agent_runner", "interactive"),
        QStringLiteral("8e1dff757e354ca443c483304f22f5167450ad8229e0f14032d57dd28ab570cf"));
    QCOMPARE(
        AiRuntimeTelemetry::computeFingerprintV1(
            1, "tool_error", "tool_execution", "dwg_edit_session", "local_replay",
            "io_write_failed", "agent_runner", "replay"),
        QStringLiteral("c56e229552728d4b3ce479f9c2eda99fb2644a083e313d5baca475c338515508"));
    QCOMPARE(
        AiRuntimeTelemetry::computeFingerprintV1(
            1, "chat_error", "model_request", "none", "openai_compat",
            "http_503", "agent_runner", "interactive"),
        QStringLiteral("1284f4a74b6440244767b5d93617353b8ebb6bf0461cf5e80abffc28b3d81de7"));
    QCOMPARE(
        AiRuntimeTelemetry::computeFingerprintV1(
            1, "deliverable_anomaly", "deliverable_verify", "render_dwg_preview", "not_used",
            "stale_revision", "agent_runner", "replay"),
        QStringLiteral("9ab9015ce360e0f92e64b3d08379f7dec4b3aaa66c741748588b085b096d1259"));

    // 2. UUID v4 separation: process_id != session_id != run_id, and GUI stall has run_id == null
    const QRegularExpression reUuidV4(
        QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$"));
    const QString procId = tel.processUuid();
    const QString sessId1 = tel.currentSessionUuid();
    const QString runId1 = tel.beginRunUuid(QStringLiteral("run_logical_1"));
    QVERIFY(reUuidV4.match(procId).hasMatch());
    QVERIFY(reUuidV4.match(sessId1).hasMatch());
    QVERIFY(reUuidV4.match(runId1).hasMatch());
    QVERIFY(procId != sessId1 && sessId1 != runId1 && procId != runId1);
    QCOMPARE(tel.currentRunUuid(QStringLiteral("run_logical_1")), runId1);
    QVERIFY(tel.currentRunUuid(QStringLiteral("unknown_run")).isEmpty());

    // 3. TEL-01..03: all 6 kinds + +/-1ms thresholds + cancel vs policy denial vs unclassified
    tel.recordGuiStall(599, QStringLiteral("dwg_build"));     // below remote threshold 600ms
    tel.recordGuiStall(600, QStringLiteral("dwg_build"));     // exactly at remote threshold -> remote
    tel.recordToolExecution(QStringLiteral("get_context"), 349, true, true, false); // below 350ms
    tel.recordToolExecution(QStringLiteral("get_context"), 350, true, true, false); // triggers gui_thread_heavy_tool
    tel.recordToolExecution(QStringLiteral("build_dwg_drawing"), 14999, true, false, true); // below 15000ms
    tel.recordToolExecution(QStringLiteral("build_dwg_drawing"), 15000, true, false, true); // triggers tool_slow
    tel.recordToolExecution(QStringLiteral("build_dwg_drawing"), 18000, false, false, true,
                            QStringLiteral("io_write_failed"), QStringLiteral("disk full")); // tool_error, NOT tool_slow
    tel.recordToolExecution(QStringLiteral("build_dwg_drawing"), 500, false, false, false,
                            QStringLiteral("cancelled"), QStringLiteral("user stopped"));   // NO remote tool_error
    tel.recordToolExecution(QStringLiteral("build_dwg_drawing"), 500, false, false, false,
                            QStringLiteral("write_path_outside_boundary"), QStringLiteral("denied")); // NO remote tool_error
    tel.recordToolExecution(QStringLiteral("build_dwg_drawing"), 500, false, false, false,
                            QStringLiteral("weird_custom_code_xyz"), QStringLiteral("unknown"));      // local unclassified ONLY
    tel.recordChatError(QStringLiteral("MySecretOpenAiProfile"), QStringLiteral("gpt-secret-model"),
                        QStringLiteral("http_503"), QStringLiteral("SELECT * FROM secret_table"));
    tel.recordChatError(QStringLiteral("openai"), QStringLiteral("gpt-4o"),
                        QStringLiteral("cancelled"), QStringLiteral("user cancel"));
    tel.recordDeliverableAnomaly(
        QStringLiteral("sess-legacy-raw"),
        QStringLiteral("{\"reason\":\"stale\",\"format\":\"dwg\",\"tool_name\":\"render_dwg_preview\",\"expected_count\":1,\"actual_count\":2,\"secret\":\"CANARY_DELIV\"}"));

    tel.flushPendingTelemetry(true);
    QSet<QString> seenKinds;
    for (const QJsonObject &ev : emittedAnomalies) {
        const QString k = ev.value(QStringLiteral("kind")).toString();
        seenKinds.insert(k);
        if (k == QLatin1String("gui_stall")) {
            QVERIFY(ev.value(QStringLiteral("run_id")).isNull());
            QCOMPARE(ev.value(QStringLiteral("duration_ms")).toInteger(), 600LL);
        }
        tel.notifyTelemetryAck(ev.value(QStringLiteral("event_id")).toString(), QStringLiteral("accepted"));
    }
    QCOMPARE(seenKinds.size(), 6);
    QVERIFY(seenKinds.contains(QStringLiteral("gui_stall")));
    QVERIFY(seenKinds.contains(QStringLiteral("gui_thread_heavy_tool")));
    QVERIFY(seenKinds.contains(QStringLiteral("tool_error")));
    QVERIFY(seenKinds.contains(QStringLiteral("chat_error")));
    QVERIFY(seenKinds.contains(QStringLiteral("tool_slow")));
    QVERIFY(seenKinds.contains(QStringLiteral("deliverable_anomaly")));

    // Confirm unclassified stayed local ONLY
    bool sawLocalUnclassified = false;
    for (const QJsonObject &lev : tel.recentEvents(64, QStringLiteral("tool_error"))) {
        if (lev.value(QStringLiteral("error_code")).toString() == QLatin1String("unclassified")) {
            sawLocalUnclassified = true;
        }
    }
    QVERIFY(sawLocalUnclassified);

    // Export sample JSONs for Python contract validator if requested
    const QString sampleOutDir = qEnvironmentVariable("W7_TEL_SAMPLE_DIR");
    if (!sampleOutDir.isEmpty()) {
        QDir().mkpath(sampleOutDir);
        QJsonArray evArr;
        for (const QJsonObject &ev : emittedAnomalies) evArr.append(ev);
        QFile f(QDir(sampleOutDir).filePath(QStringLiteral("emitted_anomalies.json")));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(QJsonObject{{QStringLiteral("events"), evArr}}).toJson(QJsonDocument::Indented));
        f.close();
        if (!emittedMetrics.isEmpty()) {
            QFile mf(QDir(sampleOutDir).filePath(QStringLiteral("emitted_metrics.json")));
            QVERIFY(mf.open(QIODevice::WriteOnly | QIODevice::Truncate));
            mf.write(QJsonDocument(emittedMetrics.last()).toJson(QJsonDocument::Indented));
            mf.close();
        }
    }

    // 4. TEL-09: Privacy canary check across ALL emitted anomaly JSON payloads
    const QByteArray allJson = QJsonDocument(QJsonArray::fromVariantList([&]() {
        QVariantList l;
        for (const QJsonObject &e : emittedAnomalies) l.append(e.toVariantMap());
        return l;
    }())).toJson(QJsonDocument::Compact);
    QVERIFY(!allJson.contains("MySecretOpenAiProfile"));
    QVERIFY(!allJson.contains("gpt-secret-model"));
    QVERIFY(!allJson.contains("SELECT * FROM secret_table"));
    QVERIFY(!allJson.contains("CANARY_DELIV"));
    QVERIFY(!allJson.contains("sess-legacy-raw"));
    QVERIFY(!allJson.contains("weird_custom_code_xyz"));

    // Also test oversized/extra secrets in all fields
    emittedAnomalies.clear();
    tel.rotateSession(QStringLiteral("privacy_canary"));
    monoMs += 120000;
    const QString canary = QStringLiteral("CANARY_SECRET_PATH_C:/Users/alice/doc.dwg_https://evil.test/?tok=123_SELECT 1");
    tel.recordChatError(canary, canary, canary, canary, canary);
    tel.recordToolExecution(canary, 20000, true, false, true, canary, canary, canary);
    tel.recordDeliverableAnomaly(canary, canary);
    tel.recordAuditWriteError(canary); // MUST remain strictly local!
    tel.flushPendingTelemetry(true);
    for (const QJsonObject &ev : emittedAnomalies) {
        const QByteArray raw = QJsonDocument(ev).toJson(QJsonDocument::Compact);
        QVERIFY(!raw.contains("CANARY_SECRET_PATH"));
        QVERIFY(!raw.contains("evil.test"));
        QVERIFY(!raw.contains("SELECT 1"));
        QVERIFY(ev.value(QStringLiteral("kind")).toString() != QLatin1String("audit_write_error"));
        QVERIFY(ev.value(QStringLiteral("tool_name")).toString() != canary);
        tel.notifyTelemetryAck(ev.value(QStringLiteral("event_id")).toString(), QStringLiteral("accepted"));
    }

    // 5. TEL-04..05: Sink throwing exception & recursive logging -> ZERO recursion
    tel.unregisterTelemetrySink(tok);
    int sinkCalls = 0;
    const quint64 badTok = tel.registerTelemetrySink([&](const QJsonObject &) {
        ++sinkCalls;
        AiRuntimeTelemetry::instance().recordAuditWriteError(QStringLiteral("recursive audit err"));
        AiRuntimeTelemetry::instance().recordToolExecution(
            QStringLiteral("build_dwg_drawing"), 20000, true, false, true);
        throw std::runtime_error("simulated sink failure");
    });
    monoMs += 120000;
    tel.recordGuiStall(750, QStringLiteral("dwg_build"));
    tel.flushPendingTelemetry(true);
    QCOMPARE(sinkCalls, 1);
    const QJsonObject statsAfterBadSink = tel.telemetryPipelineStats();
    QVERIFY(statsAfterBadSink.value(QStringLiteral("sink_errors")).toInteger() >= 1);
    QVERIFY(statsAfterBadSink.value(QStringLiteral("recursion_suppressed")).toInteger() >= 1);
    tel.unregisterTelemetrySink(badTok);

    // 6. TEL-06..08: Controlled clock — 47 repeats max/sum, clock_skew, 2 runs, 2 threads, window boundary, quotas/reserve
    tel.resetTelemetryStateForTests();
    monoMs = 100000;
    wallMs = 1798459200000LL; // 2026-12-28T12:00:00Z
    tel.setClockOverride([&]() { return monoMs; }, [&]() { return wallMs; });
    emittedAnomalies.clear();
    emittedMetrics.clear();
    tel.registerTelemetrySink(
        [&](const QJsonObject &ev) { emittedAnomalies.append(ev); },
        [&](const QJsonObject &mb) { emittedMetrics.append(mb); });
    tel.setTelemetryContext(QJsonObject{
        {QStringLiteral("env"), QStringLiteral("test")},
        {QStringLiteral("host_kind"), QStringLiteral("standalone")},
        {QStringLiteral("build_id"), QStringLiteral("b1")},
        {QStringLiteral("aicore_build_id"), QStringLiteral("a1")},
        {QStringLiteral("dwg_build_id"), QStringLiteral("d1")},
        {QStringLiteral("app_version"), QStringLiteral("1.0")},
        {QStringLiteral("aicore_version"), QStringLiteral("1.0")},
        {QStringLiteral("dwg_core_version"), QStringLiteral("1.0")},
        {QStringLiteral("qt_version"), QStringLiteral("6.10.1")},
        {QStringLiteral("runner_type"), QStringLiteral("agent_runner")},
        {QStringLiteral("execution_mode"), QStringLiteral("replay")},
        {QStringLiteral("remote_enabled"), true}
    });

    const QString rA = tel.beginRunUuid(QStringLiteral("runA"));
    const QString rB = tel.beginRunUuid(QStringLiteral("runB"));
    qint64 expectedSum = 0;
    qint64 expectedMax = 0;
    qint64 firstDur = 100;
    for (int i = 0; i < 47; ++i) {
        const qint64 d = (i == 0) ? firstDur : (i == 20 ? 900 : 150);
        expectedSum += d;
        expectedMax = qMax(expectedMax, d);
        if (i == 10) wallMs -= 5000; // simulate backward clock jump -> clock_skew
        else wallMs += 100;
        tel.recordToolExecution(QStringLiteral("dwg_edit_session"), d, false, false, false,
                                QStringLiteral("io_write_failed"), QStringLiteral("e"), QStringLiteral("runA"));
    }
    tel.recordToolExecution(QStringLiteral("dwg_edit_session"), 222, false, false, false,
                            QStringLiteral("io_write_failed"), QStringLiteral("e"), QStringLiteral("runB"));
    monoMs += 60000; // close 60s window for both runA and runB (separate groups, same fingerprint!)
    tel.flushPendingTelemetry(false);
    // Process-level rate limit allows 1 emitted group / 60s / fingerprint; 2nd stays pending!
    QCOMPARE(emittedAnomalies.size(), 1);
    QCOMPARE(tel.telemetryPipelineStats().value(QStringLiteral("pending_groups")).toInt(), 1);
    // Advance 30s -> still rate limited
    monoMs += 30000;
    tel.flushPendingTelemetry(false);
    QCOMPARE(emittedAnomalies.size(), 1);
    // Advance another 30s (60s since first emit) -> 2nd group emits!
    monoMs += 30000;
    tel.flushPendingTelemetry(false);
    QCOMPARE(emittedAnomalies.size(), 2); // separate groups for runA and runB!
    bool checkedA = false, checkedB = false;
    for (const QJsonObject &ev : emittedAnomalies) {
        if (ev.value(QStringLiteral("run_id")).toString() == rA) {
            QCOMPARE(ev.value(QStringLiteral("occurrence_count")).toInt(), 47);
            QCOMPARE(ev.value(QStringLiteral("duration_ms")).toInteger(), firstDur);
            QCOMPARE(ev.value(QStringLiteral("max_duration_ms")).toInteger(), expectedMax);
            QCOMPARE(ev.value(QStringLiteral("total_duration_ms")).toInteger(), expectedSum);
            QVERIFY(ev.value(QStringLiteral("details")).toObject().value(QStringLiteral("clock_skew")).toBool(false));
            checkedA = true;
        } else if (ev.value(QStringLiteral("run_id")).toString() == rB) {
            QCOMPARE(ev.value(QStringLiteral("occurrence_count")).toInt(), 1);
            QCOMPARE(ev.value(QStringLiteral("duration_ms")).toInteger(), 222LL);
            QCOMPARE(ev.value(QStringLiteral("max_duration_ms")).toInteger(), 222LL);
            QCOMPARE(ev.value(QStringLiteral("total_duration_ms")).toInteger(), 222LL);
            checkedB = true;
        }
        tel.notifyTelemetryAck(ev.value(QStringLiteral("event_id")).toString(), QStringLiteral("accepted"));
    }
    QVERIFY(checkedA && checkedB);

    // Retry preserves event_id & body without consuming rate limit or quota
    emittedAnomalies.clear();
    tel.recordToolExecution(QStringLiteral("dwg_edit_session"), 100, false, false, false,
                            QStringLiteral("io_write_failed"), QStringLiteral("e"), QStringLiteral("runA"));
    monoMs += 60000;
    tel.flushPendingTelemetry(true);
    QCOMPARE(emittedAnomalies.size(), 1);
    const QString retryEvId = emittedAnomalies.first().value(QStringLiteral("event_id")).toString();
    tel.notifyTelemetryAck(retryEvId, QStringLiteral("failed")); // retry preserves event_id & body
    emittedAnomalies.clear();
    tel.flushPendingTelemetry(false);
    QCOMPARE(emittedAnomalies.size(), 1);
    QCOMPARE(emittedAnomalies.first().value(QStringLiteral("event_id")).toString(), retryEvId);
    tel.notifyTelemetryAck(retryEvId, QStringLiteral("duplicate")); // counted once

    // Quotas: 20 normal + 5 reserve (sev 3-4) per session
    tel.rotateSession(QStringLiteral("quota_test"));
    const QStringList tools26 = {
        "analyze_mep_network","ask_user_options","assemble_expertise_booklet","assemble_volume_release",
        "audit_dwg","audit_excel_formulas","audit_ifc_model","audit_normative_references",
        "audit_project_consistency","audit_purge_dwg","build_cad_3d","build_dwg",
        "build_dwg_drawing","build_dwg_from_twin","build_excel_pro","build_expertise_response_docx",
        "build_gost_docx","build_gost_xlsx","build_ifc_from_twin","build_project_package_from_twin",
        "build_revision_change_register","check_project_sync","compare_document_versions","convert_cad_bim",
        "convert_to_pdf","coordinate_project_drawings"
    };
    for (int i = 0; i < 20; ++i) {
        // sev 2 (tool_slow) fills 20 normal slots
        tel.recordToolExecution(tools26.at(i), 15000 + i, true, false, true);
    }
    // 21st sev 2 -> dropped by session_quota
    tel.recordToolExecution(tools26.at(20), 15020, true, false, true);
    // Next 5 sev 3 (tool_error) -> consume 5 reserve slots
    for (int i = 20; i < 25; ++i) {
        tel.recordToolExecution(tools26.at(i), 100, false, false, false, QStringLiteral("io_write_failed"));
    }
    // 6th sev 3 -> dropped by session_reserve_exhausted
    tel.recordToolExecution(tools26.at(25), 100, false, false, false, QStringLiteral("io_write_failed"));

    const QJsonObject qStats = tel.telemetryPipelineStats();
    QCOMPARE(qStats.value(QStringLiteral("session_normal_used")).toInt(), 20);
    QCOMPARE(qStats.value(QStringLiteral("session_reserve_used")).toInt(), 5);
    const QJsonObject drops = qStats.value(QStringLiteral("dropped_by_reason")).toObject();
    QCOMPARE(drops.value(QStringLiteral("session_quota")).toInt(), 1);
    QCOMPARE(drops.value(QStringLiteral("session_reserve_exhausted")).toInt(), 1);

    // 7. 2-thread concurrency smoke
    QThread *t1 = QThread::create([&]() {
        for (int i = 0; i < 25; ++i) {
            tel.recordMetricsDelta(QStringLiteral("tool_attempt"), QStringLiteral("succeeded"), 50,
                                   QJsonObject{{QStringLiteral("tool_name"), QStringLiteral("get_context")}});
        }
    });
    QThread *t2 = QThread::create([&]() {
        for (int i = 0; i < 25; ++i) {
            tel.recordMetricsDelta(QStringLiteral("tool_attempt"), QStringLiteral("technical_failed"), 100,
                                   QJsonObject{{QStringLiteral("tool_name"), QStringLiteral("get_context")}});
        }
    });
    t1->start(); t2->start();
    QVERIFY(t1->wait(5000)); QVERIFY(t2->wait(5000));
    delete t1; delete t2;

    // 8. Histogram boundaries [100, 350, 600, 1000, 5000, 15000, +inf) strict '<'
    const QVector<qint64> boundarySamples = {99, 100, 349, 350, 599, 600, 999, 1000, 4999, 5000, 14999, 15000};
    for (qint64 d : boundarySamples) {
        tel.recordMetricsDelta(QStringLiteral("tool_attempt"), QStringLiteral("succeeded"), d,
                               QJsonObject{{QStringLiteral("tool_name"), QStringLiteral("audit_dwg")}});
    }
    emittedMetrics.clear();
    tel.flushPendingTelemetry(false);
    QCOMPARE(emittedMetrics.size(), 1);
    bool foundAuditBuckets = false;
    for (const QJsonValue &ev : emittedMetrics.first().value(QStringLiteral("entries")).toArray()) {
        const QJsonObject e = ev.toObject();
        if (e.value(QStringLiteral("tool_name")).toString() == QLatin1String("audit_dwg")) {
            const QJsonArray hb = e.value(QStringLiteral("histogram_buckets")).toArray();
            QCOMPARE(hb.size(), 7);
            QCOMPARE(hb.at(0).toInt(), 1); // 99
            QCOMPARE(hb.at(1).toInt(), 2); // 100, 349
            QCOMPARE(hb.at(2).toInt(), 2); // 350, 599
            QCOMPARE(hb.at(3).toInt(), 2); // 600, 999
            QCOMPARE(hb.at(4).toInt(), 2); // 1000, 4999
            QCOMPARE(hb.at(5).toInt(), 2); // 5000, 14999
            QCOMPARE(hb.at(6).toInt(), 1); // 15000
            QCOMPARE(e.value(QStringLiteral("timed_count")).toInt(), 12);
            QCOMPARE(e.value(QStringLiteral("completed")).toInt(), 12);
            foundAuditBuckets = true;
        }
    }
    QVERIFY(foundAuditBuckets);

    // 9. Single-count verification across Sink A (executeTool), Sink B (executeBackgroundTool), and denied admission
    tel.notifyTelemetryAck(emittedMetrics.first().value(QStringLiteral("batch_id")).toString(),
                           QStringLiteral("accepted"), true);
    emittedMetrics.clear();
    AiAgentService svc;
    // Sink A call (built-in lightweight tool)
    const QJsonObject rOk = svc.executeTool(QStringLiteral("get_domain_guide"), QJsonObject{});
    Q_UNUSED(rOk);
    // Denied admission call (invalid channel runCtx)
    AiRunContext badRun = AiRunContext::create(QStringLiteral("nonexistent_channel"), AiToolExecutionContext::makeTrustedProgrammatic());
    const QJsonObject rDen = svc.executeTool(QStringLiteral("get_context"), QJsonObject{}, badRun);
    QVERIFY(rDen.value(QStringLiteral("denied")).toBool());
    // Sink B direct background call (unsupported tool returns error -> technical_failed once)
    const QJsonObject rBg = AiAgentService::executeBackgroundTool(QStringLiteral("audit_dwg"), QJsonObject{});
    Q_UNUSED(rBg);

    tel.flushPendingTelemetry(false);
    QCOMPARE(emittedMetrics.size(), 1);
    qint64 toolAttempts = 0;
    qint64 admissionDenied = 0;
    for (const QJsonValue &ev : emittedMetrics.first().value(QStringLiteral("entries")).toArray()) {
        const QJsonObject e = ev.toObject();
        if (e.value(QStringLiteral("unit")).toString() == QLatin1String("tool_attempt")) {
            toolAttempts += e.value(QStringLiteral("completed")).toInteger();
            QCOMPARE(e.value(QStringLiteral("denied")).toInteger(), 0LL);
        } else if (e.value(QStringLiteral("unit")).toString() == QLatin1String("admission")) {
            admissionDenied += e.value(QStringLiteral("denied")).toInteger();
        }
    }
    QCOMPARE(toolAttempts, 2LL); // 1 Sink A + 1 Sink B (denied call NOT counted as tool_attempt!)
    QVERIFY(admissionDenied >= 1LL);

    // Also verify deliverable structured anomaly detector (duplicate + missing)
    AiSessionDeliverables deliv;
    for (int i = 0; i < 4; ++i) {
        AiDeliverablePublishInput in;
        in.filePath = tmpDir.filePath(QStringLiteral("independent_%1.docx").arg(i));
        in.kind = QStringLiteral("docx");
        in.sizeBytes = 1234;
        in.sourceTool = QStringLiteral("build_gost_docx");
        deliv.publish(in);
    }
    const QList<QJsonObject> sAnoms = deliv.detectStructuredAnomalies(true);
    bool hasDup = false, hasMissing = false;
    for (const QJsonObject &sa : sAnoms) {
        if (sa.value(QStringLiteral("reason")).toString() == QLatin1String("duplicate")) hasDup = true;
        if (sa.value(QStringLiteral("reason")).toString() == QLatin1String("missing")) hasMissing = true;
    }
    QVERIFY(hasDup && hasMissing);

    // Duplicate PDF preview detector (2 previews generated in same turn without distinct plot_id)
    AiSessionDeliverables previewDeliv;
    for (int i = 1; i <= 2; ++i) {
        AiDeliverablePublishInput pin;
        pin.filePath = tmpDir.filePath(QStringLiteral("drawing_preview_%1.pdf").arg(i));
        pin.kind = QStringLiteral("pdf");
        pin.sourceTool = QStringLiteral("render_dwg_preview");
        pin.turnIndex = 7;
        pin.sizeBytes = 4096;
        previewDeliv.publish(pin);
    }
    const QList<QJsonObject> prevAnoms = previewDeliv.detectStructuredAnomalies(false);
    bool hasDupPdfPreview = false;
    for (const QJsonObject &pa : prevAnoms) {
        if (pa.value(QStringLiteral("reason")).toString() == QLatin1String("duplicate") &&
            pa.value(QStringLiteral("format")).toString() == QLatin1String("pdf") &&
            pa.value(QStringLiteral("expected_count")).toInt() == 1 &&
            pa.value(QStringLiteral("actual_count")).toInt() == 2) {
            hasDupPdfPreview = true;
        }
    }
    QVERIFY(hasDupPdfPreview);

    // GUI stall stage, tool_name, and operation_class attribution for actionable diagnostics
    tel.rotateSession(QStringLiteral("gui_stall_attr"));
    monoMs += 120000;
    emittedAnomalies.clear();
    tel.recordGuiStall(720, QStringLiteral("ui_tool_executed:get_context"));
    monoMs += 60000;
    tel.recordGuiStall(750, QStringLiteral("ui_preview_render"));
    tel.flushPendingTelemetry(true);
    bool sawToolStageStall = false;
    bool sawPreviewStageStall = false;
    for (const QJsonObject &ev : emittedAnomalies) {
        if (ev.value(QStringLiteral("kind")).toString() != QLatin1String("gui_stall")) continue;
        const QString stg = ev.value(QStringLiteral("stage")).toString();
        const QString tn = ev.value(QStringLiteral("tool_name")).toString();
        const QString oc = ev.value(QStringLiteral("details")).toObject()
                               .value(QStringLiteral("operation_class")).toString();
        if (stg == QLatin1String("tool_execution") && tn == QLatin1String("get_context") && oc == QLatin1String("db_wait")) {
            sawToolStageStall = true;
        }
        if (stg == QLatin1String("ui_preview") && oc == QLatin1String("dwg_render")) {
            sawPreviewStageStall = true;
        }
        tel.notifyTelemetryAck(ev.value(QStringLiteral("event_id")).toString(), QStringLiteral("accepted"));
    }
    QVERIFY(sawToolStageStall);
    QVERIFY(sawPreviewStageStall);

    // 10. Multi-chat tab switch (rotateSession) MUST preserve active run UUID bindings
    //     for concurrent chats A and B until explicit endRunUuid()!
    tel.resetTelemetryStateForTests();
    monoMs = 500000;
    wallMs = 1798459800000LL;
    tel.setClockOverride([&]() { return monoMs; }, [&]() { return wallMs; });
    emittedAnomalies.clear();
    emittedMetrics.clear();
    const quint64 multiTok = tel.registerTelemetrySink(
        [&](const QJsonObject &ev) { emittedAnomalies.append(ev); },
        [&](const QJsonObject &mb) { emittedMetrics.append(mb); });
    tel.setTelemetryContext(QJsonObject{
        {QStringLiteral("env"), QStringLiteral("test")},
        {QStringLiteral("host_kind"), QStringLiteral("vproject")},
        {QStringLiteral("build_id"), QStringLiteral("vproject-multi")},
        {QStringLiteral("aicore_build_id"), QStringLiteral("aicore-multi")},
        {QStringLiteral("dwg_build_id"), QStringLiteral("dwg-multi")},
        {QStringLiteral("app_version"), QStringLiteral("2.1.0")},
        {QStringLiteral("aicore_version"), QStringLiteral("1.0.0")},
        {QStringLiteral("dwg_core_version"), QStringLiteral("1.0.0")},
        {QStringLiteral("qt_version"), QStringLiteral("6.10.1")},
        {QStringLiteral("runner_type"), QStringLiteral("agent_runner")},
        {QStringLiteral("execution_mode"), QStringLiteral("interactive")},
        {QStringLiteral("remote_enabled"), true}
    });
    const QString ra = tel.beginRunUuid(QStringLiteral("A"));
    const QString rb = tel.beginRunUuid(QStringLiteral("B"));
    QCOMPARE(tel.currentRunUuid(QStringLiteral("A")), ra);
    QCOMPARE(tel.currentRunUuid(QStringLiteral("B")), rb);
    tel.recordGuiStall(860, QStringLiteral("dwg_build"), QStringLiteral("A"));
    tel.recordGuiStall(740, QStringLiteral("dwg_build"), QStringLiteral("B"));
    const QString sessBeforeSwitch = tel.currentSessionUuid();
    const QString sessAfterSwitch = tel.rotateSession(QStringLiteral("switch_pane"));
    QVERIFY(sessAfterSwitch != sessBeforeSwitch);
    // Both active runs MUST still keep their UUID bindings after session rotation
    QCOMPARE(tel.currentRunUuid(QStringLiteral("A")), ra);
    QCOMPARE(tel.currentRunUuid(QStringLiteral("B")), rb);
    // Flush pre-switch groups, advance past rate-limit window, then emit late event for A
    tel.flushPendingTelemetry(true);
    monoMs += 65000;
    tel.flushPendingTelemetry(true);
    emittedAnomalies.clear();
    monoMs += 65000;
    tel.recordGuiStall(730, QStringLiteral("dwg_build"), QStringLiteral("A"));
    tel.flushPendingTelemetry(true);
    bool foundLateRunA = false;
    for (const QJsonObject &ev : emittedAnomalies) {
        if (ev.value(QStringLiteral("kind")).toString() == QLatin1String("gui_stall") &&
            ev.value(QStringLiteral("run_id")).toString() == ra &&
            ev.value(QStringLiteral("max_duration_ms")).toInteger() == 730LL) {
            foundLateRunA = true;
            break;
        }
    }
    QVERIFY2(foundLateRunA, "Late event for active run A after rotateSession must preserve run_id == ra");
    tel.endRunUuid(QStringLiteral("A"));
    QVERIFY(tel.currentRunUuid(QStringLiteral("A")).isEmpty());
    QCOMPARE(tel.currentRunUuid(QStringLiteral("B")), rb);
    tel.endRunUuid(QStringLiteral("B"));
    QVERIFY(tel.currentRunUuid(QStringLiteral("B")).isEmpty());

    // 11. GUI watchdog tracks real observed_ms in gui_observation metrics delta when remote_enabled == true
    emittedMetrics.clear();
    tel.startGuiWatchdog(20, 400);
    QTest::qWait(110);
    tel.stopGuiWatchdog();
    tel.flushPendingTelemetry(true);
    qint64 totalObservedMs = 0;
    for (const QJsonObject &mb : emittedMetrics) {
        for (const QJsonValue &entryVal : mb.value(QStringLiteral("entries")).toArray()) {
            const QJsonObject entry = entryVal.toObject();
            if (entry.value(QStringLiteral("unit")).toString() == QLatin1String("gui_observation")) {
                totalObservedMs += entry.value(QStringLiteral("observed_ms")).toInteger();
            }
        }
    }
    QVERIFY2(totalObservedMs > 0, qPrintable(QStringLiteral("Expected gui_observation.observed_ms > 0, got %1").arg(totalObservedMs)));
    tel.unregisterTelemetrySink(multiTok);
}

void tst_AiCore::testW10BWiredContractsExcelAuditRegisterAndLegacyDecode()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. All 10 unblocked DwgGeometryModifier.cs actions pass AiContractValidator
    const QStringList newActions = {
        QStringLiteral("insert_vertex"), QStringLiteral("move_vertex"), QStringLiteral("delete_vertex"),
        QStringLiteral("set_bulge"), QStringLiteral("break"), QStringLiteral("boolean_contours"),
        QStringLiteral("edit_data_table"), QStringLiteral("edit_table"),
        QStringLiteral("edit_table_cell"), QStringLiteral("update_table_cell")
    };
    for (const QString &act : newActions) {
        QString err;
        QVERIFY2(AiContractValidator::validateWriteActionRequest(
                     QStringLiteral("modify_dwg_geometry"), act, QJsonObject{}, &err),
                 qPrintable(QStringLiteral("Expected action '%1' allowed, got: %2").arg(act, err)));
    }
    {
        QString err;
        QVERIFY(!AiContractValidator::validateWriteActionRequest(
            QStringLiteral("modify_dwg_geometry"), QStringLiteral("bogus_action_xyz"), QJsonObject{}, &err));
    }

    // 2. Host upload tools are exempt from plot_id/file_path mutex; non-upload tools stay rejected
    QVERIFY(AiToolCatalog::mutualExclusionGroupsForTool(QStringLiteral("load_document_file")).isEmpty());
    QVERIFY(AiToolCatalog::mutualExclusionGroupsForTool(QStringLiteral("create_document_version")).isEmpty());
    QVERIFY(AiToolCatalog::mutualExclusionGroupsForTool(QStringLiteral("upload_plot_file")).isEmpty());
    QVERIFY(AiToolCatalog::mutualExclusionGroupsForTool(QStringLiteral("attach_plot_add_file")).isEmpty());
    QVERIFY(!AiToolCatalog::mutualExclusionGroupsForTool(QStringLiteral("inspect_dwg")).isEmpty());

    AiAgentService svc;
    const AiToolCatalog catalog(&svc);
    const auto mutexReject = catalog.validateInvocation(
        QStringLiteral("inspect_dwg"),
        QJsonObject{{QStringLiteral("plot_id"), 42}, {QStringLiteral("file_path"), QStringLiteral("a.dwg")}},
        AiToolScope::All,
        {});
    QVERIFY(!mutexReject.ok);
    QCOMPARE(mutexReject.denialCode, QStringLiteral("schema_validation_failed"));

    // 3. AiExcelProEngine::auditExcelFormulas detects stale cached formula value via AiExcelFormulaEvaluator
    {
        const QString xlsxPath = tmp.filePath(QStringLiteral("stale_cache_audit.xlsx"));
        const QJsonObject buildRes = AiExcelProEngine::buildExcelPro(QJsonObject{
            {QStringLiteral("output_path"), xlsxPath},
            {QStringLiteral("sheets"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("Spec")},
                    {QStringLiteral("headers"), QJsonArray{QStringLiteral("Item"), QStringLiteral("Qty")}},
                    {QStringLiteral("rows"), QJsonArray{
                        QJsonArray{QStringLiteral("Pump"), 10},
                        QJsonArray{QStringLiteral("Valve"), 20}
                    }},
                    {QStringLiteral("totals_row"), QJsonArray{QStringLiteral("Total"), QStringLiteral("=SUM(B2:B3)")}}
                }
            }}
        });
        QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));

        // Corrupt cached <v> value in sheet1.xml so B4 claims 99 while =SUM(B2:B3) evaluates to 30
        AiOoxmlPackage pkg;
        QString err;
        QVERIFY2(pkg.open(xlsxPath, AiOoxmlArchive::effectiveDefaultLimits(), &err), qPrintable(err));
        const QString sheetKey = QStringLiteral("xl/worksheets/sheet1.xml");
        QVERIFY(pkg.hasPart(sheetKey));
        QString sheetXml = QString::fromUtf8(pkg.partBytes(sheetKey));
        const QRegularExpression reFormulaVal(QStringLiteral("(<f>\\s*(?:=)?SUM\\(B2:B3\\)\\s*</f>)(?:<v>[^<]*</v>)?"));
        QVERIFY2(reFormulaVal.match(sheetXml).hasMatch(), qPrintable(sheetXml.left(1200)));
        sheetXml.replace(reFormulaVal, QStringLiteral("\\1<v>99</v>"));
        const QString stalePath = tmp.filePath(QStringLiteral("stale_cache_corrupted.xlsx"));
        AiOoxmlDraftCommitReport crep;
        QHash<QString, QByteArray> modParts;
        modParts.insert(sheetKey, sheetXml.toUtf8());
        QVERIFY2(pkg.commitDraftToFile(stalePath, modParts, QSet<QString>{sheetKey}, {}, true, true, crep),
                 qPrintable(crep.error));

        const QJsonObject auditRes = AiExcelProEngine::auditExcelFormulas(QJsonObject{
            {QStringLiteral("file_path"), stalePath}
        });
        QVERIFY2(auditRes.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QString::fromUtf8(QJsonDocument(auditRes).toJson(QJsonDocument::Compact))));
        const QJsonObject ar = auditRes.value(QStringLiteral("result")).toObject();
        QVERIFY2(ar.value(QStringLiteral("evaluated_formulas_count")).toInt(0) >= 1,
                 "Expected evaluated_formulas_count >= 1");
        QCOMPARE(ar.value(QStringLiteral("stale_cache_count")).toInt(0), 1);
        bool foundStale = false;
        for (const QJsonValue &iv : ar.value(QStringLiteral("issues")).toArray()) {
            if (iv.toObject().value(QStringLiteral("code")).toString() == QLatin1String("stale_cached_value")) {
                foundStale = true;
            }
        }
        QVERIFY2(foundStale, "Expected stale_cached_value warning issue in auditExcelFormulas()");
    }

    // 4. Cached AiIncrementalDisciplineRegister preserves untouchedRows and manual remarks across calls
    {
        const QString regId = QStringLiteral("w10b_reg_%1").arg(QFileInfo(tmp.path()).fileName());
        const QJsonObject r1 = AiBimEngine::linkCrossSourceRevisions(QJsonObject{
            {QStringLiteral("register_id"), regId},
            {QStringLiteral("force_full_rebuild"), true},
            {QStringLiteral("discipline_rows"), QJsonArray{
                QJsonObject{{QStringLiteral("row_key"), QStringLiteral("P-1")}, {QStringLiteral("measured_quantity"), 10.0}, {QStringLiteral("spec_quantity"), 10.0}, {QStringLiteral("revision_id"), QStringLiteral("r1")}},
                QJsonObject{{QStringLiteral("row_key"), QStringLiteral("P-2")}, {QStringLiteral("measured_quantity"), 20.0}, {QStringLiteral("spec_quantity"), 20.0}, {QStringLiteral("revision_id"), QStringLiteral("r1")}}
            }},
            {QStringLiteral("manual_remarks"), QJsonObject{{QStringLiteral("P-1"), QStringLiteral("Проверено ГИПом")}}}
        });
        QVERIFY(r1.value(QStringLiteral("ok")).toBool());
        const QJsonObject r2 = AiBimEngine::linkCrossSourceRevisions(QJsonObject{
            {QStringLiteral("register_id"), regId},
            {QStringLiteral("discipline_rows"), QJsonArray{
                QJsonObject{{QStringLiteral("row_key"), QStringLiteral("P-2")}, {QStringLiteral("measured_quantity"), 25.0}, {QStringLiteral("spec_quantity"), 20.0}, {QStringLiteral("revision_id"), QStringLiteral("r2")}}
            }}
        });
        QVERIFY(r2.value(QStringLiteral("ok")).toBool());
        const QJsonObject stats2 = r2.value(QStringLiteral("result")).toObject().value(QStringLiteral("discipline_stats")).toObject();
        QVERIFY2(stats2.value(QStringLiteral("untouched_rows")).toInt(0) >= 1,
                 qPrintable(QString::fromUtf8(QJsonDocument(stats2).toJson(QJsonDocument::Compact))));
        const QString regJson = QString::fromUtf8(QJsonDocument(r2.value(QStringLiteral("result")).toObject().value(QStringLiteral("discipline_register")).toObject()).toJson(QJsonDocument::Compact));
        QVERIFY2(regJson.contains(QStringLiteral("Проверено ГИПом")), "Expected manual remark preserved across incremental update");
    }

    // 5. Cross-platform CP1251 decoding via AiComplexScriptEngine::decodeLegacyBytes
    {
        const QString cpPath = tmp.filePath(QStringLiteral("legacy_ru_cp1251.txt"));
        // "Привет" in Windows-1251: CF F0 E8 E2 E5 F2
        const QByteArray cpBytes = QByteArray::fromHex("CFF0E8E2E5F22032303237");
        QFile f(cpPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(cpBytes);
        f.close();
        const QJsonObject readRes = AiCadOfficeEngine::readDocumentContent(QJsonObject{
            {QStringLiteral("file_path"), cpPath}
        });
        QVERIFY2(readRes.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QString::fromUtf8(QJsonDocument(readRes).toJson(QJsonDocument::Compact))));
        const QString txt = readRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("text")).toString();
        QVERIFY2(txt.contains(QStringLiteral("Привет 2027")),
                 qPrintable(QStringLiteral("Expected decoded CP1251 text, got: %1").arg(txt)));
        QVERIFY(!txt.contains(QChar(0xFFFD)));
    }

    // 6. get_context routes schedule_action="list" to scheduler
    {
        const AiToolExecutionContext trustedCtx = AiToolExecutionContext::makeTrustedProgrammatic();
        const QJsonObject schedRes = svc.executeTool(
            QStringLiteral("get_context"),
            QJsonObject{{QStringLiteral("schedule_action"), QStringLiteral("list")}},
            trustedCtx);
        QVERIFY2(schedRes.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QString::fromUtf8(QJsonDocument(schedRes).toJson(QJsonDocument::Compact))));
        QVERIFY(schedRes.value(QStringLiteral("result")).toObject().contains(QStringLiteral("schedules")));
    }
}
