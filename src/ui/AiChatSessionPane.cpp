#include "AiChatSessionPane.h"
#include "AiRuntimeTelemetry.h"
#include <algorithm>
#include "AiChatSessionPaneInternal.h"
#include "AiFileBoundaryPolicy.h"
#include "AiDialogTheme.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiSpecialistDelegator.h"
#include "AiAgentService.h"
#include "AiAgentTelemetryBar.h"
#include "AiQualityBar.h"
#include "AiQualityObserver.h"
#include "AiStageProgressPanel.h"
#include "AiPromptLibraryDialog.h"
#include "AiBridgeServer.h"
#include "AiCadOfficeEngine.h"
#include "AiCliSubscriptionBackend.h"
#include "AiContextCompactor.h"
#include "AiDomainGuide.h"
#include "AiDrawingMarkupDialog.h"
#include "AiDwgEngine.h"
#include "AiEvalDialog.h"
#include "AiHostBridge.h"
#include "AiIfc3dViewerWidget.h"
#include "AiImageViewerDialog.h"
#include "AiMarkdownViewer.h"
#include "AiOfficeStudioWidget.h"
#include "AiPlanReviewDialog.h"
#include "AiSessionStore.h"
#include "AiSettingsDialog.h"
#include "AiToolCancellation.h"
#include "AiTranscriptRenderer.h"
#include "AiWebTools.h"
#include "runtime/AiSpecialistDelegator.h"
#include "security/AiOutboundEgressGate.h"
#include "security/AiSecurityAuditCenter.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiProjectTwinSync.h"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLibrary>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPdfDocument>
#include <QPen>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QSharedPointer>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionComboBox>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextList>
#include <QTextTable>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QUrlQuery>
#include <QUuid>
#include <QVBoxLayout>

#include <cmath>

using namespace AiChatPaneInternal;

namespace {

class ChatInputEdit : public QPlainTextEdit
{
public:
    explicit ChatInputEdit(std::function<void()> onSubmit,
                           std::function<void(const QStringList &)> onFilesPasted,
                           QWidget *parent = nullptr)
        : QPlainTextEdit(parent)
        , mOnSubmit(std::move(onSubmit))
        , mOnFilesPasted(std::move(onFilesPasted))
    {}

protected:
    void keyPressEvent(QKeyEvent *e) override
    {
        if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) &&
            !(e->modifiers() & Qt::ShiftModifier)) {
            if (mOnSubmit) {
                mOnSubmit();
            }
            return;
        }
        QPlainTextEdit::keyPressEvent(e);
    }

    bool canInsertFromMimeData(const QMimeData *source) const override
    {
        if (source && (source->hasImage() || source->hasUrls())) {
            return true;
        }
        return QPlainTextEdit::canInsertFromMimeData(source);
    }

    void insertFromMimeData(const QMimeData *source) override
    {
        if (source && source->hasImage()) {
            const QImage img = qvariant_cast<QImage>(source->imageData());
            if (!img.isNull()) {
                const QString dirPath = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                                            .filePath(AiHostRegistry::identity().appDataSubdir + QStringLiteral("/clipboard"));
                QDir().mkpath(dirPath);
                const QString outPath = QDir(dirPath).filePath(
                    QStringLiteral("screenshot_%1_%2.png")
                        .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss")),
                             QUuid::createUuid().toString(QUuid::Id128).left(4)));
                if (img.save(outPath, "PNG") && mOnFilesPasted) {
                    mOnFilesPasted(QStringList{outPath});
                    return;
                }
            }
        }
        if (source && source->hasUrls()) {
            QStringList localPaths;
            for (const QUrl &u : source->urls()) {
                if (u.isLocalFile()) {
                    const QString lp = u.toLocalFile();
                    const QFileInfo fi(lp);
                    if (fi.exists() && (fi.isFile() || fi.isDir())) localPaths.append(lp);
                }
            }
            if (!localPaths.isEmpty() && mOnFilesPasted) {
                mOnFilesPasted(localPaths);
                return;
            }
        }
        QPlainTextEdit::insertFromMimeData(source);
    }

private:
    std::function<void()> mOnSubmit;
    std::function<void(const QStringList &)> mOnFilesPasted;
};

// Full-width clickable choice card with true word wrapping (never truncates long option text)
class WrappingChoiceItem : public QFrame
{
public:
    WrappingChoiceItem(const QString &text,
                       bool checkable,
                       std::function<void()> onClicked,
                       QWidget *parent = nullptr)
        : QFrame(parent)
        , mOnClicked(std::move(onClicked))
    {
        setObjectName(QStringLiteral("aiChoiceItem"));
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);

        auto *lay = new QHBoxLayout(this);
        lay->setContentsMargins(8, 5, 8, 5);
        lay->setSpacing(6);

        if (checkable) {
            mCheckBox = new QCheckBox(this);
            mCheckBox->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
            setProperty("checked", false);
            connect(mCheckBox, &QCheckBox::toggled, this, [this](bool checked) {
                setProperty("checked", checked);
                if (style()) {
                    style()->unpolish(this);
                    style()->polish(this);
                }
            });
            lay->addWidget(mCheckBox, 0, Qt::AlignTop);
        } else {
            auto *arrow = new QLabel(QStringLiteral("▸"), this);
            arrow->setObjectName(QStringLiteral("aiChoiceArrow"));
            arrow->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
            arrow->setAttribute(Qt::WA_TransparentForMouseEvents);
            lay->addWidget(arrow, 0, Qt::AlignTop);
        }

        auto *lbl = new QLabel(text, this);
        lbl->setObjectName(QStringLiteral("aiChoiceText"));
        lbl->setWordWrap(true);
        lbl->setTextFormat(Qt::PlainText);
        lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        lbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        lbl->setAttribute(Qt::WA_TransparentForMouseEvents);
        lay->addWidget(lbl, 1);
    }

    QCheckBox *checkBox() const { return mCheckBox; }

protected:
    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos())) {
            if (mCheckBox) {
                mCheckBox->toggle();
            } else if (mOnClicked) {
                mOnClicked();
            }
            e->accept();
            return;
        }
        QFrame::mouseReleaseEvent(e);
    }

    void keyPressEvent(QKeyEvent *e) override
    {
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter || e->key() == Qt::Key_Space) {
            if (mCheckBox) {
                mCheckBox->toggle();
            } else if (mOnClicked) {
                mOnClicked();
            }
            e->accept();
            return;
        }
        QFrame::keyPressEvent(e);
    }

private:
    QCheckBox *mCheckBox = nullptr;
    std::function<void()> mOnClicked;
};

/// Custom vector-painted rounded QComboBox:
/// - Draws a crisp anti-aliased vector chevron (never depends on temp PNG files or broken QSS url() paths)
/// - Elides text cleanly right up to the chevron with zero wasted Windows native dead space on the right
class AiCleanComboBox : public QComboBox
{
public:
    explicit AiCleanComboBox(bool compactStyle, QWidget *parent = nullptr)
        : QComboBox(parent)
        , mCompact(compactStyle)
    {
        setCursor(Qt::PointingHandCursor);
    }

    void setDarkTheme(bool dark)
    {
        mDark = dark;
        update();
    }

    QSize sizeHint() const override
    {
        if (mCompact) {
            QFont f = font();
            f.setPointSizeF(mCompactFontPt);
            const QFontMetrics fm(f);
            int maxW = 40;
            for (int i = 0; i < count(); ++i) {
                maxW = qMax(maxW, fm.horizontalAdvance(itemText(i)));
            }
            return QSize(maxW + mLeftPad + mArrowZoneW + 4, height() > 0 ? height() : 22);
        }
        return QComboBox::sizeHint();
    }

    QSize minimumSizeHint() const override
    {
        if (mCompact) return sizeHint();
        return QSize(72, height() > 0 ? height() : 24);
    }

    void setCompactMetrics(double fontPt, int leftPad, int arrowZoneW, double radius)
    {
        mCompactFontPt = fontPt;
        mLeftPad = leftPad;
        mArrowZoneW = arrowZoneW;
        mRadius = radius;
        updateGeometry();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        QStyleOptionComboBox opt;
        initStyleOption(&opt);
        const bool hovered = (opt.state & QStyle::State_MouseOver) != 0;
        const bool popupOpen = (opt.state & QStyle::State_On) != 0;
        const bool enabled = isEnabled();

        QColor bg, bd, fg, chevCol;
        if (mDark) {
            if (!enabled) {
                bg = QColor(QStringLiteral("#161b22"));
                bd = QColor(QStringLiteral("#262e3a"));
                fg = QColor(QStringLiteral("#64748b"));
                chevCol = QColor(QStringLiteral("#475569"));
            } else if (popupOpen) {
                bg = QColor(QStringLiteral("#1e2d42"));
                bd = QColor(QStringLiteral("#3b82f6"));
                fg = QColor(QStringLiteral("#ffffff"));
                chevCol = QColor(QStringLiteral("#93c5fd"));
            } else if (hovered) {
                bg = mCompact ? QColor(QStringLiteral("#242c38")) : QColor(QStringLiteral("#29303a"));
                bd = QColor(QStringLiteral("#4b5563"));
                fg = QColor(QStringLiteral("#f8fafc"));
                chevCol = QColor(QStringLiteral("#cbd5e1"));
            } else {
                bg = mCompact ? QColor(QStringLiteral("#1a2029")) : QColor(QStringLiteral("#21262d"));
                bd = QColor(QStringLiteral("#30363d"));
                fg = mCompact ? QColor(QStringLiteral("#cbd5e1")) : QColor(QStringLiteral("#e2e8f0"));
                chevCol = QColor(QStringLiteral("#94a3b8"));
            }
        } else {
            if (!enabled) {
                bg = QColor(QStringLiteral("#f1f5f9"));
                bd = QColor(QStringLiteral("#e2e8f0"));
                fg = QColor(QStringLiteral("#94a3b8"));
                chevCol = QColor(QStringLiteral("#cbd5e1"));
            } else if (popupOpen) {
                bg = QColor(QStringLiteral("#eff6ff"));
                bd = QColor(QStringLiteral("#2563eb"));
                fg = QColor(QStringLiteral("#1d4ed8"));
                chevCol = QColor(QStringLiteral("#2563eb"));
            } else if (hovered) {
                bg = QColor(QStringLiteral("#f1f5f9"));
                bd = QColor(QStringLiteral("#94a3b8"));
                fg = QColor(QStringLiteral("#0f172a"));
                chevCol = QColor(QStringLiteral("#334155"));
            } else {
                bg = QColor(QStringLiteral("#f8fafc"));
                bd = QColor(QStringLiteral("#cbd5e1"));
                fg = mCompact ? QColor(QStringLiteral("#475569")) : QColor(QStringLiteral("#1e293b"));
                chevCol = QColor(QStringLiteral("#64748b"));
            }
        }

        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath path;
        path.addRoundedRect(r, mRadius, mRadius);
        p.fillPath(path, bg);
        p.setPen(QPen(bd, 1.0));
        p.drawPath(path);

        // Text — uses ALL available width right up to the chevron arrow!
        QFont f = font();
        f.setPointSizeF(mCompactFontPt);
        p.setFont(f);
        p.setPen(fg);
        const QRect textRect = rect().adjusted(mLeftPad, 0, -mArrowZoneW, 0);
        const QString elided = QFontMetrics(f).elidedText(currentText(), Qt::ElideRight, qMax(8, textRect.width()));
        p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, elided);

        // Crisp vector chevron arrow ∨ (points up when popup is open)
        const qreal cx = width() - (mArrowZoneW * 0.52);
        const qreal cy = height() * 0.5;
        const qreal dx = mCompact ? 3.2 : 3.6;
        const qreal dy = mCompact ? 1.8 : 2.1;
        QPen chevPen(chevCol, 1.55);
        chevPen.setCapStyle(Qt::RoundCap);
        chevPen.setJoinStyle(Qt::RoundJoin);
        p.setPen(chevPen);
        if (popupOpen) {
            p.drawLine(QPointF(cx - dx, cy + dy), QPointF(cx, cy - dy));
            p.drawLine(QPointF(cx, cy - dy), QPointF(cx + dx, cy + dy));
        } else {
            p.drawLine(QPointF(cx - dx, cy - dy), QPointF(cx, cy + dy));
            p.drawLine(QPointF(cx, cy + dy), QPointF(cx + dx, cy - dy));
        }
    }

private:
    bool mCompact = false;
    bool mDark = false;
    double mCompactFontPt = 8.5;
    int mLeftPad = 7;
    int mArrowZoneW = 18;
    double mRadius = 5.0;
};

} // namespace

AiChatSessionPane::AiChatSessionPane(AiAgentService *service,
                                     AiBridgeServer *bridge,
                                     const AiSettingsData &sharedSettings,
                                     bool hasCustomSystemPrompt,
                                     AiExecutionMode executionMode,
                                     const QString &existingSessionId,
                                     QWidget *parent)
    : QWidget(parent)
    , mService(service)
    , mBridge(bridge)
    , mLlmClient(new AiLlmClient(this))
    , mBgKbClient(new AiLlmClient(this))
    , mCompactClient(new AiLlmClient(this))
{
    AiDialogTheme::ensureFontFallbacks();
    setObjectName("AiChatSessionPane");
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    setMinimumWidth(220);

    connect(mLlmClient, &AiLlmClient::streamDelta, this, &AiChatSessionPane::onLlmStreamDelta);
    connect(mLlmClient, &AiLlmClient::streamReasoningDelta, this, &AiChatSessionPane::onLlmStreamReasoningDelta);
    connect(mLlmClient, &AiLlmClient::streamToolCallStarted, this, &AiChatSessionPane::onLlmStreamToolCallStarted);
    connect(mLlmClient, &AiLlmClient::retryScheduled, this,
            [this](int attempt, int maxAttempts, int delayMs, int statusCode, const QString & /*reason*/) {
        if (!mBusy) return;
        const double sec = qMax(1.0, delayMs / 1000.0);
        setBusyPhase(tr("HTTP %1 — повтор %2/%3 через %4 с…")
                         .arg(statusCode).arg(attempt).arg(maxAttempts)
                         .arg(QString::number(sec, 'f', sec < 10.0 ? 1 : 0)));
    });
    connect(mLlmClient, &AiLlmClient::chatFinished, this, &AiChatSessionPane::onLlmChatFinished);
    connect(mBgKbClient, &AiLlmClient::chatFinished, this, &AiChatSessionPane::onBgKnowledgeFinished);
    connect(mCompactClient, &AiLlmClient::chatFinished, this, &AiChatSessionPane::onSemanticCompactionFinished);

    mStreamRenderTimer = new QTimer(this);
    mStreamRenderTimer->setSingleShot(true);
    mStreamRenderTimer->setInterval(75);
    connect(mStreamRenderTimer, &QTimer::timeout, this, &AiChatSessionPane::flushStreamingPreview);

    mDeferredSaveTimer = new QTimer(this);
    mDeferredSaveTimer->setSingleShot(true);
    connect(mDeferredSaveTimer, &QTimer::timeout, this, [this]() {
        if (mSessionDirty && hasUserMessages()) {
            saveCurrentSession();
        }
    });

    // Initialize from shared settings owned by AiChatDockWidget
    mProfiles = sharedSettings.profiles;
    if (mProfiles.isEmpty()) {
        mActiveProfileIndex = -1;
        mActiveProfileId.clear();
    } else {
        mActiveProfileIndex = qBound(0, sharedSettings.activeProfileIndex, mProfiles.size() - 1);
        mActiveProfileId = mProfiles[mActiveProfileIndex].id;
    }
    mHelperProfileIndex = sharedSettings.helperProfileIndex;
    mChatFontPointSize = qBound(7, sharedSettings.chatFontPointSize, 18);
    mMaxAgentSteps = qBound(0, sharedSettings.maxAgentSteps, 250);
    mAutoUpdateProjectKnowledge = sharedSettings.autoUpdateProjectKnowledge;
    mEnableStreaming = sharedSettings.enableStreaming;
    mEnablePromptCaching = sharedSettings.enablePromptCaching;
    mReasoningEffort = sharedSettings.reasoningEffort;
    mToolScope = sharedSettings.toolScope;
    mEconomyMode = sharedSettings.economyMode;
    mShowQualityFeedbackBar = sharedSettings.showQualityFeedbackBar;
    mPrivacyConfig = AiPrivacyShield::effectiveConfig(sharedSettings.privacy);
    mSystemPrompt = sharedSettings.systemPrompt;
    mHasCustomSystemPrompt = hasCustomSystemPrompt;
    mExecutionMode = AiPrivacyShield::isLocalPilotProfile() ? AiExecutionMode::PlanStaging : executionMode;

    setupUi();
    applyThemeAndFont();
    if (!existingSessionId.trimmed().isEmpty()) {
        loadSessionById(existingSessionId.trimmed());
    } else {
        resetConversation();
    }
}

AiChatSessionPane::~AiChatSessionPane()
{
    if (mQualityObserver) {
        mQualityObserver->onSessionClosingOrReset();
    }
    mRunnerObserverLifetime.reset();
    if (mStreamRenderTimer) {
        mStreamRenderTimer->stop();
    }
    if (mDeferredSaveTimer) {
        mDeferredSaveTimer->stop();
    }
    if (mActiveProjectTeamCancelFlag) {
        mActiveProjectTeamCancelFlag->store(true);
    }
    if (!mActiveScheduleRunId.isEmpty()) {
        const QString schedId = mActiveScheduleRunId;
        mActiveScheduleRunId.clear();
        emit scheduledRunFinished(schedId, mCurrentSessionId, false, tr("Сессия закрыта до завершения выполнения"));
    }
    cancelActiveToolWorker();
    saveCurrentSession(true);
    if (mEmbeddedIfcViewerDialog) {
        mEmbeddedIfcViewerDialog->close();
    }
    if (mLlmClient) {
        QObject::disconnect(mLlmClient, nullptr, this, nullptr);
        mLlmClient->abort();
    }
    flushPendingChatAudit(tr("Сессия закрыта до ответа модели"));
    if (mBgKbClient) {
        QObject::disconnect(mBgKbClient, nullptr, this, nullptr);
        mBgKbClient->abort();
    }
    if (mCompactClient) {
        QObject::disconnect(mCompactClient, nullptr, this, nullptr);
        mCompactClient->abort();
    }
}

void AiChatSessionPane::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeAndFont();
    }
}

void AiChatSessionPane::setDropHighlightVisible(bool visible)
{
    if (mDropHintLabel) {
        mDropHintLabel->setVisible(visible);
    }
}

bool AiChatSessionPane::eventFilter(QObject *watched, QEvent *event)
{
    if (event) {
        switch (event->type()) {
        case QEvent::DragEnter: {
            auto *de = static_cast<QDragEnterEvent *>(event);
            if (!extractLocalFilesFromMime(de->mimeData()).isEmpty() ||
                !extractLocalFoldersFromMime(de->mimeData()).isEmpty()) {
                de->acceptProposedAction();
                setDropHighlightVisible(true);
                return true;
            }
            break;
        }
        case QEvent::DragMove: {
            auto *dm = static_cast<QDragMoveEvent *>(event);
            if (!extractLocalFilesFromMime(dm->mimeData()).isEmpty() ||
                !extractLocalFoldersFromMime(dm->mimeData()).isEmpty()) {
                dm->acceptProposedAction();
                setDropHighlightVisible(true);
                return true;
            }
            break;
        }
        case QEvent::DragLeave:
            setDropHighlightVisible(false);
            break;
        case QEvent::Drop: {
            auto *dr = static_cast<QDropEvent *>(event);
            const QStringList files = extractLocalFilesFromMime(dr->mimeData());
            const QStringList folders = extractLocalFoldersFromMime(dr->mimeData());
            setDropHighlightVisible(false);
            if (!files.isEmpty() || !folders.isEmpty()) {
                dr->acceptProposedAction();
                if (!folders.isEmpty()) attachLocalFolders(folders);
                if (!files.isEmpty()) attachLocalFiles(files);
                return true;
            }
            break;
        }
        case QEvent::KeyPress: {
            auto *ke = static_cast<QKeyEvent *>(event);
            if (ke->matches(QKeySequence::Find)) {
                onToggleChatSearch();
                return true;
            }
            if (ke->key() == Qt::Key_Escape && watched == mChatSearchEdit && mChatSearchBar) {
                mChatSearchBar->setVisible(false);
                if (mInputEdit) mInputEdit->setFocus();
                return true;
            }
            break;
        }
        case QEvent::FocusIn:
        case QEvent::FocusOut: {
            if (watched == mInputEdit && mComposerCard) {
                const bool hasFoc = (event->type() == QEvent::FocusIn);
                if (mComposerCard->property("focused").toBool() != hasFoc) {
                    mComposerCard->setProperty("focused", hasFoc);
                    mComposerCard->style()->unpolish(mComposerCard);
                    mComposerCard->style()->polish(mComposerCard);
                }
            }
            break;
        }
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void AiChatSessionPane::dragEnterEvent(QDragEnterEvent *event)
{
    if (!extractLocalFilesFromMime(event->mimeData()).isEmpty() ||
        !extractLocalFoldersFromMime(event->mimeData()).isEmpty()) {
        event->acceptProposedAction();
        setDropHighlightVisible(true);
        return;
    }
    QWidget::dragEnterEvent(event);
}

void AiChatSessionPane::dragMoveEvent(QDragMoveEvent *event)
{
    if (!extractLocalFilesFromMime(event->mimeData()).isEmpty() ||
        !extractLocalFoldersFromMime(event->mimeData()).isEmpty()) {
        event->acceptProposedAction();
        setDropHighlightVisible(true);
        return;
    }
    QWidget::dragMoveEvent(event);
}

void AiChatSessionPane::dragLeaveEvent(QDragLeaveEvent *event)
{
    setDropHighlightVisible(false);
    QWidget::dragLeaveEvent(event);
}

void AiChatSessionPane::dropEvent(QDropEvent *event)
{
    const QStringList files = extractLocalFilesFromMime(event->mimeData());
    const QStringList folders = extractLocalFoldersFromMime(event->mimeData());
    setDropHighlightVisible(false);
    if (!files.isEmpty() || !folders.isEmpty()) {
        event->acceptProposedAction();
        if (!folders.isEmpty()) attachLocalFolders(folders);
        if (!files.isEmpty()) attachLocalFiles(files);
        return;
    }
    QWidget::dropEvent(event);
}

bool AiChatSessionPane::isDarkTheme() const
{
    const int themeOv = AiHostRegistry::host()->themeOverride();
    if (themeOv == 2) return true;
    if (themeOv == 1) return false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (QGuiApplication::styleHints() &&
        QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark) {
        return true;
    }
#endif
    const QColor baseCol = mChatView ? mChatView->palette().color(QPalette::Base)
                                     : palette().color(QPalette::Window);
    return baseCol.lightness() < 128;
}

void AiChatSessionPane::applyThemeAndFont()
{
    const bool dark = isDarkTheme();

    for (QComboBox *cb : {mProfileCombo, mModeCombo, mScopeCombo, mReasoningCombo}) {
        if (auto *cleanCb = dynamic_cast<AiCleanComboBox *>(cb)) {
            cleanCb->setDarkTheme(dark);
        }
    }

    const QString scrollCss = dark
        ? QStringLiteral(
              "QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px 2px 0px; border: none; }"
              "QScrollBar::handle:vertical { background: #374151; min-height: 24px; border-radius: 3px; }"
              "QScrollBar::handle:vertical:hover { background: #4b5563; }"
              "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; border: none; background: none; }"
              "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
              "QScrollBar:horizontal { background: transparent; height: 7px; margin: 0px 2px 1px 2px; border: none; }"
              "QScrollBar::handle:horizontal { background: #374151; min-width: 24px; border-radius: 3px; }"
              "QScrollBar::handle:horizontal:hover { background: #4b5563; }"
              "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; border: none; background: none; }"
              "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
              "QAbstractScrollArea::corner { background: transparent; border: none; }")
        : QStringLiteral(
              "QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px 2px 0px; border: none; }"
              "QScrollBar::handle:vertical { background: #cbd5e1; min-height: 24px; border-radius: 3px; }"
              "QScrollBar::handle:vertical:hover { background: #94a3b8; }"
              "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; border: none; background: none; }"
              "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
              "QScrollBar:horizontal { background: transparent; height: 7px; margin: 0px 2px 1px 2px; border: none; }"
              "QScrollBar::handle:horizontal { background: #cbd5e1; min-width: 24px; border-radius: 3px; }"
              "QScrollBar::handle:horizontal:hover { background: #94a3b8; }"
              "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; border: none; background: none; }"
              "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
              "QAbstractScrollArea::corner { background: transparent; border: none; }");

    if (mChatView) {
        QFont f = mChatView->font();
        f.setPointSize(mChatFontPointSize);
        mChatView->setFont(f);
        mChatView->document()->setDefaultFont(f);
        mChatView->document()->setIndentWidth(qMax(20.0, mChatFontPointSize * 2.2));
        const QString chatBg = dark ? QStringLiteral("#13171f") : QStringLiteral("#ffffff");
        const QString chatFg = dark ? QStringLiteral("#e5e7eb") : QStringLiteral("#0f172a");
        const QString chatBd = dark ? QStringLiteral("#262e3a") : QStringLiteral("#e2e8f0");
        mChatView->setStyleSheet(
            QStringLiteral("QTextBrowser { font-size: %1pt; background-color: %2; color: %3; border: 1px solid %4; border-radius: 6px; padding: 2px 4px; } ")
                .arg(mChatFontPointSize)
                .arg(chatBg, chatFg, chatBd) + scrollCss);
    }
    if (mInputEdit) {
        QFont f = mInputEdit->font();
        f.setPointSize(mChatFontPointSize);
        mInputEdit->setFont(f);
        const QString inpFg = dark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
        const QString inpBg = dark ? QStringLiteral("#161b22") : QStringLiteral("#ffffff");
        QPalette inpPal = mInputEdit->palette();
        inpPal.setColor(QPalette::Base, QColor(inpBg));
        inpPal.setColor(QPalette::Text, QColor(inpFg));
        mInputEdit->setPalette(inpPal);
        mInputEdit->setStyleSheet(
            QStringLiteral("QPlainTextEdit { font-size: %1pt; color: %2; background-color: %3; border: none; padding: 1px 2px; } ")
                .arg(mChatFontPointSize)
                .arg(inpFg, inpBg) + scrollCss + AiDialogTheme::placeholderStyle(dark));
    }

    if (mChatSearchBar) {
        if (dark) {
            mChatSearchBar->setStyleSheet(QStringLiteral(
                "QFrame#aiChatSearchBar { background-color: #161b22; border: 1px solid #30363d; border-radius: 6px; }"
                "QFrame#aiChatSearchBar QLineEdit { background-color: #0d1117; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 1px 6px; min-height: 20px; max-height: 22px; }"
                "QFrame#aiChatSearchBar QLineEdit:focus { border-color: #3b82f6; }"
                "QFrame#aiChatSearchBar QPushButton { background-color: #21262d; color: #cbd5e1; border: 1px solid #30363d; border-radius: 4px; min-height: 20px; max-height: 22px; padding: 0px; }"
                "QFrame#aiChatSearchBar QPushButton:hover { background-color: #30363d; color: #ffffff; }"));
        } else {
            mChatSearchBar->setStyleSheet(QStringLiteral(
                "QFrame#aiChatSearchBar { background-color: #f8fafc; border: 1px solid #cbd5e1; border-radius: 6px; }"
                "QFrame#aiChatSearchBar QLineEdit { background-color: #ffffff; color: #0f172a; border: 1px solid #cbd5e1; border-radius: 4px; padding: 1px 6px; min-height: 20px; max-height: 22px; }"
                "QFrame#aiChatSearchBar QLineEdit:focus { border-color: #2563eb; }"
                "QFrame#aiChatSearchBar QPushButton { background-color: #ffffff; color: #334155; border: 1px solid #cbd5e1; border-radius: 4px; min-height: 20px; max-height: 22px; padding: 0px; }"
                "QFrame#aiChatSearchBar QPushButton:hover { background-color: #e2e8f0; color: #0f172a; }"));
        }
    }

    if (mComposerCard) {
        if (dark) {
            mComposerCard->setStyleSheet(QStringLiteral(
                "QFrame#aiComposerCard { background-color: #161b22; border: 1px solid #30363d; border-radius: 8px; }"
                "QFrame#aiComposerCard[focused=\"true\"] { border: 1px solid #3b82f6; background-color: #171d26; }"
                "QFrame#aiComposerCard QComboBox QAbstractItemView { background-color: #161b22; color: #e2e8f0; border: 1px solid #3b82f6; selection-background-color: #1f3350; selection-color: #ffffff; outline: none; padding: 2px; }"
                "QPushButton#aiAttachBtn { background-color: #21262d; color: #cbd5e1; border: 1px solid #30363d; border-radius: 5px; padding: 0px; font-size: 10pt; }"
                "QPushButton#aiAttachBtn:hover { background-color: #30363d; border-color: #4b5563; color: #ffffff; }"
                "QPushButton#aiSendBtn { background-color: #1f6feb; color: #ffffff; border: 1px solid #388bfd; border-radius: 5px; padding: 0px 10px; font-size: 8.5pt; font-weight: bold; }"
                "QPushButton#aiSendBtn:hover { background-color: #388bfd; }"
                "QPushButton#aiSendBtn:disabled { background-color: #21262d; color: #64748b; border-color: #30363d; }"
                "QPushButton#aiStopBtn { background-color: #da3633; color: #ffffff; border: 1px solid #f85149; border-radius: 5px; padding: 0px 10px; font-size: 8.5pt; font-weight: bold; }"
                "QPushButton#aiStopBtn:hover { background-color: #f85149; }"));
        } else {
            mComposerCard->setStyleSheet(QStringLiteral(
                "QFrame#aiComposerCard { background-color: #ffffff; border: 1px solid #cbd5e1; border-radius: 8px; }"
                "QFrame#aiComposerCard[focused=\"true\"] { border: 1px solid #2563eb; background-color: #ffffff; }"
                "QFrame#aiComposerCard QComboBox QAbstractItemView { background-color: #ffffff; color: #1e293b; border: 1px solid #94a3b8; selection-background-color: #e8f1fd; selection-color: #1d4ed8; outline: none; padding: 2px; }"
                "QPushButton#aiAttachBtn { background-color: #f8fafc; color: #475569; border: 1px solid #cbd5e1; border-radius: 5px; padding: 0px; font-size: 10pt; }"
                "QPushButton#aiAttachBtn:hover { background-color: #e2e8f0; border-color: #94a3b8; color: #0f172a; }"
                "QPushButton#aiSendBtn { background-color: #2563eb; color: #ffffff; border: 1px solid #1d4ed8; border-radius: 5px; padding: 0px 10px; font-size: 8.5pt; font-weight: bold; }"
                "QPushButton#aiSendBtn:hover { background-color: #1d4ed8; }"
                "QPushButton#aiSendBtn:disabled { background-color: #f1f5f9; color: #94a3b8; border-color: #e2e8f0; }"
                "QPushButton#aiStopBtn { background-color: #dc2626; color: #ffffff; border: 1px solid #b91c1c; border-radius: 5px; padding: 0px 10px; font-size: 8.5pt; font-weight: bold; }"
                "QPushButton#aiStopBtn:hover { background-color: #b91c1c; }"));
        }
    }

    if (mAttachFileBtn) {
        mAttachFileBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Paperclip, dark, false, 14));
        mAttachFileBtn->setIconSize(QSize(14, 14));
    }

    if (mTuningBtn) {
        mTuningBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Sliders, dark, false, 12));
        mTuningBtn->setIconSize(QSize(12, 12));
    }

    if (mModeBar) {
        if (dark) {
            mModeBar->setStyleSheet(QStringLiteral(
                "QWidget#aiModeBar QPushButton#aiTuningBtn { min-width: 0px; padding: 0px 8px; font-size: 8pt; font-weight: 500; "
                "  background-color: #1a2029; color: #cbd5e1; border: 1px solid #30363d; border-radius: 4px; }"
                "QWidget#aiModeBar QPushButton#aiTuningBtn:hover { background-color: #242c38; border-color: #4b5563; color: #f8fafc; }"
                "QWidget#aiModeBar QPushButton#aiTuningBtn[hasCustomTuning=\"true\"] { border-color: #3b82f6; color: #93c5fd; background-color: #172554; }"));
        } else {
            mModeBar->setStyleSheet(QStringLiteral(
                "QWidget#aiModeBar QPushButton#aiTuningBtn { min-width: 0px; padding: 0px 8px; font-size: 8pt; font-weight: 500; "
                "  background-color: #f8fafc; color: #475569; border: 1px solid #cbd5e1; border-radius: 4px; }"
                "QWidget#aiModeBar QPushButton#aiTuningBtn:hover { background-color: #f1f5f9; border-color: #94a3b8; color: #0f172a; }"
                "QWidget#aiModeBar QPushButton#aiTuningBtn[hasCustomTuning=\"true\"] { border-color: #2563eb; color: #1d4ed8; background-color: #eff6ff; }"));
        }
    }

    if (mTuningPopup) {
        if (dark) {
            mTuningPopup->setStyleSheet(QStringLiteral(
                "QFrame#aiTuningPopup { background-color: #161b22; border: 1px solid #3b82f6; border-radius: 8px; }"
                "QFrame#aiTuningPopup QLabel { color: #cbd5e1; font-size: 8.2pt; background: transparent; border: none; }"
                "QFrame#aiTuningPopup QComboBox QAbstractItemView { background-color: #161b22; color: #e2e8f0; border: 1px solid #3b82f6; selection-background-color: #1f3350; selection-color: #ffffff; outline: none; padding: 2px; }"
                "QFrame#aiTuningPopup QPushButton#aiEconomyBtn, QFrame#aiTuningPopup QPushButton#aiProjectTeamBtn { min-width: 0px; padding: 4px 10px; font-size: 8.2pt; font-weight: 600; text-align: left; "
                "  background-color: #1a2029; color: #cbd5e1; border: 1px solid #30363d; border-radius: 5px; }"
                "QFrame#aiTuningPopup QPushButton#aiEconomyBtn:hover, QFrame#aiTuningPopup QPushButton#aiProjectTeamBtn:hover { background-color: #242c38; border-color: #4b5563; color: #f8fafc; }"
                "QFrame#aiTuningPopup QPushButton#aiEconomyBtn:checked { background-color: #14532d; color: #bbf7d0; border-color: #22c55e; }"
                "QFrame#aiTuningPopup QPushButton#aiProjectTeamBtn:checked { background-color: #1e3a8a; color: #dbeafe; border-color: #3b82f6; }"));
        } else {
            mTuningPopup->setStyleSheet(QStringLiteral(
                "QFrame#aiTuningPopup { background-color: #ffffff; border: 1px solid #94a3b8; border-radius: 8px; }"
                "QFrame#aiTuningPopup QLabel { color: #475569; font-size: 8.2pt; background: transparent; border: none; }"
                "QFrame#aiTuningPopup QComboBox QAbstractItemView { background-color: #ffffff; color: #1e293b; border: 1px solid #94a3b8; selection-background-color: #e8f1fd; selection-color: #1d4ed8; outline: none; padding: 2px; }"
                "QFrame#aiTuningPopup QPushButton#aiEconomyBtn, QFrame#aiTuningPopup QPushButton#aiProjectTeamBtn { min-width: 0px; padding: 4px 10px; font-size: 8.2pt; font-weight: 600; text-align: left; "
                "  background-color: #f8fafc; color: #475569; border: 1px solid #cbd5e1; border-radius: 5px; }"
                "QFrame#aiTuningPopup QPushButton#aiEconomyBtn:hover, QFrame#aiTuningPopup QPushButton#aiProjectTeamBtn:hover { background-color: #f1f5f9; border-color: #94a3b8; color: #0f172a; }"
                "QFrame#aiTuningPopup QPushButton#aiEconomyBtn:checked { background-color: #dcfce7; color: #166534; border-color: #16a34a; }"
                "QFrame#aiTuningPopup QPushButton#aiProjectTeamBtn:checked { background-color: #dbeafe; color: #1d4ed8; border-color: #2563eb; }"));
        }
    }

    if (mChoicesBar) {
        const int choiceFontPt = qMax(8, qMin(10, mChatFontPointSize));
        const int toggleFontPt = qMax(7, choiceFontPt - 1);
        if (dark) {
            mChoicesBar->setStyleSheet(QString(
                "QFrame#aiChoicesBar { background-color: #1b2836; border: 1px solid #3b82f6; border-radius: 6px; }"
                "QFrame#aiChoicesBar QLabel#aiChoicesTitle { border: none; background: transparent; color: #93c5fd; font-size: %1pt; font-weight: bold; padding: 0px; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle { min-width: 0px; min-height: 19px; max-height: 21px; padding: 0px 8px; font-weight: 600; "
                "  background-color: #243447; color: #cbd5e1; border: 1px solid #475569; border-radius: 4px; font-size: %2pt; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle:hover { background-color: #334155; color: #f8fafc; border-color: #60a5fa; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle:checked { background-color: #1d4ed8; color: #ffffff; border-color: #60a5fa; font-weight: 600; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceClose { min-width: 19px; max-width: 21px; min-height: 19px; max-height: 19px; padding: 0px; "
                "  background: transparent; border: none; color: #94a3b8; font-size: %1pt; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceClose:hover { color: #f8fafc; background-color: #334155; border-radius: 4px; }"
                "QFrame#aiChoicesBar QFrame#aiChoiceItem { background-color: #243447; border: 1px solid #3b5570; border-radius: 5px; }"
                "QFrame#aiChoicesBar QFrame#aiChoiceItem:hover { background-color: #2d4663; border-color: #60a5fa; }"
                "QFrame#aiChoicesBar QFrame#aiChoiceItem[checked=\"true\"] { background-color: #1e3a5f; border: 1px solid #60a5fa; }"
                "QFrame#aiChoicesBar QLabel#aiChoiceArrow { border: none; background: transparent; color: #60a5fa; font-size: %1pt; font-weight: bold; padding: 0px; }"
                "QFrame#aiChoicesBar QLabel#aiChoiceText { border: none; background: transparent; color: #e2e8f0; font-size: %1pt; font-weight: normal; padding: 0px; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSecondary { text-align: center; font-size: %2pt; padding: 4px 8px; min-width: 0px; min-height: 24px; "
                "  background-color: #243447; color: #cbd5e1; border: 1px solid #475569; border-radius: 5px; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSecondary:hover { background-color: #334155; color: #f8fafc; border-color: #60a5fa; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSubmit { text-align: center; font-size: %1pt; font-weight: bold; padding: 4px 10px; min-width: 0px; min-height: 24px; "
                "  background-color: #1d4ed8; color: #ffffff; border: 1px solid #3b82f6; border-radius: 5px; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSubmit:hover { background-color: #2563eb; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSubmit:disabled { background-color: #1e293b; color: #64748b; border-color: #334155; }")
                .arg(choiceFontPt)
                .arg(toggleFontPt));
        } else {
            mChoicesBar->setStyleSheet(QString(
                "QFrame#aiChoicesBar { background-color: #f0f7ff; border: 1px solid #60a5fa; border-radius: 6px; }"
                "QFrame#aiChoicesBar QLabel#aiChoicesTitle { border: none; background: transparent; color: #1d4ed8; font-size: %1pt; font-weight: bold; padding: 0px; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle { min-width: 0px; min-height: 19px; max-height: 21px; padding: 0px 8px; font-weight: 600; "
                "  background-color: #ffffff; color: #334155; border: 1px solid #93c5fd; border-radius: 4px; font-size: %2pt; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle:hover { background-color: #dbeafe; color: #1d4ed8; border-color: #2563eb; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle:checked { background-color: #2563eb; color: #ffffff; border-color: #1d4ed8; font-weight: 600; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceClose { min-width: 19px; max-width: 21px; min-height: 19px; max-height: 19px; padding: 0px; "
                "  background: transparent; border: none; color: #64748b; font-size: %1pt; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceClose:hover { color: #0f172a; background-color: #dbeafe; border-radius: 4px; }"
                "QFrame#aiChoicesBar QFrame#aiChoiceItem { background-color: #ffffff; border: 1px solid #93c5fd; border-radius: 5px; }"
                "QFrame#aiChoicesBar QFrame#aiChoiceItem:hover { background-color: #dbeafe; border-color: #2563eb; }"
                "QFrame#aiChoicesBar QFrame#aiChoiceItem[checked=\"true\"] { background-color: #dbeafe; border: 1px solid #2563eb; }"
                "QFrame#aiChoicesBar QLabel#aiChoiceArrow { border: none; background: transparent; color: #2563eb; font-size: %1pt; font-weight: bold; padding: 0px; }"
                "QFrame#aiChoicesBar QLabel#aiChoiceText { border: none; background: transparent; color: #1e293b; font-size: %1pt; font-weight: normal; padding: 0px; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSecondary { text-align: center; font-size: %2pt; padding: 4px 8px; min-width: 0px; min-height: 24px; "
                "  background-color: #ffffff; color: #1e3a8a; border: 1px solid #93c5fd; border-radius: 5px; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSecondary:hover { background-color: #dbeafe; border-color: #2563eb; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSubmit { text-align: center; font-size: %1pt; font-weight: bold; padding: 4px 10px; min-width: 0px; min-height: 24px; "
                "  background-color: #2563eb; color: #ffffff; border: 1px solid #1d4ed8; border-radius: 5px; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSubmit:hover { background-color: #1d4ed8; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceSubmit:disabled { background-color: #e2e8f0; color: #94a3b8; border-color: #cbd5e1; }")
                .arg(choiceFontPt)
                .arg(toggleFontPt));
        }
    }

    if (mActivityBar) {
        if (dark) {
            mActivityBar->setStyleSheet(
                "QFrame#aiActivityBar { background-color: #1e293b; border: 1px solid #334155; border-radius: 6px; }");
        } else {
            mActivityBar->setStyleSheet(
                "QFrame#aiActivityBar { background-color: #eff6ff; border: 1px solid #bfdbfe; border-radius: 6px; }");
        }
    }
    if (mActivityLabel) {
        mActivityLabel->setTextStyle(
            dark ? QColor(QStringLiteral("#93c5fd")) : QColor(QStringLiteral("#1d4ed8")),
            8.5, true, false);
    }
    if (mActivityThinkingLabel) {
        mActivityThinkingLabel->setTextStyle(
            dark ? QColor(QStringLiteral("#94a3b8")) : QColor(QStringLiteral("#475569")),
            8.0, false, true);
    }
    if (mActivityProgress) {
        mActivityProgress->setDarkTheme(dark);
    }
    if (mAgentTelemetryBar) {
        mAgentTelemetryBar->applyTheme(dark);
    }
    if (mQualityBar) {
        mQualityBar->applyTheme(dark);
    }
    if (mStageProgressPanel) {
        mStageProgressPanel->applyTheme(dark);
    }

    if (mDeliverablesBar) {
        if (dark) {
            mDeliverablesBar->setStyleSheet(QStringLiteral(
                "QFrame#aiDeliverablesBar { background-color: #0b2217; border: 1px solid #16a34a; border-radius: 6px; }"
                "QFrame#aiDeliverablesBar QLabel { color: #dcfce7; font-size: 8.5pt; border: none; background: transparent; }"
                "QFrame#aiDeliverablesBar QPushButton { min-height: 22px; max-height: 23px; padding: 0px 8px; border-radius: 4px; font-size: 8.2pt; "
                "  background-color: #143624; color: #dcfce7; border: 1px solid #22c55e; }"
                "QFrame#aiDeliverablesBar QPushButton:hover { background-color: #166534; color: #ffffff; }"
                "QFrame#aiDeliverablesBar QPushButton#aiDeliverablePrimaryBtn { background-color: #15803d; color: #ffffff; font-weight: bold; border: 1px solid #22c55e; }"
                "QFrame#aiDeliverablesBar QPushButton#aiDeliverablePrimaryBtn:hover { background-color: #166534; }"));
        } else {
            mDeliverablesBar->setStyleSheet(QStringLiteral(
                "QFrame#aiDeliverablesBar { background-color: #f0fdf4; border: 1px solid #16a34a; border-radius: 6px; }"
                "QFrame#aiDeliverablesBar QLabel { color: #14532d; font-size: 8.5pt; border: none; background: transparent; }"
                "QFrame#aiDeliverablesBar QPushButton { min-height: 22px; max-height: 23px; padding: 0px 8px; border-radius: 4px; font-size: 8.2pt; "
                "  background-color: #ffffff; color: #14532d; border: 1px solid #86efac; }"
                "QFrame#aiDeliverablesBar QPushButton:hover { background-color: #dcfce7; border-color: #16a34a; }"
                "QFrame#aiDeliverablesBar QPushButton#aiDeliverablePrimaryBtn { background-color: #15803d; color: #ffffff; font-weight: bold; border: 1px solid #15803d; }"
                "QFrame#aiDeliverablesBar QPushButton#aiDeliverablePrimaryBtn:hover { background-color: #166534; }"));
        }
    }

    if (mStagingBar) {
        if (dark) {
            mStagingBar->setStyleSheet(QStringLiteral(
                "QFrame#aiStagingBar { background-color: #2d2412; border: 1px solid #d97706; border-radius: 6px; }"
                "QFrame#aiStagingBar QPushButton { min-height: 23px; max-height: 24px; padding: 0px 9px; border-radius: 5px; font-size: 8.5pt; "
                "  background-color: #3d3118; color: #fde68a; border: 1px solid #b45309; }"
                "QFrame#aiStagingBar QPushButton:hover { background-color: #4f3f1f; color: #ffffff; }"
                "QFrame#aiStagingBar QPushButton#aiStagingApproveBtn { background-color: #15803d; color: #ffffff; border: 1px solid #22c55e; font-weight: bold; }"
                "QFrame#aiStagingBar QPushButton#aiStagingApproveBtn:hover { background-color: #166534; }"));
            mStagingLabel->setStyleSheet("border: none; background: transparent; color: #fde68a; font-weight: bold; font-size: 8.5pt;");
        } else {
            mStagingBar->setStyleSheet(QStringLiteral(
                "QFrame#aiStagingBar { background-color: #fffbeb; border: 1px solid #f59e0b; border-radius: 6px; }"
                "QFrame#aiStagingBar QPushButton { min-height: 23px; max-height: 24px; padding: 0px 9px; border-radius: 5px; font-size: 8.5pt; "
                "  background-color: #ffffff; color: #78350f; border: 1px solid #fcd34d; }"
                "QFrame#aiStagingBar QPushButton:hover { background-color: #fef3c7; border-color: #f59e0b; }"
                "QFrame#aiStagingBar QPushButton#aiStagingApproveBtn { background-color: #15803d; color: #ffffff; border: 1px solid #15803d; font-weight: bold; }"
                "QFrame#aiStagingBar QPushButton#aiStagingApproveBtn:hover { background-color: #166534; }"));
            mStagingLabel->setStyleSheet("border: none; background: transparent; color: #78350f; font-weight: bold; font-size: 8.5pt;");
        }
    }

    if (mDropHintLabel) {
        if (dark) {
            mDropHintLabel->setStyleSheet(
                "QLabel { background-color: #172554; color: #bfdbfe; border: 2px dashed #60a5fa; "
                "border-radius: 6px; padding: 8px; font-weight: bold; }");
        } else {
            mDropHintLabel->setStyleSheet(
                "QLabel { background-color: #dbeafe; color: #1e3a8a; border: 2px dashed #2563eb; "
                "border-radius: 6px; padding: 8px; font-weight: bold; }");
        }
    }

    if (mAttachBar) {
        const int barFontPt = qMax(7, qMin(8, mChatFontPointSize - 1));
        if (dark) {
            mAttachBar->setStyleSheet(QString(
                "QFrame#aiAttachBar { background-color: #161d27; border: 1px solid #2b3646; border-radius: 7px; }"
                "QFrame#aiAttachBar QLabel { border: none; background: transparent; color: #94a3b8; font-size: %1pt; padding: 0px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachCollapseBtn { background: transparent; color: #94a3b8; border: none; border-radius: 4px; padding: 0px; font-size: 9pt; }"
                "QFrame#aiAttachBar QToolButton#aiAttachCollapseBtn:hover { background-color: #232f3f; color: #e2e8f0; }"
                "QFrame#aiAttachBar QPushButton { font-size: %1pt; padding: 1px 8px; min-width: 0px; min-height: 20px; max-height: 22px; "
                "  background-color: #1e293b; color: #cbd5e1; border: 1px solid #334155; border-radius: 5px; }"
                "QFrame#aiAttachBar QPushButton:hover { background-color: #273549; border-color: #475569; color: #f8fafc; }"
                "QFrame#aiAttachBar QPushButton#aiAttachActionsBtn { padding: 1px 18px 1px 8px; }"
                "QFrame#aiAttachBar QPushButton#aiAttachActionsBtn::menu-indicator { subcontrol-origin: border; subcontrol-position: right center; right: 5px; width: 8px; height: 8px; }"
                "QFrame#aiAttachBar QPushButton#aiAttachClearBtn { background-color: transparent; color: #94a3b8; border: 1px solid transparent; padding: 1px 6px; }"
                "QFrame#aiAttachBar QPushButton#aiAttachClearBtn:hover { background-color: #2c1a20; border-color: #7f1d1d; color: #fca5a5; }"
                "QFrame#aiAttachBar QFrame#aiAttachChip { background-color: #1e293b; border: 1px solid #334155; border-radius: 6px; }"
                "QFrame#aiAttachBar QFrame#aiAttachChip:hover { background-color: #263549; border-color: #60a5fa; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipMain { font-size: %1pt; padding: 0px 2px; min-width: 0px; "
                "  background: transparent; color: #e2e8f0; border: none; border-radius: 4px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipMain:hover { color: #ffffff; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipClose { font-size: 9pt; font-weight: bold; padding: 0px; "
                "  background: transparent; color: #94a3b8; border: none; border-radius: 4px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipClose:hover { background-color: #dc2626; color: #ffffff; }"
                "QFrame#aiAttachBar QToolButton#aiAttachMoreBtn { font-size: %1pt; padding: 1px 8px; min-width: 0px; min-height: 22px; max-height: 24px; "
                "  background-color: #1e293b; color: #93c5fd; border: 1px solid #334155; border-radius: 6px; font-weight: 600; }"
                "QFrame#aiAttachBar QToolButton#aiAttachMoreBtn:hover { background-color: #263549; border-color: #60a5fa; color: #ffffff; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"ok\"] { background-color: #143322; color: #86efac; border-color: #16a34a; font-weight: 600; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"warn\"] { background-color: #3b2810; color: #fcd34d; border-color: #d97706; font-weight: 600; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"err\"] { background-color: #3b171b; color: #fca5a5; border-color: #dc2626; font-weight: 600; }")
                .arg(barFontPt));
            mAttachLabel->setStyleSheet(QString("border: none; background: transparent; color: #94a3b8; font-weight: 600; font-size: %1pt;").arg(barFontPt));
        } else {
            mAttachBar->setStyleSheet(QString(
                "QFrame#aiAttachBar { background-color: #f8fafc; border: 1px solid #cbd5e1; border-radius: 7px; }"
                "QFrame#aiAttachBar QLabel { border: none; background: transparent; color: #475569; font-size: %1pt; padding: 0px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachCollapseBtn { background: transparent; color: #64748b; border: none; border-radius: 4px; padding: 0px; font-size: 9pt; }"
                "QFrame#aiAttachBar QToolButton#aiAttachCollapseBtn:hover { background-color: #e2e8f0; color: #0f172a; }"
                "QFrame#aiAttachBar QPushButton { font-size: %1pt; padding: 1px 8px; min-width: 0px; min-height: 20px; max-height: 22px; "
                "  background-color: #ffffff; color: #334155; border: 1px solid #cbd5e1; border-radius: 5px; }"
                "QFrame#aiAttachBar QPushButton:hover { background-color: #f1f5f9; border-color: #94a3b8; color: #0f172a; }"
                "QFrame#aiAttachBar QPushButton#aiAttachActionsBtn { padding: 1px 18px 1px 8px; }"
                "QFrame#aiAttachBar QPushButton#aiAttachActionsBtn::menu-indicator { subcontrol-origin: border; subcontrol-position: right center; right: 5px; width: 8px; height: 8px; }"
                "QFrame#aiAttachBar QPushButton#aiAttachClearBtn { background-color: transparent; color: #64748b; border: 1px solid transparent; padding: 1px 6px; }"
                "QFrame#aiAttachBar QPushButton#aiAttachClearBtn:hover { background-color: #fef2f2; border-color: #fca5a5; color: #b91c1c; }"
                "QFrame#aiAttachBar QFrame#aiAttachChip { background-color: #ffffff; border: 1px solid #cbd5e1; border-radius: 6px; }"
                "QFrame#aiAttachBar QFrame#aiAttachChip:hover { background-color: #eff6ff; border-color: #60a5fa; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipMain { font-size: %1pt; padding: 0px 2px; min-width: 0px; "
                "  background: transparent; color: #1e293b; border: none; border-radius: 4px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipMain:hover { color: #1d4ed8; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipClose { font-size: 9pt; font-weight: bold; padding: 0px; "
                "  background: transparent; color: #64748b; border: none; border-radius: 4px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipClose:hover { background-color: #dc2626; color: #ffffff; }"
                "QFrame#aiAttachBar QToolButton#aiAttachMoreBtn { font-size: %1pt; padding: 1px 8px; min-width: 0px; min-height: 22px; max-height: 24px; "
                "  background-color: #ffffff; color: #1d4ed8; border: 1px solid #cbd5e1; border-radius: 6px; font-weight: 600; }"
                "QFrame#aiAttachBar QToolButton#aiAttachMoreBtn:hover { background-color: #eff6ff; border-color: #60a5fa; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"ok\"] { background-color: #dcfce7; color: #15803d; border-color: #4ade80; font-weight: 600; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"warn\"] { background-color: #fef3c7; color: #92400e; border-color: #f59e0b; font-weight: 600; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"err\"] { background-color: #fee2e2; color: #b91c1c; border-color: #ef4444; font-weight: 600; }")
                .arg(barFontPt));
            mAttachLabel->setStyleSheet(QString("border: none; background: transparent; color: #475569; font-weight: 600; font-size: %1pt;").arg(barFontPt));
        }
    }

    applyStatusLabelStyle(mBusy ? 0 : mLastStatusContextPercent);
    updatePrivacyBadge();
    rerenderTranscript();
    if (mBusy && (!mStreamingBuffer.isEmpty() || !mStreamingReasoningBuffer.isEmpty())) {
        flushStreamingPreview();
    }
}

void AiChatSessionPane::setupUi()
{
    setAcceptDrops(true);
    QWidget *container = this;
    container->installEventFilter(this);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 4, 6, 6);
    root->setSpacing(4);

    // Collapsible inline Ctrl+F search bar above chat transcript
    mChatSearchBar = new QFrame(container);
    mChatSearchBar->setObjectName(QStringLiteral("aiChatSearchBar"));
    mChatSearchBar->setFrameShape(QFrame::NoFrame);
    auto *searchRow = new QHBoxLayout(mChatSearchBar);
    searchRow->setContentsMargins(6, 4, 6, 4);
    searchRow->setSpacing(4);
    mChatSearchEdit = new QLineEdit(mChatSearchBar);
    mChatSearchEdit->setPlaceholderText(tr("Найти в чате (шифр, ГОСТ, ID, текст)..."));
    mChatSearchEdit->installEventFilter(this);
    mChatSearchStatus = new QLabel(mChatSearchBar);
    mChatSearchStatus->setStyleSheet(QStringLiteral("color:#64748b; font-size:85%; border:none; background:transparent;"));
    auto *searchPrevBtn = new QPushButton(QStringLiteral("▲"), mChatSearchBar);
    searchPrevBtn->setFixedSize(24, 22);
    searchPrevBtn->setCursor(Qt::PointingHandCursor);
    searchPrevBtn->setToolTip(tr("Предыдущее совпадение"));
    auto *searchNextBtn = new QPushButton(QStringLiteral("▼"), mChatSearchBar);
    searchNextBtn->setFixedSize(24, 22);
    searchNextBtn->setCursor(Qt::PointingHandCursor);
    searchNextBtn->setToolTip(tr("Следующее совпадение (Enter)"));
    auto *searchCloseBtn = new QPushButton(QStringLiteral("×"), mChatSearchBar);
    searchCloseBtn->setFixedSize(24, 22);
    searchCloseBtn->setCursor(Qt::PointingHandCursor);
    connect(mChatSearchEdit, &QLineEdit::returnPressed, this, [this]() { onChatSearchFind(false); });
    connect(mChatSearchEdit, &QLineEdit::textChanged, this, [this](const QString &) {
        if (mChatSearchStatus) mChatSearchStatus->clear();
    });
    connect(searchPrevBtn, &QPushButton::clicked, this, [this]() { onChatSearchFind(true); });
    connect(searchNextBtn, &QPushButton::clicked, this, [this]() { onChatSearchFind(false); });
    connect(searchCloseBtn, &QPushButton::clicked, this, [this]() {
        mChatSearchBar->setVisible(false);
        if (mInputEdit) mInputEdit->setFocus();
    });
    searchRow->addWidget(mChatSearchEdit, 1);
    searchRow->addWidget(mChatSearchStatus);
    searchRow->addWidget(searchPrevBtn);
    searchRow->addWidget(searchNextBtn);
    searchRow->addWidget(searchCloseBtn);
    mChatSearchBar->setVisible(false);
    root->addWidget(mChatSearchBar);

    auto *findShortcut = new QShortcut(QKeySequence::Find, container);
    findShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(findShortcut, &QShortcut::activated, this, &AiChatSessionPane::onToggleChatSearch);

    // Chat transcript
    mChatView = new QTextBrowser(container);
    mChatView->setObjectName(QStringLiteral("aiChatTranscript"));
    mChatView->setAccessibleName(tr("История диалога"));
    mChatView->setFrameShape(QFrame::NoFrame);
    mChatView->setOpenExternalLinks(false);
    mChatView->setOpenLinks(false);
    mChatView->setReadOnly(true);
    mChatView->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
    mChatView->document()->setUndoRedoEnabled(false); // Eliminates undo-snapshot churn during streaming
    mChatView->document()->setIndentWidth(qMax(20.0, mChatFontPointSize * 2.2));
    mChatView->setAcceptDrops(true);
    mChatView->installEventFilter(this);
    mChatView->viewport()->setAcceptDrops(true);
    mChatView->viewport()->installEventFilter(this);
    // A panel that appears below, or a smaller window, takes height from the chat. Who reads the end keeps seeing the end.
    QScrollBar *chatBar = mChatView->verticalScrollBar();
    connect(chatBar, &QScrollBar::valueChanged, this, [this, chatBar](int v) { mChatAtEnd = v >= chatBar->maximum() - 4; });
    connect(chatBar, &QScrollBar::rangeChanged, this, [this, chatBar](int, int max) {
        if (mChatAtEnd && !mWelcomeCardsVisible) chatBar->setValue(max);
    });
    mChatView->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    connect(mChatView, &QTextBrowser::anchorClicked, this, &AiChatSessionPane::onAnchorClicked);
    root->addWidget(mChatView, 1);
    mQualityBar = new AiQualityBar(container);
    mQualityObserver = new AiQualityObserver(mQualityBar, this);
    mQualityObserver->setUserPromptVisible(mShowQualityFeedbackBar);
    root->addWidget(mQualityBar);
    mStageProgressPanel = new AiStageProgressPanel(container);
    mStageProgressPanel->hide();
    root->addWidget(mStageProgressPanel);
    connect(mStageProgressPanel, &AiStageProgressPanel::restartStageRequested,
            this, [this](const QString &packageId) {
        const QString twinPath = findActiveWorkspaceTwinPath();
        if (twinPath.isEmpty() || !QFileInfo::exists(twinPath)) {
            appendSystemNote(tr("Не найден активный <code>project_twin.json</code> для перезапуска стадии «%1».")
                                 .arg(packageId.toHtmlEscaped()), true);
            return;
        }
        AiBuildingIr ir;
        QString loadErr;
        if (!AiBuildingIr::loadFromFile(twinPath, ir, &loadErr)) {
            appendSystemNote(tr("Ошибка чтения <code>project_twin.json</code>: %1")
                                 .arg(loadErr.toHtmlEscaped()), true);
            return;
        }
        const QStringList invalidated = AiSpecialistDelegator::invalidateWorkPackageAndDependents(ir, packageId);
        if (invalidated.isEmpty()) {
            appendSystemNote(tr("Стадия «%1» не найдена в <code>work_packages[]</code>.")
                                 .arg(packageId.toHtmlEscaped()), true);
            return;
        }
        QString saveErr;
        if (!ir.saveToFile(twinPath, &saveErr)) {
            appendSystemNote(tr("Не удалось сохранить обновлённый <code>project_twin.json</code>: %1")
                                 .arg(saveErr.toHtmlEscaped()), true);
            return;
        }
        mStageProgressPanel->setFromTwin(ir);
        appendSystemNote(tr("↻ Стадия «%1» сброшена; помечены устаревшими: %2.")
                             .arg(packageId.toHtmlEscaped(), invalidated.join(QStringLiteral(", ")).toHtmlEscaped()));
        if (!mBusy && mInputEdit && mInputEdit->toPlainText().trimmed().isEmpty()) {
            mInputEdit->setPlainText(
                tr("Перезапусти стадию work_packages '%1' поверх актуального project_twin.json и обнови зависимые пакеты (%2).")
                    .arg(packageId, invalidated.join(QStringLiteral(", "))));
        }
    });
    connect(mQualityBar, &AiQualityBar::mutePromptBarRequested, this, [this]() {
        mShowQualityFeedbackBar = false;
        emit qualityBarVisibilityChanged(false);
    });
    connect(mQualityBar, &AiQualityBar::recoveryActionRequested, this, [this](const QString &actionCode, const QString &) {
        if (actionCode == QLatin1String("enable_economy")) {
            if (mEconomyBtn && !mEconomyBtn->isChecked()) mEconomyBtn->setChecked(true);
            else onEconomyModeToggled(true);
        } else if (actionCode == QLatin1String("show_deliverables")) {
            const auto slotsList = mDeliverables.activeSlots(true);
            if (!slotsList.isEmpty()) {
                if (mDeliverablesBar) mDeliverablesBar->show();
                previewDeliverableFile(slotsList.first().current.filePath, slotsList.first().current.label);
            }
        } else if (actionCode == QLatin1String("refine_prompt")) {
            if (mInputEdit) {
                if (mInputEdit->toPlainText().trimmed().isEmpty()) {
                    mInputEdit->setPlainText(tr("Уточнение к предыдущему ответу — исправь, пожалуйста: "));
                    QTextCursor cur = mInputEdit->textCursor();
                    cur.movePosition(QTextCursor::End);
                    mInputEdit->setTextCursor(cur);
                }
                mInputEdit->setFocus();
            }
        }
    });
    setQualityPilotDirectory(qApp->property("aiQualityPilotPath").toString());

    // Visual drop zone banner (shown while dragging local files or folders over the chat)
    mDropHintLabel = new QLabel(
        tr("📥 Отпустите файлы или папку здесь, чтобы прикрепить к чату (PDF-сканы, Word, Excel, DWG, IFC, папка с комплектом)"),
        container);
    mDropHintLabel->setAlignment(Qt::AlignCenter);
    mDropHintLabel->setWordWrap(true);
    mDropHintLabel->setVisible(false);
    root->addWidget(mDropHintLabel);

    // Attached VProject documents & local files bar
    mAttachBar = new QFrame(container);
    mAttachBar->setObjectName("aiAttachBar");
    mAttachBar->setFrameShape(QFrame::NoFrame);
    auto *attachOuter = new QVBoxLayout(mAttachBar);
    attachOuter->setContentsMargins(8, 5, 8, 6);
    attachOuter->setSpacing(5);

    auto *attachHeaderRow = new QHBoxLayout();
    attachHeaderRow->setContentsMargins(0, 0, 0, 0);
    attachHeaderRow->setSpacing(5);
    mAttachCollapseBtn = new QToolButton(mAttachBar);
    mAttachCollapseBtn->setObjectName(QStringLiteral("aiAttachCollapseBtn"));
    mAttachCollapseBtn->setAutoRaise(true);
    mAttachCollapseBtn->setCursor(Qt::PointingHandCursor);
    mAttachCollapseBtn->setFixedSize(18, 18);
    mAttachCollapseBtn->setText(QStringLiteral("▾"));
    mAttachCollapseBtn->setToolTip(tr("Свернуть или развернуть панель прикреплённого контекста"));
    connect(mAttachCollapseBtn, &QToolButton::clicked, this, [this]() {
        setAttachBarCollapsed(!mAttachBarCollapsed);
    });
    mAttachLabel = new QLabel(tr("Контекст:"), mAttachBar);
    mAttachLabel->setMinimumWidth(40); // in a narrow window the text gives way, not the buttons

    mTwinStatusBtn = new QPushButton(mAttachBar);
    mTwinStatusBtn->setObjectName(QStringLiteral("aiAttachTwinStatusBtn"));
    mTwinStatusBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mTwinStatusBtn->setCursor(Qt::PointingHandCursor);
    mTwinStatusBtn->setVisible(false);
    connect(mTwinStatusBtn, &QPushButton::clicked, this, [this]() { checkAttachedFolderTwinSync(true); });

    mTwinCheckSyncBtn = new QPushButton(tr("🔄 Проверить синхронизацию"), mAttachBar);
    mTwinCheckSyncBtn->setObjectName(QStringLiteral("aiAttachTwinCheckSyncBtn"));
    mTwinCheckSyncBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mTwinCheckSyncBtn->setCursor(Qt::PointingHandCursor);
    mTwinCheckSyncBtn->setToolTip(tr("Проверить синхронизацию Project Twin (project_twin.json) в прикреплённой папке"));
    mTwinCheckSyncBtn->setVisible(false);
    connect(mTwinCheckSyncBtn, &QPushButton::clicked, this, [this]() { checkAttachedFolderTwinSync(true); });

    mTwinProjectTeamBtn = new QPushButton(tr("👥 Команда"), mAttachBar);
    mTwinProjectTeamBtn->setObjectName(QStringLiteral("aiAttachProjectTeamBtn"));
    mTwinProjectTeamBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mTwinProjectTeamBtn->setCursor(Qt::PointingHandCursor);
    mTwinProjectTeamBtn->setToolTip(tr("Запустить режим «Проектная команда» (ГИП + АР / КР / ЭОМ-ОВ-ВК / Нормоконтроль) поверх общего project_twin.json"));
    mTwinProjectTeamBtn->setVisible(false);
    connect(mTwinProjectTeamBtn, &QPushButton::clicked, this, [this]() { runProjectTeamSession(); });

    mRegisterCorrBtn = new QPushButton(tr("В корресп."), mAttachBar);
    mRegisterCorrBtn->setObjectName(QStringLiteral("aiAttachRegisterCorrBtn"));
    mRegisterCorrBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mRegisterCorrBtn->setCursor(Qt::PointingHandCursor);
    mRegisterCorrBtn->setToolTip(tr("Распознать прикреплённый скан/файл и создать запись в корреспонденции"));
    mRegisterCorrBtn->setVisible(false);

    mAttachActionsBtn = new QPushButton(tr("⚡ Действия"), mAttachBar);
    mAttachActionsBtn->setObjectName(QStringLiteral("aiAttachActionsBtn"));
    mAttachActionsBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mAttachActionsBtn->setCursor(Qt::PointingHandCursor);
    mAttachActionsBtn->setToolTip(tr("Инженерное ревью и пакетные операции над прикреплённым контекстом"));
    mAttachActionsMenu = new QMenu(mAttachActionsBtn);
    connect(mAttachActionsMenu, &QMenu::aboutToShow, this, &AiChatSessionPane::rebuildAttachActionsMenu);
    mAttachActionsBtn->setMenu(mAttachActionsMenu);

    mClearAttachBtn = new QPushButton(tr("Очистить"), mAttachBar);
    mClearAttachBtn->setObjectName(QStringLiteral("aiAttachClearBtn"));
    mClearAttachBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mClearAttachBtn->setCursor(Qt::PointingHandCursor);
    mClearAttachBtn->setToolTip(tr("Открепить все файлы, папки и документы"));

    connect(mRegisterCorrBtn, &QPushButton::clicked, this, &AiChatSessionPane::onRegisterScanInCorrespondenceClicked);
    connect(mClearAttachBtn, &QPushButton::clicked, this, &AiChatSessionPane::onClearAttachedDocsClicked);

    attachHeaderRow->addWidget(mAttachCollapseBtn, 0);
    attachHeaderRow->addWidget(mAttachLabel, 1);
    attachHeaderRow->addWidget(mRegisterCorrBtn, 0);
    attachHeaderRow->addWidget(mAttachActionsBtn, 0);
    attachHeaderRow->addWidget(mClearAttachBtn, 0);
    attachOuter->addLayout(attachHeaderRow);

    mAttachBodyWidget = new QWidget(mAttachBar);
    mAttachBodyWidget->setObjectName(QStringLiteral("aiAttachBodyWidget"));
    auto *attachBodyLayout = new QVBoxLayout(mAttachBodyWidget);
    attachBodyLayout->setContentsMargins(0, 0, 0, 0);
    attachBodyLayout->setSpacing(5);

    auto *chipsHost = new QWidget(mAttachBodyWidget);
    chipsHost->setObjectName(QStringLiteral("aiAttachChipsHost"));
    chipsHost->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    mAttachChipsLayout = new AiAttachFlowLayout(chipsHost, 6, 4);
    mAttachChipsLayout->setContentsMargins(0, 0, 0, 0);
    attachBodyLayout->addWidget(chipsHost);

    mAttachTwinRowWidget = new QWidget(mAttachBodyWidget);
    mAttachTwinRowWidget->setObjectName(QStringLiteral("aiAttachTwinRowWidget"));
    auto *attachTwinRow = new QHBoxLayout(mAttachTwinRowWidget);
    attachTwinRow->setContentsMargins(0, 0, 0, 0);
    attachTwinRow->setSpacing(5);
    attachTwinRow->addWidget(mTwinStatusBtn, 0);
    attachTwinRow->addWidget(mTwinCheckSyncBtn, 0);
    attachTwinRow->addWidget(mTwinProjectTeamBtn, 0);
    attachTwinRow->addStretch(1);
    mAttachTwinRowWidget->setVisible(false);
    attachBodyLayout->addWidget(mAttachTwinRowWidget);

    mAttachHintLabel = new QLabel(mAttachBodyWidget);
    mAttachHintLabel->setWordWrap(true);
    {
        QFont hf = mAttachHintLabel->font();
        hf.setPointSize(8);
        mAttachHintLabel->setFont(hf);
    }
    mAttachHintLabel->setVisible(false);
    attachBodyLayout->addWidget(mAttachHintLabel);

    attachOuter->addWidget(mAttachBodyWidget);

    mAttachBar->setVisible(false);
    root->addWidget(mAttachBar);

    // Pinned bar showing ONLY the latest active (non-superseded) deliverable files
    mDeliverablesBar = new QFrame(container);
    mDeliverablesBar->setObjectName(QStringLiteral("aiDeliverablesBar"));
    mDeliverablesBar->setFrameShape(QFrame::NoFrame);
    mDeliverablesLayout = new QVBoxLayout(mDeliverablesBar);
    mDeliverablesLayout->setContentsMargins(8, 5, 8, 5);
    mDeliverablesLayout->setSpacing(4);
    mDeliverablesBar->setVisible(false);
    root->addWidget(mDeliverablesBar);

    // Staging / Plan review bar (visible whenever there are pending DB changes in draft)
    mStagingBar = new QFrame(container);
    mStagingBar->setObjectName(QStringLiteral("aiStagingBar"));
    mStagingBar->setFrameShape(QFrame::NoFrame);
    auto *stagingLayout = new QVBoxLayout(mStagingBar);
    stagingLayout->setContentsMargins(8, 6, 8, 6);
    stagingLayout->setSpacing(5);

    mStagingLabel = new QLabel(mStagingBar);
    mStagingLabel->setWordWrap(true);
    stagingLayout->addWidget(mStagingLabel);

    auto *stagingBtns = new QHBoxLayout();
    stagingBtns->setSpacing(5);
    mReviewBtn = new QPushButton(tr("Ревью плана..."), mStagingBar);
    mReviewBtn->setCursor(Qt::PointingHandCursor);
    mApproveBtn = new QPushButton(AiHostRegistry::host()->isHostReady()
        ? tr("✓ Сохранить %1").arg(AiHostRegistry::identity().storageLabelLoc)
        : tr("✓ Применить и сохранить"), mStagingBar);
    mApproveBtn->setObjectName(QStringLiteral("aiStagingApproveBtn"));
    mApproveBtn->setCursor(Qt::PointingHandCursor);
    mDiscardBtn = new QPushButton(tr("Отменить"), mStagingBar);
    mDiscardBtn->setCursor(Qt::PointingHandCursor);
    connect(mReviewBtn, &QPushButton::clicked, this, &AiChatSessionPane::onReviewPlanClicked);
    connect(mApproveBtn, &QPushButton::clicked, this, &AiChatSessionPane::onApproveAllStagedClicked);
    connect(mDiscardBtn, &QPushButton::clicked, this, &AiChatSessionPane::onDiscardPlanClicked);
    stagingBtns->addWidget(mReviewBtn);
    stagingBtns->addWidget(mApproveBtn);
    stagingBtns->addWidget(mDiscardBtn);
    stagingLayout->addLayout(stagingBtns);

    mStagingBar->setVisible(false);
    root->addWidget(mStagingBar);

    // S2-06: Per-turn file rollback bar (shown after Autonomous-mode turns that modified/created local files)
    mUndoTurnBar = new QFrame(container);
    mUndoTurnBar->setObjectName(QStringLiteral("aiUndoTurnBar"));
    mUndoTurnBar->setFrameShape(QFrame::NoFrame);
    auto *undoLayout = new QHBoxLayout(mUndoTurnBar);
    undoLayout->setContentsMargins(6, 4, 6, 4);
    undoLayout->setSpacing(6);
    mUndoTurnLabel = new QLabel(tr("Файлы изменены за последний ход"), mUndoTurnBar);
    mUndoTurnLabel->setWordWrap(true);
    mUndoTurnFilesBtn = new QPushButton(tr("↶ Откатить файлы"), mUndoTurnBar);
    mUndoTurnFilesBtn->setObjectName(QStringLiteral("aiUndoTurnFilesBtn"));
    mUndoTurnFilesBtn->setMinimumWidth(142);
    mUndoTurnFilesBtn->setCursor(Qt::PointingHandCursor);
    mUndoTurnFilesBtn->setToolTip(tr("Побайтово восстановить изменённые файлы и удалить вновь созданные за последний ход агента"));
    connect(mUndoTurnFilesBtn, &QPushButton::clicked, this, &AiChatSessionPane::onUndoLastTurnFilesClicked);
    undoLayout->addWidget(mUndoTurnLabel, 1);
    undoLayout->addWidget(mUndoTurnFilesBtn, 0);
    mUndoTurnBar->setVisible(false);
    root->addWidget(mUndoTurnBar);

    // Quick-choice options widget (appears when assistant proposes numbered/lettered choices to the engineer)
    mChoicesBar = new QFrame(container);
    mChoicesBar->setObjectName("aiChoicesBar");
    mChoicesBar->setFrameShape(QFrame::NoFrame);
    auto *choicesOuter = new QVBoxLayout(mChoicesBar);
    choicesOuter->setContentsMargins(6, 4, 6, 5);
    choicesOuter->setSpacing(3);

    auto *choicesHdr = new QHBoxLayout();
    choicesHdr->setContentsMargins(0, 0, 0, 0);
    choicesHdr->setSpacing(4);
    mChoicesLabel = new QLabel(tr("Выберите вариант:"), mChoicesBar);
    mChoicesLabel->setObjectName(QStringLiteral("aiChoicesTitle"));
    mChoicesLabel->setTextFormat(Qt::PlainText); // the question of a model
    mChoicesLabel->setWordWrap(true);
    mChoicesMultiToggle = new QPushButton(tr("☑ Несколько"), mChoicesBar);
    mChoicesMultiToggle->setObjectName(QStringLiteral("aiChoiceMultiToggle"));
    mChoicesMultiToggle->setCheckable(true);
    mChoicesMultiToggle->setCursor(Qt::PointingHandCursor);
    mChoicesMultiToggle->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mChoicesMultiToggle->setToolTip(tr("Переключить режим выбора: один клик (мгновенная отправка) или выбор нескольких пунктов сразу"));
    connect(mChoicesMultiToggle, &QPushButton::toggled, this, [this](bool checked) {
        if (mCurrentChoicesAllowMultiple == checked || mCurrentChoices.isEmpty()) return;
        mCurrentChoicesAllowMultiple = checked;
        rebuildQuickChoicesUi();
    });
    auto *choicesCloseBtn = new QPushButton(mChoicesBar);
    choicesCloseBtn->setObjectName("aiChoiceClose");
    choicesCloseBtn->setIcon(AiDialogTheme::icon(AiIcon::Close, isDarkTheme() ? QColor(QStringLiteral("#cbd5e1")) : QColor(QStringLiteral("#475569")), 10));
    choicesCloseBtn->setIconSize(QSize(10, 10));
    choicesCloseBtn->setFixedSize(20, 20);
    choicesCloseBtn->setToolTip(tr("Скрыть варианты"));
    connect(choicesCloseBtn, &QPushButton::clicked, this, &AiChatSessionPane::hideQuickChoices);
    choicesHdr->addWidget(mChoicesLabel, 1);
    choicesHdr->addWidget(mChoicesMultiToggle, 0);
    choicesHdr->addWidget(choicesCloseBtn, 0);
    choicesOuter->addLayout(choicesHdr);

    mChoicesLayout = new QVBoxLayout();
    mChoicesLayout->setContentsMargins(0, 0, 0, 0);
    mChoicesLayout->setSpacing(3);
    choicesOuter->addLayout(mChoicesLayout);

    mChoicesBar->setVisible(false);
    root->addWidget(mChoicesBar);

    // Live activity / spinner bar (shown while waiting on LLM or running local tools)
    // Uses zero-reflow custom-painted widgets so spinner updates & window resizes NEVER trigger LayoutRequest storms!
    mActivityBar = new QFrame(container);
    mActivityBar->setObjectName("aiActivityBar");
    mActivityBar->setFrameShape(QFrame::NoFrame);
    auto *actLayout = new QVBoxLayout(mActivityBar);
    actLayout->setContentsMargins(6, 4, 6, 4);
    actLayout->setSpacing(3);

    mActivityLabel = new AiElidedStripLabel(mActivityBar);
    mActivityLabel->setFixedHeight(17);
    mActivityLabel->setElideMode(Qt::ElideRight);
    mActivityLabel->setText(tr("Ожидание ответа ИИ..."));
    actLayout->addWidget(mActivityLabel);

    mActivityThinkingLabel = new AiElidedStripLabel(mActivityBar);
    mActivityThinkingLabel->setObjectName(QStringLiteral("aiActivityThinkingLabel"));
    mActivityThinkingLabel->setFixedHeight(17);
    mActivityThinkingLabel->setElideMode(Qt::ElideLeft);
    mActivityThinkingLabel->setVisible(false);
    actLayout->addWidget(mActivityThinkingLabel);

    mActivityProgress = new AiSlimActivityProgress(mActivityBar);
    actLayout->addWidget(mActivityProgress);

    mActivityBar->setVisible(false);
    root->addWidget(mActivityBar);

    mAgentTelemetryBar = new AiAgentTelemetryBar(container);
    mAgentTelemetryBar->setUserPinnedVisible(false);
    connect(mAgentTelemetryBar, &AiAgentTelemetryBar::compactRequested,
            this, &AiChatSessionPane::onCompactConversationClicked);
    root->addWidget(mAgentTelemetryBar);

    mSpinnerTimer = new QTimer(this);
    mSpinnerTimer->setInterval(120);
    connect(mSpinnerTimer, &QTimer::timeout, this, &AiChatSessionPane::onSpinnerTick);

    // ── Unified Modern Composer Card (Input + Bottom Action Bar inside one cohesive rounded frame) ──
    mComposerCard = new QFrame(container);
    mComposerCard->setObjectName(QStringLiteral("aiComposerCard"));
    mComposerCard->setFrameShape(QFrame::NoFrame);
    auto *composerLay = new QVBoxLayout(mComposerCard);
    composerLay->setContentsMargins(8, 6, 8, 6);
    composerLay->setSpacing(5);

    mInputEdit = new ChatInputEdit(
        [this]() { onSendClicked(); },
        [this](const QStringList &paths) { attachLocalPaths(paths); },
        mComposerCard);
    mInputEdit->setObjectName(QStringLiteral("aiComposerInput"));
    mInputEdit->setAccessibleName(tr("Поле ввода сообщения"));
    mInputEdit->setFrameShape(QFrame::NoFrame);
    mInputEdit->setPlaceholderText(tr("Опишите задачу или перетащите файлы (Enter — отправить, Shift+Enter — новая строка)…"));
    mInputEdit->setMinimumHeight(52);
    mInputEdit->setMaximumHeight(96);
    mInputEdit->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mInputEdit->setAcceptDrops(true);
    mInputEdit->installEventFilter(this);
    mInputEdit->viewport()->setAcceptDrops(true);
    mInputEdit->viewport()->installEventFilter(this);
    composerLay->addWidget(mInputEdit);

    // Bottom toolbar inside Composer Card — all controls strictly 24px tall & rounded 5px
    constexpr int kComposerBarH = 24;
    auto *composerBottomRow = new QHBoxLayout();
    composerBottomRow->setContentsMargins(0, 0, 0, 0);
    composerBottomRow->setSpacing(5);

    mAttachFileBtn = new QPushButton(mComposerCard);
    mAttachFileBtn->setObjectName(QStringLiteral("aiAttachBtn"));
    mAttachFileBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Paperclip, isDarkTheme(), false, 14));
    mAttachFileBtn->setIconSize(QSize(14, 14));
    mAttachFileBtn->setAccessibleName(tr("Прикрепить файл или папку"));
    mAttachFileBtn->setCursor(Qt::PointingHandCursor);
    mAttachFileBtn->setFixedSize(26, kComposerBarH);
    mAttachFileBtn->setToolTip(tr("Прикрепить локальный файл(ы) или рабочую папку с документами"));
    connect(mAttachFileBtn, &QPushButton::clicked, this, [this]() {
        QMenu menu(this);
        menu.addAction(tr("📄 Прикрепить файл(ы)…"), this, &AiChatSessionPane::onAttachFileClicked);
        menu.addAction(tr("📁 Прикрепить папку с документами…"), this, &AiChatSessionPane::onAttachFolderClicked);
        const QPoint pos = mAttachFileBtn->mapToGlobal(QPoint(0, -menu.sizeHint().height() - 4));
        menu.exec(pos);
    });
    composerBottomRow->addWidget(mAttachFileBtn, 0);

    auto *profCb = new AiCleanComboBox(false, mComposerCard);
    profCb->setCompactMetrics(8.5, 7, 18, 5.0);
    mProfileCombo = profCb;
    mProfileCombo->setObjectName(QStringLiteral("aiProfileCombo"));
    mProfileCombo->setAccessibleName(tr("Профиль модели ИИ"));
    mProfileCombo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mProfileCombo->setFixedHeight(kComposerBarH);
    refreshProfileComboLabels();
    connect(mProfileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiChatSessionPane::onProfileChanged);
    composerBottomRow->addWidget(mProfileCombo, 1);

    auto *modeCb = new AiCleanComboBox(true, mComposerCard);
    modeCb->setCompactMetrics(8.5, 7, 17, 5.0);
    mModeCombo = modeCb;
    mModeCombo->setObjectName(QStringLiteral("aiModeCombo"));
    mModeCombo->setAccessibleName(tr("Режим выполнения"));
    mModeCombo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    mModeCombo->setFixedHeight(kComposerBarH);
    mModeCombo->addItem(tr("📝 План"));
    mModeCombo->addItem(tr("✋ Подтв."));
    mModeCombo->addItem(tr("⚡ Автономно"));
    mModeCombo->setCurrentIndex(static_cast<int>(mExecutionMode));
    modeCb->updateGeometry();
    {
        const auto id = AiHostRegistry::identity();
        const bool hasHostDms = AiHostRegistry::hasCustomHost() && AiHostRegistry::host()->hasHostDomainGuide();
        if (hasHostDms) {
            mModeCombo->setToolTip(tr(
                "Режим выполнения действий (%1):\n"
                "• 📝 План (черновик): в прикреплённую локальную папку можно писать и выгружать файлы сразу (с откатом за ход), а любые изменения %2 копятся в очереди до вашего ручного ревью и утверждения.\n"
                "• ✋ Подтв.: спрашивать подтверждение перед каждым изменением.\n"
                "• ⚡ Автономно: сохранять изменения %2 сразу без вопросов.")
                .arg(id.storageLabelNom, id.storageLabelAcc));
        } else {
            mModeCombo->setToolTip(tr(
                "Режим выполнения действий (%1):\n"
                "• 📝 План (черновик): файлы DWG/Word/Excel сначала собираются в черновик для ревью и утверждения перед записью на диск.\n"
                "• ✋ Подтв.: спрашивать подтверждение перед каждым изменением.\n"
                "• ⚡ Автономно: записывать изменения в рабочую папку сразу без вопросов (с откатом за ход).")
                .arg(id.storageLabelNom));
        }
    }
    connect(mModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiChatSessionPane::onExecutionModeChanged);
    composerBottomRow->addWidget(mModeCombo, 0);

    mSendBtn = new QPushButton(tr("↑ Отправить"), mComposerCard);
    mSendBtn->setObjectName(QStringLiteral("aiSendBtn"));
    mSendBtn->setCursor(Qt::PointingHandCursor);
    mSendBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mSendBtn->setFixedHeight(kComposerBarH);

    mStopBtn = new QPushButton(tr("■ Стоп"), mComposerCard);
    mStopBtn->setObjectName(QStringLiteral("aiStopBtn"));
    mStopBtn->setCursor(Qt::PointingHandCursor);
    mStopBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mStopBtn->setFixedHeight(kComposerBarH);
    mStopBtn->setEnabled(false);
    mStopBtn->setVisible(false);

    connect(mSendBtn, &QPushButton::clicked, this, &AiChatSessionPane::onSendClicked);
    connect(mStopBtn, &QPushButton::clicked, this, &AiChatSessionPane::onStopClicked);

    composerBottomRow->addWidget(mSendBtn, 0);
    composerBottomRow->addWidget(mStopBtn, 0);
    composerLay->addLayout(composerBottomRow);
    root->addWidget(mComposerCard);

    // ── Single Clean Footer Row: Tuning popover trigger + spacious Status + Privacy badge ──
    constexpr int kFooterPillH = 22;
    mModeBar = new QWidget(container);
    mModeBar->setObjectName(QStringLiteral("aiModeBar"));
    auto *footerRow = new QHBoxLayout(mModeBar);
    footerRow->setContentsMargins(1, 0, 1, 0);
    footerRow->setSpacing(6);

    mTuningBtn = new QPushButton(tr("Параметры"), mModeBar);
    mTuningBtn->setObjectName(QStringLiteral("aiTuningBtn"));
    mTuningBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Sliders, isDarkTheme(), false, 12));
    mTuningBtn->setIconSize(QSize(12, 12));
    mTuningBtn->setCursor(Qt::PointingHandCursor);
    mTuningBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mTuningBtn->setFixedHeight(kFooterPillH);
    mTuningBtn->setToolTip(tr("Параметры запуска: выбор инструментов, глубина рассуждений, экономия токенов и режим «Проектная команда»"));
    connect(mTuningBtn, &QPushButton::clicked, this, &AiChatSessionPane::onToggleTuningPopup);
    footerRow->addWidget(mTuningBtn, 0, Qt::AlignVCenter);

    // Floating zero-reflow popover parented to mModeBar so findChild<...>() on pane keeps working identically
    mTuningPopup = new QFrame(mModeBar, Qt::Popup | Qt::FramelessWindowHint);
    mTuningPopup->setObjectName(QStringLiteral("aiTuningPopup"));
    auto *tuningLay = new QVBoxLayout(mTuningPopup);
    tuningLay->setContentsMargins(10, 10, 10, 10);
    tuningLay->setSpacing(8);

    auto *tuningForm = new QFormLayout();
    tuningForm->setContentsMargins(0, 0, 0, 0);
    tuningForm->setHorizontalSpacing(10);
    tuningForm->setVerticalSpacing(6);

    auto *scopeCb = new AiCleanComboBox(false, mTuningPopup);
    scopeCb->setCompactMetrics(8.5, 7, 18, 5.0);
    mScopeCombo = scopeCb;
    mScopeCombo->setObjectName(QStringLiteral("aiScopeCombo"));
    mScopeCombo->setAccessibleName(tr("Область инструментов"));
    mScopeCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mScopeCombo->setFixedHeight(25);
    mScopeCombo->addItem(tr("Авто (умный подбор)"), static_cast<int>(AiToolScope::Auto));
    mScopeCombo->addItem(tr("Все инструменты"), static_cast<int>(AiToolScope::All));
    {
        int sIdx = mScopeCombo->findData(static_cast<int>(mToolScope));
        if (sIdx < 0) sIdx = 0;
        mScopeCombo->setCurrentIndex(sIdx);
    }
    mScopeCombo->setToolTip(tr(
        "Режим выбора инструментов для нейросети:\n\n"
        "• Авто (рекомендуется) — умный подбор с динамической догрузкой групп:\n"
        "  — В начале диалога передаются ~22 базовых инструмента + нужная группа по вашим файлам и запросу (Word, Excel, DWG, МГЭ/PDF, ТИМ/BIM, ГИП, письма).\n"
        "  — Если в ходе разговора понадобится другой раздел, ИИ сам догрузит нужную группу.\n"
        "  — Экономит в 3–5× входных токенов и заметно повышает точность средних и локальных моделей.\n\n"
        "• Все — передавать сразу весь каталог инструментов на каждом шаге."));
    connect(mScopeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiChatSessionPane::onToolScopeChanged);
    tuningForm->addRow(tr("Инструменты:"), mScopeCombo);

    auto *reasCb = new AiCleanComboBox(false, mTuningPopup);
    reasCb->setCompactMetrics(8.5, 7, 18, 5.0);
    mReasoningCombo = reasCb;
    mReasoningCombo->setObjectName(QStringLiteral("aiReasoningCombo"));
    mReasoningCombo->setAccessibleName(tr("Уровень рассуждений"));
    mReasoningCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mReasoningCombo->setFixedHeight(25);
    mReasoningCombo->addItem(tr("Авто"), static_cast<int>(AiReasoningEffort::Auto));
    mReasoningCombo->addItem(tr("Выкл"), static_cast<int>(AiReasoningEffort::Off));
    mReasoningCombo->addItem(tr("Низкая (~1K)"), static_cast<int>(AiReasoningEffort::Low));
    mReasoningCombo->addItem(tr("Средняя (~4K)"), static_cast<int>(AiReasoningEffort::Medium));
    mReasoningCombo->addItem(tr("Высокая (~12K)"), static_cast<int>(AiReasoningEffort::High));
    mReasoningCombo->setCurrentIndex(qBound(0, static_cast<int>(mReasoningEffort), mReasoningCombo->count() - 1));
    mReasoningCombo->setToolTip(tr(
        "Глубина рассуждений (thinking / reasoning):\n"
        "• Авто — настройка сервера/модели по умолчанию\n"
        "• Выкл — быстрые и самые дешёвые ответы без длинных размышлений\n"
        "• Низкая (~1K ток.) / Средняя (~4K) / Высокая (~12K)\n"
        "Работает с DeepSeek, Qwen, Zhipu GLM, Kimi, GigaChat, YandexGPT, Ollama, vLLM и OpenRouter."));
    connect(mReasoningCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiChatSessionPane::onReasoningEffortChanged);
    tuningForm->addRow(tr("Рассуждения:"), mReasoningCombo);
    tuningLay->addLayout(tuningForm);

    mEconomyBtn = new QPushButton(tr("⚡ Экономия токенов"), mTuningPopup);
    mEconomyBtn->setObjectName(QStringLiteral("aiEconomyBtn"));
    mEconomyBtn->setCheckable(true);
    mEconomyBtn->setChecked(mEconomyMode);
    mEconomyBtn->setCursor(Qt::PointingHandCursor);
    mEconomyBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mEconomyBtn->setFixedHeight(26);
    mEconomyBtn->setToolTip(tr(
        "Режим экономии токенов (−65% входных токенов на каждый шаг):\n"
        "• Компактный системный гайд (~1.5K вместо ~16K токенов)\n"
        "• Компактные схемы инструментов и умеренный лимит вывода."));
    mEconomyBtn->setAccessibleName(tr("Эконом"));
    connect(mEconomyBtn, &QPushButton::toggled, this, &AiChatSessionPane::onEconomyModeToggled);
    tuningLay->addWidget(mEconomyBtn);

    mProjectTeamBtn = new QPushButton(tr("👥 Проектная команда"), mTuningPopup);
    mProjectTeamBtn->setObjectName(QStringLiteral("aiProjectTeamBtn"));
    mProjectTeamBtn->setCheckable(true);
    mProjectTeamBtn->setChecked(mProjectTeamMode);
    mProjectTeamBtn->setCursor(Qt::PointingHandCursor);
    mProjectTeamBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mProjectTeamBtn->setFixedHeight(26);
    mProjectTeamBtn->setToolTip(tr(
        "Режим «Проектная команда» (ГИП-оркестратор поверх project_twin.json):\n"
        "• Декомпозирует задачу на изолированные субагенты дисциплин (АР, КР, ЭОМ/ОВ/ВК, Нормоконтролёр)\n"
        "• Каждый субагент работает строго в режиме ТОЛЬКО ЧТЕНИЕ\n"
        "• ГИП собирает единый отчёт и список мероприятий к согласованию."));
    mProjectTeamBtn->setAccessibleName(tr("Проектная команда"));
    connect(mProjectTeamBtn, &QPushButton::toggled, this, &AiChatSessionPane::onProjectTeamModeToggled);
    tuningLay->addWidget(mProjectTeamBtn);

    updateTuningButtonSummary();

    mStatusLabel = new AiElidedStripLabel(mModeBar);
    mStatusLabel->setObjectName(QStringLiteral("aiStatusLabel"));
    mStatusLabel->setText(tr("Готов"));
    mStatusLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    mStatusLabel->setElideMode(Qt::ElideLeft);
    mStatusLabel->setFixedHeight(kFooterPillH);
    footerRow->addWidget(mStatusLabel, 1, Qt::AlignVCenter);

    mPrivacyStatusLabel = new QLabel(mModeBar);
    mPrivacyStatusLabel->setObjectName(QStringLiteral("aiPrivacyStatusLabel"));
    {
        QFont pf = mPrivacyStatusLabel->font();
        pf.setPointSize(8);
        mPrivacyStatusLabel->setFont(pf);
    }
    mPrivacyStatusLabel->setAlignment(Qt::AlignCenter);
    mPrivacyStatusLabel->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mPrivacyStatusLabel->setFixedHeight(kFooterPillH);
    mPrivacyStatusLabel->setCursor(Qt::PointingHandCursor);
    mPrivacyStatusLabel->setTextFormat(Qt::RichText);
    mPrivacyStatusLabel->setOpenExternalLinks(false);
    connect(mPrivacyStatusLabel, &QLabel::linkActivated, this, [this](const QString &) {
        onSettingsClickedAtTab(1);
    });
    footerRow->addWidget(mPrivacyStatusLabel, 0, Qt::AlignVCenter);
    updatePrivacyBadge();
    if (mActiveProfileIndex >= 0 && mActiveProfileIndex < mProfiles.size()) {
        applyCorporateProfileUsageDefaults(mProfiles.at(mActiveProfileIndex), false);
    }
    root->addWidget(mModeBar);
}

void AiChatSessionPane::onToggleChatSearch()
{
    if (!mChatSearchBar || !mChatSearchEdit) return;
    const bool show = !mChatSearchBar->isVisible() || !mChatSearchEdit->hasFocus();
    mChatSearchBar->setVisible(show);
    if (show) {
        mChatSearchEdit->setFocus();
        mChatSearchEdit->selectAll();
    }
}

void AiChatSessionPane::onChatSearchFind(bool backward)
{
    if (!mChatView || !mChatSearchEdit) return;
    const QString query = mChatSearchEdit->text().trimmed();
    if (query.isEmpty()) {
        if (mChatSearchStatus) mChatSearchStatus->clear();
        return;
    }

    QTextDocument::FindFlags flags;
    if (backward) flags |= QTextDocument::FindBackward;

    bool found = mChatView->find(query, flags);
    if (!found) {
        // Wrap around from start / end
        mChatView->moveCursor(backward ? QTextCursor::End : QTextCursor::Start);
        found = mChatView->find(query, flags);
    }

    if (mChatSearchStatus) {
        if (!found) {
            mChatSearchStatus->setText(tr("Нет совпадений"));
            mChatSearchStatus->setStyleSheet(QStringLiteral("color:#ef4444; font-size:85%;"));
        } else {
            // Count total matches in plain text for instant feedback
            const QString plain = mChatView->toPlainText();
            int total = 0;
            int pos = 0;
            while ((pos = plain.indexOf(query, pos, Qt::CaseInsensitive)) != -1) {
                ++total;
                pos += query.size();
                if (total >= 999) break;
            }
            mChatSearchStatus->setText(tr("Найдено: %1").arg(total));
            mChatSearchStatus->setStyleSheet(QStringLiteral("color:#22c55e; font-size:85%;"));
        }
    }
}

void AiChatSessionPane::onSessionInfoClicked()
{
    if (!mService) return;
    const QJsonObject res = mService->executeTool("get_context", QJsonObject{});
    const QJsonObject ctx = res.value("result").toObject();
    const QJsonObject user = ctx.value("current_user").toObject();
    const auto prof = currentProfile();

    QStringList lines;
    lines << tr("<h3 style='margin:0 0 8px 0;'>Контекст и диагностика текущей сессии</h3>");
    lines << tr("<p style='margin:3px 0;'><b>Модель:</b> %1 (<code>%2</code>) · %3</p>")
                 .arg(prof.displayName.toHtmlEscaped(),
                      prof.model.toHtmlEscaped(),
                      prof.supportsVision ? tr("👁 Vision") : tr("📝 Текст"));
    lines << tr("<p style='margin:3px 0;'><b>Пользователь:</b> %1 (%2)</p>")
                 .arg(user.value("name").toString("-").toHtmlEscaped(),
                      user.value("position").toString("-").toHtmlEscaped());
    lines << tr("<p style='margin:3px 0;'><b>База данных:</b> %1</p>")
                 .arg(ctx.value("base_name").toString("-").toHtmlEscaped());
    lines << tr("<p style='margin:3px 0;'><b>Хранилище сессий:</b> %1</p>")
                 .arg(AiSessionStore::sessionStorageLabel().toHtmlEscaped());

    const QJsonArray wins = ctx.value("open_windows").toArray();
    if (wins.isEmpty()) {
        lines << tr("<p style='margin:3px 0;'><b>Открытые окна:</b> нет</p>");
    } else {
        QStringList titles;
        for (const QJsonValue &wv : wins) {
            const QJsonObject w = wv.toObject();
            QString t = w.value("title").toString().toHtmlEscaped();
            if (w.value("active").toBool()) t = "<b>" + t + "</b> (активное)";
            titles.append(t);
        }
        lines << tr("<p style='margin:3px 0;'><b>Открытые окна (%1):</b> %2</p>").arg(wins.size()).arg(titles.join("; "));
    }

    if (mAttachedDocs.isEmpty()) {
        lines << tr("<p style='margin:3px 0;'><b>Прикреплённые документы БД:</b> нет</p>");
    } else {
        QStringList docLinks;
        for (const auto &d : mAttachedDocs) {
            docLinks << QString("<a href=\"vproject://plot/%1\">#%1 %2</a>").arg(d.plotId).arg(d.label.toHtmlEscaped());
        }
        lines << tr("<p style='margin:3px 0;'><b>Прикреплённые документы БД (%1):</b> %2</p>")
                     .arg(mAttachedDocs.size()).arg(docLinks.join(", "));
    }

    if (!mAttachedLocalFiles.isEmpty()) {
        QStringList fnList;
        for (const QString &fp : mAttachedLocalFiles) {
            fnList << QString("<code>%1</code>").arg(QFileInfo(fp).fileName().toHtmlEscaped());
        }
        lines << tr("<p style='margin:3px 0;'><b>Прикреплённые локальные файлы (%1):</b> %2</p>")
                     .arg(mAttachedLocalFiles.size()).arg(fnList.join(", "));
    }

    if (!mAttachedLocalFolders.isEmpty()) {
        QStringList dirList;
        for (const QString &dp : mAttachedLocalFolders) {
            dirList << QString("<code>%1</code>").arg(QDir::toNativeSeparators(dp).toHtmlEscaped());
        }
        lines << tr("<p style='margin:3px 0;'><b>Прикреплённые папки (только чтение, %1):</b> %2</p>")
                     .arg(mAttachedLocalFolders.size()).arg(dirList.join(", "));
    }

    const QJsonObject dwgCaps = ctx.value("dwg_capabilities").toObject();
    lines << tr("<p style='margin:3px 0;'><b>DWG-ядро:</b> AiDwgCore (%1) · AutoCAD Core Console (%2)</p>")
                 .arg(dwgCaps.value("dwg_core_available").toBool() ? tr("доступен") : tr("нет"),
                      dwgCaps.value("autocad_console_available").toBool() ? tr("найден") : tr("не установлен"));

    QStringList grpList = mActiveToolGroups.values();
    grpList.sort();
    lines << tr("<p style='margin:3px 0;'><b>Набор инструментов:</b> %1%2</p>")
                 .arg(mToolScope == AiToolScope::Auto ? tr("Авто (динамический)") : tr("Все инструменты"),
                      (mToolScope == AiToolScope::Auto && !grpList.isEmpty())
                          ? tr(" · активные группы: <code>%1</code>").arg(grpList.join(", ").toHtmlEscaped())
                          : QString());
    lines << tr("<p style='margin:3px 0;'><b>Токены за сессию:</b> вход %1 · выход %2</p>")
                 .arg(mSessionPromptTokens).arg(mSessionCompletionTokens);

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Контекст и диагностика сессии ИИ"));
    dlg.resize(560, 360);
    auto *lay = new QVBoxLayout(&dlg);
    auto *browser = new QTextBrowser(&dlg);
    browser->setOpenExternalLinks(false);
    browser->setOpenLinks(false);
    browser->setHtml(lines.join("\n"));
    connect(browser, &QTextBrowser::anchorClicked, this, [this, &dlg](const QUrl &u) {
        dlg.accept();
        onAnchorClicked(u);
    });
    lay->addWidget(browser, 1);

    auto *btns = new QHBoxLayout();
    auto *copyBtn = new QPushButton(tr("Копировать"), &dlg);
    connect(copyBtn, &QPushButton::clicked, &dlg, [browser]() {
        QApplication::clipboard()->setText(browser->toPlainText());
    });
    auto *closeBtn = new QPushButton(tr("Закрыть"), &dlg);
    closeBtn->setDefault(true);
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    btns->addWidget(copyBtn);
    btns->addStretch(1);
    btns->addWidget(closeBtn);
    lay->addLayout(btns);
    dlg.exec();
}

void AiChatSessionPane::onFontDecreaseClicked()
{
    emit fontSizeDeltaRequested(-1);
}

void AiChatSessionPane::onFontIncreaseClicked()
{
    emit fontSizeDeltaRequested(+1);
}

void AiChatSessionPane::applyCorporateProfileUsageDefaults(const AiProviderProfile &p, bool showNote)
{
    const bool lockReas = p.isCorporate && p.enforceUsageDefaults && p.defaultReasoningEffort >= 0;
    const bool lockEcon = p.isCorporate && p.enforceUsageDefaults && p.defaultEconomyMode >= 0;
    const bool lockScope = p.isCorporate && p.enforceUsageDefaults && p.defaultToolScope >= 0;

    QStringList appliedNotes;
    if (p.isCorporate) {
        if (p.defaultReasoningEffort >= 0) {
            const auto eff = AiLlmClient::reasoningEffortFromInt(p.defaultReasoningEffort);
            if (mReasoningEffort != eff) {
                mReasoningEffort = eff;
                mReasoningFallbackPending = false;
                appliedNotes << tr("рассуждения: <b>%1</b>").arg(AiLlmClient::reasoningEffortLabel(eff).toHtmlEscaped());
            }
        }
        if (p.defaultEconomyMode >= 0) {
            const bool econ = (p.defaultEconomyMode != 0);
            if (mEconomyMode != econ) {
                mEconomyMode = econ;
                appliedNotes << tr("экономия токенов: <b>%1</b>").arg(econ ? tr("Вкл") : tr("Выкл"));
            }
        }
        if (p.defaultToolScope >= 0) {
            const auto sc = AiAgentService::toolScopeFromInt(p.defaultToolScope);
            if (mToolScope != sc) {
                mToolScope = sc;
                appliedNotes << tr("инструменты: <b>%1</b>").arg(sc == AiToolScope::Auto ? tr("Авто") : tr("Все"));
            }
        }
        if (p.defaultMaxAgentSteps > 0) {
            if (mMaxAgentSteps != p.defaultMaxAgentSteps) {
                mMaxAgentSteps = qBound(1, p.defaultMaxAgentSteps, 250);
                appliedNotes << tr("лимит шагов: <b>%1</b>").arg(mMaxAgentSteps);
            }
        }
        if (p.defaultPromptCaching >= 0) {
            const bool cacheOn = (p.defaultPromptCaching != 0);
            if (mEnablePromptCaching != cacheOn) {
                mEnablePromptCaching = cacheOn;
                appliedNotes << tr("кэш промпта: <b>%1</b>").arg(cacheOn ? tr("Вкл") : tr("Выкл"));
            }
        }
    }

    if (mReasoningCombo) {
        const QSignalBlocker blk(mReasoningCombo);
        mReasoningCombo->setCurrentIndex(qBound(0, static_cast<int>(mReasoningEffort), mReasoningCombo->count() - 1));
        mReasoningCombo->setEnabled(!lockReas);
        if (lockReas) {
            mReasoningCombo->setToolTip(tr("🔒 Зафиксировано администратором для корпоративного профиля «%1».").arg(p.displayName));
        } else {
            mReasoningCombo->setToolTip(tr("Глубина рассуждений (thinking) модели"));
        }
    }
    if (mEconomyBtn) {
        const QSignalBlocker blk(mEconomyBtn);
        mEconomyBtn->setChecked(mEconomyMode);
        mEconomyBtn->setEnabled(!lockEcon);
        if (lockEcon) {
            mEconomyBtn->setToolTip(tr("🔒 Зафиксировано администратором для корпоративного профиля «%1».").arg(p.displayName));
        } else {
            mEconomyBtn->setToolTip(tr("Режим экономии токенов (компактные схемы инструментов)"));
        }
    }
    if (mScopeCombo) {
        const QSignalBlocker blk(mScopeCombo);
        int sIdx = mScopeCombo->findData(static_cast<int>(mToolScope));
        if (sIdx < 0) sIdx = 0;
        mScopeCombo->setCurrentIndex(sIdx);
        mScopeCombo->setEnabled(!lockScope);
        if (lockScope) {
            mScopeCombo->setToolTip(tr("🔒 Зафиксировано администратором для корпоративного профиля «%1».").arg(p.displayName));
        } else {
            mScopeCombo->setToolTip(tr("Режим подбора инструментов (Авто экономит токены в 3–5×)"));
        }
    }

    updateTuningButtonSummary();
    if (showNote && p.enforceUsageDefaults && hasUserMessages() && !appliedNotes.isEmpty()) {
        appendSystemNote(tr("🏢 Параметры администратора применены (зафиксированы): %1.")
                             .arg(appliedNotes.join(QStringLiteral(" · "))));
    }
}

void AiChatSessionPane::updateTuningButtonSummary()
{
    if (!mTuningBtn) return;
    QStringList activeTags;
    if (mEconomyMode) activeTags << tr("Эконом");
    if (mProjectTeamMode) activeTags << tr("Команда");
    if (mToolScope == AiToolScope::All) activeTags << tr("Все инстр.");
    if (mReasoningEffort != AiReasoningEffort::Auto) {
        activeTags << AiLlmClient::reasoningEffortLabel(mReasoningEffort);
    }
    const bool hasCustom = !activeTags.isEmpty();
    mTuningBtn->setText(hasCustom
                            ? tr("Параметры · %1").arg(activeTags.join(QStringLiteral(", ")))
                            : tr("Параметры"));
    if (mTuningBtn->property("hasCustomTuning").toBool() != hasCustom) {
        mTuningBtn->setProperty("hasCustomTuning", hasCustom);
        if (mTuningBtn->style()) {
            mTuningBtn->style()->unpolish(mTuningBtn);
            mTuningBtn->style()->polish(mTuningBtn);
        }
    }
    mTuningBtn->updateGeometry();
}

void AiChatSessionPane::onToggleTuningPopup()
{
    if (!mTuningPopup || !mTuningBtn) return;
    if (mTuningPopup->isVisible()) {
        mTuningPopup->hide();
        return;
    }
    const int popW = 286;
    mTuningPopup->adjustSize();
    const int popH = qMax(148, mTuningPopup->sizeHint().height());
    mTuningPopup->resize(popW, popH);
    QPoint pos = mTuningBtn->mapToGlobal(QPoint(0, -popH - 4));
    if (QScreen *scr = QGuiApplication::screenAt(mTuningBtn->mapToGlobal(QPoint(0, 0)))) {
        const QRect avail = scr->availableGeometry();
        if (pos.x() + popW > avail.right()) pos.setX(qMax(avail.left(), avail.right() - popW));
        if (pos.y() < avail.top()) {
            pos.setY(qMin(avail.bottom() - popH, mTuningBtn->mapToGlobal(QPoint(0, mTuningBtn->height() + 4)).y()));
        }
    }
    mTuningPopup->move(pos);
    mTuningPopup->show();
    mTuningPopup->raise();
}

void AiChatSessionPane::loadSettings()
{
    // Shared settings are owned and loaded by AiChatDockWidget and pushed via applySharedSettings().
}

void AiChatSessionPane::saveSettings()
{
    emit globalPrefsChanged(mActiveProfileId, mExecutionMode, mReasoningEffort, mToolScope, mEconomyMode);
}

void AiChatSessionPane::refreshProfileComboLabels()
{
    if (!mProfileCombo) return;
    if (mProfiles.isEmpty()) {
        mActiveProfileIndex = -1;
        mActiveProfileId.clear();
        mProfileCombo->blockSignals(true);
        mProfileCombo->clear();
        mProfileCombo->addItem(tr("➕ Нет профилей — открыть Настройки…"), QStringLiteral("__manage_profiles__"));
        mProfileCombo->setCurrentIndex(0);
        mProfileCombo->setToolTip(tr("Список «Мои профили» пуст. Нажмите, чтобы открыть Настройки и добавить модель или CLI-подписку."));
        mProfileCombo->blockSignals(false);
        updatePrivacyBadge();
        return;
    }

    // Re-resolve active index by stable mActiveProfileId first
    if (!mActiveProfileId.isEmpty()) {
        for (int i = 0; i < mProfiles.size(); ++i) {
            if (mProfiles[i].id == mActiveProfileId) {
                mActiveProfileIndex = i;
                break;
            }
        }
    }
    mActiveProfileIndex = qBound(0, mActiveProfileIndex, mProfiles.size() - 1);
    mActiveProfileId = mProfiles[mActiveProfileIndex].id;

    const QList<int> visibleIndices = AiSettingsDialog::chatVisibleProfileIndices(mProfiles, mActiveProfileIndex);

    mProfileCombo->blockSignals(true);
    mProfileCombo->clear();
    int selectedComboRow = 0;
    for (int idx : visibleIndices) {
        if (idx < 0 || idx >= mProfiles.size()) continue;
        const auto &p = mProfiles.at(idx);
        const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
        const QString corpPrefix = p.isCorporate ? QStringLiteral("🏢 ") : QString();
        const QString badge = p.supportsVision ? QStringLiteral("👁 ") : QStringLiteral("📝 ");
        const QString label = corpPrefix + badge + p.displayName;
        mProfileCombo->addItem(label, p.id);
        const int row = mProfileCombo->count() - 1;
        const QString corpLine = p.isCorporate
            ? tr("🏢 Корпоративный профиль (настроен администратором)\n")
            : QString();
        mProfileCombo->setItemData(
            row,
            corpLine + tr("%1\nПровайдер: %2\nМодель: %3\nКонтур: %4\nРежим: %5")
                .arg(p.displayName,
                     AiLlmClient::providerTypeName(p.provider),
                     p.model,
                     AiPrivacyShield::tierLongDescription(tier),
                     p.supportsVision ? tr("👁 Мультимодальная (умеет читать PDF-сканы и изображения)")
                                      : tr("📝 Только текст (сканы читаются только через Windows OCR)")),
            Qt::ToolTipRole);
        if (idx == mActiveProfileIndex) {
            selectedComboRow = row;
        }
    }
    mProfileCombo->insertSeparator(mProfileCombo->count());
    mProfileCombo->addItem(tr("⚙ Настроить профили…"), QStringLiteral("__manage_profiles__"));
    mProfileCombo->setCurrentIndex(selectedComboRow);
    if (selectedComboRow >= 0 && selectedComboRow < mProfileCombo->count()) {
        mProfileCombo->setToolTip(mProfileCombo->itemData(selectedComboRow, Qt::ToolTipRole).toString());
    }
    if (QAbstractItemView *v = mProfileCombo->view()) {
        v->setTextElideMode(Qt::ElideNone);
        QFont f = mProfileCombo->font();
        f.setPointSizeF(8.5);
        const QFontMetrics fm(f);
        int maxW = 180;
        for (int i = 0; i < mProfileCombo->count(); ++i) {
            maxW = qMax(maxW, fm.horizontalAdvance(mProfileCombo->itemText(i)) + 30);
        }
        v->setMinimumWidth(qBound(180, maxW, 420));
    }
    mProfileCombo->blockSignals(false);
    updatePrivacyBadge();
}

void AiChatSessionPane::updatePrivacyBadge()
{
    if (!mPrivacyStatusLabel) return;
    if (AiPrivacyShield::isLocalPilotProfile()) {
        mPrivacyStatusLabel->setText(QStringLiteral("🔒 Локальный пилот"));
        mPrivacyStatusLabel->setToolTip(tr(
            "Активен принудительный локальный профиль пилота (LocalPilot).\n"
            "Сетевые запросы, веб-поиск, MCP-мост, авторасписания и внешние модели отключены.\n"
            "Доступны локальное чтение документов, сверка и расчёт ведомостей без ключей ИИ."));
        return;
    }
    if (mProfiles.isEmpty()) {
        mPrivacyStatusLabel->setText(QStringLiteral("⚙️ Нет профиля"));
        mPrivacyStatusLabel->setToolTip(tr(
            "Список «Мои профили» пуст.\n"
            "Откройте Настройки → «+ Добавить», чтобы подключить API-модель, локальный сервер или CLI-подписку."));
        const bool dark = isDarkTheme();
        const QString bg = dark ? QStringLiteral("#232933") : QStringLiteral("#f1f5f9");
        const QString fg = dark ? QStringLiteral("#cbd5e1") : QStringLiteral("#475569");
        const QString bd = dark ? QStringLiteral("#475569") : QStringLiteral("#cbd5e1");
        mLastPrivacyBadgeThemeKey = (dark ? 10 : 0) + 99;
        mPrivacyStatusLabel->setStyleSheet(QStringLiteral(
            "QLabel#aiPrivacyStatusLabel { background-color: %1; color: %2; border: 1px solid %3; "
            "border-radius: 4px; padding: 0px 6px; }")
            .arg(bg, fg, bd));
        return;
    }
    const auto p = currentProfile();
    const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
    const bool dlpActive = AiPrivacyShield::scopeAppliesToTier(mPrivacyConfig.dlpMaskingScope, tier);
    const bool visBlocked = AiPrivacyShield::scopeAppliesToTier(mPrivacyConfig.blockVisionScope, tier);
    const bool zdrActive = (p.provider == AiProviderType::OpenRouter || p.baseUrl.contains(QLatin1String("openrouter.ai"), Qt::CaseInsensitive)) &&
                           (mPrivacyConfig.openRouterDenyDataCollection || mPrivacyConfig.openRouterStrictZdr);

    QString label = AiPrivacyShield::tierBadge(tier) + QLatin1Char(' ') + AiPrivacyShield::tierShortLabel(tier);
    if (dlpActive || visBlocked) {
        label += QStringLiteral(" 🛡️");
    }

    QStringList tipLines;
    tipLines << tr("Контур передачи данных: %1").arg(AiPrivacyShield::tierLongDescription(tier));
    tipLines << tr("Адрес сервера: %1").arg(p.baseUrl.isEmpty() ? tr("(не указан)") : p.baseUrl);
    if (dlpActive) {
        QString dlpTip = tr("🛡️ DLP-маскировка (организации, ФИО, проекты, реквизиты, пути, стоп-слова): ВКЛ (обратимая, только в ОЗУ)");
        if (mDlpVault.uniqueCount() > 0) {
            dlpTip += tr(" · активно токенов в сессии: %1").arg(mDlpVault.uniqueCount());
        }
        tipLines << dlpTip;
    }
    if (visBlocked) {
        tipLines << tr("🚫 Отправка изображений/превью (Vision) во внешнее облако: ЗАБЛОКИРОВАНА");
    }
    if (zdrActive) {
        tipLines << tr("🔒 OpenRouter Zero Data Retention: %1")
                        .arg(mPrivacyConfig.openRouterStrictZdr ? tr("Строгий ZDR + запрет сбора") : tr("Запрет сбора (data_collection=deny)"));
    }
    if (!mPrivacyConfig.confidentialProjectIds.isEmpty()) {
        tipLines << tr("🔐 Закрытые проекты (без внешних облаков): %1")
                        .arg(AiPrivacyShield::formatProjectIdList(mPrivacyConfig.confidentialProjectIds));
    }
    if (mPrivacyConfig.policyLockedByAdmin) {
        tipLines << tr("⚙️ Действует корпоративная политика безопасности администратора (GPO).");
    }
    tipLines << tr("Нажмите, чтобы открыть настройки конфиденциальности и DLP.");
    mPrivacyStatusLabel->setToolTip(tipLines.join(QLatin1Char('\n')));

    const bool dark = isDarkTheme();
    QString bg, fg, bd;
    if (tier == AiProviderTrustTier::Local) {
        bg = dark ? QStringLiteral("#182c25") : QStringLiteral("#eef7f2");
        fg = dark ? QStringLiteral("#86efac") : QStringLiteral("#1f6b47");
        bd = dark ? QStringLiteral("#2d5e48") : QStringLiteral("#b7dec9");
    } else if (tier == AiProviderTrustTier::RussianCloud) {
        bg = dark ? QStringLiteral("#1b2738") : QStringLiteral("#eef4fb");
        fg = dark ? QStringLiteral("#93c5fd") : QStringLiteral("#255387");
        bd = dark ? QStringLiteral("#334e6f") : QStringLiteral("#bfd4ee");
    } else {
        bg = dark ? QStringLiteral("#232933") : QStringLiteral("#f1f5f9");
        fg = dark ? QStringLiteral("#cbd5e1") : QStringLiteral("#334155");
        bd = dark ? QStringLiteral("#475569") : QStringLiteral("#cbd5e1");
    }
    const int themeKey = (dark ? 10 : 0) + static_cast<int>(tier);
    if (mLastPrivacyBadgeThemeKey != themeKey) {
        mLastPrivacyBadgeThemeKey = themeKey;
        mPrivacyStatusLabel->setStyleSheet(QStringLiteral(
            "QLabel#aiPrivacyStatusLabel { background-color: %1; color: %2; border: 1px solid %3; "
            "border-radius: 4px; padding: 0px 6px; }")
            .arg(bg, fg, bd));
    }
    const QString richBadge = QStringLiteral("<a href=\"privacy\" style=\"color:%1; text-decoration:none;\">%2</a>")
                                  .arg(fg, label.toHtmlEscaped());
    if (mPrivacyStatusLabel->text() != richBadge) {
        mPrivacyStatusLabel->setText(richBadge);
    }
}

AiProviderProfile AiChatSessionPane::currentProfile() const
{
    if (mProfiles.isEmpty()) {
        return AiProviderProfile{};
    }
    if (mActiveProfileIndex >= 0 && mActiveProfileIndex < mProfiles.size()) {
        return mProfiles.at(mActiveProfileIndex);
    }
    return mProfiles.first();
}

AiProviderProfile AiChatSessionPane::helperProfile() const
{
    if (mHelperProfileIndex >= 0 && mHelperProfileIndex < mProfiles.size()) {
        return mProfiles.at(mHelperProfileIndex);
    }
    return currentProfile();
}

QString AiChatSessionPane::effectiveSystemPrompt() const
{
    if (mHasCustomSystemPrompt && !mSystemPrompt.trimmed().isEmpty()) {
        QString prompt = mSystemPrompt;
        if (!currentProfile().supportsVision) {
            prompt += QStringLiteral(
                "\n\n[Режим модели: только текст (без Vision)] PNG-изображения не передаются в диалог модели. "
                "Для анализа и ревью DWG/PDF опирайся на inspect_dwg, audit_dwg, extract_dwg_data, query_dwg_spatial и read_document_content; "
                "вызывай render_dwg_preview / render_dwg_region / inspect_document_images только если пользователь явно попросил показать превью или требуется OCR скана.");
        }
        return prompt;
    }

    AiSystemPromptOptions opts;
    opts.compact = mEconomyMode;
    opts.supportsVision = currentProfile().supportsVision;
    opts.dynamicToolGroups = (mToolScope == AiToolScope::Auto);
    opts.activeToolGroups = mActiveToolGroups;
    return AiDomainGuide::assembleSystemPrompt(opts);
}

void AiChatSessionPane::onProfileChanged(int comboIndex)
{
    if (!mProfileCombo || comboIndex < 0 || comboIndex >= mProfileCombo->count()) return;
    const QString pid = mProfileCombo->itemData(comboIndex, Qt::UserRole).toString();
    if (pid == QLatin1String("__manage_profiles__")) {
        refreshProfileComboLabels();
        emit settingsRequested(0);
        return;
    }
    int realIdx = -1;
    for (int i = 0; i < mProfiles.size(); ++i) {
        if (mProfiles[i].id == pid) { realIdx = i; break; }
    }
    if (realIdx < 0 || realIdx == mActiveProfileIndex) return;
    // QUOTA01: a different provider/model/baseUrl/extraParam invalidates the remote CLI session.
    resetCliSessionState();

    mActiveProfileIndex = realIdx;
    mActiveProfileId = mProfiles[realIdx].id;
    mReasoningFallbackPending = false;
    mShownCapabilityNotices.clear();
    applyCorporateProfileUsageDefaults(mProfiles[realIdx], true);
    if (mMessages.size() == 1 &&
        mMessages[0].toObject().value(QStringLiteral("role")).toString() == QLatin1String("system")) {
        mMessages[0] = QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                                   {QStringLiteral("content"), effectiveSystemPrompt()}};
    }
    saveSettings();
    updatePrivacyBadge();
    updateAttachmentsBar();
    updateIdleStatusLabel();
    updateTuningButtonSummary();
    mProfileCombo->setToolTip(mProfileCombo->itemData(comboIndex, Qt::ToolTipRole).toString());
}

void AiChatSessionPane::onExecutionModeChanged(int index)
{
    if (index < 0 || index > static_cast<int>(AiExecutionMode::Autonomous)) return;
    mExecutionMode = static_cast<AiExecutionMode>(index);
    saveSettings();
    updateIdleStatusLabel();
}

void AiChatSessionPane::onReasoningEffortChanged(int index)
{
    if (!mReasoningCombo || index < 0 || index >= mReasoningCombo->count()) return;
    const AiReasoningEffort next = AiLlmClient::reasoningEffortFromInt(mReasoningCombo->itemData(index).toInt());
    if (mReasoningEffort == next) return;
    mReasoningEffort = next;
    mReasoningFallbackPending = false;
    saveSettings();
    updateTuningButtonSummary();
}

void AiChatSessionPane::onToolScopeChanged(int index)
{
    if (!mScopeCombo || index < 0 || index >= mScopeCombo->count()) return;
    const AiToolScope next = AiAgentService::toolScopeFromInt(mScopeCombo->itemData(index).toInt());
    if (mToolScope == next) return;
    mToolScope = next;
    saveSettings();
    updateTuningButtonSummary();
}

void AiChatSessionPane::expandToolGroupsForTurn(const QString &userText)
{
    QStringList exts;
    for (const QString &fp : mAttachedLocalFiles) {
        const QString e = QFileInfo(fp).suffix().toLower();
        if (!e.isEmpty()) exts.append(e);
    }
    if (!mAttachedLocalFolders.isEmpty()) {
        mActiveToolGroups.insert(QStringLiteral("local_folders"));
    }
    for (const QString &dp : mAttachedLocalFolders) {
        const QJsonObject sum = AiAgentService::inspectAttachedFolderSummary(dp, 1);
        const QJsonObject extObj = sum.value(QStringLiteral("extension_counts")).toObject();
        for (auto it = extObj.constBegin(); it != extObj.constEnd(); ++it) {
            const QString e = it.key().trimmed().toLower();
            if (!e.isEmpty() && !e.startsWith('(')) exts.append(e);
        }
        if (!AiProjectTwinSync::findProjectTwinInFolder(dp, false).isEmpty()) {
            mActiveToolGroups.insert(QStringLiteral("bim"));
        }
    }
    {
        auto *host = AiHostRegistry::host();
        for (const auto &d : mAttachedDocs) {
            AiHostDocumentInfo docInfo;
            if (host->getDocumentInfo(d.plotId, docInfo)) {
                const QString e = docInfo.extension.trimmed().toLower();
                if (!e.isEmpty()) exts.append(e);
            }
        }
    }
    const QSet<QString> detected = AiAgentService::detectToolGroupsForContext(userText, exts);
    for (const QString &g : detected) {
        mActiveToolGroups.insert(g);
    }
}

QJsonArray AiChatSessionPane::activeToolsForCurrentTurn() const
{
    if (!mService) return QJsonArray();
    const bool compact = mEconomyMode || AiCliSubscriptionBackend::isCliProvider(currentProfile().provider);
    if (mToolScope == AiToolScope::Auto) {
        return mService->openAiToolDefinitionsForGroups(compact, mActiveToolGroups);
    }
    return mService->openAiToolDefinitions(compact, mToolScope);
}

namespace {
struct CustomWorkflowItem {
    QString title;
    QString prompt;
    bool isCompanyWide = false;
};

QString userCustomWorkflowsPath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    return QDir(dir).filePath(QStringLiteral("ai_custom_workflows.json"));
}

QList<CustomWorkflowItem> loadCustomWorkflows()
{
    QList<CustomWorkflowItem> out;
    auto loadFile = [&](const QString &path, bool company) {
        QJsonDocument d;
        QString err;
        if (!AiFileBoundaryPolicy::readStateJson(path, d, &err)) {
            qWarning("%s", qPrintable(err));
            return;
        }
        const QJsonArray arr = d.isArray() ? d.array() : d.object().value("workflows").toArray();
        for (const QJsonValue &v : arr) {
            const QJsonObject o = v.toObject();
            const QString t = o.value("title").toString().trimmed();
            const QString p = o.value("prompt").toString().trimmed();
            if (!t.isEmpty() && !p.isEmpty()) {
                out.append(CustomWorkflowItem{t, p, company});
            }
        }
    };
    const QString appDir = QCoreApplication::applicationDirPath();
    loadFile(QDir(appDir).filePath(QStringLiteral("ai_custom_workflows.json")), true);
    loadFile(userCustomWorkflowsPath(), false);
    return out;
}

void saveUserCustomWorkflows(const QList<CustomWorkflowItem> &items)
{
    QJsonArray arr;
    for (const auto &it : items) {
        if (it.isCompanyWide) continue;
        arr.append(QJsonObject{{"title", it.title}, {"prompt", it.prompt}});
    }
    AiFileBoundaryPolicy::writeFileAtomic(userCustomWorkflowsPath(), QJsonDocument(QJsonObject{{"workflows", arr}}).toJson(QJsonDocument::Indented));
}
} // namespace

namespace {
struct BuiltInWorkflowDef {
    QString id;
    QString menuTitle;
    QString cardTitle;
    QString cardSubtitle;
    QString prompt;
    int defaultPriority = 0; // >0 = shown by default in Quick Start before personal usage stats accumulate
    bool separatorBefore = false;
};

QList<BuiltInWorkflowDef> builtInWorkflowCatalog()
{
    const bool hasHostDms = AiHostRegistry::hasCustomHost() && AiHostRegistry::host()->hasHostDomainGuide();
    if (!hasHostDms) {
        return {
            {QStringLiteral("wf_sa_1"),
             QObject::tr("1. Ревью документа Word / PDF (ГОСТ / СП)"),
             QObject::tr("📝 Проверить документ Word / PDF"),
             QObject::tr("Структура, ГОСТ/СП, противоречия и замечания"),
             QObject::tr("Проведи подробное инженерное ревью прикреплённых документов (или уточни, какой файл проверить). "
                         "Проверь структуру, полноту разделов, числовые и логические противоречия, актуальность ГОСТ/СП и опечатки. "
                         "Выдай таблицу замечаний и предложи правки."),
             6, false},
            {QStringLiteral("wf_sa_2"),
             QObject::tr("2. Ревизия чертежа DWG / DXF"),
             QObject::tr("📐 Нормоконтроль чертежа DWG"),
             QObject::tr("Штамп, перебитые размеры, слои, коллизии и Xref"),
             QObject::tr("Проведи полную техническую ревизию прикреплённого DWG/DXF-чертежа через audit_dwg и query_dwg_spatial: "
                         "перебитые размеры, заполнение штампа, устаревшие ГОСТ/СП, коллизии, дубликаты и объекты на слое 0. "
                         "Выдай таблицу замечаний и предложи исправления."),
             5, false},
            {QStringLiteral("wf_sa_3"),
             QObject::tr("3. Аудит формул и ВОР в Excel"),
             QObject::tr("📊 Аудит формул и ВОР Excel"),
             QObject::tr("Ошибки #REF!/#DIV/0!, ручные итоги и сверка сумм"),
             QObject::tr("Проверь прикреплённую таблицу Excel через inspect_excel_structure и audit_excel_formulas: "
                         "найди ошибки формул, вбитые вручную итоги, сдвиги диапазонов и арифметические расхождения."),
             4, false},
            {QStringLiteral("wf_sa_4"),
             QObject::tr("4. Спецификация ГОСТ 21.110 из DWG"),
             QObject::tr("📑 Спецификация из DWG в Excel"),
             QObject::tr("Извлечь блоки и количества из чертежа в Excel с формулами"),
             QObject::tr("Извлеки из прикреплённого DWG-чертежа блоки, атрибуты, длины и количества (extract_dwg_boq), "
                         "сгруппируй позиции по ГОСТ 21.110 и сформируй спецификацию в Excel (build_excel_pro с живыми формулами)."),
             3, false},
            {QStringLiteral("wf_sa_10"),
             QObject::tr("5. Сравнить две версии файла (Word / Excel / DWG / IFC)"),
             QObject::tr("🔀 Сравнить две версии файла"),
             QObject::tr("Наглядный Diff изменений между старой и новой версиями"),
             QObject::tr("Сравни два прикреплённых файла (compare_document_versions, diff_dwg_drawings для DWG или diff_ifc_models для IFC) и подготовь понятный отчёт об изменениях."),
             2, false},
            {QStringLiteral("wf_sa_11"),
             QObject::tr("6. Режим «Проектная команда» (ГИП + разделы)"),
             QObject::tr("👥 Проектная команда (ГИП)"),
             QObject::tr("Междисциплинарная проверка поверх project_twin.json"),
             QObject::tr("Проведи сквозной междисциплинарный аудит проекта поверх project_twin.json силами разделов АР, КР, ЭОМ/ОВ/ВК и Нормоконтролёра, сформируй сводные замечания и список мероприятий к согласованию."),
             1, true}
        };
    }
    return {
        {QStringLiteral("wf_1"),
         QObject::tr("1. Ревью документа Word / PDF (ГОСТ / СП)"),
         QObject::tr("📝 Проверить ПЗ или спецификацию"),
         QObject::tr("Реквизиты, полнота разделов, нормы ГОСТ/СП и замечания"),
         QObject::tr("Проведи подробное инженерное ревью прикреплённых документов (или уточни, какой документ проверить). "
                     "Проверь соответствие реквизитам проекта, полноту разделов, числовые противоречия, актуальность ГОСТ/СП и опечатки. "
                     "Выдай таблицу замечаний с рекомендациями по исправлению."),
         6, false},
        {QStringLiteral("wf_10"),
         QObject::tr("2. Ревизия чертежа DWG / DXF"),
         QObject::tr("📐 Ревизия чертежа DWG"),
         QObject::tr("Штамп, перебитые размеры, слои, коллизии и Xref"),
         QObject::tr("Проведи техническую ревизию прикреплённых DWG-чертежей (или DWG активного проекта) через audit_dwg и query_dwg_spatial: "
                     "перебитые размеры, штампы, устаревшие ГОСТ/СП, коллизии, битые Xref и объекты на слое 0. Выдай таблицу замечаний и предложи исправления."),
         5, false},
        {QStringLiteral("wf_20"),
         QObject::tr("3. Аудит формул Excel и сводная ВОР"),
         QObject::tr("📊 Аудит формул Excel / ВОР"),
         QObject::tr("Ошибки формул, вбитые руками итоги и объединение таблиц"),
         QObject::tr("Проведи аудит прикреплённых таблиц Excel через inspect_excel_structure и audit_excel_formulas: "
                     "найди ошибки #REF!/#DIV/0!/#VALUE!, вбитые руками итоги вместо =SUM(...) и неверные диапазоны. "
                     "При наличии нескольких спецификаций предложи собрать сводную ВОР через merge_excel_specs."),
         4, false},
        {QStringLiteral("wf_30"),
         QObject::tr("4. Сводка ГИПа по проекту"),
         QObject::tr("📊 Сводка ГИПа по проекту"),
         QObject::tr("ТУ, задания, письма, блокировки и трудозатраты"),
         QObject::tr("Подготовь полную управленческую сводку ГИПа по активному проекту через get_project_health_summary: "
                     "светофор рисков, просроченные/истекающие ТУ, горящие задания и вехи, входящие письма без ответа и заблокированные файлы."),
         7, false},
        {QStringLiteral("wf_21"),
         QObject::tr("5. Собрать том на экспертизу (783/пр + ИУЛ)"),
         QObject::tr("📦 Собрать том + ИУЛ (MD5/CRC32)"),
         QObject::tr("783/пр, форматы ГОСТ, 80 МБ и контрольные суммы"),
         QObject::tr("Собери том проектной документации для сдачи в МГЭ/ГГЭ (assemble_expertise_booklet) из прикреплённых файлов или выбранного раздела активного проекта: "
                     "переведи документы в PDF, проверь лимит 80 МБ, форматы ГОСТ, пустые листы и сформируй ИУЛ с MD5 и CRC32."),
         3, true},
        {QStringLiteral("wf_15"),
         QObject::tr("6. Отработка замечаний экспертизы"),
         QObject::tr("⚖️ Ответы на замечания МГЭ / ГГЭ"),
         QObject::tr("Разбор замечаний → задания инженерам + ответы .docx"),
         QObject::tr("Разбери прикреплённый файл замечаний экспертизы (parse_expertise_remarks), сопоставь каждое замечание с томом и свободным исполнителем (list_staff_availability), "
                     "подготовь задания (batch_create_remark_tasks) и таблицу ответов (build_expertise_response_docx)."),
         2, false},
        {QStringLiteral("wf_18"),
         QObject::tr("7. Сравнить две версии файла"),
         QObject::tr("🔀 Сравнить версии документа / DWG"),
         QObject::tr("Наглядный Diff версий Word, Excel, IFC или DWG"),
         QObject::tr("Сравни две последние версии прикреплённого документа/чертежа через compare_document_versions (или diff_dwg_drawings для DWG) и подготовь отчёт об изменениях."),
         1, false},
        {QStringLiteral("wf_32"),
         QObject::tr("8. Режим «Проектная команда» (ГИП + разделы)"),
         QObject::tr("👥 Проектная команда (ГИП)"),
         QObject::tr("Междисциплинарная проверка поверх project_twin.json"),
         QObject::tr("Проведи сквозной междисциплинарный аудит проекта поверх project_twin.json силами разделов АР, КР, ЭОМ/ОВ/ВК и Нормоконтролёра, "
                     "сформируй сводные замечания и список мероприятий к согласованию."),
         0, true}
    };
}

QString customWorkflowIdForTitle(const QString &title)
{
    return QStringLiteral("custom_%1").arg(QString::number(qHash(title.trimmed().toLower()), 16));
}
} // namespace

void AiChatSessionPane::rebuildWorkflowsMenu()
{
    populateWorkflowsMenu(mWorkflowsMenu);
}

void AiChatSessionPane::setTelemetryBarPinnedVisible(bool pinned)
{
    if (mAgentTelemetryBar) {
        mAgentTelemetryBar->setUserPinnedVisible(pinned);
    }
}

void AiChatSessionPane::populateWorkflowsMenu(QMenu *targetMenu)
{
    if (!targetMenu) return;
    targetMenu->clear();

    auto addWorkflowTo = [&](QMenu *m, const QString &wfId, const QString &title, const QString &prompt, qint64 dbPromptId = 0) {
        m->addAction(title, this, [this, wfId, prompt, dbPromptId]() {
            if (dbPromptId > 0) {
                AiHostRegistry::host()->incrementSharedPromptUsage(dbPromptId);
            }
            AiSessionStore::recordWorkflowUsage(wfId);
            if (wfId == QLatin1String("wf_32") || wfId == QLatin1String("wf_sa_11")) {
                setProjectTeamMode(true);
            }
            mInputEdit->setPlainText(prompt);
            onSendClicked();
        });
    };

    // Unified Scenarios menu: starter templates, shared team prompts, and personal prompts
    // live in ONE flat prioritized list (pinned first, then most frequently used).
    QSet<QString> pinnedIds, unpinnedIds, hiddenIds;
    AiSessionStore::loadWorkflowPreferences(pinnedIds, unpinnedIds, hiddenIds);
    QHash<QString, int> usageCounts;
    QHash<QString, qint64> usageLast;
    AiSessionStore::loadWorkflowUsage(usageCounts, usageLast);

    struct UnifiedScenarioItem {
        QString id;
        QString title;
        QString prompt;
        qint64 dbPromptId = 0;
        bool isPinned = false;
        int usageCount = 0;
        int defaultPriority = 0;
    };

    QList<UnifiedScenarioItem> unified;
    QList<AiSharedPromptItem> sharedList;
    AiHostRegistry::host()->listSharedPrompts(sharedList, nullptr);
    for (const auto &sp : sharedList) {
        const QString cid = QStringLiteral("dbp_%1").arg(sp.id);
        if (hiddenIds.contains(cid)) continue;
        const bool effPinned = pinnedIds.contains(cid) || (sp.isPinned && !unpinnedIds.contains(cid));
        const QString prefix = sp.isShared ? QStringLiteral("🏢 ") : (effPinned ? QStringLiteral("★ ") : QStringLiteral("• "));
        unified.append(UnifiedScenarioItem{
            cid,
            prefix + sp.title,
            sp.promptText,
            sp.id,
            effPinned,
            qMax(sp.usageCount, usageCounts.value(cid, 0)),
            sp.isShared ? 2 : 1
        });
    }

    for (const auto &wf : builtInWorkflowCatalog()) {
        if (hiddenIds.contains(wf.id)) continue;
        const bool defaultPinned = (wf.defaultPriority >= 4);
        const bool effPinned = pinnedIds.contains(wf.id) || (defaultPinned && !unpinnedIds.contains(wf.id));
        const QString prefix = effPinned ? QStringLiteral("★ ") : QString();
        unified.append(UnifiedScenarioItem{
            wf.id,
            prefix + wf.cardTitle,
            wf.prompt,
            0,
            effPinned,
            usageCounts.value(wf.id, 0),
            wf.defaultPriority
        });
    }

    std::stable_sort(unified.begin(), unified.end(), [](const UnifiedScenarioItem &a, const UnifiedScenarioItem &b) {
        if (a.isPinned != b.isPinned) return a.isPinned;
        if (a.usageCount != b.usageCount) return a.usageCount > b.usageCount;
        if (a.defaultPriority != b.defaultPriority) return a.defaultPriority > b.defaultPriority;
        return QString::localeAwareCompare(a.title, b.title) < 0;
    });

    constexpr int kMaxTopLevel = 10;
    const int topCount = qMin(kMaxTopLevel, unified.size());
    for (int i = 0; i < topCount; ++i) {
        const auto &sc = unified.at(i);
        addWorkflowTo(targetMenu, sc.id, sc.title, sc.prompt, sc.dbPromptId);
    }
    if (unified.size() > topCount) {
        QMenu *moreMenu = targetMenu->addMenu(tr("Ещё сценарии…"));
        for (int i = topCount; i < unified.size(); ++i) {
            const auto &sc = unified.at(i);
            addWorkflowTo(moreMenu, sc.id, sc.title, sc.prompt, sc.dbPromptId);
        }
    }

    targetMenu->addSeparator();
    targetMenu->addAction(tr("📚 Библиотека сценариев (все и настройка)…"),
                          this, &AiChatSessionPane::onManageCustomWorkflowsClicked);
    targetMenu->addAction(tr("🧪 Диагностика и автотест модели (Eval)…"),
                          this, &AiChatSessionPane::triggerOpenEvalDialog);
}

void AiChatSessionPane::triggerOpenEvalDialog()
{
    AiEvalRunConfig cfg;
    cfg.profile = currentProfile();
    cfg.toolScope = mToolScope;
    cfg.compactTools = mEconomyMode;
    cfg.reasoningEffort = mReasoningEffort;
    cfg.systemPrompt = effectiveSystemPrompt();
    AiEvalDialog dlg(mService, cfg, this, mProfiles, mActiveProfileIndex);
    dlg.exec();
}

void AiChatSessionPane::submitPromptText(const QString &prompt, bool sendNow)
{
    if (!mInputEdit) return;
    mInputEdit->setPlainText(prompt);
    if (sendNow && !isBusy()) {
        onSendClicked();
    } else {
        mInputEdit->setFocus();
    }
}

void AiChatSessionPane::onManageCustomWorkflowsClicked()
{
    QList<AiPromptLibraryDialog::BuiltInRef> refs;
    for (const auto &wf : builtInWorkflowCatalog()) {
        QString cat = QStringLiteral("Общие");
        if (wf.cardTitle.contains(QStringLiteral("DWG"))) cat = QStringLiteral("Чертежи DWG");
        else if (wf.cardTitle.contains(QStringLiteral("Excel")) || wf.cardTitle.contains(QStringLiteral("ВОР"))) cat = QStringLiteral("Таблицы Excel");
        else if (wf.cardTitle.contains(QStringLiteral("ПЗ")) || wf.cardTitle.contains(QStringLiteral("Word"))) cat = QStringLiteral("Документы Word / PDF");
        else if (wf.cardTitle.contains(QStringLiteral("экспертиз")) || wf.cardTitle.contains(QStringLiteral("МГЭ")) || wf.cardTitle.contains(QStringLiteral("ИУЛ"))) cat = QStringLiteral("Экспертиза");
        else if (wf.cardTitle.contains(QStringLiteral("ГИП"))) cat = QStringLiteral("ГИП / Управление");
        refs.append(AiPromptLibraryDialog::BuiltInRef{
            wf.id, wf.cardTitle, cat, wf.cardSubtitle, wf.prompt, (wf.defaultPriority >= 4)
        });
    }
    AiPromptLibraryDialog dlg(refs, isDarkTheme(), this);
    connect(&dlg, &AiPromptLibraryDialog::libraryChanged, this, [this]() {
        rebuildWorkflowsMenu();
        if (mWelcomeCardsVisible) appendWelcomeQuickStartCards();
    });
    const int rc = dlg.exec();
    rebuildWorkflowsMenu();
    if (mWelcomeCardsVisible) appendWelcomeQuickStartCards();
    if (rc == QDialog::Accepted && !dlg.selectedPromptText().trimmed().isEmpty()) {
        submitPromptText(dlg.selectedPromptText(), dlg.sendImmediately());
    }
}

void AiChatSessionPane::onEconomyModeToggled(bool checked)
{
    if (mEconomyMode == checked) return;
    mEconomyMode = checked;
    saveSettings();
    if (!mMessages.isEmpty() && mMessages[0].toObject().value("role").toString() == QLatin1String("system")) {
        mMessages[0] = QJsonObject{{"role", "system"}, {"content", effectiveSystemPrompt()}};
        mLastPromptTokens = 0;
        mMsgCountAtLastPrompt = 0;
    }
    updateTuningButtonSummary();
    updateIdleStatusLabel();
}

void AiChatSessionPane::setProjectTeamMode(bool enabled)
{
    if (mProjectTeamMode == enabled) return;
    if (mProjectTeamBtn) {
        const QSignalBlocker blk(mProjectTeamBtn);
        mProjectTeamBtn->setChecked(enabled);
    }
    onProjectTeamModeToggled(enabled);
}

void AiChatSessionPane::onProjectTeamModeToggled(bool checked)
{
    if (mProjectTeamMode == checked) return;
    mProjectTeamMode = checked;
    if (mProjectTeamBtn && mProjectTeamBtn->isChecked() != checked) {
        const QSignalBlocker blk(mProjectTeamBtn);
        mProjectTeamBtn->setChecked(checked);
    }
    updateTuningButtonSummary();
}

void AiChatSessionPane::setQualityPilotDirectory(const QString &path)
{
    if (mQualityObserver) mQualityObserver->setPilotDirectory(path);
    else if (mQualityBar) mQualityBar->setPilotDirectory(path);
}

void AiChatSessionPane::resetConversation()
{
    flushPendingChatAudit(tr("Диалог сброшен до ответа модели"));
    if (mQualityObserver) mQualityObserver->onSessionClosingOrReset();
    else if (mQualityBar) mQualityBar->clearAnswer();
    mCurrentSessionId = AiSessionStore::generateSessionId();
    mCurrentSessionTitle.clear();
    mCurrentSessionCreatedAt = QDateTime::currentDateTime();
    mCurrentSessionProjectId = 0;
    mHasUnreadUpdate = false;
    mHasLastError = false;
    mInjectedKnowledgeProjects.clear();
    mShownCapabilityNotices.clear();
    mActiveToolGroups.clear();
    resetCliSessionState();
    mDlpVault.clear();
    if (mAgentTelemetryBar) {
        mAgentTelemetryBar->resetForNewSession();
    }
    mActiveCoreRunner.reset();
    mCoreRunnerOwnsLiveClient = false;
    mSessionInvolvedProjectIds.clear();
    mSessionHasConfidentialRecord = false;
    mLastReportedDlpUniqueCount = 0;
    mLastReportedUnmaskedImages = 0;
    mCurrentRequestMasked = false;
    mCompactRequestMasked = false;
    mBgKbRequestMasked = false;
    mBgKbProjectId = 0;
    if (mBgKbClient) mBgKbClient->abort();
    mLastToolCallSig.clear();
    mConsecutiveIdenticalToolCalls = 0;
    mLastFailedToolName.clear();
    mConsecutiveSameToolFailures = 0;
    mLoopGuard.reset();
    mPendingLoopWarnHint.clear();
    mConsecutiveLoopBlocks = 0;
    mTurnToolLoopTripped = false;
    mTurnToolLoopReason.clear();
    mPendingMidRunContextNotices.clear();
    mAnnouncedAttachedPlots.clear();
    mAnnouncedAttachedFiles.clear();
    mAnnouncedAttachedFolders.clear();
    mInjectedFolderTwinSig.clear();
    mAttachedFolderTwinStatus.clear();
    mAttachedFolderTwinInSync.clear();
    mAttachedFolderTwinPath.clear();
    mReadToolCache.clear();
    mPausedAtStepLimit = false;
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;
    mLastLoopCheckChars = 0;
    mAutoLoopRecoveryCount = 0;
    mForceLowReasoningNextStep = false;
    mForceOffReasoningNextStep = false;
    mLastPromptTokens = 0;
    mMsgCountAtLastPrompt = 0;
    mOverflowRetryPending = false;
    mPendingCompactSplitIndex = -1;
    if (mCompactClient) mCompactClient->abort();

    mMessages = QJsonArray();
    mMessages.append(QJsonObject{
        {"role", "system"},
        {"content", effectiveSystemPrompt()}
    });
    mStagedActions.clear();
    mActiveDwgDraftByPlotId.clear();
    mActiveTwinDraftByTargetPath.clear();
    mWorkspaceOverlay.discardAll();
    mPendingPlanEvents.clear();
    mCurrentTurnStagedActionIds.clear();
    mTurnFinalImages.clear();
    mTurnFinalFiles.clear();
    mDeliverables.clear();
    mDeliverablesTurnCounter = 0;
    mToolLogs.clear();
    mTranscript.clear();
    mCapturedTables.clear();
    mCapturedCodeBlocks.clear();
    mAttachedLocalFiles.clear();
    mAttachedLocalFolders.clear();
    mStreamingBuffer.clear();
    mStreamingReasoningBuffer.clear();
    resetStreamingCursorState();
    mLastStatusContextPercent = 0;
    mBatchFileReadsExecuted = 0;
    mTurnFileReadsExecuted = 0;
    mBatchBulkGuardNotified = false;
    mSessionPromptTokens = 0;
    mSessionCompletionTokens = 0;
    mSessionCachedTokens = 0;
    mLastPromptTokens = 0;
    mMsgCountAtLastPrompt = 0;
    mSessionCostUsd = 0.0;
    mHasCostInfo = false;
    mPendingCompactSplitIndex = -1;
    mOverflowRetryPending = false;
    if (mCompactClient) mCompactClient->abort();
    mDeliverables.clear();
    mDeliverablesTurnCounter = 0;
    updateStagingBar();
    updateDeliverablesBar();
    updateAttachmentsBar();
    refreshStageProgressFromWorkspace();
    hideQuickChoices();
    updateIdleStatusLabel();
    mWelcomeCardsVisible = false;
    mWelcomeCardsAnchorPos = -1;
    mSessionDirty = false;
    mChatView->clear();
    mWelcomeCardsAnchorPos = 0;
    appendSystemNote(welcomeNoteHtml());

    // Welcome quick-start cards for engineers (auto-hidden as soon as the dialog starts)
    mWelcomeCardsVisible = true;
    appendWelcomeQuickStartCards();
    notifySessionFilesChanged();
    emit statusChanged(mCurrentSessionId);
}

QString AiChatSessionPane::withActionNames(const QString &answer)
{
    const qsizetype note = answer.lastIndexOf(QStringLiteral("⚠ Не выполнено"));
    if (note < 0) return answer;
    QStringList lines = answer.mid(note).split(QLatin1Char('\n'));
    static const QRegularExpression kStep(QStringLiteral("^- ([a-z0-9_]+): "));
    for (QString &line : lines) {
        const QRegularExpressionMatch m = kStep.match(line);
        if (m.hasMatch()) line = QStringLiteral("- %1: %2").arg(AiTranscriptRenderer::friendlyToolName(m.captured(1)), line.mid(m.capturedLength()));
    }
    return answer.left(note) + lines.join(QLatin1Char('\n'));
}

QString AiChatSessionPane::draftTargetName(const QString &filePath) const
{
    const QString path = QDir::cleanPath(filePath);
    for (const AiStagedAction &a : mStagedActions) {
        if (a.toolName != QLatin1String("save_local_file")) continue;
        if (QDir::cleanPath(a.arguments.value(QStringLiteral("file_path")).toString()).compare(path, Qt::CaseInsensitive) == 0)
            return QFileInfo(a.arguments.value(QStringLiteral("target_path")).toString()).fileName();
    }
    return QString();
}

QString AiChatSessionPane::welcomeNoteHtml() const
{
    if (mProfiles.isEmpty() && !mCustomCoreTransport) {
        return tr("<b>Модель не подключена.</b> Без неё ИИ-инженер не отвечает на вопросы.<br>"
                  "Откройте <b>Настройки → Модели → «Добавить»</b> и выберите локальный сервер (Ollama, LM Studio), "
                  "облачный сервис с ключом API или подписку CLI. Затем нажмите «Проверить» и «Сохранить».<br>"
                  "Файлы и папки можно прикрепить уже сейчас: перетащите их в это окно.");
    }
    return tr("Готов к работе. Опишите задачу, выберите сценарий ниже или перетащите в чат файлы / скриншот (<code>Ctrl+V</code>).");
}

void AiChatSessionPane::appendWelcomeQuickStartCards()
{
    if (!mChatView) return;
    const bool dark = isDarkTheme();
    const QString cardBg = dark ? QStringLiteral("#1e2530") : QStringLiteral("#f8fafc");
    const QString cardBd = dark ? QStringLiteral("#334155") : QStringLiteral("#dbe4ee");
    const QString titleFg = dark ? QStringLiteral("#93c5fd") : QStringLiteral("#1d4ed8");
    const QString subFg = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");

    // Build unified candidate pool (31 built-in + custom user/company workflows) and rank dynamically by frequency
    struct CardData {
        QString id;
        QString title;
        QString subtitle;
        QString prompt;
    };
    QHash<QString, CardData> pool;
    QStringList candidateIds;
    QHash<QString, int> defPrio;

    QSet<QString> qsPinnedIds, qsUnpinnedIds, qsHiddenIds;
    AiSessionStore::loadWorkflowPreferences(qsPinnedIds, qsUnpinnedIds, qsHiddenIds);
    for (const auto &wf : builtInWorkflowCatalog()) {
        if (qsHiddenIds.contains(wf.id)) continue;
        candidateIds.append(wf.id);
        pool.insert(wf.id, CardData{wf.id, wf.cardTitle, wf.cardSubtitle, wf.prompt});
        const bool effPinned = qsPinnedIds.contains(wf.id) || (wf.defaultPriority >= 4 && !qsUnpinnedIds.contains(wf.id));
        const int prio = effPinned ? (8 + wf.defaultPriority) : wf.defaultPriority;
        if (prio > 0) defPrio.insert(wf.id, prio);
    }
    QList<AiSharedPromptItem> sharedPrompts;
    AiHostRegistry::host()->listSharedPrompts(sharedPrompts, nullptr);
    for (const auto &sp : sharedPrompts) {
        const QString cid = QStringLiteral("dbp_%1").arg(sp.id);
        if (qsHiddenIds.contains(cid)) continue;
        if (!pool.contains(cid)) {
            candidateIds.append(cid);
            const bool effPinned = qsPinnedIds.contains(cid) || (sp.isPinned && !qsUnpinnedIds.contains(cid));
            const QString prefix = sp.isShared ? QStringLiteral("🏢 ") : (effPinned ? QStringLiteral("★ ") : QString());
            QString sub = sp.description.trimmed().isEmpty() ? sp.promptText.simplified() : sp.description.simplified();
            if (sub.size() > 74) sub = sub.left(72) + QStringLiteral("…");
            pool.insert(cid, CardData{cid, prefix + sp.title, sub, sp.promptText});
            if (effPinned) defPrio.insert(cid, 8 + qMin(5, sp.usageCount));
        }
    }

    QHash<QString, int> usageCounts;
    QHash<QString, qint64> usageLast;
    AiSessionStore::loadWorkflowUsage(usageCounts, usageLast);
    const QStringList topIds = AiSessionStore::rankQuickStartIds(candidateIds, usageCounts, usageLast, defPrio, 4);

    bool hasPersonalStats = false;
    mDisplayedQuickCards.clear();
    QStringList cardCells;
    for (int i = 0; i < topIds.size(); ++i) {
        const auto it = pool.constFind(topIds.at(i));
        if (it == pool.constEnd()) continue;
        const int cnt = usageCounts.value(it->id, 0);
        if (cnt > 0) hasPersonalStats = true;
        mDisplayedQuickCards.append(QuickStartCardRef{it->id, it->prompt});
        const QString freqBadge = cnt >= 2
            ? QStringLiteral(" <span style=\"color:%1; font-weight:normal; font-size:8pt;\">· %2×</span>").arg(subFg).arg(cnt)
            : QString();
        cardCells.append(QStringLiteral(
            "<td width=\"49%%\" style=\"background:%1; border:1px solid %2; padding:6px 10px 7px 10px;\">"
            "<a href=\"vproject-ai://quick-prompt/%3\" style=\"text-decoration:none; color:%4; font-weight:600;\">%5</a>%6"
            "<div style=\"color:%7; font-size:8.2pt; margin-top:2px; margin-right:2px;\">%8</div>"
            "</td>")
            .arg(cardBg, cardBd)
            .arg(mDisplayedQuickCards.size() - 1)
            .arg(titleFg, it->title.toHtmlEscaped(), freqBadge, subFg, it->subtitle.toHtmlEscaped()));
    }
    Q_UNUSED(hasPersonalStats);
    while (cardCells.size() < 4) {
        cardCells.append(QStringLiteral("<td width=\"49%%\"></td>"));
    }

    const QString heading = tr("<b>Быстрый старт:</b>");

    const QString welcomeCards = QStringLiteral(
        "<div style=\"margin:6px 4px 4px 2px;\">"
        "<div style=\"color:%1; font-size:8.5pt; margin-bottom:4px;\">%2</div>"
        "<table width=\"98%%\" cellspacing=\"6\" cellpadding=\"0\" style=\"border-collapse:separate;\">"
        "<tr>%3%4</tr>"
        "<tr>%5%6</tr>"
        "</table></div>")
        .arg(subFg, heading,
             cardCells.at(0), cardCells.at(1),
             cardCells.at(2), cardCells.at(3));
    if (mWelcomeCardsAnchorPos < 0) {
        mWelcomeCardsAnchorPos = mChatView->document()->rootFrame()->lastCursorPosition().position();
    }
    appendCleanHtmlBlock(welcomeCards);
}

void AiChatSessionPane::dismissWelcomeQuickStartCards()
{
    if (!mWelcomeCardsVisible) return;
    mWelcomeCardsVisible = false;
    if (mChatView && mWelcomeCardsAnchorPos == 0) {
        mChatView->clear();
        mWelcomeCardsAnchorPos = -1;
        return;
    }
    if (mChatView && mWelcomeCardsAnchorPos > 0) {
        QTextDocument *doc = mChatView->document();
        const int maxPos = qMax(0, doc->characterCount() - 1);
        if (mWelcomeCardsAnchorPos <= maxPos) {
            QTextCursor cur(doc);
            cur.beginEditBlock();
            cur.setPosition(mWelcomeCardsAnchorPos);
            cur.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
            cur.removeSelectedText();
            cur.endEditBlock();
            mWelcomeCardsAnchorPos = -1;
            return;
        }
    }
    mWelcomeCardsAnchorPos = -1;
    rerenderTranscript();
}

void AiChatSessionPane::saveCurrentSession(bool sync)
{
    if (mDeferredSaveTimer && mDeferredSaveTimer->isActive()) {
        mDeferredSaveTimer->stop();
    }
    int userMsgCount = 0;
    QString firstUserText;
    for (const auto &e : mTranscript) {
        if (e.kind == AiTranscriptEntry::Kind::Message && e.isUser) {
            userMsgCount++;
            if (firstUserText.isEmpty()) firstUserText = e.rawText;
        }
    }
    if (userMsgCount == 0) {
        return; // Don't persist blank untouched sessions
    }

    if (mCurrentSessionId.isEmpty()) {
        mCurrentSessionId = AiSessionStore::generateSessionId();
        mCurrentSessionCreatedAt = QDateTime::currentDateTime();
    }
    if (mCurrentSessionTitle.isEmpty()) {
        QString title = firstUserText.section(QStringLiteral("\n\n📎"), 0, 0).simplified();
        if (title.size() > 54) title = title.left(52) + QStringLiteral("...");
        if (title.isEmpty()) title = tr("Диалог от %1").arg(mCurrentSessionCreatedAt.toString("dd.MM HH:mm"));
        mCurrentSessionTitle = title;
    }

    // Strip heavy base64 images and transient turn-reasoning from messages before saving
    QJsonArray cleanMessages;
    for (const QJsonValue &mv : mMessages) {
        QJsonObject obj = mv.toObject();
        obj.remove("_turn_reasoning");
        obj.remove("reasoning_content");
        if (obj.value("content").isArray()) {
            QStringList textParts;
            for (const QJsonValue &pv : obj.value("content").toArray()) {
                const QJsonObject p = pv.toObject();
                if (p.value("type").toString() == "text") {
                    const QString t = p.value("text").toString().trimmed();
                    if (!t.isEmpty()) textParts.append(t);
                }
            }
            textParts.append(QStringLiteral("[Изображения страниц из прошлой сессии]"));
            obj.insert("content", textParts.join("\n"));
        }
        cleanMessages.append(obj);
    }

    auto serializeImages = [](const QList<AiChatImageItem> &imgs) {
        QJsonArray arr;
        for (const auto &im : imgs) {
            QJsonObject o{{"path", im.filePath}, {"caption", im.caption}, {"tool", im.sourceTool}};
            if (!im.targetKey.isEmpty()) o.insert(QStringLiteral("target_key"), im.targetKey);
            if (!im.sourceDwgPath.isEmpty()) o.insert(QStringLiteral("source_dwg_path"), im.sourceDwgPath);
            if (!im.sourceLayout.isEmpty()) o.insert(QStringLiteral("source_layout"), im.sourceLayout);
            if (im.sourcePlotId > 0) o.insert(QStringLiteral("source_plot_id"), im.sourcePlotId);
            if (!im.sourceDocumentPath.isEmpty()) o.insert(QStringLiteral("source_doc_path"), im.sourceDocumentPath);
            arr.append(o);
        }
        return arr;
    };
    auto serializeFiles = [](const QList<AiChatFileCard> &files) {
        QJsonArray arr;
        for (const auto &fc : files) {
            QJsonObject o{{"path", fc.filePath}, {"label", fc.label}, {"kind", fc.kind}, {"size", fc.sizeBytes}};
            if (!fc.targetKey.isEmpty()) o.insert(QStringLiteral("target_key"), fc.targetKey);
            if (!fc.sourceInputPath.isEmpty()) o.insert(QStringLiteral("source_input_path"), fc.sourceInputPath);
            if (!fc.slotId.isEmpty()) o.insert(QStringLiteral("slot_id"), fc.slotId);
            if (!fc.sourceTool.isEmpty()) o.insert(QStringLiteral("source_tool"), fc.sourceTool);
            if (fc.versionNum > 0) o.insert(QStringLiteral("version_num"), fc.versionNum);
            if (fc.superseded) o.insert(QStringLiteral("superseded"), true);
            if (fc.isInput) o.insert(QStringLiteral("is_input"), true);
            arr.append(o);
        }
        return arr;
    };

    QJsonArray transcriptArr;
    for (const auto &e : mTranscript) {
        QJsonObject to{
            {"kind", static_cast<int>(e.kind)},
            {"role_title", e.roleTitle},
            {"raw_text", e.rawText},
            {"is_user", e.isUser},
            {"is_error", e.isError},
            {"tool_log_index", e.toolLogIndex},
            {"thinking_index", e.thinkingIndex}
        };
        if (!e.images.isEmpty()) to.insert("images", serializeImages(e.images));
        if (!e.files.isEmpty()) to.insert("files", serializeFiles(e.files));
        transcriptArr.append(to);
    }

    auto trimForStorage = [](const QString &s, int maxChars) -> QString {
        if (s.size() <= maxChars) return s;
        return s.left(maxChars) + QStringLiteral("\n... [сокращено при сохранении сессии, всего %1 симв.]").arg(s.size());
    };

    QJsonArray logsArr;
    for (const auto &l : mToolLogs) {
        QJsonObject lo{
            {"tool_name", l.toolName},
            {"friendly_name", l.friendlyName},
            {"target_summary", l.targetSummary},
            {"outcome_summary", l.outcomeSummary},
            {"args_pretty", trimForStorage(l.argsPretty, 24000)},
            {"result_pretty", trimForStorage(l.resultPretty, 40000)},
            {"ok", l.ok},
            {"staged", l.staged},
            {"short_error", l.shortError}
        };
        if (!l.images.isEmpty()) lo.insert("images", serializeImages(l.images));
        if (!l.files.isEmpty()) lo.insert("files", serializeFiles(l.files));
        logsArr.append(lo);
    }

    QJsonArray stagedArr;
    for (const auto &a : mStagedActions) {
        QJsonObject so{
            {"id", a.id},
            {"tool_name", a.toolName},
            {"arguments", a.arguments},
            {"summary", a.summary},
            {"preview_file_path", a.previewFilePath},
            {"selected", a.selected}
        };
        if (!a.companionImages.isEmpty()) {
            QJsonArray ciArr;
            for (const auto &ci : a.companionImages) {
                ciArr.append(QJsonObject{{"path", ci.first}, {"caption", ci.second}});
            }
            so.insert("companion_images", ciArr);
        }
        stagedArr.append(so);
    }

    QJsonArray attachArr;
    for (const auto &d : mAttachedDocs) {
        attachArr.append(QJsonObject{{"plot_id", d.plotId}, {"label", d.label}});
    }
    QJsonArray localFilesArr;
    for (const QString &fp : mAttachedLocalFiles) {
        localFilesArr.append(fp);
    }
    QJsonArray localFoldersArr;
    for (const QString &dp : mAttachedLocalFolders) {
        localFoldersArr.append(dp);
    }

    QJsonArray pendingPlanEventsArr;
    for (const QString &ev : mPendingPlanEvents) {
        pendingPlanEventsArr.append(ev);
    }

    QJsonObject payload{
        {"version", 1},
        {"id", mCurrentSessionId},
        {"project_id", mCurrentSessionProjectId},
        {"title", mCurrentSessionTitle},
        {"created_at", mCurrentSessionCreatedAt.toString(Qt::ISODate)},
        {"updated_at", QDateTime::currentDateTime().toString(Qt::ISODate)},
        {"user_message_count", userMsgCount},
        {"profile_id", mActiveProfileId},
        {"messages", cleanMessages},
        {"transcript", transcriptArr},
        {"tool_logs", logsArr},
        {"staged_actions", stagedArr},
        {"pending_plan_events", pendingPlanEventsArr},
        {"attached_docs", attachArr},
        {"attached_local_files", localFilesArr},
        {"attached_local_folders", localFoldersArr},
        {"deliverables_slots", mDeliverables.toJson()},
        {"last_prompt_tokens", mLastPromptTokens},
        {"msg_count_at_last_prompt", mMsgCountAtLastPrompt},
        {"cli_session_id", mCliSessionId}
    };
    if (sync) {
        if (AiSessionStore::saveSession(mCurrentSessionId, payload, mCurrentSessionProjectId)) {
            mSessionDirty = false;
            emit sessionPersisted(mCurrentSessionId);
            emit statusChanged(mCurrentSessionId);
        }
        return;
    }

    // Asynchronous persistence on AiDbWorker: keeps GUI & spinner 100% stutter-free during chat!
    mSessionDirty = false;
    const QString sid = mCurrentSessionId;
    QPointer<AiChatSessionPane> guard(this);
    AiSessionStore::saveSessionAsync(sid, payload, mCurrentSessionProjectId, [guard, sid](bool ok) {
        if (!guard) return;
        if (ok) {
            emit guard->sessionPersisted(sid);
            emit guard->statusChanged(sid);
        } else if (guard->mCurrentSessionId == sid) {
            guard->mSessionDirty = true;
        }
    });
}

void AiChatSessionPane::loadSessionById(const QString &sessionId)
{
    if (sessionId.isEmpty()) return;
    if (sessionId == mCurrentSessionId) return;

    flushPendingChatAudit(tr("Переключение сессии до ответа модели"));
    AiRuntimeTelemetry::instance().rotateSession(QStringLiteral("load_session"));
    if (mQualityObserver) mQualityObserver->onSessionClosingOrReset();
    else if (mQualityBar) mQualityBar->clearAnswer();
    mLlmClient->abort();
    if (mCompactClient) mCompactClient->abort();
    if (mBgKbClient) mBgKbClient->abort();
    mDlpVault.clear();
    resetCliSessionState();
    if (mAgentTelemetryBar) {
        mAgentTelemetryBar->resetForNewSession();
    }
    mActiveCoreRunner.reset();
    mCoreRunnerOwnsLiveClient = false;
    mSessionInvolvedProjectIds.clear();
    mSessionHasConfidentialRecord = false;
    mLastReportedDlpUniqueCount = 0;
    mLastReportedUnmaskedImages = 0;
    mCurrentRequestMasked = false;
    mCompactRequestMasked = false;
    mBgKbRequestMasked = false;
    mBgKbProjectId = 0;
    if (mStreamRenderTimer) mStreamRenderTimer->stop();
    mStreamingBuffer.clear();
    mStreamingReasoningBuffer.clear();
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;
    removeStreamingPreviewTail();
    setBusy(false);
    saveCurrentSession(true);

    QJsonObject payload;
    if (!AiSessionStore::loadSession(sessionId, payload)) {
        appendSystemNote(tr("Не удалось загрузить сессию: её файл повреждён или недоступен. Остальные сессии не затронуты."), true);
        return;
    }
    payload = AiPrivacyShield::sanitizeSessionPayloadForProfile(payload);
    mPrivacyConfig = AiPrivacyShield::effectiveConfig(mPrivacyConfig);
    if (AiPrivacyShield::isLocalPilotProfile()) {
        mExecutionMode = AiExecutionMode::PlanStaging;
        if (mModeCombo) {
            const QSignalBlocker blk(mModeCombo);
            mModeCombo->setCurrentIndex(static_cast<int>(mExecutionMode));
        }
    }

    mCurrentSessionId = payload.value("id").toString(sessionId);
    mCurrentSessionTitle = payload.value("title").toString();
    mCurrentSessionProjectId = payload.value("project_id").toInt(0);
    const QString savedProfileId = payload.value("profile_id").toString().trimmed();
    if (!savedProfileId.isEmpty()) {
        for (int i = 0; i < mProfiles.size(); ++i) {
            if (mProfiles[i].id == savedProfileId) {
                mActiveProfileIndex = i;
                mActiveProfileId = savedProfileId;
                refreshProfileComboLabels();
                break;
            }
        }
    }
    mHasUnreadUpdate = false;
    mHasLastError = false;
    mInjectedKnowledgeProjects.clear();
    mCurrentSessionCreatedAt = QDateTime::fromString(payload.value("created_at").toString(), Qt::ISODate);
    if (!mCurrentSessionCreatedAt.isValid()) mCurrentSessionCreatedAt = QDateTime::currentDateTime();

    mMessages = payload.value("messages").toArray();
    if (mMessages.isEmpty()) {
        mMessages.append(QJsonObject{{"role", "system"}, {"content", effectiveSystemPrompt()}});
    } else if (mMessages[0].toObject().value("role").toString() == "system") {
        mMessages[0] = QJsonObject{{"role", "system"}, {"content", effectiveSystemPrompt()}};
    }

    // Reconstruct involved project IDs and confidential record flags from persisted session history
    if (mCurrentSessionProjectId > 0) {
        mSessionInvolvedProjectIds.insert(mCurrentSessionProjectId);
    }
    for (const QJsonValue &mv : mMessages) {
        const QJsonObject mo = mv.toObject();
        if (mo.value("role").toString() == QLatin1String("tool")) {
            const QJsonDocument td = QJsonDocument::fromJson(mo.value("content").toString().toUtf8());
            if (!td.isNull()) {
                const QJsonValue tv = td.isObject() ? QJsonValue(td.object()) : QJsonValue(td.array());
                for (int pid : AiPrivacyShield::extractProjectIdsFromJson(tv)) {
                    mSessionInvolvedProjectIds.insert(pid);
                }
                if (AiPrivacyShield::containsConfidentialFlag(tv)) {
                    mSessionHasConfidentialRecord = true;
                }
            }
        }
    }

    auto deserializeImages = [](const QJsonArray &arr) {
        QList<AiChatImageItem> out;
        for (const QJsonValue &iv : arr) {
            const QJsonObject io = iv.toObject();
            const QString p = io.value("path").toString();
            if (!p.isEmpty() && QFileInfo::exists(p)) {
                AiChatImageItem im;
                im.filePath = p;
                im.caption = io.value("caption").toString();
                im.sourceTool = io.value("tool").toString();
                im.targetKey = io.value(QStringLiteral("target_key")).toString();
                im.sourceDwgPath = io.value(QStringLiteral("source_dwg_path")).toString();
                im.sourceLayout = io.value(QStringLiteral("source_layout")).toString();
                im.sourcePlotId = io.value(QStringLiteral("source_plot_id")).toInt(0);
                im.sourceDocumentPath = io.value(QStringLiteral("source_doc_path")).toString();
                out.append(im);
            }
        }
        return out;
    };
    auto deserializeFiles = [](const QJsonArray &arr) {
        QList<AiChatFileCard> out;
        for (const QJsonValue &fv : arr) {
            const QJsonObject fo = fv.toObject();
            const QString p = fo.value("path").toString();
            if (!p.isEmpty() && QFileInfo::exists(p)) {
                AiChatFileCard fc;
                fc.filePath = p;
                fc.label = fo.value("label").toString();
                fc.kind = fo.value("kind").toString();
                fc.sizeBytes = fo.value("size").toVariant().toLongLong();
                fc.targetKey = fo.value(QStringLiteral("target_key")).toString();
                fc.sourceInputPath = fo.value(QStringLiteral("source_input_path")).toString();
                fc.slotId = fo.value(QStringLiteral("slot_id")).toString();
                fc.sourceTool = fo.value(QStringLiteral("source_tool")).toString();
                fc.versionNum = fo.value(QStringLiteral("version_num")).toInt(0);
                fc.superseded = fo.value(QStringLiteral("superseded")).toBool(false);
                fc.isInput = fo.value(QStringLiteral("is_input")).toBool(false);
                out.append(fc);
            }
        }
        return out;
    };

    mTranscript.clear();
    for (const QJsonValue &v : payload.value("transcript").toArray()) {
        const QJsonObject o = v.toObject();
        AiTranscriptEntry e;
        e.kind = static_cast<AiTranscriptEntry::Kind>(o.value("kind").toInt(0));
        e.roleTitle = o.value("role_title").toString();
        e.rawText = o.value("raw_text").toString();
        e.isUser = o.value("is_user").toBool();
        e.isError = o.value("is_error").toBool();
        e.toolLogIndex = o.value("tool_log_index").toInt(-1);
        e.thinkingIndex = o.value("thinking_index").toInt(-1);
        e.images = deserializeImages(o.value("images").toArray());
        e.files = deserializeFiles(o.value("files").toArray());
        if (e.kind == AiTranscriptEntry::Kind::Thinking && e.thinkingIndex < 0) {
            e.thinkingIndex = mTranscript.size();
        }
        mTranscript.append(e);
    }

    mToolLogs.clear();
    for (const QJsonValue &v : payload.value("tool_logs").toArray()) {
        const QJsonObject o = v.toObject();
        AiToolLogEntry l;
        l.toolName = o.value("tool_name").toString();
        l.friendlyName = o.value("friendly_name").toString();
        l.targetSummary = o.value("target_summary").toString();
        l.outcomeSummary = o.value("outcome_summary").toString();
        l.argsPretty = o.value("args_pretty").toString();
        l.resultPretty = o.value("result_pretty").toString();
        l.ok = o.value("ok").toBool();
        l.staged = o.value("staged").toBool();
        l.shortError = o.value("short_error").toString();
        l.images = deserializeImages(o.value("images").toArray());
        l.files = deserializeFiles(o.value("files").toArray());
        mToolLogs.append(l);
    }

    mStagedActions.clear();
    mActiveDwgDraftByPlotId.clear();
    mActiveTwinDraftByTargetPath.clear();
    mWorkspaceOverlay.discardAll();
    for (const QJsonValue &v : payload.value("staged_actions").toArray()) {
        const QJsonObject o = v.toObject();
        AiStagedAction a;
        a.id = o.value("id").toString();
        a.toolName = o.value("tool_name").toString();
        a.arguments = o.value("arguments").toObject();
        a.summary = o.value("summary").toString();
        a.previewFilePath = o.value("preview_file_path").toString();
        a.selected = o.value("selected").toBool(true);
        for (const QJsonValue &civ : o.value("companion_images").toArray()) {
            const QJsonObject cio = civ.toObject();
            const QString p = cio.value("path").toString();
            if (!p.isEmpty() && QFileInfo::exists(p)) {
                a.companionImages.append({p, cio.value("caption").toString()});
            }
        }
        mStagedActions.append(a);
    }

    mPendingPlanEvents.clear();
    for (const QJsonValue &ev : payload.value("pending_plan_events").toArray()) {
        const QString s = ev.toString().trimmed();
        if (!s.isEmpty()) mPendingPlanEvents.append(s);
    }

    mAttachedDocs.clear();
    mAnnouncedAttachedPlots.clear();
    mAnnouncedAttachedFiles.clear();
    mReadToolCache.clear();
    mPausedAtStepLimit = false;
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;
    mLastLoopCheckChars = 0;
    mAutoLoopRecoveryCount = 0;
    mForceLowReasoningNextStep = false;
    mForceOffReasoningNextStep = false;
    mLastPromptTokens = qMax(0, payload.value(QStringLiteral("last_prompt_tokens")).toInt(0));
    mMsgCountAtLastPrompt = qMax(0, payload.value(QStringLiteral("msg_count_at_last_prompt")).toInt(0));
    if (payload.contains(QStringLiteral("cli_session_id"))) {
        mCliSessionId = payload.value(QStringLiteral("cli_session_id")).toString().trimmed();
    }
    mOverflowRetryPending = false;
    mSkipPreTurnSemanticCompactionOnce = false;
    mPendingCompactSplitIndex = -1;
    if (mCompactClient) mCompactClient->abort();
    for (const QJsonValue &v : payload.value("attached_docs").toArray()) {
        const QJsonObject o = v.toObject();
        const int pid = o.value("plot_id").toInt(0);
        if (pid > 0) {
            mAttachedDocs.append(AiAttachedDoc{pid, o.value("label").toString()});
            if (mMessages.size() > 1) mAnnouncedAttachedPlots.insert(pid);
        }
    }
    mAttachedLocalFiles.clear();
    for (const QJsonValue &v : payload.value("attached_local_files").toArray()) {
        const QString fp = v.toString().trimmed();
        if (!fp.isEmpty() && QFileInfo::exists(fp)) {
            mAttachedLocalFiles.append(fp);
            if (mMessages.size() > 1) mAnnouncedAttachedFiles.insert(fp);
        }
    }
    mAttachedLocalFolders.clear();
    mAnnouncedAttachedFolders.clear();
    mInjectedFolderTwinSig.clear();
    mAttachedFolderTwinStatus.clear();
    mAttachedFolderTwinInSync.clear();
    mAttachedFolderTwinPath.clear();
    for (const QJsonValue &v : payload.value("attached_local_folders").toArray()) {
        const QString dp = v.toString().trimmed();
        if (!dp.isEmpty() && QFileInfo(dp).isDir()) {
            mAttachedLocalFolders.append(dp);
            if (mMessages.size() > 1) mAnnouncedAttachedFolders.insert(dp);
        }
    }

    mDeliverables.clear();
    mDeliverablesTurnCounter = 0;
    const QJsonArray savedSlots = payload.value(QStringLiteral("deliverables_slots")).toArray();
    if (!savedSlots.isEmpty()) {
        mDeliverables.fromJson(savedSlots);
        mDeliverablesTurnCounter = qMax(1, mTranscript.size());
    }
    reconcileDeliverableVersioning();
    updateStagingBar();
    updateDeliverablesBar();
    updateAttachmentsBar();
    if (!mAttachedLocalFolders.isEmpty()) {
        checkAttachedFolderTwinSync(false);
    }
    refreshStageProgressFromWorkspace();
    hideQuickChoices();
    updateIdleStatusLabel();
    mWelcomeCardsVisible = false;
    mWelcomeCardsAnchorPos = -1;
    mSessionDirty = false;
    rerenderTranscript();
    notifySessionFilesChanged();

    // Restore quick choices if the last message in the loaded session proposed options
    for (int i = mTranscript.size() - 1; i >= 0; --i) {
        const auto &e = mTranscript[i];
        if (e.kind == AiTranscriptEntry::Kind::Message) {
            if (!e.isUser) {
                bool suggestMulti = false;
                const auto choices = extractQuickChoices(e.rawText, &suggestMulti);
                if (!choices.isEmpty()) showQuickChoices(choices, QString(), suggestMulti);
            }
            break;
        }
    }
}

QString AiChatSessionPane::findActiveWorkspaceTwinPath() const
{
    for (auto it = mActiveTwinDraftByTargetPath.constBegin(); it != mActiveTwinDraftByTargetPath.constEnd(); ++it) {
        if (!it.value().isEmpty() && QFileInfo::exists(it.value())) {
            return it.value();
        }
    }
    for (const QString &folder : mAttachedLocalFolders) {
        const QString c1 = QDir(folder).filePath(QStringLiteral("00_Brief/project_twin.json"));
        if (QFileInfo::exists(c1)) return c1;
        const QString c2 = QDir(folder).filePath(QStringLiteral("project_twin.json"));
        if (QFileInfo::exists(c2)) return c2;
    }
    for (const QString &fp : mAttachedLocalFiles) {
        const QString low = QFileInfo(fp).fileName().toLower();
        if (low.contains(QLatin1String("project_twin")) && low.endsWith(QLatin1String(".json")) && QFileInfo::exists(fp)) {
            return fp;
        }
    }
    return QString();
}

void AiChatSessionPane::refreshStageProgressFromWorkspace()
{
    if (!mStageProgressPanel) return;
    const QString twinPath = findActiveWorkspaceTwinPath();
    if (twinPath.isEmpty()) {
        mStageProgressPanel->clearPackages();
        mStageProgressPanel->hide();
        return;
    }
    AiBuildingIr ir;
    if (!AiBuildingIr::loadFromFile(twinPath, ir, nullptr) || ir.workPackages.isEmpty()) {
        mStageProgressPanel->clearPackages();
        mStageProgressPanel->hide();
        return;
    }
    mStageProgressPanel->setFromTwin(ir);
    mStageProgressPanel->show();
}

void AiChatSessionPane::rebuildSessionsMenu()
{
    if (!mSessionsMenu) return;
    // Save only if the active session actually changed since the last save — eliminates menu open lag!
    if (mSessionDirty) {
        saveCurrentSession();
    }
    mSessionsMenu->clear();

    mSessionsMenu->addAction(tr("＋ Новая сессия"), this, &AiChatSessionPane::onClearClicked);
    mSessionsMenu->addAction(tr("⚙️ Управление сессиями (удалить / переименовать)…"),
                             this, &AiChatSessionPane::onManageSessionsClicked);
    QAction *delCurAct = mSessionsMenu->addAction(tr("🗑 Удалить текущую сессию"), this, [this]() {
        if (mCurrentSessionId.isEmpty()) return;
        const QString title = mCurrentSessionTitle.isEmpty() ? mCurrentSessionId : mCurrentSessionTitle;
        if (QMessageBox::question(this, tr("Удаление сессии"),
                                  tr("Удалить текущую сессию «%1»?").arg(title),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        AiSessionStore::deleteSession(mCurrentSessionId);
        mCurrentSessionId.clear();
        mCurrentSessionTitle.clear();
        mSessionDirty = false;
        onClearClicked();
    });
    delCurAct->setEnabled(!mCurrentSessionId.isEmpty());
    mSessionsMenu->addAction(tr("🗜 Сжать контекст текущего диалога"), this, &AiChatSessionPane::onCompactConversationClicked);
    mSessionsMenu->addAction(tr("ℹ️ Контекст и диагностика сессии…"), this, &AiChatSessionPane::onSessionInfoClicked);
    mSessionsMenu->addSeparator();

    const QList<AiSessionSummary> sessions = AiSessionStore::listSessions();
    if (sessions.isEmpty()) {
        QAction *emptyAct = mSessionsMenu->addAction(tr("(Сохранённых сессий пока нет)"));
        emptyAct->setEnabled(false);
    } else {
        const int showCount = qMin(sessions.size(), 10);
        for (int i = 0; i < showCount; ++i) {
            const auto &s = sessions[i];
            QString lbl = s.title;
            if (lbl.size() > 42) lbl = lbl.left(40) + QStringLiteral("...");
            lbl += QString("  [%1]").arg(s.updatedAt.toString("dd.MM HH:mm"));
            QAction *act = mSessionsMenu->addAction(lbl, this, [this, id = s.id]() {
                loadSessionById(id);
            });
            act->setCheckable(true);
            act->setChecked(s.id == mCurrentSessionId);
        }
        if (sessions.size() > showCount) {
            mSessionsMenu->addAction(tr("Показать все (%1)…").arg(sessions.size()),
                                     this, &AiChatSessionPane::onManageSessionsClicked);
        }
    }
}

void AiChatSessionPane::onManageSessionsClicked()
{
    if (mSessionDirty) {
        saveCurrentSession();
    }

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Управление сессиями ИИ-инженера"));
    dlg.resize(660, 460);

    auto *layout = new QVBoxLayout(&dlg);
    auto *storageLbl = new QLabel(tr("Хранилище сессий: <b>%1</b> · Подсказка: можно выбрать несколько (Ctrl/Shift) и нажать <code>Del</code>")
                                      .arg(AiSessionStore::sessionStorageLabel().toHtmlEscaped()), &dlg);
    storageLbl->setWordWrap(true);
    layout->addWidget(storageLbl);

    auto *searchEdit = new QLineEdit(&dlg);
    searchEdit->setPlaceholderText(tr("Мгновенный поиск по названию сессии…"));
    searchEdit->setClearButtonEnabled(true);
    layout->addWidget(searchEdit);

    auto *listWidget = new QListWidget(&dlg);
    listWidget->setSelectionMode(QAbstractItemView::ExtendedSelection);
    layout->addWidget(listWidget, 1);

    QList<AiSessionSummary> allSessions;
    auto applyFilter = [&]() {
        const QString filter = searchEdit->text().trimmed();
        listWidget->clear();
        for (const auto &s : allSessions) {
            if (!filter.isEmpty() && !s.title.contains(filter, Qt::CaseInsensitive)) {
                continue;
            }
            const QString mark = (s.id == mCurrentSessionId) ? tr("● [текущая] ") : QString();
            auto *item = new QListWidgetItem(
                QString("%1%2\n%3 · сообщений: %4")
                    .arg(mark, s.title, s.updatedAt.toString("dd.MM.yyyy HH:mm"))
                    .arg(s.messageCount),
                listWidget);
            item->setData(Qt::UserRole, s.id);
            item->setData(Qt::UserRole + 1, s.title);
        }
        if (listWidget->count() > 0) listWidget->setCurrentRow(0);
    };
    auto reloadFromStore = [&]() {
        allSessions = AiSessionStore::listSessions(true);
        applyFilter();
    };
    reloadFromStore();
    // Filter strictly in-memory on keystrokes — zero disk/DB queries while typing!
    connect(searchEdit, &QLineEdit::textChanged, &dlg, [&](const QString &) { applyFilter(); });

    auto openSelected = [&]() {
        QListWidgetItem *it = listWidget->currentItem();
        if (!it) return;
        const QString id = it->data(Qt::UserRole).toString();
        dlg.accept();
        loadSessionById(id);
    };
    connect(listWidget, &QListWidget::itemDoubleClicked, &dlg, [&](QListWidgetItem *) { openSelected(); });

    auto deleteSelected = [&]() {
        const QList<QListWidgetItem *> sel = listWidget->selectedItems();
        if (sel.isEmpty()) return;
        const QString prompt = sel.size() == 1
            ? tr("Удалить сохранённую сессию «%1»?").arg(sel.first()->data(Qt::UserRole + 1).toString())
            : tr("Удалить выбранные сессии (%1 шт.)?").arg(sel.size());
        if (QMessageBox::question(&dlg, tr("Удаление сессий"), prompt,
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        bool deletedCurrent = false;
        for (QListWidgetItem *it : sel) {
            const QString id = it->data(Qt::UserRole).toString();
            AiSessionStore::deleteSession(id);
            if (id == mCurrentSessionId) {
                mCurrentSessionId.clear();
                mCurrentSessionTitle.clear();
                mSessionDirty = false;
                deletedCurrent = true;
            }
        }
        reloadFromStore();
        if (deletedCurrent && mStatusLabel) {
            mStatusLabel->setText(tr("Текущая сессия удалена из хранилища."));
        }
    };

    auto *delShortcut = new QShortcut(QKeySequence::Delete, listWidget);
    connect(delShortcut, &QShortcut::activated, &dlg, deleteSelected);

    auto *btnRow = new QHBoxLayout();
    auto *openBtn = new QPushButton(tr("Открыть"), &dlg);
    openBtn->setDefault(true);
    auto *newBtn = new QPushButton(tr("Новая"), &dlg);
    auto *renameBtn = new QPushButton(tr("Переименовать"), &dlg);
    auto *deleteBtn = new QPushButton(tr("Удалить"), &dlg);
    auto *pruneBtn = new QPushButton(tr("Очистить >30 дн."), &dlg);
    pruneBtn->setToolTip(tr("Удалить все сохранённые сессии старше 30 дней"));
    auto *closeBtn = new QPushButton(tr("Закрыть"), &dlg);

    connect(openBtn, &QPushButton::clicked, &dlg, openSelected);
    connect(newBtn, &QPushButton::clicked, &dlg, [&]() {
        dlg.accept();
        onClearClicked();
    });
    connect(renameBtn, &QPushButton::clicked, &dlg, [&]() {
        QListWidgetItem *it = listWidget->currentItem();
        if (!it) return;
        const QString id = it->data(Qt::UserRole).toString();
        const QString oldTitle = it->data(Qt::UserRole + 1).toString();
        bool ok = false;
        const QString newTitle = QInputDialog::getText(&dlg, tr("Переименовать сессию"),
                                                       tr("Название сессии:"), QLineEdit::Normal, oldTitle, &ok).trimmed();
        if (ok && !newTitle.isEmpty()) {
            AiSessionStore::renameSession(id, newTitle);
            if (id == mCurrentSessionId) mCurrentSessionTitle = newTitle;
            reloadFromStore();
        }
    });
    connect(deleteBtn, &QPushButton::clicked, &dlg, deleteSelected);
    connect(pruneBtn, &QPushButton::clicked, &dlg, [&]() {
        const QDateTime cutoff = QDateTime::currentDateTime().addDays(-30);
        int oldCount = 0;
        for (const auto &s : allSessions) {
            if (s.updatedAt.isValid() && s.updatedAt < cutoff) ++oldCount;
        }
        if (oldCount == 0) {
            QMessageBox::information(&dlg, tr("Очистка сессий"), tr("Сессий старше 30 дней не найдено."));
            return;
        }
        if (QMessageBox::question(&dlg, tr("Очистка старых сессий"),
                                  tr("Удалить %1 сессий старше 30 дней?").arg(oldCount),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        AiSessionStore::deleteSessionsOlderThan(30);
        reloadFromStore();
    });
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    btnRow->addWidget(openBtn);
    btnRow->addWidget(newBtn);
    btnRow->addWidget(renameBtn);
    btnRow->addWidget(deleteBtn);
    btnRow->addWidget(pruneBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(closeBtn);
    layout->addLayout(btnRow);

    dlg.exec();
}

void AiChatSessionPane::showQuickChoices(const QList<AiQuickChoice> &choices,
                                        const QString &questionTitle,
                                        bool allowMultiple)
{
    if (!mChoicesBar || !mChoicesLayout) return;
    hideQuickChoices();
    if (choices.isEmpty()) return;

    mCurrentChoices = choices;
    mCurrentChoicesTitle = questionTitle.trimmed();
    mCurrentChoicesAllowMultiple = allowMultiple && (choices.size() >= 2);
    rebuildQuickChoicesUi();
    emit statusChanged(mCurrentSessionId);
}

void AiChatSessionPane::clearQuickChoicesLayout()
{
    if (!mChoicesLayout) return;
    std::function<void(QLayout *)> clearLay = [&](QLayout *lay) {
        if (!lay) return;
        while (QLayoutItem *item = lay->takeAt(0)) {
            if (QLayout *childLay = item->layout()) {
                clearLay(childLay);
                delete childLay; // childLay == item; deleting both causes double-free crash
            } else if (QWidget *w = item->widget()) {
                w->hide();
                w->deleteLater();
                delete item;
            } else {
                delete item;
            }
        }
    };
    clearLay(mChoicesLayout);
}

void AiChatSessionPane::rebuildQuickChoicesUi()
{
    if (!mChoicesBar || !mChoicesLayout) return;
    clearQuickChoicesLayout();
    if (mCurrentChoices.isEmpty()) {
        mChoicesBar->setVisible(false);
        return;
    }

    const bool multi = mCurrentChoicesAllowMultiple && (mCurrentChoices.size() >= 2);
    if (mChoicesMultiToggle) {
        const QSignalBlocker blk(mChoicesMultiToggle);
        mChoicesMultiToggle->setVisible(mCurrentChoices.size() >= 2);
        mChoicesMultiToggle->setChecked(multi);
    }

    if (mChoicesLabel) {
        if (!mCurrentChoicesTitle.isEmpty()) {
            mChoicesLabel->setText(mCurrentChoicesTitle);
        } else {
            mChoicesLabel->setText(multi ? tr("Выберите один или несколько вариантов:") : tr("Выберите вариант:"));
        }
    }

    if (multi) {
        auto checks = QSharedPointer<QList<QPointer<QCheckBox>>>::create();
        for (const auto &ch : mCurrentChoices) {
            const QString displayTxt = !ch.fullText.trimmed().isEmpty() ? ch.fullText.trimmed() : ch.shortLabel;
            auto *item = new WrappingChoiceItem(displayTxt, true, {}, mChoicesBar);
            if (QCheckBox *cb = item->checkBox()) {
                cb->setProperty("fullChoiceText", ch.fullText);
                checks->append(cb);
            }
            mChoicesLayout->addWidget(item);
        }

        auto *actionRowWidget = new QWidget(mChoicesBar);
        auto *actionRow = new QHBoxLayout(actionRowWidget);
        actionRow->setContentsMargins(0, 2, 0, 0);
        actionRow->setSpacing(4);

        auto *selectAllBtn = new QPushButton(tr("Выбрать все"), actionRowWidget);
        selectAllBtn->setObjectName(QStringLiteral("aiChoiceSecondary"));
        selectAllBtn->setCursor(Qt::PointingHandCursor);
        selectAllBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);

        auto *submitBtn = new QPushButton(tr("Отправить выбранные (0)"), actionRowWidget);
        submitBtn->setObjectName(QStringLiteral("aiChoiceSubmit"));
        submitBtn->setCursor(Qt::PointingHandCursor);
        submitBtn->setEnabled(false);

        QPointer<QPushButton> selectAllPtr(selectAllBtn);
        QPointer<QPushButton> submitPtr(submitBtn);
        auto updateSelectionState = [checks, selectAllPtr, submitPtr]() {
            int checkedCount = 0;
            int totalCount = 0;
            for (const QPointer<QCheckBox> &cb : *checks) {
                if (!cb) continue;
                ++totalCount;
                if (cb->isChecked()) ++checkedCount;
            }
            if (submitPtr) {
                submitPtr->setText(tr("Отправить выбранные (%1)").arg(checkedCount));
                submitPtr->setEnabled(checkedCount > 0);
            }
            if (selectAllPtr) {
                selectAllPtr->setText((totalCount > 0 && checkedCount == totalCount)
                                          ? tr("Снять все")
                                          : tr("Выбрать все"));
            }
        };

        for (const QPointer<QCheckBox> &cb : *checks) {
            if (cb) {
                connect(cb, &QCheckBox::toggled, this, [updateSelectionState](bool) {
                    updateSelectionState();
                });
            }
        }

        connect(selectAllBtn, &QPushButton::clicked, this, [checks, updateSelectionState]() {
            bool allChecked = true;
            for (const QPointer<QCheckBox> &cb : *checks) {
                if (cb && !cb->isChecked()) {
                    allChecked = false;
                    break;
                }
            }
            const bool targetState = !allChecked;
            for (const QPointer<QCheckBox> &cb : *checks) {
                if (cb) cb->setChecked(targetState);
            }
            updateSelectionState();
        });

        connect(submitBtn, &QPushButton::clicked, this, [this, checks]() {
            if (mBusy || mLlmClient->isBusy()) return;
            QStringList picked;
            for (const QPointer<QCheckBox> &cb : *checks) {
                if (cb && cb->isChecked()) {
                    picked.append(cb->property("fullChoiceText").toString());
                }
            }
            if (picked.isEmpty()) return;
            hideQuickChoices();
            if (picked.size() == 1) {
                mInputEdit->setPlainText(picked.first());
            } else {
                mInputEdit->setPlainText(tr("Выполни выбранные пункты:\n- %1").arg(picked.join("\n- ")));
            }
            onSendClicked();
        });

        actionRow->addWidget(selectAllBtn, 0);
        actionRow->addWidget(submitBtn, 1);
        mChoicesLayout->addWidget(actionRowWidget);
    } else {
        for (const auto &ch : mCurrentChoices) {
            const QString displayTxt = !ch.fullText.trimmed().isEmpty() ? ch.fullText.trimmed() : ch.shortLabel;
            const QString replyText = ch.fullText;
            auto *item = new WrappingChoiceItem(displayTxt, false, [this, replyText]() {
                if (mBusy || mLlmClient->isBusy()) return;
                hideQuickChoices();
                mInputEdit->setPlainText(replyText);
                onSendClicked();
            }, mChoicesBar);
            mChoicesLayout->addWidget(item);
        }
    }
    mChoicesBar->setVisible(true);
}

int AiChatSessionPane::detectActiveProjectId() const
{
    if (!mAttachedDocs.isEmpty()) {
        AiHostDocumentInfo docInfo;
        if (AiHostRegistry::host()->getDocumentInfo(mAttachedDocs.first().plotId, docInfo)) {
            if (docInfo.projectId > 0) return docInfo.projectId;
        }
    }
    if (mCurrentSessionProjectId > 0) {
        return mCurrentSessionProjectId;
    }
    return 0;
}

void AiChatSessionPane::hideQuickChoices()
{
    if (!mChoicesBar || !mChoicesLayout) return;
    clearQuickChoicesLayout();
    mCurrentChoices.clear();
    mCurrentChoicesTitle.clear();
    mCurrentChoicesAllowMultiple = false;
    if (mChoicesMultiToggle) {
        const QSignalBlocker blk(mChoicesMultiToggle);
        mChoicesMultiToggle->setChecked(false);
        mChoicesMultiToggle->setVisible(false);
    }
    mChoicesBar->setVisible(false);
    emit statusChanged(mCurrentSessionId);
}

QList<AiQuickChoice> AiChatSessionPane::extractQuickChoices(const QString &assistantMarkdown,
                                                           bool *suggestMultiple)
{
    if (suggestMultiple) *suggestMultiple = false;
    QList<AiQuickChoice> result;
    const QString trimmedAll = assistantMarkdown.trimmed();
    if (trimmedAll.isEmpty()) return result;

    const QStringList lines = trimmedAll.split('\n');

    // Check whether the assistant is actually asking the user to pick/decide an option
    const int tailStart = qMax(0, lines.size() - 25);
    QString tailText;
    for (int i = tailStart; i < lines.size(); ++i) {
        tailText += lines[i] + "\n";
    }
    const QString tailLow = tailText.toLower();

    static const QStringList kChoiceCues{
        "выбер", "вариант", "как продолж", "что делаем", "дальнейш",
        "какой ", "какую ", "какие ", "хотите", "предлагаю", "можем ",
        "уточн", "сообщите", "подтверд", "перейти к", "с чего начн",
        "choose", "option", "which ", "how would you like"
    };
    bool hasCue = false;
    for (const QString &cue : kChoiceCues) {
        if (tailLow.contains(cue)) {
            hasCue = true;
            break;
        }
    }
    if (!hasCue) {
        for (int i = qMax(0, lines.size() - 8); i < lines.size(); ++i) {
            if (lines[i].contains('?')) {
                hasCue = true;
                break;
            }
        }
    }
    if (!hasCue) return result;

    auto cleanMarkdownText = [](QString s) -> QString {
        static const QRegularExpression linkRe(R"(\[([^\]]+)\]\([^\)]+\))");
        s.replace(linkRe, "\\1");
        s.remove("**");
        s.remove("__");
        s.remove('`');
        return s.simplified();
    };

    // Match numbered (1. / 1) / **1.**), lettered (А) / Б) / A) / B)), or explicit "Вариант 1: / Вариант 1 —" lines
    static const QRegularExpression numberedRe(
        R"(^\s*(?:[-*•]\s+)?(?:\*\*)?(?:(?:Вариант|Опция|Option)\s+(\d+|[А-ЕA-F])(?:\*\*)?\s*[\.\):—–\-]|(\d+|[А-ЕA-F])[\.\):])(?:\*\*)?\s+(.+)$)",
        QRegularExpression::CaseInsensitiveOption);
    // Match bold bullet options (- **Title** — desc) when directly under a choice prompt
    static const QRegularExpression bulletOptRe(R"(^\s*[-*•]\s+\*\*([^*]+)\*\*(.*)$)");

    struct RawItem {
        QString key;
        QString text;
        int lineIdx = 0;
    };

    QList<RawItem> bestBlock;
    QList<RawItem> curBlock;
    bool inCodeBlock = false;
    bool explicitPromptSeen = false;

    for (int i = tailStart; i < lines.size(); ++i) {
        const QString t = lines[i].trimmed();
        if (t.startsWith("```")) {
            inCodeBlock = !inCodeBlock;
            curBlock.clear();
            continue;
        }
        if (inCodeBlock) continue;

        if (t.isEmpty()) continue;

        const QString tLow = t.toLower();
        if (tLow.contains("выбер") || tLow.contains("как продолж") || tLow.contains("вариант") || tLow.contains("что делаем")) {
            explicitPromptSeen = true;
        }

        const auto nm = numberedRe.match(t);
        if (nm.hasMatch()) {
            const QString key = !nm.captured(1).isEmpty() ? nm.captured(1) : nm.captured(2);
            curBlock.append(RawItem{key, nm.captured(3), i});
            continue;
        }
        if (explicitPromptSeen) {
            const auto bm = bulletOptRe.match(t);
            if (bm.hasMatch()) {
                curBlock.append(RawItem{QString::number(curBlock.size() + 1), bm.captured(1) + bm.captured(2), i});
                continue;
            }
        }

        if (curBlock.size() >= 2 && curBlock.size() <= 8) {
            bestBlock = curBlock;
        }
        curBlock.clear();
    }
    if (curBlock.size() >= 2 && curBlock.size() <= 8) {
        bestBlock = curBlock;
    }

    if (bestBlock.size() < 2 || bestBlock.size() > 8) {
        return result;
    }

    // Ensure the option block is near the end of the message (within last 6 non-empty lines)
    int nonEmptyAfter = 0;
    for (int i = bestBlock.last().lineIdx + 1; i < lines.size(); ++i) {
        if (!lines[i].trimmed().isEmpty()) nonEmptyAfter++;
    }
    if (nonEmptyAfter > 5) {
        return result;
    }

    if (suggestMultiple) {
        static const QStringList kMultiCues{
            "несколько", "какие из", "какие пункт", "какие задач", "какие шаг",
            "отметьте", "что сделать дальше", "что делаем дальше", "дальнейшие шаги",
            "выполнить всё", "выполнить все", "все пункты", "можно выбрать",
            "select all", "multiple", "one or more"
        };
        for (const QString &mc : kMultiCues) {
            if (tailLow.contains(mc)) {
                *suggestMultiple = true;
                break;
            }
        }
    }

    for (const auto &it : bestBlock) {
        const QString cleaned = cleanMarkdownText(it.text);
        if (cleaned.isEmpty()) continue;
        const QString full = QString("%1. %2").arg(it.key, cleaned);
        result.append(AiQuickChoice{full, full});
    }
    return result;
}

void AiChatSessionPane::onClearClicked()
{
    cancelActiveToolWorker();
    if (mActiveProjectTeamCancelFlag) {
        mActiveProjectTeamCancelFlag->store(true);
    }
    if (mActiveCoreRunner && !AiAgentRunner::isTerminalState(mActiveCoreRunner->state())) {
        mIgnoreNextRunnerCancelNote = true;
        mActiveCoreRunner->cancel(mActiveCoreRunner->stateVersion());
        mIgnoreNextRunnerCancelNote = false;
    }
    mCoreRunnerOwnsLiveClient = false;
    mLlmClient->abort();
    if (mStreamRenderTimer) mStreamRenderTimer->stop();
    mStreamingBuffer.clear();
    mStreamingReasoningBuffer.clear();
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;
    removeStreamingPreviewTail();
    setBusy(false);
    saveCurrentSession();
    resetConversation();
}

void AiChatSessionPane::onRetryLastClicked()
{
    if (mBusy || mLlmClient->isBusy()) return;
    resetCliSessionState();
    QString lastUserText;
    for (int i = mTranscript.size() - 1; i >= 0; --i) {
        if (mTranscript[i].kind == AiTranscriptEntry::Kind::Message && mTranscript[i].isUser) {
            lastUserText = mTranscript[i].rawText.section(QStringLiteral("\n\n📎"), 0, 0).trimmed();
            break;
        }
    }
    if (lastUserText.isEmpty()) {
        appendSystemNote(tr("Нет предыдущего запроса для повтора."));
        return;
    }
    const QString draft = unsentDraft(); // what was typed meanwhile stays
    mInputEdit->setPlainText(draft.isEmpty() || draft == lastUserText ? lastUserText : lastUserText + QStringLiteral("\n\n") + draft);
    mInputEdit->setFocus();
    QTextCursor cur = mInputEdit->textCursor();
    cur.movePosition(QTextCursor::End);
    mInputEdit->setTextCursor(cur);
}

void AiChatSessionPane::onCompactConversationClicked()
{
    if (mBusy || mLlmClient->isBusy() || (mCompactClient && mCompactClient->isBusy())) return;
    resetCliSessionState();
    const AiPruneStats t1 = AiContextCompactor::applyTier1SurgicalPrune(mMessages, 10);
    if (t1.changed) {
        mLastPromptTokens = 0;
        mMsgCountAtLastPrompt = 0;
    }
    const int split = AiContextCompactor::findSafeSplitIndex(mMessages, 8);
    if (split > 2) {
        startSemanticCompaction(/*resumeChatAfter=*/false, /*userInitiated=*/true);
        return;
    }
    if (t1.changed && t1.tokensAfter < t1.tokensBefore) {
        appendSystemNote(tr("🧹 Очищен технический шум контекста: ~%1k → ~%2k ток. (прочитанные документы и выводы сохранены).")
                             .arg(QString::number(t1.tokensBefore / 1000.0, 'f', 1),
                                  QString::number(t1.tokensAfter / 1000.0, 'f', 1)));
        updateIdleStatusLabel();
        saveCurrentSession();
    } else {
        appendSystemNote(tr("Контекст диалога уже компактный — сжатие не требуется."));
    }
}

void AiChatSessionPane::onSettingsClicked()
{
    emit settingsRequested(0);
}

void AiChatSessionPane::onSettingsClickedAtTab(int initialTab)
{
    emit settingsRequested(initialTab);
}

void AiChatSessionPane::onSendClicked()
{
    if (mBusy || mLlmClient->isBusy()) {
        return;
    }
    const QString text = mInputEdit->toPlainText().trimmed();
    if (text.isEmpty()) {
        return;
    }
    if (mProfiles.isEmpty() && !mCustomCoreTransport) {
        appendSystemNote(tr(
            "Не добавлено ни одного профиля модели. Откройте <b>Настройки → «+ Добавить»</b>, чтобы подключить "
            "подписку CLI (Claude Code, OpenAI Codex, Gemini), локальный сервер или облачный API."));
        emit settingsRequested(0);
        return;
    }

    mInputEdit->clear();
    hideQuickChoices();

    if (mUseCoreAgentRunner && mActiveCoreRunner &&
        mActiveCoreRunner->state() == AiAgentRunState::WaitingInput) {
        appendUserOrAssistantMessage(tr("Инженер"), true, text);
        setBusy(true);
        setBusyPhase(tr("Передача ответа в AiAgentRunner…"));
        mActiveCoreRunner->answer(mActiveCoreRunner->stateVersion(), text);
        return;
    }

    if (mProjectTeamMode) {
        runProjectTeamSession(text);
        return;
    }

    // If agent paused on step limit and user simply typed "продолжай / дальше / continue",
    // seamlessly resume the exact pending tool calls without dropping context or re-announcing attachments!
    if (mPausedAtStepLimit && !mPendingToolCalls.isEmpty() && mService) {
        QString norm = text.trimmed().toLower();
        norm.remove(QRegularExpression(QStringLiteral("[.!?,:;\\s]+$")));
        static const QSet<QString> kContinuePhrases = {
            QStringLiteral("продолжай"), QStringLiteral("продолжи"), QStringLiteral("продолжить"),
            QStringLiteral("продолжаем"), QStringLiteral("дальше"), QStringLiteral("далее"),
            QStringLiteral("давай"), QStringLiteral("давай дальше"), QStringLiteral("ок"),
            QStringLiteral("continue"), QStringLiteral("go on"), QStringLiteral("resume")
        };
        if (kContinuePhrases.contains(norm)) {
            appendUserOrAssistantMessage(tr("Инженер"), true, text);
            mPausedAtStepLimit = false;
            mAgentStepCount = 0;
            mConsecutiveAutoNudgeCount = 0;
            mTurnAutoNudgeCount = 0;
            mTransientDegenerateRetryCount = 0;
            mTurnLoopAdvisoryReminders.clear();
            mBatchFileReadsExecuted = 0;
            mTurnFileReadsExecuted = 0;
            mBatchBulkGuardNotified = false;
            setBusy(true);
            runNextPendingToolCall();
            return;
        }
    }

    const bool wasStepPause = mPausedAtStepLimit;
    mPausedAtStepLimit = false;
    mPendingToolCalls.clear();
    mPendingToolIndex = 0;
    sanitizeMessageHistory(wasStepPause);

    QString displayText = text;
    QString llmContent = text;
    expandToolGroupsForTurn(text);
    int detectedProjId = detectActiveProjectId();
    if (!mAttachedDocs.isEmpty()) {
        QStringList newDocCtxLines;
        QStringList existingDocCtxLines;
        QStringList displayLinks;
        for (const auto &d : mAttachedDocs) {
            QString extHint;
            AiHostDocumentInfo docInfo;
            if (AiHostRegistry::host()->getLoadedDocumentInfoInMemory(d.plotId, docInfo)) {
                const QString e = docInfo.extension.trimmed().toLower().remove(QChar('.'));
                if (e == QLatin1String("docx") || e == QLatin1String("doc") || e == QLatin1String("rtf"))
                    extHint = QStringLiteral(" [.docx → inspect_word_structure / edit_word_document]");
                else if (e == QLatin1String("xlsx") || e == QLatin1String("xls"))
                    extHint = QStringLiteral(" [.xlsx → inspect_excel_structure / audit_excel_formulas / edit_excel_document]");
                else if (e == QLatin1String("dwg") || e == QLatin1String("dxf"))
                    extHint = QStringLiteral(" [.dwg → inspect_dwg / audit_dwg / query_dwg_spatial]");
                else if (e == QLatin1String("pdf"))
                    extHint = QStringLiteral(" [.pdf → read_document_content / inspect_pdf_booklet]");
                if (detectedProjId <= 0 && docInfo.projectId > 0) {
                    detectedProjId = docInfo.projectId;
                }
            }
            const QString entry = QString("- plot_id=%1 (%2)%3").arg(d.plotId).arg(d.label, extHint);
            if (!mAnnouncedAttachedPlots.contains(d.plotId)) {
                mAnnouncedAttachedPlots.insert(d.plotId);
                newDocCtxLines << entry;
            } else {
                existingDocCtxLines << entry;
            }
            displayLinks << QString("[#%1 %2](vproject://plot/%1)").arg(d.plotId).arg(d.label);
        }
        if (!newDocCtxLines.isEmpty()) {
            displayText += "\n\n📎 Прикреплено: " + displayLinks.join(", ");
            llmContent = QString(
                "[Контекст — прикреплённые пользователем документы (%1):\n%2\n"
                "Используй указанный plot_id и рекомендуемый инструмент сразу без лишних поисков.]\n\n%3")
                .arg(AiHostRegistry::identity().storageLabelNom, newDocCtxLines.join("\n"), llmContent);
        } else if (!existingDocCtxLines.isEmpty()) {
            llmContent = QString(
                "[В панели прикреплений остаются ранее переданные документы: %1. "
                "Если ты уже читал их содержимое выше в этом диалоге — НЕ перечитывай их повторно.]\n\n%2")
                .arg(existingDocCtxLines.join("; "), llmContent);
        }
    }

    QList<AiChatImageItem> userAttachedImages;
    if (!mAttachedLocalFiles.isEmpty()) {
        QStringList newFileCtxLines;
        QStringList existingFileCtxLines;
        QStringList displayFiles;
        for (const QString &fp : mAttachedLocalFiles) {
            const QFileInfo fi(fp);
            const QString extLow = fi.suffix().toLower();
            const bool isImg = (extLow == QLatin1String("png") || extLow == QLatin1String("jpg") ||
                                extLow == QLatin1String("jpeg") || extLow == QLatin1String("bmp") ||
                                extLow == QLatin1String("webp"));
            const QString nativePath = QDir::toNativeSeparators(fp);
            const qint64 kb = qMax<qint64>(1, fi.size() / 1024);
            const QString entry = QString("- file_path=\"%1\" (имя: %2, расширение: .%3, размер: %4 КБ)")
                                      .arg(nativePath, fi.fileName(), extLow)
                                      .arg(kb);
            if (!mAnnouncedAttachedFiles.contains(fp)) {
                mAnnouncedAttachedFiles.insert(fp);
                newFileCtxLines << entry;
                if (isImg && fi.exists() && userAttachedImages.size() < 4) {
                    userAttachedImages.append(AiChatImageItem{fp, fi.fileName(), QStringLiteral("user_upload")});
                }
            } else {
                existingFileCtxLines << QString("\"%1\"").arg(fi.fileName());
            }
            displayFiles << QString("%1 `%2`").arg(isImg ? QStringLiteral("🖼") : QStringLiteral("📄"), fi.fileName());
        }
        if (!newFileCtxLines.isEmpty()) {
            displayText += "\n\n📎 Файлы: " + displayFiles.join(", ");
            llmContent = QString(
                "[Контекст — прикреплённые пользователем локальные файлы (перетащены в чат / вставлены Ctrl+V / выбраны с диска):\n%1\n"
                "Для чтения текста/PDF-сканов/изображений используй read_document_content(file_path=...) и при необходимости "
                "inspect_document_images(file_path=...) (OCR + визуальный просмотр штампов/подписей). "
                "Для DWG/DXF используй %4. %3]\n\n%2")
                .arg(newFileCtxLines.join("\n"), llmContent,
                     AiHostRegistry::host()->isHostReady()
                         ? QStringLiteral("Эти файлы можно сразу загружать %1 при создании корреспонденции (create_correspondence), "
                                          "ТУ и согласований (create_technical_spec / update_technical_spec / add_technical_spec_history) или документов (load_document_file).")
                               .arg(AiHostRegistry::identity().storageLabelAcc)
                         : QString(),
                     currentProfile().supportsVision
                         ? QStringLiteral("inspect_dwg / audit_dwg / render_dwg_preview")
                         : QStringLiteral("inspect_dwg / audit_dwg / extract_dwg_data / query_dwg_spatial"));
        } else if (!existingFileCtxLines.isEmpty()) {
            llmContent = QString(
                "[В панели прикреплений остаются ранее переданные локальные файлы: %1. "
                "Если ты уже читал их содержимое выше — НЕ перечитывай повторно.]\n\n%2")
                .arg(existingFileCtxLines.join(", "), llmContent);
        }
    }

    if (!mAttachedLocalFolders.isEmpty()) {
        QStringList newFolderCtxLines;
        QStringList existingFolderCtxLines;
        QStringList displayFolders;
        QStringList twinDigestBlocks;
        for (const QString &dp : mAttachedLocalFolders) {
            const QFileInfo dfi(dp);
            const QString nativePath = QDir::toNativeSeparators(dp);
            const QJsonObject sum = AiAgentService::inspectAttachedFolderSummary(dp, 12);
            const int totalFiles = sum.value(QStringLiteral("total_files")).toInt(0);
            const bool capped = sum.value(QStringLiteral("scan_capped")).toBool(false);
            const QJsonObject extObj = sum.value(QStringLiteral("extension_counts")).toObject();
            QStringList extParts;
            for (auto it = extObj.constBegin(); it != extObj.constEnd(); ++it) {
                extParts << QStringLiteral(".%1: %2").arg(it.key()).arg(it.value().toInt());
            }
            QStringList sampleList;
            for (const QJsonValue &sv : sum.value(QStringLiteral("sample_files")).toArray()) {
                sampleList << sv.toString();
            }
            QString entry = QStringLiteral("- folder_path=\"%1\" (имя: %2, файлов: %3%4%5)")
                                .arg(nativePath, dfi.fileName())
                                .arg(totalFiles)
                                .arg(capped ? QStringLiteral("+") : QString(),
                                     extParts.isEmpty() ? QString() : QStringLiteral(", типы: %1").arg(extParts.mid(0, 8).join(QStringLiteral(", "))));
            if (!sampleList.isEmpty()) {
                entry += QStringLiteral("\n  Примеры файлов: %1%2")
                             .arg(sampleList.join(QStringLiteral("; ")),
                                  totalFiles > sampleList.size() ? QStringLiteral(" …") : QString());
            }
            const bool alreadyAnnounced = mAnnouncedAttachedFolders.contains(dp);
            QString twinPath;
            bool twinInSync = false;
            QString twinStatus;
            QString twinSha;
            QString twinErr;
            const QString twinBlock = buildAttachedFolderTwinDigestBlock(
                dp, 1600, &twinPath, &twinInSync, &twinStatus, &twinSha, &twinErr);
            bool injectedForThisFolder = false;
            if (!twinBlock.isEmpty()) {
                mAttachedFolderTwinStatus.insert(dp, twinStatus);
                mAttachedFolderTwinInSync.insert(dp, twinInSync);
                if (!twinPath.isEmpty()) mAttachedFolderTwinPath.insert(dp, twinPath);
                const QString sig = twinSha + QLatin1Char('|') + twinStatus;
                if (!alreadyAnnounced || mInjectedFolderTwinSig.value(dp) != sig) {
                    twinDigestBlocks << twinBlock;
                    mInjectedFolderTwinSig.insert(dp, sig);
                    injectedForThisFolder = true;
                }
            } else if (!twinErr.isEmpty()) {
                mAttachedFolderTwinStatus.insert(dp, tr("Ошибка чтения: %1").arg(twinErr));
                mAttachedFolderTwinInSync.insert(dp, false);
                if (!twinPath.isEmpty()) mAttachedFolderTwinPath.insert(dp, twinPath);
                if (!alreadyAnnounced) {
                    twinDigestBlocks << QStringLiteral("[Примечание — в папке \"%1\" найден `project_twin.json`, но не удалось прочитать его (%2).]")
                                            .arg(dfi.fileName(), twinErr);
                }
            } else {
                mAttachedFolderTwinStatus.remove(dp);
                mAttachedFolderTwinInSync.remove(dp);
                mAttachedFolderTwinPath.remove(dp);
            }

            if (!alreadyAnnounced) {
                mAnnouncedAttachedFolders.insert(dp);
                newFolderCtxLines << entry;
            } else {
                QString existingEntry = QStringLiteral("\"%1\" (%2)").arg(dfi.fileName(), nativePath);
                if (!twinBlock.isEmpty() && !twinStatus.isEmpty() && !injectedForThisFolder) {
                    existingEntry += QStringLiteral(" [Project Twin: %1]").arg(twinStatus);
                }
                existingFolderCtxLines << existingEntry;
            }
            displayFolders << QStringLiteral("📁 `%1` (%2%3)").arg(dfi.fileName()).arg(totalFiles).arg(capped ? QStringLiteral("+") : QString());
        }
        updateTwinStatusUi();
        if (!twinDigestBlocks.isEmpty()) {
            llmContent = twinDigestBlocks.join(QStringLiteral("\n\n")) + QStringLiteral("\n\n") + llmContent;
        }
        if (!newFolderCtxLines.isEmpty()) {
            displayText += QStringLiteral("\n\n📁 Папки: ") + displayFolders.join(QStringLiteral(", "));
            llmContent = QStringLiteral(
                "[Контекст — прикреплённые пользователем локальные папки с документами (операции чтения и записи разрешены строго внутри указанных папок):\n%1\n"
                "Сначала вызови list_attached_folder(folder_path=...) для получения точного списка всех file_path и подпапок. "
                "Затем обработай нужные файлы профильными инструментами (read_document_content, inspect_dwg, edit_word_document, edit_excel_document, build_dwg_drawing, merge_pdf_files и др.). "
                "Чтобы сохранить результат в прикреплённую папку, укажи относительный путь от папки (например, `01_AR/AR_01_Plan_1F.dwg`) или полный путь внутри неё в output_path (для выгрузки из базы — в target_path / output_path): %4%3]\n\n%2")
                .arg(newFolderCtxLines.join(QStringLiteral("\n")), llmContent,
                     AiHostRegistry::host()->isHostReady()
                         ? QStringLiteral(" Чтобы загрузить результаты %1, сначала уточни дерево разделов через list_document_tree_types(project_id) и используй load_document_file / create_document_version.")
                               .arg(AiHostRegistry::identity().storageLabelAcc)
                         : QString(),
                     stagesLocalFolderWrites()
                         ? QStringLiteral("в Режиме плана изменения сначала собираются в черновик и ставятся на утверждение пользователю, а в Автономном режиме записываются сразу.")
                         : QStringLiteral("в прикреплённую рабочую папку файлы (включая выгрузку из базы через export_plot_file / extract_plot_add_file) можно записывать и сохранять сразу напрямую, а любые изменения в Базе проектов в Режиме плана ставятся на утверждение пользователю."));
        } else if (!existingFolderCtxLines.isEmpty()) {
            llmContent = QStringLiteral(
                "[В панели прикреплений остаются ранее переданные рабочие папки: %1. "
                "При необходимости списка файлов используй list_attached_folder.]\n\n%2")
                .arg(existingFolderCtxLines.join(QStringLiteral("; ")), llmContent);
        }
    }
    if (!mAttachedDocs.isEmpty() || !mAttachedLocalFiles.isEmpty() || !mAttachedLocalFolders.isEmpty()) {
        setAttachBarCollapsed(true);
    }

    // Zero-hop active project header + shared project knowledge base (saves 2-3 exploratory tool hops!)
    bool needAsyncKbLoad = false;
    QString asyncKbZeroHopHeader;
    if (detectedProjId > 0) {
        const bool firstForProject = !mInjectedKnowledgeProjects.contains(detectedProjId);
        mCurrentSessionProjectId = detectedProjId;
        if (firstForProject) {
            mInjectedKnowledgeProjects.insert(detectedProjId);
            QString zeroHopHeader;
            {
                AiHostProjectInfo proj;
                if (AiHostRegistry::host()->getProjectInfo(detectedProjId, proj)) {
                    zeroHopHeader = QStringLiteral(
                        "[Активный проект (Zero-hop контекст): project_id=%1, шифр=«%2», название=«%3», стадия=«%4», ГИП=«%5», документов=%6. "
                        "Используй этот project_id напрямую без лишнего вызова get_context/list_projects.]\n\n")
                        .arg(detectedProjId)
                        .arg(proj.shortNum.trimmed(),
                             proj.shortName.trimmed(),
                             proj.stage.trimmed(),
                             proj.gip.trimmed())
                        .arg(proj.docCount);
                }
            }
            AiProjectKnowledgeRecord kb;
            if (AiSessionStore::tryGetCachedProjectKnowledge(detectedProjId, kb)) {
                if (kb.exists && !kb.contentMd.trimmed().isEmpty()) {
                    llmContent = zeroHopHeader + QString(
                        "[Общая база знаний проекта #%1 (v%2, обновил: %3) — учитывай эти уже известные факты и особенности проекта. "
                        "Если в ходе работы появятся НОВЫЕ важные долгоживущие факты о проекте (без дублирования уже записанного и без мелкого шума), "
                        "в конце анализа дополни её через update_project_knowledge:\n%4]\n\n%5")
                        .arg(detectedProjId)
                        .arg(kb.versionNum)
                        .arg(kb.updatedBy, kb.contentMd.left(8000), llmContent);
                } else {
                    llmContent = zeroHopHeader + QString(
                        "[Примечание: общая база знаний проекта #%1 (PROJECT.md) пока не заполнена. "
                        "Если в ходе анализа проекта или ключевых документов ты соберёшь важные долгоживущие факты об объекте "
                        "(параметры, принятые шифры, требования заказчика/ТУ, системные риски), в конце работы зафиксируй краткую выжимку "
                        "(5–20 строк, только важное) через update_project_knowledge(project_id=%1).]\n\n%2")
                        .arg(detectedProjId)
                        .arg(llmContent);
                }
            } else {
                // Defer KB lookup to AiDbWorker right after setBusy(true) so clicking "Send" is 100% instant!
                needAsyncKbLoad = true;
                asyncKbZeroHopHeader = zeroHopHeader;
            }
        }
    }

    // Inform the LLM about any Plan Mode approvals / discards / queue edits that happened since its last turn!
    if (!mPendingPlanEvents.isEmpty()) {
        llmContent = mPendingPlanEvents.join(QStringLiteral("\n\n")) + QStringLiteral("\n\n") + llmContent;
        mPendingPlanEvents.clear();
    } else if (!mStagedActions.isEmpty()) {
        QStringList waitingItems;
        for (const auto &a : mStagedActions) {
            waitingItems << QStringLiteral("%1 (staged_id=%2)").arg(a.summary, a.id);
        }
        llmContent = QStringLiteral("[Текущая очередь черновика плана: %1 действий ещё НЕ применены и ждут утверждения: %2]\n\n%3")
                         .arg(mStagedActions.size())
                         .arg(waitingItems.join(QStringLiteral("; ")), llmContent);
    }

    const QString activeDelivCtx = mDeliverables.buildPromptContextBlock();
    if (!activeDelivCtx.isEmpty()) {
        llmContent = activeDelivCtx + QStringLiteral("\n\n") + llmContent;
    }

    appendUserOrAssistantMessage(tr("Инженер"), true, displayText, userAttachedImages);

    // If user pasted/attached raster images and the active model supports Vision, embed them directly into the user turn!
    QJsonValue userMsgContent(llmContent);
    if (!userAttachedImages.isEmpty() && currentProfile().supportsVision) {
        QJsonArray parts;
        parts.append(QJsonObject{{"type", "text"}, {"text", llmContent}});
        for (const auto &im : userAttachedImages) {
            QImage img(im.filePath);
            if (img.isNull()) continue;
            if (img.width() > 1536 || img.height() > 1536) {
                img = img.scaled(1536, 1536, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            QByteArray ba;
            QBuffer buf(&ba);
            buf.open(QIODevice::WriteOnly);
            if (img.save(&buf, "JPEG", 84) && !ba.isEmpty()) {
                const QString dataUrl = QStringLiteral("data:image/jpeg;base64,") + QString::fromLatin1(ba.toBase64());
                parts.append(QJsonObject{
                    {"type", "image_url"},
                    {"image_url", QJsonObject{{"url", dataUrl}}}
                });
            }
        }
        if (parts.size() > 1) {
            userMsgContent = parts;
        }
    }
    mMessages.append(QJsonObject{
        {"role", "user"},
        {"content", userMsgContent}
    });

    mAgentStepCount = 0;
    mConsecutiveAutoNudgeCount = 0;
    mTurnAutoNudgeCount = 0;
    mTransientDegenerateRetryCount = 0;
    mTurnLoopAdvisoryReminders.clear();
    mTurnVerificationLedger.clear();
    mTurnPreToolTargetSha.clear();
    mTurnHadMutationAttempt = false;
    mLastDeliveryStatus = AiRunDeliveryStatus::Answer;
    mLastDeliveryReason.clear();
    mConsecutiveChoiceErrors = 0;
    mLastToolCallSig.clear();
    mConsecutiveIdenticalToolCalls = 0;
    mLastFailedToolName.clear();
    mConsecutiveSameToolFailures = 0;
    mLoopGuard.reset();
    mPendingLoopWarnHint.clear();
    mConsecutiveLoopBlocks = 0;
    mTurnToolLoopTripped = false;
    mTurnToolLoopReason.clear();
    mPendingMidRunContextNotices.clear();
    mAutoLoopRecoveryCount = 0;
    mForceLowReasoningNextStep = false;
    mForceOffReasoningNextStep = false;
    mBatchFileReadsExecuted = 0;
    mTurnFileReadsExecuted = 0;
    mBatchBulkGuardNotified = false;
    mOverflowRetryPending = false;
    mKbUpdatedThisTurn = false;
    mHadSubstantiveProjectReadThisTurn = false;
    mLastTurnProjectId = detectedProjId > 0 ? detectedProjId : mCurrentSessionProjectId;
    mLastTurnUserText = text;
    mTurnFinalImages.clear();
    mTurnFinalFiles.clear();
    mCurrentTurnStagedActionIds.clear();
    // Persist session asynchronously on AiDbWorker so clicking "Send" and the spinner never stall!
    scheduleSessionSave(60);
    setBusy(true);
    if (needAsyncKbLoad && detectedProjId > 0) {
        const quint64 token = ++mActiveToolRunToken;
        const int userMsgIdx = mMessages.size() - 1;
        QPointer<AiChatSessionPane> guard(this);
        setBusyPhase(tr("Подготовка контекста проекта…"));
        AiSessionStore::loadProjectKnowledgeAsync(detectedProjId,
            [guard, token, detectedProjId, userMsgIdx, asyncKbZeroHopHeader](const AiProjectKnowledgeRecord &kb) {
                if (!guard || !guard->mBusy || token != guard->mActiveToolRunToken) return;
                QString prefix = asyncKbZeroHopHeader;
                if (kb.exists && !kb.contentMd.trimmed().isEmpty()) {
                    prefix += QStringLiteral(
                        "[Общая база знаний проекта #%1 (v%2, обновил: %3) — учитывай эти уже известные факты и особенности проекта. "
                        "Если в ходе работы появятся НОВЫЕ важные долгоживущие факты о проекте (без дублирования уже записанного и без мелкого шума), "
                        "в конце анализа дополни её через update_project_knowledge:\n%4]\n\n")
                        .arg(detectedProjId)
                        .arg(kb.versionNum)
                        .arg(kb.updatedBy, kb.contentMd.left(8000));
                } else {
                    prefix += QStringLiteral(
                        "[Примечание: общая база знаний проекта #%1 (PROJECT.md) пока не заполнена. "
                        "Если в ходе анализа проекта или ключевых документов ты соберёшь важные долгоживущие факты об объекте "
                        "(параметры, принятые шифры, требования заказчика/ТУ, системные риски), в конце работы зафиксируй краткую выжимку "
                        "(5–20 строк, только важное) через update_project_knowledge(project_id=%1).]\n\n")
                        .arg(detectedProjId);
                }
                if (userMsgIdx >= 0 && userMsgIdx < guard->mMessages.size()) {
                    QJsonObject msg = guard->mMessages[userMsgIdx].toObject();
                    if (msg.value("content").isString()) {
                        msg.insert("content", prefix + msg.value("content").toString());
                    } else if (msg.value("content").isArray()) {
                        QJsonArray parts = msg.value("content").toArray();
                        if (!parts.isEmpty() && parts[0].toObject().value("type").toString() == QLatin1String("text")) {
                            QJsonObject p0 = parts[0].toObject();
                            p0.insert("text", prefix + p0.value("text").toString());
                            parts[0] = p0;
                            msg.insert("content", parts);
                        }
                    }
                    guard->mMessages[userMsgIdx] = msg;
                }
                guard->sendChatCompletionRequest();
            });
        return;
    }
    sendChatCompletionRequest();
}

QString AiChatSessionPane::sessionTitle() const
{
    if (!mCurrentSessionTitle.trimmed().isEmpty()) {
        return mCurrentSessionTitle.trimmed();
    }
    return tr("Новая сессия");
}

bool AiChatSessionPane::isWaitingUserChoice() const
{
    return mChoicesBar && mChoicesBar->isVisible() && !mCurrentChoices.isEmpty();
}

bool AiChatSessionPane::hasUserMessages() const
{
    for (const auto &e : mTranscript) {
        if (e.kind == AiTranscriptEntry::Kind::Message && e.isUser) {
            return true;
        }
    }
    return false;
}

AiSessionListItemData AiChatSessionPane::liveSummaryData(bool isActiveSelected) const
{
    AiSessionListItemData d;
    d.id = mCurrentSessionId;
    d.title = sessionTitle();
    d.projectId = mCurrentSessionProjectId;
    d.updatedAt = mCurrentSessionCreatedAt.isValid() ? mCurrentSessionCreatedAt : QDateTime::currentDateTime();
    int msgCnt = 0;
    for (const auto &e : mTranscript) {
        if (e.kind == AiTranscriptEntry::Kind::Message) ++msgCnt;
    }
    d.messageCount = msgCnt;
    d.isActiveSelected = isActiveSelected;
    d.isRunning = isBusy();
    d.stagedCount = mStagedActions.size();
    d.isWaitingPlan = !d.isRunning && (d.stagedCount > 0);
    d.isWaitingChoice = !d.isRunning && isWaitingUserChoice();
    d.hasUnread = mHasUnreadUpdate && !isActiveSelected;
    d.hasError = mHasLastError && !d.isRunning;

    if (mApplyingPlan) {
        d.liveSubtitle = tr("Сохраняю план (%1/%2)...").arg(mPlanApplyDone).arg(mPlanApplyTotal);
    } else if (mBusy) {
        const qint64 secs = mBusyElapsed.isValid() ? (mBusyElapsed.elapsed() / 1000) : 0;
        const QString elapsed = secs >= 60
            ? tr("%1м %2с").arg(secs / 60).arg(secs % 60)
            : tr("%1с").arg(secs);
        const QString phase = mBusyPhase.isEmpty() ? tr("Выполняется") : mBusyPhase;
        d.liveSubtitle = QStringLiteral("%1 · %2").arg(phase, elapsed);
    } else if (d.stagedCount > 0) {
        d.liveSubtitle = tr("План: %1 %2")
                             .arg(d.stagedCount)
                             .arg(d.stagedCount == 1 ? tr("действие") : (d.stagedCount < 5 ? tr("действия") : tr("действий")));
    } else if (d.isWaitingChoice) {
        d.liveSubtitle = tr("Ожидает вашего выбора");
    } else if (d.hasUnread) {
        d.liveSubtitle = tr("Готов новый ответ");
    } else if (d.hasError) {
        d.liveSubtitle = tr("Завершена с ошибкой");
    }
    return d;
}

void AiChatSessionPane::setActiveInView(bool active)
{
    mIsActiveInView = active;
    if (active && mHasUnreadUpdate) {
        mHasUnreadUpdate = false;
        emit statusChanged(mCurrentSessionId);
    }
}

void AiChatSessionPane::renameSessionTitle(const QString &newTitle)
{
    const QString cleaned = newTitle.trimmed();
    if (cleaned.isEmpty() || cleaned == mCurrentSessionTitle) return;
    mCurrentSessionTitle = cleaned;
    if (hasUserMessages()) {
        saveCurrentSession();
    }
    emit statusChanged(mCurrentSessionId);
}

void AiChatSessionPane::stopExecution()
{
    onStopClicked();
}

void AiChatSessionPane::saveSessionNow()
{
    if (mDeferredSaveTimer && mDeferredSaveTimer->isActive()) {
        mDeferredSaveTimer->stop();
    }
    saveCurrentSession(true);
}

void AiChatSessionPane::scheduleSessionSave(int delayMs)
{
    mSessionDirty = true;
    if (!mDeferredSaveTimer) {
        saveCurrentSession(false);
        return;
    }
    mDeferredSaveTimer->start(qMax(10, delayMs));
}

void AiChatSessionPane::applySharedSettings(const AiSettingsData &shared,
                                            bool hasCustomSystemPrompt,
                                            bool syncProfileToGlobal)
{
    mProfiles = shared.profiles;
    if (mProfiles.isEmpty()) {
        mActiveProfileIndex = -1;
        mActiveProfileId.clear();
    } else if (syncProfileToGlobal) {
        mActiveProfileIndex = qBound(0, shared.activeProfileIndex, mProfiles.size() - 1);
        mActiveProfileId = mProfiles[mActiveProfileIndex].id;
    } else {
        int foundIdx = -1;
        for (int i = 0; i < mProfiles.size(); ++i) {
            if (mProfiles[i].id == mActiveProfileId) { foundIdx = i; break; }
        }
        if (foundIdx >= 0) {
            mActiveProfileIndex = foundIdx;
        } else {
            mActiveProfileIndex = qBound(0, shared.activeProfileIndex, mProfiles.size() - 1);
            mActiveProfileId = mProfiles[mActiveProfileIndex].id;
        }
    }
    mHelperProfileIndex = shared.helperProfileIndex;
    const bool fontChanged = (mChatFontPointSize != qBound(7, shared.chatFontPointSize, 18));
    mChatFontPointSize = qBound(7, shared.chatFontPointSize, 18);
    mMaxAgentSteps = qBound(0, shared.maxAgentSteps, 250);
    mAutoUpdateProjectKnowledge = shared.autoUpdateProjectKnowledge;
    mEnableStreaming = shared.enableStreaming;
    mEnablePromptCaching = shared.enablePromptCaching;
    mReasoningEffort = shared.reasoningEffort;
    mToolScope = shared.toolScope;
    mEconomyMode = shared.economyMode;
    mShowQualityFeedbackBar = shared.showQualityFeedbackBar;
    if (mQualityObserver) {
        mQualityObserver->setUserPromptVisible(mShowQualityFeedbackBar);
    }
    mReasoningFallbackPending = false;
    mPrivacyConfig = AiPrivacyShield::effectiveConfig(shared.privacy);
    if (AiPrivacyShield::isLocalPilotProfile()) {
        mExecutionMode = AiExecutionMode::PlanStaging;
        if (mModeCombo) {
            const QSignalBlocker blk(mModeCombo);
            mModeCombo->setCurrentIndex(static_cast<int>(mExecutionMode));
        }
    }
    mSystemPrompt = shared.systemPrompt;
    mHasCustomSystemPrompt = hasCustomSystemPrompt;

    refreshProfileComboLabels();
    if (mScopeCombo) {
        const QSignalBlocker blk(mScopeCombo);
        int sIdx = mScopeCombo->findData(static_cast<int>(mToolScope));
        if (sIdx < 0) sIdx = 0;
        mScopeCombo->setCurrentIndex(sIdx);
    }
    if (mReasoningCombo) {
        const QSignalBlocker blk(mReasoningCombo);
        mReasoningCombo->setCurrentIndex(qBound(0, static_cast<int>(mReasoningEffort), mReasoningCombo->count() - 1));
    }
    if (mEconomyBtn) {
        const QSignalBlocker blk(mEconomyBtn);
        mEconomyBtn->setChecked(mEconomyMode);
    }
    if (mActiveProfileIndex >= 0 && mActiveProfileIndex < mProfiles.size()) {
        applyCorporateProfileUsageDefaults(mProfiles.at(mActiveProfileIndex), false);
    } else {
        applyCorporateProfileUsageDefaults(AiProviderProfile{}, false);
    }
    if (!mMessages.isEmpty() && mMessages[0].toObject().value("role").toString() == QLatin1String("system")) {
        mMessages[0] = QJsonObject{{"role", "system"}, {"content", effectiveSystemPrompt()}};
        mLastPromptTokens = 0;
        mMsgCountAtLastPrompt = 0;
    }
    updateAttachmentsBar();
    if (mWelcomeCardsVisible && !mTranscript.isEmpty()) {
        mTranscript.first().rawText = welcomeNoteHtml();
        rerenderTranscript();
    }
    if (fontChanged) {
        applyThemeAndFont();
    } else {
        updatePrivacyBadge();
        updateIdleStatusLabel();
    }
}

void AiChatSessionPane::focusInput()
{
    if (mInputEdit) mInputEdit->setFocus();
}

bool AiChatSessionPane::hasUnsentDraft() const
{
    return !unsentDraft().isEmpty();
}

QString AiChatSessionPane::unsentDraft() const
{
    return mInputEdit ? mInputEdit->toPlainText().trimmed() : QString();
}

QString AiChatSessionPane::lastAssistantPreviewText() const
{
    for (int i = mTranscript.size() - 1; i >= 0; --i) {
        const auto &e = mTranscript.at(i);
        if (e.kind == AiTranscriptEntry::Kind::Message && !e.isUser && !e.rawText.trimmed().isEmpty()) {
            QString s = e.rawText.simplified();
            if (s.size() > 200) s = s.left(197).trimmed() + QStringLiteral("…");
            return s;
        }
        if (e.kind == AiTranscriptEntry::Kind::SystemNote && e.isError && !e.rawText.trimmed().isEmpty()) {
            QString s = e.rawText;
            s.remove(QRegularExpression(QStringLiteral("<[^>]*>")));
            s = s.simplified();
            if (s.size() > 200) s = s.left(197).trimmed() + QStringLiteral("…");
            return s;
        }
    }
    return QString();
}

bool AiChatSessionPane::launchScheduledPrompt(const QString &scheduleId,
                                              const QString &scheduleTitle,
                                              const QString &cronHuman,
                                              const QString &prompt,
                                              int projectId)
{
    const QString cleanedPrompt = prompt.trimmed();
    if (isBusy() || cleanedPrompt.isEmpty()) {
        emit scheduledRunFinished(scheduleId,
                                  mCurrentSessionId,
                                  false,
                                  isBusy() ? tr("Сессия уже занята другим выполнением") : tr("Пустой текст задания"));
        return false;
    }

    // Never stall unattended scheduled runs with a blocking modal QMessageBox in AskBeforeWrite mode.
    if (mExecutionMode == AiExecutionMode::AskBeforeWrite) {
        mExecutionMode = AiExecutionMode::PlanStaging;
        if (mModeCombo) {
            const QSignalBlocker blk(mModeCombo);
            mModeCombo->setCurrentIndex(static_cast<int>(AiExecutionMode::PlanStaging));
        }
    }

    if (projectId > 0) {
        mCurrentSessionProjectId = projectId;
    }
    if (!scheduleTitle.trimmed().isEmpty() && !hasUserMessages()) {
        mCurrentSessionTitle = scheduleTitle.trimmed();
    }

    appendSystemNote(tr("⏰ Автоматический запуск по расписанию «<b>%1</b>» (%2)")
                         .arg(scheduleTitle.trimmed().toHtmlEscaped(),
                              cronHuman.trimmed().toHtmlEscaped()));

    mActiveScheduleRunId = scheduleId;

    const QString savedDraft = mInputEdit ? mInputEdit->toPlainText() : QString();
    if (mInputEdit) {
        mInputEdit->setPlainText(cleanedPrompt);
    }
    onSendClicked();
    if (mInputEdit && !savedDraft.isEmpty()) {
        mInputEdit->setPlainText(savedDraft);
    }

    // If onSendClicked() returned synchronously without becoming busy (e.g. DLP/config block), close the run cleanly.
    if (!mBusy && !mActiveScheduleRunId.isEmpty()) {
        const QString schedId = mActiveScheduleRunId;
        mActiveScheduleRunId.clear();
        emit scheduledRunFinished(schedId, mCurrentSessionId, !mHasLastError, lastAssistantPreviewText());
    }
    return true;
}
