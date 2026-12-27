#pragma once

/// Search and replacement of text over a whole Word paragraph, whatever runs it is split into. Internal header.

#include "AiWordXmlTools.h"

#include <QHash>
#include <QSet>
#include <algorithm>
#include <functional>

namespace AiWordXml {

/// Stands for content that is not text (picture, field boundary, note mark, formula): a match never crosses it.
inline QChar textBarrier() { return QChar(0xFFFC); }

struct TextPiece
{
    QDomElement node; // w:t, w:tab, w:br, or the element behind a barrier
    QString text;
    int start = 0;
    int end = 0;
    bool barrier = false;
    bool changed = false;
};

struct ParagraphText
{
    QString text;
    QList<TextPiece> pieces;
};

inline void collectParagraphText(const QDomElement &from, ParagraphText &out)
{
    static const QSet<QString> skip{QStringLiteral("pPr"), QStringLiteral("rPr"), QStringLiteral("sdtPr"), QStringLiteral("sdtEndPr"), QStringLiteral("del"),
                                    QStringLiteral("moveFrom"), QStringLiteral("delText"), QStringLiteral("instrText"), QStringLiteral("delInstrText"),
                                    QStringLiteral("p"), QStringLiteral("tbl"), QStringLiteral("smartTagPr"), QStringLiteral("customXmlPr"), QStringLiteral("fldData")};
    static const QSet<QString> solid{QStringLiteral("drawing"), QStringLiteral("pict"), QStringLiteral("object"), QStringLiteral("AlternateContent"),
                                     QStringLiteral("footnoteReference"), QStringLiteral("endnoteReference"), QStringLiteral("fldChar"), QStringLiteral("sym"),
                                     QStringLiteral("oMath"), QStringLiteral("oMathPara"), QStringLiteral("ruby"), QStringLiteral("ptab"), QStringLiteral("subDoc"),
                                     QStringLiteral("pgNum"), QStringLiteral("contentPart")};
    for (QDomElement ch = from.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString t = mpLocalTag(ch);
        if (skip.contains(t)) continue;
        QString s;
        bool barrier = false;
        if (t == QLatin1String("t")) s = ch.text();
        else if (t == QLatin1String("tab")) s = QStringLiteral("\t");
        else if (t == QLatin1String("cr")) s = QStringLiteral("\n");
        else if (t == QLatin1String("br")) {
            const QString kind = mpAttrLocal(ch, QStringLiteral("type"));
            barrier = !kind.isEmpty() && kind != QLatin1String("textWrapping");
            s = barrier ? QString(textBarrier()) : QStringLiteral("\n");
        } else if (t == QLatin1String("noBreakHyphen")) s = QStringLiteral("-"); // read and written as a plain hyphen
        else if (t == QLatin1String("softHyphen")) s = QString(QChar(0x00AD));
        else if (solid.contains(t)) { s = QString(textBarrier()); barrier = true; }
        else { collectParagraphText(ch, out); continue; }
        if (s.isEmpty()) continue;
        TextPiece p;
        p.node = ch; p.text = s; p.start = int(out.text.size()); p.barrier = barrier;
        out.text += s;
        p.end = int(out.text.size());
        out.pieces.append(p);
    }
}

inline ParagraphText paragraphText(const QDomElement &p)
{
    ParagraphText out;
    collectParagraphText(p, out);
    return out;
}

/// Line ends as "\n"; characters that XML 1.0 forbids are dropped.
inline QString xmlSafeText(const QString &src)
{
    QString s = src;
    s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    QString out;
    out.reserve(s.size());
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('\r') || c == QChar(0x0B)) out += QLatin1Char('\n');
        else if (c.isHighSurrogate()) { if (i + 1 < s.size() && s.at(i + 1).isLowSurrogate()) { out += c; out += s.at(++i); } }
        else if (c.isLowSurrogate() || c.unicode() == 0xFFFE || c.unicode() == 0xFFFF) continue;
        else if (c.unicode() < 0x20 && c != QLatin1Char('\n') && c != QLatin1Char('\t')) continue;
        else out += c;
    }
    return out;
}

/// Text as run content: w:t with w:tab and w:br between.
inline QList<QDomElement> textNodes(QDomDocument &dom, const QString &prefix, const QString &text, bool deleted = false)
{
    QList<QDomElement> out;
    QString cur;
    auto flush = [&]() {
        if (cur.isEmpty()) return;
        QDomElement t = dom.createElement(prefix + (deleted ? QStringLiteral("delText") : QStringLiteral("t")));
        t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
        t.appendChild(dom.createTextNode(cur));
        out.append(t);
        cur.clear();
    };
    for (const QChar c : text) {
        if (c == QLatin1Char('\t') || c == QLatin1Char('\n')) {
            flush();
            out.append(dom.createElement(prefix + (c == QLatin1Char('\t') ? QStringLiteral("tab") : QStringLiteral("br"))));
        } else {
            cur += c;
        }
    }
    flush();
    return out;
}

struct TextMatch
{
    int start = 0;
    int end = 0;
    QString replacement;
    int rule = -1;
    bool same = false; // a rule that maps the text to itself: it protects the place and is not counted
};

/// Replacement rules, longest first; every place is replaced once, from left to right.
struct TextRules
{
    QList<QPair<QString, QString>> list;
    mutable QHash<int, int> used; // replacements made by each rule

    /// Texts that no replacement was made for.
    QStringList notFound() const
    {
        QStringList out;
        for (int i = 0; i < list.size(); ++i) if (list[i].first != list[i].second && !used.value(i)) out.append(list[i].first);
        return out;
    }
    void add(const QString &from, const QString &to)
    {
        const QString f = xmlSafeText(from);
        if (!f.isEmpty()) list.append({f, xmlSafeText(to)});
    }
    void sort()
    {
        std::stable_sort(list.begin(), list.end(), [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
    }
    QList<TextMatch> find(const QString &text) const
    {
        QList<TextMatch> out;
        QList<qsizetype> next(list.size(), 0);
        for (qsizetype pos = 0; pos < text.size();) {
            int best = -1;
            for (int i = 0; i < list.size(); ++i) {
                if (next[i] < 0) continue;
                if (next[i] < pos || pos == 0) next[i] = text.indexOf(list[i].first, pos);
                if (next[i] >= 0 && (best < 0 || next[i] < next[best])) best = i;
            }
            if (best < 0) break;
            const auto &r = list[best];
            const int at = int(next[best]);
            out.append({at, at + int(r.first.size()), r.second, best, r.first == r.second});
            pos = at + r.first.size();
        }
        return out;
    }
    /// Places that match only when pictures, note marks and field boundaries are left out.
    int countCrossing(const QString &text) const
    {
        if (!text.contains(textBarrier())) return 0;
        QString plain = text;
        plain.remove(textBarrier());
        auto real = [](const QList<TextMatch> &l) { int n = 0; for (const TextMatch &m : l) if (!m.same) ++n; return n; };
        return qMax(0, real(find(plain)) - real(find(text)));
    }
};

inline void setPlainText(QDomDocument &dom, QDomElement t, const QString &text)
{
    while (t.hasChildNodes()) t.removeChild(t.firstChild());
    t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
    if (!text.isEmpty()) t.appendChild(dom.createTextNode(text));
}

/// Replaces in place: the new text takes the look of the first replaced character. Returns the number of replacements.
inline int replaceInParagraph(QDomDocument &dom, const QDomElement &p, const TextRules &rules)
{
    ParagraphText pt = paragraphText(p);
    if (pt.text.isEmpty()) return 0;
    const QList<TextMatch> found = rules.find(pt.text);
    int done = 0;
    for (int i = int(found.size()) - 1; i >= 0; --i) {
        const TextMatch &m = found[i];
        if (m.same) continue;
        bool first = true;
        for (TextPiece &pc : pt.pieces) {
            if (pc.end <= m.start || pc.start >= m.end) continue;
            const int from = qMax(0, m.start - pc.start);
            const int to = qMin(pc.end, m.end) - pc.start; // later matches changed only what stands after this place
            pc.text = pc.text.left(from) + (first ? m.replacement : QString()) + pc.text.mid(to);
            pc.changed = true;
            first = false;
        }
        ++done;
        ++rules.used[m.rule];
    }
    for (TextPiece &pc : pt.pieces) {
        if (!pc.changed) continue;
        if (mpLocalTag(pc.node) == QLatin1String("t") && !pc.text.contains(QLatin1Char('\n')) && !pc.text.contains(QLatin1Char('\t'))) {
            setPlainText(dom, pc.node, pc.text);
            continue;
        }
        QDomNode run = pc.node.parentNode();
        for (const QDomElement &n : textNodes(dom, tagPrefix(pc.node), pc.text)) run.insertBefore(n, pc.node);
        run.removeChild(pc.node);
    }
    return done;
}

/// Splits runs so that [from, to) is covered by whole runs, and returns those runs in order.
inline QList<QDomElement> isolateRuns(QDomDocument &dom, ParagraphText &pt, int from, int to)
{
    auto splitRunBefore = [&](const QDomNode &child) { // child starts a run of its own
        QDomElement run = child.parentNode().toElement();
        bool before = false;
        for (QDomElement c = run.firstChildElement(); !c.isNull() && c != child; c = c.nextSiblingElement()) if (mpLocalTag(c) != QLatin1String("rPr")) before = true;
        if (!before) return;
        QDomElement right = run.cloneNode(false).toElement();
        const QDomElement rPr = childByLocal(run, QStringLiteral("rPr"));
        if (!rPr.isNull()) right.appendChild(rPr.cloneNode(true));
        for (QDomNode c = child; !c.isNull();) { const QDomNode n = c.nextSibling(); right.appendChild(c); c = n; }
        run.parentNode().insertAfter(right, run);
    };
    auto cutText = [&](int at) {
        for (int i = 0; i < pt.pieces.size(); ++i) {
            TextPiece &pc = pt.pieces[i];
            if (pc.start >= at || pc.end <= at) continue;
            TextPiece r = pc;
            r.node = pc.node.cloneNode(false).toElement();
            r.text = pc.text.mid(at - pc.start);
            r.start = at;
            setPlainText(dom, r.node, r.text);
            pc.text = pc.text.left(at - pc.start);
            pc.end = at;
            setPlainText(dom, pc.node, pc.text);
            pc.node.parentNode().insertAfter(r.node, pc.node);
            pt.pieces.insert(i + 1, r);
            return;
        }
    };
    cutText(from);
    cutText(to);
    QList<QDomElement> runs;
    for (int i = 0; i < pt.pieces.size(); ++i) {
        TextPiece &pc = pt.pieces[i];
        if (pc.start < from || pc.end > to) continue;
        if (pc.start == from) splitRunBefore(pc.node);
        if (pc.end == to) {
            QDomElement next = pc.node.nextSiblingElement();
            if (!next.isNull()) splitRunBefore(next);
        }
        // the element that holds the piece may stand outside a run (a formula)
        const QDomElement run = mpLocalTag(pc.node.parentNode().toElement()) == QLatin1String("r") ? pc.node.parentNode().toElement() : pc.node;
        if (runs.isEmpty() || runs.last() != run) runs.append(run);
    }
    // A cut at the end moves the tail out of the last run; a run that was cut at its start is found again by its piece.
    return runs;
}

struct RevisionStamp
{
    QString author;
    QString date;
};

/// Marks [from, to) as deleted and the new text as inserted. Returns the ids given to the revisions.
template <typename NextId>
QStringList trackReplacement(QDomDocument &dom, ParagraphText &pt, int from, int to, const QString &newText, const RevisionStamp &stamp, NextId nextId)
{
    QStringList ids;
    const QList<QDomElement> runs = isolateRuns(dom, pt, from, to);
    if (runs.isEmpty()) return ids;
    const QString w = tagPrefix(runs.first());
    auto revision = [&](const char *kind) {
        QDomElement e = dom.createElement(w + QLatin1String(kind));
        const QString id = nextId();
        e.setAttribute(w + QStringLiteral("id"), id);
        e.setAttribute(w + QStringLiteral("author"), stamp.author);
        e.setAttribute(w + QStringLiteral("date"), stamp.date);
        ids.append(id);
        return e;
    };
    QDomElement rPr = childByLocal(runs.first(), QStringLiteral("rPr")).cloneNode(true).toElement();
    const QDomElement old = childByLocal(rPr, QStringLiteral("rPrChange"));
    if (!old.isNull()) rPr.removeChild(old);
    QDomElement firstDel, del;
    for (QDomElement r : runs) {
        if (del.isNull() || del.nextSibling() != r) {
            del = revision("del");
            r.parentNode().insertBefore(del, r);
            if (firstDel.isNull()) firstDel = del;
        }
        QList<QDomElement> texts;
        collectByLocal(r, QStringLiteral("t"), texts);
        for (QDomElement t : texts) t.setTagName(w + QStringLiteral("delText"));
        del.appendChild(r);
    }
    if (!newText.isEmpty()) {
        QDomElement run = dom.createElement(w + QStringLiteral("r"));
        if (!rPr.isNull()) run.appendChild(rPr);
        for (const QDomElement &n : textNodes(dom, w, newText)) run.appendChild(n);
        bool inserted = false; // text that somebody already inserted: the new text belongs to that insertion
        for (QDomNode n = firstDel.parentNode(); !n.isNull(); n = n.parentNode()) {
            const QString t = mpLocalTag(n.toElement());
            if (t == QLatin1String("ins") || t == QLatin1String("moveTo")) { inserted = true; break; }
            if (t == QLatin1String("p")) break;
        }
        QDomElement holder = run;
        if (!inserted) { holder = revision("ins"); holder.appendChild(run); }
        firstDel.parentNode().insertAfter(holder, firstDel);
    }
    return ids;
}

/// Replaces with tracked changes. Returns the number of replacements.
template <typename NextId>
int trackReplacements(QDomDocument &dom, const QDomElement &p, const TextRules &rules, const RevisionStamp &stamp, NextId nextId)
{
    ParagraphText pt = paragraphText(p);
    const QList<TextMatch> found = rules.find(pt.text);
    int done = 0;
    for (int i = int(found.size()) - 1; i >= 0; --i) {
        if (found[i].same) continue;
        if (trackReplacement(dom, pt, found[i].start, found[i].end, found[i].replacement, stamp, nextId).isEmpty()) continue;
        ++done;
        ++rules.used[found[i].rule];
    }
    return done;
}

/// Table rows and cells in reading order, those inside content controls included.
inline void collectTableParts(const QDomElement &from, const QString &tag, QList<QDomElement> &out)
{
    static const QSet<QString> wrap{QStringLiteral("sdt"), QStringLiteral("sdtContent"), QStringLiteral("customXml"), QStringLiteral("smartTag")};
    for (QDomElement ch = from.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString t = mpLocalTag(ch);
        if (t == tag) out.append(ch);
        else if (wrap.contains(t)) collectTableParts(ch, tag, out);
    }
}
inline QList<QDomElement> tableRows(const QDomElement &tbl) { QList<QDomElement> v; collectTableParts(tbl, QStringLiteral("tr"), v); return v; }
inline QList<QDomElement> rowCells(const QDomElement &tr) { QList<QDomElement> v; collectTableParts(tr, QStringLiteral("tc"), v); return v; }

/// Every paragraph below the element, those of text boxes and nested tables included. A legacy copy (mc:Fallback) is marked.
struct ParagraphRef
{
    QDomElement p;
    bool copy = false;
};
inline void collectParagraphs(const QDomElement &el, QList<ParagraphRef> &out, bool copy = false)
{
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString t = mpLocalTag(ch);
        if (t == QLatin1String("p") && !ch.tagName().startsWith(QLatin1String("a:"))) out.append({ch, copy});
        collectParagraphs(ch, out, copy || t == QLatin1String("Fallback"));
    }
}

/// Paragraphs at or below the given place of the document model ("body/tbl[0]/tr[1]/tc[0]/p[0]").
inline QDomElement elementAtBlockPath(const QDomElement &partRoot, const QString &path)
{
    QStringList steps = path.trimmed().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (steps.isEmpty()) return {};
    QDomElement at = mpLocalTag(partRoot) == QLatin1String("document") ? childByLocal(partRoot, QStringLiteral("body")) : partRoot;
    if (!steps.first().contains(QLatin1Char('['))) steps.removeFirst();
    for (const QString &s : steps) {
        const QString name = s.section(QLatin1Char('['), 0, 0);
        int left = s.contains(QLatin1Char('[')) ? s.section(QLatin1Char('['), 1).section(QLatin1Char(']'), 0, 0).toInt() : 0;
        QDomElement hit;
        if (name == QLatin1String("tr") || name == QLatin1String("tc")) { // counted through content controls, as the model does
            const QList<QDomElement> v = name == QLatin1String("tr") ? tableRows(at) : rowCells(at);
            if (left < 0 || left >= v.size()) return {};
            at = v[left];
            continue;
        }
        for (QDomElement ch = at.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) if (mpLocalTag(ch) == name && left-- == 0) { hit = ch; break; }
        if (hit.isNull()) return {};
        at = name == QLatin1String("AlternateContent") ? hit.firstChildElement() : hit;
    }
    return at;
}

/// Gives the paragraph a new text. Pictures, note marks, fields and bookmarks stay; the look is that of the old first character.
inline void setParagraphText(QDomDocument &dom, QDomElement p, const QString &raw, const QDomElement &rPr = QDomElement())
{
    const QString text = xmlSafeText(raw);
    const ParagraphText pt = paragraphText(p);
    bool placed = false;
    for (const TextPiece &pc : pt.pieces) {
        if (pc.barrier) continue;
        QDomNode run = pc.node.parentNode();
        if (!placed) for (const QDomElement &n : textNodes(dom, tagPrefix(pc.node), text)) run.insertBefore(n, pc.node);
        run.removeChild(pc.node);
        placed = true;
    }
    if (placed || text.isEmpty()) return;
    const QString w = tagPrefix(p);
    QDomElement r = dom.createElement(w + QStringLiteral("r"));
    if (!rPr.isNull()) r.appendChild(rPr.cloneNode(true));
    for (const QDomElement &n : textNodes(dom, w, text)) r.appendChild(n);
    p.appendChild(r);
}

/// The part as bytes without characters that XML 1.0 forbids.
inline QByteArray xmlBytes(const QDomDocument &dom)
{
    QByteArray b = dom.toByteArray(-1);
    b.removeIf([](char c) { return static_cast<unsigned char>(c) < 0x20 && c != '\n' && c != '\r' && c != '\t'; });
    return b;
}

/// Unlinks a copied fragment from what must be unique: bookmarks, comments, note marks, revisions, paragraph ids.
inline void makeCopyUnique(QDomElement el)
{
    static const QSet<QString> gone{QStringLiteral("bookmarkStart"), QStringLiteral("bookmarkEnd"), QStringLiteral("commentRangeStart"), QStringLiteral("commentRangeEnd"),
                                    QStringLiteral("commentReference"), QStringLiteral("footnoteReference"), QStringLiteral("endnoteReference"), QStringLiteral("del"),
                                    QStringLiteral("moveFrom"), QStringLiteral("moveFromRangeStart"), QStringLiteral("moveFromRangeEnd"), QStringLiteral("moveToRangeStart"),
                                    QStringLiteral("moveToRangeEnd"), QStringLiteral("rPrChange"), QStringLiteral("pPrChange"), QStringLiteral("trPrChange"), QStringLiteral("tcPrChange")};
    for (const char *a : {"w14:paraId", "w14:textId"}) el.removeAttribute(QString::fromLatin1(a));
    for (QDomElement ch = el.firstChildElement(); !ch.isNull();) {
        QDomElement next = ch.nextSiblingElement();
        const QString t = mpLocalTag(ch);
        if (gone.contains(t)) {
            el.removeChild(ch);
        } else {
            makeCopyUnique(ch);
            if (t == QLatin1String("ins") || t == QLatin1String("moveTo")) {
                while (ch.hasChildNodes()) el.insertBefore(ch.firstChild(), ch);
                el.removeChild(ch);
            } else if (t == QLatin1String("sdt")) {
                const QDomElement pr = childByLocal(ch, QStringLiteral("sdtPr"));
                const QDomElement id = childByLocal(pr, QStringLiteral("id"));
                if (!id.isNull()) pr.toElement().removeChild(id);
            }
        }
        ch = next;
    }
}

/// Gives the results of the DOCPROPERTY fields that name one of the properties their new value. Returns the number of fields.
inline int refreshPropertyFields(QDomDocument &dom, const QDomElement &root, const QHash<QString, QString> &valueByLowerName)
{
    auto valueFor = [&](const QString &instr) -> const QString * {
        const QString s = instr.trimmed();
        if (!s.startsWith(QLatin1String("DOCPROPERTY"), Qt::CaseInsensitive)) return nullptr;
        QString name = s.mid(11).trimmed();
        name = name.startsWith(QLatin1Char('"')) ? name.mid(1).section(QLatin1Char('"'), 0, 0) : name.section(QLatin1Char(' '), 0, 0).section(QLatin1Char('\\'), 0, 0);
        const auto it = valueByLowerName.constFind(name.trimmed().toLower());
        return it == valueByLowerName.constEnd() ? nullptr : &it.value();
    };
    int done = 0;
    QList<QDomElement> simple;
    collectByLocal(root, QStringLiteral("fldSimple"), simple);
    for (const QDomElement &f : std::as_const(simple)) {
        if (const QString *v = valueFor(mpAttrLocal(f, QStringLiteral("instr")))) { setParagraphText(dom, f, *v); ++done; }
    }
    struct Field { QString instr; bool result = false; QDomElement separate; QList<QDomElement> texts; };
    QList<Field> open;
    std::function<void(const QDomElement &)> walk = [&](const QDomElement &el) {
        for (QDomElement ch = el.firstChildElement(); !ch.isNull();) {
            const QDomElement next = ch.nextSiblingElement();
            const QString t = mpLocalTag(ch);
            if (t == QLatin1String("fldChar")) {
                const QString kind = mpAttrLocal(ch, QStringLiteral("fldCharType"));
                if (kind == QLatin1String("begin")) open.append(Field{});
                else if (!open.isEmpty() && kind == QLatin1String("separate")) { open.last().result = true; open.last().separate = ch; }
                else if (!open.isEmpty() && kind == QLatin1String("end")) {
                    const Field f = open.takeLast();
                    const QString *v = valueFor(f.instr);
                    if (v && f.result) {
                        if (f.texts.isEmpty()) {
                            QDomElement run = f.separate.parentNode().toElement();
                            QDomElement r = dom.createElement(tagPrefix(run) + QStringLiteral("r"));
                            const QDomElement rPr = childByLocal(run, QStringLiteral("rPr"));
                            if (!rPr.isNull()) r.appendChild(rPr.cloneNode(true));
                            for (const QDomElement &n : textNodes(dom, tagPrefix(run), xmlSafeText(*v))) r.appendChild(n);
                            run.parentNode().insertAfter(r, run);
                        } else {
                            for (int i = 0; i < f.texts.size(); ++i) setPlainText(dom, f.texts[i], i ? QString() : xmlSafeText(*v));
                        }
                        ++done;
                    }
                }
            } else if (t == QLatin1String("instrText")) {
                if (!open.isEmpty() && !open.last().result) open.last().instr += ch.text();
            } else if (t == QLatin1String("t")) {
                if (!open.isEmpty() && open.last().result) open.last().texts.append(ch);
            } else {
                walk(ch);
            }
            ch = next;
        }
    };
    walk(root);
    return done;
}

/// Switches on the recording of changes at the place the schema gives it.
inline void addTrackRevisions(QDomDocument &d)
{
    static const QSet<QString> earlier{
        QStringLiteral("writeProtection"), QStringLiteral("view"), QStringLiteral("zoom"), QStringLiteral("removePersonalInformation"), QStringLiteral("removeDateAndTime"),
        QStringLiteral("doNotDisplayPageBoundaries"), QStringLiteral("displayBackgroundShape"), QStringLiteral("printPostScriptOverText"),
        QStringLiteral("printFractionalCharacterWidth"), QStringLiteral("printFormsData"), QStringLiteral("embedTrueTypeFonts"), QStringLiteral("embedSystemFonts"),
        QStringLiteral("saveSubsetFonts"), QStringLiteral("saveFormsData"), QStringLiteral("mirrorMargins"), QStringLiteral("alignBordersAndEdges"),
        QStringLiteral("bordersDoNotSurroundHeader"), QStringLiteral("bordersDoNotSurroundFooter"), QStringLiteral("gutterAtTop"), QStringLiteral("hideSpellingErrors"),
        QStringLiteral("hideGrammaticalErrors"), QStringLiteral("activeWritingStyle"), QStringLiteral("proofState"), QStringLiteral("formsDesign"),
        QStringLiteral("attachedTemplate"), QStringLiteral("linkStyles"), QStringLiteral("stylePaneFormatFilter"), QStringLiteral("stylePaneSortMethod"),
        QStringLiteral("documentType"), QStringLiteral("mailMerge"), QStringLiteral("revisionView")};
    QDomElement root = d.documentElement();
    if (!childByLocal(root, QStringLiteral("trackRevisions")).isNull()) return;
    const QDomElement e = d.createElement(tagPrefix(root) + QStringLiteral("trackRevisions"));
    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) if (!earlier.contains(mpLocalTag(ch))) { root.insertBefore(e, ch); return; }
    root.appendChild(e);
}

} // namespace AiWordXml
