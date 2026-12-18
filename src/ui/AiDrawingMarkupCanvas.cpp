#include "AiDrawingMarkupCanvas.h"

#include <QFont>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QShowEvent>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace {

QString fmtMeasureVal(double v, double refSpan)
{
    const int dec = (refSpan < 25.0) ? 2 : (refSpan < 250.0 ? 1 : 0);
    QString s = QString::number(v, 'f', dec);
    if (dec > 0) {
        while (s.endsWith(QChar('0'))) s.chop(1);
        if (s.endsWith(QChar('.'))) s.chop(1);
    }
    if (s == QLatin1String("-0")) s = QStringLiteral("0");
    return s;
}

} // namespace

AiDrawingMarkupCanvas::AiDrawingMarkupCanvas(bool darkTheme, QWidget *parent)
    : QWidget(parent)
    , mDarkTheme(darkTheme)
{
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMinimumSize(480, 360);
    mSmoothTimer = new QTimer(this);
    mSmoothTimer->setSingleShot(true);
    mSmoothTimer->setInterval(110);
    connect(mSmoothTimer, &QTimer::timeout, this, [this]() {
        if (mFastInteract) {
            mFastInteract = false;
            update();
        }
    });
    updateCursorShape();
}

void AiDrawingMarkupCanvas::markFastInteraction()
{
    mFastInteract = true;
    if (mSmoothTimer) mSmoothTimer->start();
}

void AiDrawingMarkupCanvas::setDarkTheme(bool dark)
{
    mDarkTheme = dark;
    update();
}

bool AiDrawingMarkupCanvas::setScene(const AiDrawingScene &scene, bool resetView)
{
    const bool sameLayoutReload = !resetView && mScene.valid && scene.valid &&
                                  mScene.layoutName.compare(scene.layoutName, Qt::CaseInsensitive) == 0;
    mScene = scene;
    mHoveredPickableIdx = -1;
    mHoveredAnnotationIdx = -1;
    mActiveSnapIdx = -1;
    mActiveSnapCandidates.clear();
    mDrawing = false;
    if (!sameLayoutReload) {
        mHasRuler = false;
        mLastMeasureText.clear();
        mLastMeasurement = AiDrawingMeasurement{};
        mMeasurements.clear();
    } else {
        for (auto &m : mMeasurements) {
            if (m.valid && m.space != QLatin1String("P")) {
                mScene.mapNativeModelPointToPixel(m.startWorld, m.startImg);
                mScene.mapNativeModelPointToPixel(m.endWorld, m.endImg);
            }
        }
        if (mHasRuler && mLastMeasurement.valid && mLastMeasurement.space != QLatin1String("P")) {
            mScene.mapNativeModelPointToPixel(mLastMeasurement.startWorld, mRulerStartImg);
            mScene.mapNativeModelPointToPixel(mLastMeasurement.endWorld, mRulerEndImg);
            mLastMeasurement.startImg = mRulerStartImg;
            mLastMeasurement.endImg = mRulerEndImg;
        }
    }
    if (mDiffOverlay.valid && mScene.valid) {
        for (auto &z : mDiffOverlay.zones) {
            if (z.worldBounds.isValid()) {
                mScene.mapNativeModelRectToPixel(z.worldBounds, z.pixelBounds);
            }
        }
    }
    clearHiResTile();

    QImage img(scene.imagePath);
    if (img.isNull()) {
        mImage = QImage();
        mPixmap = QPixmap();
        mErrorText = tr("Не удалось загрузить отрендеренный лист чертежа:\n%1").arg(scene.imagePath);
        update();
        return false;
    }

    mImage = img;
    mPixmap = QPixmap::fromImage(img);
    mErrorText.clear();
    if (resetView) {
        mFitMode = true;
        fitToWindow();
    } else {
        update();
    }
    return true;
}

void AiDrawingMarkupCanvas::setTool(Tool tool)
{
    mTool = tool;
    mDrawing = false;
    mActiveSnapIdx = -1;
    mActiveSnapCandidates.clear();
    mDraftPolygonImg.clear();
    updateCursorShape();
    update();
}

void AiDrawingMarkupCanvas::setActiveCategory(AiDrawingMarkupItem::Category cat)
{
    mActiveCategory = cat;
    update();
}

void AiDrawingMarkupCanvas::setShowEntityHover(bool enabled)
{
    mShowEntityHover = enabled;
    if (!enabled) mHoveredPickableIdx = -1;
    update();
}

void AiDrawingMarkupCanvas::setOsnapEnabled(bool enabled)
{
    mOsnapEnabled = enabled;
    if (!enabled) {
        mActiveSnapIdx = -1;
        mActiveSnapCandidates.clear();
    }
    update();
}

void AiDrawingMarkupCanvas::setOsnapQuery(const AiDrawingSnapQuery &query)
{
    mOsnapQuery = query;
    mActiveSnapIdx = -1;
    mActiveSnapCandidates.clear();
    if (mMouseInside) {
        updateHoverState(mLastMouseWidgetPos);
    } else {
        update();
    }
}

void AiDrawingMarkupCanvas::setAnnotations(const QList<AiDrawingMarkupItem> &items, int selectedIndex)
{
    mItems = items;
    mSelectedIndex = (selectedIndex >= 0 && selectedIndex < mItems.size()) ? selectedIndex : -1;
    if (mHoveredAnnotationIdx >= mItems.size()) mHoveredAnnotationIdx = -1;
    update();
}

void AiDrawingMarkupCanvas::setSelectedAnnotation(int index)
{
    const int clamped = (index >= 0 && index < mItems.size()) ? index : -1;
    if (mSelectedIndex != clamped) {
        mSelectedIndex = clamped;
        update();
    }
}

void AiDrawingMarkupCanvas::zoomIn()
{
    setScaleAnchored(mScale * 1.25, QPointF(width() * 0.5, height() * 0.5));
}

void AiDrawingMarkupCanvas::zoomOut()
{
    setScaleAnchored(mScale / 1.25, QPointF(width() * 0.5, height() * 0.5));
}

void AiDrawingMarkupCanvas::resetTo100()
{
    if (mPixmap.isNull()) return;
    mScale = 1.0;
    mOffset = QPointF((width() - mPixmap.width()) * 0.5,
                      (height() - mPixmap.height()) * 0.5);
    mFitMode = false;
    update();
    emit zoomChanged(mScale);
    emit viewportChanged();
}

void AiDrawingMarkupCanvas::fitToWindow()
{
    mFitMode = true;
    if (mPixmap.isNull() || width() <= 16 || height() <= 16) return;
    const double sx = (width() - 20.0) / double(mPixmap.width());
    const double sy = (height() - 20.0) / double(mPixmap.height());
    mScale = qBound(0.04, qMin(sx, sy), 8.0);
    mOffset = QPointF((width() - mPixmap.width() * mScale) * 0.5,
                      (height() - mPixmap.height() * mScale) * 0.5);
    update();
    emit zoomChanged(mScale);
    emit viewportChanged();
}

void AiDrawingMarkupCanvas::zoomToImageRect(const QRectF &imgRect)
{
    if (mPixmap.isNull() || width() <= 16 || height() <= 16) return;
    const QRectF nr = imgRect.normalized();
    if (nr.width() < 1e-3 || nr.height() < 1e-3) return;
    const double sx = (width() - 28.0) / nr.width();
    const double sy = (height() - 28.0) / nr.height();
    mScale = qBound(0.04, qMin(sx, sy), 250.0);
    const QPointF c = nr.center();
    mOffset = QPointF(width() * 0.5 - c.x() * mScale,
                      height() * 0.5 - c.y() * mScale);
    mFitMode = false;
    markFastInteraction();
    update();
    emit zoomChanged(mScale);
    emit viewportChangedImmediate();
}

QRectF AiDrawingMarkupCanvas::visibleImageRect() const
{
    const QPointF tl = widgetToImage(QPointF(0.0, 0.0));
    const QPointF br = widgetToImage(QPointF(width(), height()));
    return QRectF(tl, br).normalized();
}

void AiDrawingMarkupCanvas::addHiResTile(const QImage &tileImage,
                                         const QRectF &overviewPixelRect,
                                         double pixelsPerOverviewPx)
{
    if (tileImage.isNull() || !overviewPixelRect.isValid()) return;
    const QPixmap pm = QPixmap::fromImage(tileImage);
    if (pm.isNull()) return;

    const double ppo = qMax(1.0, pixelsPerOverviewPx);
    const qint64 bytes = qint64(pm.width()) * qint64(pm.height()) * 4;

    // Drop any obsolete cached tile that is completely subsumed by this new tile at equal or higher sharpness
    for (int i = mTileCache.size() - 1; i >= 0; --i) {
        const auto &old = mTileCache.at(i);
        if (overviewPixelRect.contains(old.overviewRect) && ppo >= old.pixelsPerOverviewPx * 0.96) {
            mTileCacheBytes = qMax<qint64>(0, mTileCacheBytes - old.byteSize);
            mTileCache.removeAt(i);
        }
    }

    CachedTile ct;
    ct.pixmap = pm;
    ct.overviewRect = overviewPixelRect;
    ct.pixelsPerOverviewPx = ppo;
    ct.lastUsedSeq = ++mTileUseSeq;
    ct.byteSize = bytes;
    mTileCache.append(ct);
    mTileCacheBytes += bytes;

    // Enforce bounded LRU memory/count budget (48 tiles / 96 MB pixel RAM)
    constexpr int kMaxTiles = 48;
    constexpr qint64 kMaxBytes = 96LL * 1024LL * 1024LL;
    while (mTileCache.size() > 1 && (mTileCache.size() > kMaxTiles || mTileCacheBytes > kMaxBytes)) {
        int lruIdx = 0;
        quint64 minSeq = mTileCache.at(0).lastUsedSeq;
        for (int i = 1; i < mTileCache.size() - 1; ++i) {
            if (mTileCache.at(i).lastUsedSeq < minSeq) {
                minSeq = mTileCache.at(i).lastUsedSeq;
                lruIdx = i;
            }
        }
        mTileCacheBytes = qMax<qint64>(0, mTileCacheBytes - mTileCache.at(lruIdx).byteSize);
        mTileCache.removeAt(lruIdx);
    }

    mTileBusy = false;
    update();
}

void AiDrawingMarkupCanvas::clearHiResTile()
{
    mTileCache.clear();
    mTileCacheBytes = 0;
    mTileBusy = false;
    update();
}

void AiDrawingMarkupCanvas::setTileRenderingBusy(bool busy)
{
    if (mTileBusy != busy) {
        mTileBusy = busy;
        update();
    }
}

bool AiDrawingMarkupCanvas::isViewportCoveredByHdCache(const QRectF &visImgRect,
                                                       double minPixelsPerOverviewPx,
                                                       double *outBestPpo) const
{
    if (outBestPpo) *outBestPpo = 0.0;
    if (mTileCache.isEmpty() || !visImgRect.isValid() || visImgRect.width() < 0.25 || visImgRect.height() < 0.25)
        return false;

    const QRectF checkRect = (visImgRect.width() > 2.0 && visImgRect.height() > 2.0)
        ? visImgRect.adjusted(0.5, 0.5, -0.5, -0.5)
        : visImgRect;

    // Collect candidate tiles meeting minimum sharpness and intersecting checkRect
    QList<int> sharpTiles;
    sharpTiles.reserve(mTileCache.size());
    double maxPpo = 0.0;
    for (int i = 0; i < mTileCache.size(); ++i) {
        const auto &t = mTileCache.at(i);
        if (t.pixelsPerOverviewPx >= minPixelsPerOverviewPx && t.overviewRect.intersects(checkRect)) {
            sharpTiles.append(i);
            if (t.pixelsPerOverviewPx > maxPpo) maxPpo = t.pixelsPerOverviewPx;
        }
    }
    if (sharpTiles.isEmpty()) return false;

    // Fast path: single tile completely covers checkRect
    for (int idx : sharpTiles) {
        if (mTileCache.at(idx).overviewRect.contains(checkRect)) {
            mTileCache[idx].lastUsedSeq = ++mTileUseSeq;
            if (outBestPpo) *outBestPpo = mTileCache.at(idx).pixelsPerOverviewPx;
            return true;
        }
    }

    // Composite coverage check across 5x5 grid of sample points (handles seamless multi-tile panning!)
    constexpr int kGrid = 5;
    double coveredMinPpo = maxPpo;
    for (int gy = 0; gy < kGrid; ++gy) {
        const double fy = double(gy) / double(kGrid - 1);
        const double py = checkRect.top() + checkRect.height() * fy;
        for (int gx = 0; gx < kGrid; ++gx) {
            const double fx = double(gx) / double(kGrid - 1);
            const double px = checkRect.left() + checkRect.width() * fx;
            const QPointF pt(px, py);
            double bestPtPpo = 0.0;
            int bestIdx = -1;
            for (int idx : sharpTiles) {
                const auto &t = mTileCache.at(idx);
                if (t.overviewRect.contains(pt) && t.pixelsPerOverviewPx > bestPtPpo) {
                    bestPtPpo = t.pixelsPerOverviewPx;
                    bestIdx = idx;
                }
            }
            if (bestIdx < 0) return false;
            mTileCache[bestIdx].lastUsedSeq = ++mTileUseSeq;
            if (bestPtPpo < coveredMinPpo) coveredMinPpo = bestPtPpo;
        }
    }

    if (outBestPpo) *outBestPpo = coveredMinPpo;
    return true;
}

int AiDrawingMarkupCanvas::mergeTilePickables(const QList<AiDrawingPickable> &tilePickables)
{
    const int added = mScene.mergeTilePickables(tilePickables);
    if (added > 0 && mMouseInside) {
        updateHoverState(mLastMouseWidgetPos);
    }
    return added;
}

int AiDrawingMarkupCanvas::mergeTileSnapPoints(const QList<AiDrawingSnapPoint> &tileSnaps)
{
    return mScene.mergeTileSnapPoints(tileSnaps);
}

int AiDrawingMarkupCanvas::mergeTileSnapPoints(const AiDrawingSceneTile &tile)
{
    return mScene.mergeTileSnapPoints(tile);
}

bool AiDrawingMarkupCanvas::toolUsesOsnap(Tool t) const
{
    return t == Tool::Polygon || t == Tool::MoveVector || t == Tool::Ruler || t == Tool::CalloutArrow;
}

QPointF AiDrawingMarkupCanvas::resolveSnappedImgPos(const QPointF &rawImgPos,
                                                    Qt::KeyboardModifiers mods,
                                                    int *outSnapIdx,
                                                    QList<int> *outCandidates) const
{
    if (outSnapIdx) *outSnapIdx = -1;
    if (outCandidates) outCandidates->clear();
    const Tool activeT = mDrawing ? mDraftTool : mTool;
    if (!mOsnapEnabled || mods.testFlag(Qt::AltModifier) || !toolUsesOsnap(activeT) || mScene.snapPoints.isEmpty()) {
        return rawImgPos;
    }
    if (mDrawing && mDraftTool == Tool::Polygon && isNearPolygonStart(rawImgPos)) {
        return rawImgPos; // Magnetic polygon-close ring has priority over OSNAP
    }
    const double radiusImg = 13.0 / qMax(0.05, mScale);
    const AiDrawingSnapQueryResult res = mScene.queryNearestSnapPoints(rawImgPos, radiusImg, mOsnapQuery);
    if (res.hasMatch() && res.bestIndex < mScene.snapPoints.size()) {
        if (outSnapIdx) *outSnapIdx = res.bestIndex;
        if (outCandidates) *outCandidates = res.candidateIndices;
        return mScene.snapPoints.at(res.bestIndex).pixelPos;
    }
    return rawImgPos;
}

void AiDrawingMarkupCanvas::focusOnAnnotation(int index)
{
    if (mPixmap.isNull() || index < 0 || index >= mItems.size()) return;
    const QRectF vb = mItems.at(index).visualPixelBounds();
    if (vb.isNull()) return;

    const double targetW = qMax(vb.width() * 2.6, 12.0);
    const double targetH = qMax(vb.height() * 2.6, 12.0);
    const double fitScale = qMin(double(width()) / targetW, double(height()) / targetH);
    // Zoom smoothly both in (toward tiny marks) and out (toward large marks), never triggering qBound(min>max)!
    mScale = qBound(0.25, fitScale, 120.0);
    const QPointF centerImg = vb.center();
    mOffset = QPointF(width() * 0.5 - centerImg.x() * mScale,
                      height() * 0.5 - centerImg.y() * mScale);
    mFitMode = false;
    mSelectedIndex = index;
    markFastInteraction();
    update();
    emit zoomChanged(mScale);
    emit viewportChangedImmediate();
}

void AiDrawingMarkupCanvas::clearRuler()
{
    mHasRuler = false;
    mLastMeasureText.clear();
    mLastMeasurement = AiDrawingMeasurement{};
    emit measurementUpdated(QString());
    update();
}

bool AiDrawingMarkupCanvas::setRulerWorldPoints(const QPointF &worldStart, const QPointF &worldEnd)
{
    if (!mScene.valid) return false;
    const double dx = worldEnd.x() - worldStart.x();
    const double dy = worldEnd.y() - worldStart.y();
    const double dist = std::hypot(dx, dy);
    if (dist < 1e-6) return false;

    QPointF pxStart, pxEnd;
    if (!mScene.mapNativeModelPointToPixel(worldStart, pxStart) ||
        !mScene.mapNativeModelPointToPixel(worldEnd, pxEnd)) {
        return false;
    }

    QPointF wDummy;
    QString sp, vpHdl, vpSc;
    mScene.mapPixelPointToNativeWorld(pxStart, wDummy, sp, vpHdl, vpSc);

    constexpr double kRadToDeg = 57.2957795130823208768;
    double ang = std::atan2(dy, dx) * kRadToDeg;
    if (ang < 0.0) ang += 360.0;
    if (ang >= 359.95 || ang < 0.05) ang = 0.0;

    AiDrawingMeasurement meas;
    meas.valid = true;
    meas.startImg = pxStart;
    meas.endImg = pxEnd;
    meas.startWorld = worldStart;
    meas.endWorld = worldEnd;
    meas.distanceWorld = dist;
    meas.dxWorld = dx;
    meas.dyWorld = dy;
    meas.angleDeg = ang;
    meas.space = sp.isEmpty() ? QStringLiteral("M") : sp;
    meas.viewportHandle = vpHdl;
    meas.unitsLabel = mScene.unitsLabel.isEmpty() ? QStringLiteral("мм") : mScene.unitsLabel;

    mHasRuler = true;
    mRulerStartImg = pxStart;
    mRulerEndImg = pxEnd;
    mLastMeasurement = meas;
    mLastMeasureText = meas.formattedSummary();
    mMeasurements.append(meas);
    while (mMeasurements.size() > 50) {
        mMeasurements.removeFirst();
    }

    emit measurementUpdated(mLastMeasureText);
    emit measurementRecorded(meas);
    update();
    return true;
}

void AiDrawingMarkupCanvas::clearMeasurements()
{
    mMeasurements.clear();
    mLastMeasurement = AiDrawingMeasurement{};
    clearRuler();
}

void AiDrawingMarkupCanvas::setDiffOverlay(const AiDrawingDiffOverlay &overlay)
{
    mDiffOverlay = overlay;
    if (mDiffOverlay.valid && mScene.valid) {
        for (auto &z : mDiffOverlay.zones) {
            if (z.worldBounds.isValid() && !z.pixelBounds.isValid()) {
                mScene.mapNativeModelRectToPixel(z.worldBounds, z.pixelBounds);
            }
        }
    }
    update();
}

void AiDrawingMarkupCanvas::clearDiffOverlay()
{
    mDiffOverlay = AiDrawingDiffOverlay{};
    update();
}

void AiDrawingMarkupCanvas::setDiffOverlayVisible(bool visible)
{
    if (mShowDiffOverlay != visible) {
        mShowDiffOverlay = visible;
        update();
    }
}

void AiDrawingMarkupCanvas::setDiffOverlayOpacity(double opacity)
{
    const double clamped = qBound(0.05, opacity, 1.0);
    if (std::abs(mDiffOpacity - clamped) > 1e-4) {
        mDiffOpacity = clamped;
        update();
    }
}

QPointF AiDrawingMarkupCanvas::widgetToImage(const QPointF &wPos) const
{
    return (wPos - mOffset) / qMax(1e-6, mScale);
}

QPointF AiDrawingMarkupCanvas::imageToWidget(const QPointF &iPos) const
{
    return mOffset + iPos * mScale;
}

void AiDrawingMarkupCanvas::setScaleAnchored(double newScale, const QPointF &anchorWidgetPos)
{
    if (mPixmap.isNull()) return;
    newScale = qBound(0.04, newScale, 250.0);
    const QPointF imgPos = widgetToImage(anchorWidgetPos);
    mScale = newScale;
    mOffset = anchorWidgetPos - imgPos * mScale;
    mFitMode = false;
    markFastInteraction();
    update();
    emit zoomChanged(mScale);
    emit viewportChanged();
}

void AiDrawingMarkupCanvas::updateCursorShape()
{
    if (mPanning) {
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (mSpacePanHeld || mTool == Tool::Pan) {
        setCursor(Qt::OpenHandCursor);
        return;
    }
    switch (mTool) {
    case Tool::SmartPick:
        setCursor((mHoveredPickableIdx >= 0 || mHoveredAnnotationIdx >= 0) ? Qt::PointingHandCursor : Qt::CrossCursor);
        break;
    case Tool::RectBox:
    case Tool::Polygon:
    case Tool::FreehandLasso:
    case Tool::CalloutArrow:
    case Tool::MoveVector:
    case Tool::Ruler:
    case Tool::ZoomBox:
        if (mTool == Tool::Polygon && mDrawing && mDraftTool == Tool::Polygon &&
            isNearPolygonStart(mDraftCurrentImg)) {
            setCursor(Qt::PointingHandCursor);
        } else {
            setCursor(Qt::CrossCursor);
        }
        break;
    case Tool::Pan:
        setCursor(Qt::OpenHandCursor);
        break;
    }
}

int AiDrawingMarkupCanvas::hitTestAnnotationAtImagePos(const QPointF &imgPos) const
{
    const double invS = 1.0 / qMax(0.01, mScale);
    const double badgeHitR = qBound(0.05, 18.0 * invS, 42.0);

    // 1. Check numbered badges first (topmost visual handle)
    for (int i = mItems.size() - 1; i >= 0; --i) {
        const QPointF bp = mItems.at(i).badgePixelPos();
        if (std::hypot(imgPos.x() - bp.x(), imgPos.y() - bp.y()) <= badgeHitR) {
            return i;
        }
    }

    // 2. Check annotation outlines / boxes
    const double pad = 7.0 * invS;
    for (int i = mItems.size() - 1; i >= 0; --i) {
        const auto &it = mItems.at(i);
        if ((it.shape == AiDrawingMarkupItem::ShapeKind::FreehandLasso ||
             it.shape == AiDrawingMarkupItem::ShapeKind::Polygon) && it.pixelPolygon.size() >= 3) {
            if (it.pixelPolygon.containsPoint(imgPos, Qt::OddEvenFill)) return i;
        } else if (it.shape == AiDrawingMarkupItem::ShapeKind::RectBox ||
                   it.shape == AiDrawingMarkupItem::ShapeKind::EntityPick) {
            if (it.pixelRect.normalized().adjusted(-pad, -pad, pad, pad).contains(imgPos)) return i;
        } else {
            // Line segment hit test for CalloutArrow / MoveVector
            const QPointF a = it.pixelAnchor;
            const QPointF b = it.pixelTarget;
            const QPointF ab = b - a;
            const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
            double t = 0.0;
            if (len2 > 1e-4) {
                t = qBound(0.0, ((imgPos.x() - a.x()) * ab.x() + (imgPos.y() - a.y()) * ab.y()) / len2, 1.0);
            }
            const QPointF proj = a + ab * t;
            if (std::hypot(imgPos.x() - proj.x(), imgPos.y() - proj.y()) <= pad * 1.4) return i;
        }
    }
    return -1;
}

void AiDrawingMarkupCanvas::updateHoverState(const QPointF &widgetPos)
{
    mLastMouseWidgetPos = widgetPos;
    if (mPixmap.isNull() || !mScene.valid) return;

    const QPointF rawImgPos = widgetToImage(widgetPos);
    int snapIdx = -1;
    QList<int> snapCandidates;
    const QPointF imgPos = resolveSnappedImgPos(rawImgPos, QGuiApplication::keyboardModifiers(), &snapIdx, &snapCandidates);
    const int prevSnap = mActiveSnapIdx;
    mActiveSnapIdx = (!mPanning) ? snapIdx : -1;
    mActiveSnapCandidates = (!mPanning && mActiveSnapIdx >= 0) ? snapCandidates : QList<int>{};

    // Emit live CAD coordinates for bottom status bar
    QPointF worldPt;
    QString spaceTag, vpHandle, vpScale;
    if (mScene.mapPixelPointToNativeWorld(imgPos, worldPt, spaceTag, vpHandle, vpScale)) {
        if (mActiveSnapIdx >= 0 && mActiveSnapIdx < mScene.snapPoints.size()) {
            const auto &snap = mScene.snapPoints.at(mActiveSnapIdx);
            worldPt = snap.worldPos;
            if (!snap.space.isEmpty()) {
                spaceTag = snap.space;
            }
            if (spaceTag == QLatin1String("P")) {
                vpHandle.clear();
                vpScale.clear();
            } else if (!snap.viewportHandle.isEmpty()) {
                vpHandle = snap.viewportHandle;
                vpScale.clear();
                for (const auto &vp : mScene.viewports) {
                    if (vp.handle.compare(vpHandle, Qt::CaseInsensitive) == 0) {
                        vpScale = vp.scaleLabel;
                        break;
                    }
                }
            }
        }
        const QString spDesc = (spaceTag == QLatin1String("P"))
            ? tr("Лист (%1)").arg(mScene.layoutName)
            : (vpHandle.isEmpty()
                   ? tr("Модель")
                   : tr("Модель (ВЭ #%1 · %2)").arg(vpHandle, vpScale));
        const double span = qMax(mScene.worldBounds.width(), mScene.worldBounds.height());
        QString status = tr("X: %1   Y: %2 %3   |   %4")
                             .arg(fmtMeasureVal(worldPt.x(), span),
                                  fmtMeasureVal(worldPt.y(), span),
                                  mScene.unitsLabel,
                                  spDesc);
        if (mActiveSnapIdx >= 0 && mActiveSnapIdx < mScene.snapPoints.size()) {
            status += tr("   |   🧲 %1 (Alt — откл.)").arg(mScene.snapPoints.at(mActiveSnapIdx).kindNameRu());
            if (mActiveSnapCandidates.size() > 1) {
                status += tr(" · кандидатов: %1").arg(mActiveSnapCandidates.size());
            }
        }
        emit cursorWorldChanged(status);
    }

    const int prevAnn = mHoveredAnnotationIdx;
    const int prevPick = mHoveredPickableIdx;

    mHoveredAnnotationIdx = (!mDrawing && !mPanning) ? hitTestAnnotationAtImagePos(rawImgPos) : -1;

    const bool allowEntityHover = mShowEntityHover && !mPanning &&
        (mTool == Tool::SmartPick || mTool == Tool::CalloutArrow || mTool == Tool::MoveVector);
    if (allowEntityHover && (!mDrawing || mDraftTool == Tool::CalloutArrow || mDraftTool == Tool::MoveVector)) {
        const double tolImg = qBound(0.12, 9.0 / qMax(0.05, mScale), 26.0);
        mHoveredPickableIdx = mScene.hitTestPickableAtPixel(rawImgPos, tolImg);
    } else {
        mHoveredPickableIdx = -1;
    }

    if (prevAnn != mHoveredAnnotationIdx || prevPick != mHoveredPickableIdx || prevSnap != mActiveSnapIdx) {
        updateCursorShape();
        update();
    } else if (mHoveredPickableIdx >= 0) {
        // Keep floating HUD tooltip tracking the cursor without redundant cursor-shape churn
        update();
    }
}

void AiDrawingMarkupCanvas::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), mDarkTheme ? QColor(QStringLiteral("#0f172a")) : QColor(QStringLiteral("#e2e8f0")));

    if (mPixmap.isNull()) {
        p.setPen(mDarkTheme ? QColor(QStringLiteral("#cbd5e1")) : QColor(QStringLiteral("#334155")));
        p.drawText(rect().adjusted(32, 32, -32, -32),
                   Qt::AlignCenter | Qt::TextWordWrap,
                   mErrorText.isEmpty() ? tr("Загрузка сцены чертежа…") : mErrorText);
        return;
    }

    // 1. Viewport-clipped fast raster rendering (blits ONLY the visible pixel slice -> 120 FPS even at 250x zoom!)
    const QRectF visImg = visibleImageRect();
    const QRectF fullImgRect(0.0, 0.0, double(mPixmap.width()), double(mPixmap.height()));
    const QRectF visOverview = visImg.intersected(fullImgRect);

    // Gather intersecting cached HD tiles, sorted coarse-to-sharp (Google Maps / CAD pyramid order)
    QList<int> visibleTiles;
    bool fullyCoveredBySingleTile = false;
    if (!mTileCache.isEmpty() && mScale > 1.05) {
        visibleTiles.reserve(mTileCache.size());
        for (int i = 0; i < mTileCache.size(); ++i) {
            const auto &t = mTileCache.at(i);
            if (!t.pixmap.isNull() && t.overviewRect.intersects(visImg)) {
                visibleTiles.append(i);
                if (!fullyCoveredBySingleTile && !visOverview.isEmpty() &&
                    t.overviewRect.contains(visOverview.adjusted(0.25, 0.25, -0.25, -0.25))) {
                    fullyCoveredBySingleTile = true;
                }
            }
        }
        std::sort(visibleTiles.begin(), visibleTiles.end(), [this](int a, int b) {
            const auto &ta = mTileCache.at(a);
            const auto &tb = mTileCache.at(b);
            if (std::abs(ta.pixelsPerOverviewPx - tb.pixelsPerOverviewPx) > 0.05)
                return ta.pixelsPerOverviewPx < tb.pixelsPerOverviewPx;
            return ta.lastUsedSeq < tb.lastUsedSeq;
        });
    }

    const bool allowSmooth = !mFastInteract && !mPanning && !mDrawing;

    // Draw overview sheet border + ONLY the visible clipped sub-rectangle of mPixmap
    if (!visOverview.isEmpty()) {
        p.save();
        if (!fullyCoveredBySingleTile) {
            // Pad source rect by 1px for crisp edge resampling without scaling the entire 3000x2000 sheet!
            const QRectF srcClip = visOverview.adjusted(-1.0, -1.0, 1.0, 1.0).intersected(fullImgRect);
            const QRectF dstClip(imageToWidget(srcClip.topLeft()), imageToWidget(srcClip.bottomRight()));
            p.setRenderHint(QPainter::SmoothPixmapTransform, allowSmooth && mScale < 1.25);
            p.drawPixmap(dstClip, mPixmap, srcClip);
        }
        // Sheet outline frame (only draw visible border when sheet edges are near viewport)
        const QRectF target(mOffset.x(), mOffset.y(), mPixmap.width() * mScale, mPixmap.height() * mScale);
        if (target.width() < 32000.0 && target.height() < 32000.0) {
            p.setPen(QPen(mDarkTheme ? QColor(QStringLiteral("#334155")) : QColor(QStringLiteral("#94a3b8")), 1));
            p.setBrush(Qt::NoBrush);
            p.drawRect(target.adjusted(-1, -1, 0, 0));
        }
        p.restore();
    }

    // Draw ONLY the visible clipped slice of each intersecting cached HD tile directly in screen coordinates
    for (int idx : visibleTiles) {
        const auto &t = mTileCache.at(idx);
        const QRectF interOv = visImg.intersected(t.overviewRect);
        if (interOv.width() <= 1e-4 || interOv.height() <= 1e-4) continue;

        const double kx = double(t.pixmap.width()) / t.overviewRect.width();
        const double ky = double(t.pixmap.height()) / t.overviewRect.height();
        const QRectF tileSrc = QRectF(
            (interOv.left() - t.overviewRect.left()) * kx,
            (interOv.top() - t.overviewRect.top()) * ky,
            interOv.width() * kx,
            interOv.height() * ky).intersected(QRectF(t.pixmap.rect()));
        if (tileSrc.width() <= 1e-3 || tileSrc.height() <= 1e-3) continue;

        const QRectF clippedOv(
            t.overviewRect.left() + tileSrc.left() / kx,
            t.overviewRect.top() + tileSrc.top() / ky,
            tileSrc.width() / kx,
            tileSrc.height() / ky);
        const QRectF tileDst(imageToWidget(clippedOv.topLeft()), imageToWidget(clippedOv.bottomRight()));

        p.save();
        p.setRenderHint(QPainter::SmoothPixmapTransform, allowSmooth && mScale < t.pixelsPerOverviewPx * 1.35);
        p.drawPixmap(tileDst, t.pixmap, tileSrc);
        p.restore();
    }

    // 2. Transform into image coordinates for crisp resolution-independent CAD overlays
    p.save();
    p.translate(mOffset);
    p.scale(mScale, mScale);
    const double invS = 1.0 / qMax(0.01, mScale);

    // Subtle PaperSpace viewport frames when hovering inside PaperSpace
    if (mScene.isPaperSpace && !mScene.viewports.isEmpty()) {
        for (const auto &vp : mScene.viewports) {
            p.setPen(QPen(QColor(37, 99, 235, 90), 1.3 * invS, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawRect(vp.pixelBounds);
        }
    }

    // Visual Diff change zones overlay (CADX04)
    if (mShowDiffOverlay && mDiffOverlay.valid && !mDiffOverlay.zones.isEmpty()) {
        drawDiffOverlay(p);
    }

    // Live hovered CAD entity highlight (cyan glow + dashed box)
    if (mHoveredPickableIdx >= 0 && mHoveredPickableIdx < mScene.pickables.size()) {
        const auto &pk = mScene.pickables.at(mHoveredPickableIdx);
        QRectF r = pk.pixelBounds.normalized();
        if (r.width() < 6.0 * invS) r.adjust(-4.0 * invS, 0, 4.0 * invS, 0);
        if (r.height() < 6.0 * invS) r.adjust(0, -4.0 * invS, 0, 4.0 * invS);
        const QColor hCol = pk.isXref() ? QColor(QStringLiteral("#64748b")) : QColor(QStringLiteral("#06b6d4"));
        QColor hFill = hCol;
        hFill.setAlpha(38);
        p.setPen(QPen(hCol, 2.2 * invS, pk.isXref() ? Qt::DotLine : Qt::SolidLine));
        p.setBrush(hFill);
        p.drawRect(r.adjusted(-2.0 * invS, -2.0 * invS, 2.0 * invS, 2.0 * invS));
    }

    // Existing annotations
    for (int i = 0; i < mItems.size(); ++i) {
        AiDrawingMarkupExporter::paintAnnotation(
            p, mItems.at(i), i + 1, mScene.unitsLabel, invS,
            i == mSelectedIndex, i == mHoveredAnnotationIdx, false);
    }

    // In-progress drag preview
    if (mDrawing) {
        drawActiveDraft(p);
    }

    // Persistent ruler overlay
    if (mHasRuler) {
        drawRulerOverlay(p);
    }

    // Active CAD OSNAP marker (Endpoint □ / Midpoint △ / Center ⊕ / Insert ◇)
    if (mActiveSnapIdx >= 0 && mActiveSnapIdx < mScene.snapPoints.size() && !mPanning) {
        drawSnapMarker(p);
    }

    p.restore();

    // 3. Screen-space overlays: HD sharpness indicator + floating HUD tooltip
    drawHdStatusBadge(p);
    if (mMouseInside && !mPanning && mHoveredPickableIdx >= 0 && mHoveredPickableIdx < mScene.pickables.size()) {
        drawHoverHud(p);
    }
}

void AiDrawingMarkupCanvas::drawHdStatusBadge(QPainter &p)
{
    if (mPixmap.isNull()) return;
    QString text;
    QColor bg, border, fg;
    if (mTileBusy) {
        text = tr("⟳ HD-рендер…");
        bg = QColor(37, 99, 235, 225);
        border = QColor(147, 197, 253);
        fg = Qt::white;
    } else if (!mTileCache.isEmpty() && mScale > 1.20) {
        const QRectF vis = visibleImageRect();
        double bestPpo = 0.0;
        for (const auto &t : mTileCache) {
            if (!t.pixmap.isNull() && t.overviewRect.intersects(vis) && t.pixelsPerOverviewPx > bestPpo) {
                bestPpo = t.pixelsPerOverviewPx;
            }
        }
        if (bestPpo <= 0.0) return;
        text = tr("HD · %1× · кэш: %2").arg(QString::number(bestPpo, 'f', 1)).arg(mTileCache.size());
        bg = mDarkTheme ? QColor(6, 95, 70, 220) : QColor(236, 253, 245, 235);
        border = QColor(16, 185, 129);
        fg = mDarkTheme ? QColor(QStringLiteral("#d1fae5")) : QColor(QStringLiteral("#065f46"));
    } else {
        return;
    }

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    QFont f = font();
    f.setBold(true);
    f.setPointSize(8);
    p.setFont(f);
    const QFontMetrics fm(f);
    const int w = fm.horizontalAdvance(text) + 18;
    const int h = fm.height() + 8;
    const QRect pill(width() - w - 12, 10, w, h);
    p.setPen(QPen(border, 1.2));
    p.setBrush(bg);
    p.drawRoundedRect(pill, 11, 11);
    p.setPen(fg);
    p.drawText(pill, Qt::AlignCenter, text);
    p.restore();
}

void AiDrawingMarkupCanvas::drawActiveDraft(QPainter &p)
{
    const double invS = 1.0 / qMax(0.01, mScale);
    const QColor col = (mDraftTool == Tool::Ruler)
        ? QColor(QStringLiteral("#059669"))
        : (mDraftTool == Tool::ZoomBox
               ? QColor(QStringLiteral("#0284c7"))
               : AiDrawingMarkupItem::categoryColor(mActiveCategory));

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    if (mDraftTool == Tool::ZoomBox) {
        const QRectF r = QRectF(mDraftStartImg, mDraftCurrentImg).normalized();
        QColor fill = col; fill.setAlpha(30);
        p.setPen(QPen(col, 2.2 * invS, Qt::DashLine));
        p.setBrush(fill);
        p.drawRect(r);
    } else if (mDraftTool == Tool::RectBox) {
        const QRectF r = QRectF(mDraftStartImg, mDraftCurrentImg).normalized();
        QColor fill = col; fill.setAlpha(36);
        p.setPen(QPen(col, 2.4 * invS, Qt::DashLine));
        p.setBrush(fill);
        p.drawRect(r);

        // Live CAD dimension & enclosed entity count pill (uses cached O(N) count, zero sorting in paintEvent!)
        QRectF wBox; QString sp, vpH, vpSc;
        if (mScene.mapPixelRectToNativeWorld(r, wBox, sp, vpH, vpSc) && (r.width() * mScale > 10.0 || r.height() * mScale > 10.0)) {
            const int cnt = mDraftRectEntityCount;
            const double span = qMax(wBox.width(), wBox.height());
            const QString info = QStringLiteral("%1×%2 %3 · объектов: %4")
                                     .arg(fmtMeasureVal(wBox.width(), span),
                                          fmtMeasureVal(wBox.height(), span),
                                          mScene.unitsLabel)
                                     .arg(cnt);
            constexpr double kBasePx = 22.0;
            const double s = (12.0 * invS) / kBasePx;
            p.save();
            p.translate(r.left(), r.bottom() + 6.0 * invS);
            p.scale(s, s);
            QFont f = p.font();
            f.setBold(true);
            f.setPixelSize(int(kBasePx));
            p.setFont(f);
            const QFontMetricsF fm(f);
            const QRectF tr = fm.boundingRect(info);
            const QRectF pill(0.0, 0.0, tr.width() + 24.0, tr.height() + 14.0);
            p.setPen(QPen(col, 2.0));
            p.setBrush(QColor(255, 255, 255, 242));
            p.drawRoundedRect(pill, 6.0, 6.0);
            p.setPen(QColor(QStringLiteral("#0f172a")));
            p.drawText(pill, Qt::AlignCenter, info);
            p.restore();
        }
    } else if (mDraftTool == Tool::Polygon) {
        if (!mDraftPolygonImg.isEmpty()) {
            const bool snapClose = isNearPolygonStart(mDraftCurrentImg);
            const QPointF livePt = snapClose ? mDraftPolygonImg.first() : mDraftCurrentImg;

            // Semi-transparent preview fill of polygon + live vertex
            QPolygonF previewPoly = mDraftPolygonImg;
            if (!snapClose) previewPoly.append(livePt);
            if (previewPoly.size() >= 3) {
                QPainterPath fillPath;
                fillPath.moveTo(previewPoly.first());
                for (int i = 1; i < previewPoly.size(); ++i) fillPath.lineTo(previewPoly.at(i));
                fillPath.closeSubpath();
                QColor fill = col;
                fill.setAlpha(snapClose ? 44 : 26);
                p.setPen(Qt::NoPen);
                p.setBrush(fill);
                p.drawPath(fillPath);
            }

            // Solid placed edges
            if (mDraftPolygonImg.size() >= 2) {
                p.setPen(QPen(col, 2.5 * invS, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                for (int i = 1; i < mDraftPolygonImg.size(); ++i) {
                    p.drawLine(mDraftPolygonImg.at(i - 1), mDraftPolygonImg.at(i));
                }
            }

            // Live rubber-band edge from last placed vertex to cursor (or vertex #0 when snapping)
            p.setPen(QPen(snapClose ? QColor(QStringLiteral("#10b981")) : col,
                          2.2 * invS, Qt::DashLine, Qt::RoundCap));
            p.drawLine(mDraftPolygonImg.last(), livePt);

            // Subtle closing preview edge back to vertex #0 when >= 2 vertices already placed
            if (!snapClose && mDraftPolygonImg.size() >= 2) {
                QColor closeCol = col;
                closeCol.setAlpha(125);
                p.setPen(QPen(closeCol, 1.5 * invS, Qt::DotLine, Qt::RoundCap));
                p.drawLine(livePt, mDraftPolygonImg.first());
            }

            // Snap-to-close halo on vertex #0 when >= 3 vertices
            if (mDraftPolygonImg.size() >= 3) {
                const QColor ringCol = snapClose ? QColor(QStringLiteral("#10b981")) : col;
                QColor ringFill = ringCol;
                ringFill.setAlpha(snapClose ? 85 : 30);
                p.setPen(QPen(ringCol, (snapClose ? 2.6 : 1.5) * invS));
                p.setBrush(ringFill);
                const double hr = (snapClose ? 10.5 : 7.5) * invS;
                p.drawEllipse(mDraftPolygonImg.first(), hr, hr);
            }

            // Vertex dots
            const double vr = 4.2 * invS;
            p.setPen(QPen(Qt::white, 1.6 * invS));
            p.setBrush(col);
            for (int i = 0; i < mDraftPolygonImg.size(); ++i) {
                p.drawEllipse(mDraftPolygonImg.at(i), vr, vr);
            }

            // Live segment length + area HUD pill near cursor (O(V), zero entity scan in paintEvent!)
            QPolygonF worldPreview;
            QRectF worldBBox;
            double areaW = 0.0, perimW = 0.0;
            QString sp, vpH, vpSc;
            if (previewPoly.size() >= 2 &&
                mScene.mapPixelPolygonToNativeWorld(previewPoly, worldPreview, worldBBox, areaW, perimW, sp, vpH, vpSc)) {
                const QPointF wPrev = worldPreview.at(worldPreview.size() >= 2 ? (snapClose ? worldPreview.size() - 1 : worldPreview.size() - 2) : 0);
                const QPointF wCur = snapClose ? worldPreview.first() : worldPreview.last();
                const double segLen = std::hypot(wCur.x() - wPrev.x(), wCur.y() - wPrev.y());
                QString info;
                if (snapClose) {
                    const double aRef = qMax(1.0, std::sqrt(qMax(0.0, areaW)));
                    info = tr("✓ Замкнуть (%1 верш. · S≈%2 %3²)")
                               .arg(mDraftPolygonImg.size())
                               .arg(fmtMeasureVal(areaW, aRef), mScene.unitsLabel);
                } else if (previewPoly.size() >= 3) {
                    const double aRef = qMax(1.0, std::sqrt(qMax(0.0, areaW)));
                    info = tr("L=%1 %2 · S≈%3 %2² · верш.: %4 (Enter/2×клик — замкнуть, Backspace — откат)")
                               .arg(fmtMeasureVal(segLen, qMax(segLen, 1.0)),
                                    mScene.unitsLabel,
                                    fmtMeasureVal(areaW, aRef))
                               .arg(mDraftPolygonImg.size());
                } else {
                    info = tr("L=%1 %2 · верш.: %3 (кликните следующие углы контура)")
                               .arg(fmtMeasureVal(segLen, qMax(segLen, 1.0)),
                                    mScene.unitsLabel)
                               .arg(mDraftPolygonImg.size());
                }

                constexpr double kBasePx = 22.0;
                const double s = (11.5 * invS) / kBasePx;
                p.save();
                p.translate(livePt.x() + 14.0 * invS, livePt.y() + 14.0 * invS);
                p.scale(s, s);
                QFont f = p.font();
                f.setBold(true);
                f.setPixelSize(int(kBasePx));
                p.setFont(f);
                const QFontMetricsF fm(f);
                const QRectF trRect = fm.boundingRect(info);
                const QRectF pill(0.0, 0.0, trRect.width() + 24.0, trRect.height() + 14.0);
                p.setPen(QPen(snapClose ? QColor(QStringLiteral("#10b981")) : col, 2.0));
                p.setBrush(QColor(255, 255, 255, 244));
                p.drawRoundedRect(pill, 6.0, 6.0);
                p.setPen(QColor(QStringLiteral("#0f172a")));
                p.drawText(pill, Qt::AlignCenter, info);
                p.restore();
            }
        }
    } else if (mDraftTool == Tool::FreehandLasso) {
        if (mDraftPolygonImg.size() >= 2) {
            QPainterPath path;
            path.moveTo(mDraftPolygonImg.first());
            for (int i = 1; i < mDraftPolygonImg.size(); ++i) path.lineTo(mDraftPolygonImg.at(i));
            QColor fill = col; fill.setAlpha(30);
            p.setPen(QPen(col, 2.4 * invS, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(fill);
            p.drawPath(path);
        }
    } else if (mDraftTool == Tool::CalloutArrow) {
        p.setPen(QPen(col, 2.4 * invS, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(mDraftCurrentImg, mDraftStartImg);
        p.setBrush(col);
        p.drawEllipse(mDraftStartImg, 5.0 * invS, 5.0 * invS);
    } else if (mDraftTool == Tool::MoveVector) {
        AiDrawingMarkupItem preview;
        preview.shape = AiDrawingMarkupItem::ShapeKind::MoveVector;
        preview.category = AiDrawingMarkupItem::Category::Move;
        preview.pixelAnchor = mDraftStartImg;
        preview.pixelTarget = mDraftCurrentImg;
        // Compute live CAD vector delta in O(1) inside paintEvent (avoid scanning pickables during drag!)
        QPointF w1, w2;
        QString s1, v1, sc1, s2, v2, sc2;
        if (mScene.mapPixelPointToNativeWorld(mDraftStartImg, w1, s1, v1, sc1) &&
            mScene.mapPixelPointToNativeWorld(mDraftCurrentImg, w2, s2, v2, sc2)) {
            if (!v1.isEmpty() && v1 != v2) {
                for (const auto &vp : mScene.viewports) {
                    if (vp.handle == v1) {
                        w2 = vp.mapPaperToModel(mScene.pixelToCanvasWorld(mDraftCurrentImg));
                        break;
                    }
                }
            }
            preview.worldAnchor = w1;
            preview.worldTarget = w2;
            preview.worldDelta = w2 - w1;
        }
        AiDrawingMarkupExporter::paintAnnotation(p, preview, mItems.size() + 1, mScene.unitsLabel, invS, true, false, false);
    } else if (mDraftTool == Tool::Ruler) {
        mRulerStartImg = mDraftStartImg;
        mRulerEndImg = mDraftCurrentImg;
        drawRulerOverlay(p);
    }

    p.restore();
}

void AiDrawingMarkupCanvas::drawRulerOverlay(QPainter &p)
{
    const double invS = 1.0 / qMax(0.01, mScale);
    const QColor col(QStringLiteral("#059669"));
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    // Draw earlier measurement history with subtle dashed lines
    for (const auto &hm : mMeasurements) {
        if (!hm.valid) continue;
        if (mHasRuler &&
            std::hypot(hm.startImg.x() - mRulerStartImg.x(), hm.startImg.y() - mRulerStartImg.y()) < 0.5 &&
            std::hypot(hm.endImg.x() - mRulerEndImg.x(), hm.endImg.y() - mRulerEndImg.y()) < 0.5) {
            continue;
        }
        p.setPen(QPen(QColor(5, 150, 105, 140), 1.5 * invS, Qt::DashLine, Qt::RoundCap));
        p.drawLine(hm.startImg, hm.endImg);
        p.setBrush(QColor(5, 150, 105, 160));
        p.setPen(Qt::NoPen);
        p.drawEllipse(hm.startImg, 3.0 * invS, 3.0 * invS);
        p.drawEllipse(hm.endImg, 3.0 * invS, 3.0 * invS);
    }

    p.setPen(QPen(QColor(255, 255, 255, 220), 4.4 * invS, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(mRulerStartImg, mRulerEndImg);
    p.setPen(QPen(col, 2.2 * invS, Qt::DashDotLine, Qt::RoundCap));
    p.drawLine(mRulerStartImg, mRulerEndImg);
    p.setBrush(col);
    p.setPen(QPen(Qt::white, 1.4 * invS));
    p.drawEllipse(mRulerStartImg, 4.5 * invS, 4.5 * invS);
    p.drawEllipse(mRulerEndImg, 4.5 * invS, 4.5 * invS);

    QString lbl;
    QPointF w1, w2; QString s1, v1, sc1, s2, v2, sc2;
    if (mScene.mapPixelPointToNativeWorld(mRulerStartImg, w1, s1, v1, sc1) &&
        mScene.mapPixelPointToNativeWorld(mRulerEndImg, w2, s2, v2, sc2)) {
        // Keep both points in same viewport if started inside one
        if (!v1.isEmpty() && v1 != v2) {
            for (const auto &vp : mScene.viewports) {
                if (vp.handle == v1) { w2 = vp.mapPaperToModel(mScene.pixelToCanvasWorld(mRulerEndImg)); break; }
            }
        }
        const double dx = w2.x() - w1.x();
        const double dy = w2.y() - w1.y();
        const double dist = std::hypot(dx, dy);
        constexpr double kRadToDeg = 57.2957795130823208768;
        double ang = std::atan2(dy, dx) * kRadToDeg;
        if (ang < 0.0) ang += 360.0;
        if (ang >= 359.95 || ang < 0.05) ang = 0.0;
        AiDrawingMeasurement tmp;
        tmp.valid = true;
        tmp.distanceWorld = dist;
        tmp.dxWorld = dx;
        tmp.dyWorld = dy;
        tmp.angleDeg = ang;
        tmp.unitsLabel = mScene.unitsLabel;
        lbl = tmp.formattedSummary();
    } else if (!mLastMeasureText.isEmpty()) {
        lbl = mLastMeasureText;
    }

    if (!lbl.isEmpty()) {
        const QPointF mid = (mRulerStartImg + mRulerEndImg) * 0.5;
        constexpr double kBasePx = 22.0;
        const double s = (12.0 * invS) / kBasePx;
        p.save();
        p.translate(mid);
        p.scale(s, s);
        QFont f = p.font();
        f.setBold(true);
        f.setPixelSize(int(kBasePx));
        p.setFont(f);
        const QFontMetricsF fm(f);
        const QRectF tr = fm.boundingRect(lbl);
        const QRectF pill(-tr.width() * 0.5 - 12.0, -tr.height() - 18.0, tr.width() + 24.0, tr.height() + 14.0);
        p.setPen(QPen(col, 2.0));
        p.setBrush(QColor(255, 255, 255, 242));
        p.drawRoundedRect(pill, 6.0, 6.0);
        p.setPen(col.darker(135));
        p.drawText(pill, Qt::AlignCenter, lbl);
        p.restore();
    }
    p.restore();
}

void AiDrawingMarkupCanvas::drawDiffOverlay(QPainter &p)
{
    if (!mDiffOverlay.valid || !mShowDiffOverlay) return;
    const double invS = 1.0 / qMax(0.01, mScale);
    const int alphaStroke = qBound(30, int(std::round(mDiffOpacity * 255.0)), 255);
    const int alphaFill = qBound(12, int(std::round(mDiffOpacity * 55.0)), 140);

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    for (const auto &z : mDiffOverlay.zones) {
        if (!z.pixelBounds.isValid()) continue;
        QRectF r = z.pixelBounds.normalized();
        if (r.width() < 10.0 * invS) r.adjust(-5.0 * invS, 0.0, 5.0 * invS, 0.0);
        if (r.height() < 10.0 * invS) r.adjust(0.0, -5.0 * invS, 0.0, 5.0 * invS);

        QColor col(QStringLiteral("#d97706")); // amber for mixed/modified
        if (z.deletedCount > 0 && z.addedCount == 0 && z.modifiedCount == 0) {
            col = QColor(QStringLiteral("#dc2626")); // red for pure delete
        } else if (z.addedCount > 0 && z.deletedCount == 0 && z.modifiedCount == 0) {
            col = QColor(QStringLiteral("#16a34a")); // green for pure add
        }

        QColor stroke = col;
        stroke.setAlpha(alphaStroke);
        QColor fill = col;
        fill.setAlpha(alphaFill);

        p.setPen(QPen(stroke, 2.2 * invS, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(fill);
        p.drawRect(r);

        const QString lbl = QStringLiteral("#Δ%1").arg(z.zoneId);
        constexpr double kBasePx = 20.0;
        const double s = (11.0 * invS) / kBasePx;
        p.save();
        p.translate(r.topLeft() + QPointF(2.0 * invS, -18.0 * invS));
        p.scale(s, s);
        QFont f = p.font();
        f.setBold(true);
        f.setPixelSize(int(kBasePx));
        p.setFont(f);
        const QFontMetricsF fm(f);
        const QRectF tr = fm.boundingRect(lbl);
        const QRectF pill(0.0, 0.0, tr.width() + 18.0, tr.height() + 8.0);
        p.setPen(QPen(stroke, 1.8));
        p.setBrush(QColor(255, 255, 255, qMin(245, alphaStroke + 30)));
        p.drawRoundedRect(pill, 5.0, 5.0);
        p.setPen(col.darker(135));
        p.drawText(pill, Qt::AlignCenter, lbl);
        p.restore();
    }
    p.restore();
}

void AiDrawingMarkupCanvas::drawSnapMarker(QPainter &p)
{
    if (mActiveSnapIdx < 0 || mActiveSnapIdx >= mScene.snapPoints.size()) return;
    const auto &sp = mScene.snapPoints.at(mActiveSnapIdx);
    const double invS = 1.0 / qMax(0.01, mScale);
    const double r = 6.5 * invS;
    const QColor snapCol(QStringLiteral("#10b981"));
    const QPointF pt = sp.pixelPos;

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    // Subtle white backing stroke so marker stays sharp on dark AND light drawing lines
    const QPen haloPen(QColor(255, 255, 255, 230), 4.2 * invS, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    const QPen mainPen(snapCol, 2.2 * invS, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setBrush(Qt::NoBrush);

    auto drawShape = [&](const QPen &pen) {
        p.setPen(pen);
        switch (sp.kind) {
        case AiDrawingSnapPoint::Kind::Endpoint:
            p.drawRect(QRectF(pt.x() - r, pt.y() - r, r * 2.0, r * 2.0));
            break;
        case AiDrawingSnapPoint::Kind::Midpoint: {
            QPolygonF tri;
            tri << QPointF(pt.x(), pt.y() - r * 1.15)
                << QPointF(pt.x() - r * 1.05, pt.y() + r * 0.9)
                << QPointF(pt.x() + r * 1.05, pt.y() + r * 0.9);
            p.drawPolygon(tri);
            break;
        }
        case AiDrawingSnapPoint::Kind::Center:
            p.drawEllipse(pt, r, r);
            p.drawLine(QPointF(pt.x() - r * 0.65, pt.y()), QPointF(pt.x() + r * 0.65, pt.y()));
            p.drawLine(QPointF(pt.x(), pt.y() - r * 0.65), QPointF(pt.x(), pt.y() + r * 0.65));
            break;
        case AiDrawingSnapPoint::Kind::Insert: {
            QPolygonF dia;
            dia << QPointF(pt.x(), pt.y() - r * 1.15)
                << QPointF(pt.x() + r * 1.15, pt.y())
                << QPointF(pt.x(), pt.y() + r * 1.15)
                << QPointF(pt.x() - r * 1.15, pt.y());
            p.drawPolygon(dia);
            break;
        }
        }
    };
    drawShape(haloPen);
    drawShape(mainPen);

    // Compact snap kind pill just above-right of the marker
    constexpr double kBasePx = 20.0;
    const double s = (10.5 * invS) / kBasePx;
    const QString lbl = sp.kindNameRu();
    p.translate(pt.x() + 9.0 * invS, pt.y() - 19.0 * invS);
    p.scale(s, s);
    QFont f = p.font();
    f.setBold(true);
    f.setPixelSize(int(kBasePx));
    p.setFont(f);
    const QFontMetricsF fm(f);
    const QRectF tr = fm.boundingRect(lbl);
    const QRectF pill(0.0, 0.0, tr.width() + 16.0, tr.height() + 8.0);
    p.setPen(QPen(snapCol, 1.8));
    p.setBrush(QColor(236, 253, 245, 242));
    p.drawRoundedRect(pill, 5.0, 5.0);
    p.setPen(QColor(QStringLiteral("#065f46")));
    p.drawText(pill, Qt::AlignCenter, lbl);
    p.restore();
}

void AiDrawingMarkupCanvas::drawHoverHud(QPainter &p)
{
    const auto &pk = mScene.pickables.at(mHoveredPickableIdx);
    const QString tip = pk.detailTooltip(mScene.unitsLabel);
    if (tip.isEmpty()) return;

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    QFont f = font();
    f.setPointSize(8);
    p.setFont(f);
    const QFontMetrics fm(f);
    const QRect textBounds = fm.boundingRect(QRect(0, 0, 380, 120), Qt::TextWordWrap, tip);

    const int padX = 10, padY = 6;
    const int boxW = textBounds.width() + padX * 2;
    const int boxH = textBounds.height() + padY * 2;

    int x = int(mLastMouseWidgetPos.x()) + 16;
    int y = int(mLastMouseWidgetPos.y()) + 18;
    if (x + boxW > width() - 10) x = int(mLastMouseWidgetPos.x()) - boxW - 12;
    if (y + boxH > height() - 10) y = int(mLastMouseWidgetPos.y()) - boxH - 12;
    x = qMax(8, x);
    y = qMax(8, y);

    const QRect box(x, y, boxW, boxH);
    p.setPen(QPen(pk.isXref() ? QColor(QStringLiteral("#64748b")) : QColor(QStringLiteral("#06b6d4")), 1.2));
    p.setBrush(mDarkTheme ? QColor(15, 23, 42, 238) : QColor(255, 255, 255, 244));
    p.drawRoundedRect(box, 6, 6);
    p.setPen(mDarkTheme ? QColor(QStringLiteral("#e2e8f0")) : QColor(QStringLiteral("#0f172a")));
    p.drawText(box.adjusted(padX, padY, -padX, -padY), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, tip);
    p.restore();
}

void AiDrawingMarkupCanvas::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (mFitMode && !mPixmap.isNull()) {
        fitToWindow();
        QTimer::singleShot(0, this, [this]() {
            if (mFitMode && !mPixmap.isNull()) fitToWindow();
        });
    }
}

void AiDrawingMarkupCanvas::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (mFitMode && !mPixmap.isNull()) {
        fitToWindow();
    } else if (!mPixmap.isNull()) {
        emit viewportChanged();
    }
}

void AiDrawingMarkupCanvas::wheelEvent(QWheelEvent *event)
{
    if (mPixmap.isNull()) return;
    const int delta = event->angleDelta().y();
    if (delta == 0) return;
    const double factor = std::pow(1.18, double(delta) / 120.0);
    setScaleAnchored(mScale * factor, event->position());
    event->accept();
}

void AiDrawingMarkupCanvas::mousePressEvent(QMouseEvent *event)
{
    setFocus(Qt::MouseFocusReason);
    if (mPixmap.isNull()) return;

    // Middle-click, Right-click, Space+Left, or Pan tool always pans smoothly!
    if (event->button() == Qt::MiddleButton ||
        event->button() == Qt::RightButton ||
        (event->button() == Qt::LeftButton && (mTool == Tool::Pan || mSpacePanHeld))) {
        mPanning = true;
        mPanLastWidgetPos = event->position();
        updateCursorShape();
        event->accept();
        return;
    }

    if (event->button() != Qt::LeftButton) return;

    const QPointF rawImgPos = widgetToImage(event->position());
    int pressSnapIdx = -1;
    QList<int> pressCandidates;
    const QPointF imgPos = resolveSnappedImgPos(rawImgPos, event->modifiers(), &pressSnapIdx, &pressCandidates);
    mActiveSnapIdx = pressSnapIdx;
    mActiveSnapCandidates = (pressSnapIdx >= 0) ? pressCandidates : QList<int>{};

    // SmartPick mode: click CAD entity, Ctrl+Click multi-pick into selected annotation,
    // click existing annotation, or drag marquee box on empty space!
    if (mTool == Tool::SmartPick) {
        const bool ctrlHeld = event->modifiers().testFlag(Qt::ControlModifier);
        if (ctrlHeld && mSelectedIndex >= 0 && mHoveredPickableIdx >= 0) {
            emit entityToggledInSelected(mHoveredPickableIdx);
            event->accept();
            return;
        }

        const int hitAnn = hitTestAnnotationAtImagePos(imgPos);
        if (hitAnn >= 0 && !ctrlHeld) {
            mSelectedIndex = hitAnn;
            emit annotationSelected(hitAnn);
            update();
            event->accept();
            return;
        }

        const double tolImg = qBound(0.12, 9.0 / qMax(0.05, mScale), 26.0);
        const int hitPick = mScene.hitTestPickableAtPixel(imgPos, tolImg);
        if (hitPick >= 0) {
            AiDrawingMarkupItem item;
            item.shape = AiDrawingMarkupItem::ShapeKind::EntityPick;
            item.category = mActiveCategory;
            item.matchedEntities.append(AiDrawingMatchedEntity{mScene.pickables.at(hitPick), true});
            item.pixelRect = mScene.pickables.at(hitPick).pixelBounds;
            AiDrawingMarkupExporter::resolveCadContext(mScene, item, true);
            emit annotationCreated(item);
            event->accept();
            return;
        }

        // Clicked empty space in SmartPick: start marquee box drag!
        mDrawing = true;
        mDraftTool = Tool::RectBox;
        mDraftStartImg = imgPos;
        mDraftCurrentImg = imgPos;
        mDraftRectEntityCount = 0;
        event->accept();
        return;
    }

    // Click-by-click exact Polygon contour mode (supports pan/zoom between clicks!)
    if (mTool == Tool::Polygon) {
        if (!mDrawing || mDraftTool != Tool::Polygon) {
            mDrawing = true;
            mDraftTool = Tool::Polygon;
            mDraftPolygonImg.clear();
            mDraftPolygonImg.append(imgPos);
            mDraftStartImg = imgPos;
            mDraftCurrentImg = imgPos;
            updateCursorShape();
            update();
            event->accept();
            return;
        }
        if (isNearPolygonStart(imgPos)) {
            commitPolygonDraft();
            event->accept();
            return;
        }
        const double distLastPx = std::hypot((imgPos.x() - mDraftPolygonImg.last().x()) * mScale,
                                             (imgPos.y() - mDraftPolygonImg.last().y()) * mScale);
        if (distLastPx >= 3.0) {
            mDraftPolygonImg.append(imgPos);
        }
        mDraftCurrentImg = imgPos;
        updateCursorShape();
        update();
        event->accept();
        return;
    }

    // All drag-based tools: RectBox, FreehandLasso, CalloutArrow, MoveVector, Ruler
    mDrawing = true;
    mDraftTool = mTool;
    mDraftStartImg = imgPos;
    mDraftCurrentImg = imgPos;
    mDraftRectEntityCount = 0;
    mDraftPolygonImg.clear();
    if (mTool == Tool::FreehandLasso) {
        mDraftPolygonImg.append(imgPos);
    }
    update();
    event->accept();
}

void AiDrawingMarkupCanvas::mouseMoveEvent(QMouseEvent *event)
{
    mMouseInside = true;
    if (mPanning) {
        const QPointF delta = event->position() - mPanLastWidgetPos;
        mPanLastWidgetPos = event->position();
        mOffset += delta;
        mFitMode = false;
        markFastInteraction();
        update();
        emit viewportChanged();
        event->accept();
        return;
    }

    if (mDrawing) {
        const QPointF rawImgPos = widgetToImage(event->position());
        int moveSnapIdx = -1;
        QList<int> moveCandidates;
        const QPointF imgPos = resolveSnappedImgPos(rawImgPos, event->modifiers(), &moveSnapIdx, &moveCandidates);
        mActiveSnapIdx = moveSnapIdx;
        mActiveSnapCandidates = (moveSnapIdx >= 0) ? moveCandidates : QList<int>{};
        mDraftCurrentImg = imgPos;
        if (mDraftTool == Tool::RectBox) {
            mDraftRectEntityCount = mScene.countPickablesInPixelRect(QRectF(mDraftStartImg, mDraftCurrentImg).normalized());
        } else if (mDraftTool == Tool::Polygon) {
            updateHoverState(event->position());
            updateCursorShape();
        } else if (mDraftTool == Tool::FreehandLasso) {
            const double minStep = qBound(0.15, 6.0 / qMax(0.05, mScale), 20.0);
            if (mDraftPolygonImg.isEmpty() ||
                std::hypot(imgPos.x() - mDraftPolygonImg.last().x(),
                           imgPos.y() - mDraftPolygonImg.last().y()) >= minStep) {
                mDraftPolygonImg.append(imgPos);
            }
        }
        if (mDraftTool == Tool::CalloutArrow || mDraftTool == Tool::MoveVector) {
            updateHoverState(event->position());
        }
        update();
        event->accept();
        return;
    }

    updateHoverState(event->position());
}

void AiDrawingMarkupCanvas::mouseReleaseEvent(QMouseEvent *event)
{
    if (mPanning && (event->button() == Qt::MiddleButton ||
                     event->button() == Qt::RightButton ||
                     event->button() == Qt::LeftButton)) {
        mPanning = false;
        markFastInteraction();
        updateCursorShape();
        event->accept();
        return;
    }

    if (mDrawing && event->button() == Qt::LeftButton) {
        if (mDraftTool == Tool::Polygon) {
            event->accept();
            return;
        }
        const QPointF rawImgEnd = widgetToImage(event->position());
        const QPointF imgEnd = resolveSnappedImgPos(rawImgEnd, event->modifiers());
        mDrawing = false;
        finishActiveDraft(imgEnd);
        update();
        event->accept();
    }
}

bool AiDrawingMarkupCanvas::isNearPolygonStart(const QPointF &imgPos) const
{
    if (!mDrawing || mDraftTool != Tool::Polygon || mDraftPolygonImg.size() < 3) return false;
    const QPointF &p0 = mDraftPolygonImg.first();
    const double screenDist = std::hypot((imgPos.x() - p0.x()) * mScale,
                                         (imgPos.y() - p0.y()) * mScale);
    return screenDist <= 14.0;
}

void AiDrawingMarkupCanvas::commitPolygonDraft()
{
    if (!mDrawing || mDraftTool != Tool::Polygon) return;
    const QPolygonF poly = mDraftPolygonImg;
    mDrawing = false;
    mDraftPolygonImg.clear();
    updateCursorShape();
    if (poly.size() < 3) {
        update();
        return;
    }

    AiDrawingMarkupItem item;
    item.shape = AiDrawingMarkupItem::ShapeKind::Polygon;
    item.category = mActiveCategory;
    item.pixelPolygon = poly;
    AiDrawingMarkupExporter::resolveCadContext(mScene, item, false);
    emit annotationCreated(item);
    update();
}

void AiDrawingMarkupCanvas::finishActiveDraft(const QPointF &imgEndPos)
{
    const double dragScreenPx = std::hypot((imgEndPos.x() - mDraftStartImg.x()) * mScale,
                                           (imgEndPos.y() - mDraftStartImg.y()) * mScale);

    if (mDraftTool == Tool::ZoomBox) {
        if (dragScreenPx < 10.0) {
            setScaleAnchored(mScale * 2.2, imageToWidget(mDraftStartImg));
            return;
        }
        zoomToImageRect(QRectF(mDraftStartImg, imgEndPos).normalized());
        return;
    }

    if (mDraftTool == Tool::Ruler) {
        if (dragScreenPx < 4.0) {
            clearRuler();
            return;
        }
        mHasRuler = true;
        mRulerStartImg = mDraftStartImg;
        mRulerEndImg = imgEndPos;

        QPointF w1, w2; QString s1, v1, sc1, s2, v2, sc2;
        if (mScene.mapPixelPointToNativeWorld(mRulerStartImg, w1, s1, v1, sc1) &&
            mScene.mapPixelPointToNativeWorld(mRulerEndImg, w2, s2, v2, sc2)) {
            if (!v1.isEmpty() && v1 != v2) {
                for (const auto &vp : mScene.viewports) {
                    if (vp.handle == v1) { w2 = vp.mapPaperToModel(mScene.pixelToCanvasWorld(mRulerEndImg)); break; }
                }
            }
            const double dx = w2.x() - w1.x();
            const double dy = w2.y() - w1.y();
            const double dist = std::hypot(dx, dy);
            if (dist >= 1e-6) {
                constexpr double kRadToDeg = 57.2957795130823208768;
                double ang = std::atan2(dy, dx) * kRadToDeg;
                if (ang < 0.0) ang += 360.0;
                if (ang >= 359.95 || ang < 0.05) ang = 0.0;

                AiDrawingMeasurement meas;
                meas.valid = true;
                meas.startImg = mRulerStartImg;
                meas.endImg = mRulerEndImg;
                meas.startWorld = w1;
                meas.endWorld = w2;
                meas.distanceWorld = dist;
                meas.dxWorld = dx;
                meas.dyWorld = dy;
                meas.angleDeg = ang;
                meas.space = s1.isEmpty() ? QStringLiteral("M") : s1;
                meas.viewportHandle = v1;
                meas.unitsLabel = mScene.unitsLabel.isEmpty() ? QStringLiteral("мм") : mScene.unitsLabel;

                mLastMeasurement = meas;
                mLastMeasureText = meas.formattedSummary();
                mMeasurements.append(meas);
                while (mMeasurements.size() > 50) {
                    mMeasurements.removeFirst();
                }
                emit measurementUpdated(mLastMeasureText);
                emit measurementRecorded(meas);
            } else {
                mLastMeasureText.clear();
                mLastMeasurement = AiDrawingMeasurement{};
                emit measurementUpdated(QString());
            }
        }
        return;
    }

    AiDrawingMarkupItem item;
    item.category = mActiveCategory;

    if (mDraftTool == Tool::RectBox) {
        if (dragScreenPx < 8.0) {
            // Tiny click in Box mode: deselect current annotation if nothing hit
            if (mTool == Tool::SmartPick) {
                mSelectedIndex = -1;
                emit annotationSelected(-1);
            }
            return;
        }
        item.shape = AiDrawingMarkupItem::ShapeKind::RectBox;
        item.pixelRect = QRectF(mDraftStartImg, imgEndPos).normalized();
    } else if (mDraftTool == Tool::FreehandLasso) {
        if (mDraftPolygonImg.size() < 3 || dragScreenPx < 6.0) {
            mDraftPolygonImg.clear();
            return;
        }
        item.shape = AiDrawingMarkupItem::ShapeKind::FreehandLasso;
        item.pixelPolygon = mDraftPolygonImg;
        mDraftPolygonImg.clear();
    } else if (mDraftTool == Tool::CalloutArrow) {
        item.shape = AiDrawingMarkupItem::ShapeKind::CalloutArrow;
        item.pixelAnchor = mDraftStartImg;
        if (dragScreenPx < 10.0) {
            // Single click: auto-place neat diagonal leader tail up-right!
            const double tail = 48.0 / qMax(0.05, mScale);
            item.pixelTarget = QPointF(mDraftStartImg.x() + tail, mDraftStartImg.y() - tail);
        } else {
            item.pixelTarget = imgEndPos;
        }
    } else if (mDraftTool == Tool::MoveVector) {
        if (dragScreenPx < 8.0) return;
        item.shape = AiDrawingMarkupItem::ShapeKind::MoveVector;
        item.category = AiDrawingMarkupItem::Category::Move;
        item.pixelAnchor = mDraftStartImg;
        item.pixelTarget = imgEndPos;
    } else {
        return;
    }

    AiDrawingMarkupExporter::resolveCadContext(mScene, item, false);
    emit annotationCreated(item);
}

void AiDrawingMarkupCanvas::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || mPixmap.isNull()) return;
    if (mDrawing && mDraftTool == Tool::Polygon) {
        if (mDraftPolygonImg.size() >= 3) {
            commitPolygonDraft();
        }
        event->accept();
        return;
    }
    const QPointF imgPos = widgetToImage(event->position());
    const int hitAnn = hitTestAnnotationAtImagePos(imgPos);
    if (hitAnn >= 0) {
        mSelectedIndex = hitAnn;
        emit annotationSelected(hitAnn);
        emit annotationDoubleClicked(hitAnn);
        update();
        event->accept();
    }
}

void AiDrawingMarkupCanvas::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        mSpacePanHeld = true;
        updateCursorShape();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        if (mDrawing) {
            mDrawing = false;
            mDraftPolygonImg.clear();
            updateCursorShape();
            update();
            event->accept();
            return;
        }
        if (mHasRuler) {
            clearRuler();
            event->accept();
            return;
        }
    }
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
        !event->modifiers().testFlag(Qt::ControlModifier) &&
        mDrawing && mDraftTool == Tool::Polygon && mDraftPolygonImg.size() >= 3) {
        commitPolygonDraft();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Backspace && mDrawing && mDraftTool == Tool::Polygon) {
        if (mDraftPolygonImg.size() > 1) {
            mDraftPolygonImg.removeLast();
        } else {
            mDrawing = false;
            mDraftPolygonImg.clear();
        }
        updateCursorShape();
        update();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void AiDrawingMarkupCanvas::keyReleaseEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        mSpacePanHeld = false;
        updateCursorShape();
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void AiDrawingMarkupCanvas::leaveEvent(QEvent *event)
{
    mMouseInside = false;
    mHoveredPickableIdx = -1;
    mActiveSnapIdx = -1;
    mActiveSnapCandidates.clear();
    update();
    QWidget::leaveEvent(event);
}
