#include "AiIfc3dViewerWidget.h"
#include "AiDialogTheme.h"

#include "engineering/AiIfc2dSlicer.h"

#include <QCheckBox>
#include <QDateTime>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMetaMethod>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QTabBar>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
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
    std::function<void()> onEscape;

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

    void keyPressEvent(QKeyEvent *e) override
    {
        if (e->key() == Qt::Key_Escape && onEscape) {
            onEscape();
            e->accept();
            return;
        }
        QWidget::keyPressEvent(e);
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

    m_openBtn = makeBtn(QStringLiteral("aiIfcViewerOpenBtn"), tr("Открыть модель…"));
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
    {
        const bool dark = AiDialogTheme::isDark(this);
        m_openBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Folder, dark, false, 12));
        m_presetIsoBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Cube, dark, false, 12));
        m_resetBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Refresh, dark, false, 12));
        m_exportPngBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Download, dark, false, 12));
        m_sliceDwgBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Columns, dark, false, 12));
    }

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

    auto *toolBar = new QHBoxLayout();
    toolBar->setSpacing(4);
    m_measureBtn = makeBtn(QStringLiteral("aiIfcMeasureBtn"), tr("📏 Измерить 3D"));
    m_measureBtn->setCheckable(true);
    m_measureBtn->setToolTip(tr("Кликните две точки на поверхности модели. Рядом с вершиной точка притягивается к ней.\n"
                                "Esc сбрасывает начатый размер."));
    m_measureClearBtn = makeBtn(QStringLiteral("aiIfcMeasureClearBtn"), tr("Стереть размеры"));
    m_measureClearBtn->setEnabled(false);
    m_clashBtn = makeBtn(QStringLiteral("aiIfcClashBtn"), tr("⚡ Проверить 3D-коллизии"));
    m_unitCombo = new QComboBox(this);
    m_unitCombo->setObjectName(QStringLiteral("aiIfcMeshUnitCombo"));
    m_unitCombo->setToolTip(tr("Единицы файла. OBJ и STL их не хранят: «Авто» берёт единицы из комментария OBJ, иначе миллиметры."));
    m_unitCombo->addItem(tr("Единицы: авто"), QString());
    m_unitCombo->addItem(tr("мм"), QStringLiteral("mm"));
    m_unitCombo->addItem(tr("см"), QStringLiteral("cm"));
    m_unitCombo->addItem(tr("м"), QStringLiteral("m"));
    m_unitCombo->addItem(tr("дюймы"), QStringLiteral("in"));
    m_unitCombo->hide();
    toolBar->addWidget(m_measureBtn);
    toolBar->addWidget(m_measureClearBtn);
    toolBar->addWidget(m_clashBtn);
    toolBar->addWidget(m_unitCombo);
    toolBar->addStretch(1);
    rootLayout->addLayout(toolBar);

    // Main Splitter: 3D Canvas | Right Inspector Panel
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter = splitter;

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
        if (m_measureBtn->isChecked()) addMeasurePoint(pt);
        else pickAtViewportPoint(pt);
    };
    canvas->onEscape = [this]() {
        m_hasMeasureStart = false;
        m_opts.markers.clear();
        refreshRender();
        updateStatusLine();
    };
    canvas->onDoubleClickReset = [this]() {
        if (m_measureBtn->isChecked()) return; // two quick picks are not a camera reset
        setCameraPreset(QStringLiteral("iso_sw"));
    };
    m_canvas = canvas;
    splitter->addWidget(m_canvas);

    // Right sidebar
    auto *sidePanel = new QWidget(splitter);
    m_sidePanel = sidePanel;
    sidePanel->setMinimumWidth(260);
    sidePanel->setMaximumWidth(360);
    auto *sideLayout = new QVBoxLayout(sidePanel);
    sideLayout->setContentsMargins(6, 0, 0, 0);
    sideLayout->setSpacing(6);

    m_sideTabs = new QTabBar(sidePanel);
    m_sideTabs->setObjectName(QStringLiteral("aiIfcSideTabs"));
    m_sideTabs->setExpanding(false);
    m_sideTabs->setDrawBase(false);
    m_sideTabs->setUsesScrollButtons(true);
    m_sideTabs->addTab(tr("Состав"));
    m_sideTabs->addTab(tr("Сечение"));
    m_sideTabs->addTab(tr("Коллизии"));
    m_sideTabs->addTab(tr("Свойства"));
    m_sideTabs->hide();
    sideLayout->addWidget(m_sideTabs);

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

    m_componentsBox = new QGroupBox(tr("Дерево компонентов / тел"), sidePanel);
    m_componentsBox->setObjectName(QStringLiteral("aiIfcComponentsBox"));
    auto *compLayout = new QVBoxLayout(m_componentsBox);
    compLayout->setSpacing(4);
    m_componentTree = new QTreeWidget(m_componentsBox);
    m_componentTree->setObjectName(QStringLiteral("aiIfcComponentTree"));
    m_componentTree->setHeaderLabels({tr("Компонент"), tr("ΔX × ΔY × ΔZ")});
    m_componentTree->setUniformRowHeights(true);
    m_componentTree->setIndentation(14);
    m_componentTree->header()->setMinimumSectionSize(90);
    m_componentTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_componentTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_componentTree->header()->setStretchLastSection(false);
    compLayout->addWidget(m_componentTree, 1);
    auto *compBtns = new QHBoxLayout();
    m_componentSoloBtn = makeBtn(QStringLiteral("aiIfcComponentSoloBtn"), tr("Solo"));
    m_componentSoloBtn->setToolTip(tr("Показать только выбранный компонент"));
    m_componentShowAllBtn = makeBtn(QStringLiteral("aiIfcComponentShowAllBtn"), tr("Показать все"));
    compBtns->addWidget(m_componentSoloBtn);
    compBtns->addWidget(m_componentShowAllBtn);
    compBtns->addStretch(1);
    compLayout->addLayout(compBtns);
    sideLayout->addWidget(m_componentsBox, 1);

    auto *secBox = new QGroupBox(tr("Плоскость сечения"), sidePanel);
    m_sectionBox = secBox;
    auto *secLayout = new QVBoxLayout(secBox);
    secLayout->setSpacing(4);
    m_clipZCheck = new QCheckBox(tr("Включить сечение"), secBox);
    m_clipZCheck->setObjectName(QStringLiteral("aiIfcClipZCheck"));
    m_clipZSlider = new QSlider(Qt::Horizontal, secBox);
    m_clipZSlider->setObjectName(QStringLiteral("aiIfcClipZSlider"));
    m_clipZSlider->setRange(0, 1000);
    m_clipZSlider->setValue(500);
    m_clipZSlider->setEnabled(false);
    m_clipZLabel = new QLabel(tr("Отметка Z: —"), secBox);
    m_clipZLabel->setObjectName(QStringLiteral("aiIfcClipZLabel"));
    m_clipAxisCombo = new QComboBox(secBox);
    m_clipAxisCombo->setObjectName(QStringLiteral("aiIfcClipAxisCombo"));
    m_clipAxisCombo->addItem(tr("Ось X"), QStringLiteral("x"));
    m_clipAxisCombo->addItem(tr("Ось Y"), QStringLiteral("y"));
    m_clipAxisCombo->addItem(tr("Ось Z"), QStringLiteral("z"));
    m_clipAxisCombo->setCurrentIndex(2);
    m_clipInvertBtn = makeBtn(QStringLiteral("aiIfcClipInvertBtn"), tr("⇄ Другая сторона"));
    m_clipInvertBtn->setCheckable(true);
    m_clipInvertBtn->setToolTip(tr("Показать часть модели по другую сторону плоскости"));
    auto *clipRow = new QHBoxLayout();
    clipRow->addWidget(m_clipAxisCombo);
    clipRow->addWidget(m_clipInvertBtn);
    clipRow->addStretch(1);
    secLayout->addWidget(m_clipZCheck);
    secLayout->addLayout(clipRow);
    secLayout->addWidget(m_clipZSlider);
    secLayout->addWidget(m_clipZLabel);
    sideLayout->addWidget(secBox);

    m_clashBox = new QGroupBox(tr("Коллизии"), sidePanel);
    m_clashBox->setObjectName(QStringLiteral("aiIfcClashBox"));
    auto *clashLayout = new QVBoxLayout(m_clashBox);
    clashLayout->setSpacing(4);
    m_clashSummaryLabel = new QLabel(m_clashBox);
    m_clashSummaryLabel->setObjectName(QStringLiteral("aiIfcClashSummaryLabel"));
    m_clashSummaryLabel->setWordWrap(true);
    m_clashList = new QListWidget(m_clashBox);
    m_clashList->setObjectName(QStringLiteral("aiIfcClashList"));
    m_clashSendBtn = makeBtn(QStringLiteral("aiIfcClashSendBtn"), tr("💬 Отправить коллизию ИИ"));
    clashLayout->addWidget(m_clashSummaryLabel);
    clashLayout->addWidget(m_clashList, 1);
    clashLayout->addWidget(m_clashSendBtn);
    sideLayout->addWidget(m_clashBox, 1);

    auto *inspBox = new QGroupBox(tr("Свойства элемента"), sidePanel);
    m_inspectorBox = inspBox;
    auto *inspLayout = new QVBoxLayout(inspBox);
    m_inspectorText = new QPlainTextEdit(inspBox);
    m_inspectorText->setObjectName(QStringLiteral("aiIfcInspectorText"));
    m_inspectorText->setReadOnly(true);
    m_inspectorText->setPlainText(tr("Откройте 3D-модель и кликните на элемент в 3D-виде для инспекции свойств."));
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
    connect(m_clipZCheck, &QCheckBox::toggled, this, &AiIfc3dViewerWidget::setClipEnabled);
    connect(m_clipAxisCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        setClipAxis(m_clipAxisCombo->currentData().toString());
    });
    connect(m_clipInvertBtn, &QPushButton::toggled, this, &AiIfc3dViewerWidget::setClipInverted);
    connect(m_measureBtn, &QPushButton::toggled, this, &AiIfc3dViewerWidget::setMeasureMode);
    connect(m_measureClearBtn, &QPushButton::clicked, this, &AiIfc3dViewerWidget::clearMeasurements);
    connect(m_clashBtn, &QPushButton::clicked, this, &AiIfc3dViewerWidget::runClashCheck);
    connect(m_clashList, &QListWidget::currentRowChanged, this, &AiIfc3dViewerWidget::focusClash);
    connect(m_clashList, &QListWidget::itemClicked, this, [this]() { focusClash(m_clashList->currentRow()); });
    connect(m_clashSendBtn, &QPushButton::clicked, this, [this]() { sendClashToAgent(m_clashList->currentRow()); });
    connect(m_componentTree, &QTreeWidget::itemChanged, this, &AiIfc3dViewerWidget::onComponentItemChanged);
    connect(m_componentTree, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
        const QString id = item ? item->data(0, Qt::UserRole).toString() : QString();
        const int idx = id.isEmpty() ? -1 : m_scene.indexOfGlobalId(id);
        m_componentSoloBtn->setEnabled(idx >= 0);
        if (idx < 0 || id == m_opts.selectedGlobalId) return;
        const AiIfc3dElementSummary &el = m_scene.elements().at(idx);
        AiIfc3dHitResult hit;
        hit.hit = true;
        hit.elementIndex = idx;
        hit.globalId = el.globalId;
        hit.ifcClass = el.ifcClass;
        hit.name = el.name;
        hit.worldBounds = el.worldBounds;
        hit.properties = el.properties;
        m_opts.selectedGlobalId = id;
        refreshRender();
        updateInspectorFromHit(hit);
        emit elementSelected(hit);
    });
    connect(m_componentSoloBtn, &QPushButton::clicked, this, [this]() {
        if (QTreeWidgetItem *item = m_componentTree->currentItem()) {
            selectComponentSolo(item->data(0, Qt::UserRole).toString());
        }
    });
    connect(m_componentShowAllBtn, &QPushButton::clicked, this, &AiIfc3dViewerWidget::showAllComponents);
    connect(m_unitCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        QString err;
        if (!setMeshUnit(m_unitCombo->currentData().toString(), &err) && !err.isEmpty()) {
            m_statusLabel->setText(tr("Ошибка загрузки модели: %1").arg(err));
        }
    });
    connect(m_clipZSlider, &QSlider::valueChanged, this, &AiIfc3dViewerWidget::onClipZChanged);

    connect(m_sideTabs, &QTabBar::currentChanged, this, &AiIfc3dViewerWidget::updateSidePanel);

    updateSidePanel();
    refreshRender();
}

AiIfc3dViewerWidget::~AiIfc3dViewerWidget() = default;

bool AiIfc3dViewerWidget::loadIfcFile(const QString &ifcPath, QString *errOut)
{
    // Callers that only know this entry point may hand over any supported 3D file.
    const QString ext = QFileInfo(ifcPath).suffix().toLower();
    if (ext == QLatin1String("obj") || ext == QLatin1String("stl") || ext == QLatin1String("json") ||
        ext == QLatin1String("step") || ext == QLatin1String("stp")) {
        return loadModelFile(ifcPath, errOut);
    }
    QString err;
    if (!m_scene.loadFromIfcFile(ifcPath, &err)) {
        if (errOut) *errOut = err;
        m_statusLabel->setText(tr("Ошибка загрузки IFC: %1").arg(err));
        return false;
    }
    applyLoadedScene();
    return true;
}

bool AiIfc3dViewerWidget::loadModelFile(const QString &filePath, QString *errOut)
{
    QString err;
    if (!m_scene.loadModelFile(filePath, &err)) {
        if (errOut) *errOut = err;
        m_statusLabel->setText(tr("Ошибка загрузки модели: %1").arg(err));
        return false;
    }
    applyLoadedScene();
    return true;
}

bool AiIfc3dViewerWidget::reloadModelFile(QString *errOut)
{
    const AiIfc3dRenderOptions before = m_opts;
    const int axis = m_clipAxis;
    if (!loadModelFile(m_scene.filePath(), errOut)) return false;

    // Measurements and clashes describe the old geometry and are not carried over.
    m_opts.camera = before.camera;
    m_opts.hiddenStoreys = before.hiddenStoreys;
    m_opts.hiddenElementIds = before.hiddenElementIds;
    m_opts.clipXEnabled = before.clipXEnabled;
    m_opts.clipYEnabled = before.clipYEnabled;
    m_opts.clipZEnabled = before.clipZEnabled;
    m_opts.clipXMaxMeters = before.clipXMaxMeters;
    m_opts.clipYMaxMeters = before.clipYMaxMeters;
    m_opts.clipZMaxMeters = before.clipZMaxMeters;
    m_opts.clipXInverted = before.clipXInverted;
    m_opts.clipYInverted = before.clipYInverted;
    m_opts.clipZInverted = before.clipZInverted;
    m_clipAxis = axis;
    for (QCheckBox *cb : m_storeyChecks) {
        const QSignalBlocker b(cb);
        cb->setChecked(!m_opts.hiddenStoreys.contains(cb->property("storeyName").toString()));
    }
    syncStoreySelectorCombo();
    syncComponentTree();
    syncClipUi();
    refreshRender();
    return true;
}

bool AiIfc3dViewerWidget::isMeshModel() const
{
    return m_scene.isMeshModel();
}

void AiIfc3dViewerWidget::applyLoadedScene()
{
    const bool mesh = m_scene.isMeshModel();
    m_opts.hiddenStoreys.clear();
    m_opts.hiddenElementIds.clear();
    m_opts.highlightElementIds.clear();
    m_opts.selectedGlobalId.clear();
    m_opts.measurements.clear();
    m_opts.markers.clear();
    m_opts.measurementsInMillimetres = mesh;
    m_hasMeasureStart = false;
    m_measureClearBtn->setEnabled(false);
    m_clashReport = AiIfc3dClashReport{};
    m_focusedClash = -1;
    m_clashChecked = false;

    m_opts.clipXEnabled = m_opts.clipYEnabled = m_opts.clipZEnabled = false;
    m_opts.clipXInverted = m_opts.clipYInverted = m_opts.clipZInverted = false;
    m_clipAxis = 2;
    if (m_scene.bounds().valid) {
        const AiAabb3d &b = m_scene.bounds();
        m_opts.clipXMaxMeters = 0.5 * (b.min.x + b.max.x);
        m_opts.clipYMaxMeters = 0.5 * (b.min.y + b.max.y);
        m_opts.clipZMaxMeters = 0.5 * (b.min.z + b.max.z);
    }
    syncClipUi();

    m_opts.camera = AiIfc3dCamera::fromPreset(QStringLiteral("iso_sw"));
    if (m_isoPresetCombo) {
        const int idx = m_isoPresetCombo->findData(QStringLiteral("iso_sw"));
        if (idx >= 0) {
            const QSignalBlocker b(m_isoPresetCombo);
            m_isoPresetCombo->setCurrentIndex(idx);
        }
    }

    updateSidePanel();
    m_unitCombo->setVisible(mesh);
    m_storeySelectorCombo->setVisible(!mesh);
    m_sliceDwgBtn->setVisible(!mesh && !m_compact);
    rebuildStoreyCheckboxes();
    rebuildComponentTree();
    updateInspectorSummary();
    refreshRender();
    updateStatusLine();
    emit fileLoaded(m_scene.filePath());
}

void AiIfc3dViewerWidget::updateStatusLine()
{
    if (!m_scene.isValid()) {
        m_statusLabel->setText(tr("Модель не загружена"));
        return;
    }
    const QString file = QFileInfo(m_scene.filePath()).fileName();
    QString text;
    if (m_scene.isMeshModel()) {
        text = tr("%1 · %2 · Компонентов: %3 · %4 · единицы файла: %5%6")
                   .arg(m_scene.schema(), file)
                   .arg(m_scene.elementCount())
                   .arg(formatDimensions(m_scene.bounds()), m_scene.meshUnit(),
                        m_scene.meshUnitAssumed() ? tr(" (по умолчанию)") : QString());
    } else {
        text = tr("IFC (%1) · %2 · Элементов: %3 · Этажей: %4")
                   .arg(m_scene.schema(), file)
                   .arg(m_scene.elementCount())
                   .arg(m_scene.storeys().size());
    }
    if (!m_scene.warnings().isEmpty()) text += QStringLiteral(" · ⚠ ") + m_scene.warnings().join(QLatin1Char(' '));
    m_statusLabel->setText(text);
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
    if (enabled) {
        setClipAxis(QStringLiteral("z"));
        if (m_scene.bounds().valid && m_opts.clipZMaxMeters > m_scene.bounds().max.z) {
            m_opts.clipZMaxMeters = 0.5 * (m_scene.bounds().min.z + m_scene.bounds().max.z);
        }
    } else if (m_clipAxis != 2) {
        return;
    }
    setClipEnabled(enabled);
}

bool AiIfc3dViewerWidget::isClipZEnabled() const
{
    return m_opts.clipZEnabled;
}

void AiIfc3dViewerWidget::setClipZMaxMeters(double zMeters)
{
    m_opts.clipZMaxMeters = zMeters;
    syncClipUi();
    refreshRender();
}

double AiIfc3dViewerWidget::clipZMaxMeters() const
{
    return m_opts.clipZMaxMeters;
}

void AiIfc3dViewerWidget::setClipAxis(const QString &axis)
{
    const QString key = axis.trimmed().toLower();
    const int next = key == QLatin1String("x") ? 0 : key == QLatin1String("y") ? 1 : key == QLatin1String("z") ? 2 : -1;
    if (next < 0 || next == m_clipAxis) return;
    const bool enabled = isClipEnabled();
    const bool inverted = isClipInverted();
    m_clipAxis = next;
    m_opts.clipXEnabled = enabled && next == 0;
    m_opts.clipYEnabled = enabled && next == 1;
    m_opts.clipZEnabled = enabled && next == 2;
    m_opts.clipXInverted = inverted && next == 0;
    m_opts.clipYInverted = inverted && next == 1;
    m_opts.clipZInverted = inverted && next == 2;
    syncClipUi();
    refreshRender();
}

QString AiIfc3dViewerWidget::clipAxis() const
{
    return m_clipAxis == 0 ? QStringLiteral("x") : m_clipAxis == 1 ? QStringLiteral("y") : QStringLiteral("z");
}

void AiIfc3dViewerWidget::setClipEnabled(bool enabled)
{
    m_opts.clipXEnabled = enabled && m_clipAxis == 0;
    m_opts.clipYEnabled = enabled && m_clipAxis == 1;
    m_opts.clipZEnabled = enabled && m_clipAxis == 2;
    syncClipUi();
    refreshRender();
}

bool AiIfc3dViewerWidget::isClipEnabled() const
{
    return m_opts.clipXEnabled || m_opts.clipYEnabled || m_opts.clipZEnabled;
}

void AiIfc3dViewerWidget::setClipPositionMeters(double meters)
{
    (m_clipAxis == 0 ? m_opts.clipXMaxMeters : m_clipAxis == 1 ? m_opts.clipYMaxMeters : m_opts.clipZMaxMeters) = meters;
    syncClipUi();
    refreshRender();
}

double AiIfc3dViewerWidget::clipPositionMeters() const
{
    return m_clipAxis == 0 ? m_opts.clipXMaxMeters : m_clipAxis == 1 ? m_opts.clipYMaxMeters : m_opts.clipZMaxMeters;
}

void AiIfc3dViewerWidget::setClipInverted(bool inverted)
{
    m_opts.clipXInverted = inverted && m_clipAxis == 0;
    m_opts.clipYInverted = inverted && m_clipAxis == 1;
    m_opts.clipZInverted = inverted && m_clipAxis == 2;
    syncClipUi();
    refreshRender();
}

bool AiIfc3dViewerWidget::isClipInverted() const
{
    return m_opts.clipXInverted || m_opts.clipYInverted || m_opts.clipZInverted;
}

void AiIfc3dViewerWidget::syncClipUi()
{
    const bool enabled = isClipEnabled();
    const QSignalBlocker b1(m_clipZCheck);
    const QSignalBlocker b2(m_clipAxisCombo);
    const QSignalBlocker b3(m_clipInvertBtn);
    const QSignalBlocker b4(m_clipZSlider);
    m_clipZCheck->setChecked(enabled);
    m_clipAxisCombo->setCurrentIndex(m_clipAxis);
    m_clipInvertBtn->setChecked(isClipInverted());
    m_clipZSlider->setEnabled(enabled && m_scene.isValid());
    m_clipZSlider->setValue(clipZToSliderValue(clipPositionMeters()));
    const QString axis = clipAxis().toUpper();
    if (!enabled) {
        m_clipZLabel->setText(tr("Отметка %1: выкл.").arg(axis));
        return;
    }
    const QString sign = isClipInverted() ? QStringLiteral("≥") : QStringLiteral("≤");
    m_clipZLabel->setText(m_scene.isMeshModel()
        ? tr("Отметка %1: %2 %3 мм").arg(axis, sign).arg(clipPositionMeters() * 1000.0, 0, 'f', 1)
        : tr("Отметка %1: %2 %3 м").arg(axis, sign).arg(clipPositionMeters(), 0, 'f', 2));
}

AiIfc3dHitResult AiIfc3dViewerWidget::pickAtViewportPoint(const QPoint &viewportPos)
{
    const AiIfc3dHitResult hit = m_scene.hitTest(QPointF(viewportPos), m_opts);
    m_opts.selectedGlobalId = hit.hit ? hit.globalId : QString();
    refreshRender();
    if (hit.hit) {
        updateInspectorFromHit(hit);
        if (m_scene.isMeshModel()) {
            for (QTreeWidgetItemIterator it(m_componentTree); *it; ++it) {
                if ((*it)->data(0, Qt::UserRole).toString() == hit.globalId) {
                    m_componentTree->setCurrentItem(*it); // already selected: no second elementSelected()
                    break;
                }
            }
        }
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
    if (m_scene.isMeshModel()) {
        if (errOut) *errOut = tr("2D-нарезка в DWG доступна только для IFC-моделей.");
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
    AiDialogTheme::apply(this, dark);
    if (m_openBtn) m_openBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Folder, dark, false, 12));
    if (m_presetIsoBtn) m_presetIsoBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Cube, dark, false, 12));
    if (m_resetBtn) m_resetBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Refresh, dark, false, 12));
    if (m_exportPngBtn) m_exportPngBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Download, dark, false, 12));
    if (m_sliceDwgBtn) m_sliceDwgBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Columns, dark, false, 12));
    refreshRender();
}

void AiIfc3dViewerWidget::onOpenIfcClicked()
{
    const QString f = QFileDialog::getOpenFileName(
        this,
        tr("Открыть 3D-модель"),
        m_scene.filePath().isEmpty() ? QDir::homePath() : QFileInfo(m_scene.filePath()).absolutePath(),
        tr("3D-модели (*.ifc *.step *.stp *.obj *.stl *.json);;IFC (*.ifc);;STEP (*.step *.stp);;Все файлы (*.*)"));
    if (f.isEmpty()) return;
    QString err;
    if (!loadModelFile(f, &err)) {
        QMessageBox::warning(this, tr("3D-просмотрщик"), err);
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
    setClipPositionMeters(sliderValueToClipZ(m_clipZSlider->value()));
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
    const bool mesh = m_scene.isMeshModel();
    if (mesh) {
        lines << QStringLiteral("Компонент: %1").arg(hit.name);
        lines << QStringLiteral("Идентификатор: %1").arg(hit.globalId);
        lines << QStringLiteral("ΔX × ΔY × ΔZ: %1").arg(formatDimensions(hit.worldBounds));
    } else {
        lines << QStringLiteral("Класс IFC: %1").arg(hit.ifcClass);
        lines << QStringLiteral("Имя: %1").arg(hit.name);
        lines << QStringLiteral("GlobalId: %1").arg(hit.globalId);
        lines << QStringLiteral("Этаж: %1").arg(hit.storey.isEmpty() ? QStringLiteral("—") : hit.storey);
    }
    if (hit.worldBounds.valid && !mesh) {
        lines << QStringLiteral("Габариты (м): %1 × %2 × %3")
                     .arg(hit.worldBounds.max.x - hit.worldBounds.min.x, 0, 'f', 2)
                     .arg(hit.worldBounds.max.y - hit.worldBounds.min.y, 0, 'f', 2)
                     .arg(hit.worldBounds.max.z - hit.worldBounds.min.z, 0, 'f', 2);
        lines << QStringLiteral("Z отм. (м): [%1 .. %2]")
                     .arg(hit.worldBounds.min.z, 0, 'f', 2)
                     .arg(hit.worldBounds.max.z, 0, 'f', 2);
    }
    if (!hit.properties.isEmpty()) {
        lines << (mesh ? QStringLiteral("\nСвойства:") : QStringLiteral("\nСвойства (PropertySets):"));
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
    if (m_scene.isMeshModel()) {
        m_inspectorText->setPlainText(
            tr("Модель: %1 (%2)\nКомпонентов: %3\nГабариты: %4\n\nКликните компонент в 3D-окне или в дереве.")
                .arg(m_scene.projectName(), m_scene.schema())
                .arg(m_scene.elementCount())
                .arg(formatDimensions(b)));
        return;
    }
    m_inspectorText->setPlainText(
        QStringLiteral("Модель: %1 (%2)\nЭлементов: %3\nЭтажей: %4\nГабариты (м): %5 × %6 × %7\n\nКликните элемент в 3D-окне.")
            .arg(m_scene.projectName(), m_scene.schema())
            .arg(m_scene.elementCount())
            .arg(m_scene.storeys().size())
            .arg(b.max.x - b.min.x, 0, 'f', 2)
            .arg(b.max.y - b.min.y, 0, 'f', 2)
            .arg(b.max.z - b.min.z, 0, 'f', 2));
}

void AiIfc3dViewerWidget::clipRange(double &lo, double &hi) const
{
    const AiAabb3d &b = m_scene.bounds();
    lo = m_clipAxis == 0 ? b.min.x : m_clipAxis == 1 ? b.min.y : b.min.z;
    hi = m_clipAxis == 0 ? b.max.x : m_clipAxis == 1 ? b.max.y : b.max.z;
    if (!m_scene.isMeshModel() && m_clipAxis == 2) {
        lo += 0.05;
        hi = std::max(lo + 0.5, hi + 0.2);
    }
    if (hi - lo < 1e-6) hi = lo + 1e-6;
}

double AiIfc3dViewerWidget::sliderValueToClipZ(int val) const
{
    if (!m_scene.bounds().valid) return 1.5;
    double lo = 0.0, hi = 0.0;
    clipRange(lo, hi);
    return lo + (hi - lo) * (qBound(0, val, 1000) / 1000.0);
}

int AiIfc3dViewerWidget::clipZToSliderValue(double zMeters) const
{
    if (!m_scene.bounds().valid) return 500;
    double lo = 0.0, hi = 0.0;
    clipRange(lo, hi);
    return static_cast<int>(std::round(qBound(0.0, (zMeters - lo) / (hi - lo), 1.0) * 1000.0));
}

QString AiIfc3dViewerWidget::formatDimensions(const AiAabb3d &b) const
{
    if (!b.valid) return QStringLiteral("—");
    const double dx = b.max.x - b.min.x, dy = b.max.y - b.min.y, dz = b.max.z - b.min.z;
    if (std::max({dx, dy, dz}) >= 10.0) {
        return tr("%1 × %2 × %3 м").arg(dx, 0, 'f', 3).arg(dy, 0, 'f', 3).arg(dz, 0, 'f', 3);
    }
    return tr("%1 × %2 × %3 мм").arg(dx * 1000.0, 0, 'f', 1).arg(dy * 1000.0, 0, 'f', 1).arg(dz * 1000.0, 0, 'f', 1);
}

// ── Components of mesh models ────────────────────────────────────────────────

void AiIfc3dViewerWidget::rebuildComponentTree()
{
    const QSignalBlocker block(m_componentTree);
    m_componentTree->clear();
    m_componentSoloBtn->setEnabled(false);
    if (!m_scene.isMeshModel()) return;
    QHash<QString, QTreeWidgetItem *> parents;
    for (const AiIfc3dElementSummary &el : m_scene.elements()) {
        QTreeWidgetItem *parent = nullptr;
        if (!el.parentName.isEmpty()) {
            parent = parents.value(el.parentName);
            if (!parent) {
                parent = new QTreeWidgetItem(m_componentTree, {el.parentName});
                parent->setFlags(parent->flags() | Qt::ItemIsUserCheckable);
                parents.insert(el.parentName, parent);
            }
        }
        auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(m_componentTree);
        item->setText(0, el.name);
        item->setText(1, formatDimensions(el.worldBounds));
        item->setData(0, Qt::UserRole, el.globalId);
        item->setToolTip(0, QStringLiteral("%1 (%2)").arg(el.name, el.globalId));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    }
    m_componentTree->expandAll();
    syncComponentTree();
}

void AiIfc3dViewerWidget::syncComponentTree()
{
    const QSignalBlocker block(m_componentTree);
    for (int i = 0; i < m_componentTree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *top = m_componentTree->topLevelItem(i);
        const QString id = top->data(0, Qt::UserRole).toString();
        if (!id.isEmpty()) {
            top->setCheckState(0, m_opts.hiddenElementIds.contains(id) ? Qt::Unchecked : Qt::Checked);
            continue;
        }
        int shown = 0;
        for (int k = 0; k < top->childCount(); ++k) {
            const bool hidden = m_opts.hiddenElementIds.contains(top->child(k)->data(0, Qt::UserRole).toString());
            top->child(k)->setCheckState(0, hidden ? Qt::Unchecked : Qt::Checked);
            if (!hidden) ++shown;
        }
        top->setCheckState(0, shown == 0 ? Qt::Unchecked
                                         : shown == top->childCount() ? Qt::Checked : Qt::PartiallyChecked);
    }
}

void AiIfc3dViewerWidget::onComponentItemChanged(QTreeWidgetItem *item)
{
    const bool visible = item->checkState(0) != Qt::Unchecked;
    const QString id = item->data(0, Qt::UserRole).toString();
    if (!id.isEmpty()) {
        setComponentVisible(id, visible);
        return;
    }
    for (int k = 0; k < item->childCount(); ++k) {
        const QString child = item->child(k)->data(0, Qt::UserRole).toString();
        if (visible) m_opts.hiddenElementIds.remove(child);
        else m_opts.hiddenElementIds.insert(child);
    }
    syncComponentTree();
    refreshRender();
}

QStringList AiIfc3dViewerWidget::visibleComponents() const
{
    QStringList ids;
    if (!m_scene.isMeshModel()) return ids;
    for (const AiIfc3dElementSummary &el : m_scene.elements()) {
        if (!m_opts.hiddenElementIds.contains(el.globalId)) ids << el.globalId;
    }
    return ids;
}

void AiIfc3dViewerWidget::setComponentVisible(const QString &globalId, bool visible)
{
    if (m_scene.indexOfGlobalId(globalId) < 0) return;
    if (visible) m_opts.hiddenElementIds.remove(globalId);
    else m_opts.hiddenElementIds.insert(globalId);
    syncComponentTree();
    refreshRender();
}

bool AiIfc3dViewerWidget::selectComponentSolo(const QString &globalId)
{
    const int idx = m_scene.indexOfGlobalId(globalId);
    if (idx < 0) return false;
    m_opts.hiddenElementIds.clear();
    for (const AiIfc3dElementSummary &el : m_scene.elements()) {
        if (el.globalId != globalId) m_opts.hiddenElementIds.insert(el.globalId);
    }
    m_opts.camera = m_scene.cameraFocusedOn(m_scene.elements().at(idx).worldBounds, m_opts.camera);
    syncComponentTree();
    refreshRender();
    return true;
}

void AiIfc3dViewerWidget::showAllComponents()
{
    m_opts.hiddenElementIds.clear();
    if (m_opts.camera.hasTarget) { // back from the solo close-up, same view direction
        m_opts.camera.hasTarget = false;
        m_opts.camera.zoom = 1.0;
        m_opts.camera.panX = m_opts.camera.panY = 0.0;
    }
    syncComponentTree();
    refreshRender();
}

bool AiIfc3dViewerWidget::setMeshUnit(const QString &unit, QString *errOut)
{
    m_scene.setMeshUnitOverride(unit);
    const int idx = m_unitCombo->findData(unit.trimmed().toLower());
    if (idx >= 0) {
        const QSignalBlocker b(m_unitCombo);
        m_unitCombo->setCurrentIndex(idx);
    }
    return m_scene.isMeshModel() ? loadModelFile(m_scene.filePath(), errOut) : false;
}

// ── Measure 3D ───────────────────────────────────────────────────────────────

void AiIfc3dViewerWidget::setMeasureMode(bool on)
{
    {
        const QSignalBlocker b(m_measureBtn);
        m_measureBtn->setChecked(on);
    }
    m_hasMeasureStart = false;
    m_opts.markers.clear();
    m_canvas->setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
    refreshRender();
    if (on) m_statusLabel->setText(tr("Измерение: укажите первую точку на поверхности."));
    else updateStatusLine();
}

bool AiIfc3dViewerWidget::isMeasureMode() const
{
    return m_measureBtn->isChecked();
}

bool AiIfc3dViewerWidget::addMeasurePoint(const QPoint &viewportPos)
{
    const AiIfc3dSurfacePick pick = m_scene.pickSurfacePoint(QPointF(viewportPos), m_opts, 8.0);
    if (!pick.hit) {
        m_statusLabel->setText(tr("Под курсором нет поверхности: укажите точку на модели."));
        return false;
    }
    if (!m_hasMeasureStart) {
        m_hasMeasureStart = true;
        m_measureStart = pick.point;
        m_opts.markers = {pick.point};
        refreshRender();
        m_statusLabel->setText(tr("Измерение: укажите вторую точку."));
        return true;
    }
    AiIfc3dMeasurement m;
    m.a = m_measureStart;
    m.b = pick.point;
    m_hasMeasureStart = false;
    m_opts.markers.clear();
    m_opts.measurements.append(m);
    m_measureClearBtn->setEnabled(true);
    refreshRender();
    m_statusLabel->setText(m.toText(m_opts.measurementsInMillimetres));
    emit measurementAdded(m);
    return true;
}

QList<AiIfc3dMeasurement> AiIfc3dViewerWidget::measurements() const
{
    return m_opts.measurements;
}

void AiIfc3dViewerWidget::clearMeasurements()
{
    m_opts.measurements.clear();
    m_opts.markers.clear();
    m_hasMeasureStart = false;
    m_measureClearBtn->setEnabled(false);
    refreshRender();
    updateStatusLine();
}

// ── Clashes ──────────────────────────────────────────────────────────────────

int AiIfc3dViewerWidget::runClashCheck()
{
    setCursor(Qt::WaitCursor);
    m_clashReport = m_scene.findClashes();
    unsetCursor();
    m_focusedClash = -1;
    m_opts.highlightElementIds.clear();
    for (const AiIfc3dClash &c : std::as_const(m_clashReport.clashes)) {
        m_opts.highlightElementIds << c.globalIdA << c.globalIdB;
    }
    rebuildClashList();
    refreshRender();
    const int n = m_clashReport.ok ? int(m_clashReport.clashes.size()) : -1;
    emit clashCheckFinished(n);
    return n;
}

void AiIfc3dViewerWidget::rebuildClashList()
{
    const QSignalBlocker block(m_clashList);
    m_clashList->clear();
    QString text;
    if (!m_clashReport.ok) {
        text = m_clashReport.message;
    } else {
        text = m_clashReport.clashes.isEmpty()
            ? tr("Пересечений не найдено.")
            : tr("Найдено пересечений: %1.").arg(m_clashReport.clashes.size());
        text += tr("\nПроверено: %1.").arg(m_clashReport.scope);
        if (m_clashReport.rejectedByMesh > 0) {
            text += tr("\nПересекаются только габаритами: %1.").arg(m_clashReport.rejectedByMesh);
        }
    }
    m_clashSummaryLabel->setText(text);
    const bool mesh = m_scene.isMeshModel();
    for (const AiIfc3dClash &c : std::as_const(m_clashReport.clashes)) {
        const QString depth = mesh ? tr("%1 мм").arg(c.penetrationDepthMeters * 1000.0, 0, 'f', 1)
                                   : tr("%1 м").arg(c.penetrationDepthMeters, 0, 'f', 3);
        auto *item = new QListWidgetItem(QStringLiteral("%1 ✕ %2 · %3%4")
                                             .arg(c.nameA, c.nameB, depth,
                                                  c.meshVerified ? QString() : tr(" · только по габаритам")),
                                         m_clashList);
        item->setToolTip(clashSummary(c));
    }
    m_clashList->setVisible(!m_clashReport.clashes.isEmpty());
    m_clashChecked = true;
    m_sideTabs->setCurrentIndex(2);
    updateSidePanel();
    updateSendClashButton();
}

bool AiIfc3dViewerWidget::focusClash(int index)
{
    if (index < 0 || index >= m_clashReport.clashes.size()) return false;
    const AiIfc3dClash c = m_clashReport.clashes.at(index);
    m_focusedClash = index;
    m_opts.highlightElementIds = {c.globalIdA, c.globalIdB};
    m_opts.selectedGlobalId.clear();
    // Hidden parts of the pair would leave the outline hanging in the air.
    m_opts.hiddenElementIds.remove(c.globalIdA);
    m_opts.hiddenElementIds.remove(c.globalIdB);
    syncComponentTree();

    // Frame the overlap with some of its surroundings.
    AiAabb3d frame;
    const AiVec3d mid = c.center();
    const AiAabb3d &all = m_scene.bounds();
    const double sceneSize = std::max({all.max.x - all.min.x, all.max.y - all.min.y, all.max.z - all.min.z});
    const double half = std::max({0.75 * (c.region.max.x - c.region.min.x), 0.75 * (c.region.max.y - c.region.min.y),
                                  0.75 * (c.region.max.z - c.region.min.z), 0.06 * sceneSize});
    frame.includePoint({mid.x - half, mid.y - half, mid.z - half});
    frame.includePoint({mid.x + half, mid.y + half, mid.z + half});
    m_opts.camera = m_scene.cameraFocusedOn(frame, m_opts.camera);
    if (m_clashList->currentRow() != index) {
        const QSignalBlocker b(m_clashList);
        m_clashList->setCurrentRow(index);
    }
    refreshRender();
    updateSendClashButton();
    m_statusLabel->setText(clashSummary(c).section(QLatin1Char('\n'), 0, 0));
    return true;
}

QString AiIfc3dViewerWidget::clashSummary(const AiIfc3dClash &c) const
{
    const AiVec3d p = c.center();
    const QString file = QFileInfo(m_scene.filePath()).fileName();
    QStringList lines;
    lines << tr("Коллизия в модели %1: «%2» ✕ «%3».").arg(file, c.nameA, c.nameB);
    lines << tr("Элемент A: %1, %2, GlobalId %3").arg(c.nameA, c.classA, c.globalIdA);
    lines << tr("Элемент B: %1, %2, GlobalId %3").arg(c.nameB, c.classB, c.globalIdB);
    lines << tr("Центр пересечения (м): X=%1, Y=%2, Z=%3").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3).arg(p.z, 0, 'f', 3);
    lines << tr("Перекрытие габаритов (м): %1 × %2 × %3")
                 .arg(c.region.max.x - c.region.min.x, 0, 'f', 3)
                 .arg(c.region.max.y - c.region.min.y, 0, 'f', 3)
                 .arg(c.region.max.z - c.region.min.z, 0, 'f', 3);
    lines << (c.meshVerified ? tr("Пересечение подтверждено по сеткам тел.")
                             : tr("Проверено только по габаритам: сетка слишком плотная."));
    return lines.join(QLatin1Char('\n'));
}

bool AiIfc3dViewerWidget::sendClashToAgent(int index)
{
    if (!focusClash(index)) return false;
    const QString dirPath = QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_ai/clash_shots"));
    const QString png = QDir(dirPath).filePath(QStringLiteral("clash_%1_%2.png")
                                                   .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz")))
                                                   .arg(index + 1));
    QString err;
    if (!exportCurrentViewPng(png, &err)) {
        m_statusLabel->setText(err);
        return false;
    }
    emit sendClashToAgentRequested(clashSummary(m_clashReport.clashes.at(index)), png);
    return true;
}

void AiIfc3dViewerWidget::updateSendClashButton()
{
    // Hosts that do not listen for the signal must not show a button that does nothing.
    const bool connected = isSignalConnected(QMetaMethod::fromSignal(&AiIfc3dViewerWidget::sendClashToAgentRequested));
    m_clashSendBtn->setVisible(connected && !m_clashReport.clashes.isEmpty());
    m_clashSendBtn->setEnabled(m_focusedClash >= 0);
}

void AiIfc3dViewerWidget::setCompactMode(bool compact)
{
    m_compact = compact;
    for (QPushButton *b : {m_openBtn, m_presetIsoBtn, m_presetSouthBtn, m_presetNorthBtn, m_presetWestBtn,
                           m_presetEastBtn, m_exportPngBtn}) {
        b->setVisible(!compact);
    }
    m_sliceDwgBtn->setVisible(!compact && !m_scene.isMeshModel());
    m_splitter->setOrientation(compact ? Qt::Vertical : Qt::Horizontal);
    updateSidePanel();
    if (compact) m_splitter->setSizes({700, 300}); // the picture matters more than the lists
    m_statusLabel->setWordWrap(compact);
    m_measureBtn->setText(compact ? tr("📏 Размер") : tr("📏 Измерить 3D"));
    m_measureClearBtn->setText(compact ? tr("Стереть") : tr("Стереть размеры"));
    m_clashBtn->setText(compact ? tr("⚡ Коллизии") : tr("⚡ Проверить 3D-коллизии"));
    m_unitCombo->setItemText(0, compact ? tr("авто") : tr("Единицы: авто"));
}

void AiIfc3dViewerWidget::updateSidePanel()
{
    const bool mesh = m_scene.isMeshModel();
    const int tab = m_sideTabs->currentIndex();
    auto onTab = [&](int i) { return !m_compact || tab == i; };
    m_sideTabs->setVisible(m_compact);
    m_storeysBox->setVisible(!mesh && onTab(0));
    m_componentsBox->setVisible(mesh && onTab(0));
    m_sectionBox->setVisible(onTab(1));
    m_clashBox->setVisible(m_compact ? tab == 2 : m_clashChecked);
    m_inspectorBox->setVisible(onTab(3));
    if (!m_clashChecked) {
        m_clashSummaryLabel->setText(tr("Проверка ещё не запускалась."));
        m_clashList->hide();
        m_clashSendBtn->hide();
    }
    // Component names need room next to their dimensions.
    m_sidePanel->setMinimumWidth(m_compact ? 0 : mesh ? 330 : 260);
    m_sidePanel->setMaximumWidth(m_compact ? QWIDGETSIZE_MAX : mesh ? 460 : 360);
}

void AiIfc3dViewerWidget::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateSendClashButton();
}
