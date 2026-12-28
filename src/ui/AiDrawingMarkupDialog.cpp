#include "AiDrawingMarkupDialog.h"
#include "AiDialogTheme.h"
#include "AiDrawingMarkupCanvas.h"
#include "AiDwgEngine.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSplitter>
#include <QTemporaryDir>
#include <QThread>
#include <memory>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>

namespace {

QString formatDeltaShort(const QPointF &d, const QString &units)
{
    const double dist = std::hypot(d.x(), d.y());
    const int dec = (dist < 25.0) ? 2 : (dist < 250.0 ? 1 : 0);
    auto fmt = [dec](double v) {
        QString s = QString::number(v, 'f', dec);
        if (dec > 0) {
            while (s.endsWith(QChar('0'))) s.chop(1);
            if (s.endsWith(QChar('.'))) s.chop(1);
        }
        return s == QLatin1String("-0") ? QStringLiteral("0") : s;
    };
    return QStringLiteral("ΔX=%1%2, ΔY=%3%4 (L=%5 %6)")
        .arg(d.x() >= 0 ? QStringLiteral("+") : QString(), fmt(d.x()),
             d.y() >= 0 ? QStringLiteral("+") : QString(), fmt(d.y()),
             fmt(dist), units);
}

QString formatPolygonShort(const AiDrawingMarkupItem &it, const QString &units)
{
    const double areaRef = qMax(1.0, std::sqrt(qMax(0.0, it.worldArea)));
    const int dec = (areaRef < 25.0) ? 2 : (areaRef < 250.0 ? 1 : 0);
    QString s = QString::number(it.worldArea, 'f', dec);
    if (dec > 0) {
        while (s.endsWith(QChar('0'))) s.chop(1);
        if (s.endsWith(QChar('.'))) s.chop(1);
    }
    if (s == QLatin1String("-0")) s = QStringLiteral("0");
    return QStringLiteral("Полигон (%1 верш., S≈%2 %3²)")
        .arg(it.worldPolygon.size())
        .arg(s, units);
}

} // namespace

AiDrawingMarkupDialog::AiDrawingMarkupDialog(const AiDrawingScene &initialScene,
                                             const QString &mediaOutputDir,
                                             bool darkTheme,
                                             const QJsonObject &extraRenderArgs,
                                             QWidget *parent)
    : QDialog(parent)
    , mScene(initialScene)
    , mMediaOutputDir(mediaOutputDir)
    , mExtraRenderArgs(extraRenderArgs)
    , mDarkTheme(darkTheme)
{
    mSceneTempDir = new QTemporaryDir();
    mTileDebounceTimer = new QTimer(this);
    mTileDebounceTimer->setSingleShot(true);
    mTileDebounceTimer->setInterval(110);
    connect(mTileDebounceTimer, &QTimer::timeout, this, &AiDrawingMarkupDialog::onTileDebounceTimeout);
    setWindowTitle(tr("🎨 Интерактивное редактирование чертежа — %1")
                       .arg(initialScene.displayTitle.isEmpty() ? tr("DWG") : initialScene.displayTitle));
    setWindowFlags(windowFlags() | Qt::WindowMaximizeButtonHint);

    QSize targetSize(1420, 900);
    if (QScreen *scr = parent ? parent->screen() : QGuiApplication::primaryScreen()) {
        const QRect avail = scr->availableGeometry();
        targetSize = QSize(qMin(targetSize.width(), int(avail.width() * 0.94)),
                           qMin(targetSize.height(), int(avail.height() * 0.92)));
    }
    resize(targetSize);

    setupUi();
    applyTheme();
    loadSceneIntoUi(mScene, true);
}

AiDrawingMarkupDialog::~AiDrawingMarkupDialog()
{
    delete mSceneTempDir;
}

bool AiDrawingMarkupDialog::openForDrawing(const QString &filePath,
                                           int plotId,
                                           const QString &displayTitle,
                                           const QString &initialLayout,
                                           const QString &mediaOutputDir,
                                           bool darkTheme,
                                           QWidget *parent,
                                           AiDrawingMarkupSubmission &outSubmission,
                                           QString *outError)
{
    QString effectivePath = filePath.trimmed();
    QStringList cleanupTempFiles;
    QJsonObject extraRenderArgs;
    quint64 hostDwgId = 0;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    if (plotId > 0) {
        // Resolve main DWG through persistent dwg_blob_cache/ if local copy wasn't provided
        if (effectivePath.isEmpty() || !QFileInfo::exists(effectivePath)) {
            bool needsCleanup = false;
            QString dlErr;
            if (!AiDwgEngine::prepareCachedPlotDwg(plotId, effectivePath, &hostDwgId, &needsCleanup, &dlErr)) {
                QApplication::restoreOverrideCursor();
                if (outError) *outError = dlErr.isEmpty() ? tr("Не удалось скачать чертёж #%1.").arg(plotId) : dlErr;
                return false;
            }
            if (needsCleanup) cleanupTempFiles.append(effectivePath);
        }

        // Resolve VProject XRef underlays (cached 120s + dwg_blob_cache + non-blocking UI pump)
        // so the engineer sees full geobase/arch underlays inside Studio, HD zoom tiles, AND Vision zoom crops!
        QJsonObject xMap;
        QJsonArray xMeta;
        AiDwgEngine::resolveVProjectXrefsCached(plotId, xMap, xMeta, &cleanupTempFiles, hostDwgId);
        if (!xMap.isEmpty()) {
            extraRenderArgs.insert(QStringLiteral("xref_map"), xMap);
        }
    }

    QJsonObject args = extraRenderArgs;
    args.insert(QStringLiteral("max_px"), 3000);
    args.insert(QStringLiteral("keep_local_copy"), true);
    args.insert(QStringLiteral("show_grid"), false);
    if (!effectivePath.isEmpty()) {
        args.insert(QStringLiteral("file_path"), QFileInfo(effectivePath).absoluteFilePath());
    }
    if (plotId > 0) {
        args.insert(QStringLiteral("_orig_plot_id"), plotId);
        if (effectivePath.isEmpty()) {
            args.insert(QStringLiteral("plot_id"), plotId);
        }
    }
    if (!initialLayout.trimmed().isEmpty()) {
        args.insert(QStringLiteral("layout"), initialLayout.trimmed());
    }
    if (!displayTitle.trimmed().isEmpty()) {
        args.insert(QStringLiteral("_plot_title"), displayTitle.trimmed());
    }

    // Run AiDwgCore scene export on a background thread while pumping paint events so VProject never freezes!
    auto respBox = std::make_shared<QJsonObject>();
    {
        QEventLoop waitLoop;
        QThread *worker = QThread::create([respBox, args]() {
            *respBox = AiDwgEngine::renderDwgInteractiveScene(args);
        });
        QObject::connect(worker, &QThread::finished, &waitLoop, &QEventLoop::quit);
        worker->start();
        waitLoop.exec(QEventLoop::ExcludeUserInputEvents);
        worker->wait();
        delete worker;
    }
    const QJsonObject resp = *respBox;
    QApplication::restoreOverrideCursor();

    auto cleanupNow = [&]() {
        for (const QString &f : cleanupTempFiles) {
            if (!f.isEmpty() && QFileInfo::exists(f)) QFile::remove(f);
        }
    };

    if (!resp.value(QStringLiteral("ok")).toBool()) {
        cleanupNow();
        if (outError) *outError = resp.value(QStringLiteral("error")).toString();
        return false;
    }

    const QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    const QString resolvedPath = resObj.value(QStringLiteral("resolved_file_path")).toString(effectivePath);
    const AiDrawingScene scene = AiDrawingScene::fromJson(resObj, resolvedPath, plotId, displayTitle);
    if (!scene.valid) {
        cleanupNow();
        if (outError) *outError = tr("Не удалось подготовить интерактивную сцену чертежа.");
        return false;
    }

    AiDrawingMarkupDialog dlg(scene, mediaOutputDir, darkTheme, extraRenderArgs, parent);
    const bool accepted = (dlg.exec() == QDialog::Accepted && dlg.submission().ok);
    if (accepted) {
        outSubmission = dlg.submission();
    }
    cleanupNow();
    return accepted;
}

void AiDrawingMarkupDialog::setupUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    // =========================================================================
    // Row 1: Scene header, layout switcher, plot style, grid, zoom
    // =========================================================================
    auto *row1 = new QHBoxLayout();
    row1->setSpacing(6);

    mTitleLabel = new QLabel(this);
    QFont tf = mTitleLabel->font();
    tf.setBold(true);
    tf.setPointSize(10);
    mTitleLabel->setFont(tf);
    row1->addWidget(mTitleLabel);

    row1->addSpacing(8);
    row1->addWidget(new QLabel(tr("Лист:"), this));
    mLayoutCombo = new QComboBox(this);
    mLayoutCombo->setMinimumWidth(160);
    connect(mLayoutCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiDrawingMarkupDialog::onLayoutComboChanged);
    row1->addWidget(mLayoutCombo);

    mMonochromeBtn = new QToolButton(this);
    mMonochromeBtn->setText(tr("⬛ Ч/Б ГОСТ"));
    mMonochromeBtn->setCheckable(true);
    mMonochromeBtn->setToolTip(tr("Переключить отображение: цветные слои / чёрно-белый чертёж ГОСТ"));
    connect(mMonochromeBtn, &QToolButton::toggled, this, &AiDrawingMarkupDialog::onPlotStyleToggled);
    row1->addWidget(mMonochromeBtn);

    mGridBtn = new QToolButton(this);
    mGridBtn->setText(tr("⌗ Сетка"));
    mGridBtn->setCheckable(true);
    mGridBtn->setToolTip(tr("Показать или скрыть координатную сетку на чертеже"));
    connect(mGridBtn, &QToolButton::toggled, this, &AiDrawingMarkupDialog::onGridToggled);
    row1->addWidget(mGridBtn);

    mHoverBtn = new QToolButton(this);
    mHoverBtn->setText(tr("🎯 Подсветка CAD"));
    mHoverBtn->setCheckable(true);
    mHoverBtn->setChecked(true);
    mHoverBtn->setToolTip(tr("Подсвечивать реальные объекты DWG (блоки, тексты, размеры, линии) при наведении мыши"));
    connect(mHoverBtn, &QToolButton::toggled, this, &AiDrawingMarkupDialog::onHoverEntitiesToggled);
    row1->addWidget(mHoverBtn);

    mOsnapBtn = new QToolButton(this);
    mOsnapBtn->setText(tr("🧲 Привязка [O]"));
    mOsnapBtn->setCheckable(true);
    mOsnapBtn->setChecked(true);
    mOsnapBtn->setToolTip(tr("Объектная привязка OSNAP к вершинам, серединам отрезков, центрам и точкам вставки блоков (временно отключить — удерживайте Alt)"));
    connect(mOsnapBtn, &QToolButton::toggled, this, &AiDrawingMarkupDialog::onOsnapToggled);
    row1->addWidget(mOsnapBtn);

    mOsnapModeCombo = new QComboBox(this);
    mOsnapModeCombo->addItem(tr("Ключевые (E/M/C/I)"), QStringLiteral("keypoints"));
    mOsnapModeCombo->addItem(tr("Проекции (Near/Perp)"), QStringLiteral("projections"));
    mOsnapModeCombo->addItem(tr("Пересечения (Int)"), QStringLiteral("intersection"));
    mOsnapModeCombo->addItem(tr("Все привязки"), QStringLiteral("all"));
    mOsnapModeCombo->setToolTip(tr("Режим объектной привязки OSNAP (CAD03)"));
    connect(mOsnapModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiDrawingMarkupDialog::onOsnapFilterChanged);
    row1->addWidget(mOsnapModeCombo);

    mOsnapSpaceCombo = new QComboBox(this);
    mOsnapSpaceCombo->addItem(tr("Пространство: Авто"), QStringLiteral(""));
    mOsnapSpaceCombo->addItem(tr("Модель (M)"), QStringLiteral("M"));
    mOsnapSpaceCombo->addItem(tr("Лист (P)"), QStringLiteral("P"));
    mOsnapSpaceCombo->setToolTip(tr("Фильтр пространства OSNAP для PaperSpace / ModelSpace"));
    connect(mOsnapSpaceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiDrawingMarkupDialog::onOsnapFilterChanged);
    row1->addWidget(mOsnapSpaceCombo);

    mLayersBtn = new QToolButton(this);
    mLayersBtn->setText(tr("🗂 Слои"));
    mLayersBtn->setPopupMode(QToolButton::InstantPopup);
    mLayersBtn->setToolTip(tr("Управление видимостью слоёв DWG и подложек XRef"));
    mLayersMenu = new QMenu(this);
    connect(mLayersMenu, &QMenu::aboutToShow, this, &AiDrawingMarkupDialog::onLayerMenuAboutToShow);
    mLayersBtn->setMenu(mLayersMenu);
    row1->addWidget(mLayersBtn);

    mCompareDiffBtn = new QToolButton(this);
    mCompareDiffBtn->setText(tr("⚖ Сравнить DWG…"));
    mCompareDiffBtn->setToolTip(tr("Наложить визуальный Diff относительно предыдущей ревизии DWG"));
    connect(mCompareDiffBtn, &QToolButton::clicked, this, &AiDrawingMarkupDialog::onCompareDiffClicked);
    row1->addWidget(mCompareDiffBtn);

    mPinDiffZonesBtn = new QToolButton(this);
    mPinDiffZonesBtn->setText(tr("📌 Зоны diff"));
    mPinDiffZonesBtn->setVisible(false);
    mPinDiffZonesBtn->setToolTip(tr("Преобразовать зоны изменений Diff в пометки для ИИ-агента"));
    connect(mPinDiffZonesBtn, &QToolButton::clicked, this, &AiDrawingMarkupDialog::onPinDiffZonesClicked);
    row1->addWidget(mPinDiffZonesBtn);

    mClearDiffBtn = new QToolButton(this);
    mClearDiffBtn->setText(tr("Diff"));
    mClearDiffBtn->setIcon(AiDialogTheme::icon(AiIcon::Close, mDarkTheme ? QColor(QStringLiteral("#fca5a5")) : QColor(QStringLiteral("#dc2626")), 11));
    mClearDiffBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mClearDiffBtn->setVisible(false);
    mClearDiffBtn->setToolTip(tr("Скрыть наложение Diff"));
    connect(mClearDiffBtn, &QToolButton::clicked, this, &AiDrawingMarkupDialog::onClearDiffClicked);
    row1->addWidget(mClearDiffBtn);

    mFullExtentsBtn = new QToolButton(this);
    mFullExtentsBtn->setText(tr("⊞ Все выбросы"));
    mFullExtentsBtn->setCheckable(true);
    mFullExtentsBtn->setVisible(false);
    mFullExtentsBtn->setToolTip(tr("Показать полные границы чертежа вместе со случайными дальними объектами (выбросами)"));
    connect(mFullExtentsBtn, &QToolButton::toggled, this, &AiDrawingMarkupDialog::onFullExtentsToggled);
    row1->addWidget(mFullExtentsBtn);

    row1->addStretch(1);

    auto *zoomOutBtn = new QToolButton(this);
    zoomOutBtn->setText(QStringLiteral("−"));
    zoomOutBtn->setFixedWidth(26);
    zoomOutBtn->setToolTip(tr("Уменьшить"));
    connect(zoomOutBtn, &QToolButton::clicked, this, [this]() { if (mCanvas) mCanvas->zoomOut(); });

    mZoomLabel = new QLabel(QStringLiteral("100%"), this);
    mZoomLabel->setAlignment(Qt::AlignCenter);
    mZoomLabel->setMinimumWidth(58);

    auto *zoomInBtn = new QToolButton(this);
    zoomInBtn->setText(QStringLiteral("+"));
    zoomInBtn->setFixedWidth(26);
    zoomInBtn->setToolTip(tr("Увеличить"));
    connect(zoomInBtn, &QToolButton::clicked, this, [this]() { if (mCanvas) mCanvas->zoomIn(); });

    auto *fitBtn = new QToolButton(this);
    fitBtn->setText(tr("По окну"));
    fitBtn->setToolTip(tr("Вписать весь лист в окно (клавиша F)"));
    connect(fitBtn, &QToolButton::clicked, this, [this]() { if (mCanvas) mCanvas->fitToWindow(); });

    auto *oneToOneBtn = new QToolButton(this);
    oneToOneBtn->setText(QStringLiteral("1:1"));
    oneToOneBtn->setToolTip(tr("Оригинальный масштаб 100% (клавиша 1)"));
    connect(oneToOneBtn, &QToolButton::clicked, this, [this]() { if (mCanvas) mCanvas->resetTo100(); });

    row1->addWidget(zoomOutBtn);
    row1->addWidget(mZoomLabel);
    row1->addWidget(zoomInBtn);
    row1->addWidget(fitBtn);
    row1->addWidget(oneToOneBtn);
    root->addLayout(row1);

    // =========================================================================
    // Row 2: Markup tools + active category pills + Undo/Redo/Clear
    // =========================================================================
    auto *toolFrame = new QFrame(this);
    toolFrame->setObjectName(QStringLiteral("aiMarkupToolbar"));
    auto *row2 = new QHBoxLayout(toolFrame);
    row2->setContentsMargins(6, 4, 6, 4);
    row2->setSpacing(4);

    mToolGroup = new QButtonGroup(this);
    mToolGroup->setExclusive(true);

    struct ToolSpec {
        AiDrawingMarkupCanvas::Tool id;
        QString label;
        QString tip;
    };
    const QList<ToolSpec> toolSpecs = {
        {AiDrawingMarkupCanvas::Tool::SmartPick,     tr("🎯 Объект [S]"),
         tr("Выделить конкретный CAD-объект (блок, текст, размер, линию) или перетащить рамку. Ctrl+Клик добавляет объект в текущую правку.")},
        {AiDrawingMarkupCanvas::Tool::RectBox,       tr("☐ Область [R]"),
         tr("Выделить прямоугольную область — автоматически определяет координаты и все объекты внутри.")},
        {AiDrawingMarkupCanvas::Tool::Polygon,       tr("⬠ Полигон [P]"),
         tr("Задать точный многоугольный контур кликами по точкам (участок до откоса, помещение, зона расширения). "
            "Замкнуть: клик на 1-ю точку, двойной клик или Enter · Backspace — откат точки · Esc — отмена.")},
        {AiDrawingMarkupCanvas::Tool::FreehandLasso, tr("✎ Обвести [L]"),
         tr("Свободно обвести произвольную зону (лестницу, узел, участок сети) как ревизионным облаком.")},
        {AiDrawingMarkupCanvas::Tool::CalloutArrow,  tr("➤ Выноска [A]"),
         tr("Указать стрелкой конкретную точку или объект и оставить комментарий.")},
        {AiDrawingMarkupCanvas::Tool::MoveVector,    tr("⇄ Перенести [M]"),
         tr("Провести вектор Откуда → Куда: автоматически вычислит точный сдвиг ΔX, ΔY в координатах чертежа!")},
        {AiDrawingMarkupCanvas::Tool::Ruler,         tr("📏 Линейка [T]"),
         tr("Замерить реальное расстояние L, ΔX, ΔY в единицах чертежа (можно вставить в комментарий).")},
        {AiDrawingMarkupCanvas::Tool::ZoomBox,       tr("🔍 Зум [Z]"),
         tr("Обвести любую область на большом листе А0 / модели — мгновенно приблизит с векторной HD-детализацией.")},
        {AiDrawingMarkupCanvas::Tool::Pan,           tr("✋ Рука [H]"),
         tr("Перемещение чертежа (также доступно в любом режиме: ПКМ, колёсико или Пробел+ЛКМ).")}
    };

    for (const auto &ts : toolSpecs) {
        auto *btn = new QToolButton(toolFrame);
        btn->setText(ts.label);
        btn->setToolTip(ts.tip);
        btn->setCheckable(true);
        btn->setObjectName(QStringLiteral("aiToolBtn"));
        mToolGroup->addButton(btn, int(ts.id));
        row2->addWidget(btn);
    }
    mToolGroup->button(int(AiDrawingMarkupCanvas::Tool::SmartPick))->setChecked(true);
    connect(mToolGroup, &QButtonGroup::idClicked, this, &AiDrawingMarkupDialog::onToolButtonClicked);

    auto *sep1 = new QFrame(toolFrame);
    sep1->setFrameShape(QFrame::VLine);
    sep1->setFrameShadow(QFrame::Sunken);
    row2->addWidget(sep1);

    auto *catLbl = new QLabel(tr("Тип правки:"), toolFrame);
    row2->addWidget(catLbl);

    mCatGroup = new QButtonGroup(this);
    mCatGroup->setExclusive(true);
    const QList<QPair<AiDrawingMarkupItem::Category, QString>> catSpecs = {
        {AiDrawingMarkupItem::Category::Modify,  tr("🔴 Перечертить")},
        {AiDrawingMarkupItem::Category::Add,     tr("🔵 Добавить")},
        {AiDrawingMarkupItem::Category::Move,    tr("🟠 Перенести")},
        {AiDrawingMarkupItem::Category::Delete,  tr("⚫ Удалить")},
        {AiDrawingMarkupItem::Category::TextDim, tr("🟣 Текст/размер")}
    };
    for (const auto &cs : catSpecs) {
        auto *btn = new QToolButton(toolFrame);
        btn->setText(cs.second);
        btn->setCheckable(true);
        btn->setObjectName(QStringLiteral("aiCatBtn"));
        mCatGroup->addButton(btn, int(cs.first));
        row2->addWidget(btn);
    }
    mCatGroup->button(int(AiDrawingMarkupItem::Category::Modify))->setChecked(true);
    connect(mCatGroup, &QButtonGroup::idClicked, this, &AiDrawingMarkupDialog::onCategoryButtonClicked);

    row2->addStretch(1);

    mUndoBtn = new QToolButton(toolFrame);
    mUndoBtn->setText(tr("↶"));
    mUndoBtn->setToolTip(tr("Отменить (Ctrl+Z)"));
    connect(mUndoBtn, &QToolButton::clicked, this, &AiDrawingMarkupDialog::onUndoClicked);
    row2->addWidget(mUndoBtn);

    mRedoBtn = new QToolButton(toolFrame);
    mRedoBtn->setText(tr("↷"));
    mRedoBtn->setToolTip(tr("Повторить (Ctrl+Y)"));
    connect(mRedoBtn, &QToolButton::clicked, this, &AiDrawingMarkupDialog::onRedoClicked);
    row2->addWidget(mRedoBtn);

    mClearBtn = new QToolButton(toolFrame);
    mClearBtn->setText(tr("🗑 Очистить"));
    mClearBtn->setToolTip(tr("Удалить все пометки на листе"));
    connect(mClearBtn, &QToolButton::clicked, this, &AiDrawingMarkupDialog::onClearAllClicked);
    row2->addWidget(mClearBtn);

    root->addWidget(toolFrame);

    // =========================================================================
    // Main Splitter: Interactive Canvas (left) | Task Queue & Inspector (right)
    // =========================================================================
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    // Left container: Canvas + bottom CAD coordinate status bar
    auto *leftBox = new QWidget(splitter);
    auto *leftLay = new QVBoxLayout(leftBox);
    leftLay->setContentsMargins(0, 0, 0, 0);
    leftLay->setSpacing(4);

    mCanvas = new AiDrawingMarkupCanvas(mDarkTheme, leftBox);
    connect(mCanvas, &AiDrawingMarkupCanvas::annotationCreated, this, &AiDrawingMarkupDialog::onCanvasAnnotationCreated);
    connect(mCanvas, &AiDrawingMarkupCanvas::annotationSelected, this, &AiDrawingMarkupDialog::onCanvasAnnotationSelected);
    connect(mCanvas, &AiDrawingMarkupCanvas::annotationDoubleClicked, this, &AiDrawingMarkupDialog::onCanvasAnnotationDoubleClicked);
    connect(mCanvas, &AiDrawingMarkupCanvas::entityToggledInSelected, this, &AiDrawingMarkupDialog::onCanvasEntityToggledInSelected);
    connect(mCanvas, &AiDrawingMarkupCanvas::zoomChanged, this, &AiDrawingMarkupDialog::onCanvasZoomChanged);
    connect(mCanvas, &AiDrawingMarkupCanvas::viewportChanged, this, &AiDrawingMarkupDialog::onCanvasViewportChanged);
    connect(mCanvas, &AiDrawingMarkupCanvas::viewportChangedImmediate, this, &AiDrawingMarkupDialog::onCanvasViewportChangedImmediate);
    connect(mCanvas, &AiDrawingMarkupCanvas::cursorWorldChanged, this, [this](const QString &t) {
        if (mCoordsLabel) mCoordsLabel->setText(t);
    });
    connect(mCanvas, &AiDrawingMarkupCanvas::measurementUpdated, this, &AiDrawingMarkupDialog::onCanvasMeasurementUpdated);
    leftLay->addWidget(mCanvas, 1);

    auto *statusBar = new QHBoxLayout();
    statusBar->setSpacing(8);
    mCoordsLabel = new QLabel(tr("Наведите мышь на чертёж для просмотра координат и объектов CAD"), leftBox);
    QFont sf = mCoordsLabel->font();
    sf.setPointSize(8);
    mCoordsLabel->setFont(sf);
    statusBar->addWidget(mCoordsLabel, 1);

    mInsertMeasureBtn = new QPushButton(leftBox);
    mInsertMeasureBtn->setVisible(false);
    mInsertMeasureBtn->setToolTip(tr("Вставить результат замера линейкой в текущий комментарий"));
    connect(mInsertMeasureBtn, &QPushButton::clicked, this, &AiDrawingMarkupDialog::onInsertMeasurementClicked);
    statusBar->addWidget(mInsertMeasureBtn);

    mPinMeasureBtn = new QPushButton(tr("📌 В правку"), leftBox);
    mPinMeasureBtn->setVisible(false);
    mPinMeasureBtn->setToolTip(tr("Закрепить последний замер как пометку для ИИ-агента"));
    connect(mPinMeasureBtn, &QPushButton::clicked, this, &AiDrawingMarkupDialog::onPinMeasurementClicked);
    statusBar->addWidget(mPinMeasureBtn);

    mSceneMetaLabel = new QLabel(leftBox);
    mSceneMetaLabel->setFont(sf);
    statusBar->addWidget(mSceneMetaLabel);
    leftLay->addLayout(statusBar);

    splitter->addWidget(leftBox);

    // Right panel: Structured task queue + Selected annotation inspector + Submit controls
    auto *rightBox = new QWidget(splitter);
    rightBox->setMinimumWidth(350);
    rightBox->setMaximumWidth(500);
    auto *rightLay = new QVBoxLayout(rightBox);
    rightLay->setContentsMargins(6, 0, 0, 0);
    rightLay->setSpacing(6);

    mListHeaderLabel = new QLabel(tr("Список правок (0)"), rightBox);
    QFont lhf = mListHeaderLabel->font();
    lhf.setBold(true);
    mListHeaderLabel->setFont(lhf);
    rightLay->addWidget(mListHeaderLabel);

    mAnnList = new QListWidget(rightBox);
    mAnnList->setMinimumHeight(56);
    mAnnList->setMaximumHeight(100);
    mAnnList->setAlternatingRowColors(true);
    connect(mAnnList, &QListWidget::currentRowChanged, this, &AiDrawingMarkupDialog::onAnnotationsListRowChanged);
    rightLay->addWidget(mAnnList);

    // Selected Annotation Inspector
    mInspectorPanel = new QFrame(rightBox);
    mInspectorPanel->setObjectName(QStringLiteral("aiMarkupInspector"));
    mInspectorPanel->setMinimumHeight(345);
    auto *inspLay = new QVBoxLayout(mInspectorPanel);
    inspLay->setContentsMargins(7, 6, 7, 6);
    inspLay->setSpacing(4);

    auto *inspHead = new QHBoxLayout();
    mInspectorTitleLabel = new QLabel(tr("Параметры правки"), mInspectorPanel);
    QFont itf = mInspectorTitleLabel->font();
    itf.setBold(true);
    mInspectorTitleLabel->setFont(itf);
    inspHead->addWidget(mInspectorTitleLabel, 1);

    mDeleteAnnBtn = new QPushButton(tr("Удалить"), mInspectorPanel);
    mDeleteAnnBtn->setIcon(AiDialogTheme::icon(AiIcon::Close, mDarkTheme ? QColor(QStringLiteral("#fca5a5")) : QColor(QStringLiteral("#dc2626")), 11));
    mDeleteAnnBtn->setToolTip(tr("Удалить выбранную пометку (Del)"));
    connect(mDeleteAnnBtn, &QPushButton::clicked, this, &AiDrawingMarkupDialog::onDeleteSelectedAnnotation);
    inspHead->addWidget(mDeleteAnnBtn);
    inspLay->addLayout(inspHead);

    auto *catRow = new QHBoxLayout();
    catRow->addWidget(new QLabel(tr("Категория:"), mInspectorPanel));
    mSelectedCatCombo = new QComboBox(mInspectorPanel);
    mSelectedCatCombo->addItem(tr("🔴 Изменить / перечертить"), int(AiDrawingMarkupItem::Category::Modify));
    mSelectedCatCombo->addItem(tr("🔵 Добавить новый элемент"), int(AiDrawingMarkupItem::Category::Add));
    mSelectedCatCombo->addItem(tr("🟠 Перенести / повернуть"), int(AiDrawingMarkupItem::Category::Move));
    mSelectedCatCombo->addItem(tr("⚫ Удалить"), int(AiDrawingMarkupItem::Category::Delete));
    mSelectedCatCombo->addItem(tr("🟣 Текст / размер / штамп"), int(AiDrawingMarkupItem::Category::TextDim));
    connect(mSelectedCatCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiDrawingMarkupDialog::onSelectedCategoryComboChanged);
    catRow->addWidget(mSelectedCatCombo, 1);
    inspLay->addLayout(catRow);

    // 1-click Russian CAD quick phrase helper chips
    auto *chipsRow1 = new QHBoxLayout();
    chipsRow1->setSpacing(4);
    auto *chipsRow2 = new QHBoxLayout();
    chipsRow2->setSpacing(4);
    const QList<QPair<QString, QString>> quickChips = {
        {tr("Перечертить"),      tr("Перечертить этот элемент: ")},
        {tr("Удалить"),          tr("Удалить выделенные элементы.")},
        {tr("Сдвинуть"),         tr("Перенести по указанному вектору.")},
        {tr("Текст"),            tr("Заменить текст на «».")},
        {tr("Размер"),           tr("Обновить / проставить размер по ГОСТ.")},
        {tr("Без наложений"),    tr("Раздвинуть наложенные подписи и выноски.")}
    };
    for (int i = 0; i < quickChips.size(); ++i) {
        auto *chip = new QToolButton(mInspectorPanel);
        chip->setText(quickChips.at(i).first);
        chip->setObjectName(QStringLiteral("aiPhraseChip"));
        const QString phrase = quickChips.at(i).second;
        connect(chip, &QToolButton::clicked, this, [this, phrase]() {
            if (!mCommentEdit || mSelectedIndex < 0) return;
            const QString cur = mCommentEdit->toPlainText().trimmed();
            mCommentEdit->setPlainText(cur.isEmpty() ? phrase : (cur + QStringLiteral(" ") + phrase));
            mCommentEdit->setFocus();
            QTextCursor c = mCommentEdit->textCursor();
            c.movePosition(QTextCursor::End);
            mCommentEdit->setTextCursor(c);
        });
        (i < 3 ? chipsRow1 : chipsRow2)->addWidget(chip);
    }
    chipsRow1->addStretch(1);
    chipsRow2->addStretch(1);
    inspLay->addLayout(chipsRow1);
    inspLay->addLayout(chipsRow2);

    mCommentEdit = new QPlainTextEdit(mInspectorPanel);
    mCommentEdit->setPlaceholderText(tr("Опишите, что сделать в этой области…\nНапример: «Эту лестницу перечертить, сделать ступеньки шире (проступь 300 мм)»\n(Ctrl+Enter — отправить агенту · Esc — вернуться к холсту)"));
    mCommentEdit->setMinimumHeight(82);
    mCommentEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    mCommentEdit->installEventFilter(this);
    connect(mCommentEdit, &QPlainTextEdit::textChanged, this, &AiDrawingMarkupDialog::onSelectedCommentChanged);
    inspLay->addWidget(mCommentEdit, 2);

    mCadContextLabel = new QLabel(mInspectorPanel);
    mCadContextLabel->setWordWrap(true);
    mCadContextLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    mCadContextLabel->setFont(sf);
    inspLay->addWidget(mCadContextLabel);

    mEntitiesHeaderLabel = new QLabel(tr("Объекты CAD в зоне:"), mInspectorPanel);
    QFont ehf = mEntitiesHeaderLabel->font();
    ehf.setBold(true);
    ehf.setPointSize(8);
    mEntitiesHeaderLabel->setFont(ehf);
    inspLay->addWidget(mEntitiesHeaderLabel);

    mEntitiesList = new QListWidget(mInspectorPanel);
    mEntitiesList->setMinimumHeight(44);
    connect(mEntitiesList, &QListWidget::itemChanged, this, &AiDrawingMarkupDialog::onEntityCheckItemChanged);
    inspLay->addWidget(mEntitiesList, 1);

    rightLay->addWidget(mInspectorPanel, 3);

    // General drawing instruction & submission options
    auto *genLabel = new QLabel(tr("Общее указание по чертежу (необязательно):"), rightBox);
    genLabel->setFont(ehf);
    rightLay->addWidget(genLabel);

    mGeneralNoteEdit = new QPlainTextEdit(rightBox);
    mGeneralNoteEdit->setPlaceholderText(tr("Например: «После правок обнови штамп и сохрани новой версией»"));
    mGeneralNoteEdit->setMinimumHeight(82);
    mGeneralNoteEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    mGeneralNoteEdit->installEventFilter(this);
    connect(mGeneralNoteEdit, &QPlainTextEdit::textChanged, this, &AiDrawingMarkupDialog::updateActionButtonsState);
    rightLay->addWidget(mGeneralNoteEdit, 0);

    mIncludeVisionChk = new QCheckBox(tr("Приложить карту правок + крупные зумы (Vision)"), rightBox);
    mIncludeVisionChk->setChecked(true);
    rightLay->addWidget(mIncludeVisionChk);

    mNormCheckAfterChk = new QCheckBox(tr("После правок проверить наложения и ГОСТ"), rightBox);
    mNormCheckAfterChk->setChecked(true);
    rightLay->addWidget(mNormCheckAfterChk);

    // Action buttons
    mSendBtn = new QPushButton(tr("🚀 Отправить ИИ-агенту"), rightBox);
    mSendBtn->setObjectName(QStringLiteral("aiMarkupPrimaryBtn"));
    mSendBtn->setMinimumHeight(32);
    connect(mSendBtn, &QPushButton::clicked, this, &AiDrawingMarkupDialog::onSendToAgentClicked);
    rightLay->addWidget(mSendBtn);

    auto *secRow = new QHBoxLayout();
    mInsertChatBtn = new QPushButton(tr("📋 В поле чата"), rightBox);
    mInsertChatBtn->setToolTip(tr("Подставить сформированный запрос и карту правок в поле ввода чата без немедленной отправки"));
    connect(mInsertChatBtn, &QPushButton::clicked, this, &AiDrawingMarkupDialog::onInsertToChatClicked);

    mExportPngBtn = new QPushButton(tr("💾 PNG"), rightBox);
    mExportPngBtn->setToolTip(tr("Сохранить карту чертежа с пометками как PNG-файл"));
    connect(mExportPngBtn, &QPushButton::clicked, this, &AiDrawingMarkupDialog::onExportPngClicked);

    auto *cancelBtn = new QPushButton(tr("Отмена"), rightBox);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);

    secRow->addWidget(mInsertChatBtn, 1);
    secRow->addWidget(mExportPngBtn);
    secRow->addWidget(cancelBtn);
    rightLay->addLayout(secRow);

    splitter->addWidget(rightBox);
    splitter->setStretchFactor(0, 7);
    splitter->setStretchFactor(1, 3);
    root->addWidget(splitter, 1);

    updateInspectorForSelection();
    updateActionButtonsState();
}

void AiDrawingMarkupDialog::applyTheme()
{
    if (mDarkTheme) {
        setStyleSheet(QStringLiteral(
            "QDialog { background:#0f172a; color:#e2e8f0; }"
            "QWidget { color:#e2e8f0; }"
            "QLabel, QCheckBox { color:#e2e8f0; background:transparent; }"
            "QFrame#aiMarkupToolbar, QFrame#aiMarkupInspector { background:#1e293b; border:1px solid #334155; border-radius:6px; }"
            "QPushButton, QToolButton { padding:4px 8px; border:1px solid #334155; border-radius:4px; background:#1e293b; color:#e2e8f0; }"
            "QPushButton:hover, QToolButton:hover { background:#334155; border-color:#475569; }"
            "QPushButton:disabled, QToolButton:disabled { background:#0f172a; color:#64748b; border-color:#1e293b; }"
            "QToolButton:checked { background:#1d4ed8; border-color:#60a5fa; color:#ffffff; }"
            "QToolButton#aiToolBtn, QToolButton#aiCatBtn { padding:4px 8px; border:1px solid #334155; border-radius:4px; background:#0f172a; color:#e2e8f0; }"
            "QToolButton#aiToolBtn:checked { background:#2563eb; border-color:#60a5fa; color:#ffffff; font-weight:bold; }"
            "QToolButton#aiCatBtn:checked { background:#334155; border-color:#94a3b8; color:#ffffff; font-weight:bold; }"
            "QToolButton#aiPhraseChip { padding:2px 7px; border:1px solid #475569; border-radius:10px; background:#0f172a; color:#cbd5e1; font-size:8pt; }"
            "QToolButton#aiPhraseChip:hover { background:#334155; color:#ffffff; }"
            "QPushButton#aiMarkupPrimaryBtn { background:#2563eb; color:#ffffff; border:none; border-radius:6px; font-weight:bold; font-size:10pt; }"
            "QPushButton#aiMarkupPrimaryBtn:hover { background:#1d4ed8; }"
            "QPushButton#aiMarkupPrimaryBtn:disabled { background:#334155; color:#64748b; }"
            "QListWidget, QPlainTextEdit, QComboBox { background:#0f172a; color:#e2e8f0; border:1px solid #334155; border-radius:4px; }"
            "QListWidget::item:alternate { background:#131c31; }"
            "QListWidget::item:selected { background:#1e3a8a; color:#ffffff; }"
            "QComboBox QAbstractItemView { background:#1e293b; color:#e2e8f0; selection-background-color:#2563eb; }"
        ));
    } else {
        setStyleSheet(QStringLiteral(
            "QDialog { background:#f8fafc; color:#0f172a; }"
            "QLabel, QCheckBox { color:#0f172a; background:transparent; }"
            "QFrame#aiMarkupToolbar, QFrame#aiMarkupInspector { background:#ffffff; border:1px solid #cbd5e1; border-radius:6px; }"
            "QPushButton, QToolButton { padding:4px 8px; border:1px solid #cbd5e1; border-radius:4px; background:#ffffff; color:#1e293b; }"
            "QPushButton:hover, QToolButton:hover { background:#f1f5f9; border-color:#94a3b8; }"
            "QPushButton:disabled, QToolButton:disabled { background:#f1f5f9; color:#94a3b8; border-color:#e2e8f0; }"
            "QToolButton:checked { background:#dbeafe; border-color:#3b82f6; color:#1e40af; }"
            "QToolButton#aiToolBtn, QToolButton#aiCatBtn { padding:4px 8px; border:1px solid #cbd5e1; border-radius:4px; background:#f8fafc; color:#1e293b; }"
            "QToolButton#aiToolBtn:checked { background:#2563eb; border-color:#1d4ed8; color:#ffffff; font-weight:bold; }"
            "QToolButton#aiCatBtn:checked { background:#e2e8f0; border-color:#64748b; color:#0f172a; font-weight:bold; }"
            "QToolButton#aiPhraseChip { padding:2px 7px; border:1px solid #cbd5e1; border-radius:10px; background:#f1f5f9; color:#334155; font-size:8pt; }"
            "QToolButton#aiPhraseChip:hover { background:#dbeafe; border-color:#93c5fd; color:#1e40af; }"
            "QPushButton#aiMarkupPrimaryBtn { background:#2563eb; color:#ffffff; border:none; border-radius:6px; font-weight:bold; font-size:10pt; }"
            "QPushButton#aiMarkupPrimaryBtn:hover { background:#1d4ed8; }"
            "QPushButton#aiMarkupPrimaryBtn:disabled { background:#cbd5e1; color:#64748b; }"
            "QListWidget, QPlainTextEdit, QComboBox { background:#ffffff; color:#0f172a; border:1px solid #cbd5e1; border-radius:4px; }"
            "QListWidget::item:alternate { background:#f8fafc; }"
            "QListWidget::item:selected { background:#dbeafe; color:#0f172a; }"
        ));
    }
}

void AiDrawingMarkupDialog::loadSceneIntoUi(const AiDrawingScene &scene, bool resetView)
{
    mSyncingUi = true;
    mScene = scene;

    mTitleLabel->setText(QStringLiteral("📐 %1").arg(scene.displayTitle));
    mLayoutCombo->clear();
    int activeIdx = 0;
    for (int i = 0; i < scene.availableLayouts.size(); ++i) {
        const auto &l = scene.availableLayouts.at(i);
        const QString lbl = l.isPaperSpace
            ? tr("%1 [Лист · %2]").arg(l.name).arg(l.entityCount)
            : tr("%1 [Модель · %2]").arg(l.name).arg(l.entityCount);
        mLayoutCombo->addItem(lbl, l.name);
        if (l.name.compare(scene.layoutName, Qt::CaseInsensitive) == 0) activeIdx = i;
    }
    if (mLayoutCombo->count() > 0) mLayoutCombo->setCurrentIndex(activeIdx);

    resetTileState();
    if (mFullExtentsBtn) {
        mFullExtentsBtn->setVisible(scene.boundsTrimmed || mFullExtents);
        if (scene.boundsTrimmed) {
            mFullExtentsBtn->setToolTip(
                tr("Автоматически отсечены дальние выбросы (%1 шт.), чтобы чертёж занимал весь экран. "
                   "Нажмите, чтобы показать полные границы вместе с выбросами.")
                    .arg(scene.trimmedOutliersCount));
        }
    }
    mCanvas->setScene(scene, resetView);
    mCanvas->setAnnotations(mItems, mSelectedIndex);
    for (const auto &lay : scene.layers) {
        auto it = std::find_if(mKnownLayers.begin(), mKnownLayers.end(), [&](const AiDrawingLayerInfo &k) {
            return k.name.compare(lay.name, Qt::CaseInsensitive) == 0;
        });
        if (it == mKnownLayers.end()) mKnownLayers.append(lay);
        else *it = lay;
    }
    rebuildLayersMenu();
    applyOsnapQueryToCanvas();
    updateSceneMetaLabel();
    mSyncingUi = false;
    if (!resetView) {
        onCanvasViewportChanged();
    }
}

void AiDrawingMarkupDialog::updateSceneMetaLabel()
{
    if (!mSceneMetaLabel) return;
    QString meta = tr("%1×%2 px · CAD-объектов: %3")
                       .arg(mScene.imageWidth)
                       .arg(mScene.imageHeight)
                       .arg(mScene.pickables.size());
    if (mScene.pickablesTruncated && mScene.pickablesTotal > mScene.pickables.size()) {
        meta += tr(" из %1 (при зуме подгружаются локально)").arg(mScene.pickablesTotal);
    }
    if (!mKnownLayers.isEmpty()) {
        const int visibleLayers = qMax(0, mKnownLayers.size() - mHiddenLayers.size());
        meta += tr(" · слои: %1/%2").arg(visibleLayers).arg(mKnownLayers.size());
    }
    if (mScene.snapPointsTruncated) {
        meta += tr(" · ⚠ Привязки неполные (%1/%2)")
                    .arg(mScene.snapPoints.size())
                    .arg(mScene.snapPointsTotal);
    }
    if (mScene.boundsTrimmed && mScene.trimmedOutliersCount > 0) {
        meta += tr(" · ✂ отсечено выбросов: %1").arg(mScene.trimmedOutliersCount);
    }
    if (mScene.hasProxies) {
        meta += tr(" · ⚠ прокси: %1").arg(mScene.proxyCount);
    }
    if (mDiffOverlay.valid) {
        meta += tr(" · ⚖ Diff: %1").arg(mDiffOverlay.summaryText());
    }
    mSceneMetaLabel->setText(meta);
}

void AiDrawingMarkupDialog::resetTileState()
{
    ++mTileGeneration;
    mTileRequestPending = false;
    if (mTileDebounceTimer) mTileDebounceTimer->stop();
    if (mCanvas) mCanvas->clearHiResTile();
}

void AiDrawingMarkupDialog::onCanvasViewportChanged()
{
    if (mSyncingUi || !mCanvas || !mScene.valid) return;
    if (mScene.sourceFilePath.isEmpty() || !QFileInfo::exists(mScene.sourceFilePath)) return;

    const double dpr = qBound(1.0, devicePixelRatioF(), 2.0);
    const double desiredPpo = mCanvas->zoomScale() * dpr;
    if (desiredPpo <= 1.15) {
        if (mTileDebounceTimer) mTileDebounceTimer->stop();
        mCanvas->setTileRenderingBusy(false);
        return;
    }

    const QRectF visImg = mCanvas->visibleImageRect().intersected(
        QRectF(0.0, 0.0, double(mScene.imageWidth), double(mScene.imageHeight)));
    if (visImg.width() >= 0.5 && visImg.height() >= 0.5 &&
        mCanvas->isViewportCoveredByHdCache(visImg, desiredPpo * 0.72)) {
        // Instant 0ms hit in the multi-resolution LRU tile cache!
        if (mTileDebounceTimer) mTileDebounceTimer->stop();
        mTileRequestPending = false;
        mCanvas->setTileRenderingBusy(false);
        return;
    }

    if (mTileDebounceTimer) {
        mTileDebounceTimer->start();
    }
}

void AiDrawingMarkupDialog::onCanvasViewportChangedImmediate()
{
    if (mSyncingUi || !mCanvas || !mScene.valid) return;
    if (mTileDebounceTimer) mTileDebounceTimer->stop();
    triggerHdTileFetchIfNeeded();
}

void AiDrawingMarkupDialog::onTileDebounceTimeout()
{
    triggerHdTileFetchIfNeeded();
}

void AiDrawingMarkupDialog::triggerHdTileFetchIfNeeded()
{
    if (!mCanvas || !mScene.valid) return;
    if (mScene.sourceFilePath.isEmpty() || !QFileInfo::exists(mScene.sourceFilePath)) return;

    const double dpr = qBound(1.0, devicePixelRatioF(), 2.0);
    const double desiredPpo = mCanvas->zoomScale() * dpr;
    if (desiredPpo <= 1.20) {
        mCanvas->setTileRenderingBusy(false);
        return;
    }

    const QRectF visImg = mCanvas->visibleImageRect().intersected(
        QRectF(0.0, 0.0, double(mScene.imageWidth), double(mScene.imageHeight)));
    if (visImg.width() < 0.5 || visImg.height() < 0.5) return;

    // Instant 0ms cache hit if existing cached HD tile(s) already cover the visible viewport!
    if (mCanvas->isViewportCoveredByHdCache(visImg, desiredPpo * 0.72)) {
        mCanvas->setTileRenderingBusy(false);
        return;
    }

    if (mTileRequestInFlight) {
        mTileRequestPending = true;
        mCanvas->setTileRenderingBusy(true);
        return;
    }

    // Pad visible window by 35% so small panning stays crisp inside the cached tile without re-rendering
    const double padX = visImg.width() * 0.35;
    const double padY = visImg.height() * 0.35;
    const QRectF reqImg = visImg.adjusted(-padX, -padY, padX, padY).intersected(
        QRectF(-20.0, -20.0, double(mScene.imageWidth) + 40.0, double(mScene.imageHeight) + 40.0));
    const QRectF reqWorld = mScene.pixelRectToCanvasWorld(reqImg);
    if (reqWorld.width() < 1e-5 || reqWorld.height() < 1e-5) return;

    const int maxPx = qBound(1000, int(std::round(qMax(mCanvas->width(), mCanvas->height()) * 1.25 * dpr)), 2000);

    QJsonObject args = mExtraRenderArgs;
    args.insert(QStringLiteral("file_path"), mScene.sourceFilePath);
    args.insert(QStringLiteral("layout"), mScene.layoutName);
    args.insert(QStringLiteral("world_bbox"), QJsonArray{reqWorld.left(), reqWorld.top(), reqWorld.right(), reqWorld.bottom()});
    args.insert(QStringLiteral("max_px"), maxPx);
    args.insert(QStringLiteral("image_format"), QStringLiteral("bmp"));
    args.insert(QStringLiteral("units_per_mm"), mScene.unitsPerMm);
    args.insert(QStringLiteral("show_grid"), mShowGrid);
    args.insert(QStringLiteral("plot_style"), mMonochrome ? QStringLiteral("monochrome") : QStringLiteral("color"));
    args.insert(QStringLiteral("include_pickables"), mScene.pickablesTruncated);
    args.insert(QStringLiteral("include_snap_points"), true);
    args.insert(QStringLiteral("max_pickables"), 4000);
    if (mSceneTempDir && mSceneTempDir->isValid()) {
        args.insert(QStringLiteral("output_dir"), mSceneTempDir->path());
    }

    mTileRequestInFlight = true;
    mTileRequestPending = false;
    mCanvas->setTileRenderingBusy(true);

    const quint64 gen = mTileGeneration;
    // Copy lightweight scene transform metadata for parsing off the GUI thread
    AiDrawingScene sceneMeta;
    sceneMeta.valid = mScene.valid;
    sceneMeta.isPaperSpace = mScene.isPaperSpace;
    sceneMeta.worldBounds = mScene.worldBounds;
    sceneMeta.scale = mScene.scale;
    sceneMeta.offsetX = mScene.offsetX;
    sceneMeta.offsetY = mScene.offsetY;
    sceneMeta.imageWidth = mScene.imageWidth;
    sceneMeta.imageHeight = mScene.imageHeight;

    QPointer<AiDrawingMarkupDialog> self(this);
    QThread *worker = QThread::create([self, args, gen, sceneMeta]() {
        const QJsonObject resp = AiDwgEngine::renderDwgInteractiveTile(args);
        AiDrawingSceneTile tile;
        QImage img;
        if (resp.value(QStringLiteral("ok")).toBool()) {
            tile = AiDrawingSceneTile::fromJson(resp.value(QStringLiteral("result")).toObject(), sceneMeta);
            if (tile.valid) {
                img.load(tile.imagePath);
                QFile::remove(tile.imagePath); // Temp BMP already decoded in RAM; leave zero temp clutter!
            }
        }
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, gen, tile, img]() {
            if (!self) return;
            self->mTileRequestInFlight = false;
            if (gen == self->mTileGeneration && tile.valid && !img.isNull() && self->mCanvas) {
                self->mCanvas->addHiResTile(img, tile.overviewPixelRect, tile.pixelsPerOverviewPx);
                if (!tile.pickables.isEmpty()) {
                    const int added = self->mScene.mergeTilePickables(tile.pickables);
                    self->mCanvas->mergeTilePickables(tile.pickables);
                    if (added > 0) self->updateSceneMetaLabel();
                }
                if (!tile.snapPoints.isEmpty() || tile.snapPointsTruncated) {
                    self->mScene.mergeTileSnapPoints(tile);
                    self->mCanvas->mergeTileSnapPoints(tile);
                }
            } else if (self->mCanvas) {
                self->mCanvas->setTileRenderingBusy(false);
            }
            if (self->mTileRequestPending) {
                self->mTileRequestPending = false;
                self->triggerHdTileFetchIfNeeded();
            }
        }, Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void AiDrawingMarkupDialog::setSceneControlsEnabled(bool enabled)
{
    if (mLayoutCombo) mLayoutCombo->setEnabled(enabled);
    if (mMonochromeBtn) mMonochromeBtn->setEnabled(enabled);
    if (mGridBtn) mGridBtn->setEnabled(enabled);
    if (mFullExtentsBtn) mFullExtentsBtn->setEnabled(enabled);
}

void AiDrawingMarkupDialog::reloadScene(const QString &layoutName, bool monochrome, bool showGrid, bool resetView)
{
    if (mScene.sourceFilePath.isEmpty() && mScene.sourcePlotId <= 0) return;

    QJsonObject args = mExtraRenderArgs;
    if (!mScene.sourceFilePath.isEmpty()) {
        args.insert(QStringLiteral("file_path"), mScene.sourceFilePath);
        if (mScene.sourcePlotId > 0) args.insert(QStringLiteral("_orig_plot_id"), mScene.sourcePlotId);
    } else if (mScene.sourcePlotId > 0) {
        args.insert(QStringLiteral("plot_id"), mScene.sourcePlotId);
    }
    args.insert(QStringLiteral("layout"), layoutName);
    args.insert(QStringLiteral("max_px"), 3000);
    args.insert(QStringLiteral("show_grid"), showGrid);
    args.insert(QStringLiteral("full_extents"), mFullExtents);
    args.insert(QStringLiteral("plot_style"), monochrome ? QStringLiteral("monochrome") : QStringLiteral("color"));
    if (mSceneTempDir && mSceneTempDir->isValid()) {
        args.insert(QStringLiteral("output_dir"), mSceneTempDir->path());
    }

    const quint64 loadGen = ++mSceneLoadGeneration;
    mSceneReloadInFlight = true;
    resetTileState();
    setSceneControlsEnabled(false);
    if (mCanvas) mCanvas->setTileRenderingBusy(true);

    const QString srcPath = mScene.sourceFilePath;
    const int srcPlotId = mScene.sourcePlotId;
    const QString dispTitle = mScene.displayTitle;
    QPointer<AiDrawingMarkupDialog> self(this);

    QThread *worker = QThread::create([self, args, loadGen, resetView, srcPath, srcPlotId, dispTitle]() {
        const QJsonObject resp = AiDwgEngine::renderDwgInteractiveScene(args);
        AiDrawingScene nextScene;
        QString errMsg;
        if (resp.value(QStringLiteral("ok")).toBool()) {
            nextScene = AiDrawingScene::fromJson(
                resp.value(QStringLiteral("result")).toObject(),
                srcPath,
                srcPlotId,
                dispTitle);
            if (!nextScene.valid) {
                errMsg = tr("Не удалось загрузить отрендеренную сцену листа.");
            }
        } else {
            errMsg = resp.value(QStringLiteral("error")).toString();
        }

        if (!self) return;
        QMetaObject::invokeMethod(self, [self, loadGen, resetView, nextScene, errMsg]() {
            if (!self || loadGen != self->mSceneLoadGeneration) return;
            self->mSceneReloadInFlight = false;
            self->setSceneControlsEnabled(true);
            if (self->mCanvas) self->mCanvas->setTileRenderingBusy(false);

            if (!nextScene.valid) {
                if (!errMsg.isEmpty()) {
                    QMessageBox::warning(self, tr("Ошибка рендеринга листа"), errMsg);
                }
                emit self->sceneReloadFinished(false);
                return;
            }

            // Reproject existing annotations accurately via world coordinates when style/grid changes on the SAME layout
            // (so toggling Grid — which changes marginPx from 24 to 48 — never shifts annotations by 24 pixels!).
            const AiDrawingScene oldScene = self->mScene;
            const bool sameLayout = nextScene.layoutName.compare(oldScene.layoutName, Qt::CaseInsensitive) == 0;
            QRectF preservedWorldView;
            if (!resetView && sameLayout && self->mCanvas && oldScene.valid) {
                preservedWorldView = oldScene.pixelRectToCanvasWorld(self->mCanvas->visibleImageRect());
            }

            if (sameLayout && !self->mItems.isEmpty() && oldScene.valid) {
                auto remapPt = [&](const QPointF &pt) -> QPointF {
                    return nextScene.canvasWorldToPixel(oldScene.pixelToCanvasWorld(pt));
                };
                auto remapRect = [&](const QRectF &r) -> QRectF {
                    if (r.isNull()) return r;
                    return QRectF(remapPt(r.topLeft()), remapPt(r.bottomRight())).normalized();
                };
                for (auto &it : self->mItems) {
                    it.pixelRect = remapRect(it.pixelRect);
                    it.pixelAnchor = remapPt(it.pixelAnchor);
                    it.pixelTarget = remapPt(it.pixelTarget);
                    for (QPointF &pt : it.pixelPolygon) pt = remapPt(pt);
                    for (auto &me : it.matchedEntities) {
                        me.entity.pixelBounds = remapRect(me.entity.pixelBounds);
                    }
                }
            }

            self->loadSceneIntoUi(nextScene, resetView);
            if (self->mDiffOverlay.valid && sameLayout) {
                for (auto &z : self->mDiffOverlay.zones) {
                    if (!z.worldBounds.isNull()) {
                        nextScene.mapNativeModelRectToPixel(z.worldBounds, z.pixelBounds);
                    }
                }
                if (self->mCanvas) self->mCanvas->setDiffOverlay(self->mDiffOverlay);
                self->updateSceneMetaLabel();
            }
            if (!resetView && sameLayout && self->mCanvas &&
                preservedWorldView.width() > 1e-6 && preservedWorldView.height() > 1e-6) {
                const QPointF pTL = nextScene.canvasWorldToPixel(QPointF(preservedWorldView.left(), preservedWorldView.bottom()));
                const QPointF pBR = nextScene.canvasWorldToPixel(QPointF(preservedWorldView.right(), preservedWorldView.top()));
                const QRectF nextVisImg = QRectF(pTL, pBR).normalized();
                if (nextVisImg.width() > 1.0 && nextVisImg.height() > 1.0) {
                    self->mCanvas->zoomToImageRect(nextVisImg);
                }
            }
            emit self->sceneReloadFinished(true);
        }, Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void AiDrawingMarkupDialog::onLayoutComboChanged(int index)
{
    if (mSyncingUi || index < 0) return;
    const QString targetLayout = mLayoutCombo->itemData(index).toString();
    if (targetLayout.isEmpty() || targetLayout.compare(mScene.layoutName, Qt::CaseInsensitive) == 0) return;

    if (!mItems.isEmpty()) {
        const auto ans = QMessageBox::question(
            this,
            tr("Смена листа чертежа"),
            tr("На текущем листе «%1» есть %2 помет(ок). При переключении на лист «%3» пометки текущего листа будут очищены. Продолжить?")
                .arg(mScene.layoutName).arg(mItems.size()).arg(targetLayout));
        if (ans != QMessageBox::Yes) {
            mSyncingUi = true;
            for (int i = 0; i < mLayoutCombo->count(); ++i) {
                if (mLayoutCombo->itemData(i).toString().compare(mScene.layoutName, Qt::CaseInsensitive) == 0) {
                    mLayoutCombo->setCurrentIndex(i);
                    break;
                }
            }
            mSyncingUi = false;
            return;
        }
        mItems.clear();
        mUndoStack.clear();
        mRedoStack.clear();
        mSelectedIndex = -1;
        syncUiFromItems(-1);
    }

    reloadScene(targetLayout, mMonochrome, mShowGrid, true);
}

void AiDrawingMarkupDialog::onPlotStyleToggled(bool monochrome)
{
    if (mSyncingUi) return;
    mMonochrome = monochrome;
    reloadScene(mScene.layoutName, mMonochrome, mShowGrid, false);
}

void AiDrawingMarkupDialog::onGridToggled(bool showGrid)
{
    if (mSyncingUi) return;
    mShowGrid = showGrid;
    reloadScene(mScene.layoutName, mMonochrome, mShowGrid, false);
}

void AiDrawingMarkupDialog::onFullExtentsToggled(bool fullExtents)
{
    if (mSyncingUi) return;
    if (!mItems.isEmpty()) {
        const auto ans = QMessageBox::question(
            this,
            tr("Изменение границ листа"),
            tr("При переключении границ отображения существующие пометки (%1) будут сброшены. Продолжить?").arg(mItems.size()));
        if (ans != QMessageBox::Yes) {
            mSyncingUi = true;
            mFullExtentsBtn->setChecked(!fullExtents);
            mSyncingUi = false;
            return;
        }
        mItems.clear();
        mUndoStack.clear();
        mRedoStack.clear();
        mSelectedIndex = -1;
        syncUiFromItems(-1);
    }
    mFullExtents = fullExtents;
    reloadScene(mScene.layoutName, mMonochrome, mShowGrid, true);
}

void AiDrawingMarkupDialog::onHoverEntitiesToggled(bool enabled)
{
    if (mCanvas) mCanvas->setShowEntityHover(enabled);
}

void AiDrawingMarkupDialog::onOsnapToggled(bool enabled)
{
    if (mCanvas) mCanvas->setOsnapEnabled(enabled);
}

void AiDrawingMarkupDialog::onOsnapFilterChanged()
{
    applyOsnapQueryToCanvas();
}

void AiDrawingMarkupDialog::setOsnapMode(int modeIndex)
{
    if (!mOsnapModeCombo) return;
    if (modeIndex >= 0 && modeIndex < mOsnapModeCombo->count()) {
        mOsnapModeCombo->setCurrentIndex(modeIndex);
    }
}

int AiDrawingMarkupDialog::osnapMode() const
{
    return mOsnapModeCombo ? mOsnapModeCombo->currentIndex() : 0;
}

void AiDrawingMarkupDialog::setOsnapSpaceFilter(const QString &spaceCode)
{
    if (!mOsnapSpaceCombo) return;
    const QString norm = spaceCode.trimmed().toUpper();
    for (int i = 0; i < mOsnapSpaceCombo->count(); ++i) {
        if (mOsnapSpaceCombo->itemData(i).toString().compare(norm, Qt::CaseInsensitive) == 0) {
            mOsnapSpaceCombo->setCurrentIndex(i);
            return;
        }
    }
}

QStringList AiDrawingMarkupDialog::activeDynamicSnapKinds() const
{
    const QString code = mOsnapModeCombo ? mOsnapModeCombo->currentData().toString() : QStringLiteral("keypoints");
    if (code == QLatin1String("projections")) {
        return {QStringLiteral("nearest"), QStringLiteral("perpendicular")};
    }
    if (code == QLatin1String("intersection")) {
        return {QStringLiteral("intersection")};
    }
    if (code == QLatin1String("all")) {
        return {QStringLiteral("endpoint"), QStringLiteral("midpoint"), QStringLiteral("center"),
                QStringLiteral("insertion"), QStringLiteral("nearest"), QStringLiteral("perpendicular"),
                QStringLiteral("intersection")};
    }
    return {QStringLiteral("endpoint"), QStringLiteral("midpoint"), QStringLiteral("center"), QStringLiteral("insertion")};
}

void AiDrawingMarkupDialog::applyOsnapQueryToCanvas()
{
    if (!mCanvas) return;
    AiDrawingSnapQuery q;
    const QString sp = mOsnapSpaceCombo ? mOsnapSpaceCombo->currentData().toString() : QString();
    if (sp == QLatin1String("P")) q.spaceFilter = AiDrawingSnapSpaceFilter::PaperSpace;
    else if (sp == QLatin1String("M")) q.spaceFilter = AiDrawingSnapSpaceFilter::ModelSpace;
    else q.spaceFilter = AiDrawingSnapSpaceFilter::Any;
    q.requiredDocumentRevision = mScene.documentSha256;
    mCanvas->setOsnapQuery(q);
}

void AiDrawingMarkupDialog::onLayerMenuAboutToShow()
{
    rebuildLayersMenu();
}

void AiDrawingMarkupDialog::rebuildLayersMenu()
{
    if (!mLayersMenu) return;
    mLayersMenu->clear();
    if (mKnownLayers.isEmpty()) {
        QAction *emptyAct = mLayersMenu->addAction(tr("(Нет данных о слоях)"));
        emptyAct->setEnabled(false);
        return;
    }

    QAction *showAllAct = mLayersMenu->addAction(tr("Показать все слои"));
    connect(showAllAct, &QAction::triggered, this, [this]() {
        setHiddenLayers(QStringList(), true);
    });

    QSet<QString> hiddenLower;
    for (const QString &h : mHiddenLayers) hiddenLower.insert(h.toLower());

    QAction *invertAct = mLayersMenu->addAction(tr("Инвертировать слои"));
    connect(invertAct, &QAction::triggered, this, [this]() {
        QSet<QString> curHidden;
        for (const QString &h : mHiddenLayers) curHidden.insert(h.toLower());
        QStringList nextHidden;
        for (const AiDrawingLayerInfo &lay : mKnownLayers) {
            if (!curHidden.contains(lay.name.toLower())) {
                nextHidden.append(lay.name);
            }
        }
        setHiddenLayers(nextHidden, true);
    });

    int xrefCount = 0;
    bool allXrefsHidden = true;
    for (const AiDrawingLayerInfo &lay : mKnownLayers) {
        if (lay.name.contains(QLatin1Char('|'))) {
            ++xrefCount;
            if (!hiddenLower.contains(lay.name.toLower())) {
                allXrefsHidden = false;
            }
        }
    }
    QAction *xrefToggleAct = mLayersMenu->addAction(
        (xrefCount > 0 && allXrefsHidden) ? tr("Показать XRef-подложки") : tr("Скрыть XRef-подложки"));
    xrefToggleAct->setEnabled(xrefCount > 0);
    connect(xrefToggleAct, &QAction::triggered, this, [this, allXrefsHidden]() {
        setXrefLayersHidden(!allXrefsHidden, true);
    });

    QMenu *isolateMenu = mLayersMenu->addMenu(tr("Изолировать слой"));
    mLayersMenu->addSeparator();

    auto makeSwatchIcon = [](const QString &colorHex) {
        QPixmap pm(10, 10);
        QColor c(colorHex);
        if (!c.isValid()) c = QColor(QStringLiteral("#64748b"));
        pm.fill(c);
        return QIcon(pm);
    };

    for (const AiDrawingLayerInfo &lay : mKnownLayers) {
        const QIcon swIcon = makeSwatchIcon(lay.colorHex);
        const QString title = lay.name.contains(QLatin1Char('|'))
            ? tr("%1 (%2 · XRef)").arg(lay.name).arg(lay.entityCount)
            : tr("%1 (%2)").arg(lay.name).arg(lay.entityCount);
        QAction *act = mLayersMenu->addAction(swIcon, title);
        act->setCheckable(true);
        const bool isVisible = !hiddenLower.contains(lay.name.toLower());
        act->setChecked(isVisible);
        const QString layerName = lay.name;
        connect(act, &QAction::triggered, this, [this, layerName](bool checked) {
            QStringList next = mHiddenLayers;
            if (checked) {
                for (int i = next.size() - 1; i >= 0; --i) {
                    if (next.at(i).compare(layerName, Qt::CaseInsensitive) == 0) next.removeAt(i);
                }
            } else if (!next.contains(layerName, Qt::CaseInsensitive)) {
                next.append(layerName);
            }
            setHiddenLayers(next, true);
        });

        QAction *isoAct = isolateMenu->addAction(swIcon, lay.name);
        connect(isoAct, &QAction::triggered, this, [this, layerName]() {
            isolateLayer(layerName, true);
        });
    }
    if (mLayersBtn) {
        const int hiddenCnt = mHiddenLayers.size();
        mLayersBtn->setText(hiddenCnt > 0 ? tr("🗂 Слои (скрыто: %1)").arg(hiddenCnt) : tr("🗂 Слои"));
    }
}

void AiDrawingMarkupDialog::setHiddenLayers(const QStringList &layerNames, bool reloadNow)
{
    mHiddenLayers.clear();
    for (const QString &l : layerNames) {
        const QString t = l.trimmed();
        if (!t.isEmpty() && !mHiddenLayers.contains(t, Qt::CaseInsensitive)) {
            mHiddenLayers.append(t);
        }
    }
    if (mHiddenLayers.isEmpty()) {
        mExtraRenderArgs.remove(QStringLiteral("hidden_layers"));
    } else {
        mExtraRenderArgs.insert(QStringLiteral("hidden_layers"), QJsonArray::fromStringList(mHiddenLayers));
    }
    rebuildLayersMenu();
    updateSceneMetaLabel();
    if (reloadNow && !mScene.sourceFilePath.isEmpty() && QFileInfo::exists(mScene.sourceFilePath)) {
        reloadScene(mScene.layoutName, mMonochrome, mShowGrid, false);
    }
}

QStringList AiDrawingMarkupDialog::visibleLayers() const
{
    QSet<QString> hiddenLower;
    for (const QString &h : mHiddenLayers) hiddenLower.insert(h.toLower());
    QStringList out;
    for (const AiDrawingLayerInfo &lay : mKnownLayers) {
        if (!hiddenLower.contains(lay.name.toLower())) {
            out.append(lay.name);
        }
    }
    return out;
}

bool AiDrawingMarkupDialog::isolateLayer(const QString &layerName, bool reloadNow)
{
    const QString target = layerName.trimmed();
    if (target.isEmpty()) return false;
    bool found = false;
    QStringList toHide;
    for (const AiDrawingLayerInfo &lay : mKnownLayers) {
        if (lay.name.compare(target, Qt::CaseInsensitive) == 0) {
            found = true;
        } else {
            toHide.append(lay.name);
        }
    }
    if (!found) return false;
    setHiddenLayers(toHide, reloadNow);
    return true;
}

int AiDrawingMarkupDialog::setXrefLayersHidden(bool hide, bool reloadNow)
{
    QStringList matched;
    for (const AiDrawingLayerInfo &lay : mKnownLayers) {
        if (lay.name.contains(QLatin1Char('|'))) {
            matched.append(lay.name);
        }
    }
    if (matched.isEmpty()) return 0;

    QStringList next = mHiddenLayers;
    if (hide) {
        for (const QString &xn : matched) {
            if (!next.contains(xn, Qt::CaseInsensitive)) {
                next.append(xn);
            }
        }
    } else {
        for (int i = next.size() - 1; i >= 0; --i) {
            if (matched.contains(next.at(i), Qt::CaseInsensitive)) {
                next.removeAt(i);
            }
        }
    }
    setHiddenLayers(next, reloadNow);
    return matched.size();
}

QString AiDrawingMarkupDialog::sceneMetaText() const
{
    return mSceneMetaLabel ? mSceneMetaLabel->text() : QString();
}

bool AiDrawingMarkupDialog::queryDynamicSnapsAtWorldPoint(const QPointF &worldPt,
                                                          double radius,
                                                          const QStringList &kinds,
                                                          AiDrawingDynamicSnapResult *outResult,
                                                          QString *errOut) const
{
    if (mScene.sourceFilePath.isEmpty() || !QFileInfo::exists(mScene.sourceFilePath)) {
        if (errOut) *errOut = tr("Файл чертежа недоступен для динамической привязки.");
        return false;
    }
    const QStringList effectiveKinds = kinds.isEmpty() ? activeDynamicSnapKinds() : kinds;
    QJsonObject args{
        {QStringLiteral("file_path"), mScene.sourceFilePath},
        {QStringLiteral("layout"), mScene.layoutName.isEmpty() ? QStringLiteral("Model") : mScene.layoutName},
        {QStringLiteral("center"), QJsonArray{worldPt.x(), worldPt.y()}},
        {QStringLiteral("radius"), radius},
        {QStringLiteral("kinds"), QJsonArray::fromStringList(effectiveKinds)}
    };
    const QString sp = mOsnapSpaceCombo ? mOsnapSpaceCombo->currentData().toString() : QString();
    if (!sp.isEmpty()) {
        args.insert(QStringLiteral("space"), sp);
        if (sp == QLatin1String("P")) args.insert(QStringLiteral("include_viewports"), true);
    } else if (mScene.isPaperSpace) {
        args.insert(QStringLiteral("space"), QStringLiteral("P"));
        args.insert(QStringLiteral("include_viewports"), true);
    }
    if (!mScene.documentSha256.isEmpty()) {
        args.insert(QStringLiteral("expected_sha256"), mScene.documentSha256);
    }

    const QJsonObject resp = AiDwgEngine::queryDwgSnaps(args);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        if (errOut) *errOut = resp.value(QStringLiteral("error")).toString();
        return false;
    }
    const AiDrawingDynamicSnapResult parsed = AiDrawingDynamicSnapResult::fromJson(resp.value(QStringLiteral("result")).toObject());
    QString valErr;
    if (!parsed.validateAgainstScene(mScene, &valErr)) {
        if (errOut) *errOut = valErr;
        return false;
    }
    if (outResult) *outResult = parsed;
    return true;
}

void AiDrawingMarkupDialog::onToolButtonClicked(int toolId)
{
    if (!mCanvas) return;
    const auto tool = static_cast<AiDrawingMarkupCanvas::Tool>(toolId);
    mCanvas->setTool(tool);
    if (tool == AiDrawingMarkupCanvas::Tool::MoveVector) {
        mCatGroup->button(int(AiDrawingMarkupItem::Category::Move))->setChecked(true);
        mCanvas->setActiveCategory(AiDrawingMarkupItem::Category::Move);
    }
}

void AiDrawingMarkupDialog::onCategoryButtonClicked(int catId)
{
    if (mCanvas) mCanvas->setActiveCategory(static_cast<AiDrawingMarkupItem::Category>(catId));
}

void AiDrawingMarkupDialog::pushUndoSnapshot()
{
    mUndoStack.append(mItems);
    if (mUndoStack.size() > 50) mUndoStack.removeFirst();
    mRedoStack.clear();
    updateActionButtonsState();
}

void AiDrawingMarkupDialog::onUndoClicked()
{
    if (mUndoStack.isEmpty()) return;
    mRedoStack.append(mItems);
    mItems = mUndoStack.takeLast();
    syncUiFromItems(qMin(mSelectedIndex, mItems.size() - 1));
}

void AiDrawingMarkupDialog::onRedoClicked()
{
    if (mRedoStack.isEmpty()) return;
    mUndoStack.append(mItems);
    mItems = mRedoStack.takeLast();
    syncUiFromItems(qMin(mSelectedIndex, mItems.size() - 1));
}

void AiDrawingMarkupDialog::onClearAllClicked()
{
    if (mItems.isEmpty()) return;
    pushUndoSnapshot();
    mItems.clear();
    syncUiFromItems(-1);
}

void AiDrawingMarkupDialog::onCanvasAnnotationCreated(const AiDrawingMarkupItem &item)
{
    pushUndoSnapshot();
    AiDrawingMarkupItem copy = item;
    copy.id = mNextItemId++;
    mItems.append(copy);
    syncUiFromItems(mItems.size() - 1, true);
}

void AiDrawingMarkupDialog::onCanvasAnnotationSelected(int index)
{
    mSelectedIndex = (index >= 0 && index < mItems.size()) ? index : -1;
    mSyncingUi = true;
    mAnnList->setCurrentRow(mSelectedIndex);
    mSyncingUi = false;
    updateInspectorForSelection();
}

void AiDrawingMarkupDialog::onCanvasAnnotationDoubleClicked(int index)
{
    onCanvasAnnotationSelected(index);
    if (mSelectedIndex >= 0 && mCommentEdit) {
        mCommentEdit->setFocus();
        mCommentEdit->selectAll();
    }
}

void AiDrawingMarkupDialog::onCanvasEntityToggledInSelected(int pickableIndex)
{
    if (mSelectedIndex < 0 || mSelectedIndex >= mItems.size()) return;
    if (pickableIndex < 0 || pickableIndex >= mScene.pickables.size()) return;

    pushUndoSnapshot();
    auto &it = mItems[mSelectedIndex];
    const auto &pk = mScene.pickables.at(pickableIndex);

    int existing = -1;
    for (int i = 0; i < it.matchedEntities.size(); ++i) {
        if (it.matchedEntities.at(i).entity.handle == pk.handle &&
            it.matchedEntities.at(i).entity.space == pk.space) {
            existing = i;
            break;
        }
    }
    if (existing >= 0) {
        it.matchedEntities[existing].included = !it.matchedEntities[existing].included;
    } else {
        it.matchedEntities.append(AiDrawingMatchedEntity{pk, true});
    }
    if (it.shape == AiDrawingMarkupItem::ShapeKind::EntityPick) {
        AiDrawingMarkupExporter::resolveCadContext(mScene, it, true);
    }
    syncUiFromItems(mSelectedIndex, false);
}

void AiDrawingMarkupDialog::onCanvasZoomChanged(double scale)
{
    if (mZoomLabel) {
        mZoomLabel->setText(QStringLiteral("%1%").arg(int(std::round(scale * 100.0))));
    }
}

void AiDrawingMarkupDialog::onCanvasMeasurementUpdated(const QString &measureText)
{
    const bool hasMeas = !measureText.trimmed().isEmpty();
    if (mInsertMeasureBtn) {
        mInsertMeasureBtn->setVisible(hasMeas);
        if (hasMeas) {
            mInsertMeasureBtn->setText(tr("📏 Вставить: %1").arg(measureText));
        }
    }
    if (mPinMeasureBtn) {
        mPinMeasureBtn->setVisible(hasMeas);
    }
}

void AiDrawingMarkupDialog::onInsertMeasurementClicked()
{
    if (!mCanvas || !mCommentEdit) return;
    const QString m = mCanvas->lastMeasurementText().trimmed();
    if (m.isEmpty()) return;
    if (mSelectedIndex >= 0) {
        const QString cur = mCommentEdit->toPlainText().trimmed();
        mCommentEdit->setPlainText(cur.isEmpty() ? m : (cur + QStringLiteral(" ") + m));
        mCommentEdit->setFocus();
    } else if (mGeneralNoteEdit) {
        const QString cur = mGeneralNoteEdit->toPlainText().trimmed();
        mGeneralNoteEdit->setPlainText(cur.isEmpty() ? m : (cur + QStringLiteral(" ") + m));
        mGeneralNoteEdit->setFocus();
    }
}

void AiDrawingMarkupDialog::onPinMeasurementClicked()
{
    pinLastMeasurementToAgent();
}

QList<AiDrawingMeasurement> AiDrawingMarkupDialog::measurements() const
{
    return mCanvas ? mCanvas->measurements() : QList<AiDrawingMeasurement>{};
}

bool AiDrawingMarkupDialog::measureWorldSpan(const QPointF &worldStart,
                                             const QPointF &worldEnd,
                                             AiDrawingMeasurement *outMeasurement)
{
    if (!mCanvas || !mCanvas->setRulerWorldPoints(worldStart, worldEnd)) {
        return false;
    }
    if (outMeasurement) {
        *outMeasurement = mCanvas->lastMeasurement();
    }
    return true;
}

bool AiDrawingMarkupDialog::pinLastMeasurementToAgent(const QString &comment, AiDrawingMarkupItem::Category cat)
{
    if (!mCanvas || !mScene.valid) return false;
    const AiDrawingMeasurement meas = mCanvas->lastMeasurement();
    if (!meas.valid) return false;

    AiDrawingMarkupItem item;
    item.id = mNextItemId++;
    item.shape = AiDrawingMarkupItem::ShapeKind::CalloutArrow;
    item.category = cat;
    item.pixelAnchor = meas.endImg;
    item.pixelTarget = meas.startImg;
    const QString summary = meas.formattedSummary();
    item.comment = comment.trimmed().isEmpty()
        ? tr("Проверить размер: %1").arg(summary)
        : QStringLiteral("%1 (%2)").arg(comment.trimmed(), summary);

    AiDrawingMarkupExporter::resolveCadContext(mScene, item, false);
    item.worldAnchor = meas.endWorld;
    item.worldTarget = meas.startWorld;
    if (!meas.space.isEmpty()) item.space = meas.space;
    if (!meas.viewportHandle.isEmpty()) item.viewportHandle = meas.viewportHandle;

    pushUndoSnapshot();
    mItems.append(item);
    syncUiFromItems(mItems.size() - 1, false);
    return true;
}

void AiDrawingMarkupDialog::onCompareDiffClicked()
{
    const QString initialDir = !mScene.sourceFilePath.isEmpty()
        ? QFileInfo(mScene.sourceFilePath).absolutePath()
        : QString();
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Выберите базовую ревизию DWG/DXF для сравнения"),
        initialDir,
        tr("Чертежи DWG/DXF (*.dwg *.dxf);;Все файлы (*.*)"));
    if (path.trimmed().isEmpty()) return;

    QString err;
    if (!loadDiffAgainstFile(path, &err) && !err.isEmpty()) {
        QMessageBox::warning(this, tr("Ошибка сравнения DWG"), err);
    }
}

void AiDrawingMarkupDialog::onPinDiffZonesClicked()
{
    convertDiffZonesToAnnotations();
}

void AiDrawingMarkupDialog::onClearDiffClicked()
{
    clearDiffOverlay();
}

bool AiDrawingMarkupDialog::loadDiffAgainstFile(const QString &otherDwgPath, QString *errOut)
{
    if (!mScene.valid || mScene.sourceFilePath.isEmpty() || !QFileInfo::exists(mScene.sourceFilePath)) {
        if (errOut) *errOut = tr("Исходный файл чертежа недоступен для сравнения.");
        return false;
    }
    const QString trimmedOther = otherDwgPath.trimmed();
    const QString otherAbs = QFileInfo(trimmedOther).absoluteFilePath();
    if (trimmedOther.isEmpty() || !QFileInfo::exists(otherAbs)) {
        if (errOut) *errOut = tr("Файл для сравнения не найден: %1").arg(otherDwgPath);
        return false;
    }

    const QString outDir = (mSceneTempDir && mSceneTempDir->isValid())
        ? mSceneTempDir->path()
        : (mMediaOutputDir.trimmed().isEmpty() ? QDir::tempPath() : mMediaOutputDir);
    QDir().mkpath(outDir);

    QJsonObject args{
        {QStringLiteral("file_old"), QDir::toNativeSeparators(otherAbs)},
        {QStringLiteral("file_new"), QDir::toNativeSeparators(QFileInfo(mScene.sourceFilePath).absoluteFilePath())},
        {QStringLiteral("layout"), mScene.isPaperSpace ? mScene.layoutName : QStringLiteral("Model")},
        {QStringLiteral("render_diff_png"), true},
        {QStringLiteral("output_png"), QDir::toNativeSeparators(QDir(outDir).filePath(QStringLiteral("studio_diff.png")))}
    };
    const QJsonObject resp = AiDwgEngine::diffDwgDrawings(args);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        if (errOut) *errOut = resp.value(QStringLiteral("error")).toString();
        return false;
    }

    const AiDrawingDiffOverlay ov = AiDrawingDiffOverlay::fromDiffJson(
        resp.value(QStringLiteral("result")).toObject(),
        mScene,
        otherAbs,
        mScene.sourceFilePath);
    if (!ov.valid) {
        if (errOut) *errOut = tr("Не удалось разобрать отчёт сравнения DWG.");
        return false;
    }

    mDiffOverlay = ov;
    mExtraRenderArgs.insert(QStringLiteral("diff_summary"), mDiffOverlay.summaryText());
    if (mCanvas) {
        mCanvas->setDiffOverlay(mDiffOverlay);
        mCanvas->setDiffOverlayVisible(true);
    }
    if (mPinDiffZonesBtn) mPinDiffZonesBtn->setVisible(!mDiffOverlay.zones.isEmpty());
    if (mClearDiffBtn) mClearDiffBtn->setVisible(true);
    updateSceneMetaLabel();
    return true;
}

void AiDrawingMarkupDialog::clearDiffOverlay()
{
    mDiffOverlay = AiDrawingDiffOverlay{};
    mExtraRenderArgs.remove(QStringLiteral("diff_summary"));
    if (mCanvas) mCanvas->clearDiffOverlay();
    if (mPinDiffZonesBtn) mPinDiffZonesBtn->setVisible(false);
    if (mClearDiffBtn) mClearDiffBtn->setVisible(false);
    updateSceneMetaLabel();
}

int AiDrawingMarkupDialog::convertDiffZonesToAnnotations(const QString &prefix)
{
    if (!mScene.valid || !mDiffOverlay.valid || mDiffOverlay.zones.isEmpty()) return 0;
    const QString pfx = prefix.trimmed();
    pushUndoSnapshot();
    int created = 0;
    for (const AiDrawingDiffZone &z : mDiffOverlay.zones) {
        AiDrawingMarkupItem item;
        item.id = mNextItemId++;
        item.shape = AiDrawingMarkupItem::ShapeKind::RectBox;
        item.category = (z.deletedCount > 0 && z.addedCount == 0 && z.modifiedCount == 0)
            ? AiDrawingMarkupItem::Category::Delete
            : (z.addedCount > 0 && z.deletedCount == 0 && z.modifiedCount == 0
                   ? AiDrawingMarkupItem::Category::Add
                   : AiDrawingMarkupItem::Category::Modify);

        QRectF pxR = z.pixelBounds.normalized();
        if (pxR.isNull() && !z.worldBounds.isNull()) {
            mScene.mapNativeModelRectToPixel(z.worldBounds, pxR);
        }
        if (pxR.width() < 12.0) pxR.adjust(-6.0, 0.0, 6.0, 0.0);
        if (pxR.height() < 12.0) pxR.adjust(0.0, -6.0, 0.0, 6.0);
        item.pixelRect = pxR;

        QString desc = QStringLiteral("Зона #Δ%1: %2").arg(z.zoneId).arg(z.summary);
        if (!pfx.isEmpty()) desc = pfx + QStringLiteral(" ") + desc;
        if (!z.sampleDetails.isEmpty()) {
            const QStringList samp = z.sampleDetails.mid(0, 3);
            desc += QStringLiteral(" — ") + samp.join(QStringLiteral("; "));
        }
        item.comment = desc;

        AiDrawingMarkupExporter::resolveCadContext(mScene, item, false);
        if (!z.worldBounds.isNull()) item.worldBounds = z.worldBounds;
        mItems.append(item);
        ++created;
    }
    if (created > 0) {
        syncUiFromItems(mItems.size() - 1, false);
    }
    return created;
}

bool AiDrawingMarkupDialog::pinWorldPointToAgent(const QPointF &worldPt,
                                                 const QString &comment,
                                                 AiDrawingMarkupItem::Category cat)
{
    if (!mScene.valid) return false;
    QPointF px;
    if (!mScene.mapNativeModelPointToPixel(worldPt, px)) return false;

    AiDrawingMarkupItem item;
    item.id = mNextItemId++;
    item.shape = AiDrawingMarkupItem::ShapeKind::CalloutArrow;
    item.category = cat;
    item.pixelAnchor = px;
    item.pixelTarget = px + QPointF(24.0, -24.0);
    item.comment = comment.trimmed().isEmpty()
        ? QStringLiteral("Точка [%1, %2]").arg(mScene.formatCoord(worldPt.x()), mScene.formatCoord(worldPt.y()))
        : comment.trimmed();

    AiDrawingMarkupExporter::resolveCadContext(mScene, item, false);
    item.worldAnchor = worldPt;

    pushUndoSnapshot();
    mItems.append(item);
    syncUiFromItems(mItems.size() - 1, false);
    return true;
}

bool AiDrawingMarkupDialog::pinPickableEntityToAgent(const QString &handleOrIndex,
                                                     const QString &comment,
                                                     AiDrawingMarkupItem::Category cat)
{
    const QString rawKey = handleOrIndex.trimmed();
    if (!mScene.valid || rawKey.isEmpty() || mScene.pickables.isEmpty()) return false;

    const QString hdlKey = rawKey.startsWith(QLatin1Char('#')) ? rawKey.mid(1).trimmed() : rawKey;
    int matchIdx = -1;
    for (int i = 0; i < mScene.pickables.size(); ++i) {
        if (mScene.pickables.at(i).handle.compare(hdlKey, Qt::CaseInsensitive) == 0) {
            matchIdx = i;
            break;
        }
    }
    if (matchIdx < 0) {
        bool okInt = false;
        const int idx = rawKey.toInt(&okInt);
        if (okInt && idx >= 0 && idx < mScene.pickables.size()) {
            matchIdx = idx;
        }
    }
    if (matchIdx < 0) return false;

    const AiDrawingPickable &pk = mScene.pickables.at(matchIdx);
    AiDrawingMarkupItem item;
    item.id = mNextItemId++;
    item.shape = AiDrawingMarkupItem::ShapeKind::EntityPick;
    item.category = cat;
    item.matchedEntities.append(AiDrawingMatchedEntity{pk, true});
    item.pixelRect = pk.pixelBounds;
    item.comment = comment.trimmed().isEmpty()
        ? QStringLiteral("Объект #%1 (%2)").arg(pk.handle, pk.shortTitle())
        : comment.trimmed();

    AiDrawingMarkupExporter::resolveCadContext(mScene, item, true);
    pushUndoSnapshot();
    mItems.append(item);
    syncUiFromItems(mItems.size() - 1, false);
    return true;
}

AiDrawingMarkupSubmission AiDrawingMarkupDialog::buildSubmissionPreview(bool includeVisionImages) const
{
    const QString outDir = !mMediaOutputDir.trimmed().isEmpty()
        ? mMediaOutputDir
        : ((mSceneTempDir && mSceneTempDir->isValid()) ? mSceneTempDir->path() : QDir::tempPath());
    const QString genNote = mGeneralNoteEdit ? mGeneralNoteEdit->toPlainText() : QString();
    const bool normCheck = mNormCheckAfterChk ? mNormCheckAfterChk->isChecked() : false;
    const QString plotStyle = mMonochrome ? QStringLiteral("monochrome") : QStringLiteral("color");

    return AiDrawingMarkupExporter::buildSubmission(
        mScene,
        mItems,
        genNote,
        normCheck,
        includeVisionImages,
        includeVisionImages,
        outDir,
        plotStyle,
        mExtraRenderArgs);
}

void AiDrawingMarkupDialog::syncUiFromItems(int selectRow, bool focusComment)
{
    mSelectedIndex = (selectRow >= 0 && selectRow < mItems.size()) ? selectRow : -1;
    rebuildAnnotationsList(mSelectedIndex);
    if (mCanvas) mCanvas->setAnnotations(mItems, mSelectedIndex);
    updateInspectorForSelection();
    updateActionButtonsState();

    if (focusComment && mSelectedIndex >= 0 && mCommentEdit) {
        mCommentEdit->setFocus();
    }
}

void AiDrawingMarkupDialog::rebuildAnnotationsList(int selectRow)
{
    mSyncingUi = true;
    mAnnList->clear();
    mListHeaderLabel->setText(tr("Список правок (%1)").arg(mItems.size()));

    for (int i = 0; i < mItems.size(); ++i) {
        const auto &it = mItems.at(i);
        QString txt = it.comment.trimmed().simplified();
        if (txt.isEmpty()) txt = tr("(введите комментарий…)");
        if (txt.size() > 54) txt = txt.left(51) + QStringLiteral("…");

        QString subtitle = AiDrawingMarkupItem::shapeNameRu(it.shape);
        if (it.shape == AiDrawingMarkupItem::ShapeKind::MoveVector) {
            subtitle = formatDeltaShort(it.worldDelta, mScene.unitsLabel);
        } else if (it.shape == AiDrawingMarkupItem::ShapeKind::Polygon && it.worldPolygon.size() >= 3) {
            subtitle = formatPolygonShort(it, mScene.unitsLabel);
            if (it.includedEntityCount() > 0) subtitle += tr(" · %1 CAD").arg(it.includedEntityCount());
        } else if (it.includedEntityCount() > 0) {
            subtitle += tr(" · %1 CAD").arg(it.includedEntityCount());
        }

        const QString rowLabel = QStringLiteral("#%1  %2\n      %3")
                                     .arg(i + 1)
                                     .arg(txt, subtitle);
        auto *li = new QListWidgetItem(rowLabel, mAnnList);
        QPixmap dot(12, 12);
        dot.fill(Qt::transparent);
        {
            QPainter dp(&dot);
            dp.setRenderHint(QPainter::Antialiasing, true);
            dp.setPen(Qt::NoPen);
            dp.setBrush(AiDrawingMarkupItem::categoryColor(it.category));
            dp.drawEllipse(1, 1, 10, 10);
        }
        li->setIcon(QIcon(dot));
    }

    if (selectRow >= 0 && selectRow < mAnnList->count()) {
        mAnnList->setCurrentRow(selectRow);
    }
    mSyncingUi = false;
}

void AiDrawingMarkupDialog::onAnnotationsListRowChanged(int row)
{
    if (mSyncingUi) return;
    mSelectedIndex = (row >= 0 && row < mItems.size()) ? row : -1;
    if (mCanvas) {
        mCanvas->setSelectedAnnotation(mSelectedIndex);
        if (mSelectedIndex >= 0) mCanvas->focusOnAnnotation(mSelectedIndex);
    }
    updateInspectorForSelection();
}

void AiDrawingMarkupDialog::updateInspectorForSelection()
{
    mSyncingUi = true;
    const bool hasSel = (mSelectedIndex >= 0 && mSelectedIndex < mItems.size());
    mDeleteAnnBtn->setEnabled(hasSel);
    mSelectedCatCombo->setEnabled(hasSel);
    mCommentEdit->setEnabled(hasSel);
    mEntitiesList->setEnabled(hasSel);

    if (!hasSel) {
        mInspectorTitleLabel->setText(tr("Параметры правки"));
        mCommentEdit->clear();
        mCadContextLabel->setText(tr("Подсказка: выберите инструмент «Объект [S]», «Область [R]», «Полигон [P]», «Обвести [L]» или «Перенести [M]» и отметьте нужную зону на чертеже."));
        mEntitiesHeaderLabel->setText(tr("Объекты CAD в зоне:"));
        mEntitiesList->clear();
        mSyncingUi = false;
        return;
    }

    const auto &it = mItems.at(mSelectedIndex);
    mInspectorTitleLabel->setText(tr("Правка #%1 · %2")
                                      .arg(mSelectedIndex + 1)
                                      .arg(AiDrawingMarkupItem::shapeNameRu(it.shape)));

    const int catIdx = mSelectedCatCombo->findData(int(it.category));
    if (catIdx >= 0) mSelectedCatCombo->setCurrentIndex(catIdx);

    if (mCommentEdit->toPlainText() != it.comment) {
        mCommentEdit->setPlainText(it.comment);
    }

    // Build CAD context summary line
    QStringList ctx;
    const QString spStr = (it.space == QLatin1String("P"))
        ? tr("Лист (%1)").arg(mScene.layoutName)
        : (it.viewportHandle.isEmpty()
               ? tr("ModelSpace")
               : tr("ModelSpace (ВЭ #%1, %2)").arg(it.viewportHandle, it.viewportScale));
    ctx << tr("Пространство: <b>%1</b>").arg(spStr.toHtmlEscaped());
    if (it.shape == AiDrawingMarkupItem::ShapeKind::MoveVector) {
        ctx << tr("Вектор: <b>%1</b>").arg(formatDeltaShort(it.worldDelta, mScene.unitsLabel).toHtmlEscaped());
    } else if (it.shape == AiDrawingMarkupItem::ShapeKind::Polygon && it.worldPolygon.size() >= 3) {
        ctx << tr("Контур: <b>%1</b> · P = %2 %3")
                   .arg(formatPolygonShort(it, mScene.unitsLabel).toHtmlEscaped(),
                        mScene.formatCoord(it.worldPerimeter),
                        mScene.unitsLabel);
        ctx << tr("BBox: [%1, %2 .. %3, %4] %5")
                   .arg(mScene.formatCoord(it.worldBounds.left()),
                        mScene.formatCoord(it.worldBounds.top()),
                        mScene.formatCoord(it.worldBounds.right()),
                        mScene.formatCoord(it.worldBounds.bottom()),
                        mScene.unitsLabel);
    } else if (it.worldBounds.width() > 1e-4 || it.worldBounds.height() > 1e-4) {
        ctx << tr("BBox: [%1, %2 .. %3, %4] %5")
                   .arg(mScene.formatCoord(it.worldBounds.left()),
                        mScene.formatCoord(it.worldBounds.top()),
                        mScene.formatCoord(it.worldBounds.right()),
                        mScene.formatCoord(it.worldBounds.bottom()),
                        mScene.unitsLabel);
    } else {
        ctx << tr("Точка: [%1, %2] %3")
                   .arg(mScene.formatCoord(it.worldAnchor.x()),
                        mScene.formatCoord(it.worldAnchor.y()),
                        mScene.unitsLabel);
    }
    mCadContextLabel->setText(ctx.join(QStringLiteral("<br>")));

    mEntitiesList->clear();
    mEntitiesHeaderLabel->setText(tr("Объекты CAD (%1 из %2 · Ctrl+Клик добавить):")
                                      .arg(it.includedEntityCount())
                                      .arg(it.matchedEntities.size()));
    for (int i = 0; i < it.matchedEntities.size(); ++i) {
        const auto &me = it.matchedEntities.at(i);
        const QString lbl = QStringLiteral("%1  [%2]")
                                .arg(me.entity.shortTitle(), me.entity.layer);
        auto *ei = new QListWidgetItem(lbl, mEntitiesList);
        ei->setFlags(ei->flags() | Qt::ItemIsUserCheckable);
        ei->setCheckState(me.included ? Qt::Checked : Qt::Unchecked);
        ei->setToolTip(me.entity.detailTooltip(mScene.unitsLabel));
        ei->setData(Qt::UserRole, i);
    }

    mSyncingUi = false;
}

void AiDrawingMarkupDialog::onSelectedCategoryComboChanged(int index)
{
    if (mSyncingUi || mSelectedIndex < 0 || mSelectedIndex >= mItems.size() || index < 0) return;
    pushUndoSnapshot();
    mItems[mSelectedIndex].category = static_cast<AiDrawingMarkupItem::Category>(mSelectedCatCombo->itemData(index).toInt());
    if (mCanvas) mCanvas->setAnnotations(mItems, mSelectedIndex);
    rebuildAnnotationsList(mSelectedIndex);
}

void AiDrawingMarkupDialog::onSelectedCommentChanged()
{
    if (mSyncingUi || mSelectedIndex < 0 || mSelectedIndex >= mItems.size()) return;
    mItems[mSelectedIndex].comment = mCommentEdit->toPlainText();
    // Do NOT call mCanvas->setAnnotations() here: canvas does not render comment text,
    // so repainting the 3000px overview + HD zoom tiles on every keystroke caused severe typing lag!
    if (QListWidgetItem *li = mAnnList->item(mSelectedIndex)) {
        const auto &it = mItems.at(mSelectedIndex);
        QString txt = it.comment.trimmed().simplified();
        if (txt.isEmpty()) txt = tr("(введите комментарий…)");
        if (txt.size() > 54) txt = txt.left(51) + QStringLiteral("…");
        QString subtitle = AiDrawingMarkupItem::shapeNameRu(it.shape);
        if (it.shape == AiDrawingMarkupItem::ShapeKind::MoveVector) {
            subtitle = formatDeltaShort(it.worldDelta, mScene.unitsLabel);
        } else if (it.shape == AiDrawingMarkupItem::ShapeKind::Polygon && it.worldPolygon.size() >= 3) {
            subtitle = formatPolygonShort(it, mScene.unitsLabel);
            if (it.includedEntityCount() > 0) subtitle += tr(" · %1 CAD").arg(it.includedEntityCount());
        } else if (it.includedEntityCount() > 0) {
            subtitle += tr(" · %1 CAD").arg(it.includedEntityCount());
        }
        const QString nextText = QStringLiteral("#%1  %2\n      %3").arg(mSelectedIndex + 1).arg(txt, subtitle);
        if (li->text() != nextText) {
            li->setText(nextText);
        }
    }
}

void AiDrawingMarkupDialog::onEntityCheckItemChanged(QListWidgetItem *item)
{
    if (mSyncingUi || !item || mSelectedIndex < 0 || mSelectedIndex >= mItems.size()) return;
    const int eIdx = item->data(Qt::UserRole).toInt();
    auto &it = mItems[mSelectedIndex];
    if (eIdx < 0 || eIdx >= it.matchedEntities.size()) return;

    it.matchedEntities[eIdx].included = (item->checkState() == Qt::Checked);
    if (it.shape == AiDrawingMarkupItem::ShapeKind::EntityPick) {
        AiDrawingMarkupExporter::resolveCadContext(mScene, it, true);
    }
    mEntitiesHeaderLabel->setText(tr("Объекты CAD (%1 из %2 · Ctrl+Клик добавить):")
                                      .arg(it.includedEntityCount())
                                      .arg(it.matchedEntities.size()));
    if (mCanvas) mCanvas->setAnnotations(mItems, mSelectedIndex);
}

void AiDrawingMarkupDialog::onDeleteSelectedAnnotation()
{
    if (mSelectedIndex < 0 || mSelectedIndex >= mItems.size()) return;
    pushUndoSnapshot();
    mItems.removeAt(mSelectedIndex);
    const int nextRow = mItems.isEmpty() ? -1 : qMin(mSelectedIndex, mItems.size() - 1);
    syncUiFromItems(nextRow);
}

void AiDrawingMarkupDialog::updateActionButtonsState()
{
    const bool hasWork = !mItems.isEmpty() || (mGeneralNoteEdit && !mGeneralNoteEdit->toPlainText().trimmed().isEmpty());
    if (mSendBtn) {
        if (mSendBtn->isEnabled() != hasWork) mSendBtn->setEnabled(hasWork);
        const QString wantText = mItems.isEmpty()
            ? tr("🚀 Отправить ИИ-агенту")
            : tr("🚀 Отправить ИИ-агенту (%1)").arg(mItems.size());
        if (mSendBtn->text() != wantText) mSendBtn->setText(wantText);
    }
    if (mInsertChatBtn && mInsertChatBtn->isEnabled() != hasWork) mInsertChatBtn->setEnabled(hasWork);
    if (mExportPngBtn && mExportPngBtn->isEnabled() != !mItems.isEmpty()) mExportPngBtn->setEnabled(!mItems.isEmpty());
    if (mUndoBtn && mUndoBtn->isEnabled() != !mUndoStack.isEmpty()) mUndoBtn->setEnabled(!mUndoStack.isEmpty());
    if (mRedoBtn && mRedoBtn->isEnabled() != !mRedoStack.isEmpty()) mRedoBtn->setEnabled(!mRedoStack.isEmpty());
    if (mClearBtn && mClearBtn->isEnabled() != !mItems.isEmpty()) mClearBtn->setEnabled(!mItems.isEmpty());
}

void AiDrawingMarkupDialog::onExportPngClicked()
{
    if (mItems.isEmpty() || !mCanvas || mCanvas->baseImage().isNull()) return;
    const QString defaultName = QFileInfo(mScene.displayTitle).completeBaseName() + QStringLiteral("_markup.png");
    const QString path = QFileDialog::getSaveFileName(this, tr("Сохранить карту правок как PNG"),
                                                      defaultName, tr("PNG изображения (*.png)"));
    if (path.isEmpty()) return;

    const QImage annotated = AiDrawingMarkupExporter::renderAnnotatedOverview(mCanvas->baseImage(), mScene, mItems, true);
    if (annotated.isNull() || !annotated.save(path, "PNG")) {
        QMessageBox::warning(this, tr("Ошибка сохранения"), tr("Не удалось сохранить PNG: %1").arg(path));
    }
}

void AiDrawingMarkupDialog::onInsertToChatClicked()
{
    finalizeAndAccept(false);
}

void AiDrawingMarkupDialog::onSendToAgentClicked()
{
    finalizeAndAccept(true);
}

void AiDrawingMarkupDialog::finalizeAndAccept(bool sendImmediately)
{
    // Warn softly if there are markups with completely empty comments (except pure Delete / MoveVector which are self-explanatory)
    QStringList emptyNums;
    for (int i = 0; i < mItems.size(); ++i) {
        const auto &it = mItems.at(i);
        if (it.comment.trimmed().isEmpty() &&
            it.category != AiDrawingMarkupItem::Category::Delete &&
            it.shape != AiDrawingMarkupItem::ShapeKind::MoveVector) {
            emptyNums << QStringLiteral("#%1").arg(i + 1);
        }
    }
    if (!emptyNums.isEmpty() && mGeneralNoteEdit->toPlainText().trimmed().isEmpty()) {
        const auto ans = QMessageBox::question(
            this,
            tr("Пустые комментарии к пометкам"),
            tr("У пометок %1 не заполнено текстовое описание. Всё равно отправить ИИ-агенту?")
                .arg(emptyNums.join(QStringLiteral(", "))));
        if (ans != QMessageBox::Yes) {
            return;
        }
    }

    const QString outDir = mMediaOutputDir.trimmed().isEmpty()
        ? (mSceneTempDir ? mSceneTempDir->path() : QDir::tempPath())
        : mMediaOutputDir;

    const QString genNote = mGeneralNoteEdit ? mGeneralNoteEdit->toPlainText() : QString();
    const bool normCheck = mNormCheckAfterChk ? mNormCheckAfterChk->isChecked() : false;
    const bool incVision = mIncludeVisionChk ? mIncludeVisionChk->isChecked() : true;
    const QString plotStyle = mMonochrome ? QStringLiteral("monochrome") : QStringLiteral("color");

    // Run overview + HD vector zoom crop rendering on a background thread so UI stays responsive
    QPointer<AiDrawingMarkupDialog> self(this);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    auto builtSub = std::make_shared<AiDrawingMarkupSubmission>();
    {
        QEventLoop waitLoop;
        const AiDrawingScene sceneCopy = mScene;
        const QList<AiDrawingMarkupItem> itemsCopy = mItems;
        const QJsonObject extraArgsCopy = mExtraRenderArgs;
        QThread *worker = QThread::create([builtSub, sceneCopy, itemsCopy, genNote, normCheck, incVision, outDir, plotStyle, extraArgsCopy]() {
            *builtSub = AiDrawingMarkupExporter::buildSubmission(
                sceneCopy,
                itemsCopy,
                genNote,
                normCheck,
                incVision,
                incVision,
                outDir,
                plotStyle,
                extraArgsCopy);
        });
        QObject::connect(worker, &QThread::finished, &waitLoop, &QEventLoop::quit);
        worker->start();
        waitLoop.exec(QEventLoop::ExcludeUserInputEvents);
        worker->wait();
        delete worker;
    }
    QApplication::restoreOverrideCursor();
    if (!self) {
        return;
    }
    mSubmission = *builtSub;

    if (!mSubmission.ok) {
        QMessageBox::warning(this, tr("Не удалось сформировать задание"), mSubmission.error);
        return;
    }
    mSubmission.sendImmediately = sendImmediately;
    accept();
}

bool AiDrawingMarkupDialog::isTextInputFocused() const
{
    QWidget *fw = focusWidget();
    return qobject_cast<QPlainTextEdit *>(fw) != nullptr || qobject_cast<QLineEdit *>(fw) != nullptr;
}

bool AiDrawingMarkupDialog::eventFilter(QObject *watched, QEvent *event)
{
    if ((watched == mCommentEdit || watched == mGeneralNoteEdit) && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
            ke->modifiers().testFlag(Qt::ControlModifier)) {
            if (mSendBtn && mSendBtn->isEnabled()) {
                onSendToAgentClicked();
                return true;
            }
        }
        if (ke->key() == Qt::Key_Escape) {
            if (mCanvas) mCanvas->setFocus();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void AiDrawingMarkupDialog::keyPressEvent(QKeyEvent *event)
{
    // Ctrl+Enter submits from anywhere
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
        event->modifiers().testFlag(Qt::ControlModifier)) {
        if (mSendBtn && mSendBtn->isEnabled()) {
            onSendToAgentClicked();
            return;
        }
    }

    if (isTextInputFocused()) {
        QDialog::keyPressEvent(event);
        return;
    }

    if (event->matches(QKeySequence::Undo)) { onUndoClicked(); return; }
    if (event->matches(QKeySequence::Redo)) { onRedoClicked(); return; }

    auto selectTool = [&](AiDrawingMarkupCanvas::Tool t) {
        if (auto *btn = mToolGroup->button(int(t))) {
            btn->setChecked(true);
            onToolButtonClicked(int(t));
        }
    };

    switch (event->key()) {
    case Qt::Key_S: selectTool(AiDrawingMarkupCanvas::Tool::SmartPick); return;
    case Qt::Key_R: selectTool(AiDrawingMarkupCanvas::Tool::RectBox); return;
    case Qt::Key_P: selectTool(AiDrawingMarkupCanvas::Tool::Polygon); return;
    case Qt::Key_L: selectTool(AiDrawingMarkupCanvas::Tool::FreehandLasso); return;
    case Qt::Key_A: selectTool(AiDrawingMarkupCanvas::Tool::CalloutArrow); return;
    case Qt::Key_M: selectTool(AiDrawingMarkupCanvas::Tool::MoveVector); return;
    case Qt::Key_T: selectTool(AiDrawingMarkupCanvas::Tool::Ruler); return;
    case Qt::Key_Z: selectTool(AiDrawingMarkupCanvas::Tool::ZoomBox); return;
    case Qt::Key_H: selectTool(AiDrawingMarkupCanvas::Tool::Pan); return;
    case Qt::Key_O:
        if (mOsnapBtn) mOsnapBtn->toggle();
        return;
    case Qt::Key_F:
    case Qt::Key_0:
        if (mCanvas) mCanvas->fitToWindow();
        return;
    case Qt::Key_1:
        if (mCanvas) mCanvas->resetTo100();
        return;
    case Qt::Key_Plus:
    case Qt::Key_Equal:
        if (mCanvas) mCanvas->zoomIn();
        return;
    case Qt::Key_Minus:
        if (mCanvas) mCanvas->zoomOut();
        return;
    case Qt::Key_Delete:
    case Qt::Key_Backspace:
        if (mCanvas && mCanvas->isDrawingPolygon()) {
            return;
        }
        if (mSelectedIndex >= 0) {
            onDeleteSelectedAnnotation();
            return;
        }
        break;
    default:
        break;
    }

    QDialog::keyPressEvent(event);
}
