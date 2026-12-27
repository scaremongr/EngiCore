#ifndef AIKNOWLEDGEBROWSERWIDGET_H
#define AIKNOWLEDGEBROWSERWIDGET_H

#include "AiCoreUi_global.h"
#include "runtime/AiProjectKnowledgeIndex.h"
#include "runtime/AiProjectSemanticGraph.h"

#include <QDialog>
#include <QList>
#include <QString>
#include <QWidget>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QTableWidget;
class QTreeWidget;
class QTreeWidgetItem;

/// Interactive UI for FTS5 versioned Project Knowledge search, history browsing,
/// version rollback (`AiProjectKnowledgeIndex`, AG09) and DPAPI/TTL session storage controls (`AiSessionStore`, SEC04).
class AICOREUI_EXPORT AiKnowledgeBrowserWidget : public QWidget
{
    Q_OBJECT
public:
    explicit AiKnowledgeBrowserWidget(const QString &customDbPath = QString(),
                                      QWidget *parent = nullptr);

    QString dbPath() const;
    void setProjectId(int projectId);
    int projectId() const;
    void setSearchQuery(const QString &query);

    void refreshNow();
    bool addOrUpdateEntry(const AiVersionedKnowledgeEntry &entry,
                          int *assignedVersionOut = nullptr,
                          QString *errOut = nullptr);
    bool rollbackSelectedOrVersion(const QString &entryId,
                                   int targetVersion,
                                   QString *errOut = nullptr);

    int hitRowCount() const;
    int historyRowCount() const;
    QString previewText() const;
    QString storageStatusText() const;

    // ── Project Semantic Graph & Impact tab (W6-1-05) ──────────────────────
    void setProjectGraphDir(const QString &projectDir, const QString &graphDbPath = QString());
    QString projectGraphDir() const { return mGraphProjectDir; }
    void setGraphSearchQuery(const QString &query);
    void reindexProjectGraphNow();
    void runProjectGraphHealthNow();
    int graphTreeItemCount() const;
    QString impactPreviewText() const;
    QString buildSelectedGraphContextPrompt() const;
    void triggerSendGraphContextToChat();

signals:
    void sendGraphContextToChatRequested(const QString &contextPrompt);

private slots:
    void onHitRowChanged();
    void onHistoryRowChanged();
    void onRollbackClicked();
    void onAddEntryClicked();
    void onMigrateSessionsClicked();
    void onPurgeExpiredClicked();
    void onBrowseGraphDirClicked();
    void onGraphSearchChanged();
    void onGraphTreeSelectionChanged();

private:
    void buildUi();
    void loadHistoryForEntry(const QString &entryId);
    void refreshStorageBanner();
    QString resolvedGraphDbPath() const;
    void refreshGraphSearch();
    void updateImpactPanelForTarget(const QString &target);

    QString mCustomDbPath;
    QList<AiKnowledgeQueryHit> mCurrentHits;
    QList<AiVersionedKnowledgeEntry> mCurrentHistory;
    QString mSelectedEntryId;

    QTabWidget *mMainTabs = nullptr;
    QSpinBox *mProjectIdSpin = nullptr;
    QLineEdit *mSearchEdit = nullptr;
    QLabel *mStatsLabel = nullptr;
    QLabel *mStorageStatusLabel = nullptr;
    QTableWidget *mHitsTable = nullptr;
    QTableWidget *mHistoryTable = nullptr;
    QPlainTextEdit *mPreviewEdit = nullptr;
    QPushButton *mRollbackBtn = nullptr;

    // Project Graph tab state & widgets
    QString mGraphProjectDir;
    QString mGraphCustomDbPath;
    AiGraphSearchResult mLastGraphSearch;
    AiGraphImpactResult mLastGraphImpact;
    QLineEdit *mGraphDirEdit = nullptr;
    QLineEdit *mGraphSearchEdit = nullptr;
    QLabel *mGraphStatsLabel = nullptr;
    QTreeWidget *mGraphTree = nullptr;
    QPlainTextEdit *mImpactPreviewEdit = nullptr;
    QPushButton *mSendImpactToChatBtn = nullptr;
};

/// Modal dialog wrapper around AiKnowledgeBrowserWidget.
class AICOREUI_EXPORT AiKnowledgeBrowserDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AiKnowledgeBrowserDialog(QWidget *parent = nullptr,
                                      const QString &customDbPath = QString());

    AiKnowledgeBrowserWidget *browserWidget() const { return mWidget; }

private:
    AiKnowledgeBrowserWidget *mWidget = nullptr;
};

#endif // AIKNOWLEDGEBROWSERWIDGET_H
