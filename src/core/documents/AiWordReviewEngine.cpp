#include "AiWordReviewEngine.h"
#include "AiOoxmlPackage.h"
#include "AiWordTextOps.h"

#include "AiToolCancellation.h"
#include "AiWordSchemaAndIds.h"

#include <QDateTime>
#include <QDomDocument>
#include <QJsonArray>
#include <QQueue>
#include <QSet>
#include <algorithm>
#include <functional>

namespace {

QString revLocalTag(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString t = el.tagName();
    const int c = t.indexOf(QLatin1Char(':'));
    return c >= 0 ? t.mid(c + 1) : t;
}

QString revAttrLocal(const QDomElement &el, const QString &localName)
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

QByteArray serializeDomUtf8(const QDomDocument &dom)
{
    QByteArray raw = dom.toByteArray(-1);
    if (!raw.trimmed().startsWith("<?xml")) {
        raw.prepend("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n");
    }
    return raw;
}

bool parseDomStrict(const QByteArray &xmlBytes, QDomDocument &domOut, QString *errOut)
{
    QString xmlErr; int xmlLine = 0; int xmlCol = 0;
    const bool ok = AiOoxmlPackage::setDomContentPreserveSpaces(domOut, xmlBytes, &xmlErr, &xmlLine, &xmlCol);
    if (!ok) {
        if (errOut) {
            *errOut = QStringLiteral("Ошибка разбора XML (%1:%2): %3")
                          .arg(xmlLine).arg(xmlCol).arg(xmlErr);
        }
        return false;
    }
    return !domOut.documentElement().isNull();
}

/// The main part first, then headers, footers and notes: every part the document refers to, whatever its file is called.
QStringList reviewContentParts(const AiOoxmlPackage &pkg)
{
    static const QStringList kinds{QStringLiteral("/header"), QStringLiteral("/footer"), QStringLiteral("/footnotes"), QStringLiteral("/endnotes")};
    const QString mainPart = pkg.mainDocumentPartPath();
    QStringList out;
    const AiOoxmlPackageAudit audit = pkg.audit();
    for (const AiOoxmlRelationship &r : audit.relationshipsBySource.value(mainPart)) {
        if (r.isExternal || !pkg.hasPart(r.resolvedPartPath) || out.contains(r.resolvedPartPath)) continue;
        for (const QString &k : kinds) if (r.type.endsWith(k)) out.append(r.resolvedPartPath);
    }
    for (const QString &p : pkg.partPaths()) { // parts with the usual names that nothing refers to
        const QString low = p.toLower();
        if (!low.endsWith(QLatin1String(".xml")) || out.contains(p) || p == mainPart) continue;
        if (low.startsWith(QLatin1String("word/header")) || low.startsWith(QLatin1String("word/footer")) || low == QLatin1String("word/footnotes.xml") || low == QLatin1String("word/endnotes.xml")) out.append(p);
    }
    std::sort(out.begin(), out.end());
    if (pkg.hasPart(mainPart)) out.prepend(mainPart);
    return out;
}

/// The part with the given role, or the place where a new one goes.
QString reviewAuxPart(const AiOoxmlPackage &pkg, const QString &role, const QString &fileName)
{
    const QString found = AiWordXml::partByRelType(pkg, pkg.audit(), role);
    if (!found.isEmpty()) return found;
    const QString mainPart = pkg.mainDocumentPartPath();
    return mainPart.left(mainPart.lastIndexOf(QLatin1Char('/')) + 1) + fileName;
}

QString collectRevisionTextDeep(const QDomElement &el)
{
    QString out;
    const QString lt = revLocalTag(el);
    if (lt == QLatin1String("t") || lt == QLatin1String("delText")) {
        return el.text();
    }
    if (lt == QLatin1String("tab")) return QStringLiteral("\t");
    if (lt == QLatin1String("br") || lt == QLatin1String("cr")) return QStringLiteral("\n");
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        out.append(collectRevisionTextDeep(ch));
    }
    return out;
}

/// Kind of a revision mark, or empty. A paragraph mark keeps its revision in pPr/rPr, a table row in trPr.
QString classifyRevisionElement(const QDomElement &el, bool &supportedOut)
{
    const QString lt = revLocalTag(el);
    supportedOut = true;
    if (lt == QLatin1String("ins") || lt == QLatin1String("del") || lt == QLatin1String("moveFrom") || lt == QLatin1String("moveTo")) {
        const QDomElement parent = el.parentNode().toElement();
        const QString parentLt = revLocalTag(parent);
        const QString cap = lt.left(1).toUpper() + lt.mid(1);
        if (parentLt == QLatin1String("rPr") && revLocalTag(parent.parentNode().toElement()) == QLatin1String("pPr")) return QStringLiteral("pPr") + cap;
        if (parentLt == QLatin1String("trPr")) return QStringLiteral("trPr") + cap;
        if (parentLt == QLatin1String("rPr") || parentLt == QLatin1String("pPr") || parentLt == QLatin1String("numPr") || parentLt == QLatin1String("ctrlPr")) {
            supportedOut = false;
            return parentLt + cap;
        }
        return lt;
    }
    static const QSet<QString> formatTags = {
        QStringLiteral("rPrChange"), QStringLiteral("pPrChange"), QStringLiteral("tblPrChange"), QStringLiteral("tblPrExChange"),
        QStringLiteral("trPrChange"), QStringLiteral("tcPrChange"), QStringLiteral("sectPrChange")
    };
    if (formatTags.contains(lt)) return lt;
    supportedOut = false;
    static const QSet<QString> kUnsupportedRevTags = {
        QStringLiteral("tblGridChange"), QStringLiteral("numberingChange"), QStringLiteral("cellIns"), QStringLiteral("cellDel"), QStringLiteral("cellMerge")
    };
    return kUnsupportedRevTags.contains(lt) ? lt : QString();
}

/// Text a revision is about: that of its paragraph, row or run when the mark itself holds none.
QString revisionSubject(const QDomElement &el, const QString &kind)
{
    const bool format = kind.endsWith(QLatin1String("Change"));
    if (!format && !kind.startsWith(QLatin1String("pPr")) && !kind.startsWith(QLatin1String("trPr"))) return collectRevisionTextDeep(el);
    static const QSet<QString> owners{QStringLiteral("p"), QStringLiteral("tr"), QStringLiteral("r"), QStringLiteral("tc"), QStringLiteral("tbl")};
    for (QDomNode n = el.parentNode(); !n.isNull(); n = n.parentNode()) if (owners.contains(revLocalTag(n.toElement()))) return collectRevisionTextDeep(n.toElement()).left(300);
    return {};
}

void scanRevisionsInElement(const QDomElement &el,
                            const QString &partPath,
                            bool inTable,
                            QList<AiWordRevisionItem> &outRevs)
{
    if (el.isNull()) return;
    const QString lt = revLocalTag(el);
    const bool nowInTable = inTable || (lt == QLatin1String("tbl"));

    bool supported = false;
    const QString kind = classifyRevisionElement(el, supported);
    if (!kind.isEmpty()) {
        AiWordRevisionItem item;
        item.id = revAttrLocal(el, QStringLiteral("id"));
        item.kind = kind;
        item.supported = supported;
        item.preservationPolicy = supported
                                      ? QStringLiteral("actionable")
                                      : QStringLiteral("preserved_unchanged");
        item.author = revAttrLocal(el, QStringLiteral("author"));
        item.date = revAttrLocal(el, QStringLiteral("date"));
        item.text = revisionSubject(el, kind);
        item.partPath = partPath;
        item.inTable = nowInTable;
        outRevs.append(item);
    }

    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        scanRevisionsInElement(ch, partPath, nowInTable, outRevs);
    }
}

void scanCommentAnchorsInElement(const QDomElement &el,
                                 const QString &partPath,
                                 QSet<QString> &activeIds,
                                 QHash<QString, QString> &anchorPartById,
                                 QHash<QString, QString> &anchorTextById)
{
    if (el.isNull()) return;
    const QString lt = revLocalTag(el);
    if (lt == QLatin1String("commentRangeStart")) {
        const QString cid = revAttrLocal(el, QStringLiteral("id"));
        if (!cid.isEmpty()) {
            activeIds.insert(cid);
            if (!anchorPartById.contains(cid)) {
                anchorPartById.insert(cid, partPath);
            }
        }
        return;
    }
    if (lt == QLatin1String("commentRangeEnd")) {
        const QString cid = revAttrLocal(el, QStringLiteral("id"));
        if (!cid.isEmpty()) activeIds.remove(cid);
        return;
    }
    if (lt == QLatin1String("commentReference")) {
        const QString cid = revAttrLocal(el, QStringLiteral("id"));
        if (!cid.isEmpty() && !anchorPartById.contains(cid)) {
            anchorPartById.insert(cid, partPath);
        }
        return;
    }
    if (lt == QLatin1String("t")) {
        const QString txt = el.text();
        if (!txt.isEmpty()) {
            for (const QString &cid : activeIds) {
                anchorTextById[cid].append(txt);
            }
        }
        return;
    }
    if (lt == QLatin1String("tab")) {
        for (const QString &cid : activeIds) {
            anchorTextById[cid].append(QLatin1Char('\t'));
        }
        return;
    }
    if (lt == QLatin1String("br") || lt == QLatin1String("cr")) {
        for (const QString &cid : activeIds) {
            anchorTextById[cid].append(QLatin1Char('\n'));
        }
        return;
    }

    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        scanCommentAnchorsInElement(ch, partPath, activeIds, anchorPartById, anchorTextById);
    }
}

struct CommentExEntry
{
    QString paraIdParent;
    bool done = false;
};

void setDomTextPreserve(QDomDocument &dom, QDomElement &tEl, const QString &text)
{
    tEl.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
    while (tEl.hasChildNodes()) {
        tEl.removeChild(tEl.firstChild());
    }
    if (!text.isEmpty()) {
        tEl.appendChild(dom.createTextNode(text));
    }
}

void renameDelDescendantTags(QDomDocument &dom, QDomElement &el)
{
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = revLocalTag(ch);
        if (lt == QLatin1String("delText")) {
            ch.setTagName(QStringLiteral("w:t"));
            const QString txt = ch.text();
            if (!txt.isEmpty() && (txt.front().isSpace() || txt.back().isSpace())) {
                ch.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
            }
        } else if (lt == QLatin1String("delInstrText")) {
            ch.setTagName(QStringLiteral("w:instrText"));
            setDomTextPreserve(dom, ch, ch.text());
        } else {
            renameDelDescendantTags(dom, ch);
        }
    }
}

void unwrapElementChildrenBeforeSelf(QDomElement &el)
{
    QDomNode parent = el.parentNode();
    if (parent.isNull()) return;
    while (el.hasChildNodes()) {
        QDomNode first = el.firstChild();
        el.removeChild(first);
        parent.insertBefore(first, el);
    }
    parent.removeChild(el);
}

void collectRevisionElementsById(const QDomElement &root,
                                 const QString &revId,
                                 QList<QDomElement> &supportedMatches,
                                 QList<QDomElement> &unsupportedMatches)
{
    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        bool supported = false;
        const QString kind = classifyRevisionElement(ch, supported);
        if (!kind.isEmpty() && revAttrLocal(ch, QStringLiteral("id")) == revId) {
            if (supported) supportedMatches.append(ch);
            else unsupportedMatches.append(ch);
        }
        collectRevisionElementsById(ch, revId, supportedMatches, unsupportedMatches);
    }
}

int countRemainingUnsupportedRevisions(const QDomElement &root)
{
    int count = 0;
    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        bool supported = false;
        const QString kind = classifyRevisionElement(ch, supported);
        if (!kind.isEmpty() && !supported) ++count;
        count += countRemainingUnsupportedRevisions(ch);
    }
    return count;
}

bool removeCommentMarkersRecursive(QDomElement &el, const QSet<QString> &idsToRemove)
{
    bool changed = false;
    QDomElement ch = el.firstChildElement();
    while (!ch.isNull()) {
        QDomElement next = ch.nextSiblingElement();
        const QString lt = revLocalTag(ch);
        if (lt == QLatin1String("commentRangeStart") || lt == QLatin1String("commentRangeEnd")) {
            const QString cid = revAttrLocal(ch, QStringLiteral("id"));
            if (idsToRemove.contains(cid)) {
                el.removeChild(ch);
                changed = true;
            }
        } else if (lt == QLatin1String("r")) {
            bool hasMatchingRef = false;
            bool hasOtherContent = false;
            QList<QDomElement> matchingRefs;
            for (QDomElement rc = ch.firstChildElement(); !rc.isNull(); rc = rc.nextSiblingElement()) {
                const QString rlt = revLocalTag(rc);
                if (rlt == QLatin1String("commentReference") &&
                    idsToRemove.contains(revAttrLocal(rc, QStringLiteral("id")))) {
                    hasMatchingRef = true;
                    matchingRefs.append(rc);
                } else if (rlt != QLatin1String("rPr")) {
                    hasOtherContent = true;
                }
            }
            if (hasMatchingRef) {
                if (!hasOtherContent) {
                    el.removeChild(ch);
                } else {
                    for (QDomElement &mr : matchingRefs) ch.removeChild(mr);
                }
                changed = true;
            } else {
                if (removeCommentMarkersRecursive(ch, idsToRemove)) changed = true;
            }
        } else {
            if (removeCommentMarkersRecursive(ch, idsToRemove)) changed = true;
        }
        ch = next;
    }
    return changed;
}

/// Paragraphs whose mark was removed but that had no paragraph to join: dropped at the end if nothing is left in them.
using LoosePars = QList<QDomElement>;

bool paragraphHasContent(const QDomElement &p)
{
    static const QSet<QString> marks{QStringLiteral("pPr"), QStringLiteral("proofErr"), QStringLiteral("bookmarkStart"), QStringLiteral("bookmarkEnd"),
                                     QStringLiteral("commentRangeStart"), QStringLiteral("commentRangeEnd")};
    for (QDomElement ch = p.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) if (!marks.contains(revLocalTag(ch))) return true;
    return false;
}

void dropIfEmpty(const QDomElement &props)
{
    if (!props.isNull() && !props.hasChildNodes() && props.attributes().isEmpty() && !props.parentNode().isNull()) props.parentNode().removeChild(props);
}

/// The paragraph loses its mark: its content becomes the start of the next paragraph, which keeps its own properties.
void joinWithNextParagraph(QDomElement p, LoosePars &loose)
{
    static const QSet<QString> between{QStringLiteral("proofErr"), QStringLiteral("bookmarkStart"), QStringLiteral("bookmarkEnd"), QStringLiteral("commentRangeStart"),
                                       QStringLiteral("commentRangeEnd"), QStringLiteral("permStart"), QStringLiteral("permEnd"), QStringLiteral("moveFromRangeStart"),
                                       QStringLiteral("moveFromRangeEnd"), QStringLiteral("moveToRangeStart"), QStringLiteral("moveToRangeEnd")};
    QDomElement next = p.nextSiblingElement();
    while (!next.isNull() && between.contains(revLocalTag(next))) next = next.nextSiblingElement();
    if (revLocalTag(next) != QLatin1String("p")) { loose.append(p); return; }
    const QDomElement nextProps = AiWordXml::childByLocal(next, QStringLiteral("pPr"));
    const QDomNode at = nextProps.isNull() ? next.firstChild() : nextProps.nextSibling();
    auto put = [&](const QDomNode &n) { if (at.isNull()) next.appendChild(n); else next.insertBefore(n, at); };
    for (QDomNode c = p.firstChild(); !c.isNull();) { const QDomNode n = c.nextSibling(); if (revLocalTag(c.toElement()) != QLatin1String("pPr")) put(c); c = n; }
    for (QDomNode c = p.nextSibling(); !c.isNull() && c != next;) { const QDomNode n = c.nextSibling(); put(c); c = n; }
    for (QDomElement &l : loose) if (l == p) l = next;
    p.parentNode().removeChild(p);
}

void dropLooseParagraphs(const LoosePars &loose)
{
    for (const QDomElement &p : loose) {
        const QDomNode box = p.parentNode();
        if (box.isNull() || paragraphHasContent(p)) continue;
        const QDomElement props = AiWordXml::childByLocal(p, QStringLiteral("pPr"));
        if (!AiWordXml::childByLocal(props, QStringLiteral("sectPr")).isNull()) continue;
        QDomElement prev = p.previousSiblingElement(), next = p.nextSiblingElement();
        const QString nextTag = revLocalTag(next);
        const bool last = next.isNull() || nextTag == QLatin1String("sectPr");
        // a cell, a header and a note must end with a paragraph
        if (last && revLocalTag(prev) != QLatin1String("p") && (revLocalTag(box.toElement()) != QLatin1String("body") || prev.isNull())) continue;
        const QDomNode before = p;
        for (QDomNode c = p.firstChild(); !c.isNull();) { const QDomNode n = c.nextSibling(); if (revLocalTag(c.toElement()) != QLatin1String("pPr")) const_cast<QDomNode &>(box).insertBefore(c, before); c = n; }
        const_cast<QDomNode &>(box).removeChild(p);
    }
}

/// Old properties come back; what the change record does not cover stays.
void restoreOldProperties(QDomElement change)
{
    static const QSet<QString> front{QStringLiteral("ins"), QStringLiteral("del"), QStringLiteral("moveFrom"), QStringLiteral("moveTo"), QStringLiteral("headerReference"), QStringLiteral("footerReference")};
    QDomElement props = change.parentNode().toElement();
    const QString kind = revLocalTag(props);
    const QDomElement old = change.firstChildElement();
    props.removeChild(change);
    auto stays = [&](const QString &t) {
        if (kind == QLatin1String("pPr")) return t == QLatin1String("rPr") || t == QLatin1String("sectPr");
        return front.contains(t) || t == QLatin1String("cellIns") || t == QLatin1String("cellDel") || t == QLatin1String("cellMerge");
    };
    for (QDomElement ch = props.firstChildElement(); !ch.isNull();) { const QDomElement n = ch.nextSiblingElement(); if (!stays(revLocalTag(ch))) props.removeChild(ch); ch = n; }
    const bool atStart = kind == QLatin1String("pPr") || kind == QLatin1String("trPr") || kind == QLatin1String("tcPr");
    const QDomNode anchor = atStart ? props.firstChild() : QDomNode();
    for (QDomElement ch = old.firstChildElement(); !ch.isNull();) {
        const QDomElement n = ch.nextSiblingElement();
        if (!stays(revLocalTag(ch))) { if (anchor.isNull()) props.appendChild(ch); else props.insertBefore(ch, anchor); }
        ch = n;
    }
    if (kind != QLatin1String("sectPr") && kind != QLatin1String("tblPr")) dropIfEmpty(props);
}

void resolveRevision(QDomDocument &dom, QDomElement rev, bool accept, LoosePars &loose)
{
    bool supported = false;
    const QString kind = classifyRevisionElement(rev, supported);
    if (kind.endsWith(QLatin1String("Change"))) {
        if (!accept) { restoreOldProperties(rev); return; }
        QDomElement props = rev.parentNode().toElement();
        props.removeChild(rev);
        dropIfEmpty(props);
        return;
    }
    const QString lt = revLocalTag(rev);
    const bool stays = (lt == QLatin1String("ins") || lt == QLatin1String("moveTo")) == accept;
    if (kind.startsWith(QLatin1String("pPr"))) {
        QDomElement rPr = rev.parentNode().toElement();
        QDomElement pPr = rPr.parentNode().toElement();
        const QDomElement p = pPr.parentNode().toElement();
        rPr.removeChild(rev);
        dropIfEmpty(rPr);
        dropIfEmpty(pPr);
        if (!stays) joinWithNextParagraph(p, loose);
        return;
    }
    if (kind.startsWith(QLatin1String("trPr"))) {
        QDomElement trPr = rev.parentNode().toElement();
        QDomElement tr = trPr.parentNode().toElement();
        trPr.removeChild(rev);
        dropIfEmpty(trPr);
        if (stays) return;
        QDomElement tbl = tr.parentNode().toElement();
        while (!tbl.isNull() && revLocalTag(tbl) != QLatin1String("tbl")) tbl = tbl.parentNode().toElement();
        tr.parentNode().removeChild(tr);
        QList<QDomElement> rows;
        AiWordXml::collectByLocal(tbl, QStringLiteral("tr"), rows);
        if (rows.isEmpty() && !tbl.parentNode().isNull()) {
            QDomNode box = tbl.parentNode();
            const QDomElement after = tbl.nextSiblingElement();
            box.removeChild(tbl);
            if (revLocalTag(box.toElement()) == QLatin1String("tc") && (after.isNull() || revLocalTag(after) != QLatin1String("p"))) {
                const QDomElement p = dom.createElement(QStringLiteral("w:p"));
                if (after.isNull()) box.appendChild(p); else box.insertBefore(p, after);
            }
        }
        return;
    }
    if (stays) {
        renameDelDescendantTags(dom, rev);
        unwrapElementChildrenBeforeSelf(rev);
        return;
    }
    QDomNode box = rev.parentNode();
    box.removeChild(rev);
    const QString boxTag = revLocalTag(box.toElement());
    if ((boxTag == QLatin1String("hyperlink") || boxTag == QLatin1String("smartTag")) && box.firstChildElement().isNull()) box.parentNode().removeChild(box);
}

/// Range marks of a move mean nothing once no moved text is left.
bool dropMoveRanges(const QDomElement &root)
{
    QList<QDomElement> v;
    for (const char *t : {"moveFrom", "moveTo"}) AiWordXml::collectByLocal(root, QString::fromLatin1(t), v);
    if (!v.isEmpty()) return false;
    for (const char *t : {"moveFromRangeStart", "moveFromRangeEnd", "moveToRangeStart", "moveToRangeEnd"}) AiWordXml::collectByLocal(root, QString::fromLatin1(t), v);
    for (const QDomElement &e : std::as_const(v)) e.parentNode().removeChild(e);
    return !v.isEmpty();
}

/// Position of the text in the paragraph; pictures, notes and field boundaries inside it are passed over.
bool findPassingOver(const AiWordXml::ParagraphText &pt, const QString &what, int &from, int &to)
{
    QString plain;
    QList<int> at;
    for (int i = 0; i < pt.text.size(); ++i) if (pt.text.at(i) != AiWordXml::textBarrier()) { plain += pt.text.at(i); at.append(i); }
    const qsizetype hit = plain.indexOf(what);
    if (hit < 0 || what.isEmpty()) return false;
    from = at.at(hit);
    to = at.at(hit + what.size() - 1) + 1;
    return true;
}

bool ensureContentTypesOverride(QDomDocument &ctDom, const QString &partName, const QString &contentType)
{
    QDomElement root = ctDom.documentElement();
    if (root.isNull()) return false;
    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (revLocalTag(ch) == QLatin1String("Override") &&
            ch.attribute(QStringLiteral("PartName")).compare(partName, Qt::CaseInsensitive) == 0) {
            return false;
        }
    }
    QDomElement ov = ctDom.createElement(QStringLiteral("Override"));
    ov.setAttribute(QStringLiteral("PartName"), partName);
    ov.setAttribute(QStringLiteral("ContentType"), contentType);
    root.appendChild(ov);
    return true;
}

bool ensureDocRel(QDomDocument &relsDom, const QString &relType, const QString &target)
{
    QDomElement root = relsDom.documentElement();
    if (root.isNull()) return false;
    int maxId = 0;
    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (revLocalTag(ch) != QLatin1String("Relationship")) continue;
        if (ch.attribute(QStringLiteral("Type")) == relType) {
            return false;
        }
        const QString idStr = ch.attribute(QStringLiteral("Id"));
        if (idStr.startsWith(QLatin1String("rId"))) {
            bool ok = false;
            const int n = idStr.mid(3).toInt(&ok);
            if (ok && n > maxId) maxId = n;
        }
    }
    QDomElement rel = relsDom.createElement(QStringLiteral("Relationship"));
    rel.setAttribute(QStringLiteral("Id"), QStringLiteral("rId%1").arg(maxId + 1));
    rel.setAttribute(QStringLiteral("Type"), relType);
    rel.setAttribute(QStringLiteral("Target"), target);
    root.appendChild(rel);
    return true;
}

QString allocateHexParaId(QSet<QString> &usedHexIds, quint32 &seed)
{
    for (int guard = 0; guard < 100000; ++guard) {
        ++seed;
        const QString hex = QStringLiteral("%1").arg(seed, 8, 16, QLatin1Char('0')).toUpper();
        if (!usedHexIds.contains(hex)) {
            usedHexIds.insert(hex);
            return hex;
        }
    }
    return QStringLiteral("7F000001");
}

void collectExistingParaIds(const QDomElement &el, QSet<QString> &used)
{
    if (el.isNull()) return;
    const QString pid = revAttrLocal(el, QStringLiteral("paraId")).toUpper();
    if (!pid.isEmpty()) used.insert(pid);
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        collectExistingParaIds(ch, used);
    }
}

bool findCommentRangeAnchorEnd(const QDomElement &el,
                               const QString &parentCommentId,
                               QDomElement &anchorNodeOut)
{
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = revLocalTag(ch);
        if (lt == QLatin1String("commentRangeEnd") &&
            revAttrLocal(ch, QStringLiteral("id")) == parentCommentId) {
            anchorNodeOut = ch;
            return true;
        }
        if (lt == QLatin1String("r")) {
            for (QDomElement rc = ch.firstChildElement(); !rc.isNull(); rc = rc.nextSiblingElement()) {
                if (revLocalTag(rc) == QLatin1String("commentReference") &&
                    revAttrLocal(rc, QStringLiteral("id")) == parentCommentId) {
                    anchorNodeOut = ch;
                    return true;
                }
            }
        }
        if (findCommentRangeAnchorEnd(ch, parentCommentId, anchorNodeOut)) return true;
    }
    return false;
}

} // namespace

QJsonObject AiWordRevisionItem::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("supported"), supported},
        {QStringLiteral("preservation_policy"), preservationPolicy},
        {QStringLiteral("author"), author},
        {QStringLiteral("date"), date},
        {QStringLiteral("text"), text},
        {QStringLiteral("part_path"), partPath},
        {QStringLiteral("in_table"), inTable}
    };
}

QJsonObject AiWordCommentThreadItem::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("para_id"), paraId},
        {QStringLiteral("parent_id"), parentId},
        {QStringLiteral("parent_para_id"), parentParaId},
        {QStringLiteral("author"), author},
        {QStringLiteral("initials"), initials},
        {QStringLiteral("date"), date},
        {QStringLiteral("text"), text},
        {QStringLiteral("resolved"), resolved},
        {QStringLiteral("anchor_part_path"), anchorPartPath},
        {QStringLiteral("anchored_text"), anchoredText},
        {QStringLiteral("reply_ids"), QJsonArray::fromStringList(replyIds)}
    };
}

QJsonObject AiWordReviewInventory::toJson() const
{
    QJsonArray revsArr;
    for (const AiWordRevisionItem &r : revisions) revsArr.append(r.toJson());
    QJsonArray cmArr;
    for (const AiWordCommentThreadItem &c : comments) cmArr.append(c.toJson());
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("revision_sha256"), revisionSha256},
        {QStringLiteral("supported_revisions_count"), supportedRevisionsCount},
        {QStringLiteral("unsupported_revisions_count"), unsupportedRevisionsCount},
        {QStringLiteral("revisions"), revsArr},
        {QStringLiteral("comments"), cmArr},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)}
    };
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

QJsonObject AiWordReviewResult::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("source_revision_sha256"), sourceRevisionSha256},
        {QStringLiteral("revisions_accepted"), revisionsAccepted},
        {QStringLiteral("revisions_rejected"), revisionsRejected},
        {QStringLiteral("revisions_already_resolved"), revisionsAlreadyResolved},
        {QStringLiteral("revisions_added"), revisionsAdded},
        {QStringLiteral("unsupported_revisions_preserved"), unsupportedRevisionsPreserved},
        {QStringLiteral("comments_added"), commentsAdded},
        {QStringLiteral("replies_added"), repliesAdded},
        {QStringLiteral("threads_updated"), threadsUpdated},
        {QStringLiteral("comments_deleted"), commentsDeleted},
        {QStringLiteral("created_revision_ids"), QJsonArray::fromStringList(createdRevisionIds)},
        {QStringLiteral("created_comment_ids"), QJsonArray::fromStringList(createdCommentIds)},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("commit_report"), commitReport.toJson()}
    };
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

bool AiWordReviewEngine::inspectReviewItems(const QString &docxPath,
                                            AiWordReviewInventory &out,
                                            QString *errOut)
{
    AiOoxmlPackage pkg;
    QString err;
    if (!pkg.open(docxPath, AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
        out = AiWordReviewInventory{};
        out.ok = false;
        out.error = err;
        if (errOut) *errOut = err;
        return false;
    }
    return inspectReviewPackage(pkg, out, errOut);
}

bool AiWordReviewEngine::inspectReviewPackage(const AiOoxmlPackage &pkg,
                                              AiWordReviewInventory &out,
                                              QString *errOut)
{
    out = AiWordReviewInventory{};
    if (!pkg.isOpen()) {
        out.error = QStringLiteral("Пакет OOXML не открыт.");
        if (errOut) *errOut = out.error;
        return false;
    }
    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Операция отменена пользователем.");
        if (errOut) *errOut = out.error;
        return false;
    }

    out.revisionSha256 = QString::fromLatin1(pkg.packageSha256().toHex());

    QSet<QString> activeCommentIds;
    QHash<QString, QString> anchorPartById;
    QHash<QString, QString> anchorTextById;

    for (const QString &partPath : reviewContentParts(pkg)) {
        QDomDocument dom;
        QString pErr;
        if (!parseDomStrict(pkg.partBytes(partPath), dom, &pErr)) {
            out.limitations.append(QStringLiteral("%1: %2").arg(partPath, pErr));
            continue;
        }
        scanRevisionsInElement(dom.documentElement(), partPath, false, out.revisions);
        scanCommentAnchorsInElement(dom.documentElement(), partPath, activeCommentIds, anchorPartById, anchorTextById);
        activeCommentIds.clear();
    }

    for (const AiWordRevisionItem &r : out.revisions) {
        if (r.supported) ++out.supportedRevisionsCount;
        else ++out.unsupportedRevisionsCount;
    }

    // Parse word/commentsExtended.xml
    QHash<QString, CommentExEntry> exByParaId;
    const QString exPart = reviewAuxPart(pkg, QStringLiteral("commentsExtended"), QStringLiteral("commentsExtended.xml"));
    if (pkg.hasPart(exPart)) {
        QDomDocument exDom;
        if (parseDomStrict(pkg.partBytes(exPart), exDom, nullptr)) {
            for (QDomElement ch = exDom.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                if (revLocalTag(ch) != QLatin1String("commentEx")) continue;
                const QString pid = revAttrLocal(ch, QStringLiteral("paraId")).toUpper();
                if (pid.isEmpty()) continue;
                CommentExEntry entry;
                entry.paraIdParent = revAttrLocal(ch, QStringLiteral("paraIdParent")).toUpper();
                const QString doneAttr = revAttrLocal(ch, QStringLiteral("done")).toLower();
                entry.done = (doneAttr == QLatin1String("1") || doneAttr == QLatin1String("true"));
                exByParaId.insert(pid, entry);
            }
        }
    }

    // Parse word/comments.xml
    QHash<QString, QString> commentIdByParaId;
    const QString commentsPart = reviewAuxPart(pkg, QStringLiteral("comments"), QStringLiteral("comments.xml"));
    if (pkg.hasPart(commentsPart)) {
        QDomDocument cdom;
        QString cErr;
        if (!parseDomStrict(pkg.partBytes(commentsPart), cdom, &cErr)) {
            out.limitations.append(QStringLiteral("%1: %2").arg(commentsPart, cErr));
        } else {
            for (QDomElement ch = cdom.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                if (revLocalTag(ch) != QLatin1String("comment")) continue;
                AiWordCommentThreadItem cm;
                cm.id = revAttrLocal(ch, QStringLiteral("id"));
                cm.author = revAttrLocal(ch, QStringLiteral("author"));
                cm.initials = revAttrLocal(ch, QStringLiteral("initials"));
                cm.date = revAttrLocal(ch, QStringLiteral("date"));

                QStringList paraTexts;
                for (QDomElement cp = ch.firstChildElement(); !cp.isNull(); cp = cp.nextSiblingElement()) {
                    if (revLocalTag(cp) != QLatin1String("p")) continue;
                    // a thread is known by the last paragraph of its comment ([MS-DOCX] 2.5.4.2); other writers name the first one
                    const QString pid = revAttrLocal(cp, QStringLiteral("paraId")).toUpper();
                    if (!pid.isEmpty() && (cm.paraId.isEmpty() || !exByParaId.contains(cm.paraId) || exByParaId.contains(pid))) cm.paraId = pid;
                    paraTexts.append(collectRevisionTextDeep(cp));
                }
                cm.text = paraTexts.join(QChar('\n'));
                cm.anchorPartPath = anchorPartById.value(cm.id);
                cm.anchoredText = anchorTextById.value(cm.id);
                if (!cm.paraId.isEmpty()) {
                    commentIdByParaId.insert(cm.paraId, cm.id);
                    if (exByParaId.contains(cm.paraId)) {
                        const CommentExEntry &ex = exByParaId[cm.paraId];
                        cm.parentParaId = ex.paraIdParent;
                        cm.resolved = ex.done;
                    }
                }
                out.comments.append(cm);
            }
        }
    }

    // Link parentId + replyIds
    QHash<QString, int> idxById;
    for (int i = 0; i < out.comments.size(); ++i) {
        idxById.insert(out.comments.at(i).id, i);
    }
    for (int i = 0; i < out.comments.size(); ++i) {
        AiWordCommentThreadItem &cm = out.comments[i];
        if (!cm.parentParaId.isEmpty() && commentIdByParaId.contains(cm.parentParaId)) {
            cm.parentId = commentIdByParaId.value(cm.parentParaId);
            const int pIdx = idxById.value(cm.parentId, -1);
            if (pIdx >= 0) {
                out.comments[pIdx].replyIds.append(cm.id);
            }
        }
    }

    out.ok = true;
    return true;
}

bool AiWordReviewEngine::applyReviewOps(const AiWordReviewRequest &req, AiWordReviewResult &resOut)
{
    resOut = AiWordReviewResult{};
    resOut.outputPath = req.outputPath;

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Операция рецензирования отменена пользователем.");
        return false;
    }

    AiOoxmlPackage pkg;
    QString openErr;
    if (!pkg.open(req.sourcePath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr)) {
        resOut.error = openErr;
        return false;
    }

    resOut.sourceRevisionSha256 = QString::fromLatin1(pkg.packageSha256().toHex());
    if (!req.expectedRevisionSha256.trimmed().isEmpty() &&
        resOut.sourceRevisionSha256.compare(req.expectedRevisionSha256.trimmed(), Qt::CaseInsensitive) != 0) {
        resOut.error = QStringLiteral("Хеш ревизии исходного файла не совпадает: ожидался %1, получен %2.")
                           .arg(req.expectedRevisionSha256.trimmed(), resOut.sourceRevisionSha256);
        return false;
    }

    if (pkg.audit().hasDigitalSignatures && !req.allowDropSignatures) {
        resOut.error = QStringLiteral("Документ содержит цифровую подпись; изменение запрещено без allowDropSignatures.");
        return false;
    }

    // Load all review content part DOMs + comments/settings/rels/content-types
    QHash<QString, QDomDocument> partDoms;
    QSet<QString> dirtyParts;
    QStringList contentPartOrder;

    for (const QString &partPath : reviewContentParts(pkg)) {
        QDomDocument dom;
        QString pErr;
        if (!parseDomStrict(pkg.partBytes(partPath), dom, &pErr)) {
            resOut.error = QStringLiteral("%1: %2").arg(partPath, pErr);
            return false;
        }
        partDoms.insert(partPath, dom);
        contentPartOrder.append(partPath);
    }
    const QString mainPart = pkg.mainDocumentPartPath();
    if (!partDoms.contains(mainPart)) {
        resOut.error = QStringLiteral("В пакете нет основной части документа Word.");
        return false;
    }
    const QString commentsPath = reviewAuxPart(pkg, QStringLiteral("comments"), QStringLiteral("comments.xml"));
    const QString commentsExPath = reviewAuxPart(pkg, QStringLiteral("commentsExtended"), QStringLiteral("commentsExtended.xml"));
    const QString settingsPath = reviewAuxPart(pkg, QStringLiteral("settings"), QStringLiteral("settings.xml"));
    const QString mainRelsPath = AiWordXml::relsPathFor(mainPart);
    // the usual name stands for the main part whatever its file is called
    auto partNamed = [&](const QString &name) {
        const QString n = AiOoxmlPackage::normalizePartPath(name);
        if (partDoms.contains(n)) return n;
        for (const QString &have : contentPartOrder) if (have.compare(n, Qt::CaseInsensitive) == 0) return have;
        return n.compare(QLatin1String("word/document.xml"), Qt::CaseInsensitive) == 0 ? mainPart : n;
    };
    QSet<QString> knownRevisions;
    for (const QString &part : contentPartOrder) {
        QList<AiWordRevisionItem> items;
        scanRevisionsInElement(partDoms[part].documentElement(), part, false, items);
        for (const AiWordRevisionItem &r : items) knownRevisions.insert(r.id);
    }
    LoosePars loosePars;

    auto loadAuxDom = [&](const QString &partPath, const QString &defaultXml, QDomDocument &domOut) {
        if (pkg.hasPart(partPath)) {
            return parseDomStrict(pkg.partBytes(partPath), domOut, nullptr);
        }
        return parseDomStrict(defaultXml.toUtf8(), domOut, nullptr);
    };

    QDomDocument ctDom;
    if (!parseDomStrict(pkg.partBytes(QStringLiteral("[Content_Types].xml")), ctDom, &openErr)) {
        resOut.error = openErr;
        return false;
    }

    QDomDocument docRelsDom;
    if (!loadAuxDom(mainRelsPath,
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"/>"),
                    docRelsDom)) {
        resOut.error = QStringLiteral("Не удалось разобрать связи основной части документа.");
        return false;
    }

    QDomDocument commentsDom;
    if (!loadAuxDom(commentsPath,
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<w:comments xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
                                   "xmlns:w14=\"http://schemas.microsoft.com/office/word/2010/wordml\"/>"),
                    commentsDom)) {
        resOut.error = QStringLiteral("Не удалось разобрать word/comments.xml.");
        return false;
    }

    QDomDocument commentsExDom;
    if (!loadAuxDom(commentsExPath,
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<w15:commentsEx xmlns:w15=\"http://schemas.microsoft.com/office/word/2012/wordml\"/>"),
                    commentsExDom)) {
        resOut.error = QStringLiteral("Не удалось разобрать word/commentsExtended.xml.");
        return false;
    }

    QDomDocument settingsDom;
    if (!loadAuxDom(settingsPath,
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>"),
                    settingsDom)) {
        resOut.error = QStringLiteral("Не удалось разобрать word/settings.xml.");
        return false;
    }

    // Initialize ID allocators + paraId pool
    AiOoxmlIdAllocator idAlloc;
    idAlloc.scanPackage(pkg);
    QSet<QString> usedParaIds;
    for (auto it = partDoms.constBegin(); it != partDoms.constEnd(); ++it) {
        collectExistingParaIds(it.value().documentElement(), usedParaIds);
    }
    collectExistingParaIds(commentsDom.documentElement(), usedParaIds);
    collectExistingParaIds(commentsExDom.documentElement(), usedParaIds);
    quint32 paraSeed = 0x10000100U;

    auto ensureCommentsInfrastructure = [&]() {
        QDomElement cRoot = commentsDom.documentElement();
        if (!cRoot.hasAttribute(QStringLiteral("xmlns:w14"))) {
            cRoot.setAttribute(QStringLiteral("xmlns:w14"),
                               QStringLiteral("http://schemas.microsoft.com/office/word/2010/wordml"));
        }
        if (ensureContentTypesOverride(
                ctDom, QLatin1Char('/') + commentsPath,
                QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml"))) {
            dirtyParts.insert(QStringLiteral("[Content_Types].xml"));
        }
        if (ensureDocRel(docRelsDom,
                         QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments"),
                         QStringLiteral("comments.xml"))) {
            dirtyParts.insert(mainRelsPath);
        }
        dirtyParts.insert(commentsPath);
    };

    auto ensureCommentsExInfrastructure = [&]() {
        if (ensureContentTypesOverride(
                ctDom, QLatin1Char('/') + commentsExPath,
                QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.commentsExtended+xml"))) {
            dirtyParts.insert(QStringLiteral("[Content_Types].xml"));
        }
        if (ensureDocRel(docRelsDom,
                         QStringLiteral("http://schemas.microsoft.com/office/2011/relationships/commentsExtended"),
                         QStringLiteral("commentsExtended.xml"))) {
            dirtyParts.insert(mainRelsPath);
        }
        dirtyParts.insert(commentsExPath);
    };

    auto ensureTrackRevisionsSettings = [&]() {
        QDomElement sRoot = settingsDom.documentElement();
        if (AiWordXml::childByLocal(sRoot, QStringLiteral("trackRevisions")).isNull()) {
            AiWordXml::addTrackRevisions(settingsDom);
            dirtyParts.insert(settingsPath);
        } else if (!pkg.hasPart(settingsPath)) {
            dirtyParts.insert(settingsPath);
        }
        if (ensureContentTypesOverride(
                ctDom, QLatin1Char('/') + settingsPath,
                QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml"))) {
            dirtyParts.insert(QStringLiteral("[Content_Types].xml"));
        }
        if (ensureDocRel(docRelsDom,
                         QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings"),
                         QStringLiteral("settings.xml"))) {
            dirtyParts.insert(mainRelsPath);
        }
    };

    /// The place an operation names. A fragment met several times is refused for a replacement; a comment goes to the first place with a warning.
    auto findTargetParagraph = [&](const AiWordReviewOp &op, bool mustBeUnique, QString &partOut, QDomElement &pOut) -> bool {
        const QString targetPart = !op.partPath.trimmed().isEmpty() ? partNamed(op.partPath)
                                   : !op.targetLocator.partPath.trimmed().isEmpty() ? partNamed(op.targetLocator.partPath) : mainPart;
        if (!partDoms.contains(targetPart)) {
            resOut.error = QStringLiteral("Целевая часть '%1' не найдена в документе.").arg(targetPart);
            return false;
        }
        const QDomElement root = partDoms[targetPart].documentElement();
        QList<AiWordXml::ParagraphRef> all, places;
        AiWordXml::collectParagraphs(root, all);
        const QString wantPid = op.targetLocator.paraId.trimmed(), wantPath = op.targetLocator.blockPath.trimmed();
        if (!wantPid.isEmpty()) {
            for (const auto &r : std::as_const(all)) if (!r.copy && revAttrLocal(r.p, QStringLiteral("paraId")).compare(wantPid, Qt::CaseInsensitive) == 0) places.append(r);
        }
        if (places.size() != 1 && !wantPath.isEmpty()) {
            places.clear();
            const QDomElement at = AiWordXml::elementAtBlockPath(root, wantPath);
            if (at.isNull()) {
                resOut.error = QStringLiteral("В части '%1' нет места '%2'.").arg(targetPart, wantPath);
                return false;
            }
            if (revLocalTag(at) == QLatin1String("p")) places.append({at, false});
            else AiWordXml::collectParagraphs(at, places);
        }
        if (places.isEmpty()) places = all;
        partOut = targetPart;
        if (op.targetSubstring.isEmpty()) {
            if (wantPid.isEmpty() && wantPath.isEmpty()) {
                resOut.error = QStringLiteral("Не указано место правки: нужен target_substring или block_path.");
                return false;
            }
            for (const auto &r : std::as_const(places)) if (!r.copy) { pOut = r.p; return true; }
        }
        const QString what = AiWordXml::xmlSafeText(op.targetSubstring);
        int hits = 0;
        bool crossing = false;
        for (const auto &r : std::as_const(places)) {
            if (r.copy) continue;
            const AiWordXml::ParagraphText pt = AiWordXml::paragraphText(r.p);
            int from = 0, to = 0;
            const int n = int(pt.text.count(what));
            const bool over = n == 0 && findPassingOver(pt, what, from, to);
            if (over && mustBeUnique) crossing = true;
            if (n == 0 && (mustBeUnique || !over)) continue;
            if (hits == 0) pOut = r.p;
            hits += qMax(1, n);
        }
        if (hits == 1) return true;
        if (hits > 1) {
            const QString msg = QStringLiteral("Фрагмент '%1' встречается в части '%2' %3 раз(а). Дайте более длинный фрагмент или block_path.").arg(op.targetSubstring, targetPart).arg(hits);
            if (!mustBeUnique) { resOut.warnings.append(msg + QStringLiteral(" Комментарий поставлен у первого места.")); return true; }
            resOut.error = msg;
            return false;
        }
        resOut.error = crossing
                           ? QStringLiteral("Фрагмент '%1' в части '%2' проходит через поле, рисунок, знак сноски или формулу. Замените текст до и после них отдельно.").arg(op.targetSubstring, targetPart)
                           : QStringLiteral("Не найден абзац с фрагментом '%1' в части '%2'.").arg(op.targetSubstring, targetPart);
        return false;
    };

    /// Paragraph that identifies a comment in commentsExtended: the one already used there, otherwise the last.
    auto threadParagraph = [&](QDomElement comment) -> QDomElement {
        QDomElement last;
        for (QDomElement cp = comment.firstChildElement(); !cp.isNull(); cp = cp.nextSiblingElement()) {
            if (revLocalTag(cp) != QLatin1String("p")) continue;
            last = cp;
            const QString pid = revAttrLocal(cp, QStringLiteral("paraId"));
            for (QDomElement ex = commentsExDom.documentElement().firstChildElement(); !pid.isEmpty() && !ex.isNull(); ex = ex.nextSiblingElement()) {
                if (revLocalTag(ex) == QLatin1String("commentEx") && revAttrLocal(ex, QStringLiteral("paraId")).compare(pid, Qt::CaseInsensitive) == 0) return cp;
            }
        }
        if (last.isNull()) {
            last = commentsDom.createElement(QStringLiteral("w:p"));
            comment.appendChild(last);
        }
        return last;
    };

    auto findCommentElementById = [&](const QString &cid) -> QDomElement {
        for (QDomElement ch = commentsDom.documentElement().firstChildElement();
             !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (revLocalTag(ch) == QLatin1String("comment") &&
                revAttrLocal(ch, QStringLiteral("id")) == cid) {
                return ch;
            }
        }
        return {};
    };

    auto findOrCreateCommentExByParaId = [&](const QString &paraId, bool createIfMissing) -> QDomElement {
        QDomElement root = commentsExDom.documentElement();
        for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (revLocalTag(ch) == QLatin1String("commentEx") &&
                revAttrLocal(ch, QStringLiteral("paraId")).compare(paraId, Qt::CaseInsensitive) == 0) {
                return ch;
            }
        }
        if (!createIfMissing) return {};
        QDomElement ex = commentsExDom.createElement(QStringLiteral("w15:commentEx"));
        ex.setAttribute(QStringLiteral("w15:paraId"), paraId);
        ex.setAttribute(QStringLiteral("w15:done"), QStringLiteral("0"));
        root.appendChild(ex);
        ensureCommentsExInfrastructure();
        return ex;
    };

    // Execute ops sequentially
    for (const AiWordReviewOp &op : req.ops) {
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Операция рецензирования отменена пользователем.");
            return false;
        }

        const QString author = op.author.trimmed().isEmpty() ? QStringLiteral("AiCore") : op.author.trimmed();
        const QString initials = op.initials.trimmed().isEmpty() ? QStringLiteral("AI") : op.initials.trimmed();
        const QString dateIso = op.dateIso.trimmed().isEmpty()
                                    ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                                    : op.dateIso.trimmed();

        switch (op.kind) {
        case AiWordReviewOp::Kind::AcceptRevision:
        case AiWordReviewOp::Kind::RejectRevision: {
            if (op.revisionId.trimmed().isEmpty()) {
                resOut.error = QStringLiteral("Не указан revisionId для операции с ревизией.");
                return false;
            }
            const bool accept = (op.kind == AiWordReviewOp::Kind::AcceptRevision);
            QStringList searchParts = contentPartOrder;
            if (!op.partPath.trimmed().isEmpty()) {
                const QString normPart = partNamed(op.partPath);
                if (!partDoms.contains(normPart)) {
                    resOut.error = QStringLiteral("Часть '%1' не найдена.").arg(normPart);
                    return false;
                }
                searchParts = QStringList{normPart};
            }

            const QString wantedId = op.revisionId.trimmed();
            if (wantedId == QLatin1String("*")) { // every revision of the parts
                for (const QString &pPath : searchParts) {
                    QDomDocument &dom = partDoms[pPath];
                    for (;;) {
                        QDomElement next;
                        std::function<void(const QDomElement &)> find = [&](const QDomElement &el) {
                            for (QDomElement ch = el.firstChildElement(); !ch.isNull() && next.isNull(); ch = ch.nextSiblingElement()) {
                                bool supported = false;
                                if (!classifyRevisionElement(ch, supported).isEmpty() && supported) next = ch;
                                else find(ch);
                            }
                        };
                        find(dom.documentElement());
                        if (next.isNull()) break;
                        resolveRevision(dom, next, accept, loosePars);
                        dirtyParts.insert(pPath);
                        if (accept) ++resOut.revisionsAccepted;
                        else ++resOut.revisionsRejected;
                    }
                }
                break;
            }

            if (searchParts.size() > 1) {
                QStringList holders;
                for (const QString &pPath : std::as_const(searchParts)) {
                    QList<QDomElement> sup, unsup;
                    collectRevisionElementsById(partDoms[pPath].documentElement(), wantedId, sup, unsup);
                    if (!sup.isEmpty() || !unsup.isEmpty()) holders.append(pPath);
                }
                if (holders.size() > 1) {
                    resOut.error = QStringLiteral("Правка с номером %1 есть в нескольких частях документа (%2). Укажите part_path.").arg(wantedId, holders.join(QStringLiteral(", ")));
                    return false;
                }
            }

            bool foundSupported = false;
            for (const QString &pPath : searchParts) {
                QDomDocument &dom = partDoms[pPath];
                QList<QDomElement> supMatches;
                QList<QDomElement> unsupMatches;
                collectRevisionElementsById(dom.documentElement(), op.revisionId.trimmed(), supMatches, unsupMatches);
                if (!unsupMatches.isEmpty()) {
                    bool unused = false;
                    const QString kindName = classifyRevisionElement(unsupMatches.first(), unused);
                    resOut.error = QStringLiteral("Неподдерживаемый тип ревизии (%1, w:id=%2) сохранён без изменения.")
                                       .arg(kindName, op.revisionId.trimmed());
                    return false;
                }
                for (QDomElement &revEl : supMatches) {
                    foundSupported = true;
                    resolveRevision(dom, revEl, accept, loosePars);
                    dirtyParts.insert(pPath);
                }
            }

            if (foundSupported) {
                if (accept) ++resOut.revisionsAccepted;
                else ++resOut.revisionsRejected;
            } else if (op.allowAlreadyResolved) {
                ++resOut.revisionsAlreadyResolved;
                if (!knownRevisions.contains(wantedId)) resOut.warnings.append(QStringLiteral("Правки с номером %1 в документе нет: ничего не принято и не отклонено.").arg(wantedId));
            } else {
                resOut.error = QStringLiteral("Ревизия w:id=%1 не найдена.").arg(op.revisionId.trimmed());
                return false;
            }
            break;
        }

        case AiWordReviewOp::Kind::AddTrackedReplacement: {
            if (op.targetSubstring.isEmpty()) {
                resOut.error = QStringLiteral("AddTrackedReplacement требует непустой targetSubstring.");
                return false;
            }
            QString targetPart;
            QDomElement pEl;
            if (!findTargetParagraph(op, true, targetPart, pEl)) return false;
            QDomDocument &dom = partDoms[targetPart];

            AiWordXml::ParagraphText pt = AiWordXml::paragraphText(pEl);
            const QString what = AiWordXml::xmlSafeText(op.targetSubstring);
            const int from = int(pt.text.indexOf(what));
            if (from >= 0) {
                resOut.createdRevisionIds += AiWordXml::trackReplacement(dom, pt, from, from + int(what.size()), AiWordXml::xmlSafeText(op.replacementText), {author, dateIso},
                                                                        [&]() { return QString::number(idAlloc.nextRevisionId()); });
            } else {
                resOut.error = QStringLiteral("Фрагмент '%1' не найден для tracked replacement.").arg(op.targetSubstring);
                return false;
            }
            dirtyParts.insert(targetPart);
            ensureTrackRevisionsSettings();
            ++resOut.revisionsAdded;
            break;
        }

        case AiWordReviewOp::Kind::AddComment: {
            if (op.commentText.trimmed().isEmpty()) {
                resOut.error = QStringLiteral("Текст комментария не может быть пустым.");
                return false;
            }
            QString targetPart;
            QDomElement pEl;
            if (!findTargetParagraph(op, false, targetPart, pEl)) return false;
            QDomDocument &dom = partDoms[targetPart];

            const QString commentId = QString::number(idAlloc.nextCommentId());
            const QString paraId = allocateHexParaId(usedParaIds, paraSeed);

            if (!op.targetSubstring.isEmpty()) {
                AiWordXml::ParagraphText pt = AiWordXml::paragraphText(pEl);
                int from = 0, to = 0;
                const QList<QDomElement> covered = findPassingOver(pt, AiWordXml::xmlSafeText(op.targetSubstring), from, to) ? AiWordXml::isolateRuns(dom, pt, from, to) : QList<QDomElement>();
                if (covered.isEmpty()) {
                    resOut.error = QStringLiteral("Подстрока '%1' для комментария не найдена.").arg(op.targetSubstring);
                    return false;
                }
                QDomElement rangeStart = dom.createElement(QStringLiteral("w:commentRangeStart"));
                rangeStart.setAttribute(QStringLiteral("w:id"), commentId);
                covered.first().parentNode().insertBefore(rangeStart, covered.first());

                QDomElement rangeEnd = dom.createElement(QStringLiteral("w:commentRangeEnd"));
                rangeEnd.setAttribute(QStringLiteral("w:id"), commentId);
                covered.last().parentNode().insertAfter(rangeEnd, covered.last());

                QDomElement refRun = dom.createElement(QStringLiteral("w:r"));
                QDomElement refEl = dom.createElement(QStringLiteral("w:commentReference"));
                refEl.setAttribute(QStringLiteral("w:id"), commentId);
                refRun.appendChild(refEl);
                rangeEnd.parentNode().insertAfter(refRun, rangeEnd);
            } else {
                QDomElement rangeStart = dom.createElement(QStringLiteral("w:commentRangeStart"));
                rangeStart.setAttribute(QStringLiteral("w:id"), commentId);
                QDomElement pPr;
                for (QDomElement ch = pEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                    if (revLocalTag(ch) == QLatin1String("pPr")) {
                        pPr = ch;
                        break;
                    }
                }
                if (!pPr.isNull()) pEl.insertAfter(rangeStart, pPr);
                else pEl.insertBefore(rangeStart, pEl.firstChild());

                QDomElement rangeEnd = dom.createElement(QStringLiteral("w:commentRangeEnd"));
                rangeEnd.setAttribute(QStringLiteral("w:id"), commentId);
                pEl.appendChild(rangeEnd);

                QDomElement refRun = dom.createElement(QStringLiteral("w:r"));
                QDomElement refEl = dom.createElement(QStringLiteral("w:commentReference"));
                refEl.setAttribute(QStringLiteral("w:id"), commentId);
                refRun.appendChild(refEl);
                pEl.appendChild(refRun);
            }
            dirtyParts.insert(targetPart);

            ensureCommentsInfrastructure();
            QDomElement cm = commentsDom.createElement(QStringLiteral("w:comment"));
            cm.setAttribute(QStringLiteral("w:id"), commentId);
            cm.setAttribute(QStringLiteral("w:author"), author);
            cm.setAttribute(QStringLiteral("w:date"), dateIso);
            cm.setAttribute(QStringLiteral("w:initials"), initials);
            const QStringList lines = AiWordXml::xmlSafeText(op.commentText).split(QLatin1Char('\n'));
            for (int li = 0; li < lines.size(); ++li) {
                QDomElement cp = commentsDom.createElement(QStringLiteral("w:p"));
                cp.setAttribute(QStringLiteral("w14:paraId"), li == lines.size() - 1 ? paraId : allocateHexParaId(usedParaIds, paraSeed));
                cp.setAttribute(QStringLiteral("w14:textId"), QStringLiteral("77777777"));
                QDomElement cr = commentsDom.createElement(QStringLiteral("w:r"));
                QDomElement ct = commentsDom.createElement(QStringLiteral("w:t"));
                setDomTextPreserve(commentsDom, ct, lines.at(li));
                cr.appendChild(ct);
                cp.appendChild(cr);
                cm.appendChild(cp);
            }
            commentsDom.documentElement().appendChild(cm);

            ensureCommentsExInfrastructure();
            QDomElement ex = commentsExDom.createElement(QStringLiteral("w15:commentEx"));
            ex.setAttribute(QStringLiteral("w15:paraId"), paraId);
            ex.setAttribute(QStringLiteral("w15:done"), QStringLiteral("0"));
            commentsExDom.documentElement().appendChild(ex);

            resOut.createdCommentIds.append(commentId);
            ++resOut.commentsAdded;
            break;
        }

        case AiWordReviewOp::Kind::ReplyComment: {
            if (op.commentId.trimmed().isEmpty() || op.commentText.trimmed().isEmpty()) {
                resOut.error = QStringLiteral("ReplyComment требует commentId родителя и текст ответа.");
                return false;
            }
            QDomElement parentCm = findCommentElementById(op.commentId.trimmed());
            if (parentCm.isNull()) {
                resOut.error = QStringLiteral("Родительский комментарий id=%1 не найден.").arg(op.commentId);
                return false;
            }
            QDomElement parentFirstP = threadParagraph(parentCm);
            QString parentParaId = revAttrLocal(parentFirstP, QStringLiteral("paraId")).toUpper();
            if (parentParaId.isEmpty()) {
                parentParaId = allocateHexParaId(usedParaIds, paraSeed);
                parentFirstP.setAttribute(QStringLiteral("w14:paraId"), parentParaId);
                parentFirstP.setAttribute(QStringLiteral("w14:textId"), QStringLiteral("77777777"));
            }
            findOrCreateCommentExByParaId(parentParaId, true);

            const QString replyId = QString::number(idAlloc.nextCommentId());
            const QString replyParaId = allocateHexParaId(usedParaIds, paraSeed);

            ensureCommentsInfrastructure();
            QDomElement replyCm = commentsDom.createElement(QStringLiteral("w:comment"));
            replyCm.setAttribute(QStringLiteral("w:id"), replyId);
            replyCm.setAttribute(QStringLiteral("w:author"), author);
            replyCm.setAttribute(QStringLiteral("w:date"), dateIso);
            replyCm.setAttribute(QStringLiteral("w:initials"), initials);
            const QStringList rlines = AiWordXml::xmlSafeText(op.commentText).split(QLatin1Char('\n'));
            for (int li = 0; li < rlines.size(); ++li) {
                QDomElement cp = commentsDom.createElement(QStringLiteral("w:p"));
                cp.setAttribute(QStringLiteral("w14:paraId"), li == rlines.size() - 1 ? replyParaId : allocateHexParaId(usedParaIds, paraSeed));
                cp.setAttribute(QStringLiteral("w14:textId"), QStringLiteral("77777777"));
                QDomElement cr = commentsDom.createElement(QStringLiteral("w:r"));
                QDomElement ct = commentsDom.createElement(QStringLiteral("w:t"));
                setDomTextPreserve(commentsDom, ct, rlines.at(li));
                cr.appendChild(ct);
                cp.appendChild(cr);
                replyCm.appendChild(cp);
            }
            commentsDom.documentElement().appendChild(replyCm);

            ensureCommentsExInfrastructure();
            QDomElement ex = commentsExDom.createElement(QStringLiteral("w15:commentEx"));
            ex.setAttribute(QStringLiteral("w15:paraId"), replyParaId);
            ex.setAttribute(QStringLiteral("w15:paraIdParent"), parentParaId);
            ex.setAttribute(QStringLiteral("w15:done"), QStringLiteral("0"));
            commentsExDom.documentElement().appendChild(ex);

            // Insert <w:r><w:commentReference w:id="replyId"/></w:r> in anchored part next to parent's anchor
            for (const QString &pPath : contentPartOrder) {
                QDomDocument &dom = partDoms[pPath];
                QDomElement anchorEnd;
                if (findCommentRangeAnchorEnd(dom.documentElement(), op.commentId.trimmed(), anchorEnd)) {
                    QDomElement refRun = dom.createElement(QStringLiteral("w:r"));
                    QDomElement refEl = dom.createElement(QStringLiteral("w:commentReference"));
                    refEl.setAttribute(QStringLiteral("w:id"), replyId);
                    refRun.appendChild(refEl);
                    anchorEnd.parentNode().insertAfter(refRun, anchorEnd);
                    dirtyParts.insert(pPath);
                    break;
                }
            }

            resOut.createdCommentIds.append(replyId);
            ++resOut.repliesAdded;
            break;
        }

        case AiWordReviewOp::Kind::SetThreadResolved: {
            if (op.commentId.trimmed().isEmpty()) {
                resOut.error = QStringLiteral("SetThreadResolved требует commentId.");
                return false;
            }
            QDomElement cm = findCommentElementById(op.commentId.trimmed());
            if (cm.isNull()) {
                resOut.error = QStringLiteral("Комментарий id=%1 не найден.").arg(op.commentId);
                return false;
            }
            QDomElement firstP = threadParagraph(cm);
            QString paraId = revAttrLocal(firstP, QStringLiteral("paraId")).toUpper();
            if (paraId.isEmpty()) {
                paraId = allocateHexParaId(usedParaIds, paraSeed);
                firstP.setAttribute(QStringLiteral("w14:paraId"), paraId);
                firstP.setAttribute(QStringLiteral("w14:textId"), QStringLiteral("77777777"));
                ensureCommentsInfrastructure();
            }
            QDomElement ex = findOrCreateCommentExByParaId(paraId, true);
            ex.setAttribute(QStringLiteral("w15:done"), op.resolved ? QStringLiteral("1") : QStringLiteral("0"));
            ensureCommentsExInfrastructure();
            ++resOut.threadsUpdated;
            break;
        }

        case AiWordReviewOp::Kind::DeleteComment: {
            const QString targetCid = op.commentId.trimmed();
            if (targetCid.isEmpty()) {
                resOut.error = QStringLiteral("DeleteComment требует commentId.");
                return false;
            }
            QDomElement rootCm = findCommentElementById(targetCid);
            if (rootCm.isNull()) {
                resOut.error = QStringLiteral("Комментарий id=%1 не найден.").arg(targetCid);
                return false;
            }

            // Build paraId <-> commentId map to find replies
            QHash<QString, QString> cidByParaId;
            QHash<QString, QString> paraIdByCid;
            for (QDomElement ch = commentsDom.documentElement().firstChildElement();
                 !ch.isNull(); ch = ch.nextSiblingElement()) {
                if (revLocalTag(ch) != QLatin1String("comment")) continue;
                const QString cid = revAttrLocal(ch, QStringLiteral("id"));
                const QDomElement mark = threadParagraph(ch);
                const QString pid = revAttrLocal(mark, QStringLiteral("paraId")).toUpper();
                if (!pid.isEmpty()) {
                    cidByParaId.insert(pid, cid);
                    paraIdByCid.insert(cid, pid);
                }
            }

            QHash<QString, QStringList> childParaIdsByParent;
            for (QDomElement ch = commentsExDom.documentElement().firstChildElement();
                 !ch.isNull(); ch = ch.nextSiblingElement()) {
                if (revLocalTag(ch) != QLatin1String("commentEx")) continue;
                const QString pid = revAttrLocal(ch, QStringLiteral("paraId")).toUpper();
                const QString ppid = revAttrLocal(ch, QStringLiteral("paraIdParent")).toUpper();
                if (!pid.isEmpty() && !ppid.isEmpty()) {
                    childParaIdsByParent[ppid].append(pid);
                }
            }

            QSet<QString> idsToDelete;
            QSet<QString> paraIdsToDelete;
            idsToDelete.insert(targetCid);
            const QString rootPid = paraIdByCid.value(targetCid);
            if (!rootPid.isEmpty()) {
                paraIdsToDelete.insert(rootPid);
                const QStringList directReplies = childParaIdsByParent.value(rootPid);
                if (!directReplies.isEmpty() && !op.deleteThread) {
                    resOut.error = QStringLiteral("Комментарий id=%1 имеет ответы; задайте deleteThread=true для удаления всей ветки.").arg(targetCid);
                    return false;
                }
                QQueue<QString> q;
                for (const QString &rp : directReplies) q.enqueue(rp);
                while (!q.isEmpty()) {
                    const QString curP = q.dequeue();
                    if (!paraIdsToDelete.contains(curP)) {
                        paraIdsToDelete.insert(curP);
                        if (cidByParaId.contains(curP)) idsToDelete.insert(cidByParaId.value(curP));
                        for (const QString &nxt : childParaIdsByParent.value(curP)) q.enqueue(nxt);
                    }
                }
            }

            // Remove from word/comments.xml
            {
                QDomElement cRoot = commentsDom.documentElement();
                QDomElement ch = cRoot.firstChildElement();
                while (!ch.isNull()) {
                    QDomElement next = ch.nextSiblingElement();
                    if (revLocalTag(ch) == QLatin1String("comment") &&
                        idsToDelete.contains(revAttrLocal(ch, QStringLiteral("id")))) {
                        cRoot.removeChild(ch);
                        dirtyParts.insert(commentsPath);
                        ++resOut.commentsDeleted;
                    }
                    ch = next;
                }
            }

            // Remove from word/commentsExtended.xml
            if (pkg.hasPart(commentsExPath) ||
                dirtyParts.contains(commentsExPath)) {
                QDomElement exRoot = commentsExDom.documentElement();
                QDomElement ch = exRoot.firstChildElement();
                while (!ch.isNull()) {
                    QDomElement next = ch.nextSiblingElement();
                    if (revLocalTag(ch) == QLatin1String("commentEx") &&
                        paraIdsToDelete.contains(revAttrLocal(ch, QStringLiteral("paraId")).toUpper())) {
                        exRoot.removeChild(ch);
                        dirtyParts.insert(commentsExPath);
                    }
                    ch = next;
                }
            }

            // Remove range markers & references from all content parts
            for (const QString &pPath : contentPartOrder) {
                QDomDocument &dom = partDoms[pPath];
                QDomElement rootEl = dom.documentElement();
                if (removeCommentMarkersRecursive(rootEl, idsToDelete)) {
                    dirtyParts.insert(pPath);
                }
            }
            break;
        }
        }
    }

    dropLooseParagraphs(loosePars);
    for (const QString &pPath : contentPartOrder) if (dirtyParts.contains(pPath)) dropMoveRanges(partDoms[pPath].documentElement());

    // Count remaining unsupported revisions preserved intact
    for (const QString &pPath : contentPartOrder) {
        resOut.unsupportedRevisionsPreserved +=
            countRemainingUnsupportedRevisions(partDoms[pPath].documentElement());
    }

    // Build modifiedParts map strictly for dirtyParts
    QHash<QString, QByteArray> modifiedParts;
    for (const QString &dp : dirtyParts) {
        if (partDoms.contains(dp)) {
            modifiedParts.insert(dp, serializeDomUtf8(partDoms[dp]));
        } else if (dp == QLatin1String("[Content_Types].xml")) {
            modifiedParts.insert(dp, serializeDomUtf8(ctDom));
        } else if (dp == mainRelsPath) {
            modifiedParts.insert(dp, serializeDomUtf8(docRelsDom));
        } else if (dp == commentsPath) {
            modifiedParts.insert(dp, serializeDomUtf8(commentsDom));
        } else if (dp == commentsExPath) {
            modifiedParts.insert(dp, serializeDomUtf8(commentsExDom));
        } else if (dp == settingsPath) {
            modifiedParts.insert(dp, serializeDomUtf8(settingsDom));
        }
    }

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Операция рецензирования отменена пользователем перед записью.");
        return false;
    }

    if (!pkg.commitDraftToFile(req.outputPath,
                               modifiedParts,
                               dirtyParts,
                               {},
                               req.allowDropSignatures,
                               req.overwriteDest,
                               resOut.commitReport)) {
        resOut.error = resOut.commitReport.error.isEmpty()
                           ? QStringLiteral("Не удалось записать результат рецензирования DOCX.")
                           : resOut.commitReport.error;
        return false;
    }

    resOut.ok = true;
    return true;
}
