#include "AiWordReviewEngine.h"
#include "AiOoxmlPackage.h"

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

bool isWordReviewContentPart(const QString &partPath)
{
    const QString low = partPath.toLower();
    if (low == QLatin1String("word/document.xml") ||
        low == QLatin1String("word/footnotes.xml") ||
        low == QLatin1String("word/endnotes.xml")) {
        return true;
    }
    if (low.startsWith(QLatin1String("word/header")) && low.endsWith(QLatin1String(".xml"))) return true;
    if (low.startsWith(QLatin1String("word/footer")) && low.endsWith(QLatin1String(".xml"))) return true;
    return false;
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

QString classifyRevisionElement(const QDomElement &el, bool &supportedOut)
{
    const QString lt = revLocalTag(el);
    const QString parentLt = revLocalTag(el.parentNode().toElement());
    if (lt == QLatin1String("ins")) {
        if (parentLt == QLatin1String("pPr")) {
            supportedOut = false;
            return QStringLiteral("pPrIns");
        }
        if (parentLt == QLatin1String("trPr")) {
            supportedOut = false;
            return QStringLiteral("trPrIns");
        }
        supportedOut = true;
        return QStringLiteral("ins");
    }
    if (lt == QLatin1String("del")) {
        if (parentLt == QLatin1String("pPr")) {
            supportedOut = false;
            return QStringLiteral("pPrDel");
        }
        if (parentLt == QLatin1String("trPr")) {
            supportedOut = false;
            return QStringLiteral("trPrDel");
        }
        supportedOut = true;
        return QStringLiteral("del");
    }
    static const QSet<QString> kUnsupportedRevTags = {
        QStringLiteral("moveFrom"),
        QStringLiteral("moveTo"),
        QStringLiteral("rPrChange"),
        QStringLiteral("pPrChange"),
        QStringLiteral("tblPrChange"),
        QStringLiteral("trPrChange"),
        QStringLiteral("tcPrChange"),
        QStringLiteral("sectPrChange"),
        QStringLiteral("tblGridChange"),
        QStringLiteral("numberingChange")
    };
    if (kUnsupportedRevTags.contains(lt)) {
        supportedOut = false;
        return lt;
    }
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
        item.text = collectRevisionTextDeep(el);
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

void collectEditableRunsForParagraph(const QDomElement &pEl,
                                     QList<QDomElement> &runElsOut,
                                     QList<QPair<int, int>> &rangesOut,
                                     QString &concatOut)
{
    runElsOut.clear();
    rangesOut.clear();
    concatOut.clear();

    // Walk direct children (and direct runs inside direct w:ins if needed? Keep direct w:r so node replacement stays direct child of pEl)
    for (QDomElement ch = pEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (revLocalTag(ch) != QLatin1String("r")) continue;
        // Skip runs carrying non-text structural objects or complex fields
        bool hasDisallowed = false;
        QString rText;
        for (QDomElement rc = ch.firstChildElement(); !rc.isNull(); rc = rc.nextSiblingElement()) {
            const QString rlt = revLocalTag(rc);
            if (rlt == QLatin1String("t")) {
                rText.append(rc.text());
            } else if (rlt == QLatin1String("tab")) {
                rText.append(QLatin1Char('\t'));
            } else if (rlt == QLatin1String("fldChar") ||
                       rlt == QLatin1String("instrText") ||
                       rlt == QLatin1String("drawing") ||
                       rlt == QLatin1String("pict")) {
                hasDisallowed = true;
            }
        }
        if (hasDisallowed || rText.isEmpty()) continue;
        const int start = concatOut.size();
        concatOut.append(rText);
        runElsOut.append(ch);
        rangesOut.append({start, concatOut.size()});
    }
}

QDomElement buildSimpleRunLike(QDomDocument &dom, const QDomElement &templateRun, const QString &text, bool isDelText)
{
    QDomElement newR = dom.createElement(QStringLiteral("w:r"));
    for (QDomElement ch = templateRun.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (revLocalTag(ch) == QLatin1String("rPr")) {
            newR.appendChild(ch.cloneNode(true));
            break;
        }
    }
    QDomElement t = dom.createElement(isDelText ? QStringLiteral("w:delText") : QStringLiteral("w:t"));
    setDomTextPreserve(dom, t, text);
    newR.appendChild(t);
    return newR;
}

QDomElement splitParagraphRunsAroundSubstring(QDomDocument &dom,
                                              QDomElement &pEl,
                                              int matchStart,
                                              int matchEnd,
                                              const QList<QDomElement> &runEls,
                                              const QList<QPair<int, int>> &ranges,
                                              QList<QDomElement> &matchedRunsOut)
{
    matchedRunsOut.clear();
    QDomElement templateRPr;

    for (int i = 0; i < runEls.size(); ++i) {
        const int rs = ranges.at(i).first;
        const int re = ranges.at(i).second;
        if (re <= matchStart || rs >= matchEnd) continue;

        QDomElement r = runEls.at(i);
        if (templateRPr.isNull()) {
            for (QDomElement ch = r.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                if (revLocalTag(ch) == QLatin1String("rPr")) {
                    templateRPr = ch.cloneNode(true).toElement();
                    break;
                }
            }
        }

        // Compute full text of this run
        QString runText;
        for (QDomElement ch = r.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (revLocalTag(ch) == QLatin1String("t")) runText.append(ch.text());
            else if (revLocalTag(ch) == QLatin1String("tab")) runText.append(QLatin1Char('\t'));
        }

        const int localStart = qMax(0, matchStart - rs);
        const int localEnd = qMin(runText.size(), matchEnd - rs);

        if (localStart == 0 && localEnd == runText.size()) {
            matchedRunsOut.append(r);
            continue;
        }

        const QString prefix = runText.left(localStart);
        const QString mid = runText.mid(localStart, localEnd - localStart);
        const QString suffix = runText.mid(localEnd);

        if (!prefix.isEmpty()) {
            pEl.insertBefore(buildSimpleRunLike(dom, r, prefix, false), r);
        }
        QDomElement midRun = buildSimpleRunLike(dom, r, mid, false);
        pEl.insertBefore(midRun, r);
        matchedRunsOut.append(midRun);
        if (!suffix.isEmpty()) {
            pEl.insertBefore(buildSimpleRunLike(dom, r, suffix, false), r);
        }
        pEl.removeChild(r);
    }
    return templateRPr;
}

QList<QDomElement> collectAllParagraphsInOrder(const QDomElement &root)
{
    QList<QDomElement> out;
    std::function<void(const QDomElement &)> walk = [&](const QDomElement &el) {
        if (revLocalTag(el) == QLatin1String("p")) {
            out.append(el);
            return;
        }
        for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            walk(ch);
        }
    };
    walk(root);
    return out;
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

    QStringList orderedParts = pkg.partPaths();
    std::sort(orderedParts.begin(), orderedParts.end(), [](const QString &a, const QString &b) {
        if (a.compare(QLatin1String("word/document.xml"), Qt::CaseInsensitive) == 0) return true;
        if (b.compare(QLatin1String("word/document.xml"), Qt::CaseInsensitive) == 0) return false;
        return a < b;
    });

    for (const QString &partPath : orderedParts) {
        if (!isWordReviewContentPart(partPath)) continue;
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
    if (pkg.hasPart(QStringLiteral("word/commentsExtended.xml"))) {
        QDomDocument exDom;
        if (parseDomStrict(pkg.partBytes(QStringLiteral("word/commentsExtended.xml")), exDom, nullptr)) {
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
    if (pkg.hasPart(QStringLiteral("word/comments.xml"))) {
        QDomDocument cdom;
        QString cErr;
        if (!parseDomStrict(pkg.partBytes(QStringLiteral("word/comments.xml")), cdom, &cErr)) {
            out.limitations.append(QStringLiteral("word/comments.xml: %1").arg(cErr));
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
                    if (cm.paraId.isEmpty()) {
                        cm.paraId = revAttrLocal(cp, QStringLiteral("paraId")).toUpper();
                    }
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

    for (const QString &partPath : pkg.partPaths()) {
        if (!isWordReviewContentPart(partPath)) continue;
        QDomDocument dom;
        QString pErr;
        if (!parseDomStrict(pkg.partBytes(partPath), dom, &pErr)) {
            resOut.error = QStringLiteral("%1: %2").arg(partPath, pErr);
            return false;
        }
        partDoms.insert(partPath, dom);
        contentPartOrder.append(partPath);
    }
    std::sort(contentPartOrder.begin(), contentPartOrder.end(), [](const QString &a, const QString &b) {
        if (a.compare(QLatin1String("word/document.xml"), Qt::CaseInsensitive) == 0) return true;
        if (b.compare(QLatin1String("word/document.xml"), Qt::CaseInsensitive) == 0) return false;
        return a < b;
    });

    if (!partDoms.contains(QStringLiteral("word/document.xml"))) {
        resOut.error = QStringLiteral("В пакете отсутствует word/document.xml.");
        return false;
    }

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
    if (!loadAuxDom(QStringLiteral("word/_rels/document.xml.rels"),
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"/>"),
                    docRelsDom)) {
        resOut.error = QStringLiteral("Не удалось разобрать word/_rels/document.xml.rels.");
        return false;
    }

    QDomDocument commentsDom;
    if (!loadAuxDom(QStringLiteral("word/comments.xml"),
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<w:comments xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
                                   "xmlns:w14=\"http://schemas.microsoft.com/office/word/2010/wordml\"/>"),
                    commentsDom)) {
        resOut.error = QStringLiteral("Не удалось разобрать word/comments.xml.");
        return false;
    }

    QDomDocument commentsExDom;
    if (!loadAuxDom(QStringLiteral("word/commentsExtended.xml"),
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<w15:commentsEx xmlns:w15=\"http://schemas.microsoft.com/office/word/2012/wordml\"/>"),
                    commentsExDom)) {
        resOut.error = QStringLiteral("Не удалось разобрать word/commentsExtended.xml.");
        return false;
    }

    QDomDocument settingsDom;
    if (!loadAuxDom(QStringLiteral("word/settings.xml"),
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
                ctDom, QStringLiteral("/word/comments.xml"),
                QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml"))) {
            dirtyParts.insert(QStringLiteral("[Content_Types].xml"));
        }
        if (ensureDocRel(docRelsDom,
                         QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments"),
                         QStringLiteral("comments.xml"))) {
            dirtyParts.insert(QStringLiteral("word/_rels/document.xml.rels"));
        }
        dirtyParts.insert(QStringLiteral("word/comments.xml"));
    };

    auto ensureCommentsExInfrastructure = [&]() {
        if (ensureContentTypesOverride(
                ctDom, QStringLiteral("/word/commentsExtended.xml"),
                QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.commentsExtended+xml"))) {
            dirtyParts.insert(QStringLiteral("[Content_Types].xml"));
        }
        if (ensureDocRel(docRelsDom,
                         QStringLiteral("http://schemas.microsoft.com/office/2011/relationships/commentsExtended"),
                         QStringLiteral("commentsExtended.xml"))) {
            dirtyParts.insert(QStringLiteral("word/_rels/document.xml.rels"));
        }
        dirtyParts.insert(QStringLiteral("word/commentsExtended.xml"));
    };

    auto ensureTrackRevisionsSettings = [&]() {
        QDomElement sRoot = settingsDom.documentElement();
        bool hasTr = false;
        for (QDomElement ch = sRoot.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (revLocalTag(ch) == QLatin1String("trackRevisions")) {
                hasTr = true;
                break;
            }
        }
        if (!hasTr) {
            sRoot.appendChild(settingsDom.createElement(QStringLiteral("w:trackRevisions")));
            dirtyParts.insert(QStringLiteral("word/settings.xml"));
        } else if (!pkg.hasPart(QStringLiteral("word/settings.xml"))) {
            dirtyParts.insert(QStringLiteral("word/settings.xml"));
        }
        if (ensureContentTypesOverride(
                ctDom, QStringLiteral("/word/settings.xml"),
                QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml"))) {
            dirtyParts.insert(QStringLiteral("[Content_Types].xml"));
        }
        if (ensureDocRel(docRelsDom,
                         QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings"),
                         QStringLiteral("settings.xml"))) {
            dirtyParts.insert(QStringLiteral("word/_rels/document.xml.rels"));
        }
    };

    auto findTargetParagraph = [&](const AiWordReviewOp &op, QString &partOut, QDomElement &pOut) -> bool {
        QString targetPart = !op.partPath.trimmed().isEmpty()
                                 ? AiOoxmlPackage::normalizePartPath(op.partPath)
                                 : (!op.targetLocator.partPath.trimmed().isEmpty()
                                        ? AiOoxmlPackage::normalizePartPath(op.targetLocator.partPath)
                                        : QStringLiteral("word/document.xml"));
        if (!partDoms.contains(targetPart)) {
            resOut.error = QStringLiteral("Целевая часть '%1' не найдена в документе.").arg(targetPart);
            return false;
        }
        QDomDocument &dom = partDoms[targetPart];
        const QList<QDomElement> paras = collectAllParagraphsInOrder(dom.documentElement());

        if (!op.targetLocator.paraId.trimmed().isEmpty()) {
            const QString wantPid = op.targetLocator.paraId.trimmed();
            QList<QDomElement> byPid;
            for (const QDomElement &p : paras) {
                if (revAttrLocal(p, QStringLiteral("paraId")).compare(wantPid, Qt::CaseInsensitive) == 0) {
                    byPid.append(p);
                }
            }
            if (byPid.size() == 1) {
                partOut = targetPart;
                pOut = byPid.first();
                return true;
            }
        }

        if (!op.targetSubstring.isEmpty()) {
            for (const QDomElement &p : paras) {
                QList<QDomElement> runs;
                QList<QPair<int, int>> ranges;
                QString concat;
                collectEditableRunsForParagraph(p, runs, ranges, concat);
                if (concat.contains(op.targetSubstring)) {
                    partOut = targetPart;
                    pOut = p;
                    return true;
                }
            }
        }

        resOut.error = QStringLiteral("Не найден абзац с фрагментом '%1' в части '%2'.")
                           .arg(op.targetSubstring, targetPart);
        return false;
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
                const QString normPart = AiOoxmlPackage::normalizePartPath(op.partPath);
                if (!partDoms.contains(normPart)) {
                    resOut.error = QStringLiteral("Часть '%1' не найдена.").arg(normPart);
                    return false;
                }
                searchParts = QStringList{normPart};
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
                    const QString lt = revLocalTag(revEl);
                    if (lt == QLatin1String("ins")) {
                        if (accept) {
                            unwrapElementChildrenBeforeSelf(revEl);
                        } else {
                            revEl.parentNode().removeChild(revEl);
                        }
                    } else if (lt == QLatin1String("del")) {
                        if (accept) {
                            revEl.parentNode().removeChild(revEl);
                        } else {
                            renameDelDescendantTags(dom, revEl);
                            unwrapElementChildrenBeforeSelf(revEl);
                        }
                    }
                    dirtyParts.insert(pPath);
                }
            }

            if (foundSupported) {
                if (accept) ++resOut.revisionsAccepted;
                else ++resOut.revisionsRejected;
            } else if (op.allowAlreadyResolved) {
                ++resOut.revisionsAlreadyResolved;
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
            if (!findTargetParagraph(op, targetPart, pEl)) return false;
            QDomDocument &dom = partDoms[targetPart];

            QList<QDomElement> runEls;
            QList<QPair<int, int>> ranges;
            QString concat;
            collectEditableRunsForParagraph(pEl, runEls, ranges, concat);
            const int matchStart = concat.indexOf(op.targetSubstring);
            if (matchStart < 0) {
                resOut.error = QStringLiteral("Фрагмент '%1' не найден для tracked replacement.").arg(op.targetSubstring);
                return false;
            }
            const int matchEnd = matchStart + op.targetSubstring.size();
            QList<QDomElement> matchedRuns;
            const QDomElement templateRPr = splitParagraphRunsAroundSubstring(
                dom, pEl, matchStart, matchEnd, runEls, ranges, matchedRuns);
            if (matchedRuns.isEmpty()) {
                resOut.error = QStringLiteral("Внутренняя ошибка при разбиении run для tracked replacement.");
                return false;
            }

            const QString delId = QString::number(idAlloc.nextRevisionId());
            const QString insId = QString::number(idAlloc.nextRevisionId());

            QDomElement delEl = dom.createElement(QStringLiteral("w:del"));
            delEl.setAttribute(QStringLiteral("w:id"), delId);
            delEl.setAttribute(QStringLiteral("w:author"), author);
            delEl.setAttribute(QStringLiteral("w:date"), dateIso);
            QDomElement delRun = dom.createElement(QStringLiteral("w:r"));
            if (!templateRPr.isNull()) delRun.appendChild(templateRPr.cloneNode(true));
            QDomElement delT = dom.createElement(QStringLiteral("w:delText"));
            setDomTextPreserve(dom, delT, op.targetSubstring);
            delRun.appendChild(delT);
            delEl.appendChild(delRun);

            QDomElement firstMatched = matchedRuns.first();
            pEl.insertBefore(delEl, firstMatched);

            if (!op.replacementText.isEmpty()) {
                QDomElement insEl = dom.createElement(QStringLiteral("w:ins"));
                insEl.setAttribute(QStringLiteral("w:id"), insId);
                insEl.setAttribute(QStringLiteral("w:author"), author);
                insEl.setAttribute(QStringLiteral("w:date"), dateIso);
                QDomElement insRun = dom.createElement(QStringLiteral("w:r"));
                if (!templateRPr.isNull()) insRun.appendChild(templateRPr.cloneNode(true));
                QDomElement insT = dom.createElement(QStringLiteral("w:t"));
                setDomTextPreserve(dom, insT, op.replacementText);
                insRun.appendChild(insT);
                insEl.appendChild(insRun);
                pEl.insertBefore(insEl, firstMatched);
                resOut.createdRevisionIds.append(delId);
                resOut.createdRevisionIds.append(insId);
            } else {
                resOut.createdRevisionIds.append(delId);
            }

            for (QDomElement &mr : matchedRuns) {
                pEl.removeChild(mr);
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
            if (!findTargetParagraph(op, targetPart, pEl)) return false;
            QDomDocument &dom = partDoms[targetPart];

            const QString commentId = QString::number(idAlloc.nextCommentId());
            const QString paraId = allocateHexParaId(usedParaIds, paraSeed);

            if (!op.targetSubstring.isEmpty()) {
                QList<QDomElement> runEls;
                QList<QPair<int, int>> ranges;
                QString concat;
                collectEditableRunsForParagraph(pEl, runEls, ranges, concat);
                const int matchStart = concat.indexOf(op.targetSubstring);
                if (matchStart < 0) {
                    resOut.error = QStringLiteral("Подстрока '%1' для комментария не найдена.").arg(op.targetSubstring);
                    return false;
                }
                const int matchEnd = matchStart + op.targetSubstring.size();
                QList<QDomElement> matchedRuns;
                splitParagraphRunsAroundSubstring(dom, pEl, matchStart, matchEnd, runEls, ranges, matchedRuns);
                if (matchedRuns.isEmpty()) {
                    resOut.error = QStringLiteral("Не удалось привязать комментарий к подстроке '%1'.").arg(op.targetSubstring);
                    return false;
                }
                QDomElement rangeStart = dom.createElement(QStringLiteral("w:commentRangeStart"));
                rangeStart.setAttribute(QStringLiteral("w:id"), commentId);
                pEl.insertBefore(rangeStart, matchedRuns.first());

                QDomElement rangeEnd = dom.createElement(QStringLiteral("w:commentRangeEnd"));
                rangeEnd.setAttribute(QStringLiteral("w:id"), commentId);
                pEl.insertAfter(rangeEnd, matchedRuns.last());

                QDomElement refRun = dom.createElement(QStringLiteral("w:r"));
                QDomElement refEl = dom.createElement(QStringLiteral("w:commentReference"));
                refEl.setAttribute(QStringLiteral("w:id"), commentId);
                refRun.appendChild(refEl);
                pEl.insertAfter(refRun, rangeEnd);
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
            const QStringList lines = op.commentText.split(QLatin1Char('\n'));
            for (int li = 0; li < lines.size(); ++li) {
                QDomElement cp = commentsDom.createElement(QStringLiteral("w:p"));
                cp.setAttribute(QStringLiteral("w14:paraId"), li == 0 ? paraId : allocateHexParaId(usedParaIds, paraSeed));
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
            QDomElement parentFirstP;
            for (QDomElement cp = parentCm.firstChildElement(); !cp.isNull(); cp = cp.nextSiblingElement()) {
                if (revLocalTag(cp) == QLatin1String("p")) {
                    parentFirstP = cp;
                    break;
                }
            }
            if (parentFirstP.isNull()) {
                parentFirstP = commentsDom.createElement(QStringLiteral("w:p"));
                parentCm.appendChild(parentFirstP);
            }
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
            const QStringList rlines = op.commentText.split(QLatin1Char('\n'));
            for (int li = 0; li < rlines.size(); ++li) {
                QDomElement cp = commentsDom.createElement(QStringLiteral("w:p"));
                cp.setAttribute(QStringLiteral("w14:paraId"), li == 0 ? replyParaId : allocateHexParaId(usedParaIds, paraSeed));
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
            QDomElement firstP;
            for (QDomElement cp = cm.firstChildElement(); !cp.isNull(); cp = cp.nextSiblingElement()) {
                if (revLocalTag(cp) == QLatin1String("p")) {
                    firstP = cp;
                    break;
                }
            }
            if (firstP.isNull()) {
                firstP = commentsDom.createElement(QStringLiteral("w:p"));
                cm.appendChild(firstP);
            }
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
                QString pid;
                for (QDomElement cp = ch.firstChildElement(); !cp.isNull(); cp = cp.nextSiblingElement()) {
                    if (revLocalTag(cp) == QLatin1String("p")) {
                        pid = revAttrLocal(cp, QStringLiteral("paraId")).toUpper();
                        if (!pid.isEmpty()) break;
                    }
                }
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
                        dirtyParts.insert(QStringLiteral("word/comments.xml"));
                        ++resOut.commentsDeleted;
                    }
                    ch = next;
                }
            }

            // Remove from word/commentsExtended.xml
            if (pkg.hasPart(QStringLiteral("word/commentsExtended.xml")) ||
                dirtyParts.contains(QStringLiteral("word/commentsExtended.xml"))) {
                QDomElement exRoot = commentsExDom.documentElement();
                QDomElement ch = exRoot.firstChildElement();
                while (!ch.isNull()) {
                    QDomElement next = ch.nextSiblingElement();
                    if (revLocalTag(ch) == QLatin1String("commentEx") &&
                        paraIdsToDelete.contains(revAttrLocal(ch, QStringLiteral("paraId")).toUpper())) {
                        exRoot.removeChild(ch);
                        dirtyParts.insert(QStringLiteral("word/commentsExtended.xml"));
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
        } else if (dp == QLatin1String("word/_rels/document.xml.rels")) {
            modifiedParts.insert(dp, serializeDomUtf8(docRelsDom));
        } else if (dp == QLatin1String("word/comments.xml")) {
            modifiedParts.insert(dp, serializeDomUtf8(commentsDom));
        } else if (dp == QLatin1String("word/commentsExtended.xml")) {
            modifiedParts.insert(dp, serializeDomUtf8(commentsExDom));
        } else if (dp == QLatin1String("word/settings.xml")) {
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
