#include "AiExcelCellText.h"

#include <QDomDocument>
#include <QHash>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <cmath>

namespace AiExcelCellText {

QString cleanXml(const QString &text, bool *changedOut)
{
    QString out;
    out.reserve(text.size());
    for (int i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        const ushort u = c.unicode();
        if (c.isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate()) {
            out += c;
            out += text.at(++i);
        } else if (!c.isSurrogate() && u < 0xFFFE && (u >= 0x20 || u == 0x9 || u == 0xA || u == 0xD)) {
            out += c;
        }
    }
    if (changedOut) *changedOut = out.size() != text.size();
    return out;
}

QString numberText(double value)
{
    return QString::number(value, 'g', QLocale::FloatingPointShortest);
}

bool isPlainNumber(const QString &text, double *valueOut)
{
    static const QRegularExpression re(QStringLiteral("^-?(?:0|[1-9][0-9]*)(?:\\.[0-9]*[1-9])?$"));
    if (!re.match(text).hasMatch() || text == QLatin1String("-0")) return false;
    int digits = 0;
    for (QChar c : text) digits += c.isDigit();
    if (digits > 15) return false;
    const double v = text.toDouble();
    if (valueOut) *valueOut = v;
    return true;
}

Reading readNumber(const QString &text, double *valueOut)
{
    QString s = text.trimmed();
    s.replace(QChar(0x2212), QLatin1Char('-'));
    for (ushort space : {0x00A0, 0x202F, 0x2009}) s.replace(QChar(space), QLatin1Char(' '));

    static const QRegularExpression plain(QStringLiteral("^[+-]?(?:[0-9]+(?:[.,][0-9]+)?|[.,][0-9]+)$"));
    static const QRegularExpression spaced(QStringLiteral("^[+-]?[0-9]{1,3}(?: [0-9]{3})+(?:[.,][0-9]+)?$"));
    static const QRegularExpression commas(QStringLiteral("^[+-]?[0-9]{1,3}(?:(?:,[0-9]{3})+\\.[0-9]+|(?:,[0-9]{3}){2,})$"));
    static const QRegularExpression dots(QStringLiteral("^[+-]?[0-9]{1,3}(?:(?:\\.[0-9]{3})+,[0-9]+|(?:\\.[0-9]{3}){2,})$"));
    static const QRegularExpression unclear(QStringLiteral("^[+-]?[1-9][0-9]{0,2},[0-9]{3}$"));

    Reading reading = Reading::Exact;
    if (commas.match(s).hasMatch()) {
        s.remove(QLatin1Char(','));
    } else if (dots.match(s).hasMatch()) {
        s.remove(QLatin1Char('.'));
    } else if (spaced.match(s).hasMatch() || plain.match(s).hasMatch()) {
        if (unclear.match(s).hasMatch()) reading = Reading::Ambiguous;
        s.remove(QLatin1Char(' '));
    } else {
        return Reading::NotNumber;
    }
    s.replace(QLatin1Char(','), QLatin1Char('.'));
    bool ok = false;
    const double v = s.toDouble(&ok);
    if (!ok || !std::isfinite(v)) return Reading::NotNumber;
    if (valueOut) *valueOut = v;
    return reading;
}

QChar commaMeaning(const QStringList &columnTexts)
{
    static const QRegularExpression decimal(QStringLiteral("^[+-]?[0-9 ]*[0-9],(?:[0-9]{1,2}|[0-9]{4,})$|^[+-]?0,[0-9]+$|^[+-]?[0-9]{1,3}(?:[ .][0-9]{3})+,[0-9]+$"));
    static const QRegularExpression thousands(QStringLiteral("^[+-]?[0-9]{1,3}(?:(?:,[0-9]{3})+\\.[0-9]+|(?:,[0-9]{3}){2,})$"));
    bool isDecimal = false, isThousands = false;
    for (const QString &c : columnTexts) {
        const QString s = c.simplified();
        isDecimal = isDecimal || decimal.match(s).hasMatch();
        isThousands = isThousands || thousands.match(s).hasMatch();
    }
    if (isDecimal == isThousands) return QChar();
    return isDecimal ? QLatin1Char('.') : QLatin1Char(',');
}

Value interpret(const QString &text, Place place)
{
    Value r;
    bool cleaned = false;
    r.text = cleanXml(text, &cleaned);
    if (cleaned) r.note = QStringLiteral("из текста удалены управляющие символы, недопустимые в файле Excel");
    if (r.text.size() > 32767) {
        r.kind = Value::Kind::Rejected;
        r.note = QStringLiteral("текст длиннее 32767 знаков, предела ячейки Excel");
        return r;
    }
    if (place == Place::Text) return r;

    if (isPlainNumber(r.text.trimmed(), &r.number)) {
        r.kind = Value::Kind::Number;
        return r;
    }
    const Reading reading = readNumber(r.text, &r.number);
    if (reading == Reading::NotNumber) return r;
    int digits = 0;
    for (QChar c : r.text) digits += c.isDigit();
    static const QRegularExpression leadingZero(QStringLiteral("^\\s*[+-]?0[0-9]"));
    if (digits > 15 || leadingZero.match(r.text).hasMatch()) return r; // an account number or a code

    const QString asNumber = numberText(r.number);
    if (reading == Reading::Ambiguous) {
        r.note = QStringLiteral("«%1» можно прочитать как %2 или как %3; передайте число без запятой")
                     .arg(r.text.trimmed(), asNumber, QString(r.text.trimmed()).remove(QLatin1Char(',')));
        if (place == Place::Numbers) {
            r.kind = Value::Kind::Rejected;
        } else {
            r.note = QStringLiteral("записано как текст: ") + r.note;
        }
        return r;
    }
    if (place == Place::Numbers) {
        r.kind = Value::Kind::Number;
        r.note = QStringLiteral("«%1» записано как число %2").arg(r.text.trimmed(), asNumber);
    } else {
        r.note = QStringLiteral("«%1» записано как текст и не войдёт в суммы; для числа передайте %2").arg(r.text.trimmed(), asNumber);
    }
    return r;
}

namespace {

const QHash<QString, QString> &englishNames()
{
    static const QHash<QString, QString> names = {
        {QStringLiteral("СУММ"), QStringLiteral("SUM")}, {QStringLiteral("СУММЕСЛИ"), QStringLiteral("SUMIF")},
        {QStringLiteral("СУММЕСЛИМН"), QStringLiteral("SUMIFS")}, {QStringLiteral("СУММПРОИЗВ"), QStringLiteral("SUMPRODUCT")},
        {QStringLiteral("СРЗНАЧ"), QStringLiteral("AVERAGE")}, {QStringLiteral("СРЗНАЧЕСЛИ"), QStringLiteral("AVERAGEIF")},
        {QStringLiteral("СРЗНАЧЕСЛИМН"), QStringLiteral("AVERAGEIFS")}, {QStringLiteral("СЧЕТ"), QStringLiteral("COUNT")},
        {QStringLiteral("СЧЕТЗ"), QStringLiteral("COUNTA")}, {QStringLiteral("СЧЕТЕСЛИ"), QStringLiteral("COUNTIF")},
        {QStringLiteral("СЧЕТЕСЛИМН"), QStringLiteral("COUNTIFS")}, {QStringLiteral("СЧИТАТЬПУСТОТЫ"), QStringLiteral("COUNTBLANK")},
        {QStringLiteral("ЕСЛИ"), QStringLiteral("IF")}, {QStringLiteral("ЕСЛИОШИБКА"), QStringLiteral("IFERROR")},
        {QStringLiteral("ЕСНД"), QStringLiteral("IFNA")}, {QStringLiteral("И"), QStringLiteral("AND")},
        {QStringLiteral("ИЛИ"), QStringLiteral("OR")}, {QStringLiteral("НЕ"), QStringLiteral("NOT")},
        {QStringLiteral("ОКРУГЛ"), QStringLiteral("ROUND")}, {QStringLiteral("ОКРУГЛВВЕРХ"), QStringLiteral("ROUNDUP")},
        {QStringLiteral("ОКРУГЛВНИЗ"), QStringLiteral("ROUNDDOWN")}, {QStringLiteral("ОКРВВЕРХ"), QStringLiteral("CEILING")},
        {QStringLiteral("ОКРВНИЗ"), QStringLiteral("FLOOR")}, {QStringLiteral("ЦЕЛОЕ"), QStringLiteral("INT")},
        {QStringLiteral("ОСТАТ"), QStringLiteral("MOD")}, {QStringLiteral("КОРЕНЬ"), QStringLiteral("SQRT")},
        {QStringLiteral("СТЕПЕНЬ"), QStringLiteral("POWER")}, {QStringLiteral("ПРОИЗВЕД"), QStringLiteral("PRODUCT")},
        {QStringLiteral("МАКС"), QStringLiteral("MAX")}, {QStringLiteral("МИН"), QStringLiteral("MIN")},
        {QStringLiteral("ВПР"), QStringLiteral("VLOOKUP")}, {QStringLiteral("ГПР"), QStringLiteral("HLOOKUP")},
        {QStringLiteral("ИНДЕКС"), QStringLiteral("INDEX")}, {QStringLiteral("ПОИСКПОЗ"), QStringLiteral("MATCH")},
        {QStringLiteral("ПРОСМОТРХ"), QStringLiteral("XLOOKUP")}, {QStringLiteral("ПРОМЕЖУТОЧНЫЕ.ИТОГИ"), QStringLiteral("SUBTOTAL")},
        {QStringLiteral("АГРЕГАТ"), QStringLiteral("AGGREGATE")}, {QStringLiteral("ТЕКСТ"), QStringLiteral("TEXT")},
        {QStringLiteral("ЗНАЧЕН"), QStringLiteral("VALUE")}, {QStringLiteral("СЦЕПИТЬ"), QStringLiteral("CONCATENATE")},
        {QStringLiteral("СЦЕП"), QStringLiteral("CONCAT")}, {QStringLiteral("ЛЕВСИМВ"), QStringLiteral("LEFT")},
        {QStringLiteral("ПРАВСИМВ"), QStringLiteral("RIGHT")}, {QStringLiteral("ПСТР"), QStringLiteral("MID")},
        {QStringLiteral("ДЛСТР"), QStringLiteral("LEN")}, {QStringLiteral("СЖПРОБЕЛЫ"), QStringLiteral("TRIM")},
        {QStringLiteral("СТРОЧН"), QStringLiteral("LOWER")}, {QStringLiteral("ПРОПИСН"), QStringLiteral("UPPER")},
        {QStringLiteral("ПОДСТАВИТЬ"), QStringLiteral("SUBSTITUTE")}, {QStringLiteral("СЕГОДНЯ"), QStringLiteral("TODAY")},
        {QStringLiteral("ДАТА"), QStringLiteral("DATE")}, {QStringLiteral("ГОД"), QStringLiteral("YEAR")},
        {QStringLiteral("МЕСЯЦ"), QStringLiteral("MONTH")}, {QStringLiteral("ДЕНЬ"), QStringLiteral("DAY")},
        {QStringLiteral("ЕПУСТО"), QStringLiteral("ISBLANK")}, {QStringLiteral("ЕЧИСЛО"), QStringLiteral("ISNUMBER")},
        {QStringLiteral("ЕТЕКСТ"), QStringLiteral("ISTEXT")}, {QStringLiteral("ЕОШИБКА"), QStringLiteral("ISERROR")},
        {QStringLiteral("ЕНД"), QStringLiteral("ISNA")}, {QStringLiteral("СТРОКА"), QStringLiteral("ROW")},
        {QStringLiteral("СТОЛБЕЦ"), QStringLiteral("COLUMN")}, {QStringLiteral("ЧСТРОК"), QStringLiteral("ROWS")},
        {QStringLiteral("ЧИСЛСТОЛБ"), QStringLiteral("COLUMNS")}, {QStringLiteral("СМЕЩ"), QStringLiteral("OFFSET")},
        {QStringLiteral("ДВССЫЛ"), QStringLiteral("INDIRECT")}, {QStringLiteral("ВЫБОР"), QStringLiteral("CHOOSE")},
        {QStringLiteral("ПИ"), QStringLiteral("PI")}, {QStringLiteral("ИСТИНА"), QStringLiteral("TRUE")},
        {QStringLiteral("ЛОЖЬ"), QStringLiteral("FALSE")}};
    return names;
}

/// Functions added after Excel 2007 are stored with a prefix; without it Excel shows #NAME?.
QString storedFunctionName(const QString &upper)
{
    static const QSet<QString> xlfn = {
        QStringLiteral("AGGREGATE"), QStringLiteral("CEILING.MATH"), QStringLiteral("CONCAT"), QStringLiteral("DAYS"),
        QStringLiteral("FLOOR.MATH"), QStringLiteral("FORMULATEXT"), QStringLiteral("IFNA"), QStringLiteral("IFS"),
        QStringLiteral("ISOWEEKNUM"), QStringLiteral("MAXIFS"), QStringLiteral("MINIFS"),
        QStringLiteral("NUMBERVALUE"), QStringLiteral("SEQUENCE"), QStringLiteral("SWITCH"), QStringLiteral("TEXTAFTER"),
        QStringLiteral("TEXTBEFORE"), QStringLiteral("TEXTJOIN"), QStringLiteral("UNIQUE"), QStringLiteral("XLOOKUP"),
        QStringLiteral("XMATCH"), QStringLiteral("SORTBY"), QStringLiteral("STDEV.S"), QStringLiteral("STDEV.P"),
        QStringLiteral("VAR.S"), QStringLiteral("VAR.P"), QStringLiteral("RANK.EQ"), QStringLiteral("PERCENTILE.INC")};
    if (upper == QLatin1String("AGGREGATE")) return upper; // stored as is since Excel 2010
    if (upper == QLatin1String("FILTER") || upper == QLatin1String("SORT")) return QStringLiteral("_xlfn._xlws.") + upper;
    return xlfn.contains(upper) ? QStringLiteral("_xlfn.") + upper : upper;
}

} // namespace

bool storageFormula(const QString &input, QString &out, QString *errOut)
{
    auto fail = [&](const QString &why) {
        if (errOut) *errOut = QStringLiteral("формула «%1» не записана: %2").arg(input.trimmed().left(200), why);
        return false;
    };
    QString f = cleanXml(input).trimmed();
    if (f.startsWith(QLatin1Char('='))) f = f.mid(1).trimmed();
    if (f.isEmpty()) return fail(QStringLiteral("она пуста"));
    static const QRegularExpression notFormula(QStringLiteral("^[=*/^,;)<>&%]|[-+*/^,;(<>=&]$"));
    if (f.contains(notFormula)) return fail(QStringLiteral("это не формула Excel"));
    if (f.size() > 8192) return fail(QStringLiteral("она длиннее 8192 знаков, предела Excel"));

    // Pieces of code between texts, quoted sheet names, [structured references] and {constants}.
    struct Piece { QString text; bool code; };
    QList<Piece> pieces;
    QString cur;
    int parens = 0;
    for (int i = 0; i < f.size();) {
        const QChar c = f.at(i);
        int end = -1;
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            for (int k = i + 1; k < f.size(); ++k) {
                if (f.at(k) != c) continue;
                if (k + 1 < f.size() && f.at(k + 1) == c) {
                    ++k;
                    continue;
                }
                end = k;
                break;
            }
            if (end < 0) return fail(QStringLiteral("не закрыта кавычка"));
        } else if (c == QLatin1Char('[')) {
            int depth = 0;
            for (int k = i; k < f.size() && end < 0; ++k) {
                if (f.at(k) == QLatin1Char('\'')) ++k; // escapes the next character of a column name
                else if (f.at(k) == QLatin1Char('[')) ++depth;
                else if (f.at(k) == QLatin1Char(']') && --depth == 0) end = k;
            }
            if (end < 0) return fail(QStringLiteral("не закрыта скобка ["));
        } else if (c == QLatin1Char('{')) {
            end = f.indexOf(QLatin1Char('}'), i);
            if (end < 0) return fail(QStringLiteral("не закрыта скобка {"));
        }
        if (end >= 0) {
            pieces.append({cur, true});
            cur.clear();
            pieces.append({f.mid(i, end - i + 1), false});
            i = end + 1;
            continue;
        }
        if (c == QLatin1Char('(')) ++parens;
        if (c == QLatin1Char(')') && --parens < 0) return fail(QStringLiteral("лишняя закрывающая скобка"));
        cur += c;
        ++i;
    }
    pieces.append({cur, true});
    if (parens != 0) return fail(QStringLiteral("не закрыта круглая скобка"));

    // In files the separator is a comma and the decimal sign is a point. A semicolon outside of
    // constants means the formula is written the way a Russian Excel shows it.
    bool semicolons = false;
    for (const Piece &p : pieces) semicolons = semicolons || (p.code && p.text.contains(QLatin1Char(';')));
    static const QRegularExpression decimalComma(QStringLiteral("(?<![A-Za-zА-Яа-яЁё0-9$.])([0-9]+),([0-9]+)"));
    static const QRegularExpression name(QStringLiteral("(?<![\\w.$])([A-Za-zА-Яа-яЁё_][\\w.]*)(\\s*\\()?"), QRegularExpression::UseUnicodePropertiesOption);
    out.clear();
    for (int i = 0; i < pieces.size(); ++i) {
        const Piece &p = pieces.at(i);
        if (!p.code) {
            out += p.text;
            continue;
        }
        QString t = p.text;
        if (semicolons) {
            t.replace(decimalComma, QStringLiteral("\\1.\\2"));
            if (t.contains(QLatin1Char(','))) return fail(QStringLiteral("в ней смешаны разделители «;» и «,»"));
            t.replace(QLatin1Char(';'), QLatin1Char(','));
        }
        QString done;
        int pos = 0;
        auto it = name.globalMatch(t);
        while (it.hasNext()) {
            const auto m = it.next();
            const bool call = !m.captured(2).isEmpty();
            QString upper = m.captured(1).toUpper();
            const QString key = QString(upper).replace(QChar(0x0401), QChar(0x0415)); // Ё -> Е
            const bool constant = key == QStringLiteral("ИСТИНА") || key == QStringLiteral("ЛОЖЬ");
            static const QRegularExpression cyrillic(QStringLiteral("[А-Яа-яЁё]"));
            QString repl;
            if (englishNames().contains(key) && (call || constant)) repl = englishNames().value(key);
            else if (call && upper.contains(cyrillic)) return fail(QStringLiteral("неизвестна функция %1; используйте английские имена функций").arg(m.captured(1)));
            if (upper == QLatin1String("LET") || upper == QLatin1String("LAMBDA")) return fail(QStringLiteral("функция %1 не поддерживается; запишите вычисление без неё").arg(upper));
            if (call && storedFunctionName(repl.isEmpty() ? upper : repl) != upper) repl = storedFunctionName(repl.isEmpty() ? upper : repl);
            if (repl.isEmpty()) continue;
            done += t.mid(pos, m.capturedStart(1) - pos) + repl;
            pos = m.capturedEnd(1);
        }
        out += done + t.mid(pos);
    }
    return true;
}

void requireCalcOnLoad(QDomDocument &workbook)
{
    QDomElement root = workbook.documentElement();
    QDomElement calcPr = root.firstChildElement(QStringLiteral("calcPr"));
    if (calcPr.isNull()) {
        calcPr = workbook.createElement(QStringLiteral("calcPr"));
        calcPr.setAttribute(QStringLiteral("calcId"), QStringLiteral("191029"));
        static const QSet<QString> before = {
            QStringLiteral("fileVersion"), QStringLiteral("fileSharing"), QStringLiteral("workbookPr"),
            QStringLiteral("workbookProtection"), QStringLiteral("bookViews"), QStringLiteral("sheets"),
            QStringLiteral("functionGroups"), QStringLiteral("externalReferences"), QStringLiteral("definedNames")};
        QDomElement last;
        for (QDomElement e = root.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) if (before.contains(e.tagName())) last = e;
        if (last.isNull()) root.appendChild(calcPr);
        else root.insertAfter(calcPr, last);
    }
    calcPr.setAttribute(QStringLiteral("fullCalcOnLoad"), QStringLiteral("1"));
}

} // namespace AiExcelCellText
