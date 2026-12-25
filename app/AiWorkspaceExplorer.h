#ifndef AIWORKSPACEEXPLORER_H
#define AIWORKSPACEEXPLORER_H

#include <QElapsedTimer>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QWidget>

class QButtonGroup;
class QFileSystemModel;
class QFrame;
class QLabel;
class QLineEdit;
class QListWidget;
class QPoint;
class QPushButton;
class QToolButton;
class QTreeView;

/// Local disk workspace file explorer for standalone AiEngineer.
/// Supports browsing any local folder, quick extension filters (DWG/Word/Excel/PDF/IFC),
/// multi-selection, right-click engineering actions, CAD Markup Studio launch, 1-click diff,
/// and a compact active-session attached files & generated deliverables panel.
class AiWorkspaceExplorer : public QWidget
{
    Q_OBJECT
public:
    explicit AiWorkspaceExplorer(QWidget *parent = nullptr);

    void setRootFolder(const QString &folderPath);
    QString rootFolder() const { return mRootFolder; }

    QStringList selectedFilePaths() const;
    QStringList selectedFolderPaths() const;

    void setSessionFiles(const QStringList &attachedFiles,
                         const QList<QPair<QString, QString>> &generatedFiles);
    int sessionFilesCount() const;

    void applyTheme(bool dark);

signals:
    void rootFolderChanged(const QString &folderPath);
    void attachFilesRequested(const QStringList &filePaths);
    void attachFoldersRequested(const QStringList &folderPaths);
    void runPromptWithFilesRequested(const QStringList &filePaths, const QString &prompt);
    void openDrawingMarkupRequested(const QString &dwgPath);
    void openIfc3dViewerRequested(const QString &ifcPath);
    void openMarkdownRequested(const QString &mdPath);
    void previewFileRequested(const QString &filePath);
    void addToPreviousRevisionRequested(const QStringList &filePaths);
    void addToCurrentRevisionRequested(const QStringList &filePaths);
    void openSessionArtifactRequested(const QString &filePath);
    void revealSessionArtifactRequested(const QString &filePath);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onChooseFolderClicked();
    void onAttachWorkspaceFolderClicked();
    void onFilterChanged();
    void onCategoryButtonClicked(int catId);
    void onTreeContextMenu(const QPoint &pos);
    void onTreeDoubleClicked(const QModelIndex &index);
    void onSelectionChanged();
    void onPrimaryActionClicked();
    void onSecondaryActionClicked();
    void onSessionListContextMenu(const QPoint &pos);

private:
    void updateActionBar();
    void applyModelFilters();
    void revealInSystemExplorer(const QString &path);
    void openWithSystemApp(const QString &path);
    void emitOpenSessionArtifactOnce(const QString &path, bool fromDoubleOrActivate);

    QString mRootFolder;
    int mCategoryId = 0; // 0=All, 1=CAD, 2=Word, 3=Excel, 4=PDF, 5=IFC
    bool mDark = false;

    QLabel *mFolderLabel = nullptr;
    QToolButton *mChooseFolderBtn = nullptr;
    QToolButton *mAttachRootBtn = nullptr;
    QToolButton *mUpFolderBtn = nullptr;
    QLineEdit *mSearchEdit = nullptr;
    QButtonGroup *mCatGroup = nullptr;
    QFileSystemModel *mFsModel = nullptr;
    QTreeView *mTreeView = nullptr;

    QFrame *mSessionFilesPanel = nullptr;
    QLabel *mSessionFilesTitle = nullptr;
    QListWidget *mSessionFilesList = nullptr;
    QStringList mSessionAttachedFiles;
    QList<QPair<QString, QString>> mSessionGeneratedFiles;
    bool mIgnoreNextSessionClick = false;
    QString mLastOpenedSessionArtifactPath;
    QElapsedTimer mLastOpenedSessionArtifactTimer;

    QPushButton *mAttachSelectedBtn = nullptr;
    QPushButton *mPrimaryActionBtn = nullptr;
    QPushButton *mSecondaryActionBtn = nullptr;
};

#endif // AIWORKSPACEEXPLORER_H
