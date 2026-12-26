#ifndef AIFIRSTRUNWIZARD_H
#define AIFIRSTRUNWIZARD_H

#include "AiLlmClient.h"

#include <QDialog>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

class QCloseEvent;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QNetworkAccessManager;
class QPushButton;
class QStackedWidget;

/// Non-modal first-run onboarding & environment self-check for standalone AiEngineer.
/// Step 1: CAD/PDF core diagnostics, default drafting standard and theme.
/// Step 2: AI connection (local Ollama / LM Studio, CLI subscriptions, cloud API keys).
/// Step 3: project working folder or a private copy of the bundled demo project.
/// Never opens by itself in automated / offscreen / LocalPilot runs (see shouldAutoShow()).
class AiFirstRunWizard : public QDialog
{
    Q_OBJECT
public:
    enum Step { StepDiagnostics = 0, StepConnection = 1, StepWorkspace = 2 };

    explicit AiFirstRunWizard(QWidget *parent = nullptr);
    ~AiFirstRunWizard() override;

    /// True only for a genuine interactive first launch without any saved provider profile.
    static bool shouldAutoShow();
    static bool hasSavedProviderProfile();

    static QStringList standardsProfileIds();
    static QString savedStandardsProfile();
    /// Path to the bundled demo project (examples/house_2f_pilot), or empty when it is not shipped.
    static QString findDemoProject();
    /// Copies the demo project into destParent without overwriting anything; returns the created folder.
    static QString copyDemoProject(const QString &sourceDir, const QString &destParent, QString *errOut = nullptr);

    /// Overrides loopback server roots (without /v1), e.g. for a mock server.
    void setLocalEndpoints(const QString &ollamaRoot, const QString &lmStudioRoot);

    /// Starts all background checks; results arrive through signals and never block the UI.
    void startDiagnostics();
    void detectAiBackends();

    int currentStep() const;
    void goToStep(int step);

    void setStandardsProfile(const QString &profileId);
    QString standardsProfile() const;

    QList<AiProviderProfile> candidateProfiles() const { return mCandidates; }
    bool selectCandidate(const QString &profileId);
    AiProviderProfile selectedProfile() const;
    void testSelectedConnection();

    void setWorkspaceFolder(const QString &folder);
    QString workspaceFolder() const;

    /// Persists profile, standard and folder, then emits settingsApplied().
    bool applyAndFinish(QString *errOut = nullptr);

signals:
    void cadDiagnosticsFinished(bool available, const QString &summary);
    void localServerProbed(const QString &serverId, bool found, const QStringList &models);
    void connectionTested(bool ok, const QString &message);
    /// workspaceFolder is empty when the user did not choose one.
    void settingsApplied(const QString &workspaceFolder);

protected:
    void closeEvent(QCloseEvent *event) override;
    void reject() override;

private:
    QWidget *buildDiagnosticsPage();
    QWidget *buildConnectionPage();
    QWidget *buildWorkspacePage();
    void updateNavigation();
    void updateStandardsNote();
    void refreshCandidateList();
    void onCandidateChanged();
    void probeLocalServer(const QString &serverId, const QString &root, const QString &probePath);
    void markFirstRunSeen();

    QString mOllamaRoot = QStringLiteral("http://127.0.0.1:11434");
    QString mLmStudioRoot = QStringLiteral("http://127.0.0.1:1234");

    QList<AiProviderProfile> mCandidates;
    QHash<QString, QString> mCandidateNotes; // profile id -> discovery status
    AiLlmClient *mClient = nullptr;
    QNetworkAccessManager *mProbeNet = nullptr;

    QStackedWidget *mPages = nullptr;
    QLabel *mStepLabel = nullptr;
    QLabel *mCadStatus = nullptr;
    QLabel *mPdfStatus = nullptr;
    QComboBox *mStandardsCombo = nullptr;
    QLabel *mStandardsNote = nullptr;
    QComboBox *mThemeCombo = nullptr;
    QListWidget *mCandidateList = nullptr;
    QLineEdit *mApiKeyEdit = nullptr;
    QLineEdit *mModelEdit = nullptr;
    QLineEdit *mExtraEdit = nullptr;
    QLabel *mExtraLabel = nullptr;
    QPushButton *mTestBtn = nullptr;
    QLabel *mTestStatus = nullptr;
    QLineEdit *mFolderEdit = nullptr;
    QLabel *mFolderStatus = nullptr;
    QPushButton *mBackBtn = nullptr;
    QPushButton *mNextBtn = nullptr;
};

#endif // AIFIRSTRUNWIZARD_H
