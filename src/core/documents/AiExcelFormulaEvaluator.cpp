#include "AiExcelFormulaEvaluator.h"
#include "AiExcelCellText.h"
#include "AiOoxmlPackage.h"

#include "AiToolCancellation.h"

#include <QDomDocument>
#include <QJsonArray>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QtMath>
#include <algorithm>
#include <cmath>

namespace {

QString evLocalTag(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString t = el.tagName();
    const int c = t.indexOf(QLatin1Char(':'));
    return c >= 0 ? t.mid(c + 1) : t;
}

QString evAttrLocal(const QDomElement &el, const QString &localName)
{
    if (el.isNull()) return {};
    const QDomNamedNodeMap attrs = el.attributes();
    for (int i = 0; i < attrs.count(); ++i) {
        const QDomAttr a = attrs.item(i).toAttr();
        const QString n = a.name();
        const int c = n.indexOf(QLatin1Char(':'));
        const QString loc = (c >= 0) ? n.mid(c + 1) : n;
        if (loc == localName) return a.value();
    }
    return {};
}

QDomElement evFirstChildByLocal(const QDomElement &parent, const QString &localName)
{
    for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (evLocalTag(ch) == localName) return ch;
    }
    return {};
}

QByteArray serializeEvDomUtf8(const QDomDocument &dom)
{
    QByteArray raw = dom.toByteArray(-1);
    if (!raw.trimmed().startsWith("<?xml")) {
        raw.prepend("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n");
    }
    return raw;
}

bool parseEvDomStrict(const QByteArray &xmlBytes, QDomDocument &domOut, QString *errOut)
{
    return AiExcelWorkbookModel::parseSpreadsheetXml(xmlBytes, domOut, errOut);
}

qint64 evCellKey(int row, int col)
{
    return (static_cast<qint64>(row) << 20) | static_cast<qint64>(col);
}

bool parseEvCellCoord(const QString &refRaw, int &rowOut, int &colOut)
{
    static const QRegularExpression re(QStringLiteral("^\\$?([A-Za-z]{1,3})\\$?(\\d{1,7})$"));
    const auto m = re.match(refRaw.trimmed());
    if (!m.hasMatch()) return false;
    const QString colStr = m.captured(1).toUpper();
    int col = 0;
    for (const QChar ch : colStr) {
        col = col * 26 + (ch.unicode() - 'A' + 1);
    }
    bool ok = false;
    const int row = m.captured(2).toInt(&ok);
    if (!ok || row <= 0 || col <= 0 || row > 1048576 || col > 16384) return false;
    rowOut = row;
    colOut = col;
    return true;
}

QString evColToLetters(int col)
{
    QString out;
    int n = col;
    while (n > 0) {
        const int rem = (n - 1) % 26;
        out.prepend(QChar('A' + rem));
        n = (n - 1) / 26;
    }
    return out;
}

QString normalizeSheetNameToken(QString raw)
{
    raw = raw.trimmed();
    if (raw.startsWith(QLatin1Char('\'')) && raw.endsWith(QLatin1Char('\'')) && raw.size() >= 2) {
        raw = raw.mid(1, raw.size() - 2);
        raw.replace(QStringLiteral("''"), QStringLiteral("'"));
    }
    return raw;
}

QString makeAddress(const QString &sheet, int row, int col)
{
    return sheet + QLatin1Char('!') + evColToLetters(col) + QString::number(row);
}

AiExcelEvalValue makeNumVal(double v)
{
    if (!std::isfinite(v)) {
        AiExcelEvalValue err;
        err.kind = AiExcelEvalValue::Kind::Error;
        err.errorCode = QStringLiteral("#NUM!");
        return err;
    }
    AiExcelEvalValue val;
    val.kind = AiExcelEvalValue::Kind::Number;
    val.numberValue = v == 0.0 ? 0.0 : v;
    return val;
}

AiExcelEvalValue makeStrVal(const QString &s)
{
    AiExcelEvalValue val;
    val.kind = AiExcelEvalValue::Kind::String;
    val.stringValue = s;
    return val;
}

AiExcelEvalValue makeBoolVal(bool b)
{
    AiExcelEvalValue val;
    val.kind = AiExcelEvalValue::Kind::Bool;
    val.boolValue = b;
    return val;
}

AiExcelEvalValue makeErrVal(const QString &code)
{
    AiExcelEvalValue val;
    val.kind = AiExcelEvalValue::Kind::Error;
    val.errorCode = code;
    return val;
}

AiExcelEvalValue makeUnknownVal(const QString &reason)
{
    AiExcelEvalValue val;
    val.kind = AiExcelEvalValue::Kind::Unknown;
    val.unknownReason = reason;
    return val;
}

constexpr int kMaxSheetRow = 1048576;
constexpr int kMaxSheetCol = 16384;
constexpr qint64 kMaxRangeCells = 1000000;
constexpr qint64 kMaxArrayCells = 250000;
constexpr int kMaxNesting = 100; // Excel allows 64 levels; a damaged file must not exhaust the stack

using Value = AiExcelEvalValue;
using Kind = AiExcelEvalValue::Kind;

/// What a part of a formula evaluates to: one value, a reference to cells or a calculated array.
/// A reference stays a reference: SUM, COUNTIF, INDEX and ISBLANK treat cells and values differently.
struct ExprValue
{
    enum class Shape { Single, Ref, Array };
    Shape shape = Shape::Single;
    bool omitted = false; // an empty argument, as in INDEX(A1:C9,,2)
    Value single;
    int sheet1 = -1;      // Ref: the first and the last sheet of a 3D reference
    int sheet2 = -1;
    int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
    QList<Value> items;   // Array: row by row
    int rows = 1, cols = 1;
    int fullRows = 1, fullCols = 1; // larger than rows/cols: the last line stands for all blank ones below

    ExprValue() = default;
    ExprValue(const Value &v) : single(v) {}
};

/// Cell values during one calculation. Blank cells are absent; a formula that is not calculated yet
/// is Unknown without a reason.
struct ValueStore
{
    struct Sheet
    {
        const AiExcelSheetSnapshot *snap = nullptr;
        QHash<qint64, Value> values;
        QSet<qint64> subtotals;
        QList<int> hiddenRows;
    };
    struct ArrayResult
    {
        ExprValue value;
        bool hiddenHit = false;
        QStringList hiddenCells;
    };
    QList<Sheet> sheets;
    QHash<QString, int> byName;
    QHash<QString, ArrayResult> arrays; // results of {=...} formulas by "sheet!range"
    int usedRows = 1; // one more than the last used row of any sheet
    int usedCols = 1;
    bool date1904 = false;

    explicit ValueStore(const AiExcelWorkbookModel &model) : date1904(model.date1904)
    {
        for (const AiExcelSheetSnapshot &sh : model.sheets) {
            Sheet s;
            s.snap = &sh;
            s.hiddenRows = sh.hiddenRows.values();
            std::sort(s.hiddenRows.begin(), s.hiddenRows.end());
            s.values.reserve(sh.cells.size());
            for (auto it = sh.cells.constBegin(); it != sh.cells.constEnd(); ++it) {
                const AiExcelCellSnapshot &cs = it.value();
                usedRows = qMax(usedRows, int(it.key() >> 20) + 1);
                usedCols = qMax(usedCols, int(it.key() & 0xFFFFF) + 1);
                if (cs.hasSubtotal) s.subtotals.insert(it.key());
                const bool isFormula = !cs.formula.trimmed().isEmpty() || !cs.expandedFormula.trimmed().isEmpty();
                const Value v = isFormula ? makeUnknownVal(QString()) : constantOf(cs);
                if (v.kind != Kind::Empty) s.values.insert(it.key(), v);
            }
            byName.insert(sh.name.toLower(), sheets.size());
            sheets.append(s);
        }
        usedRows = qMin(usedRows, kMaxSheetRow);
        usedCols = qMin(usedCols, kMaxSheetCol);
    }

    int sheetIndex(const QString &name) const { return byName.value(name.toLower(), -1); }

    static Value constantOf(const AiExcelCellSnapshot &cs)
    {
        const QString cached = cs.cachedValue.trimmed();
        if (cs.valueType == QLatin1String("error") || cs.isError) return makeErrVal(cached.isEmpty() ? QStringLiteral("#VALUE!") : cached);
        if (cs.valueType == QLatin1String("empty")) return {};
        if (cs.type == QLatin1String("b")) return makeBoolVal(cached == QLatin1String("1") || cached.compare(QLatin1String("TRUE"), Qt::CaseInsensitive) == 0);
        if (cs.hasNumeric) return makeNumVal(cs.numericValue);
        if (!cs.hasCachedValue) return {};
        const bool text = cs.type == QLatin1String("s") || cs.type == QLatin1String("inlineStr") || cs.type == QLatin1String("str");
        bool ok = false;
        const double d = text ? 0.0 : cached.toDouble(&ok);
        return ok && std::isfinite(d) ? makeNumVal(d) : makeStrVal(cs.cachedValue);
    }
};

enum class Rounding { Nearest, Up, Down }; // Up is away from zero, Down is towards zero

/// Rounds the 15 digits Excel shows: 9520.79 * 100 is not exactly 952079 in binary, and money
/// amounts must not change because of that.
double roundDecimal(double x, double digitsArg, Rounding mode)
{
    if (x == 0.0 || !std::isfinite(x)) return x;
    const int digits = int(qBound(-400.0, std::trunc(digitsArg), 400.0));
    const QString s = QString::number(std::fabs(x), 'e', 14); // d.dddddddddddddde+XX
    const int expPos = s.indexOf(QLatin1Char('e'));
    const QString d = s.left(1) + s.mid(2, expPos - 2);
    const int keep = s.mid(expPos + 1).toInt() + 1 + digits;
    if (keep >= d.size()) return x;
    bool up = false;
    if (mode == Rounding::Nearest) up = keep >= 0 && d.at(keep) >= QLatin1Char('5');
    if (mode == Rounding::Up) {
        for (int i = qMax(0, keep); i < d.size(); ++i) up = up || d.at(i) != QLatin1Char('0');
    }
    const qint64 n = (keep > 0 ? d.left(keep).toLongLong() : 0) + (up ? 1 : 0);
    const double r = QStringLiteral("%1e%2").arg(n).arg(-digits).toDouble();
    return x < 0 ? -r : r;
}

/// Excel compares numbers by their 15 significant digits: 0.1+0.2=0.3 is TRUE.
int compareNumbers(double a, double b)
{
    if (a == b) return 0;
    if (std::fabs(a - b) <= 1e-14 * qMax(std::fabs(a), std::fabs(b)) &&
        QString::number(a, 'e', 14) == QString::number(b, 'e', 14)) return 0;
    return a < b ? -1 : 1;
}

/// A sum whose terms cancel out except for the binary rounding error is 0, as in Excel.
double addNumbers(double a, double b)
{
    const double r = a + b;
    return std::fabs(r) < 1e-15 * qMax(std::fabs(a), std::fabs(b)) ? 0.0 : r;
}

/// Number formats of TEXT that read the same everywhere except for the separators. False: not supported.
class TextFormat
{
public:
    static bool apply(double v, const QString &format, bool date1904, QString &out)
    {
        QStringList sections(QString{});
        for (int i = 0; i < format.size(); ++i) {
            const QChar ch = format.at(i);
            if (ch == QLatin1Char(';')) { sections.append(QString()); continue; }
            sections.last() += ch;
            if (ch == QLatin1Char('\\') && i + 1 < format.size()) sections.last() += format.at(++i);
            if (ch == QLatin1Char('"')) {
                while (++i < format.size()) {
                    sections.last() += format.at(i);
                    if (format.at(i) == QLatin1Char('"')) break;
                }
            }
        }
        if (sections.size() > 4) return false;
        QString section = sections.first();
        bool minus = v < 0;
        if (v < 0 && sections.size() >= 2) { section = sections.at(1); minus = false; }
        if (v == 0 && sections.size() >= 3) section = sections.at(2);
        QList<Part> parts;
        if (!split(section, parts)) return false;
        bool digits = false, dates = false;
        for (const Part &p : parts) {
            digits = digits || p.kind == Part::Digit;
            dates = dates || p.kind == Part::Date;
        }
        if (digits && dates) return false;
        if (dates) return !minus && v >= 0 && dateText(v, parts, date1904, out);
        if (digits) return numberText(std::fabs(v), minus, parts, out);
        out.clear();
        for (const Part &p : parts) {
            if (p.kind != Part::Literal) return false;
            out += p.text;
        }
        return !minus || out.isEmpty();
    }

private:
    struct Part
    {
        enum Kind { Literal, Digit, Point, Comma, Percent, Date };
        Kind kind;
        QString text;
    };

    static bool split(const QString &section, QList<Part> &out)
    {
        for (int i = 0; i < section.size(); ++i) {
            const QChar ch = section.at(i);
            if (ch == QLatin1Char('"')) {
                const int end = section.indexOf(ch, i + 1);
                if (end < 0) return false;
                out.append({Part::Literal, section.mid(i + 1, end - i - 1)});
                i = end;
            } else if (ch == QLatin1Char('\\')) {
                if (++i >= section.size()) return false;
                out.append({Part::Literal, section.at(i)});
            } else if (ch == QLatin1Char('0') || ch == QLatin1Char('#')) {
                out.append({Part::Digit, ch});
            } else if (ch == QLatin1Char('.')) {
                out.append({Part::Point, ch});
            } else if (ch == QLatin1Char(',')) {
                out.append({Part::Comma, ch});
            } else if (ch == QLatin1Char('%')) {
                out.append({Part::Percent, ch});
            } else if (QStringLiteral("ymdhs").contains(ch.toLower())) {
                const int start = i;
                while (i + 1 < section.size() && section.at(i + 1).toLower() == ch.toLower()) ++i;
                out.append({Part::Date, section.mid(start, i - start + 1).toLower()});
            } else if (QStringLiteral(" -+()$:/!&'=<>{}").contains(ch) || ch == QChar(0x00A0) || ch == QChar(0x20AC) || ch == QChar(0x20BD)) {
                out.append({Part::Literal, ch});
            } else {
                return false;
            }
        }
        return true;
    }

    static bool numberText(double v, bool minus, const QList<Part> &parts, QString &out)
    {
        QString before, after, whole, fraction;
        bool point = false, thousands = false;
        int percents = 0;
        int last = -1;
        for (int i = 0; i < parts.size(); ++i) if (parts.at(i).kind == Part::Digit || parts.at(i).kind == Part::Point) last = i;
        bool started = false;
        for (int i = 0; i < parts.size(); ++i) {
            const Part &p = parts.at(i);
            if (p.kind == Part::Digit) {
                started = true;
                (point ? fraction : whole) += p.text;
            } else if (p.kind == Part::Point) {
                if (point) return false;
                started = point = true;
            } else if (p.kind == Part::Comma) {
                if (!started || point || i > last || parts.at(i + 1).kind != Part::Digit) return false; // scaling by thousands
                // "0,00" is a decimal comma of another locale, not a thousands separator.
                int run = 0;
                while (i + 1 + run < parts.size() && parts.at(i + 1 + run).kind == Part::Digit) ++run;
                if (run != 3) return false;
                thousands = true;
            } else {
                if (p.kind == Part::Percent) ++percents;
                if (started && i < last) return false; // 000-00-00
                (started ? after : before) += p.text;
            }
        }
        for (int i = 0; i < percents; ++i) v *= 100.0;
        v = roundDecimal(v, fraction.size(), Rounding::Nearest);
        if (v >= 1e15 || fraction.size() > 15 || (minus && v == 0.0)) return false;
        const QString text = QString::number(v, 'f', fraction.size());
        QString intPart = text.section(QLatin1Char('.'), 0, 0);
        QString decPart = text.section(QLatin1Char('.'), 1);
        const int firstZero = whole.indexOf(QLatin1Char('0'));
        const int minInt = firstZero < 0 ? 0 : whole.size() - firstZero;
        if (intPart == QLatin1String("0")) intPart.clear();
        intPart = intPart.rightJustified(minInt, QLatin1Char('0'));
        if (thousands) for (int i = intPart.size() - 3; i > 0; i -= 3) intPart.insert(i, QLatin1Char(','));
        const int minDec = fraction.lastIndexOf(QLatin1Char('0')) + 1;
        while (decPart.size() > minDec && decPart.endsWith(QLatin1Char('0'))) decPart.chop(1);
        out = (minus ? QStringLiteral("-") : QString()) + before + intPart + (point ? QStringLiteral(".") : QString()) + decPart + after;
        return true;
    }

    static bool dateText(double v, const QList<Part> &parts, bool date1904, QString &out)
    {
        qint64 day = qint64(std::floor(v));
        qint64 secs = qRound64((v - double(day)) * 86400.0);
        if (secs >= 86400) { ++day; secs -= 86400; }
        if (day > 2958465 || (!date1904 && (day == 0 || day == 60))) return false; // 0 and 29.02.1900 exist in Excel only
        const QDate date = date1904 ? QDate(1904, 1, 1).addDays(day) : QDate(1899, 12, day < 60 ? 31 : 30).addDays(day);
        QList<int> codes;
        for (int i = 0; i < parts.size(); ++i) if (parts.at(i).kind == Part::Date) codes.append(i);
        out.clear();
        for (int i = 0; i < parts.size(); ++i) {
            const Part &p = parts.at(i);
            if (p.kind == Part::Percent) return false;
            if (p.kind != Part::Date) { out += p.text; continue; }
            const QChar code = p.text.at(0);
            int n = 0;
            if (code == QLatin1Char('y')) {
                out += p.text.size() <= 2 ? QStringLiteral("%1").arg(date.year() % 100, 2, 10, QLatin1Char('0')) : QString::number(date.year());
                continue;
            }
            if (p.text.size() > 2) return false; // names of days and months
            if (code == QLatin1Char('d')) n = date.day();
            else if (code == QLatin1Char('h')) n = int(secs / 3600);
            else if (code == QLatin1Char('s')) n = int(secs % 60);
            else {
                const int at = codes.indexOf(i);
                const bool minute = (at > 0 && parts.at(codes.at(at - 1)).text.at(0) == QLatin1Char('h')) ||
                    (at + 1 < codes.size() && parts.at(codes.at(at + 1)).text.at(0) == QLatin1Char('s'));
                n = minute ? int(secs / 60 % 60) : date.month();
            }
            out += p.text.size() == 2 ? QStringLiteral("%1").arg(n, 2, 10, QLatin1Char('0')) : QString::number(n);
        }
        return true;
    }
};
struct Token
{
    enum Kind {
        End = 0,
        Number,
        String,
        Bool,
        Error,
        Ident,
        LParen,
        RParen,
        Comma,
        Semicolon,
        Plus,
        Minus,
        Star,
        Slash,
        Caret,
        Percent,
        Amp,
        Eq,
        Ne,
        Lt,
        Le,
        Gt,
        Ge,
        Colon,
        Bang
    };
    Kind kind = End;
    QString text;
    double numVal = 0.0;
    bool boolVal = false;
};

QList<Token> tokenizeFormula(const QString &formula, QString *errReason)
{
    QList<Token> tokens;
    QString s = formula.trimmed();
    if (s.startsWith(QLatin1Char('='))) s = s.mid(1).trimmed();

    int i = 0;
    const int n = s.size();
    while (i < n) {
        const QChar ch = s.at(i);
        if (ch.isSpace()) {
            ++i;
            continue;
        }
        if (ch == QLatin1Char('"')) {
            ++i;
            QString lit;
            bool closed = false;
            while (i < n) {
                if (s.at(i) == QLatin1Char('"')) {
                    if (i + 1 < n && s.at(i + 1) == QLatin1Char('"')) {
                        lit.append(QLatin1Char('"'));
                        i += 2;
                        continue;
                    }
                    ++i;
                    closed = true;
                    break;
                }
                lit.append(s.at(i));
                ++i;
            }
            if (!closed) {
                if (errReason) *errReason = QStringLiteral("unterminated_string_literal");
                return {};
            }
            Token t;
            t.kind = Token::String;
            t.text = lit;
            tokens.append(t);
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            const int start = i;
            ++i;
            bool closed = false;
            while (i < n) {
                if (s.at(i) == QLatin1Char('\'')) {
                    if (i + 1 < n && s.at(i + 1) == QLatin1Char('\'')) {
                        i += 2;
                        continue;
                    }
                    ++i;
                    closed = true;
                    break;
                }
                ++i;
            }
            if (!closed) {
                if (errReason) *errReason = QStringLiteral("unterminated_quoted_sheet");
                return {};
            }
            Token t;
            t.kind = Token::Ident;
            t.text = s.mid(start, i - start);
            tokens.append(t);
            continue;
        }
        if (ch == QLatin1Char('#')) {
            const int start = i;
            ++i;
            while (i < n && (s.at(i).isLetterOrNumber() || s.at(i) == QLatin1Char('/') ||
                             s.at(i) == QLatin1Char('!') || s.at(i) == QLatin1Char('?'))) {
                const QChar cur = s.at(i);
                ++i;
                if (cur == QLatin1Char('!') || cur == QLatin1Char('?')) break;
            }
            Token t;
            t.kind = Token::Error;
            t.text = s.mid(start, i - start).toUpper();
            tokens.append(t);
            continue;
        }
        if (ch == QLatin1Char('(')) { tokens.append({Token::LParen, QStringLiteral("("), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char(')')) { tokens.append({Token::RParen, QStringLiteral(")"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char(',')) { tokens.append({Token::Comma, QStringLiteral(","), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char(';')) { tokens.append({Token::Semicolon, QStringLiteral(";"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('+')) { tokens.append({Token::Plus, QStringLiteral("+"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('-')) { tokens.append({Token::Minus, QStringLiteral("-"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('*')) { tokens.append({Token::Star, QStringLiteral("*"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('/')) { tokens.append({Token::Slash, QStringLiteral("/"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('^')) { tokens.append({Token::Caret, QStringLiteral("^"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('%')) { tokens.append({Token::Percent, QStringLiteral("%"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('&')) { tokens.append({Token::Amp, QStringLiteral("&"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char(':')) { tokens.append({Token::Colon, QStringLiteral(":"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('!')) { tokens.append({Token::Bang, QStringLiteral("!"), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('=')) { tokens.append({Token::Eq, QStringLiteral("="), 0.0, false}); ++i; continue; }
        if (ch == QLatin1Char('<')) {
            if (i + 1 < n && s.at(i + 1) == QLatin1Char('>')) {
                tokens.append({Token::Ne, QStringLiteral("<>"), 0.0, false}); i += 2;
            } else if (i + 1 < n && s.at(i + 1) == QLatin1Char('=')) {
                tokens.append({Token::Le, QStringLiteral("<="), 0.0, false}); i += 2;
            } else {
                tokens.append({Token::Lt, QStringLiteral("<"), 0.0, false}); ++i;
            }
            continue;
        }
        if (ch == QLatin1Char('>')) {
            if (i + 1 < n && s.at(i + 1) == QLatin1Char('=')) {
                tokens.append({Token::Ge, QStringLiteral(">="), 0.0, false}); i += 2;
            } else {
                tokens.append({Token::Gt, QStringLiteral(">"), 0.0, false}); ++i;
            }
            continue;
        }
        if (ch.isDigit() || (ch == QLatin1Char('.') && i + 1 < n && s.at(i + 1).isDigit())) {
            const int start = i;
            bool sawDot = false;
            while (i < n && (s.at(i).isDigit() || (!sawDot && s.at(i) == QLatin1Char('.')))) {
                if (s.at(i) == QLatin1Char('.')) sawDot = true;
                ++i;
            }
            if (i < n && (s.at(i) == QLatin1Char('e') || s.at(i) == QLatin1Char('E'))) {
                const int expPos = i++;
                if (i < n && (s.at(i) == QLatin1Char('+') || s.at(i) == QLatin1Char('-'))) ++i;
                if (i < n && s.at(i).isDigit()) {
                    while (i < n && s.at(i).isDigit()) ++i;
                } else {
                    i = expPos;
                }
            }
            bool ok = false;
            const QString numStr = s.mid(start, i - start);
            const double val = numStr.toDouble(&ok);
            if (!ok) {
                if (errReason) *errReason = QStringLiteral("invalid_number:%1").arg(numStr);
                return {};
            }
            Token t;
            t.kind = Token::Number;
            t.text = numStr;
            t.numVal = val;
            tokens.append(t);
            continue;
        }
        if (ch.isLetter() || ch == QLatin1Char('_') || ch == QLatin1Char('$') || ch == QLatin1Char('\\')) {
            const int start = i;
            while (i < n && (s.at(i).isLetterOrNumber() || s.at(i) == QLatin1Char('_') ||
                             s.at(i) == QLatin1Char('.') || s.at(i) == QLatin1Char('$') ||
                             s.at(i) == QLatin1Char('\\'))) {
                ++i;
            }
            const QString ident = s.mid(start, i - start);
            const QString upper = ident.toUpper();
            if (upper == QLatin1String("TRUE") || upper == QLatin1String("FALSE")) {
                // Only treat as Bool literal when not immediately followed by ! or (
                if (i >= n || (s.at(i) != QLatin1Char('!') && s.at(i) != QLatin1Char('('))) {
                    Token t;
                    t.kind = Token::Bool;
                    t.text = upper;
                    t.boolVal = (upper == QLatin1String("TRUE"));
                    tokens.append(t);
                    continue;
                }
            }
            Token t;
            t.kind = Token::Ident;
            t.text = ident;
            tokens.append(t);
            continue;
        }
        if (errReason) *errReason = QStringLiteral("unsupported_token:%1").arg(ch);
        return {};
    }
    tokens.append({Token::End, QString(), 0.0, false});
    return tokens;
}

enum class TextNumber { No, Yes, Locale };

/// Numbers written as text. "12,5", "1 234", "01.02.2024" depend on the regional settings of the
/// computer that opens the file, so they are reported instead of guessed.
TextNumber numberFromText(const QString &raw, bool date1904, double &out)
{
    const QString t = raw.trimmed();
    if (t.isEmpty() || (!t.at(0).isDigit() && !QStringLiteral("+-.,($€₽").contains(t.at(0)))) return TextNumber::No;
    static const QRegularExpression plain(QStringLiteral("^[+-]?(?:[0-9]+(?:\\.[0-9]*)?|\\.[0-9]+)(?:[eE][+-]?[0-9]+)?\\s*%?$"));
    if (plain.match(t).hasMatch()) {
        const bool percent = t.endsWith(QLatin1Char('%'));
        out = (percent ? t.chopped(1).trimmed() : t).toDouble() / (percent ? 100.0 : 1.0);
        return std::isfinite(out) ? TextNumber::Yes : TextNumber::No;
    }
    static const QRegularExpression iso(QStringLiteral("^[0-9]{4}-[0-9]{2}-[0-9]{2}(?:[T ][0-9]{2}:[0-9]{2}(?::[0-9]{2})?)?$"));
    if (iso.match(t).hasMatch()) {
        QString d = t;
        if (AiExcelWorkbookModel::isoDateToSerial(d.replace(QLatin1Char(' '), QLatin1Char('T')), date1904, out)) return TextNumber::Yes;
        return TextNumber::No;
    }
    static const QRegularExpression maybe(QStringLiteral("^[\\d\\s\\x{00A0}\\x{202F}.,:/+%$€₽()'-]*\\d[\\d\\s\\x{00A0}\\x{202F}.,:/+%$€₽()'-]*$"));
    return maybe.match(t).hasMatch() ? TextNumber::Locale : TextNumber::No;
}

class EvalEngine
{
public:
    EvalEngine(const AiExcelWorkbookModel &model, ValueStore &store) : m_model(model), m_store(store) {}

    bool dependsOnHiddenRows = false;
    QStringList hiddenRowCells;
    bool hitPending = false; // the formula reads a cell that is not calculated yet

    Value evalCell(int sheet, const AiExcelCellSnapshot &cs)
    {
        const QString &expr = !cs.resolvedFormula.isEmpty() ? cs.resolvedFormula : !cs.expandedFormula.isEmpty() ? cs.expandedFormula : cs.formula;
        m_row = cs.row;
        m_col = cs.col;
        dependsOnHiddenRows = hitPending = false;
        hiddenRowCells.clear();
        Value v;
        if (cs.isArrayFormula) {
            const QString key = QString::number(sheet) + QLatin1Char('!') + (cs.arrayRef.isEmpty() ? cs.ref : cs.arrayRef);
            auto it = m_store.arrays.constFind(key);
            if (it == m_store.arrays.constEnd()) {
                ExprValue all = evalExpression(sheet, expr, 1);
                if (all.shape == ExprValue::Shape::Ref) all = mapElements({all}, [](const QList<Value> &one) { return one.first(); });
                if (hitPending) return makeUnknownVal(QString());
                it = m_store.arrays.insert(key, {all, dependsOnHiddenRows, hiddenRowCells});
            }
            dependsOnHiddenRows = it->hiddenHit;
            hiddenRowCells = it->hiddenCells;
            const ExprValue &all = it->value;
            const int r = all.fullRows == 1 ? 0 : cs.arrayRow, c = all.fullCols == 1 ? 0 : cs.arrayCol;
            v = all.shape == ExprValue::Shape::Single ? all.single
                : r < all.fullRows && c < all.fullCols ? item(all, r, c) : makeErrVal(QStringLiteral("#N/A"));
        } else {
            m_arrayDepth = 0;
            v = toScalar(evalExpression(sheet, expr, 0));
        }
        return v.kind == Kind::Empty ? makeNumVal(0.0) : v; // a formula never results in a blank cell
    }

private:
    const AiExcelWorkbookModel &m_model;
    ValueStore &m_store;
    QList<Token> m_tokens;
    QString m_failure;    // the formula cannot be read; IF and IFERROR must not hide that
    int m_pos = 0;
    int m_sheet = 0;
    int m_row = 0;
    int m_col = 0;
    int m_arrayDepth = 0; // > 0 inside SUMPRODUCT and array formulas
    int m_nameDepth = 0;
    int m_nesting = 0;

    ExprValue evalExpression(int sheet, const QString &expr, int arrayDepth)
    {
        m_sheet = sheet;
        m_arrayDepth = arrayDepth;
        m_pos = m_nesting = 0;
        m_failure.clear();
        QString tokErr;
        m_tokens = tokenizeFormula(expr, &tokErr);
        if (m_tokens.isEmpty()) return makeUnknownVal(tokErr.isEmpty() ? QStringLiteral("parse_error") : tokErr);
        const ExprValue ev = parseComparison();
        if (m_failure.isEmpty() && peek().kind != Token::End) m_failure = QStringLiteral("unexpected_trailing_token:%1").arg(peek().text);
        return m_failure.isEmpty() ? ev : ExprValue(makeUnknownVal(m_failure));
    }

    const Token &peek(int offset = 0) const
    {
        const int idx = m_pos + offset;
        return idx < m_tokens.size() ? m_tokens.at(idx) : m_tokens.last();
    }

    Token consume()
    {
        const Token t = peek();
        if (m_pos + 1 < m_tokens.size()) ++m_pos;
        return t;
    }

    Value fail(const QString &reason)
    {
        if (m_failure.isEmpty()) m_failure = reason;
        m_pos = m_tokens.size() - 1;
        return makeUnknownVal(reason);
    }

    // ---- Cells and ranges ------------------------------------------------------------------------

    const Value &cell(int sheet, int row, int col)
    {
        static const Value blank;
        const QHash<qint64, Value> &values = m_store.sheets.at(sheet).values;
        const auto it = values.constFind(evCellKey(row, col));
        if (it == values.constEnd()) return blank;
        if (it->kind == Kind::Unknown && it->unknownReason.isEmpty()) hitPending = true;
        return it.value();
    }

    void noteHiddenRows(int sheet, int r1, int c1, int r2, int c2)
    {
        const ValueStore::Sheet &s = m_store.sheets.at(sheet);
        for (auto it = std::lower_bound(s.hiddenRows.begin(), s.hiddenRows.end(), r1); it != s.hiddenRows.end() && *it <= r2; ++it) {
            dependsOnHiddenRows = true;
            for (int c = c1; c <= qMin(c2, m_store.usedCols); ++c) {
                if (hiddenRowCells.size() >= 32) return;
                const QString addr = makeAddress(s.snap->name, *it, c);
                if (!hiddenRowCells.contains(addr)) hiddenRowCells.append(addr);
            }
        }
    }

    ExprValue makeRef(int sheet1, int sheet2, int r1, int c1, int r2, int c2)
    {
        if (sheet1 < 0 || sheet2 < 0) return makeErrVal(QStringLiteral("#REF!"));
        ExprValue e;
        e.shape = ExprValue::Shape::Ref;
        e.sheet1 = qMin(sheet1, sheet2);
        e.sheet2 = qMax(sheet1, sheet2);
        e.r1 = qMin(r1, r2);
        e.r2 = qMax(r1, r2);
        e.c1 = qMin(c1, c2);
        e.c2 = qMax(c1, c2);
        e.fullRows = e.r2 - e.r1 + 1;
        e.fullCols = e.c2 - e.c1 + 1;
        // Rows below the last used one are blank: one of them is enough.
        e.rows = qMin(e.r2, qMax(e.r1, m_store.usedRows)) - e.r1 + 1;
        e.cols = qMin(e.c2, qMax(e.c1, m_store.usedCols)) - e.c1 + 1;
        if (qint64(e.rows) * e.cols * (e.sheet2 - e.sheet1 + 1) > kMaxRangeCells) return makeUnknownVal(QStringLiteral("range_too_large"));
        for (int s = e.sheet1; s <= e.sheet2; ++s) noteHiddenRows(s, e.r1, e.c1, e.r2, e.c2);
        return e;
    }

    static bool isRef(const ExprValue &e) { return e.shape == ExprValue::Shape::Ref; }
    static bool isPlainRef(const ExprValue &e) { return isRef(e) && e.sheet1 == e.sheet2; }
    static bool isMulti(const ExprValue &e) { return e.shape != ExprValue::Shape::Single && (e.fullRows > 1 || e.fullCols > 1); }

    /// Element of a range or an array, from 0.
    const Value &item(const ExprValue &e, int r, int c)
    {
        if (e.shape == ExprValue::Shape::Single) return e.single;
        if (isRef(e)) return cell(e.sheet1, e.r1 + r, e.c1 + c);
        return e.items.at(qMin(r, e.rows - 1) * e.cols + qMin(c, e.cols - 1));
    }

    ExprValue slice(const ExprValue &e, int r, int c, int rows, int cols)
    {
        if (e.shape == ExprValue::Shape::Single) return e;
        if (isRef(e)) return makeRef(e.sheet1, e.sheet2, e.r1 + r, e.c1 + c, e.r1 + r + rows - 1, e.c1 + c + cols - 1);
        if (rows == 1 && cols == 1) return item(e, r, c);
        ExprValue out;
        out.shape = ExprValue::Shape::Array;
        out.fullRows = rows;
        out.fullCols = cols;
        out.rows = qMin(rows, qMax(1, e.rows - r));
        out.cols = qMin(cols, qMax(1, e.cols - c));
        for (int i = 0; i < out.rows; ++i) for (int j = 0; j < out.cols; ++j) out.items.append(item(e, r + i, c + j));
        return out;
    }

    // ---- Conversions -------------------------------------------------------------------------------

    /// The single value of an operand. A range gives the cell in the row or column of the formula, as in Excel.
    Value toScalar(const ExprValue &e)
    {
        if (e.shape == ExprValue::Shape::Single) return e.single;
        if (!isMulti(e) && (!isRef(e) || isPlainRef(e))) return item(e, 0, 0);
        if (m_arrayDepth > 0) return makeUnknownVal(QStringLiteral("unsupported_array_argument"));
        if (!isRef(e)) return item(e, 0, 0);
        if (isPlainRef(e) && e.c1 == e.c2 && m_row >= e.r1 && m_row <= e.r2) return cell(e.sheet1, m_row, e.c1);
        if (isPlainRef(e) && e.r1 == e.r2 && m_col >= e.c1 && m_col <= e.c2) return cell(e.sheet1, e.r1, m_col);
        return makeErrVal(QStringLiteral("#VALUE!"));
    }

    bool toNumber(const Value &v, double &numOut, Value &errOut) const
    {
        switch (v.kind) {
        case Kind::Unknown:
        case Kind::Error: errOut = v; return false;
        case Kind::Number: numOut = v.numberValue; return true;
        case Kind::Empty: numOut = 0.0; return true;
        case Kind::Bool: numOut = v.boolValue ? 1.0 : 0.0; return true;
        case Kind::String: break;
        }
        switch (numberFromText(v.stringValue, m_store.date1904, numOut)) {
        case TextNumber::Yes: return true;
        case TextNumber::Locale: errOut = makeUnknownVal(QStringLiteral("locale_dependent_text:%1").arg(v.stringValue.trimmed())); return false;
        case TextNumber::No: break;
        }
        errOut = makeErrVal(QStringLiteral("#VALUE!"));
        return false;
    }

    static bool toBool(const Value &v, bool &boolOut, Value &errOut)
    {
        switch (v.kind) {
        case Kind::Unknown:
        case Kind::Error: errOut = v; return false;
        case Kind::Bool: boolOut = v.boolValue; return true;
        case Kind::Number: boolOut = v.numberValue != 0.0; return true;
        case Kind::Empty: boolOut = false; return true;
        case Kind::String: break;
        }
        const QString u = v.stringValue.trimmed().toUpper();
        boolOut = u == QLatin1String("TRUE");
        if (boolOut || u == QLatin1String("FALSE")) return true;
        errOut = makeErrVal(QStringLiteral("#VALUE!"));
        return false;
    }

    /// Text of a value as & and the text functions see it.
    static bool toText(const Value &v, QString &textOut, Value &errOut)
    {
        if (v.kind == Kind::Unknown || v.kind == Kind::Error) { errOut = v; return false; }
        textOut = v.toDisplayString();
        if (v.kind == Kind::Number && textOut.contains(QLatin1Char('E'))) {
            const double a = std::fabs(v.numberValue);
            if (a < 1e-4) { errOut = makeUnknownVal(QStringLiteral("number_text_format:%1").arg(textOut)); return false; }
            if (a < 1e20) {
                const int e = textOut.indexOf(QLatin1Char('E'));
                const QString digits = textOut.left(e).remove(QLatin1Char('.')).remove(QLatin1Char('-'));
                textOut = (v.numberValue < 0 ? QStringLiteral("-") : QString()) + digits.leftJustified(textOut.mid(e + 1).toInt() + 1, QLatin1Char('0'));
            }
        }
        return true;
    }

    static int typeRank(Kind k) { return k == Kind::Number ? 0 : k == Kind::String ? 1 : 2; }

    /// Order of two values: numbers < text < logical values.
    static int compareByType(const Value &a, const Value &b)
    {
        if (a.kind != b.kind) return typeRank(a.kind) < typeRank(b.kind) ? -1 : 1;
        if (a.kind == Kind::Number) return compareNumbers(a.numberValue, b.numberValue);
        if (a.kind == Kind::Bool) return int(a.boolValue) - int(b.boolValue);
        const int c = QString::compare(a.stringValue, b.stringValue, Qt::CaseInsensitive);
        return c < 0 ? -1 : c > 0 ? 1 : 0;
    }

    static Value compareValues(const Value &a, const Value &b, Token::Kind op)
    {
        for (const Kind k : {Kind::Unknown, Kind::Error}) {
            if (a.kind == k) return a;
            if (b.kind == k) return b;
        }
        const auto blankAs = [](const Value &v, const Value &other) {
            if (v.kind != Kind::Empty) return v;
            return other.kind == Kind::String ? makeStrVal(QString()) : other.kind == Kind::Bool ? makeBoolVal(false) : makeNumVal(0.0);
        };
        const int c = compareByType(blankAs(a, b), blankAs(b, a));
        switch (op) {
        case Token::Eq: return makeBoolVal(c == 0);
        case Token::Ne: return makeBoolVal(c != 0);
        case Token::Lt: return makeBoolVal(c < 0);
        case Token::Le: return makeBoolVal(c <= 0);
        case Token::Gt: return makeBoolVal(c > 0);
        default: return makeBoolVal(c >= 0);
        }
    }

    static Value power(double a, double b)
    {
        if (a == 0.0 && b == 0.0) return makeErrVal(QStringLiteral("#NUM!"));
        if (a == 0.0 && b < 0.0) return makeErrVal(QStringLiteral("#DIV/0!"));
        if (a < 0.0 && b != std::trunc(b)) {
            const double root = std::fabs(1.0 / b); // versions of Excel differ for (-8)^(1/3)
            if (std::fabs(root - std::round(root)) < 1e-9 && std::fmod(std::round(root), 2.0) == 1.0) {
                return makeUnknownVal(QStringLiteral("odd_root_of_negative_number"));
            }
        }
        return makeNumVal(std::pow(a, b));
    }

    // ---- Arrays ------------------------------------------------------------------------------------

    /// Applies fn to every element. One-row, one-column and single values are repeated to the
    /// size of the other arguments; other size differences give #N/A as in Excel.
    template <typename Fn>
    ExprValue mapElements(const QList<ExprValue> &args, Fn fn)
    {
        ExprValue out;
        out.shape = ExprValue::Shape::Array;
        bool uneven = false;
        for (const ExprValue &a : args) {
            if (a.shape == ExprValue::Shape::Single) continue;
            if (isRef(a) && !isPlainRef(a)) return makeErrVal(QStringLiteral("#VALUE!"));
            out.rows = qMax(out.rows, a.rows);
            out.cols = qMax(out.cols, a.cols);
            out.fullRows = qMax(out.fullRows, a.fullRows);
            out.fullCols = qMax(out.fullCols, a.fullCols);
        }
        for (const ExprValue &a : args) {
            uneven = uneven || (a.fullRows > 1 && a.fullRows != out.fullRows) || (a.fullCols > 1 && a.fullCols != out.fullCols);
        }
        const bool tail = out.rows < out.fullRows || out.cols < out.fullCols;
        if (qint64(out.rows) * out.cols > kMaxArrayCells || (tail && uneven)) return makeUnknownVal(QStringLiteral("range_too_large"));
        out.items.reserve(out.rows * out.cols);
        QList<Value> one(args.size());
        for (int r = 0; r < out.rows; ++r) {
            for (int c = 0; c < out.cols; ++c) {
                bool fits = true;
                for (int k = 0; k < args.size() && fits; ++k) {
                    const ExprValue &a = args.at(k);
                    const int rr = a.fullRows == 1 ? 0 : r, cc = a.fullCols == 1 ? 0 : c;
                    fits = rr < a.fullRows && cc < a.fullCols;
                    if (fits) one[k] = item(a, rr, cc);
                }
                out.items.append(fits ? fn(one) : makeErrVal(QStringLiteral("#N/A")));
            }
        }
        return out;
    }

    /// Operators: element by element in array context, single values otherwise.
    template <typename Fn>
    ExprValue applyOperator(const QList<ExprValue> &args, Fn fn)
    {
        if (m_arrayDepth > 0) {
            for (const ExprValue &a : args) if (isMulti(a)) return mapElements(args, fn);
        }
        QList<Value> one;
        for (const ExprValue &a : args) one.append(toScalar(a));
        return fn(one);
    }

    template <typename Fn>
    ExprValue applyArithmetic(const ExprValue &a, const ExprValue &b, Fn fn)
    {
        return applyOperator({a, b}, [&](const QList<Value> &v) {
            double x = 0.0, y = 0.0;
            Value err;
            if (!toNumber(v.at(0), x, err) || !toNumber(v.at(1), y, err)) return err;
            return fn(x, y);
        });
    }

    // ---- Parser ------------------------------------------------------------------------------------

    ExprValue parseComparison()
    {
        if (m_nesting >= kMaxNesting) return fail(QStringLiteral("nesting_too_deep"));
        ++m_nesting;
        ExprValue left = parseConcat();
        while (peek().kind >= Token::Eq && peek().kind <= Token::Ge) {
            const Token::Kind op = consume().kind;
            const ExprValue right = parseConcat();
            left = applyOperator({left, right}, [&](const QList<Value> &v) { return compareValues(v.at(0), v.at(1), op); });
        }
        --m_nesting;
        return left;
    }

    ExprValue parseConcat()
    {
        ExprValue left = parseAdditive();
        while (peek().kind == Token::Amp) {
            consume();
            const ExprValue right = parseAdditive();
            left = applyOperator({left, right}, [](const QList<Value> &v) {
                QString a, b;
                Value err;
                if (!toText(v.at(0), a, err) || !toText(v.at(1), b, err)) return err;
                return makeStrVal(a + b);
            });
        }
        return left;
    }

    ExprValue parseAdditive()
    {
        ExprValue left = parseMultiplicative();
        while (peek().kind == Token::Plus || peek().kind == Token::Minus) {
            const bool minus = consume().kind == Token::Minus;
            const ExprValue right = parseMultiplicative();
            left = applyArithmetic(left, right, [&](double a, double b) { return makeNumVal(addNumbers(a, minus ? -b : b)); });
        }
        return left;
    }

    ExprValue parseMultiplicative()
    {
        ExprValue left = parsePower();
        while (peek().kind == Token::Star || peek().kind == Token::Slash) {
            const bool divide = consume().kind == Token::Slash;
            const ExprValue right = parsePower();
            left = applyArithmetic(left, right, [&](double a, double b) {
                if (!divide) return makeNumVal(a * b);
                return b == 0.0 ? makeErrVal(QStringLiteral("#DIV/0!")) : makeNumVal(a / b);
            });
        }
        return left;
    }

    /// 2^3^2 is (2^3)^2 in Excel.
    ExprValue parsePower()
    {
        ExprValue left = parseUnary();
        while (peek().kind == Token::Caret) {
            consume();
            const ExprValue right = parseUnary();
            left = applyArithmetic(left, right, power);
        }
        return left;
    }

    ExprValue parseUnary()
    {
        int minuses = 0;
        while (peek().kind == Token::Plus || peek().kind == Token::Minus) minuses += consume().kind == Token::Minus;
        ExprValue val = parsePrimary();
        while (peek().kind == Token::Percent) {
            consume();
            val = applyArithmetic(val, makeNumVal(100.0), [](double a, double b) { return makeNumVal(a / b); });
        }
        if (minuses == 0) return val; // unary plus changes nothing, not even text
        return applyArithmetic(val, makeNumVal(minuses % 2 ? -1.0 : 1.0), [](double a, double b) { return makeNumVal(a * b); });
    }

    static bool parseColumn(const QString &ref, int &colOut)
    {
        int r = 0;
        return parseEvCellCoord(ref + QLatin1Char('1'), r, colOut) && r == 1 && !ref.back().isDigit() && ref.back() != QLatin1Char('$');
    }

    static bool parseRow(const QString &ref, int &rowOut)
    {
        int c = 0;
        return parseEvCellCoord(QLatin1Char('A') + ref, rowOut, c);
    }

    ExprValue parsePrimary()
    {
        const Token t = consume();
        switch (t.kind) {
        case Token::Number:
            if (peek().kind == Token::Colon) return parseReference(m_sheet, m_sheet, t.text); // rows 1:3
            return makeNumVal(t.numVal);
        case Token::String: return makeStrVal(t.text);
        case Token::Bool: return makeBoolVal(t.boolVal);
        case Token::Error: return makeErrVal(t.text);
        case Token::LParen: {
            const ExprValue inner = parseComparison();
            if (peek().kind != Token::RParen) return fail(QStringLiteral("missing_rparen"));
            consume();
            return inner;
        }
        case Token::Ident: break;
        default: return fail(QStringLiteral("unexpected_token:%1").arg(t.text));
        }

        if (peek().kind == Token::LParen) return parseCall(t.text);

        // Sheet!Cell, Sheet!A1:B2, or 3D ref Sheet1:Sheet3!D10 / 'Sheet 1:Sheet 3'!A1:B2
        QString first, last;
        if (peek().kind == Token::Colon && peek(1).kind == Token::Ident && peek(2).kind == Token::Bang) {
            consume();
            first = normalizeSheetNameToken(t.text);
            last = normalizeSheetNameToken(consume().text);
        } else if (peek().kind == Token::Bang) {
            first = last = normalizeSheetNameToken(t.text);
            const int colon = first.indexOf(QLatin1Char(':'));
            if (colon > 0) {
                last = first.mid(colon + 1).trimmed();
                first = first.left(colon).trimmed();
            }
        } else {
            return parseReference(m_sheet, m_sheet, t.text);
        }
        consume(); // '!'
        const Token target = consume();
        if (target.kind == Token::Error) return makeErrVal(target.text);
        if (target.kind != Token::Ident && target.kind != Token::Number) return fail(QStringLiteral("unexpected_token:%1").arg(target.text));
        return parseReference(m_store.sheetIndex(first), m_store.sheetIndex(last), target.text);
    }

    /// A1, A1:B2, A:C, 1:3 or a defined name; `ref` is already consumed.
    ExprValue parseReference(int sheet1, int sheet2, const QString &ref)
    {
        int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
        if (peek().kind == Token::Colon) {
            consume();
            const Token end = consume();
            if (peek().kind == Token::LParen || peek().kind == Token::Colon || peek().kind == Token::Bang) { // A1:INDEX(...)
                return fail(QStringLiteral("unsupported_range_operator:%1").arg(end.text));
            }
            if (parseEvCellCoord(ref, r1, c1) && parseEvCellCoord(end.text, r2, c2)) return makeRef(sheet1, sheet2, r1, c1, r2, c2);
            if (parseColumn(ref, c1) && parseColumn(end.text, c2)) return makeRef(sheet1, sheet2, 1, c1, kMaxSheetRow, c2);
            if (parseRow(ref, r1) && parseRow(end.text, r2)) return makeRef(sheet1, sheet2, r1, 1, r2, kMaxSheetCol);
            return fail(QStringLiteral("unsupported_range_operator:%1").arg(end.text));
        }
        if (parseEvCellCoord(ref, r1, c1)) return makeRef(sheet1, sheet2, r1, c1, r1, c1);
        return resolveDefinedName(ref, sheet1 >= 0 ? m_store.sheets.at(sheet1).snap->name : QString());
    }

    ExprValue resolveDefinedName(const QString &name, const QString &scopeSheet)
    {
        const AiExcelDefinedName *dn = m_model.findDefinedName(name, scopeSheet);
        if (!dn) return makeErrVal(QStringLiteral("#NAME?"));
        if (dn->isExternal) return makeUnknownVal(QStringLiteral("external_defined_name:%1").arg(name));
        if (m_nameDepth > 16) return makeUnknownVal(QStringLiteral("circular_defined_name:%1").arg(name));
        const QString target = dn->resolvedRef.isEmpty() ? dn->formulaRef : dn->resolvedRef;
        if (target.isEmpty()) return makeErrVal(QStringLiteral("#NAME?"));
        EvalEngine sub(m_model, m_store);
        sub.m_row = m_row;
        sub.m_col = m_col;
        sub.m_nameDepth = m_nameDepth + 1;
        const int scope = m_store.sheetIndex(scopeSheet);
        const ExprValue res = sub.evalExpression(scope >= 0 ? scope : m_sheet, target, 1); // names calculate as array formulas
        hitPending = hitPending || sub.hitPending;
        dependsOnHiddenRows = dependsOnHiddenRows || sub.dependsOnHiddenRows;
        for (const QString &c : sub.hiddenRowCells) if (hiddenRowCells.size() < 32 && !hiddenRowCells.contains(c)) hiddenRowCells.append(c);
        if (!sub.m_failure.isEmpty()) return makeUnknownVal(QStringLiteral("invalid_defined_name_ref:%1").arg(name));
        return res;
    }

    ExprValue parseCall(const QString &ident)
    {
        consume(); // '('
        // Excel stores functions newer than the 2007 file format with a prefix.
        QString fn = ident.toUpper();
        for (const char *prefix : {"_XLFN.", "_XLWS."}) {
            if (fn.startsWith(QLatin1String(prefix))) fn = fn.mid(6);
        }
        const bool arrayArgs = fn == QLatin1String("SUMPRODUCT");
        if (arrayArgs) ++m_arrayDepth;
        QList<ExprValue> args;
        if (peek().kind != Token::RParen) {
            while (true) {
                const Token::Kind k = peek().kind;
                if (k == Token::Comma || k == Token::Semicolon || k == Token::RParen) {
                    ExprValue none;
                    none.omitted = true;
                    args.append(none);
                } else {
                    args.append(parseComparison());
                }
                if (peek().kind != Token::Comma && peek().kind != Token::Semicolon) break;
                consume();
            }
        }
        if (arrayArgs) --m_arrayDepth;
        if (peek().kind != Token::RParen) return fail(QStringLiteral("missing_func_rparen:%1").arg(ident));
        consume();
        if (peek().kind == Token::Colon) return fail(QStringLiteral("unsupported_range_operator:%1").arg(fn)); // INDEX(...):INDEX(...)
        return callFunction(fn, args);
    }

    // ---- Aggregates --------------------------------------------------------------------------------

    /// Codes: 1=AVERAGE, 2=COUNT, 3=COUNTA, 4=MAX, 5=MIN, 6=PRODUCT, 9=SUM. In references and arrays only
    /// numbers count; numbers written as text and logical values count when typed as arguments.
    Value aggregate(int code, const QList<ExprValue> &args, int start, bool subtotal = false, bool skipHidden = false)
    {
        double sum = 0.0, prod = 1.0, minVal = 0.0, maxVal = 0.0;
        qint64 numbers = 0, filled = 0;
        const auto add = [&](double x) {
            sum += x;
            prod *= x;
            minVal = numbers == 0 ? x : qMin(minVal, x);
            maxVal = numbers == 0 ? x : qMax(maxVal, x);
            ++numbers;
        };
        for (int i = start; i < args.size(); ++i) {
            const ExprValue &a = args.at(i);
            if (a.shape == ExprValue::Shape::Single) {
                ++filled;
                double x = 0.0;
                Value err;
                if (toNumber(a.single, x, err)) { add(x); continue; }
                if (a.single.kind == Kind::Unknown || (code != 3 && (code != 2 || err.kind == Kind::Unknown))) return err;
                continue;
            }
            const bool tail = !isRef(a) && (a.rows < a.fullRows || a.cols < a.fullCols);
            for (int s = a.sheet1; s <= a.sheet2; ++s) {
                const ValueStore::Sheet *sheet = s >= 0 ? &m_store.sheets.at(s) : nullptr;
                for (int r = 0; r < a.rows; ++r) {
                    const int row = a.r1 + r;
                    if (subtotal && (sheet->snap->filteredRows.contains(row) || (skipHidden && sheet->snap->hiddenRows.contains(row)))) continue;
                    for (int c = 0; c < a.cols; ++c) {
                        if (subtotal && sheet->subtotals.contains(evCellKey(row, a.c1 + c))) continue;
                        const Value &v = sheet ? cell(s, row, a.c1 + c) : item(a, r, c);
                        if (v.kind == Kind::Empty) continue;
                        if (v.kind == Kind::Unknown || (v.kind == Kind::Error && code != 2 && code != 3)) return v;
                        ++filled;
                        if (v.kind == Kind::Number) add(v.numberValue);
                        const bool lastLine = r == a.rows - 1 || c == a.cols - 1;
                        if (tail && lastLine && (code != 9 || (v.kind == Kind::Number && v.numberValue != 0.0))) {
                            return makeUnknownVal(QStringLiteral("range_too_large"));
                        }
                    }
                }
            }
        }
        const double n = double(numbers);
        switch (code) {
        case 9: return makeNumVal(sum);
        case 1: return numbers == 0 ? makeErrVal(QStringLiteral("#DIV/0!")) : makeNumVal(sum / n);
        case 2: return makeNumVal(n);
        case 3: return makeNumVal(double(filled));
        case 4: return makeNumVal(maxVal);
        case 5: return makeNumVal(minVal);
        default: return makeNumVal(numbers == 0 ? 0.0 : prod);
        }
    }

    Value sumProduct(const QList<ExprValue> &args)
    {
        if (args.isEmpty()) return makeErrVal(QStringLiteral("#VALUE!"));
        int rows = 1, cols = 1;
        for (const ExprValue &a : args) {
            if (a.fullRows != args.first().fullRows || a.fullCols != args.first().fullCols || (isRef(a) && !isPlainRef(a))) {
                return makeErrVal(QStringLiteral("#VALUE!"));
            }
            rows = qMax(rows, a.rows);
            cols = qMax(cols, a.cols);
        }
        const bool tail = rows < args.first().fullRows || cols < args.first().fullCols;
        double total = 0.0;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                double prod = 1.0;
                for (const ExprValue &a : args) {
                    const Value &v = item(a, r, c);
                    if (v.kind == Kind::Unknown || v.kind == Kind::Error) return v;
                    prod *= v.kind == Kind::Number ? v.numberValue : 0.0;
                }
                if (tail && (r == rows - 1 || c == cols - 1) && prod != 0.0) return makeUnknownVal(QStringLiteral("range_too_large"));
                total += prod;
            }
        }
        return makeNumVal(total);
    }

    enum class CriteriaMatchResult {
        NoMatch = 0,
        Match,
        TooComplex,
        LocaleDependent
    };

    struct WildToken {
        enum Kind : quint8 { Literal, AnyChar, AnySeq };
        Kind kind = Literal;
        QChar ch;
    };

    static QVector<WildToken> parseWildcardPattern(const QString &raw,
                                                   bool &hasWildcardOut,
                                                   QString &unescapedLiteralOut)
    {
        QVector<WildToken> tokens;
        tokens.reserve(raw.size());
        unescapedLiteralOut.clear();
        unescapedLiteralOut.reserve(raw.size());
        hasWildcardOut = false;

        // Excel 16.0 exact rule: tilde escaping ('~') is ONLY active when the pattern
        // contains '*' or '?' (including escaped '~*' / '~?'). Without '*' or '?',
        // '~' is strictly a literal character (e.g. "~a", "~~", "a~b", "a~~b", "a~~").
        const bool wildcardMode = raw.contains(QLatin1Char('*')) || raw.contains(QLatin1Char('?'));
        if (!wildcardMode) {
            unescapedLiteralOut = raw;
            return tokens;
        }

        for (int i = 0; i < raw.size(); ++i) {
            const QChar ch = raw.at(i);
            if (ch == QLatin1Char('~')) {
                if (i + 1 < raw.size()) {
                    const QChar next = raw.at(++i);
                    const QChar folded = next.toLower();
                    tokens.append({WildToken::Literal, folded});
                    unescapedLiteralOut.append(next);
                }
                // In Excel 16.0 wildcard mode, a trailing lone '~' is ignored.
            } else if (ch == QLatin1Char('*')) {
                hasWildcardOut = true;
                if (tokens.isEmpty() || tokens.last().kind != WildToken::AnySeq) {
                    tokens.append({WildToken::AnySeq, QChar()});
                }
                unescapedLiteralOut.append(ch);
            } else if (ch == QLatin1Char('?')) {
                hasWildcardOut = true;
                tokens.append({WildToken::AnyChar, QChar()});
                unescapedLiteralOut.append(ch);
            } else {
                tokens.append({WildToken::Literal, ch.toLower()});
                unescapedLiteralOut.append(ch);
            }
        }
        return tokens;
    }

    static bool segmentMatchesAt(const QString &lowerText,
                                 int pos,
                                 const WildToken *seg,
                                 int segLen,
                                 qint64 &opsBudget)
    {
        for (int k = 0; k < segLen; ++k) {
            if (--opsBudget < 0) return false;
            if (seg[k].kind == WildToken::Literal && lowerText.at(pos + k) != seg[k].ch) {
                return false;
            }
        }
        return true;
    }

    static CriteriaMatchResult matchWildcardTokens(const QString &text,
                                                   const QVector<WildToken> &tokens)
    {
        // Segment-based matcher: splits on '*' (AnySeq), checks anchored prefix/suffix,
        // then finds each middle segment at its earliest valid position.
        // Avoids exponential regex backtracking and bounds worst-case work.
        static constexpr qint64 kMaxWildcardOps = 2000000;
        qint64 opsBudget = kMaxWildcardOps;

        const QString lowerText = text.toLower();
        const int textLen = lowerText.size();

        struct Segment {
            int start = 0;
            int len = 0;
            int firstLitOffset = -1;
            QChar firstLitChar;
        };

        bool leadingStar = false;
        bool trailingStar = false;
        int minLen = 0;
        QVector<Segment> segments;

        if (!tokens.isEmpty()) {
            leadingStar = (tokens.first().kind == WildToken::AnySeq);
            trailingStar = (tokens.last().kind == WildToken::AnySeq);
            int i = 0;
            const int tn = tokens.size();
            while (i < tn) {
                if (tokens.at(i).kind == WildToken::AnySeq) {
                    ++i;
                    continue;
                }
                Segment seg;
                seg.start = i;
                while (i < tn && tokens.at(i).kind != WildToken::AnySeq) {
                    if (seg.firstLitOffset < 0 && tokens.at(i).kind == WildToken::Literal) {
                        seg.firstLitOffset = i - seg.start;
                        seg.firstLitChar = tokens.at(i).ch;
                    }
                    ++i;
                }
                seg.len = i - seg.start;
                minLen += seg.len;
                segments.append(seg);
            }
        }

        if (textLen < minLen) return CriteriaMatchResult::NoMatch;
        if (segments.isEmpty()) {
            // Pattern was empty (no star -> match empty only) or all stars (match any text)
            if (leadingStar || trailingStar) return CriteriaMatchResult::Match;
            return (textLen == 0) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
        }

        if (!leadingStar && !trailingStar && segments.size() == 1) {
            if (textLen != segments.first().len) {
                return CriteriaMatchResult::NoMatch;
            }
            const bool ok = segmentMatchesAt(lowerText, 0, tokens.constData() + segments.first().start,
                                             segments.first().len, opsBudget);
            if (opsBudget < 0) return CriteriaMatchResult::TooComplex;
            return ok ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
        }

        int pos = 0;
        int endLimit = textLen;
        int firstSeg = 0;
        int lastSeg = segments.size();

        if (!leadingStar && firstSeg < lastSeg) {
            const Segment &s0 = segments.at(firstSeg);
            if (!segmentMatchesAt(lowerText, 0, tokens.constData() + s0.start, s0.len, opsBudget)) {
                return (opsBudget < 0) ? CriteriaMatchResult::TooComplex : CriteriaMatchResult::NoMatch;
            }
            pos = s0.len;
            ++firstSeg;
        }

        if (!trailingStar && firstSeg < lastSeg) {
            const Segment &sLast = segments.at(lastSeg - 1);
            const int sPos = endLimit - sLast.len;
            if (sPos < pos) return CriteriaMatchResult::NoMatch;
            if (!segmentMatchesAt(lowerText, sPos, tokens.constData() + sLast.start, sLast.len, opsBudget)) {
                return (opsBudget < 0) ? CriteriaMatchResult::TooComplex : CriteriaMatchResult::NoMatch;
            }
            endLimit = sPos;
            --lastSeg;
        }

        for (int si = firstSeg; si < lastSeg; ++si) {
            const Segment &seg = segments.at(si);
            const int maxStart = endLimit - seg.len;
            if (pos > maxStart) return CriteriaMatchResult::NoMatch;

            bool found = false;
            int searchFrom = pos;
            while (searchFrom <= maxStart) {
                if (seg.firstLitOffset >= 0) {
                    const int hit = lowerText.indexOf(seg.firstLitChar, searchFrom + seg.firstLitOffset);
                    if (hit < 0) return CriteriaMatchResult::NoMatch;
                    const int candidate = hit - seg.firstLitOffset;
                    if (candidate > maxStart) return CriteriaMatchResult::NoMatch;
                    searchFrom = candidate;
                }
                if (segmentMatchesAt(lowerText, searchFrom, tokens.constData() + seg.start, seg.len, opsBudget)) {
                    pos = searchFrom + seg.len;
                    found = true;
                    break;
                }
                if (opsBudget < 0) return CriteriaMatchResult::TooComplex;
                ++searchFrom;
            }
            if (!found) return CriteriaMatchResult::NoMatch;
        }

        return CriteriaMatchResult::Match;
    }

    // ---- Criteria of COUNTIF, SUMIF and their relatives ----------------------------------------------

    struct Criterion
    {
        enum What { Number, Bool, Error, Text, Blank, LocaleText };
        What what = Number;
        Token::Kind op = Token::Eq;
        double number = 0.0;
        bool boolean = false;
        QString text;
        bool wildcard = false;
        QVector<WildToken> pattern;
    };

    Criterion readCriterion(const Value &v) const
    {
        Criterion c;
        if (v.kind == Kind::Number) c.number = v.numberValue; // a blank cell stands for 0
        if (v.kind == Kind::Bool) { c.what = Criterion::Bool; c.boolean = v.boolValue; }
        if (v.kind == Kind::Error) { c.what = Criterion::Error; c.text = v.errorCode; }
        if (v.kind != Kind::String) return c;

        QString rhs = v.stringValue;
        const QList<QPair<QString, Token::Kind>> ops{{QStringLiteral("<>"), Token::Ne}, {QStringLiteral("<="), Token::Le}, {QStringLiteral(">="), Token::Ge},
                                                    {QStringLiteral("<"), Token::Lt}, {QStringLiteral(">"), Token::Gt}, {QStringLiteral("="), Token::Eq}};
        for (const auto &op : ops) {
            if (!rhs.startsWith(op.first)) continue;
            c.op = op.second;
            rhs = rhs.mid(op.first.size());
            break;
        }
        const bool equality = c.op == Token::Eq || c.op == Token::Ne;
        c.text = rhs;
        if (rhs.isEmpty() && equality) { c.what = Criterion::Blank; return c; }
        const TextNumber number = numberFromText(rhs, m_store.date1904, c.number);
        if (number != TextNumber::No) { c.what = number == TextNumber::Yes ? Criterion::Number : Criterion::LocaleText; return c; }
        const QString upper = rhs.trimmed().toUpper();
        if (equality && (upper == QLatin1String("TRUE") || upper == QLatin1String("FALSE"))) {
            c.what = Criterion::Bool;
            c.boolean = upper == QLatin1String("TRUE");
            return c;
        }
        if (equality && QStringList{QStringLiteral("#N/A"), QStringLiteral("#DIV/0!"), QStringLiteral("#VALUE!"), QStringLiteral("#REF!"),
                                    QStringLiteral("#NAME?"), QStringLiteral("#NUM!"), QStringLiteral("#NULL!")}.contains(upper)) {
            c.what = Criterion::Error;
            c.text = upper;
            return c;
        }
        c.what = Criterion::Text;
        c.pattern = parseWildcardPattern(rhs, c.wildcard, c.text);
        return c;
    }

    static CriteriaMatchResult byOrder(Token::Kind op, int order)
    {
        const bool ok = op == Token::Eq ? order == 0 : op == Token::Ne ? order != 0 : op == Token::Lt ? order < 0
            : op == Token::Le ? order <= 0 : op == Token::Gt ? order > 0 : order >= 0;
        return ok ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
    }

    CriteriaMatchResult matches(const Value &v, const Criterion &c) const
    {
        const bool equality = c.op == Token::Eq || c.op == Token::Ne;
        const CriteriaMatchResult other = c.op == Token::Ne ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
        switch (c.what) {
        case Criterion::Blank:
            // "" and "=" find blank cells and empty text; "<>" finds everything that is not a blank cell.
            if (c.op == Token::Ne) return v.kind == Kind::Empty ? CriteriaMatchResult::NoMatch : CriteriaMatchResult::Match;
            return v.kind == Kind::Empty || (v.kind == Kind::String && v.stringValue.isEmpty()) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
        case Criterion::Number: {
            if (v.kind == Kind::Number) return byOrder(c.op, compareNumbers(v.numberValue, c.number));
            double x = 0.0; // "=5" also finds a 5 stored as text; ">5" does not
            if (equality && v.kind == Kind::String && numberFromText(v.stringValue, m_store.date1904, x) == TextNumber::Yes) return byOrder(c.op, compareNumbers(x, c.number));
            return other;
        }
        case Criterion::Bool:
            if (v.kind == Kind::Bool) return byOrder(c.op, int(v.boolValue) - int(c.boolean));
            if (!c.text.isEmpty() && v.kind == Kind::String) return byOrder(c.op, v.stringValue.compare(c.text, Qt::CaseInsensitive));
            return other;
        case Criterion::Error:
            return v.kind == Kind::Error ? byOrder(c.op, v.errorCode.compare(c.text, Qt::CaseInsensitive)) : other;
        case Criterion::LocaleText:
            if (v.kind == Kind::Number) return CriteriaMatchResult::LocaleDependent;
            if (v.kind != Kind::String) return other;
            return equality ? byOrder(c.op, v.stringValue.trimmed().compare(c.text.trimmed())) : CriteriaMatchResult::NoMatch;
        case Criterion::Text: break;
        }
        if (v.kind != Kind::String) return other;
        if (!equality || !c.wildcard) return byOrder(c.op, QString::compare(v.stringValue, c.text, Qt::CaseInsensitive));
        const CriteriaMatchResult m = matchWildcardTokens(v.stringValue, c.pattern);
        if (m == CriteriaMatchResult::TooComplex || c.op == Token::Eq) return m;
        return m == CriteriaMatchResult::NoMatch ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
    }

    /// COUNTIF(S), SUMIF(S), AVERAGEIF(S). `pairs` holds range, criterion, range, criterion ...
    Value conditional(char mode, const ExprValue *values, const QList<ExprValue> &pairs)
    {
        if (pairs.isEmpty() || pairs.size() % 2) return makeErrVal(QStringLiteral("#VALUE!"));
        QList<Criterion> criteria;
        QList<QString> texts;
        int rows = 1, cols = 1;
        for (int p = 0; p < pairs.size(); p += 2) {
            const ExprValue &range = pairs.at(p);
            if (!isPlainRef(range)) return isRef(range) || range.single.kind != Kind::Unknown ? makeErrVal(QStringLiteral("#VALUE!")) : range.single;
            if (range.fullRows != pairs.first().fullRows || range.fullCols != pairs.first().fullCols) return makeErrVal(QStringLiteral("#VALUE!"));
            rows = qMax(rows, range.rows);
            cols = qMax(cols, range.cols);
            const Value c = toScalar(pairs.at(p + 1));
            if (c.kind == Kind::Unknown) return c;
            criteria.append(readCriterion(c));
            texts.append(c.stringValue);
        }
        if (values) {
            if (!isPlainRef(*values)) return isRef(*values) || values->single.kind != Kind::Unknown ? makeErrVal(QStringLiteral("#VALUE!")) : values->single;
            if (values->fullRows != pairs.first().fullRows || values->fullCols != pairs.first().fullCols) return makeErrVal(QStringLiteral("#VALUE!"));
            rows = qMax(rows, values->rows);
            cols = qMax(cols, values->cols);
        }
        double total = 0.0;
        qint64 count = 0;
        bool blankMatches = true;
        for (const Criterion &c : criteria) blankMatches = blankMatches && matches(Value(), c) == CriteriaMatchResult::Match;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                bool all = true;
                for (int p = 0; p < criteria.size() && all; ++p) {
                    const Value &v = item(pairs.at(p * 2), r, c);
                    if (v.kind == Kind::Unknown) return v;
                    const CriteriaMatchResult m = matches(v, criteria.at(p));
                    if (m == CriteriaMatchResult::TooComplex) return makeUnknownVal(QStringLiteral("wildcard_too_complex"));
                    if (m == CriteriaMatchResult::LocaleDependent) return makeUnknownVal(QStringLiteral("locale_dependent_text:%1").arg(texts.at(p)));
                    all = m == CriteriaMatchResult::Match;
                }
                if (!all) continue;
                if (!values) { ++count; continue; }
                const Value &v = item(*values, r, c);
                if (v.kind == Kind::Unknown || v.kind == Kind::Error) return v;
                if (v.kind == Kind::Number) { total += v.numberValue; ++count; }
            }
        }
        if (mode == 'C') {
            if (blankMatches) count += qint64(pairs.first().fullRows) * pairs.first().fullCols - qint64(rows) * cols;
            return makeNumVal(double(count));
        }
        if (mode == 'S') return makeNumVal(total);
        return count > 0 ? makeNumVal(total / double(count)) : makeErrVal(QStringLiteral("#DIV/0!"));
    }

    // ---- Lookups -------------------------------------------------------------------------------------

    static int lineLength(const ExprValue &e, bool down) { return down ? e.rows : e.cols; }

    /// Position of the first (or last) equal element of the first column or row, -1 when there is none.
    /// Text never equals a number. A refusal is returned in `problem`.
    int findExact(const ExprValue &arr, bool down, const Value &key, bool wildcards, bool fromEnd, Value &problem)
    {
        bool wild = false;
        QString literal = key.stringValue;
        QVector<WildToken> pattern;
        if (wildcards && key.kind == Kind::String) pattern = parseWildcardPattern(key.stringValue, wild, literal);
        const int n = lineLength(arr, down);
        for (int i = 0; i < n; ++i) {
            const int k = fromEnd ? n - 1 - i : i;
            const Value &v = item(arr, down ? k : 0, down ? 0 : k);
            if (v.kind == Kind::Unknown) { problem = v; return -1; }
            if (v.kind != key.kind) continue;
            if (key.kind == Kind::Number) {
                if (v.numberValue == key.numberValue) return k;
                if (compareNumbers(v.numberValue, key.numberValue) == 0) { // equal on screen, different in binary
                    problem = makeUnknownVal(QStringLiteral("rounding_sensitive_match"));
                    return -1;
                }
            } else if (key.kind == Kind::Bool) {
                if (v.boolValue == key.boolValue) return k;
            } else if (wild) {
                const CriteriaMatchResult m = matchWildcardTokens(v.stringValue, pattern);
                if (m == CriteriaMatchResult::TooComplex) { problem = makeUnknownVal(QStringLiteral("wildcard_too_complex")); return -1; }
                if (m == CriteriaMatchResult::Match) return k;
            } else if (v.stringValue.compare(literal, Qt::CaseInsensitive) == 0) {
                return k;
            }
        }
        return -1;
    }

    /// Approximate match in sorted data. The binary search of Excel gives arbitrary results on
    /// unsorted data, so that case is refused.
    int findSorted(const ExprValue &arr, bool down, const Value &key, bool ascending, Value &problem)
    {
        int found = -1;
        Value prev;
        for (int k = 0; k < lineLength(arr, down); ++k) {
            const Value &v = item(arr, down ? k : 0, down ? 0 : k);
            if (v.kind == Kind::Unknown) { problem = v; return -1; }
            if (v.kind != key.kind) continue;
            if (prev.kind != Kind::Empty) {
                const int step = compareByType(prev, v);
                if (ascending ? step > 0 : step < 0) { problem = makeUnknownVal(QStringLiteral("unsorted_lookup_range")); return -1; }
            }
            prev = v;
            const int c = compareByType(v, key);
            if (ascending ? c <= 0 : c >= 0) found = k;
        }
        return found;
    }

    ExprValue lookup(const QString &fn, const QList<ExprValue> &args)
    {
        const bool isX = fn == QLatin1String("XLOOKUP"), isMatch = fn == QLatin1String("MATCH");
        const int minArgs = isMatch ? 2 : 3, maxArgs = isX ? 6 : isMatch ? 3 : 4;
        if (args.size() < minArgs || args.size() > maxArgs) return makeErrVal(QStringLiteral("#VALUE!"));
        Value key = toScalar(args.at(0));
        if (key.kind == Kind::Unknown || key.kind == Kind::Error) return key;
        const ExprValue &arr = args.at(1);
        if (arr.shape == ExprValue::Shape::Single) {
            if (arr.single.kind == Kind::Unknown || arr.single.kind == Kind::Error) return arr.single;
            return makeErrVal(isX ? QStringLiteral("#VALUE!") : QStringLiteral("#N/A"));
        }
        if (isRef(arr) && !isPlainRef(arr)) return makeErrVal(QStringLiteral("#VALUE!"));
        Value err;
        const auto num = [&](int i, double &x) {
            if (!toNumber(toScalar(args.at(i)), x, err)) return false;
            x = std::trunc(x);
            return true;
        };
        const auto notFound = [&]() { return err.kind == Kind::Unknown ? err : makeErrVal(QStringLiteral("#N/A")); };

        if (isX) {
            const ExprValue &ret = args.at(2);
            if (ret.shape == ExprValue::Shape::Single) return ret.single.kind == Kind::Unknown || ret.single.kind == Kind::Error ? ret.single : makeErrVal(QStringLiteral("#VALUE!"));
            const bool down = arr.fullCols == 1;
            if ((!down && arr.fullRows != 1) || (down ? ret.fullRows != arr.fullRows : ret.fullCols != arr.fullCols) || (isRef(ret) && !isPlainRef(ret))) return makeErrVal(QStringLiteral("#VALUE!"));
            double mode = 0.0, search = 1.0;
            if (args.size() > 4 && !args.at(4).omitted && !num(4, mode)) return err;
            if (args.size() > 5 && !args.at(5).omitted && !num(5, search)) return err;
            if (std::fabs(mode) > 2 || mode == -2 || std::fabs(search) != 1) return makeUnknownVal(QStringLiteral("unsupported_lookup_mode"));
            if (key.kind == Kind::Empty) return makeUnknownVal(QStringLiteral("blank_lookup_value"));
            int at = findExact(arr, down, key, mode == 2, search == -1, err);
            if (at < 0 && err.kind != Kind::Unknown && (mode == 1 || mode == -1)) {
                const int n = lineLength(arr, down);
                for (int i = 0; i < n; ++i) {
                    const int k = search == 1 ? i : n - 1 - i;
                    const Value &v = item(arr, down ? k : 0, down ? 0 : k);
                    if (v.kind != key.kind || compareByType(v, key) * int(mode) <= 0) continue;
                    if (at < 0 || compareByType(v, item(arr, down ? at : 0, down ? 0 : at)) * int(mode) < 0) at = k;
                }
            }
            if (at >= 0) return down ? slice(ret, at, 0, 1, ret.fullCols) : slice(ret, 0, at, ret.fullRows, 1);
            if (err.kind == Kind::Unknown) return err;
            if (args.size() > 3 && !args.at(3).omitted) return args.at(3);
            return makeErrVal(QStringLiteral("#N/A"));
        }

        if (key.kind == Kind::Empty) key = makeNumVal(0.0);
        if (isMatch) {
            double type = 1.0;
            if (args.size() == 3 && !num(2, type)) return err;
            const bool down = arr.fullCols == 1;
            if (!down && arr.fullRows != 1) return makeErrVal(QStringLiteral("#N/A"));
            const int at = type == 0 ? findExact(arr, down, key, true, false, err) : findSorted(arr, down, key, type > 0, err);
            return at < 0 ? notFound() : makeNumVal(at + 1.0);
        }

        const bool down = fn == QLatin1String("VLOOKUP");
        double index = 0.0;
        bool approximate = true;
        if (!num(2, index)) return err;
        if (args.size() == 4 && !toBool(toScalar(args.at(3)), approximate, err)) return err;
        if (index < 1) return makeErrVal(QStringLiteral("#VALUE!"));
        if (index > (down ? arr.fullCols : arr.fullRows)) return makeErrVal(QStringLiteral("#REF!"));
        const int at = approximate ? findSorted(arr, down, key, true, err) : findExact(arr, down, key, true, false, err);
        if (at < 0) return notFound();
        return down ? item(arr, at, int(index) - 1) : item(arr, int(index) - 1, at);
    }

    /// INDEX over a two-dimensional range; row 0 or column 0 returns the whole column or row.
    ExprValue index(const QList<ExprValue> &args)
    {
        if (args.size() < 2 || args.size() > 3) return args.size() == 4 ? makeUnknownVal(QStringLiteral("unsupported_function_argument:INDEX")) : makeErrVal(QStringLiteral("#VALUE!"));
        const ExprValue &arr = args.at(0);
        if (arr.shape == ExprValue::Shape::Single && (arr.single.kind == Kind::Unknown || arr.single.kind == Kind::Error)) return arr;
        if (isRef(arr) && !isPlainRef(arr)) return makeErrVal(QStringLiteral("#REF!"));
        double r = 0.0, c = 0.0;
        Value err;
        if (!toNumber(toScalar(args.at(1)), r, err)) return err;
        if (args.size() == 3 && !toNumber(toScalar(args.at(2)), c, err)) return err;
        r = std::trunc(r);
        c = std::trunc(c);
        if (args.size() == 2 && arr.fullRows == 1) { c = r; r = 1.0; }
        if (r < 0 || c < 0) return makeErrVal(QStringLiteral("#VALUE!"));
        if (r > arr.fullRows || c > arr.fullCols) return makeErrVal(QStringLiteral("#REF!"));
        const int r0 = r > 0 ? int(r) - 1 : 0, c0 = c > 0 ? int(c) - 1 : 0;
        return slice(arr, r0, c0, r > 0 ? 1 : arr.fullRows, c > 0 ? 1 : arr.fullCols);
    }

    // ---- Functions -----------------------------------------------------------------------------------

    /// Functions that can return a range, and element-by-element calls in array context.
    ExprValue callFunction(const QString &fn, const QList<ExprValue> &args)
    {
        if (fn == QLatin1String("INDEX")) return index(args);
        if (fn == QLatin1String("CHOOSE") && args.size() >= 2 && !(m_arrayDepth > 0 && isMulti(args.at(0)))) {
            double d = 0.0;
            Value err;
            if (!toNumber(toScalar(args.at(0)), d, err)) return err;
            d = std::trunc(d);
            return d < 1 || d >= args.size() ? ExprValue(makeErrVal(QStringLiteral("#VALUE!"))) : args.at(int(d));
        }
        if (fn == QLatin1String("IF") && args.size() >= 2 && args.size() <= 3 && !(m_arrayDepth > 0 && isMulti(args.at(0)))) {
            bool cond = false;
            Value err;
            if (!toBool(toScalar(args.at(0)), cond, err)) return err;
            if (cond) return args.at(1);
            return args.size() == 3 ? args.at(2) : ExprValue(makeBoolVal(false));
        }
        if (m_arrayDepth > 0) {
            static const QSet<QString> scalarFns = {
                QStringLiteral("ABS"), QStringLiteral("SQRT"), QStringLiteral("INT"), QStringLiteral("TRUNC"), QStringLiteral("SIGN"),
                QStringLiteral("ROUND"), QStringLiteral("ROUNDUP"), QStringLiteral("ROUNDDOWN"), QStringLiteral("MOD"),
                QStringLiteral("CEILING"), QStringLiteral("FLOOR"), QStringLiteral("CEILING.MATH"), QStringLiteral("FLOOR.MATH"), QStringLiteral("MROUND"),
                QStringLiteral("POWER"), QStringLiteral("EXP"), QStringLiteral("LN"), QStringLiteral("LOG"), QStringLiteral("LOG10"),
                QStringLiteral("SIN"), QStringLiteral("COS"), QStringLiteral("TAN"), QStringLiteral("ASIN"), QStringLiteral("ACOS"),
                QStringLiteral("ATAN"), QStringLiteral("ATAN2"), QStringLiteral("RADIANS"), QStringLiteral("DEGREES"),
                QStringLiteral("NOT"), QStringLiteral("LEFT"), QStringLiteral("RIGHT"), QStringLiteral("MID"), QStringLiteral("LEN"),
                QStringLiteral("TRIM"), QStringLiteral("UPPER"), QStringLiteral("LOWER"), QStringLiteral("VALUE"), QStringLiteral("TEXT"),
                QStringLiteral("ISNUMBER"), QStringLiteral("ISBLANK"), QStringLiteral("ISERROR"), QStringLiteral("IFERROR"), QStringLiteral("IF"),
                QStringLiteral("CONCATENATE")};
            static const QHash<QString, int> keyArgument = {
                {QStringLiteral("COUNTIF"), 1}, {QStringLiteral("SUMIF"), 1}, {QStringLiteral("AVERAGEIF"), 1},
                {QStringLiteral("VLOOKUP"), 0}, {QStringLiteral("HLOOKUP"), 0}, {QStringLiteral("XLOOKUP"), 0}, {QStringLiteral("MATCH"), 0}};
            const int key = keyArgument.value(fn, -1);
            if (key >= 0 && key < args.size() && isMulti(args.at(key))) {
                return mapElements({args.at(key)}, [&](const QList<Value> &v) {
                    QList<ExprValue> one = args;
                    one[key] = v.first();
                    const ExprValue res = callFunction(fn, one);
                    return toScalar(res);
                });
            }
            bool any = false;
            if (scalarFns.contains(fn)) for (const ExprValue &a : args) any = any || isMulti(a);
            if (any) {
                return mapElements(args, [&](const QList<Value> &v) {
                    QList<ExprValue> one;
                    for (int i = 0; i < v.size(); ++i) {
                        one.append(v.at(i));
                        one.last().omitted = args.at(i).omitted;
                    }
                    return toScalar(callFunction(fn, one));
                });
            }
        }
        if (fn == QLatin1String("VLOOKUP") || fn == QLatin1String("HLOOKUP") || fn == QLatin1String("XLOOKUP") || fn == QLatin1String("MATCH")) return lookup(fn, args);
        return evalFunction(fn, args);
    }

    Value logical(const QString &fn, const QList<ExprValue> &args)
    {
        int trues = 0, falses = 0;
        const auto add = [&](bool b) { ++(b ? trues : falses); };
        for (const ExprValue &a : args) {
            if (a.shape == ExprValue::Shape::Single) {
                bool b = false;
                Value err;
                if (!toBool(a.single, b, err)) return err;
                add(b);
                continue;
            }
            for (int s = a.sheet1; s <= a.sheet2; ++s) {
                for (int r = 0; r < a.rows; ++r) {
                    for (int c = 0; c < a.cols; ++c) {
                        const Value &v = s >= 0 ? cell(s, a.r1 + r, a.c1 + c) : item(a, r, c);
                        if (v.kind == Kind::Unknown || v.kind == Kind::Error) return v;
                        if (v.kind == Kind::Bool) add(v.boolValue);
                        if (v.kind == Kind::Number) add(v.numberValue != 0.0);
                    }
                }
            }
        }
        if (trues + falses == 0) return makeErrVal(QStringLiteral("#VALUE!"));
        if (fn == QLatin1String("AND")) return makeBoolVal(falses == 0);
        if (fn == QLatin1String("OR")) return makeBoolVal(trues > 0);
        return makeBoolVal(trues % 2 == 1);
    }

    /// CEILING, FLOOR and their .MATH variants.
    static Value roundToMultiple(const QString &fn, double x, double step, bool away)
    {
        const bool math = fn.endsWith(QLatin1String(".MATH"));
        const bool ceiling = fn.startsWith(QLatin1String("CEILING"));
        if (math) step = std::fabs(step);
        if (x == 0.0) return makeNumVal(0.0);
        if (step == 0.0) return ceiling || math ? makeNumVal(0.0) : makeErrVal(QStringLiteral("#DIV/0!"));
        if (x > 0.0 && step < 0.0) return makeErrVal(QStringLiteral("#NUM!"));
        const double q = x / step;
        // Towards larger numbers for CEILING, smaller for FLOOR; the .MATH mode mirrors negative numbers.
        bool up = ceiling;
        if (math && x < 0.0 && away) up = !up;
        return makeNumVal(roundDecimal(q, 0, (q > 0) == up ? Rounding::Up : Rounding::Down) * step);
    }

    Value evalFunction(const QString &fn, const QList<ExprValue> &args)
    {
        const auto is = [&](const char *name) { return fn == QLatin1String(name); };
        const int n = args.size();
        const Value badCall = makeErrVal(QStringLiteral("#VALUE!"));
        Value err;
        const auto arg = [&](int i) { return toScalar(args.at(i)); };
        const auto num = [&](int i, double &x) { return toNumber(arg(i), x, err); };
        const auto text = [&](int i, QString &s) { return toText(arg(i), s, err); };

        if (is("SUM")) return aggregate(9, args, 0);
        if (is("AVERAGE")) return aggregate(1, args, 0);
        if (is("COUNT")) return aggregate(2, args, 0);
        if (is("COUNTA")) return aggregate(3, args, 0);
        if (is("MAX")) return aggregate(4, args, 0);
        if (is("MIN")) return aggregate(5, args, 0);
        if (is("PRODUCT")) return aggregate(6, args, 0);
        if (is("SUMPRODUCT")) return sumProduct(args);
        if (is("AND") || is("OR") || is("XOR")) return logical(fn, args);

        if (is("SUBTOTAL")) {
            if (n < 2) return badCall;
            double code = 0.0;
            if (!num(0, code)) return err;
            const int raw = int(std::trunc(code));
            const int base = raw >= 101 && raw <= 111 ? raw - 100 : raw;
            if (!QList<int>{1, 2, 3, 4, 5, 6, 9}.contains(base)) return makeUnknownVal(QStringLiteral("unsupported_subtotal_code:%1").arg(raw));
            for (int i = 1; i < n; ++i) {
                if (isPlainRef(args.at(i))) continue;
                return args.at(i).single.kind == Kind::Unknown || args.at(i).single.kind == Kind::Error ? args.at(i).single : badCall;
            }
            return aggregate(base, args, 1, true, raw > 100);
        }

        if (is("COUNTIF")) return n == 2 ? conditional('C', nullptr, args) : badCall;
        if (is("COUNTIFS")) return conditional('C', nullptr, args);
        if (is("SUMIFS") || is("AVERAGEIFS")) return n >= 3 ? conditional(is("SUMIFS") ? 'S' : 'A', &args.first(), args.mid(1)) : badCall;
        if (is("SUMIF") || is("AVERAGEIF")) {
            if (n < 2 || n > 3) return badCall;
            ExprValue values = args.at(n == 3 ? 2 : 0);
            // The summed cells start at the first cell of the last argument and have the size of the first one.
            if (n == 3 && isPlainRef(values) && isRef(args.at(0))) {
                values = makeRef(values.sheet1, values.sheet1, values.r1, values.c1, values.r1 + args.at(0).fullRows - 1, values.c1 + args.at(0).fullCols - 1);
            }
            return conditional(is("SUMIF") ? 'S' : 'A', &values, args.mid(0, 2));
        }

        if (is("NOT")) {
            bool b = false;
            if (n != 1) return badCall;
            return toBool(arg(0), b, err) ? makeBoolVal(!b) : err;
        }
        if (is("IFERROR")) {
            if (n != 2) return badCall;
            const Value v = arg(0);
            return v.kind == Kind::Error ? arg(1) : v;
        }
        if (is("ISBLANK") || is("ISNUMBER") || is("ISERROR")) {
            if (n != 1) return badCall;
            const Value v = arg(0);
            if (v.kind == Kind::Unknown) return v;
            return makeBoolVal(v.kind == (is("ISBLANK") ? Kind::Empty : is("ISNUMBER") ? Kind::Number : Kind::Error));
        }
        if (is("IFS")) {
            if (n < 2 || n % 2) return badCall;
            for (int i = 0; i < n; i += 2) {
                bool b = false;
                if (!toBool(arg(i), b, err)) return err;
                if (b) return arg(i + 1);
            }
            return makeErrVal(QStringLiteral("#N/A"));
        }
        if (is("SWITCH")) {
            if (n < 3) return badCall;
            const Value key = arg(0);
            if (key.kind == Kind::Unknown || key.kind == Kind::Error) return key;
            int i = 1;
            for (; i + 1 < n; i += 2) {
                const Value same = compareValues(key, arg(i), Token::Eq);
                if (same.kind != Kind::Bool) return same;
                if (same.boolValue) return arg(i + 1);
            }
            return i < n ? arg(i) : makeErrVal(QStringLiteral("#N/A"));
        }

        if (is("PI")) return n == 0 ? makeNumVal(3.14159265358979323846) : badCall;
        static const QSet<QString> oneNumber = {
            QStringLiteral("ABS"), QStringLiteral("INT"), QStringLiteral("SQRT"), QStringLiteral("SIGN"), QStringLiteral("SIN"), QStringLiteral("COS"),
            QStringLiteral("TAN"), QStringLiteral("ATAN"), QStringLiteral("ASIN"), QStringLiteral("ACOS"), QStringLiteral("LN"), QStringLiteral("LOG10"),
            QStringLiteral("EXP"), QStringLiteral("RADIANS"), QStringLiteral("DEGREES")};
        if (oneNumber.contains(fn)) {
            double x = 0.0;
            if (n != 1) return badCall;
            if (!num(0, x)) return err;
            constexpr double kPiVal = 3.14159265358979323846;
            if (is("ABS")) return makeNumVal(std::fabs(x));
            if (is("INT")) return makeNumVal(std::floor(x));
            if (is("SIGN")) return makeNumVal(x > 0.0 ? 1.0 : x < 0.0 ? -1.0 : 0.0);
            if (is("SIN")) return makeNumVal(std::sin(x));
            if (is("COS")) return makeNumVal(std::cos(x));
            if (is("TAN")) return makeNumVal(std::tan(x));
            if (is("ATAN")) return makeNumVal(std::atan(x));
            if (is("EXP")) return makeNumVal(std::exp(x));
            if (is("RADIANS")) return makeNumVal(x * kPiVal / 180.0);
            if (is("DEGREES")) return makeNumVal(x * 180.0 / kPiVal);
            const bool inside = is("SQRT") ? x >= 0.0 : is("ASIN") || is("ACOS") ? std::fabs(x) <= 1.0 : x > 0.0;
            if (!inside) return makeErrVal(QStringLiteral("#NUM!"));
            return makeNumVal(is("SQRT") ? std::sqrt(x) : is("ASIN") ? std::asin(x) : is("ACOS") ? std::acos(x) : is("LN") ? std::log(x) : std::log10(x));
        }
        if (is("ROUND") || is("ROUNDUP") || is("ROUNDDOWN") || is("TRUNC")) {
            double x = 0.0, d = 0.0;
            if (n != 2 && !(is("TRUNC") && n == 1)) return badCall;
            if (!num(0, x) || (n == 2 && !num(1, d))) return err;
            return makeNumVal(roundDecimal(x, d, is("ROUND") ? Rounding::Nearest : is("ROUNDUP") ? Rounding::Up : Rounding::Down));
        }
        if (is("CEILING") || is("FLOOR") || is("CEILING.MATH") || is("FLOOR.MATH")) {
            const bool math = fn.endsWith(QLatin1String(".MATH"));
            double x = 0.0, step = 1.0, mode = 0.0;
            if (math ? n < 1 || n > 3 : n != 2) return badCall;
            if (!num(0, x) || (n > 1 && !args.at(1).omitted && !num(1, step)) || (n > 2 && !num(2, mode))) return err;
            return roundToMultiple(fn, x, step, mode != 0.0);
        }
        if (is("MROUND") || is("MOD") || is("POWER") || is("ATAN2")) {
            double x = 0.0, y = 0.0;
            if (n != 2) return badCall;
            if (!num(0, x) || !num(1, y)) return err;
            if (is("POWER")) return power(x, y);
            if (is("MOD")) return y == 0.0 ? makeErrVal(QStringLiteral("#DIV/0!")) : makeNumVal(addNumbers(x, -y * std::floor(x / y)));
            if (is("ATAN2")) return x == 0.0 && y == 0.0 ? makeErrVal(QStringLiteral("#DIV/0!")) : makeNumVal(std::atan2(y, x));
            if (x == 0.0 || y == 0.0) return makeNumVal(0.0);
            if ((x > 0.0) != (y > 0.0)) return makeErrVal(QStringLiteral("#NUM!"));
            return makeNumVal(roundDecimal(x / y, 0, Rounding::Nearest) * y);
        }
        if (is("LOG")) {
            double x = 0.0, base = 10.0;
            if (n < 1 || n > 2) return badCall;
            if (!num(0, x) || (n == 2 && !num(1, base))) return err;
            if (x <= 0.0 || base <= 0.0) return makeErrVal(QStringLiteral("#NUM!"));
            if (base == 1.0) return makeErrVal(QStringLiteral("#DIV/0!"));
            return makeNumVal(base == 10.0 ? std::log10(x) : base == 2.0 ? std::log2(x) : std::log(x) / std::log(base));
        }

        if (is("VALUE")) {
            double x = 0.0;
            if (n != 1) return badCall;
            const Value v = arg(0);
            if (v.kind == Kind::Bool) return badCall;
            return toNumber(v, x, err) ? makeNumVal(x) : err;
        }
        if (is("CONCAT") || is("CONCATENATE")) {
            QString out, s;
            for (int i = 0; i < n; ++i) {
                const ExprValue &a = args.at(i);
                if (is("CONCATENATE") || a.shape == ExprValue::Shape::Single) {
                    if (!text(i, s)) return err;
                    out += s;
                    continue;
                }
                for (int sh = a.sheet1; sh <= a.sheet2; ++sh) {
                    for (int r = 0; r < a.rows; ++r) {
                        for (int c = 0; c < a.cols; ++c) {
                            if (!toText(sh >= 0 ? cell(sh, a.r1 + r, a.c1 + c) : item(a, r, c), s, err)) return err;
                            out += s;
                        }
                    }
                }
            }
            return out.size() > 32767 ? badCall : makeStrVal(out);
        }
        if (is("TEXT")) {
            if (n != 2) return badCall;
            const Value v = arg(0);
            QString format, plain;
            if (!text(1, format)) return err;
            if (v.kind == Kind::Error || v.kind == Kind::Unknown) return v;
            const bool plainKnown = toText(v, plain, err);
            const Value refused = makeUnknownVal(QStringLiteral("unsupported_text_format:%1").arg(format));
            if (v.kind == Kind::Bool) return makeStrVal(plain);
            double x = 0.0;
            if (v.kind == Kind::String && !toNumber(v, x, err)) {
                if (err.kind == Kind::Unknown) return err;
                return format.contains(QLatin1Char('@')) && format != QLatin1String("@") ? refused : makeStrVal(plain);
            }
            if (v.kind == Kind::Number) x = v.numberValue;
            if (format == QLatin1String("@") || format.compare(QLatin1String("General"), Qt::CaseInsensitive) == 0) {
                return plainKnown && (plain.size() <= 11 || v.kind == Kind::String) ? makeStrVal(plain) : refused;
            }
            QString out;
            return TextFormat::apply(x, format, m_store.date1904, out) ? makeStrVal(out) : refused;
        }
        if (is("LEFT") || is("RIGHT") || is("MID")) {
            const bool mid = is("MID");
            QString s;
            double a = 1.0, len = 1.0;
            if (mid ? n != 3 : n < 1 || n > 2) return badCall;
            if (!text(0, s) || (mid && (!num(1, a) || !num(2, len))) || (!mid && n == 2 && !num(1, len))) return err;
            a = std::trunc(a);
            len = std::trunc(len);
            if (a < 1 || len < 0) return badCall;
            const int size = int(qMin(len, 40000.0));
            return makeStrVal(mid ? s.mid(int(qMin(a, 40000.0)) - 1, size) : is("LEFT") ? s.left(size) : s.right(size));
        }
        if (is("LEN") || is("TRIM") || is("UPPER") || is("LOWER")) {
            QString s;
            if (n != 1) return badCall;
            if (!text(0, s)) return err;
            if (is("LEN")) return makeNumVal(double(s.size()));
            // Excel removes extra spaces only; line breaks and tabs stay.
            if (is("TRIM")) return makeStrVal(s.split(QLatin1Char(' '), Qt::SkipEmptyParts).join(QLatin1Char(' ')));
            return makeStrVal(is("UPPER") ? s.toUpper() : s.toLower());
        }

        return makeUnknownVal(QStringLiteral("unsupported_function:%1").arg(fn));
    }
};

bool isCacheStaleForCell(const AiExcelCellSnapshot &cs, const AiExcelEvalCellResult &er)
{
    if (!cs.hasCachedValue) return false;
    if (er.status != QLatin1String("evaluated") && er.status != QLatin1String("error")) return false;
    const QString cached = cs.cachedValue.trimmed();
    if (er.computed.kind == Kind::Error) return cached != er.computed.errorCode;
    if (er.computed.kind == Kind::Number) {
        bool ok = false;
        const double a = cached.toDouble(&ok), b = er.computed.numberValue;
        if (!ok) return true;
        const double diff = std::fabs(a - b);
        // Sums that cancel out leave 0 in one program and 1E-17 in another.
        return diff > 1e-12 * qMax(std::fabs(a), std::fabs(b)) && !((a == 0.0 || b == 0.0) && diff < 1e-14);
    }
    if (er.computed.kind == Kind::Bool) {
        const QString u = cached.toUpper();
        const bool yes = u == QLatin1String("1") || u == QLatin1String("TRUE");
        return (!yes && u != QLatin1String("0") && u != QLatin1String("FALSE")) || yes != er.computed.boolValue;
    }
    return cs.cachedValue != er.computed.toDisplayString();
}

/// A worksheet being edited, with its cells indexed: thousands of values are written back at once.
struct EditedSheet
{
    QDomDocument dom;
    QDomElement sheetData;
    QMap<int, QDomElement> rows;
    QHash<int, QMap<int, QDomElement>> cells; // row -> column -> <c>

    void index()
    {
        rows.clear();
        cells.clear();
        QDomElement root = dom.documentElement();
        sheetData = evFirstChildByLocal(root, QStringLiteral("sheetData"));
        if (sheetData.isNull()) {
            sheetData = dom.createElement(QStringLiteral("sheetData"));
            root.appendChild(sheetData);
        }
        for (QDomElement r = sheetData.firstChildElement(); !r.isNull(); r = r.nextSiblingElement()) {
            const int row = evAttrLocal(r, QStringLiteral("r")).toInt();
            if (evLocalTag(r) != QLatin1String("row") || row <= 0) continue;
            rows.insert(row, r);
            for (QDomElement c = r.firstChildElement(); !c.isNull(); c = c.nextSiblingElement()) {
                int cr = 0, cc = 0;
                if (evLocalTag(c) == QLatin1String("c") && parseEvCellCoord(evAttrLocal(c, QStringLiteral("r")), cr, cc)) cells[row].insert(cc, c);
            }
        }
    }

    QDomElement cell(int row, int col)
    {
        if (!rows.contains(row)) {
            QDomElement r = dom.createElement(QStringLiteral("row"));
            r.setAttribute(QStringLiteral("r"), QString::number(row));
            const auto next = rows.upperBound(row);
            if (next == rows.end()) sheetData.appendChild(r);
            else sheetData.insertBefore(r, next.value());
            rows.insert(row, r);
        }
        QMap<int, QDomElement> &inRow = cells[row];
        if (!inRow.contains(col)) {
            QDomElement c = dom.createElement(QStringLiteral("c"));
            c.setAttribute(QStringLiteral("r"), evColToLetters(col) + QString::number(row));
            const auto next = inRow.upperBound(col);
            if (next == inRow.end()) rows[row].appendChild(c);
            else rows[row].insertBefore(c, next.value());
            inRow.insert(col, c);
        }
        return inRow.value(col);
    }
};

void removeChildElementsByLocal(QDomElement &parent, const QSet<QString> &locals)
{
    QDomElement ch = parent.firstChildElement();
    while (!ch.isNull()) {
        QDomElement next = ch.nextSiblingElement();
        if (locals.contains(evLocalTag(ch))) {
            parent.removeChild(ch);
        }
        ch = next;
    }
}

void setWorksheetCellCache(QDomDocument &wsDom,
                           QDomElement &cEl,
                           const AiExcelEvalCellResult &er)
{
    removeChildElementsByLocal(cEl, {QStringLiteral("v")});
    if (er.status != QLatin1String("evaluated") && er.status != QLatin1String("error")) {
        cEl.removeAttribute(QStringLiteral("t"));
        return;
    }

    QDomElement vEl = wsDom.createElement(QStringLiteral("v"));
    if (er.computed.kind == AiExcelEvalValue::Kind::Error) {
        cEl.setAttribute(QStringLiteral("t"), QStringLiteral("e"));
        vEl.appendChild(wsDom.createTextNode(er.computed.errorCode));
    } else if (er.computed.kind == AiExcelEvalValue::Kind::Bool) {
        cEl.setAttribute(QStringLiteral("t"), QStringLiteral("b"));
        vEl.appendChild(wsDom.createTextNode(er.computed.boolValue ? QStringLiteral("1") : QStringLiteral("0")));
    } else if (er.computed.kind == AiExcelEvalValue::Kind::String) {
        cEl.setAttribute(QStringLiteral("t"), QStringLiteral("str"));
        vEl.appendChild(wsDom.createTextNode(AiExcelCellText::cleanXml(er.computed.stringValue)));
    } else {
        cEl.removeAttribute(QStringLiteral("t"));
        vEl.appendChild(wsDom.createTextNode(QString::number(er.computed.numberValue, 'g', QLocale::FloatingPointShortest)));
    }
    cEl.appendChild(vEl);
}

void collectReachableDependents(const AiExcelDependencyGraph &graph,
                                const QString &seedAddr,
                                QSet<QString> &visited)
{
    QQueue<QString> q;
    for (const QString &dep : graph.dependentsByCell.value(seedAddr)) {
        if (!visited.contains(dep)) {
            visited.insert(dep);
            q.enqueue(dep);
        }
    }
    while (!q.isEmpty()) {
        const QString cur = q.dequeue();
        for (const QString &nxt : graph.dependentsByCell.value(cur)) {
            if (!visited.contains(nxt)) {
                visited.insert(nxt);
                q.enqueue(nxt);
            }
        }
    }
}

} // namespace

QString AiExcelEvalValue::toDisplayString() const
{
    switch (kind) {
    case Kind::Empty: return {};
    case Kind::Number: return QString::number(numberValue, 'g', 15).toUpper(); // 1E+20
    case Kind::String: return stringValue;
    case Kind::Bool: return boolValue ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    case Kind::Error: return errorCode;
    case Kind::Unknown: return QStringLiteral("<requires_recalc>");
    }
    return {};
}

QJsonObject AiExcelEvalValue::toJson() const
{
    QString kindStr = QStringLiteral("empty");
    switch (kind) {
    case Kind::Empty: kindStr = QStringLiteral("empty"); break;
    case Kind::Number: kindStr = QStringLiteral("number"); break;
    case Kind::String: kindStr = QStringLiteral("string"); break;
    case Kind::Bool: kindStr = QStringLiteral("bool"); break;
    case Kind::Error: kindStr = QStringLiteral("error"); break;
    case Kind::Unknown: kindStr = QStringLiteral("unknown"); break;
    }
    QJsonObject obj{
        {QStringLiteral("kind"), kindStr},
        {QStringLiteral("display"), toDisplayString()}
    };
    if (kind == Kind::Number) obj.insert(QStringLiteral("number"), numberValue);
    if (kind == Kind::Bool) obj.insert(QStringLiteral("bool"), boolValue);
    if (kind == Kind::Error) obj.insert(QStringLiteral("error_code"), errorCode);
    if (kind == Kind::Unknown && !unknownReason.isEmpty()) {
        obj.insert(QStringLiteral("unknown_reason"), unknownReason);
    }
    return obj;
}

QJsonObject AiExcelEvalCellResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("address"), address},
        {QStringLiteral("sheet_name"), sheetName},
        {QStringLiteral("cell_ref"), cellRef},
        {QStringLiteral("formula"), formula},
        {QStringLiteral("status"), status},
        {QStringLiteral("computed"), computed.toJson()},
        {QStringLiteral("had_cached_value"), hadCachedValue},
        {QStringLiteral("cached_value"), cachedValue},
        {QStringLiteral("stale_cache"), staleCache},
        {QStringLiteral("depends_on_hidden_rows"), dependsOnHiddenRows},
        {QStringLiteral("hidden_row_cells"), QJsonArray::fromStringList(hiddenRowCells)},
        {QStringLiteral("reason"), reason}
    };
}

QJsonObject AiExcelWorkbookEvalReport::toJson() const
{
    QJsonObject cellMap;
    QStringList addrs = cellsByAddress.keys();
    std::sort(addrs.begin(), addrs.end());
    for (const QString &a : addrs) {
        cellMap.insert(a, cellsByAddress.value(a).toJson());
    }
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("source_path"), sourcePath},
        {QStringLiteral("revision_sha256"), revisionSha256},
        {QStringLiteral("cells"), cellMap},
        {QStringLiteral("stale_cache_addresses"), QJsonArray::fromStringList(staleCacheAddresses)},
        {QStringLiteral("requires_external_recalc_addresses"), QJsonArray::fromStringList(requiresExternalRecalcAddresses)},
        {QStringLiteral("error_addresses"), QJsonArray::fromStringList(errorAddresses)},
        {QStringLiteral("hidden_row_dependent_addresses"), QJsonArray::fromStringList(hiddenRowDependentAddresses)}
    };
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

QJsonObject AiExcelDependentDelta::toJson() const
{
    return QJsonObject{
        {QStringLiteral("address"), address},
        {QStringLiteral("formula"), formula},
        {QStringLiteral("old_display_value"), oldDisplayValue},
        {QStringLiteral("new_display_value"), newDisplayValue},
        {QStringLiteral("status"), status},
        {QStringLiteral("reason"), reason}
    };
}

QJsonObject AiExcelTargetedEditResult::toJson() const
{
    QJsonArray chArr;
    for (const AiExcelDependentDelta &d : dependentChanges) chArr.append(d.toJson());
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("source_revision_sha256"), sourceRevisionSha256},
        {QStringLiteral("cells_edited"), cellsEdited},
        {QStringLiteral("dependent_cells_recalculated"), dependentCellsRecalculated},
        {QStringLiteral("dependent_cells_requiring_external_recalc"), dependentCellsRequiringExternalRecalc},
        {QStringLiteral("dependent_changes"), chArr},
        {QStringLiteral("after_eval"), afterEval.toJson()},
        {QStringLiteral("commit_report"), commitReport.toJson()}
    };
    if (!warnings.isEmpty()) obj.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(warnings));
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

bool AiExcelFormulaEvaluator::evaluateWorkbook(const AiExcelWorkbookModel &model,
                                             AiExcelWorkbookEvalReport &reportOut)
{
    reportOut = AiExcelWorkbookEvalReport{};
    reportOut.sourcePath = model.sourcePath;
    reportOut.revisionSha256 = model.revisionSha256;

    if (AiToolCancellation::isCancelled()) {
        reportOut.error = QStringLiteral("Локальный пересчёт Excel отменён пользователем.");
        return false;
    }

    QStringList formulaEvalOrder;
    QSet<QString> seenAddrs;
    for (const QString &addr : model.graph.topologicalOrder) {
        if (!seenAddrs.contains(addr)) {
            seenAddrs.insert(addr);
            formulaEvalOrder.append(addr);
        }
    }
    for (const AiExcelSheetSnapshot &sh : model.sheets) {
        for (const AiExcelCellSnapshot &cs : sh.cells) {
            const QString expr = !cs.expandedFormula.isEmpty() ? cs.expandedFormula : cs.formula;
            if (expr.trimmed().isEmpty()) continue;
            const QString addr = sh.name + QLatin1Char('!') + cs.ref;
            if (!seenAddrs.contains(addr)) {
                seenAddrs.insert(addr);
                formulaEvalOrder.append(addr);
            }
        }
    }

    ValueStore store(model);
    EvalEngine engine(model, store);
    // Cells of a cycle are refused first: what depends on them must not be calculated from old values.
    std::stable_partition(formulaEvalOrder.begin(), formulaEvalOrder.end(), [&](const QString &a) { return model.graph.cyclicCells.contains(a); });

    // Usually one pass is enough. A formula that reads a cell the dependency graph does not list waits for the next one.
    bool lastPass = false;
    while (!formulaEvalOrder.isEmpty()) {
        QStringList postponed;
        for (const QString &addr : formulaEvalOrder) {
            if (AiToolCancellation::isCancelled()) {
                reportOut.error = QStringLiteral("Локальный пересчёт Excel отменён пользователем.");
                return false;
            }
            const int bang = addr.lastIndexOf(QLatin1Char('!'));
            const int sheet = bang > 0 ? store.sheetIndex(addr.left(bang)) : -1;
            int row = 0, col = 0;
            if (sheet < 0 || !parseEvCellCoord(addr.mid(bang + 1), row, col)) continue;
            const AiExcelSheetSnapshot &snap = *store.sheets.at(sheet).snap;
            const auto csIt = snap.cells.constFind(evCellKey(row, col));
            if (csIt == snap.cells.constEnd()) continue;
            const AiExcelCellSnapshot &cs = csIt.value();
            const QString expr = !cs.expandedFormula.isEmpty() ? cs.expandedFormula : cs.formula;
            if (expr.trimmed().isEmpty()) continue;

            AiExcelEvalCellResult er;
            er.address = addr;
            er.sheetName = snap.name;
            er.cellRef = cs.ref;
            er.formula = expr;
            er.hadCachedValue = cs.hasCachedValue;
            er.cachedValue = cs.cachedValue;

            if (model.graph.cyclicCells.contains(addr)) {
                er.computed = makeUnknownVal(QStringLiteral("circular_reference"));
            } else if (model.graph.externalDependencyCells.contains(addr)) {
                er.computed = makeUnknownVal(QStringLiteral("external_reference"));
            } else if (model.graph.unknownDependencyCells.contains(addr)) {
                er.computed = makeUnknownVal(QStringLiteral("unknown_reference"));
            } else {
                er.computed = engine.evalCell(sheet, cs);
                er.dependsOnHiddenRows = engine.dependsOnHiddenRows;
                er.hiddenRowCells = engine.hiddenRowCells;
                if (er.computed.kind == Kind::Unknown && engine.hitPending) {
                    if (!lastPass) {
                        postponed.append(addr);
                        continue;
                    }
                    er.computed = makeUnknownVal(QStringLiteral("dependency_not_calculated"));
                }
            }

            if (er.computed.kind == Kind::Unknown) {
                er.status = QStringLiteral("requires_external_recalc");
                er.reason = er.computed.unknownReason;
                store.sheets[sheet].values.insert(csIt.key(), makeUnknownVal(QStringLiteral("depends_on_unrecalculated_cell:%1").arg(addr)));
            } else {
                er.status = er.computed.kind == Kind::Error ? QStringLiteral("error") : QStringLiteral("evaluated");
                er.reason = er.computed.errorCode;
                store.sheets[sheet].values.insert(csIt.key(), er.computed);
            }

            er.staleCache = isCacheStaleForCell(cs, er);
            reportOut.cellsByAddress.insert(addr, er);
            if (er.staleCache) reportOut.staleCacheAddresses.append(addr);
            if (er.status == QLatin1String("requires_external_recalc")) reportOut.requiresExternalRecalcAddresses.append(addr);
            if (er.status == QLatin1String("error")) reportOut.errorAddresses.append(addr);
            if (er.dependsOnHiddenRows) reportOut.hiddenRowDependentAddresses.append(addr);
        }
        lastPass = postponed.size() == formulaEvalOrder.size();
        formulaEvalOrder = postponed;
    }

    reportOut.ok = true;
    return true;
}

bool AiExcelFormulaEvaluator::evaluateFile(const QString &xlsxPath,
                                         AiExcelWorkbookEvalReport &reportOut,
                                         QString *errOut)
{
    AiExcelWorkbookModel model;
    QString err;
    if (!AiExcelWorkbookModel::loadFromFile(xlsxPath, model, &err)) {
        reportOut = AiExcelWorkbookEvalReport{};
        reportOut.ok = false;
        reportOut.sourcePath = xlsxPath;
        reportOut.error = err;
        if (errOut) *errOut = err;
        return false;
    }
    if (!evaluateWorkbook(model, reportOut)) {
        if (errOut) *errOut = reportOut.error;
        return false;
    }
    return true;
}

bool AiExcelFormulaEvaluator::applyTargetedEdits(const AiExcelTargetedEditRequest &req,
                                                 AiExcelTargetedEditResult &resOut)
{
    resOut = AiExcelTargetedEditResult{};
    resOut.outputPath = req.outputPath;

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Операция правки Excel отменена пользователем.");
        return false;
    }

    AiOoxmlPackage pkg;
    QString err;
    if (!pkg.open(req.sourcePath, AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
        resOut.error = err;
        return false;
    }

    resOut.sourceRevisionSha256 = QString::fromLatin1(pkg.packageSha256().toHex());
    if (!req.expectedRevisionSha256.trimmed().isEmpty() &&
        resOut.sourceRevisionSha256.compare(req.expectedRevisionSha256.trimmed(), Qt::CaseInsensitive) != 0) {
        resOut.error = QStringLiteral("Хеш ревизии Excel-книги не совпадает: ожидался %1, получен %2.")
                           .arg(req.expectedRevisionSha256.trimmed(), resOut.sourceRevisionSha256);
        return false;
    }

    if (pkg.audit().hasDigitalSignatures && !req.allowDropSignatures) {
        resOut.error = QStringLiteral("Книга Excel содержит цифровую подпись; изменение запрещено без allowDropSignatures.");
        return false;
    }

    AiExcelWorkbookModel beforeModel;
    if (!AiExcelWorkbookModel::loadFromPackage(pkg, beforeModel, &err)) {
        resOut.error = err;
        return false;
    }

    AiExcelWorkbookEvalReport beforeEval;
    if (!evaluateWorkbook(beforeModel, beforeEval)) {
        resOut.error = beforeEval.error;
        return false;
    }

    QHash<QString, QString> sheetToPart;
    for (const AiExcelSheetSnapshot &sh : beforeModel.sheets) sheetToPart.insert(sh.name, sh.partPath);
    const QString wbPart = pkg.audit().mainPartPath.isEmpty() ? QStringLiteral("xl/workbook.xml") : pkg.audit().mainPartPath;
    const QString wbRelsPart = wbPart.section(QLatin1Char('/'), 0, -2) + QStringLiteral("/_rels/") + wbPart.section(QLatin1Char('/'), -1) + QStringLiteral(".rels");
    QString chainPart;
    for (const AiOoxmlRelationship &r : pkg.audit().relationshipsBySource.value(wbPart)) {
        if (!r.isExternal && r.type.endsWith(QLatin1String("/calcChain"))) chainPart = r.resolvedPartPath;
    }

    // Validate edit ops before touching XML
    struct ValidEdit {
        AiExcelCellEditOp op;
        QString partPath;
        QString normRef;
        int row = 0;
        int col = 0;
        QString fullAddr;
    };
    QList<ValidEdit> validEdits;
    for (const AiExcelCellEditOp &op : req.edits) {
        const AiExcelSheetSnapshot *sh = beforeModel.findSheet(op.sheetName);
        if (!sh || !sheetToPart.contains(sh->name)) {
            resOut.error = QStringLiteral("Лист '%1' не найден в книге Excel.").arg(op.sheetName);
            return false;
        }
        int r = 0, c = 0;
        if (!parseEvCellCoord(op.cellRef, r, c)) {
            resOut.error = QStringLiteral("Некорректная ссылка ячейки '%1'.").arg(op.cellRef);
            return false;
        }
        const QString normRef = evColToLetters(c) + QString::number(r);
        const QString fullAddr = sh->name + QLatin1Char('!') + normRef;
        const AiExcelCellSnapshot *oldCell = beforeModel.findCell(sh->name, normRef);
        if (op.hasExpectedOldValue) {
            const QString actualOldVal = oldCell ? oldCell->cachedValue.trimmed() : QString();
            if (actualOldVal != op.expectedOldValue.trimmed()) {
                resOut.error = QStringLiteral("Значение ячейки %1 не совпадает с ожидаемым: ожидалось '%2', фактически '%3'.")
                                   .arg(fullAddr, op.expectedOldValue, actualOldVal);
                return false;
            }
        }
        if (op.hasExpectedOldFormula) {
            const QString actualOldF = oldCell
                                           ? (!oldCell->expandedFormula.isEmpty() ? oldCell->expandedFormula : oldCell->formula).trimmed()
                                           : QString();
            QString wantF = op.expectedOldFormula.trimmed();
            if (wantF.startsWith(QLatin1Char('='))) wantF = wantF.mid(1).trimmed();
            if (actualOldF != wantF) {
                resOut.error = QStringLiteral("Формула ячейки %1 не совпадает с ожидаемой: ожидалась '%2', фактически '%3'.")
                                   .arg(fullAddr, wantF, actualOldF);
                return false;
            }
        }
        if (oldCell && !oldCell->arrayRef.isEmpty() && oldCell->arrayRef.contains(QLatin1Char(':'))) {
            resOut.error = QStringLiteral("Ячейка %1 входит в формулу массива или таблицу данных %2; Excel не позволяет менять её часть.")
                               .arg(fullAddr, oldCell->arrayRef);
            return false;
        }
        for (const QString &m : sh->merges) {
            int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
            if (!parseEvCellCoord(m.section(QLatin1Char(':'), 0, 0), r1, c1) || !parseEvCellCoord(m.section(QLatin1Char(':'), 1, 1), r2, c2)) continue;
            if (r < r1 || r > r2 || c < c1 || c > c2 || (r == r1 && c == c1)) continue;
            if (op.kind == AiExcelCellEditOp::Kind::ClearCell) continue;
            resOut.error = QStringLiteral("Ячейка %1 скрыта внутри объединения %2; значение нужно записать в %3.").arg(fullAddr, m, m.section(QLatin1Char(':'), 0, 0));
            return false;
        }
        ValidEdit ve{op, sheetToPart.value(sh->name), normRef, r, c, fullAddr};
        if (op.kind == AiExcelCellEditOp::Kind::SetFormula && !AiExcelCellText::storageFormula(op.formula, ve.op.formula, &err)) {
            resOut.error = QStringLiteral("%1: %2").arg(fullAddr, err);
            return false;
        }
        if (op.kind == AiExcelCellEditOp::Kind::SetNumber && !std::isfinite(op.numberValue)) {
            resOut.error = QStringLiteral("%1: значение не является конечным числом.").arg(fullAddr);
            return false;
        }
        if (op.kind == AiExcelCellEditOp::Kind::SetText) {
            const AiExcelCellText::Value v = AiExcelCellText::interpret(op.textValue, AiExcelCellText::Place::Text);
            if (v.kind == AiExcelCellText::Value::Kind::Rejected) {
                resOut.error = QStringLiteral("%1: %2.").arg(fullAddr, v.note);
                return false;
            }
            if (!v.note.isEmpty()) resOut.warnings.append(QStringLiteral("%1: %2.").arg(fullAddr, v.note));
            ve.op.textValue = v.text;
        }
        validEdits.append(ve);
    }

    QHash<QString, EditedSheet> wsDoms;
    QSet<QString> dirtyParts;
    auto openSheet = [&](const QString &part) -> EditedSheet * {
        auto it = wsDoms.find(part);
        if (it != wsDoms.end()) return &it.value();
        EditedSheet s;
        if (!parseEvDomStrict(pkg.partBytes(part), s.dom, &err)) return nullptr;
        s.index();
        return &wsDoms.insert(part, s).value();
    };

    for (const ValidEdit &ve : validEdits) {
        EditedSheet *sheet = openSheet(ve.partPath);
        if (!sheet) {
            resOut.error = err;
            return false;
        }
        QDomDocument &wsDom = sheet->dom;
        QDomElement cEl = sheet->cell(ve.row, ve.col);

        // The other cells of a shared formula refer to its first cell: write their formulas out first.
        const QDomElement oldF = evFirstChildByLocal(cEl, QStringLiteral("f"));
        if (evAttrLocal(oldF, QStringLiteral("t")) == QLatin1String("shared") && !oldF.text().trimmed().isEmpty()) {
            const QSet<int> group{evAttrLocal(oldF, QStringLiteral("si")).toInt()};
            if (!AiExcelStructuralRefPlan::expandSharedFormulasInWorksheet(wsDom, ve.op.sheetName, nullptr, &err, &group)) {
                resOut.error = err;
                return false;
            }
        }
        cEl.removeAttribute(QStringLiteral("cm"));
        cEl.removeAttribute(QStringLiteral("vm"));

        removeChildElementsByLocal(cEl, {QStringLiteral("f"), QStringLiteral("v"), QStringLiteral("is")});
        switch (ve.op.kind) {
        case AiExcelCellEditOp::Kind::SetNumber: {
            cEl.removeAttribute(QStringLiteral("t"));
            QDomElement vEl = wsDom.createElement(QStringLiteral("v"));
            vEl.appendChild(wsDom.createTextNode(AiExcelCellText::numberText(ve.op.numberValue)));
            cEl.appendChild(vEl);
            break;
        }
        case AiExcelCellEditOp::Kind::SetText: {
            cEl.setAttribute(QStringLiteral("t"), QStringLiteral("inlineStr"));
            QDomElement isEl = wsDom.createElement(QStringLiteral("is"));
            QDomElement tEl = wsDom.createElement(QStringLiteral("t"));
            tEl.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
            tEl.appendChild(wsDom.createTextNode(ve.op.textValue));
            isEl.appendChild(tEl);
            cEl.appendChild(isEl);
            break;
        }
        case AiExcelCellEditOp::Kind::SetFormula: {
            cEl.removeAttribute(QStringLiteral("t"));
            QDomElement fEl = wsDom.createElement(QStringLiteral("f"));
            fEl.appendChild(wsDom.createTextNode(ve.op.formula));
            cEl.appendChild(fEl);
            break;
        }
        case AiExcelCellEditOp::Kind::ClearCell:
            cEl.removeAttribute(QStringLiteral("t"));
            break;
        }
        dirtyParts.insert(ve.partPath);
        ++resOut.cellsEdited;
    }

    // Update xl/workbook.xml (<calcPr fullCalcOnLoad="1"/>) & drop stale xl/calcChain.xml if present
    QDomDocument wbDom;
    if (!parseEvDomStrict(pkg.partBytes(wbPart), wbDom, &err)) {
        resOut.error = err;
        return false;
    }
    AiExcelCellText::requireCalcOnLoad(wbDom);
    dirtyParts.insert(wbPart);

    QSet<QString> removedParts;
    QDomDocument ctDom;
    QDomDocument wbRelsDom;
    if (!chainPart.isEmpty() && pkg.hasPart(chainPart)) {
        removedParts.insert(chainPart);
        if (pkg.hasPart(QStringLiteral("[Content_Types].xml")) &&
            parseEvDomStrict(pkg.partBytes(QStringLiteral("[Content_Types].xml")), ctDom, nullptr)) {
            QDomElement root = ctDom.documentElement();
            QDomElement ch = root.firstChildElement();
            while (!ch.isNull()) {
                QDomElement next = ch.nextSiblingElement();
                if (evLocalTag(ch) == QLatin1String("Override") &&
                    ch.attribute(QStringLiteral("PartName")).compare(QLatin1Char('/') + chainPart, Qt::CaseInsensitive) == 0) {
                    root.removeChild(ch);
                    dirtyParts.insert(QStringLiteral("[Content_Types].xml"));
                }
                ch = next;
            }
        }
        if (pkg.hasPart(wbRelsPart) && parseEvDomStrict(pkg.partBytes(wbRelsPart), wbRelsDom, nullptr)) {
            QDomElement root = wbRelsDom.documentElement();
            QDomElement ch = root.firstChildElement();
            while (!ch.isNull()) {
                QDomElement next = ch.nextSiblingElement();
                if (evLocalTag(ch) == QLatin1String("Relationship") &&
                    ch.attribute(QStringLiteral("Type")).endsWith(QLatin1String("/calcChain"))) {
                    root.removeChild(ch);
                    dirtyParts.insert(wbRelsPart);
                }
                ch = next;
            }
        }
    }

    QHash<QString, QDomDocument> tableDoms;
    auto collectModifiedMap = [&]() {
        QHash<QString, QByteArray> modifiedParts;
        for (const QString &dp : dirtyParts) {
            if (wsDoms.contains(dp)) {
                modifiedParts.insert(dp, serializeEvDomUtf8(wsDoms[dp].dom));
            } else if (tableDoms.contains(dp)) {
                modifiedParts.insert(dp, serializeEvDomUtf8(tableDoms[dp]));
            } else if (dp == wbPart) {
                modifiedParts.insert(dp, serializeEvDomUtf8(wbDom));
            } else if (dp == QLatin1String("[Content_Types].xml")) {
                modifiedParts.insert(dp, serializeEvDomUtf8(ctDom));
            } else if (dp == wbRelsPart) {
                modifiedParts.insert(dp, serializeEvDomUtf8(wbRelsDom));
            }
        }
        return modifiedParts;
    };

    QSet<QString> allowedParts = dirtyParts;
    allowedParts.unite(removedParts);

    // Stage once in memory/temp to reload AiExcelWorkbookModel & run post-edit recalculation
    QTemporaryDir stageDir;
    if (!stageDir.isValid()) {
        resOut.error = QStringLiteral("Не удалось создать временный каталог для пересчёта.");
        return false;
    }
    const QString stagePath = stageDir.filePath(QStringLiteral("stage.xlsx"));
    AiOoxmlDraftCommitReport stageRep;
    if (!pkg.commitDraftToFile(stagePath, collectModifiedMap(), allowedParts, removedParts, true, true, stageRep)) {
        resOut.error = stageRep.error.isEmpty() ? QStringLiteral("Ошибка промежуточной сборки XLSX.") : stageRep.error;
        return false;
    }

    AiExcelWorkbookModel afterModel;
    if (!AiExcelWorkbookModel::loadFromFile(stagePath, afterModel, &err)) {
        resOut.error = err;
        return false;
    }

    // Excel offers to "repair" a workbook whose table header cells differ from the stored column names.
    for (const AiExcelTable &t : afterModel.tables) {
        const AiExcelSheetSnapshot *sh = afterModel.findSheet(t.sheetName);
        if (!sh || t.headerRows != 1) continue;
        QStringList now;
        bool touched = false;
        for (int i = 0; i < t.columns.size(); ++i) {
            const AiExcelCellSnapshot *c = afterModel.findCell(t.sheetName, evColToLetters(t.col1 + i) + QString::number(t.row1));
            const QString text = c && c->formula.isEmpty() && !c->isError ? c->cachedValue : QString();
            const AiExcelCellSnapshot *old = beforeModel.findCell(t.sheetName, evColToLetters(t.col1 + i) + QString::number(t.row1));
            touched = touched || !old || !c || old->cachedValue != c->cachedValue || old->formula != c->formula || req.recalculateAll ||
                req.changedAddresses.contains(t.sheetName + QLatin1Char('!') + evColToLetters(t.col1 + i) + QString::number(t.row1));
            now.append(text);
        }
        if (!touched) continue;
        QDomDocument tDom;
        if (!parseEvDomStrict(pkg.partBytes(t.partPath), tDom, &err)) {
            resOut.error = err;
            return false;
        }
        QSet<QString> unique;
        bool renamed = false;
        QDomElement col = evFirstChildByLocal(evFirstChildByLocal(tDom.documentElement(), QStringLiteral("tableColumns")), QStringLiteral("tableColumn"));
        for (int i = 0; i < now.size(); ++i, col = col.nextSiblingElement()) {
            const QString name = now.at(i).simplified();
            if (name.isEmpty() || unique.contains(name.toLower())) {
                resOut.error = QStringLiteral("Заголовок %1 таблицы «%2» должен быть непустым и неповторяющимся текстом.")
                                   .arg(t.sheetName + QLatin1Char('!') + evColToLetters(t.col1 + i) + QString::number(t.row1), t.name);
                return false;
            }
            unique.insert(name.toLower());
            const QString old = t.columns.value(i);
            if (name.compare(old, Qt::CaseInsensitive) == 0) continue;
            for (const AiExcelSheetSnapshot &s : afterModel.sheets) {
                for (const AiExcelCellSnapshot &c : s.cells) {
                    if (!c.formula.contains(QLatin1Char('[') + old + QLatin1Char(']'), Qt::CaseInsensitive) &&
                        !c.formula.contains(QLatin1String("[@") + old + QLatin1Char(']'), Qt::CaseInsensitive)) continue;
                    resOut.error = QStringLiteral("Столбец «%1» таблицы «%2» нельзя переименовать: на него ссылается формула %3!%4.").arg(old, t.name, s.name, c.ref);
                    return false;
                }
            }
            QString stored = now.at(i);
            stored.replace(QLatin1Char('\n'), QStringLiteral("_x000a_")).remove(QLatin1Char('\r'));
            col.setAttribute(QStringLiteral("name"), stored);
            renamed = true;
        }
        if (!renamed) continue;
        tableDoms.insert(t.partPath, tDom);
        dirtyParts.insert(t.partPath);
        allowedParts.insert(t.partPath);
    }

    if (!evaluateWorkbook(afterModel, resOut.afterEval)) {
        resOut.error = resOut.afterEval.error;
        return false;
    }

    // Gather affected formula cells (edited formulas + downstream dependents)
    QSet<QString> affectedAddrs;
    for (const ValidEdit &ve : validEdits) {
        if (ve.op.kind == AiExcelCellEditOp::Kind::SetFormula) {
            affectedAddrs.insert(ve.fullAddr);
        }
        collectReachableDependents(beforeModel.graph, ve.fullAddr, affectedAddrs);
        collectReachableDependents(afterModel.graph, ve.fullAddr, affectedAddrs);
    }
    for (const QString &addr : req.changedAddresses) {
        affectedAddrs.insert(addr);
        collectReachableDependents(afterModel.graph, addr, affectedAddrs);
    }
    QStringList untracked;
    for (auto it = resOut.afterEval.cellsByAddress.constBegin(); it != resOut.afterEval.cellsByAddress.constEnd(); ++it) {
        const auto old = beforeEval.cellsByAddress.constFind(it.key());
        const bool differs = old != beforeEval.cellsByAddress.constEnd() && it->status != QLatin1String("requires_external_recalc") &&
            old->status != QLatin1String("requires_external_recalc") && old->computed.toDisplayString() != it->computed.toDisplayString();
        if (req.recalculateAll || differs) affectedAddrs.insert(it.key());
        if (it->reason == QLatin1String("unknown_reference") && !affectedAddrs.contains(it.key())) untracked.append(it.key());
    }
    if (!untracked.isEmpty() && (!validEdits.isEmpty() || !req.changedAddresses.isEmpty())) {
        std::sort(untracked.begin(), untracked.end());
        resOut.warnings.append(QStringLiteral("Для %1 формул влияние правки не определяется (косвенные ссылки ДВССЫЛ/СМЕЩ и подобные): %2. Их старые значения обновит только пересчёт в Excel.")
                                   .arg(untracked.size()).arg(untracked.mid(0, 10).join(QStringLiteral(", "))));
    }

    // Write computed <v> caches back into worksheet DOMs (or clear stale <v> for requires_external_recalc)
    if (req.updateComputedCaches) {
        QSet<QString> cacheTargets = affectedAddrs;
        for (auto it = resOut.afterEval.cellsByAddress.constBegin();
             it != resOut.afterEval.cellsByAddress.constEnd(); ++it) {
            if (it.value().staleCache) {
                cacheTargets.insert(it.key());
                continue;
            }
            if (req.edits.isEmpty() || it.value().status == QLatin1String("evaluated")) {
                const AiExcelCellSnapshot *cs = afterModel.findCell(it.value().sheetName, it.value().cellRef);
                if (cs && (!cs->hasCachedValue || cs->cachedValue.trimmed().isEmpty())) {
                    cacheTargets.insert(it.key());
                }
            }
        }
        for (const QString &addr : cacheTargets) {
            const auto evalIt = resOut.afterEval.cellsByAddress.constFind(addr);
            if (evalIt == resOut.afterEval.cellsByAddress.constEnd()) continue;
            const AiExcelEvalCellResult &er = evalIt.value();
            const QString partPath = sheetToPart.value(er.sheetName);
            if (partPath.isEmpty()) continue;

            EditedSheet *sheet = openSheet(partPath);
            if (!sheet) {
                resOut.error = err;
                return false;
            }
            int r = 0, c = 0;
            if (!parseEvCellCoord(er.cellRef, r, c)) continue;
            QDomDocument &wsDom = sheet->dom;
            QDomElement cEl = sheet->cell(r, c);
            setWorksheetCellCache(wsDom, cEl, er);
            dirtyParts.insert(partPath);
        }
        allowedParts = dirtyParts;
        allowedParts.unite(removedParts);

        // Re-evaluate final stage so resOut.afterEval reflects updated cache (staleCache=false)
        const QString stage2Path = stageDir.filePath(QStringLiteral("stage2.xlsx"));
        if (pkg.commitDraftToFile(stage2Path, collectModifiedMap(), allowedParts, removedParts, true, true, stageRep)) {
            AiExcelWorkbookModel afterModel2;
            if (AiExcelWorkbookModel::loadFromFile(stage2Path, afterModel2, nullptr)) {
                evaluateWorkbook(afterModel2, resOut.afterEval);
            }
        }
    }

    QStringList sortedAffected = affectedAddrs.values();
    std::sort(sortedAffected.begin(), sortedAffected.end());
    for (const QString &addr : sortedAffected) {
        const auto afterIt = resOut.afterEval.cellsByAddress.constFind(addr);
        if (afterIt == resOut.afterEval.cellsByAddress.constEnd()) continue;
        const AiExcelEvalCellResult &afterCell = afterIt.value();

        AiExcelDependentDelta delta;
        delta.address = addr;
        delta.formula = afterCell.formula;
        delta.status = afterCell.status;
        delta.reason = afterCell.reason;

        const auto beforeIt = beforeEval.cellsByAddress.constFind(addr);
        if (beforeIt != beforeEval.cellsByAddress.constEnd() &&
            beforeIt.value().status != QLatin1String("requires_external_recalc")) {
            delta.oldDisplayValue = beforeIt.value().computed.toDisplayString();
        } else {
            const int bang = addr.indexOf(QLatin1Char('!'));
            const AiExcelCellSnapshot *oldC = (bang > 0)
                                                  ? beforeModel.findCell(addr.left(bang), addr.mid(bang + 1))
                                                  : nullptr;
            delta.oldDisplayValue = oldC ? oldC->cachedValue : QString();
        }
        delta.newDisplayValue = afterCell.computed.toDisplayString();
        resOut.dependentChanges.append(delta);

        if (afterCell.status == QLatin1String("requires_external_recalc")) {
            ++resOut.dependentCellsRequiringExternalRecalc;
        } else {
            ++resOut.dependentCellsRecalculated;
        }
    }

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Операция правки Excel отменена пользователем перед записью.");
        return false;
    }

    if (!pkg.commitDraftToFile(req.outputPath,
                               collectModifiedMap(),
                               allowedParts,
                               removedParts,
                               req.allowDropSignatures,
                               req.overwriteDest,
                               resOut.commitReport)) {
        resOut.error = resOut.commitReport.error.isEmpty()
                           ? QStringLiteral("Не удалось записать результат правки Excel.")
                           : resOut.commitReport.error;
        return false;
    }

    resOut.ok = true;
    return true;
}
