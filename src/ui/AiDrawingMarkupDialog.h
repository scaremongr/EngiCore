#ifndef AIDRAWINGMARKUPDIALOG_H
#define AIDRAWINGMARKUPDIALOG_H

#include "AiCoreUi_global.h"
#include "AiDrawingMarkupModel.h"

#include <QDialog>
#include <QJsonObject>
#include <QList>
#include <QString>

class AiDrawingMarkupCanvas;
class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QTemporaryDir;
class QTimer;
class QToolButton;

/// Interactive Visual CAD Editing Studio ("Интерактивное редактирование чертежа").
/// Renders a high-resolution DWG/DXF scene with live CAD entity metadata, lets the engineer
/// pick objects, draw boxes / freehand clouds / callout arrows / move vectors with exact ΔX/ΔY,
/// attach comments, and compile a CAD-precision multimodal prompt (annotated PNG + HD zoom crops
/// + exact handles, layers, blocks & world coordinates) for the AI agent.
class AICOREUI_EXPORT AiDrawingMarkupDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AiDrawingMarkupDialog(const AiDrawingScene &initialScene,
                                   const QString &mediaOutputDir,
                                   bool darkTheme = false,
                                   const QJsonObject &extraRenderArgs = QJsonObject(),
                                   QWidget *parent = nullptr);
    ~AiDrawingMarkupDialog() override;

    const AiDrawingMarkupSubmission &submission() const { return mSubmission; }
    const QList<AiDrawingMarkupItem> &annotations() const { return mItems; }
    const AiDrawingScene &scene() const { return mScene; }

    void setOsnapMode(int modeIndex);
    int osnapMode() const;
    void setOsnapSpaceFilter(const QString &spaceCode); // "" (Any), "M", "P"
    QStringList activeDynamicSnapKinds() const;

    void setHiddenLayers(const QStringList &layerNames, bool reloadNow = true);
    QStringList hiddenLayers() const { return mHiddenLayers; }
    QStringList visibleLayers() const;
    bool isolateLayer(const QString &layerName, bool reloadNow = true);
    int setXrefLayersHidden(bool hide, bool reloadNow = true);
    int knownLayerCount() const { return mKnownLayers.size(); }

    QList<AiDrawingMeasurement> measurements() const;
    bool measureWorldSpan(const QPointF &worldStart,
                          const QPointF &worldEnd,
                          AiDrawingMeasurement *outMeasurement = nullptr);
    bool pinLastMeasurementToAgent(const QString &comment = QString(),
                                   AiDrawingMarkupItem::Category cat = AiDrawingMarkupItem::Category::TextDim);

    bool loadDiffAgainstFile(const QString &otherDwgPath, QString *errOut = nullptr);
    void clearDiffOverlay();
    const AiDrawingDiffOverlay &diffOverlay() const { return mDiffOverlay; }
    int convertDiffZonesToAnnotations(const QString &prefix = QString());

    bool pinWorldPointToAgent(const QPointF &worldPt,
                              const QString &comment,
                              AiDrawingMarkupItem::Category cat = AiDrawingMarkupItem::Category::Modify);
    bool pinPickableEntityToAgent(const QString &handleOrIndex,
                                  const QString &comment,
                                  AiDrawingMarkupItem::Category cat = AiDrawingMarkupItem::Category::Modify);
    AiDrawingMarkupSubmission buildSubmissionPreview(bool includeVisionImages = false) const;

    QString sceneMetaText() const;
    bool queryDynamicSnapsAtWorldPoint(const QPointF &worldPt,
                                       double radius,
                                       const QStringList &kinds = {},
                                       AiDrawingDynamicSnapResult *outResult = nullptr,
                                       QString *errOut = nullptr) const;

    /// Convenience factory: renders the interactive scene for a local DWG/DXF or VProject `plot_id`
    /// and executes the studio dialog. Returns true if user submitted edits for the AI agent.
    static bool openForDrawing(const QString &filePath,
                               int plotId,
                               const QString &displayTitle,
                               const QString &initialLayout,
                               const QString &mediaOutputDir,
                               bool darkTheme,
                               QWidget *parent,
                               AiDrawingMarkupSubmission &outSubmission,
                               QString *outError = nullptr);

signals:
    void sceneReloadFinished(bool ok);

protected:
    void keyPressEvent(QKeyEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onLayoutComboChanged(int index);
    void onPlotStyleToggled(bool monochrome);
    void onGridToggled(bool showGrid);
    void onFullExtentsToggled(bool fullExtents);
    void onHoverEntitiesToggled(bool enabled);
    void onOsnapToggled(bool enabled);
    void onOsnapFilterChanged();
    void onLayerMenuAboutToShow();
    void onToolButtonClicked(int toolId);
    void onCategoryButtonClicked(int catId);
    void onUndoClicked();
    void onRedoClicked();
    void onClearAllClicked();

    void onCanvasAnnotationCreated(const AiDrawingMarkupItem &item);
    void onCanvasAnnotationSelected(int index);
    void onCanvasAnnotationDoubleClicked(int index);
    void onCanvasEntityToggledInSelected(int pickableIndex);
    void onCanvasZoomChanged(double scale);
    void onCanvasViewportChanged();
    void onCanvasViewportChangedImmediate();
    void onTileDebounceTimeout();
    void onCanvasMeasurementUpdated(const QString &measureText);

    void onAnnotationsListRowChanged(int row);
    void onSelectedCategoryComboChanged(int index);
    void onSelectedCommentChanged();
    void onEntityCheckItemChanged(QListWidgetItem *item);
    void onDeleteSelectedAnnotation();
    void onInsertMeasurementClicked();
    void onPinMeasurementClicked();
    void onCompareDiffClicked();
    void onPinDiffZonesClicked();
    void onClearDiffClicked();

    void onExportPngClicked();
    void onInsertToChatClicked();
    void onSendToAgentClicked();

private:
    void setupUi();
    void applyTheme();
    void loadSceneIntoUi(const AiDrawingScene &scene, bool resetView);
    void reloadScene(const QString &layoutName, bool monochrome, bool showGrid, bool resetView);
    void setSceneControlsEnabled(bool enabled);
    void pushUndoSnapshot();
    void syncUiFromItems(int selectRow, bool focusComment = false);
    void rebuildAnnotationsList(int selectRow);
    void updateInspectorForSelection();
    void updateActionButtonsState();
    void updateSceneMetaLabel();
    void rebuildLayersMenu();
    void applyOsnapQueryToCanvas();
    void resetTileState();
    void triggerHdTileFetchIfNeeded();
    void finalizeAndAccept(bool sendImmediately);
    bool isTextInputFocused() const;

    AiDrawingScene mScene;
    QString mMediaOutputDir;
    QJsonObject mExtraRenderArgs;
    bool mDarkTheme = false;
    bool mMonochrome = false;
    bool mShowGrid = false;
    bool mFullExtents = false;
    bool mSyncingUi = false;
    int mNextItemId = 1;

    // Dynamic vector HD tile streaming & async scene reload state
    QTimer *mTileDebounceTimer = nullptr;
    quint64 mTileGeneration = 0;
    quint64 mSceneLoadGeneration = 0;
    bool mSceneReloadInFlight = false;
    bool mTileRequestInFlight = false;
    bool mTileRequestPending = false;

    QList<AiDrawingMarkupItem> mItems;
    int mSelectedIndex = -1;
    QList<QList<AiDrawingMarkupItem>> mUndoStack;
    QList<QList<AiDrawingMarkupItem>> mRedoStack;
    AiDrawingMarkupSubmission mSubmission;
    QTemporaryDir *mSceneTempDir = nullptr;

    // Top Row 1: Scene controls
    QLabel *mTitleLabel = nullptr;
    QComboBox *mLayoutCombo = nullptr;
    QToolButton *mMonochromeBtn = nullptr;
    QToolButton *mGridBtn = nullptr;
    QToolButton *mFullExtentsBtn = nullptr;
    QToolButton *mHoverBtn = nullptr;
    QToolButton *mOsnapBtn = nullptr;
    QComboBox *mOsnapModeCombo = nullptr;
    QComboBox *mOsnapSpaceCombo = nullptr;
    QToolButton *mLayersBtn = nullptr;
    QMenu *mLayersMenu = nullptr;
    QToolButton *mCompareDiffBtn = nullptr;
    QToolButton *mPinDiffZonesBtn = nullptr;
    QToolButton *mClearDiffBtn = nullptr;
    AiDrawingDiffOverlay mDiffOverlay;
    QStringList mHiddenLayers;
    QList<AiDrawingLayerInfo> mKnownLayers;
    QLabel *mZoomLabel = nullptr;

    // Top Row 2: Drawing tools & categories
    QButtonGroup *mToolGroup = nullptr;
    QButtonGroup *mCatGroup = nullptr;
    QToolButton *mUndoBtn = nullptr;
    QToolButton *mRedoBtn = nullptr;
    QToolButton *mClearBtn = nullptr;

    // Center: Canvas + CAD status bar
    AiDrawingMarkupCanvas *mCanvas = nullptr;
    QLabel *mCoordsLabel = nullptr;
    QLabel *mSceneMetaLabel = nullptr;
    QPushButton *mInsertMeasureBtn = nullptr;
    QPushButton *mPinMeasureBtn = nullptr;

    // Right panel: Structured annotation list & inspector
    QLabel *mListHeaderLabel = nullptr;
    QListWidget *mAnnList = nullptr;

    QWidget *mInspectorPanel = nullptr;
    QLabel *mInspectorTitleLabel = nullptr;
    QComboBox *mSelectedCatCombo = nullptr;
    QPushButton *mDeleteAnnBtn = nullptr;
    QPlainTextEdit *mCommentEdit = nullptr;
    QLabel *mCadContextLabel = nullptr;
    QLabel *mEntitiesHeaderLabel = nullptr;
    QListWidget *mEntitiesList = nullptr;

    // Bottom submission controls
    QPlainTextEdit *mGeneralNoteEdit = nullptr;
    QCheckBox *mIncludeVisionChk = nullptr;
    QCheckBox *mNormCheckAfterChk = nullptr;
    QPushButton *mSendBtn = nullptr;
    QPushButton *mInsertChatBtn = nullptr;
    QPushButton *mExportPngBtn = nullptr;
};

#endif // AIDRAWINGMARKUPDIALOG_H
