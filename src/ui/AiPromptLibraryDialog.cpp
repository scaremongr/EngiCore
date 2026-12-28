#include "AiPromptLibraryDialog.h"
#include "AiDialogTheme.h"
#include "AiSessionStore.h"

#include <QAbstractItemView>
#include <algorithm>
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
    le->setMinimumHeight(24);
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
    mScopeFilter->addItem(tr("Закреплённые в меню"), QStringLiteral("pinned"));
    mScopeFilter->addItem(tr("Общие (команда)"), QStringLiteral("shared"));
    mScopeFilter->addItem(tr("Мои личные"), QStringLiteral("personal"));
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
    mPromptEdit->setMinimumHeight(80);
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

    QSet<QString> pinnedIds, unpinnedIds, hiddenIds;
    AiSessionStore::loadWorkflowPreferences(pinnedIds, unpinnedIds, hiddenIds);
    QHash<QString, int> usageCounts;
    QHash<QString, qint64> usageLast;
    AiSessionStore::loadWorkflowUsage(usageCounts, usageLast);

    auto matches = [&](const AiSharedPromptItem &it, bool isBuiltIn, bool effPinned) -> bool {
        if (scope == QLatin1String("pinned") && !effPinned) return false;
        if (scope == QLatin1String("shared") && (isBuiltIn || !it.isShared)) return false;
        if (scope == QLatin1String("personal") && (isBuiltIn || it.isShared)) return false;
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
        const QString key = QStringLiteral("dbp_%1").arg(it.id);
        const bool effPinned = pinnedIds.contains(key) || (it.isPinned && !unpinnedIds.contains(key));
        const int effUsage = qMax(it.usageCount, usageCounts.value(key, 0));
        if (matches(it, false, effPinned)) {
            DisplayEntry de;
            de.isBuiltIn = false;
            de.effectivePinned = effPinned;
            de.usageCount = effUsage;
            de.item = it;
            de.item.isPinned = effPinned;
            de.item.usageCount = effUsage;
            mVisibleEntries.append(de);
        }
    }
    for (const auto &b : mBuiltIns) {
        if (hiddenIds.contains(b.id)) continue;
        const bool effPinned = pinnedIds.contains(b.id) || (b.defaultPinned && !unpinnedIds.contains(b.id));
        const int effUsage = usageCounts.value(b.id, 0);
        AiSharedPromptItem wrap;
        wrap.title = b.title;
        wrap.category = b.category.isEmpty() ? QStringLiteral("Общие") : b.category;
        wrap.description = b.description;
        wrap.promptText = b.promptText;
        wrap.isShared = false;
        wrap.isPinned = effPinned;
        wrap.usageCount = effUsage;
        wrap.canEdit = true;
        wrap.authorName = tr("Шаблон");
        if (matches(wrap, true, effPinned)) {
            DisplayEntry de;
            de.isBuiltIn = true;
            de.starterId = b.id;
            de.effectivePinned = effPinned;
            de.usageCount = effUsage;
            de.item = wrap;
            mVisibleEntries.append(de);
        }
    }

    // Sort unified list: pinned first, then most used, then title
    std::stable_sort(mVisibleEntries.begin(), mVisibleEntries.end(), [](const DisplayEntry &a, const DisplayEntry &b) {
        if (a.effectivePinned != b.effectivePinned) return a.effectivePinned;
        if (a.usageCount != b.usageCount) return a.usageCount > b.usageCount;
        return QString::localeAwareCompare(a.item.title, b.item.title) < 0;
    });

    const qint64 prevSelId = mEditingPromptId;
    const QString prevStarterId = mEditingStarterId;
    mTable->blockSignals(true);
    mTable->setRowCount(0);
    const AiDialogPalette pal = AiDialogTheme::palette(mDarkTheme);
    int selectRow = -1;
    for (int i = 0; i < mVisibleEntries.size(); ++i) {
        const auto &e = mVisibleEntries.at(i);
        const int r = mTable->rowCount();
        mTable->insertRow(r);
        auto *titleItem = new QTableWidgetItem(e.item.title);
        if (e.effectivePinned) {
            titleItem->setIcon(AiDialogTheme::icon(AiIcon::Pin, pal.accent, 13));
        }
        titleItem->setToolTip(QStringLiteral("%1\nКатегория: %2").arg(e.item.title, e.item.category));
        mTable->setItem(r, 0, titleItem);
        const QString scopeLabel = e.isBuiltIn
            ? tr("Шаблон")
            : (e.item.isShared ? tr("Общий") : tr("Личный"));
        mTable->setItem(r, 1, new QTableWidgetItem(scopeLabel));
        mTable->setItem(r, 2, new QTableWidgetItem(QString::number(e.usageCount)));
        if (!e.isBuiltIn && prevSelId > 0 && e.item.id == prevSelId) {
            selectRow = r;
        } else if (e.isBuiltIn && !prevStarterId.isEmpty() && e.starterId == prevStarterId) {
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
    mEditingItemCanEdit = isNew || isBuiltIn || item.canEdit;
    if (!isBuiltIn) {
        mEditingStarterId.clear();
        mEditingStarterRef = BuiltInRef{};
    }

    mTitleEdit->setText(item.title);
    mTitleEdit->setCursorPosition(0);
    mCategoryEdit->setCurrentText(item.category.isEmpty() ? QStringLiteral("Общие") : item.category);
    const int scIdx = mScopeEdit->findData(item.isShared);
    mScopeEdit->setCurrentIndex(scIdx >= 0 ? scIdx : 0);
    mPinnedCheck->setChecked(item.isPinned);
    mTagsEdit->setText(item.tags);
    mDescEdit->setText(item.description);
    mDescEdit->setCursorPosition(0);
    mPromptEdit->setPlainText(item.promptText);

    const bool editable = isNew || isBuiltIn || item.canEdit;
    mTitleEdit->setReadOnly(!editable);
    mCategoryEdit->setEnabled(editable);
    mScopeEdit->setEnabled(editable);
    // Any user can pin/unpin ANY scenario (including read-only team prompts) in their own menu!
    mPinnedCheck->setEnabled(true);
    mTagsEdit->setReadOnly(!editable);
    mDescEdit->setReadOnly(!editable);
    mPromptEdit->setReadOnly(!editable);
    mSaveBtn->setEnabled(true);
    mDeleteBtn->setEnabled(!isNew && (isBuiltIn || item.canEdit));
    mDupBtn->setEnabled(!item.promptText.trimmed().isEmpty());

    if (isNew) {
        mMetaLabel->setText(tr("Новый сценарий — заполните поля и нажмите «Сохранить»."));
    } else if (isBuiltIn) {
        mMetaLabel->setText(tr("Стартовый шаблон · Использований: %1 — можно закрепить в меню, изменить под себя или скрыть.")
                                .arg(item.usageCount));
    } else {
        const QString who = !item.authorName.isEmpty() ? item.authorName : item.authorLogin;
        QStringList meta;
        if (!who.isEmpty()) meta << tr("Автор: %1").arg(who);
        if (!item.updatedAt.isEmpty()) meta << tr("Обновлён: %1").arg(item.updatedAt);
        meta << tr("Использований: %1").arg(item.usageCount);
        if (!item.canEdit) meta << tr("(текст доступен только для чтения; закрепление в меню — личное)");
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
    if (e.isBuiltIn) {
        mEditingStarterId = e.starterId;
        mEditingStarterRef = BuiltInRef{e.starterId, e.item.title, e.item.category, e.item.description, e.item.promptText, e.effectivePinned};
    } else {
        mEditingStarterId.clear();
        mEditingStarterRef = BuiltInRef{};
    }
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
    const QString title = mTitleEdit->text().trimmed();
    const QString category = mCategoryEdit->currentText().trimmed();
    const QString desc = mDescEdit->text().trimmed();
    const QString tags = mTagsEdit->text().trimmed();
    const QString promptTxt = mPromptEdit->toPlainText().trimmed();
    const bool pinned = mPinnedCheck->isChecked();
    const bool wantShared = mScopeEdit->currentData().toBool();

    // Case 1: Read-only shared team prompt — save per-user pin preference only
    if (!mIsCreatingNew && mEditingPromptId > 0 && !mEditingItemCanEdit) {
        AiSessionStore::setWorkflowPinned(QStringLiteral("dbp_%1").arg(mEditingPromptId), pinned);
        reloadFromStorage();
        emit libraryChanged();
        return true;
    }

    // Case 2: Starter template — pin/unpin without creating a duplicate if content wasn't edited
    if (!mIsCreatingNew && !mEditingStarterId.isEmpty()) {
        const bool contentChanged =
            title != mEditingStarterRef.title ||
            category != mEditingStarterRef.category ||
            desc != mEditingStarterRef.description ||
            promptTxt != mEditingStarterRef.promptText.trimmed() ||
            !tags.isEmpty() ||
            wantShared;
        if (!contentChanged) {
            AiSessionStore::setWorkflowPinned(mEditingStarterId, pinned);
            reloadFromStorage();
            emit libraryChanged();
            return true;
        }
        // Content modified: save as a single unified stored prompt and hide the starter original
        AiSharedPromptItem item;
        item.id = 0;
        item.title = title;
        item.category = category;
        item.description = desc;
        item.tags = tags;
        item.promptText = promptTxt;
        item.isShared = wantShared;
        item.isPinned = pinned;
        item.canEdit = true;
        QString err;
        if (!AiHostRegistry::host()->saveSharedPrompt(item, &err)) {
            if (errOut) *errOut = err;
            return false;
        }
        AiSessionStore::setWorkflowHidden(mEditingStarterId, true);
        AiSessionStore::setWorkflowPinned(QStringLiteral("dbp_%1").arg(item.id), pinned);
        mEditingStarterId.clear();
        mEditingStarterRef = BuiltInRef{};
        mEditingPromptId = item.id;
        mIsCreatingNew = false;
        reloadFromStorage();
        emit libraryChanged();
        return true;
    }

    AiSharedPromptItem item;
    item.id = mIsCreatingNew ? 0 : mEditingPromptId;
    item.title = title;
    item.category = category;
    item.description = desc;
    item.tags = tags;
    item.promptText = promptTxt;
    item.isShared = wantShared;
    item.isPinned = pinned;
    item.canEdit = true;

    QString err;
    if (!AiHostRegistry::host()->saveSharedPrompt(item, &err)) {
        if (errOut) *errOut = err;
        return false;
    }
    AiSessionStore::setWorkflowPinned(QStringLiteral("dbp_%1").arg(item.id), pinned);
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
    if (mIsCreatingNew) return;
    if (!mEditingStarterId.isEmpty()) {
        if (QMessageBox::question(this, tr("Скрыть сценарий"),
                                  tr("Скрыть стартовый сценарий «%1» из меню и библиотеки?").arg(mTitleEdit->text().trimmed()),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        AiSessionStore::setWorkflowHidden(mEditingStarterId, true);
        mEditingStarterId.clear();
        mEditingStarterRef = BuiltInRef{};
        reloadFromStorage();
        emit libraryChanged();
        return;
    }
    if (mEditingPromptId <= 0) return;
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
