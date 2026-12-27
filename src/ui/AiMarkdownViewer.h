#ifndef AIMARKDOWNVIEWER_H
#define AIMARKDOWNVIEWER_H

#include "AiCoreUi_global.h"
#include "AiPrivacyShield.h"

#include <QDialog>
#include <QList>
#include <QString>
#include <QUrl>
#include <QWidget>
#include <functional>

class QFrame;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSplitter;
class QTextBrowser;
class QTimer;

struct AiMdTocItem {
    int level = 1;
    QString title;
    QString anchor;
};

/// Universal theme-aware Markdown viewer & split-editor widget inside AiLib.
/// Can display and edit project knowledge bases, local .md files, AI guides, or reports.
class AICOREUI_EXPORT AiMarkdownViewerWidget : public QWidget
{
    Q_OBJECT
public:
    enum class ViewMode {
        Preview = 0,
        Split,
        Source
    };

    explicit AiMarkdownViewerWidget(QWidget *parent = nullptr);

    void setMarkdown(const QString &markdown, bool markClean = true);
    QString markdown() const;

    void setEditable(bool editable);
    bool isEditable() const { return mEditable; }

    void setHeaderInfo(const QString &title, const QString &subtitle = QString());
    void setViewMode(ViewMode mode);
    bool isModified() const { return mModified; }

    /// Show or hide the table-of-contents sidebar (e.g. collapsed inside narrow audit panels).
    void setTocVisible(bool visible);
    bool isTocVisible() const { return mTocVisible; }

    /// Optional callback invoked when user clicks Save (or presses Ctrl+S).
    /// Return true on success to mark content clean.
    void setSaveHandler(std::function<bool(const QString &markdown, QString *errOut)> handler);

    /// Load a local .md file from disk (sets file save handler if editable).
    bool openLocalFile(const QString &filePath);

    /// Shared rich Markdown -> HTML renderer with TOC extraction and light/dark theme styling.
    static QString renderMarkdownToHtml(const QString &markdown,
                                        bool darkTheme,
                                        int fontPointSize,
                                        QList<AiMdTocItem> *tocOut = nullptr);

    void setPolicyPrivacyConfig(const AiPrivacyConfig &cfg) { mPolicyConfig = cfg; }
    const AiPrivacyConfig &policyPrivacyConfig() const { return mPolicyConfig; }

signals:
    void linkActivated(const QUrl &url);
    void linkBlocked(const QUrl &url, const QString &decisionCode, const QString &reason);
    void saved();

protected:
    void changeEvent(QEvent *event) override;

private slots:
    void applyThemeAndFont();
    void renderPreviewNow();
    void onEditorTextChanged();
    void onTocRowChanged(int row);
    void onToggleToc();
    void onToggleFind();
    void onFindNext();
    void onFindPrev();
    void onFontDec();
    void onFontInc();
    void onOpenFileClicked();
    void onExportClicked();
    void onCopyClicked();
    void onSaveClicked();
    void onAnchorClicked(const QUrl &url);

private:
    bool isDarkTheme() const;
    void updateModeUi();
    void updateDirtyUi();

    QWidget *mToolbar = nullptr;
    QLabel *mTitleLabel = nullptr;
    QLabel *mSubtitleLabel = nullptr;
    QPushButton *mPreviewBtn = nullptr;
    QPushButton *mSplitBtn = nullptr;
    QPushButton *mSourceBtn = nullptr;
    QPushButton *mTocBtn = nullptr;
    QPushButton *mSaveBtn = nullptr;

    QFrame *mFindBar = nullptr;
    QLineEdit *mFindEdit = nullptr;
    QLabel *mFindStatus = nullptr;

    QSplitter *mMainSplitter = nullptr;
    QListWidget *mTocList = nullptr;
    QSplitter *mContentSplitter = nullptr;
    QPlainTextEdit *mEditor = nullptr;
    QTextBrowser *mPreview = nullptr;

    QTimer *mDebounceTimer = nullptr;
    QList<AiMdTocItem> mTocItems;
    QString mCurrentMarkdown;
    QString mLocalFilePath;
    std::function<bool(const QString &, QString *)> mSaveHandler;

    ViewMode mMode = ViewMode::Preview;
    bool mEditable = true;
    bool mModified = false;
    bool mTocVisible = true;
    int mFontPointSize = 10;
    AiPrivacyConfig mPolicyConfig = AiPrivacyShield::config();
};

/// Standalone resizable dialog wrapping AiMarkdownViewerWidget with optional version history button.
class AICOREUI_EXPORT AiMarkdownViewerDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AiMarkdownViewerDialog(const QString &windowTitle, QWidget *parent = nullptr);

    AiMarkdownViewerWidget *viewer() const { return mViewer; }

    /// Optional extra action button in the bottom bar (e.g. "История версий").
    QPushButton *addFooterButton(const QString &text);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    AiMarkdownViewerWidget *mViewer = nullptr;
    class QHBoxLayout *mFooterLayout = nullptr;
};

#endif // AIMARKDOWNVIEWER_H
