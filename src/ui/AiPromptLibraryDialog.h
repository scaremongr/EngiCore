#ifndef AIPROMPTLIBRARYDIALOG_H
#define AIPROMPTLIBRARYDIALOG_H

#include "AiCoreUi_global.h"
#include "AiHostBridge.h"

#include <QDialog>
#include <QList>
#include <QString>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QShowEvent;
class QTableWidget;

/// Shared & personal reusable Prompts / Scenarios Library dialog.
/// Works seamlessly with PostgreSQL `v_ai_prompts` (team-wide sharing) when available,
/// falling back cleanly to local JSON (`ai_prompts_library.json`) in standalone/offline mode.
class AICOREUI_EXPORT AiPromptLibraryDialog : public QDialog
{
    Q_OBJECT
public:
    struct BuiltInRef {
        QString id;
        QString title;
        QString category;
        QString description;
        QString promptText;
        bool defaultPinned = false;
    };

    explicit AiPromptLibraryDialog(const QList<BuiltInRef> &builtIns = {},
                                   bool darkTheme = false,
                                   QWidget *parent = nullptr);

    QString selectedPromptText() const { return mSelectedPromptText; }
    qint64 selectedPromptId() const { return mSelectedPromptId; }
    bool sendImmediately() const { return mSendImmediately; }

    /// Exposed for automated UI audits / unit tests.
    int visiblePromptCount() const;
    QTableWidget *promptTable() const { return mTable; }
    bool saveCurrentFromEditorForTest(QString *errOut = nullptr);

signals:
    void libraryChanged();

protected:
    void showEvent(QShowEvent *ev) override;

private slots:
    void reloadFromStorage();
    void applyFilters();
    void onSelectionChanged();
    void onNewClicked();
    void onDuplicateClicked();
    void onSaveClicked();
    void onDeleteClicked();
    void onExportJsonClicked();
    void onImportJsonClicked();
    void onInsertClicked();
    void onSendClicked();

private:
    void buildUi();
    void populateEditor(const AiSharedPromptItem &item, bool isBuiltIn, bool isNew);
    void clampToAvailableScreen();
    void refreshCategoryFilter();

    struct DisplayEntry {
        bool isBuiltIn = false;
        QString starterId;
        bool effectivePinned = false;
        int usageCount = 0;
        AiSharedPromptItem item;
    };

    bool mDarkTheme = false;
    bool mGeometryClamped = false;
    bool mIsCreatingNew = false;
    bool mSyncingEditor = false;
    qint64 mEditingPromptId = 0;
    bool mEditingItemCanEdit = true;
    QString mEditingStarterId;
    BuiltInRef mEditingStarterRef;

    QList<BuiltInRef> mBuiltIns;
    QList<AiSharedPromptItem> mStoredItems;
    QList<DisplayEntry> mVisibleEntries;

    QString mSelectedPromptText;
    qint64 mSelectedPromptId = 0;
    bool mSendImmediately = false;

    QLabel *mStorageBanner = nullptr;
    QLineEdit *mSearchEdit = nullptr;
    QComboBox *mScopeFilter = nullptr;
    QComboBox *mCategoryFilter = nullptr;
    QTableWidget *mTable = nullptr;

    QLineEdit *mTitleEdit = nullptr;
    QComboBox *mCategoryEdit = nullptr;
    QComboBox *mScopeEdit = nullptr;
    QCheckBox *mPinnedCheck = nullptr;
    QLineEdit *mTagsEdit = nullptr;
    QLineEdit *mDescEdit = nullptr;
    QPlainTextEdit *mPromptEdit = nullptr;
    QLabel *mMetaLabel = nullptr;

    QPushButton *mSaveBtn = nullptr;
    QPushButton *mDeleteBtn = nullptr;
    QPushButton *mDupBtn = nullptr;
    QPushButton *mInsertBtn = nullptr;
    QPushButton *mSendBtn = nullptr;
};

#endif // AIPROMPTLIBRARYDIALOG_H
