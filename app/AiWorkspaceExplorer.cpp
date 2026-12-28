#include "AiWorkspaceExplorer.h"
#include "AiDialogTheme.h"
#include "AiArtifactPreviewPane.h"

#include <QButtonGroup>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QProcess>
#include <QPushButton>
#include <QSet>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>

namespace {

/// Formats QFileSystemModel Size column uniformly in Russian units (Б, КБ, МБ, ГБ)
/// instead of Qt's mixed locale output ("399 байты" / "190,68 KiB").
class FileSizeDelegate final : public QStyledItemDelegate
{
public:
    explicit FileSizeDelegate(QFileSystemModel *model, QObject *parent = nullptr)
        : QStyledItemDelegate(parent), mModel(model) {}

    QString displayText(const QVariant &value, const QLocale &locale) const override
    {
        Q_UNUSED(value);
        Q_UNUSED(locale);
        return QString();
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        if (mModel && index.isValid()) {
            const QFileInfo fi = mModel->fileInfo(index);
            if (fi.isDir()) {
                opt.text.clear();
            } else {
                const qint64 bytes = fi.size();
                if (bytes < 1024) {
                    opt.text = QStringLiteral("%1 Б").arg(bytes);
                } else if (bytes < 1024 * 1024) {
                    opt.text = QStringLiteral("%1 КБ").arg(QString::number(bytes / 1024.0, 'f', bytes < 10 * 1024 ? 1 : 0).replace(QLatin1Char('.'), QLatin1Char(',')));
                } else if (bytes < 1024LL * 1024 * 1024) {
                    opt.text = QStringLiteral("%1 МБ").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 1).replace(QLatin1Char('.'), QLatin1Char(',')));
                } else {
                    opt.text = QStringLiteral("%1 ГБ").arg(QString::number(bytes / (1024.0 * 1024.0 * 1024.0), 'f', 2).replace(QLatin1Char('.'), QLatin1Char(',')));
                }
            }
            opt.displayAlignment = Qt::AlignRight | Qt::AlignVCenter;
        }
        if (opt.widget) {
            opt.widget->style()->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);
        } else {
            QStyledItemDelegate::paint(painter, opt, index);
        }
    }

private:
    QFileSystemModel *mModel = nullptr;
};

enum CategoryFilter {
    CatAll = 0,
    CatCad = 1,
    CatWord = 2,
    CatExcel = 3,
    CatPdf = 4,
    CatIfc = 5
};

QString extLowerOf(const QString &path)
{
    return QFileInfo(path).suffix().trimmed().toLower();
}

bool isCadExt(const QString &ext) { return ext == QLatin1String("dwg") || ext == QLatin1String("dxf"); }
bool isWordExt(const QString &ext) { return ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf"); }
bool isExcelExt(const QString &ext) { return ext == QLatin1String("xlsx") || ext == QLatin1String("xls") || ext == QLatin1String("csv"); }
bool isPdfExt(const QString &ext) { return ext == QLatin1String("pdf"); }
bool isIfcExt(const QString &ext) { return ext == QLatin1String("ifc"); }
bool isMeshExt(const QString &ext) {
    return ext == QLatin1String("obj") || ext == QLatin1String("stl") ||
           ext == QLatin1String("step") || ext == QLatin1String("stp");
}
bool isMdExt(const QString &ext) { return ext == QLatin1String("md") || ext == QLatin1String("markdown"); }

QString iconForExt(const QString &ext)
{
    if (isCadExt(ext)) return QStringLiteral("📐");
    if (isWordExt(ext)) return QStringLiteral("📄");
    if (isExcelExt(ext)) return QStringLiteral("📊");
    if (isPdfExt(ext)) return QStringLiteral("📕");
    if (isIfcExt(ext)) return QStringLiteral("🏗");
    if (isMeshExt(ext)) return QStringLiteral("🧊");
    if (isMdExt(ext)) return QStringLiteral("📝");
    return QStringLiteral("📎");
}

} // namespace

AiWorkspaceExplorer::AiWorkspaceExplorer(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("AiWorkspaceExplorer"));
    setMinimumWidth(260);

    auto *rootLay = new QVBoxLayout(this);
    rootLay->setContentsMargins(8, 8, 8, 8);
    rootLay->setSpacing(6);

    // ── Header row: Workspace title + folder picker + attach folder ──────────
    auto *hdrRow = new QHBoxLayout();
    hdrRow->setSpacing(4);

    auto *titleLbl = new QLabel(tr("Рабочие файлы"), this);
    titleLbl->setObjectName(QStringLiteral("wsTitle"));
    hdrRow->addWidget(titleLbl, 1);

    mUpFolderBtn = new QToolButton(this);
    mUpFolderBtn->setObjectName(QStringLiteral("wsIconBtn"));
    mUpFolderBtn->setAccessibleName(tr("На уровень выше"));
    mUpFolderBtn->setText(QStringLiteral("↑"));
    mUpFolderBtn->setToolTip(tr("На уровень выше"));
    mUpFolderBtn->setCursor(Qt::PointingHandCursor);
    mUpFolderBtn->setFixedSize(28, 28);
    connect(mUpFolderBtn, &QToolButton::clicked, this, [this]() {
        QDir d(mRootFolder);
        if (d.cdUp()) {
            setRootFolder(d.absolutePath());
        }
    });
    hdrRow->addWidget(mUpFolderBtn);

    mChooseFolderBtn = new QToolButton(this);
    mChooseFolderBtn->setObjectName(QStringLiteral("wsChooseFolderBtn"));
    mChooseFolderBtn->setAccessibleName(tr("Выбрать рабочую папку"));
    mChooseFolderBtn->setText(tr("📂 Папка…"));
    mChooseFolderBtn->setToolTip(tr("Выбрать рабочую папку на диске"));
    mChooseFolderBtn->setCursor(Qt::PointingHandCursor);
    mChooseFolderBtn->setFixedHeight(28);
    connect(mChooseFolderBtn, &QToolButton::clicked, this, &AiWorkspaceExplorer::onChooseFolderClicked);
    hdrRow->addWidget(mChooseFolderBtn);

    mAttachRootBtn = new QToolButton(this);
    mAttachRootBtn->setObjectName(QStringLiteral("wsIconBtn"));
    mAttachRootBtn->setAccessibleName(tr("Прикрепить рабочую папку"));
    mAttachRootBtn->setText(QStringLiteral("📌"));
    mAttachRootBtn->setToolTip(tr("Прикрепить всю рабочую папку к текущему чату (read-only)"));
    mAttachRootBtn->setCursor(Qt::PointingHandCursor);
    mAttachRootBtn->setFixedSize(28, 28);
    connect(mAttachRootBtn, &QToolButton::clicked, this, &AiWorkspaceExplorer::onAttachWorkspaceFolderClicked);
    hdrRow->addWidget(mAttachRootBtn);

    rootLay->addLayout(hdrRow);

    // Current path subtitle
    mFolderLabel = new QLabel(this);
    mFolderLabel->setObjectName(QStringLiteral("wsPathLabel"));
    mFolderLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mFolderLabel->setWordWrap(false);
    rootLay->addWidget(mFolderLabel);

    // Search input
    mSearchEdit = new QLineEdit(this);
    mSearchEdit->setObjectName(QStringLiteral("wsSearchEdit"));
    mSearchEdit->setAccessibleName(tr("Фильтр по имени файла"));
    mSearchEdit->setPlaceholderText(tr("🔍 Фильтр по имени файла…"));
    mSearchEdit->setClearButtonEnabled(true);
    connect(mSearchEdit, &QLineEdit::textChanged, this, &AiWorkspaceExplorer::onFilterChanged);
    rootLay->addWidget(mSearchEdit);

    // Quick category filter pills
    auto *catRow = new QHBoxLayout();
    catRow->setSpacing(3);
    mCatGroup = new QButtonGroup(this);
    mCatGroup->setExclusive(true);

    const QList<QPair<int, QString>> cats = {
        {CatAll, tr("Все")},
        {CatCad, QStringLiteral("DWG")},
        {CatWord, QStringLiteral("Word")},
        {CatExcel, QStringLiteral("Excel")},
        {CatPdf, QStringLiteral("PDF")},
        {CatIfc, QStringLiteral("IFC")}
    };
    for (const auto &c : cats) {
        auto *btn = new QToolButton(this);
        btn->setObjectName(QStringLiteral("wsCatPill"));
        btn->setText(c.second);
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setChecked(c.first == CatAll);
        btn->setFixedHeight(22);
        mCatGroup->addButton(btn, c.first);
        catRow->addWidget(btn);
    }
    catRow->addStretch(1);
    connect(mCatGroup, &QButtonGroup::idClicked, this, &AiWorkspaceExplorer::onCategoryButtonClicked);
    rootLay->addLayout(catRow);

    // File system tree
    mFsModel = new QFileSystemModel(this);
    mFsModel->setFilter(QDir::AllDirs | QDir::Files | QDir::NoDotAndDotDot);
    mFsModel->setNameFilterDisables(false);

    mTreeView = new QTreeView(this);
    mTreeView->setModel(mFsModel);
    mTreeView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    mTreeView->setContextMenuPolicy(Qt::CustomContextMenu);
    mTreeView->setSortingEnabled(true);
    mTreeView->sortByColumn(0, Qt::AscendingOrder);
    mTreeView->setAlternatingRowColors(true);
    mTreeView->setAnimated(false);
    mTreeView->setIndentation(16);
    mTreeView->setDragEnabled(true);
    mTreeView->setColumnHidden(2, true); // hide verbose Type column
    mTreeView->setColumnHidden(3, true); // hide Date Modified column to keep sidebar crisp
    mTreeView->setItemDelegateForColumn(1, new FileSizeDelegate(mFsModel, mTreeView));
    mTreeView->header()->setStretchLastSection(false);
    mTreeView->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    mTreeView->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    mTreeView->setColumnWidth(1, 74);

    connect(mTreeView, &QTreeView::customContextMenuRequested, this, &AiWorkspaceExplorer::onTreeContextMenu);
    connect(mTreeView, &QTreeView::doubleClicked, this, &AiWorkspaceExplorer::onTreeDoubleClicked);
    connect(mTreeView->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, &AiWorkspaceExplorer::onSelectionChanged);

    rootLay->addWidget(mTreeView, 1);

    // Compact attached files & generated session results panel (hidden when empty)
    mSessionFilesPanel = new QFrame(this);
    mSessionFilesPanel->setObjectName(QStringLiteral("wsSessionFilesPanel"));
    mSessionFilesPanel->setFrameShape(QFrame::StyledPanel);
    mSessionFilesPanel->setVisible(false);
    auto *sessLay = new QVBoxLayout(mSessionFilesPanel);
    sessLay->setContentsMargins(6, 5, 6, 5);
    sessLay->setSpacing(4);

    mSessionFilesTitle = new QLabel(tr("Файлы и результаты сессии"), mSessionFilesPanel);
    mSessionFilesTitle->setObjectName(QStringLiteral("wsSessionFilesTitle"));
    sessLay->addWidget(mSessionFilesTitle);

    mSessionFilesList = new QListWidget(mSessionFilesPanel);
    mSessionFilesList->setObjectName(QStringLiteral("wsSessionFilesList"));
    mSessionFilesList->setSelectionMode(QAbstractItemView::SingleSelection);
    mSessionFilesList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mSessionFilesList->setTextElideMode(Qt::ElideMiddle);
    mSessionFilesList->setMaximumHeight(136);
    mSessionFilesList->setContextMenuPolicy(Qt::CustomContextMenu);
    mSessionFilesList->viewport()->installEventFilter(this);

    connect(mSessionFilesList, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        if (!item) return;
        if (mIgnoreNextSessionClick) {
            mIgnoreNextSessionClick = false;
            return;
        }
        const QString path = item->data(Qt::UserRole).toString();
        emitOpenSessionArtifactOnce(path, false);
    });
    connect(mSessionFilesList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (!item) return;
        const QString path = item->data(Qt::UserRole).toString();
        emitOpenSessionArtifactOnce(path, true);
    });
    connect(mSessionFilesList, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
        if (!item) return;
        const QString path = item->data(Qt::UserRole).toString();
        emitOpenSessionArtifactOnce(path, true);
    });
    connect(mSessionFilesList, &QListWidget::customContextMenuRequested,
            this, &AiWorkspaceExplorer::onSessionListContextMenu);
    sessLay->addWidget(mSessionFilesList);

    rootLay->addWidget(mSessionFilesPanel, 0);

    // Bottom quick-action strip for selected files/folders
    auto *actRow1 = new QHBoxLayout();
    actRow1->setSpacing(4);

    mAttachSelectedBtn = new QPushButton(tr("📎 В чат"), this);
    mAttachSelectedBtn->setObjectName(QStringLiteral("wsActionBtn"));
    mAttachSelectedBtn->setCursor(Qt::PointingHandCursor);
    mAttachSelectedBtn->setToolTip(tr("Прикрепить выбранные файлы или папки к активному чату"));
    connect(mAttachSelectedBtn, &QPushButton::clicked, this, [this]() {
        const QStringList files = selectedFilePaths();
        const QStringList dirs = selectedFolderPaths();
        if (!files.isEmpty()) emit attachFilesRequested(files);
        if (!dirs.isEmpty()) emit attachFoldersRequested(dirs);
    });
    actRow1->addWidget(mAttachSelectedBtn, 1);

    mPrimaryActionBtn = new QPushButton(tr("🔍 Анализ"), this);
    mPrimaryActionBtn->setObjectName(QStringLiteral("wsPrimaryActionBtn"));
    mPrimaryActionBtn->setCursor(Qt::PointingHandCursor);
    connect(mPrimaryActionBtn, &QPushButton::clicked, this, &AiWorkspaceExplorer::onPrimaryActionClicked);
    actRow1->addWidget(mPrimaryActionBtn, 1);

    rootLay->addLayout(actRow1);

    mSecondaryActionBtn = new QPushButton(this);
    mSecondaryActionBtn->setObjectName(QStringLiteral("wsActionBtn"));
    mSecondaryActionBtn->setCursor(Qt::PointingHandCursor);
    mSecondaryActionBtn->setVisible(false);
    connect(mSecondaryActionBtn, &QPushButton::clicked, this, &AiWorkspaceExplorer::onSecondaryActionClicked);
    rootLay->addWidget(mSecondaryActionBtn);

    // Default folder (respect explicit AICORE_WORKSPACE_DIR and isolated QA USERPROFILE first)
    QString initialDir = qEnvironmentVariable("AICORE_WORKSPACE_DIR").trimmed();
    if (initialDir.isEmpty() || !QDir(initialDir).exists()) {
        if (!qEnvironmentVariableIsEmpty("AICORE_SETTINGS_DIR")) {
            const QString isoProfile = qEnvironmentVariable("USERPROFILE").trimmed();
            if (!isoProfile.isEmpty() && QDir(isoProfile).exists()) {
                const QString isoDocs = QDir(isoProfile).filePath(QStringLiteral("Documents"));
                initialDir = QDir(isoDocs).exists() ? isoDocs : isoProfile;
            }
        }
    }
    if (initialDir.isEmpty() || !QDir(initialDir).exists()) {
        initialDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    }
    if (initialDir.isEmpty() || !QDir(initialDir).exists()) {
        initialDir = QDir::homePath();
    }
    setRootFolder(initialDir);
    updateActionBar();
    applyTheme(false);
}

void AiWorkspaceExplorer::setRootFolder(const QString &folderPath)
{
    const QFileInfo fi(folderPath.trimmed());
    if (!fi.exists() || !fi.isDir()) return;

    const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
    mRootFolder = absPath;

    const QModelIndex rootIdx = mFsModel->setRootPath(absPath);
    mTreeView->setRootIndex(rootIdx);

    const QString native = QDir::toNativeSeparators(absPath);
    mFolderLabel->setText(native);
    mFolderLabel->setToolTip(native);

    applyModelFilters();
    updateActionBar();
    emit rootFolderChanged(absPath);
}

QStringList AiWorkspaceExplorer::selectedFilePaths() const
{
    QStringList out;
    if (!mTreeView || !mTreeView->selectionModel()) return out;
    for (const QModelIndex &idx : mTreeView->selectionModel()->selectedRows(0)) {
        const QString p = mFsModel->filePath(idx);
        const QFileInfo fi(p);
        if (fi.isFile() && !out.contains(p)) {
            out.append(QDir::toNativeSeparators(fi.absoluteFilePath()));
        }
    }
    return out;
}

QStringList AiWorkspaceExplorer::selectedFolderPaths() const
{
    QStringList out;
    if (!mTreeView || !mTreeView->selectionModel()) return out;
    for (const QModelIndex &idx : mTreeView->selectionModel()->selectedRows(0)) {
        const QString p = mFsModel->filePath(idx);
        const QFileInfo fi(p);
        if (fi.isDir() && !out.contains(p)) {
            out.append(QDir::toNativeSeparators(fi.absoluteFilePath()));
        }
    }
    return out;
}

void AiWorkspaceExplorer::onChooseFolderClicked()
{
    const QString picked = QFileDialog::getExistingDirectory(
        this,
        tr("Выберите рабочую папку с инженерными документами"),
        mRootFolder,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (!picked.isEmpty()) {
        setRootFolder(picked);
    }
}

void AiWorkspaceExplorer::onAttachWorkspaceFolderClicked()
{
    if (!mRootFolder.isEmpty() && QDir(mRootFolder).exists()) {
        emit attachFoldersRequested(QStringList{QDir::toNativeSeparators(mRootFolder)});
    }
}

void AiWorkspaceExplorer::onFilterChanged()
{
    applyModelFilters();
}

void AiWorkspaceExplorer::onCategoryButtonClicked(int catId)
{
    mCategoryId = catId;
    applyModelFilters();
}

void AiWorkspaceExplorer::applyModelFilters()
{
    QStringList patterns;
    const QString needle = mSearchEdit ? mSearchEdit->text().trimmed() : QString();
    auto wrapNeedle = [&](const QString &extPattern) -> QString {
        if (needle.isEmpty()) return extPattern;
        return QStringLiteral("*%1%2").arg(needle, extPattern);
    };

    switch (mCategoryId) {
    case CatCad:
        patterns << wrapNeedle(QStringLiteral("*.dwg")) << wrapNeedle(QStringLiteral("*.dxf"));
        break;
    case CatWord:
        patterns << wrapNeedle(QStringLiteral("*.docx")) << wrapNeedle(QStringLiteral("*.doc"))
                 << wrapNeedle(QStringLiteral("*.rtf"));
        break;
    case CatExcel:
        patterns << wrapNeedle(QStringLiteral("*.xlsx")) << wrapNeedle(QStringLiteral("*.xls"))
                 << wrapNeedle(QStringLiteral("*.csv"));
        break;
    case CatPdf:
        patterns << wrapNeedle(QStringLiteral("*.pdf"));
        break;
    case CatIfc:
        patterns << wrapNeedle(QStringLiteral("*.ifc")) << wrapNeedle(QStringLiteral("*.step"))
                 << wrapNeedle(QStringLiteral("*.stp")) << wrapNeedle(QStringLiteral("*.obj"))
                 << wrapNeedle(QStringLiteral("*.stl"));
        break;
    case CatAll:
    default:
        if (!needle.isEmpty()) {
            patterns << QStringLiteral("*%1*").arg(needle);
        }
        break;
    }

    mFsModel->setNameFilters(patterns);
}

void AiWorkspaceExplorer::onSelectionChanged()
{
    updateActionBar();
}

void AiWorkspaceExplorer::updateActionBar()
{
    const QStringList files = selectedFilePaths();
    const QStringList dirs = selectedFolderPaths();
    const bool hasAny = !files.isEmpty() || !dirs.isEmpty();

    mAttachSelectedBtn->setEnabled(hasAny);
    mPrimaryActionBtn->setEnabled(hasAny);
    mSecondaryActionBtn->setVisible(false);

    if (files.size() == 2) {
        mPrimaryActionBtn->setText(tr("⚖️ Сравнить (Diff)"));
        mPrimaryActionBtn->setToolTip(tr("Сравнить два выбранных файла и вывести отчёт изменений"));
        return;
    }

    if (files.size() == 1) {
        const QString ext = extLowerOf(files.first());
        if (isCadExt(ext)) {
            mPrimaryActionBtn->setText(tr("✏️ CAD-студия"));
            mPrimaryActionBtn->setToolTip(tr("Открыть чертёж в интерактивной студии разметки для правок ИИ"));
            mSecondaryActionBtn->setText(tr("📐 Нормоконтроль DWG"));
            mSecondaryActionBtn->setVisible(true);
            return;
        }
        if (isWordExt(ext)) {
            mPrimaryActionBtn->setText(tr("📝 Ревью ГОСТ"));
            mPrimaryActionBtn->setToolTip(tr("Провести инженерное ревью Word-документа и проверку ГОСТ/СП"));
            return;
        }
        if (isExcelExt(ext)) {
            mPrimaryActionBtn->setText(tr("📊 Аудит формул"));
            mPrimaryActionBtn->setToolTip(tr("Проверить формулы, итоги и структуру таблицы Excel"));
            return;
        }
        if (isMeshExt(ext)) {
            mPrimaryActionBtn->setText(tr("🧊 3D-вид"));
            mPrimaryActionBtn->setToolTip(tr("Открыть модель во встроенном 3D-просмотрщике (компоненты, сечения, размеры, коллизии)"));
            return;
        }
        if (isIfcExt(ext)) {
            mPrimaryActionBtn->setText(tr("🧊 3D-вид IFC"));
            mPrimaryActionBtn->setToolTip(tr("Открыть модель .ifc во встроенном 3D-просмотрщике (этажи, изометрия, сечение)"));
            mSecondaryActionBtn->setText(tr("🏗 Аудит IFC (МГЭ/СП 333)"));
            mSecondaryActionBtn->setVisible(true);
            return;
        }
        if (isPdfExt(ext)) {
            mPrimaryActionBtn->setText(tr("📕 Аудит PDF"));
            mPrimaryActionBtn->setToolTip(tr("Проверить PDF-том (форматы, текстовый слой, 783/пр)"));
            mSecondaryActionBtn->setText(tr("🔐 Сформировать ИУЛ (MD5/CRC32)"));
            mSecondaryActionBtn->setVisible(true);
            return;
        }
        if (isMdExt(ext)) {
            mPrimaryActionBtn->setText(tr("📖 Открыть .md"));
            mPrimaryActionBtn->setToolTip(tr("Открыть файл в встроенном Markdown-редакторе"));
            return;
        }
        mPrimaryActionBtn->setText(tr("🔍 Анализ ИИ"));
        mPrimaryActionBtn->setToolTip(tr("Прикрепить файл и попросить ИИ-инженера проанализировать его"));
        return;
    }

    if (files.size() > 2) {
        mPrimaryActionBtn->setText(tr("🔍 Анализ (%1)").arg(files.size()));
        mPrimaryActionBtn->setToolTip(tr("Прикрепить выбранные файлы и выполнить сводный анализ"));
        return;
    }

    if (!dirs.isEmpty()) {
        mPrimaryActionBtn->setText(tr("📂 Обзор папки"));
        mPrimaryActionBtn->setToolTip(tr("Прикрепить выбранную папку к чату и просмотреть состав файлов"));
        return;
    }

    mPrimaryActionBtn->setText(tr("🔍 Анализ ИИ"));
    mPrimaryActionBtn->setToolTip(tr("Выберите файл или папку для быстрого инженерного анализа"));
}

void AiWorkspaceExplorer::onPrimaryActionClicked()
{
    const QStringList files = selectedFilePaths();
    const QStringList dirs = selectedFolderPaths();

    if (files.size() == 2) {
        const QString e1 = extLowerOf(files.at(0));
        const QString e2 = extLowerOf(files.at(1));
        QString prompt;
        if (isCadExt(e1) && isCadExt(e2)) {
            prompt = tr("Сравни два прикреплённых чертежа DWG/DXF через diff_dwg_drawings: "
                        "покажи визуальный diff, перечисли добавленные, удалённые и изменённые элементы.");
        } else if (isIfcExt(e1) && isIfcExt(e2)) {
            prompt = tr("Сравни две прикреплённые IFC-модели по GlobalId через diff_ifc_models и выдай сводку изменений.");
        } else {
            prompt = tr("Сравни два прикреплённых файла через compare_document_versions и подготовь наглядную таблицу расхождений.");
        }
        emit runPromptWithFilesRequested(files, prompt);
        return;
    }

    if (files.size() == 1) {
        const QString f = files.first();
        const QString ext = extLowerOf(f);
        if (isCadExt(ext)) {
            emit openDrawingMarkupRequested(f);
            return;
        }
        if (isIfcExt(ext) || isMeshExt(ext)) {
            emit openIfc3dViewerRequested(f);
            return;
        }
        if (isMdExt(ext)) {
            emit openMarkdownRequested(f);
            return;
        }
        if (isWordExt(ext)) {
            emit runPromptWithFilesRequested(
                files,
                tr("Проведи инженерное ревью прикреплённого документа Word (структура, полнота разделов, "
                   "числовые противоречия, актуальность ссылок ГОСТ/СП) и выдай таблицу замечаний."));
            return;
        }
        if (isExcelExt(ext)) {
            emit runPromptWithFilesRequested(
                files,
                tr("Выполни аудит прикреплённого файла Excel (inspect_excel_structure + audit_excel_formulas): "
                   "найди ошибки формул, ручные итоги вместо SUM и арифметические расхождения."));
            return;
        }
        if (isPdfExt(ext)) {
            emit runPromptWithFilesRequested(
                files,
                tr("Проверь прикреплённый PDF-том (inspect_pdf_booklet): форматы листов ГОСТ, пустые/повёрнутые страницы, "
                   "наличие текстового слоя, и кратко опиши состав документа."));
            return;
        }
        emit runPromptWithFilesRequested(
            files,
            tr("Прочитай и проанализируй прикреплённый файл, кратко перескажи ключевые инженерные данные и выводы."));
        return;
    }

    if (files.size() > 2) {
        emit runPromptWithFilesRequested(
            files,
            tr("Проанализируй прикреплённые файлы (%1 шт.), проверь их согласованность и выдай сводку.").arg(files.size()));
        return;
    }

    if (!dirs.isEmpty()) {
        emit attachFoldersRequested(dirs);
    }
}

void AiWorkspaceExplorer::onSecondaryActionClicked()
{
    const QStringList files = selectedFilePaths();
    if (files.size() != 1) return;
    const QString ext = extLowerOf(files.first());
    if (isCadExt(ext)) {
        emit runPromptWithFilesRequested(
            files,
            tr("Проведи полный нормоконтроль прикреплённого DWG-чертежа (audit_dwg с deep=true и render_dwg_preview): "
               "штамп, перебитые размеры, высота текста, слои, коллизии и устаревшие ГОСТ/СП. Выдай таблицу замечаний."));
    } else if (isIfcExt(ext)) {
        emit runPromptWithFilesRequested(
            files,
            tr("Выполни входной контроль прикреплённой IFC-модели (audit_ifc_model по МГЭ/СП 333) "
               "и сформируй сводку по элементам и помещениям (extract_ifc_boq)."));
    } else if (isPdfExt(ext)) {
        emit runPromptWithFilesRequested(
            files,
            tr("Сформируй информационно-удостоверяющий лист (ИУЛ по ГОСТ 2.051 через generate_iul_docx) "
               "для прикреплённого PDF-файла с контрольными суммами MD5 и CRC32."));
    }
}

void AiWorkspaceExplorer::onTreeDoubleClicked(const QModelIndex &index)
{
    if (!index.isValid()) return;
    const QString path = mFsModel->filePath(index);
    const QFileInfo fi(path);
    if (!fi.isFile()) return;

    const QString ext = fi.suffix().trimmed().toLower();
    if (isMdExt(ext)) {
        emit openMarkdownRequested(QDir::toNativeSeparators(fi.absoluteFilePath()));
    } else if (isIfcExt(ext) || isMeshExt(ext)) {
        emit openIfc3dViewerRequested(QDir::toNativeSeparators(fi.absoluteFilePath()));
    } else {
        emit attachFilesRequested(QStringList{QDir::toNativeSeparators(fi.absoluteFilePath())});
    }
}

void AiWorkspaceExplorer::onTreeContextMenu(const QPoint &pos)
{
    const QModelIndex idx = mTreeView->indexAt(pos);
    if (idx.isValid() && !mTreeView->selectionModel()->isSelected(idx)) {
        mTreeView->selectionModel()->select(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }

    const QStringList files = selectedFilePaths();
    const QStringList dirs = selectedFolderPaths();
    if (files.isEmpty() && dirs.isEmpty()) return;

    QMenu menu(this);

    if (!files.isEmpty()) {
        menu.addAction(tr("📎 Прикрепить файл(ы) к чату"), this, [this, files]() {
            emit attachFilesRequested(files);
        });
        menu.addAction(tr("📋 Добавить в «Предыдущую ревизию» (ведомость)"), this, [this, files]() {
            emit addToPreviousRevisionRequested(files);
        });
        menu.addAction(tr("📋 Добавить в «Текущую ревизию» (ведомость)"), this, [this, files]() {
            emit addToCurrentRevisionRequested(files);
        });
    }
    if (!dirs.isEmpty()) {
        menu.addAction(tr("📌 Прикрепить папку(и) к чату (read-only)"), this, [this, dirs]() {
            emit attachFoldersRequested(dirs);
        });
        if (dirs.size() == 1) {
            menu.addAction(tr("📂 Сделать эту папку рабочей"), this, [this, d = dirs.first()]() {
                setRootFolder(d);
            });
        }
    }

    if (files.size() == 1) {
        const QString f = files.first();
        const QString ext = extLowerOf(f);
        menu.addSeparator();
        if (AiArtifactPreviewPane::canPreview(f)) {
            menu.addAction(tr("👁 Показать в панели предпросмотра"), this, [this, f]() {
                emit previewFileRequested(f);
            });
        }

        if (isCadExt(ext)) {
            menu.addAction(tr("✏️ Открыть в CAD-студии разметки…"), this, [this, f]() {
                emit openDrawingMarkupRequested(f);
            });
            menu.addAction(tr("📐 Нормоконтроль DWG (audit_dwg)"), this, [this, files]() {
                emit runPromptWithFilesRequested(
                    files,
                    tr("Проведи нормоконтроль прикреплённого DWG-чертежа (audit_dwg + render_dwg_preview) и выдай таблицу замечаний."));
            });
            menu.addAction(tr("📑 Извлечь ВОР / спецификацию ГОСТ 21.110"), this, [this, files]() {
                emit runPromptWithFilesRequested(
                    files,
                    tr("Извлеки из прикреплённого чертежа ведомость объёмов и спецификацию (extract_dwg_boq) и оформи таблицу по ГОСТ 21.110."));
            });
        } else if (isWordExt(ext)) {
            menu.addAction(tr("📝 Инженерное ревью Word по ГОСТ"), this, [this, files]() {
                emit runPromptWithFilesRequested(
                    files,
                    tr("Проведи ревью прикреплённого Word-документа (inspect_word_structure + проверка текста и таблиц) и выдай таблицу замечаний."));
            });
            menu.addAction(tr("📜 Проверить актуальность ГОСТ / СП"), this, [this, files]() {
                emit runPromptWithFilesRequested(
                    files,
                    tr("Проверь актуальность всех ссылок на ГОСТ/СП/СНиП в прикреплённом файле через audit_normative_references."));
            });
        } else if (isExcelExt(ext)) {
            menu.addAction(tr("📊 Аудит формул и ВОР Excel"), this, [this, files]() {
                emit runPromptWithFilesRequested(
                    files,
                    tr("Проведи аудит формул и итогов в прикреплённом Excel-файле (audit_excel_formulas)."));
            });
        } else if (isMeshExt(ext)) {
            menu.addAction(tr("🧊 Открыть в 3D-просмотрщике…"), this, [this, f]() {
                emit openIfc3dViewerRequested(f);
            });
        } else if (isIfcExt(ext)) {
            menu.addAction(tr("🧊 Открыть в 3D-просмотрщике IFC…"), this, [this, f]() {
                emit openIfc3dViewerRequested(f);
            });
            menu.addAction(tr("🏗 Входной контроль IFC (МГЭ / СП 333)"), this, [this, files]() {
                emit runPromptWithFilesRequested(
                    files,
                    tr("Выполни входной контроль прикреплённой IFC-модели по МГЭ/СП 333 (audit_ifc_model)."));
            });
            menu.addAction(tr("📋 Извлечь ВОР и экспликацию из IFC"), this, [this, files]() {
                emit runPromptWithFilesRequested(
                    files,
                    tr("Извлеки ВОР и экспликацию помещений из прикреплённой IFC-модели (extract_ifc_boq)."));
            });
        } else if (isPdfExt(ext)) {
            menu.addAction(tr("📕 Инспекция PDF-тома (783/пр)"), this, [this, files]() {
                emit runPromptWithFilesRequested(
                    files,
                    tr("Выполни проверку прикреплённого PDF-тома (inspect_pdf_booklet): форматы, текстовый слой, пустые страницы."));
            });
            menu.addAction(tr("🔐 Сформировать ИУЛ (MD5 / CRC32)"), this, [this, files]() {
                emit runPromptWithFilesRequested(
                    files,
                    tr("Сформируй ИУЛ по ГОСТ 2.051 (generate_iul_docx) для прикреплённого PDF-файла."));
            });
        } else if (isMdExt(ext)) {
            menu.addAction(tr("📖 Открыть в Markdown-просмотрщике…"), this, [this, f]() {
                emit openMarkdownRequested(f);
            });
        }
    } else if (files.size() == 2) {
        menu.addSeparator();
        menu.addAction(tr("⚖️ Сравнить 2 выбранных файла (Diff)"), this, &AiWorkspaceExplorer::onPrimaryActionClicked);
    }

    const QString targetPath = !files.isEmpty() ? files.first() : dirs.first();
    menu.addSeparator();
    menu.addAction(tr("↗ Открыть системной программой"), this, [this, targetPath]() {
        openWithSystemApp(targetPath);
    });
    menu.addAction(tr("🗂 Показать в Проводнике Windows"), this, [this, targetPath]() {
        revealInSystemExplorer(targetPath);
    });

    menu.exec(mTreeView->viewport()->mapToGlobal(pos));
}

void AiWorkspaceExplorer::revealInSystemExplorer(const QString &path)
{
    const QString native = QDir::toNativeSeparators(path);
#ifdef Q_OS_WIN
    QProcess::startDetached(QStringLiteral("explorer.exe"),
                            QStringList{QStringLiteral("/select,") + native});
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
}

void AiWorkspaceExplorer::openWithSystemApp(const QString &path)
{
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

bool AiWorkspaceExplorer::eventFilter(QObject *watched, QEvent *event)
{
    if (mSessionFilesList && watched == mSessionFilesList->viewport() &&
        event->type() == QEvent::MouseButtonPress) {
        auto *me = static_cast<QMouseEvent *>(event);
        mIgnoreNextSessionClick = (me->button() == Qt::RightButton);
    }
    return QWidget::eventFilter(watched, event);
}

void AiWorkspaceExplorer::emitOpenSessionArtifactOnce(const QString &path, bool fromDoubleOrActivate)
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return;
    if (fromDoubleOrActivate &&
        mLastOpenedSessionArtifactTimer.isValid() &&
        mLastOpenedSessionArtifactTimer.elapsed() < 500 &&
        mLastOpenedSessionArtifactPath.compare(trimmed, Qt::CaseInsensitive) == 0) {
        return;
    }
    mLastOpenedSessionArtifactPath = trimmed;
    mLastOpenedSessionArtifactTimer.restart();
    emit openSessionArtifactRequested(trimmed);
}

void AiWorkspaceExplorer::setSessionFiles(const QStringList &attachedFiles,
                                          const QList<QPair<QString, QString>> &generatedFiles)
{
    mSessionAttachedFiles = attachedFiles;
    mSessionGeneratedFiles = generatedFiles;
    if (!mSessionFilesList || !mSessionFilesPanel) return;

    mSessionFilesList->clear();
    QSet<QString> seenPaths;

    for (const auto &gen : generatedFiles) {
        const QString raw = gen.first.trimmed();
        if (raw.isEmpty()) continue;
        const QFileInfo fi(raw);
        if (!fi.exists() || !fi.isFile()) continue;
        const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
        const QString normKey = absPath.toLower();
        if (seenPaths.contains(normKey)) continue;
        seenPaths.insert(normKey);

        const QString ext = fi.suffix().trimmed().toLower();
        const QString label = gen.second.trimmed().isEmpty() ? fi.fileName() : gen.second.trimmed();
        auto *item = new QListWidgetItem(
            QStringLiteral("✨ %1 %2").arg(iconForExt(ext), label),
            mSessionFilesList);
        item->setData(Qt::UserRole, absPath);
        item->setToolTip(QDir::toNativeSeparators(absPath));
    }

    for (const QString &att : attachedFiles) {
        const QString raw = att.trimmed();
        if (raw.isEmpty()) continue;
        const QFileInfo fi(raw);
        if (!fi.exists() || !fi.isFile()) continue;
        const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
        const QString normKey = absPath.toLower();
        if (seenPaths.contains(normKey)) continue;
        seenPaths.insert(normKey);

        const QString ext = fi.suffix().trimmed().toLower();
        auto *item = new QListWidgetItem(
            QStringLiteral("%1 %2 [в чате]").arg(iconForExt(ext), fi.fileName()),
            mSessionFilesList);
        item->setData(Qt::UserRole, absPath);
        item->setToolTip(QDir::toNativeSeparators(absPath));
    }

    const int count = mSessionFilesList->count();
    if (mSessionFilesTitle) {
        mSessionFilesTitle->setText(tr("Файлы и результаты сессии (%1)").arg(count));
    }
    mSessionFilesPanel->setVisible(count > 0);
}

int AiWorkspaceExplorer::sessionFilesCount() const
{
    return mSessionFilesList ? mSessionFilesList->count() : 0;
}

void AiWorkspaceExplorer::onSessionListContextMenu(const QPoint &pos)
{
    if (!mSessionFilesList) return;
    QListWidgetItem *item = mSessionFilesList->itemAt(pos);
    if (!item) return;
    mSessionFilesList->setCurrentItem(item);
    const QString path = item->data(Qt::UserRole).toString().trimmed();
    if (path.isEmpty()) return;

    const QString ext = extLowerOf(path);
    QMenu menu(this);
    menu.addAction(tr("Открыть"), this, [this, path]() {
        emit openSessionArtifactRequested(path);
    });
    if (AiArtifactPreviewPane::canPreview(path)) {
        menu.addAction(tr("👁 Показать в панели предпросмотра"), this, [this, path]() {
            emit previewFileRequested(path);
        });
    }
    if (isCadExt(ext)) {
        menu.addAction(tr("✏️ Открыть в CAD-студии разметки…"), this, [this, path]() {
            emit openDrawingMarkupRequested(path);
        });
    } else if (isIfcExt(ext) || isMeshExt(ext)) {
        menu.addAction(tr("🧊 Открыть в 3D-просмотрщике…"), this, [this, path]() {
            emit openIfc3dViewerRequested(path);
        });
    }
    menu.addAction(tr("📁 Показать в папке"), this, [this, path]() {
        emit revealSessionArtifactRequested(path);
    });
    menu.exec(mSessionFilesList->viewport()->mapToGlobal(pos));
}

void AiWorkspaceExplorer::applyTheme(bool dark)
{
    mDark = dark;
    const QString bg = dark ? QStringLiteral("#141820") : QStringLiteral("#f8fafc");
    const QString panel = dark ? QStringLiteral("#1b212c") : QStringLiteral("#ffffff");
    const QString border = dark ? QStringLiteral("#2d3646") : QStringLiteral("#dbe3ee");
    const QString text = dark ? QStringLiteral("#e5e7eb") : QStringLiteral("#111827");
    const QString muted = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");
    const QString accent = QStringLiteral("#2563eb");
    const QString accentHover = QStringLiteral("#1d4ed8");
    const QString pillBg = dark ? QStringLiteral("#232b38") : QStringLiteral("#eef2f7");

    setStyleSheet(QStringLiteral(
        "#AiWorkspaceExplorer { background-color: %1; border-right: 1px solid %3; }"
        "#wsTitle { font-weight: 600; font-size: 10pt; color: %4; }"
        "#wsPathLabel { color: %5; font-size: 8.5pt; padding: 1px 2px; }"
        "#wsSessionFilesPanel { background-color: %2; border: 1px solid %3; border-radius: 6px; }"
        "#wsSessionFilesTitle { font-weight: 600; font-size: 8.5pt; color: %4; }"
        "QListWidget#wsSessionFilesList { background-color: transparent; color: %4; border: none; outline: 0; font-size: 8.5pt; }"
        "QListWidget#wsSessionFilesList::item { padding: 3px 4px; border-radius: 4px; }"
        "QListWidget#wsSessionFilesList::item:selected { background-color: %6; color: #ffffff; }"
        "QLineEdit { background-color: %2; color: %4; border: 1px solid %3; border-radius: 5px; padding: 4px 8px; }"
        "QLineEdit:focus { border-color: %6; }"
        "QTreeView { background-color: %2; color: %4; border: 1px solid %3; border-radius: 6px; outline: 0; }"
        "QTreeView::item { padding: 3px 4px; }"
        "QTreeView::item:selected { background-color: %6; color: #ffffff; }"
        "QToolButton { background-color: %8; color: %4; border: 1px solid %3; border-radius: 5px; padding: 2px 6px; font-size: 8.5pt; }"
        "QToolButton#wsIconBtn { padding: 0px; font-size: 10pt; }"
        "QToolButton:hover { border-color: %6; }"
        "QToolButton#wsCatPill:checked { background-color: %6; color: #ffffff; border-color: %6; }"
        "QPushButton#wsActionBtn { background-color: %8; color: %4; border: 1px solid %3; border-radius: 6px; padding: 5px 8px; font-weight: 500; }"
        "QPushButton#wsActionBtn:hover { border-color: %6; }"
        "QPushButton#wsActionBtn:disabled { color: %5; }"
        "QPushButton#wsPrimaryActionBtn { background-color: %6; color: #ffffff; border: 1px solid %6; border-radius: 6px; padding: 5px 8px; font-weight: 600; }"
        "QPushButton#wsPrimaryActionBtn:hover { background-color: %7; }"
        "QPushButton#wsPrimaryActionBtn:disabled { background-color: %8; color: %5; border-color: %3; }")
        .arg(bg, panel, border, text, muted, accent, accentHover, pillBg)
        + AiDialogTheme::placeholderStyle(dark));
}
