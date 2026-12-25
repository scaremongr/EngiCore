#include "AiChatSessionPane.h"
#include "AiDialogTheme.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiSpecialistDelegator.h"
#include "AiAgentService.h"
#include "AiAgentTelemetryBar.h"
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
#include "security/AiOutboundEgressGate.h"
#include "security/AiSecurityAuditCenter.h"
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
#include <cmath>

// ── QUOTA01: stateful CLI session fingerprints ─────────────────────────────
namespace {
QString quotaCliSha256(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString quotaCliProfileFingerprint(const AiProviderProfile &p)
{
    const QJsonObject o{
        {QStringLiteral("provider"), static_cast<int>(p.provider)},
        {QStringLiteral("model"), p.model},
        {QStringLiteral("baseUrl"), p.baseUrl},
        {QStringLiteral("extraParam"), p.extraParam}
    };
    return quotaCliSha256(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QString quotaCliMessagesPrefixHash(const QJsonArray &msgs, int count)
{
    QJsonArray prefix;
    const int n = qBound(0, count, msgs.size());
    for (int i = 0; i < n; ++i) {
        prefix.append(msgs.at(i));
    }
    return quotaCliSha256(QJsonDocument(prefix).toJson(QJsonDocument::Compact));
}
} // namespace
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

/// Live IAiModelTransport bridge for Core AiAgentRunner preserving APP01 egress gate,
/// DLP masking/unmasking, QUOTA01 stateful CLI-resume, token telemetry, and AiSecurityAuditCenter logging.
class AiProtectedChatTransport final : public IAiModelTransport
{
public:
    explicit AiProtectedChatTransport(AiChatSessionPane *pane, bool allowStatefulCliResume = true)
        : mPane(pane)
        , mAllowStatefulCliResume(allowStatefulCliResume)
    {}

    bool isOffline() const override { return false; }

    void sendRequest(const AiModelRequest &req,
                     StreamTextFn onStreamDelta,
                     FinishedFn onFinished) override
    {
        if (!mPane || !mPane->mLlmClient) {
            AiLlmResponse errResp;
            errResp.ok = false;
            errResp.error = QStringLiteral("AiLlmClient не подключён к AiProtectedChatTransport.");
            if (onFinished) onFinished(QString(), errResp);
            return;
        }

        AiChatOptions opts = req.options;
        QJsonArray outboundMsgs;
        bool usedMask = false;
        if (!mPane->prepareProtectedOutbound(QStringLiteral("chat"),
                                             req.profile,
                                             req.messages,
                                             req.turnIndex,
                                             outboundMsgs,
                                             opts,
                                             &usedMask,
                                             /*showBlockInChat=*/true)) {
            AiLlmResponse blockedResp;
            blockedResp.ok = false;
            blockedResp.error = QStringLiteral("Исходящий запрос отклонён политикой безопасности.");
            if (onFinished) onFinished(QStringLiteral("blocked_") + req.requestId, blockedResp);
            return;
        }

        const bool useStatefulCli =
            mAllowStatefulCliResume &&
            !req.requestId.startsWith(QLatin1String("spec_")) &&
            AiCliSubscriptionBackend::isCliProvider(req.profile.provider);
        bool localPendingStateful = false;
        bool localPendingResume = false;
        int localPendingMsgCount = 0;
        QString localPendingProfileFp;
        QHash<QString, QString> localPendingToolHashes;
        QString localPendingPrefixHash;

        // QUOTA01: resume only when provider+model+baseUrl+extraParam, the tool catalog, and the
        // already-synced message prefix all match. Otherwise cold-start and capture a fresh session id.
        if (useStatefulCli) {
            const QString profileFp = quotaCliProfileFingerprint(req.profile);
            const int total = outboundMsgs.size();
            const bool sameProfile = profileFp == mPane->mCliSessionProfileFingerprint;
            QJsonArray addedTools;
            QHash<QString, QString> currentToolHashes;
            const bool toolsCompatible = AiCliSubscriptionBackend::computeAddedToolsForResume(
                mPane->mCliSessionSyncedToolHashes, req.tools, &addedTools, &currentToolHashes);
            const bool prefixOk =
                !mPane->mCliSessionId.isEmpty() &&
                mPane->mCliSessionLastSyncedMessageCount >= 0 &&
                mPane->mCliSessionLastSyncedMessageCount < total &&
                mPane->mCliSessionHashPrefixCount >= 0 &&
                mPane->mCliSessionHashPrefixCount <= mPane->mCliSessionLastSyncedMessageCount &&
                quotaCliMessagesPrefixHash(outboundMsgs, mPane->mCliSessionHashPrefixCount) == mPane->mCliSessionPrefixHash;
            const bool stateUsable = !mPane->mCliSessionId.isEmpty() && sameProfile && toolsCompatible && prefixOk;
            if (!stateUsable) {
                mPane->resetCliSessionState();
                addedTools = QJsonArray();
            }
            opts.cliStatefulSession = true;
            if (stateUsable) {
                opts.cliResumeSessionId = mPane->mCliSessionId;
                opts.cliSentMessageCount = mPane->mCliSessionLastSyncedMessageCount;
                QJsonArray delta;
                for (int i = mPane->mCliSessionLastSyncedMessageCount; i < total; ++i) {
                    delta.append(outboundMsgs.at(i));
                }
                opts.cliDeltaMessages = delta;
                opts.cliAddedTools = addedTools;
            }
            localPendingStateful = true;
            localPendingResume = stateUsable;
            localPendingMsgCount = total;
            localPendingProfileFp = profileFp;
            localPendingToolHashes = currentToolHashes;
            localPendingPrefixHash = quotaCliMessagesPrefixHash(outboundMsgs, total);
            mPane->mCliPendingStateful = true;
            mPane->mCliPendingResume = stateUsable;
            mPane->mCliPendingMessageCount = total;
            mPane->mCliPendingProfileFingerprint = profileFp;
            mPane->mCliPendingSyncedToolHashes = currentToolHashes;
            mPane->mCliPendingPrefixHash = localPendingPrefixHash;
        } else if (mAllowStatefulCliResume && !req.requestId.startsWith(QLatin1String("spec_"))) {
            mPane->resetCliSessionState();
        }

        mPane->mCoreRunnerOwnsLiveClient = true;
        mPane->mCurrentRequestMasked = usedMask;

        QPointer<AiChatSessionPane> paneGuard(mPane);
        QMetaObject::Connection deltaConn;
        if (onStreamDelta) {
            deltaConn = QObject::connect(
                mPane->mLlmClient, &AiLlmClient::streamDelta, mPane.data(),
                [paneGuard, onStreamDelta](const QString &chunk) {
                    if (!paneGuard || !paneGuard->mCoreRunnerOwnsLiveClient) return;
                    onStreamDelta(chunk);
                });
        }
        QMetaObject::Connection reasonConn;
        if (req.onReasoningDelta) {
            reasonConn = QObject::connect(
                mPane->mLlmClient, &AiLlmClient::streamReasoningDelta, mPane.data(),
                [paneGuard, cb = req.onReasoningDelta](const QString &chunk) {
                    if (!paneGuard || !paneGuard->mCoreRunnerOwnsLiveClient) return;
                    cb(chunk);
                });
        }
        QMetaObject::Connection toolStartConn;
        if (req.onToolCallStarted) {
            toolStartConn = QObject::connect(
                mPane->mLlmClient, &AiLlmClient::streamToolCallStarted, mPane.data(),
                [paneGuard, cb = req.onToolCallStarted](const QString &toolName) {
                    if (!paneGuard || !paneGuard->mCoreRunnerOwnsLiveClient) return;
                    cb(toolName);
                });
        }

        const AiProviderProfile profCopy = req.profile;
        const bool allowCliCommit = mAllowStatefulCliResume && !req.requestId.startsWith(QLatin1String("spec_"));
        auto finishConn = std::make_shared<QMetaObject::Connection>();
        auto activeState = std::make_shared<ActiveRequest>();
        activeState->requestId = req.requestId;
        activeState->onFinished = onFinished;
        activeState->deltaConn = deltaConn;
        activeState->reasonConn = reasonConn;
        activeState->toolStartConn = toolStartConn;
        mActiveReq = activeState;

        *finishConn = QObject::connect(
            mPane->mLlmClient, &AiLlmClient::chatFinished, mPane.data(),
            [this, activeState, paneGuard, finishConn, deltaConn, reasonConn, toolStartConn, onFinished, usedMask,
             reqId = req.requestId, profCopy, allowCliCommit,
             localPendingStateful, localPendingResume, localPendingMsgCount,
             localPendingProfileFp, localPendingToolHashes, localPendingPrefixHash](const AiLlmResponse &resp) {
                QObject::disconnect(deltaConn);
                QObject::disconnect(reasonConn);
                QObject::disconnect(toolStartConn);
                QObject::disconnect(*finishConn);
                if (activeState->completed) {
                    return;
                }
                activeState->completed = true;
                if (mActiveReq == activeState) {
                    mActiveReq.reset();
                }
                AiLlmResponse effective = resp;
                if (paneGuard) {
                    paneGuard->mCoreRunnerOwnsLiveClient = false;
                    const bool isResumedCliTurn =
                        localPendingStateful && localPendingResume && !resp.cliUsedResumeFallback;
                    const AiTokenUsage effectiveUsage = AiCliSubscriptionBackend::normalizeTurnUsage(
                        profCopy.provider,
                        isResumedCliTurn,
                        resp.usage,
                        paneGuard->mCliSessionCumulativePromptTokens,
                        paneGuard->mCliSessionCumulativeCachedTokens,
                        paneGuard->mLastPromptTokens);
                    effective.usage = effectiveUsage;
                    if (effectiveUsage.promptTokens > 0 || effectiveUsage.completionTokens > 0) {
                        if (effectiveUsage.promptTokens > 0) {
                            paneGuard->mLastPromptTokens = effectiveUsage.promptTokens;
                            paneGuard->mMsgCountAtLastPrompt = qMax(paneGuard->mMessages.size(), localPendingMsgCount);
                        }
                        paneGuard->mSessionPromptTokens += effectiveUsage.promptTokens;
                        paneGuard->mSessionCompletionTokens += effectiveUsage.completionTokens;
                        paneGuard->mSessionCachedTokens += effectiveUsage.cachedTokens;
                        if (effectiveUsage.costUsd >= 0.0) {
                            paneGuard->mSessionCostUsd += effectiveUsage.costUsd;
                            paneGuard->mHasCostInfo = true;
                        }
                        QJsonArray pidArr;
                        for (int pid : paneGuard->collectInvolvedProjectIds()) {
                            if (pid > 0) pidArr.append(pid);
                        }
                        AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
                            {QStringLiteral("event_type"), QStringLiteral("llm_usage")},
                            {QStringLiteral("purpose"), QStringLiteral("chat_usage")},
                            {QStringLiteral("decision_code"), QStringLiteral("response_completed")},
                            {QStringLiteral("tier"), AiPrivacyShield::tierCode(AiPrivacyShield::classifyProviderTier(profCopy))},
                            {QStringLiteral("provider"), profCopy.id},
                            {QStringLiteral("host"), QUrl::fromUserInput(profCopy.baseUrl.trimmed()).host()},
                            {QStringLiteral("model"), profCopy.model},
                            {QStringLiteral("project_ids"), pidArr},
                            {QStringLiteral("prompt_tokens"), effectiveUsage.promptTokens},
                            {QStringLiteral("completion_tokens"), effectiveUsage.completionTokens},
                            {QStringLiteral("blocked"), false}
                        });
                    }

                    // QUOTA01: commit or invalidate stateful CLI session mirror
                    if (allowCliCommit && localPendingStateful) {
                        if (!resp.ok) {
                            paneGuard->resetCliSessionState();
                        } else {
                            if (!resp.cliSessionId.trimmed().isEmpty()) {
                                paneGuard->mCliSessionId = resp.cliSessionId.trimmed();
                            } else if (localPendingResume && !resp.cliUsedResumeFallback) {
                                // Remote CLI did not echo the id: keep the known session id for the next resume.
                            } else {
                                paneGuard->mCliSessionId.clear();
                            }
                            if (paneGuard->mCliSessionId.isEmpty()) {
                                paneGuard->resetCliSessionState();
                            } else {
                                paneGuard->mCliSessionProfileFingerprint = localPendingProfileFp;
                                paneGuard->mCliSessionSyncedToolHashes = localPendingToolHashes;
                                paneGuard->mCliSessionLastSyncedMessageCount = localPendingMsgCount + 1;
                                paneGuard->mCliSessionHashPrefixCount = localPendingMsgCount;
                                paneGuard->mCliSessionPrefixHash = localPendingPrefixHash;
                                paneGuard->mCliPendingStateful = false;
                                paneGuard->mCliPendingResume = false;
                                paneGuard->mCliPendingMessageCount = 0;
                                paneGuard->mCliPendingProfileFingerprint.clear();
                                paneGuard->mCliPendingSyncedToolHashes.clear();
                                paneGuard->mCliPendingPrefixHash.clear();
                            }
                        }
                    }

                    effective = paneGuard->unmaskResponseIfNeeded(effective, usedMask);
                }
                const QString rid = QStringLiteral("live_") + (reqId.isEmpty()
                    ? QUuid::createUuid().toString(QUuid::Id128).left(12)
                    : reqId);
                if (onFinished) onFinished(rid, effective);
            });
        activeState->finishConn = *finishConn;

        mPane->mLlmClient->sendChat(req.profile, outboundMsgs, req.tools, opts);
    }

    void cancel() override
    {
        auto active = mActiveReq;
        mActiveReq.reset();
        if (active) {
            QObject::disconnect(active->deltaConn);
            QObject::disconnect(active->reasonConn);
            QObject::disconnect(active->toolStartConn);
            QObject::disconnect(active->finishConn);
        }
        if (mPane) {
            mPane->mCoreRunnerOwnsLiveClient = false;
            if (mPane->mLlmClient) {
                mPane->mLlmClient->abort();
            }
        }
        // AiLlmClient::abort() increments mRequestGen and suppresses chatFinished, so notify
        // AiAgentRunner asynchronously so CoT-loop recovery / cancellation finishes cleanly.
        if (active && !active->completed && active->onFinished) {
            active->completed = true;
            FinishedFn cb = std::move(active->onFinished);
            const QString rid = QStringLiteral("cancelled_") + active->requestId;
            QPointer<AiChatSessionPane> paneGuard(mPane);
            QTimer::singleShot(0, paneGuard.data(), [cb = std::move(cb), rid]() {
                AiLlmResponse cancelResp;
                cancelResp.ok = false;
                cancelResp.error = QStringLiteral("cancelled");
                cb(rid, cancelResp);
            });
        }
    }

private:
    struct ActiveRequest {
        QString requestId;
        FinishedFn onFinished;
        QMetaObject::Connection deltaConn;
        QMetaObject::Connection reasonConn;
        QMetaObject::Connection toolStartConn;
        QMetaObject::Connection finishConn;
        bool completed = false;
    };

    QPointer<AiChatSessionPane> mPane;
    bool mAllowStatefulCliResume = true;
    std::shared_ptr<ActiveRequest> mActiveReq;
};

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
#endif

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

QString friendlyToolName(const QString &name)
{
    return AiTranscriptRenderer::friendlyToolName(name);
}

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

/// Fast approximate UTF-8 byte estimator for QJsonArray messages without triggering a full QJsonDocument::toJson() copy.
qint64 estimateMessagesJsonBytes(const QJsonArray &messages)
{
    qint64 total = 2;
    for (const QJsonValue &mv : messages) {
        const QJsonObject obj = mv.toObject();
        total += 48;
        const QJsonValue cv = obj.value(QLatin1String("content"));
        if (cv.isString()) {
            total += cv.toString().size() * 2; // conservative UTF-8 estimate for Russian/mixed text
        } else if (cv.isArray()) {
            for (const QJsonValue &pv : cv.toArray()) {
                const QJsonObject po = pv.toObject();
                total += po.value(QLatin1String("text")).toString().size() * 2;
                const QString url = po.value(QLatin1String("image_url")).toObject().value(QLatin1String("url")).toString();
                total += url.size();
            }
        }
        if (obj.contains(QLatin1String("tool_calls"))) {
            for (const QJsonValue &tcv : obj.value(QLatin1String("tool_calls")).toArray()) {
                const QJsonObject fn = tcv.toObject().value(QLatin1String("function")).toObject();
                total += 64 + fn.value(QLatin1String("name")).toString().size() +
                         fn.value(QLatin1String("arguments")).toString().size() * 2;
            }
        }
    }
    return total;
}

} // namespace

/// Zero-reflow single-line elided text strip.
/// Unlike QLabel::setText(), calling setText()/setTextColor()/setBold() NEVER calls updateGeometry()
/// or fires QEvent::LayoutRequest up into QDockWidget / QMainWindow during streaming or resizing!
class AiElidedStripLabel : public QWidget
{
public:
    explicit AiElidedStripLabel(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override
    {
        return QSize(120, minimumHeight() > 0 ? minimumHeight() : 18);
    }

    QSize minimumSizeHint() const override
    {
        return QSize(16, minimumHeight() > 0 ? minimumHeight() : 18);
    }

    QString text() const { return mText; }

    void setText(const QString &t)
    {
        if (mText == t) return;
        mText = t;
        update();
    }

    void clear()
    {
        if (mText.isEmpty()) return;
        mText.clear();
        update();
    }

    void setAlignment(Qt::Alignment a)
    {
        if (mAlign == a) return;
        mAlign = a;
        update();
    }

    void setElideMode(Qt::TextElideMode mode)
    {
        if (mElideMode == mode) return;
        mElideMode = mode;
        update();
    }

    void setTextStyle(const QColor &color, double fontPt, bool bold = false, bool italic = false)
    {
        if (mColor == color && qFuzzyCompare(mFontPt, fontPt) && mBold == bold && mItalic == italic) {
            return;
        }
        mColor = color;
        mFontPt = fontPt;
        mBold = bold;
        mItalic = italic;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (mText.isEmpty()) return;
        QPainter p(this);
        QFont f = font();
        if (mFontPt > 0.0) f.setPointSizeF(mFontPt);
        f.setBold(mBold);
        f.setItalic(mItalic);
        p.setFont(f);
        p.setPen(mColor);
        const QRect r = rect().adjusted(1, 0, -1, 0);
        if (r.width() <= 4) return;
        const QString elided = QFontMetrics(f).elidedText(mText, mElideMode, r.width());
        p.drawText(r, mAlign | Qt::TextSingleLine, elided);
    }

private:
    QString mText;
    Qt::Alignment mAlign = Qt::AlignLeft | Qt::AlignVCenter;
    Qt::TextElideMode mElideMode = Qt::ElideRight;
    QColor mColor = QColor(QStringLiteral("#64748b"));
    double mFontPt = 8.0;
    bool mBold = false;
    bool mItalic = false;
};

/// Lightweight 4px rounded indeterminate activity indicator painted with QPainter at ~30 FPS.
/// Runs its own lightweight CoarseTimer ONLY while visible (auto-pauses on hideEvent),
/// avoiding QProgressBar(0, 0)'s heavy 60 FPS QStyleAnimation + QSS overhead and zero layout reflows.
class AiSlimActivityProgress : public QWidget
{
public:
    explicit AiSlimActivityProgress(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFixedHeight(4);
        mAnimTimer = new QTimer(this);
        mAnimTimer->setTimerType(Qt::CoarseTimer);
        mAnimTimer->setInterval(33);
        connect(mAnimTimer, &QTimer::timeout, this, [this]() {
            mPhase = std::fmod(mPhase + 0.016, 1.0);
            update();
        });
    }

    void setDarkTheme(bool dark)
    {
        if (mDark == dark) return;
        mDark = dark;
        update();
    }

    void resetPhase()
    {
        mPhase = 0.0;
        if (isVisible()) {
            update();
        }
    }

protected:
    void showEvent(QShowEvent *ev) override
    {
        QWidget::showEvent(ev);
        if (mAnimTimer && !mAnimTimer->isActive()) {
            mAnimTimer->start();
        }
    }

    void hideEvent(QHideEvent *ev) override
    {
        if (mAnimTimer && mAnimTimer->isActive()) {
            mAnimTimer->stop();
        }
        QWidget::hideEvent(ev);
    }

    void paintEvent(QPaintEvent *) override
    {
        const QRectF r = QRectF(rect());
        if (r.width() < 8.0 || r.height() < 1.0) return;

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const qreal rad = r.height() * 0.5;
        const QColor trackCol = mDark ? QColor(QStringLiteral("#0f172a")) : QColor(QStringLiteral("#dbeafe"));
        const QColor chunkCol = mDark ? QColor(QStringLiteral("#3b82f6")) : QColor(QStringLiteral("#2563eb"));

        QPainterPath trackPath;
        trackPath.addRoundedRect(r, rad, rad);
        p.fillPath(trackPath, trackCol);

        // Smooth ping-pong cosine sweep
        const qreal t = 0.5 - 0.5 * std::cos(mPhase * 2.0 * 3.14159265358979323846);
        const qreal chunkW = qBound(28.0, r.width() * 0.28, 120.0);
        const qreal x = t * (r.width() - chunkW);

        p.setClipPath(trackPath);
        QPainterPath chunkPath;
        chunkPath.addRoundedRect(QRectF(x, r.top(), chunkW, r.height()), rad, rad);
        p.fillPath(chunkPath, chunkCol);
    }

private:
    QTimer *mAnimTimer = nullptr;
    bool mDark = false;
    double mPhase = 0.0;
};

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

QStringList AiChatSessionPane::extractLocalFilesFromMime(const QMimeData *mime)
{
    QStringList files;
    if (!mime || !mime->hasUrls()) return files;
    for (const QUrl &u : mime->urls()) {
        if (!u.isLocalFile()) continue;
        const QString p = u.toLocalFile();
        const QFileInfo fi(p);
        if (fi.exists() && fi.isFile()) {
            const QString norm = QDir::cleanPath(fi.absoluteFilePath());
            if (!files.contains(norm, Qt::CaseInsensitive)) {
                files.append(norm);
            }
        }
    }
    return files;
}

QStringList AiChatSessionPane::extractLocalFoldersFromMime(const QMimeData *mime)
{
    QStringList folders;
    if (!mime || !mime->hasUrls()) return folders;
    for (const QUrl &u : mime->urls()) {
        if (!u.isLocalFile()) continue;
        const QString p = u.toLocalFile();
        const QFileInfo fi(p);
        if (fi.exists() && fi.isDir()) {
            const QString norm = QDir::cleanPath(fi.absoluteFilePath());
            if (!folders.contains(norm, Qt::CaseInsensitive)) {
                folders.append(norm);
            }
        }
    }
    return folders;
}

void AiChatSessionPane::attachLocalPaths(const QStringList &paths)
{
    QStringList files, folders;
    for (const QString &p : paths) {
        const QFileInfo fi(p);
        if (!fi.exists()) continue;
        if (fi.isDir()) folders.append(fi.absoluteFilePath());
        else if (fi.isFile()) files.append(fi.absoluteFilePath());
    }
    if (!folders.isEmpty()) attachLocalFolders(folders);
    if (!files.isEmpty()) attachLocalFiles(files);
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
        mInputEdit->setStyleSheet(
            QStringLiteral("QPlainTextEdit { font-size: %1pt; color: %2; background: transparent; border: none; padding: 1px 2px; } ")
                .arg(mChatFontPointSize)
                .arg(inpFg) + scrollCss);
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

    if (mModeBar) {
        if (dark) {
            mModeBar->setStyleSheet(QStringLiteral(
                "QWidget#aiModeBar QComboBox QAbstractItemView { background-color: #161b22; color: #e2e8f0; border: 1px solid #3b82f6; selection-background-color: #1f3350; selection-color: #ffffff; outline: none; padding: 2px; }"
                "QWidget#aiModeBar QPushButton#aiEconomyBtn { min-width: 0px; padding: 0px 7px; font-size: 8pt; "
                "  background-color: #1a2029; color: #cbd5e1; border: 1px solid #30363d; border-radius: 4px; }"
                "QWidget#aiModeBar QPushButton#aiEconomyBtn:hover { background-color: #242c38; border-color: #4b5563; color: #f8fafc; }"
                "QWidget#aiModeBar QPushButton#aiEconomyBtn:checked { background-color: #14532d; color: #bbf7d0; border-color: #22c55e; font-weight: bold; }"
                "QWidget#aiModeBar QPushButton#aiProjectTeamBtn { min-width: 0px; padding: 0px 7px; font-size: 8pt; "
                "  background-color: #1a2029; color: #cbd5e1; border: 1px solid #30363d; border-radius: 4px; }"
                "QWidget#aiModeBar QPushButton#aiProjectTeamBtn:hover { background-color: #242c38; border-color: #60a5fa; color: #f8fafc; }"
                "QWidget#aiModeBar QPushButton#aiProjectTeamBtn:checked { background-color: #1e3a8a; color: #dbeafe; border-color: #3b82f6; font-weight: bold; }"));
        } else {
            mModeBar->setStyleSheet(QStringLiteral(
                "QWidget#aiModeBar QComboBox QAbstractItemView { background-color: #ffffff; color: #1e293b; border: 1px solid #94a3b8; selection-background-color: #e8f1fd; selection-color: #1d4ed8; outline: none; padding: 2px; }"
                "QWidget#aiModeBar QPushButton#aiEconomyBtn { min-width: 0px; padding: 0px 7px; font-size: 8pt; "
                "  background-color: #f8fafc; color: #475569; border: 1px solid #cbd5e1; border-radius: 4px; }"
                "QWidget#aiModeBar QPushButton#aiEconomyBtn:hover { background-color: #f1f5f9; border-color: #94a3b8; color: #0f172a; }"
                "QWidget#aiModeBar QPushButton#aiEconomyBtn:checked { background-color: #dcfce7; color: #166534; border-color: #16a34a; font-weight: bold; }"
                "QWidget#aiModeBar QPushButton#aiProjectTeamBtn { min-width: 0px; padding: 0px 7px; font-size: 8pt; "
                "  background-color: #f8fafc; color: #475569; border: 1px solid #cbd5e1; border-radius: 4px; }"
                "QWidget#aiModeBar QPushButton#aiProjectTeamBtn:hover { background-color: #eff6ff; border-color: #60a5fa; color: #1e3a8a; }"
                "QWidget#aiModeBar QPushButton#aiProjectTeamBtn:checked { background-color: #dbeafe; color: #1d4ed8; border-color: #2563eb; font-weight: bold; }"));
        }
    }

    if (mChoicesBar) {
        const int choiceFontPt = qMax(8, qMin(10, mChatFontPointSize));
        const int toggleFontPt = qMax(7, choiceFontPt - 1);
        if (dark) {
            mChoicesBar->setStyleSheet(QString(
                "QFrame#aiChoicesBar { background-color: #1b2836; border: 1px solid #3b82f6; border-radius: 6px; }"
                "QFrame#aiChoicesBar QLabel#aiChoicesTitle { border: none; background: transparent; color: #93c5fd; font-size: %1pt; font-weight: bold; padding: 0px; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle { min-width: 0px; min-height: 19px; max-height: 21px; padding: 0px 8px; "
                "  background-color: #243447; color: #cbd5e1; border: 1px solid #475569; border-radius: 4px; font-size: %2pt; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle:hover { background-color: #334155; color: #f8fafc; border-color: #60a5fa; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle:checked { background-color: #1d4ed8; color: #ffffff; border-color: #60a5fa; font-weight: bold; }"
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
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle { min-width: 0px; min-height: 19px; max-height: 21px; padding: 0px 8px; "
                "  background-color: #ffffff; color: #334155; border: 1px solid #93c5fd; border-radius: 4px; font-size: %2pt; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle:hover { background-color: #dbeafe; color: #1d4ed8; border-color: #2563eb; }"
                "QFrame#aiChoicesBar QPushButton#aiChoiceMultiToggle:checked { background-color: #2563eb; color: #ffffff; border-color: #1d4ed8; font-weight: bold; }"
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

    if (mDeliverablesBar) {
        if (dark) {
            mDeliverablesBar->setStyleSheet(QStringLiteral(
                "QFrame#aiDeliverablesBar { background-color: #0b2217; border: 1px solid #16a34a; border-radius: 6px; }"
                "QFrame#aiDeliverablesBar QLabel { color: #dcfce7; font-size: 8.5pt; border: none; background: transparent; }"
                "QFrame#aiDeliverablesBar QPushButton { min-height: 22px; max-height: 23px; padding: 0px 8px; border-radius: 4px; font-size: 8.2pt; "
                "  background-color: #143624; color: #dcfce7; border: 1px solid #22c55e; }"
                "QFrame#aiDeliverablesBar QPushButton:hover { background-color: #166534; color: #ffffff; }"
                "QFrame#aiDeliverablesBar QPushButton#aiDeliverablePrimaryBtn { background-color: #16a34a; color: #ffffff; font-weight: bold; border: 1px solid #22c55e; }"
                "QFrame#aiDeliverablesBar QPushButton#aiDeliverablePrimaryBtn:hover { background-color: #15803d; }"));
        } else {
            mDeliverablesBar->setStyleSheet(QStringLiteral(
                "QFrame#aiDeliverablesBar { background-color: #f0fdf4; border: 1px solid #16a34a; border-radius: 6px; }"
                "QFrame#aiDeliverablesBar QLabel { color: #14532d; font-size: 8.5pt; border: none; background: transparent; }"
                "QFrame#aiDeliverablesBar QPushButton { min-height: 22px; max-height: 23px; padding: 0px 8px; border-radius: 4px; font-size: 8.2pt; "
                "  background-color: #ffffff; color: #14532d; border: 1px solid #86efac; }"
                "QFrame#aiDeliverablesBar QPushButton:hover { background-color: #dcfce7; border-color: #16a34a; }"
                "QFrame#aiDeliverablesBar QPushButton#aiDeliverablePrimaryBtn { background-color: #16a34a; color: #ffffff; font-weight: bold; border: 1px solid #15803d; }"
                "QFrame#aiDeliverablesBar QPushButton#aiDeliverablePrimaryBtn:hover { background-color: #15803d; }"));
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
                "QFrame#aiStagingBar QPushButton#aiStagingApproveBtn:hover { background-color: #16a34a; }"));
            mStagingLabel->setStyleSheet("border: none; background: transparent; color: #fde68a; font-weight: bold; font-size: 8.5pt;");
        } else {
            mStagingBar->setStyleSheet(QStringLiteral(
                "QFrame#aiStagingBar { background-color: #fffbeb; border: 1px solid #f59e0b; border-radius: 6px; }"
                "QFrame#aiStagingBar QPushButton { min-height: 23px; max-height: 24px; padding: 0px 9px; border-radius: 5px; font-size: 8.5pt; "
                "  background-color: #ffffff; color: #78350f; border: 1px solid #fcd34d; }"
                "QFrame#aiStagingBar QPushButton:hover { background-color: #fef3c7; border-color: #f59e0b; }"
                "QFrame#aiStagingBar QPushButton#aiStagingApproveBtn { background-color: #16a34a; color: #ffffff; border: 1px solid #15803d; font-weight: bold; }"
                "QFrame#aiStagingBar QPushButton#aiStagingApproveBtn:hover { background-color: #15803d; }"));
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
                "QFrame#aiAttachBar { background-color: #1c2a38; border: 1px solid #3b82f6; border-radius: 6px; }"
                "QFrame#aiAttachBar QLabel { border: none; background: transparent; color: #bfdbfe; font-size: %1pt; padding: 0px; }"
                "QFrame#aiAttachBar QPushButton { font-size: %1pt; padding: 1px 7px; min-width: 0px; min-height: 19px; max-height: 21px; "
                "  background-color: #263b52; color: #e2e8f0; border: 1px solid #4b6b8f; border-radius: 4px; }"
                "QFrame#aiAttachBar QPushButton:hover { background-color: #314d6b; border-color: #60a5fa; color: #ffffff; }"
                "QFrame#aiAttachBar QFrame#aiAttachChip { background-color: #223347; border: 1px solid #3b5978; border-radius: 5px; }"
                "QFrame#aiAttachBar QFrame#aiAttachChip:hover { background-color: #294059; border-color: #60a5fa; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipMain { font-size: %1pt; padding: 0px 4px; min-width: 0px; "
                "  background: transparent; color: #e2e8f0; border: none; border-radius: 4px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipMain:hover { color: #ffffff; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipClose { font-size: 9.5pt; font-weight: bold; padding: 0px; "
                "  background: transparent; color: #94a3b8; border: none; border-radius: 3px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipClose:hover { background-color: #dc2626; color: #ffffff; }"
                "QFrame#aiAttachBar QToolButton#aiAttachMoreBtn { font-size: %1pt; padding: 1px 6px; min-width: 0px; min-height: 20px; max-height: 22px; "
                "  background-color: #233447; color: #93c5fd; border: 1px solid #3b82f6; border-radius: 5px; font-weight: bold; }"
                "QFrame#aiAttachBar QToolButton#aiAttachMoreBtn:hover { background-color: #2d4663; color: #ffffff; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"ok\"] { background-color: #143322; color: #86efac; border-color: #16a34a; font-weight: 600; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"warn\"] { background-color: #3b2810; color: #fcd34d; border-color: #d97706; font-weight: 600; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"err\"] { background-color: #3b171b; color: #fca5a5; border-color: #dc2626; font-weight: 600; }")
                .arg(barFontPt));
            mAttachLabel->setStyleSheet(QString("border: none; background: transparent; color: #bfdbfe; font-weight: bold; font-size: %1pt;").arg(barFontPt));
        } else {
            mAttachBar->setStyleSheet(QString(
                "QFrame#aiAttachBar { background-color: #eff6ff; border: 1px solid #93c5fd; border-radius: 6px; }"
                "QFrame#aiAttachBar QLabel { border: none; background: transparent; color: #1e40af; font-size: %1pt; padding: 0px; }"
                "QFrame#aiAttachBar QPushButton { font-size: %1pt; padding: 1px 7px; min-width: 0px; min-height: 19px; max-height: 21px; "
                "  background-color: #ffffff; color: #1d4ed8; border: 1px solid #93c5fd; border-radius: 4px; }"
                "QFrame#aiAttachBar QPushButton:hover { background-color: #dbeafe; border-color: #2563eb; }"
                "QFrame#aiAttachBar QFrame#aiAttachChip { background-color: #ffffff; border: 1px solid #93c5fd; border-radius: 5px; }"
                "QFrame#aiAttachBar QFrame#aiAttachChip:hover { background-color: #dbeafe; border-color: #2563eb; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipMain { font-size: %1pt; padding: 0px 4px; min-width: 0px; "
                "  background: transparent; color: #1e293b; border: none; border-radius: 4px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipMain:hover { color: #1d4ed8; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipClose { font-size: 9.5pt; font-weight: bold; padding: 0px; "
                "  background: transparent; color: #64748b; border: none; border-radius: 3px; }"
                "QFrame#aiAttachBar QToolButton#aiAttachChipClose:hover { background-color: #dc2626; color: #ffffff; }"
                "QFrame#aiAttachBar QToolButton#aiAttachMoreBtn { font-size: %1pt; padding: 1px 6px; min-width: 0px; min-height: 20px; max-height: 22px; "
                "  background-color: #ffffff; color: #1d4ed8; border: 1px solid #60a5fa; border-radius: 5px; font-weight: bold; }"
                "QFrame#aiAttachBar QToolButton#aiAttachMoreBtn:hover { background-color: #dbeafe; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"ok\"] { background-color: #dcfce7; color: #15803d; border-color: #4ade80; font-weight: 600; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"warn\"] { background-color: #fef3c7; color: #92400e; border-color: #f59e0b; font-weight: 600; }"
                "QFrame#aiAttachBar QPushButton#aiAttachTwinStatusBtn[twinState=\"err\"] { background-color: #fee2e2; color: #b91c1c; border-color: #ef4444; font-weight: 600; }")
                .arg(barFontPt));
            mAttachLabel->setStyleSheet(QString("border: none; background: transparent; color: #1e40af; font-weight: bold; font-size: %1pt;").arg(barFontPt));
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
    mChatView->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    connect(mChatView, &QTextBrowser::anchorClicked, this, &AiChatSessionPane::onAnchorClicked);
    root->addWidget(mChatView, 1);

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
    attachOuter->setContentsMargins(5, 3, 5, 3);
    attachOuter->setSpacing(2);

    auto *attachHeaderRow = new QHBoxLayout();
    attachHeaderRow->setSpacing(3);
    mAttachCollapseBtn = new QToolButton(mAttachBar);
    mAttachCollapseBtn->setObjectName(QStringLiteral("aiAttachCollapseBtn"));
    mAttachCollapseBtn->setAutoRaise(true);
    mAttachCollapseBtn->setCursor(Qt::PointingHandCursor);
    mAttachCollapseBtn->setFixedSize(20, 20);
    mAttachCollapseBtn->setText(QStringLiteral("▾"));
    mAttachCollapseBtn->setToolTip(tr("Свернуть или развернуть панель прикреплённых файлов и папок"));
    connect(mAttachCollapseBtn, &QToolButton::clicked, this, [this]() {
        setAttachBarCollapsed(!mAttachBarCollapsed);
    });
    mAttachLabel = new QLabel(tr("Прикреплённые документы:"), mAttachBar);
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

    mTwinProjectTeamBtn = new QPushButton(tr("👥 Проектная команда"), mAttachBar);
    mTwinProjectTeamBtn->setObjectName(QStringLiteral("aiAttachProjectTeamBtn"));
    mTwinProjectTeamBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mTwinProjectTeamBtn->setCursor(Qt::PointingHandCursor);
    mTwinProjectTeamBtn->setToolTip(tr("Запустить режим «Проектная команда» (ГИП + АР / КР / ЭОМ-ОВ-ВК / Нормоконтроль) поверх общего project_twin.json"));
    mTwinProjectTeamBtn->setVisible(false);
    connect(mTwinProjectTeamBtn, &QPushButton::clicked, this, [this]() { runProjectTeamSession(); });

    mAttachActionsBtn = new QPushButton(tr("⚡ Действия"), mAttachBar);
    mAttachActionsBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mAttachActionsBtn->setToolTip(tr("Пакетные инженерные операции над всеми прикреплёнными документами/файлами"));
    mAttachActionsMenu = new QMenu(mAttachActionsBtn);
    connect(mAttachActionsMenu, &QMenu::aboutToShow, this, &AiChatSessionPane::rebuildAttachActionsMenu);
    mAttachActionsBtn->setMenu(mAttachActionsMenu);
    mRegisterCorrBtn = new QPushButton(tr("В корресп."), mAttachBar);
    mRegisterCorrBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mRegisterCorrBtn->setToolTip(tr("Распознать прикреплённый скан/файл и создать запись в корреспонденции"));
    mRegisterCorrBtn->setVisible(false);
    mReviewDocsBtn = new QPushButton(tr("Ревью"), mAttachBar);
    mReviewDocsBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mReviewDocsBtn->setToolTip(tr("Запустить инженерное ревью прикреплённых документов и файлов"));
    auto *clearDocsBtn = new QPushButton(tr("Сброс"), mAttachBar);
    clearDocsBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    connect(mRegisterCorrBtn, &QPushButton::clicked, this, &AiChatSessionPane::onRegisterScanInCorrespondenceClicked);
    connect(mReviewDocsBtn, &QPushButton::clicked, this, &AiChatSessionPane::onReviewAttachedDocsClicked);
    connect(clearDocsBtn, &QPushButton::clicked, this, &AiChatSessionPane::onClearAttachedDocsClicked);
    attachHeaderRow->addWidget(mAttachCollapseBtn, 0);
    attachHeaderRow->addWidget(mAttachLabel, 1);
    attachHeaderRow->addWidget(clearDocsBtn, 0);
    attachOuter->addLayout(attachHeaderRow);

    mAttachBodyWidget = new QWidget(mAttachBar);
    mAttachBodyWidget->setObjectName(QStringLiteral("aiAttachBodyWidget"));
    auto *attachBodyLayout = new QVBoxLayout(mAttachBodyWidget);
    attachBodyLayout->setContentsMargins(0, 0, 0, 0);
    attachBodyLayout->setSpacing(3);

    auto *attachActionsRow = new QHBoxLayout();
    attachActionsRow->setContentsMargins(0, 0, 0, 0);
    attachActionsRow->setSpacing(4);
    attachActionsRow->addWidget(mAttachActionsBtn, 0);
    attachActionsRow->addWidget(mRegisterCorrBtn, 0);
    attachActionsRow->addWidget(mReviewDocsBtn, 0);
    attachActionsRow->addStretch(1);
    attachBodyLayout->addLayout(attachActionsRow);

    mAttachTwinRowWidget = new QWidget(mAttachBodyWidget);
    mAttachTwinRowWidget->setObjectName(QStringLiteral("aiAttachTwinRowWidget"));
    auto *attachTwinRow = new QHBoxLayout(mAttachTwinRowWidget);
    attachTwinRow->setContentsMargins(0, 0, 0, 0);
    attachTwinRow->setSpacing(4);
    attachTwinRow->addWidget(mTwinStatusBtn, 0);
    attachTwinRow->addWidget(mTwinCheckSyncBtn, 0);
    attachTwinRow->addWidget(mTwinProjectTeamBtn, 0);
    attachTwinRow->addStretch(1);
    mAttachTwinRowWidget->setVisible(false);
    attachBodyLayout->addWidget(mAttachTwinRowWidget);

    mAttachChipsLayout = new QGridLayout();
    mAttachChipsLayout->setContentsMargins(0, 0, 0, 0);
    mAttachChipsLayout->setHorizontalSpacing(4);
    mAttachChipsLayout->setVerticalSpacing(3);
    mAttachChipsLayout->setColumnStretch(0, 1);
    mAttachChipsLayout->setColumnStretch(1, 1);
    attachBodyLayout->addLayout(mAttachChipsLayout);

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
    mUndoTurnFilesBtn = new QPushButton(tr("↶ Откатить последние изменения файлов"), mUndoTurnBar);
    mUndoTurnFilesBtn->setObjectName(QStringLiteral("aiUndoTurnFilesBtn"));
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
    auto *choicesCloseBtn = new QPushButton(tr("×"), mChoicesBar);
    choicesCloseBtn->setObjectName("aiChoiceClose");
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
    mInputEdit->setFrameShape(QFrame::NoFrame);
    mInputEdit->setPlaceholderText(tr("Опишите задачу, вставьте скриншот (Ctrl+V) или перетащите файл/папку (Enter — отправить, Shift+Enter — новая строка)..."));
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

    mAttachFileBtn = new QPushButton(QStringLiteral("📎"), mComposerCard);
    mAttachFileBtn->setObjectName(QStringLiteral("aiAttachBtn"));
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
    mProfileCombo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mProfileCombo->setFixedHeight(kComposerBarH);
    refreshProfileComboLabels();
    connect(mProfileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiChatSessionPane::onProfileChanged);
    composerBottomRow->addWidget(mProfileCombo, 1);

    auto *modeCb = new AiCleanComboBox(true, mComposerCard);
    modeCb->setCompactMetrics(8.5, 7, 17, 5.0);
    mModeCombo = modeCb;
    mModeCombo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    mModeCombo->setFixedHeight(kComposerBarH);
    mModeCombo->addItem(tr("📝 План"));
    mModeCombo->addItem(tr("✋ Подтв."));
    mModeCombo->addItem(tr("⚡ Автономно"));
    mModeCombo->setCurrentIndex(static_cast<int>(mExecutionMode));
    modeCb->updateGeometry();
    {
        const auto id = AiHostRegistry::identity();
        mModeCombo->setToolTip(tr(
            "Режим выполнения действий (%1):\n"
            "• 📝 План (черновик): файлы DWG/Word/Excel создаются локально, а любые изменения и сохранения %2 копятся в очереди до вашего ручного ревью и утверждения.\n"
            "• ✋ Подтв.: спрашивать подтверждение перед каждым изменением.\n"
            "• ⚡ Автономно: сохранять изменения %2 сразу без вопросов.")
            .arg(id.storageLabelNom, id.storageLabelAcc));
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

    // ── Single Aligned Tuning & Telemetry Footer Row (all pills strictly 21px tall!) ──
    constexpr int kFooterPillH = 21;
    mModeBar = new QWidget(container);
    mModeBar->setObjectName(QStringLiteral("aiModeBar"));
    auto *footerRow = new QHBoxLayout(mModeBar);
    footerRow->setContentsMargins(1, 0, 1, 0);
    footerRow->setSpacing(4);

    auto *scopeCb = new AiCleanComboBox(true, mModeBar);
    scopeCb->setCompactMetrics(8.0, 6, 15, 4.0);
    mScopeCombo = scopeCb;
    mScopeCombo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    mScopeCombo->setFixedHeight(kFooterPillH);
    mScopeCombo->addItem(tr("🤖 Авто"), static_cast<int>(AiToolScope::Auto));
    mScopeCombo->addItem(tr("🧰 Все"), static_cast<int>(AiToolScope::All));
    {
        int sIdx = mScopeCombo->findData(static_cast<int>(mToolScope));
        if (sIdx < 0) sIdx = 0;
        mScopeCombo->setCurrentIndex(sIdx);
    }
    scopeCb->updateGeometry();
    mScopeCombo->setToolTip(tr(
        "Режим выбора инструментов для нейросети:\n\n"
        "• 🤖 Авто (рекомендуется) — умный подбор с динамической догрузкой групп:\n"
        "  — В начале диалога передаются ~22 базовых инструмента + нужная группа по вашим файлам и запросу (Word, Excel, DWG, МГЭ/PDF, ТИМ/BIM, ГИП, письма).\n"
        "  — Если в ходе разговора понадобится другой раздел (например, после ревью Word перейти к проверке чертежа DWG), ИИ сам догрузит нужную группу — функциональность не ограничивается.\n"
        "  — Экономит в 3–5× входных токенов и заметно повышает точность средних, российских (GigaChat/YandexGPT) и локальных моделей.\n\n"
        "• 🧰 Все — передавать сразу все ~115+ инструментов на каждом шаге:\n"
        "  — Без шагов догрузки групп; полезно для флагманских облачных моделей или нестандартных сквозных запросов сразу ко всем модулям.\n"
        "  — Расходует больше входных токенов на каждый шаг."));
    connect(mScopeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiChatSessionPane::onToolScopeChanged);
    footerRow->addWidget(mScopeCombo, 0, Qt::AlignVCenter);

    auto *reasCb = new AiCleanComboBox(true, mModeBar);
    reasCb->setCompactMetrics(8.0, 6, 15, 4.0);
    mReasoningCombo = reasCb;
    mReasoningCombo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    mReasoningCombo->setFixedHeight(kFooterPillH);
    mReasoningCombo->addItem(tr("🧠 Авто"), static_cast<int>(AiReasoningEffort::Auto));
    mReasoningCombo->addItem(tr("🧠 Выкл"), static_cast<int>(AiReasoningEffort::Off));
    mReasoningCombo->addItem(tr("🧠 Низк."), static_cast<int>(AiReasoningEffort::Low));
    mReasoningCombo->addItem(tr("🧠 Средн."), static_cast<int>(AiReasoningEffort::Medium));
    mReasoningCombo->addItem(tr("🧠 Высок."), static_cast<int>(AiReasoningEffort::High));
    mReasoningCombo->setCurrentIndex(qBound(0, static_cast<int>(mReasoningEffort), mReasoningCombo->count() - 1));
    reasCb->updateGeometry();
    mReasoningCombo->setToolTip(tr(
        "Глубина рассуждений (thinking / reasoning):\n"
        "• Авто — настройка сервера/модели по умолчанию\n"
        "• Выкл — быстрые и самые дешёвые ответы без длинных размышлений\n"
        "• Низкая (~1K ток.) / Средняя (~4K) / Высокая (~12K)\n"
        "Работает с DeepSeek, Qwen (Китай), Zhipu GLM, Kimi, GigaChat, YandexGPT, Ollama, vLLM и OpenRouter\n"
        "(при неподдержке конкретной моделью автоматически откатывается в «Авто»)."));
    connect(mReasoningCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiChatSessionPane::onReasoningEffortChanged);
    footerRow->addWidget(mReasoningCombo, 0, Qt::AlignVCenter);

    mEconomyBtn = new QPushButton(tr("⚡ Эконом"), mModeBar);
    mEconomyBtn->setObjectName(QStringLiteral("aiEconomyBtn"));
    mEconomyBtn->setCheckable(true);
    mEconomyBtn->setChecked(mEconomyMode);
    mEconomyBtn->setCursor(Qt::PointingHandCursor);
    mEconomyBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mEconomyBtn->setFixedHeight(kFooterPillH);
    mEconomyBtn->setToolTip(tr(
        "Режим экономии токенов (−65% входных токенов на каждый шаг):\n"
        "• Компактный системный гайд (~1.5K вместо ~16K токенов; подробности подгружаются по требованию)\n"
        "• Компактные схемы всех 94 инструментов и умеренный лимит вывода инструментов\n"
        "Особенно полезно для GigaChat, YandexGPT (32K), DeepSeek, Qwen, GLM, Kimi и локальной Ollama."));
    connect(mEconomyBtn, &QPushButton::toggled, this, &AiChatSessionPane::onEconomyModeToggled);
    footerRow->addWidget(mEconomyBtn, 0, Qt::AlignVCenter);

    mProjectTeamBtn = new QPushButton(tr("👥 Команда"), mModeBar);
    mProjectTeamBtn->setObjectName(QStringLiteral("aiProjectTeamBtn"));
    mProjectTeamBtn->setCheckable(true);
    mProjectTeamBtn->setChecked(mProjectTeamMode);
    mProjectTeamBtn->setCursor(Qt::PointingHandCursor);
    mProjectTeamBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mProjectTeamBtn->setFixedHeight(kFooterPillH);
    mProjectTeamBtn->setToolTip(tr(
        "Режим «Проектная команда» (ГИП-оркестратор поверх project_twin.json):\n"
        "• Декомпозирует задачу на изолированные субагенты дисциплин (АР, КР, ЭОМ/ОВ/ВК, Нормоконтролёр)\n"
        "• Каждый субагент работает строго в режиме ТОЛЬКО ЧТЕНИЕ в коротком контексте и возвращает структурированную сводку\n"
        "• ГИП собирает единый отчёт и список мероприятий к согласованию."));
    connect(mProjectTeamBtn, &QPushButton::toggled, this, &AiChatSessionPane::onProjectTeamModeToggled);
    footerRow->addWidget(mProjectTeamBtn, 0, Qt::AlignVCenter);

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
    root->addWidget(mModeBar);
}

void AiChatSessionPane::attachDocuments(const QList<QPair<int, QString>> &docs, bool startReview)
{
    int added = 0;
    for (const auto &d : docs) {
        if (d.first <= 0) continue;
        bool exists = false;
        for (const auto &existing : mAttachedDocs) {
            if (existing.plotId == d.first) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            mAttachedDocs.append(AiAttachedDoc{d.first, d.second.isEmpty() ? tr("Документ #%1").arg(d.first) : d.second});
            added++;
        }
    }
    if (added > 0) {
        mAttachBarCollapsed = false;
    }
    updateAttachmentsBar();

    if (added > 0 && !startReview) {
        appendSystemNote(tr("К контексту чата прикреплено документов: <b>%1</b> (всего: %2). "
                            "Можно задать вопрос по ним или нажать «Ревью».")
                             .arg(added)
                             .arg(mAttachedDocs.size()));
    }
    if (startReview && !mAttachedDocs.isEmpty()) {
        onReviewAttachedDocsClicked();
    }
}

void AiChatSessionPane::attachLocalFiles(const QStringList &filePaths)
{
    int added = 0;
    QStringList addedNames;
    for (const QString &rawPath : filePaths) {
        const QFileInfo fi(rawPath);
        if (!fi.exists() || !fi.isFile()) continue;
        const QString norm = QDir::cleanPath(fi.absoluteFilePath());
        if (!mAttachedLocalFiles.contains(norm, Qt::CaseInsensitive)) {
            mAttachedLocalFiles.append(norm);
            addedNames.append(fi.fileName().toHtmlEscaped());
            added++;
        }
    }
    if (added > 0) {
        mAttachBarCollapsed = false;
    }
    updateAttachmentsBar();
    raise();
    show();

    if (added > 0) {
        if (mBusy) {
            for (const QString &rawPath : filePaths) {
                const QFileInfo fi(rawPath);
                if (!fi.exists() || !fi.isFile()) continue;
                const QString norm = QDir::cleanPath(fi.absoluteFilePath());
                mPendingMidRunContextNotices.append(
                    QStringLiteral("Пользователь прикрепил локальный файл: %1").arg(QDir::toNativeSeparators(norm)));
            }
        }
        appendSystemNote(tr("Прикреплено локальных файлов: <b>%1</b> (%2). "
                            "Напишите задачу (например, «создай запись в корреспонденции по этому скану» или «проверь чертёж») "
                            "или нажмите кнопку «В корресп.» / «Ревью».")
                             .arg(added)
                             .arg(addedNames.join(", ")));
    }
}

void AiChatSessionPane::attachLocalFolders(const QStringList &folderPaths)
{
    int added = 0;
    QStringList addedDescs;
    for (const QString &rawPath : folderPaths) {
        const QFileInfo fi(rawPath);
        if (!fi.exists() || !fi.isDir()) continue;
        QString norm = fi.canonicalFilePath();
        if (norm.isEmpty()) norm = fi.absoluteFilePath();
        norm = QDir::cleanPath(norm);
        if (!mAttachedLocalFolders.contains(norm, Qt::CaseInsensitive)) {
            mAttachedLocalFolders.append(norm);
            const QJsonObject sum = AiAgentService::inspectAttachedFolderSummary(norm, 6);
            const int cnt = sum.value(QStringLiteral("total_files")).toInt(0);
            const bool capped = sum.value(QStringLiteral("scan_capped")).toBool(false);
            QString twinDesc;
            QString twinPath;
            bool twinInSync = false;
            QString twinStatus;
            QString twinErr;
            const QString twinBlock = buildAttachedFolderTwinDigestBlock(
                norm, 1600, &twinPath, &twinInSync, &twinStatus, nullptr, &twinErr);
            if (!twinBlock.isEmpty()) {
                mAttachedFolderTwinStatus.insert(norm, twinStatus);
                mAttachedFolderTwinInSync.insert(norm, twinInSync);
                if (!twinPath.isEmpty()) mAttachedFolderTwinPath.insert(norm, twinPath);
                twinDesc = QStringLiteral(" · 🧩 Project Twin: <b>%1</b>").arg(twinStatus.toHtmlEscaped());
            } else if (!twinErr.isEmpty()) {
                mAttachedFolderTwinStatus.insert(norm, tr("Ошибка чтения: %1").arg(twinErr));
                mAttachedFolderTwinInSync.insert(norm, false);
                if (!twinPath.isEmpty()) mAttachedFolderTwinPath.insert(norm, twinPath);
                twinDesc = QStringLiteral(" · ⚠️ Project Twin: ошибка чтения");
            } else {
                mAttachedFolderTwinStatus.remove(norm);
                mAttachedFolderTwinInSync.remove(norm);
                mAttachedFolderTwinPath.remove(norm);
            }
            addedDescs.append(QStringLiteral("<b>📁 %1</b> (%2%3 файлов)%4")
                                  .arg(fi.fileName().toHtmlEscaped())
                                  .arg(cnt)
                                  .arg(capped ? QStringLiteral("+") : QString(), twinDesc));
            added++;
        }
    }
    if (added > 0) {
        mAttachBarCollapsed = false;
    }
    updateAttachmentsBar();
    raise();
    show();

    if (added > 0) {
        mSessionDirty = true;
        if (mBusy) {
            for (const QString &rawPath : folderPaths) {
                const QFileInfo fi(rawPath);
                if (!fi.exists() || !fi.isDir()) continue;
                QString norm = fi.canonicalFilePath();
                if (norm.isEmpty()) norm = fi.absoluteFilePath();
                norm = QDir::cleanPath(norm);
                mPendingMidRunContextNotices.append(
                    QStringLiteral("Пользователь прикрепил локальную папку проекта: %1 — чтение (list_attached_folder) и сохранение результатов в неё теперь доступны.")
                        .arg(QDir::toNativeSeparators(norm)));
            }
        }
        appendSystemNote(tr("Прикреплено локальных папок: <b>%1</b> (%2). "
                            "ИИ-инженер получил безопасный доступ строго внутри указанной папки (чтение и сохранение результатов; в Режиме плана изменения сначала собираются на утверждение). "
                            "Напишите задачу (например, «переработай документы из папки и загрузи в проект …») или выберите действие в «⚡ Действия ▾».")
                             .arg(added)
                             .arg(addedDescs.join(QStringLiteral(", "))));
    }
}

void AiChatSessionPane::setAttachBarCollapsed(bool collapsed)
{
    mAttachBarCollapsed = collapsed;
    if (mAttachCollapseBtn) {
        mAttachCollapseBtn->setText(collapsed ? QStringLiteral("▸") : QStringLiteral("▾"));
        mAttachCollapseBtn->setToolTip(collapsed
                                           ? tr("Развернуть панель прикреплённых файлов и папок")
                                           : tr("Свернуть панель прикреплённых файлов и папок"));
    }
    if (mAttachBodyWidget) {
        mAttachBodyWidget->setVisible(!collapsed);
    }
    if (mAttachActionsBtn) {
        mAttachActionsBtn->setVisible(!collapsed);
    }
    if (mReviewDocsBtn) {
        mReviewDocsBtn->setVisible(!collapsed);
    }
    if (mRegisterCorrBtn) {
        mRegisterCorrBtn->setVisible(!collapsed && !mAttachedLocalFiles.isEmpty());
    }
    updateTwinStatusUi();
    if (mAttachLabel) {
        QStringList labelParts;
        if (!mAttachedDocs.isEmpty()) labelParts << tr("БД: %1").arg(mAttachedDocs.size());
        if (!mAttachedLocalFolders.isEmpty()) labelParts << tr("папок: %1").arg(mAttachedLocalFolders.size());
        if (!mAttachedLocalFiles.isEmpty()) labelParts << tr("файлов: %1").arg(mAttachedLocalFiles.size());
        const QString summary = labelParts.join(QStringLiteral(", "));
        if (collapsed && !summary.isEmpty()) {
            QString singleName;
            if (mAttachedLocalFolders.size() == 1 && mAttachedDocs.isEmpty() && mAttachedLocalFiles.isEmpty()) {
                singleName = QFileInfo(mAttachedLocalFolders.first()).fileName();
            } else if (mAttachedLocalFiles.size() == 1 && mAttachedDocs.isEmpty() && mAttachedLocalFolders.isEmpty()) {
                singleName = QFileInfo(mAttachedLocalFiles.first()).fileName();
            }
            mAttachLabel->setText(singleName.isEmpty()
                                      ? tr("Прикреплено (%1) — нажмите ▸ для просмотра").arg(summary)
                                      : tr("Прикреплено (%1: «%2») — нажмите ▸ для просмотра").arg(summary, singleName));
        } else if (labelParts.size() > 1) {
            mAttachLabel->setText(tr("Прикреплено (%1):").arg(summary));
        } else if (!mAttachedLocalFolders.isEmpty()) {
            mAttachLabel->setText(tr("Прикреплённые папки (%1):").arg(mAttachedLocalFolders.size()));
        } else if (!mAttachedLocalFiles.isEmpty()) {
            mAttachLabel->setText(tr("Прикреплённые файлы (%1):").arg(mAttachedLocalFiles.size()));
        } else {
            mAttachLabel->setText(tr("Прикреплённые документы (%1):").arg(mAttachedDocs.size()));
        }
    }
}

void AiChatSessionPane::updateAttachmentsBar()
{
    if (!mAttachBar || !mAttachChipsLayout) return;
    while (QLayoutItem *item = mAttachChipsLayout->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }

    const int totalCount = mAttachedDocs.size() + mAttachedLocalFiles.size() + mAttachedLocalFolders.size();
    mAttachBar->setVisible(totalCount > 0);
    if (mRegisterCorrBtn) {
        mRegisterCorrBtn->setVisible(!mAttachBarCollapsed && !mAttachedLocalFiles.isEmpty());
    }
    if (totalCount == 0) {
        mAttachBarCollapsed = false;
        updateTwinStatusUi();
        notifySessionFilesChanged();
        return;
    }

    QStringList labelParts;
    if (!mAttachedDocs.isEmpty()) labelParts << tr("БД: %1").arg(mAttachedDocs.size());
    if (!mAttachedLocalFolders.isEmpty()) labelParts << tr("папок: %1").arg(mAttachedLocalFolders.size());
    if (!mAttachedLocalFiles.isEmpty()) labelParts << tr("файлов: %1").arg(mAttachedLocalFiles.size());
    if (labelParts.size() > 1) {
        mAttachLabel->setText(tr("Прикреплено (%1):").arg(labelParts.join(QStringLiteral(", "))));
    } else if (!mAttachedLocalFolders.isEmpty()) {
        mAttachLabel->setText(tr("Прикреплённые папки (%1):").arg(mAttachedLocalFolders.size()));
    } else if (!mAttachedLocalFiles.isEmpty()) {
        mAttachLabel->setText(tr("Прикреплённые файлы (%1):").arg(mAttachedLocalFiles.size()));
    } else {
        mAttachLabel->setText(tr("Прикреплённые документы (%1):").arg(mAttachedDocs.size()));
    }

    int shownChips = 0;
    int chipSlot = 0;
    constexpr int maxTotalChips = 5;

    auto makeChipCapsule = [this](const QString &text,
                                  const QIcon &icon,
                                  const QString &previewTip,
                                  std::function<void()> onPreview,
                                  std::function<void()> onDetach) -> QFrame * {
        auto *chip = new QFrame(mAttachBar);
        chip->setObjectName(QStringLiteral("aiAttachChip"));
        chip->setFrameShape(QFrame::NoFrame);
        chip->setFixedHeight(23);
        chip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto *cl = new QHBoxLayout(chip);
        cl->setContentsMargins(3, 1, 2, 1);
        cl->setSpacing(1);

        auto *mainBtn = new QToolButton(chip);
        mainBtn->setObjectName(QStringLiteral("aiAttachChipMain"));
        mainBtn->setCursor(Qt::PointingHandCursor);
        mainBtn->setFixedHeight(20);
        mainBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        mainBtn->setText(text);
        if (!icon.isNull()) {
            mainBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            mainBtn->setIconSize(QSize(24, 17));
            mainBtn->setIcon(icon);
        }
        mainBtn->setToolTip(previewTip);
        connect(mainBtn, &QToolButton::clicked, this, [onPreview]() {
            if (onPreview) onPreview();
        });

        auto *closeBtn = new QToolButton(chip);
        closeBtn->setObjectName(QStringLiteral("aiAttachChipClose"));
        closeBtn->setText(QStringLiteral("×"));
        closeBtn->setCursor(Qt::PointingHandCursor);
        closeBtn->setFixedSize(17, 17);
        closeBtn->setToolTip(tr("Открепить"));
        connect(closeBtn, &QToolButton::clicked, this, [onDetach]() {
            if (onDetach) onDetach();
        });

        cl->addWidget(mainBtn, 1);
        cl->addWidget(closeBtn, 0);
        return chip;
    };

    for (int i = 0; i < mAttachedDocs.size() && shownChips < maxTotalChips; ++i, ++shownChips) {
        const auto &doc = mAttachedDocs[i];
        QString shortLbl = doc.label;
        if (shortLbl.size() > 20) shortLbl = shortLbl.left(18) + QStringLiteral("…");
        const int pid = doc.plotId;
        const QString fullLbl = doc.label;
        const QString tip = tr("<b>Документ БД #%1:</b> %2<br><span style='color:#60a5fa;'>Нажмите — открыть предпросмотр</span>")
                                .arg(pid)
                                .arg(fullLbl.toHtmlEscaped());
        QFrame *chip = makeChipCapsule(
            QStringLiteral("🗂 #%1 %2").arg(pid).arg(shortLbl),
            QIcon(),
            tip,
            [this, pid, fullLbl]() { previewAttachedPlot(pid, fullLbl); },
            [this, pid]() {
                for (int k = 0; k < mAttachedDocs.size(); ++k) {
                    if (mAttachedDocs[k].plotId == pid) {
                        mAttachedDocs.removeAt(k);
                        break;
                    }
                }
                mAnnouncedAttachedPlots.remove(pid);
                updateAttachmentsBar();
            });
        mAttachChipsLayout->addWidget(chip, chipSlot / 2, chipSlot % 2);
        ++chipSlot;
    }

    auto fileIconForExt = [](const QString &ext) -> QString {
        if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") || ext == QLatin1String("svg")) return QStringLiteral("📐");
        if (ext == QLatin1String("pdf")) return QStringLiteral("📕");
        if (ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) return QStringLiteral("📊");
        if (ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf")) return QStringLiteral("📄");
        if (ext == QLatin1String("md") || ext == QLatin1String("txt")) return QStringLiteral("📝");
        if (ext == QLatin1String("ifc")) return QStringLiteral("🏗");
        return QStringLiteral("📎");
    };

    for (int i = 0; i < mAttachedLocalFolders.size() && shownChips < maxTotalChips; ++i, ++shownChips) {
        const QString dirPath = mAttachedLocalFolders[i];
        const QFileInfo dfi(dirPath);
        QString shortName = dfi.fileName();
        if (shortName.isEmpty()) shortName = dirPath;
        if (shortName.size() > 18) shortName = shortName.left(16) + QStringLiteral("…");

        const QJsonObject sum = AiAgentService::inspectAttachedFolderSummary(dirPath, 8);
        const int fileCnt = sum.value(QStringLiteral("total_files")).toInt(0);
        const bool capped = sum.value(QStringLiteral("scan_capped")).toBool(false);
        const QJsonObject extObj = sum.value(QStringLiteral("extension_counts")).toObject();
        QStringList extParts;
        for (auto it = extObj.constBegin(); it != extObj.constEnd(); ++it) {
            extParts << QStringLiteral("%1: %2").arg(it.key().toUpper()).arg(it.value().toInt());
        }
        const QString twinStatus = mAttachedFolderTwinStatus.value(dirPath);
        const QString twinTipLine = twinStatus.isEmpty()
            ? QString()
            : QStringLiteral("<br>🧩 Project Twin: <b>%1</b>").arg(twinStatus.toHtmlEscaped());
        const QString tip = QStringLiteral(
            "<div><b>📁 %1</b> (%2%3 файлов)<br><code>%4</code>%5%6<br>"
            "<span style='color:#16a34a;'>🛡 Доступ ИИ: только чтение и staging внутри папки</span><br>"
            "<span style='color:#2563eb;'>📂 Нажмите — открыть папку в Проводнике</span></div>")
            .arg(dfi.fileName().toHtmlEscaped())
            .arg(fileCnt)
            .arg(capped ? QStringLiteral("+") : QString())
            .arg(QDir::toNativeSeparators(dirPath).toHtmlEscaped())
            .arg(extParts.isEmpty() ? QString() : QStringLiteral("<br>Состав: %1").arg(extParts.mid(0, 8).join(QStringLiteral(" · ")).toHtmlEscaped()),
                 twinTipLine);

        QFrame *chip = makeChipCapsule(
            QStringLiteral("📁 %1 (%2%3)").arg(shortName).arg(fileCnt).arg(capped ? QStringLiteral("+") : QString()),
            QIcon(),
            tip,
            [dirPath]() { QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath)); },
            [this, dirPath]() {
                mAttachedLocalFolders.removeAll(dirPath);
                mAnnouncedAttachedFolders.remove(dirPath);
                mInjectedFolderTwinSig.remove(dirPath);
                mAttachedFolderTwinStatus.remove(dirPath);
                mAttachedFolderTwinInSync.remove(dirPath);
                mAttachedFolderTwinPath.remove(dirPath);
                mSessionDirty = true;
                updateAttachmentsBar();
            });
        mAttachChipsLayout->addWidget(chip, chipSlot / 2, chipSlot % 2);
        ++chipSlot;
    }

    for (int i = 0; i < mAttachedLocalFiles.size() && shownChips < maxTotalChips; ++i, ++shownChips) {
        const QString fPath = mAttachedLocalFiles[i];
        const QFileInfo fi(fPath);
        QString shortName = fi.fileName();
        if (shortName.size() > 20) shortName = shortName.left(18) + QStringLiteral("…");
        const QString ext = fi.suffix().toLower();
        const bool isImg = (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
                            ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
                            ext == QLatin1String("webp"));

        const double kb = fi.size() / 1024.0;
        const QString sizeStr = (kb >= 1024.0)
            ? QString::number(kb / 1024.0, 'f', 1) + QStringLiteral(" МБ")
            : QString::number(qMax(1.0, kb), 'f', 0) + QStringLiteral(" КБ");

        QIcon thumbIcon;
        QString chipText;
        QString tip;
        if (isImg) {
            QImage thumb(fPath);
            if (!thumb.isNull()) {
                thumbIcon = QIcon(QPixmap::fromImage(thumb.scaled(24, 17, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
                chipText = shortName;
                const QString previewUri = AiTranscriptRenderer::makeThumbnailDataUri(fPath, 240, 160);
                tip = QStringLiteral("<div><b>%1</b> (%2×%3, %4)<br>%5<span style='color:#2563eb;'>🔍 Нажмите — открыть крупно</span></div>")
                          .arg(fi.fileName().toHtmlEscaped())
                          .arg(thumb.width())
                          .arg(thumb.height())
                          .arg(sizeStr,
                               previewUri.isEmpty()
                                   ? QString()
                                   : QStringLiteral("<img src='%1' style='margin:4px 0;'/><br>").arg(previewUri));
            } else {
                chipText = QStringLiteral("🖼 ") + shortName;
                tip = tr("Изображение: %1 (%2)\nНажмите — открыть предпросмотр")
                          .arg(QDir::toNativeSeparators(fPath), sizeStr);
            }
        } else {
            chipText = fileIconForExt(ext) + QLatin1Char(' ') + shortName;
            const bool isIfc = (ext == QLatin1String("ifc"));
            const bool builtinPreview = (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") ||
                                         ext == QLatin1String("pdf") || ext == QLatin1String("md") ||
                                         ext == QLatin1String("txt") || isIfc);
            const QString actionHint = isIfc
                ? tr("🧊 Нажмите — открыть в 3D-просмотрщике IFC")
                : (builtinPreview ? tr("👁 Нажмите — открыть предпросмотр") : tr("↗ Нажмите — открыть файл"));
            tip = QStringLiteral("<div><b>%1</b> (%2)<br><code>%3</code><br><span style='color:#2563eb;'>%4</span></div>")
                      .arg(fi.fileName().toHtmlEscaped(),
                           sizeStr,
                           QDir::toNativeSeparators(fPath).toHtmlEscaped(),
                           actionHint);
        }

        QFrame *chip = makeChipCapsule(
            chipText,
            thumbIcon,
            tip,
            [this, fPath]() { previewAttachedLocalFile(fPath); },
            [this, fPath]() {
                mAttachedLocalFiles.removeAll(fPath);
                mAnnouncedAttachedFiles.remove(fPath);
                updateAttachmentsBar();
            });
        mAttachChipsLayout->addWidget(chip, chipSlot / 2, chipSlot % 2);
        ++chipSlot;
    }

    if (totalCount > shownChips) {
        auto *moreBtn = new QToolButton(mAttachBar);
        moreBtn->setObjectName(QStringLiteral("aiAttachMoreBtn"));
        moreBtn->setText(tr("+%1 ещё ▾").arg(totalCount - shownChips));
        moreBtn->setCursor(Qt::PointingHandCursor);
        moreBtn->setPopupMode(QToolButton::InstantPopup);
        moreBtn->setToolTip(tr("Показать все прикреплённые файлы (%1) для предпросмотра").arg(totalCount));
        auto *moreMenu = new QMenu(moreBtn);
        for (const auto &doc : mAttachedDocs) {
            const int pid = doc.plotId;
            const QString lbl = doc.label;
            moreMenu->addAction(QStringLiteral("👁 #%1 %2").arg(pid).arg(lbl), this, [this, pid, lbl]() {
                previewAttachedPlot(pid, lbl);
            });
        }
        for (const QString &dirPath : mAttachedLocalFolders) {
            moreMenu->addAction(QStringLiteral("📂 📁 %1").arg(QFileInfo(dirPath).fileName()), this, [dirPath]() {
                QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath));
            });
        }
        for (const QString &fp : mAttachedLocalFiles) {
            const QFileInfo fi(fp);
            const QString ext = fi.suffix().toLower();
            const QString ic = (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
                                ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
                                ext == QLatin1String("webp"))
                ? QStringLiteral("🖼")
                : fileIconForExt(ext);
            moreMenu->addAction(QStringLiteral("👁 %1 %2").arg(ic, fi.fileName()), this, [this, fp]() {
                previewAttachedLocalFile(fp);
            });
        }
        moreBtn->setMenu(moreMenu);
        moreBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        mAttachChipsLayout->addWidget(moreBtn, chipSlot / 2, chipSlot % 2);
        ++chipSlot;
    }

    // Pre-send smart attachment diagnostics (OCR/Vision warning & large batch tip)
    if (mAttachHintLabel) {
        bool hasRasterOrPdf = false;
        auto isVisualExt = [](const QString &extRaw) {
            const QString e = extRaw.trimmed().toLower().remove(QLatin1Char('.'));
            return e == QLatin1String("pdf") || e == QLatin1String("png") || e == QLatin1String("jpg") ||
                   e == QLatin1String("jpeg") || e == QLatin1String("tif") || e == QLatin1String("tiff") ||
                   e == QLatin1String("bmp") || e == QLatin1String("webp");
        };
        for (const QString &fp : mAttachedLocalFiles) {
            if (isVisualExt(QFileInfo(fp).suffix())) { hasRasterOrPdf = true; break; }
        }
        if (!hasRasterOrPdf) {
            auto *host = AiHostRegistry::host();
            for (const auto &d : mAttachedDocs) {
                AiHostDocumentInfo docInfo;
                if (host->getDocumentInfo(d.plotId, docInfo)) {
                    if (isVisualExt(docInfo.extension)) { hasRasterOrPdf = true; break; }
                }
            }
        }

        const auto p = currentProfile();
        const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
        const bool visBlocked = AiPrivacyShield::scopeAppliesToTier(mPrivacyConfig.blockVisionScope, tier);

        QStringList hints;
        if (hasRasterOrPdf && visBlocked) {
            hints << tr("🛡️ Отправка картинок/сканов в облако отключена политикой DLP — файлы будут прочитаны локально через Windows OCR.");
        } else if (hasRasterOrPdf && !p.supportsVision) {
            hints << tr("📝 Выбранная модель текстовая (без Vision) — PDF и сканы будут прочитаны локально через Windows OCR (визуальный осмотр печатей/схем недоступен).");
        }
        if (totalCount > 8) {
            hints << tr("⚠️ Прикреплено много файлов (%1) — укажите конкретно, что нужно проверить или сравнить, чтобы не расходовать лишние токены.").arg(totalCount);
        }

        if (hints.isEmpty()) {
            mAttachHintLabel->setVisible(false);
        } else {
            const bool dark = isDarkTheme();
            mAttachHintLabel->setStyleSheet(QStringLiteral("color:%1; padding:1px 2px;")
                                                .arg(dark ? QStringLiteral("#fbbf24") : QStringLiteral("#92400e")));
            mAttachHintLabel->setText(hints.join(QStringLiteral("  ·  ")));
            mAttachHintLabel->setVisible(true);
        }
    }
    setAttachBarCollapsed(mAttachBarCollapsed);
    notifySessionFilesChanged();
}

void AiChatSessionPane::onReviewAttachedDocsClicked()
{
    if (mAttachedDocs.isEmpty() && mAttachedLocalFiles.isEmpty() && mAttachedLocalFolders.isEmpty()) return;
    if (!mAttachedLocalFolders.isEmpty() && mAttachedDocs.isEmpty() && mAttachedLocalFiles.isEmpty()) {
        mInputEdit->setPlainText(AiHostRegistry::host()->isHostReady()
            ? tr("Просмотри все документы в прикреплённой папке (list_attached_folder), проведи инженерный обзор и нормоконтроль "
                 "(проверка комплектности, шифров, штампов, формул Excel и актуальности ГОСТ/СП) и выдай сводную таблицу замечаний "
                 "с предложениями по доработке и загрузке %1.").arg(AiHostRegistry::identity().storageLabelAcc)
            : tr("Просмотри все документы в прикреплённой папке (list_attached_folder), проведи инженерный обзор и нормоконтроль "
                 "(проверка комплектности, шифров, штампов, формул Excel и актуальности ГОСТ/СП) и выдай сводную таблицу замечаний "
                 "с предложениями по доработке."));
        onSendClicked();
        return;
    }
    mInputEdit->setPlainText(tr(
        "Проведи подробное инженерное ревью прикреплённых документов/файлов: "
        "прочитай их полное содержимое (при необходимости используй OCR/визуальный просмотр для сканов или inspect_dwg/audit_dwg для чертежей), "
        "проверь соответствие реквизитам проекта, полноту и логическую согласованность текста/таблиц, соблюдение требований ГОСТ/СП, опечатки и нестыковки. "
        "Выдай структурированную таблицу замечаний (раздел/место, суть замечания, критичность, рекомендация по исправлению) "
        "и предложи, какие правки внести."));
    onSendClicked();
}

void AiChatSessionPane::onRegisterScanInCorrespondenceClicked()
{
    if (mAttachedLocalFiles.isEmpty()) return;
    mInputEdit->setPlainText(tr(
        "Распознай прикреплённый файл/скан (read_document_content и при необходимости inspect_document_images): "
        "определи входящее это или исходящее письмо, номер и дату документа от организации, организацию-контрагента, "
        "подписанта/контактное лицо, краткое содержание, приложения и подходящий проект (%1). "
        "Подбери организацию в справочнике (list_customers), проверь доступные типы корреспонденции (list_correspondence_dictionaries) "
        "и создай новую запись в корреспонденции через create_correspondence, заполнив все распознанные поля и прикрепив этот файл. "
        "Если проект однозначно определить невозможно — уточни его у меня через ask_user_options.")
            .arg(AiHostRegistry::identity().storageLabelLoc));
    onSendClicked();
}

void AiChatSessionPane::onClearAttachedDocsClicked()
{
    mAttachedDocs.clear();
    mAttachedLocalFiles.clear();
    mAttachedLocalFolders.clear();
    mAnnouncedAttachedPlots.clear();
    mAnnouncedAttachedFiles.clear();
    mAnnouncedAttachedFolders.clear();
    mInjectedFolderTwinSig.clear();
    mAttachedFolderTwinStatus.clear();
    mAttachedFolderTwinInSync.clear();
    mAttachedFolderTwinPath.clear();
    mAttachBarCollapsed = false;
    updateAttachmentsBar();
}

void AiChatSessionPane::rebuildAttachActionsMenu()
{
    if (!mAttachActionsMenu) return;
    mAttachActionsMenu->clear();

    const int totalCount = mAttachedDocs.size() + mAttachedLocalFiles.size() + mAttachedLocalFolders.size();
    if (totalCount == 0) return;

    if (!mAttachedLocalFolders.isEmpty()) {
        mAttachActionsMenu->addAction(
            tr("🔄 Проверить синхронизацию Project Twin (check_project_sync)"),
            this,
            [this]() { checkAttachedFolderTwinSync(true); });
        auto addFolderAction = [&](const QString &label, const QString &prompt) {
            mAttachActionsMenu->addAction(label, this, [this, prompt]() {
                mInputEdit->setPlainText(prompt);
                onSendClicked();
            });
        };
        if (AiHostRegistry::host()->isHostReady()) {
            const auto id = AiHostRegistry::identity();
            addFolderAction(
                tr("📥 Разобрать папку, проверить и загрузить комплект %1").arg(id.storageLabelAcc),
                tr("Изучи состав прикреплённой папки через list_attached_folder: определи типы, шифры и разделы всех документов "
                   "(DWG, Word, Excel, PDF), при необходимости проверь/доработай их, подбери нужный проект и ветки дерева "
                   "(list_document_tree_types; если проект или ветка неочевидны — уточни у меня через ask_user_options) "
                   "и подготовь загрузку всего комплекта %1 (load_document_file / create_document_version).").arg(id.storageLabelAcc));
        } else {
            addFolderAction(
                tr("📥 Разобрать папку, проверить и упорядочить комплект"),
                tr("Изучи состав прикреплённой папки через list_attached_folder: определи типы, шифры и разделы всех документов "
                   "(DWG, Word, Excel, PDF), при необходимости проверь/доработай их и подготовь итоговый комплект "
                   "с сохранением в рабочую папку."));
        }
        addFolderAction(
            tr("🔎 Проверить комплектность и нормоконтроль всех файлов в папке"),
            tr("Выполни обзор прикреплённой папки (list_attached_folder), проверь комплектность, соответствие шифров и дат "
               "в штампах/документах, формулы Excel и ссылки на ГОСТ/СП. Выдай сводный отчёт и список необходимых исправлений."));
        mAttachActionsMenu->addSeparator();
    }

    int dwgCount = 0;
    int excelCount = 0;
    int wordCount = 0;
    int pdfOrImgCount = 0;
    auto tallyExt = [&](const QString &rawExt) {
        const QString e = rawExt.trimmed().toLower().remove(QChar('.'));
        if (e == QLatin1String("dwg") || e == QLatin1String("dxf")) ++dwgCount;
        else if (e == QLatin1String("xlsx") || e == QLatin1String("xls")) ++excelCount;
        else if (e == QLatin1String("docx") || e == QLatin1String("doc") || e == QLatin1String("rtf")) ++wordCount;
        else if (e == QLatin1String("pdf") || e == QLatin1String("png") || e == QLatin1String("jpg") || e == QLatin1String("jpeg")) ++pdfOrImgCount;
    };
    for (const QString &fp : mAttachedLocalFiles) tallyExt(QFileInfo(fp).suffix());
    {
        auto *host = AiHostRegistry::host();
        for (const auto &d : mAttachedDocs) {
            AiHostDocumentInfo docInfo;
            if (host->getDocumentInfo(d.plotId, docInfo)) tallyExt(docInfo.extension);
        }
    }

    auto addBatch = [&](const QString &label, const QString &prompt) {
        mAttachActionsMenu->addAction(label, this, [this, prompt]() {
            mInputEdit->setPlainText(prompt);
            onSendClicked();
        });
    };

    addBatch(
        tr("🔎 Сквозной нормоконтроль комплекта (ГИП)"),
        tr("Выполни сквозной нормоконтроль всех прикреплённых документов/файлов через audit_project_consistency "
           "(реквизиты, шифры, формулы Excel, устаревшие ГОСТ/СП, ревизия DWG и междисциплинарные коллизии). "
           "Сформируй сводную ведомость замечаний ГИПа в Word и Excel."));
    addBatch(
        tr("📦 Собрать том на экспертизу (PDF 783/пр + ИУЛ MD5/CRC32)"),
        tr("Собери единый том на экспертизу МГЭ/ГГЭ (assemble_expertise_booklet) из всех прикреплённых документов: "
           "конвертация в PDF, проверка лимита 80 МБ, форматов и текстового слоя, автогенерация ИУЛ с MD5/CRC32 и светофор готовности."));
    addBatch(
        tr("⚖ Проверить актуальность ГОСТ / СП / СНиП"),
        tr("Проверь все ссылки на ГОСТ, СП, СНиП и СанПиН в прикреплённых документах (audit_normative_references) "
           "и выдай сводную таблицу устаревших норм с действующими заменами."));

    if (totalCount == 2) {
        addBatch(
            tr("🔀 Сравнить два прикреплённых документа / чертежа (Diff)"),
            tr("Сравни два прикреплённых документа (compare_document_versions, или diff_dwg_drawings для пары DWG с визуальным Diff PNG и облаками изменений) "
               "и выдай наглядный отчёт обо всех отличиях."));
    }

    if (dwgCount >= 2) {
        mAttachActionsMenu->addSeparator();
        addBatch(
            tr("📐 Междисциплинарная координация DWG (коллизии)"),
            tr("Выполни междисциплинарную координацию всех прикреплённых DWG-чертежей через coordinate_project_drawings: "
               "построй сводный план с кружками коллизий, крупные планы пересечений и таблицу коллизий."));
        addBatch(
            tr("📕 Опубликовать прикреплённые DWG в векторный PDF-альбом + ведомость"),
            tr("Опубликуй прикреплённые DWG-чертежи в многолистовой векторный PDF-альбом с закладками и ведомостью чертежей ГОСТ через publish_dwg_album."));
    }
    if (dwgCount >= 1) {
        mAttachActionsMenu->addSeparator();
        QList<QPair<QString, QPair<QString, int>>> attachedDwgs; // (label, (filePath, plotId))
        for (const QString &fp : mAttachedLocalFiles) {
            const QString e = QFileInfo(fp).suffix().toLower();
            if (e == QLatin1String("dwg") || e == QLatin1String("dxf")) {
                attachedDwgs.append(qMakePair(QFileInfo(fp).fileName(), qMakePair(fp, 0)));
            }
        }
        {
            auto *host = AiHostRegistry::host();
            for (const auto &d : mAttachedDocs) {
                AiHostDocumentInfo docInfo;
                if (host->getDocumentInfo(d.plotId, docInfo)) {
                    const QString e = docInfo.extension.trimmed().toLower().remove(QChar('.'));
                    if (e == QLatin1String("dwg") || e == QLatin1String("dxf")) {
                        attachedDwgs.append(qMakePair(QStringLiteral("#%1 %2").arg(d.plotId).arg(d.label),
                                                      qMakePair(QString(), d.plotId)));
                    }
                }
            }
        }
        if (attachedDwgs.size() == 1) {
            const auto &t = attachedDwgs.first();
            mAttachActionsMenu->addAction(tr("🎨 Интерактивно править чертёж (%1)…").arg(t.first), this,
                [this, fp = t.second.first, pid = t.second.second, lbl = t.first]() {
                    openDrawingMarkupEditor(fp, pid, lbl);
                });
        } else if (attachedDwgs.size() > 1) {
            auto *editSub = mAttachActionsMenu->addMenu(tr("🎨 Интерактивно править чертёж…"));
            for (const auto &t : attachedDwgs) {
                editSub->addAction(t.first, this,
                    [this, fp = t.second.first, pid = t.second.second, lbl = t.first]() {
                        openDrawingMarkupEditor(fp, pid, lbl);
                    });
            }
        }
        addBatch(
            tr("📊 Извлечь ВОР / спецификацию ГОСТ 21.110 из прикреплённых DWG"),
            tr("Извлеки ВОР и спецификацию оборудования/материалов из прикреплённых DWG (extract_dwg_boq) и сформируй ГОСТ-книгу Excel (build_excel_pro) с живыми формулами."));
        addBatch(
            tr("⚡ Инженерный MEP-расчёт по DWG (ЭОМ / ОВ / ВК)"),
            tr("Выполни геометрически-связанный MEP-расчёт инженерных сетей по прикреплённому DWG через analyze_mep_network и подготовь ведомость/выноски."));
    }

    if (excelCount >= 2) {
        mAttachActionsMenu->addSeparator();
        addBatch(
            tr("📊 Свести прикреплённые спецификации / ВОР в один Excel"),
            tr("Сведи все прикреплённые таблицы Excel в единую книгу со сводным листом и живыми формулами =SUM через merge_excel_specs."));
    }
    if (excelCount >= 1) {
        addBatch(
            tr("🧮 Аудит формул и итогов в прикреплённых Excel"),
            tr("Проведи аудит формул в прикреплённых файлах Excel (audit_excel_formulas): найди ошибки #REF!/#DIV/0!, вбитые числа в ИТОГО и неверные диапазоны."));
    }
    if (wordCount >= 2) {
        mAttachActionsMenu->addSeparator();
        addBatch(
            tr("📄 Склеить прикреплённые документы Word в один том"),
            tr("Объедини прикреплённые документы Word в единый том с сохранением рамки ГОСТ и сквозной нумерации через merge_word_documents."));
    }
    if (pdfOrImgCount >= 1) {
        mAttachActionsMenu->addSeparator();
        addBatch(
            tr("👁 Распознать сканы / проверить PDF-том"),
            tr("Распознай текст и визуально проверь прикреплённые сканы/PDF (inspect_document_images + inspect_pdf_booklet): штампы, подписи, форматы, пустые листы."));
    }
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
    if (mMessages.size() == 1 &&
        mMessages[0].toObject().value(QStringLiteral("role")).toString() == QLatin1String("system")) {
        mMessages[0] = QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                                   {QStringLiteral("content"), effectiveSystemPrompt()}};
    }
    saveSettings();
    updatePrivacyBadge();
    updateAttachmentsBar();
    updateIdleStatusLabel();
    const auto p = currentProfile();
    mProfileCombo->setToolTip(mProfileCombo->itemData(comboIndex, Qt::ToolTipRole).toString());
    const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
    appendSystemNote(tr("Переключено на профиль: <b>%1</b> (%2 %3) · модель <code>%4</code> · %5")
                         .arg(p.displayName.toHtmlEscaped(),
                              AiPrivacyShield::tierBadge(tier),
                              AiPrivacyShield::tierShortLabel(tier).toHtmlEscaped(),
                              p.model.toHtmlEscaped(),
                              p.supportsVision ? tr("<b>👁 Vision (сканы)</b>") : tr("<b>📝 Только текст</b>")));
}

void AiChatSessionPane::onExecutionModeChanged(int index)
{
    if (index < 0 || index > static_cast<int>(AiExecutionMode::Autonomous)) return;
    mExecutionMode = static_cast<AiExecutionMode>(index);
    saveSettings();
    if (mExecutionMode == AiExecutionMode::PlanStaging) {
        appendSystemNote(tr("Включён <b>Режим плана (черновик)</b>: изменения и новые файлы не сохраняются %1 до вашего ручного ревью и утверждения.")
                             .arg(AiHostRegistry::identity().storageLabelLoc));
    } else if (mExecutionMode == AiExecutionMode::AskBeforeWrite) {
        appendSystemNote(tr("Включён режим <b>с подтверждением</b> каждого изменения."));
    } else {
        appendSystemNote(tr("Включён <b>Автономный режим</b>: изменения сохраняются %1 сразу.")
                             .arg(AiHostRegistry::identity().storageLabelLoc));
    }
}

void AiChatSessionPane::onReasoningEffortChanged(int index)
{
    if (!mReasoningCombo || index < 0 || index >= mReasoningCombo->count()) return;
    const AiReasoningEffort next = AiLlmClient::reasoningEffortFromInt(mReasoningCombo->itemData(index).toInt());
    if (mReasoningEffort == next) return;
    mReasoningEffort = next;
    mReasoningFallbackPending = false;
    saveSettings();
    appendSystemNote(tr("Глубина рассуждений: <b>%1</b>.")
                         .arg(AiLlmClient::reasoningEffortLabel(mReasoningEffort).toHtmlEscaped()));
}

void AiChatSessionPane::onToolScopeChanged(int index)
{
    if (!mScopeCombo || index < 0 || index >= mScopeCombo->count()) return;
    const AiToolScope next = AiAgentService::toolScopeFromInt(mScopeCombo->itemData(index).toInt());
    if (mToolScope == next) return;
    mToolScope = next;
    saveSettings();
    if (mToolScope == AiToolScope::Auto) {
        appendSystemNote(tr("Набор инструментов: <b>🤖 Авто (умный подбор)</b> — стартует с нужных групп по контексту и сам догружает дополнительные инструменты по ходу диалога (экономия токенов в 3–5×)."));
    } else {
        const int toolCnt = mService ? mService->openAiToolDefinitions(mEconomyMode, mToolScope).size() : 0;
        appendSystemNote(tr("Набор инструментов: <b>🧰 Все</b> (доступны сразу все %1 инструментов на каждом шаге).").arg(toolCnt));
    }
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
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return;
        const QJsonDocument d = QJsonDocument::fromJson(f.readAll());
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
    QFile f(userCustomWorkflowsPath());
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(QJsonObject{{"workflows", arr}}).toJson(QJsonDocument::Indented));
    }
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
             QObject::tr("Структура, нормы ГОСТ/СП, противоречия и таблица замечаний"),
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
             QObject::tr("Ошибки #REF!/#DIV/0!, ручные итоги вместо SUM и сверка сумм"),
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

    // 1. Pinned / top shared & personal prompts from DB (or local fallback)
    QList<AiSharedPromptItem> sharedList;
    AiHostRegistry::host()->listSharedPrompts(sharedList, nullptr);
    int shownShared = 0;
    for (const auto &sp : sharedList) {
        if (!sp.isPinned && shownShared >= 6) continue;
        if (shownShared >= 10) break;
        const QString prefix = sp.isShared ? QStringLiteral("🏢 ") : QStringLiteral("★ ");
        addWorkflowTo(targetMenu,
                      QStringLiteral("dbp_%1").arg(sp.id),
                      prefix + sp.title,
                      sp.promptText,
                      sp.id);
        ++shownShared;
    }

    if (shownShared > 0) {
        targetMenu->addSeparator();
    }

    // 2. Slim core built-in scenarios in a neat submenu
    QMenu *coreMenu = targetMenu->addMenu(tr("📌 Базовые сценарии"));
    for (const auto &wf : builtInWorkflowCatalog()) {
        if (wf.separatorBefore) coreMenu->addSeparator();
        addWorkflowTo(coreMenu, wf.id, wf.menuTitle, wf.prompt);
    }

    targetMenu->addSeparator();
    targetMenu->addAction(tr("📚 Библиотека промптов (общая база и мои)…"),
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

void AiChatSessionPane::openDrawingMarkupForLocalFile(const QString &filePath)
{
    if (filePath.trimmed().isEmpty()) return;
    AiDrawingMarkupSubmission sub;
    QString err;
    if (!AiDrawingMarkupDialog::openForDrawing(filePath, 0, QFileInfo(filePath).fileName(), QString(),
                                               sessionMediaDir(), isDarkTheme(), this, sub, &err)) {
        if (!err.isEmpty()) {
            appendSystemNote(tr("Не удалось открыть интерактивный редактор чертежа: %1").arg(err.toHtmlEscaped()), true);
        }
        return;
    }
    submitDrawingMarkupSubmission(sub);
}

void AiChatSessionPane::openIfc3dViewerForLocalFile(const QString &filePath)
{
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty() || !QFileInfo::exists(trimmed)) {
        if (!interceptArtifactAction(QStringLiteral("missing_file"), trimmed)) {
            appendSystemNote(tr("Файл IFC не найден: %1").arg(trimmed.toHtmlEscaped()), true);
        }
        return;
    }
    const QString absPath = QDir::cleanPath(QFileInfo(trimmed).absoluteFilePath());
    if (receivers(SIGNAL(openIfc3dViewerRequested(QString))) > 0) {
        emit openIfc3dViewerRequested(absPath);
        return;
    }
    openEmbeddedIfc3dViewerDialog(absPath);
}

AiIfc3dViewerWidget *AiChatSessionPane::openEmbeddedIfc3dViewerDialog(const QString &filePath, const QString &caption)
{
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty() || !QFileInfo::exists(trimmed)) {
        appendSystemNote(tr("Файл IFC не найден: %1").arg(trimmed.toHtmlEscaped()), true);
        return nullptr;
    }
    const QString absPath = QDir::cleanPath(QFileInfo(trimmed).absoluteFilePath());

    if (!mEmbeddedIfcViewerDialog) {
        auto *dlg = new QDialog(
            this,
            Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint);
        dlg->setObjectName(QStringLiteral("aiChatEmbeddedIfc3dDialog"));
        dlg->setModal(false);
        dlg->setAttribute(Qt::WA_QuitOnClose, false);
        auto *lay = new QVBoxLayout(dlg);
        lay->setContentsMargins(4, 4, 4, 4);
        mEmbeddedIfcViewer = new AiIfc3dViewerWidget(dlg);
        lay->addWidget(mEmbeddedIfcViewer, 1);
        dlg->resize(1080, 720);
        mEmbeddedIfcViewerDialog = dlg;
    }
    if (mEmbeddedIfcViewer) {
        mEmbeddedIfcViewer->applyTheme(isDarkTheme());
        QString err;
        if (!mEmbeddedIfcViewer->loadIfcFile(absPath, &err)) {
            appendSystemNote(tr("Не удалось открыть IFC в 3D-просмотрщике: %1").arg(err.toHtmlEscaped()), true);
            return nullptr;
        }
    }
    const QString titleLabel = caption.trimmed().isEmpty() ? QFileInfo(absPath).fileName() : caption.trimmed();
    mEmbeddedIfcViewerDialog->setWindowTitle(tr("🧊 3D-просмотрщик IFC — %1").arg(titleLabel));
    if (mEmbeddedIfcViewerDialog->isMinimized()) mEmbeddedIfcViewerDialog->showNormal();
    mEmbeddedIfcViewerDialog->show();
    mEmbeddedIfcViewerDialog->raise();
    mEmbeddedIfcViewerDialog->activateWindow();
    return mEmbeddedIfcViewer;
}

AiIfc3dViewerWidget *AiChatSessionPane::embeddedIfc3dViewer() const
{
    return mEmbeddedIfcViewer;
}

QString AiChatSessionPane::currentProjectTwinSummary(bool *hasTwinOut,
                                                     bool *inSyncOut,
                                                     QString *tooltipOut,
                                                     QString *folderOut) const
{
    if (hasTwinOut) *hasTwinOut = false;
    if (inSyncOut) *inSyncOut = false;
    if (tooltipOut) tooltipOut->clear();
    if (folderOut) folderOut->clear();

    bool anyTwin = false;
    bool allInSync = true;
    bool anyError = false;
    QString firstTwinFolder;
    QString firstBadge;
    QStringList tipLines;

    for (const QString &dirPath : mAttachedLocalFolders) {
        const QString st = mAttachedFolderTwinStatus.value(dirPath).trimmed();
        if (st.isEmpty()) continue;
        anyTwin = true;
        if (firstTwinFolder.isEmpty()) firstTwinFolder = dirPath;
        const bool isErr = st.startsWith(QStringLiteral("Ошибка"), Qt::CaseInsensitive) ||
                           st.startsWith(QLatin1String("SYNC_CHECK_ERROR"), Qt::CaseInsensitive);
        const bool ok = !isErr && mAttachedFolderTwinInSync.value(dirPath, st.startsWith(QLatin1String("IN_SYNC")));
        if (isErr) anyError = true;
        if (!ok) allInSync = false;
        if (firstBadge.isEmpty()) {
            const int paren = st.indexOf(QLatin1Char('('));
            if (paren > 0 && st.startsWith(QLatin1String("IN_SYNC"))) {
                const int endP = st.indexOf(QLatin1Char(' '), paren);
                const int closeP = st.indexOf(QLatin1Char(')'), paren);
                const QString counts = (endP > paren) ? st.mid(paren, endP - paren) + QLatin1Char(')')
                                                      : (closeP > paren ? st.mid(paren, closeP - paren + 1) : QString());
                firstBadge = counts.isEmpty() ? QStringLiteral("IN_SYNC") : QStringLiteral("IN_SYNC %1").arg(counts);
            } else if (paren > 0 && st.startsWith(QLatin1String("OUT_OF_SYNC"))) {
                const int endP = st.indexOf(QLatin1Char(' '), paren);
                const int closeP = st.indexOf(QLatin1Char(')'), paren);
                const QString counts = (endP > paren) ? st.mid(paren, endP - paren) + QLatin1Char(')')
                                                      : (closeP > paren ? st.mid(paren, closeP - paren + 1) : QString());
                firstBadge = counts.isEmpty() ? QStringLiteral("OUT_OF_SYNC") : QStringLiteral("OUT_OF_SYNC %1").arg(counts);
            } else {
                firstBadge = st;
            }
        }
        tipLines << QStringLiteral("📁 %1: %2").arg(QFileInfo(dirPath).fileName(), st);
    }

    if (!anyTwin) {
        return QString();
    }

    if (hasTwinOut) *hasTwinOut = true;
    if (inSyncOut) *inSyncOut = allInSync && !anyError;
    if (folderOut) *folderOut = firstTwinFolder;

    QString summary;
    if (anyError) {
        summary = tr("⚠️ Twin: ошибка");
    } else if (allInSync) {
        summary = tr("🧩 Twin: %1").arg(firstBadge.isEmpty() ? QStringLiteral("IN_SYNC") : firstBadge);
    } else {
        summary = tr("🧩 Twin: %1").arg(firstBadge.isEmpty() ? QStringLiteral("OUT_OF_SYNC") : firstBadge);
    }
    if (tooltipOut) {
        *tooltipOut = tipLines.join(QLatin1Char('\n')) +
                      tr("\nНажмите, чтобы проверить синхронизацию Project Twin (check_project_sync).");
    }
    return summary;
}

void AiChatSessionPane::updateTwinStatusUi()
{
    bool hasTwin = false;
    bool allInSync = false;
    QString tip;
    QString firstFolder;
    const QString summary = currentProjectTwinSummary(&hasTwin, &allInSync, &tip, &firstFolder);
    const bool hasError = hasTwin && !allInSync && summary.contains(tr("ошибка"), Qt::CaseInsensitive);
    const QString stateProp = !hasTwin
        ? QString()
        : (hasError ? QStringLiteral("err") : (allInSync ? QStringLiteral("ok") : QStringLiteral("warn")));

    if (mTwinStatusBtn) {
        mTwinStatusBtn->setText(summary);
        mTwinStatusBtn->setToolTip(tip);
        mTwinStatusBtn->setVisible(!mAttachBarCollapsed && hasTwin);
        if (mTwinStatusBtn->property("twinState").toString() != stateProp) {
            mTwinStatusBtn->setProperty("twinState", stateProp);
            if (QStyle *st = mTwinStatusBtn->style()) {
                st->unpolish(mTwinStatusBtn);
                st->polish(mTwinStatusBtn);
            }
            mTwinStatusBtn->update();
        }
    }
    if (mTwinCheckSyncBtn) {
        mTwinCheckSyncBtn->setVisible(!mAttachBarCollapsed && !mAttachedLocalFolders.isEmpty());
    }
    if (mTwinProjectTeamBtn) {
        mTwinProjectTeamBtn->setVisible(!mAttachBarCollapsed && hasTwin);
    }
    if (mAttachTwinRowWidget) {
        mAttachTwinRowWidget->setVisible(!mAttachBarCollapsed && (hasTwin || !mAttachedLocalFolders.isEmpty()));
    }
    emit projectTwinStatusChanged(summary, tip, hasTwin, allInSync, firstFolder);
}

QString AiChatSessionPane::checkAttachedFolderTwinSync(bool postSystemNote)
{
    if (mAttachedLocalFolders.isEmpty()) {
        updateTwinStatusUi();
        if (postSystemNote) {
            appendSystemNote(tr("Нет прикреплённых локальных папок для проверки синхронизации Project Twin."));
        }
        return QStringLiteral("NO_ATTACHED_FOLDERS");
    }

    QStringList htmlLines;
    bool anyTwinFound = false;
    bool anyOutOfSync = false;
    bool anyError = false;

    for (const QString &dirPath : mAttachedLocalFolders) {
        const QString folderName = QFileInfo(dirPath).fileName().isEmpty() ? dirPath : QFileInfo(dirPath).fileName();
        const QString twinPath = AiProjectTwinSync::findProjectTwinInFolder(dirPath, false);
        if (twinPath.isEmpty()) {
            mAttachedFolderTwinStatus.remove(dirPath);
            mAttachedFolderTwinInSync.remove(dirPath);
            mAttachedFolderTwinPath.remove(dirPath);
            htmlLines << tr("📁 <b>%1</b>: <code>project_twin.json</code> не найден.")
                             .arg(folderName.toHtmlEscaped());
            continue;
        }

        anyTwinFound = true;
        mAttachedFolderTwinPath.insert(dirPath, twinPath);

        AiBuildingIr ir;
        QString err;
        if (!AiBuildingIr::loadFromFile(twinPath, ir, &err)) {
            const QString errMsg = err.isEmpty() ? tr("Не удалось прочитать project_twin.json.") : err;
            mAttachedFolderTwinStatus.insert(dirPath, tr("Ошибка чтения: %1").arg(errMsg));
            mAttachedFolderTwinInSync.insert(dirPath, false);
            anyError = true;
            htmlLines << tr("⚠️ <b>%1</b>: ошибка чтения Project Twin (%2)")
                             .arg(folderName.toHtmlEscaped(), errMsg.toHtmlEscaped());
            continue;
        }

        const QString explicitRoot =
            (QFileInfo(dirPath).fileName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) != 0)
                ? dirPath
                : QString();
        const AiProjectSyncReport rep = AiProjectTwinSync::checkProjectSyncFromFile(twinPath, explicitRoot);
        if (!rep.ok) {
            const QString errBadge = QStringLiteral("SYNC_CHECK_ERROR: %1").arg(rep.error);
            mAttachedFolderTwinStatus.insert(dirPath, errBadge);
            mAttachedFolderTwinInSync.insert(dirPath, false);
            anyError = true;
            htmlLines << tr("⚠️ <b>%1</b>: ошибка проверки синхронизации (%2)")
                             .arg(folderName.toHtmlEscaped(), rep.error.toHtmlEscaped());
            continue;
        }

        const QString badge = rep.inSync
            ? QStringLiteral("IN_SYNC (%1/%2 актуальны)").arg(rep.upToDateCount).arg(rep.totalArtifacts)
            : QStringLiteral("OUT_OF_SYNC (%1/%2 актуальны, устарело=%3, отсутствует=%4)")
                  .arg(rep.upToDateCount)
                  .arg(rep.totalArtifacts)
                  .arg(rep.staleCount)
                  .arg(rep.missingCount);
        mAttachedFolderTwinStatus.insert(dirPath, badge);
        mAttachedFolderTwinInSync.insert(dirPath, rep.inSync);
        if (!rep.inSync) anyOutOfSync = true;

        QString detail = tr("🧩 <b>%1</b>: <b>%2</b>").arg(folderName.toHtmlEscaped(), badge.toHtmlEscaped());
        if (!rep.staleArtifacts.isEmpty()) {
            detail += tr(" · устарели: <code>%1</code>").arg(rep.staleArtifacts.join(QStringLiteral(", ")).toHtmlEscaped());
        }
        if (!rep.missingArtifacts.isEmpty()) {
            detail += tr(" · отсутствуют: <code>%1</code>").arg(rep.missingArtifacts.join(QStringLiteral(", ")).toHtmlEscaped());
        }
        htmlLines << detail;
    }

    updateAttachmentsBar();

    if (postSystemNote) {
        appendSystemNote(
            tr("<b>🧩 Проверка синхронизации Project Twin:</b><br>%1").arg(htmlLines.join(QStringLiteral("<br>"))),
            anyError);
    }

    if (anyError) return QStringLiteral("ERROR");
    if (!anyTwinFound) return QStringLiteral("NOT_FOUND");
    if (anyOutOfSync) return QStringLiteral("OUT_OF_SYNC");
    return QStringLiteral("IN_SYNC");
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
        refs.append(AiPromptLibraryDialog::BuiltInRef{wf.id, wf.cardTitle, cat, wf.cardSubtitle, wf.prompt});
    }
    AiPromptLibraryDialog dlg(refs, isDarkTheme(), this);
    if (dlg.exec() == QDialog::Accepted && !dlg.selectedPromptText().trimmed().isEmpty()) {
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
    updateIdleStatusLabel();
    appendSystemNote(mEconomyMode
        ? tr("⚡ Включён <b>режим экономии токенов</b>: компактный гайд и сжатые схемы инструментов (−65% входа; подробный гайд доступен модели по требованию).")
        : tr("Режим экономии токенов выключен: используются полный системный гайд и полные описания инструментов."));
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
    appendSystemNote(mProjectTeamMode
        ? tr("👥 Включён режим <b>«Проектная команда»</b>: запросы будут декомпозироваться ГИП-оркестратором по разделам АР, КР, ЭОМ/ОВ/ВК и Нормоконтроль поверх <code>project_twin.json</code>.")
        : tr("Режим «Проектная команда» выключен: используется обычный одноагентный режим."));
}

void AiChatSessionPane::updateStagingBar()
{
    if (!mStagingBar) return;
    const int count = mStagedActions.size();
    // Do not pop up the Plan Review bar mid-generation or while paused at the step limit;
    // wait until the assistant turn finishes completely (or while plan execution itself is running).
    mStagingBar->setVisible(mApplyingPlan || (!mBusy && !mPausedAtStepLimit && count > 0));
    if (mReviewBtn) mReviewBtn->setEnabled(!mApplyingPlan);
    if (mApproveBtn) mApproveBtn->setEnabled(!mApplyingPlan);
    if (mDiscardBtn) mDiscardBtn->setEnabled(!mApplyingPlan);
    if (mApplyingPlan) {
        return;
    }
    if (count > 0) {
        bool hasDbActions = false;
        bool hasLocalActions = false;
        for (const auto &act : mStagedActions) {
            if (act.toolName == QLatin1String("save_local_file")) {
                hasLocalActions = true;
            } else {
                hasDbActions = true;
            }
        }
        QString statusTail = tr("изменения ещё не применены");
        if (hasLocalActions && !hasDbActions) {
            statusTail = tr("в прикреплённую папку ещё не сохранено");
        } else if (hasDbActions && !hasLocalActions) {
            statusTail = tr("%1 ещё не сохранено").arg(AiHostRegistry::identity().storageLabelAcc);
        }
        mStagingLabel->setText(tr("План изменений (черновик): %1 %2 — %3")
                                   .arg(count)
                                   .arg(count == 1 ? tr("действие") : (count < 5 ? tr("действия") : tr("действий")),
                                        statusTail));
    }
    emit statusChanged(mCurrentSessionId);
}

QString AiChatSessionPane::formatPlotLabel(int plotId, const QJsonObject &fallbackObj)
{
    auto clip = [](QString s, int maxLen) -> QString {
        s = s.simplified();
        if (s.size() > maxLen) s = s.left(maxLen - 1) + QStringLiteral("…");
        return s;
    };

    QString code;
    QString sheet;
    QString nameTop;
    QString nameBot;
    QString blockName;
    QString ext;
    int projId = 0;
    QString projName;

    auto *host = AiHostRegistry::host();
    if (plotId > 0) {
        // Pure in-memory lookup ONLY! Never trigger SQL on GUI thread during label formatting.
        AiHostDocumentInfo docInfo;
        if (host->getLoadedDocumentInfoInMemory(plotId, docInfo)) {
            code = docInfo.code.trimmed();
            sheet = docInfo.sheet.trimmed();
            nameTop = docInfo.nameTop.trimmed();
            nameBot = docInfo.name.trimmed();
            blockName = docInfo.blockName.trimmed();
            ext = docInfo.extension.trimmed().toLower();
            while (ext.startsWith('.')) ext.remove(0, 1);
            projId = docInfo.projectId;
        }
    }

    if (projId == 0) projId = fallbackObj.value("project_id").toInt(0);
    if (projId > 0) {
        AiHostProjectInfo projInfo;
        if (host->getProjectInfo(projId, projInfo)) {
            projName = projInfo.shortName.trimmed();
            if (projName.isEmpty()) projName = projInfo.name.trimmed();
        }
    }
    if (projName.isEmpty()) projName = fallbackObj.value("project_name").toString().trimmed();

    if (code.isEmpty()) code = fallbackObj.value("code").toString().trimmed();
    if (nameTop.isEmpty()) nameTop = fallbackObj.value("name_top").toString().trimmed();
    if (nameBot.isEmpty()) nameBot = fallbackObj.value("name").toString().trimmed();
    if (nameBot.isEmpty()) nameBot = fallbackObj.value("title").toString().trimmed();
    if (ext.isEmpty()) {
        ext = fallbackObj.value("format").toString().trimmed().toLower();
        if (ext.isEmpty()) ext = fallbackObj.value("extension").toString().trimmed().toLower();
        while (ext.startsWith('.')) ext.remove(0, 1);
    }

    QString title;
    if (!nameTop.isEmpty() && !nameBot.isEmpty() && nameTop.compare(nameBot, Qt::CaseInsensitive) != 0) {
        title = nameTop + QStringLiteral(" / ") + nameBot;
    } else if (!nameBot.isEmpty()) {
        title = nameBot;
    } else if (!nameTop.isEmpty()) {
        title = nameTop;
    } else if (!blockName.isEmpty()) {
        title = blockName;
    }

    QString prefix;
    if (!code.isEmpty()) {
        prefix = code;
        if (!sheet.isEmpty()) prefix += QStringLiteral(" л.%1").arg(sheet);
    }

    QString mainPart;
    if (!prefix.isEmpty() && !title.isEmpty()) {
        mainPart = QStringLiteral("%1 — %2").arg(prefix, clip(title, 68));
    } else if (!title.isEmpty()) {
        mainPart = clip(title, 76);
    } else if (!prefix.isEmpty()) {
        mainPart = prefix;
    }

    QStringList meta;
    if (!ext.isEmpty()) meta << ext;
    if (plotId > 0) meta << QStringLiteral("#%1").arg(plotId);
    if (projId == -1) {
        meta << tr("База шаблонов #-1");
    } else if (projId > 0) {
        meta << (projName.isEmpty()
                     ? tr("пр. #%1").arg(projId)
                     : tr("пр. #%1 «%2»").arg(projId).arg(clip(projName, 28)));
    }

    if (!mainPart.isEmpty()) {
        return meta.isEmpty()
            ? QStringLiteral("«%1»").arg(mainPart)
            : QStringLiteral("«%1» (%2)").arg(mainPart, meta.join(QStringLiteral(", ")));
    }
    if (plotId > 0) {
        return projId > 0
            ? tr("документ #%1 (пр. #%2)").arg(plotId).arg(projId)
            : tr("документ #%1").arg(plotId);
    }
    return QString();
}

QString AiChatSessionPane::formatProjectLabel(int projectId, const QJsonObject &fallbackObj)
{
    if (projectId == -1) {
        return tr("«База шаблонов» (#-1)");
    }
    QString name;
    if (projectId > 0) {
        AiHostProjectInfo projInfo;
        if (AiHostRegistry::host()->getProjectInfo(projectId, projInfo)) {
            name = projInfo.shortName.trimmed();
            if (name.isEmpty()) name = projInfo.name.trimmed();
        }
    }
    if (name.isEmpty()) name = fallbackObj.value("project_name").toString().trimmed();
    if (name.isEmpty()) name = fallbackObj.value("short_name").toString().trimmed();
    if (name.size() > 54) name = name.left(53) + QStringLiteral("…");

    if (!name.isEmpty() && projectId > 0) {
        return QStringLiteral("«%1» (#%2)").arg(name).arg(projectId);
    }
    if (!name.isEmpty()) {
        return QStringLiteral("«%1»").arg(name);
    }
    return projectId > 0 ? tr("проект #%1").arg(projectId) : QString();
}

QString AiChatSessionPane::formatToolTarget(const QString &toolName, const QJsonObject &args, const QJsonObject &resObj)
{
    auto clip = [](QString s, int maxLen) -> QString {
        s = s.simplified();
        if (s.size() > maxLen) s = s.left(maxLen - 1) + QStringLiteral("…");
        return s;
    };

    const int plotId = args.value("plot_id").toInt(0);
    const int projectId = args.value("project_id").toInt(0);

    if (toolName == "read_document_content" || toolName == "inspect_document_images") {
        QString target = plotId > 0
            ? formatPlotLabel(plotId, resObj)
            : QFileInfo(args.value("file_path").toString()).fileName();
        QStringList rangeParts;
        const int off = args.value("offset_chars").toInt(0);
        if (off > 0) rangeParts << tr("с %1 симв.").arg(off);
        const int startPg = args.value("start_page").toInt(0);
        const int maxPg = args.value("max_pages").toInt(0);
        if (startPg > 1 || (toolName == "inspect_document_images" && startPg >= 1)) {
            const int endPg = maxPg > 0 ? (startPg + maxPg - 1) : startPg;
            rangeParts << (endPg > startPg ? tr("стр. %1–%2").arg(startPg).arg(endPg) : tr("стр. %1").arg(startPg));
        }
        if (!rangeParts.isEmpty()) {
            target += QStringLiteral(" [%1]").arg(rangeParts.join(QStringLiteral(", ")));
        }
        return target;
    }

    if (toolName == "get_plot_details" || toolName == "export_plot_file" ||
        toolName == "open_plot_in_editor" || toolName == "update_plot_metadata" ||
        toolName == "add_plot_comment") {
        return formatPlotLabel(plotId, resObj);
    }

    if (toolName == "edit_word_document" || toolName == "review_word_document" ||
        toolName == "inspect_word_structure" || toolName == "convert_to_pdf" ||
        toolName == "edit_excel_document" ||
        toolName == "inspect_dwg" || toolName == "audit_dwg" ||
        toolName == "render_dwg_preview" || toolName == "render_dwg_region" ||
        toolName == "query_dwg_spatial" || toolName == "convert_cad_bim" ||
        toolName == "analyze_mep_network" || toolName == "extract_dwg_boq" || toolName == "modify_dwg_geometry" ||
        toolName == "edit_dwg_attributes" || toolName == "replace_dwg_text" ||
        toolName == "fix_dwg_layers" || toolName == "audit_purge_dwg" ||
        toolName == "manage_dwg_layer_state") {
        QString target = plotId > 0
            ? formatPlotLabel(plotId, resObj)
            : QFileInfo(args.value("file_path").toString()).fileName();
        const QString lay = args.value("layout").toString().trimmed();
        if (!lay.isEmpty()) target += tr(" [лист «%1»]").arg(lay);
        return target;
    }

    if (toolName == "write_workspace_file") {
        QString target = args.value("file_path").toString().trimmed();
        if (target.isEmpty()) target = args.value("output_path").toString().trimmed();
        return tr("Записать файл в рабочую папку: %1").arg(QDir::toNativeSeparators(target));
    }

    if (toolName == "run_autocad_script") {
        const QString src = QFileInfo(args.value("file_path").toString()).fileName();
        const QString out = QFileInfo(args.value("output_path").toString()).fileName();
        QString target = tr("Скрипт AutoCAD Core Console");
        if (!src.isEmpty()) target += tr(" для %1").arg(src);
        if (!out.isEmpty()) target += tr(" → %1").arg(out);
        return target;
    }

    if (toolName == QLatin1String("manage_dwg_plot_style")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString p = act == QLatin1String("inspect")
            ? args.value(QStringLiteral("file_path")).toString()
            : args.value(QStringLiteral("output_path")).toString();
        return tr("Стили печати .ctb/.stb: %1").arg(QFileInfo(p).fileName());
    }
    if (toolName == QLatin1String("package_dwg_etransmit")) {
        const QString zip = QFileInfo(args.value(QStringLiteral("output_zip_path")).toString()).fileName();
        return tr("ETRANSMIT-пакет%1").arg(zip.isEmpty() ? QString() : QStringLiteral(" → ") + zip);
    }
    if (toolName == QLatin1String("manage_dwg_tables")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString nm = args.value(QStringLiteral("name")).toString().trimmed();
        const QString f = QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName();
        return tr("Таблицы DWG (%1): %2 %3").arg(act, f, nm).trimmed();
    }
    if (toolName == QLatin1String("extract_dwg_data")) {
        const QString f = QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName();
        const QString csv = QFileInfo(args.value(QStringLiteral("output_csv_path")).toString()).fileName();
        return tr("Извлечение данных DWG: %1%2").arg(f, csv.isEmpty() ? QString() : QStringLiteral(" → ") + csv);
    }
    if (toolName == QLatin1String("wblock_export_dwg")) {
        return tr("WBLOCK: %1 → %2")
            .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName(),
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("inspect_cad_pattern")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString p = act == QLatin1String("export")
            ? args.value(QStringLiteral("output_path")).toString()
            : args.value(QStringLiteral("file_path")).toString();
        return tr("Шаблоны .lin/.pat: %1").arg(QFileInfo(p).fileName());
    }

    if (toolName == "save_local_file") {
        const QString srcFile = QFileInfo(args.value("file_path").toString()).fileName();
        const QString targetPath = QDir::toNativeSeparators(args.value("target_path").toString());
        return tr("Сохранить файл «%1» в прикреплённую папку: %2").arg(srcFile, targetPath);
    }

    if (toolName == "load_document_file") {
        const QString fname = QFileInfo(args.value("file_path").toString()).fileName();
        if (plotId > 0) {
            return tr("новая версия %1 ← «%2»").arg(formatPlotLabel(plotId), fname);
        }
        return tr("«%1» → %2").arg(fname, formatProjectLabel(projectId));
    }

    if (toolName == "search_documents") {
        QString q = clip(args.value("query").toString(), 48);
        const QString ext = args.value("extension").toString().trimmed();
        QString res = q.isEmpty() ? QString() : QStringLiteral("«%1»").arg(q);
        if (!ext.isEmpty()) res += QStringLiteral(" (.%1)").arg(ext);
        return res;
    }

    if (toolName == "list_projects") {
        const QString q = clip(args.value("query").toString(), 48);
        return q.isEmpty() ? tr("все активные") : QStringLiteral("«%1»").arg(q);
    }

    if (toolName == "list_plots") {
        QStringList parts;
        const QString pLbl = formatProjectLabel(projectId, resObj);
        if (!pLbl.isEmpty()) parts << pLbl;
        const QString sec = args.value("section").toString().trimmed();
        if (!sec.isEmpty()) parts << tr("раздел «%1»").arg(sec);
        const QString q = clip(args.value("query").toString(), 36);
        if (!q.isEmpty()) parts << tr("поиск «%1»").arg(q);
        return parts.join(QStringLiteral(", "));
    }

    if (toolName == "get_project_details" || toolName == "list_project_consist" ||
        toolName == "list_technical_specs" || toolName == "list_approvals" ||
        toolName == "get_project_knowledge" || toolName == "update_project_knowledge") {
        return formatProjectLabel(projectId, resObj);
    }

    if (toolName == "audit_project_title_blocks") {
        QString s = formatProjectLabel(projectId, resObj);
        const QString sec = args.value("section").toString().trimmed();
        if (!sec.isEmpty()) s += tr(", раздел «%1»").arg(sec);
        return s;
    }

    if (toolName == "list_tasks") {
        QStringList parts;
        if (projectId > 0) parts << formatProjectLabel(projectId);
        parts << (args.value("only_open").toBool(true) ? tr("открытые") : tr("все"));
        return parts.join(QStringLiteral(", "));
    }

    if (toolName == "list_correspondence") {
        QString s = formatProjectLabel(projectId);
        const QString dir = args.value("direction").toString("both");
        if (dir == "in") s += tr(" (входящие)");
        else if (dir == "out") s += tr(" (исходящие)");
        return s;
    }

    if (toolName == "list_project_emails") {
        QString s = formatProjectLabel(projectId);
        const QString q = clip(args.value("query").toString(), 36);
        if (!q.isEmpty()) s += QStringLiteral(", «%1»").arg(q);
        return s;
    }

    if (toolName == "list_contracts") {
        return projectId > 0 ? formatProjectLabel(projectId) : tr("все договоры");
    }

    if (toolName == "list_users" || toolName == "list_customers") {
        const QString q = clip(args.value("query").toString(), 44);
        return q.isEmpty() ? tr("весь справочник") : QStringLiteral("«%1»").arg(q);
    }

    if (toolName == "list_document_tree_types") {
        QStringList parts;
        if (projectId != 0) parts << formatProjectLabel(projectId);
        const QString q = clip(args.value("query").toString(), 36);
        if (!q.isEmpty()) parts << QStringLiteral("«%1»").arg(q);
        return parts.join(QStringLiteral(", "));
    }

    if (toolName == "extract_dwg_spec_data") {
        if (plotId > 0) return formatPlotLabel(plotId);
        if (projectId > 0) {
            QString s = formatProjectLabel(projectId);
            const QString sec = args.value("section").toString().trimmed();
            if (!sec.isEmpty()) s += tr(", раздел «%1»").arg(sec);
            return s;
        }
        return QFileInfo(args.value("dwg_path").toString()).fileName();
    }

    if (toolName == "build_project_package_from_twin") {
        const QString dir = QFileInfo(args.value("output_dir").toString()).fileName();
        return dir.isEmpty() ? QStringLiteral("пакет DWG/IFC/PDF") : dir;
    }

    if (toolName == "create_dwg_drawing" || toolName == "build_dwg_drawing" ||
        toolName == "build_dwg_from_twin" ||
        toolName == "project_2d_elevations_and_sections" ||
        toolName == "build_gost_docx" || toolName == "build_gost_xlsx" ||
        toolName == "build_excel_pro" || toolName == "generate_iul_docx" ||
        toolName == "assemble_expertise_booklet" || toolName == "build_expertise_response_docx") {
        QStringList parts;
        const QString nm = clip(!args.value("title").toString().trimmed().isEmpty()
                                    ? args.value("title").toString()
                                    : args.value("name").toString(), 48);
        if (!nm.isEmpty()) parts << QStringLiteral("«%1»").arg(nm);
        if (projectId > 0) parts << (QStringLiteral("→ ") + formatProjectLabel(projectId));
        return parts.join(QStringLiteral(" "));
    }

    if (toolName == "generate_word_from_template" || toolName == "generate_excel_from_template") {
        const int tplId = args.value("template_plot_id").toInt(0);
        const int upPid = args.value("upload_project_id").toInt(0);
        QString s = tplId > 0
            ? tr("шаблон %1").arg(formatPlotLabel(tplId))
            : tr("шаблон «%1»").arg(QFileInfo(args.value("template_path").toString()).fileName());
        if (upPid > 0) s += QStringLiteral(" → ") + formatProjectLabel(upPid);
        return s;
    }

    if (toolName == "batch_update_plots_metadata") {
        return tr("%1 документов").arg(args.value("updates").toArray().size());
    }

    if (toolName == "send_user_message") {
        QStringList recips;
        for (const QJsonValue &rv : args.value("recipients").toArray()) {
            const QString s = rv.toString().trimmed();
            if (!s.isEmpty()) recips << s;
        }
        const QString single = args.value("user_login").toString().trimmed();
        if (!single.isEmpty() && !recips.contains(single, Qt::CaseInsensitive)) recips << single;
        return recips.isEmpty() ? QString() : clip(recips.join(QStringLiteral(", ")), 56);
    }

    if (toolName == "get_db_schema_overview") {
        const QString vn = args.value("view_name").toString().trimmed();
        const QString flt = args.value("filter").toString().trimmed();
        if (!vn.isEmpty()) return vn;
        if (!flt.isEmpty()) return QStringLiteral("«%1»").arg(flt);
        return tr("список представлений");
    }

    if (toolName == "run_readonly_sql") {
        const QString sql = args.value("sql").toString().simplified();
        static const QRegularExpression fromRe(R"(\bFROM\s+([A-Za-z0-9_\.]+))", QRegularExpression::CaseInsensitiveOption);
        const auto m = fromRe.match(sql);
        if (m.hasMatch()) {
            return tr("выборка по %1").arg(m.captured(1));
        }
        return clip(sql, 48);
    }

    if (toolName == "open_ui_view") {
        static const QHash<QString, QString> kViewNames = {
            {"projects", "Проекты"}, {"plot_list", "Документы проекта"}, {"consist", "Состав проекта"},
            {"tasks", "Задачи"}, {"planning", "Планирование"}, {"approvals", "Согласования"},
            {"technical_specs", "Технические условия"}, {"mails", "Почта"}, {"bim", "ТИМ / BIM"}
        };
        const QString v = args.value("view").toString().trimmed().toLower();
        QString s = kViewNames.value(v, v);
        if (projectId > 0) s += QStringLiteral(" · ") + formatProjectLabel(projectId);
        return s;
    }

    if (toolName == "get_project_card" || toolName == "update_project_card" ||
        toolName == "list_planning_deadlines") {
        return formatProjectLabel(projectId);
    }

    if (toolName == "create_correspondence" || toolName == "update_correspondence") {
        const QString dir = args.value("direction").toString().trimmed().toLower();
        const QString dirLbl = (dir == "out") ? tr("исх.") : (dir == "in" ? tr("вх.") : QString());
        const QString num = args.value("num").toString().trimmed();
        const int lid = args.value("letter_id").toInt(0);
        QStringList p;
        if (lid > 0) p << QStringLiteral("#%1").arg(lid);
        if (!dirLbl.isEmpty()) p << dirLbl;
        if (!num.isEmpty()) p << QStringLiteral("№%1").arg(num);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "create_task" || toolName == "update_task") {
        const int tid = args.value("task_id").toInt(0);
        const QString ttl = clip(args.value("title").toString(), 44);
        QStringList p;
        if (tid > 0) p << QStringLiteral("#%1").arg(tid);
        if (!ttl.isEmpty()) p << QStringLiteral("«%1»").arg(ttl);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "manage_planning_deadline") {
        const QString act = args.value("action").toString().trimmed();
        const QString nm = clip(args.value("name").toString(), 40);
        QStringList p;
        if (!act.isEmpty()) p << act;
        if (!nm.isEmpty()) p << QStringLiteral("«%1»").arg(nm);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "create_technical_spec" || toolName == "update_technical_spec" ||
        toolName == "add_technical_spec_history" || toolName == "delete_technical_spec") {
        const int tsid = args.value("techspec_id").toInt(0);
        const QString nm = clip(args.value("tu_name").toString().isEmpty()
                                    ? args.value("date_num").toString()
                                    : args.value("tu_name").toString(), 44);
        QStringList p;
        if (tsid > 0) p << tr("ТУ #%1").arg(tsid);
        if (!nm.isEmpty()) p << QStringLiteral("«%1»").arg(nm);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "index_project_archive") {
        return formatProjectLabel(projectId, resObj);
    }

    if (toolName == "search_archive_content") {
        QString q = clip(args.value("query").toString(), 48);
        QString res = q.isEmpty() ? QString() : QStringLiteral("«%1»").arg(q);
        if (projectId > 0) res += QStringLiteral(" · ") + formatProjectLabel(projectId);
        return res;
    }

    if (toolName == "parse_expertise_remarks") {
        QString target = plotId > 0
            ? formatPlotLabel(plotId, resObj)
            : QFileInfo(args.value("file_path").toString()).fileName();
        if (projectId > 0) target += QStringLiteral(" · ") + formatProjectLabel(projectId);
        return target;
    }

    if (toolName == "batch_create_remark_tasks") {
        return tr("%1 заданий → %2")
            .arg(args.value("tasks").toArray().size())
            .arg(formatProjectLabel(projectId));
    }

    if (toolName == "create_project_consist") {
        const QString mode = args.value("mode").toString().trimmed();
        QStringList p;
        if (mode == QLatin1String("copy_from_project") || args.value("source_project_id").toInt(0) > 0) {
            const int spid = args.value("source_project_id").toInt(0);
            p << (spid > 0 ? tr("копия из %1").arg(formatProjectLabel(spid)) : tr("копия из другого проекта"));
        } else {
            const QString tname = clip(args.value("template_name").toString(), 36);
            const int tid = args.value("template_id").toInt(0);
            if (!tname.isEmpty()) p << tr("шаблон «%1»").arg(tname);
            else if (tid > 0) p << tr("шаблон #%1").arg(tid);
            else p << tr("из шаблона");
        }
        if (projectId > 0) p << QStringLiteral("→ ") + formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "create_consist_volume" || toolName == "update_consist_volume" ||
        toolName == "delete_consist_volume" || toolName == "generate_consist_front_pages") {
        const int vid = args.value("volume_id").toInt(0);
        const QString nm = clip(args.value("part_name").toString(), 42);
        QStringList p;
        if (vid > 0) p << tr("том #%1").arg(vid);
        if (!nm.isEmpty()) p << QStringLiteral("«%1»").arg(nm);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "create_approval" || toolName == "update_approval" || toolName == "delete_approval") {
        const int aid = args.value("approval_id").toInt(0);
        const QString subj = clip(args.value("agreement_subject").toString(), 42);
        QStringList p;
        if (aid > 0) p << tr("согл. #%1").arg(aid);
        if (!subj.isEmpty()) p << QStringLiteral("«%1»").arg(subj);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "get_contract_details" || toolName == "create_contract" ||
        toolName == "update_contract" || toolName == "manage_contract_stage") {
        const int cid = args.value("contract_id").toInt(0);
        const QString numb = args.value("numb").toString().trimmed();
        QStringList p;
        if (cid > 0) p << tr("договор #%1").arg(cid);
        if (!numb.isEmpty()) p << tr("№%1").arg(numb);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "web_search" || toolName == "search_web_images") {
        QString q = clip(args.value("query").toString(), 48);
        const QString site = args.value("site").toString().trimmed();
        QString s = q.isEmpty() ? QString() : QStringLiteral("«%1»").arg(q);
        if (!site.isEmpty()) s += QStringLiteral(" (site:%1)").arg(site);
        return s;
    }

    if (toolName == "fetch_web_page") {
        return clip(args.value("url").toString().trimmed(), 60);
    }

    if (toolName == "engineering_calc") {
        const QString mode = args.value("mode").toString().trimmed();
        if (!args.value("expression").toString().trimmed().isEmpty()) {
            return clip(args.value("expression").toString().trimmed(), 48);
        }
        if (!args.value("formula").toString().trimmed().isEmpty()) {
            return args.value("formula").toString().trimmed();
        }
        if (!args.value("from_unit").toString().isEmpty() && !args.value("to_unit").toString().isEmpty()) {
            return tr("%1 → %2").arg(args.value("from_unit").toString(), args.value("to_unit").toString());
        }
        if (!args.value("items").toArray().isEmpty()) {
            return tr("таблица (%1 поз.)").arg(args.value("items").toArray().size());
        }
        return mode;
    }

    if (toolName == "audit_normative_references") {
        if (plotId > 0) return formatPlotLabel(plotId, resObj);
        const QString fp = args.value("file_path").toString().trimmed();
        if (!fp.isEmpty()) return QFileInfo(fp).fileName();
        return tr("текст");
    }

    if (toolName == "compare_document_versions") {
        if (plotId > 0) {
            const int vOld = args.value("version_old").toInt(resObj.value("version_old").toInt(0));
            const int vNew = args.value("version_new").toInt(resObj.value("version_new").toInt(0));
            if (vOld > 0 && vNew > 0) {
                return tr("%1 (v%2 → v%3)").arg(formatPlotLabel(plotId, resObj)).arg(vOld).arg(vNew);
            }
            return formatPlotLabel(plotId, resObj);
        }
        const int pOld = args.value("plot_id_old").toInt(0);
        const int pNew = args.value("plot_id_new").toInt(0);
        if (pOld > 0 && pNew > 0) {
            return tr("#%1 ↔ #%2").arg(pOld).arg(pNew);
        }
        const QString fOld = QFileInfo(args.value("file_path_old").toString()).fileName();
        const QString fNew = QFileInfo(args.value("file_path_new").toString()).fileName();
        if (!fOld.isEmpty() && !fNew.isEmpty()) return tr("%1 ↔ %2").arg(fOld, fNew);
        return QString();
    }

    if (toolName == "inspect_pdf_booklet") {
        if (plotId > 0) return formatPlotLabel(plotId, resObj);
        return QFileInfo(args.value("file_path").toString()).fileName();
    }

    if (toolName == "merge_pdf_files" || toolName == "merge_word_documents" || toolName == "merge_excel_specs") {
        return tr("источников: %1").arg(args.value("sources").toArray().size());
    }

    if (toolName == "list_bim_models") {
        return formatProjectLabel(projectId, resObj);
    }

    if (toolName == "get_bim_details") {
        const int bid = args.value("bim_id").toInt(0);
        return bid > 0 ? tr("BIM #%1").arg(bid) : formatProjectLabel(projectId, resObj);
    }

    if (toolName == "ask_user_options") {
        const QString q = clip(args.value("question").toString(), 56);
        return q.isEmpty() ? QString() : QStringLiteral("«%1»").arg(q);
    }

    return QString();
}

QString AiChatSessionPane::formatToolOutcome(const QString &toolName, const QJsonObject &, const QJsonObject &resObj)
{
    if (resObj.isEmpty()) return QString();

    if (toolName == "read_document_content") {
        const int totalPages = resObj.value("total_pages").toInt(0);
        const int scannedPages = resObj.value("scanned_pages").toInt(0);
        const int visSent = resObj.value("vision_images_sent").toInt(0);
        const int retChars = resObj.value("returned_chars").toInt(0);
        const int totChars = resObj.value("total_chars").toInt(0);
        const bool trunc = resObj.value("truncated").toBool(false);
        QStringList p;
        if (totalPages > 0) {
            const int readPages = resObj.value("pages").toArray().size();
            p << (readPages > 0 && readPages < totalPages
                      ? tr("%1 из %2 стр.").arg(readPages).arg(totalPages)
                      : tr("%1 стр.").arg(totalPages));
            if (scannedPages > 0) p << (visSent > 0 ? tr("скан · Vision %1").arg(visSent) : tr("скан · OCR"));
        } else if (retChars > 0) {
            p << (totChars > retChars
                      ? tr("%1 из %2 симв.").arg(retChars).arg(totChars)
                      : tr("%1 симв.").arg(retChars));
        }
        if (trunc) p << tr("есть продолжение");
        return p.join(QStringLiteral(", "));
    }

    if (toolName == "inspect_document_images") {
        const int cnt = resObj.value("rendered_pages").toInt(0);
        const int tot = resObj.value("total_pages").toInt(0);
        if (cnt > 0) {
            return tot > cnt ? tr("%1 из %2 стр.").arg(cnt).arg(tot) : tr("%1 стр.").arg(cnt);
        }
        return QString();
    }

    if (toolName == "search_documents" || toolName == "list_plots" || toolName == "list_projects") {
        const int matched = resObj.value("total_matched").toInt(-1);
        const int returned = resObj.value("returned").toInt(resObj.value("row_count").toInt(-1));
        if (matched >= 0 && returned >= 0 && matched > returned) {
            return tr("показано %1 из %2").arg(returned).arg(matched);
        }
        if (returned >= 0) return tr("найдено %1").arg(returned);
        return QString();
    }

    if (toolName == "list_project_consist") {
        const int vols = resObj.value("volumes_count").toInt(0);
        const int noFp = resObj.value("volumes_without_front_page").toInt(0);
        return noFp > 0
            ? tr("томов: %1, без титульника: %2").arg(vols).arg(noFp)
            : tr("томов: %1").arg(vols);
    }

    if (toolName == "list_technical_specs") {
        const int cnt = resObj.value("count").toInt(0);
        const int exp = resObj.value("expired_tu_count").toInt(0);
        const int rem = resObj.value("with_remarks_count").toInt(0);
        QStringList p;
        p << tr("записей: %1").arg(cnt);
        if (exp > 0) p << tr("просрочено ТУ: %1").arg(exp);
        if (rem > 0) p << tr("замечаний: %1").arg(rem);
        return p.join(QStringLiteral(", "));
    }

    if (toolName == "list_approvals") {
        return tr("записей: %1").arg(resObj.value("count").toInt(0));
    }

    if (toolName == "list_tasks") {
        const int cnt = resObj.value("count").toInt(0);
        const int ov = resObj.value("overdue_count").toInt(0);
        return ov > 0 ? tr("задач: %1, просрочено: %2").arg(cnt).arg(ov) : tr("задач: %1").arg(cnt);
    }

    if (toolName == "list_correspondence") {
        const int inCnt = resObj.value("incoming_count").toInt(0);
        const int outCnt = resObj.value("outgoing_count").toInt(0);
        return tr("вх: %1, исх: %2").arg(inCnt).arg(outCnt);
    }

    if (toolName == "list_correspondence_dictionaries") {
        return tr("типов писем: %1").arg(resObj.value("letter_types").toArray().size());
    }

    if (toolName == "create_correspondence") {
        return tr("письмо #%1%2")
            .arg(resObj.value("letter_id").toInt(0))
            .arg(resObj.value("num").toString().isEmpty() ? QString() : (QStringLiteral(" №") + resObj.value("num").toString()));
    }

    if (toolName == "update_correspondence") {
        return tr("письмо #%1 обновлено").arg(resObj.value("letter_id").toInt(0));
    }

    if (toolName == "get_project_card") {
        return resObj.value("card_exists").toBool()
            ? tr("полей: %1").arg(resObj.value("fields_count").toInt(0))
            : tr("карточка ещё не создана");
    }

    if (toolName == "update_project_card") {
        return tr("обновлено полей: %1").arg(resObj.value("applied_count").toInt(0));
    }

    if (toolName == "create_task") {
        return tr("задание #%1").arg(resObj.value("task_id").toInt(0));
    }

    if (toolName == "update_task") {
        return tr("задание #%1 (%2)").arg(resObj.value("task_id").toInt(0)).arg(resObj.value("effective_status").toString());
    }

    if (toolName == "list_planning_deadlines") {
        return tr("вех: %1, связей: %2")
            .arg(resObj.value("deadlines_count").toInt(0))
            .arg(resObj.value("relations_count").toInt(0));
    }

    if (toolName == "create_technical_spec") {
        return tr("запись ТУ #%1").arg(resObj.value("techspec_id").toInt(0));
    }

    if (toolName == "update_technical_spec") {
        return tr("ТУ #%1 обновлено").arg(resObj.value("techspec_id").toInt(0));
    }

    if (toolName == "add_technical_spec_history") {
        return tr("%1 · %2").arg(resObj.value("type_name").toString(), resObj.value("status_name").toString());
    }

    if (toolName == "delete_technical_spec") {
        return tr("ТУ #%1 удалено").arg(resObj.value("techspec_id").toInt(0));
    }

    if (toolName == "audit_project_title_blocks") {
        return tr("проверено: %1, ошибок: %2, предупр.: %3")
            .arg(resObj.value("checked_plots").toInt(0))
            .arg(resObj.value("error_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0));
    }

    if (toolName == "list_users" || toolName == "list_customers") {
        return tr("найдено %1").arg(resObj.value("returned").toInt(0));
    }

    if (toolName == "run_readonly_sql" || toolName == "list_project_emails" ||
        toolName == "list_contracts" || toolName == "get_db_schema_overview") {
        if (resObj.contains("row_count")) {
            return tr("строк: %1").arg(resObj.value("row_count").toInt(0));
        }
    }

    if (toolName == "get_project_knowledge") {
        if (!resObj.value("exists").toBool()) return tr("пока не заполнена");
        return tr("v%1, %2 симв.").arg(resObj.value("version_num").toInt(1)).arg(resObj.value("content_md").toString().size());
    }

    if (toolName == "update_project_knowledge") {
        if (resObj.value("saved").toBool()) {
            return tr("сохранена v%1").arg(resObj.value("version_num").toInt(1));
        }
    }

    if (toolName == "send_user_message") {
        if (resObj.value("sent").toBool()) {
            return tr("получателей: %1").arg(resObj.value("recipient_count").toInt(0));
        }
        if (resObj.value("dialog_opened").toBool()) {
            return tr("окно открыто");
        }
    }

    if (toolName == "inspect_dwg") {
        QStringList p;
        const QString ver = resObj.value("dwg_version").toString();
        if (!ver.isEmpty()) p << ver;
        p << tr("объектов: %1").arg(resObj.value("total_entities").toInt(0));
        const int ov = resObj.value("overridden_dimensions_count").toInt(0);
        if (ov > 0) p << tr("перебитых размеров: %1").arg(ov);
        if (resObj.value("has_proxies").toBool()) p << tr("есть прокси");
        return p.join(QStringLiteral(", "));
    }

    if (toolName == "audit_dwg") {
        return tr("ошибок: %1, предупр.: %2%3")
            .arg(resObj.value("error_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0))
            .arg(resObj.value("has_proxies").toBool() ? tr(", есть прокси") : QString());
    }

    if (toolName == "render_dwg_preview") {
        return tr("листов: %1").arg(resObj.value("rendered_pages").toInt(0));
    }

    if (toolName == "render_dwg_region") {
        if (!resObj.value("pdf_path").toString().isEmpty()) {
            return tr("векторный PDF (%1 стр.)").arg(resObj.value("page_count").toInt(1));
        }
        return tr("примитивов в узле: %1").arg(resObj.value("entities_drawn").toInt(0));
    }

    if (toolName == "query_dwg_spatial") {
        const QString m = resObj.value("mode").toString();
        if (m == "extract_topology") {
            return tr("помещений: %1, сетей: %2")
                .arg(resObj.value("rooms_count").toInt(0))
                .arg(resObj.value("networks_count").toInt(0));
        }
        if (m == "detect_clashes") {
            return tr("коллизий: %1").arg(resObj.value("clashes_count").toInt(0));
        }
        return tr("найдено объектов: %1").arg(resObj.value("matched_count").toInt(0));
    }

    if (toolName == "diff_dwg_drawings") {
        return tr("+%1 / -%2 / ~%3 (зон: %4)")
            .arg(resObj.value("added_count").toInt(0))
            .arg(resObj.value("deleted_count").toInt(0))
            .arg(resObj.value("moved_count").toInt(0) + resObj.value("modified_geometry_count").toInt(0) +
                 resObj.value("modified_text_or_attr_count").toInt(0))
            .arg(resObj.value("change_zones_count").toInt(0));
    }

    if (toolName == "convert_cad_bim") {
        const QString m = resObj.value("mode").toString();
        if (m == "inspect_ifc") {
            return tr("IFC: этажей %1, помещений %2, элем. %3")
                .arg(resObj.value("storeys_count").toInt(0))
                .arg(resObj.value("spaces_count").toInt(0))
                .arg(resObj.value("total_building_elements").toInt(0));
        }
        return tr("конвертировано в DWG (%1)").arg(m);
    }

    if (toolName == "coordinate_project_drawings") {
        return tr("разделов: %1, коллизий: %2")
            .arg(resObj.value("disciplines_count").toInt(0))
            .arg(resObj.value("total_clashes").toInt(0));
    }

    if (toolName == "analyze_mep_network") {
        return tr("участков: %1, длина: %2 м (предупр.: %3)")
            .arg(resObj.value("branches_count").toInt(0))
            .arg(QString::number(resObj.value("total_design_length_m").toDouble(0.0), 'f', 1))
            .arg(resObj.value("warnings_count").toInt(0));
    }

    if (toolName == "publish_dwg_album") {
        return tr("PDF-альбом: %1 стр. (%2 прив. А4)")
            .arg(resObj.value("total_pages").toInt(0))
            .arg(QString::number(resObj.value("total_a4_equivalent").toDouble(0.0), 'f', 1));
    }

    if (toolName == "extract_dwg_boq") {
        return tr("позиций ГОСТ 21.110: %1, помещ.: %2")
            .arg(resObj.value("total_spec_positions").toInt(0))
            .arg(resObj.value("rooms_count").toInt(0));
    }

    if (toolName == "build_project_package_from_twin") {
        return tr("листов: %1, синхр.: %2")
            .arg(resObj.value("sheets_count").toInt(0))
            .arg(resObj.value("sync_status").toString());
    }

    if (toolName == "build_dwg_drawing" || toolName == "build_dwg_from_twin" ||
        toolName == "project_2d_elevations_and_sections") {
        return tr("объектов: %1, листов ГОСТ: %2")
            .arg(resObj.value("model_entities_count").toInt(0))
            .arg(resObj.value("sheets_created").toArray().size());
    }

    if (toolName == "modify_dwg_geometry") {
        return tr("+%1 / изм. %2 / удалено %3")
            .arg(resObj.value("added_count").toInt(0) + resObj.value("copied_count").toInt(0))
            .arg(resObj.value("transformed_count").toInt(0) + resObj.value("properties_changed_count").toInt(0))
            .arg(resObj.value("deleted_count").toInt(0));
    }

    if (toolName == "edit_dwg_attributes") {
        return tr("изменено атрибутов: %1").arg(resObj.value("changes_count").toInt(0));
    }

    if (toolName == "replace_dwg_text") {
        return tr("замен: %1 (объектов: %2)")
            .arg(resObj.value("replacements_applied").toInt(0))
            .arg(resObj.value("modified_entities").toInt(0));
    }

    if (toolName == "fix_dwg_layers") {
        return tr("перенесено: %1, ByLayer: %2, очищено слоёв: %3")
            .arg(resObj.value("entities_moved").toInt(0))
            .arg(resObj.value("entities_set_bylayer").toInt(0))
            .arg(resObj.value("layers_purged").toInt(0));
    }

    if (toolName == "audit_purge_dwg") {
        const qint64 oldSz = resObj.value("original_size_bytes").toVariant().toLongLong();
        const qint64 newSz = resObj.value("cleaned_size_bytes").toVariant().toLongLong();
        if (oldSz > 0 && newSz > 0) {
            return tr("%1 → %2 КБ").arg(oldSz / 1024).arg(newSz / 1024);
        }
        return QString();
    }

    if (toolName == "index_project_archive") {
        return tr("проиндексировано: %1 (всего в индексе: %2)")
            .arg(resObj.value("indexed_plots_now").toInt(0) + resObj.value("correspondence_indexed").toInt(0))
            .arg(resObj.value("total_indexed_in_project").toInt(0));
    }

    if (toolName == "search_archive_content") {
        return tr("совпадений: %1%2")
            .arg(resObj.value("hits_count").toInt(0))
            .arg(resObj.value("used_fts5").toBool() ? tr(" (FTS5)") : QString());
    }

    if (toolName == "parse_expertise_remarks") {
        return tr("выделено замечаний: %1").arg(resObj.value("remarks_count").toInt(0));
    }

    if (toolName == "batch_create_remark_tasks") {
        return tr("создано заданий: %1").arg(resObj.value("created_count").toInt(0));
    }

    if (toolName == "build_expertise_response_docx") {
        return tr("ответов в таблице: %1").arg(resObj.value("remarks_written").toInt(0));
    }

    if (toolName == "generate_consist_front_pages") {
        return tr("титульных листов: %1").arg(resObj.value("generated_count").toInt(0));
    }

    if (toolName == "get_contract_details") {
        return tr("этапов: %1, актов: %2, счетов: %3")
            .arg(resObj.value("stages_count").toInt(0))
            .arg(resObj.value("acts_count").toInt(0))
            .arg(resObj.value("invoices_count").toInt(0));
    }

    if (toolName == "web_search" || toolName == "search_web_images") {
        const int cnt = resObj.contains("results_count")
            ? resObj.value("results_count").toInt(0)
            : resObj.value("count").toInt(resObj.value("results").toArray().size());
        const int dl = resObj.value("downloaded_count").toInt(0);
        const QString prov = resObj.value("provider").toString();
        if (dl > 0) {
            return tr("найдено: %1, скачано: %2 (%3)").arg(cnt).arg(dl).arg(prov);
        }
        return tr("найдено: %1 (%2)").arg(cnt).arg(prov);
    }

    if (toolName == "fetch_web_page") {
        if (resObj.value("is_image").toBool()) {
            return tr("изображение %1×%2").arg(resObj.value("width").toInt(0)).arg(resObj.value("height").toInt(0));
        }
        return tr("%1 симв.").arg(resObj.value("returned_chars").toInt(0));
    }

    if (toolName == "engineering_calc") {
        if (resObj.contains("formatted")) return resObj.value("formatted").toString();
        if (resObj.contains("grand_total_with_vat")) {
            return tr("итого: %1 (расхождений: %2)")
                .arg(resObj.value("grand_total_with_vat").toDouble())
                .arg(resObj.value("row_discrepancies_count").toInt(0));
        }
        if (resObj.contains("value")) return QString::number(resObj.value("value").toDouble(), 'g', 10);
        if (resObj.contains("I_a")) return tr("I = %1 А").arg(resObj.value("I_a").toDouble());
        return tr("рассчитано");
    }

    if (toolName == "audit_normative_references") {
        return tr("норм: %1, устаревших: %2, предупр.: %3")
            .arg(resObj.value("total_found").toInt(0))
            .arg(resObj.value("outdated_count").toInt(0))
            .arg(resObj.value("legacy_warning_count").toInt(0));
    }

    if (toolName == "compare_document_versions") {
        if (resObj.value("identical").toBool()) return tr("идентичны");
        if (resObj.contains("total_changes")) return tr("изменений: %1").arg(resObj.value("total_changes").toInt(0));
        if (resObj.contains("total_cell_changes")) return tr("изменено ячеек: %1").arg(resObj.value("total_cell_changes").toInt(0));
        return tr("+%1 / −%2 стр.")
            .arg(resObj.value("added_lines").toInt(0))
            .arg(resObj.value("removed_lines").toInt(0));
    }

    if (toolName == "inspect_pdf_booklet") {
        return tr("стр.: %1, сканов: %2, пустых: %3, предупр.: %4")
            .arg(resObj.value("total_pages").toInt(0))
            .arg(resObj.value("scanned_pages_count").toInt(0))
            .arg(resObj.value("blank_pages_count").toInt(0))
            .arg(resObj.value("warnings_count").toInt(0));
    }

    if (toolName == "merge_pdf_files") {
        return tr("сшито стр.: %1 из %2 файлов")
            .arg(resObj.value("total_pages").toInt(0))
            .arg(resObj.value("sources_merged").toInt(0));
    }

    if (toolName == "merge_word_documents") {
        return tr("объединено документов: %1").arg(resObj.value("documents_merged").toInt(0));
    }

    if (toolName == "convert_to_pdf") {
        return tr("PDF готов, стр.: %1").arg(resObj.value("page_count").toInt(0));
    }
    if (toolName == "audit_excel_formulas") {
        return tr("формул: %1, ошибок: %2, преж.: %3")
            .arg(resObj.value("formulas_checked").toInt(0))
            .arg(resObj.value("error_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0));
    }
    if (toolName == "build_excel_pro" || toolName == "merge_excel_specs") {
        return tr("листов: %1, формул: %2")
            .arg(resObj.value("sheet_count").toInt(1))
            .arg(resObj.value("formulas_written").toInt(0));
    }
    if (toolName == "generate_iul_docx") {
        return tr("файлов в ИУЛ: %1").arg(resObj.value("files_certified").toInt(0));
    }
    if (toolName == "assemble_expertise_booklet") {
        return resObj.value("traffic_label").toString();
    }
    if (toolName == "audit_project_consistency") {
        return tr("критичных: %1, замечаний: %2")
            .arg(resObj.value("critical_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0));
    }
    if (toolName == "list_staff_availability") {
        return tr("сотрудников: %1, в отпуске: %2")
            .arg(resObj.value("staff_count").toInt(0))
            .arg(resObj.value("on_vacation_today_count").toInt(0));
    }

    if (toolName == "inspect_word_structure") {
        return tr("элементов: %1, разделов: %2, таблиц: %3")
            .arg(resObj.value("total_body_elements").toInt(0))
            .arg(resObj.value("outline").toArray().size())
            .arg(resObj.value("tables").toArray().size());
    }

    if (toolName == "list_bim_models") {
        const int cnt = resObj.value("count").toInt(0);
        const int rem = resObj.value("with_remarks_count").toInt(0);
        return rem > 0 ? tr("моделей: %1, с замечаниями: %2").arg(cnt).arg(rem) : tr("моделей: %1").arg(cnt);
    }

    if (toolName == "get_bim_details") {
        if (resObj.contains("help_entries_count")) return tr("справок: %1").arg(resObj.value("help_entries_count").toInt(0));
        return tr("инструкций: %1").arg(resObj.value("help_texts_count").toInt(0));
    }

    if (toolName == "audit_ifc_model") {
        return tr("оценка %1/100 · ошибок: %2, предупреждений: %3")
            .arg(resObj.value("readiness_score").toInt(0))
            .arg(resObj.value("error_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0));
    }

    if (toolName == "extract_ifc_boq") {
        return tr("элементов: %1, помещений: %2 (%3 м²)")
            .arg(resObj.value("total_elements").toInt(0))
            .arg(resObj.value("rooms_count").toInt(0))
            .arg(resObj.value("total_room_area_m2").toDouble(0.0), 0, 'f', 1);
    }

    if (toolName == "diff_ifc_models") {
        return tr("+%1 / −%2 / ~%3 элементов")
            .arg(resObj.value("added_count").toInt(0))
            .arg(resObj.value("deleted_count").toInt(0))
            .arg(resObj.value("modified_count").toInt(0));
    }

    if (toolName == "build_ifc_from_twin") {
        return tr("IFC4: элементов %1, этажей %2, помещений %3")
            .arg(resObj.value("total_element_count").toInt(0))
            .arg(resObj.value("storey_count").toInt(0))
            .arg(resObj.value("space_count").toInt(0));
    }

    if (toolName == "save_project_twin") {
        if (resObj.contains("minimal_example")) {
            return tr("Схема Building IR v1");
        }
        return tr("Двойник сохранён: этажей %1, стен %2, помещений %3")
            .arg(resObj.value("levels_count").toInt(0))
            .arg(resObj.value("walls_count").toInt(0))
            .arg(resObj.value("rooms_count").toInt(0));
    }

    if (toolName == "slice_ifc_to_dwg") {
        return tr("2D-нарезка: планов %1, разрезов %2, фасадов %3")
            .arg(resObj.value("sliced_plans_count").toInt(0))
            .arg(resObj.value("sliced_sections_count").toInt(0))
            .arg(resObj.value("sliced_facades_count").toInt(0));
    }

    if (toolName == "render_ifc_views") {
        return tr("3D-рендеров: %1 (элементов: %2)")
            .arg(resObj.value("rendered_count").toInt(0))
            .arg(resObj.value("element_count").toInt(0));
    }

    if (toolName == "build_cad_3d") {
        const QString mode = resObj.value("mode").toString();
        if (mode == QLatin1String("capabilities") || resObj.contains("native_parametric_engine")) {
            const bool extAvail = resObj.value("external_brep_adapter").toObject().value("available").toBool(false);
            return extAvail ? tr("3D CAD: встроенное ядро + внешний B-Rep") : tr("3D CAD: встроенное параметрическое ядро");
        }
        return tr("3D-модель: деталей %1, треугольников %2, файлов %3")
            .arg(resObj.value("parts_count").toInt(0))
            .arg(resObj.value("total_triangles").toInt(0))
            .arg(resObj.value("generated_files").toArray().size());
    }

    if (toolName == "audit_bim_registry") {
        return tr("моделей: %1, без справки: %2, с замечаниями: %3")
            .arg(resObj.value("bim_models_count").toInt(0))
            .arg(resObj.value("models_without_mge_help_count").toInt(0))
            .arg(resObj.value("models_with_remarks_or_negative_count").toInt(0));
    }

    if (toolName == "ask_user_options") {
        return tr("вариантов: %1").arg(resObj.value("options").toArray().size());
    }

    if (toolName == "list_document_tree_types") {
        const int cnt = resObj.value("count").toInt(0);
        const QString tn = resObj.value("tree_name").toString().trimmed();
        return tn.isEmpty()
            ? tr("веток: %1").arg(cnt)
            : tr("веток: %1 (дерево «%2»)").arg(cnt).arg(tn);
    }

    if (toolName == "create_document_version" ||
        (toolName == "load_document_file" && resObj.value("mode").toString() == QLatin1String("new_document_version"))) {
        return tr("новая версия %1 → %2 (#%3)")
            .arg(resObj.value("old_version_int").toString(),
                 resObj.value("new_version_int").toString())
            .arg(resObj.value("new_plot_id").toInt(0));
    }

    return QString();
}

QString AiChatSessionPane::describeAction(const QString &toolName, const QJsonObject &args)
{
    auto formatVersionPreview = [](int plotId, const QJsonObject &a) -> QString {
        AiHostDocumentInfo docInfo;
        if (plotId <= 0 || !AiHostRegistry::host()->getDocumentInfo(plotId, docInfo)) return QString();
        const AiNextVersionInfo nv = AiCadOfficeEngine::computeNextDocumentVersion(
            docInfo.versionInt, docInfo.versionExt, docInfo.isSent, docInfo.isXrefGroup, docInfo.projectVerLen);
        const QString vIntNew = a.value("version_int").toString().trimmed().isEmpty()
            ? nv.versionInt : a.value("version_int").toString().trimmed();
        const QString oldV = docInfo.versionInt.isEmpty() ? QStringLiteral("?") : docInfo.versionInt;
        const QString branch = !docInfo.treePath.isEmpty() ? QStringLiteral(", ветка «%1»").arg(docInfo.treePath) : QString();
        return QStringLiteral("версия %1 → %2%3").arg(oldV, vIntNew, branch);
    };

    if (toolName == "create_document_version") {
        const int plotId = args.value("plot_id").toInt(0);
        const QString fp = args.value("file_path").toString().trimmed();
        const QString verInfo = formatVersionPreview(plotId, args);
        if (!fp.isEmpty()) {
            return tr("Создать новую версию %1 (%2) с файлом «%3»")
                .arg(formatPlotLabel(plotId),
                     verInfo.isEmpty() ? tr("новая версия") : verInfo,
                     QFileInfo(fp).fileName());
        }
        return tr("Создать новую версию %1 (%2, копия текущего файла)")
            .arg(formatPlotLabel(plotId), verInfo.isEmpty() ? tr("новая версия") : verInfo);
    }

    if (toolName == "save_local_file") {
        const QString srcFile = QFileInfo(args.value("file_path").toString()).fileName();
        const QString targetPath = QDir::toNativeSeparators(args.value("target_path").toString());
        return tr("Сохранить файл «%1» в прикреплённую папку: %2").arg(srcFile, targetPath);
    }

    if (toolName == "load_document_file") {
        const QString file = QFileInfo(args.value("file_path").toString()).fileName();
        const int plotId = args.value("plot_id").toInt(0);
        const int projId = args.value("project_id").toInt(0);
        if (plotId > 0) {
            const bool createNewVer = args.value("create_new_version").toBool(true);
            if (createNewVer) {
                const QString verInfo = formatVersionPreview(plotId, args);
                return tr("Создать новую версию %1 (%2) с файлом «%3»")
                    .arg(formatPlotLabel(plotId),
                         verInfo.isEmpty() ? tr("новая версия") : verInfo,
                         file);
            }
            return tr("Обновить файл текущей версии %1 (история v_dwg) файлом «%2»")
                .arg(formatPlotLabel(plotId), file);
        }
        const int typeId = args.value("type_id").toInt(args.value("id_type").toInt(0));
        const QString leafHint = !args.value("tree_leaf_name").toString().trimmed().isEmpty()
            ? args.value("tree_leaf_name").toString().trimmed()
            : args.value("tree_path").toString().trimmed();
        QString branchLabel;
        if (typeId > 0) {
            const QString p = AiCadOfficeEngine::resolveTreeLeafPath(typeId);
            branchLabel = p.isEmpty()
                ? tr("ветка #%1").arg(typeId)
                : tr("ветка «%1» (#%2)").arg(p).arg(typeId);
        } else if (!leafHint.isEmpty()) {
            branchLabel = tr("ветка «%1»").arg(leafHint);
        } else {
            branchLabel = tr("ветка: авто");
        }
        return tr("Загрузить новый документ «%1» в %2 · %3 (шифр: %4, лист: %5)")
            .arg(file,
                 formatProjectLabel(projId),
                 branchLabel,
                 args.value("code").toString("-"),
                 args.value("sheet").toString("-"));
    }
    if (toolName == "update_plot_metadata") {
        const int plotId = args.value("plot_id").toInt();
        const int typeId = args.value("type_id").toInt(args.value("id_type").toInt(0));
        const QString leafHint = !args.value("tree_leaf_name").toString().trimmed().isEmpty()
            ? args.value("tree_leaf_name").toString().trimmed()
            : args.value("tree_path").toString().trimmed();
        if (typeId > 0 || !leafHint.isEmpty()) {
            const QString tp = typeId > 0 ? AiCadOfficeEngine::resolveTreeLeafPath(typeId) : leafHint;
            const QString branchLbl = typeId > 0
                ? (tp.isEmpty() ? tr("#%1").arg(typeId) : tr("«%1» (#%2)").arg(tp).arg(typeId))
                : tr("«%1»").arg(leafHint);
            const bool alsoFields = args.contains("code") || args.contains("sheet") || args.contains("stage") ||
                                    args.contains("section") || args.contains("name_top") || args.contains("name") ||
                                    args.contains("notes");
            return alsoFields
                ? tr("Обновить карточку и перенести %1 в ветку %2").arg(formatPlotLabel(plotId), branchLbl)
                : tr("Перенести %1 в ветку %2").arg(formatPlotLabel(plotId), branchLbl);
        }
        return tr("Обновить карточку %1").arg(formatPlotLabel(plotId));
    }
    if (toolName == "batch_update_plots_metadata") {
        return tr("Пакетно обновить метаданные (%1 документов)").arg(args.value("updates").toArray().size());
    }
    if (toolName == "add_plot_comment") {
        return tr("Добавить комментарий к %1: «%2»")
            .arg(formatPlotLabel(args.value("plot_id").toInt()),
                 args.value("comment").toString().left(60));
    }
    if (toolName == "send_user_message") {
        QStringList recips;
        for (const QJsonValue &rv : args.value("recipients").toArray()) {
            const QString s = rv.toString().trimmed();
            if (!s.isEmpty()) recips.append(s);
        }
        const QString single = args.value("user_login").toString().trimmed();
        if (!single.isEmpty() && !recips.contains(single, Qt::CaseInsensitive)) recips.append(single);
        return tr("Отправить внутреннее сообщение (%1): «%2»")
            .arg(recips.isEmpty() ? tr("сотрудникам") : recips.join(", "),
                 args.value("text").toString().left(60));
    }
    if (toolName == "update_project_knowledge") {
        const QString mode = args.value("mode").toString("append");
        return tr("%1 базу знаний %2")
            .arg(mode == "replace" ? tr("Обновить") : tr("Дополнить"),
                 formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "create_correspondence") {
        const bool isOut = args.value("direction").toString().trimmed().toLower() == "out";
        const QString num = args.value("num").toString().trimmed();
        const QString org = args.value("cust_shortname").toString().trimmed().isEmpty()
            ? args.value("customer_name").toString().trimmed()
            : args.value("cust_shortname").toString().trimmed();
        const QString file = args.value("file_path").toString().trimmed();
        return tr("Зарегистрировать %1 письмо%2 в %3%4%5")
            .arg(isOut ? tr("исходящее") : tr("входящее"),
                 num.isEmpty() ? QString() : tr(" №%1").arg(num),
                 formatProjectLabel(args.value("project_id").toInt()),
                 org.isEmpty() ? QString() : tr(" (%1)").arg(org.left(40)),
                 file.isEmpty() ? QString() : tr(" + скан «%1»").arg(QFileInfo(file).fileName()));
    }
    if (toolName == "update_correspondence") {
        return tr("Обновить письмо #%1").arg(args.value("letter_id").toInt());
    }
    if (toolName == "update_project_card") {
        return tr("Обновить карточку %1 (полей: %2)")
            .arg(formatProjectLabel(args.value("project_id").toInt()))
            .arg(args.value("fields").toArray().size());
    }
    if (toolName == "create_task") {
        const QString exec = args.value("executor").toString().trimmed();
        return tr("Создать %1 «%2» в %3%4")
            .arg(args.value("is_for_planning").toBool() ? tr("задачу планирования") : tr("задание"),
                 args.value("title").toString().left(55),
                 formatProjectLabel(args.value("project_id").toInt()),
                 exec.isEmpty() ? QString() : tr(" (исп.: %1)").arg(exec));
    }
    if (toolName == "update_task") {
        const bool hasComment = !args.value("add_comment").toString().trimmed().isEmpty();
        return tr("Обновить задание #%1%2")
            .arg(args.value("task_id").toInt())
            .arg(hasComment ? tr(" (+ комментарий)") : QString());
    }
    if (toolName == "manage_planning_deadline") {
        const QString act = args.value("action").toString().trimmed();
        return tr("Веха планирования (%1): «%2» %3")
            .arg(act, args.value("name").toString().left(45), args.value("deadline").toString());
    }
    if (toolName == "create_technical_spec") {
        const QString body = args.value("tu_body_name").toString().trimmed().isEmpty()
            ? args.value("approving_body_name").toString().trimmed()
            : args.value("tu_body_name").toString().trimmed();
        return tr("Создать запись ТУ и согласований в %1%2%3")
            .arg(formatProjectLabel(args.value("project_id").toInt()),
                 body.isEmpty() ? QString() : tr(" (%1)").arg(body.left(40)),
                 args.value("tu_name").toString().trimmed().isEmpty() ? QString() : tr(": %1").arg(args.value("tu_name").toString().left(45)));
    }
    if (toolName == "update_technical_spec") {
        return tr("Обновить запись ТУ и согласований #%1").arg(args.value("techspec_id").toInt());
    }
    if (toolName == "add_technical_spec_history") {
        const bool isResp = args.value("type").toInt(0) == 1;
        return tr("Добавить %1 в историю ТУ #%2 (%3)")
            .arg(isResp ? tr("ответ") : tr("запрос"))
            .arg(args.value("techspec_id").toInt())
            .arg(args.value("date_num").toString().left(40));
    }
    if (toolName == "delete_technical_spec") {
        return tr("Удалить запись ТУ и согласований #%1").arg(args.value("techspec_id").toInt());
    }
    if (toolName == "create_project_consist") {
        const bool isCopy = args.value("mode").toString().trimmed().toLower() == QLatin1String("copy_from_project")
                            || (args.value("template_id").toInt(0) <= 0 && args.value("source_project_id").toInt(0) > 0);
        if (isCopy) {
            return tr("Скопировать Состав проекта из %1 в %2")
                .arg(formatProjectLabel(args.value("source_project_id").toInt()),
                     formatProjectLabel(args.value("project_id").toInt()));
        }
        const QString tname = args.value("template_name").toString().trimmed();
        const int tid = args.value("template_id").toInt(0);
        const QString src = !tname.isEmpty() ? QStringLiteral("«%1»").arg(tname.left(45))
                                             : (tid > 0 ? tr("#%1").arg(tid) : tr("корпоративного шаблона"));
        return tr("Сгенерировать Состав проекта %1 из шаблона %2")
            .arg(formatProjectLabel(args.value("project_id").toInt()), src);
    }
    if (toolName == "create_consist_volume") {
        return tr("Добавить том «%1» в Состав %2")
            .arg(args.value("part_name").toString().left(50), formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "update_consist_volume") {
        return tr("Обновить том #%1 в Составе проекта").arg(args.value("volume_id").toInt());
    }
    if (toolName == "delete_consist_volume") {
        return tr("Удалить том #%1 из Состава проекта").arg(args.value("volume_id").toInt());
    }
    if (toolName == "generate_consist_front_pages") {
        const int cnt = args.value("volume_ids").toArray().size();
        return cnt > 0
            ? tr("Сгенерировать титульные листы (%1 томов) для %2").arg(cnt).arg(formatProjectLabel(args.value("project_id").toInt()))
            : tr("Сгенерировать титульные листы по Составу %1").arg(formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "create_approval") {
        return tr("Создать запись в Реестре согласований %1 (%2)")
            .arg(formatProjectLabel(args.value("project_id").toInt()), args.value("agreement_subject").toString().left(45));
    }
    if (toolName == "update_approval") {
        return tr("Обновить запись Реестра согласований #%1").arg(args.value("approval_id").toInt());
    }
    if (toolName == "delete_approval") {
        return tr("Удалить запись Реестра согласований #%1").arg(args.value("approval_id").toInt());
    }
    if (toolName == "create_contract") {
        return tr("Создать договор №%1 в %2").arg(args.value("numb").toString(), formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "update_contract") {
        return tr("Обновить договор #%1").arg(args.value("contract_id").toInt());
    }
    if (toolName == "manage_contract_stage") {
        return tr("Договор #%1: %2 (%3)")
            .arg(args.value("contract_id").toInt())
            .arg(args.value("entity").toString(), args.value("action").toString());
    }
    if (toolName == "batch_create_remark_tasks") {
        return tr("Создать пакет заданий по замечаниям (%1 шт.) в %2")
            .arg(args.value("tasks").toArray().size())
            .arg(formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "create_bim_model") {
        return tr("Зарегистрировать ЦИМ «%1» в реестре ТИМ %2")
            .arg(args.value("file_name").toString(args.value("code").toString("-")).left(50),
                 formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "update_bim_model") {
        return tr("Обновить карточку модели ТИМ #%1").arg(args.value("bim_id").toInt());
    }
    if (toolName == "update_bim_help") {
        const int bid = args.value("bim_id").toInt(0);
        return bid > 0
            ? tr("Обновить Справку ТИМ для модели #%1").arg(bid)
            : tr("Обновить Справку ТИМ %1").arg(formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "open_plot_in_editor") {
        return tr("Открыть %1 на редактирование (блокировка %2)")
            .arg(formatPlotLabel(args.value("plot_id").toInt()),
                 AiHostRegistry::identity().storageLabelLoc);
    }
    if (toolName == "propagate_project_changes") {
        const QJsonArray arts = args.value(QStringLiteral("_staged_artifacts")).toArray();
        if (!arts.isEmpty()) {
            return tr("Каскадное обновление проекта (%1 артефакт., слои не-IR_* сохраняются)")
                .arg(arts.size());
        }
        return tr("Каскадное обновление проекта (%1)").arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("manage_dwg_layer_state")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString stateName = args.value(QStringLiteral("state_name")).toString().trimmed();
        if (act == QLatin1String("inspect")) {
            return tr("Прочитать состояние слоёв AutoCAD .las: «%1»")
                .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
        }
        if (act == QLatin1String("apply")) {
            return tr("Применить .las «%1» к копии чертежа «%2» → «%3»")
                .arg(QFileInfo(args.value(QStringLiteral("las_path")).toString()).fileName(),
                     QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName(),
                     QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
        }
        return tr("Экспортировать состояние слоёв AutoCAD%1 → «%2»")
            .arg(stateName.isEmpty() ? QString() : tr(" «%1»").arg(stateName),
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("write_workspace_file")) {
        QString target = args.value(QStringLiteral("file_path")).toString().trimmed();
        if (target.isEmpty()) target = args.value(QStringLiteral("output_path")).toString().trimmed();
        const bool binary = args.contains(QStringLiteral("content_base64"));
        return binary
            ? tr("Записать бинарный файл в рабочую папку: %1").arg(QDir::toNativeSeparators(target))
            : tr("Записать файл в рабочую папку: %1").arg(QDir::toNativeSeparators(target));
    }
    if (toolName == QLatin1String("run_autocad_script")) {
        QStringList targets;
        const QString in = QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName();
        const QString out = QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName();
        if (!in.isEmpty()) targets << in;
        if (!out.isEmpty()) targets << out;
        for (const QJsonValue &v : args.value(QStringLiteral("collect_files")).toArray()) targets << v.toString();
        return tr("Запустить скрипт AutoCAD Core Console (%1)").arg(
            targets.isEmpty() ? tr("изолированная копия") : targets.join(QStringLiteral(", ")));
    }
    if (toolName == QLatin1String("manage_dwg_plot_style")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (act == QLatin1String("inspect")) {
            return tr("Прочитать таблицу стилей печати AutoCAD «%1» (ACI-цвета, толщины, screening, grayscale)")
                .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
        }
        const QString preset = args.value(QStringLiteral("preset")).toString(QStringLiteral("color_gost"));
        return tr("Сгенерировать таблицу стилей печати AutoCAD «%1» (пресет %2) → «%3»")
            .arg(args.value(QStringLiteral("format")).toString(QStringLiteral("ctb")).toUpper(), preset,
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("package_dwg_etransmit")) {
        int n = args.value(QStringLiteral("files")).toArray().size();
        if (n == 0 && !args.value(QStringLiteral("file_path")).toString().trimmed().isEmpty()) n = 1;
        return tr("Собрать ETRANSMIT-пакет (%1 DWG + XRef/растры/вложения) → «%2»%3")
            .arg(n).arg(QFileInfo(args.value(QStringLiteral("output_zip_path")).toString()).fileName(),
                        args.value(QStringLiteral("bind_xrefs")).toBool(false) ? tr(" · bind XRef") : tr(" · относительные XRef"));
    }
    if (toolName == QLatin1String("manage_dwg_tables")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString table = args.value(QStringLiteral("table")).toString().trimmed();
        const QString name = args.value(QStringLiteral("name")).toString().trimmed();
        if (act == QLatin1String("purge")) {
            return tr("Многопроходный PURGE чертежа «%1» (неиспользуемые блоки/слои/типы линий/стили)")
                .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
        }
        if (act == QLatin1String("list")) {
            return tr("Прочитать таблицы чертежа «%1»").arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
        }
        if (act == QLatin1String("delete_style")) {
            return tr("Удалить запись таблицы «%1» «%2» из копии чертежа → «%3»")
                .arg(table, name, QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
        }
        return tr("Создать/обновить запись таблицы «%1»%2 в копии чертежа → «%3»")
            .arg(table, name.isEmpty() ? QString() : tr(" «%1»").arg(name),
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("extract_dwg_data")) {
        const QString csv = QFileInfo(args.value(QStringLiteral("output_csv_path")).toString()).fileName();
        return tr("Извлечь табличные данные из «%1»%2%3")
            .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName(),
                 args.value(QStringLiteral("fields")).toArray().isEmpty() ? QString() : tr(" · %1 колонок").arg(args.value(QStringLiteral("fields")).toArray().size()),
                 csv.isEmpty() ? QString() : tr(" → «%1»").arg(csv));
    }
    if (toolName == QLatin1String("wblock_export_dwg")) {
        return tr("WBLOCK: экспортировать выбранные объекты «%1» в новый чистый DWG «%2» (базовая точка %3)")
            .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName(),
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName(),
                 args.value(QStringLiteral("base_point")).isArray() ? QStringLiteral("[x,y]") : QStringLiteral("[0,0]"));
    }
    if (toolName == QLatin1String("inspect_cad_pattern")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (act == QLatin1String("export")) {
            return tr("Сгенерировать описание шаблонов AutoCAD «%1» → «%2»")
                .arg(args.value(QStringLiteral("format")).toString(QStringLiteral("lin")).toLower(),
                     QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
        }
        return tr("Разобрать описания шаблонов AutoCAD «%1» (.lin/.pat)")
            .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
    }
    return friendlyToolName(toolName);
}

namespace {

const QStringList &planModeFileEditorTools()
{
    static const QStringList kList = {
        QStringLiteral("edit_word_document"), QStringLiteral("review_word_document"), QStringLiteral("edit_excel_document"),
        QStringLiteral("modify_dwg_geometry"), QStringLiteral("diff_dwg_drawings"),
        QStringLiteral("coordinate_project_drawings"), QStringLiteral("analyze_mep_network"),
        QStringLiteral("publish_dwg_album"), QStringLiteral("extract_dwg_boq"),
        QStringLiteral("edit_dwg_attributes"), QStringLiteral("replace_dwg_text"),
        QStringLiteral("fix_dwg_layers"), QStringLiteral("audit_purge_dwg"),
        QStringLiteral("manage_dwg_layer_state"),
        QStringLiteral("manage_dwg_plot_style"), QStringLiteral("package_dwg_etransmit"),
        QStringLiteral("manage_dwg_tables"), QStringLiteral("wblock_export_dwg"),
        QStringLiteral("extract_dwg_data"), QStringLiteral("inspect_cad_pattern")
    };
    return kList;
}

// Tools whose output is a NEW artifact (different extension/role than input): never use the
// input file_path as an implicit PlanStaging save target.
bool isExplicitOutputOnlyTool(const QString &toolName)
{
    static const QSet<QString> kTools = {
        QStringLiteral("manage_dwg_layer_state"), QStringLiteral("manage_dwg_plot_style"),
        QStringLiteral("package_dwg_etransmit"), QStringLiteral("manage_dwg_tables"),
        QStringLiteral("wblock_export_dwg"), QStringLiteral("extract_dwg_data"),
        QStringLiteral("inspect_cad_pattern")
    };
    return kTools.contains(toolName);
}

const QStringList &planModeHeavyFileGeneratorTools()
{
    static const QStringList kList = {
        QStringLiteral("build_dwg_drawing"), QStringLiteral("build_dwg_from_twin"),
        QStringLiteral("build_project_package_from_twin"),
        QStringLiteral("project_2d_elevations_and_sections"), QStringLiteral("convert_cad_bim"),
        QStringLiteral("build_ifc_from_twin"), QStringLiteral("slice_ifc_to_dwg"),
        QStringLiteral("render_ifc_views"), QStringLiteral("build_cad_3d"),
        QStringLiteral("build_gost_docx"), QStringLiteral("build_excel_pro"),
        QStringLiteral("merge_excel_specs"), QStringLiteral("generate_iul_docx"), QStringLiteral("assemble_expertise_booklet"),
        QStringLiteral("assemble_volume_release"), QStringLiteral("generate_word_redline"), QStringLiteral("recalculate_excel_formulas"),
        QStringLiteral("build_expertise_response_docx"), QStringLiteral("merge_pdf_files"),
        QStringLiteral("merge_word_documents"), QStringLiteral("convert_to_pdf")
    };
    return kList;
}

bool isPathInsideTempSandbox(const QString &path)
{
    if (path.trimmed().isEmpty()) return true;
    const QString clean = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    const QString sysTemp = QDir::cleanPath(QFileInfo(QDir::tempPath()).absoluteFilePath());
    if (clean.startsWith(sysTemp + QLatin1Char('/'), Qt::CaseInsensitive) ||
        clean.compare(sysTemp, Qt::CaseInsensitive) == 0) {
        return true;
    }
    const QString hostTemp = AiHostRegistry::host()->tempDataDir();
    if (!hostTemp.isEmpty()) {
        const QString vpTemp = QDir::cleanPath(QFileInfo(hostTemp).absoluteFilePath());
        if (clean.startsWith(vpTemp + QLatin1Char('/'), Qt::CaseInsensitive) ||
            clean.compare(vpTemp, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

void sanitizeDraftOutputPathsForSandbox(QJsonObject &args)
{
    static const char *const kOutKeys[] = {
        "output_path", "output_pdf", "output_svg", "output_dwg",
        "output_annotated_dwg", "annotate_output_path", "output_dir", "target_path",
        "output_zip_path", "output_csv_path", "output_json_path"
    };
    const QString srcClean = args.value(QStringLiteral("file_path")).toString().trimmed().isEmpty()
        ? QString()
        : QDir::cleanPath(QFileInfo(args.value(QStringLiteral("file_path")).toString().trimmed()).absoluteFilePath());
    for (const char *key : kOutKeys) {
        const QString k = QLatin1String(key);
        const QString val = args.value(k).toString().trimmed();
        if (val.isEmpty()) continue;
        const QString valClean = QDir::cleanPath(QFileInfo(val).absoluteFilePath());
        const bool sameAsSource = (!srcClean.isEmpty() && valClean.compare(srcClean, Qt::CaseInsensitive) == 0);
        if (!isPathInsideTempSandbox(val) || sameAsSource) {
            args.remove(k); // let the engine write to a safe unique file inside defaultTempDir()
        }
    }
    args.insert(QStringLiteral("_sandbox_temp_only"), true);
}

void stripAllDbUploadArgs(QJsonObject &args, bool keepInputProjectId)
{
    args.remove(QStringLiteral("save_as_new_version"));
    args.remove(QStringLiteral("target_project_id"));
    args.remove(QStringLiteral("upload_to_project"));
    args.remove(QStringLiteral("upload_project_id"));
    args.remove(QStringLiteral("upload_plot_id"));
    if (!keepInputProjectId) {
        args.remove(QStringLiteral("project_id"));
    }
    args.insert(QStringLiteral("_no_db_upload"), true);
}

QString canonicalizePathResolvingMissingSuffix(const QString &rawPath)
{
    const QString cleaned = QDir::cleanPath(QFileInfo(rawPath).absoluteFilePath());
    if (cleaned.isEmpty()) {
        return {};
    }
    QStringList missingTail;
    QString probe = cleaned;
    while (!probe.isEmpty()) {
        const QFileInfo fi(probe);
        if (fi.exists()) {
            QString canon = QDir::cleanPath(fi.canonicalFilePath());
            if (canon.isEmpty()) {
                canon = QDir::cleanPath(fi.absoluteFilePath());
            }
            for (int i = missingTail.size() - 1; i >= 0; --i) {
                canon = QDir::cleanPath(canon + QLatin1Char('/') + missingTail.at(i));
            }
            return canon;
        }
        const QString leaf = fi.fileName();
        const QString parent = QDir::cleanPath(fi.path());
        if (leaf.isEmpty() || parent == probe) {
            break;
        }
        missingTail.append(leaf);
        probe = parent;
    }
    return cleaned;
}

QString extractRequestedLocalOutputPath(const QJsonObject &origArgs,
                                        bool isEditorTool,
                                        const QStringList &attachedFolders)
{
    static const char *const kOutKeys[] = {
        "output_path", "output_dwg", "output_pdf", "output_svg",
        "output_annotated_dwg", "annotate_output_path", "output_xlsx",
        "export_report_docx", "export_report_xlsx", "target_path",
        "output_zip_path", "output_csv_path", "output_json_path"
    };
    for (const char *k : kOutKeys) {
        const QString val = origArgs.value(QLatin1String(k)).toString().trimmed();
        if (val.isEmpty()) {
            continue;
        }
        QString dummyResolved;
        if (!isPathInsideTempSandbox(val) ||
            (!attachedFolders.isEmpty() &&
             AiChatSessionPane::resolveAttachedLocalOutputPath(val, attachedFolders, &dummyResolved))) {
            return val;
        }
    }
    if (isEditorTool && !attachedFolders.isEmpty()) {
        const QString filePath = origArgs.value(QStringLiteral("file_path")).toString().trimmed();
        if (!filePath.isEmpty()) {
            QString dummyResolved;
            if (AiChatSessionPane::resolveAttachedLocalOutputPath(filePath, attachedFolders, &dummyResolved)) {
                return filePath;
            }
        }
    }
    return {};
}

bool resolveRelativeAttachedOutputArgs(QJsonObject &args,
                                       const QStringList &attachedFolders,
                                       QString *errorOut)
{
    if (attachedFolders.isEmpty()) {
        return true;
    }
    static const char *const kOutKeys[] = {
        "output_path", "output_dwg", "output_pdf", "output_svg",
        "output_annotated_dwg", "annotate_output_path", "output_xlsx",
        "export_report_docx", "export_report_xlsx", "target_path",
        "output_zip_path", "output_csv_path", "output_json_path"
    };
    for (const char *k : kOutKeys) {
        const QString key = QLatin1String(k);
        const QString val = args.value(key).toString().trimmed();
        if (val.isEmpty() || !QDir::isRelativePath(val)) {
            continue;
        }
        QString resolved;
        if (!AiChatSessionPane::resolveAttachedLocalOutputPath(val, attachedFolders, &resolved, errorOut)) {
            return false;
        }
        QDir().mkpath(QFileInfo(resolved).absolutePath());
        args.insert(key, resolved);
    }
    return true;
}

} // namespace

bool AiChatSessionPane::resolveAttachedLocalOutputPath(const QString &requestedPath,
                                                       const QStringList &attachedFolders,
                                                       QString *resolvedPathOut,
                                                       QString *errorOut)
{
    const QString req = requestedPath.trimmed();
    if (req.isEmpty()) {
        if (errorOut) *errorOut = tr("Не указан путь сохранения файла.");
        return false;
    }
    if (attachedFolders.isEmpty()) {
        if (errorOut) *errorOut = tr("Нет прикреплённых локальных папок для сохранения файла.");
        return false;
    }

    const QString candidateRaw = QDir::isRelativePath(req)
        ? QDir(attachedFolders.first().trimmed()).filePath(req)
        : req;
    const QString targetCanon = canonicalizePathResolvingMissingSuffix(candidateRaw);
    if (targetCanon.isEmpty()) {
        if (errorOut) *errorOut = tr("Некорректный путь сохранения: %1").arg(requestedPath);
        return false;
    }

    for (const QString &folder : attachedFolders) {
        const QString rootTrim = folder.trimmed();
        if (rootTrim.isEmpty()) {
            continue;
        }
        const QString rootCanon = canonicalizePathResolvingMissingSuffix(rootTrim);
        if (rootCanon.isEmpty()) {
            continue;
        }
        const QString prefix = rootCanon.endsWith(QLatin1Char('/'))
            ? rootCanon
            : (rootCanon + QLatin1Char('/'));
        if (targetCanon.startsWith(prefix, Qt::CaseInsensitive) && targetCanon.size() > prefix.size()) {
            if (resolvedPathOut) {
                *resolvedPathOut = targetCanon;
            }
            return true;
        }
    }

    if (errorOut) {
        *errorOut = tr("Целевой путь '%1' выходит за пределы прикреплённых папок.").arg(requestedPath);
    }
    return false;
}

bool AiChatSessionPane::executeLocalFileSaveAction(const QString &sourceDraftPath,
                                                   const QString &targetPath,
                                                   const QStringList &attachedFolders,
                                                   QString *errorOut)
{
    const QFileInfo srcFi(sourceDraftPath.trimmed());
    if (!srcFi.exists() || !srcFi.isFile()) {
        if (errorOut) {
            *errorOut = tr("Файл черновика не найден на диске: %1").arg(sourceDraftPath);
        }
        return false;
    }

    QString safeTarget;
    if (!resolveAttachedLocalOutputPath(targetPath, attachedFolders, &safeTarget, errorOut)) {
        return false;
    }

    const QString srcCanon = canonicalizePathResolvingMissingSuffix(srcFi.absoluteFilePath());
    if (!srcCanon.isEmpty() && srcCanon.compare(safeTarget, Qt::CaseInsensitive) == 0) {
        return true;
    }

    const QString parentDir = QFileInfo(safeTarget).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        if (errorOut) {
            *errorOut = tr("Не удалось создать целевой каталог: %1").arg(parentDir);
        }
        return false;
    }

    const QString tmpTarget = safeTarget + QStringLiteral(".aicore_tmp_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
    if (!QFile::copy(srcFi.absoluteFilePath(), tmpTarget)) {
        if (errorOut) {
            *errorOut = tr("Не удалось скопировать черновик '%1' во временный файл '%2'.").arg(sourceDraftPath, tmpTarget);
        }
        return false;
    }
    if (QFile::exists(safeTarget) && !QFile::remove(safeTarget)) {
        QFile::remove(tmpTarget);
        if (errorOut) {
            *errorOut = tr("Не удалось перезаписать существующий файл (возможно, он открыт в другой программе): %1").arg(safeTarget);
        }
        return false;
    }
    if (!QFile::rename(tmpTarget, safeTarget)) {
        QFile::remove(tmpTarget);
        if (errorOut) {
            *errorOut = tr("Не удалось завершить сохранение файла '%1'.").arg(safeTarget);
        }
        return false;
    }
    return true;
}

QString AiChatSessionPane::buildAttachedFolderTwinDigestBlock(const QString &folderPath,
                                                              int maxTokens,
                                                              QString *twinPathOut,
                                                              bool *inSyncOut,
                                                              QString *statusBadgeOut,
                                                              QString *irSha256Out,
                                                              QString *errorOut)
{
    if (twinPathOut) twinPathOut->clear();
    if (inSyncOut) *inSyncOut = false;
    if (statusBadgeOut) statusBadgeOut->clear();
    if (irSha256Out) irSha256Out->clear();
    if (errorOut) errorOut->clear();

    const QString cleanFolder = QDir::cleanPath(folderPath.trimmed());
    if (cleanFolder.isEmpty()) {
        return QString();
    }

    const QString twinPath = AiProjectTwinSync::findProjectTwinInFolder(cleanFolder, false);
    if (twinPath.isEmpty()) {
        return QString();
    }
    if (twinPathOut) *twinPathOut = twinPath;

    AiBuildingIr ir;
    QString err;
    if (!AiBuildingIr::loadFromFile(twinPath, ir, &err)) {
        if (errorOut) {
            *errorOut = err.isEmpty() ? QStringLiteral("Не удалось прочитать project_twin.json.") : err;
        }
        return QString();
    }

    const QString explicitRoot = (QFileInfo(cleanFolder).fileName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) != 0)
        ? cleanFolder
        : QString();
    const AiProjectSyncReport syncReport = AiProjectTwinSync::checkProjectSyncFromFile(twinPath, explicitRoot);
    const AiProjectDigest digest = AiProjectTwinSync::generateProjectDigest(
        ir,
        syncReport.ok ? &syncReport : nullptr,
        qBound(128, maxTokens, 2200));

    QString badge;
    if (syncReport.ok) {
        if (inSyncOut) *inSyncOut = syncReport.inSync;
        badge = syncReport.inSync
            ? QStringLiteral("IN_SYNC (%1/%2 актуальны)")
                  .arg(syncReport.upToDateCount)
                  .arg(syncReport.totalArtifacts)
            : QStringLiteral("OUT_OF_SYNC (%1/%2 актуальны, устарело=%3, отсутствует=%4)")
                  .arg(syncReport.upToDateCount)
                  .arg(syncReport.totalArtifacts)
                  .arg(syncReport.staleCount)
                  .arg(syncReport.missingCount);
    } else {
        badge = QStringLiteral("SYNC_CHECK_ERROR: %1").arg(syncReport.error);
    }

    if (statusBadgeOut) *statusBadgeOut = badge;
    if (irSha256Out) *irSha256Out = digest.irSha256;

    const QString relTwin = QDir(cleanFolder).relativeFilePath(twinPath);
    const QString shownPath = relTwin.isEmpty() ? QDir::toNativeSeparators(twinPath) : QDir::fromNativeSeparators(relTwin);
    return QStringLiteral(
        "[Автоматически обнаружен Project Twin (`%1`, check_project_sync=%2, ~%3 токенов):\n%4\n"
        "Опирайся на эти параметры модели напрямую; при изменении или детальной сверке используй inspect_project_twin / validate_project_twin / check_project_sync.]")
        .arg(shownPath, badge)
        .arg(digest.estimatedTokens)
        .arg(digest.markdown);
}

void AiChatSessionPane::syncWorkspaceOverlayConfig()
{
    const AiWorkspaceOverlayMode oMode = (mExecutionMode == AiExecutionMode::PlanStaging)
        ? AiWorkspaceOverlayMode::PlanStaging
        : AiWorkspaceOverlayMode::Autonomous;
    mWorkspaceOverlay.configure(oMode, mAttachedLocalFolders, AiCadOfficeEngine::defaultTempDir());
}

bool AiChatSessionPane::tryStageLocalFolderSaveAction(const QString &sourceToolName,
                                                      const QJsonObject &origArgs,
                                                      const QString &draftOutPath,
                                                      const QString &srcDraftPath,
                                                      QJsonObject &resultEnvelope,
                                                      bool &wasStaged)
{
    if (draftOutPath.trimmed().isEmpty() || mAttachedLocalFolders.isEmpty()) {
        return false;
    }
    syncWorkspaceOverlayConfig();
    // manage_dwg_layer_state may OUTPUT a different artifact (.las) than its DWG input:
    // never use the input file_path as the implicit save target for it.
    const bool isEditorTool = planModeFileEditorTools().contains(sourceToolName) &&
                              !isExplicitOutputOnlyTool(sourceToolName);
    const QString requestedOut = extractRequestedLocalOutputPath(origArgs, isEditorTool, mAttachedLocalFolders);
    if (requestedOut.isEmpty()) {
        return false;
    }

    QString resolvedTarget;
    QString pathErr;
    if (!resolveAttachedLocalOutputPath(requestedOut, mAttachedLocalFolders, &resolvedTarget, &pathErr)) {
        QJsonObject rObj = resultEnvelope.value(QStringLiteral("result")).toObject();
        rObj.insert(QStringLiteral("staged_for_review"), false);
        rObj.insert(QStringLiteral("local_save_error"), pathErr);
        rObj.insert(QStringLiteral("note"), tr("Файл сохранён во временной песочнице, но не поставлен в план сохранения: %1").arg(pathErr));
        resultEnvelope.insert(QStringLiteral("result"), rObj);
        return false;
    }

    AiStagedAction act;
    act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
    act.toolName = QStringLiteral("save_local_file");
    act.arguments = QJsonObject{
        {QStringLiteral("file_path"), draftOutPath},
        {QStringLiteral("target_path"), resolvedTarget}
    };
    act.previewFilePath = draftOutPath;
    {
        QList<AiChatImageItem> cImgs;
        QList<AiChatFileCard> cFiles;
        const QJsonObject resObj = resultEnvelope.value(QStringLiteral("result")).toObject();
        extractToolVisualsAndFiles(sourceToolName, resObj,
                                   resObj.value(QStringLiteral("_vision_images")).toArray(),
                                   sessionMediaDir(), cImgs, cFiles);
        for (const auto &im : cImgs) {
            act.companionImages.append({im.filePath, im.caption});
        }
    }
    act.summary = describeAction(act.toolName, act.arguments);
    act = upsertStagedUploadAction(act, srcDraftPath);
    mWorkspaceOverlay.registerDraft(resolvedTarget, draftOutPath, sourceToolName);
    wasStaged = true;

    QJsonObject rObj = resultEnvelope.value(QStringLiteral("result")).toObject();
    rObj.insert(QStringLiteral("staged_for_review"), true);
    rObj.insert(QStringLiteral("staged_id"), act.id);
    rObj.insert(QStringLiteral("staged_file_path"), draftOutPath);
    rObj.insert(QStringLiteral("staged_target_path"), resolvedTarget);
    rObj.insert(QStringLiteral("db_modified"), false);
    rObj.insert(QStringLiteral("note"),
                tr("Черновик подготовлен и проверен. Сохранение в прикреплённую локальную папку (%1) поставлено в План на утверждение.").arg(resolvedTarget));
    resultEnvelope.insert(QStringLiteral("result"), rObj);
    return true;
}

bool AiChatSessionPane::tryStageLocalFolderPackageAction(const QString &sourceToolName,
                                                         const QJsonObject &origArgs,
                                                         QJsonObject &resultEnvelope,
                                                         bool &wasStaged)
{
    Q_UNUSED(sourceToolName);
    if (mAttachedLocalFolders.isEmpty()) {
        return false;
    }
    QJsonObject rObj = resultEnvelope.value(QStringLiteral("result")).toObject();
    QStringList candidateFiles;
    for (const QJsonValue &fv : rObj.value(QStringLiteral("generated_files")).toArray()) {
        const QString gf = fv.toString().trimmed();
        if (!gf.isEmpty()) candidateFiles.append(gf);
    }
    if (candidateFiles.isEmpty()) {
        for (const QJsonValue &vv : rObj.value(QStringLiteral("views")).toArray()) {
            const QString png = vv.toObject().value(QStringLiteral("png_path")).toString().trimmed();
            if (!png.isEmpty()) candidateFiles.append(png);
        }
    }
    if (candidateFiles.isEmpty()) {
        return false;
    }
    QString reqOutDir = origArgs.value(QStringLiteral("output_dir")).toString().trimmed();
    if (reqOutDir.isEmpty()) {
        reqOutDir = mAttachedLocalFolders.first();
    }
    QString resolvedTargetDir;
    QString pathErr;
    if (!resolveAttachedLocalOutputPath(reqOutDir, mAttachedLocalFolders, &resolvedTargetDir, &pathErr)) {
        rObj.insert(QStringLiteral("staged_for_review"), false);
        rObj.insert(QStringLiteral("local_save_error"), pathErr);
        rObj.insert(QStringLiteral("note"), tr("Пакет сохранён во временной песочнице, но не поставлен в план сохранения: %1").arg(pathErr));
        resultEnvelope.insert(QStringLiteral("result"), rObj);
        return false;
    }

    const QString srcRoot = rObj.value(QStringLiteral("output_dir")).toString().trimmed();
    const QDir srcDir(QDir::fromNativeSeparators(srcRoot));
    int stagedCount = 0;
    for (const QString &gf : candidateFiles) {
        if (!QFileInfo::exists(gf)) continue;
        QString rel;
        if (!srcRoot.isEmpty()) {
            rel = QDir::fromNativeSeparators(srcDir.relativeFilePath(QDir::fromNativeSeparators(gf)));
        }
        if (rel.isEmpty() || rel.startsWith(QLatin1String("..")) || QDir::isAbsolutePath(rel)) {
            rel = QFileInfo(gf).fileName();
        }
        const QString targetFile = QDir::cleanPath(QDir(resolvedTargetDir).filePath(rel));
        AiStagedAction act;
        act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
        act.toolName = QStringLiteral("save_local_file");
        act.arguments = QJsonObject{
            {QStringLiteral("file_path"), QDir::toNativeSeparators(gf)},
            {QStringLiteral("target_path"), QDir::toNativeSeparators(targetFile)}
        };
        act.previewFilePath = QDir::toNativeSeparators(gf);
        act.summary = describeAction(act.toolName, act.arguments);
        upsertStagedUploadAction(act, QString());
        syncWorkspaceOverlayConfig();
        mWorkspaceOverlay.registerDraft(targetFile, gf, sourceToolName);
        ++stagedCount;
    }
    wasStaged = (stagedCount > 0);
    rObj.insert(QStringLiteral("staged_for_review"), wasStaged);
    rObj.insert(QStringLiteral("staged_files_count"), stagedCount);
    rObj.insert(QStringLiteral("staged_target_dir"), QDir::toNativeSeparators(resolvedTargetDir));
    rObj.insert(QStringLiteral("db_modified"), false);
    rObj.insert(QStringLiteral("note"),
                wasStaged
                    ? tr("Пакет (%1 файл.) подготовлен во временной песочнице. Сохранение в прикреплённую локальную папку (%2) поставлено в План на утверждение.")
                          .arg(stagedCount)
                          .arg(QDir::toNativeSeparators(resolvedTargetDir))
                    : tr("Пакет сформирован, но готовые файлы не найдены для постановки в План."));
    resultEnvelope.insert(QStringLiteral("result"), rObj);
    return wasStaged;
}

bool AiChatSessionPane::prepareAutocadScriptPlanArgs(const QJsonObject &origArgs,
                                                     QJsonObject &sandboxArgs,
                                                     QString &resolvedTargetOut,
                                                     QJsonObject &errorEnvelopeOut) const
{
    auto makeErr = [&](const QString &code, const QString &msg, const QJsonObject &extra = QJsonObject()) {
        QJsonObject o = extra;
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), msg);
        o.insert(QStringLiteral("error_code"), code);
        errorEnvelopeOut = o;
        return false;
    };

    sandboxArgs = origArgs;
    resolvedTargetOut.clear();

    if (sandboxArgs.value(QStringLiteral("script_content")).toString().trimmed().isEmpty() &&
        sandboxArgs.value(QStringLiteral("lisp_content")).toString().trimmed().isEmpty()) {
        return makeErr(QStringLiteral("invalid_arguments"),
                       tr("Укажите script_content (команды AutoCAD .scr) и/или lisp_content (код AutoLISP)."));
    }

    const QString acExe = AiDwgEngine::findAcCoreConsole(
        sandboxArgs.value(QStringLiteral("autocad_console_path")).toString().trimmed());
    if (acExe.isEmpty()) {
        QJsonObject extra{
            {QStringLiteral("autocad_console_available"), false},
            {QStringLiteral("hint"),
             QStringLiteral("accoreconsole.exe не найден. Укажите autocad_console_path или установите AutoCAD. "
                            "Без AutoCAD доступны нативные инструменты: manage_dwg_layer_state (.las/слои), "
                            "write_workspace_file (любые файлы), build_dwg_drawing, modify_dwg_geometry, fix_dwg_layers.")}
        };
        return makeErr(QStringLiteral("autocad_console_unavailable"),
                       QStringLiteral("autocad_console_unavailable: accoreconsole.exe не найден на этом ПК."), extra);
    }

    const QString rawSrc = sandboxArgs.value(QStringLiteral("file_path")).toString().trimmed();
    QString srcClean;
    if (!rawSrc.isEmpty()) {
        QString srcAbs = rawSrc;
        if (QDir::isRelativePath(srcAbs) && !mAttachedLocalFolders.isEmpty()) {
            srcAbs = QDir(mAttachedLocalFolders.first()).filePath(srcAbs);
        }
        srcClean = QDir::cleanPath(QFileInfo(srcAbs).absoluteFilePath());
        sandboxArgs.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(srcClean));
    }

    const QString rawTpl = sandboxArgs.value(QStringLiteral("template_path")).toString().trimmed();
    if (!rawTpl.isEmpty()) {
        QString tplAbs = rawTpl;
        if (QDir::isRelativePath(tplAbs) && !mAttachedLocalFolders.isEmpty()) {
            tplAbs = QDir(mAttachedLocalFolders.first()).filePath(tplAbs);
        }
        sandboxArgs.insert(QStringLiteral("template_path"),
                           QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(tplAbs).absoluteFilePath())));
    }

    const QString rawOut = sandboxArgs.value(QStringLiteral("output_path")).toString().trimmed();
    if (!rawOut.isEmpty()) {
        if (!mAttachedLocalFolders.isEmpty()) {
            QString outErr;
            if (!resolveAttachedLocalOutputPath(rawOut, mAttachedLocalFolders, &resolvedTargetOut, &outErr)) {
                return makeErr(QStringLiteral("path_outside_allowed_folders"), outErr);
            }
        } else if (isPathInsideTempSandbox(rawOut)) {
            resolvedTargetOut = QDir::cleanPath(QFileInfo(rawOut).absoluteFilePath());
        } else {
            resolvedTargetOut = QDir::cleanPath(QFileInfo(rawOut).absoluteFilePath());
        }
        if (!srcClean.isEmpty() &&
            QDir::cleanPath(QFileInfo(resolvedTargetOut).absoluteFilePath()).compare(srcClean, Qt::CaseInsensitive) == 0) {
            return makeErr(QStringLiteral("output_matches_input"),
                           tr("output_path не может совпадать с исходным file_path: исходный чертёж не перезаписывается."));
        }
        // Redirect execution output into an isolated temp directory while preserving exact filename
        // and extension (e.g. .pdf, .dwg, .las) so {{OUTPUT_FILE}} in the script keeps the right extension.
        const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(10);
        const QString draftDir = QDir(AiCadOfficeEngine::defaultTempDir())
            .filePath(QStringLiteral("autocad_draft_%1").arg(uid));
        QDir().mkpath(draftDir);
        QString baseName = QFileInfo(resolvedTargetOut).fileName();
        if (baseName.isEmpty()) baseName = QStringLiteral("output.dwg");
        const QString draftOutPath = QDir(draftDir).filePath(baseName);
        sandboxArgs.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(draftOutPath));
    }

    stripAllDbUploadArgs(sandboxArgs, /*keepInputProjectId=*/true);
    sandboxArgs.insert(QStringLiteral("_sandbox_temp_only"), true);
    return true;
}

void AiChatSessionPane::stageAutocadScriptPlanResults(const QJsonObject &origArgs,
                                                      const QString &resolvedTargetOut,
                                                      QJsonObject &resultEnvelope,
                                                      bool &wasStaged)
{
    wasStaged = false;
    if (!resultEnvelope.value(QStringLiteral("ok")).toBool(false)) {
        return;
    }
    QJsonObject rObj = resultEnvelope.value(QStringLiteral("result")).toObject();
    const QString primaryDraft = rObj.value(QStringLiteral("output_path")).toString().trimmed();

    const QString rawSrc = origArgs.value(QStringLiteral("file_path")).toString().trimmed();
    QString srcClean;
    if (!rawSrc.isEmpty()) {
        QString srcAbs = rawSrc;
        if (QDir::isRelativePath(srcAbs) && !mAttachedLocalFolders.isEmpty()) {
            srcAbs = QDir(mAttachedLocalFolders.first()).filePath(srcAbs);
        }
        srcClean = QDir::cleanPath(QFileInfo(srcAbs).absoluteFilePath());
    }

    // Collect companion visuals once (if any).
    QList<QPair<QString, QString>> companionImgs;
    {
        QList<AiChatImageItem> cImgs;
        QList<AiChatFileCard> cFiles;
        extractToolVisualsAndFiles(QStringLiteral("run_autocad_script"), rObj,
                                   rObj.value(QStringLiteral("_vision_images")).toArray(),
                                   sessionMediaDir(), cImgs, cFiles);
        for (const auto &im : cImgs) {
            companionImgs.append({im.filePath, im.caption});
        }
    }

    // Optional VProject DB upload staging if explicitly requested by arguments.
    const bool wantNewVersion = origArgs.value(QStringLiteral("save_as_new_version")).toBool(false);
    const int srcPlotId = origArgs.value(QStringLiteral("plot_id")).toInt(
        origArgs.value(QStringLiteral("plot_id_new")).toInt(0));
    const int targetProjectId = origArgs.value(QStringLiteral("target_project_id")).toInt(
        origArgs.value(QStringLiteral("upload_to_project")).toBool(false)
            ? origArgs.value(QStringLiteral("project_id")).toInt(0)
            : 0);

    QStringList stagedIds;
    QJsonArray stagedFilesArr;
    QString firstStagedTarget;
    QSet<QString> seenDraftCanon;

    if (!primaryDraft.isEmpty() && QFileInfo::exists(primaryDraft) &&
        ((wantNewVersion && srcPlotId > 0) || targetProjectId > 0)) {
        QJsonObject uploadArgs;
        if (wantNewVersion && srcPlotId > 0) {
            uploadArgs.insert(QStringLiteral("plot_id"), srcPlotId);
            for (const QString &k : {QStringLiteral("create_new_version"), QStringLiteral("version_int"),
                                     QStringLiteral("version_ext"), QStringLiteral("version_comment"),
                                     QStringLiteral("comment")}) {
                if (origArgs.contains(k)) uploadArgs.insert(k, origArgs.value(k));
            }
        } else if (targetProjectId > 0) {
            uploadArgs.insert(QStringLiteral("project_id"), targetProjectId);
            for (const QString &k : {QStringLiteral("code"), QStringLiteral("sheet"), QStringLiteral("stage"),
                                     QStringLiteral("section"), QStringLiteral("name_top"), QStringLiteral("name"),
                                     QStringLiteral("notes"), QStringLiteral("type_id"), QStringLiteral("id_type"),
                                     QStringLiteral("tree_leaf_name"), QStringLiteral("tree_path"),
                                     QStringLiteral("version_int"), QStringLiteral("version_ext")}) {
                if (origArgs.contains(k)) uploadArgs.insert(k, origArgs.value(k));
            }
        }
        const QString cleanPath = makeCleanStagedFilePath(primaryDraft, uploadArgs);
        uploadArgs.insert(QStringLiteral("file_path"), cleanPath);

        AiStagedAction act;
        act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
        act.toolName = QStringLiteral("load_document_file");
        act.arguments = uploadArgs;
        act.previewFilePath = cleanPath;
        act.companionImages = companionImgs;
        act.summary = describeAction(act.toolName, act.arguments);
        act = upsertStagedUploadAction(act, QString());
        stagedIds.append(act.id);
        seenDraftCanon.insert(QDir::cleanPath(QFileInfo(primaryDraft).absoluteFilePath()).toLower());
        stagedFilesArr.append(QJsonObject{
            {QStringLiteral("file_path"), cleanPath},
            {QStringLiteral("staged_id"), act.id}
        });
        wasStaged = true;
    }

    // Stage local folder save action(s) for all final produced files (primary PDF/DWG + collected_files).
    if (!mAttachedLocalFolders.isEmpty()) {
        const QString baseTargetDir = !resolvedTargetOut.isEmpty()
            ? QFileInfo(resolvedTargetOut).absolutePath()
            : mAttachedLocalFolders.first();

        auto stageOneLocalArtifact = [&](const QString &draftPath, const QString &explicitTarget) {
            const QString trimmedDraft = draftPath.trimmed();
            if (trimmedDraft.isEmpty() || !QFileInfo::exists(trimmedDraft)) return;
            const QString draftCanon = QDir::cleanPath(QFileInfo(trimmedDraft).absoluteFilePath()).toLower();
            if (seenDraftCanon.contains(draftCanon)) return;

            const QString wantedTarget = !explicitTarget.isEmpty()
                ? explicitTarget
                : QDir(baseTargetDir).filePath(QFileInfo(trimmedDraft).fileName());
            QString finalTarget;
            QString targetErr;
            if (!resolveAttachedLocalOutputPath(wantedTarget, mAttachedLocalFolders, &finalTarget, &targetErr)) {
                return;
            }
            if (!srcClean.isEmpty() &&
                QDir::cleanPath(QFileInfo(finalTarget).absoluteFilePath()).compare(srcClean, Qt::CaseInsensitive) == 0) {
                return;
            }

            AiStagedAction act;
            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
            act.toolName = QStringLiteral("save_local_file");
            act.arguments = QJsonObject{
                {QStringLiteral("file_path"), QDir::toNativeSeparators(QFileInfo(trimmedDraft).absoluteFilePath())},
                {QStringLiteral("target_path"), QDir::toNativeSeparators(finalTarget)}
            };
            act.previewFilePath = QDir::toNativeSeparators(QFileInfo(trimmedDraft).absoluteFilePath());
            if (stagedIds.isEmpty()) {
                act.companionImages = companionImgs;
            }
            act.summary = describeAction(act.toolName, act.arguments);
            act = upsertStagedUploadAction(act, QString());

            seenDraftCanon.insert(draftCanon);
            stagedIds.append(act.id);
            if (firstStagedTarget.isEmpty()) firstStagedTarget = finalTarget;
            stagedFilesArr.append(QJsonObject{
                {QStringLiteral("file_path"), QDir::toNativeSeparators(QFileInfo(trimmedDraft).absoluteFilePath())},
                {QStringLiteral("target_path"), QDir::toNativeSeparators(finalTarget)},
                {QStringLiteral("staged_id"), act.id}
            });
            wasStaged = true;
        };

        if (!primaryDraft.isEmpty()) {
            stageOneLocalArtifact(primaryDraft, resolvedTargetOut);
        }
        const QJsonArray collectedArr = rObj.value(QStringLiteral("collected_files")).toArray();
        for (const QJsonValue &cfv : collectedArr) {
            stageOneLocalArtifact(cfv.toString(), QString());
        }
    }

    rObj.insert(QStringLiteral("staged_for_review"), wasStaged);
    rObj.insert(QStringLiteral("db_modified"), false);
    if (!stagedIds.isEmpty()) {
        rObj.insert(QStringLiteral("staged_id"), stagedIds.first());
        rObj.insert(QStringLiteral("staged_ids"), QJsonArray::fromStringList(stagedIds));
        rObj.insert(QStringLiteral("staged_files"), stagedFilesArr);
        if (!primaryDraft.isEmpty()) {
            rObj.insert(QStringLiteral("staged_file_path"), QDir::toNativeSeparators(primaryDraft));
        }
        if (!firstStagedTarget.isEmpty()) {
            rObj.insert(QStringLiteral("staged_target_path"), QDir::toNativeSeparators(firstStagedTarget));
        }
        const QString label = !firstStagedTarget.isEmpty()
            ? QDir::toNativeSeparators(firstStagedTarget)
            : QFileInfo(primaryDraft).fileName();
        rObj.insert(QStringLiteral("note"),
                    stagedIds.size() == 1
                        ? tr("Скрипт AutoCAD Core Console выполнен в изолированной песочнице. "
                             "Итоговый файл (%1) поставлен в План на проверку и сохранение; "
                             "исходные файлы и целевая папка пока не изменены.").arg(label)
                        : tr("Скрипт AutoCAD Core Console выполнен в изолированной песочнице. "
                             "Итоговые файлы (%1 шт., включая %2) поставлены в План на проверку и сохранение; "
                             "исходные файлы и целевая папка пока не изменены.").arg(stagedIds.size()).arg(label));
    } else if (!primaryDraft.isEmpty()) {
        rObj.insert(QStringLiteral("note"),
                    tr("Скрипт AutoCAD Core Console выполнен в изолированной песочнице; "
                       "итоговый файл подготовлен во временной папке: %1.").arg(QDir::toNativeSeparators(primaryDraft)));
    }
    resultEnvelope.insert(QStringLiteral("result"), rObj);
}

QString AiChatSessionPane::resolveActiveTwinDraftForArgs(const QJsonObject &args) const
{
    if (mActiveTwinDraftByTargetPath.isEmpty() || args.value(QStringLiteral("twin_json")).isObject()) {
        return QString();
    }
    auto checkKey = [&](const QString &raw) -> QString {
        if (raw.trimmed().isEmpty()) return QString();
        const QString canon = canonicalizePathResolvingMissingSuffix(raw).toLower();
        const QString hit = mActiveTwinDraftByTargetPath.value(canon);
        if (!hit.isEmpty() && QFileInfo::exists(hit)) {
            return hit;
        }
        return QString();
    };

    const QString fp = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (!fp.isEmpty()) {
        if (QString h = checkKey(fp); !h.isEmpty()) return h;
        if (QFileInfo(fp).isRelative()) {
            const QString pr = args.value(QStringLiteral("project_root")).toString().trimmed();
            if (!pr.isEmpty()) {
                if (QString h = checkKey(QDir(pr).filePath(fp)); !h.isEmpty()) return h;
            }
            const QString fdir = args.value(QStringLiteral("folder_path")).toString().trimmed();
            if (!fdir.isEmpty()) {
                if (QString h = checkKey(QDir(fdir).filePath(fp)); !h.isEmpty()) return h;
            }
            for (const QString &root : mAttachedLocalFolders) {
                if (QString h = checkKey(QDir(root).filePath(fp)); !h.isEmpty()) return h;
            }
        }
    }
    for (const char *k : {"output_path", "folder_path", "project_root"}) {
        const QString dirOrPath = args.value(QLatin1String(k)).toString().trimmed();
        if (dirOrPath.isEmpty()) continue;
        if (QString h = checkKey(dirOrPath); !h.isEmpty()) return h;
        if (QString h = checkKey(QDir(dirOrPath).filePath(QStringLiteral("00_Brief/project_twin.json"))); !h.isEmpty()) return h;
        if (QString h = checkKey(QDir(dirOrPath).filePath(QStringLiteral("project_twin.json"))); !h.isEmpty()) return h;
    }
    for (const QString &root : mAttachedLocalFolders) {
        if (QString h = checkKey(root); !h.isEmpty()) return h;
        if (QString h = checkKey(QDir(root).filePath(QStringLiteral("00_Brief/project_twin.json"))); !h.isEmpty()) return h;
    }
    return QString();
}

QJsonObject AiChatSessionPane::handleToolInPlanMode(const AiToolCall &tc, const AiToolExecutionContext &accessCtx)
{
    if (tc.name == "open_ui_view" ||
        (tc.name == "open_plot_in_editor" && tc.arguments.value("mode").toString("view").toLower() != "edit")) {
        return mService->executeTool(tc.name, tc.arguments, accessCtx);
    }

    if (tc.name == QLatin1String("save_project_twin")) {
        if (tc.arguments.value(QStringLiteral("get_schema")).toBool(false)) {
            return mService->executeTool(tc.name, tc.arguments, accessCtx);
        }

        // Resolve intended local target path inside attached folder(s)
        QString rawTarget = tc.arguments.value(QStringLiteral("output_path")).toString().trimmed();
        if (rawTarget.isEmpty()) {
            rawTarget = tc.arguments.value(QStringLiteral("file_path")).toString().trimmed();
        }
        QString baseRoot = tc.arguments.value(QStringLiteral("project_root")).toString().trimmed();
        if (baseRoot.isEmpty()) {
            baseRoot = tc.arguments.value(QStringLiteral("folder_path")).toString().trimmed();
        }
        if (baseRoot.isEmpty() && !mAttachedLocalFolders.isEmpty()) {
            baseRoot = mAttachedLocalFolders.first();
        }
        if (rawTarget.isEmpty()) {
            rawTarget = baseRoot.isEmpty()
                ? QStringLiteral("00_Brief/project_twin.json")
                : QDir(baseRoot).filePath(QStringLiteral("00_Brief/project_twin.json"));
        } else if (QFileInfo(rawTarget).isRelative() && !baseRoot.isEmpty()) {
            rawTarget = QDir(baseRoot).filePath(rawTarget);
        }

        const QString canonTarget = canonicalizePathResolvingMissingSuffix(rawTarget).toLower();
        const QString canonRoot = baseRoot.isEmpty()
            ? QString()
            : canonicalizePathResolvingMissingSuffix(baseRoot).toLower();
        const QString prevDraft = mActiveTwinDraftByTargetPath.value(canonTarget);
        const bool reusePrev = !prevDraft.isEmpty() && QFileInfo::exists(prevDraft);

        const QString baseTempDir = AiCadOfficeEngine::defaultTempDir();
        QDir().mkpath(baseTempDir);
        const QString draftPath = reusePrev
            ? prevDraft
            : QDir(baseTempDir).filePath(QStringLiteral("project_twin_draft_%1.json")
                                             .arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));

        QJsonObject localArgs = tc.arguments;
        localArgs.insert(QStringLiteral("output_path"), draftPath);
        if (!localArgs.value(QStringLiteral("twin_json")).isObject() && reusePrev) {
            localArgs.insert(QStringLiteral("file_path"), prevDraft);
        } else {
            localArgs.remove(QStringLiteral("file_path"));
        }
        if (!baseRoot.isEmpty() && !localArgs.contains(QStringLiteral("project_root"))) {
            localArgs.insert(QStringLiteral("project_root"), baseRoot);
        }

        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        draftCtx.allowLocalExport = true;
        draftCtx.allowTempFiles = true;
        QJsonObject genRes = mService->executeTool(tc.name, localArgs, draftCtx);
        if (!genRes.value(QStringLiteral("ok")).toBool(false)) {
            return genRes;
        }

        if (!canonTarget.isEmpty()) {
            mActiveTwinDraftByTargetPath.insert(canonTarget, draftPath);
        }
        if (!canonRoot.isEmpty()) {
            mActiveTwinDraftByTargetPath.insert(canonRoot, draftPath);
        }

        QJsonObject stageOrigArgs = tc.arguments;
        stageOrigArgs.insert(QStringLiteral("output_path"), rawTarget);
        bool stagedTmp = false;
        tryStageLocalFolderSaveAction(tc.name, stageOrigArgs, draftPath, reusePrev ? prevDraft : QString(), genRes, stagedTmp);

        QJsonObject rObj = genRes.value(QStringLiteral("result")).toObject();
        rObj.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(draftPath));
        rObj.insert(QStringLiteral("draft_file_path"), QDir::toNativeSeparators(draftPath));
        genRes.insert(QStringLiteral("result"), rObj);
        return genRes;
    }

    // ECO02: universal workspace file writer. PlanStaging writes a temp draft and queues a
    // save_local_file action; the target folder is untouched until the plan is approved.
    if (tc.name == QLatin1String("write_workspace_file")) {
        auto errEnvelope = [](const QString &code, const QString &msg) {
            return QJsonObject{{QStringLiteral("ok"), false},
                               {QStringLiteral("error"), msg},
                               {QStringLiteral("error_code"), code}};
        };
        QJsonObject args = tc.arguments;
        QString rawTarget = args.value(QStringLiteral("file_path")).toString().trimmed();
        if (rawTarget.isEmpty()) rawTarget = args.value(QStringLiteral("output_path")).toString().trimmed();
        if (rawTarget.isEmpty()) {
            return errEnvelope(QStringLiteral("invalid_arguments"),
                               tr("Укажите file_path (или output_path) — путь внутри прикреплённой рабочей папки."));
        }
        QString resolvedTarget, pathErr;
        if (!resolveAttachedLocalOutputPath(rawTarget, mAttachedLocalFolders, &resolvedTarget, &pathErr)) {
            return errEnvelope(QStringLiteral("path_outside_allowed_folders"), pathErr);
        }
        const bool overwrite = tc.arguments.contains(QStringLiteral("overwrite"))
            ? tc.arguments.value(QStringLiteral("overwrite")).toBool(true)
            : true;
        if (!overwrite && QFileInfo::exists(resolvedTarget)) {
            return errEnvelope(QStringLiteral("file_exists"),
                               tr("Целевой файл уже существует, а overwrite=false: %1. Укажите другой путь или overwrite=true (по умолчанию).")
                                   .arg(QDir::toNativeSeparators(resolvedTarget)));
        }
        const QString baseName = QFileInfo(resolvedTarget).fileName().isEmpty()
            ? QStringLiteral("workspace_file") : QFileInfo(resolvedTarget).fileName();
        const QString draftDir = AiCadOfficeEngine::defaultTempDir();
        QDir().mkpath(draftDir);
        const QString draftPath = QDir(draftDir).filePath(
            QStringLiteral("workspace_draft_%1_%2")
                .arg(QUuid::createUuid().toString(QUuid::Id128).left(8), baseName));

        QJsonObject draftArgs = args;
        draftArgs.insert(QStringLiteral("file_path"), draftPath);
        draftArgs.remove(QStringLiteral("output_path"));
        draftArgs.remove(QStringLiteral("_allowed_folders"));
        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        draftCtx.allowLocalExport = true;
        draftCtx.allowTempFiles = true;
        QJsonObject draftRes = mService->executeTool(QStringLiteral("write_workspace_file"), draftArgs, draftCtx);
        if (!draftRes.value(QStringLiteral("ok")).toBool()) {
            return draftRes;
        }
        QJsonObject stageOrigArgs = tc.arguments;
        stageOrigArgs.insert(QStringLiteral("output_path"), rawTarget);
        bool stagedTmp = false;
        tryStageLocalFolderSaveAction(tc.name, stageOrigArgs, draftPath, QString(), draftRes, stagedTmp);

        QJsonObject rObj = draftRes.value(QStringLiteral("result")).toObject();
        rObj.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(draftPath));
        rObj.insert(QStringLiteral("draft_file_path"), QDir::toNativeSeparators(draftPath));
        rObj.insert(QStringLiteral("staged_target_path"), QDir::toNativeSeparators(resolvedTarget));
        rObj.insert(QStringLiteral("note"),
                    tr("Файл «%1» подготовлен во временном черновике. Сохранение в прикреплённую папку (%2) поставлено в План на утверждение; целевая папка пока не изменена.")
                        .arg(baseName, QDir::toNativeSeparators(resolvedTarget)));
        draftRes.insert(QStringLiteral("result"), rObj);
        return draftRes;
    }

    // PlanStaging: execute AutoCAD Core Console strictly inside the isolated temp sandbox
    // (never modifying source DWGs or attached folders) and stage the FINAL produced artifacts
    // (e.g. plotted PDF / DWG / collected files) into AiPlanReviewDialog for human review.
    if (tc.name == QLatin1String("run_autocad_script")) {
        QJsonObject sandboxArgs;
        QString resolvedOut;
        QJsonObject prepErrEnv;
        if (!prepareAutocadScriptPlanArgs(tc.arguments, sandboxArgs, resolvedOut, prepErrEnv)) {
            return prepErrEnv;
        }
        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        draftCtx.allowTempFiles = true;
        QJsonObject runRes = mService->executeTool(tc.name, sandboxArgs, draftCtx);
        if (!runRes.value(QStringLiteral("ok")).toBool(false)) {
            return runRes;
        }
        bool stagedTmp = false;
        stageAutocadScriptPlanResults(tc.arguments, resolvedOut, runRes, stagedTmp);
        return runRes;
    }

    if (tc.name == QLatin1String("propagate_project_changes") &&
        !tc.arguments.value(QStringLiteral("dry_run")).toBool(false)) {
        QJsonObject stageArgs = tc.arguments;
        const QString activeTwinDraft = resolveActiveTwinDraftForArgs(stageArgs);
        if (!activeTwinDraft.isEmpty()) {
            stageArgs.insert(QStringLiteral("file_path"), activeTwinDraft);
            if (!stageArgs.contains(QStringLiteral("project_root")) && !mAttachedLocalFolders.isEmpty()) {
                stageArgs.insert(QStringLiteral("project_root"), mAttachedLocalFolders.first());
            }
        }
        stageArgs.insert(QStringLiteral("stage_only"), true);
        stageArgs.insert(QStringLiteral("apply"), false);
        stageArgs.insert(QStringLiteral("dry_run"), false);

        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        draftCtx.allowTempFiles = true;
        draftCtx.allowManagedLocalCad = true;
        QJsonObject stageRes = mService->executeTool(tc.name, stageArgs, draftCtx);
        if (!stageRes.value(QStringLiteral("ok")).toBool(false)) {
            return stageRes;
        }

        QJsonObject rObj = stageRes.value(QStringLiteral("result")).toObject();
        const int stagedCnt = rObj.value(QStringLiteral("staged_count")).toInt(0);
        if (stagedCnt <= 0) {
            rObj.insert(QStringLiteral("staged_for_review"), false);
            rObj.insert(QStringLiteral("db_modified"), false);
            rObj.insert(QStringLiteral("note"), tr("Устаревшие артефакты для каскадного обновления не обнаружены."));
            stageRes.insert(QStringLiteral("result"), rObj);
            return stageRes;
        }

        QJsonArray compactArts;
        QString firstPreviewPath;
        for (const QJsonValue &sv : rObj.value(QStringLiteral("steps")).toArray()) {
            const QJsonObject so = sv.toObject();
            compactArts.append(QJsonObject{
                {QStringLiteral("logical_id"), so.value(QStringLiteral("logical_id")).toString()},
                {QStringLiteral("path"), so.value(QStringLiteral("path")).toString()},
                {QStringLiteral("action"), so.value(QStringLiteral("action")).toString()},
                {QStringLiteral("status"), so.value(QStringLiteral("status")).toString()}
            });
            if (firstPreviewPath.isEmpty()) {
                const QString sp = so.value(QStringLiteral("staging_path")).toString().trimmed();
                if (!sp.isEmpty()) firstPreviewPath = sp;
            }
        }

        const QString canonTwinPath = rObj.value(QStringLiteral("twin_path")).toString().trimmed().isEmpty()
            ? tc.arguments.value(QStringLiteral("file_path")).toString().trimmed()
            : rObj.value(QStringLiteral("twin_path")).toString().trimmed();

        QJsonObject applyArgs = tc.arguments;
        applyArgs.insert(QStringLiteral("file_path"), canonTwinPath);
        if (!rObj.value(QStringLiteral("project_root")).toString().trimmed().isEmpty() &&
            applyArgs.value(QStringLiteral("project_root")).toString().trimmed().isEmpty()) {
            applyArgs.insert(QStringLiteral("project_root"), rObj.value(QStringLiteral("project_root")).toString());
        }
        applyArgs.insert(QStringLiteral("apply"), true);
        applyArgs.insert(QStringLiteral("stage_only"), false);
        applyArgs.insert(QStringLiteral("dry_run"), false);
        applyArgs.insert(QStringLiteral("_staged_artifacts"), compactArts);
        applyArgs.insert(QStringLiteral("_cascade_summary"),
                         rObj.value(QStringLiteral("cascade_plan")).toObject().value(QStringLiteral("summary")).toString());

        AiStagedAction act;
        act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
        act.toolName = QStringLiteral("propagate_project_changes");
        act.arguments = applyArgs;
        act.previewFilePath = firstPreviewPath;
        act.summary = describeAction(act.toolName, act.arguments);

        int existingIdx = -1;
        for (int i = 0; i < mStagedActions.size(); ++i) {
            if (mStagedActions.at(i).toolName == QLatin1String("propagate_project_changes") &&
                QDir::cleanPath(mStagedActions.at(i).arguments.value(QStringLiteral("file_path")).toString())
                    .compare(QDir::cleanPath(canonTwinPath), Qt::CaseInsensitive) == 0) {
                existingIdx = i;
                break;
            }
        }
        if (existingIdx >= 0) {
            act.id = mStagedActions.at(existingIdx).id;
            mStagedActions[existingIdx] = act;
        } else {
            mStagedActions.append(act);
        }
        updateStagingBar();

        appendSystemNote(tr("<b>Подготовлен пакет каскадного обновления (%1 артефакт., не-IR_* слои сохраняются):</b> ждёт утверждения в Плане.")
                             .arg(stagedCnt));

        rObj.insert(QStringLiteral("staged_for_review"), true);
        rObj.insert(QStringLiteral("staged_id"), act.id);
        rObj.insert(QStringLiteral("batch_steps_count"), stagedCnt);
        rObj.insert(QStringLiteral("db_modified"), false);
        rObj.insert(QStringLiteral("note"), tr("Черновики каскада подготовлены через AiDraftTransaction и поставлены единым пакетом в План на ревью."));
        stageRes.insert(QStringLiteral("result"), rObj);
        return stageRes;
    }

    if (planModeFileEditorTools().contains(tc.name)) {
        QJsonObject localArgs = tc.arguments;
        const bool wantNewVersion = localArgs.value("save_as_new_version").toBool(false);
        const int srcPlotId = localArgs.value("plot_id").toInt(localArgs.value("plot_id_new").toInt(0));
        const int targetProjectId = localArgs.value("target_project_id").toInt(
            localArgs.value("upload_to_project").toBool(false) ? localArgs.value("project_id").toInt(0) : 0);

        stripAllDbUploadArgs(localArgs, /*keepInputProjectId=*/true);
        sanitizeDraftOutputPathsForSandbox(localArgs);

        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        QJsonObject editRes = mService->executeTool(tc.name, localArgs, draftCtx);
        if (!editRes.value("ok").toBool()) {
            return editRes;
        }

        const QJsonObject editObj = editRes.value("result").toObject();
        const bool noEffective = AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
            tc.name, tc.arguments, editObj);
        const QString outPath = noEffective ? QString() : editObj.value("output_path").toString();
        const QString srcDraftPath = tc.arguments.value("file_path").toString().trimmed();
        const int existingChainIdx = !srcDraftPath.isEmpty()
            ? AiTranscriptRenderer::stagedUploadSupersedeIndex(
                  mStagedActions,
                  AiStagedAction{QString(), QStringLiteral("load_document_file"), QJsonObject(), QString(), outPath, {}, true},
                  srcDraftPath, mCurrentTurnStagedActionIds)
            : -1;
        if (!noEffective && !outPath.isEmpty() && ((wantNewVersion && srcPlotId > 0) || targetProjectId > 0 || existingChainIdx >= 0)) {
            QJsonObject uploadArgs = (existingChainIdx >= 0) ? mStagedActions.at(existingChainIdx).arguments : QJsonObject();
            if (wantNewVersion && srcPlotId > 0) {
                uploadArgs.insert("plot_id", srcPlotId);
                for (const QString &k : {"create_new_version", "version_int", "version_ext", "version_comment", "comment"}) {
                    if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
                }
            } else if (targetProjectId > 0) {
                uploadArgs.insert("project_id", targetProjectId);
                for (const QString &k : {"code", "sheet", "stage", "section", "name_top", "name", "notes",
                                         "type_id", "id_type", "tree_leaf_name", "tree_path", "version_int", "version_ext"}) {
                    if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
                }
            }
            const int reqTypeId = uploadArgs.value("plot_id").toInt(0) <= 0
                ? uploadArgs.value("type_id").toInt(uploadArgs.value("id_type").toInt(0))
                : 0;
            QString treePath, treeErr;
            if (reqTypeId > 0 && !AiCadOfficeEngine::validateTreeLeafForProject(uploadArgs.value("project_id").toInt(0), reqTypeId, &treePath, &treeErr)) {
                QJsonObject rObj = editRes.value("result").toObject();
                rObj.insert("staged_for_review", false);
                rObj.insert("db_modified", false);
                rObj.insert("upload_error", treeErr);
                rObj.insert("note", QStringLiteral("Отредактированный файл сохранён локально, но загрузка НЕ поставлена в план: %1. Вызовите list_document_tree_types(project_id=%2), затем load_document_file с верным type_id.")
                                        .arg(treeErr).arg(uploadArgs.value("project_id").toInt(0)));
                editRes.insert("result", rObj);
                return editRes;
            }
            const QString cleanPath = makeCleanStagedFilePath(outPath, uploadArgs);
            uploadArgs.insert("file_path", cleanPath);

            AiStagedAction act;
            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
            act.toolName = "load_document_file";
            act.arguments = uploadArgs;
            act.previewFilePath = cleanPath;
            {
                QList<AiChatImageItem> cImgs;
                QList<AiChatFileCard> cFiles;
                extractToolVisualsAndFiles(tc.name, editRes.value("result").toObject(),
                                           editRes.value("result").toObject().value("_vision_images").toArray(),
                                           sessionMediaDir(), cImgs, cFiles);
                for (const auto &im : cImgs) act.companionImages.append({im.filePath, im.caption});
            }
            act.summary = describeAction(act.toolName, act.arguments);
            act = upsertStagedUploadAction(act, srcDraftPath);

            QJsonObject rObj = editRes.value("result").toObject();
            rObj.insert("staged_for_review", true);
            rObj.insert("staged_id", act.id);
            rObj.insert("db_modified", false);
            rObj.insert("note", QStringLiteral("Отредактированный файл сохранён локально для проверки. Сохранение %1 обновлено в очереди ревью.")
                .arg(AiHostRegistry::identity().storageLabelAcc));
            editRes.insert("result", rObj);
        } else if (!noEffective && !outPath.isEmpty()) {
            bool stagedTmp = false;
            tryStageLocalFolderSaveAction(tc.name, tc.arguments, outPath, srcDraftPath, editRes, stagedTmp);
        }
        return editRes;
    }

    QStringList fileGenerators = planModeHeavyFileGeneratorTools();
    fileGenerators << QStringLiteral("generate_word_from_template") << QStringLiteral("generate_excel_from_template");
    const bool isCad3dCapabilities = (tc.name == QLatin1String("build_cad_3d") &&
                                      tc.arguments.value(QStringLiteral("mode")).toString().trimmed().compare(QLatin1String("capabilities"), Qt::CaseInsensitive) == 0);
    if (fileGenerators.contains(tc.name) && !isCad3dCapabilities) {
        QJsonObject localArgs = tc.arguments;
        const int targetProjectId = localArgs.contains("upload_project_id")
            ? localArgs.value("upload_project_id").toInt(0)
            : (localArgs.value("target_project_id").toInt(0) > 0
                   ? localArgs.value("target_project_id").toInt(0)
                   : localArgs.value("project_id").toInt(0));

        const bool keepInputPid = (tc.name == QStringLiteral("assemble_expertise_booklet") ||
                                   tc.name == QStringLiteral("generate_word_from_template") ||
                                   tc.name == QStringLiteral("generate_excel_from_template"));
        stripAllDbUploadArgs(localArgs, keepInputPid);
        if (tc.name == QLatin1String("build_dwg_from_twin") ||
            tc.name == QLatin1String("build_project_package_from_twin") ||
            tc.name == QLatin1String("project_2d_elevations_and_sections") ||
            tc.name == QLatin1String("build_ifc_from_twin")) {
            const QString activeTwinDraft = resolveActiveTwinDraftForArgs(localArgs);
            if (!activeTwinDraft.isEmpty()) {
                if (tc.name == QLatin1String("build_project_package_from_twin") &&
                    localArgs.contains(QStringLiteral("twin_path"))) {
                    localArgs.insert(QStringLiteral("twin_path"), activeTwinDraft);
                } else {
                    localArgs.insert(QStringLiteral("file_path"), activeTwinDraft);
                }
                if (!localArgs.contains(QStringLiteral("project_root")) && !mAttachedLocalFolders.isEmpty()) {
                    localArgs.insert(QStringLiteral("project_root"), mAttachedLocalFolders.first());
                }
            }
        }
        sanitizeDraftOutputPathsForSandbox(localArgs);
        if (tc.name == QLatin1String("build_project_package_from_twin") ||
            tc.name == QLatin1String("render_ifc_views") ||
            tc.name == QLatin1String("build_cad_3d")) {
            const QString curOutDir = localArgs.value(QStringLiteral("output_dir")).toString().trimmed();
            bool insideAttached = false;
            if (!curOutDir.isEmpty()) {
                const QString curCanon = QDir::cleanPath(QFileInfo(curOutDir).absoluteFilePath());
                for (const QString &af : mAttachedLocalFolders) {
                    const QString afCanon = QDir::cleanPath(QFileInfo(af).absoluteFilePath());
                    if (curCanon.compare(afCanon, Qt::CaseInsensitive) == 0 ||
                        curCanon.startsWith(afCanon + QLatin1Char('/'), Qt::CaseInsensitive)) {
                        insideAttached = true;
                        break;
                    }
                }
            }
            if (curOutDir.isEmpty() || insideAttached) {
                const QString prefix = (tc.name == QLatin1String("render_ifc_views"))
                    ? QStringLiteral("ifc_views_%1")
                    : ((tc.name == QLatin1String("build_cad_3d"))
                           ? QStringLiteral("cad3d_%1")
                           : QStringLiteral("twin_pkg_%1"));
                const QString tempPkgDir = QDir(AiCadOfficeEngine::defaultTempDir())
                    .filePath(prefix.arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));
                QDir().mkpath(tempPkgDir);
                localArgs.insert(QStringLiteral("output_dir"), QDir::toNativeSeparators(tempPkgDir));
                if (tc.name == QLatin1String("build_project_package_from_twin")) {
                    localArgs.insert(QStringLiteral("project_root"), QDir::toNativeSeparators(tempPkgDir));
                }
            }
        }

        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        QJsonObject genRes = mService->executeTool(tc.name, localArgs, draftCtx);
        if (!genRes.value("ok").toBool()) {
            return genRes;
        }

        const QString outPath = genRes.value("result").toObject().value("output_path").toString();
        if ((tc.name == QLatin1String("build_project_package_from_twin") ||
             tc.name == QLatin1String("render_ifc_views") ||
             tc.name == QLatin1String("build_cad_3d")) &&
            !mAttachedLocalFolders.isEmpty()) {
            bool stagedTmp = false;
            tryStageLocalFolderPackageAction(tc.name, tc.arguments, genRes, stagedTmp);
        } else if (targetProjectId > 0 && !outPath.isEmpty()) {
            QJsonObject uploadArgs;
            uploadArgs.insert("project_id", targetProjectId);
            for (const QString &k : {"code", "sheet", "stage", "section", "name_top", "name", "notes",
                                     "type_id", "id_type", "tree_leaf_name", "tree_path", "version_int", "version_ext"}) {
                if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
            }
            if (tc.arguments.contains("upload_name_top")) uploadArgs.insert("name_top", tc.arguments.value("upload_name_top"));
            if (tc.arguments.contains("upload_name_bottom")) uploadArgs.insert("name_bottom", tc.arguments.value("upload_name_bottom"));
            const QJsonObject gs = tc.arguments.value("gost_sheet").toObject();
            if (!uploadArgs.contains("code") && !gs.value("code").toString().trimmed().isEmpty()) uploadArgs.insert("code", gs.value("code"));
            if (!uploadArgs.contains("name") && !gs.value("name").toString().trimmed().isEmpty()) uploadArgs.insert("name", gs.value("name"));
            if (!uploadArgs.contains("sheet") && !gs.value("sheet").toString().trimmed().isEmpty()) uploadArgs.insert("sheet", gs.value("sheet"));
            const int reqTypeId = uploadArgs.value("type_id").toInt(uploadArgs.value("id_type").toInt(0));
            QString treePath, treeErr;
            if (reqTypeId > 0 && !AiCadOfficeEngine::validateTreeLeafForProject(targetProjectId, reqTypeId, &treePath, &treeErr)) {
                QJsonObject rObj = genRes.value("result").toObject();
                rObj.insert("staged_for_review", false);
                rObj.insert("db_modified", false);
                rObj.insert("upload_error", treeErr);
                rObj.insert("note", QStringLiteral("Файл создан локально, но загрузка НЕ поставлена в план: %1. Вызовите list_document_tree_types(project_id=%2), затем load_document_file(file_path=..., project_id=%2, type_id=...).")
                                        .arg(treeErr).arg(targetProjectId));
                genRes.insert("result", rObj);
                return genRes;
            }
            const QString cleanPath = makeCleanStagedFilePath(outPath, uploadArgs);
            uploadArgs.insert("file_path", cleanPath);

            AiStagedAction act;
            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
            act.toolName = "load_document_file";
            act.arguments = uploadArgs;
            act.previewFilePath = cleanPath;
            {
                QList<AiChatImageItem> cImgs;
                QList<AiChatFileCard> cFiles;
                extractToolVisualsAndFiles(tc.name, genRes.value("result").toObject(),
                                           genRes.value("result").toObject().value("_vision_images").toArray(),
                                           sessionMediaDir(), cImgs, cFiles);
                for (const auto &im : cImgs) act.companionImages.append({im.filePath, im.caption});
            }
            act.summary = describeAction(act.toolName, act.arguments);
            act = upsertStagedUploadAction(act);

            QJsonObject rObj = genRes.value("result").toObject();
            rObj.insert("staged_for_review", true);
            rObj.insert("staged_id", act.id);
            rObj.insert("db_modified", false);
            rObj.insert("note", "Файл создан локально в черновике. Загрузка в проект поставлена в план на ревью.");
            genRes.insert("result", rObj);
        } else if (!outPath.isEmpty()) {
            bool stagedTmp = false;
            tryStageLocalFolderSaveAction(tc.name, tc.arguments, outPath, QString(), genRes, stagedTmp);
        }
        return genRes;
    }

    if (tc.name == "update_project_knowledge") {
        const int pid = tc.arguments.value("project_id").toInt(0);
        const QString newMd = tc.arguments.value("content_md").toString().trimmed();
        const QString mode = tc.arguments.value("mode").toString("append").trimmed().toLower();
        QString previewMd = newMd;
        if (mode != "replace" && pid > 0) {
            const auto existing = AiSessionStore::loadProjectKnowledge(pid);
            if (existing.exists && !existing.contentMd.trimmed().isEmpty()) {
                previewMd = existing.contentMd.trimmed() + "\n\n---\n\n### Новое дополнение (черновик)\n\n" + newMd;
            }
        }
        const QString baseDir = AiCadOfficeEngine::defaultTempDir();
        QDir().mkpath(baseDir);
        const QString previewPath = baseDir + QString("kb_preview_%1_%2.md").arg(pid).arg(QUuid::createUuid().toString(QUuid::Id128).left(6));
        QFile pf(previewPath);
        if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            pf.write(previewMd.toUtf8());
            pf.close();
        }

        AiStagedAction act;
        act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
        act.toolName = tc.name;
        act.arguments = tc.arguments;
        act.previewFilePath = previewPath;
        act.summary = describeAction(tc.name, tc.arguments);
        mStagedActions.append(act);
        updateStagingBar();

        appendSystemNote(tr("<b>Черновик базы знаний проекта #%1 готов:</b> <a href=\"file:///%2\">Открыть предпросмотр</a> (сохранение %3 ждёт утверждения)")
                             .arg(pid)
                             .arg(QString(previewPath).replace('\\', '/').toHtmlEscaped(),
                                  AiHostRegistry::identity().storageLabelLoc));

        return QJsonObject{
            {"ok", true},
            {"result", QJsonObject{
                {"staged_for_review", true},
                {"staged_id", act.id},
                {"db_modified", false},
                {"preview_path", previewPath},
                {"summary", act.summary},
                {"note", "Черновик обновления базы знаний подготовлен и поставлен на проверку инженеру."}
            }}
        };
    }

    if (tc.name == QLatin1String("load_document_file") && tc.arguments.value("plot_id").toInt(0) <= 0) {
        const int pid = tc.arguments.value("project_id").toInt(0);
        const int tid = tc.arguments.value("type_id").toInt(tc.arguments.value("id_type").toInt(0));
        const QString leafHint = !tc.arguments.value("tree_leaf_name").toString().trimmed().isEmpty()
            ? tc.arguments.value("tree_leaf_name").toString().trimmed()
            : tc.arguments.value("tree_path").toString().trimmed();
        if (pid > 0 && tid > 0) {
            QString tp, err;
            if (!AiCadOfficeEngine::validateTreeLeafForProject(pid, tid, &tp, &err)) {
                return QJsonObject{{"ok", false}, {"error", err}};
            }
        } else if (pid > 0 && !leafHint.isEmpty()) {
            int resolvedTid = 0;
            QString tp, err;
            const QString ext = QFileInfo(tc.arguments.value("file_path").toString()).suffix().toLower();
            if (!AiCadOfficeEngine::resolveTreeLeafByNameForProject(pid, leafHint, ext, &resolvedTid, &tp, &err)) {
                return QJsonObject{{"ok", false}, {"error", err}};
            }
        }
    }
    if (tc.name == QLatin1String("update_plot_metadata")) {
        const int plotId = tc.arguments.value("plot_id").toInt(0);
        AiHostDocumentInfo docInfo;
        if (plotId > 0 && AiHostRegistry::host()->getDocumentInfo(plotId, docInfo)) {
            const int tid = tc.arguments.value("type_id").toInt(tc.arguments.value("id_type").toInt(0));
            const QString leafHint = !tc.arguments.value("tree_leaf_name").toString().trimmed().isEmpty()
                ? tc.arguments.value("tree_leaf_name").toString().trimmed()
                : tc.arguments.value("tree_path").toString().trimmed();
            if (tid > 0) {
                QString tp, err;
                if (!AiCadOfficeEngine::validateTreeLeafForProject(docInfo.projectId, tid, &tp, &err)) {
                    return QJsonObject{{"ok", false}, {"error", err}};
                }
            } else if (!leafHint.isEmpty()) {
                int resolvedTid = 0;
                QString tp, err;
                if (!AiCadOfficeEngine::resolveTreeLeafByNameForProject(docInfo.projectId, leafHint, docInfo.extension.toLower(), &resolvedTid, &tp, &err)) {
                    return QJsonObject{{"ok", false}, {"error", err}};
                }
            }
        }
    }

    AiStagedAction act;
    act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
    act.toolName = tc.name;
    act.arguments = tc.arguments;
    if (tc.arguments.contains("file_path")) {
        act.previewFilePath = tc.arguments.value("file_path").toString();
    } else if (tc.arguments.contains("tu_file_path")) {
        act.previewFilePath = tc.arguments.value("tu_file_path").toString();
    } else if (tc.arguments.contains("tu_app_file_path")) {
        act.previewFilePath = tc.arguments.value("tu_app_file_path").toString();
    } else if (tc.arguments.contains("initial_history_file_path")) {
        act.previewFilePath = tc.arguments.value("initial_history_file_path").toString();
    }
    act.summary = describeAction(tc.name, tc.arguments);
    if (act.toolName == QLatin1String("load_document_file") ||
        act.toolName == QLatin1String("create_document_version")) {
        if (!act.previewFilePath.isEmpty()) {
            const QString cleanPath = makeCleanStagedFilePath(act.previewFilePath, act.arguments);
            act.previewFilePath = cleanPath;
            act.arguments.insert("file_path", cleanPath);
            act.summary = describeAction(act.toolName, act.arguments);
        }
        act = upsertStagedUploadAction(act);
    } else {
        // S2-02: consolidate repeated host / IAiToolProvider writes targeting the same entity into 1 card
        auto customActionDedupeKey = [](const QString &tName, const QJsonObject &args) -> QString {
            const int pid = args.value(QStringLiteral("plot_id")).toInt(
                args.value(QStringLiteral("doc_id")).toInt(args.value(QStringLiteral("id")).toInt(0)));
            if (pid > 0) {
                return QStringLiteral("%1#plot:%2").arg(tName).arg(pid);
            }
            const QString strId = args.value(QStringLiteral("document_id")).toString(
                args.value(QStringLiteral("entity_id")).toString(
                    args.value(QStringLiteral("target_id")).toString())).trimmed();
            if (!strId.isEmpty()) {
                return QStringLiteral("%1#id:%2").arg(tName, strId.toLower());
            }
            return QString();
        };
        const QString newKey = customActionDedupeKey(act.toolName, act.arguments);
        int existingIdx = -1;
        if (!newKey.isEmpty()) {
            for (int i = 0; i < mStagedActions.size(); ++i) {
                if (customActionDedupeKey(mStagedActions.at(i).toolName, mStagedActions.at(i).arguments) == newKey) {
                    existingIdx = i;
                    break;
                }
            }
        }
        if (existingIdx >= 0) {
            act.id = mStagedActions.at(existingIdx).id;
            mStagedActions[existingIdx] = act;
        } else {
            mStagedActions.append(act);
        }
        updateStagingBar();
    }

    return QJsonObject{
        {"ok", true},
        {"result", QJsonObject{
            {"staged_for_review", true},
            {"staged_id", act.id},
            {"db_modified", false},
            {"summary", act.summary},
            {"note", QStringLiteral("Режим плана: действие добавлено в черновик. %1 ничего не сохранено до утверждения инженером.")
                         .arg(AiHostRegistry::identity().storageLabelAcc)}
        }}
    };
}

void AiChatSessionPane::syncOverlayDraftsToStagedActions()
{
    if (mExecutionMode != AiExecutionMode::PlanStaging) {
        return;
    }
    const QList<AiWorkspaceDraftEntry> consolidated = mWorkspaceOverlay.consolidatedStagedChanges();
    bool changed = false;

    for (const AiWorkspaceDraftEntry &entry : consolidated) {
        const QString targetClean = QDir::cleanPath(entry.logicalTargetPath);
        const QString targetKey = targetClean.toLower();
        QJsonObject args{
            {QStringLiteral("file_path"), entry.sandboxDraftPath},
            {QStringLiteral("target_path"), targetClean},
            {QStringLiteral("source_tool"), entry.sourceToolName},
            {QStringLiteral("initial_source_tool"), entry.initialSourceToolName},
            {QStringLiteral("existed_before"), entry.existedOnDiskBefore},
            {QStringLiteral("original_sha256"), entry.originalDiskSha256},
            {QStringLiteral("original_size_bytes"), static_cast<double>(entry.originalDiskSizeBytes)},
            {QStringLiteral("draft_sha256"), entry.sha256},
            {QStringLiteral("draft_size_bytes"), static_cast<double>(entry.sizeBytes)},
            {QStringLiteral("revision_count"), entry.revision},
            {QStringLiteral("tool_history"), QJsonArray::fromStringList(entry.toolHistory)}
        };

        const QString fileName = QFileInfo(targetClean).fileName();
        QString summary = entry.existedOnDiskBefore
            ? tr("Обновить локальный файл %1").arg(fileName)
            : tr("Создать локальный файл %1").arg(fileName);
        if (entry.revision > 1) {
            summary += tr(" (%1 правок за ход)").arg(entry.revision);
        }

        int existingIdx = -1;
        for (int i = 0; i < mStagedActions.size(); ++i) {
            const AiStagedAction &ex = mStagedActions.at(i);
            if (ex.toolName == QLatin1String("save_local_file") &&
                QDir::cleanPath(ex.arguments.value(QStringLiteral("target_path")).toString()).toLower() == targetKey) {
                existingIdx = i;
                break;
            }
        }

        if (existingIdx >= 0) {
            AiStagedAction &ex = mStagedActions[existingIdx];
            if (ex.arguments != args || ex.previewFilePath != entry.sandboxDraftPath || ex.summary != summary) {
                ex.arguments = args;
                ex.previewFilePath = entry.sandboxDraftPath;
                ex.summary = summary;
                changed = true;
            }
        } else {
            AiStagedAction act;
            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
            act.toolName = QStringLiteral("save_local_file");
            act.arguments = args;
            act.previewFilePath = entry.sandboxDraftPath;
            act.summary = summary;
            mStagedActions.append(act);
            mCurrentTurnStagedActionIds.insert(act.id);
            changed = true;
        }
    }

    if (changed) {
        updateStagingBar();
    }
}

void AiChatSessionPane::showToolLogDialog(int index)
{
    if (index < 0 || index >= mToolLogs.size()) return;
    const auto &entry = mToolLogs[index];

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Детали операции: %1").arg(entry.friendlyName));
    dlg.resize(680, 480);

    auto *layout = new QVBoxLayout(&dlg);
    const QString statusTxt = entry.staged ? tr("В плане (черновик)")
                                           : (entry.ok ? tr("Успешно") : tr("Ошибка"));
    QString headerHtml = tr("<b>Операция:</b> %1 (<code>%2</code>) · <b>Статус:</b> %3")
                             .arg(entry.friendlyName.toHtmlEscaped(),
                                  entry.toolName.toHtmlEscaped(),
                                  statusTxt);
    if (!entry.targetSummary.isEmpty()) {
        headerHtml += tr("<br><b>Объект / цель:</b> %1").arg(entry.targetSummary.toHtmlEscaped());
    }
    if (!entry.outcomeSummary.isEmpty()) {
        headerHtml += tr("<br><b>Краткий итог:</b> %1").arg(entry.outcomeSummary.toHtmlEscaped());
    }
    auto *hdrLbl = new QLabel(headerHtml, &dlg);
    hdrLbl->setWordWrap(true);
    layout->addWidget(hdrLbl);

    if (!entry.files.isEmpty()) {
        auto *artFrame = new QFrame(&dlg);
        artFrame->setFrameShape(QFrame::StyledPanel);
        auto *artLay = new QVBoxLayout(artFrame);
        artLay->setContentsMargins(6, 5, 6, 5);
        artLay->setSpacing(4);
        artLay->addWidget(new QLabel(tr("<b>Артефакты операции:</b>"), artFrame));

        const int maxDlgFiles = qMin(entry.files.size(), 8);
        for (int fiIdx = 0; fiIdx < maxDlgFiles; ++fiIdx) {
            const AiChatFileCard fc = entry.files.at(fiIdx);
            const QFileInfo ffi(fc.filePath);
            const QString ext = ffi.suffix().toLower();
            const QString fName = ffi.fileName().isEmpty() ? fc.label : ffi.fileName();
            QString icon = QStringLiteral("📎");
            if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) icon = QStringLiteral("📐");
            else if (ext == QLatin1String("pdf")) icon = QStringLiteral("📕");
            else if (ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf")) icon = QStringLiteral("📄");
            else if (ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) icon = QStringLiteral("📊");

            auto *row = new QHBoxLayout();
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(6);
            auto *openArtBtn = new QPushButton(QStringLiteral("%1 %2").arg(icon, fName), artFrame);
            openArtBtn->setCursor(Qt::PointingHandCursor);
            openArtBtn->setToolTip(QDir::toNativeSeparators(fc.filePath));
            connect(openArtBtn, &QPushButton::clicked, &dlg, [this, &dlg, fc]() {
                dlg.accept();
                openArtifactContextually(fc.filePath, fc.label);
            });
            auto *revealBtn = new QPushButton(tr("📁 Показать в папке"), artFrame);
            revealBtn->setCursor(Qt::PointingHandCursor);
            connect(revealBtn, &QPushButton::clicked, &dlg, [this, fc]() {
                revealFileInExplorer(fc.filePath);
            });
            row->addWidget(openArtBtn, 1);
            row->addWidget(revealBtn, 0);
            artLay->addLayout(row);
        }
        layout->addWidget(artFrame);
    }

    layout->addWidget(new QLabel(tr("Входные параметры:"), &dlg));
    auto *argsEdit = new QPlainTextEdit(entry.argsPretty, &dlg);
    argsEdit->setReadOnly(true);
    argsEdit->setMaximumHeight(150);
    layout->addWidget(argsEdit);

    layout->addWidget(new QLabel(tr("Результат / ответ:"), &dlg));
    auto *resEdit = new QPlainTextEdit(entry.resultPretty, &dlg);
    resEdit->setReadOnly(true);
    layout->addWidget(resEdit, 1);

    auto *btns = new QHBoxLayout();
    auto *copyBtn = new QPushButton(tr("Копировать всё"), &dlg);
    auto *closeBtn = new QPushButton(tr("Закрыть"), &dlg);
    connect(copyBtn, &QPushButton::clicked, &dlg, [&]() {
        QApplication::clipboard()->setText(
            QString("Tool: %1\nArgs:\n%2\n\nResult:\n%3").arg(entry.toolName, entry.argsPretty, entry.resultPretty));
    });
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    btns->addWidget(copyBtn);
    btns->addStretch(1);
    btns->addWidget(closeBtn);
    layout->addLayout(btns);

    dlg.exec();
}

void AiChatSessionPane::onReviewPlanClicked()
{
    if (mStagedActions.isEmpty()) return;

    const QList<AiStagedAction> beforeActions = mStagedActions;
    AiPlanReviewDialog dlg(&mStagedActions, isDarkTheme(), this, mService);
    connect(&dlg, &AiPlanReviewDialog::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
    dlg.exec();

    if (dlg.listModified()) {
        updateStagingBar();
    }
    if (dlg.outcome() == AiPlanReviewDialog::Outcome::DiscardAll) {
        QStringList discarded;
        for (const auto &a : beforeActions) discarded << a.summary;
        mStagedActions.clear();
        mActiveDwgDraftByPlotId.clear();
        mActiveTwinDraftByTargetPath.clear();
        mWorkspaceOverlay.discardAll();
        mReadToolCache.clear();
        updateStagingBar();
        mPendingPlanEvents.append(AiTranscriptRenderer::formatPlanDiscardContextNote(discarded, mStagedActions, true));
        appendSystemNote(tr("План изменений отклонён. Изменения %1 не сохранялись.")
                             .arg(AiHostRegistry::identity().storageLabelAcc));
        saveCurrentSession();
    } else if (dlg.outcome() == AiPlanReviewDialog::Outcome::ApproveSelected) {
        applyStagedActions(dlg.selectedIndices());
    } else if (dlg.outcome() == AiPlanReviewDialog::Outcome::RequestRevision) {
        QStringList lines;
        lines << tr("По ревью черновика плана нужна доработка (изменения пока не сохранены %1):")
                     .arg(AiHostRegistry::identity().storageLabelLoc);
        if (!dlg.uncheckedIndices().isEmpty()) {
            lines << tr("Пункты плана, с которых снята галочка (требуют правки/замены):");
            for (int idx : dlg.uncheckedIndices()) {
                if (idx >= 0 && idx < mStagedActions.size()) {
                    lines << QStringLiteral("- #%1: %2").arg(idx + 1).arg(mStagedActions[idx].summary);
                }
            }
        }
        if (!dlg.revisionFeedback().isEmpty()) {
            lines << tr("Замечание инженера: %1").arg(dlg.revisionFeedback());
        }
        if (mInputEdit) {
            mInputEdit->setPlainText(lines.join(QLatin1Char('\n')));
            if (!mBusy) {
                onSendClicked();
            }
        }
    } else if (dlg.listModified()) {
        QSet<QString> remainingIds;
        for (const auto &a : mStagedActions) remainingIds.insert(a.id);
        QStringList removed;
        for (const auto &a : beforeActions) {
            if (!remainingIds.contains(a.id)) {
                removed << a.summary;
                if (a.toolName == QLatin1String("load_document_file")) {
                    const int pid = a.arguments.value(QStringLiteral("plot_id")).toInt(0);
                    if (pid > 0) mActiveDwgDraftByPlotId.remove(pid);
                } else if (a.toolName == QLatin1String("save_local_file")) {
                    const QString tgt = a.arguments.value(QStringLiteral("target_path")).toString().trimmed();
                    if (!tgt.isEmpty()) mWorkspaceOverlay.discardTarget(tgt);
                }
            }
        }
        if (!removed.isEmpty()) {
            mReadToolCache.clear();
            mPendingPlanEvents.append(AiTranscriptRenderer::formatPlanDiscardContextNote(removed, mStagedActions, false));
            saveCurrentSession();
        }
    }
}

void AiChatSessionPane::onApproveAllStagedClicked()
{
    if (mStagedActions.isEmpty()) return;
    const auto ans = QMessageBox::question(
        this,
        tr("Утверждение плана изменений"),
        tr("Сохранить все %1 запланированных изменений (%2)?")
            .arg(mStagedActions.size())
            .arg(AiHostRegistry::identity().storageLabelLoc),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes) return;

    QList<int> all;
    for (int i = 0; i < mStagedActions.size(); ++i) all.append(i);
    applyStagedActions(all);
}

void AiChatSessionPane::onDiscardPlanClicked()
{
    if (mStagedActions.isEmpty()) return;
    QStringList discarded;
    for (const auto &a : mStagedActions) discarded << a.summary;
    mStagedActions.clear();
    mActiveDwgDraftByPlotId.clear();
    mActiveTwinDraftByTargetPath.clear();
    mWorkspaceOverlay.discardAll();
    mReadToolCache.clear();
    updateStagingBar();
    mPendingPlanEvents.append(AiTranscriptRenderer::formatPlanDiscardContextNote(discarded, mStagedActions, true));
    appendSystemNote(tr("Черновик плана очищен. Изменения %1 не сохранялись.")
                         .arg(AiHostRegistry::identity().storageLabelAcc));
    saveCurrentSession();
}

QString AiChatSessionPane::resolveLocalToolFilePath(const QString &rawPath) const
{
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) return {};
    const QFileInfo fi(trimmed);
    if (fi.isAbsolute()) {
        return QDir::cleanPath(fi.absoluteFilePath());
    }
    if (!mAttachedLocalFolders.isEmpty()) {
        return QDir::cleanPath(QDir(mAttachedLocalFolders.first()).filePath(trimmed));
    }
    return QDir::cleanPath(fi.absoluteFilePath());
}

void AiChatSessionPane::updateUndoTurnBarUi()
{
    if (!mUndoTurnBar || !mUndoTurnLabel || !mUndoTurnFilesBtn) return;
    const bool show = (mExecutionMode != AiExecutionMode::PlanStaging) && mLastTurnFileJournal.hasRollbackableChanges();
    mUndoTurnBar->setVisible(show);
    mUndoTurnFilesBtn->setVisible(show);
    if (show) {
        const int cnt = mLastTurnFileJournal.changedFileCount();
        mUndoTurnLabel->setText(tr("За последний ход изменено/создано файлов: %1").arg(cnt));
        mUndoTurnFilesBtn->setEnabled(!mBusy);
    }
}

bool AiChatSessionPane::undoLastTurnFileChanges(QString *summaryOut)
{
    if (!mLastTurnFileJournal.hasRollbackableChanges()) {
        if (summaryOut) *summaryOut = tr("Нет изменений файлов последнего хода для отката.");
        updateUndoTurnBarUi();
        return false;
    }

    QStringList restored, deleted;
    QString err;
    const bool ok = mLastTurnFileJournal.rollbackAll(restored, deleted, &err);
    updateUndoTurnBarUi();

    if (!ok) {
        const QString msg = tr("Ошибка отката последних изменений файлов: %1").arg(err);
        if (summaryOut) *summaryOut = msg;
        appendSystemNote(msg.toHtmlEscaped(), true);
        return false;
    }

    QStringList parts;
    if (!restored.isEmpty()) {
        QStringList names;
        for (const QString &p : restored) names << QFileInfo(p).fileName();
        parts << tr("восстановлены: %1").arg(names.join(QStringLiteral(", ")));
    }
    if (!deleted.isEmpty()) {
        QStringList names;
        for (const QString &p : deleted) names << QFileInfo(p).fileName();
        parts << tr("удалены новые: %1").arg(names.join(QStringLiteral(", ")));
    }
    const QString summary = tr("↶ Откат последних изменений файлов выполнен (%1).")
                                .arg(parts.isEmpty() ? tr("без изменений") : parts.join(QStringLiteral("; ")));
    if (summaryOut) *summaryOut = summary;

    // Inform both the engineer (chat UI) and the LLM (conversation history) about the rollback
    appendSystemNote(summary.toHtmlEscaped());
    mMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("system")},
        {QStringLiteral("content"),
         QStringLiteral("[Система: Пользователь откатил последние изменения файлов хода — %1. "
                        "Учитывай это состояние файлов в следующих шагах.]")
             .arg(parts.join(QStringLiteral("; ")))}
    });
    mReadToolCache.clear();
    notifySessionFilesChanged();
    saveCurrentSession();
    return true;
}

void AiChatSessionPane::onUndoLastTurnFilesClicked()
{
    undoLastTurnFileChanges(nullptr);
}

void AiChatSessionPane::applyStagedActions(const QList<int> &indices)
{
    if (!mService || mApplyingPlan) return;
    QList<int> valid;
    for (int idx : indices) {
        if (idx >= 0 && idx < mStagedActions.size()) valid.append(idx);
    }
    if (valid.isEmpty()) return;

    mApplyingPlan = true;
    mPlanApplyQueue = valid;
    mPlanApplyTotal = valid.size();
    mPlanApplyDone = 0;
    mPlanApplyOk = 0;
    mPlanApplyFail = 0;
    mPlanApplySucceededSet.clear();
    mPlanApplyOutcomes.clear();
    updateStagingBar();
    QTimer::singleShot(0, this, &AiChatSessionPane::processNextStagedAction);
}

void AiChatSessionPane::processNextStagedAction()
{
    if (!mApplyingPlan || !mService) return;
    if (mPlanApplyQueue.isEmpty()) {
        finalizePlanApply();
        return;
    }

    const int idx = mPlanApplyQueue.takeFirst();
    if (idx < 0 || idx >= mStagedActions.size()) {
        QTimer::singleShot(0, this, &AiChatSessionPane::processNextStagedAction);
        return;
    }
    const AiStagedAction act = mStagedActions[idx];
    if (mStagingLabel) {
        mStagingLabel->setText(tr("⏳ Сохранение %1 (%2/%3): %4")
                                   .arg(AiHostRegistry::identity().storageLabelLoc)
                                   .arg(mPlanApplyDone + 1)
                                   .arg(mPlanApplyTotal)
                                   .arg(act.summary.left(90)));
    }

    const AiToolExecutionContext approvedCtx = AiToolExecutionContext::makeApprovedPlanAction(
        mAttachedLocalFolders,
        mPrivacyConfig.allowedPolicy != AiAllowedCloudPolicy::LocalOnly);

    if (act.toolName == QLatin1String("save_local_file")) {
        const QString srcPath = act.arguments.value(QStringLiteral("file_path")).toString();
        const QString targetPath = act.arguments.value(QStringLiteral("target_path")).toString();
        QString saveErr;
        const bool ok = mWorkspaceOverlay.hasDraft(targetPath)
            ? mWorkspaceOverlay.applyTargetToDisk(targetPath, &saveErr)
            : executeLocalFileSaveAction(srcPath, targetPath, mAttachedLocalFolders, &saveErr);
        QJsonObject res;
        res.insert(QStringLiteral("ok"), ok);
        if (ok) {
            res.insert(QStringLiteral("result"), QJsonObject{
                {QStringLiteral("saved"), true},
                {QStringLiteral("source_path"), srcPath},
                {QStringLiteral("target_path"), targetPath}
            });
        } else {
            res.insert(QStringLiteral("error"), saveErr);
        }
        finishStagedActionStep(idx, act, res);
        return;
    }

    // Run heavy background-safe tools off the GUI thread so the application stays responsive!
    if (AiAgentService::isHeavyBackgroundTool(act.toolName)) {
        AiBackgroundToolTask task;
        QString prepErr;
        AiToolAccessDecision prepDec;
        if (!mService->prepareBackgroundTool(act.toolName, act.arguments, approvedCtx, task, &prepErr, &prepDec)) {
            finishStagedActionStep(idx, act, !prepDec.allowed && !prepDec.denialCode.isEmpty()
                                                 ? AiToolAccessPolicy::makeDeniedResponse(prepDec)
                                                 : QJsonObject{{"ok", false}, {"error", prepErr}});
            return;
        }
        QPointer<AiChatSessionPane> guard(this);
        QThread *worker = QThread::create([guard, idx, act, task]() {
#ifdef Q_OS_WIN
            const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#endif
            const QJsonObject rawRes = AiAgentService::executeBackgroundTool(task.toolName, task.workerArgs);
#ifdef Q_OS_WIN
            if (SUCCEEDED(comHr)) CoUninitialize();
#endif
            QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, idx, act, task, rawRes]() {
                if (!guard || !guard->mService) {
                    for (const QString &tmp : task.tempFilesToCleanup) {
                        if (!tmp.isEmpty() && QFileInfo::exists(tmp)) QFile::remove(tmp);
                    }
                    return;
                }
                const QJsonObject finalRes = guard->mService->finalizeBackgroundTool(task, rawRes);
                guard->finishStagedActionStep(idx, act, finalRes);
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
        return;
    }

    // GUI/DB-thread tools execute one per event-loop turn so Qt paints progress smoothly between steps
    const QJsonObject res = mService->executeTool(act.toolName, act.arguments, approvedCtx);
    finishStagedActionStep(idx, act, res);
}

void AiChatSessionPane::finishStagedActionStep(int idx, const AiStagedAction &act, const QJsonObject &res)
{
    if (!mApplyingPlan) return;
    mPlanApplyDone++;
    AiExecutedPlanOutcome out;
    out.stagedId = act.id;
    out.toolName = act.toolName;
    out.summary = act.summary;
    out.ok = res.value("ok").toBool();
    if (out.ok) {
        mPlanApplyOk++;
        mPlanApplySucceededSet.insert(idx);
        if (act.toolName == QLatin1String("load_document_file")) {
            const int appliedPid = act.arguments.value(QStringLiteral("plot_id")).toInt(0);
            if (appliedPid > 0) mActiveDwgDraftByPlotId.remove(appliedPid);
        } else if (act.toolName == QLatin1String("save_local_file")) {
            const QString tgt = act.arguments.value(QStringLiteral("target_path")).toString().trimmed();
            if (!tgt.isEmpty()) {
                mWorkspaceOverlay.discardTarget(tgt);
            }
            if (tgt.endsWith(QLatin1String(".json"), Qt::CaseInsensitive)) {
                mActiveTwinDraftByTargetPath.clear();
                mInjectedFolderTwinSig.clear();
                mAttachedFolderTwinStatus.clear();
            }
        } else if (act.toolName == QLatin1String("propagate_project_changes")) {
            mInjectedFolderTwinSig.clear();
            mAttachedFolderTwinStatus.clear();
        }
        out.resultObj = res.value("result").toObject();
        const int savedPlotId = out.resultObj.value("new_plot_id").toInt(
            out.resultObj.value("updated_plot_id").toInt(out.resultObj.value("plot_id").toInt(0)));
        const QString savedTreePath = !out.resultObj.value("tree_path").toString().trimmed().isEmpty()
            ? out.resultObj.value("tree_path").toString().trimmed()
            : out.resultObj.value("new_tree_path").toString().trimmed();
        QString extraHtml;
        if (savedPlotId > 0) {
            extraHtml += tr(" · <a href=\"vproject://plot/%1\">Документ #%1</a>").arg(savedPlotId);
        }
        if (!savedTreePath.isEmpty()) {
            extraHtml += tr(" · ветка «%1»").arg(savedTreePath.toHtmlEscaped());
        }
        appendSystemNote(tr("<b>Сохранено %1:</b> %2 → Готово%3")
                             .arg(AiHostRegistry::identity().storageLabelLoc,
                                  act.summary.toHtmlEscaped(), extraHtml));
    } else {
        mPlanApplyFail++;
        out.error = res.value("error").toString();
        appendSystemNote(tr("<b>Ошибка сохранения:</b> %1 → %2")
                             .arg(act.summary.toHtmlEscaped(), out.error.toHtmlEscaped()),
                         true);
    }
    mPlanApplyOutcomes.append(out);

    QTimer::singleShot(0, this, &AiChatSessionPane::processNextStagedAction);
}

void AiChatSessionPane::finalizePlanApply()
{
    mApplyingPlan = false;
    QList<AiStagedAction> remaining;
    for (int i = 0; i < mStagedActions.size(); ++i) {
        if (!mPlanApplySucceededSet.contains(i)) {
            remaining.append(mStagedActions[i]);
        }
    }
    mStagedActions = remaining;
    updateStagingBar();

    if (mPlanApplyOk > 0) {
        // Invalidate read-tool cache so follow-up queries see the freshly saved documents/metadata/branches!
        mReadToolCache.clear();
        if (!mAttachedLocalFolders.isEmpty()) {
            checkAttachedFolderTwinSync(false);
        }
    }
    if (!mPlanApplyOutcomes.isEmpty()) {
        mPendingPlanEvents.append(AiTranscriptRenderer::formatPlanExecutionContextNote(mPlanApplyOutcomes, mStagedActions));
    }

    appendSystemNote(tr("<b>Итог сохранения (%1):</b> успешно: %2, ошибок: %3.")
                         .arg(AiHostRegistry::identity().storageLabelLoc)
                         .arg(mPlanApplyOk).arg(mPlanApplyFail),
                     mPlanApplyFail > 0);
    mPlanApplySucceededSet.clear();
    mPlanApplyOutcomes.clear();
    saveCurrentSession();
}

void AiChatSessionPane::resetConversation()
{
    mCurrentSessionId = AiSessionStore::generateSessionId();
    mCurrentSessionTitle.clear();
    mCurrentSessionCreatedAt = QDateTime::currentDateTime();
    mCurrentSessionProjectId = 0;
    mHasUnreadUpdate = false;
    mHasLastError = false;
    mInjectedKnowledgeProjects.clear();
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
    updateStagingBar();
    updateDeliverablesBar();
    updateAttachmentsBar();
    hideQuickChoices();
    updateIdleStatusLabel();
    mWelcomeCardsVisible = false;
    mWelcomeCardsAnchorPos = -1;
    mSessionDirty = false;
    mChatView->clear();
    mWelcomeCardsAnchorPos = 0;
    const auto p = currentProfile();
    const int savedCount = AiSessionStore::listSessions().size();
    const QString sessionsHint = savedCount > 0
        ? tr("<br>Сохранённых сессий: <b>%1</b> (выпадающий список сессий сверху · %2).")
              .arg(savedCount)
              .arg(AiSessionStore::isDbSessionStorageAvailable()
                       ? AiHostRegistry::identity().storageLabelLoc
                       : tr("локально"))
        : QString();
    appendSystemNote(tr("Профиль: <b>%1</b> · модель <code>%2</code> · %3<br>"
                        "Режим: <b>%4</b> · Подсказка: правый клик по документу проекта → «Добавить в чат ИИ» или перетащите файл/скриншот (<code>Ctrl+V</code>) в поле ввода.%5")
                         .arg(p.displayName.toHtmlEscaped(),
                              p.model.toHtmlEscaped(),
                              p.supportsVision ? tr("<b>👁 Vision</b>") : tr("<b>📝 Текст</b>"),
                              mModeCombo ? mModeCombo->currentText().toHtmlEscaped() : tr("Режим плана"),
                              sessionsHint));

    // Welcome quick-start cards for engineers (auto-hidden as soon as the dialog starts)
    mWelcomeCardsVisible = true;
    appendWelcomeQuickStartCards();
    emit statusChanged(mCurrentSessionId);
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

    for (const auto &wf : builtInWorkflowCatalog()) {
        candidateIds.append(wf.id);
        pool.insert(wf.id, CardData{wf.id, wf.cardTitle, wf.cardSubtitle, wf.prompt});
        if (wf.defaultPriority > 0) defPrio.insert(wf.id, wf.defaultPriority);
    }
    QList<AiSharedPromptItem> sharedPrompts;
    AiHostRegistry::host()->listSharedPrompts(sharedPrompts, nullptr);
    for (const auto &sp : sharedPrompts) {
        const QString cid = QStringLiteral("dbp_%1").arg(sp.id);
        if (!pool.contains(cid)) {
            candidateIds.append(cid);
            const QString prefix = sp.isShared ? QStringLiteral("🏢 ") : QStringLiteral("★ ");
            QString sub = sp.description.trimmed().isEmpty() ? sp.promptText.simplified() : sp.description.simplified();
            if (sub.size() > 74) sub = sub.left(72) + QStringLiteral("…");
            pool.insert(cid, CardData{cid, prefix + sp.title, sub, sp.promptText});
            if (sp.isPinned) defPrio.insert(cid, 8 + qMin(5, sp.usageCount));
        }
    }

    QHash<QString, int> usageCounts;
    QHash<QString, qint64> usageLast;
    AiSessionStore::loadWorkflowUsage(usageCounts, usageLast);
    const QStringList topIds = AiSessionStore::rankQuickStartIds(candidateIds, usageCounts, usageLast, defPrio, 6);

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
            "<td width=\"50%%\" style=\"background:%1; border:1px solid %2; padding:7px 9px;\">"
            "<a href=\"vproject-ai://quick-prompt/%3\" style=\"text-decoration:none; color:%4; font-weight:600;\">%5</a>%6"
            "<div style=\"color:%7; font-size:8.5pt; margin-top:2px;\">%8</div>"
            "</td>")
            .arg(cardBg, cardBd)
            .arg(mDisplayedQuickCards.size() - 1)
            .arg(titleFg, it->title.toHtmlEscaped(), freqBadge, subFg, it->subtitle.toHtmlEscaped()));
    }
    while (cardCells.size() < 6) {
        cardCells.append(QStringLiteral("<td width=\"50%%\"></td>"));
    }

    const QString heading = hasPersonalStats
        ? tr("<b>Быстрый старт</b> · ваши частые сценарии (нажмите на карточку — запрос подставится в поле ввода):")
        : tr("<b>Быстрый старт</b> (нажмите на карточку — запрос подставится в поле ввода; карточки подстраиваются под ваши частые команды):");

    const QString welcomeCards = QStringLiteral(
        "<div style=\"margin:6px 0 4px 0;\">"
        "<div style=\"color:%1; font-size:8.5pt; margin-bottom:4px;\">%2</div>"
        "<table width=\"100%%\" cellspacing=\"5\" cellpadding=\"0\" style=\"border-collapse:separate;\">"
        "<tr>%3%4</tr>"
        "<tr>%5%6</tr>"
        "<tr>%7%8</tr>"
        "</table></div>")
        .arg(subFg, heading,
             cardCells.at(0), cardCells.at(1),
             cardCells.at(2), cardCells.at(3),
             cardCells.at(4), cardCells.at(5));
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
            if (fc.versionNum > 0) o.insert(QStringLiteral("version_num"), fc.versionNum);
            if (fc.superseded) o.insert(QStringLiteral("superseded"), true);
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
        {"attached_local_folders", localFoldersArr}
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
        appendSystemNote(tr("Не удалось загрузить сессию."), true);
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
                fc.versionNum = fo.value(QStringLiteral("version_num")).toInt(0);
                fc.superseded = fo.value(QStringLiteral("superseded")).toBool(false);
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
    mLastPromptTokens = 0;
    mMsgCountAtLastPrompt = 0;
    mOverflowRetryPending = false;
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

    updateStagingBar();
    updateDeliverablesBar();
    updateAttachmentsBar();
    if (!mAttachedLocalFolders.isEmpty()) {
        checkAttachedFolderTwinSync(false);
    }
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

void AiChatSessionPane::onOpenProjectKnowledgeClicked()
{
    int projId = detectActiveProjectId();
    if (projId <= 0) {
        // Ask user to pick a project (with search by ID / name)
        QDialog pickDlg(this);
        pickDlg.setWindowTitle(tr("Выберите проект для открытия базы знаний"));
        pickDlg.resize(520, 420);
        auto *lay = new QVBoxLayout(&pickDlg);
        auto *searchEdit = new QLineEdit(&pickDlg);
        searchEdit->setPlaceholderText(tr("Поиск по ID или названию проекта..."));
        lay->addWidget(searchEdit);
        auto *listW = new QListWidget(&pickDlg);
        lay->addWidget(listW, 1);

        QList<QPair<int, QString>> allProjects;
        for (const AiHostProjectInfo &p : AiHostRegistry::host()->listProjectsSummary()) {
            if (p.id > 0 && !p.archived) {
                allProjects.append({p.id, QString("#%1 — %2").arg(p.id).arg(p.shortName.isEmpty() ? p.name : p.shortName)});
            }
        }
        if (allProjects.isEmpty()) {
            const QString baseDir = AiHostRegistry::host()->baseDataDir();
            QDir().mkpath(baseDir);
            const QString notesPath = QDir(baseDir).filePath(QStringLiteral("engineering_notes.md"));
            if (!QFileInfo::exists(notesPath)) {
                QFile nf(notesPath);
                if (nf.open(QIODevice::WriteOnly | QIODevice::Text)) {
                    nf.write(QStringLiteral(
                        "# База знаний и инженерные заметки\n\n"
                        "> Локальный Markdown-блокнот. Вы можете фиксировать здесь требования объектов, "
                        "типовые узлы, ссылки на ГОСТ/СП и заметки.\n\n"
                        "## 1. Объекты и реквизиты\n- \n\n"
                        "## 2. Нормативы и принятые решения\n- \n").toUtf8());
                }
            }
            AiMarkdownViewerDialog dlg(tr("Инженерная база знаний (локальная)"), this);
            dlg.viewer()->setEditable(true);
            dlg.viewer()->openLocalFile(notesPath);
            dlg.exec();
            return;
        }
        auto refill = [&]() {
            const QString q = searchEdit->text().trimmed();
            listW->clear();
            int shown = 0;
            for (const auto &pair : allProjects) {
                if (!q.isEmpty() && !pair.second.contains(q, Qt::CaseInsensitive)) continue;
                auto *it = new QListWidgetItem(pair.second, listW);
                it->setData(Qt::UserRole, pair.first);
                if (++shown >= 200) break;
            }
            if (listW->count() > 0) listW->setCurrentRow(0);
        };
        refill();
        connect(searchEdit, &QLineEdit::textChanged, &pickDlg, [&](const QString &) { refill(); });
        connect(listW, &QListWidget::itemDoubleClicked, &pickDlg, [&](QListWidgetItem *) { pickDlg.accept(); });

        auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &pickDlg);
        connect(btns, &QDialogButtonBox::accepted, &pickDlg, &QDialog::accept);
        connect(btns, &QDialogButtonBox::rejected, &pickDlg, &QDialog::reject);
        lay->addWidget(btns);

        if (pickDlg.exec() != QDialog::Accepted || !listW->currentItem()) {
            return;
        }
        projId = listW->currentItem()->data(Qt::UserRole).toInt();
    }
    if (projId > 0) {
        openProjectKnowledgeViewer(projId);
    }
}

void AiChatSessionPane::openProjectKnowledgeViewer(int projectId)
{
    if (projectId <= 0) return;
    const AiProjectKnowledgeRecord rec = AiSessionStore::loadProjectKnowledge(projectId);
    QString projTitle = tr("Проект #%1").arg(projectId);
    {
        AiHostProjectInfo p;
        if (AiHostRegistry::host()->getProjectInfo(projectId, p)) {
            projTitle = QString("#%1 — %2").arg(projectId).arg(p.shortName.isEmpty() ? p.name : p.shortName);
        }
    }

    AiMarkdownViewerDialog dlg(tr("База знаний проекта · %1").arg(projTitle), this);
    const QString subtitle = rec.exists
        ? tr("Версия %1 · обновил: %2 (%3) · Хранилище: %4")
              .arg(rec.versionNum)
              .arg(rec.updatedBy.isEmpty() ? QStringLiteral("—") : rec.updatedBy,
                   rec.updatedAt.isValid() ? rec.updatedAt.toString("dd.MM.yyyy HH:mm") : QStringLiteral("—"),
                   AiSessionStore::knowledgeStorageLabel())
        : tr("База знаний для этого проекта пока пуста · Хранилище: %1").arg(AiSessionStore::knowledgeStorageLabel());

    dlg.viewer()->setHeaderInfo(tr("Общая база знаний: %1").arg(projTitle), subtitle);
    dlg.viewer()->setEditable(true);

    QString initialMd = rec.contentMd;
    if (initialMd.trimmed().isEmpty()) {
        initialMd = tr("# База знаний проекта %1\n\n"
                       "> Общий документ для всех инженеров и ИИ-ассистентов. Подгружается в контекст при работе с проектом.\n\n"
                       "## 1. Общие сведения и особенности объекта\n- \n\n"
                       "## 2. Принятые правила шифров и оформления\n- \n\n"
                       "## 3. Ключевые замечания, риски и статус ТУ / согласований\n- \n\n"
                       "## 4. Контакты и ответственные\n- \n")
                        .arg(projTitle);
    }
    dlg.viewer()->setMarkdown(initialMd, true);
    dlg.viewer()->setViewMode(rec.exists ? AiMarkdownViewerWidget::ViewMode::Preview
                                         : AiMarkdownViewerWidget::ViewMode::Split);

    dlg.viewer()->setSaveHandler([projectId, &dlg, projTitle](const QString &md, QString *errOut) -> bool {
        if (!AiSessionStore::saveProjectKnowledge(projectId, md, errOut)) {
            return false;
        }
        const auto updated = AiSessionStore::loadProjectKnowledge(projectId);
        dlg.viewer()->setHeaderInfo(
            tr("Общая база знаний: %1").arg(projTitle),
            tr("Версия %1 · обновил: %2 (%3) · Сохранено")
                .arg(updated.versionNum)
                .arg(updated.updatedBy.isEmpty() ? QStringLiteral("—") : updated.updatedBy,
                     updated.updatedAt.isValid() ? updated.updatedAt.toString("dd.MM.yyyy HH:mm") : QStringLiteral("—")));
        return true;
    });

    connect(dlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);

    QPushButton *histBtn = dlg.addFooterButton(tr("История версий..."));
    connect(histBtn, &QPushButton::clicked, &dlg, [projectId, &dlg]() {
        const auto hist = AiSessionStore::listProjectKnowledgeHistory(projectId);
        if (hist.isEmpty()) {
            QMessageBox::information(&dlg, tr("История версий"),
                                     tr("Архивных версий пока нет (история ведётся в PostgreSQL при каждом обновлении базы знаний)."));
            return;
        }
        QDialog hd(&dlg);
        hd.setWindowTitle(tr("История версий базы знаний проекта #%1").arg(projectId));
        hd.resize(780, 520);
        auto *hl = new QHBoxLayout(&hd);
        auto *verList = new QListWidget(&hd);
        verList->setMaximumWidth(230);
        for (const auto &h : hist) {
            verList->addItem(QString("v%1 · %2\n%3")
                                 .arg(h.versionNum)
                                 .arg(h.updatedAt.toString("dd.MM.yyyy HH:mm"), h.updatedBy));
        }
        auto *rightBox = new QVBoxLayout();
        auto *previewW = new AiMarkdownViewerWidget(&hd);
        previewW->setEditable(false);
        rightBox->addWidget(previewW, 1);

        auto *hBtns = new QHBoxLayout();
        auto *restoreBtn = new QPushButton(tr("Восстановить эту версию в редактор"), &hd);
        auto *closeH = new QPushButton(tr("Закрыть"), &hd);
        hBtns->addWidget(restoreBtn);
        hBtns->addStretch(1);
        hBtns->addWidget(closeH);
        rightBox->addLayout(hBtns);

        hl->addWidget(verList);
        hl->addLayout(rightBox, 1);

        connect(verList, &QListWidget::currentRowChanged, &hd, [&](int row) {
            if (row >= 0 && row < hist.size()) {
                previewW->setMarkdown(hist[row].contentMd, true);
            }
        });
        if (!hist.isEmpty()) verList->setCurrentRow(0);
        connect(restoreBtn, &QPushButton::clicked, &hd, [&]() {
            const int row = verList->currentRow();
            if (row >= 0 && row < hist.size()) {
                dlg.viewer()->setMarkdown(hist[row].contentMd, false);
                dlg.viewer()->setViewMode(AiMarkdownViewerWidget::ViewMode::Split);
                hd.accept();
            }
        });
        connect(closeH, &QPushButton::clicked, &hd, &QDialog::reject);
        hd.exec();
    });

    dlg.exec();
}

void AiChatSessionPane::onOpenMarkdownFileClicked()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Открыть Markdown-документ"),
        QString(),
        tr("Markdown (*.md *.markdown);;Текстовые файлы (*.txt);;Все файлы (*.*)"));
    if (path.isEmpty()) return;

    AiMarkdownViewerDialog dlg(QFileInfo(path).fileName(), this);
    if (!dlg.viewer()->openLocalFile(path)) {
        QMessageBox::warning(this, tr("Ошибка"), tr("Не удалось открыть файл: %1").arg(path));
        return;
    }
    connect(dlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
    dlg.exec();
}

void AiChatSessionPane::onOpenUserHelpClicked()
{
    QStringList candidates;
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidates << (appDir + "/../../documentation/AI_ASSISTANT_GUIDE.md");
        candidates << (appDir + "/documentation/AI_ASSISTANT_GUIDE.md");
        candidates << (appDir + "/AI_ASSISTANT_GUIDE.md");
        candidates << (appDir + "/../../DOCUMENTATION/AI_ASSISTANT_GUIDE.md");
        candidates << (appDir + "/../../../DOCUMENTATION/AI_ASSISTANT_GUIDE.md");
    }
    candidates << AiHostRegistry::host()->additionalGuideSearchPaths();

    QString contentMd;
    QString sourceLabel;
    for (const QString &path : candidates) {
        const QFileInfo fi(path);
        if (fi.isFile() && fi.size() > 50) {
            QFile f(fi.absoluteFilePath());
            if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
                contentMd = QString::fromUtf8(f.readAll());
                sourceLabel = QDir::toNativeSeparators(fi.absoluteFilePath());
                break;
            }
        }
    }

    if (contentMd.isEmpty()) {
        QFile resFile(QStringLiteral(":/ai/AI_ASSISTANT_GUIDE.md"));
        if (resFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            contentMd = QString::fromUtf8(resFile.readAll());
            sourceLabel = tr("встроенная справка");
        }
    }

    if (contentMd.isEmpty()) {
        QMessageBox::warning(this, tr("Справка"), tr("Файл справки AI_ASSISTANT_GUIDE.md не найден."));
        return;
    }

    AiMarkdownViewerDialog dlg(tr("Справка — ИИ-Инженер (%1)").arg(AiHostRegistry::identity().productName), this);
    dlg.viewer()->setHeaderInfo(tr("Руководство пользователя: ИИ-Инженер"), tr("Источник: %1").arg(sourceLabel));
    dlg.viewer()->setEditable(false);
    dlg.viewer()->setMarkdown(contentMd, true);
    connect(dlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
    dlg.exec();
}

void AiChatSessionPane::onOpenDomainGuideClicked()
{
    QString src;
    const QString md = AiDomainGuide::loadFullGuide(&src);
    AiMarkdownViewerDialog dlg(tr("Системное руководство ИИ (%1)").arg(AiHostRegistry::identity().productName), this);
    dlg.viewer()->setHeaderInfo(tr("Системное руководство ИИ-инженера"), tr("Источник: %1").arg(src));
    dlg.viewer()->setEditable(false);
    dlg.viewer()->setMarkdown(md, true);
    connect(dlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
    dlg.exec();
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
    mInputEdit->setPlainText(lastUserText);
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

void AiChatSessionPane::cancelActiveToolWorker()
{
    if (mActiveToolCancelFlag) {
        mActiveToolCancelFlag->store(true, std::memory_order_relaxed);
        mActiveToolCancelFlag.reset();
    }
    ++mActiveToolRunToken;
    mPendingToolCalls.clear();
    mPendingToolIndex = 0;
    mPausedAtStepLimit = false;
    mPausedOnError = false;
    mTurnPendingVisionImages = QJsonArray();
    mTurnPausedForUserChoice = false;
    mTurnChoiceToolFailed = false;
    mTurnChoiceHandled = false;
    mTurnChoiceQuestion.clear();
    mTurnStructuredChoices.clear();
    mTurnChoiceAllowMultiple = false;
    mTurnAssistantContent.clear();
}

void AiChatSessionPane::onStopClicked()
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
    if (mCompactClient) mCompactClient->abort();
    mPendingCompactSplitIndex = -1;
    mPendingCompactResumeChat = false;
    mOverflowRetryPending = false;
    if (mStreamRenderTimer) mStreamRenderTimer->stop();
    removeStreamingPreviewTail();

    const QString partialReasoning = mStreamingReasoningBuffer.trimmed();
    const QString partialAnswer = mStreamingBuffer.trimmed();
    const bool alreadyCommittedThinking = mStreamThinkingCommitted;

    mStreamingBuffer.clear();
    mStreamingReasoningBuffer.clear();
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;
    mLastLoopCheckChars = 0;
    mAutoLoopRecoveryCount = 0;
    mForceLowReasoningNextStep = false;
    mForceOffReasoningNextStep = false;

    // 1. Keep interrupted reasoning visible in chat (collapsible) so useful thoughts never vanish
    const QString displayPartialReasoning = mCurrentRequestMasked ? mDlpVault.unmaskText(partialReasoning) : partialReasoning;
    const QString displayPartialAnswer = mCurrentRequestMasked ? mDlpVault.unmaskText(partialAnswer) : partialAnswer;
    if (!displayPartialReasoning.isEmpty() && !alreadyCommittedThinking) {
        AiTranscriptEntry te;
        te.kind = AiTranscriptEntry::Kind::Thinking;
        te.rawText = displayPartialReasoning;
        te.thinkingIndex = mTranscript.size();
        mTranscript.append(te);
        appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
            te, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks));
    }
    if (!displayPartialAnswer.isEmpty()) {
        appendUserOrAssistantMessage(tr("ИИ-Инженер"), false, displayPartialAnswer + QStringLiteral("\n\n*(остановлено)*"));
    }

    // 2. Sanitize mMessages and inject clean, loop-trimmed pre-stop conclusions so "продолжай" resumes cleanly
    sanitizeMessageHistory();
    const int preservedChars = preserveInterruptedTurnContext(partialReasoning, partialAnswer, false);

    hideQuickChoices();
    setBusy(false);
    if (preservedChars > 0) {
        appendSystemNote(
            tr("Запрос остановлен пользователем. Полезная часть прерванных рассуждений (очищенная от повторов, %1 симв.) "
               "сохранена в контексте — можно сразу написать «продолжай».")
                .arg(preservedChars));
    } else {
        appendSystemNote(tr("Запрос остановлен пользователем. Можно сразу писать следующее сообщение."));
    }
    saveCurrentSession();
}

int AiChatSessionPane::preserveInterruptedTurnContext(const QString &partialReasoning,
                                                     const QString &partialAnswer,
                                                     bool autoLoopAbort,
                                                     const QString &loopReason,
                                                     bool isHardCapOnly)
{
    const QString realReasoning = mCurrentRequestMasked ? mDlpVault.unmaskText(partialReasoning) : partialReasoning;
    const QString realAnswer = mCurrentRequestMasked ? mDlpVault.unmaskText(partialAnswer) : partialAnswer;
    int removedLoopChars = 0;
    const int keepBudget = isHardCapOnly ? 14000 : 6000;
    const QString cleanExcerpt = realReasoning.isEmpty()
        ? QString()
        : AiContextCompactor::extractUsefulReasoningExcerpt(realReasoning, keepBudget, &removedLoopChars);

    QStringList parts;
    if (!cleanExcerpt.isEmpty()) {
        QString hdr;
        if (autoLoopAbort && isHardCapOnly) {
            hdr = QStringLiteral("[Предыдущие рассуждения были остановлены по безопасному лимиту длины (%1). "
                                 "Ниже сохранена основная часть твоих расчётов и черновика (%2 симв.). "
                                 "НЕ планируй задачу с нуля — сразу выполни нужный вызов инструмента или выдай готовый ответ:]")
                      .arg(loopReason.isEmpty() ? QStringLiteral("лимит длины") : loopReason)
                      .arg(cleanExcerpt.size());
        } else if (autoLoopAbort) {
            hdr = QStringLiteral("[Предыдущие рассуждения были автоматически остановлены из-за зацикливания (%1). "
                                 "Зацикленный хвост удалён (%2 симв.). Ниже — полезные промежуточные выводы до начала цикла; "
                                 "НЕ начинай анализ заново и НЕ перепроверяй по кругу:]")
                      .arg(loopReason.isEmpty() ? QStringLiteral("повтор") : loopReason)
                      .arg(removedLoopChars);
        } else {
            hdr = QStringLiteral("[Предыдущие рассуждения были остановлены пользователем. "
                                 "Ниже — очищенная от возможных повторов полезная часть промежуточных выводов до остановки; "
                                 "НЕ начинай анализ с нуля и не зацикливайся:]");
        }
        parts << (hdr + QStringLiteral("\n") + cleanExcerpt);
    }
    if (!realAnswer.isEmpty()) {
        parts << (QStringLiteral("[Частичный ответ до остановки:]\n") + realAnswer.left(6000));
    }
    if (parts.isEmpty()) {
        return 0;
    }

    const QString handoffText = parts.join(QStringLiteral("\n\n"));

    // Preserve strict OpenAI / DeepSeek / Anthropic role alternation (never emit two consecutive assistant messages)
    if (!mMessages.isEmpty()) {
        QJsonObject last = mMessages.last().toObject();
        if (last.value("role").toString() == QLatin1String("assistant") &&
            last.value("tool_calls").toArray().isEmpty()) {
            const QString prevTxt = last.value("content").toString().trimmed();
            if (prevTxt.isEmpty() || prevTxt.startsWith(QStringLiteral("[Выполнение предыдущего шага было остановлено"))) {
                last.insert("content", handoffText);
            } else {
                last.insert("content", prevTxt + QStringLiteral("\n\n") + handoffText);
            }
            mMessages.replace(mMessages.size() - 1, last);
            return cleanExcerpt.size();
        }
    }

    mMessages.append(QJsonObject{
        {"role", "assistant"},
        {"content", handoffText}
    });
    return cleanExcerpt.size();
}

void AiChatSessionPane::handleReasoningLoopAbort(const QString &loopReason, bool isHardCapOnly)
{
    if (!mBusy) return;

    mLlmClient->abort();
    if (mStreamRenderTimer) mStreamRenderTimer->stop();
    removeStreamingPreviewTail();

    const QString rawReasoning = mStreamingReasoningBuffer.trimmed();
    const int origChars = rawReasoning.size();
    const bool alreadyCommittedThinking = mStreamThinkingCommitted;

    mStreamingBuffer.clear();
    mStreamingReasoningBuffer.clear();
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;
    mLastLoopCheckChars = 0;

    if (!rawReasoning.isEmpty() && !alreadyCommittedThinking) {
        AiTranscriptEntry te;
        te.kind = AiTranscriptEntry::Kind::Thinking;
        te.rawText = mCurrentRequestMasked ? mDlpVault.unmaskText(rawReasoning) : rawReasoning;
        te.thinkingIndex = mTranscript.size();
        mTranscript.append(te);
        appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
            te, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks));
    }

    sanitizeMessageHistory();
    const int savedChars = preserveInterruptedTurnContext(rawReasoning, QString(), true, loopReason, isHardCapOnly);

    if (mAutoLoopRecoveryCount < 2) {
        const bool escalateToDirectMode = (mAutoLoopRecoveryCount >= 1);
        ++mAutoLoopRecoveryCount;
        mForceLowReasoningNextStep = !escalateToDirectMode;
        mForceOffReasoningNextStep = escalateToDirectMode;
        mMessages.append(QJsonObject{
            {"role", "user"},
            {"content", escalateToDirectMode
                ? QStringLiteral(
                    "[Прямой шаг без внутренних рассуждений]: Выводы и расчёты выше сохранены. "
                    "Ответь сразу без блока размышлений — вызови нужный инструмент или выдай готовый результат.")
                : (isHardCapOnly
                    ? QStringLiteral(
                        "[Переход к действию после длительного планирования]: Твои расчёты и план выше сохранены. "
                        "Сразу вызови нужный инструмент или выдай готовый ответ, не пересчитывая заново.")
                    : QStringLiteral(
                        "[Авто-восстановление после зацикливания рассуждений]: Не повторяй анализ заново и не перепроверяй по кругу. "
                        "Опирайся на уже найденные выше выводы и сразу переходи к действию — вызови нужный инструмент или выдай готовый ответ (кратко и по делу)."))}
        });
        appendSystemNote(
            escalateToDirectMode
                ? tr("⚡ Повторная остановка рассуждений (%1, на %2 тыс. симв.) — полезные выводы (%3 симв.) сохранены. "
                     "Временно отключаю внутренние рассуждения («Мысли → Выкл» на один шаг), чтобы сразу перейти к действию или ответу…")
                      .arg(loopReason.toHtmlEscaped())
                      .arg(QString::number(origChars / 1000.0, 'f', 1))
                      .arg(savedChars)
                : (isHardCapOnly
                    ? tr("⏱️ Достигнут безопасный лимит длины непрерывных рассуждений (%1, на %2 тыс. симв.) — "
                         "основные расчёты и черновик (%3 симв.) сохранены. Перевожу модель к вызову инструмента / итоговому ответу…")
                          .arg(loopReason.toHtmlEscaped())
                          .arg(QString::number(origChars / 1000.0, 'f', 1))
                          .arg(savedChars)
                    : tr("⚠️ Обнаружено зацикливание рассуждений модели (%1, на %2 тыс. симв.) — генерация остановлена автоматически, "
                         "зацикленный хвост удалён, полезные выводы (%3 симв.) сохранены. Автоматически запрашиваю итоговый ответ / действие…")
                          .arg(loopReason.toHtmlEscaped())
                          .arg(QString::number(origChars / 1000.0, 'f', 1))
                          .arg(savedChars)));
        saveCurrentSession();
        QTimer::singleShot(0, this, [this]() {
            if (mBusy) {
                sendChatCompletionRequest();
            }
        });
        return;
    }

    // Already auto-recovered twice (Low -> Off) this turn — pause cleanly with resumable links so the user never hits a dead end
    mAutoLoopRecoveryCount = 0;
    mForceLowReasoningNextStep = false;
    mForceOffReasoningNextStep = false;
    mPausedOnError = true;
    setBusy(false);
    appendSystemNote(
        isHardCapOnly
            ? tr("⏱️ Модель повторно упёрлась в лимит длины рассуждений (%1) — авто-остановка. "
                 "Расчёты (%2 симв.) сохранены в контексте; напишите «продолжай» или снизьте глубину рассуждений («Мысли» → «Низкие» / «Выкл»)."
                 "<br><a href=\"vproject-ai://retry-last\"><b>▶ Продолжить выполнение</b></a> · "
                 "<a href=\"vproject-ai://retry-last?low-reasoning=1\"><b>⚡ Продолжить с короткими рассуждениями</b></a>")
                  .arg(loopReason.toHtmlEscaped())
                  .arg(savedChars)
            : tr("⚠️ Модель повторно зациклилась в рассуждениях (%1) — авто-остановка. "
                 "Полезная часть выводов до цикла (%2 симв.) сохранена в контексте; "
                 "напишите, как продолжить, или снизьте глубину рассуждений («Мысли» → «Низкие» / «Выкл»)."
                 "<br><a href=\"vproject-ai://retry-last\"><b>▶ Продолжить выполнение</b></a> · "
                 "<a href=\"vproject-ai://retry-last?low-reasoning=1\"><b>⚡ Продолжить с короткими рассуждениями</b></a>")
                  .arg(loopReason.toHtmlEscaped())
                  .arg(savedChars),
        true);
    saveCurrentSession();
}

void AiChatSessionPane::sanitizeMessageHistory(bool wasStepLimitPause)
{
    const QJsonArray messagesBefore = mMessages;
    // Keep message role alternation valid for OpenAI / OpenRouter / Anthropic after an abort or pause:
    // 1. Drop any trailing assistant message that has unanswered tool_calls.
    while (!mMessages.isEmpty()) {
        const QJsonObject last = mMessages.last().toObject();
        if (last.value("role").toString() == "assistant" && !last.value("tool_calls").toArray().isEmpty()) {
            mMessages.removeLast();
            continue;
        }
        break;
    }
    // 2. If the last message is a tool result, close the turn cleanly without misleading the model.
    if (!mMessages.isEmpty() && mMessages.last().toObject().value("role").toString() == "tool") {
        const QString note = wasStepLimitPause
            ? QStringLiteral("[Предыдущий цикл был поставлен на паузу по лимиту итераций. Все уже прочитанные выше документы и результаты инструментов остаются актуальными — НЕ перечитывай их повторно, продолжай с того места, где остановился.]")
            : QStringLiteral("[Выполнение предыдущего шага было остановлено пользователем.]");
        mMessages.append(QJsonObject{
            {"role", "assistant"},
            {"content", note}
        });
    }
    if (mMessages != messagesBefore) {
        // QUOTA01: removed/rewritten history must not be resumed against the old remote CLI context.
        resetCliSessionState();
    }
}

bool AiChatSessionPane::stripVisionImagesFromHistory(bool keepRecent)
{
    bool changed = false;
    const int stopAt = keepRecent ? qMax(0, mMessages.size() - 2) : mMessages.size();
    for (int i = 0; i < stopAt; ++i) {
        QJsonObject msg = mMessages[i].toObject();
        if (!msg.value("content").isArray()) continue;
        const QJsonArray arr = msg.value("content").toArray();
        QStringList textParts;
        bool hadImg = false;
        for (const QJsonValue &pv : arr) {
            const QJsonObject p = pv.toObject();
            if (p.value("type").toString() == "image_url") {
                hadImg = true;
            } else if (p.value("type").toString() == "text") {
                const QString t = p.value("text").toString().trimmed();
                if (!t.isEmpty()) textParts.append(t);
            }
        }
        if (hadImg) {
            textParts.append(QStringLiteral("[Изображения страниц удалены из истории — используйте текст OCR или вызовите inspect_document_images повторно.]"));
            msg.insert("content", textParts.join("\n"));
            mMessages[i] = msg;
            changed = true;
        }
    }
    if (changed) resetCliSessionState();
    return changed;
}

void AiChatSessionPane::onAttachFileClicked()
{
    const QStringList filePaths = QFileDialog::getOpenFileNames(
        this,
        tr("Выберите файл(ы) для передачи ИИ-инженеру"),
        QString(),
        tr("Инженерные файлы (*.pdf *.docx *.doc *.rtf *.xlsx *.xls *.dwg *.dxf *.ifc *.png *.jpg *.jpeg *.tif *.tiff *.bmp *.txt *.csv *.json *.md *.lsp *.scr);;Все файлы (*.*)"));
    if (filePaths.isEmpty()) return;

    attachLocalFiles(filePaths);
}

void AiChatSessionPane::onAttachFolderClicked()
{
    const QString folderPath = QFileDialog::getExistingDirectory(
        this,
        tr("Выберите рабочую папку с документами для передачи ИИ-инженеру"),
        QString(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (folderPath.isEmpty()) return;

    attachLocalFolders(QStringList{folderPath});
}

void AiChatSessionPane::onExportReportClicked()
{
    bool hasMsgs = false;
    for (const auto &e : mTranscript) {
        if (e.kind == AiTranscriptEntry::Kind::Message && !e.rawText.trimmed().isEmpty()) {
            hasMsgs = true;
            break;
        }
    }
    if (!hasMsgs) {
        QMessageBox::information(this, tr("Экспорт диалога"), tr("В текущем диалоге пока нет сообщений для экспорта."));
        return;
    }

    const QString defName = QStringLiteral("Диалог_ИИ_%1.docx")
                                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm")));
    const QString outPath = QFileDialog::getSaveFileName(
        this,
        tr("Экспортировать весь диалог ИИ-инженера"),
        defName,
        tr("Документ Word (*.docx);;HTML-отчёт (*.html);;Markdown (*.md *.txt)"));
    if (outPath.isEmpty()) return;

    auto buildCleanDialogMarkdown = [&]() -> QString {
        QStringList parts;
        const QString hdrTitle = mCurrentSessionTitle.isEmpty()
            ? tr("Диалог · %1").arg(AiHostRegistry::host()->appIdentity().displayName)
            : mCurrentSessionTitle;
        parts << QStringLiteral("# %1").arg(hdrTitle);
        parts << QStringLiteral("_Экспортировано: %1_").arg(QDateTime::currentDateTime().toString(QStringLiteral("dd.MM.yyyy HH:mm")));
        for (const auto &e : mTranscript) {
            if (e.kind != AiTranscriptEntry::Kind::Message || e.rawText.trimmed().isEmpty()) continue;
            parts << QStringLiteral("## %1\n\n%2").arg(e.roleTitle, e.rawText.trimmed());
        }
        return parts.join(QStringLiteral("\n\n---\n\n"));
    };

    if (outPath.endsWith(QStringLiteral(".docx"), Qt::CaseInsensitive)) {
        const QString md = buildCleanDialogMarkdown();
        const QJsonArray blocks = AiTranscriptRenderer::markdownToDocxBlocks(md);
        const QJsonObject res = AiCadOfficeEngine::buildGostDocx(QJsonObject{
            {"output_path", outPath},
            {"include_gost_frame", false},
            {"title", mCurrentSessionTitle.isEmpty() ? tr("Диалог с ИИ-инженером") : mCurrentSessionTitle},
            {"blocks", blocks}
        });
        if (!res.value("ok").toBool()) {
            QMessageBox::warning(this, tr("Ошибка экспорта Word"), res.value("error").toString());
            return;
        }
    } else {
        QFile f(outPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QMessageBox::warning(this, tr("Ошибка"), tr("Не удалось сохранить файл: %1").arg(outPath));
            return;
        }
        if (outPath.endsWith(QStringLiteral(".html"), Qt::CaseInsensitive)) {
            f.write(mChatView->toHtml().toUtf8());
        } else {
            f.write(buildCleanDialogMarkdown().toUtf8());
        }
        f.close();
    }

    if (mStatusLabel) {
        mStatusLabel->setText(tr("Диалог сохранён: %1").arg(QFileInfo(outPath).fileName()));
        QTimer::singleShot(3500, this, &AiChatSessionPane::updateIdleStatusLabel);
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

QString AiChatSessionPane::sessionMediaDir() const
{
    const QString sid = mCurrentSessionId.isEmpty() ? QStringLiteral("active") : mCurrentSessionId;
    const QString dir = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                            .filePath(AiHostRegistry::identity().appDataSubdir + QStringLiteral("/chat_media/%1").arg(sid));
    QDir().mkpath(dir);
    return dir;
}

void AiChatSessionPane::openGalleryAt(const QList<AiChatImageItem> &images, int index)
{
    QList<AiGalleryImage> gal;
    int targetIdx = 0;
    for (int i = 0; i < images.size(); ++i) {
        if (QFileInfo::exists(images[i].filePath)) {
            if (i == index) targetIdx = gal.size();
            gal.append(AiGalleryImage{
                images[i].filePath,
                images[i].caption,
                images[i].sourceTool,
                images[i].sourceDwgPath,
                images[i].sourceLayout,
                images[i].sourcePlotId,
                images[i].sourceDocumentPath
            });
        }
    }
    if (gal.isEmpty()) {
        appendSystemNote(tr("Файл изображения больше недоступен на диске."), true);
        return;
    }
    QString editDwgPath, editLayout, editCaption;
    int editPlotId = 0;
    AiImageViewerDialog dlg(gal, targetIdx, isDarkTheme(), this);
    connect(&dlg, &AiImageViewerDialog::interactiveEditRequested, this,
            [&](const QString &dwgPath, int plotId, const QString &layout, const QString &cap) {
                editDwgPath = dwgPath;
                editPlotId = plotId;
                editLayout = layout;
                editCaption = cap;
            });
    dlg.exec();
    if (!editDwgPath.isEmpty() || editPlotId > 0) {
        openDrawingMarkupEditor(editDwgPath, editPlotId, editCaption, editLayout);
    }
}

void AiChatSessionPane::setArtifactActionInterceptor(
    std::function<bool(const QString &actionKind, const QString &filePath)> interceptor)
{
    mArtifactActionInterceptor = std::move(interceptor);
}

bool AiChatSessionPane::interceptArtifactAction(const QString &actionKind, const QString &filePath)
{
    emit artifactActionTriggered(actionKind, filePath);
    if (mArtifactActionInterceptor) {
        return mArtifactActionInterceptor(actionKind, filePath);
    }
    return false;
}

void AiChatSessionPane::notifySessionFilesChanged()
{
    emit sessionFilesChanged(mCurrentSessionId);
}

QList<QPair<QString, QString>> AiChatSessionPane::generatedArtifactFiles() const
{
    QList<QPair<QString, QString>> out;
    QSet<QString> seen;

    auto collectList = [&](const QList<AiChatFileCard> &cards) {
        for (int i = cards.size() - 1; i >= 0; --i) {
            if (out.size() >= 24) return;
            const auto &fc = cards.at(i);
            const QFileInfo fi(fc.filePath.trimmed());
            if (!fi.exists() || !fi.isFile()) continue;
            const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
            const QString normKey = absPath.toLower();
            if (seen.contains(normKey)) continue;
            seen.insert(normKey);
            const QString lbl = fc.label.trimmed().isEmpty() ? fi.fileName() : fc.label.trimmed();
            out.append({absPath, lbl});
        }
    };

    collectList(mTurnFinalFiles);
    for (int i = mTranscript.size() - 1; i >= 0 && out.size() < 24; --i) {
        collectList(mTranscript.at(i).files);
    }
    for (int i = mToolLogs.size() - 1; i >= 0 && out.size() < 24; --i) {
        collectList(mToolLogs.at(i).files);
    }
    return out;
}

void AiChatSessionPane::openOfficeArtifactPreview(const QString &filePath, const QString &caption)
{
    const QFileInfo fi(filePath);
    const QString absPath = fi.absoluteFilePath();
    const QString ext = fi.suffix().toLower();
    const QString titleName = caption.trimmed().isEmpty() ? fi.fileName() : caption.trimmed();

    QDialog dlg(this);
    dlg.setWindowTitle(ext == QLatin1String("docx")
                           ? tr("📄 Просмотр Word: %1").arg(titleName)
                           : tr("📊 Просмотр Excel: %1").arg(titleName));
    dlg.resize(920, 640);

    auto *lay = new QVBoxLayout(&dlg);
    auto *topRow = new QHBoxLayout();
    auto *pathLbl = new QLabel(QDir::toNativeSeparators(absPath), &dlg);
    pathLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pathLbl->setWordWrap(true);
    auto *sysBtn = new QPushButton(tr("↗ Открыть в системном приложении"), &dlg);
    sysBtn->setCursor(Qt::PointingHandCursor);
    connect(sysBtn, &QPushButton::clicked, &dlg, [absPath]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
    });
    auto *revBtn = new QPushButton(tr("📁 Показать в папке"), &dlg);
    revBtn->setCursor(Qt::PointingHandCursor);
    connect(revBtn, &QPushButton::clicked, &dlg, [this, absPath]() {
        revealFileInExplorer(absPath);
    });
    topRow->addWidget(pathLbl, 1);
    topRow->addWidget(sysBtn, 0);
    topRow->addWidget(revBtn, 0);
    lay->addLayout(topRow);

    auto *studio = new AiOfficeStudioWidget(&dlg);
    bool loaded = false;
    QString err;
    if (ext == QLatin1String("docx")) {
        studio->setActiveTab(0);
        loaded = studio->inspectWordFile(absPath, &err);
    } else if (ext == QLatin1String("xlsx")) {
        studio->setActiveTab(1);
        loaded = studio->evaluateExcelFile(absPath, nullptr, &err);
    }
    if (!loaded) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
        return;
    }

    lay->addWidget(studio, 1);
    auto *closeRow = new QHBoxLayout();
    closeRow->addStretch(1);
    auto *closeBtn = new QPushButton(tr("Закрыть"), &dlg);
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    closeRow->addWidget(closeBtn);
    lay->addLayout(closeRow);

    dlg.exec();
}

void AiChatSessionPane::openArtifactContextually(const QString &filePath,
                                                 const QString &caption,
                                                 bool forceSystemApp)
{
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty() || !QFileInfo::exists(trimmed)) {
        if (!interceptArtifactAction(QStringLiteral("missing_file"), trimmed)) {
            appendSystemNote(tr("Файл не найден: %1").arg(trimmed.toHtmlEscaped()), true);
        }
        return;
    }

    const QFileInfo fi(trimmed);
    const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
    const QString ext = fi.suffix().toLower();

    if (forceSystemApp) {
        if (interceptArtifactAction(QStringLiteral("system_open"), absPath)) return;
        QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
        return;
    }

    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
        openDrawingMarkupEditor(absPath, 0, caption);
        return;
    }

    if (ext == QLatin1String("ifc")) {
        if (interceptArtifactAction(QStringLiteral("ifc_3d_viewer"), absPath)) return;
        openIfc3dViewerForLocalFile(absPath);
        return;
    }

    if (ext == QLatin1String("pdf")) {
        if (interceptArtifactAction(QStringLiteral("pdf_preview"), absPath)) return;
        previewDeliverableFile(absPath, caption);
        return;
    }

    if (ext == QLatin1String("docx") || ext == QLatin1String("xlsx")) {
        if (interceptArtifactAction(QStringLiteral("office_preview"), absPath)) return;
        openOfficeArtifactPreview(absPath, caption);
        return;
    }

    if (ext == QLatin1String("doc") || ext == QLatin1String("rtf") || ext == QLatin1String("xls")) {
        if (interceptArtifactAction(QStringLiteral("system_open"), absPath)) return;
        QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
        return;
    }

    if (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
        ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
        ext == QLatin1String("webp")) {
        if (interceptArtifactAction(QStringLiteral("image_viewer"), absPath)) return;
        AiImageViewerDialog::showSingleImage(absPath, caption, isDarkTheme(), this);
        return;
    }

    if (ext == QLatin1String("md")) {
        if (interceptArtifactAction(QStringLiteral("markdown_viewer"), absPath)) return;
        AiMarkdownViewerDialog mdDlg(fi.fileName(), this);
        mdDlg.viewer()->openLocalFile(absPath);
        connect(mdDlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
        mdDlg.exec();
        return;
    }

    if (interceptArtifactAction(QStringLiteral("system_open"), absPath)) return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
}

void AiChatSessionPane::openLocalFileOrViewer(const QString &filePath, const QString &caption)
{
    if (!QFileInfo::exists(filePath)) {
        appendSystemNote(tr("Файл не найден: %1").arg(filePath.toHtmlEscaped()), true);
        return;
    }
    const QString ext = QFileInfo(filePath).suffix().toLower();
    if (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
        ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
        ext == QLatin1String("webp")) {
        AiImageViewerDialog::showSingleImage(filePath, caption, isDarkTheme(), this);
        return;
    }
    if (ext == QLatin1String("md")) {
        AiMarkdownViewerDialog mdDlg(QFileInfo(filePath).fileName(), this);
        mdDlg.viewer()->openLocalFile(filePath);
        connect(mdDlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
        mdDlg.exec();
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(filePath));
}

void AiChatSessionPane::previewDeliverableFile(const QString &filePath, const QString &caption)
{
    if (!QFileInfo::exists(filePath)) {
        appendSystemNote(tr("Файл не найден: %1").arg(filePath.toHtmlEscaped()), true);
        return;
    }
    const QFileInfo fi(filePath);
    const QString ext = fi.suffix().toLower();
    const QString baseLabel = caption.trimmed().isEmpty() ? fi.fileName() : caption.trimmed();

    if (ext == QLatin1String("ifc")) {
        openArtifactContextually(filePath, baseLabel);
        return;
    }

    if (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
        ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
        ext == QLatin1String("webp")) {
        AiImageViewerDialog::showSingleImage(filePath, baseLabel, isDarkTheme(), this);
        return;
    }

    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
        const QString absPath = fi.absoluteFilePath();
        const QString previewKey = QDir::cleanPath(absPath).toLower();
        if (mActivePreviewPath == previewKey) {
            return;
        }
        const quint64 prevToken = ++mPreviewRunToken;
        mActivePreviewPath = previewKey;
        const QString fileName = fi.fileName();
        QPointer<AiChatSessionPane> guard(this);
        if (mStatusLabel) {
            mStatusLabel->setText(tr("⏳ Подготовка превью «%1»…").arg(fileName));
        }
        QThread *worker = QThread::create([guard, prevToken, absPath, fileName, baseLabel]() {
            const QJsonObject ren = AiDwgEngine::renderDwgPreview(QJsonObject{
                {QStringLiteral("file_path"), absPath},
                {QStringLiteral("max_layouts"), 8},
                {QStringLiteral("max_px"), 2200},
                {QStringLiteral("time_budget_ms"), 8000},
                {QStringLiteral("skip_vision_base64"), true}
            });
            QList<AiChatImageItem> gal;
            QString errText;
            if (!ren.value(QStringLiteral("ok")).toBool()) {
                errText = ren.value(QStringLiteral("error")).toString();
            } else {
                const QJsonArray imgs = ren.value(QStringLiteral("result")).toObject().value(QStringLiteral("images")).toArray();
                for (const QJsonValue &v : imgs) {
                    const QJsonObject o = v.toObject();
                    const QString imgP = o.value(QStringLiteral("image_path")).toString();
                    const QString lay = o.value(QStringLiteral("layout")).toString();
                    if (!imgP.isEmpty() && QFileInfo::exists(imgP)) {
                        AiChatImageItem item;
                        item.filePath = imgP;
                        item.caption = lay.isEmpty() ? baseLabel : QStringLiteral("%1 · %2").arg(fileName, lay);
                        item.sourceTool = QStringLiteral("render_dwg_preview");
                        item.sourceDwgPath = absPath;
                        item.sourceLayout = lay;
                        item.sourceDocumentPath = absPath;
                        gal.append(item);
                    }
                }
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, prevToken, fileName, gal, errText]() {
                if (!guard || prevToken != guard->mPreviewRunToken) return;
                guard->mActivePreviewPath.clear();
                if (!guard->mBusy) guard->updateIdleStatusLabel();
                if (!errText.isEmpty()) {
                    guard->appendSystemNote(tr("Не удалось сгенерировать превью чертежа «%1»: %2")
                                                .arg(fileName.toHtmlEscaped(), errText.toHtmlEscaped()),
                                            true);
                    return;
                }
                if (gal.isEmpty()) {
                    guard->appendSystemNote(tr("Превью чертежа «%1» не содержит отображаемых листов.").arg(fileName.toHtmlEscaped()), true);
                    return;
                }
                guard->openGalleryAt(gal, 0);
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
        return;
    }

    if (ext == QLatin1String("pdf")) {
        const QString absPath = fi.absoluteFilePath();
        const QString previewKey = QDir::cleanPath(absPath).toLower();
        if (mActivePreviewPath == previewKey) {
            return;
        }
        const quint64 prevToken = ++mPreviewRunToken;
        mActivePreviewPath = previewKey;
        const QString fileName = fi.fileName();
        const QString baseName24 = fi.completeBaseName().left(24);
        const qint64 mtimeSec = fi.lastModified().toSecsSinceEpoch();
        const QString mediaDir = sessionMediaDir();
        QPointer<AiChatSessionPane> guard(this);
        if (mStatusLabel) {
            mStatusLabel->setText(tr("⏳ Подготовка превью «%1»…").arg(fileName));
        }
        QThread *worker = QThread::create([guard, prevToken, absPath, fileName, caption, baseName24, mtimeSec, mediaDir]() {
            QList<AiChatImageItem> gal;
#ifdef _DEBUG
            const QString pdfDll = QStringLiteral("Qt6Pdfd");
#else
            const QString pdfDll = QStringLiteral("Qt6Pdf");
#endif
            QLibrary pdfLib(pdfDll);
            if (pdfLib.load()) {
                QPdfDocument pdf;
                if (pdf.load(absPath) == QPdfDocument::Error::None && pdf.pageCount() > 0) {
                    const int totalPages = pdf.pageCount();
                    const int pagesToRender = qMin(totalPages, 24);
                    const QString outDir = QDir(mediaDir).filePath(
                        QStringLiteral("pdf_prev_hi_%1_%2").arg(baseName24).arg(mtimeSec));
                    QDir().mkpath(outDir);
                    for (int i = 0; i < pagesToRender; ++i) {
                        const QString pngPath = QDir(outDir).filePath(QStringLiteral("page_%1.png").arg(i + 1));
                        if (!QFileInfo::exists(pngPath)) {
                            QSizeF pt = pdf.pagePointSize(i);
                            if (!pt.isValid() || pt.width() <= 0) pt = QSizeF(842.0, 595.0);
                            const double maxPt = qMax(pt.width(), pt.height());
                            const double targetMaxPx = qBound(2000.0, maxPt * (150.0 / 72.0), 3600.0);
                            const double sc = targetMaxPx / maxPt;
                            QImage raw = pdf.render(i, QSize(qMax(120, int(pt.width() * sc)),
                                                             qMax(120, int(pt.height() * sc))));
                            if (!raw.isNull()) {
                                QImage white(raw.size(), QImage::Format_RGB32);
                                white.fill(Qt::white);
                                QPainter painter(&white);
                                painter.drawImage(0, 0, raw);
                                painter.end();
                                white.save(pngPath, "PNG");
                            }
                        }
                        if (QFileInfo::exists(pngPath)) {
                            AiChatImageItem item;
                            item.filePath = pngPath;
                            item.caption = QObject::tr("%1 · стр. %2 из %3").arg(fileName).arg(i + 1).arg(totalPages);
                            item.sourceTool = QStringLiteral("pdf_preview");
                            item.sourceDocumentPath = absPath;
                            gal.append(item);
                        }
                    }
                    pdf.close();
                }
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, prevToken, absPath, caption, gal]() {
                if (!guard || prevToken != guard->mPreviewRunToken) return;
                guard->mActivePreviewPath.clear();
                if (!guard->mBusy) guard->updateIdleStatusLabel();
                if (!gal.isEmpty()) {
                    guard->openGalleryAt(gal, 0);
                } else {
                    guard->openLocalFileOrViewer(absPath, caption);
                }
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
        return;
    }

    openLocalFileOrViewer(filePath, caption);
}

void AiChatSessionPane::openDrawingMarkupEditor(const QString &dwgPath,
                                                int plotId,
                                                const QString &caption,
                                                const QString &initialLayout)
{
    if (mBusy || mLlmClient->isBusy()) {
        appendSystemNote(tr("Дождитесь завершения текущего запроса ИИ перед отправкой интерактивных правок чертежа."));
        return;
    }

    QString effectivePath = dwgPath.trimmed();
    int effectivePlotId = plotId;
    QString effectiveCaption = caption;

    // 1. If opened from a local draft file card in chat (plotId == 0), restore its tracked plot_id
    //    so VProject XRef underlays render in Studio and follow-up edits preserve the draft chain!
    if (effectivePlotId <= 0 && !effectivePath.isEmpty()) {
        const int trackedPid = findTrackedDraftPlotIdByPath(effectivePath);
        if (trackedPid > 0) {
            effectivePlotId = trackedPid;
        }
    }
    // 2. If opened on an attached DB plot while an active iterative draft exists in this chat,
    //    open the latest draft directly so the engineer visually refines the agent's current result.
    if (effectivePlotId > 0 && effectivePath.isEmpty()) {
        const QString activeDraft = activeDwgDraftPathForPlot(effectivePlotId);
        if (!activeDraft.isEmpty() && QFileInfo::exists(activeDraft)) {
            effectivePath = activeDraft;
            if (!effectiveCaption.contains(tr("черновик"), Qt::CaseInsensitive)) {
                effectiveCaption = effectiveCaption.isEmpty()
                    ? tr("Документ #%1 (черновик)").arg(effectivePlotId)
                    : (effectiveCaption + tr(" (черновик)"));
            }
        }
    }

    if (!effectivePath.isEmpty() &&
        interceptArtifactAction(QStringLiteral("drawing_markup"),
                                QDir::cleanPath(QFileInfo(effectivePath).absoluteFilePath()))) {
        return;
    }

    AiDrawingMarkupSubmission sub;
    QString err;
    if (!AiDrawingMarkupDialog::openForDrawing(effectivePath, effectivePlotId, effectiveCaption, initialLayout,
                                               sessionMediaDir(), isDarkTheme(), this, sub, &err)) {
        if (!err.isEmpty()) {
            appendSystemNote(tr("Не удалось открыть интерактивный редактор чертежа: %1").arg(err.toHtmlEscaped()), true);
        }
        return;
    }
    submitDrawingMarkupSubmission(sub);
}

void AiChatSessionPane::submitDrawingMarkupSubmission(const AiDrawingMarkupSubmission &sub)
{
    if (!sub.ok) return;

    if (!sub.sendImmediately) {
        if (sub.includeVisionImages && !sub.overviewImagePath.isEmpty() && QFileInfo::exists(sub.overviewImagePath)) {
            QStringList imgs{sub.overviewImagePath};
            for (const auto &zc : sub.zoomCropImages) {
                if (QFileInfo::exists(zc.first)) imgs << zc.first;
            }
            attachLocalFiles(imgs);
        }
        if (mInputEdit) {
            mInputEdit->setPlainText(sub.llmPrompt);
            mInputEdit->setFocus();
            QTextCursor c = mInputEdit->textCursor();
            c.movePosition(QTextCursor::End);
            mInputEdit->setTextCursor(c);
        }
        return;
    }

    if (mBusy || mLlmClient->isBusy()) return;

    hideQuickChoices();
    const bool wasStepPause = mPausedAtStepLimit;
    mPausedAtStepLimit = false;
    mPendingToolCalls.clear();
    mPendingToolIndex = 0;
    sanitizeMessageHistory(wasStepPause);

    // Guarantee DWG editing tool group is active in Auto scope
    expandToolGroupsForTurn(QStringLiteral("dwg чертёж modify_dwg_geometry render_dwg_region ") + sub.llmPrompt);

    QString llmContent = sub.llmPrompt;
    if (!mPendingPlanEvents.isEmpty()) {
        llmContent = mPendingPlanEvents.join(QStringLiteral("\n\n")) + QStringLiteral("\n\n") + llmContent;
        mPendingPlanEvents.clear();
    }

    QList<AiChatImageItem> markupImages;
    if (!sub.overviewImagePath.isEmpty() && QFileInfo::exists(sub.overviewImagePath)) {
        AiChatImageItem ov;
        ov.filePath = sub.overviewImagePath;
        ov.caption = tr("Карта правок чертежа");
        ov.sourceTool = QStringLiteral("interactive_dwg_markup");
        markupImages.append(ov);
    }
    for (const auto &zc : sub.zoomCropImages) {
        if (markupImages.size() >= 4) break;
        if (QFileInfo::exists(zc.first)) {
            AiChatImageItem ci;
            ci.filePath = zc.first;
            ci.caption = zc.second;
            ci.sourceTool = QStringLiteral("interactive_dwg_markup");
            markupImages.append(ci);
        }
    }

    appendUserOrAssistantMessage(tr("Инженер"), true, sub.displayMarkdown, markupImages);

    QJsonValue userMsgContent(llmContent);
    if (sub.includeVisionImages && !markupImages.isEmpty() && currentProfile().supportsVision) {
        QJsonArray parts;
        parts.append(QJsonObject{{"type", "text"}, {"text", llmContent}});
        for (const auto &im : markupImages) {
            QImage img(im.filePath);
            if (img.isNull()) continue;
            if (img.width() > 1600 || img.height() > 1600) {
                img = img.scaled(1600, 1600, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            QByteArray ba;
            QBuffer buf(&ba);
            buf.open(QIODevice::WriteOnly);
            if (img.save(&buf, "JPEG", 85) && !ba.isEmpty()) {
                parts.append(QJsonObject{
                    {"type", "image_url"},
                    {"image_url", QJsonObject{{"url", QStringLiteral("data:image/jpeg;base64,") + QString::fromLatin1(ba.toBase64())}}}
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
    mLastTurnProjectId = detectActiveProjectId() > 0 ? detectActiveProjectId() : mCurrentSessionProjectId;
    mLastTurnUserText = sub.displayMarkdown;
    mTurnFinalImages.clear();
    mTurnFinalFiles.clear();
    mCurrentTurnStagedActionIds.clear();
    // Persist session asynchronously on AiDbWorker so clicking "Send" and the spinner never stall!
    scheduleSessionSave(60);
    setBusy(true);
    sendChatCompletionRequest();
}

void AiChatSessionPane::previewAttachedLocalFile(const QString &filePath)
{
    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        appendSystemNote(tr("Прикреплённый файл не найден на диске: %1").arg(filePath.toHtmlEscaped()), true);
        return;
    }
    const QString ext = fi.suffix().toLower();
    auto isImgExt = [](const QString &e) {
        return e == QLatin1String("png") || e == QLatin1String("jpg") ||
               e == QLatin1String("jpeg") || e == QLatin1String("bmp") ||
               e == QLatin1String("webp");
    };

    // If user clicked an attached image, open ALL attached images as a swipeable Lightbox gallery starting at this image!
    if (isImgExt(ext)) {
        QList<AiChatImageItem> gal;
        int startIdx = 0;
        const QString targetNorm = QDir::cleanPath(filePath).toLower();
        for (const QString &fp : mAttachedLocalFiles) {
            const QFileInfo itemFi(fp);
            if (!itemFi.exists() || !isImgExt(itemFi.suffix().toLower())) continue;
            if (QDir::cleanPath(fp).toLower() == targetNorm) startIdx = gal.size();
            gal.append(AiChatImageItem{fp, itemFi.fileName(), QStringLiteral("attached")});
        }
        if (!gal.isEmpty()) {
            openGalleryAt(gal, startIdx);
            return;
        }
    }

    if (ext == QLatin1String("ifc")) {
        openArtifactContextually(filePath, fi.fileName());
        return;
    }

    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") || ext == QLatin1String("pdf")) {
        previewDeliverableFile(filePath, fi.fileName());
        return;
    }
    if (ext == QLatin1String("txt")) {
        QFile f(filePath);
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            AiMarkdownViewerDialog mdDlg(fi.fileName(), this);
            mdDlg.viewer()->setMarkdown(QString::fromUtf8(f.read(200000)), false);
            mdDlg.viewer()->setEditable(false);
            mdDlg.exec();
            return;
        }
    }
    openLocalFileOrViewer(filePath, fi.fileName());
}

void AiChatSessionPane::previewAttachedPlot(int plotId, const QString &label)
{
    if (plotId <= 0) return;
    QString ext;
    {
        AiHostDocumentInfo docInfo;
        if (AiHostRegistry::host()->getDocumentInfo(plotId, docInfo)) {
            ext = docInfo.extension.trimmed().toLower();
        }
    }
    const bool canLightbox = (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") ||
                              ext == QLatin1String("pdf") || ext == QLatin1String("png") ||
                              ext == QLatin1String("jpg") || ext == QLatin1String("jpeg") ||
                              ext == QLatin1String("bmp") || ext == QLatin1String("webp"));
    if (canLightbox) {
        if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
            QString cachedPath;
            quint64 dwgId = 0;
            bool needsCleanup = false;
            const bool ready = AiDwgEngine::prepareCachedPlotDwg(plotId, cachedPath, &dwgId, &needsCleanup);
            QJsonObject xMap;
            QJsonArray xMeta;
            QString supportDir;
            QJsonArray compMeta;
            if (ready) {
                AiDwgEngine::resolveVProjectXrefsCached(plotId, xMap, xMeta, nullptr, dwgId);
                AiHostRegistry::host()->resolveDrawingCompanionFiles(plotId, supportDir, compMeta, nullptr, dwgId);
            }
            if (ready) {
                const QString previewKey = QStringLiteral("plot:%1").arg(plotId);
                if (mActivePreviewPath == previewKey) {
                    return;
                }
                const quint64 prevToken = ++mPreviewRunToken;
                mActivePreviewPath = previewKey;
                const QString absDwgPath = QFileInfo(cachedPath).absoluteFilePath();
                const QString baseCap = QStringLiteral("#%1 %2").arg(plotId).arg(label);
                QJsonObject pArgs{
                    {QStringLiteral("file_path"), absDwgPath},
                    {QStringLiteral("max_layouts"), 8},
                    {QStringLiteral("max_px"), 2200},
                    {QStringLiteral("time_budget_ms"), 8000},
                    {QStringLiteral("skip_vision_base64"), true}
                };
                if (!xMap.isEmpty()) pArgs.insert(QStringLiteral("xref_map"), xMap);
                if (!supportDir.isEmpty()) pArgs.insert(QStringLiteral("support_dirs"), QJsonArray{supportDir});
                QPointer<AiChatSessionPane> guard(this);
                if (mStatusLabel) {
                    mStatusLabel->setText(tr("⏳ Подготовка превью чертежа #%1…").arg(plotId));
                }
                QThread *worker = QThread::create([guard, prevToken, pArgs, absDwgPath, plotId, baseCap]() {
                    const QJsonObject ren = AiDwgEngine::renderDwgPreview(pArgs);
                    QList<AiChatImageItem> gal;
                    if (ren.value(QStringLiteral("ok")).toBool()) {
                        const QJsonArray imgs = ren.value(QStringLiteral("result")).toObject().value(QStringLiteral("images")).toArray();
                        for (const QJsonValue &v : imgs) {
                            const QJsonObject o = v.toObject();
                            const QString imgP = o.value(QStringLiteral("image_path")).toString();
                            const QString lay = o.value(QStringLiteral("layout")).toString();
                            if (!imgP.isEmpty() && QFileInfo::exists(imgP)) {
                                AiChatImageItem item;
                                item.filePath = imgP;
                                item.caption = lay.isEmpty() ? baseCap : QStringLiteral("%1 · %2").arg(baseCap, lay);
                                item.sourceTool = QStringLiteral("render_dwg_preview");
                                item.sourceDwgPath = absDwgPath;
                                item.sourcePlotId = plotId;
                                item.sourceLayout = lay;
                                item.sourceDocumentPath = absDwgPath;
                                gal.append(item);
                            }
                        }
                    }
                    QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, prevToken, plotId, gal]() {
                        if (!guard || prevToken != guard->mPreviewRunToken) return;
                        guard->mActivePreviewPath.clear();
                        if (!guard->mBusy) guard->updateIdleStatusLabel();
                        if (!gal.isEmpty()) {
                            guard->openGalleryAt(gal, 0);
                        } else {
                            guard->onAnchorClicked(QUrl(QStringLiteral("vproject://plot/%1").arg(plotId)));
                        }
                    }, Qt::QueuedConnection);
                });
                connect(worker, &QThread::finished, worker, &QObject::deleteLater);
                worker->start();
                return;
            }
        } else {
            const QString tmpPath = QDir(sessionMediaDir()).filePath(QStringLiteral("attached_plot_%1.%2").arg(plotId).arg(ext));
            bool ready = QFileInfo::exists(tmpPath) && QFileInfo(tmpPath).size() > 0;
            if (!ready) {
                QApplication::setOverrideCursor(Qt::WaitCursor);
                ready = AiHostRegistry::host()->downloadDocumentFile(plotId, tmpPath) && QFileInfo::exists(tmpPath) && QFileInfo(tmpPath).size() > 0;
                QApplication::restoreOverrideCursor();
            }
            if (ready) {
                previewDeliverableFile(tmpPath, QStringLiteral("#%1 %2").arg(plotId).arg(label));
                return;
            }
        }
    }
    onAnchorClicked(QUrl(QStringLiteral("vproject://plot/%1").arg(plotId)));
}

void AiChatSessionPane::revealFileInExplorer(const QString &filePath)
{
    const QFileInfo fi(filePath);
    if (!fi.exists()) {
        if (!interceptArtifactAction(QStringLiteral("missing_file"), filePath)) {
            appendSystemNote(tr("Файл не найден: %1").arg(filePath.toHtmlEscaped()), true);
        }
        return;
    }
    const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
    if (interceptArtifactAction(QStringLiteral("reveal_in_folder"), absPath)) {
        return;
    }
    const QString nativePath = QDir::toNativeSeparators(absPath);
#ifdef Q_OS_WIN
    QProcess::startDetached(QStringLiteral("explorer.exe"), QStringList{QStringLiteral("/select,"), nativePath});
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
#endif
}

int AiChatSessionPane::lastAssistantEntryIndex() const
{
    for (int i = mTranscript.size() - 1; i >= 0; --i) {
        const auto &e = mTranscript.at(i);
        if (e.kind == AiTranscriptEntry::Kind::Message && !e.isUser && !e.rawText.trimmed().isEmpty()) {
            return i;
        }
    }
    return -1;
}

QString AiChatSessionPane::makeCleanStagedFilePath(const QString &rawPath, const QJsonObject &uploadArgs)
{
    const QFileInfo fi(rawPath);
    if (!fi.exists() || !fi.isFile()) return rawPath;

    const QString ext = fi.suffix().toLower();
    QString desired = uploadArgs.value("code").toString().trimmed();
    const QString sheet = uploadArgs.value("sheet").toString().trimmed();
    if (!desired.isEmpty() && !sheet.isEmpty() && !desired.contains(sheet, Qt::CaseInsensitive)) {
        desired += QStringLiteral("_л%1").arg(sheet);
    }
    if (desired.isEmpty()) desired = uploadArgs.value("name").toString().trimmed();
    if (desired.isEmpty()) desired = uploadArgs.value("name_top").toString().trimmed();

    static const QRegularExpression tempUglyRe(QStringLiteral(R"((?:^_+|[0-9a-fA-F]{6,10}$|_geom_|_edited_|^ai_drawing_))"));
    if (desired.isEmpty()) {
        if (!tempUglyRe.match(fi.completeBaseName()).hasMatch()) {
            return rawPath;
        }
        desired = (ext == QLatin1String("dwg") || ext == QLatin1String("dxf"))
            ? QStringLiteral("Чертеж")
            : (ext == QLatin1String("docx") ? QStringLiteral("Документ")
               : (ext == QLatin1String("xlsx") ? QStringLiteral("Таблица") : QStringLiteral("Файл")));
    }

    desired.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
    while (desired.contains(QStringLiteral("__"))) desired.replace(QStringLiteral("__"), QStringLiteral("_"));
    while (desired.startsWith(QChar('_')) || desired.startsWith(QChar('.'))) desired.remove(0, 1);
    while (desired.endsWith(QChar('_')) || desired.endsWith(QChar('.'))) desired.chop(1);
    if (desired.size() > 64) desired = desired.left(64);
    if (desired.isEmpty()) return rawPath;

    const QString targetName = ext.isEmpty() ? desired : QStringLiteral("%1.%2").arg(desired, ext);
    if (fi.fileName().compare(targetName, Qt::CaseInsensitive) == 0) {
        return rawPath;
    }

    const QString stagedDir = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                                  .filePath(AiHostRegistry::identity().appDataSubdir + QStringLiteral("/staged/%1")
                                                .arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));
    QDir().mkpath(stagedDir);
    const QString cleanPath = QDir(stagedDir).filePath(targetName);
    QFile::remove(cleanPath);
    if (QFile::copy(fi.absoluteFilePath(), cleanPath)) {
        return QDir::toNativeSeparators(cleanPath);
    }
    return rawPath;
}

AiStagedAction AiChatSessionPane::upsertStagedUploadAction(AiStagedAction act, const QString &sourceDraftPath)
{
    int dupIdx = -1;
    if (act.toolName == QLatin1String("save_local_file")) {
        const QString newTarget = QDir::cleanPath(act.arguments.value(QStringLiteral("target_path")).toString().trimmed());
        const QString srcClean = QDir::cleanPath(sourceDraftPath.trimmed());
        for (int i = 0; i < mStagedActions.size(); ++i) {
            const AiStagedAction &existing = mStagedActions.at(i);
            if (existing.toolName != QLatin1String("save_local_file")) {
                continue;
            }
            const QString exTarget = QDir::cleanPath(existing.arguments.value(QStringLiteral("target_path")).toString().trimmed());
            const QString exSrc = QDir::cleanPath(existing.arguments.value(QStringLiteral("file_path")).toString().trimmed());
            if ((!newTarget.isEmpty() && exTarget.compare(newTarget, Qt::CaseInsensitive) == 0) ||
                (!srcClean.isEmpty() && exSrc.compare(srcClean, Qt::CaseInsensitive) == 0)) {
                dupIdx = i;
                break;
            }
        }
    } else {
        dupIdx = AiTranscriptRenderer::stagedUploadSupersedeIndex(
            mStagedActions, act, sourceDraftPath, mCurrentTurnStagedActionIds);
    }
    if (dupIdx >= 0 && dupIdx < mStagedActions.size()) {
        act.id = mStagedActions.at(dupIdx).id;
        act.selected = mStagedActions.at(dupIdx).selected;
        if (act.companionImages.isEmpty()) {
            act.companionImages = mStagedActions.at(dupIdx).companionImages;
        }
        mStagedActions[dupIdx] = act;
    } else {
        mStagedActions.append(act);
    }
    mCurrentTurnStagedActionIds.insert(act.id);
    updateStagingBar();
    return act;
}

void AiChatSessionPane::recordTurnFinalVisualsAndFiles(const QString &toolName,
                                                      const QList<AiChatImageItem> &imgs,
                                                      const QList<AiChatFileCard> &files,
                                                      const QString &sourceInputPath,
                                                      const QStringList &extraSupersedeKeys)
{
    // Internal magnifying-glass node zooms (render_dwg_region) stay on their tool log line ("🖼 вид")
    // without overwriting the clean final full-sheet render!
    const bool isZoomOnlyCrop = (toolName == QLatin1String("render_dwg_region") && files.isEmpty());

    auto normKey = [](const QString &p) -> QString {
        const QString t = p.trimmed();
        if (t.isEmpty()) return QString();
        if (t.startsWith(QLatin1String("plot:"), Qt::CaseInsensitive) ||
            t.startsWith(QLatin1String("gen:"), Qt::CaseInsensitive) ||
            t.startsWith(QLatin1String("local:"), Qt::CaseInsensitive)) return t.toLower();
        return QDir::cleanPath(t).toLower();
    };

    QSet<QString> supersedeKeys;
    const QString srcKey = normKey(sourceInputPath);
    if (!srcKey.isEmpty()) supersedeKeys.insert(srcKey);
    for (const QString &ek : extraSupersedeKeys) {
        const QString nk = normKey(ek);
        if (!nk.isEmpty()) supersedeKeys.insert(nk);
    }
    for (const auto &fc : files) {
        const QString fk = normKey(fc.filePath);
        if (!fk.isEmpty()) supersedeKeys.insert(fk);
        const QString tk = normKey(fc.targetKey);
        if (!tk.isEmpty()) supersedeKeys.insert(tk);
    }
    for (const auto &im : imgs) {
        if (!im.targetKey.isEmpty()) supersedeKeys.insert(normKey(im.targetKey));
    }

    QList<AiChatImageItem> effectiveImgs = imgs;
    QList<AiChatFileCard> effectiveFiles = files;

    if (!effectiveFiles.isEmpty()) {
        // First prune obsolete files from EARLIER steps only (never let sibling outputs from
        // the same tool call — e.g. build_gost_docx returning both .pdf and .docx — delete each other!).
        QSet<QString> batchKinds;
        for (const auto &fc : effectiveFiles) {
            if (!fc.kind.isEmpty()) batchKinds.insert(fc.kind.toLower());
        }
        QStringList inheritedTargetKeys;
        for (int i = mTurnFinalFiles.size() - 1; i >= 0; --i) {
            const auto &ex = mTurnFinalFiles.at(i);
            const QString exKey = normKey(ex.filePath);
            const QString exTk = normKey(ex.targetKey);
            const bool samePathOrChain = !exKey.isEmpty() && supersedeKeys.contains(exKey);
            const bool sameLogicalDoc = !exTk.isEmpty() &&
                                        batchKinds.contains(ex.kind.toLower()) &&
                                        supersedeKeys.contains(exTk);
            if (samePathOrChain || sameLogicalDoc) {
                if (!exTk.isEmpty()) {
                    supersedeKeys.insert(exTk);
                    inheritedTargetKeys.append(ex.targetKey);
                }
                if (!exKey.isEmpty()) {
                    supersedeKeys.insert(exKey);
                }
                mTurnFinalFiles.removeAt(i);
            }
        }
        if (!inheritedTargetKeys.isEmpty()) {
            const QString canonicalInherited = inheritedTargetKeys.first();
            for (auto &fc : effectiveFiles) {
                if (fc.targetKey.isEmpty()) fc.targetKey = canonicalInherited;
            }
            for (auto &im : effectiveImgs) {
                if (im.targetKey.isEmpty()) im.targetKey = canonicalInherited;
            }
        }
        QSet<QString> presentPaths;
        for (const auto &ex : mTurnFinalFiles) presentPaths.insert(normKey(ex.filePath));
        for (const auto &fc : effectiveFiles) {
            const QString fk = normKey(fc.filePath);
            if (!fk.isEmpty() && presentPaths.contains(fk)) continue;
            mTurnFinalFiles.append(fc);
            if (!fk.isEmpty()) presentPaths.insert(fk);
        }
    }

    if (!effectiveImgs.isEmpty() && !isZoomOnlyCrop) {
        // Prune previews belonging to any earlier superseded targetKey, source DWG, or plot ID.
        if (!supersedeKeys.isEmpty()) {
            for (int i = mTurnFinalImages.size() - 1; i >= 0; --i) {
                const QString existingKey = normKey(mTurnFinalImages.at(i).targetKey);
                const QString existingDwg = normKey(mTurnFinalImages.at(i).sourceDwgPath);
                const QString existingPlot = mTurnFinalImages.at(i).sourcePlotId > 0
                    ? QStringLiteral("plot:%1").arg(mTurnFinalImages.at(i).sourcePlotId)
                    : QString();
                if ((!existingKey.isEmpty() && supersedeKeys.contains(existingKey)) ||
                    (!existingDwg.isEmpty() && supersedeKeys.contains(existingDwg)) ||
                    (!existingPlot.isEmpty() && supersedeKeys.contains(existingPlot))) {
                    mTurnFinalImages.removeAt(i);
                }
            }
        }

        // If this drawing has formatted Paper Space sheet(s), prefer them in the final summary gallery
        // instead of duplicating every drawing with a raw Model-space card right beside its GOST sheet.
        bool hasPrimarySheet = false;
        for (const auto &im : effectiveImgs) {
            if (!im.isAuxiliaryModel) {
                hasPrimarySheet = true;
                break;
            }
        }

        QSet<QString> existingImgPaths;
        for (const auto &im : effectiveImgs) {
            if (hasPrimarySheet && im.isAuxiliaryModel) continue;
            const QString ik = normKey(im.filePath);
            if (ik.isEmpty() || existingImgPaths.contains(ik)) continue;
            if (mTurnFinalImages.size() < 64) {
                mTurnFinalImages.append(im);
                existingImgPaths.insert(ik);
            }
        }
    }
}

void AiChatSessionPane::flushTurnFinalVisualsIfAny()
{
    if (!mCurrentTurnStagedActionIds.isEmpty() && (!mTurnFinalImages.isEmpty() || !mTurnFinalFiles.isEmpty())) {
        QHash<QString, QString> activeDraftByLocalTarget;
        for (const AiStagedAction &act : mStagedActions) {
            if (!mCurrentTurnStagedActionIds.contains(act.id)) {
                continue;
            }
            if (act.toolName == QLatin1String("save_local_file")) {
                const QString tgt = QDir::cleanPath(act.arguments.value(QStringLiteral("target_path")).toString().trimmed()).toLower();
                const QString draft = QDir::cleanPath(act.arguments.value(QStringLiteral("file_path")).toString().trimmed()).toLower();
                if (!tgt.isEmpty() && !draft.isEmpty()) {
                    activeDraftByLocalTarget.insert(QStringLiteral("local:%1").arg(tgt), draft);
                }
            }
        }
        if (!activeDraftByLocalTarget.isEmpty()) {
            for (int i = mTurnFinalFiles.size() - 1; i >= 0; --i) {
                const QString tk = mTurnFinalFiles.at(i).targetKey.trimmed().toLower();
                if (activeDraftByLocalTarget.contains(tk)) {
                    const QString fp = QDir::cleanPath(mTurnFinalFiles.at(i).filePath.trimmed()).toLower();
                    if (fp != activeDraftByLocalTarget.value(tk)) {
                        mTurnFinalFiles.removeAt(i);
                    }
                }
            }
            for (int i = mTurnFinalImages.size() - 1; i >= 0; --i) {
                const QString tk = mTurnFinalImages.at(i).targetKey.trimmed().toLower();
                if (activeDraftByLocalTarget.contains(tk)) {
                    const QString srcDwg = QDir::cleanPath(mTurnFinalImages.at(i).sourceDwgPath.trimmed()).toLower();
                    if (!srcDwg.isEmpty() && srcDwg != activeDraftByLocalTarget.value(tk)) {
                        mTurnFinalImages.removeAt(i);
                    }
                }
            }
        }
        notifySessionFilesChanged();
    }
    if (mTurnFinalImages.isEmpty() && mTurnFinalFiles.isEmpty()) return;
    AiTranscriptEntry e;
    e.kind = AiTranscriptEntry::Kind::Message;
    e.roleTitle = tr("Итоговый результат");
    e.rawText = QString();
    e.isUser = false;
    e.images = mTurnFinalImages;
    e.files = mTurnFinalFiles;
    mTurnFinalImages.clear();
    mTurnFinalFiles.clear();
    const bool needsRerender = applyDeliverableVersioningAcrossTurns(e.files);
    const int entryIdx = mTranscript.size();
    mTranscript.append(e);
    if (mChatView) {
        if (needsRerender) {
            rerenderTranscript();
        } else {
            appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
                e, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks, entryIdx));
        }
        mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
    }
    updateDeliverablesBar();
}

bool AiChatSessionPane::applyDeliverableVersioningAcrossTurns(QList<AiChatFileCard> &newFiles)
{
    if (newFiles.isEmpty()) return false;
    bool supersededAny = false;

    auto sameDeliverable = [](const AiChatFileCard &older, const AiChatFileCard &newer) -> bool {
        if (older.superseded) return false;
        const QString oldKind = older.kind.trimmed().toLower();
        const QString newKind = newer.kind.trimmed().toLower();
        if (!oldKind.isEmpty() && !newKind.isEmpty() && oldKind != newKind) return false;

        const QString oldTk = older.targetKey.trimmed().toLower();
        const QString newTk = newer.targetKey.trimmed().toLower();
        if (!oldTk.isEmpty() && !newTk.isEmpty() && oldTk == newTk) return true;

        const QString oldName = QFileInfo(older.filePath).fileName().toLower();
        const QString newName = QFileInfo(newer.filePath).fileName().toLower();
        if (!oldName.isEmpty() && oldName == newName) return true;

        if (oldTk.startsWith(QLatin1String("album:")) && newTk.startsWith(QLatin1String("album:"))) return true;
        if (oldTk.startsWith(QLatin1String("gen:")) && newTk.startsWith(QLatin1String("gen:"))) {
            const QString oldTool = oldTk.section(QLatin1Char('|'), 0, 0);
            const QString newTool = newTk.section(QLatin1Char('|'), 0, 0);
            if (oldTool == newTool) {
                // Only supersede differently-named outputs from the same tool when they share
                // an auto-generated UUID suffix stem (e.g. album_9745993e.pdf -> album_b8120c1a.pdf).
                // Distinct explicitly-named documents (report_ar.docx vs explanatory_note.docx) stay active.
                static const QRegularExpression reHexTail(QStringLiteral("_[0-9a-f]{6,12}$"), QRegularExpression::CaseInsensitiveOption);
                const QString oldBase = QFileInfo(older.filePath).completeBaseName().toLower();
                const QString newBase = QFileInfo(newer.filePath).completeBaseName().toLower();
                if (reHexTail.match(oldBase).hasMatch() && reHexTail.match(newBase).hasMatch()) {
                    QString oldStem = oldBase; oldStem.remove(reHexTail);
                    QString newStem = newBase; newStem.remove(reHexTail);
                    if (oldStem == newStem) return true;
                }
            }
        }
        return false;
    };

    for (auto &fc : newFiles) {
        if (fc.filePath.trimmed().isEmpty()) continue;
        int maxPrevVer = 0;
        for (auto &entry : mTranscript) {
            for (auto &oldFc : entry.files) {
                if (!sameDeliverable(oldFc, fc)) continue;
                const int oldVer = oldFc.versionNum > 0 ? oldFc.versionNum : 1;
                if (oldVer > maxPrevVer) maxPrevVer = oldVer;
                oldFc.versionNum = oldVer;
                oldFc.superseded = true;
                supersededAny = true;
            }
        }
        fc.versionNum = maxPrevVer + 1;
        fc.superseded = false;
    }
    return supersededAny;
}

void AiChatSessionPane::updateDeliverablesBar()
{
    if (!mDeliverablesBar || !mDeliverablesLayout) return;

    // Clear previous widgets cleanly
    while (QLayoutItem *item = mDeliverablesLayout->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->deleteLater();
            delete item;
        } else if (QLayout *sub = item->layout()) {
            while (QLayoutItem *si = sub->takeAt(0)) {
                if (QWidget *sw = si->widget()) sw->deleteLater();
                delete si;
            }
            delete sub; // sub == item; deleting both causes double-free crash
        } else {
            delete item;
        }
    }

    QList<AiChatFileCard> active;
    QSet<QString> seenKeys;
    int totalActive = 0;

    for (int i = mTranscript.size() - 1; i >= 0; --i) {
        const auto &files = mTranscript.at(i).files;
        for (int j = files.size() - 1; j >= 0; --j) {
            const auto &fc = files.at(j);
            if (fc.superseded) continue;
            const QFileInfo fi(fc.filePath.trimmed());
            if (!fi.exists() || !fi.isFile()) continue;
            const QString pathKey = QDir::cleanPath(fi.absoluteFilePath()).toLower();
            const QString tkKey = fc.targetKey.trimmed().isEmpty()
                ? pathKey
                : (fc.targetKey.trimmed().toLower() + QLatin1Char('|') + fc.kind.trimmed().toLower());
            if (seenKeys.contains(pathKey) || seenKeys.contains(tkKey)) continue;
            seenKeys.insert(pathKey);
            seenKeys.insert(tkKey);
            ++totalActive;
            if (active.size() < 3) {
                active.append(fc);
            }
        }
    }

    if (active.isEmpty()) {
        mDeliverablesBar->setVisible(false);
        return;
    }

    auto formatBytes = [](qint64 sz) -> QString {
        return sz >= 1024 * 1024
            ? QStringLiteral("%1 МБ").arg(sz / (1024.0 * 1024.0), 0, 'f', 1)
            : QStringLiteral("%1 КБ").arg(qMax<qint64>(1, sz / 1024));
    };

    for (const auto &fc : active) {
        const QFileInfo fi(fc.filePath);
        const QString ext = fi.suffix().toLower();
        const QString dispName = fc.label.isEmpty() ? fi.fileName() : fc.label;
        const QString verTag = fc.versionNum >= 2
            ? tr("✓ v%1").arg(fc.versionNum)
            : tr("✓ Итог");
        const QString icon = (ext == QLatin1String("pdf")) ? QStringLiteral("📕")
            : ((ext == QLatin1String("docx") || ext == QLatin1String("doc")) ? QStringLiteral("📄")
            : ((ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) ? QStringLiteral("📊")
            : ((ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) ? QStringLiteral("📐")
            : ((ext == QLatin1String("ifc")) ? QStringLiteral("🧊") : QStringLiteral("📎")))));
        const qint64 sz = fc.sizeBytes > 0 ? fc.sizeBytes : fi.size();

        auto *row = new QHBoxLayout();
        row->setSpacing(5);
        row->setContentsMargins(0, 0, 0, 0);

        auto *lbl = new QLabel(QStringLiteral("<b>%1</b> · %2 %3 (%4)")
                                   .arg(verTag.toHtmlEscaped(), icon, dispName.toHtmlEscaped(), formatBytes(sz)),
                               mDeliverablesBar);
        lbl->setTextFormat(Qt::RichText);
        lbl->setToolTip(QDir::toNativeSeparators(fi.absoluteFilePath()));
        lbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        row->addWidget(lbl, 1);

        const QString openLbl = (ext == QLatin1String("pdf")) ? tr("↗ Открыть PDF")
            : ((ext == QLatin1String("docx") || ext == QLatin1String("doc")) ? tr("↗ Открыть Word")
            : ((ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) ? tr("↗ Открыть Excel")
            : ((ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) ? tr("↗ Открыть DWG")
            : tr("↗ Открыть"))));
        const QString absPath = fi.absoluteFilePath();
        const QString cap = dispName;

        auto *openBtn = new QPushButton(openLbl, mDeliverablesBar);
        openBtn->setObjectName(QStringLiteral("aiDeliverablePrimaryBtn"));
        openBtn->setCursor(Qt::PointingHandCursor);
        connect(openBtn, &QPushButton::clicked, this, [this, absPath, cap]() {
            openArtifactContextually(absPath, cap, true);
        });
        row->addWidget(openBtn);

        if (ext == QLatin1String("pdf") || ext == QLatin1String("dwg") || ext == QLatin1String("dxf") ||
            ext == QLatin1String("docx") || ext == QLatin1String("xlsx") || ext == QLatin1String("ifc")) {
            auto *prevBtn = new QPushButton(tr("Превью"), mDeliverablesBar);
        prevBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Eye, isDarkTheme(), false, 13));
            prevBtn->setCursor(Qt::PointingHandCursor);
            connect(prevBtn, &QPushButton::clicked, this, [this, absPath, cap, ext]() {
                if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") || ext == QLatin1String("pdf")) {
                    previewDeliverableFile(absPath, cap);
                } else {
                    openArtifactContextually(absPath, cap, false);
                }
            });
            row->addWidget(prevBtn);
        }

        auto *dirBtn = new QPushButton(QStringLiteral("📁"), mDeliverablesBar);
        dirBtn->setToolTip(tr("Показать в папке"));
        dirBtn->setCursor(Qt::PointingHandCursor);
        dirBtn->setFixedWidth(28);
        connect(dirBtn, &QPushButton::clicked, this, [this, absPath]() {
            revealFileInExplorer(absPath);
        });
        row->addWidget(dirBtn);

        mDeliverablesLayout->addLayout(row);
    }

    if (totalActive > active.size()) {
        auto *moreLbl = new QLabel(tr("Ещё актуальных файлов: %1 (см. карточки выше в чате)").arg(totalActive - active.size()),
                                   mDeliverablesBar);
        mDeliverablesLayout->addWidget(moreLbl);
    }
    mDeliverablesBar->setVisible(true);
}

void AiChatSessionPane::exportMessageToWord(int entryIndex)
{
    if (entryIndex < 0 || entryIndex >= mTranscript.size()) return;
    const auto &te = mTranscript.at(entryIndex);
    if (te.rawText.trimmed().isEmpty()) return;

    const QString defName = QStringLiteral("Отчёт_ИИ_%1.docx")
                                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm")));
    const QString outPath = QFileDialog::getSaveFileName(
        this,
        tr("Сохранить ответ ИИ в Word (ГОСТ)"),
        QDir::home().filePath(defName),
        tr("Документ Word (*.docx)"));
    if (outPath.isEmpty()) return;

    const QJsonArray blocks = AiTranscriptRenderer::markdownToDocxBlocks(te.rawText);
    const QJsonObject res = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {"output_path", outPath},
        {"title", mCurrentSessionTitle.isEmpty() ? tr("Инженерный отчёт ИИ-помощника") : mCurrentSessionTitle},
        {"with_frame", true},
        {"blocks", blocks}
    });
    if (res.value("ok").toBool()) {
        const QString finalPath = res.value("result").toObject().value("output_path").toString(outPath);
        appendSystemNote(tr("📄 Ответ сохранён в Word: <a href=\"file:///%1\">%2</a>")
                             .arg(QString(finalPath).replace('\\', '/').toHtmlEscaped(),
                                  QFileInfo(finalPath).fileName().toHtmlEscaped()));
        QDesktopServices::openUrl(QUrl::fromLocalFile(finalPath));
    } else {
        appendSystemNote(tr("Ошибка экспорта в Word: %1").arg(res.value("error").toString().toHtmlEscaped()), true);
    }
}

void AiChatSessionPane::exportMessageToMarkdown(int entryIndex)
{
    if (entryIndex < 0 || entryIndex >= mTranscript.size()) return;
    const auto &te = mTranscript.at(entryIndex);
    if (te.rawText.trimmed().isEmpty()) return;

    const QString defName = QStringLiteral("Отчёт_ИИ_%1.md")
                                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm")));
    const QString outPath = QFileDialog::getSaveFileName(
        this,
        tr("Сохранить ответ ИИ в Markdown"),
        QDir::home().filePath(defName),
        tr("Markdown (*.md);;Текстовый файл (*.txt)"));
    if (outPath.isEmpty()) return;

    QFile f(outPath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        f.write(te.rawText.toUtf8());
        f.close();
        appendSystemNote(tr("📝 Ответ сохранён в Markdown: <a href=\"file:///%1\">%2</a>")
                             .arg(QString(outPath).replace('\\', '/').toHtmlEscaped(),
                                  QFileInfo(outPath).fileName().toHtmlEscaped()));
    }
}

void AiChatSessionPane::extractToolVisualsAndFiles(const QString &toolName,
                                                  const QJsonObject &resObj,
                                                  const QJsonArray &visionImages,
                                                  const QString &mediaDir,
                                                  QList<AiChatImageItem> &imagesOut,
                                                  QList<AiChatFileCard> &filesOut)
{
    QSet<QString> seenImgPaths;
    QSet<QString> seenFilePaths;

    auto isImageExt = [](const QString &ext) {
        return ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
               ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
               ext == QLatin1String("webp");
    };
    auto isDeliverableExt = [&](const QString &ext) {
        if (toolName == QLatin1String("write_workspace_file")) return true; // no extension whitelist
        return ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf") ||
               ext == QLatin1String("xlsx") || ext == QLatin1String("xls") ||
               ext == QLatin1String("pdf") || ext == QLatin1String("dwg") ||
               ext == QLatin1String("dxf") || ext == QLatin1String("svg") ||
               ext == QLatin1String("ifc") || ext == QLatin1String("md") ||
               ext == QLatin1String("las") || ext == QLatin1String("scr") || ext == QLatin1String("lsp") ||
               ext == QLatin1String("dcl") || ext == QLatin1String("lin") || ext == QLatin1String("pat") ||
               ext == QLatin1String("ctb") || ext == QLatin1String("stb") || ext == QLatin1String("dwt") ||
               ext == QLatin1String("csv") || ext == QLatin1String("json") || ext == QLatin1String("txt") ||
               ext == QLatin1String("xml") || ext == QLatin1String("yaml") || ext == QLatin1String("yml") ||
               ext == QLatin1String("py") || ext == QLatin1String("bat") || ext == QLatin1String("cmd") ||
               ext == QLatin1String("zip") ||
               ext == QLatin1String("step") || ext == QLatin1String("stp") ||
               ext == QLatin1String("iges") || ext == QLatin1String("igs") ||
               ext == QLatin1String("stl") || ext == QLatin1String("obj");
    };

    // Resolve primary deliverable path & clean human display name (for multi-file disambiguation & captions)
    QString primaryPath = resObj.value("staged_file_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("output_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("file_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("ifc_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("output_ifc_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("booklet_pdf_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("album_pdf_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("merged_dwg_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("spec_dwg_path").toString().trimmed();

    const int resPlotId = resObj.value(QStringLiteral("plot_id")).toInt(
        resObj.value(QStringLiteral("_orig_plot_id")).toInt(0));
    QString primaryTargetKey;
    QString primaryDisplayName;
    if (resPlotId > 0) {
        primaryTargetKey = QStringLiteral("plot:%1").arg(resPlotId);
    }
    if (!primaryPath.isEmpty()) {
        const QFileInfo pfi(QDir::cleanPath(primaryPath));
        if (isDeliverableExt(pfi.suffix().toLower())) {
            if (primaryTargetKey.isEmpty()) {
                primaryTargetKey = QDir::cleanPath(primaryPath).toLower();
            }
            primaryDisplayName = pfi.fileName();
        }
    }

    auto addImage = [&](const QString &rawPath, const QString &caption, bool auxModel = false) {
        const QString p = QDir::cleanPath(rawPath.trimmed());
        if (p.isEmpty() || !QFileInfo::exists(p) || seenImgPaths.contains(p.toLower())) return;
        const QString ext = QFileInfo(p).suffix().toLower();
        if (!isImageExt(ext)) return;
        seenImgPaths.insert(p.toLower());
        QString finalCap = caption.trimmed();
        if (finalCap.isEmpty()) finalCap = QFileInfo(p).fileName();
        if (!primaryDisplayName.isEmpty() &&
            !finalCap.contains(primaryDisplayName, Qt::CaseInsensitive) &&
            !finalCap.contains(QFileInfo(primaryDisplayName).completeBaseName(), Qt::CaseInsensitive)) {
            finalCap = QStringLiteral("%1 · %2").arg(primaryDisplayName, finalCap);
        }
        imagesOut.append(AiChatImageItem{p, finalCap, toolName, primaryTargetKey, auxModel});
    };

    auto addFile = [&](const QString &rawPath, const QString &label) {
        const QString p = QDir::cleanPath(rawPath.trimmed());
        if (p.isEmpty() || !QFileInfo::exists(p) || seenFilePaths.contains(p.toLower())) return;
        const QFileInfo fi(p);
        const QString ext = fi.suffix().toLower();
        if (!isDeliverableExt(ext)) return;
        seenFilePaths.insert(p.toLower());
        filesOut.append(AiChatFileCard{p, label.isEmpty() ? fi.fileName() : label, ext, fi.size(), primaryTargetKey});
    };

    // 1. Named generated image fields across CAD/Vision/Deliverable tools
    addImage(resObj.value("composite_image_path").toString(), tr("Сводный план координации"));
    addImage(resObj.value("composite_png").toString(), tr("Сводный план координации"));
    addImage(resObj.value("diff_image_path").toString(), tr("Visual Diff чертежа"));
    addImage(resObj.value("diff_png").toString(), tr("Visual Diff чертежа"));
    addImage(resObj.value("visual_diff_png").toString(), tr("Visual Diff чертежа"));
    addImage(resObj.value("contact_sheet_png").toString(), tr("Контактный лист альбома"));
    addImage(resObj.value("preview_image_path").toString(), tr("Превью чертежа"));
    addImage(resObj.value("preview_png").toString(), tr("Превью чертежа"));
    addImage(resObj.value("output_png").toString(), tr("Рендер чертежа"));
    addImage(resObj.value("clash_image_path").toString(), tr("Крупный план коллизии"));
    addImage(resObj.value("clash_zoom_png").toString(), tr("Крупный план коллизии"));
    addImage(resObj.value("rendered_png").toString(), tr("Рендер узла DWG"));

    // Arrays of rendered images (put Paper Space sheets ahead of auxiliary Model space when both exist)
    auto scanImgArray = [&](const QJsonArray &arr, const QString &prefix) {
        bool hasPaperSpaceSheet = false;
        for (const QJsonValue &v : arr) {
            if (v.isObject() && v.toObject().value("is_paper_space").toBool(false)) {
                hasPaperSpaceSheet = true;
                break;
            }
        }
        int n = 1;
        for (const QJsonValue &v : arr) {
            if (v.isString()) {
                addImage(v.toString(), prefix.isEmpty() ? QFileInfo(v.toString()).fileName() : QStringLiteral("%1 #%2").arg(prefix).arg(n++));
            } else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                const QString p = o.value("image_path").toString(
                    o.value("path").toString(o.value("file_path").toString(o.value("png_path").toString())));
                const QString lay = o.value("layout").toString().trimmed();
                const bool isPaper = o.value("is_paper_space").toBool(false);
                const bool isAuxModel = hasPaperSpaceSheet && !isPaper &&
                                        (lay.compare(QStringLiteral("Model"), Qt::CaseInsensitive) == 0 || !o.contains("is_paper_space"));
                QString lbl = o.value("label").toString(o.value("caption").toString()).trimmed();
                if (lbl.isEmpty() && !lay.isEmpty()) {
                    lbl = lay.startsWith(QStringLiteral("Лист"), Qt::CaseInsensitive) ? lay : tr("Лист %1").arg(lay);
                }
                if (lbl.isEmpty()) lbl = prefix.isEmpty() ? QFileInfo(p).fileName() : QStringLiteral("%1 #%2").arg(prefix).arg(n++);
                addImage(p, lbl, isAuxModel);
            }
        }
    };
    scanImgArray(resObj.value("rendered_images").toArray(), tr("Лист"));
    scanImgArray(resObj.value("images").toArray(), tr("Лист"));
    scanImgArray(resObj.value("downloaded_images").toArray(), tr("Изображение"));
    scanImgArray(resObj.value("clash_zoom_images").toArray(), tr("Коллизия"));
    scanImgArray(resObj.value("image_paths").toArray(), tr("Лист"));
    scanImgArray(resObj.value("preview_images").toArray(), tr("Превью"));
    scanImgArray(resObj.value("views").toArray(), tr("3D-вид"));

    // Check output_path / file_path / local_path if it's itself an image (e.g. render_dwg_region, fetch_web_page)
    addImage(resObj.value("output_path").toString(), tr("Рендер %1").arg(QFileInfo(resObj.value("output_path").toString()).fileName()));
    addImage(resObj.value("file_path").toString(), QFileInfo(resObj.value("file_path").toString()).fileName());
    addImage(resObj.value("local_path").toString(), resObj.value("title").toString().trimmed().isEmpty()
        ? QFileInfo(resObj.value("local_path").toString()).fileName()
        : resObj.value("title").toString().trimmed());

    // 2. Fallback: materialize embedded _vision_images (data:image/...;base64,...) into session media folder
    //    when no disk PNG paths were already captured (e.g. inspect_document_images, Word preview_pages, build_dwg_drawing)
        if (imagesOut.isEmpty() && !visionImages.isEmpty() && !mediaDir.isEmpty()) {
        int viIdx = 1;
        for (const QJsonValue &iv : visionImages) {
            if (imagesOut.size() >= 24) break;
            const QJsonObject io = iv.toObject();
            const QString dataUrl = io.value("data_url").toString();
            const int comma = dataUrl.indexOf(QStringLiteral("base64,"));
            if (comma < 0) continue;
            const QByteArray raw = QByteArray::fromBase64(dataUrl.mid(comma + 7).toLatin1());
            if (raw.isEmpty()) continue;
            const bool isPng = dataUrl.contains(QStringLiteral("image/png"), Qt::CaseInsensitive);
            const QString fname = QStringLiteral("%1_%2_%3.%4")
                                      .arg(toolName, QUuid::createUuid().toString(QUuid::Id128).left(6))
                                      .arg(viIdx++)
                                      .arg(isPng ? QStringLiteral("png") : QStringLiteral("jpg"));
            const QString outPath = QDir(mediaDir).filePath(fname);
            QFile f(outPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(raw);
                f.close();
                const QString lbl = io.value("label").toString().trimmed();
                addImage(outPath, lbl.isEmpty() ? QStringLiteral("Изображение %1").arg(viIdx - 1) : lbl);
            }
        }
    }

    // 3. Clickable deliverable file cards (only for tools that generate/edit/export/publish deliverables)
    static const QSet<QString> kReadOnlyNoCardTools = {
        QStringLiteral("read_document_content"), QStringLiteral("inspect_dwg"),
        QStringLiteral("audit_dwg"), QStringLiteral("inspect_word_structure"),
        QStringLiteral("inspect_excel_structure"), QStringLiteral("audit_excel_formulas"),
        QStringLiteral("inspect_pdf_booklet"), QStringLiteral("audit_normative_references")
    };
    if (!kReadOnlyNoCardTools.contains(toolName)) {
        addFile(resObj.value("booklet_pdf_path").toString(), tr("Том PDF (783/пр): %1").arg(QFileInfo(resObj.value("booklet_pdf_path").toString()).fileName()));
        addFile(resObj.value("iul_docx_path").toString(), tr("ИУЛ (Word): %1").arg(QFileInfo(resObj.value("iul_docx_path").toString()).fileName()));
        addFile(resObj.value("iul_pdf_path").toString(), tr("ИУЛ (PDF): %1").arg(QFileInfo(resObj.value("iul_pdf_path").toString()).fileName()));
        addFile(resObj.value("report_docx_path").toString(), tr("Ведомость ГИПа (Word): %1").arg(QFileInfo(resObj.value("report_docx_path").toString()).fileName()));
        addFile(resObj.value("report_xlsx_path").toString(), tr("Ведомость ГИПа (Excel): %1").arg(QFileInfo(resObj.value("report_xlsx_path").toString()).fileName()));
        addFile(resObj.value("album_pdf_path").toString(), tr("Альбом чертежей (PDF): %1").arg(QFileInfo(resObj.value("album_pdf_path").toString()).fileName()));
        addFile(resObj.value("pdf_album_path").toString(), tr("Альбом чертежей (PDF): %1").arg(QFileInfo(resObj.value("pdf_album_path").toString()).fileName()));
        addFile(resObj.value("sheet_list_docx").toString(), tr("Ведомость чертежей (Word): %1").arg(QFileInfo(resObj.value("sheet_list_docx").toString()).fileName()));
        addFile(resObj.value("boq_xlsx_path").toString(), tr("ВОР / Спецификация (Excel): %1").arg(QFileInfo(resObj.value("boq_xlsx_path").toString()).fileName()));
        addFile(resObj.value("spec_dwg_path").toString(), tr("Лист спецификации ГОСТ 21.110 (DWG): %1").arg(QFileInfo(resObj.value("spec_dwg_path").toString()).fileName()));
        addFile(resObj.value("merged_dwg_path").toString(), tr("Сводный чертёж координации: %1").arg(QFileInfo(resObj.value("merged_dwg_path").toString()).fileName()));
        addFile(resObj.value("pdf_output_path").toString(), tr("PDF: %1").arg(QFileInfo(resObj.value("pdf_output_path").toString()).fileName()));
        addFile(resObj.value("pdf_path").toString(), tr("PDF: %1").arg(QFileInfo(resObj.value("pdf_path").toString()).fileName()));
        addFile(resObj.value("output_pdf").toString(), tr("PDF: %1").arg(QFileInfo(resObj.value("output_pdf").toString()).fileName()));
        addFile(resObj.value("volume_pdf_path").toString(), tr("Том PDF: %1").arg(QFileInfo(resObj.value("volume_pdf_path").toString()).fileName()));
        addFile(resObj.value("redline_docx_path").toString(), tr("Redline (Word): %1").arg(QFileInfo(resObj.value("redline_docx_path").toString()).fileName()));
        addFile(resObj.value("output_docx_path").toString(), QString());
        addFile(resObj.value("xlsx_output_path").toString(), tr("Excel: %1").arg(QFileInfo(resObj.value("xlsx_output_path").toString()).fileName()));
        addFile(resObj.value("output_xlsx_path").toString(), tr("Excel: %1").arg(QFileInfo(resObj.value("output_xlsx_path").toString()).fileName()));
        addFile(resObj.value("ifc_path").toString(), tr("3D-модель IFC: %1").arg(QFileInfo(resObj.value("ifc_path").toString()).fileName()));
        addFile(resObj.value("output_ifc_path").toString(), tr("3D-модель IFC: %1").arg(QFileInfo(resObj.value("output_ifc_path").toString()).fileName()));
        addFile(resObj.value("stl_path").toString(), tr("3D-сетка STL: %1").arg(QFileInfo(resObj.value("stl_path").toString()).fileName()));
        addFile(resObj.value("obj_path").toString(), tr("3D-сетка OBJ: %1").arg(QFileInfo(resObj.value("obj_path").toString()).fileName()));
        addFile(resObj.value("step_path").toString(), tr("3D-модель STEP: %1").arg(QFileInfo(resObj.value("step_path").toString()).fileName()));
        addFile(resObj.value("dwg_path").toString(), tr("Чертёж DWG (из 3D): %1").arg(QFileInfo(resObj.value("dwg_path").toString()).fileName()));
        const QJsonArray genFiles = resObj.value("generated_files").toArray();
        const int maxGenCards = qMin(genFiles.size(), 24);
        for (int gIdx = 0; gIdx < maxGenCards; ++gIdx) {
            if (genFiles.at(gIdx).isString()) {
                addFile(genFiles.at(gIdx).toString(), QString());
            }
        }
        const QJsonArray pagePdfs = resObj.value("page_pdfs").toArray();
        for (const QJsonValue &pv : pagePdfs) {
            if (pv.isString()) {
                addFile(pv.toString(), QString());
            } else if (pv.isObject()) {
                const QJsonObject po = pv.toObject();
                const QString pp = po.value("path").toString(
                    po.value("pdf_path").toString(
                        po.value("page_pdf_path").toString(po.value("file_path").toString())));
                const QString lay = po.value("layout").toString(po.value("sheet").toString()).trimmed();
                const QString fn = QFileInfo(pp).fileName();
                addFile(pp, lay.isEmpty() ? fn : tr("Лист %1: %2").arg(lay, fn));
            }
        }
        const QString stagedOut = resObj.value("staged_file_path").toString().trimmed();
        if (!stagedOut.isEmpty()) {
            addFile(stagedOut, QFileInfo(stagedOut).fileName());
        } else {
            addFile(resObj.value("output_path").toString(), QString());
            addFile(resObj.value("file_path").toString(), QString());
        }
        for (const QJsonValue &cfv : resObj.value("collected_files").toArray()) {
            if (cfv.isString()) addFile(cfv.toString(), QFileInfo(cfv.toString()).fileName());
        }
    }

    // Tag rendered DWG preview images with their source DWG path / plot_id so the Lightbox
    // can offer 1-click "🎨 Править чертёж" directly from any rendered thumbnail!
    QString detectedDwgPath;
    for (const auto &fc : filesOut) {
        const QString e = QFileInfo(fc.filePath).suffix().toLower();
        if (e == QLatin1String("dwg") || e == QLatin1String("dxf")) {
            detectedDwgPath = fc.filePath;
            break;
        }
    }
    if (detectedDwgPath.isEmpty()) {
        for (const char *k : {"output_path", "file_path", "dwg_path"}) {
            const QString cand = resObj.value(QLatin1String(k)).toString().trimmed();
            const QString e = QFileInfo(cand).suffix().toLower();
            if ((e == QLatin1String("dwg") || e == QLatin1String("dxf")) && QFileInfo::exists(cand)) {
                detectedDwgPath = cand;
                break;
            }
        }
    }
    const int detectedPlotId = resObj.value(QStringLiteral("plot_id")).toInt(0);
    if (!detectedDwgPath.isEmpty() || (detectedPlotId > 0 && toolName.contains(QStringLiteral("dwg")))) {
        for (auto &im : imagesOut) {
            if (im.sourceDwgPath.isEmpty()) im.sourceDwgPath = detectedDwgPath;
            if (im.sourcePlotId <= 0 && detectedPlotId > 0) im.sourcePlotId = detectedPlotId;
        }
    }

    // Bind every preview thumbnail to its real parent deliverable file (PDF / Word / Excel / DWG / IFC)
    // so Lightbox "↗ Открыть PDF / В папке / Сохранить…" always operates on the real document instead of a temp PNG.
    QString primaryDocForPreview;
    if (!primaryPath.isEmpty() && QFileInfo::exists(primaryPath) && isDeliverableExt(QFileInfo(primaryPath).suffix().toLower())) {
        primaryDocForPreview = QDir::cleanPath(primaryPath);
    } else if (!filesOut.isEmpty()) {
        primaryDocForPreview = filesOut.first().filePath;
    }
    if (!primaryDocForPreview.isEmpty()) {
        for (auto &im : imagesOut) {
            if (im.sourceDocumentPath.isEmpty()) {
                im.sourceDocumentPath = primaryDocForPreview;
            }
        }
    }
}

void AiChatSessionPane::onAnchorClicked(const QUrl &url)
{
    // Clear any leftover text selection/anchor focus so subsequent appended HTML is never highlighted
    if (mChatView) {
        QScrollBar *sb = mChatView->verticalScrollBar();
        const int savedScroll = sb ? sb->value() : 0;
        QTextCursor c = mChatView->textCursor();
        if (c.hasSelection()) {
            c.clearSelection();
            mChatView->setTextCursor(c);
        }
        if (sb) sb->setValue(savedScroll);
    }

    if (url.scheme() == "vproject-ai") {
        QString p = url.path();
        if (p.startsWith('/')) p.remove(0, 1);
        const QStringList segs = p.split('/', Qt::SkipEmptyParts);
        const int idx = segs.isEmpty() ? 0 : segs.at(0).toInt();
        const int subIdx = segs.size() >= 2 ? segs.at(1).toInt() : 0;

        auto decodeArtifactPath = [&url]() -> QString {
            const QUrlQuery q(url);
            const QString enc = q.queryItemValue(QStringLiteral("path"), QUrl::FullyEncoded);
            return QUrl::fromPercentEncoding(enc.toUtf8()).trimmed();
        };

        if (url.host() == "open-artifact") {
            openArtifactContextually(decodeArtifactPath());
        } else if (url.host() == "reveal-artifact") {
            revealFileInExplorer(decodeArtifactPath());
        } else if (url.host() == "open-system-file") {
            openArtifactContextually(decodeArtifactPath(), QString(), true);
        } else if (url.host() == "tool") {
            QTimer::singleShot(0, this, [this, idx]() {
                if (idx >= 0 && idx < mToolLogs.size()) {
                    showToolLogDialog(idx);
                }
            });
        } else if (url.host() == "tool-image" && idx >= 0 && idx < mToolLogs.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx >= 0 && idx < mToolLogs.size()) {
                    openGalleryAt(mToolLogs.at(idx).images, subIdx);
                }
            });
        } else if (url.host() == "msg-image" && idx >= 0 && idx < mTranscript.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx >= 0 && idx < mTranscript.size()) {
                    openGalleryAt(mTranscript.at(idx).images, subIdx);
                }
            });
        } else if (url.host() == "tool-preview-file" && idx >= 0 && idx < mToolLogs.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx < 0 || idx >= mToolLogs.size()) return;
                const auto &files = mToolLogs.at(idx).files;
                if (subIdx >= 0 && subIdx < files.size()) {
                    const auto &fc = files.at(subIdx);
                    const QString ext = QFileInfo(fc.filePath).suffix().toLower();
                    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
                        previewDeliverableFile(fc.filePath, fc.label);
                    } else {
                        openArtifactContextually(fc.filePath, fc.label);
                    }
                }
            });
        } else if (url.host() == "tool-open-file" && idx >= 0 && idx < mToolLogs.size()) {
            const auto &files = mToolLogs.at(idx).files;
            if (subIdx >= 0 && subIdx < files.size()) {
                const auto &fc = files.at(subIdx);
                const QString ext = QFileInfo(fc.filePath).suffix().toLower();
                if (AiTranscriptRenderer::isContextualArtifactExtension(ext)) {
                    openArtifactContextually(fc.filePath, fc.label, true);
                } else {
                    openLocalFileOrViewer(fc.filePath, fc.label);
                }
            }
        } else if (url.host() == "tool-reveal-file" && idx >= 0 && idx < mToolLogs.size()) {
            const auto &files = mToolLogs.at(idx).files;
            if (subIdx >= 0 && subIdx < files.size()) {
                revealFileInExplorer(files.at(subIdx).filePath);
            }
        } else if (url.host() == "tool-edit-dwg" && idx >= 0 && idx < mToolLogs.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx < 0 || idx >= mToolLogs.size()) return;
                const auto &files = mToolLogs.at(idx).files;
                if (subIdx >= 0 && subIdx < files.size()) {
                    openDrawingMarkupEditor(files.at(subIdx).filePath, 0, files.at(subIdx).label);
                }
            });
        } else if (url.host() == "msg-preview-file" && idx >= 0 && idx < mTranscript.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx < 0 || idx >= mTranscript.size()) return;
                const auto &files = mTranscript.at(idx).files;
                if (subIdx >= 0 && subIdx < files.size()) {
                    const auto &fc = files.at(subIdx);
                    const QString ext = QFileInfo(fc.filePath).suffix().toLower();
                    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
                        previewDeliverableFile(fc.filePath, fc.label);
                    } else {
                        openArtifactContextually(fc.filePath, fc.label);
                    }
                }
            });
        } else if (url.host() == "msg-edit-dwg" && idx >= 0 && idx < mTranscript.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx < 0 || idx >= mTranscript.size()) return;
                const auto &files = mTranscript.at(idx).files;
                if (subIdx >= 0 && subIdx < files.size()) {
                    openDrawingMarkupEditor(files.at(subIdx).filePath, 0, files.at(subIdx).label);
                }
            });
        } else if (url.host() == "msg-open-file" && idx >= 0 && idx < mTranscript.size()) {
            const auto &files = mTranscript.at(idx).files;
            if (subIdx >= 0 && subIdx < files.size()) {
                const auto &fc = files.at(subIdx);
                const QString ext = QFileInfo(fc.filePath).suffix().toLower();
                if (AiTranscriptRenderer::isContextualArtifactExtension(ext)) {
                    openArtifactContextually(fc.filePath, fc.label, true);
                } else {
                    openLocalFileOrViewer(fc.filePath, fc.label);
                }
            }
        } else if (url.host() == "msg-reveal-file" && idx >= 0 && idx < mTranscript.size()) {
            const auto &files = mTranscript.at(idx).files;
            if (subIdx >= 0 && subIdx < files.size()) {
                revealFileInExplorer(files.at(subIdx).filePath);
            }
        } else if (url.host() == "copy-msg" && idx >= 0 && idx < mTranscript.size()) {
            QApplication::clipboard()->setText(mTranscript.at(idx).rawText);
            if (mStatusLabel) mStatusLabel->setText(tr("Ответ скопирован в буфер!"));
            QTimer::singleShot(2200, this, &AiChatSessionPane::updateIdleStatusLabel);
        } else if (url.host() == "export-msg-docx" && idx >= 0 && idx < mTranscript.size()) {
            exportMessageToWord(idx);
        } else if (url.host() == "export-msg-md" && idx >= 0 && idx < mTranscript.size()) {
            exportMessageToMarkdown(idx);
        } else if (url.host() == "thinking" && idx >= 0 && idx < mTranscript.size()) {
            QTimer::singleShot(0, this, [this, idx]() {
                if (idx < 0 || idx >= mTranscript.size()) return;
                const auto &te = mTranscript.at(idx);
                AiMarkdownViewerDialog mdDlg(tr("💭 Размышления ИИ-Инженера"), this);
                mdDlg.viewer()->setMarkdown(te.rawText, false);
                connect(mdDlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
                mdDlg.exec();
            });
        } else if (url.host() == "copy-table" && idx >= 0 && idx < mCapturedTables.size()) {
            const auto &tbl = mCapturedTables[idx];
            auto *mime = new QMimeData();
            mime->setText(tbl.toTsv());
            mime->setHtml(tbl.toHtml());
            QApplication::clipboard()->setMimeData(mime);
            if (mStatusLabel) mStatusLabel->setText(tr("Таблица скопирована!"));
            QTimer::singleShot(2200, this, &AiChatSessionPane::updateIdleStatusLabel);
        } else if (url.host() == "copy-code" && idx >= 0 && idx < mCapturedCodeBlocks.size()) {
            QApplication::clipboard()->setText(mCapturedCodeBlocks[idx].code);
            if (mStatusLabel) mStatusLabel->setText(tr("Код скопирован!"));
            QTimer::singleShot(2200, this, &AiChatSessionPane::updateIdleStatusLabel);
        } else if (url.host() == "quick-prompt") {
            if (idx >= 0 && idx < mDisplayedQuickCards.size() && mInputEdit) {
                const auto &card = mDisplayedQuickCards.at(idx);
                AiSessionStore::recordWorkflowUsage(card.id);
                mInputEdit->setPlainText(card.prompt);
                mInputEdit->setFocus();
                QTextCursor cur = mInputEdit->textCursor();
                cur.movePosition(QTextCursor::End);
                mInputEdit->setTextCursor(cur);
            }
        } else if (url.host() == "continue-agent") {
            if (!mBusy && mPausedAtStepLimit && !mPendingToolCalls.isEmpty() && mService) {
                mPausedAtStepLimit = false;
                mPausedOnError = false;
                mAgentStepCount = 0;
                mConsecutiveAutoNudgeCount = 0;
                mTurnAutoNudgeCount = 0;
                mTransientDegenerateRetryCount = 0;
                mTurnLoopAdvisoryReminders.clear();
                mBatchFileReadsExecuted = 0;
                mTurnFileReadsExecuted = 0;
                mBatchBulkGuardNotified = false;
                setBusy(true);
                appendSystemNote(tr("Продолжаю выполнение задачи (дополнительный лимит: +%1 циклов)…").arg(mMaxAgentSteps));
                runNextPendingToolCall();
            }
        } else if (url.host() == "retry-last") {
            if (!mBusy && mService && !mMessages.isEmpty()) {
                const bool forceLowReasoning = url.query().contains(QLatin1String("low-reasoning=1"));
                mPausedOnError = false;
                mPausedAtStepLimit = false;
                mAgentStepCount = 0;
                mConsecutiveAutoNudgeCount = 0;
                mTurnAutoNudgeCount = 0;
                mTransientDegenerateRetryCount = 0;
                mTurnLoopAdvisoryReminders.clear();
                mLoopGuard.reset();
                mConsecutiveLoopBlocks = 0;
                mTurnToolLoopTripped = false;
                mTurnToolLoopReason.clear();
                mConsecutiveSameToolFailures = 0;
                mOverflowRetryPending = false;
                mAutoLoopRecoveryCount = 0;
                mLastLoopCheckChars = 0;
                mForceLowReasoningNextStep = forceLowReasoning;
                mForceOffReasoningNextStep = false;
                mBatchFileReadsExecuted = 0;
                mTurnFileReadsExecuted = 0;
                mBatchBulkGuardNotified = false;
                sanitizeMessageHistory(/*wasStepLimitPause=*/true);
                if (!mMessages.isEmpty() &&
                    mMessages.last().toObject().value(QStringLiteral("role")).toString() == QLatin1String("assistant")) {
                    mMessages.append(QJsonObject{
                        {QStringLiteral("role"), QStringLiteral("user")},
                        {QStringLiteral("content"), forceLowReasoning
                            ? QStringLiteral("Продолжай выполнение задачи с того места, где остановился, опираясь на уже сохранённые выводы. Не начинай анализ заново — сразу вызови нужный инструмент или выдай готовый результат.")
                            : QStringLiteral("Продолжай выполнение задачи с того места, где остановился. Не пересоздавай уже готовые валидные файлы и не начинай анализ заново — заверши оставшиеся шаги и итоговый отчёт.")}
                    });
                }
                setBusy(true);
                appendSystemNote(forceLowReasoning
                    ? tr("▶ Возобновляю выполнение задачи (короткие рассуждения)…")
                    : tr("▶ Возобновляю выполнение задачи…"));
                sendChatCompletionRequest();
            }
        }
        return;
    }
    if (url.scheme() == "file") {
        QString localPath = url.toLocalFile();
        if (localPath.size() >= 4 && localPath.at(0) == QLatin1Char('/') &&
            localPath.at(1).isLetter() && localPath.at(2) == QLatin1Char(':') &&
            (localPath.at(3) == QLatin1Char('/') || localPath.at(3) == QLatin1Char('\\'))) {
            localPath.remove(0, 1);
        }
        openArtifactContextually(localPath);
        return;
    }
    if (!mService || url.scheme() != "vproject") {
        return;
    }
    const QString host = url.host().toLower();
    QString path = url.path();
    if (path.startsWith('/')) path.remove(0, 1);
    const int id = path.toInt();

    if (host == "knowledge" && id > 0) {
        openProjectKnowledgeViewer(id);
    } else if (host == "project" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "plot_list"}, {"project_id", id}});
    } else if (host == "plot" && id > 0) {
        const QJsonObject details = mService->executeTool("get_plot_details", QJsonObject{
            {"plot_id", id}, {"include_layouts", false}, {"include_history", false}
        });
        const int projId = details.value("result").toObject().value("project_id").toInt(0);
        if (projId > 0) {
            mService->executeTool("open_ui_view", QJsonObject{
                {"view", "plot_list"}, {"project_id", projId}, {"plot_id", id}
            });
        }
    } else if (host == "consist" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "consist"}, {"project_id", id}});
    } else if (host == "tasks") {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "tasks"}, {"project_id", id}});
    } else if (host == "approvals" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "approvals"}, {"project_id", id}});
    } else if (host == "techspecs" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "technical_specs"}, {"project_id", id}});
    } else if (host == "mails" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "mails"}, {"project_id", id}});
    } else if (host == "bim" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "bim"}, {"project_id", id}});
    }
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
                "Чтобы сохранить результат в прикреплённую папку, укажи относительный путь от папки (например, `01_AR/AR_01_Plan_1F.dwg`) или полный путь внутри неё в output_path: "
                "в Режиме плана изменения сначала собираются в черновик и ставятся на утверждение пользователю, а в Автономном режиме записываются сразу.%3]\n\n%2")
                .arg(newFolderCtxLines.join(QStringLiteral("\n")), llmContent,
                     AiHostRegistry::host()->isHostReady()
                         ? QStringLiteral(" Чтобы загрузить результаты %1, сначала уточни дерево разделов через list_document_tree_types(project_id) и используй load_document_file / create_document_version.")
                               .arg(AiHostRegistry::identity().storageLabelAcc)
                         : QString());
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

QList<int> AiChatSessionPane::collectInvolvedProjectIds(int extraProjectId) const
{
    QList<int> ids;
    auto push = [&](int pid) {
        if (pid > 0 && !ids.contains(pid)) ids.append(pid);
    };
    push(extraProjectId);
    push(mCurrentSessionProjectId);
    push(mLastTurnProjectId);
    push(detectActiveProjectId());
    for (int pid : mSessionInvolvedProjectIds) {
        push(pid);
    }
    for (const auto &ad : mAttachedDocs) {
        if (ad.plotId > 0) {
            AiHostDocumentInfo docInfo;
            if (AiHostRegistry::host()->getLoadedDocumentInfoInMemory(ad.plotId, docInfo)) {
                push(docInfo.projectId);
            }
        }
    }
    return ids;
}

bool AiChatSessionPane::prepareProtectedOutbound(const QString &purpose,
                                                const AiProviderProfile &profile,
                                                const QJsonArray &rawMessages,
                                                int extraProjectId,
                                                QJsonArray &outboundMessagesOut,
                                                AiChatOptions &optsInOut,
                                                bool *usedMaskingOut,
                                                bool showBlockInChat)
{
    if (usedMaskingOut) *usedMaskingOut = false;
    const QList<int> projectIds = collectInvolvedProjectIds(extraProjectId);
    for (int pid : projectIds) {
        if (pid > 0) mSessionInvolvedProjectIds.insert(pid);
    }

    const AiPrivacyConfig effPrivacy = AiPrivacyShield::effectiveConfig(mPrivacyConfig);
    mPrivacyConfig = effPrivacy;
    optsInOut.requestPurpose = purpose;
    optsInOut.involvedProjectIds = projectIds;
    optsInOut.hasConfidentialRecord = mSessionHasConfidentialRecord;

    if (AiPrivacyShield::isLocalPilotProfile()) {
        const AiOutboundSendValidation lpCheck = AiPrivacyShield::validateOutboundLlmSend(
            profile, rawMessages, purpose, projectIds, effPrivacy, mSessionHasConfidentialRecord);
        AiSecurityAuditEvent sev;
        sev.channel = purpose;
        sev.outcome = QStringLiteral("blocked");
        sev.decisionCode = QStringLiteral("local_pilot_outbound_blocked");
        sev.basis = lpCheck.blockReason;
        sev.providerId = profile.id;
        sev.providerName = profile.displayName;
        sev.providerTier = AiPrivacyShield::tierCode(AiPrivacyShield::classifyProviderTier(profile));
        sev.host = QUrl::fromUserInput(profile.baseUrl.trimmed()).host();
        sev.model = profile.model;
        sev.projectIds = projectIds;
        sev.messageCount = rawMessages.size();
        AiSecurityAuditCenter::instance().recordEvent(sev);
        AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
            {QStringLiteral("event_type"), QStringLiteral("policy_blocked")},
            {QStringLiteral("purpose"), purpose},
            {QStringLiteral("decision_code"), sev.decisionCode},
            {QStringLiteral("tier"), sev.providerTier},
            {QStringLiteral("host"), sev.host},
            {QStringLiteral("model"), sev.model},
            {QStringLiteral("blocked"), true},
            {QStringLiteral("block_reason"), sev.basis.left(240)}
        });
        if (showBlockInChat) {
            setBusy(false);
            appendSystemNote(tr("🔒 <b>Заблокировано локальным профилем пилота:</b><br>%1")
                                 .arg(lpCheck.blockReason.toHtmlEscaped()), true);
        }
        return false;
    }

    const AiOutboundCheckResult check = AiPrivacyShield::checkOutboundAllowed(
        profile, projectIds, effPrivacy, mSessionHasConfidentialRecord);
    if (!check.allowed) {
        AiPrivacyShield::appendOutboundAuditEntry(
            purpose, profile, projectIds, rawMessages.size(), 0,
            AiOutboundTransformStats{}, false, true, check.blockReason);
        if (showBlockInChat) {
            setBusy(false);
            appendSystemNote(tr("🛡️ <b>Отправка заблокирована политикой конфиденциальности:</b><br>%1")
                                 .arg(check.blockReason.toHtmlEscaped()), true);
        }
        return false;
    }

    // SEC02 Egress Gate verification when explicit endpoint URL is configured
    const QUrl explicitUrl = QUrl::fromUserInput(profile.baseUrl.trimmed());
    if (!profile.baseUrl.trimmed().isEmpty() && explicitUrl.isValid()) {
        AiEgressRequest egReq;
        egReq.purpose = (purpose == QLatin1String("helper"))
            ? AiOutboundPurpose::HelperModel
            : (purpose == QLatin1String("compaction") ? AiOutboundPurpose::ContextCompaction : AiOutboundPurpose::PrimaryChat);
        egReq.primaryUrl = explicitUrl;
        egReq.profile = profile;
        egReq.policyContext.runtimeProfile = AiPrivacyShield::runtimeProfile();
        egReq.policyContext.userConfig = effPrivacy;
        egReq.policyContext.involvedProjectIds = projectIds;
        egReq.policyContext.hasConfidentialRecord = mSessionHasConfidentialRecord;
        egReq.policyContext.containsVisionImages = AiPrivacyShield::messagesContainVisionImages(rawMessages);
        egReq.policyContext.channel = QStringLiteral("interactive_chat");
        const AiEgressDecision egDec = AiOutboundEgressGate::evaluateAndAudit(egReq);
        if (!egDec.allowed) {
            AiSecurityAuditEvent sev;
            sev.channel = purpose;
            sev.outcome = QStringLiteral("blocked");
            sev.decisionCode = egDec.decisionCode;
            sev.basis = egDec.reason;
            sev.providerId = profile.id;
            sev.providerName = profile.displayName;
            sev.providerTier = AiPrivacyShield::tierCode(check.tier);
            sev.host = explicitUrl.host();
            sev.model = profile.model;
            sev.projectIds = projectIds;
            sev.messageCount = rawMessages.size();
            AiSecurityAuditCenter::instance().recordEvent(sev);
            AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
                {QStringLiteral("event_type"), QStringLiteral("policy_blocked")},
                {QStringLiteral("purpose"), purpose},
                {QStringLiteral("decision_code"), sev.decisionCode},
                {QStringLiteral("tier"), sev.providerTier},
                {QStringLiteral("host"), sev.host},
                {QStringLiteral("model"), sev.model},
                {QStringLiteral("blocked"), true},
                {QStringLiteral("block_reason"), sev.basis.left(240)}
            });
            if (showBlockInChat) {
                setBusy(false);
                appendSystemNote(tr("🛡️ <b>Заблокировано шлюзом исходящих проверок (%1):</b><br>%2")
                                     .arg(egDec.decisionCode.toHtmlEscaped(), egDec.reason.toHtmlEscaped()), true);
            }
            return false;
        }
    }

    optsInOut.openRouterDenyDataCollection = effPrivacy.openRouterDenyDataCollection;
    optsInOut.openRouterStrictZdr = effPrivacy.openRouterStrictZdr;

    const bool applyMasking = AiPrivacyShield::scopeAppliesToTier(effPrivacy.dlpMaskingScope, check.tier);
    const bool blockVision = AiPrivacyShield::scopeAppliesToTier(effPrivacy.blockVisionScope, check.tier);

    if (applyMasking) {
        mDlpVault.setMaskOptions(AiDlpMaskOptions::fromConfig(effPrivacy));
        mDlpVault.setEntityCatalog(AiHostRegistry::host()->buildDlpEntityCatalog(projectIds, effPrivacy));
    }

    AiOutboundTransformStats stats;
    outboundMessagesOut = mDlpVault.prepareOutboundMessages(
        rawMessages, applyMasking, blockVision, effPrivacy.customProtectedTerms, &stats);
    if (usedMaskingOut) *usedMaskingOut = applyMasking;

    const AiOutboundSendValidation finalSendCheck = AiPrivacyShield::validateOutboundLlmSend(
        profile, outboundMessagesOut, purpose, projectIds, effPrivacy, mSessionHasConfidentialRecord);
    if (!finalSendCheck.allowed) {
        AiSecurityAuditEvent sev;
        sev.channel = purpose;
        sev.outcome = QStringLiteral("blocked");
        sev.decisionCode = QStringLiteral("final_outbound_validation_blocked");
        sev.basis = finalSendCheck.blockReason;
        sev.providerId = profile.id;
        sev.providerName = profile.displayName;
        sev.providerTier = AiPrivacyShield::tierCode(check.tier);
        sev.host = explicitUrl.host();
        sev.model = profile.model;
        sev.projectIds = projectIds;
        sev.messageCount = outboundMessagesOut.size();
        AiSecurityAuditCenter::instance().recordEvent(sev);
        AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
            {QStringLiteral("event_type"), QStringLiteral("policy_blocked")},
            {QStringLiteral("purpose"), purpose},
            {QStringLiteral("decision_code"), sev.decisionCode},
            {QStringLiteral("tier"), sev.providerTier},
            {QStringLiteral("host"), sev.host},
            {QStringLiteral("model"), sev.model},
            {QStringLiteral("blocked"), true},
            {QStringLiteral("block_reason"), sev.basis.left(240)}
        });
        if (showBlockInChat) {
            setBusy(false);
            appendSystemNote(tr("🛡️ <b>Отправка остановлена на границе проверки:</b><br>%1")
                                 .arg(finalSendCheck.blockReason.toHtmlEscaped()), true);
        }
        return false;
    }

    const qint64 approxBytes = estimateMessagesJsonBytes(outboundMessagesOut);
    const bool isOpenRouter = (profile.provider == AiProviderType::OpenRouter) ||
                              profile.baseUrl.contains(QLatin1String("openrouter.ai"), Qt::CaseInsensitive);
    const bool zdrApplied = isOpenRouter && (optsInOut.openRouterDenyDataCollection || optsInOut.openRouterStrictZdr);

    AiPrivacyShield::appendOutboundAuditEntry(
        purpose, profile, projectIds, outboundMessagesOut.size(), approxBytes,
        stats, zdrApplied, false, QString(), /*recordToSecurityCenter=*/false);

    {
        AiSecurityAuditEvent sev;
        sev.channel = purpose;
        sev.outcome = QStringLiteral("allowed");
        sev.decisionCode = QStringLiteral("outbound_allowed");
        sev.basis = applyMasking
            ? QStringLiteral("Запрос обезличен DLP (%1 замен) и разрешён политикой.").arg(stats.maskedOccurrences)
            : QStringLiteral("Запрос разрешён политикой контура.");
        sev.dataClass = mSessionHasConfidentialRecord ? QStringLiteral("restricted") : QStringLiteral("confidential");
        sev.providerId = profile.id;
        sev.providerName = profile.displayName;
        sev.providerTier = AiPrivacyShield::tierCode(check.tier);
        sev.host = explicitUrl.host();
        sev.model = profile.model;
        sev.projectIds = projectIds;
        sev.messageCount = outboundMessagesOut.size();
        sev.payloadBytes = approxBytes;
        sev.imagesSent = stats.imagesSent;
        sev.imagesStripped = stats.imagesStripped;
        sev.zdrApplied = zdrApplied;
        sev.dlpMaskedOccurrences = stats.maskedOccurrences;
        sev.dlpUniqueTokens = stats.uniqueMaskedItems;
        sev.outboundMaskedPreview = AiSecurityAuditCenter::buildMaskedMessagesPreview(outboundMessagesOut);

        for (const QString &lf : mAttachedLocalFiles) {
            sev.sourceFiles.append(QFileInfo(lf).fileName());
        }
        for (const AiAttachedDoc &ad : mAttachedDocs) {
            if (!ad.label.isEmpty()) sev.sourceFiles.append(ad.label);
        }

        if (applyMasking) {
            const QList<AiDlpMaskMappingEntry> snapshot = mDlpVault.snapshotMappings();
            if (!snapshot.isEmpty()) {
                QStringList textChunks;
                textChunks.reserve(outboundMessagesOut.size() * 2);
                for (const QJsonValue &mv : outboundMessagesOut) {
                    const QJsonObject mo = mv.toObject();
                    const QJsonValue cv = mo.value(QStringLiteral("content"));
                    if (cv.isString()) {
                        textChunks.append(cv.toString());
                    } else if (cv.isArray()) {
                        for (const QJsonValue &pv : cv.toArray()) {
                            const QJsonObject po = pv.toObject();
                            if (po.value(QStringLiteral("type")).toString() == QLatin1String("image_url")) {
                                continue;
                            }
                            if (po.contains(QStringLiteral("text"))) {
                                textChunks.append(po.value(QStringLiteral("text")).toString());
                            }
                        }
                    }
                    const QJsonArray tcs = mo.value(QStringLiteral("tool_calls")).toArray();
                    for (const QJsonValue &tcv : tcs) {
                        const QJsonObject fn = tcv.toObject().value(QStringLiteral("function")).toObject();
                        const QString fnArgs = fn.value(QStringLiteral("arguments")).toString();
                        if (!fnArgs.isEmpty()) textChunks.append(fnArgs);
                    }
                }
                const QString joinedText = textChunks.join(QLatin1Char('\n'));
                for (AiDlpMaskMappingEntry entry : snapshot) {
                    const int hits = joinedText.count(entry.token);
                    if (hits > 0) {
                        entry.occurrences = hits;
                        sev.maskMappings.append(entry);
                        sev.categoryCounts[entry.category] = sev.categoryCounts.value(entry.category, 0) + hits;
                    }
                }
            }
        }
        AiSecurityAuditCenter::instance().recordEvent(sev);
    }

    if (applyMasking) {
        updatePrivacyBadge();
    }

    const bool hasNewMasked = stats.uniqueMaskedItems > mLastReportedDlpUniqueCount;
    const bool shouldReport = showBlockInChat && purpose == QLatin1String("chat") &&
        ((mAgentStepCount == 0 && (stats.maskedOccurrences > 0 || stats.imagesStripped > 0)) ||
         (mAgentStepCount > 0 && (hasNewMasked || stats.imagesStripped > 0)));
    if (shouldReport) {
        mLastReportedDlpUniqueCount = qMax(mLastReportedDlpUniqueCount, stats.uniqueMaskedItems);
        QStringList notes;
        if (stats.maskedOccurrences > 0) {
            notes << tr("обезличено фрагментов: <b>%1</b> (уникальных: %2)")
                         .arg(stats.maskedOccurrences).arg(stats.uniqueMaskedItems);
        }
        if (stats.imagesStripped > 0) {
            notes << tr("скрыто изображений Vision: <b>%1</b>").arg(stats.imagesStripped);
        }
        appendSystemNote(tr("🛡️ Защита данных (%1 %2): %3.")
                             .arg(AiPrivacyShield::tierBadge(check.tier),
                                  AiPrivacyShield::tierShortLabel(check.tier).toHtmlEscaped(),
                                  notes.join(tr(", "))));
    }
    return true;
}

AiLlmResponse AiChatSessionPane::unmaskResponseIfNeeded(const AiLlmResponse &resp, bool wasMasked) const
{
    if (!wasMasked || mDlpVault.isEmpty()) {
        return resp;
    }
    AiLlmResponse out = resp;
    out.content = mDlpVault.unmaskText(resp.content);
    out.reasoning = mDlpVault.unmaskText(resp.reasoning);
    for (int i = 0; i < out.toolCalls.size(); ++i) {
        // SECURITY: NEVER unmask arguments destined for external web tools (web_search / search_web_images / fetch_web_page)
        // so neither accidental queries nor prompt injection can exfiltrate secrets from the DLP vault!
        if (AiPrivacyShield::isExternalWebTool(out.toolCalls[i].name)) {
            continue;
        }
        out.toolCalls[i].arguments = mDlpVault.unmaskJsonValue(out.toolCalls[i].arguments).toObject();
    }
    if (!out.rawAssistantMessage.isEmpty()) {
        QJsonObject raw = out.rawAssistantMessage;
        if (raw.value("content").isString()) {
            raw.insert("content", mDlpVault.unmaskText(raw.value("content").toString()));
        }
        if (raw.value("tool_calls").isArray()) {
            QJsonArray tcs = raw.value("tool_calls").toArray();
            for (int i = 0; i < tcs.size(); ++i) {
                QJsonObject tc = tcs[i].toObject();
                QJsonObject fn = tc.value("function").toObject();
                const QString fnName = fn.value("name").toString();
                if (AiPrivacyShield::isExternalWebTool(fnName)) {
                    continue;
                }
                if (i < out.toolCalls.size()) {
                    // Re-serialize already unmasked JSON object so quotes/backslashes stay valid JSON
                    fn.insert("arguments", QString::fromUtf8(
                        QJsonDocument(out.toolCalls[i].arguments).toJson(QJsonDocument::Compact)));
                    tc.insert("function", fn);
                    tcs[i] = tc;
                } else if (fn.value("arguments").isString()) {
                    const QJsonDocument ad = QJsonDocument::fromJson(fn.value("arguments").toString().toUtf8());
                    if (ad.isObject()) {
                        const QJsonObject unmaskedObj = mDlpVault.unmaskJsonValue(ad.object()).toObject();
                        fn.insert("arguments", QString::fromUtf8(QJsonDocument(unmaskedObj).toJson(QJsonDocument::Compact)));
                    } else {
                        fn.insert("arguments", QStringLiteral("{}"));
                    }
                    tc.insert("function", fn);
                    tcs[i] = tc;
                }
            }
            raw.insert("tool_calls", tcs);
        }
        out.rawAssistantMessage = raw;
    }
    return out;
}

void AiChatSessionPane::scheduleTempFilesCleanup()
{
    QTimer::singleShot(4500, this, [this]() {
        QStringList dirs;
        const QString tempSub = AiHostRegistry::host()->appIdentity().tempSubdir;
        dirs << (QDir::tempPath() + QLatin1Char('/') + tempSub)
             << (QDir::tempPath() + QStringLiteral("/vproject_ai_webimg"))
             << (QDir::tempPath() + QStringLiteral("/vproject_ai_webdoc"))
             << (QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                     .filePath(AiHostRegistry::identity().appDataSubdir + QStringLiteral("/clipboard")));
        dirs << AiHostRegistry::host()->additionalTempCleanupDirs();
        QSet<QString> protectedPaths;
        for (const auto &sa : mStagedActions) {
            if (!sa.previewFilePath.isEmpty()) protectedPaths.insert(sa.previewFilePath);
            for (const auto &ci : sa.companionImages) {
                if (!ci.first.isEmpty()) protectedPaths.insert(ci.first);
            }
        }
        for (const QString &lf : mAttachedLocalFiles) {
            if (!lf.isEmpty()) protectedPaths.insert(lf);
        }
        // Run cleanup quietly in a background thread so GUI startup never stalls
        QThread *t = QThread::create([dirs, protectedPaths]() {
            AiPrivacyShield::cleanupStaleTempFiles(dirs, 7, protectedPaths);
        });
        connect(t, &QThread::finished, t, &QObject::deleteLater);
        t->start();
    });
}

void AiChatSessionPane::resetCliSessionState()
{
    mCliSessionId.clear();
    mCliSessionProfileFingerprint.clear();
    mCliSessionSyncedToolHashes.clear();
    mCliSessionLastSyncedMessageCount = 0;
    mCliSessionHashPrefixCount = 0;
    mCliSessionPrefixHash.clear();
    mCliSessionCumulativePromptTokens = 0;
    mCliSessionCumulativeCachedTokens = 0;
    mCliPendingStateful = false;
    mCliPendingResume = false;
    mCliPendingMessageCount = 0;
    mCliPendingProfileFingerprint.clear();
    mCliPendingSyncedToolHashes.clear();
    mCliPendingPrefixHash.clear();
}

void AiChatSessionPane::sendChatCompletionRequest()
{
    const auto profile = currentProfile();
    const int ctxWindow = AiLlmClient::effectiveContextWindow(profile);

    // 3-tier adaptive context management based on the active model's REAL context window:
    //  - <70%: keep 100% verbatim (preserves full fidelity & Prompt Caching)
    //  - 70..82%: Tier 1 surgical prune (old vision base64 & noisy listings only; read docs untouched!)
    //  - >=82%: Tier 2 semantic LLM compaction preserving all IDs, numbers, findings & read-doc list
    AiContextUsage usage = AiContextCompactor::assessUsage(mMessages, ctxWindow, mLastPromptTokens, mMsgCountAtLastPrompt);
    if (usage.recommendedAction == AiCompactionAction::Tier1Surgical ||
        usage.recommendedAction == AiCompactionAction::Tier2Semantic) {
        const AiPruneStats t1 = AiContextCompactor::applyTier1SurgicalPrune(mMessages, 12);
        if (t1.changed) {
            resetCliSessionState();
            const int saved = qMax(0, t1.tokensBefore - t1.tokensAfter);
            if (mLastPromptTokens > 0) {
                mLastPromptTokens = qMax(t1.tokensAfter, mLastPromptTokens - saved);
                mMsgCountAtLastPrompt = mMessages.size();
            }
            if (mAgentTelemetryBar) {
                mAgentTelemetryBar->recordCompaction(t1.tokensBefore, t1.tokensAfter, 0);
            }
            if (saved >= 1500) {
                appendSystemNote(
                    tr("🧹 Оптимизация контекста (уровень 1, %1% окна): убран технический шум (~%2k → ~%3k ток.), "
                       "все прочитанные документы и расчёты сохранены.")
                        .arg(usage.percent)
                        .arg(QString::number(t1.tokensBefore / 1000.0, 'f', 1),
                             QString::number(t1.tokensAfter / 1000.0, 'f', 1)));
            }
            usage = AiContextCompactor::assessUsage(mMessages, ctxWindow, mLastPromptTokens, mMsgCountAtLastPrompt);
        }
    }
    if (usage.recommendedAction == AiCompactionAction::Tier2Semantic &&
        AiContextCompactor::findSafeSplitIndex(mMessages, 8) > 2) {
        // Deterministic UTF-16-safe head+tail tool-result pruning before paying for LLM compaction
        const AiPruneStats htStats = AiContextCompactor::pruneOversizedToolResults(mMessages, 8, 6000, 3500, 2000);
        if (htStats.changed) {
            resetCliSessionState();
            const int saved = qMax(0, htStats.tokensBefore - htStats.tokensAfter);
            if (mLastPromptTokens > 0) {
                mLastPromptTokens = qMax(htStats.tokensAfter, mLastPromptTokens - saved);
                mMsgCountAtLastPrompt = mMessages.size();
            }
            usage = AiContextCompactor::assessUsage(mMessages, ctxWindow, mLastPromptTokens, mMsgCountAtLastPrompt);
            if (usage.recommendedAction != AiCompactionAction::Tier2Semantic && saved >= 2500) {
                appendSystemNote(
                    tr("🧹 Сжаты длинные выводы старых инструментов (head+tail, ~%1k → ~%2k ток.) — LLM-суммаризация не потребовалась.")
                        .arg(QString::number(htStats.tokensBefore / 1000.0, 'f', 1),
                             QString::number(htStats.tokensAfter / 1000.0, 'f', 1)));
            }
        }
    }
    if (usage.recommendedAction == AiCompactionAction::Tier2Semantic &&
        AiContextCompactor::findSafeSplitIndex(mMessages, 8) > 2) {
        startSemanticCompaction(/*resumeChatAfter=*/true, /*userInitiated=*/false);
        return;
    }

    // CLI subscription invocations: keep the aggressive stateless prune only for cold starts
    // (when no remote CLI session is active) so turn 4+ never wipes a live resumed session.
    if (AiCliSubscriptionBackend::isCliProvider(profile.provider) && mCliSessionId.isEmpty()) {
        const AiPruneStats cliT1 = AiContextCompactor::applyTier1SurgicalPrune(mMessages, 6);
        if (cliT1.changed) {
            resetCliSessionState();
            mLastPromptTokens = 0;
            mMsgCountAtLastPrompt = 0;
        }
    }

    mLastRequestHadImages = false;
    for (const QJsonValue &mv : mMessages) {
        if (mv.toObject().value("content").isArray()) {
            mLastRequestHadImages = true;
            break;
        }
    }
    mStreamingBuffer.clear();
    mStreamingReasoningBuffer.clear();
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;
    mLastLoopCheckChars = 0;
    if (mStreamRenderTimer) mStreamRenderTimer->stop();
    removeStreamingPreviewTail();
    setBusyPhase(mAgentStepCount == 0
        ? tr("Ожидание ответа ИИ...")
        : tr("Анализ собранных данных… (цикл %1)").arg(mAgentStepCount + 1));
    const QJsonArray tools = activeToolsForCurrentTurn();
    const bool routeThroughCoreRunner =
        mUseCoreAgentRunner && (mCustomCoreTransport != nullptr || mForceCoreRunnerOnLiveChat);
    if (routeThroughCoreRunner) {
        QString lastUserPrompt;
        bool lastUserIsArray = false;
        for (int i = mMessages.size() - 1; i >= 0; --i) {
            const QJsonObject mo = mMessages.at(i).toObject();
            if (mo.value(QStringLiteral("role")).toString() == QLatin1String("user")) {
                if (mo.value(QStringLiteral("content")).isArray()) {
                    lastUserIsArray = true;
                } else {
                    lastUserPrompt = mo.value(QStringLiteral("content")).toString();
                }
                break;
            }
        }
        AiToolExecutionContext chatCtx = AiToolExecutionContext::makeInteractiveChat(
            static_cast<int>(mExecutionMode), mAttachedLocalFolders,
            !AiPrivacyShield::isLocalPilotProfile());
        chatCtx.sessionSpillDir = QDir(QDir::tempPath()).filePath(
            QStringLiteral("aicore_spills/%1").arg(mCurrentSessionId.isEmpty() ? QStringLiteral("default") : mCurrentSessionId));
        if (!mAttachedLocalFolders.isEmpty()) {
            chatCtx.fileBoundary.enforceBoundaries = true;
            chatCtx.fileBoundary.allowedReadRoots = mAttachedLocalFolders;
            chatCtx.fileBoundary.allowedWriteRoots = mAttachedLocalFolders;
            chatCtx.fileBoundary.workspaceOutputRoot = mAttachedLocalFolders.first();
        }
        const AiRunContext runCtx = AiRunContext::create(
            QStringLiteral("interactive_chat"), chatCtx,
            AiHostRegistry::host()->appIdentity().settingsOrg,
            mCurrentSessionProjectId > 0 ? QString::number(mCurrentSessionProjectId) : QString(),
            QString());

        AiAgentRunnerConfig rCfg;
        rCfg.profile = profile;
        rCfg.systemPrompt = effectiveSystemPrompt();
        rCfg.toolScope = mToolScope;
        rCfg.compactTools = mEconomyMode;
        rCfg.readOnlyAttachments = false;
        rCfg.reasoningEffort = mReasoningFallbackPending ? AiReasoningEffort::Auto : mReasoningEffort;
        rCfg.contextWindowTokens = ctxWindow;
        rCfg.autoCompactContext = true;
        rCfg.maxSteps = mMaxAgentSteps > 0 ? mMaxAgentSteps : 250;
        rCfg.initialActiveGroups = mActiveToolGroups;
        rCfg.enableParallelReads = true;
        rCfg.enableStreaming = mEnableStreaming;
        rCfg.enablePromptCaching = mEnablePromptCaching;
        rCfg.maxOutputTokens = profile.maxOutputTokens;
        rCfg.maxDegenerateRetries = AiCliSubscriptionBackend::isCliProvider(profile.provider) ? 0 : 2;
        if (mMessages.size() > 2 || lastUserIsArray) {
            rCfg.initialMessages = mMessages;
        }
        for (const QString &lf : mAttachedLocalFiles) {
            const QString ext = QFileInfo(lf).suffix().toLower();
            if (!ext.isEmpty()) rCfg.attachedExtensions << ext;
        }

        AiAgentRunnerDeps rDeps;
        rDeps.toolService = mService;
        syncWorkspaceOverlayConfig();
        if (!mAttachedLocalFolders.isEmpty()) {
            rDeps.workspaceOverlay = &mWorkspaceOverlay;
        }
        if (mCustomCoreTransport) {
            rDeps.transport = mCustomCoreTransport;
        } else {
            rDeps.transport = std::make_shared<AiProtectedChatTransport>(this, /*allowStatefulCliResume=*/true);
            rDeps.subagentTransport = std::make_shared<AiProtectedChatTransport>(this, /*allowStatefulCliResume=*/false);
        }

        QPointer<AiChatSessionPane> selfGuard(this);
        if (mExecutionMode == AiExecutionMode::PlanStaging) {
            rDeps.toolInterceptorOnlyForWrites = true;
            rDeps.toolInterceptor = [selfGuard](const QString &toolName,
                                                const QJsonObject &normArgs,
                                                const AiRunContext &rc) -> AiToolInterceptOutcome {
                AiToolInterceptOutcome out;
                if (!selfGuard || !selfGuard->mService) return out;
                if (selfGuard->mService->isReadOnlyToolCall(toolName, normArgs)) {
                    return out;
                }
                const bool hasHostUploadTarget =
                    normArgs.value(QStringLiteral("plot_id")).toInt(0) > 0 &&
                    (normArgs.value(QStringLiteral("save_as_new_version")).toBool(false) ||
                     normArgs.value(QStringLiteral("upload_to_db")).toBool(false) ||
                     toolName == QLatin1String("load_document_file") ||
                     toolName == QLatin1String("create_document_version") ||
                     toolName == QLatin1String("update_plot_metadata"));
                const bool isExplicitHostOrSpecialPlanTool =
                    hasHostUploadTarget ||
                    normArgs.value(QStringLiteral("target_project_id")).toInt(0) > 0 ||
                    normArgs.value(QStringLiteral("upload_to_db")).toBool(false) ||
                    toolName == QLatin1String("load_document_file") ||
                    toolName == QLatin1String("create_document_version") ||
                    toolName == QLatin1String("update_plot_metadata") ||
                    toolName == QLatin1String("propagate_project_changes") ||
                    toolName == QLatin1String("update_project_knowledge");
                const bool isLocalOverlayWrite =
                    !selfGuard->mAttachedLocalFolders.isEmpty() &&
                    !isExplicitHostOrSpecialPlanTool &&
                    selfGuard->mWorkspaceOverlay.isLocalFileWriteTool(toolName, normArgs);
                if (isLocalOverlayWrite) {
                    return out;
                }
                AiToolCall tc;
                tc.name = toolName;
                tc.arguments = normArgs;
                out.handled = true;
                out.syntheticResult = selfGuard->handleToolInPlanMode(tc, rc.accessContext);
                return out;
            };
        } else {
            // S2-06: In Autonomous mode, snapshot any target local files BEFORE write tools execute
            // so the engineer can roll back all file mutations of the last turn in 1 click!
            mLastTurnFileJournal.beginTurn(QDir::tempPath() + QStringLiteral("/aicore_turn_rollback"));
            updateUndoTurnBarUi();
            rDeps.toolInterceptorOnlyForWrites = true;
            rDeps.toolInterceptor = [selfGuard](const QString &toolName,
                                                const QJsonObject &normArgs,
                                                const AiRunContext &) -> AiToolInterceptOutcome {
                AiToolInterceptOutcome out; // pass-through (handled=false)
                if (!selfGuard || !selfGuard->mService) return out;
                if (selfGuard->mService->isReadOnlyToolCall(toolName, normArgs)) return out;
                for (const char *k : {"output_path", "file_path", "path", "target_path", "dest_path"}) {
                    const QString raw = normArgs.value(QLatin1String(k)).toString().trimmed();
                    if (raw.isEmpty()) continue;
                    const QString resolved = selfGuard->resolveLocalToolFilePath(raw);
                    if (!resolved.isEmpty()) {
                        selfGuard->mLastTurnFileJournal.snapshotBeforeWrite(resolved, toolName);
                    }
                }
                return out;
            };
        }

        mActiveCoreRunner = std::make_shared<AiAgentRunner>(runCtx, rCfg, rDeps);
        std::weak_ptr<void> weakLife(mRunnerObserverLifetime);
        mActiveCoreRunner->addObserver(weakLife, [selfGuard](const AiAgentEvent &ev) {
            if (!selfGuard) return;

            if (ev.kind == QLatin1String("tool_groups_activated")) {
                for (const QJsonValue &gv : ev.payload.value(QStringLiteral("groups")).toArray()) {
                    const QString gid = gv.toString().trimmed();
                    if (!gid.isEmpty()) selfGuard->mActiveToolGroups.insert(gid);
                }
            } else if (ev.kind == QLatin1String("state_changed")) {
                const QString st = AiAgentRunner::stateToString(ev.state);
                QString label = st;
                if (ev.state == AiAgentRunState::Planning) label = tr("Планирование");
                else if (ev.state == AiAgentRunState::RequestingModel) label = tr("Запрос к модели");
                else if (ev.state == AiAgentRunState::ValidatingCalls) label = tr("Проверка вызовов");
                else if (ev.state == AiAgentRunState::Executing) label = tr("Выполнение");
                else if (ev.state == AiAgentRunState::Checking) label = tr("Анализ");
                else if (ev.state == AiAgentRunState::WaitingApproval) label = tr("Согласование");
                if (selfGuard->mAgentTelemetryBar) {
                    selfGuard->mAgentTelemetryBar->updateRunnerState(label, true);
                }
            } else if (ev.kind == QLatin1String("context_budget_updated")) {
                if (selfGuard->mAgentTelemetryBar) {
                    AiMeasuredContextBudget b;
                    b.systemPromptBytes = static_cast<qint64>(ev.payload.value(QStringLiteral("system_prompt_bytes")).toDouble());
                    b.systemPromptTokens = ev.payload.value(QStringLiteral("system_prompt_tokens")).toInt();
                    b.toolSchemasBytes = static_cast<qint64>(ev.payload.value(QStringLiteral("tool_schemas_bytes")).toDouble());
                    b.toolSchemasCount = ev.payload.value(QStringLiteral("tool_schemas_count")).toInt();
                    b.toolSchemasTokens = ev.payload.value(QStringLiteral("tool_schemas_tokens")).toInt();
                    b.messagesBytes = static_cast<qint64>(ev.payload.value(QStringLiteral("messages_bytes")).toDouble());
                    b.messagesCount = ev.payload.value(QStringLiteral("messages_count")).toInt();
                    b.messagesTokens = ev.payload.value(QStringLiteral("messages_tokens")).toInt();
                    b.totalBytes = static_cast<qint64>(ev.payload.value(QStringLiteral("total_bytes")).toDouble());
                    b.totalTokens = ev.payload.value(QStringLiteral("total_tokens")).toInt();
                    b.contextWindowTokens = ev.payload.value(QStringLiteral("context_window_tokens")).toInt(128000);
                    b.utilizationPercent = ev.payload.value(QStringLiteral("utilization_percent")).toInt();
                    selfGuard->mAgentTelemetryBar->updateContextBudget(b);
                }
            } else if (ev.kind == QLatin1String("context_compacted")) {
                const int beforeTok = ev.payload.value(QStringLiteral("tokens_before")).toInt();
                const int afterTok = ev.payload.value(QStringLiteral("tokens_after")).toInt();
                const int removedMsgs = ev.payload.value(QStringLiteral("removed_messages")).toInt();
                if (selfGuard->mAgentTelemetryBar) {
                    selfGuard->mAgentTelemetryBar->recordCompaction(beforeTok, afterTok, removedMsgs);
                }
                selfGuard->appendSystemNote(
                    tr("🧹 Автосжатие контекста (AiContextBudgetManager): %1 → %2 ток. (свёрнуто %3 сообщ., ID/хендлы/пары tool_calls сохранены).")
                        .arg(beforeTok)
                        .arg(afterTok)
                        .arg(removedMsgs));
            } else if (ev.kind == QLatin1String("plan_updated")) {
                if (selfGuard->mAgentTelemetryBar) {
                    selfGuard->mAgentTelemetryBar->updateDependencyPlan(ev.payload);
                }
            } else if (ev.kind == QLatin1String("plan_replanned")) {
                const QString targetKey = ev.payload.value(QStringLiteral("target_key")).toString();
                QStringList invalidated;
                for (const QJsonValue &iv : ev.payload.value(QStringLiteral("invalidated_steps")).toArray()) {
                    invalidated << iv.toString();
                }
                if (selfGuard->mAgentTelemetryBar) {
                    selfGuard->mAgentTelemetryBar->updateDependencyPlan(
                        ev.payload.value(QStringLiteral("plan")).toObject(), targetKey, invalidated);
                }
                if (!invalidated.isEmpty()) {
                    selfGuard->appendSystemNote(
                        tr("↻ Селективное перепланирование DAG по цели <code>%1</code>: сброшено шагов — %2.")
                            .arg(targetKey.toHtmlEscaped())
                            .arg(invalidated.size()));
                }
            } else if (ev.kind == QLatin1String("parallel_batch_started")) {
                const int sz = ev.payload.value(QStringLiteral("batch_size")).toInt();
                const int mc = ev.payload.value(QStringLiteral("max_concurrency")).toInt();
                const int cad = ev.payload.value(QStringLiteral("cad_tasks")).toInt();
                if (selfGuard->mAgentTelemetryBar) {
                    selfGuard->mAgentTelemetryBar->updateParallelBatchStarted(sz, mc, cad);
                }
                selfGuard->setBusyPhase(tr("⚡ Параллельное чтение: %1 док. (до %2 потоков)…").arg(sz).arg(mc));
            } else if (ev.kind == QLatin1String("parallel_batch_completed")) {
                const int sz = ev.payload.value(QStringLiteral("batch_size")).toInt();
                const int okCnt = ev.payload.value(QStringLiteral("succeeded")).toInt();
                const int failCnt = ev.payload.value(QStringLiteral("failed")).toInt();
                const int thr = ev.payload.value(QStringLiteral("distinct_worker_threads")).toInt();
                const qint64 dur = static_cast<qint64>(ev.payload.value(QStringLiteral("max_duration_ms")).toDouble());
                if (selfGuard->mAgentTelemetryBar) {
                    selfGuard->mAgentTelemetryBar->updateParallelBatchCompleted(sz, okCnt, failCnt, thr, dur);
                }
            } else if (ev.kind == QLatin1String("specialist_started")) {
                const QString role = ev.payload.value(QStringLiteral("role")).toString();
                const QString preview = ev.payload.value(QStringLiteral("prompt_preview")).toString();
                if (selfGuard->mAgentTelemetryBar) {
                    selfGuard->mAgentTelemetryBar->updateSpecialistStarted(role, preview);
                }
                selfGuard->setBusyPhase(tr("🎓 Консультация специалиста (%1)…").arg(role));
            } else if (ev.kind == QLatin1String("specialist_completed")) {
                if (selfGuard->mAgentTelemetryBar) {
                    selfGuard->mAgentTelemetryBar->updateSpecialistCompleted(ev.payload);
                }
            } else if (ev.kind == QLatin1String("stream_delta")) {
                const QString chunk = ev.payload.value(QStringLiteral("chunk")).toString();
                if (!chunk.isEmpty() && selfGuard->mBusy) {
                    selfGuard->mStreamingBuffer += chunk;
                    if (selfGuard->mActivityThinkingLabel && selfGuard->mActivityThinkingLabel->isVisible()) {
                        selfGuard->mActivityThinkingLabel->setVisible(false);
                    }
                    const QString typingPhase = tr("Печатает ответ...");
                    if (selfGuard->mBusyPhase != typingPhase) {
                        selfGuard->setBusyPhase(typingPhase);
                    }
                    selfGuard->scheduleStreamingPreviewRender();
                }
            } else if (ev.kind == QLatin1String("stream_reasoning_delta")) {
                const QString chunk = ev.payload.value(QStringLiteral("chunk")).toString();
                if (!chunk.isEmpty() && selfGuard->mBusy) {
                    const bool firstReasoningChunk = selfGuard->mStreamingReasoningBuffer.isEmpty();
                    selfGuard->mStreamingReasoningBuffer += chunk;
                    selfGuard->mBusyPhase = tr("💭 Размышляет… (%1 симв.)").arg(selfGuard->mStreamingReasoningBuffer.size());
                    if (firstReasoningChunk) {
                        selfGuard->onSpinnerTick();
                    }
                }
            } else if (ev.kind == QLatin1String("stream_tool_call_started")) {
                const QString toolName = ev.payload.value(QStringLiteral("tool")).toString();
                if (!toolName.isEmpty() && selfGuard->mBusy) {
                    selfGuard->setBusyPhase(tr("Подготовка: %1...").arg(friendlyToolName(toolName)));
                }
            } else if (ev.kind == QLatin1String("reasoning_loop_aborted")) {
                const QString reason = ev.payload.value(QStringLiteral("reason")).toString().trimmed();
                const int attempt = ev.payload.value(QStringLiteral("recovery_attempt")).toInt(1);
                const int maxRec = ev.payload.value(QStringLiteral("max_recoveries")).toInt(2);
                selfGuard->mStreamingReasoningBuffer.clear();
                selfGuard->mLastLoopCheckChars = 0;
                selfGuard->appendSystemNote(
                    tr("↻ Обнаружено зацикливание рассуждений (CoT%1) — автоматически перевожу модель к конкретному действию (%2/%3)…")
                        .arg(reason.isEmpty() ? QString() : QStringLiteral(": ") + reason.toHtmlEscaped())
                        .arg(attempt)
                        .arg(maxRec));
            } else if (ev.kind == QLatin1String("assistant_turn")) {
                if (selfGuard->mStreamRenderTimer) selfGuard->mStreamRenderTimer->stop();
                const bool hadCommittedThinking = selfGuard->mStreamThinkingCommitted;
                const int committedIdx = selfGuard->mStreamThinkingEntryIdx;
                selfGuard->mStreamThinkingCommitted = false;
                selfGuard->mStreamThinkingEntryIdx = -1;
                selfGuard->mStreamingBuffer.clear();
                selfGuard->mStreamingReasoningBuffer.clear();
                selfGuard->removeStreamingPreviewTail();

                const QString reasoningText = ev.payload.value(QStringLiteral("reasoning")).toString().trimmed();
                if (!reasoningText.isEmpty()) {
                    if (hadCommittedThinking &&
                        committedIdx >= 0 &&
                        committedIdx < selfGuard->mTranscript.size() &&
                        selfGuard->mTranscript.at(committedIdx).kind == AiTranscriptEntry::Kind::Thinking) {
                        selfGuard->mTranscript[committedIdx].rawText = reasoningText;
                    } else {
                        AiTranscriptEntry te;
                        te.kind = AiTranscriptEntry::Kind::Thinking;
                        te.rawText = reasoningText;
                        te.thinkingIndex = selfGuard->mTranscript.size();
                        selfGuard->mTranscript.append(te);
                        selfGuard->appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
                            te, selfGuard->mToolLogs, selfGuard->isDarkTheme(),
                            &selfGuard->mCapturedTables, &selfGuard->mCapturedCodeBlocks));
                    }
                }
                const bool hasTools = ev.payload.value(QStringLiteral("has_tool_calls")).toBool(false);
                const QString contentText = ev.payload.value(QStringLiteral("content")).toString();
                if (hasTools && !contentText.trimmed().isEmpty()) {
                    selfGuard->appendUserOrAssistantMessage(tr("ИИ-Инженер"), false, contentText);
                }
            } else if (ev.kind == QLatin1String("tool_executed")) {
                const QString tName = ev.payload.value(QStringLiteral("tool")).toString();
                selfGuard->setBusyPhase(tr("Инструмент: %1…").arg(friendlyToolName(tName)));
                if (selfGuard->mActiveCoreRunner) {
                    selfGuard->mTurnVerificationLedger = selfGuard->mActiveCoreRunner->verificationLedger();
                }
                if (selfGuard->mExecutionMode == AiExecutionMode::PlanStaging) {
                    selfGuard->syncOverlayDraftsToStagedActions();
                }
                if (tName != QLatin1String("ask_user_options")) {
                    const QJsonObject tArgs = ev.payload.value(QStringLiteral("args")).toObject();
                    const QJsonObject tRes = ev.payload.value(QStringLiteral("result")).toObject();
                    const QJsonArray tVisionImages = ev.payload.value(QStringLiteral("vision_images")).toArray();
                    const bool tOk = ev.payload.value(QStringLiteral("ok")).toBool(false);
                    QString shortErr = ev.payload.value(QStringLiteral("error")).toString().section(QLatin1Char('\n'), 0, 0).trimmed();
                    if (shortErr.size() > 90) shortErr = shortErr.left(87) + QStringLiteral("...");

                    QJsonObject prettyPayload = ev.payload;
                    if (prettyPayload.contains(QStringLiteral("vision_images"))) {
                        prettyPayload.insert(QStringLiteral("vision_images_count"), tVisionImages.size());
                        prettyPayload.remove(QStringLiteral("vision_images"));
                    }

                    AiToolLogEntry logEntry;
                    logEntry.toolName = tName;
                    logEntry.friendlyName = friendlyToolName(tName);
                    logEntry.targetSummary = formatToolTarget(tName, tArgs, tRes);
                    logEntry.outcomeSummary = tOk ? formatToolOutcome(tName, tArgs, tRes) : QString();
                    logEntry.argsPretty = QString::fromUtf8(QJsonDocument(tArgs).toJson(QJsonDocument::Indented));
                    logEntry.resultPretty = QString::fromUtf8(QJsonDocument(prettyPayload).toJson(QJsonDocument::Indented));
                    logEntry.ok = tOk;
                    logEntry.shortError = shortErr;
                    if (tOk) {
                        if (selfGuard->mExecutionMode != AiExecutionMode::PlanStaging &&
                            selfGuard->mService && !selfGuard->mService->isReadOnlyToolCall(tName, tArgs)) {
                            const QJsonObject rSub = tRes.value(QStringLiteral("result")).isObject()
                                ? tRes.value(QStringLiteral("result")).toObject()
                                : tRes;
                            for (const char *k : {"output_path", "file_path", "path", "written_path"}) {
                                const QString p1 = selfGuard->resolveLocalToolFilePath(rSub.value(QLatin1String(k)).toString());
                                if (!p1.isEmpty()) selfGuard->mLastTurnFileJournal.recordTouchedPath(p1, tName);
                                const QString p2 = selfGuard->resolveLocalToolFilePath(tArgs.value(QLatin1String(k)).toString());
                                if (!p2.isEmpty()) selfGuard->mLastTurnFileJournal.recordTouchedPath(p2, tName);
                            }
                        }
                        extractToolVisualsAndFiles(tName, tRes, tVisionImages, selfGuard->sessionMediaDir(),
                                                   logEntry.images, logEntry.files);
                    }
                    const int logIdx = selfGuard->mToolLogs.size();
                    selfGuard->mToolLogs.append(logEntry);
                    selfGuard->appendToolLogNote(logIdx);
                    if (!logEntry.images.isEmpty() || !logEntry.files.isEmpty()) {
                        QString srcInPath = tArgs.value(QStringLiteral("file_path")).toString();
                        if (srcInPath.isEmpty()) {
                            srcInPath = tArgs.value(QStringLiteral("output_path")).toString();
                        }
                        selfGuard->recordTurnFinalVisualsAndFiles(tName, logEntry.images, logEntry.files, srcInPath);
                        selfGuard->notifySessionFilesChanged();
                    }
                }
            } else if (ev.kind == QLatin1String("waiting_input")) {
                if (selfGuard->mStreamRenderTimer) selfGuard->mStreamRenderTimer->stop();
                selfGuard->removeStreamingPreviewTail();
                selfGuard->mStreamingBuffer.clear();
                selfGuard->mStreamingReasoningBuffer.clear();
                selfGuard->mStreamThinkingCommitted = false;
                selfGuard->mStreamThinkingEntryIdx = -1;
                if (selfGuard->mActiveCoreRunner) {
                    if (!selfGuard->mActiveCoreRunner->messages().isEmpty()) {
                        selfGuard->mMessages = selfGuard->mActiveCoreRunner->messages();
                    }
                    selfGuard->mActiveToolGroups.unite(selfGuard->mActiveCoreRunner->activeGroups());
                    selfGuard->mTurnVerificationLedger = selfGuard->mActiveCoreRunner->verificationLedger();
                    selfGuard->mLastDeliveryStatus = AiRunDeliveryStatus::Waiting;
                    selfGuard->mLastDeliveryReason = selfGuard->mActiveCoreRunner->lastDeliveryReason().isEmpty()
                        ? QStringLiteral("waiting_for_user_input")
                        : selfGuard->mActiveCoreRunner->lastDeliveryReason();
                }
                selfGuard->setBusy(false);
                if (selfGuard->mAgentTelemetryBar) {
                    selfGuard->mAgentTelemetryBar->updateRunnerState(tr("Ждёт ответ"), true);
                }
                const QString question = ev.payload.value(QStringLiteral("question")).toString();
                const bool allowMultiple = ev.payload.value(QStringLiteral("allow_multiple")).toBool(false);
                QList<AiQuickChoice> choices;
                for (const QJsonValue &ov : ev.payload.value(QStringLiteral("options")).toArray()) {
                    const QString opt = ov.toString().trimmed();
                    if (!opt.isEmpty()) {
                        choices.append(AiQuickChoice{opt, opt});
                    }
                }
                if (!question.isEmpty()) {
                    selfGuard->appendSystemNote(QStringLiteral("❓ ") + question.toHtmlEscaped());
                }
                if (!choices.isEmpty()) {
                    selfGuard->showQuickChoices(
                        choices,
                        question.isEmpty() ? tr("Выберите вариант:") : question,
                        allowMultiple);
                }
                selfGuard->saveCurrentSession();
            } else if (ev.kind == QLatin1String("completed")) {
                if (selfGuard->mStreamRenderTimer) selfGuard->mStreamRenderTimer->stop();
                selfGuard->removeStreamingPreviewTail();
                selfGuard->mStreamingBuffer.clear();
                selfGuard->mStreamingReasoningBuffer.clear();
                selfGuard->mStreamThinkingCommitted = false;
                selfGuard->mStreamThinkingEntryIdx = -1;
                if (selfGuard->mActiveCoreRunner) {
                    if (!selfGuard->mActiveCoreRunner->messages().isEmpty()) {
                        selfGuard->mMessages = selfGuard->mActiveCoreRunner->messages();
                    }
                    selfGuard->mActiveToolGroups.unite(selfGuard->mActiveCoreRunner->activeGroups());
                    selfGuard->mTurnVerificationLedger = selfGuard->mActiveCoreRunner->verificationLedger();
                    selfGuard->mTurnVerificationLedger.refreshStaleness();
                    selfGuard->mLastDeliveryStatus = selfGuard->mActiveCoreRunner->deliveryStatus();
                    selfGuard->mLastDeliveryReason = selfGuard->mActiveCoreRunner->lastDeliveryReason();
                }
                const QString answerText = ev.payload.value(QStringLiteral("content")).toString();
                if (selfGuard->mExecutionMode == AiExecutionMode::PlanStaging) {
                    selfGuard->syncOverlayDraftsToStagedActions();
                }
                if (!selfGuard->mStagedActions.isEmpty() &&
                    (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::Answer ||
                     selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::VerifiedDelivery)) {
                    selfGuard->mLastDeliveryStatus = AiRunDeliveryStatus::Draft;
                    selfGuard->mLastDeliveryReason = QStringLiteral("staged_for_plan_review");
                }
                if (selfGuard->mLastDeliveryReason.isEmpty()) {
                    QString reason;
                    selfGuard->mLastDeliveryStatus = AiTargetVerificationLedger::classifyDeliveryStatus(
                        selfGuard->mTurnVerificationLedger,
                        !answerText.trimmed().isEmpty(),
                        false,
                        !selfGuard->mStagedActions.isEmpty() ||
                            (selfGuard->mActiveCoreRunner && selfGuard->mActiveCoreRunner->hasStagedPlan()),
                        !selfGuard->mTurnVerificationLedger.isEmpty(),
                        false,
                        &reason);
                    selfGuard->mLastDeliveryReason = reason;
                }
                const QList<AiChatImageItem> finalImgs = selfGuard->mTurnFinalImages;
                QList<AiChatFileCard> finalFiles = selfGuard->mTurnFinalFiles;
                selfGuard->mTurnFinalImages.clear();
                selfGuard->mTurnFinalFiles.clear();
                if (!answerText.isEmpty() || !finalImgs.isEmpty() || !finalFiles.isEmpty()) {
                    const bool needsRerender = !finalFiles.isEmpty()
                        && selfGuard->applyDeliverableVersioningAcrossTurns(finalFiles);
                    selfGuard->appendUserOrAssistantMessage(tr("ИИ-Инженер"), false, answerText, finalImgs, finalFiles);
                    if (needsRerender) {
                        selfGuard->rerenderTranscript();
                    }
                    if (!answerText.isEmpty()) {
                        bool suggestMulti = false;
                        const QList<AiQuickChoice> choices = selfGuard->extractQuickChoices(answerText, &suggestMulti);
                        if (!choices.isEmpty()) {
                            selfGuard->showQuickChoices(choices, tr("Возможные следующие шаги:"), suggestMulti);
                        }
                    }
                    if (!finalFiles.isEmpty()) {
                        selfGuard->notifySessionFilesChanged();
                        selfGuard->updateDeliverablesBar();
                    }
                }
                if (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::Error) {
                    QStringList details;
                    for (const auto &fr : selfGuard->mTurnVerificationLedger.failedRecords()) {
                        details << QStringLiteral("%1 (%2)").arg(QFileInfo(fr.targetKey).fileName(), fr.outcome.status);
                    }
                    for (const auto &sr : selfGuard->mTurnVerificationLedger.staleRecords()) {
                        details << QStringLiteral("%1 (устарел: %2)").arg(QFileInfo(sr.targetKey).fileName(), sr.staleReason);
                    }
                    if (!details.isEmpty()) {
                        selfGuard->appendSystemNote(
                            tr("⚠ Итог помечен как ошибка (%1): %2")
                                .arg(aiRunDeliveryStatusToString(selfGuard->mLastDeliveryStatus),
                                     details.join(QStringLiteral("; ")).toHtmlEscaped()), true);
                    }
                } else if (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::PartialResult) {
                    QStringList details;
                    for (const auto &fr : selfGuard->mTurnVerificationLedger.failedRecords()) {
                        details << QStringLiteral("%1 (%2)").arg(QFileInfo(fr.targetKey).fileName(), fr.outcome.status);
                    }
                    for (const auto &sr : selfGuard->mTurnVerificationLedger.staleRecords()) {
                        details << QStringLiteral("%1 (устарел)").arg(QFileInfo(sr.targetKey).fileName());
                    }
                    if (!details.isEmpty()) {
                        selfGuard->appendSystemNote(
                            tr("⚠ Частичный результат: часть файлов подтверждена, но есть непроверенные или устаревшие цели: %1")
                                .arg(details.join(QStringLiteral("; ")).toHtmlEscaped()), false);
                    }
                }
                if (selfGuard->mAgentTelemetryBar) {
                    QString runnerLabel = tr("Готов");
                    if (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::Error) runnerLabel = tr("Ошибка проверки");
                    else if (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::PartialResult) runnerLabel = tr("Частичный результат");
                    else if (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::Draft)
                        runnerLabel = selfGuard->mTurnVerificationLedger.hasAnyUnverifiedDiskOutput()
                            ? tr("Черновик (без доменной проверки)")
                            : tr("Черновик");
                    else if (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::Waiting) runnerLabel = tr("Ожидание");
                    else if (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::VerifiedDelivery) runnerLabel = tr("Подтверждено");
                    selfGuard->mAgentTelemetryBar->updateRunnerState(runnerLabel, true);
                }
                selfGuard->setBusy(false);
                selfGuard->updateUndoTurnBarUi();
                selfGuard->refreshContextBudgetIndicator();
                selfGuard->saveCurrentSession();
                selfGuard->maybeTriggerBackgroundKnowledgeUpdate(answerText);
            } else if (ev.kind == QLatin1String("failed") ||
                       ev.kind == QLatin1String("cancelled") ||
                       ev.kind == QLatin1String("budget_exhausted") ||
                       ev.kind == QLatin1String("policy_blocked") ||
                       ev.kind == QLatin1String("empty_output") ||
                       ev.kind == QLatin1String("edit_verification_failed") ||
                       ev.kind == QLatin1String("reasoning_loop_detected") ||
                       (AiAgentRunner::isTerminalState(ev.state) && ev.state != AiAgentRunState::Completed)) {
                if (selfGuard->mStreamRenderTimer) selfGuard->mStreamRenderTimer->stop();
                selfGuard->removeStreamingPreviewTail();
                selfGuard->mStreamingBuffer.clear();
                selfGuard->mStreamingReasoningBuffer.clear();
                selfGuard->mStreamThinkingCommitted = false;
                selfGuard->mStreamThinkingEntryIdx = -1;
                selfGuard->mTurnFinalImages.clear();
                selfGuard->mTurnFinalFiles.clear();
                const QString errMsg = ev.payload.value(QStringLiteral("error")).toString().trimmed();
                if (selfGuard->mActiveCoreRunner) {
                    if (!selfGuard->mActiveCoreRunner->messages().isEmpty()) {
                        selfGuard->mMessages = selfGuard->mActiveCoreRunner->messages();
                    }
                    selfGuard->mActiveToolGroups.unite(selfGuard->mActiveCoreRunner->activeGroups());
                    selfGuard->mTurnVerificationLedger = selfGuard->mActiveCoreRunner->verificationLedger();
                    selfGuard->mTurnVerificationLedger.refreshStaleness();
                    selfGuard->mLastDeliveryStatus = selfGuard->mActiveCoreRunner->deliveryStatus();
                    selfGuard->mLastDeliveryReason = selfGuard->mActiveCoreRunner->lastDeliveryReason();
                }
                if (ev.kind != QLatin1String("cancelled") &&
                    selfGuard->mLastDeliveryStatus != AiRunDeliveryStatus::PartialResult) {
                    selfGuard->mLastDeliveryStatus = AiRunDeliveryStatus::Error;
                }
                if (selfGuard->mLastDeliveryReason.isEmpty()) {
                    selfGuard->mLastDeliveryReason = errMsg.isEmpty() ? ev.kind : errMsg;
                }
                if (selfGuard->mAgentTelemetryBar) {
                    QString stateLabel = tr("Ошибка");
                    if (ev.kind == QLatin1String("cancelled")) stateLabel = tr("Отменён");
                    else if (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::PartialResult) stateLabel = tr("Частичный результат");
                    else if (ev.kind == QLatin1String("edit_verification_failed")) stateLabel = tr("Ошибка проверки");
                    selfGuard->mAgentTelemetryBar->updateRunnerState(stateLabel, true);
                }
                if (!(ev.kind == QLatin1String("cancelled") && selfGuard->mIgnoreNextRunnerCancelNote)) {
                    const QString displayErr = errMsg.isEmpty()
                        ? (ev.kind == QLatin1String("cancelled")
                               ? tr("Выполнение агента отменено.")
                               : tr("Выполнение остановлено (%1).").arg(ev.kind))
                        : errMsg;
                    selfGuard->appendSystemNote(displayErr.toHtmlEscaped(), ev.kind != QLatin1String("cancelled"));
                }
                selfGuard->setBusy(false);
                selfGuard->updateUndoTurnBarUi();
                selfGuard->refreshContextBudgetIndicator();
                selfGuard->saveCurrentSession();
            }
        });
        mActiveCoreRunner->start(0, lastUserPrompt);
        return;
    }

    refreshContextBudgetIndicator();
    if (mAgentTelemetryBar) {
        mAgentTelemetryBar->updateRunnerState(tr("Запрос к модели"), false);
    }

    AiChatOptions opts;
    opts.enableStreaming = mEnableStreaming;
    opts.enablePromptCaching = mEnablePromptCaching;
    if (mForceOffReasoningNextStep) {
        mForceOffReasoningNextStep = false;
        mForceLowReasoningNextStep = false;
        opts.reasoningEffort = mReasoningFallbackPending ? AiReasoningEffort::Auto : AiReasoningEffort::Off;
    } else if (mForceLowReasoningNextStep) {
        mForceLowReasoningNextStep = false;
        opts.reasoningEffort = (mReasoningEffort == AiReasoningEffort::Off)
            ? AiReasoningEffort::Off
            : (mReasoningFallbackPending ? AiReasoningEffort::Auto : AiReasoningEffort::Low);
    } else {
        opts.reasoningEffort = mReasoningFallbackPending ? AiReasoningEffort::Auto : mReasoningEffort;
    }
    opts.maxOutputTokens = profile.maxOutputTokens;
    QJsonArray outboundMsgs;
    bool usedMask = false;
    if (!prepareProtectedOutbound(QStringLiteral("chat"), profile, mMessages, 0, outboundMsgs, opts, &usedMask, true)) {
        return;
    }
    mCurrentRequestMasked = usedMask;

    // QUOTA01: resume only when provider+model+baseUrl+extraParam, the tool catalog, and the
    // already-synced message prefix all match. Otherwise cold-start and capture a fresh session id.
    if (AiCliSubscriptionBackend::isCliProvider(profile.provider)) {
        const QString profileFp = quotaCliProfileFingerprint(profile);
        const int total = outboundMsgs.size();
        const bool sameProfile = profileFp == mCliSessionProfileFingerprint;
        QJsonArray addedTools;
        QHash<QString, QString> currentToolHashes;
        const bool toolsCompatible = AiCliSubscriptionBackend::computeAddedToolsForResume(
            mCliSessionSyncedToolHashes, tools, &addedTools, &currentToolHashes);
        const bool prefixOk =
            !mCliSessionId.isEmpty() &&
            mCliSessionLastSyncedMessageCount >= 0 &&
            mCliSessionLastSyncedMessageCount < total &&
            mCliSessionHashPrefixCount >= 0 &&
            mCliSessionHashPrefixCount <= mCliSessionLastSyncedMessageCount &&
            quotaCliMessagesPrefixHash(outboundMsgs, mCliSessionHashPrefixCount) == mCliSessionPrefixHash;
        const bool stateUsable = !mCliSessionId.isEmpty() && sameProfile && toolsCompatible && prefixOk;
        if (!stateUsable) {
            resetCliSessionState();
            addedTools = QJsonArray();
        }
        opts.cliStatefulSession = true;
        if (stateUsable) {
            opts.cliResumeSessionId = mCliSessionId;
            opts.cliSentMessageCount = mCliSessionLastSyncedMessageCount;
            QJsonArray delta;
            for (int i = mCliSessionLastSyncedMessageCount; i < total; ++i) {
                delta.append(outboundMsgs.at(i));
            }
            opts.cliDeltaMessages = delta;
            opts.cliAddedTools = addedTools;
        }
        mCliPendingStateful = true;
        mCliPendingResume = stateUsable;
        mCliPendingMessageCount = total;
        mCliPendingProfileFingerprint = profileFp;
        mCliPendingSyncedToolHashes = currentToolHashes;
        mCliPendingPrefixHash = quotaCliMessagesPrefixHash(outboundMsgs, total);
    } else {
        resetCliSessionState();
    }
    mLlmClient->sendChat(profile, outboundMsgs, tools, opts);
}

void AiChatSessionPane::resetStreamingCursorState()
{
    mStreamBlockAnchorPos = -1;
    mStreamBodyTailAnchorPos = -1;
    mStreamCommittedOffset = 0;
    mStreamBodyStarted = false;
    mLastStreamRenderedChars = 0;
}

void AiChatSessionPane::removeStreamingPreviewTail()
{
    if (mChatView && mStreamBlockAnchorPos >= 0) {
        QTextDocument *doc = mChatView->document();
        const int maxPos = qMax(0, doc->characterCount() - 1);
        if (mStreamBlockAnchorPos <= maxPos) {
            QTextCursor cur(doc);
            cur.beginEditBlock();
            cur.setPosition(mStreamBlockAnchorPos);
            cur.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
            cur.removeSelectedText();
            if (mStreamBlockAnchorPos == 0) {
                QTextBlockFormat cleanBf;
                cleanBf.setAlignment(Qt::AlignLeft);
                cur.setBlockFormat(cleanBf);
                cur.setCharFormat(QTextCharFormat());
            } else {
                QTextCursor endCur = doc->rootFrame()->lastCursorPosition();
                if (!endCur.currentTable()) {
                    QTextBlockFormat bf = endCur.blockFormat();
                    if ((bf.alignment() & Qt::AlignHCenter) || (bf.alignment() & Qt::AlignRight)) {
                        bf.setAlignment(Qt::AlignLeft);
                        endCur.setBlockFormat(bf);
                    }
                }
            }
            cur.endEditBlock();
        }
    }
    resetStreamingCursorState();
}

void AiChatSessionPane::scheduleStreamingPreviewRender()
{
    if (!mStreamRenderTimer || mStreamRenderTimer->isActive()) return;
    // During pure Chain-of-Thought phase before answer text arrives, update calmly (350ms) so UI stays rock-steady
    if (mStreamingBuffer.isEmpty() && !mStreamingReasoningBuffer.isEmpty()) {
        mStreamRenderTimer->start(350);
        return;
    }
    // Adaptive throttle based ONLY on the mutable live tail size (committed blocks are never re-parsed)
    const int tailLen = qMax(0, mStreamingBuffer.size() - mStreamCommittedOffset);
    int intervalMs = 60;
    if (tailLen >= 8000) {
        intervalMs = 260;
    } else if (tailLen >= 3500) {
        intervalMs = 170;
    } else if (tailLen >= 1200) {
        intervalMs = 105;
    }
    mStreamRenderTimer->start(intervalMs);
}

void AiChatSessionPane::onLlmStreamDelta(const QString &textChunk)
{
    if (mCoreRunnerOwnsLiveClient) return;
    if (!mBusy || textChunk.isEmpty()) return;
    mStreamingBuffer += textChunk;
    if (mActivityThinkingLabel && mActivityThinkingLabel->isVisible()) {
        mActivityThinkingLabel->setVisible(false);
    }
    const QString typingPhase = tr("Печатает ответ...");
    if (mBusyPhase != typingPhase) {
        setBusyPhase(typingPhase);
    }
    scheduleStreamingPreviewRender();
}

void AiChatSessionPane::onLlmStreamReasoningDelta(const QString &reasoningChunk)
{
    if (!mBusy || reasoningChunk.isEmpty()) return;
    const bool firstReasoningChunk = mStreamingReasoningBuffer.isEmpty();
    mStreamingReasoningBuffer += reasoningChunk;
    // Live-streaming thought tail is rendered in fixed 1-line mActivityThinkingLabel via 120ms spinner timer -> ZERO chat jumping!
    mBusyPhase = tr("💭 Размышляет… (%1 симв.)").arg(mStreamingReasoningBuffer.size());
    if (firstReasoningChunk) {
        onSpinnerTick();
    }

    // Real-time pure-C++ reasoning loop Watchdog (catches DeepSeek R1/Flash CoT loops early before burning 150k chars!)
    if (!mCoreRunnerOwnsLiveClient &&
        mStreamingBuffer.trimmed().isEmpty() &&
        mStreamingReasoningBuffer.size() >= 2400 &&
        (mStreamingReasoningBuffer.size() - mLastLoopCheckChars) >= 800) {
        mLastLoopCheckChars = mStreamingReasoningBuffer.size();
        const auto loopInfo = AiContextCompactor::detectReasoningLoop(mStreamingReasoningBuffer);
        if (loopInfo.loopDetected) {
            handleReasoningLoopAbort(loopInfo.reason, loopInfo.isHardCapOnly);
        }
    }
}

void AiChatSessionPane::onLlmStreamToolCallStarted(const QString &toolName)
{
    if (!mBusy || toolName.isEmpty()) return;
    setBusyPhase(tr("Подготовка: %1...").arg(friendlyToolName(toolName)));
}

void AiChatSessionPane::flushStreamingPreview()
{
    if (!mChatView || !mBusy || (mStreamingBuffer.isEmpty() && mStreamingReasoningBuffer.isEmpty())) return;

    // Phase 1: Pure Chain-of-Thought reasoning (or leading whitespace) before any real answer text arrives —
    // live streaming tail is shown smoothly in fixed-height mActivityThinkingLabel below mChatView,
    // keeping mChatView 100% motionless with zero vertical bouncing!
    // NOTE: Check BEFORE beginEditBlock() so we never leave an unclosed edit block on QTextDocument!
    if (mStreamingBuffer.trimmed().isEmpty()) {
        return;
    }

    const int totalChars = mStreamingBuffer.size() + mStreamingReasoningBuffer.size();
    if (totalChars == mLastStreamRenderedChars && mStreamBlockAnchorPos >= 0) {
        return;
    }
    mLastStreamRenderedChars = totalChars;

    const bool dark = isDarkTheme();
    QTextDocument *doc = mChatView->document();
    QScrollBar *sb = mChatView->verticalScrollBar();
    const bool stickToBottom = !sb || (sb->maximum() - sb->value()) <= 48;
    const int savedScrollVal = sb ? sb->value() : 0;

    auto insertCleanBlock = [](QTextCursor &cur) {
        QTextBlockFormat cleanBf;
        cleanBf.setAlignment(Qt::AlignLeft);
        cleanBf.setLeftMargin(0);
        cleanBf.setRightMargin(0);
        cleanBf.setIndent(0);
        cleanBf.setTextIndent(0);
        cur.insertBlock(cleanBf, QTextCharFormat());
        if (QTextList *lst = cur.currentList()) {
            lst->remove(cur.block());
        }
    };

    // Phase 2: Answer streaming — commit the real Thinking block ONCE (with clickable "развернуть полностью"),
    // initialize the ИИ-Инженер header ONCE, commit completed top-level Markdown blocks ONCE,
    // and smoothly stream the active tail WITHOUT any jumping green rectangle cursor!
    if (!mStreamBodyStarted) {
        if (!mStreamingReasoningBuffer.trimmed().isEmpty() && !mStreamThinkingCommitted) {
            AiTranscriptEntry te;
            te.kind = AiTranscriptEntry::Kind::Thinking;
            te.rawText = mCurrentRequestMasked
                ? mDlpVault.unmaskText(mStreamingReasoningBuffer.trimmed())
                : mStreamingReasoningBuffer.trimmed();
            te.thinkingIndex = mTranscript.size();
            mTranscript.append(te);
            mStreamThinkingCommitted = true;
            mStreamThinkingEntryIdx = te.thinkingIndex;
            appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
                te, mToolLogs, dark, &mCapturedTables, &mCapturedCodeBlocks));
        }
    }

    QTextCursor cur = doc->rootFrame()->lastCursorPosition();
    cur.beginEditBlock();
    int sanitizeFromBlock = cur.blockNumber();

    if (!mStreamBodyStarted) {
        if (mStreamBlockAnchorPos < 0) {
            cur = doc->rootFrame()->lastCursorPosition();
            mStreamBlockAnchorPos = cur.position();
        } else {
            const int maxPos = qMax(0, doc->characterCount() - 1);
            cur.setPosition(qMin(mStreamBlockAnchorPos, maxPos));
            cur.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
            cur.removeSelectedText();
        }
        if (mStreamBlockAnchorPos > 0) {
            insertCleanBlock(cur);
        } else {
            QTextBlockFormat cleanBf;
            cleanBf.setAlignment(Qt::AlignLeft);
            cur.setBlockFormat(cleanBf);
            cur.setCharFormat(QTextCharFormat());
        }
        sanitizeFromBlock = cur.blockNumber();
        cur.insertHtml(AiTranscriptRenderer::renderStreamingHeaderHtml(tr("ИИ-Инженер"), dark, QString()));
        cur = doc->rootFrame()->lastCursorPosition();
        mStreamBodyTailAnchorPos = cur.position();
        mStreamCommittedOffset = 0;
        mStreamBodyStarted = true;
    } else if (mStreamBodyTailAnchorPos >= 0) {
        const int maxPos = qMax(0, doc->characterCount() - 1);
        cur.setPosition(qMin(mStreamBodyTailAnchorPos, maxPos));
        cur.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
        cur.removeSelectedText();
        sanitizeFromBlock = cur.blockNumber();
    }

    // Commit any newly finalized paragraphs / tables / lists / code blocks once so they are never re-parsed again
    const int nextCommitEnd = AiTranscriptRenderer::findSafeMarkdownCommitEnd(mStreamingBuffer, mStreamCommittedOffset);
    if (nextCommitEnd > mStreamCommittedOffset) {
        QString commitChunk = mStreamingBuffer.mid(mStreamCommittedOffset, nextCommitEnd - mStreamCommittedOffset);
        while (commitChunk.endsWith(QChar('\n')) || commitChunk.endsWith(QChar('\r'))) {
            commitChunk.chop(1);
        }
        if (mCurrentRequestMasked) {
            commitChunk = mDlpVault.unmaskText(commitChunk);
        }
        if (!commitChunk.trimmed().isEmpty()) {
            insertCleanBlock(cur);
            cur.insertHtml(AiTranscriptRenderer::renderStreamingChunkHtml(commitChunk, dark, false));
            cur = doc->rootFrame()->lastCursorPosition();
        }
        mStreamCommittedOffset = nextCommitEnd;
        mStreamBodyTailAnchorPos = cur.position();
    }

    // Render ONLY the active non-empty tail cleanly (no stray green cursor rectangle!)
    QString liveTail = mStreamingBuffer.mid(mStreamCommittedOffset);
    if (mCurrentRequestMasked) {
        liveTail = mDlpVault.unmaskText(liveTail);
    }
    if (!liveTail.trimmed().isEmpty()) {
        insertCleanBlock(cur);
        cur.insertHtml(AiTranscriptRenderer::renderStreamingChunkHtml(liveTail, dark, false));
    }

    AiTranscriptRenderer::sanitizeDocumentBlocks(doc, sanitizeFromBlock);
    cur.endEditBlock();

    if (sb) {
        sb->setValue(stickToBottom ? sb->maximum() : savedScrollVal);
    }
}

void AiChatSessionPane::onLlmChatFinished(const AiLlmResponse &response)
{
    if (mCoreRunnerOwnsLiveClient) {
        return;
    }
    if (!mBusy) {
        return;
    }
    if (mStreamRenderTimer) mStreamRenderTimer->stop();
    QScrollBar *sb = mChatView ? mChatView->verticalScrollBar() : nullptr;
    const bool stickToBottom = !sb || (sb->maximum() - sb->value()) <= 48;
    const int savedScrollVal = sb ? sb->value() : 0;

    const bool hadCommittedThinking = mStreamThinkingCommitted;
    const int committedThinkingIdx = mStreamThinkingEntryIdx;
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;

    mStreamingBuffer.clear();
    mStreamingReasoningBuffer.clear();
    removeStreamingPreviewTail();

    // Accumulate token / cache / cost telemetry (normalizing cumulative Codex CLI thread usage)
    const bool isResumedCliTurn = mCliPendingStateful && mCliPendingResume && !response.cliUsedResumeFallback;
    const AiTokenUsage effectiveUsage = AiCliSubscriptionBackend::normalizeTurnUsage(
        currentProfile().provider,
        isResumedCliTurn,
        response.usage,
        mCliSessionCumulativePromptTokens,
        mCliSessionCumulativeCachedTokens,
        mLastPromptTokens);
    if (effectiveUsage.promptTokens > 0 || effectiveUsage.completionTokens > 0) {
        if (effectiveUsage.promptTokens > 0) {
            mLastPromptTokens = effectiveUsage.promptTokens;
            mMsgCountAtLastPrompt = mMessages.size();
        }
        mSessionPromptTokens += effectiveUsage.promptTokens;
        mSessionCompletionTokens += effectiveUsage.completionTokens;
        mSessionCachedTokens += effectiveUsage.cachedTokens;
        if (effectiveUsage.costUsd >= 0.0) {
            mSessionCostUsd += effectiveUsage.costUsd;
            mHasCostInfo = true;
        }
        const AiProviderProfile curProf = currentProfile();
        QJsonArray pidArr;
        for (int pid : collectInvolvedProjectIds()) {
            if (pid > 0) pidArr.append(pid);
        }
        AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
            {QStringLiteral("event_type"), QStringLiteral("llm_usage")},
            {QStringLiteral("purpose"), QStringLiteral("chat_usage")},
            {QStringLiteral("decision_code"), QStringLiteral("response_completed")},
            {QStringLiteral("tier"), AiPrivacyShield::tierCode(AiPrivacyShield::classifyProviderTier(curProf))},
            {QStringLiteral("provider"), curProf.id},
            {QStringLiteral("host"), QUrl::fromUserInput(curProf.baseUrl.trimmed()).host()},
            {QStringLiteral("model"), curProf.model},
            {QStringLiteral("project_ids"), pidArr},
            {QStringLiteral("prompt_tokens"), effectiveUsage.promptTokens},
            {QStringLiteral("completion_tokens"), effectiveUsage.completionTokens},
            {QStringLiteral("blocked"), false}
        });
    }

    if (!response.ok) {
        // QUOTA01: a failed turn invalidates the remote CLI session; the next request cold-starts.
        resetCliSessionState();
        const QString errLow = response.error.toLower();
        const bool likelyVisionUnsupported = mLastRequestHadImages && (
            errLow.contains("image") ||
            errLow.contains("vision") ||
            errLow.contains("multimodal") ||
            errLow.contains("content must be a string") ||
            errLow.contains("expected a string") ||
            errLow.contains("unsupported content"));
        if (likelyVisionUnsupported && stripVisionImagesFromHistory(false)) {
            mLastRequestHadImages = false;
            appendSystemNote(tr("Текущая модель не поддерживает просмотр изображений (Vision) — повторяю запрос по тексту Windows OCR..."));
            sendChatCompletionRequest();
            return;
        }
        // Automatic fallback if a Russian/Chinese/corporate model rejects the reasoning depth parameter
        if (!mReasoningFallbackPending &&
            mReasoningEffort != AiReasoningEffort::Auto &&
            AiLlmClient::isUnsupportedReasoningError(response.error)) {
            mReasoningFallbackPending = true;
            appendSystemNote(tr("ℹ️ Текущая модель/сервер не поддерживает настройку глубины рассуждений («%1») — повторяю запрос в режиме «Авто»…")
                                 .arg(AiLlmClient::reasoningEffortLabel(mReasoningEffort).toHtmlEscaped()));
            sendChatCompletionRequest();
            return;
        }
        // Automatic recovery on context_length_exceeded: trigger Tier 2 semantic compaction and retry once!
        if (!mOverflowRetryPending &&
            AiContextCompactor::isContextOverflowError(response.error) &&
            AiContextCompactor::findSafeSplitIndex(mMessages, 6) > 2) {
            mOverflowRetryPending = true;
            AiContextCompactor::applyTier1SurgicalPrune(mMessages, 8);
            appendSystemNote(tr("Модель сообщила о переполнении окна контекста — автоматически выполняю умное сжатие с сохранением всех ID и фактов и повторяю запрос..."));
            startSemanticCompaction(/*resumeChatAfter=*/true, /*userInitiated=*/false);
            return;
        }
        mPausedOnError = true;
        setBusy(false);
        if (mAgentTelemetryBar) {
            mAgentTelemetryBar->updateRunnerState(tr("Ошибка"), false);
        }
        refreshContextBudgetIndicator();
        appendSystemNote(tr("Ошибка LLM: %1<br><a href=\"vproject-ai://retry-last\"><b>▶ Повторить / продолжить</b></a>")
                             .arg(response.error.toHtmlEscaped().replace("\n", "<br>")), true);
        saveCurrentSession();
        return;
    }

    const AiLlmResponse cleanResp = unmaskResponseIfNeeded(response, mCurrentRequestMasked);
    {
        bool hasMalformedToolCall = false;
        for (const AiToolCall &tc : cleanResp.toolCalls) {
            if (tc.argumentsParseFailed) {
                hasMalformedToolCall = true;
                break;
            }
        }
        const bool isEmptyDegenerate = cleanResp.toolCalls.isEmpty() &&
                                       cleanResp.content.trimmed().isEmpty() &&
                                       mTurnFinalFiles.isEmpty() &&
                                       mTurnFinalImages.isEmpty();
        const bool safeToRetryCleanly = !mCliPendingStateful &&
                                        !AiCliSubscriptionBackend::isCliProvider(currentProfile().provider);
        if ((hasMalformedToolCall || isEmptyDegenerate) &&
            safeToRetryCleanly &&
            mTransientDegenerateRetryCount < 2) {
            ++mTransientDegenerateRetryCount;
            const QString kindLabel = hasMalformedToolCall
                ? tr("невалидный JSON аргументов инструмента")
                : tr("пустой ответ");
            appendSystemNote(tr("↻ Модель вернула %1 — автоматически повторяю запрос (%2/2)…")
                                 .arg(kindLabel).arg(mTransientDegenerateRetryCount));
            QTimer::singleShot(400 * mTransientDegenerateRetryCount, this, &AiChatSessionPane::sendChatCompletionRequest);
            return;
        }
        mTransientDegenerateRetryCount = 0;
    }
    QJsonObject assistantMsgForHistory = cleanResp.rawAssistantMessage;
    // AiLlmClient::buildOpenAiChatBody universally preserves _turn_reasoning as reasoning_content
    // during active tool-call turns on OpenAI-compatible gateways/models and strips it from older turns.
    if (!cleanResp.toolCalls.isEmpty() && !cleanResp.reasoning.trimmed().isEmpty()) {
        assistantMsgForHistory.insert("_turn_reasoning", cleanResp.reasoning.trimmed());
    }
    mMessages.append(assistantMsgForHistory);

    // QUOTA01: commit the stateful CLI session mirror. The assistant reply is already part of the
    // remote session (and skipped in the next delta), so "last synced" points just past it.
    if (mCliPendingStateful) {
        if (!response.cliSessionId.trimmed().isEmpty()) {
            mCliSessionId = response.cliSessionId.trimmed();
        } else if (mCliPendingResume && !response.cliUsedResumeFallback) {
            // Remote CLI did not echo the id: keep the known session id for the next resume.
        } else {
            mCliSessionId.clear();
        }
        if (mCliSessionId.isEmpty()) {
            mCliSessionProfileFingerprint.clear();
            mCliSessionSyncedToolHashes.clear();
            mCliSessionLastSyncedMessageCount = 0;
            mCliSessionHashPrefixCount = 0;
            mCliSessionPrefixHash.clear();
            mCliSessionCumulativePromptTokens = 0;
            mCliSessionCumulativeCachedTokens = 0;
        } else {
            mCliSessionProfileFingerprint = mCliPendingProfileFingerprint;
            mCliSessionSyncedToolHashes = mCliPendingSyncedToolHashes;
            mCliSessionLastSyncedMessageCount = qMin(mCliPendingMessageCount + 1, mMessages.size());
            mCliSessionHashPrefixCount = qMin(mCliPendingMessageCount, mMessages.size());
            mCliSessionPrefixHash = mCliPendingPrefixHash;
        }
        mCliPendingStateful = false;
        mCliPendingResume = false;
        mCliPendingMessageCount = 0;
        mCliPendingProfileFingerprint.clear();
        mCliPendingSyncedToolHashes.clear();
        mCliPendingPrefixHash.clear();
    }

    // Show model chain-of-thought / reasoning block (if already committed live at start of answer stream,
    // keep it seamlessly in place and only refresh its full text without flickering or duplicating!)
    bool appendedAnyEntry = false;
    const bool dark = isDarkTheme();
    if (!cleanResp.reasoning.trimmed().isEmpty()) {
        if (hadCommittedThinking &&
            committedThinkingIdx >= 0 &&
            committedThinkingIdx < mTranscript.size() &&
            mTranscript[committedThinkingIdx].kind == AiTranscriptEntry::Kind::Thinking) {
            mTranscript[committedThinkingIdx].rawText = cleanResp.reasoning.trimmed();
        } else {
            AiTranscriptEntry te;
            te.kind = AiTranscriptEntry::Kind::Thinking;
            te.rawText = cleanResp.reasoning.trimmed();
            te.thinkingIndex = mTranscript.size();
            mTranscript.append(te);
            appendedAnyEntry = true;
            appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(te, mToolLogs, dark, &mCapturedTables, &mCapturedCodeBlocks));
        }
    }

    bool dummySuggestMulti = false;
    const bool shouldAutoNudgePrematureDrop =
        cleanResp.toolCalls.isEmpty() &&
        mService != nullptr &&
        mAgentStepCount > 0 &&
        !mTurnPausedForUserChoice &&
        mConsecutiveAutoNudgeCount == 0 &&
        mTurnAutoNudgeCount < 2 &&
        (mMaxAgentSteps == 0 || mAgentStepCount < mMaxAgentSteps) &&
        extractQuickChoices(cleanResp.content, &dummySuggestMulti).isEmpty() &&
        AiLlmClient::looksLikePrematureToolDrop(cleanResp.content);

        const bool isFinalAnswer = (cleanResp.toolCalls.isEmpty() && !shouldAutoNudgePrematureDrop) || !mService;
    if (!cleanResp.content.isEmpty() || (isFinalAnswer && (!mTurnFinalImages.isEmpty() || !mTurnFinalFiles.isEmpty()))) {
        AiTranscriptEntry e;
        e.kind = AiTranscriptEntry::Kind::Message;
        e.roleTitle = tr("ИИ-Инженер");
        e.rawText = cleanResp.content;
        e.isUser = false;
        bool needsRerender = false;
        bool addedFiles = false;
        if (isFinalAnswer) {
            e.images = mTurnFinalImages;
            e.files = mTurnFinalFiles;
            mTurnFinalImages.clear();
            mTurnFinalFiles.clear();
            if (!e.files.isEmpty()) {
                addedFiles = true;
                needsRerender = applyDeliverableVersioningAcrossTurns(e.files);
                notifySessionFilesChanged();
            }
        }
        const int entryIdx = mTranscript.size();
        mTranscript.append(e);
        appendedAnyEntry = true;
        if (needsRerender) {
            rerenderTranscript();
        } else {
            appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(e, mToolLogs, dark, &mCapturedTables, &mCapturedCodeBlocks, entryIdx));
        }
        if (addedFiles) {
            updateDeliverablesBar();
        }
    }
    if (appendedAnyEntry && sb) {
        sb->setValue(stickToBottom ? sb->maximum() : savedScrollVal);
    }

    if (cleanResp.toolCalls.isEmpty() || !mService) {
        if (shouldAutoNudgePrematureDrop) {
            ++mConsecutiveAutoNudgeCount;
            ++mTurnAutoNudgeCount;
            QJsonObject nudgeMsg;
            nudgeMsg.insert(QStringLiteral("role"), QStringLiteral("user"));
            nudgeMsg.insert(QStringLiteral("content"),
                            QStringLiteral("Вы объявили действие текстом, но не вызвали инструмент. "
                                           "Продолжайте выполнение и вызовите нужный инструмент (tool call) сейчас."));
            mMessages.append(nudgeMsg);
            appendSystemNote(tr("ℹ️ Модель объявила действие без вызова инструмента — автоматически продолжаю выполнение…"));
            sendChatCompletionRequest();
            return;
        }
        QString deliveryReason;
        mTurnVerificationLedger.refreshStaleness();
        mLastDeliveryStatus = AiTargetVerificationLedger::classifyDeliveryStatus(
            mTurnVerificationLedger,
            !cleanResp.content.trimmed().isEmpty(),
            mTurnPausedForUserChoice,
            !mStagedActions.isEmpty(),
            mTurnHadMutationAttempt,
            false,
            &deliveryReason);
        mLastDeliveryReason = deliveryReason;
        if (mLastDeliveryStatus == AiRunDeliveryStatus::Error) {
            QStringList details;
            for (const auto &fr : mTurnVerificationLedger.failedRecords()) {
                details << QStringLiteral("%1 (%2)").arg(QFileInfo(fr.targetKey).fileName(), fr.outcome.status);
            }
            for (const auto &sr : mTurnVerificationLedger.staleRecords()) {
                details << QStringLiteral("%1 (устарел: %2)").arg(QFileInfo(sr.targetKey).fileName(), sr.staleReason);
            }
            if (details.isEmpty() && cleanResp.content.trimmed().isEmpty()) {
                appendSystemNote(tr("⚠ Пустая выдача: модель завершила ход без текста и без подтверждённых результатов."), true);
            } else {
                appendSystemNote(tr("⚠ Итог помечен как ошибка (%1): %2")
                                     .arg(aiRunDeliveryStatusToString(mLastDeliveryStatus),
                                          details.join(QStringLiteral("; ")).toHtmlEscaped()), true);
            }
        } else if (mLastDeliveryStatus == AiRunDeliveryStatus::PartialResult) {
            QStringList details;
            for (const auto &fr : mTurnVerificationLedger.failedRecords()) {
                details << QStringLiteral("%1 (%2)").arg(QFileInfo(fr.targetKey).fileName(), fr.outcome.status);
            }
            for (const auto &sr : mTurnVerificationLedger.staleRecords()) {
                details << QStringLiteral("%1 (устарел)").arg(QFileInfo(sr.targetKey).fileName());
            }
            appendSystemNote(tr("⚠ Частичный результат: часть файлов подтверждена, но есть непроверенные или устаревшие цели: %1")
                                 .arg(details.join(QStringLiteral("; ")).toHtmlEscaped()), false);
        }
        setBusy(false);
        if (mAgentTelemetryBar) {
            QString runnerLabel = tr("Готов");
            if (mLastDeliveryStatus == AiRunDeliveryStatus::Error) runnerLabel = tr("Ошибка проверки");
            else if (mLastDeliveryStatus == AiRunDeliveryStatus::PartialResult) runnerLabel = tr("Частичный результат");
            else if (mLastDeliveryStatus == AiRunDeliveryStatus::Draft)
                runnerLabel = mTurnVerificationLedger.hasAnyUnverifiedDiskOutput()
                    ? tr("Черновик (без доменной проверки)")
                    : tr("Черновик");
            else if (mLastDeliveryStatus == AiRunDeliveryStatus::Waiting) runnerLabel = tr("Ожидание");
            else if (mLastDeliveryStatus == AiRunDeliveryStatus::VerifiedDelivery) runnerLabel = tr("Подтверждено");
            mAgentTelemetryBar->updateRunnerState(runnerLabel, false);
        }
        refreshContextBudgetIndicator();
        bool suggestMulti = false;
        const auto choices = extractQuickChoices(cleanResp.content, &suggestMulti);
        if (!choices.isEmpty()) {
            showQuickChoices(choices, QString(), suggestMulti);
        }
        saveCurrentSession();
        maybeTriggerBackgroundKnowledgeUpdate(cleanResp.content);
        return;
    }

    mConsecutiveAutoNudgeCount = 0;
    mPendingToolCalls = cleanResp.toolCalls;
    mPendingToolIndex = 0;
    mBatchFileReadsExecuted = 0;
    mBatchBulkGuardNotified = false;
    mTurnPendingVisionImages = QJsonArray();
    mTurnPausedForUserChoice = false;
    mTurnChoiceToolFailed = false;
    mTurnChoiceHandled = false;
    mTurnChoiceQuestion.clear();
    mTurnStructuredChoices.clear();
    mTurnChoiceAllowMultiple = false;
    mTurnAssistantContent = cleanResp.content;

    ++mAgentStepCount;
    if (mMaxAgentSteps > 0 && mAgentStepCount > mMaxAgentSteps) {
        mPausedAtStepLimit = true;
        // Keep intermediate drafts/test files out of "Итоговый результат" and hide Plan Review while paused.
        setBusy(false);
        appendSystemNote(
            tr("Пауза: выполнено %1 последовательных обращений ИИ к инструментам (защита от зацикливания; лимит меняется в ⚙ Настройки). "
               "<a href=\"vproject-ai://continue-agent\"><b>▶ Продолжить выполнение (+%1)</b></a>")
                .arg(mMaxAgentSteps));
        saveCurrentSession();
        return;
    }

    runNextPendingToolCall();
}

void AiChatSessionPane::runNextPendingToolCall()
{
    if (!mBusy || !mService) {
        return;
    }
    if (mPendingToolIndex >= mPendingToolCalls.size()) {
        finishToolCallBatch();
        return;
    }

    const AiToolCall tc = mPendingToolCalls[mPendingToolIndex++];
    {
        const QString prePath = AiEditSelfVerificationGate::extractTargetPathForTool(
            tc.name, tc.id, tc.arguments, QJsonObject{});
        if (prePath.contains(QLatin1Char('/')) || prePath.contains(QLatin1Char('\\')) ||
            (prePath.size() >= 3 && prePath[1] == QLatin1Char(':'))) {
            const QString sha = AiEditSelfVerificationGate::computeFileSha256Hex(prePath);
            if (!sha.isEmpty()) {
                mTurnPreToolTargetSha.insert(tc.id, sha);
            }
        }
    }

    // If model emitted malformed/truncated JSON arguments, report explicitly instead of silently executing `{}`
    if (tc.argumentsParseFailed) {
        QString errMsg = tr("Ошибка формата вызова инструмента «%1»: аргументы содержат невалидный или обрезанный JSON "
                            "(вероятно, превышен лимит вывода модели или синтаксическая ошибка). "
                            "Повтори вызов с корректным компактным JSON; при большом объёме правок разбей их на несколько небольших вызовов.")
                             .arg(tc.name);
        if (!tc.rawArgumentsSnippet.isEmpty()) {
            errMsg += tr(" Фрагмент: %1").arg(tc.rawArgumentsSnippet.left(140));
        }
        finishSingleToolCall(tc, QJsonObject{
            {"ok", false},
            {"invalid_json_arguments", true},
            {"error", errMsg}
        }, false, false);
        return;
    }

    // Prevent duplicate/spam ask_user_options calls within a single assistant turn
    if (tc.name == "ask_user_options" && mTurnChoiceHandled) {
        mMessages.append(QJsonObject{
            {"role", "tool"},
            {"tool_call_id", tc.id},
            {"name", tc.name},
            {"content", "{\"ok\":true,\"result\":{\"skipped\":true,\"note\":\"Duplicate ask_user_options in same turn ignored.\"}}"}
        });
        QTimer::singleShot(0, this, &AiChatSessionPane::runNextPendingToolCall);
        return;
    }

    // Repeated identical tool-call / no-op / error Loop Breaker (soft warning at repeat #2, hard stop at #3!)
    mPendingLoopWarnHint.clear();
    const QJsonObject normalizedForGuard = AiAgentService::normalizeToolArguments(tc.name, tc.arguments);
    const AiLoopGuardDecision loopDec = mLoopGuard.checkBeforeExecute(tc.name, normalizedForGuard);
    if (loopDec.action == AiLoopGuardAction::BlockLoop) {
        ++mConsecutiveLoopBlocks;
        const bool hardTrip = (mConsecutiveLoopBlocks >= 3);
        if (hardTrip) {
            mTurnToolLoopTripped = true;
            mTurnToolLoopReason = loopDec.hint;
        }
        finishSingleToolCall(tc, QJsonObject{
            {"ok", false},
            {"blocked_by_loop_guard", true},
            {"soft_redirect", !hardTrip},
            {"loop_breaker_tripped", hardTrip},
            {"error", loopDec.hint}
        }, false, false);
        return;
    }
    if (loopDec.action == AiLoopGuardAction::WarnRepeat) {
        mPendingLoopWarnHint = loopDec.hint;
        if (!mTurnLoopAdvisoryReminders.contains(loopDec.hint)) {
            mTurnLoopAdvisoryReminders.append(loopDec.hint);
        }
    }

    const QString preTarget = formatToolTarget(tc.name, tc.arguments);
    const QString batchProg = mPendingToolCalls.size() > 1
        ? QStringLiteral(" (%1/%2)").arg(mPendingToolIndex).arg(mPendingToolCalls.size())
        : QString();
    setBusyPhase(preTarget.isEmpty()
                     ? tr("Выполняется%1: %2").arg(batchProg, friendlyToolName(tc.name))
                     : tr("Выполняется%1: %2 — %3").arg(batchProg, friendlyToolName(tc.name), preTarget));
    if (mAgentTelemetryBar) {
        mAgentTelemetryBar->updateRunnerState(tr("Выполнение"), false);
    }

    AiToolExecutionContext chatCtx = AiToolExecutionContext::makeInteractiveChat(
        static_cast<int>(mExecutionMode),
        mAttachedLocalFolders,
        mPrivacyConfig.allowedPolicy != AiAllowedCloudPolicy::LocalOnly);
    chatCtx.sessionSpillDir = QDir(QDir::tempPath()).filePath(
        QStringLiteral("aicore_spills/%1").arg(mCurrentSessionId.isEmpty() ? QStringLiteral("default") : mCurrentSessionId));
    QJsonObject effectiveCallArgs = tc.arguments;
    if (mExecutionMode != AiExecutionMode::PlanStaging && !mAttachedLocalFolders.isEmpty()) {
        QString relPathErr;
        if (!resolveRelativeAttachedOutputArgs(effectiveCallArgs, mAttachedLocalFolders, &relPathErr)) {
            finishSingleToolCall(tc, QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), relPathErr}}, false, false);
            return;
        }
    }
    const AiToolAccessDecision accessDec = mService->evaluateToolAccess(tc.name, effectiveCallArgs, chatCtx);
    if (!accessDec.allowed) {
        finishSingleToolCall(tc, AiToolAccessPolicy::makeDeniedResponse(accessDec), false, false);
        return;
    }

    const bool readOnly = accessDec.isEffectivelyReadOnly();
    const bool isAutoBgKb = (tc.name == "update_project_knowledge" && mAutoUpdateProjectKnowledge);
    const bool heavy = AiAgentService::isHeavyBackgroundTool(tc.name);

    // DLP guard on external web tools (blocks placeholders, confidential projects, LocalOnly, and sensitive query leaks)
    if (AiPrivacyShield::isExternalWebTool(tc.name)) {
        const QList<int> projIds = collectInvolvedProjectIds();
        const AiWebSearchConfig webCfg = AiWebTools::config();
        const bool isLocalSearx =
            (tc.name != QLatin1String("fetch_web_page")) &&
            webCfg.provider == QLatin1String("searxng") &&
            !webCfg.customEndpoint.trimmed().isEmpty() &&
            (AiPrivacyShield::classifyEndpointUrl(webCfg.customEndpoint.trimmed()) == AiProviderTrustTier::Local);
        const AiDlpEntityCatalog liveCat = AiHostRegistry::host()->buildDlpEntityCatalog(projIds, mPrivacyConfig);
        const AiOutboundCheckResult webCheck = AiPrivacyShield::checkWebToolAllowed(
            tc.name, tc.arguments, projIds, mPrivacyConfig, &liveCat, isLocalSearx);
        if (!webCheck.allowed) {
            AiProviderProfile webProf;
            webProf.id = QStringLiteral("web_tools:") + webCfg.provider;
            webProf.displayName = QStringLiteral("WebTools (%1)").arg(tc.name);
            webProf.provider = AiProviderType::CustomOpenAi;
            webProf.baseUrl = isLocalSearx ? webCfg.customEndpoint : QStringLiteral("https://web-search.external/");
            webProf.model = tc.name;
            AiPrivacyShield::appendOutboundAuditEntry(
                QStringLiteral("web_tool"), webProf, projIds, 1, 0,
                AiOutboundTransformStats{}, false, true, webCheck.blockReason);
            finishSingleToolCall(tc, QJsonObject{{"ok", false}, {"error", webCheck.blockReason}}, false, false);
            return;
        }
    }

    // Pre-execution confidential-project guard: stop early if an external LLM targets a confidential project
    {
        QList<int> targetPids = AiPrivacyShield::extractProjectIdsFromJson(tc.arguments);
        for (int pid : AiHostRegistry::host()->resolveProjectIdsFromDocuments(AiPrivacyShield::extractPlotIdsFromJson(tc.arguments))) {
            if (pid > 0 && !targetPids.contains(pid)) targetPids.append(pid);
        }
        if (!targetPids.isEmpty()) {
            const AiOutboundCheckResult confCheck = AiPrivacyShield::checkOutboundAllowed(
                currentProfile(), targetPids, mPrivacyConfig, false);
            if (!confCheck.allowed) {
                AiPrivacyShield::appendOutboundAuditEntry(
                    QStringLiteral("tool_precheck"), currentProfile(), targetPids, 1, 0,
                    AiOutboundTransformStats{}, false, true, confCheck.blockReason);
                finishSingleToolCall(tc, QJsonObject{{"ok", false}, {"error", confCheck.blockReason}}, false, false);
                return;
            }
        }
    }

    // Session cache for expensive document-reading tools: prevents redundant downloads/parsing when the model repeats an identical read
    static const QSet<QString> kCacheableReadTools = {
        QStringLiteral("read_document_content"),
        QStringLiteral("get_plot_details"),
        QStringLiteral("inspect_dwg"),
        QStringLiteral("audit_dwg"),
        QStringLiteral("inspect_pdf_booklet"),
        QStringLiteral("inspect_word_structure"),
        QStringLiteral("audit_normative_references")
    };
    if (kCacheableReadTools.contains(tc.name)) {
        const QString cacheKey = tc.name + QStringLiteral("|") +
                                 QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact));
        auto cit = mReadToolCache.constFind(cacheKey);
        if (cit != mReadToolCache.cend()) {
            QJsonObject cached = cit.value();
            if (cached.value("result").isObject()) {
                QJsonObject rObj = cached.value("result").toObject();
                rObj.insert("from_session_cache", true);
                rObj.insert("cache_note", QStringLiteral(
                    "Этот фрагмент/документ уже был прочитан ранее в данной сессии и возвращён из кэша без повторного скачивания. "
                    "Используй эти данные и не перечитывай тот же фрагмент повторно."));
                cached.insert("result", rObj);
            }
            finishSingleToolCall(tc, cached, false, false);
            return;
        }
    }

    // Guard against runaway bulk file downloads (e.g. model blindly downloading 15-30 files in one shot)
    static const QSet<QString> kHeavyFileDownloadTools = {
        QStringLiteral("read_document_content"),
        QStringLiteral("inspect_document_images"),
        QStringLiteral("inspect_dwg"),
        QStringLiteral("audit_dwg"),
        QStringLiteral("render_dwg_preview"),
        QStringLiteral("export_plot_file"),
        QStringLiteral("inspect_pdf_booklet"),
        QStringLiteral("inspect_word_structure"),
        QStringLiteral("audit_normative_references")
    };
    if (kHeavyFileDownloadTools.contains(tc.name)) {
        const QString localFilePathArg = tc.arguments.value(QStringLiteral("file_path")).toString().trimmed();
        const bool isLocalFileRead =
            tc.arguments.value(QStringLiteral("plot_id")).toInt(0) <= 0 &&
            !localFilePathArg.isEmpty() &&
            ((!mAttachedLocalFolders.isEmpty() &&
              AiAgentService::isPathInsideAllowedFolders(localFilePathArg, mAttachedLocalFolders)) ||
             AiAgentService::isPathInsideAllowedFolders(
                 localFilePathArg,
                 QStringList{AiCadOfficeEngine::defaultTempDir(), QDir::tempPath()}) ||
             QFileInfo::exists(localFilePathArg));
        const int kMaxFileReadsPerStep = isLocalFileRead ? 12 : 5;
        const int kMaxFileReadsPerTurn = isLocalFileRead ? 80 : 12;
        if (mBatchFileReadsExecuted >= kMaxFileReadsPerStep || mTurnFileReadsExecuted >= kMaxFileReadsPerTurn) {
            if (!mBatchBulkGuardNotified) {
                mBatchBulkGuardNotified = true;
                appendSystemNote(isLocalFileRead
                                     ? tr("🛡 Ограничение частоты локального чтения: остановлено чтение лишних файлов "
                                          "(лимит: %1 за шаг / %2 за запрос). Модели рекомендовано сузить перечень.")
                                           .arg(kMaxFileReadsPerStep)
                                           .arg(kMaxFileReadsPerTurn)
                                     : tr("🛡 Защита от массового скачивания: остановлено чтение лишних файлов "
                                          "(лимит: %1 за шаг / %2 за запрос). Модели рекомендовано сузить список или спросить вас.")
                                           .arg(kMaxFileReadsPerStep)
                                           .arg(kMaxFileReadsPerTurn));
            }
            const QJsonObject blocked{
                {"ok", false},
                {"error", isLocalFileRead
                    ? QStringLiteral(
                        "Сработало ограничение частоты локального чтения/рендера файлов (лимит: %1 за один шаг, %2 за один запрос пользователя). "
                        "Используй пакетные инструменты (например, build_project_package_from_twin, extract_dwg_data или точечный render_dwg_region) "
                        "и не перечитывай один и тот же локальный файл многократно.")
                        .arg(kMaxFileReadsPerStep).arg(kMaxFileReadsPerTurn)
                    : QStringLiteral(
                        "Сработала защита от массового скачивания файлов (лимит: %1 файлов за один шаг, %2 за один запрос пользователя). "
                        "НЕ скачивай десятки файлов вслепую! Сначала отфильтруй нужные документы по шифрам/названиям (list_plots), "
                        "используй полнотекстовый поиск (search_archive_content), либо кратко покажи инженеру список найденных файлов "
                        "с указанием проектов и уточни через ask_user_options, какие именно документы нужно открыть.")
                        .arg(kMaxFileReadsPerStep).arg(kMaxFileReadsPerTurn)}
            };
            finishSingleToolCall(tc, blocked, false, false);
            return;
        }
        ++mBatchFileReadsExecuted;
        ++mTurnFileReadsExecuted;
    }

    if (readOnly || isAutoBgKb) {
        QJsonObject effectiveArgs = accessDec.normalizedArgs;
        if (mExecutionMode == AiExecutionMode::PlanStaging && !mAttachedLocalFolders.isEmpty()) {
            syncWorkspaceOverlayConfig();
            mWorkspaceOverlay.rewriteReadArgs(tc.name, effectiveArgs);
        }
        if (mExecutionMode == AiExecutionMode::PlanStaging &&
            (tc.name == QLatin1String("validate_project_twin") ||
             tc.name == QLatin1String("inspect_project_twin") ||
             tc.name == QLatin1String("check_project_sync") ||
             tc.name == QLatin1String("plan_project_team"))) {
            const QString activeTwinDraft = resolveActiveTwinDraftForArgs(effectiveArgs);
            if (!activeTwinDraft.isEmpty()) {
                effectiveArgs.insert(QStringLiteral("file_path"), activeTwinDraft);
                if (!effectiveArgs.contains(QStringLiteral("project_root")) && !mAttachedLocalFolders.isEmpty()) {
                    effectiveArgs.insert(QStringLiteral("project_root"), mAttachedLocalFolders.first());
                }
            }
        }
        if (tc.name == QStringLiteral("export_plot_file") ||
            tc.name == QStringLiteral("render_dwg_region") ||
            tc.name == QStringLiteral("render_dwg_preview")) {
            sanitizeDraftOutputPathsForSandbox(effectiveArgs);
        }
        if (heavy) {
            dispatchHeavyToolAsync(tc, effectiveArgs, chatCtx, false, false, isAutoBgKb);
            return;
        }
        if (AiAgentService::isAsyncDbReadTool(tc.name) && AiHostRegistry::host()->isHostReady()) {
            dispatchAsyncDbTool(tc, effectiveArgs, chatCtx, isAutoBgKb);
            return;
        }
        // Yield 1 event-loop turn so the updated busy phase & spinner paint before short GUI-thread tools run
        const quint64 token = ++mActiveToolRunToken;
        QPointer<AiChatSessionPane> guard(this);
        QTimer::singleShot(0, this, [guard, token, tc, effectiveArgs, chatCtx, isAutoBgKb]() {
            if (!guard || !guard->mBusy || token != guard->mActiveToolRunToken || !guard->mService) return;
            const QJsonObject toolResult = guard->mService->executeTool(tc.name, effectiveArgs, chatCtx);
            guard->finishSingleToolCall(tc, toolResult, false, isAutoBgKb);
        });
        return;
    }

    if (mExecutionMode == AiExecutionMode::PlanStaging) {
        AiToolExecutionContext draftCtx = chatCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        if (!mAttachedLocalFolders.isEmpty()) {
            syncWorkspaceOverlayConfig();
        }
        if (tc.name == QLatin1String("run_autocad_script")) {
            QJsonObject localArgs;
            QString resolvedTargetOut;
            QJsonObject prepErrEnv;
            if (!prepareAutocadScriptPlanArgs(accessDec.normalizedArgs, localArgs, resolvedTargetOut, prepErrEnv)) {
                finishSingleToolCall(tc, prepErrEnv, false, false);
                return;
            }
            if (!mAttachedLocalFolders.isEmpty()) {
                mWorkspaceOverlay.rewriteReadArgs(tc.name, localArgs);
            }
            dispatchHeavyToolAsync(tc, localArgs, draftCtx, true, false, false);
            return;
        }
        if (planModeFileEditorTools().contains(tc.name)) {
            QJsonObject localArgs = accessDec.normalizedArgs;
            stripAllDbUploadArgs(localArgs, /*keepInputProjectId=*/true);
            if (!mAttachedLocalFolders.isEmpty()) {
                mWorkspaceOverlay.rewriteReadArgs(tc.name, localArgs);
            }
            sanitizeDraftOutputPathsForSandbox(localArgs);
            dispatchHeavyToolAsync(tc, localArgs, draftCtx, true, false, false);
            return;
        }
        const bool isCad3dCap2 = (tc.name == QLatin1String("build_cad_3d") &&
                                  accessDec.normalizedArgs.value(QStringLiteral("mode")).toString().trimmed().compare(QLatin1String("capabilities"), Qt::CaseInsensitive) == 0);
        if (planModeHeavyFileGeneratorTools().contains(tc.name) && !isCad3dCap2) {
            QJsonObject localArgs = accessDec.normalizedArgs;
            const bool keepInputPid = (tc.name == QStringLiteral("assemble_expertise_booklet"));
            stripAllDbUploadArgs(localArgs, keepInputPid);
            if (!mAttachedLocalFolders.isEmpty()) {
                mWorkspaceOverlay.rewriteReadArgs(tc.name, localArgs);
            }
            if (tc.name == QLatin1String("build_dwg_from_twin") ||
                tc.name == QLatin1String("build_project_package_from_twin") ||
                tc.name == QLatin1String("project_2d_elevations_and_sections") ||
                tc.name == QLatin1String("build_ifc_from_twin")) {
                const QString activeTwinDraft = resolveActiveTwinDraftForArgs(localArgs);
                if (!activeTwinDraft.isEmpty()) {
                    if (tc.name == QLatin1String("build_project_package_from_twin") &&
                        localArgs.contains(QStringLiteral("twin_path"))) {
                        localArgs.insert(QStringLiteral("twin_path"), activeTwinDraft);
                    } else {
                        localArgs.insert(QStringLiteral("file_path"), activeTwinDraft);
                    }
                    if (!localArgs.contains(QStringLiteral("project_root")) && !mAttachedLocalFolders.isEmpty()) {
                        localArgs.insert(QStringLiteral("project_root"), mAttachedLocalFolders.first());
                    }
                }
            }
            sanitizeDraftOutputPathsForSandbox(localArgs);
            if (tc.name == QLatin1String("build_project_package_from_twin") ||
                tc.name == QLatin1String("render_ifc_views") ||
                tc.name == QLatin1String("build_cad_3d")) {
                const QString curOutDir = localArgs.value(QStringLiteral("output_dir")).toString().trimmed();
                bool insideAttached = false;
                if (!curOutDir.isEmpty()) {
                    const QString curCanon = QDir::cleanPath(QFileInfo(curOutDir).absoluteFilePath());
                    for (const QString &af : mAttachedLocalFolders) {
                        const QString afCanon = QDir::cleanPath(QFileInfo(af).absoluteFilePath());
                        if (curCanon.compare(afCanon, Qt::CaseInsensitive) == 0 ||
                            curCanon.startsWith(afCanon + QLatin1Char('/'), Qt::CaseInsensitive)) {
                            insideAttached = true;
                            break;
                        }
                    }
                }
                if (curOutDir.isEmpty() || insideAttached) {
                    const QString prefix = (tc.name == QLatin1String("render_ifc_views"))
                        ? QStringLiteral("ifc_views_%1")
                        : ((tc.name == QLatin1String("build_cad_3d"))
                               ? QStringLiteral("cad3d_%1")
                               : QStringLiteral("twin_pkg_%1"));
                    const QString tempPkgDir = QDir(AiCadOfficeEngine::defaultTempDir())
                        .filePath(prefix.arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));
                    QDir().mkpath(tempPkgDir);
                    localArgs.insert(QStringLiteral("output_dir"), QDir::toNativeSeparators(tempPkgDir));
                    if (tc.name == QLatin1String("build_project_package_from_twin")) {
                        localArgs.insert(QStringLiteral("project_root"), QDir::toNativeSeparators(tempPkgDir));
                    }
                }
            }
            dispatchHeavyToolAsync(tc, localArgs, draftCtx, false, true, false);
            return;
        }
        AiToolCall sanitizedTc = tc;
        sanitizedTc.arguments = accessDec.normalizedArgs;
        const QJsonObject toolResult = handleToolInPlanMode(sanitizedTc, draftCtx);
        const bool wasStaged = toolResult.value("result").toObject().value("staged_for_review").toBool(false);
        finishSingleToolCall(tc, toolResult, wasStaged, false);
        return;
    }

    if (mExecutionMode == AiExecutionMode::AskBeforeWrite) {
        const QString prettyArgs = QString::fromUtf8(QJsonDocument(accessDec.normalizedArgs).toJson(QJsonDocument::Indented));
        const auto ans = QMessageBox::question(
            this,
            tr("Подтверждение действия ИИ"),
            tr("ИИ-инженер запрашивает выполнение действия:\n\nОперация: %1\nОбъект: %2\nПараметры:\n%3\n\nВыполнить?")
                .arg(friendlyToolName(tc.name), preTarget.isEmpty() ? tr("—") : preTarget, prettyArgs),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (ans != QMessageBox::Yes) {
            finishSingleToolCall(tc, QJsonObject{{"ok", false}, {"error", "User declined this action."}}, false, false);
            return;
        }
        if (heavy) {
            dispatchHeavyToolAsync(tc, accessDec.normalizedArgs, chatCtx, false, false, false);
            return;
        }
        finishSingleToolCall(tc, mService->executeTool(tc.name, accessDec.normalizedArgs, chatCtx), false, false);
        return;
    }

    // Autonomous mode
    if (heavy) {
        dispatchHeavyToolAsync(tc, accessDec.normalizedArgs, chatCtx, false, false, false);
        return;
    }
    finishSingleToolCall(tc, mService->executeTool(tc.name, accessDec.normalizedArgs, chatCtx), false, false);
}

QString AiChatSessionPane::activeDwgDraftPathForPlot(int plotId) const
{
    if (plotId <= 0) return {};
    const QString tracked = mActiveDwgDraftByPlotId.value(plotId).trimmed();
    if (!tracked.isEmpty() && QFileInfo::exists(tracked)) {
        return tracked;
    }
    // Fallback: pick up any staged load_document_file DWG draft for this plot_id (e.g. after reloading a saved session)
    for (int i = mStagedActions.size() - 1; i >= 0; --i) {
        const auto &a = mStagedActions.at(i);
        if (a.toolName != QLatin1String("load_document_file")) continue;
        if (a.arguments.value(QStringLiteral("plot_id")).toInt(0) != plotId) continue;
        const QString p = a.arguments.value(QStringLiteral("file_path")).toString().trimmed();
        const QString ext = QFileInfo(p).suffix().toLower();
        if (!p.isEmpty() && (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) && QFileInfo::exists(p)) {
            return p;
        }
    }
    return {};
}

int AiChatSessionPane::findTrackedDraftPlotIdByPath(const QString &filePath) const
{
    const QString cleanTarget = filePath.trimmed().isEmpty()
        ? QString()
        : QDir::cleanPath(QFileInfo(filePath.trimmed()).absoluteFilePath()).toLower();
    if (cleanTarget.isEmpty()) return 0;

    for (auto it = mActiveDwgDraftByPlotId.constBegin(); it != mActiveDwgDraftByPlotId.constEnd(); ++it) {
        if (it.key() <= 0 || it.value().trimmed().isEmpty()) continue;
        const QString cand = QDir::cleanPath(QFileInfo(it.value().trimmed()).absoluteFilePath()).toLower();
        if (cand == cleanTarget) return it.key();
    }
    for (int i = mStagedActions.size() - 1; i >= 0; --i) {
        const auto &a = mStagedActions.at(i);
        if (a.toolName != QLatin1String("load_document_file")) continue;
        const int pid = a.arguments.value(QStringLiteral("plot_id")).toInt(0);
        if (pid <= 0) continue;
        const QString p = a.arguments.value(QStringLiteral("file_path")).toString().trimmed();
        if (p.isEmpty()) continue;
        const QString cand = QDir::cleanPath(QFileInfo(p).absoluteFilePath()).toLower();
        if (cand == cleanTarget) return pid;
    }
    return 0;
}

void AiChatSessionPane::dispatchAsyncDbTool(const AiToolCall &tc,
                                            const QJsonObject &effectiveArgs,
                                            const AiToolExecutionContext &accessCtx,
                                            bool isAutoBgKb)
{
    const QJsonObject preparedArgs = mService->prepareAsyncDbToolArgs(tc.name, effectiveArgs);

    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    mActiveToolCancelFlag = cancelFlag;
    const quint64 token = ++mActiveToolRunToken;
    QPointer<AiChatSessionPane> guard(this);

    const bool dispatched = AiHostRegistry::host()->executeAsyncHostReadTool(
        tc.name,
        preparedArgs,
        cancelFlag,
        [guard, tc, token, isAutoBgKb](QJsonObject res) {
            if (!guard || !guard->mBusy || token != guard->mActiveToolRunToken || !guard->mService) {
                return;
            }
            guard->mActiveToolCancelFlag.reset();
            guard->finishSingleToolCall(tc, res, false, isAutoBgKb);
        });
    if (!dispatched) {
        mActiveToolCancelFlag.reset();
        const QJsonObject toolResult = mService->executeTool(tc.name, effectiveArgs, accessCtx);
        finishSingleToolCall(tc, toolResult, false, isAutoBgKb);
    }
}

void AiChatSessionPane::dispatchHeavyToolAsync(const AiToolCall &tc,
                                              const QJsonObject &effectiveArgs,
                                              const AiToolExecutionContext &accessCtx,
                                              bool planFileEditor,
                                              bool planFileGenerator,
                                              bool isAutoBgKb)
{
    QJsonObject adjustedArgs = effectiveArgs;
    AiToolExecutionContext workerCtx = accessCtx;

    // Iterative DWG draft continuation chain:
    // Keep accumulating edits on the latest local draft for the same plot_id instead of silently
    // restarting from the DB original on every subsequent step (agent can opt out via from_original=true).
    static const QSet<QString> kIterativeDwgEditorTools = {
        QStringLiteral("modify_dwg_geometry"),
        QStringLiteral("edit_dwg_attributes"),
        QStringLiteral("replace_dwg_text"),
        QStringLiteral("fix_dwg_layers"),
        QStringLiteral("audit_purge_dwg")
    };
    static const QSet<QString> kIterativeDwgFollowTools = {
        QStringLiteral("modify_dwg_geometry"),
        QStringLiteral("edit_dwg_attributes"),
        QStringLiteral("replace_dwg_text"),
        QStringLiteral("fix_dwg_layers"),
        QStringLiteral("audit_purge_dwg"),
        QStringLiteral("query_dwg_spatial"),
        QStringLiteral("inspect_dwg"),
        QStringLiteral("render_dwg_preview"),
        QStringLiteral("render_dwg_region"),
        QStringLiteral("audit_dwg"),
        QStringLiteral("analyze_mep_network"),
        QStringLiteral("extract_dwg_boq")
    };
    if (!isAutoBgKb && kIterativeDwgFollowTools.contains(tc.name)) {
        const int reqPlotId = adjustedArgs.value(QStringLiteral("plot_id")).toInt(0);
        const QString reqFile = adjustedArgs.value(QStringLiteral("file_path")).toString().trimmed();
        const bool fromOriginal = adjustedArgs.value(QStringLiteral("from_original")).toBool(false) ||
                                  adjustedArgs.value(QStringLiteral("reset_to_original")).toBool(false);
        if (reqPlotId > 0 && reqFile.isEmpty() && !fromOriginal) {
            const QString draftPath = activeDwgDraftPathForPlot(reqPlotId);
            if (!draftPath.isEmpty()) {
                adjustedArgs.insert(QStringLiteral("file_path"), draftPath);
                workerCtx.continuedFromDraft = draftPath;
            }
        } else if (reqPlotId <= 0 && !reqFile.isEmpty() && !fromOriginal && QFileInfo::exists(reqFile)) {
            const int trackedPid = findTrackedDraftPlotIdByPath(reqFile);
            if (trackedPid > 0) {
                // Re-attach original plot_id so prepareBackgroundTool resolves VProject XRefs & metadata
                // while preserving the local draft file_path!
                adjustedArgs.insert(QStringLiteral("plot_id"), trackedPid);
                workerCtx.continuedFromDraft = QDir::toNativeSeparators(QFileInfo(reqFile).absoluteFilePath());
            }
        }
    }

    // In interactive chat, ALWAYS render DWG previews for the human engineer even if a text-only LLM
    // explicitly passed also_render_preview=false to skip Vision self-check!
    if (!isAutoBgKb && (tc.name == QLatin1String("build_dwg_drawing") ||
                        tc.name == QLatin1String("build_dwg_from_twin") ||
                        tc.name == QLatin1String("build_project_package_from_twin") ||
                        tc.name == QLatin1String("project_2d_elevations_and_sections") ||
                        tc.name == QLatin1String("modify_dwg_geometry") ||
                        tc.name == QLatin1String("convert_pdf_to_dwg") ||
                        tc.name == QLatin1String("convert_ifc_to_dwg") ||
                        tc.name == QLatin1String("import_survey_points_to_dwg"))) {
        adjustedArgs.insert(QStringLiteral("also_render_preview"), true);
        if (adjustedArgs.contains(QStringLiteral("also_render_png")) &&
            !adjustedArgs.value(QStringLiteral("also_render_png")).toBool(true)) {
            adjustedArgs.insert(QStringLiteral("also_render_png"), true);
        }
    }

    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    mActiveToolCancelFlag = cancelFlag;
    AiBackgroundToolTask task;
    QString prepErr;
    AiToolAccessDecision prepDec;
    bool prepOk = false;
    {
        AiToolCancelScope cancelScope(cancelFlag.get());
        prepOk = mService->prepareBackgroundTool(tc.name, adjustedArgs, workerCtx, task, &prepErr, &prepDec);
    }
    if (!prepOk) {
        mActiveToolCancelFlag.reset();
        finishSingleToolCall(tc, !prepDec.allowed && !prepDec.denialCode.isEmpty()
                                     ? AiToolAccessPolicy::makeDeniedResponse(prepDec)
                                     : QJsonObject{{"ok", false}, {"error", prepErr}},
                             false, isAutoBgKb);
        return;
    }

    const quint64 token = ++mActiveToolRunToken;
    QPointer<AiChatSessionPane> guard(this);

    QThread *worker = QThread::create([guard, tc, task, cancelFlag, token, planFileEditor, planFileGenerator, isAutoBgKb]() {
#ifdef Q_OS_WIN
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#endif
        QJsonObject rawRes;
        {
            AiToolCancelScope cancelScope(cancelFlag.get());
            AiToolProgressScope progressScope([guard, token](const QString &msg) {
                if (QCoreApplication *app = QCoreApplication::instance()) {
                    QMetaObject::invokeMethod(app, [guard, token, msg]() {
                        if (!guard || !guard->mBusy || token != guard->mActiveToolRunToken) return;
                        if (guard->mStatusLabel) {
                            guard->mStatusLabel->setText(QStringLiteral("⏳ ") + msg);
                        }
                    }, Qt::QueuedConnection);
                }
            });
            rawRes = AiAgentService::executeBackgroundTool(task.toolName, task.workerArgs);
        }
#ifdef Q_OS_WIN
        if (SUCCEEDED(comHr)) {
            CoUninitialize();
        }
#endif
        if (cancelFlag->load(std::memory_order_relaxed)) {
            for (const QString &tmp : task.tempFilesToCleanup) {
                if (!tmp.isEmpty() && QFileInfo::exists(tmp)) QFile::remove(tmp);
            }
            return;
        }

        QMetaObject::invokeMethod(QCoreApplication::instance(),
            [guard, tc, task, rawRes, token, planFileEditor, planFileGenerator, isAutoBgKb]() {
                if (!guard || !guard->mBusy || token != guard->mActiveToolRunToken || !guard->mService) {
                    for (const QString &tmp : task.tempFilesToCleanup) {
                        if (!tmp.isEmpty() && QFileInfo::exists(tmp)) QFile::remove(tmp);
                    }
                    return;
                }
                guard->mActiveToolCancelFlag.reset();

                QJsonObject finalRes = guard->mService->finalizeBackgroundTool(task, rawRes);
                bool wasStaged = false;

                if (planFileEditor && finalRes.value("ok").toBool()) {
                    if (tc.name == QLatin1String("run_autocad_script")) {
                        QString resolvedTargetOut;
                        const QString rawOut = tc.arguments.value(QStringLiteral("output_path")).toString().trimmed();
                        if (!rawOut.isEmpty() && !guard->mAttachedLocalFolders.isEmpty()) {
                            QString outErr;
                            resolveAttachedLocalOutputPath(rawOut, guard->mAttachedLocalFolders, &resolvedTargetOut, &outErr);
                        }
                        guard->stageAutocadScriptPlanResults(tc.arguments, resolvedTargetOut, finalRes, wasStaged);
                    } else {
                    const bool wantNewVersion = tc.arguments.value("save_as_new_version").toBool(false);
                    const int srcPlotId = tc.arguments.value("plot_id").toInt(
                        tc.arguments.value("plot_id_new").toInt(task.origPlotId));
                    const int targetProjectId = tc.arguments.value("target_project_id").toInt(
                        tc.arguments.value("upload_to_project").toBool(false) ? tc.arguments.value("project_id").toInt(0) : 0);
                    const QJsonObject genObj = finalRes.value("result").toObject();
                    const bool noEffective = AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
                        tc.name, tc.arguments, genObj);
                    QString outPath = noEffective ? QString() : genObj.value("output_path").toString();
                    if (!noEffective && outPath.isEmpty()) outPath = genObj.value("booklet_pdf_path").toString();
                    if (!noEffective && outPath.isEmpty()) outPath = genObj.value("file_path").toString();
                    QString srcDraftPath = tc.arguments.value("file_path").toString().trimmed();
                    if (srcDraftPath.isEmpty()) {
                        srcDraftPath = task.workerArgs.value(QStringLiteral("_continued_from_draft")).toString().trimmed();
                    }
                    const int existingChainIdx = !srcDraftPath.isEmpty()
                        ? AiTranscriptRenderer::stagedUploadSupersedeIndex(
                              guard->mStagedActions,
                              AiStagedAction{QString(), QStringLiteral("load_document_file"), QJsonObject(), QString(), outPath, {}, true},
                              srcDraftPath, guard->mCurrentTurnStagedActionIds)
                        : -1;
                    if (!noEffective && !outPath.isEmpty() && ((wantNewVersion && srcPlotId > 0) || targetProjectId > 0 || existingChainIdx >= 0)) {
                        QJsonObject uploadArgs = (existingChainIdx >= 0) ? guard->mStagedActions.at(existingChainIdx).arguments : QJsonObject();
                        if (wantNewVersion && srcPlotId > 0) {
                            uploadArgs.insert("plot_id", srcPlotId);
                            for (const QString &k : {"create_new_version", "version_int", "version_ext", "version_comment", "comment"}) {
                                if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
                            }
                        } else if (targetProjectId > 0) {
                            uploadArgs.insert("project_id", targetProjectId);
                            for (const QString &k : {"code", "sheet", "stage", "section", "name_top", "name", "notes",
                                                     "type_id", "id_type", "tree_leaf_name", "tree_path", "version_int", "version_ext"}) {
                                if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
                            }
                        }
                        const int reqTypeId = uploadArgs.value("plot_id").toInt(0) <= 0
                            ? uploadArgs.value("type_id").toInt(uploadArgs.value("id_type").toInt(0))
                            : 0;
                        QString treePath, treeErr;
                        if (reqTypeId > 0 && !AiCadOfficeEngine::validateTreeLeafForProject(uploadArgs.value("project_id").toInt(0), reqTypeId, &treePath, &treeErr)) {
                            QJsonObject rObj = finalRes.value("result").toObject();
                            rObj.insert("staged_for_review", false);
                            rObj.insert("db_modified", false);
                            rObj.insert("upload_error", treeErr);
                            rObj.insert("note", QStringLiteral("Отредактированный файл сохранён локально, но загрузка НЕ поставлена в план: %1. Вызовите list_document_tree_types(project_id=%2), затем load_document_file с верным type_id.")
                                                    .arg(treeErr).arg(uploadArgs.value("project_id").toInt(0)));
                            finalRes.insert("result", rObj);
                        } else {
                            const QString cleanPath = makeCleanStagedFilePath(outPath, uploadArgs);
                            uploadArgs.insert("file_path", cleanPath);

                            AiStagedAction act;
                            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
                            act.toolName = "load_document_file";
                            act.arguments = uploadArgs;
                            act.previewFilePath = cleanPath;
                            {
                                QList<AiChatImageItem> cImgs;
                                QList<AiChatFileCard> cFiles;
                                extractToolVisualsAndFiles(tc.name, genObj, genObj.value("_vision_images").toArray(),
                                                           guard->sessionMediaDir(), cImgs, cFiles);
                                for (const auto &im : cImgs) act.companionImages.append({im.filePath, im.caption});
                            }
                            act.summary = describeAction(act.toolName, act.arguments);
                            act = guard->upsertStagedUploadAction(act, srcDraftPath);
                            wasStaged = true;

                            QJsonObject rObj = finalRes.value("result").toObject();
                            rObj.insert("staged_for_review", true);
                            rObj.insert("staged_id", act.id);
                            rObj.insert("staged_file_path", cleanPath);
                            rObj.insert("db_modified", false);
                            rObj.insert("note", QStringLiteral("Отредактированный файл сохранён локально для проверки. Сохранение %1 обновлено в очереди ревью.")
                .arg(AiHostRegistry::identity().storageLabelAcc));
                            finalRes.insert("result", rObj);
                        }
                    } else if (!noEffective && !outPath.isEmpty()) {
                        guard->tryStageLocalFolderSaveAction(tc.name, tc.arguments, outPath, srcDraftPath, finalRes, wasStaged);
                    }
                    }
                } else if (planFileGenerator && finalRes.value("ok").toBool()) {
                    const int targetProjectId = tc.arguments.contains("upload_project_id")
                        ? tc.arguments.value("upload_project_id").toInt(0)
                        : (tc.arguments.value("target_project_id").toInt(0) > 0
                               ? tc.arguments.value("target_project_id").toInt(0)
                               : (tc.name == QStringLiteral("assemble_expertise_booklet")
                                      ? 0
                                      : tc.arguments.value("project_id").toInt(0)));
                    const int targetPlotId = tc.arguments.value("upload_plot_id").toInt(0);
                    const QJsonObject genObj = finalRes.value("result").toObject();
                    QString outPath = genObj.value("output_path").toString();
                    if (outPath.isEmpty()) outPath = genObj.value("booklet_pdf_path").toString();
                    if (outPath.isEmpty()) outPath = genObj.value("file_path").toString();
                    if ((tc.name == QLatin1String("build_project_package_from_twin") ||
                         tc.name == QLatin1String("render_ifc_views") ||
                         tc.name == QLatin1String("build_cad_3d")) &&
                        !guard->mAttachedLocalFolders.isEmpty()) {
                        guard->tryStageLocalFolderPackageAction(tc.name, tc.arguments, finalRes, wasStaged);
                    } else if ((targetProjectId > 0 || targetPlotId > 0) && !outPath.isEmpty()) {
                        QJsonObject uploadArgs;
                        if (targetPlotId > 0) {
                            uploadArgs.insert("plot_id", targetPlotId);
                            for (const QString &k : {"create_new_version", "version_int", "version_ext", "version_comment", "comment"}) {
                                if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
                            }
                        } else {
                            uploadArgs.insert("project_id", targetProjectId);
                        }
                        for (const QString &k : {"code", "sheet", "stage", "section", "name_top", "name", "name_bottom", "notes",
                                                 "type_id", "id_type", "tree_leaf_name", "tree_path", "version_int", "version_ext"}) {
                            if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
                        }
                        if (tc.arguments.contains("upload_name_top")) uploadArgs.insert("name_top", tc.arguments.value("upload_name_top"));
                        if (tc.arguments.contains("upload_name_bottom")) uploadArgs.insert("name_bottom", tc.arguments.value("upload_name_bottom"));
                        const QJsonObject gs = tc.arguments.value("gost_sheet").toObject();
                        if (!uploadArgs.contains("code") && !gs.value("code").toString().trimmed().isEmpty()) uploadArgs.insert("code", gs.value("code"));
                        if (!uploadArgs.contains("name") && !gs.value("name").toString().trimmed().isEmpty()) uploadArgs.insert("name", gs.value("name"));
                        if (!uploadArgs.contains("sheet") && !gs.value("sheet").toString().trimmed().isEmpty()) uploadArgs.insert("sheet", gs.value("sheet"));

                        const int reqTypeId = targetPlotId <= 0
                            ? uploadArgs.value("type_id").toInt(uploadArgs.value("id_type").toInt(0))
                            : 0;
                        QString treePath, treeErr;
                        if (reqTypeId > 0 && !AiCadOfficeEngine::validateTreeLeafForProject(targetProjectId, reqTypeId, &treePath, &treeErr)) {
                            QJsonObject rObj = finalRes.value("result").toObject();
                            rObj.insert("staged_for_review", false);
                            rObj.insert("db_modified", false);
                            rObj.insert("upload_error", treeErr);
                            rObj.insert("note", QStringLiteral("Файл создан локально, но загрузка НЕ поставлена в план: %1. Вызовите list_document_tree_types(project_id=%2), затем load_document_file(file_path=..., project_id=%2, type_id=...).")
                                                    .arg(treeErr).arg(targetProjectId));
                            finalRes.insert("result", rObj);
                        } else {
                            const QString cleanPath = makeCleanStagedFilePath(outPath, uploadArgs);
                            uploadArgs.insert("file_path", cleanPath);

                            AiStagedAction act;
                            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
                            act.toolName = "load_document_file";
                            act.arguments = uploadArgs;
                            act.previewFilePath = cleanPath;
                            {
                                QList<AiChatImageItem> cImgs;
                                QList<AiChatFileCard> cFiles;
                                extractToolVisualsAndFiles(tc.name, genObj, genObj.value("_vision_images").toArray(),
                                                           guard->sessionMediaDir(), cImgs, cFiles);
                                for (const auto &im : cImgs) act.companionImages.append({im.filePath, im.caption});
                            }
                            act.summary = describeAction(act.toolName, act.arguments);
                            act = guard->upsertStagedUploadAction(act);
                            wasStaged = true;

                            QJsonObject rObj = finalRes.value("result").toObject();
                            rObj.insert("staged_for_review", true);
                            rObj.insert("staged_id", act.id);
                            rObj.insert("staged_file_path", cleanPath);
                            rObj.insert("db_modified", false);
                            rObj.insert("note", "Файл создан локально в черновике. Загрузка в проект поставлена в план на ревью.");
                            finalRes.insert("result", rObj);
                        }
                    } else if (!outPath.isEmpty()) {
                        guard->tryStageLocalFolderSaveAction(tc.name, tc.arguments, outPath, QString(), finalRes, wasStaged);
                    }
                }

                // Update active iterative DWG draft tracker after successful DWG edits
                if (!isAutoBgKb && kIterativeDwgEditorTools.contains(tc.name) && finalRes.value("ok").toBool()) {
                    QJsonObject rObj = finalRes.value("result").toObject();
                    const int draftPlotId = task.origPlotId > 0
                        ? task.origPlotId
                        : tc.arguments.value(QStringLiteral("plot_id")).toInt(0);
                    const bool actuallyEdited = rObj.value(QStringLiteral("edited")).toBool(true) &&
                                                !rObj.value(QStringLiteral("no_effective_changes")).toBool(false);
                    if (draftPlotId > 0 && actuallyEdited) {
                        if (rObj.value(QStringLiteral("db_modified")).toBool(false)) {
                            guard->mActiveDwgDraftByPlotId.remove(draftPlotId);
                        } else {
                            QString nextDraft = rObj.value(QStringLiteral("staged_file_path")).toString().trimmed();
                            if (nextDraft.isEmpty()) nextDraft = rObj.value(QStringLiteral("output_path")).toString().trimmed();
                            if (!nextDraft.isEmpty() && QFileInfo::exists(nextDraft)) {
                                guard->mActiveDwgDraftByPlotId.insert(draftPlotId, QDir::toNativeSeparators(nextDraft));
                                rObj.insert(QStringLiteral("iterative_tip"),
                                            QStringLiteral("Черновик сохранён как активный для plot_id=%1. Последующие вызовы редактирования/инспекции с plot_id=%1 автоматически продолжат работу с этим черновиком (чтобы откатиться к исходнику БД, передай from_original: true).")
                                                .arg(draftPlotId));
                                finalRes.insert(QStringLiteral("result"), rObj);
                            }
                        }
                    }
                }

                guard->finishSingleToolCall(tc, finalRes, wasStaged, isAutoBgKb);
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void AiChatSessionPane::finishSingleToolCall(const AiToolCall &tc,
                                            QJsonObject toolResult,
                                            bool wasStaged,
                                            bool isAutoBgKb)
{
    if (!mBusy) {
        return;
    }

    if (tc.name == QLatin1String("run_autocad_script")) {
        const bool ok = toolResult.value(QStringLiteral("ok")).toBool(false);
        const QString errCode = toolResult.value(QStringLiteral("error_code")).toString();
        const QJsonObject payload = ok ? toolResult.value(QStringLiteral("result")).toObject() : toolResult;
        const QString fileLabel = QFileInfo(tc.arguments.value(QStringLiteral("file_path")).toString()).fileName();
        const QString lastPrompt = payload.value(QStringLiteral("last_prompt_line")).toString(
            payload.value(QStringLiteral("last_console_line")).toString());
        AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
            {QStringLiteral("event_type"), QStringLiteral("autocad_script")},
            {QStringLiteral("purpose"), QStringLiteral("autocad_script")},
            {QStringLiteral("decision_code"), ok ? QStringLiteral("autocad_script_ok") : errCode},
            {QStringLiteral("outcome"), ok ? QStringLiteral("allowed") : QStringLiteral("error")},
            {QStringLiteral("tier"), QStringLiteral("local")},
            {QStringLiteral("tool_name"), QStringLiteral("run_autocad_script")},
            {QStringLiteral("file_name"), fileLabel},
            {QStringLiteral("duration_ms"), payload.value(QStringLiteral("duration_ms")).toInteger(0)},
            {QStringLiteral("blocked"), false},
            {QStringLiteral("block_reason"), ok ? QStringLiteral("Выполнен скрипт AutoCAD Core Console")
                                                : toolResult.value(QStringLiteral("error")).toString().left(240)}
        });
        if (!ok && (errCode == QLatin1String("autocad_script_prompt_hang") ||
                    errCode == QLatin1String("autocad_script_timeout"))) {
            const QString msg = errCode == QLatin1String("autocad_script_prompt_hang")
                ? tr("⏱️ AutoCAD Core Console остановился в ожидании ввода: <code>%1</code>. "
                     "Модель получила вывод консоли и подсказку для исправления скрипта.")
                      .arg(lastPrompt.toHtmlEscaped())
                : tr("⏱️ Превышено время ожидания AutoCAD Core Console. Последняя строка: <code>%1</code>.")
                      .arg(lastPrompt.toHtmlEscaped());
            appendSystemNote(msg, true);
        }
    }

    if (tc.name == QLatin1String("save_project_twin") &&
        toolResult.value(QStringLiteral("ok")).toBool() &&
        !tc.arguments.value(QStringLiteral("get_schema")).toBool(false)) {
        mInjectedFolderTwinSig.clear();
        mAttachedFolderTwinStatus.clear();
    }

    // Progressive tool group auto-expansion (monotonic union: never drops tools mid-conversation!)
    if ((tc.name == QLatin1String("enable_tool_group") || tc.name == QLatin1String("request_tool_group")) &&
        toolResult.value("ok").toBool()) {
        for (const QJsonValue &gv : toolResult.value("result").toObject().value("activated_groups").toArray()) {
            const QString gid = gv.toString().trimmed();
            if (!gid.isEmpty()) mActiveToolGroups.insert(gid);
        }
    } else {
        for (const QString &gid : AiAgentService::groupsContainingTool(tc.name)) {
            mActiveToolGroups.insert(gid);
        }
    }

    if (isAutoBgKb && toolResult.value("ok").toBool()) {
        mKbUpdatedThisTurn = true;
        const QJsonObject kbRes = toolResult.value("result").toObject();
        const int kbPid = kbRes.value("project_id").toInt(tc.arguments.value("project_id").toInt(0));
        const int kbVer = kbRes.value("version_num").toInt(1);
        if (kbPid > 0 && kbRes.value("saved").toBool()) {
            mInjectedKnowledgeProjects.insert(kbPid);
            appendSystemNote(tr("🧠 База знаний <a href=\"vproject://knowledge/%1\">проекта #%1</a> автоматически обновлена (v%2).")
                                 .arg(kbPid)
                                 .arg(kbVer));
        }
    }

    // Capture structured interactive choice tool (ask_user_options)
    if (tc.name == "ask_user_options") {
        mTurnChoiceHandled = true;
        if (toolResult.value("ok").toBool()) {
            mConsecutiveChoiceErrors = 0;
            const QJsonObject rObj = toolResult.value("result").toObject();
            mTurnChoiceQuestion = rObj.value("question").toString();
            mTurnChoiceAllowMultiple = rObj.value("allow_multiple").toBool(false);
            mTurnStructuredChoices.clear();
            for (const QJsonValue &ov : rObj.value("options").toArray()) {
                const QString full = ov.toString().trimmed();
                if (full.isEmpty()) continue;
                mTurnStructuredChoices.append(AiQuickChoice{full, full});
            }
            if (!mTurnStructuredChoices.isEmpty()) {
                mTurnPausedForUserChoice = true;
            }
        } else {
            mTurnChoiceToolFailed = true;
            ++mConsecutiveChoiceErrors;
        }
    }

    // Track active project ID, ALL involved projects & confidential records across the entire session
    {
        QList<int> foundPids = AiPrivacyShield::extractProjectIdsFromJson(tc.arguments);
        for (int pid : AiPrivacyShield::extractProjectIdsFromJson(toolResult)) {
            if (pid > 0 && !foundPids.contains(pid)) foundPids.append(pid);
        }
        QList<int> foundPlots = AiPrivacyShield::extractPlotIdsFromJson(tc.arguments);
        for (int plid : AiPrivacyShield::extractPlotIdsFromJson(toolResult)) {
            if (plid > 0 && !foundPlots.contains(plid)) foundPlots.append(plid);
        }
        for (int pid : AiHostRegistry::host()->resolveProjectIdsFromDocuments(foundPlots)) {
            if (pid > 0 && !foundPids.contains(pid)) foundPids.append(pid);
        }
        // Catch run_readonly_sql queries directly targeting v_project rows of confidential projects
        if (tc.name == QLatin1String("run_readonly_sql") && !mPrivacyConfig.confidentialProjectIds.isEmpty()) {
            const QString sqlLow = tc.arguments.value(QLatin1String("sql")).toString().toLower();
            if (sqlLow.contains(QLatin1String("v_project"))) {
                const QJsonArray rows = toolResult.value(QLatin1String("result")).toObject().value(QLatin1String("rows")).toArray();
                for (const QJsonValue &rv : rows) {
                    const int rid = rv.toObject().value(QLatin1String("id")).toInt(0);
                    if (rid > 0 && mPrivacyConfig.confidentialProjectIds.contains(rid) && !foundPids.contains(rid)) {
                        foundPids.append(rid);
                    }
                }
            }
        }
        for (int pid : foundPids) {
            if (pid > 0) mSessionInvolvedProjectIds.insert(pid);
        }
        if (AiPrivacyShield::containsConfidentialFlag(toolResult)) {
            mSessionHasConfidentialRecord = true;
        }

        int seenPid = tc.arguments.value("project_id").toInt(0);
        if (seenPid <= 0 && toolResult.value("result").isObject()) {
            seenPid = toolResult.value("result").toObject().value("project_id").toInt(0);
        }
        if (seenPid <= 0 && !foundPids.isEmpty()) {
            seenPid = foundPids.first();
        }
        if (seenPid > 0) {
            if (mCurrentSessionProjectId <= 0) mCurrentSessionProjectId = seenPid;
            mLastTurnProjectId = seenPid;
        }
        static const QSet<QString> kSubstantiveReadTools = {
            QStringLiteral("get_project_details"),
            QStringLiteral("get_project_environment"),
            QStringLiteral("get_project_health_summary"),
            QStringLiteral("list_project_timesheet"),
            QStringLiteral("get_plot_activity_and_locks"),
            QStringLiteral("get_project_card"),
            QStringLiteral("list_project_consist"),
            QStringLiteral("list_plots"),
            QStringLiteral("get_plot_details"),
            QStringLiteral("read_document_content"),
            QStringLiteral("inspect_document_images"),
            QStringLiteral("inspect_dwg"),
            QStringLiteral("audit_dwg"),
            QStringLiteral("audit_project_title_blocks"),
            QStringLiteral("list_technical_specs"),
            QStringLiteral("list_approvals"),
            QStringLiteral("list_tasks"),
            QStringLiteral("list_correspondence"),
            QStringLiteral("list_contracts"),
            QStringLiteral("list_project_emails"),
            QStringLiteral("extract_dwg_spec_data"),
            QStringLiteral("search_archive_content"),
            QStringLiteral("parse_expertise_remarks"),
            QStringLiteral("audit_normative_references"),
            QStringLiteral("compare_document_versions"),
            QStringLiteral("inspect_pdf_booklet"),
            QStringLiteral("inspect_word_structure"),
            QStringLiteral("list_bim_models"),
            QStringLiteral("get_bim_details"),
            QStringLiteral("audit_ifc_model"),
            QStringLiteral("extract_ifc_boq"),
            QStringLiteral("diff_ifc_models"),
            QStringLiteral("render_ifc_views"),
            QStringLiteral("audit_bim_registry"),
            QStringLiteral("run_readonly_sql")
        };
        if (toolResult.value("ok").toBool() && kSubstantiveReadTools.contains(tc.name)) {
            mHadSubstantiveProjectReadThisTurn = true;
        }
        if (tc.name == "update_project_knowledge" && toolResult.value("ok").toBool()) {
            mKbUpdatedThisTurn = true;
        }
    }

    // Extract clickable chat thumbnails & deliverable file cards BEFORE stripping internal _vision_images
    QList<AiChatImageItem> extractedImages;
    QList<AiChatFileCard> extractedFiles;
    if (toolResult.value("result").isObject()) {
        QJsonObject resObj = toolResult.value("result").toObject();
        QJsonArray visionImgs;
        if (resObj.contains("_vision_images")) {
            visionImgs = resObj.take("_vision_images").toArray();
            if (currentProfile().supportsVision) {
                for (const QJsonValue &iv : visionImgs) {
                    if (mTurnPendingVisionImages.size() < 6) {
                        mTurnPendingVisionImages.append(iv);
                    }
                }
                resObj.insert("vision_images_sent", visionImgs.size());
            } else {
                resObj.insert("vision_images_sent", 0);
                resObj.insert("vision_note", QStringLiteral("Текущая модель работает в текстовом режиме (без Vision) — изображения не переданы. НЕ вызывайте render_dwg_preview / render_dwg_region / inspect_document_images повторно; используйте текстовые данные, quality_report и inspect_dwg."));
            }
            toolResult.insert("result", resObj);
        }
        if (toolResult.value("ok").toBool()) {
            extractToolVisualsAndFiles(tc.name, resObj, visionImgs, sessionMediaDir(),
                                       extractedImages, extractedFiles);
        }
    }

    const bool ok = toolResult.value("ok").toBool();
    const QJsonObject resObjForLog = toolResult.value("result").toObject();

    // Update shared Loop Breaker state and attach soft corrective hint if repeat #2 / no-op #2 / high-score DWG
    {
        const QJsonObject normArgs = AiAgentService::normalizeToolArguments(tc.name, tc.arguments);
        const QString postHint = mLoopGuard.recordResult(tc.name, normArgs, toolResult);
        QString combinedHint = mPendingLoopWarnHint;
        mPendingLoopWarnHint.clear();
        if (!postHint.isEmpty()) {
            if (!combinedHint.isEmpty()) combinedHint += QStringLiteral(" ");
            combinedHint += postHint;
            if (postHint.startsWith(QStringLiteral("⚠️")) && !mTurnLoopAdvisoryReminders.contains(postHint)) {
                mTurnLoopAdvisoryReminders.append(postHint);
            }
        }
        if (!combinedHint.isEmpty()) {
            if (toolResult.value("result").isObject()) {
                QJsonObject rObj = toolResult.value("result").toObject();
                rObj.insert("loop_breaker_hint", combinedHint);
                toolResult.insert("result", rObj);
            } else {
                toolResult.insert("loop_breaker_hint", combinedHint);
            }
        }
    }

    // Update / invalidate session document-read cache
    if (ok) {
        static const QSet<QString> kCacheableReadTools = {
            QStringLiteral("read_document_content"),
            QStringLiteral("get_plot_details"),
            QStringLiteral("inspect_dwg"),
            QStringLiteral("audit_dwg"),
            QStringLiteral("inspect_pdf_booklet"),
            QStringLiteral("inspect_word_structure"),
            QStringLiteral("audit_normative_references")
        };
        if (kCacheableReadTools.contains(tc.name) && !resObjForLog.value("from_session_cache").toBool()) {
            const QString cacheKey = tc.name + QStringLiteral("|") +
                                     QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact));
            if (mReadToolCache.size() > 60) mReadToolCache.clear();
            mReadToolCache.insert(cacheKey, toolResult);
        } else if (!mService || !mService->isReadOnlyToolCall(tc.name, tc.arguments)) {
            // Any document edit / upload invalidates read cache so subsequent reads see fresh data
            mReadToolCache.clear();
        }
    }
    QString shortErr = toolResult.value("error").toString().section('\n', 0, 0).trimmed();
    if (shortErr.size() > 90) shortErr = shortErr.left(87) + "...";

    AiToolLogEntry logEntry;
    logEntry.toolName = tc.name;
    logEntry.friendlyName = friendlyToolName(tc.name);
    logEntry.targetSummary = formatToolTarget(tc.name, tc.arguments, resObjForLog);
    logEntry.outcomeSummary = ok ? formatToolOutcome(tc.name, tc.arguments, resObjForLog) : QString();
    logEntry.argsPretty = QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Indented));
    logEntry.resultPretty = QString::fromUtf8(QJsonDocument(toolResult).toJson(QJsonDocument::Indented));
    logEntry.ok = ok;
    logEntry.staged = wasStaged;
    logEntry.shortError = shortErr;
    logEntry.images = extractedImages;
    logEntry.files = extractedFiles;
    if (ok) {
        QString srcInPath = tc.arguments.value("file_path").toString(
            tc.arguments.value("input_path").toString()).trimmed();
        const QString continuedDraft = resObjForLog.value(QStringLiteral("continued_from_draft")).toString().trimmed();
        if (srcInPath.isEmpty()) srcInPath = continuedDraft;

        QStringList extraKeys;
        if (!continuedDraft.isEmpty()) extraKeys.append(continuedDraft);
        const QString rawOutPath = resObjForLog.value(QStringLiteral("output_path")).toString().trimmed();
        const QString stagedPath = resObjForLog.value(QStringLiteral("staged_file_path")).toString().trimmed();
        if (!rawOutPath.isEmpty()) extraKeys.append(rawOutPath);
        if (!stagedPath.isEmpty()) extraKeys.append(stagedPath);
        int effPlotId = resObjForLog.value(QStringLiteral("plot_id")).toInt(
            tc.arguments.value(QStringLiteral("plot_id")).toInt(
                tc.arguments.value(QStringLiteral("plot_id_new")).toInt(0)));
        if (effPlotId <= 0 && tc.arguments.value(QStringLiteral("drawings")).isArray()) {
            const QJsonArray drArr = tc.arguments.value(QStringLiteral("drawings")).toArray();
            if (!drArr.isEmpty() && drArr.first().isObject()) {
                effPlotId = drArr.first().toObject().value(QStringLiteral("plot_id")).toInt(0);
            }
        }
        if (effPlotId <= 0 && tc.arguments.value(QStringLiteral("plot_ids")).isArray()) {
            const QJsonArray pidArr = tc.arguments.value(QStringLiteral("plot_ids")).toArray();
            if (!pidArr.isEmpty()) {
                effPlotId = pidArr.first().toInt(0);
            }
        }

        QString canonicalTargetKey;
        if (effPlotId > 0) {
            canonicalTargetKey = QStringLiteral("plot:%1").arg(effPlotId);
            extraKeys.append(canonicalTargetKey);
        } else {
            QString localTarget = resObjForLog.value(QStringLiteral("staged_target_path")).toString().trimmed();
            if (localTarget.isEmpty() && !mAttachedLocalFolders.isEmpty()) {
                const bool isEditorTool = planModeFileEditorTools().contains(tc.name) &&
                                          !isExplicitOutputOnlyTool(tc.name);
                const QString reqOut = extractRequestedLocalOutputPath(tc.arguments, isEditorTool, mAttachedLocalFolders);
                if (!reqOut.isEmpty()) {
                    resolveAttachedLocalOutputPath(reqOut, mAttachedLocalFolders, &localTarget);
                }
            }
            if (!localTarget.isEmpty()) {
                canonicalTargetKey = QStringLiteral("local:%1").arg(QDir::cleanPath(localTarget).toLower());
                extraKeys.append(canonicalTargetKey);
            }
        }

        if (canonicalTargetKey.isEmpty() && !srcInPath.isEmpty()) {
            const QString srcClean = QDir::cleanPath(srcInPath).toLower();
            for (int i = mTurnFinalFiles.size() - 1; i >= 0; --i) {
                if (QDir::cleanPath(mTurnFinalFiles.at(i).filePath).toLower() == srcClean &&
                    !mTurnFinalFiles.at(i).targetKey.isEmpty()) {
                    canonicalTargetKey = mTurnFinalFiles.at(i).targetKey;
                    extraKeys.append(canonicalTargetKey);
                    break;
                }
            }
            if (canonicalTargetKey.isEmpty()) {
                for (int i = mTurnFinalImages.size() - 1; i >= 0; --i) {
                    if (QDir::cleanPath(mTurnFinalImages.at(i).sourceDwgPath).toLower() == srcClean &&
                        !mTurnFinalImages.at(i).targetKey.isEmpty()) {
                        canonicalTargetKey = mTurnFinalImages.at(i).targetKey;
                        extraKeys.append(canonicalTargetKey);
                        break;
                    }
                }
            }
        }

        const bool isCad3dCap3 = (tc.name == QLatin1String("build_cad_3d") &&
                                  tc.arguments.value(QStringLiteral("mode")).toString().trimmed().compare(QLatin1String("capabilities"), Qt::CaseInsensitive) == 0);
        if (tc.name == QLatin1String("publish_dwg_album")) {
            const int albProjId = tc.arguments.value(QStringLiteral("project_id")).toInt(0);
            const QString albSec = tc.arguments.value(QStringLiteral("section")).toString().trimmed().toLower();
            const QString albDir = tc.arguments.value(QStringLiteral("input_dir")).toString(
                tc.arguments.value(QStringLiteral("folder_path")).toString()).trimmed();
            const QString albumKey = effPlotId > 0
                ? QStringLiteral("album:plot:%1").arg(effPlotId)
                : (albProjId > 0
                       ? QStringLiteral("album:project:%1|%2").arg(albProjId).arg(albSec)
                       : (!albDir.isEmpty()
                              ? QStringLiteral("album:dir:%1").arg(QDir::cleanPath(albDir).toLower())
                              : QStringLiteral("album:default")));
            extraKeys.append(albumKey);
            canonicalTargetKey = albumKey;
        } else if (tc.name == QLatin1String("extract_dwg_boq")) {
            const int boqProjId = tc.arguments.value(QStringLiteral("project_id")).toInt(0);
            const QString boqKey = effPlotId > 0
                ? QStringLiteral("boq:plot:%1").arg(effPlotId)
                : (boqProjId > 0 ? QStringLiteral("boq:project:%1").arg(boqProjId) : QStringLiteral("boq:default"));
            extraKeys.append(boqKey);
            if (canonicalTargetKey.isEmpty()) canonicalTargetKey = boqKey;
        } else if (planModeHeavyFileGeneratorTools().contains(tc.name) && !isCad3dCap3) {
            // Re-generating the same brand-new document/drawing (e.g. build_gost_docx called twice with
            // the same code/sheet/name after Vision self-check) produces a new random UID suffix on disk,
            // so assign a stable logical generator key to supersede the earlier rough draft cleanly!
            const QJsonObject gs = tc.arguments.value(QStringLiteral("gost_sheet")).toObject();
            const QString gCode = tc.arguments.value(QStringLiteral("code")).toString(
                gs.value(QStringLiteral("code")).toString()).trimmed().toLower();
            const QString gSheet = tc.arguments.value(QStringLiteral("sheet")).toString(
                gs.value(QStringLiteral("sheet")).toString()).trimmed().toLower();
            QString gName = tc.arguments.value(QStringLiteral("name")).toString(
                tc.arguments.value(QStringLiteral("title")).toString(
                    tc.arguments.value(QStringLiteral("name_top")).toString(
                        gs.value(QStringLiteral("name")).toString()))).trimmed().toLower();
            const QString genKey = (!gCode.isEmpty() || !gSheet.isEmpty() || !gName.isEmpty())
                ? QStringLiteral("gen:%1|%2|%3|%4").arg(tc.name, gCode, gSheet, gName)
                : QStringLiteral("gen:%1").arg(tc.name);
            extraKeys.append(genKey);
            if (canonicalTargetKey.isEmpty()) {
                canonicalTargetKey = genKey;
            }
        }

        if (!canonicalTargetKey.isEmpty()) {
            for (auto &im : extractedImages) {
                if (!im.targetKey.startsWith(QLatin1String("plot:"), Qt::CaseInsensitive)) {
                    im.targetKey = canonicalTargetKey;
                }
            }
            for (auto &fc : extractedFiles) {
                if (!fc.targetKey.startsWith(QLatin1String("plot:"), Qt::CaseInsensitive)) {
                    fc.targetKey = canonicalTargetKey;
                }
            }
        }

        static const QSet<QString> kReadOnlyInspectRenderTools = {
            QStringLiteral("inspect_dwg"),
            QStringLiteral("render_dwg"),
            QStringLiteral("render_dwg_region"),
            QStringLiteral("inspect_dwg_region"),
            QStringLiteral("check_drawing_quality"),
            QStringLiteral("analyze_dwg_layout"),
            QStringLiteral("audit_dwg_drawing"),
            QStringLiteral("verify_dwg_drawing")
        };
        const bool skipDiagnosticRenderForFinal =
            kReadOnlyInspectRenderTools.contains(tc.name) &&
            rawOutPath.isEmpty() &&
            stagedPath.isEmpty();

        if (!skipDiagnosticRenderForFinal) {
            recordTurnFinalVisualsAndFiles(tc.name, extractedImages, extractedFiles, srcInPath, extraKeys);
        }
        if (!resObjForLog.value(QStringLiteral("no_effective_changes")).toBool(false) &&
            !toolResult.value(QStringLiteral("blocked_by_loop_guard")).toBool(false)) {
            mConsecutiveLoopBlocks = 0;
        }
        if (tc.name == mLastFailedToolName) {
            mLastFailedToolName.clear();
            mConsecutiveSameToolFailures = 0;
        }
    } else if (tc.name != QLatin1String("ask_user_options")) {
        if (!toolResult.value(QStringLiteral("blocked_by_loop_guard")).toBool(false)) {
            if (tc.name == mLastFailedToolName) {
                ++mConsecutiveSameToolFailures;
            } else {
                mLastFailedToolName = tc.name;
                mConsecutiveSameToolFailures = 1;
            }
            if (mConsecutiveSameToolFailures >= 6 && !mTurnToolLoopTripped) {
                mTurnToolLoopTripped = true;
                mTurnToolLoopReason = tr("инструмент «%1» вернул ошибку %2 раза подряд (%3)")
                                          .arg(friendlyToolName(tc.name))
                                          .arg(mConsecutiveSameToolFailures)
                                          .arg(shortErr.isEmpty() ? tr("повторная ошибка") : shortErr);
            }
        }
    }

    const int logIdx = mToolLogs.size();
    mToolLogs.append(logEntry);
    appendToolLogNote(logIdx);

    // P0.2 / W1-DELIVERY: per-target/revision verification ledger (independent of LLM prose)
    {
        const bool wasDenied = toolResult.value(QStringLiteral("denied")).toBool(false);
        const bool isMutating = !mService || !mService->isReadOnlyToolCall(tc.name, tc.arguments);
        const QString beforeSha = mTurnPreToolTargetSha.take(tc.id);

        if (!wasDenied && isMutating) {
            mTurnHadMutationAttempt = true;
            const AiTargetVerificationRecord rec = AiEditSelfVerificationGate::assessMutatingToolResult(
                tc.name, tc.id, tc.arguments, toolResult, beforeSha, wasStaged);
            mTurnVerificationLedger.recordAssessment(rec);
            for (const QString &dep : AiEditSelfVerificationGate::extractUpstreamDependencyPaths(rec.targetKey, tc.arguments)) {
                mTurnVerificationLedger.registerDependency(rec.targetKey, dep);
            }
            if (ok && !wasStaged && !rec.outcome.passed &&
                rec.outcome.status != QLatin1String("unverified_disk_output") &&
                rec.outcome.status != QLatin1String("staged_draft")) {
                toolResult.insert(QStringLiteral("verification"), rec.outcome.toJson());
            }
        }
    }

    QString compactRes = QString::fromUtf8(QJsonDocument(toolResult).toJson(QJsonDocument::Compact));
    const int maxToolResultChars = mEconomyMode ? 22000 : 48000;
    // QUOTA03: heavy CAD/twin tools get a deterministic compact digest in history
    // (the direct tool result/log/UI cards above remain full).
    compactRes = AiContextCompactor::compactToolResultForHistory(tc.name, compactRes, 32000);
    if (compactRes.size() > maxToolResultChars) {
        const QString spillDir = QDir(QDir::tempPath()).filePath(
            QStringLiteral("aicore_spills/%1").arg(mCurrentSessionId.isEmpty() ? QStringLiteral("default") : mCurrentSessionId));
        const AiToolSpillResult sp = AiContextCompactor::spillOversizedToolResult(
            tc.name, compactRes, maxToolResultChars, spillDir, tc.id);
        compactRes = sp.contentForHistory;
    }

    mMessages.append(QJsonObject{
        {"role", "tool"},
        {"tool_call_id", tc.id},
        {"name", tc.name},
        {"content", compactRes}
    });

    QTimer::singleShot(0, this, &AiChatSessionPane::runNextPendingToolCall);
}

void AiChatSessionPane::finishToolCallBatch()
{
    const QJsonArray pendingVisionImages = mTurnPendingVisionImages;
    const bool pausedForUserChoice = mTurnPausedForUserChoice;
    const bool choiceToolFailedThisStep = mTurnChoiceToolFailed;
    const QString choiceQuestion = mTurnChoiceQuestion;
    const QList<AiQuickChoice> structuredChoices = mTurnStructuredChoices;
    const bool choiceAllowMultiple = mTurnChoiceAllowMultiple;
    const QString assistantContent = mTurnAssistantContent;

    mPendingToolCalls.clear();
    mPendingToolIndex = 0;
    mPausedAtStepLimit = false;
    mPausedOnError = false;
    mTurnPendingVisionImages = QJsonArray();
    mTurnPausedForUserChoice = false;
    mTurnChoiceToolFailed = false;
    mTurnChoiceHandled = false;
    mTurnChoiceQuestion.clear();
    mTurnStructuredChoices.clear();
    mTurnChoiceAllowMultiple = false;
    mTurnAssistantContent.clear();

    if (!mBusy) {
        sanitizeMessageHistory();
        return;
    }

    if (mTurnToolLoopTripped) {
        mTurnToolLoopTripped = false;
        mTurnToolLoopReason.clear();
        mLastToolCallSig.clear();
        mConsecutiveIdenticalToolCalls = 0;
        mLastFailedToolName.clear();
        mConsecutiveSameToolFailures = 0;
        mConsecutiveLoopBlocks = 0;
        mLoopGuard.reset();
        mPendingLoopWarnHint.clear();
        sanitizeMessageHistory(/*wasStepLimitPause=*/true);
        mPausedOnError = true;
        setBusy(false);
        QString extraHint;
        if (!mStagedActions.isEmpty()) {
            extraHint = tr("<br>Подготовленные черновики (%1) сохранены в панели Плана на утверждение.").arg(mStagedActions.size());
        }
        appendSystemNote(tr("⏸ Агент приостановил повторяющиеся попытки вызова инструмента. Можно уточнить задачу или нажать «▶ Продолжить».%1"
                            "<br><a href=\"vproject-ai://retry-last\"><b>▶ Продолжить</b></a>")
                             .arg(extraHint), false);
        saveCurrentSession();
        return;
    }

    if (pausedForUserChoice) {
        flushTurnFinalVisualsIfAny();
        QStringList shownOpts;
        for (const auto &c : structuredChoices) shownOpts << ("- " + c.fullText);
        mMessages.append(QJsonObject{
            {"role", "assistant"},
            {"content", QString("%1\n%2").arg(choiceQuestion, shownOpts.join("\n"))}
        });
        showQuickChoices(structuredChoices, choiceQuestion, choiceAllowMultiple);
        setBusy(false);
        if (mAgentTelemetryBar) {
            mAgentTelemetryBar->updateRunnerState(tr("Ждёт ответ"), false);
        }
        refreshContextBudgetIndicator();
        saveCurrentSession();
        return;
    }

    if (choiceToolFailedThisStep && mConsecutiveChoiceErrors >= 2) {
        flushTurnFinalVisualsIfAny();
        mMessages.append(QJsonObject{
            {"role", "assistant"},
            {"content", tr("Уточните, пожалуйста, как продолжить — напишите выбранный вариант в чат.")}
        });
        setBusy(false);
        bool suggestMulti = false;
        const auto fallbackChoices = extractQuickChoices(assistantContent, &suggestMulti);
        if (!fallbackChoices.isEmpty()) {
            showQuickChoices(fallbackChoices, QString(), suggestMulti);
        }
        saveCurrentSession();
        return;
    }

    // Always strip previous turns' base64 images once the model has already seen them and moved on to tool calls.
    // Prevents 700KB-1MB image payloads from accumulating across every subsequent non-vision step!
    stripVisionImagesFromHistory(/*keepRecent=*/false);

    if (!pendingVisionImages.isEmpty()) {
        const AiProviderTrustTier curTier = AiPrivacyShield::classifyProviderTier(currentProfile());
        const bool visBlockedByDlp = AiPrivacyShield::scopeAppliesToTier(mPrivacyConfig.blockVisionScope, curTier);
        const bool isCliBridge = AiCliSubscriptionBackend::isCliProvider(currentProfile().provider);
        if (isCliBridge) {
            // CLI text bridges drop images anyway; do not bloat mMessages or audit logs with base64 blobs.
        } else if (!currentProfile().supportsVision) {
            appendSystemNote(tr("ℹ️ Текущая модель (<code>%1</code>) отмечена как <b>📝 только текст</b> — изображения сканов не отправлялись. "
                                "Для визуального просмотра сканов переключитесь на модель с <b>👁 Vision</b> (или включите галочку Vision в Настройках).")
                                 .arg(currentProfile().model.toHtmlEscaped()));
        } else if (visBlockedByDlp) {
            appendSystemNote(tr("🛡️ Изображения (%1) скрыты политикой конфиденциальности (Vision заблокирован для контура «%2») — анализ продолжится по тексту OCR / DWG.")
                                 .arg(pendingVisionImages.size())
                                 .arg(AiPrivacyShield::tierShortLabel(curTier).toHtmlEscaped()));
        } else {
            QJsonArray contentParts;
            QStringList labels;
            for (const QJsonValue &iv : pendingVisionImages) {
                const QJsonObject imgObj = iv.toObject();
                const QString lbl = imgObj.value("label").toString();
                const QString dataUrl = imgObj.value("data_url").toString();
                if (dataUrl.isEmpty()) continue;
                if (!lbl.isEmpty()) labels.append(lbl);
                contentParts.append(QJsonObject{
                    {"type", "text"},
                    {"text", lbl.isEmpty() ? QStringLiteral("Изображение страницы документа:") : (lbl + ":")}
                });
                contentParts.append(QJsonObject{
                    {"type", "image_url"},
                    {"image_url", QJsonObject{{"url", dataUrl}}}
                });
            }
            if (!contentParts.isEmpty()) {
                mMessages.append(QJsonObject{
                    {"role", "user"},
                    {"content", contentParts}
                });
                appendSystemNote(tr("📷 Передано изображений страниц в модель (👁 Vision): <b>%1</b> (%2)")
                                     .arg(pendingVisionImages.size())
                                     .arg(labels.join(", ").toHtmlEscaped()));
            }
        }
    }

    if (!mPendingMidRunContextNotices.isEmpty()) {
        const QString noticeText = QStringLiteral("[Обновление контекста от пользователя]:\n") +
                                   mPendingMidRunContextNotices.join(QStringLiteral("\n"));
        mPendingMidRunContextNotices.clear();
        mMessages.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), noticeText}
        });
    }

    if (!mTurnLoopAdvisoryReminders.isEmpty()) {
        const QString reminderText = QStringLiteral("[Системное напоминание]\n") +
                                     mTurnLoopAdvisoryReminders.join(QStringLiteral("\n"));
        mTurnLoopAdvisoryReminders.clear();
        if (!mMessages.isEmpty() && mMessages.last().toObject().value(QStringLiteral("role")).toString() == QLatin1String("user")) {
            QJsonObject lastUser = mMessages.last().toObject();
            if (lastUser.value(QStringLiteral("content")).isArray()) {
                QJsonArray parts = lastUser.value(QStringLiteral("content")).toArray();
                parts.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                         {QStringLiteral("text"), reminderText}});
                lastUser.insert(QStringLiteral("content"), parts);
            } else {
                lastUser.insert(QStringLiteral("content"),
                                lastUser.value(QStringLiteral("content")).toString() + QStringLiteral("\n\n") + reminderText);
            }
            mMessages[mMessages.size() - 1] = lastUser;
        } else {
            mMessages.append(QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"), reminderText}
            });
        }
    }

    sendChatCompletionRequest();
}

void AiChatSessionPane::appendCleanHtmlBlock(const QString &html)
{
    if (!mChatView || html.isEmpty()) return;
    AiTranscriptRenderer::appendCleanHtml(mChatView->document(), html);
}

void AiChatSessionPane::appendUserOrAssistantMessage(const QString &roleTitle,
                                                    bool isUser,
                                                    const QString &markdown,
                                                    const QList<AiChatImageItem> &images,
                                                    const QList<AiChatFileCard> &files)
{
    dismissWelcomeQuickStartCards();
    mSessionDirty = true;
    if (mStreamBlockAnchorPos >= 0) removeStreamingPreviewTail();
    AiTranscriptEntry e;
    e.kind = AiTranscriptEntry::Kind::Message;
    e.roleTitle = roleTitle;
    e.rawText = markdown;
    e.isUser = isUser;
    e.images = images;
    e.files = files;
    bool needsRerender = false;
    if (!isUser && !e.files.isEmpty()) {
        needsRerender = applyDeliverableVersioningAcrossTurns(e.files);
    }
    const int entryIdx = mTranscript.size();
    mTranscript.append(e);

    if (needsRerender) {
        rerenderTranscript();
    } else {
        appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
            e, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks, entryIdx));
    }
    mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
    if (!isUser && !e.files.isEmpty()) {
        updateDeliverablesBar();
    }

    if (isUser) {
        mHasLastError = false;
        if (mCurrentSessionTitle.trimmed().isEmpty()) {
            QString firstLine = markdown.section(QStringLiteral("\n\n📎"), 0, 0).simplified();
            if (firstLine.size() > 64) firstLine = firstLine.left(63) + QStringLiteral("…");
            if (!firstLine.isEmpty()) mCurrentSessionTitle = firstLine;
        }
    } else if (!mIsActiveInView) {
        mHasUnreadUpdate = true;
    }
    emit statusChanged(mCurrentSessionId);
}

void AiChatSessionPane::appendSystemNote(const QString &html, bool isError)
{
    if (isError) {
        mHasLastError = true;
        if (!mIsActiveInView) mHasUnreadUpdate = true;
    }
    if (mStreamBlockAnchorPos >= 0) removeStreamingPreviewTail();
    AiTranscriptEntry e;
    e.kind = AiTranscriptEntry::Kind::SystemNote;
    e.rawText = html;
    e.isError = isError;
    const int entryIdx = mTranscript.size();
    mTranscript.append(e);

    if (mWelcomeCardsVisible) {
        rerenderTranscript();
        if (isError) emit statusChanged(mCurrentSessionId);
        return;
    }

    appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
        e, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks, entryIdx));
    mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
    if (isError) emit statusChanged(mCurrentSessionId);
}

void AiChatSessionPane::appendToolLogNote(int toolLogIndex)
{
    dismissWelcomeQuickStartCards();
    if (mStreamBlockAnchorPos >= 0) removeStreamingPreviewTail();
    AiTranscriptEntry e;
    e.kind = AiTranscriptEntry::Kind::ToolLog;
    e.toolLogIndex = toolLogIndex;
    const int entryIdx = mTranscript.size();
    mTranscript.append(e);

    appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
        e, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks, entryIdx));
    mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
}

void AiChatSessionPane::rerenderTranscript()
{
    if (!mChatView) return;
    const bool dark = isDarkTheme();
    resetStreamingCursorState();
    mCapturedTables.clear();
    mCapturedCodeBlocks.clear();
    mChatView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(dark, mChatFontPointSize));
    mChatView->document()->setIndentWidth(qMax(20.0, mChatFontPointSize * 2.2));

    mChatView->clear();
    mWelcomeCardsAnchorPos = -1;
    bool hasDialogEntries = false;
    for (int i = 0; i < mTranscript.size(); ++i) {
        if (mTranscript.at(i).kind != AiTranscriptEntry::Kind::SystemNote) {
            hasDialogEntries = true;
        }
        appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
            mTranscript.at(i), mToolLogs, dark, &mCapturedTables, &mCapturedCodeBlocks, i));
    }
    if (hasDialogEntries) {
        mWelcomeCardsVisible = false;
    } else if (mWelcomeCardsVisible) {
        appendWelcomeQuickStartCards();
    }
    mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
}

int AiChatSessionPane::estimateContextChars() const
{
    int total = 0;
    for (const QJsonValue &mv : mMessages) {
        const QJsonObject o = mv.toObject();
        const QJsonValue c = o.value("content");
        if (c.isString()) total += c.toString().size();
        else total += static_cast<int>(QJsonDocument(o).toJson(QJsonDocument::Compact).size());
    }
    return total;
}

bool AiChatSessionPane::compactConversation(bool userInitiated)
{
    if (mMessages.size() <= 4) return false;
    resetCliSessionState();
    const int beforeTok = AiContextCompactor::estimateMessagesTokens(mMessages, mLastPromptTokens, mMsgCountAtLastPrompt);
    const AiPruneStats t1 = AiContextCompactor::applyTier1SurgicalPrune(mMessages, 10);
    bool changed = t1.changed;
    if (userInitiated && AiContextCompactor::applyDeterministicFallbackDigest(mMessages, 8)) {
        changed = true;
    }
    if (changed) {
        mLastPromptTokens = 0;
        mMsgCountAtLastPrompt = 0;
        const int afterTok = AiContextCompactor::estimateMessagesTokens(mMessages);
        appendSystemNote(tr("🗜 Контекст диалога сжат: ~%1k → ~%2k ток.")
                             .arg(QString::number(beforeTok / 1000.0, 'f', 1),
                                  QString::number(afterTok / 1000.0, 'f', 1)));
        updateIdleStatusLabel();
        saveCurrentSession();
        return true;
    }
    return false;
}

void AiChatSessionPane::startSemanticCompaction(bool resumeChatAfter, bool userInitiated)
{
    resetCliSessionState();
    if (!mCompactClient) {
        compactConversation(true);
        if (resumeChatAfter) sendChatCompletionRequest();
        return;
    }
    int splitIdx = -1;
    const int keepTail = mOverflowRetryPending ? 6 : 8;
    const AiProviderProfile activeProf = currentProfile();
    AiProviderProfile compactProfile = helperProfile();
    const bool canUseCacheFriendly =
        !mOverflowRetryPending &&
        !AiCliSubscriptionBackend::isCliProvider(activeProf.provider) &&
        compactProfile.provider == activeProf.provider &&
        compactProfile.model == activeProf.model;
    const QJsonArray reqMessages = canUseCacheFriendly
        ? AiContextCompactor::buildCacheFriendlyCompactionRequest(mMessages, keepTail, &splitIdx)
        : AiContextCompactor::buildSemanticCompactionRequest(mMessages, keepTail, &splitIdx);
    const QJsonArray compactTools = canUseCacheFriendly ? activeToolsForCurrentTurn() : QJsonArray();
    if (reqMessages.isEmpty() || splitIdx <= 2) {
        if (resumeChatAfter) {
            // Fallback straight to request if nothing splittable
            const auto profile = currentProfile();
            const QJsonArray tools = activeToolsForCurrentTurn();
            AiChatOptions opts;
            opts.enableStreaming = mEnableStreaming;
            opts.enablePromptCaching = mEnablePromptCaching;
            opts.reasoningEffort = mReasoningFallbackPending ? AiReasoningEffort::Auto : mReasoningEffort;
            opts.maxOutputTokens = profile.maxOutputTokens;
            QJsonArray outboundMsgs;
            bool usedMask = false;
            if (!prepareProtectedOutbound(QStringLiteral("chat"), profile, mMessages, 0, outboundMsgs, opts, &usedMask, true)) {
                return;
            }
            mCurrentRequestMasked = usedMask;
            mLlmClient->sendChat(profile, outboundMsgs, tools, opts);
        } else {
            appendSystemNote(tr("Контекст диалога ещё недостаточно велик для семантического сжатия."));
        }
        return;
    }

    mPendingCompactSplitIndex = splitIdx;
    mPendingCompactTokensBefore = AiContextCompactor::estimateMessagesTokens(mMessages, mLastPromptTokens, mMsgCountAtLastPrompt);
    mPendingCompactResumeChat = resumeChatAfter;
    mPendingCompactUserInitiated = userInitiated;

    if (!mBusy) setBusy(true);
    setBusyPhase(tr("🗜 Интеллектуальное сжатие контекста (сохранение ID, цифр и фактов)..."));

    compactProfile.temperature = 0.1;
    AiChatOptions opts;
    opts.enableStreaming = false;
    opts.enablePromptCaching = canUseCacheFriendly ? mEnablePromptCaching : false;
    opts.reasoningEffort = AiReasoningEffort::Off;
    opts.maxOutputTokens = 2500;
    opts.requestPurpose = QStringLiteral("compaction");
    QJsonArray outboundCompact;
    bool usedMask = false;
    if (AiPrivacyShield::isLocalPilotProfile() ||
        !prepareProtectedOutbound(QStringLiteral("compaction"), compactProfile, reqMessages, 0, outboundCompact, opts, &usedMask, false)) {
        // Privacy policy blocked helper model -> safely compact locally with zero network traffic!
        onSemanticCompactionFinished(AiLlmResponse{false, QStringLiteral("Privacy blocked"), {}, {}, {}, {}});
        return;
    }
    mCompactRequestMasked = usedMask;
    mCompactClient->sendChat(compactProfile, outboundCompact, compactTools, opts);
}

void AiChatSessionPane::onSemanticCompactionFinished(const AiLlmResponse &response)
{
    const int splitIdx = mPendingCompactSplitIndex;
    const int beforeTok = mPendingCompactTokensBefore;
    const bool resumeAfter = mPendingCompactResumeChat;
    mPendingCompactSplitIndex = -1;
    mPendingCompactResumeChat = false;

    if (splitIdx <= 2 || splitIdx >= mMessages.size()) {
        if (!resumeAfter) {
            setBusy(false);
            updateIdleStatusLabel();
        }
        return;
    }

    if (response.usage.promptTokens > 0 || response.usage.completionTokens > 0) {
        mSessionPromptTokens += response.usage.promptTokens;
        mSessionCompletionTokens += response.usage.completionTokens;
        if (response.usage.costUsd >= 0.0) {
            mSessionCostUsd += response.usage.costUsd;
            mHasCostInfo = true;
        }
    }

    bool compactedOk = false;
    bool usedLlmSummary = false;
    const QString compactContent = mCompactRequestMasked ? mDlpVault.unmaskText(response.content) : response.content;
    mCompactRequestMasked = false;
    if (response.ok && response.toolCalls.isEmpty() && compactContent.trimmed().size() >= 80 &&
        !AiContextCompactor::looksLikeLeakedReasoning(compactContent)) {
        mMessages = AiContextCompactor::applySemanticSummary(mMessages, splitIdx, compactContent);
        compactedOk = true;
        usedLlmSummary = true;
    } else {
        compactedOk = AiContextCompactor::applyDeterministicFallbackDigest(mMessages, mOverflowRetryPending ? 6 : 8);
    }

    if (compactedOk) {
        mLastPromptTokens = 0;
        mMsgCountAtLastPrompt = 0;
        resetCliSessionState();
        const int afterTok = AiContextCompactor::estimateMessagesTokens(mMessages);
        appendSystemNote(
            usedLlmSummary
                ? tr("🗜 Контекст интеллектуально сжат через модель: ~%1k → ~%2k ток. "
                     "(сохранены все ID, цифры, замечания, решения и список прочитанных документов).")
                      .arg(QString::number(beforeTok / 1000.0, 'f', 1),
                           QString::number(afterTok / 1000.0, 'f', 1))
                : tr("🗜 Контекст сжат локально (резервный режим с сохранением ID и прочитанных документов): ~%1k → ~%2k ток.")
                      .arg(QString::number(beforeTok / 1000.0, 'f', 1),
                           QString::number(afterTok / 1000.0, 'f', 1)));
        saveCurrentSession();
    }

    if (resumeAfter && mBusy) {
        const auto profile = currentProfile();
        // Cold stateless CLI subscription invocations (e.g. codex exec --ephemeral) re-send history on every turn:
    // keep stale large tool outputs pruned aggressively to protect quota.
    if (AiCliSubscriptionBackend::isCliProvider(profile.provider)) {
        const AiPruneStats cliT1 = AiContextCompactor::applyTier1SurgicalPrune(mMessages, 6);
        if (cliT1.changed) {
            mLastPromptTokens = 0;
            mMsgCountAtLastPrompt = 0;
        }
    }

    mLastRequestHadImages = false;
        for (const QJsonValue &mv : mMessages) {
            if (mv.toObject().value("content").isArray()) {
                mLastRequestHadImages = true;
                break;
            }
        }
        mStreamingBuffer.clear();
        mStreamingReasoningBuffer.clear();
        removeStreamingPreviewTail();
        setBusyPhase(mAgentStepCount == 0
            ? tr("Ожидание ответа ИИ...")
            : tr("Анализ собранных данных… (цикл %1)").arg(mAgentStepCount + 1));
        const QJsonArray tools = activeToolsForCurrentTurn();
        AiChatOptions opts;
        opts.enableStreaming = mEnableStreaming;
        opts.enablePromptCaching = mEnablePromptCaching;
        opts.reasoningEffort = mReasoningFallbackPending ? AiReasoningEffort::Auto : mReasoningEffort;
        opts.maxOutputTokens = profile.maxOutputTokens;
        QJsonArray outboundMsgs;
        bool usedMask = false;
        if (!prepareProtectedOutbound(QStringLiteral("chat"), profile, mMessages, 0, outboundMsgs, opts, &usedMask, true)) {
            return;
        }
        mCurrentRequestMasked = usedMask;
        mLlmClient->sendChat(profile, outboundMsgs, tools, opts);
    } else {
        setBusy(false);
        updateIdleStatusLabel();
    }
}

void AiChatSessionPane::applyStatusLabelStyle(int contextPercent)
{
    if (!mStatusLabel) return;
    const bool dark = isDarkTheme();
    if (contextPercent >= AiContextCompactor::kTier2ThresholdPercent) {
        mStatusLabel->setTextStyle(
            dark ? QColor(QStringLiteral("#f87171")) : QColor(QStringLiteral("#d32f2f")), 8.0, true, false);
    } else if (contextPercent >= AiContextCompactor::kTier1ThresholdPercent) {
        mStatusLabel->setTextStyle(
            dark ? QColor(QStringLiteral("#fb923c")) : QColor(QStringLiteral("#e65100")), 8.0, true, false);
    } else {
        mStatusLabel->setTextStyle(
            dark ? QColor(QStringLiteral("#94a3b8")) : QColor(QStringLiteral("#64748b")), 8.0, false, false);
    }
}

void AiChatSessionPane::refreshContextBudgetIndicator()
{
    if (!mAgentTelemetryBar) {
        return;
    }
    const auto profile = currentProfile();
    const int ctxWindow = AiLlmClient::effectiveContextWindow(profile);
    const QJsonArray tools = activeToolsForCurrentTurn();
    const AiMeasuredContextBudget budget =
        AiContextBudgetManager::measureBudget(effectiveSystemPrompt(), tools, mMessages, ctxWindow);
    mAgentTelemetryBar->updateContextBudget(budget);
}

void AiChatSessionPane::updateIdleStatusLabel()
{
    refreshContextBudgetIndicator();
    if (!mStatusLabel || mBusy) return;
    const auto profile = currentProfile();
    const int ctxWindow = AiLlmClient::effectiveContextWindow(profile);
    const AiContextUsage usage = AiContextCompactor::assessUsage(mMessages, ctxWindow, mLastPromptTokens, mMsgCountAtLastPrompt);

    auto fmtK = [](int tok) -> QString {
        if (tok >= 1000000) return QString::number(tok / 1000000.0, 'f', 1) + QStringLiteral("M");
        if (tok >= 1000) return QString::number(tok / 1000.0, 'f', tok >= 100000 ? 0 : 1) + QStringLiteral("k");
        return QString::number(tok);
    };

    const bool exact = (mLastPromptTokens > 0);
    QStringList parts;
    parts << tr("Готов · %1%2/%3 (%4%)")
                 .arg(exact ? QString() : QStringLiteral("~"),
                      fmtK(usage.estimatedTokens),
                      fmtK(usage.contextWindowTokens))
                 .arg(usage.percent);
    if (mSessionCachedTokens > 0 && mSessionPromptTokens > 0) {
        const int pct = qBound(1, (mSessionCachedTokens * 100) / mSessionPromptTokens, 99);
        parts << tr("кэш %1%").arg(pct);
    }
    if (mHasCostInfo && mSessionCostUsd > 0.0) {
        parts << QString("$%1").arg(mSessionCostUsd, 0, 'f', mSessionCostUsd < 0.01 ? 4 : 3);
    }

    // Subtle color indicator when approaching compaction thresholds (always compact 8pt)
    mLastStatusContextPercent = usage.percent;
    applyStatusLabelStyle(usage.percent);

    mStatusLabel->setText(parts.join(QStringLiteral(" · ")));
    mStatusLabel->setToolTip(
        tr("Окно контекста модели (%1): %2 / %3 токенов (%4%)\n"
           "• До 70% — контекст хранится полностью без сжатия (сохраняется Prompt Cache)\n"
           "• 70–82% — очистка только старых картинок и шумных поисков (документы не трогаются)\n"
           "• Свыше 82% — умное LLM-сжатие с сохранением всех ID, цифр и замечаний\n\n"
           "Всего за сессию:\n• Вход: %5 ток. (из кэша: %6)\n• Выход: %7 ток.%8")
            .arg(profile.contextWindowTokens > 0 ? tr("задано вручную") : tr("авто по модели"))
            .arg(usage.estimatedTokens)
            .arg(usage.contextWindowTokens)
            .arg(usage.percent)
            .arg(mSessionPromptTokens)
            .arg(mSessionCachedTokens)
            .arg(mSessionCompletionTokens)
            .arg(mHasCostInfo ? tr("\n• Стоимость: $%1").arg(mSessionCostUsd, 0, 'f', 4) : QString()));
}

void AiChatSessionPane::setBusy(bool busy)
{
    const bool wasBusy = mBusy;
    mBusy = busy;
    mSendBtn->setEnabled(!busy);
    mSendBtn->setVisible(!busy);
    mStopBtn->setEnabled(busy);
    mStopBtn->setVisible(busy);
    if (mActivityBar) {
        mActivityBar->setVisible(busy);
    }
    if (busy) {
        mHasLastError = false;
        mLastSpinnerEmitSec = -1;
        mLastThinkingPreviewLen = -1;
        mCachedThinkingPreviewFlat.clear();
        applyStatusLabelStyle(0);
        mSpinnerFrame = 0;
        mBusyElapsed.start();
        if (mActivityProgress) {
            mActivityProgress->resetPhase();
        }
        if (mBusyPhase.isEmpty()) {
            mBusyPhase = tr("Ожидание ответа ИИ");
        }
        onSpinnerTick();
        if (mSpinnerTimer && !mSpinnerTimer->isActive()) {
            mSpinnerTimer->start();
        }
    } else {
        if (mSpinnerTimer && mSpinnerTimer->isActive()) {
            mSpinnerTimer->stop();
        }
        mLastThinkingPreviewLen = -1;
        mCachedThinkingPreviewFlat.clear();
        if (mActivityThinkingLabel) {
            mActivityThinkingLabel->clear();
            mActivityThinkingLabel->setVisible(false);
        }
        mBusyPhase.clear();
        mLastSpinnerEmitSec = -1;
        if (wasBusy && !mIsActiveInView && hasUserMessages()) {
            mHasUnreadUpdate = true;
        }
        if (wasBusy && !mActiveScheduleRunId.isEmpty()) {
            const QString schedId = mActiveScheduleRunId;
            mActiveScheduleRunId.clear();
            emit scheduledRunFinished(schedId, mCurrentSessionId, !mHasLastError, lastAssistantPreviewText());
        }
        updateIdleStatusLabel();
    }
    updateStagingBar();
    emit statusChanged(mCurrentSessionId);
}

void AiChatSessionPane::setBusyPhase(const QString &phase)
{
    if (mBusyPhase == phase) return;
    mBusyPhase = phase;
    if (mBusy) {
        onSpinnerTick();
        emit statusChanged(mCurrentSessionId);
    }
}

void AiChatSessionPane::onSpinnerTick()
{
    static const QStringList kFrames{
        QStringLiteral("⠋"), QStringLiteral("⠙"), QStringLiteral("⠹"), QStringLiteral("⠸"),
        QStringLiteral("⠼"), QStringLiteral("⠴"), QStringLiteral("⠦"), QStringLiteral("⠧"),
        QStringLiteral("⠇"), QStringLiteral("⠏")
    };
    const QString &frame = kFrames[mSpinnerFrame % kFrames.size()];
    mSpinnerFrame = (mSpinnerFrame + 1) % kFrames.size();

    const qint64 secs = mBusyElapsed.isValid() ? (mBusyElapsed.elapsed() / 1000) : 0;
    const QString elapsedStr = secs >= 60
        ? tr("%1 мин %2 с").arg(secs / 60).arg(secs % 60)
        : tr("%1 с").arg(secs);

    if (isVisible()) {
        const QString phase = mBusyPhase.isEmpty() ? tr("Ожидание ответа ИИ") : mBusyPhase;
        if (mActivityLabel) {
            mActivityLabel->setText(QString("%1 %2 · %3").arg(frame, phase, elapsedStr));
        }
        if (mActivityThinkingLabel) {
            if (!mStreamingReasoningBuffer.isEmpty() && mStreamingBuffer.isEmpty()) {
                if (mStreamingReasoningBuffer.size() != mLastThinkingPreviewLen) {
                    mLastThinkingPreviewLen = mStreamingReasoningBuffer.size();
                    QString flat = mStreamingReasoningBuffer.right(360).simplified();
                    if (mCurrentRequestMasked) {
                        flat = mDlpVault.unmaskText(flat);
                    }
                    mCachedThinkingPreviewFlat = flat;
                }
                mActivityThinkingLabel->setText(mCachedThinkingPreviewFlat);
                if (!mActivityThinkingLabel->isVisible()) {
                    mActivityThinkingLabel->setVisible(true);
                }
            } else if (mActivityThinkingLabel->isVisible()) {
                mActivityThinkingLabel->setVisible(false);
            }
        }
        if (mStatusLabel) {
            mStatusLabel->setText(QString("%1 %2").arg(frame, elapsedStr));
        }
    }
    if (secs != mLastSpinnerEmitSec) {
        mLastSpinnerEmitSec = secs;
        emit statusChanged(mCurrentSessionId);
    }
}


void AiChatSessionPane::maybeTriggerBackgroundKnowledgeUpdate(const QString &assistantReply)
{
    if (AiPrivacyShield::isLocalPilotProfile()) {
        return;
    }
    if (!mAutoUpdateProjectKnowledge || !mBgKbClient || !mService) {
        return;
    }
    if (mKbUpdatedThisTurn || !mHadSubstantiveProjectReadThisTurn) {
        return;
    }
    if (mBgKbClient->isBusy()) {
        return;
    }

    const int targetProjectId = (mLastTurnProjectId > 0) ? mLastTurnProjectId : mCurrentSessionProjectId;
    if (targetProjectId <= 0) {
        return;
    }

    const QString replyTrimmed = assistantReply.trimmed();
    if (replyTrimmed.size() < 180) {
        return;
    }

    const QString lastUserText = mLastTurnUserText;
    QPointer<AiChatSessionPane> guard(this);
    AiSessionStore::loadProjectKnowledgeAsync(targetProjectId,
        [guard, targetProjectId, replyTrimmed, lastUserText](const AiProjectKnowledgeRecord &kb) {
            if (!guard || !guard->mBgKbClient || guard->mBgKbClient->isBusy()) return;
            const QString existingMd = kb.exists ? kb.contentMd.trimmed() : QString();
            const QString projLabel = formatProjectLabel(targetProjectId);
            const QString sysPrompt = QStringLiteral(
                "Ты — фоновый редактор общей командной базы знаний проекта (PROJECT.md) в инженерной системе %1.\n"
                "Твоя единственная задача — определить, появились ли в последнем анализе НОВЫЕ важные долгоживущие факты о проекте, "
                "которых ЕЩЁ НЕТ в существующей базе знаний.\n\n"
                "ЧТО МОЖНО ДОБАВЛЯТЬ (только проверенные факты из анализа, 3–12 коротких маркированных пунктов):\n"
                "- ключевые реквизиты, параметры объекта, принятые шифры, стадии, состав основных разделов/томов;\n"
                "- главные технические характеристики и решения (мощности, нагрузки, сети, категории, ТЭП);\n"
                "- критичные требования заказчика/экспертизы, проблемные ТУ и согласующие органы, ключевые ограничения и сроки;\n"
                "- системные риски и принятые инженерные договорённости.\n\n"
                "ЧТО НЕЛЬЗЯ ДОБАВЛЯТЬ:\n"
                "- факты, которые уже есть в текущей базе знаний (никаких дублей!);\n"
                "- разовые мелкие опечатки, черновые вычисления, списки всех чертежей/писем/задач целиком, общие фразы.\n\n"
                "СТРОГИЙ ФОРМАТ ОТВЕТА:\n"
                "- Если НОВЫХ важных долгоживущих фактов НЕТ — ответь строго одним словом: NO_UPDATE\n"
                "- Если есть — верни ТОЛЬКО чистые пункты Markdown на русском (без вступлений, без заголовка документа, без тройных кавычек ```), "
                "максимум 15 строк, чистым инженерным языком без имён таблиц БД и внутренних переменных.").arg(AiHostRegistry::identity().productName);

            const QString userPrompt = QStringLiteral(
                "Проект: %1\n\n"
                "=== ТЕКУЩАЯ БАЗА ЗНАНИЙ ПРОЕКТА ===\n%2\n\n"
                "=== ЗАПРОС ИНЖЕНЕРА ===\n%3\n\n"
                "=== ИТОГ АНАЛИЗА ИИ ===\n%4")
                .arg(projLabel,
                     existingMd.isEmpty() ? QStringLiteral("(пока пустая)") : existingMd.left(6000),
                     lastUserText.left(1200),
                     replyTrimmed.left(8000));

            QJsonArray bgMessages;
            bgMessages.append(QJsonObject{{"role", "system"}, {"content", sysPrompt}});
            bgMessages.append(QJsonObject{{"role", "user"}, {"content", userPrompt}});

            AiProviderProfile bgProfile = guard->helperProfile();
            bgProfile.temperature = 0.1;
            AiChatOptions bgOpts;
            bgOpts.enableStreaming = false;
            bgOpts.enablePromptCaching = false;
            bgOpts.maxOutputTokens = 1500;

            QJsonArray outboundBg;
            bool usedMask = false;
            if (!guard->prepareProtectedOutbound(QStringLiteral("bg_kb"), bgProfile, bgMessages, targetProjectId, outboundBg, bgOpts, &usedMask, false)) {
                return;
            }
            guard->mBgKbRequestMasked = usedMask;
            guard->mBgKbProjectId = targetProjectId;
            guard->mBgKbClient->sendChat(bgProfile, outboundBg, QJsonArray(), bgOpts);
        });
}

void AiChatSessionPane::onBgKnowledgeFinished(const AiLlmResponse &response)
{
    const int pid = mBgKbProjectId;
    const bool wasMasked = mBgKbRequestMasked;
    mBgKbProjectId = 0;
    mBgKbRequestMasked = false;

    if (!response.ok || pid <= 0 || !mService) {
        return; // Silent background helper: never interrupt or show red errors in the chat
    }

    QString md = (wasMasked ? mDlpVault.unmaskText(response.content) : response.content).trimmed();
    // Strip accidental markdown code fences if a model wraps its response
    if (md.startsWith(QStringLiteral("```"))) {
        const int nl = md.indexOf('\n');
        if (nl >= 0) md = md.mid(nl + 1);
        if (md.endsWith(QStringLiteral("```"))) md.chop(3);
        md = md.trimmed();
    }

    if (md.size() < 30) {
        return;
    }
    const QString upperHead = md.left(24).toUpper();
    if (upperHead.contains(QStringLiteral("NO_UPDATE")) || upperHead.contains(QStringLiteral("NO UPDATE"))) {
        return;
    }

    const QJsonObject res = mService->executeTool(
        QStringLiteral("update_project_knowledge"),
        QJsonObject{
            {"project_id", pid},
            {"content_md", md},
            {"mode", QStringLiteral("append")}
        });

    if (res.value("ok").toBool()) {
        const QJsonObject rObj = res.value("result").toObject();
        if (rObj.value("saved").toBool()) {
            const int ver = rObj.value("version_num").toInt(1);
            mInjectedKnowledgeProjects.insert(pid);
            appendSystemNote(tr("🧠 База знаний <a href=\"vproject://knowledge/%1\">проекта #%1</a> автоматически дополнена в фоне (v%2).")
                                 .arg(pid)
                                 .arg(ver));
            saveCurrentSession();
        }
    }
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
    if (!mMessages.isEmpty() && mMessages[0].toObject().value("role").toString() == QLatin1String("system")) {
        mMessages[0] = QJsonObject{{"role", "system"}, {"content", effectiveSystemPrompt()}};
        mLastPromptTokens = 0;
        mMsgCountAtLastPrompt = 0;
    }
    updateAttachmentsBar();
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
    return mInputEdit && !mInputEdit->toPlainText().trimmed().isEmpty();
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

QJsonObject AiChatSessionPane::runProjectTeamSession(const QString &userGoal, const QString &explicitTwinPath)
{
    if (mBusy || (mLlmClient && mLlmClient->isBusy())) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), tr("Чат уже выполняет другую задачу.")}
        };
    }

    const QString goal = userGoal.trimmed().isEmpty()
        ? QStringLiteral(
              "Выполни сквозную междисциплинарную проверку проекта по Project Twin (АР, КР, ЭОМ/ОВ/ВК, Нормоконтроль): "
              "проверь согласованность разделов, ключевые инженерные расчёты и статус синхронизации.")
        : userGoal.trimmed();

    QString twinPath = explicitTwinPath.trimmed();
    QString folderPath;
    if (!mAttachedLocalFolders.isEmpty()) {
        folderPath = mAttachedLocalFolders.first();
    }
    if (twinPath.isEmpty()) {
        for (const QString &dir : mAttachedLocalFolders) {
            const QString found = AiProjectTwinSync::findProjectTwinInFolder(dir, true);
            if (!found.isEmpty()) {
                twinPath = found;
                folderPath = dir;
                break;
            }
        }
    }
    if (twinPath.isEmpty()) {
        for (const QString &fp : mAttachedLocalFiles) {
            const QString nameLow = QFileInfo(fp).fileName().toLower();
            if (nameLow.contains(QLatin1String("project_twin")) && nameLow.endsWith(QLatin1String(".json"))) {
                twinPath = fp;
                break;
            }
        }
    }
    if (twinPath.isEmpty()) {
        const QString msg = tr("Для запуска режима «Проектная команда» прикрепите папку проекта с <code>project_twin.json</code> (или сам файл <code>project_twin.json</code>).");
        appendSystemNote(msg, true);
        const QString plainErr = QStringLiteral("Не найден project_twin.json в прикреплённых папках или файлах.");
        mLastProjectTeamReport = QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), plainErr}};
        return mLastProjectTeamReport;
    }

    if (mProfiles.isEmpty() && !mCustomCoreTransport) {
        appendSystemNote(tr(
            "Не добавлено ни одного профиля модели. Откройте <b>Настройки → «+ Добавить»</b> для запуска режима «Проектная команда»."), true);
        emit settingsRequested(0);
        const QString plainErr = QStringLiteral("Не настроен профиль модели для запуска «Проектной команды».");
        mLastProjectTeamReport = QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), plainErr}};
        return mLastProjectTeamReport;
    }

    mHasLastError = false;
    appendUserOrAssistantMessage(tr("Инженер"), true, QStringLiteral("👥 **[Проектная команда]** %1").arg(goal));
    mMessages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), goal}});
    mLastTurnUserText = goal;

    mActiveProjectTeamCancelFlag = std::make_shared<std::atomic_bool>(false);
    setBusy(true);
    setBusyPhase(tr("👥 ГИП: декомпозиция задачи поверх project_twin.json…"));

    const AiProviderProfile profile = currentProfile();
    AiProjectTeamRequest req;
    req.userGoal = goal;
    req.twinFilePath = twinPath;
    req.projectFolderPath = folderPath;
    req.profile = profile;
    req.totalBudget.maxModelRequests = 24;
    req.totalBudget.maxToolCalls = 48;
    req.perSpecialistBudget.maxModelRequests = 4;
    req.perSpecialistBudget.maxToolCalls = 8;
    req.perSpecialistContextWindowTokens = qMax(16384, profile.contextWindowTokens > 0 ? profile.contextWindowTokens : 32768);
    req.cancelToken = mActiveProjectTeamCancelFlag;

    std::shared_ptr<IAiModelTransport> tx = mCustomCoreTransport
        ? mCustomCoreTransport
        : std::make_shared<AiProtectedChatTransport>(this);

    QPointer<AiChatSessionPane> selfGuard(this);
    QList<AiProjectTeamTaskSpec> livePlan;
    QSet<QString> doneTaskIds;
    QSet<QString> failedTaskIds;

    auto makeTeamPlanJson = [&]() -> QJsonObject {
        QJsonArray stepsArr;
        for (const AiProjectTeamTaskSpec &t : livePlan) {
            QString st = QStringLiteral("pending");
            if (doneTaskIds.contains(t.taskId)) st = QStringLiteral("done");
            else if (failedTaskIds.contains(t.taskId)) st = QStringLiteral("failed");
            stepsArr.append(QJsonObject{
                {QStringLiteral("step_id"), t.taskId},
                {QStringLiteral("title"), t.title},
                {QStringLiteral("status"), st}
            });
        }
        return QJsonObject{
            {QStringLiteral("completed_count"), doneTaskIds.size()},
            {QStringLiteral("incomplete_count"), qMax(0, livePlan.size() - doneTaskIds.size())},
            {QStringLiteral("steps"), stepsArr}
        };
    };

    AiProjectTeamCallbacks callbacks;
    callbacks.onPlanReady = [&](const QList<AiProjectTeamTaskSpec> &plan, const QString &) {
        livePlan = plan;
        if (!selfGuard) return;
        if (selfGuard->mAgentTelemetryBar) {
            selfGuard->mAgentTelemetryBar->updateDependencyPlan(makeTeamPlanJson());
            selfGuard->mAgentTelemetryBar->updateRunnerState(tr("👥 План ГИП (%1 разд.)").arg(plan.size()), true);
        }
    };
    callbacks.onSpecialistStarted = [&](const AiProjectTeamTaskSpec &task, int idx, int total) {
        if (!selfGuard) return;
        const QString disp = AiSpecialistProposal::roleDisplayName(task.role);
        selfGuard->setBusyPhase(tr("👥 [%1/%2] %3 (%4)…").arg(idx + 1).arg(total).arg(disp, task.disciplineCode));
        if (selfGuard->mAgentTelemetryBar) {
            selfGuard->mAgentTelemetryBar->updateSpecialistStarted(disp, task.title);
        }
    };
    callbacks.onSpecialistCompleted = [&](const AiProjectTeamTaskSpec &task, const AiSpecialistProposal &prop, int, int) {
        if (prop.ok) doneTaskIds.insert(task.taskId);
        else failedTaskIds.insert(task.taskId);
        if (!selfGuard) return;
        if (selfGuard->mAgentTelemetryBar) {
            selfGuard->mAgentTelemetryBar->updateDependencyPlan(makeTeamPlanJson());
            selfGuard->mAgentTelemetryBar->updateSpecialistCompleted(prop.toJson());
        }
    };

    const AiProjectTeamReport report = AiSpecialistDelegator().runProjectTeam(req, mService, tx, nullptr, callbacks);
    mActiveProjectTeamCancelFlag.reset();

    if (!selfGuard) {
        return report.toJson();
    }

    mLastProjectTeamReport = report.toJson();
    if (report.budgetAfter.usedTotalTokens > 0) {
        mSessionPromptTokens += report.budgetAfter.usedTotalTokens;
    }
    if (report.budgetAfter.usedCostUsd > 0.0) {
        mSessionCostUsd += report.budgetAfter.usedCostUsd;
        mHasCostInfo = true;
    }

    if (!report.finalSummaryMarkdown.trimmed().isEmpty()) {
        appendUserOrAssistantMessage(tr("ГИП (Проектная команда)"), false, report.finalSummaryMarkdown);
        mMessages.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), report.finalSummaryMarkdown}
        });
    }

    if (report.cancelled) {
        appendSystemNote(tr("Режим «Проектная команда» отменён."), false);
    } else if (!report.ok && report.completedDisciplines == 0) {
        mHasLastError = true;
        appendSystemNote(tr("Ошибка режима «Проектная команда»: %1").arg(report.error.toHtmlEscaped()), true);
    }

    if (mAgentTelemetryBar) {
        mAgentTelemetryBar->updateRunnerState(
            report.ok ? tr("Готов (Команда %1/%2)").arg(report.completedDisciplines).arg(report.plan.size())
                      : tr("Команда: ошибка"),
            true);
    }

    setBusy(false);
    refreshContextBudgetIndicator();
    updateIdleStatusLabel();
    scheduleSessionSave(60);
    return mLastProjectTeamReport;
}
