#ifndef AISTANDALONEQUALITYWIDGET_H
#define AISTANDALONEQUALITYWIDGET_H

#include "AiStandaloneQualityMonitor.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTabWidget;
class QTextBrowser;
class AiQualityTrendChartWidget;

/// Standalone W7/W8 Quality & Runtime Telemetry viewer and opt-in configuration widget.
/// Works offline with zero PostgreSQL / Python / VProject dependency.
class AiStandaloneQualityWidget final : public QWidget
{
    Q_OBJECT
public:
    explicit AiStandaloneQualityWidget(AiStandaloneQualityMonitor *monitor,
                                       QWidget *parent = nullptr);

    void applyTheme(bool dark);
    void refreshNow();
    AiStandaloneQualityFilter currentFilter() const;
    bool exportIncidentToEvalFile(int row, const QString &outPath, QString *errorOut = nullptr) const;
    bool exportIncidentToDiagnosticFile(int row, const QString &outPath, QString *errorOut = nullptr) const;

private slots:
    void onConfigToggled();
    void onBrowseDirectory();
    void onOpenDirectory();
    void onPurgeClicked();
    void onExportRequested(AiStandaloneQualityMonitor::ExportFormat format);
    void updateQuestionAnswer();

private:
    void buildUi();
    void syncConfigControls();
    void updateBannerStyles();
    void populateTables(const AiStandaloneQualityDashboard &d);

    AiStandaloneQualityMonitor *mMonitor = nullptr;
    bool mDark = false;
    bool mUpdatingControls = false;

    QCheckBox *mEnableCheck = nullptr;
    QCheckBox *mShowPromptCheck = nullptr;
    QCheckBox *mAllowDetailsCheck = nullptr;
    QCheckBox *mCaptureAllCheck = nullptr;
    QLineEdit *mDirEdit = nullptr;
    QPushButton *mBrowseBtn = nullptr;
    QPushButton *mOpenDirBtn = nullptr;
    QComboBox *mRetentionCombo = nullptr;
    QPushButton *mPurgeBtn = nullptr;
    QLabel *mDeliveryLabel = nullptr;

    QComboBox *mPeriodCombo = nullptr;
    QComboBox *mBuildCombo = nullptr;
    QComboBox *mBuildBCombo = nullptr;
    QComboBox *mOpCombo = nullptr;
    QComboBox *mModelCombo = nullptr;
    QComboBox *mReasonCombo = nullptr;
    QPushButton *mRefreshBtn = nullptr;
    QPushButton *mExportBtn = nullptr;

    QLabel *mKpiBanner = nullptr;
    QLabel *mRuntimeBanner = nullptr;
    QLabel *mComparisonBanner = nullptr;
    AiQualityTrendChartWidget *mTrendChart = nullptr;
    QComboBox *mQuestionCombo = nullptr;
    QLabel *mQuestionAnswer = nullptr;
    QTabWidget *mTabs = nullptr;
    QTableWidget *mComplaintsTable = nullptr;
    QTableWidget *mRuntimeTable = nullptr;
    QTableWidget *mIncidentsTable = nullptr;
    QPushButton *mExportDiagPkgBtn = nullptr;
    QPushButton *mExportEvalBtn = nullptr;
    QTextBrowser *mIncidentDetailView = nullptr;
    QTableWidget *mModelsTable = nullptr;

    AiStandaloneQualityDashboard mLastDashboard;
};

#endif // AISTANDALONEQUALITYWIDGET_H
