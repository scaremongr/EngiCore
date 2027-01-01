#include "AiPrivacyShield.h"
#include "AiFileBoundaryPolicy.h"
#include "AiHostBridge.h"
#include "AiToolAccessPolicy.h"
#include "security/AiSecurityAuditCenter.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <atomic>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>
#endif

namespace {

const QString kDpapiPrefix = QStringLiteral("dpapi:v1:");

QByteArray activeDpapiEntropy()
{
    const QByteArray ent = AiHostRegistry::host()->appIdentity().dpapiEntropy;
    return ent.isEmpty() ? QByteArrayLiteral("AiCore.Secrets.v1") : ent;
}

QMutex gPrivacyCfgMutex;
AiPrivacyConfig gPrivacyCfg;
bool gPrivacyCfgLoaded = false;

QMutex gRuntimeProfileMutex;
bool gRuntimeProfileExplicit = false;
AiRuntimeProfile gRuntimeProfile = AiRuntimeProfile::Standard;

QMutex gOutboundCountersMutex;
AiOutboundCounters gOutboundCounters;

AiRuntimeProfile detectRuntimeProfileFromEnvironment()
{
    const QString env = qEnvironmentVariable("AICORE_LOCAL_PILOT").trimmed().toLower();
    if (env == QLatin1String("1") || env == QLatin1String("true") || env == QLatin1String("yes")) {
        return AiRuntimeProfile::LocalPilot;
    }
    return AiRuntimeProfile::Standard;
}

QMutex gAuditLogMutex;

// =========================================================================
// Text normalization, placeholder canonicalization & generic word filters
// =========================================================================

QString normalizeForSearch(const QString &s)
{
    QString out;
    out.resize(s.size());
    for (int i = 0; i < s.size(); ++i) {
        QChar c = s.at(i).toLower();
        if (c == QChar(0x0451)) { // 'ё' -> 'е'
            c = QChar(0x0435);
        }
        out[i] = c;
    }
    return out;
}

inline quint64 prefixKey3(const QString &norm, int pos)
{
    return (static_cast<quint64>(norm.at(pos).unicode()) << 32) |
           (static_cast<quint64>(norm.at(pos + 1).unicode()) << 16) |
           static_cast<quint64>(norm.at(pos + 2).unicode());
}

inline bool isWordChar(QChar ch)
{
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

QString canonicalizePlaceholderTag(const QString &rawTag)
{
    static const QSet<QString> kCanonicalTags = {
        QStringLiteral("КОНФИД"),
        QStringLiteral("ОРГ"),
        QStringLiteral("ИНН"),
        QStringLiteral("КПП"),
        QStringLiteral("ОГРН"),
        QStringLiteral("СЧЕТ"),
        QStringLiteral("БИК"),
        QStringLiteral("СНИЛС"),
        QStringLiteral("EMAIL"),
        QStringLiteral("ТЕЛ"),
        QStringLiteral("ФИО"),
        QStringLiteral("ЛОГИН"),
        QStringLiteral("ПРОЕКТ"),
        QStringLiteral("ДОГОВОР"),
        QStringLiteral("АДРЕС"),
        QStringLiteral("КАДАСТР"),
        QStringLiteral("ПУТЬ"),
        QStringLiteral("ПАСПОРТ"),
        QStringLiteral("КАРТА"),
        QStringLiteral("ОКПО"),
        QStringLiteral("URL")
    };

    static const QHash<QString, QString> kAliasMap = {
        {QStringLiteral("ORG"), QStringLiteral("ОРГ")},
        {QStringLiteral("ORGANIZATION"), QStringLiteral("ОРГ")},
        {QStringLiteral("COMPANY"), QStringLiteral("ОРГ")},
        {QStringLiteral("INN"), QStringLiteral("ИНН")},
        {QStringLiteral("KPP"), QStringLiteral("КПП")},
        {QStringLiteral("OGRN"), QStringLiteral("ОГРН")},
        {QStringLiteral("OGRNIP"), QStringLiteral("ОГРН")},
        {QStringLiteral("BIK"), QStringLiteral("БИК")},
        {QStringLiteral("BIC"), QStringLiteral("БИК")},
        {QStringLiteral("SNILS"), QStringLiteral("СНИЛС")},
        {QStringLiteral("ACCOUNT"), QStringLiteral("СЧЕТ")},
        {QStringLiteral("SCHET"), QStringLiteral("СЧЕТ")},
        {QStringLiteral("BANK"), QStringLiteral("СЧЕТ")},
        {QStringLiteral("TEL"), QStringLiteral("ТЕЛ")},
        {QStringLiteral("PHONE"), QStringLiteral("ТЕЛ")},
        {QStringLiteral("CONFID"), QStringLiteral("КОНФИД")},
        {QStringLiteral("CONF"), QStringLiteral("КОНФИД")},
        {QStringLiteral("SECRET"), QStringLiteral("КОНФИД")},
        {QStringLiteral("TERM"), QStringLiteral("КОНФИД")},
        {QStringLiteral("REDACTED"), QStringLiteral("КОНФИД")},
        {QStringLiteral("MAIL"), QStringLiteral("EMAIL")},
        {QStringLiteral("FIO"), QStringLiteral("ФИО")},
        {QStringLiteral("PERSON"), QStringLiteral("ФИО")},
        {QStringLiteral("NAME"), QStringLiteral("ФИО")},
        {QStringLiteral("LOGIN"), QStringLiteral("ЛОГИН")},
        {QStringLiteral("USER"), QStringLiteral("ЛОГИН")},
        {QStringLiteral("PROJECT"), QStringLiteral("ПРОЕКТ")},
        {QStringLiteral("PROJ"), QStringLiteral("ПРОЕКТ")},
        {QStringLiteral("OBJECT"), QStringLiteral("ПРОЕКТ")},
        {QStringLiteral("CONTRACT"), QStringLiteral("ДОГОВОР")},
        {QStringLiteral("ADDR"), QStringLiteral("АДРЕС")},
        {QStringLiteral("ADDRESS"), QStringLiteral("АДРЕС")},
        {QStringLiteral("CAD"), QStringLiteral("КАДАСТР")},
        {QStringLiteral("CADASTRAL"), QStringLiteral("КАДАСТР")},
        {QStringLiteral("PATH"), QStringLiteral("ПУТЬ")},
        {QStringLiteral("FILE"), QStringLiteral("ПУТЬ")},
        {QStringLiteral("PASSPORT"), QStringLiteral("ПАСПОРТ")},
        {QStringLiteral("CARD"), QStringLiteral("КАРТА")},
        {QStringLiteral("OKPO"), QStringLiteral("ОКПО")},
        {QStringLiteral("LINK"), QStringLiteral("URL")}
    };

    const QString up = rawTag.trimmed().toUpper();
    if (kCanonicalTags.contains(up)) {
        return up;
    }
    auto ait = kAliasMap.constFind(up);
    if (ait != kAliasMap.constEnd()) {
        return ait.value();
    }

    // Map common Latin lookalike homoglyphs that foreign LLMs substitute into Cyrillic tags
    QString cyr;
    cyr.reserve(up.size());
    for (const QChar &ch : up) {
        switch (ch.unicode()) {
        case 'A': cyr.append(QChar(0x0410)); break; // А
        case 'B': cyr.append(QChar(0x0412)); break; // В
        case 'C': cyr.append(QChar(0x0421)); break; // С
        case 'E': cyr.append(QChar(0x0415)); break; // Е
        case 'H': cyr.append(QChar(0x041D)); break; // Н
        case 'K': cyr.append(QChar(0x041A)); break; // К
        case 'M': cyr.append(QChar(0x041C)); break; // М
        case 'O': cyr.append(QChar(0x041E)); break; // О
        case 'P': cyr.append(QChar(0x0420)); break; // Р
        case 'T': cyr.append(QChar(0x0422)); break; // Т
        case 'X': cyr.append(QChar(0x0425)); break; // Х
        case 'Y': cyr.append(QChar(0x0423)); break; // У
        case 'G': cyr.append(QChar(0x0413)); break; // Г (OPG -> ОРГ)
        case 0x0401: cyr.append(QChar(0x0415)); break; // Ё -> Е
        default: cyr.append(ch); break;
        }
    }
    if (kCanonicalTags.contains(cyr)) {
        return cyr;
    }
    return QString();
}

const QRegularExpression &placeholderTokenRegex()
{
    static const QRegularExpression kRe(
        QStringLiteral(R"(\[([A-Za-zА-Яа-яЁё]{2,18})[_\-\s](\d{1,5})\])"),
        QRegularExpression::UseUnicodePropertiesOption);
    return kRe;
}

int weightedDigitSum(const QString &digits, std::initializer_list<int> weights)
{
    int sum = 0, i = 0;
    for (int w : weights) sum += w * digits.at(i++).digitValue();
    return sum;
}

/// Published check digits: they tell an identifier without a label from an ordinary number.
bool isValidInn(const QString &d)
{
    if (d.size() == 10) {
        return weightedDigitSum(d, {2, 4, 10, 3, 5, 9, 4, 6, 8}) % 11 % 10 == d.at(9).digitValue();
    }
    return d.size() == 12 &&
           weightedDigitSum(d, {7, 2, 4, 10, 3, 5, 9, 4, 6, 8}) % 11 % 10 == d.at(10).digitValue() &&
           weightedDigitSum(d, {3, 7, 2, 4, 10, 3, 5, 9, 4, 6, 8}) % 11 % 10 == d.at(11).digitValue();
}

bool isValidOgrn(const QString &d)
{
    if (d.size() != 13 && d.size() != 15) return false;
    if (d.size() == 13 ? !QStringLiteral("15").contains(d.at(0)) : d.at(0) != QLatin1Char('3')) return false;
    const int year = d.mid(1, 2).toInt(), region = d.mid(3, 2).toInt();
    if (year > QDate::currentDate().year() % 100 || region < 1) return false;
    return d.left(d.size() - 1).toLongLong() % (d.size() - 2) % 10 == d.back().digitValue();
}

bool isValidSnils(const QString &d)
{
    if (d.size() != 11 || d.left(9).toInt() <= 1001998) return false;
    return weightedDigitSum(d, {9, 8, 7, 6, 5, 4, 3, 2, 1}) % 101 % 100 == d.right(2).toInt();
}

bool isValidCardNumber(const QString &d)
{
    int sum = 0;
    for (int i = 0; i < d.size(); ++i) {
        int v = d.at(d.size() - 1 - i).digitValue();
        if (i % 2 == 1 && (v *= 2) > 9) v -= 9;
        sum += v;
    }
    return d.size() == 16 && sum % 10 == 0;
}

QString digitsOf(const QString &s)
{
    QString out;
    for (const QChar &c : s) {
        if (c.isDigit()) out.append(c);
    }
    return out;
}

bool isGenericStopword(const QString &normLower)
{
    static const QSet<QString> kGeneric = {
        QStringLiteral("проект"), QStringLiteral("проекта"), QStringLiteral("проекты"),
        QStringLiteral("объект"), QStringLiteral("объекта"), QStringLiteral("объекты"),
        QStringLiteral("заказчик"), QStringLiteral("подрядчик"), QStringLiteral("исполнитель"),
        QStringLiteral("организация"), QStringLiteral("компания"), QStringLiteral("институт"),
        QStringLiteral("группа"), QStringLiteral("центр"), QStringLiteral("управление"),
        QStringLiteral("департамент"), QStringLiteral("отдел"), QStringLiteral("служба"),
        QStringLiteral("инженер"), QStringLiteral("директор"), QStringLiteral("руководитель"),
        QStringLiteral("начальник"), QStringLiteral("документ"), QStringLiteral("документация"),
        QStringLiteral("договор"), QStringLiteral("контракт"), QStringLiteral("письмо"),
        QStringLiteral("раздел"), QStringLiteral("подраздел"), QStringLiteral("лист"),
        QStringLiteral("чертеж"), QStringLiteral("схема"), QStringLiteral("план"),
        QStringLiteral("файл"), QStringLiteral("система"), QStringLiteral("работа"),
        QStringLiteral("работы"), QStringLiteral("строительство"), QStringLiteral("реконструкция"),
        QStringLiteral("здание"), QStringLiteral("сооружение"), QStringLiteral("помещение"),
        QStringLiteral("основной"), QStringLiteral("главный"), QStringLiteral("общий"),
        QStringLiteral("новый"), QStringLiteral("старый"), QStringLiteral("текущий"),
        QStringLiteral("база"), QStringLiteral("база проектов"), QStringLiteral("состав проекта"),
        QStringLiteral("база шаблонов"), QStringLiteral("шаблон"), QStringLiteral("шаблоны"),
        QStringLiteral("режим плана"), QStringLiteral("корреспонденция"), QStringLiteral("согласование"),
        QStringLiteral("экспертиза"), QStringLiteral("замечания"), QStringLiteral("приложение"),
        QStringLiteral("таблица"), QStringLiteral("спецификация"), QStringLiteral("ведомость"),
        QStringLiteral("пояснительная записка"), QStringLiteral("титульный лист"),
        QStringLiteral("ии-инженер"), QStringLiteral("vproject"), QStringLiteral("autocad"),
        QStringLiteral("revit"), QStringLiteral("excel"), QStringLiteral("word"),
        QStringLiteral("admin"), QStringLiteral("administrator"), QStringLiteral("user"),
        QStringLiteral("users"), QStringLiteral("test"), QStringLiteral("root"),
        QStringLiteral("system"), QStringLiteral("guest"), QStringLiteral("default"),
        QStringLiteral("info"), QStringLiteral("mail"), QStringLiteral("email"),
        QStringLiteral("null"), QStringLiteral("true"), QStringLiteral("false"),
        QStringLiteral("none"), QStringLiteral("auto"), QStringLiteral("open"),
        QStringLiteral("close"), QStringLiteral("select"), QStringLiteral("from"),
        QStringLiteral("where"), QStringLiteral("order"), QStringLiteral("limit"),
        QStringLiteral("status"), QStringLiteral("result"), QStringLiteral("error"),
        QStringLiteral("project"), QStringLiteral("plot"), QStringLiteral("task"),
        QStringLiteral("name"), QStringLiteral("code"), QStringLiteral("stage"),
        QStringLiteral("type"), QStringLiteral("mode"), QStringLiteral("data"),
        QStringLiteral("text"), QStringLiteral("note"), QStringLiteral("notes")
    };
    return kGeneric.contains(normLower);
}

bool isNonSurnameToken(const QString &word)
{
    static const QSet<QString> kNonSurnames = {
        QStringLiteral("гост"), QStringLiteral("снип"), QStringLiteral("санпин"),
        QStringLiteral("пуэ"), QStringLiteral("мгэ"), QStringLiteral("ггэ"),
        QStringLiteral("иул"), QStringLiteral("цим"), QStringLiteral("тим"),
        QStringLiteral("осп"), QStringLiteral("нпб"), QStringLiteral("фз"),
        QStringLiteral("ооо"), QStringLiteral("пао"), QStringLiteral("оао"),
        QStringLiteral("зао"), QStringLiteral("гку"), QStringLiteral("гбу"),
        QStringLiteral("гау"), QStringLiteral("фау"), QStringLiteral("фгбу"),
        QStringLiteral("фгуп"), QStringLiteral("муп"), QStringLiteral("гуп"),
        QStringLiteral("лист"), QStringLiteral("листа"), QStringLiteral("том"),
        QStringLiteral("раздел"), QStringLiteral("этаж"), QStringLiteral("узел"),
        QStringLiteral("ось"), QStringLiteral("схема"), QStringLiteral("план"),
        QStringLiteral("рис"), QStringLiteral("табл"), QStringLiteral("приложение"),
        QStringLiteral("проект"), QStringLiteral("проекта"), QStringLiteral("объект"),
        QStringLiteral("объекта"), QStringLiteral("договор"), QStringLiteral("договора"),
        QStringLiteral("письмо"), QStringLiteral("приказ"), QStringLiteral("постановление"),
        QStringLiteral("федеральный"), QStringLiteral("закон"), QStringLiteral("кодекс"),
        QStringLiteral("статья"), QStringLiteral("пункт"), QStringLiteral("разработка"),
        QStringLiteral("организация"), QStringLiteral("организации"), QStringLiteral("заказчик"),
        QStringLiteral("заказчика"), QStringLiteral("подрядчик"), QStringLiteral("подрядчика"),
        QStringLiteral("инженер"), QStringLiteral("инженера"), QStringLiteral("работ"),
        QStringLiteral("строительства"), QStringLiteral("документации"), QStringLiteral("отдела"),
        QStringLiteral("группы"), QStringLiteral("москва"), QStringLiteral("россия"),
        QStringLiteral("россии"), QStringLiteral("москвы"), QStringLiteral("область"),
        QStringLiteral("улица"), QStringLiteral("проспект"), QStringLiteral("переулок"),
        QStringLiteral("бульвар"), QStringLiteral("площадь"), QStringLiteral("шоссе"),
        QStringLiteral("район"), QStringLiteral("город"), QStringLiteral("республика"),
        QStringLiteral("край"), QStringLiteral("участок"), QStringLiteral("корпус"),
        QStringLiteral("строение"), QStringLiteral("здание"), QStringLiteral("помещение"),
        QStringLiteral("состав"), QStringLiteral("реестр"), QStringLiteral("справка"),
        QStringLiteral("сводка"), QStringLiteral("ведомость"), QStringLiteral("отчет"),
        QStringLiteral("проверка"), QStringLiteral("контроль"), QStringLiteral("аудит"),
        QStringLiteral("технические"), QStringLiteral("условия"), QStringLiteral("задание"),
        QStringLiteral("задания"), QStringLiteral("стадия"), QStringLiteral("шифр"),
        QStringLiteral("версия"), QStringLiteral("статус"), QStringLiteral("форма"),
        QStringLiteral("таблица"), QStringLiteral("рисунок"), QStringLiteral("чертеж"),
        QStringLiteral("модель"), QStringLiteral("файл"), QStringLiteral("папка"),
        QStringLiteral("база"), QStringLiteral("данные"), QStringLiteral("система")
    };
    const QString norm = normalizeForSearch(word.trimmed());
    return norm.size() < 2 || kNonSurnames.contains(norm);
}

bool isSafeKnownFileExtension(const QString &extLower)
{
    static const QSet<QString> kExts = {
        QStringLiteral(".docx"), QStringLiteral(".doc"), QStringLiteral(".rtf"),
        QStringLiteral(".xlsx"), QStringLiteral(".xls"), QStringLiteral(".csv"),
        QStringLiteral(".pdf"), QStringLiteral(".dwg"), QStringLiteral(".dxf"),
        QStringLiteral(".dwt"), QStringLiteral(".ifc"), QStringLiteral(".rvt"),
        QStringLiteral(".nwd"), QStringLiteral(".nwc"), QStringLiteral(".png"),
        QStringLiteral(".jpg"), QStringLiteral(".jpeg"), QStringLiteral(".tif"),
        QStringLiteral(".tiff"), QStringLiteral(".bmp"), QStringLiteral(".webp"),
        QStringLiteral(".svg"), QStringLiteral(".txt"), QStringLiteral(".md"),
        QStringLiteral(".json"), QStringLiteral(".xml"), QStringLiteral(".geojson"),
        QStringLiteral(".p7s"), QStringLiteral(".sig"), QStringLiteral(".zip"),
        QStringLiteral(".rar"), QStringLiteral(".7z"), QStringLiteral(".pptx"),
        QStringLiteral(".ppt"), QStringLiteral(".odt"), QStringLiteral(".ods")
    };
    return kExts.contains(extLower);
}

int findSafeExtensionOffset(const QString &pathStr)
{
    const int dot = pathStr.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot < pathStr.size() - 9) {
        return -1;
    }
    const int lastSep = qMax(pathStr.lastIndexOf(QLatin1Char('\\')), pathStr.lastIndexOf(QLatin1Char('/')));
    if (dot <= lastSep + 1) {
        return -1;
    }
    const QString extLow = pathStr.mid(dot).toLower();
    return isSafeKnownFileExtension(extLow) ? dot : -1;
}

bool isPrivateOrLocalHost(const QString &hostLower)
{
    if (hostLower.isEmpty()) return true;
    if (hostLower == QLatin1String("localhost") ||
        hostLower == QLatin1String("::1") ||
        hostLower.endsWith(QLatin1String(".local")) ||
        hostLower.endsWith(QLatin1String(".lan")) ||
        hostLower.endsWith(QLatin1String(".internal")) ||
        hostLower.endsWith(QLatin1String(".intranet")) ||
        hostLower.endsWith(QLatin1String(".corp")) ||
        hostLower.endsWith(QLatin1String(".home"))) {
        return true;
    }

    // Bare single-label intranet hostname without dots (e.g. "http://gpu-server:8000/v1")
    // Reject purely numeric decimal IPv4 encodings (e.g. "http://134744072/")
    if (!hostLower.contains(QLatin1Char('.')) && !hostLower.contains(QLatin1Char(':'))) {
        bool isNumericOnly = false;
        hostLower.toULongLong(&isNumericOnly);
        if (!isNumericOnly) {
            return true;
        }
    }

    QString ipStr = hostLower;
    if (ipStr.startsWith(QLatin1Char('[')) && ipStr.endsWith(QLatin1Char(']'))) {
        ipStr = ipStr.mid(1, ipStr.size() - 2);
    }
    QHostAddress addr;
    if (addr.setAddress(ipStr)) {
        if (addr.isLoopback() || addr.isLinkLocal()) return true;
        if (addr.protocol() == QAbstractSocket::IPv4Protocol) {
            const quint32 ip = addr.toIPv4Address();
            const quint8 b0 = static_cast<quint8>((ip >> 24) & 0xFF);
            const quint8 b1 = static_cast<quint8>((ip >> 16) & 0xFF);
            if (b0 == 10) return true;                            // 10.0.0.0/8
            if (b0 == 127) return true;                           // 127.0.0.0/8
            if (b0 == 192 && b1 == 168) return true;              // 192.168.0.0/16
            if (b0 == 172 && (b1 >= 16 && b1 <= 31)) return true; // 172.16.0.0/12
            if (b0 == 169 && b1 == 254) return true;              // link-local
            if (b0 == 100 && (b1 >= 64 && b1 <= 127)) return true;// CGNAT / Tailscale corporate overlay
            return false;
        }
        if (addr.protocol() == QAbstractSocket::IPv6Protocol) {
            const Q_IPV6ADDR ip6 = addr.toIPv6Address();
            if ((ip6[0] & 0xFE) == 0xFC) return true;             // fc00::/7 ULA
            if (ip6[0] == 0xFE && (ip6[1] & 0xC0) == 0x80) return true; // fe80::/10
            bool okV4 = false;
            const quint32 mapped = addr.toIPv4Address(&okV4);
            if (okV4) return isPrivateOrLocalHost(QHostAddress(mapped).toString());
        }
    }
    return false;
}

bool isRussianCloudHost(const QString &hostLower)
{
    static const QStringList kRuCloudSuffixes = {
        QStringLiteral("sberbank.ru"),
        QStringLiteral("sbercloud.ru"),
        QStringLiteral("cloud.ru"),
        QStringLiteral("yandex.net"),
        QStringLiteral("yandexcloud.net"),
        QStringLiteral("yandex.ru"),
        QStringLiteral("mts.ru"),
        QStringLiteral("mts-ai.ru"),
        QStringLiteral("vk.com"),
        QStringLiteral("mail.ru"),
        QStringLiteral("selectel.ru"),
        QStringLiteral("timeweb.cloud"),
        QStringLiteral("tbank.ru"),
        QStringLiteral("tinkoff.ru")
    };
    for (const QString &suf : kRuCloudSuffixes) {
        if (hostLower == suf || hostLower.endsWith(QLatin1Char('.') + suf)) {
            return true;
        }
    }
    return false;
}

bool shouldSkipJsonKeyForMasking(const QString &key)
{
    static const QSet<QString> kSkipKeys = {
        QStringLiteral("ok"),
        QStringLiteral("status"),
        QStringLiteral("status_label"),
        QStringLiteral("type"),
        QStringLiteral("role"),
        QStringLiteral("extension"),
        QStringLiteral("mime"),
        QStringLiteral("data_url"),
        QStringLiteral("handle"),
        QStringLiteral("tool_call_id"),
        QStringLiteral("id"),
        QStringLiteral("mode"),
        QStringLiteral("format"),
        QStringLiteral("provider"),
        QStringLiteral("model"),
        QStringLiteral("direction"),
        QStringLiteral("class"),
        QStringLiteral("target_type"),
        QStringLiteral("prop_type_name"),
        QStringLiteral("purpose_name")
    };
    return kSkipKeys.contains(key.toLower());
}

QString digitsOnly(const QString &s)
{
    QString d;
    d.reserve(s.size());
    for (const QChar &c : s) {
        if (c.isDigit()) d.append(c);
    }
    return d;
}

/// Infers a forced DLP category from a semantic label (e.g. v_proj_prop.prop_name or v_custdata.bmtitle).
QString categoryFromSemanticLabel(const QString &rawLabel, const AiDlpMaskOptions &opts)
{
    const QString lbl = normalizeForSearch(rawLabel.trimmed());
    if (lbl.isEmpty()) return QString();

    if (opts.maskRequisitesAndContacts) {
        if (lbl.contains(QStringLiteral("инн")) || lbl == QLatin1String("inn")) return QStringLiteral("ИНН");
        if (lbl.contains(QStringLiteral("кпп")) || lbl == QLatin1String("kpp")) return QStringLiteral("КПП");
        if (lbl.contains(QStringLiteral("огрн")) || lbl == QLatin1String("ogrn")) return QStringLiteral("ОГРН");
        if (lbl.contains(QStringLiteral("бик")) || lbl == QLatin1String("bik")) return QStringLiteral("БИК");
        if (lbl.contains(QStringLiteral("снилс")) || lbl == QLatin1String("snils")) return QStringLiteral("СНИЛС");
        if (lbl.contains(QStringLiteral("окпо")) || lbl == QLatin1String("okpo")) return QStringLiteral("ОКПО");
        if (lbl.contains(QStringLiteral("расчетн")) || lbl.contains(QStringLiteral("корр")) ||
            lbl.contains(QStringLiteral("счет")) || lbl.contains(QStringLiteral("р/с")) ||
            lbl.contains(QStringLiteral("к/с"))) {
            return QStringLiteral("СЧЕТ");
        }
        if (lbl.contains(QStringLiteral("паспорт"))) return QStringLiteral("ПАСПОРТ");
        if (lbl.contains(QStringLiteral("телефон")) || lbl.contains(QStringLiteral("тел.")) ||
            lbl == QStringLiteral("тел") || lbl.contains(QStringLiteral("факс")) ||
            lbl.contains(QStringLiteral("phone"))) {
            return QStringLiteral("ТЕЛ");
        }
        if (lbl.contains(QStringLiteral("email")) || lbl.contains(QStringLiteral("e-mail")) ||
            lbl.contains(QStringLiteral("почт")) && !lbl.contains(QStringLiteral("адрес"))) {
            return QStringLiteral("EMAIL");
        }
    }
    if (opts.maskAddressesAndPaths) {
        if (lbl.contains(QStringLiteral("кадастр"))) return QStringLiteral("КАДАСТР");
        if (lbl.contains(QStringLiteral("адрес")) || lbl.contains(QStringLiteral("местополож")) ||
            lbl.contains(QStringLiteral("местонахожд"))) {
            return QStringLiteral("АДРЕС");
        }
    }
    if (opts.maskOrganizations) {
        if (lbl.contains(QStringLiteral("заказчик")) || lbl.contains(QStringLiteral("застройщик")) ||
            lbl.contains(QStringLiteral("генподряд")) || lbl.contains(QStringLiteral("подрядчик")) ||
            lbl.contains(QStringLiteral("субподряд")) || lbl.contains(QStringLiteral("организац")) ||
            lbl.contains(QStringLiteral("контрагент")) || lbl.contains(QStringLiteral("инвестор")) ||
            lbl.contains(QStringLiteral("банк"))) {
            return QStringLiteral("ОРГ");
        }
    }
    if (opts.maskPeople) {
        if (lbl == QStringLiteral("гип") || lbl == QStringLiteral("гап") ||
            lbl.contains(QStringLiteral("главный инженер")) || lbl.contains(QStringLiteral("фио")) ||
            lbl.contains(QStringLiteral("директор")) || lbl.contains(QStringLiteral("подписант")) ||
            lbl.contains(QStringLiteral("руководител")) || lbl.contains(QStringLiteral("контактное лицо"))) {
            return QStringLiteral("ФИО");
        }
    }
    if (opts.maskProjectsAndContracts) {
        if (lbl.contains(QStringLiteral("номер договора")) || lbl.contains(QStringLiteral("договор")) ||
            lbl.contains(QStringLiteral("контракт"))) {
            return QStringLiteral("ДОГОВОР");
        }
        if (lbl.contains(QStringLiteral("наименование проекта")) || lbl.contains(QStringLiteral("наименование объекта")) ||
            lbl.contains(QStringLiteral("название проекта")) || lbl.contains(QStringLiteral("название объекта")) ||
            lbl.contains(QStringLiteral("шифр проекта")) || lbl.contains(QStringLiteral("шифр объекта"))) {
            return QStringLiteral("ПРОЕКТ");
        }
    }
    return QString();
}

/// Checks whether a JSON key represents a file/directory path that should be masked preserving extension.
bool isPathJsonKey(const QString &keyLower)
{
    static const QSet<QString> kPathKeys = {
        QStringLiteral("file_path"), QStringLiteral("output_path"), QStringLiteral("input_path"),
        QStringLiteral("staged_file_path"), QStringLiteral("temp_dir"), QStringLiteral("local_path"),
        QStringLiteral("template_path"), QStringLiteral("library_path"), QStringLiteral("booklet_pdf_path"),
        QStringLiteral("file_path_old"), QStringLiteral("file_path_new"), QStringLiteral("source_path"),
        QStringLiteral("path"), QStringLiteral("file_name"), QStringLiteral("filename"),
        QStringLiteral("organization_logo_path"), QStringLiteral("base_name"), QStringLiteral("base_name_only")
    };
    return kPathKeys.contains(keyLower);
}

void applyEnterprisePolicyOverrides(AiPrivacyConfig &cfg)
{
    AiPrivacyGpoLocks locks;
    bool serverEnforced = false;

    // 1. Centralized organization-wide DB admin policy (via IAiHostBridge)
    const QJsonObject srv = AiHostRegistry::host()->loadEnterpriseAdminPolicy();
    if (!srv.isEmpty()) {
        serverEnforced = true;
        if (srv.contains(QStringLiteral("allowed_policy"))) {
            const auto srvPol = static_cast<AiAllowedCloudPolicy>(
                qBound(0, srv.value(QStringLiteral("allowed_policy")).toInt(0), 2));
            if (static_cast<int>(srvPol) > static_cast<int>(cfg.allowedPolicy)) {
                cfg.allowedPolicy = srvPol;
            }
            if (srvPol != AiAllowedCloudPolicy::All) locks.allowedPolicy = true;
        }
        if (srv.value(QStringLiteral("openrouter_deny_data_collection")).toBool(false)) {
            cfg.openRouterDenyDataCollection = true;
            locks.openRouterZdr = true;
        }
        if (srv.value(QStringLiteral("openrouter_strict_zdr")).toBool(false)) {
            cfg.openRouterDenyDataCollection = true;
            cfg.openRouterStrictZdr = true;
            locks.openRouterZdr = true;
        }
        if (srv.contains(QStringLiteral("dlp_masking_scope"))) {
            const auto srvDlp = static_cast<AiPrivacyScope>(
                qBound(0, srv.value(QStringLiteral("dlp_masking_scope")).toInt(0), 2));
            if (static_cast<int>(srvDlp) > static_cast<int>(cfg.dlpMaskingScope)) {
                cfg.dlpMaskingScope = srvDlp;
            }
            if (srvDlp != AiPrivacyScope::Off) locks.dlpMaskingScope = true;
        }
        if (srv.contains(QStringLiteral("block_vision_scope"))) {
            const auto srvVis = static_cast<AiPrivacyScope>(
                qBound(0, srv.value(QStringLiteral("block_vision_scope")).toInt(0), 2));
            if (static_cast<int>(srvVis) > static_cast<int>(cfg.blockVisionScope)) {
                cfg.blockVisionScope = srvVis;
            }
            if (srvVis != AiPrivacyScope::Off) locks.blockVisionScope = true;
        }
        if (srv.value(QStringLiteral("audit_log_enabled")).toBool(false) &&
            srv.value(QStringLiteral("force_audit_log")).toBool(false)) {
            cfg.auditLogEnabled = true;
            locks.auditLogEnabled = true;
        }
        if (srv.contains(QStringLiteral("confidential_project_ids"))) {
            const QJsonArray arr = srv.value(QStringLiteral("confidential_project_ids")).toArray();
            if (!arr.isEmpty()) {
                for (const QJsonValue &v : arr) {
                    const int pid = v.toInt(0);
                    if (pid > 0 && !cfg.confidentialProjectIds.contains(pid)) {
                        cfg.confidentialProjectIds.append(pid);
                    }
                }
                locks.confidentialProjectIds = true;
            }
        }
        if (srv.contains(QStringLiteral("confidential_allow_russian"))) {
            if (!srv.value(QStringLiteral("confidential_allow_russian")).toBool(false)) {
                cfg.confidentialAllowRussian = false;
            }
        }
        if (srv.contains(QStringLiteral("blocked_project_ids"))) {
            const QJsonArray arr = srv.value(QStringLiteral("blocked_project_ids")).toArray();
            if (!arr.isEmpty()) {
                for (const QJsonValue &v : arr) {
                    const int pid = v.toInt(0);
                    if (pid > 0 && !cfg.blockedProjectIds.contains(pid)) {
                        cfg.blockedProjectIds.append(pid);
                    }
                }
                locks.blockedProjectIds = true;
            }
        }
        if (srv.contains(QStringLiteral("custom_protected_terms"))) {
            const QJsonArray arr = srv.value(QStringLiteral("custom_protected_terms")).toArray();
            if (!arr.isEmpty()) {
                for (const QJsonValue &v : arr) {
                    const QString t = v.toString().trimmed();
                    if (t.size() >= 3 && !cfg.customProtectedTerms.contains(t, Qt::CaseInsensitive)) {
                        cfg.customProtectedTerms.append(t);
                    }
                }
                locks.customProtectedTerms = true;
            }
        }
        if (srv.value(QStringLiteral("dlp_protect_web_tools")).toBool(false)) {
            cfg.dlpProtectWebTools = true;
            locks.webToolsBlocked = true;
        }
        if (srv.value(QStringLiteral("dlp_mask_organizations")).toBool(false)) cfg.dlpMaskOrganizations = true;
        if (srv.value(QStringLiteral("dlp_mask_people")).toBool(false)) cfg.dlpMaskPeople = true;
        if (srv.value(QStringLiteral("dlp_mask_projects_and_contracts")).toBool(false)) cfg.dlpMaskProjectsAndContracts = true;
        if (srv.value(QStringLiteral("dlp_mask_addresses_and_paths")).toBool(false)) cfg.dlpMaskAddressesAndPaths = true;
        if (srv.value(QStringLiteral("dlp_mask_requisites_and_contacts")).toBool(false)) cfg.dlpMaskRequisitesAndContacts = true;
        if (srv.value(QStringLiteral("dlp_mask_mcp_bridge")).toBool(false)) cfg.dlpMaskMcpBridge = true;

        if (srv.contains(QStringLiteral("allow_autonomous_mode")) && !srv.value(QStringLiteral("allow_autonomous_mode")).toBool(true)) {
            cfg.allowAutonomousMode = false;
            locks.autonomousMode = true;
        }
        if (srv.contains(QStringLiteral("allow_scheduled_tasks")) && !srv.value(QStringLiteral("allow_scheduled_tasks")).toBool(true)) {
            cfg.allowScheduledTasks = false;
            locks.schedules = true;
        }
        if (srv.contains(QStringLiteral("allow_mcp_bridge")) && !srv.value(QStringLiteral("allow_mcp_bridge")).toBool(true)) {
            cfg.allowMcpBridge = false;
            locks.mcpBridge = true;
        }
        if (srv.value(QStringLiteral("read_only_db_mode")).toBool(false)) {
            cfg.readOnlyDbMode = true;
            locks.readOnlyDb = true;
        }
        if (srv.contains(QStringLiteral("allow_user_custom_providers")) && !srv.value(QStringLiteral("allow_user_custom_providers")).toBool(true)) {
            cfg.allowUserCustomProviders = false;
            locks.customProviders = true;
        }
        if (srv.contains(QStringLiteral("web_search_allowed")) && !srv.value(QStringLiteral("web_search_allowed")).toBool(true)) {
            cfg.webSearchAllowed = false;
            locks.webSearch = true;
        }
        if (srv.value(QStringLiteral("web_search_russian_norms_only")).toBool(false)) {
            cfg.webSearchRussianNormsOnly = true;
            locks.webSearch = true;
        }
        const int maxSteps = srv.value(QStringLiteral("max_agent_steps")).toInt(0);
        if (maxSteps > 0) {
            cfg.maxAgentStepsOverride = (cfg.maxAgentStepsOverride > 0)
                ? qMin(cfg.maxAgentStepsOverride, maxSteps) : maxSteps;
            locks.quotas = true;
        }
        const int maxTok = srv.value(QStringLiteral("max_response_tokens")).toInt(0);
        if (maxTok > 0) {
            cfg.maxResponseTokensOverride = (cfg.maxResponseTokensOverride > 0)
                ? qMin(cfg.maxResponseTokensOverride, maxTok) : maxTok;
            locks.quotas = true;
        }
        const int dailyQ = srv.value(QStringLiteral("daily_request_quota_per_user")).toInt(0);
        if (dailyQ > 0) {
            cfg.dailyRequestQuotaPerUser = (cfg.dailyRequestQuotaPerUser > 0)
                ? qMin(cfg.dailyRequestQuotaPerUser, dailyQ) : dailyQ;
            locks.quotas = true;
        }
    }

#ifdef Q_OS_WIN
    // 2. Optional IT / InfoSec enterprise override via HKLM GPO (always strictly additive)
    const QString gpoPath = AiHostRegistry::host()->appIdentity().gpoRegistryPath;
    QSettings hklm(gpoPath, QSettings::NativeFormat);

    if (hklm.contains(QStringLiteral("AllowedCloudPolicy"))) {
        const QString raw = hklm.value(QStringLiteral("AllowedCloudPolicy")).toString().trimmed().toLower();
        if (raw == QLatin1String("local_only") || raw == QLatin1String("2")) {
            cfg.allowedPolicy = AiAllowedCloudPolicy::LocalOnly;
            locks.allowedPolicy = true;
        } else if (raw == QLatin1String("local_and_russian") || raw == QLatin1String("1")) {
            if (cfg.allowedPolicy == AiAllowedCloudPolicy::All) {
                cfg.allowedPolicy = AiAllowedCloudPolicy::LocalAndRussianOnly;
            }
            locks.allowedPolicy = true;
        }
    }
    if (hklm.value(QStringLiteral("ForceZeroDataRetention"), false).toBool()) {
        cfg.openRouterDenyDataCollection = true;
        cfg.openRouterStrictZdr = true;
        locks.openRouterZdr = true;
    }
    if (hklm.contains(QStringLiteral("ForceDlpMaskingScope"))) {
        const QString raw = hklm.value(QStringLiteral("ForceDlpMaskingScope")).toString().trimmed().toLower();
        if (raw == QLatin1String("all_external") || raw == QLatin1String("2")) {
            cfg.dlpMaskingScope = AiPrivacyScope::AllExternal;
            locks.dlpMaskingScope = true;
        } else if (raw == QLatin1String("foreign_only") || raw == QLatin1String("1")) {
            if (cfg.dlpMaskingScope == AiPrivacyScope::Off) {
                cfg.dlpMaskingScope = AiPrivacyScope::ForeignOnly;
            }
            locks.dlpMaskingScope = true;
        }
    }
    if (hklm.value(QStringLiteral("ForceDlpMaskingOnExternal"), false).toBool()) {
        if (cfg.dlpMaskingScope == AiPrivacyScope::Off) {
            cfg.dlpMaskingScope = AiPrivacyScope::ForeignOnly;
        }
        locks.dlpMaskingScope = true;
    }
    if (hklm.contains(QStringLiteral("ForceBlockVisionScope"))) {
        const QString raw = hklm.value(QStringLiteral("ForceBlockVisionScope")).toString().trimmed().toLower();
        if (raw == QLatin1String("all_external") || raw == QLatin1String("2")) {
            cfg.blockVisionScope = AiPrivacyScope::AllExternal;
            locks.blockVisionScope = true;
        } else if (raw == QLatin1String("foreign_only") || raw == QLatin1String("1")) {
            if (cfg.blockVisionScope == AiPrivacyScope::Off) {
                cfg.blockVisionScope = AiPrivacyScope::ForeignOnly;
            }
            locks.blockVisionScope = true;
        }
    }
    if (hklm.value(QStringLiteral("ForceBlockVisionOnExternal"), false).toBool()) {
        if (cfg.blockVisionScope == AiPrivacyScope::Off) {
            cfg.blockVisionScope = AiPrivacyScope::ForeignOnly;
        }
        locks.blockVisionScope = true;
    }
    if (hklm.value(QStringLiteral("ForceAuditLog"), false).toBool()) {
        cfg.auditLogEnabled = true;
        locks.auditLogEnabled = true;
    }
    if (hklm.value(QStringLiteral("ForceProtectWebTools"), false).toBool()) {
        cfg.dlpProtectWebTools = true;
        locks.webToolsBlocked = true;
    }
    const QString adminConf = hklm.value(QStringLiteral("ConfidentialProjectIds")).toString();
    if (!adminConf.trimmed().isEmpty()) {
        for (int pid : AiPrivacyShield::parseProjectIdList(adminConf)) {
            if (!cfg.confidentialProjectIds.contains(pid)) {
                cfg.confidentialProjectIds.append(pid);
            }
        }
        locks.confidentialProjectIds = true;
    }
    const QString adminBlocked = hklm.value(QStringLiteral("BlockedProjectIds")).toString();
    if (!adminBlocked.trimmed().isEmpty()) {
        for (int pid : AiPrivacyShield::parseProjectIdList(adminBlocked)) {
            if (!cfg.blockedProjectIds.contains(pid)) {
                cfg.blockedProjectIds.append(pid);
            }
        }
        locks.blockedProjectIds = true;
    }
    const QString adminTerms = hklm.value(QStringLiteral("ProtectedTerms")).toString();
    if (!adminTerms.trimmed().isEmpty()) {
        for (const QString &t : AiPrivacyShield::parseProtectedTerms(adminTerms)) {
            if (!cfg.customProtectedTerms.contains(t, Qt::CaseInsensitive)) {
                cfg.customProtectedTerms.append(t);
            }
        }
        locks.customProtectedTerms = true;
    }
#endif
    cfg.serverPolicyEnforced = serverEnforced;
    cfg.gpoLocks = locks;
    cfg.policyLockedByAdmin = serverEnforced || locks.anyLocked();
}

struct MaskSpan {
    int start = 0;
    int end = 0;
    QString category; // empty => protected pass-through span (existing placeholder)
    int priority = 0;
};

} // namespace

// =========================================================================
// AiDlpVault — Reversible In-Memory DLP Masking (Span-Based Engine)
// =========================================================================

void AiDlpVault::clear()
{
    mOriginalKeyToToken.clear();
    mTokenToOriginal.clear();
    mCategoryCounters.clear();
    mSysCacheValid = false;
    mSysCacheRaw.clear();
    mSysCacheMasked.clear();
    mSysCacheHits = 0;
    if (!mLearnedOrgAliases.isEmpty()) {
        mLearnedOrgAliases.clear();
        mCatalogDirty = true;
    }
}

QList<AiDlpMaskMappingEntry> AiDlpVault::snapshotMappings() const
{
    QList<AiDlpMaskMappingEntry> out;
    out.reserve(mTokenToOriginal.size());
    for (auto it = mTokenToOriginal.constBegin(); it != mTokenToOriginal.constEnd(); ++it) {
        AiDlpMaskMappingEntry entry;
        entry.token = it.key();
        entry.original = it.value();
        // Token format is "[CATEGORY_N]"
        const int uIdx = entry.token.lastIndexOf(QLatin1Char('_'));
        if (entry.token.startsWith(QLatin1Char('[')) && uIdx > 1) {
            entry.category = entry.token.mid(1, uIdx - 1);
        } else {
            entry.category = QStringLiteral("DLP");
        }
        out.append(entry);
    }
    std::sort(out.begin(), out.end(), [](const AiDlpMaskMappingEntry &a, const AiDlpMaskMappingEntry &b) {
        if (a.category != b.category) {
            return a.category < b.category;
        }
        return a.token < b.token;
    });
    return out;
}

void AiDlpVault::setMaskOptions(const AiDlpMaskOptions &opts)
{
    if (mMaskOptions != opts) {
        mMaskOptions = opts;
        mCatalogDirty = true;
        mSysCacheValid = false;
    }
}

void AiDlpVault::setEntityCatalog(const AiDlpEntityCatalog &catalog)
{
    if (mEntityCatalog == catalog) {
        return; // Unchanged catalog -> preserve compiled prefix index & cached system prompt!
    }
    mEntityCatalog = catalog;
    mCatalogDirty = true;
    mSysCacheValid = false;
}

QString AiDlpVault::internPlaceholder(const QString &category, const QString &original)
{
    // Spelling matters: files are written with the unmasked text.
    const QString normKey = category + QLatin1Char(':') + original;
    auto it = mOriginalKeyToToken.constFind(normKey);
    if (it != mOriginalKeyToToken.constEnd()) {
        return it.value();
    }
    const int nextNum = mCategoryCounters.value(category, 0) + 1;
    mCategoryCounters.insert(category, nextNum);
    const QString token = QStringLiteral("[%1_%2]").arg(category).arg(nextNum);
    mOriginalKeyToToken.insert(normKey, token);
    mTokenToOriginal.insert(token, original);

    // Dynamically learn the core organization name (stripped of OPF & quotes) so subsequent
    // bare mentions (e.g. list_customers(query="Ромашка") after "ООО «Ромашка»") are masked too!
    if (category == QStringLiteral("ОРГ") && mMaskOptions.maskOrganizations) {
        QString core = original.trimmed();
        static const QRegularExpression kStripLeadOpfRe(
            QStringLiteral(R"(^\s*(?:ООО|ОДО|АО|ПАО|ЗАО|ОАО|НАО|ГКУ|ГКУЗ|ГБУ|ГБУЗ|ГАУ|ФАУ|ФГБУ|ФГБУЗ|ФГУП|ФКУ|ФГАОУ|ФГБОУ|ФГКУ|ФГБНУ|ФБУ|ФБУЗ|ФКП|ППК|МУП|ГУП|МКУ|МБУ|МАУ|ОГКУ|ОГБУ|АНО|НКО|СРО|ТСЖ|ЖСК|НП|Общество\s+с\s+ограниченной\s+ответственностью|(?:Публичное|Непубличное|Закрытое|Открытое)\s+акционерное\s+общество|Акционерное\s+общество)\b[\s,]*)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        static const QRegularExpression kStripTrailOpfRe(
            QStringLiteral(R"([\s,]*(?:ООО|ОДО|АО|ПАО|ЗАО|ОАО|НАО|LLC|Ltd\.?|Inc\.?|Corp\.?|GmbH|JSC|PJSC|CJSC)\s*$)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        core.remove(kStripLeadOpfRe);
        core.remove(kStripTrailOpfRe);
        core = core.trimmed();
        // Unwrap JSON-escaped \"...\" or standard quotes
        if (core.startsWith(QStringLiteral("\\\"")) && core.endsWith(QStringLiteral("\\\"")) && core.size() > 4) {
            core = core.mid(2, core.size() - 4).trimmed();
        }
        while (core.size() >= 2) {
            const QChar f = core.front();
            const QChar l = core.back();
            const bool q = (f == QChar(0x00AB) && l == QChar(0x00BB)) ||
                           (f == QLatin1Char('"') && l == QLatin1Char('"')) ||
                           (f == QLatin1Char('\'') && l == QLatin1Char('\'')) ||
                           (f == QChar(0x201C) && l == QChar(0x201D)) ||
                           (f == QChar(0x201E) && (l == QChar(0x201C) || l == QChar(0x201D)));
            if (!q) break;
            core = core.mid(1, core.size() - 2).trimmed();
        }
        const QString coreNorm = normalizeForSearch(core);
        if (core.size() >= 5 && !isGenericStopword(coreNorm) && !containsDlpPlaceholder(core)) {
            bool hasLetter = false;
            for (const QChar &ch : core) {
                if (ch.isLetter()) { hasLetter = true; break; }
            }
            if (hasLetter && !mLearnedOrgAliases.contains(core, Qt::CaseInsensitive)) {
                mLearnedOrgAliases.append(core);
                mCatalogDirty = true;
            }
        }
    }
    return token;
}

QString AiDlpVault::maskFilePathPreservingExtension(const QString &path, int *replacementsOut)
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return path;
    if (containsDlpPlaceholder(trimmed)) return path;

    const int extPos = findSafeExtensionOffset(trimmed);
    QString result;
    if (extPos > 0) {
        const QString stem = trimmed.left(extPos);
        const QString ext = trimmed.mid(extPos);
        result = internPlaceholder(QStringLiteral("ПУТЬ"), stem) + ext;
    } else {
        result = internPlaceholder(QStringLiteral("ПУТЬ"), trimmed);
    }
    if (replacementsOut) *replacementsOut += 1;
    return result;
}

void AiDlpVault::ensureCatalogIndexCompiled(const QStringList &customTerms)
{
    if (!mCatalogDirty && mCompiledCustomTerms == customTerms) {
        return;
    }
    mCompiledCustomTerms = customTerms;
    mCatalogDirty = false;
    ++mCatalogGeneration;
    mSysCacheValid = false;
    mCompiledEntries.clear();
    mPrefixIndex.clear();

    QSet<QString> seen;

    auto addEntry = [&](const QString &raw,
                        const QString &category,
                        int priority,
                        bool requireBoundaries,
                        bool requireCapStart,
                        bool allowGeneric) {
        const QString t = raw.trimmed();
        if (t.size() < 3) return;
        const QString norm = normalizeForSearch(t);
        if (norm.size() < 3) return;
        if (!allowGeneric && isGenericStopword(norm)) return;
        const QString dedup = category + QLatin1Char('\x1f') + norm;
        if (seen.contains(dedup)) return;
        seen.insert(dedup);

        CompiledCatalogEntry e;
        e.normalized = norm;
        e.category = category;
        e.priority = priority;
        e.requireWordBoundaries = requireBoundaries;
        e.requireCapitalizedStart = requireCapStart;
        mCompiledEntries.append(e);
    };

    // 1. User / admin custom terms (always active, highest catalog priority)
    for (const QString &t : customTerms) {
        const QString trimmed = t.trimmed();
        if (trimmed.size() < 3) continue;
        addEntry(trimmed, QStringLiteral("КОНФИД"), 92, trimmed.size() <= 4, false, true);
    }
    for (const QString &t : mEntityCatalog.customTerms) {
        const QString trimmed = t.trimmed();
        if (trimmed.size() < 3) continue;
        addEntry(trimmed, QStringLiteral("КОНФИД"), 90, trimmed.size() <= 4, false, true);
    }

    // 2. Organizations from VProject catalog + dynamically learned core org aliases
    if (mMaskOptions.maskOrganizations) {
        for (const QString &org : mEntityCatalog.organizations) {
            const QString trimmed = org.trimmed();
            if (trimmed.size() < 3) continue;
            addEntry(trimmed, QStringLiteral("ОРГ"), 82, trimmed.size() <= 6, false, false);
        }
        for (const QString &alias : mLearnedOrgAliases) {
            const QString trimmed = alias.trimmed();
            if (trimmed.size() < 5) continue;
            addEntry(trimmed, QStringLiteral("ОРГ"), 77, true, false, false);
        }
    }

    // 3. People & logins from VProject catalog
    if (mMaskOptions.maskPeople) {
        for (const QString &person : mEntityCatalog.people) {
            const QString trimmed = person.trimmed();
            if (trimmed.size() < 4) continue;
            const bool isSingleWord = !trimmed.contains(QLatin1Char(' ')) && !trimmed.contains(QLatin1Char('.'));
            if (isSingleWord && trimmed.size() < 5) continue;
            addEntry(trimmed, QStringLiteral("ФИО"), 80, true, isSingleWord, false);
        }
        for (const QString &login : mEntityCatalog.logins) {
            const QString trimmed = login.trimmed();
            const bool hasSpecial = trimmed.contains(QLatin1Char('.')) ||
                                    trimmed.contains(QLatin1Char('_')) ||
                                    trimmed.contains(QLatin1Char('-'));
            if (trimmed.size() < (hasSpecial ? 3 : 5)) continue;
            addEntry(trimmed, QStringLiteral("ЛОГИН"), 74, true, false, false);
        }
    }

    // 4. Projects & contracts from VProject catalog
    if (mMaskOptions.maskProjectsAndContracts) {
        for (const QString &proj : mEntityCatalog.projects) {
            const QString trimmed = proj.trimmed();
            if (trimmed.size() < 4) continue;
            addEntry(trimmed, QStringLiteral("ПРОЕКТ"), 78, trimmed.size() <= 6, false, false);
        }
        for (const QString &ctr : mEntityCatalog.contracts) {
            const QString trimmed = ctr.trimmed();
            if (trimmed.size() < 3) continue;
            addEntry(trimmed, QStringLiteral("ДОГОВОР"), 78, true, false, false);
        }
    }

    // 5. Addresses from VProject catalog
    if (mMaskOptions.maskAddressesAndPaths) {
        for (const QString &addr : mEntityCatalog.addresses) {
            const QString trimmed = addr.trimmed();
            if (trimmed.size() < 8) continue;
            addEntry(trimmed, QStringLiteral("АДРЕС"), 77, false, false, false);
        }
    }

    // 6. Emails, phones, requisites from VProject catalog
    if (mMaskOptions.maskRequisitesAndContacts) {
        for (const QString &em : mEntityCatalog.emails) {
            const QString trimmed = em.trimmed();
            if (trimmed.contains(QLatin1Char('@')) && trimmed.size() >= 5) {
                addEntry(trimmed, QStringLiteral("EMAIL"), 86, true, false, true);
            }
        }
        for (const QString &ph : mEntityCatalog.phones) {
            const QString trimmed = ph.trimmed();
            if (digitsOnly(trimmed).size() >= 7) {
                addEntry(trimmed, QStringLiteral("ТЕЛ"), 83, true, false, true);
            }
        }
        for (const QString &req : mEntityCatalog.requisites) {
            const QString trimmed = req.trimmed();
            if (trimmed.size() >= 6) {
                addEntry(trimmed, QStringLiteral("КОНФИД"), 84, true, false, true);
            }
        }
    }

    // Sort all compiled entries longest-first (tie-break by higher priority)
    std::sort(mCompiledEntries.begin(), mCompiledEntries.end(),
              [](const CompiledCatalogEntry &a, const CompiledCatalogEntry &b) {
                  if (a.normalized.size() != b.normalized.size()) {
                      return a.normalized.size() > b.normalized.size();
                  }
                  return a.priority > b.priority;
              });

    mPrefixIndex.reserve(mCompiledEntries.size());
    for (int i = 0; i < mCompiledEntries.size(); ++i) {
        const quint64 key = prefixKey3(mCompiledEntries[i].normalized, 0);
        mPrefixIndex[key].append(i);
    }
}

bool AiDlpVault::containsDlpPlaceholder(const QString &text)
{
    if (text.isEmpty() || !text.contains(QLatin1Char('['))) {
        return false;
    }
    auto it = placeholderTokenRegex().globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        if (!canonicalizePlaceholderTag(m.captured(1)).isEmpty()) {
            return true;
        }
    }
    return false;
}

bool AiDlpVault::jsonContainsDlpPlaceholder(const QJsonValue &val)
{
    if (val.isString()) {
        return containsDlpPlaceholder(val.toString());
    }
    if (val.isArray()) {
        for (const QJsonValue &el : val.toArray()) {
            if (jsonContainsDlpPlaceholder(el)) return true;
        }
    } else if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (jsonContainsDlpPlaceholder(it.value())) return true;
        }
    }
    return false;
}

QString AiDlpVault::maskText(const QString &input,
                             const QStringList &customTerms,
                             int *replacementsOut)
{
    return maskTextInternal(input, customTerms, replacementsOut, true);
}

QString AiDlpVault::maskTextInternal(const QString &input,
                                     const QStringList &customTerms,
                                     int *replacementsOut,
                                     bool allowAliasFollowup)
{
    if (input.isEmpty()) {
        if (replacementsOut) *replacementsOut = 0;
        return input;
    }

    const int learnedBefore = mLearnedOrgAliases.size();

    QVector<MaskSpan> spans;
    spans.reserve(16);

    // 0. Protect any already-present DLP placeholders so they are NEVER re-masked or corrupted
    if (input.contains(QLatin1Char('['))) {
        auto it = placeholderTokenRegex().globalMatch(input);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString tag = canonicalizePlaceholderTag(m.captured(1));
            if (!tag.isEmpty()) {
                // The text may contain such a mark of its own: new marks must not take its number.
                const int number = m.captured(2).toInt();
                if (number < 9000 && number > mCategoryCounters.value(tag, 0)) mCategoryCounters.insert(tag, number);
                spans.append(MaskSpan{static_cast<int>(m.capturedStart(0)),
                                      static_cast<int>(m.capturedEnd(0)),
                                      QString(),
                                      1000});
            }
        }
    }

    // 1. O(N) prefix-indexed matching for customTerms + VProject entity catalog (case- & 'ё'/'е'-insensitive)
    ensureCatalogIndexCompiled(customTerms);
    if (!mPrefixIndex.isEmpty() && input.size() >= 3) {
        const QString normInput = normalizeForSearch(input);
        const int n = normInput.size();
        for (int i = 0; i <= n - 3; ++i) {
            auto bit = mPrefixIndex.constFind(prefixKey3(normInput, i));
            if (bit == mPrefixIndex.constEnd()) continue;

            const QVector<int> &bucket = bit.value();
            for (int idx : bucket) {
                const CompiledCatalogEntry &e = mCompiledEntries[idx];
                const int len = e.normalized.size();
                if (i + len > n) continue;
                if (QStringView(normInput).mid(i, len) != QStringView(e.normalized)) continue;

                if (e.requireCapitalizedStart && !input.at(i).isUpper()) {
                    continue;
                }
                if (e.requireWordBoundaries) {
                    if (i > 0 && isWordChar(input.at(i - 1))) continue;
                    if (i + len < n && isWordChar(input.at(i + len))) continue;
                }
                spans.append(MaskSpan{i, i + len, e.category, e.priority});
                break; // Bucket is sorted longest-first, so first match at position i is maximal
            }
        }
    }

    auto collectRegexSpans = [&](const QRegularExpression &re,
                                 const QString &category,
                                 int captureGroup,
                                 int priority) {
        auto it = re.globalMatch(input);
        while (it.hasNext()) {
            const auto m = it.next();
            const int gStart = static_cast<int>(m.capturedStart(captureGroup));
            const int gLen = static_cast<int>(m.capturedLength(captureGroup));
            if (gStart >= 0 && gLen > 0) {
                spans.append(MaskSpan{gStart, gStart + gLen, category, priority});
            }
        }
    };

    // 2. Legal entities / Organizations (all Russian OPFs, full names, all quote types, escaped JSON \",
    //    reverse order, unquoted OPF + Name, IP entrepreneurs, foreign legal forms)
    if (mMaskOptions.maskOrganizations) {
        // Common Russian OPF alternation (deliberately excluding engineering terms СП/ПК/ГК/АУ/БУ/КУ)
        static const QString kOpfAbbrev = QStringLiteral(
            R"((?:ООО|ОДО|АО|ПАО|ЗАО|ОАО|НАО|ГКУ|ГКУЗ|ГБУ|ГБУЗ|ГАУ|ФАУ|ФГБУ|ФГБУЗ|ФГУП|ФКУ|ФГАОУ|ФГБОУ|ФГКУ|ФГБНУ|ФБУ|ФБУЗ|ФКП|ППК|МУП|ГУП|МКУ|МБУ|МАУ|МБОУ|ГБОУ|ОГКУ|ОГБУ|КГКУ|КГБУ|ОГУП|АНО|НКО|СРО|ТСЖ|ЖСК|НП|ЧОУ|НОУ|КФХ))");
        static const QString kOpfFull = QStringLiteral(
            R"((?:Обществ[аоуе]\s+с\s+ограниченной\s+ответственностью|(?:Публичн|Непубличн|Закрыт|Открыт)(?:ое|ого|ому|ым|ом)\s+акционерн(?:ое|ого|ому|ым|ом)\s+обществ[аоуе]|Акционерн(?:ое|ого|ому|ым|ом)\s+обществ[аоуе]|(?:Федеральн|Государственн|Муниципальн)(?:ое|ого|ому|ым|ом)\s+(?:автономн|бюджетн|каз[её]нн|унитарн)(?:ое|ого|ому|ым|ом)\s+(?:учреждени[еяюи]|предприяти[еяюи])(?:\s+[а-яА-ЯёЁ\.\-]{1,30}){0,3}|Автономн(?:ая|ой|ую)\s+некоммерческ(?:ая|ой|ую)\s+организаци[яию]|Саморегулируем(?:ая|ой|ую)\s+организаци[яию]))");
        static const QString kOpfQual = QStringLiteral(
            R"((?:\s+(?:г\.|гор\.|МО|РФ|по|им\.|[А-ЯЁ][а-яё\-]{1,25})){0,3})");

        // 2a. Guillemets «...» (supports inner "..." quotes such as ООО «СК "Альфа"»!)
        static const QRegularExpression kOrgGuillemetRe(
            QStringLiteral(R"(\b(?:)") + kOpfAbbrev + QStringLiteral(R"(|)") + kOpfFull +
                QStringLiteral(R"())") + kOpfQual + QStringLiteral(R"(\s*«[^»\r\n]{2,180}»)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kOrgGuillemetRe, QStringLiteral("ОРГ"), 0, 76);

        // 2b. JSON-escaped double quotes: ООО \"Ромашка\" (critical for truncated tool previews & compaction!)
        static const QRegularExpression kOrgEscapedDoubleRe(
            QStringLiteral(R"(\b(?:)") + kOpfAbbrev + QStringLiteral(R"(|)") + kOpfFull +
                QStringLiteral(R"())") + kOpfQual + QStringLiteral(R"(\s*\\"[^"\\\r\n]{2,180}\\")"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kOrgEscapedDoubleRe, QStringLiteral("ОРГ"), 0, 76);

        // 2c. Standard straight "...", curly “...” / „...“ / „...” and single '...' quotes
        static const QRegularExpression kOrgDoubleRe(
            QStringLiteral(R"(\b(?:)") + kOpfAbbrev + QStringLiteral(R"(|)") + kOpfFull +
                QStringLiteral(R"())") + kOpfQual +
                QStringLiteral(R"(\s*(?:"[^"\r\n]{2,180}"|“[^”\r\n]{2,180}”|„[^“”\r\n]{2,180}[“”]|'[^'\r\n]{2,180}'))"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kOrgDoubleRe, QStringLiteral("ОРГ"), 0, 75);

        // 2d. Reverse order: «Ромашка», ООО / "Ромашка" ООО / \"Ромашка\" ООО
        static const QRegularExpression kOrgReverseRe(
            QStringLiteral(R"((?:«[^»\r\n]{2,120}»|\\"[^"\\\r\n]{2,120}\\"|"[^"\r\n]{2,120}"|“[^”\r\n]{2,120}”)\s*,?\s*(?:ООО|АО|ПАО|ЗАО|ОАО|НАО)\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kOrgReverseRe, QStringLiteral("ОРГ"), 0, 74);

        // 2e. Unquoted Russian legal entities: ООО Ромашка, АО Мосводоканал, ФАУ Главгосэкспертиза России
        static const QRegularExpression kOrgUnquotedRe(
            QStringLiteral(R"(\b)") + kOpfAbbrev +
                QStringLiteral(R"(\s+(?!ИНН\b|КПП\b|ОГРН\b|БИК\b|СНИЛС\b|ОКПО\b|ГИП\b|ГОСТ\b|СП\b|СНиП\b|ПУЭ\b|МГЭ\b|ГГЭ\b)[А-ЯЁA-Z][а-яА-ЯёЁA-Za-z0-9\-]{1,35}(?:\s+(?:(?:и|по|им\.|г\.)\s+)?(?!ООО\b|АО\b|ПАО\b|ЗАО\b|ОАО\b|НАО\b|ГКУ\b|ГБУ\b|ГАУ\b|ФАУ\b|ФГБУ\b|ФГУП\b|МУП\b|ГУП\b|МКУ\b|ИП\b|ИНН\b|КПП\b|ОГРН\b|БИК\b|СНИЛС\b|ОКПО\b|ГИП\b|ГОСТ\b|СП\b|СНиП\b|ПУЭ\b|МГЭ\b|ГГЭ\b)[А-ЯЁA-Z][а-яА-ЯёЁA-Za-z0-9\-]{1,35}){0,4})"),
            QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kOrgUnquotedRe, QStringLiteral("ОРГ"), 0, 70);

        // 2f. Individual entrepreneurs (ИП Иванов И.И. / Индивидуальный предприниматель Иванов Иван Иванович)
        static const QRegularExpression kOrgIpRe(
            QStringLiteral(R"(\b(?:ИП|Индивидуальн(?:ый|ого|ому|ым|ом)\s+предпринимател(?:ь|я|ю|ем|е))\s+[А-ЯЁ][а-яё\-]{2,25}(?:\s+[А-ЯЁ]\.\s*[А-ЯЁ]\.|\s+[А-ЯЁ][а-яё]{2,20}(?:\s+[А-ЯЁ][а-яё]{3,25})?))"),
            QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kOrgIpRe, QStringLiteral("ОРГ"), 0, 74);

        // 2g. Foreign legal entities (Acme Engineering GmbH, Siemens AG, Beta Systems LLC)
        static const QRegularExpression kOrgForeignRe(
            QStringLiteral(R"(\b[A-Z][A-Za-z0-9&\-\.]{1,30}(?:\s+[A-Z][A-Za-z0-9&\-\.]{1,30}){0,4}\s+(?:LLC|Ltd\.?|Inc\.?|Corp\.?|GmbH|JSC|PJSC|CJSC|LLP|S\.A\.|B\.V\.)(?![A-Za-z]))"),
            QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kOrgForeignRe, QStringLiteral("ОРГ"), 0, 71);
    }

    // 3. Tax / Banking / Personal Requisites & Contacts
    if (mMaskOptions.maskRequisitesAndContacts) {
        // 3a. Combined ИНН/КПП 7701234567/770101001
        static const QRegularExpression kInnKppRe(
            QStringLiteral(R"(\b(?:ИНН|INN)\s*/\s*(?:КПП|KPP)[\s:№#=\-—\|\"\\]{0,8}(\d{10}(?:\d{2})?)\s*/\s*(\d{9})\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        {
            auto it = kInnKppRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                spans.append(MaskSpan{static_cast<int>(m.capturedStart(1)), static_cast<int>(m.capturedEnd(1)), QStringLiteral("ИНН"), 86});
                spans.append(MaskSpan{static_cast<int>(m.capturedStart(2)), static_cast<int>(m.capturedEnd(2)), QStringLiteral("КПП"), 86});
            }
        }

        // 3b. Individual requisites (supports ":", "№", "-", "—", "=", "|", "(...)", escaped JSON \"inn\":\"...\")
        static const QRegularExpression kInnRe(
            QStringLiteral(R"(\b(?:ИНН|INN)[\s:№#=\-—\|\(\)\"\\]{1,8}(\d{10}(?:\d{2})?)\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kInnRe, QStringLiteral("ИНН"), 1, 84);

        static const QRegularExpression kKppRe(
            QStringLiteral(R"(\b(?:КПП|KPP)[\s:№#=\-—\|\(\)\"\\]{1,8}(\d{9})\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kKppRe, QStringLiteral("КПП"), 1, 84);

        static const QRegularExpression kOgrnRe(
            QStringLiteral(R"(\b(?:ОГРНИП|ОГРН|OGRNIP|OGRN)[\s:№#=\-—\|\(\)\"\\]{1,8}(\d{13}(?:\d{2})?)\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kOgrnRe, QStringLiteral("ОГРН"), 1, 84);

        static const QRegularExpression kAccountRe(
            QStringLiteral(R"((?:р/сч\.?|р/с|р\.сч\.?|р\.с\.|к/сч\.?|к/с|к\.сч\.?|к\.с\.|кор/с|кор\.с\.|л/сч\.?|л/с|расч(?:[её]тн\w*|\.)\s*сч[её]т\w*|кор(?:р?\.|респондентск\w*)\s*сч[её]т\w*|лицев\w*\s+сч[её]т\w*|казначейск\w*\s+сч[её]т\w*|банковск\w*\s+сч[её]т\w*|\bЕКС\b)[\s:№#=\-—\|\(\)\"\\]{1,8}((?:\d[\s\-]?){19}\d)(?!\d))"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kAccountRe, QStringLiteral("СЧЕТ"), 1, 84);

        static const QRegularExpression kBikRe(
            QStringLiteral(R"(\b(?:БИК|BIK|BIC)[\s:№#=\-—\|\(\)\"\\]{1,8}(\d{9})\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kBikRe, QStringLiteral("БИК"), 1, 84);

        static const QRegularExpression kSnilsRe(
            QStringLiteral(R"(\b(?:СНИЛС|SNILS)[\s:№#=\-—\|\(\)\"\\]{1,8}(\d{3}[-\s]?\d{3}[-\s]?\d{3}[-\s]?\d{2})\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kSnilsRe, QStringLiteral("СНИЛС"), 1, 84);

        static const QRegularExpression kOkpoRe(
            QStringLiteral(R"(\b(?:ОКПО|OKPO)[\s:№#=\-—\|\(\)\"\\]{1,8}(\d{8}(?:\d{2})?)\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kOkpoRe, QStringLiteral("ОКПО"), 1, 80);

        static const QRegularExpression kPassportRe(
            QStringLiteral(R"((?:паспорт\w*|passport)[^0-9\r\n]{0,30}(\d{2}\s?\d{2}[\s,;]*(?:№|No\.?|N|#|номер|number)?[\s.:]*\d{6})\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kPassportRe, QStringLiteral("ПАСПОРТ"), 1, 82);

        static const QRegularExpression kCardRe(
            QStringLiteral(R"((?:карт[аыуе]|номер\s+карты|card)[^0-9\r\n]{0,18}(\d{4}[\s\-]?\d{4}[\s\-]?\d{4}[\s\-]?\d{4})\b)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kCardRe, QStringLiteral("КАРТА"), 1, 82);

        // 3b-2. The same numbers without a label next to them: table cells, lists, free text.
        static const QRegularExpression kLongNumberRe(QStringLiteral(R"((?<![\d.,/\-])\d{9,20}(?![\d]|[.,]\d))"));
        static const QRegularExpression kInnLabelRe(
            QStringLiteral(R"(ИНН|\bINN\b|Tax\s*(?:payer)?\s*ID|TIN\b|налогоплательщик)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        static const QRegularExpression kKppLabelRe(QStringLiteral("КПП|KPP"), QRegularExpression::CaseInsensitiveOption);
        const auto labelledNear = [this, &input](const QRegularExpression &label, qsizetype pos) {
            if (mTableHasRequisites && input.trimmed().size() <= 12) return true; // a cell of its own
            constexpr qsizetype kReach = 600; // a table header and several rows
            const qsizetype from = qMax<qsizetype>(0, pos - kReach);
            return label.match(input.mid(from, pos - from)).hasMatch();
        };
        for (auto it = kLongNumberRe.globalMatch(input); it.hasNext();) {
            const auto m = it.next();
            const QString d = m.captured(0);
            QString category;
            static const QRegularExpression kAccountShape(
                QStringLiteral("^(?:30[1-3]|40[1-8]|42[0-6]|0[1-3]\\d)\\d\\d(?:810|643|840|978|156)\\d{12}$"));
            static const QRegularExpression kKppShape(QStringLiteral("^\\d{4}(?:01|4[345]|50)\\d{3}$"));
            if (d.size() == 12 && isValidInn(d)) category = QStringLiteral("ИНН");
            else if (d.size() == 10 && isValidInn(d) && labelledNear(kInnLabelRe, m.capturedStart())) category = QStringLiteral("ИНН");
            else if (d.size() == 9 && kKppShape.match(d).hasMatch() && labelledNear(kKppLabelRe, m.capturedStart())) category = QStringLiteral("КПП");
            else if (isValidOgrn(d)) category = QStringLiteral("ОГРН");
            else if (d.size() == 20 && kAccountShape.match(d).hasMatch()) category = QStringLiteral("СЧЕТ");
            if (!category.isEmpty()) {
                spans.append(MaskSpan{static_cast<int>(m.capturedStart(0)), static_cast<int>(m.capturedEnd(0)), category, 80});
            }
        }
        static const QRegularExpression kSnilsShapeRe(QStringLiteral(R"((?<![\d\-])\d{3}-\d{3}-\d{3}[ \-]\d{2}(?![\d\-]))"));
        for (auto it = kSnilsShapeRe.globalMatch(input); it.hasNext();) {
            const auto m = it.next();
            if (!isValidSnils(digitsOf(m.captured(0)))) continue;
            spans.append(MaskSpan{static_cast<int>(m.capturedStart(0)), static_cast<int>(m.capturedEnd(0)), QStringLiteral("СНИЛС"), 80});
        }
        static const QRegularExpression kCardShapeRe(
            QStringLiteral(R"((?<![\d.,\-])[2-6]\d{3}([ \-]?)\d{4}\1\d{4}\1\d{4}(?![\d\-]|[.,]\d))"));
        for (auto it = kCardShapeRe.globalMatch(input); it.hasNext();) {
            const auto m = it.next();
            if (!isValidCardNumber(digitsOf(m.captured(0)))) continue;
            spans.append(MaskSpan{static_cast<int>(m.capturedStart(0)), static_cast<int>(m.capturedEnd(0)), QStringLiteral("КАРТА"), 80});
        }
        // Foreign phones. "+12 345 678 900" with groups of three only is an amount.
        static const QRegularExpression kPhoneForeignRe(
            QStringLiteral(R"((?<![\w+])\+(?!7\D)[1-9]\d{0,2}[ \-]\(?\d{2,4}\)?(?:[ \-]\d{2,8}){1,4}(?!\d))"));
        static const QRegularExpression kAmountRe(QStringLiteral(R"(^\+\d{1,3}(?: \d{3})+$)"));
        for (auto it = kPhoneForeignRe.globalMatch(input); it.hasNext();) {
            const auto m = it.next();
            const qsizetype count = digitsOf(m.captured(0)).size();
            if (count < 9 || count > 15 || kAmountRe.match(m.captured(0)).hasMatch()) continue;
            spans.append(MaskSpan{static_cast<int>(m.capturedStart(0)), static_cast<int>(m.capturedEnd(0)), QStringLiteral("ТЕЛ"), 78});
        }

        // 3c. Email addresses (ASCII + Cyrillic / .рф IDN)
        static const QRegularExpression kEmailRe(
            QStringLiteral(R"((?<![A-Za-zА-Яа-яЁё0-9._%+\-])([A-Za-zА-Яа-яЁё0-9._%+\-]+@[A-Za-zА-Яа-яЁё0-9.\-]+\.(?:[A-Za-z]{2,12}|рф|москва|рус|бел|укр))(?![A-Za-zА-Яа-яЁё0-9]))"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kEmailRe, QStringLiteral("EMAIL"), 1, 87);

        // 3d. Phone numbers: anchored (local/international/ext) + unanchored Russian +7 / validated 8-xxx
        static const QRegularExpression kPhoneAnchoredRe(
            QStringLiteral(R"((?:тел\.?|телефон\w*|моб\.?|факс|phone|tel\.?)\s*[:№#=\-—]?\s*((?:\+\d{1,3}[\s\-\.]?)?(?:\(\d{2,5}\)|\d{3,5})[\s\-\.]?\d{2,3}[\s\-\.]?\d{2}[\s\-\.]?\d{2}(?:\s*(?:доб\.?|вн\.?|ext\.?)\s*\d{1,6})?)(?!\d))"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kPhoneAnchoredRe, QStringLiteral("ТЕЛ"), 1, 83);

        static const QRegularExpression kPhoneRuRe(
            QStringLiteral(R"((?<!\d)((?:\+7\s*[\-\.]?\s*(?:\(\s*\d{3}\s*\)|\d{3})|8\s*(?:[\-\.]?\s*\(\s*\d{3}\s*\)|[\-\.\s]?(?:9\d{2}|49[589]|812|800|[348]\d{2})))\s*[\-\.\s]?\d{3}[\-\.\s]?\d{2}[\-\.\s]?\d{2})(?!\d))"));
        collectRegexSpans(kPhoneRuRe, QStringLiteral("ТЕЛ"), 1, 79);

        // The rest of a number at the very start of a text: a document read in parts was cut inside it.
        static const QRegularExpression kPhoneTailRe(
            QStringLiteral(R"(^((?:\d{0,3}\)\s*)?\d{3}-\d{2}-\d{2})(?![\d\-]))"));
        collectRegexSpans(kPhoneTailRe, QStringLiteral("ТЕЛ"), 1, 77);
    }

    // 4. Russian personal names / FIO
    if (mMaskOptions.maskPeople) {
        // 4a. Full 3-word Russian name with patronymic (Фамилия Имя Отчество)
        static const QRegularExpression kFio3PatronymicRe(
            QStringLiteral(R"((?<![А-Яа-яЁёA-Za-z])([А-ЯЁ][а-яё\-]{2,25}\s+[А-ЯЁ][а-яё]{2,20}\s+[А-ЯЁ][а-яё]{3,22}(?:ович|евич|ич|овна|евна|ична|инична|овича|евича|ича|овны|евны|овичу|евичу|овне|евне|овичем|евичем|овной|евной))(?![А-Яа-яЁё]))"),
            QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kFio3PatronymicRe, QStringLiteral("ФИО"), 1, 75);

        // 4b. Full 3-word Russian name (Имя Отчество Фамилия)
        static const QRegularExpression kFio3MiddlePatronymicRe(
            QStringLiteral(R"((?<![А-Яа-яЁёA-Za-z])([А-ЯЁ][а-яё]{2,20}\s+[А-ЯЁ][а-яё]{3,22}(?:ович|евич|ич|овна|евна|ична|инична|овича|евича|ича|овны|евны|овичу|евичу|овне|евне|овичем|евичем|овной|евной)\s+[А-ЯЁ][а-яё\-]{2,25})(?![А-Яа-яЁё]))"),
            QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kFio3MiddlePatronymicRe, QStringLiteral("ФИО"), 1, 75);

        // 4c. Surname + Initials (Ковалёв С.В. / Иванов И. И.)
        static const QRegularExpression kFioSurnameInitRe(
            QStringLiteral(R"((?<![А-Яа-яЁёA-Za-z])([А-ЯЁ][а-яё\-]{2,25})\s+([А-ЯЁ]\.\s*[А-ЯЁ]\.))"),
            QRegularExpression::UseUnicodePropertiesOption);
        {
            auto it = kFioSurnameInitRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                if (!isNonSurnameToken(m.captured(1))) {
                    spans.append(MaskSpan{static_cast<int>(m.capturedStart(0)),
                                          static_cast<int>(m.capturedEnd(0)),
                                          QStringLiteral("ФИО"),
                                          74});
                }
            }
        }

        // 4d. Initials + Surname (С.В. Ковалёв / И. И. Иванов)
        static const QRegularExpression kFioInitSurnameRe(
            QStringLiteral(R"((?<![А-Яа-яЁёA-Za-z])([А-ЯЁ]\.\s*[А-ЯЁ]\.)\s*([А-ЯЁ][а-яё\-]{2,25})(?![А-Яа-яЁё]))"),
            QRegularExpression::UseUnicodePropertiesOption);
        {
            auto it = kFioInitSurnameRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                if (!isNonSurnameToken(m.captured(2))) {
                    spans.append(MaskSpan{static_cast<int>(m.capturedStart(0)),
                                          static_cast<int>(m.capturedEnd(0)),
                                          QStringLiteral("ФИО"),
                                          74});
                }
            }
        }

        // 4d-2. Names in capitals, as in title blocks and forms
        static const QRegularExpression kFioUpperRe(
            QStringLiteral(R"((?<![А-Яа-яЁёA-Za-z])([А-ЯЁ][А-ЯЁ\-]{2,25}\s+[А-ЯЁ]{3,20}\s+[А-ЯЁ]{3,20}(?:ВИЧ|ЬИЧ|ВНА|ИЧНА)(?:А|У|ЕМ|Е)?|[А-ЯЁ][А-ЯЁ\-]{2,25}\s+[А-ЯЁ]{3,20}\s+[А-ЯЁ]{3,20}(?:ВН|ИЧН)(?:Ы|Е|У|ОЙ)|[А-ЯЁ][А-ЯЁ\-]{1,22}(?:ОВ|ЕВ|ЁВ|ИН|ЫН|ОВА|ЕВА|ЁВА|ИНА|ЫНА|СКИЙ|СКАЯ|ЦКИЙ|ЦКАЯ|ЕНКО|УК|ЮК)\s+[А-ЯЁ]\.\s*[А-ЯЁ]\.)(?![А-Яа-яЁё]))"),
            QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kFioUpperRe, QStringLiteral("ФИО"), 1, 74);

        // 4d-3. English names after a role or a title
        static const QRegularExpression kNameEnRe(
            QStringLiteral(R"(\b(?:(?:Chief\s+engineer|Project\s+(?:manager|engineer)|Engineer|Director|CEO|Contact\s+person|(?:Designed|Checked|Approved|Drawn|Prepared|Signed)\s+by)\s*[:\-—]\s*|(?:Designed|Checked|Approved|Drawn|Prepared|Signed)\s+by\s+|(?:Mr|Mrs|Ms|Dr)\.?\s+)([A-Z][a-z]+(?:\s+[A-Z]\.)?(?:\s+[A-Z][a-z]+(?:-[A-Z][a-z]+)?){0,2}))"));
        collectRegexSpans(kNameEnRe, QStringLiteral("ФИО"), 1, 74);

        // 4e. Role-anchored person (ГИП Ковалёв С.В., ГИП Иванов, Директор Петров Иван, Разработал Сидоров)
        static const QRegularExpression kFioRoleRe(
            QStringLiteral(R"(\b(?:ГИП|ГАП|Генеральн\w*\s+директор\w*|Ген\.\s*директор\w*|Директор\w*|Зам\.\s*директора|Главн\w*\s+инженер\w*|Разработал|Проверил|Н\.\s*контроль|Нормоконтроль|Утвердил|Согласовал|Подписант|Контактн\w*\s+лиц\w*|Исполнитель)\s*[:\-—=]?\s*([А-ЯЁ][а-яё\-]{2,25}(?:\s+[А-ЯЁ]\.\s*[А-ЯЁ]\.|\s+[А-ЯЁ][а-яё]{2,20}(?:\s+[А-ЯЁ][а-яё]{3,25})?)?))"),
            QRegularExpression::UseUnicodePropertiesOption);
        {
            auto it = kFioRoleRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                const QString cand = m.captured(1).trimmed();
                const QString firstWord = cand.section(QLatin1Char(' '), 0, 0);
                if (!isNonSurnameToken(firstWord)) {
                    spans.append(MaskSpan{static_cast<int>(m.capturedStart(1)),
                                          static_cast<int>(m.capturedEnd(1)),
                                          QStringLiteral("ФИО"),
                                          75});
                }
            }
        }
    }

    // 5. Contracts & Quoted Object/Project names
    if (mMaskOptions.maskProjectsAndContracts) {
        static const QRegularExpression kContractRe(
            QStringLiteral(R"(\b(?:договор\w*|контракт\w*|госконтракт\w*|доп\.\s*соглашени\w*)\s*(?:№|N|#)\s*([A-Za-zА-Яа-яЁё0-9][A-Za-zА-Яа-яЁё0-9/\.\-_]{1,35})(?![A-Za-zА-Яа-яЁё0-9/\-_]))"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kContractRe, QStringLiteral("ДОГОВОР"), 1, 76);

        // Without the sign the number must look like one: digits with "/" or "-".
        static const QRegularExpression kContractBareRe(
            QStringLiteral(R"(\b(?:(?:договор|контракт|госконтракт)[а-яё]*\s+(?=\S*\d)(?=\S*[/\-])(?!\d{1,2}-[а-яё])|contract\s*(?:No\.?|№|#|number)\s*(?=\S*\d))([A-Za-zА-Яа-яЁё0-9][A-Za-zА-Яа-яЁё0-9/.\-_]{2,35})(?<![.\-]))"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kContractBareRe, QStringLiteral("ДОГОВОР"), 1, 75);

        static const QRegularExpression kObjectQuotedRe(
            QStringLiteral(R"RE(\b(?:объект\w*|проект\w*|площадк\w*|комплекс\w*)\s*(?:[:\-—=]\s*)?(?:«([^»\r\n]{3,150})»|\\"([^"\\\r\n]{3,150})\\"|"([^"\r\n]{3,150})"|“([^”\r\n]{3,150})”|„([^“”\r\n]{3,150})[“”]))RE"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        {
            auto it = kObjectQuotedRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                for (int g = 1; g <= 5; ++g) {
                    const int gs = static_cast<int>(m.capturedStart(g));
                    const int gl = static_cast<int>(m.capturedLength(g));
                    if (gs >= 0 && gl >= 3) {
                        const QString inner = m.captured(g).trimmed();
                        if (!isGenericStopword(normalizeForSearch(inner))) {
                            spans.append(MaskSpan{gs, gs + gl, QStringLiteral("ПРОЕКТ"), 69});
                        }
                        break;
                    }
                }
            }
        }
    }

    // 6. Cadastral numbers, Postal/Physical Addresses & File/UNC Paths
    if (mMaskOptions.maskAddressesAndPaths) {
        static const QRegularExpression kCadastralRe(
            QStringLiteral(R"((?<!\d)(\d{2}:\d{2}:\d{6,7}:\d{1,6})(?!\d))"));
        collectRegexSpans(kCadastralRe, QStringLiteral("КАДАСТР"), 1, 83);

        auto addAddressSpan = [&](int gs, int ge, int prio) {
            if (ge <= gs) return;
            const QString slice = input.mid(gs, ge - gs);
            // Cut before a new sentence (e.g. "...корп. 2. Договор..." or "...Москвы. Файлы...")
            static const QRegularExpression kSentenceBreakRe(
                QStringLiteral(R"((?:\d|[а-яё]{5,})\.\s+[А-ЯЁA-Z])"),
                QRegularExpression::UseUnicodePropertiesOption);
            const auto sb = kSentenceBreakRe.match(slice);
            if (sb.hasMatch()) {
                const int dotPos = slice.indexOf(QLatin1Char('.'), static_cast<int>(sb.capturedStart(0)));
                if (dotPos > 6) {
                    ge = gs + dotPos;
                }
            }
            while (ge > gs) {
                const QChar last = input.at(ge - 1);
                if (last.isSpace() || last == QLatin1Char('.') || last == QLatin1Char(',') ||
                    last == QLatin1Char(';') || last == QLatin1Char(':')) {
                    --ge;
                } else {
                    break;
                }
            }
            if (ge - gs >= 8) {
                spans.append(MaskSpan{gs, ge, QStringLiteral("АДРЕС"), prio});
            }
        };

        static const QRegularExpression kAddrPostalRe(
            QStringLiteral(R"(\b(\d{6},\s*(?:Россия|РФ|г\.|г\s+|обл\.|область|край|респ\.|ул\.|улица|пр-т|проспект|шоссе|ш\.|пер\.|бул\.|пл\.)[^\r\n;\"()]{6,180}))"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        {
            auto it = kAddrPostalRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                addAddressSpan(static_cast<int>(m.capturedStart(1)), static_cast<int>(m.capturedEnd(1)), 76);
            }
        }

        static const QRegularExpression kAddrStreetRe(
            QStringLiteral(R"(((?:(?:г\.|гор\.)\s*[А-ЯЁ][а-яё\-]{2,25},?\s*)?(?:ул\.|улица|пр-т|проспект|пр-д|проезд|пер\.|переулок|бул\.|бульвар|наб\.|набережная|ш\.|шоссе|пл\.|площадь)\s+[А-ЯЁ0-9][а-яёА-ЯЁ0-9\.\-\s]{2,50},?\s*(?:д\.|дом|вл\.|зд\.|корп\.|к\.|стр\.)\s*\d+[а-яА-ЯёЁ0-9/\-]*(?:\s*,?\s*(?:корп\.|к\.|стр\.|лит\.|оф\.|пом\.|кв\.|эт\.)\s*[а-яА-ЯёЁ0-9/\-]+){0,4}))"),
            QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kAddrStreetRe, QStringLiteral("АДРЕС"), 1, 75);

        // The name before the kind of street: "Малый Козихинский пер., д. 4"
        static const QRegularExpression kAddrReverseRe(
            QStringLiteral(R"((?<![А-Яа-яЁё])((?:[А-ЯЁ][а-яё\-]{2,25},\s*)?(?:[А-ЯЁ0-9][а-яё0-9\-]{1,25}\s+){1,3}(?:ул|пер|пр-т|просп|пр-д|бул|б-р|наб|ш|пл|улица|переулок|проспект|проезд|бульвар|набережная|шоссе|площадь)\.?,\s*(?:д\.|дом|вл\.|зд\.|стр\.)\s*\d+[а-яА-Я0-9/\-]*(?:\s*,?\s*(?:корп\.|к\.|стр\.|лит\.|оф\.|пом\.|кв\.)\s*[а-яА-ЯёЁ0-9/\-]+){0,4}))"),
            QRegularExpression::UseUnicodePropertiesOption);
        collectRegexSpans(kAddrReverseRe, QStringLiteral("АДРЕС"), 1, 75);

        static const QRegularExpression kAddrAnchoredRe(
            QStringLiteral(R"((?:юридическ\w*\s+адрес|фактическ\w*\s+адрес|почтов\w*\s+адрес|адрес\s+объекта|адрес\s+участка|адрес\s+строительства)\s*[:\-—]\s*([^\r\n;\"()]{8,180}))"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        {
            auto it = kAddrAnchoredRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                addAddressSpan(static_cast<int>(m.capturedStart(1)), static_cast<int>(m.capturedEnd(1)), 74);
            }
        }

        auto addPathSpan = [&](int gs, int ge, int prio) {
            while (ge > gs) {
                const QChar last = input.at(ge - 1);
                if (last == QLatin1Char('.') || last == QLatin1Char(',') || last == QLatin1Char(';') ||
                    last == QLatin1Char(':') || last == QLatin1Char(')') || last == QLatin1Char(']') ||
                    last == QLatin1Char('}') || last == QLatin1Char('\\')) {
                    --ge;
                } else {
                    break;
                }
            }
            if (ge - gs < 4) return;
            const QString matched = input.mid(gs, ge - gs);
            const int extOff = findSafeExtensionOffset(matched);
            const int maskEnd = (extOff > 0) ? (gs + extOff) : ge;
            if (maskEnd > gs) {
                spans.append(MaskSpan{gs, maskEnd, QStringLiteral("ПУТЬ"), prio});
            }
        };

        // Windows drive paths (C:\Users\..., C:/Projects/..., C:\\Users\\...) — never match URL schemes (a://)
        static const QRegularExpression kWinPathRe(
            QStringLiteral(R"((?<![A-Za-z0-9_:/\\])([A-Za-z]:(?!//)(?:\\{1,2}|/)[^\r\n\"'<>|\*\?\[\]]{2,260}))"));
        {
            auto it = kWinPathRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                addPathSpan(static_cast<int>(m.capturedStart(1)), static_cast<int>(m.capturedEnd(1)), 79);
            }
        }

        // UNC network paths (\\fileserver\share\... or JSON-escaped \\\\fileserver\\share\\...)
        static const QRegularExpression kUncPathRe(
            QStringLiteral(R"((?<!\\)(?:\\{2}|\\{4})([A-Za-z0-9_.\-]{2,64}(?:\\{1,2}[^\r\n\"'<>|\*\?\[\]\s]{1,120})+))"));
        {
            auto it = kUncPathRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                addPathSpan(static_cast<int>(m.capturedStart(0)), static_cast<int>(m.capturedEnd(0)), 79);
            }
        }

        // Home folders and mounted disks on Linux and macOS
        static const QRegularExpression kUnixPathRe(
            QStringLiteral(R"((?<![\w:/.\\])(/(?:home|Users|root|mnt|media|srv)/[^\s\"'<>|*?\[\]]{2,260}))"),
            QRegularExpression::UseUnicodePropertiesOption);
        for (auto it = kUnixPathRe.globalMatch(input); it.hasNext();) {
            const auto m = it.next();
            addPathSpan(static_cast<int>(m.capturedStart(1)), static_cast<int>(m.capturedEnd(1)), 79);
        }

        // Attached local filename context line from chat UI: "(имя: Секрет_ПЗ.docx, расширение: ...)"
        static const QRegularExpression kAttachFileNameRe(
            QStringLiteral(R"(\(имя:\s*([^\r\n,\)]{3,160})(?=,|\)))"),
            QRegularExpression::UseUnicodePropertiesOption);
        {
            auto it = kAttachFileNameRe.globalMatch(input);
            while (it.hasNext()) {
                const auto m = it.next();
                addPathSpan(static_cast<int>(m.capturedStart(1)), static_cast<int>(m.capturedEnd(1)), 78);
            }
        }
    }

    // 7. Keys and passwords leave the computer under no settings
    static const QRegularExpression kKnownKeyRe(
        QStringLiteral(R"((-----BEGIN [A-Z ]*PRIVATE KEY-----[\s\S]*?(?:-----END [A-Z ]*PRIVATE KEY-----|$)|(?<![A-Za-z0-9])(?:sk-[A-Za-z0-9_\-]{16,}|(?:AKIA|ASIA)[0-9A-Z]{16}|gh[pousr]_[A-Za-z0-9]{30,}|github_pat_\w{20,}|glpat-[\w\-]{20,}|xox[abprs]-[\w\-]{10,}|AIza[\w\-]{30,}|eyJ[\w\-]{8,}\.[\w\-]{4,}\.[\w\-]{4,})(?![A-Za-z0-9])))"));
    collectRegexSpans(kKnownKeyRe, QStringLiteral("КОНФИД"), 1, 95);
    static const QRegularExpression kNamedSecretRe(
        QStringLiteral(R"((?:(?:парол[ья]|password|passwd|\bpwd|api[_\- ]?key|client[_\- ]?secret|access[_\- ]?token|refresh[_\- ]?token|токен|ключ\s+api)\\?[\"']?\s*[:=]\s*\\?[\"']?|\bBearer\s+)([^\s\"',;\\\[\]]{6,}))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    collectRegexSpans(kNamedSecretRe, QStringLiteral("КОНФИД"), 1, 90);

    if (spans.isEmpty()) {
        if (replacementsOut) *replacementsOut = 0;
        return input;
    }

    // Phase 2: Resolve overlapping spans cleanly (no nested placeholders, longest/highest-priority wins)
    std::sort(spans.begin(), spans.end(), [](const MaskSpan &a, const MaskSpan &b) {
        if (a.start != b.start) return a.start < b.start;
        // Protected pass-through spans (priority 1000) always win at the same start
        const bool aProt = a.category.isEmpty();
        const bool bProt = b.category.isEmpty();
        if (aProt != bProt) return aProt;
        const int aLen = a.end - a.start;
        const int bLen = b.end - b.start;
        if (aLen != bLen) return aLen > bLen;
        return a.priority > b.priority;
    });

    QVector<MaskSpan> selected;
    selected.reserve(spans.size());
    for (const MaskSpan &sp : spans) {
        if (sp.start >= sp.end) continue;
        if (selected.isEmpty()) {
            selected.append(sp);
            continue;
        }
        const MaskSpan &prev = selected.last();
        if (sp.start >= prev.end) {
            selected.append(sp);
            continue;
        }
        // Overlap: never override a protected pass-through span
        if (prev.category.isEmpty()) {
            continue;
        }
        // If the new span is a protected pass-through span, drop the overlapping regular span
        if (sp.category.isEmpty()) {
            selected.last() = sp;
            continue;
        }
        // Otherwise keep whichever span is strictly longer (or equal length with higher priority)
        const int prevLen = prev.end - prev.start;
        const int curLen = sp.end - sp.start;
        if (curLen > prevLen || (curLen == prevLen && sp.priority > prev.priority)) {
            // Only replace prev if sp does not collide with the span before prev
            if (selected.size() < 2 || sp.start >= selected[selected.size() - 2].end) {
                selected.last() = sp;
            }
        }
    }

    // Phase 3: Single left-to-right string rebuild
    QString out;
    out.reserve(input.size() + 32);
    int cursor = 0;
    int count = 0;
    for (const MaskSpan &sp : selected) {
        if (sp.start > cursor) {
            out.append(QStringView(input).mid(cursor, sp.start - cursor));
        }
        if (sp.category.isEmpty()) {
            out.append(QStringView(input).mid(sp.start, sp.end - sp.start));
        } else {
            const QString orig = input.mid(sp.start, sp.end - sp.start);
            out.append(internPlaceholder(sp.category, orig));
            ++count;
        }
        cursor = sp.end;
    }
    if (cursor < input.size()) {
        out.append(QStringView(input).mid(cursor));
    }

    // If new organization core aliases were learned during this pass, do one follow-up pass so
    // subsequent bare mentions within the SAME message (e.g. compaction prompt) are caught too!
    if (allowAliasFollowup && mLearnedOrgAliases.size() > learnedBefore) {
        int extra = 0;
        out = maskTextInternal(out, customTerms, &extra, false);
        count += extra;
    }

    if (replacementsOut) *replacementsOut = count;
    return out;
}

QString AiDlpVault::unmaskText(const QString &input) const
{
    if (input.isEmpty() || mTokenToOriginal.isEmpty() || !input.contains(QLatin1Char('['))) {
        return input;
    }

    QString current = input;
    // Multi-pass (max 3 iterations) guarantees full unwinding even if an LLM or legacy text nested tokens
    for (int pass = 0; pass < 3; ++pass) {
        if (!current.contains(QLatin1Char('['))) break;

        QString next;
        next.reserve(current.size() + 64);
        int lastEnd = 0;
        bool replacedAny = false;

        auto it = placeholderTokenRegex().globalMatch(current);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString canonTag = canonicalizePlaceholderTag(m.captured(1));
            if (canonTag.isEmpty()) continue;

            const int idx = m.captured(2).toInt();
            const QString canonTok = QStringLiteral("[%1_%2]").arg(canonTag).arg(idx);
            auto found = mTokenToOriginal.constFind(canonTok);
            if (found == mTokenToOriginal.constEnd()) continue;

            next.append(QStringView(current).mid(lastEnd, m.capturedStart(0) - lastEnd));
            next.append(found.value());
            lastEnd = static_cast<int>(m.capturedEnd(0));
            replacedAny = true;
        }

        if (!replacedAny) {
            break;
        }
        next.append(QStringView(current).mid(lastEnd));
        current = std::move(next);
    }
    return current;
}

QJsonValue AiDlpVault::maskJsonValue(const QJsonValue &val,
                                     const QStringList &customTerms,
                                     int *replacementsOut,
                                     const QString &parentKey)
{
    const QString keyLow = parentKey.toLower();

    // In a table the header with "ИНН" and the number are different strings.
    if (!mTableChecked && (val.isArray() || val.isObject())) {
        static const QRegularExpression kLabel(QStringLiteral(R"(ИНН|КПП|\bINN\b|\bKPP\b|Tax\s*ID)"),
                                               QRegularExpression::CaseInsensitiveOption |
                                                   QRegularExpression::UseUnicodePropertiesOption);
        const QByteArray json = val.isArray() ? QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact)
                                              : QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact);
        mTableHasRequisites = kLabel.match(QString::fromUtf8(json)).hasMatch();
        mTableChecked = true;
        const QJsonValue out = maskJsonValue(val, customTerms, replacementsOut, parentKey);
        mTableChecked = mTableHasRequisites = false;
        return out;
    }

    // Handle numeric JSON requisite columns (e.g. SQL returning integer INN/KPP/OGRN/BIK)
    if (val.isDouble() && mMaskOptions.maskRequisitesAndContacts) {
        const double d = val.toDouble();
        if (d > 1000000.0 && d == static_cast<double>(static_cast<qint64>(d))) {
            const QString numStr = QString::number(static_cast<qint64>(d));
            QString cat;
            if ((keyLow == QLatin1String("inn") || keyLow.endsWith(QLatin1String("_inn"))) &&
                (numStr.size() == 10 || numStr.size() == 12)) {
                cat = QStringLiteral("ИНН");
            } else if ((keyLow == QLatin1String("kpp") || keyLow.endsWith(QLatin1String("_kpp"))) &&
                       numStr.size() == 9) {
                cat = QStringLiteral("КПП");
            } else if ((keyLow == QLatin1String("ogrn") || keyLow == QLatin1String("ogrnip")) &&
                       (numStr.size() == 13 || numStr.size() == 15)) {
                cat = QStringLiteral("ОГРН");
            } else if ((keyLow == QLatin1String("bik") || keyLow == QLatin1String("bic")) &&
                       numStr.size() == 9) {
                cat = QStringLiteral("БИК");
            } else if (keyLow == QLatin1String("okpo") && (numStr.size() == 8 || numStr.size() == 10)) {
                cat = QStringLiteral("ОКПО");
            }
            if (!cat.isEmpty()) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(cat, numStr);
            }
        }
        return val;
    }

    if (val.isString()) {
        if (shouldSkipJsonKeyForMasking(parentKey)) {
            return val;
        }
        const QString s = val.toString();
        const QString trimmed = s.trimmed();
        if (trimmed.isEmpty()) {
            return val;
        }
        if (trimmed.size() != s.size()) { // unmasking must give back the spaces around the value too
            const qsizetype at = s.indexOf(trimmed);
            return s.left(at) + maskJsonValue(trimmed, customTerms, replacementsOut, parentKey).toString() +
                   s.mid(at + trimmed.size());
        }

        // Key-aware direct masking for VProject structured database columns (values without inline Russian labels!)
        if (mMaskOptions.maskRequisitesAndContacts) {
            const QString digs = digitsOnly(trimmed);
            if ((keyLow == QLatin1String("inn") || keyLow.endsWith(QLatin1String("_inn"))) &&
                (digs.size() == 10 || digs.size() == 12) && trimmed.size() <= 16) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(QStringLiteral("ИНН"), trimmed);
            }
            if ((keyLow == QLatin1String("kpp") || keyLow.endsWith(QLatin1String("_kpp"))) &&
                digs.size() == 9 && trimmed.size() <= 14) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(QStringLiteral("КПП"), trimmed);
            }
            if ((keyLow == QLatin1String("ogrn") || keyLow == QLatin1String("ogrnip") ||
                 keyLow.endsWith(QLatin1String("_ogrn"))) &&
                (digs.size() == 13 || digs.size() == 15) && trimmed.size() <= 20) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(QStringLiteral("ОГРН"), trimmed);
            }
            if ((keyLow == QLatin1String("bik") || keyLow == QLatin1String("bic")) &&
                digs.size() == 9 && trimmed.size() <= 14) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(QStringLiteral("БИК"), trimmed);
            }
            if ((keyLow == QLatin1String("rs") || keyLow == QLatin1String("ks") ||
                 keyLow == QLatin1String("r_s") || keyLow == QLatin1String("k_s") ||
                 keyLow == QLatin1String("account") || keyLow == QLatin1String("bank_account") ||
                 keyLow == QLatin1String("corr_account") || keyLow == QLatin1String("settlement_account")) &&
                digs.size() == 20 && trimmed.size() <= 30) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(QStringLiteral("СЧЕТ"), trimmed);
            }
            if (keyLow == QLatin1String("snils") && digs.size() == 11 && trimmed.size() <= 18) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(QStringLiteral("СНИЛС"), trimmed);
            }
            if (keyLow == QLatin1String("okpo") && (digs.size() == 8 || digs.size() == 10) && trimmed.size() <= 14) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(QStringLiteral("ОКПО"), trimmed);
            }
            if ((keyLow == QLatin1String("phone") || keyLow == QLatin1String("phone1") ||
                 keyLow == QLatin1String("phone2") || keyLow == QLatin1String("phone3") ||
                 keyLow == QLatin1String("tel") || keyLow == QLatin1String("tel1") ||
                 keyLow == QLatin1String("tel2") || keyLow == QLatin1String("tel_mob") ||
                 keyLow == QLatin1String("mobile") || keyLow == QLatin1String("fax")) &&
                digs.size() >= 5 && trimmed.size() <= 40) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(QStringLiteral("ТЕЛ"), trimmed);
            }
            if ((keyLow == QLatin1String("email") || keyLow == QLatin1String("e_mail") ||
                 keyLow == QLatin1String("priv_email") || keyLow == QLatin1String("sender_email") ||
                 keyLow == QLatin1String("from_email")) &&
                trimmed.contains(QLatin1Char('@'))) {
                if (replacementsOut) *replacementsOut += 1;
                return internPlaceholder(QStringLiteral("EMAIL"), trimmed);
            }
        }

        if (mMaskOptions.maskOrganizations) {
            if (keyLow == QLatin1String("customer") || keyLow == QLatin1String("customer_name") ||
                keyLow == QLatin1String("cust_shortname") || keyLow == QLatin1String("contractor_name") ||
                keyLow == QLatin1String("subcontractor_name") || keyLow == QLatin1String("organization") ||
                keyLow == QLatin1String("tu_body") || keyLow == QLatin1String("tu_body_name") ||
                keyLow == QLatin1String("approving_body") || keyLow == QLatin1String("approving_body_name") ||
                keyLow == QLatin1String("company")) {
                if (!containsDlpPlaceholder(trimmed) && !isGenericStopword(normalizeForSearch(trimmed))) {
                    if (replacementsOut) *replacementsOut += 1;
                    return internPlaceholder(QStringLiteral("ОРГ"), trimmed);
                }
            }
        }

        if (mMaskOptions.maskPeople) {
            if (keyLow == QLatin1String("gip") || keyLow == QLatin1String("cust_person") ||
                keyLow == QLatin1String("res_user_name") || keyLow == QLatin1String("full_name") ||
                keyLow == QLatin1String("long_name") || keyLow == QLatin1String("fio") ||
                keyLow == QLatin1String("fio_d") || keyLow == QLatin1String("signatory") ||
                keyLow == QLatin1String("updated_by") || keyLow == QLatin1String("project_knowledge_updated_by")) {
                if (!containsDlpPlaceholder(trimmed) && !isGenericStopword(normalizeForSearch(trimmed))) {
                    if (replacementsOut) *replacementsOut += 1;
                    return internPlaceholder(QStringLiteral("ФИО"), trimmed);
                }
            }
            if (keyLow == QLatin1String("login") || keyLow == QLatin1String("web_login") ||
                keyLow == QLatin1String("edit_user") || keyLow == QLatin1String("res_user") ||
                keyLow == QLatin1String("res_user2") || keyLow == QLatin1String("executor") ||
                keyLow == QLatin1String("single_executor") || keyLow == QLatin1String("initiator") ||
                keyLow == QLatin1String("deluser") || keyLow == QLatin1String("cr_user") ||
                keyLow == QLatin1String("end_user")) {
                if (!containsDlpPlaceholder(trimmed) && !isGenericStopword(normalizeForSearch(trimmed))) {
                    if (replacementsOut) *replacementsOut += 1;
                    return internPlaceholder(QStringLiteral("ЛОГИН"), trimmed);
                }
            }
        }

        if (mMaskOptions.maskProjectsAndContracts) {
            if (keyLow == QLatin1String("project_name") || keyLow == QLatin1String("project_short_name") ||
                keyLow == QLatin1String("project_full_name") || keyLow == QLatin1String("full_short_name") ||
                keyLow == QLatin1String("object_name") || keyLow == QLatin1String("short_num") ||
                keyLow == QLatin1String("code_template")) {
                if (!containsDlpPlaceholder(trimmed) && !isGenericStopword(normalizeForSearch(trimmed))) {
                    if (replacementsOut) *replacementsOut += 1;
                    return internPlaceholder(QStringLiteral("ПРОЕКТ"), trimmed);
                }
            }
            if (keyLow == QLatin1String("contract") || keyLow == QLatin1String("contract_num") ||
                keyLow == QLatin1String("contract_number")) {
                if (!containsDlpPlaceholder(trimmed) && !isGenericStopword(normalizeForSearch(trimmed))) {
                    if (replacementsOut) *replacementsOut += 1;
                    return internPlaceholder(QStringLiteral("ДОГОВОР"), trimmed);
                }
            }
        }

        if (mMaskOptions.maskAddressesAndPaths) {
            if (keyLow == QLatin1String("addr") || keyLow == QLatin1String("address") ||
                keyLow == QLatin1String("legal_address") || keyLow == QLatin1String("fact_address") ||
                keyLow == QLatin1String("object_address")) {
                if (!containsDlpPlaceholder(trimmed)) {
                    if (replacementsOut) *replacementsOut += 1;
                    return internPlaceholder(QStringLiteral("АДРЕС"), trimmed);
                }
            }
            if (keyLow == QLatin1String("cadastral") || keyLow == QLatin1String("cadastral_number") ||
                keyLow == QLatin1String("cad_num")) {
                if (!containsDlpPlaceholder(trimmed)) {
                    if (replacementsOut) *replacementsOut += 1;
                    return internPlaceholder(QStringLiteral("КАДАСТР"), trimmed);
                }
            }
            if (isPathJsonKey(keyLow)) {
                return maskFilePathPreservingExtension(s, replacementsOut);
            }
        }

        int c = 0;
        const QString masked = maskText(s, customTerms, &c);
        if (replacementsOut) *replacementsOut += c;
        return masked;
    }

    if (val.isArray()) {
        QJsonArray out;
        const QJsonArray arr = val.toArray();
        for (const QJsonValue &el : arr) {
            out.append(maskJsonValue(el, customTerms, replacementsOut, parentKey));
        }
        return out;
    }

    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        QJsonObject out;

        // Detect object record context so generic keys like "name"/"short_name"/"prop_value" are masked accurately
        const bool isCustomerRec = (keyLow == QLatin1String("customers") ||
                                    keyLow == QLatin1String("organizations") ||
                                    obj.contains(QLatin1String("is_client")) ||
                                    obj.contains(QLatin1String("is_provider")) ||
                                    obj.value(QLatin1String("target_type")).toString() == QLatin1String("organization"));
        const bool isUserRec = (keyLow == QLatin1String("users") ||
                                keyLow == QLatin1String("current_user") ||
                                keyLow == QLatin1String("resolution_receivers") ||
                                keyLow == QLatin1String("implementers") ||
                                obj.contains(QLatin1String("is_gip")) ||
                                obj.contains(QLatin1String("login")) ||
                                obj.value(QLatin1String("target_type")).toString() == QLatin1String("user"));
        const bool isProjectRec = (keyLow == QLatin1String("projects") ||
                                   keyLow == QLatin1String("subprojects") ||
                                   obj.value(QLatin1String("type")).toString() == QLatin1String("project") ||
                                   obj.contains(QLatin1String("id_tree_name")));

        // Key-Value records (v_proj_prop: prop_name + prop_value/default_value; v_custdata: bmtitle/bmname + bmvalue)
        QString kvSemanticCat;
        if (obj.contains(QLatin1String("prop_name"))) {
            kvSemanticCat = categoryFromSemanticLabel(obj.value(QLatin1String("prop_name")).toString(), mMaskOptions);
            if (kvSemanticCat.isEmpty() && obj.contains(QLatin1String("purpose_name"))) {
                kvSemanticCat = categoryFromSemanticLabel(obj.value(QLatin1String("purpose_name")).toString(), mMaskOptions);
            }
        } else if (obj.contains(QLatin1String("bmtitle")) || obj.contains(QLatin1String("bmname"))) {
            kvSemanticCat = categoryFromSemanticLabel(obj.value(QLatin1String("bmtitle")).toString(), mMaskOptions);
            if (kvSemanticCat.isEmpty()) {
                kvSemanticCat = categoryFromSemanticLabel(obj.value(QLatin1String("bmname")).toString(), mMaskOptions);
            }
        }

        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            const QString k = it.key();
            const QString kLow = k.toLower();
            const QJsonValue &v = it.value();

            if (!kvSemanticCat.isEmpty() && v.isString() &&
                (kLow == QLatin1String("prop_value") || kLow == QLatin1String("default_value") ||
                 kLow == QLatin1String("bmvalue") || kLow == QLatin1String("value"))) {
                const QString trimmed = v.toString().trimmed();
                if (!trimmed.isEmpty() && !containsDlpPlaceholder(trimmed)) {
                    if (replacementsOut) *replacementsOut += 1;
                    out.insert(k, internPlaceholder(kvSemanticCat, trimmed));
                    continue;
                }
            }

            if (isCustomerRec && mMaskOptions.maskOrganizations && v.isString() &&
                (kLow == QLatin1String("name") || kLow == QLatin1String("short_name") ||
                 kLow == QLatin1String("shortname") || kLow == QLatin1String("target_name"))) {
                const QString trimmed = v.toString().trimmed();
                if (!trimmed.isEmpty() && !containsDlpPlaceholder(trimmed) &&
                    !isGenericStopword(normalizeForSearch(trimmed))) {
                    if (replacementsOut) *replacementsOut += 1;
                    out.insert(k, internPlaceholder(QStringLiteral("ОРГ"), trimmed));
                    continue;
                }
            }

            if (isUserRec && mMaskOptions.maskPeople && v.isString() &&
                (kLow == QLatin1String("name") || kLow == QLatin1String("target_name"))) {
                const QString trimmed = v.toString().trimmed();
                if (!trimmed.isEmpty() && !containsDlpPlaceholder(trimmed) &&
                    !isGenericStopword(normalizeForSearch(trimmed))) {
                    if (replacementsOut) *replacementsOut += 1;
                    out.insert(k, internPlaceholder(QStringLiteral("ФИО"), trimmed));
                    continue;
                }
            }

            if (isProjectRec && mMaskOptions.maskProjectsAndContracts && v.isString() &&
                (kLow == QLatin1String("name") || kLow == QLatin1String("short_name"))) {
                const QString trimmed = v.toString().trimmed();
                if (!trimmed.isEmpty() && !containsDlpPlaceholder(trimmed) &&
                    !isGenericStopword(normalizeForSearch(trimmed))) {
                    if (replacementsOut) *replacementsOut += 1;
                    out.insert(k, internPlaceholder(QStringLiteral("ПРОЕКТ"), trimmed));
                    continue;
                }
            }

            out.insert(k, maskJsonValue(v, customTerms, replacementsOut, k));
        }
        return out;
    }

    return val;
}

QJsonValue AiDlpVault::unmaskJsonValue(const QJsonValue &val) const
{
    if (mTokenToOriginal.isEmpty()) return val;
    if (val.isString()) {
        return unmaskText(val.toString());
    }
    if (val.isArray()) {
        QJsonArray out;
        const QJsonArray arr = val.toArray();
        for (const QJsonValue &el : arr) {
            out.append(unmaskJsonValue(el));
        }
        return out;
    }
    if (val.isObject()) {
        QJsonObject out;
        const QJsonObject obj = val.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            out.insert(it.key(), unmaskJsonValue(it.value()));
        }
        return out;
    }
    return val;
}

QJsonArray AiDlpVault::prepareOutboundMessages(const QJsonArray &messages,
                                               bool applyMasking,
                                               bool blockVisionImages,
                                               const QStringList &customTerms,
                                               AiOutboundTransformStats *statsOut)
{
    AiOutboundTransformStats st;
    st.maskingApplied = applyMasking;
    st.visionBlocked = blockVisionImages;

    if (!applyMasking && !blockVisionImages) {
        // Still count outbound images for metadata audit log
        for (const QJsonValue &mv : messages) {
            const QJsonValue cv = mv.toObject().value("content");
            if (cv.isArray()) {
                for (const QJsonValue &bv : cv.toArray()) {
                    if (bv.toObject().value("type").toString() == QLatin1String("image_url")) {
                        st.imagesSent++;
                    }
                }
            }
        }
        if (statsOut) *statsOut = st;
        return messages;
    }

    QJsonArray out;
    for (int i = 0; i < messages.size(); ++i) {
        QJsonObject msg = messages[i].toObject();
        const QString role = msg.value("role").toString();

        // Mask custom/sensitive data in system prompts too, THEN append DLP placeholder preservation reminder
        if (role == QLatin1String("system")) {
            if (applyMasking) {
                QString sysTxt = msg.value("content").toString();
                if (mMaskOptions.maskSystemMessages && !sysTxt.isEmpty()) {
                    ensureCatalogIndexCompiled(customTerms);
                    if (mSysCacheValid &&
                        mSysCacheCatalogGen == mCatalogGeneration &&
                        mSysCacheOptions == mMaskOptions &&
                        mSysCacheCustomTerms == customTerms &&
                        mSysCacheRaw == sysTxt) {
                        sysTxt = mSysCacheMasked;
                        st.maskedOccurrences += mSysCacheHits;
                    } else {
                        const QString rawSys = sysTxt;
                        int c = 0;
                        sysTxt = maskText(rawSys, customTerms, &c);
                        st.maskedOccurrences += c;
                        mSysCacheValid = true;
                        mSysCacheCatalogGen = mCatalogGeneration;
                        mSysCacheOptions = mMaskOptions;
                        mSysCacheCustomTerms = customTerms;
                        mSysCacheRaw = rawSys;
                        mSysCacheMasked = sysTxt;
                        mSysCacheHits = c;
                    }
                }
                if (!sysTxt.contains(QStringLiteral("[ПОЛИТИКА КОНФИДЕНЦИАЛЬНОСТИ]"))) {
                    sysTxt += QStringLiteral(
                        "\n\n[ПОЛИТИКА КОНФИДЕНЦИАЛЬНОСТИ]: В данных могут встречаться обезличенные метки вида "
                        "[ОРГ_1], [ФИО_1], [ЛОГИН_1], [ПРОЕКТ_1], [ДОГОВОР_1], [ИНН_1], [КПП_1], [ОГРН_1], "
                        "[СЧЕТ_1], [БИК_1], [СНИЛС_1], [ОКПО_1], [АДРЕС_1], [КАДАСТР_1], [ПУТЬ_1], "
                        "[EMAIL_1], [ТЕЛ_1], [КОНФИД_1]. "
                        "Сохраняй эти метки ДОСЛОВНО без изменений (клиент автоматически подставит реальные значения локально). "
                        "НИКОГДА не передавай эти метки и конфиденциальные данные в web_search / search_web_images / fetch_web_page.");
                }
                msg.insert("content", sysTxt);
            }
            out.append(msg);
            continue;
        }

        // Handle content (string or multimodal array)
        const QJsonValue contentVal = msg.value("content");
        if (contentVal.isString()) {
            QString txt = contentVal.toString();
            if (applyMasking && !txt.isEmpty()) {
                if (role == QLatin1String("tool")) {
                    QJsonParseError pe{};
                    const QJsonDocument td = QJsonDocument::fromJson(txt.toUtf8(), &pe);
                    if (pe.error == QJsonParseError::NoError && (td.isObject() || td.isArray())) {
                        const QJsonValue mv = td.isObject()
                            ? maskJsonValue(td.object(), customTerms, &st.maskedOccurrences)
                            : maskJsonValue(td.array(), customTerms, &st.maskedOccurrences);
                        const QJsonDocument outDoc = mv.isObject() ? QJsonDocument(mv.toObject()) : QJsonDocument(mv.toArray());
                        txt = QString::fromUtf8(outDoc.toJson(QJsonDocument::Compact));
                    } else {
                        int c = 0;
                        txt = maskText(txt, customTerms, &c);
                        st.maskedOccurrences += c;
                    }
                } else {
                    int c = 0;
                    txt = maskText(txt, customTerms, &c);
                    st.maskedOccurrences += c;
                }
            }
            msg.insert("content", txt);
        } else if (contentVal.isArray()) {
            QJsonArray newParts;
            const QJsonArray parts = contentVal.toArray();
            for (const QJsonValue &pv : parts) {
                QJsonObject part = pv.toObject();
                const QString ptype = part.value("type").toString();
                if (ptype == QLatin1String("image_url")) {
                    if (blockVisionImages) {
                        st.imagesStripped++;
                        newParts.append(QJsonObject{
                            {"type", "text"},
                            {"text", QStringLiteral("[Изображение скрыто политикой конфиденциальности: не отправляется на внешний сервер. Опирайся на текстовые данные OCR / inspect_dwg.]")}
                        });
                    } else {
                        st.imagesSent++;
                        newParts.append(part);
                    }
                } else if (ptype == QLatin1String("text")) {
                    QString t = part.value("text").toString();
                    if (applyMasking && !t.isEmpty()) {
                        int c = 0;
                        t = maskText(t, customTerms, &c);
                        st.maskedOccurrences += c;
                    }
                    part.insert("text", t);
                    newParts.append(part);
                } else {
                    newParts.append(part);
                }
            }
            msg.insert("content", newParts);
        }

        // Mask assistant tool_calls arguments & reasoning if present in history
        if (applyMasking) {
            if (msg.contains("tool_calls") && msg.value("tool_calls").isArray()) {
                QJsonArray tcs = msg.value("tool_calls").toArray();
                for (int k = 0; k < tcs.size(); ++k) {
                    QJsonObject tc = tcs[k].toObject();
                    QJsonObject fn = tc.value("function").toObject();
                    const QString argsStr = fn.value("arguments").toString();
                    if (!argsStr.isEmpty()) {
                        QJsonParseError pe{};
                        const QJsonDocument ad = QJsonDocument::fromJson(argsStr.toUtf8(), &pe);
                        if (pe.error == QJsonParseError::NoError && ad.isObject()) {
                            const QJsonObject maskedArgs = maskJsonValue(ad.object(), customTerms, &st.maskedOccurrences).toObject();
                            fn.insert("arguments", QString::fromUtf8(QJsonDocument(maskedArgs).toJson(QJsonDocument::Compact)));
                        } else {
                            int c = 0;
                            fn.insert("arguments", maskText(argsStr, customTerms, &c));
                            st.maskedOccurrences += c;
                        }
                        tc.insert("function", fn);
                        tcs[k] = tc;
                    }
                }
                msg.insert("tool_calls", tcs);
            }
            for (const QString &rk : {QStringLiteral("_turn_reasoning"), QStringLiteral("reasoning_content")}) {
                const QString rv = msg.value(rk).toString();
                if (!rv.isEmpty()) {
                    int c = 0;
                    msg.insert(rk, maskText(rv, customTerms, &c));
                    st.maskedOccurrences += c;
                }
            }
        }

        out.append(msg);
    }

    st.uniqueMaskedItems = mTokenToOriginal.size();
    if (statsOut) *statsOut = st;
    return out;
}

// =========================================================================
// AiPrivacyShield — DPAPI, Classification, Policy, Audit Log & Temp Cleanup
// =========================================================================

bool AiPrivacyShield::isProtectedSecret(const QString &storedValue)
{
    return storedValue.startsWith(kDpapiPrefix);
}

QString AiPrivacyShield::protectSecret(const QString &plainSecret)
{
    if (plainSecret.isEmpty()) {
        return QString();
    }
    if (isProtectedSecret(plainSecret)) {
        return plainSecret;
    }
#ifdef Q_OS_WIN
    const QByteArray utf8 = plainSecret.toUtf8();
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(utf8.data()));
    inBlob.cbData = static_cast<DWORD>(utf8.size());

    const QByteArray entropy = activeDpapiEntropy();
    const std::wstring desc = AiHostRegistry::host()->appIdentity().dpapiDescription.toStdWString();
    DATA_BLOB entBlob{};
    entBlob.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(entropy.data()));
    entBlob.cbData = static_cast<DWORD>(entropy.size());

    DATA_BLOB outBlob{};
    if (CryptProtectData(&inBlob,
                         desc.c_str(),
                         &entBlob,
                         nullptr,
                         nullptr,
                         CRYPTPROTECT_UI_FORBIDDEN,
                         &outBlob)) {
        const QByteArray cipher(reinterpret_cast<const char *>(outBlob.pbData),
                                static_cast<int>(outBlob.cbData));
        LocalFree(outBlob.pbData);
        return kDpapiPrefix + QString::fromLatin1(cipher.toBase64());
    }
    qWarning() << "AiPrivacyShield: CryptProtectData failed with Win32 error" << GetLastError();
#endif
    return plainSecret;
}

QString AiPrivacyShield::unprotectSecret(const QString &storedValue)
{
    if (storedValue.isEmpty()) {
        return QString();
    }
    if (!isProtectedSecret(storedValue)) {
        // Legacy plaintext secret — transparently accepted and encrypted on next save
        return storedValue;
    }
#ifdef Q_OS_WIN
    const QByteArray cipher = QByteArray::fromBase64(storedValue.mid(kDpapiPrefix.size()).toLatin1());
    if (cipher.isEmpty()) {
        return QString();
    }
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(cipher.data()));
    inBlob.cbData = static_cast<DWORD>(cipher.size());

    const QByteArray entropy = activeDpapiEntropy();
    DATA_BLOB entBlob{};
    entBlob.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(entropy.data()));
    entBlob.cbData = static_cast<DWORD>(entropy.size());

    DATA_BLOB outBlob{};
    if (CryptUnprotectData(&inBlob,
                           nullptr,
                           &entBlob,
                           nullptr,
                           nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN,
                           &outBlob)) {
        const QByteArray plain(reinterpret_cast<const char *>(outBlob.pbData),
                               static_cast<int>(outBlob.cbData));
        SecureZeroMemory(outBlob.pbData, outBlob.cbData);
        LocalFree(outBlob.pbData);
        return QString::fromUtf8(plain);
    }
    return QString();
#else
    return storedValue.mid(kDpapiPrefix.size());
#endif
}

AiProviderTrustTier AiPrivacyShield::classifyEndpointUrl(const QString &baseUrl,
                                                         AiProviderType providerHint)
{
    // Subscription CLIs always send prompts to foreign cloud providers regardless of local executable path in baseUrl.
    if (AiLlmClient::isCliSubscriptionProvider(providerHint)) {
        return AiProviderTrustTier::ForeignCloud;
    }

    const QString trimmed = baseUrl.trimmed();
    QString host;
    if (!trimmed.isEmpty()) {
        QUrl url = QUrl::fromUserInput(trimmed);
        host = url.host().trimmed().toLower();
    }
    if (!host.isEmpty()) {
        if (isPrivateOrLocalHost(host)) {
            return AiProviderTrustTier::Local;
        }
        if (isRussianCloudHost(host)) {
            return AiProviderTrustTier::RussianCloud;
        }
        if ((providerHint == AiProviderType::GigaChat || providerHint == AiProviderType::YandexGpt) &&
            (host.endsWith(QLatin1String(".ru")) || host.endsWith(QLatin1String(".xn--p1ai")))) {
            return AiProviderTrustTier::RussianCloud;
        }
        return AiProviderTrustTier::ForeignCloud;
    }

    switch (providerHint) {
    case AiProviderType::Ollama:
    case AiProviderType::LmStudioOrVllm:
        return AiProviderTrustTier::Local;
    case AiProviderType::GigaChat:
    case AiProviderType::YandexGpt:
        return AiProviderTrustTier::RussianCloud;
    default:
        return AiProviderTrustTier::ForeignCloud;
    }
}

AiProviderTrustTier AiPrivacyShield::classifyProviderTier(const AiProviderProfile &profile)
{
    return classifyEndpointUrl(profile.baseUrl, profile.provider);
}

QString AiPrivacyShield::tierBadge(AiProviderTrustTier tier)
{
    switch (tier) {
    case AiProviderTrustTier::Local:        return QStringLiteral("🏠");
    case AiProviderTrustTier::RussianCloud: return QStringLiteral("☁️");
    case AiProviderTrustTier::ForeignCloud: return QStringLiteral("🌐");
    }
    return QStringLiteral("🌐");
}

QString AiPrivacyShield::tierShortLabel(AiProviderTrustTier tier)
{
    switch (tier) {
    case AiProviderTrustTier::Local:        return QStringLiteral("Локально");
    case AiProviderTrustTier::RussianCloud: return QStringLiteral("Облако РФ");
    case AiProviderTrustTier::ForeignCloud: return QStringLiteral("Облако");
    }
    return QStringLiteral("Облако");
}

QString AiPrivacyShield::tierLongDescription(AiProviderTrustTier tier)
{
    switch (tier) {
    case AiProviderTrustTier::Local:
        return QStringLiteral("Локальный контур — данные не покидают сеть организации (подходит для закрытых проектов)");
    case AiProviderTrustTier::RussianCloud:
        return QStringLiteral("Российский облачный сервис (ЦОД в РФ / 152-ФЗ)");
    case AiProviderTrustTier::ForeignCloud:
        return QStringLiteral("Внешний облачный API (доступны DLP-маскировка, запрет Vision и OpenRouter ZDR)");
    }
    return QString();
}

QString AiPrivacyShield::tierCode(AiProviderTrustTier tier)
{
    switch (tier) {
    case AiProviderTrustTier::Local:        return QStringLiteral("local");
    case AiProviderTrustTier::RussianCloud: return QStringLiteral("russian_cloud");
    case AiProviderTrustTier::ForeignCloud: return QStringLiteral("foreign_cloud");
    }
    return QStringLiteral("foreign_cloud");
}

bool AiPrivacyShield::scopeAppliesToTier(AiPrivacyScope scope, AiProviderTrustTier tier)
{
    if (scope == AiPrivacyScope::Off || tier == AiProviderTrustTier::Local) {
        return false;
    }
    if (scope == AiPrivacyScope::ForeignOnly) {
        return tier == AiProviderTrustTier::ForeignCloud;
    }
    return tier == AiProviderTrustTier::ForeignCloud || tier == AiProviderTrustTier::RussianCloud;
}

bool AiPrivacyShield::isExternalWebTool(const QString &toolName)
{
    return toolName == QLatin1String("web_search") ||
           toolName == QLatin1String("search_web_images") ||
           toolName == QLatin1String("fetch_web_page");
}

namespace {

void collectProjectIdsRecursive(const QJsonValue &val, const QString &parentKey, QList<int> &out)
{
    const QString keyLow = parentKey.toLower();
    auto push = [&](int pid) {
        if (pid > 0 && !out.contains(pid)) out.append(pid);
    };
    auto tryPushVal = [&](const QJsonValue &v) {
        if (v.isDouble()) {
            push(v.toInt(0));
        } else if (v.isString()) {
            bool ok = false;
            const int id = v.toString().trimmed().toInt(&ok);
            if (ok) push(id);
        }
    };

    if (val.isArray()) {
        for (const QJsonValue &el : val.toArray()) {
            if (keyLow == QLatin1String("project_ids")) {
                tryPushVal(el);
            } else {
                collectProjectIdsRecursive(el, parentKey, out);
            }
        }
        return;
    }

    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        const bool isProjectObj = (keyLow == QLatin1String("projects") ||
                                   keyLow == QLatin1String("subprojects") ||
                                   obj.value(QLatin1String("type")).toString() == QLatin1String("project") ||
                                   obj.contains(QLatin1String("id_tree_name")));
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            const QString k = it.key().toLower();
            const QJsonValue &v = it.value();
            if (k == QLatin1String("project_id") || k == QLatin1String("id_project") ||
                k == QLatin1String("source_project_id") || k == QLatin1String("target_project_id") ||
                k == QLatin1String("upload_project_id") || k == QLatin1String("parent_project_id")) {
                tryPushVal(v);
            } else if (isProjectObj && k == QLatin1String("id")) {
                tryPushVal(v);
            } else if (v.isObject() || v.isArray()) {
                collectProjectIdsRecursive(v, it.key(), out);
            }
        }
    }
}

void collectPlotIdsRecursive(const QJsonValue &val, const QString &parentKey, QList<int> &out)
{
    const QString keyLow = parentKey.toLower();
    auto push = [&](int pid) {
        if (pid > 0 && !out.contains(pid)) out.append(pid);
    };
    auto tryPushVal = [&](const QJsonValue &v) {
        if (v.isDouble()) {
            push(v.toInt(0));
        } else if (v.isString()) {
            bool ok = false;
            const int id = v.toString().trimmed().toInt(&ok);
            if (ok) push(id);
        }
    };

    if (val.isArray()) {
        for (const QJsonValue &el : val.toArray()) {
            if (keyLow == QLatin1String("plot_ids") || keyLow == QLatin1String("attach_plot_ids")) {
                tryPushVal(el);
            } else {
                collectPlotIdsRecursive(el, parentKey, out);
            }
        }
        return;
    }

    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        const bool isPlotObj = (keyLow == QLatin1String("plots") ||
                                obj.contains(QLatin1String("id_common")) ||
                                obj.contains(QLatin1String("dwg_version_max")));
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            const QString k = it.key().toLower();
            const QJsonValue &v = it.value();
            if (k == QLatin1String("plot_id") || k == QLatin1String("id_plot") ||
                k == QLatin1String("upload_plot_id") || k == QLatin1String("plot_id_old") ||
                k == QLatin1String("plot_id_new") || k == QLatin1String("template_plot_id") ||
                k == QLatin1String("library_plot_id") || k == QLatin1String("image_plot_id") ||
                k == QLatin1String("tu_id_plot") || k == QLatin1String("tu_app_id_plot") ||
                k == QLatin1String("front_page_plot_id")) {
                tryPushVal(v);
            } else if (isPlotObj && k == QLatin1String("id")) {
                tryPushVal(v);
            } else if (v.isObject() || v.isArray()) {
                collectPlotIdsRecursive(v, it.key(), out);
            }
        }
    }
}

} // namespace

QList<int> AiPrivacyShield::extractProjectIdsFromJson(const QJsonValue &val, const QString &parentKey)
{
    QList<int> out;
    collectProjectIdsRecursive(val, parentKey, out);
    return out;
}

QList<int> AiPrivacyShield::extractPlotIdsFromJson(const QJsonValue &val, const QString &parentKey)
{
    QList<int> out;
    collectPlotIdsRecursive(val, parentKey, out);
    return out;
}

bool AiPrivacyShield::containsConfidentialFlag(const QJsonValue &val)
{
    if (val.isArray()) {
        for (const QJsonValue &el : val.toArray()) {
            if (containsConfidentialFlag(el)) return true;
        }
        return false;
    }
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            const QString k = it.key().toLower();
            if (k == QLatin1String("is_confidential")) {
                const QJsonValue &v = it.value();
                if ((v.isBool() && v.toBool()) || (v.isDouble() && v.toInt(0) != 0) ||
                    (v.isString() && (v.toString() == QLatin1String("1") || v.toString().compare(QLatin1String("true"), Qt::CaseInsensitive) == 0))) {
                    return true;
                }
            } else if (it.value().isObject() || it.value().isArray()) {
                if (containsConfidentialFlag(it.value())) return true;
            }
        }
    }
    return false;
}

QList<int> AiPrivacyShield::parseProjectIdList(const QString &raw)
{
    QList<int> out;
    static const QRegularExpression sepRe(QStringLiteral(R"([,;\s]+)"));
    for (const QString &tok : raw.split(sepRe, Qt::SkipEmptyParts)) {
        bool ok = false;
        const int id = tok.trimmed().toInt(&ok);
        if (ok && id > 0 && !out.contains(id)) {
            out.append(id);
        }
    }
    return out;
}

QString AiPrivacyShield::formatProjectIdList(const QList<int> &ids)
{
    QStringList parts;
    for (int id : ids) {
        if (id > 0) parts << QString::number(id);
    }
    return parts.join(QStringLiteral(", "));
}

QStringList AiPrivacyShield::parseProtectedTerms(const QString &raw)
{
    QStringList out;
    static const QRegularExpression sepRe(QStringLiteral(R"([\r\n;]+)"));
    for (const QString &line : raw.split(sepRe, Qt::SkipEmptyParts)) {
        const QString t = line.trimmed();
        if (t.size() >= 3 && !out.contains(t, Qt::CaseInsensitive)) {
            out.append(t);
        }
    }
    return out;
}

AiScopedRuntimeProfile::AiScopedRuntimeProfile(AiRuntimeProfile profile)
{
    QMutexLocker lk(&gRuntimeProfileMutex);
    m_hadExplicitPrevious = gRuntimeProfileExplicit;
    m_previousProfile = gRuntimeProfileExplicit
        ? gRuntimeProfile
        : detectRuntimeProfileFromEnvironment();
    gRuntimeProfileExplicit = true;
    gRuntimeProfile = profile;
}

AiScopedRuntimeProfile::~AiScopedRuntimeProfile()
{
    QMutexLocker lk(&gRuntimeProfileMutex);
    gRuntimeProfileExplicit = m_hadExplicitPrevious;
    gRuntimeProfile = m_hadExplicitPrevious ? m_previousProfile : AiRuntimeProfile::Standard;
}

AiRuntimeProfile AiPrivacyShield::runtimeProfile()
{
    QMutexLocker lk(&gRuntimeProfileMutex);
    if (!gRuntimeProfileExplicit) {
        return detectRuntimeProfileFromEnvironment();
    }
    return gRuntimeProfile;
}

bool AiPrivacyShield::isLocalPilotProfile()
{
    return runtimeProfile() == AiRuntimeProfile::LocalPilot;
}

void AiPrivacyShield::setRuntimeProfile(AiRuntimeProfile profile)
{
    QMutexLocker lk(&gRuntimeProfileMutex);
    gRuntimeProfileExplicit = true;
    gRuntimeProfile = profile;
}

QString AiPrivacyShield::runtimeProfileName(AiRuntimeProfile profile)
{
    return (profile == AiRuntimeProfile::LocalPilot)
        ? QStringLiteral("local_pilot")
        : QStringLiteral("standard");
}

AiOutboundCounters AiPrivacyShield::outboundCounters()
{
    QMutexLocker lk(&gOutboundCountersMutex);
    return gOutboundCounters;
}

void AiPrivacyShield::resetOutboundCounters()
{
    QMutexLocker lk(&gOutboundCountersMutex);
    gOutboundCounters = AiOutboundCounters{};
}

void AiPrivacyShield::recordNetworkAttempt(bool isWeb)
{
    QMutexLocker lk(&gOutboundCountersMutex);
    if (isWeb) {
        ++gOutboundCounters.webNetworkAttempts;
    } else {
        ++gOutboundCounters.llmNetworkAttempts;
    }
}

void AiPrivacyShield::recordPolicyBlock(const QString &category)
{
    QMutexLocker lk(&gOutboundCountersMutex);
    const QString c = category.trimmed().toLower();
    if (c == QLatin1String("llm")) {
        ++gOutboundCounters.blockedLlmRequests;
    } else if (c == QLatin1String("web")) {
        ++gOutboundCounters.blockedWebRequests;
    } else if (c == QLatin1String("image")) {
        ++gOutboundCounters.blockedImagePayloads;
    } else if (c == QLatin1String("helper")) {
        ++gOutboundCounters.blockedHelperModelRequests;
    } else if (c == QLatin1String("bridge")) {
        ++gOutboundCounters.blockedBridgeStarts;
    } else if (c == QLatin1String("scheduler")) {
        ++gOutboundCounters.blockedSchedulerStarts;
    }
}

AiPrivacyConfig AiPrivacyShield::effectiveConfig(const AiPrivacyConfig &baseCfg)
{
    AiPrivacyConfig eff = baseCfg;
    applyEnterprisePolicyOverrides(eff);
    if (isLocalPilotProfile()) {
        eff.allowedPolicy = AiAllowedCloudPolicy::LocalOnly;
        eff.blockVisionScope = AiPrivacyScope::AllExternal;
        eff.dlpProtectWebTools = true;
        eff.policyLockedByAdmin = true;
        eff.gpoLocks.allowedPolicy = true;
        eff.gpoLocks.blockVisionScope = true;
        eff.gpoLocks.webToolsBlocked = true;
    }
    return eff;
}

AiPrivacyConfig AiPrivacyShield::config()
{
    QMutexLocker lk(&gPrivacyCfgMutex);
    if (!gPrivacyCfgLoaded) {
        gPrivacyCfgLoaded = true;
        lk.unlock();
        const AiPrivacyConfig loaded = loadFromSettings();
        return effectiveConfig(loaded);
    }
    return effectiveConfig(gPrivacyCfg);
}

void AiPrivacyShield::setConfig(const AiPrivacyConfig &cfg)
{
    AiPrivacyConfig effective = cfg;
    applyEnterprisePolicyOverrides(effective);
    QMutexLocker lk(&gPrivacyCfgMutex);
    gPrivacyCfg = effective;
    gPrivacyCfgLoaded = true;
}

AiPrivacyConfig AiPrivacyShield::loadFromSettings()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings s(id.settingsOrg, id.settingsApp);
    s.beginGroup(QStringLiteral("privacy"));
    AiPrivacyConfig cfg;
    cfg.allowedPolicy = static_cast<AiAllowedCloudPolicy>(
        qBound(0, s.value(QStringLiteral("allowedPolicy"), 0).toInt(), 2));
    cfg.openRouterDenyDataCollection = s.value(QStringLiteral("openRouterDenyDataCollection"), false).toBool();
    cfg.openRouterStrictZdr = s.value(QStringLiteral("openRouterStrictZdr"), false).toBool();
    cfg.dlpMaskingScope = static_cast<AiPrivacyScope>(
        qBound(0, s.value(QStringLiteral("dlpMaskingScope"), 0).toInt(), 2));
    cfg.blockVisionScope = static_cast<AiPrivacyScope>(
        qBound(0, s.value(QStringLiteral("blockVisionScope"), 0).toInt(), 2));
    cfg.auditLogEnabled = s.value(QStringLiteral("auditLogEnabled"), true).toBool();
    cfg.confidentialProjectIds = parseProjectIdList(s.value(QStringLiteral("confidentialProjectIds")).toString());
    cfg.confidentialAllowRussian = s.value(QStringLiteral("confidentialAllowRussian"), false).toBool();
    cfg.customProtectedTerms = parseProtectedTerms(s.value(QStringLiteral("customProtectedTerms")).toString());

    cfg.dlpMaskOrganizations = s.value(QStringLiteral("dlpMaskOrganizations"), true).toBool();
    cfg.dlpMaskPeople = s.value(QStringLiteral("dlpMaskPeople"), true).toBool();
    cfg.dlpMaskProjectsAndContracts = s.value(QStringLiteral("dlpMaskProjectsAndContracts"), true).toBool();
    cfg.dlpMaskAddressesAndPaths = s.value(QStringLiteral("dlpMaskAddressesAndPaths"), true).toBool();
    cfg.dlpMaskRequisitesAndContacts = s.value(QStringLiteral("dlpMaskRequisitesAndContacts"), true).toBool();
    cfg.dlpProtectWebTools = s.value(QStringLiteral("dlpProtectWebTools"), true).toBool();
    cfg.dlpMaskMcpBridge = s.value(QStringLiteral("dlpMaskMcpBridge"), false).toBool();
    s.endGroup();

    applyEnterprisePolicyOverrides(cfg);
    {
        QMutexLocker lk(&gPrivacyCfgMutex);
        gPrivacyCfg = cfg;
        gPrivacyCfgLoaded = true;
    }
    return effectiveConfig(cfg);
}

void AiPrivacyShield::saveToSettings(const AiPrivacyConfig &cfg)
{
    AiPrivacyConfig effective = cfg;
    applyEnterprisePolicyOverrides(effective);
    {
        QMutexLocker lk(&gPrivacyCfgMutex);
        gPrivacyCfg = effective;
        gPrivacyCfgLoaded = true;
    }

    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings s(id.settingsOrg, id.settingsApp);
    s.beginGroup(QStringLiteral("privacy"));
    s.setValue(QStringLiteral("allowedPolicy"), static_cast<int>(effective.allowedPolicy));
    s.setValue(QStringLiteral("openRouterDenyDataCollection"), effective.openRouterDenyDataCollection);
    s.setValue(QStringLiteral("openRouterStrictZdr"), effective.openRouterStrictZdr);
    s.setValue(QStringLiteral("dlpMaskingScope"), static_cast<int>(effective.dlpMaskingScope));
    s.setValue(QStringLiteral("blockVisionScope"), static_cast<int>(effective.blockVisionScope));
    s.setValue(QStringLiteral("auditLogEnabled"), effective.auditLogEnabled);
    s.setValue(QStringLiteral("confidentialProjectIds"), formatProjectIdList(effective.confidentialProjectIds));
    s.setValue(QStringLiteral("confidentialAllowRussian"), effective.confidentialAllowRussian);
    s.setValue(QStringLiteral("customProtectedTerms"), effective.customProtectedTerms.join(QLatin1Char('\n')));

    s.setValue(QStringLiteral("dlpMaskOrganizations"), effective.dlpMaskOrganizations);
    s.setValue(QStringLiteral("dlpMaskPeople"), effective.dlpMaskPeople);
    s.setValue(QStringLiteral("dlpMaskProjectsAndContracts"), effective.dlpMaskProjectsAndContracts);
    s.setValue(QStringLiteral("dlpMaskAddressesAndPaths"), effective.dlpMaskAddressesAndPaths);
    s.setValue(QStringLiteral("dlpMaskRequisitesAndContacts"), effective.dlpMaskRequisitesAndContacts);
    s.setValue(QStringLiteral("dlpProtectWebTools"), effective.dlpProtectWebTools);
    s.setValue(QStringLiteral("dlpMaskMcpBridge"), effective.dlpMaskMcpBridge);
    s.endGroup();
}

QJsonObject AiPrivacyShield::configToJson(const AiPrivacyConfig &cfg)
{
    QJsonArray confIds;
    for (int id : cfg.confidentialProjectIds) {
        if (id > 0) confIds.append(id);
    }
    QJsonArray blockedIds;
    for (int id : cfg.blockedProjectIds) {
        if (id > 0) blockedIds.append(id);
    }
    QJsonArray terms;
    for (const QString &t : cfg.customProtectedTerms) {
        if (!t.trimmed().isEmpty()) terms.append(t.trimmed());
    }
    return QJsonObject{
        {"allowed_policy", static_cast<int>(cfg.allowedPolicy)},
        {"openrouter_deny_data_collection", cfg.openRouterDenyDataCollection},
        {"openrouter_strict_zdr", cfg.openRouterStrictZdr},
        {"dlp_masking_scope", static_cast<int>(cfg.dlpMaskingScope)},
        {"block_vision_scope", static_cast<int>(cfg.blockVisionScope)},
        {"audit_log_enabled", cfg.auditLogEnabled},
        {"confidential_project_ids", confIds},
        {"confidential_allow_russian", cfg.confidentialAllowRussian},
        {"blocked_project_ids", blockedIds},
        {"custom_protected_terms", terms},
        {"dlp_mask_organizations", cfg.dlpMaskOrganizations},
        {"dlp_mask_people", cfg.dlpMaskPeople},
        {"dlp_mask_projects_and_contracts", cfg.dlpMaskProjectsAndContracts},
        {"dlp_mask_addresses_and_paths", cfg.dlpMaskAddressesAndPaths},
        {"dlp_mask_requisites_and_contacts", cfg.dlpMaskRequisitesAndContacts},
        {"dlp_protect_web_tools", cfg.dlpProtectWebTools},
        {"dlp_mask_mcp_bridge", cfg.dlpMaskMcpBridge},
        {"allow_autonomous_mode", cfg.allowAutonomousMode},
        {"allow_scheduled_tasks", cfg.allowScheduledTasks},
        {"allow_mcp_bridge", cfg.allowMcpBridge},
        {"read_only_db_mode", cfg.readOnlyDbMode},
        {"allow_user_custom_providers", cfg.allowUserCustomProviders},
        {"web_search_allowed", cfg.webSearchAllowed},
        {"web_search_russian_norms_only", cfg.webSearchRussianNormsOnly},
        {"max_agent_steps", cfg.maxAgentStepsOverride},
        {"max_response_tokens", cfg.maxResponseTokensOverride},
        {"daily_request_quota_per_user", cfg.dailyRequestQuotaPerUser}
    };
}

AiPrivacyConfig AiPrivacyShield::configFromJson(const QJsonObject &obj, const AiPrivacyConfig &fallback)
{
    AiPrivacyConfig cfg = fallback;
    if (obj.contains("allowed_policy")) {
        cfg.allowedPolicy = static_cast<AiAllowedCloudPolicy>(qBound(0, obj.value("allowed_policy").toInt(), 2));
    }
    if (obj.contains("openrouter_deny_data_collection")) {
        cfg.openRouterDenyDataCollection = obj.value("openrouter_deny_data_collection").toBool(false);
    }
    if (obj.contains("openrouter_strict_zdr")) {
        cfg.openRouterStrictZdr = obj.value("openrouter_strict_zdr").toBool(false);
    }
    if (obj.contains("dlp_masking_scope")) {
        cfg.dlpMaskingScope = static_cast<AiPrivacyScope>(qBound(0, obj.value("dlp_masking_scope").toInt(), 2));
    }
    if (obj.contains("block_vision_scope")) {
        cfg.blockVisionScope = static_cast<AiPrivacyScope>(qBound(0, obj.value("block_vision_scope").toInt(), 2));
    }
    if (obj.contains("audit_log_enabled")) {
        cfg.auditLogEnabled = obj.value("audit_log_enabled").toBool(true);
    }
    if (obj.contains("confidential_project_ids")) {
        cfg.confidentialProjectIds.clear();
        for (const QJsonValue &v : obj.value("confidential_project_ids").toArray()) {
            const int id = v.toInt(0);
            if (id > 0 && !cfg.confidentialProjectIds.contains(id)) {
                cfg.confidentialProjectIds.append(id);
            }
        }
    }
    if (obj.contains("confidential_allow_russian")) {
        cfg.confidentialAllowRussian = obj.value("confidential_allow_russian").toBool(false);
    }
    if (obj.contains("custom_protected_terms")) {
        cfg.customProtectedTerms.clear();
        for (const QJsonValue &v : obj.value("custom_protected_terms").toArray()) {
            const QString t = v.toString().trimmed();
            if (t.size() >= 3 && !cfg.customProtectedTerms.contains(t, Qt::CaseInsensitive)) {
                cfg.customProtectedTerms.append(t);
            }
        }
    }
    if (obj.contains("dlp_mask_organizations")) {
        cfg.dlpMaskOrganizations = obj.value("dlp_mask_organizations").toBool(true);
    }
    if (obj.contains("dlp_mask_people")) {
        cfg.dlpMaskPeople = obj.value("dlp_mask_people").toBool(true);
    }
    if (obj.contains("dlp_mask_projects_and_contracts")) {
        cfg.dlpMaskProjectsAndContracts = obj.value("dlp_mask_projects_and_contracts").toBool(true);
    }
    if (obj.contains("dlp_mask_addresses_and_paths")) {
        cfg.dlpMaskAddressesAndPaths = obj.value("dlp_mask_addresses_and_paths").toBool(true);
    }
    if (obj.contains("dlp_mask_requisites_and_contacts")) {
        cfg.dlpMaskRequisitesAndContacts = obj.value("dlp_mask_requisites_and_contacts").toBool(true);
    }
    if (obj.contains("dlp_protect_web_tools")) {
        cfg.dlpProtectWebTools = obj.value("dlp_protect_web_tools").toBool(true);
    }
    if (obj.contains("dlp_mask_mcp_bridge")) {
        cfg.dlpMaskMcpBridge = obj.value("dlp_mask_mcp_bridge").toBool(false);
    }
    if (obj.contains("blocked_project_ids")) {
        cfg.blockedProjectIds.clear();
        for (const QJsonValue &v : obj.value("blocked_project_ids").toArray()) {
            const int id = v.toInt(0);
            if (id > 0 && !cfg.blockedProjectIds.contains(id)) {
                cfg.blockedProjectIds.append(id);
            }
        }
    }
    if (obj.contains("allow_autonomous_mode")) cfg.allowAutonomousMode = obj.value("allow_autonomous_mode").toBool(true);
    if (obj.contains("allow_scheduled_tasks")) cfg.allowScheduledTasks = obj.value("allow_scheduled_tasks").toBool(true);
    if (obj.contains("allow_mcp_bridge")) cfg.allowMcpBridge = obj.value("allow_mcp_bridge").toBool(true);
    if (obj.contains("read_only_db_mode")) cfg.readOnlyDbMode = obj.value("read_only_db_mode").toBool(false);
    if (obj.contains("allow_user_custom_providers")) cfg.allowUserCustomProviders = obj.value("allow_user_custom_providers").toBool(true);
    if (obj.contains("web_search_allowed")) cfg.webSearchAllowed = obj.value("web_search_allowed").toBool(true);
    if (obj.contains("web_search_russian_norms_only")) cfg.webSearchRussianNormsOnly = obj.value("web_search_russian_norms_only").toBool(false);
    if (obj.contains("max_agent_steps")) cfg.maxAgentStepsOverride = qMax(0, obj.value("max_agent_steps").toInt(0));
    if (obj.contains("max_response_tokens")) cfg.maxResponseTokensOverride = qMax(0, obj.value("max_response_tokens").toInt(0));
    if (obj.contains("daily_request_quota_per_user")) cfg.dailyRequestQuotaPerUser = qMax(0, obj.value("daily_request_quota_per_user").toInt(0));
    applyEnterprisePolicyOverrides(cfg);
    return effectiveConfig(cfg);
}

bool AiPrivacyShield::messagesContainVisionImages(const QJsonArray &messages)
{
    for (const QJsonValue &mv : messages) {
        if (!mv.isObject()) continue;
        const QJsonValue contentVal = mv.toObject().value(QStringLiteral("content"));
        if (contentVal.isString()) {
            if (contentVal.toString().contains(QStringLiteral("data:image/"), Qt::CaseInsensitive)) {
                return true;
            }
        } else if (contentVal.isArray()) {
            const QJsonArray parts = contentVal.toArray();
            for (const QJsonValue &pv : parts) {
                if (!pv.isObject()) continue;
                const QJsonObject po = pv.toObject();
                const QString pType = po.value(QStringLiteral("type")).toString().trimmed().toLower();
                if (pType == QLatin1String("image_url") ||
                    pType == QLatin1String("image") ||
                    pType == QLatin1String("input_image") ||
                    po.contains(QStringLiteral("image_url"))) {
                    return true;
                }
            }
        }
    }
    return false;
}

AiOutboundSendValidation AiPrivacyShield::validateOutboundLlmSend(const AiProviderProfile &profile,
                                                                  const QJsonArray &messages,
                                                                  const QString &purpose,
                                                                  const QList<int> &involvedProjectIds,
                                                                  const AiPrivacyConfig &cfg,
                                                                  bool hasConfidentialRecord)
{
    AiOutboundSendValidation res;
    res.tier = classifyProviderTier(profile);
    res.containsImages = messagesContainVisionImages(messages);
    const QString normPurpose = purpose.trimmed().toLower();
    res.isHelperModel = (normPurpose == QLatin1String("compaction") ||
                         normPurpose == QLatin1String("bg_kb") ||
                         normPurpose == QLatin1String("helper"));

    if (isLocalPilotProfile()) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Принудительный локальный профиль пилота (LocalPilot) отключает любые сетевые обращения к ИИ-моделям (%1). "
            "Локальное чтение документов, проверка CAD/OOXML и формирование ведомостей доступны без модели и ключей.")
            .arg(normPurpose.isEmpty() ? QStringLiteral("chat") : normPurpose);
        recordPolicyBlock(QStringLiteral("llm"));
        if (res.isHelperModel) recordPolicyBlock(QStringLiteral("helper"));
        if (res.containsImages) recordPolicyBlock(QStringLiteral("image"));
        appendOutboundAuditEntry(normPurpose.isEmpty() ? QStringLiteral("chat") : normPurpose,
                                 profile, involvedProjectIds, messages.size(), 0,
                                 AiOutboundTransformStats{}, false, true, res.blockReason);
        return res;
    }

    const AiPrivacyConfig eff = effectiveConfig(cfg);
    const AiOutboundCheckResult baseCheck = checkOutboundAllowed(profile, involvedProjectIds, eff, hasConfidentialRecord);
    if (!baseCheck.allowed) {
        res.allowed = false;
        res.blockReason = baseCheck.blockReason;
        recordPolicyBlock(QStringLiteral("llm"));
        if (res.isHelperModel) recordPolicyBlock(QStringLiteral("helper"));
        if (res.containsImages) recordPolicyBlock(QStringLiteral("image"));
        return res;
    }

    if (res.containsImages && scopeAppliesToTier(eff.blockVisionScope, res.tier)) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Отправка изображений/сканов (Vision) в профиль «%1» (%2) заблокирована политикой защиты данных (BlockVision).")
            .arg(profile.displayName, tierShortLabel(res.tier));
        recordPolicyBlock(QStringLiteral("llm"));
        recordPolicyBlock(QStringLiteral("image"));
        appendOutboundAuditEntry(normPurpose.isEmpty() ? QStringLiteral("chat") : normPurpose,
                                 profile, involvedProjectIds, messages.size(), 0,
                                 AiOutboundTransformStats{}, false, true, res.blockReason);
        return res;
    }

    return res;
}

AiOutboundCheckResult AiPrivacyShield::validateOutboundWebRequest(const QString &url, const QString &toolName)
{
    AiOutboundCheckResult res;
    res.tier = classifyEndpointUrl(url);
    res.allowed = true;

    if (isLocalPilotProfile()) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Веб-инструмент «%1» и любые исходящие HTTP-запросы полностью заблокированы в принудительном локальном профиле (LocalPilot).")
            .arg(toolName);
        recordPolicyBlock(QStringLiteral("web"));
        return res;
    }

    const AiPrivacyConfig eff = config();
    if (eff.allowedPolicy == AiAllowedCloudPolicy::LocalOnly && res.tier != AiProviderTrustTier::Local) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Исходящий веб-запрос «%1» (%2) заблокирован политикой LocalOnly.")
            .arg(toolName, QUrl::fromUserInput(url).host());
        recordPolicyBlock(QStringLiteral("web"));
        return res;
    }

    return res;
}

QJsonObject AiPrivacyShield::sanitizeSessionPayloadForProfile(const QJsonObject &payload, AiRuntimeProfile profile)
{
    if (profile != AiRuntimeProfile::LocalPilot) {
        return payload;
    }

    QJsonObject out = payload;
    out.insert(QStringLiteral("profile_id"), QString());
    out.insert(QStringLiteral("runtime_profile"), runtimeProfileName(profile));
    out.insert(QStringLiteral("execution_mode"), 0); // PlanStaging floor

    int droppedNetAttachments = 0;
    QJsonArray cleanFiles;
    for (const QJsonValue &fv : payload.value(QStringLiteral("attached_local_files")).toArray()) {
        const QString fp = fv.toString().trimmed();
        if (fp.isEmpty()) continue;
        if (AiFileBoundaryPolicy::isNetworkOrUncPath(fp)) {
            ++droppedNetAttachments;
            continue;
        }
        cleanFiles.append(fp);
    }
    out.insert(QStringLiteral("attached_local_files"), cleanFiles);

    QJsonArray cleanFolders;
    for (const QJsonValue &dv : payload.value(QStringLiteral("attached_local_folders")).toArray()) {
        const QString dp = dv.toString().trimmed();
        if (dp.isEmpty()) continue;
        if (AiFileBoundaryPolicy::isNetworkOrUncPath(dp)) {
            ++droppedNetAttachments;
            continue;
        }
        cleanFolders.append(dp);
    }
    out.insert(QStringLiteral("attached_local_folders"), cleanFolders);

    const AiToolExecutionContext localCtx = AiToolExecutionContext::makeLocalPilot(
        QStringLiteral("session_restore"), /*allowLocalExport=*/true, /*allowScheduleRead=*/true);

    int droppedStaged = 0;
    QJsonArray cleanStaged;
    for (const QJsonValue &sv : payload.value(QStringLiteral("staged_actions")).toArray()) {
        if (!sv.isObject()) {
            ++droppedStaged;
            continue;
        }
        QJsonObject act = sv.toObject();
        const QString toolName = act.value(QStringLiteral("tool_name")).toString().trimmed();
        if (!AiToolAccessPolicy::hasCoreDescriptor(toolName)) {
            ++droppedStaged;
            continue;
        }
        const AiToolDescriptor desc = AiToolAccessPolicy::descriptorForTool(toolName);
        if (desc.hiddenLegacy) {
            ++droppedStaged;
            continue;
        }

        const QJsonArray syntheticDefs{QJsonObject{
            {QStringLiteral("name"), desc.name},
            {QStringLiteral("category"), desc.category},
            {QStringLiteral("readOnly"), desc.readOnlyByDefault}
        }};

        QJsonObject args = act.value(QStringLiteral("arguments")).toObject();
        args.remove(QStringLiteral("project_id"));
        args.remove(QStringLiteral("upload_to_db"));

        // Drop staged actions whose arguments point to network/UNC paths
        bool hasNetworkPath = false;
        QList<AiFileBoundaryPathEntry> rPaths, wPaths;
        AiFileBoundaryPolicy::extractToolPaths(toolName, args, rPaths, wPaths);
        for (const auto &p : rPaths) {
            if (AiFileBoundaryPolicy::isNetworkOrUncPath(p.rawPath)) {
                hasNetworkPath = true;
                break;
            }
        }
        if (!hasNetworkPath) {
            for (const auto &p : wPaths) {
                if (AiFileBoundaryPolicy::isNetworkOrUncPath(p.rawPath)) {
                    hasNetworkPath = true;
                    break;
                }
            }
        }
        if (hasNetworkPath) {
            ++droppedStaged;
            continue;
        }

        const AiToolAccessDecision dec = AiToolAccessPolicy::evaluate(toolName, args, localCtx, syntheticDefs);
        if (!dec.allowed) {
            ++droppedStaged;
            continue;
        }
        act.insert(QStringLiteral("arguments"), dec.normalizedArgs);
        cleanStaged.append(act);
    }
    out.insert(QStringLiteral("staged_actions"), cleanStaged);
    out.insert(QStringLiteral("sanitized_for_local_pilot"), true);
    out.insert(QStringLiteral("dropped_staged_actions_count"), droppedStaged);
    out.insert(QStringLiteral("dropped_network_attachments_count"), droppedNetAttachments);
    return out;
}

AiOutboundCheckResult AiPrivacyShield::checkOutboundAllowed(const AiProviderProfile &profile,
                                                            const QList<int> &involvedProjectIds,
                                                            const AiPrivacyConfig &cfg,
                                                            bool hasConfidentialRecord)
{
    AiOutboundCheckResult res;
    res.tier = classifyProviderTier(profile);
    res.allowed = true;

    const AiPrivacyConfig eff = effectiveConfig(cfg);

    // 0. Hard-blocked projects (forbidden for ALL AI processing, including local models)
    {
        QString blockedReason;
        if (!checkProjectsAccessAllowed(involvedProjectIds, &blockedReason, eff)) {
            res.allowed = false;
            res.blockReason = blockedReason;
            return res;
        }
    }

    // 1. Global / corporate policy check
    if (eff.allowedPolicy == AiAllowedCloudPolicy::LocalOnly && res.tier != AiProviderTrustTier::Local) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Политика конфиденциальности разрешает ТОЛЬКО локальные модели (Ollama / vLLM внутри сети). "
            "Профиль «%1» (%2) заблокирован. Переключитесь на локальный сервер или измените политику в «Настройки → Конфиденциальность».")
            .arg(profile.displayName, tierShortLabel(res.tier));
        return res;
    }
    if (eff.allowedPolicy == AiAllowedCloudPolicy::LocalAndRussianOnly && res.tier == AiProviderTrustTier::ForeignCloud) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Политика конфиденциальности запрещает зарубежные облака (разрешены только локальный контур и РФ-облака: GigaChat / YandexGPT). "
            "Профиль «%1» заблокирован.")
            .arg(profile.displayName);
        return res;
    }

    // 2. Confidential project guard
    if (!eff.confidentialProjectIds.isEmpty() && !involvedProjectIds.isEmpty()) {
        QList<int> matched;
        for (int pid : involvedProjectIds) {
            if (pid > 0 && eff.confidentialProjectIds.contains(pid) && !matched.contains(pid)) {
                matched.append(pid);
            }
        }
        if (!matched.isEmpty()) {
            const bool blockedForConf =
                (res.tier == AiProviderTrustTier::ForeignCloud) ||
                (res.tier == AiProviderTrustTier::RussianCloud && !eff.confidentialAllowRussian);
            if (blockedForConf) {
                res.allowed = false;
                res.blockReason = QStringLiteral(
                    "Проект #%1 отмечен как КОНФИДЕНЦИАЛЬНЫЙ (закрытый). "
                    "Отправка данных в «%2» (%3) заблокирована политикой защиты данных. "
                    "Переключитесь на локальную модель (Ollama / корпоративный vLLM)%4.")
                    .arg(formatProjectIdList(matched),
                         profile.displayName,
                         tierShortLabel(res.tier),
                         eff.confidentialAllowRussian ? QStringLiteral(" или российское облако") : QString());
                return res;
            }
        }
    }

    // 3. Confidential document / letter record guard (v_letter_in / v_letter_out is_confidential=1)
    if (hasConfidentialRecord) {
        const bool blockedForConf =
            (res.tier == AiProviderTrustTier::ForeignCloud) ||
            (res.tier == AiProviderTrustTier::RussianCloud && !eff.confidentialAllowRussian);
        if (blockedForConf) {
            res.allowed = false;
            res.blockReason = QStringLiteral(
                "В диалоге затронут документ или письмо с грифом «Конфиденциально» (is_confidential=1). "
                "Отправка данных в «%1» (%2) заблокирована политикой защиты данных. "
                "Переключитесь на локальную модель (Ollama / корпоративный vLLM)%3.")
                .arg(profile.displayName,
                     tierShortLabel(res.tier),
                     eff.confidentialAllowRussian ? QStringLiteral(" или российское облако") : QString());
            return res;
        }
    }

    return res;
}

AiOutboundCheckResult AiPrivacyShield::checkWebToolAllowed(const QString &toolName,
                                                           const QJsonObject &args,
                                                           const QList<int> &involvedProjectIds,
                                                           const AiPrivacyConfig &cfg,
                                                           const AiDlpEntityCatalog *catalog,
                                                           bool isLocalSearchEngine)
{
    AiOutboundCheckResult res;
    res.tier = isLocalSearchEngine ? AiProviderTrustTier::Local : AiProviderTrustTier::ForeignCloud;
    res.allowed = true;

    if (!isExternalWebTool(toolName)) {
        return res;
    }

    if (isLocalPilotProfile()) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Веб-инструмент «%1» заблокирован принудительным локальным профилем пилота (LocalPilot).")
            .arg(toolName);
        recordPolicyBlock(QStringLiteral("web"));
        return res;
    }

    const AiPrivacyConfig eff = effectiveConfig(cfg);

    if (!eff.webSearchAllowed) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Веб-инструмент «%1» отключён администратором (серверная политика безопасности).")
            .arg(toolName);
        return res;
    }

    {
        QString blockedReason;
        if (!checkProjectsAccessAllowed(involvedProjectIds, &blockedReason, eff)) {
            res.allowed = false;
            res.blockReason = blockedReason;
            return res;
        }
    }

    // 1. Always reject DLP placeholders in web queries / URLs (even if web protection is relaxed,
    //    sending [ОРГ_1] or unmasked secrets out via web_search/fetch_web_page is never valid!)
    if (AiDlpVault::jsonContainsDlpPlaceholder(args)) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Веб-инструмент «%1» заблокирован DLP: запрос или URL содержит обезличенные/конфиденциальные метки "
            "([ОРГ_*], [ИНН_*], [КОНФИД_*] и т.д.). В интернет разрешено отправлять только обезличенные шифры "
            "ГОСТ/СП/СНиП и марки серийного оборудования.")
            .arg(toolName);
        return res;
    }

    if (!eff.dlpProtectWebTools) {
        return res;
    }

    // 2. Enforce strict LocalOnly contour on external web calls
    if (!isLocalSearchEngine && eff.allowedPolicy == AiAllowedCloudPolicy::LocalOnly) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Веб-инструмент «%1» заблокирован политикой конфиденциальности: разрешён строго локальный контур "
            "(выход в интернет запрещён). Для поиска в закрытом контуре используйте локальный SearXNG или отключите политику LocalOnly.")
            .arg(toolName);
        return res;
    }

    // 3. Enforce confidential project isolation on external web calls (prevents exfiltration even from local LLMs!)
    if (!isLocalSearchEngine && !cfg.confidentialProjectIds.isEmpty() && !involvedProjectIds.isEmpty()) {
        QList<int> matched;
        for (int pid : involvedProjectIds) {
            if (pid > 0 && cfg.confidentialProjectIds.contains(pid) && !matched.contains(pid)) {
                matched.append(pid);
            }
        }
        if (!matched.isEmpty()) {
            res.allowed = false;
            res.blockReason = QStringLiteral(
                "Веб-инструмент «%1» заблокирован: в сессии задействован закрытый (конфиденциальный) проект #%2. "
                "Внешние запросы в интернет для закрытых проектов запрещены политикой DLP.")
                .arg(toolName, formatProjectIdList(matched));
            return res;
        }
    }

    // 4. Inspect query / url / site arguments for raw sensitive data (custom terms, requisites, orgs, catalog entities)
    if (!isLocalSearchEngine) {
        QStringList outboundStrings;
        for (const QString &k : {QStringLiteral("query"), QStringLiteral("url"), QStringLiteral("site")}) {
            const QString v = args.value(k).toString().trimmed();
            if (!v.isEmpty()) {
                outboundStrings << v;
                // Also inspect percent-decoded URL query/path so attackers cannot bypass DLP via %D0%... encoding!
                if (k == QLatin1String("url")) {
                    const QString decoded = QUrl::fromPercentEncoding(v.toUtf8());
                    if (decoded != v) outboundStrings << decoded;
                }
            }
        }
        for (const QJsonValue &qv : args.value(QStringLiteral("queries")).toArray()) {
            const QString s = qv.toString().trimmed();
            if (!s.isEmpty()) {
                outboundStrings << s;
            }
        }
        if (!outboundStrings.isEmpty()) {
            AiDlpVault probeVault;
            AiDlpMaskOptions opts = AiDlpMaskOptions::fromConfig(cfg);
            probeVault.setMaskOptions(opts);
            if (catalog && !catalog->isEmpty()) {
                probeVault.setEntityCatalog(*catalog);
            }
            const QString combined = outboundStrings.join(QLatin1Char(' '));
            int hits = 0;
            probeVault.maskText(combined, cfg.customProtectedTerms, &hits);
            if (hits > 0) {
                res.allowed = false;
                res.blockReason = QStringLiteral(
                    "Веб-инструмент «%1» заблокирован DLP: в исходящем запросе/URL обнаружены конфиденциальные данные "
                    "(реквизиты, организации, ФИО, договоры, пути или стоп-слова: %2 совп.). "
                    "Переформулируйте запрос, оставив только обезличенные шифры ГОСТ/СП или марки оборудования.")
                    .arg(toolName)
                    .arg(hits);
                return res;
            }
        }
    }

    return res;
}

AiOutboundCheckResult AiPrivacyShield::checkMcpBridgeToolAllowed(const QString &toolName,
                                                                 const QJsonObject &payload,
                                                                 const QList<int> &involvedProjectIds,
                                                                 const AiPrivacyConfig &cfg,
                                                                 bool hasConfidentialRecord)
{
    AiOutboundCheckResult res;
    res.tier = AiProviderTrustTier::ForeignCloud; // External MCP clients (Claude Desktop / Cursor) typically route to external clouds
    res.allowed = true;

    if (isLocalPilotProfile()) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Вызов инструмента «%1» через MCP-мост заблокирован принудительным локальным профилем (LocalPilot).")
            .arg(toolName);
        return res;
    }

    const AiPrivacyConfig eff = effectiveConfig(cfg);
    if (!eff.allowMcpBridge) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Локальный MCP-мост отключён администратором (серверная политика безопасности).");
        return res;
    }
    // 1. If enterprise GPO strictly locked AllowedCloudPolicy = LocalOnly, block external MCP bridge unless explicitly allowed
    if (eff.allowedPolicy == AiAllowedCloudPolicy::LocalOnly && eff.gpoLocks.allowedPolicy) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Вызов инструмента «%1» через локальный MCP-мост заблокирован корпоративной политикой GPO "
            "(AllowedCloudPolicy = local_only).")
            .arg(toolName);
        return res;
    }

    // 2. Collect project IDs from payload + caller list and block hard-blocked & confidential projects
    QList<int> allPids = involvedProjectIds;
    for (int pid : extractProjectIdsFromJson(payload)) {
        if (pid > 0 && !allPids.contains(pid)) allPids.append(pid);
    }
    {
        QString blockedReason;
        if (!checkProjectsAccessAllowed(allPids, &blockedReason, eff)) {
            res.allowed = false;
            res.blockReason = blockedReason;
            return res;
        }
    }
    if (!eff.confidentialProjectIds.isEmpty() && !allPids.isEmpty()) {
        QList<int> matched;
        for (int pid : allPids) {
            if (eff.confidentialProjectIds.contains(pid) && !matched.contains(pid)) {
                matched.append(pid);
            }
        }
        if (!matched.isEmpty()) {
            res.allowed = false;
            res.blockReason = QStringLiteral(
                "Доступ к закрытому (конфиденциальному) проекту #%1 через MCP-мост (инструмент «%2») "
                "заблокирован политикой защиты данных %3.")
                .arg(formatProjectIdList(matched), toolName, AiHostRegistry::identity().productName);
            return res;
        }
    }

    // 3. Block confidential letter/document records on MCP bridge
    if (hasConfidentialRecord || containsConfidentialFlag(payload)) {
        res.allowed = false;
        res.blockReason = QStringLiteral(
            "Выдача данных с грифом «Конфиденциально» через MCP-мост (инструмент «%1») заблокирована политикой DLP.")
            .arg(toolName);
        return res;
    }

    return res;
}

bool AiPrivacyShield::isProjectHardBlocked(int projectId, const AiPrivacyConfig &cfg)
{
    if (projectId <= 0) return false;
    const AiPrivacyConfig eff = effectiveConfig(cfg);
    return eff.blockedProjectIds.contains(projectId);
}

bool AiPrivacyShield::checkProjectsAccessAllowed(const QList<int> &projectIds,
                                                 QString *reasonOut,
                                                 const AiPrivacyConfig &cfg)
{
    const AiPrivacyConfig eff = effectiveConfig(cfg);
    if (eff.blockedProjectIds.isEmpty() || projectIds.isEmpty()) return true;
    QList<int> matched;
    for (int pid : projectIds) {
        if (pid > 0 && eff.blockedProjectIds.contains(pid) && !matched.contains(pid)) {
            matched.append(pid);
        }
    }
    if (matched.isEmpty()) return true;
    if (reasonOut) {
        *reasonOut = QStringLiteral(
            "Проект #%1 полностью ЗАПРЕЩЁН для обработки ИИ-агентом политикой администратора "
            "(доступ заблокирован даже для локальных моделей).")
            .arg(formatProjectIdList(matched));
    }
    return false;
}

QString AiPrivacyShield::auditLogPath()
{
    static QMutex sPathMutex;
    static QString sCachedNormalPath;
    static QString sCachedTestPath;
    QMutexLocker lk(&sPathMutex);
    QString &slot = QStandardPaths::isTestModeEnabled() ? sCachedTestPath : sCachedNormalPath;
    if (!slot.isEmpty()) {
        return slot;
    }
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base.isEmpty()) {
        base = QDir::tempPath() + QLatin1Char('/') + AiHostRegistry::host()->appIdentity().tempSubdir;
    }
    const QString dirPath = base + QStringLiteral("/AiAudit");
    QDir().mkpath(dirPath);
    slot = dirPath + QStringLiteral("/outbound_audit.jsonl");
    return slot;
}

void AiPrivacyShield::appendOutboundAuditEntry(const QString &purpose,
                                               const AiProviderProfile &profile,
                                               const QList<int> &involvedProjectIds,
                                               int messageCount,
                                               qint64 payloadBytes,
                                               const AiOutboundTransformStats &stats,
                                               bool zdrApplied,
                                               bool blocked,
                                               const QString &blockReason,
                                               bool recordToSecurityCenter,
                                               const QJsonObject &detailsJson)
{
    const AiPrivacyConfig cfg = effectiveConfig(config());

    const QUrl url = QUrl::fromUserInput(profile.baseUrl.trimmed());
    QJsonArray pids;
    for (int id : involvedProjectIds) {
        if (id > 0) pids.append(id);
    }

    QJsonObject rec{
        {"ts", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {"user", qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER", "user"))},
        {"event_type", blocked ? QStringLiteral("policy_blocked") : QStringLiteral("llm_request")},
        {"purpose", purpose},
        {"tier", tierCode(classifyProviderTier(profile))},
        {"provider", profile.id},
        {"host", url.host()},
        {"model", profile.model},
        {"project_ids", pids},
        {"messages", messageCount},
        {"payload_bytes", payloadBytes},
        {"images_sent", stats.imagesSent},
        {"images_stripped", stats.imagesStripped},
        {"dlp_masked_items", stats.maskedOccurrences},
        {"dlp_unique_tokens", stats.uniqueMaskedItems},
        {"zdr", zdrApplied},
        {"blocked", blocked}
    };
    if (stats.promptTokens > 0) {
        rec.insert("prompt_tokens", stats.promptTokens);
    }
    if (stats.completionTokens > 0) {
        rec.insert("completion_tokens", stats.completionTokens);
    }
    if (stats.durationMs > 0) {
        rec.insert("duration_ms", stats.durationMs);
    }
    if (!blockReason.trimmed().isEmpty()) {
        rec.insert("block_reason", blockReason.trimmed().left(240));
    }
    if (!detailsJson.isEmpty()) {
        rec.insert("details", detailsJson);
    }

    if (cfg.auditLogEnabled) {
        QMutexLocker lk(&gAuditLogMutex);
        const QString path = auditLogPath();
        constexpr qint64 kMaxLogBytes = 5 * 1024 * 1024;
        if (QFileInfo::exists(path) && QFileInfo(path).size() >= kMaxLogBytes) {
            const QString prev = path + QStringLiteral(".prev");
            QFile::remove(prev);
            QFile::rename(path, prev);
        }
        QFile f(path);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            f.write(QJsonDocument(rec).toJson(QJsonDocument::Compact));
            f.write("\n");
            f.close();
        }
    }

    if (recordToSecurityCenter) {
        AiSecurityAuditEvent sev;
        sev.channel = purpose.trimmed().isEmpty() ? QStringLiteral("llm") : purpose.trimmed();
        sev.outcome = blocked ? QStringLiteral("blocked") : QStringLiteral("allowed");
        sev.decisionCode = blocked ? QStringLiteral("policy_blocked") : QStringLiteral("outbound_allowed");
        sev.basis = !blockReason.trimmed().isEmpty()
            ? blockReason.trimmed()
            : QStringLiteral("Outbound request verified by AiPrivacyShield.");
        sev.providerId = profile.id;
        sev.providerName = profile.displayName;
        sev.providerTier = tierCode(classifyProviderTier(profile));
        sev.host = url.host();
        sev.model = profile.model;
        sev.projectIds = involvedProjectIds;
        sev.messageCount = messageCount;
        sev.payloadBytes = payloadBytes;
        sev.imagesSent = stats.imagesSent;
        sev.imagesStripped = stats.imagesStripped;
        sev.zdrApplied = zdrApplied;
        sev.dlpMaskedOccurrences = stats.maskedOccurrences;
        sev.dlpUniqueTokens = stats.uniqueMaskedItems;
        AiSecurityAuditCenter::instance().recordEvent(sev);
    }

    // Forward metadata-only event asynchronously to centralized DB audit log (when available)
    AiHostRegistry::host()->recordRemoteSecurityAuditEvent(rec);
}

AiTempCleanupStats AiPrivacyShield::cleanupStaleTempFiles(const QStringList &targetDirs,
                                                          int maxAgeDays,
                                                          const QSet<QString> &protectedPaths)
{
    AiTempCleanupStats st;
    const QDateTime cutoff = QDateTime::currentDateTimeUtc().addDays(-qMax(1, maxAgeDays));

    QSet<QString> normProtected;
    for (const QString &p : protectedPaths) {
        if (!p.trimmed().isEmpty()) {
            normProtected.insert(QDir::cleanPath(QFileInfo(p).absoluteFilePath()).toLower());
        }
    }

    auto isProtected = [&](const QString &absPath) -> bool {
        const QString norm = QDir::cleanPath(absPath).toLower();
        if (normProtected.contains(norm)) return true;
        for (const QString &pp : normProtected) {
            if (pp.startsWith(norm + QLatin1Char('/'))) return true;
        }
        return false;
    };

    for (const QString &rawDir : targetDirs) {
        const QString dirPath = QDir::cleanPath(rawDir);
        if (dirPath.isEmpty() || !QDir(dirPath).exists()) continue;

        QDir d(dirPath);
        const QFileInfoList entries = d.entryInfoList(
            QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
            QDir::Time);
        for (const QFileInfo &fi : entries) {
            const QString abs = fi.absoluteFilePath();
            if (isProtected(abs)) continue;
            if (fi.lastModified().toUTC() >= cutoff) continue;

            if (fi.isFile()) {
                const qint64 sz = fi.size();
                if (QFile::remove(abs)) {
                    st.removedFiles++;
                    st.freedBytes += sz;
                }
            } else if (fi.isDir()) {
                // Only remove directory if every file inside is also older than cutoff & unprotected
                QDir sub(abs);
                bool canDeleteDir = true;
                qint64 subBytes = 0;
                int subFiles = 0;
                const QFileInfoList subEntries = sub.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
                for (const QFileInfo &sfi : subEntries) {
                    if (isProtected(sfi.absoluteFilePath()) || sfi.lastModified().toUTC() >= cutoff) {
                        canDeleteDir = false;
                        break;
                    }
                    if (sfi.isFile()) {
                        subBytes += sfi.size();
                        subFiles++;
                    }
                }
                if (canDeleteDir && sub.removeRecursively()) {
                    st.removedDirs++;
                    st.removedFiles += subFiles;
                    st.freedBytes += subBytes;
                }
            }
        }
    }
    return st;
}
