#include "AiWordDiffRedlineEngine.h"
#include "AiOoxmlPackage.h"

#include "AiToolCancellation.h"
#include "AiWordSchemaAndIds.h"

#include <QDateTime>
#include <QDomDocument>
#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <algorithm>

namespace {

QString drLocalTag(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString t = el.tagName();
    const int c = t.indexOf(QLatin1Char(':'));
    return c >= 0 ? t.mid(c + 1) : t;
}

QString drAttrLocal(const QDomElement &el, const QString &localName)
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

QByteArray serializeDrDomUtf8(const QDomDocument &dom)
{
    QByteArray raw = dom.toByteArray(-1);
    if (!raw.trimmed().startsWith("<?xml")) {
        raw.prepend("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n");
    }
    return raw;
}

bool parseDrDomStrict(const QByteArray &xmlBytes, QDomDocument &domOut, QString *errOut)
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

void setDrTextPreserve(QDomDocument &dom, QDomElement &tEl, const QString &text)
{
    tEl.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
    while (tEl.hasChildNodes()) tEl.removeChild(tEl.firstChild());
    if (!text.isEmpty()) tEl.appendChild(dom.createTextNode(text));
}

QString extractParaText(const QDomElement &pEl)
{
    QString out;
    for (QDomElement ch = pEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = drLocalTag(ch);
        if (lt == QLatin1String("r")) {
            for (QDomElement rc = ch.firstChildElement(); !rc.isNull(); rc = rc.nextSiblingElement()) {
                const QString rlt = drLocalTag(rc);
                if (rlt == QLatin1String("t")) out.append(rc.text());
                else if (rlt == QLatin1String("tab")) out.append(QLatin1Char('\t'));
                else if (rlt == QLatin1String("br") || rlt == QLatin1String("cr")) out.append(QLatin1Char('\n'));
            }
        } else if (lt == QLatin1String("hyperlink") || lt == QLatin1String("ins")) {
            out.append(extractParaText(ch));
        }
    }
    return out;
}

QString extractParaFormatSig(const QDomElement &pEl)
{
    QString styleId;
    QStringList runFmts;
    for (QDomElement ch = pEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = drLocalTag(ch);
        if (lt == QLatin1String("pPr")) {
            for (QDomElement pc = ch.firstChildElement(); !pc.isNull(); pc = pc.nextSiblingElement()) {
                if (drLocalTag(pc) == QLatin1String("pStyle")) {
                    styleId = drAttrLocal(pc, QStringLiteral("val"));
                }
            }
        } else if (lt == QLatin1String("r")) {
            QString rf;
            for (QDomElement rc = ch.firstChildElement(); !rc.isNull(); rc = rc.nextSiblingElement()) {
                if (drLocalTag(rc) == QLatin1String("rPr")) {
                    for (QDomElement rp = rc.firstChildElement(); !rp.isNull(); rp = rp.nextSiblingElement()) {
                        const QString rpl = drLocalTag(rp);
                        if (rpl == QLatin1String("b") || rpl == QLatin1String("i") ||
                            rpl == QLatin1String("u") || rpl == QLatin1String("strike") ||
                            rpl == QLatin1String("color") || rpl == QLatin1String("sz")) {
                            rf.append(rpl + QLatin1Char('=') + drAttrLocal(rp, QStringLiteral("val")) + QLatin1Char(';'));
                        }
                    }
                }
            }
            if (!rf.isEmpty() && !runFmts.contains(rf)) runFmts.append(rf);
        }
    }
    return QStringLiteral("style:%1|runs:%2").arg(styleId, runFmts.join(QLatin1Char('|')));
}

QDomElement firstDirectRunRPrClone(const QDomElement &pEl)
{
    for (QDomElement ch = pEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (drLocalTag(ch) != QLatin1String("r")) continue;
        for (QDomElement rc = ch.firstChildElement(); !rc.isNull(); rc = rc.nextSiblingElement()) {
            if (drLocalTag(rc) == QLatin1String("rPr")) {
                return rc.cloneNode(true).toElement();
            }
        }
    }
    return {};
}

struct DomCellInfo {
    QDomElement tcEl;
    QDomElement firstParaEl;
    QString plainText;
    QString formatSig;
    int gridSpan = 1;
    bool hasNestedTable = false;
};

struct DomRowInfo {
    QDomElement trEl;
    QList<DomCellInfo> cells;
};

struct DomBlockInfo {
    bool isTable = false;
    int index = -1;
    QString blockPath;
    QDomElement el;
    QString plainText;
    QString formatSig;
    QString exactMatchKey;
    QList<DomRowInfo> rows;
};

QList<DomBlockInfo> extractBodyBlocks(const QDomElement &bodyEl)
{
    QList<DomBlockInfo> out;
    int idx = 0;
    for (QDomElement ch = bodyEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = drLocalTag(ch);
        if (lt == QLatin1String("p")) {
            DomBlockInfo b;
            b.isTable = false;
            b.index = idx++;
            b.blockPath = QStringLiteral("body/p[%1]").arg(b.index);
            b.el = ch;
            b.plainText = extractParaText(ch);
            b.formatSig = extractParaFormatSig(ch);
            b.exactMatchKey = QStringLiteral("P|") + b.plainText;
            out.append(b);
        } else if (lt == QLatin1String("tbl")) {
            DomBlockInfo b;
            b.isTable = true;
            b.index = idx++;
            b.blockPath = QStringLiteral("body/tbl[%1]").arg(b.index);
            b.el = ch;
            QStringList rowSigs;
            for (QDomElement tr = ch.firstChildElement(); !tr.isNull(); tr = tr.nextSiblingElement()) {
                if (drLocalTag(tr) != QLatin1String("tr")) continue;
                DomRowInfo rowInfo;
                rowInfo.trEl = tr;
                QStringList cellSigs;
                for (QDomElement tc = tr.firstChildElement(); !tc.isNull(); tc = tc.nextSiblingElement()) {
                    if (drLocalTag(tc) != QLatin1String("tc")) continue;
                    DomCellInfo ci;
                    ci.tcEl = tc;
                    QStringList pTexts;
                    QStringList pFmts;
                    for (QDomElement tcc = tc.firstChildElement(); !tcc.isNull(); tcc = tcc.nextSiblingElement()) {
                        const QString tcl = drLocalTag(tcc);
                        if (tcl == QLatin1String("tcPr")) {
                            for (QDomElement g = tcc.firstChildElement(); !g.isNull(); g = g.nextSiblingElement()) {
                                if (drLocalTag(g) == QLatin1String("gridSpan")) {
                                    bool ok = false;
                                    const int gs = drAttrLocal(g, QStringLiteral("val")).toInt(&ok);
                                    if (ok && gs > 1) ci.gridSpan = gs;
                                }
                            }
                        } else if (tcl == QLatin1String("p")) {
                            if (ci.firstParaEl.isNull()) ci.firstParaEl = tcc;
                            pTexts.append(extractParaText(tcc));
                            pFmts.append(extractParaFormatSig(tcc));
                        } else if (tcl == QLatin1String("tbl")) {
                            ci.hasNestedTable = true;
                        }
                    }
                    ci.plainText = pTexts.join(QChar('\n'));
                    ci.formatSig = pFmts.join(QStringLiteral("##"));
                    cellSigs.append(ci.plainText);
                    rowInfo.cells.append(ci);
                }
                rowSigs.append(cellSigs.join(QStringLiteral("||")));
                b.rows.append(rowInfo);
            }
            b.plainText = rowSigs.join(QChar('\n'));
            b.exactMatchKey = QStringLiteral("T|") + b.plainText;
            out.append(b);
        }
    }
    return out;
}

// Weighted LCS alignment giving Tables higher weight than Paragraphs so crossed (tbl, pB) vs (pB, tbl)
// keeps Table anchored and identifies Paragraph pB as moved.
QList<QPair<int, int>> computeWeightedLcsAnchors(const QList<DomBlockInfo> &oldBlocks,
                                                 const QList<DomBlockInfo> &newBlocks)
{
    const int n = oldBlocks.size();
    const int m = newBlocks.size();
    QVector<QVector<int>> dp(n + 1, QVector<int>(m + 1, 0));

    for (int i = n - 1; i >= 0; --i) {
        for (int j = m - 1; j >= 0; --j) {
            if (oldBlocks.at(i).exactMatchKey == newBlocks.at(j).exactMatchKey) {
                const int weight = oldBlocks.at(i).isTable ? 100 : 10;
                dp[i][j] = weight + dp[i + 1][j + 1];
            } else {
                dp[i][j] = qMax(dp[i + 1][j], dp[i][j + 1]);
            }
        }
    }

    QList<QPair<int, int>> anchors;
    int i = 0, j = 0;
    while (i < n && j < m) {
        if (oldBlocks.at(i).exactMatchKey == newBlocks.at(j).exactMatchKey) {
            anchors.append({i, j});
            ++i;
            ++j;
        } else if (dp[i + 1][j] >= dp[i][j + 1]) {
            ++i;
        } else {
            ++j;
        }
    }
    return anchors;
}

QStringList tokenizeWordsAndSpaces(const QString &text)
{
    QStringList tokens;
    int i = 0;
    const int n = text.size();
    while (i < n) {
        const bool isSp = text.at(i).isSpace();
        const int st = i;
        while (i < n && text.at(i).isSpace() == isSp) ++i;
        tokens.append(text.mid(st, i - st));
    }
    return tokens;
}

struct WordDiffChunk {
    enum Kind { Equal = 0, Delete, Insert };
    Kind kind = Equal;
    QString text;
};

QList<WordDiffChunk> computeWordDiff(const QString &oldText, const QString &newText)
{
    const QStringList a = tokenizeWordsAndSpaces(oldText);
    const QStringList b = tokenizeWordsAndSpaces(newText);
    const int n = a.size();
    const int m = b.size();

    QVector<QVector<int>> dp(n + 1, QVector<int>(m + 1, 0));
    for (int i = n - 1; i >= 0; --i) {
        for (int j = m - 1; j >= 0; --j) {
            if (a.at(i) == b.at(j)) dp[i][j] = 1 + dp[i + 1][j + 1];
            else dp[i][j] = qMax(dp[i + 1][j], dp[i][j + 1]);
        }
    }

    QList<WordDiffChunk> raw;
    int i = 0, j = 0;
    while (i < n && j < m) {
        if (a.at(i) == b.at(j)) {
            raw.append({WordDiffChunk::Equal, a.at(i)});
            ++i;
            ++j;
        } else if (dp[i + 1][j] >= dp[i][j + 1]) {
            raw.append({WordDiffChunk::Delete, a.at(i)});
            ++i;
        } else {
            raw.append({WordDiffChunk::Insert, b.at(j)});
            ++j;
        }
    }
    while (i < n) raw.append({WordDiffChunk::Delete, a.at(i++)});
    while (j < m) raw.append({WordDiffChunk::Insert, b.at(j++)});

    // Coalesce adjacent chunks of same kind
    QList<WordDiffChunk> merged;
    for (const WordDiffChunk &c : raw) {
        if (!merged.isEmpty() && merged.last().kind == c.kind) {
            merged.last().text.append(c.text);
        } else {
            merged.append(c);
        }
    }
    return merged;
}

void rewriteParagraphWithWordDiff(QDomDocument &dom,
                                  QDomElement &pEl,
                                  const QString &oldText,
                                  const QString &newText,
                                  const QString &author,
                                  const QString &dateIso,
                                  AiOoxmlIdAllocator &idAlloc,
                                  QStringList &createdRevIdsOut,
                                  int &insCountOut,
                                  int &delCountOut)
{
    const QDomElement templateRPr = firstDirectRunRPrClone(pEl);

    // Preserve pPr, replace content children cleanly
    QDomElement pPr;
    QList<QDomNode> toRemove;
    for (QDomNode n = pEl.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (n.isElement() && drLocalTag(n.toElement()) == QLatin1String("pPr")) {
            pPr = n.toElement();
        } else {
            toRemove.append(n);
        }
    }
    for (QDomNode &n : toRemove) pEl.removeChild(n);

    const QList<WordDiffChunk> chunks = computeWordDiff(oldText, newText);
    for (const WordDiffChunk &ch : chunks) {
        if (ch.text.isEmpty()) continue;
        if (ch.kind == WordDiffChunk::Equal) {
            QDomElement r = dom.createElement(QStringLiteral("w:r"));
            if (!templateRPr.isNull()) r.appendChild(templateRPr.cloneNode(true));
            QDomElement t = dom.createElement(QStringLiteral("w:t"));
            setDrTextPreserve(dom, t, ch.text);
            r.appendChild(t);
            pEl.appendChild(r);
        } else if (ch.kind == WordDiffChunk::Delete) {
            const QString idStr = QString::number(idAlloc.nextRevisionId());
            QDomElement del = dom.createElement(QStringLiteral("w:del"));
            del.setAttribute(QStringLiteral("w:id"), idStr);
            del.setAttribute(QStringLiteral("w:author"), author);
            del.setAttribute(QStringLiteral("w:date"), dateIso);
            QDomElement r = dom.createElement(QStringLiteral("w:r"));
            if (!templateRPr.isNull()) r.appendChild(templateRPr.cloneNode(true));
            QDomElement dt = dom.createElement(QStringLiteral("w:delText"));
            setDrTextPreserve(dom, dt, ch.text);
            r.appendChild(dt);
            del.appendChild(r);
            pEl.appendChild(del);
            createdRevIdsOut.append(idStr);
            ++delCountOut;
        } else {
            const QString idStr = QString::number(idAlloc.nextRevisionId());
            QDomElement ins = dom.createElement(QStringLiteral("w:ins"));
            ins.setAttribute(QStringLiteral("w:id"), idStr);
            ins.setAttribute(QStringLiteral("w:author"), author);
            ins.setAttribute(QStringLiteral("w:date"), dateIso);
            QDomElement r = dom.createElement(QStringLiteral("w:r"));
            if (!templateRPr.isNull()) r.appendChild(templateRPr.cloneNode(true));
            QDomElement t = dom.createElement(QStringLiteral("w:t"));
            setDrTextPreserve(dom, t, ch.text);
            r.appendChild(t);
            ins.appendChild(r);
            pEl.appendChild(ins);
            createdRevIdsOut.append(idStr);
            ++insCountOut;
        }
    }
}

QDomElement buildInsertedParagraph(QDomDocument &dom,
                                   const QDomElement &templateNewPara,
                                   const QString &text,
                                   const QString &author,
                                   const QString &dateIso,
                                   AiOoxmlIdAllocator &idAlloc,
                                   QStringList &createdRevIdsOut,
                                   int &insCountOut)
{
    QDomElement newP = dom.createElement(QStringLiteral("w:p"));
    for (QDomElement ch = templateNewPara.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (drLocalTag(ch) == QLatin1String("pPr")) {
            newP.appendChild(ch.cloneNode(true));
            break;
        }
    }
    const QDomElement templateRPr = firstDirectRunRPrClone(templateNewPara);
    const QString idStr = QString::number(idAlloc.nextRevisionId());
    QDomElement ins = dom.createElement(QStringLiteral("w:ins"));
    ins.setAttribute(QStringLiteral("w:id"), idStr);
    ins.setAttribute(QStringLiteral("w:author"), author);
    ins.setAttribute(QStringLiteral("w:date"), dateIso);
    QDomElement r = dom.createElement(QStringLiteral("w:r"));
    if (!templateRPr.isNull()) r.appendChild(templateRPr.cloneNode(true));
    QDomElement t = dom.createElement(QStringLiteral("w:t"));
    setDrTextPreserve(dom, t, text);
    r.appendChild(t);
    ins.appendChild(r);
    newP.appendChild(ins);
    createdRevIdsOut.append(idStr);
    ++insCountOut;
    return newP;
}

bool ensureContentTypesOverrideDr(QDomDocument &ctDom, const QString &partName, const QString &contentType)
{
    QDomElement root = ctDom.documentElement();
    if (root.isNull()) return false;
    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (drLocalTag(ch) == QLatin1String("Override") &&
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

bool ensureDocRelDr(QDomDocument &relsDom, const QString &relType, const QString &target)
{
    QDomElement root = relsDom.documentElement();
    if (root.isNull()) return false;
    int maxId = 0;
    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (drLocalTag(ch) != QLatin1String("Relationship")) continue;
        if (ch.attribute(QStringLiteral("Type")) == relType) return false;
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

struct TablePlanItem {
    enum Kind { MatchModify = 0, InsertRow, DeleteRow };
    Kind kind = MatchModify;
    int oldRowIdx = -1;
    int newRowIdx = -1;
};

struct BlockAction {
    enum Kind {
        ModifiedParagraph = 0,
        ModifiedTable,
        DeletedParagraph,
        InsertedParagraph,
        MovedParagraphSourceDel,
        MovedParagraphDestIns,
        Incomparable
    };
    Kind kind = ModifiedParagraph;
    int oldBlockIdx = -1;
    int newBlockIdx = -1;
    int anchorOldBlockIdx = -1; // insert before this old block index (or before sectPr if < 0)
    QList<TablePlanItem> tablePlan;
    QString incomparableReason;
};

bool analyzeDiffAndPlan(const AiWordDocumentModel &oldModel,
                        const AiWordDocumentModel &newModel,
                        const QList<DomBlockInfo> &oldBlocks,
                        const QList<DomBlockInfo> &newBlocks,
                        AiWordDiffReport &reportOut,
                        QList<BlockAction> &actionsOut)
{
    actionsOut.clear();
    reportOut.identical = false;
    reportOut.redlineSupported = true;

    if (!oldModel.trackedChanges.isEmpty() || !newModel.trackedChanges.isEmpty()) {
        AiWordDiffItem item;
        item.kind = QStringLiteral("incomparable");
        item.partPath = QStringLiteral("word/document.xml");
        item.incomparable = true;
        item.incomparableReason = QStringLiteral("source_has_unresolved_tracked_changes");
        item.detail = QStringLiteral("Исходные документы содержат неразобранные отслеживаемые правки; redline остановлен до устранения конфликта.");
        reportOut.incomparableItems.append(item);
        reportOut.redlineSupported = false;
    }

    if (!oldModel.unsupportedFeatures.isEmpty() || !newModel.unsupportedFeatures.isEmpty()) {
        AiWordDiffItem item;
        item.kind = QStringLiteral("incomparable");
        item.partPath = QStringLiteral("word/document.xml");
        item.incomparable = true;
        item.incomparableReason = QStringLiteral("unsupported_parts_present");
        item.detail = QStringLiteral("Обнаружены неподдерживаемые части OOXML в сравниваемых документах.");
        reportOut.incomparableItems.append(item);
        reportOut.warnings.append(item.detail);
    }

    const QList<QPair<int, int>> anchors = computeWeightedLcsAnchors(oldBlocks, newBlocks);

    // Check anchored pairs for formatting changes even when text matches
    for (const auto &anch : anchors) {
        const DomBlockInfo &ob = oldBlocks.at(anch.first);
        const DomBlockInfo &nb = newBlocks.at(anch.second);
        if (!ob.isTable && ob.formatSig != nb.formatSig) {
            AiWordDiffItem fmt;
            fmt.kind = QStringLiteral("formatting_changed");
            fmt.partPath = QStringLiteral("word/document.xml");
            fmt.oldBlockPath = ob.blockPath;
            fmt.newBlockPath = nb.blockPath;
            fmt.oldIndex = ob.index;
            fmt.newIndex = nb.index;
            fmt.oldText = ob.plainText;
            fmt.newText = nb.plainText;
            fmt.detail = QStringLiteral("old=%1 | new=%2").arg(ob.formatSig, nb.formatSig);
            reportOut.changes.append(fmt);
        }
    }

    // Collect unmatched blocks
    QSet<int> anchoredOld;
    QSet<int> anchoredNew;
    for (const auto &a : anchors) {
        anchoredOld.insert(a.first);
        anchoredNew.insert(a.second);
    }

    // Detect moved blocks across unmatched indices (exact key match)
    QHash<int, int> moveOldToNew;
    QHash<int, int> moveNewToOld;
    for (int oi = 0; oi < oldBlocks.size(); ++oi) {
        if (anchoredOld.contains(oi)) continue;
        for (int nj = 0; nj < newBlocks.size(); ++nj) {
            if (anchoredNew.contains(nj) || moveNewToOld.contains(nj)) continue;
            if (oldBlocks.at(oi).exactMatchKey == newBlocks.at(nj).exactMatchKey) {
                moveOldToNew.insert(oi, nj);
                moveNewToOld.insert(nj, oi);

                AiWordDiffItem mv;
                mv.kind = QStringLiteral("block_moved");
                mv.partPath = QStringLiteral("word/document.xml");
                mv.oldBlockPath = oldBlocks.at(oi).blockPath;
                mv.newBlockPath = newBlocks.at(nj).blockPath;
                mv.oldIndex = oi;
                mv.newIndex = nj;
                mv.oldText = oldBlocks.at(oi).plainText;
                mv.newText = newBlocks.at(nj).plainText;
                mv.detail = oldBlocks.at(oi).isTable ? QStringLiteral("table_moved") : QStringLiteral("paragraph_moved");
                reportOut.changes.append(mv);

                if (oldBlocks.at(oi).isTable) {
                    AiWordDiffItem inc;
                    inc.kind = QStringLiteral("incomparable");
                    inc.partPath = QStringLiteral("word/document.xml");
                    inc.oldBlockPath = mv.oldBlockPath;
                    inc.newBlockPath = mv.newBlockPath;
                    inc.incomparable = true;
                    inc.incomparableReason = QStringLiteral("moved_table_redline_unsupported");
                    reportOut.incomparableItems.append(inc);
                    reportOut.redlineSupported = false;
                } else {
                    BlockAction delAct;
                    delAct.kind = BlockAction::MovedParagraphSourceDel;
                    delAct.oldBlockIdx = oi;
                    actionsOut.append(delAct);

                    BlockAction insAct;
                    insAct.kind = BlockAction::MovedParagraphDestIns;
                    insAct.newBlockIdx = nj;
                    // Anchor new insertion before the next anchored old block covering newBlocks[nj]
                    int nextOldAnchor = -1;
                    for (const auto &a : anchors) {
                        if (a.second > nj) {
                            nextOldAnchor = a.first;
                            break;
                        }
                    }
                    insAct.anchorOldBlockIdx = nextOldAnchor;
                    actionsOut.append(insAct);
                }
                break;
            }
        }
    }

    // Walk segments between anchors for modified/inserted/deleted blocks
    QList<QPair<int, int>> sentinels = anchors;
    sentinels.append({oldBlocks.size(), newBlocks.size()});

    int prevO = 0;
    int prevN = 0;
    for (const auto &a : sentinels) {
        QList<int> segOld;
        for (int oi = prevO; oi < a.first; ++oi) {
            if (!moveOldToNew.contains(oi)) segOld.append(oi);
        }
        QList<int> segNew;
        for (int nj = prevN; nj < a.second; ++nj) {
            if (!moveNewToOld.contains(nj)) segNew.append(nj);
        }

        const int common = qMin(segOld.size(), segNew.size());
        for (int k = 0; k < common; ++k) {
            const int oi = segOld.at(k);
            const int nj = segNew.at(k);
            const DomBlockInfo &ob = oldBlocks.at(oi);
            const DomBlockInfo &nb = newBlocks.at(nj);

            if (!ob.isTable && !nb.isTable) {
                AiWordDiffItem ch;
                ch.kind = (ob.plainText == nb.plainText) ? QStringLiteral("formatting_changed")
                                                          : QStringLiteral("paragraph_modified");
                ch.partPath = QStringLiteral("word/document.xml");
                ch.oldBlockPath = ob.blockPath;
                ch.newBlockPath = nb.blockPath;
                ch.oldIndex = oi;
                ch.newIndex = nj;
                ch.oldText = ob.plainText;
                ch.newText = nb.plainText;
                if (ob.formatSig != nb.formatSig) {
                    ch.detail = QStringLiteral("formatting:%1->%2").arg(ob.formatSig, nb.formatSig);
                }
                reportOut.changes.append(ch);

                if (ob.plainText != nb.plainText) {
                    BlockAction ba;
                    ba.kind = BlockAction::ModifiedParagraph;
                    ba.oldBlockIdx = oi;
                    ba.newBlockIdx = nj;
                    actionsOut.append(ba);
                }
            } else if (ob.isTable && nb.isTable) {
                // Compare tables row-by-row if row counts are compatible
                bool tableRedlinable = true;
                for (const DomRowInfo &dr : ob.rows) {
                    for (const DomCellInfo &dc : dr.cells) {
                        if (dc.hasNestedTable || dc.gridSpan > 1) tableRedlinable = false;
                    }
                }
                for (const DomRowInfo &dr : nb.rows) {
                    for (const DomCellInfo &dc : dr.cells) {
                        if (dc.hasNestedTable || dc.gridSpan > 1) tableRedlinable = false;
                    }
                }
                if (!tableRedlinable || ob.rows.size() != nb.rows.size()) {
                    AiWordDiffItem inc;
                    inc.kind = QStringLiteral("incomparable");
                    inc.partPath = QStringLiteral("word/document.xml");
                    inc.oldBlockPath = ob.blockPath;
                    inc.newBlockPath = nb.blockPath;
                    inc.oldIndex = oi;
                    inc.newIndex = nj;
                    inc.incomparable = true;
                    inc.incomparableReason = QStringLiteral("table_structure_changed");
                    reportOut.incomparableItems.append(inc);
                    reportOut.redlineSupported = false;
                } else {
                    BlockAction ba;
                    ba.kind = BlockAction::ModifiedTable;
                    ba.oldBlockIdx = oi;
                    ba.newBlockIdx = nj;
                    for (int r = 0; r < ob.rows.size(); ++r) {
                        const DomRowInfo &orow = ob.rows.at(r);
                        const DomRowInfo &nrow = nb.rows.at(r);
                        if (orow.cells.size() != nrow.cells.size()) {
                            AiWordDiffItem inc;
                            inc.kind = QStringLiteral("incomparable");
                            inc.partPath = QStringLiteral("word/document.xml");
                            inc.oldBlockPath = ob.blockPath;
                            inc.newBlockPath = nb.blockPath;
                            inc.incomparable = true;
                            inc.incomparableReason = QStringLiteral("table_row_col_mismatch");
                            reportOut.incomparableItems.append(inc);
                            reportOut.redlineSupported = false;
                            break;
                        }
                        for (int c = 0; c < orow.cells.size(); ++c) {
                            const DomCellInfo &oc = orow.cells.at(c);
                            const DomCellInfo &nc = nrow.cells.at(c);
                            if (oc.plainText != nc.plainText || oc.formatSig != nc.formatSig) {
                                AiWordDiffItem ci;
                                ci.kind = (oc.plainText != nc.plainText)
                                              ? QStringLiteral("table_cell_modified")
                                              : QStringLiteral("formatting_changed");
                                ci.partPath = QStringLiteral("word/document.xml");
                                ci.oldBlockPath = QStringLiteral("%1/tr[%2]/tc[%3]").arg(ob.blockPath).arg(r).arg(c);
                                ci.newBlockPath = QStringLiteral("%1/tr[%2]/tc[%3]").arg(nb.blockPath).arg(r).arg(c);
                                ci.oldIndex = oi;
                                ci.newIndex = nj;
                                ci.oldText = oc.plainText;
                                ci.newText = nc.plainText;
                                ci.detail = QStringLiteral("row=%1,col=%2").arg(r).arg(c);
                                reportOut.changes.append(ci);
                            }
                        }
                        ba.tablePlan.append(TablePlanItem{TablePlanItem::MatchModify, r, r});
                    }
                    actionsOut.append(ba);
                }
            } else {
                AiWordDiffItem inc;
                inc.kind = QStringLiteral("incomparable");
                inc.partPath = QStringLiteral("word/document.xml");
                inc.oldBlockPath = ob.blockPath;
                inc.newBlockPath = nb.blockPath;
                inc.incomparable = true;
                inc.incomparableReason = QStringLiteral("block_kind_mismatch_paragraph_vs_table");
                reportOut.incomparableItems.append(inc);
                reportOut.redlineSupported = false;
            }
        }

        for (int k = common; k < segOld.size(); ++k) {
            const int oi = segOld.at(k);
            const DomBlockInfo &ob = oldBlocks.at(oi);
            AiWordDiffItem ch;
            ch.kind = ob.isTable ? QStringLiteral("incomparable") : QStringLiteral("paragraph_deleted");
            ch.partPath = QStringLiteral("word/document.xml");
            ch.oldBlockPath = ob.blockPath;
            ch.oldIndex = oi;
            ch.oldText = ob.plainText;
            if (ob.isTable) {
                ch.incomparable = true;
                ch.incomparableReason = QStringLiteral("table_deletion_redline_unsupported");
                reportOut.incomparableItems.append(ch);
                reportOut.redlineSupported = false;
            } else {
                reportOut.changes.append(ch);
                BlockAction ba;
                ba.kind = BlockAction::DeletedParagraph;
                ba.oldBlockIdx = oi;
                actionsOut.append(ba);
            }
        }

        for (int k = common; k < segNew.size(); ++k) {
            const int nj = segNew.at(k);
            const DomBlockInfo &nb = newBlocks.at(nj);
            AiWordDiffItem ch;
            ch.kind = nb.isTable ? QStringLiteral("incomparable") : QStringLiteral("paragraph_inserted");
            ch.partPath = QStringLiteral("word/document.xml");
            ch.newBlockPath = nb.blockPath;
            ch.newIndex = nj;
            ch.newText = nb.plainText;
            if (nb.isTable) {
                ch.incomparable = true;
                ch.incomparableReason = QStringLiteral("table_insertion_redline_unsupported");
                reportOut.incomparableItems.append(ch);
                reportOut.redlineSupported = false;
            } else {
                reportOut.changes.append(ch);
                BlockAction ba;
                ba.kind = BlockAction::InsertedParagraph;
                ba.newBlockIdx = nj;
                ba.anchorOldBlockIdx = (a.first < oldBlocks.size()) ? a.first : -1;
                actionsOut.append(ba);
            }
        }

        prevO = a.first + 1;
        prevN = a.second + 1;
    }

    reportOut.identical = reportOut.changes.isEmpty() && reportOut.incomparableItems.isEmpty();
    return true;
}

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
    if (AiToolCancellation::isCancelled()) {
        reportOut.error = QStringLiteral("Сравнение документов отменено пользователем.");
        if (errOut) *errOut = reportOut.error;
        return false;
    }

    AiOoxmlPackage oldPkg, newPkg;
    QString err;
    if (!oldPkg.open(oldDocxPath, AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
        reportOut.error = err;
        if (errOut) *errOut = err;
        return false;
    }
    if (!newPkg.open(newDocxPath, AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
        reportOut.error = err;
        if (errOut) *errOut = err;
        return false;
    }

    AiWordDocumentModel oldModel, newModel;
    if (!AiWordDocumentModel::loadFromPackage(oldPkg, oldModel, &err)) {
        reportOut.error = err;
        if (errOut) *errOut = err;
        return false;
    }
    if (!AiWordDocumentModel::loadFromPackage(newPkg, newModel, &err)) {
        reportOut.error = err;
        if (errOut) *errOut = err;
        return false;
    }

    reportOut.oldRevisionSha256 = oldModel.revisionSha256;
    reportOut.newRevisionSha256 = newModel.revisionSha256;

    QDomDocument oldDom, newDom;
    if (!parseDrDomStrict(oldPkg.partBytes(QStringLiteral("word/document.xml")), oldDom, &err) ||
        !parseDrDomStrict(newPkg.partBytes(QStringLiteral("word/document.xml")), newDom, &err)) {
        reportOut.error = err;
        if (errOut) *errOut = err;
        return false;
    }

    QDomElement oldBody = oldDom.documentElement().firstChildElement();
    while (!oldBody.isNull() && drLocalTag(oldBody) != QLatin1String("body")) oldBody = oldBody.nextSiblingElement();
    QDomElement newBody = newDom.documentElement().firstChildElement();
    while (!newBody.isNull() && drLocalTag(newBody) != QLatin1String("body")) newBody = newBody.nextSiblingElement();

    const QList<DomBlockInfo> oldBlocks = extractBodyBlocks(oldBody);
    const QList<DomBlockInfo> newBlocks = extractBodyBlocks(newBody);

    QList<BlockAction> unusedActions;
    analyzeDiffAndPlan(oldModel, newModel, oldBlocks, newBlocks, reportOut, unusedActions);
    reportOut.ok = true;
    return true;
}

bool AiWordDiffRedlineEngine::generateRedlineDocx(const AiWordRedlineRequest &req,
                                                    AiWordRedlineResult &resOut)
{
    resOut = AiWordRedlineResult{};
    resOut.outputPath = req.outputRedlinePath;

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Генерация redline отменена пользователем.");
        return false;
    }

    AiOoxmlPackage oldPkg, newPkg;
    QString err;
    if (!oldPkg.open(req.oldDocxPath, AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
        resOut.error = err;
        return false;
    }
    if (!newPkg.open(req.newDocxPath, AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
        resOut.error = err;
        return false;
    }
    if (oldPkg.audit().hasDigitalSignatures && !req.allowDropSignatures) {
        resOut.error = QStringLiteral("Исходный документ содержит цифровую подпись; redline запрещён без allowDropSignatures.");
        return false;
    }

    AiWordDocumentModel oldModel, newModel;
    if (!AiWordDocumentModel::loadFromPackage(oldPkg, oldModel, &err) ||
        !AiWordDocumentModel::loadFromPackage(newPkg, newModel, &err)) {
        resOut.error = err;
        return false;
    }

    resOut.diffReport.oldRevisionSha256 = oldModel.revisionSha256;
    resOut.diffReport.newRevisionSha256 = newModel.revisionSha256;

    QDomDocument oldDom, newDom;
    if (!parseDrDomStrict(oldPkg.partBytes(QStringLiteral("word/document.xml")), oldDom, &err) ||
        !parseDrDomStrict(newPkg.partBytes(QStringLiteral("word/document.xml")), newDom, &err)) {
        resOut.error = err;
        return false;
    }

    QDomElement oldBody = oldDom.documentElement().firstChildElement();
    while (!oldBody.isNull() && drLocalTag(oldBody) != QLatin1String("body")) oldBody = oldBody.nextSiblingElement();
    QDomElement newBody = newDom.documentElement().firstChildElement();
    while (!newBody.isNull() && drLocalTag(newBody) != QLatin1String("body")) newBody = newBody.nextSiblingElement();

    QList<DomBlockInfo> oldBlocks = extractBodyBlocks(oldBody);
    const QList<DomBlockInfo> newBlocks = extractBodyBlocks(newBody);

    QList<BlockAction> actions;
    analyzeDiffAndPlan(oldModel, newModel, oldBlocks, newBlocks, resOut.diffReport, actions);
    resOut.diffReport.ok = true;

    if (!resOut.diffReport.redlineSupported ||
        (req.rejectIfSourceHasUnresolvedRevisions && !resOut.diffReport.incomparableItems.isEmpty())) {
        resOut.error = !resOut.diffReport.incomparableItems.isEmpty()
                           ? resOut.diffReport.incomparableItems.first().incomparableReason
                           : QStringLiteral("Документ содержит несопоставимые изменения для генерации redline.");
        return false;
    }

    AiOoxmlIdAllocator idAlloc;
    idAlloc.scanPackage(oldPkg);

    const QString author = req.author.trimmed().isEmpty() ? QStringLiteral("AiCore") : req.author.trimmed();
    const QString dateIso = req.dateIso.trimmed().isEmpty()
                                ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                                : req.dateIso.trimmed();

    QDomElement sectPrEl;
    for (QDomElement ch = oldBody.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (drLocalTag(ch) == QLatin1String("sectPr")) {
            sectPrEl = ch;
            break;
        }
    }

    // Apply in-place actions on oldDom body using pre-captured block element handles
    for (const BlockAction &act : actions) {
        switch (act.kind) {
        case BlockAction::ModifiedParagraph: {
            QDomElement pEl = oldBlocks[act.oldBlockIdx].el;
            rewriteParagraphWithWordDiff(oldDom,
                                         pEl,
                                         oldBlocks.at(act.oldBlockIdx).plainText,
                                         newBlocks.at(act.newBlockIdx).plainText,
                                         author,
                                         dateIso,
                                         idAlloc,
                                         resOut.createdRevisionIds,
                                         resOut.totalInsertions,
                                         resOut.totalDeletions);
            break;
        }
        case BlockAction::DeletedParagraph:
        case BlockAction::MovedParagraphSourceDel: {
            QDomElement pEl = oldBlocks[act.oldBlockIdx].el;
            rewriteParagraphWithWordDiff(oldDom,
                                         pEl,
                                         oldBlocks.at(act.oldBlockIdx).plainText,
                                         QString(),
                                         author,
                                         dateIso,
                                         idAlloc,
                                         resOut.createdRevisionIds,
                                         resOut.totalInsertions,
                                         resOut.totalDeletions);
            break;
        }
        case BlockAction::InsertedParagraph:
        case BlockAction::MovedParagraphDestIns: {
            const DomBlockInfo &nb = newBlocks.at(act.newBlockIdx);
            QDomElement insP = buildInsertedParagraph(oldDom,
                                                      nb.el,
                                                      nb.plainText,
                                                      author,
                                                      dateIso,
                                                      idAlloc,
                                                      resOut.createdRevisionIds,
                                                      resOut.totalInsertions);
            if (act.anchorOldBlockIdx >= 0 && act.anchorOldBlockIdx < oldBlocks.size()) {
                oldBody.insertBefore(insP, oldBlocks.at(act.anchorOldBlockIdx).el);
            } else if (!sectPrEl.isNull()) {
                oldBody.insertBefore(insP, sectPrEl);
            } else {
                oldBody.appendChild(insP);
            }
            break;
        }
        case BlockAction::ModifiedTable: {
            const DomBlockInfo &ob = oldBlocks.at(act.oldBlockIdx);
            const DomBlockInfo &nb = newBlocks.at(act.newBlockIdx);
            for (const TablePlanItem &tp : act.tablePlan) {
                if (tp.kind != TablePlanItem::MatchModify) continue;
                const DomRowInfo &orow = ob.rows.at(tp.oldRowIdx);
                const DomRowInfo &nrow = nb.rows.at(tp.newRowIdx);
                for (int c = 0; c < orow.cells.size(); ++c) {
                    const DomCellInfo &oc = orow.cells.at(c);
                    const DomCellInfo &nc = nrow.cells.at(c);
                    if (oc.plainText == nc.plainText) continue;
                    QDomElement pEl = oc.firstParaEl;
                    if (pEl.isNull()) {
                        pEl = oldDom.createElement(QStringLiteral("w:p"));
                        QDomElement tc = oc.tcEl;
                        tc.appendChild(pEl);
                    }
                    rewriteParagraphWithWordDiff(oldDom,
                                                 pEl,
                                                 oc.plainText,
                                                 nc.plainText,
                                                 author,
                                                 dateIso,
                                                 idAlloc,
                                                 resOut.createdRevisionIds,
                                                 resOut.totalInsertions,
                                                 resOut.totalDeletions);
                }
            }
            break;
        }
        case BlockAction::Incomparable:
            break;
        }
    }

    // Ensure word/settings.xml has <w:trackRevisions/>
    QSet<QString> dirtyParts{QStringLiteral("word/document.xml")};
    QHash<QString, QByteArray> modifiedParts;
    modifiedParts.insert(QStringLiteral("word/document.xml"), serializeDrDomUtf8(oldDom));

    QDomDocument settingsDom;
    if (oldPkg.hasPart(QStringLiteral("word/settings.xml"))) {
        parseDrDomStrict(oldPkg.partBytes(QStringLiteral("word/settings.xml")), settingsDom, nullptr);
    }
    if (settingsDom.documentElement().isNull()) {
        parseDrDomStrict(QByteArray("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                    "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>"),
                         settingsDom, nullptr);
    }
    QDomElement sRoot = settingsDom.documentElement();
    bool hasTr = false;
    for (QDomElement ch = sRoot.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (drLocalTag(ch) == QLatin1String("trackRevisions")) {
            hasTr = true;
            break;
        }
    }
    if (!hasTr || !oldPkg.hasPart(QStringLiteral("word/settings.xml"))) {
        if (!hasTr) sRoot.appendChild(settingsDom.createElement(QStringLiteral("w:trackRevisions")));
        dirtyParts.insert(QStringLiteral("word/settings.xml"));
        modifiedParts.insert(QStringLiteral("word/settings.xml"), serializeDrDomUtf8(settingsDom));
    }

    QDomDocument ctDom;
    if (parseDrDomStrict(oldPkg.partBytes(QStringLiteral("[Content_Types].xml")), ctDom, nullptr)) {
        if (ensureContentTypesOverrideDr(
                ctDom, QStringLiteral("/word/settings.xml"),
                QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml"))) {
            dirtyParts.insert(QStringLiteral("[Content_Types].xml"));
            modifiedParts.insert(QStringLiteral("[Content_Types].xml"), serializeDrDomUtf8(ctDom));
        }
    }
    QDomDocument relsDom;
    if (oldPkg.hasPart(QStringLiteral("word/_rels/document.xml.rels")) &&
        parseDrDomStrict(oldPkg.partBytes(QStringLiteral("word/_rels/document.xml.rels")), relsDom, nullptr)) {
        if (ensureDocRelDr(relsDom,
                           QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings"),
                           QStringLiteral("settings.xml"))) {
            dirtyParts.insert(QStringLiteral("word/_rels/document.xml.rels"));
            modifiedParts.insert(QStringLiteral("word/_rels/document.xml.rels"), serializeDrDomUtf8(relsDom));
        }
    }

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Генерация redline отменена пользователем перед записью.");
        return false;
    }

    if (!oldPkg.commitDraftToFile(req.outputRedlinePath,
                                  modifiedParts,
                                  dirtyParts,
                                  {},
                                  req.allowDropSignatures,
                                  req.overwriteDest,
                                  resOut.commitReport)) {
        resOut.error = resOut.commitReport.error.isEmpty()
                           ? QStringLiteral("Не удалось записать redline DOCX.")
                           : resOut.commitReport.error;
        return false;
    }

    resOut.ok = true;
    return true;
}
