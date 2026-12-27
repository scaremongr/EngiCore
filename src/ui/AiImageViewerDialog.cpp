#include "AiImageViewerDialog.h"
#include "AiDialogTheme.h"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QProcess>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QShowEvent>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>

class AiZoomableImageCanvas : public QWidget
{
    Q_OBJECT
public:
    explicit AiZoomableImageCanvas(bool darkTheme, QWidget *parent = nullptr)
        : QWidget(parent)
        , mDarkTheme(darkTheme)
    {
        setMouseTracking(true);
        setCursor(Qt::OpenHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumSize(420, 300);
    }

    bool loadImage(const QString &filePath)
    {
        QImage img(filePath);
        if (img.isNull()) {
            mImage = QImage();
            mPixmap = QPixmap();
            mErrorText = tr("Не удалось загрузить изображение:\n%1").arg(filePath);
            update();
            return false;
        }
        mImage = img;
        mPixmap = QPixmap::fromImage(img);
        mErrorText.clear();
        mFitMode = true;
        fitToWindow();
        return true;
    }

    QImage currentImage() const { return mImage; }
    double scale() const { return mScale; }

    void setScaleAnchored(double newScale, const QPointF &anchorWidgetPos)
    {
        if (mPixmap.isNull()) return;
        newScale = qBound(0.08, newScale, 16.0);
        const QPointF imgPos = (anchorWidgetPos - mOffset) / mScale;
        mScale = newScale;
        mOffset = anchorWidgetPos - imgPos * mScale;
        mFitMode = false;
        update();
        emit zoomChanged(mScale);
    }

    void zoomBy(double factor)
    {
        setScaleAnchored(mScale * factor, QPointF(width() * 0.5, height() * 0.5));
    }

    void resetTo100()
    {
        if (mPixmap.isNull()) return;
        mScale = 1.0;
        mOffset = QPointF((width() - mPixmap.width()) * 0.5,
                          (height() - mPixmap.height()) * 0.5);
        mFitMode = false;
        update();
        emit zoomChanged(mScale);
    }

    void fitToWindow()
    {
        mFitMode = true;
        if (mPixmap.isNull() || width() <= 16 || height() <= 16) return;
        const double sx = (width() - 16.0) / double(mPixmap.width());
        const double sy = (height() - 16.0) / double(mPixmap.height());
        mScale = qBound(0.05, qMin(sx, sy), 8.0);
        mOffset = QPointF((width() - mPixmap.width() * mScale) * 0.5,
                          (height() - mPixmap.height() * mScale) * 0.5);
        update();
        emit zoomChanged(mScale);
    }

signals:
    void zoomChanged(double scale);

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), mDarkTheme ? QColor("#11161d") : QColor("#eef2f6"));

        if (mPixmap.isNull()) {
            p.setPen(mDarkTheme ? QColor("#cbd5e1") : QColor("#334155"));
            p.drawText(rect().adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap, mErrorText);
            return;
        }

        // Smooth interpolation when scaled down / moderate zoom; crisp pixels when inspecting fine CAD lines > 250%
        p.setRenderHint(QPainter::SmoothPixmapTransform, mScale < 2.5);
        const QRectF target(mOffset.x(), mOffset.y(), mPixmap.width() * mScale, mPixmap.height() * mScale);

        // Subtle drop border behind white CAD sheets
        p.setPen(QPen(mDarkTheme ? QColor("#334155") : QColor("#94a3b8"), 1));
        p.drawRect(target.adjusted(-1, -1, 0, 0));
        p.drawPixmap(target, mPixmap, QRectF(mPixmap.rect()));
    }

    void showEvent(QShowEvent *event) override
    {
        QWidget::showEvent(event);
        if (mFitMode && !mPixmap.isNull()) {
            fitToWindow();
            QTimer::singleShot(0, this, [this]() {
                if (mFitMode && !mPixmap.isNull()) {
                    fitToWindow();
                }
            });
        }
    }

    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        if (mFitMode && !mPixmap.isNull()) {
            fitToWindow();
        }
    }

    void wheelEvent(QWheelEvent *event) override
    {
        if (mPixmap.isNull()) return;
        const int delta = event->angleDelta().y();
        if (delta == 0) return;
        const double factor = std::pow(1.18, double(delta) / 120.0);
        setScaleAnchored(mScale * factor, event->position());
        event->accept();
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton) {
            mDragging = true;
            mLastMousePos = event->position();
            setCursor(Qt::ClosedHandCursor);
            event->accept();
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (mDragging) {
            const QPointF delta = event->position() - mLastMousePos;
            mLastMousePos = event->position();
            mOffset += delta;
            mFitMode = false;
            update();
            event->accept();
        }
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (mDragging && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
            mDragging = false;
            setCursor(Qt::OpenHandCursor);
            event->accept();
        }
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && !mPixmap.isNull()) {
            if (std::abs(mScale - 1.0) < 0.08) {
                fitToWindow();
            } else {
                setScaleAnchored(1.0, event->position());
            }
            event->accept();
        }
    }

private:
    bool mDarkTheme = false;
    QImage mImage;
    QPixmap mPixmap;
    QString mErrorText;
    double mScale = 1.0;
    QPointF mOffset;
    bool mDragging = false;
    bool mFitMode = true;
    QPointF mLastMousePos;
};

AiImageViewerDialog::AiImageViewerDialog(const QList<AiGalleryImage> &images,
                                         int initialIndex,
                                         bool darkTheme,
                                         QWidget *parent)
    : QDialog(parent)
    , mImages(images)
    , mCurrentIndex(qBound(0, initialIndex, qMax(0, images.size() - 1)))
    , mDarkTheme(darkTheme)
{
    setWindowTitle(tr("Просмотр чертежа / изображения"));
    setWindowFlags(windowFlags() | Qt::WindowMaximizeButtonHint);
    AiDialogTheme::apply(this, mDarkTheme);
    QSize targetSize(1200, 820);
    if (QScreen *scr = parent ? parent->screen() : QGuiApplication::primaryScreen()) {
        const QRect avail = scr->availableGeometry();
        targetSize = QSize(qMin(targetSize.width(), int(avail.width() * 0.88)),
                           qMin(targetSize.height(), int(avail.height() * 0.88)));
    }
    resize(targetSize);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    // Top toolbar
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(4);

    mPrevBtn = new QPushButton(this);
    mPrevBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::ChevronLeft, mDarkTheme, false, 12));
    mPrevBtn->setFixedSize(28, 26);
    mPrevBtn->setToolTip(tr("Предыдущее изображение (←)"));
    connect(mPrevBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onPrevClicked);

    mNextBtn = new QPushButton(this);
    mNextBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::ChevronRight, mDarkTheme, false, 12));
    mNextBtn->setFixedSize(28, 26);
    mNextBtn->setToolTip(tr("Следующее изображение (→)"));
    connect(mNextBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onNextClicked);

    mTitleLabel = new QLabel(this);
    QFont tf = mTitleLabel->font();
    tf.setBold(true);
    mTitleLabel->setFont(tf);
    mTitleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    auto *zoomOutBtn = new QPushButton(this);
    zoomOutBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Minus, mDarkTheme, false, 12));
    zoomOutBtn->setFixedSize(28, 26);
    zoomOutBtn->setToolTip(tr("Уменьшить (−)"));
    connect(zoomOutBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onZoomOutClicked);

    mZoomLabel = new QLabel(QStringLiteral("100%"), this);
    mZoomLabel->setAlignment(Qt::AlignCenter);
    mZoomLabel->setFixedWidth(48);

    auto *zoomInBtn = new QPushButton(this);
    zoomInBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Plus, mDarkTheme, false, 12));
    zoomInBtn->setFixedSize(28, 26);
    zoomInBtn->setToolTip(tr("Увеличить (+)"));
    connect(zoomInBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onZoomInClicked);

    auto *fitBtn = new QPushButton(tr("По окну"), this);
    fitBtn->setToolTip(tr("Вписать в окно (F / 0)"));
    connect(fitBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onZoomFitClicked);

    auto *actualBtn = new QPushButton(QStringLiteral("1:1"), this);
    actualBtn->setToolTip(tr("Оригинальный масштаб 100% (1)"));
    connect(actualBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onZoomReset100Clicked);

    auto *copyBtn = new QPushButton(tr("Копировать"), this);
    copyBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Copy, mDarkTheme, false, 12));
    copyBtn->setToolTip(tr("Копировать картинку в буфер обмена (Ctrl+C)"));
    connect(copyBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onCopyImageClicked);

    mSaveBtn = new QPushButton(tr("Сохранить…"), this);
    mSaveBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Download, mDarkTheme, false, 12));
    connect(mSaveBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onSaveAsClicked);

    mOpenExtBtn = new QPushButton(tr("Открыть внешне"), this);
    mOpenExtBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::ExternalLink, mDarkTheme, false, 12));
    connect(mOpenExtBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onOpenExternalClicked);

    mFolderBtn = new QPushButton(tr("В папке"), this);
    mFolderBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Folder, mDarkTheme, false, 12));
    connect(mFolderBtn, &QPushButton::clicked, this, &AiImageViewerDialog::onRevealInFolderClicked);

    mInteractiveEditBtn = new QPushButton(tr("Править чертёж"), this);
    mInteractiveEditBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Edit, mDarkTheme, true, 12));
    mInteractiveEditBtn->setProperty("aiRole", QStringLiteral("primary"));
    mInteractiveEditBtn->setToolTip(tr("Открыть интерактивный редактор разметки чертежа для ИИ-агента"));
    mInteractiveEditBtn->setVisible(false);
    connect(mInteractiveEditBtn, &QPushButton::clicked, this, [this]() {
        if (mCurrentIndex < 0 || mCurrentIndex >= mImages.size()) return;
        const auto im = mImages.at(mCurrentIndex);
        if (im.sourceDwgPath.isEmpty() && im.sourcePlotId <= 0) return;
        accept();
        emit interactiveEditRequested(im.sourceDwgPath, im.sourcePlotId, im.sourceLayout, im.caption);
    });

    topRow->addWidget(mPrevBtn);
    topRow->addWidget(mNextBtn);
    topRow->addWidget(mTitleLabel, 1);
    topRow->addWidget(mInteractiveEditBtn);
    topRow->addWidget(zoomOutBtn);
    topRow->addWidget(mZoomLabel);
    topRow->addWidget(zoomInBtn);
    topRow->addWidget(fitBtn);
    topRow->addWidget(actualBtn);
    topRow->addWidget(copyBtn);
    topRow->addWidget(mSaveBtn);
    topRow->addWidget(mOpenExtBtn);
    topRow->addWidget(mFolderBtn);
    root->addLayout(topRow);

    // Interactive pan/zoom canvas
    mCanvas = new AiZoomableImageCanvas(mDarkTheme, this);
    connect(mCanvas, &AiZoomableImageCanvas::zoomChanged, this, &AiImageViewerDialog::onZoomChanged);
    root->addWidget(mCanvas, 1);

    // Optional filmstrip for multi-image galleries
    mFilmstripScroll = new QScrollArea(this);
    mFilmstripScroll->setWidgetResizable(true);
    mFilmstripScroll->setFixedHeight(84);
    mFilmstripScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    mFilmstripScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mFilmstripScroll->setFrameShape(QFrame::NoFrame);
    auto *filmWidget = new QWidget(mFilmstripScroll);
    mFilmstripLayout = new QHBoxLayout(filmWidget);
    mFilmstripLayout->setContentsMargins(2, 2, 2, 2);
    mFilmstripLayout->setSpacing(6);
    mFilmstripLayout->addStretch(1);
    mFilmstripScroll->setWidget(filmWidget);
    root->addWidget(mFilmstripScroll);

    // Bottom meta/hint bar
    mMetaLabel = new QLabel(this);
    QFont mf = mMetaLabel->font();
    mf.setPointSize(8);
    mMetaLabel->setFont(mf);
    mMetaLabel->setStyleSheet(mDarkTheme ? QStringLiteral("color:#94a3b8;") : QStringLiteral("color:#475569;"));
    root->addWidget(mMetaLabel);

    rebuildFilmstrip();
    if (!mImages.isEmpty()) {
        showImageAt(mCurrentIndex);
    }
}

void AiImageViewerDialog::showSingleImage(const QString &filePath,
                                          const QString &caption,
                                          bool darkTheme,
                                          QWidget *parent)
{
    AiGalleryImage item;
    item.filePath = filePath;
    item.caption = caption.isEmpty() ? QFileInfo(filePath).fileName() : caption;
    AiImageViewerDialog dlg({item}, 0, darkTheme, parent);
    dlg.exec();
}

void AiImageViewerDialog::rebuildFilmstrip()
{
    for (QPushButton *b : mFilmButtons) {
        b->deleteLater();
    }
    mFilmButtons.clear();

    const bool multi = mImages.size() > 1;
    mPrevBtn->setVisible(multi);
    mNextBtn->setVisible(multi);
    mFilmstripScroll->setVisible(multi);
    if (!multi) return;

    for (int i = 0; i < mImages.size(); ++i) {
        const auto &im = mImages.at(i);
        auto *btn = new QPushButton(mFilmstripScroll->widget());
        btn->setCheckable(true);
        btn->setFixedSize(112, 72);
        btn->setIconSize(QSize(102, 62));
        btn->setToolTip(im.caption.isEmpty() ? QFileInfo(im.filePath).fileName() : im.caption);
        QImage thumb(im.filePath);
        if (!thumb.isNull()) {
            btn->setIcon(QIcon(QPixmap::fromImage(thumb.scaled(102, 62, Qt::KeepAspectRatio, Qt::SmoothTransformation))));
        } else {
            btn->setText(QString::number(i + 1));
        }
        connect(btn, &QPushButton::clicked, this, [this, i]() { showImageAt(i); });
        mFilmstripLayout->insertWidget(mFilmstripLayout->count() - 1, btn);
        mFilmButtons.append(btn);
    }
}

void AiImageViewerDialog::showImageAt(int index)
{
    if (mImages.isEmpty()) return;
    mCurrentIndex = qBound(0, index, mImages.size() - 1);
    const auto &im = mImages.at(mCurrentIndex);
    const QFileInfo fi(im.filePath);

    const QString caption = im.caption.isEmpty() ? fi.fileName() : im.caption;
    const QString counter = mImages.size() > 1
        ? QStringLiteral("[%1 / %2] ").arg(mCurrentIndex + 1).arg(mImages.size())
        : QString();
    mTitleLabel->setText(counter + caption);
    setWindowTitle(tr("Просмотр: %1").arg(caption));

    mPrevBtn->setEnabled(mCurrentIndex > 0);
    mNextBtn->setEnabled(mCurrentIndex + 1 < mImages.size());
    if (mInteractiveEditBtn) {
        const bool canEdit = (!im.sourceDwgPath.isEmpty() && QFileInfo::exists(im.sourceDwgPath)) || im.sourcePlotId > 0;
        mInteractiveEditBtn->setVisible(canEdit);
    }

    for (int i = 0; i < mFilmButtons.size(); ++i) {
        mFilmButtons[i]->setChecked(i == mCurrentIndex);
        mFilmButtons[i]->setStyleSheet(
            i == mCurrentIndex
                ? QStringLiteral("QPushButton { border: 2px solid #2563eb; border-radius: 4px; padding: 2px; }")
                : QStringLiteral("QPushButton { border: 1px solid #64748b; border-radius: 4px; padding: 2px; }"));
    }

    const QString docPath = (!im.sourceDocumentPath.isEmpty() && QFileInfo::exists(im.sourceDocumentPath))
        ? im.sourceDocumentPath
        : ((!im.sourceDwgPath.isEmpty() && QFileInfo::exists(im.sourceDwgPath)) ? im.sourceDwgPath : QString());
    if (mOpenExtBtn && mFolderBtn && mSaveBtn) {
        if (!docPath.isEmpty()) {
            const QString extUp = QFileInfo(docPath).suffix().toUpper();
            mOpenExtBtn->setText(extUp.isEmpty() ? tr("↗ Открыть файл") : tr("↗ Открыть %1").arg(extUp));
            mOpenExtBtn->setToolTip(tr("Открыть исходный документ в системном приложении: %1").arg(QDir::toNativeSeparators(docPath)));
            mFolderBtn->setToolTip(tr("Показать исходный документ в папке: %1").arg(QDir::toNativeSeparators(docPath)));
            mSaveBtn->setToolTip(tr("Сохранить копию исходного документа (%1)").arg(extUp.isEmpty() ? tr("файл") : extUp));
        } else {
            mOpenExtBtn->setText(tr("Открыть внешне"));
            mOpenExtBtn->setToolTip(tr("Открыть изображение в системном просмотрщике"));
            mFolderBtn->setToolTip(tr("Показать файл в папке"));
            mSaveBtn->setToolTip(tr("Сохранить изображение на диск"));
        }
    }

    const bool ok = mCanvas->loadImage(im.filePath);
    if (ok) {
        const QImage img = mCanvas->currentImage();
        const QString displayPath = !docPath.isEmpty()
            ? QStringLiteral("%1 (превью %2×%3 px)").arg(QDir::toNativeSeparators(docPath)).arg(img.width()).arg(img.height())
            : QStringLiteral("%1×%2 px · %3 КБ · %4")
                  .arg(img.width())
                  .arg(img.height())
                  .arg(qMax<qint64>(1, fi.size() / 1024))
                  .arg(QDir::toNativeSeparators(fi.absoluteFilePath()));
        mMetaLabel->setText(tr("%1 · Колесо мыши — масштаб, ЛКМ — перетаскивание, двойной клик — 1:1 / по окну")
                                .arg(displayPath));
    } else {
        mMetaLabel->setText(QDir::toNativeSeparators(docPath.isEmpty() ? im.filePath : docPath));
    }
}

void AiImageViewerDialog::onPrevClicked()
{
    if (mCurrentIndex > 0) showImageAt(mCurrentIndex - 1);
}

void AiImageViewerDialog::onNextClicked()
{
    if (mCurrentIndex + 1 < mImages.size()) showImageAt(mCurrentIndex + 1);
}

void AiImageViewerDialog::onZoomInClicked()
{
    mCanvas->zoomBy(1.25);
}

void AiImageViewerDialog::onZoomOutClicked()
{
    mCanvas->zoomBy(0.8);
}

void AiImageViewerDialog::onZoomReset100Clicked()
{
    mCanvas->resetTo100();
}

void AiImageViewerDialog::onZoomFitClicked()
{
    mCanvas->fitToWindow();
}

void AiImageViewerDialog::onCopyImageClicked()
{
    const QImage img = mCanvas->currentImage();
    if (!img.isNull()) {
        QApplication::clipboard()->setImage(img);
        mMetaLabel->setText(tr("Изображение скопировано в буфер обмена."));
    }
}

void AiImageViewerDialog::onSaveAsClicked()
{
    if (mCurrentIndex < 0 || mCurrentIndex >= mImages.size()) return;
    const auto &im = mImages.at(mCurrentIndex);
    const QString docPath = (!im.sourceDocumentPath.isEmpty() && QFileInfo::exists(im.sourceDocumentPath))
        ? im.sourceDocumentPath
        : ((!im.sourceDwgPath.isEmpty() && QFileInfo::exists(im.sourceDwgPath)) ? im.sourceDwgPath : QString());
    if (!docPath.isEmpty()) {
        const QFileInfo dfi(docPath);
        const QString ext = dfi.suffix().toLower();
        const QString filter = ext.isEmpty()
            ? tr("Все файлы (*.*)")
            : tr("Файл %1 (*.%2);;Все файлы (*.*)").arg(ext.toUpper(), ext);
        const QString dst = QFileDialog::getSaveFileName(
            this,
            tr("Сохранить документ"),
            QDir::home().filePath(dfi.fileName()),
            filter);
        if (dst.isEmpty()) return;
        QFile::remove(dst);
        QFile::copy(docPath, dst);
        return;
    }

    const QString src = im.filePath;
    const QFileInfo fi(src);
    const QString dst = QFileDialog::getSaveFileName(
        this,
        tr("Сохранить изображение"),
        QDir::home().filePath(fi.fileName()),
        tr("Изображения PNG (*.png);;JPEG (*.jpg *.jpeg);;Все файлы (*.*)"));
    if (dst.isEmpty()) return;

    const QImage img = mCanvas->currentImage();
    if (!img.isNull()) {
        img.save(dst);
    } else if (QFile::exists(src)) {
        QFile::remove(dst);
        QFile::copy(src, dst);
    }
}

void AiImageViewerDialog::onOpenExternalClicked()
{
    if (mCurrentIndex < 0 || mCurrentIndex >= mImages.size()) return;
    const auto &im = mImages.at(mCurrentIndex);
    const QString target = (!im.sourceDocumentPath.isEmpty() && QFileInfo::exists(im.sourceDocumentPath))
        ? im.sourceDocumentPath
        : ((!im.sourceDwgPath.isEmpty() && QFileInfo::exists(im.sourceDwgPath)) ? im.sourceDwgPath : im.filePath);
    QDesktopServices::openUrl(QUrl::fromLocalFile(target));
}

void AiImageViewerDialog::onRevealInFolderClicked()
{
    if (mCurrentIndex < 0 || mCurrentIndex >= mImages.size()) return;
    const auto &im = mImages.at(mCurrentIndex);
    const QString target = (!im.sourceDocumentPath.isEmpty() && QFileInfo::exists(im.sourceDocumentPath))
        ? im.sourceDocumentPath
        : ((!im.sourceDwgPath.isEmpty() && QFileInfo::exists(im.sourceDwgPath)) ? im.sourceDwgPath : im.filePath);
    const QString nativePath = QDir::toNativeSeparators(QFileInfo(target).absoluteFilePath());
#ifdef Q_OS_WIN
    QProcess::startDetached(QStringLiteral("explorer.exe"), QStringList{QStringLiteral("/select,"), nativePath});
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(nativePath).absolutePath()));
#endif
}

void AiImageViewerDialog::onZoomChanged(double scale)
{
    mZoomLabel->setText(QStringLiteral("%1%").arg(qRound(scale * 100.0)));
}

double AiImageViewerDialog::currentZoomScale() const
{
    return mCanvas ? mCanvas->scale() : 1.0;
}

void AiImageViewerDialog::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Left) {
        onPrevClicked();
        return;
    }
    if (event->key() == Qt::Key_Right) {
        onNextClicked();
        return;
    }
    if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
        onZoomInClicked();
        return;
    }
    if (event->key() == Qt::Key_Minus) {
        onZoomOutClicked();
        return;
    }
    if (event->key() == Qt::Key_0 || event->key() == Qt::Key_F) {
        onZoomFitClicked();
        return;
    }
    if (event->key() == Qt::Key_1) {
        onZoomReset100Clicked();
        return;
    }
    if (event->matches(QKeySequence::Copy)) {
        onCopyImageClicked();
        return;
    }
    QDialog::keyPressEvent(event);
}

#include "AiImageViewerDialog.moc"
