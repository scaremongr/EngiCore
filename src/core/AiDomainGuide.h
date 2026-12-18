#ifndef AIDOMAINGUIDE_H
#define AIDOMAINGUIDE_H

#include "AiCore_global.h"

#include <QString>

/// Loads the comprehensive VProject Russian domain guide for the LLM.
/// Checks external editable `ai_domain_guide.md` files first (so administrators/GIPs
/// can customize company regulations without recompiling), and falls back to the
/// built-in guide compiled into AiLib.
class AICORE_EXPORT AiDomainGuide
{
public:
    /// Returns the full domain guide (system prompt knowledge base).
    static QString loadFullGuide(QString *sourcePathOut = nullptr);

    /// Returns a compact high-signal guide (~1.5K tokens instead of ~16K) tailored for
    /// economy mode, Russian (GigaChat / YandexGPT) and direct Chinese APIs, or 32K-64K local models.
    /// Detailed module rules remain available on demand via the `get_domain_guide` tool.
    static QString loadCompactGuide();

    /// Returns the built-in compiled domain guide.
    static QString builtInGuide();

    /// Returns a specific section of the guide by topic keyword
    /// (e.g. "consist", "techspecs", "approvals", "plots", "tasks", "word", "dwg", "upload", or "all").
    static QString guideByTopic(const QString &topic);

    /// Language-decoupled overloads (INT05): "ru" or "en" while exposing the exact same tool names and safety rules.
    static QString builtInGuideForLanguage(const QString &language);
    static QString loadFullGuideForLanguage(const QString &language, QString *sourcePathOut = nullptr);
    static QString loadCompactGuideForLanguage(const QString &language);
    static QString guideByTopicForLanguage(const QString &topic, const QString &language);

    /// Layered system prompt helpers (GLOB01): Core + Standards Profile + Host Addendum.
    static QString normalizeStandardsProfileId(const QString &rawId, bool *recognizedOut = nullptr);
    static QString coreSystemPromptLayer(bool compact = false,
                                         const QString &language = QStringLiteral("ru"));
    static QString standardsSystemPromptLayer(const QString &standardsProfileId,
                                              bool compact = false,
                                              const QString &language = QStringLiteral("ru"));
    static QString assembleLayeredSystemPrompt(bool compact = false,
                                               const QString &standardsProfileId = QString(),
                                               const QString &language = QString(),
                                               const QString &hostAddendumOverride = QString(),
                                               QString *sourceInfoOut = nullptr);
};

#endif // AIDOMAINGUIDE_H
