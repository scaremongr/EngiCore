#include "AiChatSessionPane.h"
#include "AiQualityBar.h"
#include "AiQualityObserver.h"
#include "AiChatSessionPaneInternal.h"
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
#include "AiFileBoundaryPolicy.h"
#include "AiEvalDialog.h"
#include "AiHostBridge.h"
#include "AiIfc3dViewerWidget.h"
#include "AiImageViewerDialog.h"
#include "AiMarkdownViewer.h"
#include "AiOfficeStudioWidget.h"
#include "AiPlanReviewDialog.h"
#include "AiRuntimeTelemetry.h"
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
#include <QThreadPool>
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
#include <QElapsedTimer>
#include <QTimer>
#include <QToolButton>
#include <QUrlQuery>
#include <QUuid>
#include <QVBoxLayout>

#include <cmath>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
#endif

using namespace AiChatPaneInternal;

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

bool isReadOnlyDiagnosticRenderTool(const QString &toolName)
{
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
    return kReadOnlyInspectRenderTools.contains(toolName);
}

/// A tool that writes nothing returns the path it was given. That file is the source, not a result.
void markInputFiles(const QString &toolName, const QJsonObject &args, QList<AiChatFileCard> &files)
{
    if (files.isEmpty() || (AiToolAccessPolicy::evaluateEffects(toolName, args)
                             & (AiToolEffect::ExportFile | AiToolEffect::MutateProject))) return;
    QSet<QString> given;
    for (const QJsonValue &v : args) {
        if (v.isString()) given.insert(QDir::cleanPath(v.toString().trimmed()).toLower());
        for (const QJsonValue &x : v.toArray()) if (x.isString()) given.insert(QDir::cleanPath(x.toString().trimmed()).toLower());
    }
    for (AiChatFileCard &fc : files) fc.isInput = given.contains(QDir::cleanPath(fc.filePath).toLower());
}
} // namespace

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
        bool outboundAllowed = false;
        {
            AiScopedGuiOperation guiOp(QStringLiteral("prepare_outbound_dlp"));
            outboundAllowed = mPane->prepareProtectedOutbound(QStringLiteral("chat"),
                                                              req.profile,
                                                              req.messages,
                                                              /*extraProjectId=*/0,
                                                              outboundMsgs,
                                                              opts,
                                                              &usedMask,
                                                              /*showBlockInChat=*/true);
        }
        if (!outboundAllowed) {
            AiLlmResponse blockedResp;
            blockedResp.ok = false;
            blockedResp.error = QStringLiteral("Исходящий запрос отклонён политикой безопасности.");
            if (onFinished) onFinished(QStringLiteral("blocked_") + req.requestId, blockedResp);
            return;
        }

        const bool allowCliSession =
            mAllowStatefulCliResume && !req.requestId.startsWith(QLatin1String("spec_"));
        if (allowCliSession) {
            mPane->prepareCliStatefulResume(req.profile, outboundMsgs, req.tools, opts);
        }
        const int outboundCount = outboundMsgs.size();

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
        auto finishConn = std::make_shared<QMetaObject::Connection>();
        auto activeState = std::make_shared<ActiveRequest>();
        activeState->requestId = req.requestId;
        activeState->onFinished = onFinished;
        activeState->deltaConn = deltaConn;
        activeState->reasonConn = reasonConn;
        activeState->toolStartConn = toolStartConn;
        mActiveReq = activeState;

        const auto stripImagesFromOutbound = [](QJsonArray &msgs) -> bool {
            bool changed = false;
            for (int i = 0; i < msgs.size(); ++i) {
                QJsonObject msg = msgs.at(i).toObject();
                if (!msg.value(QStringLiteral("content")).isArray()) continue;
                const QJsonArray parts = msg.value(QStringLiteral("content")).toArray();
                QJsonArray kept;
                bool msgChanged = false;
                for (const QJsonValue &pv : parts) {
                    const QJsonObject po = pv.toObject();
                    if (po.value(QStringLiteral("type")).toString() == QLatin1String("image_url")) {
                        msgChanged = true;
                        changed = true;
                        kept.append(QJsonObject{
                            {QStringLiteral("type"), QStringLiteral("text")},
                            {QStringLiteral("text"), QStringLiteral("[Превью скрыто: провайдер/модель отклонил формат изображения]")}
                        });
                    } else {
                        kept.append(pv);
                    }
                }
                if (msgChanged) {
                    msg.insert(QStringLiteral("content"), kept);
                    msgs[i] = msg;
                }
            }
            return changed;
        };

        auto visionRetried = std::make_shared<bool>(false);
        auto outboundCopy = std::make_shared<QJsonArray>(outboundMsgs);
        auto dispatchAttempt = std::make_shared<std::function<void(const QJsonArray &)>>();
        *dispatchAttempt = [this, activeState, paneGuard, finishConn, deltaConn, reasonConn, toolStartConn, onFinished,
                            usedMask, req, profCopy, allowCliSession, opts, outboundCount, visionRetried,
                            outboundCopy, stripImagesFromOutbound, dispatchAttempt](const QJsonArray &msgsToSend) {
            if (*finishConn) {
                QObject::disconnect(*finishConn);
            }
            *finishConn = QObject::connect(
                mPane->mLlmClient, &AiLlmClient::chatFinished, mPane.data(),
                [this, activeState, paneGuard, finishConn, deltaConn, reasonConn, toolStartConn, onFinished, usedMask,
                 req, profCopy, allowCliSession, opts, outboundCount, visionRetried, outboundCopy,
                 stripImagesFromOutbound, dispatchAttempt](const AiLlmResponse &resp) {
                    if (!resp.ok && !*visionRetried && paneGuard && !activeState->completed) {
                        const QString errLow = resp.error.toLower();
                        const bool likelyVisionReject =
                            errLow.contains(QLatin1String("image_url")) ||
                            errLow.contains(QLatin1String("vision")) ||
                            errLow.contains(QLatin1String("multimodal")) ||
                            errLow.contains(QLatin1String("does not support image")) ||
                            errLow.contains(QLatin1String("unsupported image")) ||
                            errLow.contains(QLatin1String("invalid image"));
                        QJsonArray retryMsgs = *outboundCopy;
                        if (likelyVisionReject && stripImagesFromOutbound(retryMsgs)) {
                            *visionRetried = true;
                            *outboundCopy = retryMsgs;
                            paneGuard->appendSystemNote(
                                QObject::tr("📷 Провайдер «%1» отклонил вложенные изображения Vision (%2) — повторяю запрос без картинок.")
                                    .arg(profCopy.displayName.toHtmlEscaped(),
                                         resp.error.left(120).toHtmlEscaped()));
                            (*dispatchAttempt)(retryMsgs);
                            return;
                        }
                    }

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
                            allowCliSession && paneGuard->mCliPendingStateful &&
                            paneGuard->mCliPendingResume && !resp.cliUsedResumeFallback;
                        effective.usage = paneGuard->recordTurnUsageAndSecurityAudit(
                            profCopy, resp, isResumedCliTurn, qMax(paneGuard->mMessages.size(), outboundCount));

                        // QUOTA01: commit or invalidate stateful CLI session mirror
                        if (allowCliSession && paneGuard->mCliPendingStateful) {
                            paneGuard->commitCliStatefulResume(resp, outboundCount + 1);
                        }

                        effective = paneGuard->unmaskResponseIfNeeded(effective, usedMask);
                    }
                    const QString rid = QStringLiteral("live_") + (req.requestId.isEmpty()
                        ? QUuid::createUuid().toString(QUuid::Id128).left(12)
                        : req.requestId);
                    if (onFinished) onFinished(rid, effective);
                });
            activeState->finishConn = *finishConn;
            mPane->mLlmClient->sendChat(req.profile, msgsToSend, req.tools, opts);
        };
        (*dispatchAttempt)(outboundMsgs);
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
    flushPendingChatAudit(tr("Прервано пользователем"));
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
    mPendingUncommittedAssistantText.clear();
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
    mPendingUncommittedAssistantText.clear();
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
        QJsonArray pidArrBlocked;
        for (int pid : projectIds) {
            if (pid > 0) pidArrBlocked.append(pid);
        }
        AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
            {QStringLiteral("event_type"), QStringLiteral("policy_blocked")},
            {QStringLiteral("purpose"), purpose},
            {QStringLiteral("decision_code"), sev.decisionCode},
            {QStringLiteral("tier"), sev.providerTier},
            {QStringLiteral("host"), sev.host},
            {QStringLiteral("model"), sev.model},
            {QStringLiteral("project_ids"), pidArrBlocked},
            {QStringLiteral("blocked"), true},
            {QStringLiteral("block_reason"), sev.basis.left(240)},
            {QStringLiteral("details"), QJsonObject{
                {QStringLiteral("basis"), sev.basis},
                {QStringLiteral("provider_name"), profile.displayName}
            }}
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
            QJsonArray pidArrEg;
            for (int pid : projectIds) {
                if (pid > 0) pidArrEg.append(pid);
            }
            AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
                {QStringLiteral("event_type"), QStringLiteral("policy_blocked")},
                {QStringLiteral("purpose"), purpose},
                {QStringLiteral("decision_code"), sev.decisionCode},
                {QStringLiteral("tier"), sev.providerTier},
                {QStringLiteral("host"), sev.host},
                {QStringLiteral("model"), sev.model},
                {QStringLiteral("project_ids"), pidArrEg},
                {QStringLiteral("blocked"), true},
                {QStringLiteral("block_reason"), sev.basis.left(240)},
                {QStringLiteral("details"), QJsonObject{
                    {QStringLiteral("basis"), sev.basis},
                    {QStringLiteral("provider_name"), profile.displayName}
                }}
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
        QJsonArray pidArrFin;
        for (int pid : projectIds) {
            if (pid > 0) pidArrFin.append(pid);
        }
        AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
            {QStringLiteral("event_type"), QStringLiteral("policy_blocked")},
            {QStringLiteral("purpose"), purpose},
            {QStringLiteral("decision_code"), sev.decisionCode},
            {QStringLiteral("tier"), sev.providerTier},
            {QStringLiteral("host"), sev.host},
            {QStringLiteral("model"), sev.model},
            {QStringLiteral("project_ids"), pidArrFin},
            {QStringLiteral("blocked"), true},
            {QStringLiteral("block_reason"), sev.basis.left(240)},
            {QStringLiteral("details"), QJsonObject{
                {QStringLiteral("basis"), sev.basis},
                {QStringLiteral("provider_name"), profile.displayName}
            }}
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

    // Build complete audit event (including unredacted DLP mapping table & user prompt excerpt
    // for the user and administrators in VProject PostgreSQL v_ai_audit_log).
    QString lastUserPromptFull;
    for (int mi = rawMessages.size() - 1; mi >= 0; --mi) {
        const QJsonObject mo = rawMessages.at(mi).toObject();
        if (mo.value(QStringLiteral("role")).toString() != QLatin1String("user")) continue;
        if (mo.value(QStringLiteral("_aicore_vision_turn")).toBool(false)) continue;
        const QJsonValue cv = mo.value(QStringLiteral("content"));
        if (cv.isString()) {
            lastUserPromptFull = cv.toString().trimmed();
        } else if (cv.isArray()) {
            QStringList tparts;
            for (const QJsonValue &pv : cv.toArray()) {
                const QJsonObject po = pv.toObject();
                if (po.value(QStringLiteral("type")).toString() == QLatin1String("text")) {
                    tparts << po.value(QStringLiteral("text")).toString();
                }
            }
            lastUserPromptFull = tparts.join(QLatin1Char('\n')).trimmed();
        }
        if (!lastUserPromptFull.isEmpty()) break;
    }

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
            // Safety fallback: if DLP reported masked occurrences, never drop the mapping table.
            if (stats.maskedOccurrences > 0 && sev.maskMappings.isEmpty()) {
                for (AiDlpMaskMappingEntry entry : snapshot) {
                    entry.occurrences = qMax(1, entry.occurrences);
                    sev.maskMappings.append(entry);
                    sev.categoryCounts[entry.category] = sev.categoryCounts.value(entry.category, 0) + entry.occurrences;
                }
            }
        }
    }
    AiSecurityAuditCenter::instance().recordEvent(sev);

    QJsonArray dlpMappingsArr;
    QStringList dlpPreviewPairs;
    for (const AiDlpMaskMappingEntry &m : sev.maskMappings) {
        dlpMappingsArr.append(QJsonObject{
            {QStringLiteral("original"), m.original},
            {QStringLiteral("token"), m.token},
            {QStringLiteral("category"), m.category},
            {QStringLiteral("count"), m.occurrences}
        });
        if (dlpPreviewPairs.size() < 2) {
            dlpPreviewPairs << QStringLiteral("%1 → %2").arg(m.original.left(32), m.token);
        }
    }
    QJsonObject dlpCatsObj;
    for (auto it = sev.categoryCounts.cbegin(); it != sev.categoryCounts.cend(); ++it) {
        dlpCatsObj.insert(it.key(), it.value());
    }
    QString remoteSummary;
    if (stats.maskedOccurrences > 0) {
        remoteSummary = QStringLiteral("DLP: %1 замен (%2 уник.)").arg(stats.maskedOccurrences).arg(stats.uniqueMaskedItems);
        if (!dlpPreviewPairs.isEmpty()) {
            remoteSummary += QStringLiteral(" · ") + dlpPreviewPairs.join(QStringLiteral(", "));
        }
    } else if (!sev.sourceFiles.isEmpty()) {
        remoteSummary = QStringLiteral("Запрос разрешён (%1 сообщ., %2 КБ) · Файлы: %3")
                            .arg(outboundMessagesOut.size())
                            .arg(qMax<qint64>(1, approxBytes / 1024))
                            .arg(sev.sourceFiles.mid(0, 3).join(QStringLiteral(", ")));
    } else {
        remoteSummary = QStringLiteral("Запрос разрешён (%1 сообщ., %2 КБ)")
                            .arg(outboundMessagesOut.size())
                            .arg(qMax<qint64>(1, approxBytes / 1024));
    }
    if (stats.imagesStripped > 0) {
        remoteSummary += QStringLiteral(" · Vision скрыто: %1").arg(stats.imagesStripped);
    } else if (stats.imagesSent > 0) {
        remoteSummary += QStringLiteral(" · Vision: %1").arg(stats.imagesSent);
    }
    const QJsonObject remoteDetails{
        {QStringLiteral("summary"), remoteSummary},
        {QStringLiteral("basis"), sev.basis},
        {QStringLiteral("provider_name"), profile.displayName},
        {QStringLiteral("user_prompt"), lastUserPromptFull.left(1500)},
        {QStringLiteral("source_files"), QJsonArray::fromStringList(sev.sourceFiles)},
        {QStringLiteral("dlp_mappings"), dlpMappingsArr},
        {QStringLiteral("dlp_categories"), dlpCatsObj},
        {QStringLiteral("outbound_preview"), sev.outboundMaskedPreview.left(4000)},
        {QStringLiteral("images_sent"), stats.imagesSent},
        {QStringLiteral("images_stripped"), stats.imagesStripped},
        {QStringLiteral("zdr_applied"), zdrApplied},
        {QStringLiteral("reasoning_effort"), AiLlmClient::reasoningEffortLabel(mReasoningEffort)},
        {QStringLiteral("economy_mode"), mEconomyMode}
    };

    if (purpose == QLatin1String("chat")) {
        flushPendingChatAudit();
        mPendingChatAudit.active = true;
        mPendingChatAudit.purpose = purpose;
        mPendingChatAudit.profile = profile;
        mPendingChatAudit.projectIds = projectIds;
        mPendingChatAudit.messageCount = outboundMessagesOut.size();
        mPendingChatAudit.payloadBytes = approxBytes;
        mPendingChatAudit.stats = stats;
        mPendingChatAudit.zdrApplied = zdrApplied;
        mPendingChatAudit.summary = remoteSummary;
        mPendingChatAudit.details = remoteDetails;
        mPendingChatAudit.startedAtMs = QDateTime::currentMSecsSinceEpoch();
    } else {
        AiPrivacyShield::appendOutboundAuditEntry(
            purpose, profile, projectIds, outboundMessagesOut.size(), approxBytes,
            stats, zdrApplied, false, remoteSummary, /*recordToSecurityCenter=*/false, remoteDetails);
    }

    if (applyMasking) {
        updatePrivacyBadge();
    }

    const bool hasNewMasked = stats.uniqueMaskedItems > mLastReportedDlpUniqueCount;
    // Pictures cannot be masked. The user who switched masking on has to know that they leave as they are.
    const bool hasNewPictures = applyMasking && stats.imagesSent > mLastReportedUnmaskedImages;
    const bool shouldReport = showBlockInChat && purpose == QLatin1String("chat") &&
        ((mAgentStepCount == 0 && (stats.maskedOccurrences > 0 || stats.imagesStripped > 0)) ||
         hasNewPictures ||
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
        if (hasNewPictures) {
            mLastReportedUnmaskedImages = stats.imagesSent;
            notes << tr("изображений отправлено без обезличивания: <b>%1</b> (текст на них не скрывается, "
                        "запретить отправку можно в настройках конфиденциальности)").arg(stats.imagesSent);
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
    mCliSessionCumulativeCompletionTokens = 0;
    mCliPendingStateful = false;
    mCliPendingResume = false;
    mCliPendingMessageCount = 0;
    mCliPendingProfileFingerprint.clear();
    mCliPendingSyncedToolHashes.clear();
    mCliPendingPrefixHash.clear();
}

void AiChatSessionPane::clearActiveStreamingUiState()
{
    if (mStreamRenderTimer) mStreamRenderTimer->stop();
    removeStreamingPreviewTail();
    mStreamingBuffer.clear();
    mStreamingReasoningBuffer.clear();
    mPendingUncommittedAssistantText.clear();
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;
}

void AiChatSessionPane::prepareCliStatefulResume(const AiProviderProfile &profile,
                                                 const QJsonArray &outboundMsgs,
                                                 const QJsonArray &tools,
                                                 AiChatOptions &opts)
{
    if (!AiCliSubscriptionBackend::isCliProvider(profile.provider)) {
        resetCliSessionState();
        return;
    }
    const QString profileFp = quotaCliProfileFingerprint(profile);
    const int total = outboundMsgs.size();
    const bool sameProfile = (profileFp == mCliSessionProfileFingerprint);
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
}

void AiChatSessionPane::commitCliStatefulResume(const AiLlmResponse &resp, int messageCountUpperBound)
{
    if (!mCliPendingStateful) {
        return;
    }
    if (!resp.ok) {
        resetCliSessionState();
        return;
    }
    if (!resp.cliSessionId.trimmed().isEmpty()) {
        mCliSessionId = resp.cliSessionId.trimmed();
    } else if (mCliPendingResume && !resp.cliUsedResumeFallback) {
        // Remote CLI did not echo the id: keep the known session id for the next resume.
    } else {
        mCliSessionId.clear();
    }
    if (mCliSessionId.isEmpty()) {
        resetCliSessionState();
        return;
    }
    const int bound = qMax(0, messageCountUpperBound);
    mCliSessionProfileFingerprint = mCliPendingProfileFingerprint;
    mCliSessionSyncedToolHashes = mCliPendingSyncedToolHashes;
    mCliSessionLastSyncedMessageCount = qMin(mCliPendingMessageCount + 1, bound);
    mCliSessionHashPrefixCount = qMin(mCliPendingMessageCount, bound);
    mCliSessionPrefixHash = mCliPendingPrefixHash;
    mCliPendingStateful = false;
    mCliPendingResume = false;
    mCliPendingMessageCount = 0;
    mCliPendingProfileFingerprint.clear();
    mCliPendingSyncedToolHashes.clear();
    mCliPendingPrefixHash.clear();
}

void AiChatSessionPane::flushPendingChatAudit(const QString &cancelOrErrorNote)
{
    if (!mPendingChatAudit.active) {
        return;
    }
    PendingChatAudit p = std::move(mPendingChatAudit);
    mPendingChatAudit = PendingChatAudit{};
    if (p.stats.durationMs <= 0 && p.startedAtMs > 0) {
        p.stats.durationMs = static_cast<int>(qMax<qint64>(0, QDateTime::currentMSecsSinceEpoch() - p.startedAtMs));
    }
    if (!cancelOrErrorNote.trimmed().isEmpty()) {
        p.summary = p.summary.isEmpty()
            ? cancelOrErrorNote.trimmed()
            : QStringLiteral("%1 · %2").arg(p.summary, cancelOrErrorNote.trimmed());
        p.details.insert(QStringLiteral("note"), cancelOrErrorNote.trimmed());
    }
    p.details.insert(QStringLiteral("summary"), p.summary);
    p.details.insert(QStringLiteral("duration_ms"), p.stats.durationMs);
    AiPrivacyShield::appendOutboundAuditEntry(
        p.purpose, p.profile, p.projectIds, p.messageCount, p.payloadBytes,
        p.stats, p.zdrApplied, false, p.summary, /*recordToSecurityCenter=*/false, p.details);
}

AiTokenUsage AiChatSessionPane::recordTurnUsageAndSecurityAudit(const AiProviderProfile &profile,
                                                                const AiLlmResponse &resp,
                                                                bool isResumedCliTurn,
                                                                int msgCountSnapshot)
{
    const AiTokenUsage effectiveUsage = AiCliSubscriptionBackend::normalizeTurnUsage(
        profile.provider,
        isResumedCliTurn,
        resp.usage,
        mCliSessionCumulativePromptTokens,
        mCliSessionCumulativeCachedTokens,
        mLastPromptTokens,
        &mCliSessionCumulativeCompletionTokens);
    if (effectiveUsage.promptTokens > 0 || effectiveUsage.completionTokens > 0) {
        if (effectiveUsage.promptTokens > 0) {
            mLastPromptTokens = effectiveUsage.promptTokens;
            mMsgCountAtLastPrompt = msgCountSnapshot;
        }
        mSessionPromptTokens += effectiveUsage.promptTokens;
        mSessionCompletionTokens += effectiveUsage.completionTokens;
        mSessionCachedTokens += effectiveUsage.cachedTokens;
        if (effectiveUsage.costUsd >= 0.0) {
            mSessionCostUsd += effectiveUsage.costUsd;
            mHasCostInfo = true;
        }
    }

    if (mPendingChatAudit.active) {
        PendingChatAudit p = std::move(mPendingChatAudit);
        mPendingChatAudit = PendingChatAudit{};
        p.stats.promptTokens = effectiveUsage.promptTokens;
        p.stats.completionTokens = effectiveUsage.completionTokens;
        if (p.startedAtMs > 0) {
            p.stats.durationMs = static_cast<int>(qMax<qint64>(0, QDateTime::currentMSecsSinceEpoch() - p.startedAtMs));
        }
        p.details.insert(QStringLiteral("cached_tokens"), effectiveUsage.cachedTokens);
        p.details.insert(QStringLiteral("cost_usd"), effectiveUsage.costUsd);
        p.details.insert(QStringLiteral("duration_ms"), p.stats.durationMs);
        p.details.insert(QStringLiteral("response_ok"), resp.ok);
        if (!resp.ok && !resp.error.trimmed().isEmpty()) {
            p.details.insert(QStringLiteral("response_error"), resp.error.trimmed().left(500));
        }
        QString mergedSummary = p.summary;
        if (effectiveUsage.promptTokens > 0 || effectiveUsage.completionTokens > 0) {
            const QString tokPart = QStringLiteral("%1/%2 ток.%3")
                                        .arg(effectiveUsage.promptTokens)
                                        .arg(effectiveUsage.completionTokens)
                                        .arg(effectiveUsage.cachedTokens > 0
                                                 ? QStringLiteral(" (кэш: %1)").arg(effectiveUsage.cachedTokens)
                                                 : QString());
            mergedSummary = mergedSummary.isEmpty() ? tokPart : QStringLiteral("%1 · %2").arg(mergedSummary, tokPart);
        } else if (!resp.ok) {
            const QString errPart = QStringLiteral("ошибка: %1").arg(resp.error.trimmed().left(80));
            mergedSummary = mergedSummary.isEmpty() ? errPart : QStringLiteral("%1 · %2").arg(mergedSummary, errPart);
        }
        p.details.insert(QStringLiteral("summary"), mergedSummary);
        AiPrivacyShield::appendOutboundAuditEntry(
            p.purpose, p.profile, p.projectIds, p.messageCount, p.payloadBytes,
            p.stats, p.zdrApplied, false, mergedSummary, /*recordToSecurityCenter=*/false, p.details);
    } else if (effectiveUsage.promptTokens > 0 || effectiveUsage.completionTokens > 0) {
        QJsonArray pidArr;
        for (int pid : collectInvolvedProjectIds()) {
            if (pid > 0) pidArr.append(pid);
        }
        const QString usageSummary = QStringLiteral("Ответ модели: %1 вх. / %2 вых. ток.%3")
                                         .arg(effectiveUsage.promptTokens)
                                         .arg(effectiveUsage.completionTokens)
                                         .arg(effectiveUsage.cachedTokens > 0
                                                  ? QStringLiteral(" (кэш: %1)").arg(effectiveUsage.cachedTokens)
                                                  : QString());
        const QJsonObject usageDetails{
            {QStringLiteral("summary"), usageSummary},
            {QStringLiteral("provider_name"), profile.displayName},
            {QStringLiteral("cached_tokens"), effectiveUsage.cachedTokens},
            {QStringLiteral("cost_usd"), effectiveUsage.costUsd},
            {QStringLiteral("message_count"), msgCountSnapshot},
            {QStringLiteral("reasoning_effort"), AiLlmClient::reasoningEffortLabel(mReasoningEffort)},
            {QStringLiteral("economy_mode"), mEconomyMode}
        };
        AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
            {QStringLiteral("event_type"), QStringLiteral("llm_usage")},
            {QStringLiteral("purpose"), QStringLiteral("chat_usage")},
            {QStringLiteral("decision_code"), QStringLiteral("response_completed")},
            {QStringLiteral("tier"), AiPrivacyShield::tierCode(AiPrivacyShield::classifyProviderTier(profile))},
            {QStringLiteral("provider"), profile.id},
            {QStringLiteral("host"), QUrl::fromUserInput(profile.baseUrl.trimmed()).host()},
            {QStringLiteral("model"), profile.model},
            {QStringLiteral("project_ids"), pidArr},
            {QStringLiteral("messages"), msgCountSnapshot},
            {QStringLiteral("prompt_tokens"), effectiveUsage.promptTokens},
            {QStringLiteral("completion_tokens"), effectiveUsage.completionTokens},
            {QStringLiteral("blocked"), false},
            {QStringLiteral("block_reason"), usageSummary},
            {QStringLiteral("details"), usageDetails}
        });
    }
    return effectiveUsage;
}

void AiChatSessionPane::beginAutonomousTurnFileRollbackJournal()
{
    if (stagesLocalFolderWrites()) {
        return;
    }
    mLastTurnFileJournal.beginTurn(QDir::tempPath() + QStringLiteral("/aicore_turn_rollback"));
    updateUndoTurnBarUi();
}

void AiChatSessionPane::snapshotLocalToolPathsBeforeWrite(const QString &toolName, const QJsonObject &args)
{
    if (stagesLocalFolderWrites() || !mService ||
        (mService->isReadOnlyToolCall(toolName, args) && !mWorkspaceOverlay.isLocalFileWriteTool(toolName, args))) {
        return;
    }
    QList<AiFileBoundaryPathEntry> reads, writes;
    AiFileBoundaryPolicy::extractToolPaths(toolName, args, reads, writes);
    // Files that tools may edit in place.
    for (const char *k : {"file_path", "path", "dest_path", "twin_path"}) {
        const QString raw = args.value(QLatin1String(k)).toString().trimmed();
        if (!raw.isEmpty()) writes.append(AiFileBoundaryPathEntry{QLatin1String(k), raw, false});
    }
    // Engines put files without an explicit path next to the source or into the shared temp folder.
    mLastTurnFileJournal.rememberExistingEntries(AiCadOfficeEngine::defaultTempDir());
    for (const AiFileBoundaryPathEntry &e : std::as_const(reads)) {
        const QString resolved = resolveLocalToolFilePath(e.rawPath);
        if (!resolved.isEmpty()) {
            mLastTurnFileJournal.rememberExistingEntries(QFileInfo(resolved).absolutePath());
        }
    }
    constexpr qint64 kMaxInPlaceBackupBytes = 256LL * 1024 * 1024; // a point cloud is an input, not a document
    for (const AiFileBoundaryPathEntry &e : std::as_const(writes)) {
        const QString resolved = resolveLocalToolFilePath(e.rawPath);
        if (resolved.isEmpty()) continue;
        const QFileInfo fi(resolved);
        if (fi.isDir() || e.fieldPath.endsWith(QLatin1String("output_dir"))) {
            if (e.isWrite) mLastTurnFileJournal.snapshotDirectoryBeforeWrite(resolved, toolName);
            continue;
        }
        mLastTurnFileJournal.rememberExistingEntries(fi.absolutePath());
        if (e.isWrite || fi.size() <= kMaxInPlaceBackupBytes) {
            mLastTurnFileJournal.snapshotBeforeWrite(resolved, toolName);
        }
    }
}

QJsonObject AiChatSessionPane::declinedToolResult()
{
    return QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("denied"), true},
        {QStringLiteral("denial_code"), QStringLiteral("user_declined")},
        {QStringLiteral("error"), QStringLiteral("User declined this action. Nothing was changed. Do not repeat it; "
                                                 "ask what to do instead.")}};
}

bool AiChatSessionPane::confirmToolCall(const QString &toolName, const QJsonObject &args, const QString &why)
{
    if (!mActiveScheduleRunId.isEmpty()) return false; // nobody is there to answer
    // Long texts are shortened in the question and shown in full under "details".
    QStringList lines;
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        QString v = it.value().isString()
            ? it.value().toString()
            : QString::fromUtf8(QJsonDocument(QJsonArray{it.value()}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
        if (v.size() > 600) v = v.left(600) + QStringLiteral(" …");
        lines << QStringLiteral("%1: %2").arg(it.key(), v);
    }
    QString warning = why;
    QList<AiFileBoundaryPathEntry> reads, writes;
    AiFileBoundaryPolicy::extractToolPaths(toolName, args, reads, writes);
    for (const AiFileBoundaryPathEntry &w : std::as_const(writes)) {
        const QString file = resolveLocalToolFilePath(w.rawPath);
        if (!QFileInfo(file).isFile()) continue;
        if (!warning.isEmpty()) warning += QLatin1Char('\n');
        warning += tr("Будет заменён существующий файл: %1").arg(QDir::toNativeSeparators(file));
    }
    const QString target = formatToolTarget(toolName, args, QJsonObject());
    const QPointer<AiChatSessionPane> alive(this);
    QPointer<QMessageBox> box = new QMessageBox(
        QMessageBox::Question, tr("Подтверждение действия ИИ"),
        tr("ИИ-инженер запрашивает выполнение действия:\n\nОперация: %1\nОбъект: %2\n\nВыполнить?")
            .arg(friendlyToolName(toolName), target.isEmpty() ? tr("—") : target),
        QMessageBox::Yes | QMessageBox::No, this);
    box->setTextFormat(Qt::PlainText);
    box->setDefaultButton(QMessageBox::No);
    box->setInformativeText((warning.isEmpty() ? QString() : warning + QStringLiteral("\n\n")) +
                            lines.join(QLatin1Char('\n')).left(2400));
    box->setDetailedText(QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Indented)));
    const bool yes = box->exec() == QMessageBox::Yes;
    if (box) delete box.data();
    return yes && alive;
}

void AiChatSessionPane::trackPrivacyContext(const QString &toolName, const QJsonObject &args, const QJsonObject &result)
{
    static const QSet<QString> kBulkCatalogTools = {
        QStringLiteral("list_projects"),
        QStringLiteral("search_projects"),
        QStringLiteral("search_documents"),
        QStringLiteral("list_project_emails"),
        QStringLiteral("list_project_timesheet"),
        QStringLiteral("run_readonly_sql"),
        QStringLiteral("get_project_tree"),
        QStringLiteral("list_all_projects")
    };

    QList<int> argPids = AiPrivacyShield::extractProjectIdsFromJson(args);
    const QList<int> argPlots = AiPrivacyShield::extractPlotIdsFromJson(args);
    if (!argPlots.isEmpty()) argPids += AiHostRegistry::host()->resolveProjectIdsFromDocuments(argPlots);
    for (int pid : std::as_const(argPids)) {
        if (pid > 0) mSessionInvolvedProjectIds.insert(pid);
    }

    QList<int> resPids = AiPrivacyShield::extractProjectIdsFromJson(result);
    const QList<int> resPlots = AiPrivacyShield::extractPlotIdsFromJson(result);
    if (!resPlots.isEmpty()) resPids += AiHostRegistry::host()->resolveProjectIdsFromDocuments(resPlots);
    // Catch run_readonly_sql queries directly targeting v_project rows of confidential projects
    if (toolName == QLatin1String("run_readonly_sql") && !mPrivacyConfig.confidentialProjectIds.isEmpty() &&
        args.value(QLatin1String("sql")).toString().contains(QLatin1String("v_project"), Qt::CaseInsensitive)) {
        const QJsonArray rows = result.value(QLatin1String("result")).toObject().value(QLatin1String("rows")).toArray();
        for (const QJsonValue &rv : rows) {
            const int rid = rv.toObject().value(QLatin1String("id")).toInt(0);
            if (mPrivacyConfig.confidentialProjectIds.contains(rid)) resPids.append(rid);
        }
    }

    QSet<int> uniqueResPids;
    for (int pid : std::as_const(resPids)) {
        if (pid > 0) uniqueResPids.insert(pid);
    }
    const bool allowNormalResPids = !kBulkCatalogTools.contains(toolName) && uniqueResPids.size() <= 5;
    for (int pid : std::as_const(uniqueResPids)) {
        // Security invariant: blocked or confidential projects returned by ANY tool are ALWAYS tracked.
        if (mPrivacyConfig.blockedProjectIds.contains(pid) ||
            mPrivacyConfig.confidentialProjectIds.contains(pid) ||
            allowNormalResPids) {
            mSessionInvolvedProjectIds.insert(pid);
        }
    }
    if (AiPrivacyShield::containsConfidentialFlag(result)) {
        mSessionHasConfidentialRecord = true;
    }
}

void AiChatSessionPane::recordTouchedLocalToolPathsAfterWrite(const QString &toolName,
                                                              const QJsonObject &args,
                                                              const QJsonObject &result,
                                                              bool ok)
{
    if (stagesLocalFolderWrites() || !mService ||
        (mService->isReadOnlyToolCall(toolName, args) && !mWorkspaceOverlay.isLocalFileWriteTool(toolName, args))) {
        return;
    }
    if (!ok) {
        // A failed tool may have written part of its files; a refused one has written nothing.
        mLastTurnFileJournal.recordToolFinished(toolName);
        return;
    }
    const QJsonObject rSub = result.value(QStringLiteral("result")).isObject()
        ? result.value(QStringLiteral("result")).toObject()
        : result;
    QList<AiFileBoundaryPathEntry> writes;
    for (const QJsonObject &o : {rSub, args}) {
        QList<AiFileBoundaryPathEntry> readsHere, writesHere;
        AiFileBoundaryPolicy::extractToolPaths(toolName, o, readsHere, writesHere);
        writes += writesHere;
        for (const char *k : {"file_path", "path", "written_path"}) {
            const QString raw = o.value(QLatin1String(k)).toString();
            if (!raw.isEmpty()) writes.append(AiFileBoundaryPathEntry{QLatin1String(k), raw, true});
        }
    }
    for (const QJsonValue &fv : rSub.value(QStringLiteral("files")).toArray()) {
        const QString lp = fv.toObject().value(QStringLiteral("local_path")).toString().trimmed();
        if (!lp.isEmpty()) {
            writes.append(AiFileBoundaryPathEntry{QStringLiteral("files.local_path"), lp, true});
        }
    }
    for (const AiFileBoundaryPathEntry &e : std::as_const(writes)) {
        const QString resolved = resolveLocalToolFilePath(e.rawPath);
        if (!resolved.isEmpty()) mLastTurnFileJournal.recordTouchedPath(resolved, toolName);
    }
    mLastTurnFileJournal.recordToolFinished(toolName);
}

void AiChatSessionPane::finalizeTurnDeliveryFeedback(bool emptyAnswerWithoutLedger, bool runnerActive)
{
    if (mActiveScheduleRunId.isEmpty() && mQualityObserver) {
        AiQualityObservedTurn obs;
        obs.deliveryStatus = mLastDeliveryStatus;
        obs.runnerActive = runnerActive;
        obs.profile = currentProfile();
        obs.executionMode = mExecutionMode;
        obs.reasoningEffort = mReasoningEffort;
        obs.projectId = mCurrentSessionProjectId;
        obs.sessionId = mCurrentSessionId;
        obs.sessionHasConfidentialRecord = mSessionHasConfidentialRecord;
        obs.hasStagedActions = !mStagedActions.isEmpty()
            || (mActiveCoreRunner && mActiveCoreRunner->hasStagedPlan());
        obs.verificationLedger = &mTurnVerificationLedger;
        obs.toolLogs = &mToolLogs;
        obs.messages = &mMessages;
        obs.deliverables = &mDeliverables;
        obs.privacyConfig = &mPrivacyConfig;
        obs.dlpVault = &mDlpVault;
        obs.coreRunner = runnerActive ? mActiveCoreRunner.get() : nullptr;
        obs.lastPromptTokens = mLastPromptTokens;
        obs.terminalState = mLastTerminalState;
        obs.terminalError = mLastTerminalError;
        mQualityObserver->onTurnFinished(obs);
    }
    if (mLastDeliveryStatus == AiRunDeliveryStatus::Error) {
        QStringList details;
        for (const auto &fr : mTurnVerificationLedger.failedRecords()) {
            details << QStringLiteral("%1 (%2)").arg(QFileInfo(fr.targetKey).fileName(), fr.outcome.status);
        }
        for (const auto &sr : mTurnVerificationLedger.staleRecords()) {
            details << QStringLiteral("%1 (устарел: %2)").arg(QFileInfo(sr.targetKey).fileName(), sr.staleReason);
        }
        if (details.isEmpty() && emptyAnswerWithoutLedger) {
            appendSystemNote(tr("⚠ Пустая выдача: модель завершила ход без текста и без подтверждённых результатов."), true);
        } else if (!details.isEmpty()) {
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
        if (!details.isEmpty()) {
            appendSystemNote(tr("⚠ Частичный результат: часть файлов подтверждена, но есть непроверенные или устаревшие цели: %1")
                                 .arg(details.join(QStringLiteral("; ")).toHtmlEscaped()), false);
        }
    }
    if (mAgentTelemetryBar) {
        QString runnerLabel = tr("Готов");
        if (mLastDeliveryStatus == AiRunDeliveryStatus::Error) runnerLabel = tr("Ошибка проверки");
        else if (mLastDeliveryStatus == AiRunDeliveryStatus::PartialResult) runnerLabel = tr("Частичный результат");
        else if (mLastDeliveryStatus == AiRunDeliveryStatus::Draft) {
            runnerLabel = mTurnVerificationLedger.hasAnyUnverifiedDiskOutput()
                ? tr("Черновик (без доменной проверки)")
                : tr("Черновик");
        } else if (mLastDeliveryStatus == AiRunDeliveryStatus::Waiting) runnerLabel = tr("Ожидание");
        else if (mLastDeliveryStatus == AiRunDeliveryStatus::VerifiedDelivery) runnerLabel = tr("Подтверждено");
        mAgentTelemetryBar->updateRunnerState(runnerLabel, runnerActive);
    }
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
    mPendingUncommittedAssistantText.clear();
    mStreamThinkingCommitted = false;
    mStreamThinkingEntryIdx = -1;
    mLastLoopCheckChars = 0;
    if (mStreamRenderTimer) mStreamRenderTimer->stop();
    removeStreamingPreviewTail();
    setBusyPhase(mAgentStepCount == 0
        ? tr("Ожидание ответа ИИ...")
        : tr("Анализ собранных данных… (цикл %1)").arg(mAgentStepCount + 1));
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
            if (!stagesLocalFolderWrites()) {
                chatCtx.forceSandboxTempOnly = false;
                chatCtx.fileBoundary.allowTransactionalInPlaceUpdate = true;
            }
        }
        const AiRunContext runCtx = AiRunContext::create(
            QStringLiteral("interactive_chat"), chatCtx,
            AiHostRegistry::host()->appIdentity().settingsOrg,
            mCurrentSessionProjectId > 0 ? QString::number(mCurrentSessionProjectId) : QString(),
            QString());

        const AiPrivacyConfig effVisPrivacy = AiPrivacyShield::effectiveConfig(mPrivacyConfig);
        const AiProviderTrustTier visTier = AiPrivacyShield::classifyProviderTier(profile);
        const bool visionBlockedByPolicy = AiPrivacyShield::scopeAppliesToTier(effVisPrivacy.blockVisionScope, visTier);

        AiAgentRunnerConfig rCfg;
        rCfg.profile = profile;
        rCfg.userRequestText = mLastTurnUserText;
        rCfg.attachVisionImages = profile.supportsVision && !visionBlockedByPolicy;
        {
            AiScopedGuiOperation guiOp(QStringLiteral("assemble_sys_prompt"), mCurrentSessionId);
            rCfg.systemPrompt = effectiveSystemPrompt();
        }
        rCfg.toolScope = (profile.isCorporate && profile.enforceUsageDefaults && profile.defaultToolScope >= 0)
            ? AiAgentService::toolScopeFromInt(profile.defaultToolScope) : mToolScope;
        rCfg.compactTools = (profile.isCorporate && profile.enforceUsageDefaults && profile.defaultEconomyMode >= 0)
            ? (profile.defaultEconomyMode != 0) : mEconomyMode;
        rCfg.readOnlyAttachments = false;
        const AiReasoningEffort effReas = (profile.isCorporate && profile.enforceUsageDefaults && profile.defaultReasoningEffort >= 0)
            ? AiLlmClient::reasoningEffortFromInt(profile.defaultReasoningEffort) : mReasoningEffort;
        rCfg.reasoningEffort = mReasoningFallbackPending ? AiReasoningEffort::Auto : effReas;
        rCfg.contextWindowTokens = ctxWindow;
        rCfg.autoCompactContext = true;
        const int effMaxSteps = (profile.isCorporate && profile.enforceUsageDefaults && profile.defaultMaxAgentSteps > 0)
            ? profile.defaultMaxAgentSteps : mMaxAgentSteps;
        rCfg.maxSteps = effMaxSteps > 0 ? effMaxSteps : 250;
        rCfg.initialActiveGroups = mActiveToolGroups;
        rCfg.enableParallelReads = true;
        rCfg.enableStreaming = mEnableStreaming;
        rCfg.enablePromptCaching = (profile.isCorporate && profile.enforceUsageDefaults && profile.defaultPromptCaching >= 0)
            ? (profile.defaultPromptCaching != 0) : mEnablePromptCaching;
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
                    if (!selfGuard->stagesLocalFolderWrites() &&
                        !selfGuard->mAttachedLocalFolders.isEmpty() &&
                        selfGuard->mWorkspaceOverlay.isLocalFileWriteTool(toolName, normArgs)) {
                        selfGuard->snapshotLocalToolPathsBeforeWrite(toolName, normArgs);
                    }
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
                if (toolName == QLatin1String("run_autocad_script")) {
                    if (!selfGuard->mActiveScheduleRunId.isEmpty()) {
                        out.handled = true;
                        out.syntheticResult = declinedToolResult();
                        return out;
                    }
                    QJsonObject sandboxArgs;
                    QString resolvedTargetOut;
                    QJsonObject prepErrEnv;
                    if (!selfGuard->prepareAutocadScriptPlanArgs(normArgs, sandboxArgs, resolvedTargetOut, prepErrEnv)) {
                        out.handled = true;
                        out.syntheticResult = prepErrEnv;
                        return out;
                    }
                    if (!selfGuard->mAttachedLocalFolders.isEmpty()) {
                        selfGuard->mWorkspaceOverlay.rewriteReadArgs(toolName, sandboxArgs);
                    }
                    AiToolExecutionContext draftCtx = rc.accessContext;
                    draftCtx.channel = rc.channel;
                    draftCtx.enforceChannelAllowlist = true;
                    draftCtx.forceNoDbUpload = true;
                    draftCtx.forceSandboxTempOnly = true;
                    draftCtx.allowTempFiles = true;
                    out.handled = false;
                    out.rewrittenArgs = sandboxArgs;
                    out.hasOverrideContext = true;
                    out.overrideContext = draftCtx;
                    out.postProcessResult = [selfGuard, normArgs, resolvedTargetOut](QJsonObject runRes) -> QJsonObject {
                        if (!selfGuard || !runRes.value(QStringLiteral("ok")).toBool(false)) {
                            return runRes;
                        }
                        bool stagedTmp = false;
                        selfGuard->stageAutocadScriptPlanResults(normArgs, resolvedTargetOut, runRes, stagedTmp);
                        return runRes;
                    };
                    return out;
                }
                if (AiToolAccessPolicy::runsArbitraryCode(toolName, normArgs) &&
                    selfGuard->mService->evaluateToolAccess(toolName, normArgs, rc.accessContext).allowed &&
                    !selfGuard->confirmToolCall(toolName, normArgs, scriptWarning(toolName))) {
                    out.handled = true;
                    out.syntheticResult = declinedToolResult();
                    return out;
                }
                if (isLocalOverlayWrite) {
                    if (!selfGuard->stagesLocalFolderWrites()) {
                        selfGuard->snapshotLocalToolPathsBeforeWrite(toolName, normArgs);
                    }
                    return out;
                }

                // In live async mode, NEVER call handleToolInPlanMode() synchronously for heavy
                // DWG/Word/Excel/CAD tools (that froze the entire VProject GUI for 5-60s!).
                // Instead rewrite sandbox draft args here (<1ms), let AiAgentRunner run the heavy tool
                // on its worker QThread, and post-stage the finished draft on the GUI thread!
                const bool liveAsync = (!selfGuard->mCustomCoreTransport || !selfGuard->mCustomCoreTransport->isOffline());
                const bool isCad3dCap = (toolName == QLatin1String("build_cad_3d") &&
                                         normArgs.value(QStringLiteral("mode")).toString().trimmed()
                                             .compare(QLatin1String("capabilities"), Qt::CaseInsensitive) == 0);
                const bool isHeavyGen = planModeHeavyFileGeneratorTools().contains(toolName) && !isCad3dCap;
                const bool isHeavyEdit = planModeFileEditorTools().contains(toolName);
                if (liveAsync && (isHeavyGen || isHeavyEdit) && AiAgentService::isHeavyBackgroundTool(toolName)) {
                    QJsonObject localArgs = normArgs;
                    const bool keepInputPid = isHeavyEdit || (toolName == QLatin1String("assemble_expertise_booklet"));
                    stripAllDbUploadArgs(localArgs, keepInputPid);
                    if (!selfGuard->mAttachedLocalFolders.isEmpty()) {
                        selfGuard->mWorkspaceOverlay.rewriteReadArgs(toolName, localArgs);
                    }
                    sanitizeDraftOutputPathsForSandbox(localArgs);
                    if (isHeavyGen && (toolName == QLatin1String("build_dwg_drawing") ||
                                       toolName == QLatin1String("build_dwg_from_twin") ||
                                       toolName == QLatin1String("build_project_package_from_twin") ||
                                       toolName == QLatin1String("project_2d_elevations_and_sections") ||
                                       toolName == QLatin1String("convert_pdf_to_dwg") ||
                                       toolName == QLatin1String("convert_ifc_to_dwg") ||
                                       toolName == QLatin1String("import_survey_points_to_dwg"))) {
                        localArgs.insert(QStringLiteral("also_render_preview"), true);
                    }
                    AiToolExecutionContext draftCtx = rc.accessContext;
                    draftCtx.channel = rc.channel;
                    draftCtx.enforceChannelAllowlist = true;
                    draftCtx.forceNoDbUpload = true;
                    draftCtx.forceSandboxTempOnly = true;
                    out.handled = false;
                    out.rewrittenArgs = localArgs;
                    out.hasOverrideContext = true;
                    out.overrideContext = draftCtx;
                    out.postProcessResult = [selfGuard, toolName, normArgs, isHeavyGen](QJsonObject genRes) -> QJsonObject {
                        if (!selfGuard || !genRes.value(QStringLiteral("ok")).toBool(false)) return genRes;
                        const QJsonObject rObjOrig = genRes.value(QStringLiteral("result")).toObject();
                        const bool noEffective = AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
                            toolName, normArgs, rObjOrig);
                        QString outPath = noEffective ? QString() : rObjOrig.value(QStringLiteral("output_path")).toString();
                        if (!noEffective && outPath.isEmpty()) outPath = rObjOrig.value(QStringLiteral("booklet_pdf_path")).toString();
                        if (!noEffective && outPath.isEmpty()) outPath = rObjOrig.value(QStringLiteral("file_path")).toString();
                        if (outPath.isEmpty() || !QFileInfo::exists(outPath)) return genRes;

                        const bool wantNewVersion = normArgs.value(QStringLiteral("save_as_new_version")).toBool(false);
                        const int srcPlotId = normArgs.value(QStringLiteral("plot_id")).toInt(
                            normArgs.value(QStringLiteral("plot_id_new")).toInt(0));
                        const int targetProjectId = normArgs.value(QStringLiteral("target_project_id")).toInt(
                            normArgs.value(QStringLiteral("upload_to_project")).toBool(false)
                                ? normArgs.value(QStringLiteral("project_id")).toInt(0) : 0);
                        const QString srcDraftPath = normArgs.value(QStringLiteral("file_path")).toString().trimmed();

                        if ((wantNewVersion && srcPlotId > 0) || targetProjectId > 0) {
                            QJsonObject uploadArgs;
                            if (wantNewVersion && srcPlotId > 0) {
                                uploadArgs.insert(QStringLiteral("plot_id"), srcPlotId);
                                for (const QString &k : {QStringLiteral("create_new_version"), QStringLiteral("version_int"),
                                                         QStringLiteral("version_ext"), QStringLiteral("version_comment"), QStringLiteral("comment")}) {
                                    if (normArgs.contains(k)) uploadArgs.insert(k, normArgs.value(k));
                                }
                            } else {
                                uploadArgs.insert(QStringLiteral("project_id"), targetProjectId);
                                for (const QString &k : {QStringLiteral("code"), QStringLiteral("sheet"), QStringLiteral("stage"), QStringLiteral("section"),
                                                         QStringLiteral("name_top"), QStringLiteral("name"), QStringLiteral("notes"), QStringLiteral("type_id"),
                                                         QStringLiteral("id_type"), QStringLiteral("tree_leaf_name"), QStringLiteral("tree_path"),
                                                         QStringLiteral("version_int"), QStringLiteral("version_ext")}) {
                                    if (normArgs.contains(k)) uploadArgs.insert(k, normArgs.value(k));
                                }
                            }
                            const QString cleanPath = makeCleanStagedFilePath(outPath, uploadArgs);
                            uploadArgs.insert(QStringLiteral("file_path"), cleanPath);
                            AiStagedAction act;
                            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
                            act.toolName = QStringLiteral("load_document_file");
                            act.arguments = uploadArgs;
                            act.previewFilePath = cleanPath;
                            QList<AiChatImageItem> cImgs;
                            QList<AiChatFileCard> cFiles;
                            extractToolVisualsAndFiles(toolName, rObjOrig, rObjOrig.value(QStringLiteral("_vision_images")).toArray(),
                                                       selfGuard->sessionMediaDir(), cImgs, cFiles);
                            for (const auto &im : cImgs) act.companionImages.append({im.filePath, im.caption});
                            act.summary = describeAction(act.toolName, act.arguments);
                            act = selfGuard->upsertStagedUploadAction(act, isHeavyGen ? QString() : srcDraftPath);
                            QJsonObject rObj = rObjOrig;
                            rObj.insert(QStringLiteral("staged_for_review"), true);
                            rObj.insert(QStringLiteral("staged_id"), act.id);
                            rObj.insert(QStringLiteral("db_modified"), false);
                            genRes.insert(QStringLiteral("result"), rObj);
                        } else if (!selfGuard->mAttachedLocalFolders.isEmpty()) {
                            bool stagedTmp = false;
                            selfGuard->tryStageLocalFolderSaveAction(toolName, normArgs, outPath,
                                                                     isHeavyGen ? QString() : srcDraftPath, genRes, stagedTmp);
                        }
                        return genRes;
                    };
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
            beginAutonomousTurnFileRollbackJournal();
            rDeps.toolInterceptorOnlyForWrites = true;
            rDeps.toolInterceptor = [selfGuard](const QString &toolName,
                                                const QJsonObject &normArgs,
                                                const AiRunContext &rc) -> AiToolInterceptOutcome {
                AiToolInterceptOutcome out; // pass-through (handled=false)
                if (!selfGuard) return out;
                if (toolName == QLatin1String("run_autocad_script") && !selfGuard->mActiveScheduleRunId.isEmpty()) {
                    out.handled = true;
                    out.syntheticResult = declinedToolResult();
                    return out;
                }
                const bool runsCode = AiToolAccessPolicy::runsArbitraryCode(toolName, normArgs);
                if ((selfGuard->mExecutionMode == AiExecutionMode::AskBeforeWrite || runsCode) &&
                    !selfGuard->mService->isReadOnlyToolCall(toolName, normArgs) &&
                    selfGuard->mService->evaluateToolAccess(toolName, normArgs, rc.accessContext).allowed) {
                    const bool approved = selfGuard->confirmToolCall(
                        toolName, normArgs, runsCode ? scriptWarning(toolName) : QString());
                    if (!approved) {
                        out.handled = true;
                        out.syntheticResult = declinedToolResult();
                        return out;
                    }
                }
                selfGuard->snapshotLocalToolPathsBeforeWrite(toolName, normArgs);
                return out;
            };
        }
        rDeps.delegatedToolObserver = [selfGuard](const QString &toolName, const QJsonObject &args, const QJsonObject &res) {
            if (!selfGuard) return;
            selfGuard->trackPrivacyContext(toolName, args, res);
            selfGuard->recordTouchedLocalToolPathsAfterWrite(toolName, args, res,
                                                             res.value(QStringLiteral("ok")).toBool(false));
        };

        {
            AiScopedGuiOperation guiOp(QStringLiteral("create_core_runner"), mCurrentSessionId);
            mActiveCoreRunner = std::make_shared<AiAgentRunner>(runCtx, rCfg, rDeps);
        }
        std::weak_ptr<void> weakLife(mRunnerObserverLifetime);
        const AiAgentRunner *runner = mActiveCoreRunner.get();
        mActiveCoreRunner->addObserver(weakLife, [selfGuard, runner](const AiAgentEvent &ev) {
            // A stopped run can still finish its last tool after the next request or a new chat has begun.
            if (!selfGuard || selfGuard->mActiveCoreRunner.get() != runner) return;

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
                if (ev.state == AiAgentRunState::RequestingModel && !runner->messages().isEmpty()) {
                    // Finished steps must survive a crash or a power cut in the middle of a long run.
                    selfGuard->mMessages = runner->messages();
                    selfGuard->scheduleSessionSave(60);
                }
            } else if (ev.kind == QLatin1String("degenerate_response_retry")) {
                selfGuard->clearActiveStreamingUiState(); // the next attempt writes the text from the start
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
            } else if (ev.kind == QLatin1String("model_capability_notice")) {
                const QString noticeText = ev.payload.value(QStringLiteral("text")).toString().trimmed();
                if (!noticeText.isEmpty() && !selfGuard->mShownCapabilityNotices.contains(noticeText)) {
                    selfGuard->mShownCapabilityNotices.insert(noticeText);
                    selfGuard->appendSystemNote(QStringLiteral("ℹ️ ") + noticeText.toHtmlEscaped());
                }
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
                    if (selfGuard->mQualityObserver) selfGuard->mQualityObserver->onFirstTokenOrChunk();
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
                    if (selfGuard->mQualityObserver) selfGuard->mQualityObserver->onFirstTokenOrChunk();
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
                    selfGuard->mPendingUncommittedAssistantText.clear();
                    selfGuard->appendUserOrAssistantMessage(tr("ИИ-Инженер"), false, contentText);
                } else if (!hasTools && !contentText.trimmed().isEmpty()) {
                    selfGuard->mPendingUncommittedAssistantText = contentText;
                } else {
                    selfGuard->mPendingUncommittedAssistantText.clear();
                }
            } else if (ev.kind == QLatin1String("verification_corrective_turn")) {
                if (!selfGuard->mPendingUncommittedAssistantText.trimmed().isEmpty()) {
                    const QString savedIntermediate = selfGuard->mPendingUncommittedAssistantText;
                    selfGuard->mPendingUncommittedAssistantText.clear();
                    selfGuard->appendUserOrAssistantMessage(tr("ИИ-Инженер (промежуточный ответ)"), false, savedIntermediate);
                }
                const QJsonArray staleTargets = ev.payload.value(QStringLiteral("stale_targets")).toArray();
                const QJsonArray failedChecks = ev.payload.value(QStringLiteral("failed_checks")).toArray();
                const bool isStale = !staleTargets.isEmpty();
                const QJsonArray sourceArr = isStale ? staleTargets : failedChecks;
                QStringList names;
                for (const QJsonValue &v : sourceArr) {
                    const QString targetKey = v.toObject().value(QStringLiteral("target_key")).toString().trimmed();
                    if (targetKey.isEmpty()) continue;
                    const QString base = QFileInfo(targetKey).fileName();
                    const QString label = base.isEmpty() ? targetKey : base;
                    if (!names.contains(label)) {
                        names.append(label);
                    }
                    if (names.size() >= 3) break;
                }
                const QString details = names.isEmpty()
                    ? QString()
                    : QStringLiteral(" (%1)").arg(names.join(QStringLiteral(", ")).toHtmlEscaped());
                if (isStale) {
                    selfGuard->appendSystemNote(
                        tr("↻ Проверка свежести артефактов: обнаружены устаревшие файлы%1 — выполняю повторную проверку…")
                            .arg(details));
                    selfGuard->setBusyPhase(tr("Проверка свежести артефактов…"));
                } else {
                    selfGuard->appendSystemNote(
                        tr("↻ Проверка результата: требуются исправления%1 — выполняю корректирующий шаг…")
                            .arg(details));
                    selfGuard->setBusyPhase(tr("Корректирующий шаг проверки…"));
                }
            } else if (ev.kind == QLatin1String("tool_progress")) {
                const QString msg = ev.payload.value(QStringLiteral("message")).toString().trimmed();
                if (!msg.isEmpty()) {
                    if (selfGuard->mStatusLabel) {
                        selfGuard->mStatusLabel->setText(QStringLiteral("⏳ ") + msg);
                    }
                    if (selfGuard->mAgentTelemetryBar) {
                        selfGuard->mAgentTelemetryBar->updateRunnerState(msg.left(64), false);
                    }
                }
            } else if (ev.kind == QLatin1String("tool_executed")) {
                const QString tName = ev.payload.value(QStringLiteral("tool")).toString();
                AiScopedGuiOperation guiOp(QStringLiteral("ui_tool_executed:") + tName, selfGuard->mCurrentSessionId);
                selfGuard->trackPrivacyContext(tName, ev.payload.value(QStringLiteral("args")).toObject(),
                                               ev.payload.value(QStringLiteral("result")).toObject());
                selfGuard->setBusyPhase(tr("Инструмент: %1…").arg(friendlyToolName(tName)));
                if (selfGuard->mActiveCoreRunner) {
                    selfGuard->mTurnVerificationLedger = selfGuard->mActiveCoreRunner->verificationLedger();
                    if (AiAgentRunner::isTerminalState(ev.state)) { // stopped by the user while this tool worked
                        selfGuard->mMessages = runner->messages();
                        selfGuard->scheduleSessionSave(60);
                    }
                }
                if (selfGuard->stagesLocalFolderWrites()) {
                    selfGuard->syncOverlayDraftsToStagedActions();
                }
                if (tName == QLatin1String("save_project_twin") ||
                    tName == QLatin1String("apply_twin_patch") ||
                    tName == QLatin1String("route_3d_connections") ||
                    tName == QLatin1String("build_project_package_from_twin") ||
                    tName == QLatin1String("propagate_project_changes")) {
                    selfGuard->refreshStageProgressFromWorkspace();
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
                    selfGuard->recordTouchedLocalToolPathsAfterWrite(tName, tArgs, tRes, tOk);
                    if (tOk) {
                        extractToolVisualsAndFiles(tName, tRes, tVisionImages, selfGuard->sessionMediaDir(),
                                                   logEntry.images, logEntry.files);
                        if (!logEntry.images.isEmpty()) {
                            QStringList imgPaths;
                            for (const AiChatImageItem &im : std::as_const(logEntry.images)) {
                                if (!im.filePath.isEmpty() && imgPaths.size() < 6) {
                                    imgPaths.append(im.filePath);
                                }
                            }
                            if (!imgPaths.isEmpty()) {
                                QThreadPool::globalInstance()->start([imgPaths]() {
                                    if (imgPaths.size() == 1) {
                                        (void)AiTranscriptRenderer::makeThumbnailDataUri(imgPaths.first(), 330, 215);
                                    } else {
                                        for (const QString &p : imgPaths) {
                                            (void)AiTranscriptRenderer::makeThumbnailDataUri(p, 160, 112);
                                        }
                                    }
                                });
                            }
                        }
                        markInputFiles(tName, tArgs, logEntry.files);
                        for (AiChatFileCard &fc : logEntry.files) {
                            const QString target = selfGuard->draftTargetName(fc.filePath);
                            if (!target.isEmpty()) fc.label = target;
                        }
                        const QJsonObject wrappedRes{
                            {QStringLiteral("ok"), true},
                            {QStringLiteral("result"), tRes.value(QStringLiteral("result")).isObject()
                                ? tRes.value(QStringLiteral("result")).toObject()
                                : tRes}
                        };
                        selfGuard->ingestToolResultDeliverables(tName, tArgs, wrappedRes, false,
                                                                logEntry.images, logEntry.files);
                        if (!logEntry.images.isEmpty() || !logEntry.files.isEmpty()) {
                            selfGuard->notifySessionFilesChanged();
                        }
                    }
                    const int logIdx = selfGuard->mToolLogs.size();
                    selfGuard->mToolLogs.append(logEntry);
                    selfGuard->appendToolLogNote(logIdx);

                    if (tName == QLatin1String("run_autocad_script")) {
                        const QString errCode = tRes.value(QStringLiteral("error_code")).toString(
                            ev.payload.value(QStringLiteral("denial_code")).toString());
                        const QString fileLabel = QFileInfo(tArgs.value(QStringLiteral("file_path")).toString()).fileName();
                        const QString fullErr = ev.payload.value(QStringLiteral("error")).toString();
                        AiHostRegistry::host()->recordRemoteSecurityAuditEvent(QJsonObject{
                            {QStringLiteral("event_type"), QStringLiteral("autocad_script")},
                            {QStringLiteral("purpose"), QStringLiteral("autocad_script")},
                            {QStringLiteral("decision_code"), tOk ? QStringLiteral("autocad_script_ok") : errCode},
                            {QStringLiteral("outcome"), tOk ? QStringLiteral("allowed") : QStringLiteral("error")},
                            {QStringLiteral("tier"), QStringLiteral("local")},
                            {QStringLiteral("tool_name"), QStringLiteral("run_autocad_script")},
                            {QStringLiteral("file_name"), fileLabel},
                            {QStringLiteral("duration_ms"), tRes.value(QStringLiteral("duration_ms")).toInteger(0)},
                            {QStringLiteral("blocked"), false},
                            {QStringLiteral("block_reason"), tOk ? QStringLiteral("Выполнен скрипт AutoCAD Core Console")
                                                                 : fullErr.left(240)}
                        });
                    }

                    const int visAttachedToLlm = ev.payload.value(QStringLiteral("vision_images_attached_to_llm")).toInt(0);
                    if (visAttachedToLlm > 0) {
                        selfGuard->appendSystemNote(
                            tr("📷 Передано в Vision для визуальной сверки: %1 изобр.").arg(visAttachedToLlm));
                    } else if (!tVisionImages.isEmpty()) {
                        const AiProviderProfile curProf = selfGuard->currentProfile();
                        const AiPrivacyConfig curEffPriv = AiPrivacyShield::effectiveConfig(selfGuard->mPrivacyConfig);
                        const bool curVisBlocked = AiPrivacyShield::scopeAppliesToTier(
                            curEffPriv.blockVisionScope, AiPrivacyShield::classifyProviderTier(curProf));
                        if (curProf.supportsVision && curVisBlocked) {
                            selfGuard->appendSystemNote(
                                tr("🛡️ Превью (%1 изобр.) не переданы в Vision: запрещено политикой контура.")
                                    .arg(tVisionImages.size()));
                        }
                    }
                }
            } else if (ev.kind == QLatin1String("waiting_input")) {
                selfGuard->clearActiveStreamingUiState();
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
                selfGuard->mLastTerminalState = QStringLiteral("completed");
                selfGuard->mLastTerminalError.clear();
                selfGuard->clearActiveStreamingUiState();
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
                const QString answerText = withActionNames(ev.payload.value(QStringLiteral("content")).toString());
                if (selfGuard->stagesLocalFolderWrites()) {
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
                    {
                        AiScopedGuiOperation guiOp(QStringLiteral("ui_append_assistant_msg"), selfGuard->mCurrentSessionId);
                        selfGuard->appendUserOrAssistantMessage(tr("ИИ-Инженер"), false, answerText, finalImgs, finalFiles);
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
                    }
                }
                selfGuard->finalizeTurnDeliveryFeedback(/*emptyAnswerWithoutLedger=*/false, /*runnerActive=*/true);
                selfGuard->setBusy(false);
                selfGuard->updateUndoTurnBarUi();
                selfGuard->refreshContextBudgetIndicator();
                {
                    AiScopedGuiOperation guiOp(QStringLiteral("ui_save_session_async"), selfGuard->mCurrentSessionId);
                    selfGuard->saveCurrentSession();
                }
                selfGuard->refreshStageProgressFromWorkspace();
                selfGuard->maybeTriggerBackgroundKnowledgeUpdate(answerText);
            } else if (ev.kind == QLatin1String("failed") ||
                       ev.kind == QLatin1String("cancelled") ||
                       ev.kind == QLatin1String("budget_exhausted") ||
                       ev.kind == QLatin1String("policy_blocked") ||
                       ev.kind == QLatin1String("empty_output") ||
                       ev.kind == QLatin1String("edit_verification_failed") ||
                       ev.kind == QLatin1String("reasoning_loop_detected") ||
                       (AiAgentRunner::isTerminalState(ev.state) && ev.state != AiAgentRunState::Completed)) {
                selfGuard->clearActiveStreamingUiState();
                const QList<AiChatImageItem> partialImgs = selfGuard->mTurnFinalImages;
                QList<AiChatFileCard> partialFiles = selfGuard->mTurnFinalFiles;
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
                if (ev.kind != QLatin1String("cancelled")) {
                    if (selfGuard->mLastDeliveryStatus != AiRunDeliveryStatus::PartialResult) {
                        selfGuard->mLastDeliveryStatus = AiRunDeliveryStatus::Error;
                    }
                    const auto prof = selfGuard->currentProfile();
                    AiRuntimeTelemetry::instance().recordChatError(
                        prof.displayName.isEmpty() ? prof.id : prof.displayName,
                        prof.model, ev.kind, errMsg, selfGuard->mCurrentSessionId);
                    if (ev.kind == QLatin1String("stale_artifact") || ev.state == AiAgentRunState::Stale) {
                        QString fmt = QStringLiteral("other");
                        const auto staleRecs = selfGuard->mTurnVerificationLedger.staleRecords();
                        if (!staleRecs.isEmpty()) {
                            fmt = QFileInfo(staleRecs.first().targetKey).suffix().toLower();
                            if (fmt.isEmpty()) fmt = QStringLiteral("other");
                        }
                        AiRuntimeTelemetry::instance().recordDeliverableAnomaly(
                            selfGuard->mCurrentSessionId,
                            QStringLiteral("{\"reason\":\"stale\",\"format\":\"%1\",\"expected_count\":1,\"actual_count\":1}").arg(fmt));
                    }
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
                const QString answerText = withActionNames(ev.payload.value(QStringLiteral("content")).toString().trimmed());
                const bool keepVerifiedCards = (ev.kind != QLatin1String("cancelled")) &&
                    (selfGuard->mLastDeliveryStatus == AiRunDeliveryStatus::PartialResult);
                if (!answerText.isEmpty() || (keepVerifiedCards && (!partialImgs.isEmpty() || !partialFiles.isEmpty()))) {
                    selfGuard->appendUserOrAssistantMessage(
                        tr("ИИ-Инженер"), false, answerText,
                        keepVerifiedCards ? partialImgs : QList<AiChatImageItem>{},
                        keepVerifiedCards ? partialFiles : QList<AiChatFileCard>{});
                    if (keepVerifiedCards && !partialFiles.isEmpty()) {
                        selfGuard->notifySessionFilesChanged();
                    }
                }
                QString plainErrForObserver;
                if (!(ev.kind == QLatin1String("cancelled") && selfGuard->mIgnoreNextRunnerCancelNote)) {
                    QString displayErr = errMsg.isEmpty()
                        ? (ev.kind == QLatin1String("cancelled")
                               ? tr("Выполнение агента отменено.")
                               : tr("Выполнение остановлено (%1).").arg(ev.kind))
                        : errMsg;
                    QStringList saved;
                    for (const QJsonValue &f : ev.payload.value(QStringLiteral("saved_files")).toArray()) saved << f.toString();
                    if (!saved.isEmpty()) displayErr += QLatin1Char(' ') + tr("Уже сохранены: %1.").arg(saved.join(QStringLiteral(", ")));
                    plainErrForObserver = displayErr;
                    const QString advice = ev.kind == QLatin1String("cancelled") ? QString() : AiLlmClient::adviceForError(errMsg);
                    if (!advice.isEmpty()) displayErr += QLatin1Char('\n') + advice;
                    displayErr = displayErr.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"));
                    if (!advice.isEmpty()) displayErr += QStringLiteral("<br><a href=\"vproject-ai://retry-last\"><b>%1</b></a>").arg(tr("▶ Вернуть вопрос в поле ввода"));
                    selfGuard->appendSystemNote(displayErr, ev.kind != QLatin1String("cancelled"));
                }
                if (ev.kind != QLatin1String("cancelled")) {
                    selfGuard->mLastTerminalState = !ev.kind.isEmpty()
                        ? ev.kind
                        : AiAgentRunner::stateToString(ev.state);
                    selfGuard->mLastTerminalError = plainErrForObserver.isEmpty() ? errMsg : plainErrForObserver;
                    // Record W8 outcome + auto-capture Blackbox incident on EVERY non-cancelled failure!
                    selfGuard->finalizeTurnDeliveryFeedback(
                        /*emptyAnswerWithoutLedger=*/(ev.kind == QLatin1String("empty_output")),
                        /*runnerActive=*/true);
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

    // Legacy non-AiAgentRunner loop (kept for explicit test hooks when setForceCoreRunnerOnLiveChat(false))
    const QJsonArray tools = activeToolsForCurrentTurn();
    if (mAgentStepCount == 0) {
        beginAutonomousTurnFileRollbackJournal();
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

    // QUOTA01: unified stateful CLI session resume
    prepareCliStatefulResume(profile, outboundMsgs, tools, opts);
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
    QScrollBar *sb = mChatView ? mChatView->verticalScrollBar() : nullptr;
    const bool stickToBottom = !sb || (sb->maximum() - sb->value()) <= 48;
    const int savedScrollVal = sb ? sb->value() : 0;

    const bool hadCommittedThinking = mStreamThinkingCommitted;
    const int committedThinkingIdx = mStreamThinkingEntryIdx;
    clearActiveStreamingUiState();

    // Accumulate token / cache / cost telemetry (normalizing cumulative Codex CLI thread usage)
    const bool isResumedCliTurn = mCliPendingStateful && mCliPendingResume && !response.cliUsedResumeFallback;
    recordTurnUsageAndSecurityAudit(currentProfile(), response, isResumedCliTurn, mMessages.size());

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
        mLastDeliveryStatus = mTurnVerificationLedger.hasAnyVerified()
            ? AiRunDeliveryStatus::PartialResult
            : AiRunDeliveryStatus::Error;
        mLastDeliveryReason = QStringLiteral("llm_error");
        mLastTerminalState = QStringLiteral("failed");
        mLastTerminalError = response.error.trimmed();
        finalizeTurnDeliveryFeedback(/*emptyAnswerWithoutLedger=*/false, /*runnerActive=*/false);
        setBusy(false);
        updateUndoTurnBarUi();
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

    // QUOTA01: unified stateful CLI session mirror commit
    commitCliStatefulResume(response, mMessages.size());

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
        QList<AiChatImageItem> finalImgs;
        QList<AiChatFileCard> finalFiles;
        if (isFinalAnswer) {
            finalImgs = mTurnFinalImages;
            finalFiles = mTurnFinalFiles;
            mTurnFinalImages.clear();
            mTurnFinalFiles.clear();
        }
        QString shownText = cleanResp.content;
        if (isFinalAnswer && !cleanResp.incompleteReason.isEmpty()) {
            shownText += QStringLiteral("\n\n") + AiLlmClient::incompleteAnswerNote(cleanResp.incompleteReason);
        }
        appendUserOrAssistantMessage(tr("ИИ-Инженер"), false, shownText, finalImgs, finalFiles);
        appendedAnyEntry = true;
        if (!finalFiles.isEmpty()) {
            notifySessionFilesChanged();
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
        if (stagesLocalFolderWrites()) {
            syncOverlayDraftsToStagedActions();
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
        if (!cleanResp.incompleteReason.isEmpty() && !cleanResp.content.trimmed().isEmpty()) {
            mLastDeliveryStatus = AiRunDeliveryStatus::PartialResult;
            mLastDeliveryReason = QStringLiteral("incomplete_answer:") + cleanResp.incompleteReason;
        }
        finalizeTurnDeliveryFeedback(/*emptyAnswerWithoutLedger=*/cleanResp.content.trimmed().isEmpty(),
                                     /*runnerActive=*/false);
        setBusy(false);
        updateUndoTurnBarUi();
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
    if (!stagesLocalFolderWrites() && !mAttachedLocalFolders.isEmpty()) {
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
        if (stagesLocalFolderWrites() && !mAttachedLocalFolders.isEmpty()) {
            syncWorkspaceOverlayConfig();
            mWorkspaceOverlay.rewriteReadArgs(tc.name, effectiveArgs);
        }
        if (stagesLocalFolderWrites() &&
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
        if ((tc.name == QStringLiteral("export_plot_file") &&
             (stagesLocalFolderWrites() || mAttachedLocalFolders.isEmpty())) ||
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
            if (!mActiveScheduleRunId.isEmpty()) {
                finishSingleToolCall(tc, declinedToolResult(), false, false);
                return;
            }
            if (!mAttachedLocalFolders.isEmpty()) {
                mWorkspaceOverlay.rewriteReadArgs(tc.name, localArgs);
            }
            dispatchHeavyToolAsync(tc, localArgs, draftCtx, true, false, false);
            return;
        }
        if (AiToolAccessPolicy::runsArbitraryCode(tc.name, accessDec.normalizedArgs) &&
            !confirmToolCall(tc.name, accessDec.normalizedArgs, scriptWarning(tc.name))) {
            finishSingleToolCall(tc, declinedToolResult(), false, false);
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
        if (!confirmToolCall(tc.name, accessDec.normalizedArgs)) {
            finishSingleToolCall(tc, declinedToolResult(), false, false);
            return;
        }
        snapshotLocalToolPathsBeforeWrite(tc.name, accessDec.normalizedArgs);
        if (heavy) {
            dispatchHeavyToolAsync(tc, accessDec.normalizedArgs, chatCtx, false, false, false);
            return;
        }
        finishSingleToolCall(tc, mService->executeTool(tc.name, accessDec.normalizedArgs, chatCtx), false, false);
        return;
    }

    // Autonomous mode
    if (AiToolAccessPolicy::runsArbitraryCode(tc.name, accessDec.normalizedArgs) &&
        !confirmToolCall(tc.name, accessDec.normalizedArgs, scriptWarning(tc.name))) {
        finishSingleToolCall(tc, declinedToolResult(), false, false);
        return;
    }
    snapshotLocalToolPathsBeforeWrite(tc.name, accessDec.normalizedArgs);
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
    auto asyncTimer = std::make_shared<QElapsedTimer>();
    asyncTimer->start();
    auto metricRecorded = std::make_shared<std::atomic_bool>(false);

    const bool dispatched = AiHostRegistry::host()->executeAsyncHostReadTool(
        tc.name,
        preparedArgs,
        cancelFlag,
        [guard, tc, token, isAutoBgKb, cancelFlag, asyncTimer, metricRecorded](QJsonObject res) {
            if (!metricRecorded->exchange(true, std::memory_order_relaxed)) {
                const bool wasCancelled =
                    (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) ||
                    res.value(QStringLiteral("cancelled")).toBool(false) ||
                    res.value(QStringLiteral("error_code")).toString().compare(QLatin1String("cancelled"), Qt::CaseInsensitive) == 0;
                const QString outcome = wasCancelled
                    ? QStringLiteral("cancelled")
                    : (res.value(QStringLiteral("ok")).toBool(false)
                           ? QStringLiteral("succeeded")
                           : QStringLiteral("technical_failed"));
                AiRuntimeTelemetry::instance().recordMetricsDelta(
                    QStringLiteral("tool_attempt"),
                    outcome,
                    asyncTimer->elapsed(),
                    QJsonObject{
                        {QStringLiteral("tool_name"), tc.name},
                        {QStringLiteral("runner_type"), QStringLiteral("legacy_chat")},
                        {QStringLiteral("execution_mode"), QStringLiteral("interactive")},
                        {QStringLiteral("provider_type"), QStringLiteral("not_used")}
                    });
            }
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

    // Track active project ID, involved projects & confidential records (filtering bulk catalog dumps)
    {
        trackPrivacyContext(tc.name, tc.arguments, toolResult);

        int seenPid = tc.arguments.value("project_id").toInt(0);
        if (seenPid <= 0 && toolResult.value("result").isObject()) {
            seenPid = toolResult.value("result").toObject().value("project_id").toInt(0);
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
        ingestToolResultDeliverables(tc.name, tc.arguments, toolResult, wasStaged,
                                     extractedImages, extractedFiles);
        if (!wasStaged) {
            recordTouchedLocalToolPathsAfterWrite(tc.name, tc.arguments, toolResult,
                                                  toolResult.value(QStringLiteral("ok")).toBool(false));
        } else if (stagesLocalFolderWrites()) {
            syncOverlayDraftsToStagedActions();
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
    // A summary cut in the middle would silently replace the lost part of the history.
    if (response.ok && response.incompleteReason.isEmpty() &&
        response.toolCalls.isEmpty() && compactContent.trimmed().size() >= 80 &&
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
    if (mProfiles.isEmpty() && !mCustomCoreTransport) {
        mAgentTelemetryBar->updateContextBudget(AiMeasuredContextBudget()); // no model, no window to fill
        return;
    }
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
    if (mProfiles.isEmpty() && !mCustomCoreTransport) {
        mLastStatusContextPercent = 0;
        applyStatusLabelStyle(0);
        mStatusLabel->setText(tr("Модель не подключена"));
        mStatusLabel->setToolTip(tr("Откройте «Настройки → Модели» и добавьте профиль."));
        return;
    }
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
            .arg(mHasCostInfo ? tr("\n• Стоимость: $%1").arg(mSessionCostUsd, 0, 'f', 4) : QString()) +
        QStringLiteral("\n\n") + AiLlmClient::capabilitySummary(profile));
}

void AiChatSessionPane::setBusy(bool busy)
{
    if (busy && mQualityObserver) mQualityObserver->onTurnStarted();
    else if (busy && mQualityBar) mQualityBar->notifyTurnStarted();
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
        mLastTerminalState.clear();
        mLastTerminalError.clear();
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

    if (!response.ok || !response.incompleteReason.isEmpty() || pid <= 0 || !mService) {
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
    req.perSpecialistContextWindowTokens = AiLlmClient::effectiveContextWindow(profile);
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
        selfGuard->refreshStageProgressFromWorkspace();
    };
    callbacks.onSpecialistCompleted = [&](const AiProjectTeamTaskSpec &task, const AiSpecialistProposal &prop, int, int) {
        if (prop.ok) doneTaskIds.insert(task.taskId);
        else failedTaskIds.insert(task.taskId);
        if (!selfGuard) return;
        if (selfGuard->mAgentTelemetryBar) {
            selfGuard->mAgentTelemetryBar->updateDependencyPlan(makeTeamPlanJson());
            selfGuard->mAgentTelemetryBar->updateSpecialistCompleted(prop.toJson());
        }
        selfGuard->refreshStageProgressFromWorkspace();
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
    refreshStageProgressFromWorkspace();
    refreshContextBudgetIndicator();
    updateIdleStatusLabel();
    scheduleSessionSave(60);
    return mLastProjectTeamReport;
}

void AiChatSessionPane::ingestToolResultDeliverables(const QString &toolName,
                                                     const QJsonObject &toolArguments,
                                                     const QJsonObject &toolResult,
                                                     bool wasStaged,
                                                     QList<AiChatImageItem> &extractedImages,
                                                     QList<AiChatFileCard> &extractedFiles)
{
    Q_UNUSED(wasStaged);
    const QJsonObject resObjForLog = toolResult.value(QStringLiteral("result")).isObject()
        ? toolResult.value(QStringLiteral("result")).toObject()
        : toolResult;

    const QString explicitSlotId = toolArguments.value(QStringLiteral("deliverable_slot_id")).toString(
        resObjForLog.value(QStringLiteral("deliverable_slot_id")).toString()).trimmed();
    const QString explicitReplacesFile = toolArguments.value(QStringLiteral("replaces_file")).toString(
        resObjForLog.value(QStringLiteral("replaces_file")).toString()).trimmed();

    QString srcInPath;
    for (const char *inKey : {"file_path", "input_path", "source_path", "docx_path",
                              "xlsx_path", "dwg_path", "pdf_path", "document_path",
                              "workbook_path", "template_path", "path"}) {
        const QString cand = toolArguments.value(QLatin1String(inKey)).toString().trimmed();
        if (!cand.isEmpty()) {
            srcInPath = cand;
            break;
        }
    }
    const QString continuedDraft = resObjForLog.value(QStringLiteral("continued_from_draft")).toString(
        resObjForLog.value(QStringLiteral("source_path")).toString(
            resObjForLog.value(QStringLiteral("input_path")).toString())).trimmed();
    if (srcInPath.isEmpty()) srcInPath = continuedDraft;

    // For script-execution tools (Python, AutoCAD script, CAD script, PowerShell), inspect the script text
    // for references to an active session deliverable so rewrites via scripts stay linked to the same slot!
    if (srcInPath.isEmpty()) {
        for (const char *scriptKey : {"code", "script", "python_code", "cad_script", "command"}) {
            const QString scriptTxt = toolArguments.value(QLatin1String(scriptKey)).toString();
            if (!scriptTxt.isEmpty()) {
                const QString refFile = mDeliverables.detectReferencedSlotFile(scriptTxt);
                if (!refFile.isEmpty()) {
                    srcInPath = refFile;
                    break;
                }
            }
        }
    }

    QStringList extraKeys;
    if (!continuedDraft.isEmpty()) extraKeys.append(continuedDraft);
    const QString rawOutPath = resObjForLog.value(QStringLiteral("output_path")).toString().trimmed();
    const QString stagedPath = resObjForLog.value(QStringLiteral("staged_file_path")).toString().trimmed();
    if (!rawOutPath.isEmpty()) extraKeys.append(rawOutPath);
    if (!stagedPath.isEmpty()) extraKeys.append(stagedPath);

    int effPlotId = resObjForLog.value(QStringLiteral("plot_id")).toInt(
        toolArguments.value(QStringLiteral("plot_id")).toInt(
            toolArguments.value(QStringLiteral("plot_id_new")).toInt(0)));
    if (effPlotId <= 0 && toolArguments.value(QStringLiteral("drawings")).isArray()) {
        const QJsonArray drArr = toolArguments.value(QStringLiteral("drawings")).toArray();
        if (!drArr.isEmpty() && drArr.first().isObject()) {
            effPlotId = drArr.first().toObject().value(QStringLiteral("plot_id")).toInt(0);
        }
    }
    if (effPlotId <= 0 && toolArguments.value(QStringLiteral("plot_ids")).isArray()) {
        const QJsonArray pidArr = toolArguments.value(QStringLiteral("plot_ids")).toArray();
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
            const bool isEditorTool = planModeFileEditorTools().contains(toolName) &&
                                      !isExplicitOutputOnlyTool(toolName);
            const QString reqOut = extractRequestedLocalOutputPath(toolArguments, isEditorTool, mAttachedLocalFolders);
            if (!reqOut.isEmpty()) {
                resolveAttachedLocalOutputPath(reqOut, mAttachedLocalFolders, &localTarget);
            }
        }
        if (!localTarget.isEmpty()) {
            canonicalTargetKey = QStringLiteral("local:%1").arg(QDir::cleanPath(localTarget).toLower());
            extraKeys.append(canonicalTargetKey);
        }
    }

    QString inheritedSlotId = explicitSlotId;
    if (canonicalTargetKey.isEmpty() && !srcInPath.isEmpty()) {
        const QString srcClean = QDir::cleanPath(srcInPath).toLower();
        for (int i = mTurnFinalFiles.size() - 1; i >= 0; --i) {
            if (QDir::cleanPath(mTurnFinalFiles.at(i).filePath).toLower() == srcClean) {
                if (!mTurnFinalFiles.at(i).targetKey.isEmpty()) {
                    canonicalTargetKey = mTurnFinalFiles.at(i).targetKey;
                    extraKeys.append(canonicalTargetKey);
                }
                if (inheritedSlotId.isEmpty() && !mTurnFinalFiles.at(i).slotId.isEmpty()) {
                    inheritedSlotId = mTurnFinalFiles.at(i).slotId;
                }
                break;
            }
        }
        if (inheritedSlotId.isEmpty()) {
            inheritedSlotId = mDeliverables.findSlotIdByFilePath(srcInPath);
        }
        if (canonicalTargetKey.isEmpty()) {
            const QString regTk = mDeliverables.findTargetKeyByFilePath(srcInPath);
            if (!regTk.isEmpty()) {
                canonicalTargetKey = regTk;
                extraKeys.append(canonicalTargetKey);
            }
        }
        if (canonicalTargetKey.isEmpty()) {
            for (int ti = mTranscript.size() - 1; ti >= 0 && canonicalTargetKey.isEmpty(); --ti) {
                const auto &prevFiles = mTranscript.at(ti).files;
                for (int fi = prevFiles.size() - 1; fi >= 0; --fi) {
                    const auto &pfc = prevFiles.at(fi);
                    if (QDir::cleanPath(pfc.filePath).toLower() == srcClean) {
                        canonicalTargetKey = !pfc.targetKey.isEmpty() ? pfc.targetKey : srcClean;
                        extraKeys.append(canonicalTargetKey);
                        if (inheritedSlotId.isEmpty() && !pfc.slotId.isEmpty()) {
                            inheritedSlotId = pfc.slotId;
                        }
                        break;
                    }
                }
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

    const bool isCad3dCap3 = (toolName == QLatin1String("build_cad_3d") &&
                              toolArguments.value(QStringLiteral("mode")).toString().trimmed()
                                  .compare(QLatin1String("capabilities"), Qt::CaseInsensitive) == 0);
    if (toolName == QLatin1String("publish_dwg_album")) {
        const int albProjId = toolArguments.value(QStringLiteral("project_id")).toInt(0);
        const QString albSec = toolArguments.value(QStringLiteral("section")).toString().trimmed().toLower();
        const QString albDir = toolArguments.value(QStringLiteral("input_dir")).toString(
            toolArguments.value(QStringLiteral("folder_path")).toString()).trimmed();
        const QString albumKey = effPlotId > 0
            ? QStringLiteral("album:plot:%1").arg(effPlotId)
            : (albProjId > 0
                   ? QStringLiteral("album:project:%1|%2").arg(albProjId).arg(albSec)
                   : (!albDir.isEmpty()
                          ? QStringLiteral("album:dir:%1").arg(QDir::cleanPath(albDir).toLower())
                          : QStringLiteral("album:default")));
        extraKeys.append(albumKey);
        canonicalTargetKey = albumKey;
    } else if (toolName == QLatin1String("extract_dwg_boq")) {
        const int boqProjId = toolArguments.value(QStringLiteral("project_id")).toInt(0);
        const QString boqKey = effPlotId > 0
            ? QStringLiteral("boq:plot:%1").arg(effPlotId)
            : (boqProjId > 0 ? QStringLiteral("boq:project:%1").arg(boqProjId) : QStringLiteral("boq:default"));
        extraKeys.append(boqKey);
        if (canonicalTargetKey.isEmpty()) canonicalTargetKey = boqKey;
    } else if (planModeHeavyFileGeneratorTools().contains(toolName) && !isCad3dCap3) {
        const QJsonObject gs = toolArguments.value(QStringLiteral("gost_sheet")).toObject();
        const QString gCode = toolArguments.value(QStringLiteral("code")).toString(
            gs.value(QStringLiteral("code")).toString()).trimmed().toLower();
        const QString gSheet = toolArguments.value(QStringLiteral("sheet")).toString(
            gs.value(QStringLiteral("sheet")).toString()).trimmed().toLower();
        const QString gName = toolArguments.value(QStringLiteral("name")).toString(
            toolArguments.value(QStringLiteral("title")).toString(
                toolArguments.value(QStringLiteral("name_top")).toString(
                    gs.value(QStringLiteral("name")).toString()))).trimmed().toLower();
        const QString genKey = (!gCode.isEmpty() || !gSheet.isEmpty() || !gName.isEmpty())
            ? QStringLiteral("gen:%1|%2|%3|%4").arg(toolName, gCode, gSheet, gName)
            : QStringLiteral("gen:%1").arg(toolName);
        extraKeys.append(genKey);
        if (canonicalTargetKey.isEmpty()) {
            canonicalTargetKey = genKey;
        }
    }

    for (auto &fc : extractedFiles) {
        if (fc.sourceTool.isEmpty()) fc.sourceTool = toolName;
        if (!inheritedSlotId.isEmpty() && fc.slotId.isEmpty()) {
            // Only inherit slotId onto same-kind files (e.g. don't put a PDF into a DOCX slotId directly;
            // AiSessionDeliverables::resolveDerivedTargetKey links companion PDFs via derived_from:doc_1!)
            const auto *existingSlot = mDeliverables.findSlotById(inheritedSlotId);
            if (!existingSlot || existingSlot->kind.isEmpty() ||
                existingSlot->kind.compare(fc.kind, Qt::CaseInsensitive) == 0) {
                fc.slotId = inheritedSlotId;
            }
        }
        if (!explicitReplacesFile.isEmpty() && fc.replacesFile.isEmpty()) {
            fc.replacesFile = explicitReplacesFile;
        }
        if (!srcInPath.isEmpty() && fc.sourceInputPath.isEmpty() &&
            QDir::cleanPath(fc.filePath).compare(QDir::cleanPath(srcInPath), Qt::CaseInsensitive) != 0) {
            fc.sourceInputPath = QDir::cleanPath(srcInPath);
        }
        if (!canonicalTargetKey.isEmpty() && !fc.targetKey.startsWith(QLatin1String("plot:"), Qt::CaseInsensitive)) {
            fc.targetKey = canonicalTargetKey;
        }
    }
    if (!canonicalTargetKey.isEmpty()) {
        for (auto &im : extractedImages) {
            if (!im.targetKey.startsWith(QLatin1String("plot:"), Qt::CaseInsensitive)) {
                im.targetKey = canonicalTargetKey;
            }
        }
    }

    const bool skipDiagnosticRenderForFinal =
        isReadOnlyDiagnosticRenderTool(toolName) &&
        rawOutPath.isEmpty() &&
        stagedPath.isEmpty();

    if (!skipDiagnosticRenderForFinal) {
        recordTurnFinalVisualsAndFiles(toolName, extractedImages, extractedFiles, srcInPath, extraKeys);
    }
}
