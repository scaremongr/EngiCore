#include "AiAgentService.h"
#include "AiAgentTelemetryBar.h"
#include "AiChatSessionPane.h"
#include "AiDrawingMarkupCanvas.h"
#include "AiDrawingMarkupDialog.h"
#include "AiDrawingMarkupModel.h"
#include "AiDwgEngine.h"
#include "AiEvalDialog.h"
#include "AiEvalStore.h"
#include "AiKnowledgeBrowserWidget.h"
#include "AiLlmClient.h"
#include "AiOfficeStudioWidget.h"
#include "AiPlanReviewDialog.h"
#include "AiPrivacyShield.h"
#include "AiSchedulerManager.h"
#include "AiSchedulesUi.h"
#include "AiSecurityAuditWidget.h"
#include "AiSettingsDialog.h"
#include "AiTestFixtures.h"
#include "artifacts/AiDraftTransaction.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiModelTransport.h"
#include "runtime/AiRunCheckpointStore.h"
#include "runtime/AiSpecialistDelegator.h"
#include "security/AiSecurityAuditCenter.h"

#include <QComboBox>
#include <QDir>
#include <QFrame>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QToolButton>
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
    void testApp03PlanReviewVerificationDraftRecoveryAndSchedulesUi();
    void testApp04KnowledgeBrowserFts5SearchHistoryAndRollbackUi();
    void testApp05OfficeStudioWordRedlineExcelPdfAndVolumeUi();
    void testApp06DrawingStudioSnapModesLayersAndDynamicSnapsUi();
    void testAttachedLocalFolderSaveResolutionAndExecution();
    void testChatPaneUxAttachCollapseStagingBusyAndFinalPreviewDedup();
    void testEval02DiagnosticsStudioUiTabsHistoryBaselineAndInspector();
    void testSettingsEmptyProfilesKeyboardAndCliTemplates();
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
        QJsonArray{QJsonArray{QStringLiteral("QF1"), 4}},
        &err), qPrintable(err));

    AiAgentService svc;
    AiSettingsData settings;
    auto *pane = new AiChatSessionPane(&svc, nullptr, settings, false, AiExecutionMode::PlanStaging);
    // APP02: Core AiAgentRunner must be active by default
    QCOMPARE(pane->useCoreAgentRunner(), true);

    AiAgentTelemetryBar *bar = pane->agentTelemetryBar();
    QVERIFY(bar != nullptr);
    QVERIFY(bar->contextBudgetText().contains(QStringLiteral("%")));
    QVERIFY(bar->runnerStateText().contains(QStringLiteral("Core Runner")));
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
    QCOMPARE(bar->dagPlanText(), QStringLiteral("🗺️ План DAG: 2/2"));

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
    QVERIFY(bar->specialistText().contains(QStringLiteral("находок: 2")));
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
    QVERIFY(browser.storageStatusText().contains(QStringLiteral("TTL")));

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
        else if (id == QLatin1String("gemini_cli")) geminiAct = a;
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

QTEST_MAIN(tst_AiDrawingUi)
#include "tst_AiDrawingUi.moc"
