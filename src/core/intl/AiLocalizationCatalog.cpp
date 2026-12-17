#include "intl/AiLocalizationCatalog.h"

#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>

#include <cmath>

namespace {

const QHash<QString, QString>& ruMessages()
{
    static const QHash<QString, QString> table = {
        {QStringLiteral("cad.ok"), QStringLiteral("Операция САПР выполнена успешно.")},
        {QStringLiteral("cad.unit.converted"), QStringLiteral("Единицы измерения успешно преобразованы: {value} {to_unit}.")},
        {QStringLiteral("cad.error.invalid_request"), QStringLiteral("Некорректные входные параметры запроса САПР.")},
        {QStringLiteral("cad.error.file_not_found"), QStringLiteral("Файл чертежа не найден: {path}.")},
        {QStringLiteral("cad.error.unknown_unit"), QStringLiteral("Неизвестная единица измерения: '{unit}'.")},
        {QStringLiteral("cad.error.ambiguous_unit"), QStringLiteral("Неоднозначная или не заданная единица '{unit}'; требуется уточнение ({candidates}).")},
        {QStringLiteral("cad.error.incompatible_dimension"), QStringLiteral("Несовместимые физические размерности: {from_dim} и {to_dim}.")},
        {QStringLiteral("cad.error.absolute_zero_violation"), QStringLiteral("Абсолютная температура не может быть ниже 0 K ({kelvin} K).")},
        {QStringLiteral("cad.error.unsupported_operation"), QStringLiteral("Неподдерживаемая операция САПР: {op}.")},
        {QStringLiteral("intl.norm.verified_current"), QStringLiteral("Нормативный источник подтверждён и актуален.")},
        {QStringLiteral("intl.norm.stale_cache"), QStringLiteral("Используется устаревший кэш нормативного документа.")},
        {QStringLiteral("intl.norm.unverified"), QStringLiteral("Нормативный статус не проверен: отсутствует подтверждённый источник.")},
        {QStringLiteral("policy.denied.channel_closed"), QStringLiteral("Доступ к каналу отклонён активной политикой безопасности.")},
        {QStringLiteral("tool.approval.required"), QStringLiteral("Для выполнения инструмента '{tool}' требуется подтверждение пользователя.")},
        {QStringLiteral("tool.cancelled"), QStringLiteral("Выполнение операции отменено пользователем.")},
        {QStringLiteral("web.blocked_ssrf"), QStringLiteral("Сетевой запрос заблокирован политикой защиты от SSRF.")},
        {QStringLiteral("web.blocked_dlp"), QStringLiteral("Сетевой запрос отклонён политикой DLP.")},
        {QStringLiteral("ocr.unavailable"), QStringLiteral("Модуль OCR недоступен для выбранной среды.")}
    };
    return table;
}

const QHash<QString, QString>& enMessages()
{
    static const QHash<QString, QString> table = {
        {QStringLiteral("cad.ok"), QStringLiteral("CAD operation completed successfully.")},
        {QStringLiteral("cad.unit.converted"), QStringLiteral("Units converted successfully: {value} {to_unit}.")},
        {QStringLiteral("cad.error.invalid_request"), QStringLiteral("Invalid CAD request parameters.")},
        {QStringLiteral("cad.error.file_not_found"), QStringLiteral("Drawing file not found: {path}.")},
        {QStringLiteral("cad.error.unknown_unit"), QStringLiteral("Unknown measurement unit: '{unit}'.")},
        {QStringLiteral("cad.error.ambiguous_unit"), QStringLiteral("Ambiguous or unspecified unit '{unit}'; clarification required ({candidates}).")},
        {QStringLiteral("cad.error.incompatible_dimension"), QStringLiteral("Incompatible physical dimensions: {from_dim} and {to_dim}.")},
        {QStringLiteral("cad.error.absolute_zero_violation"), QStringLiteral("Absolute temperature cannot be below 0 K ({kelvin} K).")},
        {QStringLiteral("cad.error.unsupported_operation"), QStringLiteral("Unsupported CAD operation: {op}.")},
        {QStringLiteral("intl.norm.verified_current"), QStringLiteral("Normative source is verified and up to date.")},
        {QStringLiteral("intl.norm.stale_cache"), QStringLiteral("Cached normative status is stale and cannot be used as current.")},
        {QStringLiteral("intl.norm.unverified"), QStringLiteral("Normative status is unverified: confirmed official source missing.")},
        {QStringLiteral("policy.denied.channel_closed"), QStringLiteral("Channel access denied by active security policy.")},
        {QStringLiteral("tool.approval.required"), QStringLiteral("User approval is required to run tool '{tool}'.")},
        {QStringLiteral("tool.cancelled"), QStringLiteral("Operation was cancelled by the user.")},
        {QStringLiteral("web.blocked_ssrf"), QStringLiteral("Web request blocked by SSRF protection policy.")},
        {QStringLiteral("web.blocked_dlp"), QStringLiteral("Web request blocked by DLP outbound guard.")},
        {QStringLiteral("ocr.unavailable"), QStringLiteral("OCR engine is unavailable in the current environment.")}
    };
    return table;
}

bool isCommaDecimalLocale(const QString& sourceLocale)
{
    const QString norm = sourceLocale.trimmed().toLower().replace(QLatin1Char('_'), QLatin1Char('-'));
    const QString lang = norm.section(QLatin1Char('-'), 0, 0);
    static const QStringList commaLangs = {
        QStringLiteral("ru"), QStringLiteral("de"), QStringLiteral("fr"),
        QStringLiteral("es"), QStringLiteral("it"), QStringLiteral("pl"),
        QStringLiteral("uk"), QStringLiteral("be"), QStringLiteral("kk"),
        QStringLiteral("nl"), QStringLiteral("pt"), QStringLiteral("cs")
    };
    return commaLangs.contains(lang);
}

bool validGroupedInteger(const QString& intPart, QChar groupSep)
{
    if (!intPart.contains(groupSep)) {
        for (const QChar c : intPart) {
            if (!c.isDigit()) {
                return false;
            }
        }
        return !intPart.isEmpty();
    }
    const QStringList groups = intPart.split(groupSep);
    if (groups.size() < 2) {
        return false;
    }
    if (groups.first().isEmpty() || groups.first().size() > 3) {
        return false;
    }
    for (const QChar c : groups.first()) {
        if (!c.isDigit()) {
            return false;
        }
    }
    for (int i = 1; i < groups.size(); ++i) {
        if (groups.at(i).size() != 3) {
            return false;
        }
        for (const QChar c : groups.at(i)) {
            if (!c.isDigit()) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

QJsonObject AiCanonicalToolRoute::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("matched"), matched);
    obj.insert(QStringLiteral("tool_name"), toolName);
    obj.insert(QStringLiteral("normalized_action"), normalizedAction);
    obj.insert(QStringLiteral("required_effects"), static_cast<qint64>(requiredEffects.toInt()));
    return obj;
}

QString AiLocalizationCatalog::normalizeLanguage(const QString& locale)
{
    const QString norm = locale.trimmed().toLower().replace(QLatin1Char('_'), QLatin1Char('-'));
    const QString primary = norm.section(QLatin1Char('-'), 0, 0);
    if (primary == QStringLiteral("en") || primary == QStringLiteral("eng")) {
        return QStringLiteral("en");
    }
    return QStringLiteral("ru");
}

QStringList AiLocalizationCatalog::requiredMessageKeys()
{
    return {
        QStringLiteral("cad.ok"),
        QStringLiteral("cad.unit.converted"),
        QStringLiteral("cad.error.invalid_request"),
        QStringLiteral("cad.error.file_not_found"),
        QStringLiteral("cad.error.unknown_unit"),
        QStringLiteral("cad.error.ambiguous_unit"),
        QStringLiteral("cad.error.incompatible_dimension"),
        QStringLiteral("cad.error.absolute_zero_violation"),
        QStringLiteral("cad.error.unsupported_operation"),
        QStringLiteral("intl.norm.verified_current"),
        QStringLiteral("intl.norm.stale_cache"),
        QStringLiteral("intl.norm.unverified"),
        QStringLiteral("policy.denied.channel_closed"),
        QStringLiteral("tool.approval.required"),
        QStringLiteral("tool.cancelled"),
        QStringLiteral("web.blocked_ssrf"),
        QStringLiteral("web.blocked_dlp"),
        QStringLiteral("ocr.unavailable")
    };
}

QStringList AiLocalizationCatalog::findMissingKeys(const QString& language)
{
    const QString lang = normalizeLanguage(language);
    const QHash<QString, QString>& table = (lang == QStringLiteral("en")) ? enMessages() : ruMessages();
    QStringList missing;
    for (const QString& key : requiredMessageKeys()) {
        const QString val = table.value(key).trimmed();
        if (val.isEmpty()) {
            missing.append(key);
        }
    }
    return missing;
}

QString AiLocalizationCatalog::translateCode(const QString& messageCode,
                                             const QString& language,
                                             const QVariantMap& params,
                                             bool* foundOut)
{
    const QString key = messageCode.trimmed();
    const QString lang = normalizeLanguage(language);
    const QHash<QString, QString>& table = (lang == QStringLiteral("en")) ? enMessages() : ruMessages();

    QString tmpl = QCoreApplication::translate("AiCore", key.toUtf8().constData());
    bool found = (!key.isEmpty() && tmpl != key);
    if (!found && table.contains(key)) {
        tmpl = table.value(key);
        found = !tmpl.isEmpty();
    }
    if (foundOut) {
        *foundOut = found;
    }
    if (!found) {
        return key;
    }

    for (auto it = params.constBegin(); it != params.constEnd(); ++it) {
        tmpl.replace(QStringLiteral("{%1}").arg(it.key()), it.value().toString());
    }
    return tmpl;
}

bool AiLocalizationCatalog::parseLocalizedNumber(const QString& text,
                                                 const QString& sourceLocale,
                                                 double* outValue,
                                                 QString* errOut)
{
    if (!outValue) {
        return false;
    }
    QString s = text.trimmed();
    if (s.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Empty numeric string");
        return false;
    }

    QChar signChar;
    if (s.startsWith(QLatin1Char('+')) || s.startsWith(QLatin1Char('-'))) {
        signChar = s.at(0);
        s = s.mid(1).trimmed();
    }
    if (s.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Missing digits after sign");
        return false;
    }

    QString expPart;
    const int ePos = s.indexOf(QRegularExpression(QStringLiteral("[eE]")));
    if (ePos > 0) {
        expPart = s.mid(ePos);
        s = s.left(ePos).trimmed();
    }

    // Normalize whitespace/thin-space thousands separators
    QString clean = s;
    clean.replace(QChar(0x00A0), QLatin1Char(' '));
    clean.replace(QChar(0x202F), QLatin1Char(' '));

    const bool commaDec = isCommaDecimalLocale(sourceLocale);
    QString normalizedAscii;

    if (commaDec) {
        const int commaPos = clean.indexOf(QLatin1Char(','));
        const int dotPos = clean.indexOf(QLatin1Char('.'));

        // Mixed format like "1,234.56" under comma-decimal locale is explicitly invalid!
        if (commaPos >= 0 && dotPos > commaPos) {
            if (errOut) {
                *errOut = QStringLiteral("Dot appears after comma decimal under comma-decimal locale '%1': '%2'")
                              .arg(sourceLocale, text);
            }
            return false;
        }
        if (clean.count(QLatin1Char(',')) > 1) {
            if (errOut) {
                *errOut = QStringLiteral("Multiple decimal commas under locale '%1': '%2'").arg(sourceLocale, text);
            }
            return false;
        }

        if (commaPos >= 0) {
            QString intPart = clean.left(commaPos);
            const QString fracPart = clean.mid(commaPos + 1);
            if (fracPart.isEmpty() || !validGroupedInteger(fracPart, QChar())) {
                if (errOut) *errOut = QStringLiteral("Invalid fractional digits: '%1'").arg(text);
                return false;
            }
            const bool hasSpaces = intPart.contains(QLatin1Char(' '));
            const bool hasDots = intPart.contains(QLatin1Char('.'));
            if (hasSpaces && hasDots) {
                if (errOut) *errOut = QStringLiteral("Mixed thousands separators in '%1'").arg(text);
                return false;
            }
            if (hasSpaces) {
                if (!validGroupedInteger(intPart, QLatin1Char(' '))) {
                    if (errOut) *errOut = QStringLiteral("Invalid space grouping in '%1'").arg(text);
                    return false;
                }
                intPart.remove(QLatin1Char(' '));
            } else if (hasDots) {
                if (!validGroupedInteger(intPart, QLatin1Char('.'))) {
                    if (errOut) *errOut = QStringLiteral("Invalid dot grouping in '%1'").arg(text);
                    return false;
                }
                intPart.remove(QLatin1Char('.'));
            } else if (!validGroupedInteger(intPart, QChar())) {
                if (errOut) *errOut = QStringLiteral("Invalid integer digits in '%1'").arg(text);
                return false;
            }
            normalizedAscii = intPart + QLatin1Char('.') + fracPart;
        } else {
            // No comma: accept space thousands or dot thousands ONLY when strictly valid grouping
            if (clean.contains(QLatin1Char(' '))) {
                if (!validGroupedInteger(clean, QLatin1Char(' '))) {
                    if (errOut) *errOut = QStringLiteral("Invalid space grouping in '%1'").arg(text);
                    return false;
                }
                clean.remove(QLatin1Char(' '));
                normalizedAscii = clean;
            } else if (clean.contains(QLatin1Char('.'))) {
                if (!validGroupedInteger(clean, QLatin1Char('.'))) {
                    if (errOut) {
                        *errOut = QStringLiteral("Unexpected dot decimal in comma-decimal locale '%1': '%2'")
                                      .arg(sourceLocale, text);
                    }
                    return false;
                }
                clean.remove(QLatin1Char('.'));
                normalizedAscii = clean;
            } else {
                if (!validGroupedInteger(clean, QChar())) {
                    if (errOut) *errOut = QStringLiteral("Invalid digits in '%1'").arg(text);
                    return false;
                }
                normalizedAscii = clean;
            }
        }
    } else {
        // Dot-decimal locale (e.g. en-US)
        const int dotPos = clean.indexOf(QLatin1Char('.'));
        const int commaPos = clean.indexOf(QLatin1Char(','));

        if (dotPos >= 0 && commaPos > dotPos) {
            if (errOut) {
                *errOut = QStringLiteral("Comma appears after decimal dot under locale '%1': '%2'")
                              .arg(sourceLocale, text);
            }
            return false;
        }
        if (clean.count(QLatin1Char('.')) > 1) {
            if (errOut) {
                *errOut = QStringLiteral("Multiple decimal dots under locale '%1': '%2'").arg(sourceLocale, text);
            }
            return false;
        }

        if (dotPos >= 0) {
            QString intPart = clean.left(dotPos);
            const QString fracPart = clean.mid(dotPos + 1);
            if (fracPart.isEmpty() || !validGroupedInteger(fracPart, QChar())) {
                if (errOut) *errOut = QStringLiteral("Invalid fractional digits: '%1'").arg(text);
                return false;
            }
            const bool hasSpaces = intPart.contains(QLatin1Char(' '));
            const bool hasCommas = intPart.contains(QLatin1Char(','));
            if (hasSpaces && hasCommas) {
                if (errOut) *errOut = QStringLiteral("Mixed thousands separators in '%1'").arg(text);
                return false;
            }
            if (hasCommas) {
                if (!validGroupedInteger(intPart, QLatin1Char(','))) {
                    if (errOut) *errOut = QStringLiteral("Invalid comma grouping in '%1'").arg(text);
                    return false;
                }
                intPart.remove(QLatin1Char(','));
            } else if (hasSpaces) {
                if (!validGroupedInteger(intPart, QLatin1Char(' '))) {
                    if (errOut) *errOut = QStringLiteral("Invalid space grouping in '%1'").arg(text);
                    return false;
                }
                intPart.remove(QLatin1Char(' '));
            } else if (!validGroupedInteger(intPart, QChar())) {
                if (errOut) *errOut = QStringLiteral("Invalid integer digits in '%1'").arg(text);
                return false;
            }
            normalizedAscii = intPart + QLatin1Char('.') + fracPart;
        } else if (clean.contains(QLatin1Char(','))) {
            if (!validGroupedInteger(clean, QLatin1Char(','))) {
                if (errOut) {
                    *errOut = QStringLiteral("Invalid comma grouping under dot-decimal locale '%1': '%2'")
                                  .arg(sourceLocale, text);
                }
                return false;
            }
            clean.remove(QLatin1Char(','));
            normalizedAscii = clean;
        } else if (clean.contains(QLatin1Char(' '))) {
            if (!validGroupedInteger(clean, QLatin1Char(' '))) {
                if (errOut) *errOut = QStringLiteral("Invalid space grouping in '%1'").arg(text);
                return false;
            }
            clean.remove(QLatin1Char(' '));
            normalizedAscii = clean;
        } else {
            if (!validGroupedInteger(clean, QChar())) {
                if (errOut) *errOut = QStringLiteral("Invalid digits in '%1'").arg(text);
                return false;
            }
            normalizedAscii = clean;
        }
    }

    const QString finalStr = (signChar.isNull() ? QString() : QString(signChar)) + normalizedAscii + expPart;
    bool ok = false;
    const double val = finalStr.toDouble(&ok);
    if (!ok || !std::isfinite(val)) {
        if (errOut) *errOut = QStringLiteral("Numeric parse failed for '%1'").arg(text);
        return false;
    }
    *outValue = val;
    return true;
}

QStringList AiLocalizationCatalog::resolveOcrLanguages(const QString& sourceDocumentLocale,
                                                       const QString& uiLanguage,
                                                       const QStringList& explicitOverride)
{
    Q_UNUSED(uiLanguage); // UI language MUST NOT alter OCR recognition language
    if (!explicitOverride.isEmpty()) {
        return explicitOverride;
    }
    const QString primary = sourceDocumentLocale.trimmed().toLower()
        .replace(QLatin1Char('_'), QLatin1Char('-'))
        .section(QLatin1Char('-'), 0, 0);
    if (primary == QStringLiteral("ru") || primary == QStringLiteral("rus")) {
        return {QStringLiteral("rus"), QStringLiteral("eng")};
    }
    if (primary == QStringLiteral("de") || primary == QStringLiteral("deu")) {
        return {QStringLiteral("deu"), QStringLiteral("eng")};
    }
    if (primary == QStringLiteral("fr") || primary == QStringLiteral("fra")) {
        return {QStringLiteral("fra"), QStringLiteral("eng")};
    }
    if (primary == QStringLiteral("zh") || primary == QStringLiteral("zho")) {
        return {QStringLiteral("chi_sim"), QStringLiteral("eng")};
    }
    return {QStringLiteral("eng")};
}

AiCanonicalToolRoute AiLocalizationCatalog::resolveCanonicalToolRoute(const QString& userQuery,
                                                                      const QString& queryLanguage)
{
    Q_UNUSED(queryLanguage);
    const QString q = userQuery.trimmed().toLower();
    auto route = [](const QString& tool, const QString& action, AiToolEffects eff) {
        AiCanonicalToolRoute r;
        r.matched = true;
        r.toolName = tool;
        r.normalizedAction = action;
        r.requiredEffects = eff;
        return r;
    };

    const bool mentionsExcel = q.contains(QStringLiteral("excel")) || q.contains(QStringLiteral(".xlsx"))
        || q.contains(QStringLiteral("таблиц")) || q.contains(QStringLiteral("spreadsheet"))
        || q.contains(QStringLiteral("workbook"));
    const bool mentionsFormula = q.contains(QStringLiteral("формул")) || q.contains(QStringLiteral("formula"));
    const bool mentionsAudit = q.contains(QStringLiteral("провер")) || q.contains(QStringLiteral("аудит"))
        || q.contains(QStringLiteral("audit")) || q.contains(QStringLiteral("check"))
        || q.contains(QStringLiteral("inspect"));

    if (mentionsExcel && mentionsFormula) {
        return route(QStringLiteral("audit_excel_formulas"), QStringLiteral("audit_formulas"), AiToolEffect::ReadInput);
    }

    if ((q.contains(QStringLiteral("dwg")) || q.contains(QStringLiteral("чертеж"))
         || q.contains(QStringLiteral("чертёж")) || q.contains(QStringLiteral("drawing")))
        && mentionsAudit) {
        return route(QStringLiteral("audit_dwg"), QStringLiteral("audit_drawing"),
                     AiToolEffect::ReadInput | AiToolEffect::CreateTempFile);
    }

    if (q.contains(QStringLiteral("ifc")) && mentionsAudit) {
        return route(QStringLiteral("audit_ifc_model"), QStringLiteral("audit_ifc"), AiToolEffect::ReadInput);
    }

    if ((q.contains(QStringLiteral("сравн")) || q.contains(QStringLiteral("diff")) || q.contains(QStringLiteral("compare")))
        && (q.contains(QStringLiteral("верс")) || q.contains(QStringLiteral("version")) || q.contains(QStringLiteral("document")) || q.contains(QStringLiteral("документ")))) {
        return route(QStringLiteral("compare_document_versions"), QStringLiteral("compare_versions"),
                     AiToolEffect::ReadInput | AiToolEffect::CreateTempFile);
    }

    if ((q.contains(QStringLiteral("word")) || q.contains(QStringLiteral("docx")))
        && (q.contains(QStringLiteral("структур")) || q.contains(QStringLiteral("structure")) || q.contains(QStringLiteral("inspect")))) {
        return route(QStringLiteral("inspect_word_structure"), QStringLiteral("inspect_word"), AiToolEffect::ReadInput);
    }

    if ((q.contains(QStringLiteral("созда")) || q.contains(QStringLiteral("выпуст")) || q.contains(QStringLiteral("build")) || q.contains(QStringLiteral("generate")))
        && (q.contains(QStringLiteral("docx")) || q.contains(QStringLiteral("word")) || q.contains(QStringLiteral("записк")))) {
        return route(QStringLiteral("build_gost_docx"), QStringLiteral("build_docx"),
                     AiToolEffect::CreateTempFile | AiToolEffect::ExportFile);
    }

    if (q.contains(QStringLiteral("посчита")) || q.contains(QStringLiteral("конверт"))
        || q.contains(QStringLiteral("convert")) || q.contains(QStringLiteral("calculate"))) {
        return route(QStringLiteral("engineering_calc"), QStringLiteral("calculate_or_convert"), AiToolEffect::None);
    }

    if (q.contains(QStringLiteral("найд")) || q.contains(QStringLiteral("поиск"))
        || q.contains(QStringLiteral("search")) || q.contains(QStringLiteral("lookup"))) {
        return route(QStringLiteral("web_search"), QStringLiteral("search_web"), AiToolEffect::Network);
    }

    return {};
}
