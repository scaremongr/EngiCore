#include "AiMarkdownViewer.h"
#include "AiDialogTheme.h"
#include "AiHostBridge.h"
#include "security/AiSecurityAuditCenter.h"
#include "security/AiUnifiedPolicyEngine.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QStyleHints>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

AiMarkdownViewerWidget::AiMarkdownViewerWidget(QWidget *parent)
    : QWidget(parent)
{
    const auto id = AiHostRegistry::identity();
    QSettings s(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);
    mFontPointSize = qBound(8, s.value("mdViewerFontPointSize", 10).toInt(), 18);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(5);

    // Header banner (optional title + subtitle)
    mTitleLabel = new QLabel(this);
    mTitleLabel->setVisible(false);
    mTitleLabel->setWordWrap(true);
    root->addWidget(mTitleLabel);

    mSubtitleLabel = new QLabel(this);
    mSubtitleLabel->setVisible(false);
    mSubtitleLabel->setWordWrap(true);
    root->addWidget(mSubtitleLabel);

    // Uniform compact toolbar
    mToolbar = new QWidget(this);
    mToolbar->setObjectName("aiMdToolbar");
    auto *tb = new QHBoxLayout(mToolbar);
    tb->setContentsMargins(0, 0, 0, 0);
    tb->setSpacing(3);

    constexpr int kBtnH = 24;
    auto makeBtn = [&](const QString &text, const QString &tip, bool checkable = false, const QString &objName = QString()) {
        auto *b = new QPushButton(text, mToolbar);
        if (!objName.isEmpty()) b->setObjectName(objName);
        b->setToolTip(tip);
        b->setCheckable(checkable);
        b->setFixedHeight(kBtnH);
        b->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        return b;
    };

    mPreviewBtn = makeBtn(tr("Просмотр"), tr("Режим чтения"), true);
    mSplitBtn = makeBtn(tr("Раздельно"), tr("Исходник слева + живой предпросмотр справа"), true);
    mSourceBtn = makeBtn(tr("Редактор"), tr("Редактирование Markdown"), true);
    mTocBtn = makeBtn(tr("Оглавление"), tr("Показать/скрыть оглавление по заголовкам"), true);
    mTocBtn->setChecked(true);

    auto *findBtn = makeBtn(tr("Поиск"), tr("Поиск по документу (Ctrl+F)"));
    auto *fontDecBtn = makeBtn(tr("A-"), tr("Уменьшить шрифт"), false, QStringLiteral("aiCompactBtn"));
    fontDecBtn->setFixedSize(32, kBtnH);
    auto *fontIncBtn = makeBtn(tr("A+"), tr("Увеличить шрифт"), false, QStringLiteral("aiCompactBtn"));
    fontIncBtn->setFixedSize(32, kBtnH);

    auto *openBtn = makeBtn(tr("Открыть…"), tr("Открыть локальный Markdown-файл с диска"));
    auto *copyBtn = makeBtn(tr("Копия"), tr("Скопировать Markdown в буфер обмена"));
    auto *exportBtn = makeBtn(tr("Экспорт…"), tr("Сохранить как HTML или .md файл"));
    mSaveBtn = makeBtn(tr("Сохранить"), tr("Сохранить изменения (Ctrl+S)"), false, QStringLiteral("aiSaveBtn"));
    mSaveBtn->setVisible(false);

    connect(mPreviewBtn, &QPushButton::clicked, this, [this]() { setViewMode(ViewMode::Preview); });
    connect(mSplitBtn, &QPushButton::clicked, this, [this]() { setViewMode(ViewMode::Split); });
    connect(mSourceBtn, &QPushButton::clicked, this, [this]() { setViewMode(ViewMode::Source); });
    connect(mTocBtn, &QPushButton::clicked, this, &AiMarkdownViewerWidget::onToggleToc);
    connect(findBtn, &QPushButton::clicked, this, &AiMarkdownViewerWidget::onToggleFind);
    connect(fontDecBtn, &QPushButton::clicked, this, &AiMarkdownViewerWidget::onFontDec);
    connect(fontIncBtn, &QPushButton::clicked, this, &AiMarkdownViewerWidget::onFontInc);
    connect(openBtn, &QPushButton::clicked, this, &AiMarkdownViewerWidget::onOpenFileClicked);
    connect(copyBtn, &QPushButton::clicked, this, &AiMarkdownViewerWidget::onCopyClicked);
    connect(exportBtn, &QPushButton::clicked, this, &AiMarkdownViewerWidget::onExportClicked);
    connect(mSaveBtn, &QPushButton::clicked, this, &AiMarkdownViewerWidget::onSaveClicked);

    tb->addWidget(mPreviewBtn);
    tb->addWidget(mSplitBtn);
    tb->addWidget(mSourceBtn);
    tb->addSpacing(4);
    tb->addWidget(mTocBtn);
    tb->addWidget(findBtn);
    tb->addWidget(fontDecBtn);
    tb->addWidget(fontIncBtn);
    tb->addSpacing(4);
    tb->addWidget(openBtn);
    tb->addWidget(copyBtn);
    tb->addWidget(exportBtn);
    tb->addStretch(1);
    tb->addWidget(mSaveBtn);
    root->addWidget(mToolbar);

    // Search bar (Ctrl+F)
    mFindBar = new QFrame(this);
    mFindBar->setObjectName("aiMdFindBar");
    auto *fb = new QHBoxLayout(mFindBar);
    fb->setContentsMargins(6, 3, 6, 3);
    fb->setSpacing(4);
    mFindEdit = new QLineEdit(mFindBar);
    mFindEdit->setPlaceholderText(tr("Найти в документе..."));
    auto *prevBtn = AiDialogTheme::makeIconToolButton(AiIcon::ChevronLeft, isDarkTheme(), tr("Предыдущее совпадение"), false, 22, 11, mFindBar);
    auto *nextBtn = AiDialogTheme::makeIconToolButton(AiIcon::ChevronRight, isDarkTheme(), tr("Следующее совпадение"), false, 22, 11, mFindBar);
    mFindStatus = new QLabel(mFindBar);
    auto *closeFindBtn = AiDialogTheme::makeIconToolButton(AiIcon::Close, isDarkTheme(), tr("Закрыть поиск"), true, 22, 11, mFindBar);
    connect(mFindEdit, &QLineEdit::returnPressed, this, &AiMarkdownViewerWidget::onFindNext);
    connect(prevBtn, &QToolButton::clicked, this, &AiMarkdownViewerWidget::onFindPrev);
    connect(nextBtn, &QToolButton::clicked, this, &AiMarkdownViewerWidget::onFindNext);
    connect(closeFindBtn, &QToolButton::clicked, this, [this]() { mFindBar->setVisible(false); });
    fb->addWidget(new QLabel(tr("Поиск:"), mFindBar));
    fb->addWidget(mFindEdit, 1);
    fb->addWidget(prevBtn);
    fb->addWidget(nextBtn);
    fb->addWidget(mFindStatus);
    fb->addWidget(closeFindBtn);
    mFindBar->setVisible(false);
    root->addWidget(mFindBar);

    // Main area: TOC sidebar + (Source editor | Rendered preview)
    mMainSplitter = new QSplitter(Qt::Horizontal, this);

    mTocList = new QListWidget(mMainSplitter);
    mTocList->setMinimumWidth(140);
    mTocList->setMaximumWidth(280);
    mTocList->setWordWrap(true);
    connect(mTocList, &QListWidget::currentRowChanged, this, &AiMarkdownViewerWidget::onTocRowChanged);

    mContentSplitter = new QSplitter(Qt::Horizontal, mMainSplitter);

    mEditor = new QPlainTextEdit(mContentSplitter);
    mEditor->setPlaceholderText(tr("# Заголовок\n\nВведите или отредактируйте текст в формате Markdown..."));
    connect(mEditor, &QPlainTextEdit::textChanged, this, &AiMarkdownViewerWidget::onEditorTextChanged);

    mPreview = new QTextBrowser(mContentSplitter);
    mPreview->setOpenExternalLinks(false);
    mPreview->setOpenLinks(false);
    mPreview->setReadOnly(true);
    mPreview->document()->setDocumentMargin(8);
    connect(mPreview, &QTextBrowser::anchorClicked, this, &AiMarkdownViewerWidget::onAnchorClicked);

    mContentSplitter->addWidget(mEditor);
    mContentSplitter->addWidget(mPreview);
    mContentSplitter->setStretchFactor(0, 1);
    mContentSplitter->setStretchFactor(1, 1);

    mMainSplitter->addWidget(mTocList);
    mMainSplitter->addWidget(mContentSplitter);
    mMainSplitter->setStretchFactor(0, 0);
    mMainSplitter->setStretchFactor(1, 1);
    mMainSplitter->setSizes({200, 740});
    root->addWidget(mMainSplitter, 1);

    mDebounceTimer = new QTimer(this);
    mDebounceTimer->setSingleShot(true);
    mDebounceTimer->setInterval(180);
    connect(mDebounceTimer, &QTimer::timeout, this, &AiMarkdownViewerWidget::renderPreviewNow);

    // Keyboard shortcuts
    auto *scFind = new QShortcut(QKeySequence::Find, this);
    connect(scFind, &QShortcut::activated, this, &AiMarkdownViewerWidget::onToggleFind);
    auto *scSave = new QShortcut(QKeySequence::Save, this);
    connect(scSave, &QShortcut::activated, this, &AiMarkdownViewerWidget::onSaveClicked);

    AiHostRegistry::host()->connectThemeChanged(this, [this]() { applyThemeAndFont(); });

    updateModeUi();
    applyThemeAndFont();
}

void AiMarkdownViewerWidget::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeAndFont();
    }
}

bool AiMarkdownViewerWidget::isDarkTheme() const
{
    const int themeOv = AiHostRegistry::host()->themeOverride();
    if (themeOv == 2) return true;
    if (themeOv == 1) return false;
    const QColor baseCol = mPreview ? mPreview->palette().color(QPalette::Base) : palette().color(QPalette::Window);
    if (baseCol.isValid()) {
        return baseCol.lightness() < 128;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (QGuiApplication::styleHints() &&
        QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark) {
        return true;
    }
#endif
    return false;
}

void AiMarkdownViewerWidget::applyThemeAndFont()
{
    const bool dark = isDarkTheme();

    if (mTitleLabel) {
        mTitleLabel->setStyleSheet(QString("font-size: %1pt; font-weight: bold; color: %2;")
                                       .arg(mFontPointSize + 2)
                                       .arg(dark ? "#f1f5f9" : "#0f172a"));
    }
    if (mSubtitleLabel) {
        mSubtitleLabel->setStyleSheet(QString("font-size: 8.5pt; color: %1;")
                                          .arg(dark ? "#94a3b8" : "#64748b"));
    }

    if (mToolbar) {
        const QString saveStyle = dark
            ? "QWidget#aiMdToolbar QPushButton#aiSaveBtn { background-color: #1d4ed8; color: #ffffff; border: 1px solid #3b82f6; border-radius: 3px; font-weight: bold; }"
              "QWidget#aiMdToolbar QPushButton#aiSaveBtn:hover { background-color: #2563eb; }"
            : "QWidget#aiMdToolbar QPushButton#aiSaveBtn { background-color: #2563eb; color: #ffffff; border: 1px solid #1d4ed8; border-radius: 3px; font-weight: bold; }"
              "QWidget#aiMdToolbar QPushButton#aiSaveBtn:hover { background-color: #1d4ed8; }";
        mToolbar->setStyleSheet(
            "QWidget#aiMdToolbar QPushButton { min-width: 0px; min-height: 22px; max-height: 24px; padding: 0px 7px; font-size: 8.5pt; }"
            "QWidget#aiMdToolbar QPushButton#aiCompactBtn { min-width: 28px; max-width: 34px; padding: 0px 4px; font-weight: bold; }"
            + saveStyle);
    }

    if (mFindBar) {
        mFindBar->setStyleSheet(dark
            ? "QFrame#aiMdFindBar { background-color: #1e293b; border: 1px solid #334155; border-radius: 3px; }"
            : "QFrame#aiMdFindBar { background-color: #f1f5f9; border: 1px solid #cbd5e1; border-radius: 3px; }");
    }

    const QString mdScrollCss = dark
        ? QStringLiteral(
              " QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px; border: none; }"
              " QScrollBar::handle:vertical { background: #374151; min-height: 24px; border-radius: 3px; }"
              " QScrollBar::handle:vertical:hover { background: #4b5563; }"
              " QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; border: none; background: none; }"
              " QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
              " QScrollBar:horizontal { background: transparent; height: 7px; margin: 1px 2px; border: none; }"
              " QScrollBar::handle:horizontal { background: #374151; min-width: 24px; border-radius: 3px; }"
              " QScrollBar::handle:horizontal:hover { background: #4b5563; }"
              " QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; border: none; background: none; }"
              " QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
              " QAbstractScrollArea::corner { background: transparent; border: none; }")
        : QStringLiteral(
              " QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px; border: none; }"
              " QScrollBar::handle:vertical { background: #cbd5e1; min-height: 24px; border-radius: 3px; }"
              " QScrollBar::handle:vertical:hover { background: #94a3b8; }"
              " QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; border: none; background: none; }"
              " QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
              " QScrollBar:horizontal { background: transparent; height: 7px; margin: 1px 2px; border: none; }"
              " QScrollBar::handle:horizontal { background: #cbd5e1; min-width: 24px; border-radius: 3px; }"
              " QScrollBar::handle:horizontal:hover { background: #94a3b8; }"
              " QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; border: none; background: none; }"
              " QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
              " QAbstractScrollArea::corner { background: transparent; border: none; }");

    if (mEditor) {
        QFont ef(QStringLiteral("Consolas"));
        ef.setStyleHint(QFont::Monospace);
        ef.setPointSize(mFontPointSize);
        mEditor->setFont(ef);
        const QString edBg = dark ? QStringLiteral("background-color: #0d1117; color: #e5e7eb; ") : QStringLiteral("background-color: #ffffff; color: #0f172a; ");
        mEditor->setStyleSheet(QString("QPlainTextEdit { %1font-family: Consolas, monospace; font-size: %2pt; }").arg(edBg).arg(mFontPointSize) + mdScrollCss);
    }

    if (mPreview) {
        QFont pf = mPreview->font();
        pf.setPointSize(mFontPointSize);
        mPreview->setFont(pf);
        mPreview->document()->setDefaultFont(pf);
        const QString pvBg = dark ? QStringLiteral("background-color: #0d1117; color: #e5e7eb; ") : QStringLiteral("background-color: #ffffff; color: #0f172a; ");
        mPreview->setStyleSheet(QString("QTextBrowser { %1font-size: %2pt; padding: 6px; }").arg(pvBg).arg(mFontPointSize) + mdScrollCss);
    }

    if (mTocList) {
        mTocList->setStyleSheet(
            (dark
                 ? QStringLiteral("QListWidget { background-color: #0d1117; color: #e2e8f0; border: 1px solid #30363d; }")
                 : QStringLiteral("QListWidget { background-color: #ffffff; color: #0f172a; border: 1px solid #cbd5e1; }")) +
            mdScrollCss);
    }

    renderPreviewNow();
}

void AiMarkdownViewerWidget::setMarkdown(const QString &markdown, bool markClean)
{
    mCurrentMarkdown = markdown;
    mEditor->blockSignals(true);
    mEditor->setPlainText(markdown);
    mEditor->blockSignals(false);
    if (markClean) {
        mModified = false;
    }
    updateDirtyUi();
    renderPreviewNow();
}

QString AiMarkdownViewerWidget::markdown() const
{
    return mEditor ? mEditor->toPlainText() : mCurrentMarkdown;
}

void AiMarkdownViewerWidget::setEditable(bool editable)
{
    mEditable = editable;
    mEditor->setReadOnly(!editable);
    mSplitBtn->setVisible(editable);
    mSourceBtn->setVisible(editable);
    if (!editable && mMode != ViewMode::Preview) {
        setViewMode(ViewMode::Preview);
    }
    updateDirtyUi();
}

void AiMarkdownViewerWidget::setHeaderInfo(const QString &title, const QString &subtitle)
{
    mTitleLabel->setText(title);
    mTitleLabel->setVisible(!title.trimmed().isEmpty());
    mSubtitleLabel->setText(subtitle);
    mSubtitleLabel->setVisible(!subtitle.trimmed().isEmpty());
}

void AiMarkdownViewerWidget::setViewMode(ViewMode mode)
{
    if (!mEditable && mode != ViewMode::Preview) {
        mode = ViewMode::Preview;
    }
    mMode = mode;
    updateModeUi();
    if (mMode != ViewMode::Source) {
        renderPreviewNow();
    }
}

void AiMarkdownViewerWidget::setSaveHandler(std::function<bool(const QString &, QString *)> handler)
{
    mSaveHandler = std::move(handler);
    updateDirtyUi();
}

bool AiMarkdownViewerWidget::openLocalFile(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return false;
    }
    const QString text = QString::fromUtf8(f.readAll());
    f.close();
    mLocalFilePath = filePath;

    const QFileInfo fi(filePath);
    setHeaderInfo(fi.fileName(), QDir::toNativeSeparators(fi.absoluteFilePath()));
    setEditable(true);
    setSaveHandler([filePath](const QString &md, QString *errOut) -> bool {
        QFile out(filePath);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            if (errOut) *errOut = tr("Не удалось записать файл: %1").arg(filePath);
            return false;
        }
        out.write(md.toUtf8());
        out.close();
        return true;
    });
    setMarkdown(text, true);
    return true;
}

void AiMarkdownViewerWidget::updateModeUi()
{
    mPreviewBtn->setChecked(mMode == ViewMode::Preview);
    mSplitBtn->setChecked(mMode == ViewMode::Split);
    mSourceBtn->setChecked(mMode == ViewMode::Source);

    mEditor->setVisible(mMode == ViewMode::Split || mMode == ViewMode::Source);
    mPreview->setVisible(mMode == ViewMode::Preview || mMode == ViewMode::Split);
    mTocList->setVisible(mTocVisible && !mTocItems.isEmpty() && mMode != ViewMode::Source);
}

void AiMarkdownViewerWidget::updateDirtyUi()
{
    const bool canSave = mEditable && static_cast<bool>(mSaveHandler);
    mSaveBtn->setVisible(canSave);
    if (canSave) {
        mSaveBtn->setText(mModified ? tr("Сохранить *") : tr("Сохранить"));
        mSaveBtn->setEnabled(mModified);
    }
}

void AiMarkdownViewerWidget::onEditorTextChanged()
{
    mCurrentMarkdown = mEditor->toPlainText();
    mModified = true;
    updateDirtyUi();
    if (mMode == ViewMode::Split) {
        mDebounceTimer->start();
    }
}

void AiMarkdownViewerWidget::renderPreviewNow()
{
    if (!mPreview) return;
    const bool dark = isDarkTheme();
    mTocItems.clear();
    const QString html = renderMarkdownToHtml(mCurrentMarkdown, dark, mFontPointSize, &mTocItems);

    const QString linkCol = dark ? "#60a5fa" : "#1d4ed8";
    const QString textCol = dark ? "#e5e7eb" : "#1e293b";
    mPreview->document()->setDefaultStyleSheet(
        QString("body, div, p, li, td, th { color:%1; font-size:%3pt; } "
                "p { margin:0px 0px 5px 0px; } "
                "ul, ol { margin:2px 0px 6px 0px; padding-left:0px; } "
                "li { margin:1px 0px; } "
                "a { color:%2; text-decoration:underline; }")
            .arg(textCol, linkCol)
            .arg(mFontPointSize));
    mPreview->document()->setIndentWidth(qMax(20.0, mFontPointSize * 2.2));
    mPreview->setHtml(html);

    mTocList->blockSignals(true);
    mTocList->clear();
    for (const auto &item : mTocItems) {
        const QString indent = QString(qMax(0, item.level - 1) * 2, QChar(' '));
        auto *li = new QListWidgetItem(indent + item.title, mTocList);
        li->setData(Qt::UserRole, item.anchor);
        li->setToolTip(item.title);
    }
    mTocList->blockSignals(false);
    mTocList->setVisible(mTocVisible && mTocItems.size() >= 2 && mMode != ViewMode::Source);
}

void AiMarkdownViewerWidget::onTocRowChanged(int row)
{
    if (row < 0 || row >= mTocItems.size() || !mPreview) return;
    mPreview->scrollToAnchor(mTocItems[row].anchor);
}

void AiMarkdownViewerWidget::setTocVisible(bool visible)
{
    mTocVisible = visible;
    if (mTocBtn) {
        mTocBtn->blockSignals(true);
        mTocBtn->setChecked(mTocVisible);
        mTocBtn->blockSignals(false);
    }
    if (mTocList) {
        mTocList->setVisible(mTocVisible && !mTocItems.isEmpty() && mMode != ViewMode::Source);
    }
}

void AiMarkdownViewerWidget::onToggleToc()
{
    mTocVisible = mTocBtn->isChecked();
    mTocList->setVisible(mTocVisible && !mTocItems.isEmpty() && mMode != ViewMode::Source);
}

void AiMarkdownViewerWidget::onToggleFind()
{
    const bool show = !mFindBar->isVisible();
    mFindBar->setVisible(show);
    if (show) {
        mFindEdit->setFocus();
        mFindEdit->selectAll();
    }
}

void AiMarkdownViewerWidget::onFindNext()
{
    const QString q = mFindEdit->text();
    if (q.isEmpty()) return;
    bool found = false;
    if (mMode == ViewMode::Source) {
        found = mEditor->find(q);
        if (!found) {
            mEditor->moveCursor(QTextCursor::Start);
            found = mEditor->find(q);
        }
    } else {
        found = mPreview->find(q);
        if (!found) {
            mPreview->moveCursor(QTextCursor::Start);
            found = mPreview->find(q);
        }
    }
    mFindStatus->setText(found ? QString() : tr("Не найдено"));
}

void AiMarkdownViewerWidget::onFindPrev()
{
    const QString q = mFindEdit->text();
    if (q.isEmpty()) return;
    bool found = false;
    if (mMode == ViewMode::Source) {
        found = mEditor->find(q, QTextDocument::FindBackward);
        if (!found) {
            mEditor->moveCursor(QTextCursor::End);
            found = mEditor->find(q, QTextDocument::FindBackward);
        }
    } else {
        found = mPreview->find(q, QTextDocument::FindBackward);
        if (!found) {
            mPreview->moveCursor(QTextCursor::End);
            found = mPreview->find(q, QTextDocument::FindBackward);
        }
    }
    mFindStatus->setText(found ? QString() : tr("Не найдено"));
}

void AiMarkdownViewerWidget::onFontDec()
{
    if (mFontPointSize > 8) {
        mFontPointSize--;
        const auto id = AiHostRegistry::identity();
        QSettings(id.settingsOrg, id.settingsApp).setValue("mdViewerFontPointSize", mFontPointSize);
        applyThemeAndFont();
    }
}

void AiMarkdownViewerWidget::onFontInc()
{
    if (mFontPointSize < 18) {
        mFontPointSize++;
        const auto id = AiHostRegistry::identity();
        QSettings(id.settingsOrg, id.settingsApp).setValue("mdViewerFontPointSize", mFontPointSize);
        applyThemeAndFont();
    }
}

void AiMarkdownViewerWidget::onOpenFileClicked()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Открыть Markdown-документ"),
        QString(),
        tr("Markdown (*.md *.markdown);;Текстовые файлы (*.txt);;Все файлы (*.*)"));
    if (path.isEmpty()) return;
    if (!openLocalFile(path)) {
        QMessageBox::warning(this, tr("Ошибка"), tr("Не удалось открыть файл: %1").arg(path));
    }
}

void AiMarkdownViewerWidget::onExportClicked()
{
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Экспорт документа"),
        QStringLiteral("document.html"),
        tr("HTML-страница (*.html);;Markdown (*.md)"));
    if (path.isEmpty()) return;

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QMessageBox::warning(this, tr("Ошибка"), tr("Не удалось сохранить файл: %1").arg(path));
        return;
    }
    if (path.endsWith(QStringLiteral(".html"), Qt::CaseInsensitive)) {
        const QString bodyHtml = renderMarkdownToHtml(mCurrentMarkdown, false, mFontPointSize);
        const QString fullHtml = QStringLiteral(
            "<!DOCTYPE html><html lang='ru'><head><meta charset='utf-8'>"
            "<style>body{font-family:'Segoe UI',Arial,sans-serif;max-width:960px;margin:24px auto;padding:0 16px;color:#1e293b;line-height:1.55;}</style>"
            "</head><body>%1</body></html>").arg(bodyHtml);
        f.write(fullHtml.toUtf8());
    } else {
        f.write(mCurrentMarkdown.toUtf8());
    }
    f.close();
}

void AiMarkdownViewerWidget::onCopyClicked()
{
    if (QApplication::clipboard()) {
        QApplication::clipboard()->setText(mCurrentMarkdown);
    }
}

void AiMarkdownViewerWidget::onSaveClicked()
{
    if (!mEditable || !mSaveHandler) return;
    QString err;
    if (mSaveHandler(mCurrentMarkdown, &err)) {
        mModified = false;
        updateDirtyUi();
        emit saved();
    } else {
        QMessageBox::warning(this, tr("Ошибка сохранения"),
                             err.isEmpty() ? tr("Не удалось сохранить изменения.") : err);
    }
}

void AiMarkdownViewerWidget::onAnchorClicked(const QUrl &url)
{
    if (url.scheme().isEmpty() && !url.fragment().isEmpty()) {
        mPreview->scrollToAnchor(url.fragment());
        return;
    }

    AiPolicyRequest req;
    req.channel = QStringLiteral("interactive_chat");
    req.runtimeProfile = AiPrivacyShield::runtimeProfile();
    req.userConfig = mPolicyConfig;
    const AiPolicyDecision dec = AiUnifiedPolicyEngine::evaluateLinkOpen(url, req);
    if (!dec.allowed) {
        AiSecurityAuditEvent sev;
        sev.channel = QStringLiteral("link_guard");
        sev.outcome = QStringLiteral("blocked");
        sev.decisionCode = dec.decisionCode;
        sev.basis = dec.reason;
        sev.providerName = url.scheme().toUpper();
        sev.host = url.host();
        AiSecurityAuditCenter::instance().recordEvent(sev);
        emit linkBlocked(url, dec.decisionCode, dec.reason);
        return;
    }

    if (url.scheme() == QStringLiteral("http") || url.scheme() == QStringLiteral("https") ||
        url.scheme() == QStringLiteral("file")) {
        QDesktopServices::openUrl(url);
        return;
    }
    emit linkActivated(url);
}

QString AiMarkdownViewerWidget::renderMarkdownToHtml(const QString &markdown,
                                                     bool dark,
                                                     int fontPointSize,
                                                     QList<AiMdTocItem> *tocOut)
{
    Q_UNUSED(fontPointSize);

    const QString textFg = dark ? "#e5e7eb" : "#1e293b";
    const QString hColor = dark ? "#f8fafc" : "#0f172a";
    const QString hLine = dark ? "#334155" : "#cbd5e1";
    const QString codeBg = dark ? "#1e242c" : "#f1f5f9";
    const QString codeFg = dark ? "#e2e8f0" : "#0f172a";
    const QString codeBorder = dark ? "#3b4452" : "#cbd5e1";
    const QString quoteBg = dark ? "#1b2836" : "#f8fafc";
    const QString quoteBorder = dark ? "#3b82f6" : "#2563eb";
    const QString quoteFg = dark ? "#cbd5e1" : "#334155";
    const QString thBg = dark ? "#2a3340" : "#e2e8f0";
    const QString thFg = dark ? "#f8fafc" : "#0f172a";
    const QString tdBg1 = dark ? "#1b2028" : "#ffffff";
    const QString tdBg2 = dark ? "#222832" : "#f8fafc";
    const QString tblBorder = dark ? "#475569" : "#cbd5e1";

    auto formatInline = [&](const QString &raw) -> QString {
        QString s = raw.toHtmlEscaped();
        static const QRegularExpression linkRe(R"(\[([^\]]+)\]\(((?:vproject|file|https?)://[^\s\)]+)\))");
        s.replace(linkRe, R"(<a href="\2">\1</a>)");
        static const QRegularExpression boldRe(R"(\*\*([^*]+)\*\*)");
        s.replace(boldRe, R"(<b>\1</b>)");
        static const QRegularExpression italicRe(R"((^|[^*])\*([^*\n]+)\*([^*]|$))");
        s.replace(italicRe, R"(\1<i>\2</i>\3)");
        static const QRegularExpression strikeRe(R"(~~([^~]+)~~)");
        s.replace(strikeRe, R"(<s>\1</s>)");
        static const QRegularExpression codeRe(R"(`([^`]+)`)");
        s.replace(codeRe, QString("<code style='background-color:%1; color:%2; padding:1px 4px; font-family:Consolas,monospace;'>\\1</code>").arg(codeBg, codeFg));
        return s;
    };

    auto splitTableRow = [](const QString &line) -> QStringList {
        QString t = line.trimmed();
        if (t.startsWith('|')) t.remove(0, 1);
        if (t.endsWith('|')) t.chop(1);
        QStringList cells = t.split('|');
        for (QString &c : cells) c = c.trimmed();
        return cells;
    };

    auto isTableSeparator = [](const QString &line) -> bool {
        const QString t = line.trimmed();
        if (!t.contains('|') || !t.contains('-')) return false;
        static const QRegularExpression sepRe(R"(^\|?(\s*:?-{2,}:?\s*\|)+\s*:?-{2,}:?\s*\|?$)");
        return sepRe.match(t).hasMatch();
    };

    const QStringList lines = markdown.split('\n');
    QString out = QString("<div style='color:%1;'>").arg(textFg);
    bool inCode = false;
    QString codeLang;
    QStringList codeLines;
    bool inUl = false;
    bool inOl = false;
    bool inQuote = false;
    QStringList quoteLines;
    QStringList paraLines;
    int secCounter = 0;

    auto flushParagraph = [&]() {
        if (paraLines.isEmpty()) return;
        QStringList formatted;
        for (const QString &pl : paraLines) {
            formatted.append(formatInline(pl));
        }
        out += QString("<p style='margin:0px 0px 5px 0px;'>%1</p>").arg(formatted.join(QStringLiteral("<br>")));
        paraLines.clear();
    };
    auto closeLists = [&]() {
        if (inUl) { out += "</ul>"; inUl = false; }
        if (inOl) { out += "</ol>"; inOl = false; }
    };
    auto flushQuote = [&]() {
        if (!inQuote) return;
        inQuote = false;
        QStringList formatted;
        for (const QString &ql : quoteLines) formatted.append(formatInline(ql));
        out += QString("<div style='margin:4px 0px 6px 0px; padding:5px 9px; background-color:%1; border-left:3px solid %2; color:%3;'>%4</div>")
                   .arg(quoteBg, quoteBorder, quoteFg, formatted.join(QStringLiteral("<br>")));
        quoteLines.clear();
    };

    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines[i];
        const QString trimmed = line.trimmed();

        if (trimmed.startsWith("```")) {
            flushParagraph();
            closeLists();
            flushQuote();
            if (!inCode) {
                inCode = true;
                codeLang = trimmed.mid(3).trimmed();
                codeLines.clear();
            } else {
                inCode = false;
                QString langHdr;
                if (!codeLang.isEmpty()) {
                    langHdr = QString("<div style='font-size:85%; color:%1; margin-bottom:2px;'>%2</div>")
                                  .arg(quoteFg, codeLang.toHtmlEscaped());
                }
                out += QString("<div style='background-color:%1; color:%2; padding:6px 9px; margin:4px 0px 6px 0px; border:1px solid %3;'>"
                               "%4<pre style='margin:0px; font-family:Consolas,monospace; font-size:92%;'>%5</pre></div>")
                           .arg(codeBg, codeFg, codeBorder, langHdr, codeLines.join("\n").toHtmlEscaped());
            }
            continue;
        }
        if (inCode) {
            codeLines.append(line);
            continue;
        }

        if (trimmed.startsWith('>')) {
            flushParagraph();
            closeLists();
            inQuote = true;
            QString qText = trimmed.mid(1);
            if (qText.startsWith(' ')) qText.remove(0, 1);
            quoteLines.append(qText);
            continue;
        } else {
            flushQuote();
        }

        if (trimmed.contains('|') && (i + 1 < lines.size()) && isTableSeparator(lines[i + 1])) {
            flushParagraph();
            closeLists();
            const QStringList headers = splitTableRow(line);
            out += QString("<table border='1' cellspacing='0' cellpadding='4' width='100%' "
                           "style='border-collapse:collapse; border-color:%1; margin:4px 0px 6px 0px;'>"
                           "<thead><tr style='background-color:%2; color:%3;'>")
                       .arg(tblBorder, thBg, thFg);
            for (const QString &h : headers) {
                out += QString("<th style='background-color:%1; color:%2; padding:4px 7px; text-align:left;'>%3</th>")
                           .arg(thBg, thFg, formatInline(h));
            }
            out += "</tr></thead><tbody>";
            i += 2;
            int rowIdx = 0;
            while (i < lines.size() && lines[i].trimmed().contains('|') && !lines[i].trimmed().isEmpty()) {
                const QStringList cells = splitTableRow(lines[i]);
                const QString rowBg = (rowIdx % 2 == 0) ? tdBg1 : tdBg2;
                out += "<tr>";
                for (int c = 0; c < qMax(headers.size(), cells.size()); ++c) {
                    const QString val = c < cells.size() ? cells[c] : QString();
                    out += QString("<td style='background-color:%1; color:%2; padding:3px 7px;'>%3</td>")
                               .arg(rowBg, textFg, formatInline(val));
                }
                out += "</tr>";
                ++rowIdx;
                ++i;
            }
            out += "</tbody></table>";
            --i;
            continue;
        }

        if (trimmed == "---" || trimmed == "***" || trimmed == "___") {
            flushParagraph();
            closeLists();
            out += QString("<hr style='border:none; border-top:1px solid %1; margin:6px 0px;'>").arg(hLine);
            continue;
        }

        static const QRegularExpression headingRe(R"(^(#{1,4})\s+(.+)$)");
        const auto hMatch = headingRe.match(trimmed);
        if (hMatch.hasMatch()) {
            flushParagraph();
            closeLists();
            const int lvl = hMatch.captured(1).size();
            const QString titleRaw = hMatch.captured(2).trimmed();
            const QString anchor = QString("sec_%1").arg(++secCounter);
            if (tocOut && lvl <= 3) {
                QString cleanTitle = titleRaw;
                cleanTitle.remove("**").remove('`');
                tocOut->append(AiMdTocItem{lvl, cleanTitle, anchor});
            }
            const QString sz = lvl == 1 ? "135%" : (lvl == 2 ? "118%" : (lvl == 3 ? "108%" : "102%"));
            const QString topM = lvl == 1 ? "8px" : (lvl == 2 ? "7px" : "5px");
            const QString borderCss = (lvl <= 2) ? QString(" border-bottom:1px solid %1; padding-bottom:2px;").arg(hLine) : QString();
            out += QString("<div style='font-weight:bold; font-size:%2; color:%3; margin:%6 0px 3px 0px;%4'><a name='%1'></a>%5</div>")
                       .arg(anchor, sz, hColor, borderCss, formatInline(titleRaw), topM);
            continue;
        }

        // GitHub checklist items (- [x] / - [ ])
        static const QRegularExpression taskRe(R"(^[-*•]\s+\[([ xX])\]\s+(.+)$)");
        const auto taskMatch = taskRe.match(trimmed);
        if (taskMatch.hasMatch()) {
            flushParagraph();
            if (inOl) { out += "</ol>"; inOl = false; }
            if (!inUl) { out += "<ul style='margin:2px 0px 5px 0px; padding-left:0px; list-style-type:none;'>"; inUl = true; }
            const bool checked = taskMatch.captured(1).compare("x", Qt::CaseInsensitive) == 0;
            const QString box = checked ? QStringLiteral("☑ ") : QStringLiteral("☐ ");
            out += "<li style='margin:1px 0px;'>" + box + formatInline(taskMatch.captured(2)) + "</li>";
            continue;
        }

        static const QRegularExpression ulRe(R"(^[-*•]\s+(.+)$)");
        const auto ulMatch = ulRe.match(trimmed);
        if (ulMatch.hasMatch()) {
            flushParagraph();
            if (inOl) { out += "</ol>"; inOl = false; }
            if (!inUl) { out += "<ul style='margin:2px 0px 5px 0px; padding-left:0px;'>"; inUl = true; }
            out += "<li style='margin:1px 0px;'>" + formatInline(ulMatch.captured(1)) + "</li>";
            continue;
        }

        static const QRegularExpression olRe(R"(^\d+\.\s+(.+)$)");
        const auto olMatch = olRe.match(trimmed);
        if (olMatch.hasMatch()) {
            flushParagraph();
            if (inUl) { out += "</ul>"; inUl = false; }
            if (!inOl) { out += "<ol style='margin:2px 0px 5px 0px; padding-left:0px;'>"; inOl = true; }
            out += "<li style='margin:1px 0px;'>" + formatInline(olMatch.captured(1)) + "</li>";
            continue;
        }

        if (trimmed.isEmpty()) {
            flushParagraph();
            closeLists();
        } else {
            closeLists();
            paraLines.append(line);
        }
    }

    flushParagraph();
    flushQuote();
    if (inCode) {
        out += QString("<pre style='background-color:%1; color:%2; padding:6px 9px; margin:4px 0px;'>%3</pre>")
                   .arg(codeBg, codeFg, codeLines.join("\n").toHtmlEscaped());
    }
    closeLists();
    out += "</div>";
    return out;
}

// =========================================================================
// AiMarkdownViewerDialog
// =========================================================================

AiMarkdownViewerDialog::AiMarkdownViewerDialog(const QString &windowTitle, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(windowTitle);
    setWindowFlags(windowFlags() | Qt::WindowMinMaxButtonsHint);
    resize(960, 660);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    mViewer = new AiMarkdownViewerWidget(this);
    root->addWidget(mViewer, 1);

    mFooterLayout = new QHBoxLayout();
    mFooterLayout->setContentsMargins(0, 0, 0, 0);
    mFooterLayout->addStretch(1);
    auto *closeBtn = new QPushButton(tr("Закрыть"), this);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
    mFooterLayout->addWidget(closeBtn);
    root->addLayout(mFooterLayout);
}

QPushButton *AiMarkdownViewerDialog::addFooterButton(const QString &text)
{
    auto *btn = new QPushButton(text, this);
    mFooterLayout->insertWidget(0, btn);
    return btn;
}

void AiMarkdownViewerDialog::closeEvent(QCloseEvent *event)
{
    if (mViewer && mViewer->isModified()) {
        const auto ans = QMessageBox::question(
            this,
            tr("Несохранённые изменения"),
            tr("В документе есть несохранённые правки. Закрыть без сохранения?"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (ans != QMessageBox::Yes) {
            event->ignore();
            return;
        }
    }
    QDialog::closeEvent(event);
}
