#ifndef AIDRAWINGMARKUPMODEL_H
#define AIDRAWINGMARKUPMODEL_H

#include "AiCoreUi_global.h"

#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QString>
#include <QStringList>

#include <memory>

struct AiDrawingPickableGrid;
struct AiDrawingSnapGrid;
struct AiDrawingScene;
struct AiDrawingSceneTile;

struct AICOREUI_EXPORT AiDrawingSnapPoint {
    enum class Kind {
        Endpoint = 0, // "E": line end, polyline corner, arc end
        Midpoint,     // "M": segment midpoint
        Center,       // "C": circle / arc / ellipse center
        Insert        // "I": block insertion point
    };
    QPointF pixelPos;
    QPointF worldPos;
    Kind kind = Kind::Endpoint;
    QString space;          // "M" or "P"
    QString viewportHandle; // non-empty when projected through PaperSpace Viewport

    // Optional F02 source provenance for distinguishing coincident entities, occurrences,
    // curve segments, and stale document revisions without breaking 5/7-element JSON inputs.
    QString sourceRevision;
    QString entityHandle;
    QString insertPath;
    int segmentIndex = -1;

    QString kindCode() const;
    QString kindNameRu() const;
};

enum class AiDrawingSnapSpaceFilter {
    Any = 0,
    PaperSpace, // "P"
    ModelSpace  // "M" (optionally narrowed by viewportHandle)
};

struct AICOREUI_EXPORT AiDrawingSnapQuery {
    AiDrawingSnapSpaceFilter spaceFilter = AiDrawingSnapSpaceFilter::Any;
    QString viewportHandle;           // non-empty restricts ModelSpace snaps to this viewport (case-insensitive)
    QString requiredDocumentRevision; // non-empty skips snaps with non-empty mismatching sourceRevision
    double tieToleranceImgPx = 0.02;  // overview-pixel score tie window (absorbs 0.01 JSON pixel rounding)
};

struct AICOREUI_EXPORT AiDrawingSnapQueryResult {
    int bestIndex = -1;
    double bestDistanceImgPx = 0.0;
    double bestScore = 0.0;
    bool ambiguous = false;
    QList<int> candidateIndices; // all tied best-scoring indices in deterministic canonical order

    bool hasMatch() const { return bestIndex >= 0; }
};

struct AICOREUI_EXPORT AiDrawingDynamicSnapCandidate {
    QString kind;
    bool hasPoint = false;
    QPointF point;
    QPointF sourcePoint;
    double distance = 0.0;
    bool continuousLocus = false;
    bool tangent = false;
    QString documentSha256;
    QString space;
    QString layout;
    QString handle;
    QString viewportHandle;
    int segment = -1;
    QString insertPath;
    QString peerHandle;
    int peerSegment = -1;
    QString peerInsertPath;
};

struct AICOREUI_EXPORT AiDrawingDynamicSnapResult {
    bool complete = false;
    bool truncated = false;
    int unsupportedCount = 0;
    int testedPieces = 0;
    int testedPairs = 0;
    int closestCount = 0;
    bool ambiguousClosest = false;
    QString layout;
    QString space;
    QString documentSha256;
    QList<AiDrawingDynamicSnapCandidate> candidates;

    static AiDrawingDynamicSnapResult fromJson(const QJsonObject &resultObj);
    bool validateAgainstScene(const AiDrawingScene &scene, QString *errOut = nullptr) const;
};

struct AICOREUI_EXPORT AiDrawingPickable {
    QString handle;
    QString type;
    QString layer;
    QString blockName;
    QString text;
    QString space;          // "M" (ModelSpace) or "P" (PaperSpace)
    QString viewportHandle; // non-empty when ModelSpace entity viewed through a PaperSpace Viewport
    QString xrefName;       // non-empty when entity belongs to an XRef underlay (read-only)
    QRectF worldBounds;     // left=minX, top=minY, width=dx, height=dy (CAD Y-up)
    QRectF pixelBounds;     // exact image pixel rect (Y-down)

    bool isXref() const { return !xrefName.isEmpty(); }
    QString shortTitle() const;
    QString detailTooltip(const QString &unitsLabel = QStringLiteral("мм")) const;
};

struct AICOREUI_EXPORT AiDrawingViewportInfo {
    QString handle;
    QString scaleLabel;
    double modelToPaperScale = 1.0;
    QRectF paperBounds;
    QRectF pixelBounds;
    QRectF modelBounds;
    double modelToPaper[6] = {1, 0, 0, 1, 0, 0};
    double paperToModel[6] = {1, 0, 0, 1, 0, 0};

    QPointF mapPaperToModel(const QPointF &paperPt) const;
    QRectF mapPaperRectToModel(const QRectF &paperRect) const;
    QPointF mapModelToPaper(const QPointF &modelPt) const;
};

struct AICOREUI_EXPORT AiDrawingLayoutInfo {
    QString name;
    bool isPaperSpace = false;
    int entityCount = 0;
};

struct AICOREUI_EXPORT AiDrawingLayerInfo {
    QString name;
    QString colorHex;
    int entityCount = 0;
};

/// Parsed CAD interactive scene emitted by `AiDwgCore` (`op: "render_interactive_scene"`).
/// Provides exact pixel<->world coordinate conversion, PaperSpace Viewport reverse projection
/// to native ModelSpace coordinates, and CAD-aware spatial entity picking.
struct AICOREUI_EXPORT AiDrawingScene {
    bool valid = false;
    QString sourceFilePath;
    int sourcePlotId = 0;
    QString displayTitle;
    QString dwgVersion;
    QString documentSha256;
    QString layoutName;
    bool isPaperSpace = false;
    QString unitsCode;
    QString unitsLabel;
    bool hasProxies = false;
    int proxyCount = 0;

    QString imagePath;
    int imageWidth = 0;
    int imageHeight = 0;
    int entitiesDrawn = 0;

    // Exact inverse of GdiPlusCanvas::WorldToScreen:
    //   sx = offsetX + (wx - worldMinX) * scale
    //   sy = offsetY + (worldMaxY - wy) * scale
    QRectF worldBounds; // left=minX, top=minY, width=maxX-minX, height=maxY-minY
    double scale = 1.0;
    double offsetX = 0.0;
    double offsetY = 0.0;
    int marginPx = 24;
    double unitsPerMm = 1.0;
    bool boundsTrimmed = false;
    int trimmedOutliersCount = 0;

    int pickablesTotal = 0;
    bool pickablesTruncated = false;

    int snapPointsTotal = 0;
    bool snapPointsTruncated = false;
    QString snapIncompletenessReason;

    QList<AiDrawingLayoutInfo> availableLayouts;
    QList<AiDrawingLayerInfo> layers;
    QList<AiDrawingViewportInfo> viewports;
    QList<AiDrawingPickable> pickables;
    QList<AiDrawingSnapPoint> snapPoints;

    // Lazy 64x64 uniform spatial grids accelerating mouse hover, box selection, and CAD OSNAP 50-200x
    mutable std::shared_ptr<AiDrawingPickableGrid> spatialGrid;
    mutable std::shared_ptr<AiDrawingSnapGrid> snapGrid;

    static AiDrawingScene fromJson(const QJsonObject &resultObj,
                                   const QString &srcFilePath = QString(),
                                   int srcPlotId = 0,
                                   const QString &title = QString());

    QPointF pixelToCanvasWorld(const QPointF &px) const;
    QPointF canvasWorldToPixel(const QPointF &w) const;
    QRectF pixelRectToCanvasWorld(const QRectF &pxRect) const;

    /// Finds the PaperSpace viewport containing `px` (index in `viewports`, or -1).
    int findViewportAtPixel(const QPointF &px) const;

    /// Maps an image pixel point to native CAD world coordinates (automatically reversing
    /// through the active PaperSpace Viewport into ModelSpace when applicable).
    bool mapPixelPointToNativeWorld(const QPointF &px,
                                    QPointF &worldOut,
                                    QString &spaceOut,
                                    QString &vpHandleOut,
                                    QString &vpScaleOut) const;

    /// Maps an image pixel rectangle to native CAD world coordinates (reversing through
    /// PaperSpace Viewport into ModelSpace when the rectangle lies primarily inside a Viewport).
    bool mapPixelRectToNativeWorld(const QRectF &pxRect,
                                   QRectF &worldOut,
                                   QString &spaceOut,
                                   QString &vpHandleOut,
                                   QString &vpScaleOut) const;

    /// Maps an image pixel polygon to exact native CAD world vertices, bbox, shoelace area, and perimeter
    /// (projecting all vertices through the same primary PaperSpace Viewport when applicable).
    bool mapPixelPolygonToNativeWorld(const QPolygonF &pxPoly,
                                      QPolygonF &worldPolyOut,
                                      QRectF &worldBoundsOut,
                                      double &areaOut,
                                      double &perimeterOut,
                                      QString &spaceOut,
                                      QString &vpHandleOut,
                                      QString &vpScaleOut) const;

    /// Reverse projection: maps native ModelSpace world point/rect into overview image pixel coordinates.
    bool mapNativeModelPointToPixel(const QPointF &modelPt, QPointF &pxOut) const;
    bool mapNativeModelRectToPixel(const QRectF &modelRect, QRectF &pxOut) const;

    /// Smart single-point CAD entity picking (favors smaller nested blocks/texts over huge enclosing borders).
    int hitTestPickableAtPixel(const QPointF &px, double tolerancePx = 8.0) const;

    /// Finds CAD entities enclosed/intersected by a user-drawn selection box, filtering out
    /// gigantic enclosing sheet frames or whole-building outlines that merely surround the box.
    QList<int> findPickablesInPixelRect(const QRectF &pxRect) const;

    /// Fast allocation-free O(N) count of CAD entities matching a selection box (for smooth 120 FPS drag HUD).
    int countPickablesInPixelRect(const QRectF &pxRect) const;

    /// Finds CAD entities inside or touched by a freehand lasso / revision cloud polygon.
    QList<int> findPickablesInPixelPolygon(const QPolygonF &pxPoly) const;

    /// Merges high-detail local pickables from a zoomed HD tile (deduplicated by handle/space/viewport),
    /// making tiny texts/blocks on huge A0/multi-sheet drawings fully selectable when zoomed in.
    int mergeTilePickables(const QList<AiDrawingPickable> &tilePickables, int maxTotalPickables = 24000);

    /// Fast O(1)-amortized CAD OSNAP nearest-point query within `maxRadiusImgPx` overview pixels.
    /// Prefers Endpoint/Center over Midpoint when distances are nearly tied.
    int findNearestSnapPoint(const QPointF &imgPos, double maxRadiusImgPx) const;

    /// Space/viewport/revision-filtered CAD OSNAP query returning the deterministic winning index
    /// and optionally all equidistant/tied candidate indices when ambiguous.
    int findNearestSnapPoint(const QPointF &imgPos,
                             double maxRadiusImgPx,
                             const AiDrawingSnapQuery &query,
                             QList<int> *ambiguousCandidatesOut = nullptr) const;

    /// Detailed CAD OSNAP query returning deterministic winner, distance/score, ambiguity flag,
    /// and canonical list of all tied candidate indices.
    AiDrawingSnapQueryResult queryNearestSnapPoints(const QPointF &imgPos,
                                                    double maxRadiusImgPx,
                                                    const AiDrawingSnapQuery &query = {}) const;

    /// Merges high-detail CAD OSNAP points from a zoomed HD tile into the scene
    /// (deduplicated by kind, space, viewport, world coordinates, and optional F02 source provenance).
    int mergeTileSnapPoints(const QList<AiDrawingSnapPoint> &tileSnaps, int maxTotalSnaps = 24000);
    int mergeTileSnapPoints(const AiDrawingSceneTile &tile, int maxTotalSnaps = 24000);

    QString formatCoord(double v) const;
};

/// Crisp vector-rendered zoomed tile for seamless deep-zoom viewing on huge A0 / multi-sheet drawings.
struct AICOREUI_EXPORT AiDrawingSceneTile {
    bool valid = false;
    QString imagePath;
    int width = 0;
    int height = 0;
    QRectF actualWorldBounds;   // exact canvas-world bounds of [0..width, 0..height]
    QRectF overviewPixelRect;   // exact sub-rect inside overview image coordinates
    double pixelsPerOverviewPx = 1.0;
    int snapPointsTotal = 0;
    bool snapPointsTruncated = false;
    QString snapIncompletenessReason;
    QList<AiDrawingPickable> pickables; // pixelBounds already mapped into overview image coordinates
    QList<AiDrawingSnapPoint> snapPoints; // pixelPos already mapped into overview image coordinates

    static AiDrawingSceneTile fromJson(const QJsonObject &resultObj, const AiDrawingScene &scene);
};

struct AICOREUI_EXPORT AiDrawingMatchedEntity {
    AiDrawingPickable entity;
    bool included = true;
};

/// Single user markup annotation on a drawing, combining visual shape geometry,
/// natural-language instruction, and resolved CAD world/handle context.
struct AICOREUI_EXPORT AiDrawingMarkupItem {
    enum class ShapeKind {
        EntityPick = 0,
        RectBox,
        Polygon,
        FreehandLasso,
        CalloutArrow,
        MoveVector
    };

    enum class Category {
        Modify = 0, // Red: redraw / change geometry
        Add,        // Blue: add new element
        Move,       // Amber/Orange: move / rotate / transform
        Delete,     // Dark crimson/slate: delete / erase
        TextDim     // Purple: text / dimension / stamp update
    };

    int id = 0;
    ShapeKind shape = ShapeKind::RectBox;
    Category category = Category::Modify;
    QString comment;

    // Image pixel coordinates (for exact rendering on canvas & annotated PNG)
    QRectF pixelRect;
    QPolygonF pixelPolygon;
    QPointF pixelAnchor; // Callout tip or MoveVector origin ("From")
    QPointF pixelTarget; // Callout badge tail or MoveVector destination ("To")

    // Resolved CAD world coordinates (auto-populated from AiDrawingScene)
    QString space;          // "M" or "P"
    QString viewportHandle;
    QString viewportScale;
    QRectF worldBounds;
    QPolygonF worldPolygon; // Exact native CAD world vertices for Polygon (ModelSpace or PaperSpace)
    double worldArea = 0.0; // Shoelace area in square drawing units (Polygon)
    double worldPerimeter = 0.0; // Closed perimeter in drawing units (Polygon)
    QPointF worldAnchor;
    QPointF worldTarget;
    QPointF worldDelta;     // worldTarget - worldAnchor for MoveVector

    QList<AiDrawingMatchedEntity> matchedEntities;

    static QColor categoryColor(Category c);
    static QString categoryNameRu(Category c);
    static QString categoryCode(Category c);
    static QString shapeNameRu(ShapeKind s);

    int includedEntityCount() const;
    QPointF badgePixelPos() const;
    QRectF visualPixelBounds() const;
};

struct AICOREUI_EXPORT AiDrawingMarkupSubmission {
    bool ok = false;
    QString error;
    QString displayMarkdown;
    QString llmPrompt;
    QString overviewImagePath;
    QList<QPair<QString, QString>> zoomCropImages; // (filePath, caption)
    bool sendImmediately = true;
    bool includeVisionImages = true;
};

struct AICOREUI_EXPORT AiDrawingMeasurement {
    bool valid = false;
    QPointF startImg;
    QPointF endImg;
    QPointF startWorld;
    QPointF endWorld;
    double distanceWorld = 0.0;
    double dxWorld = 0.0;
    double dyWorld = 0.0;
    double angleDeg = 0.0;
    QString space;
    QString viewportHandle;
    QString unitsLabel;

    QString formattedSummary() const;
};

struct AICOREUI_EXPORT AiDrawingDiffZone {
    int zoneId = 0;
    int addedCount = 0;
    int deletedCount = 0;
    int modifiedCount = 0;
    QString summary;
    QRectF worldBounds;
    QRectF pixelBounds;
    QStringList sampleDetails;
};

struct AICOREUI_EXPORT AiDrawingDiffOverlay {
    bool valid = false;
    bool identical = true;
    QString baseFilePath;
    QString compareFilePath;
    QString layoutName;
    QString diffImagePath;
    int addedCount = 0;
    int deletedCount = 0;
    int movedCount = 0;
    int modifiedCount = 0;
    int totalChanges = 0;
    QList<AiDrawingDiffZone> zones;

    QString summaryText() const;
    static AiDrawingDiffOverlay fromDiffJson(const QJsonObject &diffResultObj,
                                             const AiDrawingScene &scene,
                                             const QString &baseFile = QString(),
                                             const QString &compareFile = QString());
};

class AICOREUI_EXPORT AiDrawingMarkupExporter
{
public:
    /// Populates `worldBounds`, `worldAnchor`, `worldTarget`, `worldDelta`, `space`,
    /// `viewportHandle`, and `matchedEntities` (unless `preserveExistingEntities` is true).
    static void resolveCadContext(const AiDrawingScene &scene,
                                  AiDrawingMarkupItem &item,
                                  bool preserveExistingEntities = false);

    /// Draws all annotations onto `baseImage` with crisp numbered badges, outlines, arrows,
    /// move-vector deltas, and an optional footer legend strip.
    static QImage renderAnnotatedOverview(const QImage &baseImage,
                                          const AiDrawingScene &scene,
                                          const QList<AiDrawingMarkupItem> &items,
                                          bool drawLegendStrip = true);

    /// Renders up to `maxCrops` zoomed HD detail PNGs for localized annotations so Vision LLMs see fine
    /// CAD details crisply. Uses true vector re-rendering via AiDwgCore when the source DWG is available,
    /// falling back cleanly to overview raster cropping otherwise.
    static QList<QPair<QImage, QString>> renderZoomCrops(const QImage &baseImage,
                                                         const AiDrawingScene &scene,
                                                         const QList<AiDrawingMarkupItem> &items,
                                                         int maxCrops = 3,
                                                         const QString &plotStyle = QString(),
                                                         const QJsonObject &extraRenderArgs = QJsonObject());

    /// Builds the full submission package (overview PNG, detail crops, concise human display text,
    /// and CAD-precision structured LLM prompt ready for `modify_dwg_geometry` / `cad_script`).
    static AiDrawingMarkupSubmission buildSubmission(const AiDrawingScene &scene,
                                                     const QList<AiDrawingMarkupItem> &items,
                                                     const QString &generalInstruction,
                                                     bool runNormCheckAfter,
                                                     bool includeVisionImages,
                                                     bool includeZoomCrops,
                                                     const QString &outputDir,
                                                     const QString &plotStyle = QString(),
                                                     const QJsonObject &extraRenderArgs = QJsonObject());

    /// Renders a single annotation directly on a QPainter in image coordinates (shared by canvas & PNG exporter).
    static void paintAnnotation(class QPainter &p,
                                const AiDrawingMarkupItem &item,
                                int displayNumber,
                                const QString &unitsLabel,
                                double invScale,
                                bool isSelected,
                                bool isHovered,
                                bool drawCompactLabel = false);
};

#endif // AIDRAWINGMARKUPMODEL_H
