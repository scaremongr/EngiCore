#ifndef AIEVALDIALOG_H
#define AIEVALDIALOG_H

#include "AiEvalEngine.h"
#include "AiCoreUi_global.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTableWidget;

/// Interactive live-model diagnostic & Eval dialog embedded into VProject AI UI.
/// Runs built-in engineering cases against the currently active LLM profile in a
/// strict local file sandbox (never modifies the production VProject database) and
/// writes a complete Markdown + JSON report ready for review.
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

private slots:
    void onStartClicked();
    void onStopClicked();
    void onOpenReportClicked();
    void onOpenMatrixClicked();
    void onOpenFolderClicked();
    void onCopyPathClicked();
    void onCaseStarted(int index, int total, const QString &caseId, const QString &title);
    void onCaseStepProgress(int index, const QString &statusLine);
    void onCaseFinished(int index, const AiEvalCaseReport &report);
    void onSuiteFinished(const AiEvalSuiteReport &suite);

private:
    void updateActionButtons();
    void refreshSelectedProfileUi();

    AiAgentService *mService = nullptr;
    AiEvalEngine *mEngine = nullptr;
    AiEvalRunConfig mConfig;
    QList<AiProviderProfile> mAvailableProfiles;
    AiEvalSuiteReport mLastSuite;
    bool mOwnService = false;

    QComboBox *mProfileCombo = nullptr;
    QComboBox *mReasoningCombo = nullptr;
    QLabel *mHeaderLabel = nullptr;
    QComboBox *mScopeCombo = nullptr;
    QCheckBox *mCompactCheck = nullptr;
    QTableWidget *mTable = nullptr;
    QProgressBar *mProgress = nullptr;
    QLabel *mStatusLabel = nullptr;
    QPlainTextEdit *mLogView = nullptr;
    QPushButton *mSelectAllBtn = nullptr;
    QPushButton *mSelectDwgBtn = nullptr;
    QPushButton *mSelectVProjBtn = nullptr;
    QPushButton *mSelectNoneBtn = nullptr;
    QPushButton *mStartBtn = nullptr;
    QPushButton *mStopBtn = nullptr;
    QPushButton *mOpenReportBtn = nullptr;
    QPushButton *mMatrixBtn = nullptr;
    QPushButton *mOpenFolderBtn = nullptr;
    QPushButton *mCopyPathBtn = nullptr;
    QHash<QString, int> mCaseIdToRow;
};

#endif // AIEVALDIALOG_H
