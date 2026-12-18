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
class QPlainTextEdit;
class QPushButton;
class QSlider;
class QVBoxLayout;

/// Embedded interactive 3D OpenBIM IFC viewer widget for BIM3D03.
/// Renders via pure-C++20 + Qt6::Gui AiIfc3dScene (no OpenGL/GPU dependency, safe in offscreen CI).
/// Supports mouse orbit (left-drag), pan (right/middle/Shift-drag), wheel zoom, click hit-testing,
/// camera presets, per-storey visibility filtering, horizontal Z section cut, PNG & 2D DWG export.
class AICOREUI_EXPORT AiIfc3dViewerWidget : public QWidget
{
    Q_OBJECT
public:
    explicit AiIfc3dViewerWidget(QWidget *parent = nullptr);
    ~AiIfc3dViewerWidget() override;

    bool loadIfcFile(const QString &ifcPath, QString *errOut = nullptr);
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

    AiIfc3dHitResult pickAtViewportPoint(const QPoint &viewportPos);
    QString selectedGlobalId() const;

    QImage renderedImage() const;
    bool exportCurrentViewPng(const QString &pngPath, QString *errOut = nullptr) const;
    bool exportSlicedDwg(const QString &dwgPath, QString *errOut = nullptr) const;

    void applyTheme(bool dark);

signals:
    void elementSelected(const AiIfc3dHitResult &hit);
    void fileLoaded(const QString &ifcPath);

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

    QPlainTextEdit *m_inspectorText = nullptr;
    QLabel *m_statusLabel = nullptr;
};

#endif // AIIFC3DVIEWERWIDGET_H
