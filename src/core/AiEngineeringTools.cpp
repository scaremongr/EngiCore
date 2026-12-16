#include "AiEngineeringTools.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"
#include "AiToolCancellation.h"
#include "AiWebTools.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEuler = 2.71828182845904523536;
constexpr double kGravity = 9.80665;

double roundToDecimals(double v, int decimals)
{
    if (!std::isfinite(v)) return v;
    if (decimals < 0) return v;
    const double p = std::pow(10.0, qMin(decimals, 12));
    return std::round(v * p) / p;
}

double jsonToNumber(const QJsonValue &v, bool *ok = nullptr)
{
    if (v.isDouble()) {
        if (ok) *ok = true;
        return v.toDouble();
    }
    if (v.isString()) {
        QString s = v.toString().trimmed();
        s.remove(QChar(' '));
        s.remove(QChar(0x00A0)); // NBSP
        s.replace(QChar(','), QChar('.'));
        bool parsed = false;
        const double d = s.toDouble(&parsed);
        if (ok) *ok = parsed;
        return parsed ? d : 0.0;
    }
    if (ok) *ok = false;
    return 0.0;
}

// ============================================================================
// Safe recursive-descent math expression parser (zero eval / zero script engine)
// ============================================================================
class ExprParser
{
public:
    explicit ExprParser(const QString &input) : mSrc(input) {}

    bool parse(double *outVal, QString *errOut)
    {
        mPos = 0;
        mDepth = 0;
        mError.clear();
        skipWs();
        if (mPos >= mSrc.size()) {
            if (errOut) *errOut = QStringLiteral("Пустое математическое выражение.");
            return false;
        }
        const double v = parseAddSub();
        if (!mError.isEmpty()) {
            if (errOut) *errOut = mError;
            return false;
        }
        skipWs();
        if (mPos < mSrc.size()) {
            if (errOut) {
                *errOut = QStringLiteral("Неожиданный символ '%1' в позиции %2.")
                              .arg(mSrc.mid(mPos, 8))
                              .arg(mPos + 1);
            }
            return false;
        }
        if (!std::isfinite(v)) {
            if (errOut) *errOut = QStringLiteral("Результат вычисления не является конечным числом (NaN/Inf).");
            return false;
        }
        if (outVal) *outVal = v;
        return true;
    }

private:
    QString mSrc;
    int mPos = 0;
    int mDepth = 0;
    QString mError;

    void skipWs()
    {
        while (mPos < mSrc.size() && mSrc.at(mPos).isSpace()) {
            ++mPos;
        }
    }

    bool match(const QString &lit)
    {
        skipWs();
        if (mSrc.mid(mPos, lit.size()) == lit) {
            mPos += lit.size();
            return true;
        }
        return false;
    }

    QChar peek()
    {
        skipWs();
        return (mPos < mSrc.size()) ? mSrc.at(mPos) : QChar();
    }

    double parseAddSub()
    {
        double lhs = parseMulDiv();
        while (mError.isEmpty()) {
            const QChar c = peek();
            if (c == QChar('+')) {
                ++mPos;
                lhs += parseMulDiv();
            } else if (c == QChar('-') || c == QChar(0x2212)) {
                ++mPos;
                lhs -= parseMulDiv();
            } else {
                break;
            }
        }
        return lhs;
    }

    double parseMulDiv()
    {
        double lhs = parseUnary();
        while (mError.isEmpty()) {
            const QChar c = peek();
            if (c == QChar('*') || c == QChar(0x00D7)) {
                if (c == QChar('*') && mPos + 1 < mSrc.size() && mSrc.at(mPos + 1) == QChar('*')) {
                    break; // ** handled in parsePower
                }
                ++mPos;
                lhs *= parseUnary();
            } else if (c == QChar('/') || c == QChar(0x00F7)) {
                ++mPos;
                const double rhs = parseUnary();
                if (!mError.isEmpty()) return 0.0;
                if (std::fabs(rhs) < 1e-300) {
                    mError = QStringLiteral("Деление на ноль.");
                    return 0.0;
                }
                lhs /= rhs;
            } else if (c == QChar('%')) {
                ++mPos;
                const double rhs = parseUnary();
                if (!mError.isEmpty()) return 0.0;
                if (std::fabs(rhs) < 1e-300) {
                    mError = QStringLiteral("Остаток от деления на ноль.");
                    return 0.0;
                }
                lhs = std::fmod(lhs, rhs);
            } else {
                break;
            }
        }
        return lhs;
    }

    double parseUnary()
    {
        if (++mDepth > 64) {
            mError = QStringLiteral("Превышена глубина вложенности выражения.");
            return 0.0;
        }
        struct DepthGuard { int &d; ~DepthGuard() { --d; } } guard{mDepth};
        skipWs();
        if (mPos < mSrc.size()) {
            const QChar c = mSrc.at(mPos);
            if (c == QChar('+')) {
                ++mPos;
                return parseUnary();
            }
            if (c == QChar('-') || c == QChar(0x2212)) {
                ++mPos;
                return -parseUnary();
            }
        }
        return parsePower();
    }

    double parsePower()
    {
        if (++mDepth > 64) {
            mError = QStringLiteral("Превышена глубина вложенности выражения.");
            return 0.0;
        }
        struct DepthGuard { int &d; ~DepthGuard() { --d; } } guard{mDepth};
        double base = parsePrimary();
        if (!mError.isEmpty()) return 0.0;
        skipWs();
        if (match(QStringLiteral("**")) || match(QStringLiteral("^"))) {
            const double exp = parseUnary(); // right-associative, supports 2^-3
            if (!mError.isEmpty()) return 0.0;
            const double res = std::pow(base, exp);
            if (!std::isfinite(res)) {
                mError = QStringLiteral("Некорректное возведение в степень (%1 ^ %2).").arg(base).arg(exp);
                return 0.0;
            }
            return res;
        }
        return base;
    }

    double parsePrimary()
    {
        if (++mDepth > 64) {
            mError = QStringLiteral("Превышена глубина вложенности выражения.");
            return 0.0;
        }
        struct DepthGuard { int &d; ~DepthGuard() { --d; } } guard{mDepth};

        skipWs();
        if (mPos >= mSrc.size()) {
            mError = QStringLiteral("Неожиданный конец выражения.");
            return 0.0;
        }

        const QChar c = mSrc.at(mPos);
        if (c == QChar('(')) {
            ++mPos;
            const double v = parseAddSub();
            if (!mError.isEmpty()) return 0.0;
            if (!match(QStringLiteral(")"))) {
                mError = QStringLiteral("Отсутствует закрывающая скобка ')'.");
                return 0.0;
            }
            return v;
        }

        if (c.isDigit() || c == QChar('.')) {
            return parseNumber();
        }

        if (c.isLetter() || c == QChar('_')) {
            return parseIdentifierOrCall();
        }

        mError = QStringLiteral("Недопустимый символ '%1' в позиции %2.").arg(c).arg(mPos + 1);
        return 0.0;
    }

    double parseNumber()
    {
        const int start = mPos;
        bool hasDot = false;
        while (mPos < mSrc.size()) {
            const QChar c = mSrc.at(mPos);
            if (c.isDigit()) {
                ++mPos;
            } else if (c == QChar('.') && !hasDot) {
                hasDot = true;
                ++mPos;
            } else {
                break;
            }
        }
        // Scientific notation: e.g. 1.5e-3, 2E6
        if (mPos < mSrc.size() && (mSrc.at(mPos) == QChar('e') || mSrc.at(mPos) == QChar('E'))) {
            int save = mPos;
            ++mPos;
            if (mPos < mSrc.size() && (mSrc.at(mPos) == QChar('+') || mSrc.at(mPos) == QChar('-'))) {
                ++mPos;
            }
            int expDigits = 0;
            while (mPos < mSrc.size() && mSrc.at(mPos).isDigit()) {
                ++mPos;
                ++expDigits;
            }
            if (expDigits == 0) {
                mPos = save;
            }
        }
        const QString numStr = mSrc.mid(start, mPos - start);
        bool ok = false;
        const double val = numStr.toDouble(&ok);
        if (!ok) {
            mError = QStringLiteral("Некорректное число '%1'.").arg(numStr);
            return 0.0;
        }
        return val;
    }

    double parseIdentifierOrCall()
    {
        const int start = mPos;
        while (mPos < mSrc.size() && (mSrc.at(mPos).isLetterOrNumber() || mSrc.at(mPos) == QChar('_'))) {
            ++mPos;
        }
        const QString ident = mSrc.mid(start, mPos - start).toLower();

        if (match(QStringLiteral("("))) {
            QVector<double> fnArgs;
            if (!match(QStringLiteral(")"))) {
                while (mError.isEmpty()) {
                    fnArgs.append(parseAddSub());
                    if (!mError.isEmpty()) return 0.0;
                    if (match(QStringLiteral(",")) || match(QStringLiteral(";"))) {
                        continue;
                    }
                    if (match(QStringLiteral(")"))) {
                        break;
                    }
                    mError = QStringLiteral("Ожидалась ',' или ')' в вызове функции %1().").arg(ident);
                    return 0.0;
                }
            }
            return evalFunction(ident, fnArgs);
        }

        // Constants
        if (ident == QStringLiteral("pi")) return kPi;
        if (ident == QStringLiteral("e")) return kEuler;
        if (ident == QStringLiteral("g")) return kGravity;
        if (ident == QStringLiteral("sqrt2")) return std::sqrt(2.0);
        if (ident == QStringLiteral("sqrt3")) return std::sqrt(3.0);

        mError = QStringLiteral("Неизвестная константа или переменная '%1'.").arg(ident);
        return 0.0;
    }

    double evalFunction(const QString &fn, const QVector<double> &a)
    {
        auto needArgs = [&](int n) -> bool {
            if (a.size() != n) {
                mError = QStringLiteral("Функция %1() требует %2 аргум., передано %3.").arg(fn).arg(n).arg(a.size());
                return false;
            }
            return true;
        };

        if (fn == QStringLiteral("sqrt")) {
            if (!needArgs(1)) return 0.0;
            if (a[0] < 0.0) { mError = QStringLiteral("sqrt() от отрицательного числа."); return 0.0; }
            return std::sqrt(a[0]);
        }
        if (fn == QStringLiteral("cbrt")) { return needArgs(1) ? std::cbrt(a[0]) : 0.0; }
        if (fn == QStringLiteral("abs")) { return needArgs(1) ? std::fabs(a[0]) : 0.0; }
        if (fn == QStringLiteral("sin")) { return needArgs(1) ? std::sin(a[0]) : 0.0; }
        if (fn == QStringLiteral("cos")) { return needArgs(1) ? std::cos(a[0]) : 0.0; }
        if (fn == QStringLiteral("tan") || fn == QStringLiteral("tg")) { return needArgs(1) ? std::tan(a[0]) : 0.0; }
        if (fn == QStringLiteral("sind")) { return needArgs(1) ? std::sin(a[0] * kPi / 180.0) : 0.0; }
        if (fn == QStringLiteral("cosd")) { return needArgs(1) ? std::cos(a[0] * kPi / 180.0) : 0.0; }
        if (fn == QStringLiteral("tand")) { return needArgs(1) ? std::tan(a[0] * kPi / 180.0) : 0.0; }
        if (fn == QStringLiteral("asin")) { return needArgs(1) ? std::asin(a[0]) : 0.0; }
        if (fn == QStringLiteral("acos")) { return needArgs(1) ? std::acos(a[0]) : 0.0; }
        if (fn == QStringLiteral("atan")) { return needArgs(1) ? std::atan(a[0]) : 0.0; }
        if (fn == QStringLiteral("atan2")) { return needArgs(2) ? std::atan2(a[0], a[1]) : 0.0; }
        if (fn == QStringLiteral("hypot")) { return needArgs(2) ? std::hypot(a[0], a[1]) : 0.0; }
        if (fn == QStringLiteral("sinh")) { return needArgs(1) ? std::sinh(a[0]) : 0.0; }
        if (fn == QStringLiteral("cosh")) { return needArgs(1) ? std::cosh(a[0]) : 0.0; }
        if (fn == QStringLiteral("tanh")) { return needArgs(1) ? std::tanh(a[0]) : 0.0; }
        if (fn == QStringLiteral("ln")) {
            if (!needArgs(1)) return 0.0;
            if (a[0] <= 0.0) { mError = QStringLiteral("ln() от неположительного числа."); return 0.0; }
            return std::log(a[0]);
        }
        if (fn == QStringLiteral("log") || fn == QStringLiteral("log10")) {
            if (!needArgs(1)) return 0.0;
            if (a[0] <= 0.0) { mError = QStringLiteral("log10() от неположительного числа."); return 0.0; }
            return std::log10(a[0]);
        }
        if (fn == QStringLiteral("log2")) {
            if (!needArgs(1)) return 0.0;
            if (a[0] <= 0.0) { mError = QStringLiteral("log2() от неположительного числа."); return 0.0; }
            return std::log2(a[0]);
        }
        if (fn == QStringLiteral("exp")) { return needArgs(1) ? std::exp(a[0]) : 0.0; }
        if (fn == QStringLiteral("ceil")) { return needArgs(1) ? std::ceil(a[0]) : 0.0; }
        if (fn == QStringLiteral("floor")) { return needArgs(1) ? std::floor(a[0]) : 0.0; }
        if (fn == QStringLiteral("trunc")) { return needArgs(1) ? std::trunc(a[0]) : 0.0; }
        if (fn == QStringLiteral("deg")) { return needArgs(1) ? (a[0] * 180.0 / kPi) : 0.0; }
        if (fn == QStringLiteral("rad")) { return needArgs(1) ? (a[0] * kPi / 180.0) : 0.0; }
        if (fn == QStringLiteral("pow")) { return needArgs(2) ? std::pow(a[0], a[1]) : 0.0; }
        if (fn == QStringLiteral("round")) {
            if (a.size() == 1) return std::round(a[0]);
            if (a.size() == 2) return roundToDecimals(a[0], static_cast<int>(std::llround(a[1])));
            mError = QStringLiteral("round() принимает 1 или 2 аргумента.");
            return 0.0;
        }
        if (fn == QStringLiteral("min") || fn == QStringLiteral("max") ||
            fn == QStringLiteral("sum") || fn == QStringLiteral("avg")) {
            if (a.isEmpty()) {
                mError = QStringLiteral("Функция %1() требует хотя бы 1 аргумент.").arg(fn);
                return 0.0;
            }
            if (fn == QStringLiteral("min")) return *std::min_element(a.cbegin(), a.cend());
            if (fn == QStringLiteral("max")) return *std::max_element(a.cbegin(), a.cend());
            double s = 0.0;
            for (double v : a) s += v;
            return (fn == QStringLiteral("avg")) ? (s / a.size()) : s;
        }

        mError = QStringLiteral("Неизвестная функция '%1()'.").arg(fn);
        return 0.0;
    }
};

// ============================================================================
// Unit conversion registry (Russian + English engineering units)
// ============================================================================
struct UnitSpec {
    const char *dimension; // "power", "energy", "pressure", "flow", "length", "area", "volume", "mass", "force", "velocity"
    double toBase;         // multiply by toBase to get SI base
};

QString normalizeUnitKey(QString u)
{
    u = u.trimmed().toLower();
    u.replace(QStringLiteral("²"), QStringLiteral("2"));
    u.replace(QStringLiteral("³"), QStringLiteral("3"));
    u.replace(QStringLiteral("·"), QStringLiteral("*"));
    u.replace(QStringLiteral("°"), QString());
    u.remove(QChar(' '));
    u.remove(QChar('.'));
    return u;
}

bool lookupLinearUnit(const QString &raw, UnitSpec *out)
{
    static const QHash<QString, UnitSpec> kUnits = {
        // Power / thermal power (base: W)
        {QStringLiteral("вт"), {"power", 1.0}},
        {QStringLiteral("w"), {"power", 1.0}},
        {QStringLiteral("watt"), {"power", 1.0}},
        {QStringLiteral("квт"), {"power", 1e3}},
        {QStringLiteral("kw"), {"power", 1e3}},
        {QStringLiteral("мвт"), {"power", 1e6}},
        {QStringLiteral("mw"), {"power", 1e6}},
        {QStringLiteral("ккал/ч"), {"power", 1.163}},
        {QStringLiteral("kcal/h"), {"power", 1.163}},
        {QStringLiteral("гкал/ч"), {"power", 1163000.0}},
        {QStringLiteral("gcal/h"), {"power", 1163000.0}},
        {QStringLiteral("лс"), {"power", 735.49875}},
        {QStringLiteral("hp"), {"power", 735.49875}},
        {QStringLiteral("btu/h"), {"power", 0.29307107}},

        // Energy (base: J)
        {QStringLiteral("дж"), {"energy", 1.0}},
        {QStringLiteral("j"), {"energy", 1.0}},
        {QStringLiteral("кдж"), {"energy", 1e3}},
        {QStringLiteral("kj"), {"energy", 1e3}},
        {QStringLiteral("мдж"), {"energy", 1e6}},
        {QStringLiteral("mj"), {"energy", 1e6}},
        {QStringLiteral("квт*ч"), {"energy", 3.6e6}},
        {QStringLiteral("квтч"), {"energy", 3.6e6}},
        {QStringLiteral("kwh"), {"energy", 3.6e6}},
        {QStringLiteral("мвт*ч"), {"energy", 3.6e9}},
        {QStringLiteral("мвтч"), {"energy", 3.6e9}},
        {QStringLiteral("mwh"), {"energy", 3.6e9}},
        {QStringLiteral("ккал"), {"energy", 4186.8}},
        {QStringLiteral("kcal"), {"energy", 4186.8}},
        {QStringLiteral("гкал"), {"energy", 4.1868e9}},
        {QStringLiteral("gcal"), {"energy", 4.1868e9}},

        // Pressure (base: Pa)
        {QStringLiteral("па"), {"pressure", 1.0}},
        {QStringLiteral("pa"), {"pressure", 1.0}},
        {QStringLiteral("кпа"), {"pressure", 1e3}},
        {QStringLiteral("kpa"), {"pressure", 1e3}},
        {QStringLiteral("мпа"), {"pressure", 1e6}},
        {QStringLiteral("mpa"), {"pressure", 1e6}},
        {QStringLiteral("бар"), {"pressure", 1e5}},
        {QStringLiteral("bar"), {"pressure", 1e5}},
        {QStringLiteral("атм"), {"pressure", 101325.0}},
        {QStringLiteral("atm"), {"pressure", 101325.0}},
        {QStringLiteral("ат"), {"pressure", 98066.5}},
        {QStringLiteral("at"), {"pressure", 98066.5}},
        {QStringLiteral("кгс/см2"), {"pressure", 98066.5}},
        {QStringLiteral("kgf/cm2"), {"pressure", 98066.5}},
        {QStringLiteral("кгс/м2"), {"pressure", 9.80665}},
        {QStringLiteral("ммводст"), {"pressure", 9.80665}},
        {QStringLiteral("ммвст"), {"pressure", 9.80665}},
        {QStringLiteral("mmh2o"), {"pressure", 9.80665}},
        {QStringLiteral("мводст"), {"pressure", 9806.65}},
        {QStringLiteral("мвст"), {"pressure", 9806.65}},
        {QStringLiteral("mh2o"), {"pressure", 9806.65}},
        {QStringLiteral("ммртст"), {"pressure", 133.322368}},
        {QStringLiteral("mmhg"), {"pressure", 133.322368}},
        {QStringLiteral("torr"), {"pressure", 133.322368}},
        {QStringLiteral("psi"), {"pressure", 6894.75729}},

        // Volumetric flow (base: m3/s)
        {QStringLiteral("м3/с"), {"flow", 1.0}},
        {QStringLiteral("m3/s"), {"flow", 1.0}},
        {QStringLiteral("м3/ч"), {"flow", 1.0 / 3600.0}},
        {QStringLiteral("m3/h"), {"flow", 1.0 / 3600.0}},
        {QStringLiteral("м3/сут"), {"flow", 1.0 / 86400.0}},
        {QStringLiteral("m3/d"), {"flow", 1.0 / 86400.0}},
        {QStringLiteral("m3/day"), {"flow", 1.0 / 86400.0}},
        {QStringLiteral("л/с"), {"flow", 1e-3}},
        {QStringLiteral("l/s"), {"flow", 1e-3}},
        {QStringLiteral("л/мин"), {"flow", 1e-3 / 60.0}},
        {QStringLiteral("l/min"), {"flow", 1e-3 / 60.0}},
        {QStringLiteral("л/ч"), {"flow", 1e-3 / 3600.0}},
        {QStringLiteral("l/h"), {"flow", 1e-3 / 3600.0}},

        // Length (base: m)
        {QStringLiteral("мм"), {"length", 1e-3}},
        {QStringLiteral("mm"), {"length", 1e-3}},
        {QStringLiteral("см"), {"length", 1e-2}},
        {QStringLiteral("cm"), {"length", 1e-2}},
        {QStringLiteral("дм"), {"length", 0.1}},
        {QStringLiteral("dm"), {"length", 0.1}},
        {QStringLiteral("м"), {"length", 1.0}},
        {QStringLiteral("m"), {"length", 1.0}},
        {QStringLiteral("км"), {"length", 1e3}},
        {QStringLiteral("km"), {"length", 1e3}},
        {QStringLiteral("дюйм"), {"length", 0.0254}},
        {QStringLiteral("in"), {"length", 0.0254}},
        {QStringLiteral("inch"), {"length", 0.0254}},
        {QStringLiteral("фут"), {"length", 0.3048}},
        {QStringLiteral("ft"), {"length", 0.3048}},

        // Area (base: m2)
        {QStringLiteral("мм2"), {"area", 1e-6}},
        {QStringLiteral("mm2"), {"area", 1e-6}},
        {QStringLiteral("см2"), {"area", 1e-4}},
        {QStringLiteral("cm2"), {"area", 1e-4}},
        {QStringLiteral("м2"), {"area", 1.0}},
        {QStringLiteral("m2"), {"area", 1.0}},
        {QStringLiteral("сотка"), {"area", 100.0}},
        {QStringLiteral("га"), {"area", 1e4}},
        {QStringLiteral("ha"), {"area", 1e4}},
        {QStringLiteral("км2"), {"area", 1e6}},
        {QStringLiteral("km2"), {"area", 1e6}},

        // Volume (base: m3)
        {QStringLiteral("мм3"), {"volume", 1e-9}},
        {QStringLiteral("mm3"), {"volume", 1e-9}},
        {QStringLiteral("см3"), {"volume", 1e-6}},
        {QStringLiteral("cm3"), {"volume", 1e-6}},
        {QStringLiteral("мл"), {"volume", 1e-6}},
        {QStringLiteral("ml"), {"volume", 1e-6}},
        {QStringLiteral("дм3"), {"volume", 1e-3}},
        {QStringLiteral("dm3"), {"volume", 1e-3}},
        {QStringLiteral("л"), {"volume", 1e-3}},
        {QStringLiteral("l"), {"volume", 1e-3}},
        {QStringLiteral("м3"), {"volume", 1.0}},
        {QStringLiteral("m3"), {"volume", 1.0}},

        // Mass (base: kg)
        {QStringLiteral("мг"), {"mass", 1e-6}},
        {QStringLiteral("mg"), {"mass", 1e-6}},
        {QStringLiteral("г"), {"mass", 1e-3}},
        {QStringLiteral("g"), {"mass", 1e-3}},
        {QStringLiteral("кг"), {"mass", 1.0}},
        {QStringLiteral("kg"), {"mass", 1.0}},
        {QStringLiteral("ц"), {"mass", 100.0}},
        {QStringLiteral("т"), {"mass", 1e3}},
        {QStringLiteral("t"), {"mass", 1e3}},
        {QStringLiteral("ton"), {"mass", 1e3}},
        {QStringLiteral("фунт"), {"mass", 0.45359237}},
        {QStringLiteral("lb"), {"mass", 0.45359237}},

        // Force (base: N)
        {QStringLiteral("н"), {"force", 1.0}},
        {QStringLiteral("n"), {"force", 1.0}},
        {QStringLiteral("кн"), {"force", 1e3}},
        {QStringLiteral("kn"), {"force", 1e3}},
        {QStringLiteral("мн"), {"force", 1e6}},
        {QStringLiteral("mn"), {"force", 1e6}},
        {QStringLiteral("кгс"), {"force", 9.80665}},
        {QStringLiteral("kgf"), {"force", 9.80665}},
        {QStringLiteral("тс"), {"force", 9806.65}},
        {QStringLiteral("tf"), {"force", 9806.65}},

        // Velocity (base: m/s)
        {QStringLiteral("м/с"), {"velocity", 1.0}},
        {QStringLiteral("m/s"), {"velocity", 1.0}},
        {QStringLiteral("км/ч"), {"velocity", 1.0 / 3.6}},
        {QStringLiteral("km/h"), {"velocity", 1.0 / 3.6}},
        {QStringLiteral("мм/с"), {"velocity", 1e-3}},
        {QStringLiteral("mm/s"), {"velocity", 1e-3}}
    };

    const QString k = normalizeUnitKey(raw);
    auto it = kUnits.constFind(k);
    if (it == kUnits.cend()) return false;
    if (out) *out = it.value();
    return true;
}

int detectTemperatureScale(const QString &raw)
{
    const QString k = normalizeUnitKey(raw);
    if (k == QStringLiteral("c") || k == QStringLiteral("с") || k == QStringLiteral("celsius")) return 1;
    if (k == QStringLiteral("k") || k == QStringLiteral("к") || k == QStringLiteral("kelvin")) return 2;
    if (k == QStringLiteral("f") || k == QStringLiteral("fahrenheit")) return 3;
    return 0;
}

// ============================================================================
// Curated RF Normative Registry (high-frequency superseded GOST/SP/SNiP/SanPiN/PP)
// ============================================================================
struct OutdatedNormEntry {
    QString key;         // normalized key, e.g. "ГОСТ Р 21.1101-2013"
    QString replacement; // current active edition
    QString note;        // brief explanation
};

QString normalizeNormKey(QString s)
{
    s = s.trimmed();
    s.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
    s.replace(QChar(0x2013), QChar('-'));
    s.replace(QChar(0x2014), QChar('-'));
    s.remove(QChar('*'));
    s = s.toUpper();
    // Normalize "ПОСТАНОВЛЕНИЕ ПРАВИТЕЛЬСТВА РФ № 1521" -> "ПП РФ 1521"
    s.replace(QRegularExpression(QStringLiteral("^ПОСТАНОВЛЕНИ[ЕЯЮ]\\s+ПРАВИТЕЛЬСТВА\\s+РФ\\s*№?\\s*")),
              QStringLiteral("ПП РФ "));
    s.replace(QRegularExpression(QStringLiteral("^ПП\\s*РФ\\s*№\\s*")), QStringLiteral("ПП РФ "));
    // Normalize "ФЕДЕРАЛЬНЫЙ ЗАКОН № 384-ФЗ" -> "ФЗ 384"
    s.replace(QRegularExpression(QStringLiteral("^ФЕДЕРАЛЬН(?:ЫЙ|ОГО)\\s+ЗАКОН(?:А)?\\s*№?\\s*")),
              QStringLiteral("ФЗ "));
    s.replace(QRegularExpression(QStringLiteral("^ФЗ\\s*№\\s*")), QStringLiteral("ФЗ "));
    // Normalize Russian/Latin homoglyphs in standard prefixes
    s.replace(QStringLiteral("GOST"), QStringLiteral("ГОСТ"));
    s.replace(QStringLiteral("SNIP"), QStringLiteral("СНИП"));
    s.replace(QStringLiteral("СНИП"), QStringLiteral("СНИП"));
    s.replace(QStringLiteral("ГОСТ Р "), QStringLiteral("ГОСТ Р "));
    return s.trimmed();
}

const QHash<QString, OutdatedNormEntry> &outdatedNormRegistry()
{
    static const QHash<QString, OutdatedNormEntry> reg = []() {
        const QList<OutdatedNormEntry> list = {
            // СПДС / ЕСКД
            {"ГОСТ Р 21.1101-2013", "ГОСТ Р 21.101-2020", "Отменён с 01.01.2021 — основные требования к ПД и РД"},
            {"ГОСТ Р 21.1101-2009", "ГОСТ Р 21.101-2020", "Устаревшая редакция СПДС"},
            {"ГОСТ 21.1101-2013",   "ГОСТ Р 21.101-2020", "В РФ действует ГОСТ Р 21.101-2020"},
            {"ГОСТ 21.101-97",      "ГОСТ Р 21.101-2020", "Отменённый стандарт СПДС"},
            {"ГОСТ 21.110-95",      "ГОСТ 21.110-2013",   "Спецификация оборудования, изделий и материалов"},
            {"ГОСТ 21.501-93",      "ГОСТ 21.501-2018",   "Правила выполнения РД АР и КР"},
            {"ГОСТ 21.501-2011",    "ГОСТ 21.501-2018",   "Заменён на ГОСТ 21.501-2018"},
            {"ГОСТ 21.508-93",      "ГОСТ 21.508-2020",   "Правила выполнения РД генеральных планов"},
            {"ГОСТ 21.602-2003",    "ГОСТ 21.602-2016",   "Правила выполнения РД ОВиК"},
            {"ГОСТ 21.601-79",      "ГОСТ 21.601-2011",   "Правила выполнения РД ВК"},
            {"ГОСТ 21.613-88",      "ГОСТ 21.613-2014",   "Правила выполнения РД силового электрооборудования"},
            {"ГОСТ 21.608-84",      "ГОСТ 21.608-2014",   "Правила выполнения РД внутреннего электроосвещения"},
            {"ГОСТ 21.204-93",      "ГОСТ 21.204-2020",   "Условные графические обозначения на генпланах"},
            {"ГОСТ 2.105-95",       "ГОСТ 2.105-2019",    "Общие требования к текстовым документам"},
            {"ГОСТ 2.104-2006",     "ГОСТ Р 2.104-2023",  "Основные надписи ЕСКД"},
            {"ГОСТ 2.106-96",       "ГОСТ 2.106-2019",    "Текстовые документы ЕСКД"},

            // Пожарная безопасность
            {"СП 5.13130.2009",     "СП 484.1311500.2020 / СП 485.1311500.2020 / СП 486.1311500.2020",
                                    "Отменён с 01.03.2021 и разделён на 3 отдельных свода правил (СПС, АУПТ, перечень зданий)"},
            {"СП 1.13130.2009",     "СП 1.13130.2020",    "Эвакуационные пути и выходы"},
            {"СП 2.13130.2012",     "СП 2.13130.2020",    "Обеспечение огнестойкости объектов защиты"},
            {"СП 4.13130.2009",     "СП 4.13130.2013",    "Ограничение распространения пожара (действует редакция 2013 с Изм. 1–4)"},
            {"СП 6.13130.2013",     "СП 6.13130.2021",    "Электроустановки систем противопожарной защиты"},
            {"СП 7.13130.2009",     "СП 7.13130.2013",    "ОВиК — требования пожарной безопасности"},
            {"СП 8.13130.2009",     "СП 8.13130.2020",    "Наружное противопожарное водоснабжение"},
            {"СП 10.13130.2009",    "СП 10.13130.2020",   "Внутренний противопожарный водопровод"},
            {"НПБ 88-2001",         "СП 484/485/486.1311500.2020", "Давно отменённые нормы пожарной безопасности"},
            {"НПБ 110-03",          "СП 486.1311500.2020", "Перечень зданий и сооружений, подлежащих защите АУПТ/АУПС"},

            // ОВиК, ВК, Тепловые сети
            {"СНИП 2.04.05-91",     "СП 60.13330.2020",   "Отопление, вентиляция и кондиционирование воздуха"},
            {"СНИП 41-01-2003",     "СП 60.13330.2020",   "Отопление, вентиляция и кондиционирование"},
            {"СП 60.13330.2012",    "СП 60.13330.2020",   "Заменён на СП 60.13330.2020"},
            {"СП 60.13330.2016",    "СП 60.13330.2020",   "Заменён на СП 60.13330.2020"},
            {"СНИП 2.04.01-85",     "СП 30.13330.2020",   "Внутренний водопровод и канализация зданий"},
            {"СП 30.13330.2012",    "СП 30.13330.2020",   "Заменён на СП 30.13330.2020"},
            {"СП 30.13330.2016",    "СП 30.13330.2020",   "Заменён на СП 30.13330.2020"},
            {"СНИП 2.04.02-84",     "СП 31.13330.2021",   "Водоснабжение. Наружные сети и сооружения"},
            {"СП 31.13330.2012",    "СП 31.13330.2021",   "Заменён на СП 31.13330.2021"},
            {"СНИП 2.04.03-85",     "СП 32.13330.2018",   "Канализация. Наружные сети и сооружения"},
            {"СП 32.13330.2012",    "СП 32.13330.2018",   "Заменён на СП 32.13330.2018"},
            {"СНИП 41-02-2003",     "СП 124.13330.2012",  "Тепловые сети"},
            {"СНИП 3.05.01-85",     "СП 73.13330.2016",   "Внутренние санитарно-технические системы"},
            {"СНИП 3.05.04-85",     "СП 129.13330.2019",  "Наружные сети водоснабжения и канализации"},

            // Конструкции, нагрузки, климатология, теплозащита
            {"СНИП 2.01.07-85",     "СП 20.13330.2016",   "Нагрузки и воздействия"},
            {"СП 20.13330.2011",    "СП 20.13330.2016",   "Заменён на СП 20.13330.2016"},
            {"СНИП 2.02.01-83",     "СП 22.13330.2016",   "Основания зданий и сооружений"},
            {"СП 22.13330.2011",    "СП 22.13330.2016",   "Заменён на СП 22.13330.2016"},
            {"СНИП 2.03.01-84",     "СП 63.13330.2018",   "Бетонные и железобетонные конструкции"},
            {"СНИП 52-01-2003",     "СП 63.13330.2018",   "Бетонные и железобетонные конструкции"},
            {"СП 63.13330.2012",    "СП 63.13330.2018",   "Заменён на СП 63.13330.2018"},
            {"СНИП II-23-81",       "СП 16.13330.2017",   "Стальные конструкции"},
            {"СП 16.13330.2011",    "СП 16.13330.2017",   "Заменён на СП 16.13330.2017"},
            {"СНИП II-7-81",        "СП 14.13330.2018",   "Строительство в сейсмических районах"},
            {"СНИП 23-02-2003",     "СП 50.13330.2024",   "Тепловая защита зданий"},
            {"СП 50.13330.2012",    "СП 50.13330.2024",   "Заменён на СП 50.13330.2024"},
            {"СНИП 23-01-99",       "СП 131.13330.2020",  "Строительная климатология"},
            {"СП 131.13330.2012",   "СП 131.13330.2020",  "Заменён на СП 131.13330.2020"},
            {"СП 131.13330.2018",   "СП 131.13330.2020",  "Заменён на СП 131.13330.2020"},
            {"СНИП 23-05-95",       "СП 52.13330.2016",   "Естественное и искусственное освещение"},
            {"СП 52.13330.2011",    "СП 52.13330.2016",   "Заменён на СП 52.13330.2016"},

            // Архитектура, генплан, дороги, МГН, ПОС, электрика
            {"СНИП 2.07.01-89",     "СП 42.13330.2016",   "Градостроительство"},
            {"СП 42.13330.2011",    "СП 42.13330.2016",   "Заменён на СП 42.13330.2016"},
            {"СНИП 2.08.01-89",     "СП 54.13330.2022",   "Жилые здания"},
            {"СНИП 31-01-2003",     "СП 54.13330.2022",   "Здания жилые многоквартирные"},
            {"СП 54.13330.2011",    "СП 54.13330.2022",   "Заменён на СП 54.13330.2022"},
            {"СП 54.13330.2016",    "СП 54.13330.2022",   "Заменён на СП 54.13330.2022"},
            {"СНИП 2.08.02-89",     "СП 118.13330.2022",  "Общественные здания и сооружения"},
            {"СНИП 31-05-2003",     "СП 118.13330.2022",  "Общественные здания административного назначения"},
            {"СНИП 31-06-2009",     "СП 118.13330.2022",  "Общественные здания и сооружения"},
            {"СП 118.13330.2012",   "СП 118.13330.2022",  "Заменён на СП 118.13330.2022"},
            {"СНИП 31-03-2001",     "СП 56.13330.2021",   "Производственные здания"},
            {"СНИП 35-01-2001",     "СП 59.13330.2020",   "Доступность зданий и сооружений для МГН"},
            {"СП 59.13330.2012",    "СП 59.13330.2020",   "Заменён на СП 59.13330.2020"},
            {"СП 59.13330.2016",    "СП 59.13330.2020",   "Заменён на СП 59.13330.2020"},
            {"СНИП 12-01-2004",     "СП 48.13330.2019",   "Организация строительства (ПОС)"},
            {"СП 48.13330.2011",    "СП 48.13330.2019",   "Заменён на СП 48.13330.2019"},
            {"СНИП 21-01-97",       "ФЗ № 123-ФЗ и СП 1/2/4.13130", "Пожарная безопасность зданий и сооружений"},
            {"СНИП 2.05.02-85",     "СП 34.13330.2021",   "Автомобильные дороги"},
            {"СП 34.13330.2012",    "СП 34.13330.2021",   "Заменён на СП 34.13330.2021"},
            {"СП 31-110-2003",      "СП 256.1325800.2016","Электроустановки жилых и общественных зданий"},
            {"СНИП 3.05.06-85",     "СП 76.13330.2016",   "Электротехнические устройства"},

            // СанПиН и Постановления РФ
            {"САНПИН 2.1.2.2645-10","СанПиН 1.2.3685-21 и СП 2.1.3678-20", "Отменён с 2021 года"},
            {"САНПИН 2.2.4.548-96", "СанПиН 1.2.3685-21", "Гигиенические нормативы микроклимата"},
            {"ПП РФ 1521",          "ПП РФ № 815 / Реестр требований (ФЗ № 384-ФЗ ред. 2024)",
                                    "Перечень национальных стандартов ПП РФ № 1521 утратил силу"},
            {"ПП РФ 985",           "ПП РФ № 815 / Реестр требований (ФЗ № 384-ФЗ ред. 2024)",
                                    "ПП РФ № 985 заменено и в дальнейшем отменено в пользу Реестра требований"}
        };

        QHash<QString, OutdatedNormEntry> map;
        for (const auto &e : list) {
            map.insert(normalizeNormKey(e.key), e);
        }
        return map;
    }();
    return reg;
}

// ============================================================================
// Diff helpers (bounded LCS + structured spreadsheet & DWG diffs)
// ============================================================================
struct TextDiffOp {
    char kind = '='; // '=', '+', '-'
    int lineOld = 0; // 1-based
    int lineNew = 0; // 1-based
    QString text;
};

QStringList splitNormalizedLines(const QString &content)
{
    QString s = content;
    s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    s.replace(QChar('\r'), QChar('\n'));
    const QStringList raw = s.split(QChar('\n'));
    QStringList out;
    out.reserve(raw.size());
    for (const QString &line : raw) {
        const QString t = line.trimmed();
        if (!t.isEmpty()) out.append(t);
    }
    return out;
}

QVector<TextDiffOp> computeLineDiff(const QStringList &oldLines, const QStringList &newLines)
{
    // Strip common prefix and suffix first (dramatically reduces DP matrix size on real documents!)
    int prefix = 0;
    const int minLen = qMin(oldLines.size(), newLines.size());
    while (prefix < minLen && oldLines[prefix] == newLines[prefix]) {
        ++prefix;
    }
    int suffix = 0;
    while (suffix < (minLen - prefix) &&
           oldLines[oldLines.size() - 1 - suffix] == newLines[newLines.size() - 1 - suffix]) {
        ++suffix;
    }

    const int n = oldLines.size() - prefix - suffix;
    const int m = newLines.size() - prefix - suffix;

    QVector<TextDiffOp> ops;
    ops.reserve(oldLines.size() + newLines.size());

    for (int i = 0; i < prefix; ++i) {
        ops.append({'=', i + 1, i + 1, oldLines[i]});
    }

    if (n == 0 && m == 0) {
        // identical
    } else if (static_cast<qint64>(n) * static_cast<qint64>(m) <= 2500000LL) {
        // Classic DP LCS on middle window
        std::vector<int> dp(static_cast<size_t>(n + 1) * static_cast<size_t>(m + 1), 0);
        auto at = [m](int i, int j) -> size_t {
            return static_cast<size_t>(i) * static_cast<size_t>(m + 1) + static_cast<size_t>(j);
        };
        for (int i = n - 1; i >= 0; --i) {
            for (int j = m - 1; j >= 0; --j) {
                if (oldLines[prefix + i] == newLines[prefix + j]) {
                    dp[at(i, j)] = dp[at(i + 1, j + 1)] + 1;
                } else {
                    dp[at(i, j)] = std::max(dp[at(i + 1, j)], dp[at(i, j + 1)]);
                }
            }
        }
        int i = 0, j = 0;
        while (i < n && j < m) {
            if (oldLines[prefix + i] == newLines[prefix + j]) {
                ops.append({'=', prefix + i + 1, prefix + j + 1, oldLines[prefix + i]});
                ++i;
                ++j;
            } else if (dp[at(i + 1, j)] >= dp[at(i, j + 1)]) {
                ops.append({'-', prefix + i + 1, 0, oldLines[prefix + i]});
                ++i;
            } else {
                ops.append({'+', 0, prefix + j + 1, newLines[prefix + j]});
                ++j;
            }
        }
        while (i < n) {
            ops.append({'-', prefix + i + 1, 0, oldLines[prefix + i]});
            ++i;
        }
        while (j < m) {
            ops.append({'+', 0, prefix + j + 1, newLines[prefix + j]});
            ++j;
        }
    } else {
        // Fast linear multiset fallback for very large files (> ~1500x1500 differing lines)
        QHash<QString, int> newCounts;
        for (int j = 0; j < m; ++j) newCounts[newLines[prefix + j]]++;
        QHash<QString, int> oldCounts;
        for (int i = 0; i < n; ++i) oldCounts[oldLines[prefix + i]]++;

        for (int i = 0; i < n; ++i) {
            const QString &ln = oldLines[prefix + i];
            if (newCounts.value(ln) > 0) {
                newCounts[ln]--;
                ops.append({'=', prefix + i + 1, 0, ln});
            } else {
                ops.append({'-', prefix + i + 1, 0, ln});
            }
        }
        for (int j = 0; j < m; ++j) {
            const QString &ln = newLines[prefix + j];
            if (oldCounts.value(ln) > 0) {
                oldCounts[ln]--;
            } else {
                ops.append({'+', 0, prefix + j + 1, ln});
            }
        }
    }

    for (int k = 0; k < suffix; ++k) {
        const int oi = oldLines.size() - suffix + k;
        const int ni = newLines.size() - suffix + k;
        ops.append({'=', oi + 1, ni + 1, oldLines[oi]});
    }
    return ops;
}

QString flattenReadDocumentText(const QJsonObject &r)
{
    QStringList lines;
    // Plain text / fallback
    if (r.contains("text")) {
        lines << r.value("text").toString();
    } else if (r.contains("content")) {
        lines << r.value("content").toString();
    } else if (r.contains("text_preview")) {
        lines << r.value("text_preview").toString();
    }

    // DOCX: headers_footers + ordered_blocks (or paragraphs + tables)
    for (const QJsonValue &hf : r.value("headers_footers").toArray()) {
        const QString t = hf.toObject().value("text").toString().trimmed();
        if (!t.isEmpty()) lines << (QStringLiteral("[Колонтитул] ") + t);
    }
    const QJsonArray orderedBlocks = r.value("ordered_blocks").toArray();
    if (!orderedBlocks.isEmpty()) {
        for (const QJsonValue &bv : orderedBlocks) {
            const QJsonObject bo = bv.toObject();
            const QString bType = bo.value("type").toString();
            if (bType == QLatin1String("paragraph")) {
                const QString t = bo.value("text").toString().trimmed();
                if (!t.isEmpty()) lines << t;
            } else if (bType == QLatin1String("table")) {
                for (const QJsonValue &rv : bo.value("rows").toArray()) {
                    QStringList cells;
                    for (const QJsonValue &cv : rv.toArray()) {
                        QString c = cv.toString();
                        c.replace(QChar('\n'), QChar(' '));
                        cells << c.trimmed();
                    }
                    const QString rowLine = cells.join(QStringLiteral(" | ")).trimmed();
                    if (!rowLine.isEmpty()) lines << rowLine;
                }
            }
        }
    } else {
        for (const QJsonValue &pv : r.value("paragraphs").toArray()) {
            const QString t = pv.toString().trimmed();
            if (!t.isEmpty()) lines << t;
        }
        const QJsonArray tables = r.value("tables").toArray();
        for (int ti = 0; ti < tables.size(); ++ti) {
            const QJsonArray tbl = tables.at(ti).toArray();
            for (const QJsonValue &rv : tbl) {
                QStringList cells;
                for (const QJsonValue &cv : rv.toArray()) {
                    QString c = cv.toString();
                    c.replace(QChar('\n'), QChar(' '));
                    cells << c.trimmed();
                }
                const QString rowLine = cells.join(QStringLiteral(" | ")).trimmed();
                if (!rowLine.isEmpty()) lines << rowLine;
            }
        }
    }

    // XLSX: sheets -> rows
    for (const QJsonValue &sv : r.value("sheets").toArray()) {
        const QJsonObject so = sv.toObject();
        lines << QStringLiteral("=== Лист: %1 ===").arg(so.value("name").toString());
        for (const QJsonValue &rv : so.value("rows").toArray()) {
            QStringList cells;
            for (const QJsonValue &cv : rv.toArray()) {
                cells << cv.toString().trimmed();
            }
            const QString rowLine = cells.join(QStringLiteral(" | ")).trimmed();
            if (!rowLine.isEmpty()) lines << rowLine;
        }
    }

    // PDF / Images: pages
    for (const QJsonValue &pg : r.value("pages").toArray()) {
        const QJsonObject po = pg.toObject();
        const QString t = po.value("text").toString().trimmed();
        if (!t.isEmpty()) {
            lines << QStringLiteral("--- Стр. %1 ---").arg(po.value("page").toInt(0));
            lines << t;
        }
    }

    return lines.join(QStringLiteral("\n"));
}

QMap<QString, QJsonArray> extractExcelSheetsFromReadResult(const QJsonObject &r)
{
    QMap<QString, QJsonArray> out;
    for (const QJsonValue &sv : r.value("sheets").toArray()) {
        const QJsonObject so = sv.toObject();
        out.insert(so.value("name").toString(QStringLiteral("Sheet1")), so.value("rows").toArray());
    }
    return out;
}

QString colIndexToLetters(int col0)
{
    QString res;
    int n = col0 + 1;
    while (n > 0) {
        int rem = (n - 1) % 26;
        res.prepend(QChar('A' + rem));
        n = (n - 1) / 26;
    }
    return res;
}

QJsonObject compareDwgFiles(const QString &oldPath,
                            const QString &newPath,
                            const QString &labelOld,
                            const QString &labelNew,
                            int maxDiffs)
{
    if (AiToolCancellation::isCancelled()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("Сравнение версий остановлено пользователем.")}};
    }
    const QJsonObject rOld = AiDwgEngine::inspectDwg(QJsonObject{
        {"file_path", oldPath},
        {"max_texts", 600},
        {"max_blocks", 400},
        {"include_quantities", true}
    });
    if (!rOld.value("ok").toBool()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("Ошибка чтения старого DWG (%1): %2")
                                                        .arg(labelOld, rOld.value("error").toString())}};
    }
    if (AiToolCancellation::isCancelled()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("Сравнение версий остановлено пользователем.")}};
    }
    const QJsonObject rNew = AiDwgEngine::inspectDwg(QJsonObject{
        {"file_path", newPath},
        {"max_texts", 600},
        {"max_blocks", 400},
        {"include_quantities", true}
    });
    if (!rNew.value("ok").toBool()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("Ошибка чтения нового DWG (%1): %2")
                                                        .arg(labelNew, rNew.value("error").toString())}};
    }

    const QJsonObject o = rOld.value("result").toObject();
    const QJsonObject n = rNew.value("result").toObject();

    // 1. Layers diff (entity counts, lengths, areas)
    QMap<QString, QJsonObject> oldLayers, newLayers;
    for (const QJsonValue &v : o.value("layers").toArray()) {
        const QJsonObject lo = v.toObject();
        oldLayers.insert(lo.value("name").toString(), lo);
    }
    for (const QJsonValue &v : n.value("layers").toArray()) {
        const QJsonObject lo = v.toObject();
        newLayers.insert(lo.value("name").toString(), lo);
    }
    QJsonArray layerDiffs;
    QSet<QString> allLayerNames;
    for (auto it = oldLayers.cbegin(); it != oldLayers.cend(); ++it) allLayerNames.insert(it.key());
    for (auto it = newLayers.cbegin(); it != newLayers.cend(); ++it) allLayerNames.insert(it.key());
    QStringList sortedLayerNames = allLayerNames.values();
    sortedLayerNames.sort();
    for (const QString &ln : sortedLayerNames) {
        const bool inOld = oldLayers.contains(ln);
        const bool inNew = newLayers.contains(ln);
        if (!inOld) {
            layerDiffs.append(QJsonObject{
                {"layer", ln}, {"change", "added"},
                {"entity_count_new", newLayers[ln].value("entity_count").toInt()},
                {"length_new", newLayers[ln].value("total_length").toDouble(0.0)}
            });
        } else if (!inNew) {
            layerDiffs.append(QJsonObject{
                {"layer", ln}, {"change", "removed"},
                {"entity_count_old", oldLayers[ln].value("entity_count").toInt()},
                {"length_old", oldLayers[ln].value("total_length").toDouble(0.0)}
            });
        } else {
            const int ecOld = oldLayers[ln].value("entity_count").toInt();
            const int ecNew = newLayers[ln].value("entity_count").toInt();
            const double lenOld = oldLayers[ln].value("total_length").toDouble(0.0);
            const double lenNew = newLayers[ln].value("total_length").toDouble(0.0);
            const double areaOld = oldLayers[ln].value("total_area").toDouble(0.0);
            const double areaNew = newLayers[ln].value("total_area").toDouble(0.0);
            if (ecOld != ecNew || std::fabs(lenOld - lenNew) > 0.01 || std::fabs(areaOld - areaNew) > 0.01) {
                layerDiffs.append(QJsonObject{
                    {"layer", ln},
                    {"change", "modified"},
                    {"entity_count_old", ecOld},
                    {"entity_count_new", ecNew},
                    {"entity_delta", ecNew - ecOld},
                    {"length_old", roundToDecimals(lenOld, 3)},
                    {"length_new", roundToDecimals(lenNew, 3)},
                    {"length_delta", roundToDecimals(lenNew - lenOld, 3)},
                    {"area_old", roundToDecimals(areaOld, 3)},
                    {"area_new", roundToDecimals(areaNew, 3)},
                    {"area_delta", roundToDecimals(areaNew - areaOld, 3)}
                });
            }
        }
    }

    // 2. Blocks summary count diff
    QMap<QString, int> oldBlocks, newBlocks;
    for (const QJsonValue &v : o.value("blocks_summary").toArray()) {
        const QJsonObject bo = v.toObject();
        oldBlocks[bo.value("block_and_layer").toString()] = bo.value("count").toInt();
    }
    for (const QJsonValue &v : n.value("blocks_summary").toArray()) {
        const QJsonObject bo = v.toObject();
        newBlocks[bo.value("block_and_layer").toString()] = bo.value("count").toInt();
    }
    QJsonArray blockDiffs;
    QSet<QString> allBlockKeys;
    for (auto it = oldBlocks.cbegin(); it != oldBlocks.cend(); ++it) allBlockKeys.insert(it.key());
    for (auto it = newBlocks.cbegin(); it != newBlocks.cend(); ++it) allBlockKeys.insert(it.key());
    QStringList sortedBlockKeys = allBlockKeys.values();
    sortedBlockKeys.sort();
    for (const QString &bk : sortedBlockKeys) {
        const int cOld = oldBlocks.value(bk, 0);
        const int cNew = newBlocks.value(bk, 0);
        if (cOld != cNew) {
            blockDiffs.append(QJsonObject{
                {"block_and_layer", bk},
                {"count_old", cOld},
                {"count_new", cNew},
                {"delta", cNew - cOld}
            });
        }
    }

    // 3. Title-block / attributed block attribute changes
    auto indexAttrBlocks = [](const QJsonArray &arr) -> QMap<QString, QJsonObject> {
        QMap<QString, int> seen;
        QMap<QString, QJsonObject> out;
        for (const QJsonValue &v : arr) {
            const QJsonObject bo = v.toObject();
            const QString baseKey = bo.value("block_name").toString() + QStringLiteral(" @ ") +
                                    bo.value("layout").toString();
            const int idx = seen[baseKey]++;
            const QString key = (idx == 0) ? baseKey : QStringLiteral("%1 #%2").arg(baseKey).arg(idx + 1);
            out.insert(key, bo.value("attributes").toObject());
        }
        return out;
    };
    const QMap<QString, QJsonObject> oldAttrBlocks = indexAttrBlocks(o.value("attributed_blocks").toArray());
    const QMap<QString, QJsonObject> newAttrBlocks = indexAttrBlocks(n.value("attributed_blocks").toArray());
    QJsonArray attributeDiffs;
    QSet<QString> allAttrKeys;
    for (auto it = oldAttrBlocks.cbegin(); it != oldAttrBlocks.cend(); ++it) allAttrKeys.insert(it.key());
    for (auto it = newAttrBlocks.cbegin(); it != newAttrBlocks.cend(); ++it) allAttrKeys.insert(it.key());
    for (const QString &bk : allAttrKeys) {
        const QJsonObject aOld = oldAttrBlocks.value(bk);
        const QJsonObject aNew = newAttrBlocks.value(bk);
        QSet<QString> tags;
        for (const QString &k : aOld.keys()) tags.insert(k);
        for (const QString &k : aNew.keys()) tags.insert(k);
        for (const QString &tag : tags) {
            const QString vOld = aOld.value(tag).toString();
            const QString vNew = aNew.value(tag).toString();
            if (vOld != vNew) {
                attributeDiffs.append(QJsonObject{
                    {"block", bk},
                    {"tag", tag},
                    {"old_value", vOld},
                    {"new_value", vNew}
                });
            }
        }
    }

    // 4. Texts & MLeaders multiset diff
    auto collectTexts = [](const QJsonObject &obj) -> QMap<QString, int> {
        QMap<QString, int> m;
        for (const QJsonValue &v : obj.value("texts").toArray()) {
            const QString t = v.toObject().value("text").toString().trimmed();
            if (!t.isEmpty()) m[t]++;
        }
        for (const QJsonValue &v : obj.value("mleaders").toArray()) {
            const QString t = v.toObject().value("text").toString().trimmed();
            if (!t.isEmpty()) m[t]++;
        }
        return m;
    };
    const QMap<QString, int> oldTexts = collectTexts(o);
    const QMap<QString, int> newTexts = collectTexts(n);
    QJsonArray addedTexts, removedTexts;
    int totalAddedTexts = 0;
    int totalRemovedTexts = 0;
    for (auto it = newTexts.cbegin(); it != newTexts.cend(); ++it) {
        const int diff = it.value() - oldTexts.value(it.key(), 0);
        if (diff > 0) {
            ++totalAddedTexts;
            if (addedTexts.size() < maxDiffs) {
                addedTexts.append(QJsonObject{{"text", it.key()}, {"delta", diff}});
            }
        }
    }
    for (auto it = oldTexts.cbegin(); it != oldTexts.cend(); ++it) {
        const int diff = it.value() - newTexts.value(it.key(), 0);
        if (diff > 0) {
            ++totalRemovedTexts;
            if (removedTexts.size() < maxDiffs) {
                removedTexts.append(QJsonObject{{"text", it.key()}, {"delta", diff}});
            }
        }
    }

    // 5. XRefs diff
    QMap<QString, QString> oldXrefs, newXrefs;
    for (const QJsonValue &v : o.value("xrefs").toArray()) {
        const QJsonObject xo = v.toObject();
        oldXrefs.insert(xo.value("name").toString(), xo.value("path").toString());
    }
    for (const QJsonValue &v : n.value("xrefs").toArray()) {
        const QJsonObject xo = v.toObject();
        newXrefs.insert(xo.value("name").toString(), xo.value("path").toString());
    }
    QJsonArray xrefDiffs;
    QSet<QString> allXrefs;
    for (auto it = oldXrefs.cbegin(); it != oldXrefs.cend(); ++it) allXrefs.insert(it.key());
    for (auto it = newXrefs.cbegin(); it != newXrefs.cend(); ++it) allXrefs.insert(it.key());
    for (const QString &xn : allXrefs) {
        if (!oldXrefs.contains(xn)) {
            xrefDiffs.append(QJsonObject{{"name", xn}, {"change", "added"}, {"path_new", newXrefs[xn]}});
        } else if (!newXrefs.contains(xn)) {
            xrefDiffs.append(QJsonObject{{"name", xn}, {"change", "removed"}, {"path_old", oldXrefs[xn]}});
        } else if (oldXrefs[xn] != newXrefs[xn]) {
            xrefDiffs.append(QJsonObject{{"name", xn}, {"change", "path_changed"},
                                         {"path_old", oldXrefs[xn]}, {"path_new", newXrefs[xn]}});
        }
    }

    const int totalChanges = layerDiffs.size() + blockDiffs.size() + attributeDiffs.size() +
                             totalAddedTexts + totalRemovedTexts + xrefDiffs.size();
    bool changesTruncated = (totalAddedTexts > addedTexts.size()) || (totalRemovedTexts > removedTexts.size());

    const bool oldTextsTrunc = o.value("texts_truncated").toBool(false);
    const bool newTextsTrunc = n.value("texts_truncated").toBool(false);
    const bool oldBlocksLimit = o.value("blocks_summary").toArray().size() >= 400;
    const bool newBlocksLimit = n.value("blocks_summary").toArray().size() >= 400;
    const bool inputTruncated = oldTextsTrunc || newTextsTrunc || oldBlocksLimit || newBlocksLimit;

    QJsonObject dwgCmpResult{
        {"comparison_type", QStringLiteral("dwg")},
        {"label_old", labelOld},
        {"label_new", labelNew},
        {"total_changes", totalChanges},
        {"stats", QJsonObject{
            {"dwg_version_old", o.value("dwg_version")},
            {"dwg_version_new", n.value("dwg_version")},
            {"entities_old", o.value("total_entities")},
            {"entities_new", n.value("total_entities")},
            {"overridden_dims_old", o.value("overridden_dimensions_count")},
            {"overridden_dims_new", n.value("overridden_dimensions_count")}
        }},
        {"attribute_diffs", attributeDiffs},
        {"layer_diffs", layerDiffs},
        {"block_diffs", blockDiffs},
        {"added_texts", addedTexts},
        {"removed_texts", removedTexts},
        {"xref_diffs", xrefDiffs}
    };

    if (AiToolCancellation::isCancelled()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("Сравнение версий остановлено пользователем.")}};
    }

    // Enrich with geometric diff & Visual Diff PNG from AiDwgCore v2 (Milestone 5)
    const QJsonObject geomDiff = AiDwgEngine::diffDwgDrawings(QJsonObject{
        {"file_old", oldPath},
        {"file_new", newPath},
        {"render_diff_png", true},
        {"max_px", 1536}
    });
    if (AiToolCancellation::isCancelled()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("Сравнение версий остановлено пользователем.")}};
    }

    bool geomFailed = false;
    bool geomIdentical = true;
    QString geomError;
    if (geomDiff.value("ok").toBool()) {
        const QJsonObject gr = geomDiff.value("result").toObject();
        dwgCmpResult.insert("geometric_diff", QJsonObject{
            {"identical", gr.value("identical")},
            {"total_changes", gr.value("total_changes")},
            {"added_count", gr.value("added_count")},
            {"deleted_count", gr.value("deleted_count")},
            {"moved_count", gr.value("moved_count")},
            {"modified_geometry_count", gr.value("modified_geometry_count")},
            {"modified_text_or_attr_count", gr.value("modified_text_or_attr_count")},
            {"change_zones_count", gr.value("change_zones_count")},
            {"change_zones", gr.value("change_zones")}
        });
        geomIdentical = gr.value("identical").toBool(true);
        if (gr.value("truncated").toBool(false)) {
            changesTruncated = true;
        }
        if (gr.contains("diff_image_path")) {
            dwgCmpResult.insert("diff_image_path", gr.value("diff_image_path"));
        }
        if (gr.value("_vision_images").isArray() && !gr.value("_vision_images").toArray().isEmpty()) {
            dwgCmpResult.insert("_vision_images", gr.value("_vision_images"));
        }
    } else {
        geomFailed = true;
        geomError = geomDiff.value("error").toString().trimmed();
        if (geomError.isEmpty()) {
            geomError = QStringLiteral("Неизвестная ошибка геометрического сравнения DWG.");
        }
        dwgCmpResult.insert("geometric_diff_error", geomError);
    }

    QStringList incompleteReasons;
    if (geomFailed) {
        incompleteReasons << QStringLiteral("Геометрическое сравнение DWG не выполнено: %1").arg(geomError);
    }
    if (oldTextsTrunc || newTextsTrunc) {
        incompleteReasons << QStringLiteral("Список текстов DWG усечён лимитом чтения (600).");
    }
    if (oldBlocksLimit || newBlocksLimit) {
        incompleteReasons << QStringLiteral("Список блоков DWG достиг лимита чтения (400).");
    }

    const bool incomplete = geomFailed || inputTruncated;
    dwgCmpResult.insert("complete", !incomplete);
    dwgCmpResult.insert("incomplete", incomplete);
    dwgCmpResult.insert("input_truncated", inputTruncated);
    dwgCmpResult.insert("changes_truncated", changesTruncated);
    dwgCmpResult.insert("comparison_scope", geomFailed ? QStringLiteral("dwg_metadata_only") : QStringLiteral("dwg_metadata_and_geometry"));
    dwgCmpResult.insert("incomplete_reasons", QJsonArray::fromStringList(incompleteReasons));

    if (incomplete) {
        dwgCmpResult.insert("identical", QJsonValue::Null);
        return QJsonObject{
            {"ok", false},
            {"error", incompleteReasons.join(QStringLiteral("; "))},
            {"result", dwgCmpResult}
        };
    }

    const bool allIdentical = (totalChanges == 0) &&
                              (o.value("total_entities").toInt() == n.value("total_entities").toInt()) &&
                              geomIdentical;
    dwgCmpResult.insert("identical", allIdentical);

    return QJsonObject{
        {"ok", true},
        {"result", dwgCmpResult}
    };
}

bool readFullDocumentForCompare(const QString &filePath,
                                const QString &sideLabel,
                                int maxReadChars,
                                QJsonObject &combinedOut,
                                bool &inputTruncatedOut,
                                bool &incompleteOut,
                                QStringList &reasonsOut,
                                QString &fatalErrOut)
{
    combinedOut = QJsonObject{};
    inputTruncatedOut = false;
    incompleteOut = false;

    int offsetChars = 0;
    int startPage = 1;
    bool usePagePagination = false;
    int totalReturned = 0;

    QJsonArray allHeadersFooters;
    QJsonArray allParagraphs;
    QJsonArray allTables;
    QJsonArray allOrderedBlocks;
    QJsonArray allPages;
    QString allText;
    QSet<QString> unsupportedSet;
    QString format;
    QString engine;

    for (int iter = 0; iter < 500; ++iter) {
        if (AiToolCancellation::isCancelled()) {
            fatalErrOut = QStringLiteral("Сравнение версий остановлено пользователем.");
            return false;
        }
        const int budgetLeft = maxReadChars - totalReturned;
        if (budgetLeft <= 0) {
            inputTruncatedOut = true;
            incompleteOut = true;
            reasonsOut << QStringLiteral("Документ %1 превысил предел чтения (%2 символов).").arg(sideLabel).arg(maxReadChars);
            break;
        }
        const int reqMaxChars = qBound(100, qMin(50000, budgetLeft), 50000);
        QJsonObject readArgs{
            {QStringLiteral("file_path"), filePath},
            {QStringLiteral("max_chars"), reqMaxChars},
            {QStringLiteral("include_vision_for_scans"), false}
        };
        if (usePagePagination) {
            readArgs.insert(QStringLiteral("start_page"), startPage);
        } else {
            readArgs.insert(QStringLiteral("offset_chars"), offsetChars);
        }

        const QJsonObject resp = AiCadOfficeEngine::readDocumentContent(readArgs);
        if (!resp.value(QStringLiteral("ok")).toBool()) {
            fatalErrOut = resp.value(QStringLiteral("error")).toString();
            return false;
        }
        const QJsonObject r = resp.value(QStringLiteral("result")).toObject();
        if (iter == 0) {
            format = r.value(QStringLiteral("format")).toString();
            engine = r.value(QStringLiteral("engine")).toString();
            allHeadersFooters = r.value(QStringLiteral("headers_footers")).toArray();
        }
        for (const QJsonValue &uv : r.value(QStringLiteral("unsupported_parts")).toArray()) {
            unsupportedSet.insert(uv.toString());
        }

        for (const QJsonValue &pv : r.value(QStringLiteral("paragraphs")).toArray()) {
            allParagraphs.append(pv);
        }
        for (const QJsonValue &tv : r.value(QStringLiteral("tables")).toArray()) {
            allTables.append(tv);
        }
        for (const QJsonValue &obv : r.value(QStringLiteral("ordered_blocks")).toArray()) {
            allOrderedBlocks.append(obv);
        }
        for (const QJsonValue &pgv : r.value(QStringLiteral("pages")).toArray()) {
            allPages.append(pgv);
        }
        if (r.contains(QStringLiteral("text"))) {
            allText += r.value(QStringLiteral("text")).toString();
        } else if (r.contains(QStringLiteral("content"))) {
            allText += r.value(QStringLiteral("content")).toString();
        } else if (r.contains(QStringLiteral("text_preview"))) {
            allText += r.value(QStringLiteral("text_preview")).toString();
        }

        const int retChars = qMax(0, r.value(QStringLiteral("returned_chars")).toInt(0));
        totalReturned += retChars;

        const bool chunkTruncated = r.value(QStringLiteral("truncated")).toBool(false);
        if (!chunkTruncated) {
            break;
        }

        if (totalReturned >= maxReadChars) {
            inputTruncatedOut = true;
            incompleteOut = true;
            reasonsOut << QStringLiteral("Документ %1 усечён лимитом чтения (%2 символов).").arg(sideLabel).arg(maxReadChars);
            break;
        }

        if (r.contains(QStringLiteral("next_offset"))) {
            const int nextOff = r.value(QStringLiteral("next_offset")).toInt(-1);
            if (nextOff <= offsetChars) {
                inputTruncatedOut = true;
                incompleteOut = true;
                reasonsOut << QStringLiteral("Чтение %1 остановилось: смещение next_offset (%2) не продвигается.")
                                  .arg(sideLabel).arg(nextOff);
                break;
            }
            usePagePagination = false;
            offsetChars = nextOff;
        } else if (r.contains(QStringLiteral("next_page"))) {
            const int nextPg = r.value(QStringLiteral("next_page")).toInt(-1);
            if (nextPg <= startPage) {
                inputTruncatedOut = true;
                incompleteOut = true;
                reasonsOut << QStringLiteral("Чтение %1 остановилось: страница next_page (%2) не продвигается.")
                                  .arg(sideLabel).arg(nextPg);
                break;
            }
            usePagePagination = true;
            startPage = nextPg;
        } else {
            inputTruncatedOut = true;
            incompleteOut = true;
            reasonsOut << QStringLiteral("Документ %1 усечён без next_offset/next_page.").arg(sideLabel);
            break;
        }
    }

    combinedOut.insert(QStringLiteral("format"), format);
    combinedOut.insert(QStringLiteral("engine"), engine);
    combinedOut.insert(QStringLiteral("headers_footers"), allHeadersFooters);
    combinedOut.insert(QStringLiteral("paragraphs"), allParagraphs);
    combinedOut.insert(QStringLiteral("tables"), allTables);
    combinedOut.insert(QStringLiteral("ordered_blocks"), allOrderedBlocks);
    combinedOut.insert(QStringLiteral("pages"), allPages);
    if (!allText.isEmpty()) combinedOut.insert(QStringLiteral("text"), allText);
    if (!unsupportedSet.isEmpty()) {
        QStringList ul = unsupportedSet.values();
        std::sort(ul.begin(), ul.end());
        combinedOut.insert(QStringLiteral("unsupported_parts"), QJsonArray::fromStringList(ul));
    }
    return true;
}

} // namespace

QJsonObject AiEngineeringTools::makeOk(const QJsonValue &result)
{
    return QJsonObject{{"ok", true}, {"result", result}};
}

QJsonObject AiEngineeringTools::makeError(const QString &message)
{
    return QJsonObject{{"ok", false}, {"error", message}};
}

bool AiEngineeringTools::evaluateExpression(const QString &expr, double *outVal, QString *errOut)
{
    ExprParser parser(expr);
    return parser.parse(outVal, errOut);
}

bool AiEngineeringTools::convertUnits(double value,
                                      const QString &fromUnit,
                                      const QString &toUnit,
                                      double *outVal,
                                      QString *errOut)
{
    if (!std::isfinite(value)) {
        if (errOut) *errOut = QStringLiteral("Исходное значение не является конечным числом.");
        return false;
    }

    const int tFrom = detectTemperatureScale(fromUnit);
    const int tTo = detectTemperatureScale(toUnit);
    if (tFrom != 0 || tTo != 0) {
        if (tFrom == 0 || tTo == 0) {
            if (errOut) *errOut = QStringLiteral("Несовместимые размерности: '%1' и '%2'.").arg(fromUnit, toUnit);
            return false;
        }
        double c = value;
        if (tFrom == 2) c = value - 273.15;
        else if (tFrom == 3) c = (value - 32.0) * 5.0 / 9.0;

        double res = c;
        if (tTo == 2) res = c + 273.15;
        else if (tTo == 3) res = c * 9.0 / 5.0 + 32.0;

        if (outVal) *outVal = res;
        return true;
    }

    UnitSpec sFrom{}, sTo{};
    if (!lookupLinearUnit(fromUnit, &sFrom)) {
        if (errOut) *errOut = QStringLiteral("Неизвестная единица измерения: '%1'.").arg(fromUnit);
        return false;
    }
    if (!lookupLinearUnit(toUnit, &sTo)) {
        if (errOut) *errOut = QStringLiteral("Неизвестная единица измерения: '%1'.").arg(toUnit);
        return false;
    }
    if (QString::fromLatin1(sFrom.dimension) != QString::fromLatin1(sTo.dimension)) {
        if (errOut) {
            *errOut = QStringLiteral("Несовместимые физические величины: '%1' (%2) → '%3' (%4).")
                          .arg(fromUnit, QString::fromLatin1(sFrom.dimension),
                               toUnit, QString::fromLatin1(sTo.dimension));
        }
        return false;
    }

    const double base = value * sFrom.toBase;
    if (outVal) *outVal = base / sTo.toBase;
    return true;
}

QJsonObject AiEngineeringTools::engineeringCalc(const QJsonObject &args)
{
    QString mode = args.value("mode").toString().trimmed().toLower();
    QString formulaName = args.value("formula").toString().trimmed().toLower();

    // Auto-recover when an LLM puts the formula name directly into `mode` (e.g. mode="three_phase_current")
    static const QSet<QString> kKnownFormulas = {
        QStringLiteral("three_phase_current"), QStringLiteral("3phase_current"),
        QStringLiteral("single_phase_current"), QStringLiteral("1phase_current"),
        QStringLiteral("voltage_drop"), QStringLiteral("pipe_flow"),
        QStringLiteral("pipe_volume"), QStringLiteral("heat_power"),
        QStringLiteral("steel_pipe_weight"), QStringLiteral("concrete_volume")
    };
    if (kKnownFormulas.contains(mode)) {
        if (formulaName.isEmpty()) formulaName = mode;
        mode = QStringLiteral("formula");
    }

    if (mode.isEmpty()) {
        if (args.contains("items")) mode = QStringLiteral("table_sum");
        else if (args.contains("from_unit") && args.contains("to_unit")) mode = QStringLiteral("convert");
        else if (!formulaName.isEmpty()) mode = QStringLiteral("formula");
        else mode = QStringLiteral("expression");
    }

    // If mode="formula" was passed with empty `formula` but with `expression` + `params`, substitute params and evaluate expression!
    if (mode == QStringLiteral("formula") && formulaName.isEmpty() && !args.value("expression").toString().trimmed().isEmpty()) {
        QString substExpr = args.value("expression").toString().trimmed();
        const QJsonObject p = args.contains("params") ? args.value("params").toObject() : QJsonObject{};
        if (!p.isEmpty()) {
            // Sort keys longest-first so e.g. cos_phi replaces before shorter substrings
            QStringList keys = p.keys();
            std::sort(keys.begin(), keys.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
            for (const QString &k : keys) {
                bool okN = false;
                const double nv = jsonToNumber(p.value(k), &okN);
                if (!okN) continue;
                const QRegularExpression varRe(QStringLiteral("\\b%1\\b").arg(QRegularExpression::escape(k)),
                                               QRegularExpression::CaseInsensitiveOption);
                substExpr.replace(varRe, QStringLiteral("(%1)").arg(QString::number(nv, 'g', 12)));
            }
        }
        double val = 0.0;
        QString evalErr;
        if (evaluateExpression(substExpr, &val, &evalErr)) {
            const int prec = qBound(0, args.value("precision").toInt(6), 12);
            return makeOk(QJsonObject{
                {"mode", QStringLiteral("expression")},
                {"expression", args.value("expression").toString().trimmed()},
                {"evaluated_expression", substExpr},
                {"value", roundToDecimals(val, prec)},
                {"raw_value", val}
            });
        }
    }

    const int precision = qBound(0, args.value("precision").toInt(6), 12);

    // ── Mode 1: Expression(s) evaluation ──
    if (mode == QStringLiteral("expression") || mode == QStringLiteral("expressions") || mode == QStringLiteral("expr")) {
        const QJsonArray batch = args.value("expressions").toArray();
        if (!batch.isEmpty()) {
            QJsonArray results;
            int errCount = 0;
            for (const QJsonValue &ev : batch) {
                const QString expr = ev.toString().trimmed();
                double val = 0.0;
                QString err;
                if (evaluateExpression(expr, &val, &err)) {
                    results.append(QJsonObject{
                        {"expression", expr},
                        {"ok", true},
                        {"value", roundToDecimals(val, precision)},
                        {"raw_value", val}
                    });
                } else {
                    ++errCount;
                    results.append(QJsonObject{
                        {"expression", expr},
                        {"ok", false},
                        {"error", err}
                    });
                }
            }
            return makeOk(QJsonObject{
                {"mode", QStringLiteral("expression")},
                {"count", results.size()},
                {"errors", errCount},
                {"results", results}
            });
        }

        const QString expr = args.value("expression").toString().trimmed();
        if (expr.isEmpty()) {
            return makeError(QStringLiteral("Передайте expression (или массив expressions) для вычисления."));
        }
        double val = 0.0;
        QString err;
        if (!evaluateExpression(expr, &val, &err)) {
            return makeError(err);
        }
        return makeOk(QJsonObject{
            {"mode", QStringLiteral("expression")},
            {"expression", expr},
            {"value", roundToDecimals(val, precision)},
            {"raw_value", val}
        });
    }

    // ── Mode 2: Unit conversion ──
    if (mode == QStringLiteral("convert") || mode == QStringLiteral("units")) {
        bool okVal = false;
        const double inputVal = jsonToNumber(args.value("value"), &okVal);
        if (!okVal) {
            return makeError(QStringLiteral("Не указано числовое значение value для конвертации."));
        }
        const QString fromU = args.value("from_unit").toString().trimmed();
        const QString toU = args.value("to_unit").toString().trimmed();
        double outVal = 0.0;
        QString err;
        if (!convertUnits(inputVal, fromU, toU, &outVal, &err)) {
            return makeError(err);
        }
        return makeOk(QJsonObject{
            {"mode", QStringLiteral("convert")},
            {"input_value", inputVal},
            {"from_unit", fromU},
            {"to_unit", toU},
            {"value", roundToDecimals(outVal, precision)},
            {"raw_value", outVal},
            {"formatted", QStringLiteral("%1 %2 = %3 %4")
                              .arg(QString::number(inputVal, 'g', 10), fromU,
                                   QString::number(roundToDecimals(outVal, precision), 'g', 10), toU)}
        });
    }

    // ── Mode 3: Table / BOQ / Specification sum & VAT verification ──
    if (mode == QStringLiteral("table_sum") || mode == QStringLiteral("spec_check")) {
        const QJsonArray items = args.value("items").toArray();
        if (items.isEmpty()) {
            return makeError(QStringLiteral("Передайте непустой массив items [{name, qty, unit_price?, unit_weight?, total?}]."));
        }

        const double vatRate = args.contains("vat_rate") ? jsonToNumber(args.value("vat_rate")) : 0.0;
        const bool vatIncluded = args.value("vat_included").toBool(false);

        double totalQty = 0.0;
        double subtotalCost = 0.0;
        double totalWeight = 0.0;
        bool hasPrice = false;
        bool hasWeight = false;
        QJsonArray rowsOut;
        QJsonArray rowDiscrepancies;

        for (int i = 0; i < items.size(); ++i) {
            const QJsonObject it = items.at(i).toObject();
            const QString name = it.value("name").toString(QStringLiteral("Поз. %1").arg(i + 1));

            bool hasQty = false;
            double qty = jsonToNumber(it.contains("qty") ? it.value("qty") : it.value("quantity"), &hasQty);
            if (!hasQty) qty = 1.0;

            bool pOk = false;
            double unitPrice = jsonToNumber(it.contains("unit_price") ? it.value("unit_price") : it.value("price"), &pOk);
            bool wOk = false;
            double unitWeight = jsonToNumber(it.contains("unit_weight") ? it.value("unit_weight") : it.value("weight"), &wOk);

            bool claimedOk = false;
            const QJsonValue claimedVal = it.contains("total") ? it.value("total")
                                        : (it.contains("sum") ? it.value("sum") : it.value("amount"));
            const double claimedTotal = jsonToNumber(claimedVal, &claimedOk);

            totalQty += qty;

            double rowCost = 0.0;
            if (pOk) {
                hasPrice = true;
                rowCost = qty * unitPrice;
                subtotalCost += rowCost;
            } else if (claimedOk) {
                hasPrice = true;
                rowCost = claimedTotal;
                subtotalCost += rowCost;
            }

            double rowWeight = 0.0;
            if (wOk) {
                hasWeight = true;
                rowWeight = qty * unitWeight;
                totalWeight += rowWeight;
            }

            if (pOk && claimedOk && std::fabs(rowCost - claimedTotal) > 0.015) {
                rowDiscrepancies.append(QJsonObject{
                    {"row", i + 1},
                    {"name", name},
                    {"expected_row_total", roundToDecimals(rowCost, 2)},
                    {"claimed_row_total", roundToDecimals(claimedTotal, 2)},
                    {"diff", roundToDecimals(claimedTotal - rowCost, 2)}
                });
            }

            QJsonObject rObj{{"row", i + 1}, {"name", name}, {"qty", roundToDecimals(qty, 4)}};
            if (pOk || claimedOk) rObj.insert("row_cost", roundToDecimals(rowCost, 2));
            if (wOk) rObj.insert("row_weight", roundToDecimals(rowWeight, 3));
            rowsOut.append(rObj);
        }

        double netCost = subtotalCost;
        double vatAmount = 0.0;
        double grossCost = subtotalCost;
        if (hasPrice && vatRate > 0.0) {
            if (vatIncluded) {
                grossCost = subtotalCost;
                vatAmount = grossCost * vatRate / (100.0 + vatRate);
                netCost = grossCost - vatAmount;
            } else {
                netCost = subtotalCost;
                vatAmount = netCost * vatRate / 100.0;
                grossCost = netCost + vatAmount;
            }
        }

        QJsonObject res{
            {"mode", QStringLiteral("table_sum")},
            {"items_count", items.size()},
            {"total_qty", roundToDecimals(totalQty, 4)},
            {"row_discrepancies_count", rowDiscrepancies.size()},
            {"row_discrepancies", rowDiscrepancies},
            {"rows", rowsOut}
        };
        if (hasPrice) {
            res.insert("subtotal_without_vat", roundToDecimals(netCost, 2));
            res.insert("vat_rate_percent", vatRate);
            res.insert("vat_amount", roundToDecimals(vatAmount, 2));
            res.insert("grand_total_with_vat", roundToDecimals(grossCost, 2));
        }
        if (hasWeight) {
            res.insert("total_weight", roundToDecimals(totalWeight, 3));
        }
        if (args.contains("expected_total")) {
            const double expTot = jsonToNumber(args.value("expected_total"));
            const double cmpVal = hasPrice ? grossCost : totalQty;
            const double diff = cmpVal - expTot;
            res.insert("expected_total", roundToDecimals(expTot, 2));
            res.insert("total_matches", std::fabs(diff) <= 0.02);
            res.insert("total_diff", roundToDecimals(diff, 2));
        }
        if (args.contains("expected_weight") && hasWeight) {
            const double expW = jsonToNumber(args.value("expected_weight"));
            const double diff = totalWeight - expW;
            res.insert("expected_weight", roundToDecimals(expW, 3));
            res.insert("weight_matches", std::fabs(diff) <= 0.01);
            res.insert("weight_diff", roundToDecimals(diff, 3));
        }
        return makeOk(res);
    }

    // ── Mode 4: Standard engineering formulas ──
    if (mode == QStringLiteral("formula")) {
        const QString f = formulaName;
        const QJsonObject p = args.contains("params") ? args.value("params").toObject() : args;
        auto num = [&](const char *k, double defVal) -> double {
            return p.contains(QLatin1String(k)) ? jsonToNumber(p.value(QLatin1String(k))) : defVal;
        };

        if (f == QStringLiteral("three_phase_current") || f == QStringLiteral("3phase_current")) {
            const double pKw = num("P_kw", num("p_kw", 0.0));
            const double uV = num("U_v", num("u_v", 380.0));
            const double cosPhi = num("cos_phi", 0.85);
            const double eta = num("eta", 1.0);
            if (pKw <= 0.0 || uV <= 0.0 || cosPhi <= 0.0 || cosPhi > 1.0 || eta <= 0.0) {
                return makeError(QStringLiteral("three_phase_current: укажите корректные P_kw > 0, U_v > 0, 0 < cos_phi <= 1, eta > 0."));
            }
            const double iA = (pKw * 1000.0) / (std::sqrt(3.0) * uV * cosPhi * eta);
            const double sKva = pKw / (cosPhi * eta);
            const double qKvar = sKva * std::sqrt(std::max(0.0, 1.0 - cosPhi * cosPhi));
            return makeOk(QJsonObject{
                {"mode", "formula"}, {"formula", "three_phase_current"},
                {"expression", "I = (P_kw * 1000) / (sqrt(3) * U_v * cos_phi * eta)"},
                {"I_a", roundToDecimals(iA, 2)},
                {"S_kva", roundToDecimals(sKva, 2)},
                {"Q_kvar", roundToDecimals(qKvar, 2)}
            });
        }

        if (f == QStringLiteral("single_phase_current") || f == QStringLiteral("1phase_current")) {
            const double pKw = num("P_kw", num("p_kw", 0.0));
            const double uV = num("U_v", num("u_v", 220.0));
            const double cosPhi = num("cos_phi", 0.9);
            const double eta = num("eta", 1.0);
            if (pKw <= 0.0 || uV <= 0.0 || cosPhi <= 0.0 || cosPhi > 1.0 || eta <= 0.0) {
                return makeError(QStringLiteral("single_phase_current: укажите корректные P_kw > 0, U_v > 0, 0 < cos_phi <= 1."));
            }
            const double iA = (pKw * 1000.0) / (uV * cosPhi * eta);
            const double sKva = pKw / (cosPhi * eta);
            return makeOk(QJsonObject{
                {"mode", "formula"}, {"formula", "single_phase_current"},
                {"expression", "I = (P_kw * 1000) / (U_v * cos_phi * eta)"},
                {"I_a", roundToDecimals(iA, 2)},
                {"S_kva", roundToDecimals(sKva, 2)}
            });
        }

        if (f == QStringLiteral("voltage_drop")) {
            const double lM = num("L_m", num("l_m", 0.0));
            const double sMm2 = num("S_mm2", num("s_mm2", 0.0));
            const double uV = num("U_v", num("u_v", 380.0));
            const int phases = static_cast<int>(num("phases", 3.0));
            const double cosPhi = num("cos_phi", 0.85);
            const QString mat = p.value("material").toString("cu").trimmed().toLower();
            const double rho = (mat == "al" || mat == "алюминий") ? 0.0282 : 0.0175; // Ohm*mm2/m at 20C
            double iA = num("I_a", num("i_a", 0.0));
            if (iA <= 0.0) {
                const double pKw = num("P_kw", num("p_kw", 0.0));
                if (pKw > 0.0) {
                    iA = (phases == 3)
                        ? (pKw * 1000.0) / (std::sqrt(3.0) * uV * cosPhi)
                        : (pKw * 1000.0) / (uV * cosPhi);
                }
            }
            if (lM <= 0.0 || sMm2 <= 0.0 || uV <= 0.0 || iA <= 0.0) {
                return makeError(QStringLiteral("voltage_drop: укажите L_m > 0, S_mm2 > 0, U_v > 0 и I_a (или P_kw)."));
            }
            const double factor = (phases == 3) ? std::sqrt(3.0) : 2.0;
            const double dU = factor * iA * (rho * lM / sMm2) * cosPhi;
            const double dUPct = (dU / uV) * 100.0;
            return makeOk(QJsonObject{
                {"mode", "formula"}, {"formula", "voltage_drop"},
                {"material", mat}, {"rho_ohm_mm2_m", rho}, {"I_a", roundToDecimals(iA, 2)},
                {"dU_v", roundToDecimals(dU, 3)},
                {"dU_percent", roundToDecimals(dUPct, 2)}
            });
        }

        if (f == QStringLiteral("pipe_flow")) {
            const double dMm = num("D_mm", num("d_mm", 0.0));
            if (dMm <= 0.0) return makeError(QStringLiteral("pipe_flow: укажите внутренний диаметр D_mm > 0."));
            const double dM = dMm / 1000.0;
            const double area = kPi * dM * dM / 4.0;
            double vMs = num("V_ms", num("v_ms", -1.0));
            double qM3h = num("Q_m3h", num("q_m3h", -1.0));
            double qLs = num("Q_ls", num("q_ls", -1.0));
            if (vMs >= 0.0) {
                const double qM3s = area * vMs;
                qM3h = qM3s * 3600.0;
                qLs = qM3s * 1000.0;
            } else if (qM3h >= 0.0) {
                const double qM3s = qM3h / 3600.0;
                vMs = qM3s / area;
                qLs = qM3s * 1000.0;
            } else if (qLs >= 0.0) {
                const double qM3s = qLs / 1000.0;
                vMs = qM3s / area;
                qM3h = qM3s * 3600.0;
            } else {
                return makeError(QStringLiteral("pipe_flow: укажите скорость V_ms или расход Q_m3h / Q_ls."));
            }
            return makeOk(QJsonObject{
                {"mode", "formula"}, {"formula", "pipe_flow"},
                {"D_mm", dMm},
                {"area_m2", roundToDecimals(area, 6)},
                {"velocity_ms", roundToDecimals(vMs, 3)},
                {"flow_m3h", roundToDecimals(qM3h, 3)},
                {"flow_ls", roundToDecimals(qLs, 3)},
                {"volume_per_m_l", roundToDecimals(area * 1000.0, 3)}
            });
        }

        if (f == QStringLiteral("pipe_volume")) {
            const double dMm = num("D_mm", num("d_mm", 0.0));
            const double lM = num("L_m", num("l_m", 0.0));
            const double dOuterMm = num("D_outer_mm", dMm);
            if (dMm <= 0.0 || lM <= 0.0) return makeError(QStringLiteral("pipe_volume: укажите D_mm > 0 и L_m > 0."));
            const double dM = dMm / 1000.0;
            const double volM3 = (kPi * dM * dM / 4.0) * lM;
            const double surfM2 = kPi * (dOuterMm / 1000.0) * lM;
            return makeOk(QJsonObject{
                {"mode", "formula"}, {"formula", "pipe_volume"},
                {"volume_m3", roundToDecimals(volM3, 4)},
                {"volume_l", roundToDecimals(volM3 * 1000.0, 2)},
                {"outer_surface_m2", roundToDecimals(surfM2, 3)}
            });
        }

        if (f == QStringLiteral("heat_power")) {
            double dT = num("dT_c", num("dt_c", 0.0));
            if (dT <= 0.0 && p.contains("t1_c") && p.contains("t2_c")) {
                dT = std::fabs(num("t1_c", 0.0) - num("t2_c", 0.0));
            }
            if (dT <= 0.0) return makeError(QStringLiteral("heat_power: укажите перепад температур dT_c > 0 (или t1_c и t2_c)."));
            const double cp = num("cp_kj_kgk", 4.1868); // water specific heat
            const double rho = num("rho_kg_m3", 1000.0);

            if (p.contains("G_m3h") || p.contains("g_m3h") || p.contains("G_th") || p.contains("g_th")) {
                const double gTh = p.contains("G_th") || p.contains("g_th")
                    ? num("G_th", num("g_th", 0.0))
                    : num("G_m3h", num("g_m3h", 0.0)) * (rho / 1000.0);
                const double qKw = gTh * 1000.0 * cp * dT / 3600.0;
                const double qGcalH = qKw / 1163.0;
                return makeOk(QJsonObject{
                    {"mode", "formula"}, {"formula", "heat_power"},
                    {"G_th", roundToDecimals(gTh, 3)}, {"dT_c", dT},
                    {"Q_kw", roundToDecimals(qKw, 3)},
                    {"Q_mw", roundToDecimals(qKw / 1000.0, 4)},
                    {"Q_gcal_h", roundToDecimals(qGcalH, 5)}
                });
            }
            if (p.contains("Q_kw") || p.contains("q_kw") || p.contains("Q_gcal_h") || p.contains("q_gcal_h")) {
                const double qKw = (p.contains("Q_gcal_h") || p.contains("q_gcal_h"))
                    ? num("Q_gcal_h", num("q_gcal_h", 0.0)) * 1163.0
                    : num("Q_kw", num("q_kw", 0.0));
                const double gKgS = qKw / (cp * dT);
                const double gTh = gKgS * 3.6;
                const double gM3h = gTh * (1000.0 / rho);
                return makeOk(QJsonObject{
                    {"mode", "formula"}, {"formula", "heat_power"},
                    {"Q_kw", roundToDecimals(qKw, 3)}, {"dT_c", dT},
                    {"G_th", roundToDecimals(gTh, 3)},
                    {"G_m3h", roundToDecimals(gM3h, 3)},
                    {"G_ls", roundToDecimals(gM3h / 3.6, 3)}
                });
            }
            return makeError(QStringLiteral("heat_power: укажите расход (G_m3h / G_th) или тепловую мощность (Q_kw / Q_gcal_h)."));
        }

        if (f == QStringLiteral("steel_pipe_weight")) {
            const double dOut = num("D_outer_mm", num("d_outer_mm", 0.0));
            const double wall = num("wall_mm", 0.0);
            const double lM = num("L_m", num("l_m", 1.0));
            const double density = num("density", 7850.0);
            if (dOut <= 0.0 || wall <= 0.0 || wall * 2.0 >= dOut) {
                return makeError(QStringLiteral("steel_pipe_weight: укажите корректные D_outer_mm > 2 * wall_mm > 0."));
            }
            // Standard formula: m = pi * (D - s) * s * rho
            const double perM = kPi * ((dOut - wall) / 1000.0) * (wall / 1000.0) * density;
            const double totKg = perM * lM;
            return makeOk(QJsonObject{
                {"mode", "formula"}, {"formula", "steel_pipe_weight"},
                {"inner_d_mm", roundToDecimals(dOut - 2.0 * wall, 2)},
                {"weight_per_m_kg", roundToDecimals(perM, 3)},
                {"total_weight_kg", roundToDecimals(totKg, 3)},
                {"total_weight_t", roundToDecimals(totKg / 1000.0, 4)}
            });
        }

        if (f == QStringLiteral("concrete_volume")) {
            const double l = num("length_m", 0.0);
            const double w = num("width_m", 0.0);
            const double h = num("height_m", 0.0);
            const double cnt = num("count", 1.0);
            const double dens = num("density", 2400.0);
            if (l <= 0.0 || w <= 0.0 || h <= 0.0 || cnt <= 0.0) {
                return makeError(QStringLiteral("concrete_volume: укажите length_m, width_m, height_m > 0."));
            }
            const double vol = l * w * h * cnt;
            return makeOk(QJsonObject{
                {"mode", "formula"}, {"formula", "concrete_volume"},
                {"volume_m3", roundToDecimals(vol, 4)},
                {"mass_kg", roundToDecimals(vol * dens, 1)},
                {"mass_t", roundToDecimals(vol * dens / 1000.0, 3)}
            });
        }

        return makeError(QStringLiteral(
            "Неизвестная формула '%1'. Доступны: three_phase_current, single_phase_current, "
            "voltage_drop, pipe_flow, pipe_volume, heat_power, steel_pipe_weight, concrete_volume.").arg(f));
    }

    return makeError(QStringLiteral("Неизвестный режим '%1'. Доступны: expression, convert, table_sum, formula.").arg(mode));
}

QJsonObject AiEngineeringTools::auditNormativeReferences(const QJsonObject &args)
{
    QString text = args.value("text").toString();
    QString sourceDesc = QStringLiteral("переданный текст");

    if (text.trimmed().isEmpty()) {
        const QString filePath = args.value("file_path").toString().trimmed();
        const int plotId = args.value("plot_id").toInt(0);
        if (filePath.isEmpty() && plotId <= 0) {
            return makeError(QStringLiteral("Укажите text, plot_id или file_path для проверки ссылок на нормативы."));
        }

        const QString ext = QFileInfo(filePath).suffix().toLower();
        if (ext == QStringLiteral("dwg") || ext == QStringLiteral("dxf")) {
            sourceDesc = QFileInfo(filePath).fileName();
            const QJsonObject dwgRes = AiDwgEngine::inspectDwg(QJsonObject{
                {"file_path", filePath},
                {"max_texts", 1200},
                {"max_blocks", 400},
                {"include_quantities", false}
            });
            if (!dwgRes.value("ok").toBool()) {
                return makeError(QStringLiteral("Не удалось прочитать DWG для проверки нормативов: %1")
                                     .arg(dwgRes.value("error").toString()));
            }
            const QJsonObject r = dwgRes.value("result").toObject();
            QStringList chunks;
            for (const QJsonValue &v : r.value("texts").toArray()) {
                chunks << v.toObject().value("text").toString();
            }
            for (const QJsonValue &v : r.value("mleaders").toArray()) {
                chunks << v.toObject().value("text").toString();
            }
            for (const QJsonValue &v : r.value("attributed_blocks").toArray()) {
                const QJsonObject attrs = v.toObject().value("attributes").toObject();
                for (auto it = attrs.constBegin(); it != attrs.constEnd(); ++it) {
                    chunks << it.value().toString();
                }
            }
            for (const QJsonValue &v : r.value("tables").toArray()) {
                for (const QJsonValue &rowV : v.toObject().value("rows").toArray()) {
                    QStringList rowCells;
                    for (const QJsonValue &cellV : rowV.toArray()) rowCells << cellV.toString();
                    chunks << rowCells.join(QStringLiteral(" "));
                }
            }
            text = chunks.join(QStringLiteral("\n"));
        } else {
            QJsonObject readArgs = args;
            readArgs.insert("max_chars", 200000);
            readArgs.insert("include_vision_for_scans", false);
            const QJsonObject docRes = AiCadOfficeEngine::readDocumentContent(readArgs);
            if (!docRes.value("ok").toBool()) {
                return makeError(QStringLiteral("Не удалось прочитать документ для проверки нормативов: %1")
                                     .arg(docRes.value("error").toString()));
            }
            const QJsonObject r = docRes.value("result").toObject();
            text = flattenReadDocumentText(r);
            sourceDesc = r.value("title").toString(QFileInfo(filePath).fileName());
        }
    }

    if (text.trimmed().isEmpty()) {
        return makeOk(QJsonObject{
            {"source", sourceDesc},
            {"total_found", 0},
            {"outdated_count", 0},
            {"legacy_warning_count", 0},
            {"note", QStringLiteral("Извлечённый текст пуст (возможно, скан без текстового слоя).")}
        });
    }

    // Regex capturing RF design norms
    static const QRegularExpression kNormRe(
        QStringLiteral(
            "(?:ГОСТ\\s+(?:Р\\s+(?:ИСО\\s+|МЭК\\s+)?|ИСО\\s+|ISO\\s+|МЭК\\s+|IEC\\s+)?\\d+(?:[.\\-]\\d+)*(?:[\\-–—]\\d{2,4})?\\*?|"
            "СП\\s+\\d+(?:\\.\\d+)+(?:\\.\\d{2,4})?|"
            "СП\\s+\\d{2}-\\d{2,3}-\\d{2,4}|"
            "СНиП\\s+(?:\\d{2}-\\d{2}-\\d{2,4}\\*?|\\d+\\.\\d+\\.\\d+-\\d{2,4}\\*?|II-\\d+(?:-\\d{2,4})?\\*?)|"
            "СанПиН\\s+\\d+(?:[.\\-/]\\d+)+(?:[\\-–—]\\d{2,4})?|"
            "НПБ\\s+\\d+[\\-–—]\\d{2,4}|"
            "ПУЭ(?:\\s+(?:изд\\.?\\s*)?[67](?:-е)?)?|"
            "(?:ПП\\s*РФ|Постановлени[еяю]\\s+Правительства\\s+РФ)\\s*№?\\s*\\d+|"
            "(?:ФЗ|Федеральн(?:ый|ого)\\s+закон(?:а)?)\\s*№?\\s*\\d+(?:-ФЗ)?)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);

    struct FoundRef {
        QString displayCipher;
        QString normKey;
        int count = 0;
        QString sampleContext;
    };
    QMap<QString, FoundRef> foundMap;

    auto it = kNormRe.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        QString raw = m.captured(0).trimmed();
        raw.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
        const QString key = normalizeNormKey(raw);
        if (key.size() < 4) continue;

        auto &entry = foundMap[key];
        if (entry.count == 0) {
            entry.displayCipher = raw;
            entry.normKey = key;
            const int ctxStart = qMax(0, static_cast<int>(m.capturedStart()) - 45);
            const int ctxEnd = qMin(text.size(), static_cast<int>(m.capturedEnd()) + 65);
            QString ctx = text.mid(ctxStart, ctxEnd - ctxStart);
            ctx.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
            entry.sampleContext = ctx.trimmed();
        }
        entry.count++;
    }

    const auto &reg = outdatedNormRegistry();
    QJsonArray outdatedArr;
    QJsonArray legacyWarnArr;
    QJsonArray allRefsArr;
    QStringList unknownForOnline;

    for (auto fit = foundMap.cbegin(); fit != foundMap.cend(); ++fit) {
        const FoundRef &fr = fit.value();
        QString status = QStringLiteral("not_in_outdated_list");

        if (reg.contains(fr.normKey)) {
            const OutdatedNormEntry &oe = reg.value(fr.normKey);
            status = QStringLiteral("outdated");
            outdatedArr.append(QJsonObject{
                {"cipher", fr.displayCipher},
                {"count", fr.count},
                {"status", status},
                {"replacement", oe.replacement},
                {"note", oe.note},
                {"sample_context", fr.sampleContext}
            });
        } else if (fr.normKey.startsWith(QStringLiteral("СНИП ")) || fr.normKey.startsWith(QStringLiteral("НПБ "))) {
            status = QStringLiteral("legacy_warning");
            legacyWarnArr.append(QJsonObject{
                {"cipher", fr.displayCipher},
                {"count", fr.count},
                {"status", status},
                {"note", QStringLiteral("Ссылка на старый СНиП/НПБ — проверьте актуальный актуализированный СП.")},
                {"sample_context", fr.sampleContext}
            });
            unknownForOnline.append(fr.displayCipher);
        } else {
            // Candidate for optional online verification (skip generic ПУЭ without edition)
            if (fr.normKey.startsWith(QStringLiteral("ГОСТ")) ||
                fr.normKey.startsWith(QStringLiteral("СП ")) ||
                fr.normKey.startsWith(QStringLiteral("САНПИН"))) {
                unknownForOnline.append(fr.displayCipher);
            }
        }

        allRefsArr.append(QJsonObject{
            {"cipher", fr.displayCipher},
            {"count", fr.count},
            {"status", status}
        });
    }

    // Optional live online verification of unknown norms via AiWebTools
    QJsonArray onlineChecks;
    const bool verifyOnline = args.value("verify_online").toBool(false);
    const int maxOnline = qBound(1, args.value("max_online_checks").toInt(5), 10);
    QString onlineNote;
    if (verifyOnline) {
        if (!AiWebTools::config().enabled) {
            onlineNote = QStringLiteral("Онлайн-проверка пропущена: веб-поиск отключён в настройках ИИ.");
        } else {
            int checked = 0;
            for (const QString &cipher : unknownForOnline) {
                if (checked >= maxOnline || AiToolCancellation::isCancelled()) break;
                const QJsonObject sr = AiWebTools::webSearch(QJsonObject{
                    {"query", QStringLiteral("\"%1\" статус действующий заменен отменен").arg(cipher)},
                    {"site", QStringLiteral("docs.cntd.ru")},
                    {"max_results", 3}
                });
                ++checked;
                if (!sr.value("ok").toBool()) {
                    onlineChecks.append(QJsonObject{
                        {"cipher", cipher},
                        {"ok", false},
                        {"error", sr.value("error").toString()}
                    });
                    continue;
                }
                const QJsonArray hits = sr.value("result").toObject().value("results").toArray();
                if (hits.isEmpty()) {
                    onlineChecks.append(QJsonObject{
                        {"cipher", cipher},
                        {"ok", true},
                        {"hint_status", QStringLiteral("not_found_on_cntd")}
                    });
                    continue;
                }
                const QJsonObject top = hits.first().toObject();
                const QString combined = (top.value("title").toString() + QStringLiteral(" ") +
                                          top.value("snippet").toString()).toLower();
                QString hint = QStringLiteral("check_snippet");
                if (combined.contains(QStringLiteral("не действует")) ||
                    combined.contains(QStringLiteral("утратил силу")) ||
                    combined.contains(QStringLiteral("отменен")) ||
                    combined.contains(QStringLiteral("отменён")) ||
                    combined.contains(QStringLiteral("заменен")) ||
                    combined.contains(QStringLiteral("заменён"))) {
                    hint = QStringLiteral("likely_superseded");
                } else if (combined.contains(QStringLiteral("действующий")) ||
                           combined.contains(QStringLiteral("действует"))) {
                    hint = QStringLiteral("likely_active");
                }
                onlineChecks.append(QJsonObject{
                    {"cipher", cipher},
                    {"ok", true},
                    {"hint_status", hint},
                    {"top_title", top.value("title")},
                    {"top_url", top.value("url")},
                    {"top_snippet", top.value("snippet")}
                });
            }
        }
    }

    QJsonObject res{
        {"source", sourceDesc},
        {"total_found", foundMap.size()},
        {"outdated_count", outdatedArr.size()},
        {"legacy_warning_count", legacyWarnArr.size()},
        {"online_checked_count", onlineChecks.size()},
        {"outdated", outdatedArr},
        {"legacy_warnings", legacyWarnArr},
        {"all_references", allRefsArr}
    };
    if (!onlineChecks.isEmpty()) res.insert("online_checks", onlineChecks);
    if (!onlineNote.isEmpty()) res.insert("online_note", onlineNote);
    return makeOk(res);
}

QJsonObject AiEngineeringTools::compareDocumentVersions(const QJsonObject &args)
{
    const QString oldPath = args.value("file_path_old").toString().trimmed();
    const QString newPath = args.value("file_path_new").toString().trimmed();
    if (oldPath.isEmpty() || newPath.isEmpty()) {
        return makeError(QStringLiteral("Не указаны пути к сравниваемым файлам (file_path_old / file_path_new)."));
    }
    if (!QFileInfo::exists(oldPath)) {
        return makeError(QStringLiteral("Старый файл не найден: %1").arg(oldPath));
    }
    if (!QFileInfo::exists(newPath)) {
        return makeError(QStringLiteral("Новый файл не найден: %1").arg(newPath));
    }

    const QString labelOld = args.value("label_old").toString(QFileInfo(oldPath).fileName());
    const QString labelNew = args.value("label_new").toString(QFileInfo(newPath).fileName());
    const int maxDiffs = qBound(1, args.value("max_diffs").toInt(120), 500);
    const int maxReadChars = qBound(1000, args.value("max_read_chars").toInt(2000000), 10000000);

    const QString extOld = QFileInfo(oldPath).suffix().toLower();
    const QString extNew = QFileInfo(newPath).suffix().toLower();

    // ── Branch 1: DWG / DXF structural CAD comparison ──
    const bool oldIsCad = (extOld == QStringLiteral("dwg") || extOld == QStringLiteral("dxf"));
    const bool newIsCad = (extNew == QStringLiteral("dwg") || extNew == QStringLiteral("dxf"));
    if (oldIsCad && newIsCad) {
        return compareDwgFiles(oldPath, newPath, labelOld, labelNew, maxDiffs);
    }

    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Сравнение версий остановлено пользователем."));
    }

    // ── Branch 2: Direct OOXML Excel cell & formula comparison (full range, sparse addresses) ──
    const bool oldIsXlsx = (extOld == QStringLiteral("xlsx") || extOld == QStringLiteral("xlsm"));
    const bool newIsXlsx = (extNew == QStringLiteral("xlsx") || extNew == QStringLiteral("xlsm"));
    if (oldIsXlsx && newIsXlsx) {
        QList<AiExcelSheetSnapshot> sheetsOldList, sheetsNewList;
        QString xErr;
        if (!AiExcelProEngine::readWorkbookForCompare(oldPath, sheetsOldList, &xErr)) {
            return makeError(QStringLiteral("Не удалось прочитать старую книгу (%1): %2").arg(labelOld, xErr));
        }
        if (!AiExcelProEngine::readWorkbookForCompare(newPath, sheetsNewList, &xErr)) {
            return makeError(QStringLiteral("Не удалось прочитать новую книгу (%1): %2").arg(labelNew, xErr));
        }

        QMap<QString, AiExcelSheetSnapshot> sheetsOldMap, sheetsNewMap;
        QStringList orderedSheetNames;
        for (const AiExcelSheetSnapshot &s : sheetsOldList) {
            sheetsOldMap.insert(s.name, s);
            if (!orderedSheetNames.contains(s.name)) orderedSheetNames.append(s.name);
        }
        for (const AiExcelSheetSnapshot &s : sheetsNewList) {
            sheetsNewMap.insert(s.name, s);
            if (!orderedSheetNames.contains(s.name)) orderedSheetNames.append(s.name);
        }

        auto normFormula = [](QString f) -> QString {
            f = f.trimmed();
            if (f.startsWith(QLatin1Char('='))) f.remove(0, 1);
            return f.trimmed();
        };

        QJsonArray sheetDiffs;
        int totalCellChanges = 0;
        int sheetStructureChanges = 0;
        int emittedCellDiffs = 0;
        bool hasFormulas = false;

        for (const QString &sh : orderedSheetNames) {
            if (AiToolCancellation::isCancelled()) {
                return makeError(QStringLiteral("Сравнение версий остановлено пользователем."));
            }
            if (!sheetsOldMap.contains(sh)) {
                ++sheetStructureChanges;
                const auto &sNew = sheetsNewMap[sh];
                totalCellChanges += sNew.cells.size();
                for (const auto &cs : sNew.cells) {
                    if (!cs.formula.isEmpty()) hasFormulas = true;
                }
                sheetDiffs.append(QJsonObject{
                    {"sheet", sh},
                    {"change", QStringLiteral("added_sheet")},
                    {"rows_new", sNew.maxRow}
                });
                continue;
            }
            if (!sheetsNewMap.contains(sh)) {
                ++sheetStructureChanges;
                const auto &sOld = sheetsOldMap[sh];
                totalCellChanges += sOld.cells.size();
                for (const auto &cs : sOld.cells) {
                    if (!cs.formula.isEmpty()) hasFormulas = true;
                }
                sheetDiffs.append(QJsonObject{
                    {"sheet", sh},
                    {"change", QStringLiteral("removed_sheet")},
                    {"rows_old", sOld.maxRow}
                });
                continue;
            }

            const AiExcelSheetSnapshot &sOld = sheetsOldMap[sh];
            const AiExcelSheetSnapshot &sNew = sheetsNewMap[sh];
            QSet<qint64> keySet;
            for (auto it = sOld.cells.cbegin(); it != sOld.cells.cend(); ++it) keySet.insert(it.key());
            for (auto it = sNew.cells.cbegin(); it != sNew.cells.cend(); ++it) keySet.insert(it.key());
            QList<qint64> sortedKeys = keySet.values();
            std::sort(sortedKeys.begin(), sortedKeys.end());

            QJsonArray cellChanges;
            auto cellKind = [](const AiExcelCellSnapshot &c) -> QString {
                if (c.isError) return QStringLiteral("error");
                if (!c.formula.isEmpty()) return QStringLiteral("formula");
                if (c.hasNumeric) return QStringLiteral("number");
                if (!c.cachedValue.trimmed().isEmpty()) return QStringLiteral("string");
                return QStringLiteral("empty");
            };
            for (qint64 k : sortedKeys) {
                const bool inOld = sOld.cells.contains(k);
                const bool inNew = sNew.cells.contains(k);
                if (inOld && !inNew) {
                    const AiExcelCellSnapshot &cOld = sOld.cells[k];
                    if (!cOld.formula.isEmpty()) hasFormulas = true;
                    ++totalCellChanges;
                    if (emittedCellDiffs < maxDiffs) {
                        ++emittedCellDiffs;
                        const QString disp = cOld.formula.isEmpty() ? cOld.cachedValue : (QStringLiteral("=") + cOld.formula);
                        cellChanges.append(QJsonObject{
                            {"cell", cOld.ref},
                            {"address", QStringLiteral("%1!%2").arg(sh, cOld.ref)},
                            {"change", QStringLiteral("removed")},
                            {"old", disp},
                            {"new", QString()},
                            {"old_type", cellKind(cOld)},
                            {"old_formula", cOld.formula.isEmpty() ? QString() : (QStringLiteral("=") + cOld.formula)},
                            {"old_cached_value", cOld.cachedValue},
                            {"old_has_cache", cOld.hasCachedValue},
                            {"old_formula_uncertain", !cOld.formula.isEmpty() && !cOld.hasCachedValue},
                            {"hidden_row", cOld.isHiddenRow}
                        });
                    }
                    continue;
                }
                if (!inOld && inNew) {
                    const AiExcelCellSnapshot &cNew = sNew.cells[k];
                    if (!cNew.formula.isEmpty()) hasFormulas = true;
                    ++totalCellChanges;
                    if (emittedCellDiffs < maxDiffs) {
                        ++emittedCellDiffs;
                        const QString disp = cNew.formula.isEmpty() ? cNew.cachedValue : (QStringLiteral("=") + cNew.formula);
                        cellChanges.append(QJsonObject{
                            {"cell", cNew.ref},
                            {"address", QStringLiteral("%1!%2").arg(sh, cNew.ref)},
                            {"change", QStringLiteral("added")},
                            {"old", QString()},
                            {"new", disp},
                            {"new_type", cellKind(cNew)},
                            {"new_formula", cNew.formula.isEmpty() ? QString() : (QStringLiteral("=") + cNew.formula)},
                            {"new_cached_value", cNew.cachedValue},
                            {"new_has_cache", cNew.hasCachedValue},
                            {"new_formula_uncertain", !cNew.formula.isEmpty() && !cNew.hasCachedValue},
                            {"hidden_row", cNew.isHiddenRow}
                        });
                    }
                    continue;
                }

                const AiExcelCellSnapshot &cOld = sOld.cells[k];
                const AiExcelCellSnapshot &cNew = sNew.cells[k];
                const QString fOld = normFormula(cOld.formula);
                const QString fNew = normFormula(cNew.formula);
                if (!fOld.isEmpty() || !fNew.isEmpty()) hasFormulas = true;

                const bool formulaChanged = (fOld != fNew);
                const QString vOld = cOld.cachedValue.trimmed();
                const QString vNew = cNew.cachedValue.trimmed();
                const bool cacheChanged = (cOld.hasCachedValue != cNew.hasCachedValue) ||
                                          (vOld != vNew) ||
                                          (cOld.isError != cNew.isError);
                if (formulaChanged || cacheChanged) {
                    ++totalCellChanges;
                    if (emittedCellDiffs < maxDiffs) {
                        ++emittedCellDiffs;
                        const QString changeKind = formulaChanged
                            ? QStringLiteral("formula_changed")
                            : ((cOld.isError || cNew.isError) ? QStringLiteral("error_changed") : QStringLiteral("value_changed"));
                        const QString oldDisp = !fOld.isEmpty()
                            ? (vOld.isEmpty() ? (QStringLiteral("=") + fOld) : QStringLiteral("=%1 [%2]").arg(fOld, vOld))
                            : vOld;
                        const QString newDisp = !fNew.isEmpty()
                            ? (vNew.isEmpty() ? (QStringLiteral("=") + fNew) : QStringLiteral("=%1 [%2]").arg(fNew, vNew))
                            : vNew;
                        const QString cellRef = cNew.ref.isEmpty() ? cOld.ref : cNew.ref;
                        cellChanges.append(QJsonObject{
                            {"cell", cellRef},
                            {"address", QStringLiteral("%1!%2").arg(sh, cellRef)},
                            {"change", changeKind},
                            {"old", oldDisp},
                            {"new", newDisp},
                            {"old_type", cellKind(cOld)},
                            {"new_type", cellKind(cNew)},
                            {"old_formula", fOld.isEmpty() ? QString() : (QStringLiteral("=") + fOld)},
                            {"new_formula", fNew.isEmpty() ? QString() : (QStringLiteral("=") + fNew)},
                            {"old_cached_value", vOld},
                            {"new_cached_value", vNew},
                            {"old_has_cache", cOld.hasCachedValue},
                            {"new_has_cache", cNew.hasCachedValue},
                            {"old_formula_uncertain", !fOld.isEmpty() && !cOld.hasCachedValue},
                            {"new_formula_uncertain", !fNew.isEmpty() && !cNew.hasCachedValue},
                            {"hidden_row", cOld.isHiddenRow || cNew.isHiddenRow}
                        });
                    }
                }
            }

            const bool hiddenChanged = (sOld.hiddenRows != sNew.hiddenRows);
            const bool mergesChanged = (sOld.merges != sNew.merges);
            if (hiddenChanged || mergesChanged) {
                ++sheetStructureChanges;
            }
            if (!cellChanges.isEmpty() || hiddenChanged || mergesChanged) {
                sheetDiffs.append(QJsonObject{
                    {"sheet", sh},
                    {"change", QStringLiteral("modified")},
                    {"rows_old", sOld.maxRow},
                    {"rows_new", sNew.maxRow},
                    {"hidden_rows_changed", hiddenChanged},
                    {"merges_changed", mergesChanged},
                    {"changed_cells", cellChanges}
                });
            }
        }

        const bool changesTruncated = emittedCellDiffs < totalCellChanges;
        const bool identical = (totalCellChanges == 0 && sheetStructureChanges == 0);
        return makeOk(QJsonObject{
            {"comparison_type", QStringLiteral("excel")},
            {"label_old", labelOld},
            {"label_new", labelNew},
            {"complete", true},
            {"incomplete", false},
            {"input_truncated", false},
            {"changes_truncated", changesTruncated},
            {"recalculated", false},
            {"has_formulas", hasFormulas},
            {"comparison_scope", QStringLiteral("xlsx_cells_values_and_formulas_no_recalc")},
            {"identical", identical},
            {"total_cell_changes", totalCellChanges},
            {"sheet_diffs", sheetDiffs}
        });
    }

    // ── Branch 3: Word / PDF / Text paginated read + ordered structural/line LCS diff ──
    QJsonObject resOld, resNew;
    bool inputTruncOld = false, inputTruncNew = false;
    bool incompOld = false, incompNew = false;
    QStringList reasons;
    QString readErr;

    if (!readFullDocumentForCompare(oldPath, labelOld, maxReadChars, resOld, inputTruncOld, incompOld, reasons, readErr)) {
        return makeError(QStringLiteral("Не удалось прочитать старую версию (%1): %2").arg(labelOld, readErr));
    }
    if (!readFullDocumentForCompare(newPath, labelNew, maxReadChars, resNew, inputTruncNew, incompNew, reasons, readErr)) {
        return makeError(QStringLiteral("Не удалось прочитать новую версию (%1): %2").arg(labelNew, readErr));
    }

    const QString contentOld = flattenReadDocumentText(resOld);
    const QString contentNew = flattenReadDocumentText(resNew);
    const QStringList oldLines = splitNormalizedLines(contentOld);
    const QStringList newLines = splitNormalizedLines(contentNew);
    const QVector<TextDiffOp> ops = computeLineDiff(oldLines, newLines);

    int addedCount = 0;
    int removedCount = 0;
    int unchangedCount = 0;
    QJsonArray changes;
    bool changesTruncated = false;

    for (int i = 0; i < ops.size(); ++i) {
        const auto &op = ops[i];
        if (op.kind == '=') {
            ++unchangedCount;
            continue;
        }
        // Pair adjacent '-' followed by '+' into a cleaner "modified" entry when 1-to-1
        if (op.kind == '-' && i + 1 < ops.size() && ops[i + 1].kind == '+' &&
            (i + 2 >= ops.size() || ops[i + 2].kind == '=')) {
            ++removedCount;
            ++addedCount;
            if (changes.size() < maxDiffs) {
                changes.append(QJsonObject{
                    {"type", QStringLiteral("modified")},
                    {"line_old", op.lineOld},
                    {"line_new", ops[i + 1].lineNew},
                    {"old", op.text.left(500)},
                    {"new", ops[i + 1].text.left(500)}
                });
            } else {
                changesTruncated = true;
            }
            ++i;
            continue;
        }
        if (op.kind == '+') {
            ++addedCount;
            if (changes.size() < maxDiffs) {
                changes.append(QJsonObject{
                    {"type", QStringLiteral("added")},
                    {"line_new", op.lineNew},
                    {"text", op.text.left(500)}
                });
            } else {
                changesTruncated = true;
            }
        } else if (op.kind == '-') {
            ++removedCount;
            if (changes.size() < maxDiffs) {
                changes.append(QJsonObject{
                    {"type", QStringLiteral("removed")},
                    {"line_old", op.lineOld},
                    {"text", op.text.left(500)}
                });
            } else {
                changesTruncated = true;
            }
        }
    }

    const bool inputTruncated = inputTruncOld || inputTruncNew;
    QJsonArray unsupportedParts;
    {
        QSet<QString> unsup;
        for (const QJsonValue &v : resOld.value(QStringLiteral("unsupported_parts")).toArray()) unsup.insert(v.toString());
        for (const QJsonValue &v : resNew.value(QStringLiteral("unsupported_parts")).toArray()) unsup.insert(v.toString());
        QStringList ul = unsup.values();
        std::sort(ul.begin(), ul.end());
        unsupportedParts = QJsonArray::fromStringList(ul);
        if (!ul.isEmpty()) {
            reasons.append(QStringLiteral("Документ содержит неподдерживаемые для полного сравнения части: %1.")
                               .arg(ul.join(QStringLiteral(", "))));
        }
    }
    const bool incomplete = inputTruncated || incompOld || incompNew || !unsupportedParts.isEmpty();

    QJsonObject outObj{
        {"comparison_type", extOld == extNew ? extOld : QStringLiteral("text")},
        {"label_old", labelOld},
        {"label_new", labelNew},
        {"complete", !incomplete},
        {"incomplete", incomplete},
        {"input_truncated", inputTruncated},
        {"truncated_old", inputTruncOld},
        {"truncated_new", inputTruncNew},
        {"changes_truncated", changesTruncated},
        {"comparison_scope", (extOld == QStringLiteral("docx") && extNew == QStringLiteral("docx"))
                                 ? QStringLiteral("docx_body_ordered_blocks_and_headers")
                                 : QStringLiteral("extracted_text_lines")},
        {"lines_old", oldLines.size()},
        {"lines_new", newLines.size()},
        {"unchanged_lines", unchangedCount},
        {"added_lines", addedCount},
        {"removed_lines", removedCount},
        {"changes", changes},
        {"incomplete_reasons", QJsonArray::fromStringList(reasons)}
    };
    if (!unsupportedParts.isEmpty()) {
        outObj.insert(QStringLiteral("unsupported_parts"), unsupportedParts);
    }

    if (incomplete) {
        outObj.insert(QStringLiteral("identical"), QJsonValue::Null);
        return QJsonObject{
            {"ok", false},
            {"error", reasons.join(QStringLiteral("; "))},
            {"result", outObj}
        };
    }

    outObj.insert(QStringLiteral("identical"), addedCount == 0 && removedCount == 0);
    return makeOk(outObj);
}
