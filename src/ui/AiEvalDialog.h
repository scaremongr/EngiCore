#ifndef AIEVALDIALOG_H
#define AIEVALDIALOG_H

#include "AiEvalEngine.h"
#include "AiEvalStore.h"
#include "AiCoreUi_global.h"

#include <QDialog>
#include <QHash>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
class QTextBrowser;
class QUrl;

/// Interactive 3-tab Model Diagnostics & Benchmark Studio (`EVAL02`/`EVAL03`).
/// Runs single cases, preset benchmarks, repeats, or A/B batches against any configured LLM
/// profile in a strict local file sandbox, renders live streaming agent activity, stores
/// versioned run history + artifacts, compares runs against pinned A/B comparison baselines,
/// and inspects formatted dialog & tool traces.
class AICOREUI_EXPORT AiEvalDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AiEvalDialog(AiAgentService *service,
                          const AiEvalRunConfig &initialConfig,
                          QWidget *parent = nullptr,
                          const QList<AiProviderProfile> &availableProfiles = {},
                          int initialProfileIndex = -1);
    ~AiEvalDialog() override;

    void reloadCasesTable();
    void reloadHistory();
    int visibleCaseCount() const;
    int checkedCaseCount() const;
    int historyRunCount() const;
    void applyPresetById(const QString &presetId);
    void setCategoryFilter(const QString &category);
    QString categoryFilter() const;
    void setSearchFilter(const QString &text);
    QString searchFilter() const;
    QString activePresetId() const;
    QStringList availablePresetIds() const;
    QStringList checkedCaseIds() const;
    QList<AiEvalRunConfig> buildAbBatchConfigsForProfiles(const QStringList &profileIds = QStringList(),
                                                          const QString &presetIdOverride = QString()) const;
    bool inspectRunByJsonPath(const QString &jsonPath);
    bool deleteRunByJsonPath(const QString &jsonPath, QString *errOut = nullptr);
    bool selectBaselineByRunId(const QString &runId);
    int comparisonDeltaRowCount() const;
    bool selectComparisonCaseById(const QString &caseId);
    QString comparisonSummaryText() const;
    QString comparisonVisualHtml() const;
    int comparisonVisualPairCount() const;
    double comparisonVisualDiffPct() const;
    QString inspectorTraceText() const;
    QString inspectorDialogHtml() const;
    QString liveTranscriptHtml() const;
    QString historyColumnToolTip(int column) const;
    int caseTableRowHeight() const;
    void startSingleCaseById(const QString &caseId);
    void enqueueBatchConfigs(const QList<AiEvalRunConfig> &batch);
    int pendingBatchCount() const;

    static QString metricsHelpHtml(bool dark = false);

private slots:
    void onStartClicked();
    void onAbBatchClicked();
    void onStopClicked();
    void onNewCustomCaseClicked();
    void onDeleteCustomCaseClicked();
    void onMetricsHelpClicked();
    void onOpenReportClicked();
    void onOpenMatrixClicked();
    void onOpenFolderClicked();
    void onCopyPathClicked();

    void onHistorySelectionChanged();
    void onBaselineComboChanged();
    void onToggleBaselineClicked();
    void onImportBaselineClicked();
    void onExportCsvClicked();
    void onExportCompareMdClicked();
    void onInspectSelectedRunClicked();
    void onDeleteRunClicked();
    void updateComparisonVisualPreview();
    void onCompareVisualAnchorClicked(const QUrl &url);

    void onInspectorCaseSelectionChanged();
    void onOpenSelectedArtifact();
    void onInspectorAnchorClicked(const QUrl &url);

    void onCaseStarted(int index, int total, const QString &caseId, const QString &title);
    void onCaseStepProgress(int index, const QString &statusLine);
    void onCaseStreamDelta(int index, const QString &chunk, bool isReasoning);
    void onCaseToolExecuted(int index, const AiEvalToolTrace &toolTrace);
    void onCaseLlmTurnFinished(int index, const AiEvalLlmCallTrace &llmTrace, const QString &assistantText);
    void onCaseFinished(int index, const AiEvalCaseReport &report);
    void onSuiteFinished(const AiEvalSuiteReport &suite);

private:
    bool isDarkTheme() const;
    void updateActionButtons();
    void refreshSelectedProfileUi();
    void applyCaseTableFilters();
    void saveFilterState() const;
    void restoreFilterState();
    void startNextBatchItem();
    void refreshComparisonView();
    void populateInspector(const AiEvalSuiteReport &suite, const QString &selectCaseId = QString());
    AiEvalRunConfig buildConfigFromUi(const QStringList &selectedIds, const QString &presetId = QString()) const;
    QString effectiveReportsDir() const;
    QString effectiveCustomCasesDir() const;

    AiAgentService *mService = nullptr;
    AiEvalEngine *mEngine = nullptr;
    AiEvalRunConfig mConfig;
    QList<AiProviderProfile> mAvailableProfiles;
    AiEvalSuiteReport mLastSuite;
    bool mOwnService = false;
    bool mStopRequested = false;
    bool mRestoringFilters = false;

    // Shared top bar
    QComboBox *mProfileCombo = nullptr;
    QComboBox *mReasoningCombo = nullptr;
    QComboBox *mScopeCombo = nullptr;
    QCheckBox *mCompactCheck = nullptr;
    QSpinBox *mRepeatSpin = nullptr;
    QLineEdit *mRunTagEdit = nullptr;
    QCheckBox *mMarkBaselineCheck = nullptr;
    QLabel *mHeaderLabel = nullptr;
    QPushButton *mMetricsHelpBtn = nullptr;

    QTabWidget *mTabs = nullptr;

    // Tab 1: Launch & Cases
    QComboBox *mPresetCombo = nullptr;
    QPushButton *mCadHardPresetBtn = nullptr;
    QComboBox *mCategoryFilterCombo = nullptr;
    QLineEdit *mSearchEdit = nullptr;
    QPushButton *mSelectAllBtn = nullptr;
    QPushButton *mSelectNoneBtn = nullptr;
    QPushButton *mNewCustomCaseBtn = nullptr;
    QPushButton *mDeleteCustomCaseBtn = nullptr;
    QTableWidget *mTable = nullptr;
    QProgressBar *mProgress = nullptr;
    QLabel *mStatusLabel = nullptr;
    QLabel *mLiveKpiLabel = nullptr;
    QLabel *mLiveStreamBanner = nullptr;
    QTextBrowser *mLiveView = nullptr;
    QString mLiveReasoningTail;
    QString mLiveTextTail;
    QPushButton *mStartBtn = nullptr;
    QPushButton *mAbBatchBtn = nullptr;
    QPushButton *mStopBtn = nullptr;
    QPushButton *mOpenReportBtn = nullptr;
    QPushButton *mMatrixBtn = nullptr;
    QPushButton *mOpenFolderBtn = nullptr;
    QPushButton *mCopyPathBtn = nullptr;
    QList<AiEvalCaseSpec> mAllCaseSpecs;
    QHash<QString, int> mCaseIdToRow;
    QList<QPushButton *> mRowRunButtons;

    // Tab 2: History & Baseline Comparison
    QComboBox *mBaselineCombo = nullptr;
    QPushButton *mToggleBaselineBtn = nullptr;
    QPushButton *mRefreshHistoryBtn = nullptr;
    QPushButton *mImportBaselineBtn = nullptr;
    QPushButton *mExportCsvBtn = nullptr;
    QPushButton *mExportCmpMdBtn = nullptr;
    QPushButton *mInspectRunBtn = nullptr;
    QPushButton *mDeleteRunBtn = nullptr;
    QTableWidget *mHistoryTable = nullptr;
    QLabel *mCompareSummaryLabel = nullptr;
    QTableWidget *mCompareTable = nullptr;
    QLabel *mCompareVisualHeader = nullptr;
    QTextBrowser *mCompareVisualView = nullptr;
    QList<AiEvalRunIndexEntry> mHistoryEntries;
    AiEvalBaselineComparison mLastComparison;
    AiEvalSuiteReport mLastCompareCandidate;
    AiEvalSuiteReport mLastCompareBaseline;
    QStringList mCompareVisualPngPaths;
    int mLastCompareVisualPairs = 0;
    double mLastCompareVisualDiffPct = -1.0;
    bool mHasLastComparison = false;

    // Tab 3: Run & Trace Inspector
    QLabel *mInspectorHeaderLabel = nullptr;
    QComboBox *mInspectorModeCombo = nullptr;
    QPushButton *mInspectorOpenMdBtn = nullptr;
    QPushButton *mInspectorOpenDirBtn = nullptr;
    QListWidget *mInspectorCaseList = nullptr;
    QStackedWidget *mInspectorStack = nullptr;
    QTextBrowser *mInspectorDialogView = nullptr;
    QPlainTextEdit *mInspectorRawView = nullptr;
    QListWidget *mInspectorArtifactsList = nullptr;
    QPushButton *mInspectorOpenArtifactBtn = nullptr;
    AiEvalSuiteReport mInspectedSuite;
    QString mInspectedJsonPath;

    // Sequential A/B batch queue
    QList<AiEvalRunConfig> mBatchQueue;
    int mBatchTotal = 0;
    int mBatchCompleted = 0;
};

#endif // AIEVALDIALOG_H
