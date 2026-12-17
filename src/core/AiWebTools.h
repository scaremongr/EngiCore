#ifndef AIWEBTOOLS_H
#define AIWEBTOOLS_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrl>

struct AiWebSearchConfig {
    bool enabled = true;
    QString provider = QStringLiteral("duckduckgo"); // "duckduckgo" | "tavily" | "brave" | "searxng"
    QString apiKey;
    QString customEndpoint; // SearXNG URL
    QString allowedDomains; // comma/newline separated whitelist; empty = any public domain
    bool ignoreSslErrors = false;
    QString searchLanguage = QStringLiteral("ru");
};

/// Native C++/WinHTTP web search & web page reader for AiLib (zero Python dependency).
/// Enforces SSRF protection (blocks localhost/RFC1918/link-local/metadata IPs) and optional domain whitelisting.
class AICORE_EXPORT AiWebTools
{
public:
    static AiWebSearchConfig config();
    static void setConfig(const AiWebSearchConfig &cfg);
    static AiWebSearchConfig loadFromSettings();
    static void saveToSettings(const AiWebSearchConfig &cfg);

    static QString defaultNormativeDomains();
    static QString defaultNormativeDomainsForLanguage(const QString &language);

    /// Validates that a URL is public HTTP(S), non-SSRF, and matches allowedDomains (if configured).
    /// When resolveDns is false, validates scheme, host syntax, IP literals, and whitelist without DNS lookup.
    static bool validatePublicUrl(const QString &rawUrl,
                                  const AiWebSearchConfig &cfg,
                                  QString *errOut = nullptr,
                                  bool resolveDns = true);

    /// Unit-testable helpers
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
    static QJsonArray parseOpenverseImagesJson(const QByteArray &raw, int maxResults = 8);
    static QJsonArray parseWikimediaCommonsImagesJson(const QByteArray &raw, int maxResults = 8);
    static QJsonArray parseWikipediaSearchJson(const QByteArray &raw, const QString &lang = QStringLiteral("ru"), int maxResults = 8);
    static QString decodeHtmlBytes(const QByteArray &raw, const QString &contentTypeHeader = QString());

    /// Agent tool entrypoints (safe to run on background worker thread; respects AiToolCancellation)
    static QJsonObject webSearch(const QJsonObject &args);
    static QJsonObject searchImages(const QJsonObject &args);
    static QJsonObject fetchWebPage(const QJsonObject &args);

private:
    static QJsonObject makeOk(const QJsonValue &result);
    static QJsonObject makeError(const QString &message);
    static QStringList parseDomainList(const QString &raw);
    static bool isDomainAllowed(const QString &host, const QStringList &whitelist);
};

#endif // AIWEBTOOLS_H
