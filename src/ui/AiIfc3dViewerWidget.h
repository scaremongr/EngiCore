#ifndef AIIFC3DVIEWERWIDGET_H
#define AIIFC3DVIEWERWIDGET_H

#include "AiCoreUi_global.h"
#include "engineering/AiIfc3dSceneRenderer.h"

#include <QImage>
#include <QPoint>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSlider;
class QSplitter;
class QTabBar;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;

/// Embedded interactive 3D OpenBIM IFC viewer widget for BIM3D03.
/// Renders via pure-C++20 + Qt6::Gui AiIfc3dScene (no OpenGL/GPU dependency, safe in offscreen CI).
/// Supports mouse orbit (left-drag), pan (right/middle/Shift-drag), wheel zoom, click hit-testing,
/// camera presets, per-storey visibility filtering, X/Y/Z section plane, PNG & 2D DWG export.
/// OBJ, STL and JSON assemblies open in the same view with a component tree instead of storeys.
class AICOREUI_EXPORT AiIfc3dViewerWidget : public QWidget
{
    Q_OBJECT
public:
    explicit AiIfc3dViewerWidget(QWidget *parent = nullptr);
    ~AiIfc3dViewerWidget() override;

    bool loadIfcFile(const QString &ifcPath, QString *errOut = nullptr);
    /// .ifc, .obj, .stl or a JSON assembly. A failed load keeps the model already on screen.
    bool loadModelFile(const QString &filePath, QString *errOut = nullptr);
    /// Re-reads the current file, keeping camera, section plane and hidden parts.
    bool reloadModelFile(QString *errOut = nullptr);
    bool isMeshModel() const;
    const AiIfc3dScene &scene() const { return m_scene; }
    bool isLoaded() const;
    QString currentFilePath() const;

    void setCameraPreset(const QString &presetName);
    void setCameraAngles(double yawDeg, double pitchDeg, double zoom = -1.0);
    AiIfc3dCamera camera() const;

    void setStoreyVisible(const QString &storeyName, bool visible);
    bool selectStoreySolo(const QString &storeyName);
    QString activeSoloStorey() const;
    QStringList visibleStoreys() const;

    void setShowSpaces(bool show);
    void setShowRoof(bool show);

    void setClipZEnabled(bool enabled);
    bool isClipZEnabled() const;
    void setClipZMaxMeters(double zMeters);
    double clipZMaxMeters() const;

    /// Section plane across one axis: "x", "y" or "z".
    void setClipAxis(const QString &axis);
    QString clipAxis() const;
    void setClipEnabled(bool enabled);
    bool isClipEnabled() const;
    void setClipPositionMeters(double meters);
    double clipPositionMeters() const;
    void setClipInverted(bool inverted);
    bool isClipInverted() const;

    /// Components of a mesh model, addressed by globalId.
    QStringList visibleComponents() const;
    void setComponentVisible(const QString &globalId, bool visible);
    bool selectComponentSolo(const QString &globalId);
    void showAllComponents();
    /// "mm", "cm", "m", "in"; empty = auto. Re-reads the current mesh model.
    bool setMeshUnit(const QString &unit, QString *errOut = nullptr);

    /// Dimension between two surface points; clicks pick points while the mode is on.
    void setMeasureMode(bool on);
    bool isMeasureMode() const;
    bool addMeasurePoint(const QPoint &viewportPos);
    QList<AiIfc3dMeasurement> measurements() const;
    void clearMeasurements();

    /// Number of clashes, or -1 when the check could not run (see clashReport().message).
    int runClashCheck();
    const AiIfc3dClashReport &clashReport() const { return m_clashReport; }
    bool focusClash(int index);
    /// Saves a screenshot of the clash and emits sendClashToAgentRequested().
    bool sendClashToAgent(int index);

    /// Narrow layout for a side pane: short toolbar, controls under the picture.
    void setCompactMode(bool compact);

    AiIfc3dHitResult pickAtViewportPoint(const QPoint &viewportPos);
    QString selectedGlobalId() const;

    QImage renderedImage() const;
    bool exportCurrentViewPng(const QString &pngPath, QString *errOut = nullptr) const;
    bool exportSlicedDwg(const QString &dwgPath, QString *errOut = nullptr) const;

    void applyTheme(bool dark);

protected:
    void showEvent(QShowEvent *event) override;

signals:
    void elementSelected(const AiIfc3dHitResult &hit);
    void fileLoaded(const QString &ifcPath);
    void measurementAdded(const AiIfc3dMeasurement &measurement);
    void clashCheckFinished(int clashCount);
    void sendClashToAgentRequested(const QString &summary, const QString &pngPath);

private slots:
    void onOpenIfcClicked();
    void onExportPngClicked();
    void onSliceDwgClicked();
    void onClipZChanged();

private:
    void rebuildStoreyCheckboxes();
    void syncStoreySelectorCombo();
    void refreshRender();
    void updateInspectorFromHit(const AiIfc3dHitResult &hit);
    void updateInspectorSummary();
    double sliderValueToClipZ(int val) const;
    int clipZToSliderValue(double zMeters) const;
    void applyLoadedScene();
    void clipRange(double &lo, double &hi) const;
    void syncClipUi();
    void rebuildComponentTree();
    void syncComponentTree();
    void onComponentItemChanged(QTreeWidgetItem *item);
    void rebuildClashList();
    void updateSendClashButton();
    QString formatDimensions(const AiAabb3d &bounds) const;
    QString clashSummary(const AiIfc3dClash &clash) const;
    void updateStatusLine();
    void updateSidePanel();

    AiIfc3dScene m_scene;
    AiIfc3dRenderOptions m_opts;
    QImage m_cachedImage;
    QList<QPair<QPolygonF, int>> m_cachedHitPolys;
    bool m_dark = false;

    QWidget *m_canvas = nullptr;
    QPushButton *m_openBtn = nullptr;
    QPushButton *m_presetIsoBtn = nullptr;
    QComboBox *m_isoPresetCombo = nullptr;
    QPushButton *m_presetTopBtn = nullptr;
    QPushButton *m_presetSouthBtn = nullptr;
    QPushButton *m_presetNorthBtn = nullptr;
    QPushButton *m_presetWestBtn = nullptr;
    QPushButton *m_presetEastBtn = nullptr;
    QPushButton *m_resetBtn = nullptr;
    QComboBox *m_storeySelectorCombo = nullptr;
    QPushButton *m_exportPngBtn = nullptr;
    QPushButton *m_sliceDwgBtn = nullptr;

    QGroupBox *m_storeysBox = nullptr;
    QVBoxLayout *m_storeysLayout = nullptr;
    QList<QCheckBox *> m_storeyChecks;
    QCheckBox *m_showSpacesCheck = nullptr;
    QCheckBox *m_showRoofCheck = nullptr;

    QCheckBox *m_clipZCheck = nullptr;
    QSlider *m_clipZSlider = nullptr;
    QLabel *m_clipZLabel = nullptr;

    int m_clipAxis = 2;
    QComboBox *m_clipAxisCombo = nullptr;
    QPushButton *m_clipInvertBtn = nullptr;

    QSplitter *m_splitter = nullptr;
    QWidget *m_sidePanel = nullptr;
    QTabBar *m_sideTabs = nullptr; // compact mode shows one group at a time
    QGroupBox *m_sectionBox = nullptr;
    QGroupBox *m_inspectorBox = nullptr;
    bool m_clashChecked = false;
    QGroupBox *m_componentsBox = nullptr;
    QTreeWidget *m_componentTree = nullptr;
    QPushButton *m_componentSoloBtn = nullptr;
    QPushButton *m_componentShowAllBtn = nullptr;
    QComboBox *m_unitCombo = nullptr;

    QPushButton *m_measureBtn = nullptr;
    QPushButton *m_measureClearBtn = nullptr;
    bool m_hasMeasureStart = false;
    AiVec3d m_measureStart;

    QPushButton *m_clashBtn = nullptr;
    QGroupBox *m_clashBox = nullptr;
    QLabel *m_clashSummaryLabel = nullptr;
    QListWidget *m_clashList = nullptr;
    QPushButton *m_clashSendBtn = nullptr;
    AiIfc3dClashReport m_clashReport;
    int m_focusedClash = -1;
    bool m_compact = false;

    QPlainTextEdit *m_inspectorText = nullptr;
    QLabel *m_statusLabel = nullptr;
};

#endif // AIIFC3DVIEWERWIDGET_H
