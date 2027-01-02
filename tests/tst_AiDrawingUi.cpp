#include "AiAgentService.h"
#include "AiAgentTelemetryBar.h"
#include "AiChatDockWidget.h"
#include "AiChatSessionPane.h"
#include "AiCliSubscriptionBackend.h"
#include "AiDrawingMarkupCanvas.h"
#include "AiDrawingMarkupDialog.h"
#include "AiDrawingMarkupModel.h"
#include "AiDwgEngine.h"
#include "AiEvalDialog.h"
#include "AiEvalStore.h"
#include "AiHostBridge.h"
#include "AiIfc3dViewerWidget.h"
#include "AiKnowledgeBrowserWidget.h"
#include <QMessageBox>
#include <QPushButton>
#include <QUuid>
#include <QScopeGuard>
#include <QTextBlock>
#include "AiLlmClient.h"
#include "AiOfficeStudioWidget.h"
#include "AiPlanReviewDialog.h"
#include "AiPrivacyShield.h"
#include "AiQualityBar.h"
#include "AiQualityReportUtils.h"
#include "AiRuntimeTelemetry.h"
#include "AiSessionDeliverables.h"
#include "security/AiVisionPrivacyGate.h"
#include "AiSchedulerManager.h"
#include "AiSchedulesUi.h"
#include "AiSecurityAuditWidget.h"
#include "AiSettingsDialog.h"
#include "AiStandaloneHostBridge.h"
#include "AiStandaloneMainWindow.h"
#include "AiTestFixtures.h"
#include "AiTranscriptRenderer.h"
#include "AiWorkspaceExplorer.h"
#include "AiExcelProEngine.h"
#include "artifacts/AiDraftTransaction.h"
#include "engineering/AiIfcBuilder.h"
#include "engineering/AiParametric3dEngine.h"
#include "engineering/AiStepExchange.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiModelTransport.h"
#include "runtime/AiRunCheckpointStore.h"
#include "runtime/AiSpecialistDelegator.h"
#include "security/AiSecurityAuditCenter.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiProjectTwinSync.h"

#include <QAction>
#include <QPainter>
#include <QPdfWriter>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileSystemModel>
#include <QFrame>
#include <QImage>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QSignalSpy>
#include <QtTest>

#include <cmath>
#include <limits>

namespace {

AiDrawingScene makeRequest4PaperScene(const QString &imgPath = QStringLiteral("overview.png"))
{
    AiDrawingScene s;
    s.valid = true;
    s.isPaperSpace = true;
    s.layoutName = QStringLiteral("Layout1");
    s.unitsCode = QStringLiteral("mm");
    s.unitsLabel = QStringLiteral("мм");
    s.worldBounds = QRectF(40.0, 30.0, 20.0, 20.0);
    s.imageWidth = 800;
    s.imageHeight = 800;
    s.scale = 40.0;
    s.offsetX = 0.0;
    s.offsetY = 0.0;
    s.imagePath = imgPath;

    AiDrawingViewportInfo vp54;
    vp54.handle = QStringLiteral("54");
    vp54.scaleLabel = QStringLiteral("1:10");
    vp54.modelToPaperScale = 0.1;
    vp54.pixelBounds = QRectF(100, 100, 600, 600);
    s.viewports.append(vp54);
    return s;
}

} // namespace

class tst_AiDrawingUi : public QObject
{
    Q_OBJECT
private slots:
    void testCad03MergeTileSnapPointsViewportAndSpaceCoincidence();
    void testCad03FindNearestSnapPointSpaceFilterAndAmbiguousCandidates();
    void testCad03LegacyFiveSevenElementJsonF02ProvenanceAndTruncation();
    void testApp01SecurityAuditWidgetAndMarkdownReportUi();
    void testApp02ChatSessionPaneDefaultCoreRunnerAndTelemetryUi();
    void testW8RateSuccessfulAnswer();
    void testW8QualityBarRejectsMidTurnSinkSwitch();
    void testW8OutcomeVerificationTenRenamesPreviewStallAndVision();
    void testApp03PlanReviewVerificationDraftRecoveryAndSchedulesUi();
    void testApp04KnowledgeBrowserFts5SearchHistoryAndRollbackUi();
    void testApp05OfficeStudioWordRedlineExcelPdfAndVolumeUi();
    void testApp06DrawingStudioSnapModesLayersAndDynamicSnapsUi();
    void testAttachedLocalFolderSaveResolutionAndExecution();
    void testChatPaneUxAttachCollapseStagingBusyAndFinalPreviewDedup();
    void testEval02DiagnosticsStudioUiTabsHistoryBaselineAndInspector();
    void testSettingsEmptyProfilesKeyboardAndCliTemplates();
    void testUi01AgentFirstMainWindowAndToolMenus();
    void testUi02ContextualChatArtifactLinksAndDispatch();
    void testUi03CliModelCachesTerminalLoginAndTimeoutDiagnostics();
    void testSync04FolderAttachProjectTwinAutoDigest();
    void testSync03ApplyPlanReviewSingleBatchStagingAndApproval();
    void testGlob01ChatSessionPaneLayeredPromptAndHostAddendum();
    void testCadx04DrawingStudioLayersMeasurementsDiffAndPinToAgent();
    void testBim3d03EmbeddedIfc3dViewerWidgetCameraStoreysSectionAndPickUi();
    void testUi04Ifc3dViewerTwinSyncUiAndEvalVisualAbComparison();
    void testOrch02ChatSessionPaneProjectTeamButtonAndScenarioUi();
    void testBench03EvalDialogCadHardPresetAndAbUi();
    void testPlanModeSaveProjectTwinDraftRedirect();
    void testEcoPlanStagingWorkspaceAndAutocadScript();
    void testNatPlanStagingNativeCadTools();
    void testReasoningLoopAbortResumableLinksAndRetryState();
    void testChatViewLinkClickDoesNotLeakSelectionOrAnchor();
    void testStandaloneUiZeroThirdPartyBrandingAndVisionStrip();
    void testW503OfficeStudioPdfRedlineVectorDxfAndTableExcelUi();
    void testW504PlanReviewPdfRedlineAnd3dModelBeforeAfterUi();
    void testVerificationCorrectiveTurnPreservesIntermediateTableAnswer();
    void testHostPlanModeAllowsDirectLocalFolderExportWhileStagingDbWrites();
};

void tst_AiDrawingUi::testCad03MergeTileSnapPointsViewportAndSpaceCoincidence()
{
    // Request #4 & #8: Layout1 PaperSpace scene 800x800, world_bbox [40,30,60,50], scale=40, offset=0.
    // Endpoint P(48,40) and Viewport #54 projected M(96,194) both land on pixel (320, 400).
    for (bool reverseOrder : {false, true}) {
        AiDrawingScene scene = makeRequest4PaperScene();

        QJsonArray snapsArr;
        const QJsonArray paperEnd{320, 400, 48, 40, QStringLiteral("E"), QStringLiteral("P"), QString()};
        const QJsonArray modelEnd{320, 400, 96, 194, QStringLiteral("E"), QStringLiteral("M"), QStringLiteral("54")};
        if (reverseOrder) {
            snapsArr.append(modelEnd);
            snapsArr.append(paperEnd);
        } else {
            snapsArr.append(paperEnd);
            snapsArr.append(modelEnd);
        }

        const QJsonObject tileJson{
            {QStringLiteral("image_path"), QStringLiteral("tile.png")},
            {QStringLiteral("width"), 800},
            {QStringLiteral("height"), 800},
            {QStringLiteral("actual_world_bbox"), QJsonArray{40.0, 30.0, 60.0, 50.0}},
            {QStringLiteral("snap_points"), snapsArr}
        };

        const AiDrawingSceneTile tile = AiDrawingSceneTile::fromJson(tileJson, scene);
        QCOMPARE(tile.valid, true);
        QCOMPARE(tile.snapPoints.size(), 2);

        const int addedFirst = scene.mergeTileSnapPoints(tile);
        QCOMPARE(addedFirst, 2);
        QCOMPARE(scene.snapPoints.size(), 2);

        // Re-merging exact same tile adds 0 duplicates
        const int addedRepeat = scene.mergeTileSnapPoints(tile);
        QCOMPARE(addedRepeat, 0);
        QCOMPARE(scene.snapPoints.size(), 2);

        // Merging a sub-tile covering [44, 34, 52, 46] with tiny sub-pixel rounding jitter also deduplicates cleanly
        const QJsonObject subTileJson{
            {QStringLiteral("image_path"), QStringLiteral("tile2.png")},
            {QStringLiteral("width"), 800},
            {QStringLiteral("height"), 800},
            {QStringLiteral("actual_world_bbox"), QJsonArray{44.0, 34.0, 52.0, 46.0}},
            {QStringLiteral("snap_points"), QJsonArray{
                // Sub-tile pixel coords (400, 400) map back near overview (320, 400)
                QJsonArray{400.2, 400.1, 48, 40, QStringLiteral("E"), QStringLiteral("P"), QString()},
                QJsonArray{400.2, 400.1, 96, 194, QStringLiteral("E"), QStringLiteral("M"), QStringLiteral("54")}
            }}
        };
        const AiDrawingSceneTile subTile = AiDrawingSceneTile::fromJson(subTileJson, scene);
        QCOMPARE(subTile.valid, true);
        QCOMPARE(scene.mergeTileSnapPoints(subTile), 0);
        QCOMPARE(scene.snapPoints.size(), 2);
    }

    // Two different PaperSpace viewports ("54" and "55") projecting the exact same ModelSpace point (96,194)
    AiDrawingScene twoVpScene = makeRequest4PaperScene();
    const AiDrawingSceneTile twoVpTile = AiDrawingSceneTile::fromJson(
        QJsonObject{
            {QStringLiteral("image_path"), QStringLiteral("tile_2vp.png")},
            {QStringLiteral("width"), 800},
            {QStringLiteral("height"), 800},
            {QStringLiteral("actual_world_bbox"), QJsonArray{40.0, 30.0, 60.0, 50.0}},
            {QStringLiteral("snap_points"), QJsonArray{
                QJsonArray{320, 400, 48, 40, QStringLiteral("E"), QStringLiteral("P"), QString()},
                QJsonArray{320, 400, 96, 194, QStringLiteral("E"), QStringLiteral("M"), QStringLiteral("54")},
                QJsonArray{320, 400, 96, 194, QStringLiteral("E"), QStringLiteral("M"), QStringLiteral("55")}
            }}
        },
        twoVpScene);
    QCOMPARE(twoVpTile.snapPoints.size(), 3);
    QCOMPARE(twoVpScene.mergeTileSnapPoints(twoVpTile), 3);
    QCOMPARE(twoVpScene.snapPoints.size(), 3);
}

void tst_AiDrawingUi::testCad03FindNearestSnapPointSpaceFilterAndAmbiguousCandidates()
{
    // Request #8 geometry at query center (48, 40.25) -> pixel (320, 390), distance 0.25 paper units = 10 px:
    //   1) P(48, 40)        -> pixel (320, 400), distance 10 px
    //   2) M(96, 194, vp54) -> pixel (320, 400), distance 10 px
    //   3) M(97, 194, vp54) -> pixel (320, 380) (projected circle center/point at sheet (48, 40.5)), distance 10 px
    QPointF winnerAnyForward;
    for (bool reverseOrder : {false, true}) {
        AiDrawingScene scene = makeRequest4PaperScene();
        QJsonArray pts;
        const QJsonArray pEnd{320, 400, 48, 40, QStringLiteral("E"), QStringLiteral("P"), QString()};
        const QJsonArray mLine{320, 400, 96, 194, QStringLiteral("E"), QStringLiteral("M"), QStringLiteral("54")};
        const QJsonArray mCircle{320, 380, 97, 194, QStringLiteral("C"), QStringLiteral("M"), QStringLiteral("54")};
        if (reverseOrder) {
            pts.append(mCircle);
            pts.append(mLine);
            pts.append(pEnd);
        } else {
            pts.append(pEnd);
            pts.append(mLine);
            pts.append(mCircle);
        }

        const AiDrawingSceneTile tile = AiDrawingSceneTile::fromJson(
            QJsonObject{
                {QStringLiteral("image_path"), QStringLiteral("tile_amb.png")},
                {QStringLiteral("width"), 800},
                {QStringLiteral("height"), 800},
                {QStringLiteral("actual_world_bbox"), QJsonArray{40.0, 30.0, 60.0, 50.0}},
                {QStringLiteral("snap_points"), pts}
            },
            scene);
        QCOMPARE(scene.mergeTileSnapPoints(tile), 3);

        // 1. Any space: all 3 equidistant candidates are surfaced without dropping circle or model candidate
        const AiDrawingSnapQueryResult anyRes = scene.queryNearestSnapPoints(QPointF(320.0, 390.0), 12.0);
        QCOMPARE(anyRes.hasMatch(), true);
        QCOMPARE(anyRes.ambiguous, true);
        QCOMPARE(anyRes.candidateIndices.size(), 3);
        const QPointF chosenWorld = scene.snapPoints.at(anyRes.bestIndex).worldPos;
        if (!reverseOrder) {
            winnerAnyForward = chosenWorld;
        } else {
            // Canonical winner is order-independent (native PaperSpace beats ModelSpace regardless of insertion order)
            QCOMPARE(chosenWorld, winnerAnyForward);
        }
        QCOMPARE(scene.snapPoints.at(anyRes.bestIndex).space, QStringLiteral("P"));
        QCOMPARE(scene.snapPoints.at(anyRes.bestIndex).worldPos, QPointF(48.0, 40.0));

        // Legacy single-arg overload remains compatible and delegates deterministically
        QCOMPARE(scene.findNearestSnapPoint(QPointF(320.0, 390.0), 12.0), anyRes.bestIndex);

        // 2. Explicit PaperSpace filter selects P(48,40) unambiguously
        AiDrawingSnapQuery pQuery;
        pQuery.spaceFilter = AiDrawingSnapSpaceFilter::PaperSpace;
        const AiDrawingSnapQueryResult pRes = scene.queryNearestSnapPoints(QPointF(320.0, 390.0), 12.0, pQuery);
        QCOMPARE(pRes.hasMatch(), true);
        QCOMPARE(pRes.ambiguous, false);
        QCOMPARE(pRes.candidateIndices.size(), 1);
        QCOMPARE(scene.snapPoints.at(pRes.bestIndex).space, QStringLiteral("P"));
        QCOMPARE(scene.snapPoints.at(pRes.bestIndex).worldPos, QPointF(48.0, 40.0));

        // 3. Explicit ModelSpace + viewport "54" excludes P(48,40) and returns both M(96,194) and M(97,194)
        AiDrawingSnapQuery m54Query;
        m54Query.spaceFilter = AiDrawingSnapSpaceFilter::ModelSpace;
        m54Query.viewportHandle = QStringLiteral("54");
        QList<int> mCandidates;
        const int mIdx = scene.findNearestSnapPoint(QPointF(320.0, 390.0), 12.0, m54Query, &mCandidates);
        QVERIFY(mIdx >= 0);
        QCOMPARE(mCandidates.size(), 2);
        QCOMPARE(scene.snapPoints.at(mIdx).space, QStringLiteral("M"));
        QCOMPARE(scene.snapPoints.at(mIdx).viewportHandle, QStringLiteral("54"));

        // Non-matching viewport filter returns no match
        AiDrawingSnapQuery m55Query = m54Query;
        m55Query.viewportHandle = QStringLiteral("55");
        QCOMPARE(scene.findNearestSnapPoint(QPointF(320.0, 390.0), 12.0, m55Query), -1);

        // 4. Exercise 64x64 AiDrawingSnapGrid (>= 96 points) and verify identical ambiguity/space selection
        for (int i = 0; i < 120; ++i) {
            AiDrawingSnapPoint bg;
            bg.pixelPos = QPointF(20.0 + i * 5.0, 20.0);
            bg.worldPos = QPointF(40.5 + i * 0.1, 49.5);
            bg.kind = AiDrawingSnapPoint::Kind::Endpoint;
            bg.space = QStringLiteral("P");
            scene.snapPoints.append(bg);
        }
        scene.snapGrid.reset();
        const AiDrawingSnapQueryResult gridAny = scene.queryNearestSnapPoints(QPointF(320.0, 390.0), 12.0);
        QCOMPARE(gridAny.ambiguous, true);
        QCOMPARE(gridAny.candidateIndices.size(), 3);
        const AiDrawingSnapQueryResult gridM = scene.queryNearestSnapPoints(QPointF(320.0, 390.0), 12.0, m54Query);
        QCOMPARE(gridM.ambiguous, true);
        QCOMPARE(gridM.candidateIndices.size(), 2);
    }

    // 5. Exercise AiDrawingMarkupCanvas OSNAP space filter integration offscreen
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString pngPath = tmp.filePath(QStringLiteral("canvas_test.png"));
    QImage img(800, 800, QImage::Format_ARGB32);
    img.fill(Qt::white);
    QVERIFY(img.save(pngPath, "PNG"));

    AiDrawingScene canvasScene = makeRequest4PaperScene(pngPath);
    const AiDrawingSceneTile canvasTile = AiDrawingSceneTile::fromJson(
        QJsonObject{
            {QStringLiteral("image_path"), pngPath},
            {QStringLiteral("width"), 800},
            {QStringLiteral("height"), 800},
            {QStringLiteral("actual_world_bbox"), QJsonArray{40.0, 30.0, 60.0, 50.0}},
            {QStringLiteral("snap_points"), QJsonArray{
                QJsonArray{320, 400, 48, 40, QStringLiteral("E"), QStringLiteral("P"), QString()},
                QJsonArray{320, 400, 96, 194, QStringLiteral("E"), QStringLiteral("M"), QStringLiteral("54")}
            }}
        },
        canvasScene);

    AiDrawingMarkupCanvas canvas(false);
    canvas.setScene(canvasScene);
    QCOMPARE(canvas.mergeTileSnapPoints(canvasTile), 2);
    AiDrawingSnapQuery canvasModelQuery;
    canvasModelQuery.spaceFilter = AiDrawingSnapSpaceFilter::ModelSpace;
    canvasModelQuery.viewportHandle = QStringLiteral("54");
    canvas.setOsnapQuery(canvasModelQuery);
    QCOMPARE(canvas.osnapQuery().spaceFilter, AiDrawingSnapSpaceFilter::ModelSpace);
    QCOMPARE(canvas.scene().snapPoints.size(), 2);
}

void tst_AiDrawingUi::testCad03LegacyFiveSevenElementJsonF02ProvenanceAndTruncation()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Legacy 5-element and 7-element snap_points remain readable, invalid inputs are safely skipped
    AiDrawingScene baseScene = makeRequest4PaperScene();
    const double qNan = std::numeric_limits<double>::quiet_NaN();
    const QJsonObject legacySceneJson{
        {QStringLiteral("resolved_file_path"), QStringLiteral("sample.dwg")},
        {QStringLiteral("layout"), QStringLiteral("Model")},
        {QStringLiteral("is_paper_space"), false},
        {QStringLiteral("image_path"), QStringLiteral("sample.png")},
        {QStringLiteral("width"), 800},
        {QStringLiteral("height"), 800},
        {QStringLiteral("transform"), QJsonObject{
            {QStringLiteral("world_bbox"), QJsonArray{0.0, 0.0, 80.0, 80.0}},
            {QStringLiteral("scale"), 10.0},
            {QStringLiteral("offset_x"), 0.0},
            {QStringLiteral("offset_y"), 0.0}
        }},
        {QStringLiteral("snap_points"), QJsonArray{
            QJsonArray{100, 200, 10, 60, QStringLiteral("E")},
            QJsonArray{150, 200, 15, 60, QStringLiteral("M")},
            QJsonArray{200, 200, 20, 60, QStringLiteral("C")},
            QJsonArray{250, 200, 25, 60, QStringLiteral("I")},
            QJsonArray{300, 200, 30, 60}, // malformed: missing kind (size < 5) -> skipped
            QJsonArray{qNan, 200, 35, 60, QStringLiteral("E")} // non-finite -> skipped
        }}
    };
    AiDrawingScene parsedLegacy = AiDrawingScene::fromJson(legacySceneJson);
    QCOMPARE(parsedLegacy.valid, true);
    QCOMPARE(parsedLegacy.snapPoints.size(), 4);
    QCOMPARE(parsedLegacy.snapPoints.at(0).space, QStringLiteral("M"));
    QCOMPARE(parsedLegacy.snapPoints.at(1).kind, AiDrawingSnapPoint::Kind::Midpoint);
    QCOMPARE(parsedLegacy.snapPoints.at(2).kind, AiDrawingSnapPoint::Kind::Center);
    QCOMPARE(parsedLegacy.snapPoints.at(3).kind, AiDrawingSnapPoint::Kind::Insert);
    QCOMPARE(parsedLegacy.findNearestSnapPoint(QPointF(100, 200), 0.0), -1);
    QCOMPARE(parsedLegacy.findNearestSnapPoint(QPointF(100, 200), -5.0), -1);

    // 2. Optional F02 provenance metadata (rev, handle, insert_path, seg) + revision filtering
    const AiDrawingSceneTile f02Tile = AiDrawingSceneTile::fromJson(
        QJsonObject{
            {QStringLiteral("image_path"), QStringLiteral("tile_f02.png")},
            {QStringLiteral("width"), 800},
            {QStringLiteral("height"), 800},
            {QStringLiteral("actual_world_bbox"), QJsonArray{40.0, 30.0, 60.0, 50.0}},
            {QStringLiteral("snap_points_total"), 1200},
            {QStringLiteral("snap_points_truncated"), true},
            {QStringLiteral("snap_incompleteness_reason"), QStringLiteral("osnap_limit_reached")},
            {QStringLiteral("snap_points"), QJsonArray{
                QJsonArray{320, 400, 48, 40, QStringLiteral("E"), QStringLiteral("P"), QString(),
                           QJsonObject{{QStringLiteral("rev"), QStringLiteral("rev-2")},
                                       {QStringLiteral("h"), QStringLiteral("47")},
                                       {QStringLiteral("insert_path"), QJsonArray{QJsonObject{{QStringLiteral("handle"), QStringLiteral("70")}, {QStringLiteral("row"), 0}, {QStringLiteral("col"), 0}}}},
                                       {QStringLiteral("seg"), 0}}},
                QJsonArray{320, 400, 48, 40, QStringLiteral("E"), QStringLiteral("P"), QString(),
                           QJsonObject{{QStringLiteral("rev"), QStringLiteral("rev-2")},
                                       {QStringLiteral("h"), QStringLiteral("48")},
                                       {QStringLiteral("insert_path"), QStringLiteral("70[0,1]")},
                                       {QStringLiteral("seg"), 1}}},
                QJsonArray{320, 400, 48, 40, QStringLiteral("E"), QStringLiteral("P"), QString(),
                           QJsonObject{{QStringLiteral("rev"), QStringLiteral("rev-1")},
                                       {QStringLiteral("h"), QStringLiteral("49")},
                                       {QStringLiteral("seg"), 0}}}
            }}
        },
        baseScene);
    QCOMPARE(f02Tile.snapPoints.size(), 3);
    QCOMPARE(f02Tile.snapPointsTruncated, true);
    QCOMPARE(f02Tile.snapPoints.at(0).insertPath, QStringLiteral("70[0,0]"));
    QCOMPARE(baseScene.mergeTileSnapPoints(f02Tile), 3);
    QCOMPARE(baseScene.snapPointsTruncated, true);
    QCOMPARE(baseScene.pickablesTruncated, false); // OSNAP truncation is distinct from pickables_truncated
    QVERIFY(baseScene.snapIncompletenessReason.contains(QStringLiteral("osnap_limit_reached")));

    AiDrawingSnapQuery revQuery;
    revQuery.requiredDocumentRevision = QStringLiteral("rev-2");
    const AiDrawingSnapQueryResult revRes = baseScene.queryNearestSnapPoints(QPointF(320.0, 400.0), 5.0, revQuery);
    QCOMPARE(revRes.candidateIndices.size(), 2); // excludes stale "rev-1"

    // Local maxTotalSnaps cap marks snapPointsTruncated without losing valid points up to the cap
    AiDrawingScene cappedScene = makeRequest4PaperScene();
    QCOMPARE(cappedScene.mergeTileSnapPoints(f02Tile.snapPoints, 2), 2);
    QCOMPARE(cappedScene.snapPoints.size(), 2);
    QCOMPARE(cappedScene.snapPointsTruncated, true);
    QCOMPARE(cappedScene.snapIncompletenessReason, QStringLiteral("max_total_snaps_reached"));

    // 3. Real AiDwgCore end-to-end roundtrip: build DWG -> render scene & interactive tile -> merge snaps
    const QString dwgPath = tmp.filePath(QStringLiteral("cad03_qt_snaps.dwg"));
    const QJsonObject built = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), dwgPath},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                        {QStringLiteral("p1"), QJsonArray{0, 0}},
                        {QStringLiteral("p2"), QJsonArray{10, 0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("circle")},
                        {QStringLiteral("center"), QJsonArray{5, 5}},
                        {QStringLiteral("radius"), 2}}
        }}
    });
    QVERIFY2(built.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(built).toJson(QJsonDocument::Compact)));

    const QString renderOutDir = tmp.filePath(QStringLiteral("render_out"));
    QDir().mkpath(renderOutDir);
    const QJsonObject sceneResp = AiDwgEngine::renderDwgInteractiveScene(QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("output_dir"), renderOutDir},
        {QStringLiteral("max_px"), 1000}
    });
    QVERIFY2(sceneResp.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(sceneResp).toJson(QJsonDocument::Compact)));
    AiDrawingScene liveScene = AiDrawingScene::fromJson(sceneResp.value(QStringLiteral("result")).toObject(), dwgPath);
    QVERIFY(liveScene.valid);
    QVERIFY(!liveScene.snapPoints.isEmpty());

    const QJsonObject tileResp = AiDwgEngine::renderDwgInteractiveTile(QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("output_dir"), renderOutDir},
        {QStringLiteral("world_bbox"), QJsonArray{liveScene.worldBounds.left(), liveScene.worldBounds.top(),
                                                   liveScene.worldBounds.right(), liveScene.worldBounds.bottom()}},
        {QStringLiteral("max_px"), 800},
        {QStringLiteral("include_snap_points"), true}
    });
    QVERIFY2(tileResp.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(tileResp).toJson(QJsonDocument::Compact)));
    const AiDrawingSceneTile liveTile = AiDrawingSceneTile::fromJson(tileResp.value(QStringLiteral("result")).toObject(), liveScene);
    QVERIFY(liveTile.valid);
    QVERIFY(!liveTile.snapPoints.isEmpty());

    const int beforeCount = liveScene.snapPoints.size();
    const int liveAdded = liveScene.mergeTileSnapPoints(liveTile);
    QVERIFY(liveAdded >= 0);
    QCOMPARE(liveScene.snapPoints.size(), beforeCount + liveAdded);
    // Repeated merge of the exact same live tile produces 0 duplicates
    QCOMPARE(liveScene.mergeTileSnapPoints(liveTile), 0);
}

void tst_AiDrawingUi::testApp01SecurityAuditWidgetAndMarkdownReportUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    struct AuditOverrideReset {
        ~AuditOverrideReset() { AiSecurityAuditCenter::instance().setAuditRootDirOverride(QString()); }
    } resetGuard;

    AiSecurityAuditCenter::instance().setAuditRootDirOverride(tmp.filePath(QStringLiteral("ui_audit")));

    AiSecurityAuditEvent ev;
    ev.channel = QStringLiteral("chat");
    ev.outcome = QStringLiteral("allowed");
    ev.decisionCode = QStringLiteral("outbound_allowed");
    ev.basis = QStringLiteral("UI Audit Test Event");
    ev.providerName = QStringLiteral("Test Cloud");
    ev.host = QStringLiteral("cloud.example");
    ev.dlpMaskedOccurrences = 2;
    ev.dlpUniqueTokens = 1;
    ev.categoryCounts.insert(QStringLiteral("ИНН"), 2);
    ev.maskMappings.append({QStringLiteral("[ИНН_1]"), QStringLiteral("ИНН"), QStringLiteral("7701999888"), 2});
    ev.outboundMaskedPreview = QStringLiteral("[user]: Проверка [ИНН_1]");
    QVERIFY(AiSecurityAuditCenter::instance().recordEvent(ev).ok);

    AiSecurityAuditWidget widget;
    widget.refreshNow();
    QCOMPARE(widget.eventRowCount(), 1);
    QVERIFY(widget.currentMarkdownReport().contains(QStringLiteral("7701999888")));
    QVERIFY(widget.currentMarkdownReport().contains(QStringLiteral("[ИНН_1]")));

    // Toggling off mask decryption immediately removes raw original from rendered report
    widget.setIncludeMaskDecryption(false);
    QVERIFY(!widget.currentMarkdownReport().contains(QStringLiteral("7701999888")));
    QVERIFY(widget.currentMarkdownReport().contains(QStringLiteral("[ИНН_1]")));

    const QString mdFile = tmp.filePath(QStringLiteral("ui_report.md"));
    const QString siemFile = tmp.filePath(QStringLiteral("ui_siem.json"));
    QVERIFY(widget.exportMarkdownToPath(mdFile));
    QVERIFY(widget.exportSiemToPath(siemFile, false));
    QVERIFY(QFile::exists(mdFile));
    QVERIFY(QFile::exists(siemFile));
}

void tst_AiDrawingUi::testW8RateSuccessfulAnswer()
{
    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, AiSettingsData{}, false, AiExecutionMode::PlanStaging);
    const auto submit = [&pane]() {
        AiRecordedTurn t;
        t.responseId = QUuid::createUuid().toString();
        t.response.ok = true;
        t.response.content = QStringLiteral("Ответ с ошибкой в расчёте SECRET_42");
        t.response.rawAssistantMessage = QJsonObject{{"role", "assistant"}, {"content", t.response.content}};
        pane.setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t}));
        pane.submitPromptText(QStringLiteral("Проверь результат PRIVATE_123"), true);
    };
    QTemporaryDir out;
    QVERIFY(out.isValid());
    auto *bar = pane.findChild<QWidget *>("aiQualityBar");
    QVERIFY2(bar, "No controls for rating a completed answer");
    QVERIFY(bar->isHidden());
    pane.setQualityPilotDirectory(out.path());
    submit();
    QTRY_VERIFY(!bar->isHidden());
    auto *bad = bar->findChild<QPushButton *>("aiQualityBad");
    auto *good = bar->findChild<QPushButton *>("aiQualityGood");
    auto *reason = bar->findChild<QComboBox *>("aiQualityReason");
    auto *cancel = bar->findChild<QPushButton *>("aiQualityCancel");
    QVERIFY(bad && good && reason && cancel);
    QDir dir(out.path());
    const auto files = [&]() { return dir.entryList({"*.json"}, QDir::Files); };
    auto read = [&]() {
        QFile file(dir.filePath(files().value(0)));
        if (!file.open(QIODevice::ReadOnly)) return QJsonObject{};
        return QJsonDocument::fromJson(file.readAll()).object();
    };
    QCOMPARE(files().size(), 1);
    const auto original = read();
    QCOMPARE(original.value("delivery").toString(), QStringLiteral("answer"));
    QCOMPARE(original.value("rating").toString(), QStringLiteral("unrated"));
    // 1-click best-practice UX: clicking bad immediately records negative/other even if user closes the optional strip.
    bad->click();
    QCOMPARE(read().value("rating").toString(), QStringLiteral("negative"));
    QCOMPARE(read().value("reason").toString(), QStringLiteral("other"));
    cancel->click();
    QCOMPARE(read().value("rating").toString(), QStringLiteral("negative"));
    QCOMPARE(read().value("reason").toString(), QStringLiteral("other"));
    const int revAfterDismiss = read().value("revision").toInt();
    QVERIFY(revAfterDismiss >= 2);
    bad->click();
    const int wrong = reason->findData(QStringLiteral("incorrect"));
    QVERIFY(wrong > 0);
    reason->setCurrentIndex(wrong);
    QVERIFY(QMetaObject::invokeMethod(reason, "activated", Q_ARG(int, wrong)));
    QCOMPARE(read().value("rating").toString(), QStringLiteral("negative"));
    QCOMPARE(read().value("reason").toString(), QStringLiteral("incorrect"));
    QVERIFY(!QJsonDocument(read()).toJson().contains("SECRET_42"));
    QVERIFY(!QJsonDocument(read()).toJson().contains("PRIVATE_123"));
    // Only the synthetic case is eligible for the standalone PostgreSQL integration check.
    if (qEnvironmentVariableIsSet("AICORE_W8_SYNTHETIC_QTEST"))
        qInfo().noquote() << "W8_FIXTURE" << QString::fromUtf8(QJsonDocument(read()).toJson(QJsonDocument::Compact));
    const int revBeforeGood = read().value("revision").toInt();
    good->click();
    QCOMPARE(files().size(), 1);
    QCOMPARE(read().value("rating").toString(), QStringLiteral("positive"));
    QCOMPARE(read().value("answer_id"), original.value("answer_id"));
    QCOMPARE(read().value("revision").toInt(), revBeforeGood + 1);
    submit();
    QTRY_COMPARE(files().size(), 2);
    pane.setQualityPilotDirectory(QString());
    QVERIFY(bar->isHidden());
    submit();
    QVERIFY(bar->isHidden());
    QCOMPARE(files().size(), 2);
}

void tst_AiDrawingUi::testW8QualityBarRejectsMidTurnSinkSwitch()
{
    class TestSink final : public AiQualitySink
    {
    public:
        quint64 gen = 1;
        bool isAvail = true;
        bool allowDet = false;
        int submits = 0;
        QString lastId;
        int lastRev = 0;
        QJsonObject lastPayload;
        bool available() const override { return isAvail; }
        QString buildId() const override { return QStringLiteral("test-gen"); }
        quint64 contextGeneration() const override { return gen; }
        bool allowsIncidentDetails() const override { return allowDet; }
        void submit(const QJsonObject &item) override
        {
            ++submits;
            lastId = item.value(QStringLiteral("answer_id")).toString();
            lastRev = item.value(QStringLiteral("revision")).toInt();
            lastPayload = item;
        }
    };

    AiQualityBar bar(nullptr);
    TestSink sinkA;
    sinkA.gen = 1;
    sinkA.install();
    auto revokeGuard = qScopeGuard([&]() {
        if (AiQualitySink::current()) AiQualitySink::current()->revoke();
    });

    // 1. Mid-turn sink switch: turn starts on sinkA (gen 1), sinkB (gen 2) installed before answer finishes.
    bar.notifyTurnStarted();
    TestSink sinkB;
    sinkB.gen = 2;
    sinkB.install();
    bar.beginAnswer(QStringLiteral("answer"));
    QVERIFY2(bar.isHidden(), "Quality bar must NOT attach to a switched sink after turn started");
    QCOMPARE(sinkB.submits, 0);

    // 2. Normal same-generation turn succeeds and shows confirmation
    bar.notifyTurnStarted();
    bar.beginAnswer(QStringLiteral("answer"));
    QVERIFY(!bar.isHidden());
    QCOMPARE(sinkB.submits, 1);
    emit sinkB.completed(sinkB.lastId, sinkB.lastRev, true);
    auto *status = bar.findChild<QLabel *>();
    QVERIFY(status && status->text().contains(QStringLiteral("Результат подошёл")));

    // 3. Stale completion after generation bump must clear and NEVER display "Принято"
    auto *good = bar.findChild<QPushButton *>("aiQualityGood");
    QVERIFY(good);
    good->click();
    QCOMPARE(sinkB.submits, 2);
    const QString voteId = sinkB.lastId;
    const int voteRev = sinkB.lastRev;
    sinkB.gen = 3;
    emit sinkB.completed(voteId, voteRev, true);
    QVERIFY(bar.isHidden());
    QVERIFY(!status->text().contains(QStringLiteral("Принято")));

    // 4. Subsequent fresh turn on new generation works again
    bar.notifyTurnStarted();
    bar.beginAnswer(QStringLiteral("verified_delivery"));
    QVERIFY(!bar.isHidden());
    QCOMPARE(sinkB.submits, 3);
    emit sinkB.completed(sinkB.lastId, sinkB.lastRev, true);
    good->click();
    QCOMPARE(sinkB.submits, 4);
    emit sinkB.completed(sinkB.lastId, sinkB.lastRev, true);
    QVERIFY(status->text().contains(QStringLiteral("Принято")));

    // 5. Auto-capture Tier-2 diagnostic details on unrated objective failure survive updateOutcomeSignal,
    //    and 1-click bad captures Tier-2 details immediately without picking a reason.
    sinkB.allowDet = true;
    AiQualityTurnContext autoCtx;
    autoCtx.modelId = QStringLiteral("qwen3-32b");
    autoCtx.w7RunId = QStringLiteral("run-auto-1");
    autoCtx.autoCapture = true;
    autoCtx.autoCaptureSummary = QStringLiteral("[Авто] Ошибок инстр.: 1");
    bar.notifyTurnStarted();
    bar.beginAnswer(QStringLiteral("answer"),
                    QJsonObject{{QStringLiteral("tool_errors"), 1},
                                {QStringLiteral("outcome_signal"), QStringLiteral("plan_staged")}},
                    autoCtx);
    QVERIFY(sinkB.lastPayload.value(QStringLiteral("incident_details")).isObject());
    QCOMPARE(sinkB.lastPayload.value(QStringLiteral("incident_details")).toObject()
                 .value(QStringLiteral("comment")).toString(),
             QStringLiteral("[Авто] Ошибок инстр.: 1"));
    bar.updateOutcomeSignal(QStringLiteral("plan_approved"));
    QVERIFY(sinkB.lastPayload.value(QStringLiteral("incident_details")).isObject());
    QCOMPARE(sinkB.lastPayload.value(QStringLiteral("outcome_signal")).toString(),
             QStringLiteral("plan_approved"));

    auto *bad = bar.findChild<QPushButton *>("aiQualityBad");
    QVERIFY(bad);
    bad->click();
    QCOMPARE(sinkB.lastPayload.value(QStringLiteral("rating")).toString(), QStringLiteral("negative"));
    QCOMPARE(sinkB.lastPayload.value(QStringLiteral("reason")).toString(), QStringLiteral("other"));
    QVERIFY(sinkB.lastPayload.value(QStringLiteral("incident_details")).isObject());

    // 6. Real AiChatSessionPane Blackbox-on-Failure + Tool Input/Output JSON + Diagnostic Package export
    {
        AiAgentService svc;
        AiSettingsData settings;
        AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
        auto *paneBar = pane.findChild<QWidget *>(QStringLiteral("aiQualityBar"));
        QVERIFY(paneBar);

        sinkB.gen = 10;
        sinkB.allowDet = true;
        sinkB.submits = 0;
        sinkB.lastPayload = QJsonObject{};

        // Turn 1: model invokes inspect_dwg on a nonexistent DWG with explicit custom args;
        // Turn 2: model aborts with terminal failure (!ok). Both tool I/O and terminal Blackbox MUST be captured!
        AiRecordedTurn tToolFail;
        tToolFail.responseId = QStringLiteral("bb_t1");
        tToolFail.response.ok = true;
        tToolFail.response.reasoning = QStringLiteral("Проверяю исходный чертёж скворечника.");
        AiToolCall badInspect;
        badInspect.id = QStringLiteral("call_bb_1");
        badInspect.name = QStringLiteral("inspect_dwg");
        badInspect.arguments = QJsonObject{
            {QStringLiteral("file_path"), QStringLiteral("C:/nonexistent_dir/birdhouse_broken.dwg")},
            {QStringLiteral("include_entities"), true}
        };
        tToolFail.response.toolCalls = {badInspect};
        tToolFail.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QString()}
        };

        AiRecordedTurn tTerminalFail;
        tTerminalFail.responseId = QStringLiteral("bb_t2");
        tTerminalFail.response.ok = false;
        tTerminalFail.response.error = QStringLiteral("Сбой генерации финального шага скворечника");

        pane.setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(
            QList<AiRecordedTurn>{tToolFail, tTerminalFail}));
        pane.submitPromptText(QStringLiteral("Сделай скворечник"), true);

        QTRY_VERIFY_WITH_TIMEOUT(sinkB.submits >= 1, 5000);
        QVERIFY2(!paneBar->isHidden(), "AiQualityBar must be visible even after a terminal run failure");
        QCOMPARE(sinkB.lastPayload.value(QStringLiteral("delivery")).toString(), QStringLiteral("error"));
        QVERIFY(sinkB.lastPayload.value(QStringLiteral("tool_errors")).toInt() >= 1);

        const QJsonObject incDet = sinkB.lastPayload.value(QStringLiteral("incident_details")).toObject();
        QVERIFY2(!incDet.isEmpty(), "Terminal failure must auto-capture Tier-2 incident_details Blackbox");
        const QJsonArray traceArr = incDet.value(QStringLiteral("tool_trace")).toArray();
        QVERIFY(!traceArr.isEmpty());
        const QJsonObject tr0 = traceArr.first().toObject();
        QCOMPARE(tr0.value(QStringLiteral("tool")).toString(), QStringLiteral("inspect_dwg"));
        QCOMPARE(tr0.value(QStringLiteral("ok")).toBool(true), false);
        QVERIFY2(tr0.value(QStringLiteral("input_args")).toObject()
                     .value(QStringLiteral("file_path")).toString().contains(QStringLiteral("birdhouse_broken.dwg")),
                 "Tool trace must preserve input_args JSON");
        QVERIFY(!tr0.value(QStringLiteral("error")).toString().isEmpty());

        const QJsonObject diagJson = incDet.value(QStringLiteral("diagnostic_json")).toObject();
        QVERIFY2(!diagJson.isEmpty(), "Terminal failure must attach full diagnostic_json Blackbox");
        QCOMPARE(diagJson.value(QStringLiteral("terminal_state")).toString(), QStringLiteral("failed"));
        QVERIFY(diagJson.value(QStringLiteral("terminal_error")).toString().contains(QStringLiteral("скворечника")));
        QVERIFY(diagJson.value(QStringLiteral("messages")).toArray().size() >= 2);
        QVERIFY(!diagJson.value(QStringLiteral("capture_trigger")).toString().isEmpty());

        // Verify Incident Detail HTML & 1-click Full Diagnostic Package JSON builder
        AiQualityIncidentItem incItem;
        incItem.answerId = sinkB.lastId;
        incItem.delivery = QStringLiteral("error");
        incItem.rating = QStringLiteral("unrated");
        incItem.modelTag = QStringLiteral("qwen3-32b");
        incItem.promptExcerpt = incDet.value(QStringLiteral("prompt_excerpt")).toString();
        incItem.answerExcerpt = incDet.value(QStringLiteral("answer_excerpt")).toString();
        incItem.userComment = incDet.value(QStringLiteral("comment")).toString();
        incItem.toolTrace = traceArr;
        incItem.diagnosticJson = diagJson;

        const QString detailHtml = AiQualityReportUtils::formatIncidentDetailHtml(incItem, false);
        QVERIFY2(detailHtml.contains(QStringLiteral("input JSON")) &&
                 detailHtml.contains(QStringLiteral("birdhouse_broken.dwg")) &&
                 detailHtml.contains(QStringLiteral("Сбой генерации финального шага скворечника")),
                 "Incident viewer HTML must display terminal error, input JSON and step dialogue");

        const QJsonObject fullPkg = AiQualityReportUtils::buildFullDiagnosticPackageJson(incItem);
        QCOMPARE(fullPkg.value(QStringLiteral("schema")).toString(),
                 QStringLiteral("ai_incident_diagnostic_package_v1"));
        QVERIFY(!fullPkg.value(QStringLiteral("diagnostic_blackbox")).toObject().isEmpty());
        QVERIFY(!fullPkg.value(QStringLiteral("tool_trace")).toArray().isEmpty());
    }
}

void tst_AiDrawingUi::testW8OutcomeVerificationTenRenamesPreviewStallAndVision()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Ten renamed/versioned deliverables + JSON save/reload -> only final rev 10 slot surfaces
    {
        AiSessionDeliverables reg;
        QString prevPath;
        for (int i = 1; i <= 10; ++i) {
            const QString filePath = tmp.filePath(QStringLiteral("calc_report_r%1.md").arg(i));
            QFile f(filePath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QStringLiteral("# Отчёт\nREVISION=%1\n").arg(i).toUtf8());
            f.close();

            AiDeliverablePublishInput in;
            in.filePath = filePath;
            in.label = QStringLiteral("Отчёт расчёта");
            in.sourceTool = QStringLiteral("write_report");
            in.turnIndex = i;
            in.explicitSlotId = QStringLiteral("doc_1");
            in.explicitReplacesFile = prevPath;
            const auto res = reg.publish(in);
            QCOMPARE(res.slotId, QStringLiteral("doc_1"));
            QCOMPARE(res.versionNum, i);
            prevPath = filePath;
        }
        const QJsonArray saved = reg.toJson();
        AiSessionDeliverables reloaded;
        reloaded.fromJson(saved);
        const auto active = reloaded.activeSlots(true);
        QCOMPARE(active.size(), 1);
        QCOMPARE(reloaded.totalSupersededCount(), 9);
        QCOMPARE(QFileInfo(active.first().current.filePath).fileName(), QStringLiteral("calc_report_r10.md"));
        QFile finalFile(active.first().current.filePath);
        QVERIFY(finalFile.open(QIODevice::ReadOnly));
        const QByteArray finalBody = finalFile.readAll();
        QVERIFY(finalBody.contains("REVISION=10"));
        QVERIFY(!finalBody.contains("REVISION=1\n"));
    }

    // 2. Preview dismiss & restore signal cycle on AiChatDockWidget
    {
        AiAgentService svc;
        AiChatDockWidget dock(&svc, nullptr);
        dock.setPreviewPaneAvailable(true);
        dock.setPreviewPaneVisibleState(false, 1);
        QList<bool> toggles;
        connect(&dock, &AiChatDockWidget::previewToggleRequested, &dock,
                [&](bool vis) { toggles.append(vis); dock.setPreviewPaneVisibleState(vis, 1); });
        QToolButton *previewBtn = nullptr;
        for (QToolButton *tb : dock.findChildren<QToolButton *>()) {
            if (tb->text().contains(QStringLiteral("Превью")) ||
                tb->toolTip().contains(QStringLiteral("Ctrl+Shift+P")) ||
                tb->toolTip().contains(QStringLiteral("превью"), Qt::CaseInsensitive)) {
                previewBtn = tb;
                break;
            }
        }
        QVERIFY2(previewBtn != nullptr, "Preview toggle button missing on AiChatDockWidget");
        previewBtn->click();
        QVERIFY(!toggles.isEmpty() && toggles.last() == true);
        previewBtn->click();
        QCOMPARE(toggles.last(), false);
        // Simulate new status update while dismissed (button stays unchecked)
        dock.setPreviewPaneVisibleState(false, 1);
        QVERIFY(!previewBtn->isChecked());
        // Restore cleanly
        previewBtn->click();
        QCOMPARE(toggles.last(), true);
        QVERIFY(previewBtn->isChecked());
    }

    // 3. GUI watchdog stall detection (idle clean -> planted 220ms block caught)
    {
        auto &tel = AiRuntimeTelemetry::instance();
        tel.stopGuiWatchdog();
        tel.setLogFilePath(tmp.filePath(QStringLiteral("w8_r202_flight.jsonl")));
        tel.clearInMemoryEvents();
        tel.startGuiWatchdog(20, 120);
        auto stopGuard = qScopeGuard([&]() {
            tel.stopGuiWatchdog();
            tel.clearInMemoryEvents();
        });
        QTest::qWait(80);
        QCOMPARE(tel.countEventsByKind(QStringLiteral("gui_stall")), 0);
        {
            AiScopedGuiOperation op(QStringLiteral("w8_r202_planted_block"));
            QThread::msleep(240);
        }
        QTRY_VERIFY_WITH_TIMEOUT(tel.countEventsByKind(QStringLiteral("gui_stall")) >= 1, 1000);
        QVERIFY2(tel.maxObservedGuiStallMs() >= 150,
                 qPrintable(QStringLiteral("maxObservedGuiStallMs=%1").arg(tel.maxObservedGuiStallMs())));
    }

    // 4. Vision privacy gate + recording IAiModelTransport outbound payload inspection
    {
        QImage src(200, 120, QImage::Format_RGB32);
        src.fill(Qt::white);
        QPainter p(&src);
        p.fillRect(10, 10, 60, 30, Qt::red); // sensitive stamp region
        p.end();

        AiVisionArtifactInput allowedIn;
        allowedIn.artifactId = QStringLiteral("sheet_1");
        allowedIn.sourceImage = src;
        allowedIn.unrotatedSize = src.size();
        allowedIn.rotationDegrees = 0;
        allowedIn.regions.append(AiVisionSensitiveRegion{QRect(10, 10, 60, 30), QStringLiteral("stamp"), 0.99});
        allowedIn.embeddedMetadata = QJsonObject{{QStringLiteral("author"), QStringLiteral("SECRET_USER")}};
        allowedIn.layoutCertainty = 0.98;
        allowedIn.requestedMode = AiVisionHandlingMode::RedactedCopy;
        const AiVisionGateResult allowedRes = AiVisionPrivacyGate::processVisualArtifact(allowedIn);
        QVERIFY(allowedRes.allowExternalSend);
        QVERIFY(!allowedRes.sanitizedPngBytes.isEmpty());
        QVERIFY(allowedRes.sanitizedMetadata.isEmpty());
        QVERIFY(allowedRes.redactedRegionCount >= 1);

        AiVisionArtifactInput deniedIn = allowedIn;
        deniedIn.layoutCertainty = 0.50; // below threshold -> fail closed
        const AiVisionGateResult deniedRes = AiVisionPrivacyGate::processVisualArtifact(deniedIn);
        QVERIFY(!deniedRes.allowExternalSend);
        QCOMPARE(deniedRes.effectiveMode, AiVisionHandlingMode::LocalOnlyAnalysis);

        class RecordingTransport final : public IAiModelTransport
        {
        public:
            QList<QJsonArray> seenMessages;
            bool isOffline() const override { return true; }
            void sendRequest(const AiModelRequest &req, StreamTextFn, FinishedFn onFinished) override
            {
                seenMessages.append(req.messages);
                AiLlmResponse r;
                r.ok = true;
                r.content = QStringLiteral("Проверено.");
                r.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                    {QStringLiteral("content"), r.content}};
                onFinished(QStringLiteral("rec_1"), r);
            }
            void cancel() override {}
        };

        auto rec = std::make_shared<RecordingTransport>();
        AiAgentService svc;
        AiSettingsData settings;
        AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
        pane.setCoreRunnerTransport(rec);
        const QString b64 = QString::fromLatin1(allowedRes.sanitizedPngBytes.toBase64());
        AiModelRequest directReq;
        directReq.requestId = QStringLiteral("vis_probe");
        directReq.messages = QJsonArray{
            QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                        {QStringLiteral("content"), QJsonArray{
                            QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                        {QStringLiteral("text"), QStringLiteral("Check render")}},
                            QJsonObject{{QStringLiteral("type"), QStringLiteral("image_url")},
                                        {QStringLiteral("image_url"), QJsonObject{
                                            {QStringLiteral("url"), QStringLiteral("data:image/png;base64,") + b64}}}}}}}
        };
        bool finished = false;
        rec->sendRequest(directReq, nullptr, [&](const QString &, const AiLlmResponse &r) { finished = r.ok; });
        QVERIFY(finished);
        QCOMPARE(rec->seenMessages.size(), 1);
        const QByteArray wireJson = QJsonDocument(rec->seenMessages.first()).toJson(QJsonDocument::Compact);
        QVERIFY(wireJson.contains("\"type\":\"image_url\""));
        QVERIFY(!wireJson.contains("SECRET_USER"));
        // Also confirm real chat turn with blocked image does not leak image_url
        pane.submitPromptText(QStringLiteral("Проверка без вложения Vision"), true);
        QTRY_VERIFY_WITH_TIMEOUT(rec->seenMessages.size() >= 2, 3000);
        const QByteArray textOnlyWire = QJsonDocument(rec->seenMessages.last()).toJson(QJsonDocument::Compact);
        QVERIFY(!textOnlyWire.contains("\"type\":\"image_url\""));
    }
}

void tst_AiDrawingUi::testApp02ChatSessionPaneDefaultCoreRunnerAndTelemetryUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;
    const QString docxPath = tmp.filePath(QStringLiteral("ui_app02.docx"));
    const QString xlsxPath = tmp.filePath(QStringLiteral("ui_app02.xlsx"));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
        docxPath, QStringLiteral("UI APP02"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("Текст пояснительной записки")}}},
        &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::buildXlsxSheet(
        xlsxPath, QStringLiteral("Spec"),
        QJsonArray{QStringLiteral("Марка"), QStringLiteral("Кол-во")},
        QJsonArray{QJsonValue(QJsonArray{QStringLiteral("QF1"), 4})},
        &err), qPrintable(err));

    AiAgentService svc;
    AiSettingsData settings;
    auto *pane = new AiChatSessionPane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
    // APP02: Core AiAgentRunner must be active by default
    QCOMPARE(pane->useCoreAgentRunner(), true);

    AiAgentTelemetryBar *bar = pane->agentTelemetryBar();
    QVERIFY(bar != nullptr);
    QVERIFY(bar->contextBudgetText().contains(QStringLiteral("%")));
    QVERIFY(!bar->runnerStateText().trimmed().isEmpty());
    QVERIFY(bar->runnerStateText().contains(QStringLiteral("Готов")) ||
            bar->runnerStateText().contains(QStringLiteral("Core Runner")));
    QCOMPARE(bar->isDetailsExpanded(), false);
    bar->setDetailsExpanded(true);
    QCOMPARE(bar->isDetailsExpanded(), true);
    QVERIFY(bar->detailsSummaryText().contains(QStringLiteral("[Контекст]")));

    // Multi-turn UI test: Turn 1 (2 parallel reads + reasoning + intermediate text)
    //                   -> Turn 2 (WaitingInput with object options) -> Answer -> Completed
    AiRecordedTurn tParallel;
    tParallel.responseId = QStringLiteral("ui_app02_1");
    tParallel.response.ok = true;
    tParallel.response.reasoning = QStringLiteral("Мысль шага 1: читаю оба документа параллельно");
    tParallel.response.content = QStringLiteral("Запускаю параллельное чтение DOCX и XLSX.");
    tParallel.response.toolCalls = {
        AiToolCall{QStringLiteral("u_doc"), QStringLiteral("inspect_word_structure"),
                   QJsonObject{{QStringLiteral("file_path"), docxPath}}, false, QString()},
        AiToolCall{QStringLiteral("u_xls"), QStringLiteral("inspect_excel_structure"),
                   QJsonObject{{QStringLiteral("file_path"), xlsxPath}}, false, QString()}
    };
    tParallel.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                       {QStringLiteral("content"), tParallel.response.content}};

    AiRecordedTurn tAsk;
    tAsk.responseId = QStringLiteral("ui_app02_2");
    tAsk.response.ok = true;
    tAsk.response.reasoning = QStringLiteral("Мысль шага 2: требуется выбор пользователя");
    tAsk.response.toolCalls = {
        AiToolCall{QStringLiteral("u_ask"), QStringLiteral("ask_user_options"),
                   QJsonObject{{QStringLiteral("question"), QStringLiteral("Сохранить итог?")},
                               {QStringLiteral("choices"), QJsonArray{
                                   QJsonObject{{QStringLiteral("label"), QStringLiteral("Да")}},
                                   QJsonObject{{QStringLiteral("title"), QStringLiteral("Отмена")}}
                               }}},
                   false, QString()}
    };
    tAsk.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                  {QStringLiteral("content"), QString()}};

    AiRecordedTurn tDone;
    tDone.responseId = QStringLiteral("ui_app02_3");
    tDone.response.ok = true;
    tDone.response.reasoning = QStringLiteral("Мысль шага 3: формирую итоговый ответ");
    tDone.response.content = QStringLiteral("Готово по результатам параллельного анализа.");
    tDone.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                   {QStringLiteral("content"), tDone.response.content}};

    pane->setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(
        QList<AiRecordedTurn>{tParallel, tAsk, tDone}));
    pane->submitPromptText(QStringLiteral("Проверь оба документа"), true);

    std::shared_ptr<AiAgentRunner> runner = pane->coreAgentRunner();
    QVERIFY(runner != nullptr);
    QCOMPARE(runner->state(), AiAgentRunState::WaitingInput);
    QCOMPARE(bar->parallelBatchCount(), 1);
    QVERIFY(bar->parallelText().contains(QStringLiteral("2")));
    QVERIFY(bar->runnerStateText().contains(QStringLiteral("Ждёт ответ")));

    QTextBrowser *chatBrowser = pane->findChild<QTextBrowser *>();
    QVERIFY(chatBrowser != nullptr);
    const QString chatMidText = chatBrowser->toPlainText();
    QVERIFY(chatMidText.contains(QStringLiteral("Запускаю параллельное чтение DOCX и XLSX.")));
    QVERIFY(chatMidText.contains(QStringLiteral("Рассуждения")) || chatMidText.contains(QStringLiteral("Мысль шага 1")));
    QVERIFY(chatMidText.contains(QStringLiteral("Сохранить итог?")));

    QFrame *choicesBar = pane->findChild<QFrame *>(QStringLiteral("aiChoicesBar"));
    QVERIFY(choicesBar != nullptr);
    QVERIFY(!choicesBar->isHidden());

    // Answering via chat input seamlessly resumes AiAgentRunner::answer()
    pane->submitPromptText(QStringLiteral("Да"), true);
    QCOMPARE(runner->state(), AiAgentRunState::Completed);
    QCOMPARE(runner->toolTrace().size(), 2);

    const QString chatEndText = chatBrowser->toPlainText();
    QVERIFY(chatEndText.contains(QStringLiteral("Запускаю параллельное чтение DOCX и XLSX.")));
    QVERIFY(chatEndText.contains(QStringLiteral("Готово по результатам параллельного анализа.")));
    QVERIFY(chatEndText.contains(QStringLiteral("Мысль шага 3")) || chatEndText.contains(QStringLiteral("Рассуждения")));

    // Exercise live DAG plan, selective replan, and specialist telemetry updates in UI
    AiPlanStep s1;
    s1.stepId = QStringLiteral("step_doc");
    s1.title = QStringLiteral("Проверка DOCX");
    s1.targetKey = QStringLiteral("doc_branch");
    AiPlanStep s2;
    s2.stepId = QStringLiteral("step_xls");
    s2.title = QStringLiteral("Проверка XLSX");
    s2.targetKey = QStringLiteral("xls_branch");
    runner->setDependencyPlanSteps({s1, s2});
    runner->markDependencyStepDone(QStringLiteral("step_doc"), QStringLiteral("ОК"));
    runner->markDependencyStepDone(QStringLiteral("step_xls"), QStringLiteral("ОК"));
    QCOMPARE(bar->dagPlanText(), QStringLiteral("План: 2/2"));

    runner->replanDependencyTarget(QStringLiteral("doc_branch"));
    QCOMPARE(bar->replanCount(), 1);
    QVERIFY(bar->dagPlanText().contains(QStringLiteral("1/2")));
    QVERIFY(bar->dagPlanText().contains(QStringLiteral("↻1")));

    AiSpecialistTaskRequest specReq;
    specReq.role = AiSpecialistRole::VerificationAuditor;
    specReq.prompt = QStringLiteral("Быстрый аудит");
    AiRecordedTurn specReply;
    specReply.responseId = QStringLiteral("ui_spec_1");
    specReply.response.ok = true;
    specReply.response.content = QStringLiteral("{\"summary\":\"UI специалист ОК\",\"findings_count\":2,\"proposed_actions\":[]}");
    specReply.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                       {QStringLiteral("content"), specReply.response.content}};
    const AiSpecialistProposal specProp = runner->delegateToSpecialist(
        specReq, std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{specReply}));
    QCOMPARE(specProp.findingsCount, 2);
    QCOMPARE(bar->specialistCallCount(), 1);
    QVERIFY2(bar->specialistText().contains(QStringLiteral("(2)")),
             qPrintable(bar->specialistText()));
    QVERIFY(bar->detailsSummaryText().contains(QStringLiteral("UI специалист ОК")));

    // Cancel active WaitingInput run via onStopClicked
    pane->setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{tAsk}));
    pane->submitPromptText(QStringLiteral("Новый запрос для отмены"), true);
    QVERIFY(pane->coreAgentRunner() != runner);
    QCOMPARE(pane->coreAgentRunner()->state(), AiAgentRunState::WaitingInput);
    QVERIFY(QMetaObject::invokeMethod(pane, "onStopClicked", Qt::DirectConnection));
    QCOMPARE(pane->coreAgentRunner()->state(), AiAgentRunState::Cancelled);
    QVERIFY(bar->runnerStateText().contains(QStringLiteral("Отменён")));

    delete pane;
}

void tst_AiDrawingUi::testApp03PlanReviewVerificationDraftRecoveryAndSchedulesUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    // 1. Build genuine edited DOCX pair + identical zero-effect pair + DraftTransaction journal
    const QString beforeDoc = tmp.filePath(QStringLiteral("before_app03.docx"));
    const QString afterDoc = tmp.filePath(QStringLiteral("after_app03.docx"));
    const QString zeroDoc = tmp.filePath(QStringLiteral("zero_app03.docx"));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
        beforeDoc, QStringLiteral("До"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("Исходный текст")}}},
        &err), qPrintable(err));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
        afterDoc, QStringLiteral("После"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("Обновлённый текст ПЗ")}}},
        &err), qPrintable(err));
    QVERIFY(QFile::copy(beforeDoc, zeroDoc));

    // Persist a DraftTransaction journal pointing to afterDoc
    AiDraftTransaction tx;
    const AiRunContext txCtx = AiRunContext::create(
        QStringLiteral("interactive_chat"), AiToolExecutionContext::makeTrustedProgrammatic());
    const QString txDir = tmp.filePath(QStringLiteral("tx"));
    const QString journalDir = tmp.filePath(QStringLiteral("journals"));
    QVERIFY2(tx.begin(txCtx, QStringLiteral("docx"), {}, tmp.filePath(QStringLiteral("final_app03.docx")),
                      txDir, tmp.filePath(QStringLiteral("work")), journalDir, true, &err), qPrintable(err));
    QVERIFY(QFile::remove(tx.stagingPath()) || !QFile::exists(tx.stagingPath()));
    QVERIFY(QFile::copy(afterDoc, tx.stagingPath()));
    QVERIFY2(tx.stageProducedArtifact({}, QStringLiteral("sec-v2"), true, &err), qPrintable(err));
    const QString journalPath = tx.journalFilePath();

    AiStagedAction okAct;
    okAct.id = QStringLiteral("act_ok_docx");
    okAct.toolName = QStringLiteral("update_plot_metadata");
    okAct.summary = QStringLiteral("Обновить метаданные и ПЗ");
    okAct.baseFilePath = beforeDoc;
    okAct.previewFilePath = afterDoc;
    okAct.draftJournalPath = journalPath;
    okAct.arguments = QJsonObject{{QStringLiteral("plot_id"), 101}, {QStringLiteral("code"), QStringLiteral("01-ЭОМ")}};

    AiStagedAction zeroAct;
    zeroAct.id = QStringLiteral("act_zero_docx");
    zeroAct.toolName = QStringLiteral("load_document_file");
    zeroAct.summary = QStringLiteral("Нулевая правка без отличий");
    zeroAct.baseFilePath = beforeDoc;
    zeroAct.previewFilePath = zeroDoc;
    zeroAct.arguments = QJsonObject{{QStringLiteral("file_path"), zeroDoc}, {QStringLiteral("code"), QStringLiteral("02-АТМ")}};

    QList<AiStagedAction> actions{okAct, zeroAct};
    AiPlanReviewDialog dlg(&actions, false);

    // Row 0 passes EditSelfVerificationGate and recovers DraftTransaction receipt
    const AiEditVerificationOutcome verOk = dlg.verificationOutcomeForRow(0);
    QCOMPARE(verOk.passed, true);
    QCOMPARE(verOk.status, QStringLiteral("verified"));
    const AiPublishReceipt rec0 = dlg.recoveredDraftReceiptForRow(0);
    QCOMPARE(rec0.state, AiTransactionState::Staged);
    QVERIFY(!rec0.artifact.sha256.isEmpty());
    QVERIFY(dlg.verificationSummaryText().contains(QStringLiteral("[AiDraftTransaction]")));

    // Row 1 fails EditSelfVerificationGate with rejected_zero_effect -> blocked
    const AiEditVerificationOutcome verZero = dlg.verificationOutcomeForRow(1);
    QCOMPARE(verZero.passed, false);
    QCOMPARE(verZero.status, QStringLiteral("rejected_zero_effect"));
    QCOMPARE(dlg.blockedActionCount(), 1);

    // Quick edit through CorePlanStaging bumps approvalVersion to v2 & requires re-approval
    QCOMPARE(dlg.corePlanSnapshot().approvalVersion, quint64(1));
    QVERIFY2(dlg.applyQuickEditViaCorePlan(0, QJsonObject{{QStringLiteral("code"), QStringLiteral("01-ЭОМ-Изм1")}}, QString(), &err),
             qPrintable(err));
    const AiStagedPlanSnapshot updatedSnap = dlg.corePlanSnapshot();
    QCOMPARE(updatedSnap.approvalVersion, quint64(2));
    QCOMPARE(updatedSnap.requiresReapproval, true);

    // 2. AiSchedulesDialog renders waiting AiRunCheckpoint and triggers resume cleanly
    AiSchedulerManager sched(nullptr, tmp.filePath(QStringLiteral("ui_sched.json")));
    sched.setCheckpointStorageDir(tmp.filePath(QStringLiteral("ui_cp")));
    AiRunCheckpoint cp;
    cp.runId = QStringLiteral("ui_cp_1");
    cp.sessionId = QStringLiteral("ui_sess_1");
    cp.state = AiAgentRunState::WaitingApproval;
    cp.pendingQuestion = QStringLiteral("Ожидает утверждения плана");
    QVERIFY2(sched.saveRunCheckpoint(cp, &err), qPrintable(err));

    AiSchedulesDialog schedDlg(&sched, false);
    QCOMPARE(schedDlg.waitingCheckpointCount(), 1);
    QString resumedSignalRunId;
    QObject::connect(&schedDlg, &AiSchedulesDialog::resumeCheckpointRequested,
                     &schedDlg, [&](const QString &rid) { resumedSignalRunId = rid; });
    QVERIFY2(schedDlg.triggerResumeCheckpoint(QStringLiteral("ui_cp_1"), &err), qPrintable(err));
    QCOMPARE(resumedSignalRunId, QStringLiteral("ui_cp_1"));
}

void tst_AiDrawingUi::testApp04KnowledgeBrowserFts5SearchHistoryAndRollbackUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    const QString dbPath = tmp.filePath(QStringLiteral("ui_kb.sqlite"));
    AiKnowledgeBrowserWidget browser(dbPath);
    browser.setProjectId(42);
    QVERIFY(browser.storageStatusText().contains(QStringLiteral("Хранение: ")));

    AiVersionedKnowledgeEntry v1;
    v1.entryId = QStringLiteral("kzh_concrete");
    v1.projectId = QStringLiteral("42");
    v1.title = QStringLiteral("Класс бетона КЖ-1");
    v1.marks = QStringLiteral("КЖ-1");
    v1.content = QStringLiteral("Принят бетон класса B25 по ГОСТ");
    v1.confirmed = true;
    int assignedVer = 0;
    QVERIFY2(browser.addOrUpdateEntry(v1, &assignedVer, &err), qPrintable(err));
    QCOMPARE(assignedVer, 1);

    AiVersionedKnowledgeEntry v2 = v1;
    v2.content = QStringLiteral("Повышен бетон до B30 по замечанию МГЭ");
    QVERIFY2(browser.addOrUpdateEntry(v2, &assignedVer, &err), qPrintable(err));
    QCOMPARE(assignedVer, 2);

    // Other project entry must stay strictly isolated from project 42 searches
    AiVersionedKnowledgeEntry otherProj;
    otherProj.entryId = QStringLiteral("other_entry");
    otherProj.projectId = QStringLiteral("99");
    otherProj.title = QStringLiteral("Чужой проект бетон");
    otherProj.content = QStringLiteral("Чужой бетон B40");
    otherProj.confirmed = true;
    AiProjectKnowledgeIndex directIdx(dbPath);
    QVERIFY2(directIdx.upsertEntry(otherProj, &assignedVer, &err), qPrintable(err));

    browser.setSearchQuery(QStringLiteral("бетон"));
    QCOMPARE(browser.hitRowCount(), 1);
    QCOMPARE(browser.historyRowCount(), 2);
    QVERIFY(browser.previewText().contains(QStringLiteral("B30")));
    QVERIFY(!browser.previewText().contains(QStringLiteral("B40")));

    // Rollback to v1 restores v1 content in UI preview immediately
    QVERIFY2(browser.rollbackSelectedOrVersion(QStringLiteral("kzh_concrete"), 1, &err), qPrintable(err));
    QVERIFY(browser.previewText().contains(QStringLiteral("B25")));
}

void tst_AiDrawingUi::testApp05OfficeStudioWordRedlineExcelPdfAndVolumeUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    AiOfficeStudioWidget studio;

    // 1) Word & Redline tab
    QString oldDocx, newDocx, sameDocx;
    QVERIFY2(AiTestFixtures::buildR04DocxPair(tmp.path(), oldDocx, newDocx, sameDocx, &err), qPrintable(err));
    QVERIFY2(studio.inspectWordFile(oldDocx, &err), qPrintable(err));
    QVERIFY(!studio.wordSummaryText().isEmpty());

    const QString redlineOut = tmp.filePath(QStringLiteral("ui_redline.docx"));
    AiWordRedlineResult redlineRes;
    QVERIFY2(studio.compareAndGenerateRedline(oldDocx, newDocx, redlineOut, &redlineRes),
             qPrintable(redlineRes.error));
    QVERIFY(redlineRes.ok);
    QVERIFY(QFileInfo::exists(redlineOut));
    QVERIFY(studio.wordSummaryText().contains(QStringLiteral("Redline")));

    // 2) Excel formula eval + cell edit recalc tab
    const QString xlsxIn = tmp.filePath(QStringLiteral("ui_calc.xlsx"));
    const QString xlsxOut = tmp.filePath(QStringLiteral("ui_calc_out.xlsx"));
    const QString sheetXml = QStringLiteral(
        "<row r=\"1\"><c r=\"A1\" t=\"inlineStr\"><is><t>Name</t></is></c><c r=\"B1\" t=\"inlineStr\"><is><t>Val</t></is></c></row>"
        "<row r=\"2\"><c r=\"A2\" t=\"inlineStr\"><is><t>A</t></is></c><c r=\"B2\"><v>10</v></c></row>"
        "<row r=\"3\"><c r=\"A3\" t=\"inlineStr\"><is><t>B</t></is></c><c r=\"B3\"><v>20</v></c></row>"
        "<row r=\"4\"><c r=\"A4\" t=\"inlineStr\"><is><t>Sum</t></is></c><c r=\"B4\"><f>SUM(B2:B3)</f><v>30</v></c></row>");
    QVERIFY2(AiTestFixtures::writeMinimalXlsx(xlsxIn, QStringLiteral("Spec"), sheetXml, &err), qPrintable(err));

    AiExcelWorkbookEvalReport evalRep;
    QVERIFY2(studio.evaluateExcelFile(xlsxIn, &evalRep, &err), qPrintable(err));
    QVERIFY(studio.excelRowCount() >= 1);

    AiExcelTargetedEditResult editRes;
    QVERIFY2(studio.applyExcelCellEdit(xlsxIn, xlsxOut, QStringLiteral("Spec"), QStringLiteral("B2"), 50.0, &editRes),
             qPrintable(editRes.error));
    QVERIFY(editRes.ok);
    QVERIFY(QFileInfo::exists(xlsxOut));
    QCOMPARE(editRes.afterEval.cellsByAddress.value(QStringLiteral("Spec!B4")).computed.numberValue, 70.0);

    // 3) PDF pages tab (load 2 pages and switch page 0 -> 1)
    auto writeTextTwoPagePdf = [&](const QString &pdfPath) -> bool {
        QList<QByteArray> objects(6);
        const QByteArray s1("BT /F1 12 Tf 72 720 Td (Page One Alpha) Tj ET\n");
        const QByteArray s2("BT /F1 12 Tf 72 720 Td (Page Two Beta) Tj ET\n");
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
    const QString pdfPath = tmp.filePath(QStringLiteral("ui_pages.pdf"));
    QVERIFY(writeTextTwoPagePdf(pdfPath));

    QVERIFY2(studio.loadPdfFile(pdfPath, QString(), false, &err), qPrintable(err));
    QCOMPARE(studio.pdfPageCount(), 2);
    QCOMPARE(studio.currentPdfPageIndex(), 0);
    QVERIFY(studio.selectPdfPageIndex(1));
    QCOMPARE(studio.currentPdfPageIndex(), 1);
    QVERIFY(studio.pdfPageText().contains(QStringLiteral("Two")) || studio.pdfPageText().contains(QStringLiteral("Beta")));

    // 4) Volume Release assembler tab
    studio.setActiveTab(3);
    studio.addVolumeFile(pdfPath, QStringLiteral("КЖ"), QStringLiteral("Чертеж PDF"));
    const QString volOutDir = tmp.filePath(QStringLiteral("ui_volume"));
    AiVolumeReleaseResult volRes;
    QVERIFY2(studio.assembleVolumeRelease(QStringLiteral("КЖ-02"), QStringLiteral("Проект UI"),
                                          volOutDir, QStringLiteral("release_ui"), &volRes),
             qPrintable(volRes.error));
    QVERIFY(volRes.ok);
    QVERIFY(QFileInfo::exists(volRes.volumePdfPath));
    QVERIFY(QFileInfo::exists(volRes.manifestJsonPath));
    QVERIFY(studio.volumeSummaryText().contains(QStringLiteral("release_ui")));
}

void tst_AiDrawingUi::testApp06DrawingStudioSnapModesLayersAndDynamicSnapsUi()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dwgPath = tmp.filePath(QStringLiteral("app06_studio.dwg"));

    AiAgentService svc;
    const QJsonObject built = svc.executeTool(QStringLiteral("build_dwg_drawing"), QJsonObject{
        {QStringLiteral("output_path"), dwgPath},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("LAY_KEEP")}, {QStringLiteral("p1"), QJsonArray{0.0, 0.0}}, {QStringLiteral("p2"), QJsonArray{3.0, 4.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("LAY_HIDE")}, {QStringLiteral("p1"), QJsonArray{1.5, -1.0}}, {QStringLiteral("p2"), QJsonArray{1.5, 2.1}}}
        }}
    }, AiToolExecutionContext::makeTrustedProgrammatic());
    QVERIFY2(built.value(QStringLiteral("ok")).toBool(),
             qPrintable(QJsonDocument(built).toJson(QJsonDocument::Compact)));

    const QJsonObject scResp = AiDwgEngine::renderDwgInteractiveScene(QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("output_dir"), tmp.filePath(QStringLiteral("scene_init"))},
        {QStringLiteral("max_snap_points"), 2}
    });
    QVERIFY2(scResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QJsonDocument(scResp).toJson(QJsonDocument::Compact)));

    const AiDrawingScene initialScene = AiDrawingScene::fromJson(
        scResp.value(QStringLiteral("result")).toObject(), dwgPath, 0, QStringLiteral("APP06 Studio"));
    QVERIFY(initialScene.valid);
    QCOMPARE(initialScene.snapPointsTruncated, true);
    QVERIFY(initialScene.documentSha256.size() == 64);

    AiDrawingMarkupDialog dlg(initialScene, tmp.path(), false);
    // Snap completeness warning & layer counts appear in Studio meta bar
    QVERIFY(dlg.sceneMetaText().contains(QStringLiteral("Привязки неполные")));
    QVERIFY(dlg.knownLayerCount() >= 2);

    // Switching OSNAP modes & space filter updates dynamic snap kind set
    dlg.setOsnapMode(1); // Проекции (Near/Perp)
    QCOMPARE(dlg.activeDynamicSnapKinds(), QStringList({QStringLiteral("nearest"), QStringLiteral("perpendicular")}));
    dlg.setOsnapMode(2); // Пересечения (Int)
    QCOMPARE(dlg.activeDynamicSnapKinds(), QStringList({QStringLiteral("intersection")}));
    dlg.setOsnapSpaceFilter(QStringLiteral("M"));

    // Dynamic snap query validates F02 revision match against scene documentSha256
    AiDrawingDynamicSnapResult dynRes;
    QVERIFY2(dlg.queryDynamicSnapsAtWorldPoint(QPointF(0.0, 5.0), 3.1,
                                               {QStringLiteral("nearest"), QStringLiteral("perpendicular")},
                                               &dynRes, &err),
             qPrintable(err));
    QCOMPARE(dynRes.candidates.size(), 2);
    QVERIFY(qAbs(dynRes.candidates.first().point.x() - 2.4) < 1e-4);

    // Hiding a layer reloads scene and removes entities of that layer from pickables
    QSignalSpy reloadSpy(&dlg, &AiDrawingMarkupDialog::sceneReloadFinished);
    dlg.setHiddenLayers({QStringLiteral("LAY_HIDE")}, true);
    QVERIFY2(reloadSpy.wait(15000), "Timed out waiting for Studio layer reload");
    QCOMPARE(reloadSpy.takeFirst().at(0).toBool(), true);
    QCOMPARE(dlg.hiddenLayers(), QStringList({QStringLiteral("LAY_HIDE")}));
    for (const AiDrawingPickable &pk : dlg.scene().pickables) {
        QVERIFY(pk.layer.compare(QStringLiteral("LAY_HIDE"), Qt::CaseInsensitive) != 0);
    }
}

void tst_AiDrawingUi::testEval02DiagnosticsStudioUiTabsHistoryBaselineAndInspector()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString reportsDir = tmp.filePath(QStringLiteral("eval_reports"));
    const QString customCasesDir = tmp.filePath(QStringLiteral("custom_cases"));
    QVERIFY(QDir().mkpath(reportsDir));
    QVERIFY(QDir().mkpath(customCasesDir));

    // 1. Custom case saved in customCasesDir must appear in AiEvalDialog case table
    AiEvalCustomCaseSpec cs;
    cs.id = QStringLiteral("custom_ui_smoke");
    cs.title = QStringLiteral("Пользовательский UI тест");
    cs.prompts = QStringList{QStringLiteral("Проверь расчёт")};
    QString err;
    QVERIFY2(AiEvalStore::saveCustomCase(cs, customCasesDir, nullptr, &err), qPrintable(err));

    // 2. Seed two saved runs: one Golden Baseline and one Candidate with 1 regression + 1 pass
    const QString dummyArtifact = tmp.filePath(QStringLiteral("knife_ref.dwg"));
    {
        QFile af(dummyArtifact);
        QVERIFY(af.open(QIODevice::WriteOnly));
        af.write("DWG_PLACEHOLDER");
    }

    auto makeCase = [&](const QString &id, bool pass, int chkP, int chkT, qint64 llmMs, const QString &reason) {
        AiEvalCaseReport r;
        r.caseId = id;
        r.title = id;
        r.category = QStringLiteral("Test");
        r.passed = pass;
        r.checksPassed = chkP;
        r.checksTotal = chkT;
        r.checks << AiEvalCheckResult{QStringLiteral("check_1"), pass, QStringLiteral("detail")};
        r.stepsCount = 2;
        r.toolCallsCount = 1;
        r.promptTokens = 800;
        r.completionTokens = 160;
        r.llmElapsedMs = llmMs;
        r.toolsElapsedMs = 200;
        r.elapsedMs = llmMs + 200;
        r.finalAnswer = QStringLiteral("Готовый ответ для ") + id;
        r.generatedArtifacts << dummyArtifact;
        r.trace << AiEvalToolTrace{1, 1, QStringLiteral("calculate_engineering"), QJsonObject{}, {}, true, false, QStringLiteral("OK"), QString(), 200};
        r.llmTrace << AiEvalLlmCallTrace{1, 1, 220, llmMs, 800, 160, 200, 0.004, static_cast<int>(reason.size()), reason, 1, false, QString(), true, QString()};
        return r;
    };

    AiEvalSuiteReport baseRun;
    baseRun.runId = QStringLiteral("base_ui_01");
    baseRun.modelName = QStringLiteral("antigravity-ref");
    baseRun.providerName = QStringLiteral("Baseline");
    baseRun.startedAt = QDateTime(QDate(2026, 12, 17), QTime(10, 0, 0));
    baseRun.finishedAt = QDateTime(QDate(2026, 12, 17), QTime(10, 0, 15));
    baseRun.cases << makeCase(QStringLiteral("word_table_and_frame"), true, 3, 3, 4000, QStringLiteral("Ref CoT step A"))
                  << makeCase(QStringLiteral("cot_loop_resistance_table_calc"), true, 3, 3, 4500, QStringLiteral("Ref CoT step B"));
    QVERIFY2(AiEvalStore::saveRun(baseRun, reportsDir, &err), qPrintable(err));
    QVERIFY2(AiEvalStore::setRunBaseline(baseRun.jsonReportPath, true, QStringLiteral("Antigravity Ref"), &err), qPrintable(err));

    AiEvalSuiteReport candRun;
    candRun.runId = QStringLiteral("cand_ui_02");
    candRun.modelName = QStringLiteral("cand-fast");
    candRun.providerName = QStringLiteral("Candidate");
    candRun.startedAt = QDateTime(QDate(2026, 12, 17), QTime(10, 5, 0));
    candRun.finishedAt = QDateTime(QDate(2026, 12, 17), QTime(10, 5, 8));
    candRun.cases << makeCase(QStringLiteral("word_table_and_frame"), true, 3, 3, 2000, QStringLiteral("Fast CoT A"))
                  << makeCase(QStringLiteral("cot_loop_resistance_table_calc"), false, 1, 3, 2200, QStringLiteral("Fast CoT B"));
    QVERIFY2(AiEvalStore::saveRun(candRun, reportsDir, &err), qPrintable(err));

    // 3. Construct AiEvalDialog against temporary dirs
    AiProviderProfile p1;
    p1.id = QStringLiteral("ollama_1");
    p1.displayName = QStringLiteral("Local Ollama 1");
    p1.provider = AiProviderType::Ollama;
    p1.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
    p1.model = QStringLiteral("qwen2.5:14b");

    AiProviderProfile p2 = p1;
    p2.id = QStringLiteral("ollama_2");
    p2.displayName = QStringLiteral("Local Ollama 2");
    p2.model = QStringLiteral("deepseek-r1:14b");

    AiEvalRunConfig initCfg;
    initCfg.profile = p1;
    initCfg.outputDir = reportsDir;
    initCfg.customCasesDir = customCasesDir;

    AiAgentService svc;
    AiEvalDialog dlg(&svc, initCfg, nullptr, {p1, p2}, 0);

    // 4. Verify case list, preset selection, search filter, history, baseline comparison & trace inspector
    QVERIFY(dlg.visibleCaseCount() >= 46);
    dlg.applyPresetById(QStringLiteral("smoke_fast"));
    QCOMPARE(dlg.checkedCaseCount(), 6);

    dlg.setSearchFilter(QStringLiteral("dwg_mech_1to1_part_gost"));
    QCOMPARE(dlg.visibleCaseCount(), 1);
    dlg.setSearchFilter(QString());
    QVERIFY(dlg.visibleCaseCount() >= 46);

    QCOMPARE(dlg.historyRunCount(), 2);
    QVERIFY(dlg.selectBaselineByRunId(QStringLiteral("base_ui_01")));
    QCOMPARE(dlg.comparisonDeltaRowCount(), 2);
    const QString cmpSummary = dlg.comparisonSummaryText();
    QVERIFY(cmpSummary.contains(QStringLiteral("Antigravity Ref")));
    QVERIFY(cmpSummary.contains(QStringLiteral("-1")));

    QVERIFY(dlg.inspectRunByJsonPath(baseRun.jsonReportPath));
    const QString inspTrace = dlg.inspectorTraceText();
    QVERIFY(inspTrace.contains(QStringLiteral("Ref CoT step A")));
    QVERIFY(inspTrace.contains(QStringLiteral("calculate_engineering")));
    QVERIFY(inspTrace.contains(QStringLiteral("Готовый ответ для word_table_and_frame")));

    // EVAL03 checks: compact rows, Efficiency Index header tooltip, metrics help HTML & formatted inspector HTML
    QVERIFY(dlg.caseTableRowHeight() <= 28);
    QVERIFY(dlg.historyColumnToolTip(6).contains(QStringLiteral("60%")));
    const QString helpHtml = AiEvalDialog::metricsHelpHtml(false);
    QVERIFY(helpHtml.contains(QStringLiteral("Индекс")) && helpHtml.contains(QStringLiteral("TTFT")));
    const QString inspHtml = dlg.inspectorDialogHtml();
    QVERIFY(inspHtml.contains(QStringLiteral("<table")) &&
            inspHtml.contains(QStringLiteral("Ref CoT step A")) &&
            inspHtml.contains(QStringLiteral("calculate_engineering")) &&
            inspHtml.contains(QStringLiteral("Готовый ответ для word_table_and_frame")));

    // 5. Offline single-case run + sequential A/B batch execution under LocalPilot (zero network)
    const AiScopedRuntimeProfile localPilot(AiRuntimeProfile::LocalPilot);
    dlg.startSingleCaseById(QStringLiteral("cot_loop_resistance_table_calc"));
    QTRY_COMPARE_WITH_TIMEOUT(dlg.pendingBatchCount(), 0, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(dlg.historyRunCount(), 3, 5000);
    QVERIFY(dlg.liveTranscriptHtml().contains(QStringLiteral("Запуск 1/1")));

    AiEvalRunConfig b1 = initCfg;
    b1.selectedCaseIds = {QStringLiteral("cot_loop_resistance_table_calc")};
    b1.reasoningEffort = AiReasoningEffort::Low;
    b1.runTag = QStringLiteral("batch_low");

    AiEvalRunConfig b2 = initCfg;
    b2.profile = p2;
    b2.selectedCaseIds = {QStringLiteral("cot_loop_resistance_table_calc")};
    b2.reasoningEffort = AiReasoningEffort::High;
    b2.runTag = QStringLiteral("batch_high");

    dlg.enqueueBatchConfigs({b1, b2});
    QTRY_COMPARE_WITH_TIMEOUT(dlg.pendingBatchCount(), 0, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(dlg.historyRunCount(), 5, 5000);

    // 6. CLI03: Delete button exists & deleteRunByJsonPath removes a run from disk, history table, and inspector
    auto *delHistBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiEvalDeleteRunBtn"));
    QVERIFY(delHistBtn);
    QString delErr;
    QVERIFY2(dlg.deleteRunByJsonPath(candRun.jsonReportPath, &delErr), qPrintable(delErr));
    QCOMPARE(dlg.historyRunCount(), 4);
    QVERIFY(!QFileInfo::exists(candRun.jsonReportPath));
}

void tst_AiDrawingUi::testSettingsEmptyProfilesKeyboardAndCliTemplates()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Fresh QSettings starts with 0 profiles (not 10+ auto-populated presets), and roundtrips 0 profiles cleanly
    {
        QSettings freshSettings(tmp.filePath(QStringLiteral("fresh.ini")), QSettings::IniFormat);
        int activeIdx = 99;
        int helperIdx = 99;
        const QList<AiProviderProfile> loaded = AiSettingsDialog::loadProfilesFromSettings(freshSettings, activeIdx, helperIdx);
        QCOMPARE(loaded.size(), 0);
        QCOMPARE(activeIdx, -1);
        QCOMPARE(helperIdx, -1);

        AiSettingsDialog::saveProfilesToSettings(freshSettings, {}, -1, -1);
        freshSettings.sync();
        int activeIdx2 = 99;
        int helperIdx2 = 99;
        const QList<AiProviderProfile> reloaded = AiSettingsDialog::loadProfilesFromSettings(freshSettings, activeIdx2, helperIdx2);
        QCOMPARE(reloaded.size(), 0);
        QCOMPARE(activeIdx2, -1);
        QCOMPARE(helperIdx2, -1);
    }

    // 2. Open AiSettingsDialog with 0 profiles: list is empty, empty banner visible, CLI templates available
    AiSettingsData emptyData;
    AiSettingsDialog dlg(emptyData);
    dlg.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dlg));

    auto *list = dlg.findChild<QListWidget *>(QStringLiteral("aiSettingsProfilesList"));
    auto *emptyLbl = dlg.findChild<QLabel *>(QStringLiteral("aiSettingsEmptyStateLabel"));
    auto *addBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiSettingsAddProfileBtn"));
    auto *keyRowWidget = dlg.findChild<QWidget *>(QStringLiteral("aiSettingsKeyRowWidget"));
    auto *nameEdit = dlg.findChild<QLineEdit *>(QStringLiteral("aiSettingsProfileNameEdit"));
    auto *statusEdit = dlg.findChild<QPlainTextEdit *>(QStringLiteral("aiSettingsTestStatusEdit"));
    auto *copyStatusBtn = dlg.findChild<QToolButton *>(QStringLiteral("aiSettingsCopyStatusBtn"));
    QVERIFY(list && emptyLbl && addBtn && keyRowWidget && nameEdit && statusEdit && copyStatusBtn);
    QVERIFY(statusEdit->isReadOnly());
    QVERIFY(statusEdit->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
    QVERIFY(list->count() == 0);
    QVERIFY(emptyLbl->isVisible());

    QMenu *addMenu = addBtn->menu();
    QVERIFY(addMenu);
    QAction *claudeAct = nullptr;
    QAction *codexAct = nullptr;
    QAction *geminiAct = nullptr;
    for (QAction *a : addMenu->actions()) {
        const QString id = a->data().toString();
        if (id == QLatin1String("claude_cli")) claudeAct = a;
        else if (id == QLatin1String("codex_cli")) codexAct = a;
        else if (id == QLatin1String("antigravity_cli")) geminiAct = a;
    }
    QVERIFY(claudeAct && codexAct && geminiAct);

    // Add Claude CLI & Codex CLI
    claudeAct->trigger();
    QCOMPARE(list->count(), 1);
    QVERIFY(!emptyLbl->isVisible());
    QVERIFY(!keyRowWidget->isVisible()); // CLI providers hide API key row

    codexAct->trigger();
    QCOMPARE(list->count(), 2);
    QVERIFY(AiSettingsDialog::isProfileReadyForChat(dlg.resultData().profiles.at(0)));
    QVERIFY(AiSettingsDialog::isProfileReadyForChat(dlg.resultData().profiles.at(1)));

    // 3. Keyboard editing on profiles list: Alt+Up reorder, Down, Ctrl+D duplicate, F2 rename focus, Space activate, Delete down to 0
    list->setFocus();
    list->setCurrentRow(1); // Codex CLI
    QTest::keyClick(list, Qt::Key_Up, Qt::AltModifier);
    QCOMPARE(list->currentRow(), 0);
    QCOMPARE(dlg.resultData().profiles.at(0).provider, AiProviderType::CodexCli);

    QTest::keyClick(list, Qt::Key_Down, Qt::AltModifier);
    QCOMPARE(list->currentRow(), 1);
    QCOMPARE(dlg.resultData().profiles.at(0).provider, AiProviderType::ClaudeCli);

    QTest::keyClick(list, Qt::Key_D, Qt::ControlModifier);
    QCOMPARE(list->count(), 3);

    list->setCurrentRow(2);
    list->setFocus();
    QTest::keyClick(list, Qt::Key_Space);
    QCOMPARE(dlg.resultData().activeProfileIndex, 2);

    list->setFocus();
    QTest::keyClick(list, Qt::Key_F2);
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(nameEdit));

    list->setFocus();
    QTest::keyClick(list, Qt::Key_Delete);
    QCOMPARE(list->count(), 2);
    QTest::keyClick(list, Qt::Key_Delete);
    QCOMPARE(list->count(), 1);
    QTest::keyClick(list, Qt::Key_Delete);
    QCOMPARE(list->count(), 0);
    QVERIFY(emptyLbl->isVisible());
    QVERIFY(dlg.resultData().profiles.isEmpty());

    // 4. AiChatSessionPane starts safely with 0 profiles without crashing or injecting unused presets
    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, emptyData, false, AiExecutionMode::PlanStaging, QString(), nullptr);
    QSignalSpy settingsSpy(&pane, &AiChatSessionPane::settingsRequested);
    const auto combos = pane.findChildren<QComboBox *>();
    bool foundEmptyItem = false;
    for (QComboBox *cb : combos) {
        if (cb->count() == 1 && cb->itemData(0).toString() == QLatin1String("__manage_profiles__")) {
            foundEmptyItem = true;
            break;
        }
    }
    QVERIFY(foundEmptyItem);
    auto *privLbl = pane.findChild<QLabel *>(QStringLiteral("aiPrivacyStatusLabel"));
    QVERIFY(privLbl);
    QVERIFY(privLbl->text().contains(QStringLiteral("Нет профиля")));
    Q_UNUSED(settingsSpy);
}

void tst_AiDrawingUi::testAttachedLocalFolderSaveResolutionAndExecution()
{
    QTemporaryDir attachedDir;
    QTemporaryDir outsideDir;
    QVERIFY(attachedDir.isValid());
    QVERIFY(outsideDir.isValid());

    const QStringList attached{attachedDir.path()};
    QString resolved;
    QString err;

    // 1. Relative path inside attached folder resolves cleanly inside first attached folder
    QVERIFY2(AiChatSessionPane::resolveAttachedLocalOutputPath(
                 QStringLiteral("01_AR/AR_01_Plan_1F.dwg"), attached, &resolved, &err),
             qPrintable(err));
    const QString expectedPrefix = QDir::cleanPath(QFileInfo(attachedDir.path()).canonicalFilePath()) + QLatin1Char('/');
    QVERIFY(resolved.startsWith(expectedPrefix, Qt::CaseInsensitive));
    QVERIFY(resolved.endsWith(QStringLiteral("/01_AR/AR_01_Plan_1F.dwg"), Qt::CaseInsensitive));

    // 2. Path traversal and external paths are strictly rejected
    QString dummy;
    QVERIFY(!AiChatSessionPane::resolveAttachedLocalOutputPath(QStringLiteral("../escape.dwg"), attached, &dummy, &err));
    QVERIFY(!err.isEmpty());
    QVERIFY(!AiChatSessionPane::resolveAttachedLocalOutputPath(
        QDir(outsideDir.path()).filePath(QStringLiteral("external.dwg")), attached, &dummy, &err));
    QVERIFY(!AiChatSessionPane::resolveAttachedLocalOutputPath(QString(), attached, &dummy, &err));
    QVERIFY(!AiChatSessionPane::resolveAttachedLocalOutputPath(QStringLiteral("01_AR/file.dwg"), QStringList(), &dummy, &err));

    // 3. Atomic save creates missing subdirectory, writes draft v1, then overwrites with draft v2
    const QString draftV1 = QDir(outsideDir.path()).filePath(QStringLiteral("draft_v1.dwg"));
    const QString draftV2 = QDir(outsideDir.path()).filePath(QStringLiteral("draft_v2.dwg"));
    {
        QFile f1(draftV1);
        QVERIFY(f1.open(QIODevice::WriteOnly));
        f1.write("DWG_DRAFT_V1");
    }
    {
        QFile f2(draftV2);
        QVERIFY(f2.open(QIODevice::WriteOnly));
        f2.write("DWG_DRAFT_V2_UPDATED");
    }

    QVERIFY2(AiChatSessionPane::executeLocalFileSaveAction(draftV1, resolved, attached, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(resolved));
    {
        QFile fRead(resolved);
        QVERIFY(fRead.open(QIODevice::ReadOnly));
        QCOMPARE(fRead.readAll(), QByteArray("DWG_DRAFT_V1"));
    }

    QVERIFY2(AiChatSessionPane::executeLocalFileSaveAction(draftV2, resolved, attached, &err), qPrintable(err));
    {
        QFile fRead(resolved);
        QVERIFY(fRead.open(QIODevice::ReadOnly));
        QCOMPARE(fRead.readAll(), QByteArray("DWG_DRAFT_V2_UPDATED"));
    }

    // 4. Rejects missing draft source or target outside attached folder
    QVERIFY(!AiChatSessionPane::executeLocalFileSaveAction(
        QDir(outsideDir.path()).filePath(QStringLiteral("missing.dwg")), resolved, attached, &err));
    QVERIFY(!AiChatSessionPane::executeLocalFileSaveAction(
        draftV1, QDir(outsideDir.path()).filePath(QStringLiteral("escape.dwg")), attached, &err));
}

void tst_AiDrawingUi::testChatPaneUxAttachCollapseStagingBusyAndFinalPreviewDedup()
{
    QTemporaryDir folderDir;
    QVERIFY(folderDir.isValid());
    {
        QFile f(QDir(folderDir.path()).filePath(QStringLiteral("brief.md")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("# Brief\n");
    }

    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging, QString(), nullptr);
    pane.resize(900, 700);
    pane.show();

    // 1. Collapsible attachment bar
    pane.attachLocalFolders(QStringList{folderDir.path()});
    auto *attachBar = pane.mAttachBar;
    auto *bodyWidget = pane.findChild<QWidget *>(QStringLiteral("aiAttachBodyWidget"));
    auto *collapseBtn = pane.findChild<QToolButton *>(QStringLiteral("aiAttachCollapseBtn"));
    QVERIFY(attachBar && bodyWidget && collapseBtn);
    QVERIFY(!attachBar->isHidden());
    QVERIFY(!bodyWidget->isHidden());
    QCOMPARE(pane.mAttachBarCollapsed, false);

    QTest::mouseClick(collapseBtn, Qt::LeftButton);
    QCOMPARE(pane.mAttachBarCollapsed, true);
    QVERIFY(bodyWidget->isHidden());
    QVERIFY(pane.mAttachActionsBtn->isHidden());

    QTest::mouseClick(collapseBtn, Qt::LeftButton);
    QCOMPARE(pane.mAttachBarCollapsed, false);
    QVERIFY(!bodyWidget->isHidden());
    QVERIFY(!pane.mAttachActionsBtn->isHidden());

    // 2. Plan Review bar stays hidden while mBusy == true and appears with local-save wording once idle
    pane.setBusy(true);
    AiStagedAction stagedAct;
    stagedAct.id = QStringLiteral("act1");
    stagedAct.toolName = QStringLiteral("save_local_file");
    stagedAct.arguments = QJsonObject{
        {QStringLiteral("file_path"), QStringLiteral("C:/Temp/aicore_ai/draft_final.dwg")},
        {QStringLiteral("target_path"), QDir(folderDir.path()).filePath(QStringLiteral("01_AR/AR_01_Plan_1F.dwg"))}
    };
    stagedAct.summary = QStringLiteral("Сохранить план 1 этажа");
    pane.upsertStagedUploadAction(stagedAct, QStringLiteral("C:/Temp/aicore_ai/draft_v1.dwg"));
    QVERIFY(pane.mStagingBar->isHidden());

    pane.setBusy(false);
    QVERIFY(!pane.mStagingBar->isHidden());
    QVERIFY(pane.mStagingLabel->text().contains(QStringLiteral("в прикреплённую папку")));

    // 3. Final preview deduplication across iterative rebuild/edit chain for same local target
    const QString targetKeyAr1 = QStringLiteral("local:%1")
        .arg(QDir::cleanPath(QDir(folderDir.path()).filePath(QStringLiteral("01_AR/AR_01_Plan_1F.dwg"))).toLower());
    const QString targetKeyAr2 = QStringLiteral("local:%1")
        .arg(QDir::cleanPath(QDir(folderDir.path()).filePath(QStringLiteral("01_AR/AR_02_Plan_2F.dwg"))).toLower());

    // Step A: initial build of AR_01 -> draft_1
    pane.recordTurnFinalVisualsAndFiles(
        QStringLiteral("build_dwg_drawing"),
        {AiChatImageItem{QStringLiteral("C:/Temp/v1_sheet.png"), QStringLiteral("v1"), QStringLiteral("build_dwg_drawing"),
                         targetKeyAr1, false, QStringLiteral("C:/Temp/aicore_ai/draft_v1.dwg"), QString(), 0}},
        {AiChatFileCard{QStringLiteral("C:/Temp/aicore_ai/draft_v1.dwg"), QStringLiteral("AR_01 v1"), QStringLiteral("dwg"), 100, targetKeyAr1}},
        QString(),
        {targetKeyAr1});

    // Step B: modify AR_01 draft_v1 -> draft_v2 (targetKey inherited from srcInputPath)
    pane.recordTurnFinalVisualsAndFiles(
        QStringLiteral("modify_dwg_geometry"),
        {AiChatImageItem{QStringLiteral("C:/Temp/v2_sheet.png"), QStringLiteral("v2"), QStringLiteral("modify_dwg_geometry"),
                         QString(), false, QStringLiteral("C:/Temp/aicore_ai/draft_v2.dwg"), QString(), 0}},
        {AiChatFileCard{QStringLiteral("C:/Temp/aicore_ai/draft_v2.dwg"), QStringLiteral("AR_01 v2"), QStringLiteral("dwg"), 120, QString()}},
        QStringLiteral("C:/Temp/aicore_ai/draft_v1.dwg"),
        {});

    // Step C: final clean build of AR_01 -> draft_final (matches active staged save_local_file)
    pane.recordTurnFinalVisualsAndFiles(
        QStringLiteral("build_dwg_drawing"),
        {AiChatImageItem{QStringLiteral("C:/Temp/final_sheet.png"), QStringLiteral("final"), QStringLiteral("build_dwg_drawing"),
                         targetKeyAr1, false, QStringLiteral("C:/Temp/aicore_ai/draft_final.dwg"), QString(), 0}},
        {AiChatFileCard{QStringLiteral("C:/Temp/aicore_ai/draft_final.dwg"), QStringLiteral("AR_01 final"), QStringLiteral("dwg"), 150, targetKeyAr1}},
        QString(),
        {targetKeyAr1});

    // Distinct second drawing AR_02 must NOT be wiped out
    pane.recordTurnFinalVisualsAndFiles(
        QStringLiteral("build_dwg_drawing"),
        {AiChatImageItem{QStringLiteral("C:/Temp/ar2_sheet.png"), QStringLiteral("AR2"), QStringLiteral("build_dwg_drawing"),
                         targetKeyAr2, false, QStringLiteral("C:/Temp/aicore_ai/ar2.dwg"), QString(), 0}},
        {AiChatFileCard{QStringLiteral("C:/Temp/aicore_ai/ar2.dwg"), QStringLiteral("AR_02"), QStringLiteral("dwg"), 140, targetKeyAr2}},
        QString(),
        {targetKeyAr2});

    QCOMPARE(pane.mTurnFinalFiles.size(), 2);
    QCOMPARE(pane.mTurnFinalImages.size(), 2);
    QCOMPARE(pane.mTurnFinalFiles[0].filePath, QStringLiteral("C:/Temp/aicore_ai/draft_final.dwg"));
    QCOMPARE(pane.mTurnFinalFiles[1].filePath, QStringLiteral("C:/Temp/aicore_ai/ar2.dwg"));
    QCOMPARE(pane.mTurnFinalImages[0].filePath, QStringLiteral("C:/Temp/final_sheet.png"));
    QCOMPARE(pane.mTurnFinalImages[1].filePath, QStringLiteral("C:/Temp/ar2_sheet.png"));
}

void tst_AiDrawingUi::testUi01AgentFirstMainWindowAndToolMenus()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString docxPath = tmp.filePath(QStringLiteral("session_note.docx"));
    const QString dwgPath = tmp.filePath(QStringLiteral("session_plan.dwg"));
    QString err;
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
        docxPath, QStringLiteral("Session Note"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("Содержимое")}}},
        &err), qPrintable(err));
    {
        QFile f(dwgPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("AC1027");
        f.close();
    }

    IAiHostBridge *prevHost = AiHostRegistry::hasCustomHost() ? AiHostRegistry::host() : nullptr;
    struct HostRestoreGuard {
        IAiHostBridge *prev = nullptr;
        ~HostRestoreGuard() { AiHostRegistry::setHost(prev); }
    } hostGuard{prevHost};

    AiStandaloneHostBridge::install();

    // 1. Standard mode: Agent-First central splitter (WorkspaceExplorer + AiChatDockWidget), zero central QTabWidget
    {
        AiStandaloneMainWindow win;
        win.show();
        QVERIFY(QTest::qWaitForWindowExposed(&win));

        QSplitter *splitter = win.centralSplitter();
        QVERIFY(splitter != nullptr);
        QCOMPARE(win.centralWidget(), static_cast<QWidget *>(splitter));
        QCOMPARE(splitter->count(), 2);
        QCOMPARE(splitter->widget(0), static_cast<QWidget *>(win.workspaceExplorer()));
        QCOMPARE(splitter->widget(1), static_cast<QWidget *>(win.chatDock()));
        QVERIFY(win.centralWidget()->findChildren<QTabWidget *>().isEmpty());

        QVERIFY(!win.changeRegisterDialog());
        QVERIFY(!win.securityAuditDialog());
        QVERIFY(!win.knowledgeBrowserDialog());
        QVERIFY(!win.officeStudioDialog());

        auto *toolsMenu = win.findChild<QMenu *>(QStringLiteral("aiToolsMenu"));
        auto *serviceMenu = win.findChild<QMenu *>(QStringLiteral("aiServiceMenu"));
        auto *securitySub = win.findChild<QMenu *>(QStringLiteral("aiSecuritySubMenu"));
        QVERIFY(toolsMenu && serviceMenu && securitySub);
        QCOMPARE(securitySub->parent(), static_cast<QObject *>(serviceMenu));

        auto *changeAct = win.findChild<QAction *>(QStringLiteral("aiActionChangeRegister"));
        auto *kbAct = win.findChild<QAction *>(QStringLiteral("aiActionKnowledgeBrowser"));
        auto *officeAct = win.findChild<QAction *>(QStringLiteral("aiActionOfficeStudio"));
        auto *volumeAct = win.findChild<QAction *>(QStringLiteral("aiActionVolumeAssembler"));
        auto *secAuditAct = win.findChild<QAction *>(QStringLiteral("aiActionSecurityAudit"));
        auto *privacyAct = win.findChild<QAction *>(QStringLiteral("aiActionPrivacySettings"));
        QVERIFY(changeAct && kbAct && officeAct && volumeAct && secAuditAct && privacyAct);

        changeAct->trigger();
        QVERIFY(win.changeRegisterDialog() != nullptr);
        QVERIFY(win.changeRegisterDialog()->isVisible());
        QVERIFY(!win.changeRegisterDialog()->isModal());
        QVERIFY(!win.changeRegisterDialog()->testAttribute(Qt::WA_QuitOnClose));

        secAuditAct->trigger();
        QVERIFY(win.securityAuditDialog() != nullptr);
        QVERIFY(win.securityAuditDialog()->isVisible());
        QVERIFY(!win.securityAuditDialog()->isModal());
        QVERIFY(!win.securityAuditDialog()->testAttribute(Qt::WA_QuitOnClose));

        kbAct->trigger();
        QVERIFY(win.knowledgeBrowserDialog() != nullptr);
        QVERIFY(win.knowledgeBrowserDialog()->isVisible());
        QVERIFY(!win.knowledgeBrowserDialog()->testAttribute(Qt::WA_QuitOnClose));

        officeAct->trigger();
        QVERIFY(win.officeStudioDialog() != nullptr);
        QVERIFY(win.officeStudioDialog()->isVisible());
        QVERIFY(!win.officeStudioDialog()->testAttribute(Qt::WA_QuitOnClose));
        auto *studioWidget = win.officeStudioDialog()->findChild<AiOfficeStudioWidget *>();
        QVERIFY(studioWidget != nullptr);
        auto *studioTabs = studioWidget->findChild<QTabWidget *>();
        QVERIFY(studioTabs != nullptr);
        QCOMPARE(studioTabs->currentIndex(), 0);

        volumeAct->trigger();
        QCOMPARE(studioTabs->currentIndex(), 3);

        // Compact attached/generated files panel in left WorkspaceExplorer
        AiWorkspaceExplorer *exp = win.workspaceExplorer();
        if (!exp->isVisible()) {
            exp->setVisible(true);
        }
        auto *sessPanel = exp->findChild<QFrame *>(QStringLiteral("wsSessionFilesPanel"));
        auto *sessList = exp->findChild<QListWidget *>(QStringLiteral("wsSessionFilesList"));
        QVERIFY(sessPanel && sessList);
        QVERIFY(!sessPanel->isVisible());
        QCOMPARE(exp->sessionFilesCount(), 0);

        exp->setSessionFiles({docxPath}, {{dwgPath, QStringLiteral("Схема.dwg")}, {docxPath, QStringLiteral("Дубль.docx")}});
        QVERIFY(sessPanel->isVisible());
        QCOMPARE(exp->sessionFilesCount(), 2);
        QCOMPARE(sessList->count(), 2);

        QSignalSpy openSpy(exp, &AiWorkspaceExplorer::openSessionArtifactRequested);
        emit sessList->itemClicked(sessList->item(0));
        QCOMPARE(openSpy.count(), 1);
        QCOMPARE(QDir::cleanPath(openSpy.at(0).at(0).toString()), QDir::cleanPath(dwgPath));

        exp->setSessionFiles({}, {});
        QVERIFY(!sessPanel->isVisible());
        QCOMPARE(exp->sessionFilesCount(), 0);

        QVERIFY(win.close());
        QVERIFY(!win.changeRegisterDialog()->isVisible());
        QVERIFY(!win.securityAuditDialog()->isVisible());
        QVERIFY(!win.knowledgeBrowserDialog()->isVisible());
        QVERIFY(!win.officeStudioDialog()->isVisible());
    }

    // 2. LocalPilot mode: auto-opens ONLY Change Register and closes cleanly on window close
    {
        const AiScopedRuntimeProfile pilotGuard(AiRuntimeProfile::LocalPilot);
        AiStandaloneMainWindow pilotWin;
        pilotWin.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pilotWin));

        QVERIFY(pilotWin.changeRegisterDialog() != nullptr);
        QVERIFY(pilotWin.changeRegisterDialog()->isVisible());
        QVERIFY(!pilotWin.securityAuditDialog());
        QVERIFY(!pilotWin.knowledgeBrowserDialog());
        QVERIFY(!pilotWin.officeStudioDialog());

        QVERIFY(pilotWin.close());
        QVERIFY(!pilotWin.changeRegisterDialog()->isVisible());
    }
}

void tst_AiDrawingUi::testUi02ContextualChatArtifactLinksAndDispatch()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString dwgPath = tmp.filePath(QStringLiteral("Лист 1 + АС.dwg"));
    {
        QFile f(dwgPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("AC1027dummy");
        f.close();
    }
    const QString pdfPath = tmp.filePath(QStringLiteral("Спецификация А3.pdf"));
    {
        QFile f(pdfPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("%PDF-1.4\n%%EOF\n");
        f.close();
    }
    QString err;
    const QString docxPath = tmp.filePath(QStringLiteral("Записка.docx"));
    QVERIFY2(AiTestFixtures::buildDocxFromBlocks(
        docxPath, QStringLiteral("Пояснительная записка"),
        QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                               {QStringLiteral("text"), QStringLiteral("Текст раздела")}}},
        &err), qPrintable(err));
    const QString xlsxPath = tmp.filePath(QStringLiteral("Ведомость.xlsx"));
    QVERIFY2(AiTestFixtures::buildXlsxSheet(
        xlsxPath, QStringLiteral("Spec"),
        QJsonArray{QStringLiteral("Поз"), QStringLiteral("Наименование")},
        QJsonArray{QJsonValue(QJsonArray{1, QStringLiteral("Кабель ВВГнг")})},
        &err), qPrintable(err));
    const QString missingDwg = tmp.filePath(QStringLiteral("missing_plan.dwg"));

    // 1. Markdown, ToolLog, and deliverable card HTML rendering with contextual artifact links
    const QString md = QStringLiteral(
        "Готовы файлы: [План АС](%1), [PDF](%2), `%3`, код `JUST_CODE`.")
        .arg(QUrl::fromLocalFile(dwgPath).toString(QUrl::FullyEncoded),
             pdfPath,
             QDir::toNativeSeparators(xlsxPath));
    const QString mdHtml = AiTranscriptRenderer::formatMarkdownToHtml(md, false);
    QCOMPARE(mdHtml.count(QStringLiteral("vproject-ai://open-artifact?path=")), 3);
    QCOMPARE(mdHtml.count(QStringLiteral("vproject-ai://reveal-artifact?path=")), 3);
    QVERIFY(mdHtml.contains(QStringLiteral(">JUST_CODE</code>")));
    QVERIFY(mdHtml.contains(QStringLiteral("📁 Показать в папке")));

    AiToolLogEntry logEntry;
    logEntry.toolName = QStringLiteral("build_dwg_drawing");
    logEntry.friendlyName = QStringLiteral("Создание чертежа DWG");
    logEntry.targetSummary = QStringLiteral("Лист 1 + АС.dwg");
    logEntry.ok = true;
    logEntry.files = {
        AiChatFileCard{dwgPath, QStringLiteral("Лист 1 + АС.dwg"), QStringLiteral("dwg"), 1024, dwgPath},
        AiChatFileCard{docxPath, QStringLiteral("Записка.docx"), QStringLiteral("docx"), 2048, docxPath}
    };
    AiTranscriptEntry toolEntry;
    toolEntry.kind = AiTranscriptEntry::Kind::ToolLog;
    toolEntry.toolLogIndex = 0;
    const QString toolHtml = AiTranscriptRenderer::renderEntryHtml(toolEntry, {logEntry}, false);
    QVERIFY(toolHtml.contains(QStringLiteral("vproject-ai://tool-edit-dwg/0/0")));
    QVERIFY(toolHtml.contains(QStringLiteral("vproject-ai://tool-preview-file/0/1")));
    QVERIFY(toolHtml.contains(QStringLiteral("vproject-ai://tool-reveal-file/0/0")));
    QVERIFY(toolHtml.contains(QStringLiteral("vproject-ai://tool-reveal-file/0/1")));

    const QList<AiChatFileCard> cards{
        {dwgPath, QStringLiteral("Лист 1 + АС.dwg"), QStringLiteral("dwg"), 1024, dwgPath},
        {pdfPath, QStringLiteral("Спецификация А3.pdf"), QStringLiteral("pdf"), 512, pdfPath},
        {docxPath, QStringLiteral("Записка.docx"), QStringLiteral("docx"), 2048, docxPath}
    };
    const QString cardsHtml = AiTranscriptRenderer::renderFileCardsHtml(
        cards,
        QStringLiteral("vproject-ai://msg-open-file/0"),
        QStringLiteral("vproject-ai://msg-reveal-file/0"),
        false,
        QStringLiteral("vproject-ai://msg-preview-file/0"),
        QStringLiteral("vproject-ai://msg-edit-dwg/0"));
    QVERIFY(cardsHtml.contains(QStringLiteral("vproject-ai://msg-edit-dwg/0/0")));
    QVERIFY(cardsHtml.contains(QStringLiteral("vproject-ai://msg-preview-file/0/1")));
    QVERIFY(cardsHtml.contains(QStringLiteral("vproject-ai://msg-preview-file/0/2")));
    QVERIFY(cardsHtml.contains(QStringLiteral("🎨 В CAD-студии")));
    QVERIFY(cardsHtml.contains(QStringLiteral(">Просмотр<")));
    QVERIFY(cardsHtml.contains(QStringLiteral("📁 Показать в папке")));

    // Verify Word/Excel preview backend loads real synthetic DOCX/XLSX cleanly
    AiOfficeStudioWidget studio;
    QVERIFY2(studio.inspectWordFile(docxPath, &err), qPrintable(err));
    QVERIFY2(studio.evaluateExcelFile(xlsxPath, nullptr, &err), qPrintable(err));

    // 2. Contextual link dispatch in AiChatSessionPane (lossless URL decoding for spaces and '+')
    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::Autonomous);

    QList<QPair<QString, QString>> intercepted;
    pane.setArtifactActionInterceptor([&intercepted](const QString &kind, const QString &path) {
        intercepted.append({kind, path});
        return true;
    });
    QSignalSpy actionSpy(&pane, &AiChatSessionPane::artifactActionTriggered);

    pane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("open-artifact"), dwgPath)));
    QCOMPARE(intercepted.size(), 1);
    QCOMPARE(actionSpy.count(), 1);
    QCOMPARE(intercepted.last().first, QStringLiteral("drawing_markup"));
    QCOMPARE(intercepted.last().second, QDir::cleanPath(dwgPath));

    pane.activateChatLink(QUrl::fromLocalFile(dwgPath));
    QCOMPARE(intercepted.last().first, QStringLiteral("drawing_markup"));
    QCOMPARE(intercepted.last().second, QDir::cleanPath(dwgPath));

    pane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("open-artifact"), pdfPath)));
    QCOMPARE(intercepted.last().first, QStringLiteral("pdf_preview"));
    QCOMPARE(intercepted.last().second, QDir::cleanPath(pdfPath));

    pane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("open-artifact"), docxPath)));
    QCOMPARE(intercepted.last().first, QStringLiteral("office_preview"));
    QCOMPARE(intercepted.last().second, QDir::cleanPath(docxPath));

    pane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("open-artifact"), xlsxPath)));
    QCOMPARE(intercepted.last().first, QStringLiteral("office_preview"));
    QCOMPARE(intercepted.last().second, QDir::cleanPath(xlsxPath));

    pane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("open-system-file"), docxPath)));
    QCOMPARE(intercepted.last().first, QStringLiteral("system_open"));
    QCOMPARE(intercepted.last().second, QDir::cleanPath(docxPath));

    pane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("reveal-artifact"), dwgPath)));
    QCOMPARE(intercepted.last().first, QStringLiteral("reveal_in_folder"));
    QCOMPARE(intercepted.last().second, QDir::cleanPath(dwgPath));

    pane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("open-artifact"), missingDwg)));
    QCOMPARE(intercepted.last().first, QStringLiteral("missing_file"));

    // 3. Offline Core Agent Runner tool execution produces clickable tool & deliverable artifact cards + session files
    const QString generatedDocx = tmp.filePath(QStringLiteral("Итоговая_ПЗ.docx"));
    AiRecordedTurn tBuildDocx;
    tBuildDocx.responseId = QStringLiteral("ui02_docx_1");
    tBuildDocx.response.ok = true;
    tBuildDocx.response.toolCalls = {
        AiToolCall{
            QStringLiteral("ui02_call_1"),
            QStringLiteral("build_gost_docx"),
            QJsonObject{
                {QStringLiteral("output_path"), generatedDocx},
                {QStringLiteral("title"), QStringLiteral("Пояснительная записка ИИ")},
                {QStringLiteral("blocks"), QJsonArray{
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                {QStringLiteral("text"), QStringLiteral("Сформировано автоматически.")}}
                }}
            },
            false,
            QString()}
    };
    tBuildDocx.response.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), QString()}
    };

    AiRecordedTurn tDoneDocx;
    tDoneDocx.responseId = QStringLiteral("ui02_docx_2");
    tDoneDocx.response.ok = true;
    tDoneDocx.response.content = QStringLiteral("Документ сформирован: [Итоговая_ПЗ.docx](%1)")
                                    .arg(QUrl::fromLocalFile(generatedDocx).toString(QUrl::FullyEncoded));
    tDoneDocx.response.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), tDoneDocx.response.content}
    };

    QSignalSpy filesSpy(&pane, &AiChatSessionPane::sessionFilesChanged);
    pane.setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{tBuildDocx, tDoneDocx}));
    pane.submitPromptText(QStringLiteral("Сформируй ПЗ в Word"), true);

    std::shared_ptr<AiAgentRunner> runner = pane.coreAgentRunner();
    QVERIFY(runner != nullptr);
    QCOMPARE(runner->state(), AiAgentRunState::Completed);
    QVERIFY(QFileInfo::exists(generatedDocx));
    QVERIFY(filesSpy.count() >= 1);

    const auto sessionArts = pane.generatedArtifactFiles();
    bool foundGenerated = false;
    for (const auto &pair : sessionArts) {
        if (QDir::cleanPath(pair.first) == QDir::cleanPath(generatedDocx)) {
            foundGenerated = true;
            break;
        }
    }
    QVERIFY(foundGenerated);

    QTextBrowser *browser = pane.findChild<QTextBrowser *>();
    QVERIFY(browser != nullptr);
    const QString browserHtml = browser->toHtml();
    QVERIFY(browserHtml.contains(QStringLiteral("vproject-ai://tool-preview-file/")));
    QVERIFY(browserHtml.contains(QStringLiteral("vproject-ai://tool-reveal-file/")));
    QVERIFY(browserHtml.contains(QStringLiteral("vproject-ai://msg-preview-file/")));
    QVERIFY(browserHtml.contains(QStringLiteral("vproject-ai://open-artifact?path=")));
}

void tst_AiDrawingUi::testUi03CliModelCachesTerminalLoginAndTimeoutDiagnostics()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Claude live config & stats-cache model discovery (including [1m] context)
    const QString claudeDir = tmp.filePath(QStringLiteral("claude_cfg"));
    QVERIFY(QDir().mkpath(claudeDir));
    {
        QFile f(QDir(claudeDir).filePath(QStringLiteral("settings.json")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"model\":\"claude-sonnet-4-6[1m]\","
                "\"env\":{\"ANTHROPIC_DEFAULT_OPUS_MODEL\":\"claude-opus-4-6\","
                "\"CLAUDE_CODE_SUBAGENT_MODEL\":\"claude-haiku-4-5-20251001\"}}");
        f.close();
    }
    {
        QFile f(QDir(claudeDir).filePath(QStringLiteral("stats-cache.json")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"modelUsage\":{\"claude-sonnet-4-5-20250929\":{\"inputTokens\":120}}}");
        f.close();
    }
    QStringList claudeSources;
    const QList<AiModelInfo> claudeCached = AiCliSubscriptionBackend::loadClaudeModelsCache(claudeDir, &claudeSources);
    QCOMPARE(claudeSources.size(), 2);
    auto findModel = [](const QList<AiModelInfo> &list, const QString &id) -> const AiModelInfo * {
        for (const auto &m : list) {
            if (m.id == id) return &m;
        }
        return nullptr;
    };
    const AiModelInfo *claude1m = findModel(claudeCached, QStringLiteral("claude-sonnet-4-6[1m]"));
    QVERIFY(claude1m != nullptr);
    QCOMPARE(claude1m->contextLength, 1000000);
    QVERIFY(findModel(claudeCached, QStringLiteral("claude-opus-4-6")) != nullptr);
    QVERIFY(findModel(claudeCached, QStringLiteral("claude-haiku-4-5-20251001")) != nullptr);
    QVERIFY(findModel(claudeCached, QStringLiteral("claude-sonnet-4-5-20250929")) != nullptr);

    const auto claudeDisc = AiCliSubscriptionBackend::discoverModels(AiProviderType::ClaudeCli, claudeDir);
    QVERIFY(!claudeDisc.models.isEmpty());
    QCOMPARE(claudeDisc.models.first().id, QStringLiteral("auto"));
    QCOMPARE(claudeDisc.discoveredCount, 4);
    QVERIFY(findModel(claudeDisc.models, QStringLiteral("sonnet")) != nullptr);
    QVERIFY(findModel(claudeDisc.models, QStringLiteral("opus")) != nullptr);

    // 2. Gemini nested object settings.json + models_cache.json discovery (stripping "models/", skipping hidden)
    const QString geminiDir = tmp.filePath(QStringLiteral("gemini_cfg"));
    QVERIFY(QDir().mkpath(geminiDir));
    {
        QFile f(QDir(geminiDir).filePath(QStringLiteral("settings.json")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"model\":{\"name\":\"gemini-3-pro-preview\","
                "\"availableModels\":[\"gemini-2.5-pro\",\"gemini-2.5-flash\"],"
                "\"aliases\":{\"fast\":\"gemini-2.5-flash-lite\"}}}");
        f.close();
    }
    {
        QFile f(QDir(geminiDir).filePath(QStringLiteral("models_cache.json")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"models\":[{\"id\":\"models/gemini-2.5-pro-exp\",\"inputTokenLimit\":2000000},"
                "{\"id\":\"gemini-hidden\",\"hidden\":true}]}");
        f.close();
    }
    QStringList geminiSources;
    const QList<AiModelInfo> geminiCached = AiCliSubscriptionBackend::loadAntigravityModelsCache(geminiDir, &geminiSources);
    QCOMPARE(geminiSources.size(), 2);
    const AiModelInfo *gemExp = findModel(geminiCached, QStringLiteral("gemini-2.5-pro-exp"));
    QVERIFY(gemExp != nullptr);
    QCOMPARE(gemExp->contextLength, 2000000);
    QVERIFY(findModel(geminiCached, QStringLiteral("gemini-3-pro-preview")) != nullptr);
    QVERIFY(findModel(geminiCached, QStringLiteral("gemini-2.5-flash-lite")) != nullptr);
    QVERIFY(findModel(geminiCached, QStringLiteral("gemini-hidden")) == nullptr);

    const auto geminiDisc = AiCliSubscriptionBackend::discoverModels(AiProviderType::AntigravityCli, geminiDir);
    QCOMPARE(geminiDisc.models.first().id, QStringLiteral("auto"));
    QCOMPARE(geminiDisc.discoveredCount, 5);

    // 3. Codex config.toml + models_cache.json discovery (ignores section keys)
    const QString codexDir = tmp.filePath(QStringLiteral("codex_cfg"));
    QVERIFY(QDir().mkpath(codexDir));
    {
        QFile f(QDir(codexDir).filePath(QStringLiteral("models_cache.json")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"models\":[{\"slug\":\"gpt-6.3-astra\",\"visibility\":\"list\",\"context_window\":272000}]}");
        f.close();
    }
    {
        QFile f(QDir(codexDir).filePath(QStringLiteral("config.toml")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("# root model\nmodel = \"gpt-5.4-codex\"\n\n[profiles.fast]\nmodel = \"ignored-section-model\"\n");
        f.close();
    }
    const auto codexDisc = AiCliSubscriptionBackend::discoverModels(AiProviderType::CodexCli, codexDir);
    QCOMPARE(codexDisc.models.first().id, QStringLiteral("auto"));
    QCOMPARE(codexDisc.discoveredCount, 2);
    QVERIFY(findModel(codexDisc.models, QStringLiteral("gpt-6.3-astra")) != nullptr);
    QVERIFY(findModel(codexDisc.models, QStringLiteral("gpt-5.4-codex")) != nullptr);
    QVERIFY(findModel(codexDisc.models, QStringLiteral("ignored-section-model")) == nullptr);

    // 4. Terminal login command specs & platform invariants
    QCOMPARE(AiCliSubscriptionBackend::loginCommandHint(AiProviderType::ClaudeCli), QStringLiteral("claude login"));
    QCOMPARE(AiCliSubscriptionBackend::loginCommandHint(AiProviderType::CodexCli), QStringLiteral("codex login"));
    QCOMPARE(AiCliSubscriptionBackend::loginCommandHint(AiProviderType::AntigravityCli), QStringLiteral("agy login"));

    const auto nonCliSpec = AiCliSubscriptionBackend::buildTerminalLoginSpec(AiProviderType::OpenAI);
    QVERIFY(!nonCliSpec.ok);

    const auto claudeSpec = AiCliSubscriptionBackend::buildTerminalLoginSpec(AiProviderType::ClaudeCli);
    QCOMPARE(claudeSpec.displayCommand, QStringLiteral("claude login"));
#ifdef Q_OS_WIN
    QVERIFY(claudeSpec.ok);
    QCOMPARE(claudeSpec.program, QStringLiteral("powershell.exe"));
    QVERIFY(claudeSpec.arguments.join(QLatin1Char(' ')).contains(QStringLiteral("claude login")));
#else
    if (claudeSpec.ok) {
        QVERIFY(claudeSpec.arguments.join(QLatin1Char(' ')).contains(QStringLiteral("claude login")));
    } else {
        QVERIFY(claudeSpec.error.contains(QStringLiteral("claude login")));
    }
#endif

    // 5. Actionable CLI timeout & error diagnostics
    const QString oauthTimeout = AiCliSubscriptionBackend::formatCliTimeoutError(
        AiProviderType::ClaudeCli, QStringLiteral("claude.cmd"), QStringLiteral("sonnet"), 35000, true, false,
        QStringLiteral("Open the following URL to sign in..."), QString());
    QVERIFY(oauthTimeout.contains(QStringLiteral("35 с")));
    QVERIFY(oauthTimeout.contains(QStringLiteral("Открыть терминал для входа")));
    QVERIFY(oauthTimeout.contains(QStringLiteral("claude login")));

    const QString silentTimeout = AiCliSubscriptionBackend::formatCliTimeoutError(
        AiProviderType::CodexCli, QStringLiteral("codex.cmd"), QString(), 35000, true, false);
    QVERIFY(silentTimeout.contains(QStringLiteral("не вернул ни одной строки")));
    QVERIFY(silentTimeout.contains(QStringLiteral("codex login")));

    const QString partialTimeout = AiCliSubscriptionBackend::formatCliTimeoutError(
        AiProviderType::AntigravityCli, QStringLiteral("agy.exe"), QStringLiteral("gemini-4-neon-high"), 300000, false, true,
        QString(), QStringLiteral("{\"type\":\"message\"}"));
    QVERIFY(partialTimeout.contains(QStringLiteral("начал передавать ответ")));
    QVERIFY(partialTimeout.contains(QStringLiteral("300 с")));

    const QString err429 = AiCliSubscriptionBackend::formatCliError(
        AiProviderType::CodexCli, QStringLiteral("codex.cmd"), 1, QStringLiteral("HTTP 429 rate limit exceeded"), QString());
    QVERIFY(err429.contains(QStringLiteral("лимит")));

    const QString errModel = AiCliSubscriptionBackend::formatCliError(
        AiProviderType::AntigravityCli, QStringLiteral("agy.exe"), 1, QStringLiteral("Error: unknown model gemini-9"), QString());
    QVERIFY(errModel.contains(QStringLiteral("Обновить список")));

    const QString errNet = AiCliSubscriptionBackend::formatCliError(
        AiProviderType::ClaudeCli, QStringLiteral("claude.cmd"), 1, QStringLiteral("connect ECONNREFUSED 127.0.0.1"), QString());
    QVERIFY(errNet.contains(QStringLiteral("Сетевая ошибка")));

    const QString longWarn = QStringLiteral("WARNING: config notice\n") + QString(700, QLatin1Char('x'));
    const QString orderedErr = AiCliSubscriptionBackend::formatCliError(
        AiProviderType::CodexCli, QStringLiteral("codex.cmd"), 1, longWarn, QStringLiteral("ERROR: real cause"));
    QVERIFY(orderedErr.contains(QStringLiteral("ERROR: real cause")));
    QVERIFY(orderedErr.indexOf(QStringLiteral("ERROR: real cause")) < orderedErr.indexOf(QStringLiteral("WARNING:")));
    QVERIFY(orderedErr.size() > 700);

    // 6. AiSettingsDialog CLI profile UI shows "Открыть терминал для входа" ONLY for CLI profiles & refreshes models
    AiSettingsData emptyData;
    AiSettingsDialog dlg(emptyData);
    dlg.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dlg));

    auto *cliLoginBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiSettingsCliLoginBtn"));
    auto *refreshBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiSettingsRefreshModelsBtn"));
    auto *addBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiSettingsAddProfileBtn"));
    auto *statusEdit = dlg.findChild<QPlainTextEdit *>(QStringLiteral("aiSettingsTestStatusEdit"));
    auto *profilesList = dlg.findChild<QListWidget *>(QStringLiteral("aiSettingsProfilesList"));
    QVERIFY(cliLoginBtn && refreshBtn && addBtn && statusEdit && profilesList);
    QVERIFY(!cliLoginBtn->isVisible());

    QAction *geminiAct = nullptr;
    QAction *openaiAct = nullptr;
    for (QAction *a : addBtn->menu()->actions()) {
        if (a->data().toString() == QLatin1String("antigravity_cli")) geminiAct = a;
        else if (a->data().toString() == QLatin1String("openai")) openaiAct = a;
    }
    QVERIFY(geminiAct && openaiAct);

    geminiAct->trigger();
    QCOMPARE(profilesList->count(), 1);
    QVERIFY(cliLoginBtn->isVisible());
    QVERIFY(cliLoginBtn->toolTip().contains(QStringLiteral("agy")));

    refreshBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(refreshBtn->isEnabled(), 10000);
    QVERIFY(statusEdit->isVisible());
    QVERIFY(statusEdit->toPlainText().contains(QStringLiteral("моделей")));

    openaiAct->trigger();
    QCOMPARE(profilesList->count(), 2);
    QVERIFY(!cliLoginBtn->isVisible());

    profilesList->setCurrentRow(0);
    QVERIFY(cliLoginBtn->isVisible());
}

void tst_AiDrawingUi::testSync04FolderAttachProjectTwinAutoDigest()
{
    auto writeBytes = [](const QString &path, const QByteArray &data) -> bool {
        const QFileInfo fi(path);
        QDir().mkpath(fi.absolutePath());
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        return f.write(data) == data.size();
    };

    // 1. Success path: valid project folder with 00_Brief/project_twin.json (1 synced artifact + 1 missing)
    QTemporaryDir projDir;
    QVERIFY(projDir.isValid());
    const QString root = QDir::cleanPath(projDir.path());
    const QString plan1fPath = QDir(root).filePath(QStringLiteral("01_AR/AR_01_Plan_1F.dwg"));
    const QString boqPath = QDir(root).filePath(QStringLiteral("04_Docs/BOQ.xlsx"));
    QVERIFY(writeBytes(plan1fPath, QByteArray("synthetic_ar_plan_1f")));

    const QJsonObject twinObj{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
        {QStringLiteral("project"), QJsonObject{
            {QStringLiteral("code"), QStringLiteral("2026-UI-SYNC04")},
            {QStringLiteral("name"), QStringLiteral("Синтетический дом SYNC04")},
            {QStringLiteral("stage"), QStringLiteral("Р")},
            {QStringLiteral("units"), QStringLiteral("mm")},
            {QStringLiteral("standards_profile"), QStringLiteral("RU_GOST")},
            {QStringLiteral("metrics"), QJsonObject{{QStringLiteral("total_area_m2"), 14.0}}}
        }},
        {QStringLiteral("datums"), QJsonObject{
            {QStringLiteral("x"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("1")}, {QStringLiteral("coord_mm"), 0}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("2")}, {QStringLiteral("coord_mm"), 4200}}
            }},
            {QStringLiteral("y"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("А")}, {QStringLiteral("coord_mm"), 0}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("Б")}, {QStringLiteral("coord_mm"), 3600}}
            }},
            {QStringLiteral("z"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("L1")}, {QStringLiteral("name"), QStringLiteral("1-й этаж")},
                            {QStringLiteral("coord_mm"), 0},
                            {QStringLiteral("meta"), QJsonObject{{QStringLiteral("slab_thickness_mm"), 200}, {QStringLiteral("clear_height_mm"), 2900}}}}
            }}
        }},
        {QStringLiteral("domain_data"), QJsonObject{
            {QStringLiteral("wall_types"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("WT_EXT")}, {QStringLiteral("thickness_mm"), 400},
                            {QStringLiteral("load_bearing"), true}, {QStringLiteral("material"), QStringLiteral("Газобетон")},
                            {QStringLiteral("layer"), QStringLiteral("IR_Стены_Наруж")}}
            }},
            {QStringLiteral("walls"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W_SOUTH")}, {QStringLiteral("level"), QStringLiteral("L1")},
                            {QStringLiteral("type"), QStringLiteral("WT_EXT")},
                            {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}},
                            {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}}
            }},
            {QStringLiteral("openings"), QJsonArray{}},
            {QStringLiteral("rooms"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("R101")}, {QStringLiteral("number"), QStringLiteral("101")},
                            {QStringLiteral("name"), QStringLiteral("Гостиная")}, {QStringLiteral("level"), QStringLiteral("L1")},
                            {QStringLiteral("bounds_mm"), QJsonArray{200, 200, 4000, 3400}}, {QStringLiteral("area_m2"), 12.2}}
            }}
        }},
        {QStringLiteral("artifacts"), QJsonArray{
            QJsonObject{{QStringLiteral("logical_id"), QStringLiteral("ar_plan_1f")}, {QStringLiteral("path"), QStringLiteral("01_AR/AR_01_Plan_1F.dwg")},
                        {QStringLiteral("kind"), QStringLiteral("dwg")}, {QStringLiteral("depends_on"), QJsonArray{QStringLiteral("twin")}}},
            QJsonObject{{QStringLiteral("logical_id"), QStringLiteral("boq_xlsx")}, {QStringLiteral("path"), QStringLiteral("04_Docs/BOQ.xlsx")},
                        {QStringLiteral("kind"), QStringLiteral("xlsx")}, {QStringLiteral("depends_on"), QJsonArray{QStringLiteral("twin"), QStringLiteral("ar_plan_1f")}}}
        }}
    };

    AiBuildingIr ir;
    QString err;
    QVERIFY2(AiBuildingIr::fromJson(twinObj, ir, &err), qPrintable(err));
    QVERIFY2(AiProjectTwinSync::stampArtifactSynced(ir, QStringLiteral("ar_plan_1f"), root, &err), qPrintable(err));
    const QString twinPath = QDir(root).filePath(QStringLiteral("00_Brief/project_twin.json"));
    QVERIFY2(ir.saveToFile(twinPath, &err), qPrintable(err));

    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
    pane.attachLocalFolders(QStringList{root});

    QString normRoot = QFileInfo(root).canonicalFilePath();
    if (normRoot.isEmpty()) normRoot = root;
    normRoot = QDir::cleanPath(normRoot);

    QVERIFY(pane.mAttachedFolderTwinStatus.contains(normRoot));
    QVERIFY(pane.mAttachedFolderTwinStatus.value(normRoot).contains(QStringLiteral("OUT_OF_SYNC")));
    QVERIFY(pane.mChatView->toPlainText().contains(QStringLiteral("Project Twin")));
    QVERIFY(pane.mChatView->toPlainText().contains(QStringLiteral("OUT_OF_SYNC")));

    // Tool-group auto-detection must enable both local_folders and bim
    pane.mActiveToolGroups.clear();
    pane.expandToolGroupsForTurn(QStringLiteral("Проверь состав папки"));
    QVERIFY(pane.mActiveToolGroups.contains(QStringLiteral("local_folders")));
    QVERIFY(pane.mActiveToolGroups.contains(QStringLiteral("bim")));

    // Turn 1..3 mock transport
    auto makeReplyTurn = [](const QString &id, const QString &reply) {
        AiRecordedTurn t;
        t.responseId = id;
        t.response.ok = true;
        t.response.content = reply;
        t.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), reply}
        };
        return t;
    };
    pane.setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
        makeReplyTurn(QStringLiteral("s4_t1"), QStringLiteral("Принял дайджест SYNC04 (Turn 1).")),
        makeReplyTurn(QStringLiteral("s4_t2"), QStringLiteral("Ок, продолжаю без дубля (Turn 2).")),
        makeReplyTurn(QStringLiteral("s4_t3"), QStringLiteral("Обновлено до IN_SYNC (Turn 3)."))
    }));

    // Turn 1: injects full compact digest (~1-2k tokens) + check_project_sync OUT_OF_SYNC status
    pane.submitPromptText(QStringLiteral("Проверь статус проекта"), true);
    QVERIFY(pane.coreAgentRunner() != nullptr);
    QCOMPARE(pane.coreAgentRunner()->state(), AiAgentRunState::Completed);

    auto findUserMsgContaining = [&](const QString &needle) -> QString {
        for (int i = pane.mMessages.size() - 1; i >= 0; --i) {
            const QJsonObject msg = pane.mMessages.at(i).toObject();
            if (msg.value(QStringLiteral("role")).toString() == QLatin1String("user")) {
                const QString c = msg.value(QStringLiteral("content")).toString();
                if (c.contains(needle)) return c;
            }
        }
        return {};
    };

    const QString u1 = findUserMsgContaining(QStringLiteral("Проверь статус проекта"));
    QVERIFY(u1.contains(QStringLiteral("Автоматически обнаружен Project Twin")));
    QVERIFY(u1.contains(QStringLiteral("2026-UI-SYNC04")));
    QVERIFY(u1.contains(QStringLiteral("OUT_OF_SYNC")));
    QVERIFY(u1.contains(QStringLiteral("check_project_sync")));
    QVERIFY(AiContextBudgetManager::estimateTextTokens(u1) <= 2200);

    // Turn 2 (unchanged): must NOT re-inject full Project Twin digest, only compact reminder
    pane.submitPromptText(QStringLiteral("Что ещё не готово?"), true);
    QCOMPARE(pane.coreAgentRunner()->state(), AiAgentRunState::Completed);
    const QString u2 = findUserMsgContaining(QStringLiteral("Что ещё не готово?"));
    QVERIFY(!u2.contains(QStringLiteral("Автоматически обнаружен Project Twin")));
    QVERIFY(u2.contains(QStringLiteral("Project Twin: OUT_OF_SYNC")));

    // Turn 3: create & stamp missing artifact -> Project Twin sync changes -> auto re-injects IN_SYNC digest
    QVERIFY(writeBytes(boqPath, QByteArray("synthetic_boq_xlsx")));
    QVERIFY2(AiProjectTwinSync::stampArtifactSynced(ir, QStringLiteral("boq_xlsx"), root, &err), qPrintable(err));
    QVERIFY2(ir.saveToFile(twinPath, &err), qPrintable(err));

    pane.submitPromptText(QStringLiteral("Перепроверь синхронизацию"), true);
    QCOMPARE(pane.coreAgentRunner()->state(), AiAgentRunState::Completed);
    const QString u3 = findUserMsgContaining(QStringLiteral("Перепроверь синхронизацию"));
    QVERIFY(u3.contains(QStringLiteral("Автоматически обнаружен Project Twin")));
    QVERIFY(u3.contains(QStringLiteral("IN_SYNC (2/2 актуальны)")));

    // 2. Boundary case: tight token budget stays compact
    QString tightOutPath;
    bool tightInSync = false;
    QString tightBadge;
    QString tightSha;
    QString tightErr;
    const QString tightBlock = AiChatSessionPane::buildAttachedFolderTwinDigestBlock(
        root, 180, &tightOutPath, &tightInSync, &tightBadge, &tightSha, &tightErr);
    QVERIFY(!tightBlock.isEmpty());
    QVERIFY(tightInSync);
    QVERIFY(tightErr.isEmpty());
    QVERIFY(AiContextBudgetManager::estimateTextTokens(tightBlock) <= 320);

    // 3. Boundary case: folder without project_twin.json (and folder with only project_twin.example.json)
    QTemporaryDir exampleOnlyDir;
    QVERIFY(exampleOnlyDir.isValid());
    QVERIFY(writeBytes(QDir(exampleOnlyDir.path()).filePath(QStringLiteral("00_Brief/project_twin.example.json")),
                       QByteArray("{}")));
    QString noTwinErr;
    const QString emptyBlock = AiChatSessionPane::buildAttachedFolderTwinDigestBlock(
        exampleOnlyDir.path(), 1600, nullptr, nullptr, nullptr, nullptr, &noTwinErr);
    QVERIFY(emptyBlock.isEmpty());
    QVERIFY(noTwinErr.isEmpty());

    // 4. Error input case: corrupt JSON in project_twin.json degrades gracefully without crash
    QTemporaryDir brokenDir;
    QVERIFY(brokenDir.isValid());
    QVERIFY(writeBytes(QDir(brokenDir.path()).filePath(QStringLiteral("00_Brief/project_twin.json")),
                       QByteArray("{ broken json")));
    QString corruptErr;
    const QString corruptBlock = AiChatSessionPane::buildAttachedFolderTwinDigestBlock(
        brokenDir.path(), 1600, nullptr, nullptr, nullptr, nullptr, &corruptErr);
    QVERIFY(corruptBlock.isEmpty());
    QVERIFY(!corruptErr.isEmpty());
    pane.attachLocalFolders(QStringList{brokenDir.path()});
    QVERIFY(pane.mChatView->toPlainText().contains(QStringLiteral("ошибка чтения")));

    // Clearing attachments resets folder twin caches cleanly
    pane.onClearAttachedDocsClicked();
    QVERIFY(pane.mInjectedFolderTwinSig.isEmpty());
    QVERIFY(pane.mAttachedFolderTwinStatus.isEmpty());
}

void tst_AiDrawingUi::testSync03ApplyPlanReviewSingleBatchStagingAndApproval()
{
    QString err;
    QString exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString root = tmp.path();
    QVERIFY(QDir(root).mkpath(QStringLiteral("00_Brief")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("01_AR")));
    QVERIFY(QDir(root).mkpath(QStringLiteral("04_Docs")));

    const QJsonObject twinObj{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
        {QStringLiteral("project"), QJsonObject{
            {QStringLiteral("code"), QStringLiteral("SYNC03-UI-01")},
            {QStringLiteral("name"), QStringLiteral("Каскад Plan Review")}
        }},
        {QStringLiteral("datums"), QJsonObject{
            {QStringLiteral("x"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("1")}, {QStringLiteral("coord_mm"), 0.0}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("2")}, {QStringLiteral("coord_mm"), 6000.0}}
            }},
            {QStringLiteral("y"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("А")}, {QStringLiteral("coord_mm"), 0.0}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("Б")}, {QStringLiteral("coord_mm"), 4500.0}}
            }},
            {QStringLiteral("z"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("L1")}, {QStringLiteral("name"), QStringLiteral("Этаж 1")}, {QStringLiteral("coord_mm"), 0.0}}
            }}
        }},
        {QStringLiteral("domain_data"), QJsonObject{
            {QStringLiteral("wall_types"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("WT_EXT")}, {QStringLiteral("thickness_mm"), 380.0},
                            {QStringLiteral("material"), QStringLiteral("Кирпич")}, {QStringLiteral("load_bearing"), true},
                            {QStringLiteral("layer"), QStringLiteral("IR_Стены_Наруж")}}
            }},
            {QStringLiteral("walls"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W_SOUTH")}, {QStringLiteral("level"), QStringLiteral("L1")},
                            {QStringLiteral("type"), QStringLiteral("WT_EXT")},
                            {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}},
                            {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}}
            }},
            {QStringLiteral("openings"), QJsonArray{}},
            {QStringLiteral("rooms"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("R101")}, {QStringLiteral("number"), QStringLiteral("101")},
                            {QStringLiteral("name"), QStringLiteral("Зал")}, {QStringLiteral("level"), QStringLiteral("L1")},
                            {QStringLiteral("bounds_mm"), QJsonArray{200, 200, 5800, 4300}}, {QStringLiteral("area_m2"), 22.9}}
            }}
        }},
        {QStringLiteral("artifacts"), QJsonArray{
            QJsonObject{{QStringLiteral("logical_id"), QStringLiteral("ar_plan_1f")}, {QStringLiteral("path"), QStringLiteral("01_AR/AR_01_Plan_1F.dwg")},
                        {QStringLiteral("kind"), QStringLiteral("dwg")}, {QStringLiteral("depends_on"), QJsonArray{QStringLiteral("twin")}}},
            QJsonObject{{QStringLiteral("logical_id"), QStringLiteral("boq_xlsx")}, {QStringLiteral("path"), QStringLiteral("04_Docs/BOQ.xlsx")},
                        {QStringLiteral("kind"), QStringLiteral("xlsx")}, {QStringLiteral("depends_on"), QJsonArray{QStringLiteral("twin"), QStringLiteral("ar_plan_1f")}}}
        }}
    };
    AiBuildingIr ir;
    QVERIFY2(AiBuildingIr::fromJson(twinObj, ir, &err), qPrintable(err));
    const QString twinPath = QDir(root).filePath(QStringLiteral("00_Brief/project_twin.json"));
    QVERIFY2(ir.saveToFile(twinPath, &err), qPrintable(err));

    const QString ar1Path = QDir(root).filePath(QStringLiteral("01_AR/AR_01_Plan_1F.dwg"));
    const QString boqPath = QDir(root).filePath(QStringLiteral("04_Docs/BOQ.xlsx"));

    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
    pane.attachLocalFolders(QStringList{root});

    const AiToolExecutionContext planCtx = AiToolExecutionContext::makeInteractiveChat(0, QStringList{root}, false);
    AiToolCall tc;
    tc.id = QStringLiteral("sync03_ui_batch_1");
    tc.name = QStringLiteral("propagate_project_changes");
    tc.arguments = QJsonObject{
        {QStringLiteral("file_path"), twinPath},
        {QStringLiteral("apply"), true}
    };

    // 1. In PlanStaging, handleToolInPlanMode builds staging drafts WITHOUT writing final targets
    const QJsonObject staged1 = pane.handleToolInPlanMode(tc, planCtx);
    QVERIFY2(staged1.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(staged1).toJson(QJsonDocument::Compact))));
    const QJsonObject sr1 = staged1.value(QStringLiteral("result")).toObject();
    QCOMPARE(sr1.value(QStringLiteral("staged_for_review")).toBool(false), true);
    QCOMPARE(sr1.value(QStringLiteral("db_modified")).toBool(true), false);
    QCOMPARE(sr1.value(QStringLiteral("batch_steps_count")).toInt(), 2);
    QVERIFY(!QFileInfo::exists(ar1Path));
    QVERIFY(!QFileInfo::exists(boqPath));
    QCOMPARE(pane.mStagedActions.size(), 1);
    QCOMPARE(pane.mStagedActions.first().toolName, QStringLiteral("propagate_project_changes"));

    // 2. Repeated staging for the same twin deduplicates into 1 unified batch action
    tc.id = QStringLiteral("sync03_ui_batch_2");
    const QJsonObject staged2 = pane.handleToolInPlanMode(tc, planCtx);
    QVERIFY(staged2.value(QStringLiteral("ok")).toBool(false));
    QCOMPARE(pane.mStagedActions.size(), 1);

    // 3. Plan Review diff rows show AiDraftTransaction & non-IR_* layer preservation
    const QList<AiDiffRow> diffRows = AiPlanReviewDialog::buildDiffRows(pane.mStagedActions.first());
    QVERIFY(diffRows.size() >= 4);
    QString diffJoined;
    for (const AiDiffRow &dr : diffRows) {
        diffJoined += dr.field + QLatin1Char(' ') + dr.oldValue + QLatin1Char(' ') + dr.newValue + QLatin1Char('\n');
    }
    QVERIFY(diffJoined.contains(QStringLiteral("AiDraftTransaction")));
    QVERIFY(diffJoined.contains(QStringLiteral("IR_*")));

    // 4. Approving & applying the single Plan Review batch commits files atomically & syncs project_twin.json
    pane.applyStagedActions({0});
    QTRY_VERIFY_WITH_TIMEOUT(!pane.isApplyingPlan(), 45000);
    QCOMPARE(pane.mPlanApplyFail, 0);
    QCOMPARE(pane.mPlanApplyOk, 1);
    QVERIFY(pane.mStagedActions.isEmpty());
    QVERIFY(QFileInfo::exists(ar1Path));
    QVERIFY(QFileInfo::exists(boqPath));

    const AiProjectSyncReport afterSync = AiProjectTwinSync::checkProjectSyncFromFile(twinPath, root);
    QVERIFY2(afterSync.ok, qPrintable(afterSync.error));
    QVERIFY(afterSync.inSync);
    QCOMPARE(afterSync.upToDateCount, 2);
}

void tst_AiDrawingUi::testGlob01ChatSessionPaneLayeredPromptAndHostAddendum()
{
    struct MockUiGlobHost final : public IAiHostBridge {
        QString activeStandardsProfileId() const override { return QStringLiteral("ISO_5457"); }
        QString activeLocaleLanguage() const override { return QStringLiteral("en"); }
        QString hostSystemPromptAddendum() const override { return QStringLiteral("HOST_CANARY_ADDENDUM_99"); }
        QSet<QString> hiddenToolNamesForProfile(const QString &) const override
        {
            return {QStringLiteral("check_web_norms")};
        }
    };

    IAiHostBridge *prevHost = AiHostRegistry::host();
    MockUiGlobHost mockHost;
    AiHostRegistry::setHost(&mockHost);
    auto restoreHost = qScopeGuard([prevHost]() {
        AiHostRegistry::setHost(prevHost);
    });

    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);

    const QString sysPrompt = pane.effectiveSystemPrompt();
    QVERIFY2(sysPrompt.contains(QStringLiteral("ISO 5457")), qPrintable(sysPrompt.left(400)));
    QVERIFY(sysPrompt.contains(QStringLiteral("HOST_CANARY_ADDENDUM_99")));
    QVERIFY(!sysPrompt.contains(QStringLiteral("VProject"), Qt::CaseInsensitive));
    QVERIFY(!sysPrompt.contains(QStringLiteral("783/"), Qt::CaseInsensitive));

    auto collectNames = [](const QJsonArray &tools) {
        QSet<QString> out;
        for (const QJsonValue &v : tools) {
            const QString n = v.toObject().value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString();
            if (!n.isEmpty()) out.insert(n);
        }
        return out;
    };

    const QSet<QString> paneToolNames = collectNames(pane.activeToolsForCurrentTurn());
    QVERIFY(!paneToolNames.contains(QStringLiteral("generate_iul_docx")));
    QVERIFY(!paneToolNames.contains(QStringLiteral("check_web_norms")));

    const QSet<QString> allToolNames = collectNames(svc.openAiToolDefinitions(false));
    QVERIFY(allToolNames.contains(QStringLiteral("build_dwg_drawing")));
    QVERIFY(!allToolNames.contains(QStringLiteral("generate_iul_docx")));
    QVERIFY(!allToolNames.contains(QStringLiteral("check_web_norms")));

    // Boundary case: explicit custom user prompt overrides layered host prompt
    AiSettingsData customSettings;
    customSettings.systemPrompt = QStringLiteral("CUSTOM_OVERRIDE_42");
    AiChatSessionPane customPane(&svc, nullptr, customSettings, true, AiExecutionMode::PlanStaging);
    QCOMPARE(customPane.effectiveSystemPrompt(), QStringLiteral("CUSTOM_OVERRIDE_42"));
}

void tst_AiDrawingUi::testCadx04DrawingStudioLayersMeasurementsDiffAndPinToAgent()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString xrefBase = tmp.filePath(QStringLiteral("xref_base.dwg"));
    const QString v1Dwg = tmp.filePath(QStringLiteral("studio_v1.dwg"));
    const QString v2Dwg = tmp.filePath(QStringLiteral("studio_v2.dwg"));

    AiAgentService svc;
    const AiToolExecutionContext ctx = AiToolExecutionContext::makeTrustedProgrammatic();

    // 1. Build XRef base drawing + v1 & v2 host drawings (with XRef overlay AR_BASE)
    QVERIFY2(svc.executeTool(QStringLiteral("build_dwg_drawing"), QJsonObject{
        {QStringLiteral("output_path"), xrefBase},
        {QStringLiteral("units"), QStringLiteral("mm")},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                        {QStringLiteral("layer"), QStringLiteral("XBASE_GRID")},
                        {QStringLiteral("p1"), QJsonArray{0.0, 0.0}},
                        {QStringLiteral("p2"), QJsonArray{4000.0, 4000.0}}}
        }}
    }, ctx).value(QStringLiteral("ok")).toBool(), "Failed to build xref_base.dwg");

    const QJsonArray xrefSpec{
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("AR_BASE")},
            {QStringLiteral("file_path"), xrefBase},
            {QStringLiteral("mode"), QStringLiteral("overlay")},
            {QStringLiteral("pos"), QJsonArray{0.0, 0.0}},
            {QStringLiteral("scale"), 1.0}
        }
    };

    QVERIFY2(svc.executeTool(QStringLiteral("build_dwg_drawing"), QJsonObject{
        {QStringLiteral("output_path"), v1Dwg},
        {QStringLiteral("units"), QStringLiteral("mm")},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("xrefs"), xrefSpec},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                        {QStringLiteral("layer"), QStringLiteral("LAY_WALLS")},
                        {QStringLiteral("p1"), QJsonArray{0.0, 0.0}},
                        {QStringLiteral("p2"), QJsonArray{4000.0, 0.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                        {QStringLiteral("layer"), QStringLiteral("LAY_DIMS")},
                        {QStringLiteral("p1"), QJsonArray{0.0, -500.0}},
                        {QStringLiteral("p2"), QJsonArray{4000.0, -500.0}}}
        }}
    }, ctx).value(QStringLiteral("ok")).toBool(), "Failed to build studio_v1.dwg");

    QVERIFY2(svc.executeTool(QStringLiteral("build_dwg_drawing"), QJsonObject{
        {QStringLiteral("output_path"), v2Dwg},
        {QStringLiteral("units"), QStringLiteral("mm")},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("xrefs"), xrefSpec},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                        {QStringLiteral("layer"), QStringLiteral("LAY_WALLS")},
                        {QStringLiteral("p1"), QJsonArray{0.0, 0.0}},
                        {QStringLiteral("p2"), QJsonArray{4000.0, 0.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                        {QStringLiteral("layer"), QStringLiteral("LAY_WALLS")},
                        {QStringLiteral("p1"), QJsonArray{0.0, 3000.0}},
                        {QStringLiteral("p2"), QJsonArray{4000.0, 3000.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                        {QStringLiteral("layer"), QStringLiteral("LAY_DIMS")},
                        {QStringLiteral("p1"), QJsonArray{0.0, -500.0}},
                        {QStringLiteral("p2"), QJsonArray{4000.0, -500.0}}}
        }}
    }, ctx).value(QStringLiteral("ok")).toBool(), "Failed to build studio_v2.dwg");

    // 2. Render interactive scene for v2Dwg and open Studio dialog
    const QJsonObject scResp = AiDwgEngine::renderDwgInteractiveScene(QJsonObject{
        {QStringLiteral("file_path"), v2Dwg},
        {QStringLiteral("output_dir"), tmp.filePath(QStringLiteral("scene_v2"))}
    });
    QVERIFY2(scResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QJsonDocument(scResp).toJson(QJsonDocument::Compact)));
    const AiDrawingScene scene = AiDrawingScene::fromJson(
        scResp.value(QStringLiteral("result")).toObject(), v2Dwg, 0, QStringLiteral("CADX04 Studio"));
    QVERIFY(scene.valid);

    AiDrawingMarkupDialog dlg(scene, tmp.filePath(QStringLiteral("media")), false);
    QVERIFY(dlg.knownLayerCount() >= 3);

    // 3. XRef layer hiding & restoration via sceneReloadFinished
    QSignalSpy reloadSpy(&dlg, &AiDrawingMarkupDialog::sceneReloadFinished);
    const int xrefCnt = dlg.setXrefLayersHidden(true, true);
    QVERIFY2(xrefCnt >= 1, "Expected at least 1 XRef layer (AR_BASE|XBASE_GRID) in Studio known layers");
    QVERIFY2(reloadSpy.wait(15000), "Timed out waiting for XRef hide scene reload");
    QCOMPARE(reloadSpy.takeFirst().at(0).toBool(), true);
    for (const AiDrawingPickable &pk : dlg.scene().pickables) {
        QVERIFY(!pk.isXref());
    }

    QCOMPARE(dlg.setXrefLayersHidden(false, true), xrefCnt);
    QVERIFY2(reloadSpy.wait(15000), "Timed out waiting for XRef restore scene reload");
    QCOMPARE(reloadSpy.takeFirst().at(0).toBool(), true);

    // 4. Single-layer isolation + unknown layer error check
    QCOMPARE(dlg.isolateLayer(QStringLiteral("NO_SUCH_LAYER_XYZ"), false), false);
    QVERIFY(dlg.isolateLayer(QStringLiteral("LAY_WALLS"), true));
    QVERIFY2(reloadSpy.wait(15000), "Timed out waiting for isolateLayer scene reload");
    QCOMPARE(reloadSpy.takeFirst().at(0).toBool(), true);
    QCOMPARE(dlg.visibleLayers(), QStringList{QStringLiteral("LAY_WALLS")});

    // 5. Ruler world measurement with angle/meters + degenerate guard + pin to agent
    QCOMPARE(dlg.measureWorldSpan(QPointF(100.0, 100.0), QPointF(100.0, 100.0)), false);
    AiDrawingMeasurement meas;
    QVERIFY(dlg.measureWorldSpan(QPointF(0.0, 0.0), QPointF(3000.0, 4000.0), &meas));
    QVERIFY(meas.valid);
    QVERIFY(qAbs(meas.distanceWorld - 5000.0) < 1e-2);
    QVERIFY(qAbs(meas.angleDeg - 53.13) < 0.2);
    QVERIFY2(meas.formattedSummary().contains(QStringLiteral("5.000")), qPrintable(meas.formattedSummary()));
    QVERIFY2(meas.formattedSummary().contains(QStringLiteral("53.1")), qPrintable(meas.formattedSummary()));
    QCOMPARE(dlg.measurements().size(), 1);
    QVERIFY(dlg.pinLastMeasurementToAgent(QStringLiteral("Проверить пролёт")));

    // 6. Live DWG Diff overlay + zone-to-annotation conversion + missing file guard
    QString diffErr;
    QCOMPARE(dlg.loadDiffAgainstFile(tmp.filePath(QStringLiteral("missing_v0.dwg")), &diffErr), false);
    QVERIFY(!diffErr.isEmpty());

    QVERIFY2(dlg.loadDiffAgainstFile(v1Dwg, &diffErr), qPrintable(diffErr));
    QVERIFY(dlg.diffOverlay().valid);
    QVERIFY(!dlg.diffOverlay().identical);
    QVERIFY(!dlg.diffOverlay().zones.isEmpty());
    QVERIFY(dlg.sceneMetaText().contains(QStringLiteral("Diff:")));
    const int diffAnnCnt = dlg.convertDiffZonesToAnnotations(QStringLiteral("Дифф:"));
    QVERIFY(diffAnnCnt >= 1);

    // 7. One-click Pin World Point & Pin Pickable Entity (success + error)
    QVERIFY(dlg.pinWorldPointToAgent(QPointF(2000.0, 3000.0),
                                     QStringLiteral("Сдвинуть верхнюю стену на +200 мм")));
    QVERIFY(!dlg.scene().pickables.isEmpty());
    const QString validHandle = dlg.scene().pickables.first().handle;
    QVERIFY(dlg.pinPickableEntityToAgent(validHandle, QStringLiteral("Уточнить сечение элемента")));
    QCOMPARE(dlg.pinPickableEntityToAgent(QStringLiteral("ZZZZ_NONEXISTENT_HANDLE"),
                                          QStringLiteral("Не должно добавиться")),
             false);

    // 8. Build Submission Preview with hidden layers, diff context, and pinned annotations
    const AiDrawingMarkupSubmission preview = dlg.buildSubmissionPreview(false);
    QVERIFY2(preview.ok, qPrintable(preview.error));
    QVERIFY(preview.llmPrompt.contains(QStringLiteral("Скрытые пользователем слои")));
    QVERIFY(preview.llmPrompt.contains(QStringLiteral("Активный визуальный diff-контекст")));
    QVERIFY(preview.llmPrompt.contains(QStringLiteral("Проверить пролёт")));
    QVERIFY(preview.llmPrompt.contains(QStringLiteral("Дифф:")));
    QVERIFY(preview.llmPrompt.contains(QStringLiteral("Сдвинуть верхнюю стену")));
    QVERIFY(preview.llmPrompt.contains(QStringLiteral("Уточнить сечение элемента")));

    dlg.clearDiffOverlay();
    QVERIFY(!dlg.diffOverlay().valid);
}

void tst_AiDrawingUi::testBim3d03EmbeddedIfc3dViewerWidgetCameraStoreysSectionAndPickUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // Build a 2-storey IFC4 house via AiIfcBuilder (BIM3D01)
    AiBuildingIr ir;
    ir.schemaVersion = 1;
    ir.domain = QStringLiteral("aec_building_v1");
    ir.project.code = QStringLiteral("UI-BIM3D-01");
    ir.project.name = QStringLiteral("Тестовый дом 3D");
    ir.project.hasTotalAreaM2 = true;
    ir.project.totalAreaM2 = 48.0;
    ir.grid.x = {AiGridAxis{QStringLiteral("1"), 0.0}, AiGridAxis{QStringLiteral("2"), 6000.0}};
    ir.grid.y = {AiGridAxis{QStringLiteral("А"), 0.0}, AiGridAxis{QStringLiteral("Б"), 4000.0}};
    ir.levels = {
        AiBuildingLevel{QStringLiteral("L1"), QStringLiteral("Этаж 1"), 0.0, 200.0, 3000.0},
        AiBuildingLevel{QStringLiteral("L2"), QStringLiteral("Этаж 2"), 3000.0, 200.0, 2800.0}
    };
    ir.wallTypes = {AiWallType{QStringLiteral("WT1"), 300.0, true, QStringLiteral("Кирпич"), QStringLiteral("IR_Стены_Наруж")}};
    auto anc = [](const QString &ax, const QString &ay) {
        AiAxisAnchor a;
        a.axisX = ax;
        a.axisY = ay;
        return a;
    };
    ir.walls = {
        AiBuildingWall{QStringLiteral("W1S"), QStringLiteral("L1"), QStringLiteral("WT1"), anc(QStringLiteral("1"), QStringLiteral("А")), anc(QStringLiteral("2"), QStringLiteral("А")), QString()},
        AiBuildingWall{QStringLiteral("W1N"), QStringLiteral("L1"), QStringLiteral("WT1"), anc(QStringLiteral("1"), QStringLiteral("Б")), anc(QStringLiteral("2"), QStringLiteral("Б")), QString()},
        AiBuildingWall{QStringLiteral("W2S"), QStringLiteral("L2"), QStringLiteral("WT1"), anc(QStringLiteral("1"), QStringLiteral("А")), anc(QStringLiteral("2"), QStringLiteral("А")), QString()},
        AiBuildingWall{QStringLiteral("W2N"), QStringLiteral("L2"), QStringLiteral("WT1"), anc(QStringLiteral("1"), QStringLiteral("Б")), anc(QStringLiteral("2"), QStringLiteral("Б")), QString()}
    };
    ir.openings = {
        AiBuildingOpening{QStringLiteral("WIN1"), QStringLiteral("ОК-1"), QStringLiteral("window"), QStringLiteral("W1S"), 1500.0, 1500.0, 1400.0, 900.0, QString()}
    };
    AiBuildingRoom rm;
    rm.id = QStringLiteral("RM101");
    rm.number = QStringLiteral("101");
    rm.name = QStringLiteral("Зал");
    rm.level = QStringLiteral("L1");
    rm.boundsAxes.valid = true;
    rm.boundsAxes.minAnchor = anc(QStringLiteral("1"), QStringLiteral("А"));
    rm.boundsAxes.maxAnchor = anc(QStringLiteral("2"), QStringLiteral("Б"));
    rm.areaM2 = 24.0;
    ir.rooms.append(rm);
    AiBuildingRoom rm2;
    rm2.id = QStringLiteral("RM201");
    rm2.number = QStringLiteral("201");
    rm2.name = QStringLiteral("Спальня");
    rm2.level = QStringLiteral("L2");
    rm2.boundsAxes.valid = true;
    rm2.boundsAxes.minAnchor = anc(QStringLiteral("1"), QStringLiteral("А"));
    rm2.boundsAxes.maxAnchor = anc(QStringLiteral("2"), QStringLiteral("Б"));
    rm2.areaM2 = 24.0;
    ir.rooms.append(rm2);
    ir.roof.present = true;
    ir.roof.type = QStringLiteral("gable");
    ir.roof.baseLevel = QStringLiteral("L2");
    ir.roof.ridgeElevationMm = 7200.0;
    ir.roof.overhangMm = 400.0;

    const QString ifcPath = tmp.filePath(QStringLiteral("ui_house.ifc"));
    AiIfcBuildOptions buildOpts;
    buildOpts.outputPath = ifcPath;
    AiIfcBuildResult buildRes;
    QVERIFY2(AiIfcBuilder::buildFromBuildingIr(ir, buildOpts, buildRes), qPrintable(buildRes.error));

    IAiHostBridge *prevHost = AiHostRegistry::hasCustomHost() ? AiHostRegistry::host() : nullptr;
    struct HostRestoreGuard {
        IAiHostBridge *prev = nullptr;
        ~HostRestoreGuard() { AiHostRegistry::setHost(prev); }
    } hostGuard{prevHost};
    AiStandaloneHostBridge::install();

    AiStandaloneMainWindow win;
    QAction *viewerAct = win.findChild<QAction *>(QStringLiteral("aiActionIfc3dViewer"));
    QVERIFY2(viewerAct != nullptr, "Tools menu must include aiActionIfc3dViewer");

    AiIfc3dViewerWidget *viewer = win.openIfc3dViewerTool(ifcPath);
    QVERIFY(viewer != nullptr);
    QVERIFY(win.ifc3dViewerDialog() != nullptr);
    QVERIFY(viewer->isLoaded());
    QCOMPARE(viewer->currentFilePath(), QDir::cleanPath(QFileInfo(ifcPath).absoluteFilePath()));

    const QImage isoImg = viewer->renderedImage();
    QVERIFY(!isoImg.isNull());

    // Camera preset transitions update projection
    viewer->setCameraPreset(QStringLiteral("top"));
    QCOMPARE(viewer->camera().preset, QStringLiteral("top"));
    const QImage topImg = viewer->renderedImage();
    QVERIFY(topImg != isoImg);

    viewer->setCameraPreset(QStringLiteral("iso_ne"));
    QCOMPARE(viewer->camera().preset, QStringLiteral("iso_ne"));

    // Storey visibility toggle
    const QStringList allStoreys = viewer->visibleStoreys();
    QCOMPARE(allStoreys.size(), 2);
    const QImage allStoreysImg = viewer->renderedImage();
    viewer->setStoreyVisible(allStoreys.last(), false);
    QCOMPARE(viewer->visibleStoreys().size(), 1);
    QVERIFY(viewer->renderedImage() != allStoreysImg);
    viewer->setStoreyVisible(allStoreys.last(), true);
    QCOMPARE(viewer->visibleStoreys().size(), 2);

    // Z section cut
    QVERIFY(!viewer->isClipZEnabled());
    viewer->setClipZEnabled(true);
    viewer->setClipZMaxMeters(1.4);
    QVERIFY(viewer->isClipZEnabled());
    QVERIFY(qAbs(viewer->clipZMaxMeters() - 1.4) < 0.05);
    const QImage secImg = viewer->renderedImage();
    QVERIFY(secImg != allStoreysImg);
    viewer->setClipZEnabled(false);

    // Interactive click hit-test picks element and updates inspector
    AiIfc3dHitResult picked;
    const QImage cur = viewer->renderedImage();
    for (int y = cur.height() / 4; y < (cur.height() * 3) / 4 && !picked.hit; y += 20) {
        for (int x = cur.width() / 4; x < (cur.width() * 3) / 4 && !picked.hit; x += 20) {
            picked = viewer->pickAtViewportPoint(QPoint(x, y));
        }
    }
    QVERIFY(picked.hit);
    QVERIFY(!viewer->selectedGlobalId().isEmpty());
    QPlainTextEdit *insp = viewer->findChild<QPlainTextEdit *>(QStringLiteral("aiIfcInspectorText"));
    QVERIFY(insp != nullptr);
    QVERIFY(insp->toPlainText().contains(QStringLiteral("GlobalId:")));

    // Export current PNG view
    const QString pngOut = tmp.filePath(QStringLiteral("viewer_shot.png"));
    QString ioErr;
    QVERIFY2(viewer->exportCurrentViewPng(pngOut, &ioErr), qPrintable(ioErr));
    QImage reloadedPng(pngOut);
    QVERIFY(!reloadedPng.isNull());

    // Error guard: nonexistent file does not crash and reports error
    QString loadErr;
    QCOMPARE(viewer->loadIfcFile(tmp.filePath(QStringLiteral("missing_viewer.ifc")), &loadErr), false);
    QVERIFY(!loadErr.isEmpty());
}

void tst_AiDrawingUi::testUi04Ifc3dViewerTwinSyncUiAndEvalVisualAbComparison()
{
    auto writeBytes = [](const QString &path, const QByteArray &data) -> bool {
        const QFileInfo fi(path);
        QDir().mkpath(fi.absolutePath());
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        return f.write(data) == data.size();
    };

    QTemporaryDir wsDir;
    QTemporaryDir twinDir;
    QTemporaryDir noTwinDir;
    QTemporaryDir evalDir;
    QVERIFY(wsDir.isValid() && twinDir.isValid() && noTwinDir.isValid() && evalDir.isValid());

    // Build synthetic 2-storey IFC4 house in workspace directory
    AiBuildingIr ir;
    ir.schemaVersion = 1;
    ir.domain = QStringLiteral("aec_building_v1");
    ir.project.code = QStringLiteral("UI04-TWIN-3D");
    ir.project.name = QStringLiteral("Тестовый дом UI04");
    ir.project.hasTotalAreaM2 = true;
    ir.project.totalAreaM2 = 48.0;
    ir.grid.x = {AiGridAxis{QStringLiteral("1"), 0.0}, AiGridAxis{QStringLiteral("2"), 6000.0}};
    ir.grid.y = {AiGridAxis{QStringLiteral("А"), 0.0}, AiGridAxis{QStringLiteral("Б"), 4000.0}};
    ir.levels = {
        AiBuildingLevel{QStringLiteral("L1"), QStringLiteral("Этаж 1"), 0.0, 200.0, 3000.0},
        AiBuildingLevel{QStringLiteral("L2"), QStringLiteral("Этаж 2"), 3000.0, 200.0, 2800.0}
    };
    ir.wallTypes = {AiWallType{QStringLiteral("WT1"), 300.0, true, QStringLiteral("Кирпич"), QStringLiteral("IR_Стены_Наруж")}};
    auto anc = [](const QString &ax, const QString &ay) {
        AiAxisAnchor a;
        a.axisX = ax;
        a.axisY = ay;
        return a;
    };
    ir.walls = {
        AiBuildingWall{QStringLiteral("W1S"), QStringLiteral("L1"), QStringLiteral("WT1"), anc(QStringLiteral("1"), QStringLiteral("А")), anc(QStringLiteral("2"), QStringLiteral("А")), QString()},
        AiBuildingWall{QStringLiteral("W1N"), QStringLiteral("L1"), QStringLiteral("WT1"), anc(QStringLiteral("1"), QStringLiteral("Б")), anc(QStringLiteral("2"), QStringLiteral("Б")), QString()},
        AiBuildingWall{QStringLiteral("W1W"), QStringLiteral("L1"), QStringLiteral("WT1"), anc(QStringLiteral("1"), QStringLiteral("А")), anc(QStringLiteral("1"), QStringLiteral("Б")), QString()},
        AiBuildingWall{QStringLiteral("W2S"), QStringLiteral("L2"), QStringLiteral("WT1"), anc(QStringLiteral("1"), QStringLiteral("А")), anc(QStringLiteral("2"), QStringLiteral("А")), QString()},
        AiBuildingWall{QStringLiteral("W2N"), QStringLiteral("L2"), QStringLiteral("WT1"), anc(QStringLiteral("1"), QStringLiteral("Б")), anc(QStringLiteral("2"), QStringLiteral("Б")), QString()}
    };
    AiBuildingRoom rm1;
    rm1.id = QStringLiteral("RM101");
    rm1.number = QStringLiteral("101");
    rm1.name = QStringLiteral("Гостиная");
    rm1.level = QStringLiteral("L1");
    rm1.boundsAxes.valid = true;
    rm1.boundsAxes.minAnchor = anc(QStringLiteral("1"), QStringLiteral("А"));
    rm1.boundsAxes.maxAnchor = anc(QStringLiteral("2"), QStringLiteral("Б"));
    rm1.areaM2 = 24.0;
    ir.rooms.append(rm1);
    AiBuildingRoom rm2;
    rm2.id = QStringLiteral("RM201");
    rm2.number = QStringLiteral("201");
    rm2.name = QStringLiteral("Спальня");
    rm2.level = QStringLiteral("L2");
    rm2.boundsAxes.valid = true;
    rm2.boundsAxes.minAnchor = anc(QStringLiteral("1"), QStringLiteral("А"));
    rm2.boundsAxes.maxAnchor = anc(QStringLiteral("2"), QStringLiteral("Б"));
    rm2.areaM2 = 24.0;
    ir.rooms.append(rm2);

    const QString ifcPath = wsDir.filePath(QStringLiteral("house_2f_ui04.ifc"));
    AiIfcBuildOptions ifcOpts;
    ifcOpts.outputPath = ifcPath;
    AiIfcBuildResult ifcRes;
    QVERIFY2(AiIfcBuilder::buildFromBuildingIr(ir, ifcOpts, ifcRes), qPrintable(ifcRes.error));
    QVERIFY(QFileInfo::exists(ifcPath));

    // =========================================================================
    // Part A1: AiTranscriptRenderer & AiChatSessionPane contextual .ifc cards/links
    // =========================================================================
    QVERIFY(AiTranscriptRenderer::isContextualArtifactExtension(QStringLiteral("ifc")));
    const QString ifcMd = QStringLiteral("Сформирована модель: [Модель IFC](%1) и `%2`.")
                              .arg(QUrl::fromLocalFile(ifcPath).toString(QUrl::FullyEncoded),
                                   QDir::toNativeSeparators(ifcPath));
    const QString ifcMdHtml = AiTranscriptRenderer::formatMarkdownToHtml(ifcMd, false);
    QCOMPARE(ifcMdHtml.count(QStringLiteral("vproject-ai://open-artifact?path=")), 2);
    QCOMPARE(ifcMdHtml.count(QStringLiteral("vproject-ai://reveal-artifact?path=")), 2);

    const QList<AiChatFileCard> ifcCards{
        AiChatFileCard{ifcPath, QStringLiteral("house_2f_ui04.ifc"), QStringLiteral("ifc"), 1024, ifcPath}
    };
    const QString ifcCardsHtml = AiTranscriptRenderer::renderFileCardsHtml(
        ifcCards,
        QStringLiteral("vproject-ai://msg-open-file/0"),
        QStringLiteral("vproject-ai://msg-reveal-file/0"),
        false,
        QStringLiteral("vproject-ai://msg-preview-file/0"),
        QStringLiteral("vproject-ai://msg-edit-dwg/0"));
    QVERIFY(ifcCardsHtml.contains(QStringLiteral("vproject-ai://msg-preview-file/0/0")));
    QVERIFY(ifcCardsHtml.contains(QStringLiteral("🧊 3D-просмотр")));

    AiToolLogEntry ifcLog;
    ifcLog.toolName = QStringLiteral("build_ifc_from_twin");
    ifcLog.friendlyName = QStringLiteral("Экспорт в IFC4");
    ifcLog.ok = true;
    ifcLog.files = ifcCards;
    AiTranscriptEntry ifcToolEntry;
    ifcToolEntry.kind = AiTranscriptEntry::Kind::ToolLog;
    ifcToolEntry.toolLogIndex = 0;
    const QString ifcToolHtml = AiTranscriptRenderer::renderEntryHtml(ifcToolEntry, {ifcLog}, false);
    QVERIFY(ifcToolHtml.contains(QStringLiteral("vproject-ai://tool-preview-file/0/0")));

    QList<AiChatImageItem> extImages;
    QList<AiChatFileCard> extFiles;
    AiChatSessionPane::extractToolVisualsAndFiles(
        QStringLiteral("build_ifc_from_twin"),
        QJsonObject{{QStringLiteral("ifc_path"), ifcPath}},
        QJsonArray{},
        wsDir.path(),
        extImages,
        extFiles);
    QCOMPARE(extFiles.size(), 1);
    QCOMPARE(QDir::cleanPath(extFiles.first().filePath), QDir::cleanPath(ifcPath));

    {
        AiAgentService paneSvc;
        AiSettingsData paneSettings;
        AiChatSessionPane standalonePane(&paneSvc, nullptr, paneSettings, false, AiExecutionMode::Autonomous);
        QList<QPair<QString, QString>> hits;
        standalonePane.setArtifactActionInterceptor([&hits](const QString &kind, const QString &path) {
            hits.append({kind, path});
            return true;
        });
        standalonePane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("open-artifact"), ifcPath)));
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits.last().first, QStringLiteral("ifc_3d_viewer"));
        QCOMPARE(hits.last().second, QDir::cleanPath(ifcPath));

        standalonePane.activateChatLink(QUrl::fromLocalFile(ifcPath));
        QCOMPARE(hits.last().first, QStringLiteral("ifc_3d_viewer"));

        standalonePane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(
            QStringLiteral("open-artifact"), wsDir.filePath(QStringLiteral("missing_ui04.ifc")))));
        QCOMPARE(hits.last().first, QStringLiteral("missing_file"));

        standalonePane.setArtifactActionInterceptor(nullptr);
        standalonePane.activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("open-artifact"), ifcPath)));
        QVERIFY(standalonePane.embeddedIfc3dViewer() != nullptr);
        QVERIFY(standalonePane.embeddedIfc3dViewer()->isLoaded());
        QCOMPARE(standalonePane.embeddedIfc3dViewer()->currentFilePath(), QDir::cleanPath(ifcPath));
    }

    // =========================================================================
    // Part A2 & B: AiStandaloneMainWindow Explorer/Chat -> 3D Viewer & Project Twin Sync UI
    // =========================================================================
    IAiHostBridge *prevHost = AiHostRegistry::hasCustomHost() ? AiHostRegistry::host() : nullptr;
    struct HostRestoreGuard {
        IAiHostBridge *prev = nullptr;
        ~HostRestoreGuard() { AiHostRegistry::setHost(prev); }
    } hostGuard{prevHost};
    AiStandaloneHostBridge::install();

    AiStandaloneMainWindow win;
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    AiWorkspaceExplorer *exp = win.workspaceExplorer();
    QVERIFY(exp != nullptr);
    if (!exp->isVisible()) exp->setVisible(true);
    exp->setRootFolder(wsDir.path());

    auto *tree = exp->findChild<QTreeView *>();
    QVERIFY(tree != nullptr);
    auto *fsModel = qobject_cast<QFileSystemModel *>(tree->model());
    QVERIFY(fsModel != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(fsModel->index(ifcPath).isValid(), 5000);
    const QModelIndex ifcIdx = fsModel->index(ifcPath);
    tree->setCurrentIndex(ifcIdx);
    tree->selectionModel()->select(ifcIdx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);

    auto *primaryActBtn = exp->findChild<QPushButton *>(QStringLiteral("wsPrimaryActionBtn"));
    QVERIFY(primaryActBtn != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(primaryActBtn->text().contains(QStringLiteral("3D-вид IFC")), 3000);
    bool foundAuditIfcBtn = false;
    for (QPushButton *b : exp->findChildren<QPushButton *>(QStringLiteral("wsActionBtn"))) {
        if (!b->isHidden() && b->text().contains(QStringLiteral("Аудит IFC"))) {
            foundAuditIfcBtn = true;
            break;
        }
    }
    QVERIFY(foundAuditIfcBtn);

    // Click primary Explorer action -> opens built-in 3D IFC viewer in main window
    QTest::mouseClick(primaryActBtn, Qt::LeftButton);
    QVERIFY(win.ifc3dViewerDialog() != nullptr);
    QVERIFY(win.ifc3dViewerDialog()->isVisible());
    QVERIFY(!win.ifc3dViewerDialog()->isModal());
    AiIfc3dViewerWidget *mainViewer = win.openIfc3dViewerTool(QString());
    QVERIFY(mainViewer != nullptr && mainViewer->isLoaded());
    QCOMPARE(mainViewer->currentFilePath(), QDir::cleanPath(ifcPath));

    // Clicking .ifc in chat card dispatches to the same shared 3D viewer dialog
    AiChatSessionPane *activePane = win.chatDock() ? win.chatDock()->activeSessionPane() : nullptr;
    QVERIFY(activePane != nullptr);
    activePane->activateChatLink(QUrl(AiTranscriptRenderer::makeArtifactActionUrl(QStringLiteral("open-artifact"), ifcPath)));
    QCOMPARE(win.openIfc3dViewerTool(QString()), mainViewer);

    // Quick storey solo combo + isometric combo on AiIfc3dViewerWidget
    auto *isoCombo = mainViewer->findChild<QComboBox *>(QStringLiteral("aiIfcIsoPresetCombo"));
    auto *storeyCombo = mainViewer->findChild<QComboBox *>(QStringLiteral("aiIfcStoreyCombo"));
    QVERIFY(isoCombo && storeyCombo);
    QCOMPARE(storeyCombo->count(), 3); // "Все этажи" + 2 storeys
    const QImage allStoreysImg = mainViewer->renderedImage();
    QVERIFY(!allStoreysImg.isNull());

    storeyCombo->setCurrentIndex(1);
    QCOMPARE(mainViewer->visibleStoreys().size(), 1);
    QVERIFY(!mainViewer->activeSoloStorey().isEmpty());
    QVERIFY(mainViewer->renderedImage() != allStoreysImg);

    // Error guard: nonexistent storey returns false without altering visible storeys
    QCOMPARE(mainViewer->selectStoreySolo(QStringLiteral("NO_SUCH_STOREY_99")), false);
    QCOMPARE(mainViewer->visibleStoreys().size(), 1);

    storeyCombo->setCurrentIndex(0);
    QCOMPARE(mainViewer->visibleStoreys().size(), 2);
    QVERIFY(mainViewer->activeSoloStorey().isEmpty());

    const int isoNeIdx = isoCombo->findData(QStringLiteral("iso_ne"));
    QVERIFY(isoNeIdx >= 0);
    isoCombo->setCurrentIndex(isoNeIdx);
    QCOMPARE(mainViewer->camera().preset, QStringLiteral("iso_ne"));
    QVERIFY(mainViewer->renderedImage() != allStoreysImg);

    // Project Twin status indicator + "Проверить синхронизацию" button
    const QString twinRoot = QDir::cleanPath(twinDir.path());
    const QString twinPlan1 = QDir(twinRoot).filePath(QStringLiteral("01_AR/AR_01_Plan_1F.dwg"));
    const QString twinBoq = QDir(twinRoot).filePath(QStringLiteral("04_Docs/BOQ.xlsx"));
    QVERIFY(writeBytes(twinPlan1, QByteArray("synthetic_ar_1")));

    AiBuildingIr twinIr = ir;
    twinIr.artifacts = {
        AiTwinArtifact{QStringLiteral("ar_plan_1f"), QStringLiteral("01_AR/AR_01_Plan_1F.dwg"), QStringLiteral("dwg"),
                       {QStringLiteral("twin")}, QString(), QString(), QString()},
        AiTwinArtifact{QStringLiteral("boq_xlsx"), QStringLiteral("04_Docs/BOQ.xlsx"), QStringLiteral("xlsx"),
                       {QStringLiteral("twin"), QStringLiteral("ar_plan_1f")}, QString(), QString(), QString()}
    };
    QString err;
    QVERIFY2(AiProjectTwinSync::stampArtifactSynced(twinIr, QStringLiteral("ar_plan_1f"), twinRoot, &err), qPrintable(err));
    const QString twinPath = QDir(twinRoot).filePath(QStringLiteral("00_Brief/project_twin.json"));
    QVERIFY2(twinIr.saveToFile(twinPath, &err), qPrintable(err));

    win.chatDock()->attachLocalFolders(QStringList{twinRoot});
    auto *twinStatusBtn = activePane->findChild<QPushButton *>(QStringLiteral("aiAttachTwinStatusBtn"));
    auto *twinCheckBtn = activePane->findChild<QPushButton *>(QStringLiteral("aiAttachTwinCheckSyncBtn"));
    QPushButton *mainTwinBtn = win.twinStatusButton();
    QVERIFY(twinStatusBtn && twinCheckBtn && mainTwinBtn);
    QVERIFY(twinStatusBtn->isVisible());
    QVERIFY(twinCheckBtn->isVisible());
    QVERIFY(mainTwinBtn->isVisible());
    QVERIFY(twinStatusBtn->text().contains(QStringLiteral("OUT_OF_SYNC")));
    QVERIFY(mainTwinBtn->text().contains(QStringLiteral("OUT_OF_SYNC")));
    QVERIFY(twinCheckBtn->text().contains(QStringLiteral("Проверить синхронизацию")));

    // Complete missing artifact -> stamp -> click "Проверить синхронизацию" -> updates to IN_SYNC
    QVERIFY(writeBytes(twinBoq, QByteArray("synthetic_boq")));
    QVERIFY2(AiProjectTwinSync::stampArtifactSynced(twinIr, QStringLiteral("boq_xlsx"), twinRoot, &err), qPrintable(err));
    QVERIFY2(twinIr.saveToFile(twinPath, &err), qPrintable(err));

    QTest::mouseClick(twinCheckBtn, Qt::LeftButton);
    QVERIFY(twinStatusBtn->text().contains(QStringLiteral("IN_SYNC")));
    QVERIFY(mainTwinBtn->text().contains(QStringLiteral("IN_SYNC")));
    const QString chatTextAfterSync = activePane->findChild<QTextBrowser *>()->toPlainText();
    QVERIFY(chatTextAfterSync.contains(QStringLiteral("Проверка синхронизации Project Twin")));
    QVERIFY(chatTextAfterSync.contains(QStringLiteral("IN_SYNC")));

    QAction *menuCheckTwinAct = win.findChild<QAction *>(QStringLiteral("aiActionCheckTwinSync"));
    QVERIFY(menuCheckTwinAct != nullptr);
    menuCheckTwinAct->trigger();
    QVERIFY(mainTwinBtn->text().contains(QStringLiteral("IN_SYNC")));

    // Error input: corrupt project_twin.json degrades gracefully and shows error badge
    QVERIFY(writeBytes(twinPath, QByteArray("{ broken_twin_json")));
    QTest::mouseClick(twinCheckBtn, Qt::LeftButton);
    QVERIFY(twinStatusBtn->text().contains(QStringLiteral("ошибка")));
    QVERIFY(mainTwinBtn->text().contains(QStringLiteral("ошибка")));

    // Boundary case: folder without project_twin.json hides Twin row & sync button and reports NOT_FOUND cleanly
    QVERIFY(writeBytes(noTwinDir.filePath(QStringLiteral("readme.md")), QByteArray("# Empty\n")));
    activePane->onClearAttachedDocsClicked();
    win.chatDock()->attachLocalFolders(QStringList{noTwinDir.path()});
    QVERIFY(!twinStatusBtn->isVisible());
    QVERIFY(!twinCheckBtn->isVisible());
    QVERIFY(!mainTwinBtn->isVisible());
    auto *clearAttachBtn = activePane->findChild<QPushButton *>(QStringLiteral("aiAttachClearBtn"));
    QVERIFY(clearAttachBtn != nullptr);
    QVERIFY(!clearAttachBtn->isVisible());
    auto *actionsBtn = activePane->findChild<QPushButton *>(QStringLiteral("aiAttachActionsBtn"));
    QVERIFY(actionsBtn != nullptr && actionsBtn->menu() != nullptr);
    emit actionsBtn->menu()->aboutToShow();
    bool hasReviewAction = false;
    for (QAction *act : actionsBtn->menu()->actions()) {
        if (act->text().contains(QStringLiteral("Инженерное ревью"))) {
            hasReviewAction = true;
            break;
        }
    }
    QVERIFY2(hasReviewAction, "Expected 'Инженерное ревью' inside Действия menu");
    QCOMPARE(win.chatDock()->checkActiveFolderTwinSync(true), QStringLiteral("NOT_FOUND"));
    QVERIFY(activePane->findChild<QTextBrowser *>()->toPlainText().contains(QStringLiteral("не найден")));

    QVERIFY(win.close());

    // =========================================================================
    // Part C: AiEvalDialog Filter Persistence & Visual A/B PNG Render Comparison
    // =========================================================================
    auto makePng = [](const QString &path, const QColor &bg, const QColor &boxCol) -> bool {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QImage img(96, 64, QImage::Format_RGB32);
        img.fill(bg);
        QPainter p(&img);
        p.fillRect(16, 12, 48, 36, boxCol);
        p.end();
        return img.save(path, "PNG");
    };

    const QString reportsDir = evalDir.filePath(QStringLiteral("reports"));
    const QString customCasesDir = evalDir.filePath(QStringLiteral("custom_cases"));
    const QString baseDiffPng = evalDir.filePath(QStringLiteral("pngs/base_diff.png"));
    const QString candDiffPng = evalDir.filePath(QStringLiteral("pngs/cand_diff.png"));
    const QString sameBasePng = evalDir.filePath(QStringLiteral("pngs/same_base.png"));
    const QString sameCandPng = evalDir.filePath(QStringLiteral("pngs/same_cand.png"));
    const QString missingPng = evalDir.filePath(QStringLiteral("pngs/missing_render.png"));
    const QString corruptPng = evalDir.filePath(QStringLiteral("pngs/corrupt_render.png"));

    QVERIFY(makePng(baseDiffPng, Qt::white, Qt::red));
    QVERIFY(makePng(candDiffPng, Qt::white, Qt::blue));
    QVERIFY(makePng(sameBasePng, Qt::white, Qt::darkGreen));
    QVERIFY(makePng(sameCandPng, Qt::white, Qt::darkGreen));
    QVERIFY(writeBytes(corruptPng, QByteArray("NOT_A_VALID_PNG_PAYLOAD")));

    auto makeVisualCase = [](const QString &cid, const QString &artPath) {
        AiEvalCaseReport r;
        r.caseId = cid;
        r.title = cid;
        r.category = QStringLiteral("CAD Visual");
        r.passed = true;
        r.checksPassed = 1;
        r.checksTotal = 1;
        r.checks << AiEvalCheckResult{QStringLiteral("render_check"), true, QStringLiteral("OK")};
        r.stepsCount = 1;
        r.toolCallsCount = 1;
        r.elapsedMs = 500;
        r.generatedArtifacts << artPath;
        return r;
    };

    AiEvalSuiteReport baseRun;
    baseRun.runId = QStringLiteral("ui04_base_run");
    baseRun.modelName = QStringLiteral("model-alpha");
    baseRun.providerName = QStringLiteral("BaseProvider");
    baseRun.startedAt = QDateTime(QDate(2026, 12, 18), QTime(9, 0, 0));
    baseRun.finishedAt = QDateTime(QDate(2026, 12, 18), QTime(9, 0, 5));
    baseRun.cases << makeVisualCase(QStringLiteral("case_diff"), baseDiffPng)
                  << makeVisualCase(QStringLiteral("case_same"), sameBasePng)
                  << makeVisualCase(QStringLiteral("case_broken"), missingPng);
    QVERIFY2(AiEvalStore::saveRun(baseRun, reportsDir, &err), qPrintable(err));
    QVERIFY2(AiEvalStore::setRunBaseline(baseRun.jsonReportPath, true, QStringLiteral("Base A"), &err), qPrintable(err));

    AiEvalSuiteReport candRun;
    candRun.runId = QStringLiteral("ui04_cand_run");
    candRun.modelName = QStringLiteral("model-beta");
    candRun.providerName = QStringLiteral("CandProvider");
    candRun.startedAt = QDateTime(QDate(2026, 12, 18), QTime(9, 5, 0));
    candRun.finishedAt = QDateTime(QDate(2026, 12, 18), QTime(9, 5, 4));
    candRun.cases << makeVisualCase(QStringLiteral("case_diff"), candDiffPng)
                  << makeVisualCase(QStringLiteral("case_same"), sameCandPng)
                  << makeVisualCase(QStringLiteral("case_broken"), corruptPng);
    QVERIFY2(AiEvalStore::saveRun(candRun, reportsDir, &err), qPrintable(err));

    AiProviderProfile evalProf;
    evalProf.id = QStringLiteral("ui04_prof");
    evalProf.displayName = QStringLiteral("UI04 Profile");
    evalProf.provider = AiProviderType::Ollama;
    evalProf.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
    evalProf.model = QStringLiteral("qwen2.5:14b");

    AiEvalRunConfig evalCfg;
    evalCfg.profile = evalProf;
    evalCfg.outputDir = reportsDir;
    evalCfg.customCasesDir = customCasesDir;

    AiAgentService evalSvc;
    QString pickedCat;
    int savedVisibleCount = 0;
    {
        AiEvalDialog dlg1(&evalSvc, evalCfg, nullptr, {evalProf}, 0);
        dlg1.applyPresetById(QStringLiteral("smoke_fast"));

        for (QComboBox *cb : dlg1.findChildren<QComboBox *>()) {
            if (cb->count() >= 2 && cb->itemText(0).contains(QStringLiteral("Все категории"))) {
                for (int i = 1; i < cb->count(); ++i) {
                    const QString cData = cb->itemData(i).toString();
                    if (!cData.isEmpty()) {
                        pickedCat = cData;
                        break;
                    }
                }
                break;
            }
        }
        QVERIFY(!pickedCat.isEmpty());
        dlg1.setCategoryFilter(pickedCat);
        dlg1.setSearchFilter(QStringLiteral("a"));
        savedVisibleCount = dlg1.visibleCaseCount();
    }

    // Reopening AiEvalDialog restores preset, category filter, and search query cleanly
    {
        AiEvalDialog dlg2(&evalSvc, evalCfg, nullptr, {evalProf}, 0);
        QCOMPARE(dlg2.activePresetId(), QStringLiteral("smoke_fast"));
        QCOMPARE(dlg2.categoryFilter(), pickedCat);
        QCOMPARE(dlg2.searchFilter(), QStringLiteral("a"));
        QCOMPARE(dlg2.visibleCaseCount(), savedVisibleCount);
    }

    // Corrupt/stale saved category falls back to "All categories" without crashing
    {
        QSettings st(QDir(reportsDir).filePath(QStringLiteral("eval_ui_state.ini")), QSettings::IniFormat);
        st.setValue(QStringLiteral("eval_dialog/category"), QStringLiteral("__NONEXISTENT_CATEGORY_XYZ__"));
        st.sync();
    }
    {
        AiEvalDialog dlg3(&evalSvc, evalCfg, nullptr, {evalProf}, 0);
        QCOMPARE(dlg3.categoryFilter(), QString());

        QVERIFY(dlg3.selectBaselineByRunId(QStringLiteral("ui04_base_run")));
        QCOMPARE(dlg3.comparisonDeltaRowCount(), 3);

        QVERIFY(dlg3.selectComparisonCaseById(QStringLiteral("case_diff")));
        QCOMPARE(dlg3.comparisonVisualPairCount(), 1);
        QVERIFY(dlg3.comparisonVisualDiffPct() > 5.0);
        const QString diffHtml = dlg3.comparisonVisualHtml();
        QVERIFY(diffHtml.contains(QStringLiteral("data:image/png;base64,")));
        QVERIFY(diffHtml.contains(QStringLiteral("Base A")));

        QVERIFY(dlg3.selectComparisonCaseById(QStringLiteral("case_same")));
        QCOMPARE(dlg3.comparisonVisualPairCount(), 1);
        QVERIFY(dlg3.comparisonVisualDiffPct() < 0.01);
        QVERIFY(dlg3.comparisonVisualHtml().contains(QStringLiteral("Идентичны")));

        QVERIFY(dlg3.selectComparisonCaseById(QStringLiteral("case_broken")));
        QCOMPARE(dlg3.comparisonVisualPairCount(), 0);
        QVERIFY(dlg3.comparisonVisualHtml().contains(QStringLiteral("недоступен/повреждён")));
    }
}

void tst_AiDrawingUi::testOrch02ChatSessionPaneProjectTeamButtonAndScenarioUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    QString srcTwin = QFINDTESTDATA("../examples/house_2f_pilot/00_Brief/project_twin.example.json");
    if (srcTwin.isEmpty() || !QFile::exists(srcTwin)) {
        const QStringList candidates = {
            QDir::current().filePath(QStringLiteral("examples/house_2f_pilot/00_Brief/project_twin.example.json")),
            QDir::current().filePath(QStringLiteral("../examples/house_2f_pilot/00_Brief/project_twin.example.json")),
            QDir::current().filePath(QStringLiteral("../../examples/house_2f_pilot/00_Brief/project_twin.example.json")),
            QDir::current().filePath(QStringLiteral("../../../examples/house_2f_pilot/00_Brief/project_twin.example.json"))
        };
        for (const QString &c : candidates) {
            if (QFile::exists(c)) {
                srcTwin = c;
                break;
            }
        }
    }
    QVERIFY2(!srcTwin.isEmpty() && QFile::exists(srcTwin), "Missing project_twin.example.json");

    const QString projectRoot = tmp.filePath(QStringLiteral("pilot_house"));
    const QString briefDir = QDir(projectRoot).filePath(QStringLiteral("00_Brief"));
    QVERIFY(QDir().mkpath(briefDir));
    QVERIFY(QFile::copy(srcTwin, QDir(briefDir).filePath(QStringLiteral("project_twin.json"))));

    AiAgentService svc;
    AiSettingsData settings;
    auto *pane = new AiChatSessionPane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);

    auto *teamToggleBtn = pane->findChild<QPushButton *>(QStringLiteral("aiProjectTeamBtn"));
    auto *attachTeamBtn = pane->findChild<QPushButton *>(QStringLiteral("aiAttachProjectTeamBtn"));
    QVERIFY(teamToggleBtn != nullptr);
    QVERIFY(attachTeamBtn != nullptr);
    QCOMPARE(teamToggleBtn->isCheckable(), true);
    QCOMPARE(pane->isProjectTeamMode(), false);

    // Workflows menu includes built-in Project Team scenario
    QMenu wfMenu;
    pane->populateWorkflowsMenu(&wfMenu);
    bool hasTeamWorkflow = false;
    auto scanMenu = [&](auto &&self, QMenu *m) -> void {
        if (!m || hasTeamWorkflow) return;
        for (QAction *act : m->actions()) {
            if (!act) continue;
            if (act->text().contains(QStringLiteral("Проектная команда"))) {
                hasTeamWorkflow = true;
                return;
            }
            if (act->menu()) self(self, act->menu());
        }
    };
    scanMenu(scanMenu, &wfMenu);
    QVERIFY(hasTeamWorkflow);

    // Attaching folder with project_twin.json surfaces the Project Team launch button
    pane->attachLocalFolders({projectRoot});
    QVERIFY(!attachTeamBtn->isHidden());

    auto makeTurn = [](const QString &rid, const QString &summary, int findings, const QString &action) {
        AiRecordedTurn t;
        t.responseId = rid;
        t.response.ok = true;
        t.response.usage = AiTokenUsage{90, 30, 0, 120, 0.01};
        t.response.content = QStringLiteral("{\"summary\":\"%1\",\"findings_count\":%2,\"proposed_actions\":[{\"action\":\"%3\",\"target\":\"project_twin.json\"}]}")
                                 .arg(summary).arg(findings).arg(action);
        t.response.rawAssistantMessage = QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), t.response.content}
        };
        return t;
    };

    pane->setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
        makeTurn(QStringLiteral("ui_ar"), QStringLiteral("АР планы и фасады согласованы"), 1, QStringLiteral("Проверить марку ОК-2")),
        makeTurn(QStringLiteral("ui_kr"), QStringLiteral("КР схема проверена (предварительный подбор; требует проверки конструктором/МКЭ)"), 2, QStringLiteral("Проверить прогон перекрытия")),
        makeTurn(QStringLiteral("ui_mep"), QStringLiteral("ЭОМ/ОВ/ВК нагрузки увязаны"), 2, QStringLiteral("Уточнить диаметр стояка")),
        makeTurn(QStringLiteral("ui_norm"), QStringLiteral("Нормоконтроль: замечания сведены"), 1, QStringLiteral("Выпустить сводную ведомость"))
    }));

    // Toggle Project Team mode via toolbar button and submit prompt
    teamToggleBtn->click();
    QCOMPARE(pane->isProjectTeamMode(), true);
    pane->submitPromptText(QStringLiteral("Комплексная проверка коттеджа перед выпуском"), true);

    const QJsonObject rep = pane->lastProjectTeamReport();
    QVERIFY2(rep.value(QStringLiteral("ok")).toBool(), qPrintable(rep.value(QStringLiteral("error")).toString()));
    QCOMPARE(rep.value(QStringLiteral("completed_disciplines")).toInt(), 4);
    QCOMPARE(rep.value(QStringLiteral("total_findings")).toInt(), 6);
    QVERIFY(rep.value(QStringLiteral("final_summary_markdown")).toString().contains(QStringLiteral("Сводный отчёт ГИП")));

    AiAgentTelemetryBar *bar = pane->agentTelemetryBar();
    QVERIFY(bar != nullptr);
    QCOMPARE(bar->specialistCallCount(), 4);
    QVERIFY2(bar->specialistText().contains(QStringLiteral("(6)")),
             qPrintable(bar->specialistText()));
    QVERIFY(bar->dagPlanText().contains(QStringLiteral("4/4")));

    auto *chatBrowser = pane->findChild<QTextBrowser *>();
    QVERIFY(chatBrowser != nullptr);
    const QString txt = chatBrowser->toPlainText();
    QVERIFY(txt.contains(QStringLiteral("Проектная команда")));
    QVERIFY(txt.contains(QStringLiteral("АР планы и фасады согласованы")));
    QVERIFY(txt.contains(QStringLiteral("Нормоконтроль: замечания сведены")));

    // Error guard: launching Project Team in a session with no attached project_twin.json fails cleanly
    auto *emptyPane = new AiChatSessionPane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
    emptyPane->setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>());
    const QJsonObject noTwinRep = emptyPane->runProjectTeamSession(QStringLiteral("Проверка без twin"));
    QCOMPARE(noTwinRep.value(QStringLiteral("ok")).toBool(), false);
    QVERIFY(!noTwinRep.value(QStringLiteral("error")).toString().isEmpty());

    delete emptyPane;
    delete pane;
}

void tst_AiDrawingUi::testBench03EvalDialogCadHardPresetAndAbUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString reportsDir = tmp.filePath(QStringLiteral("eval_reports"));
    const QString customCasesDir = tmp.filePath(QStringLiteral("custom_cases"));
    QVERIFY(QDir().mkpath(reportsDir));
    QVERIFY(QDir().mkpath(customCasesDir));

    AiProviderProfile apiProf;
    apiProf.id = QStringLiteral("bench03_api_ollama");
    apiProf.displayName = QStringLiteral("Qwen Local API");
    apiProf.provider = AiProviderType::Ollama;
    apiProf.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
    apiProf.model = QStringLiteral("qwen2.5:32b");

    AiProviderProfile cliProf;
    cliProf.id = QStringLiteral("bench03_cli_claude");
    cliProf.displayName = QStringLiteral("Claude Subscription");
    cliProf.provider = AiProviderType::ClaudeCli;
    cliProf.model = QStringLiteral("claude-sonnet-4-5");

    AiProviderProfile unreadyProf;
    unreadyProf.id = QStringLiteral("bench03_unready_openai");
    unreadyProf.displayName = QStringLiteral("OpenAI NoKey");
    unreadyProf.provider = AiProviderType::OpenAI;
    unreadyProf.model = QStringLiteral("gpt-4o");
    unreadyProf.apiKey.clear();

    AiEvalRunConfig cfg;
    cfg.profile = apiProf;
    cfg.outputDir = reportsDir;
    cfg.customCasesDir = customCasesDir;

    AiAgentService svc;
    {
        AiEvalDialog dlg(&svc, cfg, nullptr, {apiProf, cliProf, unreadyProf}, 0);

        const QStringList presetIds = dlg.availablePresetIds();
        QVERIFY(presetIds.contains(QStringLiteral("cad_hard")));
        QVERIFY(presetIds.contains(QStringLiteral("cad_dwg")));

        auto *cadHardBtn = dlg.findChild<QPushButton *>(QStringLiteral("aiEvalCadHardBtn"));
        QVERIFY(cadHardBtn != nullptr);
        cadHardBtn->click();

        QCOMPARE(dlg.activePresetId(), QStringLiteral("cad_hard"));
        const QStringList checked = dlg.checkedCaseIds();
        QCOMPARE(checked.size(), 6);
        QVERIFY(checked.contains(QStringLiteral("dwg_complex_assembly_multiview")));
        QVERIFY(checked.contains(QStringLiteral("dwg_complex_multilayout_surgical_edit")));
        QCOMPARE(dlg.checkedCaseCount(), 6);

        // Build A/B configs across models & CLI subscriptions, skipping unready profiles
        const QList<AiEvalRunConfig> batch = dlg.buildAbBatchConfigsForProfiles({}, QStringLiteral("cad_hard"));
        QCOMPARE(batch.size(), 2);
        QCOMPARE(batch.at(0).profile.id, apiProf.id);
        QCOMPARE(batch.at(1).profile.id, cliProf.id);
        for (const AiEvalRunConfig &bc : batch) {
            QCOMPARE(bc.presetId, QStringLiteral("cad_hard"));
            QCOMPARE(bc.selectedCaseIds.size(), 6);
            QVERIFY(bc.selectedCaseIds.contains(QStringLiteral("dwg_complex_assembly_multiview")));
            QVERIFY(bc.selectedCaseIds.contains(QStringLiteral("dwg_complex_multilayout_surgical_edit")));
            QCOMPARE(bc.markAsBaseline, false);
        }
        QVERIFY(!batch.at(0).runTag.contains(QStringLiteral("[CLI]")));
        QVERIFY(batch.at(1).runTag.contains(QStringLiteral("[CLI]")));

        // Error / edge cases
        QVERIFY(dlg.buildAbBatchConfigsForProfiles({QStringLiteral("nonexistent_profile")}, QStringLiteral("cad_hard")).isEmpty());
        QVERIFY(dlg.buildAbBatchConfigsForProfiles({}, QStringLiteral("nonexistent_preset")).isEmpty());
    }

    // Saved preset state ("cad_hard") restores cleanly on reopen
    {
        AiEvalDialog dlg2(&svc, cfg, nullptr, {apiProf, cliProf, unreadyProf}, 0);
        QCOMPARE(dlg2.activePresetId(), QStringLiteral("cad_hard"));
        QCOMPARE(dlg2.checkedCaseCount(), 6);

        // Unknown preset ID safely leaves zero checked cases without crashing
        dlg2.applyPresetById(QStringLiteral("unknown_preset_xyz"));
        QCOMPARE(dlg2.checkedCaseCount(), 0);
    }
}

void tst_AiDrawingUi::testPlanModeSaveProjectTwinDraftRedirect()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projectRoot = tmp.filePath(QStringLiteral("empty_house_proj"));
    QVERIFY(QDir().mkpath(projectRoot));

    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
    pane.attachLocalPaths({projectRoot});

    // 1. Fetch valid minimal schema JSON via read-only get_schema=true in Plan Mode
    AiToolExecutionContext planCtx = AiToolExecutionContext::makeInteractiveChat(
        static_cast<int>(AiExecutionMode::PlanStaging), {projectRoot}, false);
    planCtx.forceNoDbUpload = true;
    planCtx.forceSandboxTempOnly = true;

    AiToolCall schemaTc;
    schemaTc.id = QStringLiteral("tc_schema");
    schemaTc.name = QStringLiteral("save_project_twin");
    schemaTc.arguments = QJsonObject{{QStringLiteral("get_schema"), true}};
    const QJsonObject schemaRes = pane.handleToolInPlanMode(schemaTc, planCtx);
    QVERIFY2(schemaRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(schemaRes).toJson(QJsonDocument::Compact))));
    const QJsonObject minTwin = schemaRes.value(QStringLiteral("result")).toObject()
                                    .value(QStringLiteral("minimal_example")).toObject();
    QVERIFY(!minTwin.isEmpty());

    // 2. Call save_project_twin in Plan Mode -> writes temp draft, stages save_local_file, leaves target folder untouched!
    AiToolCall saveTc;
    saveTc.id = QStringLiteral("tc_save");
    saveTc.name = QStringLiteral("save_project_twin");
    saveTc.arguments = QJsonObject{
        {QStringLiteral("twin_json"), minTwin},
        {QStringLiteral("output_path"), QStringLiteral("00_Brief/project_twin.json")},
        {QStringLiteral("project_root"), projectRoot}
    };
    const QJsonObject saveRes = pane.handleToolInPlanMode(saveTc, planCtx);
    QVERIFY2(saveRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(saveRes).toJson(QJsonDocument::Compact))));
    const QJsonObject savePayload = saveRes.value(QStringLiteral("result")).toObject();
    QVERIFY(savePayload.value(QStringLiteral("staged_for_review")).toBool(false));
    const QString draftPath = savePayload.value(QStringLiteral("draft_file_path")).toString();
    QVERIFY(!draftPath.isEmpty() && QFileInfo::exists(draftPath));
    QVERIFY(!QFileInfo::exists(QDir(projectRoot).filePath(QStringLiteral("00_Brief/project_twin.json"))));
    QCOMPARE(pane.mStagedActions.size(), 1);
    QCOMPARE(pane.mStagedActions.first().toolName, QStringLiteral("save_local_file"));

    // 3. resolveActiveTwinDraftForArgs transparently resolves the draft for downstream twin tools
    const QString resolved = pane.resolveActiveTwinDraftForArgs(QJsonObject{
        {QStringLiteral("file_path"), QStringLiteral("00_Brief/project_twin.json")},
        {QStringLiteral("project_root"), projectRoot}
    });
    QCOMPARE(QDir::cleanPath(resolved), QDir::cleanPath(draftPath));

    // 4. Subsequent build_dwg_from_twin in Plan Mode uses the active temp draft and produces a valid DWG draft!
    AiToolCall dwgTc;
    dwgTc.id = QStringLiteral("tc_dwg");
    dwgTc.name = QStringLiteral("build_dwg_from_twin");
    dwgTc.arguments = QJsonObject{
        {QStringLiteral("file_path"), QStringLiteral("00_Brief/project_twin.json")},
        {QStringLiteral("project_root"), projectRoot},
        {QStringLiteral("level"), QStringLiteral("L1")},
        {QStringLiteral("discipline"), QStringLiteral("AR")},
        {QStringLiteral("output_path"), QStringLiteral("01_AR/AR_01_Plan_1F.dwg")},
        {QStringLiteral("also_render_preview"), false}
    };
    const QJsonObject dwgRes = pane.handleToolInPlanMode(dwgTc, planCtx);
    QVERIFY2(dwgRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(dwgRes).toJson(QJsonDocument::Compact))));
    const QString dwgOut = dwgRes.value(QStringLiteral("result")).toObject()
                               .value(QStringLiteral("output_path")).toString();
    QVERIFY(!dwgOut.isEmpty() && QFileInfo::exists(dwgOut));
    QVERIFY(!QFileInfo::exists(QDir(projectRoot).filePath(QStringLiteral("01_AR/AR_01_Plan_1F.dwg"))));
}

void tst_AiDrawingUi::testReasoningLoopAbortResumableLinksAndRetryState()
{
    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);

    pane.mMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), QStringLiteral("Подготовь модель и комплект документации.")}
    });
    pane.mBusy = true;
    pane.mAutoLoopRecoveryCount = 2;
    pane.mStreamingReasoningBuffer = QStringLiteral("Шаг 1: расчёт параметров.\nШаг 2: проверка геометрии.\n");

    pane.handleReasoningLoopAbort(QStringLiteral("многократный повтор блока рассуждений (4 раз)"), false);

    QVERIFY(!pane.mBusy);
    QVERIFY(pane.mPausedOnError);
    QCOMPARE(pane.mAutoLoopRecoveryCount, 0);
    QVERIFY(!pane.mTranscript.isEmpty());

    QString lastSystemHtml;
    for (int i = pane.mTranscript.size() - 1; i >= 0; --i) {
        if (pane.mTranscript[i].kind == AiTranscriptEntry::Kind::SystemNote) {
            lastSystemHtml = pane.mTranscript[i].rawText;
            break;
        }
    }
    QVERIFY2(lastSystemHtml.contains(QStringLiteral("vproject-ai://retry-last")),
             qPrintable(lastSystemHtml));
    QVERIFY2(lastSystemHtml.contains(QStringLiteral("vproject-ai://retry-last?low-reasoning=1")),
             qPrintable(lastSystemHtml));
    QCOMPARE(pane.mMessages.last().toObject().value(QStringLiteral("role")).toString(),
             QStringLiteral("assistant"));
}

void tst_AiDrawingUi::testChatViewLinkClickDoesNotLeakSelectionOrAnchor()
{
    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);

    QVERIFY(pane.mChatView != nullptr);
    QVERIFY(!(pane.mChatView->textInteractionFlags() & Qt::LinksAccessibleByKeyboard));

    AiToolLogEntry log;
    log.toolName = QStringLiteral("get_context");
    log.friendlyName = AiTranscriptRenderer::friendlyToolName(log.toolName);
    log.ok = true;
    log.outcomeSummary = QStringLiteral("Готово");
    pane.mToolLogs.append(log);
    pane.appendToolLogNote(0);

    // Simulate a leftover selection covering the appended "Подробно" link block
    QTextCursor cur = pane.mChatView->textCursor();
    cur.movePosition(QTextCursor::Start);
    cur.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
    pane.mChatView->setTextCursor(cur);
    QVERIFY(pane.mChatView->textCursor().hasSelection());

    // Invoke non-modal anchor handler; selection must clear cleanly without leaking anchor formatting
    pane.onAnchorClicked(QUrl(QStringLiteral("vproject-ai://copy-msg/999")));
    QVERIFY(!pane.mChatView->textCursor().hasSelection());

    pane.appendUserOrAssistantMessage(QStringLiteral("ИИ-Инженер"), false, QStringLiteral("Следующий обычный текст."));
    const QTextBlock lastBlk = pane.mChatView->document()->lastBlock();
    QVERIFY(!lastBlk.charFormat().isAnchor());
    QVERIFY(lastBlk.charFormat().anchorHref().isEmpty());
}

void tst_AiDrawingUi::testStandaloneUiZeroThirdPartyBrandingAndVisionStrip()
{
    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);

    QVERIFY2(!pane.mApproveBtn->text().contains(QStringLiteral("Баз"), Qt::CaseInsensitive),
             qPrintable(pane.mApproveBtn->text()));
    QVERIFY2(!pane.mApproveBtn->text().contains(QStringLiteral("VProject"), Qt::CaseInsensitive),
             qPrintable(pane.mApproveBtn->text()));
    QVERIFY2(!pane.mModeCombo->toolTip().contains(QStringLiteral("Баз"), Qt::CaseInsensitive),
             qPrintable(pane.mModeCombo->toolTip()));
    QVERIFY2(!pane.mModeCombo->toolTip().contains(QStringLiteral("VProject"), Qt::CaseInsensitive),
             qPrintable(pane.mModeCombo->toolTip()));

    for (const char *tn : {"get_domain_guide", "open_ui_view", "load_document_file"}) {
        const QString lbl = AiTranscriptRenderer::friendlyToolName(QString::fromLatin1(tn));
        QVERIFY2(!lbl.contains(QStringLiteral("VProject"), Qt::CaseInsensitive), qPrintable(lbl));
        QVERIFY2(!lbl.contains(QStringLiteral("Баз"), Qt::CaseInsensitive), qPrintable(lbl));
    }

    // Old base64 vision images must be stripped unconditionally from mMessages
    pane.mMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), QStringLiteral("Preview:")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("image_url")},
                        {QStringLiteral("image_url"), QJsonObject{{QStringLiteral("url"), QStringLiteral("data:image/jpeg;base64,AAAA")}}}}
        }}
    });
    QVERIFY(pane.stripVisionImagesFromHistory(false));
    QVERIFY(pane.mMessages.last().toObject().value(QStringLiteral("content")).isString());
}

void tst_AiDrawingUi::testEcoPlanStagingWorkspaceAndAutocadScript()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString folder = tmp.filePath(QStringLiteral("eco_workspace"));
    QVERIFY(QDir().mkpath(folder));
    const QString sampleDwg = QDir(folder).filePath(QStringLiteral("eco_plan_sample.dwg"));
    QVERIFY2(AiTestFixtures::createSampleDwgWithAttrsAndText(sampleDwg, &err), qPrintable(err));
    const QByteArray sampleSha = AiTestFixtures::snapshotFile(sampleDwg).sha256;

    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
    pane.attachLocalFolders({folder});

    AiToolExecutionContext planCtx = AiToolExecutionContext::makeInteractiveChat(
        static_cast<int>(AiExecutionMode::PlanStaging), {folder}, false);
    planCtx.forceNoDbUpload = true;
    planCtx.forceSandboxTempOnly = true;

    // ── 1. write_workspace_file in PlanStaging: temp draft + save_local_file; target untouched ──
    AiToolCall writeTc;
    writeTc.id = QStringLiteral("tc_eco_write");
    writeTc.name = QStringLiteral("write_workspace_file");
    const QString writeContent = QStringLiteral("0\nLAYERSTATEDICTIONARY\n0\nLAYERSTATE\n; ECO_PLAN_STAGED\n");
    writeTc.arguments = QJsonObject{
        {QStringLiteral("file_path"), QStringLiteral("staged/eco_plan.las")},
        {QStringLiteral("content"), writeContent},
        {QStringLiteral("encoding"), QStringLiteral("utf-8")},
        {QStringLiteral("line_endings"), QStringLiteral("crlf")}
    };
    const QJsonObject writeRes = pane.handleToolInPlanMode(writeTc, planCtx);
    QVERIFY2(writeRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(writeRes).toJson(QJsonDocument::Compact))));
    const QString targetLas = QDir(folder).filePath(QStringLiteral("staged/eco_plan.las"));
    QVERIFY2(!QFileInfo::exists(targetLas), "PlanStaging must NOT write the target file before approval");
    QCOMPARE(pane.mStagedActions.size(), 1);
    const AiStagedAction writeAct = pane.mStagedActions.first();
    QCOMPARE(writeAct.toolName, QStringLiteral("save_local_file"));
    QCOMPARE(QDir::cleanPath(writeAct.arguments.value(QStringLiteral("target_path")).toString()),
             QDir::cleanPath(targetLas));
    const QString draftPath = writeAct.arguments.value(QStringLiteral("file_path")).toString();
    QVERIFY(!draftPath.isEmpty() && QFileInfo::exists(draftPath));
    QVERIFY(QDir::cleanPath(draftPath) != QDir::cleanPath(targetLas));
    QCOMPARE(writeAct.previewFilePath, draftPath);
    {
        QFile df(draftPath);
        QVERIFY(df.open(QIODevice::ReadOnly));
        const QByteArray draftBytes = df.readAll();
        QVERIFY(draftBytes.contains("ECO_PLAN_STAGED"));
        QVERIFY(draftBytes.contains("\r\n"));
    }
    {
        const QList<AiDiffRow> rows = AiPlanReviewDialog::buildDiffRows(writeAct);
        bool foundPreview = false;
        for (const AiDiffRow &row : rows) {
            if (row.newValue.contains(QStringLiteral("ECO_PLAN_STAGED"))) foundPreview = true;
        }
        QVERIFY2(foundPreview, "AiPlanReviewDialog diff rows must preview the staged file content");
    }
    // Traversal outside the attached folder is refused also in PlanStaging.
    {
        AiToolCall badTc = writeTc;
        badTc.arguments.insert(QStringLiteral("file_path"), QStringLiteral("../outside/evil.txt"));
        const QJsonObject badRes = pane.handleToolInPlanMode(badTc, planCtx);
        QVERIFY(!badRes.value(QStringLiteral("ok")).toBool());
        QCOMPARE(pane.mStagedActions.size(), 1);
        QVERIFY(!QFileInfo::exists(tmp.filePath(QStringLiteral("outside/evil.txt"))));
    }
    // Simulate approval → target is written from the approved draft.
    {
        QString saveErr;
        QVERIFY2(AiChatSessionPane::executeLocalFileSaveAction(
                     writeAct.arguments.value(QStringLiteral("file_path")).toString(),
                     writeAct.arguments.value(QStringLiteral("target_path")).toString(),
                     QStringList{folder}, &saveErr),
                 qPrintable(saveErr));
        QVERIFY(QFileInfo::exists(targetLas));
    }

    // ── 2. run_autocad_script in PlanStaging: executes in isolated sandbox, stages FINAL PDF/LAS artifacts ──
    const QString mockDir = tmp.filePath(QStringLiteral("eco_mock"));
    QVERIFY(QDir().mkpath(mockDir));
    const QString mockLog = QDir(mockDir).filePath(QStringLiteral("mock_invoked.log"));
#ifdef Q_OS_WIN
    const QString mockPs1 = QDir(mockDir).filePath(QStringLiteral("mock_accore.ps1"));
    const QString mockCmd = QDir(mockDir).filePath(QStringLiteral("mock_accore.cmd"));
    auto psQuote = [](QString p) {
        p.replace(QLatin1Char('\''), QStringLiteral("''"));
        return p;
    };
    QString ps = QString::fromUtf8(R"PS($ErrorActionPreference='Stop'
$inDwg=''; $scrPath=''
for ($i=0; $i -lt $args.Count; $i++) {
  if ($args[$i] -eq '/i' -and $i+1 -lt $args.Count) { $inDwg=$args[++$i] }
  elseif ($args[$i] -eq '/s' -and $i+1 -lt $args.Count) { $scrPath=$args[++$i] }
}
Set-Content -LiteralPath '__LOG__' -Value ('INVOKED ' + $scrPath) -Encoding UTF8
$scriptText = Get-Content -LiteralPath $scrPath -Raw -Encoding UTF8
$mOut = [regex]::Match($scriptText, '(?m)^;\s*MOCK_OUTPUT=(.+)$')
$mWork = [regex]::Match($scriptText, '(?m)^;\s*MOCK_WORK=(.+)$')
if ($mOut.Success) {
  $out = $mOut.Groups[1].Value.Trim()
  $d = Split-Path -Parent $out
  if ($d) { New-Item -ItemType Directory -Force -Path $d | Out-Null }
  [System.IO.File]::WriteAllText($out, "%PDF-1.4`n%MOCK_PLOT_OUTPUT`n%%EOF`n", [System.Text.Encoding]::ASCII)
}
if ($mWork.Success) {
  $w = $mWork.Groups[1].Value.Trim()
  New-Item -ItemType Directory -Force -Path $w | Out-Null
  [System.IO.File]::WriteAllText((Join-Path $w 'plan.las'), 'PLAN_COLLECTED', [System.Text.Encoding]::UTF8)
}
Write-Output 'MOCK_PLAN_CONSOLE_OK'
exit 0
)PS");
    ps.replace(QStringLiteral("__LOG__"), psQuote(mockLog));
    {
        QFile f(mockPs1);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(ps.toUtf8());
    }
    {
        QFile f(mockCmd);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
        f.write(QStringLiteral("@echo off\r\npowershell.exe -NoProfile -ExecutionPolicy Bypass -File \"%1\" %*\r\nexit /b %ERRORLEVEL%\r\n")
                    .arg(QDir::toNativeSeparators(mockPs1)).toUtf8());
    }
    const QString mockAcadExe = QDir::toNativeSeparators(mockCmd);
#else
    const QString mockSh = QDir(mockDir).filePath(QStringLiteral("mock_accore.sh"));
    {
        QFile f(mockSh);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
        const QString sh = QStringLiteral(
            "#!/bin/sh\n"
            "scr=''\n"
            "while [ $# -gt 0 ]; do\n"
            "  case \"$1\" in\n"
            "    /i) shift 2 ;;\n"
            "    /s) scr=\"$2\"; shift 2 ;;\n"
            "    *) shift ;;\n"
            "  esac\n"
            "done\n"
            "printf 'INVOKED %s\\n' \"$scr\" > '%1'\n"
            "python3 - \"$scr\" <<'PY'\n"
            "import os, re, sys\n"
            "txt = open(sys.argv[1], encoding='utf-8').read()\n"
            "m_out = re.search(r'(?m)^;\\s*MOCK_OUTPUT=(.+)$', txt)\n"
            "if m_out:\n"
            "    out = m_out.group(1).strip()\n"
            "    os.makedirs(os.path.dirname(out), exist_ok=True)\n"
            "    open(out, 'wb').write(b'%PDF-1.4\\n%MOCK_PLOT_OUTPUT\\n%%EOF\\n')\n"
            "m_work = re.search(r'(?m)^;\\s*MOCK_WORK=(.+)$', txt)\n"
            "if m_work:\n"
            "    w = m_work.group(1).strip()\n"
            "    os.makedirs(w, exist_ok=True)\n"
            "    open(os.path.join(w, 'plan.las'), 'w', encoding='utf-8').write('PLAN_COLLECTED')\n"
            "PY\n"
            "echo 'MOCK_PLAN_CONSOLE_OK'\n"
            "exit 0\n").arg(mockLog);
        f.write(sh.toUtf8());
        f.close();
        QFile::setPermissions(mockSh,
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                              QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                              QFileDevice::ReadOther | QFileDevice::ExeOther);
    }
    const QString mockAcadExe = mockSh;
#endif
    const QString scriptContent = QStringLiteral(
        "; MOCK_OUTPUT={{OUTPUT_FILE}}\n"
        "; MOCK_WORK={{WORK_DIR}}\n"
        "(load \"{{LISP_FILE}}\")\n"
        "-PLOT _Y\n");
    const QString lispContent = QStringLiteral("(defun c:ECO_PLAN () (princ \"ECO_PLAN_LISP_BODY\"))");
    AiToolCall runTc;
    runTc.id = QStringLiteral("tc_eco_run");
    runTc.name = QStringLiteral("run_autocad_script");
    runTc.arguments = QJsonObject{
        {QStringLiteral("file_path"), QDir::toNativeSeparators(sampleDwg)},
        {QStringLiteral("script_content"), scriptContent},
        {QStringLiteral("lisp_content"), lispContent},
        {QStringLiteral("output_path"), QStringLiteral("staged/script_result.pdf")},
        {QStringLiteral("collect_files"), QJsonArray{QStringLiteral("*.las")}},
        {QStringLiteral("timeout_sec"), 30}
    };
    qputenv("AUTOCAD_CORE_CONSOLE", mockAcadExe.toLocal8Bit());
    const auto restoreConsoleEnv = qScopeGuard([]() { qunsetenv("AUTOCAD_CORE_CONSOLE"); });
    int unexpectedConfirmDialogs = 0;
    QTimer watchModal;
    connect(&watchModal, &QTimer::timeout, this, [&unexpectedConfirmDialogs]() {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            ++unexpectedConfirmDialogs;
            box->reject();
        }
    });
    watchModal.start(10);
    const QJsonObject runRes = pane.handleToolInPlanMode(runTc, planCtx);
    watchModal.stop();
    QCOMPARE(unexpectedConfirmDialogs, 0);
    QVERIFY2(runRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(runRes).toJson(QJsonDocument::Compact))));
    const QJsonObject runPayload = runRes.value(QStringLiteral("result")).toObject();
    QVERIFY(runPayload.value(QStringLiteral("staged_for_review")).toBool());
    QVERIFY2(QFileInfo::exists(mockLog), "PlanStaging should execute accoreconsole in the isolated temp sandbox");
    QVERIFY(runPayload.value(QStringLiteral("console_output")).toString().contains(QStringLiteral("MOCK_PLAN_CONSOLE_OK")));
    QVERIFY2(!QFileInfo::exists(QDir(folder).filePath(QStringLiteral("staged/script_result.pdf"))),
             "PlanStaging must NOT write into the attached folder before approval");
    QVERIFY2(!QFileInfo::exists(QDir(folder).filePath(QStringLiteral("staged/plan.las"))),
             "PlanStaging must NOT copy collected files into the attached folder before approval");
    QCOMPARE(AiTestFixtures::snapshotFile(sampleDwg).sha256, sampleSha);

    // Final produced PDF and collected LAS must be staged as save_local_file (NOT raw run_autocad_script text).
    QCOMPARE(pane.mStagedActions.size(), 3);
    AiStagedAction pdfAct, lasAct;
    for (const AiStagedAction &a : pane.mStagedActions) {
        QVERIFY2(a.toolName != QLatin1String("run_autocad_script"),
                 "PlanStaging must review produced artifacts, not raw console scripts");
        const QString tgt = a.arguments.value(QStringLiteral("target_path")).toString();
        if (tgt.endsWith(QStringLiteral("script_result.pdf"), Qt::CaseInsensitive)) pdfAct = a;
        if (tgt.endsWith(QStringLiteral("plan.las"), Qt::CaseInsensitive)) lasAct = a;
    }
    QCOMPARE(pdfAct.toolName, QStringLiteral("save_local_file"));
    QVERIFY2(pdfAct.previewFilePath.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive),
             qPrintable(QStringLiteral("Expected PDF preview path, got: %1").arg(pdfAct.previewFilePath)));
    QVERIFY(QFileInfo::exists(pdfAct.previewFilePath));
    QCOMPARE(lasAct.toolName, QStringLiteral("save_local_file"));
    QVERIFY(QFileInfo::exists(lasAct.previewFilePath));

    // Simulate plan approval: copy staged draft artifacts into the attached folder.
    for (const AiStagedAction &act : {pdfAct, lasAct}) {
        QString saveErr;
        QVERIFY2(AiChatSessionPane::executeLocalFileSaveAction(
                     act.arguments.value(QStringLiteral("file_path")).toString(),
                     act.arguments.value(QStringLiteral("target_path")).toString(),
                     QStringList{folder}, &saveErr),
                 qPrintable(saveErr));
    }
    QVERIFY(QFileInfo::exists(QDir(folder).filePath(QStringLiteral("staged/script_result.pdf"))));
    QVERIFY(QFileInfo::exists(QDir(folder).filePath(QStringLiteral("staged/plan.las"))));
    QCOMPARE(AiTestFixtures::snapshotFile(sampleDwg).sha256, sampleSha);
}

void tst_AiDrawingUi::testNatPlanStagingNativeCadTools()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString folder = tmp.filePath(QStringLiteral("nat_workspace"));
    QVERIFY(QDir().mkpath(folder));
    const QString sampleDwg = QDir(folder).filePath(QStringLiteral("nat_plan_sample.dwg"));
    QVERIFY2(AiTestFixtures::createSampleDwgWithAttrsAndText(sampleDwg, &err), qPrintable(err));
    const QByteArray sampleSha = AiTestFixtures::snapshotFile(sampleDwg).sha256;

    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
    pane.attachLocalFolders({folder});
    AiToolExecutionContext planCtx = AiToolExecutionContext::makeInteractiveChat(
        static_cast<int>(AiExecutionMode::PlanStaging), {folder}, false);
    planCtx.forceNoDbUpload = true;
    planCtx.forceSandboxTempOnly = true;

    int seq = 0;
    auto stageCase = [&](const QString &toolName, const QJsonObject &arguments, const QString &targetRel) {
        const int before = pane.mStagedActions.size();
        AiToolCall tc;
        tc.id = QStringLiteral("tc_nat_%1").arg(++seq);
        tc.name = toolName;
        tc.arguments = arguments;
        const QJsonObject res = pane.handleToolInPlanMode(tc, planCtx);
        QVERIFY2(res.value(QStringLiteral("ok")).toBool(false),
                 qPrintable(QString::fromUtf8(QJsonDocument(res).toJson(QJsonDocument::Compact))));
        QCOMPARE(pane.mStagedActions.size(), before + 1);
        const AiStagedAction act = pane.mStagedActions.last();
        QCOMPARE(act.toolName, QStringLiteral("save_local_file"));
        const QString target = QDir(folder).filePath(targetRel);
        QCOMPARE(QDir::cleanPath(act.arguments.value(QStringLiteral("target_path")).toString()),
                 QDir::cleanPath(target));
        QVERIFY2(!QFileInfo::exists(target), "NAT PlanStaging must not write target before approval");
        const QString draft = act.arguments.value(QStringLiteral("file_path")).toString();
        QVERIFY2(!draft.isEmpty() && QFileInfo::exists(draft), "NAT PlanStaging draft must exist");
        QVERIFY(QDir::cleanPath(draft) != QDir::cleanPath(target));
        QVERIFY2(!act.summary.trimmed().isEmpty(), "NAT PlanStaging staged action summary must not be empty");
    };

    // NAT02: plot style export -> temp draft CTB + save_local_file
    stageCase(QStringLiteral("manage_dwg_plot_style"),
              QJsonObject{{QStringLiteral("action"), QStringLiteral("export")},
                          {QStringLiteral("preset"), QStringLiteral("monochrome_gost")},
                          {QStringLiteral("output_path"), QStringLiteral("nat_ui/plot.ctb")}},
              QStringLiteral("nat_ui/plot.ctb"));

    // NAT03: ETRANSMIT ZIP staged for approval, never written early
    stageCase(QStringLiteral("package_dwg_etransmit"),
              QJsonObject{{QStringLiteral("file_path"), sampleDwg},
                          {QStringLiteral("output_zip_path"), QStringLiteral("nat_ui/package.zip")},
                          {QStringLiteral("report_format"), QStringLiteral("both")}},
              QStringLiteral("nat_ui/package.zip"));

    // NAT04: DWG table edit (new linetype) -> staged output DWG
    stageCase(QStringLiteral("manage_dwg_tables"),
              QJsonObject{{QStringLiteral("action"), QStringLiteral("upsert_style")},
                          {QStringLiteral("file_path"), sampleDwg},
                          {QStringLiteral("output_path"), QStringLiteral("nat_ui/tables.dwg")},
                          {QStringLiteral("table"), QStringLiteral("linetype")},
                          {QStringLiteral("name"), QStringLiteral("NAT_UI_DASH")},
                          {QStringLiteral("pattern"), QJsonArray{10, -2}}},
              QStringLiteral("nat_ui/tables.dwg"));

    // NAT05: WBLOCK by layer -> staged output DWG
    stageCase(QStringLiteral("wblock_export_dwg"),
              QJsonObject{{QStringLiteral("file_path"), sampleDwg},
                          {QStringLiteral("output_path"), QStringLiteral("nat_ui/wblock.dwg")},
                          {QStringLiteral("layer"), QStringLiteral("АР_Стены")},
                          {QStringLiteral("base_point"), QJsonArray{0, 0}}},
              QStringLiteral("nat_ui/wblock.dwg"));

    QVERIFY(!QFileInfo::exists(QDir(folder).filePath(QStringLiteral("nat_ui"))));
    QCOMPARE(AiTestFixtures::snapshotFile(sampleDwg).sha256, sampleSha);
    QVERIFY2(!AiChatSessionPane::describeAction(QStringLiteral("package_dwg_etransmit"),
                                                QJsonObject{{QStringLiteral("file_path"), sampleDwg},
                                                            {QStringLiteral("output_zip_path"), QStringLiteral("nat_ui/package.zip")}})
                  .trimmed().isEmpty(), "NAT describeAction must produce meaningful text");

    // Regression: DWG tool-log row must always show explicit "👁 Превью" text (even with images present).
    {
        AiToolLogEntry log;
        log.friendlyName = QStringLiteral("Правка DWG");
        log.ok = true;
        AiChatFileCard fc;
        fc.filePath = sampleDwg;
        fc.label = QStringLiteral("sample.dwg");
        log.files.append(fc);
        AiChatImageItem img;
        img.filePath = QStringLiteral("preview.png");
        img.caption = QStringLiteral("Лист 1");
        log.images.append(img);
        QVector<AiToolLogEntry> logs{log};
        AiTranscriptEntry entry;
        entry.kind = AiTranscriptEntry::Kind::ToolLog;
        entry.toolLogIndex = 0;
        const QString html = AiTranscriptRenderer::renderEntryHtml(entry, logs, false);
        QVERIFY2(html.contains(QStringLiteral(">Превью<")), qPrintable(html));
    }

    // Regression: default maxAgentSteps raised from 30 to 80 and supports 0 ("Без лимита")..250.
    {
        AiSettingsData defSettings;
        QCOMPARE(defSettings.maxAgentSteps, 80);
    }
}

namespace {

bool writeSyntheticVectorTablePdf(const QString &path, bool revisedVariant)
{
    QPdfWriter writer(path);
    writer.setPageSize(QPageSize(QPageSize::A4));
    writer.setResolution(150);
    QPainter p(&writer);
    if (!p.isActive()) return false;

    const int W = writer.width();
    const int H = writer.height();

    auto drawHeaderAndFrame = [&](const QString &sheetCode, const QString &sheetTitle) {
        p.fillRect(0, 0, W, H, Qt::white);
        p.setPen(QPen(Qt::black, 4));
        p.drawRect(60, 60, W - 120, H - 120);
        p.setFont(QFont(QStringLiteral("DejaVu Sans"), 12, QFont::Bold));
        p.drawText(QRect(90, 80, W - 180, 60), Qt::AlignLeft | Qt::AlignVCenter, sheetTitle);
        // Bottom-right title block box
        const QRect tb(W - 560, H - 240, 480, 160);
        p.setPen(QPen(Qt::black, 3));
        p.drawRect(tb);
        p.drawLine(tb.left(), tb.top() + 55, tb.right(), tb.top() + 55);
        p.drawLine(tb.left(), tb.top() + 110, tb.right(), tb.top() + 110);
        p.setFont(QFont(QStringLiteral("DejaVu Sans"), 9));
        p.drawText(tb.adjusted(10, 6, -10, -108), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("Code: %1").arg(sheetCode));
        p.drawText(tb.adjusted(10, 60, -10, -54), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("Scale: 1:100   Sheet: 1"));
        p.drawText(tb.adjusted(10, 114, -10, -6), Qt::AlignLeft | Qt::AlignVCenter,
                   revisedVariant ? QStringLiteral("Rev: 2") : QStringLiteral("Rev: 1"));
    };

    // Page 1: Vector geometry + ruled 2D specification table
    drawHeaderAndFrame(QStringLiteral("PRJ-01-AR-01"),
                       revisedVariant ? QStringLiteral("Plan Revision 2 (Updated)") : QStringLiteral("Plan Revision 1 (Baseline)"));

    // Vector architectural outline
    p.setPen(QPen(Qt::black, 5));
    p.drawRect(120, 200, 680, 360);
    p.drawLine(120, 380, 800, 380);
    p.drawLine(460, 200, 460, 560);
    if (revisedVariant) {
        // Added partition wall + callout diagonal in rev 2
        p.setPen(QPen(QColor(QStringLiteral("#1d4ed8")), 6));
        p.drawLine(280, 200, 280, 560);
        p.drawRect(540, 240, 210, 110);
    }

    // Ruled 2D specification table
    const int tx = 120;
    const int ty = 640;
    const int colW[3] = {120, 420, 180};
    const int rowH = 54;
    const QList<QStringList> rows = {
        {QStringLiteral("Pos"), QStringLiteral("Equipment"), QStringLiteral("Qty")},
        {QStringLiteral("1"), QStringLiteral("Valve DN50"), revisedVariant ? QStringLiteral("6") : QStringLiteral("4")},
        {QStringLiteral("2"), QStringLiteral("Pipe DN50"), QStringLiteral("25")},
        {QStringLiteral("3"), QStringLiteral("Pump P1"), QStringLiteral("1")}
    };
    p.setPen(QPen(Qt::black, 2));
    p.setFont(QFont(QStringLiteral("DejaVu Sans"), 10));
    for (int r = 0; r < rows.size(); ++r) {
        int cx = tx;
        for (int c = 0; c < 3; ++c) {
            const QRect cell(cx, ty + r * rowH, colW[c], rowH);
            p.drawRect(cell);
            p.drawText(cell.adjusted(10, 0, -10, 0), Qt::AlignLeft | Qt::AlignVCenter, rows.at(r).at(c));
            cx += colW[c];
        }
    }

    // Page 2: Secondary detail sheet (changed in rev 2 as well so multi-page switching is exercised)
    writer.newPage();
    drawHeaderAndFrame(QStringLiteral("PRJ-01-AR-02"), QStringLiteral("Section A-A"));
    p.setPen(QPen(Qt::black, 5));
    p.drawRect(150, 240, 620, 320);
    if (revisedVariant) {
        p.setPen(QPen(Qt::black, 6));
        p.drawLine(150, 240, 770, 560);
        p.drawLine(770, 240, 150, 560);
    }

    p.end();
    return QFileInfo::exists(path) && QFileInfo(path).size() > 200;
}

bool writeAsciiBoxStl(const QString &path, const QString &solidName, double x1, double y1, double z1)
{
    auto tri = [](double ax, double ay, double az, double bx, double by, double bz, double cx, double cy, double cz) {
        return QStringLiteral("  facet normal 0 0 0\n    outer loop\n"
                              "      vertex %1 %2 %3\n      vertex %4 %5 %6\n      vertex %7 %8 %9\n"
                              "    endloop\n  endfacet\n")
            .arg(ax).arg(ay).arg(az).arg(bx).arg(by).arg(bz).arg(cx).arg(cy).arg(cz);
    };
    QString s = QStringLiteral("solid %1\n").arg(solidName);
    // 6 faces * 2 triangles of box [0..x1] x [0..y1] x [0..z1]
    s += tri(0, 0, 0, x1, y1, 0, x1, 0, 0) + tri(0, 0, 0, 0, y1, 0, x1, y1, 0);
    s += tri(0, 0, z1, x1, 0, z1, x1, y1, z1) + tri(0, 0, z1, x1, y1, z1, 0, y1, z1);
    s += tri(0, 0, 0, x1, 0, 0, x1, 0, z1) + tri(0, 0, 0, x1, 0, z1, 0, 0, z1);
    s += tri(0, y1, 0, x1, y1, z1, x1, y1, 0) + tri(0, y1, 0, 0, y1, z1, x1, y1, z1);
    s += tri(0, 0, 0, 0, 0, z1, 0, y1, z1) + tri(0, 0, 0, 0, y1, z1, 0, y1, 0);
    s += tri(x1, 0, 0, x1, y1, z1, x1, 0, z1) + tri(x1, 0, 0, x1, y1, 0, x1, y1, z1);
    s += QStringLiteral("endsolid %1\n").arg(solidName);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(s.toUtf8());
    return true;
}

} // namespace

void tst_AiDrawingUi::testW503OfficeStudioPdfRedlineVectorDxfAndTableExcelUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    const QString pdfV1 = tmp.filePath(QStringLiteral("vector_plan_v1.pdf"));
    const QString pdfV2 = tmp.filePath(QStringLiteral("vector_plan_v2.pdf"));
    QVERIFY(writeSyntheticVectorTablePdf(pdfV1, false));
    QVERIFY(writeSyntheticVectorTablePdf(pdfV2, true));

    AiOfficeStudioWidget studio;
    studio.setActiveTab(2);

    // 1. Load vector PDF -> rendered preview image + recognized 2D structured table
    QVERIFY2(studio.loadPdfFile(pdfV1, QString(), false, &err), qPrintable(err));
    QCOMPARE(studio.pdfPageCount(), 2);
    QCOMPARE(studio.currentPdfPageIndex(), 0);
    QVERIFY2(!studio.currentPdfPagePreviewImage().isNull(), "PDF page preview image must be rendered");
    QVERIFY(studio.currentPdfPagePreviewImage().width() >= 100);
    QVERIFY2(studio.currentPdfStructuredTableCount() >= 1,
             qPrintable(QStringLiteral("Expected >=1 structured table on page 1, got %1").arg(studio.currentPdfStructuredTableCount())));

    // 2. Export recognized PDF tables -> .xlsx via AiExcelProEngine::buildExcelPro
    const QString outXlsx = tmp.filePath(QStringLiteral("pdf_tables.xlsx"));
    QVERIFY2(studio.exportPdfTablesToExcel(outXlsx, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(outXlsx));
    QVERIFY(QFileInfo(outXlsx).size() > 500);
    QList<AiExcelSheetSnapshot> sheets;
    QVERIFY2(AiExcelProEngine::readWorkbookForCompare(outXlsx, sheets, &err), qPrintable(err));
    QVERIFY(!sheets.isEmpty());
    // Invalid input guard: empty output path must fail cleanly
    QString emptyErr;
    QVERIFY(!studio.exportPdfTablesToExcel(QString(), &emptyErr));
    QVERIFY(!emptyErr.isEmpty());

    // 3. Vector PDF -> DXF via AiPdfVectorExtractor
    const QString outDxf = tmp.filePath(QStringLiteral("vector_plan_p1.dxf"));
    AiPdfVectorPage vecPage;
    QVERIFY2(studio.convertPdfPageToDxf(pdfV1, 1, 100.0, outDxf, &vecPage, &err), qPrintable(err));
    QVERIFY(vecPage.ok);
    QVERIFY2(!vecPage.entities.isEmpty(), "Expected extracted vector entities from synthetic PDF");
    QVERIFY(QFileInfo::exists(outDxf));
    QFile dxfFile(outDxf);
    QVERIFY(dxfFile.open(QIODevice::ReadOnly));
    const QString dxfText = QString::fromUtf8(dxfFile.readAll());
    QVERIFY(dxfText.contains(QStringLiteral("ENTITIES")));
    QVERIFY(dxfText.contains(QStringLiteral("LINE")) || dxfText.contains(QStringLiteral("LWPOLYLINE")));
    // Invalid input guard: page 0 / negative scale must fail cleanly
    QString badDxfErr;
    QVERIFY(!studio.convertPdfPageToDxf(pdfV1, 0, -10.0, outDxf, nullptr, &badDxfErr));
    QVERIFY(!badDxfErr.isEmpty());

    // 4. Redline-Diff of two PDF revisions via AiPdfVisualDiffEngine
    const QString outDiffPdf = tmp.filePath(QStringLiteral("vector_plan_redline.pdf"));
    AiPdfDiffResult diffRes;
    QVERIFY2(studio.comparePdfRevisions(pdfV1, pdfV2, outDiffPdf, &diffRes, &err), qPrintable(err));
    QVERIFY(diffRes.ok);
    QVERIFY(!diffRes.identical);
    QVERIFY(QFileInfo::exists(outDiffPdf));
    QVERIFY2(studio.pdfDiffChangedSheetCount() >= 1, "Expected at least 1 changed sheet in Redline-Diff");
    QVERIFY2(!studio.currentPdfRedlineImage().isNull(), "Expected non-null Redline preview image in studio");
    QVERIFY(!studio.pdfDiffSummaryText().isEmpty());
    QVERIFY(studio.pdfDiffSummaryText().contains(QStringLiteral("Redline")) ||
            studio.pdfDiffSummaryText().contains(QStringLiteral("changed")));
}

void tst_AiDrawingUi::testW504PlanReviewPdfRedlineAnd3dModelBeforeAfterUi()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString err;

    // ── Part A: PDF Revision Before -> After (Redline overlay + Side-by-Side + changedRegions) ──
    const QString oldPdf = tmp.filePath(QStringLiteral("album_old.pdf"));
    const QString newPdf = tmp.filePath(QStringLiteral("album_new.pdf"));
    QVERIFY(writeSyntheticVectorTablePdf(oldPdf, false));
    QVERIFY(writeSyntheticVectorTablePdf(newPdf, true));

    AiStagedAction pdfAct;
    pdfAct.id = QStringLiteral("w5_pdf_diff");
    pdfAct.toolName = QStringLiteral("assemble_volume_release");
    pdfAct.summary = QStringLiteral("Обновление тома PDF (рев. 2)");
    pdfAct.previewFilePath = newPdf;
    pdfAct.arguments = QJsonObject{
        {QStringLiteral("_overlay_target_path"), oldPdf},
        {QStringLiteral("output_path"), oldPdf}
    };

    QList<AiStagedAction> pdfActions{pdfAct};
    AiPlanReviewDialog pdfDlg(&pdfActions, false);
    QVERIFY2(pdfDlg.displayedVisualPageCount() >= 2,
             qPrintable(QStringLiteral("Expected 2 changed PDF sheets, got %1").arg(pdfDlg.displayedVisualPageCount())));
    QVERIFY(pdfDlg.displayedBeforeVisualPageCount() >= 2);
    QVERIFY(pdfDlg.displayedOverlayVisualPageCount() >= 2);
    QVERIFY(pdfDlg.hasDisplayedBeforeVisual());
    QVERIFY(!pdfDlg.currentDisplayedBeforeImage().isNull());
    QVERIFY(!pdfDlg.currentDisplayedAfterImage().isNull());
    QVERIFY(!pdfDlg.currentDisplayedOverlayImage().isNull());
    QCOMPARE(pdfDlg.currentCompareMode(), 1); // Mode::OverlayDiff for PDF Redline
    QVERIFY2(pdfDlg.displayedVisualDiagnostics().contains(QStringLiteral("changedRegions")),
             qPrintable(pdfDlg.displayedVisualDiagnostics()));
    QVERIFY(pdfDlg.diffRowCount() >= 3);
    QVERIFY2(pdfDlg.diffTableSummaryText().contains(QStringLiteral("changedRegions")),
             qPrintable(pdfDlg.diffTableSummaryText()));
    // Switch to second changed page and verify diagnostics & images stay valid
    QVERIFY(pdfDlg.selectDisplayedSheetIndex(1));
    QCOMPARE(pdfDlg.currentDisplayedSheetIndex(), 1);
    QVERIFY(!pdfDlg.currentDisplayedAfterImage().isNull());
    QVERIFY(!pdfDlg.currentDisplayedOverlayImage().isNull());

    // ── Part B1: Native STEP AP214 3D Model Before -> After (Isometric Side-by-Side + Component Delta) ──
    AiParametric3dModel asmV1, asmV2;
    QVERIFY2(AiParametric3dEngine::buildFromJson(
        QJsonObject{{QStringLiteral("parts"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("BasePlate")},
                        {QStringLiteral("type"), QStringLiteral("box")},
                        {QStringLiteral("size"), QJsonArray{100.0, 80.0, 15.0}}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("OldBoss")},
                        {QStringLiteral("type"), QStringLiteral("cylinder")},
                        {QStringLiteral("radius"), 20.0}, {QStringLiteral("height"), 25.0},
                        {QStringLiteral("pos"), QJsonArray{0.0, 0.0, 15.0}}}}}},
        asmV1, &err), qPrintable(err));
    QVERIFY2(AiParametric3dEngine::buildFromJson(
        QJsonObject{{QStringLiteral("parts"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("BasePlate")},
                        {QStringLiteral("type"), QStringLiteral("box")},
                        {QStringLiteral("size"), QJsonArray{140.0, 80.0, 15.0}}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("NewFlange")},
                        {QStringLiteral("type"), QStringLiteral("cylinder")},
                        {QStringLiteral("radius"), 30.0}, {QStringLiteral("height"), 45.0},
                        {QStringLiteral("pos"), QJsonArray{0.0, 0.0, 15.0}}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("ReinforcingRib")},
                        {QStringLiteral("type"), QStringLiteral("box")},
                        {QStringLiteral("size"), QJsonArray{20.0, 60.0, 35.0}},
                        {QStringLiteral("pos"), QJsonArray{50.0, 0.0, 15.0}}}}}},
        asmV2, &err), qPrintable(err));

    const QString stepV1 = tmp.filePath(QStringLiteral("assembly_v1.step"));
    const QString stepV2 = tmp.filePath(QStringLiteral("assembly_v2.step"));
    QVERIFY2(AiStepExchange::exportStepAp214(asmV1, stepV1, &err), qPrintable(err));
    QVERIFY2(AiStepExchange::exportStepAp214(asmV2, stepV2, &err), qPrintable(err));

    AiStagedAction stepAct;
    stepAct.id = QStringLiteral("w5_step_diff");
    stepAct.toolName = QStringLiteral("build_cad_3d");
    stepAct.summary = QStringLiteral("Обновление 3D-сборки STEP");
    stepAct.previewFilePath = stepV2;
    stepAct.arguments = QJsonObject{{QStringLiteral("_overlay_target_path"), stepV1}};

    QList<AiStagedAction> stepActions{stepAct};
    AiPlanReviewDialog stepDlg(&stepActions, false);
    QVERIFY(stepDlg.displayedVisualPageCount() >= 1);
    QVERIFY(stepDlg.displayedBeforeVisualPageCount() >= 1);
    QVERIFY(stepDlg.hasDisplayedBeforeVisual());
    QCOMPARE(stepDlg.currentCompareMode(), 2); // Mode::SideBySide for 3D Before -> After
    QVERIFY(!stepDlg.currentDisplayedBeforeImage().isNull());
    QVERIFY(!stepDlg.currentDisplayedAfterImage().isNull());
    QVERIFY(stepDlg.currentDisplayedBeforeImage() != stepDlg.currentDisplayedAfterImage());
    const QString stepDiag = stepDlg.displayedVisualDiagnostics();
    QVERIFY2(stepDiag.contains(QStringLiteral("2 → 3")) && stepDiag.contains(QStringLiteral("ΔX")),
             qPrintable(stepDiag));
    const QString stepTable = stepDlg.diffTableSummaryText();
    QVERIFY2(stepTable.contains(QStringLiteral("NewFlange")) &&
             stepTable.contains(QStringLiteral("ReinforcingRib")) &&
             stepTable.contains(QStringLiteral("OldBoss")),
             qPrintable(stepTable));

    // ── Part B2: STL Mesh Before -> After (Software Isometric Side-by-Side + Bounds Delta) ──
    const QString stlV1 = tmp.filePath(QStringLiteral("housing_v1.stl"));
    const QString stlV2 = tmp.filePath(QStringLiteral("housing_v2.stl"));
    QVERIFY(writeAsciiBoxStl(stlV1, QStringLiteral("Housing_V1"), 100.0, 80.0, 50.0));
    QVERIFY(writeAsciiBoxStl(stlV2, QStringLiteral("Housing_V2"), 160.0, 90.0, 75.0));

    AiStagedAction stlAct;
    stlAct.id = QStringLiteral("w5_stl_diff");
    stlAct.toolName = QStringLiteral("build_cad_3d");
    stlAct.summary = QStringLiteral("Обновление STL-корпуса");
    stlAct.previewFilePath = stlV2;
    stlAct.arguments = QJsonObject{{QStringLiteral("_overlay_target_path"), stlV1}};

    QList<AiStagedAction> stlActions{stlAct};
    AiPlanReviewDialog stlDlg(&stlActions, true);
    QVERIFY(stlDlg.displayedVisualPageCount() >= 1);
    QVERIFY(stlDlg.displayedBeforeVisualPageCount() >= 1);
    QVERIFY(stlDlg.hasDisplayedBeforeVisual());
    QCOMPARE(stlDlg.currentCompareMode(), 2); // Mode::SideBySide
    QVERIFY(!stlDlg.currentDisplayedBeforeImage().isNull());
    QVERIFY(!stlDlg.currentDisplayedAfterImage().isNull());
    QVERIFY2(stlDlg.displayedVisualDiagnostics().contains(QStringLiteral("ΔX")),
             qPrintable(stlDlg.displayedVisualDiagnostics()));
    QVERIFY2(stlDlg.diffTableSummaryText().contains(QStringLiteral("ΔX")) &&
             stlDlg.diffTableSummaryText().contains(QStringLiteral("ΔZ")),
             qPrintable(stlDlg.diffTableSummaryText()));
}

void tst_AiDrawingUi::testVerificationCorrectiveTurnPreservesIntermediateTableAnswer()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString docxPath = tmp.filePath(QStringLiteral("corrective_report.docx"));
    const QString tableAnswer = QStringLiteral(
        "Сводка по объекту 2026-ИЖС-01:\n\n"
        "| Раздел | Статус | Примечание |\n"
        "| --- | --- | --- |\n"
        "| АР | Готово | План и фасады |\n"
        "| ЭОМ | Готово | Щиток ЩР-1 |\n");
    const QString finalAnswer = QStringLiteral("Пересборка выполнена, все артефакты актуальны.");

    class StaleOnceTransport final : public IAiModelTransport
    {
    public:
        StaleOnceTransport(QString targetDocx, QString midTable, QString finalTxt)
            : mDocx(std::move(targetDocx)), mMidTable(std::move(midTable)), mFinalTxt(std::move(finalTxt))
        {}
        bool isOffline() const override { return true; }
        void cancel() override {}
        void sendRequest(const AiModelRequest &, StreamTextFn onStreamDelta, FinishedFn onFinished) override
        {
            ++mCallCount;
            AiLlmResponse resp;
            resp.ok = true;
            if (mCallCount == 1) {
                resp.toolCalls = {
                    AiToolCall{QStringLiteral("c_doc_1"), QStringLiteral("build_gost_docx"),
                               QJsonObject{
                                   {QStringLiteral("output_path"), mDocx},
                                   {QStringLiteral("title"), QStringLiteral("ПЗ")},
                                   {QStringLiteral("code"), QStringLiteral("PZ-01")},
                                   {QStringLiteral("blocks"), QJsonArray{
                                       QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                                   {QStringLiteral("text"), QStringLiteral("Версия 1")}}
                                   }}
                               }, false, QString()}
                };
            } else if (mCallCount == 2) {
                // Corrupt on-disk bytes after verification so AiAgentRunner triggers verification_corrective_turn (stale_targets).
                QFile f(mDocx);
                if (f.open(QIODevice::Append)) {
                    f.write("TAMPER");
                    f.close();
                }
                if (onStreamDelta) {
                    onStreamDelta(mMidTable);
                }
                resp.content = mMidTable;
            } else if (mCallCount == 3) {
                resp.toolCalls = {
                    AiToolCall{QStringLiteral("c_doc_2"), QStringLiteral("build_gost_docx"),
                               QJsonObject{
                                   {QStringLiteral("output_path"), mDocx},
                                   {QStringLiteral("title"), QStringLiteral("ПЗ")},
                                   {QStringLiteral("code"), QStringLiteral("PZ-01")},
                                   {QStringLiteral("blocks"), QJsonArray{
                                       QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")},
                                                   {QStringLiteral("text"), QStringLiteral("Версия 2")}}
                                   }}
                               }, false, QString()}
                };
            } else {
                resp.content = mFinalTxt;
            }
            resp.rawAssistantMessage = QJsonObject{
                {QStringLiteral("role"), QStringLiteral("assistant")},
                {QStringLiteral("content"), resp.content}
            };
            if (onFinished) {
                onFinished(QStringLiteral("resp_%1").arg(mCallCount), resp);
            }
        }
        int mCallCount = 0;
    private:
        QString mDocx;
        QString mMidTable;
        QString mFinalTxt;
    };

    AiAgentService svc;
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::Autonomous);
    auto transport = std::make_shared<StaleOnceTransport>(docxPath, tableAnswer, finalAnswer);
    pane.setCoreRunnerTransport(transport);

    pane.submitPromptText(QStringLiteral("Сформируй ПЗ и сводку"), true);

    std::shared_ptr<AiAgentRunner> runner = pane.coreAgentRunner();
    QVERIFY(runner != nullptr);
    QCOMPARE(runner->state(), AiAgentRunState::Completed);
    QVERIFY2(transport->mCallCount >= 4,
             qPrintable(QStringLiteral("Expected corrective turn loop, calls=%1, trace=%2, ledger=%3, err=%4")
                            .arg(transport->mCallCount)
                            .arg(runner->toolTrace().size())
                            .arg(QString::fromUtf8(QJsonDocument(runner->verificationLedger().toJson()).toJson(QJsonDocument::Compact)))
                            .arg(runner->lastError())));

    QTextBrowser *chatBrowser = pane.findChild<QTextBrowser *>();
    QVERIFY(chatBrowser != nullptr);
    const QString plain = chatBrowser->toPlainText();
    QVERIFY2(plain.contains(QStringLiteral("Сводка по объекту 2026-ИЖС-01")), qPrintable(plain));
    QVERIFY2(plain.contains(QStringLiteral("ЩР-1")), qPrintable(plain));
    QVERIFY2(plain.contains(QStringLiteral("Проверка свежести артефактов")), qPrintable(plain));
    QVERIFY2(plain.contains(finalAnswer), qPrintable(plain));
}

void tst_AiDrawingUi::testHostPlanModeAllowsDirectLocalFolderExportWhileStagingDbWrites()
{
    class FakeDmsHost final : public IAiHostBridge
    {
    public:
        bool isHostReady() const override { return true; }
        bool hasHostDomainGuide() const override { return true; }
    };

    class FakeDmsTools final : public IAiToolProvider
    {
    public:
        QString providerId() const override { return QStringLiteral("fake_dms_plan_test"); }
        QJsonArray toolDefinitions() const override
        {
            auto propStr = []() { return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}; };
            auto propInt = []() { return QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}; };
            auto propBool = []() { return QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}; };
            return QJsonArray{
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("export_plot_file")},
                    {QStringLiteral("description"), QStringLiteral("Export drawing")},
                    {QStringLiteral("readOnly"), true},
                    {QStringLiteral("category"), QStringLiteral("host")},
                    {QStringLiteral("inputSchema"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("object")},
                        {QStringLiteral("properties"), QJsonObject{
                            {QStringLiteral("plot_id"), propInt()},
                            {QStringLiteral("target_path"), propStr()}
                        }}
                    }}
                },
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("extract_plot_add_file")},
                    {QStringLiteral("description"), QStringLiteral("Extract add files")},
                    {QStringLiteral("readOnly"), true},
                    {QStringLiteral("category"), QStringLiteral("host")},
                    {QStringLiteral("inputSchema"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("object")},
                        {QStringLiteral("properties"), QJsonObject{
                            {QStringLiteral("plot_id"), propInt()},
                            {QStringLiteral("extract_all"), propBool()},
                            {QStringLiteral("output_path"), propStr()}
                        }}
                    }}
                },
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("load_document_file")},
                    {QStringLiteral("description"), QStringLiteral("Upload to DB")},
                    {QStringLiteral("readOnly"), false},
                    {QStringLiteral("category"), QStringLiteral("host")},
                    {QStringLiteral("inputSchema"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("object")},
                        {QStringLiteral("properties"), QJsonObject{
                            {QStringLiteral("project_id"), propInt()},
                            {QStringLiteral("file_path"), propStr()},
                            {QStringLiteral("code"), propStr()}
                        }}
                    }}
                }
            };
        }
        QSet<QString> coreToolNames() const override
        {
            return {QStringLiteral("export_plot_file"),
                    QStringLiteral("extract_plot_add_file"),
                    QStringLiteral("load_document_file")};
        }
        bool handlesTool(const QString &toolName) const override
        {
            return toolName == QLatin1String("export_plot_file") ||
                   toolName == QLatin1String("extract_plot_add_file") ||
                   toolName == QLatin1String("load_document_file");
        }
        QJsonObject executeTool(const QString &toolName, const QJsonObject &args) override
        {
            if (toolName == QLatin1String("export_plot_file")) {
                const QString tp = args.value(QStringLiteral("target_path")).toString();
                if (args.value(QStringLiteral("_sandbox_temp_only")).toBool(false)) {
                    return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("sandbox_only")}};
                }
                QDir().mkpath(QFileInfo(tp).absolutePath());
                QFile f(tp);
                if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("write_failed")}};
                }
                f.write("AC1032_EXPORTED");
                f.close();
                return QJsonObject{{QStringLiteral("ok"), true},
                                   {QStringLiteral("result"), QJsonObject{{QStringLiteral("file_path"), tp}}}};
            }
            if (toolName == QLatin1String("extract_plot_add_file")) {
                const QString dir = args.value(QStringLiteral("output_path")).toString();
                if (args.value(QStringLiteral("_sandbox_temp_only")).toBool(false)) {
                    return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("sandbox_only")}};
                }
                QDir().mkpath(dir);
                const QString p1 = QDir(dir).filePath(QStringLiteral("font.ttf"));
                QFile f(p1);
                if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("write_failed")}};
                }
                f.write("FONT_DATA");
                f.close();
                return QJsonObject{{QStringLiteral("ok"), true},
                                   {QStringLiteral("result"), QJsonObject{
                                       {QStringLiteral("output_dir"), dir},
                                       {QStringLiteral("count"), 1},
                                       {QStringLiteral("files"), QJsonArray{
                                           QJsonObject{{QStringLiteral("local_path"), p1}, {QStringLiteral("extracted"), true}}
                                       }}
                                   }}};
            }
            ++dbDirectCalls;
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("result"), QJsonObject{{QStringLiteral("plot_id"), 999}}}};
        }
        int dbDirectCalls = 0;
    };

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ws = tmp.filePath(QStringLiteral("test2"));
    const QString outsideDir = tmp.filePath(QStringLiteral("outside"));
    QVERIFY(QDir().mkpath(ws));
    QVERIFY(QDir().mkpath(outsideDir));

    // 1. Standalone (no host DMS): Plan Mode MUST stage local folder writes
    {
        AiAgentService svc;
        AiSettingsData settings;
        AiChatSessionPane standalonePane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
        QCOMPARE(standalonePane.stagesLocalFolderWrites(), true);
    }

    // 2. Host DMS (VProject): Plan Mode keeps DB writes staged while attached folder is directly writable
    FakeDmsHost host;
    AiHostRegistry::setHost(&host);
    auto hostGuard = qScopeGuard([]() { AiHostRegistry::setHost(nullptr); });

    FakeDmsTools tools;
    AiAgentService svc;
    svc.addToolProvider(&tools);
    AiSettingsData settings;
    AiChatSessionPane pane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
    QCOMPARE(pane.stagesLocalFolderWrites(), false);

    pane.mAttachedLocalFolders = {ws};
    pane.syncWorkspaceOverlayConfig();

    const QString exportedDwg = QDir(ws).filePath(QStringLiteral("drawing_231984.dwg"));
    const QString outsideDwg = QDir(outsideDir).filePath(QStringLiteral("escape.dwg"));

    AiRecordedTurn t1;
    t1.responseId = QStringLiteral("h_1");
    t1.response.ok = true;
    t1.response.toolCalls = {
        AiToolCall{QStringLiteral("c1"), QStringLiteral("export_plot_file"),
                   QJsonObject{{QStringLiteral("plot_id"), 231984},
                               {QStringLiteral("target_path"), exportedDwg}}, false, QString()},
        AiToolCall{QStringLiteral("c2"), QStringLiteral("extract_plot_add_file"),
                   QJsonObject{{QStringLiteral("plot_id"), 231984},
                               {QStringLiteral("extract_all"), true},
                               {QStringLiteral("output_path"), ws}}, false, QString()},
        AiToolCall{QStringLiteral("c3"), QStringLiteral("export_plot_file"),
                   QJsonObject{{QStringLiteral("plot_id"), 231984},
                               {QStringLiteral("target_path"), outsideDwg}}, false, QString()},
        AiToolCall{QStringLiteral("c4"), QStringLiteral("load_document_file"),
                   QJsonObject{{QStringLiteral("project_id"), 317},
                               {QStringLiteral("file_path"), exportedDwg},
                               {QStringLiteral("code"), QStringLiteral("2026-AR-01")}}, false, QString()}
    };
    t1.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                  {QStringLiteral("content"), QString()}};
    AiRecordedTurn t2;
    t2.responseId = QStringLiteral("h_2");
    t2.response.ok = true;
    t2.response.content = QStringLiteral("Файлы выгружены в test2, загрузка в базу поставлена в план.");
    t2.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                  {QStringLiteral("content"), t2.response.content}};

    pane.setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{t1, t2}));
    pane.submitPromptText(QStringLiteral("Скачай чертёж 231984 в папку и загрузи в базу"), true);

    QVERIFY2(QFileInfo::exists(exportedDwg), "export_plot_file must write directly into attached folder in host Plan Mode");
    QVERIFY2(QFileInfo::exists(QDir(ws).filePath(QStringLiteral("font.ttf"))),
             "extract_plot_add_file must extract directly into attached folder in host Plan Mode");
    QVERIFY2(!QFileInfo::exists(outsideDwg),
             "export_plot_file outside attached folder MUST still be blocked");
    QCOMPARE(tools.dbDirectCalls, 0);
    QVERIFY2(!pane.mStagedActions.isEmpty(),
             "load_document_file MUST still be staged in Plan Mode when host DMS is active");
    QVERIFY2(pane.mLastTurnFileJournal.hasRollbackableChanges(),
             "Direct writes into attached folder in host Plan Mode MUST be tracked for 1-click undo");
}

QTEST_MAIN(tst_AiDrawingUi)
#include "tst_AiDrawingUi.moc"
