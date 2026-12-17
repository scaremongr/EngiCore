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
class QTabWidget;
class QTableWidget;

/// Interactive 3-tab Model Diagnostics & Benchmark Studio (`EVAL02`).
/// Runs single cases, preset benchmarks, repeats, or A/B batches against any configured LLM
/// profile in a strict local file sandbox, stores versioned run history + artifacts, compares
/// runs against designated Golden Baselines, and inspects per-step LLM/reasoning/tool traces.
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
    void setSearchFilter(const QString &text);
    bool inspectRunByJsonPath(const QString &jsonPath);
    bool selectBaselineByRunId(const QString &runId);
    int comparisonDeltaRowCount() const;
    QString comparisonSummaryText() const;
    QString inspectorTraceText() const;
    void startSingleCaseById(const QString &caseId);
    void enqueueBatchConfigs(const QList<AiEvalRunConfig> &batch);
    int pendingBatchCount() const;

private slots:
    void onStartClicked();
    void onAbBatchClicked();
    void onStopClicked();
    void onNewCustomCaseClicked();
    void onDeleteCustomCaseClicked();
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

    void onInspectorCaseSelectionChanged();
    void onOpenSelectedArtifact();

    void onCaseStarted(int index, int total, const QString &caseId, const QString &title);
    void onCaseStepProgress(int index, const QString &statusLine);
    void onCaseFinished(int index, const AiEvalCaseReport &report);
    void onSuiteFinished(const AiEvalSuiteReport &suite);

private:
    void updateActionButtons();
    void refreshSelectedProfileUi();
    void applyCaseTableFilters();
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

    // Shared top bar
    QComboBox *mProfileCombo = nullptr;
    QComboBox *mReasoningCombo = nullptr;
    QComboBox *mScopeCombo = nullptr;
    QCheckBox *mCompactCheck = nullptr;
    QSpinBox *mRepeatSpin = nullptr;
    QLineEdit *mRunTagEdit = nullptr;
    QCheckBox *mMarkBaselineCheck = nullptr;
    QLabel *mHeaderLabel = nullptr;

    QTabWidget *mTabs = nullptr;

    // Tab 1: Launch & Cases
    QComboBox *mPresetCombo = nullptr;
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
    QPlainTextEdit *mLogView = nullptr;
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
    QTableWidget *mHistoryTable = nullptr;
    QLabel *mCompareSummaryLabel = nullptr;
    QTableWidget *mCompareTable = nullptr;
    QList<AiEvalRunIndexEntry> mHistoryEntries;
    AiEvalBaselineComparison mLastComparison;
    bool mHasLastComparison = false;

    // Tab 3: Run & Trace Inspector
    QLabel *mInspectorHeaderLabel = nullptr;
    QPushButton *mInspectorOpenMdBtn = nullptr;
    QPushButton *mInspectorOpenDirBtn = nullptr;
    QListWidget *mInspectorCaseList = nullptr;
    QPlainTextEdit *mInspectorChecksView = nullptr;
    QPlainTextEdit *mInspectorTraceView = nullptr;
    QListWidget *mInspectorArtifactsList = nullptr;
    QPushButton *mInspectorOpenArtifactBtn = nullptr;
    AiEvalSuiteReport mInspectedSuite;

    // Sequential A/B batch queue
    QList<AiEvalRunConfig> mBatchQueue;
    int mBatchTotal = 0;
    int mBatchCompleted = 0;
};

#endif // AIEVALDIALOG_H
