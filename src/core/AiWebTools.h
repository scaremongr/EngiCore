#ifndef AIWEBTOOLS_H
#define AIWEBTOOLS_H

#include "AiCore_global.h"
#include "AiLlmClient.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <functional>

struct AiWebSearchConfig {
    bool enabled = true;
    // "serper" | "tavily" | "brave" | "yandex" | "searxng" | "llm_native" | "duckduckgo"
    QString provider = QStringLiteral("duckduckgo");
    QString apiKey;
    QString folderId;       // Yandex Cloud Search API v2 folderId
    QString customEndpoint; // SearXNG URL (or custom Yandex Search endpoint)
    QString allowedDomains; // comma/newline separated whitelist; empty = any public domain
    bool ignoreSslErrors = false;
    QString searchLanguage = QStringLiteral("ru");
};

struct AiWebHttpMockReply {
    bool ok = false;
    int statusCode = 0;
    QString contentType;
    QByteArray body;
    QString error;
};

/// Native C++/WinHTTP web search & web page reader for AiLib (zero Python dependency).
/// Enforces SSRF protection (blocks localhost/RFC1918/link-local/metadata IPs) and optional domain whitelisting.
class AICORE_EXPORT AiWebTools
{
public:
    using WebHttpTransportOverrideFn = std::function<AiWebHttpMockReply(
        const QString &method,
        const QString &url,
        const QList<QPair<QString, QString>> &headers,
        const QByteArray &body)>;

    static AiWebSearchConfig config();
    static void setConfig(const AiWebSearchConfig &cfg);
    static AiWebSearchConfig loadFromSettings();
    static void saveToSettings(const AiWebSearchConfig &cfg);

    static void setActiveLlmProfile(const AiProviderProfile &profile);
    static AiProviderProfile activeLlmProfile();

    /// Installs a transport override called AFTER DLP/profile and cancellation checks (for offline tests).
    static void setHttpTransportOverride(WebHttpTransportOverrideFn overrideFn);

    static QString defaultNormativeDomains();
    static QString defaultNormativeDomainsForLanguage(const QString &language);

    /// Validates that a URL is public HTTP(S), non-SSRF, and matches allowedDomains (if configured).
    /// When resolveDns is false, validates scheme, host syntax, IP literals, and whitelist without DNS lookup.
    static bool validatePublicUrl(const QString &rawUrl,
                                  const AiWebSearchConfig &cfg,
                                  QString *errOut = nullptr,
                                  bool resolveDns = true);

    /// Unit-testable helpers
    static QString normalizeSearxngEndpoint(const QString &rawEndpoint);
    static QString htmlToReadableText(const QString &html,
                                      QString *titleOut = nullptr,
                                      const QUrl &baseUrl = QUrl(),
                                      QJsonArray *linksOut = nullptr,
                                      bool stripBoilerplate = true);
    static QJsonObject parseWebDocumentBytes(const QByteArray &rawBytes,
                                             const QString &contentType,
                                             const QString &rawUrl,
                                             int offsetChars = 0,
                                             int maxChars = 18000);
    static int cleanupTempFiles(int maxAgeHours = 24);
    static QJsonArray parseDuckDuckGoHtml(const QString &html, int maxResults = 8);
    static QJsonArray parseBingRssXml(const QByteArray &xmlBytes, int maxResults = 8);
    static QJsonArray parseSerperSearchJson(const QByteArray &raw, int maxResults = 8, QString *answerOut = nullptr);
    static QJsonArray parseSerperImagesJson(const QByteArray &raw, int maxResults = 8);
    static QJsonArray parseYandexSearchResponse(const QByteArray &raw, int maxResults = 8);
    static QJsonArray parseGeminiGroundingJson(const QByteArray &raw, int maxResults = 8, QString *answerOut = nullptr);
    static QJsonArray parseOpenAiResponsesSearchJson(const QByteArray &raw, int maxResults = 8, QString *answerOut = nullptr);
    static QJsonArray parseAnthropicWebSearchJson(const QByteArray &raw, int maxResults = 8, QString *answerOut = nullptr);
    static QJsonArray parseOpenRouterWebSearchJson(const QByteArray &raw, int maxResults = 8, QString *answerOut = nullptr);
    static QJsonArray mergeBatchSearchResults(const QList<QJsonArray> &perQueryResults,
                                              int maxResults = 8,
                                              bool *truncatedOut = nullptr);
    static QJsonArray parseOpenverseImagesJson(const QByteArray &raw, int maxResults = 8);
    static QJsonArray parseWikimediaCommonsImagesJson(const QByteArray &raw, int maxResults = 8);
    static QJsonArray parseWikipediaSearchJson(const QByteArray &raw, const QString &lang = QStringLiteral("ru"), int maxResults = 8);
    static QString decodeHtmlBytes(const QByteArray &raw, const QString &contentTypeHeader = QString());

    /// Agent tool entrypoints (safe to run on background worker thread; respects AiToolCancellation)
    static QJsonObject webSearch(const QJsonObject &args);
    /// Tests an unsaved config without modifying global AiWebTools::config().
    static QJsonObject testWebSearch(const AiWebSearchConfig &overrideCfg,
                                     const QString &query,
                                     const AiProviderProfile *overrideLlmProfile = nullptr);
    static QJsonObject searchImages(const QJsonObject &args);
    static QJsonObject fetchWebPage(const QJsonObject &args);

private:
    static QJsonObject webSearchWithConfig(const QJsonObject &args,
                                           const AiWebSearchConfig &cfg,
                                           const AiProviderProfile *overrideLlmProfile);
    static QJsonObject makeOk(const QJsonValue &result);
    static QJsonObject makeError(const QString &message);
    static QStringList parseDomainList(const QString &raw);
    static bool isDomainAllowed(const QString &host, const QStringList &whitelist);
};

#endif // AIWEBTOOLS_H
