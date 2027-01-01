#ifndef AISETTINGSDIALOG_H
#define AISETTINGSDIALOG_H

#include "AiCoreUi_global.h"
#include "AiAgentService.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiWebTools.h"

#include <QDialog>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>

class QEvent;
class QListWidget;
class QPoint;
class QPushButton;
class QShowEvent;

struct AiSettingsData {
    QList<AiProviderProfile> profiles;
    int activeProfileIndex = 0;
    int helperProfileIndex = -1; // -1 = same as activeProfileIndex (for background PROJECT.md & compaction)
    int chatFontPointSize = 9;
    int maxAgentSteps = 80;
    bool autoUpdateProjectKnowledge = true;
    bool enableStreaming = true;
    bool enablePromptCaching = true;
    AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto;
    AiToolScope toolScope = AiToolScope::Auto;
    bool economyMode = false;
    bool showQualityFeedbackBar = true;
    AiProxyConfig proxy;
    AiWebSearchConfig webSearch;
    AiPrivacyConfig privacy;
    QString systemPrompt;
    QString mcpPipePath;
};

class AICOREUI_EXPORT AiSettingsDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AiSettingsDialog(const AiSettingsData &initial,
                              QWidget *parent = nullptr,
                              int initialTab = 0);

    AiSettingsData resultData() const { return mData; }

    /// Export corporate configuration template (strips API keys & proxy passwords unless includeSecrets=true).
    static QJsonObject exportConfigToJson(const AiSettingsData &data, bool includeSecrets = false);
    /// Import corporate configuration template onto an existing AiSettingsData (preserving local keys when omitted).
    static AiSettingsData importConfigFromJson(const QJsonObject &obj, const AiSettingsData &base);

    /// True if profile is ready to be used directly in chat (local server, or cloud profile with API key).
    static bool isProfileReadyForChat(const AiProviderProfile &profile);
    /// Indices of profiles to display in the chat composer dropdown (configured profiles + activeIndex; falls back to all if none configured).
    static QList<int> chatVisibleProfileIndices(const QList<AiProviderProfile> &profiles, int activeIndex);
    /// Generate a unique profile ID based on baseSlug (e.g. "openrouter_2").
    static QString generateUniqueProfileId(const QString &baseSlug, const QList<AiProviderProfile> &existing);
    /// Duplicate an existing profile preserving URL, API key, extraParam, and tuning parameters.
    static AiProviderProfile duplicateProfile(const AiProviderProfile &src, const QList<AiProviderProfile> &existing);
    /// Create a new profile from a provider preset template (auto-copying API key from another profile of the same provider if present).
    static AiProviderProfile createProfileFromTemplate(const AiProviderProfile &tmpl, const QList<AiProviderProfile> &existing);
    /// Merge centrally managed corporate profiles from admin policy (v_ai_admin_policy) into the user's profile list.
    /// Keeps all personal profiles intact, prepends corporate profiles, and never leaks shared admin keys to user QSettings.
    static void mergeCorporateProfiles(QList<AiProviderProfile> &profiles,
                                       int &activeIndexOut,
                                       int &helperIndexOut,
                                       class QSettings *userSettings = nullptr,
                                       const QJsonObject &policyOverride = QJsonObject());
    /// Load/save arbitrary user profile lists with seamless backward-compatible migration from legacy QSettings.
    static QList<AiProviderProfile> loadProfilesFromSettings(class QSettings &s,
                                                             int &activeIndexOut,
                                                             int &helperIndexOut);
    static void saveProfilesToSettings(class QSettings &s,
                                       const QList<AiProviderProfile> &profiles,
                                       int activeIndex,
                                       int helperIndex);

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;
    void showEvent(QShowEvent *ev) override;
    void reject() override; // asks before edited values are thrown away

private:
    void clampToAvailableScreen();

    AiSettingsData mData;
    int mEditedIdx = 0;
    bool mGeometryClampedOnShow = false;
    std::function<QByteArray()> mFormState;
    QByteArray mStateAtOpen;
    QListWidget *mProfilesList = nullptr;
    QPushButton *mEvalBtn = nullptr;
    std::function<void()> mOnDeleteProfile;
    std::function<void()> mOnDuplicateProfile;
    std::function<void()> mOnMoveProfileUp;
    std::function<void()> mOnMoveProfileDown;
    std::function<void()> mOnAddProfileMenu;
    std::function<void()> mOnRenameProfile;
    std::function<void()> mOnActivateProfile;
    std::function<void(const QPoint &)> mOnProfileContextMenu;
};

#endif // AISETTINGSDIALOG_H
