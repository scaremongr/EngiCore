#include "intl/AiComplexScriptEngine.h"
#include "AiCadOfficeEngine.h"

#include <QJsonArray>
#include <QSet>
#include <QStringDecoder>

#include <algorithm>

namespace {

bool isRtlChar(uint cp)
{
    return (cp >= 0x0590 && cp <= 0x05FF)      // Hebrew
        || (cp >= 0x0600 && cp <= 0x06FF)      // Arabic
        || (cp >= 0x0750 && cp <= 0x077F)      // Arabic Supplement
        || (cp >= 0x08A0 && cp <= 0x08FF)      // Arabic Extended-A
        || (cp >= 0xFB50 && cp <= 0xFDFF)      // Arabic Presentation Forms-A
        || (cp >= 0xFE70 && cp <= 0xFEFF);     // Arabic Presentation Forms-B
}

bool isCjkChar(uint cp)
{
    return (cp >= 0x3040 && cp <= 0x30FF)      // Hiragana + Katakana
        || (cp >= 0x3400 && cp <= 0x4DBF)      // CJK Unified Ideographs Ext A
        || (cp >= 0x4E00 && cp <= 0x9FFF)      // CJK Unified Ideographs
        || (cp >= 0xAC00 && cp <= 0xD7AF);     // Hangul Syllables
}

bool isCyrillicChar(uint cp)
{
    return (cp >= 0x0400 && cp <= 0x052F);
}

bool isLatinLetter(uint cp)
{
    return (cp >= 'A' && cp <= 'Z')
        || (cp >= 'a' && cp <= 'z')
        || (cp >= 0x00C0 && cp <= 0x024F);
}

bool isBidiFormatControl(ushort u)
{
    return u == 0x200E || u == 0x200F
        || (u >= 0x202A && u <= 0x202E)
        || (u >= 0x2066 && u <= 0x2069);
}

QMap<QString, QStringList> builtInFontCoverage()
{
    QMap<QString, QStringList> m;
    const QStringList latCyr = {QStringLiteral("Latin"), QStringLiteral("Cyrillic")};
    m.insert(QStringLiteral("gost type a"), latCyr);
    m.insert(QStringLiteral("gost type b"), latCyr);
    m.insert(QStringLiteral("isocpeur"), latCyr);
    m.insert(QStringLiteral("times new roman"), {QStringLiteral("Latin"), QStringLiteral("Cyrillic"), QStringLiteral("RTL")});
    m.insert(QStringLiteral("arial"), {QStringLiteral("Latin"), QStringLiteral("Cyrillic"), QStringLiteral("RTL")});
    m.insert(QStringLiteral("tahoma"), {QStringLiteral("Latin"), QStringLiteral("Cyrillic"), QStringLiteral("RTL")});
    m.insert(QStringLiteral("segoe ui"), {QStringLiteral("Latin"), QStringLiteral("Cyrillic"), QStringLiteral("RTL")});
    m.insert(QStringLiteral("noto sans cjk sc"), {QStringLiteral("Latin"), QStringLiteral("CJK")});
    m.insert(QStringLiteral("microsoft yahei"), {QStringLiteral("Latin"), QStringLiteral("CJK")});
    m.insert(QStringLiteral("simsun"), {QStringLiteral("Latin"), QStringLiteral("CJK")});
    m.insert(QStringLiteral("noto naskh arabic"), {QStringLiteral("Latin"), QStringLiteral("RTL")});
    m.insert(QStringLiteral("noto sans"), {QStringLiteral("Latin"), QStringLiteral("Cyrillic"), QStringLiteral("RTL"), QStringLiteral("CJK")});
    return m;
}

QString decodeCp1251(const QByteArray& raw)
{
    static const ushort hi[128] = {
        0x0402,0x0403,0x201A,0x0453,0x201E,0x2026,0x2020,0x2021,0x20AC,0x2030,0x0409,0x2039,0x040A,0x040C,0x040B,0x040F,
        0x0452,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0xFFFD,0x2122,0x0459,0x203A,0x045A,0x045C,0x045B,0x045F,
        0x00A0,0x040E,0x045E,0x0408,0x00A4,0x0490,0x00A6,0x00A7,0x0401,0x00A9,0x0404,0x00AB,0x00AC,0x00AD,0x00AE,0x0407,
        0x00B0,0x00B1,0x0406,0x0456,0x0491,0x00B5,0x00B6,0x00B7,0x0451,0x2116,0x0454,0x00BB,0x0458,0x0405,0x0455,0x0457,
        0x0410,0x0411,0x0412,0x0413,0x0414,0x0415,0x0416,0x0417,0x0418,0x0419,0x041A,0x041B,0x041C,0x041D,0x041E,0x041F,
        0x0420,0x0421,0x0422,0x0423,0x0424,0x0425,0x0426,0x0427,0x0428,0x0429,0x042A,0x042B,0x042C,0x042D,0x042E,0x042F,
        0x0430,0x0431,0x0432,0x0433,0x0434,0x0435,0x0436,0x0437,0x0438,0x0439,0x043A,0x043B,0x043C,0x043D,0x043E,0x043F,
        0x0440,0x0441,0x0442,0x0443,0x0444,0x0445,0x0446,0x0447,0x0448,0x0449,0x044A,0x044B,0x044C,0x044D,0x044E,0x044F
    };
    QString out;
    out.reserve(raw.size());
    for (unsigned char b : raw) {
        out.append(b < 0x80 ? QChar(b) : QChar(hi[b - 0x80]));
    }
    return out;
}

QString decodeCp1252(const QByteArray& raw)
{
    static const ushort c1[32] = {
        0x20AC,0xFFFD,0x201A,0x0192,0x201E,0x2026,0x2020,0x2021,0x02C6,0x2030,0x0160,0x2039,0x0152,0xFFFD,0x017D,0xFFFD,
        0xFFFD,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x02DC,0x2122,0x0161,0x203A,0x0153,0xFFFD,0x017E,0x0178
    };
    QString out;
    out.reserve(raw.size());
    for (unsigned char b : raw) {
        if (b < 0x80 || b >= 0xA0) {
            out.append(QChar(b));
        } else {
            out.append(QChar(c1[b - 0x80]));
        }
    }
    return out;
}

} // namespace

QStringList AiScriptDiagnostics::detectedScripts() const
{
    QStringList out;
    if (hasLatin) out.append(QStringLiteral("Latin"));
    if (hasCyrillic) out.append(QStringLiteral("Cyrillic"));
    if (hasRtl) out.append(QStringLiteral("RTL"));
    if (hasCjk) out.append(QStringLiteral("CJK"));
    return out;
}

QJsonObject AiScriptDiagnostics::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("has_latin"), hasLatin);
    o.insert(QStringLiteral("has_cyrillic"), hasCyrillic);
    o.insert(QStringLiteral("has_rtl"), hasRtl);
    o.insert(QStringLiteral("has_cjk"), hasCjk);
    o.insert(QStringLiteral("has_digits"), hasDigits);
    o.insert(QStringLiteral("has_combining_marks"), hasCombiningMarks);
    o.insert(QStringLiteral("has_replacement_char"), hasReplacementChar);
    o.insert(QStringLiteral("code_point_count"), codePointCount);
    o.insert(QStringLiteral("needs_bidi_layout"), needsBiDiLayout);
    o.insert(QStringLiteral("recommended_line_height_factor"), recommendedLineHeightFactor);
    o.insert(QStringLiteral("detected_scripts"), QJsonArray::fromStringList(detectedScripts()));
    return o;
}

QJsonObject AiFontSubstitutionDiagnostics::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("requested_font"), requestedFont);
    o.insert(QStringLiteral("fallback_font"), fallbackFont);
    o.insert(QStringLiteral("substitution_occurred"), substitutionOccurred);
    o.insert(QStringLiteral("missing_scripts"), QJsonArray::fromStringList(missingScripts));
    o.insert(QStringLiteral("diagnostic_message"), diagnosticMessage);
    return o;
}

AiScriptDiagnostics AiComplexScriptEngine::analyzeText(const QString& text)
{
    AiScriptDiagnostics d;
    const QList<uint> ucs4 = text.toUcs4();
    d.codePointCount = ucs4.size();
    for (uint cp : ucs4) {
        if (cp == 0xFFFD) {
            d.hasReplacementChar = true;
            continue;
        }
        if (QChar::isMark(cp)) {
            d.hasCombiningMarks = true;
        }
        if (cp >= '0' && cp <= '9') {
            d.hasDigits = true;
        }
        if (isLatinLetter(cp)) {
            d.hasLatin = true;
        } else if (isCyrillicChar(cp)) {
            d.hasCyrillic = true;
        } else if (isRtlChar(cp)) {
            d.hasRtl = true;
        } else if (isCjkChar(cp)) {
            d.hasCjk = true;
        }
    }
    d.needsBiDiLayout = d.hasRtl && (d.hasLatin || d.hasDigits || d.hasCyrillic);
    if (d.hasCjk) {
        d.recommendedLineHeightFactor = 1.40;
    } else if (d.hasRtl) {
        d.recommendedLineHeightFactor = 1.35;
    } else {
        d.recommendedLineHeightFactor = 1.15;
    }
    return d;
}

AiFontSubstitutionDiagnostics AiComplexScriptEngine::diagnoseFontCoverage(
    const QString& requestedFont,
    const QString& text,
    const QMap<QString, QStringList>& customFontScripts)
{
    AiFontSubstitutionDiagnostics res;
    res.requestedFont = requestedFont.trimmed();
    res.fallbackFont = res.requestedFont;

    const AiScriptDiagnostics diag = analyzeText(text);
    const QStringList required = diag.detectedScripts();
    if (required.isEmpty()) {
        res.diagnosticMessage = QStringLiteral("No script-specific glyphs detected.");
        return res;
    }

    QMap<QString, QStringList> map = builtInFontCoverage();
    for (auto it = customFontScripts.constBegin(); it != customFontScripts.constEnd(); ++it) {
        map.insert(it.key().trimmed().toLower(), it.value());
    }

    const QString key = res.requestedFont.toLower();
    const QStringList supported = map.value(key);
    for (const QString& req : required) {
        if (!supported.contains(req, Qt::CaseInsensitive)) {
            res.missingScripts.append(req);
        }
    }

    if (res.missingScripts.isEmpty()) {
        res.substitutionOccurred = false;
        res.fallbackFont = res.requestedFont;
        res.diagnosticMessage = QStringLiteral("Font '%1' covers all required scripts [%2].")
                                    .arg(res.requestedFont, required.join(QStringLiteral(", ")));
        return res;
    }

    res.substitutionOccurred = true;
    if (res.missingScripts.contains(QStringLiteral("CJK")) && res.missingScripts.size() == 1) {
        res.fallbackFont = QStringLiteral("Noto Sans CJK SC");
    } else if (res.missingScripts.contains(QStringLiteral("RTL")) && res.missingScripts.size() == 1) {
        res.fallbackFont = QStringLiteral("Noto Naskh Arabic");
    } else {
        res.fallbackFont = QStringLiteral("Noto Sans");
    }

    res.diagnosticMessage = QStringLiteral(
        "Font substitution required: '%1' lacks [%2]; substituted with '%3'.")
                                .arg(res.requestedFont,
                                     res.missingScripts.join(QStringLiteral(", ")),
                                     res.fallbackFont);
    return res;
}

AiLegacyDecodeResult AiComplexScriptEngine::decodeLegacyBytes(const QByteArray& rawBytes,
                                                              const QString& encodingName)
{
    AiLegacyDecodeResult res;
    const QString enc = encodingName.trimmed().toLower().replace(QLatin1Char('_'), QLatin1Char('-'));
    res.normalizedEncoding = enc;

    if (enc == QLatin1String("utf-8") || enc == QLatin1String("utf8")) {
        QStringDecoder dec(QStringDecoder::Utf8);
        res.decodedText = dec.decode(rawBytes);
        res.ok = !dec.hasError();
    } else if (enc == QLatin1String("utf-16le") || enc == QLatin1String("utf16le") || enc == QLatin1String("utf-16")) {
        QStringDecoder dec(QStringDecoder::Utf16LE);
        res.decodedText = dec.decode(rawBytes);
        if (res.decodedText.startsWith(QChar(0xFEFF))) {
            res.decodedText.remove(0, 1);
        }
        res.ok = !dec.hasError() && (rawBytes.size() % 2 == 0);
    } else if (enc == QLatin1String("utf-16be") || enc == QLatin1String("utf16be")) {
        QStringDecoder dec(QStringDecoder::Utf16BE);
        res.decodedText = dec.decode(rawBytes);
        if (res.decodedText.startsWith(QChar(0xFEFF))) {
            res.decodedText.remove(0, 1);
        }
        res.ok = !dec.hasError() && (rawBytes.size() % 2 == 0);
    } else if (enc == QLatin1String("windows-1251") || enc == QLatin1String("cp1251")) {
        res.normalizedEncoding = QStringLiteral("windows-1251");
        res.decodedText = decodeCp1251(rawBytes);
        res.ok = true;
    } else if (enc == QLatin1String("windows-1252") || enc == QLatin1String("cp1252") || enc == QLatin1String("latin1")) {
        res.normalizedEncoding = QStringLiteral("windows-1252");
        res.decodedText = decodeCp1252(rawBytes);
        res.ok = true;
    } else {
        res.ok = false;
        res.errorMessage = QStringLiteral("Unsupported legacy encoding '%1'").arg(encodingName);
        return res;
    }

    int repl = 0;
    for (const QChar c : res.decodedText) {
        if (c.unicode() == 0xFFFD) {
            ++repl;
        }
    }
    res.replacementCharCount = repl;
    res.lossless = res.ok && (repl == 0);
    if (!res.ok) {
        res.errorMessage = QStringLiteral("Malformed byte sequence for encoding '%1'").arg(res.normalizedEncoding);
    }
    return res;
}

QString AiComplexScriptEngine::normalizeForSearch(const QString& text)
{
    QString stripped;
    stripped.reserve(text.size());
    for (const QChar c : text) {
        if (isBidiFormatControl(c.unicode())) {
            continue;
        }
        stripped.append(c);
    }
    return stripped.normalized(QString::NormalizationForm_C);
}

QString AiComplexScriptEngine::extractSearchableTextFromPdfLiteral(const QString& text)
{
    return normalizeForSearch(text).simplified();
}

AiMultilingualDocxCheck AiComplexScriptEngine::verifyMultilingualDocxRoundtrip(const QString& outputDocxPath)
{
    AiMultilingualDocxCheck check;
    check.docxPath = outputDocxPath;

    const QString rtlCaption = QStringLiteral("مخطط التهوية 250 م3/ساعة — رقم 14");
    const QString cjkNote = QStringLiteral("暖通空调系统平面图 — 风量 3500 m3/h");
    const QString tblRowRuEn = QStringLiteral("Подача воздуха / Supply Air");

    const QJsonArray blocks{
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("table")},
            {QStringLiteral("headers"), QJsonArray{QStringLiteral("Наименование / Description"), QStringLiteral("Значение / Value")}},
            {QStringLiteral("rows"), QJsonArray{
                QJsonValue(QJsonArray{tblRowRuEn, QStringLiteral("3500 м3/ч / 3500 m3/h")})
            }}
        },
        QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), rtlCaption}},
        QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), cjkNote}}
    };

    const QJsonObject buildRes = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), outputDocxPath},
        {QStringLiteral("code"), QStringLiteral("INT09-MULTI")},
        {QStringLiteral("title"), QStringLiteral("Multilingual Script Verification")},
        {QStringLiteral("blocks"), blocks}
    });
    if (!buildRes.value(QStringLiteral("ok")).toBool()) {
        check.errorMessage = buildRes.value(QStringLiteral("error")).toString();
        return check;
    }

    const QJsonObject readRes = AiCadOfficeEngine::readDocumentContent(QJsonObject{
        {QStringLiteral("file_path"), outputDocxPath},
        {QStringLiteral("max_chars"), 20000}
    });
    if (!readRes.value(QStringLiteral("ok")).toBool()) {
        check.errorMessage = readRes.value(QStringLiteral("error")).toString();
        return check;
    }

    const QJsonObject resObj = readRes.value(QStringLiteral("result")).toObject();
    struct Collector
    {
        static void appendStrings(const QJsonValue& v, QStringList& out)
        {
            if (v.isString()) {
                const QString s = v.toString();
                if (!s.isEmpty()) {
                    out.append(s);
                }
            } else if (v.isArray()) {
                const QJsonArray arr = v.toArray();
                for (const QJsonValue& elem : arr) {
                    appendStrings(elem, out);
                }
            } else if (v.isObject()) {
                const QJsonObject obj = v.toObject();
                for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
                    appendStrings(it.value(), out);
                }
            }
        }
    };

    QStringList collectedParts;
    Collector::appendStrings(resObj.value(QStringLiteral("text")), collectedParts);
    Collector::appendStrings(resObj.value(QStringLiteral("content")), collectedParts);
    Collector::appendStrings(resObj.value(QStringLiteral("paragraphs")), collectedParts);
    Collector::appendStrings(resObj.value(QStringLiteral("tables")), collectedParts);
    const QString content = collectedParts.join(QLatin1Char('\n'));
    const QString searchable = normalizeForSearch(content);

    check.extractedText = content;
    check.diagnostics = analyzeText(searchable);
    check.hasCharacterLoss = check.diagnostics.hasReplacementChar;
    check.bilingualTablePreserved = searchable.contains(tblRowRuEn);
    check.rtlWithNumbersPreserved = searchable.contains(QStringLiteral("مخطط التهوية"))
        && searchable.contains(QStringLiteral("250"))
        && searchable.contains(QStringLiteral("14"));
    check.cjkPreserved = searchable.contains(QStringLiteral("暖通空调系统平面图"))
        && searchable.contains(QStringLiteral("3500"));
    check.ok = !check.hasCharacterLoss
        && check.bilingualTablePreserved
        && check.rtlWithNumbersPreserved
        && check.cjkPreserved;
    if (!check.ok) {
        check.errorMessage = QStringLiteral(
            "Multilingual roundtrip check failed (loss=%1, bilingual=%2, rtl=%3, cjk=%4)")
                                 .arg(check.hasCharacterLoss)
                                 .arg(check.bilingualTablePreserved)
                                 .arg(check.rtlWithNumbersPreserved)
                                 .arg(check.cjkPreserved);
    }
    return check;
}
