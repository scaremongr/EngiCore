#include "AiWordDiffRedlineEngine.h"
#include "AiOoxmlPackage.h"

#include "AiToolCancellation.h"
#include "AiWordSchemaAndIds.h"
#include "AiWordTextOps.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDomDocument>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QVector>
#include <algorithm>
#include <functional>

using namespace AiWordXml;

// The redline is built inside a copy of the old document. Every difference becomes a tracked revision, so accepting all of them
// gives the new text and rejecting all of them gives the old one. What cannot be shown as a revision (page settings, styles,
// added headers) is listed in the report and never counted as identical.

namespace {

using Pairs = QList<QPair<int, int>>;

QString digest(const QByteArray &b) { return QString::fromLatin1(QCryptographicHash::hash(b, QCryptographicHash::Sha1).toHex().left(16)); }

bool isRevisionTag(const QString &t)
{
    static const QSet<QString> k{QStringLiteral("ins"), QStringLiteral("del"), QStringLiteral("moveFrom"), QStringLiteral("moveTo"),
                                 QStringLiteral("rPrChange"), QStringLiteral("pPrChange"), QStringLiteral("tblPrChange"), QStringLiteral("trPrChange"),
                                 QStringLiteral("tcPrChange"), QStringLiteral("sectPrChange"), QStringLiteral("tblGridChange"), QStringLiteral("cellIns"),
                                 QStringLiteral("cellDel"), QStringLiteral("cellMerge")};
    return k.contains(t);
}

bool isRangeMark(const QString &t)
{
    static const QSet<QString> k{QStringLiteral("bookmarkStart"), QStringLiteral("bookmarkEnd"), QStringLiteral("commentRangeStart"),
                                 QStringLiteral("commentRangeEnd"), QStringLiteral("proofErr"), QStringLiteral("permStart"), QStringLiteral("permEnd"),
                                 QStringLiteral("commentReference"), QStringLiteral("lastRenderedPageBreak"), QStringLiteral("annotationRef")};
    return k.contains(t);
}

bool isInlineContainer(const QString &t)
{
    return t == QLatin1String("hyperlink") || t == QLatin1String("fldSimple") || t == QLatin1String("smartTag") || t == QLatin1String("customXml") ||
           t == QLatin1String("sdt") || t == QLatin1String("dir") || t == QLatin1String("bdo");
}

/// Longest common subsequence of two key sequences. Large inputs are first split at keys that occur once on both sides.
Pairs lcsPairs(const QVector<int> &a, const QVector<int> &b, int a0, int a1, int b0, int b1)
{
    Pairs head, tail, mid;
    while (a0 < a1 && b0 < b1 && a.at(a0) == b.at(b0)) head.append({a0++, b0++});
    while (a0 < a1 && b0 < b1 && a.at(a1 - 1) == b.at(b1 - 1)) tail.prepend({--a1, --b1});
    const int n = a1 - a0, m = b1 - b0;
    if (n > 0 && m > 0) {
        if (qint64(n) * m <= 9000000) {
            QVector<int> dp((n + 1) * (m + 1), 0);
            const auto at = [m](int i, int j) { return i * (m + 1) + j; };
            for (int i = n - 1; i >= 0; --i)
                for (int j = m - 1; j >= 0; --j)
                    dp[at(i, j)] = a.at(a0 + i) == b.at(b0 + j) ? dp.at(at(i + 1, j + 1)) + 1 : qMax(dp.at(at(i + 1, j)), dp.at(at(i, j + 1)));
            for (int i = 0, j = 0; i < n && j < m;) {
                if (a.at(a0 + i) == b.at(b0 + j)) mid.append({a0 + i++, b0 + j++});
                else if (dp.at(at(i + 1, j)) >= dp.at(at(i, j + 1))) ++i;
                else ++j;
            }
        } else {
            QHash<int, int> ca, cb, pb;
            for (int i = a0; i < a1; ++i) ++ca[a.at(i)];
            for (int j = b0; j < b1; ++j) { ++cb[b.at(j)]; pb.insert(b.at(j), j); }
            // longest increasing run of the unique pairs
            QVector<QPair<int, int>> unique;
            for (int i = a0; i < a1; ++i) if (ca.value(a.at(i)) == 1 && cb.value(a.at(i)) == 1) unique.append({i, pb.value(a.at(i))});
            QVector<int> ends, prev(unique.size(), -1);
            for (int k = 0; k < unique.size(); ++k) {
                const auto it = std::lower_bound(ends.begin(), ends.end(), unique.at(k).second, [&](int e, int v) { return unique.at(e).second < v; });
                const int pos = int(it - ends.begin());
                if (pos > 0) prev[k] = ends.at(pos - 1);
                if (it == ends.end()) ends.append(k); else ends[pos] = k;
            }
            Pairs anchors;
            for (int k = ends.isEmpty() ? -1 : ends.last(); k >= 0; k = prev.at(k)) anchors.prepend(unique.at(k));
            if (!anchors.isEmpty()) {
                int i = a0, j = b0;
                for (const auto &p : anchors) {
                    mid += lcsPairs(a, b, i, p.first, j, p.second);
                    mid.append(p);
                    i = p.first + 1;
                    j = p.second + 1;
                }
                mid += lcsPairs(a, b, i, a1, j, b1);
            }
        }
    }
    return head + mid + tail;
}

Pairs lcsPairs(const QStringList &a, const QStringList &b)
{
    QHash<QString, int> ids;
    const auto encode = [&](const QStringList &l) {
        QVector<int> v;
        v.reserve(l.size());
        for (const QString &s : l) {
            auto it = ids.constFind(s);
            if (it == ids.constEnd()) it = ids.insert(s, int(ids.size()));
            v.append(it.value());
        }
        return v;
    };
    const QVector<int> x = encode(a), y = encode(b);
    return lcsPairs(x, y, 0, int(x.size()), 0, int(y.size()));
}

QStringList textTokens(const QString &text)
{
    static const QRegularExpression rx(QStringLiteral("\\s+|[\\p{L}\\p{N}_]+(?:[.,/\\-][\\p{L}\\p{N}_]+)*|."),
                                       QRegularExpression::DotMatchesEverythingOption | QRegularExpression::UseUnicodePropertiesOption);
    QStringList out;
    for (auto it = rx.globalMatch(text); it.hasNext();) out.append(it.next().captured());
    return out;
}

/// Visible text of a paragraph or block for the report.
QString plainText(const QDomElement &el)
{
    QString out;
    std::function<void(const QDomElement &)> walk = [&](const QDomElement &e) {
        bool firstParagraph = true;
        for (QDomElement ch = e.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const QString t = mpLocalTag(ch);
            if (t == QLatin1String("t") || t == QLatin1String("delText")) out += ch.text();
            else if (t == QLatin1String("tab")) out += QLatin1Char('\t');
            else if (t == QLatin1String("br") || t == QLatin1String("cr")) out += QLatin1Char('\n');
            else if (t == QLatin1String("noBreakHyphen")) out += QLatin1Char('-');
            else if (t == QLatin1String("sym")) out += QStringLiteral("[символ %1]").arg(mpAttrLocal(ch, QStringLiteral("char")));
            else if (t == QLatin1String("drawing") || t == QLatin1String("pict") || t == QLatin1String("object")) out += QStringLiteral("[рисунок]");
            else if (t == QLatin1String("footnoteReference") || t == QLatin1String("endnoteReference")) out += QStringLiteral("[сноска]");
            else if (t == QLatin1String("pPr") || t == QLatin1String("rPr") || t == QLatin1String("instrText") || t == QLatin1String("Fallback")) continue;
            else if (t == QLatin1String("p")) { if (!firstParagraph) out += QLatin1Char('\n'); firstParagraph = false; walk(ch); }
            else if (t == QLatin1String("tr")) { walk(ch); out += QLatin1Char('\n'); }
            else if (t == QLatin1String("tc")) { walk(ch); out += QStringLiteral(" | "); }
            else walk(ch);
        }
    };
    walk(el);
    while (out.endsWith(QLatin1Char('\n')) || out.endsWith(QStringLiteral(" | "))) out.chop(out.endsWith(QLatin1Char('\n')) ? 1 : 3);
    return out;
}

/// One side of the comparison: resolves relationships, lists and notes so that equal content has an equal fingerprint
/// whatever ids the file uses.
class Side
{
public:
    AiOoxmlPackage pkg;
    AiOoxmlPackageAudit audit;
    QString mainPart;
    QHash<QString, QDomDocument> parts;
    QHash<QString, QHash<QString, AiOoxmlRelationship>> rels;
    QHash<QString, QDomElement> styles, nums, abstracts;
    QHash<QString, QDomElement> notes; ///< "footnote:2"
    QHash<QString, QString> noteText;  ///< fingerprint of a note by the same key
    const Side *other = nullptr;

    bool load(const QString &path, QString *err)
    {
        if (!pkg.open(path, AiOoxmlArchive::effectiveDefaultLimits(), err)) return false;
        audit = pkg.audit();
        mainPart = pkg.mainDocumentPartPath();
        for (auto it = audit.relationshipsBySource.cbegin(); it != audit.relationshipsBySource.cend(); ++it)
            for (const AiOoxmlRelationship &r : it.value()) rels[it.key()].insert(r.id, r);
        if (!dom(mainPart, err)) return false;
        if (childByLocal(parts[mainPart].documentElement(), QStringLiteral("body")).isNull()) {
            if (err) *err = QStringLiteral("В документе отсутствует w:body.");
            return false;
        }
        each(QStringLiteral("styles"), QStringLiteral("style"), [&](const QDomElement &e) { styles.insert(mpAttrLocal(e, QStringLiteral("styleId")), e); });
        each(QStringLiteral("numbering"), QStringLiteral("num"), [&](const QDomElement &e) { nums.insert(mpAttrLocal(e, QStringLiteral("numId")), e); });
        each(QStringLiteral("numbering"), QStringLiteral("abstractNum"), [&](const QDomElement &e) { abstracts.insert(mpAttrLocal(e, QStringLiteral("abstractNumId")), e); });
        for (const QString &k : {QStringLiteral("footnote"), QStringLiteral("endnote")}) {
            const QString part = partByRelType(pkg, audit, k + QLatin1Char('s'));
            each(k + QLatin1Char('s'), k, [&](const QDomElement &e) {
                const QString key = k + QLatin1Char(':') + mpAttrLocal(e, QStringLiteral("id"));
                notes.insert(key, e);
                noteText.insert(key, content(e, part));
            });
        }
        return true;
    }
    QDomDocument *dom(const QString &part, QString *err = nullptr)
    {
        if (part.isEmpty() || !pkg.hasPart(part)) return nullptr;
        if (!parts.contains(part)) {
            QDomDocument d;
            if (!parseMpDomStrict(pkg.partBytes(part), d, err)) return nullptr;
            parts.insert(part, d);
        }
        return &parts[part];
    }
    void each(const QString &relType, const QString &tag, const std::function<void(const QDomElement &)> &f)
    {
        if (QDomDocument *d = dom(partByRelType(pkg, audit, relType)))
            for (QDomElement ch = d->documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) if (mpLocalTag(ch) == tag) f(ch);
    }
    QString listPrint(const QString &numId) const
    {
        const QDomElement num = nums.value(numId);
        if (num.isNull()) return QStringLiteral("none");
        const QDomElement abs = abstracts.value(mpAttrLocal(childByLocal(num, QStringLiteral("abstractNumId")), QStringLiteral("val")));
        QString out = QStringLiteral("list");
        for (const QDomElement &src : {num, abs})
            for (QDomElement ch = src.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                const QString t = mpLocalTag(ch);
                if (t == QLatin1String("lvl") || t == QLatin1String("lvlOverride")) out += print(ch, QString());
            }
        return digest(out.toUtf8());
    }
    QString noteKey(const QString &kind, const QString &id) const
    {
        const QString text = noteText.value(kind + QLatin1Char(':') + id);
        if (!other) return text;
        for (auto it = other->noteText.cbegin(); it != other->noteText.cend(); ++it) if (it.value() == text) return digest(text.toUtf8());
        return QStringLiteral("changed"); // pairs with a changed note of the other document; its text is compared separately
    }
    QString content(const QDomElement &el, const QString &part) const
    {
        QString out;
        for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) out += print(ch, part);
        return out;
    }
    /// Canonical text of an element without ids that carry no meaning.
    QString print(const QDomElement &el, const QString &part) const
    {
        const QString t = mpLocalTag(el);
        if (isRangeMark(t) || t == QLatin1String("lang") || t == QLatin1String("noProof") || t == QLatin1String("rsid") || t == QLatin1String("Fallback")) return {};
        if (t == QLatin1String("footnoteReference") || t == QLatin1String("endnoteReference")) {
            return QStringLiteral("<%1 %2>").arg(t, noteKey(t.chopped(9), mpAttrLocal(el, QStringLiteral("id"))));
        }
        QStringList a;
        const bool shapeId = t == QLatin1String("docPr") || t == QLatin1String("cNvPr");
        const QDomNamedNodeMap attrs = el.attributes();
        for (int i = 0; i < attrs.count(); ++i) {
            const QString q = attrs.item(i).nodeName();
            QString v = attrs.item(i).nodeValue();
            const QString n = q.mid(q.indexOf(QLatin1Char(':')) + 1);
            if (q.startsWith(QLatin1String("xmlns")) || q == QLatin1String("xml:space") || n.startsWith(QLatin1String("rsid")) || n == QLatin1String("paraId") ||
                n == QLatin1String("textId") || n == QLatin1String("anchorId") || n == QLatin1String("editId") || (shapeId && n == QLatin1String("id"))) continue;
            if (q.startsWith(QLatin1String("r:"))) v = target(part, v);
            else if (t == QLatin1String("numId") && n == QLatin1String("val")) v = listPrint(v);
            a.append(n + QLatin1Char('=') + v);
        }
        a.sort();
        QString body;
        for (QDomNode ch = el.firstChild(); !ch.isNull(); ch = ch.nextSibling()) {
            if (ch.isElement()) body += print(ch.toElement(), part);
            else if (ch.isText() || ch.isCDATASection()) body += ch.nodeValue().toHtmlEscaped();
        }
        if ((t == QLatin1String("rPr") || t == QLatin1String("pPr") || t == QLatin1String("tcPr") || t == QLatin1String("trPr")) && body.isEmpty()) return {};
        return QLatin1Char('<') + t + (a.isEmpty() ? QString() : QLatin1Char(' ') + a.join(QLatin1Char(' '))) + QLatin1Char('>') + body + QStringLiteral("</>");
    }
    QString target(const QString &part, const QString &rid) const
    {
        const AiOoxmlRelationship r = rels.value(part).value(rid);
        if (r.id.isEmpty()) return rid;
        if (r.isExternal || !pkg.hasPart(r.resolvedPartPath)) return r.target;
        QByteArray b = pkg.partSha256(r.resolvedPartPath);
        for (const AiOoxmlRelationship &s : rels.value(r.resolvedPartPath)) b += s.isExternal ? s.target.toUtf8() : pkg.partSha256(s.resolvedPartPath);
        return digest(b);
    }
};

struct Atom {
    enum Kind { Text, Node, Group, Container, Mark };
    Kind kind = Text;
    QString key;    ///< equality without run formatting
    QString text;   ///< Text
    QDomElement el; ///< Node: child of a run or a paragraph-level element; Container: original; Mark: range mark
    QDomElement rpr;
    bool inRun = true;
    bool ownRun = false; ///< the mark stands inside a run
    QString format; ///< fingerprint of the run properties
    QString shell;  ///< Container: tag and attributes
    QList<Atom> children;
};

class Builder
{
public:
    Side &o, &n;
    AiWordDiffReport &rep;
    QString author, date, W;
    AiOoxmlIdAllocator ids;
    QStringList revisions;
    int insertions = 0, deletions = 0;
    QHash<QString, QByteArray> newParts;  ///< binary and other parts copied from the new document
    QSet<QString> dirty;
    QHash<QString, QDomDocument> relDoms;
    QDomDocument types;
    QHash<QString, QString> copiedParts, noteMap, numMap, styleMap, bookmarkMap;
    QSet<QString> oldBookmarks;
    QHash<QString, QList<QPair<QString, QString>>> nsFor;
    QList<QPair<QString, QString>> notePairs;
    QSet<QString> pairedNotes;
    QString oPart, nPart; ///< the parts being compared now
    bool typesDirty = false;

    Builder(Side &oldSide, Side &newSide, AiWordDiffReport &r) : o(oldSide), n(newSide), rep(r)
    {
        W = tagPrefix(o.parts[o.mainPart].documentElement());
        ids.scanPackage(o.pkg);
        parseMpDomStrict(o.pkg.partBytes(QStringLiteral("[Content_Types].xml")), types, nullptr);
        for (const QString &p : o.pkg.partPaths()) {
            if (!p.startsWith(QLatin1String("word/")) || !p.endsWith(QLatin1String(".xml"))) continue;
            static const QRegularExpression rx(QStringLiteral("bookmarkStart[^>]*name=\"([^\"]*)\""));
            for (auto it = rx.globalMatch(QString::fromUtf8(o.pkg.partBytes(p))); it.hasNext();) oldBookmarks.insert(it.next().captured(1));
        }
    }

    // ---------- reporting ----------
    AiWordDiffItem &change(const QString &kind, const QString &op, const QString &np, int oi, int ni, const QString &ot, const QString &nt, const QString &detail = {})
    {
        AiWordDiffItem c;
        c.kind = kind;
        c.partPath = oPart;
        c.oldBlockPath = op;
        c.newBlockPath = np;
        c.oldIndex = oi;
        c.newIndex = ni;
        c.oldText = ot;
        c.newText = nt;
        c.detail = detail;
        rep.changes.append(c);
        return rep.changes.last();
    }
    void notShown(const QString &reason, const QString &detail, const QString &part = {})
    {
        AiWordDiffItem c;
        c.kind = QStringLiteral("incomparable");
        c.partPath = part.isEmpty() ? oPart : part;
        c.incomparable = true;
        c.incomparableReason = reason;
        c.detail = detail;
        rep.incomparableItems.append(c);
        if (!rep.warnings.contains(detail)) rep.warnings.append(detail);
    }

    // ---------- revisions ----------
    QDomDocument &doc() { return o.parts[oPart]; }
    QDomElement make(const QString &tag) { return doc().createElement(W + tag); }
    QDomElement revision(const QString &tag)
    {
        QDomElement e = make(tag);
        const QString id = QString::number(ids.nextRevisionId());
        e.setAttribute(W + QStringLiteral("id"), id);
        e.setAttribute(W + QStringLiteral("author"), author);
        e.setAttribute(W + QStringLiteral("date"), date);
        revisions.append(id);
        return e;
    }

    // ---------- copying from the new document ----------
    QDomDocument &relDom(const QString &part)
    {
        if (!relDoms.contains(part)) {
            QDomDocument d;
            const QByteArray have = o.pkg.partBytes(relsPathFor(part));
            parseMpDomStrict(!have.isEmpty() ? have : QByteArray("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?><Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"/>"), d, nullptr);
            relDoms.insert(part, d);
        }
        return relDoms[part];
    }
    QString addRel(const QString &part, const QString &type, const QString &target, bool external)
    {
        QDomDocument &d = relDom(part);
        QDomElement e = d.createElement(QStringLiteral("Relationship"));
        const QString id = QStringLiteral("rId%1").arg(scanMaxRid(d) + 1);
        e.setAttribute(QStringLiteral("Id"), id);
        e.setAttribute(QStringLiteral("Type"), type);
        e.setAttribute(QStringLiteral("Target"), target);
        if (external) e.setAttribute(QStringLiteral("TargetMode"), QStringLiteral("External"));
        d.documentElement().appendChild(e);
        dirty.insert(relsPathFor(part));
        return id;
    }
    void addType(const QString &part, const QString &contentType)
    {
        if (contentType.isEmpty()) return;
        const QString ext = part.mid(part.lastIndexOf(QLatin1Char('.')) + 1);
        for (QDomElement ch = types.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement())
            if (mpLocalTag(ch) == QLatin1String("Default") && ch.attribute(QStringLiteral("Extension")).compare(ext, Qt::CaseInsensitive) == 0 && ch.attribute(QStringLiteral("ContentType")) == contentType) return;
        QDomElement e = types.createElement(QStringLiteral("Override"));
        e.setAttribute(QStringLiteral("PartName"), QLatin1Char('/') + part);
        e.setAttribute(QStringLiteral("ContentType"), contentType);
        types.documentElement().appendChild(e);
        typesDirty = true;
    }
    static QString relative(const QString &from, const QString &to)
    {
        return QDir(QLatin1Char('/') + from.left(from.lastIndexOf(QLatin1Char('/')) + 1)).relativeFilePath(QLatin1Char('/') + to);
    }
    QString copyPart(const QString &src)
    {
        if (copiedParts.contains(src)) return copiedParts.value(src);
        if (o.pkg.hasPart(src) && o.pkg.partSha256(src) == n.pkg.partSha256(src) && n.rels.value(src).isEmpty()) return src;
        const int cut = int(src.lastIndexOf(QLatin1Char('/'))) + 1;
        QString dst = src;
        for (int i = 1; o.pkg.hasPart(dst) || newParts.contains(dst); ++i) dst = src.left(cut) + QStringLiteral("new%1_").arg(i) + src.mid(cut);
        copiedParts.insert(src, dst);
        newParts.insert(dst, n.pkg.partBytes(src));
        addType(dst, n.pkg.contentTypes().contentTypeForPart(src));
        QDomDocument d;
        if (!n.rels.value(src).isEmpty() && parseMpDomStrict(n.pkg.partBytes(relsPathFor(src)), d, nullptr)) {
            for (QDomElement ch = d.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                const AiOoxmlRelationship r = n.rels.value(src).value(ch.attribute(QStringLiteral("Id")));
                if (!r.isExternal && n.pkg.hasPart(r.resolvedPartPath)) ch.setAttribute(QStringLiteral("Target"), relative(dst, copyPart(r.resolvedPartPath)));
            }
            newParts.insert(relsPathFor(dst), serializeMpDomUtf8(d));
        }
        return dst;
    }
    QHash<QString, QString> relMap; ///< "new part|rId" to the id in the old part
    QString relFor(const QString &rid)
    {
        const QString key = nPart + QLatin1Char('|') + rid;
        if (relMap.contains(key)) return relMap.value(key);
        const AiOoxmlRelationship r = n.rels.value(nPart).value(rid);
        if (r.id.isEmpty()) return rid;
        QString id;
        for (const AiOoxmlRelationship &x : o.rels.value(oPart)) if (x.type == r.type && x.isExternal == r.isExternal && o.target(oPart, x.id) == n.target(nPart, rid)) { id = x.id; break; }
        if (id.isEmpty()) id = addRel(oPart, r.type, r.isExternal || !n.pkg.hasPart(r.resolvedPartPath) ? r.target : relative(oPart, copyPart(r.resolvedPartPath)), r.isExternal);
        relMap.insert(key, id);
        return id;
    }
    /// The shared part of the old document (styles, numbering, notes), created when it does not exist.
    QDomDocument *sharedPart(const QString &type, QString *pathOut = nullptr)
    {
        QString path = partByRelType(o.pkg, o.audit, type);
        if (path.isEmpty()) path = o.mainPart.left(o.mainPart.lastIndexOf(QLatin1Char('/')) + 1) + type + QStringLiteral(".xml");
        if (pathOut) *pathOut = path;
        if (!o.parts.contains(path)) {
            QDomDocument d;
            if (o.pkg.hasPart(path)) { if (!parseMpDomStrict(o.pkg.partBytes(path), d, nullptr)) return nullptr; }
            else {
                parseMpDomStrict(QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?><w:%1 xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>").arg(type).toUtf8(), d, nullptr);
                addType(path, QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.%1+xml").arg(type));
                addRel(o.mainPart, QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/") + type, relative(o.mainPart, path), false);
            }
            o.parts.insert(path, d);
        }
        dirty.insert(path);
        return &o.parts[path];
    }
    void needStyle(const QString &id)
    {
        if (id.isEmpty() || styleMap.contains(id) || o.styles.contains(id) || !n.styles.contains(id)) return;
        styleMap.insert(id, id);
        QDomDocument *d = sharedPart(QStringLiteral("styles"));
        if (!d) return;
        const QDomElement src = n.styles.value(id);
        const auto ns = uniteRoots(d->documentElement(), src.ownerDocument().documentElement());
        QDomElement c = importElement(*d, src, ns);
        c.removeAttribute(tagPrefix(c) + QStringLiteral("default"));
        d->documentElement().appendChild(c);
        for (const QString &t : {QStringLiteral("basedOn"), QStringLiteral("next"), QStringLiteral("link")}) needStyle(mpAttrLocal(childByLocal(c, t), QStringLiteral("val")));
        QDomElement num = childByLocal(childByLocal(childByLocal(c, QStringLiteral("pPr")), QStringLiteral("numPr")), QStringLiteral("numId"));
        if (!num.isNull()) mpSetAttrLocal(num, QStringLiteral("val"), W + QStringLiteral("val"), listFor(mpAttrLocal(num, QStringLiteral("val"))));
    }
    QString listFor(const QString &numId)
    {
        if (numId == QLatin1String("0") || !n.nums.contains(numId)) return numId;
        if (numMap.contains(numId)) return numMap.value(numId);
        const QString want = n.listPrint(numId);
        if (o.nums.contains(numId) && o.listPrint(numId) == want) { numMap.insert(numId, numId); return numId; }
        QStringList same;
        for (auto it = o.nums.cbegin(); it != o.nums.cend(); ++it) if (o.listPrint(it.key()) == want) same.append(it.key());
        std::sort(same.begin(), same.end());
        if (!same.isEmpty()) { numMap.insert(numId, same.first()); return same.first(); }
        QDomDocument *d = sharedPart(QStringLiteral("numbering"));
        if (!d) return numId;
        QDomElement root = d->documentElement();
        int maxAbs = -1, maxNum = 0;
        QDomElement firstNum;
        for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            maxAbs = qMax(maxAbs, mpLocalTag(ch) == QLatin1String("abstractNum") ? mpAttrLocal(ch, QStringLiteral("abstractNumId")).toInt() : -1);
            if (mpLocalTag(ch) == QLatin1String("num")) { maxNum = qMax(maxNum, mpAttrLocal(ch, QStringLiteral("numId")).toInt()); if (firstNum.isNull()) firstNum = ch; }
        }
        const QDomElement src = n.nums.value(numId);
        const auto ns = uniteRoots(root, src.ownerDocument().documentElement());
        QDomElement num = importElement(*d, src, ns);
        QDomElement ref = childByLocal(num, QStringLiteral("abstractNumId"));
        QDomElement abs = importElement(*d, n.abstracts.value(mpAttrLocal(ref, QStringLiteral("val"))), ns);
        const QString freshNum = QString::number(maxNum + 1);
        mpSetAttrLocal(num, QStringLiteral("numId"), W + QStringLiteral("numId"), freshNum);
        mpSetAttrLocal(ref, QStringLiteral("val"), W + QStringLiteral("val"), QString::number(maxAbs + 1));
        if (!abs.isNull()) {
            mpSetAttrLocal(abs, QStringLiteral("abstractNumId"), W + QStringLiteral("abstractNumId"), QString::number(maxAbs + 1));
            const QDomElement nsid = childByLocal(abs, QStringLiteral("nsid"));
            if (!nsid.isNull()) abs.removeChild(nsid);
            QList<QDomElement> bullets;
            collectByLocal(abs, QStringLiteral("lvlPicBulletId"), bullets);
            for (QDomElement b : bullets) b.parentNode().removeChild(b); // the picture belongs to the other package
            if (firstNum.isNull()) root.appendChild(abs); else root.insertBefore(abs, firstNum);
        }
        root.appendChild(num);
        numMap.insert(numId, freshNum);
        return freshNum;
    }
    QString noteFor(const QString &kind, const QString &id)
    {
        const QString key = kind + QLatin1Char(':') + id;
        if (noteMap.contains(key) || !n.notes.contains(key)) return noteMap.value(key, id);
        QString path;
        QDomDocument *d = sharedPart(kind + QLatin1Char('s'), &path);
        if (!d) return id;
        int maxId = 0;
        for (QDomElement ch = d->documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) maxId = qMax(maxId, mpAttrLocal(ch, QStringLiteral("id")).toInt());
        const QString fresh = QString::number(maxId + 1);
        noteMap.insert(key, fresh);
        const QString so = oPart, sn = nPart;
        oPart = path;
        nPart = partByRelType(n.pkg, n.audit, kind + QLatin1Char('s'));
        QDomElement c = take(n.notes.value(key));
        mpSetAttrLocal(c, QStringLiteral("id"), W + QStringLiteral("id"), fresh);
        d->documentElement().appendChild(c);
        oPart = so;
        nPart = sn;
        return fresh;
    }
    /// Copies an element of the new part into the old one with every reference resolved.
    QDomElement take(const QDomElement &src)
    {
        QDomDocument &d = doc();
        const QString key = oPart + QLatin1Char('|') + nPart;
        if (!nsFor.contains(key)) nsFor.insert(key, uniteRoots(d.documentElement(), n.parts[nPart].documentElement()));
        QDomElement c = importElement(d, src, nsFor.value(key));
        fix(c);
        return c;
    }
    void fix(QDomElement e)
    {
        const QString t = mpLocalTag(e);
        const QDomNamedNodeMap attrs = e.attributes();
        for (int i = 0; i < attrs.count(); ++i) {
            QDomAttr a = attrs.item(i).toAttr();
            if (a.name().startsWith(QLatin1String("r:"))) a.setValue(relFor(a.value()));
        }
        const QString val = QStringLiteral("val"), id = QStringLiteral("id");
        if (t == QLatin1String("pStyle") || t == QLatin1String("rStyle") || t == QLatin1String("tblStyle")) needStyle(mpAttrLocal(e, val));
        else if (t == QLatin1String("numId")) mpSetAttrLocal(e, val, W + val, listFor(mpAttrLocal(e, val)));
        else if (t == QLatin1String("footnoteReference") || t == QLatin1String("endnoteReference")) mpSetAttrLocal(e, id, W + id, noteFor(t.chopped(9), mpAttrLocal(e, id)));
        else if (t == QLatin1String("docPr") || t == QLatin1String("cNvPr")) e.setAttribute(id, QString::number(ids.nextDrawingId()));
        for (QDomElement ch = e.firstChildElement(); !ch.isNull();) {
            const QDomElement next = ch.nextSiblingElement();
            const QString ct = mpLocalTag(ch);
            if (ct == QLatin1String("bookmarkStart") || ct == QLatin1String("bookmarkEnd")) { if (!adoptBookmark(ch)) e.removeChild(ch); }
            else if (isRangeMark(ct) || ct == QLatin1String("sectPr")) e.removeChild(ch);
            else fix(ch);
            ch = next;
        }
    }
    /// A bookmark of the new document is kept when the old one has none of that name, so that REF fields find it.
    bool adoptBookmark(QDomElement e)
    {
        const QString oldId = mpAttrLocal(e, QStringLiteral("id")), key = nPart + QLatin1Char('|') + oldId;
        if (mpLocalTag(e) == QLatin1String("bookmarkStart")) {
            const QString name = mpAttrLocal(e, QStringLiteral("name"));
            if (oldBookmarks.contains(name)) return false;
            oldBookmarks.insert(name);
            bookmarkMap.insert(key, QString::number(ids.nextBookmarkId()));
        }
        if (!bookmarkMap.contains(key)) return false;
        mpSetAttrLocal(e, QStringLiteral("id"), W + QStringLiteral("id"), bookmarkMap.value(key));
        return true;
    }

    // ---------- paragraph content ----------
    QList<Atom> atoms(const QDomElement &parent, const Side &s, const QString &part) const
    {
        QList<Atom> flat;
        for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const QString t = mpLocalTag(ch);
            if (t == QLatin1String("pPr") || t == QLatin1String("sdtPr") || t == QLatin1String("sdtEndPr") || t == QLatin1String("smartTagPr") || t == QLatin1String("customXmlPr") || t == QLatin1String("proofErr")) continue;
            Atom a;
            if (isRangeMark(t)) {
                a.kind = Atom::Mark;
                a.el = ch;
                flat.append(a);
            } else if (t == QLatin1String("r")) {
                const QDomElement rpr = childByLocal(ch, QStringLiteral("rPr"));
                const QString format = rpr.isNull() ? QString() : s.print(rpr, part);
                for (QDomElement c = ch.firstChildElement(); !c.isNull(); c = c.nextSiblingElement()) {
                    const QString ct = mpLocalTag(c);
                    if (ct == QLatin1String("rPr") || ct == QLatin1String("lastRenderedPageBreak")) continue;
                    a = Atom();
                    a.rpr = rpr;
                    a.format = format;
                    if (ct == QLatin1String("t")) {
                        for (const QString &w : textTokens(c.text())) { a.text = w; a.key = QLatin1Char('t') + w; flat.append(a); }
                        continue;
                    }
                    a.el = c;
                    a.kind = isRangeMark(ct) ? Atom::Mark : Atom::Node;
                    a.ownRun = true;
                    a.key = QLatin1Char('n') + s.print(c, part);
                    flat.append(a);
                }
            } else if (isInlineContainer(t)) {
                a.kind = Atom::Container;
                a.el = ch;
                const QDomElement inner = t == QLatin1String("sdt") ? childByLocal(ch, QStringLiteral("sdtContent")) : ch;
                a.children = atoms(inner, s, part);
                a.shell = s.print(ch.cloneNode(false).toElement(), part) + s.print(childByLocal(ch, QStringLiteral("sdtPr")), part);
                a.key = QLatin1Char('c') + a.shell;
                for (const Atom &c : std::as_const(a.children)) a.key += c.key + c.format + QChar(1);
                flat.append(a);
            } else {
                a.kind = Atom::Node;
                a.inRun = false;
                a.el = ch;
                a.key = QLatin1Char('m') + s.print(ch, part);
                flat.append(a);
            }
        }
        // a complete field is one unit: its code and result change together
        QList<Atom> out;
        for (int i = 0; i < flat.size(); ++i) {
            const auto type = [&](int k) { return flat.at(k).kind == Atom::Node && mpLocalTag(flat.at(k).el) == QLatin1String("fldChar") ? mpAttrLocal(flat.at(k).el, QStringLiteral("fldCharType")) : QString(); };
            if (type(i) == QLatin1String("begin")) {
                int depth = 0, end = -1;
                for (int k = i; k < flat.size() && end < 0; ++k) {
                    if (type(k) == QLatin1String("begin")) ++depth;
                    else if (type(k) == QLatin1String("end") && --depth == 0) end = k;
                }
                if (end > 0) {
                    Atom g;
                    g.kind = Atom::Group;
                    for (int k = i; k <= end; ++k) { g.children.append(flat.at(k)); g.key += flat.at(k).key + flat.at(k).format + QChar(2); }
                    out.append(g);
                    i = end;
                    continue;
                }
            }
            out.append(flat.at(i));
        }
        return out;
    }

    enum Op { Keep, Del, Ins };
    struct Sink {
        QDomElement parent;
        QDomElement wrap; ///< current w:ins or w:del
        Op op = Keep;
        QDomElement run, text;
        QString runFormat;
        bool plainRun = false;
    };
    void closeRun(Sink &s) { s.run = QDomElement(); s.text = QDomElement(); s.plainRun = false; }
    void setOp(Sink &s, Op op)
    {
        if (s.op == op && (op == Keep || !s.wrap.isNull())) return;
        closeRun(s);
        s.op = op;
        s.wrap = QDomElement();
        if (op != Keep) {
            s.wrap = revision(op == Del ? QStringLiteral("del") : QStringLiteral("ins"));
            s.parent.appendChild(s.wrap);
            ++(op == Del ? deletions : insertions);
        }
    }
    void closeWrap(Sink &s) { closeRun(s); s.op = Keep; s.wrap = QDomElement(); }
    QDomElement host(Sink &s) { return s.op == Keep ? s.parent : s.wrap; }
    QDomElement copyOf(const QDomElement &e, bool fromNew) { return fromNew ? take(e) : e.cloneNode(true).toElement(); }
    /// Opens a run with the given properties; oldRpr is stored as the previous formatting.
    void openRun(Sink &s, const QDomElement &rpr, bool fromNew, const QString &format, const QDomElement *oldRpr = nullptr)
    {
        const QString key = format + (oldRpr ? QStringLiteral("|was") + (oldRpr->isNull() ? QString() : o.print(*oldRpr, oPart)) : QString());
        if (!s.run.isNull() && s.runFormat == key) return;
        closeRun(s);
        s.run = make(QStringLiteral("r"));
        s.runFormat = key;
        QDomElement props = rpr.isNull() ? QDomElement() : copyOf(rpr, fromNew);
        if (oldRpr) {
            if (props.isNull()) props = make(QStringLiteral("rPr"));
            QDomElement ch = revision(QStringLiteral("rPrChange"));
            ch.appendChild(oldRpr->isNull() ? make(QStringLiteral("rPr")) : oldRpr->cloneNode(true).toElement());
            props.appendChild(ch);
        }
        if (!props.isNull()) s.run.appendChild(props);
        host(s).appendChild(s.run);
    }
    void emitAtom(Sink &s, const Atom &a, Op op, const QDomElement *newRpr = nullptr, const QString &newFormat = {})
    {
        const bool fromNew = op == Ins;
        if (a.kind == Atom::Mark) {
            if (fromNew) {
                if (!a.ownRun && mpLocalTag(a.el).startsWith(QLatin1String("bookmark"))) {
                    QDomElement c = doc().importNode(a.el, true).toElement();
                    if (adoptBookmark(c)) { closeWrap(s); s.parent.appendChild(c); }
                }
                return;
            }
            closeWrap(s);
            if (a.ownRun) { openRun(s, a.rpr, false, a.format); s.run.appendChild(a.el.cloneNode(true)); closeRun(s); }
            else s.parent.appendChild(a.el.cloneNode(true));
            return;
        }
        if (a.kind == Atom::Group) {
            for (const Atom &c : a.children) emitAtom(s, c, op);
            return;
        }
        if (a.kind == Atom::Container) {
            closeWrap(s);
            Sink in;
            in.parent = shell(a, fromNew, s.parent);
            for (const Atom &c : a.children) emitAtom(in, c, op);
            return;
        }
        setOp(s, op);
        if (!a.inRun) {
            closeRun(s);
            host(s).appendChild(copyOf(a.el, fromNew));
            return;
        }
        if (newRpr) openRun(s, *newRpr, true, newFormat, &a.rpr);
        else openRun(s, a.rpr, fromNew, a.format);
        if (a.kind == Atom::Text) {
            if (s.text.isNull()) {
                s.text = make(op == Del ? QStringLiteral("delText") : QStringLiteral("t"));
                s.text.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                s.run.appendChild(s.text);
            }
            const QString all = s.text.text() + a.text;
            while (s.text.hasChildNodes()) s.text.removeChild(s.text.firstChild());
            s.text.appendChild(doc().createTextNode(all));
            return;
        }
        s.text = QDomElement();
        QDomElement c = copyOf(a.el, fromNew);
        if (op == Del && mpLocalTag(c) == QLatin1String("instrText")) c.setTagName(tagPrefix(c) + QStringLiteral("delInstrText"));
        s.run.appendChild(c);
    }
    QDomElement shell(const Atom &a, bool fromNew, QDomElement parent)
    {
        QDomElement c = fromNew ? doc().importNode(a.el, false).toElement() : a.el.cloneNode(false).toElement();
        if (fromNew) {
            fix(c);
            const QString key = oPart + QLatin1Char('|') + nPart;
            for (const auto &x : nsFor.value(key)) c.setAttribute(x.first, x.second);
        }
        parent.appendChild(c);
        QDomElement inner = c;
        for (QDomElement ch = a.el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const QString t = mpLocalTag(ch);
            if (t == QLatin1String("sdtPr") || t == QLatin1String("sdtEndPr") || t == QLatin1String("smartTagPr") || t == QLatin1String("customXmlPr")) c.appendChild(copyOf(ch, fromNew));
            else if (t == QLatin1String("sdtContent")) { inner = make(QStringLiteral("sdtContent")); c.appendChild(inner); }
        }
        return inner;
    }
    /// Writes the merged sequence; returns true when only formatting differs.
    void merge(Sink &s, const QList<Atom> &a, const QList<Atom> &b, bool &textChanged, bool &formatChanged)
    {
        QStringList ka, kb;
        QList<int> ia, ib;
        for (int i = 0; i < a.size(); ++i) if (a.at(i).kind != Atom::Mark) { ka.append(a.at(i).key); ia.append(i); }
        for (int j = 0; j < b.size(); ++j) if (b.at(j).kind != Atom::Mark) { kb.append(b.at(j).key); ib.append(j); }
        Pairs same;
        for (const auto &p : lcsPairs(ka, kb)) same.append({ia.at(p.first), ib.at(p.second)});
        // a lone space between two changes is part of the change
        for (int k = int(same.size()) - 1; k >= 0; --k) {
            const Atom &x = a.at(same.at(k).first);
            if (x.kind != Atom::Text || !x.text.trimmed().isEmpty()) continue;
            const auto prev = k > 0 ? same.at(k - 1) : QPair<int, int>(-1, -1);
            const auto next = k + 1 < same.size() ? same.at(k + 1) : QPair<int, int>(int(a.size()), int(b.size()));
            const bool left = same.at(k).first - prev.first > 1 && same.at(k).second - prev.second > 1;
            const bool right = next.first - same.at(k).first > 1 && next.second - same.at(k).second > 1;
            if (left && right) same.removeAt(k);
        }
        same.append({int(a.size()), int(b.size())});
        int i = 0, j = 0;
        for (const auto &p : std::as_const(same)) {
            // containers of the same kind inside one gap are compared from within
            for (; i < p.first || j < p.second;) {
                int ci = i, cj = j;
                bool found = false;
                for (; ci < p.first && !found; ++ci) {
                    if (a.at(ci).kind != Atom::Container) continue;
                    for (cj = j; cj < p.second; ++cj) if (b.at(cj).kind == Atom::Container && b.at(cj).shell == a.at(ci).shell) { found = true; break; }
                    if (found) break;
                }
                const int ei = found ? ci : p.first, ej = found ? cj : p.second;
                for (; i < ei; ++i) { textChanged |= a.at(i).kind != Atom::Mark; emitAtom(s, a.at(i), a.at(i).kind == Atom::Mark ? Keep : Del); }
                for (; j < ej; ++j) { textChanged |= b.at(j).kind != Atom::Mark; emitAtom(s, b.at(j), Ins); }
                if (found) {
                    closeWrap(s);
                    Sink in;
                    in.parent = shell(a.at(i), false, s.parent);
                    merge(in, a.at(i).children, b.at(j).children, textChanged, formatChanged);
                    ++i;
                    ++j;
                }
            }
            if (p.first >= a.size()) break;
            const Atom &x = a.at(i), &y = b.at(j);
            if (x.inRun && (x.kind == Atom::Text || x.kind == Atom::Node) && x.format != y.format) {
                formatChanged = true;
                emitAtom(s, x, Keep, &y.rpr, y.format);
            } else {
                emitAtom(s, x, Keep);
            }
            ++i;
            ++j;
        }
    }
    void rewrite(QDomElement p, const QList<Atom> &a, const QList<Atom> &b, bool &textChanged, bool &formatChanged)
    {
        QDomElement tmp = make(QStringLiteral("p"));
        Sink s;
        s.parent = tmp;
        merge(s, a, b, textChanged, formatChanged);
        const QDomElement ppr = childByLocal(p, QStringLiteral("pPr"));
        for (QDomNode ch = p.firstChild(); !ch.isNull();) { const QDomNode next = ch.nextSibling(); if (ch != ppr) p.removeChild(ch); ch = next; }
        while (tmp.hasChildNodes()) p.appendChild(tmp.firstChild());
    }
    QDomElement pprOf(QDomElement p)
    {
        QDomElement e = childByLocal(p, QStringLiteral("pPr"));
        if (e.isNull()) { e = p.ownerDocument().createElement(tagPrefix(p) + QStringLiteral("pPr")); p.insertBefore(e, p.firstChild()); }
        return e;
    }
    void markParagraph(QDomElement p, Op op)
    {
        QDomElement ppr = pprOf(p);
        QDomElement rpr = childByLocal(ppr, QStringLiteral("rPr"));
        if (rpr.isNull()) { rpr = p.ownerDocument().createElement(tagPrefix(p) + QStringLiteral("rPr")); insertInSchemaOrder(ppr, rpr, false); }
        rpr.insertBefore(revision(op == Del ? QStringLiteral("del") : QStringLiteral("ins")), rpr.firstChild());
    }
    static QDomElement layoutOnly(const QDomElement &ppr)
    {
        QDomElement c = ppr.cloneNode(true).toElement();
        for (const QString &t : {QStringLiteral("rPr"), QStringLiteral("sectPr"), QStringLiteral("pPrChange")}) { const QDomElement x = childByLocal(c, t); if (!x.isNull()) c.removeChild(x); }
        return c;
    }
    QString layoutPrint(const QDomElement &p, const Side &s, const QString &part) const
    {
        const QDomElement ppr = childByLocal(p, QStringLiteral("pPr"));
        return ppr.isNull() ? QString() : s.print(layoutOnly(ppr), part);
    }
    /// Gives the paragraph the layout of wanted and stores the layout it had before.
    void changeLayout(QDomElement p, const QDomElement &wantedPpr, bool wantedIsNew, const QDomElement &previousPpr, bool previousIsNew)
    {
        QDomElement ppr = pprOf(p);
        QDomElement rpr = childByLocal(ppr, QStringLiteral("rPr")).cloneNode(true).toElement();
        const QDomElement sect = childByLocal(ppr, QStringLiteral("sectPr")).cloneNode(true).toElement();
        QDomElement old = previousPpr.isNull() ? make(QStringLiteral("pPr")) : previousIsNew ? take(layoutOnly(previousPpr)) : layoutOnly(previousPpr);
        QDomElement fresh = wantedPpr.isNull() ? make(QStringLiteral("pPr")) : wantedIsNew ? take(layoutOnly(wantedPpr)) : layoutOnly(wantedPpr);
        if (!rpr.isNull()) fresh.appendChild(rpr);
        if (!sect.isNull()) fresh.appendChild(sect);
        QDomElement ch = revision(QStringLiteral("pPrChange"));
        ch.appendChild(old);
        fresh.appendChild(ch);
        p.replaceChild(fresh, ppr);
    }

    // ---------- blocks ----------
    struct Block {
        QDomElement el;
        QString kind, path, key, text;
        int index = 0;
        QSet<QString> words;
    };
    QList<Block> blocks(const QDomElement &box, const Side &s, const QString &part, const QString &base) const
    {
        QList<Block> out;
        QHash<QString, int> count;
        for (QDomElement ch = box.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            Block b;
            b.kind = mpLocalTag(ch);
            if (b.kind == QLatin1String("sectPr") || b.kind == QLatin1String("tcPr") || isRangeMark(b.kind)) continue;
            b.el = ch;
            b.index = int(out.size());
            b.path = QStringLiteral("%1/%2[%3]").arg(base, b.kind).arg(count[b.kind]++);
            b.text = plainText(ch);
            b.key = b.kind + QLatin1Char('|') + (b.kind == QLatin1String("p") ? paragraphKey(ch, s, part) : s.print(ch, part));
            for (const QString &w : textTokens(b.text)) if (!w.trimmed().isEmpty()) b.words.insert(w);
            out.append(b);
        }
        return out;
    }
    QString paragraphKey(const QDomElement &p, const Side &s, const QString &part) const
    {
        QString k = layoutPrint(p, s, part);
        for (const Atom &a : atoms(p, s, part)) if (a.kind != Atom::Mark) k += QChar(3) + a.key + a.format;
        return k;
    }
    static double likeness(const Block &a, const Block &b)
    {
        if (a.kind != b.kind) return -1;
        if (a.words.isEmpty() || b.words.isEmpty()) return a.text == b.text ? 0.5 : 0;
        const QSet<QString> &few = a.words.size() < b.words.size() ? a.words : b.words, &many = a.words.size() < b.words.size() ? b.words : a.words;
        int c = 0;
        for (const QString &w : few) c += many.contains(w);
        return 2.0 * c / (a.words.size() + b.words.size());
    }
    /// Pairs similar blocks of a gap in order, maximising the total likeness.
    template<typename F> static Pairs alike(int a0, int a1, int b0, int b1, F score)
    {
        const int n = a1 - a0, m = b1 - b0;
        Pairs out;
        if (n <= 0 || m <= 0) return out;
        if (qint64(n) * m > 1000000) { for (int k = 0; k < qMin(n, m); ++k) if (score(a0 + k, b0 + k) > 0.3) out.append({a0 + k, b0 + k}); return out; }
        QVector<double> dp((n + 1) * (m + 1), 0.0), v(n * m, 0.0);
        const auto at = [m](int i, int j) { return i * (m + 1) + j; };
        for (int i = n - 1; i >= 0; --i)
            for (int j = m - 1; j >= 0; --j) {
                const double q = score(a0 + i, b0 + j);
                v[i * m + j] = q > 0.3 ? q : -1;
                dp[at(i, j)] = qMax(qMax(dp.at(at(i + 1, j)), dp.at(at(i, j + 1))), v.at(i * m + j) > 0 ? v.at(i * m + j) + dp.at(at(i + 1, j + 1)) : 0.0);
            }
        for (int i = 0, j = 0; i < n && j < m;) {
            if (v.at(i * m + j) > 0 && dp.at(at(i, j)) <= v.at(i * m + j) + dp.at(at(i + 1, j + 1)) + 1e-12) out.append({a0 + i++, b0 + j++});
            else if (dp.at(at(i + 1, j)) >= dp.at(at(i, j + 1))) ++i;
            else ++j;
        }
        return out;
    }
    void pairNotes(const QDomElement &a, const QDomElement &b)
    {
        for (const QString &k : {QStringLiteral("footnote"), QStringLiteral("endnote")}) {
            QList<QDomElement> x, y;
            collectByLocal(a, k + QStringLiteral("Reference"), x);
            collectByLocal(b, k + QStringLiteral("Reference"), y);
            // unchanged notes pair by text; the changed ones pair in order
            QList<QString> cx, cy;
            for (const QDomElement &e : x) { const QString id = mpAttrLocal(e, QStringLiteral("id")); if (o.noteKey(k, id) == QLatin1String("changed")) cx.append(k + QLatin1Char(':') + id); }
            for (const QDomElement &e : y) { const QString id = mpAttrLocal(e, QStringLiteral("id")); if (n.noteKey(k, id) == QLatin1String("changed") && !noteMap.contains(k + QLatin1Char(':') + id)) cy.append(k + QLatin1Char(':') + id); }
            for (int i = 0; i < qMin(cx.size(), cy.size()); ++i) if (!pairedNotes.contains(cx.at(i))) { pairedNotes.insert(cx.at(i)); notePairs.append({cx.at(i), cy.at(i)}); }
        }
    }
    void deleteBlock(QDomElement e) { wholeBlock(e, Del); }
    /// Marks everything inside the block, which already is in the old document tree or is a fresh copy, as deleted or inserted.
    void wholeBlock(QDomElement e, Op op)
    {
        const QString t = mpLocalTag(e);
        if (t == QLatin1String("p")) {
            // the copy of an inserted paragraph is already remapped, so it is read as old content
            const QList<Atom> list = atoms(e, o, oPart);
            QDomElement tmp = make(QStringLiteral("p"));
            Sink s;
            s.parent = tmp;
            for (const Atom &a : list) emitLocal(s, a, op);
            const QDomElement ppr = childByLocal(e, QStringLiteral("pPr"));
            for (QDomNode ch = e.firstChild(); !ch.isNull();) { const QDomNode next = ch.nextSibling(); if (ch != ppr) e.removeChild(ch); ch = next; }
            while (tmp.hasChildNodes()) e.appendChild(tmp.firstChild());
            markParagraph(e, op);
        } else if (t == QLatin1String("tr")) {
            QDomElement pr = childByLocal(e, QStringLiteral("trPr"));
            if (pr.isNull()) {
                pr = make(QStringLiteral("trPr"));
                const QDomElement ex = childByLocal(e, QStringLiteral("tblPrEx"));
                if (ex.isNull()) e.insertBefore(pr, e.firstChild()); else e.insertAfter(pr, ex);
            }
            pr.appendChild(revision(op == Del ? QStringLiteral("del") : QStringLiteral("ins")));
            ++(op == Del ? deletions : insertions);
            inside(e, op);
        } else {
            inside(e, op);
        }
    }
    void inside(QDomElement e, Op op)
    {
        QList<QDomElement> list;
        for (QDomElement ch = e.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const QString t = mpLocalTag(ch);
            if (t == QLatin1String("p") || t == QLatin1String("tr") || t == QLatin1String("tbl") || t == QLatin1String("tc") || t == QLatin1String("sdt") || t == QLatin1String("sdtContent") || t == QLatin1String("customXml")) list.append(ch);
        }
        for (QDomElement &x : list) wholeBlock(x, op);
    }
    /// Emits content that already belongs to the old tree with an insertion or deletion mark.
    void emitLocal(Sink &s, const Atom &a, Op op)
    {
        if (op == Del) { emitAtom(s, a, a.kind == Atom::Mark ? Keep : Del); return; }
        if (a.kind == Atom::Mark) { emitAtom(s, a, Keep); return; }
        if (a.kind == Atom::Group) { for (const Atom &c : a.children) emitLocal(s, c, op); return; }
        if (a.kind == Atom::Container) {
            closeWrap(s);
            Sink in;
            in.parent = shell(a, false, s.parent);
            for (const Atom &c : a.children) emitLocal(in, c, op);
            return;
        }
        setOp(s, Ins);
        if (!a.inRun) { closeRun(s); host(s).appendChild(a.el.cloneNode(true)); return; }
        openRun(s, a.rpr, false, a.format);
        if (a.kind == Atom::Text) {
            if (s.text.isNull()) {
                s.text = make(QStringLiteral("t"));
                s.text.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                s.run.appendChild(s.text);
            }
            const QString allText = s.text.text() + a.text;
            while (s.text.hasChildNodes()) s.text.removeChild(s.text.firstChild());
            s.text.appendChild(doc().createTextNode(allText));
        } else {
            s.text = QDomElement();
            s.run.appendChild(a.el.cloneNode(true));
        }
    }

    void modifyParagraph(const Block &a, const Block &b)
    {
        pairNotes(a.el, b.el);
        bool textChanged = false, formatChanged = false;
        const QDomElement oldPpr = childByLocal(a.el, QStringLiteral("pPr")).cloneNode(true).toElement(), newPpr = childByLocal(b.el, QStringLiteral("pPr"));
        const QString la = layoutPrint(a.el, o, oPart), lb = layoutPrint(b.el, n, nPart);
        sections(a.el, b.el);
        if (a.key == b.key) return;
        rewrite(a.el, atoms(a.el, o, oPart), atoms(b.el, n, nPart), textChanged, formatChanged);
        if (la != lb) { formatChanged = true; changeLayout(a.el, newPpr, true, oldPpr, false); }
        if (textChanged) change(tcDepth > 0 ? QStringLiteral("table_cell_modified") : QStringLiteral("paragraph_modified"), a.path, b.path, a.index, b.index, a.text, b.text, cellNote);
        if (formatChanged) change(QStringLiteral("formatting_changed"), a.path, b.path, a.index, b.index, a.text, b.text, la != lb ? QStringLiteral("оформление абзаца") : QStringLiteral("оформление текста"));
    }
    int tcDepth = 0;
    QString cellNote;

    void sections(const QDomElement &a, const QDomElement &b)
    {
        const QDomElement x = childByLocal(childByLocal(a, QStringLiteral("pPr")), QStringLiteral("sectPr")), y = childByLocal(childByLocal(b, QStringLiteral("pPr")), QStringLiteral("sectPr"));
        if (x.isNull() && y.isNull()) return;
        if (sectionPrint(x, o, oPart) != sectionPrint(y, n, nPart)) notShown(QStringLiteral("section_changed"), QStringLiteral("Изменён раздел документа (формат листа, поля или разрыв раздела). Правками это не показано: проверьте параметры страницы."));
    }
    static QString sectionPrint(const QDomElement &e, const Side &s, const QString &part)
    {
        if (e.isNull()) return {};
        QDomElement c = e.cloneNode(true).toElement();
        for (const QString &t : {QStringLiteral("headerReference"), QStringLiteral("footerReference")})
            for (QDomElement x = childByLocal(c, t); !x.isNull(); x = childByLocal(c, t)) c.removeChild(x);
        return s.print(c, part);
    }

    static QList<QDomElement> cells(const QDomElement &tr)
    {
        QList<QDomElement> out;
        for (QDomElement ch = tr.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (mpLocalTag(ch) == QLatin1String("tc")) out.append(ch);
            else if (mpLocalTag(ch) == QLatin1String("sdt")) out += cells(childByLocal(ch, QStringLiteral("sdtContent")));
            else if (mpLocalTag(ch) == QLatin1String("customXml")) out += cells(ch);
        }
        return out;
    }
    static QList<QDomElement> rows(const QDomElement &tbl)
    {
        QList<QDomElement> out;
        for (QDomElement ch = tbl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (mpLocalTag(ch) == QLatin1String("tr")) out.append(ch);
            else if (mpLocalTag(ch) == QLatin1String("sdt")) out += rows(childByLocal(ch, QStringLiteral("sdtContent")));
            else if (mpLocalTag(ch) == QLatin1String("customXml")) out += rows(ch);
        }
        return out;
    }
    static QString shapeOf(const QDomElement &tr)
    {
        QStringList l;
        for (const QDomElement &tc : cells(tr)) {
            const QDomElement pr = childByLocal(tc, QStringLiteral("tcPr")), vm = childByLocal(pr, QStringLiteral("vMerge"));
            l.append(mpAttrLocal(childByLocal(pr, QStringLiteral("gridSpan")), QStringLiteral("val")) + QLatin1Char('/') + (vm.isNull() ? QString() : QStringLiteral("v") + mpAttrLocal(vm, QStringLiteral("val"))));
        }
        return l.join(QLatin1Char(';'));
    }
    void modifyTable(const Block &a, const Block &b)
    {
        pairNotes(a.el, b.el);
        if (a.key == b.key) return;
        const QList<QDomElement> ra = rows(a.el), rb = rows(b.el);
        QStringList ka, kb;
        QList<Block> ba, bb;
        const auto describe = [&](const QList<QDomElement> &l, const Side &s, const QString &part, QStringList &k, QList<Block> &out) {
            for (const QDomElement &tr : l) {
                Block x;
                x.kind = shapeOf(tr);
                x.text = plainText(tr);
                for (const QString &w : textTokens(x.text)) if (!w.trimmed().isEmpty() && w != QLatin1String("|")) x.words.insert(w);
                out.append(x);
                k.append(s.print(tr, part));
            }
        };
        describe(ra, o, oPart, ka, ba);
        describe(rb, n, nPart, kb, bb);
        Pairs same = lcsPairs(ka, kb), all;
        same.append({int(ra.size()), int(rb.size())});
        int i = 0, j = 0;
        for (const auto &p : std::as_const(same)) {
            Pairs gap = alike(i, p.first, j, p.second, [&](int x, int y) { return ba.at(x).kind == bb.at(y).kind ? likeness(ba.at(x), bb.at(y)) + (ra.size() == rb.size() && x == y ? 0.31 : 0.0) : -1.0; });
            all += gap;
            if (p.first < ra.size()) all.append(p);
            i = p.first + 1;
            j = p.second + 1;
        }
        all.append({int(ra.size()), int(rb.size())});
        i = j = 0;
        QDomElement last; // the previous row in the old tree
        for (const auto &p : std::as_const(all)) {
            for (; i < p.first; ++i) {
                change(QStringLiteral("table_row_deleted"), a.path + QStringLiteral("/tr[%1]").arg(i), QString(), a.index, b.index, ba.at(i).text, QString(), QStringLiteral("row=%1").arg(i));
                wholeBlock(ra.at(i), Del);
                last = ra.at(i);
            }
            for (; j < p.second; ++j) {
                change(QStringLiteral("table_row_inserted"), a.path, b.path + QStringLiteral("/tr[%1]").arg(j), a.index, b.index, QString(), bb.at(j).text, QStringLiteral("row=%1").arg(j));
                QDomElement tr = take(rb.at(j));
                if (!last.isNull()) last.parentNode().insertAfter(tr, last);
                else if (!ra.isEmpty()) ra.first().parentNode().insertBefore(tr, ra.first());
                else a.el.toElement().appendChild(tr);
                wholeBlock(tr, Ins);
                last = tr;
            }
            if (p.first >= ra.size()) break;
            last = ra.at(i);
            if (ka.at(i) != kb.at(j)) {
                const QList<QDomElement> ca = cells(ra.at(i)), cb = cells(rb.at(j));
                if (o.print(childByLocal(ra.at(i), QStringLiteral("trPr")), oPart) != n.print(childByLocal(rb.at(j), QStringLiteral("trPr")), nPart)) tableLook(a, b);
                for (int c = 0; c < ca.size(); ++c) {
                    if (o.print(childByLocal(ca.at(c), QStringLiteral("tcPr")), oPart) != n.print(childByLocal(cb.at(c), QStringLiteral("tcPr")), nPart)) tableLook(a, b);
                    const QString was = cellNote;
                    cellNote = QStringLiteral("row=%1,col=%2").arg(i).arg(c);
                    ++tcDepth;
                    container(ca.at(c), cb.at(c), a.path + QStringLiteral("/tr[%1]/tc[%2]").arg(i).arg(c), b.path + QStringLiteral("/tr[%1]/tc[%2]").arg(j).arg(c));
                    --tcDepth;
                    cellNote = was;
                }
            } else {
                pairNotes(ra.at(i), rb.at(j));
            }
            ++i;
            ++j;
        }
        for (const QString &t : {QStringLiteral("tblPr"), QStringLiteral("tblGrid")}) if (o.print(childByLocal(a.el, t), oPart) != n.print(childByLocal(b.el, t), nPart)) tableLook(a, b);
    }
    QSet<QString> tableLooks;
    void tableLook(const Block &a, const Block &b)
    {
        if (tableLooks.contains(oPart + a.path)) return;
        tableLooks.insert(oPart + a.path);
        change(QStringLiteral("formatting_changed"), a.path, b.path, a.index, b.index, QString(), QString(), QStringLiteral("оформление таблицы"));
        const QString w = QStringLiteral("Изменено оформление таблиц (ширина, границы, заливка). Правками это не показано, остаётся прежний вид.");
        if (!rep.warnings.contains(w)) rep.warnings.append(w);
    }
    void modify(const Block &a, const Block &b)
    {
        if (a.kind == QLatin1String("p")) modifyParagraph(a, b);
        else if (a.kind == QLatin1String("tbl")) modifyTable(a, b);
        else if (a.key != b.key && (a.kind == QLatin1String("sdt") || a.kind == QLatin1String("customXml"))) {
            const bool s = a.kind == QLatin1String("sdt");
            container(s ? childByLocal(a.el, QStringLiteral("sdtContent")) : a.el, s ? childByLocal(b.el, QStringLiteral("sdtContent")) : b.el, a.path, b.path);
        } else if (a.key != b.key) {
            notShown(QStringLiteral("unknown_block_changed"), QStringLiteral("Изменён блок «%1», который нельзя показать правками. Оставлен прежний.").arg(a.kind));
        } else {
            pairNotes(a.el, b.el);
        }
    }

    /// Compares the blocks of a body, cell, header, note or content control and writes the result into the old tree.
    void container(QDomElement oldBox, const QDomElement &newBox, const QString &oldPath, const QString &newPath)
    {
        const QList<Block> a = blocks(oldBox, o, oPart, oldPath), b = blocks(newBox, n, nPart, newPath);
        QStringList ka, kb;
        for (const Block &x : a) ka.append(x.key);
        for (const Block &x : b) kb.append(x.key);
        Pairs same = lcsPairs(ka, kb), all;
        const int na = int(a.size()), nb = int(b.size());
        same.append({na, nb});
        int i = 0, j = 0;
        for (const auto &p : std::as_const(same)) {
            all += alike(i, p.first, j, p.second, [&](int x, int y) {
                const double q = likeness(a.at(x), b.at(y));
                return q < 0 ? q : a.at(x).kind != QLatin1String("p") ? q + 0.5 : p.first - i == 1 && p.second - j == 1 ? q + 0.31 : q;
            });
            if (p.first < na) all.append(p);
            i = p.first + 1;
            j = p.second + 1;
        }
        // The mark of the last paragraph cannot be deleted or inserted. When only one side has a tail of paragraphs after the last
        // common one, the marks shift by one paragraph; otherwise both last paragraphs are compared with each other.
        int tailFrom = -1;
        Op tail = Keep;
        const auto paragraphs = [](const QList<Block> &l, int from) { for (int k = from; k < l.size(); ++k) if (l.at(k).kind != QLatin1String("p")) return false; return true; };
        if (na > 0 && nb > 0 && a.last().kind == QLatin1String("p") && b.last().kind == QLatin1String("p")) {
            const auto end = all.isEmpty() ? QPair<int, int>(-1, -1) : all.last();
            if (end.first != na - 1 || end.second != nb - 1) {
                if (end.second == nb - 1 && b.at(end.second).kind == QLatin1String("p") && paragraphs(a, end.first)) { tail = Del; tailFrom = end.first; }
                else if (end.first == na - 1 && a.at(end.first).kind == QLatin1String("p") && paragraphs(b, end.second)) { tail = Ins; tailFrom = end.first; }
                else {
                    while (!all.isEmpty() && (all.last().first == na - 1 || all.last().second == nb - 1)) all.removeLast();
                    all.append({na - 1, nb - 1});
                }
            }
        }
        // moved blocks are reported as such and written as a deletion with an insertion
        QHash<QString, QList<int>> gone;
        {
            QSet<int> pa, pb;
            for (const auto &p : std::as_const(all)) { pa.insert(p.first); pb.insert(p.second); }
            for (int x = 0; x < na; ++x) if (!pa.contains(x) && !a.at(x).text.trimmed().isEmpty()) gone[a.at(x).key].append(x);
            for (int y = 0; y < nb; ++y) {
                if (pb.contains(y) || gone.value(b.at(y).key).isEmpty()) continue;
                const int x = gone[b.at(y).key].takeFirst();
                change(QStringLiteral("block_moved"), a.at(x).path, b.at(y).path, x, y, a.at(x).text, b.at(y).text, a.at(x).kind == QLatin1String("tbl") ? QStringLiteral("table_moved") : QStringLiteral("paragraph_moved"));
                movedOld.insert(oPart + a.at(x).path);
                movedNew.insert(oPart + b.at(y).path);
            }
        }
        all.append({na, nb});
        i = j = 0;
        QDomElement last, tailKeep;
        QList<QDomElement> tailBlocks;
        const QDomElement first = a.isEmpty() ? QDomElement() : a.first().el;
        const QDomElement keepPpr = tail == Keep ? QDomElement() : childByLocal(a.at(tailFrom).el, QStringLiteral("pPr")).cloneNode(true).toElement();
        for (const auto &p : std::as_const(all)) {
            if (AiToolCancellation::isCancelled()) return;
            for (; i < p.first; ++i) {
                const Block &x = a.at(i);
                if (!movedOld.contains(oPart + x.path)) change(x.kind == QLatin1String("tbl") ? QStringLiteral("table_deleted") : QStringLiteral("paragraph_deleted"), x.path, QString(), i, -1, x.text, QString(), cellNote);
                if (!childByLocal(childByLocal(x.el, QStringLiteral("pPr")), QStringLiteral("sectPr")).isNull()) notShown(QStringLiteral("section_changed"), QStringLiteral("Удалён разрыв раздела. Правками это не показано: проверьте параметры страницы."));
                if (known(x.kind)) wholeBlock(x.el, Del);
                else notShown(QStringLiteral("unknown_block_changed"), QStringLiteral("Удалён блок «%1», который нельзя показать правками.").arg(x.kind));
                last = x.el;
                if (tail == Del && i > tailFrom) tailBlocks.append(x.el);
            }
            for (; j < p.second; ++j) {
                const Block &y = b.at(j);
                if (!movedNew.contains(oPart + y.path)) change(y.kind == QLatin1String("tbl") ? QStringLiteral("table_inserted") : QStringLiteral("paragraph_inserted"), QString(), y.path, -1, j, QString(), y.text, cellNote);
                if (!childByLocal(childByLocal(y.el, QStringLiteral("pPr")), QStringLiteral("sectPr")).isNull()) notShown(QStringLiteral("section_changed"), QStringLiteral("Добавлен разрыв раздела. Правками это не показано: проверьте параметры страницы."));
                if (!known(y.kind)) { notShown(QStringLiteral("unknown_block_changed"), QStringLiteral("Добавлен блок «%1», который нельзя показать правками.").arg(y.kind)); continue; }
                QDomElement c = take(y.el);
                place(oldBox, c, last, first);
                wholeBlock(c, Ins);
                last = c;
                if (tail == Ins && p.first == na && i == na) tailBlocks.append(c);
            }
            if (p.first >= na) break;
            modify(a.at(i), b.at(j));
            last = a.at(i).el;
            if (tail != Keep && i == tailFrom) tailKeep = last;
            ++i;
            ++j;
        }
        if (tail != Keep && !tailBlocks.isEmpty()) {
            // K D1 D2: the marks of K and D1 go, the mark of D2 becomes the mark of K (and the same for insertions)
            QDomElement end = tailBlocks.last();
            QDomElement rpr = childByLocal(pprOf(end), QStringLiteral("rPr"));
            QDomElement mark = childByLocal(rpr, tail == Del ? QStringLiteral("del") : QStringLiteral("ins"));
            revisions.removeAll(mpAttrLocal(mark, QStringLiteral("id")));
            rpr.removeChild(mark);
            if (!rpr.hasChildNodes()) rpr.parentNode().removeChild(rpr);
            markParagraph(tailKeep, tail);
            const QDomElement endPpr = childByLocal(end, QStringLiteral("pPr")).cloneNode(true).toElement(), keptPpr = childByLocal(tailKeep, QStringLiteral("pPr"));
            if (tail == Del) {
                // rejected: the old last paragraph; accepted: K, whose layout is already the new one
                if (o.print(layoutOnly(endPpr), oPart) != o.print(layoutOnly(keptPpr), oPart)) changeLayout(end, keptPpr, false, endPpr, false);
            } else if (o.print(layoutOnly(endPpr), oPart) != (keepPpr.isNull() ? QString() : o.print(layoutOnly(keepPpr), oPart))) {
                changeLayout(end, endPpr, false, keepPpr, false);
            }
        }
    }
    QSet<QString> movedOld, movedNew;
    static bool known(const QString &t) { return t == QLatin1String("p") || t == QLatin1String("tbl") || t == QLatin1String("sdt") || t == QLatin1String("customXml"); }
    static void place(QDomElement box, const QDomElement &c, const QDomElement &last, const QDomElement &first)
    {
        if (!last.isNull()) { last.parentNode().insertAfter(c, last); return; }
        if (!first.isNull()) { first.parentNode().insertBefore(c, first); return; }
        const QDomElement sect = childByLocal(box, QStringLiteral("sectPr")), pr = childByLocal(box, QStringLiteral("tcPr"));
        if (!sect.isNull()) box.insertBefore(c, sect);
        else if (!pr.isNull()) box.insertAfter(c, pr);
        else box.appendChild(c);
    }

    // ---------- the whole document ----------
    static QList<QDomElement> sectionList(const QDomElement &body) { QList<QDomElement> l; collectByLocal(body, QStringLiteral("sectPr"), l); return l; }
    void run()
    {
        const auto body = [](Side &s) { return childByLocal(s.parts[s.mainPart].documentElement(), QStringLiteral("body")); };
        const QDomElement ob = body(o), nb = body(n);
        // headers are paired by section and purpose before the text is changed
        QList<QPair<QString, QString>> headerPairs;
        const QList<QDomElement> so = sectionList(ob), sn = sectionList(nb);
        bool headersDiffer = false;
        const auto refs = [](const QDomElement &sect, const Side &s) {
            QHash<QString, QString> m;
            for (QDomElement ch = sect.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                const QString t = mpLocalTag(ch);
                if (t != QLatin1String("headerReference") && t != QLatin1String("footerReference")) continue;
                QString type = mpAttrLocal(ch, QStringLiteral("type"));
                if (type.isEmpty()) type = QStringLiteral("default");
                m.insert(t + QLatin1Char('/') + type, s.rels.value(s.mainPart).value(mpAttrLocal(ch, QStringLiteral("id"))).resolvedPartPath);
            }
            return m;
        };
        QHash<QString, QString> used;
        for (int k = 0; k < qMax(so.size(), sn.size()); ++k) {
            const auto x = k < so.size() ? refs(so.at(k), o) : QHash<QString, QString>(), y = k < sn.size() ? refs(sn.at(k), n) : QHash<QString, QString>();
            QStringList keys = x.keys() + y.keys();
            keys.removeDuplicates();
            keys.sort();
            for (const QString &key : keys) {
                if (!x.contains(key) || !y.contains(key)) { headersDiffer = true; continue; }
                if (!used.contains(x.value(key))) { used.insert(x.value(key), y.value(key)); headerPairs.append({x.value(key), y.value(key)}); }
                else if (used.value(x.value(key)) != y.value(key) && n.pkg.partBytes(used.value(x.value(key))) != n.pkg.partBytes(y.value(key))) headersDiffer = true;
            }
        }
        oPart = o.mainPart;
        nPart = n.mainPart;
        const QDomElement lastO = childByLocal(ob, QStringLiteral("sectPr")), lastN = childByLocal(nb, QStringLiteral("sectPr"));
        if (sectionPrint(lastO, o, oPart) != sectionPrint(lastN, n, nPart)) notShown(QStringLiteral("section_changed"), QStringLiteral("Изменён раздел документа (формат листа, поля или разрыв раздела). Правками это не показано: проверьте параметры страницы."));
        container(ob, nb, QStringLiteral("body"), QStringLiteral("body"));
        dirty.insert(oPart);
        if (headersDiffer) notShown(QStringLiteral("headers_differ"), QStringLiteral("Колонтитулы добавлены, удалены или назначены другим разделам. Правками это не показано: проверьте колонтитулы."));
        for (const auto &p : std::as_const(headerPairs)) {
            QString err;
            if (!o.dom(p.first, &err) || !n.dom(p.second, &err)) { notShown(QStringLiteral("part_unreadable"), QStringLiteral("Колонтитул %1 не прочитан: %2").arg(p.first, err), p.first); continue; }
            oPart = p.first;
            nPart = p.second;
            const int before = int(revisions.size());
            container(o.parts[oPart].documentElement(), n.parts[nPart].documentElement(), oPart, nPart);
            if (revisions.size() != before) dirty.insert(oPart);
        }
        for (int k = 0; k < notePairs.size(); ++k) { // the list may grow while notes are compared
            const auto p = notePairs.at(k);
            const QString kind = p.first.section(QLatin1Char(':'), 0, 0) + QLatin1Char('s');
            oPart = partByRelType(o.pkg, o.audit, kind);
            nPart = partByRelType(n.pkg, n.audit, kind);
            container(o.notes.value(p.first), n.notes.value(p.second), oPart + QLatin1Char('/') + p.first, nPart + QLatin1Char('/') + p.second);
            dirty.insert(oPart);
        }
        compareShared();
    }
    void compareShared()
    {
        oPart = partByRelType(o.pkg, o.audit, QStringLiteral("styles"));
        QStringList changed;
        for (auto it = o.styles.cbegin(); it != o.styles.cend(); ++it)
            if (n.styles.contains(it.key()) && o.print(it.value(), oPart) != n.print(n.styles.value(it.key()), QString())) changed.append(mpAttrLocal(childByLocal(it.value(), QStringLiteral("name")), QStringLiteral("val")));
        const auto defaults = [](Side &s) { QString t; s.each(QStringLiteral("styles"), QStringLiteral("docDefaults"), [&](const QDomElement &e) { t += s.print(e, QString()); }); return t; };
        if (defaults(o) != defaults(n)) changed.append(QStringLiteral("оформление по умолчанию"));
        if (!changed.isEmpty()) {
            changed.sort();
            change(QStringLiteral("formatting_changed"), QString(), QString(), -1, -1, QString(), QString(), QStringLiteral("стили: ") + changed.join(QStringLiteral(", ")));
            rep.warnings.append(QStringLiteral("Изменены стили: %1. Правками это не показано, в файле остаются прежние стили.").arg(changed.mid(0, 12).join(QStringLiteral(", "))));
        }
        const auto remarks = [](Side &s) { QString t; const QString part = partByRelType(s.pkg, s.audit, QStringLiteral("comments")); s.each(QStringLiteral("comments"), QStringLiteral("comment"), [&](const QDomElement &e) { t += s.content(e, part); }); return t; };
        if (remarks(o) != remarks(n)) rep.warnings.append(QStringLiteral("Примечания в документах разные. В файл с правками входят только примечания старого документа."));
        oPart = o.mainPart;
    }
};

/// Tracked changes left in a source make "old" and "new" ambiguous.
bool hasOpenRevisions(Side &s)
{
    QStringList parts{s.mainPart};
    for (const AiOoxmlRelationship &r : s.rels.value(s.mainPart)) {
        if (r.type.endsWith(QLatin1String("/header")) || r.type.endsWith(QLatin1String("/footer")) || r.type.endsWith(QLatin1String("/footnotes")) || r.type.endsWith(QLatin1String("/endnotes"))) parts.append(r.resolvedPartPath);
    }
    for (const QString &p : std::as_const(parts)) {
        QDomDocument *d = s.dom(p);
        if (!d) continue;
        std::function<bool(const QDomElement &)> find = [&](const QDomElement &e) {
            for (QDomElement ch = e.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) if (isRevisionTag(mpLocalTag(ch)) || find(ch)) return true;
            return false;
        };
        if (find(d->documentElement())) return true;
    }
    return false;
}

bool prepare(const QString &oldPath, const QString &newPath, Side &o, Side &n, AiWordDiffReport &rep)
{
    QString err;
    if (!o.load(oldPath, &err) || !n.load(newPath, &err)) {
        rep.error = err;
        return false;
    }
    rep.oldRevisionSha256 = QString::fromLatin1(o.pkg.packageSha256().toHex());
    rep.newRevisionSha256 = QString::fromLatin1(n.pkg.packageSha256().toHex());
    o.other = &n;
    n.other = &o;
    if (hasOpenRevisions(o) || hasOpenRevisions(n)) {
        AiWordDiffItem item;
        item.kind = QStringLiteral("incomparable");
        item.partPath = o.mainPart;
        item.incomparable = true;
        item.incomparableReason = QStringLiteral("source_has_unresolved_tracked_changes");
        item.detail = QStringLiteral("В исходных документах есть непринятые правки. Примите или отклоните их и повторите сравнение.");
        rep.incomparableItems.append(item);
        rep.redlineSupported = false;
    }
    return true;
}

/// w:trackRevisions has a fixed place in w:settings; anywhere else Word may report a damaged file.
} // namespace

QJsonObject AiWordDiffItem::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("kind"), kind},
        {QStringLiteral("part_path"), partPath},
        {QStringLiteral("old_block_path"), oldBlockPath},
        {QStringLiteral("new_block_path"), newBlockPath},
        {QStringLiteral("old_index"), oldIndex},
        {QStringLiteral("new_index"), newIndex},
        {QStringLiteral("old_text"), oldText},
        {QStringLiteral("new_text"), newText},
        {QStringLiteral("incomparable"), incomparable}
    };
    if (!detail.isEmpty()) obj.insert(QStringLiteral("detail"), detail);
    if (!incomparableReason.isEmpty()) obj.insert(QStringLiteral("incomparable_reason"), incomparableReason);
    return obj;
}

QJsonObject AiWordDiffReport::toJson() const
{
    QJsonArray chArr, incArr;
    for (const AiWordDiffItem &c : changes) chArr.append(c.toJson());
    for (const AiWordDiffItem &ic : incomparableItems) incArr.append(ic.toJson());
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("identical"), identical},
        {QStringLiteral("redline_supported"), redlineSupported},
        {QStringLiteral("old_revision_sha256"), oldRevisionSha256},
        {QStringLiteral("new_revision_sha256"), newRevisionSha256},
        {QStringLiteral("changes"), chArr},
        {QStringLiteral("incomparable_items"), incArr},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)}
    };
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

QJsonObject AiWordRedlineResult::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("diff_report"), diffReport.toJson()},
        {QStringLiteral("created_revision_ids"), QJsonArray::fromStringList(createdRevisionIds)},
        {QStringLiteral("total_insertions"), totalInsertions},
        {QStringLiteral("total_deletions"), totalDeletions},
        {QStringLiteral("commit_report"), commitReport.toJson()}
    };
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

bool AiWordDiffRedlineEngine::compareDocuments(const QString &oldDocxPath,
                                               const QString &newDocxPath,
                                               AiWordDiffReport &reportOut,
                                               QString *errOut)
{
    reportOut = AiWordDiffReport{};
    const auto fail = [&](const QString &e) {
        reportOut.error = e;
        if (errOut) *errOut = e;
        return false;
    };
    if (AiToolCancellation::isCancelled()) return fail(QStringLiteral("Сравнение документов отменено пользователем."));
    Side o, n;
    if (!prepare(oldDocxPath, newDocxPath, o, n, reportOut)) return fail(reportOut.error);
    if (reportOut.redlineSupported) {
        Builder b(o, n, reportOut); // works on a copy in memory, nothing is written
        b.run();
        if (AiToolCancellation::isCancelled()) return fail(QStringLiteral("Сравнение документов отменено пользователем."));
    }
    reportOut.identical = reportOut.changes.isEmpty() && reportOut.incomparableItems.isEmpty();
    reportOut.ok = true;
    return true;
}

bool AiWordDiffRedlineEngine::generateRedlineDocx(const AiWordRedlineRequest &req,
                                                    AiWordRedlineResult &resOut)
{
    resOut = AiWordRedlineResult{};
    resOut.outputPath = req.outputRedlinePath;
    const auto fail = [&](const QString &e) {
        resOut.error = e;
        return false;
    };
    if (AiToolCancellation::isCancelled()) return fail(QStringLiteral("Генерация redline отменена пользователем."));

    Side o, n;
    AiWordDiffReport &rep = resOut.diffReport;
    if (!prepare(req.oldDocxPath, req.newDocxPath, o, n, rep)) return fail(rep.error);
    if (o.audit.hasDigitalSignatures && !req.allowDropSignatures) {
        return fail(QStringLiteral("Исходный документ содержит цифровую подпись; redline запрещён без allowDropSignatures."));
    }
    rep.ok = true;
    if (!rep.redlineSupported) return fail(rep.incomparableItems.first().detail);

    Builder b(o, n, rep);
    b.author = req.author.trimmed().isEmpty() ? QStringLiteral("AiCore") : req.author.trimmed();
    b.date = req.dateIso.trimmed().isEmpty() ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate) : req.dateIso.trimmed();
    b.run();
    rep.identical = rep.changes.isEmpty() && rep.incomparableItems.isEmpty();
    resOut.createdRevisionIds = b.revisions;
    resOut.totalInsertions = b.insertions;
    resOut.totalDeletions = b.deletions;
    if (AiToolCancellation::isCancelled()) return fail(QStringLiteral("Генерация redline отменена пользователем перед записью."));

    // settings.xml: tracking stays on for the reviewer
    QString settings = partByRelType(o.pkg, o.audit, QStringLiteral("settings"));
    QHash<QString, QByteArray> modified = b.newParts;
    {
        QDomDocument d;
        if (settings.isEmpty()) {
            settings = o.mainPart.left(o.mainPart.lastIndexOf(QLatin1Char('/')) + 1) + QStringLiteral("settings.xml");
            parseMpDomStrict(QByteArray("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?><w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>"), d, nullptr);
            b.addType(settings, QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml"));
            b.addRel(o.mainPart, QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings"), Builder::relative(o.mainPart, settings), false);
        } else {
            parseMpDomStrict(o.pkg.partBytes(settings), d, nullptr);
        }
        if (!d.documentElement().isNull() && childByLocal(d.documentElement(), QStringLiteral("trackRevisions")).isNull()) {
            addTrackRevisions(d);
            modified.insert(settings, serializeMpDomUtf8(d));
        }
    }
    for (const QString &p : std::as_const(b.dirty)) if (o.parts.contains(p)) modified.insert(p, serializeMpDomUtf8(o.parts[p]));
    for (auto it = b.relDoms.begin(); it != b.relDoms.end(); ++it) if (b.dirty.contains(relsPathFor(it.key()))) modified.insert(relsPathFor(it.key()), serializeMpDomUtf8(it.value()));
    if (b.typesDirty) modified.insert(QStringLiteral("[Content_Types].xml"), serializeMpDomUtf8(b.types));

    if (!o.pkg.commitDraftToFile(req.outputRedlinePath,
                                 modified,
                                 QSet<QString>(modified.keyBegin(), modified.keyEnd()),
                                 {},
                                 req.allowDropSignatures,
                                 req.overwriteDest,
                                 resOut.commitReport)) {
        return fail(resOut.commitReport.error.isEmpty() ? QStringLiteral("Не удалось записать redline DOCX.") : resOut.commitReport.error);
    }
    resOut.ok = true;
    return true;
}
