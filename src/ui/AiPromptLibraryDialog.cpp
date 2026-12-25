#include "AiPromptLibraryDialog.h"
#include "AiDialogTheme.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCursor>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSet>
#include <QShowEvent>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace {

QString promptLibDarkStyleSheet()
{
    return QStringLiteral(
        "QDialog { background-color: #0d1117; color: #e2e8f0; }"
        "QWidget { color: #e2e8f0; }"
        "QGroupBox { background-color: #0d1117; border: 1px solid #30363d; border-radius: 6px; margin-top: 10px; padding-top: 8px; color: #e2e8f0; }"
        "QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 10px; padding: 0 4px; color: #cbd5e1; }"
        "QTableWidget { background-color: #0d1117; alternate-background-color: #161b22; color: #e2e8f0; gridline-color: #30363d; border: 1px solid #30363d; selection-background-color: #1f6feb; selection-color: #ffffff; }"
        "QHeaderView, QHeaderView::section, QTableCornerButton::section { background-color: #161b22; color: #cbd5e1; border: 1px solid #30363d; min-height: 24px; padding: 3px 6px; }"
        "QLineEdit, QComboBox, QPlainTextEdit { background-color: #161b22; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 3px 6px; }"
        "QLineEdit:read-only, QPlainTextEdit:read-only { background-color: #11161d; color: #cbd5e1; }"
        "QComboBox QAbstractItemView { background-color: #161b22; color: #f1f5f9; selection-background-color: #1f6feb; border: 1px solid #30363d; }"
        "QPushButton { background-color: #21262d; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 4px 10px; }"
        "QPushButton:hover { background-color: #30363d; }"
        "QPushButton:disabled { color: #64748b; background-color: #161b22; }"
        "QCheckBox, QLabel { color: #e2e8f0; background: transparent; }"
        "QCheckBox { min-height: 22px; spacing: 6px; }"
        "QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid #64748b; border-radius: 3px; background-color: #161b22; }"
        "QCheckBox::indicator:checked { background-color: #1f6feb; border: 2px solid #93c5fd; }"
        "QSplitter::handle { background-color: #30363d; }");
}

void setupExpandingCombo(QComboBox *cb, int minChars = 10)
{
    cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    cb->setMinimumContentsLength(minChars);
    cb->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    cb->setMinimumWidth(90);
}

void setupExpandingEdit(QLineEdit *le, int minW = 90)
{
    le->setMinimumWidth(minW);
    le->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QStringList defaultCategories()
{
    return {
        QStringLiteral("Общие"),
        QStringLiteral("Чертежи DWG"),
        QStringLiteral("Документы Word / PDF"),
        QStringLiteral("Таблицы Excel"),
        QStringLiteral("Экспертиза"),
        QStringLiteral("ГИП / Управление"),
        QStringLiteral("ТИМ / IFC")
    };
}

} // namespace

AiPromptLibraryDialog::AiPromptLibraryDialog(const QList<BuiltInRef> &builtIns,
                                             bool darkTheme,
                                             QWidget *parent)
    : QDialog(parent)
    , mDarkTheme(darkTheme)
    , mBuiltIns(builtIns)
{
    setWindowTitle(tr("Библиотека промптов и сценариев ИИ"));
    setMinimumSize(760, 500);
    resize(960, 640);
    setWindowFlags(windowFlags() | Qt::WindowMaximizeButtonHint);

    buildUi();
    reloadFromStorage();
}

void AiPromptLibraryDialog::showEvent(QShowEvent *ev)
{
    QDialog::showEvent(ev);
    if (!mGeometryClamped) {
        mGeometryClamped = true;
        clampToAvailableScreen();
        QPointer<AiPromptLibraryDialog> self(this);
        QTimer::singleShot(0, this, [self]() {
            if (self && self->isVisible()) self->clampToAvailableScreen();
        });
    }
}

void AiPromptLibraryDialog::clampToAvailableScreen()
{
    QScreen *scr = parentWidget() && parentWidget()->window()
        ? parentWidget()->window()->screen()
        : screen();
    if (!scr) scr = QGuiApplication::screenAt(QCursor::pos());
    if (!scr) scr = QGuiApplication::primaryScreen();
    if (!scr) return;
    const QRect avail = scr->availableGeometry();
    if (!avail.isValid()) return;
    const int maxW = qMax(680, avail.width() - 32);
    const int maxH = qMax(440, avail.height() - 64);
    if (minimumWidth() > maxW || minimumHeight() > maxH) {
        setMinimumSize(qMin(minimumWidth(), maxW), qMin(minimumHeight(), maxH));
    }
    const int w = qMin(width(), maxW);
    const int h = qMin(height(), maxH);
    if (w != width() || h != height()) resize(w, h);
    const int minX = avail.left() + 4;
    const int maxX = qMax(minX, avail.right() - w - 4);
    const int minY = avail.top() + 8;
    const int maxY = qMax(minY, avail.bottom() - h - 8);
    move(qBound(minX, avail.center().x() - w / 2, maxX),
         qBound(minY, avail.center().y() - h / 2, maxY));
}

void AiPromptLibraryDialog::buildUi()
{
    AiDialogTheme::apply(this, mDarkTheme);
    const AiDialogPalette pal = AiDialogTheme::palette(mDarkTheme);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *bodyWrap = new QWidget(this);
    auto *bodyLay = new QVBoxLayout(bodyWrap);
    bodyLay->setContentsMargins(12, 12, 12, 10);
    bodyLay->setSpacing(10);

    // Header + storage badge
    auto *hdrRow = new QHBoxLayout();
    auto *titleLbl = new QLabel(tr("Библиотека промптов и сценариев"), bodyWrap);
    titleLbl->setStyleSheet(QStringLiteral("font-size: 11.5pt; font-weight: 700; color: %1;").arg(pal.textPrimary.name()));
    mStorageBanner = new QLabel(bodyWrap);
    mStorageBanner->setWordWrap(false);
    mStorageBanner->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(pal.textMuted.name()));
    hdrRow->addWidget(titleLbl, 0);
    hdrRow->addStretch(1);
    hdrRow->addWidget(mStorageBanner, 0);
    bodyLay->addLayout(hdrRow);

    // Filter bar
    auto *fltRow = new QHBoxLayout();
    fltRow->setSpacing(6);
    mSearchEdit = new QLineEdit(bodyWrap);
    setupExpandingEdit(mSearchEdit, 140);
    mSearchEdit->setClearButtonEnabled(true);
    mSearchEdit->setPlaceholderText(tr("Поиск по названию, тегам, описанию или тексту…"));
    connect(mSearchEdit, &QLineEdit::textChanged, this, &AiPromptLibraryDialog::applyFilters);

    mScopeFilter = new QComboBox(bodyWrap);
    setupExpandingCombo(mScopeFilter, 10);
    mScopeFilter->addItem(tr("Все доступные"), QStringLiteral("all"));
    mScopeFilter->addItem(tr("Общие (команда)"), QStringLiteral("shared"));
    mScopeFilter->addItem(tr("Мои личные"), QStringLiteral("personal"));
    mScopeFilter->addItem(tr("Базовые (встроенные)"), QStringLiteral("builtin"));
    connect(mScopeFilter, qOverload<int>(&QComboBox::currentIndexChanged), this, &AiPromptLibraryDialog::applyFilters);

    mCategoryFilter = new QComboBox(bodyWrap);
    setupExpandingCombo(mCategoryFilter, 10);
    mCategoryFilter->addItem(tr("Все категории"), QString());
    connect(mCategoryFilter, qOverload<int>(&QComboBox::currentIndexChanged), this, &AiPromptLibraryDialog::applyFilters);

    auto *refreshBtn = new QPushButton(tr("Обновить"), bodyWrap);
    refreshBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Refresh, mDarkTheme, false, 13));
    refreshBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    connect(refreshBtn, &QPushButton::clicked, this, &AiPromptLibraryDialog::reloadFromStorage);

    fltRow->addWidget(mSearchEdit, 2);
    fltRow->addWidget(mScopeFilter, 1);
    fltRow->addWidget(mCategoryFilter, 1);
    fltRow->addWidget(refreshBtn, 0);
    bodyLay->addLayout(fltRow);

    // Main split view
    auto *splitter = new QSplitter(Qt::Horizontal, bodyWrap);
    splitter->setChildrenCollapsible(false);

    // Left: table of prompts
    auto *leftWrap = new QWidget(splitter);
    auto *leftLay = new QVBoxLayout(leftWrap);
    leftLay->setContentsMargins(0, 0, 2, 0);
    leftLay->setSpacing(6);

    mTable = new QTableWidget(0, 3, leftWrap);
    mTable->setMinimumWidth(290);
    mTable->setHorizontalHeaderLabels({tr("Название"), tr("Доступ"), tr("Исп.")});
    AiDialogTheme::styleDataTable(mTable);
    mTable->horizontalHeader()->setMinimumSectionSize(38);
    mTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    mTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    mTable->setColumnWidth(1, 82);
    mTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Fixed);
    mTable->setColumnWidth(2, 46);
    mTable->setSelectionMode(QAbstractItemView::SingleSelection);
    connect(mTable, &QTableWidget::itemSelectionChanged, this, &AiPromptLibraryDialog::onSelectionChanged);
    connect(mTable, &QTableWidget::cellDoubleClicked, this, [this](int, int) { onInsertClicked(); });
    leftLay->addWidget(mTable, 1);

    auto *leftBtns = new QHBoxLayout();
    leftBtns->setSpacing(6);
    auto *newBtn = new QPushButton(tr("Новый"), leftWrap);
    newBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Plus, mDarkTheme, false, 13));
    mDupBtn = new QPushButton(tr("Копия"), leftWrap);
    mDupBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Copy, mDarkTheme, false, 13));
    mDeleteBtn = new QPushButton(tr("Удалить"), leftWrap);
    mDeleteBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Trash, mDarkTheme, false, 13));
    mDeleteBtn->setProperty("aiRole", QStringLiteral("danger"));
    auto *ioBtn = new QPushButton(tr("JSON"), leftWrap);
    ioBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Download, mDarkTheme, false, 13));
    auto *ioMenu = new QMenu(ioBtn);
    connect(ioMenu->addAction(tr("Экспорт промптов в JSON…")), &QAction::triggered,
            this, &AiPromptLibraryDialog::onExportJsonClicked);
    connect(ioMenu->addAction(tr("Импорт промптов из JSON…")), &QAction::triggered,
            this, &AiPromptLibraryDialog::onImportJsonClicked);
    ioBtn->setMenu(ioMenu);
    for (auto *b : {newBtn, mDupBtn, mDeleteBtn, ioBtn}) {
        b->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    }
    leftBtns->addWidget(newBtn);
    leftBtns->addWidget(mDupBtn);
    leftBtns->addWidget(mDeleteBtn);
    leftBtns->addStretch(1);
    leftBtns->addWidget(ioBtn);
    leftLay->addLayout(leftBtns);

    // Right: editor pane
    auto *editorBox = new QGroupBox(tr("Параметры и текст промпта"), splitter);
    auto *edLay = new QVBoxLayout(editorBox);
    edLay->setContentsMargins(0, 0, 0, 0);
    edLay->setSpacing(8);

    auto *form = new QFormLayout();
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::DontWrapRows);
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(7);

    mTitleEdit = new QLineEdit(editorBox);
    setupExpandingEdit(mTitleEdit);
    mTitleEdit->setPlaceholderText(tr("Например: Проверка ПЗ на соответствие СП и ГОСТ"));

    mCategoryEdit = new QComboBox(editorBox);
    mCategoryEdit->setEditable(true);
    setupExpandingCombo(mCategoryEdit, 10);
    mCategoryEdit->addItems(defaultCategories());

    mScopeEdit = new QComboBox(editorBox);
    setupExpandingCombo(mScopeEdit, 12);
    mScopeEdit->addItem(tr("Общий (для всей команды)"), true);
    mScopeEdit->addItem(tr("Личный (только для меня)"), false);

    mPinnedCheck = new QCheckBox(tr("Закрепить в меню «Сценарии»"), editorBox);

    mTagsEdit = new QLineEdit(editorBox);
    setupExpandingEdit(mTagsEdit);
    mTagsEdit->setPlaceholderText(tr("теги через запятую: гост, экспертиза, штамп"));

    mDescEdit = new QLineEdit(editorBox);
    setupExpandingEdit(mDescEdit);
    mDescEdit->setPlaceholderText(tr("Краткое пояснение, когда применять этот сценарий"));

    form->addRow(tr("Название:"), mTitleEdit);
    form->addRow(tr("Категория:"), mCategoryEdit);
    form->addRow(tr("Доступ:"), mScopeEdit);
    form->addRow(QString(), mPinnedCheck);
    form->addRow(tr("Теги:"), mTagsEdit);
    form->addRow(tr("Описание:"), mDescEdit);
    edLay->addLayout(form);

    mPromptEdit = new QPlainTextEdit(editorBox);
    mPromptEdit->setPlaceholderText(tr("Введите текст инструкции (промпта) для ИИ-инженера…"));
    mPromptEdit->setMinimumHeight(140);
    edLay->addWidget(mPromptEdit, 1);

    auto *edFoot = new QHBoxLayout();
    mMetaLabel = new QLabel(editorBox);
    mMetaLabel->setWordWrap(true);
    mMetaLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 8.2pt;").arg(pal.textMuted.name()));
    mSaveBtn = new QPushButton(tr("Сохранить"), editorBox);
    mSaveBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Check, mDarkTheme, false, 13));
    mSaveBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    edFoot->addWidget(mMetaLabel, 1);
    edFoot->addWidget(mSaveBtn, 0);
    edLay->addLayout(edFoot);

    splitter->addWidget(leftWrap);
    splitter->addWidget(editorBox);
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 5);
    splitter->setSizes({340, 440});
    bodyLay->addWidget(splitter, 1);
    root->addWidget(bodyWrap, 1);

    // Unified footer bar
    auto *footerBar = new QFrame(this);
    footerBar->setObjectName(QStringLiteral("aiDialogFooterBar"));
    footerBar->setStyleSheet(AiDialogTheme::footerBarStyle(mDarkTheme));
    auto *btnRow = new QHBoxLayout(footerBar);
    btnRow->setContentsMargins(12, 8, 12, 8);
    btnRow->setSpacing(8);

    mInsertBtn = new QPushButton(tr("Вставить в чат"), footerBar);
    mSendBtn = new QPushButton(tr("Отправить"), footerBar);
    mSendBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Play, mDarkTheme, true, 12));
    mSendBtn->setProperty("aiRole", QStringLiteral("primary"));
    mSendBtn->setDefault(true);
    auto *closeBtn = new QPushButton(tr("Закрыть"), footerBar);

    for (auto *b : {mInsertBtn, mSendBtn, closeBtn}) {
        b->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    }

    connect(newBtn, &QPushButton::clicked, this, &AiPromptLibraryDialog::onNewClicked);
    connect(mDupBtn, &QPushButton::clicked, this, &AiPromptLibraryDialog::onDuplicateClicked);
    connect(mSaveBtn, &QPushButton::clicked, this, &AiPromptLibraryDialog::onSaveClicked);
    connect(mDeleteBtn, &QPushButton::clicked, this, &AiPromptLibraryDialog::onDeleteClicked);
    connect(mInsertBtn, &QPushButton::clicked, this, &AiPromptLibraryDialog::onInsertClicked);
    connect(mSendBtn, &QPushButton::clicked, this, &AiPromptLibraryDialog::onSendClicked);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);

    btnRow->addStretch(1);
    btnRow->addWidget(mInsertBtn);
    btnRow->addWidget(mSendBtn);
    btnRow->addWidget(closeBtn);
    root->addWidget(footerBar, 0);
}

void AiPromptLibraryDialog::reloadFromStorage()
{
    auto *host = AiHostRegistry::host();
    if (mStorageBanner) {
        mStorageBanner->setText(host->remotePromptsStorageLabel());
    }
    QString err;
    mStoredItems.clear();
    host->listSharedPrompts(mStoredItems, &err);
    refreshCategoryFilter();
    applyFilters();
    if (!err.isEmpty() && mMetaLabel) {
        mMetaLabel->setText(tr("⚠️ %1").arg(err));
    }
}

void AiPromptLibraryDialog::refreshCategoryFilter()
{
    const QString prev = mCategoryFilter->currentData().toString();
    QSet<QString> cats;
    for (const QString &c : defaultCategories()) cats.insert(c);
    for (const auto &it : mStoredItems) {
        if (!it.category.trimmed().isEmpty()) cats.insert(it.category.trimmed());
    }
    for (const auto &b : mBuiltIns) {
        if (!b.category.trimmed().isEmpty()) cats.insert(b.category.trimmed());
    }
    QStringList sorted = cats.values();
    sorted.sort(Qt::CaseInsensitive);

    mCategoryFilter->blockSignals(true);
    mCategoryFilter->clear();
    mCategoryFilter->addItem(tr("Все категории"), QString());
    for (const QString &c : sorted) {
        mCategoryFilter->addItem(c, c);
    }
    const int restoreIdx = mCategoryFilter->findData(prev);
    if (restoreIdx >= 0) mCategoryFilter->setCurrentIndex(restoreIdx);
    mCategoryFilter->blockSignals(false);
}

void AiPromptLibraryDialog::applyFilters()
{
    const QString needle = mSearchEdit ? mSearchEdit->text().trimmed().toLower() : QString();
    const QString scope = mScopeFilter ? mScopeFilter->currentData().toString() : QStringLiteral("all");
    const QString cat = mCategoryFilter ? mCategoryFilter->currentData().toString() : QString();

    auto matches = [&](const AiSharedPromptItem &it, bool isBuiltIn) -> bool {
        if (scope == QLatin1String("shared") && (isBuiltIn || !it.isShared)) return false;
        if (scope == QLatin1String("personal") && (isBuiltIn || it.isShared)) return false;
        if (scope == QLatin1String("builtin") && !isBuiltIn) return false;
        if (!cat.isEmpty() && it.category.compare(cat, Qt::CaseInsensitive) != 0) return false;
        if (!needle.isEmpty()) {
            const bool hit = it.title.toLower().contains(needle) ||
                             it.description.toLower().contains(needle) ||
                             it.tags.toLower().contains(needle) ||
                             it.category.toLower().contains(needle) ||
                             it.promptText.toLower().contains(needle) ||
                             it.authorName.toLower().contains(needle);
            if (!hit) return false;
        }
        return true;
    };

    mVisibleEntries.clear();
    for (const auto &it : mStoredItems) {
        if (matches(it, false)) {
            mVisibleEntries.append(DisplayEntry{false, it});
        }
    }
    for (const auto &b : mBuiltIns) {
        AiSharedPromptItem wrap;
        wrap.title = b.title;
        wrap.category = b.category.isEmpty() ? QStringLiteral("Общие") : b.category;
        wrap.description = b.description;
        wrap.promptText = b.promptText;
        wrap.isShared = true;
        wrap.isPinned = false;
        wrap.canEdit = false;
        wrap.authorName = tr("Система");
        if (matches(wrap, true)) {
            mVisibleEntries.append(DisplayEntry{true, wrap});
        }
    }

    const qint64 prevSelId = mEditingPromptId;
    mTable->blockSignals(true);
    mTable->setRowCount(0);
    int selectRow = -1;
    for (int i = 0; i < mVisibleEntries.size(); ++i) {
        const auto &e = mVisibleEntries.at(i);
        const int r = mTable->rowCount();
        mTable->insertRow(r);
        const QString pin = (!e.isBuiltIn && e.item.isPinned) ? QStringLiteral("📌 ") : QString();
        auto *titleItem = new QTableWidgetItem(pin + e.item.title);
        titleItem->setToolTip(QStringLiteral("%1\nКатегория: %2").arg(e.item.title, e.item.category));
        mTable->setItem(r, 0, titleItem);
        const QString scopeLabel = e.isBuiltIn
            ? tr("Базовый")
            : (e.item.isShared ? tr("Общий") : tr("Личный"));
        mTable->setItem(r, 1, new QTableWidgetItem(scopeLabel));
        mTable->setItem(r, 2, new QTableWidgetItem(e.isBuiltIn ? QStringLiteral("—") : QString::number(e.item.usageCount)));
        if (!e.isBuiltIn && prevSelId > 0 && e.item.id == prevSelId) {
            selectRow = r;
        }
    }
    mTable->blockSignals(false);

    if (mTable->rowCount() > 0 && !mIsCreatingNew) {
        mTable->selectRow(selectRow >= 0 ? selectRow : 0);
        onSelectionChanged();
    } else if (mTable->rowCount() == 0 && !mIsCreatingNew) {
        AiSharedPromptItem empty;
        empty.isShared = AiHostRegistry::host()->isRemotePromptsStorageAvailable();
        empty.canEdit = true;
        populateEditor(empty, false, true);
    }
}

void AiPromptLibraryDialog::populateEditor(const AiSharedPromptItem &item, bool isBuiltIn, bool isNew)
{
    mSyncingEditor = true;
    mIsCreatingNew = isNew;
    mEditingPromptId = (isBuiltIn || isNew) ? 0 : item.id;

    mTitleEdit->setText(item.title);
    mCategoryEdit->setCurrentText(item.category.isEmpty() ? QStringLiteral("Общие") : item.category);
    const int scIdx = mScopeEdit->findData(item.isShared);
    mScopeEdit->setCurrentIndex(scIdx >= 0 ? scIdx : 0);
    mPinnedCheck->setChecked(item.isPinned);
    mTagsEdit->setText(item.tags);
    mDescEdit->setText(item.description);
    mPromptEdit->setPlainText(item.promptText);

    const bool editable = isNew || (!isBuiltIn && item.canEdit);
    mTitleEdit->setReadOnly(!editable);
    mCategoryEdit->setEnabled(editable);
    mScopeEdit->setEnabled(editable);
    mPinnedCheck->setEnabled(editable);
    mTagsEdit->setReadOnly(!editable);
    mDescEdit->setReadOnly(!editable);
    mPromptEdit->setReadOnly(!editable);
    mSaveBtn->setEnabled(editable);
    mDeleteBtn->setEnabled(!isNew && !isBuiltIn && item.canEdit);
    mDupBtn->setEnabled(!item.promptText.trimmed().isEmpty());

    if (isNew) {
        mMetaLabel->setText(tr("Новый сценарий — заполните поля и нажмите «Сохранить»."));
    } else if (isBuiltIn) {
        mMetaLabel->setText(tr("Базовый встроенный сценарий (только чтение). Нажмите «Копия», чтобы создать свою или общую копию."));
    } else {
        const QString who = !item.authorName.isEmpty() ? item.authorName : item.authorLogin;
        QStringList meta;
        if (!who.isEmpty()) meta << tr("Автор: %1").arg(who);
        if (!item.updatedAt.isEmpty()) meta << tr("Обновлён: %1").arg(item.updatedAt);
        meta << tr("Использований: %1").arg(item.usageCount);
        if (!item.canEdit) meta << tr("(только чтение — редактировать может автор или ГИП/админ)");
        mMetaLabel->setText(meta.join(QStringLiteral(" · ")));
    }
    mSyncingEditor = false;
}

void AiPromptLibraryDialog::onSelectionChanged()
{
    if (mSyncingEditor) return;
    const int r = mTable->currentRow();
    if (r < 0 || r >= mVisibleEntries.size()) return;
    const auto &e = mVisibleEntries.at(r);
    populateEditor(e.item, e.isBuiltIn, false);
}

void AiPromptLibraryDialog::onNewClicked()
{
    mTable->clearSelection();
    AiSharedPromptItem fresh;
    fresh.category = QStringLiteral("Общие");
    fresh.isShared = AiHostRegistry::host()->isRemotePromptsStorageAvailable();
    fresh.isPinned = true;
    fresh.canEdit = true;
    populateEditor(fresh, false, true);
    mTitleEdit->setFocus();
}

void AiPromptLibraryDialog::onDuplicateClicked()
{
    const QString text = mPromptEdit->toPlainText().trimmed();
    if (text.isEmpty()) return;
    mTable->clearSelection();
    AiSharedPromptItem copy;
    copy.title = mTitleEdit->text().trimmed() + tr(" (копия)");
    copy.category = mCategoryEdit->currentText().trimmed();
    copy.description = mDescEdit->text().trimmed();
    copy.tags = mTagsEdit->text().trimmed();
    copy.promptText = text;
    copy.isShared = AiHostRegistry::host()->isRemotePromptsStorageAvailable();
    copy.isPinned = true;
    copy.canEdit = true;
    populateEditor(copy, false, true);
    mTitleEdit->setFocus();
}

bool AiPromptLibraryDialog::saveCurrentFromEditorForTest(QString *errOut)
{
    AiSharedPromptItem item;
    item.id = mIsCreatingNew ? 0 : mEditingPromptId;
    item.title = mTitleEdit->text().trimmed();
    item.category = mCategoryEdit->currentText().trimmed();
    item.description = mDescEdit->text().trimmed();
    item.tags = mTagsEdit->text().trimmed();
    item.promptText = mPromptEdit->toPlainText().trimmed();
    item.isShared = mScopeEdit->currentData().toBool();
    item.isPinned = mPinnedCheck->isChecked();
    item.canEdit = true;

    QString err;
    if (!AiHostRegistry::host()->saveSharedPrompt(item, &err)) {
        if (errOut) *errOut = err;
        return false;
    }
    mEditingPromptId = item.id;
    mIsCreatingNew = false;
    reloadFromStorage();
    emit libraryChanged();
    return true;
}

void AiPromptLibraryDialog::onSaveClicked()
{
    if (mTitleEdit->text().trimmed().isEmpty() || mPromptEdit->toPlainText().trimmed().isEmpty()) {
        QMessageBox::information(this, tr("Промпт"), tr("Заполните название и текст промпта."));
        return;
    }
    QString err;
    if (!saveCurrentFromEditorForTest(&err)) {
        QMessageBox::warning(this, tr("Не удалось сохранить"), err.isEmpty() ? tr("Ошибка записи промпта.") : err);
    }
}

void AiPromptLibraryDialog::onDeleteClicked()
{
    if (mIsCreatingNew || mEditingPromptId <= 0) return;
    if (QMessageBox::question(this, tr("Удалить промпт"),
                              tr("Удалить сценарий «%1»?").arg(mTitleEdit->text().trimmed()),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    QString err;
    if (!AiHostRegistry::host()->deleteSharedPrompt(mEditingPromptId, &err)) {
        QMessageBox::warning(this, tr("Не удалось удалить"), err);
        return;
    }
    mEditingPromptId = 0;
    reloadFromStorage();
    emit libraryChanged();
}

void AiPromptLibraryDialog::onExportJsonClicked()
{
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Экспорт библиотеки промптов"),
        QStringLiteral("ai_prompts_export.json"),
        tr("JSON (*.json)"));
    if (path.isEmpty()) return;
    QJsonArray arr;
    for (const auto &it : mStoredItems) {
        arr.append(QJsonObject{
            {QStringLiteral("title"), it.title},
            {QStringLiteral("category"), it.category},
            {QStringLiteral("description"), it.description},
            {QStringLiteral("tags"), it.tags},
            {QStringLiteral("scope"), it.isShared ? QStringLiteral("shared") : QStringLiteral("personal")},
            {QStringLiteral("is_pinned"), it.isPinned},
            {QStringLiteral("prompt_text"), it.promptText}
        });
    }
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(QJsonObject{{QStringLiteral("prompts"), arr}}).toJson(QJsonDocument::Indented));
        f.close();
    }
}

void AiPromptLibraryDialog::onImportJsonClicked()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Импорт промптов из JSON"),
        QString(),
        tr("JSON (*.json)"));
    if (path.isEmpty()) return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    const QJsonArray arr = doc.isArray()
        ? doc.array()
        : (doc.object().contains(QStringLiteral("prompts"))
               ? doc.object().value(QStringLiteral("prompts")).toArray()
               : doc.object().value(QStringLiteral("workflows")).toArray());
    int imported = 0;
    int failed = 0;
    QString firstErr;
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        const QString title = o.value(QStringLiteral("title")).toString().trimmed();
        const QString text = o.value(QStringLiteral("prompt_text")).toString(o.value(QStringLiteral("prompt")).toString()).trimmed();
        if (title.isEmpty() || text.isEmpty()) continue;
        AiSharedPromptItem it;
        it.title = title;
        it.category = o.value(QStringLiteral("category")).toString(QStringLiteral("Общие"));
        it.description = o.value(QStringLiteral("description")).toString();
        it.tags = o.value(QStringLiteral("tags")).toString();
        it.isShared = o.value(QStringLiteral("scope")).toString(QStringLiteral("personal")) == QLatin1String("shared");
        it.isPinned = o.value(QStringLiteral("is_pinned")).toBool(true);
        it.promptText = text;
        QString saveErr;
        if (AiHostRegistry::host()->saveSharedPrompt(it, &saveErr)) {
            ++imported;
        } else {
            ++failed;
            if (firstErr.isEmpty() && !saveErr.isEmpty()) firstErr = saveErr;
        }
    }
    reloadFromStorage();
    emit libraryChanged();
    if (failed > 0) {
        QMessageBox::warning(this, tr("Импорт завершён с ошибками"),
                             tr("Импортировано промптов: %1 (не удалось: %2 — %3)")
                                 .arg(imported).arg(failed).arg(firstErr.isEmpty() ? tr("ошибка сохранения") : firstErr));
    } else {
        QMessageBox::information(this, tr("Импорт завершён"), tr("Импортировано промптов: %1").arg(imported));
    }
}

void AiPromptLibraryDialog::onInsertClicked()
{
    const QString txt = mPromptEdit->toPlainText().trimmed();
    if (txt.isEmpty()) return;
    mSelectedPromptText = txt;
    mSelectedPromptId = (!mIsCreatingNew && mEditingPromptId > 0) ? mEditingPromptId : 0;
    mSendImmediately = false;
    if (mSelectedPromptId > 0) {
        AiHostRegistry::host()->incrementSharedPromptUsage(mSelectedPromptId);
    }
    accept();
}

void AiPromptLibraryDialog::onSendClicked()
{
    const QString txt = mPromptEdit->toPlainText().trimmed();
    if (txt.isEmpty()) return;
    mSelectedPromptText = txt;
    mSelectedPromptId = (!mIsCreatingNew && mEditingPromptId > 0) ? mEditingPromptId : 0;
    mSendImmediately = true;
    if (mSelectedPromptId > 0) {
        AiHostRegistry::host()->incrementSharedPromptUsage(mSelectedPromptId);
    }
    accept();
}

int AiPromptLibraryDialog::visiblePromptCount() const
{
    return mTable ? mTable->rowCount() : 0;
}
