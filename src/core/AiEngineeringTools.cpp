#include "AiEngineeringTools.h"
#include "AiCadOfficeEngine.h"
#include "documents/AiPdfDocumentReader.h"
#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"
#include "documents/AiOoxmlPackage.h"
#include "AiToolCancellation.h"
#include "AiWebTools.h"
#include "engineering/AiCalcInputReader.h"
#include "engineering/AiCalcRegistry.h"
#include "engineering/AiEngineeringSolver.h"
#include "intl/AiUnitCatalog.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QImage>
#include <QPdfDocument>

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

// Rounded value for display. A small value keeps significant digits: 2.5 mm2 = 2.5e-6 m2 must not become 3e-6 or 0.
double displayValue(double v, int decimals, int significant)
{
    if (!std::isfinite(v) || v == 0.0 || std::fabs(v) >= 1e15) return v;
    const int magnitude = static_cast<int>(std::floor(std::log10(std::fabs(v))));
    const int needed = significant - 1 - magnitude;
    if (needed <= decimals) return roundToDecimals(v, decimals);
    return QString::number(v, 'e', significant - 1).toDouble();
}

bool isIdentifierChar(QChar c) { return c.isLetterOrNumber() || c == QChar('_'); }

// Replaces parameter names in an expression by their values. Names are matched exactly first; another letter case is
// accepted only when it is unique, because D and d are usually two different sizes.
bool substituteParams(const QString &expr, const QJsonObject &params, QString *out, QString *err, QStringList *warnings)
{
    static const QSet<QString> kConstants = {QStringLiteral("pi"), QStringLiteral("e"), QStringLiteral("g"),
                                             QStringLiteral("sqrt2"), QStringLiteral("sqrt3")};
    QHash<QString, QString> values;
    for (auto it = params.constBegin(); it != params.constEnd(); ++it) {
        const AiCalcInput::ParsedNumber number = AiCalcInput::parseNumber(it.value());
        if (number.status != AiCalcInput::ParsedNumber::Ok || !number.suffix.isEmpty()) {
            *err = QStringLiteral("Параметр '%1': ожидается число без единицы измерения.").arg(it.key());
            return false;
        }
        values.insert(it.key(), QLatin1Char('(') + QString::number(number.value, 'g', 17) + QLatin1Char(')'));
    }
    QSet<QString> used;
    QString result;
    for (int i = 0; i < expr.size();) {
        const QChar c = expr.at(i);
        if (!isIdentifierChar(c) || c.isDigit()) {
            // A number with its exponent is copied whole: the "e" in 1e5 is not a name.
            const int start = i++;
            if (c.isDigit()) {
                while (i < expr.size() && (expr.at(i).isDigit() || expr.at(i) == QChar('.'))) ++i;
                if (i < expr.size() && expr.at(i).toLower() == QChar('e')) {
                    int k = i + 1;
                    if (k < expr.size() && (expr.at(k) == QChar('+') || expr.at(k) == QChar('-'))) ++k;
                    if (k < expr.size() && expr.at(k).isDigit()) {
                        i = k;
                        while (i < expr.size() && expr.at(i).isDigit()) ++i;
                    }
                }
            }
            result += expr.mid(start, i - start);
            continue;
        }
        const int start = i;
        while (i < expr.size() && isIdentifierChar(expr.at(i))) ++i;
        const QString name = expr.mid(start, i - start);
        int next = i;
        while (next < expr.size() && expr.at(next).isSpace()) ++next;
        const bool isCall = next < expr.size() && expr.at(next) == QChar('(');
        if (isCall) {
            result += name;
            continue;
        }
        QString key = values.contains(name) ? name : QString();
        if (key.isEmpty()) {
            QStringList similar;
            for (auto it = values.constBegin(); it != values.constEnd(); ++it)
                if (it.key().compare(name, Qt::CaseInsensitive) == 0) similar.append(it.key());
            if (similar.size() > 1 || (!similar.isEmpty() && kConstants.contains(name))) {
                similar.sort();
                *err = QStringLiteral("Имя '%1' в выражении не совпадает по регистру с параметрами: %2. Используйте одинаковое написание.")
                           .arg(name, similar.join(QStringLiteral(", ")));
                return false;
            }
            if (similar.size() == 1) key = similar.first();
        }
        if (key.isEmpty()) {
            result += name;
            continue;
        }
        used.insert(key);
        result += values.value(key);
    }
    for (auto it = params.constBegin(); it != params.constEnd(); ++it)
        if (!used.contains(it.key())) warnings->append(QStringLiteral("Параметр '%1' не используется в выражении.").arg(it.key()));
    *out = result;
    return true;
}

// Reads named numeric parameters of a formula. A value that is present but unreadable is an error, never a default.
class FormulaParams
{
public:
    explicit FormulaParams(const QJsonObject &params) : mParams(params) {}

    bool has(const QStringList &names) const
    {
        for (const QString &name : names)
            if (present(name)) return true;
        return false;
    }

    double number(const QStringList &names, const char *unit, double defaultValue)
    {
        bool found = false;
        double value = defaultValue;
        for (const QString &name : names) {
            mUsed.insert(name);
            if (!present(name)) continue;
            const AiCalcInput::ParsedNumber n = AiCalcInput::parseNumber(mParams.value(name));
            double converted = 0.0;
            if (n.status != AiCalcInput::ParsedNumber::Ok || !convert(n, QLatin1String(unit), &converted)) {
                mErrors.append(QStringLiteral("параметр %1 не удалось прочитать как число%2").arg(name, *unit ? QStringLiteral(" в %1").arg(QLatin1String(unit)) : QString()));
                continue;
            }
            if (found && std::fabs(value - converted) > 1e-9 * std::max(std::fabs(value), std::fabs(converted)))
                mErrors.append(QStringLiteral("параметр %1 задан дважды с разными значениями").arg(names.first()));
            value = converted;
            found = true;
        }
        return value;
    }

    QString error() const { return mErrors.join(QStringLiteral("; ")); }

    QStringList unknownNames() const
    {
        QStringList names;
        for (auto it = mParams.constBegin(); it != mParams.constEnd(); ++it)
            if (!mUsed.contains(it.key())) names.append(it.key());
        return names;
    }

private:
    QJsonObject mParams;
    QSet<QString> mUsed;
    QStringList mErrors;

    bool present(const QString &name) const
    {
        const QJsonValue v = mParams.value(name);
        return !v.isUndefined() && !v.isNull() && !(v.isString() && v.toString().trimmed().isEmpty());
    }

    static bool convert(const AiCalcInput::ParsedNumber &n, const QString &unit, double *out)
    {
        *out = n.value;
        if (n.suffix.isEmpty()) return true;
        if (AiCalcInput::convertUnitSuffix(n.value, n.suffix, unit, out)) return true;
        const AiUnitConversionResult r = AiUnitCatalog::convert(n.value, n.suffix, unit, AiUnitProfile::StrictUnambiguous);
        *out = r.value;
        return r.ok;
    }
};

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

    // Checked after every step: 1/(1e200*1e200) would otherwise turn an overflow into a plausible 0.
    double finite(double v)
    {
        if (mError.isEmpty() && !std::isfinite(v))
            mError = QStringLiteral("Результат вычисления не является конечным числом (NaN/Inf).");
        return v;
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
                lhs = finite(lhs + parseMulDiv());
            } else if (c == QChar('-') || c == QChar(0x2212)) {
                ++mPos;
                lhs = finite(lhs - parseMulDiv());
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
                lhs = finite(lhs * parseUnary());
            } else if (c == QChar('/') || c == QChar(0x00F7)) {
                ++mPos;
                const double rhs = parseUnary();
                if (!mError.isEmpty()) return 0.0;
                if (std::fabs(rhs) < 1e-300) {
                    mError = QStringLiteral("Деление на ноль.");
                    return 0.0;
                }
                lhs = finite(lhs / rhs);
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
        const QString written = mSrc.mid(start, mPos - start);
        const QString ident = written.toLower();

        if (match(QStringLiteral("("))) {
            QVector<double> fnArgs;
            QChar separator;
            if (!match(QStringLiteral(")"))) {
                while (mError.isEmpty()) {
                    fnArgs.append(parseAddSub());
                    if (!mError.isEmpty()) return 0.0;
                    const QChar next = peek();
                    if (next == QChar(',') || next == QChar(';')) {
                        if (!separator.isNull() && separator != next) {
                            mError = QStringLiteral("В вызове %1() смешаны ',' и ';'. Десятичный разделитель в выражении - точка.").arg(ident);
                            return 0.0;
                        }
                        separator = next;
                        ++mPos;
                        continue;
                    }
                    if (match(QStringLiteral(")"))) {
                        break;
                    }
                    mError = QStringLiteral("Ожидалась ',' или ')' в вызове функции %1().").arg(ident);
                    return 0.0;
                }
            }
            return finite(evalFunction(ident, fnArgs));
        }

        // Constants
        if (ident == QStringLiteral("pi")) return kPi;
        // E and G usually mean elastic moduli, so only the lower-case letters are constants.
        if (written == QStringLiteral("e")) return kEuler;
        if (written == QStringLiteral("g")) return kGravity;
        if (ident == QStringLiteral("sqrt2")) return std::sqrt(2.0);
        if (ident == QStringLiteral("sqrt3")) return std::sqrt(3.0);

        mError = QStringLiteral("Неизвестная константа или переменная '%1'.").arg(written);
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
        if (fn == QStringLiteral("log")) {
            if (a.size() != 2) {
                mError = QStringLiteral("log(x) неоднозначен (десятичный или натуральный). Используйте ln(x), log10(x) или log(x, основание).");
                return 0.0;
            }
            if (a[0] <= 0.0 || a[1] <= 0.0 || a[1] == 1.0) { mError = QStringLiteral("log(): аргумент и основание должны быть > 0, основание не равно 1."); return 0.0; }
            return std::log(a[0]) / std::log(a[1]);
        }
        if (fn == QStringLiteral("log10") || fn == QStringLiteral("lg")) {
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
            if (a.size() == 2) {
                if (a[1] != std::round(a[1]) || std::fabs(a[1]) > 12.0) {
                    mError = QStringLiteral("round(x, n): n - целое число от -12 до 12.");
                    return 0.0;
                }
                const double p = std::pow(10.0, std::fabs(a[1]));
                return a[1] >= 0.0 ? std::round(a[0] * p) / p : std::round(a[0] / p) * p;
            }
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
// Curated RF Normative Registry (high-frequency superseded GOST/SP/SNiP/SanPiN/PP)
// ============================================================================
struct OutdatedNormEntry {
    QString key;         // normalized key, e.g. "ГОСТ Р 21.1101-2013"
    QString replacement; // current active edition
    QString note;        // brief explanation
    bool checked = false; // compared with a public source (docs/audit/RECON.md)
};

/// "CП60.13330.2016" (Latin C, no space), "ГОСТ Р21.1101–2013" -> the usual spelling.
QString canonicalNormCipher(QString s)
{
    s = s.simplified();
    for (const char16_t dash : {u'\u2010', u'\u2011', u'\u2012', u'\u2013', u'\u2014', u'\u2212'}) s.replace(QChar(dash), QLatin1Char('-'));
    static const QRegularExpression pp(QStringLiteral("^(?:ПП\\s*РФ|Постановлени.*Правительства).*?(\\d+)$"), QRegularExpression::CaseInsensitiveOption);
    if (const auto m = pp.match(s); m.hasMatch()) return QStringLiteral("ПП РФ № ") + m.captured(1);
    static const QRegularExpression fz(QStringLiteral("^(?:№\\s*)?(?:ФЗ|Федеральн.*закон\\p{L}*)?.*?(\\d+)(?:-ФЗ)?$"), QRegularExpression::CaseInsensitiveOption);
    if (s.contains(QStringLiteral("ФЗ"), Qt::CaseInsensitive) || s.startsWith(QStringLiteral("Федеральн"), Qt::CaseInsensitive)) {
        if (const auto m = fz.match(s); m.hasMatch()) return QStringLiteral("ФЗ № %1-ФЗ").arg(m.captured(1));
    }
    static const QList<QPair<QRegularExpression, QString>> prefixes = [] {
        QList<QPair<QRegularExpression, QString>> l;
        const auto add = [&l](const char *re, const char *name) {
            l.append({QRegularExpression(QStringLiteral("^(?:%1)\\s*(?=\\S)").arg(QString::fromUtf8(re)), QRegularExpression::CaseInsensitiveOption), QString::fromUtf8(name) + QLatin1Char(' ')});
        };
        add("(?:Г[OО][CС][TТ]|GOST)\\s*(?:[PР]|R)(?=\\s|\\d)", "ГОСТ Р");
        add("(?:Г[OО][CС][TТ]|GOST)", "ГОСТ");
        add("[CС][HН]и?П", "СНиП");
        add("[CС]ан\\s*Пи[HН]", "СанПиН");
        add("[CС]П", "СП");
        add("[HН]ПБ", "НПБ");
        add("[BВ][CС][HН]", "ВСН");
        return l;
    }();
    for (const auto &p : prefixes) {
        const auto m = p.first.match(s);
        if (m.hasMatch()) return p.second + s.mid(m.capturedLength());
    }
    return s;
}

QString normalizeNormKey(const QString &s)
{
    return canonicalNormCipher(s).remove(QLatin1Char('*')).toUpper().trimmed();
}

const QHash<QString, OutdatedNormEntry> &outdatedNormRegistry()
{
    static const QHash<QString, OutdatedNormEntry> reg = []() {
        const QList<OutdatedNormEntry> list = {
            // СПДС / ЕСКД
            {"ГОСТ Р 21.1101-2013", "ГОСТ Р 21.101-2026", "Отменён с 01.01.2021; заменивший его ГОСТ Р 21.101-2020 действовал до 01.04.2026", true},
            {"ГОСТ Р 21.1101-2009", "ГОСТ Р 21.101-2026", "Устаревшая редакция СПДС", true},
            {"ГОСТ 21.1101-2013",   "ГОСТ Р 21.101-2026", "В РФ с 01.04.2026 действует ГОСТ Р 21.101-2026", true},
            {"ГОСТ 21.101-97",      "ГОСТ Р 21.101-2026", "Отменённый стандарт СПДС", true},
            {"ГОСТ Р 21.101-2020",  "ГОСТ Р 21.101-2026", "Заменён с 01.04.2026 — основные требования к ПД и РД", true},
            {"ГОСТ 21.110-95",      "ГОСТ 21.110-2013",   "Спецификация оборудования, изделий и материалов"},
            {"ГОСТ 21.501-93",      "ГОСТ 21.501-2018",   "Правила выполнения РД АР и КР"},
            {"ГОСТ 21.501-2011",    "ГОСТ 21.501-2018",   "Заменён на ГОСТ 21.501-2018"},
            {"ГОСТ 21.508-93",      "ГОСТ 21.508-2020",   "Правила выполнения РД генеральных планов"},
            {"ГОСТ 21.602-2003",    "ГОСТ 21.602-2016",   "Правила выполнения РД ОВиК", true},
            {"ГОСТ 21.601-79",      "ГОСТ 21.601-2011",   "Правила выполнения РД ВК"},
            {"ГОСТ 21.613-88",      "ГОСТ 21.613-2014",   "Правила выполнения РД силового электрооборудования"},
            {"ГОСТ 21.608-84",      "ГОСТ 21.608-2021",   "Правила выполнения РД внутреннего электроосвещения", true},
            {"ГОСТ 21.608-2014",    "ГОСТ 21.608-2021",   "Заменён с 01.01.2022", true},
            {"ГОСТ 21.204-93",      "ГОСТ 21.204-2020",   "Условные графические обозначения на генпланах"},
            {"ГОСТ 2.105-95",       "ГОСТ Р 2.105-2019",  "Общие требования к текстовым документам"},
            {"ГОСТ 2.104-2006",     "ГОСТ Р 2.104-2023",  "Основные надписи ЕСКД"},
            {"ГОСТ 2.106-96",       "ГОСТ Р 2.106-2019",  "Текстовые документы ЕСКД", true},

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
            {"СНИП 2.04.05-91",     "СП 60.13330.2020",   "Отопление, вентиляция и кондиционирование воздуха", true},
            {"СНИП 41-01-2003",     "СП 60.13330.2020",   "Отопление, вентиляция и кондиционирование", true},
            {"СП 60.13330.2012",    "СП 60.13330.2020",   "Заменён на СП 60.13330.2020", true},
            {"СП 60.13330.2016",    "СП 60.13330.2020",   "Заменён на СП 60.13330.2020", true},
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
            {"СНИП 23-01-99",       "СП 131.13330.2025",  "Строительная климатология", true},
            {"СП 131.13330.2012",   "СП 131.13330.2025",  "Заменён на СП 131.13330.2025", true},
            {"СП 131.13330.2018",   "СП 131.13330.2025",  "Заменён на СП 131.13330.2025", true},
            {"СП 131.13330.2020",   "СП 131.13330.2025",  "Заменён на СП 131.13330.2025 (приказ № 470/пр от 08.08.2025)", true},
            {"СНИП 23-05-95",       "СП 52.13330.2016",   "Естественное и искусственное освещение"},
            {"СП 52.13330.2011",    "СП 52.13330.2016",   "Заменён на СП 52.13330.2016"},

            // Архитектура, генплан, дороги, МГН, ПОС, электрика
            {"СНИП 2.07.01-89",     "СП 42.13330.2026",   "Градостроительство", true},
            {"СП 42.13330.2011",    "СП 42.13330.2026",   "Заменён на СП 42.13330.2026", true},
            {"СП 42.13330.2016",    "СП 42.13330.2026",   "Заменён с 12.07.2026", true},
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
    for (const char *kind : {"footnotes", "endnotes"}) {
        for (const QJsonValue &nv : r.value(QLatin1String(kind)).toArray()) {
            const QString t = nv.toObject().value(QStringLiteral("text")).toString().trimmed();
            if (!t.isEmpty()) lines << QStringLiteral("[Сноска %1] %2").arg(nv.toObject().value(QStringLiteral("number")).toInt()).arg(t);
        }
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
    QStringList geomUnchecked; // content the geometry comparison could not look into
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
            {"change_zones", gr.value("change_zones")},
            {"tolerance_mm", gr.value("tolerance_mm")},
            {"units_old", gr.value("units_old")},
            {"units_new", gr.value("units_new")},
            {"units_changed", gr.value("units_changed")},
            {"paper_space_changes_count", gr.value("paper_space_changes_count")},
            {"paper_space_changes", gr.value("paper_space_changes")},
            {"block_definition_changes_count", gr.value("block_definition_changes_count")},
            {"block_definition_changes", gr.value("block_definition_changes")}
        });
        geomIdentical = gr.value("identical").toBool(false);
        if (!gr.value("complete").toBool(true)) {
            for (const QJsonValue &rv : gr.value("incomplete_reasons").toArray()) geomUnchecked << rv.toString();
            if (geomUnchecked.isEmpty()) geomUnchecked << QStringLiteral("Часть геометрии DWG не удалось сравнить.");
        }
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

    const bool noMetadataChanges = (totalChanges == 0) &&
                                   (o.value("total_entities").toInt() == n.value("total_entities").toInt());
    if (!geomUnchecked.isEmpty()) {
        // Found differences stay useful; "identical" may not be claimed for content nobody compared.
        dwgCmpResult.insert("complete", false);
        dwgCmpResult.insert("incomplete", true);
        dwgCmpResult.insert("incomplete_reasons", QJsonArray::fromStringList(geomUnchecked));
    }
    const QJsonObject gd = dwgCmpResult.value("geometric_diff").toObject();
    const bool geometryChanged = gd.value("total_changes").toInt() > 0 || gd.value("paper_space_changes_count").toInt() > 0 ||
                                 gd.value("block_definition_changes_count").toInt() > 0 || gd.value("units_changed").toBool();
    if (!geomUnchecked.isEmpty() && noMetadataChanges && !geometryChanged) {
        dwgCmpResult.insert("identical", QJsonValue::Null);
    } else {
        dwgCmpResult.insert("identical", noMetadataChanges && geomIdentical);
    }

    return QJsonObject{
        {"ok", true},
        {"result", dwgCmpResult}
    };
}

/// Pages whose text layer is the same but whose image differs (scans, drawings, pictures). False when something differs.
bool comparePdfAppearance(const QString &oldPath, const QString &newPath, int maxDiffs, QJsonArray &changes, QString &notComparedOut)
{
    constexpr int kMaxPages = 200;
    if (!AiPdfDocumentReader::ensurePdfRuntime()) {
        notComparedOut = QStringLiteral("Изображения страниц PDF не сравнивались: модуль Qt PDF недоступен.");
        return true;
    }
    QPdfDocument a, b;
    if (a.load(oldPath) != QPdfDocument::Error::None || b.load(newPath) != QPdfDocument::Error::None) {
        notComparedOut = QStringLiteral("Изображения страниц PDF не сравнивались: файл не открывается.");
        return true;
    }
    bool same = true;
    if (a.pageCount() != b.pageCount()) {
        same = false;
        changes.append(QJsonObject{{"type", QStringLiteral("page_count_changed")}, {"text", QStringLiteral("Страниц было %1, стало %2.").arg(a.pageCount()).arg(b.pageCount())}});
    }
    const int pages = qMin(a.pageCount(), b.pageCount());
    for (int i = 0; i < qMin(pages, kMaxPages); ++i) {
        if (AiToolCancellation::isCancelled()) {
            notComparedOut = QStringLiteral("Сравнение версий остановлено пользователем.");
            return same;
        }
        if (AiPdfDocumentReader::pageText(a, i) != AiPdfDocumentReader::pageText(b, i)) continue; // reported by the comparison of lines
        const QSize pxA = AiPdfDocumentReader::computeRenderPixelSize(a.pagePointSize(i), 100, 0);
        const QSize pxB = AiPdfDocumentReader::computeRenderPixelSize(b.pagePointSize(i), 100, 0);
        const QImage imageA = AiPdfDocumentReader::renderPage(a, i, pxA), imageB = AiPdfDocumentReader::renderPage(b, i, pxB);
        if (imageA.isNull() || imageB.isNull()) {
            notComparedOut = QStringLiteral("Страница %1 не отрисована: её изображение не сравнено.").arg(i + 1);
            return same;
        }
        if (imageA == imageB) continue;
        same = false;
        if (changes.size() < maxDiffs) {
            changes.append(QJsonObject{{"type", QStringLiteral("page_image_changed")}, {"page", i + 1},
                                       {"text", QStringLiteral("Страница %1: текстовый слой совпадает или отсутствует, изображение различается. Что именно изменилось, сравните глазами.").arg(i + 1)}});
        }
    }
    if (pages > kMaxPages) {
        notComparedOut = QStringLiteral("Изображения сравнены только на первых %1 страницах из %2.").arg(kMaxPages).arg(pages);
    }
    return same;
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

    QJsonArray allHeadersFooters, allFootnotes, allEndnotes;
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
            allFootnotes = r.value(QStringLiteral("footnotes")).toArray();
            allEndnotes = r.value(QStringLiteral("endnotes")).toArray();
        }
        for (const QJsonValue &uv : r.value(QStringLiteral("unsupported_parts")).toArray()) {
            unsupportedSet.insert(uv.toString());
        }
        for (const QJsonValue &w : r.value(QStringLiteral("warnings")).toArray()) { // the reader names what a damaged file has lost
            const QString why = QStringLiteral("%1: %2").arg(sideLabel, w.toString());
            incompleteOut = true;
            if (!reasonsOut.contains(why)) reasonsOut << why;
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
    combinedOut.insert(QStringLiteral("footnotes"), allFootnotes);
    combinedOut.insert(QStringLiteral("endnotes"), allEndnotes);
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
    const AiUnitConversionResult res = AiUnitCatalog::convert(
        value, fromUnit, toUnit, AiUnitProfile::MetricIso);
    if (!res.ok) {
        if (errOut) *errOut = res.error;
        return false;
    }
    if (outVal) *outVal = res.value;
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
        if (args.contains("script") || args.contains("code")) mode = QStringLiteral("notebook");
        else if (args.contains("items")) mode = QStringLiteral("table_sum");
        else if (args.contains("from_unit") && args.contains("to_unit")) mode = QStringLiteral("convert");
        else if (!formulaName.isEmpty()) mode = QStringLiteral("formula");
        else mode = QStringLiteral("expression");
    }

    if (mode == QLatin1String("notebook") || mode == QLatin1String("script") || mode == QLatin1String("solver")) {
        return AiEngineeringSolver::execute(args);
    }

    int precision = 6;
    bool precisionGiven = false;
    if (args.contains("precision") && !args.value("precision").isNull()) {
        const AiCalcInput::ParsedNumber n = AiCalcInput::parseNumber(args.value("precision"));
        if (n.status != AiCalcInput::ParsedNumber::Ok || !n.suffix.isEmpty())
            return makeError(QStringLiteral("precision: ожидается число знаков после запятой (0..12)."));
        precision = static_cast<int>(std::lround(std::clamp(n.value, 0.0, 12.0)));
        precisionGiven = true;
    }
    const auto shown = [&](double v) { return displayValue(v, precision, precisionGiven ? 3 : 6); };

    if (args.contains("params") && !args.value("params").isNull() && !args.value("params").isObject())
        return makeError(QStringLiteral("params: ожидается объект {имя: значение}."));

    // mode="formula" with an expression instead of a formula name is an expression with parameters.
    if (mode == QStringLiteral("formula") && formulaName.isEmpty() && !args.value("expression").toString().trimmed().isEmpty())
        mode = QStringLiteral("expression");

    // ── Mode 1: Expression(s) evaluation ──
    if (mode == QStringLiteral("expression") || mode == QStringLiteral("expressions") || mode == QStringLiteral("expr")) {
        const QJsonObject params = args.value("params").toObject();
        // Returns {expression, value, raw_value, ...} or {expression, error}.
        const auto evaluate = [&](const QString &expr) {
            QJsonObject r{{"expression", expr}};
            QString evaluated = expr;
            QString err;
            QStringList warnings;
            double val = 0.0;
            if ((params.isEmpty() || substituteParams(expr, params, &evaluated, &err, &warnings)) && evaluateExpression(evaluated, &val, &err)) {
                if (evaluated != expr) r.insert("evaluated_expression", evaluated);
                r.insert("value", shown(val));
                r.insert("raw_value", val);
                if (!warnings.isEmpty()) r.insert("warnings", QJsonArray::fromStringList(warnings));
            } else {
                r.insert("error", err);
            }
            return r;
        };

        const QJsonArray batch = args.value("expressions").toArray();
        if (!batch.isEmpty()) {
            QJsonArray results;
            int errCount = 0;
            for (const QJsonValue &ev : batch) {
                QJsonObject r = evaluate(ev.toString().trimmed());
                const bool ok = !r.contains("error");
                r.insert("ok", ok);
                if (!ok) ++errCount;
                results.append(r);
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
        QJsonObject r = evaluate(expr);
        if (r.contains("error")) return makeError(r.value("error").toString());
        r.insert("mode", QStringLiteral("expression"));
        return makeOk(r);
    }

    // ── Mode 2: Unit conversion (delegated to INT01 AiUnitCatalog) ──
    if (mode == QStringLiteral("convert") || mode == QStringLiteral("units")) {
        bool profileOk = true;
        if (args.contains("unit_profile")) AiUnitCatalog::parseProfile(args.value("unit_profile").toString(), &profileOk);
        if (!profileOk) {
            return makeError(QStringLiteral("Неизвестный unit_profile '%1'. Доступны: strict_unambiguous, metric_iso, imperial_us, imperial_uk.")
                                 .arg(args.value("unit_profile").toString()));
        }
        const AiUnitProfile profile = args.value("strict_units").toBool(false)
            ? AiUnitProfile::StrictUnambiguous
            : (args.contains("unit_profile")
                   ? AiUnitCatalog::parseProfile(args.value("unit_profile").toString())
                   : AiUnitProfile::MetricIso);

        const QString archLen = args.value("architectural_length").toString().trimmed();
        if (!archLen.isEmpty()) {
            double meters = 0.0;
            QString err;
            if (!AiUnitCatalog::parseArchitecturalLength(archLen, &meters, &err)) {
                return makeError(err);
            }
            const QString toU = args.value("to_unit").toString(QStringLiteral("m")).trimmed();
            const AiUnitConversionResult conv = AiUnitCatalog::convert(meters, QStringLiteral("m"), toU, profile);
            if (!conv.ok) {
                return makeError(conv.error);
            }
            return makeOk(QJsonObject{
                {"mode", QStringLiteral("convert")},
                {"architectural_length", archLen},
                {"meters", meters},
                {"to_unit", conv.toCanonicalId},
                {"value", shown(conv.value)},
                {"raw_value", conv.value},
                {"dimension", conv.dimensionId}
            });
        }

        const AiCalcInput::ParsedNumber input = AiCalcInput::parseNumber(args.value("value"));
        if (input.status == AiCalcInput::ParsedNumber::Ambiguous) {
            return makeError(QStringLiteral("value '%1' неоднозначно: запятая может быть десятичной или разделять тысячи.").arg(args.value("value").toString()));
        }
        if (input.status != AiCalcInput::ParsedNumber::Ok) {
            return makeError(QStringLiteral("Не указано числовое значение value для конвертации."));
        }
        const double inputVal = input.value;
        QString fromU = args.value("from_unit").toString().trimmed();
        if (fromU.isEmpty()) fromU = input.suffix;
        else if (!input.suffix.isEmpty() && input.suffix != fromU) {
            return makeError(QStringLiteral("Единица в value ('%1') не совпадает с from_unit ('%2').").arg(input.suffix, fromU));
        }
        const QString toU = args.value("to_unit").toString().trimmed();
        const AiUnitConversionResult res = AiUnitCatalog::convert(inputVal, fromU, toU, profile);
        if (!res.ok) {
            QJsonObject errObj = makeError(res.error);
            if (res.ambiguous || res.clarificationRequired) {
                errObj.insert(QStringLiteral("ambiguous"), res.ambiguous);
                errObj.insert(QStringLiteral("clarification_required"), res.clarificationRequired);
                errObj.insert(QStringLiteral("candidate_ids"), QJsonArray::fromStringList(res.candidateIds));
            }
            return errObj;
        }
        return makeOk(QJsonObject{
            {"mode", QStringLiteral("convert")},
            {"input_value", inputVal},
            {"from_unit", fromU},
            {"to_unit", toU},
            {"from_canonical_id", res.fromCanonicalId},
            {"to_canonical_id", res.toCanonicalId},
            {"dimension", res.dimensionId},
            {"value", shown(res.value)},
            {"raw_value", res.value},
            {"formatted", QStringLiteral("%1 %2 = %3 %4")
                              .arg(QString::number(inputVal, 'g', 10), fromU,
                                   QString::number(shown(res.value), 'g', 10), toU)}
        });
    }

    // ── Mode 3: Table / BOQ / Specification sum & VAT verification ──
    if (mode == QStringLiteral("table_sum") || mode == QStringLiteral("spec_check")) {
        const QJsonArray items = args.value("items").toArray();
        if (items.isEmpty()) {
            return makeError(QStringLiteral("Передайте непустой массив items [{name, qty, unit_price?, unit_weight?, total?}]."));
        }

        QStringList problems;
        QStringList warnings;
        // Reads the first filled cell among the aliases. Dashes and empty text mean "no value".
        const auto readCell = [&](const QJsonObject &row, const QStringList &names, const QString &where, bool *present, QString *suffix) {
            *present = false;
            double value = 0.0;
            for (const QString &name : names) {
                const QJsonValue v = row.value(name);
                const QString text = v.toString().trimmed();
                if (v.isUndefined() || v.isNull()) continue;
                if (v.isString() && (text.isEmpty() || text == QLatin1String("-") || text == QStringLiteral("–") || text == QStringLiteral("—"))) continue;
                const AiCalcInput::ParsedNumber n = AiCalcInput::parseNumber(v);
                const QString unit = n.suffix.toLower();
                if (n.status != AiCalcInput::ParsedNumber::Ok || unit.startsWith(QStringLiteral("тыс")) || unit.startsWith(QStringLiteral("млн"))) {
                    problems.append(QStringLiteral("%1, %2: '%3'").arg(where, name, v.isString() ? text : QStringLiteral("?")));
                    continue;
                }
                if (*present && std::fabs(value - n.value) > 1e-9 * std::max(std::fabs(value), std::fabs(n.value)))
                    problems.append(QStringLiteral("%1: %2 заданы разными значениями").arg(where, names.join(QLatin1Char('/'))));
                if (!*present) {
                    value = n.value;
                    *suffix = n.suffix;
                }
                *present = true;
            }
            return value;
        };
        const QString inputData = QStringLiteral("исходные данные");

        bool vatGiven = false;
        QString vatSuffix;
        const double vatRate = readCell(args, {QStringLiteral("vat_rate")}, inputData, &vatGiven, &vatSuffix);
        if (vatGiven && (vatRate < 0.0 || vatRate > 100.0 || (vatRate > 0.0 && vatRate < 1.0) || (!vatSuffix.isEmpty() && vatSuffix != QLatin1String("%")))) {
            return makeError(QStringLiteral("vat_rate задаётся в процентах от 1 до 100 (например 20), получено '%1'.").arg(args.value("vat_rate").toVariant().toString()));
        }
        const QJsonValue vatIncludedValue = args.value("vat_included");
        const QString vatIncludedText = vatIncludedValue.toString().trimmed().toLower();
        if (vatIncludedValue.isString() && vatIncludedText != QLatin1String("true") && vatIncludedText != QLatin1String("false")) {
            return makeError(QStringLiteral("vat_included: ожидается true или false."));
        }
        const bool vatIncluded = vatIncludedValue.toBool(false) || vatIncludedText == QLatin1String("true");

        double totalQty = 0.0;
        double subtotalCost = 0.0;
        double totalWeight = 0.0;
        bool hasPrice = false;
        bool hasWeight = false;
        QJsonArray rowsOut;
        QJsonArray rowDiscrepancies;
        QStringList assumedQtyRows, emptyRows, pricelessRows, weightlessRows;
        QSet<QString> unusedNumbers;
        static const QSet<QString> kUsedKeys = {
            QStringLiteral("qty"), QStringLiteral("quantity"), QStringLiteral("unit_price"), QStringLiteral("price"),
            QStringLiteral("unit_weight"), QStringLiteral("weight"), QStringLiteral("total"), QStringLiteral("sum"), QStringLiteral("amount"),
            QStringLiteral("pos"), QStringLiteral("position"), QStringLiteral("number"), QStringLiteral("no"), QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("code")};

        for (int i = 0; i < items.size(); ++i) {
            const QString where = QStringLiteral("строка %1").arg(i + 1);
            if (!items.at(i).isObject()) {
                problems.append(QStringLiteral("%1: не объект {name, qty, ...}").arg(where));
                continue;
            }
            const QJsonObject it = items.at(i).toObject();
            const QString name = it.value("name").toString(QStringLiteral("Поз. %1").arg(i + 1));
            for (auto cell = it.constBegin(); cell != it.constEnd(); ++cell)
                if (cell.value().isDouble() && !kUsedKeys.contains(cell.key())) unusedNumbers.insert(cell.key());

            QString suffix;
            bool hasQty = false;
            double qty = readCell(it, {QStringLiteral("qty"), QStringLiteral("quantity")}, where, &hasQty, &suffix);
            if (suffix == QLatin1String("%")) problems.append(QStringLiteral("%1: количество в процентах").arg(where));

            bool pOk = false;
            const double unitPrice = readCell(it, {QStringLiteral("unit_price"), QStringLiteral("price")}, where, &pOk, &suffix);
            bool wOk = false;
            QString weightUnit;
            double unitWeight = readCell(it, {QStringLiteral("unit_weight"), QStringLiteral("weight")}, where, &wOk, &weightUnit);
            if (wOk && !weightUnit.isEmpty()) {
                const AiUnitConversionResult kg = AiUnitCatalog::convert(unitWeight, weightUnit, QStringLiteral("kg"), AiUnitProfile::MetricIso);
                if (kg.ok) unitWeight = kg.value;
                else problems.append(QStringLiteral("%1: масса в неизвестной единице '%2'").arg(where, weightUnit));
                if (kg.ok && kg.fromCanonicalId != QLatin1String("kg"))
                    warnings.append(QStringLiteral("%1: масса переведена в кг из '%2'.").arg(where, weightUnit));
            }
            bool claimedOk = false;
            const double claimedTotal = readCell(it, {QStringLiteral("total"), QStringLiteral("sum"), QStringLiteral("amount")}, where, &claimedOk, &suffix);

            if (!hasQty) {
                if (pOk || wOk) {
                    qty = 1.0;
                    assumedQtyRows.append(QString::number(i + 1));
                } else if (!claimedOk) {
                    emptyRows.append(QString::number(i + 1));
                }
            }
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
            } else if (hasQty) {
                pricelessRows.append(QString::number(i + 1));
            }

            double rowWeight = 0.0;
            if (wOk) {
                hasWeight = true;
                rowWeight = qty * unitWeight;
                totalWeight += rowWeight;
            } else if (hasQty) {
                weightlessRows.append(QString::number(i + 1));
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

        bool expectedTotalGiven = false, expectedWeightGiven = false;
        QString ignoredSuffix;
        const double expTot = readCell(args, {QStringLiteral("expected_total")}, inputData, &expectedTotalGiven, &ignoredSuffix);
        const double expW = readCell(args, {QStringLiteral("expected_weight")}, inputData, &expectedWeightGiven, &ignoredSuffix);
        if (!problems.isEmpty()) {
            QJsonObject err = makeError(QStringLiteral("Итог не посчитан: не удалось прочитать ячейки (%1): %2.")
                                            .arg(problems.size())
                                            .arg(QStringList(problems.mid(0, 20)).join(QStringLiteral("; "))));
            err.insert(QStringLiteral("unreadable_cells"), QJsonArray::fromStringList(problems));
            return err;
        }
        const auto rowsWarning = [&](const QStringList &rows, const QString &text) {
            if (rows.isEmpty()) return;
            warnings.append(text.arg(QStringList(rows.mid(0, 20)).join(QStringLiteral(", ")) + (rows.size() > 20 ? QStringLiteral(" и ещё %1").arg(rows.size() - 20) : QString())));
        };
        rowsWarning(assumedQtyRows, QStringLiteral("Количество не указано и принято равным 1, строки: %1."));
        rowsWarning(emptyRows, QStringLiteral("В строках нет чисел, в итог они не вошли: %1."));
        if (hasPrice) rowsWarning(pricelessRows, QStringLiteral("Нет цены, в стоимость не вошли строки: %1."));
        if (hasWeight) rowsWarning(weightlessRows, QStringLiteral("Нет массы, в общую массу не вошли строки: %1."));
        if (!unusedNumbers.isEmpty()) {
            QStringList names(unusedNumbers.cbegin(), unusedNumbers.cend());
            names.sort();
            warnings.append(QStringLiteral("Числовые поля не использованы: %1. Поддерживаются qty, unit_price, unit_weight, total.").arg(names.join(QStringLiteral(", "))));
        }
        if (vatIncluded && vatRate == 0.0) warnings.append(QStringLiteral("vat_included задан без ставки vat_rate: НДС не выделен."));
        if (vatRate > 0.0 && !hasPrice) warnings.append(QStringLiteral("Цен в таблице нет: НДС не посчитан."));
        if (expectedWeightGiven && !hasWeight) warnings.append(QStringLiteral("Масс в таблице нет: expected_weight не проверен."));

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
        if (expectedTotalGiven) {
            const double cmpVal = hasPrice ? grossCost : totalQty;
            const double diff = cmpVal - expTot;
            res.insert("expected_total", roundToDecimals(expTot, 2));
            res.insert("total_matches", std::fabs(diff) <= 0.02);
            res.insert("total_diff", roundToDecimals(diff, 2));
        }
        if (expectedWeightGiven && hasWeight) {
            const double diff = totalWeight - expW;
            res.insert("expected_weight", roundToDecimals(expW, 3));
            res.insert("weight_matches", std::fabs(diff) <= 0.01);
            res.insert("weight_diff", roundToDecimals(diff, 3));
        }
        if (!warnings.isEmpty()) res.insert("warnings", QJsonArray::fromStringList(warnings));
        return makeOk(res);
    }

    // ── Mode 4: Standard engineering formulas ──
    if (mode == QStringLiteral("formula")) {
        const QString f = formulaName;
        QJsonObject p = args.contains("params") ? args.value("params").toObject() : args;
        QString requestedProfile = p.value(QStringLiteral("calc_profile")).toString().trimmed();
        if (requestedProfile.isEmpty()) requestedProfile = args.value(QStringLiteral("calc_profile")).toString().trimmed();
        if (requestedProfile.isEmpty()) requestedProfile = QStringLiteral("pue_legacy_380");
        AiCalcProfile calcProfile;
        if (!AiCalcRegistry::resolveProfile(requestedProfile, &calcProfile)) {
            return makeError(QStringLiteral("Неизвестный расчётный профиль calc_profile: %1").arg(requestedProfile));
        }
        for (const char *key : {"mode", "formula", "calc_profile", "precision", "params"}) p.remove(QLatin1String(key));

        // These formulas belong to the calculation registry; this mode only keeps its own field names.
        static const QHash<QString, QString> kRegistryFormulas = {
            {QStringLiteral("three_phase_current"), QStringLiteral("three_phase_current")},
            {QStringLiteral("3phase_current"), QStringLiteral("three_phase_current")},
            {QStringLiteral("single_phase_current"), QStringLiteral("single_phase_current")},
            {QStringLiteral("1phase_current"), QStringLiteral("single_phase_current")},
            {QStringLiteral("voltage_drop"), QStringLiteral("voltage_drop")},
            {QStringLiteral("pipe_flow"), QStringLiteral("pipe_flow")}};
        if (kRegistryFormulas.contains(f)) {
            const QString id = kRegistryFormulas.value(f);
            const AiCalcResult r = AiCalcRegistry::execute(id, p, calcProfile.id);
            if (!r.ok) return makeError(QStringLiteral("%1: %2").arg(id, r.errorMessage));
            QJsonObject res{{"mode", "formula"}, {"formula", id}};
            const auto input = [&](const char *name) {
                for (const AiCalcInputValue &v : r.resolvedInputs)
                    if (v.name == QLatin1String(name)) return v.value;
                return 0.0;
            };
            if (id == QLatin1String("pipe_flow")) {
                res.insert("D_mm", input("D_mm"));
                res.insert("area_m2", r.outputs.value(QStringLiteral("area_m2")));
                res.insert("velocity_ms", r.outputs.value(QStringLiteral("V_ms")));
                res.insert("flow_m3h", r.outputs.value(QStringLiteral("Q_m3h")));
                res.insert("flow_ls", r.outputs.value(QStringLiteral("Q_ls")));
                res.insert("volume_per_m_l", displayValue(kPi * input("D_mm") * input("D_mm") / 4000.0, 3, 3));
            } else {
                res.insert("calc_profile", r.calcProfileId);
                res.insert("U_v", input("U_v"));
                res.insert("cos_phi", input("cos_phi"));
                if (id == QLatin1String("three_phase_current")) res.insert("expression", "I = (P_kw * 1000) / (sqrt(3) * U_v * cos_phi * eta)");
                if (id == QLatin1String("single_phase_current")) res.insert("expression", "I = (P_kw * 1000) / (U_v * cos_phi * eta)");
                if (id == QLatin1String("voltage_drop")) res.insert("material", r.details.value(QStringLiteral("material")));
                for (auto it = r.outputs.constBegin(); it != r.outputs.constEnd(); ++it) res.insert(it.key(), it.value());
            }
            if (!r.warnings.isEmpty()) res.insert("warnings", QJsonArray::fromStringList(r.warnings));
            return makeOk(res);
        }

        FormulaParams in(p);
        QStringList warnings;
        // Reports unreadable parameters first, then a failed domain check, then the result with its warnings.
        const auto finish = [&](bool valid, const QString &requirement, QJsonObject res) {
            if (!in.error().isEmpty()) return makeError(QStringLiteral("%1: %2.").arg(f, in.error()));
            if (!valid) return makeError(QStringLiteral("%1: %2").arg(f, requirement));
            if (!in.unknownNames().isEmpty())
                warnings.append(QStringLiteral("Параметры не использованы: %1.").arg(in.unknownNames().join(QStringLiteral(", "))));
            for (auto it = res.begin(); it != res.end(); ++it) {
                if (it.value().isDouble() && !std::isfinite(it.value().toDouble()))
                    return makeError(QStringLiteral("%1: результат не является конечным числом.").arg(f));
            }
            res.insert("mode", "formula");
            res.insert("formula", f);
            if (!warnings.isEmpty()) res.insert("warnings", QJsonArray::fromStringList(warnings));
            return makeOk(res);
        };
        const auto differ = [](double a, double b) { return std::fabs(a - b) > 0.02 * std::max(std::fabs(a), std::fabs(b)); };
        const QString densityRule = QStringLiteral("density задаётся в кг/м3 (от 100 до 25000).");
        const auto densityOk = [](double d) { return d >= 100.0 && d <= 25000.0; };

        if (f == QStringLiteral("pipe_volume")) {
            const double dMm = in.number({"D_mm", "d_mm"}, "mm", 0.0);
            const double lM = in.number({"L_m", "l_m"}, "m", 0.0);
            const double dOuterMm = in.number({"D_outer_mm", "d_outer_mm"}, "mm", dMm);
            if (!in.has({"D_outer_mm", "d_outer_mm"}))
                warnings.append(QStringLiteral("D_outer_mm не задан: площадь поверхности посчитана по внутреннему диаметру."));
            const double volM3 = kPi * dMm * dMm / 4e6 * lM;
            return finish(dMm > 0.0 && lM > 0.0 && dOuterMm >= dMm, QStringLiteral("укажите D_mm > 0, L_m > 0 и D_outer_mm не меньше D_mm."), QJsonObject{
                {"volume_m3", displayValue(volM3, 4, 4)},
                {"volume_l", displayValue(volM3 * 1000.0, 2, 4)},
                {"outer_surface_m2", displayValue(kPi * dOuterMm / 1000.0 * lM, 3, 4)}
            });
        }

        if (f == QStringLiteral("heat_power")) {
            double dT = in.number({"dT_c", "dt_c"}, "K", 0.0);
            const double t1 = in.number({"t1_c"}, "degC", 0.0);
            const double t2 = in.number({"t2_c"}, "degC", 0.0);
            const bool bothTemperatures = in.has({"t1_c"}) && in.has({"t2_c"});
            if (bothTemperatures) {
                if (in.has({"dT_c", "dt_c"}) && differ(dT, std::fabs(t1 - t2)))
                    return makeError(QStringLiteral("heat_power: dT_c противоречит t1_c и t2_c."));
                dT = std::fabs(t1 - t2);
            }
            const double cp = in.number({"cp_kj_kgk"}, "", 4.1868); // water
            const double rho = in.number({"rho_kg_m3"}, "", 1000.0);
            const bool hasMassFlow = in.has({"G_th", "g_th"}), hasVolumeFlow = in.has({"G_m3h", "g_m3h"});
            const bool hasKw = in.has({"Q_kw", "q_kw"}), hasGcal = in.has({"Q_gcal_h", "q_gcal_h"});
            const double gMass = in.number({"G_th", "g_th"}, "t/h", 0.0);
            const double gVolume = in.number({"G_m3h", "g_m3h"}, "m3/h", 0.0);
            const double qGiven = in.number({"Q_kw", "q_kw"}, "kW", 0.0);
            const double qGcal = in.number({"Q_gcal_h", "q_gcal_h"}, "gcal/h", 0.0);
            const bool valid = dT > 0.0 && cp > 0.0 && rho > 0.0;
            const QString need = QStringLiteral("укажите перепад dT_c > 0 (или t1_c и t2_c) и расход (G_m3h / G_th) или мощность (Q_kw / Q_gcal_h) > 0.");
            if (!valid || !in.error().isEmpty() || !(hasMassFlow || hasVolumeFlow || hasKw || hasGcal)) return finish(false, need, {});
            if (hasMassFlow && hasVolumeFlow && differ(gMass, gVolume * rho / 1000.0)) return makeError(QStringLiteral("heat_power: G_th противоречит G_m3h."));
            if (hasKw && hasGcal && differ(qGiven, qGcal * 1163.0)) return makeError(QStringLiteral("heat_power: Q_kw противоречит Q_gcal_h."));

            const double gTh = hasMassFlow ? gMass : gVolume * rho / 1000.0;
            const double qInput = hasKw ? qGiven : qGcal * 1163.0;
            if (hasMassFlow || hasVolumeFlow) {
                const double qKw = gTh * 1000.0 * cp * dT / 3600.0;
                if ((hasKw || hasGcal) && differ(qKw, qInput))
                    return makeError(QStringLiteral("heat_power: расход и мощность противоречат друг другу (по расходу %1 кВт).").arg(qKw, 0, 'g', 6));
                return finish(gTh > 0.0, need, QJsonObject{
                    {"G_th", displayValue(gTh, 3, 4)}, {"dT_c", dT}, {"cp_kj_kgk", cp}, {"rho_kg_m3", rho},
                    {"Q_kw", displayValue(qKw, 3, 4)},
                    {"Q_mw", displayValue(qKw / 1000.0, 4, 4)},
                    {"Q_gcal_h", displayValue(qKw / 1163.0, 5, 4)}
                });
            }
            const double flowTh = qInput / (cp * dT) * 3.6;
            const double flowM3h = flowTh * 1000.0 / rho;
            return finish(qInput > 0.0, need, QJsonObject{
                {"Q_kw", displayValue(qInput, 3, 4)}, {"dT_c", dT}, {"cp_kj_kgk", cp}, {"rho_kg_m3", rho},
                {"G_th", displayValue(flowTh, 3, 4)},
                {"G_m3h", displayValue(flowM3h, 3, 4)},
                {"G_ls", displayValue(flowM3h / 3.6, 3, 4)}
            });
        }

        if (f == QStringLiteral("steel_pipe_weight")) {
            const double dOut = in.number({"D_outer_mm", "d_outer_mm"}, "mm", 0.0);
            const double wall = in.number({"wall_mm"}, "mm", 0.0);
            const double lM = in.number({"L_m", "l_m"}, "m", 1.0);
            const double density = in.number({"density"}, "", 7850.0);
            if (!in.has({"L_m", "l_m"})) warnings.append(QStringLiteral("L_m не задана: общая масса посчитана для 1 м."));
            if (!densityOk(density)) return finish(false, densityRule, {});
            // m = pi * (D - s) * s * rho
            const double perM = kPi * ((dOut - wall) / 1000.0) * (wall / 1000.0) * density;
            return finish(dOut > 0.0 && wall > 0.0 && wall * 2.0 < dOut && lM > 0.0, QStringLiteral("укажите корректные D_outer_mm > 2 * wall_mm > 0 и L_m > 0."), QJsonObject{
                {"inner_d_mm", roundToDecimals(dOut - 2.0 * wall, 2)},
                {"weight_per_m_kg", displayValue(perM, 3, 4)},
                {"total_weight_kg", displayValue(perM * lM, 3, 4)},
                {"total_weight_t", displayValue(perM * lM / 1000.0, 4, 4)}
            });
        }

        if (f == QStringLiteral("concrete_volume")) {
            const double l = in.number({"length_m"}, "m", 0.0);
            const double w = in.number({"width_m"}, "m", 0.0);
            const double h = in.number({"height_m"}, "m", 0.0);
            const double cnt = in.number({"count"}, "", 1.0);
            const double dens = in.number({"density"}, "", 2400.0);
            if (!densityOk(dens)) return finish(false, densityRule, {});
            const double vol = l * w * h * cnt;
            return finish(l > 0.0 && w > 0.0 && h > 0.0 && cnt > 0.0, QStringLiteral("укажите length_m, width_m, height_m, count > 0."), QJsonObject{
                {"volume_m3", displayValue(vol, 4, 4)},
                {"mass_kg", displayValue(vol * dens, 1, 4)},
                {"mass_t", displayValue(vol * dens / 1000.0, 3, 4)}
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
    QStringList warnings;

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
            if (r.value("texts_truncated").toBool()) {
                warnings << QStringLiteral("Прочитаны не все надписи чертежа (%1 из %2): ссылки в остальных не проверены.")
                                .arg(r.value("texts").toArray().size()).arg(r.value("total_texts").toInt());
            }
        } else {
            QJsonObject readArgs = args;
            readArgs.insert("full_read", true);
            readArgs.insert("include_vision_for_scans", false);
            const QJsonObject docRes = AiCadOfficeEngine::readDocumentContent(readArgs);
            if (!docRes.value("ok").toBool()) {
                return makeError(QStringLiteral("Не удалось прочитать документ для проверки нормативов: %1")
                                     .arg(docRes.value("error").toString()));
            }
            const QJsonObject r = docRes.value("result").toObject();
            text = flattenReadDocumentText(r);
            if (r.value("truncated").toBool()) warnings << QStringLiteral("Документ прочитан не полностью: ссылки в непрочитанной части не проверены.");
            if (r.value("scanned_pages_processed").toInt() > 0) {
                warnings << QStringLiteral("Страниц без текстового слоя: %1. Ссылки на них могли быть не найдены.").arg(r.value("scanned_pages_processed").toInt());
            }
            sourceDesc = r.value("title").toString(QFileInfo(filePath).fileName());
        }
    }

    const auto &reg = outdatedNormRegistry();
    const QString basis = QStringLiteral("Встроенный список программы: %1 заменённых документов, состояние на декабрь 2026 г. Это не официальная база: "
                                         "документ вне списка не считается проверенным, его действие подтвердите по официальному источнику.").arg(reg.size());
    if (text.trimmed().isEmpty()) {
        return makeOk(QJsonObject{
            {"complete", false},
            {"basis", basis},
            {"source", sourceDesc},
            {"total_found", 0},
            {"outdated_count", 0},
            {"legacy_warning_count", 0},
            {"note", QStringLiteral("Извлечённый текст пуст (возможно, скан без текстового слоя).")}
        });
    }

    // References to standards. Latin look-alike letters and a missing space are accepted; "УСП 12.3" is not "СП 12.3".
    static const QRegularExpression kNormRe(
        QStringLiteral(
            "(?<![\\p{L}\\d.])(?:"
            "(?:Г[OО][CС][TТ]|GOST)(?:\\s*(?:[PР]|R)(?=\\s|\\d))?(?:\\s*(?:ИСО|ISO|МЭК|IEC|EN|ЕН)(?:[/\\s]+(?:МЭК|IEC|ТС|TS|ТО|TR))?)?"
            "\\s*\\d+(?:[.\\-]\\d+)*(?:[\\-\\x{2010}-\\x{2014}]\\d{2,4})?\\*?|"
            "[CС]П\\s*\\d{2}-\\d{2,3}-\\d{2,4}|"
            "[CС]П\\s*\\d+(?:\\.\\d+)+(?:[\\-\\x{2010}-\\x{2014}]\\d{2,4})?|"
            "[CС][HН]и?П\\s*(?:[IVХX]+|\\d{1,2})(?:[.\\-\\x{2010}-\\x{2014}](?:\\p{Lu}\\.?)?\\d+)+\\*?|"
            "[CС]ан\\s*Пи[HН]\\s*\\d+(?:[.\\-/]\\d+)+(?:[\\-\\x{2010}-\\x{2014}]\\d{2,4})?|"
            "[HН]ПБ\\s*\\d+[\\-\\x{2010}-\\x{2014}]\\d{2,4}\\*?|"
            "ПУЭ(?:\\s*[-,]?\\s*(?:изд\\.?\\s*)?[67](?:-е)?(?!\\d))?|"
            "(?:ПП\\s*РФ|Постановлени[еяю]\\s+Правительства\\s+(?:РФ|Российской\\s+Федерации))"
            "(?:\\s+от\\s+\\d{1,2}(?:\\.\\d{2}\\.\\d{4}|\\s+\\p{L}+\\s+\\d{4})\\s*(?:г\\.?|года)?)?\\s*№?\\s*\\d+|"
            "(?:ФЗ|Федеральн(?:ый|ого|ым)\\s+закон(?:а|ом)?)(?:\\s+от\\s+\\d{1,2}(?:\\.\\d{2}\\.\\d{4}|\\s+\\p{L}+\\s+\\d{4})\\s*(?:г\\.?|года)?)?\\s*№?\\s*\\d+(?:-ФЗ)?|"
            "№?\\s*\\d{1,3}-ФЗ|"
            "(?-i:ISO|ИСО|IEC|МЭК)(?:/(?:IEC|МЭК|TS|TR))?\\s*\\d+(?:-\\d+)*(?::\\d{4})?|"
            "(?-i:(?:DIN\\s+)?EN(?:\\s+ISO)?|DIN)\\s*\\d+(?:-\\d+)*(?::\\d{4})?|"
            "(?-i:ТР\\s+(?:ТС|ЕАЭС))\\s*\\d+/\\d{4}|"
            "(?-i:[BВ][CС][HН]|РД|ТСН|МГСН|РСН|ОСТ|СТО|МДС|ВНТП|СН)\\s*\\d+(?:[.\\-/]\\d+)+(?:\\([рРpP]\\))?)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    // "СП 60.13330.2020 «СНиП 41-01-2003 ...»", "Актуализированная редакция СНиП ...", "взамен СНиП ...": the old number is only named.
    static const QRegularExpression kNamedOnly(
        QStringLiteral("(?:актуализированн\\p{L}+\\s+редакци\\p{L}+|взамен|заменя\\p{L}+|заменил\\p{L}*)\\s*[«\"(]?\\s*$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression kAfterNewCode(QStringLiteral("(\\d+)\\.\\d{4,7}\\.\\d{4}\\s*([«\"(]?)\\s*$"));

    struct FoundRef {
        QString displayCipher;
        QString normKey;
        int count = 0;
        int namedOnly = 0;
        QString sampleContext;
    };
    QMap<QString, FoundRef> foundMap;

    auto it = kNormRe.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString raw = canonicalNormCipher(m.captured(0));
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
        const QString before = text.mid(qMax(0, int(m.capturedStart()) - 60), qMin(60, int(m.capturedStart()))).section(QLatin1Char('\n'), -1);
        const auto after = kAfterNewCode.match(before);
        const bool inTitle = after.hasMatch() && (!after.captured(2).isEmpty() ||
                             reg.value(key).replacement.contains(QStringLiteral("СП %1.").arg(after.captured(1))));
        if (inTitle || kNamedOnly.match(before).hasMatch()) entry.namedOnly++;
    }

    // The newest edition of a document that the list knows, by the number without the year
    static const QRegularExpression kYear(QStringLiteral("[.\\-]\\d{2,4}$"));
    QHash<QString, QString> editions;
    for (const OutdatedNormEntry &e : reg) {
        if (!e.replacement.contains(QLatin1Char('/'))) editions.insert(normalizeNormKey(e.replacement).remove(kYear), e.replacement);
    }

    QJsonArray outdatedArr;
    QJsonArray legacyWarnArr;
    QJsonArray allRefsArr;
    QStringList unknownForOnline;
    int notVerified = 0;

    for (auto fit = foundMap.cbegin(); fit != foundMap.cend(); ++fit) {
        const FoundRef &fr = fit.value();
        QString status = QStringLiteral("unknown");
        QString note;
        static const QRegularExpression withoutYear(QStringLiteral("^(?:СП \\d+\\.\\d{4,7}|ГОСТ(?: Р)?[^-]*)$"));
        const QString known = editions.value(fr.normKey);
        const QString newest = editions.value(QString(fr.normKey).remove(kYear));

        if (reg.contains(fr.normKey) && fr.namedOnly == fr.count) {
            status = QStringLiteral("named_as_replaced"); // only in the title of the new document
        } else if (reg.contains(fr.normKey)) {
            const OutdatedNormEntry &oe = reg.value(fr.normKey);
            status = QStringLiteral("outdated");
            outdatedArr.append(QJsonObject{
                {"cipher", fr.displayCipher},
                {"count", fr.count - fr.namedOnly},
                {"status", status},
                {"replacement", oe.replacement},
                {"note", oe.note},
                {"source_checked", oe.checked},
                {"sample_context", fr.sampleContext}
            });
        } else if (fr.normKey.startsWith(QStringLiteral("СНИП ")) || fr.normKey.startsWith(QStringLiteral("НПБ "))) {
            if (fr.namedOnly == fr.count) {
                status = QStringLiteral("named_as_replaced");
            } else {
            status = QStringLiteral("legacy_warning");
            legacyWarnArr.append(QJsonObject{
                {"cipher", fr.displayCipher},
                {"count", fr.count},
                {"status", status},
                {"note", QStringLiteral("Ссылка на старый СНиП/НПБ — проверьте актуальный актуализированный СП.")},
                {"sample_context", fr.sampleContext}
            });
            unknownForOnline.append(fr.displayCipher);
            }
        } else {
            if (withoutYear.match(fr.normKey).hasMatch()) {
                status = QStringLiteral("no_year");
                note = known.isEmpty() ? QStringLiteral("Год редакции не указан: проверить её нельзя.")
                                       : QStringLiteral("Год редакции не указан: проверить её нельзя. Последняя редакция в списке программы: %1.").arg(known);
            } else if (!newest.isEmpty() && normalizeNormKey(newest) == fr.normKey) {
                status = QStringLiteral("not_in_outdated_list");
                note = QStringLiteral("В списке программы указан как действующая редакция; по официальному источнику не проверялся.");
            } else {
                note = newest.isEmpty() ? QStringLiteral("В списке программы документа нет: его действие не проверено.")
                                        : QStringLiteral("Этой редакции в списке программы нет, в нём указана %1.").arg(newest);
            }
            // Candidate for optional online verification (skip generic ПУЭ without edition)
            if (fr.normKey.startsWith(QStringLiteral("ГОСТ")) ||
                fr.normKey.startsWith(QStringLiteral("СП ")) ||
                fr.normKey.startsWith(QStringLiteral("САНПИН"))) {
                unknownForOnline.append(fr.displayCipher);
            }
        }

        QJsonObject ref{{"cipher", fr.displayCipher}, {"count", fr.count}, {"status", status}};
        if (!note.isEmpty()) ref.insert("note", note);
        allRefsArr.append(ref);
        if (status != QLatin1String("outdated") && status != QLatin1String("named_as_replaced")) ++notVerified;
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
        {"not_verified_count", notVerified},
        {"complete", warnings.isEmpty()},
        {"basis", basis},
        {"online_checked_count", onlineChecks.size()},
        {"outdated", outdatedArr},
        {"legacy_warnings", legacyWarnArr},
        {"all_references", allRefsArr}
    };
    if (!warnings.isEmpty()) res.insert("warnings", QJsonArray::fromStringList(warnings));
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

    bool sameContent = addedCount == 0 && removedCount == 0;
    const bool bothPdf = extOld == QStringLiteral("pdf") && extNew == QStringLiteral("pdf");
    if (bothPdf || (sameContent && oldLines.isEmpty())) {
        // Scans, drawings and pictures of a PDF have no text: such pages are compared by their image.
        const auto bytesOf = [](const QString &p) {
            QFile file(p);
            QCryptographicHash h(QCryptographicHash::Sha256);
            return file.open(QIODevice::ReadOnly) && h.addData(&file) ? h.result() : QByteArray();
        };
        const QByteArray hashOld = bytesOf(oldPath);
        if (hashOld.isEmpty() || hashOld != bytesOf(newPath)) {
            QString notCompared = bothPdf ? QString() : QStringLiteral("В документах нет читаемого текста, а файлы различаются: содержание не сравнено.");
            QJsonArray list = outObj.value(QStringLiteral("changes")).toArray();
            if (bothPdf) sameContent = comparePdfAppearance(oldPath, newPath, maxDiffs, list, notCompared) && sameContent;
            outObj.insert(QStringLiteral("changes"), list);
            if (!notCompared.isEmpty()) {
                reasons << notCompared;
                outObj.insert(QStringLiteral("incomplete_reasons"), QJsonArray::fromStringList(reasons));
                outObj.insert(QStringLiteral("complete"), false);
                outObj.insert(QStringLiteral("incomplete"), true);
                outObj.insert(QStringLiteral("identical"), QJsonValue::Null);
                return QJsonObject{{"ok", false}, {"error", notCompared}, {"result", outObj}};
            }
            if (bothPdf) outObj.insert(QStringLiteral("comparison_scope"), QStringLiteral("extracted_text_lines_and_page_images"));
        }
    }
    if (extOld == QStringLiteral("docx") && extNew == QStringLiteral("docx")) {
        // the text says nothing about pictures and look: pictures are compared by content, the look is named as not compared
        AiOoxmlPackage a, b;
        const AiOoxmlLimits limits = AiOoxmlArchive::effectiveDefaultLimits();
        if (a.open(oldPath, limits) && b.open(newPath, limits)) {
            auto pictures = [](const AiOoxmlPackage &p) {
                QStringList v;
                for (const QString &n : p.partPaths()) if (n.startsWith(QStringLiteral("word/media/"), Qt::CaseInsensitive)) v.append(QString::fromLatin1(QCryptographicHash::hash(p.partBytes(n), QCryptographicHash::Sha256).toHex()));
                v.sort();
                return v;
            };
            if (pictures(a) != pictures(b)) {
                sameContent = false;
                QJsonArray list = outObj.value(QStringLiteral("changes")).toArray();
                list.append(QJsonObject{{"type", QStringLiteral("pictures_changed")}, {"text", QStringLiteral("Набор рисунков в документах различается.")}});
                outObj.insert(QStringLiteral("changes"), list);
            }
            if (sameContent && a.partBytes(a.mainDocumentPartPath()) != b.partBytes(b.mainDocumentPartPath())) {
                outObj.insert(QStringLiteral("note"), QStringLiteral("Текст, сноски, колонтитулы и рисунки совпадают, но разметка файлов различается: оформление, автоматические номера и исправления здесь не сравниваются. Для них есть redline."));
            }
        }
        outObj.insert(QStringLiteral("not_compared"), QJsonArray{QStringLiteral("formatting"), QStringLiteral("automatic_numbers"), QStringLiteral("tracked_changes")});
    }
    outObj.insert(QStringLiteral("identical"), sameContent);
    return makeOk(outObj);
}
