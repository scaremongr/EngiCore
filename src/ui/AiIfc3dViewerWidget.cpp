#include "AiIfc3dViewerWidget.h"

#include "engineering/AiIfc2dSlicer.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

class Ifc3dViewportCanvas final : public QWidget
{
public:
    explicit Ifc3dViewportCanvas(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setMouseTracking(true);
        setMinimumSize(320, 240);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    std::function<void(QPainter &)> onPaint;
    std::function<void(int, int)> onResizeViewport;
    std::function<void(double, double)> onOrbitDelta;
    std::function<void(double, double)> onPanDelta;
    std::function<void(double)> onZoomFactor;
    std::function<void(const QPoint &)> onClickPick;
    std::function<void()> onDoubleClickReset;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        if (onPaint) {
            onPaint(p);
        }
    }

    void resizeEvent(QResizeEvent *e) override
    {
        QWidget::resizeEvent(e);
        if (onResizeViewport) {
            onResizeViewport(width(), height());
        }
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        m_pressPos = e->pos();
        m_lastPos = e->pos();
        m_moved = false;
        if (e->button() == Qt::LeftButton && !(e->modifiers() & Qt::ShiftModifier)) {
            m_mode = DragMode::Orbit;
        } else if (e->button() == Qt::RightButton || e->button() == Qt::MiddleButton ||
                   (e->button() == Qt::LeftButton && (e->modifiers() & Qt::ShiftModifier))) {
            m_mode = DragMode::Pan;
        } else {
            m_mode = DragMode::None;
        }
        e->accept();
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (m_mode == DragMode::None) {
            QWidget::mouseMoveEvent(e);
            return;
        }
        const QPoint delta = e->pos() - m_lastPos;
        if ((e->pos() - m_pressPos).manhattanLength() > 4) {
            m_moved = true;
        }
        m_lastPos = e->pos();
        if (m_mode == DragMode::Orbit && onOrbitDelta) {
            onOrbitDelta(-delta.x() * 0.45, delta.y() * 0.45);
        } else if (m_mode == DragMode::Pan && onPanDelta) {
            onPanDelta(delta.x() / double(std::max(1, width())),
                       delta.y() / double(std::max(1, height())));
        }
        e->accept();
    }

    void mouseReleaseEvent(QMouseEvent *e) override
    {
        const bool shouldPick = (!m_moved && e->button() == Qt::LeftButton);
        m_mode = DragMode::None;
        if (shouldPick && onClickPick) {
            onClickPick(e->pos());
        }
        e->accept();
    }

    void mouseDoubleClickEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && onDoubleClickReset) {
            onDoubleClickReset();
        }
        e->accept();
    }

    void wheelEvent(QWheelEvent *e) override
    {
        const int dy = e->angleDelta().y();
        if (dy != 0 && onZoomFactor) {
            const double steps = dy / 120.0;
            onZoomFactor(std::pow(1.12, steps));
        }
        e->accept();
    }

private:
    enum class DragMode { None, Orbit, Pan };
    DragMode m_mode = DragMode::None;
    QPoint m_pressPos;
    QPoint m_lastPos;
    bool m_moved = false;
};

} // namespace

AiIfc3dViewerWidget::AiIfc3dViewerWidget(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("aiIfc3dViewerWidget"));
    m_opts.widthPx = 800;
    m_opts.heightPx = 560;
    m_opts.camera = AiIfc3dCamera::fromPreset(QStringLiteral("iso_sw"));

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(6, 6, 6, 6);
    rootLayout->setSpacing(6);

    // Top Toolbar
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(4);
    auto makeBtn = [&](const QString &objName, const QString &text) -> QPushButton * {
        auto *btn = new QPushButton(text, this);
        btn->setObjectName(objName);
        btn->setAutoDefault(false);
        return btn;
    };

    m_openBtn = makeBtn(QStringLiteral("aiIfcViewerOpenBtn"), tr("Открыть .ifc…"));
    m_presetIsoBtn = makeBtn(QStringLiteral("aiIfcPresetIsoBtn"), tr("Изометрия"));
    m_isoPresetCombo = new QComboBox(this);
    m_isoPresetCombo->setObjectName(QStringLiteral("aiIfcIsoPresetCombo"));
    m_isoPresetCombo->setToolTip(tr("Выбор ракурса изометрии 3D-модели"));
    m_isoPresetCombo->addItem(tr("Изо ЮЗ"), QStringLiteral("iso_sw"));
    m_isoPresetCombo->addItem(tr("Изо ЮВ"), QStringLiteral("iso_se"));
    m_isoPresetCombo->addItem(tr("Изо СВ"), QStringLiteral("iso_ne"));
    m_isoPresetCombo->addItem(tr("Изо СЗ"), QStringLiteral("iso_nw"));

    m_presetTopBtn = makeBtn(QStringLiteral("aiIfcPresetTopBtn"), tr("План (Top)"));
    m_presetSouthBtn = makeBtn(QStringLiteral("aiIfcPresetSouthBtn"), tr("Юг"));
    m_presetNorthBtn = makeBtn(QStringLiteral("aiIfcPresetNorthBtn"), tr("Север"));
    m_presetWestBtn = makeBtn(QStringLiteral("aiIfcPresetWestBtn"), tr("Запад"));
    m_presetEastBtn = makeBtn(QStringLiteral("aiIfcPresetEastBtn"), tr("Восток"));
    m_resetBtn = makeBtn(QStringLiteral("aiIfcResetCameraBtn"), tr("Сброс"));

    m_storeySelectorCombo = new QComboBox(this);
    m_storeySelectorCombo->setObjectName(QStringLiteral("aiIfcStoreyCombo"));
    m_storeySelectorCombo->setToolTip(tr("Быстрое переключение активного этажа модели"));
    m_storeySelectorCombo->addItem(tr("Все этажи"), QString());

    m_exportPngBtn = makeBtn(QStringLiteral("aiIfcExportPngBtn"), tr("Экспорт PNG…"));
    m_sliceDwgBtn = makeBtn(QStringLiteral("aiIfcSliceDwgBtn"), tr("2D-нарезка DWG…"));

    topBar->addWidget(m_openBtn);
    topBar->addWidget(m_presetIsoBtn);
    topBar->addWidget(m_isoPresetCombo);
    topBar->addWidget(m_presetTopBtn);
    topBar->addWidget(m_presetSouthBtn);
    topBar->addWidget(m_presetNorthBtn);
    topBar->addWidget(m_presetWestBtn);
    topBar->addWidget(m_presetEastBtn);
    topBar->addWidget(m_resetBtn);
    topBar->addWidget(m_storeySelectorCombo);
    topBar->addStretch(1);
    topBar->addWidget(m_exportPngBtn);
    topBar->addWidget(m_sliceDwgBtn);
    rootLayout->addLayout(topBar);

    // Main Splitter: 3D Canvas | Right Inspector Panel
    auto *splitter = new QSplitter(Qt::Horizontal, this);

    auto *canvas = new Ifc3dViewportCanvas(splitter);
    canvas->setObjectName(QStringLiteral("aiIfc3dCanvas"));
    canvas->onPaint = [this](QPainter &p) {
        if (!m_cachedImage.isNull()) {
            p.drawImage(0, 0, m_cachedImage);
        } else {
            p.fillRect(m_canvas->rect(), m_dark ? QColor(20, 26, 36) : QColor(244, 247, 251));
        }
    };
    canvas->onResizeViewport = [this](int w, int h) {
        m_opts.widthPx = qBound(160, w, 4096);
        m_opts.heightPx = qBound(120, h, 4096);
        refreshRender();
    };
    canvas->onOrbitDelta = [this](double dyaw, double dpitch) {
        m_opts.camera.preset = QStringLiteral("custom");
        m_opts.camera.yawDeg += dyaw;
        m_opts.camera.pitchDeg = qBound(-89.0, m_opts.camera.pitchDeg + dpitch, 89.5);
        refreshRender();
    };
    canvas->onPanDelta = [this](double dx, double dy) {
        m_opts.camera.panX = qBound(-1.5, m_opts.camera.panX + dx, 1.5);
        m_opts.camera.panY = qBound(-1.5, m_opts.camera.panY + dy, 1.5);
        refreshRender();
    };
    canvas->onZoomFactor = [this](double factor) {
        m_opts.camera.zoom = qBound(0.15, m_opts.camera.zoom * factor, 20.0);
        refreshRender();
    };
    canvas->onClickPick = [this](const QPoint &pt) {
        pickAtViewportPoint(pt);
    };
    canvas->onDoubleClickReset = [this]() {
        setCameraPreset(QStringLiteral("iso_sw"));
    };
    m_canvas = canvas;
    splitter->addWidget(m_canvas);

    // Right sidebar
    auto *sidePanel = new QWidget(splitter);
    sidePanel->setMinimumWidth(260);
    sidePanel->setMaximumWidth(360);
    auto *sideLayout = new QVBoxLayout(sidePanel);
    sideLayout->setContentsMargins(6, 0, 0, 0);
    sideLayout->setSpacing(6);

    m_storeysBox = new QGroupBox(tr("Этажи и слои"), sidePanel);
    m_storeysBox->setObjectName(QStringLiteral("aiIfcStoreysBox"));
    m_storeysLayout = new QVBoxLayout(m_storeysBox);
    m_storeysLayout->setSpacing(3);
    m_showSpacesCheck = new QCheckBox(tr("Показывать помещения (IfcSpace)"), m_storeysBox);
    m_showSpacesCheck->setObjectName(QStringLiteral("aiIfcShowSpacesCheck"));
    m_showRoofCheck = new QCheckBox(tr("Показывать кровлю (IfcRoof)"), m_storeysBox);
    m_showRoofCheck->setObjectName(QStringLiteral("aiIfcShowRoofCheck"));
    m_showRoofCheck->setChecked(true);
    m_storeysLayout->addWidget(m_showSpacesCheck);
    m_storeysLayout->addWidget(m_showRoofCheck);
    sideLayout->addWidget(m_storeysBox);

    auto *secBox = new QGroupBox(tr("Горизонтальное сечение (Z-Cut)"), sidePanel);
    auto *secLayout = new QVBoxLayout(secBox);
    secLayout->setSpacing(4);
    m_clipZCheck = new QCheckBox(tr("Включить сечение по высоте"), secBox);
    m_clipZCheck->setObjectName(QStringLiteral("aiIfcClipZCheck"));
    m_clipZSlider = new QSlider(Qt::Horizontal, secBox);
    m_clipZSlider->setObjectName(QStringLiteral("aiIfcClipZSlider"));
    m_clipZSlider->setRange(0, 1000);
    m_clipZSlider->setValue(500);
    m_clipZSlider->setEnabled(false);
    m_clipZLabel = new QLabel(tr("Отметка Z: —"), secBox);
    m_clipZLabel->setObjectName(QStringLiteral("aiIfcClipZLabel"));
    secLayout->addWidget(m_clipZCheck);
    secLayout->addWidget(m_clipZSlider);
    secLayout->addWidget(m_clipZLabel);
    sideLayout->addWidget(secBox);

    auto *inspBox = new QGroupBox(tr("Свойства элемента"), sidePanel);
    auto *inspLayout = new QVBoxLayout(inspBox);
    m_inspectorText = new QPlainTextEdit(inspBox);
    m_inspectorText->setObjectName(QStringLiteral("aiIfcInspectorText"));
    m_inspectorText->setReadOnly(true);
    m_inspectorText->setPlainText(tr("Откройте .ifc модель и кликните на элемент в 3D-виде для инспекции свойств."));
    inspLayout->addWidget(m_inspectorText);
    sideLayout->addWidget(inspBox, 1);

    splitter->addWidget(sidePanel);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);
    rootLayout->addWidget(splitter, 1);

    m_statusLabel = new QLabel(tr("Модель не загружена"), this);
    m_statusLabel->setObjectName(QStringLiteral("aiIfcStatusLabel"));
    rootLayout->addWidget(m_statusLabel);

    connect(m_openBtn, &QPushButton::clicked, this, &AiIfc3dViewerWidget::onOpenIfcClicked);
    connect(m_presetIsoBtn, &QPushButton::clicked, this, [this]() { setCameraPreset(QStringLiteral("iso_sw")); });
    connect(m_isoPresetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        const QString preset = m_isoPresetCombo->currentData().toString();
        if (!preset.isEmpty()) {
            setCameraPreset(preset);
        }
    });
    connect(m_presetTopBtn, &QPushButton::clicked, this, [this]() { setCameraPreset(QStringLiteral("top")); });
    connect(m_presetSouthBtn, &QPushButton::clicked, this, [this]() { setCameraPreset(QStringLiteral("south")); });
    connect(m_presetNorthBtn, &QPushButton::clicked, this, [this]() { setCameraPreset(QStringLiteral("north")); });
    connect(m_presetWestBtn, &QPushButton::clicked, this, [this]() { setCameraPreset(QStringLiteral("west")); });
    connect(m_presetEastBtn, &QPushButton::clicked, this, [this]() { setCameraPreset(QStringLiteral("east")); });
    connect(m_resetBtn, &QPushButton::clicked, this, [this]() { setCameraPreset(QStringLiteral("iso_sw")); });
    connect(m_storeySelectorCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        selectStoreySolo(m_storeySelectorCombo->currentData().toString());
    });
    connect(m_exportPngBtn, &QPushButton::clicked, this, &AiIfc3dViewerWidget::onExportPngClicked);
    connect(m_sliceDwgBtn, &QPushButton::clicked, this, &AiIfc3dViewerWidget::onSliceDwgClicked);

    connect(m_showSpacesCheck, &QCheckBox::toggled, this, &AiIfc3dViewerWidget::setShowSpaces);
    connect(m_showRoofCheck, &QCheckBox::toggled, this, &AiIfc3dViewerWidget::setShowRoof);
    connect(m_clipZCheck, &QCheckBox::toggled, this, &AiIfc3dViewerWidget::setClipZEnabled);
    connect(m_clipZSlider, &QSlider::valueChanged, this, &AiIfc3dViewerWidget::onClipZChanged);

    refreshRender();
}

AiIfc3dViewerWidget::~AiIfc3dViewerWidget() = default;

bool AiIfc3dViewerWidget::loadIfcFile(const QString &ifcPath, QString *errOut)
{
    QString err;
    if (!m_scene.loadFromIfcFile(ifcPath, &err)) {
        if (errOut) *errOut = err;
        m_statusLabel->setText(tr("Ошибка загрузки IFC: %1").arg(err));
        return false;
    }

    m_opts.hiddenStoreys.clear();
    m_opts.selectedGlobalId.clear();
    m_opts.clipZEnabled = false;
    if (m_clipZCheck) {
        const QSignalBlocker b(m_clipZCheck);
        m_clipZCheck->setChecked(false);
    }
    if (m_clipZSlider) {
        m_clipZSlider->setEnabled(false);
        const QSignalBlocker b(m_clipZSlider);
        m_clipZSlider->setValue(500);
    }
    if (m_scene.bounds().valid) {
        m_opts.clipZMaxMeters = 0.5 * (m_scene.bounds().min.z + m_scene.bounds().max.z);
    }
    m_opts.camera = AiIfc3dCamera::fromPreset(QStringLiteral("iso_sw"));
    if (m_isoPresetCombo) {
        const int idx = m_isoPresetCombo->findData(QStringLiteral("iso_sw"));
        if (idx >= 0) {
            const QSignalBlocker b(m_isoPresetCombo);
            m_isoPresetCombo->setCurrentIndex(idx);
        }
    }

    rebuildStoreyCheckboxes();
    updateInspectorSummary();
    refreshRender();

    m_statusLabel->setText(tr("IFC (%1) · %2 · Элементов: %3 · Этажей: %4")
                               .arg(m_scene.schema(),
                                    QFileInfo(m_scene.filePath()).fileName())
                               .arg(m_scene.elementCount())
                               .arg(m_scene.storeys().size()));
    emit fileLoaded(m_scene.filePath());
    return true;
}

bool AiIfc3dViewerWidget::isLoaded() const
{
    return m_scene.isValid();
}

QString AiIfc3dViewerWidget::currentFilePath() const
{
    return m_scene.filePath();
}

void AiIfc3dViewerWidget::setCameraPreset(const QString &presetName)
{
    m_opts.camera = AiIfc3dCamera::fromPreset(presetName);
    if (m_isoPresetCombo) {
        const int idx = m_isoPresetCombo->findData(m_opts.camera.preset);
        if (idx >= 0) {
            const QSignalBlocker b(m_isoPresetCombo);
            m_isoPresetCombo->setCurrentIndex(idx);
        }
    }
    refreshRender();
}

void AiIfc3dViewerWidget::setCameraAngles(double yawDeg, double pitchDeg, double zoom)
{
    m_opts.camera.preset = QStringLiteral("custom");
    m_opts.camera.yawDeg = yawDeg;
    m_opts.camera.pitchDeg = qBound(-89.0, pitchDeg, 89.5);
    if (zoom > 0.0) {
        m_opts.camera.zoom = qBound(0.1, zoom, 20.0);
    }
    refreshRender();
}

AiIfc3dCamera AiIfc3dViewerWidget::camera() const
{
    return m_opts.camera;
}

void AiIfc3dViewerWidget::setStoreyVisible(const QString &storeyName, bool visible)
{
    if (visible) m_opts.hiddenStoreys.remove(storeyName);
    else m_opts.hiddenStoreys.insert(storeyName);

    for (QCheckBox *cb : m_storeyChecks) {
        if (cb->property("storeyName").toString() == storeyName) {
            const QSignalBlocker b(cb);
            cb->setChecked(visible);
        }
    }
    syncStoreySelectorCombo();
    refreshRender();
}

bool AiIfc3dViewerWidget::selectStoreySolo(const QString &storeyName)
{
    const QString target = storeyName.trimmed();
    const auto storeys = m_scene.storeys();
    if (target.isEmpty()) {
        m_opts.hiddenStoreys.clear();
        for (QCheckBox *cb : m_storeyChecks) {
            const QSignalBlocker b(cb);
            cb->setChecked(true);
        }
        syncStoreySelectorCombo();
        refreshRender();
        return true;
    }

    QString matchedStorey;
    for (const auto &st : storeys) {
        if (st.first == target) {
            matchedStorey = st.first;
            break;
        }
    }
    if (matchedStorey.isEmpty()) {
        for (const auto &st : storeys) {
            if (st.first.compare(target, Qt::CaseInsensitive) == 0) {
                matchedStorey = st.first;
                break;
            }
        }
    }
    if (matchedStorey.isEmpty()) {
        return false;
    }

    m_opts.hiddenStoreys.clear();
    for (const auto &st : storeys) {
        if (st.first != matchedStorey) {
            m_opts.hiddenStoreys.insert(st.first);
        }
    }
    for (QCheckBox *cb : m_storeyChecks) {
        const QSignalBlocker b(cb);
        cb->setChecked(cb->property("storeyName").toString() == matchedStorey);
    }
    syncStoreySelectorCombo();
    refreshRender();
    return true;
}

QString AiIfc3dViewerWidget::activeSoloStorey() const
{
    const QStringList vis = visibleStoreys();
    if (m_scene.storeys().size() > 1 && vis.size() == 1) {
        return vis.first();
    }
    if (m_storeySelectorCombo) {
        const QString data = m_storeySelectorCombo->currentData().toString().trimmed();
        if (!data.isEmpty() && vis.size() == 1 && vis.first() == data) {
            return data;
        }
    }
    return QString();
}

QStringList AiIfc3dViewerWidget::visibleStoreys() const
{
    QStringList vis;
    for (const auto &st : m_scene.storeys()) {
        if (!m_opts.hiddenStoreys.contains(st.first)) {
            vis.append(st.first);
        }
    }
    return vis;
}

void AiIfc3dViewerWidget::setShowSpaces(bool show)
{
    m_opts.showSpaces = show;
    if (m_showSpacesCheck) {
        const QSignalBlocker b(m_showSpacesCheck);
        m_showSpacesCheck->setChecked(show);
    }
    refreshRender();
}

void AiIfc3dViewerWidget::setShowRoof(bool show)
{
    m_opts.showRoof = show;
    if (m_showRoofCheck) {
        const QSignalBlocker b(m_showRoofCheck);
        m_showRoofCheck->setChecked(show);
    }
    refreshRender();
}

void AiIfc3dViewerWidget::setClipZEnabled(bool enabled)
{
    m_opts.clipZEnabled = enabled;
    if (m_clipZCheck) {
        const QSignalBlocker b(m_clipZCheck);
        m_clipZCheck->setChecked(enabled);
    }
    if (m_clipZSlider) {
        m_clipZSlider->setEnabled(enabled && m_scene.isValid());
    }
    if (enabled && m_scene.bounds().valid && m_opts.clipZMaxMeters > m_scene.bounds().max.z) {
        m_opts.clipZMaxMeters = 0.5 * (m_scene.bounds().min.z + m_scene.bounds().max.z);
    }
    if (m_clipZLabel) {
        m_clipZLabel->setText(enabled
            ? tr("Отметка Z: ≤ %1 м").arg(m_opts.clipZMaxMeters, 0, 'f', 2)
            : tr("Отметка Z: выкл."));
    }
    refreshRender();
}

bool AiIfc3dViewerWidget::isClipZEnabled() const
{
    return m_opts.clipZEnabled;
}

void AiIfc3dViewerWidget::setClipZMaxMeters(double zMeters)
{
    m_opts.clipZMaxMeters = zMeters;
    if (m_clipZSlider) {
        const QSignalBlocker b(m_clipZSlider);
        m_clipZSlider->setValue(clipZToSliderValue(zMeters));
    }
    if (m_clipZLabel) {
        m_clipZLabel->setText(m_opts.clipZEnabled
            ? tr("Отметка Z: ≤ %1 м").arg(zMeters, 0, 'f', 2)
            : tr("Отметка Z: выкл."));
    }
    refreshRender();
}

double AiIfc3dViewerWidget::clipZMaxMeters() const
{
    return m_opts.clipZMaxMeters;
}

AiIfc3dHitResult AiIfc3dViewerWidget::pickAtViewportPoint(const QPoint &viewportPos)
{
    const AiIfc3dHitResult hit = m_scene.hitTest(QPointF(viewportPos), m_opts);
    m_opts.selectedGlobalId = hit.hit ? hit.globalId : QString();
    refreshRender();
    if (hit.hit) {
        updateInspectorFromHit(hit);
        emit elementSelected(hit);
    } else {
        updateInspectorSummary();
    }
    return hit;
}

QString AiIfc3dViewerWidget::selectedGlobalId() const
{
    return m_opts.selectedGlobalId;
}

QImage AiIfc3dViewerWidget::renderedImage() const
{
    return m_cachedImage;
}

bool AiIfc3dViewerWidget::exportCurrentViewPng(const QString &pngPath, QString *errOut) const
{
    if (!m_scene.isValid() || m_cachedImage.isNull()) {
        if (errOut) *errOut = tr("Модель не загружена для экспорта PNG.");
        return false;
    }
    QDir().mkpath(QFileInfo(pngPath).absolutePath());
    if (!m_cachedImage.save(pngPath, "PNG")) {
        if (errOut) *errOut = tr("Не удалось сохранить PNG '%1'.").arg(pngPath);
        return false;
    }
    return true;
}

bool AiIfc3dViewerWidget::exportSlicedDwg(const QString &dwgPath, QString *errOut) const
{
    if (!m_scene.isValid()) {
        if (errOut) *errOut = tr("Модель не загружена для нарезки в DWG.");
        return false;
    }
    AiIfcSliceOptions sliceOpts;
    sliceOpts.views = QStringList{
        QStringLiteral("plan"),
        QStringLiteral("section"),
        QStringLiteral("facade_south"),
        QStringLiteral("facade_north"),
        QStringLiteral("facade_west"),
        QStringLiteral("facade_east")
    };
    AiIfcSliceResult sliceRes;
    if (!AiIfc2dSlicer::sliceIfcToDwg(m_scene.filePath(), dwgPath, sliceOpts, sliceRes, true)) {
        if (errOut) *errOut = sliceRes.error;
        return false;
    }
    return true;
}

void AiIfc3dViewerWidget::applyTheme(bool dark)
{
    m_dark = dark;
    m_opts.darkBackground = dark;
    if (dark) {
        setStyleSheet(QStringLiteral(
            "AiIfc3dViewerWidget { background-color: #0d1117; color: #e2e8f0; }"
            "QGroupBox { color: #e2e8f0; border: 1px solid #30363d; border-radius: 5px; margin-top: 8px; padding-top: 6px; }"
            "QGroupBox::title { subcontrol-origin: margin; left: 8px; padding: 0px 4px; color: #93c5fd; }"
            "QLabel, QCheckBox { color: #e2e8f0; background: transparent; }"
            "QComboBox { background-color: #161b22; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 2px 6px; }"
            "QPushButton { background-color: #21262d; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 3px 8px; }"
            "QPushButton:hover { background-color: #30363d; }"
            "QPlainTextEdit { background-color: #161b22; color: #e2e8f0; border: 1px solid #30363d; border-radius: 4px; }"));
    } else {
        setStyleSheet(QString());
    }
    refreshRender();
}

void AiIfc3dViewerWidget::onOpenIfcClicked()
{
    const QString f = QFileDialog::getOpenFileName(
        this,
        tr("Открыть информационную модель OpenBIM (.ifc)"),
        m_scene.filePath().isEmpty() ? QDir::homePath() : QFileInfo(m_scene.filePath()).absolutePath(),
        tr("IFC Models (*.ifc);;All files (*.*)"));
    if (f.isEmpty()) return;
    QString err;
    if (!loadIfcFile(f, &err)) {
        QMessageBox::warning(this, tr("3D-просмотрщик IFC"), err);
    }
}

void AiIfc3dViewerWidget::onExportPngClicked()
{
    if (!m_scene.isValid()) return;
    const QString base = QFileInfo(m_scene.filePath()).completeBaseName() + QStringLiteral("_3d.png");
    const QString out = QFileDialog::getSaveFileName(
        this, tr("Сохранить 3D-вид в PNG"),
        QFileInfo(m_scene.filePath()).dir().filePath(base),
        tr("PNG Images (*.png)"));
    if (out.isEmpty()) return;
    QString err;
    if (!exportCurrentViewPng(out, &err)) {
        QMessageBox::warning(this, tr("Экспорт PNG"), err);
    } else {
        m_statusLabel->setText(tr("PNG сохранён: %1").arg(QDir::toNativeSeparators(out)));
    }
}

void AiIfc3dViewerWidget::onSliceDwgClicked()
{
    if (!m_scene.isValid()) return;
    const QString base = QFileInfo(m_scene.filePath()).completeBaseName() + QStringLiteral("_slices.dwg");
    const QString out = QFileDialog::getSaveFileName(
        this, tr("Экспорт 2D-нарезки (планы, разрез, фасады) в DWG"),
        QFileInfo(m_scene.filePath()).dir().filePath(base),
        tr("AutoCAD DWG (*.dwg)"));
    if (out.isEmpty()) return;
    QString err;
    if (!exportSlicedDwg(out, &err)) {
        QMessageBox::warning(this, tr("2D-нарезка IFC -> DWG"), err);
    } else {
        m_statusLabel->setText(tr("2D DWG сохранён: %1").arg(QDir::toNativeSeparators(out)));
    }
}

void AiIfc3dViewerWidget::onClipZChanged()
{
    if (!m_clipZSlider) return;
    setClipZMaxMeters(sliderValueToClipZ(m_clipZSlider->value()));
}

void AiIfc3dViewerWidget::rebuildStoreyCheckboxes()
{
    for (QCheckBox *cb : m_storeyChecks) {
        m_storeysLayout->removeWidget(cb);
        delete cb;
    }
    m_storeyChecks.clear();

    if (m_storeySelectorCombo) {
        const QSignalBlocker b(m_storeySelectorCombo);
        m_storeySelectorCombo->clear();
        m_storeySelectorCombo->addItem(tr("Все этажи"), QString());
        for (const auto &st : m_scene.storeys()) {
            m_storeySelectorCombo->addItem(
                QStringLiteral("%1 (%2 м)").arg(st.first).arg(st.second, 0, 'f', 2),
                st.first);
        }
        m_storeySelectorCombo->setCurrentIndex(0);
    }

    for (const auto &st : m_scene.storeys()) {
        auto *cb = new QCheckBox(QStringLiteral("%1 (%2 м)").arg(st.first).arg(st.second, 0, 'f', 2), m_storeysBox);
        cb->setProperty("storeyName", st.first);
        cb->setChecked(true);
        connect(cb, &QCheckBox::toggled, this, [this, name = st.first](bool checked) {
            setStoreyVisible(name, checked);
        });
        m_storeysLayout->insertWidget(m_storeyChecks.size(), cb);
        m_storeyChecks.append(cb);
    }
}

void AiIfc3dViewerWidget::syncStoreySelectorCombo()
{
    if (!m_storeySelectorCombo) return;
    const QSignalBlocker b(m_storeySelectorCombo);
    const QStringList vis = visibleStoreys();
    const int total = m_scene.storeys().size();
    if (total > 0 && vis.size() == total) {
        m_storeySelectorCombo->setCurrentIndex(0);
    } else if (vis.size() == 1) {
        const int idx = m_storeySelectorCombo->findData(vis.first());
        m_storeySelectorCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    } else {
        m_storeySelectorCombo->setCurrentIndex(0);
    }
}

void AiIfc3dViewerWidget::refreshRender()
{
    m_cachedImage = m_scene.render(m_opts, &m_cachedHitPolys);
    if (m_canvas) {
        m_canvas->update();
    }
}

void AiIfc3dViewerWidget::updateInspectorFromHit(const AiIfc3dHitResult &hit)
{
    if (!m_inspectorText) return;
    QStringList lines;
    lines << QStringLiteral("Класс IFC: %1").arg(hit.ifcClass);
    lines << QStringLiteral("Имя: %1").arg(hit.name);
    lines << QStringLiteral("GlobalId: %1").arg(hit.globalId);
    lines << QStringLiteral("Этаж: %1").arg(hit.storey.isEmpty() ? QStringLiteral("—") : hit.storey);
    if (hit.worldBounds.valid) {
        lines << QStringLiteral("Габариты (м): %1 × %2 × %3")
                     .arg(hit.worldBounds.max.x - hit.worldBounds.min.x, 0, 'f', 2)
                     .arg(hit.worldBounds.max.y - hit.worldBounds.min.y, 0, 'f', 2)
                     .arg(hit.worldBounds.max.z - hit.worldBounds.min.z, 0, 'f', 2);
        lines << QStringLiteral("Z отм. (м): [%1 .. %2]")
                     .arg(hit.worldBounds.min.z, 0, 'f', 2)
                     .arg(hit.worldBounds.max.z, 0, 'f', 2);
    }
    if (!hit.properties.isEmpty()) {
        lines << QStringLiteral("\nСвойства (PropertySets):");
        for (auto it = hit.properties.cbegin(); it != hit.properties.cend(); ++it) {
            lines << QStringLiteral("  • %1: %2").arg(it.key(), it.value());
        }
    }
    m_inspectorText->setPlainText(lines.join(QLatin1Char('\n')));
}

void AiIfc3dViewerWidget::updateInspectorSummary()
{
    if (!m_inspectorText) return;
    if (!m_scene.isValid()) {
        m_inspectorText->setPlainText(tr("Нет загруженной модели."));
        return;
    }
    const AiAabb3d b = m_scene.bounds();
    m_inspectorText->setPlainText(
        QStringLiteral("Модель: %1 (%2)\nЭлементов: %3\nЭтажей: %4\nГабариты (м): %5 × %6 × %7\n\nКликните элемент в 3D-окне.")
            .arg(m_scene.projectName(), m_scene.schema())
            .arg(m_scene.elementCount())
            .arg(m_scene.storeys().size())
            .arg(b.max.x - b.min.x, 0, 'f', 2)
            .arg(b.max.y - b.min.y, 0, 'f', 2)
            .arg(b.max.z - b.min.z, 0, 'f', 2));
}

double AiIfc3dViewerWidget::sliderValueToClipZ(int val) const
{
    if (!m_scene.bounds().valid) return 1.5;
    const double zMin = m_scene.bounds().min.z + 0.05;
    const double zMax = std::max(zMin + 0.5, m_scene.bounds().max.z + 0.2);
    return zMin + (zMax - zMin) * (qBound(0, val, 1000) / 1000.0);
}

int AiIfc3dViewerWidget::clipZToSliderValue(double zMeters) const
{
    if (!m_scene.bounds().valid) return 500;
    const double zMin = m_scene.bounds().min.z + 0.05;
    const double zMax = std::max(zMin + 0.5, m_scene.bounds().max.z + 0.2);
    const double t = (zMeters - zMin) / std::max(1e-3, zMax - zMin);
    return qBound(0, static_cast<int>(std::round(t * 1000.0)), 1000);
}
