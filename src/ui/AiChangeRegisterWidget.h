#ifndef AICHANGEREGISTERWIDGET_H
#define AICHANGEREGISTERWIDGET_H

#include "AiCoreUi_global.h"
#include "AiPackageSnapshot.h"
#include "runtime/AiIncrementalCheckRunner.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <atomic>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTextBrowser;
class QThread;

/// Non-blocking chat-free widget for selecting two document revisions, confirming
/// ambiguous pairs, reviewing period changes vs open/closed/unchecked remarks,
/// inspecting DWG handles + local Excel sheet/cell fragments, and exporting XLSX/JSON (B07).
class AICOREUI_EXPORT AiChangeRegisterWidget : public QWidget
{
    Q_OBJECT
public:
    enum class FilterMode {
        All = 0,
        OpenOnly = 1,
        ClosedOnly = 2,
        UncheckedOnly = 3
    };

    explicit AiChangeRegisterWidget(QWidget *parent = nullptr);
    ~AiChangeRegisterWidget() override;

    void setPreviousFiles(const QStringList &paths, const QString &rootDir = QString());
    void setCurrentFiles(const QStringList &paths, const QString &rootDir = QString());
    void addPreviousFiles(const QStringList &paths);
    void addCurrentFiles(const QStringList &paths);
    QStringList previousFiles() const { return mPrevFiles; }
    QStringList currentFiles() const { return mCurrFiles; }

    void setManualBindings(const QList<AiManualRevisionBinding> &bindings);
    void confirmManualBinding(const QString &previousKey,
                              const QString &currentKey,
                              const QString &reason = QStringLiteral("Подтверждено в AiEngineer"));
    QList<AiManualRevisionBinding> manualBindings() const { return mManualBindings; }

    void setCountingScope(const QString &scope);
    void setFilterMode(FilterMode mode);
    FilterMode filterMode() const { return mFilterMode; }

    void runCheckAsync(bool usePriorRegisterAsBaseline = false);
    void cancelCheck();

    bool isRunning() const { return mRunning; }
    bool hasAcceptedResult() const { return mHasAcceptedResult; }
    QJsonObject registerJson() const { return mAcceptedRegisterJson; }

    int visibleRemarkRows() const;
    int visibleUncheckedRows() const;
    int visibleAmbiguousRows() const;
    bool selectRemarkRow(int row);
    QString selectedSourcePreviewHtml() const;

    bool exportCurrentXlsx(const QString &xlsxPath, QString *errOut = nullptr) const;
    bool exportCurrentJson(const QString &jsonPath, QString *errOut = nullptr) const;

    // ── Fast incremental check mode (W6-1-05) ──────────────────────────────
    void setIncrementalProjectRoot(const QString &projectDir, const QString &graphDbPath = QString());
    AiIncrementalCheckResult runIncrementalCheckNow(const QStringList &changedFiles = {});
    int incrementalFindingsRowCount() const;
    AiIncrementalCheckResult lastIncrementalResult() const { return mLastIncrementalResult; }

signals:
    void checkStarted();
    void checkFinished(bool ok, bool cancelled);
    void incrementalCheckFinished(bool ok, int blockingCount);
    void openDwgSourceRequested(const QString &dwgFilePath, const QString &layout, const QString &handle);

private slots:
    void onAddPreviousClicked();
    void onAddCurrentClicked();
    void onClearPreviousClicked();
    void onClearCurrentClicked();
    void onConfirmAmbiguousClicked();
    void onRemarkSelectionChanged();
    void onOpenDwgSourceClicked();
    void onExportXlsxClicked();
    void onExportJsonClicked();
    void onBrowseIncrementalRootClicked();
    void onRunIncrementalClicked();
    void onExportJunitXmlClicked();

private:
    void buildUi();
    void refreshFileLists();
    void applyFilterToTables();
    void populateAllTables();
    void updateSourcePreviewForRow(int remarkTableRow);

    QStringList mPrevFiles;
    QStringList mCurrFiles;
    QString mPrevRootDir;
    QString mCurrRootDir;
    QList<AiManualRevisionBinding> mManualBindings;
    QString mCountingScope = QStringLiteral("model_only");
    FilterMode mFilterMode = FilterMode::All;

    bool mRunning = false;
    bool mHasAcceptedResult = false;
    QJsonObject mAcceptedRegisterJson;
    std::atomic_bool mCancelFlag{false};
    QThread *mWorkerThread = nullptr;

    QString mSelectedDwgPath;
    QString mSelectedDwgLayout;
    QString mSelectedDwgHandle;

    QListWidget *mPrevList = nullptr;
    QListWidget *mCurrList = nullptr;
    QPushButton *mRunBtn = nullptr;
    QPushButton *mRecheckBtn = nullptr;
    QPushButton *mCancelBtn = nullptr;
    QComboBox *mFilterCombo = nullptr;
    QComboBox *mScopeCombo = nullptr;
    QPushButton *mExportXlsxBtn = nullptr;
    QPushButton *mExportJsonBtn = nullptr;
    QProgressBar *mProgressBar = nullptr;
    QLabel *mStatusLabel = nullptr;

    QTabWidget *mResultsTabs = nullptr;
    QTableWidget *mRemarksTable = nullptr;
    QTableWidget *mPeriodTable = nullptr;
    QTableWidget *mUncheckedTable = nullptr;
    QTableWidget *mAmbiguousTable = nullptr;
    QPushButton *mConfirmPairBtn = nullptr;

    QTextBrowser *mSourcePreview = nullptr;
    QPushButton *mOpenDwgBtn = nullptr;

    // Fast Incremental CI check tab & state (W6-1-05)
    QString mIncrementalRootDir;
    QString mIncrementalGraphDbPath;
    AiIncrementalCheckResult mLastIncrementalResult;
    QPushButton *mIncrementalBtn = nullptr;
    QLineEdit *mIncRootEdit = nullptr;
    QLabel *mIncSummaryLabel = nullptr;
    QTableWidget *mIncFindingsTable = nullptr;
    QPlainTextEdit *mIncMarkdownPreview = nullptr;
    QPushButton *mExportJunitBtn = nullptr;
};

#endif // AICHANGEREGISTERWIDGET_H
