#ifndef AISESSIONSSIDEBAR_H
#define AISESSIONSSIDEBAR_H

#include "AiCoreUi_global.h"

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QString>
#include <QWidget>

class QHideEvent;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QShowEvent;
class QTimer;
class QToolButton;
class AiSessionRowWidget;

struct AiSessionListItemData {
    QString id;
    QString title;
    int projectId = 0;
    QDateTime updatedAt;
    int messageCount = 0;
    bool isActiveSelected = false;
    bool isRunning = false;
    bool isWaitingPlan = false;
    int stagedCount = 0;
    bool isWaitingChoice = false;
    bool hasUnread = false;
    bool hasError = false;
    QString liveSubtitle;
};

/// Collapsible Sessions list sidebar for AiChatDockWidget.
/// Displays live parallel sessions (running / waiting approval / waiting choice / unread)
/// alongside saved history, with inline rename (✎), stop (■), and delete (×) actions right on each row.
class AICOREUI_EXPORT AiSessionsSidebar : public QWidget
{
    Q_OBJECT
public:
    explicit AiSessionsSidebar(QWidget *parent = nullptr);

    void setDarkTheme(bool dark);
    void setSessions(const QList<AiSessionListItemData> &items);
    void beginInlineRename(const QString &sessionId);
    void setCompactHeaderCloseVisible(bool visible);

    int visibleRowCount() const;
    QString filterText() const;
    void setFilterText(const QString &text);
    bool activeOnlyFilter() const { return mActiveOnly; }
    void setActiveOnlyFilter(bool activeOnly);

signals:
    void sessionActivated(const QString &sessionId);
    void newSessionRequested();
    void renameSessionRequested(const QString &sessionId, const QString &newTitle);
    void deleteSessionRequested(const QString &sessionId);
    void stopSessionRequested(const QString &sessionId);
    void cleanupOldSessionsRequested();
    void closeSidebarRequested();

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void applyTheme();
    void rebuildVisibleList();
    void updateSpinnerTick();
    void syncSpinnerTimerState();
    QList<AiSessionListItemData> filteredItems() const;

    bool mDark = false;
    bool mActiveOnly = false;
    bool mNeedsRebuild = false;
    int mRenderLimit = 120;
    int mSpinnerFrame = 0;
    QString mEditingSessionId;

    QList<AiSessionListItemData> mAllItems;
    QStringList mDisplayedIds;
    QHash<QString, AiSessionRowWidget *> mRowWidgets;

    QLabel *mHeaderTitle = nullptr;
    QPushButton *mNewBtn = nullptr;
    QToolButton *mCloseBtn = nullptr;
    QLineEdit *mSearchEdit = nullptr;
    QPushButton *mAllFilterBtn = nullptr;
    QPushButton *mActiveFilterBtn = nullptr;
    QToolButton *mCleanupBtn = nullptr;
    QListWidget *mList = nullptr;
    QLabel *mEmptyLabel = nullptr;
    QTimer *mSpinnerTimer = nullptr;
};

#endif // AISESSIONSSIDEBAR_H
