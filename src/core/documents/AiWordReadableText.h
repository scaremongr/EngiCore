#pragma once

/// Turns what Word shows by formatting (powers, formulas, symbol fonts, automatic numbers) into plain text. Internal header.

#include "AiWordXmlTools.h"

#include <QHash>
#include <QMap>
#include <QSet>
#include <QVector>

namespace AiWordXml {

/// Characters of the Symbol font by code (0x20..0xFF); 0 where the font has none.
inline QChar symbolFontChar(uint code)
{
    static const QString low = QStringLiteral(" !∀#∃%&∋()∗+,−./0123456789:;<=>?≅ΑΒΧΔΕΦΓΗΙϑΚΛΜΝΟΠΘΡΣΤΥςΩΞΨΖ[∴]⊥_‾αβχδεφγηιϕκλμνοπθρστυϖωξψζ{|}∼");
    static const QString high = QStringLiteral("€ϒ′≤⁄∞ƒ♣♦♥♠↔←↑→↓°±″≥×∝∂•÷≠≡≈…│—↵ℵℑℜ℘⊗⊕∅∩∪⊃⊇⊄⊂⊆∈∉∠∇®©™∏√⋅¬∧∨⇔⇐⇑⇒⇓◊〈®©™∑⎛⎜⎝⎡⎢⎣⎧⎨⎩⎪ 〉∫⌠⎮⌡⎞⎟⎠⎤⎥⎦⎫⎬⎭");
    if (code >= 0xF000 && code <= 0xF0FF) code -= 0xF000;
    if (code >= 0x20 && code < 0x20u + uint(low.size())) return low.at(int(code - 0x20));
    if (code >= 0xA0 && code < 0xA0u + uint(high.size())) return high.at(int(code - 0xA0));
    return {};
}

/// Text of a w:sym element.
inline QString symText(const QDomElement &sym)
{
    const QString font = mpAttrLocal(sym, QStringLiteral("font")), hex = mpAttrLocal(sym, QStringLiteral("char"));
    bool ok = false;
    const uint code = hex.toUInt(&ok, 16);
    if (ok && font.compare(QLatin1String("Symbol"), Qt::CaseInsensitive) == 0) {
        const QChar c = symbolFontChar(code);
        if (!c.isNull()) return QString(c);
    }
    if (ok && font.startsWith(QLatin1String("Wingdings"), Qt::CaseInsensitive) && font.size() == 9) {
        static const QHash<uint, QChar> w{{0xFE, QChar(0x2611)}, {0xFD, QChar(0x2612)}, {0xA8, QChar(0x25FB)}, {0x6F, QChar(0x25A1)}, {0xFC, QChar(0x2713)}, {0xFB, QChar(0x2717)},
                                          {0xA7, QChar(0x25AA)}, {0xE0, QChar(0x2192)}, {0xDF, QChar(0x2190)}, {0x6C, QChar(0x25CF)}, {0x6E, QChar(0x25A0)}};
        const QChar c = w.value(code & 0xFF);
        if (!c.isNull()) return QString(c);
    }
    if (ok && code >= 0x20 && !(code >= 0xE000 && code <= 0xF8FF)) return QString(QChar(ushort(code)));
    return QStringLiteral("[символ %1, шрифт %2]").arg(hex, font);
}

/// Text typed in the Symbol font, or characters of the private area that come from it.
inline QString symbolRunText(const QString &text, bool symbolFont)
{
    QString out;
    for (const QChar c : text) {
        const bool priv = c.unicode() >= 0xF020 && c.unicode() <= 0xF0FF;
        const QChar m = (symbolFont && c.unicode() < 0x100) || priv ? symbolFontChar(c.unicode()) : QChar();
        out += m.isNull() ? c : m;
    }
    return out;
}

/// "10" with a raised "5" becomes 10⁵; what Unicode cannot raise becomes ^{...}, lowered text x₂ or _{...}.
inline QString raisedText(const QString &text, bool up)
{
    static const QString plain = QStringLiteral("0123456789+-−=()"), sup = QStringLiteral("⁰¹²³⁴⁵⁶⁷⁸⁹⁺⁻⁻⁼⁽⁾"), sub = QStringLiteral("₀₁₂₃₄₅₆₇₈₉₊₋₋₌₍₎");
    const QString t = text.trimmed();
    if (t.isEmpty()) return text;
    QString out;
    for (const QChar c : t) {
        const qsizetype i = plain.indexOf(c);
        if (i < 0) { out.clear(); break; }
        out += (up ? sup : sub).at(i);
    }
    if (out.isEmpty()) out = QLatin1Char(up ? '^' : '_') + (t.size() == 1 ? t : QLatin1Char('{') + t + QLatin1Char('}'));
    const qsizetype lead = text.indexOf(t);
    return text.left(lead) + out + text.mid(lead + t.size());
}

/// A formula in one line: (a+b)/(2c), x^{2n}, √(x), ∑_{i=1}^{n} x.
inline QString mathText(const QDomElement &el)
{
    auto child = [&](const char *name) { return mathText(childByLocal(el, QString::fromLatin1(name))); };
    auto prop = [&](const char *props, const char *name, const QString &def) {
        const QDomElement p = childByLocal(childByLocal(el, QString::fromLatin1(props)), QString::fromLatin1(name));
        return p.isNull() ? def : mpAttrLocal(p, QStringLiteral("val"));
    };
    auto simple = [](const QString &s) {
        for (const QChar c : s) if (!c.isLetterOrNumber() && c != QLatin1Char(',') && c != QLatin1Char('.')) return false;
        return true;
    };
    auto grouped = [&](const QString &s) {
        const bool closed = s.startsWith(QLatin1Char('(')) && s.endsWith(QLatin1Char(')')) && s.count(QLatin1Char('(')) == 1;
        return simple(s) || closed ? s : QLatin1Char('(') + s + QLatin1Char(')');
    };
    auto index = [](char mark, const QString &s) { return s.isEmpty() ? QString() : QLatin1Char(mark) + (s.size() == 1 ? s : QLatin1Char('{') + s + QLatin1Char('}')); };
    const QString t = mpLocalTag(el);
    if (el.isNull() || t.endsWith(QLatin1String("Pr"))) return {};
    if (t == QLatin1String("t")) return el.text();
    if (t == QLatin1String("sym")) return symText(el);
    if (t == QLatin1String("del") || t == QLatin1String("moveFrom")) return {};
    if (t == QLatin1String("f")) {
        if (prop("fPr", "type", {}) == QLatin1String("noBar")) return QLatin1Char('(') + child("num") + QStringLiteral("; ") + child("den") + QLatin1Char(')');
        const QString d = child("den");
        // a denominator is bracketed unless it is one number or one letter: 1/2b would be read as (1/2)b
        bool number = true;
        for (const QChar c : d) number = number && (c.isDigit() || c == QLatin1Char(',') || c == QLatin1Char('.'));
        return grouped(child("num")) + QLatin1Char('/') + (number || d.size() == 1 ? d : QLatin1Char('(') + d + QLatin1Char(')'));
    }
    if (t == QLatin1String("sSup")) return grouped(child("e")) + index('^', child("sup"));
    if (t == QLatin1String("sSub")) return child("e") + index('_', child("sub"));
    if (t == QLatin1String("sSubSup")) return child("e") + index('_', child("sub")) + index('^', child("sup"));
    if (t == QLatin1String("sPre")) return index('_', child("sub")) + index('^', child("sup")) + child("e");
    if (t == QLatin1String("rad")) {
        const QString deg = child("deg");
        return (deg.isEmpty() ? QStringLiteral("√") : QStringLiteral("корень степени %1 из ").arg(deg)) + QLatin1Char('(') + child("e") + QLatin1Char(')');
    }
    if (t == QLatin1String("nary")) return prop("naryPr", "chr", QStringLiteral("∫")) + index('_', child("sub")) + index('^', child("sup")) + QLatin1Char(' ') + child("e");
    if (t == QLatin1String("limLow")) return child("e") + index('_', child("lim"));
    if (t == QLatin1String("limUpp")) return child("e") + index('^', child("lim"));
    if (t == QLatin1String("func")) return child("fName") + QLatin1Char('(') + child("e") + QLatin1Char(')');
    if (t == QLatin1String("d")) {
        QStringList parts;
        for (QDomElement c = el.firstChildElement(); !c.isNull(); c = c.nextSiblingElement()) if (mpLocalTag(c) == QLatin1String("e")) parts << mathText(c);
        return prop("dPr", "begChr", QStringLiteral("(")) + parts.join(prop("dPr", "sepChr", QStringLiteral("|"))) + prop("dPr", "endChr", QStringLiteral(")"));
    }
    if (t == QLatin1String("m") || t == QLatin1String("eqArr")) {
        QStringList rows;
        for (QDomElement r = el.firstChildElement(); !r.isNull(); r = r.nextSiblingElement()) {
            if (mpLocalTag(r) == QLatin1String("e")) rows << mathText(r);
            if (mpLocalTag(r) != QLatin1String("mr")) continue;
            QStringList cells;
            for (QDomElement c = r.firstChildElement(); !c.isNull(); c = c.nextSiblingElement()) cells << mathText(c);
            rows << cells.join(QStringLiteral(", "));
        }
        const QString s = rows.join(QStringLiteral("; "));
        return t == QLatin1String("m") ? QLatin1Char('[') + s + QLatin1Char(']') : s;
    }
    if (t == QLatin1String("acc")) return grouped(child("e")) + prop("accPr", "chr", QString(QChar(0x0302)));
    if (t == QLatin1String("bar")) return (prop("barPr", "pos", QStringLiteral("bot")) == QLatin1String("top") ? QStringLiteral("черта над(") : QStringLiteral("черта под(")) + child("e") + QLatin1Char(')');
    QString out;
    for (QDomElement c = el.firstChildElement(); !c.isNull(); c = c.nextSiblingElement()) out += mathText(c);
    return out;
}

/// Automatic numbers of paragraphs as Word shows them (numbering.xml and the numbering of styles).
class Numbering
{
public:
    void load(const QDomElement &numberingRoot, const QDomElement &stylesRoot)
    {
        for (QDomElement e = numberingRoot.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
            if (mpLocalTag(e) == QLatin1String("abstractNum")) {
                Abstract a;
                for (QDomElement l = e.firstChildElement(); !l.isNull(); l = l.nextSiblingElement()) if (mpLocalTag(l) == QLatin1String("lvl")) a.levels.insert(mpAttrLocal(l, QStringLiteral("ilvl")).toInt(), level(l));
                a.styleLink = val(e, "numStyleLink");
                m_abstract.insert(mpAttrLocal(e, QStringLiteral("abstractNumId")), a);
            } else if (mpLocalTag(e) == QLatin1String("num")) {
                Num n;
                n.abstractId = val(e, "abstractNumId");
                for (QDomElement o = e.firstChildElement(); !o.isNull(); o = o.nextSiblingElement()) {
                    if (mpLocalTag(o) != QLatin1String("lvlOverride")) continue;
                    const int i = mpAttrLocal(o, QStringLiteral("ilvl")).toInt();
                    const QDomElement l = childByLocal(o, QStringLiteral("lvl"));
                    if (!l.isNull()) n.levels.insert(i, level(l));
                    const QString s = val(o, "startOverride");
                    if (!s.isEmpty()) n.start.insert(i, s.toInt());
                }
                m_num.insert(mpAttrLocal(e, QStringLiteral("numId")), n);
            }
        }
        for (QDomElement s = stylesRoot.firstChildElement(); !s.isNull(); s = s.nextSiblingElement()) {
            if (mpLocalTag(s) != QLatin1String("style")) continue;
            const QDomElement np = childByLocal(childByLocal(s, QStringLiteral("pPr")), QStringLiteral("numPr"));
            m_style.insert(mpAttrLocal(s, QStringLiteral("styleId")), {val(np, "numId"), val(np, "ilvl"), val(s, "basedOn")});
            if (mpLocalTag(s) == QLatin1String("style") && mpAttrLocal(s, QStringLiteral("type")) == QLatin1String("paragraph") && mpAttrLocal(s, QStringLiteral("default")) == QLatin1String("1")) m_defaultStyle = mpAttrLocal(s, QStringLiteral("styleId"));
        }
    }

    /// The number of this paragraph; every paragraph must be passed once, in document order.
    QString next(const QDomElement &pPr)
    {
        if (m_num.isEmpty()) return {};
        const QDomElement np = childByLocal(pPr, QStringLiteral("numPr"));
        QString numId = val(np, "numId"), lvl = val(np, "ilvl"), styleId = val(pPr, "pStyle");
        if (styleId.isEmpty()) styleId = m_defaultStyle;
        QString owner = styleId;
        for (int guard = 0; numId.isEmpty() && guard < 20 && m_style.contains(owner); ++guard) {
            const Style &s = m_style[owner];
            numId = s.numId;
            if (lvl.isEmpty()) lvl = s.ilvl;
            if (numId.isEmpty()) owner = s.basedOn;
        }
        if (numId.isEmpty() || numId == QLatin1String("0") || !m_num.contains(numId)) return {};
        const Num &n = m_num[numId];
        QString absId = n.abstractId;
        for (int guard = 0; guard < 5 && !m_abstract.value(absId).styleLink.isEmpty(); ++guard) { // a list style holds the levels
            const QString linked = m_style.value(m_abstract.value(absId).styleLink).numId;
            if (!m_num.contains(linked)) break;
            absId = m_num.value(linked).abstractId;
        }
        const Abstract &a = m_abstract[absId];
        int i = lvl.toInt();
        if (lvl.isEmpty()) for (auto it = a.levels.constBegin(); it != a.levels.constEnd(); ++it) if (!it->pStyle.isEmpty() && it->pStyle == owner) i = it.key();
        auto levelAt = [&](int k) { return n.levels.contains(k) ? n.levels.value(k) : a.levels.value(k); };
        QMap<int, int> &c = m_count[absId];
        if (!m_seen.contains(numId)) {
            m_seen.insert(numId);
            for (auto it = n.start.constBegin(); it != n.start.constEnd(); ++it) c.insert(it.key(), it.value() - 1);
        }
        c[i] = c.contains(i) ? c.value(i) + 1 : levelAt(i).start;
        for (auto it = c.begin(); it != c.end();) {
            const int restart = levelAt(it.key()).restart; // -1: after any higher level; 0: never; k: after level k
            if (it.key() > i && restart != 0 && (restart < 0 || i < restart)) it = c.erase(it); else ++it;
        }
        const Level l = levelAt(i);
        if (l.format == QLatin1String("bullet")) return l.text.isEmpty() ? QString() : QStringLiteral("•");
        if (l.format == QLatin1String("none") && !l.text.contains(QLatin1Char('%'))) return l.text;
        QString out;
        for (int k = 0; k < l.text.size(); ++k) {
            if (l.text.at(k) != QLatin1Char('%') || k + 1 >= l.text.size() || !l.text.at(k + 1).isDigit()) { out += l.text.at(k); continue; }
            const int ref = l.text.at(++k).digitValue() - 1;
            const Level r = levelAt(ref);
            out += shown(c.value(ref, r.start), l.legal ? QStringLiteral("decimal") : r.format);
        }
        return out.trimmed();
    }

private:
    struct Level { int start = 1; QString format = QStringLiteral("decimal"); QString text; QString pStyle; bool legal = false; int restart = -1; };
    struct Abstract { QMap<int, Level> levels; QString styleLink; };
    struct Num { QString abstractId; QMap<int, Level> levels; QMap<int, int> start; };
    struct Style { QString numId, ilvl, basedOn; };

    static QString val(const QDomElement &parent, const char *name) { return mpAttrLocal(childByLocal(parent, QString::fromLatin1(name)), QStringLiteral("val")); }
    static Level level(const QDomElement &l)
    {
        Level v;
        const QString start = val(l, "start"), fmt = val(l, "numFmt"), restart = val(l, "lvlRestart");
        v.start = start.isEmpty() ? 0 : start.toInt();
        if (!fmt.isEmpty()) v.format = fmt;
        v.text = val(l, "lvlText");
        v.pStyle = val(l, "pStyle");
        const QDomElement lgl = childByLocal(l, QStringLiteral("isLgl"));
        const QString on = mpAttrLocal(lgl, QStringLiteral("val"));
        v.legal = !lgl.isNull() && on != QLatin1String("0") && on != QLatin1String("false");
        if (!restart.isEmpty()) v.restart = restart.toInt();
        return v;
    }
    static QString shown(int n, const QString &format)
    {
        auto letters = [&](const QString &abc) { return n < 1 ? QString::number(n) : QString((n - 1) / int(abc.size()) + 1, abc.at((n - 1) % int(abc.size()))); };
        if (format == QLatin1String("none")) return {};
        if (format == QLatin1String("decimalZero")) return QStringLiteral("%1").arg(n, 2, 10, QLatin1Char('0'));
        if (format == QLatin1String("lowerLetter")) return letters(QStringLiteral("abcdefghijklmnopqrstuvwxyz"));
        if (format == QLatin1String("upperLetter")) return letters(QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZ"));
        if (format == QLatin1String("russianLower")) return letters(QStringLiteral("абвгдежзиклмнопрстуфхцчшщыэюя"));
        if (format == QLatin1String("russianUpper")) return letters(QStringLiteral("АБВГДЕЖЗИКЛМНОПРСТУФХЦЧШЩЫЭЮЯ"));
        if ((format == QLatin1String("lowerRoman") || format == QLatin1String("upperRoman")) && n > 0 && n < 4000) {
            static const QList<QPair<int, QString>> r{{1000, "M"}, {900, "CM"}, {500, "D"}, {400, "CD"}, {100, "C"}, {90, "XC"}, {50, "L"}, {40, "XL"}, {10, "X"}, {9, "IX"}, {5, "V"}, {4, "IV"}, {1, "I"}};
            QString out;
            for (const auto &p : r) while (n >= p.first) { out += p.second; n -= p.first; }
            return format == QLatin1String("lowerRoman") ? out.toLower() : out;
        }
        return QString::number(n);
    }

    QHash<QString, Abstract> m_abstract;
    QHash<QString, Num> m_num;
    QHash<QString, Style> m_style;
    QString m_defaultStyle;
    QHash<QString, QMap<int, int>> m_count;
    QSet<QString> m_seen;
};

} // namespace AiWordXml
