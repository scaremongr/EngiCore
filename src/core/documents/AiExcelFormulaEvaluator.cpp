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
    if (!ok || row <= 0 || col <= 0) return false;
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
    val.numberValue = (qAbs(v) < 1e-15) ? 0.0 : v;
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

struct RangeItem
{
    QString sheetName;
    int row = 0;
    int col = 0;
    bool hiddenRow = false;
    AiExcelEvalValue value;
};

struct ExprValue
{
    bool isRange = false;
    AiExcelEvalValue scalar;
    QList<RangeItem> rangeItems;
    int rangeRows = 0;
    int rangeCols = 0;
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

class EvalEngine
{
public:
    EvalEngine(const AiExcelWorkbookModel &model,
               const QHash<QString, AiExcelEvalCellResult> &computedMap)
        : m_model(model), m_computed(computedMap)
    {}

    QString currentSheet;
    bool dependsOnHiddenRows = false;
    QStringList hiddenRowCells;

    /// arrayFormula: the cell stores {=...}; operators then work element by element and the
    /// cell shows the first element.
    AiExcelEvalValue evalFormula(const QString &sheetName, const QString &formulaExpr, bool arrayFormula = false)
    {
        currentSheet = sheetName;
        m_arrayDepth = arrayFormula ? 1 : 0;
        dependsOnHiddenRows = false;
        hiddenRowCells.clear();

        QString tokErr;
        m_tokens = tokenizeFormula(formulaExpr, &tokErr);
        if (m_tokens.isEmpty()) {
            return makeUnknownVal(tokErr.isEmpty() ? QStringLiteral("parse_error") : tokErr);
        }
        m_pos = 0;
        const ExprValue ev = parseComparison();
        if (m_tokens.at(m_pos).kind != Token::End) {
            return makeUnknownVal(QStringLiteral("unexpected_trailing_token:%1").arg(m_tokens.at(m_pos).text));
        }
        if (arrayFormula && ev.isRange && !ev.rangeItems.isEmpty()) return ev.rangeItems.first().value;
        return toScalar(ev);
    }

private:
    const AiExcelWorkbookModel &m_model;
    const QHash<QString, AiExcelEvalCellResult> &m_computed;
    QList<Token> m_tokens;
    int m_pos = 0;
    int m_arrayDepth = 0; // > 0 inside SUMPRODUCT and array formulas
    int m_nameDepth = 0;

    const Token &peek(int offset = 0) const
    {
        const int idx = m_pos + offset;
        if (idx >= 0 && idx < m_tokens.size()) return m_tokens.at(idx);
        return m_tokens.last();
    }

    Token consume()
    {
        const Token t = peek();
        if (m_pos + 1 < m_tokens.size()) ++m_pos;
        return t;
    }

    void recordHiddenHit(const QString &addr)
    {
        dependsOnHiddenRows = true;
        if (hiddenRowCells.size() < 32 && !hiddenRowCells.contains(addr)) {
            hiddenRowCells.append(addr);
        }
    }

    AiExcelEvalValue readCellValue(const AiExcelSheetSnapshot *sh, int row, int col)
    {
        if (!sh) return makeErrVal(QStringLiteral("#REF!"));
        if (sh->hiddenRows.contains(row)) {
            recordHiddenHit(makeAddress(sh->name, row, col));
        }
        const auto it = sh->cells.constFind(evCellKey(row, col));
        if (it == sh->cells.constEnd()) {
            return AiExcelEvalValue{}; // Empty
        }
        const AiExcelCellSnapshot &cs = it.value();
        const QString addr = makeAddress(sh->name, row, col);
        const auto cIt = m_computed.constFind(addr);
        if (cIt != m_computed.constEnd()) {
            if (cIt->status == QLatin1String("requires_external_recalc") ||
                cIt->computed.kind == AiExcelEvalValue::Kind::Unknown) {
                return makeUnknownVal(QStringLiteral("depends_on_unrecalculated_cell:%1").arg(addr));
            }
            return cIt->computed;
        }
        if (cs.valueType == QLatin1String("error") || cs.isError) {
            return makeErrVal(cs.cachedValue.trimmed().isEmpty() ? QStringLiteral("#VALUE!") : cs.cachedValue.trimmed());
        }
        if (cs.valueType == QLatin1String("empty")) {
            return AiExcelEvalValue{};
        }
        if (cs.type == QLatin1String("b")) {
            const QString cv = cs.cachedValue.trimmed().toUpper();
            return makeBoolVal(cv == QLatin1String("1") || cv == QLatin1String("TRUE"));
        }
        if (cs.hasNumeric) {
            return makeNumVal(cs.numericValue);
        }
        if (cs.hasCachedValue) {
            bool numOk = false;
            const double d = cs.cachedValue.trimmed().toDouble(&numOk);
            if (numOk && std::isfinite(d) && cs.type != QLatin1String("s") &&
                cs.type != QLatin1String("inlineStr") && cs.type != QLatin1String("str")) {
                return makeNumVal(d);
            }
            return makeStrVal(cs.cachedValue);
        }
        return AiExcelEvalValue{};
    }

    QList<RangeItem> buildRangeItems(const AiExcelSheetSnapshot *sh, int r1, int c1, int r2, int c2)
    {
        QList<RangeItem> items;
        if (!sh) return items;
        const int rowLo = qMin(r1, r2);
        const int rowHi = qMax(r1, r2);
        const int colLo = qMin(c1, c2);
        const int colHi = qMax(c1, c2);
        const qint64 cellCount = static_cast<qint64>(rowHi - rowLo + 1) * static_cast<qint64>(colHi - colLo + 1);
        if (cellCount > 50000) {
            RangeItem unk;
            unk.sheetName = sh->name;
            unk.value = makeUnknownVal(QStringLiteral("range_too_large"));
            items.append(unk);
            return items;
        }
        for (int r = rowLo; r <= rowHi; ++r) {
            const bool hid = sh->hiddenRows.contains(r);
            for (int c = colLo; c <= colHi; ++c) {
                RangeItem it;
                it.sheetName = sh->name;
                it.row = r;
                it.col = c;
                it.hiddenRow = hid;
                it.value = readCellValue(sh, r, c);
                items.append(it);
            }
        }
        return items;
    }

    ExprValue resolveDefinedNameExpr(const QString &name, const QString &scopeSheet)
    {
        const AiExcelDefinedName *dn = m_model.findDefinedName(name, scopeSheet);
        const QString targetRef = !dn ? QString() : dn->resolvedRef.isEmpty() ? dn->formulaRef : dn->resolvedRef;
        if (m_nameDepth > 16) {
            return ExprValue{false, makeUnknownVal(QStringLiteral("circular_defined_name:%1").arg(name)), {}};
        }
        if (dn && dn->isExternal) {
            return ExprValue{false, makeUnknownVal(QStringLiteral("external_defined_name:%1").arg(name)), {}};
        }
        if (targetRef.isEmpty()) {
            return ExprValue{false, makeErrVal(QStringLiteral("#NAME?")), {}};
        }
        // Parse defined name formulaRef like Sheet!A1:B2 or A1
        EvalEngine subEval(m_model, m_computed);
        subEval.currentSheet = scopeSheet;
        subEval.m_arrayDepth = m_arrayDepth;
        subEval.m_nameDepth = m_nameDepth + 1;
        QString tokErr;
        subEval.m_tokens = tokenizeFormula(targetRef, &tokErr);
        if (subEval.m_tokens.isEmpty()) {
            return ExprValue{false, makeUnknownVal(QStringLiteral("invalid_defined_name_ref:%1").arg(name)), {}};
        }
        subEval.m_pos = 0;
        ExprValue res = subEval.parseComparison();
        if (subEval.dependsOnHiddenRows) {
            dependsOnHiddenRows = true;
            for (const QString &hc : subEval.hiddenRowCells) {
                if (hiddenRowCells.size() < 32 && !hiddenRowCells.contains(hc)) hiddenRowCells.append(hc);
            }
        }
        return res;
    }

    static bool isMulti(const ExprValue &v) { return v.isRange && v.rangeItems.size() > 1; }

    /// Applies fn to every element. One-row, one-column and single values are repeated to the
    /// size of the other arguments; other size differences give #N/A as in Excel.
    template <typename Fn>
    static ExprValue mapElements(const QList<ExprValue> &args, Fn fn)
    {
        int rows = 1, cols = 1;
        auto rowsOf = [](const ExprValue &v) { return v.rangeRows > 0 ? v.rangeRows : int(v.rangeItems.size()); };
        auto colsOf = [](const ExprValue &v) { return v.rangeCols > 0 ? v.rangeCols : 1; };
        for (const ExprValue &a : args) {
            if (!isMulti(a)) continue;
            rows = qMax(rows, rowsOf(a));
            cols = qMax(cols, colsOf(a));
        }
        ExprValue out;
        out.isRange = true;
        out.rangeRows = rows;
        out.rangeCols = cols;
        out.rangeItems.reserve(rows * cols);
        QList<AiExcelEvalValue> one(args.size());
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                bool fits = true;
                RangeItem item;
                for (int k = 0; k < args.size(); ++k) {
                    const ExprValue &a = args.at(k);
                    if (!a.isRange) { one[k] = a.scalar; continue; }
                    if (!isMulti(a)) { one[k] = a.rangeItems.isEmpty() ? AiExcelEvalValue{} : a.rangeItems.first().value; continue; }
                    const int ar = rowsOf(a), ac = colsOf(a);
                    const int rr = ar == 1 ? 0 : r, cc = ac == 1 ? 0 : c;
                    const int idx = rr * ac + cc;
                    if (rr >= ar || cc >= ac || idx >= a.rangeItems.size()) { fits = false; break; }
                    one[k] = a.rangeItems.at(idx).value;
                }
                item.value = fits ? fn(one) : makeErrVal(QStringLiteral("#N/A"));
                out.rangeItems.append(item);
            }
        }
        return out;
    }

    /// Binary and unary operators: element by element in array context, single values otherwise.
    template <typename Fn>
    ExprValue applyOperator(const QList<ExprValue> &args, Fn fn) const
    {
        if (m_arrayDepth > 0) {
            for (const ExprValue &a : args) if (isMulti(a)) return mapElements(args, fn);
        }
        QList<AiExcelEvalValue> one;
        for (const ExprValue &a : args) one.append(toScalar(a));
        return ExprValue{false, fn(one), {}};
    }

    AiExcelEvalValue toScalar(const ExprValue &ev) const
    {
        if (!ev.isRange) return ev.scalar;
        if (ev.rangeItems.size() == 1) return ev.rangeItems.first().value;
        return makeErrVal(QStringLiteral("#VALUE!"));
    }

    bool toNumber(const AiExcelEvalValue &v, double &numOut, AiExcelEvalValue &errOut) const
    {
        switch (v.kind) {
        case AiExcelEvalValue::Kind::Unknown:
            errOut = v;
            return false;
        case AiExcelEvalValue::Kind::Error:
            errOut = v;
            return false;
        case AiExcelEvalValue::Kind::Number:
            numOut = v.numberValue;
            return true;
        case AiExcelEvalValue::Kind::Empty:
            numOut = 0.0;
            return true;
        case AiExcelEvalValue::Kind::Bool:
            numOut = v.boolValue ? 1.0 : 0.0;
            return true;
        case AiExcelEvalValue::Kind::String: {
            bool ok = false;
            const double d = v.stringValue.trimmed().toDouble(&ok);
            if (ok && !v.stringValue.trimmed().isEmpty()) {
                numOut = d;
                return true;
            }
            errOut = makeErrVal(QStringLiteral("#VALUE!"));
            return false;
        }
        }
        errOut = makeErrVal(QStringLiteral("#VALUE!"));
        return false;
    }

    bool toBool(const AiExcelEvalValue &v, bool &boolOut, AiExcelEvalValue &errOut) const
    {
        switch (v.kind) {
        case AiExcelEvalValue::Kind::Unknown:
        case AiExcelEvalValue::Kind::Error:
            errOut = v;
            return false;
        case AiExcelEvalValue::Kind::Bool:
            boolOut = v.boolValue;
            return true;
        case AiExcelEvalValue::Kind::Number:
            boolOut = (qAbs(v.numberValue) > 1e-12);
            return true;
        case AiExcelEvalValue::Kind::Empty:
            boolOut = false;
            return true;
        case AiExcelEvalValue::Kind::String: {
            const QString u = v.stringValue.trimmed().toUpper();
            if (u == QLatin1String("TRUE")) { boolOut = true; return true; }
            if (u == QLatin1String("FALSE")) { boolOut = false; return true; }
            errOut = makeErrVal(QStringLiteral("#VALUE!"));
            return false;
        }
        }
        errOut = makeErrVal(QStringLiteral("#VALUE!"));
        return false;
    }

    AiExcelEvalValue compareValues(const AiExcelEvalValue &a, const AiExcelEvalValue &b, Token::Kind op) const
    {
        if (a.kind == AiExcelEvalValue::Kind::Unknown) return a;
        if (b.kind == AiExcelEvalValue::Kind::Unknown) return b;
        if (a.kind == AiExcelEvalValue::Kind::Error) return a;
        if (b.kind == AiExcelEvalValue::Kind::Error) return b;

        auto cmpBool = [&](int c) {
            switch (op) {
            case Token::Eq: return makeBoolVal(c == 0);
            case Token::Ne: return makeBoolVal(c != 0);
            case Token::Lt: return makeBoolVal(c < 0);
            case Token::Le: return makeBoolVal(c <= 0);
            case Token::Gt: return makeBoolVal(c > 0);
            case Token::Ge: return makeBoolVal(c >= 0);
            default: return makeBoolVal(false);
            }
        };

        // Empty vs Number/String/Bool coercion in Excel comparisons
        const AiExcelEvalValue lhs = (a.kind == AiExcelEvalValue::Kind::Empty && b.kind == AiExcelEvalValue::Kind::Number)
                                         ? makeNumVal(0.0)
                                         : (a.kind == AiExcelEvalValue::Kind::Empty && b.kind == AiExcelEvalValue::Kind::String)
                                               ? makeStrVal(QString())
                                               : a;
        const AiExcelEvalValue rhs = (b.kind == AiExcelEvalValue::Kind::Empty && a.kind == AiExcelEvalValue::Kind::Number)
                                         ? makeNumVal(0.0)
                                         : (b.kind == AiExcelEvalValue::Kind::Empty && a.kind == AiExcelEvalValue::Kind::String)
                                               ? makeStrVal(QString())
                                               : b;

        if (lhs.kind == AiExcelEvalValue::Kind::Empty && rhs.kind == AiExcelEvalValue::Kind::Empty) {
            return cmpBool(0);
        }
        if (lhs.kind == AiExcelEvalValue::Kind::Number && rhs.kind == AiExcelEvalValue::Kind::Number) {
            const double diff = lhs.numberValue - rhs.numberValue;
            if (qAbs(diff) <= 1e-12) return cmpBool(0);
            return cmpBool(diff < 0.0 ? -1 : 1);
        }
        if (lhs.kind == AiExcelEvalValue::Kind::Bool && rhs.kind == AiExcelEvalValue::Kind::Bool) {
            return cmpBool(int(lhs.boolValue) - int(rhs.boolValue));
        }
        const int c = QString::compare(lhs.toDisplayString(), rhs.toDisplayString(), Qt::CaseInsensitive);
        return cmpBool(c < 0 ? -1 : (c > 0 ? 1 : 0));
    }

    ExprValue parseComparison()
    {
        ExprValue left = parseConcat();
        while (peek().kind == Token::Eq || peek().kind == Token::Ne ||
               peek().kind == Token::Lt || peek().kind == Token::Le ||
               peek().kind == Token::Gt || peek().kind == Token::Ge) {
            const Token::Kind op = consume().kind;
            const ExprValue right = parseConcat();
            left = applyOperator({left, right}, [&](const QList<AiExcelEvalValue> &v) { return compareValues(v.at(0), v.at(1), op); });
        }
        return left;
    }

    ExprValue parseConcat()
    {
        ExprValue left = parseAdditive();
        while (peek().kind == Token::Amp) {
            consume();
            const ExprValue right = parseAdditive();
            left = applyOperator({left, right}, [](const QList<AiExcelEvalValue> &v) {
                for (const auto k : {AiExcelEvalValue::Kind::Unknown, AiExcelEvalValue::Kind::Error}) {
                    if (v.at(0).kind == k) return v.at(0);
                    if (v.at(1).kind == k) return v.at(1);
                }
                return makeStrVal(v.at(0).toDisplayString() + v.at(1).toDisplayString());
            });
        }
        return left;
    }

    ExprValue parseAdditive()
    {
        ExprValue left = parseMultiplicative();
        while (peek().kind == Token::Plus || peek().kind == Token::Minus) {
            const Token::Kind op = consume().kind;
            const ExprValue right = parseMultiplicative();
            left = applyOperator({left, right}, [&](const QList<AiExcelEvalValue> &v) {
                double da = 0.0, db = 0.0;
                AiExcelEvalValue err;
                if (!toNumber(v.at(0), da, err) || !toNumber(v.at(1), db, err)) return err;
                return makeNumVal(op == Token::Plus ? (da + db) : (da - db));
            });
        }
        return left;
    }

    ExprValue parseMultiplicative()
    {
        ExprValue left = parsePower();
        while (peek().kind == Token::Star || peek().kind == Token::Slash) {
            const Token::Kind op = consume().kind;
            const ExprValue right = parsePower();
            left = applyOperator({left, right}, [&](const QList<AiExcelEvalValue> &v) {
                double da = 0.0, db = 0.0;
                AiExcelEvalValue err;
                if (!toNumber(v.at(0), da, err) || !toNumber(v.at(1), db, err)) return err;
                if (op == Token::Star) return makeNumVal(da * db);
                return qAbs(db) == 0.0 ? makeErrVal(QStringLiteral("#DIV/0!")) : makeNumVal(da / db);
            });
        }
        return left;
    }

    ExprValue parsePower()
    {
        ExprValue left = parseUnary();
        if (peek().kind == Token::Caret) {
            consume();
            const ExprValue right = parsePower();
            return applyOperator({left, right}, [&](const QList<AiExcelEvalValue> &v) {
                double da = 0.0, db = 0.0;
                AiExcelEvalValue err;
                if (!toNumber(v.at(0), da, err) || !toNumber(v.at(1), db, err)) return err;
                return makeNumVal(std::pow(da, db));
            });
        }
        return left;
    }

    ExprValue parseUnary()
    {
        if (peek().kind == Token::Plus || peek().kind == Token::Minus) {
            const Token::Kind op = consume().kind;
            const ExprValue inner = parseUnary();
            return applyOperator({inner}, [&](const QList<AiExcelEvalValue> &v) {
                double d = 0.0;
                AiExcelEvalValue err;
                if (!toNumber(v.at(0), d, err)) return err;
                return makeNumVal(op == Token::Minus ? -d : d);
            });
        }
        ExprValue val = parsePrimary();
        while (peek().kind == Token::Percent) {
            consume();
            val = applyOperator({val}, [&](const QList<AiExcelEvalValue> &v) {
                double d = 0.0;
                AiExcelEvalValue err;
                if (!toNumber(v.at(0), d, err)) return err;
                return makeNumVal(d / 100.0);
            });
        }
        return val;
    }

    ExprValue parsePrimary()
    {
        const Token &t = peek();
        if (t.kind == Token::End) {
            return ExprValue{false, AiExcelEvalValue{}, {}};
        }
        if (t.kind == Token::Number) {
            consume();
            return ExprValue{false, makeNumVal(t.numVal), {}};
        }
        if (t.kind == Token::String) {
            consume();
            return ExprValue{false, makeStrVal(t.text), {}};
        }
        if (t.kind == Token::Bool) {
            consume();
            return ExprValue{false, makeBoolVal(t.boolVal), {}};
        }
        if (t.kind == Token::Error) {
            consume();
            return ExprValue{false, makeErrVal(t.text), {}};
        }
        if (t.kind == Token::LParen) {
            consume();
            const ExprValue inner = parseComparison();
            if (peek().kind != Token::RParen) {
                return ExprValue{false, makeUnknownVal(QStringLiteral("missing_rparen")), {}};
            }
            consume();
            return inner;
        }
        if (t.kind == Token::Ident) {
            const QString ident = consume().text;
            // Function call: IDENT(...)
            if (peek().kind == Token::LParen) {
                consume();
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
                        // An omitted argument, as in INDEX(A1:C9,,2), is an empty value.
                        const Token::Kind k = peek().kind;
                        const bool omitted = k == Token::Comma || k == Token::Semicolon || k == Token::RParen;
                        args.append(omitted ? ExprValue{} : parseComparison());
                        if (peek().kind == Token::Comma || peek().kind == Token::Semicolon) {
                            consume();
                            continue;
                        }
                        break;
                    }
                }
                if (peek().kind != Token::RParen) {
                    return ExprValue{false, makeUnknownVal(QStringLiteral("missing_func_rparen:%1").arg(ident)), {}};
                }
                consume();
                if (arrayArgs) --m_arrayDepth;
                if (peek().kind == Token::Colon) { // INDEX(...):INDEX(...)
                    return ExprValue{false, makeUnknownVal(QStringLiteral("unsupported_range_operator:%1").arg(fn)), {}};
                }
                return callFunction(fn, args);
            }

            // Sheet!Cell, Sheet!A1:B2, or 3D ref Sheet1:Sheet3!D10 / 'Sheet 1:Sheet 3'!A1:B2
            QString targetSheet = currentSheet;
            QString targetSheetEnd;
            QString refIdent = ident;
            if (peek().kind == Token::Colon && m_pos + 2 < m_tokens.size() &&
                m_tokens.at(m_pos + 1).kind == Token::Ident &&
                m_tokens.at(m_pos + 2).kind == Token::Bang) {
                consume(); // ':'
                targetSheet = normalizeSheetNameToken(ident);
                targetSheetEnd = normalizeSheetNameToken(consume().text);
                consume(); // '!'
                if (peek().kind != Token::Ident) {
                    return ExprValue{false, makeErrVal(QStringLiteral("#REF!")), {}, 0, 0};
                }
                refIdent = consume().text;
            } else if (peek().kind == Token::Bang) {
                consume();
                const QString normSheet = normalizeSheetNameToken(ident);
                const int colonPos = normSheet.indexOf(QLatin1Char(':'));
                if (colonPos > 0 && !m_model.findSheet(normSheet)) {
                    targetSheet = normSheet.left(colonPos).trimmed();
                    targetSheetEnd = normSheet.mid(colonPos + 1).trimmed();
                } else {
                    targetSheet = normSheet;
                }
                if (peek().kind != Token::Ident) {
                    return ExprValue{false, makeErrVal(QStringLiteral("#REF!")), {}, 0, 0};
                }
                refIdent = consume().text;
            }

            if (!targetSheetEnd.isEmpty()) {
                int sIdx1 = -1, sIdx2 = -1;
                for (int si = 0; si < m_model.sheets.size(); ++si) {
                    const QString &sn = m_model.sheets.at(si).name;
                    if (sn.compare(targetSheet, Qt::CaseInsensitive) == 0) sIdx1 = si;
                    if (sn.compare(targetSheetEnd, Qt::CaseInsensitive) == 0) sIdx2 = si;
                }
                if (sIdx1 < 0 || sIdx2 < 0) {
                    return ExprValue{false, makeErrVal(QStringLiteral("#REF!")), {}, 0, 0};
                }
                int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
                if (peek().kind == Token::Colon) {
                    consume();
                    if (peek().kind != Token::Ident) {
                        return ExprValue{false, makeErrVal(QStringLiteral("#REF!")), {}, 0, 0};
                    }
                    const QString endIdent = consume().text;
                    if (!parseEvCellCoord(refIdent, r1, c1) || !parseEvCellCoord(endIdent, r2, c2)) {
                        return ExprValue{false, makeErrVal(QStringLiteral("#REF!")), {}, 0, 0};
                    }
                } else {
                    if (!parseEvCellCoord(refIdent, r1, c1)) {
                        return ExprValue{false, makeErrVal(QStringLiteral("#REF!")), {}, 0, 0};
                    }
                    r2 = r1; c2 = c1;
                }
                ExprValue rv;
                rv.isRange = true;
                for (int si = qMin(sIdx1, sIdx2); si <= qMax(sIdx1, sIdx2); ++si) {
                    const QList<RangeItem> items = buildRangeItems(&m_model.sheets.at(si), r1, c1, r2, c2);
                    rv.rangeItems.append(items);
                }
                rv.rangeRows = qAbs(r2 - r1) + 1;
                rv.rangeCols = qAbs(c2 - c1) + 1;
                return rv;
            }

            const AiExcelSheetSnapshot *sh = m_model.findSheet(targetSheet);
            // Range ref: A1:B2
            if (peek().kind == Token::Colon) {
                consume();
                if (peek().kind != Token::Ident) {
                    return ExprValue{false, makeErrVal(QStringLiteral("#REF!")), {}, 0, 0};
                }
                const QString endIdent = consume().text;
                if (peek().kind == Token::LParen) { // A1:INDEX(...)
                    return ExprValue{false, makeUnknownVal(QStringLiteral("unsupported_range_operator:%1").arg(endIdent)), {}};
                }
                int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
                if (!parseEvCellCoord(refIdent, r1, c1) || !parseEvCellCoord(endIdent, r2, c2)) {
                    return ExprValue{false, makeErrVal(QStringLiteral("#REF!")), {}, 0, 0};
                }
                if (!sh) return ExprValue{false, makeErrVal(QStringLiteral("#REF!")), {}, 0, 0};
                ExprValue rv;
                rv.isRange = true;
                rv.rangeItems = buildRangeItems(sh, r1, c1, r2, c2);
                rv.rangeRows = qAbs(r2 - r1) + 1;
                rv.rangeCols = qAbs(c2 - c1) + 1;
                return rv;
            }

            int r = 0, c = 0;
            if (parseEvCellCoord(refIdent, r, c)) {
                return ExprValue{false, readCellValue(sh, r, c), {}, 0, 0};
            }

            // Otherwise defined name
            return resolveDefinedNameExpr(refIdent, targetSheet);
        }
        return ExprValue{false, makeUnknownVal(QStringLiteral("unexpected_token:%1").arg(t.text)), {}};
    }

    bool collectAggregateItems(const QList<ExprValue> &args,
                               int startIdx,
                               bool excludeHidden,
                               QList<RangeItem> &outItems,
                               AiExcelEvalValue &errOut) const
    {
        outItems.clear();
        for (int i = startIdx; i < args.size(); ++i) {
            const ExprValue &a = args.at(i);
            if (a.isRange) {
                for (const RangeItem &it : a.rangeItems) {
                    if (it.value.kind == AiExcelEvalValue::Kind::Unknown) {
                        errOut = it.value;
                        return false;
                    }
                    if (it.value.kind == AiExcelEvalValue::Kind::Error) {
                        errOut = it.value;
                        return false;
                    }
                    if (excludeHidden && it.hiddenRow) continue;
                    outItems.append(it);
                }
            } else {
                if (a.scalar.kind == AiExcelEvalValue::Kind::Unknown ||
                    a.scalar.kind == AiExcelEvalValue::Kind::Error) {
                    errOut = a.scalar;
                    return false;
                }
                RangeItem item;
                item.value = a.scalar;
                outItems.append(item);
            }
        }
        return true;
    }

    AiExcelEvalValue evalAggregate(int funcCode, const QList<ExprValue> &args, int startIdx, bool excludeHidden) const
    {
        QList<RangeItem> items;
        AiExcelEvalValue err;
        if (!collectAggregateItems(args, startIdx, excludeHidden, items, err)) return err;

        // Codes: 1=AVERAGE, 2=COUNT, 3=COUNTA, 4=MAX, 5=MIN, 6=PRODUCT, 9=SUM
        if (funcCode == 3) {
            int cnt = 0;
            for (const RangeItem &it : items) {
                if (it.value.kind != AiExcelEvalValue::Kind::Empty) ++cnt;
            }
            return makeNumVal(static_cast<double>(cnt));
        }

        double sum = 0.0;
        double prod = 1.0;
        double minVal = 0.0;
        double maxVal = 0.0;
        int numCnt = 0;

        for (const RangeItem &it : items) {
            const AiExcelEvalValue &v = it.value;
            // Inside ranges, non-numbers (Empty, String, Bool) are ignored for SUM/AVERAGE/MIN/MAX/COUNT/PRODUCT
            if (v.kind == AiExcelEvalValue::Kind::Number) {
                const double x = v.numberValue;
                sum += x;
                prod *= x;
                minVal = (numCnt == 0) ? x : qMin(minVal, x);
                maxVal = (numCnt == 0) ? x : qMax(maxVal, x);
                ++numCnt;
            }
        }

        switch (funcCode) {
        case 9: return makeNumVal(sum);
        case 1: return (numCnt == 0) ? makeErrVal(QStringLiteral("#DIV/0!")) : makeNumVal(sum / static_cast<double>(numCnt));
        case 2: return makeNumVal(static_cast<double>(numCnt));
        case 4: return makeNumVal(numCnt == 0 ? 0.0 : maxVal);
        case 5: return makeNumVal(numCnt == 0 ? 0.0 : minVal);
        case 6: return makeNumVal(numCnt == 0 ? 0.0 : prod);
        default: return makeUnknownVal(QStringLiteral("unsupported_subtotal_code:%1").arg(funcCode));
        }
    }

    enum class CriteriaMatchResult {
        NoMatch = 0,
        Match,
        TooComplex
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

    static bool tryParseFiniteDouble(const QString &s, double &outVal)
    {
        const QString t = s.trimmed();
        if (t.isEmpty()) return false;
        bool ok = false;
        const double d = t.toDouble(&ok);
        if (!ok || !std::isfinite(d)) return false;
        outVal = d;
        return true;
    }

    CriteriaMatchResult matchesCriteria(const AiExcelEvalValue &cellVal, const AiExcelEvalValue &criteria) const
    {
        if (criteria.kind == AiExcelEvalValue::Kind::Empty) {
            if (cellVal.kind == AiExcelEvalValue::Kind::Empty) return CriteriaMatchResult::Match;
            if (cellVal.kind == AiExcelEvalValue::Kind::Number && qAbs(cellVal.numberValue) <= 1e-12) {
                return CriteriaMatchResult::Match;
            }
            return CriteriaMatchResult::NoMatch;
        }
        if (criteria.kind == AiExcelEvalValue::Kind::Number) {
            if (cellVal.kind == AiExcelEvalValue::Kind::Number) {
                return (qAbs(cellVal.numberValue - criteria.numberValue) <= 1e-12)
                           ? CriteriaMatchResult::Match
                           : CriteriaMatchResult::NoMatch;
            }
            if (cellVal.kind == AiExcelEvalValue::Kind::String) {
                double cv = 0.0;
                if (tryParseFiniteDouble(cellVal.stringValue, cv) &&
                    qAbs(cv - criteria.numberValue) <= 1e-12) {
                    return CriteriaMatchResult::Match;
                }
            }
            return CriteriaMatchResult::NoMatch;
        }
        if (criteria.kind == AiExcelEvalValue::Kind::Bool) {
            return (cellVal.kind == AiExcelEvalValue::Kind::Bool &&
                    cellVal.boolValue == criteria.boolValue)
                       ? CriteriaMatchResult::Match
                       : CriteriaMatchResult::NoMatch;
        }

        const QString rawCrit = criteria.toDisplayString();
        Token::Kind cmpOp = Token::Eq;
        QString rhsStr = rawCrit;
        if (rawCrit.startsWith(QLatin1String("<>"))) { cmpOp = Token::Ne; rhsStr = rawCrit.mid(2); }
        else if (rawCrit.startsWith(QLatin1String("<="))) { cmpOp = Token::Le; rhsStr = rawCrit.mid(2); }
        else if (rawCrit.startsWith(QLatin1String(">="))) { cmpOp = Token::Ge; rhsStr = rawCrit.mid(2); }
        else if (rawCrit.startsWith(QLatin1Char('<'))) { cmpOp = Token::Lt; rhsStr = rawCrit.mid(1); }
        else if (rawCrit.startsWith(QLatin1Char('>'))) { cmpOp = Token::Gt; rhsStr = rawCrit.mid(1); }
        else if (rawCrit.startsWith(QLatin1Char('='))) { cmpOp = Token::Eq; rhsStr = rawCrit.mid(1); }

        // Empty criteria ("", "=") matches empty cells and empty strings;
        // "<>" matches all non-empty cells (numbers, text including "", bools, errors).
        if (rhsStr.isEmpty()) {
            if (cmpOp == Token::Eq) {
                const bool isBlank = (cellVal.kind == AiExcelEvalValue::Kind::Empty) ||
                                     (cellVal.kind == AiExcelEvalValue::Kind::String && cellVal.stringValue.isEmpty());
                return isBlank ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
            }
            if (cmpOp == Token::Ne) {
                return (cellVal.kind != AiExcelEvalValue::Kind::Empty)
                           ? CriteriaMatchResult::Match
                           : CriteriaMatchResult::NoMatch;
            }
        }

        // Numeric RHS comparison (e.g. ">20", "<=5.5", "<>20", "20", "=20")
        double rhsNum = 0.0;
        if (tryParseFiniteDouble(rhsStr, rhsNum)) {
            bool cellIsNum = false;
            double cellNum = 0.0;
            if (cellVal.kind == AiExcelEvalValue::Kind::Number) {
                cellIsNum = true;
                cellNum = cellVal.numberValue;
            } else if ((cmpOp == Token::Eq || cmpOp == Token::Ne) &&
                       cellVal.kind == AiExcelEvalValue::Kind::String) {
                cellIsNum = tryParseFiniteDouble(cellVal.stringValue, cellNum);
            }

            if (cmpOp == Token::Eq) {
                return (cellIsNum && qAbs(cellNum - rhsNum) <= 1e-12)
                           ? CriteriaMatchResult::Match
                           : CriteriaMatchResult::NoMatch;
            }
            if (cmpOp == Token::Ne) {
                return (!cellIsNum || qAbs(cellNum - rhsNum) > 1e-12)
                           ? CriteriaMatchResult::Match
                           : CriteriaMatchResult::NoMatch;
            }
            if (!cellIsNum) {
                // In Excel COUNTIF/SUMIF, inequality criteria like ">20" match ONLY numeric cells.
                return CriteriaMatchResult::NoMatch;
            }
            const double diff = cellNum - rhsNum;
            const bool eq = (qAbs(diff) <= 1e-12);
            switch (cmpOp) {
            case Token::Lt: return (!eq && diff < 0.0) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
            case Token::Le: return (eq || diff < 0.0) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
            case Token::Gt: return (!eq && diff > 0.0) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
            case Token::Ge: return (eq || diff > 0.0) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
            default: return CriteriaMatchResult::NoMatch;
            }
        }

        // Boolean literal string criteria ("TRUE" / "FALSE") for = and <>
        if (cmpOp == Token::Eq || cmpOp == Token::Ne) {
            const QString upperRhs = rhsStr.trimmed().toUpper();
            if (upperRhs == QLatin1String("TRUE") || upperRhs == QLatin1String("FALSE")) {
                const bool want = (upperRhs == QLatin1String("TRUE"));
                bool matched = false;
                if (cellVal.kind == AiExcelEvalValue::Kind::Bool) {
                    matched = (cellVal.boolValue == want);
                } else if (cellVal.kind == AiExcelEvalValue::Kind::String) {
                    matched = (cellVal.stringValue.compare(rhsStr, Qt::CaseInsensitive) == 0);
                }
                const bool ok = (cmpOp == Token::Eq) ? matched : !matched;
                return ok ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
            }
        }

        // String / wildcard pattern criteria (*, ?, ~ escape in wildcard mode, case-insensitive)
        bool hasWildcard = false;
        QString unescaped;
        const QVector<WildToken> pattern = parseWildcardPattern(rhsStr, hasWildcard, unescaped);

        if (cmpOp == Token::Eq) {
            // In Excel, wildcards and text criteria match ONLY text cells (not Empty, Number, Bool, or Error).
            if (cellVal.kind != AiExcelEvalValue::Kind::String) {
                return CriteriaMatchResult::NoMatch;
            }
            if (!hasWildcard) {
                return (QString::compare(cellVal.stringValue, unescaped, Qt::CaseInsensitive) == 0)
                           ? CriteriaMatchResult::Match
                           : CriteriaMatchResult::NoMatch;
            }
            return matchWildcardTokens(cellVal.stringValue, pattern);
        }

        if (cmpOp == Token::Ne) {
            if (cellVal.kind != AiExcelEvalValue::Kind::String) {
                return CriteriaMatchResult::Match;
            }
            if (!hasWildcard) {
                return (QString::compare(cellVal.stringValue, unescaped, Qt::CaseInsensitive) != 0)
                           ? CriteriaMatchResult::Match
                           : CriteriaMatchResult::NoMatch;
            }
            const CriteriaMatchResult mr = matchWildcardTokens(cellVal.stringValue, pattern);
            if (mr == CriteriaMatchResult::TooComplex) return mr;
            return (mr == CriteriaMatchResult::NoMatch) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
        }

        // Lexical ordering (<, <=, >, >=) against string RHS matches ONLY text cells.
        if (cellVal.kind != AiExcelEvalValue::Kind::String) {
            return CriteriaMatchResult::NoMatch;
        }
        const int c = QString::compare(cellVal.stringValue, unescaped, Qt::CaseInsensitive);
        switch (cmpOp) {
        case Token::Lt: return (c < 0) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
        case Token::Le: return (c <= 0) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
        case Token::Gt: return (c > 0) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
        case Token::Ge: return (c >= 0) ? CriteriaMatchResult::Match : CriteriaMatchResult::NoMatch;
        default: return CriteriaMatchResult::NoMatch;
        }
    }

    /// Functions that can return a range, and element-by-element calls in array context.
    ExprValue callFunction(const QString &fn, const QList<ExprValue> &args) const
    {
        const auto single = [](const AiExcelEvalValue &v) { return ExprValue{false, v, {}}; };
        if (fn == QLatin1String("INDEX")) return evalIndex(args);
        if (fn == QLatin1String("CHOOSE")) {
            if (args.size() < 2) return single(makeErrVal(QStringLiteral("#VALUE!")));
            double d = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), d, err)) return single(err);
            const int k = int(std::trunc(d));
            if (k < 1 || k >= args.size()) return single(makeErrVal(QStringLiteral("#VALUE!")));
            return args.at(k);
        }
        if (fn == QLatin1String("IF") && args.size() >= 2 && args.size() <= 3 && !isMulti(args.at(0))) {
            bool cond = false;
            AiExcelEvalValue err;
            if (!toBool(toScalar(args.at(0)), cond, err)) return single(err);
            if (cond) return args.at(1);
            return args.size() == 3 ? args.at(2) : single(makeBoolVal(false));
        }
        if (m_arrayDepth > 0) {
            static const QSet<QString> scalarFns = {
                QStringLiteral("ABS"), QStringLiteral("SQRT"), QStringLiteral("INT"), QStringLiteral("TRUNC"), QStringLiteral("SIGN"),
                QStringLiteral("ROUND"), QStringLiteral("ROUNDUP"), QStringLiteral("ROUNDDOWN"), QStringLiteral("MOD"),
                QStringLiteral("POWER"), QStringLiteral("EXP"), QStringLiteral("LN"), QStringLiteral("LOG"), QStringLiteral("LOG10"),
                QStringLiteral("SIN"), QStringLiteral("COS"), QStringLiteral("TAN"), QStringLiteral("ASIN"), QStringLiteral("ACOS"),
                QStringLiteral("ATAN"), QStringLiteral("ATAN2"), QStringLiteral("RADIANS"), QStringLiteral("DEGREES"),
                QStringLiteral("NOT"), QStringLiteral("LEFT"), QStringLiteral("RIGHT"), QStringLiteral("MID"), QStringLiteral("LEN"),
                QStringLiteral("TRIM"), QStringLiteral("UPPER"), QStringLiteral("LOWER"), QStringLiteral("VALUE"), QStringLiteral("TEXT"),
                QStringLiteral("ISNUMBER"), QStringLiteral("ISBLANK"), QStringLiteral("ISERROR"), QStringLiteral("IFERROR"), QStringLiteral("IF")};
            const bool criterion = (fn == QLatin1String("COUNTIF") || fn == QLatin1String("SUMIF")) &&
                                   args.size() >= 2 && isMulti(args.at(1));
            bool any = criterion;
            if (scalarFns.contains(fn)) for (const ExprValue &a : args) any = any || isMulti(a);
            if (any) {
                const QList<ExprValue> varying = criterion ? QList<ExprValue>{args.at(1)} : args;
                return mapElements(varying, [&](const QList<AiExcelEvalValue> &v) {
                    QList<ExprValue> one = args;
                    if (criterion) one[1] = ExprValue{false, v.at(0), {}};
                    else for (int i = 0; i < v.size(); ++i) one[i] = ExprValue{false, v.at(i), {}};
                    return evalFunction(fn, one);
                });
            }
        }
        return single(evalFunction(fn, args));
    }

    /// INDEX over a two-dimensional range; row 0 or column 0 returns the whole column or row.
    ExprValue evalIndex(const QList<ExprValue> &args) const
    {
        const auto fail = [](const char *code) { return ExprValue{false, makeErrVal(QLatin1String(code)), {}}; };
        if (args.size() < 2 || args.size() > 3) return fail("#VALUE!");
        ExprValue arr = args.at(0);
        if (!arr.isRange) {
            if (arr.scalar.kind == AiExcelEvalValue::Kind::Unknown || arr.scalar.kind == AiExcelEvalValue::Kind::Error) return arr;
            RangeItem only; // a reference to one cell
            only.value = arr.scalar;
            arr.isRange = true;
            arr.rangeItems = {only};
            arr.rangeRows = arr.rangeCols = 1;
        }
        const int nRows = arr.rangeRows > 0 ? arr.rangeRows : arr.rangeItems.size();
        const int nCols = arr.rangeCols > 0 ? arr.rangeCols : 1;
        if (arr.rangeItems.size() != nRows * nCols) { // range_too_large placeholder or a 3D reference
            return arr.rangeItems.size() == 1 ? ExprValue{false, arr.rangeItems.first().value, {}} : fail("#REF!");
        }
        double rD = 0.0, cD = 0.0;
        AiExcelEvalValue err;
        if (!toNumber(toScalar(args.at(1)), rD, err)) return ExprValue{false, err, {}};
        if (args.size() == 3 && !toNumber(toScalar(args.at(2)), cD, err)) return ExprValue{false, err, {}};
        int r = int(std::floor(rD + 1e-9)), c = int(std::floor(cD + 1e-9));
        if (args.size() == 2) {
            c = nCols == 1 ? 1 : 0;
            if (nRows == 1) { c = r; r = 1; }
        }
        if (r < 0 || r > nRows || c < 0 || c > nCols) return fail("#REF!");
        const int r1 = r ? r : 1, r2 = r ? r : nRows, c1 = c ? c : 1, c2 = c ? c : nCols;
        ExprValue out;
        out.isRange = true;
        out.rangeRows = r2 - r1 + 1;
        out.rangeCols = c2 - c1 + 1;
        for (int i = r1; i <= r2; ++i) for (int j = c1; j <= c2; ++j) out.rangeItems.append(arr.rangeItems.at((i - 1) * nCols + j - 1));
        return out;
    }

    AiExcelEvalValue evalFunction(const QString &fn, const QList<ExprValue> &args) const
    {
        // Text functions must not turn an error or an uncalculated cell into ordinary text.
        static const QSet<QString> textFns = {
            QStringLiteral("LEFT"), QStringLiteral("RIGHT"), QStringLiteral("MID"), QStringLiteral("LEN"), QStringLiteral("TRIM"),
            QStringLiteral("UPPER"), QStringLiteral("LOWER"), QStringLiteral("VALUE")};
        if (textFns.contains(fn)) {
            for (const ExprValue &a : args) {
                const AiExcelEvalValue v = toScalar(a);
                if (v.kind == AiExcelEvalValue::Kind::Unknown || v.kind == AiExcelEvalValue::Kind::Error) return v;
            }
        }

        if (fn == QLatin1String("SUM")) return evalAggregate(9, args, 0, false);
        if (fn == QLatin1String("AVERAGE")) return evalAggregate(1, args, 0, false);
        if (fn == QLatin1String("COUNT")) return evalAggregate(2, args, 0, false);
        if (fn == QLatin1String("COUNTA")) return evalAggregate(3, args, 0, false);
        if (fn == QLatin1String("MAX")) return evalAggregate(4, args, 0, false);
        if (fn == QLatin1String("MIN")) return evalAggregate(5, args, 0, false);
        if (fn == QLatin1String("PRODUCT")) return evalAggregate(6, args, 0, false);

        if (fn == QLatin1String("SUBTOTAL")) {
            if (args.size() < 2) return makeErrVal(QStringLiteral("#VALUE!"));
            double codeD = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.first()), codeD, err)) return err;
            const int rawCode = qRound(codeD);
            const bool exclHidden = (rawCode >= 101 && rawCode <= 111);
            const int baseCode = exclHidden ? (rawCode - 100) : rawCode;
            if (baseCode < 1 || baseCode > 11 || (baseCode != 1 && baseCode != 2 && baseCode != 3 &&
                                                   baseCode != 4 && baseCode != 5 && baseCode != 6 && baseCode != 9)) {
                return makeUnknownVal(QStringLiteral("unsupported_subtotal_code:%1").arg(rawCode));
            }
            return evalAggregate(baseCode, args, 1, exclHidden);
        }

        if (fn == QLatin1String("SUMPRODUCT")) {
            if (args.isEmpty()) return makeErrVal(QStringLiteral("#VALUE!"));
            int len = -1;
            QList<QList<double>> cols;
            for (const ExprValue &a : args) {
                QList<double> vec;
                if (a.isRange) {
                    for (const RangeItem &it : a.rangeItems) {
                        if (it.value.kind == AiExcelEvalValue::Kind::Unknown ||
                            it.value.kind == AiExcelEvalValue::Kind::Error) return it.value;
                        vec.append(it.value.kind == AiExcelEvalValue::Kind::Number ? it.value.numberValue : 0.0);
                    }
                } else {
                    if (a.scalar.kind == AiExcelEvalValue::Kind::Unknown ||
                        a.scalar.kind == AiExcelEvalValue::Kind::Error) return a.scalar;
                    vec.append(a.scalar.kind == AiExcelEvalValue::Kind::Number ? a.scalar.numberValue : 0.0);
                }
                if (len < 0) len = vec.size();
                else if (vec.size() != len) return makeErrVal(QStringLiteral("#VALUE!"));
                cols.append(vec);
            }
            double total = 0.0;
            for (int k = 0; k < len; ++k) {
                double prod = 1.0;
                for (int c = 0; c < cols.size(); ++c) prod *= cols.at(c).at(k);
                total += prod;
            }
            return makeNumVal(total);
        }

        if (fn == QLatin1String("ROUND") || fn == QLatin1String("ROUNDUP") || fn == QLatin1String("ROUNDDOWN")) {
            if (args.size() != 2) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0, d = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err) || !toNumber(toScalar(args.at(1)), d, err)) return err;
            const int digits = qRound(d);
            const double factor = std::pow(10.0, digits);
            const double scaled = x * factor;
            double r = scaled;
            if (fn == QLatin1String("ROUND")) {
                r = (scaled >= 0.0)
                        ? std::floor(scaled + 0.5 + 1e-12)
                        : std::ceil(scaled - 0.5 - 1e-12);
            } else if (fn == QLatin1String("ROUNDUP")) {
                r = (scaled >= 0.0)
                        ? std::ceil(scaled - 1e-12)
                        : std::floor(scaled + 1e-12);
            } else {
                r = (scaled >= 0.0)
                        ? std::floor(scaled + 1e-12)
                        : std::ceil(scaled - 1e-12);
            }
            return makeNumVal(r / factor);
        }

        if (fn == QLatin1String("ABS") || fn == QLatin1String("INT") || fn == QLatin1String("SQRT")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err)) return err;
            if (fn == QLatin1String("ABS")) return makeNumVal(std::fabs(x));
            if (fn == QLatin1String("INT")) return makeNumVal(std::floor(x));
            if (x < 0.0) return makeErrVal(QStringLiteral("#NUM!"));
            return makeNumVal(std::sqrt(x));
        }

        if (fn == QLatin1String("MOD")) {
            if (args.size() != 2) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0, y = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err) || !toNumber(toScalar(args.at(1)), y, err)) return err;
            if (qAbs(y) == 0.0) return makeErrVal(QStringLiteral("#DIV/0!"));
            return makeNumVal(x - y * std::floor(x / y));
        }

        if (fn == QLatin1String("POWER")) {
            if (args.size() != 2) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0, y = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err) || !toNumber(toScalar(args.at(1)), y, err)) return err;
            return makeNumVal(std::pow(x, y));
        }

        if (fn == QLatin1String("IF")) {
            if (args.size() < 2 || args.size() > 3) return makeErrVal(QStringLiteral("#VALUE!"));
            bool cond = false;
            AiExcelEvalValue err;
            if (!toBool(toScalar(args.at(0)), cond, err)) return err;
            if (cond) return toScalar(args.at(1));
            return args.size() == 3 ? toScalar(args.at(2)) : makeBoolVal(false);
        }

        if (fn == QLatin1String("AND") || fn == QLatin1String("OR")) {
            const bool isAnd = (fn == QLatin1String("AND"));
            QList<RangeItem> items;
            AiExcelEvalValue err;
            if (!collectAggregateItems(args, 0, false, items, err)) return err;
            bool result = isAnd;
            bool anyBool = false;
            for (const RangeItem &it : items) {
                if (it.value.kind == AiExcelEvalValue::Kind::Empty) continue;
                bool b = false;
                if (!toBool(it.value, b, err)) {
                    if (err.kind == AiExcelEvalValue::Kind::Unknown ||
                        err.kind == AiExcelEvalValue::Kind::Error) return err;
                    continue;
                }
                anyBool = true;
                if (isAnd) result = result && b;
                else result = result || b;
            }
            if (!anyBool) return makeErrVal(QStringLiteral("#VALUE!"));
            return makeBoolVal(result);
        }

        if (fn == QLatin1String("NOT")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            bool b = false;
            AiExcelEvalValue err;
            if (!toBool(toScalar(args.at(0)), b, err)) return err;
            return makeBoolVal(!b);
        }

        if (fn == QLatin1String("IFERROR")) {
            if (args.size() != 2) return makeErrVal(QStringLiteral("#VALUE!"));
            const AiExcelEvalValue v = toScalar(args.at(0));
            if (v.kind == AiExcelEvalValue::Kind::Unknown) return v;
            if (v.kind == AiExcelEvalValue::Kind::Error) return toScalar(args.at(1));
            return v;
        }

        if (fn == QLatin1String("ISBLANK")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            const AiExcelEvalValue v = toScalar(args.at(0));
            if (v.kind == AiExcelEvalValue::Kind::Unknown) return v;
            return makeBoolVal(v.kind == AiExcelEvalValue::Kind::Empty);
        }

        if (fn == QLatin1String("ISNUMBER")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            const AiExcelEvalValue v = toScalar(args.at(0));
            if (v.kind == AiExcelEvalValue::Kind::Unknown) return v;
            return makeBoolVal(v.kind == AiExcelEvalValue::Kind::Number);
        }

        if (fn == QLatin1String("ISERROR")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            const AiExcelEvalValue v = toScalar(args.at(0));
            if (v.kind == AiExcelEvalValue::Kind::Unknown) return v;
            return makeBoolVal(v.kind == AiExcelEvalValue::Kind::Error);
        }

        if (fn == QLatin1String("COUNTIF")) {
            if (args.size() != 2 || !args.at(0).isRange) return makeErrVal(QStringLiteral("#VALUE!"));
            const AiExcelEvalValue crit = toScalar(args.at(1));
            if (crit.kind == AiExcelEvalValue::Kind::Unknown ||
                crit.kind == AiExcelEvalValue::Kind::Error) return crit;
            int cnt = 0;
            for (const RangeItem &it : args.at(0).rangeItems) {
                if (it.value.kind == AiExcelEvalValue::Kind::Unknown) return it.value;
                const CriteriaMatchResult mr = matchesCriteria(it.value, crit);
                if (mr == CriteriaMatchResult::TooComplex) {
                    return makeUnknownVal(QStringLiteral("wildcard_too_complex"));
                }
                if (mr == CriteriaMatchResult::Match) ++cnt;
            }
            return makeNumVal(static_cast<double>(cnt));
        }

        if (fn == QLatin1String("SUMIF")) {
            if (args.size() < 2 || args.size() > 3 || !args.at(0).isRange) {
                return makeErrVal(QStringLiteral("#VALUE!"));
            }
            const AiExcelEvalValue crit = toScalar(args.at(1));
            if (crit.kind == AiExcelEvalValue::Kind::Unknown ||
                crit.kind == AiExcelEvalValue::Kind::Error) return crit;
            const QList<RangeItem> &critItems = args.at(0).rangeItems;
            const QList<RangeItem> &sumItems = (args.size() == 3 && args.at(2).isRange)
                                                   ? args.at(2).rangeItems
                                                   : critItems;
            const int lim = qMin(critItems.size(), sumItems.size());
            double total = 0.0;
            for (int k = 0; k < lim; ++k) {
                if (critItems.at(k).value.kind == AiExcelEvalValue::Kind::Unknown) return critItems.at(k).value;
                const CriteriaMatchResult mr = matchesCriteria(critItems.at(k).value, crit);
                if (mr == CriteriaMatchResult::TooComplex) {
                    return makeUnknownVal(QStringLiteral("wildcard_too_complex"));
                }
                if (mr == CriteriaMatchResult::Match) {
                    const AiExcelEvalValue &sv = sumItems.at(k).value;
                    if (sv.kind == AiExcelEvalValue::Kind::Unknown ||
                        sv.kind == AiExcelEvalValue::Kind::Error) return sv;
                    if (sv.kind == AiExcelEvalValue::Kind::Number) total += sv.numberValue;
                }
            }
            return makeNumVal(total);
        }

        if (fn == QLatin1String("AVERAGEIF")) {
            if (args.size() < 2 || args.size() > 3 || !args.at(0).isRange) {
                return makeErrVal(QStringLiteral("#VALUE!"));
            }
            const AiExcelEvalValue crit = toScalar(args.at(1));
            if (crit.kind == AiExcelEvalValue::Kind::Unknown ||
                crit.kind == AiExcelEvalValue::Kind::Error) return crit;
            const QList<RangeItem> &critItems = args.at(0).rangeItems;
            const QList<RangeItem> &avgItems = (args.size() == 3 && args.at(2).isRange)
                                                   ? args.at(2).rangeItems
                                                   : critItems;
            const int lim = qMin(critItems.size(), avgItems.size());
            double total = 0.0;
            int cnt = 0;
            for (int k = 0; k < lim; ++k) {
                if (critItems.at(k).value.kind == AiExcelEvalValue::Kind::Unknown) return critItems.at(k).value;
                const CriteriaMatchResult mr = matchesCriteria(critItems.at(k).value, crit);
                if (mr == CriteriaMatchResult::TooComplex) return makeUnknownVal(QStringLiteral("wildcard_too_complex"));
                if (mr == CriteriaMatchResult::Match) {
                    const AiExcelEvalValue &sv = avgItems.at(k).value;
                    if (sv.kind == AiExcelEvalValue::Kind::Unknown ||
                        sv.kind == AiExcelEvalValue::Kind::Error) return sv;
                    if (sv.kind == AiExcelEvalValue::Kind::Number) { total += sv.numberValue; ++cnt; }
                }
            }
            return cnt > 0 ? makeNumVal(total / cnt) : makeErrVal(QStringLiteral("#DIV/0!"));
        }

        if (fn == QLatin1String("SUMIFS") || fn == QLatin1String("AVERAGEIFS")) {
            if (args.size() < 3 || ((args.size() - 1) % 2) != 0 || !args.at(0).isRange) {
                return makeErrVal(QStringLiteral("#VALUE!"));
            }
            const QList<RangeItem> &valItems = args.at(0).rangeItems;
            const int n = valItems.size();
            const int pairCount = (args.size() - 1) / 2;
            QList<AiExcelEvalValue> crits;
            for (int p = 0; p < pairCount; ++p) {
                if (!args.at(1 + p * 2).isRange || args.at(1 + p * 2).rangeItems.size() != n) {
                    return makeErrVal(QStringLiteral("#VALUE!"));
                }
                const AiExcelEvalValue c = toScalar(args.at(2 + p * 2));
                if (c.kind == AiExcelEvalValue::Kind::Unknown || c.kind == AiExcelEvalValue::Kind::Error) return c;
                crits.append(c);
            }
            double total = 0.0;
            int cnt = 0;
            for (int k = 0; k < n; ++k) {
                bool allOk = true;
                for (int p = 0; p < pairCount; ++p) {
                    const AiExcelEvalValue &cv = args.at(1 + p * 2).rangeItems.at(k).value;
                    if (cv.kind == AiExcelEvalValue::Kind::Unknown) return cv;
                    const CriteriaMatchResult mr = matchesCriteria(cv, crits.at(p));
                    if (mr == CriteriaMatchResult::TooComplex) return makeUnknownVal(QStringLiteral("wildcard_too_complex"));
                    if (mr != CriteriaMatchResult::Match) { allOk = false; break; }
                }
                if (allOk) {
                    const AiExcelEvalValue &sv = valItems.at(k).value;
                    if (sv.kind == AiExcelEvalValue::Kind::Unknown || sv.kind == AiExcelEvalValue::Kind::Error) return sv;
                    if (sv.kind == AiExcelEvalValue::Kind::Number) { total += sv.numberValue; ++cnt; }
                }
            }
            if (fn == QLatin1String("AVERAGEIFS")) {
                return cnt > 0 ? makeNumVal(total / cnt) : makeErrVal(QStringLiteral("#DIV/0!"));
            }
            return makeNumVal(total);
        }

        if (fn == QLatin1String("COUNTIFS")) {
            if (args.size() < 2 || (args.size() % 2) != 0 || !args.at(0).isRange) {
                return makeErrVal(QStringLiteral("#VALUE!"));
            }
            const int n = args.at(0).rangeItems.size();
            const int pairCount = args.size() / 2;
            QList<AiExcelEvalValue> crits;
            for (int p = 0; p < pairCount; ++p) {
                if (!args.at(p * 2).isRange || args.at(p * 2).rangeItems.size() != n) {
                    return makeErrVal(QStringLiteral("#VALUE!"));
                }
                const AiExcelEvalValue c = toScalar(args.at(1 + p * 2));
                if (c.kind == AiExcelEvalValue::Kind::Unknown || c.kind == AiExcelEvalValue::Kind::Error) return c;
                crits.append(c);
            }
            int cnt = 0;
            for (int k = 0; k < n; ++k) {
                bool allOk = true;
                for (int p = 0; p < pairCount; ++p) {
                    const AiExcelEvalValue &cv = args.at(p * 2).rangeItems.at(k).value;
                    if (cv.kind == AiExcelEvalValue::Kind::Unknown) return cv;
                    const CriteriaMatchResult mr = matchesCriteria(cv, crits.at(p));
                    if (mr == CriteriaMatchResult::TooComplex) return makeUnknownVal(QStringLiteral("wildcard_too_complex"));
                    if (mr != CriteriaMatchResult::Match) { allOk = false; break; }
                }
                if (allOk) ++cnt;
            }
            return makeNumVal(static_cast<double>(cnt));
        }

        auto valuesEqualCI = [](const AiExcelEvalValue &a, const AiExcelEvalValue &b) -> bool {
            if (a.kind == AiExcelEvalValue::Kind::Number && b.kind == AiExcelEvalValue::Kind::Number) {
                return qAbs(a.numberValue - b.numberValue) <= 1e-12;
            }
            if (a.kind == AiExcelEvalValue::Kind::Bool && b.kind == AiExcelEvalValue::Kind::Bool) {
                return a.boolValue == b.boolValue;
            }
            return a.toDisplayString().compare(b.toDisplayString(), Qt::CaseInsensitive) == 0;
        };
        auto compareLookupVals = [](const AiExcelEvalValue &a, const AiExcelEvalValue &b, int &cmpOut) -> bool {
            if (a.kind == AiExcelEvalValue::Kind::Number && b.kind == AiExcelEvalValue::Kind::Number) {
                cmpOut = (a.numberValue < b.numberValue) ? -1 : ((a.numberValue > b.numberValue) ? 1 : 0);
                return true;
            }
            if (a.kind == AiExcelEvalValue::Kind::String && b.kind == AiExcelEvalValue::Kind::String) {
                const int c = a.stringValue.compare(b.stringValue, Qt::CaseInsensitive);
                cmpOut = (c < 0) ? -1 : ((c > 0) ? 1 : 0);
                return true;
            }
            return false;
        };

        if (fn == QLatin1String("VLOOKUP") || fn == QLatin1String("HLOOKUP")) {
            if (args.size() < 3 || args.size() > 4 || !args.at(1).isRange) {
                return makeErrVal(QStringLiteral("#VALUE!"));
            }
            const AiExcelEvalValue key = toScalar(args.at(0));
            if (key.kind == AiExcelEvalValue::Kind::Unknown || key.kind == AiExcelEvalValue::Kind::Error) return key;
            double idxD = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(2)), idxD, err)) return err;
            const int idx1 = qRound(idxD);
            bool approxMatch = true;
            if (args.size() == 4 && !toBool(toScalar(args.at(3)), approxMatch, err)) return err;

            const ExprValue &tbl = args.at(1);
            const int nRows = tbl.rangeRows > 0 ? tbl.rangeRows : tbl.rangeItems.size();
            const int nCols = tbl.rangeCols > 0 ? tbl.rangeCols : 1;
            const bool isVert = (fn == QLatin1String("VLOOKUP"));
            if (idx1 < 1 || idx1 > (isVert ? nCols : nRows)) return makeErrVal(QStringLiteral("#REF!"));

            const int count = isVert ? nRows : nCols;
            int foundPos = -1;
            for (int k = 0; k < count; ++k) {
                const int cellIdx = isVert ? (k * nCols) : k;
                if (cellIdx >= tbl.rangeItems.size()) break;
                const AiExcelEvalValue &cand = tbl.rangeItems.at(cellIdx).value;
                if (cand.kind == AiExcelEvalValue::Kind::Unknown) return cand;
                if (!approxMatch) {
                    if (valuesEqualCI(cand, key) ||
                        (key.kind == AiExcelEvalValue::Kind::String && matchesCriteria(cand, key) == CriteriaMatchResult::Match)) {
                        foundPos = k;
                        break;
                    }
                } else {
                    int cmp = 0;
                    if (compareLookupVals(cand, key, cmp) && cmp <= 0) {
                        foundPos = k;
                    } else if (cmp > 0) {
                        break;
                    }
                }
            }
            if (foundPos < 0) return makeErrVal(QStringLiteral("#N/A"));
            const int retIdx = isVert ? (foundPos * nCols + (idx1 - 1)) : ((idx1 - 1) * nCols + foundPos);
            if (retIdx < 0 || retIdx >= tbl.rangeItems.size()) return makeErrVal(QStringLiteral("#REF!"));
            return tbl.rangeItems.at(retIdx).value;
        }

        if (fn == QLatin1String("XLOOKUP")) {
            if (args.size() < 3 || args.size() > 5 || !args.at(1).isRange || !args.at(2).isRange) {
                return makeErrVal(QStringLiteral("#VALUE!"));
            }
            const AiExcelEvalValue key = toScalar(args.at(0));
            if (key.kind == AiExcelEvalValue::Kind::Unknown || key.kind == AiExcelEvalValue::Kind::Error) return key;
            const QList<RangeItem> &lookupArr = args.at(1).rangeItems;
            const QList<RangeItem> &retArr = args.at(2).rangeItems;
            if (lookupArr.size() != retArr.size()) return makeErrVal(QStringLiteral("#VALUE!"));
            int matchMode = 0;
            if (args.size() >= 5) {
                double mm = 0.0;
                AiExcelEvalValue err;
                if (!toNumber(toScalar(args.at(4)), mm, err)) return err;
                matchMode = qRound(mm);
            }
            for (int k = 0; k < lookupArr.size(); ++k) {
                const AiExcelEvalValue &cand = lookupArr.at(k).value;
                if (cand.kind == AiExcelEvalValue::Kind::Unknown) return cand;
                if (matchMode == 0 && valuesEqualCI(cand, key)) return retArr.at(k).value;
                if (matchMode == 2 && matchesCriteria(cand, key) == CriteriaMatchResult::Match) return retArr.at(k).value;
            }
            if (matchMode == -1 || matchMode == 1) {
                int bestIdx = -1;
                AiExcelEvalValue bestVal;
                for (int k = 0; k < lookupArr.size(); ++k) {
                    int cmp = 0;
                    if (!compareLookupVals(lookupArr.at(k).value, key, cmp)) continue;
                    if (cmp == 0) return retArr.at(k).value;
                    if ((matchMode == -1 && cmp < 0) || (matchMode == 1 && cmp > 0)) {
                        if (bestIdx < 0) {
                            bestIdx = k;
                            bestVal = lookupArr.at(k).value;
                        } else {
                            int cmpBest = 0;
                            if (compareLookupVals(lookupArr.at(k).value, bestVal, cmpBest) &&
                                ((matchMode == -1 && cmpBest > 0) || (matchMode == 1 && cmpBest < 0))) {
                                bestIdx = k;
                                bestVal = lookupArr.at(k).value;
                            }
                        }
                    }
                }
                if (bestIdx >= 0) return retArr.at(bestIdx).value;
            }
            return args.size() >= 4 ? toScalar(args.at(3)) : makeErrVal(QStringLiteral("#N/A"));
        }

        if (fn == QLatin1String("MATCH")) {
            if (args.size() < 2 || args.size() > 3 || !args.at(1).isRange) {
                return makeErrVal(QStringLiteral("#VALUE!"));
            }
            const AiExcelEvalValue key = toScalar(args.at(0));
            if (key.kind == AiExcelEvalValue::Kind::Unknown || key.kind == AiExcelEvalValue::Kind::Error) return key;
            int matchType = 1;
            if (args.size() == 3) {
                double mt = 1.0;
                AiExcelEvalValue err;
                if (!toNumber(toScalar(args.at(2)), mt, err)) return err;
                matchType = qRound(mt);
            }
            const QList<RangeItem> &arr = args.at(1).rangeItems;
            if (matchType == 0) {
                for (int k = 0; k < arr.size(); ++k) {
                    const AiExcelEvalValue &cand = arr.at(k).value;
                    if (cand.kind == AiExcelEvalValue::Kind::Unknown) return cand;
                    if (valuesEqualCI(cand, key) ||
                        (key.kind == AiExcelEvalValue::Kind::String && matchesCriteria(cand, key) == CriteriaMatchResult::Match)) {
                        return makeNumVal(static_cast<double>(k + 1));
                    }
                }
                return makeErrVal(QStringLiteral("#N/A"));
            }
            int foundPos = -1;
            for (int k = 0; k < arr.size(); ++k) {
                int cmp = 0;
                if (!compareLookupVals(arr.at(k).value, key, cmp)) continue;
                if (matchType > 0) {
                    if (cmp <= 0) foundPos = k; else break;
                } else {
                    if (cmp >= 0) foundPos = k; else break;
                }
            }
            return foundPos >= 0 ? makeNumVal(static_cast<double>(foundPos + 1)) : makeErrVal(QStringLiteral("#N/A"));
        }

        if (fn == QLatin1String("CEILING") || fn == QLatin1String("CEILING.MATH") ||
            fn == QLatin1String("FLOOR") || fn == QLatin1String("FLOOR.MATH") ||
            fn == QLatin1String("MROUND")) {
            if (args.size() < 1 || args.size() > 2) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0, sig = 1.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err)) return err;
            if (args.size() == 2) {
                if (!toNumber(toScalar(args.at(1)), sig, err)) return err;
            } else if (fn == QLatin1String("MROUND")) {
                return makeErrVal(QStringLiteral("#VALUE!"));
            }
            if (qAbs(sig) <= 1e-15) return (fn == QLatin1String("MROUND")) ? makeNumVal(0.0) : makeErrVal(QStringLiteral("#DIV/0!"));
            if (fn == QLatin1String("MROUND")) {
                if ((x > 0.0 && sig < 0.0) || (x < 0.0 && sig > 0.0)) return makeErrVal(QStringLiteral("#NUM!"));
                return makeNumVal(std::round(x / sig) * sig);
            }
            const bool isCeil = fn.startsWith(QLatin1String("CEILING"));
            const double q = x / sig;
            return makeNumVal((isCeil ? std::ceil(q - 1e-12) : std::floor(q + 1e-12)) * sig);
        }

        if (fn == QLatin1String("PI")) {
            if (!args.isEmpty()) return makeErrVal(QStringLiteral("#VALUE!"));
            return makeNumVal(3.14159265358979323846);
        }

        if (fn == QLatin1String("SIN") || fn == QLatin1String("COS") || fn == QLatin1String("TAN") ||
            fn == QLatin1String("ATAN") || fn == QLatin1String("LN") || fn == QLatin1String("LOG10") ||
            fn == QLatin1String("EXP")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err)) return err;
            if (fn == QLatin1String("SIN")) return makeNumVal(std::sin(x));
            if (fn == QLatin1String("COS")) return makeNumVal(std::cos(x));
            if (fn == QLatin1String("TAN")) return makeNumVal(std::tan(x));
            if (fn == QLatin1String("ATAN")) return makeNumVal(std::atan(x));
            if (fn == QLatin1String("EXP")) return makeNumVal(std::exp(x));
            if (x <= 0.0) return makeErrVal(QStringLiteral("#NUM!"));
            if (fn == QLatin1String("LN")) return makeNumVal(std::log(x));
            return makeNumVal(std::log10(x));
        }

        if (fn == QLatin1String("RADIANS") || fn == QLatin1String("DEGREES") || fn == QLatin1String("ASIN") ||
            fn == QLatin1String("ACOS") || fn == QLatin1String("SIGN")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err)) return err;
            constexpr double kPiVal = 3.14159265358979323846;
            if (fn == QLatin1String("RADIANS")) return makeNumVal(x * kPiVal / 180.0);
            if (fn == QLatin1String("DEGREES")) return makeNumVal(x * 180.0 / kPiVal);
            if (fn == QLatin1String("SIGN")) return makeNumVal(x > 0.0 ? 1.0 : (x < 0.0 ? -1.0 : 0.0));
            if (qAbs(x) > 1.0) return makeErrVal(QStringLiteral("#NUM!"));
            return makeNumVal(fn == QLatin1String("ASIN") ? std::asin(x) : std::acos(x));
        }

        if (fn == QLatin1String("TRUNC")) {
            if (args.isEmpty() || args.size() > 2) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0, d = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err)) return err;
            if (args.size() == 2 && !toNumber(toScalar(args.at(1)), d, err)) return err;
            const double factor = std::pow(10.0, std::trunc(d));
            const double scaled = x * factor;
            return makeNumVal((scaled >= 0.0 ? std::floor(scaled + 1e-12) : std::ceil(scaled - 1e-12)) / factor);
        }

        if (fn == QLatin1String("XOR")) {
            if (args.isEmpty()) return makeErrVal(QStringLiteral("#VALUE!"));
            QList<RangeItem> items;
            AiExcelEvalValue err;
            if (!collectAggregateItems(args, 0, false, items, err)) return err;
            int trues = 0, seen = 0;
            for (const RangeItem &it : items) {
                const bool fromRange = it.row > 0;
                if (it.value.kind == AiExcelEvalValue::Kind::Empty) continue;
                if (fromRange && it.value.kind == AiExcelEvalValue::Kind::String) continue;
                bool b = false;
                if (!toBool(it.value, b, err)) return err;
                ++seen;
                trues += b;
            }
            return seen ? makeBoolVal(trues % 2 == 1) : makeErrVal(QStringLiteral("#VALUE!"));
        }

        if (fn == QLatin1String("IFS")) {
            if (args.size() < 2 || args.size() % 2 != 0) return makeErrVal(QStringLiteral("#VALUE!"));
            for (int i = 0; i + 1 < args.size(); i += 2) {
                bool b = false;
                AiExcelEvalValue err;
                if (!toBool(toScalar(args.at(i)), b, err)) return err;
                if (b) return toScalar(args.at(i + 1));
            }
            return makeErrVal(QStringLiteral("#N/A"));
        }

        if (fn == QLatin1String("SWITCH")) {
            if (args.size() < 3) return makeErrVal(QStringLiteral("#VALUE!"));
            const AiExcelEvalValue key = toScalar(args.at(0));
            if (key.kind == AiExcelEvalValue::Kind::Unknown || key.kind == AiExcelEvalValue::Kind::Error) return key;
            int i = 1;
            for (; i + 1 < args.size(); i += 2) {
                const AiExcelEvalValue cand = toScalar(args.at(i));
                if (cand.kind == AiExcelEvalValue::Kind::Unknown || cand.kind == AiExcelEvalValue::Kind::Error) return cand;
                const bool textVsOther = (cand.kind == AiExcelEvalValue::Kind::String) != (key.kind == AiExcelEvalValue::Kind::String);
                if (!textVsOther && valuesEqualCI(cand, key)) return toScalar(args.at(i + 1));
            }
            return i < args.size() ? toScalar(args.at(i)) : makeErrVal(QStringLiteral("#N/A"));
        }

        if (fn == QLatin1String("VALUE")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            const AiExcelEvalValue v = toScalar(args.at(0));
            if (v.kind == AiExcelEvalValue::Kind::Number) return v;
            if (v.kind == AiExcelEvalValue::Kind::Empty) return makeNumVal(0.0);
            QString t = v.toDisplayString().trimmed();
            static const QRegularExpression plain(QStringLiteral("^[+-]?(?:\\d+(?:\\.\\d*)?|\\.\\d+)(?:[eE][+-]?\\d+)?\\s*%?$"));
            if (v.kind == AiExcelEvalValue::Kind::String && plain.match(t).hasMatch()) {
                const bool percent = t.endsWith(QLatin1Char('%'));
                if (percent) t.chop(1);
                return makeNumVal(t.trimmed().toDouble() / (percent ? 100.0 : 1.0));
            }
            // "12,5", "1 234" and dates depend on the regional settings of the computer.
            static const QRegularExpression maybe(QStringLiteral("^[\\d\\s\\x{00A0}\\x{202F}.,:/+%$€₽'-]*\\d[\\d\\s\\x{00A0}\\x{202F}.,:/+%$€₽'-]*$"));
            if (v.kind == AiExcelEvalValue::Kind::String && maybe.match(t).hasMatch()) {
                return makeUnknownVal(QStringLiteral("locale_dependent_text:%1").arg(t));
            }
            return makeErrVal(QStringLiteral("#VALUE!"));
        }

        if (fn == QLatin1String("LOG")) {
            if (args.size() < 1 || args.size() > 2) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0, base = 10.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err)) return err;
            if (args.size() == 2 && !toNumber(toScalar(args.at(1)), base, err)) return err;
            if (x <= 0.0 || base <= 0.0 || qAbs(base - 1.0) <= 1e-12) return makeErrVal(QStringLiteral("#NUM!"));
            return makeNumVal(std::log(x) / std::log(base));
        }

        if (fn == QLatin1String("ATAN2")) {
            if (args.size() != 2) return makeErrVal(QStringLiteral("#VALUE!"));
            double x = 0.0, y = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(0)), x, err) || !toNumber(toScalar(args.at(1)), y, err)) return err;
            if (qAbs(x) == 0.0 && qAbs(y) == 0.0) return makeErrVal(QStringLiteral("#DIV/0!"));
            return makeNumVal(std::atan2(y, x));
        }

        if (fn == QLatin1String("CONCAT") || fn == QLatin1String("CONCATENATE")) {
            QString out;
            for (const ExprValue &a : args) {
                if (a.isRange) {
                    for (const RangeItem &it : a.rangeItems) {
                        if (it.value.kind == AiExcelEvalValue::Kind::Unknown || it.value.kind == AiExcelEvalValue::Kind::Error) return it.value;
                        out += it.value.toDisplayString();
                    }
                } else {
                    if (a.scalar.kind == AiExcelEvalValue::Kind::Unknown || a.scalar.kind == AiExcelEvalValue::Kind::Error) return a.scalar;
                    out += a.scalar.toDisplayString();
                }
            }
            return makeStrVal(out);
        }

        if (fn == QLatin1String("TEXT")) {
            if (args.size() != 2) return makeErrVal(QStringLiteral("#VALUE!"));
            const AiExcelEvalValue v = toScalar(args.at(0));
            if (v.kind == AiExcelEvalValue::Kind::Unknown || v.kind == AiExcelEvalValue::Kind::Error) return v;
            const QString fmt = toScalar(args.at(1)).toDisplayString();
            if (v.kind == AiExcelEvalValue::Kind::Number) {
                const int dotPos = fmt.indexOf(QLatin1Char('.'));
                if (dotPos >= 0) {
                    int dec = 0;
                    for (int i = dotPos + 1; i < fmt.size(); ++i) {
                        if (fmt.at(i) == QLatin1Char('0') || fmt.at(i) == QLatin1Char('#')) ++dec;
                        else break;
                    }
                    QString s = QString::number(v.numberValue, 'f', dec);
                    if (fmt.contains(QLatin1Char('%'))) {
                        s = QString::number(v.numberValue * 100.0, 'f', dec) + QLatin1Char('%');
                    }
                    return makeStrVal(s);
                }
                if (fmt.contains(QLatin1Char('%'))) {
                    return makeStrVal(QString::number(v.numberValue * 100.0, 'f', 0) + QLatin1Char('%'));
                }
                return makeStrVal(QString::number(v.numberValue, 'f', 0));
            }
            return makeStrVal(v.toDisplayString());
        }

        if (fn == QLatin1String("LEFT") || fn == QLatin1String("RIGHT")) {
            if (args.size() < 1 || args.size() > 2) return makeErrVal(QStringLiteral("#VALUE!"));
            const QString s = toScalar(args.at(0)).toDisplayString();
            int n = 1;
            if (args.size() == 2) {
                double nd = 1.0;
                AiExcelEvalValue err;
                if (!toNumber(toScalar(args.at(1)), nd, err)) return err;
                n = qMax(0, qRound(nd));
            }
            return makeStrVal(fn == QLatin1String("LEFT") ? s.left(n) : s.right(n));
        }

        if (fn == QLatin1String("MID")) {
            if (args.size() != 3) return makeErrVal(QStringLiteral("#VALUE!"));
            const QString s = toScalar(args.at(0)).toDisplayString();
            double startD = 1.0, lenD = 0.0;
            AiExcelEvalValue err;
            if (!toNumber(toScalar(args.at(1)), startD, err) || !toNumber(toScalar(args.at(2)), lenD, err)) return err;
            const int start1 = qRound(startD);
            const int len = qRound(lenD);
            if (start1 < 1 || len < 0) return makeErrVal(QStringLiteral("#VALUE!"));
            return makeStrVal(s.mid(start1 - 1, len));
        }

        if (fn == QLatin1String("LEN")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            return makeNumVal(static_cast<double>(toScalar(args.at(0)).toDisplayString().size()));
        }

        if (fn == QLatin1String("TRIM")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            // Excel removes extra spaces only; line breaks and tabs stay.
            return makeStrVal(toScalar(args.at(0)).toDisplayString().split(QLatin1Char(' '), Qt::SkipEmptyParts).join(QLatin1Char(' ')));
        }

        if (fn == QLatin1String("UPPER")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            return makeStrVal(toScalar(args.at(0)).toDisplayString().toUpper());
        }

        if (fn == QLatin1String("LOWER")) {
            if (args.size() != 1) return makeErrVal(QStringLiteral("#VALUE!"));
            return makeStrVal(toScalar(args.at(0)).toDisplayString().toLower());
        }

        return makeUnknownVal(QStringLiteral("unsupported_function:%1").arg(fn));
    }
};

bool isCacheStaleForCell(const AiExcelCellSnapshot &cs, const AiExcelEvalCellResult &er)
{
    if (!cs.hasCachedValue) return false;
    if (er.status != QLatin1String("evaluated") && er.status != QLatin1String("error")) return false;
    const QString cached = cs.cachedValue.trimmed();
    if (er.computed.kind == AiExcelEvalValue::Kind::Error) {
        return cached != er.computed.errorCode;
    }
    if (er.computed.kind == AiExcelEvalValue::Kind::Number) {
        bool ok = false;
        const double cv = cached.toDouble(&ok);
        if (!ok || cached.isEmpty()) return true;
        return qAbs(cv - er.computed.numberValue) > 1e-9;
    }
    if (er.computed.kind == AiExcelEvalValue::Kind::Bool) {
        const bool cachedB = (cached == QLatin1String("1") ||
                              cached.compare(QStringLiteral("TRUE"), Qt::CaseInsensitive) == 0);
        const bool cachedIsBool = (cached == QLatin1String("0") || cached == QLatin1String("1") ||
                                   cached.compare(QStringLiteral("TRUE"), Qt::CaseInsensitive) == 0 ||
                                   cached.compare(QStringLiteral("FALSE"), Qt::CaseInsensitive) == 0);
        if (!cachedIsBool) return true;
        return cachedB != er.computed.boolValue;
    }
    return cached != er.computed.toDisplayString();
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
    case Kind::Number: return QString::number(numberValue, 'g', 15);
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

    for (const QString &addr : formulaEvalOrder) {
        if (AiToolCancellation::isCancelled()) {
            reportOut.error = QStringLiteral("Локальный пересчёт Excel отменён пользователем.");
            return false;
        }
        const int bang = addr.indexOf(QLatin1Char('!'));
        if (bang <= 0) continue;
        const QString shName = addr.left(bang);
        const QString cellRef = addr.mid(bang + 1);
        const AiExcelCellSnapshot *cs = model.findCell(shName, cellRef);
        if (!cs) continue;
        const QString expr = !cs->expandedFormula.isEmpty() ? cs->expandedFormula : cs->formula;
        if (expr.trimmed().isEmpty()) continue;

        AiExcelEvalCellResult er;
        er.address = addr;
        er.sheetName = shName;
        er.cellRef = cs->ref;
        er.formula = expr;
        er.hadCachedValue = cs->hasCachedValue;
        er.cachedValue = cs->cachedValue;

        if (model.graph.cyclicCells.contains(addr)) {
            er.status = QStringLiteral("requires_external_recalc");
            er.computed = makeUnknownVal(QStringLiteral("circular_reference"));
            er.reason = QStringLiteral("circular_reference");
        } else if (model.graph.externalDependencyCells.contains(addr)) {
            er.status = QStringLiteral("requires_external_recalc");
            er.computed = makeUnknownVal(QStringLiteral("external_reference"));
            er.reason = QStringLiteral("external_reference");
        } else if (model.graph.unknownDependencyCells.contains(addr)) {
            er.status = QStringLiteral("requires_external_recalc");
            er.computed = makeUnknownVal(QStringLiteral("unknown_reference"));
            er.reason = QStringLiteral("unknown_reference");
        } else {
            EvalEngine eng(model, reportOut.cellsByAddress);
            er.computed = eng.evalFormula(shName, cs->resolvedFormula.isEmpty() ? expr : cs->resolvedFormula, cs->isArrayFormula);
            er.dependsOnHiddenRows = eng.dependsOnHiddenRows;
            er.hiddenRowCells = eng.hiddenRowCells;

            if (er.computed.kind == AiExcelEvalValue::Kind::Unknown) {
                er.status = QStringLiteral("requires_external_recalc");
                er.reason = er.computed.unknownReason;
            } else if (er.computed.kind == AiExcelEvalValue::Kind::Error) {
                er.status = QStringLiteral("error");
                er.reason = er.computed.errorCode;
            } else {
                er.status = QStringLiteral("evaluated");
            }
        }

        er.staleCache = isCacheStaleForCell(*cs, er);
        reportOut.cellsByAddress.insert(addr, er);

        if (er.staleCache) reportOut.staleCacheAddresses.append(addr);
        if (er.status == QLatin1String("requires_external_recalc")) reportOut.requiresExternalRecalcAddresses.append(addr);
        if (er.status == QLatin1String("error")) reportOut.errorAddresses.append(addr);
        if (er.dependsOnHiddenRows) reportOut.hiddenRowDependentAddresses.append(addr);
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
    if (req.recalculateAll) {
        for (auto it = resOut.afterEval.cellsByAddress.constBegin(); it != resOut.afterEval.cellsByAddress.constEnd(); ++it) affectedAddrs.insert(it.key());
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
