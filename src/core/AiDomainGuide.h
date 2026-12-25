#ifndef AIDOMAINGUIDE_H
#define AIDOMAINGUIDE_H

#include "AiCore_global.h"

#include <QSet>
#include <QString>
#include <QStringList>

/// Options for assembling a dynamic, model-capability-aware layered system prompt.
struct AICORE_EXPORT AiSystemPromptOptions {
    bool compact = false;
    QString standardsProfileId;
    QString language;
    QString hostAddendumOverride;
    bool supportsVision = true;
    bool dynamicToolGroups = false;
    QSet<QString> activeToolGroups;
};

/// Loads the engineering domain guide and topic cookbooks for the LLM.
/// Checks external editable `ai_domain_guide.md` files first (so administrators
/// can customize company regulations without recompiling), and falls back to the
/// built-in modular layered guide compiled into AiCore.
class AICORE_EXPORT AiDomainGuide
{
public:
    /// Returns the full domain guide (system prompt knowledge base).
    static QString loadFullGuide(QString *sourcePathOut = nullptr);

    /// Returns a compact high-signal guide tailored for economy mode or smaller context windows.
    /// Detailed cookbooks remain available on demand via the `get_domain_guide` tool.
    static QString loadCompactGuide();

    /// Returns the built-in compiled domain guide.
    static QString builtInGuide();

    /// Returns a specific cookbook or section of the guide by topic keyword
    /// (e.g. "cad_script", "dwg_edit", "twin_3d", "office_docs", "engineering_calcs", "mcp_workspace", or "all").
    static QString guideByTopic(const QString &topic);

    /// Language-decoupled overloads: "ru" or "en" while exposing the exact same tool names and safety rules.
    static QString builtInGuideForLanguage(const QString &language);
    static QString loadFullGuideForLanguage(const QString &language, QString *sourcePathOut = nullptr);
    static QString loadCompactGuideForLanguage(const QString &language);
    static QString guideByTopicForLanguage(const QString &topic, const QString &language);

    /// Canonical cookbook topic IDs served by `cookbookByTopic` and `get_domain_guide`.
    static QStringList availableCookbookTopics();

    /// Returns a dedicated domain-neutral cookbook section for a canonical topic or known alias.
    /// Returns empty QString if the topic does not match any built-in cookbook.
    static QString cookbookByTopic(const QString &topic, const QString &language = QString());

    /// Layered system prompt helpers: Core + Standards Profile + Host Addendum.
    static QString normalizeStandardsProfileId(const QString &rawId, bool *recognizedOut = nullptr);
    static QString coreSystemPromptLayer(bool compact = false,
                                         const QString &language = QStringLiteral("ru"));
    static QString coreSystemPromptLayer(bool compact,
                                         const QString &language,
                                         bool supportsVision,
                                         bool dynamicToolGroups,
                                         const QSet<QString> &activeToolGroups);
    static QString standardsSystemPromptLayer(const QString &standardsProfileId,
                                              bool compact = false,
                                              const QString &language = QStringLiteral("ru"));
    static QString assembleLayeredSystemPrompt(bool compact = false,
                                               const QString &standardsProfileId = QString(),
                                               const QString &language = QString(),
                                               const QString &hostAddendumOverride = QString(),
                                               QString *sourceInfoOut = nullptr);
    static QString assembleSystemPrompt(const AiSystemPromptOptions &opts,
                                        QString *sourceInfoOut = nullptr);
};

#endif // AIDOMAINGUIDE_H
