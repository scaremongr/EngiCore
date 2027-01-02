#ifndef AICHATSESSIONPANE_H
#define AICHATSESSIONPANE_H

#include "AiCoreUi_global.h"
#include "AiAgentService.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiSessionDeliverables.h"
#include "artifacts/AiDraftTransaction.h"
#include "artifacts/AiWorkspaceOverlay.h"
#include "runtime/AiEditSelfVerificationGate.h"
#include "runtime/AiModelTransport.h"
#include "AiSessionsSidebar.h"
#include "AiSettingsDialog.h"
#include "AiTranscriptRenderer.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QSet>
#include <QUrl>
#include <QWidget>

#include <atomic>
#include <functional>
#include <memory>

class QDialog;
class QDragEnterEvent;
class QDragLeaveEvent;
class QDragMoveEvent;
class QDropEvent;
class QComboBox;
class QFrame;
class AiQualityBar;
class AiQualityObserver;
class AiStageProgressPanel;
class QGridLayout;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QTextBrowser;
class QTimer;
class QVBoxLayout;
class AiAgentRunner;
class AiAgentService;
class AiAgentTelemetryBar;
class AiBridgeServer;
class AiElidedStripLabel;
class AiIfc3dViewerWidget;
class AiSlimActivityProgress;

struct AiAttachedDoc {
    int plotId = 0;
    QString label;
};

struct AiQuickChoice {
    QString shortLabel;
    QString fullText;
};

class AICOREUI_EXPORT AiChatSessionPane : public QWidget
{
    Q_OBJECT
    friend class tst_AiCore;
    friend class tst_AiDrawingUi;
    friend class tst_AiStabilization101;
public:
    explicit AiChatSessionPane(AiAgentService *service,
                               AiBridgeServer *bridge,
                               const AiSettingsData &sharedSettings,
                               bool hasCustomSystemPrompt,
                               AiExecutionMode executionMode,
                               const QString &existingSessionId = QString(),
                               QWidget *parent = nullptr);
    ~AiChatSessionPane() override;

    QString sessionId() const { return mCurrentSessionId; }
    QString sessionTitle() const;
    int sessionProjectId() const { return mCurrentSessionProjectId; }
    bool isBusy() const { return mBusy || mApplyingPlan; }
    bool isApplyingPlan() const { return mApplyingPlan; }
    int busyElapsedSeconds() const { return (isBusy() && mBusyElapsed.isValid()) ? static_cast<int>(mBusyElapsed.elapsed() / 1000) : 0; }
    int stagedActionsCount() const { return mStagedActions.size(); }
    const QList<AiStagedAction> &stagedActions() const { return mStagedActions; }
    void approveStagedActions(const QList<int> &indices) { applyStagedActions(indices); }
    void discardAllStagedActions() { onDiscardPlanClicked(); }
    /// S2-06: 1-click byte-for-byte rollback of local file changes from the last Autonomous turn.
    bool hasUndoableTurnFileChanges() const { return mLastTurnFileJournal.hasRollbackableChanges(); }
    bool undoLastTurnFileChanges(QString *summaryOut = nullptr);
    QPushButton *undoLastTurnFilesButton() const { return mUndoTurnFilesBtn; }
    bool isWaitingUserChoice() const;
    bool hasUnreadUpdate() const { return mHasUnreadUpdate; }
    bool hasLastError() const { return mHasLastError; }
    bool hasUserMessages() const;
    bool hasUnsentDraft() const;
    QString unsentDraft() const;
    /// Name the user asked for, when `filePath` is a working copy of a file that waits for approval; empty otherwise.
    QString draftTargetName(const QString &filePath) const;
    void replaceDraftBySavedFile(const QString &draftPath, const QString &savedPath);
    QString lastAssistantPreviewText() const;
    bool isDirty() const { return mSessionDirty; }
    QString activeProfileId() const { return mActiveProfileId; }

    AiSessionListItemData liveSummaryData(bool isActiveSelected) const;

    void setActiveInView(bool active);
    void renameSessionTitle(const QString &newTitle);
    void stopExecution();
    void saveSessionNow();
    void setQualityPilotDirectory(const QString &path);
    AiStageProgressPanel *stageProgressPanel() const { return mStageProgressPanel; }
    void scheduleSessionSave(int delayMs = 250);
    void applySharedSettings(const AiSettingsData &shared,
                             bool hasCustomSystemPrompt,
                             bool syncProfileToGlobal);
    void applyThemeAndFont();
    void populateWorkflowsMenu(QMenu *targetMenu);
    void focusInput();

    /// Triggers invoked from outer AiChatDockWidget header bar
    void triggerRetryLast() { onRetryLastClicked(); }
    void triggerToggleSearch() { onToggleChatSearch(); }
    void triggerExportReport() { onExportReportClicked(); }
    void triggerSessionInfo() { onSessionInfoClicked(); }
    void triggerCompactConversation() { onCompactConversationClicked(); }
    void triggerOpenProjectKnowledge() { onOpenProjectKnowledgeClicked(); }
    void triggerOpenMarkdownFile() { onOpenMarkdownFileClicked(); }
    void triggerOpenUserHelp() { onOpenUserHelpClicked(); }
    void triggerOpenDomainGuide() { onOpenDomainGuideClicked(); }
    void triggerOpenEvalDialog();
    void submitPromptText(const QString &prompt, bool sendNow = true);
    void openDrawingMarkupForLocalFile(const QString &filePath);
    void openIfc3dViewerForLocalFile(const QString &filePath);
    AiIfc3dViewerWidget *openEmbeddedIfc3dViewerDialog(const QString &filePath, const QString &caption = QString());
    AiIfc3dViewerWidget *embeddedIfc3dViewer() const;
    void activateChatLink(const QUrl &url) { onAnchorClicked(url); }
    static QDialog *createToolLogDialog(
        const AiToolLogEntry &entry,
        bool darkTheme,
        QWidget *parent = nullptr,
        std::function<void(const QString &, const QString &)> onOpenArtifact = {},
        std::function<void(const QString &)> onRevealArtifact = {});
    void openArtifactContextually(const QString &filePath,
                                  const QString &caption = QString(),
                                  bool forceSystemApp = false);
    void revealArtifactInFolder(const QString &filePath) { revealFileInExplorer(filePath); }
    QStringList attachedLocalFiles() const { return mAttachedLocalFiles; }
    QStringList attachedLocalFolders() const { return mAttachedLocalFolders; }
    QList<QPair<QString, QString>> generatedArtifactFiles() const;
    const AiSessionDeliverables &sessionDeliverables() const { return mDeliverables; }
    void setArtifactActionInterceptor(std::function<bool(const QString &actionKind, const QString &filePath)> interceptor);

    /// Attach one or more VProject documents (plotId, display label) to the chat context.
    /// If startReview is true, immediately launches a comprehensive Document Review prompt.
    void attachDocuments(const QList<QPair<int, QString>> &docs, bool startReview = false);

    /// Attach one or more local files (e.g. via Drag & Drop or File picker) to the chat context.
    void attachLocalFiles(const QStringList &filePaths);

    /// Attach one or more local folders (e.g. via Drag & Drop or Folder picker) to the chat context.
    /// Grants read-only folder listing (list_attached_folder) strictly scoped to these folder roots.
    void attachLocalFolders(const QStringList &folderPaths);
    QString checkAttachedFolderTwinSync(bool postSystemNote = true);
    QString currentProjectTwinSummary(bool *hasTwinOut = nullptr,
                                      bool *inSyncOut = nullptr,
                                      QString *tooltipOut = nullptr,
                                      QString *folderOut = nullptr) const;
    void setProjectTeamMode(bool enabled);
    bool isProjectTeamMode() const { return mProjectTeamMode; }
    QJsonObject runProjectTeamSession(const QString &userGoal = QString(), const QString &explicitTwinPath = QString());
    QJsonObject lastProjectTeamReport() const { return mLastProjectTeamReport; }

    /// Launch an automated prompt triggered by AiSchedulerManager.
    /// Automatically uses safe PlanStaging if session was in modal AskBeforeWrite mode.
    bool launchScheduledPrompt(const QString &scheduleId,
                               const QString &scheduleTitle,
                               const QString &cronHuman,
                               const QString &prompt,
                               int projectId = 0);

    /// AG02 toggle: route turn execution through headless Core AiAgentRunner with weak lifetime guard.
    void setUseCoreAgentRunner(bool enabled) { mUseCoreAgentRunner = enabled; }
    bool useCoreAgentRunner() const { return mUseCoreAgentRunner; }
    void setForceCoreRunnerOnLiveChat(bool enabled) { mForceCoreRunnerOnLiveChat = enabled; }
    bool forceCoreRunnerOnLiveChat() const { return mForceCoreRunnerOnLiveChat; }
    void setCoreRunnerTransport(std::shared_ptr<IAiModelTransport> transport) { mCustomCoreTransport = std::move(transport); }
    std::shared_ptr<AiAgentRunner> coreAgentRunner() const { return mActiveCoreRunner; }
    AiAgentTelemetryBar *agentTelemetryBar() const { return mAgentTelemetryBar; }
    void setTelemetryBarPinnedVisible(bool pinned);
    AiLlmClient *llmClient() const { return mLlmClient; }
    const QList<AiToolLogEntry> &toolLogs() const { return mToolLogs; }
    AiRunDeliveryStatus lastDeliveryStatus() const { return mLastDeliveryStatus; }
    QString lastDeliveryReason() const { return mLastDeliveryReason; }
    const AiTargetVerificationLedger &turnVerificationLedger() const { return mTurnVerificationLedger; }

    static bool resolveAttachedLocalOutputPath(const QString &requestedPath,
                                               const QStringList &attachedFolders,
                                               QString *resolvedPathOut,
                                               QString *errorOut = nullptr);
    static bool executeLocalFileSaveAction(const QString &sourceDraftPath,
                                           const QString &targetPath,
                                           const QStringList &attachedFolders,
                                           QString *errorOut = nullptr);
    static QString buildAttachedFolderTwinDigestBlock(const QString &folderPath,
                                                      int maxTokens = 1600,
                                                      QString *twinPathOut = nullptr,
                                                      bool *inSyncOut = nullptr,
                                                      QString *statusBadgeOut = nullptr,
                                                      QString *irSha256Out = nullptr,
                                                      QString *errorOut = nullptr);
    void setAttachBarCollapsed(bool collapsed);
    void setSidePreviewAvailable(bool available) { mSidePreviewAvailable = available; }

signals:
    void statusChanged(const QString &sessionId);
    void sessionPersisted(const QString &sessionId);
    void sessionFilesChanged(const QString &sessionId);
    void previewInSidePaneRequested(const QString &filePath);
    void artifactActionTriggered(const QString &actionKind, const QString &filePath);
    void openIfc3dViewerRequested(const QString &ifcPath);
    void projectTwinStatusChanged(const QString &summaryText,
                                  const QString &tooltipText,
                                  bool hasTwin,
                                  bool inSync,
                                  const QString &folderPath);
    void scheduledRunFinished(const QString &scheduleId,
                              const QString &sessionId,
                              bool ok,
                              const QString &previewOrError);
    void settingsRequested(int initialTab);
    void globalPrefsChanged(const QString &activeProfileId,
                            AiExecutionMode execMode,
                            AiReasoningEffort reasoning,
                            AiToolScope scope,
                            bool economyMode);
    void fontSizeDeltaRequested(int delta);
    void qualityBarVisibilityChanged(bool visible);

protected:
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private slots:
    void onSendClicked();
    void onStopClicked();
    void onClearClicked();
    void onRetryLastClicked();
    void onCompactConversationClicked();
    void onSettingsClicked();
    void onSettingsClickedAtTab(int initialTab);
    void onAttachFileClicked();
    void onAttachFolderClicked();
    void onExportReportClicked();
    void onSessionInfoClicked();
    void onReviewAttachedDocsClicked();
    void onRegisterScanInCorrespondenceClicked();
    void onClearAttachedDocsClicked();
    void rebuildAttachActionsMenu();
    void onToggleChatSearch();
    void onChatSearchFind(bool backward);
    void onFontDecreaseClicked();
    void onFontIncreaseClicked();
    void onProfileChanged(int index);
    void onExecutionModeChanged(int index);
    void onReasoningEffortChanged(int index);
    void onToolScopeChanged(int index);
    void onEconomyModeToggled(bool checked);
    void onProjectTeamModeToggled(bool checked);
    void rebuildWorkflowsMenu();
    void onManageCustomWorkflowsClicked();
    void onReviewPlanClicked();
    void onApproveAllStagedClicked();
    void onDiscardPlanClicked();
    void onUndoLastTurnFilesClicked();
    void onManageSessionsClicked();
    void rebuildSessionsMenu();
    void onOpenProjectKnowledgeClicked();
    void onOpenMarkdownFileClicked();
    void onOpenUserHelpClicked();
    void onOpenDomainGuideClicked();
    void onAnchorClicked(const QUrl &url);
    void onLlmStreamDelta(const QString &textChunk);
    void onLlmStreamReasoningDelta(const QString &reasoningChunk);
    void onLlmStreamToolCallStarted(const QString &toolName);
    void onLlmChatFinished(const AiLlmResponse &response);
    void onBgKnowledgeFinished(const AiLlmResponse &response);

private:
    void setupUi();
    void loadSettings();
    void saveSettings();
    void refreshProfileComboLabels();
    void updatePrivacyBadge();
    QList<int> collectInvolvedProjectIds(int extraProjectId = 0) const;
    bool prepareProtectedOutbound(const QString &purpose,
                                  const AiProviderProfile &profile,
                                  const QJsonArray &rawMessages,
                                  int extraProjectId,
                                  QJsonArray &outboundMessagesOut,
                                  AiChatOptions &optsInOut,
                                  bool *usedMaskingOut = nullptr,
                                  bool showBlockInChat = true);
    AiLlmResponse unmaskResponseIfNeeded(const AiLlmResponse &resp, bool wasMasked) const;
    void scheduleTempFilesCleanup();
    void resetConversation();
    void saveCurrentSession(bool sync = false);
    void loadSessionById(const QString &sessionId);
    void openProjectKnowledgeViewer(int projectId);
    int detectActiveProjectId() const;
    void sendChatCompletionRequest();
    void updateStagingBar();
    void updateDeliverablesBar();
    bool applyDeliverableVersioningAcrossTurns(QList<AiChatFileCard> &newFiles);
    void reconcileDeliverableVersioning();
    void updateAttachmentsBar();
    void updateTwinStatusUi();
    void showQuickChoices(const QList<AiQuickChoice> &choices,
                          const QString &questionTitle = QString(),
                          bool allowMultiple = false);
    void rebuildQuickChoicesUi();
    void clearQuickChoicesLayout();
    void hideQuickChoices();
    static QList<AiQuickChoice> extractQuickChoices(const QString &assistantMarkdown,
                                                    bool *suggestMultiple = nullptr);
    void rerenderTranscript();
    void showToolLogDialog(int index);
    void applyStagedActions(const QList<int> &indices);
    void processNextStagedAction();
    void finishStagedActionStep(int idx, const AiStagedAction &act, const QJsonObject &res);
    void finalizePlanApply();
    QJsonObject handleToolInPlanMode(const AiToolCall &tc, const AiToolExecutionContext &accessCtx);
    void syncOverlayDraftsToStagedActions();
    static QString describeAction(const QString &toolName, const QJsonObject &args);
    static QString formatPlotLabel(int plotId, const QJsonObject &fallbackObj = QJsonObject());
    static QString formatProjectLabel(int projectId, const QJsonObject &fallbackObj = QJsonObject());
    static QString formatToolTarget(const QString &toolName, const QJsonObject &args, const QJsonObject &resObj = QJsonObject());
    static QString formatToolOutcome(const QString &toolName, const QJsonObject &args, const QJsonObject &resObj);
    bool isDarkTheme() const;
    AiProviderProfile currentProfile() const;
    AiProviderProfile helperProfile() const;
    QJsonArray activeToolsForCurrentTurn() const;
    void expandToolGroupsForTurn(const QString &userText);
    QString effectiveSystemPrompt() const;
    QString sessionMediaDir() const;
    void openGalleryAt(const QList<AiChatImageItem> &images, int index);
    void openLocalFileOrViewer(const QString &filePath, const QString &caption = QString());
    void previewDeliverableFile(const QString &filePath, const QString &caption = QString());
    void previewAttachedLocalFile(const QString &filePath);
    void previewAttachedPlot(int plotId, const QString &label);
    void openDrawingMarkupEditor(const QString &dwgPath,
                                 int plotId = 0,
                                 const QString &caption = QString(),
                                 const QString &initialLayout = QString());
    void submitDrawingMarkupSubmission(const struct AiDrawingMarkupSubmission &sub);
    void revealFileInExplorer(const QString &filePath);
    void notifySessionFilesChanged();
    void openOfficeArtifactPreview(const QString &filePath, const QString &caption);
    bool interceptArtifactAction(const QString &actionKind, const QString &filePath);
    void exportMessageToWord(int entryIndex);
    void exportMessageToMarkdown(int entryIndex);
    int lastAssistantEntryIndex() const;
    void recordTurnFinalVisualsAndFiles(const QString &toolName,
                                        const QList<AiChatImageItem> &imgs,
                                        const QList<AiChatFileCard> &files,
                                        const QString &sourceInputPath = QString(),
                                        const QStringList &extraSupersedeKeys = QStringList());
    void ingestToolResultDeliverables(const QString &toolName,
                                      const QJsonObject &toolArguments,
                                      const QJsonObject &toolResult,
                                      bool wasStaged,
                                      QList<AiChatImageItem> &extractedImages,
                                      QList<AiChatFileCard> &extractedFiles);
    void flushTurnFinalVisualsIfAny();
    AiStagedAction upsertStagedUploadAction(AiStagedAction act, const QString &sourceDraftPath = QString());
    bool tryStageLocalFolderSaveAction(const QString &sourceToolName,
                                         const QJsonObject &origArgs,
                                         const QString &draftOutPath,
                                         const QString &srcDraftPath,
                                         QJsonObject &resultEnvelope,
                                         bool &wasStaged);
    bool tryStageLocalFolderPackageAction(const QString &sourceToolName,
                                            const QJsonObject &origArgs,
                                            QJsonObject &resultEnvelope,
                                            bool &wasStaged);
    bool prepareAutocadScriptPlanArgs(const QJsonObject &origArgs,
                                      QJsonObject &sandboxArgs,
                                      QString &resolvedTargetOut,
                                      QJsonObject &errorEnvelopeOut) const;
    void stageAutocadScriptPlanResults(const QJsonObject &origArgs,
                                       const QString &resolvedTargetOut,
                                       QJsonObject &resultEnvelope,
                                       bool &wasStaged);
    static QString makeCleanStagedFilePath(const QString &rawPath, const QJsonObject &uploadArgs);
    /// Greeting of an empty session, or how to connect a model when there is none.
    QString welcomeNoteHtml() const;
    /// The list of failed steps that the runner adds names tools by code; the user sees the names of the actions.
    static QString withActionNames(const QString &answer);
    static void extractToolVisualsAndFiles(const QString &toolName,
                                           const QJsonObject &resObj,
                                           const QJsonArray &visionImages,
                                           const QString &mediaDir,
                                           QList<AiChatImageItem> &imagesOut,
                                           QList<AiChatFileCard> &filesOut);

    void appendCleanHtmlBlock(const QString &html);
    void appendWelcomeQuickStartCards();
    void dismissWelcomeQuickStartCards();
    void appendUserOrAssistantMessage(const QString &roleTitle,
                                      bool isUser,
                                      const QString &markdown,
                                      const QList<AiChatImageItem> &images = {},
                                      const QList<AiChatFileCard> &files = {});
    void appendSystemNote(const QString &html, bool isError = false);
    void appendToolLogNote(int toolLogIndex);
    void scheduleStreamingPreviewRender();
    void flushStreamingPreview();
    void removeStreamingPreviewTail();
    void resetStreamingCursorState();
    void applyStatusLabelStyle(int contextPercent = 0);
    void updateIdleStatusLabel();
    void updateTuningButtonSummary();
    void onToggleTuningPopup();
    void applyCorporateProfileUsageDefaults(const AiProviderProfile &p, bool showNote);
    int estimateContextChars() const;
    bool compactConversation(bool userInitiated);
    void setBusy(bool busy);
    void setBusyPhase(const QString &phase);
    void onSpinnerTick();
    void sanitizeMessageHistory(bool wasStepLimitPause = false);
    int preserveInterruptedTurnContext(const QString &partialReasoning,
                                       const QString &partialAnswer,
                                       bool autoLoopAbort,
                                       const QString &loopReason = QString(),
                                       bool isHardCapOnly = false);
    void handleReasoningLoopAbort(const QString &loopReason, bool isHardCapOnly = false);
    bool stripVisionImagesFromHistory(bool keepRecent = false);
    void maybeTriggerBackgroundKnowledgeUpdate(const QString &assistantReply);
    void runNextPendingToolCall();
    void dispatchHeavyToolAsync(const AiToolCall &tc,
                                const QJsonObject &effectiveArgs,
                                const AiToolExecutionContext &accessCtx,
                                bool planFileEditor,
                                bool planFileGenerator,
                                bool isAutoBgKb);
    void dispatchAsyncDbTool(const AiToolCall &tc,
                             const QJsonObject &effectiveArgs,
                             const AiToolExecutionContext &accessCtx,
                             bool isAutoBgKb);
    void finishSingleToolCall(const AiToolCall &tc,
                              QJsonObject toolResult,
                              bool wasStaged,
                              bool isAutoBgKb);
    void finishToolCallBatch();
    void cancelActiveToolWorker();
    void startSemanticCompaction(bool resumeChatAfter, bool userInitiated);
    void onSemanticCompactionFinished(const AiLlmResponse &response);
    void clearActiveStreamingUiState();
    void prepareCliStatefulResume(const AiProviderProfile &profile,
                                  const QJsonArray &outboundMsgs,
                                  const QJsonArray &tools,
                                  AiChatOptions &opts);
    void commitCliStatefulResume(const AiLlmResponse &resp, int messageCountUpperBound);
    void flushPendingChatAudit(const QString &cancelOrErrorNote = QString());
    AiTokenUsage recordTurnUsageAndSecurityAudit(const AiProviderProfile &profile,
                                                 const AiLlmResponse &resp,
                                                 bool isResumedCliTurn,
                                                 int msgCountSnapshot);
    void beginAutonomousTurnFileRollbackJournal();
    void snapshotLocalToolPathsBeforeWrite(const QString &toolName, const QJsonObject &args);
    /// Asks the user to approve one tool call. Unattended (scheduled) runs are never approved.
    bool confirmToolCall(const QString &toolName, const QJsonObject &args, const QString &why = QString());
    static QJsonObject declinedToolResult();
    static QString scriptWarning(const QString &toolName);
    /// Remembers projects and confidentiality marks met in a tool call for the outbound data policy.
    void trackPrivacyContext(const QString &toolName, const QJsonObject &args, const QJsonObject &result);
    void recordTouchedLocalToolPathsAfterWrite(const QString &toolName,
                                               const QJsonObject &args,
                                               const QJsonObject &result,
                                               bool ok);
    void finalizeTurnDeliveryFeedback(bool emptyAnswerWithoutLedger, bool runnerActive);

    AiAgentService *mService;
    AiBridgeServer *mBridge;
    AiLlmClient *mLlmClient;
    AiLlmClient *mBgKbClient = nullptr;
    AiLlmClient *mCompactClient = nullptr;

    QWidget *mTopToolbar = nullptr;
    QFrame *mComposerCard = nullptr;
    QWidget *mModeBar = nullptr;
    QPushButton *mTuningBtn = nullptr;
    QFrame *mTuningPopup = nullptr;
    QMenu *mWorkflowsMenu = nullptr;
    QMenu *mSessionsMenu = nullptr;
    QComboBox *mProfileCombo = nullptr;
    QComboBox *mModeCombo = nullptr;
    QComboBox *mScopeCombo = nullptr;
    QComboBox *mReasoningCombo = nullptr;
    QPushButton *mEconomyBtn = nullptr;
    QPushButton *mProjectTeamBtn = nullptr;
    QPushButton *mAttachFileBtn = nullptr;
    QTextBrowser *mChatView = nullptr;
    bool mChatAtEnd = true;
    QFrame *mChatSearchBar = nullptr;
    QLineEdit *mChatSearchEdit = nullptr;
    QLabel *mChatSearchStatus = nullptr;
    QPlainTextEdit *mInputEdit = nullptr;
    QPushButton *mSendBtn = nullptr;
    QPushButton *mStopBtn = nullptr;
    AiElidedStripLabel *mStatusLabel = nullptr;
    QLabel *mPrivacyStatusLabel = nullptr;
    int mLastPrivacyBadgeThemeKey = -1;

    // Quick-choice options widget (shown when assistant asks user to pick a next step)
    QFrame *mChoicesBar = nullptr;
    QLabel *mChoicesLabel = nullptr;
    QPushButton *mChoicesMultiToggle = nullptr;
    QVBoxLayout *mChoicesLayout = nullptr;
    QList<AiQuickChoice> mCurrentChoices;
    QString mCurrentChoicesTitle;
    bool mCurrentChoicesAllowMultiple = false;

    // Activity / spinner indicator bar (zero-reflow custom-painted widgets — no QProgressBar 60fps QSS storm!)
    QFrame *mActivityBar = nullptr;
    AiElidedStripLabel *mActivityLabel = nullptr;
    AiElidedStripLabel *mActivityThinkingLabel = nullptr;
    AiSlimActivityProgress *mActivityProgress = nullptr;
    QTimer *mSpinnerTimer = nullptr;
    QTimer *mDeferredSaveTimer = nullptr;
    QElapsedTimer mBusyElapsed;
    QString mBusyPhase;
    int mSpinnerFrame = 0;
    int mLastThinkingPreviewLen = -1;
    QString mCachedThinkingPreviewFlat;
    bool mBusy = false;
    bool mLastRequestHadImages = false;

    // Persistent session metadata
    QString mCurrentSessionId;
    QString mCurrentSessionTitle;
    QDateTime mCurrentSessionCreatedAt;
    int mCurrentSessionProjectId = 0;
    QSet<int> mInjectedKnowledgeProjects;
    QSet<QString> mShownCapabilityNotices;
    QSet<int> mAnnouncedAttachedPlots;
    QSet<QString> mAnnouncedAttachedFiles;
    QSet<QString> mAnnouncedAttachedFolders;
    QHash<QString, QString> mInjectedFolderTwinSig;
    QHash<QString, QString> mAttachedFolderTwinStatus;
    QHash<QString, bool> mAttachedFolderTwinInSync;
    QHash<QString, QString> mAttachedFolderTwinPath;
    QHash<QString, QJsonObject> mReadToolCache;
    QHash<int, QString> mActiveDwgDraftByPlotId; // Latest local DWG draft per plot_id for iterative multi-step editing
    QHash<QString, QString> mActiveTwinDraftByTargetPath; // Latest local project_twin.json draft in Plan Mode
    AiWorkspaceOverlay mWorkspaceOverlay; // Universal virtual workspace draft overlay (W3-04)
    AiTurnFileRollbackJournal mLastTurnFileJournal; // Per-turn file rollback journal for Autonomous mode (S2-06)
    bool stagesLocalFolderWrites() const;
    void syncWorkspaceOverlayConfig();
    void updateUndoTurnBarUi();
    QString resolveLocalToolFilePath(const QString &rawPath) const;
    QString resolveActiveTwinDraftForArgs(const QJsonObject &args) const;
    QString findActiveWorkspaceTwinPath() const;
    void refreshStageProgressFromWorkspace();
    QString activeDwgDraftPathForPlot(int plotId) const;
    int findTrackedDraftPlotIdByPath(const QString &filePath) const;

    void setDropHighlightVisible(bool visible);
    static QStringList extractLocalFilesFromMime(const class QMimeData *mime);
    static QStringList extractLocalFoldersFromMime(const class QMimeData *mime);
    void attachLocalPaths(const QStringList &paths);

    // Attached VProject documents & local files bar
    QLabel *mDropHintLabel = nullptr;
    QFrame *mAttachBar = nullptr;
    QToolButton *mAttachCollapseBtn = nullptr;
    QLabel *mAttachLabel = nullptr;
    QWidget *mAttachBodyWidget = nullptr;
    QWidget *mAttachTwinRowWidget = nullptr;
    QLabel *mAttachHintLabel = nullptr;
    QPushButton *mTwinStatusBtn = nullptr;
    QPushButton *mTwinCheckSyncBtn = nullptr;
    QPushButton *mTwinProjectTeamBtn = nullptr;
    QPushButton *mAttachActionsBtn = nullptr;
    QMenu *mAttachActionsMenu = nullptr;
    QPushButton *mRegisterCorrBtn = nullptr;
    QPushButton *mClearAttachBtn = nullptr;
    QLayout *mAttachChipsLayout = nullptr;
    bool mAttachBarCollapsed = false;
    QList<AiAttachedDoc> mAttachedDocs;
    QStringList mAttachedLocalFiles;
    QStringList mAttachedLocalFolders;
    QPointer<QDialog> mEmbeddedIfcViewerDialog;
    QPointer<AiIfc3dViewerWidget> mEmbeddedIfcViewer;

    // Staging / Plan review bar
    QFrame *mDeliverablesBar = nullptr;
    AiQualityBar *mQualityBar = nullptr;
    AiQualityObserver *mQualityObserver = nullptr;
    AiStageProgressPanel *mStageProgressPanel = nullptr;
    bool mShowQualityFeedbackBar = true;
    QVBoxLayout *mDeliverablesLayout = nullptr;
    QFrame *mStagingBar = nullptr;
    QLabel *mStagingLabel = nullptr;
    QPushButton *mReviewBtn = nullptr;
    QPushButton *mApproveBtn = nullptr;
    QPushButton *mDiscardBtn = nullptr;
    QFrame *mUndoTurnBar = nullptr;
    QLabel *mUndoTurnLabel = nullptr;
    QPushButton *mUndoTurnFilesBtn = nullptr;

    QJsonArray mMessages;
    QList<AiStagedAction> mStagedActions;
    QStringList mPendingPlanEvents;
    QList<AiToolLogEntry> mToolLogs;
    QList<AiTranscriptEntry> mTranscript;
    QList<AiCapturedTable> mCapturedTables;
    QList<AiCapturedCodeBlock> mCapturedCodeBlocks;
    int mAgentStepCount = 0;
    int mConsecutiveAutoNudgeCount = 0;
    int mTurnAutoNudgeCount = 0;
    int mTransientDegenerateRetryCount = 0;
    QStringList mTurnLoopAdvisoryReminders;
    AiTargetVerificationLedger mTurnVerificationLedger;
    QMap<QString, QString> mTurnPreToolTargetSha;
    AiRunDeliveryStatus mLastDeliveryStatus = AiRunDeliveryStatus::Answer;
    QString mLastDeliveryReason;
    QString mLastTerminalState;
    QString mLastTerminalError;
    bool mTurnHadMutationAttempt = false;
    int mConsecutiveChoiceErrors = 0;
    QString mLastToolCallSig;
    int mConsecutiveIdenticalToolCalls = 0;
    QString mLastFailedToolName;
    int mConsecutiveSameToolFailures = 0;
    AiToolLoopGuard mLoopGuard;
    QString mPendingLoopWarnHint;
    int mConsecutiveLoopBlocks = 0;
    bool mTurnToolLoopTripped = false;
    QString mTurnToolLoopReason;
    QStringList mPendingMidRunContextNotices;
    struct QuickStartCardRef {
        QString id;
        QString prompt;
    };
    int mMaxAgentSteps = 80;
    bool mPausedAtStepLimit = false;
    bool mPausedOnError = false;
    bool mWelcomeCardsVisible = false;
    int mWelcomeCardsAnchorPos = -1;
    bool mSessionDirty = false;
    QList<QuickStartCardRef> mDisplayedQuickCards;

    // Live SSE streaming state (O(1) incremental QTextDocument cursor updates)
    QString mStreamingBuffer;
    QString mStreamingReasoningBuffer;
    QString mPendingUncommittedAssistantText;
    QTimer *mStreamRenderTimer = nullptr;
    int mStreamBlockAnchorPos = -1;
    int mStreamBodyTailAnchorPos = -1;
    int mStreamCommittedOffset = 0;
    bool mStreamBodyStarted = false;
    bool mStreamThinkingCommitted = false;
    int mStreamThinkingEntryIdx = -1;
    int mLastLoopCheckChars = 0;
    int mAutoLoopRecoveryCount = 0;
    bool mForceLowReasoningNextStep = false;
    bool mForceOffReasoningNextStep = false;
    int mLastStreamRenderedChars = 0;
    int mLastStatusContextPercent = 0;

    // Bulk file-download runaway guard (per LLM step & per user turn)
    int mBatchFileReadsExecuted = 0;
    int mTurnFileReadsExecuted = 0;
    bool mBatchBulkGuardNotified = false;

    // Session token/cost telemetry
    int mSessionPromptTokens = 0;
    int mSessionCompletionTokens = 0;
    int mSessionCachedTokens = 0;
    int mLastPromptTokens = 0;
    int mMsgCountAtLastPrompt = 0;
    double mSessionCostUsd = 0.0;
    bool mHasCostInfo = false;

    // QUOTA01: stateful CLI (codex_cli/claude_cli) session resume state.
    QString mCliSessionId;
    QString mCliSessionProfileFingerprint;
    QHash<QString, QString> mCliSessionSyncedToolHashes;
    int mCliSessionLastSyncedMessageCount = 0;
    int mCliSessionHashPrefixCount = 0;
    QString mCliSessionPrefixHash;
    int mCliSessionCumulativePromptTokens = 0;
    int mCliSessionCumulativeCachedTokens = 0;
    int mCliSessionCumulativeCompletionTokens = 0;
    // Metadata of the in-flight request used to update the CLI session after success.
    bool mCliPendingStateful = false;
    bool mCliPendingResume = false;
    int mCliPendingMessageCount = 0;
    QString mCliPendingProfileFingerprint;
    QHash<QString, QString> mCliPendingSyncedToolHashes;
    QString mCliPendingPrefixHash;
    void resetCliSessionState();

    // Semantic LLM context compaction state
    int mPendingCompactSplitIndex = -1;
    int mPendingCompactTokensBefore = 0;
    bool mPendingCompactResumeChat = false;
    bool mPendingCompactUserInitiated = false;
    bool mOverflowRetryPending = false;
    bool mSkipPreTurnSemanticCompactionOnce = false;

    QList<AiProviderProfile> mProfiles;
    int mActiveProfileIndex = 0;
    QString mActiveProfileId;
    int mHelperProfileIndex = -1;
    bool mIsActiveInView = true;
    bool mHasUnreadUpdate = false;
    bool mHasLastError = false;
    QString mActiveScheduleRunId;
    qint64 mLastSpinnerEmitSec = -1;
    QString mSystemPrompt;
    bool mHasCustomSystemPrompt = false;
    AiExecutionMode mExecutionMode = AiExecutionMode::PlanStaging;
    AiReasoningEffort mReasoningEffort = AiReasoningEffort::Auto;
    AiToolScope mToolScope = AiToolScope::Auto;
    QSet<QString> mActiveToolGroups;
    bool mEconomyMode = false;
    bool mProjectTeamMode = false;
    std::shared_ptr<std::atomic_bool> mActiveProjectTeamCancelFlag;
    QJsonObject mLastProjectTeamReport;
    bool mReasoningFallbackPending = false;
    int mChatFontPointSize = 9;
    bool mAutoUpdateProjectKnowledge = true;
    bool mEnableStreaming = true;
    bool mEnablePromptCaching = true;

    // Privacy, DLP masking & outbound guardrails (vault lives ONLY in RAM)
    AiPrivacyConfig mPrivacyConfig;
    AiDlpVault mDlpVault;
    QSet<int> mSessionInvolvedProjectIds;
    bool mSessionHasConfidentialRecord = false;
    int mLastReportedDlpUniqueCount = 0;
    int mLastReportedUnmaskedImages = 0;
    bool mCurrentRequestMasked = false;
    bool mCompactRequestMasked = false;
    bool mBgKbRequestMasked = false;

    struct PendingChatAudit {
        bool active = false;
        QString purpose;
        AiProviderProfile profile;
        QList<int> projectIds;
        int messageCount = 0;
        qint64 payloadBytes = 0;
        AiOutboundTransformStats stats;
        bool zdrApplied = false;
        QString summary;
        QJsonObject details;
        qint64 startedAtMs = 0;
    };
    PendingChatAudit mPendingChatAudit;

    // Background automatic project knowledge tracking (per turn)
    bool mKbUpdatedThisTurn = false;
    bool mHadSubstantiveProjectReadThisTurn = false;
    int mLastTurnProjectId = 0;
    QString mLastTurnUserText;
    int mBgKbProjectId = 0;

    // Async sequential tool execution queue (keeps GUI responsive during OCR/DWG/Office)
    QList<AiToolCall> mPendingToolCalls;
    int mPendingToolIndex = 0;
    QJsonArray mTurnPendingVisionImages;
    QList<AiChatImageItem> mTurnFinalImages;
    QList<AiChatFileCard> mTurnFinalFiles;
    AiSessionDeliverables mDeliverables;
    int mDeliverablesTurnCounter = 0;
    QSet<QString> mCurrentTurnStagedActionIds;
    bool mTurnPausedForUserChoice = false;
    bool mTurnChoiceToolFailed = false;
    bool mTurnChoiceHandled = false;
    QString mTurnChoiceQuestion;
    QList<AiQuickChoice> mTurnStructuredChoices;
    bool mTurnChoiceAllowMultiple = false;
    QString mTurnAssistantContent;
    std::shared_ptr<std::atomic_bool> mActiveToolCancelFlag;
    quint64 mActiveToolRunToken = 0;
    quint64 mPreviewRunToken = 0;
    QString mActivePreviewPath;
    bool mSidePreviewAvailable = false;

    // Non-blocking async Plan Mode execution state (keeps UI responsive with live progress)
    bool mApplyingPlan = false;
    QList<int> mPlanApplyQueue;
    int mPlanApplyTotal = 0;
    int mPlanApplyDone = 0;
    int mPlanApplyOk = 0;
    int mPlanApplyFail = 0;
    QSet<int> mPlanApplySucceededSet;
    QList<AiExecutedPlanOutcome> mPlanApplyOutcomes;

    // AG02 / APP02 Core AiAgentRunner integration + live orchestration telemetry bar
    friend class AiProtectedChatTransport;
    void refreshContextBudgetIndicator();
    AiAgentTelemetryBar *mAgentTelemetryBar = nullptr;
    std::shared_ptr<int> mRunnerObserverLifetime = std::make_shared<int>(1);
    bool mUseCoreAgentRunner = true;
    bool mForceCoreRunnerOnLiveChat = true;
    bool mCoreRunnerOwnsLiveClient = false;
    bool mIgnoreNextRunnerCancelNote = false;
    std::shared_ptr<IAiModelTransport> mCustomCoreTransport;
    std::shared_ptr<AiAgentRunner> mActiveCoreRunner;
    std::function<bool(const QString &, const QString &)> mArtifactActionInterceptor;
};

#endif // AICHATSESSIONPANE_H
