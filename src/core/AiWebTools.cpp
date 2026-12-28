#include "AiWebTools.h"
#include "AiCadOfficeEngine.h"
#include "AiHostBridge.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiToolCancellation.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QHostInfo>
#include <QImage>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QUrlQuery>
#include <QUuid>
#include <QXmlStreamReader>

#include <algorithm>
#include <memory>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace {

QMutex gWebCfgMutex;
AiWebSearchConfig gWebCfg;
bool gWebCfgLoaded = false;

QMutex gActiveLlmMutex;
AiProviderProfile gActiveLlmProfile;
bool gHasActiveLlmProfile = false;

QMutex gHttpOverrideMutex;
AiWebTools::WebHttpTransportOverrideFn gHttpOverride;

/// `resolvedName`: the address came from DNS. Some VPN clients answer every public name from 198.18.0.0/15.
bool isPrivateOrReservedIp(const QHostAddress &addr, bool resolvedName = false)
{
    if (addr.isNull()) return true;
    if (addr.isLoopback() || addr.isLinkLocal() || addr.isMulticast() || addr.isBroadcast() || addr.isNull()) {
        return true;
    }

    if (addr.protocol() == QAbstractSocket::IPv4Protocol) {
        const quint32 ip = addr.toIPv4Address();
        const quint8 b0 = (ip >> 24) & 0xFF;
        const quint8 b1 = (ip >> 16) & 0xFF;
        if (b0 == 0) return true;                               // 0.0.0.0/8
        if (b0 == 10) return true;                              // 10.0.0.0/8 (RFC1918)
        if (b0 == 127) return true;                             // 127.0.0.0/8 (loopback)
        if (b0 == 169 && b1 == 254) return true;                // 169.254.0.0/16 (link-local / cloud metadata)
        if (b0 == 172 && (b1 >= 16 && b1 <= 31)) return true;   // 172.16.0.0/12 (RFC1918)
        if (b0 == 192 && b1 == 168) return true;                // 192.168.0.0/16 (RFC1918)
        if (b0 == 100 && (b1 >= 64 && b1 <= 127)) return true;  // 100.64.0.0/10 (CGNAT)
        if (b0 >= 224) return true;                             // multicast / reserved
        const quint32 net24 = ip >> 8;
        if (net24 == 0xC00000 || net24 == 0xC00002 || net24 == 0xC63364 || net24 == 0xCB0071) return true; // RFC 6890
        if (!resolvedName && b0 == 198 && (b1 & 0xFE) == 18) return true; // 198.18.0.0/15
        return false;
    }

    if (addr.protocol() == QAbstractSocket::IPv6Protocol) {
        const Q_IPV6ADDR ip6 = addr.toIPv6Address();
        // ::1 or ::
        bool allZero = true;
        for (int i = 0; i < 15; ++i) {
            if (ip6[i] != 0) { allZero = false; break; }
        }
        if (allZero && (ip6[15] == 0 || ip6[15] == 1)) return true;
        // IPv4-mapped ::ffff:a.b.c.d
        bool okV4 = false;
        const quint32 mapped = addr.toIPv4Address(&okV4);
        if (okV4) return isPrivateOrReservedIp(QHostAddress(mapped));
        // Unique local fc00::/7 or link-local fe80::/10
        const auto v4At = [&ip6](int i) {
            return QHostAddress((quint32(ip6[i]) << 24) | (quint32(ip6[i + 1]) << 16) | (quint32(ip6[i + 2]) << 8) | ip6[i + 3]);
        };
        const auto zeros = [&ip6](int from, int to) {
            for (int i = from; i < to; ++i) if (ip6[i] != 0) return false;
            return true;
        };
        if (zeros(0, 12)) return true;                                                     // ::a.b.c.d (deprecated)
        if (ip6[0] == 0 && ip6[1] == 0x64 && ip6[2] == 0xFF && ip6[3] == 0x9B) {           // NAT64
            return !zeros(4, 12) || isPrivateOrReservedIp(v4At(12));
        }
        if (ip6[0] == 0x20 && ip6[1] == 0x02) return isPrivateOrReservedIp(v4At(2));       // 6to4
        if (ip6[0] == 0x20 && ip6[1] == 0x01 && ip6[2] == 0x0D && ip6[3] == 0xB8) return true; // documentation
        if (ip6[0] == 0x20 && ip6[1] == 0x01 && ip6[2] == 0 && ip6[3] == 0) return true;   // Teredo
        if (ip6[0] == 0xFE && (ip6[1] & 0xC0) == 0xC0) return true;                        // site-local
        if ((ip6[0] & 0xFE) == 0xFC) return true;
        if (ip6[0] == 0xFE && (ip6[1] & 0xC0) == 0x80) return true;
        return false;
    }
    return true;
}

QString cp1251ToQString(const QByteArray &bytes)
{
    static const ushort kCp1251High[128] = {
        0x0402,0x0403,0x201A,0x0453,0x201E,0x2026,0x2020,0x2021,0x20AC,0x2030,0x0409,0x2039,0x040A,0x040C,0x040B,0x040F,
        0x0452,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x0020,0x2122,0x0459,0x203A,0x045A,0x045C,0x045B,0x045F,
        0x00A0,0x040E,0x045E,0x0408,0x00A4,0x0490,0x00A6,0x00A7,0x0401,0x00A9,0x0404,0x00AB,0x00AC,0x00AD,0x00AE,0x0407,
        0x00B0,0x00B1,0x0406,0x0456,0x0491,0x00B5,0x00B6,0x00B7,0x0451,0x2116,0x0454,0x00BB,0x0458,0x0405,0x0455,0x0457,
        0x0410,0x0411,0x0412,0x0413,0x0414,0x0415,0x0416,0x0417,0x0418,0x0419,0x041A,0x041B,0x041C,0x041D,0x041E,0x041F,
        0x0420,0x0421,0x0422,0x0423,0x0424,0x0425,0x0426,0x0427,0x0428,0x0429,0x042A,0x042B,0x042C,0x042D,0x042E,0x042F,
        0x0430,0x0431,0x0432,0x0433,0x0434,0x0435,0x0436,0x0437,0x0438,0x0439,0x043A,0x043B,0x043C,0x043D,0x043E,0x043F,
        0x0440,0x0441,0x0442,0x0443,0x0444,0x0445,0x0446,0x0447,0x0448,0x0449,0x044A,0x044B,0x044C,0x044D,0x044E,0x044F
    };
    QString out;
    out.reserve(bytes.size());
    for (unsigned char c : bytes) {
        out.append(c < 0x80 ? QChar(c) : QChar(kCp1251High[c - 0x80]));
    }
    return out;
}

QString decodeHtmlEntities(QString s)
{
    s.replace(QStringLiteral("&nbsp;"), QStringLiteral(" "));
    s.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    s.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    s.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    s.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    s.replace(QStringLiteral("&apos;"), QStringLiteral("'"));
    s.replace(QStringLiteral("&#39;"), QStringLiteral("'"));
    s.replace(QStringLiteral("&laquo;"), QStringLiteral("«"));
    s.replace(QStringLiteral("&raquo;"), QStringLiteral("»"));
    s.replace(QStringLiteral("&mdash;"), QStringLiteral("—"));
    s.replace(QStringLiteral("&ndash;"), QStringLiteral("–"));
    s.replace(QStringLiteral("&hellip;"), QStringLiteral("…"));
    s.replace(QStringLiteral("&deg;"), QStringLiteral("°"));
    s.replace(QStringLiteral("&plusmn;"), QStringLiteral("±"));
    s.replace(QStringLiteral("&copy;"), QStringLiteral("©"));

    static const QRegularExpression decRe(QStringLiteral(R"(&#(\d{2,6});)"));
    int pos = 0;
    while (true) {
        const auto m = decRe.match(s, pos);
        if (!m.hasMatch()) break;
        const uint code = m.captured(1).toUInt();
        const QString rep = (code >= 32 && code <= 0xFFFF) ? QString(QChar(static_cast<ushort>(code))) : QStringLiteral(" ");
        s.replace(m.capturedStart(), m.capturedLength(), rep);
        pos = m.capturedStart() + rep.size();
    }
    static const QRegularExpression hexRe(QStringLiteral(R"(&#[xX]([0-9a-fA-F]{2,5});)"));
    pos = 0;
    while (true) {
        const auto m = hexRe.match(s, pos);
        if (!m.hasMatch()) break;
        bool ok = false;
        const uint code = m.captured(1).toUInt(&ok, 16);
        const QString rep = (ok && code >= 32 && code <= 0xFFFF) ? QString(QChar(static_cast<ushort>(code))) : QStringLiteral(" ");
        s.replace(m.capturedStart(), m.capturedLength(), rep);
        pos = m.capturedStart() + rep.size();
    }
    return s;
}

struct WebHttpReply {
    bool ok = false;
    int statusCode = 0;
    QString contentType;
    QByteArray body;
    QString error;
};

WebHttpReply httpRequestSync(const QString &method,
                             const QString &urlStr,
                             const QList<QPair<QString, QString>> &headers,
                             const QByteArray &reqBody,
                             bool ignoreSsl,
                             int timeoutMs = 20000,
                             int maxBytes = 2 * 1024 * 1024,
                             const QString &userAgent = QString(),
                             const AiWebSearchConfig *redirectPolicyCfg = nullptr)
{
    WebHttpReply rep;
    const AiOutboundCheckResult netChk = AiPrivacyShield::validateOutboundWebRequest(
        urlStr, QStringLiteral("web_http"));
    if (!netChk.allowed) {
        rep.error = netChk.blockReason;
        return rep;
    }
    if (AiToolCancellation::isCancelled()) {
        rep.error = QStringLiteral("Веб-запрос отменён пользователем.");
        return rep;
    }
    AiWebTools::WebHttpTransportOverrideFn overrideFn;
    {
        QMutexLocker lk(&gHttpOverrideMutex);
        overrideFn = gHttpOverride;
    }
    if (overrideFn) {
        AiPrivacyShield::recordNetworkAttempt(true);
        const AiWebHttpMockReply mock = overrideFn(method, urlStr, headers, reqBody);
        rep.ok = mock.ok;
        rep.statusCode = mock.statusCode;
        rep.contentType = mock.contentType;
        rep.body = mock.body;
        rep.error = mock.error;
        return rep;
    }
#ifdef Q_OS_WIN
    const std::wstring wUa = userAgent.trimmed().isEmpty()
        ? (AiHostRegistry::host()->appIdentity().httpUserAgent + QStringLiteral(" (Engineering CAD Assistant; Windows WinHTTP)")).toStdWString()
        : userAgent.trimmed().toStdWString();

    const AiProxyConfig proxyCfg = AiLlmClient::proxyConfig();
    QString currentUrl = urlStr;
    QString currentMethod = method;
    QByteArray currentBody = reqBody;
    QList<QPair<QString, QString>> currentHeaders = headers;

    for (int hop = 0; hop <= 5; ++hop) {
        rep = WebHttpReply{};
        const QUrl url(currentUrl);
        if (!url.isValid() || url.host().isEmpty()) {
            rep.error = QStringLiteral("Некорректный URL: %1").arg(currentUrl);
            return rep;
        }

        const bool isHttps = url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
        const INTERNET_PORT port = static_cast<INTERNET_PORT>(url.port(isHttps ? 443 : 80));
        QString pathAndQuery = url.path(QUrl::FullyEncoded);
        if (pathAndQuery.isEmpty()) pathAndQuery = QStringLiteral("/");
        if (url.hasQuery()) pathAndQuery += QStringLiteral("?") + url.query(QUrl::FullyEncoded);

        const AiOutboundCheckResult netChk = AiPrivacyShield::validateOutboundWebRequest(
            currentUrl, QStringLiteral("web_http"));
        if (!netChk.allowed) {
            rep.error = netChk.blockReason;
            return rep;
        }
        AiPrivacyShield::recordNetworkAttempt(true);

        HINTERNET hSession = nullptr;
        if (proxyCfg.mode == AiProxyConfig::DirectNoProxy) {
            hSession = WinHttpOpen(wUa.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        } else if (proxyCfg.mode == AiProxyConfig::CustomProxy && !proxyCfg.hostPort.trimmed().isEmpty()) {
            QString proxySpec = proxyCfg.hostPort.trimmed();
            if (proxySpec.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) proxySpec.remove(0, 7);
            else if (proxySpec.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) proxySpec.remove(0, 8);
            while (proxySpec.endsWith('/')) proxySpec.chop(1);
            QString bypass = proxyCfg.bypassList.trimmed();
            if (bypass.isEmpty()) bypass = QStringLiteral("localhost;127.0.0.1;<local>");
            const std::wstring wProxy = proxySpec.toStdWString();
            const std::wstring wBypass = bypass.toStdWString();
            hSession = WinHttpOpen(wUa.c_str(), WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                   wProxy.c_str(), wBypass.c_str(), 0);
        } else {
            hSession = WinHttpOpen(wUa.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            if (!hSession) {
                hSession = WinHttpOpen(wUa.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            }
        }
        if (!hSession) {
            rep.error = QStringLiteral("WinHttpOpen failed (%1)").arg(GetLastError());
            return rep;
        }

        WinHttpSetTimeouts(hSession, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

        DWORD secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        if (!WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &secureProtocols, sizeof(secureProtocols))) {
            secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &secureProtocols, sizeof(secureProtocols));
        }

        const std::wstring wHost = url.host().toStdWString();
        HINTERNET hConnect = WinHttpConnect(hSession, wHost.c_str(), port, 0);
        if (!hConnect) {
            rep.error = QStringLiteral("Не удалось подключиться к %1 (код %2)").arg(url.host()).arg(GetLastError());
            WinHttpCloseHandle(hSession);
            return rep;
        }

        const std::wstring wMethod = currentMethod.toStdWString();
        const std::wstring wPath = pathAndQuery.toStdWString();
        HINTERNET hRequest = WinHttpOpenRequest(
            hConnect, wMethod.c_str(), wPath.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
            isHttps ? WINHTTP_FLAG_SECURE : 0);
        if (!hRequest) {
            rep.error = QStringLiteral("WinHttpOpenRequest failed (%1)").arg(GetLastError());
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            return rep;
        }

        if (proxyCfg.mode == AiProxyConfig::CustomProxy && !proxyCfg.username.trimmed().isEmpty()) {
            const std::wstring wUser = proxyCfg.username.toStdWString();
            const std::wstring wPass = proxyCfg.password.toStdWString();
            WinHttpSetCredentials(hRequest, WINHTTP_AUTH_TARGET_PROXY, WINHTTP_AUTH_SCHEME_BASIC,
                                  wUser.c_str(), wPass.c_str(), nullptr);
        }

        // Handle redirects manually so EVERY redirect hop is re-validated against SSRF & domain policy!
        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

        if (isHttps && ignoreSsl) {
            DWORD secFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                             SECURITY_FLAG_IGNORE_CERT_DATE_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
            WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
        }

        // Request gzip/deflate auto-decompression if supported
        DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));

        QString hdrBlock;
        for (const auto &h : std::as_const(currentHeaders)) {
            hdrBlock += h.first + QStringLiteral(": ") + h.second + QStringLiteral("\r\n");
        }
        if (!hdrBlock.isEmpty()) {
            const std::wstring wHdr = hdrBlock.toStdWString();
            WinHttpAddRequestHeaders(hRequest, wHdr.c_str(), static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
        }

        if (AiToolCancellation::isCancelled()) {
            rep.error = QStringLiteral("Веб-запрос отменён пользователем.");
            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            return rep;
        }

        const BOOL sent = WinHttpSendRequest(
            hRequest,
            WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            currentBody.isEmpty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char *>(currentBody.constData()),
            static_cast<DWORD>(currentBody.size()),
            static_cast<DWORD>(currentBody.size()),
            0);

        if (!sent || !WinHttpReceiveResponse(hRequest, nullptr)) {
            const DWORD err = GetLastError();
            rep.error = QStringLiteral("Сетевая ошибка WinHTTP (код %1) при обращении к %2").arg(err).arg(url.host());
            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            return rep;
        }

        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        rep.statusCode = static_cast<int>(status);

        // Manual SSRF-checked redirect following (301, 302, 303, 307, 308)
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            wchar_t locBuf[2048] = {};
            DWORD locSize = sizeof(locBuf);
            const bool hasLoc = WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_LOCATION,
                                                    WINHTTP_HEADER_NAME_BY_INDEX, locBuf, &locSize, WINHTTP_NO_HEADER_INDEX);
            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            if (!hasLoc) {
                rep.error = QStringLiteral("HTTP %1 без заголовка Location.").arg(status);
                return rep;
            }
            if (hop >= 5) {
                rep.error = QStringLiteral("Превышено максимальное число HTTP-редиректов (5).");
                return rep;
            }
            const QUrl resolved = url.resolved(QUrl(QString::fromWCharArray(locBuf).trimmed()));
            const QString nextUrl = resolved.toString();
            AiWebSearchConfig ssrfCheckCfg;
            if (redirectPolicyCfg) {
                ssrfCheckCfg = *redirectPolicyCfg;
            }
            QString redirErr;
            if (!AiWebTools::validatePublicUrl(nextUrl, ssrfCheckCfg, &redirErr, true)) {
                rep.error = QStringLiteral("Редирект заблокирован защитой SSRF/политики доменов (%1): %2").arg(nextUrl, redirErr);
                return rep;
            }
            if (resolved.host().compare(url.host(), Qt::CaseInsensitive) != 0 ||
                (url.scheme() == QLatin1String("https") && resolved.scheme() != url.scheme())) {
                currentHeaders.clear(); // they can hold the key of the search provider
            }
            currentUrl = nextUrl;
            if (status == 303 || ((status == 301 || status == 302) && currentMethod.compare(QStringLiteral("POST"), Qt::CaseInsensitive) == 0)) {
                currentMethod = QStringLiteral("GET");
                currentBody.clear();
            }
            continue;
        }

        wchar_t ctBuf[256] = {};
        DWORD ctSize = sizeof(ctBuf);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_TYPE,
                                WINHTTP_HEADER_NAME_BY_INDEX, ctBuf, &ctSize, WINHTTP_NO_HEADER_INDEX)) {
            rep.contentType = QString::fromWCharArray(ctBuf);
        }

        QByteArray data;
        for (;;) {
            if (AiToolCancellation::isCancelled()) {
                rep.error = QStringLiteral("Веб-запрос отменён пользователем.");
                WinHttpCloseHandle(hRequest);
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                return rep;
            }
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
            const DWORD toRead = qMin<DWORD>(avail, 16384);
            QByteArray chunk(static_cast<int>(toRead), Qt::Uninitialized);
            DWORD actuallyRead = 0;
            if (!WinHttpReadData(hRequest, chunk.data(), toRead, &actuallyRead) || actuallyRead == 0) break;
            data.append(chunk.constData(), static_cast<int>(actuallyRead));
            if (data.size() >= maxBytes) break;
        }

        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);

        rep.ok = true;
        rep.body = data;
        return rep;
    }
    return rep;
#else
    Q_UNUSED(method); Q_UNUSED(urlStr); Q_UNUSED(headers); Q_UNUSED(reqBody);
    Q_UNUSED(ignoreSsl); Q_UNUSED(timeoutMs); Q_UNUSED(maxBytes); Q_UNUSED(userAgent); Q_UNUSED(redirectPolicyCfg);
    rep.error = QStringLiteral("WinHTTP web tools are supported on Windows.");
    return rep;
#endif
}

bool queryHasCyrillic(const QString &text)
{
    for (const QChar &ch : text) {
        const ushort u = ch.unicode();
        if (u >= 0x0400 && u <= 0x04FF) return true;
    }
    return false;
}

bool saveWebImageAndMakeVision(const QByteArray &rawBytes,
                               const QString &contentType,
                               const QString &label,
                               QString *localPathOut,
                               QSize *origSizeOut,
                               QJsonObject *visionObjOut,
                               QString *errOut)
{
    QImage img = QImage::fromData(rawBytes);
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
        if (errOut) *errOut = QStringLiteral("Загруженные данные не являются корректным растровым изображением (%1).").arg(contentType);
        return false;
    }
    if (origSizeOut) *origSizeOut = img.size();

    const QString dirPath = QDir::temp().filePath(QStringLiteral("vproject_ai_webimg"));
    QDir().mkpath(dirPath);

    const bool isPngLike = contentType.contains(QStringLiteral("png"), Qt::CaseInsensitive) ||
                           img.hasAlphaChannel();
    const QString ext = isPngLike ? QStringLiteral("png") : QStringLiteral("jpg");
    const QString outPath = QDir(dirPath).filePath(
        QStringLiteral("webimg_%1.%2").arg(QUuid::createUuid().toString(QUuid::Id128).left(10), ext));

    // Cap saved disk copy at 2400px so huge raw Wikimedia originals stay fast while remaining sharp
    QImage diskImg = img;
    if (diskImg.width() > 2400 || diskImg.height() > 2400) {
        diskImg = diskImg.scaled(2400, 2400, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    if (isPngLike) {
        if (!diskImg.save(outPath, "PNG")) {
            if (errOut) *errOut = QStringLiteral("Не удалось сохранить PNG на диск.");
            return false;
        }
    } else {
        if (!diskImg.save(outPath, "JPEG", 90)) {
            if (errOut) *errOut = QStringLiteral("Не удалось сохранить JPEG на диск.");
            return false;
        }
    }
    if (localPathOut) *localPathOut = outPath;

    if (visionObjOut) {
        QImage visImg = img;
        if (visImg.width() > 1024 || visImg.height() > 1024) {
            visImg = visImg.scaled(1024, 1024, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        QByteArray vba;
        QBuffer vbuf(&vba);
        vbuf.open(QIODevice::WriteOnly);
        const bool okVis = isPngLike ? visImg.save(&vbuf, "PNG") : visImg.save(&vbuf, "JPEG", 85);
        if (okVis && !vba.isEmpty()) {
            const QString mime = isPngLike ? QStringLiteral("image/png") : QStringLiteral("image/jpeg");
            *visionObjOut = QJsonObject{
                {"label", label.isEmpty() ? QStringLiteral("Изображение из интернета") : label},
                {"data_url", QStringLiteral("data:%1;base64,%2").arg(mime, QString::fromLatin1(vba.toBase64()))}
            };
        }
    }
    return true;
}

} // namespace

QJsonObject AiWebTools::makeOk(const QJsonValue &result)
{
    return QJsonObject{{"ok", true}, {"result", result}};
}

QJsonObject AiWebTools::makeError(const QString &message)
{
    return QJsonObject{{"ok", false}, {"error", message}};
}

QString AiWebTools::defaultNormativeDomains()
{
    return QStringLiteral("docs.cntd.ru, consultant.ru, minstroyrf.gov.ru, gge.ru, mos.ru, gost.ru, protect.gost.ru, normacs.ru, publication.pravo.gov.ru");
}

QString AiWebTools::defaultNormativeDomainsForLanguage(const QString &language)
{
    const QString lang = language.trimmed().toLower();
    if (lang == QLatin1String("en") || lang.startsWith(QLatin1String("en-")) || lang.startsWith(QLatin1String("en_"))) {
        return QStringLiteral("iso.org, astm.org, ashrae.org, din.de, bsigroup.com, iccsafe.org, cen.eu");
    }
    return defaultNormativeDomains();
}

AiWebSearchConfig AiWebTools::config()
{
    QMutexLocker lk(&gWebCfgMutex);
    if (!gWebCfgLoaded) {
        gWebCfgLoaded = true;
        lk.unlock();
        const AiWebSearchConfig loaded = loadFromSettings();
        lk.relock();
        gWebCfg = loaded;
    }
    return gWebCfg;
}

void AiWebTools::setConfig(const AiWebSearchConfig &cfg)
{
    QMutexLocker lk(&gWebCfgMutex);
    gWebCfg = cfg;
    gWebCfgLoaded = true;
}

AiWebSearchConfig AiWebTools::loadFromSettings()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings s(id.settingsOrg, id.settingsApp);
    AiWebSearchConfig c;
    c.enabled = s.value(QStringLiteral("webSearch/enabled"), true).toBool();
    c.provider = s.value(QStringLiteral("webSearch/provider"), QStringLiteral("duckduckgo")).toString().trimmed().toLower();
    if (c.provider.isEmpty()) c.provider = QStringLiteral("duckduckgo");
    c.apiKey = AiPrivacyShield::unprotectSecret(s.value(QStringLiteral("webSearch/apiKey")).toString().trimmed());
    c.folderId = s.value(QStringLiteral("webSearch/folderId")).toString().trimmed();
    c.customEndpoint = s.value(QStringLiteral("webSearch/customEndpoint")).toString().trimmed();
    c.allowedDomains = s.value(QStringLiteral("webSearch/allowedDomains")).toString().trimmed();
    c.ignoreSslErrors = s.value(QStringLiteral("webSearch/ignoreSslErrors"), false).toBool();
    c.searchLanguage = s.value(QStringLiteral("webSearch/searchLanguage"), QStringLiteral("ru")).toString().trimmed().toLower();
    if (c.searchLanguage.isEmpty()) c.searchLanguage = QStringLiteral("ru");

    const QJsonObject policy = AiHostRegistry::host()->loadEnterpriseAdminPolicy();
    if (policy.contains(QStringLiteral("web_search_allowed")) &&
        !policy.value(QStringLiteral("web_search_allowed")).toBool(true)) {
        c.enabled = false;
    }
    if (policy.value(QStringLiteral("force_searxng")).toBool(false)) {
        const QString searxUrl = policy.value(QStringLiteral("searxng_url")).toString().trimmed();
        if (!searxUrl.isEmpty()) {
            c.provider = QStringLiteral("searxng");
            c.customEndpoint = searxUrl;
        }
    }
    return c;
}

void AiWebTools::saveToSettings(const AiWebSearchConfig &cfg)
{
    setConfig(cfg);
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings s(id.settingsOrg, id.settingsApp);
    s.setValue(QStringLiteral("webSearch/enabled"), cfg.enabled);
    s.setValue(QStringLiteral("webSearch/provider"), cfg.provider);
    s.setValue(QStringLiteral("webSearch/apiKey"), AiPrivacyShield::protectSecret(cfg.apiKey));
    s.setValue(QStringLiteral("webSearch/folderId"), cfg.folderId.trimmed());
    s.setValue(QStringLiteral("webSearch/customEndpoint"), cfg.customEndpoint);
    s.setValue(QStringLiteral("webSearch/allowedDomains"), cfg.allowedDomains);
    s.setValue(QStringLiteral("webSearch/ignoreSslErrors"), cfg.ignoreSslErrors);
    s.setValue(QStringLiteral("webSearch/searchLanguage"), cfg.searchLanguage.isEmpty() ? QStringLiteral("ru") : cfg.searchLanguage);
}

void AiWebTools::setActiveLlmProfile(const AiProviderProfile &profile)
{
    QMutexLocker lk(&gActiveLlmMutex);
    gActiveLlmProfile = profile;
    gHasActiveLlmProfile = true;
}

AiProviderProfile AiWebTools::activeLlmProfile()
{
    QMutexLocker lk(&gActiveLlmMutex);
    return gHasActiveLlmProfile ? gActiveLlmProfile : AiProviderProfile{};
}

void AiWebTools::setHttpTransportOverride(WebHttpTransportOverrideFn overrideFn)
{
    QMutexLocker lk(&gHttpOverrideMutex);
    gHttpOverride = std::move(overrideFn);
}

QString AiWebTools::normalizeSearxngEndpoint(const QString &rawEndpoint)
{
    QString base = rawEndpoint.trimmed();
    if (base.isEmpty()) return {};
    while (base.endsWith(QLatin1Char('/'))) base.chop(1);
    if (base.endsWith(QStringLiteral("/search"), Qt::CaseInsensitive)) {
        base.chop(7);
        while (base.endsWith(QLatin1Char('/'))) base.chop(1);
    }
    return base + QStringLiteral("/search");
}

QStringList AiWebTools::parseDomainList(const QString &raw)
{
    QStringList out;
    static const QRegularExpression sepRe(QStringLiteral(R"([,;\s]+)"));
    for (QString tok : raw.split(sepRe, Qt::SkipEmptyParts)) {
        tok = tok.trimmed().toLower();
        if (tok.startsWith(QStringLiteral("http://"))) tok = tok.mid(7);
        else if (tok.startsWith(QStringLiteral("https://"))) tok = tok.mid(8);
        const int slash = tok.indexOf('/');
        if (slash >= 0) tok = tok.left(slash);
        while (tok.startsWith('.')) tok.remove(0, 1);
        if (!tok.isEmpty() && !out.contains(tok)) out.append(tok);
    }
    return out;
}

bool AiWebTools::isDomainAllowed(const QString &host, const QStringList &whitelist)
{
    if (whitelist.isEmpty()) return true;
    const QString h = host.trimmed().toLower();
    for (const QString &d : whitelist) {
        if (h == d || h.endsWith(QStringLiteral(".") + d)) return true;
    }
    return false;
}

bool AiWebTools::validatePublicUrl(const QString &rawUrl,
                                   const AiWebSearchConfig &cfg,
                                   QString *errOut,
                                   bool resolveDns)
{
    const QUrl u(rawUrl.trimmed());
    if (!u.isValid()) {
        if (errOut) *errOut = QStringLiteral("Некорректный URL.");
        return false;
    }
    const QString scheme = u.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) {
        if (errOut) *errOut = QStringLiteral("Разрешены только протоколы http:// и https:// (получено: %1).").arg(scheme);
        return false;
    }
    QString host = u.host().trimmed().toLower();
    while (host.endsWith(QLatin1Char('.'))) host.chop(1); // "localhost." is the same host
    if (host.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("URL не содержит имени хоста.");
        return false;
    }

    // Block internal / local / single-label hostnames immediately (SSRF protection)
    QHostAddress ipLiteral;
    const bool isIp = ipLiteral.setAddress(host);
    if (host == QStringLiteral("localhost") ||
        host.endsWith(QStringLiteral(".localhost")) ||
        host.endsWith(QStringLiteral(".local")) ||
        host.endsWith(QStringLiteral(".localdomain")) ||
        host.endsWith(QStringLiteral(".internal")) ||
        host.endsWith(QStringLiteral(".intranet")) ||
        host.endsWith(QStringLiteral(".corp")) ||
        host.endsWith(QStringLiteral(".lan")) ||
        host.endsWith(QStringLiteral(".home")) ||
        host.endsWith(QStringLiteral(".home.arpa")) ||
        host == QStringLiteral("metadata.google.internal") ||
        (!isIp && !host.contains(QLatin1Char('.')))) {
        if (errOut) *errOut = QStringLiteral("Доступ к локальным/внутренним хостам запрещён (%1).").arg(host);
        return false;
    }

    // Check IP literal directly
    if (isIp) {
        if (isPrivateOrReservedIp(ipLiteral)) {
            if (errOut) *errOut = QStringLiteral("Доступ к локальным/приватным IP-адресам запрещён (%1).").arg(host);
            return false;
        }
    } else if (resolveDns) {
        const QHostInfo hi = QHostInfo::fromName(host);
        if (hi.error() == QHostInfo::NoError && !hi.addresses().isEmpty()) {
            for (const QHostAddress &addr : hi.addresses()) {
                if (isPrivateOrReservedIp(addr, true)) {
                    if (errOut) {
                        *errOut = QStringLiteral("Домен «%1» разрешается во внутренний IP (%2) — заблокировано защитой SSRF.")
                                      .arg(host, addr.toString());
                    }
                    return false;
                }
            }
        } else if (AiLlmClient::proxyConfig().mode == AiProxyConfig::DirectNoProxy) {
            if (errOut) {
                *errOut = QStringLiteral("Не удалось разрешить DNS для «%1» — заблокировано защитой SSRF.").arg(host);
            }
            return false;
        }
    }

    const QStringList whitelist = parseDomainList(cfg.allowedDomains);
    if (!isDomainAllowed(host, whitelist)) {
        if (errOut) {
            *errOut = QStringLiteral("Домен «%1» не входит в разрешённый белый список доменов в Настройках ИИ.").arg(host);
        }
        return false;
    }
    return true;
}

QString AiWebTools::decodeHtmlBytes(const QByteArray &raw, const QString &contentTypeHeader)
{
    const QString ctLow = contentTypeHeader.toLower();
    if (ctLow.contains(QStringLiteral("windows-1251")) || ctLow.contains(QStringLiteral("cp1251"))) {
        return cp1251ToQString(raw);
    }
    const QByteArray head = raw.left(2048).toLower();
    if ((head.contains("charset=windows-1251") || head.contains("charset=\"windows-1251\"") || head.contains("charset=cp1251")) &&
        !head.contains("charset=utf-8")) {
        return cp1251ToQString(raw);
    }
    return QString::fromUtf8(raw);
}

QString AiWebTools::htmlToReadableText(const QString &html,
                                       QString *titleOut,
                                       const QUrl &baseUrl,
                                       QJsonArray *linksOut,
                                       bool stripBoilerplate)
{
    if (titleOut) {
        static const QRegularExpression titleRe(QStringLiteral(R"(<title[^>]*>(.*?)</title>)"),
                                                QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
        const auto tm = titleRe.match(html);
        if (tm.hasMatch()) {
            *titleOut = decodeHtmlEntities(tm.captured(1)).simplified();
        }
    }

    auto stripCoreNoise = [](QString s) -> QString {
        static const QRegularExpression stripBlocksRe(
            QStringLiteral(R"(<(script|style|noscript|svg|iframe|head|template)\b[^>]*>.*?</\1>)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
        s.replace(stripBlocksRe, QStringLiteral(" "));
        static const QRegularExpression commentRe(QStringLiteral(R"(<!--.*?-->)"), QRegularExpression::DotMatchesEverythingOption);
        s.replace(commentRe, QStringLiteral(" "));
        return s;
    };

    auto htmlFragmentToCleanText = [&](QString s, QJsonArray *collectedLinks) -> QString {
        // Convert <a href="...">label</a> into Markdown [label](resolvedUrl) & collect unique http(s) links
        static const QRegularExpression anchorRe(
            QStringLiteral(R"RE(<a\b[^>]*\bhref\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>"']+))[^>]*>(.*?)</a>)RE"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
        static const QRegularExpression innerTagRe(QStringLiteral(R"(<[^>]+>)"));

        QSet<QString> seenUrls;
        QString withLinks;
        withLinks.reserve(s.size());
        int lastPos = 0;
        auto it = anchorRe.globalMatch(s);
        while (it.hasNext()) {
            const auto m = it.next();
            withLinks.append(s.mid(lastPos, m.capturedStart() - lastPos));
            lastPos = m.capturedEnd();

            QString rawHref = !m.captured(1).isEmpty() ? m.captured(1)
                            : (!m.captured(2).isEmpty() ? m.captured(2) : m.captured(3));
            rawHref = decodeHtmlEntities(rawHref.trimmed());

            QString label = m.captured(4);
            label.replace(innerTagRe, QStringLiteral(" "));
            label = decodeHtmlEntities(label).simplified();

            QString resolvedStr;
            if (!rawHref.isEmpty() &&
                !rawHref.startsWith(QLatin1Char('#')) &&
                !rawHref.startsWith(QStringLiteral("javascript:"), Qt::CaseInsensitive) &&
                !rawHref.startsWith(QStringLiteral("mailto:"), Qt::CaseInsensitive) &&
                !rawHref.startsWith(QStringLiteral("tel:"), Qt::CaseInsensitive) &&
                !rawHref.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
                QUrl resolved;
                if (rawHref.startsWith(QStringLiteral("//"))) {
                    resolved = QUrl(QStringLiteral("https:") + rawHref);
                } else if (baseUrl.isValid() && !baseUrl.isEmpty()) {
                    resolved = baseUrl.resolved(QUrl(rawHref));
                } else {
                    resolved = QUrl(rawHref);
                }
                const QString sch = resolved.scheme().toLower();
                if (resolved.isValid() && (sch == QStringLiteral("http") || sch == QStringLiteral("https")) && !resolved.host().isEmpty()) {
                    resolvedStr = resolved.toString(QUrl::FullyEncoded);
                }
            }

            if (!resolvedStr.isEmpty() && collectedLinks && collectedLinks->size() < 60 && !seenUrls.contains(resolvedStr)) {
                seenUrls.insert(resolvedStr);
                collectedLinks->append(QJsonObject{
                    {"text", label.isEmpty() ? resolvedStr.left(80) : label.left(120)},
                    {"url", resolvedStr}
                });
            }

            if (!label.isEmpty() && !resolvedStr.isEmpty() &&
                (baseUrl.isValid() || linksOut != nullptr) &&
                resolvedStr.size() <= 240 &&
                label.compare(resolvedStr, Qt::CaseInsensitive) != 0) {
                withLinks.append(QStringLiteral("[%1](%2)").arg(label, resolvedStr));
            } else {
                withLinks.append(label);
            }
        }
        withLinks.append(s.mid(lastPos));
        s = std::move(withLinks);

        static const QRegularExpression blockEndRe(
            QStringLiteral(R"(</?(?:p|div|br|li|tr|h[1-6]|section|article|blockquote|hr|header|footer|table|nav|aside|main)\b[^>]*>)"),
            QRegularExpression::CaseInsensitiveOption);
        s.replace(blockEndRe, QStringLiteral("\n"));

        static const QRegularExpression cellSepRe(QStringLiteral(R"(</?(?:td|th)\b[^>]*>)"), QRegularExpression::CaseInsensitiveOption);
        s.replace(cellSepRe, QStringLiteral(" | "));

        static const QRegularExpression tagRe(QStringLiteral(R"(<[^>]+>)"));
        s.replace(tagRe, QStringLiteral(" "));

        s = decodeHtmlEntities(s);

        QStringList cleanLines;
        for (const QString &rawLine : s.split('\n')) {
            const QString line = rawLine.simplified();
            if (line.isEmpty() || line == QStringLiteral("|")) continue;
            cleanLines.append(line);
        }
        return cleanLines.join(QStringLiteral("\n"));
    };

    const QString coreCleaned = stripCoreNoise(html);
    if (!stripBoilerplate) {
        return htmlFragmentToCleanText(coreCleaned, linksOut);
    }

    // Strip navigation / sidebar / footer / form chrome, but guard against ASP.NET WebForms
    // (where the entire body sits inside <form>) by falling back if too little text survives.
    QString chromeStripped = coreCleaned;
    static const QRegularExpression stripChromeRe(
        QStringLiteral(R"(<(nav|aside|footer|menu|header)\b[^>]*>.*?</\1>)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    chromeStripped.replace(stripChromeRe, QStringLiteral(" "));
    QString noForm = chromeStripped;
    static const QRegularExpression stripFormRe(
        QStringLiteral(R"(<form\b[^>]*>.*?</form>)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    noForm.replace(stripFormRe, QStringLiteral(" "));

    QJsonArray candidateLinks;
    const QString textNoForm = htmlFragmentToCleanText(noForm, linksOut ? &candidateLinks : nullptr);
    if (textNoForm.size() >= 120) {
        if (linksOut) *linksOut = candidateLinks;
        return textNoForm;
    }

    QJsonArray chromeLinks;
    const QString textChrome = htmlFragmentToCleanText(chromeStripped, linksOut ? &chromeLinks : nullptr);
    if (textChrome.size() >= 120 || textChrome.size() >= textNoForm.size() + 40) {
        if (linksOut) *linksOut = chromeLinks;
        return textChrome;
    }

    QJsonArray fullLinks;
    const QString textFull = htmlFragmentToCleanText(coreCleaned, linksOut ? &fullLinks : nullptr);
    if (textFull.size() > textChrome.size() * 2 && textFull.size() >= 80) {
        if (linksOut) *linksOut = fullLinks;
        return textFull;
    }
    if (linksOut) *linksOut = candidateLinks;
    return textNoForm;
}

namespace {

QString detectWebDocExtension(const QByteArray &rawBytes, const QString &contentType, const QString &rawUrl)
{
    const QString ct = contentType.toLower();
    const QString pathLow = QUrl(rawUrl).path().toLower();
    const bool isPdfMagic = rawBytes.startsWith("%PDF-");
    const bool isZipMagic = rawBytes.startsWith("PK\x03\x04");
    static const unsigned char kOleMagic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    const bool isOleMagic = rawBytes.size() >= 8 && memcmp(rawBytes.constData(), kOleMagic, 8) == 0;

    if (ct.contains(QStringLiteral("application/pdf")) || isPdfMagic || pathLow.endsWith(QStringLiteral(".pdf"))) {
        return QStringLiteral("pdf");
    }
    if (ct.contains(QStringLiteral("wordprocessingml.document")) || pathLow.endsWith(QStringLiteral(".docx"))) {
        return QStringLiteral("docx");
    }
    if (ct.contains(QStringLiteral("spreadsheetml.sheet")) || pathLow.endsWith(QStringLiteral(".xlsx"))) {
        return QStringLiteral("xlsx");
    }
    if (ct.contains(QStringLiteral("application/msword")) || (isOleMagic && pathLow.endsWith(QStringLiteral(".doc")))) {
        return QStringLiteral("doc");
    }
    if (ct.contains(QStringLiteral("application/vnd.ms-excel")) || (isOleMagic && pathLow.endsWith(QStringLiteral(".xls")))) {
        return QStringLiteral("xls");
    }
    if (ct.contains(QStringLiteral("application/rtf")) || ct.contains(QStringLiteral("text/rtf")) ||
        rawBytes.startsWith("{\\rtf") || pathLow.endsWith(QStringLiteral(".rtf"))) {
        return QStringLiteral("rtf");
    }
    if (isZipMagic && (ct.contains(QStringLiteral("application/octet-stream")) || ct.contains(QStringLiteral("application/zip")))) {
        if (rawBytes.contains("word/document.xml")) return QStringLiteral("docx");
        if (rawBytes.contains("xl/workbook.xml")) return QStringLiteral("xlsx");
    }
    return QString();
}

} // namespace

QJsonObject AiWebTools::parseWebDocumentBytes(const QByteArray &rawBytes,
                                              const QString &contentType,
                                              const QString &rawUrl,
                                              int offsetChars,
                                              int maxChars)
{
    if (rawBytes.isEmpty()) {
        return makeError(QStringLiteral("Получен пустой документ по URL: %1").arg(rawUrl));
    }
    const QString ext = detectWebDocExtension(rawBytes, contentType, rawUrl);
    if (ext.isEmpty()) {
        return makeError(QStringLiteral("Неподдерживаемый бинарный формат документа (%1).").arg(contentType));
    }

    const QString dirPath = QDir::temp().filePath(QStringLiteral("vproject_ai_webdoc"));
    QDir().mkpath(dirPath);
    const QString tmpPath = QDir(dirPath).filePath(
        QStringLiteral("webdoc_%1.%2").arg(QUuid::createUuid().toString(QUuid::Id128).left(10), ext));

    {
        QFile f(tmpPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return makeError(QStringLiteral("Не удалось сохранить загруженный документ во временный файл."));
        }
        if (f.write(rawBytes) != rawBytes.size()) {
            f.close();
            QFile::remove(tmpPath);
            return makeError(QStringLiteral("Ошибка записи временного файла документа."));
        }
        f.close();
    }

    const QJsonObject readRes = AiCadOfficeEngine::readDocumentContent(QJsonObject{
        {"file_path", tmpPath},
        {"offset_chars", qMax(0, offsetChars)},
        {"max_chars", qBound(1000, maxChars, 50000)}
    });
    QFile::remove(tmpPath);

    if (!readRes.value(QStringLiteral("ok")).toBool()) {
        return makeError(QStringLiteral("Документ (%1) загружен с %2, но не удалось извлечь текст: %3")
                             .arg(ext.toUpper(), rawUrl, readRes.value(QStringLiteral("error")).toString()));
    }

    QJsonObject docOut = readRes.value(QStringLiteral("result")).toObject();
    docOut.remove(QStringLiteral("plot_id"));
    docOut.insert(QStringLiteral("url"), rawUrl);
    docOut.insert(QStringLiteral("is_document"), true);
    docOut.insert(QStringLiteral("document_type"), ext);
    docOut.insert(QStringLiteral("content_type"), contentType);
    docOut.insert(QStringLiteral("size_bytes"), rawBytes.size());
    if (docOut.value(QStringLiteral("title")).toString().trimmed().isEmpty()) {
        const QString fn = QUrl(rawUrl).fileName();
        if (!fn.isEmpty()) docOut.insert(QStringLiteral("title"), fn);
    }
    // Synthesize unified top-level `text` for DOCX/PDF/XLSX so callers of fetch_web_page always have `text`
    if (!docOut.contains(QStringLiteral("text")) || docOut.value(QStringLiteral("text")).toString().isEmpty()) {
        QStringList parts;
        if (docOut.contains(QStringLiteral("paragraphs"))) {
            for (const QJsonValue &pv : docOut.value(QStringLiteral("paragraphs")).toArray()) {
                const QString line = pv.toString().trimmed();
                if (!line.isEmpty()) parts.append(line);
            }
        }
        if (docOut.contains(QStringLiteral("tables"))) {
            for (const QJsonValue &tv : docOut.value(QStringLiteral("tables")).toArray()) {
                const QJsonArray rows = tv.toObject().value(QStringLiteral("rows")).toArray();
                for (const QJsonValue &rv : rows) {
                    QStringList cells;
                    for (const QJsonValue &cv : rv.toArray()) cells.append(cv.toVariant().toString().trimmed());
                    if (!cells.isEmpty()) parts.append(cells.join(QStringLiteral(" | ")));
                }
            }
        }
        if (docOut.contains(QStringLiteral("pages"))) {
            for (const QJsonValue &pgv : docOut.value(QStringLiteral("pages")).toArray()) {
                const QJsonObject pgo = pgv.toObject();
                const QString pt = pgo.value(QStringLiteral("text")).toString().trimmed();
                if (!pt.isEmpty()) parts.append(pt);
            }
        }
        if (docOut.contains(QStringLiteral("sheets"))) {
            for (const QJsonValue &sv : docOut.value(QStringLiteral("sheets")).toArray()) {
                const QJsonObject so = sv.toObject();
                const QString sName = so.value(QStringLiteral("name")).toString();
                if (!sName.isEmpty()) parts.append(QStringLiteral("=== %1 ===").arg(sName));
                for (const QJsonValue &rv : so.value(QStringLiteral("rows")).toArray()) {
                    QStringList cells;
                    for (const QJsonValue &cv : rv.toArray()) cells.append(cv.toVariant().toString().trimmed());
                    if (!cells.isEmpty()) parts.append(cells.join(QStringLiteral(" | ")));
                }
            }
        }
        if (!parts.isEmpty()) {
            docOut.insert(QStringLiteral("text"), parts.join(QStringLiteral("\n")));
        }
    }
    return makeOk(docOut);
}

int AiWebTools::cleanupTempFiles(int maxAgeHours)
{
    int removed = 0;
    const QDateTime cutoff = (maxAgeHours > 0)
        ? QDateTime::currentDateTime().addSecs(-qint64(maxAgeHours) * 3600)
        : QDateTime();

    const QStringList dirs = {
        QDir::temp().filePath(QStringLiteral("vproject_ai_webimg")),
        QDir::temp().filePath(QStringLiteral("vproject_ai_webdoc"))
    };
    for (const QString &dirPath : dirs) {
        QDir d(dirPath);
        if (!d.exists()) continue;
        const QFileInfoList entries = d.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
        for (const QFileInfo &fi : entries) {
            if (!cutoff.isValid() || fi.lastModified() <= cutoff) {
                if (QFile::remove(fi.absoluteFilePath())) ++removed;
            }
        }
    }
    return removed;
}

QJsonArray AiWebTools::parseDuckDuckGoHtml(const QString &html, int maxResults)
{
    QJsonArray results;
    const int cap = qBound(1, maxResults, 20);

    // Extract actual target URL from DuckDuckGo redirect links (/l/?uddg=https%3A%2F%2F...)
    auto unwrapDdgUrl = [](QString rawHref) -> QString {
        rawHref = decodeHtmlEntities(rawHref.trimmed());
        if (rawHref.startsWith(QStringLiteral("//"))) rawHref.prepend(QStringLiteral("https:"));
        const QUrl u(rawHref);
        if (rawHref.contains(QStringLiteral("uddg="))) {
            const QUrlQuery q(u.isRelative() ? QUrl(QStringLiteral("https://duckduckgo.com") + rawHref) : u);
            const QString target = q.queryItemValue(QStringLiteral("uddg"), QUrl::FullyDecoded);
            if (!target.isEmpty()) return target;
        }
        return rawHref;
    };

    // Pattern 1: Standard html.duckduckgo.com result links + snippets (accepts single or double quotes)
    static const QRegularExpression linkRe(
        QStringLiteral(R"RE(<a[^>]*class=["'][^"']*result__a[^"']*["'][^>]*href=["']([^"']+)["'][^>]*>(.*?)</a>)RE"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression linkRevRe(
        QStringLiteral(R"RE(<a[^>]*href=["']([^"']+)["'][^>]*class=["'][^"']*result__a[^"']*["'][^>]*>(.*?)</a>)RE"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression snipRe(
        QStringLiteral(R"RE(class=["'][^"']*result__snippet[^"']*["'][^>]*>(.*?)</(?:a|div|span|td)>)RE"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression tagRe(QStringLiteral(R"(<[^>]+>)"));

    auto extractMatches = [&](const QRegularExpression &lRe, const QRegularExpression &sRe, int maxDist) {
        QList<QPair<int, QJsonObject>> list;
        auto it = lRe.globalMatch(html);
        while (it.hasNext() && list.size() < cap) {
            const auto m = it.next();
            const QString url = unwrapDdgUrl(m.captured(1));
            QString title = m.captured(2);
            title.replace(tagRe, QStringLiteral(" "));
            title = decodeHtmlEntities(title).simplified();
            if (url.isEmpty() || title.isEmpty()) continue;

            QString snippet;
            const auto sm = sRe.match(html, m.capturedEnd());
            if (sm.hasMatch() && sm.capturedStart() - m.capturedEnd() < maxDist) {
                snippet = sm.captured(1);
                snippet.replace(tagRe, QStringLiteral(" "));
                snippet = decodeHtmlEntities(snippet).simplified();
            }

            const QUrl parsedUrl(url);
            list.append({m.capturedStart(), QJsonObject{
                {"title", title},
                {"url", url},
                {"domain", parsedUrl.host().toLower()},
                {"snippet", snippet}
            }});
        }
        return list;
    };

    QList<QPair<int, QJsonObject>> found = extractMatches(linkRe, snipRe, 2500);
    if (found.isEmpty()) {
        found = extractMatches(linkRevRe, snipRe, 2500);
    }

    // Pattern 2: lite.duckduckgo.com uses single quotes on class='result-link' / class='result-snippet'
    if (found.isEmpty()) {
        static const QRegularExpression liteLinkRe(
            QStringLiteral(R"RE(<a[^>]*href=["']([^"']+)["'][^>]*class=["'][^"']*result-link[^"']*["'][^>]*>(.*?)</a>)RE"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
        static const QRegularExpression liteLinkRevRe(
            QStringLiteral(R"RE(<a[^>]*class=["'][^"']*result-link[^"']*["'][^>]*href=["']([^"']+)["'][^>]*>(.*?)</a>)RE"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
        static const QRegularExpression liteSnipRe(
            QStringLiteral(R"RE(<td[^>]*class=["'][^"']*result-snippet[^"']*["'][^>]*>(.*?)</td>)RE"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
        found = extractMatches(liteLinkRe, liteSnipRe, 2200);
        if (found.isEmpty()) {
            found = extractMatches(liteLinkRevRe, liteSnipRe, 2200);
        }
    }

    for (const auto &p : found) results.append(p.second);
    return results;
}

QJsonArray AiWebTools::parseBingRssXml(const QByteArray &xmlBytes, int maxResults)
{
    QJsonArray out;
    const int cap = qBound(1, maxResults, 20);
    if (xmlBytes.isEmpty()) return out;

    static const QRegularExpression tagRe(QStringLiteral(R"(<[^>]+>)"));
    QXmlStreamReader xr(xmlBytes);
    bool inItem = false;
    QString curTitle;
    QString curLink;
    QString curDesc;

    while (!xr.atEnd() && out.size() < cap) {
        const auto tok = xr.readNext();
        if (tok == QXmlStreamReader::StartElement) {
            const QString tag = xr.name().toString().toLower();
            if (tag == QLatin1String("item")) {
                inItem = true;
                curTitle.clear();
                curLink.clear();
                curDesc.clear();
            } else if (inItem) {
                if (tag == QLatin1String("title")) {
                    curTitle = xr.readElementText(QXmlStreamReader::IncludeChildElements);
                } else if (tag == QLatin1String("link")) {
                    curLink = xr.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                } else if (tag == QLatin1String("description")) {
                    curDesc = xr.readElementText(QXmlStreamReader::IncludeChildElements);
                }
            }
        } else if (tok == QXmlStreamReader::EndElement) {
            if (inItem && xr.name().toString().compare(QStringLiteral("item"), Qt::CaseInsensitive) == 0) {
                inItem = false;
                curTitle.replace(tagRe, QStringLiteral(" "));
                curTitle = decodeHtmlEntities(curTitle).simplified();
                curDesc.replace(tagRe, QStringLiteral(" "));
                curDesc = decodeHtmlEntities(curDesc).simplified();
                const QUrl u(curLink);
                if (u.isValid() && !u.host().isEmpty() && !curTitle.isEmpty()) {
                    out.append(QJsonObject{
                        {"title", curTitle},
                        {"url", curLink},
                        {"domain", u.host().toLower()},
                        {"snippet", curDesc.left(500)}
                    });
                }
            }
        }
    }
    return out;
}

namespace {

QString canonicalSearchUrl(const QString &rawUrl)
{
    QUrl u(rawUrl.trimmed());
    if (!u.isValid() || u.host().isEmpty()) {
        return rawUrl.trimmed().toLower();
    }
    u.setScheme(u.scheme().toLower());
    u.setHost(u.host().toLower());
    QString path = u.path();
    while (path.size() > 1 && path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    u.setPath(path);
    u.setFragment(QString());
    return u.toString(QUrl::FullyEncoded);
}

QString stripXmlInlineTags(const QString &s)
{
    QString out = s;
    static const QRegularExpression tagRe(QStringLiteral(R"(<[^>]+>)"));
    out.replace(tagRe, QString());
    return decodeHtmlEntities(out).simplified();
}

} // namespace

QJsonArray AiWebTools::parseSerperSearchJson(const QByteArray &raw, int maxResults, QString *answerOut)
{
    QJsonArray out;
    const int cap = qBound(1, maxResults, 20);
    const QJsonObject root = QJsonDocument::fromJson(raw).object();
    if (answerOut) {
        const QJsonObject ab = root.value(QStringLiteral("answerBox")).toObject();
        QString ans = ab.value(QStringLiteral("answer")).toString().trimmed();
        if (ans.isEmpty()) ans = ab.value(QStringLiteral("snippet")).toString().trimmed();
        if (ans.isEmpty()) ans = root.value(QStringLiteral("knowledgeGraph")).toObject().value(QStringLiteral("description")).toString().trimmed();
        if (!ans.isEmpty()) *answerOut = ans;
    }
    const QJsonArray organic = root.value(QStringLiteral("organic")).toArray();
    for (const QJsonValue &v : organic) {
        if (out.size() >= cap) break;
        const QJsonObject o = v.toObject();
        const QString urlStr = o.value(QStringLiteral("link")).toString().trimmed();
        const QString title = o.value(QStringLiteral("title")).toString().trimmed();
        if (urlStr.isEmpty()) continue;
        const QUrl u(urlStr);
        QJsonObject item{
            {"title", title.isEmpty() ? u.host() : title},
            {"url", urlStr},
            {"domain", u.host().toLower()},
            {"snippet", o.value(QStringLiteral("snippet")).toString().simplified().left(600)}
        };
        const QString dt = o.value(QStringLiteral("date")).toString().trimmed();
        if (!dt.isEmpty()) item.insert(QStringLiteral("published_at"), dt);
        out.append(item);
    }
    return out;
}

QJsonArray AiWebTools::parseSerperImagesJson(const QByteArray &raw, int maxResults)
{
    QJsonArray out;
    const int cap = qBound(1, maxResults, 20);
    const QJsonArray imgs = QJsonDocument::fromJson(raw).object().value(QStringLiteral("images")).toArray();
    for (const QJsonValue &v : imgs) {
        if (out.size() >= cap) break;
        const QJsonObject o = v.toObject();
        const QString imgUrl = o.value(QStringLiteral("imageUrl")).toString().trimmed();
        const QString thumb = o.value(QStringLiteral("thumbnailUrl")).toString().trimmed();
        const QString best = !imgUrl.isEmpty() ? imgUrl : thumb;
        if (best.isEmpty()) continue;
        const QString title = o.value(QStringLiteral("title")).toString().trimmed();
        out.append(QJsonObject{
            {"title", title.isEmpty() ? QStringLiteral("Image") : title},
            {"url", best},
            {"preview_url", thumb.isEmpty() ? best : thumb},
            {"landing_url", o.value(QStringLiteral("link")).toString().trimmed()},
            {"domain", QUrl(best).host().toLower()},
            {"source", QStringLiteral("serper")},
            {"width", o.value(QStringLiteral("imageWidth")).toInt(0)},
            {"height", o.value(QStringLiteral("imageHeight")).toInt(0)}
        });
    }
    return out;
}

QJsonArray AiWebTools::parseYandexSearchResponse(const QByteArray &raw, int maxResults)
{
    QJsonArray out;
    const int cap = qBound(1, maxResults, 20);
    const QByteArray trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return out;

    QByteArray xmlBytes;
    if (trimmed.startsWith('{')) {
        const QJsonObject root = QJsonDocument::fromJson(trimmed).object();
        const QString b64 = root.value(QStringLiteral("rawData")).toString().trimmed();
        if (b64.isEmpty()) return out;
        xmlBytes = QByteArray::fromBase64(b64.toLatin1());
    } else {
        xmlBytes = trimmed;
    }
    if (xmlBytes.isEmpty()) return out;

    QXmlStreamReader xr(xmlBytes);
    bool inDoc = false;
    QString curUrl;
    QString curTitle;
    QString curHeadline;
    QStringList curPassages;

    auto captureMixedText = [&](const QString &endTagName) -> QString {
        QString text;
        int depth = 1;
        while (!xr.atEnd() && depth > 0) {
            const auto tok = xr.readNext();
            if (tok == QXmlStreamReader::StartElement) {
                ++depth;
            } else if (tok == QXmlStreamReader::EndElement) {
                --depth;
                if (depth == 0 && xr.name().toString().compare(endTagName, Qt::CaseInsensitive) == 0) {
                    break;
                }
            } else if (tok == QXmlStreamReader::Characters || tok == QXmlStreamReader::EntityReference) {
                text.append(xr.text());
            }
        }
        return stripXmlInlineTags(text);
    };

    while (!xr.atEnd() && out.size() < cap) {
        const auto tok = xr.readNext();
        if (tok == QXmlStreamReader::StartElement) {
            const QString tag = xr.name().toString().toLower();
            if (tag == QLatin1String("doc")) {
                inDoc = true;
                curUrl.clear();
                curTitle.clear();
                curHeadline.clear();
                curPassages.clear();
            } else if (inDoc) {
                if (tag == QLatin1String("url")) {
                    curUrl = xr.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                } else if (tag == QLatin1String("title")) {
                    curTitle = captureMixedText(QStringLiteral("title"));
                } else if (tag == QLatin1String("headline")) {
                    curHeadline = captureMixedText(QStringLiteral("headline"));
                } else if (tag == QLatin1String("passage")) {
                    const QString p = captureMixedText(QStringLiteral("passage"));
                    if (!p.isEmpty()) curPassages.append(p);
                }
            }
        } else if (tok == QXmlStreamReader::EndElement) {
            if (inDoc && xr.name().toString().compare(QStringLiteral("doc"), Qt::CaseInsensitive) == 0) {
                inDoc = false;
                const QUrl u(curUrl);
                if (!u.isValid() || u.host().isEmpty()) continue;
                QString snippet = curPassages.join(QStringLiteral(" ... "));
                if (snippet.isEmpty()) snippet = curHeadline;
                out.append(QJsonObject{
                    {"title", curTitle.isEmpty() ? u.host() : curTitle},
                    {"url", curUrl},
                    {"domain", u.host().toLower()},
                    {"snippet", snippet.left(600)}
                });
            }
        }
    }
    return out;
}

QJsonArray AiWebTools::parseGeminiGroundingJson(const QByteArray &raw, int maxResults, QString *answerOut)
{
    const int cap = qBound(1, maxResults, 20);
    const QJsonObject root = QJsonDocument::fromJson(raw).object();
    const QJsonArray cands = root.value(QStringLiteral("candidates")).toArray();
    if (cands.isEmpty()) return {};
    const QJsonObject cand = cands.first().toObject();

    if (answerOut) {
        QStringList textParts;
        for (const QJsonValue &pv : cand.value(QStringLiteral("content")).toObject().value(QStringLiteral("parts")).toArray()) {
            const QString t = pv.toObject().value(QStringLiteral("text")).toString().trimmed();
            if (!t.isEmpty()) textParts.append(t);
        }
        *answerOut = textParts.join(QStringLiteral("\n")).trimmed();
    }

    const QJsonObject gm = cand.value(QStringLiteral("groundingMetadata")).toObject();
    const QJsonArray chunks = gm.value(QStringLiteral("groundingChunks")).toArray();
    QHash<int, QString> snippetByChunkIdx;
    for (const QJsonValue &sv : gm.value(QStringLiteral("groundingSupports")).toArray()) {
        const QJsonObject so = sv.toObject();
        const QString segText = so.value(QStringLiteral("segment")).toObject().value(QStringLiteral("text")).toString().simplified();
        if (segText.isEmpty()) continue;
        for (const QJsonValue &idxVal : so.value(QStringLiteral("groundingChunkIndices")).toArray()) {
            const int ci = idxVal.toInt(-1);
            if (ci >= 0 && !snippetByChunkIdx.contains(ci)) {
                snippetByChunkIdx.insert(ci, segText.left(500));
            }
        }
    }

    QJsonArray out;
    QSet<QString> seen;
    for (int i = 0; i < chunks.size() && out.size() < cap; ++i) {
        const QJsonObject web = chunks.at(i).toObject().value(QStringLiteral("web")).toObject();
        const QString urlStr = web.value(QStringLiteral("uri")).toString().trimmed();
        if (urlStr.isEmpty()) continue;
        const QString key = canonicalSearchUrl(urlStr);
        if (seen.contains(key)) continue;
        seen.insert(key);
        const QUrl u(urlStr);
        const QString title = web.value(QStringLiteral("title")).toString().trimmed();
        out.append(QJsonObject{
            {"title", title.isEmpty() ? u.host() : title},
            {"url", urlStr},
            {"domain", u.host().toLower()},
            {"snippet", snippetByChunkIdx.value(i)}
        });
    }
    return out;
}

QJsonArray AiWebTools::parseOpenAiResponsesSearchJson(const QByteArray &raw, int maxResults, QString *answerOut)
{
    const int cap = qBound(1, maxResults, 20);
    const QJsonObject root = QJsonDocument::fromJson(raw).object();
    const QJsonArray output = root.value(QStringLiteral("output")).toArray();

    QList<QJsonObject> ordered;
    QHash<QString, int> indexByUrl;
    QStringList textParts;

    auto upsert = [&](const QString &urlStr, const QString &title, const QString &snippet) {
        if (urlStr.trimmed().isEmpty()) return;
        const QString key = canonicalSearchUrl(urlStr);
        if (indexByUrl.contains(key)) {
            const int idx = indexByUrl.value(key);
            QJsonObject existing = ordered[idx];
            if (existing.value(QStringLiteral("title")).toString().isEmpty() && !title.isEmpty()) {
                existing.insert(QStringLiteral("title"), title);
            }
            if (existing.value(QStringLiteral("snippet")).toString().isEmpty() && !snippet.isEmpty()) {
                existing.insert(QStringLiteral("snippet"), snippet.left(600));
            }
            ordered[idx] = existing;
            return;
        }
        const QUrl u(urlStr.trimmed());
        indexByUrl.insert(key, ordered.size());
        ordered.append(QJsonObject{
            {"title", title.isEmpty() ? u.host() : title},
            {"url", urlStr.trimmed()},
            {"domain", u.host().toLower()},
            {"snippet", snippet.left(600)}
        });
    };

    for (const QJsonValue &ov : output) {
        const QJsonObject item = ov.toObject();
        const QString type = item.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("message")) {
            for (const QJsonValue &cv : item.value(QStringLiteral("content")).toArray()) {
                const QJsonObject co = cv.toObject();
                if (co.value(QStringLiteral("type")).toString() == QLatin1String("output_text")) {
                    const QString txt = co.value(QStringLiteral("text")).toString().trimmed();
                    if (!txt.isEmpty()) textParts.append(txt);
                    for (const QJsonValue &av : co.value(QStringLiteral("annotations")).toArray()) {
                        const QJsonObject ao = av.toObject();
                        if (ao.value(QStringLiteral("type")).toString() == QLatin1String("url_citation")) {
                            upsert(ao.value(QStringLiteral("url")).toString(),
                                   ao.value(QStringLiteral("title")).toString().trimmed(),
                                   ao.value(QStringLiteral("text")).toString().trimmed());
                        }
                    }
                }
            }
        } else if (type == QLatin1String("web_search_call")) {
            const QJsonArray sources = item.value(QStringLiteral("action")).toObject().value(QStringLiteral("sources")).toArray();
            for (const QJsonValue &sv : sources) {
                const QJsonObject so = sv.toObject();
                upsert(so.value(QStringLiteral("url")).toString(),
                       so.value(QStringLiteral("title")).toString().trimmed(),
                       QString());
            }
        }
    }

    if (answerOut && !textParts.isEmpty()) {
        *answerOut = textParts.join(QStringLiteral("\n")).trimmed();
    }

    QJsonArray out;
    for (int i = 0; i < ordered.size() && out.size() < cap; ++i) {
        out.append(ordered.at(i));
    }
    return out;
}

QJsonArray AiWebTools::parseAnthropicWebSearchJson(const QByteArray &raw, int maxResults, QString *answerOut)
{
    const int cap = qBound(1, maxResults, 20);
    const QJsonObject root = QJsonDocument::fromJson(raw).object();
    const QJsonArray content = root.value(QStringLiteral("content")).toArray();

    QStringList textParts;
    QHash<QString, QString> citedByUrl;
    for (const QJsonValue &bv : content) {
        const QJsonObject b = bv.toObject();
        if (b.value(QStringLiteral("type")).toString() != QLatin1String("text")) continue;
        const QString t = b.value(QStringLiteral("text")).toString().trimmed();
        if (!t.isEmpty()) textParts.append(t);
        for (const QJsonValue &cv : b.value(QStringLiteral("citations")).toArray()) {
            const QJsonObject co = cv.toObject();
            const QString u = co.value(QStringLiteral("url")).toString().trimmed();
            const QString ct = co.value(QStringLiteral("cited_text")).toString().simplified();
            if (!u.isEmpty() && !ct.isEmpty() && !citedByUrl.contains(u)) {
                citedByUrl.insert(u, ct.left(500));
            }
        }
    }
    if (answerOut && !textParts.isEmpty()) {
        *answerOut = textParts.join(QStringLiteral("\n")).trimmed();
    }

    QJsonArray out;
    QSet<QString> seen;
    for (const QJsonValue &bv : content) {
        const QJsonObject b = bv.toObject();
        if (b.value(QStringLiteral("type")).toString() != QLatin1String("web_search_tool_result")) continue;
        for (const QJsonValue &iv : b.value(QStringLiteral("content")).toArray()) {
            if (out.size() >= cap) break;
            const QJsonObject item = iv.toObject();
            if (item.value(QStringLiteral("type")).toString() != QLatin1String("web_search_result")) continue;
            const QString urlStr = item.value(QStringLiteral("url")).toString().trimmed();
            if (urlStr.isEmpty()) continue;
            const QString key = canonicalSearchUrl(urlStr);
            if (seen.contains(key)) continue;
            seen.insert(key);
            const QUrl u(urlStr);
            const QString title = item.value(QStringLiteral("title")).toString().trimmed();
            QString snippet = item.value(QStringLiteral("snippet")).toString().simplified();
            if (snippet.isEmpty()) snippet = citedByUrl.value(urlStr);
            QJsonObject rec{
                {"title", title.isEmpty() ? u.host() : title},
                {"url", urlStr},
                {"domain", u.host().toLower()},
                {"snippet", snippet.left(600)}
            };
            const QString age = item.value(QStringLiteral("page_age")).toString().trimmed();
            if (!age.isEmpty()) rec.insert(QStringLiteral("published_at"), age);
            out.append(rec);
        }
    }
    return out;
}

QJsonArray AiWebTools::parseOpenRouterWebSearchJson(const QByteArray &raw, int maxResults, QString *answerOut)
{
    const int cap = qBound(1, maxResults, 20);
    const QJsonObject root = QJsonDocument::fromJson(raw).object();
    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty()) return {};
    const QJsonObject msg = choices.first().toObject().value(QStringLiteral("message")).toObject();

    if (answerOut) {
        const QString ans = msg.value(QStringLiteral("content")).toString().trimmed();
        if (!ans.isEmpty()) *answerOut = ans;
    }

    QJsonArray out;
    QSet<QString> seen;
    for (const QJsonValue &av : msg.value(QStringLiteral("annotations")).toArray()) {
        if (out.size() >= cap) break;
        const QJsonObject ao = av.toObject();
        if (ao.value(QStringLiteral("type")).toString() != QLatin1String("url_citation")) continue;
        const QJsonObject uc = ao.value(QStringLiteral("url_citation")).isObject()
            ? ao.value(QStringLiteral("url_citation")).toObject()
            : ao;
        const QString urlStr = uc.value(QStringLiteral("url")).toString().trimmed();
        if (urlStr.isEmpty()) continue;
        const QString key = canonicalSearchUrl(urlStr);
        if (seen.contains(key)) continue;
        seen.insert(key);
        const QUrl u(urlStr);
        const QString title = uc.value(QStringLiteral("title")).toString().trimmed();
        QString snippet = uc.value(QStringLiteral("content")).toString().simplified();
        if (snippet.isEmpty()) snippet = uc.value(QStringLiteral("snippet")).toString().simplified();
        out.append(QJsonObject{
            {"title", title.isEmpty() ? u.host() : title},
            {"url", urlStr},
            {"domain", u.host().toLower()},
            {"snippet", snippet.left(600)}
        });
    }
    return out;
}

QJsonArray AiWebTools::mergeBatchSearchResults(const QList<QJsonArray> &perQueryResults,
                                               int maxResults,
                                               bool *truncatedOut)
{
    const int cap = qBound(1, maxResults, 20);
    if (truncatedOut) *truncatedOut = false;

    int maxLen = 0;
    for (const QJsonArray &arr : perQueryResults) {
        if (arr.size() > maxLen) maxLen = arr.size();
    }

    QJsonArray merged;
    QSet<QString> seen;
    for (int rank = 0; rank < maxLen; ++rank) {
        for (const QJsonArray &arr : perQueryResults) {
            if (rank >= arr.size()) continue;
            const QJsonObject item = arr.at(rank).toObject();
            const QString urlStr = item.value(QStringLiteral("url")).toString().trimmed();
            if (urlStr.isEmpty()) continue;
            const QString key = canonicalSearchUrl(urlStr);
            if (seen.contains(key)) continue;
            seen.insert(key);
            if (merged.size() >= cap) {
                if (truncatedOut) *truncatedOut = true;
                return merged;
            }
            merged.append(item);
        }
    }
    return merged;
}

QJsonArray AiWebTools::parseOpenverseImagesJson(const QByteArray &raw, int maxResults)
{
    QJsonArray out;
    const int cap = qBound(1, maxResults, 20);
    const QJsonObject root = QJsonDocument::fromJson(raw).object();
    const QJsonArray items = root.value("results").toArray();
    for (const QJsonValue &v : items) {
        if (out.size() >= cap) break;
        const QJsonObject o = v.toObject();
        const QString imgUrl = o.value("url").toString().trimmed();
        const QString thumbUrl = o.value("thumbnail").toString().trimmed();
        if (imgUrl.isEmpty() && thumbUrl.isEmpty()) continue;
        const QString title = o.value("title").toString().trimmed();
        const QString bestUrl = !imgUrl.isEmpty() ? imgUrl : thumbUrl;
        out.append(QJsonObject{
            {"title", title.isEmpty() ? QStringLiteral("Image") : title},
            {"url", bestUrl},
            {"preview_url", thumbUrl.isEmpty() ? bestUrl : thumbUrl},
            {"landing_url", o.value("foreign_landing_url").toString().trimmed()},
            {"domain", QUrl(bestUrl).host().toLower()},
            {"source", o.value("source").toString(QStringLiteral("openverse"))},
            {"license", o.value("license").toString()},
            {"creator", o.value("creator").toString()},
            {"width", o.value("width").toInt(0)},
            {"height", o.value("height").toInt(0)}
        });
    }
    return out;
}

QJsonArray AiWebTools::parseWikimediaCommonsImagesJson(const QByteArray &raw, int maxResults)
{
    QJsonArray out;
    const int cap = qBound(1, maxResults, 20);
    const QJsonObject pages = QJsonDocument::fromJson(raw).object().value("query").toObject().value("pages").toObject();
    if (pages.isEmpty()) return out;

    QList<QPair<int, QJsonObject>> ranked;
    for (auto it = pages.constBegin(); it != pages.constEnd(); ++it) {
        const QJsonObject p = it.value().toObject();
        const QJsonArray iiArr = p.value("imageinfo").toArray();
        if (iiArr.isEmpty()) continue;
        const QJsonObject ii = iiArr.first().toObject();
        const QString mime = ii.value("mime").toString().trimmed().toLower();
        if (!mime.startsWith(QStringLiteral("image/"))) continue;
        const QString origUrl = ii.value("url").toString().trimmed();
        const QString thumbUrl = ii.value("thumburl").toString().trimmed();
        const bool isRasterOrig = (mime == QLatin1String("image/jpeg") || mime == QLatin1String("image/png") ||
                                   mime == QLatin1String("image/webp") || mime == QLatin1String("image/gif"));
        // For SVG/TIFF/huge files, prefer Wikimedia's rendered PNG thumbnail so QImage & Vision load it cleanly!
        const QString preferredPreview = !thumbUrl.isEmpty() ? thumbUrl : (isRasterOrig ? origUrl : QString());
        if (preferredPreview.isEmpty() && origUrl.isEmpty()) continue;

        QString cleanTitle = p.value("title").toString().trimmed();
        if (cleanTitle.startsWith(QStringLiteral("File:"), Qt::CaseInsensitive)) {
            cleanTitle.remove(0, 5);
        }
        const int idx = p.value("index").toInt(999);
        ranked.append({idx, QJsonObject{
            {"title", cleanTitle},
            {"url", origUrl.isEmpty() ? preferredPreview : origUrl},
            {"preview_url", preferredPreview.isEmpty() ? origUrl : preferredPreview},
            {"landing_url", ii.value("descriptionurl").toString().trimmed()},
            {"domain", QStringLiteral("commons.wikimedia.org")},
            {"source", QStringLiteral("wikimedia_commons")},
            {"mime", mime},
            {"width", ii.value("width").toInt(0)},
            {"height", ii.value("height").toInt(0)}
        }});
    }

    std::sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) {
        return a.first < b.first;
    });
    for (const auto &entry : ranked) {
        if (out.size() >= cap) break;
        out.append(entry.second);
    }
    return out;
}

QJsonArray AiWebTools::parseWikipediaSearchJson(const QByteArray &raw, const QString &lang, int maxResults)
{
    QJsonArray out;
    const int cap = qBound(1, maxResults, 20);
    const QJsonArray arr = QJsonDocument::fromJson(raw).object().value("query").toObject().value("search").toArray();
    static const QRegularExpression tagRe(QStringLiteral(R"(<[^>]+>)"));
    const QString host = QStringLiteral("%1.wikipedia.org").arg(lang.trimmed().isEmpty() ? QStringLiteral("ru") : lang.trimmed().toLower());

    for (const QJsonValue &v : arr) {
        if (out.size() >= cap) break;
        const QJsonObject o = v.toObject();
        const QString title = o.value("title").toString().trimmed();
        if (title.isEmpty()) continue;
        QString snippet = o.value("snippet").toString();
        snippet.replace(tagRe, QStringLiteral(" "));
        snippet = decodeHtmlEntities(snippet).simplified();

        QString slug = title;
        slug.replace(QChar(' '), QChar('_'));
        const QString pageUrl = QStringLiteral("https://%1/wiki/%2")
                                    .arg(host, QString::fromUtf8(QUrl::toPercentEncoding(slug, "/:_()")));
        out.append(QJsonObject{
            {"title", title},
            {"url", pageUrl},
            {"domain", host},
            {"snippet", snippet}
        });
    }
    return out;
}

namespace {

QJsonObject enforceWebToolDlpGuard(const QString &toolName,
                                   const QJsonObject &args,
                                   const AiWebSearchConfig &webCfg,
                                   bool forceExternal = false)
{
    const bool isLocalSearx =
        !forceExternal &&
        webCfg.provider == QLatin1String("searxng") &&
        !webCfg.customEndpoint.trimmed().isEmpty() &&
        (AiPrivacyShield::classifyEndpointUrl(webCfg.customEndpoint.trimmed()) == AiProviderTrustTier::Local);

    const AiPrivacyConfig privCfg = AiPrivacyShield::config();
    const AiOutboundCheckResult check = AiPrivacyShield::checkWebToolAllowed(
        toolName, args, {}, privCfg, nullptr, isLocalSearx);
    if (!check.allowed) {
        AiProviderProfile webProf;
        webProf.id = QStringLiteral("web_tools:") + webCfg.provider;
        webProf.displayName = QStringLiteral("WebTools (%1)").arg(toolName);
        webProf.provider = AiProviderType::CustomOpenAi;
        webProf.baseUrl = isLocalSearx ? webCfg.customEndpoint : QStringLiteral("https://web-search.external/");
        webProf.model = toolName;
        AiPrivacyShield::appendOutboundAuditEntry(
            QStringLiteral("web_tool"), webProf, {}, 1, 0,
            AiOutboundTransformStats{}, false, true, check.blockReason);
        return QJsonObject{{"ok", false}, {"error", check.blockReason}};
    }
    return QJsonObject();
}

} // namespace

QJsonObject AiWebTools::searchImages(const QJsonObject &args)
{
    const AiWebSearchConfig cfg = config();
    const QString probeUrl = (cfg.provider.compare(QLatin1String("searxng"), Qt::CaseInsensitive) == 0 &&
                              !cfg.customEndpoint.trimmed().isEmpty())
        ? cfg.customEndpoint.trimmed()
        : QStringLiteral("https://duckduckgo.com");
    const AiOutboundCheckResult profChk = AiPrivacyShield::validateOutboundWebRequest(
        probeUrl, QStringLiteral("search_web_images"));
    if (!profChk.allowed) {
        return makeError(profChk.blockReason);
    }
    if (!cfg.enabled) {
        return makeError(QStringLiteral(
            "Веб-поиск отключён в Настройках ИИ (режим закрытого контура). "
            "Чтобы разрешить поиск изображений в интернете, включите «Веб-поиск и Интернет» в Настройках ИИ-инженера."));
    }

    const QJsonObject dlpBlock = enforceWebToolDlpGuard(QStringLiteral("search_web_images"), args, cfg, false);
    if (!dlpBlock.isEmpty()) {
        return dlpBlock;
    }

    const QString query = args.value("query").toString().trimmed();
    if (query.isEmpty()) {
        return makeError(QStringLiteral("Параметр query (поисковый запрос для поиска изображений) обязателен."));
    }

    const int maxResults = qBound(1, args.value("max_results").toInt(6), 15);
    const int downloadTop = qBound(0, args.value("download_top").toInt(2), 4);
    const QStringList whitelist = parseDomainList(cfg.allowedDomains);

    QJsonArray results;
    QStringList providersUsed;
    QSet<QString> seenUrls;

    auto appendUnique = [&](const QJsonArray &batch, bool checkWhitelist) {
        for (const QJsonValue &v : batch) {
            if (results.size() >= maxResults) break;
            const QJsonObject o = v.toObject();
            const QString u = o.value("preview_url").toString(o.value("url").toString()).trimmed();
            if (u.isEmpty() || seenUrls.contains(u.toLower())) continue;
            if (checkWhitelist && !whitelist.isEmpty()) {
                const QString d1 = o.value("domain").toString().toLower();
                const QString d2 = QUrl(u).host().toLower();
                if (!isDomainAllowed(d1, whitelist) && !isDomainAllowed(d2, whitelist)) continue;
            }
            seenUrls.insert(u.toLower());
            results.append(o);
        }
    };

    // 1. Optional configured commercial/corporate providers (Serper / Tavily / Brave / SearXNG)
    if (cfg.provider == QStringLiteral("serper") && !cfg.apiKey.isEmpty()) {
        const bool useEn = cfg.searchLanguage.startsWith(QLatin1String("en"), Qt::CaseInsensitive) && !queryHasCyrillic(query);
        QJsonObject reqObj{
            {"q", query},
            {"gl", useEn ? QStringLiteral("us") : QStringLiteral("ru")},
            {"hl", useEn ? QStringLiteral("en") : QStringLiteral("ru")},
            {"num", maxResults}
        };
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("POST"), QStringLiteral("https://google.serper.dev/images"),
            {{"Content-Type", "application/json"}, {"Accept", "application/json"}, {"X-API-KEY", cfg.apiKey}},
            QJsonDocument(reqObj).toJson(QJsonDocument::Compact), cfg.ignoreSslErrors);
        if (rep.ok && rep.statusCode >= 200 && rep.statusCode < 300) {
            const QJsonArray batch = parseSerperImagesJson(rep.body, maxResults);
            if (!batch.isEmpty()) {
                providersUsed << QStringLiteral("serper");
                appendUnique(batch, true);
            }
        }
    } else if (cfg.provider == QStringLiteral("tavily") && !cfg.apiKey.isEmpty()) {
        QJsonObject reqObj{
            {"api_key", cfg.apiKey},
            {"query", query},
            {"max_results", maxResults},
            {"include_images", true},
            {"include_image_descriptions", true}
        };
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("POST"), QStringLiteral("https://api.tavily.com/search"),
            {{"Content-Type", "application/json"}, {"Accept", "application/json"}},
            QJsonDocument(reqObj).toJson(QJsonDocument::Compact), cfg.ignoreSslErrors);
        if (rep.ok && rep.statusCode >= 200 && rep.statusCode < 300) {
            const QJsonObject root = QJsonDocument::fromJson(rep.body).object();
            QJsonArray batch;
            for (const QJsonValue &iv : root.value("images").toArray()) {
                if (iv.isString()) {
                    const QString u = iv.toString().trimmed();
                    if (!u.isEmpty()) {
                        batch.append(QJsonObject{{"title", query}, {"url", u}, {"preview_url", u}, {"domain", QUrl(u).host().toLower()}, {"source", QStringLiteral("tavily")}});
                    }
                } else if (iv.isObject()) {
                    const QJsonObject io = iv.toObject();
                    const QString u = io.value("url").toString().trimmed();
                    if (!u.isEmpty()) {
                        batch.append(QJsonObject{{"title", io.value("description").toString(query)}, {"url", u}, {"preview_url", u}, {"domain", QUrl(u).host().toLower()}, {"source", QStringLiteral("tavily")}});
                    }
                }
            }
            if (!batch.isEmpty()) {
                providersUsed << QStringLiteral("tavily");
                appendUnique(batch, true);
            }
        }
    } else if (cfg.provider == QStringLiteral("brave") && !cfg.apiKey.isEmpty()) {
        QUrl u(QStringLiteral("https://api.search.brave.com/res/v1/images/search"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("q"), query);
        q.addQueryItem(QStringLiteral("count"), QString::number(maxResults));
        u.setQuery(q);
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("GET"), u.toString(QUrl::FullyEncoded),
            {{"Accept", "application/json"}, {"X-Subscription-Token", cfg.apiKey}},
            {}, cfg.ignoreSslErrors);
        if (rep.ok && rep.statusCode >= 200 && rep.statusCode < 300) {
            const QJsonObject root = QJsonDocument::fromJson(rep.body).object();
            QJsonArray batch;
            for (const QJsonValue &rv : root.value("results").toArray()) {
                const QJsonObject ro = rv.toObject();
                const QString imgUrl = ro.value("properties").toObject().value("url").toString();
                const QString thumb = ro.value("thumbnail").toObject().value("src").toString();
                const QString best = !imgUrl.isEmpty() ? imgUrl : thumb;
                if (best.isEmpty()) continue;
                batch.append(QJsonObject{
                    {"title", ro.value("title").toString(query)},
                    {"url", best},
                    {"preview_url", thumb.isEmpty() ? best : thumb},
                    {"landing_url", ro.value("url").toString()},
                    {"domain", QUrl(best).host().toLower()},
                    {"source", QStringLiteral("brave")}
                });
            }
            if (!batch.isEmpty()) {
                providersUsed << QStringLiteral("brave");
                appendUnique(batch, true);
            }
        }
    } else if (cfg.provider == QStringLiteral("searxng") && !cfg.customEndpoint.isEmpty()) {
        const QString searchUrl = normalizeSearxngEndpoint(cfg.customEndpoint);
        QUrl u(searchUrl);
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("q"), query);
        q.addQueryItem(QStringLiteral("categories"), QStringLiteral("images"));
        q.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        u.setQuery(q);
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("GET"), u.toString(QUrl::FullyEncoded),
            {{"Accept", "application/json"}}, {}, cfg.ignoreSslErrors);
        if (rep.ok && rep.statusCode >= 200 && rep.statusCode < 300) {
            const QJsonObject root = QJsonDocument::fromJson(rep.body).object();
            QJsonArray batch;
            for (const QJsonValue &rv : root.value("results").toArray()) {
                const QJsonObject ro = rv.toObject();
                const QString imgSrc = ro.value("img_src").toString().trimmed();
                const QString thumb = ro.value("thumbnail_src").toString().trimmed();
                const QString best = !imgSrc.isEmpty() ? imgSrc : thumb;
                if (best.isEmpty()) continue;
                batch.append(QJsonObject{
                    {"title", ro.value("title").toString(query)},
                    {"url", best},
                    {"preview_url", thumb.isEmpty() ? best : thumb},
                    {"landing_url", ro.value("url").toString()},
                    {"domain", QUrl(best).host().toLower()},
                    {"source", QStringLiteral("searxng")}
                });
            }
            if (!batch.isEmpty()) {
                providersUsed << QStringLiteral("searxng");
                appendUnique(batch, true);
            }
        }
    }

    // 2. Zero-key open public APIs: Wikimedia Commons (excellent Russian + English diagrams/photos) & Openverse (CC photo library)
    auto queryWikimediaCommons = [&]() {
        if (!whitelist.isEmpty() && !isDomainAllowed(QStringLiteral("commons.wikimedia.org"), whitelist)) return;
        QUrl u(QStringLiteral("https://commons.wikimedia.org/w/api.php"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("action"), QStringLiteral("query"));
        q.addQueryItem(QStringLiteral("generator"), QStringLiteral("search"));
        q.addQueryItem(QStringLiteral("gsrnamespace"), QStringLiteral("6"));
        q.addQueryItem(QStringLiteral("gsrsearch"), query);
        q.addQueryItem(QStringLiteral("gsrlimit"), QString::number(qMin(15, maxResults * 2)));
        q.addQueryItem(QStringLiteral("prop"), QStringLiteral("imageinfo"));
        q.addQueryItem(QStringLiteral("iiprop"), QStringLiteral("url|size|mime"));
        q.addQueryItem(QStringLiteral("iiurlwidth"), QStringLiteral("1024"));
        q.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        u.setQuery(q);
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("GET"), u.toString(QUrl::FullyEncoded),
            {{"Accept", "application/json"}}, {}, cfg.ignoreSslErrors, 15000, 2 * 1024 * 1024);
        if (rep.ok && rep.statusCode == 200) {
            const QJsonArray parsed = parseWikimediaCommonsImagesJson(rep.body, maxResults);
            if (!parsed.isEmpty()) {
                providersUsed << QStringLiteral("wikimedia_commons");
                appendUnique(parsed, false);
            }
        }
    };

    auto queryOpenverse = [&]() {
        if (!whitelist.isEmpty() && !isDomainAllowed(QStringLiteral("api.openverse.org"), whitelist)) return;
        QUrl u(QStringLiteral("https://api.openverse.org/v1/images/"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("q"), query);
        q.addQueryItem(QStringLiteral("page_size"), QString::number(qMin(15, maxResults)));
        u.setQuery(q);
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("GET"), u.toString(QUrl::FullyEncoded),
            {{"Accept", "application/json"}}, {}, cfg.ignoreSslErrors, 15000, 2 * 1024 * 1024);
        if (rep.ok && rep.statusCode == 200) {
            const QJsonArray parsed = parseOpenverseImagesJson(rep.body, maxResults);
            if (!parsed.isEmpty()) {
                providersUsed << QStringLiteral("openverse");
                appendUnique(parsed, false);
            }
        }
    };

    if (results.size() < maxResults && !AiToolCancellation::isCancelled()) {
        if (queryHasCyrillic(query)) {
            queryWikimediaCommons();
            if (results.size() < maxResults && !AiToolCancellation::isCancelled()) {
                queryOpenverse();
            }
        } else {
            queryOpenverse();
            if (results.size() < maxResults && !AiToolCancellation::isCancelled()) {
                queryWikimediaCommons();
            }
        }
    }

    // 3. Download top N raster reference images locally & attach for Vision inspection (with SSRF protection!)
    QJsonArray downloadedImages;
    QJsonArray visionImages;
    if (downloadTop > 0 && !results.isEmpty()) {
        AiWebSearchConfig ssrfOnlyCfg = cfg;
        ssrfOnlyCfg.allowedDomains.clear(); // CDN image hosts (thumb.wikimedia.org, live.staticflickr.com, etc.) still undergo full SSRF IP check!

        for (int i = 0; i < results.size() && downloadedImages.size() < downloadTop; ++i) {
            if (AiToolCancellation::isCancelled()) break;
            QJsonObject item = results.at(i).toObject();
            QStringList candidateUrls;
            const QString pu = item.value("preview_url").toString().trimmed();
            const QString ou = item.value("url").toString().trimmed();
            if (!pu.isEmpty()) candidateUrls << pu;
            if (!ou.isEmpty() && ou != pu) candidateUrls << ou;

            for (const QString &candUrl : candidateUrls) {
                QString valErr;
                if (!validatePublicUrl(candUrl, ssrfOnlyCfg, &valErr, true)) continue;
                const WebHttpReply imgRep = httpRequestSync(
                    QStringLiteral("GET"), candUrl,
                    {{"Accept", "image/png,image/jpeg,image/webp,image/*;q=0.8"}},
                    {}, cfg.ignoreSslErrors, 18000, 6 * 1024 * 1024);
                if (!imgRep.ok || imgRep.statusCode < 200 || imgRep.statusCode >= 300 || imgRep.body.isEmpty()) continue;

                QString localPath;
                QSize origSz;
                QJsonObject visObj;
                const QString lbl = item.value("title").toString().trimmed().left(80);
                if (saveWebImageAndMakeVision(imgRep.body, imgRep.contentType, lbl, &localPath, &origSz, &visObj, nullptr)) {
                    item.insert("local_path", localPath);
                    if (origSz.isValid()) {
                        item.insert("downloaded_width", origSz.width());
                        item.insert("downloaded_height", origSz.height());
                    }
                    results.replace(i, item);
                    downloadedImages.append(QJsonObject{
                        {"path", localPath},
                        {"label", lbl.isEmpty() ? QStringLiteral("Референс #%1").arg(downloadedImages.size() + 1) : lbl}
                    });
                    if (!visObj.isEmpty()) {
                        visionImages.append(visObj);
                    }
                    break;
                }
            }
        }
    }

    QJsonObject out{
        {"query", query},
        {"provider", providersUsed.isEmpty() ? cfg.provider : providersUsed.join(QStringLiteral("+"))},
        {"results_count", results.size()},
        {"count", results.size()},
        {"downloaded_count", downloadedImages.size()},
        {"results", results}
    };
    if (!downloadedImages.isEmpty()) out.insert("downloaded_images", downloadedImages);
    if (!visionImages.isEmpty()) out.insert("_vision_images", visionImages);
    if (results.isEmpty()) {
        out.insert("hint", QStringLiteral(
            "По точному запросу ничего не найдено. Попробуйте короткий запрос на английском или русском "
            "(например, 'human figure silhouette', 'person standing front view', 'человек силуэт') и проверьте белый список доменов в Настройках ИИ."));
    }
    return makeOk(out);
}

namespace {

bool domainMatchesWhitelist(const QString &host, const QStringList &whitelist)
{
    if (whitelist.isEmpty()) return true;
    const QString h = host.trimmed().toLower();
    for (const QString &d : whitelist) {
        if (h == d || h.endsWith(QStringLiteral(".") + d)) return true;
    }
    return false;
}

struct SingleWebQueryOutcome {
    bool ok = false;
    QString error;
    QString effectiveQuery;
    QString engineUsed;
    QString answer;
    QString fallbackNote;
    QJsonArray results;
};

SingleWebQueryOutcome executeSingleWebQuery(const QString &rawQuery,
                                            const QString &site,
                                            bool useEnglishSearch,
                                            int maxResults,
                                            bool allowWikiFallback,
                                            const QStringList &whitelist,
                                            const AiWebSearchConfig &cfg,
                                            const AiProviderProfile *overrideLlmProfile)
{
    SingleWebQueryOutcome out;
    const QString provider = cfg.provider.trimmed().toLower().isEmpty()
        ? QStringLiteral("duckduckgo")
        : cfg.provider.trimmed().toLower();
    out.engineUsed = provider;

    QString query = rawQuery.trimmed();
    if (!site.isEmpty()) {
        if (!domainMatchesWhitelist(site, whitelist)) {
            out.error = QStringLiteral("Сайт «%1» не входит в разрешённый белый список доменов.").arg(site);
            return out;
        }
        if (!query.contains(QStringLiteral("site:"), Qt::CaseInsensitive)) {
            query = QStringLiteral("site:%1 %2").arg(site, query);
        }
    } else if (!whitelist.isEmpty() && whitelist.size() <= 3 && !query.contains(QStringLiteral("site:"), Qt::CaseInsensitive)) {
        QStringList siteOr;
        for (const QString &d : whitelist) siteOr << (QStringLiteral("site:") + d);
        query = QStringLiteral("(%1) %2").arg(siteOr.join(QStringLiteral(" OR ")), query);
    }
    out.effectiveQuery = query;

    auto filterAllowed = [&](const QJsonArray &rawArr) -> QJsonArray {
        QJsonArray filtered;
        for (const QJsonValue &rv : rawArr) {
            if (filtered.size() >= maxResults) break;
            const QJsonObject ro = rv.toObject();
            const QString u = ro.value(QStringLiteral("url")).toString();
            const QString dom = ro.value(QStringLiteral("domain")).toString(QUrl(u).host()).toLower();
            if (!domainMatchesWhitelist(dom, whitelist)) continue;
            filtered.append(ro);
        }
        return filtered;
    };

    // 1. Serper.dev (Google Search JSON API)
    if (provider == QLatin1String("serper")) {
        if (cfg.apiKey.trimmed().isEmpty()) {
            out.error = QStringLiteral("Для провайдера Serper не указан API-ключ. Получите ключ на serper.dev и укажите его в Настройках ИИ.");
            return out;
        }
        const QJsonObject reqObj{
            {"q", query},
            {"gl", useEnglishSearch ? QStringLiteral("us") : QStringLiteral("ru")},
            {"hl", useEnglishSearch ? QStringLiteral("en") : QStringLiteral("ru")},
            {"num", maxResults}
        };
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("POST"),
            QStringLiteral("https://google.serper.dev/search"),
            {{"Content-Type", "application/json"}, {"Accept", "application/json"}, {"X-API-KEY", cfg.apiKey.trimmed()}},
            QJsonDocument(reqObj).toJson(QJsonDocument::Compact),
            cfg.ignoreSslErrors);
        if (!rep.ok) { out.error = rep.error; return out; }
        if (rep.statusCode < 200 || rep.statusCode >= 300) {
            out.error = QStringLiteral("Serper HTTP %1: %2").arg(rep.statusCode).arg(QString::fromUtf8(rep.body.left(400)));
            return out;
        }
        out.results = filterAllowed(AiWebTools::parseSerperSearchJson(rep.body, maxResults * 2, &out.answer));
        out.ok = true;
        return out;
    }

    // 2. Tavily API
    if (provider == QLatin1String("tavily")) {
        if (cfg.apiKey.trimmed().isEmpty()) {
            out.error = QStringLiteral("Для провайдера Tavily не указан API-ключ. Укажите tvly-... в Настройках ИИ.");
            return out;
        }
        QJsonObject reqObj{
            {"api_key", cfg.apiKey.trimmed()},
            {"query", query},
            {"max_results", maxResults},
            {"include_answer", true},
            {"search_depth", QStringLiteral("basic")}
        };
        if (!whitelist.isEmpty()) {
            QJsonArray inc;
            for (const QString &d : whitelist) inc.append(d);
            reqObj.insert("include_domains", inc);
        }
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("POST"),
            QStringLiteral("https://api.tavily.com/search"),
            {{"Content-Type", "application/json"}, {"Accept", "application/json"}},
            QJsonDocument(reqObj).toJson(QJsonDocument::Compact),
            cfg.ignoreSslErrors);
        if (!rep.ok) { out.error = rep.error; return out; }
        if (rep.statusCode < 200 || rep.statusCode >= 300) {
            out.error = QStringLiteral("Tavily HTTP %1: %2").arg(rep.statusCode).arg(QString::fromUtf8(rep.body.left(400)));
            return out;
        }
        const QJsonObject root = QJsonDocument::fromJson(rep.body).object();
        out.answer = root.value("answer").toString().trimmed();
        QJsonArray parsed;
        for (const QJsonValue &rv : root.value("results").toArray()) {
            const QJsonObject ro = rv.toObject();
            const QString u = ro.value("url").toString();
            const QString dom = QUrl(u).host().toLower();
            parsed.append(QJsonObject{
                {"title", ro.value("title").toString()},
                {"url", u},
                {"domain", dom},
                {"snippet", ro.value("content").toString().left(500)}
            });
        }
        out.results = filterAllowed(parsed);
        out.ok = true;
        return out;
    }

    // 3. Brave Search API
    if (provider == QLatin1String("brave")) {
        if (cfg.apiKey.trimmed().isEmpty()) {
            out.error = QStringLiteral("Для провайдера Brave Search не указан API-ключ. Укажите BSA... в Настройках ИИ.");
            return out;
        }
        QUrl u(QStringLiteral("https://api.search.brave.com/res/v1/web/search"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("q"), query);
        q.addQueryItem(QStringLiteral("count"), QString::number(maxResults));
        u.setQuery(q);
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("GET"), u.toString(QUrl::FullyEncoded),
            {{"Accept", "application/json"}, {"X-Subscription-Token", cfg.apiKey.trimmed()}},
            {}, cfg.ignoreSslErrors);
        if (!rep.ok) { out.error = rep.error; return out; }
        if (rep.statusCode < 200 || rep.statusCode >= 300) {
            out.error = QStringLiteral("Brave Search HTTP %1: %2").arg(rep.statusCode).arg(QString::fromUtf8(rep.body.left(400)));
            return out;
        }
        const QJsonObject root = QJsonDocument::fromJson(rep.body).object();
        QJsonArray parsed;
        for (const QJsonValue &rv : root.value("web").toObject().value("results").toArray()) {
            const QJsonObject ro = rv.toObject();
            const QString urlStr = ro.value("url").toString();
            const QString dom = QUrl(urlStr).host().toLower();
            parsed.append(QJsonObject{
                {"title", ro.value("title").toString()},
                {"url", urlStr},
                {"domain", dom},
                {"snippet", ro.value("description").toString()}
            });
        }
        out.results = filterAllowed(parsed);
        out.ok = true;
        return out;
    }

    // 4. Yandex Cloud Search API v2
    if (provider == QLatin1String("yandex")) {
        const QString key = cfg.apiKey.trimmed();
        const QString folderId = cfg.folderId.trimmed();
        if (key.isEmpty() || folderId.isEmpty()) {
            out.error = QStringLiteral(
                "Для Yandex Search API v2 требуются оба поля: API-ключ (или IAM-токен) и Folder ID Яндекс Облака. "
                "Заполните их в Настройках ИИ → Сеть и веб-поиск.");
            return out;
        }
        const QString endpoint = cfg.customEndpoint.trimmed().isEmpty()
            ? QStringLiteral("https://searchapi.api.cloud.yandex.net/v2/web/search")
            : cfg.customEndpoint.trimmed();
        QString authHdr;
        if (key.startsWith(QStringLiteral("Bearer "), Qt::CaseInsensitive) ||
            key.startsWith(QStringLiteral("Api-Key "), Qt::CaseInsensitive)) {
            authHdr = key;
        } else if (key.startsWith(QStringLiteral("t1."))) {
            authHdr = QStringLiteral("Bearer ") + key;
        } else {
            authHdr = QStringLiteral("Api-Key ") + key;
        }
        const QJsonObject reqObj{
            {"folderId", folderId},
            {"query", QJsonObject{
                {"searchType", useEnglishSearch ? QStringLiteral("SEARCH_TYPE_COM") : QStringLiteral("SEARCH_TYPE_RU")},
                {"queryText", query}
            }},
            {"responseFormat", QStringLiteral("FORMAT_XML")}
        };
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("POST"), endpoint,
            {{"Content-Type", "application/json"}, {"Accept", "application/json"}, {"Authorization", authHdr}},
            QJsonDocument(reqObj).toJson(QJsonDocument::Compact),
            cfg.ignoreSslErrors);
        if (!rep.ok) { out.error = rep.error; return out; }
        if (rep.statusCode < 200 || rep.statusCode >= 300) {
            out.error = QStringLiteral("Yandex Search API HTTP %1: %2").arg(rep.statusCode).arg(QString::fromUtf8(rep.body.left(400)));
            return out;
        }
        out.results = filterAllowed(AiWebTools::parseYandexSearchResponse(rep.body, maxResults * 2));
        out.ok = true;
        return out;
    }

    // 5. SearXNG (self-hosted corporate search)
    if (provider == QLatin1String("searxng")) {
        const QString searchUrl = AiWebTools::normalizeSearxngEndpoint(cfg.customEndpoint);
        if (searchUrl.isEmpty()) {
            out.error = QStringLiteral("Для провайдера SearXNG не указан URL инстанса. Укажите адрес (например, https://searxng.company.local) в Настройках ИИ.");
            return out;
        }
        QUrl u(searchUrl);
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("q"), query);
        q.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        q.addQueryItem(QStringLiteral("language"), useEnglishSearch ? QStringLiteral("en-US") : QStringLiteral("ru-RU"));
        u.setQuery(q);
        const WebHttpReply rep = httpRequestSync(
            QStringLiteral("GET"), u.toString(QUrl::FullyEncoded),
            {{"Accept", "application/json"}}, {}, cfg.ignoreSslErrors);
        if (!rep.ok) { out.error = rep.error; return out; }
        if (rep.statusCode < 200 || rep.statusCode >= 300) {
            out.error = QStringLiteral("SearXNG HTTP %1: %2").arg(rep.statusCode).arg(QString::fromUtf8(rep.body.left(400)));
            return out;
        }
        const QJsonObject root = QJsonDocument::fromJson(rep.body).object();
        QJsonArray parsed;
        for (const QJsonValue &rv : root.value("results").toArray()) {
            const QJsonObject ro = rv.toObject();
            const QString urlStr = ro.value("url").toString();
            const QString dom = QUrl(urlStr).host().toLower();
            parsed.append(QJsonObject{
                {"title", ro.value("title").toString()},
                {"url", urlStr},
                {"domain", dom},
                {"snippet", ro.value("content").toString().left(500)}
            });
        }
        out.results = filterAllowed(parsed);
        out.ok = true;
        return out;
    }

    // 6. Vendor-neutral native LLM web search (active API-key profile: Gemini / OpenAI / Anthropic / OpenRouter)
    if (provider == QLatin1String("llm_native")) {
        const AiProviderProfile llm = overrideLlmProfile ? *overrideLlmProfile : AiWebTools::activeLlmProfile();
        const QString pName = AiLlmClient::providerTypeName(llm.provider);
        const QString apiKey = llm.apiKey.trimmed();
        const bool supportedType =
            llm.provider == AiProviderType::GoogleGemini ||
            llm.provider == AiProviderType::OpenAI ||
            llm.provider == AiProviderType::AnthropicClaude ||
            llm.provider == AiProviderType::OpenRouter;
        if (!supportedType || apiKey.isEmpty()) {
            out.error = QStringLiteral(
                "Режим «Поиск через активного провайдера LLM» не поддерживается для текущего профиля «%1»%2. "
                "Он работает с API-ключами Google Gemini, OpenAI, Anthropic Claude или OpenRouter. "
                "Для CLI-подписок, Ollama и других провайдеров выберите Serper.dev, Tavily, Brave, Yandex Search API или SearXNG в Настройках ИИ.")
                .arg(llm.displayName.isEmpty() ? pName : llm.displayName,
                     apiKey.isEmpty() && supportedType ? QStringLiteral(" (пустой API-ключ)") : QString());
            return out;
        }

        const QString prompt = QStringLiteral(
            "Perform a live web search for the query below and provide a concise factual summary with authoritative sources.\n"
            "Query: %1").arg(query);

        WebHttpReply rep;
        QJsonArray parsed;
        if (llm.provider == AiProviderType::GoogleGemini) {
            out.engineUsed = QStringLiteral("llm_native:gemini");
            QString base = llm.baseUrl.trimmed();
            if (base.isEmpty()) base = QStringLiteral("https://generativelanguage.googleapis.com/v1beta");
            while (base.endsWith(QLatin1Char('/'))) base.chop(1);
            if (base.endsWith(QStringLiteral("/openai"), Qt::CaseInsensitive)) {
                base.chop(7);
                while (base.endsWith(QLatin1Char('/'))) base.chop(1);
            }
            QString model = llm.model.trimmed();
            if (model.isEmpty()) model = QStringLiteral("gemini-2.5-flash");
            if (model.startsWith(QStringLiteral("models/"), Qt::CaseInsensitive)) model.remove(0, 7);
            const QString endpoint = QStringLiteral("%1/models/%2:generateContent").arg(base, model);
            const QJsonObject body{
                {"contents", QJsonArray{QJsonObject{
                    {"parts", QJsonArray{QJsonObject{{"text", prompt}}}}
                }}},
                {"tools", QJsonArray{QJsonObject{{"google_search", QJsonObject{}}}}}
            };
            rep = httpRequestSync(
                QStringLiteral("POST"), endpoint,
                {{"Content-Type", "application/json"}, {"Accept", "application/json"}, {"x-goog-api-key", apiKey}},
                QJsonDocument(body).toJson(QJsonDocument::Compact),
                llm.ignoreSslErrors || cfg.ignoreSslErrors, 30000);
            if (rep.ok && rep.statusCode >= 200 && rep.statusCode < 300) {
                parsed = AiWebTools::parseGeminiGroundingJson(rep.body, maxResults * 2, &out.answer);
            }
        } else if (llm.provider == AiProviderType::OpenAI) {
            out.engineUsed = QStringLiteral("llm_native:openai");
            QString base = llm.baseUrl.trimmed();
            if (base.isEmpty()) base = QStringLiteral("https://api.openai.com/v1");
            while (base.endsWith(QLatin1Char('/'))) base.chop(1);
            if (base.endsWith(QStringLiteral("/chat/completions"), Qt::CaseInsensitive)) {
                base.chop(17);
                while (base.endsWith(QLatin1Char('/'))) base.chop(1);
            }
            const QString endpoint = base.endsWith(QStringLiteral("/responses"), Qt::CaseInsensitive)
                ? base
                : (base + QStringLiteral("/responses"));
            const QString model = llm.model.trimmed().isEmpty() ? QStringLiteral("gpt-4o-mini") : llm.model.trimmed();
            const QJsonObject body{
                {"model", model},
                {"tools", QJsonArray{QJsonObject{{"type", QStringLiteral("web_search")}}}},
                {"include", QJsonArray{QStringLiteral("web_search_call.action.sources")}},
                {"input", prompt}
            };
            rep = httpRequestSync(
                QStringLiteral("POST"), endpoint,
                {{"Content-Type", "application/json"}, {"Accept", "application/json"}, {"Authorization", QStringLiteral("Bearer ") + apiKey}},
                QJsonDocument(body).toJson(QJsonDocument::Compact),
                llm.ignoreSslErrors || cfg.ignoreSslErrors, 30000);
            if (rep.ok && rep.statusCode >= 200 && rep.statusCode < 300) {
                parsed = AiWebTools::parseOpenAiResponsesSearchJson(rep.body, maxResults * 2, &out.answer);
            }
        } else if (llm.provider == AiProviderType::AnthropicClaude) {
            out.engineUsed = QStringLiteral("llm_native:anthropic");
            QString base = llm.baseUrl.trimmed();
            if (base.isEmpty()) base = QStringLiteral("https://api.anthropic.com/v1");
            while (base.endsWith(QLatin1Char('/'))) base.chop(1);
            const QString endpoint = base.endsWith(QStringLiteral("/messages"), Qt::CaseInsensitive)
                ? base
                : (base + QStringLiteral("/messages"));
            const QString model = llm.model.trimmed().isEmpty() ? QStringLiteral("claude-sonnet-4-5") : llm.model.trimmed();
            const QJsonObject body{
                {"model", model},
                {"max_tokens", 2048},
                {"tools", QJsonArray{QJsonObject{
                    {"type", QStringLiteral("web_search_20250305")},
                    {"name", QStringLiteral("web_search")},
                    {"max_uses", 3}
                }}},
                {"messages", QJsonArray{QJsonObject{{"role", QStringLiteral("user")}, {"content", prompt}}}}
            };
            rep = httpRequestSync(
                QStringLiteral("POST"), endpoint,
                {{"Content-Type", "application/json"}, {"Accept", "application/json"},
                 {"x-api-key", apiKey}, {"anthropic-version", QStringLiteral("2023-06-01")}},
                QJsonDocument(body).toJson(QJsonDocument::Compact),
                llm.ignoreSslErrors || cfg.ignoreSslErrors, 30000);
            if (rep.ok && rep.statusCode >= 200 && rep.statusCode < 300) {
                parsed = AiWebTools::parseAnthropicWebSearchJson(rep.body, maxResults * 2, &out.answer);
            }
        } else if (llm.provider == AiProviderType::OpenRouter) {
            out.engineUsed = QStringLiteral("llm_native:openrouter");
            QString base = llm.baseUrl.trimmed();
            if (base.isEmpty()) base = QStringLiteral("https://openrouter.ai/api/v1");
            while (base.endsWith(QLatin1Char('/'))) base.chop(1);
            const QString endpoint = base.endsWith(QStringLiteral("/chat/completions"), Qt::CaseInsensitive)
                ? base
                : (base + QStringLiteral("/chat/completions"));
            const QString model = llm.model.trimmed().isEmpty() ? QStringLiteral("openai/gpt-4o-mini") : llm.model.trimmed();
            const QJsonObject body{
                {"model", model},
                {"plugins", QJsonArray{QJsonObject{{"id", QStringLiteral("web")}, {"max_results", maxResults}}}},
                {"messages", QJsonArray{QJsonObject{{"role", QStringLiteral("user")}, {"content", prompt}}}}
            };
            rep = httpRequestSync(
                QStringLiteral("POST"), endpoint,
                {{"Content-Type", "application/json"}, {"Accept", "application/json"}, {"Authorization", QStringLiteral("Bearer ") + apiKey}},
                QJsonDocument(body).toJson(QJsonDocument::Compact),
                llm.ignoreSslErrors || cfg.ignoreSslErrors, 30000);
            if (rep.ok && rep.statusCode >= 200 && rep.statusCode < 300) {
                parsed = AiWebTools::parseOpenRouterWebSearchJson(rep.body, maxResults * 2, &out.answer);
            }
        }

        if (!rep.ok) { out.error = rep.error; return out; }
        if (rep.statusCode < 200 || rep.statusCode >= 300) {
            out.error = QStringLiteral("%1 HTTP %2: %3")
                            .arg(out.engineUsed)
                            .arg(rep.statusCode)
                            .arg(QString::fromUtf8(rep.body.left(400)));
            return out;
        }
        out.results = filterAllowed(parsed);
        if (out.results.isEmpty() && (!whitelist.isEmpty() || out.answer.isEmpty())) {
            out.error = QStringLiteral("%1 не вернул источников, соответствующих запросу%2.")
                            .arg(out.engineUsed,
                                 whitelist.isEmpty() ? QString() : QStringLiteral(" и белому списку доменов"));
            return out;
        }
        out.ok = true;
        return out;
    }

    // 7. Default zero-key scraping chain (DuckDuckGo Lite/HTML + Bing RSS).
    //    NO silent Wikipedia fallback: only run Wikipedia when allow_wikipedia_fallback=true.
    out.engineUsed = QStringLiteral("duckduckgo_lite");
    QUrl ul(QStringLiteral("https://lite.duckduckgo.com/lite/"));
    QUrlQuery ql;
    ql.addQueryItem(QStringLiteral("q"), query);
    ql.addQueryItem(QStringLiteral("kl"), useEnglishSearch ? QStringLiteral("en-us") : QStringLiteral("ru-ru"));
    ul.setQuery(ql);

    const WebHttpReply rep = httpRequestSync(
        QStringLiteral("GET"), ul.toString(QUrl::FullyEncoded),
        {{"Accept", "text/html,application/xhtml+xml"}, {"Accept-Language", "ru-RU,ru;q=0.9,en;q=0.8"}},
        {}, cfg.ignoreSslErrors, 15000);

    QJsonArray rawResults;
    if (rep.ok && rep.statusCode == 200) {
        rawResults = AiWebTools::parseDuckDuckGoHtml(AiWebTools::decodeHtmlBytes(rep.body, rep.contentType), maxResults * 2);
    }
    int lastDdgStatus = rep.ok ? rep.statusCode : 0;

    if (rawResults.isEmpty() && rep.ok && rep.statusCode == 200 && !AiToolCancellation::isCancelled()) {
        QUrl u(QStringLiteral("https://html.duckduckgo.com/html/"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("q"), query);
        q.addQueryItem(QStringLiteral("kl"), useEnglishSearch ? QStringLiteral("en-us") : QStringLiteral("ru-ru"));
        u.setQuery(q);
        const WebHttpReply rep2 = httpRequestSync(
            QStringLiteral("GET"), u.toString(QUrl::FullyEncoded),
            {{"Accept", "text/html,application/xhtml+xml"}, {"Accept-Language", "ru-RU,ru;q=0.9,en;q=0.8"}},
            {}, cfg.ignoreSslErrors, 15000);
        if (rep2.ok && rep2.statusCode == 200) {
            rawResults = AiWebTools::parseDuckDuckGoHtml(AiWebTools::decodeHtmlBytes(rep2.body, rep2.contentType), maxResults * 2);
            if (!rawResults.isEmpty()) out.engineUsed = QStringLiteral("duckduckgo");
        } else if (rep2.ok) {
            lastDdgStatus = rep2.statusCode;
        }
    }
    out.results = filterAllowed(rawResults);

    // Secondary free web search engine: Bing RSS feed
    if (out.results.isEmpty() && !AiToolCancellation::isCancelled()) {
        auto queryBingRss = [&](const QString &bq) -> QJsonArray {
            QUrl bu(QStringLiteral("https://www.bing.com/search"));
            QUrlQuery bqq;
            bqq.addQueryItem(QStringLiteral("q"), bq);
            bqq.addQueryItem(QStringLiteral("format"), QStringLiteral("rss"));
            bqq.addQueryItem(QStringLiteral("setlang"), useEnglishSearch ? QStringLiteral("en") : QStringLiteral("ru"));
            bqq.addQueryItem(QStringLiteral("mkt"), useEnglishSearch ? QStringLiteral("en-US") : QStringLiteral("ru-RU"));
            bu.setQuery(bqq);
            const WebHttpReply brep = httpRequestSync(
                QStringLiteral("GET"), bu.toString(QUrl::FullyEncoded),
                {{"Accept", "application/rss+xml, application/xml, text/xml"}, {"Accept-Language", "ru-RU,ru;q=0.9,en;q=0.8"}},
                {}, cfg.ignoreSslErrors, 15000);
            if (brep.ok && brep.statusCode == 200) {
                return AiWebTools::parseBingRssXml(brep.body, maxResults * 2);
            }
            return {};
        };

        QJsonArray bingRaw = queryBingRss(query);
        if (bingRaw.isEmpty() && query != rawQuery.trimmed() && !AiToolCancellation::isCancelled()) {
            bingRaw = queryBingRss(rawQuery.trimmed());
        }
        QJsonArray siteFiltered;
        for (const QJsonValue &rv : bingRaw) {
            const QJsonObject ro = rv.toObject();
            const QString dom = ro.value("domain").toString().toLower();
            if (!site.isEmpty() && dom != site && !dom.endsWith(QLatin1Char('.') + site)) continue;
            siteFiltered.append(ro);
        }
        out.results = filterAllowed(siteFiltered);
        if (out.results.isEmpty() && !site.isEmpty() && !bingRaw.isEmpty()) {
            out.results = filterAllowed(bingRaw);
            if (!out.results.isEmpty()) {
                out.fallbackNote = QStringLiteral(
                    "По точному фильтру site:%1 поисковик не выдал страниц; показаны релевантные результаты из открытого веба (Bing).").arg(site);
            }
        }
        if (!out.results.isEmpty()) {
            out.engineUsed = QStringLiteral("bing_rss");
        }
    }

    // Explicit-only Wikipedia fallback (never triggered silently!)
    if (out.results.isEmpty() && allowWikiFallback && site.isEmpty() && !AiToolCancellation::isCancelled()) {
        const QStringList langs = (useEnglishSearch || !queryHasCyrillic(rawQuery))
            ? QStringList{QStringLiteral("en"), QStringLiteral("ru")}
            : QStringList{QStringLiteral("ru"), QStringLiteral("en")};
        QStringList usedLangs;
        for (const QString &lang : langs) {
            if (out.results.size() >= maxResults || AiToolCancellation::isCancelled()) break;
            const QString wikiHost = QStringLiteral("%1.wikipedia.org").arg(lang);
            if (!domainMatchesWhitelist(wikiHost, whitelist)) continue;
            QUrl wu(QStringLiteral("https://%1/w/api.php").arg(wikiHost));
            QUrlQuery wq;
            wq.addQueryItem(QStringLiteral("action"), QStringLiteral("query"));
            wq.addQueryItem(QStringLiteral("list"), QStringLiteral("search"));
            wq.addQueryItem(QStringLiteral("srsearch"), rawQuery.trimmed());
            wq.addQueryItem(QStringLiteral("srlimit"), QString::number(maxResults));
            wq.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
            wu.setQuery(wq);
            const WebHttpReply wrep = httpRequestSync(
                QStringLiteral("GET"), wu.toString(QUrl::FullyEncoded),
                {{"Accept", "application/json"}}, {}, cfg.ignoreSslErrors, 15000);
            if (wrep.ok && wrep.statusCode == 200) {
                const QJsonArray wres = AiWebTools::parseWikipediaSearchJson(wrep.body, lang, maxResults - out.results.size());
                if (!wres.isEmpty()) {
                    usedLangs << (QStringLiteral("wikipedia_") + lang);
                    for (const QJsonValue &wv : wres) out.results.append(wv);
                }
            }
        }
        if (!usedLangs.isEmpty()) {
            out.engineUsed = usedLangs.join(QStringLiteral("+"));
            out.fallbackNote = QStringLiteral(
                "Бесплатный поиск (DuckDuckGo HTTP %1 / Bing RSS) не вернул результатов; выполнен явно запрошенный резервный поиск по Wikipedia (%2).")
                .arg(lastDdgStatus)
                .arg(out.engineUsed);
            out.ok = true;
            return out;
        }
    }

    if (out.results.isEmpty()) {
        if (!rep.ok) {
            out.error = rep.error;
            return out;
        }
        const QString statusInfo = (lastDdgStatus > 0)
            ? QStringLiteral("DuckDuckGo вернул HTTP %1 (вероятно, антибот-проверка)").arg(lastDdgStatus)
            : QStringLiteral("DuckDuckGo не вернул результатов");
        out.error = QStringLiteral(
            "%1, и Bing RSS не дал результатов. Подмена выдачи статьями Wikipedia отключена. "
            "Для стабильного поиска настройте Serper.dev (Google), Tavily, Brave, Yandex Search API v2, SearXNG "
            "или режим «Поиск через активного провайдера LLM» в Настройках ИИ → Сеть и веб-поиск, "
            "либо откройте известную страницу напрямую через fetch_web_page.")
            .arg(statusInfo);
        return out;
    }

    out.ok = true;
    return out;
}

} // namespace

QJsonObject AiWebTools::webSearch(const QJsonObject &args)
{
    // A known address is opened, not searched for.
    if (!args.value(QStringLiteral("url")).toString().trimmed().isEmpty() &&
        args.value(QStringLiteral("query")).toString().trimmed().isEmpty() &&
        args.value(QStringLiteral("queries")).toArray().isEmpty()) {
        return fetchWebPage(args);
    }
    return webSearchWithConfig(args, config(), nullptr);
}

QJsonObject AiWebTools::testWebSearch(const AiWebSearchConfig &overrideCfg,
                                      const QString &query,
                                      const AiProviderProfile *overrideLlmProfile)
{
    QJsonObject args{
        {QStringLiteral("query"), query.trimmed().isEmpty() ? QStringLiteral("ГОСТ Р 21.101-2020") : query.trimmed()},
        {QStringLiteral("max_results"), 5}
    };
    return webSearchWithConfig(args, overrideCfg, overrideLlmProfile);
}

QJsonObject AiWebTools::webSearchWithConfig(const QJsonObject &args,
                                            const AiWebSearchConfig &cfg,
                                            const AiProviderProfile *overrideLlmProfile)
{
    const QString searchType = args.value("search_type").toString().trimmed().toLower();
    if (searchType == QLatin1String("images") || searchType == QLatin1String("image")) {
        return searchImages(args);
    }

    const QString probeUrl = (cfg.provider.compare(QLatin1String("searxng"), Qt::CaseInsensitive) == 0 &&
                              !cfg.customEndpoint.trimmed().isEmpty())
        ? cfg.customEndpoint.trimmed()
        : QStringLiteral("https://duckduckgo.com");
    const AiOutboundCheckResult profChk = AiPrivacyShield::validateOutboundWebRequest(
        probeUrl, QStringLiteral("web_search"));
    if (!profChk.allowed) {
        return makeError(profChk.blockReason);
    }
    if (!cfg.enabled) {
        return makeError(QStringLiteral(
            "Веб-поиск отключён в Настройках ИИ (режим закрытого контура). "
            "Чтобы разрешить поиск в интернете, включите «Веб-поиск и Интернет» в окне Настроек ИИ-инженера."));
    }

    const QJsonObject dlpBlock = enforceWebToolDlpGuard(QStringLiteral("web_search"), args, cfg, false);
    if (!dlpBlock.isEmpty()) {
        return dlpBlock;
    }

    // Collect single `query` and/or batch `queries[]` (capped at 5 unique queries)
    QStringList queries;
    auto addUniqueQuery = [&](const QString &q) {
        const QString clean = q.trimmed();
        if (!clean.isEmpty() && !queries.contains(clean)) {
            queries.append(clean);
        }
    };
    if (args.value(QStringLiteral("queries")).isArray()) {
        for (const QJsonValue &qv : args.value(QStringLiteral("queries")).toArray()) {
            addUniqueQuery(qv.toString());
        }
    }
    addUniqueQuery(args.value(QStringLiteral("query")).toString());
    if (queries.isEmpty()) {
        return makeError(QStringLiteral("Параметр query или queries (массив 1–5 поисковых запросов) обязателен."));
    }
    bool queriesTruncated = false;
    if (queries.size() > 5) {
        queries = queries.mid(0, 5);
        queriesTruncated = true;
    }

    const QString site = args.value("site").toString().trimmed().toLower();
    const QString reqLangRaw = args.value("language").toString(cfg.searchLanguage).trimmed().toLower();
    const bool useEnglishSearch = reqLangRaw == QLatin1String("en") || reqLangRaw.startsWith(QLatin1String("en-"));
    const int maxResults = qBound(1, args.value("max_results").toInt(8), 15);
    const bool allowWikiFallback = args.value(QStringLiteral("allow_wikipedia_fallback")).toBool(false);
    const QStringList whitelist = parseDomainList(cfg.allowedDomains);

    if (queries.size() == 1) {
        const SingleWebQueryOutcome single = executeSingleWebQuery(
            queries.first(), site, useEnglishSearch, maxResults, allowWikiFallback, whitelist, cfg, overrideLlmProfile);
        if (!single.ok) {
            return makeError(single.error);
        }
        QJsonObject out{
            {"query", single.effectiveQuery},
            {"provider", single.engineUsed},
            {"results_count", single.results.size()},
            {"count", single.results.size()},
            {"results", single.results}
        };
        if (!single.answer.isEmpty()) out.insert("answer", single.answer);
        if (!single.fallbackNote.isEmpty()) out.insert("fallback_note", single.fallbackNote);
        if (!whitelist.isEmpty()) out.insert("domain_whitelist_active", true);
        if (queriesTruncated) out.insert("queries_truncated", true);
        return makeOk(out);
    }

    // Parallel batch execution for 2..5 queries with inherited cancellation flag
    std::atomic_bool *cancelFlag = AiToolCancellation::currentFlag();
    const int n = queries.size();
    QVector<SingleWebQueryOutcome> outcomes(n);
    std::vector<std::unique_ptr<QThread>> threads;
    threads.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const QString qItem = queries.at(i);
        auto *slot = &outcomes[i];
        std::unique_ptr<QThread> th(QThread::create([=]() {
            AiToolCancelScope scope(cancelFlag);
            if (AiToolCancellation::isCancelled()) {
                slot->ok = false;
                slot->error = QStringLiteral("Веб-поиск отменён пользователем.");
                return;
            }
            *slot = executeSingleWebQuery(
                qItem, site, useEnglishSearch, maxResults, allowWikiFallback, whitelist, cfg, overrideLlmProfile);
        }));
        th->start();
        threads.push_back(std::move(th));
    }
    for (auto &th : threads) {
        th->wait();
    }

    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Веб-поиск отменён пользователем."));
    }

    QList<QJsonArray> perQueryResults;
    QJsonArray perQueryCounts;
    QJsonArray partialErrors;
    QStringList enginesUsed;
    QStringList answers;
    QStringList fallbackNotes;
    QString firstError;
    int succeededCount = 0;

    for (int i = 0; i < n; ++i) {
        const SingleWebQueryOutcome &oc = outcomes[i];
        if (!oc.ok) {
            if (firstError.isEmpty()) firstError = oc.error;
            partialErrors.append(QJsonObject{
                {"query", queries.at(i)},
                {"error", oc.error}
            });
            perQueryCounts.append(0);
            continue;
        }
        ++succeededCount;
        perQueryResults.append(oc.results);
        perQueryCounts.append(oc.results.size());
        if (!oc.engineUsed.isEmpty() && !enginesUsed.contains(oc.engineUsed)) enginesUsed.append(oc.engineUsed);
        if (!oc.answer.isEmpty()) {
            answers.append(QStringLiteral("### %1\n%2").arg(queries.at(i), oc.answer));
        }
        if (!oc.fallbackNote.isEmpty() && !fallbackNotes.contains(oc.fallbackNote)) {
            fallbackNotes.append(oc.fallbackNote);
        }
    }

    if (succeededCount == 0) {
        return makeError(firstError.isEmpty() ? QStringLiteral("Ни один из поисковых запросов не вернул результатов.") : firstError);
    }

    bool truncated = false;
    const QJsonArray merged = mergeBatchSearchResults(perQueryResults, maxResults, &truncated);
    QJsonArray qArr;
    for (const QString &q : queries) qArr.append(q);

    QJsonObject out{
        {"query", queries.join(QStringLiteral(" | "))},
        {"queries", qArr},
        {"per_query_counts", perQueryCounts},
        {"provider", enginesUsed.isEmpty() ? cfg.provider : enginesUsed.join(QStringLiteral("+"))},
        {"results_count", merged.size()},
        {"count", merged.size()},
        {"truncated", truncated},
        {"results", merged}
    };
    if (!answers.isEmpty()) out.insert("answer", answers.join(QStringLiteral("\n\n")));
    if (!fallbackNotes.isEmpty()) out.insert("fallback_note", fallbackNotes.join(QStringLiteral(" ")));
    if (!partialErrors.isEmpty()) out.insert("partial_errors", partialErrors);
    if (!whitelist.isEmpty()) out.insert("domain_whitelist_active", true);
    if (queriesTruncated) out.insert("queries_truncated", true);
    return makeOk(out);
}

QJsonObject AiWebTools::fetchWebPage(const QJsonObject &args)
{
    const QString rawUrl = args.value("url").toString().trimmed();
    const AiOutboundCheckResult profChk = AiPrivacyShield::validateOutboundWebRequest(
        rawUrl, QStringLiteral("fetch_web_page"));
    if (!profChk.allowed) {
        return makeError(profChk.blockReason);
    }

    const AiWebSearchConfig cfg = config();
    if (!cfg.enabled) {
        return makeError(QStringLiteral(
            "Чтение веб-страниц отключено в Настройках ИИ (режим закрытого контура)."));
    }

    const QJsonObject dlpBlock = enforceWebToolDlpGuard(QStringLiteral("fetch_web_page"), args, cfg, true);
    if (!dlpBlock.isEmpty()) {
        return dlpBlock;
    }

    QString valErr;
    if (!validatePublicUrl(rawUrl, cfg, &valErr, true)) {
        return makeError(valErr);
    }

    const int offsetChars = qMax(0, args.value("offset_chars").toInt(0));
    const int maxChars = qBound(1000, args.value("max_chars").toInt(18000), 40000);
    const bool allowImage = args.value("allow_image").toBool(true);
    const bool allowDocuments = args.value("allow_documents").toBool(true);
    const bool stripBoilerplate = args.value("strip_boilerplate").toBool(true);

    const QString pathLow = QUrl(rawUrl).path().toLower();
    const bool looksLikeDocument = pathLow.endsWith(QStringLiteral(".pdf")) ||
                                   pathLow.endsWith(QStringLiteral(".docx")) ||
                                   pathLow.endsWith(QStringLiteral(".xlsx")) ||
                                   pathLow.endsWith(QStringLiteral(".doc")) ||
                                   pathLow.endsWith(QStringLiteral(".xls")) ||
                                   pathLow.endsWith(QStringLiteral(".rtf"));
    const qint64 maxBytes = (allowDocuments && looksLikeDocument)
        ? (15 * 1024 * 1024)
        : (allowDocuments ? (12 * 1024 * 1024) : (allowImage ? (6 * 1024 * 1024) : (2 * 1024 * 1024)));

    const WebHttpReply rep = httpRequestSync(
        QStringLiteral("GET"),
        rawUrl,
        {{"Accept", "text/html,application/xhtml+xml,text/plain,application/json,application/pdf,application/vnd.openxmlformats-officedocument.wordprocessingml.document,application/vnd.openxmlformats-officedocument.spreadsheetml.sheet,image/png,image/jpeg,image/webp;q=0.9,*/*;q=0.5"},
         {"Accept-Language", "ru-RU,ru;q=0.9,en;q=0.8"}},
        {},
        cfg.ignoreSslErrors,
        30000,
        maxBytes,
        QString(),
        &cfg);

    if (!rep.ok) return makeError(rep.error);
    if (rep.statusCode < 200 || rep.statusCode >= 400) {
        return makeError(QStringLiteral("Сервер вернул HTTP %1 для %2").arg(rep.statusCode).arg(rawUrl));
    }

    const QString ctLow = rep.contentType.toLower();
    if (ctLow.contains(QStringLiteral("image/"))) {
        if (!allowImage) {
            return makeError(QStringLiteral("URL указывает на изображение (%1), загрузка изображений отключена параметром allow_image=false.").arg(rep.contentType));
        }
        QString localPath;
        QSize origSz;
        QJsonObject visObj;
        QString imgErr;
        const QString lbl = QUrl(rawUrl).fileName().isEmpty() ? rawUrl.left(64) : QUrl(rawUrl).fileName();
        if (!saveWebImageAndMakeVision(rep.body, rep.contentType, lbl, &localPath, &origSz, &visObj, &imgErr)) {
            return makeError(imgErr);
        }
        QJsonObject out{
            {"url", rawUrl},
            {"is_image", true},
            {"content_type", rep.contentType},
            {"width", origSz.width()},
            {"height", origSz.height()},
            {"local_path", localPath},
            {"downloaded_images", QJsonArray{QJsonObject{{"path", localPath}, {"label", lbl}}}}
        };
        if (!visObj.isEmpty()) {
            out.insert("_vision_images", QJsonArray{visObj});
        }
        return makeOk(out);
    }

    // Supported downloadable document formats (PDF / DOCX / XLSX / DOC / XLS / RTF)
    const QString detectedDocExt = detectWebDocExtension(rep.body, rep.contentType, rawUrl);
    if (!detectedDocExt.isEmpty()) {
        if (!allowDocuments) {
            return makeError(QStringLiteral("URL указывает на документ (%1), загрузка документов отключена параметром allow_documents=false.").arg(detectedDocExt.toUpper()));
        }
        return parseWebDocumentBytes(rep.body, rep.contentType, rawUrl, offsetChars, maxChars);
    }

    if (ctLow.contains(QStringLiteral("application/octet-stream")) ||
        ctLow.contains(QStringLiteral("application/zip")) ||
        ctLow.contains(QStringLiteral("application/x-rar")) ||
        ctLow.contains(QStringLiteral("application/x-7z"))) {
        return makeError(QStringLiteral("URL указывает на бинарный архив/файл (%1), чтение которого не поддерживается.").arg(rep.contentType));
    }

    const QString decoded = decodeHtmlBytes(rep.body, rep.contentType);
    QString title;
    QString text;
    QJsonArray links;
    bool isHtml = false;
    if (ctLow.contains(QStringLiteral("text/plain")) ||
        ctLow.contains(QStringLiteral("application/json")) ||
        ctLow.contains(QStringLiteral("text/csv")) ||
        ctLow.contains(QStringLiteral("application/xml")) ||
        ctLow.contains(QStringLiteral("text/xml"))) {
        text = decoded;
    } else {
        isHtml = true;
        text = htmlToReadableText(decoded, &title, QUrl(rawUrl), &links, stripBoilerplate);
    }

    const QString slice = text.mid(offsetChars, maxChars);
    const bool truncated = (offsetChars + slice.size()) < text.size();

    QJsonObject out{
        {"url", rawUrl},
        {"title", title},
        {"status_code", rep.statusCode},
        {"content_type", rep.contentType},
        {"offset_chars", offsetChars},
        {"returned_chars", slice.size()},
        {"total_chars", text.size()},
        {"truncated", truncated},
        {"text", slice}
    };
    if (!links.isEmpty()) {
        out.insert("links", links);
    }
    if (isHtml && text.size() < 250 && rep.body.size() > 5000) {
        const QString lowDecoded = decoded.toLower();
        if (lowDecoded.contains(QStringLiteral("__next_data__")) ||
            lowDecoded.contains(QStringLiteral("id=\"root\"")) ||
            lowDecoded.contains(QStringLiteral("id=\"app\"")) ||
            lowDecoded.contains(QStringLiteral("enable javascript")) ||
            lowDecoded.contains(QStringLiteral("включите javascript"))) {
            out.insert("spa_detected", true);
            out.insert("warning", QStringLiteral(
                "Страница, вероятно, рендерится через JavaScript (SPA) или защищена JS-проверкой, поэтому статический HTTP-запрос вернул минимум текста. "
                "Попробуйте перейти по извлечённым ссылкам/PDF или выбрать другой источник из web_search."));
        }
    }
    if (truncated) out.insert("next_offset", offsetChars + slice.size());
    return makeOk(out);
}
