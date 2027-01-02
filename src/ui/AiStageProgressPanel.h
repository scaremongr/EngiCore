#ifndef AISTAGEPROGRESSPANEL_H
#define AISTAGEPROGRESSPANEL_H

#include "AiCoreUi_global.h"
#include "twin/AiBuildingIr.h"

#include <QFrame>
#include <QHash>
#include <QList>
#include <QString>

class QLabel;
class QPushButton;
class QToolButton;
class QVBoxLayout;
class QWidget;

/// Optional, collapsible, domain-neutral progress panel driven purely by
/// Layer-1 work_packages[] and open interface_requests[] counts (W9-R3-03).
/// Contains zero hardcoded industry/discipline labels.
class AICOREUI_EXPORT AiStageProgressPanel : public QFrame
{
    Q_OBJECT
public:
    explicit AiStageProgressPanel(QWidget *parent = nullptr);

    void setWorkPackages(const QList<AiWorkPackageSpec> &packages,
                         int openRequestsTotal = 0);
    void setFromTwin(const AiBuildingIr &ir);
    void clearPackages();

    void applyTheme(bool dark);
    void setCollapsed(bool collapsed);
    bool isCollapsed() const { return mCollapsed; }

    int packageCount() const { return mPackages.size(); }
    int openRequestsTotal() const { return mOpenRequestsTotal; }

signals:
    void restartStageRequested(const QString &packageId);
    void collapsedChanged(bool collapsed);

private:
    struct RowWidgets {
        QFrame *frame = nullptr;
        QLabel *titleLabel = nullptr;
        QLabel *scopeLabel = nullptr;
        QLabel *statusBadge = nullptr;
        QLabel *reqBadge = nullptr;
        QPushButton *restartBtn = nullptr;
    };

    void rebuildRows();
    void updateRowContent(RowWidgets &rw, const AiWorkPackageSpec &pkg);
    void updateHeaderSummary();
    void applyRowStyles(RowWidgets &rw, const QString &status);
    QString statusDisplayText(const QString &status) const;

    bool mDark = false;
    bool mCollapsed = false;
    int mOpenRequestsTotal = 0;
    QList<AiWorkPackageSpec> mPackages;

    QWidget *mHeader = nullptr;
    QToolButton *mToggleBtn = nullptr;
    QLabel *mTitleLabel = nullptr;
    QLabel *mSummaryBadge = nullptr;
    QLabel *mOpenReqBadge = nullptr;
    QWidget *mBody = nullptr;
    QVBoxLayout *mRowsLayout = nullptr;
    QHash<QString, RowWidgets> mRowMap;
};

#endif // AISTAGEPROGRESSPANEL_H
