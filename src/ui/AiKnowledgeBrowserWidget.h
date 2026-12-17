#ifndef AIKNOWLEDGEBROWSERWIDGET_H
#define AIKNOWLEDGEBROWSERWIDGET_H

#include "AiCoreUi_global.h"
#include "runtime/AiProjectKnowledgeIndex.h"

#include <QDialog>
#include <QList>
#include <QString>
#include <QWidget>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;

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

private slots:
    void onHitRowChanged();
    void onHistoryRowChanged();
    void onRollbackClicked();
    void onAddEntryClicked();
    void onMigrateSessionsClicked();
    void onPurgeExpiredClicked();

private:
    void buildUi();
    void loadHistoryForEntry(const QString &entryId);
    void refreshStorageBanner();

    QString mCustomDbPath;
    QList<AiKnowledgeQueryHit> mCurrentHits;
    QList<AiVersionedKnowledgeEntry> mCurrentHistory;
    QString mSelectedEntryId;

    QSpinBox *mProjectIdSpin = nullptr;
    QLineEdit *mSearchEdit = nullptr;
    QLabel *mStatsLabel = nullptr;
    QLabel *mStorageStatusLabel = nullptr;
    QTableWidget *mHitsTable = nullptr;
    QTableWidget *mHistoryTable = nullptr;
    QPlainTextEdit *mPreviewEdit = nullptr;
    QPushButton *mRollbackBtn = nullptr;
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
