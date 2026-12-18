#ifndef AIDRAWINGMARKUPCANVAS_H
#define AIDRAWINGMARKUPCANVAS_H

#include "AiCoreUi_global.h"
#include "AiDrawingMarkupModel.h"

#include <QImage>
#include <QList>
#include <QPixmap>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QWidget>

/// AutoCAD-style interactive pan/zoom drawing canvas with live CAD entity hover highlighting,
/// smart picking, box/lasso/callout/move-vector markup tools, and a real-world CAD ruler.
class AICOREUI_EXPORT AiDrawingMarkupCanvas : public QWidget
{
    Q_OBJECT
public:
    enum class Tool {
        SmartPick = 0,
        RectBox,
        Polygon,
        FreehandLasso,
        CalloutArrow,
        MoveVector,
        Ruler,
        ZoomBox,
        Pan
    };

    explicit AiDrawingMarkupCanvas(bool darkTheme, QWidget *parent = nullptr);

    void setDarkTheme(bool dark);
    bool setScene(const AiDrawingScene &scene, bool resetView = true);
    const AiDrawingScene &scene() const { return mScene; }
    QImage baseImage() const { return mImage; }

    void setTool(Tool tool);
    Tool tool() const { return mTool; }

    void setActiveCategory(AiDrawingMarkupItem::Category cat);
    AiDrawingMarkupItem::Category activeCategory() const { return mActiveCategory; }

    void setShowEntityHover(bool enabled);
    bool showEntityHover() const { return mShowEntityHover; }

    void setOsnapEnabled(bool enabled);
    bool osnapEnabled() const { return mOsnapEnabled; }
    void setOsnapQuery(const AiDrawingSnapQuery &query);
    AiDrawingSnapQuery osnapQuery() const { return mOsnapQuery; }
    int activeSnapIndex() const { return mActiveSnapIdx; }
    QList<int> activeSnapCandidates() const { return mActiveSnapCandidates; }
    bool isActiveSnapAmbiguous() const { return mActiveSnapCandidates.size() > 1; }

    void setAnnotations(const QList<AiDrawingMarkupItem> &items, int selectedIndex = -1);
    void setSelectedAnnotation(int index);
    int selectedAnnotation() const { return mSelectedIndex; }

    void zoomIn();
    void zoomOut();
    void resetTo100();
    void fitToWindow();
    void zoomToImageRect(const QRectF &imgRect);
    void focusOnAnnotation(int index);
    double zoomScale() const { return mScale; }
    QRectF visibleImageRect() const;

    /// Seamless crisp vector HD tile LRU cache (rendered on demand when zoomed deep into A0 / huge drawings).
    void addHiResTile(const QImage &tileImage, const QRectF &overviewPixelRect, double pixelsPerOverviewPx);
    void setHiResTile(const QImage &tileImage, const QRectF &overviewPixelRect, double pixelsPerOverviewPx)
    {
        addHiResTile(tileImage, overviewPixelRect, pixelsPerOverviewPx);
    }
    void clearHiResTile();
    void setTileRenderingBusy(bool busy);
    bool isViewportCoveredByHdCache(const QRectF &visImgRect, double minPixelsPerOverviewPx, double *outBestPpo = nullptr) const;
    int cachedTileCount() const { return mTileCache.size(); }
    int mergeTilePickables(const QList<AiDrawingPickable> &tilePickables);
    int mergeTileSnapPoints(const QList<AiDrawingSnapPoint> &tileSnaps);
    int mergeTileSnapPoints(const AiDrawingSceneTile &tile);

    void clearRuler();
    bool setRulerWorldPoints(const QPointF &worldStart, const QPointF &worldEnd);
    const QList<AiDrawingMeasurement> &measurements() const { return mMeasurements; }
    const AiDrawingMeasurement &lastMeasurement() const { return mLastMeasurement; }
    void clearMeasurements();
    QString lastMeasurementText() const { return mLastMeasureText; }

    void setDiffOverlay(const AiDrawingDiffOverlay &overlay);
    void clearDiffOverlay();
    const AiDrawingDiffOverlay &diffOverlay() const { return mDiffOverlay; }
    void setDiffOverlayVisible(bool visible);
    bool isDiffOverlayVisible() const { return mShowDiffOverlay; }
    void setDiffOverlayOpacity(double opacity);

    bool isDrawingPolygon() const { return mDrawing && mDraftTool == Tool::Polygon; }
    int draftPolygonVertexCount() const { return mDraftPolygonImg.size(); }

    QPointF widgetToImage(const QPointF &wPos) const;
    QPointF imageToWidget(const QPointF &iPos) const;

signals:
    void zoomChanged(double scale);
    void viewportChanged();
    void viewportChangedImmediate();
    void cursorWorldChanged(const QString &statusText);
    void annotationCreated(const AiDrawingMarkupItem &item);
    void annotationSelected(int index);
    void annotationDoubleClicked(int index);
    void entityToggledInSelected(int pickableIndex);
    void measurementUpdated(const QString &measureText);
    void measurementRecorded(const AiDrawingMeasurement &measurement);

protected:
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    void setScaleAnchored(double newScale, const QPointF &anchorWidgetPos);
    void markFastInteraction();
    void updateCursorShape();
    int hitTestAnnotationAtImagePos(const QPointF &imgPos) const;
    void updateHoverState(const QPointF &widgetPos);
    void finishActiveDraft(const QPointF &imgEndPos);
    void commitPolygonDraft();
    bool isNearPolygonStart(const QPointF &imgPos) const;
    bool toolUsesOsnap(Tool t) const;
    QPointF resolveSnappedImgPos(const QPointF &rawImgPos,
                                 Qt::KeyboardModifiers mods,
                                 int *outSnapIdx = nullptr,
                                 QList<int> *outCandidates = nullptr) const;
    void drawSnapMarker(class QPainter &p);
    void drawHoverHud(class QPainter &p);
    void drawHdStatusBadge(class QPainter &p);
    void drawActiveDraft(class QPainter &p);
    void drawRulerOverlay(class QPainter &p);
    void drawDiffOverlay(class QPainter &p);

    bool mDarkTheme = false;
    AiDrawingScene mScene;
    QImage mImage;
    QPixmap mPixmap;
    QString mErrorText;

    struct CachedTile {
        QPixmap pixmap;
        QRectF overviewRect;
        double pixelsPerOverviewPx = 1.0;
        quint64 lastUsedSeq = 0;
        qint64 byteSize = 0;
    };

    // Multi-resolution LRU cache of vector HD tiles so panning back to visited areas is instant (0ms)!
    mutable QList<CachedTile> mTileCache;
    mutable quint64 mTileUseSeq = 0;
    qint64 mTileCacheBytes = 0;
    bool mTileBusy = false;

    // Fast nearest-neighbor blitting during active wheel/pan gestures, followed by crisp smoothed settle pass
    bool mFastInteract = false;
    class QTimer *mSmoothTimer = nullptr;

    double mScale = 1.0;
    QPointF mOffset;
    bool mFitMode = true;

    Tool mTool = Tool::SmartPick;
    AiDrawingMarkupItem::Category mActiveCategory = AiDrawingMarkupItem::Category::Modify;
    bool mShowEntityHover = true;
    bool mOsnapEnabled = true;
    AiDrawingSnapQuery mOsnapQuery;
    int mActiveSnapIdx = -1;
    QList<int> mActiveSnapCandidates;

    QList<AiDrawingMarkupItem> mItems;
    int mSelectedIndex = -1;
    int mHoveredAnnotationIdx = -1;
    int mHoveredPickableIdx = -1;
    QPointF mLastMouseWidgetPos;
    bool mMouseInside = false;

    // Panning state
    bool mPanning = false;
    bool mSpacePanHeld = false;
    QPointF mPanLastWidgetPos;

    // Active drawing draft state
    bool mDrawing = false;
    Tool mDraftTool = Tool::RectBox;
    QPointF mDraftStartImg;
    QPointF mDraftCurrentImg;
    QPolygonF mDraftPolygonImg;
    int mDraftRectEntityCount = 0;

    // Persistent ruler state & measurement history
    bool mHasRuler = false;
    QPointF mRulerStartImg;
    QPointF mRulerEndImg;
    QString mLastMeasureText;
    QList<AiDrawingMeasurement> mMeasurements;
    AiDrawingMeasurement mLastMeasurement;

    // Visual DWG Diff overlay state
    AiDrawingDiffOverlay mDiffOverlay;
    bool mShowDiffOverlay = true;
    double mDiffOpacity = 0.72;
};

#endif // AIDRAWINGMARKUPCANVAS_H
