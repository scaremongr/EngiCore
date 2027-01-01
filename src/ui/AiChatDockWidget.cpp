#include "AiChatDockWidget.h"
#include "AiAgentService.h"
#include "AiBridgeServer.h"
#include "AiChatSessionPane.h"
#include "AiCronSchedule.h"
#include "AiDialogTheme.h"
#include "AiDomainGuide.h"
#include "AiHostBridge.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiRuntimeTelemetry.h"
#include "AiSchedulerManager.h"
#include "AiSchedulesUi.h"
#include "AiSessionStore.h"
#include "AiSessionsSidebar.h"
#include "AiSettingsDialog.h"
#include "AiTranscriptRenderer.h"
#include "AiWebTools.h"

#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QSettings>
#include <QShowEvent>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionButton>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace {

constexpr int kMaxCachedIdlePanes = 6;

QString headerSpinnerGlyphAt(int frame)
{
    static const QStringList kFrames{
        QStringLiteral("⠋"), QStringLiteral("⠙"), QStringLiteral("⠹"), QStringLiteral("⠸"),
        QStringLiteral("⠼"), QStringLiteral("⠴"), QStringLiteral("⠦"), QStringLiteral("⠧"),
        QStringLiteral("⠇"), QStringLiteral("⠏")
    };
    return kFrames.at(qAbs(frame) % kFrames.size());
}

void cleanupStaleTempDir(const QString &dirPath, int maxAgeHours)
{
    QDir dir(dirPath);
    if (!dir.exists()) return;
    const QDateTime cutoff = QDateTime::currentDateTime().addSecs(-static_cast<qint64>(maxAgeHours) * 3600);
    const QFileInfoList entries = dir.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries);
    for (const QFileInfo &fi : entries) {
        if (fi.isDir()) {
            cleanupStaleTempDir(fi.absoluteFilePath(), maxAgeHours);
            QDir sub(fi.absoluteFilePath());
            if (sub.entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty()) {
                dir.rmdir(fi.fileName());
            }
        } else if (fi.lastModified() < cutoff) {
            QFile::remove(fi.absoluteFilePath());
        }
    }
}

} // namespace

/// Zero-reflow custom-painted header session selector button.
/// Paints icon/spinner + elided title + elapsed/bg status + vector chevron directly in paintEvent()
/// so neither 120ms spinner ticks nor interactive dock resizing ever call setText()/updateGeometry()!
class AiSessionHeaderButton : public QPushButton
{
public:
    explicit AiSessionHeaderButton(QWidget *parent = nullptr)
        : QPushButton(parent)
    {
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setAttribute(Qt::WA_Hover, true);
    }

    QSize sizeHint() const override
    {
        return QSize(160, height() > 0 ? height() : 26);
    }

    QSize minimumSizeHint() const override
    {
        return QSize(72, height() > 0 ? height() : 26);
    }

    void setDarkTheme(bool dark)
    {
        if (mDark != dark) {
            mDark = dark;
            update();
        }
    }

    void setDisplayState(const QString &iconText,
                         const QString &rawTitle,
                         const QString &suffix,
                         bool isRunning,
                         bool hasBgActivity)
    {
        if (mIcon == iconText && mTitle == rawTitle && mSuffix == suffix &&
            mRunning == isRunning && mHasBgActivity == hasBgActivity) {
            return;
        }
        mIcon = iconText;
        mTitle = rawTitle;
        mSuffix = suffix;
        mRunning = isRunning;
        mHasBgActivity = hasBgActivity;
        update(); // Pure repaint — ZERO updateGeometry() / LayoutRequest!
    }

    void setSpinnerFrame(const QString &spinGlyph,
                         const QString &elapsedPart,
                         int bgRunning,
                         int bgAttention)
    {
        bool changed = false;
        if (mRunning && mIcon != spinGlyph) {
            mIcon = spinGlyph;
            changed = true;
        }
        const int bgTotal = bgRunning + bgAttention;
        QString nextSuffix = elapsedPart;
        if (bgRunning > 0) {
            nextSuffix = elapsedPart + tr("  · %1 +%2").arg(spinGlyph).arg(bgTotal);
        } else if (bgAttention > 0) {
            nextSuffix = elapsedPart + tr("  · ● +%1").arg(bgAttention);
        }
        if (mSuffix != nextSuffix) {
            mSuffix = nextSuffix;
            changed = true;
        }
        if (changed) {
            update();
        }
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        QStyleOptionButton opt;
        initStyleOption(&opt);
        const bool hovered = (opt.state & QStyle::State_MouseOver) != 0;
        const bool down = isDown();

        QColor bg, bd, fg, chevCol;
        if (mDark) {
            if (mRunning) {
                bg = down ? QColor(QStringLiteral("#1e3a8a")) : (hovered ? QColor(QStringLiteral("#1e3268")) : QColor(QStringLiteral("#172554")));
                bd = QColor(QStringLiteral("#3b82f6"));
                fg = QColor(QStringLiteral("#93c5fd"));
                chevCol = QColor(QStringLiteral("#93c5fd"));
            } else if (mHasBgActivity) {
                bg = hovered ? QColor(QStringLiteral("#233754")) : QColor(QStringLiteral("#1b2a42"));
                bd = QColor(QStringLiteral("#3b82f6"));
                fg = QColor(QStringLiteral("#f1f5f9"));
                chevCol = QColor(QStringLiteral("#93c5fd"));
            } else if (hovered || down) {
                bg = QColor(QStringLiteral("#30363d"));
                bd = QColor(QStringLiteral("#4b5563"));
                fg = QColor(QStringLiteral("#ffffff"));
                chevCol = QColor(QStringLiteral("#cbd5e1"));
            } else {
                bg = QColor(QStringLiteral("#21262d"));
                bd = QColor(QStringLiteral("#30363d"));
                fg = QColor(QStringLiteral("#f1f5f9"));
                chevCol = QColor(QStringLiteral("#94a3b8"));
            }
        } else {
            if (mRunning) {
                bg = hovered ? QColor(QStringLiteral("#dbeafe")) : QColor(QStringLiteral("#eff6ff"));
                bd = QColor(QStringLiteral("#2563eb"));
                fg = QColor(QStringLiteral("#1d4ed8"));
                chevCol = QColor(QStringLiteral("#2563eb"));
            } else if (mHasBgActivity) {
                bg = hovered ? QColor(QStringLiteral("#dbeafe")) : QColor(QStringLiteral("#eff6ff"));
                bd = QColor(QStringLiteral("#2563eb"));
                fg = QColor(QStringLiteral("#1e293b"));
                chevCol = QColor(QStringLiteral("#2563eb"));
            } else if (hovered || down) {
                bg = QColor(QStringLiteral("#f1f5f9"));
                bd = QColor(QStringLiteral("#94a3b8"));
                fg = QColor(QStringLiteral("#0f172a"));
                chevCol = QColor(QStringLiteral("#334155"));
            } else {
                bg = QColor(QStringLiteral("#ffffff"));
                bd = QColor(QStringLiteral("#cbd5e1"));
                fg = QColor(QStringLiteral("#1e293b"));
                chevCol = QColor(QStringLiteral("#64748b"));
            }
        }

        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath path;
        path.addRoundedRect(r, 5.0, 5.0);
        p.fillPath(path, bg);
        p.setPen(QPen(bd, 1.0));
        p.drawPath(path);

        QFont f = font();
        f.setPointSizeF(8.5);
        f.setBold(true);
        p.setFont(f);
        p.setPen(fg);

        constexpr int kLeftPad = 8;
        constexpr int kArrowZoneW = 18;
        const QFontMetrics fm(f);
        const QString prefix = mIcon.isEmpty() ? QString() : (mIcon + QLatin1Char(' '));
        const int prefixW = fm.horizontalAdvance(prefix);
        const int suffixW = mSuffix.isEmpty() ? 0 : fm.horizontalAdvance(mSuffix);
        const int innerW = qMax(24, width() - kLeftPad - kArrowZoneW);
        const int availTitleW = qMax(24, innerW - prefixW - suffixW - 2);
        const QString elidedTitle = fm.elidedText(mTitle, Qt::ElideRight, availTitleW);

        const QRect textRect(kLeftPad, 0, innerW, height());
        p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                   prefix + elidedTitle + mSuffix);

        // Crisp vector chevron ▾ on the right
        const qreal cx = width() - (kArrowZoneW * 0.52);
        const qreal cy = height() * 0.5;
        QPen chevPen(chevCol, 1.55);
        chevPen.setCapStyle(Qt::RoundCap);
        chevPen.setJoinStyle(Qt::RoundJoin);
        p.setPen(chevPen);
        p.drawLine(QPointF(cx - 3.4, cy - 1.9), QPointF(cx, cy + 1.9));
        p.drawLine(QPointF(cx, cy + 1.9), QPointF(cx + 3.4, cy - 1.9));
    }

private:
    bool mDark = false;
    bool mRunning = false;
    bool mHasBgActivity = false;
    QString mIcon = QStringLiteral("💬");
    QString mTitle = tr("Новая сессия");
    QString mSuffix;
};

struct AiChatDockWidget::Private
{
    AiSettingsData settings;
    AiExecutionMode executionMode = AiExecutionMode::PlanStaging;
};

AiChatDockWidget::AiChatDockWidget(AiAgentService *service,
                                   AiBridgeServer *bridge,
                                   QWidget *parent,
                                   AiSchedulerManager *scheduler)
    : QDockWidget(AiHostRegistry::host()->appIdentity().displayName, parent)
    , mService(service)
    , mBridge(bridge)
    , mScheduler(scheduler ? scheduler : (service ? service->schedulerManager() : nullptr))
    , d(std::make_unique<Private>())
{
    setObjectName(QStringLiteral("AiChatDockWidget"));
    setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    setMinimumWidth(280);
    setMaximumWidth(QWIDGETSIZE_MAX);

    loadSharedSettings();
    setupUi();

    AiHostRegistry::host()->connectThemeChanged(this, [this]() { applyTheme(); });

    if (mScheduler) {
        connect(mScheduler, &AiSchedulerManager::schedulesChanged, this, &AiChatDockWidget::refreshSchedulesUi);
        connect(mScheduler, &AiSchedulerManager::taskTriggered, this, &AiChatDockWidget::onScheduledTaskTriggered);
    }

    AiChatSessionPane *firstPane = createSessionPane();
    switchToPane(firstPane);

    applyTheme();
    refreshSessionsUi(false);
    refreshSchedulesUi();
    scheduleTempFilesCleanup();

    // Quietly pre-warm the 115 static tool schemas off the GUI thread so the very first
    // "Send" click never pays the cold QJsonObject construction penalty.
    if (mService) {
        QPointer<AiAgentService> svcGuard(mService);
        QTimer::singleShot(1200, this, [svcGuard]() {
            if (!svcGuard) return;
            QThread *warm = QThread::create([svcGuard]() {
                if (svcGuard) {
                    (void)svcGuard->toolDefinitions();
                }
            });
            QObject::connect(warm, &QThread::finished, warm, &QObject::deleteLater);
            warm->start();
        });
    }
}

AiChatDockWidget::~AiChatDockWidget()
{
    if (mSessionsPopup) {
        mSessionsPopup->hide();
    }
    if (mSchedulesPopup) {
        mSchedulesPopup->hide();
    }
    if (mScheduleToast) {
        mScheduleToast->hide();
        delete mScheduleToast;
        mScheduleToast = nullptr;
    }
    if (mScheduler) {
        QObject::disconnect(mScheduler, nullptr, this, nullptr);
    }
    for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
        if (it.value()) {
            // Disconnect before saving & before child panes are deleted in ~QWidget(),
            // otherwise child teardown signals invoke slots on a partially-destroyed dock.
            QObject::disconnect(it.value(), nullptr, this, nullptr);
            it.value()->saveSessionNow();
        }
    }
    saveSharedSettings();
}

QSize AiChatDockWidget::sizeHint() const
{
    return QSize(450, 740);
}

QSize AiChatDockWidget::minimumSizeHint() const
{
    return QSize(280, 320);
}

void AiChatDockWidget::attachDocuments(const QList<QPair<int, QString>> &docs, bool startReview)
{
    if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        pane = createSessionPane();
        switchToPane(pane);
    }
    pane->attachDocuments(docs, startReview);
    raise();
    show();
}

void AiChatDockWidget::attachLocalFiles(const QStringList &filePaths)
{
    if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        pane = createSessionPane();
        switchToPane(pane);
    }
    pane->attachLocalFiles(filePaths);
    raise();
    show();
}

void AiChatDockWidget::attachLocalFolders(const QStringList &folderPaths)
{
    if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        pane = createSessionPane();
        switchToPane(pane);
    }
    pane->attachLocalFolders(folderPaths);
    raise();
    show();
}

void AiChatDockWidget::setEmbeddedMode(bool embedded)
{
    if (embedded) {
        setFeatures(QDockWidget::NoDockWidgetFeatures);
        auto *emptyTitle = new QWidget(this);
        emptyTitle->setFixedHeight(0);
        setTitleBarWidget(emptyTitle);
    } else {
        setTitleBarWidget(nullptr);
        setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    }
}

void AiChatDockWidget::setPreviewPaneAvailable(bool available)
{
    mPreviewPaneAvailable = available;
    if (mPreviewBtn) {
        mPreviewBtn->setVisible(available);
    }
    if (mTogglePreviewAction) {
        mTogglePreviewAction->setVisible(available);
    }
    for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
        if (auto *p = it.value()) {
            p->setSidePreviewAvailable(available);
        }
    }
    updatePreviewButtonVisuals();
}

void AiChatDockWidget::setPreviewPaneVisibleState(bool visible, int previewableCount)
{
    mPreviewPaneVisible = visible;
    if (previewableCount >= 0) {
        mPreviewableFilesCount = previewableCount;
    }
    updatePreviewButtonVisuals();
}

void AiChatDockWidget::updatePreviewButtonVisuals()
{
    const bool dark = isDarkTheme();
    if (mPreviewBtn) {
        const QSignalBlocker blk(mPreviewBtn);
        mPreviewBtn->setChecked(mPreviewPaneVisible);
        mPreviewBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Eye, dark, false, 13));
        const bool showText = width() <= 0 || width() >= 480;
        if (showText) {
            mPreviewBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            mPreviewBtn->setText(mPreviewableFilesCount > 0
                                     ? tr("Превью (%1)").arg(mPreviewableFilesCount)
                                     : tr("Превью"));
        } else {
            mPreviewBtn->setToolButtonStyle(mPreviewableFilesCount > 0 ? Qt::ToolButtonTextBesideIcon : Qt::ToolButtonIconOnly);
            mPreviewBtn->setText(mPreviewableFilesCount > 0 ? QString::number(mPreviewableFilesCount) : QString());
        }
        const bool hasFiles = mPreviewableFilesCount > 0;
        const bool prevHasFiles = mPreviewBtn->property("hasPreviewFiles").toBool();
        const bool prevActive = mPreviewBtn->property("previewActive").toBool();
        if (prevHasFiles != hasFiles || prevActive != mPreviewPaneVisible) {
            mPreviewBtn->setProperty("hasPreviewFiles", hasFiles);
            mPreviewBtn->setProperty("previewActive", mPreviewPaneVisible);
            mPreviewBtn->style()->unpolish(mPreviewBtn);
            mPreviewBtn->style()->polish(mPreviewBtn);
        }
        const QString statusLine = mPreviewPaneVisible
            ? tr("Окно предпросмотра открыто — нажмите, чтобы скрыть (Ctrl+Shift+P)")
            : (hasFiles
                   ? tr("Открыть окно предпросмотра документов (%1 файл.) (Ctrl+Shift+P)").arg(mPreviewableFilesCount)
                   : tr("Открыть окно предпросмотра документов (Ctrl+Shift+P)"));
        mPreviewBtn->setToolTip(statusLine);
    }
    if (mTogglePreviewAction) {
        const QSignalBlocker blk(mTogglePreviewAction);
        mTogglePreviewAction->setChecked(mPreviewPaneVisible);
    }
}

void AiChatDockWidget::openSettings(int initialTab)
{
    onOpenSettingsAtTab(initialTab);
}

void AiChatDockWidget::reloadEnterpriseSettings()
{
    const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
    QSettings s(QSettings::defaultFormat(), QSettings::UserScope, appId.settingsOrg, appId.settingsApp);
    const QString savedActiveId = s.value(QStringLiteral("activeProfileId")).toString().trimmed();

    loadSharedSettings();

    const bool preferSavedCorporate = !savedActiveId.isEmpty() &&
                                      d->settings.activeProfileIndex >= 0 &&
                                      d->settings.activeProfileIndex < d->settings.profiles.size() &&
                                      d->settings.profiles[d->settings.activeProfileIndex].id == savedActiveId &&
                                      d->settings.profiles[d->settings.activeProfileIndex].isCorporate;
    for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
        if (auto *p = it.value()) {
            p->applySharedSettings(d->settings, mHasCustomSystemPrompt, preferSavedCorporate);
        }
    }
}

void AiChatDockWidget::startNewSession()
{
    onNewSessionRequested();
}

void AiChatDockWidget::openEvalDialog()
{
    if (auto *p = activePane()) {
        p->triggerOpenEvalDialog();
    }
}

void AiChatDockWidget::openDomainGuide()
{
    if (auto *p = activePane()) {
        p->triggerOpenDomainGuide();
    }
}

void AiChatDockWidget::openMarkdownFile()
{
    if (auto *p = activePane()) {
        p->triggerOpenMarkdownFile();
    }
}

void AiChatDockWidget::sendPromptWithAttachments(const QStringList &filePaths, const QString &prompt, bool sendNow)
{
    if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        pane = createSessionPane();
        switchToPane(pane);
    }
    if (!filePaths.isEmpty()) {
        pane->attachLocalFiles(filePaths);
    }
    if (!prompt.trimmed().isEmpty()) {
        pane->submitPromptText(prompt, sendNow);
    }
    raise();
    show();
}

void AiChatDockWidget::openDrawingMarkupForFile(const QString &filePath)
{
    if (filePath.trimmed().isEmpty()) return;
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        pane = createSessionPane();
        switchToPane(pane);
    }
    pane->openDrawingMarkupForLocalFile(filePath);
}

void AiChatDockWidget::openDeliverableFile(const QString &filePath, const QString &caption)
{
    if (filePath.trimmed().isEmpty()) return;
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        pane = createSessionPane();
        switchToPane(pane);
    }
    pane->openArtifactContextually(filePath, caption);
}

void AiChatDockWidget::revealDeliverableFile(const QString &filePath)
{
    if (filePath.trimmed().isEmpty()) return;
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        pane = createSessionPane();
        switchToPane(pane);
    }
    pane->revealArtifactInFolder(filePath);
}

QString AiChatDockWidget::checkActiveFolderTwinSync(bool postSystemNote)
{
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        return QStringLiteral("NO_ACTIVE_SESSION");
    }
    return pane->checkAttachedFolderTwinSync(postSystemNote);
}

QStringList AiChatDockWidget::activeAttachedFolders() const
{
    AiChatSessionPane *pane = activePane();
    return pane ? pane->attachedLocalFolders() : QStringList();
}

int AiChatDockWidget::runningSessionsCount() const
{
    int n = 0;
    for (const AiChatSessionPane *p : mLivePanes) n += p && p->isBusy();
    return n;
}

QStringList AiChatDockWidget::unsentDrafts() const
{
    QStringList out;
    for (const AiChatSessionPane *p : mLivePanes) {
        if (p && p->hasUnsentDraft()) out << p->unsentDraft();
    }
    return out;
}

bool AiChatDockWidget::isDarkTheme() const
{
    const int themeOv = AiHostRegistry::host()->themeOverride();
    if (themeOv == 2) return true;
    if (themeOv == 1) return false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark) {
        return true;
    }
#endif
    const QColor baseCol = palette().color(QPalette::Window);
    return baseCol.lightness() < 128;
}

void AiChatDockWidget::changeEvent(QEvent *event)
{
    QDockWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyTheme();
    }
}

void AiChatDockWidget::showEvent(QShowEvent *event)
{
    QDockWidget::showEvent(event);
    syncHeaderSpinnerState();
    updateHeaderBar();
    if (!mDbWarmedUp) {
        mDbWarmedUp = true;
        QTimer::singleShot(150, this, []() {
            AiHostRegistry::host()->warmupAsync();
        });
    }
}

void AiChatDockWidget::hideEvent(QHideEvent *event)
{
    QDockWidget::hideEvent(event);
    if (mHeaderSpinnerTimer && mHeaderSpinnerTimer->isActive()) {
        mHeaderSpinnerTimer->stop();
    }
}

void AiChatDockWidget::resizeEvent(QResizeEvent *event)
{
    QDockWidget::resizeEvent(event);
    // AiSessionHeaderButton elides directly inside paintEvent() — zero setText()/LayoutRequest during resize!
    if (mPreviewPaneAvailable && mPreviewBtn) {
        updatePreviewButtonVisuals();
    }
}

bool AiChatDockWidget::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == mSessionSelectorBtn && event && event->type() == QEvent::MouseButtonDblClick) {
        startHeaderInlineRename();
        return true;
    }
    if (watched == mHeaderTitleEdit && mHeaderEditing && event) {
        if (event->type() == QEvent::KeyPress) {
            auto *ke = static_cast<QKeyEvent *>(event);
            if (ke->key() == Qt::Key_Escape) {
                mHeaderEditing = false;
                if (mHeaderSelectorStack) mHeaderSelectorStack->setCurrentIndex(0);
                return true;
            }
        } else if (event->type() == QEvent::FocusOut) {
            onHeaderTitleEditFinished();
        }
    }
    return QDockWidget::eventFilter(watched, event);
}

void AiChatDockWidget::loadSharedSettings()
{
    const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
    QSettings s(QSettings::defaultFormat(), QSettings::UserScope, appId.settingsOrg, appId.settingsApp);
    d->settings.profiles = AiSettingsDialog::loadProfilesFromSettings(s, d->settings.activeProfileIndex, d->settings.helperProfileIndex);
    d->settings.chatFontPointSize = qBound(7, s.value("chatFontPointSize", 9).toInt(), 18);
    d->settings.maxAgentSteps = qBound(5, s.value("maxAgentSteps", 30).toInt(), 100);
    d->settings.autoUpdateProjectKnowledge = s.value("autoUpdateProjectKnowledge", true).toBool();
    d->settings.enableStreaming = s.value("enableStreaming", true).toBool();
    d->settings.enablePromptCaching = s.value("enablePromptCaching", true).toBool();
    d->settings.reasoningEffort = AiLlmClient::reasoningEffortFromInt(
        s.value("reasoningEffort", static_cast<int>(AiReasoningEffort::Auto)).toInt());
    d->settings.toolScope = AiAgentService::toolScopeFromInt(
        s.value("toolScope", static_cast<int>(AiToolScope::Auto)).toInt());
    d->settings.economyMode = s.value("economyMode", false).toBool();
    d->settings.showQualityFeedbackBar = s.value("showQualityFeedbackBar", true).toBool();
    if (mToggleQualityBarAction) {
        const QSignalBlocker blk(mToggleQualityBarAction);
        mToggleQualityBarAction->setChecked(d->settings.showQualityFeedbackBar);
    }
    mShowTelemetryBar = s.value(QStringLiteral("ui/showTelemetryBar"), false).toBool();
    if (mToggleTelemetryAction) {
        const QSignalBlocker blk(mToggleTelemetryAction);
        mToggleTelemetryAction->setChecked(mShowTelemetryBar);
    }

    const bool customPrompt = s.value("hasCustomSystemPrompt", false).toBool();
    const QString savedPrompt = s.value("systemPrompt").toString().trimmed();
    if (customPrompt && !savedPrompt.isEmpty()) {
        mHasCustomSystemPrompt = true;
        d->settings.systemPrompt = savedPrompt;
    } else {
        mHasCustomSystemPrompt = false;
        d->settings.systemPrompt = AiDomainGuide::loadFullGuide();
    }

    const int savedMode = s.value("executionMode", static_cast<int>(AiExecutionMode::PlanStaging)).toInt();
    if (savedMode >= 0 && savedMode <= static_cast<int>(AiExecutionMode::Autonomous)) {
        d->executionMode = static_cast<AiExecutionMode>(savedMode);
    } else {
        d->executionMode = AiExecutionMode::PlanStaging;
    }

    AiLlmClient::loadProxyFromSettings();
    d->settings.proxy = AiLlmClient::proxyConfig();
    AiWebTools::setConfig(AiWebTools::loadFromSettings());
    d->settings.webSearch = AiWebTools::config();
    d->settings.privacy = AiPrivacyShield::loadFromSettings();
    d->settings.mcpPipePath = mBridge ? mBridge->fullPipePath() : QString();
}

void AiChatDockWidget::saveSharedSettings()
{
    const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
    QSettings s(QSettings::defaultFormat(), QSettings::UserScope, appId.settingsOrg, appId.settingsApp);
    AiSettingsDialog::saveProfilesToSettings(s, d->settings.profiles, d->settings.activeProfileIndex, d->settings.helperProfileIndex);
    s.setValue("systemPrompt", d->settings.systemPrompt);
    s.setValue("hasCustomSystemPrompt", mHasCustomSystemPrompt);
    s.setValue("executionMode", static_cast<int>(d->executionMode));
    s.setValue("chatFontPointSize", d->settings.chatFontPointSize);
    s.setValue("maxAgentSteps", d->settings.maxAgentSteps);
    s.setValue("autoUpdateProjectKnowledge", d->settings.autoUpdateProjectKnowledge);
    s.setValue("enableStreaming", d->settings.enableStreaming);
    s.setValue("enablePromptCaching", d->settings.enablePromptCaching);
    s.setValue("reasoningEffort", static_cast<int>(d->settings.reasoningEffort));
    s.setValue("toolScope", static_cast<int>(d->settings.toolScope));
    s.setValue("economyMode", d->settings.economyMode);
    s.setValue("showQualityFeedbackBar", d->settings.showQualityFeedbackBar);
}

void AiChatDockWidget::scheduleTempFilesCleanup()
{
    QTimer::singleShot(4000, this, []() {
        const QString base = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                                 .filePath(AiHostRegistry::identity().appDataSubdir);
        cleanupStaleTempDir(base, 72);
    });
}

void AiChatDockWidget::setupUi()
{
    auto *rootContainer = new QWidget(this);
    rootContainer->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    auto *outerLay = new QVBoxLayout(rootContainer);
    outerLay->setContentsMargins(0, 0, 0, 0);
    outerLay->setSpacing(0);

    // ── 1. Top Session Selector Bar (Primary = Sessions, static height, zero jumping!) ──
    mHeaderBar = new QWidget(rootContainer);
    mHeaderBar->setObjectName(QStringLiteral("aiSessionHeaderBar"));
    auto *hdrLay = new QHBoxLayout(mHeaderBar);
    hdrLay->setContentsMargins(6, 5, 6, 5);
    hdrLay->setSpacing(4);

    constexpr int kHdrH = 26;

    // Primary dropdown-style Session Selector (stretches across the top bar!)
    mHeaderSelectorStack = new QStackedWidget(mHeaderBar);
    mHeaderSelectorStack->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mHeaderSelectorStack->setFixedHeight(kHdrH);

    mSessionSelectorBtn = new AiSessionHeaderButton(mHeaderSelectorStack);
    mSessionSelectorBtn->setObjectName(QStringLiteral("aiSessionSelectorBtn"));
    mSessionSelectorBtn->setFixedHeight(kHdrH);
    mSessionSelectorBtn->installEventFilter(this);
    mSessionSelectorBtn->setToolTip(tr("Открыть список всех сессий (переключение, поиск, остановка, переименование и удаление).\nДвойной клик — переименовать текущий диалог."));
    connect(mSessionSelectorBtn, &QPushButton::clicked, this, &AiChatDockWidget::onToggleSessionsPopup);
    mHeaderSelectorStack->addWidget(mSessionSelectorBtn);

    mHeaderTitleEdit = new QLineEdit(mHeaderSelectorStack);
    mHeaderTitleEdit->setObjectName(QStringLiteral("aiHeaderTitleEdit"));
    mHeaderTitleEdit->setPlaceholderText(tr("Название текущей сессии..."));
    mHeaderTitleEdit->setFixedHeight(kHdrH);
    mHeaderTitleEdit->installEventFilter(this);
    connect(mHeaderTitleEdit, &QLineEdit::returnPressed, this, &AiChatDockWidget::onHeaderTitleEditFinished);
    mHeaderSelectorStack->addWidget(mHeaderTitleEdit);

    hdrLay->addWidget(mHeaderSelectorStack, 1);

    mRenameCurrentBtn = new QToolButton(mHeaderBar);
    mRenameCurrentBtn->setObjectName(QStringLiteral("aiHeaderIconBtn"));
    mRenameCurrentBtn->setAccessibleName(tr("Переименовать сессию"));
    mRenameCurrentBtn->setText(QStringLiteral("✎"));
    mRenameCurrentBtn->setToolTip(tr("Переименовать текущую сессию"));
    mRenameCurrentBtn->setCursor(Qt::PointingHandCursor);
    mRenameCurrentBtn->setFixedSize(25, kHdrH);
    mRenameCurrentBtn->setVisible(false); // Decluttered header: available in ⋯ menu and via double-click on title
    connect(mRenameCurrentBtn, &QToolButton::clicked, this, &AiChatDockWidget::startHeaderInlineRename);
    hdrLay->addWidget(mRenameCurrentBtn, 0);

    mNewSessionBtn = new QToolButton(mHeaderBar);
    mNewSessionBtn->setObjectName(QStringLiteral("aiHeaderNewBtn"));
    mNewSessionBtn->setIcon(AiDialogTheme::icon(AiIcon::Plus, QColor(QStringLiteral("#ffffff")), 14));
    mNewSessionBtn->setIconSize(QSize(14, 14));
    mNewSessionBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
    mNewSessionBtn->setAccessibleName(tr("Новый диалог"));
    mNewSessionBtn->setToolTip(tr("Новый параллельный диалог (активные диалоги продолжат работать в фоне)"));
    mNewSessionBtn->setCursor(Qt::PointingHandCursor);
    mNewSessionBtn->setFixedSize(26, kHdrH);
    connect(mNewSessionBtn, &QToolButton::clicked, this, &AiChatDockWidget::onNewSessionRequested);
    hdrLay->addWidget(mNewSessionBtn, 0);

    mWorkflowsBtn = new QPushButton(tr("Сценарии"), mHeaderBar);
    mWorkflowsBtn->setObjectName(QStringLiteral("aiHeaderMenuBtn"));
    mWorkflowsBtn->setAccessibleName(tr("Сценарии"));
    mWorkflowsBtn->setCursor(Qt::PointingHandCursor);
    mWorkflowsBtn->setToolTip(tr("Готовые инженерные и пользовательские сценарии"));
    mWorkflowsBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mWorkflowsBtn->setFixedHeight(kHdrH);
    mWorkflowsMenu = new QMenu(mWorkflowsBtn);
    connect(mWorkflowsMenu, &QMenu::aboutToShow, this, [this]() {
        if (auto *p = activePane()) {
            p->populateWorkflowsMenu(mWorkflowsMenu);
        }
    });
    mWorkflowsBtn->setMenu(mWorkflowsMenu);
    hdrLay->addWidget(mWorkflowsBtn, 0);

    mKbBtn = new QPushButton(tr("БЗ"), mHeaderBar);
    mKbBtn->setObjectName(QStringLiteral("aiHeaderMenuBtn"));
    mKbBtn->setAccessibleName(tr("База знаний"));
    mKbBtn->setCursor(Qt::PointingHandCursor);
    mKbBtn->setToolTip(tr("Общая база знаний проекта (Markdown), просмотр .md файлов и руководства ИИ"));
    mKbBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mKbBtn->setFixedHeight(kHdrH);
    auto *kbMenu = new QMenu(mKbBtn);
    kbMenu->addAction(tr("База знаний проекта..."), this, [this]() {
        if (auto *p = activePane()) p->triggerOpenProjectKnowledge();
    });
    kbMenu->addAction(tr("Открыть .md файл..."), this, [this]() {
        if (auto *p = activePane()) p->triggerOpenMarkdownFile();
    });
    kbMenu->addSeparator();
    kbMenu->addAction(tr("Справка: Руководство пользователя ИИ"), this, [this]() {
        if (auto *p = activePane()) p->triggerOpenUserHelp();
    });
    kbMenu->addAction(tr("Системное руководство ИИ (для модели)"), this, [this]() {
        if (auto *p = activePane()) p->triggerOpenDomainGuide();
    });
    mKbBtn->setMenu(kbMenu);
    mKbBtn->setVisible(false); // Decluttered header: moved into ⋯ menu
    hdrLay->addWidget(mKbBtn, 0);

    mSchedulesBtn = new QToolButton(mHeaderBar);
    mSchedulesBtn->setObjectName(QStringLiteral("aiHeaderSchedBtn"));
    mSchedulesBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Clock, isDarkTheme(), false, 13));
    mSchedulesBtn->setIconSize(QSize(13, 13));
    mSchedulesBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mSchedulesBtn->setToolTip(tr("Расписание автоматических задач ИИ (Cron)"));
    mSchedulesBtn->setCursor(Qt::PointingHandCursor);
    mSchedulesBtn->setFixedHeight(kHdrH);
    mSchedulesBtn->setMinimumWidth(26);
    mSchedulesBtn->setVisible(false); // Shown automatically only when active schedules exist; also in ⋯ menu
    connect(mSchedulesBtn, &QToolButton::clicked, this, &AiChatDockWidget::onToggleSchedulesPopup);
    hdrLay->addWidget(mSchedulesBtn, 0);

    mPreviewBtn = new QToolButton(mHeaderBar);
    mPreviewBtn->setObjectName(QStringLiteral("aiHeaderPreviewBtn"));
    mPreviewBtn->setCheckable(true);
    mPreviewBtn->setChecked(false);
    mPreviewBtn->setCursor(Qt::PointingHandCursor);
    mPreviewBtn->setFixedHeight(kHdrH);
    mPreviewBtn->setMinimumWidth(26);
    mPreviewBtn->setVisible(false); // Shown automatically when host attaches AiArtifactPreviewPane
    connect(mPreviewBtn, &QToolButton::toggled, this, [this](bool checked) {
        mPreviewPaneVisible = checked;
        updatePreviewButtonVisuals();
        emit previewToggleRequested(checked);
    });
    hdrLay->addWidget(mPreviewBtn, 0);

    mMoreBtn = new QToolButton(mHeaderBar);
    mMoreBtn->setObjectName(QStringLiteral("aiHeaderIconBtn"));
    mMoreBtn->setAccessibleName(tr("Действия с чатом"));
    mMoreBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::MoreHorizontal, isDarkTheme(), false, 14));
    mMoreBtn->setIconSize(QSize(14, 14));
    mMoreBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
    mMoreBtn->setToolTip(tr("Действия с чатом: переименование, поиск, БЗ, расписание, экспорт, диагностика"));
    mMoreBtn->setPopupMode(QToolButton::InstantPopup);
    mMoreBtn->setCursor(Qt::PointingHandCursor);
    mMoreBtn->setFixedSize(26, kHdrH);
    mMoreMenu = new QMenu(mMoreBtn);
    mTogglePreviewAction = mMoreMenu->addAction(tr("Окно предпросмотра документов (Ctrl+Shift+P)"));
    mTogglePreviewAction->setCheckable(true);
    mTogglePreviewAction->setChecked(false);
    mTogglePreviewAction->setVisible(false);
    connect(mTogglePreviewAction, &QAction::toggled, this, [this](bool checked) {
        mPreviewPaneVisible = checked;
        updatePreviewButtonVisuals();
        emit previewToggleRequested(checked);
    });
    mMoreMenu->addAction(tr("Переименовать текущий диалог…"), this, &AiChatDockWidget::startHeaderInlineRename);
    mMoreMenu->addAction(tr("↻ Изменить и повторить последний запрос"), this, [this]() {
        if (auto *p = activePane()) p->triggerRetryLast();
    });
    mMoreMenu->addAction(tr("🔍 Поиск по тексту чата (Ctrl+F)"), this, [this]() {
        if (auto *p = activePane()) p->triggerToggleSearch();
    });
    mMoreMenu->addSeparator();
    mMoreMenu->addAction(tr("База знаний проекта…"), this, [this]() {
        if (auto *p = activePane()) p->triggerOpenProjectKnowledge();
    });
    mMoreMenu->addAction(tr("Открыть Markdown-файл (.md)…"), this, [this]() {
        if (auto *p = activePane()) p->triggerOpenMarkdownFile();
    });
    mMoreMenu->addAction(tr("Расписание задач ИИ (Cron)…"), this, &AiChatDockWidget::openSchedulesManagerDialog);
    mMoreMenu->addSeparator();
    mMoreMenu->addAction(tr("A− Уменьшить шрифт"), this, [this]() { onPaneFontSizeDeltaRequested(-1); });
    mMoreMenu->addAction(tr("A+ Увеличить шрифт"), this, [this]() { onPaneFontSizeDeltaRequested(+1); });
    mMoreMenu->addSeparator();
    mMoreMenu->addAction(tr("📄 Экспорт диалога (Word / HTML / MD)..."), this, [this]() {
        if (auto *p = activePane()) p->triggerExportReport();
    });
    mMoreMenu->addAction(tr("🗜 Сжать контекст диалога"), this, [this]() {
        if (auto *p = activePane()) p->triggerCompactConversation();
    });
    mMoreMenu->addAction(tr("ℹ️ Контекст и диагностика сессии..."), this, [this]() {
        if (auto *p = activePane()) p->triggerSessionInfo();
    });
    mMoreMenu->addAction(tr("📋 Экспорт отладочной телеметрии (JSON)..."), this, [this]() {
        const QString defPath = QDir(QDir::homePath()).filePath(
            QStringLiteral("ai_diagnostic_%1.json")
                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))));
        const QString outPath = QFileDialog::getSaveFileName(
            this, tr("Экспорт отладочной телеметрии ИИ"), defPath, tr("JSON (*.json)"));
        if (outPath.isEmpty()) return;
        QString err;
        if (!AiRuntimeTelemetry::instance().exportDiagnosticReport(outPath, &err)) {
            QMessageBox::warning(this, tr("Телеметрия ИИ"),
                                 tr("Не удалось сохранить отчёт: %1").arg(err));
        } else {
            QMessageBox::information(this, tr("Телеметрия ИИ"),
                                     tr("Отчёт сохранён:\n%1").arg(QDir::toNativeSeparators(outPath)));
        }
    });
    mToggleTelemetryAction = mMoreMenu->addAction(tr("📊 Панель диагностики ИИ"));
    mToggleTelemetryAction->setCheckable(true);
    mToggleTelemetryAction->setChecked(mShowTelemetryBar);
    connect(mToggleTelemetryAction, &QAction::toggled, this, [this](bool checked) {
        mShowTelemetryBar = checked;
        const AiHostAppIdentity appId = AiHostRegistry::host()->appIdentity();
        QSettings s(QSettings::defaultFormat(), QSettings::UserScope, appId.settingsOrg, appId.settingsApp);
        s.setValue(QStringLiteral("ui/showTelemetryBar"), checked);
        for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
            if (it.value()) it.value()->setTelemetryBarPinnedVisible(checked);
        }
    });
    mToggleQualityBarAction = mMoreMenu->addAction(tr("👍 Панель оценки ответов"));
    mToggleQualityBarAction->setObjectName(QStringLiteral("aiActionToggleQualityFeedbackBar"));
    mToggleQualityBarAction->setCheckable(true);
    mToggleQualityBarAction->setChecked(d->settings.showQualityFeedbackBar);
    connect(mToggleQualityBarAction, &QAction::toggled, this, [this](bool checked) {
        if (d->settings.showQualityFeedbackBar == checked) return;
        d->settings.showQualityFeedbackBar = checked;
        saveSharedSettings();
        for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
            if (it.value()) it.value()->applySharedSettings(d->settings, mHasCustomSystemPrompt, false);
        }
    });
    mMoreMenu->addSeparator();
    mMoreMenu->addAction(tr("Системное руководство ИИ"), this, [this]() {
        if (auto *p = activePane()) p->triggerOpenDomainGuide();
    });
    mMoreMenu->addAction(tr("? Справка по ИИ-Инженеру"), this, [this]() {
        if (auto *p = activePane()) p->triggerOpenUserHelp();
    });
    mMoreBtn->setMenu(mMoreMenu);
    hdrLay->addWidget(mMoreBtn, 0);

    mSettingsBtn = new QToolButton(mHeaderBar);
    mSettingsBtn->setObjectName(QStringLiteral("aiHeaderIconBtn"));
    mSettingsBtn->setAccessibleName(tr("Настройки"));
    mSettingsBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Settings, isDarkTheme(), false, 14));
    mSettingsBtn->setIconSize(QSize(14, 14));
    mSettingsBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
    mSettingsBtn->setToolTip(tr("Настройки профилей моделей, чата, конфиденциальности (DLP) и сети"));
    mSettingsBtn->setCursor(Qt::PointingHandCursor);
    mSettingsBtn->setFixedSize(26, kHdrH);
    connect(mSettingsBtn, &QToolButton::clicked, this, [this]() { onOpenSettingsAtTab(0); });
    hdrLay->addWidget(mSettingsBtn, 0);

    outerLay->addWidget(mHeaderBar, 0);

    mHeaderSpinnerTimer = new QTimer(this);
    mHeaderSpinnerTimer->setInterval(120);
    connect(mHeaderSpinnerTimer, &QTimer::timeout, this, [this]() {
        if (!isVisible() || !mSessionSelectorBtn) {
            mHeaderSpinnerTimer->stop();
            return;
        }
        mHeaderSpinnerFrame = (mHeaderSpinnerFrame + 1) % 10;
        const QString spinGlyph = headerSpinnerGlyphAt(mHeaderSpinnerFrame);
        AiChatSessionPane *pane = activePane();
        QString elapsedPart;
        if (pane && pane->isBusy()) {
            const int secs = pane->busyElapsedSeconds();
            const QString tStr = secs >= 60
                ? tr("%1м%2с").arg(secs / 60).arg(secs % 60, 2, 10, QLatin1Char('0'))
                : tr("%1с").arg(secs);
            elapsedPart = QStringLiteral(" · ") + tStr;
        }
        int bgRunning = 0;
        int bgAttention = 0;
        for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
            AiChatSessionPane *p = it.value();
            if (!p || p->sessionId() == mActiveSessionId) continue;
            if (p->isBusy()) ++bgRunning;
            else if (p->stagedActionsCount() > 0 || p->isWaitingUserChoice() || p->hasUnreadUpdate()) ++bgAttention;
        }
        mSessionSelectorBtn->setSpinnerFrame(spinGlyph, elapsedPart, bgRunning, bgAttention);
    });

    // ── 2. Floating Zero-Reflow Session Popover (Qt::Popup — never resizes mChatView!) ──
    mSessionsPopup = new QFrame(this, Qt::Popup | Qt::FramelessWindowHint);
    mSessionsPopup->setObjectName(QStringLiteral("aiSessionsPopupFrame"));
    auto *popupLay = new QVBoxLayout(mSessionsPopup);
    popupLay->setContentsMargins(1, 1, 1, 1);
    popupLay->setSpacing(0);

    mSessionsListWidget = new AiSessionsSidebar(mSessionsPopup);
    mSessionsListWidget->setCompactHeaderCloseVisible(true);
    popupLay->addWidget(mSessionsListWidget, 1);

    connect(mSessionsListWidget, &AiSessionsSidebar::sessionActivated, this, [this](const QString &id) {
        if (mSessionsPopup) mSessionsPopup->hide();
        onSessionActivated(id);
    });
    connect(mSessionsListWidget, &AiSessionsSidebar::newSessionRequested, this, [this]() {
        if (mSessionsPopup) mSessionsPopup->hide();
        onNewSessionRequested();
    });
    connect(mSessionsListWidget, &AiSessionsSidebar::renameSessionRequested, this, &AiChatDockWidget::onRenameSessionRequested);
    connect(mSessionsListWidget, &AiSessionsSidebar::deleteSessionRequested, this, &AiChatDockWidget::onDeleteSessionRequested);
    connect(mSessionsListWidget, &AiSessionsSidebar::stopSessionRequested, this, &AiChatDockWidget::onStopSessionRequested);
    connect(mSessionsListWidget, &AiSessionsSidebar::cleanupOldSessionsRequested, this, [this]() {
        if (mSessionsPopup) mSessionsPopup->hide();
        onCleanupOldSessionsRequested();
    });
    connect(mSessionsListWidget, &AiSessionsSidebar::closeSidebarRequested, this, [this]() {
        if (mSessionsPopup) mSessionsPopup->hide();
    });

    // ── 2b. Floating Zero-Reflow Schedules Popover & Compact Active/Alert Strip ──
    mSchedulesPopup = new QFrame(this, Qt::Popup | Qt::FramelessWindowHint);
    mSchedulesPopup->setObjectName(QStringLiteral("aiSchedulesPopupFrame"));
    auto *schedPopupLay = new QVBoxLayout(mSchedulesPopup);
    schedPopupLay->setContentsMargins(1, 1, 1, 1);
    schedPopupLay->setSpacing(0);

    mSchedulesPanel = new AiSchedulesPanel(mSchedulesPopup);
    mSchedulesPanel->setCompactHeaderCloseVisible(true);
    schedPopupLay->addWidget(mSchedulesPanel, 1);

    connect(mSchedulesPanel, &AiSchedulesPanel::createRequested, this, &AiChatDockWidget::onCreateScheduleRequested);
    connect(mSchedulesPanel, &AiSchedulesPanel::editRequested, this, &AiChatDockWidget::onEditScheduleRequested);
    connect(mSchedulesPanel, &AiSchedulesPanel::toggleEnabledRequested, this, &AiChatDockWidget::onToggleScheduleEnabledRequested);
    connect(mSchedulesPanel, &AiSchedulesPanel::runNowRequested, this, &AiChatDockWidget::onRunScheduleNowRequested);
    connect(mSchedulesPanel, &AiSchedulesPanel::deleteRequested, this, &AiChatDockWidget::onDeleteScheduleRequested);
    connect(mSchedulesPanel, &AiSchedulesPanel::openSessionRequested, this, [this](const QString &sid) {
        if (mSchedulesPopup) mSchedulesPopup->hide();
        revealSession(sid, false);
    });
    connect(mSchedulesPanel, &AiSchedulesPanel::closeRequested, this, [this]() {
        if (mSchedulesPopup) mSchedulesPopup->hide();
    });

    mScheduleBanner = new AiScheduleBannerWidget(rootContainer);
    connect(mScheduleBanner, &AiScheduleBannerWidget::manageSchedulesRequested, this, &AiChatDockWidget::onToggleSchedulesPopup);
    connect(mScheduleBanner, &AiScheduleBannerWidget::quickDeleteScheduleRequested, this, &AiChatDockWidget::onDeleteScheduleRequested);
    connect(mScheduleBanner, &AiScheduleBannerWidget::openSessionRequested, this, [this](const QString &sid) {
        revealSession(sid, false);
    });
    outerLay->addWidget(mScheduleBanner, 0);

    mScheduleToast = new AiScheduleToast(nullptr);
    connect(mScheduleToast, &AiScheduleToast::openSessionRequested, this, [this](const QString &sid) {
        revealSession(sid, true);
    });

    mSchedulesRefreshTimer = new QTimer(this);
    mSchedulesRefreshTimer->setInterval(60000);
    connect(mSchedulesRefreshTimer, &QTimer::timeout, this, &AiChatDockWidget::refreshSchedulesUi);

    // ── 3. Stacked Live Session Panes (100% static geometry) ──
    mSessionStack = new QStackedWidget(rootContainer);
    mSessionStack->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    outerLay->addWidget(mSessionStack, 1);

    setWidget(rootContainer);
}

void AiChatDockWidget::onToggleSessionsPopup()
{
    if (!mSessionsPopup || !mSessionSelectorBtn) return;
    if (mSessionsPopup->isVisible()) {
        mSessionsPopup->hide();
        return;
    }

    refreshSessionsUi(false);

    const int popupW = qBound(300, mHeaderBar ? (mHeaderBar->width() - 8) : 360, 520);
    const int popupH = 390;
    mSessionsPopup->resize(popupW, popupH);

    QPoint globalPos = mSessionSelectorBtn->mapToGlobal(QPoint(0, mSessionSelectorBtn->height() + 3));
    if (QScreen *scr = QGuiApplication::screenAt(globalPos)) {
        const QRect avail = scr->availableGeometry();
        if (globalPos.x() + popupW > avail.right()) {
            globalPos.setX(qMax(avail.left(), avail.right() - popupW));
        }
        if (globalPos.y() + popupH > avail.bottom()) {
            const int aboveY = mSessionSelectorBtn->mapToGlobal(QPoint(0, 0)).y() - popupH - 3;
            if (aboveY >= avail.top()) {
                globalPos.setY(aboveY);
            } else {
                globalPos.setY(qMax(avail.top(), avail.bottom() - popupH));
            }
        }
    }
    mSessionsPopup->move(globalPos);
    mSessionsPopup->show();
    mSessionsPopup->raise();
}

AiChatSessionPane *AiChatDockWidget::activePane() const
{
    return mLivePanes.value(mActiveSessionId, nullptr);
}

AiChatSessionPane *AiChatDockWidget::createSessionPane(const QString &existingSessionId)
{
    auto *pane = new AiChatSessionPane(mService, mBridge, d->settings, mHasCustomSystemPrompt, d->executionMode, existingSessionId, mSessionStack);
    pane->setTelemetryBarPinnedVisible(mShowTelemetryBar);
    pane->setSidePreviewAvailable(mPreviewPaneAvailable);
    const QString sid = pane->sessionId();
    mSessionStack->addWidget(pane);
    mLivePanes.insert(sid, pane);
    mLivePaneMru.removeAll(sid);
    mLivePaneMru.prepend(sid);

    connect(pane, &AiChatSessionPane::statusChanged, this, &AiChatDockWidget::onPaneStatusChanged);
    connect(pane, &AiChatSessionPane::sessionPersisted, this, &AiChatDockWidget::onPaneSessionPersisted);
    connect(pane, &AiChatSessionPane::scheduledRunFinished, this, &AiChatDockWidget::onPaneScheduledRunFinished);
    connect(pane, &AiChatSessionPane::settingsRequested, this, &AiChatDockWidget::onOpenSettingsAtTab);
    connect(pane, &AiChatSessionPane::globalPrefsChanged, this, &AiChatDockWidget::onPaneGlobalPrefsChanged);
    connect(pane, &AiChatSessionPane::fontSizeDeltaRequested, this, &AiChatDockWidget::onPaneFontSizeDeltaRequested);
    connect(pane, &AiChatSessionPane::sessionFilesChanged, this, [this](const QString &sid) {
        if (sid == mActiveSessionId) {
            emitActiveSessionFiles();
        }
    });
    connect(pane, &AiChatSessionPane::previewInSidePaneRequested, this, [this](const QString &filePath) {
        if (mPreviewPaneAvailable) {
            emit previewFileInSidePaneRequested(filePath);
        }
    });
    connect(pane, &AiChatSessionPane::openIfc3dViewerRequested, this, [this, pane](const QString &ifcPath) {
        if (receivers(SIGNAL(openIfc3dViewerRequested(QString))) > 0) {
            emit openIfc3dViewerRequested(ifcPath);
        } else if (pane) {
            pane->openEmbeddedIfc3dViewerDialog(ifcPath);
        }
    });
    connect(pane, &AiChatSessionPane::projectTwinStatusChanged,
            this, [this, sid](const QString &summary, const QString &tip, bool hasTwin, bool inSync, const QString &folder) {
        if (sid == mActiveSessionId) {
            emit activeProjectTwinStatusChanged(summary, tip, hasTwin, inSync, folder);
        }
    });
    connect(pane, &AiChatSessionPane::qualityBarVisibilityChanged, this, [this](bool visible) {
        if (d->settings.showQualityFeedbackBar == visible) return;
        d->settings.showQualityFeedbackBar = visible;
        if (mToggleQualityBarAction) {
            const QSignalBlocker blk(mToggleQualityBarAction);
            mToggleQualityBarAction->setChecked(visible);
        }
        saveSharedSettings();
        for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
            if (it.value()) it.value()->applySharedSettings(d->settings, mHasCustomSystemPrompt, false);
        }
    });

    evictExcessIdlePanes();
    return pane;
}

void AiChatDockWidget::switchToPane(AiChatSessionPane *pane)
{
    if (!pane) return;
    if (auto *prev = activePane(); prev && prev != pane) {
        prev->setActiveInView(false);
        if (prev->isDirty() && prev->hasUserMessages()) {
            prev->saveSessionNow();
        }
        AiRuntimeTelemetry::instance().rotateSession(QStringLiteral("switch_pane"));
    }

    mActiveSessionId = pane->sessionId();
    mLivePaneMru.removeAll(mActiveSessionId);
    mLivePaneMru.prepend(mActiveSessionId);

    pane->setActiveInView(true);
    mSessionStack->setCurrentWidget(pane);
    mHeaderEditing = false;
    if (mHeaderSelectorStack) mHeaderSelectorStack->setCurrentIndex(0);

    updateHeaderBar();
    refreshSessionsUi(false);
    emitActiveSessionFiles();
    emitActiveProjectTwinStatus();
    pane->focusInput();
}

void AiChatDockWidget::evictExcessIdlePanes()
{
    // Newest first: the oldest ones go, never the pane that was just created and is about to be shown.
    int idleCount = 0;
    const QStringList newestFirst = mLivePaneMru;
    for (const QString &id : newestFirst) {
        if (id == mActiveSessionId) continue;
        AiChatSessionPane *p = mLivePanes.value(id, nullptr);
        if (!p) continue;
        if (p->isBusy() || p->stagedActionsCount() > 0 || p->isWaitingUserChoice() || p->hasUnreadUpdate() || p->hasUnsentDraft()) {
            continue;
        }
        ++idleCount;
        if (idleCount > kMaxCachedIdlePanes) {
            if (p->isDirty() && p->hasUserMessages()) p->saveSessionNow();
            mLivePanes.remove(id);
            mLivePaneMru.removeAll(id);
            mSessionStack->removeWidget(p);
            p->deleteLater();
        }
    }
}

void AiChatDockWidget::onNewSessionRequested()
{
    if (auto *cur = activePane()) {
        if (!cur->hasUserMessages() && !cur->isBusy() && cur->stagedActionsCount() == 0) {
            cur->focusInput();
            refreshSessionsUi(false);
            emitActiveSessionFiles();
            return;
        }
    }
    AiChatSessionPane *fresh = createSessionPane();
    switchToPane(fresh);
}

void AiChatDockWidget::onSessionActivated(const QString &sessionId)
{
    if (sessionId.isEmpty()) return;
    if (auto *live = mLivePanes.value(sessionId, nullptr)) {
        switchToPane(live);
        return;
    }
    AiChatSessionPane *loaded = createSessionPane(sessionId);
    switchToPane(loaded);
}

void AiChatDockWidget::onRenameSessionRequested(const QString &sessionId, const QString &newTitle)
{
    const QString cleaned = newTitle.trimmed();
    if (sessionId.isEmpty() || cleaned.isEmpty()) return;
    AiSessionStore::renameSession(sessionId, cleaned);
    if (auto *live = mLivePanes.value(sessionId, nullptr)) {
        live->renameSessionTitle(cleaned);
    }
    updateHeaderBar();
    refreshSessionsUi(true);
}

void AiChatDockWidget::onDeleteSessionRequested(const QString &sessionId)
{
    if (sessionId.isEmpty()) return;
    AiChatSessionPane *live = mLivePanes.value(sessionId, nullptr);

    // Close popup before showing any modal QMessageBox so Qt::Popup mouse-grab never conflicts
    if (live && (live->isBusy() || live->stagedActionsCount() > 0)) {
        if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();
        if (live->isBusy()) {
            const auto ans = QMessageBox::question(
                this,
                tr("Удалить выполняющуюся сессию?"),
                tr("Сессия «%1» сейчас выполняется. Остановить её и удалить?").arg(live->sessionTitle()),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (ans != QMessageBox::Yes) return;
            live->stopExecution();
        } else {
            const auto ans = QMessageBox::question(
                this,
                tr("Удалить сессию с черновиком плана?"),
                tr("В сессии «%1» есть %2 несохранённых действий в плане. Удалить сессию?")
                    .arg(live->sessionTitle()).arg(live->stagedActionsCount()),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (ans != QMessageBox::Yes) return;
        }
    }

    const bool deletingActive = (sessionId == mActiveSessionId);
    if (live) {
        mLivePanes.remove(sessionId);
        mLivePaneMru.removeAll(sessionId);
        mSessionStack->removeWidget(live);
        live->deleteLater();
    }
    AiSessionStore::deleteSession(sessionId);

    if (deletingActive) {
        mActiveSessionId.clear();
        AiChatSessionPane *nextPane = nullptr;
        for (const QString &id : mLivePaneMru) {
            if (auto *p = mLivePanes.value(id, nullptr)) {
                nextPane = p;
                break;
            }
        }
        if (!nextPane) {
            nextPane = createSessionPane();
        }
        switchToPane(nextPane);
    } else {
        refreshSessionsUi(true);
    }
}

void AiChatDockWidget::onStopSessionRequested(const QString &sessionId)
{
    if (auto *live = mLivePanes.value(sessionId, nullptr)) {
        live->stopExecution();
    }
}

void AiChatDockWidget::onCleanupOldSessionsRequested()
{
    const auto ans = QMessageBox::question(
        this,
        tr("Очистить старые сессии"),
        tr("Удалить все завершённые сохранённые сессии старше 30 дней? (Активные и открытые сессии не затронутся.)"),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes) return;
    AiSessionStore::deleteSessionsOlderThan(30);
    refreshSessionsUi(true);
}

void AiChatDockWidget::onOpenSettingsAtTab(int initialTab)
{
    if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();

    // Re-read shared/corporate profiles so Settings always shows centrally provisioned profiles
    // even if admin policy was updated or loaded lazily after dock creation.
    loadSharedSettings();

    AiSettingsData init = d->settings;
    init.proxy = AiLlmClient::proxyConfig();
    init.webSearch = AiWebTools::config();
    init.privacy = AiPrivacyShield::config();
    init.mcpPipePath = mBridge ? mBridge->fullPipePath() : QString();

    AiSettingsDialog dlg(init, this, initialTab);
    if (dlg.exec() != QDialog::Accepted) return;

    const AiSettingsData res = dlg.resultData();
    const QString prevActiveId = (d->settings.activeProfileIndex >= 0 && d->settings.activeProfileIndex < d->settings.profiles.size())
        ? d->settings.profiles[d->settings.activeProfileIndex].id : QString();
    const QString newActiveId = (res.activeProfileIndex >= 0 && res.activeProfileIndex < res.profiles.size())
        ? res.profiles[res.activeProfileIndex].id : QString();
    const bool activeDefaultChanged = (prevActiveId != newActiveId);
    if (mToggleQualityBarAction) {
        const QSignalBlocker blk(mToggleQualityBarAction);
        mToggleQualityBarAction->setChecked(res.showQualityFeedbackBar);
    }

    d->settings = res;
    AiLlmClient::saveProxyToSettings(res.proxy);
    AiWebTools::saveToSettings(res.webSearch);
    AiPrivacyShield::saveToSettings(res.privacy);
    d->settings.privacy = AiPrivacyShield::config();

    const QString defaultGuide = AiDomainGuide::loadFullGuide().trimmed();
    if (d->settings.systemPrompt.trimmed().isEmpty() || d->settings.systemPrompt.trimmed() == defaultGuide) {
        d->settings.systemPrompt = defaultGuide;
        mHasCustomSystemPrompt = false;
    } else {
        mHasCustomSystemPrompt = true;
    }
    saveSharedSettings();

    for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
        if (auto *p = it.value()) {
            const bool syncProfile = activeDefaultChanged && (p == activePane());
            p->applySharedSettings(d->settings, mHasCustomSystemPrompt, syncProfile);
        }
    }
}

void AiChatDockWidget::onPaneStatusChanged(const QString &)
{
    updateHeaderBar();
    if (mSessionsPopup && mSessionsPopup->isVisible()) {
        refreshSessionsUi(false);
    }
}

void AiChatDockWidget::onPaneSessionPersisted(const QString &)
{
    if (mSessionsPopup && mSessionsPopup->isVisible()) {
        // Never force a synchronous DB SELECT on the GUI thread when a live session finishes an async save;
        // live panes are already reflected in RAM at the top of the list!
        refreshSessionsUi(false);
    } else {
        updateHeaderBar();
    }
}

void AiChatDockWidget::onPaneGlobalPrefsChanged(const QString &activeProfileId,
                                                AiExecutionMode execMode,
                                                AiReasoningEffort reasoning,
                                                AiToolScope scope,
                                                bool economyMode)
{
    if (!activeProfileId.isEmpty()) {
        for (int i = 0; i < d->settings.profiles.size(); ++i) {
            if (d->settings.profiles[i].id == activeProfileId) {
                d->settings.activeProfileIndex = i;
                break;
            }
        }
    }
    d->executionMode = execMode;
    d->settings.reasoningEffort = reasoning;
    d->settings.toolScope = scope;
    d->settings.economyMode = economyMode;
    saveSharedSettings();
}

void AiChatDockWidget::onPaneFontSizeDeltaRequested(int delta)
{
    const int next = qBound(7, d->settings.chatFontPointSize + delta, 18);
    if (next == d->settings.chatFontPointSize) return;
    d->settings.chatFontPointSize = next;
    saveSharedSettings();
    for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
        if (auto *p = it.value()) {
            p->applySharedSettings(d->settings, mHasCustomSystemPrompt, false);
        }
    }
}

void AiChatDockWidget::startHeaderInlineRename()
{
    AiChatSessionPane *pane = activePane();
    if (!pane || !mHeaderTitleEdit || !mHeaderSelectorStack) return;
    mHeaderEditing = true;
    mHeaderTitleEdit->setText(pane->sessionTitle());
    mHeaderSelectorStack->setCurrentIndex(1);
    mHeaderTitleEdit->setFocus();
    mHeaderTitleEdit->selectAll();
}

void AiChatDockWidget::onHeaderTitleEditFinished()
{
    if (!mHeaderEditing) return;
    mHeaderEditing = false;
    if (mHeaderSelectorStack) mHeaderSelectorStack->setCurrentIndex(0);
    AiChatSessionPane *pane = activePane();
    if (!pane || !mHeaderTitleEdit) return;
    const QString newTitle = mHeaderTitleEdit->text().trimmed();
    if (!newTitle.isEmpty() && newTitle != pane->sessionTitle()) {
        onRenameSessionRequested(pane->sessionId(), newTitle);
    }
}

void AiChatDockWidget::syncHeaderSpinnerState()
{
    if (!mHeaderSpinnerTimer) return;
    if (!isVisible()) {
        if (mHeaderSpinnerTimer->isActive()) mHeaderSpinnerTimer->stop();
        return;
    }
    bool anyBusy = false;
    for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
        if (it.value() && it.value()->isBusy()) {
            anyBusy = true;
            break;
        }
    }
    if (anyBusy && !mHeaderSpinnerTimer->isActive()) {
        mHeaderSpinnerTimer->start();
    } else if (!anyBusy && mHeaderSpinnerTimer->isActive()) {
        mHeaderSpinnerTimer->stop();
    }
}

void AiChatDockWidget::updateHeaderBar()
{
    if (!mSessionSelectorBtn) return;

    syncHeaderSpinnerState();

    AiChatSessionPane *pane = activePane();
    const QString rawTitle = pane ? pane->sessionTitle() : tr("Новая сессия");
    const bool curRunning = (pane && pane->isBusy());
    const QString spinGlyph = headerSpinnerGlyphAt(mHeaderSpinnerFrame);

    QString curIcon = QStringLiteral("💬");
    if (pane) {
        if (curRunning) curIcon = spinGlyph;
        else if (pane->stagedActionsCount() > 0) curIcon = QStringLiteral("📝");
        else if (pane->isWaitingUserChoice()) curIcon = QStringLiteral("❓");
        else if (pane->hasLastError()) curIcon = QStringLiteral("⚠");
    }

    int bgRunning = 0;
    int bgAttention = 0;
    for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
        AiChatSessionPane *p = it.value();
        if (!p || p->sessionId() == mActiveSessionId) continue;
        if (p->isBusy()) ++bgRunning;
        else if (p->stagedActionsCount() > 0 || p->isWaitingUserChoice() || p->hasUnreadUpdate()) ++bgAttention;
    }

    QString curElapsedPart;
    if (curRunning) {
        const int secs = pane->busyElapsedSeconds();
        const QString tStr = secs >= 60
            ? tr("%1м%2с").arg(secs / 60).arg(secs % 60, 2, 10, QLatin1Char('0'))
            : tr("%1с").arg(secs);
        curElapsedPart = QStringLiteral(" · ") + tStr;
    }

    const int bgTotal = bgRunning + bgAttention;
    QString suffix = curElapsedPart;
    if (bgRunning > 0) {
        suffix = curElapsedPart + tr("  · %1 +%2").arg(spinGlyph).arg(bgTotal);
    } else if (bgAttention > 0) {
        suffix = curElapsedPart + tr("  · ● +%1").arg(bgAttention);
    }

    mSessionSelectorBtn->setDisplayState(curIcon, rawTitle, suffix, curRunning, bgTotal > 0);

    QString tip = tr("Текущая сессия: %1%2\nНажмите, чтобы открыть список сессий")
                      .arg(rawTitle, curRunning ? tr(" (выполняется)") : QString());
    if (bgTotal > 0) {
        tip += tr("\nВ фоне: выполняется — %1, ожидают внимания — %2").arg(bgRunning).arg(bgAttention);
    }
    if (tip != mLastHeaderTooltip) {
        mLastHeaderTooltip = tip;
        mSessionSelectorBtn->setToolTip(tip);
    }
}

void AiChatDockWidget::emitActiveSessionFiles()
{
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        emit activeSessionFilesChanged(QStringList(), QList<QPair<QString, QString>>());
        return;
    }
    emit activeSessionFilesChanged(pane->attachedLocalFiles(), pane->generatedArtifactFiles());
}

void AiChatDockWidget::emitActiveProjectTwinStatus()
{
    AiChatSessionPane *pane = activePane();
    if (!pane) {
        emit activeProjectTwinStatusChanged(QString(), QString(), false, false, QString());
        return;
    }
    bool hasTwin = false;
    bool inSync = false;
    QString tip;
    QString folder;
    const QString summary = pane->currentProjectTwinSummary(&hasTwin, &inSync, &tip, &folder);
    emit activeProjectTwinStatusChanged(summary, tip, hasTwin, inSync, folder);
}

void AiChatDockWidget::refreshSessionsUi(bool forceReloadStore)
{
    QList<AiSessionListItemData> merged;
    QSet<QString> seenIds;

    // 1. Live panes first (sorted by priority: running -> waiting -> unread -> active -> recent)
    for (const QString &id : mLivePaneMru) {
        AiChatSessionPane *p = mLivePanes.value(id, nullptr);
        if (!p) continue;
        if (id != mActiveSessionId && !p->hasUserMessages() && !p->isBusy() && p->stagedActionsCount() == 0) {
            continue;
        }
        merged.append(p->liveSummaryData(id == mActiveSessionId));
        seenIds.insert(id);
    }

    auto priorityScore = [](const AiSessionListItemData &d) -> int {
        if (d.isRunning) return 0;
        if (d.isWaitingPlan || d.isWaitingChoice) return 1;
        if (d.hasUnread) return 2;
        if (d.isActiveSelected) return 3;
        return 4;
    };
    std::stable_sort(merged.begin(), merged.end(), [&](const AiSessionListItemData &a, const AiSessionListItemData &b) {
        const int pa = priorityScore(a);
        const int pb = priorityScore(b);
        if (pa != pb) return pa < pb;
        return a.updatedAt > b.updatedAt;
    });

    // 2. Historical saved sessions from AiSessionStore (fast cached index)
    const QList<AiSessionSummary> stored = AiSessionStore::listSessions(forceReloadStore);
    for (const auto &s : stored) {
        if (seenIds.contains(s.id)) continue;
        seenIds.insert(s.id);
        AiSessionListItemData d;
        d.id = s.id;
        d.title = s.title;
        d.projectId = s.projectId;
        d.updatedAt = s.updatedAt.isValid() ? s.updatedAt : s.createdAt;
        d.messageCount = s.messageCount;
        merged.append(d);
    }

    if (mSessionsListWidget) {
        mSessionsListWidget->setSessions(merged);
    }
    updateHeaderBar();
}

void AiChatDockWidget::applyTheme()
{
    const bool dark = isDarkTheme();
    if (mSessionSelectorBtn) mSessionSelectorBtn->setDarkTheme(dark);
    if (mSessionsListWidget) mSessionsListWidget->setDarkTheme(dark);
    if (mSchedulesPanel) mSchedulesPanel->setDarkTheme(dark);
    if (mScheduleBanner) mScheduleBanner->setDarkTheme(dark);
    if (mScheduleToast) mScheduleToast->setDarkTheme(dark);

    if (mSessionsPopup) {
        mSessionsPopup->setStyleSheet(dark
            ? QStringLiteral("QFrame#aiSessionsPopupFrame { background-color: #161b22; border: 1px solid #3b82f6; border-radius: 8px; }")
            : QStringLiteral("QFrame#aiSessionsPopupFrame { background-color: #f8fafc; border: 1px solid #94a3b8; border-radius: 8px; }"));
    }
    if (mSchedulesPopup) {
        mSchedulesPopup->setStyleSheet(dark
            ? QStringLiteral("QFrame#aiSchedulesPopupFrame { background-color: #161b22; border: 1px solid #3b82f6; border-radius: 8px; }")
            : QStringLiteral("QFrame#aiSchedulesPopupFrame { background-color: #f8fafc; border: 1px solid #94a3b8; border-radius: 8px; }"));
    }

    if (mHeaderBar) {
        if (dark) {
            mHeaderBar->setStyleSheet(QStringLiteral(
                "QWidget#aiSessionHeaderBar { background-color: #161b22; border-bottom: 1px solid #30363d; }"
                "QPushButton#aiSessionSelectorBtn { text-align: left; font-weight: bold; font-size: 8.5pt; color: #f1f5f9; "
                "  background-color: #21262d; border: 1px solid #30363d; border-radius: 5px; padding: 0px 8px; }"
                "QPushButton#aiSessionSelectorBtn:hover { background-color: #30363d; border-color: #4b5563; }"
                "QPushButton#aiSessionSelectorBtn[hasBgActivity=\"true\"] { border-color: #3b82f6; background-color: #1b2a42; }"
                "QPushButton#aiSessionSelectorBtn[isCurrentRunning=\"true\"] { border-color: #3b82f6; background-color: #172554; color: #93c5fd; }"
                "QLineEdit#aiHeaderTitleEdit { background-color: #0d1117; color: #f1f5f9; border: 1px solid #3b82f6; border-radius: 5px; padding: 0px 7px; font-size: 8.5pt; font-weight: bold; }"
                "QToolButton#aiHeaderIconBtn { border: 1px solid #30363d; border-radius: 5px; "
                "  background-color: #21262d; color: #e2e8f0; font-size: 9pt; padding: 0px 3px; }"
                "QToolButton#aiHeaderIconBtn::menu-indicator { image: none; width: 0px; }"
                "QToolButton#aiHeaderIconBtn:hover { background-color: #30363d; border-color: #4b5563; color: #ffffff; }"
                "QToolButton#aiHeaderSchedBtn { border: 1px solid #30363d; border-radius: 5px; "
                "  background-color: #21262d; color: #e2e8f0; font-size: 8.5pt; padding: 0px 5px; }"
                "QToolButton#aiHeaderSchedBtn:hover { background-color: #30363d; border-color: #4b5563; color: #ffffff; }"
                "QToolButton#aiHeaderSchedBtn[hasActiveSchedules=\"true\"] { border-color: #3b82f6; background-color: #172554; color: #93c5fd; font-weight: bold; }"
                "QToolButton#aiHeaderPreviewBtn { border: 1px solid #30363d; border-radius: 5px; "
                "  background-color: #21262d; color: #e2e8f0; font-size: 8.5pt; padding: 0px 6px; }"
                "QToolButton#aiHeaderPreviewBtn:hover { background-color: #30363d; border-color: #4b5563; color: #ffffff; }"
                "QToolButton#aiHeaderPreviewBtn[hasPreviewFiles=\"true\"] { border-color: #388bfd; color: #93c5fd; }"
                "QToolButton#aiHeaderPreviewBtn:checked { border-color: #3b82f6; background-color: #172554; color: #93c5fd; font-weight: bold; }"
                "QToolButton#aiHeaderNewBtn { border: 1px solid #388bfd; border-radius: 5px; "
                "  background-color: #1f6feb; color: #ffffff; font-weight: bold; font-size: 10pt; padding: 0px; }"
                "QToolButton#aiHeaderNewBtn:hover { background-color: #388bfd; }"
                "QPushButton#aiHeaderMenuBtn { min-width: 0px; padding: 0px 16px 0px 7px; font-size: 8.5pt; "
                "  background-color: #21262d; color: #e2e8f0; border: 1px solid #30363d; border-radius: 5px; }"
                "QPushButton#aiHeaderMenuBtn:hover { background-color: #30363d; border-color: #4b5563; }"
                "QPushButton#aiHeaderMenuBtn::menu-indicator { subcontrol-position: right center; subcontrol-origin: padding; right: 5px; }"));
        } else {
            mHeaderBar->setStyleSheet(QStringLiteral(
                "QWidget#aiSessionHeaderBar { background-color: #f8fafc; border-bottom: 1px solid #e2e8f0; }"
                "QPushButton#aiSessionSelectorBtn { text-align: left; font-weight: bold; font-size: 8.5pt; color: #1e293b; "
                "  background-color: #ffffff; border: 1px solid #cbd5e1; border-radius: 5px; padding: 0px 8px; }"
                "QPushButton#aiSessionSelectorBtn:hover { background-color: #f1f5f9; border-color: #94a3b8; }"
                "QPushButton#aiSessionSelectorBtn[hasBgActivity=\"true\"] { border-color: #2563eb; background-color: #eff6ff; }"
                "QPushButton#aiSessionSelectorBtn[isCurrentRunning=\"true\"] { border-color: #2563eb; background-color: #eff6ff; color: #1d4ed8; }"
                "QLineEdit#aiHeaderTitleEdit { background-color: #ffffff; color: #0f172a; border: 1px solid #2563eb; border-radius: 5px; padding: 0px 7px; font-size: 8.5pt; font-weight: bold; }"
                "QToolButton#aiHeaderIconBtn { border: 1px solid #cbd5e1; border-radius: 5px; "
                "  background-color: #ffffff; color: #334155; font-size: 9pt; padding: 0px 3px; }"
                "QToolButton#aiHeaderIconBtn::menu-indicator { image: none; width: 0px; }"
                "QToolButton#aiHeaderIconBtn:hover { background-color: #e2e8f0; border-color: #94a3b8; color: #0f172a; }"
                "QToolButton#aiHeaderSchedBtn { border: 1px solid #cbd5e1; border-radius: 5px; "
                "  background-color: #ffffff; color: #334155; font-size: 8.5pt; padding: 0px 5px; }"
                "QToolButton#aiHeaderSchedBtn:hover { background-color: #e2e8f0; border-color: #94a3b8; color: #0f172a; }"
                "QToolButton#aiHeaderSchedBtn[hasActiveSchedules=\"true\"] { border-color: #2563eb; background-color: #eff6ff; color: #1d4ed8; font-weight: bold; }"
                "QToolButton#aiHeaderPreviewBtn { border: 1px solid #cbd5e1; border-radius: 5px; "
                "  background-color: #ffffff; color: #334155; font-size: 8.5pt; padding: 0px 6px; }"
                "QToolButton#aiHeaderPreviewBtn:hover { background-color: #e2e8f0; border-color: #94a3b8; color: #0f172a; }"
                "QToolButton#aiHeaderPreviewBtn[hasPreviewFiles=\"true\"] { border-color: #2563eb; color: #1d4ed8; }"
                "QToolButton#aiHeaderPreviewBtn:checked { border-color: #2563eb; background-color: #eff6ff; color: #1d4ed8; font-weight: bold; }"
                "QToolButton#aiHeaderNewBtn { border: 1px solid #1d4ed8; border-radius: 5px; "
                "  background-color: #2563eb; color: #ffffff; font-weight: bold; font-size: 10pt; padding: 0px; }"
                "QToolButton#aiHeaderNewBtn:hover { background-color: #1d4ed8; }"
                "QPushButton#aiHeaderMenuBtn { min-width: 0px; padding: 0px 16px 0px 7px; font-size: 8.5pt; "
                "  background-color: #ffffff; color: #334155; border: 1px solid #cbd5e1; border-radius: 5px; }"
                "QPushButton#aiHeaderMenuBtn:hover { background-color: #e2e8f0; border-color: #94a3b8; }"
                "QPushButton#aiHeaderMenuBtn::menu-indicator { subcontrol-position: right center; subcontrol-origin: padding; right: 5px; }"));
        }
    }

    updatePreviewButtonVisuals();
    if (mNewSessionBtn) {
        mNewSessionBtn->setIcon(AiDialogTheme::icon(AiIcon::Plus, QColor(QStringLiteral("#ffffff")), 14));
    }
    if (mMoreBtn) {
        mMoreBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::MoreHorizontal, dark, false, 14));
    }
    if (mSettingsBtn) {
        mSettingsBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Settings, dark, false, 14));
    }
    if (mSchedulesBtn) {
        const QColor clkCol = (activeSchedulesCount() > 0)
            ? (dark ? QColor(QStringLiteral("#93c5fd")) : QColor(QStringLiteral("#1d4ed8")))
            : (dark ? QColor(QStringLiteral("#cbd5e1")) : QColor(QStringLiteral("#475569")));
        mSchedulesBtn->setIcon(AiDialogTheme::icon(AiIcon::Clock, clkCol, 13));
    }

    for (auto it = mLivePanes.cbegin(); it != mLivePanes.cend(); ++it) {
        if (auto *p = it.value()) p->applyThemeAndFont();
    }
}

// ============================================================================
// Schedules (Cron) UI, Popup Management & Automated Dialog Reveal Machinery
// ============================================================================

int AiChatDockWidget::activeSchedulesCount() const
{
    return mScheduler ? mScheduler->activeTaskCount() : 0;
}

void AiChatDockWidget::openSchedulesManagerDialog()
{
    if (!mScheduler) return;
    if (mSchedulesPopup && mSchedulesPopup->isVisible()) mSchedulesPopup->hide();
    if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();

    QWidget *parentWin = isVisible() ? static_cast<QWidget *>(this) : window();
    AiSchedulesDialog dlg(mScheduler, isDarkTheme(), parentWin);
    connect(&dlg, &AiSchedulesDialog::openSessionRequested, this, [this](const QString &sid) {
        revealSession(sid, true);
    });
    dlg.exec();
    refreshSchedulesUi();
}

void AiChatDockWidget::revealSession(const QString &sessionId, bool activateMainWindow)
{
    if (mSchedulesPopup && mSchedulesPopup->isVisible()) mSchedulesPopup->hide();
    if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();

    if (activateMainWindow) {
        if (QWidget *win = window()) {
            if (win->isMinimized()) win->showNormal();
            win->show();
            win->raise();
            win->activateWindow();
        }
    }

    if (isFloating() && isMinimized()) {
        showNormal();
    }
    if (!isVisible()) {
        show();
    }
    raise();

    if (!sessionId.trimmed().isEmpty()) {
        onSessionActivated(sessionId);
    }
    if (mScheduleBanner) {
        mScheduleBanner->clearAlert();
    }
}

void AiChatDockWidget::onToggleSchedulesPopup()
{
    if (!mSchedulesPopup || !mSchedulesBtn) return;
    if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();
    if (mSchedulesPopup->isVisible()) {
        mSchedulesPopup->hide();
        return;
    }

    refreshSchedulesUi();

    const int popupW = qBound(340, mHeaderBar ? (mHeaderBar->width() - 8) : 400, 520);
    const int popupH = 410;
    mSchedulesPopup->resize(popupW, popupH);

    QPoint globalPos = mSchedulesBtn->mapToGlobal(QPoint(mSchedulesBtn->width() - popupW, mSchedulesBtn->height() + 3));
    if (QScreen *scr = QGuiApplication::screenAt(mSchedulesBtn->mapToGlobal(QPoint(0, 0)))) {
        const QRect avail = scr->availableGeometry();
        if (globalPos.x() < avail.left()) globalPos.setX(avail.left() + 4);
        if (globalPos.x() + popupW > avail.right()) {
            globalPos.setX(qMax(avail.left(), avail.right() - popupW));
        }
        if (globalPos.y() + popupH > avail.bottom()) {
            const int aboveY = mSchedulesBtn->mapToGlobal(QPoint(0, 0)).y() - popupH - 3;
            if (aboveY >= avail.top()) {
                globalPos.setY(aboveY);
            } else {
                globalPos.setY(qMax(avail.top(), avail.bottom() - popupH));
            }
        }
    }
    mSchedulesPopup->move(globalPos);
    mSchedulesPopup->show();
    mSchedulesPopup->raise();
}

void AiChatDockWidget::onCreateScheduleRequested()
{
    if (!mScheduler) return;
    if (mSchedulesPopup && mSchedulesPopup->isVisible()) mSchedulesPopup->hide();

    AiScheduledTask init;
    init.cronExpr = QStringLiteral("0 12 * * *");
    if (auto *p = activePane(); p && p->sessionProjectId() > 0) {
        init.projectId = p->sessionProjectId();
    }
    AiScheduleEditDialog dlg(init, true, isDarkTheme(), this);
    if (dlg.exec() != QDialog::Accepted) return;

    QString err;
    if (!mScheduler->addTask(dlg.resultTask(), &err)) {
        QMessageBox::warning(this, tr("Ошибка создания расписания"), err);
    }
}

void AiChatDockWidget::onEditScheduleRequested(const QString &taskId)
{
    if (!mScheduler) return;
    if (mSchedulesPopup && mSchedulesPopup->isVisible()) mSchedulesPopup->hide();

    AiScheduledTask existing;
    if (!mScheduler->findTask(taskId, existing)) return;

    AiScheduleEditDialog dlg(existing, false, isDarkTheme(), this);
    if (dlg.exec() != QDialog::Accepted) return;

    QString err;
    if (!mScheduler->updateTask(dlg.resultTask(), &err)) {
        QMessageBox::warning(this, tr("Ошибка обновления расписания"), err);
    }
}

void AiChatDockWidget::onToggleScheduleEnabledRequested(const QString &taskId, bool enabled)
{
    if (!mScheduler) return;
    QString err;
    if (!mScheduler->setTaskEnabled(taskId, enabled, &err)) {
        if (mSchedulesPopup && mSchedulesPopup->isVisible()) mSchedulesPopup->hide();
        QMessageBox::warning(this, tr("Расписание ИИ"), err);
    }
}

void AiChatDockWidget::onRunScheduleNowRequested(const QString &taskId)
{
    if (!mScheduler) return;
    if (mSchedulesPopup && mSchedulesPopup->isVisible()) mSchedulesPopup->hide();
    QString err;
    if (!mScheduler->triggerTaskNow(taskId, &err)) {
        QMessageBox::warning(this, tr("Запуск расписания"), err);
    }
}

void AiChatDockWidget::onDeleteScheduleRequested(const QString &taskId)
{
    if (!mScheduler) return;
    if (mSchedulesPopup && mSchedulesPopup->isVisible()) mSchedulesPopup->hide();

    AiScheduledTask existing;
    if (!mScheduler->findTask(taskId, existing)) return;

    const auto ans = QMessageBox::question(
        this,
        tr("Удалить расписание?"),
        tr("Удалить расписание «%1» (%2)?").arg(existing.title, existing.humanSchedule()),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes) return;

    QString err;
    if (!mScheduler->removeTask(taskId, &err)) {
        QMessageBox::warning(this, tr("Ошибка удаления расписания"), err);
    }
}

void AiChatDockWidget::refreshSchedulesUi()
{
    if (!mScheduler) return;

    const QList<AiScheduledTask> all = mScheduler->tasks();
    const int activeCnt = mScheduler->activeTaskCount();
    const QDateTime now = QDateTime::currentDateTime();

    if (mSchedulesPanel) {
        mSchedulesPanel->setSchedules(all);
    }

    AiScheduledTask nearest;
    QDateTime nearestWhen;
    const bool hasNearest = mScheduler->nextUpcomingTask(nearest, nearestWhen, now);

    if (mSchedulesBtn) {
        const bool dark = isDarkTheme();
        mSchedulesBtn->setVisible(activeCnt > 0);
        mSchedulesBtn->setText(activeCnt > 0 ? QString::number(activeCnt) : QString());
        const QColor clkCol = (activeCnt > 0)
            ? (dark ? QColor(QStringLiteral("#93c5fd")) : QColor(QStringLiteral("#1d4ed8")))
            : (dark ? QColor(QStringLiteral("#cbd5e1")) : QColor(QStringLiteral("#475569")));
        mSchedulesBtn->setIcon(AiDialogTheme::icon(AiIcon::Clock, clkCol, 13));
        const bool prevActiveProp = mSchedulesBtn->property("hasActiveSchedules").toBool();
        const bool nextActiveProp = (activeCnt > 0);
        if (prevActiveProp != nextActiveProp) {
            mSchedulesBtn->setProperty("hasActiveSchedules", nextActiveProp);
            mSchedulesBtn->style()->unpolish(mSchedulesBtn);
            mSchedulesBtn->style()->polish(mSchedulesBtn);
        }

        if (activeCnt == 0) {
            mSchedulesBtn->setToolTip(tr("Расписание автоматических задач ИИ (нет активных)"));
        } else {
            QStringList lines;
            lines << tr("Активных расписаний ИИ: %1").arg(activeCnt);
            for (const AiScheduledTask &t : all) {
                if (!t.enabled) continue;
                lines << QStringLiteral("• %1 — %2 (след.: %3)")
                             .arg(t.title, t.humanSchedule(), t.humanNextRun(now));
            }
            lines << tr("Нажмите, чтобы просмотреть, изменить или удалить расписание");
            mSchedulesBtn->setToolTip(lines.join(QLatin1Char('\n')));
        }
    }

    if (mScheduleBanner) {
        mScheduleBanner->setActiveSchedulesSummary(
            activeCnt,
            hasNearest ? nearest.id : QString(),
            hasNearest ? nearest.title : QString(),
            hasNearest ? nearest.humanNextRun(now) : QString());
    }

    if (mSchedulesRefreshTimer) {
        if (activeCnt > 0 && !mSchedulesRefreshTimer->isActive()) {
            mSchedulesRefreshTimer->start();
        } else if (activeCnt == 0 && mSchedulesRefreshTimer->isActive()) {
            mSchedulesRefreshTimer->stop();
        }
    }
}

void AiChatDockWidget::onScheduledTaskTriggered(const AiScheduledTask &task)
{
    // 1. Select or create dedicated session pane (never clobber an active busy chat or unsent draft!)
    AiChatSessionPane *targetPane = nullptr;
    if (task.sessionMode == AiScheduleSessionMode::ReuseSession && !task.lastSessionId.isEmpty()) {
        if (auto *live = mLivePanes.value(task.lastSessionId, nullptr)) {
            if (!live->isBusy()) targetPane = live;
        } else {
            QJsonObject probe;
            if (AiSessionStore::loadSession(task.lastSessionId, probe)) {
                targetPane = createSessionPane(task.lastSessionId);
            }
        }
    }
    if (!targetPane) {
        targetPane = createSessionPane();
        const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("dd.MM HH:mm"));
        targetPane->renameSessionTitle(QStringLiteral("⏰ %1 · %2").arg(task.title, stamp));
    }

    if (mScheduler) {
        mScheduler->markTaskRunBoundSession(task.id, targetPane->sessionId());
    }

    const bool dockWasHidden = !isVisible();
    AiChatSessionPane *curPane = activePane();
    const bool userBusyInOtherPane = !dockWasHidden && curPane && curPane != targetPane &&
                                     (curPane->hasUnsentDraft() || curPane->isBusy());
    QWidget *topWin = window();
    const bool appInBackground = topWin && (!topWin->isActiveWindow() || topWin->isMinimized());

    // 2. Dialog reveal / presentation machinery
    const AiScheduleRevealDecision dec = AiScheduleRevealDecision::forTrigger(
        task.revealMode, dockWasHidden, userBusyInOtherPane, appInBackground);

    if (dec.openDock) {
        if (isFloating() && isMinimized()) {
            showNormal();
        }
        if (!isVisible()) {
            show();
        }
        raise();
    }
    if (dec.switchToSession) {
        if (mSchedulesPopup && mSchedulesPopup->isVisible()) mSchedulesPopup->hide();
        if (mSessionsPopup && mSessionsPopup->isVisible()) mSessionsPopup->hide();
        switchToPane(targetPane);
    }
    if (dec.showBannerAlert && mScheduleBanner) {
        mScheduleBanner->showAlert(
            AiScheduleBannerWidget::AlertKind::Triggered,
            task.revealMode == AiScheduleRevealMode::BackgroundBadge
                ? tr("В фоне запущено расписание: «%1»").arg(task.title)
                : tr("Запущено по расписанию: «%1»").arg(task.title),
            targetPane->sessionId());
    }
    if (dec.alertTaskbar && topWin) {
        QApplication::alert(topWin, 0);
    }
    if (dec.showToast && mScheduleToast) {
        mScheduleToast->showNotification(
            AiScheduleToast::Kind::Triggered,
            task.title,
            tr("Выполняется по расписанию (%1). Нажмите, чтобы перейти к диалогу.").arg(task.humanSchedule()),
            targetPane->sessionId(),
            topWin);
    }

    // 3. Launch the scheduled prompt in targetPane
    targetPane->launchScheduledPrompt(task.id, task.title, task.humanSchedule(), task.prompt, task.projectId);
    refreshSessionsUi(false);
    refreshSchedulesUi();
}

void AiChatDockWidget::onPaneScheduledRunFinished(const QString &scheduleId,
                                                  const QString &sessionId,
                                                  bool ok,
                                                  const QString &previewOrError)
{
    AiScheduledTask task;
    const bool known = mScheduler && mScheduler->findTask(scheduleId, task);
    if (mScheduler) {
        mScheduler->markTaskRunFinished(scheduleId, sessionId, ok, previewOrError);
    }

    const QString title = known ? task.title : tr("Задача по расписанию");
    QWidget *topWin = window();
    const bool appInBackground = topWin && (!topWin->isActiveWindow() || topWin->isMinimized());
    const bool userViewingThisNow =
        isVisible() && (mActiveSessionId == sessionId) && !appInBackground;

    const AiScheduleRevealMode mode = known ? task.revealMode : AiScheduleRevealMode::OpenAndFocus;
    const AiScheduleRevealDecision dec = AiScheduleRevealDecision::forCompletion(
        mode, userViewingThisNow, isVisible(), appInBackground);

    if (dec.showBannerAlert && mScheduleBanner) {
        mScheduleBanner->showAlert(
            ok ? AiScheduleBannerWidget::AlertKind::CompletedOk
               : AiScheduleBannerWidget::AlertKind::CompletedError,
            ok ? tr("Готов отчёт по расписанию: «%1»").arg(title)
               : tr("Ошибка расписания: «%1»").arg(title),
            sessionId);
    }
    if (dec.openDock) {
        if (isFloating() && isMinimized()) showNormal();
        show();
        raise();
    }
    if (dec.alertTaskbar && topWin) {
        QApplication::alert(topWin, 0);
    }
    if (dec.showToast && mScheduleToast) {
        const QString body = previewOrError.trimmed().isEmpty()
            ? (ok ? tr("Выполнение завершено. Нажмите «Открыть чат», чтобы посмотреть результат.")
                  : tr("Произошла ошибка. Нажмите «Открыть чат», чтобы посмотреть детали."))
            : previewOrError;
        mScheduleToast->showNotification(
            ok ? AiScheduleToast::Kind::CompletedOk : AiScheduleToast::Kind::CompletedError,
            title,
            body,
            sessionId,
            topWin);
    }

    refreshSessionsUi(false);
    refreshSchedulesUi();
}
