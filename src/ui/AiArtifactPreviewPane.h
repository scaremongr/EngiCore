#ifndef AIARTIFACTPREVIEWPANE_H
#define AIARTIFACTPREVIEWPANE_H

#include "AiCoreUi_global.h"
#include "AiDrawingMarkupModel.h"

#include <QHash>
#include <QImage>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QWidget>

class AiChatDockWidget;
class AiIfc3dViewerWidget;
class QCloseEvent;
class QComboBox;
class QFileSystemWatcher;
class QLabel;
class QLineEdit;
class QShortcut;
class QSpinBox;
class QStackedWidget;
class QTabBar;
class QTextBrowser;
class QTimer;
class QToolButton;
class QThread;
class PreviewCanvas;

/// Result of a "🎯 region for AI" selection on a DWG sheet or PDF page.
struct AICOREUI_EXPORT AiPreviewRegion
{
    bool ok = false;
    QString error;
    QString pngPath;     // cropped fragment
    QString contextText; // source binding: world bbox + objects (DWG) or page + rect + text (PDF)
};

/// Live right-hand artifact preview for AiStandaloneMainWindow.
/// Follows files produced by the agent, reloads them after each edit (250 ms debounce), and lets the
/// user point the agent at an exact drawing / PDF region. All heavy loading runs on worker threads;
/// results of superseded requests are dropped by generation number.
class AICOREUI_EXPORT AiArtifactPreviewPane : public QWidget
{
    Q_OBJECT
public:
    enum class Kind { None, Dwg, Pdf, Html, Image, Model3d, Unsupported };

    explicit AiArtifactPreviewPane(QWidget *parent = nullptr);
    ~AiArtifactPreviewPane() override;

    static Kind kindForFile(const QString &filePath);
    static bool canPreview(const QString &filePath);

    void showFile(const QString &filePath);
    void clearPreview();
    void refreshNow();
    QString currentFilePath() const { return mPath; }
    Kind currentKind() const { return mKind; }

    /// Tracks session files; returns the generated file that is new or changed since the last call
    /// (empty when nothing changed) and shows it.
    QString setSessionFiles(const QList<QPair<QString, QString>> &generatedFiles);

    int currentPage() const { return mPage; }
    int pageCount() const { return mPageCount; }
    void setCurrentPage(int page); // 1-based, PDF only
    QStringList layoutNames() const;
    void setCurrentLayout(const QString &layoutName);

    QImage previewImage() const;
    QString previewText() const;
    QString updatedBadgeText() const;
    AiIfc3dViewerWidget *modelViewer() const { return mViewer; }

    void setSelectionMode(bool enabled);
    /// Crops imageRect (pixels of previewImage()) asynchronously; emits regionReady().
    void captureRegion(const QRectF &imageRect);
    /// Captures the region and, once ready, emits promptRequested() with the user's comment.
    void sendRegionToAgent(const QRectF &imageRect, const QString &comment);

    void applyTheme(bool dark);

signals:
    /// Emitted once per finished (re)load of the current file.
    void previewLoaded(const QString &filePath, bool ok);
    void regionReady(const AiPreviewRegion &region);
    /// The user confirmed a region with a comment: attach files and send prompt to the active chat.
    void promptRequested(const QStringList &files, const QString &prompt);
    void drawingMarkupRequested(const QString &filePath);
    void openExternallyRequested(const QString &filePath);
    void hideRequested();

private:
    struct LoadResult
    {
        bool ok = false;
        QString error;
        QImage image;
        QString html;
        AiDrawingScene scene;
        int pageCount = 0;
        QSizeF pagePointSize;
    };

    void startLoad(bool isRefresh);
    void applyResult(const LoadResult &res, bool isRefresh);
    void loadModel3d(bool isRefresh);
    void setStatus(const QString &text, bool error = false);
    void rewatch();
    void onDebounce();
    void updateChrome();
    void rebuildLayoutTabs();
    void setRegionBarVisible(bool visible);
    void deliverRegion(const AiPreviewRegion &region, quint64 token);
    void startWorker(QThread *worker);

    static LoadResult loadFile(const QString &path, Kind kind, const QString &layout, int page,
                               const QString &workDir, bool dark);
    static QString fileStamp(const QString &path);

    QString mPath;
    Kind mKind = Kind::None;
    int mPage = 1;
    int mPageCount = 0;
    QSizeF mPagePointSize;
    QString mLayout;
    AiDrawingScene mScene;
    QString mLoadedStamp;
    QString mPreviewText;
    bool mDark = false;
    quint64 mGeneration = 0;
    int mRetriesLeft = 0;
    bool mLoading = false;       // a load of the current file/page/layout is in flight
    bool mReloadPending = false; // the file changed again meanwhile

    QHash<QString, QString> mLabels; // path -> name for the user (a draft lies under a working name)
    QHash<QString, QString> mSessionStamps; // tracked generated file -> size|mtime
    QRectF mSelectedRect;
    QString mPendingComment;
    bool mSendWhenReady = false;
    quint64 mRegionToken = 0;
    QTemporaryDir mWorkDir;
    QList<QPointer<QThread>> mWorkers;

    QFileSystemWatcher *mWatcher = nullptr;
    QTimer *mDebounce = nullptr;

    QLabel *mTitle = nullptr;
    QComboBox *mFileCombo = nullptr;
    QLabel *mBadge = nullptr;
    QLabel *mStatus = nullptr;
    QTabBar *mLayoutTabs = nullptr;
    QSpinBox *mPageSpin = nullptr;
    QLabel *mPageTotal = nullptr;
    QToolButton *mFitBtn = nullptr;
    QToolButton *mMarkupBtn = nullptr;
    QToolButton *mRegionBtn = nullptr;
    QWidget *mRegionBar = nullptr;
    QLineEdit *mRegionEdit = nullptr;
    QStackedWidget *mStack = nullptr;
    PreviewCanvas *mCanvas = nullptr;
    QTextBrowser *mBrowser = nullptr;
    AiIfc3dViewerWidget *mViewer = nullptr;
};

/// Separate non-modal top-level window hosting AiArtifactPreviewPane beside the chat window.
/// Never resizes or shifts the chat window when artifacts open, update, or close, and cleanly
/// clears & hides itself when switching to a new/empty session.
class AICOREUI_EXPORT AiArtifactPreviewWindow : public QWidget
{
    Q_OBJECT
public:
    explicit AiArtifactPreviewWindow(QWidget *anchorChatWindow,
                                     AiChatDockWidget *dock,
                                     QWidget *parent = nullptr);
    ~AiArtifactPreviewWindow() override;

    AiArtifactPreviewPane *previewPane() const { return mPane; }
    AiArtifactPreviewPane *ensurePreviewPane();

    void setPreviewVisible(bool visible, bool activate = true);
    void allowRealCloseAndClose();
    void saveWindowGeometry() const;
    void applyTheme(bool dark);

protected:
    void closeEvent(QCloseEvent *ev) override;
    void showEvent(QShowEvent *ev) override;

private:
    void restoreOrPlaceInitialGeometry();
    void ensureOnScreen();
    void updateWindowTitle();

    QPointer<QWidget> mAnchorWindow;
    QPointer<AiChatDockWidget> mDock;
    QPointer<AiArtifactPreviewPane> mPane;
    QShortcut *mShortcutOnAnchor = nullptr;
    QShortcut *mShortcutOnSelf = nullptr;
    QList<QPair<QString, QString>> mLastPreviewableFiles;
    QString mTrackedSessionId;
    bool mPreviewDismissed = false;
    bool mAllowRealClose = false;
    bool mHasSavedGeometry = false;
    bool mEverShown = false;
};

#endif // AIARTIFACTPREVIEWPANE_H
