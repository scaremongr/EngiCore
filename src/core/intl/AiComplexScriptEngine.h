#ifndef AICOMPLEXSCRIPTENGINE_H
#define AICOMPLEXSCRIPTENGINE_H

#include "AiCore_global.h"

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiScriptDiagnostics
{
    bool hasLatin = false;
    bool hasCyrillic = false;
    bool hasRtl = false;
    bool hasCjk = false;
    bool hasDigits = false;
    bool hasCombiningMarks = false;
    bool hasReplacementChar = false;
    int codePointCount = 0;
    bool needsBiDiLayout = false;
    double recommendedLineHeightFactor = 1.15;

    QStringList detectedScripts() const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiFontSubstitutionDiagnostics
{
    QString requestedFont;
    QString fallbackFont;
    bool substitutionOccurred = false;
    QStringList missingScripts;
    QString diagnosticMessage;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiLegacyDecodeResult
{
    bool ok = false;
    QString normalizedEncoding;
    QString decodedText;
    int replacementCharCount = 0;
    bool lossless = false;
    QString errorMessage;
};

struct AICORE_EXPORT AiMultilingualDocxCheck
{
    bool ok = false;
    QString docxPath;
    QString extractedText;
    bool hasCharacterLoss = false;
    bool bilingualTablePreserved = false;
    bool rtlWithNumbersPreserved = false;
    bool cjkPreserved = false;
    AiScriptDiagnostics diagnostics;
    QString errorMessage;
};

class AICORE_EXPORT AiComplexScriptEngine
{
public:
    static AiScriptDiagnostics analyzeText(const QString& text);

    static AiFontSubstitutionDiagnostics diagnoseFontCoverage(
        const QString& requestedFont,
        const QString& text,
        const QMap<QString, QStringList>& customFontScripts = {});

    static AiLegacyDecodeResult decodeLegacyBytes(const QByteArray& rawBytes,
                                                  const QString& encodingName);

    static QString normalizeForSearch(const QString& text);
    static QString extractSearchableTextFromPdfLiteral(const QString& text);

    static AiMultilingualDocxCheck verifyMultilingualDocxRoundtrip(const QString& outputDocxPath);
};

#endif // AICOMPLEXSCRIPTENGINE_H
