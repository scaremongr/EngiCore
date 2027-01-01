#include "AiArtifactPreviewPane.h"
#include "AiChatDockWidget.h"
#include "AiDialogTheme.h"
#include "AiHostBridge.h"

#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"
#include "AiIfc3dViewerWidget.h"
#include "AiMarkdownViewer.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiRasterToCadVectorizer.h"
#include "documents/AiWordDocumentModel.h"

#include <QApplication>
#include <QBuffer>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QLibrary>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPdfDocument>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabBar>
#include <QTextBrowser>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>

/// Zoomable / pannable image canvas with an optional rubber-band region selection.
class PreviewCanvas final : public QWidget
{
public:
    explicit PreviewCanvas(QWidget *parent = nullptr) : QWidget(parent)
    {
        setObjectName(QStringLiteral("aiPreviewCanvas"));
        setMinimumSize(200, 160);
        setFocusPolicy(Qt::StrongFocus);
    }

    std::function<void(const QRectF &)> onRegionSelected;

    void setImage(const QImage &img, bool keepView)
    {
        const bool sameSize = img.size() == mImage.size();
        mImage = img;
        if (!keepView || !sameSize) mFit = true;
        update();
    }
    const QImage &image() const { return mImage; }

    void fitToView()
    {
        mFit = true;
        update();
    }
    void setSelecting(bool on)
    {
        mSelecting = on;
        setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
        if (!on) mRegion = QRectF();
        update();
    }
    bool isSelecting() const { return mSelecting; }
    void setRegion(const QRectF &imageRect)
    {
        mRegion = imageRect;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), palette().color(QPalette::AlternateBase));
        if (mImage.isNull()) return;
        if (mFit) applyFit();
        p.setRenderHint(QPainter::SmoothPixmapTransform, mScale < 2.0);
        p.drawImage(QRectF(mOffset, QSizeF(mImage.size()) * mScale), mImage);
        if (!mRegion.isEmpty()) {
            const QRectF r(mOffset + mRegion.topLeft() * mScale, mRegion.size() * mScale);
            p.setPen(QPen(QColor(234, 88, 12), 2));
            p.setBrush(QColor(249, 115, 22, 45));
            p.drawRect(r);
        }
    }
    void wheelEvent(QWheelEvent *e) override
    {
        const double factor = std::pow(1.15, e->angleDelta().y() / 120.0);
        const double next = qBound(0.02, mScale * factor, 40.0);
        const QPointF anchor = toImage(e->position());
        mFit = false;
        mScale = next;
        mOffset = e->position() - anchor * mScale;
        update();
        e->accept();
    }
    void mousePressEvent(QMouseEvent *e) override
    {
        mLast = e->pos();
        if (mSelecting && e->button() == Qt::LeftButton && !mImage.isNull()) {
            mDragStart = toImage(e->position());
            mDragging = true;
            mRegion = QRectF();
        }
        e->accept();
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (mDragging) {
            mRegion = QRectF(mDragStart, toImage(e->position())).normalized().intersected(QRectF(mImage.rect()));
            update();
        } else if (e->buttons() & (Qt::LeftButton | Qt::MiddleButton | Qt::RightButton)) {
            mFit = false;
            mOffset += QPointF(e->pos() - mLast);
            update();
        }
        mLast = e->pos();
        e->accept();
    }
    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (mDragging) {
            mDragging = false;
            // Ignore accidental clicks: require a visibly dragged rectangle.
            if (mRegion.width() * mScale >= 6 && mRegion.height() * mScale >= 6) {
                if (onRegionSelected) onRegionSelected(mRegion);
            } else {
                mRegion = QRectF();
                update();
            }
        }
        e->accept();
    }
    void mouseDoubleClickEvent(QMouseEvent *) override { fitToView(); }

private:
    QPointF toImage(const QPointF &w) const { return (w - mOffset) / mScale; }
    void applyFit()
    {
        const double sx = width() / double(mImage.width());
        const double sy = height() / double(mImage.height());
        mScale = std::max(0.02, std::min(sx, sy) * 0.98);
        mOffset = QPointF((width() - mImage.width() * mScale) / 2, (height() - mImage.height() * mScale) / 2);
    }

    QImage mImage;
    double mScale = 1.0;
    QPointF mOffset;
    bool mFit = true;
    bool mSelecting = false;
    bool mDragging = false;
    QPointF mDragStart;
    QPoint mLast;
    QRectF mRegion;
};

namespace {

constexpr int kDebounceMs = 250;
constexpr int kMaxTrackedFiles = 64;

bool ensurePdfModule(QString *err)
{
#ifdef Q_OS_WIN
#ifdef QT_DEBUG
    const QString name = QStringLiteral("Qt6Pdfd");
#else
    const QString name = QStringLiteral("Qt6Pdf");
#endif
    if (!QLibrary(name).load()) { // delay-loaded DLL: never call into it when it is absent
        *err = AiArtifactPreviewPane::tr("Модуль %1.dll не найден, просмотр PDF недоступен.").arg(name);
        return false;
    }
#else
    Q_UNUSED(err);
#endif
    return true;
}

/// Loads from memory so the preview never keeps the agent's output file locked.
bool openPdf(const QString &path, QByteArray &bytes, QBuffer &buffer, QPdfDocument &doc, QString *err)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        *err = f.errorString();
        return false;
    }
    bytes = f.readAll();
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    doc.load(&buffer);
    if (doc.status() != QPdfDocument::Status::Ready || doc.pageCount() <= 0) {
        *err = AiArtifactPreviewPane::tr("PDF повреждён, защищён паролем или ещё записывается.");
        return false;
    }
    return true;
}

QImage renderPdfPage(QPdfDocument &doc, int page0, double longSidePx)
{
    const QSizeF pt = doc.pagePointSize(page0);
    const double k = longSidePx / std::max(1.0, std::max(pt.width(), pt.height()));
    const QImage page = doc.render(page0, (pt * k).toSize().expandedTo(QSize(1, 1)));
    if (page.isNull()) return page;
    QImage out(page.size(), QImage::Format_RGB32); // PDF pages have a transparent background
    out.fill(Qt::white);
    QPainter p(&out);
    p.drawImage(0, 0, page);
    return out;
}

QString docxHtml(const AiWordDocumentModel &model)
{
    constexpr int kMaxBlocks = 600;
    QString html;
    int count = 0;
    for (const AiWordBlock &b : model.mainBody.blocks) {
        if (++count > kMaxBlocks) {
            html += QStringLiteral("<p><i>%1</i></p>")
                        .arg(AiArtifactPreviewPane::tr("Показано начало документа (%1 блоков из %2).")
                                 .arg(kMaxBlocks).arg(model.mainBody.blocks.size()));
            break;
        }
        if (b.kind == AiWordBlock::Kind::Table) {
            html += QStringLiteral("<table border='1' cellspacing='0' cellpadding='4'>");
            for (const AiWordTableRow &row : b.table.rows) {
                html += QStringLiteral("<tr>");
                for (const AiWordTableCell &c : row.cells) {
                    html += QStringLiteral("<td colspan='%1'>%2</td>")
                                .arg(std::max(1, c.gridSpan)).arg(c.plainText().toHtmlEscaped());
                }
                html += QStringLiteral("</tr>");
            }
            html += QStringLiteral("</table>");
            continue;
        }
        const QString text = b.plainText().toHtmlEscaped();
        if (text.trimmed().isEmpty()) continue;
        const int level = b.kind == AiWordBlock::Kind::Paragraph ? b.paragraph.headingLevel : 0;
        html += level > 0 ? QStringLiteral("<h%1>%2</h%1>").arg(qBound(1, level, 6)).arg(text)
                          : QStringLiteral("<p>%1</p>").arg(text);
    }
    return html;
}

QJsonArray toBbox(const QRectF &r)
{
    return {r.left(), r.top(), r.right(), r.bottom()};
}

QString bboxText(const QRectF &r)
{
    return QStringLiteral("[%1, %2, %3, %4]")
        .arg(r.left(), 0, 'f', 1).arg(r.top(), 0, 'f', 1).arg(r.right(), 0, 'f', 1).arg(r.bottom(), 0, 'f', 1);
}

AiPreviewRegion captureDwg(const QString &path, const AiDrawingScene &scene, const QRectF &px,
                           const QImage &overview, const QString &workDir, const QString &outPng)
{
    AiPreviewRegion out;
    const QRectF canvas = scene.pixelRectToCanvasWorld(px);
    QRectF native;
    QString space, vpHandle, vpScale;
    scene.mapPixelRectToNativeWorld(px, native, space, vpHandle, vpScale);

    // A vector re-render keeps small text legible; the overview crop is only a fallback.
    QImage crop;
    const QJsonObject tile = AiDwgEngine::renderDwgInteractiveTile(QJsonObject{
        {QStringLiteral("file_path"), path},
        {QStringLiteral("layout"), scene.layoutName},
        {QStringLiteral("world_bbox"), toBbox(canvas)},
        {QStringLiteral("output_dir"), workDir},
        {QStringLiteral("include_pickables"), false},
        {QStringLiteral("max_px"), 1600}});
    if (tile.value(QStringLiteral("ok")).toBool()) {
        crop.load(tile.value(QStringLiteral("result")).toObject().value(QStringLiteral("image_path")).toString());
    }
    if (crop.isNull()) crop = overview.copy(px.toAlignedRect());
    if (crop.isNull() || !crop.save(outPng, "PNG")) {
        out.error = AiArtifactPreviewPane::tr("Не удалось сохранить фрагмент чертежа.");
        return out;
    }

    const bool model = space != QLatin1String("P");
    const QString queryLayout = model ? QStringLiteral("Model") : scene.layoutName;
    QStringList lines;
    lines << QStringLiteral("[ DWG: %1, лист «%2», пространство: %3, bbox=%4%5 ]")
                 .arg(QDir::toNativeSeparators(path), scene.layoutName,
                      model ? QStringLiteral("Model") : QStringLiteral("Paper"), bboxText(native),
                      vpScale.isEmpty() ? QString() : QStringLiteral(", видовой экран %1 М %2").arg(vpHandle, vpScale));

    const QJsonObject resp = AiDwgEngine::queryDwgSpatial(QJsonObject{
        {QStringLiteral("file_path"), path},
        {QStringLiteral("layout"), queryLayout},
        {QStringLiteral("bbox"), toBbox(native)},
        {QStringLiteral("max_results"), 60}});
    if (resp.value(QStringLiteral("ok")).toBool()) {
        const QJsonObject res = resp.value(QStringLiteral("result")).toObject();
        const QJsonArray items = res.value(QStringLiteral("items")).toArray();
        lines << QStringLiteral("Объектов в рамке: %1, показано: %2")
                     .arg(res.value(QStringLiteral("matched_count")).toInt()).arg(items.size());
        for (const QJsonValue &v : items) {
            const QJsonObject o = v.toObject();
            const QString text = o.value(QStringLiteral("text")).toString().simplified().left(80);
            lines << QStringLiteral("- #%1 %2, слой «%3»%4")
                         .arg(o.value(QStringLiteral("handle")).toString(), o.value(QStringLiteral("type")).toString(),
                              o.value(QStringLiteral("layer")).toString(),
                              text.isEmpty() ? QString() : QStringLiteral(", текст: «%1»").arg(text));
        }
    } else {
        lines << QStringLiteral("Список объектов не получен: %1").arg(resp.value(QStringLiteral("error")).toString());
    }
    out.ok = true;
    out.pngPath = outPng;
    out.contextText = lines.join(QLatin1Char('\n'));
    return out;
}

AiPreviewRegion capturePdf(const QString &path, int page, const QRectF &px, const QSize &viewSize,
                           const QString &outPng)
{
    AiPreviewRegion out;
    if (!ensurePdfModule(&out.error)) return out;
    QByteArray bytes;
    QBuffer buffer;
    QPdfDocument doc;
    if (!openPdf(path, bytes, buffer, doc, &out.error)) return out;
    if (page < 1 || page > doc.pageCount()) {
        out.error = AiArtifactPreviewPane::tr("В обновлённом PDF нет страницы %1.").arg(page);
        return out;
    }

    // Re-render so the crop is about 1400 px wide, within a bounded full-page size.
    const double viewLong = std::max(viewSize.width(), viewSize.height());
    const double boost = qBound(1.0, 1400.0 / std::max(1.0, std::max(px.width(), px.height())), 6000.0 / viewLong);
    const QImage full = renderPdfPage(doc, page - 1, viewLong * std::max(1.0, boost));
    const double kx = full.width() / double(viewSize.width());
    const double ky = full.height() / double(viewSize.height());
    const QImage crop = full.copy(QRectF(px.x() * kx, px.y() * ky, px.width() * kx, px.height() * ky).toAlignedRect());
    if (crop.isNull() || !crop.save(outPng, "PNG")) {
        out.error = AiArtifactPreviewPane::tr("Не удалось сохранить фрагмент PDF.");
        return out;
    }

    const QSizeF pt = doc.pagePointSize(page - 1);
    const double sx = pt.width() / viewSize.width();
    const double sy = pt.height() / viewSize.height();
    QStringList lines;
    lines << QStringLiteral("[ стр. %1, rect=[%2,%3,%4,%5] ]").arg(page)
                 .arg(px.x() * sx, 0, 'f', 1).arg(px.y() * sy, 0, 'f', 1)
                 .arg(px.width() * sx, 0, 'f', 1).arg(px.height() * sy, 0, 'f', 1);
    lines << QStringLiteral("PDF: %1 (rect в пунктах от левого верхнего угла страницы)").arg(QDir::toNativeSeparators(path));

    AiPdfReadRequest req;
    req.filePath = path;
    req.pageRange = QString::number(page);
    req.cropNormalizedRect = AiPdfDocumentReader::renderedPixelToNormalized(
        px, viewSize, AiPdfDocumentReader::detectPdfPageRotation(bytes, page - 1));
    AiPdfReadResult res;
    QString text;
    if (AiPdfDocumentReader::readPdf(req, res) && !res.pages.isEmpty()) {
        text = res.pages.first().combinedText.trimmed().left(4000);
    }
    lines << (text.isEmpty() ? QStringLiteral("Текст в области не распознан, смотри изображение.")
                             : QStringLiteral("Текст фрагмента:\n%1").arg(text));
    out.ok = true;
    out.pngPath = outPng;
    out.contextText = lines.join(QLatin1Char('\n'));
    return out;
}

} // namespace

AiArtifactPreviewPane::AiArtifactPreviewPane(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("aiArtifactPreviewPane"));
    setAccessibleName(tr("Панель предпросмотра"));
    setMinimumWidth(320);
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(4);

    auto makeTool = [this](const QString &name, const QString &text, const QString &tip) {
        auto *b = new QToolButton(this);
        b->setObjectName(name);
        b->setText(text);
        b->setToolTip(tip);
        return b;
    };

    auto *head = new QHBoxLayout();
    mTitle = new QLabel(tr("Предпросмотр"), this);
    mTitle->setObjectName(QStringLiteral("aiPreviewTitle"));
    mTitle->setStyleSheet(QStringLiteral("font-weight: 600;"));
    mTitle->setTextFormat(Qt::PlainText);
    mTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mFileCombo = new QComboBox(this);
    mFileCombo->setObjectName(QStringLiteral("aiPreviewFileCombo"));
    mFileCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mFileCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mFileCombo->setMinimumContentsLength(10);
    mFileCombo->setToolTip(tr("Переключение между актуальными итоговыми документами сессии"));
    mFileCombo->hide();
    connect(mFileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx < 0) return;
        const QString p = mFileCombo->itemData(idx).toString();
        if (!p.isEmpty() && p != mPath) {
            showFile(p);
        }
    });
    mBadge = new QLabel(this);
    mBadge->setObjectName(QStringLiteral("aiPreviewBadge"));
    mBadge->setStyleSheet(QStringLiteral(
        "background-color: #15803d; color: white; border-radius: 4px; padding: 1px 6px; font-size: 8pt;"));
    mBadge->hide();
    auto *openBtn = AiDialogTheme::makeIconToolButton(AiIcon::ExternalLink, mDark, tr("Открыть файл в системном приложении"), false, 24, 12, this);
    openBtn->setObjectName(QStringLiteral("aiPreviewOpenBtn"));
    auto *hideBtn = AiDialogTheme::makeIconToolButton(AiIcon::Close, mDark,
        tr("Скрыть панель предпросмотра (вернуть: кнопка «Превью» в шапке чата или Ctrl+Shift+P)"), true, 24, 11, this);
    hideBtn->setObjectName(QStringLiteral("aiPreviewHideBtn"));
    head->addWidget(mTitle, 1);
    head->addWidget(mFileCombo, 1);
    head->addWidget(mBadge);
    head->addWidget(openBtn);
    head->addWidget(hideBtn);
    root->addLayout(head);

    auto *tools = new QHBoxLayout();
    mPageSpin = new QSpinBox(this);
    mPageSpin->setObjectName(QStringLiteral("aiPreviewPageSpin"));
    mPageSpin->setPrefix(tr("стр. "));
    mPageSpin->setKeyboardTracking(false);
    mPageTotal = new QLabel(this);
    mFitBtn = makeTool(QStringLiteral("aiPreviewFitBtn"), tr("Вписать"), tr("Показать лист целиком"));
    mMarkupBtn = makeTool(QStringLiteral("aiPreviewMarkupBtn"), tr("Разметить в CAD"),
                          tr("Открыть чертёж в интерактивной студии разметки"));
    mMarkupBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Edit, mDark, false, 12));
    mMarkupBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mRegionBtn = makeTool(QStringLiteral("aiPreviewRegionBtn"), tr("Область для ИИ"),
                          tr("Выделите рамкой фрагмент и опишите правку"));
    mRegionBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Search, mDark, false, 12));
    mRegionBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mRegionBtn->setCheckable(true);
    tools->addWidget(mPageSpin);
    tools->addWidget(mPageTotal);
    tools->addWidget(mFitBtn);
    tools->addWidget(mMarkupBtn);
    tools->addWidget(mRegionBtn);
    tools->addStretch(1);
    root->addLayout(tools);

    mStack = new QStackedWidget(this);
    mCanvas = new PreviewCanvas(mStack);
    mBrowser = new QTextBrowser(mStack);
    mBrowser->setObjectName(QStringLiteral("aiPreviewBrowser"));
    mBrowser->setOpenLinks(false);
    mStack->addWidget(mCanvas);
    mStack->addWidget(mBrowser);
    root->addWidget(mStack, 1);

    mLayoutTabs = new QTabBar(this);
    mLayoutTabs->setObjectName(QStringLiteral("aiPreviewLayoutTabs"));
    mLayoutTabs->setShape(QTabBar::RoundedSouth);
    mLayoutTabs->setExpanding(false);
    root->addWidget(mLayoutTabs);

    mRegionBar = new QWidget(this);
    auto *regionLay = new QHBoxLayout(mRegionBar);
    regionLay->setContentsMargins(0, 0, 0, 0);
    mRegionEdit = new QLineEdit(mRegionBar);
    mRegionEdit->setObjectName(QStringLiteral("aiPreviewRegionEdit"));
    mRegionEdit->setPlaceholderText(tr("Что сделать с выделенной областью?"));
    auto *sendBtn = new QPushButton(tr("Отправить ИИ"), mRegionBar);
    sendBtn->setObjectName(QStringLiteral("aiPreviewRegionSendBtn"));
    regionLay->addWidget(mRegionEdit, 1);
    regionLay->addWidget(sendBtn);
    root->addWidget(mRegionBar);

    mStatus = new QLabel(this);
    mStatus->setObjectName(QStringLiteral("aiPreviewStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextFormat(Qt::PlainText);
    root->addWidget(mStatus);

    mWatcher = new QFileSystemWatcher(this);
    mDebounce = new QTimer(this);
    mDebounce->setSingleShot(true);
    mDebounce->setInterval(kDebounceMs);
    connect(mWatcher, &QFileSystemWatcher::fileChanged, this, [this]() { mDebounce->start(); });
    connect(mWatcher, &QFileSystemWatcher::directoryChanged, this, [this]() { mDebounce->start(); });
    connect(mDebounce, &QTimer::timeout, this, &AiArtifactPreviewPane::onDebounce);

    connect(mFitBtn, &QToolButton::clicked, this, [this]() { mCanvas->fitToView(); });
    connect(mPageSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, &AiArtifactPreviewPane::setCurrentPage);
    connect(mLayoutTabs, &QTabBar::currentChanged, this, [this](int i) {
        if (i >= 0) setCurrentLayout(mLayoutTabs->tabData(i).toString());
    });
    connect(mMarkupBtn, &QToolButton::clicked, this, [this]() { emit drawingMarkupRequested(mPath); });
    connect(openBtn, &QToolButton::clicked, this, [this]() {
        if (!mPath.isEmpty()) emit openExternallyRequested(mPath);
    });
    connect(hideBtn, &QToolButton::clicked, this, &AiArtifactPreviewPane::hideRequested);
    connect(mRegionBtn, &QToolButton::toggled, this, &AiArtifactPreviewPane::setSelectionMode);
    mCanvas->onRegionSelected = [this](const QRectF &r) {
        mSelectedRect = r;
        setRegionBarVisible(true);
        mRegionEdit->setFocus();
    };
    auto send = [this]() {
        if (mRegionEdit->text().trimmed().isEmpty()) {
            setStatus(tr("Опишите, что сделать с выделенной областью."));
            return;
        }
        sendRegionToAgent(mSelectedRect, mRegionEdit->text());
    };
    connect(sendBtn, &QPushButton::clicked, this, send);
    connect(mRegionEdit, &QLineEdit::returnPressed, this, send);

    updateChrome();
    AiDialogTheme::apply(this, mDark);
}

AiArtifactPreviewPane::~AiArtifactPreviewPane()
{
    ++mGeneration;
    ++mRegionToken;
    for (const QPointer<QThread> &w : std::as_const(mWorkers)) {
        if (w) w->wait(3000);
    }
}

AiArtifactPreviewPane::Kind AiArtifactPreviewPane::kindForFile(const QString &filePath)
{
    static const QHash<QString, Kind> kKinds = {
        {QStringLiteral("dwg"), Kind::Dwg},   {QStringLiteral("dxf"), Kind::Dwg},
        {QStringLiteral("pdf"), Kind::Pdf},   {QStringLiteral("xlsx"), Kind::Html},
        {QStringLiteral("xlsm"), Kind::Html}, {QStringLiteral("docx"), Kind::Html},
        {QStringLiteral("md"), Kind::Html},   {QStringLiteral("markdown"), Kind::Html},
        {QStringLiteral("txt"), Kind::Html},  {QStringLiteral("csv"), Kind::Html},
        {QStringLiteral("png"), Kind::Image}, {QStringLiteral("jpg"), Kind::Image},
        {QStringLiteral("jpeg"), Kind::Image}, {QStringLiteral("bmp"), Kind::Image},
        {QStringLiteral("ifc"), Kind::Model3d}, {QStringLiteral("obj"), Kind::Model3d},
        {QStringLiteral("stl"), Kind::Model3d}, {QStringLiteral("step"), Kind::Model3d},
        {QStringLiteral("stp"), Kind::Model3d}};
    if (filePath.trimmed().isEmpty()) return Kind::None;
    if (AiIfc3dScene::isMeshJsonFile(filePath)) return Kind::Model3d; // other JSON is project data
    return kKinds.value(QFileInfo(filePath).suffix().toLower(), Kind::Unsupported);
}

bool AiArtifactPreviewPane::canPreview(const QString &filePath)
{
    const Kind k = kindForFile(filePath);
    return k != Kind::None && k != Kind::Unsupported;
}

QString AiArtifactPreviewPane::fileStamp(const QString &path)
{
    const QFileInfo fi(path);
    if (!fi.isFile()) return {};
    return QStringLiteral("%1|%2").arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch());
}

void AiArtifactPreviewPane::showFile(const QString &filePath)
{
    const QString path = QDir::cleanPath(QFileInfo(filePath).absoluteFilePath());
    if (path == mPath) {
        refreshNow();
        return;
    }
    mPath = path;
    mKind = kindForFile(path);
    mPage = 1;
    mPageCount = 0;
    mLayout.clear();
    mScene = AiDrawingScene();
    mLoadedStamp.clear();
    mPreviewText.clear();
    mBadge->hide();
    mReloadPending = false;
    mLoading = false;
    mRegionBtn->setChecked(false);
    mCanvas->setImage(QImage(), false);
    mBrowser->clear();
    rebuildLayoutTabs();
    updateChrome();
    rewatch();
    startLoad(false);
}

void AiArtifactPreviewPane::clearPreview()
{
    ++mGeneration;
    ++mRegionToken;
    mPath.clear();
    mKind = Kind::None;
    mPage = 1;
    mPageCount = 0;
    mPagePointSize = QSizeF();
    mLayout.clear();
    mScene = AiDrawingScene();
    mLoadedStamp.clear();
    mPreviewText.clear();
    mLoading = false;
    mReloadPending = false;
    mLabels.clear();
    mSessionStamps.clear();
    if (mBadge) mBadge->hide();
    if (mRegionBtn) mRegionBtn->setChecked(false);
    if (mCanvas) mCanvas->setImage(QImage(), false);
    if (mBrowser) mBrowser->clear();
    if (mFileCombo) {
        const QSignalBlocker blk(mFileCombo);
        mFileCombo->clear();
        mFileCombo->hide();
    }
    if (mTitle) {
        mTitle->setText(tr("Предпросмотр"));
        mTitle->setVisible(true);
    }
    rebuildLayoutTabs();
    rewatch();
    updateChrome();
    setStatus(tr("В текущем диалоге пока нет документов для предпросмотра."));
}

void AiArtifactPreviewPane::refreshNow()
{
    if (mPath.isEmpty()) return;
    startLoad(!mLoadedStamp.isEmpty());
}

QString AiArtifactPreviewPane::setSessionFiles(const QList<QPair<QString, QString>> &generatedFiles)
{
    mLabels.clear();
    for (const auto &gen : generatedFiles) mLabels.insert(QDir::cleanPath(QFileInfo(gen.first).absoluteFilePath()), gen.second);
    QHash<QString, QString> stamps;
    QList<QPair<QString, QString>> trackedOrdered;
    QString newest;
    qint64 newestTime = -1;
    for (const auto &gen : generatedFiles) {
        if (gen.first.trimmed().isEmpty() || !canPreview(gen.first)) continue;
        const QFileInfo fi(gen.first);
        const QString path = QDir::cleanPath(fi.absoluteFilePath());
        const QString stamp = fileStamp(path);
        if (stamp.isEmpty() || stamps.contains(path)) continue;
        stamps.insert(path, stamp);
        const QString lbl = gen.second.trimmed().isEmpty() ? fi.fileName() : gen.second.trimmed();
        trackedOrdered.append({path, lbl});
        const qint64 t = fi.lastModified().toMSecsSinceEpoch();
        if (mSessionStamps.value(path) != stamp && t > newestTime) {
            newest = path;
            newestTime = t;
        }
        if (stamps.size() >= kMaxTrackedFiles) break;
    }
    mSessionStamps = stamps;

    if (trackedOrdered.isEmpty()) {
        clearPreview();
        return {};
    }

    if (mFileCombo) {
        const QSignalBlocker blk(mFileCombo);
        mFileCombo->clear();
        for (const auto &it : trackedOrdered) {
            mFileCombo->addItem(it.second, it.first);
        }
        const bool showCombo = mFileCombo->count() >= 2;
        mFileCombo->setVisible(showCombo);
        if (mTitle) mTitle->setVisible(!showCombo);
    }

    if (newest.isEmpty() && !mPath.isEmpty() && !stamps.contains(mPath)) {
        // Active file belonged to a previous session: switch to the current session's latest artifact
        newest = trackedOrdered.last().first;
    }

    if (newest.isEmpty()) {
        if (mFileCombo && mFileCombo->isVisible()) {
            const QSignalBlocker blk(mFileCombo);
            const int idx = mFileCombo->findData(mPath);
            if (idx >= 0) mFileCombo->setCurrentIndex(idx);
        }
        rewatch();
        return {};
    }
    // The watcher may already have loaded exactly this version of the file.
    if (newest != mPath || fileStamp(newest) != mLoadedStamp) showFile(newest);
    if (mFileCombo && mFileCombo->isVisible()) {
        const QSignalBlocker blk(mFileCombo);
        const int idx = mFileCombo->findData(mPath);
        if (idx >= 0) mFileCombo->setCurrentIndex(idx);
    }
    rewatch();
    return newest;
}

void AiArtifactPreviewPane::rewatch()
{
    QStringList want;
    if (!mPath.isEmpty()) {
        if (QFileInfo::exists(mPath)) want << mPath;
        // The folder is watched too: atomic saves replace the file and drop the file watch.
        const QString dir = QFileInfo(mPath).absolutePath();
        if (QFileInfo::exists(dir)) want << dir;
    }
    for (auto it = mSessionStamps.cbegin(); it != mSessionStamps.cend(); ++it) {
        if (QFileInfo::exists(it.key())) want << it.key();
    }
    want.removeDuplicates();
    const QStringList have = mWatcher->files() + mWatcher->directories();
    QStringList drop;
    for (const QString &p : have) {
        if (!want.contains(p)) drop << p;
    }
    QStringList add;
    for (const QString &p : std::as_const(want)) {
        if (!have.contains(p)) add << p;
    }
    if (!drop.isEmpty()) mWatcher->removePaths(drop);
    if (!add.isEmpty()) mWatcher->addPaths(add);
}

void AiArtifactPreviewPane::onDebounce()
{
    rewatch();
    // Another session artifact was rewritten by the agent: follow it.
    QString changed;
    for (auto it = mSessionStamps.begin(); it != mSessionStamps.end(); ++it) {
        const QString now = fileStamp(it.key());
        if (now.isEmpty() || now == it.value()) continue;
        it.value() = now;
        if (it.key() != mPath) changed = it.key();
    }
    const QString current = fileStamp(mPath);
    if (!current.isEmpty() && current != mLoadedStamp) {
        startLoad(!mLoadedStamp.isEmpty());
    } else if (!changed.isEmpty()) {
        showFile(changed);
    }
}

void AiArtifactPreviewPane::startWorker(QThread *worker)
{
    mWorkers.removeIf([](const QPointer<QThread> &w) { return w.isNull(); });
    mWorkers.append(worker);
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void AiArtifactPreviewPane::startLoad(bool isRefresh)
{
    if (!isRefresh) mRetriesLeft = 3;
    if (mKind == Kind::Unsupported || mKind == Kind::None) {
        setStatus(tr("Для этого типа файла нет встроенного просмотра."));
        return;
    }
    if (!QFileInfo(mPath).isFile()) {
        setStatus(tr("Файл не найден: %1").arg(QDir::toNativeSeparators(mPath)), true);
        return;
    }
    if (mKind == Kind::Model3d) {
        loadModel3d(isRefresh);
        return;
    }
    if (mLoading) { // coalesce bursts of writes into one follow-up reload
        mReloadPending = true;
        return;
    }
    mLoading = true;
    setStatus(isRefresh ? tr("Обновление…") : tr("Загрузка…"));

    const quint64 gen = ++mGeneration;
    const QString path = mPath;
    const QString layout = mLayout;
    const QString workDir = mWorkDir.path();
    const Kind kind = mKind;
    const int page = mPage;
    const bool dark = mDark;
    const QString stamp = fileStamp(path);
    QPointer<AiArtifactPreviewPane> guard(this);
    startWorker(QThread::create([=]() {
        const LoadResult res = loadFile(path, kind, layout, page, workDir, dark);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, gen, stamp, res, isRefresh]() {
            if (!guard || guard->mGeneration != gen) return;
            guard->mLoading = false;
            if (res.ok) guard->mLoadedStamp = stamp;
            guard->applyResult(res, isRefresh);
        }, Qt::QueuedConnection);
    }));
}

AiArtifactPreviewPane::LoadResult AiArtifactPreviewPane::loadFile(const QString &path, Kind kind,
                                                                  const QString &layout, int page,
                                                                  const QString &workDir, bool dark)
{
    LoadResult r;
    const QString ext = QFileInfo(path).suffix().toLower();
    if (kind == Kind::Dwg) {
        const QJsonObject resp = AiDwgEngine::renderDwgInteractiveScene(QJsonObject{
            {QStringLiteral("file_path"), path},
            {QStringLiteral("layout"), layout},
            {QStringLiteral("output_dir"), QDir(workDir).filePath(QUuid::createUuid().toString(QUuid::Id128))},
            {QStringLiteral("max_px"), 2600}});
        if (!resp.value(QStringLiteral("ok")).toBool()) {
            r.error = resp.value(QStringLiteral("error")).toString();
            return r;
        }
        r.scene = AiDrawingScene::fromJson(resp.value(QStringLiteral("result")).toObject(), path);
        r.ok = r.scene.valid && r.image.load(r.scene.imagePath);
        QDir(QFileInfo(r.scene.imagePath).absolutePath()).removeRecursively(); // our own per-render folder
        if (!r.ok) r.error = tr("Не удалось прочитать изображение листа.");
    } else if (kind == Kind::Pdf) {
        if (!ensurePdfModule(&r.error)) return r;
        QByteArray bytes;
        QBuffer buffer;
        QPdfDocument doc;
        if (!openPdf(path, bytes, buffer, doc, &r.error)) return r;
        r.pageCount = doc.pageCount();
        const int page0 = qBound(0, page - 1, r.pageCount - 1);
        r.pagePointSize = doc.pagePointSize(page0);
        r.image = renderPdfPage(doc, page0, 2200);
        r.ok = !r.image.isNull();
        if (!r.ok) r.error = tr("Не удалось отрисовать страницу PDF.");
    } else if (kind == Kind::Image) {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        r.ok = AiRasterToCadVectorizer::prepareSheetReader(reader, &r.error);
        if (!r.ok) return r;
        r.ok = reader.read(&r.image);
        if (!r.ok) r.error = reader.errorString();
    } else if (ext == QLatin1String("xlsx") || ext == QLatin1String("xlsm")) {
        r.html = AiExcelProEngine::renderHtmlPreview(path, dark, 200, 24);
        r.ok = !r.html.trimmed().isEmpty();
        if (!r.ok) r.error = tr("Не удалось прочитать книгу Excel.");
    } else if (ext == QLatin1String("docx")) {
        AiWordDocumentModel model;
        r.ok = AiWordDocumentModel::loadFromFile(path, model, &r.error);
        if (r.ok) r.html = docxHtml(model);
    } else {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            r.error = f.errorString();
            return r;
        }
        constexpr qint64 kMaxText = 2 * 1024 * 1024;
        const QString text = QString::fromUtf8(f.read(kMaxText));
        r.html = ext == QLatin1String("md") || ext == QLatin1String("markdown")
            ? AiMarkdownViewerWidget::renderMarkdownToHtml(text, dark, 10)
            : QStringLiteral("<pre>%1</pre>").arg(text.toHtmlEscaped());
        r.ok = true;
    }
    return r;
}

void AiArtifactPreviewPane::applyResult(const LoadResult &res, bool isRefresh)
{
    if (mReloadPending) {
        mReloadPending = false;
        startLoad(isRefresh);
        return;
    }
    if (!res.ok) {
        // A file caught in the middle of a write usually becomes readable a moment later.
        if (mRetriesLeft > 0) {
            --mRetriesLeft;
            const quint64 gen = mGeneration;
            QTimer::singleShot(400, this, [this, gen]() {
                if (gen == mGeneration && !mLoading) startLoad(true);
            });
            return;
        }
        setStatus(tr("Не удалось показать файл: %1").arg(res.error), true);
        emit previewLoaded(mPath, false);
        return;
    }

    mRetriesLeft = 3;
    if (mKind == Kind::Html) {
        mBrowser->setHtml(res.html);
        mPreviewText = mBrowser->toPlainText();
        mStack->setCurrentWidget(mBrowser);
    } else {
        mCanvas->setImage(res.image, isRefresh);
        mStack->setCurrentWidget(mCanvas);
    }
    if (mKind == Kind::Dwg) {
        mScene = res.scene;
        mLayout = res.scene.layoutName;
        rebuildLayoutTabs();
    } else if (mKind == Kind::Pdf) {
        mPageCount = res.pageCount;
        mPagePointSize = res.pagePointSize;
        mPage = qBound(1, mPage, std::max(1, mPageCount));
    }
    if (isRefresh) {
        mBadge->setText(tr("Обновлено %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
        mBadge->show();
    }
    setStatus(QString());
    updateChrome();
    emit previewLoaded(mPath, true);
}

void AiArtifactPreviewPane::loadModel3d(bool isRefresh)
{
    if (!mViewer) {
        mViewer = new AiIfc3dViewerWidget(mStack);
        mViewer->applyTheme(mDark);
        mViewer->setCompactMode(true);
        connect(mViewer, &AiIfc3dViewerWidget::sendClashToAgentRequested,
                this, [this](const QString &summary, const QString &pngPath) {
            emit promptRequested({mPath, pngPath}, summary + tr("\n\nПредложи, как устранить коллизию."));
        });
        mStack->addWidget(mViewer);
    }
    const QString stamp = fileStamp(mPath);
    QString err;
    LoadResult res;
    const bool sameFile = mViewer->isLoaded() && QFileInfo(mViewer->currentFilePath()) == QFileInfo(mPath);
    res.ok = isRefresh && sameFile ? mViewer->reloadModelFile(&err) : mViewer->loadModelFile(mPath, &err);
    res.error = err;
    if (res.ok) mLoadedStamp = stamp;
    applyResult(res, isRefresh);
    if (res.ok) mStack->setCurrentWidget(mViewer);
}

void AiArtifactPreviewPane::setStatus(const QString &text, bool error)
{
    mStatus->setStyleSheet(error ? QStringLiteral("color: %1;").arg(AiDialogTheme::palette(mDark).danger.name()) : QString());
    mStatus->setText(text);
    mStatus->setVisible(!text.isEmpty());
}

void AiArtifactPreviewPane::updateChrome()
{
    mTitle->setText(mPath.isEmpty() ? tr("Предпросмотр") : mLabels.value(mPath, QFileInfo(mPath).fileName()));
    mTitle->setToolTip(QDir::toNativeSeparators(mPath));
    if (mFileCombo) {
        const bool showCombo = mFileCombo->count() >= 2;
        mFileCombo->setVisible(showCombo);
        mTitle->setVisible(!showCombo);
        if (showCombo) {
            const QSignalBlocker blk(mFileCombo);
            const int idx = mFileCombo->findData(mPath);
            if (idx >= 0) mFileCombo->setCurrentIndex(idx);
        }
    }
    if (mPath.isEmpty()) {
        setStatus(tr("Здесь появится предпросмотр созданных ИИ документов (PDF, Word, Excel, DWG, 3D)."));
    }
    const bool pdf = mKind == Kind::Pdf;
    const bool dwg = mKind == Kind::Dwg;
    mPageSpin->setVisible(pdf);
    mPageTotal->setVisible(pdf);
    if (pdf) {
        const QSignalBlocker block(mPageSpin);
        mPageSpin->setRange(1, std::max(1, mPageCount));
        mPageSpin->setValue(mPage);
        mPageTotal->setText(tr("из %1").arg(mPageCount));
    }
    mFitBtn->setVisible(pdf || dwg || mKind == Kind::Image);
    mMarkupBtn->setVisible(dwg);
    mRegionBtn->setVisible(pdf || dwg);
    mRegionBtn->setText(pdf ? tr("Область PDF для ИИ") : tr("Область для ИИ"));
    mLayoutTabs->setVisible(dwg && mLayoutTabs->count() > 1);
    if (!mRegionBtn->isChecked()) setRegionBarVisible(false);
}

void AiArtifactPreviewPane::rebuildLayoutTabs()
{
    const QSignalBlocker block(mLayoutTabs);
    while (mLayoutTabs->count() > 0) mLayoutTabs->removeTab(0);
    for (const AiDrawingLayoutInfo &l : std::as_const(mScene.availableLayouts)) {
        const int i = mLayoutTabs->addTab(l.isPaperSpace ? l.name : tr("Модель"));
        mLayoutTabs->setTabData(i, l.name);
        if (l.name == mLayout) mLayoutTabs->setCurrentIndex(i);
    }
}

QStringList AiArtifactPreviewPane::layoutNames() const
{
    QStringList names;
    for (const AiDrawingLayoutInfo &l : mScene.availableLayouts) names << l.name;
    return names;
}

void AiArtifactPreviewPane::setCurrentLayout(const QString &layoutName)
{
    if (mKind != Kind::Dwg || layoutName == mLayout) return;
    mLayout = layoutName;
    mRegionBtn->setChecked(false);
    mLoading = false; // supersede a load of the previous sheet
    startLoad(false);
}

void AiArtifactPreviewPane::setCurrentPage(int page)
{
    if (mKind != Kind::Pdf || mPageCount <= 0) return;
    const int p = qBound(1, page, mPageCount);
    if (p == mPage) return;
    mPage = p;
    mRegionBtn->setChecked(false);
    mLoading = false;
    startLoad(false);
}

QImage AiArtifactPreviewPane::previewImage() const { return mCanvas->image(); }
QString AiArtifactPreviewPane::previewText() const { return mPreviewText; }
QString AiArtifactPreviewPane::updatedBadgeText() const { return mBadge->isHidden() ? QString() : mBadge->text(); }

void AiArtifactPreviewPane::setRegionBarVisible(bool visible)
{
    mRegionBar->setVisible(visible);
    if (!visible) mRegionEdit->clear();
}

void AiArtifactPreviewPane::setSelectionMode(bool enabled)
{
    const bool on = enabled && (mKind == Kind::Dwg || mKind == Kind::Pdf) && !mCanvas->image().isNull();
    {
        const QSignalBlocker block(mRegionBtn);
        mRegionBtn->setChecked(on);
    }
    mCanvas->setSelecting(on);
    if (!on) {
        mSelectedRect = QRectF();
        setRegionBarVisible(false);
    }
    setStatus(on ? tr("Выделите фрагмент рамкой на чертеже.") : QString());
}

void AiArtifactPreviewPane::sendRegionToAgent(const QRectF &imageRect, const QString &comment)
{
    mPendingComment = comment.trimmed();
    captureRegion(imageRect);
    mSendWhenReady = true;
}

void AiArtifactPreviewPane::captureRegion(const QRectF &imageRect)
{
    mSendWhenReady = false;
    const quint64 token = ++mRegionToken;
    const QImage view = mCanvas->image();
    const QRectF px = imageRect.normalized().intersected(QRectF(view.rect()));
    if ((mKind != Kind::Dwg && mKind != Kind::Pdf) || px.width() < 2 || px.height() < 2) {
        AiPreviewRegion bad;
        bad.error = tr("Выделенная область пуста.");
        QTimer::singleShot(0, this, [this, bad, token]() { deliverRegion(bad, token); });
        return;
    }
    setStatus(tr("Подготовка фрагмента…"));

    // The chat reads the PNG later, so it must outlive this pane.
    const QString outDir = QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_ai/preview_regions"));
    QDir().mkpath(outDir);
    const QString png = QDir(outDir).filePath(QStringLiteral("%1_%2.png").arg(
        QFileInfo(mPath).completeBaseName(), QUuid::createUuid().toString(QUuid::Id128).left(8)));

    const QString path = mPath;
    const QString workDir = mWorkDir.path();
    const bool isDwg = mKind == Kind::Dwg;
    const int page = mPage;
    AiDrawingScene scene = mScene;
    scene.spatialGrid.reset(); // lazily built caches must not be shared across threads
    scene.snapGrid.reset();
    QPointer<AiArtifactPreviewPane> guard(this);
    startWorker(QThread::create([=]() {
        const AiPreviewRegion region = isDwg ? captureDwg(path, scene, px, view, workDir, png)
                                             : capturePdf(path, page, px, view.size(), png);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, region, token]() {
            if (guard) guard->deliverRegion(region, token);
        }, Qt::QueuedConnection);
    }));
}

void AiArtifactPreviewPane::deliverRegion(const AiPreviewRegion &region, quint64 token)
{
    if (token != mRegionToken) return;
    const bool send = mSendWhenReady;
    mSendWhenReady = false;
    if (region.ok) setStatus(QString());
    else setStatus(region.error, true);
    emit regionReady(region);
    if (!region.ok || !send) return;
    const QString comment = mPendingComment;
    mRegionBtn->setChecked(false);
    emit promptRequested({region.pngPath, mPath}, comment + QStringLiteral("\n\n") + region.contextText);
}

void AiArtifactPreviewPane::applyTheme(bool dark)
{
    if (mDark == dark) return;
    mDark = dark;
    AiDialogTheme::apply(this, dark);
    if (auto *b = findChild<QToolButton *>(QStringLiteral("aiPreviewOpenBtn"))) {
        AiDialogTheme::applyIconToolButton(b, AiIcon::ExternalLink, dark, false, 24, 12);
        b->setStyleSheet(AiDialogTheme::iconToolButtonStyle(dark, false));
    }
    if (auto *b = findChild<QToolButton *>(QStringLiteral("aiPreviewHideBtn"))) {
        AiDialogTheme::applyIconToolButton(b, AiIcon::Close, dark, true, 24, 11);
        b->setStyleSheet(AiDialogTheme::iconToolButtonStyle(dark, true));
    }
    if (mMarkupBtn) mMarkupBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Edit, dark, false, 12));
    if (mRegionBtn) mRegionBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Search, dark, false, 12));
    if (mViewer) mViewer->applyTheme(dark);
    if (mKind == Kind::Html && !mPath.isEmpty() && !mLoadedStamp.isEmpty()) startLoad(false);
}

// ============================================================================
// AiArtifactPreviewWindow — separate non-modal document preview window
// ============================================================================

AiArtifactPreviewWindow::AiArtifactPreviewWindow(QWidget *anchorChatWindow,
                                                 AiChatDockWidget *dock,
                                                 QWidget *parent)
    : QWidget(parent,
              Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                  Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint |
                  Qt::WindowCloseButtonHint)
    , mAnchorWindow(anchorChatWindow)
    , mDock(dock)
{
    setObjectName(QStringLiteral("AiArtifactPreviewWindow"));
    setWindowModality(Qt::NonModal);
    setAttribute(Qt::WA_QuitOnClose, false);
    setMinimumSize(420, 440);
    if (anchorChatWindow && !anchorChatWindow->windowIcon().isNull()) {
        setWindowIcon(anchorChatWindow->windowIcon());
    }
    updateWindowTitle();

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    auto toggleFromShortcut = [this]() {
        const bool wantVisible = !isVisible();
        mPreviewDismissed = !wantVisible;
        if (wantVisible) {
            AiArtifactPreviewPane *pane = ensurePreviewPane();
            if (pane->currentFilePath().isEmpty() && !mLastPreviewableFiles.isEmpty()) {
                pane->showFile(mLastPreviewableFiles.last().first);
            }
        }
        setPreviewVisible(wantVisible, true);
    };

    const QList<QKeySequence> toggleKeys{
        QKeySequence(QStringLiteral("Ctrl+Shift+P")),
        QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key(0x0417)), // Cyrillic 'З'
        QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key(0x0437)), // Cyrillic 'з'
    };
    mShortcutOnSelf = new QShortcut(this);
    mShortcutOnSelf->setKeys(toggleKeys);
    mShortcutOnSelf->setContext(Qt::WidgetWithChildrenShortcut);
    connect(mShortcutOnSelf, &QShortcut::activated, this, toggleFromShortcut);

    if (mAnchorWindow) {
        mShortcutOnAnchor = new QShortcut(mAnchorWindow);
        mShortcutOnAnchor->setKeys(toggleKeys);
        mShortcutOnAnchor->setContext(Qt::WidgetWithChildrenShortcut);
        connect(mShortcutOnAnchor, &QShortcut::activated, this, toggleFromShortcut);
    }

    if (mDock) {
        mDock->setPreviewPaneAvailable(true);
        mDock->setPreviewPaneVisibleState(false, 0);
        mTrackedSessionId = mDock->activeSessionId();

        connect(mDock, &AiChatDockWidget::previewToggleRequested, this, [this](bool visible) {
            mPreviewDismissed = !visible;
            if (visible) {
                AiArtifactPreviewPane *pane = ensurePreviewPane();
                if (pane->currentFilePath().isEmpty() && !mLastPreviewableFiles.isEmpty()) {
                    pane->showFile(mLastPreviewableFiles.last().first);
                }
            }
            setPreviewVisible(visible, true);
        });

        connect(mDock, &AiChatDockWidget::previewFileInSidePaneRequested, this, [this](const QString &path) {
            if (path.trimmed().isEmpty() || !QFileInfo::exists(path)) return;
            mPreviewDismissed = false;
            AiArtifactPreviewPane *pane = ensurePreviewPane();
            pane->showFile(path);
            updateWindowTitle();
            setPreviewVisible(true, true);
        });

        connect(mDock, &AiChatDockWidget::activeSessionFilesChanged,
                this, [this](const QStringList &, const QList<QPair<QString, QString>> &generated) {
            const QString curSessionId = mDock ? mDock->activeSessionId() : QString();
            const bool sessionSwitched = (curSessionId != mTrackedSessionId);
            mTrackedSessionId = curSessionId;
            mLastPreviewableFiles.clear();
            for (const auto &g : generated) {
                if (QFileInfo(g.first).isFile() && AiArtifactPreviewPane::canPreview(g.first)) {
                    mLastPreviewableFiles.append(g);
                }
            }
            if (mLastPreviewableFiles.isEmpty()) {
                mPreviewDismissed = false;
                if (mPane) {
                    mPane->clearPreview();
                }
                updateWindowTitle();
                if (isVisible()) {
                    setPreviewVisible(false, false);
                } else if (mDock) {
                    mDock->setPreviewPaneVisibleState(false, 0);
                }
                return;
            }

            AiArtifactPreviewPane *pane = ensurePreviewPane();
            const QString changed = pane->setSessionFiles(mLastPreviewableFiles);
            updateWindowTitle();
            if (!changed.isEmpty() && !mPreviewDismissed && !sessionSwitched) {
                setPreviewVisible(true, false);
            } else if (mDock) {
                mDock->setPreviewPaneVisibleState(isVisible(), mLastPreviewableFiles.size());
            }
        });
    }

    AiHostRegistry::host()->connectThemeChanged(this, [this]() {
        applyTheme(AiDialogTheme::isDark(this));
    });
}

AiArtifactPreviewWindow::~AiArtifactPreviewWindow()
{
    saveWindowGeometry();
}

AiArtifactPreviewPane *AiArtifactPreviewWindow::ensurePreviewPane()
{
    if (mPane) return mPane;
    mPane = new AiArtifactPreviewPane(this);
    mPane->applyTheme(AiDialogTheme::isDark(this));
    layout()->addWidget(mPane);
    connect(mPane, &AiArtifactPreviewPane::previewLoaded, this, [this](const QString &, bool) {
        updateWindowTitle();
    });
    connect(mPane, &AiArtifactPreviewPane::hideRequested, this, [this]() {
        mPreviewDismissed = true;
        setPreviewVisible(false, false);
    });
    connect(mPane, &AiArtifactPreviewPane::promptRequested,
            this, [this](const QStringList &files, const QString &prompt) {
        if (mDock) mDock->sendPromptWithAttachments(files, prompt, true);
    });
    connect(mPane, &AiArtifactPreviewPane::drawingMarkupRequested, this, [this](const QString &path) {
        if (mDock) mDock->openDrawingMarkupForFile(path);
    });
    connect(mPane, &AiArtifactPreviewPane::openExternallyRequested, this, [this](const QString &path) {
        if (mDock) mDock->openDeliverableFile(path);
    });
    return mPane;
}

void AiArtifactPreviewWindow::updateWindowTitle()
{
    const QString appName = AiHostRegistry::host()->appIdentity().displayName;
    const QString curPath = mPane ? mPane->currentFilePath() : QString();
    if (!curPath.isEmpty()) {
        setWindowTitle(tr("Предпросмотр — %1 · %2").arg(QFileInfo(curPath).fileName(), appName));
    } else {
        setWindowTitle(tr("Предпросмотр документов · %1").arg(appName));
    }
}

void AiArtifactPreviewWindow::setPreviewVisible(bool visible, bool activate)
{
    if (visible) {
        ensurePreviewPane();
        updateWindowTitle();
        if (!mEverShown) {
            restoreOrPlaceInitialGeometry();
        }
        if (isMinimized()) {
            showNormal();
        }
        if (!isVisible()) {
            show();
        }
        ensureOnScreen();
        if (activate) {
            raise();
            activateWindow();
        }
    } else {
        if (isVisible()) {
            saveWindowGeometry();
            hide();
        }
    }
    if (mDock) {
        mDock->setPreviewPaneVisibleState(visible && isVisible(), mLastPreviewableFiles.size());
    }
}

void AiArtifactPreviewWindow::applyTheme(bool dark)
{
    if (mPane) mPane->applyTheme(dark);
}

void AiArtifactPreviewWindow::restoreOrPlaceInitialGeometry()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings s(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);
    const QByteArray saved = s.value(QStringLiteral("previewWindowGeometry")).toByteArray();
    if (!saved.isEmpty() && restoreGeometry(saved)) {
        mHasSavedGeometry = true;
        ensureOnScreen();
        return;
    }

    QScreen *scr = nullptr;
    if (mAnchorWindow && mAnchorWindow->isVisible()) {
        scr = QGuiApplication::screenAt(mAnchorWindow->frameGeometry().center());
        if (!scr) scr = mAnchorWindow->screen();
    }
    if (!scr) scr = QGuiApplication::primaryScreen();
    if (!scr) {
        resize(640, 800);
        return;
    }

    const QRect avail = scr->availableGeometry();
    const int sideFrame = 16;
    const int topBotFrame = 42;
    const int targetW = qBound(420, qMin(640, avail.width() * 44 / 100), qMax(420, avail.width() - sideFrame - 24));
    const int anchorH = (mAnchorWindow && mAnchorWindow->height() >= 480) ? mAnchorWindow->height() : 800;
    const int targetH = qBound(440, anchorH, qMax(440, avail.height() - topBotFrame - 24));
    resize(targetW, targetH);

    if (mAnchorWindow && mAnchorWindow->isVisible()) {
        const QRect cg = mAnchorWindow->frameGeometry();
        const int gap = 10;
        const int spaceLeft = cg.left() - avail.left() - gap;
        const int spaceRight = avail.right() - cg.right() - gap;
        int x = avail.left() + (avail.width() - targetW) / 2;
        if (spaceLeft >= targetW + sideFrame) {
            x = cg.left() - gap - targetW - sideFrame;
        } else if (spaceRight >= targetW + sideFrame) {
            x = cg.right() + gap;
        } else if (spaceLeft >= spaceRight && spaceLeft >= 420) {
            const int fitW = qBound(420, spaceLeft - sideFrame, targetW);
            resize(fitW, targetH);
            x = qMax(avail.left() + 4, cg.left() - gap - fitW - sideFrame);
        } else if (spaceRight >= 420) {
            const int fitW = qBound(420, spaceRight - sideFrame, targetW);
            resize(fitW, targetH);
            x = cg.right() + gap;
        }
        const int y = qBound(avail.top() + 8, cg.top(), qMax(avail.top() + 8, avail.bottom() - targetH - topBotFrame - 8));
        move(x, y);
    } else {
        move(avail.left() + qMax(12, (avail.width() - targetW) / 2),
             avail.top() + qMax(12, (avail.height() - targetH) / 2));
    }
}

void AiArtifactPreviewWindow::saveWindowGeometry() const
{
    if (!mEverShown && !mHasSavedGeometry) return;
    if (isMaximized() || isMinimized()) return;
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings s(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);
    s.setValue(QStringLiteral("previewWindowGeometry"), saveGeometry());
}

void AiArtifactPreviewWindow::ensureOnScreen()
{
    QScreen *scr = QGuiApplication::screenAt(frameGeometry().center());
    if (!scr) scr = screen();
    if (!scr && mAnchorWindow) scr = mAnchorWindow->screen();
    if (!scr) scr = QGuiApplication::primaryScreen();
    if (!scr || isMaximized()) return;

    const QRect avail = scr->availableGeometry();
    if (!avail.isValid() || avail.width() < 200 || avail.height() < 200) return;

    const QRect fg = frameGeometry();
    const QRect cg = geometry();
    const int topFrame = (fg.isValid() && cg.isValid() && cg.top() > fg.top()) ? (cg.top() - fg.top()) : 34;
    const int bottomFrame = (fg.isValid() && cg.isValid() && fg.bottom() > cg.bottom()) ? (fg.bottom() - cg.bottom()) : 8;
    const int sideFrame = (fg.isValid() && cg.isValid() && fg.width() > cg.width()) ? (fg.width() - cg.width()) : 16;

    const int maxW = qMax(420, avail.width() - sideFrame - 16);
    const int maxH = qMax(440, avail.height() - topFrame - bottomFrame - 16);
    const int newW = qMin(width(), maxW);
    const int newH = qMin(height(), maxH);
    if (newW != width() || newH != height()) resize(newW, newH);

    const int minX = avail.left() + 4;
    const int maxX = qMax(minX, avail.right() - (newW + sideFrame) - 4);
    const int minY = avail.top() + 4;
    const int maxY = qMax(minY, avail.bottom() - (newH + topFrame + bottomFrame) - 4);
    const int curX = fg.isValid() ? fg.left() : x();
    const int curY = fg.isValid() ? fg.top() : y();
    const int cx = qBound(minX, curX, maxX);
    const int cy = qBound(minY, curY, maxY);
    if (cx != curX || cy != curY) move(cx, cy);
}

void AiArtifactPreviewWindow::allowRealCloseAndClose()
{
    mAllowRealClose = true;
    saveWindowGeometry();
    if (isVisible()) hide();
    close();
}

void AiArtifactPreviewWindow::showEvent(QShowEvent *ev)
{
    QWidget::showEvent(ev);
    if (!mEverShown) {
        mEverShown = true;
        QPointer<AiArtifactPreviewWindow> self(this);
        QTimer::singleShot(0, this, [self]() {
            if (self && self->isVisible()) self->ensureOnScreen();
        });
    }
    if (mDock) mDock->setPreviewPaneVisibleState(true, mLastPreviewableFiles.size());
}

void AiArtifactPreviewWindow::closeEvent(QCloseEvent *ev)
{
    saveWindowGeometry();
    if (!mAllowRealClose) {
        mPreviewDismissed = true;
        hide();
        if (mDock) mDock->setPreviewPaneVisibleState(false, mLastPreviewableFiles.size());
        ev->ignore();
        return;
    }
    ev->accept();
}
