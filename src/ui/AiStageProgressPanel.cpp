#include "AiStageProgressPanel.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSizePolicy>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

struct StatusPalette {
    const char *bg;
    const char *fg;
    const char *border;
};

StatusPalette paletteForStatus(const QString &statusLow, bool dark)
{
    if (statusLow == QLatin1String("verified")) {
        return dark ? StatusPalette{"#183529", "#7ee2b8", "#2d6a4f"}
                    : StatusPalette{"#e6f6ee", "#14532d", "#9dd8b6"};
    }
    if (statusLow == QLatin1String("running")) {
        return dark ? StatusPalette{"#1a2d47", "#8ec5ff", "#2e5c9a"}
                    : StatusPalette{"#e8f1fc", "#1e40af", "#a8c7f5"};
    }
    if (statusLow == QLatin1String("needs_fix")) {
        return dark ? StatusPalette{"#3d2e14", "#f8c973", "#8c6320"}
                    : StatusPalette{"#fef3dc", "#92400e", "#f1cf87"};
    }
    if (statusLow == QLatin1String("clash")) {
        return dark ? StatusPalette{"#411e24", "#fca5a5", "#991b1b"}
                    : StatusPalette{"#feeaea", "#991b1b", "#f3b0b0"};
    }
    if (statusLow == QLatin1String("stale")) {
        return dark ? StatusPalette{"#2d243b", "#d8b4fe", "#6b21a8"}
                    : StatusPalette{"#f3ecfb", "#6b21a8", "#d8bcf5"};
    }
    return dark ? StatusPalette{"#262933", "#c6ccd8", "#3e4454"}
                : StatusPalette{"#eef1f5", "#475569", "#cfd6e0"};
}

int countOpenRequests(const QList<AiInterfaceRequest> &reqs)
{
    int n = 0;
    for (const AiInterfaceRequest &r : reqs) {
        if (r.status == QLatin1String("open")) {
            ++n;
        }
    }
    return n;
}

} // namespace

AiStageProgressPanel::AiStageProgressPanel(QWidget *parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("aiStageProgressPanel"));
    setFrameShape(QFrame::StyledPanel);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(10, 8, 10, 8);
    outer->setSpacing(6);

    mHeader = new QWidget(this);
    mHeader->setObjectName(QStringLiteral("aiStageProgressHeader"));
    auto *hLay = new QHBoxLayout(mHeader);
    hLay->setContentsMargins(0, 0, 0, 0);
    hLay->setSpacing(6);

    mToggleBtn = new QToolButton(mHeader);
    mToggleBtn->setObjectName(QStringLiteral("aiStageToggleBtn"));
    mToggleBtn->setText(QStringLiteral("▾"));
    mToggleBtn->setFixedSize(26, 26);
    mToggleBtn->setToolTip(QStringLiteral("Collapse / expand stage list"));
    connect(mToggleBtn, &QToolButton::clicked, this, [this]() {
        setCollapsed(!mCollapsed);
    });

    mTitleLabel = new QLabel(QStringLiteral("Pipeline Stages"), mHeader);
    mTitleLabel->setObjectName(QStringLiteral("aiStageTitleLabel"));
    mTitleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    mTitleLabel->setMinimumWidth(60);

    mSummaryBadge = new QLabel(QStringLiteral("0/0 verified"), mHeader);
    mSummaryBadge->setObjectName(QStringLiteral("aiStageSummaryBadge"));
    mSummaryBadge->setMinimumHeight(22);

    mOpenReqBadge = new QLabel(QStringLiteral("Requests: 0"), mHeader);
    mOpenReqBadge->setObjectName(QStringLiteral("aiStageOpenReqBadge"));
    mOpenReqBadge->setMinimumHeight(22);

    hLay->addWidget(mToggleBtn, 0);
    hLay->addWidget(mTitleLabel, 1);
    hLay->addWidget(mSummaryBadge, 0);
    hLay->addWidget(mOpenReqBadge, 0);
    outer->addWidget(mHeader);

    mBody = new QWidget(this);
    mBody->setObjectName(QStringLiteral("aiStageProgressBody"));
    mRowsLayout = new QVBoxLayout(mBody);
    mRowsLayout->setContentsMargins(0, 2, 0, 0);
    mRowsLayout->setSpacing(4);
    outer->addWidget(mBody);

    applyTheme(false);
    updateHeaderSummary();
}

void AiStageProgressPanel::setWorkPackages(const QList<AiWorkPackageSpec> &packages,
                                           int openRequestsTotal)
{
    mOpenRequestsTotal = qMax(0, openRequestsTotal);

    bool sameStructure = (mPackages.size() == packages.size());
    if (sameStructure) {
        for (int i = 0; i < packages.size(); ++i) {
            if (mPackages.at(i).id != packages.at(i).id) {
                sameStructure = false;
                break;
            }
        }
    }

    mPackages = packages;
    if (!sameStructure) {
        rebuildRows();
    } else {
        for (const AiWorkPackageSpec &pkg : mPackages) {
            auto it = mRowMap.find(pkg.id);
            if (it != mRowMap.end()) {
                updateRowContent(it.value(), pkg);
            }
        }
    }
    updateHeaderSummary();
}

void AiStageProgressPanel::setFromTwin(const AiBuildingIr &ir)
{
    setWorkPackages(ir.workPackages, countOpenRequests(ir.interfaceRequests));
}

void AiStageProgressPanel::clearPackages()
{
    mPackages.clear();
    mOpenRequestsTotal = 0;
    rebuildRows();
    updateHeaderSummary();
}

void AiStageProgressPanel::setCollapsed(bool collapsed)
{
    if (mCollapsed == collapsed) {
        return;
    }
    mCollapsed = collapsed;
    if (mBody) {
        mBody->setVisible(!mCollapsed);
    }
    if (mToggleBtn) {
        mToggleBtn->setText(mCollapsed ? QStringLiteral("▸") : QStringLiteral("▾"));
    }
    emit collapsedChanged(mCollapsed);
}

QString AiStageProgressPanel::statusDisplayText(const QString &status) const
{
    const QString s = status.trimmed().toLower();
    if (s == QLatin1String("verified")) return QStringLiteral("verified");
    if (s == QLatin1String("running")) return QStringLiteral("running");
    if (s == QLatin1String("needs_fix")) return QStringLiteral("needs_fix");
    if (s == QLatin1String("clash")) return QStringLiteral("clash");
    if (s == QLatin1String("stale")) return QStringLiteral("stale");
    return QStringLiteral("pending");
}

void AiStageProgressPanel::rebuildRows()
{
    mRowMap.clear();
    while (QLayoutItem *item = mRowsLayout->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->deleteLater();
        }
        delete item;
    }

    for (const AiWorkPackageSpec &pkg : mPackages) {
        RowWidgets rw;
        rw.frame = new QFrame(mBody);
        rw.frame->setObjectName(QStringLiteral("aiStageRow_%1").arg(pkg.id));
        rw.frame->setFrameShape(QFrame::StyledPanel);
        rw.frame->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        rw.frame->setMinimumHeight(34);

        auto *lay = new QHBoxLayout(rw.frame);
        lay->setContentsMargins(8, 4, 8, 4);
        lay->setSpacing(6);

        rw.titleLabel = new QLabel(rw.frame);
        rw.titleLabel->setObjectName(QStringLiteral("aiStageTitle_%1").arg(pkg.id));
        rw.titleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        rw.titleLabel->setMinimumWidth(60);

        rw.scopeLabel = new QLabel(rw.frame);
        rw.scopeLabel->setObjectName(QStringLiteral("aiStageScope_%1").arg(pkg.id));
        rw.scopeLabel->setVisible(false); // kept accessible via tooltip for narrow 480px widths

        rw.statusBadge = new QLabel(rw.frame);
        rw.statusBadge->setObjectName(QStringLiteral("aiStageStatus_%1").arg(pkg.id));
        rw.statusBadge->setAlignment(Qt::AlignCenter);
        rw.statusBadge->setMinimumWidth(72);
        rw.statusBadge->setMinimumHeight(22);

        rw.reqBadge = new QLabel(rw.frame);
        rw.reqBadge->setObjectName(QStringLiteral("aiStageReq_%1").arg(pkg.id));
        rw.reqBadge->setAlignment(Qt::AlignCenter);
        rw.reqBadge->setMinimumWidth(34);
        rw.reqBadge->setMinimumHeight(22);

        rw.restartBtn = new QPushButton(QStringLiteral("↻"), rw.frame);
        rw.restartBtn->setObjectName(QStringLiteral("aiStageRestartBtn_%1").arg(pkg.id));
        rw.restartBtn->setToolTip(QStringLiteral("Restart stage %1").arg(pkg.id));
        rw.restartBtn->setFixedSize(28, 24);
        const QString pkgId = pkg.id;
        connect(rw.restartBtn, &QPushButton::clicked, this, [this, pkgId]() {
            emit restartStageRequested(pkgId);
        });

        lay->addWidget(rw.titleLabel, 1);
        lay->addWidget(rw.scopeLabel, 0);
        lay->addWidget(rw.reqBadge, 0);
        lay->addWidget(rw.statusBadge, 0);
        lay->addWidget(rw.restartBtn, 0);

        mRowsLayout->addWidget(rw.frame);
        updateRowContent(rw, pkg);
        mRowMap.insert(pkg.id, rw);
    }
}

void AiStageProgressPanel::updateRowContent(RowWidgets &rw, const AiWorkPackageSpec &pkg)
{
    const QString label = pkg.title.trimmed().isEmpty() ? pkg.id : pkg.title.trimmed();
    rw.titleLabel->setText(label);
    rw.titleLabel->setToolTip(QStringLiteral("%1 (%2)").arg(label, pkg.ownerScope));
    rw.scopeLabel->setText(pkg.ownerScope);

    const QString st = statusDisplayText(pkg.status);
    rw.statusBadge->setText(st);

    if (pkg.openRequestsCount > 0) {
        rw.reqBadge->setText(QStringLiteral("%1!").arg(pkg.openRequestsCount));
        rw.reqBadge->setToolTip(QStringLiteral("Open requests: %1").arg(pkg.openRequestsCount));
        rw.reqBadge->setVisible(true);
    } else {
        rw.reqBadge->setVisible(false);
    }
    applyRowStyles(rw, st);
}

void AiStageProgressPanel::updateHeaderSummary()
{
    int verified = 0;
    for (const AiWorkPackageSpec &p : mPackages) {
        if (p.status.compare(QLatin1String("verified"), Qt::CaseInsensitive) == 0) {
            ++verified;
        }
    }
    mSummaryBadge->setText(QStringLiteral("%1/%2 verified").arg(verified).arg(mPackages.size()));
    mOpenReqBadge->setText(QStringLiteral("Requests: %1").arg(mOpenRequestsTotal));
}

void AiStageProgressPanel::applyRowStyles(RowWidgets &rw, const QString &status)
{
    const StatusPalette sp = paletteForStatus(status, mDark);
    const QString rowBg = mDark ? QStringLiteral("#20242e") : QStringLiteral("#f8fafc");
    const QString rowBorder = mDark ? QStringLiteral("#323846") : QStringLiteral("#e2e8f0");
    const QString textFg = mDark ? QStringLiteral("#e6eaf2") : QStringLiteral("#1e293b");
    const QString btnBg = mDark ? QStringLiteral("#2b303d") : QStringLiteral("#ffffff");
    const QString btnHover = mDark ? QStringLiteral("#3a4152") : QStringLiteral("#eef2f6");

    rw.frame->setStyleSheet(QStringLiteral(
        "QFrame { background: %1; border: 1px solid %2; border-radius: 5px; }")
        .arg(rowBg, rowBorder));
    rw.titleLabel->setStyleSheet(QStringLiteral(
        "QLabel { background: transparent; border: none; color: %1; font-size: 12px; font-weight: 500; }")
        .arg(textFg));
    rw.statusBadge->setStyleSheet(QStringLiteral(
        "QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 1px 6px; font-size: 11px; font-weight: 600; }")
        .arg(QLatin1String(sp.bg), QLatin1String(sp.fg), QLatin1String(sp.border)));
    const StatusPalette rp = paletteForStatus(QStringLiteral("needs_fix"), mDark);
    rw.reqBadge->setStyleSheet(QStringLiteral(
        "QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 1px 5px; font-size: 11px; font-weight: 600; }")
        .arg(QLatin1String(rp.bg), QLatin1String(rp.fg), QLatin1String(rp.border)));
    rw.restartBtn->setStyleSheet(QStringLiteral(
        "QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 0px; font-size: 12px; }"
        "QPushButton:hover { background: %4; }")
        .arg(btnBg, textFg, rowBorder, btnHover));
}

void AiStageProgressPanel::applyTheme(bool dark)
{
    mDark = dark;
    const QString bg = dark ? QStringLiteral("#181b22") : QStringLiteral("#ffffff");
    const QString border = dark ? QStringLiteral("#313644") : QStringLiteral("#d5dce6");
    const QString fg = dark ? QStringLiteral("#edf0f7") : QStringLiteral("#0f172a");
    const QString badgeBg = dark ? QStringLiteral("#252a36") : QStringLiteral("#f1f5f9");
    const QString badgeFg = dark ? QStringLiteral("#cbd5e1") : QStringLiteral("#334155");

    setStyleSheet(QStringLiteral(
        "QFrame#aiStageProgressPanel { background: %1; border: 1px solid %2; border-radius: 6px; }")
        .arg(bg, border));
    mTitleLabel->setStyleSheet(QStringLiteral(
        "QLabel { background: transparent; border: none; color: %1; font-size: 12px; font-weight: 600; }")
        .arg(fg));
    mSummaryBadge->setStyleSheet(QStringLiteral(
        "QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 1px 6px; font-size: 11px; }")
        .arg(badgeBg, badgeFg, border));
    mOpenReqBadge->setStyleSheet(QStringLiteral(
        "QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 1px 6px; font-size: 11px; }")
        .arg(badgeBg, badgeFg, border));
    mToggleBtn->setStyleSheet(QStringLiteral(
        "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 0px; }")
        .arg(badgeBg, fg, border));

    for (const AiWorkPackageSpec &pkg : mPackages) {
        auto it = mRowMap.find(pkg.id);
        if (it != mRowMap.end()) {
            applyRowStyles(it.value(), statusDisplayText(pkg.status));
        }
    }
}
