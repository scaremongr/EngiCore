#include "AiEngineeringSolver.h"

#include "engineering/AiCalcInputReader.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStringList>
#include <QtMath>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

// -----------------------------------------------------------------------------
// SI Dimensional Algebra: [L (m), M (kg), T (s), I (A), Theta (K), N (mol)]
// -----------------------------------------------------------------------------
using DimVec = std::array<int, 6>;
constexpr DimVec kDimNone{0, 0, 0, 0, 0, 0};

struct UnitDef
{
    double factor = 1.0; // multiply value by factor to obtain SI base value
    DimVec dims = kDimNone;
};

QString formatDimSignature(const DimVec &d)
{
    static const char *kNames[6] = {"m", "kg", "s", "A", "K", "mol"};
    QStringList num;
    QStringList den;
    for (int i = 0; i < 6; ++i) {
        if (d[i] > 0) {
            num << (d[i] == 1 ? QString::fromLatin1(kNames[i])
                              : QStringLiteral("%1^%2").arg(QLatin1String(kNames[i])).arg(d[i]));
        } else if (d[i] < 0) {
            int p = -d[i];
            den << (p == 1 ? QString::fromLatin1(kNames[i])
                           : QStringLiteral("%1^%2").arg(QLatin1String(kNames[i])).arg(p));
        }
    }
    if (num.isEmpty() && den.isEmpty()) return QStringLiteral("1");
    QString n = num.isEmpty() ? QStringLiteral("1") : num.join(QLatin1Char('*'));
    if (den.isEmpty()) return n;
    return n + QLatin1Char('/') + (den.size() > 1 ? QLatin1Char('(') + den.join(QLatin1Char('*')) + QLatin1Char(')') : den.first());
}

DimVec addDims(const DimVec &a, const DimVec &b)
{
    DimVec r;
    for (int i = 0; i < 6; ++i) r[i] = a[i] + b[i];
    return r;
}

DimVec subDims(const DimVec &a, const DimVec &b)
{
    DimVec r;
    for (int i = 0; i < 6; ++i) r[i] = a[i] - b[i];
    return r;
}

DimVec scaleDims(const DimVec &a, int k)
{
    DimVec r;
    for (int i = 0; i < 6; ++i) r[i] = a[i] * k;
    return r;
}

const QHash<QString, UnitDef> &atomicUnits()
{
    static const QHash<QString, UnitDef> kUnits = {
        // Length [L]
        {QStringLiteral("m"), {1.0, {1, 0, 0, 0, 0, 0}}},
        {QStringLiteral("mm"), {1e-3, {1, 0, 0, 0, 0, 0}}},
        {QStringLiteral("cm"), {1e-2, {1, 0, 0, 0, 0, 0}}},
        {QStringLiteral("dm"), {1e-1, {1, 0, 0, 0, 0, 0}}},
        {QStringLiteral("km"), {1e3, {1, 0, 0, 0, 0, 0}}},
        {QStringLiteral("um"), {1e-6, {1, 0, 0, 0, 0, 0}}},
        {QStringLiteral("in"), {0.0254, {1, 0, 0, 0, 0, 0}}},
        {QStringLiteral("ft"), {0.3048, {1, 0, 0, 0, 0, 0}}},
        // Area / Volume / Inertia shorthands
        {QStringLiteral("mm2"), {1e-6, {2, 0, 0, 0, 0, 0}}},
        {QStringLiteral("cm2"), {1e-4, {2, 0, 0, 0, 0, 0}}},
        {QStringLiteral("m2"), {1.0, {2, 0, 0, 0, 0, 0}}},
        {QStringLiteral("mm3"), {1e-9, {3, 0, 0, 0, 0, 0}}},
        {QStringLiteral("cm3"), {1e-6, {3, 0, 0, 0, 0, 0}}},
        {QStringLiteral("m3"), {1.0, {3, 0, 0, 0, 0, 0}}},
        {QStringLiteral("mm4"), {1e-12, {4, 0, 0, 0, 0, 0}}},
        {QStringLiteral("cm4"), {1e-8, {4, 0, 0, 0, 0, 0}}},
        {QStringLiteral("m4"), {1.0, {4, 0, 0, 0, 0, 0}}},
        {QStringLiteral("L"), {1e-3, {3, 0, 0, 0, 0, 0}}},
        {QStringLiteral("l"), {1e-3, {3, 0, 0, 0, 0, 0}}},
        {QStringLiteral("mL"), {1e-6, {3, 0, 0, 0, 0, 0}}},
        {QStringLiteral("ml"), {1e-6, {3, 0, 0, 0, 0, 0}}},
        // Mass [M]
        {QStringLiteral("kg"), {1.0, {0, 1, 0, 0, 0, 0}}},
        {QStringLiteral("g"), {1e-3, {0, 1, 0, 0, 0, 0}}},
        {QStringLiteral("mg"), {1e-6, {0, 1, 0, 0, 0, 0}}},
        {QStringLiteral("t"), {1e3, {0, 1, 0, 0, 0, 0}}},
        {QStringLiteral("lb"), {0.45359237, {0, 1, 0, 0, 0, 0}}},
        // Time [T]
        {QStringLiteral("s"), {1.0, {0, 0, 1, 0, 0, 0}}},
        {QStringLiteral("ms"), {1e-3, {0, 0, 1, 0, 0, 0}}},
        {QStringLiteral("min"), {60.0, {0, 0, 1, 0, 0, 0}}},
        {QStringLiteral("h"), {3600.0, {0, 0, 1, 0, 0, 0}}},
        {QStringLiteral("hr"), {3600.0, {0, 0, 1, 0, 0, 0}}},
        // Frequency [T^-1]
        {QStringLiteral("Hz"), {1.0, {0, 0, -1, 0, 0, 0}}},
        {QStringLiteral("kHz"), {1e3, {0, 0, -1, 0, 0, 0}}},
        {QStringLiteral("MHz"), {1e6, {0, 0, -1, 0, 0, 0}}},
        // Force [M L T^-2]
        {QStringLiteral("N"), {1.0, {1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kN"), {1e3, {1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("MN"), {1e6, {1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kgf"), {9.80665, {1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("tf"), {9806.65, {1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("lbf"), {4.4482216152605, {1, 1, -2, 0, 0, 0}}},
        // Pressure / Stress [M L^-1 T^-2]
        {QStringLiteral("Pa"), {1.0, {-1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kPa"), {1e3, {-1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("MPa"), {1e6, {-1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("GPa"), {1e9, {-1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("bar"), {1e5, {-1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("mbar"), {1e2, {-1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("psi"), {6894.757293168, {-1, 1, -2, 0, 0, 0}}},
        // Energy / Work [M L^2 T^-2]
        {QStringLiteral("J"), {1.0, {2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kJ"), {1e3, {2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("MJ"), {1e6, {2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("Wh"), {3600.0, {2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kWh"), {3.6e6, {2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kcal"), {4186.8, {2, 1, -2, 0, 0, 0}}},
        // Power [M L^2 T^-3]
        {QStringLiteral("W"), {1.0, {2, 1, -3, 0, 0, 0}}},
        {QStringLiteral("mW"), {1e-3, {2, 1, -3, 0, 0, 0}}},
        {QStringLiteral("kW"), {1e3, {2, 1, -3, 0, 0, 0}}},
        {QStringLiteral("MW"), {1e6, {2, 1, -3, 0, 0, 0}}},
        {QStringLiteral("VA"), {1.0, {2, 1, -3, 0, 0, 0}}},
        {QStringLiteral("kVA"), {1e3, {2, 1, -3, 0, 0, 0}}},
        // Electrical [I], Voltage [L^2 M T^-3 I^-1], Resistance [L^2 M T^-3 I^-2]
        {QStringLiteral("A"), {1.0, {0, 0, 0, 1, 0, 0}}},
        {QStringLiteral("mA"), {1e-3, {0, 0, 0, 1, 0, 0}}},
        {QStringLiteral("kA"), {1e3, {0, 0, 0, 1, 0, 0}}},
        {QStringLiteral("V"), {1.0, {2, 1, -3, -1, 0, 0}}},
        {QStringLiteral("mV"), {1e-3, {2, 1, -3, -1, 0, 0}}},
        {QStringLiteral("kV"), {1e3, {2, 1, -3, -1, 0, 0}}},
        {QStringLiteral("Ohm"), {1.0, {2, 1, -3, -2, 0, 0}}},
        {QStringLiteral("ohm"), {1.0, {2, 1, -3, -2, 0, 0}}},
        {QStringLiteral("mOhm"), {1e-3, {2, 1, -3, -2, 0, 0}}},
        {QStringLiteral("kOhm"), {1e3, {2, 1, -3, -2, 0, 0}}},
        {QStringLiteral("C"), {1.0, {0, 0, 1, 1, 0, 0}}},
        // Temperature [Theta] (delta scale for dimensional algebra)
        {QStringLiteral("K"), {1.0, {0, 0, 0, 0, 1, 0}}},
        {QStringLiteral("degC"), {1.0, {0, 0, 0, 0, 1, 0}}},
        // Amount [N]
        {QStringLiteral("mol"), {1.0, {0, 0, 0, 0, 0, 1}}},
        // Angle (dimensionless radians)
        {QStringLiteral("rad"), {1.0, kDimNone}},
        {QStringLiteral("deg"), {3.14159265358979323846 / 180.0, kDimNone}},
        {QStringLiteral("pct"), {0.01, kDimNone}},
        // Convenient compound literal aliases for `_unit` suffixes
        {QStringLiteral("N_m"), {1.0, {2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kN_m"), {1e3, {2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("MN_m"), {1e6, {2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("N_mm"), {1e-3, {2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("N_per_m"), {1.0, {0, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kN_per_m"), {1e3, {0, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kN_m2"), {1e3, {-1, 1, -2, 0, 0, 0}}},
        {QStringLiteral("kg_m3"), {1.0, {-3, 1, 0, 0, 0, 0}}},
        {QStringLiteral("kN_m3"), {1e3, {-2, 1, -2, 0, 0, 0}}},
        {QStringLiteral("m_s"), {1.0, {1, 0, -1, 0, 0, 0}}},
        {QStringLiteral("m_s2"), {1.0, {1, 0, -2, 0, 0, 0}}},
        {QStringLiteral("m2_s"), {1.0, {2, 0, -1, 0, 0, 0}}},
        {QStringLiteral("m3_s"), {1.0, {3, 0, -1, 0, 0, 0}}},
        {QStringLiteral("m3_h"), {1.0 / 3600.0, {3, 0, -1, 0, 0, 0}}},
        {QStringLiteral("L_s"), {1e-3, {3, 0, -1, 0, 0, 0}}},
        {QStringLiteral("Pa_s"), {1.0, {-1, 1, -1, 0, 0, 0}}}
    };
    return kUnits;
}

bool parseUnitExpression(const QString &raw, UnitDef *outDef, QString *errOut)
{
    QString s = raw.trimmed();
    s.replace(QChar(0x00B7), QLatin1Char('*')); // middle dot
    s.replace(QChar(0x00D7), QLatin1Char('*')); // multiply sign
    s.replace(QChar(0x00F7), QLatin1Char('/')); // divide sign
    s.replace(QChar(0x00B2), QStringLiteral("^2"));
    s.replace(QChar(0x00B3), QStringLiteral("^3"));
    s.replace(QChar(0x2212), QLatin1Char('-')); // unicode minus
    s.replace(QStringLiteral("Ω"), QStringLiteral("Ohm"));
    s.replace(QStringLiteral("°C"), QStringLiteral("degC"));
    s.replace(QStringLiteral("°"), QStringLiteral("deg"));

    if (s.isEmpty() || s == QLatin1String("1")) {
        if (outDef) *outDef = UnitDef{1.0, kDimNone};
        return true;
    }

    // Fast exact lookup (handles literals like "kN_m", "m3_h", "degC", "MPa")
    const auto &tbl = atomicUnits();
    if (tbl.contains(s)) {
        if (outDef) *outDef = tbl.value(s);
        return true;
    }

    int pos = 0;
    const int n = s.size();
    auto skipWs = [&]() {
        while (pos < n && s[pos].isSpace()) ++pos;
    };

    std::function<bool(UnitDef &)> parseExpr;
    std::function<bool(UnitDef &)> parseFactor = [&](UnitDef &res) -> bool {
        skipWs();
        if (pos >= n) {
            if (errOut) *errOut = QStringLiteral("Неожиданный конец записи единицы измерения '%1'.").arg(raw);
            return false;
        }
        UnitDef base;
        if (s[pos] == QLatin1Char('(')) {
            ++pos;
            if (!parseExpr(base)) return false;
            skipWs();
            if (pos >= n || s[pos] != QLatin1Char(')')) {
                if (errOut) *errOut = QStringLiteral("Не закрыта скобка в единице измерения '%1'.").arg(raw);
                return false;
            }
            ++pos;
        } else if (s[pos].isDigit()) {
            int start = pos;
            while (pos < n && (s[pos].isDigit() || s[pos] == QLatin1Char('.'))) ++pos;
            bool okNum = false;
            const double val = s.mid(start, pos - start).toDouble(&okNum);
            if (!okNum || val <= 0.0) {
                if (errOut) *errOut = QStringLiteral("Некорректный множитель в единице '%1'.").arg(raw);
                return false;
            }
            base = UnitDef{val, kDimNone};
        } else {
            int start = pos;
            while (pos < n && (s[pos].isLetterOrNumber() || s[pos] == QLatin1Char('_'))) ++pos;
            const QString tok = s.mid(start, pos - start);
            if (!tbl.contains(tok)) {
                if (errOut) *errOut = QStringLiteral("Неизвестная единица измерения '%1'.").arg(tok);
                return false;
            }
            base = tbl.value(tok);
        }

        skipWs();
        if (pos < n && s[pos] == QLatin1Char('^')) {
            ++pos;
            skipWs();
            int sign = 1;
            if (pos < n && s[pos] == QLatin1Char('-')) { sign = -1; ++pos; }
            else if (pos < n && s[pos] == QLatin1Char('+')) { ++pos; }
            int start = pos;
            while (pos < n && s[pos].isDigit()) ++pos;
            if (start == pos) {
                if (errOut) *errOut = QStringLiteral("Ожидалась целая степень в единице '%1'.").arg(raw);
                return false;
            }
            const int exp = sign * s.mid(start, pos - start).toInt();
            if (std::abs(exp) > 12) {
                if (errOut) *errOut = QStringLiteral("Слишком большая степень в единице '%1'.").arg(raw);
                return false;
            }
            res.factor = std::pow(base.factor, exp);
            res.dims = scaleDims(base.dims, exp);
        } else {
            res = base;
        }
        return true;
    };

    parseExpr = [&](UnitDef &res) -> bool {
        if (!parseFactor(res)) return false;
        while (true) {
            skipWs();
            if (pos >= n || s[pos] == QLatin1Char(')')) break;
            QChar op = s[pos];
            if (op == QLatin1Char('*') || op == QLatin1Char('/')) {
                ++pos;
                UnitDef rhs;
                if (!parseFactor(rhs)) return false;
                if (op == QLatin1Char('*')) {
                    res.factor *= rhs.factor;
                    res.dims = addDims(res.dims, rhs.dims);
                } else {
                    res.factor /= rhs.factor;
                    res.dims = subDims(res.dims, rhs.dims);
                }
            } else {
                break;
            }
        }
        return true;
    };

    UnitDef parsed;
    if (!parseExpr(parsed)) return false;
    skipWs();
    if (pos != n) {
        if (errOut) *errOut = QStringLiteral("Лишние символы в единице измерения '%1' (позиция %2).").arg(raw).arg(pos + 1);
        return false;
    }
    if (outDef) *outDef = parsed;
    return true;
}

// -----------------------------------------------------------------------------
// Error with 1-based line number
// -----------------------------------------------------------------------------
struct SolverError : public std::runtime_error
{
    int line = 0;
    SolverError(int ln, const QString &msg)
        : std::runtime_error(msg.toUtf8().constData())
        , line(ln)
    {
    }
    QString qMessage() const { return QString::fromUtf8(what()); }
};

struct ReturnSignal {};
struct BreakSignal {};
struct ContinueSignal {};

// -----------------------------------------------------------------------------
// Runtime Values & AST
// -----------------------------------------------------------------------------
struct Expr;
struct Stmt;
struct Env;

struct FunctionObj
{
    QString name;
    QStringList params;
    std::vector<std::shared_ptr<Stmt>> body;
    std::shared_ptr<Expr> exprBody; // non-null for lambdas `fn(x) => expr`
    std::shared_ptr<Env> closure;
};

struct Value
{
    enum class Kind { Null, Number, Bool, String, List, Func };
    Kind kind = Kind::Null;
    double num = 0.0;        // SI value when Kind::Number
    DimVec dims = kDimNone;  // SI exponents
    QString displayUnit;     // optional human display unit (e.g. "kN*m")
    bool hasCustomUnit = false;
    bool boolean = false;
    QString str;
    std::vector<Value> list;
    std::shared_ptr<FunctionObj> func;

    static Value makeNull() { return Value{}; }
    static Value makeNumber(double si, const DimVec &d = kDimNone, const QString &unit = {}, bool custom = false)
    {
        Value v;
        v.kind = Kind::Number;
        v.num = si;
        v.dims = d;
        v.displayUnit = unit;
        v.hasCustomUnit = custom;
        return v;
    }
    static Value makeBool(bool b)
    {
        Value v;
        v.kind = Kind::Bool;
        v.boolean = b;
        return v;
    }
    static Value makeString(const QString &s)
    {
        Value v;
        v.kind = Kind::String;
        v.str = s;
        return v;
    }
    static Value makeList(std::vector<Value> items)
    {
        Value v;
        v.kind = Kind::List;
        v.list = std::move(items);
        return v;
    }
    static Value makeFunc(std::shared_ptr<FunctionObj> fn)
    {
        Value v;
        v.kind = Kind::Func;
        v.func = std::move(fn);
        return v;
    }

    bool isTruthy() const
    {
        switch (kind) {
        case Kind::Null: return false;
        case Kind::Bool: return boolean;
        case Kind::Number: return num != 0.0 && !std::isnan(num);
        case Kind::String: return !str.isEmpty();
        case Kind::List: return !list.empty();
        case Kind::Func: return bool(func);
        }
        return false;
    }

    QString unitLabel() const
    {
        if (kind != Kind::Number) return {};
        if (hasCustomUnit && !displayUnit.isEmpty()) return displayUnit;
        return dims == kDimNone ? QString() : formatDimSignature(dims);
    }

    double displayValue() const
    {
        if (kind != Kind::Number) return 0.0;
        if (hasCustomUnit && !displayUnit.isEmpty()) {
            UnitDef def;
            if (parseUnitExpression(displayUnit, &def, nullptr) && def.factor > 0.0)
                return num / def.factor;
        }
        return num;
    }

    // True when all numbers of the (nested) list share one dimension; *unit is the unit used to print them.
    // A plain zero fits any dimension: it is the usual filler in matrices.
    bool uniformListUnit(QString *unit) const
    {
        const Value *first = nullptr;
        bool uniform = true;
        std::function<void(const Value &)> visit = [&](const Value &v) {
            for (const Value &el : v.list) {
                if (el.kind == Kind::List) { visit(el); continue; }
                if (el.kind != Kind::Number || (el.num == 0.0 && el.dims == kDimNone)) continue;
                if (!first) first = &el;
                else if (el.dims != first->dims) uniform = false;
                else if (el.dims != kDimNone && !first->hasCustomUnit && el.hasCustomUnit) first = &el;
            }
        };
        visit(*this);
        if (uniform) *unit = first && first->dims != kDimNone ? first->unitLabel() : QString();
        return uniform;
    }

    QJsonArray listInUnit(const QString &unit) const
    {
        QJsonArray arr;
        for (const Value &el : list) {
            if (el.kind == Kind::List) arr.append(el.listInUnit(unit));
            else if (el.kind == Kind::Number && el.dims != kDimNone) {
                UnitDef def;
                arr.append(parseUnitExpression(unit, &def, nullptr) && def.dims == el.dims ? el.num / def.factor : el.num);
            } else arr.append(el.toJson(false));
        }
        return arr;
    }

    QJsonValue toJson(bool includeDimMeta = false) const
    {
        switch (kind) {
        case Kind::Null: return QJsonValue::Null;
        case Kind::Bool: return boolean;
        case Kind::String: return str;
        case Kind::Number: {
            if (!std::isfinite(num)) return QJsonValue::Null;
            if (!includeDimMeta) return displayValue();
            QJsonObject obj;
            const double dv = displayValue();
            obj.insert(QStringLiteral("value"), dv);
            obj.insert(QStringLiteral("si_value"), num);
            obj.insert(QStringLiteral("unit"), unitLabel());
            QJsonArray dArr;
            for (int e : dims) dArr.append(e);
            obj.insert(QStringLiteral("dimensions"), dArr);
            return obj;
        }
        case Kind::List: {
            // One unit for the whole list when the dimensions agree; otherwise every element carries its own unit.
            QString unit;
            if (uniformListUnit(&unit)) return listInUnit(unit);
            QJsonArray arr;
            for (const auto &el : list) arr.append(el.toJson(true));
            return arr;
        }
        case Kind::Func:
            return QStringLiteral("<fn %1>").arg(func ? func->name : QStringLiteral("anonymous"));
        }
        return QJsonValue::Null;
    }
};

// -----------------------------------------------------------------------------
// Lexer
// -----------------------------------------------------------------------------
enum class TokKind
{
    Eof, Newline, Semicolon,
    Number, String, Ident,
    Plus, Minus, Star, Slash, Percent, Caret,
    Assign, PlusEq, MinusEq, StarEq, SlashEq,
    Eq, Ne, Lt, Le, Gt, Ge,
    And, Or, Not,
    Arrow, // =>
    LParen, RParen, LBracket, RBracket, LBrace, RBrace,
    Comma, Dot,
    KwLet, KwConst, KwFn, KwIf, KwElse, KwWhile, KwFor, KwIn,
    KwBreak, KwContinue, KwReturn, KwTrue, KwFalse, KwNull
};

struct Token
{
    TokKind kind = TokKind::Eof;
    QString text;
    QString unitSuffix;
    double number = 0.0;
    int line = 1;
};

std::vector<Token> tokenize(const QString &src)
{
    std::vector<Token> toks;
    int i = 0;
    int line = 1;
    const int n = src.size();

    while (i < n) {
        const QChar c = src[i];
        if (c == QLatin1Char('\r')) { ++i; continue; }
        if (c == QLatin1Char('\n')) {
            toks.push_back(Token{TokKind::Newline, QStringLiteral("\n"), {}, 0.0, line});
            ++line;
            ++i;
            continue;
        }
        if (c.isSpace()) { ++i; continue; }
        if (c == QLatin1Char('#') || (c == QLatin1Char('/') && i + 1 < n && src[i + 1] == QLatin1Char('/'))) {
            while (i < n && src[i] != QLatin1Char('\n')) ++i;
            continue;
        }
        if (c == QLatin1Char(';')) { toks.push_back({TokKind::Semicolon, QStringLiteral(";"), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char(',')) { toks.push_back({TokKind::Comma, QStringLiteral(","), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char('.')) { toks.push_back({TokKind::Dot, QStringLiteral("."), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char('(')) { toks.push_back({TokKind::LParen, QStringLiteral("("), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char(')')) { toks.push_back({TokKind::RParen, QStringLiteral(")"), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char('[')) { toks.push_back({TokKind::LBracket, QStringLiteral("["), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char(']')) { toks.push_back({TokKind::RBracket, QStringLiteral("]"), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char('{')) { toks.push_back({TokKind::LBrace, QStringLiteral("{"), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char('}')) { toks.push_back({TokKind::RBrace, QStringLiteral("}"), {}, 0.0, line}); ++i; continue; }

        if (c == QLatin1Char('+') ) {
            if (i + 1 < n && src[i + 1] == QLatin1Char('=')) { toks.push_back({TokKind::PlusEq, QStringLiteral("+="), {}, 0.0, line}); i += 2; }
            else { toks.push_back({TokKind::Plus, QStringLiteral("+"), {}, 0.0, line}); ++i; }
            continue;
        }
        if (c == QLatin1Char('-') || c == QChar(0x2212)) {
            if (i + 1 < n && src[i + 1] == QLatin1Char('=')) { toks.push_back({TokKind::MinusEq, QStringLiteral("-="), {}, 0.0, line}); i += 2; }
            else { toks.push_back({TokKind::Minus, QStringLiteral("-"), {}, 0.0, line}); ++i; }
            continue;
        }
        if (c == QLatin1Char('*') || c == QChar(0x00D7)) {
            if (i + 1 < n && src[i + 1] == QLatin1Char('*')) { toks.push_back({TokKind::Caret, QStringLiteral("**"), {}, 0.0, line}); i += 2; }
            else if (i + 1 < n && src[i + 1] == QLatin1Char('=')) { toks.push_back({TokKind::StarEq, QStringLiteral("*="), {}, 0.0, line}); i += 2; }
            else { toks.push_back({TokKind::Star, QStringLiteral("*"), {}, 0.0, line}); ++i; }
            continue;
        }
        if (c == QLatin1Char('/') || c == QChar(0x00F7)) {
            if (i + 1 < n && src[i + 1] == QLatin1Char('=')) { toks.push_back({TokKind::SlashEq, QStringLiteral("/="), {}, 0.0, line}); i += 2; }
            else { toks.push_back({TokKind::Slash, QStringLiteral("/"), {}, 0.0, line}); ++i; }
            continue;
        }
        if (c == QLatin1Char('%')) { toks.push_back({TokKind::Percent, QStringLiteral("%"), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char('^')) { toks.push_back({TokKind::Caret, QStringLiteral("^"), {}, 0.0, line}); ++i; continue; }
        if (c == QLatin1Char('=')) {
            if (i + 1 < n && src[i + 1] == QLatin1Char('=')) { toks.push_back({TokKind::Eq, QStringLiteral("=="), {}, 0.0, line}); i += 2; }
            else if (i + 1 < n && src[i + 1] == QLatin1Char('>')) { toks.push_back({TokKind::Arrow, QStringLiteral("=>"), {}, 0.0, line}); i += 2; }
            else { toks.push_back({TokKind::Assign, QStringLiteral("="), {}, 0.0, line}); ++i; }
            continue;
        }
        if (c == QLatin1Char('!')) {
            if (i + 1 < n && src[i + 1] == QLatin1Char('=')) { toks.push_back({TokKind::Ne, QStringLiteral("!="), {}, 0.0, line}); i += 2; }
            else { toks.push_back({TokKind::Not, QStringLiteral("!"), {}, 0.0, line}); ++i; }
            continue;
        }
        if (c == QLatin1Char('<')) {
            if (i + 1 < n && src[i + 1] == QLatin1Char('=')) { toks.push_back({TokKind::Le, QStringLiteral("<="), {}, 0.0, line}); i += 2; }
            else { toks.push_back({TokKind::Lt, QStringLiteral("<"), {}, 0.0, line}); ++i; }
            continue;
        }
        if (c == QLatin1Char('>')) {
            if (i + 1 < n && src[i + 1] == QLatin1Char('=')) { toks.push_back({TokKind::Ge, QStringLiteral(">="), {}, 0.0, line}); i += 2; }
            else { toks.push_back({TokKind::Gt, QStringLiteral(">"), {}, 0.0, line}); ++i; }
            continue;
        }
        if (c == QLatin1Char('&') && i + 1 < n && src[i + 1] == QLatin1Char('&')) {
            toks.push_back({TokKind::And, QStringLiteral("&&"), {}, 0.0, line}); i += 2; continue;
        }
        if (c == QLatin1Char('|') && i + 1 < n && src[i + 1] == QLatin1Char('|')) {
            toks.push_back({TokKind::Or, QStringLiteral("||"), {}, 0.0, line}); i += 2; continue;
        }

        // String literal
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            const QChar q = c;
            const int startLine = line;
            ++i;
            QString val;
            while (i < n && src[i] != q) {
                if (src[i] == QLatin1Char('\\') && i + 1 < n) {
                    const QChar esc = src[++i];
                    if (esc == QLatin1Char('n')) val += QLatin1Char('\n');
                    else if (esc == QLatin1Char('t')) val += QLatin1Char('\t');
                    else val += esc;
                } else {
                    if (src[i] == QLatin1Char('\n')) ++line;
                    val += src[i];
                }
                ++i;
            }
            if (i >= n) throw SolverError(startLine, QStringLiteral("Не закрыта строковая константа."));
            ++i;
            toks.push_back({TokKind::String, val, {}, 0.0, startLine});
            continue;
        }

        // Number literal with optional SI unit suffix `_unit` (e.g. `12.5_kN`, `4200_mm`, `1200_m3_h`)
        if (c.isDigit()) {
            int start = i;
            while (i < n && src[i].isDigit()) ++i;
            // Digit grouping: 1_500 is 1500.
            const auto groupFollows = [&]() {
                return i + 3 < n && src[i] == QLatin1Char('_') && src[i + 1].isDigit() && src[i + 2].isDigit()
                       && src[i + 3].isDigit() && (i + 4 >= n || !src[i + 4].isLetterOrNumber());
            };
            if (i - start <= 3) while (groupFollows()) i += 4;
            if (i < n && src[i] == QLatin1Char('.') && i + 1 < n && src[i + 1].isDigit()) {
                ++i;
                while (i < n && src[i].isDigit()) ++i;
            }
            if (i < n && (src[i] == QLatin1Char('e') || src[i] == QLatin1Char('E'))) {
                int saved = i;
                ++i;
                if (i < n && (src[i] == QLatin1Char('+') || src[i] == QLatin1Char('-'))) ++i;
                int expStart = i;
                while (i < n && src[i].isDigit()) ++i;
                if (i == expStart) i = saved;
            }
            bool okNum = false;
            const double num = src.mid(start, i - start).remove(QLatin1Char('_')).toDouble(&okNum);
            if (!okNum) throw SolverError(line, QStringLiteral("Некорректное число '%1'.").arg(src.mid(start, i - start)));
            QString suffix;
            if (i < n && src[i] == QLatin1Char('_')) {
                ++i;
                int uStart = i;
                while (i < n && (src[i].isLetterOrNumber() || src[i] == QLatin1Char('_'))) ++i;
                suffix = src.mid(uStart, i - uStart);
                if (suffix.isEmpty()) throw SolverError(line, QStringLiteral("Пустой суффикс единицы измерения после '_'."));
                if (suffix[0].isDigit())
                    throw SolverError(line, QStringLiteral("После '_' ожидалась единица измерения, а не число: '%1'.").arg(src.mid(start, i - start)));
            }
            toks.push_back({TokKind::Number, {}, suffix, num, line});
            continue;
        }

        // Identifier / keyword
        if (c.isLetter() || c == QLatin1Char('_')) {
            int start = i;
            while (i < n && (src[i].isLetterOrNumber() || src[i] == QLatin1Char('_'))) ++i;
            const QString word = src.mid(start, i - start);
            TokKind k = TokKind::Ident;
            if (word == QLatin1String("let") || word == QLatin1String("var")) k = TokKind::KwLet;
            else if (word == QLatin1String("const")) k = TokKind::KwConst;
            else if (word == QLatin1String("fn") || word == QLatin1String("function")) k = TokKind::KwFn;
            else if (word == QLatin1String("if")) k = TokKind::KwIf;
            else if (word == QLatin1String("else")) k = TokKind::KwElse;
            else if (word == QLatin1String("while")) k = TokKind::KwWhile;
            else if (word == QLatin1String("for")) k = TokKind::KwFor;
            else if (word == QLatin1String("in")) k = TokKind::KwIn;
            else if (word == QLatin1String("break")) k = TokKind::KwBreak;
            else if (word == QLatin1String("continue")) k = TokKind::KwContinue;
            else if (word == QLatin1String("return")) k = TokKind::KwReturn;
            else if (word == QLatin1String("true")) k = TokKind::KwTrue;
            else if (word == QLatin1String("false")) k = TokKind::KwFalse;
            else if (word == QLatin1String("null")) k = TokKind::KwNull;
            else if (word == QLatin1String("and")) k = TokKind::And;
            else if (word == QLatin1String("or")) k = TokKind::Or;
            else if (word == QLatin1String("not")) k = TokKind::Not;
            toks.push_back({k, word, {}, 0.0, line});
            continue;
        }

        throw SolverError(line, QStringLiteral("Неизвестный символ '%1'.").arg(c));
    }

    toks.push_back({TokKind::Eof, {}, {}, 0.0, line});
    return toks;
}

// -----------------------------------------------------------------------------
// AST Nodes
// -----------------------------------------------------------------------------
struct Expr
{
    int line = 1;
    virtual ~Expr() = default;
};

struct LiteralExpr : Expr { Value val; };
struct UnitNumberExpr : Expr { double raw = 0.0; QString unitSuffix; };
struct VarExpr : Expr { QString name; };
struct ListExpr : Expr { std::vector<std::shared_ptr<Expr>> items; };
struct UnaryExpr : Expr { TokKind op; std::shared_ptr<Expr> rhs; };
struct BinaryExpr : Expr { TokKind op; std::shared_ptr<Expr> lhs; std::shared_ptr<Expr> rhs; };
struct CallExpr : Expr { std::shared_ptr<Expr> callee; std::vector<std::shared_ptr<Expr>> args; };
struct IndexExpr : Expr { std::shared_ptr<Expr> target; std::shared_ptr<Expr> index; };
struct MethodCallExpr : Expr { std::shared_ptr<Expr> target; QString method; std::vector<std::shared_ptr<Expr>> args; };
struct LambdaExpr : Expr { QStringList params; std::shared_ptr<Expr> body; };

struct Stmt
{
    int line = 1;
    virtual ~Stmt() = default;
};

struct ExprStmt : Stmt { std::shared_ptr<Expr> expr; };
struct AssignStmt : Stmt
{
    QString name;
    std::shared_ptr<Expr> index1;
    std::shared_ptr<Expr> index2;
    TokKind op = TokKind::Assign;
    std::shared_ptr<Expr> rhs;
    bool isDecl = false;
};
struct IfStmt : Stmt
{
    std::vector<std::pair<std::shared_ptr<Expr>, std::vector<std::shared_ptr<Stmt>>>> branches;
    std::vector<std::shared_ptr<Stmt>> elseBody;
};
struct WhileStmt : Stmt { std::shared_ptr<Expr> cond; std::vector<std::shared_ptr<Stmt>> body; };
struct ForStmt : Stmt
{
    std::shared_ptr<Stmt> init;
    std::shared_ptr<Expr> cond;
    std::shared_ptr<Stmt> step;
    std::vector<std::shared_ptr<Stmt>> body;
};
struct ForInStmt : Stmt { QString varName; std::shared_ptr<Expr> iterable; std::vector<std::shared_ptr<Stmt>> body; };
struct FnDeclStmt : Stmt { QString name; QStringList params; std::vector<std::shared_ptr<Stmt>> body; };
struct ReturnStmt : Stmt { std::shared_ptr<Expr> expr; };
struct BreakStmt : Stmt {};
struct ContinueStmt : Stmt {};

// -----------------------------------------------------------------------------
// Parser
// -----------------------------------------------------------------------------
class Parser
{
public:
    explicit Parser(const std::vector<Token> &t) : mToks(t) {}

    std::vector<std::shared_ptr<Stmt>> parseProgram()
    {
        std::vector<std::shared_ptr<Stmt>> stmts;
        skipSeparators();
        while (!check(TokKind::Eof)) {
            stmts.push_back(parseStmt());
            requireStatementEnd();
            skipSeparators();
        }
        return stmts;
    }

private:
    const std::vector<Token> &mToks;
    size_t mPos = 0;
    int mNesting = 0;
    int mFunctionDepth = 0;
    int mLoopDepth = 0;

    // The parser, the evaluator and the destructors are recursive: these limits keep them inside a 1 MB thread stack.
    static constexpr int kMaxNesting = 100;
    static constexpr int kMaxChain = 2000;

    struct Nested
    {
        int &depth;
        Nested(int &d, int line) : depth(d)
        {
            if (depth >= kMaxNesting)
                throw SolverError(line, QStringLiteral("Слишком глубокая вложенность выражения (больше %1 уровней). Разбейте его на части.").arg(kMaxNesting));
            ++depth;
        }
        ~Nested() { --depth; }
        Nested(const Nested &) = delete;
        Nested &operator=(const Nested &) = delete;
    };

    static void checkChain(int &count, int line)
    {
        if (++count > kMaxChain)
            throw SolverError(line, QStringLiteral("Слишком длинное выражение (больше %1 операций подряд). Соберите значения в массив и используйте sum([...]).").arg(kMaxChain));
    }

    // A statement must end here; otherwise "x F" or "5 mm" would silently lose its second part.
    void requireStatementEnd()
    {
        const TokKind next = peek().kind;
        if (next == TokKind::Newline || next == TokKind::Semicolon || next == TokKind::RBrace || next == TokKind::Eof) return;
        const TokKind last = mPos > 0 ? mToks[mPos - 1].kind : TokKind::Newline;
        if (last == TokKind::RBrace || last == TokKind::Newline) return;
        const Token &t = peek();
        throw SolverError(t.line, QStringLiteral("Лишний фрагмент '%1' после выражения: пропущен оператор, запятая или перевод строки (единицы пишутся как 5_mm).")
                                      .arg(t.kind == TokKind::Number ? QString::number(t.number, 'g', 10) : t.text));
    }

    // An expression continues on the next line when that line starts with a binary operator.
    bool checkBinary(std::initializer_list<TokKind> kinds)
    {
        size_t p = mPos;
        while (p < mToks.size() && mToks[p].kind == TokKind::Newline) ++p;
        if (p >= mToks.size() || std::find(kinds.begin(), kinds.end(), mToks[p].kind) == kinds.end()) return false;
        mPos = p;
        return true;
    }
    Token advanceBinary()
    {
        const Token op = advance();
        skipNewlines();
        return op;
    }

    const Token &peek(size_t off = 0) const
    {
        const size_t idx = std::min(mPos + off, mToks.size() - 1);
        return mToks[idx];
    }
    bool check(TokKind k) const { return peek().kind == k; }
    const Token &advance()
    {
        const Token &t = peek();
        if (mPos + 1 < mToks.size()) ++mPos;
        return t;
    }
    bool match(TokKind k)
    {
        if (check(k)) { advance(); return true; }
        return false;
    }
    const Token &expect(TokKind k, const QString &msg)
    {
        if (!check(k)) throw SolverError(peek().line, msg);
        return advance();
    }
    void skipNewlines()
    {
        while (check(TokKind::Newline)) advance();
    }
    void skipSeparators()
    {
        while (check(TokKind::Newline) || check(TokKind::Semicolon)) advance();
    }

    std::vector<std::shared_ptr<Stmt>> parseBlock()
    {
        expect(TokKind::LBrace, QStringLiteral("Ожидалась '{'."));
        std::vector<std::shared_ptr<Stmt>> body;
        skipSeparators();
        while (!check(TokKind::RBrace) && !check(TokKind::Eof)) {
            body.push_back(parseStmt());
            requireStatementEnd();
            skipSeparators();
        }
        expect(TokKind::RBrace, QStringLiteral("Ожидалась '}'."));
        return body;
    }

    std::vector<std::shared_ptr<Stmt>> parseLoopBody()
    {
        ++mLoopDepth;
        auto body = parseBlock();
        --mLoopDepth;
        return body;
    }

    std::shared_ptr<Stmt> parseStmt()
    {
        skipNewlines();
        const int ln = peek().line;
        const Nested nested(mNesting, ln);

        if ((check(TokKind::KwBreak) || check(TokKind::KwContinue)) && mLoopDepth == 0)
            throw SolverError(ln, QStringLiteral("'%1' вне цикла.").arg(peek().text));
        if (match(TokKind::KwBreak)) { auto s = std::make_shared<BreakStmt>(); s->line = ln; return s; }
        if (match(TokKind::KwContinue)) { auto s = std::make_shared<ContinueStmt>(); s->line = ln; return s; }
        if (match(TokKind::KwReturn)) {
            if (mFunctionDepth == 0)
                throw SolverError(ln, QStringLiteral("'return' вне функции. Результат выводится через output(\"имя\", значение)."));
            auto s = std::make_shared<ReturnStmt>();
            s->line = ln;
            if (!check(TokKind::Newline) && !check(TokKind::Semicolon) && !check(TokKind::RBrace) && !check(TokKind::Eof))
                s->expr = parseExpr();
            return s;
        }
        if (match(TokKind::KwIf)) {
            auto s = std::make_shared<IfStmt>();
            s->line = ln;
            expect(TokKind::LParen, QStringLiteral("Ожидалась '(' после 'if'."));
            auto c = parseExpr();
            expect(TokKind::RParen, QStringLiteral("Ожидалась ')' после условия 'if'."));
            skipNewlines();
            s->branches.emplace_back(c, parseBlock());
            skipNewlines();
            while (match(TokKind::KwElse)) {
                skipNewlines();
                if (match(TokKind::KwIf)) {
                    expect(TokKind::LParen, QStringLiteral("Ожидалась '(' после 'else if'."));
                    auto ec = parseExpr();
                    expect(TokKind::RParen, QStringLiteral("Ожидалась ')' после условия 'else if'."));
                    skipNewlines();
                    s->branches.emplace_back(ec, parseBlock());
                    skipNewlines();
                } else {
                    s->elseBody = parseBlock();
                    break;
                }
            }
            return s;
        }
        if (match(TokKind::KwWhile)) {
            auto s = std::make_shared<WhileStmt>();
            s->line = ln;
            expect(TokKind::LParen, QStringLiteral("Ожидалась '(' после 'while'."));
            s->cond = parseExpr();
            expect(TokKind::RParen, QStringLiteral("Ожидалась ')' после условия 'while'."));
            skipNewlines();
            s->body = parseLoopBody();
            return s;
        }
        if (match(TokKind::KwFor)) {
            expect(TokKind::LParen, QStringLiteral("Ожидалась '(' после 'for'."));
            if (check(TokKind::Ident) && peek(1).kind == TokKind::KwIn) {
                auto s = std::make_shared<ForInStmt>();
                s->line = ln;
                s->varName = advance().text;
                advance(); // in
                s->iterable = parseExpr();
                expect(TokKind::RParen, QStringLiteral("Ожидалась ')' в 'for..in'."));
                skipNewlines();
                s->body = parseLoopBody();
                return s;
            }
            auto s = std::make_shared<ForStmt>();
            s->line = ln;
            if (!check(TokKind::Semicolon)) s->init = parseSimpleAssignOrExpr();
            expect(TokKind::Semicolon, QStringLiteral("Ожидалась ';' в заголовке 'for'."));
            if (!check(TokKind::Semicolon)) s->cond = parseExpr();
            expect(TokKind::Semicolon, QStringLiteral("Ожидалась вторая ';' в заголовке 'for'."));
            if (!check(TokKind::RParen)) s->step = parseSimpleAssignOrExpr();
            expect(TokKind::RParen, QStringLiteral("Ожидалась ')' после заголовка 'for'."));
            skipNewlines();
            s->body = parseLoopBody();
            return s;
        }
        if (check(TokKind::KwFn) && peek(1).kind == TokKind::Ident) {
            advance(); // fn
            auto s = std::make_shared<FnDeclStmt>();
            s->line = ln;
            s->name = advance().text;
            expect(TokKind::LParen, QStringLiteral("Ожидалась '(' после имени функции."));
            if (!check(TokKind::RParen)) {
                do {
                    s->params.append(expect(TokKind::Ident, QStringLiteral("Ожидалось имя параметра функции.")).text);
                } while (match(TokKind::Comma));
            }
            expect(TokKind::RParen, QStringLiteral("Ожидалась ')' после параметров функции."));
            skipNewlines();
            const int outerLoops = mLoopDepth;
            mLoopDepth = 0;
            ++mFunctionDepth;
            s->body = parseBlock();
            --mFunctionDepth;
            mLoopDepth = outerLoops;
            return s;
        }
        return parseSimpleAssignOrExpr();
    }

    static bool isAssignOp(TokKind k)
    {
        return k == TokKind::Assign || k == TokKind::PlusEq || k == TokKind::MinusEq
               || k == TokKind::StarEq || k == TokKind::SlashEq;
    }

    std::shared_ptr<Stmt> parseSimpleAssignOrExpr()
    {
        const int ln = peek().line;
        if (match(TokKind::KwLet) || match(TokKind::KwConst)) {
            auto s = std::make_shared<AssignStmt>();
            s->line = ln;
            s->isDecl = true;
            s->name = expect(TokKind::Ident, QStringLiteral("Ожидалось имя переменной.")).text;
            expect(TokKind::Assign, QStringLiteral("Ожидался '=' при объявлении переменной."));
            s->rhs = parseExpr();
            return s;
        }

        if (check(TokKind::Ident) && isAssignOp(peek(1).kind)) {
            auto s = std::make_shared<AssignStmt>();
            s->line = ln;
            s->name = advance().text;
            s->op = advance().kind;
            s->rhs = parseExpr();
            return s;
        }

        // Indexed assignment: v[i] = rhs  or  A[i][j] = rhs
        if (check(TokKind::Ident) && peek(1).kind == TokKind::LBracket) {
            const size_t save = mPos;
            const QString name = advance().text;
            advance(); // [
            auto idx1 = parseExpr();
            std::shared_ptr<Expr> idx2;
            if (match(TokKind::RBracket)) {
                if (match(TokKind::LBracket)) {
                    idx2 = parseExpr();
                    if (!match(TokKind::RBracket)) {
                        mPos = save;
                        idx1.reset();
                    }
                }
                if (idx1 && isAssignOp(peek().kind)) {
                    auto s = std::make_shared<AssignStmt>();
                    s->line = ln;
                    s->name = name;
                    s->index1 = idx1;
                    s->index2 = idx2;
                    s->op = advance().kind;
                    s->rhs = parseExpr();
                    return s;
                }
            }
            mPos = save;
        }

        auto s = std::make_shared<ExprStmt>();
        s->line = ln;
        s->expr = parseExpr();
        return s;
    }

    std::shared_ptr<Expr> parseExpr() { return parseOr(); }

    std::shared_ptr<Expr> parseOr()
    {
        auto lhs = parseAnd();
        int chain = 0;
        while (checkBinary({TokKind::Or})) {
            const Token op = advanceBinary();
            checkChain(chain, op.line);
            auto e = std::make_shared<BinaryExpr>();
            e->line = op.line; e->op = op.kind; e->lhs = lhs; e->rhs = parseAnd();
            lhs = e;
        }
        return lhs;
    }

    std::shared_ptr<Expr> parseAnd()
    {
        auto lhs = parseEq();
        int chain = 0;
        while (checkBinary({TokKind::And})) {
            const Token op = advanceBinary();
            checkChain(chain, op.line);
            auto e = std::make_shared<BinaryExpr>();
            e->line = op.line; e->op = op.kind; e->lhs = lhs; e->rhs = parseEq();
            lhs = e;
        }
        return lhs;
    }

    std::shared_ptr<Expr> parseEq()
    {
        auto lhs = parseCmp();
        int chain = 0;
        while (checkBinary({TokKind::Eq, TokKind::Ne})) {
            const Token op = advanceBinary();
            checkChain(chain, op.line);
            auto e = std::make_shared<BinaryExpr>();
            e->line = op.line; e->op = op.kind; e->lhs = lhs; e->rhs = parseCmp();
            lhs = e;
        }
        return lhs;
    }

    std::shared_ptr<Expr> parseCmp()
    {
        auto lhs = parseAdd();
        int chain = 0;
        while (checkBinary({TokKind::Lt, TokKind::Le, TokKind::Gt, TokKind::Ge})) {
            const Token op = advanceBinary();
            checkChain(chain, op.line);
            auto e = std::make_shared<BinaryExpr>();
            e->line = op.line; e->op = op.kind; e->lhs = lhs; e->rhs = parseAdd();
            lhs = e;
        }
        return lhs;
    }

    std::shared_ptr<Expr> parseAdd()
    {
        auto lhs = parseMul();
        int chain = 0;
        while (checkBinary({TokKind::Plus, TokKind::Minus})) {
            const Token op = advanceBinary();
            checkChain(chain, op.line);
            auto e = std::make_shared<BinaryExpr>();
            e->line = op.line; e->op = op.kind; e->lhs = lhs; e->rhs = parseMul();
            lhs = e;
        }
        return lhs;
    }

    std::shared_ptr<Expr> parseMul()
    {
        auto lhs = parseUnary();
        int chain = 0;
        while (checkBinary({TokKind::Star, TokKind::Slash, TokKind::Percent})) {
            const Token op = advanceBinary();
            checkChain(chain, op.line);
            auto e = std::make_shared<BinaryExpr>();
            e->line = op.line; e->op = op.kind; e->lhs = lhs; e->rhs = parseUnary();
            lhs = e;
        }
        return lhs;
    }

    std::shared_ptr<Expr> parseUnary()
    {
        const Nested nested(mNesting, peek().line);
        if (check(TokKind::Minus) || check(TokKind::Plus) || check(TokKind::Not)) {
            const Token op = advance();
            auto e = std::make_shared<UnaryExpr>();
            e->line = op.line; e->op = op.kind; e->rhs = parseUnary();
            return e;
        }
        return parsePow();
    }

    std::shared_ptr<Expr> parsePow()
    {
        auto lhs = parsePostfix();
        if (checkBinary({TokKind::Caret})) {
            const Token op = advanceBinary();
            auto e = std::make_shared<BinaryExpr>();
            e->line = op.line; e->op = op.kind; e->lhs = lhs; e->rhs = parseUnary();
            return e;
        }
        return lhs;
    }

    std::shared_ptr<Expr> parsePostfix()
    {
        auto e = parsePrimary();
        int chain = 0;
        while (true) {
            checkChain(chain, peek().line);
            if (check(TokKind::LParen)) {
                const int ln = advance().line;
                auto call = std::make_shared<CallExpr>();
                call->line = ln;
                call->callee = e;
                skipNewlines();
                if (!check(TokKind::RParen)) {
                    do {
                        skipNewlines();
                        call->args.push_back(parseExpr());
                        skipNewlines();
                    } while (match(TokKind::Comma));
                }
                expect(TokKind::RParen, QStringLiteral("Ожидалась ')' в вызове функции."));
                e = call;
            } else if (check(TokKind::LBracket)) {
                const int ln = advance().line;
                auto idx = std::make_shared<IndexExpr>();
                idx->line = ln;
                idx->target = e;
                idx->index = parseExpr();
                expect(TokKind::RBracket, QStringLiteral("Ожидалась ']'."));
                e = idx;
            } else if (check(TokKind::Dot)) {
                const int ln = advance().line;
                const QString method = expect(TokKind::Ident, QStringLiteral("Ожидалось имя метода после '.'.")).text;
                expect(TokKind::LParen, QStringLiteral("Ожидалась '(' после метода '.%1'.").arg(method));
                auto mc = std::make_shared<MethodCallExpr>();
                mc->line = ln;
                mc->target = e;
                mc->method = method;
                if (!check(TokKind::RParen)) {
                    do {
                        mc->args.push_back(parseExpr());
                    } while (match(TokKind::Comma));
                }
                expect(TokKind::RParen, QStringLiteral("Ожидалась ')' в вызове метода."));
                e = mc;
            } else {
                break;
            }
        }
        return e;
    }

    std::shared_ptr<Expr> parsePrimary()
    {
        const Token &t = peek();
        if (t.kind == TokKind::Number) {
            advance();
            if (!t.unitSuffix.isEmpty()) {
                auto u = std::make_shared<UnitNumberExpr>();
                u->line = t.line;
                u->raw = t.number;
                u->unitSuffix = t.unitSuffix;
                return u;
            }
            auto l = std::make_shared<LiteralExpr>();
            l->line = t.line;
            l->val = Value::makeNumber(t.number);
            return l;
        }
        if (t.kind == TokKind::String) {
            advance();
            auto l = std::make_shared<LiteralExpr>();
            l->line = t.line;
            l->val = Value::makeString(t.text);
            return l;
        }
        if (t.kind == TokKind::KwTrue || t.kind == TokKind::KwFalse) {
            advance();
            auto l = std::make_shared<LiteralExpr>();
            l->line = t.line;
            l->val = Value::makeBool(t.kind == TokKind::KwTrue);
            return l;
        }
        if (t.kind == TokKind::KwNull) {
            advance();
            auto l = std::make_shared<LiteralExpr>();
            l->line = t.line;
            l->val = Value::makeNull();
            return l;
        }
        if (t.kind == TokKind::KwFn) {
            const int ln = advance().line;
            expect(TokKind::LParen, QStringLiteral("Ожидалась '(' в лямбда-выражении fn(...) => ..."));
            QStringList params;
            if (!check(TokKind::RParen)) {
                do {
                    params.append(expect(TokKind::Ident, QStringLiteral("Ожидалось имя параметра лямбды.")).text);
                } while (match(TokKind::Comma));
            }
            expect(TokKind::RParen, QStringLiteral("Ожидалась ')' в лямбда-выражении."));
            expect(TokKind::Arrow, QStringLiteral("Ожидалось '=>' в лямбда-выражении."));
            auto lam = std::make_shared<LambdaExpr>();
            lam->line = ln;
            lam->params = params;
            lam->body = parseExpr();
            return lam;
        }
        if (t.kind == TokKind::Ident) {
            advance();
            auto v = std::make_shared<VarExpr>();
            v->line = t.line;
            v->name = t.text;
            return v;
        }
        if (t.kind == TokKind::LBracket) {
            const int ln = advance().line;
            auto list = std::make_shared<ListExpr>();
            list->line = ln;
            skipNewlines();
            if (!check(TokKind::RBracket)) {
                do {
                    skipNewlines();
                    if (check(TokKind::RBracket)) break;
                    list->items.push_back(parseExpr());
                    skipNewlines();
                } while (match(TokKind::Comma));
            }
            expect(TokKind::RBracket, QStringLiteral("Ожидалась ']'."));
            return list;
        }
        if (t.kind == TokKind::LParen) {
            advance();
            skipNewlines();
            auto inner = parseExpr();
            skipNewlines();
            expect(TokKind::RParen, QStringLiteral("Ожидалась ')'."));
            return inner;
        }
        throw SolverError(t.line, QStringLiteral("Неожиданный токен '%1'.").arg(t.text));
    }
};

// -----------------------------------------------------------------------------
// Environment & Sandboxed Interpreter
// -----------------------------------------------------------------------------
struct Env
{
    std::shared_ptr<Env> parent;
    QHash<QString, Value> vars;
    QStringList order;

    explicit Env(std::shared_ptr<Env> p = nullptr) : parent(std::move(p)) {}

    bool has(const QString &name) const
    {
        if (vars.contains(name)) return true;
        return parent ? parent->has(name) : false;
    }
    Value *find(const QString &name)
    {
        auto it = vars.find(name);
        if (it != vars.end()) return &it.value();
        return parent ? parent->find(name) : nullptr;
    }
    void define(const QString &name, const Value &val)
    {
        if (!vars.contains(name)) order.append(name);
        vars.insert(name, val);
    }
    void assign(const QString &name, const Value &val)
    {
        if (Value *existing = find(name)) {
            *existing = val;
        } else {
            define(name, val);
        }
    }
};

class Interpreter
{
public:
    Interpreter(const AiEngineeringSolver::Limits &limits)
        : mLimits(limits)
        , mGlobal(std::make_shared<Env>())
    {
        mTimer.start();
        mGlobal->define(QStringLiteral("pi"), Value::makeNumber(3.14159265358979323846));
        mGlobal->define(QStringLiteral("e"), Value::makeNumber(2.71828182845904523536));
        mGlobal->define(QStringLiteral("g0"), Value::makeNumber(9.80665, {1, 0, -2, 0, 0, 0}, QStringLiteral("m/s^2"), true));
        mConstants = mGlobal->vars;
    }

    // Functions stored in the global scope refer back to it; break the cycle.
    ~Interpreter()
    {
        const QHash<QString, Value> vars = std::exchange(mGlobal->vars, {});
        Q_UNUSED(vars)
    }
    Interpreter(const Interpreter &) = delete;
    Interpreter &operator=(const Interpreter &) = delete;

    void seedInputs(const QJsonObject &inputs)
    {
        for (auto it = inputs.constBegin(); it != inputs.constEnd(); ++it) {
            const Value v = jsonToValue(it.value(), it.key());
            mGlobal->define(it.key(), v);
            recordInput(it.key(), v);
        }
    }

    void run(const std::vector<std::shared_ptr<Stmt>> &program)
    {
        const char marker = 0;
        mStackBase = reinterpret_cast<std::uintptr_t>(&marker);
        execBlock(program, mGlobal);
        if (mResults.isEmpty()) {
            for (const QString &name : mGlobal->order) {
                const Value v = mGlobal->vars.value(name);
                if (v.kind == Value::Kind::Func || v.kind == Value::Kind::Null) continue;
                const auto constant = mConstants.constFind(name);
                if (constant != mConstants.constEnd() && v.kind == Value::Kind::Number && v.num == constant->num && v.dims == constant->dims)
                    continue;
                recordResult(name, v);
            }
        }
    }

    QJsonObject buildReport() const
    {
        bool allPass = true;
        for (const QJsonValue &av : mAssertions) {
            if (!av.toObject().value(QStringLiteral("passed")).toBool())
                allPass = false;
        }
        QJsonObject out;
        out.insert(QStringLiteral("ok"), true);
        out.insert(QStringLiteral("inputs"), mInputs);
        out.insert(QStringLiteral("steps"), mSteps);
        out.insert(QStringLiteral("results"), mResults);
        if (!mResultUnits.isEmpty()) out.insert(QStringLiteral("result_units"), mResultUnits);
        if (!mWarnings.isEmpty()) out.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(mWarnings));
        out.insert(QStringLiteral("assertions"), mAssertions);
        out.insert(QStringLiteral("all_assertions_passed"), allPass);
        out.insert(QStringLiteral("elapsed_ms"), static_cast<double>(mTimer.nsecsElapsed()) / 1e6);
        out.insert(QStringLiteral("steps_executed"), mStepCount);
        out.insert(QStringLiteral("markdown_report"), buildMarkdown(allPass));
        return out;
    }

private:
    AiEngineeringSolver::Limits mLimits;
    QElapsedTimer mTimer;
    std::shared_ptr<Env> mGlobal;
    qint64 mStepCount = 0;
    int mMemoryItems = 0;
    int mRecDepth = 0;
    Value mReturnValue;
    QJsonObject mInputs;
    QJsonArray mSteps;
    QJsonObject mResults;
    QStringList mResultOrder;
    QJsonArray mAssertions;
    QJsonObject mResultUnits; // unit of every list result: the list itself holds plain numbers
    QJsonObject mInputUnits;
    QStringList mWarnings;
    QHash<QString, Value> mConstants;
    std::uintptr_t mStackBase = 0;

    void warn(const QString &text)
    {
        if (!mWarnings.contains(text)) mWarnings.append(text);
    }

    static QString listUnit(const Value &v)
    {
        QString unit;
        return v.kind == Value::Kind::List && v.uniformListUnit(&unit) ? unit : QString();
    }

    void recordInput(const QString &name, const Value &v)
    {
        mInputs.insert(name, v.toJson(v.kind == Value::Kind::Number && (v.dims != kDimNone || v.hasCustomUnit)));
        const QString unit = listUnit(v);
        if (unit.isEmpty()) mInputUnits.remove(name);
        else mInputUnits.insert(name, unit);
    }

    void recordResult(const QString &name, const Value &v)
    {
        if (!mResults.contains(name)) mResultOrder.append(name);
        mResults.insert(name, v.toJson(true));
        const QString unit = listUnit(v);
        if (unit.isEmpty()) mResultUnits.remove(name);
        else mResultUnits.insert(name, unit);
    }

    void checkStack(int line) const
    {
        constexpr std::uintptr_t kMaxStackBytes = 512 * 1024;
        const char marker = 0;
        const std::uintptr_t here = reinterpret_cast<std::uintptr_t>(&marker);
        if ((here > mStackBase ? here - mStackBase : mStackBase - here) > kMaxStackBytes)
            throw SolverError(line, QStringLiteral("Слишком глубокая вложенность вычислений. Упростите рекурсию или выражение."));
    }

    // NaN and infinity never leave an operation: they would reach the report as an empty value.
    static const Value &finite(const Value &v, int line)
    {
        if (v.kind == Value::Kind::Number && !std::isfinite(v.num))
            throw SolverError(line, QStringLiteral("Результат не является конечным числом (переполнение или аргумент вне области определения)."));
        if (v.kind == Value::Kind::List)
            for (const Value &el : v.list) finite(el, line);
        return v;
    }

    static int elementCount(const Value &v, int limit)
    {
        int count = 0;
        for (const Value &el : v.list) {
            count += 1 + (el.kind == Value::Kind::List ? elementCount(el, limit - count) : 0);
            if (count > limit) break;
        }
        return count;
    }

    // Nested copies (a = [a, a]) and repeated concatenation grow exponentially within few steps.
    void checkSize(const Value &v, int line) const
    {
        if ((v.kind == Value::Kind::List && elementCount(v, mLimits.maxMemoryItems) > mLimits.maxMemoryItems)
            || (v.kind == Value::Kind::String && v.str.size() > 1000000))
            throw SolverError(line, QStringLiteral("Превышен лимит памяти песочницы (%1 элементов).").arg(mLimits.maxMemoryItems));
    }

    static int wholeNumber(const Value &v, const QString &what, int line)
    {
        const double rounded = std::round(v.num);
        if (v.kind != Value::Kind::Number || v.dims != kDimNone || std::abs(v.num - rounded) > 1e-9 || std::abs(rounded) > 1e9)
            throw SolverError(line, QStringLiteral("%1: требуется целое число%2.")
                                        .arg(what, v.kind == Value::Kind::Number ? QStringLiteral(", получено %1").arg(v.num) : QString()));
        return static_cast<int>(rounded);
    }

    static int listIndex(const Value &index, size_t size, int line)
    {
        const int i = wholeNumber(index, QStringLiteral("Индекс массива"), line);
        if (i < 0 || i >= static_cast<int>(size))
            throw SolverError(line, QStringLiteral("Индекс %1 вне диапазона [0..%2].").arg(i).arg(static_cast<int>(size) - 1));
        return i;
    }

    // ---- units of a result ----
    static bool isCelsius(const Value &v)
    {
        const QString unit = v.displayUnit.trimmed();
        return v.kind == Value::Kind::Number && v.hasCustomUnit && (unit == QLatin1String("degC") || unit == QStringLiteral("°C"));
    }
    static bool isKelvin(const Value &v) { return v.kind == Value::Kind::Number && v.hasCustomUnit && v.displayUnit.trimmed() == QLatin1String("K"); }

    static void refuseMixedTemperatures(const Value &l, const Value &r, int line)
    {
        if ((isCelsius(l) && isKelvin(r)) || (isKelvin(l) && isCelsius(r)))
            throw SolverError(line, QStringLiteral("Смешаны температуры в °C и K. Приведите их к одной шкале: kelvin(20_degC) = 293.15 K, celsius(293.15_K) = 20 °C."));
    }

    static Value withUnitOf(Value v, const Value &source)
    {
        if (source.hasCustomUnit && source.dims == v.dims && !source.displayUnit.isEmpty()) {
            v.displayUnit = source.displayUnit;
            v.hasCustomUnit = true;
        }
        return v;
    }

    // Common unit of several numbers, or the SI unit when they differ.
    static Value withCommonUnit(Value v, const std::vector<Value> &elems)
    {
        for (const Value &el : elems)
            if (el.hasCustomUnit != elems[0].hasCustomUnit || el.displayUnit != elems[0].displayUnit) return v;
        return withUnitOf(std::move(v), elems[0]);
    }

    static double unitFactor(const Value &v)
    {
        UnitDef def;
        return v.hasCustomUnit && parseUnitExpression(v.displayUnit, &def, nullptr) ? def.factor : 0.0;
    }

    static bool valuesEqual(const Value &l, const Value &r, int line)
    {
        if (l.kind == Value::Kind::Number && r.kind == Value::Kind::Number) {
            if (l.dims != r.dims) {
                throw SolverError(line, QStringLiteral("Несовместимые физические размерности в сравнении: [%1] vs [%2].")
                                        .arg(formatDimSignature(l.dims), formatDimSignature(r.dims)));
            }
            refuseMixedTemperatures(l, r, line);
            // The absolute floor follows the unit in use: 1 mm4 is 1e-12 m4 and is not zero.
            const double floor = l.dims == kDimNone ? 1.0 : std::max(unitFactor(l), unitFactor(r));
            return std::abs(l.num - r.num) <= 1e-12 * std::max({floor, std::abs(l.num), std::abs(r.num)});
        }
        if ((l.kind == Value::Kind::Number && r.kind == Value::Kind::String) || (l.kind == Value::Kind::String && r.kind == Value::Kind::Number))
            throw SolverError(line, QStringLiteral("Сравнение числа со строкой '%1'.").arg(l.kind == Value::Kind::String ? l.str : r.str));
        if (l.kind != r.kind) return false;
        switch (l.kind) {
        case Value::Kind::String: return l.str == r.str;
        case Value::Kind::Bool: return l.boolean == r.boolean;
        case Value::Kind::Func: return l.func == r.func;
        case Value::Kind::List:
            if (l.list.size() != r.list.size()) return false;
            for (size_t i = 0; i < l.list.size(); ++i)
                if (!valuesEqual(l.list[i], r.list[i], line)) return false;
            return true;
        default: return true;
        }
    }

    // ---- dimensions of matrix operations ----
    // A plain 0 in a matrix fits any dimension.
    static bool anyDimension(const Value &v) { return v.num == 0.0 && v.dims == kDimNone; }

    static DimVec productSumDims(const std::vector<std::pair<const Value *, const Value *>> &terms, const char *fn, int line)
    {
        bool known = false;
        DimVec dims = kDimNone;
        for (const auto &term : terms) {
            if (anyDimension(*term.first) || anyDimension(*term.second)) continue;
            const DimVec d = addDims(term.first->dims, term.second->dims);
            if (known && d != dims)
                throw SolverError(line, QStringLiteral("%1: складываются величины разной размерности [%2] и [%3].")
                                        .arg(QLatin1String(fn), formatDimSignature(dims), formatDimSignature(d)));
            dims = d;
            known = true;
        }
        return dims;
    }

    // Finds row and column dimensions with dims(A[i][j]) = row[i] - col[j]. `row` may hold known values (right-hand side).
    // A block without a known row dimension starts from "dimensionless" when `anchorFree` is set.
    static void factorDimensions(const Value &A, std::vector<DimVec> &row, std::vector<bool> &rowKnown,
                                 std::vector<DimVec> &col, std::vector<bool> &colKnown, bool anchorFree, const char *fn, int line)
    {
        const size_t rows = A.list.size();
        const size_t cols = A.list[0].list.size();
        for (;;) {
            bool changed = true;
            while (changed) {
                changed = false;
                for (size_t i = 0; i < rows; ++i) {
                    for (size_t j = 0; j < cols; ++j) {
                        const Value &a = A.list[i].list[j];
                        if (anyDimension(a)) continue;
                        if (rowKnown[i] && !colKnown[j]) { col[j] = subDims(row[i], a.dims); colKnown[j] = changed = true; }
                        else if (colKnown[j] && !rowKnown[i]) { row[i] = addDims(col[j], a.dims); rowKnown[i] = changed = true; }
                        else if (rowKnown[i] && colKnown[j] && subDims(row[i], col[j]) != a.dims)
                            throw SolverError(line, QStringLiteral("%1: размерность элемента [%2][%3] ([%4]) не согласована с остальными элементами строки и столбца.")
                                                    .arg(QLatin1String(fn)).arg(i).arg(j).arg(formatDimSignature(a.dims)));
                    }
                }
            }
            if (!anchorFree) return;
            const auto it = std::find(rowKnown.begin(), rowKnown.end(), false);
            if (it == rowKnown.end()) return;
            *it = true;
        }
    }

    void tick(int line)
    {
        if (++mStepCount > mLimits.maxSteps) {
            throw SolverError(line, QStringLiteral("Превышен лимит операций (%1) в песочнице расчёта.").arg(mLimits.maxSteps));
        }
        if ((mStepCount & 255) == 0 && mTimer.elapsed() > mLimits.maxTimeMs) {
            throw SolverError(line, QStringLiteral("Превышен таймаут вычисления (%1 мс) в песочнице расчёта.").arg(mLimits.maxTimeMs));
        }
    }

    void trackMemory(int delta, int line)
    {
        mMemoryItems += delta;
        if (mMemoryItems > mLimits.maxMemoryItems) {
            throw SolverError(line, QStringLiteral("Превышен лимит памяти песочницы (%1 элементов).").arg(mLimits.maxMemoryItems));
        }
    }

    Value jsonToValue(const QJsonValue &jv, const QString &name)
    {
        if (jv.isDouble()) return Value::makeNumber(jv.toDouble());
        if (jv.isBool()) return Value::makeBool(jv.toBool());
        if (jv.isString()) return textInput(jv.toString(), name);
        if (jv.isArray()) {
            std::vector<Value> items;
            for (const auto &el : jv.toArray()) items.push_back(jsonToValue(el, name));
            return Value::makeList(std::move(items));
        }
        if (jv.isObject()) {
            const QJsonObject o = jv.toObject();
            const AiCalcInput::ParsedNumber number = AiCalcInput::parseNumber(o.value(QStringLiteral("value")));
            if (number.status != AiCalcInput::ParsedNumber::Ok)
                throw SolverError(0, QStringLiteral("Вход '%1': не удалось прочитать число в поле value.").arg(name));
            const QJsonValue unit = o.value(QStringLiteral("unit"));
            if (!unit.isUndefined() && !unit.isNull() && !unit.isString())
                throw SolverError(0, QStringLiteral("Вход '%1': поле unit должно быть строкой.").arg(name));
            QString unitText = unit.toString().trimmed();
            if (unitText.isEmpty()) unitText = number.suffix;
            UnitDef ud;
            QString err;
            if (!parseUnitExpression(unitText, &ud, &err))
                throw SolverError(0, QStringLiteral("Вход '%1': %2").arg(name, err));
            double value = number.value;
            if (!number.suffix.isEmpty() && number.suffix != unitText) {
                UnitDef own;
                if (!parseUnitExpression(number.suffix, &own, &err) || own.dims != ud.dims)
                    throw SolverError(0, QStringLiteral("Вход '%1': единица '%2' в значении противоречит полю unit '%3'.").arg(name, number.suffix, unitText));
                value *= own.factor / ud.factor;
            }
            return Value::makeNumber(value * ud.factor, ud.dims, unitText, !unitText.isEmpty());
        }
        return Value::makeNull();
    }

    // A text that is a number ("12,5", "12.5 kN") is used as a number: added as text, "12,5" + 1 would give "12,51".
    Value textInput(const QString &text, const QString &name)
    {
        const AiCalcInput::ParsedNumber number = AiCalcInput::parseNumberText(text);
        if (number.status == AiCalcInput::ParsedNumber::Ambiguous)
            throw SolverError(0, QStringLiteral("Вход '%1': значение '%2' неоднозначно (десятичная запятая или разделитель тысяч).").arg(name, text));
        UnitDef ud;
        if (number.status != AiCalcInput::ParsedNumber::Ok || !parseUnitExpression(number.suffix, &ud, nullptr))
            return Value::makeString(text);
        const Value v = Value::makeNumber(number.value * ud.factor, ud.dims, number.suffix, !number.suffix.isEmpty());
        warn(QStringLiteral("Вход '%1': текст '%2' прочитан как число %3%4.")
                 .arg(name, text, QString::number(v.displayValue(), 'g', 10), v.unitLabel().isEmpty() ? QString() : QLatin1Char(' ') + v.unitLabel()));
        return v;
    }

    static std::vector<std::vector<double>> toMatrix(const Value &v, int maxDim, int line)
    {
        if (v.kind != Value::Kind::List || v.list.empty())
            throw SolverError(line, QStringLiteral("Ожидалась непустая матрица (список списков)."));
        const int rows = static_cast<int>(v.list.size());
        if (rows > maxDim) throw SolverError(line, QStringLiteral("Превышен максимальный размер матрицы (%1).").arg(maxDim));
        int cols = -1;
        std::vector<std::vector<double>> mat(rows);
        for (int r = 0; r < rows; ++r) {
            if (v.list[r].kind != Value::Kind::List)
                throw SolverError(line, QStringLiteral("Строка %1 матрицы не является массивом.").arg(r));
            const int rc = static_cast<int>(v.list[r].list.size());
            if (rc == 0 || rc > maxDim)
                throw SolverError(line, QStringLiteral("Недопустимая ширина строки %1 матрицы.").arg(r));
            if (cols < 0) cols = rc;
            else if (rc != cols)
                throw SolverError(line, QStringLiteral("Рваная матрица: строка %1 имеет длину %2 вместо %3.").arg(r).arg(rc).arg(cols));
            mat[r].resize(cols);
            for (int c = 0; c < cols; ++c) {
                if (v.list[r].list[c].kind != Value::Kind::Number)
                    throw SolverError(line, QStringLiteral("Элемент матрицы [%1][%2] не является числом.").arg(r).arg(c));
                mat[r][c] = v.list[r].list[c].num;
            }
        }
        return mat;
    }

    static std::vector<double> toVector(const Value &v, int maxDim, int line)
    {
        if (v.kind != Value::Kind::List || v.list.empty())
            throw SolverError(line, QStringLiteral("Ожидался непустой вектор чисел."));
        const int n = static_cast<int>(v.list.size());
        if (n > maxDim) throw SolverError(line, QStringLiteral("Превышен максимальный размер вектора (%1).").arg(maxDim));
        std::vector<double> out(n);
        for (int i = 0; i < n; ++i) {
            if (v.list[i].kind != Value::Kind::Number)
                throw SolverError(line, QStringLiteral("Элемент вектора [%1] не является числом.").arg(i));
            out[i] = v.list[i].num;
        }
        return out;
    }

    static Value fromVector(const std::vector<double> &vec)
    {
        std::vector<Value> items;
        items.reserve(vec.size());
        for (double x : vec) items.push_back(Value::makeNumber(x));
        return Value::makeList(std::move(items));
    }

    static Value fromMatrix(const std::vector<std::vector<double>> &mat)
    {
        std::vector<Value> rows;
        rows.reserve(mat.size());
        for (const auto &r : mat) rows.push_back(fromVector(r));
        return Value::makeList(std::move(rows));
    }

    // Elimination with partial pivoting on row-scaled equations. Returns false when a pivot is lost in rounding,
    // that is, smaller than pivotTolerance relative to its own column. Power-of-two scales keep exact input exact.
    static bool eliminate(std::vector<std::vector<double>> &A, std::vector<double> *b, double pivotTolerance, double *determinant)
    {
        const int n = static_cast<int>(A.size());
        double det = 1.0;
        std::vector<double> columnMax(n, 0.0);
        for (int r = 0; r < n; ++r) {
            double rowMax = 0.0;
            for (double x : A[r]) rowMax = std::max(rowMax, std::abs(x));
            if (rowMax == 0.0) return false;
            int exponent = 0;
            std::frexp(rowMax, &exponent);
            for (int c = 0; c < n; ++c) {
                A[r][c] = std::ldexp(A[r][c], -exponent);
                columnMax[c] = std::max(columnMax[c], std::abs(A[r][c]));
            }
            if (b) (*b)[r] = std::ldexp((*b)[r], -exponent);
            det = std::ldexp(det, exponent);
        }
        for (int col = 0; col < n; ++col) {
            int pivot = col;
            for (int r = col + 1; r < n; ++r)
                if (std::abs(A[r][col]) > std::abs(A[pivot][col])) pivot = r;
            if (!(std::abs(A[pivot][col]) > pivotTolerance * columnMax[col])) return false;
            if (pivot != col) {
                std::swap(A[pivot], A[col]);
                if (b) std::swap((*b)[pivot], (*b)[col]);
                det = -det;
            }
            det *= A[col][col];
            for (int r = col + 1; r < n; ++r) {
                const double factor = A[r][col] / A[col][col];
                if (factor == 0.0) continue;
                A[r][col] = 0.0;
                for (int c = col + 1; c < n; ++c) A[r][c] -= factor * A[col][c];
                if (b) (*b)[r] -= factor * (*b)[col];
            }
        }
        if (determinant) *determinant = det;
        return true;
    }

    static std::vector<double> solveLinearGaussian(std::vector<std::vector<double>> A,
                                                   std::vector<double> b,
                                                   int line)
    {
        const int n = static_cast<int>(A.size());
        if (n == 0 || static_cast<int>(A[0].size()) != n)
            throw SolverError(line, QStringLiteral("solve_linear: матрица A должна быть квадратной (%1x%2).").arg(n).arg(n > 0 ? int(A[0].size()) : 0));
        if (static_cast<int>(b.size()) != n)
            throw SolverError(line, QStringLiteral("solve_linear: размер вектора b (%1) не совпадает с A (%2).").arg(b.size()).arg(n));
        if (!eliminate(A, &b, 1e-13, nullptr))
            throw SolverError(line, QStringLiteral("solve_linear: матрица вырождена или неотличима от вырожденной (определитель ≈ 0). "
                                                   "Для расчёта конструкции это механизм: проверьте опорные закрепления."));
        std::vector<double> x(n, 0.0);
        for (int r = n - 1; r >= 0; --r) {
            double s = b[r];
            for (int c = r + 1; c < n; ++c) s -= A[r][c] * x[c];
            x[r] = s / A[r][r];
        }
        return x;
    }

    static double determinantGaussian(std::vector<std::vector<double>> A, int line)
    {
        const int n = static_cast<int>(A.size());
        if (n == 0 || static_cast<int>(A[0].size()) != n)
            throw SolverError(line, QStringLiteral("det: матрица должна быть квадратной."));
        double det = 0.0;
        return eliminate(A, nullptr, 1e-15, &det) ? det : 0.0;
    }

    double callScalarFn(const Value &fnVal, double x, int line)
    {
        if (fnVal.kind == Value::Kind::Func && fnVal.func) {
            const Value res = invokeFunction(fnVal.func, {Value::makeNumber(x)}, line);
            if (res.kind != Value::Kind::Number)
                throw SolverError(line, QStringLiteral("solve_root: функция должна возвращать число."));
            return res.num;
        }
        if (fnVal.kind == Value::Kind::String) {
            // Evaluate simple string expression with variable `x`
            const auto toks = tokenize(fnVal.str);
            Parser p(toks);
            const auto stmts = p.parseProgram();
            if (stmts.empty()) throw SolverError(line, QStringLiteral("solve_root: пустое выражение."));
            auto local = std::make_shared<Env>(mGlobal);
            local->define(QStringLiteral("x"), Value::makeNumber(x));
            Value last = Value::makeNull();
            for (const auto &st : stmts) last = execStmt(st, local);
            if (last.kind != Value::Kind::Number)
                throw SolverError(line, QStringLiteral("solve_root: выражение должно возвращать число."));
            return last.num;
        }
        throw SolverError(line, QStringLiteral("solve_root: первый аргумент должен быть функцией fn(x)=>... или строкой."));
    }

    // Brent's method on an interval where the function changes sign. The root is located to a relative tolerance.
    double solveRootBrent(const Value &fnVal, double a, double b, double tol, int maxIter, int line)
    {
        double fa = callScalarFn(fnVal, a, line);
        double fb = callScalarFn(fnVal, b, line);
        if (fa == 0.0) return a;
        if (fb == 0.0) return b;

        const double left = std::min(a, b);
        const double right = std::max(a, b);
        const double width = right - left;
        const double relativeTol = std::max(tol, 4.0 * std::numeric_limits<double>::epsilon());
        const auto xTolerance = [&](double x) { return relativeTol * std::abs(x) + 1e-15 * width; };
        const auto opposite = [](double u, double v) { return (u < 0.0) != (v < 0.0); };

        if (!opposite(fa, fb)) {
            // The root may lie on the end of the interval and be missed by rounding only.
            for (const double end : {a, b}) {
                const double step = std::max(xTolerance(end), 1e-12 * width);
                try {
                    const double outside = callScalarFn(fnVal, end == left ? end - step : end + step, line);
                    if (outside == 0.0 || opposite(outside, end == a ? fa : fb)) return end;
                } catch (const SolverError &) {
                    // The function is undefined outside the interval: no root there.
                }
            }
            throw SolverError(line, QStringLiteral("solve_root: на интервале [%1, %2] функция не меняет знак (f = %3 и %4). "
                                                   "Корня нет, либо их чётное число: задайте интервал вокруг одного корня.").arg(a).arg(b).arg(fa).arg(fb));
        }

        const double endValue = std::max(std::abs(fa), std::abs(fb));
        if (std::abs(fa) < std::abs(fb)) { std::swap(a, b); std::swap(fa, fb); }
        double c = a, fc = fa;
        bool mflag = true;
        double d = 0.0;
        for (int iter = 0; iter < maxIter; ++iter) {
            tick(line);
            if (fb == 0.0) return b;
            if (std::abs(b - a) <= xTolerance(b)) {
                // At a root the value shrinks together with the interval; at a pole or a jump it does not.
                const double expected = endValue * std::min(1.0, 1e-6 + 100.0 * relativeTol * (1.0 + std::abs(b) / width));
                if (std::abs(fb) > expected)
                    throw SolverError(line, QStringLiteral("solve_root: около x = %1 функция меняет знак скачком (разрыв или полюс, f = %2), корня там нет.").arg(b, 0, 'g', 10).arg(fb));
                return b;
            }
            double s = 0.0;
            if (fa != fc && fb != fc) {
                s = a * fb * fc / ((fa - fb) * (fa - fc))
                    + b * fa * fc / ((fb - fa) * (fb - fc))
                    + c * fa * fb / ((fc - fa) * (fc - fb));
            } else {
                s = b - fb * (b - a) / (fb - fa);
            }
            const double low = (3.0 * a + b) * 0.25;
            const double minB = std::min(low, b);
            const double maxB = std::max(low, b);
            const double eps = xTolerance(b);
            const bool cond1 = !(s > minB && s < maxB);
            const bool cond2 = mflag && std::abs(s - b) >= std::abs(b - c) * 0.5;
            const bool cond3 = !mflag && std::abs(s - b) >= std::abs(c - d) * 0.5;
            const bool cond4 = mflag && std::abs(b - c) < eps;
            const bool cond5 = !mflag && std::abs(c - d) < eps;
            if (cond1 || cond2 || cond3 || cond4 || cond5) {
                s = 0.5 * (a + b);
                mflag = true;
            } else {
                mflag = false;
            }
            const double fs = callScalarFn(fnVal, s, line);
            d = c; c = b; fc = fb;
            if (opposite(fa, fs)) { b = s; fb = fs; }
            else { a = s; fa = fs; }
            if (std::abs(fa) < std::abs(fb)) { std::swap(a, b); std::swap(fa, fb); }
        }
        throw SolverError(line, QStringLiteral("solve_root: точность не достигнута за %1 итераций.").arg(maxIter));
    }

    Value invokeFunction(const std::shared_ptr<FunctionObj> &fn, const std::vector<Value> &args, int line)
    {
        if (static_cast<int>(args.size()) != fn->params.size()) {
            throw SolverError(line, QStringLiteral("Функция '%1' ожидает %2 арг., получено %3.")
                                    .arg(fn->name).arg(fn->params.size()).arg(args.size()));
        }
        if (++mRecDepth > mLimits.maxRecursionDepth) {
            throw SolverError(line, QStringLiteral("Превышена глубина рекурсии (%1).").arg(mLimits.maxRecursionDepth));
        }
        struct DepthGuard { int &d; ~DepthGuard() { --d; } } guard{mRecDepth};

        auto local = std::make_shared<Env>(fn->closure ? fn->closure : mGlobal);
        for (int i = 0; i < fn->params.size(); ++i)
            local->define(fn->params[i], args[i]);

        if (fn->exprBody) return evalExpr(fn->exprBody, local);
        try {
            execBlock(fn->body, local);
            return Value::makeNull();
        } catch (const ReturnSignal &) {
            return mReturnValue;
        }
    }

    void execBlock(const std::vector<std::shared_ptr<Stmt>> &stmts, const std::shared_ptr<Env> &env)
    {
        for (const auto &st : stmts) execStmt(st, env);
    }

    Value execStmt(const std::shared_ptr<Stmt> &st, const std::shared_ptr<Env> &env)
    {
        tick(st->line);
        if (auto e = std::dynamic_pointer_cast<ExprStmt>(st)) {
            return evalExpr(e->expr, env);
        }
        if (auto a = std::dynamic_pointer_cast<AssignStmt>(st)) {
            Value rhs = evalExpr(a->rhs, env);
            if (!a->index1) {
                Value finalVal = rhs;
                if (a->op != TokKind::Assign) {
                    Value *existing = env->find(a->name);
                    if (!existing) throw SolverError(a->line, QStringLiteral("Переменная '%1' не определена.").arg(a->name));
                    TokKind binOp = a->op == TokKind::PlusEq ? TokKind::Plus
                                    : a->op == TokKind::MinusEq ? TokKind::Minus
                                    : a->op == TokKind::StarEq ? TokKind::Star : TokKind::Slash;
                    finalVal = evalBinary(binOp, *existing, rhs, a->line);
                }
                if (a->isDecl) env->define(a->name, finalVal);
                else env->assign(a->name, finalVal);
                checkSize(finite(finalVal, a->line), a->line);
                trackMemory(finalVal.kind == Value::Kind::List ? int(finalVal.list.size()) : 1, a->line);
                return finalVal;
            }
            // Evaluate both indices first: an index expression may itself change the array.
            const Value i1v = evalExpr(a->index1, env);
            const Value i2v = a->index2 ? evalExpr(a->index2, env) : Value::makeNull();
            Value *target = env->find(a->name);
            if (!target || target->kind != Value::Kind::List)
                throw SolverError(a->line, QStringLiteral("Переменная '%1' не является массивом.").arg(a->name));
            Value *slot = &target->list[listIndex(i1v, target->list.size(), a->line)];
            if (a->index2) {
                if (slot->kind != Value::Kind::List) throw SolverError(a->line, QStringLiteral("Второй индекс применён не к массиву."));
                slot = &slot->list[listIndex(i2v, slot->list.size(), a->line)];
            }
            if (a->op == TokKind::Assign) *slot = rhs;
            else {
                TokKind binOp = a->op == TokKind::PlusEq ? TokKind::Plus
                                : a->op == TokKind::MinusEq ? TokKind::Minus
                                : a->op == TokKind::StarEq ? TokKind::Star : TokKind::Slash;
                *slot = finite(evalBinary(binOp, *slot, rhs, a->line), a->line);
            }
            if (rhs.kind == Value::Kind::List) {
                trackMemory(elementCount(rhs, mLimits.maxMemoryItems), a->line);
                checkSize(*target, a->line);
            }
            return *slot;
        }
        if (auto ifs = std::dynamic_pointer_cast<IfStmt>(st)) {
            for (const auto &br : ifs->branches) {
                if (evalExpr(br.first, env).isTruthy()) {
                    execBlock(br.second, env);
                    return Value::makeNull();
                }
            }
            if (!ifs->elseBody.empty()) execBlock(ifs->elseBody, env);
            return Value::makeNull();
        }
        if (auto ws = std::dynamic_pointer_cast<WhileStmt>(st)) {
            while (evalExpr(ws->cond, env).isTruthy()) {
                tick(ws->line);
                try { execBlock(ws->body, env); }
                catch (const BreakSignal &) { break; }
                catch (const ContinueSignal &) { continue; }
            }
            return Value::makeNull();
        }
        if (auto fs = std::dynamic_pointer_cast<ForStmt>(st)) {
            if (fs->init) execStmt(fs->init, env);
            while (!fs->cond || evalExpr(fs->cond, env).isTruthy()) {
                tick(fs->line);
                try { execBlock(fs->body, env); }
                catch (const BreakSignal &) { break; }
                catch (const ContinueSignal &) {}
                if (fs->step) execStmt(fs->step, env);
            }
            return Value::makeNull();
        }
        if (auto fi = std::dynamic_pointer_cast<ForInStmt>(st)) {
            const Value it = evalExpr(fi->iterable, env);
            if (it.kind != Value::Kind::List) throw SolverError(fi->line, QStringLiteral("for..in требует массив."));
            for (const auto &el : it.list) {
                tick(fi->line);
                env->assign(fi->varName, el);
                try { execBlock(fi->body, env); }
                catch (const BreakSignal &) { break; }
                catch (const ContinueSignal &) { continue; }
            }
            return Value::makeNull();
        }
        if (auto fn = std::dynamic_pointer_cast<FnDeclStmt>(st)) {
            auto obj = std::make_shared<FunctionObj>();
            obj->name = fn->name;
            obj->params = fn->params;
            obj->body = fn->body;
            obj->closure = env;
            env->define(fn->name, Value::makeFunc(obj));
            return Value::makeNull();
        }
        if (auto r = std::dynamic_pointer_cast<ReturnStmt>(st)) {
            mReturnValue = r->expr ? evalExpr(r->expr, env) : Value::makeNull();
            throw ReturnSignal{};
        }
        if (std::dynamic_pointer_cast<BreakStmt>(st)) throw BreakSignal{};
        if (std::dynamic_pointer_cast<ContinueStmt>(st)) throw ContinueSignal{};
        return Value::makeNull();
    }

    Value evalBinary(TokKind op, const Value &l, const Value &r, int line)
    {
        if (op == TokKind::And) return Value::makeBool(l.isTruthy() && r.isTruthy());
        if (op == TokKind::Or) return Value::makeBool(l.isTruthy() || r.isTruthy());

        if (op == TokKind::Eq || op == TokKind::Ne) {
            const bool eq = valuesEqual(l, r, line);
            return Value::makeBool(op == TokKind::Eq ? eq : !eq);
        }

        if (op == TokKind::Plus && (l.kind == Value::Kind::String || r.kind == Value::Kind::String)) {
            auto toStr = [](const Value &v) {
                if (v.kind == Value::Kind::String) return v.str;
                if (v.kind == Value::Kind::Number) return QString::number(v.displayValue(), 'g', 10) + (v.unitLabel().isEmpty() ? QString() : QLatin1Char(' ') + v.unitLabel());
                if (v.kind == Value::Kind::Bool) return v.boolean ? QStringLiteral("true") : QStringLiteral("false");
                if (v.kind == Value::Kind::List) return listText(v.toJson(), listUnit(v));
                return QStringLiteral("null");
            };
            const Value joined = Value::makeString(toStr(l) + toStr(r));
            checkSize(joined, line);
            return joined;
        }

        // Matrix/vector multiplication `A * B` or `A * v`
        if (op == TokKind::Star && l.kind == Value::Kind::List && r.kind == Value::Kind::List) {
            const auto A = toMatrix(l, mLimits.maxMatrixDim, line);
            if (!r.list.empty() && r.list[0].kind == Value::Kind::List) {
                const auto B = toMatrix(r, mLimits.maxMatrixDim, line);
                if (A[0].size() != B.size())
                    throw SolverError(line, QStringLiteral("Несовместимые размеры матриц при умножении."));
                std::vector<std::vector<double>> C(A.size(), std::vector<double>(B[0].size(), 0.0));
                for (size_t i = 0; i < A.size(); ++i)
                    for (size_t k = 0; k < B.size(); ++k)
                        for (size_t j = 0; j < B[0].size(); ++j)
                            C[i][j] += A[i][k] * B[k][j];
                Value product = fromMatrix(C);
                for (size_t i = 0; i < A.size(); ++i) {
                    for (size_t j = 0; j < B[0].size(); ++j) {
                        std::vector<std::pair<const Value *, const Value *>> terms;
                        for (size_t k = 0; k < B.size(); ++k) terms.emplace_back(&l.list[i].list[k], &r.list[k].list[j]);
                        product.list[i].list[j].dims = productSumDims(terms, "matmul", line);
                    }
                }
                return product;
            }
            const auto v = toVector(r, mLimits.maxMatrixDim, line);
            if (A[0].size() != v.size())
                throw SolverError(line, QStringLiteral("Несовместимые размеры матрицы (%1) и вектора (%2).").arg(A[0].size()).arg(v.size()));
            std::vector<double> out(A.size(), 0.0);
            for (size_t i = 0; i < A.size(); ++i)
                for (size_t j = 0; j < v.size(); ++j)
                    out[i] += A[i][j] * v[j];
            Value product = fromVector(out);
            for (size_t i = 0; i < A.size(); ++i) {
                std::vector<std::pair<const Value *, const Value *>> terms;
                for (size_t j = 0; j < v.size(); ++j) terms.emplace_back(&l.list[i].list[j], &r.list[j]);
                product.list[i].dims = productSumDims(terms, "matmul", line);
            }
            return product;
        }

        if (l.kind != Value::Kind::Number || r.kind != Value::Kind::Number) {
            throw SolverError(line, QStringLiteral("Арифметическая операция применима только к числам (получены нечисловые операнды)."));
        }

        switch (op) {
        case TokKind::Plus:
        case TokKind::Minus:
            if (l.dims != r.dims) {
                throw SolverError(line, QStringLiteral("Ошибка размерности СИ на строке %1: нельзя складывать/вычитать [%2] и [%3].")
                                        .arg(line).arg(formatDimSignature(l.dims), formatDimSignature(r.dims)));
            }
            return addOrSubtract(op, l, r, line);
        case TokKind::Star: {
            const Value product = Value::makeNumber(l.num * r.num, addDims(l.dims, r.dims));
            if (r.dims == kDimNone && l.dims != kDimNone) return withUnitOf(product, l);
            if (l.dims == kDimNone && r.dims != kDimNone) return withUnitOf(product, r);
            if (isCelsius(l) || isCelsius(r)) warnCelsiusFactor();
            return product;
        }
        case TokKind::Slash: {
            if (std::abs(r.num) == 0.0) throw SolverError(line, QStringLiteral("Деление на ноль."));
            const Value quotient = Value::makeNumber(l.num / r.num, subDims(l.dims, r.dims));
            if (r.dims == kDimNone && l.dims != kDimNone) return withUnitOf(quotient, l);
            if (isCelsius(l) || isCelsius(r)) warnCelsiusFactor();
            return quotient;
        }
        case TokKind::Percent:
            if (l.dims != kDimNone || r.dims != kDimNone)
                throw SolverError(line, QStringLiteral("Операция '%' требует безразмерные числа."));
            if (std::abs(r.num) == 0.0) throw SolverError(line, QStringLiteral("Деление на ноль в '%'."));
            return Value::makeNumber(std::fmod(l.num, r.num));
        case TokKind::Caret: {
            if (r.dims != kDimNone)
                throw SolverError(line, QStringLiteral("Показатель степени должен быть безразмерным."));
            if (isCelsius(l)) warnCelsiusFactor();
            if (l.dims != kDimNone) {
                const double rounded = std::round(r.num);
                if (std::abs(r.num - rounded) > 1e-9 || std::abs(rounded) > 12)
                    throw SolverError(line, QStringLiteral("Дробная степень для размерной величины не поддерживается: %1.").arg(r.num));
                const int k = static_cast<int>(rounded);
                return Value::makeNumber(std::pow(l.num, k), scaleDims(l.dims, k));
            }
            return Value::makeNumber(std::pow(l.num, r.num));
        }
        case TokKind::Lt:
        case TokKind::Le:
        case TokKind::Gt:
        case TokKind::Ge:
            if (l.dims != r.dims) {
                throw SolverError(line, QStringLiteral("Несовместимые размерности СИ в сравнении: [%1] vs [%2].")
                                        .arg(formatDimSignature(l.dims), formatDimSignature(r.dims)));
            }
            refuseMixedTemperatures(l, r, line);
            if (op == TokKind::Lt) return Value::makeBool(l.num < r.num);
            if (op == TokKind::Le) return Value::makeBool(l.num <= r.num);
            if (op == TokKind::Gt) return Value::makeBool(l.num > r.num);
            return Value::makeBool(l.num >= r.num);
        default:
            throw SolverError(line, QStringLiteral("Неподдерживаемая бинарная операция."));
        }
    }

    // The result keeps the unit of the operands. Celsius readings: t + dT and t - dT stay in °C, t1 - t2 is in kelvins.
    static Value addOrSubtract(TokKind op, const Value &l, const Value &r, int line)
    {
        const bool plus = op == TokKind::Plus;
        const Value sum = Value::makeNumber(plus ? l.num + r.num : l.num - r.num, l.dims);
        if (l.dims == kDimNone) return l.displayUnit == r.displayUnit ? withUnitOf(sum, l) : sum;
        if (isCelsius(l) && isCelsius(r) && !plus) return Value::makeNumber(sum.num, sum.dims, QStringLiteral("K"), true);
        if (isCelsius(l)) return withUnitOf(sum, l);
        if (isCelsius(r)) {
            if (!plus && isKelvin(l)) refuseMixedTemperatures(l, r, line);
            return plus ? withUnitOf(sum, r) : sum;
        }
        return withUnitOf(sum, l.hasCustomUnit ? l : r);
    }

    void warnCelsiusFactor()
    {
        warn(QStringLiteral("Температура в °C использована в произведении или частном как разность температур. "
                            "Если нужна абсолютная температура (уравнение состояния, излучение), используйте kelvin(t)."));
    }

    Value convertToUnit(const Value &v, const QString &unitStr, int line)
    {
        if (v.kind != Value::Kind::Number)
            throw SolverError(line, QStringLiteral("Конвертация единицы применима только к числу."));
        UnitDef def;
        QString err;
        if (!parseUnitExpression(unitStr, &def, &err))
            throw SolverError(line, err);
        if (v.dims != def.dims) {
            throw SolverError(line, QStringLiteral("Несовместимая конвертация единицы: [%1] -> '%2' ([%3]).")
                                    .arg(formatDimSignature(v.dims), unitStr, formatDimSignature(def.dims)));
        }
        const Value converted = Value::makeNumber(v.num, v.dims, unitStr.trimmed(), true);
        if (v.dims == DimVec{0, 0, 0, 0, 1, 0} && isCelsius(v) != isCelsius(converted))
            throw SolverError(line, QStringLiteral("Перевод между °C и K неоднозначен: разность температур не меняется, а показание сдвигается на 273.15. "
                                                   "Используйте kelvin(20_degC) = 293.15 K или celsius(293.15_K) = 20 °C; разность выводите в K."));
        return converted;
    }

    Value evalBuiltin(const QString &name, const std::vector<Value> &args, int line)
    {
        auto needN = [&](int count) {
            if (static_cast<int>(args.size()) != count)
                throw SolverError(line, QStringLiteral("'%1' ожидает %2 арг., получено %3.").arg(name).arg(count).arg(args.size()));
        };
        auto needNum = [&](size_t i, bool requireDimless = false) -> const Value & {
            if (i >= args.size() || args[i].kind != Value::Kind::Number)
                throw SolverError(line, QStringLiteral("'%1': аргумент %2 должен быть числом.").arg(name).arg(i + 1));
            if (requireDimless && args[i].dims != kDimNone)
                throw SolverError(line, QStringLiteral("'%1': аргумент %2 должен быть безразмерным (получено [%3]).")
                                        .arg(name).arg(i + 1).arg(formatDimSignature(args[i].dims)));
            return args[i];
        };

        if (name == QLatin1String("to")) {
            needN(2);
            if (args[1].kind != Value::Kind::String)
                throw SolverError(line, QStringLiteral("to(val, unit): второй аргумент должен быть строкой единицы."));
            return convertToUnit(args[0], args[1].str, line);
        }
        if (name == QLatin1String("value") || name == QLatin1String("si")) {
            needN(1);
            return Value::makeNumber(needNum(0).num);
        }
        if (name == QLatin1String("unit_of")) {
            needN(1);
            return Value::makeString(args[0].unitLabel());
        }
        if (name == QLatin1String("abs")) { needN(1); const auto &x = needNum(0); return withUnitOf(Value::makeNumber(std::abs(x.num), x.dims), x); }
        if (name == QLatin1String("kelvin")) {
            needN(1);
            if (!isCelsius(needNum(0))) throw SolverError(line, QStringLiteral("kelvin(t): ожидается температура в °C, например kelvin(20_degC)."));
            return Value::makeNumber(args[0].num + 273.15, args[0].dims, QStringLiteral("K"), true);
        }
        if (name == QLatin1String("celsius")) {
            needN(1);
            if (needNum(0).dims != DimVec{0, 0, 0, 0, 1, 0} || isCelsius(args[0]))
                throw SolverError(line, QStringLiteral("celsius(T): ожидается абсолютная температура в K, например celsius(293.15_K)."));
            return Value::makeNumber(args[0].num - 273.15, args[0].dims, QStringLiteral("degC"), true);
        }
        if (name == QLatin1String("sqrt")) {
            needN(1);
            const auto &x = needNum(0);
            if (x.num < 0.0) throw SolverError(line, QStringLiteral("sqrt: отрицательное подкоренное значение."));
            DimVec outD{};
            for (int i = 0; i < 6; ++i) {
                if (x.dims[i] % 2 != 0)
                    throw SolverError(line, QStringLiteral("sqrt: размерность [%1] не делится на 2.").arg(formatDimSignature(x.dims)));
                outD[i] = x.dims[i] / 2;
            }
            return Value::makeNumber(std::sqrt(x.num), outD);
        }
        if (name == QLatin1String("cbrt")) {
            needN(1);
            const auto &x = needNum(0);
            DimVec outD{};
            for (int i = 0; i < 6; ++i) {
                if (x.dims[i] % 3 != 0)
                    throw SolverError(line, QStringLiteral("cbrt: размерность [%1] не делится на 3.").arg(formatDimSignature(x.dims)));
                outD[i] = x.dims[i] / 3;
            }
            return Value::makeNumber(std::cbrt(x.num), outD);
        }
        if (name == QLatin1String("pow")) { needN(2); return evalBinary(TokKind::Caret, needNum(0), needNum(1, true), line); }
        if (name == QLatin1String("exp")) { needN(1); return Value::makeNumber(std::exp(needNum(0, true).num)); }
        if (name == QLatin1String("log")) {
            if (args.size() != 2)
                throw SolverError(line, QStringLiteral("log(x) неоднозначен (десятичный или натуральный). Используйте ln(x), log10(x) или log(x, основание)."));
            const double v = needNum(0, true).num;
            const double base = needNum(1, true).num;
            if (v <= 0.0 || base <= 0.0 || base == 1.0)
                throw SolverError(line, QStringLiteral("log: аргумент и основание должны быть > 0, основание не равно 1."));
            return Value::makeNumber(std::log(v) / std::log(base));
        }
        if (name == QLatin1String("ln")) {
            needN(1);
            const double v = needNum(0, true).num;
            if (v <= 0.0) throw SolverError(line, QStringLiteral("ln: аргумент должен быть > 0."));
            return Value::makeNumber(std::log(v));
        }
        if (name == QLatin1String("log10")) {
            needN(1);
            const double v = needNum(0, true).num;
            if (v <= 0.0) throw SolverError(line, QStringLiteral("log10: аргумент должен быть > 0."));
            return Value::makeNumber(std::log10(v));
        }
        if (name == QLatin1String("sin")) { needN(1); return Value::makeNumber(std::sin(needNum(0, true).num)); }
        if (name == QLatin1String("cos")) { needN(1); return Value::makeNumber(std::cos(needNum(0, true).num)); }
        if (name == QLatin1String("tan")) { needN(1); return Value::makeNumber(std::tan(needNum(0, true).num)); }
        if (name == QLatin1String("asin")) { needN(1); return Value::makeNumber(std::asin(needNum(0, true).num)); }
        if (name == QLatin1String("acos")) { needN(1); return Value::makeNumber(std::acos(needNum(0, true).num)); }
        if (name == QLatin1String("atan")) { needN(1); return Value::makeNumber(std::atan(needNum(0, true).num)); }
        if (name == QLatin1String("atan2")) { needN(2); return Value::makeNumber(std::atan2(needNum(0, true).num, needNum(1, true).num)); }
        if (name == QLatin1String("floor") || name == QLatin1String("ceil") || name == QLatin1String("round")) {
            const bool isRound = name == QLatin1String("round");
            Value x = needNum(0);
            size_t used = 1;
            int decimals = 0;
            if (isRound && args.size() > used && args[used].kind == Value::Kind::Number)
                decimals = wholeNumber(args[used++], QStringLiteral("round: число знаков"), line);
            if (args.size() > used && args[used].kind == Value::Kind::String) x = convertToUnit(x, args[used++].str, line);
            if (args.size() != used || std::abs(decimals) > 12)
                throw SolverError(line, isRound ? QStringLiteral("round(x [, знаков от -12 до 12] [, единица]): неверные аргументы.")
                                                : QStringLiteral("%1(x [, единица]): неверные аргументы.").arg(name));
            if (x.dims != kDimNone && !x.hasCustomUnit)
                throw SolverError(line, QStringLiteral("%1: не указано, в какой единице округлять величину [%2]. Например %1(x, \"mm\").")
                                        .arg(name, formatDimSignature(x.dims)));
            const double factor = x.hasCustomUnit ? unitFactor(x) : 1.0;
            const double p = std::pow(10.0, decimals);
            const double shown = x.num / factor * p;
            // 0.3 m / 0.1 m is 2.9999999999999996: rounding noise must not cost a whole unit.
            const double nearest = std::round(shown);
            const bool whole = std::abs(shown - nearest) <= 1e-12 * std::max(1.0, std::abs(shown));
            const double rounded = isRound || whole ? nearest : name == QLatin1String("ceil") ? std::ceil(shown) : std::floor(shown);
            return withUnitOf(Value::makeNumber(rounded / p * factor, x.dims), x);
        }
        if (name == QLatin1String("clamp")) {
            needN(3);
            const auto &x = needNum(0);
            const auto &lo = needNum(1);
            const auto &hi = needNum(2);
            if (x.dims != lo.dims || x.dims != hi.dims)
                throw SolverError(line, QStringLiteral("clamp: размерности аргументов не совпадают."));
            refuseMixedTemperatures(x, lo, line);
            refuseMixedTemperatures(x, hi, line);
            if (lo.num > hi.num) throw SolverError(line, QStringLiteral("clamp: нижняя граница больше верхней."));
            return withUnitOf(Value::makeNumber(std::clamp(x.num, lo.num, hi.num), x.dims), x);
        }
        if (name == QLatin1String("sum") || name == QLatin1String("mean") || name == QLatin1String("avg") ||
            name == QLatin1String("min") || name == QLatin1String("max")) {
            std::vector<Value> elems;
            if (args.size() == 1 && args[0].kind == Value::Kind::List) elems = args[0].list;
            else elems = args;
            if (elems.empty()) throw SolverError(line, QStringLiteral("'%1': пустой набор значений.").arg(name));
            for (const auto &el : elems) {
                if (el.kind != Value::Kind::Number)
                    throw SolverError(line, QStringLiteral("'%1': все элементы должны быть числами.").arg(name));
                if (el.dims != elems[0].dims)
                    throw SolverError(line, QStringLiteral("'%1': несовместимые размерности [%2] и [%3].")
                                            .arg(name, formatDimSignature(elems[0].dims), formatDimSignature(el.dims)));
                refuseMixedTemperatures(elems[0], el, line);
            }
            const DimVec d = elems[0].dims;
            if (name == QLatin1String("min")) {
                double m = elems[0].num;
                for (size_t i = 1; i < elems.size(); ++i) m = std::min(m, elems[i].num);
                return withCommonUnit(Value::makeNumber(m, d), elems);
            }
            if (name == QLatin1String("max")) {
                double m = elems[0].num;
                for (size_t i = 1; i < elems.size(); ++i) m = std::max(m, elems[i].num);
                return withCommonUnit(Value::makeNumber(m, d), elems);
            }
            double s = 0.0;
            for (const auto &el : elems) s += el.num;
            if (name == QLatin1String("mean") || name == QLatin1String("avg")) s /= double(elems.size());
            return withCommonUnit(Value::makeNumber(s, d), elems);
        }
        if (name == QLatin1String("len")) {
            needN(1);
            if (args[0].kind == Value::Kind::List) return Value::makeNumber(double(args[0].list.size()));
            if (args[0].kind == Value::Kind::String) return Value::makeNumber(double(args[0].str.size()));
            throw SolverError(line, QStringLiteral("len: применим только к массиву или строке."));
        }
        if (name == QLatin1String("zeros")) {
            if (args.size() == 1) {
                int n = wholeNumber(needNum(0, true), name, line);
                if (n < 0 || n > mLimits.maxMatrixDim) throw SolverError(line, QStringLiteral("zeros: недопустимый размер."));
                trackMemory(n, line);
                return fromVector(std::vector<double>(n, 0.0));
            }
            if (args.size() == 2) {
                int r = wholeNumber(needNum(0, true), name, line);
                int c = wholeNumber(needNum(1, true), name, line);
                if (r < 0 || c < 0 || r > mLimits.maxMatrixDim || c > mLimits.maxMatrixDim)
                    throw SolverError(line, QStringLiteral("zeros: недопустимый размер матрицы."));
                trackMemory(r * c, line);
                return fromMatrix(std::vector<std::vector<double>>(r, std::vector<double>(c, 0.0)));
            }
            throw SolverError(line, QStringLiteral("zeros: ожидает 1 или 2 аргумента."));
        }
        if (name == QLatin1String("eye")) {
            needN(1);
            int n = wholeNumber(needNum(0, true), name, line);
            if (n <= 0 || n > mLimits.maxMatrixDim) throw SolverError(line, QStringLiteral("eye: недопустимый размер."));
            trackMemory(n * n, line);
            std::vector<std::vector<double>> m(n, std::vector<double>(n, 0.0));
            for (int i = 0; i < n; ++i) m[i][i] = 1.0;
            return fromMatrix(m);
        }
        if (name == QLatin1String("transpose")) {
            needN(1);
            toMatrix(args[0], mLimits.maxMatrixDim, line); // checks the shape
            const size_t r = args[0].list.size(), c = args[0].list[0].list.size();
            std::vector<Value> rows;
            for (size_t j = 0; j < c; ++j) {
                std::vector<Value> row;
                for (size_t i = 0; i < r; ++i) row.push_back(args[0].list[i].list[j]);
                rows.push_back(Value::makeList(std::move(row)));
            }
            return Value::makeList(std::move(rows));
        }
        if (name == QLatin1String("matmul")) {
            needN(2);
            return evalBinary(TokKind::Star, args[0], args[1], line);
        }
        if (name == QLatin1String("dot")) {
            needN(2);
            const auto u = toVector(args[0], mLimits.maxMatrixDim, line);
            const auto v = toVector(args[1], mLimits.maxMatrixDim, line);
            if (u.size() != v.size()) throw SolverError(line, QStringLiteral("dot: векторы разной длины."));
            double s = 0.0;
            std::vector<std::pair<const Value *, const Value *>> terms;
            for (size_t i = 0; i < u.size(); ++i) {
                s += u[i] * v[i];
                terms.emplace_back(&args[0].list[i], &args[1].list[i]);
            }
            return Value::makeNumber(s, productSumDims(terms, "dot", line));
        }
        if (name == QLatin1String("norm")) {
            needN(1);
            const auto u = toVector(args[0], mLimits.maxMatrixDim, line);
            double s = 0.0;
            for (double x : u) s = std::hypot(s, x);
            DimVec dims = kDimNone;
            bool known = false;
            for (const Value &el : args[0].list) {
                if (anyDimension(el)) continue;
                if (known && el.dims != dims)
                    throw SolverError(line, QStringLiteral("norm: элементы имеют разную размерность [%1] и [%2].").arg(formatDimSignature(dims), formatDimSignature(el.dims)));
                dims = el.dims;
                known = true;
            }
            return withCommonUnit(Value::makeNumber(s, dims), args[0].list);
        }
        if (name == QLatin1String("det")) {
            needN(1);
            const double det = determinantGaussian(toMatrix(args[0], mLimits.maxMatrixDim, line), line);
            const size_t n = args[0].list.size();
            std::vector<DimVec> row(n, kDimNone), col(n, kDimNone);
            std::vector<bool> rowKnown(n, false), colKnown(n, false);
            factorDimensions(args[0], row, rowKnown, col, colKnown, true, "det", line);
            DimVec dims = kDimNone;
            for (size_t i = 0; i < n; ++i) dims = addDims(dims, subDims(row[i], col[i]));
            return Value::makeNumber(det, dims);
        }
        if (name == QLatin1String("solve_linear")) {
            needN(2);
            Value x = fromVector(solveLinearGaussian(
                toMatrix(args[0], mLimits.maxMatrixDim, line),
                toVector(args[1], mLimits.maxMatrixDim, line),
                line));
            const size_t n = args[0].list.size();
            std::vector<DimVec> row(n, kDimNone), col(n, kDimNone);
            std::vector<bool> rowKnown(n, false), colKnown(n, false);
            for (size_t i = 0; i < n; ++i) {
                if (anyDimension(args[1].list[i])) continue;
                row[i] = args[1].list[i].dims;
                rowKnown[i] = true;
            }
            factorDimensions(args[0], row, rowKnown, col, colKnown, false, "solve_linear", line);
            // A[i][j] * x[j] = b[i], so x[j] has the column dimension; an unknown one belongs to a block with zero load, x = 0.
            for (size_t j = 0; j < n; ++j) x.list[j].dims = col[j];
            return x;
        }
        if (name == QLatin1String("solve_root")) {
            if (args.size() < 3 || args.size() > 5)
                throw SolverError(line, QStringLiteral("solve_root(f, a, b [, tol, max_iter]): ожидает 3..5 аргументов."));
            const double a = needNum(1, true).num;
            const double b = needNum(2, true).num;
            const double tol = args.size() >= 4 ? std::max(1e-15, needNum(3, true).num) : 1e-10;
            const int maxIter = args.size() >= 5 ? qBound(5, wholeNumber(needNum(4, true), QStringLiteral("solve_root: max_iter"), line), 500) : 100;
            return Value::makeNumber(solveRootBrent(args[0], a, b, tol, maxIter, line));
        }
        if (name == QLatin1String("input")) {
            needN(2);
            if (args[0].kind != Value::Kind::String) throw SolverError(line, QStringLiteral("input(name, val): имя должно быть строкой."));
            recordInput(args[0].str, args[1]);
            return args[1];
        }
        if (name == QLatin1String("step")) {
            needN(2);
            if (args[0].kind != Value::Kind::String) throw SolverError(line, QStringLiteral("step(label, val): описание должно быть строкой."));
            QJsonObject entry{
                {QStringLiteral("label"), args[0].str},
                {QStringLiteral("value"), args[1].toJson(args[1].kind == Value::Kind::Number)}
            };
            const QString unit = listUnit(args[1]);
            if (!unit.isEmpty()) entry.insert(QStringLiteral("unit"), unit);
            mSteps.append(entry);
            return args[1];
        }
        if (name == QLatin1String("output")) {
            if (args.size() < 2 || args.size() > 3)
                throw SolverError(line, QStringLiteral("output(name, val [, unit]): ожидает 2 или 3 аргумента."));
            if (args[0].kind != Value::Kind::String)
                throw SolverError(line, QStringLiteral("output(name, val): имя должно быть строкой."));
            Value v = args[1];
            if (args.size() == 3) {
                if (args[2].kind != Value::Kind::String)
                    throw SolverError(line, QStringLiteral("output: единица должна быть строкой."));
                if (v.kind == Value::Kind::List)
                    for (Value &el : v.list) el = convertToUnit(el, args[2].str, line);
                else
                    v = convertToUnit(v, args[2].str, line);
            }
            recordResult(args[0].str, v);
            return v;
        }
        if (name == QLatin1String("assert")) {
            if (args.empty() || args.size() > 2)
                throw SolverError(line, QStringLiteral("assert(cond [, label]): ожидает 1 или 2 аргумента."));
            const bool passed = args[0].isTruthy();
            const QString label = args.size() >= 2 && args[1].kind == Value::Kind::String
                                      ? args[1].str
                                      : QStringLiteral("assertion_%1").arg(mAssertions.size() + 1);
            mAssertions.append(QJsonObject{
                {QStringLiteral("label"), label},
                {QStringLiteral("passed"), passed}
            });
            return Value::makeBool(passed);
        }

        throw SolverError(line, QStringLiteral("Неизвестная функция '%1'.").arg(name));
    }

    // Left-associative chains (a + b + c ...) are evaluated in a loop, so their length does not use the stack.
    Value evalChain(const std::shared_ptr<BinaryExpr> &last, const std::shared_ptr<Env> &env)
    {
        std::vector<std::shared_ptr<BinaryExpr>> chain{last};
        while (auto inner = std::dynamic_pointer_cast<BinaryExpr>(chain.back()->lhs)) chain.push_back(inner);
        Value acc = evalExpr(chain.back()->lhs, env);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            const BinaryExpr &bin = **it;
            tick(bin.line);
            if (bin.op == TokKind::And) acc = Value::makeBool(acc.isTruthy() && evalExpr(bin.rhs, env).isTruthy());
            else if (bin.op == TokKind::Or) acc = Value::makeBool(acc.isTruthy() || evalExpr(bin.rhs, env).isTruthy());
            else acc = finite(evalBinary(bin.op, acc, evalExpr(bin.rhs, env), bin.line), bin.line);
        }
        return acc;
    }

    Value evalExpr(const std::shared_ptr<Expr> &expr, const std::shared_ptr<Env> &env)
    {
        tick(expr->line);
        checkStack(expr->line);
        if (auto bin = std::dynamic_pointer_cast<BinaryExpr>(expr)) return evalChain(bin, env);
        if (auto l = std::dynamic_pointer_cast<LiteralExpr>(expr)) return l->val;
        if (auto u = std::dynamic_pointer_cast<UnitNumberExpr>(expr)) {
            UnitDef def;
            QString err;
            if (!parseUnitExpression(u->unitSuffix, &def, &err))
                throw SolverError(u->line, err);
            return finite(Value::makeNumber(u->raw * def.factor, def.dims, u->unitSuffix, true), u->line);
        }
        if (auto v = std::dynamic_pointer_cast<VarExpr>(expr)) {
            if (Value *found = env->find(v->name)) return *found;
            throw SolverError(v->line, QStringLiteral("Неопределённая переменная '%1'.").arg(v->name));
        }
        if (auto list = std::dynamic_pointer_cast<ListExpr>(expr)) {
            std::vector<Value> vals;
            vals.reserve(list->items.size());
            for (const auto &it : list->items) vals.push_back(evalExpr(it, env));
            trackMemory(int(vals.size()), list->line);
            const Value made = Value::makeList(std::move(vals));
            checkSize(made, list->line);
            return made;
        }
        if (auto lam = std::dynamic_pointer_cast<LambdaExpr>(expr)) {
            auto obj = std::make_shared<FunctionObj>();
            obj->name = QStringLiteral("lambda");
            obj->params = lam->params;
            obj->exprBody = lam->body;
            obj->closure = env;
            return Value::makeFunc(obj);
        }
        if (auto un = std::dynamic_pointer_cast<UnaryExpr>(expr)) {
            const Value rhs = evalExpr(un->rhs, env);
            if (un->op == TokKind::Not) return Value::makeBool(!rhs.isTruthy());
            if (rhs.kind != Value::Kind::Number) throw SolverError(un->line, QStringLiteral("Унарный знак применим только к числу."));
            return Value::makeNumber(un->op == TokKind::Minus ? -rhs.num : rhs.num, rhs.dims, rhs.displayUnit, rhs.hasCustomUnit);
        }
        if (auto idx = std::dynamic_pointer_cast<IndexExpr>(expr)) {
            const Value tgt = evalExpr(idx->target, env);
            const Value iVal = evalExpr(idx->index, env);
            if (tgt.kind != Value::Kind::List || iVal.kind != Value::Kind::Number)
                throw SolverError(idx->line, QStringLiteral("Индексирование применимо только к массиву с числовым индексом."));
            return tgt.list[listIndex(iVal, tgt.list.size(), idx->line)];
        }
        if (auto mc = std::dynamic_pointer_cast<MethodCallExpr>(expr)) {
            const Value tgt = evalExpr(mc->target, env);
            std::vector<Value> args;
            for (const auto &a : mc->args) args.push_back(evalExpr(a, env));
            if (mc->method == QLatin1String("to") && args.size() == 1 && args[0].kind == Value::Kind::String)
                return convertToUnit(tgt, args[0].str, mc->line);
            if (mc->method == QLatin1String("push") && args.size() == 1) {
                if (auto varTarget = std::dynamic_pointer_cast<VarExpr>(mc->target)) {
                    Value *slot = env->find(varTarget->name);
                    if (slot && slot->kind == Value::Kind::List) {
                        slot->list.push_back(args[0]);
                        trackMemory(1 + elementCount(args[0], mLimits.maxMemoryItems), mc->line);
                        return Value::makeNumber(double(slot->list.size()));
                    }
                }
            }
            throw SolverError(mc->line, QStringLiteral("Неизвестный метод '.%1()'.").arg(mc->method));
        }
        if (auto call = std::dynamic_pointer_cast<CallExpr>(expr)) {
            std::vector<Value> args;
            args.reserve(call->args.size());
            for (const auto &a : call->args) args.push_back(evalExpr(a, env));

            if (auto varCallee = std::dynamic_pointer_cast<VarExpr>(call->callee)) {
                if (varCallee->name == QLatin1String("push")) {
                    if (args.size() != 2 || call->args.empty())
                        throw SolverError(call->line, QStringLiteral("push(arr, val) ожидает 2 аргумента."));
                    auto arrVar = std::dynamic_pointer_cast<VarExpr>(call->args[0]);
                    if (!arrVar) throw SolverError(call->line, QStringLiteral("push: первый аргумент должен быть переменной массива."));
                    Value *slot = env->find(arrVar->name);
                    if (!slot || slot->kind != Value::Kind::List)
                        throw SolverError(call->line, QStringLiteral("push: '%1' не является массивом.").arg(arrVar->name));
                    slot->list.push_back(args[1]);
                    trackMemory(1 + elementCount(args[1], mLimits.maxMemoryItems), call->line);
                    return Value::makeNumber(double(slot->list.size()));
                }
                if (Value *found = env->find(varCallee->name)) {
                    if (found->kind == Value::Kind::Func && found->func)
                        return invokeFunction(found->func, args, call->line);
                }
                return finite(evalBuiltin(varCallee->name, args, call->line), call->line);
            }
            const Value fnVal = evalExpr(call->callee, env);
            if (fnVal.kind == Value::Kind::Func && fnVal.func)
                return invokeFunction(fnVal.func, args, call->line);
            throw SolverError(call->line, QStringLiteral("Вызов не-функции."));
        }
        return Value::makeNull();
    }

    static QString listText(const QJsonValue &v, const QString &unit)
    {
        const QString text = QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
        return unit.isEmpty() ? text : text + QLatin1Char(' ') + unit;
    }

    static QString plainText(const QJsonValue &v, const QString &unit)
    {
        return v.isArray() ? listText(v, unit) : v.toVariant().toString();
    }

    QString buildMarkdown(bool allAssertionsPassed) const
    {
        QStringList lines;
        lines << QStringLiteral("### Протокол инженерного расчёта");
        if (!mInputs.isEmpty()) {
            lines << QStringLiteral("\n**Исходные данные:**");
            for (auto it = mInputs.constBegin(); it != mInputs.constEnd(); ++it) {
                lines << QStringLiteral("- `%1` = %2").arg(it.key(), QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("v"), it.value()}}).toJson(QJsonDocument::Compact)))
                         + (mInputUnits.contains(it.key()) ? QLatin1Char(' ') + mInputUnits.value(it.key()).toString() : QString());
            }
        }
        if (!mSteps.isEmpty()) {
            lines << QStringLiteral("\n**Ход расчёта:**");
            for (const auto &sv : mSteps) {
                const QJsonObject so = sv.toObject();
                const QString lbl = so.value(QStringLiteral("label")).toString();
                const QJsonValue vv = so.value(QStringLiteral("value"));
                if (vv.isObject()) {
                    const QJsonObject vo = vv.toObject();
                    const QString unit = vo.value(QStringLiteral("unit")).toString();
                    lines << QStringLiteral("- %1: **%2%3**")
                             .arg(lbl)
                             .arg(vo.value(QStringLiteral("value")).toDouble(), 0, 'g', 8)
                             .arg(unit.isEmpty() ? QString() : QLatin1Char(' ') + unit);
                } else {
                    lines << QStringLiteral("- %1: `%2`").arg(lbl, plainText(vv, so.value(QStringLiteral("unit")).toString()));
                }
            }
        }
        if (!mResultOrder.isEmpty()) {
            lines << QStringLiteral("\n**Результаты:**");
            lines << QStringLiteral("| Параметр | Значение | Ед. изм. | Значение СИ |");
            lines << QStringLiteral("|---|---:|---|---:|");
            for (const QString &k : mResultOrder) {
                const QJsonValue rv = mResults.value(k);
                if (rv.isObject()) {
                    const QJsonObject ro = rv.toObject();
                    lines << QStringLiteral("| `%1` | %2 | %3 | %4 |")
                             .arg(k)
                             .arg(ro.value(QStringLiteral("value")).toDouble(), 0, 'g', 8)
                             .arg(ro.value(QStringLiteral("unit")).toString().isEmpty() ? QStringLiteral("—") : ro.value(QStringLiteral("unit")).toString())
                             .arg(ro.value(QStringLiteral("si_value")).toDouble(), 0, 'g', 8);
                } else {
                    lines << QStringLiteral("| `%1` | `%2` | — | — |").arg(k, plainText(rv, mResultUnits.value(k).toString()));
                }
            }
        }
        if (!mAssertions.isEmpty()) {
            lines << QStringLiteral("\n**Проверки (%1):**").arg(allAssertionsPassed ? QStringLiteral("ALL PASSED") : QStringLiteral("FAILED"));
            for (const auto &av : mAssertions) {
                const QJsonObject ao = av.toObject();
                lines << QStringLiteral("- [%1] %2").arg(ao.value(QStringLiteral("passed")).toBool() ? QStringLiteral("x") : QStringLiteral(" "),
                                                           ao.value(QStringLiteral("label")).toString());
            }
        }
        if (!mWarnings.isEmpty()) {
            lines << QStringLiteral("\n**Предупреждения:**");
            for (const QString &w : mWarnings) lines << QStringLiteral("- ") + w;
        }
        return lines.join(QLatin1Char('\n'));
    }
};

} // namespace

QJsonObject AiEngineeringSolver::evaluateScript(const QString &script,
                                                const QJsonObject &inputs,
                                                const Limits &limits)
{
    if (script.trimmed().isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Пустой скрипт расчёта (параметр 'script' обязателен).")},
            {QStringLiteral("line"), 0}
        };
    }

    try {
        const auto toks = tokenize(script);
        Parser parser(toks);
        const auto program = parser.parseProgram();
        Interpreter interp(limits);
        if (!inputs.isEmpty()) interp.seedInputs(inputs);
        interp.run(program);
        return interp.buildReport();
    } catch (const SolverError &err) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), err.qMessage()},
            {QStringLiteral("line"), err.line}
        };
    } catch (const std::exception &ex) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QString::fromUtf8(ex.what())},
            {QStringLiteral("line"), 0}
        };
    }
}

QJsonObject AiEngineeringSolver::execute(const QJsonObject &args)
{
    QString script = args.value(QStringLiteral("script")).toString();
    if (script.trimmed().isEmpty())
        script = args.value(QStringLiteral("code")).toString();

    Limits limits;
    if (args.contains(QStringLiteral("max_time_ms")))
        limits.maxTimeMs = qBound(qint64(50), static_cast<qint64>(args.value(QStringLiteral("max_time_ms")).toDouble(2000.0)), qint64(2000));
    if (args.contains(QStringLiteral("max_steps")))
        limits.maxSteps = qBound(qint64(100), static_cast<qint64>(args.value(QStringLiteral("max_steps")).toDouble(200000.0)), qint64(500000));

    const QJsonValue inputsValue = args.value(QStringLiteral("inputs"));
    if (!inputsValue.isUndefined() && !inputsValue.isNull() && !inputsValue.isObject())
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("Параметр 'inputs' должен быть объектом {имя: значение}.")}};
    const QJsonObject inputs = inputsValue.toObject();
    const QJsonObject rep = evaluateScript(script, inputs, limits);
    if (rep.value(QStringLiteral("ok")).toBool()) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), rep}
        };
    }
    return QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"), rep.value(QStringLiteral("error")).toString()},
        {QStringLiteral("result"), rep}
    };
}
