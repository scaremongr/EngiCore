#ifndef AIPLANREVIEWDIALOG_H
#define AIPLANREVIEWDIALOG_H

#include "AiCoreUi_global.h"
#include "AiImageViewerDialog.h"
#include "AiTranscriptRenderer.h"
#include "artifacts/AiDraftTransaction.h"
#include "documents/AiWordVisualPreviewEngine.h"
#include "runtime/AiEditSelfVerificationGate.h"
#include "runtime/AiPlanStagingService.h"

#include <QDialog>
#include <QJsonObject>
#include <QList>
#include <QUrl>
#include <atomic>
#include <memory>

class AiAgentService;
class QComboBox;
class QFrame;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
class QTemporaryDir;
class QTextBrowser;
class QToolButton;
class AiPlanVisualCompareCanvas;

struct AiDiffRow {
    enum class Kind { Changed, Added, Removed, Info };
    QString field;
    QString oldValue;
    QString newValue;
    Kind kind = Kind::Changed;
};

class AICOREUI_EXPORT AiPlanReviewDialog : public QDialog
{
    Q_OBJECT
public:
    enum class Outcome {
        Closed = 0,
        ApproveSelected,
        DiscardAll,
        RequestRevision
    };

    explicit AiPlanReviewDialog(QList<AiStagedAction> *stagedActions,
                                bool darkTheme,
                                QWidget *parent = nullptr,
                                AiAgentService *service = nullptr);
    ~AiPlanReviewDialog() override;

    Outcome outcome() const { return mOutcome; }
    QList<int> selectedIndices() const { return mSelectedIndices; }
    QList<int> uncheckedIndices() const { return mUncheckedIndices; }
    QString revisionFeedback() const { return mRevisionFeedback; }
    bool listModified() const { return mListModified; }

    /// Computes human-readable "Before -> After" diff rows for a staged action.
    static QList<AiDiffRow> buildDiffRows(const AiStagedAction &action);

    /// Returns true if the action supports quick inline parameter editing before approval.
    static bool canQuickEditAction(const AiStagedAction &action);

    /// Applies edited parameter patch onto a staged action and updates its summary cleanly.
    static bool applyQuickEditsToAction(AiStagedAction &action,
                                        const QJsonObject &patch,
                                        const QString &branchDisplayPath = QString());

    void loadAsyncWordVisualCompare(const AiWordVisualPreviewRequest &req,
                                    const QList<AiWordVisualRemarkAnchor> &remarks = {});
    bool jumpToVisualRemark(const QString &remarkId);
    quint64 activeVisualGeneration() const { return mAsyncPreviewGen; }
    int displayedVisualPageCount() const { return mCurrentVisuals.afterPages.size(); }
    int displayedBeforeVisualPageCount() const { return mCurrentVisuals.beforePages.size(); }
    int displayedOverlayVisualPageCount() const { return mCurrentVisuals.overlayPages.size(); }
    int currentDisplayedSheetIndex() const { return mCurrentSheetIdx; }
    bool selectDisplayedSheetIndex(int index);
    QString displayedVisualDiagnostics() const;
    int diffRowCount() const;
    QString diffTableSummaryText() const;
    bool hasDisplayedBeforeVisual() const;
    QImage currentDisplayedBeforeImage() const;
    QImage currentDisplayedAfterImage() const;
    QImage currentDisplayedOverlayImage() const;
    int currentCompareMode() const;
    bool isAsyncPreviewBusy() const { return mAsyncPreviewBusy; }

    /// APP03 Core PlanStaging + DraftTransaction + EditSelfVerificationGate accessors
    AiStagedPlanSnapshot corePlanSnapshot() const;
    AiEditVerificationOutcome verificationOutcomeForRow(int row) const;
    AiPublishReceipt recoveredDraftReceiptForRow(int row) const;
    bool rerunVerificationForRow(int row);
    bool applyQuickEditViaCorePlan(int row,
                                   const QJsonObject &patch,
                                   const QString &branchDisplayPath = QString(),
                                   QString *errOut = nullptr);
    QString verificationSummaryText() const;
    int blockedActionCount() const;

signals:
    void linkActivated(const QUrl &url);
    void asyncWordVisualPreviewReady(quint64 generation, bool ok);

private:
    struct CachedActionVisuals {
        bool loaded = false;
        QList<QPair<QString, QString>> afterPages;  // (imagePath, sheetLabel)
        QList<QPair<QString, QString>> beforePages; // (imagePath, sheetLabel) from DB or local target
        QList<QString> overlayPages;                // Optional custom Redline overlay PNG per sheet (W5-3-04 PDF diff)
        QList<QString> sheetDiagnostics;            // Optional per-sheet diagnostics banner (e.g. PDF changedRegions)
        QString visualDiagnostics;                  // Action-level summary banner (PDF changedRegions / 3D delta)
        QString richHtml;                           // for Word / Excel / Markdown / metadata fallback
        int preferredCompareMode = -1;              // -1=default, 1=OverlayDiff, 2=SideBySide
        bool preferCanvas = false;
    };

    void applyTheme();
    void refillList(int selectRow = 0);
    void updateSelectionSummaryUi();
    void showActionDetails(int row);
    void onEditActionAtRow(int row);
    void onEditCurrentAction();
    void onRemoveActionAtRow(int row);
    void onOpenFileAtRow(int row);
    void onRevealFileAtRow(int row);
    void onOpenFullscreenGallery();
    CachedActionVisuals loadVisualsForAction(const AiStagedAction &act);
    void syncCompareSheetAt(int pageIndex);
    void syncCorePlanStaging();
    QString actionKeyForRow(int row) const;
    void refreshVerificationUiForRow(int row);

    QList<AiStagedAction> *mActions = nullptr;
    AiAgentService *mService = nullptr;
    bool mDarkTheme = false;
    Outcome mOutcome = Outcome::Closed;
    QList<int> mSelectedIndices;
    QList<int> mUncheckedIndices;
    QString mRevisionFeedback;
    bool mListModified = false;

    QTemporaryDir *mTempDir = nullptr;
    QHash<QString, CachedActionVisuals> mVisualCache;
    quint64 mVisualLoadGen = 0;
    CachedActionVisuals mCurrentVisuals;
    int mCurrentSheetIdx = 0;

    // Header & left action cards list
    QLabel *mSelectionCountBadge = nullptr;
    QListWidget *mListWidget = nullptr;

    // Right inspector header & tabs
    QLabel *mDetailTitleLabel = nullptr;
    QLabel *mDetailMetaLabel = nullptr;
    QPushButton *mEditParamsBtn = nullptr;
    QPushButton *mFullscreenBtn = nullptr;
    QPushButton *mOpenFileBtn = nullptr;
    QPushButton *mRevealFileBtn = nullptr;

    QTabWidget *mDetailsTabs = nullptr;

    // Tab 0: Visual Preview & Interactive Compare Studio
    QStackedWidget *mPreviewStack = nullptr;
    QWidget *mCanvasContainer = nullptr;
    QWidget *mCompareModeGroup = nullptr;
    QPushButton *mModeCurtainBtn = nullptr;
    QPushButton *mModeOverlayBtn = nullptr;
    QPushButton *mModeSideBySideBtn = nullptr;
    QPushButton *mModeAfterOnlyBtn = nullptr;
    QPushButton *mBlinkBeforeBtn = nullptr;
    QComboBox *mSheetCombo = nullptr;
    QToolButton *mPrevSheetBtn = nullptr;
    QToolButton *mNextSheetBtn = nullptr;
    QLabel *mZoomLabel = nullptr;
    AiPlanVisualCompareCanvas *mCompareCanvas = nullptr;
    QTextBrowser *mFilePreviewView = nullptr;

    // Tab 1: Structured Metadata Diff Table
    QTableWidget *mDiffTable = nullptr;

    // Tab 2: Technical JSON Parameters
    QPlainTextEdit *mJsonView = nullptr;

    // Tab 3: APP03 Self-Verification & Draft Transaction Inspector
    QLabel *mVerificationBadge = nullptr;
    QPlainTextEdit *mVerificationView = nullptr;
    QPushButton *mRerunVerifyBtn = nullptr;

    // Core staging & verification state (APP03)
    AiPlanStagingService mCoreStagingService;
    QString mCorePlanId;
    QHash<QString, AiEditVerificationOutcome> mVerificationByActionId;
    QHash<QString, AiPublishReceipt> mRecoveredDraftReceipts;

    // Footer controls
    QLineEdit *mFeedbackEdit = nullptr;
    QPushButton *mApproveBtn = nullptr;
    QList<QPair<QString, QString>> mPreviewGalleryImages;

    QLabel *mVisualDiagLabel = nullptr;
    quint64 mAsyncPreviewGen = 0;
    bool mAsyncPreviewBusy = false;
    std::shared_ptr<std::atomic_bool> mAsyncCancelFlag;
    QList<AiWordVisualRemarkAnchor> mVisualRemarks;
    QList<int> mVisualPageNumbers;
    std::shared_ptr<std::atomic_int> mAsyncActiveWorkers;
};

#endif // AIPLANREVIEWDIALOG_H
