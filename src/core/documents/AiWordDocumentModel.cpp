#include "AiWordDocumentModel.h"
#include "AiOoxmlPackage.h"

#include "AiToolCancellation.h"
#include "AiWordReadableText.h"
#include "AiWordTextOps.h"

#include <QDomDocument>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <functional>

namespace {

QString localTag(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString tag = el.tagName();
    const int colon = tag.indexOf(QLatin1Char(':'));
    return colon >= 0 ? tag.mid(colon + 1) : tag;
}

QString attrByLocal(const QDomElement &el, const QString &localName)
{
    if (el.isNull()) return {};
    const QDomNamedNodeMap attrs = el.attributes();
    for (int i = 0; i < attrs.count(); ++i) {
        const QDomAttr attr = attrs.item(i).toAttr();
        const QString name = attr.name();
        const int colon = name.indexOf(QLatin1Char(':'));
        const QString attrLocal = (colon >= 0) ? name.mid(colon + 1) : name;
        if (attrLocal == localName) {
            return attr.value();
        }
    }
    return {};
}

QDomElement firstChildByLocal(const QDomElement &parent, const QString &localName)
{
    for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (localTag(ch) == localName) {
            return ch;
        }
    }
    return {};
}

QList<QDomElement> directChildrenByLocal(const QDomElement &parent, const QString &localName)
{
    QList<QDomElement> out;
    for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (localTag(ch) == localName) {
            out.append(ch);
        }
    }
    return out;
}

bool containsNonWhitespaceTextDeep(const QDomElement &el)
{
    const QString tag = localTag(el);
    if (tag == QLatin1String("t") || tag == QLatin1String("delText") ||
        tag == QLatin1String("drawing") || tag == QLatin1String("pict")) {
        if (tag == QLatin1String("drawing") || tag == QLatin1String("pict")) {
            return true;
        }
        if (!el.text().isEmpty()) return true;
    }
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (containsNonWhitespaceTextDeep(ch)) return true;
    }
    return false;
}

// Resolve at most ONE branch of <mc:AlternateContent>: prefer <mc:Choice> when available,
// otherwise <mc:Fallback>. Never read both branches (prevents caption duplication).
QDomElement selectSingleAlternateBranch(const QDomElement &altEl)
{
    QDomElement fallback;
    QDomElement firstChoice;
    for (QDomElement ch = altEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = localTag(ch);
        if (lt == QLatin1String("Choice")) {
            if (firstChoice.isNull()) firstChoice = ch;
            if (containsNonWhitespaceTextDeep(ch)) return ch;
        } else if (lt == QLatin1String("Fallback") && fallback.isNull()) {
            fallback = ch;
        }
    }
    return !firstChoice.isNull() ? firstChoice : fallback;
}

void parseStylesXml(const QByteArray &bytes,
                    QHash<QString, int> &levelsByStyleId,
                    QHash<int, QString> &styleIdByLevel)
{
    if (bytes.isEmpty()) return;
    QDomDocument sdom;
    if (!AiOoxmlPackage::setDomContentPreserveSpaces(sdom, bytes)) {
        return;
    }

    static const QRegularExpression reName(QStringLiteral("^(?:heading|заголовок)\\s*(\\d)$"),
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reId(QStringLiteral("^(?:Heading|Заголовок)\\s*(\\d)$"),
                                         QRegularExpression::CaseInsensitiveOption);

    const QDomElement root = sdom.documentElement();
    for (const QDomElement &st : directChildrenByLocal(root, QStringLiteral("style"))) {
        if (attrByLocal(st, QStringLiteral("type")) != QLatin1String("paragraph")) continue;
        const QString styleId = attrByLocal(st, QStringLiteral("styleId")).trimmed();
        if (styleId.isEmpty()) continue;

        int lvl = 0;
        const QDomElement nameEl = firstChildByLocal(st, QStringLiteral("name"));
        if (!nameEl.isNull()) {
            const auto mn = reName.match(attrByLocal(nameEl, QStringLiteral("val")).trimmed());
            if (mn.hasMatch()) lvl = qBound(1, mn.captured(1).toInt(), 6);
        }
        if (lvl == 0) {
            const auto mi = reId.match(styleId);
            if (mi.hasMatch()) lvl = qBound(1, mi.captured(1).toInt(), 6);
        }
        if (lvl == 0) {
            const QDomElement pPr = firstChildByLocal(st, QStringLiteral("pPr"));
            const QDomElement outLvl = firstChildByLocal(pPr, QStringLiteral("outlineLvl"));
            if (!outLvl.isNull()) {
                bool ok = false;
                const int ov = attrByLocal(outLvl, QStringLiteral("val")).toInt(&ok);
                if (ok && ov >= 0 && ov <= 5) lvl = ov + 1;
            }
        }
        if (lvl > 0) {
            levelsByStyleId.insert(styleId, lvl);
            if (!styleIdByLevel.contains(lvl)) {
                styleIdByLevel.insert(lvl, styleId);
            }
        }
    }
}

int detectParagraphHeadingLevel(const QDomElement &pElem,
                                const QString &plainText,
                                const QHash<QString, int> &styleLevels,
                                QString &styleIdOut,
                                bool &hasSectionBreakOut)
{
    styleIdOut.clear();
    hasSectionBreakOut = false;

    const QDomElement pPr = firstChildByLocal(pElem, QStringLiteral("pPr"));
    if (!pPr.isNull()) {
        if (!firstChildByLocal(pPr, QStringLiteral("sectPr")).isNull()) {
            hasSectionBreakOut = true;
        }
        const QDomElement pStyle = firstChildByLocal(pPr, QStringLiteral("pStyle"));
        if (!pStyle.isNull()) {
            styleIdOut = attrByLocal(pStyle, QStringLiteral("val")).trimmed();
            if (styleLevels.contains(styleIdOut)) {
                return styleLevels.value(styleIdOut);
            }
            static const QRegularExpression reStyle(QStringLiteral("^(?:Heading|Заголовок|Title)\\s*(\\d)?$"),
                                                    QRegularExpression::CaseInsensitiveOption);
            const auto m = reStyle.match(styleIdOut);
            if (m.hasMatch()) {
                return m.captured(1).isEmpty() ? 1 : qBound(1, m.captured(1).toInt(), 6);
            }
        }
        const QDomElement outLvl = firstChildByLocal(pPr, QStringLiteral("outlineLvl"));
        if (!outLvl.isNull()) {
            bool ok = false;
            const int ov = attrByLocal(outLvl, QStringLiteral("val")).toInt(&ok);
            if (ok && ov >= 0 && ov <= 5) return ov + 1;
        }
    }

    const QString trimmed = plainText.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 140 || trimmed.endsWith(QLatin1Char('.'))) {
        return 0;
    }

    bool hasBold = false;
    for (QDomElement ch = pElem.firstChildElement(); !ch.isNull() && !hasBold; ch = ch.nextSiblingElement()) {
        if (localTag(ch) == QLatin1String("r")) {
            const QDomElement rPr = firstChildByLocal(ch, QStringLiteral("rPr"));
            if (!rPr.isNull() && !firstChildByLocal(rPr, QStringLiteral("b")).isNull()) {
                hasBold = true;
            }
        }
    }
    if (!hasBold) return 0;

    static const QRegularExpression reNum3(QStringLiteral("^\\d+\\.\\d+\\.\\d+\\.?\\s+\\S"));
    static const QRegularExpression reNum2(QStringLiteral("^\\d+\\.\\d+\\.?\\s+\\S"));
    static const QRegularExpression reNum1(QStringLiteral("^\\d+\\.\\s+\\S"));
    if (reNum3.match(trimmed).hasMatch()) return 3;
    if (reNum2.match(trimmed).hasMatch()) return 2;
    if (reNum1.match(trimmed).hasMatch()) return 1;
    if (!pPr.isNull()) {
        const QDomElement jc = firstChildByLocal(pPr, QStringLiteral("jc"));
        if (attrByLocal(jc, QStringLiteral("val")) == QLatin1String("center") && trimmed.size() <= 90) {
            return 1;
        }
    }
    return 0;
}

struct ParseState;

/// Look of a text piece that changes its meaning.
struct TextLook { int vert = 0; bool hidden = false; bool symbolFont = false; };

struct ParagraphWalkContext {
    ParseState *st = nullptr;
    TextLook look;
    QList<QPair<QString, TextLook>> seen; // readable pieces, joined when the paragraph ends
    QString revisionSha256;
    QString partPath;
    QString blockPath;
    const QHash<QString, QString> *relsById = nullptr;

    AiWordParagraph para;
    QList<AiWordField> *modelFields = nullptr;
    QList<AiWordTrackedChange> *modelTrackedChanges = nullptr;

    int runCounter = 0;
    bool inField = false;
    bool fieldSeparated = false;
    bool isFieldInstrSimple = false;
    QString curFieldInstr;
    QString curFieldResult;

    QString revKind;
    QString revId;
    QString revAuthor;
    QString revDate;
    QString revTextBuffer;

    QString hyperlinkRelId;
    QString hyperlinkTarget;
};

void addReadable(ParagraphWalkContext &ctx, const QString &txt, const TextLook &look)
{
    if (txt.isEmpty()) return;
    if (!ctx.seen.isEmpty() && ctx.seen.last().second.vert == look.vert && ctx.seen.last().second.hidden == look.hidden) ctx.seen.last().first += txt;
    else ctx.seen.append({txt, look});
}

void finishReadable(ParagraphWalkContext &ctx)
{
    QString out;
    for (const auto &p : std::as_const(ctx.seen)) {
        const QString s = p.second.vert == 0 ? p.first : AiWordXml::raisedText(p.first, p.second.vert > 0);
        if (p.second.hidden && !s.trimmed().isEmpty()) {
            ctx.para.hiddenTexts.append(s.trimmed());
            out += QStringLiteral("[скрытый текст: ") + s + QLatin1Char(']');
        } else {
            out += s;
        }
    }
    ctx.para.readable = out;
}

/// Text boxes of a drawing and the description of its picture.
void readDrawing(const QDomElement &drawing, ParagraphWalkContext &ctx);
TextLook lookOf(const QDomElement &rPr, const ParagraphWalkContext &ctx);
/// Mark that stands for a note in the text; the note gets its number here.
QString noteMark(const QDomElement &ref, const QString &id, bool foot, ParagraphWalkContext &ctx);

void appendVisibleSpan(ParagraphWalkContext &ctx,
                       const QString &kind,
                       const QString &txt,
                       const QString &xmlPath,
                       int runIndex)
{
    AiWordTextSpan sp;
    sp.textStart = ctx.para.text.size();
    sp.textLength = txt.size();
    sp.runIndex = runIndex;
    sp.xmlNodePath = xmlPath;
    sp.kind = !ctx.revKind.isEmpty() && ctx.revKind == QLatin1String("ins")
                  ? QStringLiteral("inserted")
                  : (!ctx.hyperlinkRelId.isEmpty()
                         ? QStringLiteral("hyperlink")
                         : (ctx.inField && ctx.fieldSeparated ? QStringLiteral("field_result") : kind));
    sp.text = txt;
    sp.hyperlinkRelId = ctx.hyperlinkRelId;
    sp.hyperlinkTarget = ctx.hyperlinkTarget;
    sp.revisionId = ctx.revId;
    sp.revisionAuthor = ctx.revAuthor;
    sp.revisionDate = ctx.revDate;

    ctx.para.text += txt;
    ctx.para.spans.append(sp);
    if (kind != QLatin1String("math")) addReadable(ctx, kind == QLatin1String("text") ? AiWordXml::symbolRunText(txt, ctx.look.symbolFont) : txt, ctx.look);

    if (ctx.inField && ctx.fieldSeparated) {
        ctx.curFieldResult += txt;
    }
    if (!ctx.revKind.isEmpty()) {
        ctx.revTextBuffer += txt;
    }
}

void appendDeletedSpan(ParagraphWalkContext &ctx,
                       const QString &txt,
                       const QString &xmlPath,
                       int runIndex)
{
    AiWordTextSpan sp;
    sp.textStart = ctx.para.deletedText.size();
    sp.textLength = txt.size();
    sp.runIndex = runIndex;
    sp.xmlNodePath = xmlPath;
    sp.kind = QStringLiteral("deleted");
    sp.text = txt;
    sp.revisionId = ctx.revId;
    sp.revisionAuthor = ctx.revAuthor;
    sp.revisionDate = ctx.revDate;

    ctx.para.deletedText += txt;
    ctx.para.deletedSpans.append(sp);
    if (!ctx.revKind.isEmpty()) {
        ctx.revTextBuffer += txt;
    }
}

void walkMathElement(const QDomElement &el, ParagraphWalkContext &ctx, const QString &pathPrefix)
{
    int childIdx = 0;
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = localTag(ch);
        const QString cp = QStringLiteral("%1/%2[%3]").arg(pathPrefix, lt).arg(childIdx++);
        if (lt == QLatin1String("t")) {
            const QString t = ch.text();
            if (!t.isEmpty()) {
                appendVisibleSpan(ctx, QStringLiteral("math"), t, cp, -1);
            }
        } else {
            walkMathElement(ch, ctx, cp);
        }
    }
}

void walkParagraphContent(const QDomElement &parentEl, ParagraphWalkContext &ctx, const QString &pathPrefix);

void walkRunChildren(const QDomElement &runEl, ParagraphWalkContext &ctx, const QString &runPath, int runIdx)
{
    int tIdx = 0;
    int dtIdx = 0;
    int instrIdx = 0;
    int symIdx = 0;
    const QDomElement rPr = firstChildByLocal(runEl, QStringLiteral("rPr"));
    if (localTag(runEl) == QLatin1String("r")) ctx.look = lookOf(rPr, ctx);

    for (QDomElement ch = runEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = localTag(ch);
        if (lt == QLatin1String("rPr") || lt == QLatin1String("lastRenderedPageBreak")) {
            continue;
        }
        if (lt == QLatin1String("AlternateContent")) {
            const QDomElement branch = selectSingleAlternateBranch(ch);
            if (!branch.isNull()) {
                walkRunChildren(branch, ctx, QStringLiteral("%1/AlternateContent/%2").arg(runPath, localTag(branch)), runIdx);
            }
            continue;
        }
        if (lt == QLatin1String("fldChar")) {
            const QString fType = attrByLocal(ch, QStringLiteral("fldCharType")).trimmed().toLower();
            if (fType == QLatin1String("begin")) {
                ctx.inField = true;
                ctx.fieldSeparated = false;
                ctx.curFieldInstr.clear();
                ctx.curFieldResult.clear();
            } else if (fType == QLatin1String("separate")) {
                ctx.fieldSeparated = true;
            } else if (fType == QLatin1String("end")) {
                if (ctx.inField && ctx.modelFields) {
                    ctx.modelFields->append(AiWordField{
                        ctx.curFieldInstr.trimmed(),
                        ctx.curFieldResult,
                        true,
                        ctx.partPath,
                        ctx.blockPath
                    });
                }
                static const QRegularExpression link(QStringLiteral("^\\s*HYPERLINK\\s+\"([^\"]+)\""), QRegularExpression::CaseInsensitiveOption);
                const auto lm = link.match(ctx.curFieldInstr);
                if (ctx.inField && lm.hasMatch()) ctx.para.links.append({ctx.curFieldResult, lm.captured(1)});
                ctx.inField = false;
                ctx.fieldSeparated = false;
                ctx.curFieldInstr.clear();
                ctx.curFieldResult.clear();
            }
            continue;
        }
        if (lt == QLatin1String("instrText") || lt == QLatin1String("delInstrText")) {
            Q_UNUSED(instrIdx);
            instrIdx++;
            if (ctx.inField) {
                ctx.curFieldInstr += ch.text();
            }
            continue;
        }
        if (lt == QLatin1String("t")) {
            const QString cp = QStringLiteral("%1/t[%2]").arg(runPath).arg(tIdx++);
            const QString txt = ch.text();
            if (ctx.revKind == QLatin1String("del")) {
                appendDeletedSpan(ctx, txt, cp, runIdx);
            } else {
                appendVisibleSpan(ctx, QStringLiteral("text"), txt, cp, runIdx);
            }
            continue;
        }
        if (lt == QLatin1String("delText")) {
            const QString cp = QStringLiteral("%1/delText[%2]").arg(runPath).arg(dtIdx++);
            appendDeletedSpan(ctx, ch.text(), cp, runIdx);
            continue;
        }
        if (lt == QLatin1String("tab")) {
            const QString cp = QStringLiteral("%1/tab[%2]").arg(runPath).arg(symIdx++);
            if (ctx.revKind != QLatin1String("del")) {
                appendVisibleSpan(ctx, QStringLiteral("tab"), QStringLiteral("\t"), cp, runIdx);
            }
            continue;
        }
        if (lt == QLatin1String("br") || lt == QLatin1String("cr")) {
            const QString brType = attrByLocal(ch, QStringLiteral("type")).trimmed().toLower();
            if (brType == QLatin1String("page")) ctx.para.hasPageBreak = true;
            const QString cp = QStringLiteral("%1/%2[%3]").arg(runPath, lt).arg(symIdx++);
            if (ctx.revKind != QLatin1String("del")) {
                appendVisibleSpan(ctx, QStringLiteral("break"), QStringLiteral("\n"), cp, runIdx);
            }
            continue;
        }
        if (lt == QLatin1String("sym")) {
            if (ctx.revKind != QLatin1String("del")) {
                appendVisibleSpan(ctx, QStringLiteral("symbol"), AiWordXml::symText(ch), QStringLiteral("%1/sym[%2]").arg(runPath).arg(symIdx++), runIdx);
            }
            continue;
        }
        if (lt == QLatin1String("ruby")) {
            const TextLook keep = ctx.look;
            walkParagraphContent(firstChildByLocal(ch, QStringLiteral("rubyBase")), ctx, runPath + QStringLiteral("/ruby/rubyBase"));
            ctx.look = keep;
            continue;
        }
        if (lt == QLatin1String("noBreakHyphen")) {
            const QString cp = QStringLiteral("%1/noBreakHyphen[%2]").arg(runPath).arg(symIdx++);
            if (ctx.revKind != QLatin1String("del")) {
                appendVisibleSpan(ctx, QStringLiteral("hyphen"), QStringLiteral("-"), cp, runIdx);
            }
            continue;
        }
        if (lt == QLatin1String("softHyphen")) {
            const QString cp = QStringLiteral("%1/softHyphen[%2]").arg(runPath).arg(symIdx++);
            if (ctx.revKind != QLatin1String("del")) {
                appendVisibleSpan(ctx, QStringLiteral("hyphen"), QString(QChar(0x00AD)), cp, runIdx);
            }
            continue;
        }
        if (lt == QLatin1String("footnoteReference")) {
            const QString fid = attrByLocal(ch, QStringLiteral("id")).trimmed();
            if (!fid.isEmpty()) ctx.para.footnoteIds.append(fid);
            appendVisibleSpan(ctx, QStringLiteral("footnote_ref"), QString(),
                              QStringLiteral("%1/footnoteReference[%2]").arg(runPath).arg(symIdx++), runIdx);
            if (ctx.revKind != QLatin1String("del")) addReadable(ctx, noteMark(ch, fid, true, ctx), {});
            continue;
        }
        if (lt == QLatin1String("endnoteReference")) {
            const QString eid = attrByLocal(ch, QStringLiteral("id")).trimmed();
            if (!eid.isEmpty()) ctx.para.endnoteIds.append(eid);
            appendVisibleSpan(ctx, QStringLiteral("endnote_ref"), QString(),
                              QStringLiteral("%1/endnoteReference[%2]").arg(runPath).arg(symIdx++), runIdx);
            if (ctx.revKind != QLatin1String("del")) addReadable(ctx, noteMark(ch, eid, false, ctx), {});
            continue;
        }
        if (lt == QLatin1String("drawing") || lt == QLatin1String("pict") || lt == QLatin1String("object")) {
            ctx.para.hasDrawing = true;
            if (ctx.revKind != QLatin1String("del")) readDrawing(ch, ctx);
            continue;
        }
    }
}

void walkParagraphContent(const QDomElement &parentEl, ParagraphWalkContext &ctx, const QString &pathPrefix)
{
    QHash<QString, int> tagCounters;
    for (QDomElement ch = parentEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = localTag(ch);
        if (lt == QLatin1String("pPr") || lt == QLatin1String("proofErr") ||
            lt == QLatin1String("bookmarkEnd") || lt == QLatin1String("commentRangeStart") ||
            lt == QLatin1String("commentRangeEnd")) {
            continue;
        }
        const int idx = tagCounters.value(lt, 0);
        tagCounters.insert(lt, idx + 1);
        const QString curPath = pathPrefix.isEmpty()
                                    ? QStringLiteral("%1[%2]").arg(lt).arg(idx)
                                    : QStringLiteral("%1/%2[%3]").arg(pathPrefix, lt).arg(idx);

        if (lt == QLatin1String("bookmarkStart")) {
            const QString bName = attrByLocal(ch, QStringLiteral("name")).trimmed();
            if (!bName.isEmpty() && !bName.startsWith(QStringLiteral("_GoBack")) &&
                !ctx.para.bookmarkNames.contains(bName)) {
                ctx.para.bookmarkNames.append(bName);
            }
            continue;
        }
        if (lt == QLatin1String("AlternateContent")) {
            const QDomElement branch = selectSingleAlternateBranch(ch);
            if (!branch.isNull()) {
                walkParagraphContent(branch, ctx, QStringLiteral("%1/%2").arg(curPath, localTag(branch)));
            }
            continue;
        }
        if (lt == QLatin1String("r")) {
            const int rIdx = ctx.runCounter++;
            walkRunChildren(ch, ctx, curPath, rIdx);
            continue;
        }
        if (lt == QLatin1String("hyperlink")) {
            const QString prevRelId = ctx.hyperlinkRelId;
            const QString prevTarget = ctx.hyperlinkTarget;
            ctx.hyperlinkRelId = attrByLocal(ch, QStringLiteral("id")).trimmed();
            if (ctx.relsById && !ctx.hyperlinkRelId.isEmpty()) {
                ctx.hyperlinkTarget = ctx.relsById->value(ctx.hyperlinkRelId);
            } else {
                ctx.hyperlinkTarget.clear();
            }
            const int from = int(ctx.para.text.size());
            walkParagraphContent(ch, ctx, curPath);
            if (ctx.hyperlinkTarget.contains(QLatin1Char(':'))) ctx.para.links.append({ctx.para.text.mid(from), ctx.hyperlinkTarget});
            ctx.hyperlinkRelId = prevRelId;
            ctx.hyperlinkTarget = prevTarget;
            continue;
        }
        if (lt == QLatin1String("fldSimple")) {
            const QString instr = attrByLocal(ch, QStringLiteral("instr")).trimmed();
            const int beforeLen = ctx.para.text.size();
            const bool prevInField = ctx.inField;
            const bool prevSep = ctx.fieldSeparated;
            ctx.inField = true;
            ctx.fieldSeparated = true;
            walkParagraphContent(ch, ctx, curPath);
            ctx.inField = prevInField;
            ctx.fieldSeparated = prevSep;
            if (ctx.modelFields && !instr.isEmpty()) {
                ctx.modelFields->append(AiWordField{
                    instr,
                    ctx.para.text.mid(beforeLen),
                    false,
                    ctx.partPath,
                    ctx.blockPath
                });
            }
            continue;
        }
        if (lt == QLatin1String("ins") || lt == QLatin1String("del") || lt == QLatin1String("moveTo") || lt == QLatin1String("moveFrom")) {
            const QString prevKind = ctx.revKind;
            const QString prevId = ctx.revId;
            const QString prevAuth = ctx.revAuthor;
            const QString prevDate = ctx.revDate;
            const QString prevBuf = ctx.revTextBuffer;

            ctx.revKind = lt == QLatin1String("moveTo") ? QStringLiteral("ins") : lt == QLatin1String("moveFrom") ? QStringLiteral("del") : lt;
            ctx.revId = attrByLocal(ch, QStringLiteral("id")).trimmed();
            ctx.revAuthor = attrByLocal(ch, QStringLiteral("author")).trimmed();
            ctx.revDate = attrByLocal(ch, QStringLiteral("date")).trimmed();
            ctx.revTextBuffer.clear();

            walkParagraphContent(ch, ctx, curPath);

            if (ctx.modelTrackedChanges && !ctx.revTextBuffer.isEmpty()) {
                AiWordTrackedChange tc;
                tc.id = ctx.revId;
                tc.kind = lt;
                tc.author = ctx.revAuthor;
                tc.date = ctx.revDate;
                tc.text = ctx.revTextBuffer;
                tc.locator.revisionSha256 = ctx.revisionSha256;
                tc.locator.partPath = ctx.partPath;
                tc.locator.blockPath = ctx.blockPath;
                tc.locator.expectedFragment = ctx.revTextBuffer.trimmed().left(120);
                ctx.modelTrackedChanges->append(tc);
            }

            ctx.revKind = prevKind;
            ctx.revId = prevId;
            ctx.revAuthor = prevAuth;
            ctx.revDate = prevDate;
            ctx.revTextBuffer = prevBuf;
            continue;
        }
        if (lt == QLatin1String("sdt")) {
            const QDomElement content = firstChildByLocal(ch, QStringLiteral("sdtContent"));
            if (!content.isNull()) {
                walkParagraphContent(content, ctx, curPath + QStringLiteral("/sdtContent"));
            }
            continue;
        }
        if (lt == QLatin1String("oMath") || lt == QLatin1String("oMathPara")) {
            ctx.para.hasMath = true;
            walkMathElement(ch, ctx, curPath);
            if (ctx.revKind != QLatin1String("del")) addReadable(ctx, AiWordXml::mathText(ch), {});
            continue;
        }
        walkParagraphContent(ch, ctx, curPath); // smart tags, custom XML, text direction: only the wrapping differs
    }
}

struct ParseState {
    QString revisionSha256;
    QString partPath;
    const QHash<QString, QString> *relsById = nullptr;
    const QHash<QString, int> *styleLevels = nullptr;
    AiWordDocumentModel *model = nullptr;

    AiWordXml::Numbering *numbering = nullptr;       // of the main text
    const QHash<QString, TextLook> *styleLooks = nullptr;
    QHash<QString, int> *footnoteNumbers = nullptr;  // by note id, in the order of the marks
    QHash<QString, int> *endnoteNumbers = nullptr;

    int sectionIndex = 0;
    int topLevelTableCounter = 0;
    QString activeHeadingText;
    int activeHeadingOrderIndex = -1;
};

void parseBlockContainer(const QDomElement &containerEl,
                         const QString &basePath,
                         int tableNestingDepth,
                         ParseState &st,
                         QList<AiWordBlock> &blocksOut,
                         int &localOrderCounter);

TextLook lookOf(const QDomElement &rPr, const ParagraphWalkContext &ctx)
{
    TextLook l;
    if (rPr.isNull()) return l;
    const QString style = attrByLocal(firstChildByLocal(rPr, QStringLiteral("rStyle")), QStringLiteral("val"));
    if (ctx.st && ctx.st->styleLooks && !style.isEmpty()) l = ctx.st->styleLooks->value(style);
    const QDomElement hidden = firstChildByLocal(rPr, QStringLiteral("vanish"));
    if (!hidden.isNull()) {
        const QString v = attrByLocal(hidden, QStringLiteral("val"));
        l.hidden = v != QLatin1String("0") && v != QLatin1String("false") && v != QLatin1String("off");
    }
    const QDomElement vert = firstChildByLocal(rPr, QStringLiteral("vertAlign"));
    if (!vert.isNull()) {
        const QString v = attrByLocal(vert, QStringLiteral("val"));
        l.vert = v == QLatin1String("superscript") ? 1 : v == QLatin1String("subscript") ? -1 : 0;
    }
    const QDomElement fonts = firstChildByLocal(rPr, QStringLiteral("rFonts"));
    if (!fonts.isNull()) l.symbolFont = attrByLocal(fonts, QStringLiteral("ascii")).compare(QLatin1String("Symbol"), Qt::CaseInsensitive) == 0;
    return l;
}

QString noteMark(const QDomElement &ref, const QString &id, bool foot, ParagraphWalkContext &ctx)
{
    const QString name = foot ? QStringLiteral("сноска") : QStringLiteral("концевая сноска");
    QHash<QString, int> *numbers = !ctx.st ? nullptr : foot ? ctx.st->footnoteNumbers : ctx.st->endnoteNumbers;
    const QString own = attrByLocal(ref, QStringLiteral("customMarkFollows"));
    if (!numbers || own == QLatin1String("1") || own == QLatin1String("true")) return QLatin1Char('[') + name + QLatin1Char(']');
    if (!numbers->contains(id)) numbers->insert(id, int(numbers->size()) + 1);
    return QStringLiteral("[%1 %2]").arg(name).arg(numbers->value(id));
}

void readDrawing(const QDomElement &drawing, ParagraphWalkContext &ctx)
{
    std::function<void(const QDomElement &)> walk = [&](const QDomElement &el) {
        const QString lt = localTag(el);
        if (lt == QLatin1String("AlternateContent")) { walk(selectSingleAlternateBranch(el)); return; }
        if (lt == QLatin1String("docPr")) {
            const QString about = attrByLocal(el, QStringLiteral("descr")).simplified();
            if (!about.isEmpty()) addReadable(ctx, QStringLiteral("[рисунок: %1]").arg(about), {});
        }
        if (lt == QLatin1String("txbxContent")) {
            ParseState none;
            ParseState box = ctx.st ? *ctx.st : none;
            box.numbering = nullptr;
            QList<AiWordBlock> blocks;
            int order = 0;
            parseBlockContainer(el, ctx.blockPath + QStringLiteral("/txbxContent"), 1, box, blocks, order);
            QStringList parts;
            for (const AiWordBlock &b : std::as_const(blocks)) { const QString s = b.readableText().trimmed(); if (!s.isEmpty()) parts.append(s); }
            if (!parts.isEmpty()) addReadable(ctx, QStringLiteral("[надпись: %1]").arg(parts.join(QLatin1Char('\n'))), {});
            return;
        }
        for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) walk(ch);
    };
    walk(drawing);
}

AiWordTable parseTableElement(const QDomElement &tblEl,
                              const QString &tblPath,
                              int tableNestingDepth,
                              ParseState &st)
{
    AiWordTable tbl;
    tbl.nestingDepth = tableNestingDepth;
    tbl.tableIndex = (tableNestingDepth == 0) ? st.topLevelTableCounter++ : -1;
    tbl.sectionIndex = st.sectionIndex;
    tbl.parentHeadingText = st.activeHeadingText;
    tbl.parentHeadingBlockIndex = st.activeHeadingOrderIndex;
    tbl.locator.revisionSha256 = st.revisionSha256;
    tbl.locator.partPath = st.partPath;
    tbl.locator.blockPath = tblPath;

    const QDomElement tblGrid = firstChildByLocal(tblEl, QStringLiteral("tblGrid"));
    for (const QDomElement &gc : directChildrenByLocal(tblGrid, QStringLiteral("gridCol"))) {
        bool ok = false;
        const int w = attrByLocal(gc, QStringLiteral("w")).toInt(&ok);
        if (ok && w > 0) tbl.gridColWidthsDxa.append(w);
    }

    int rIdx = 0;
    for (const QDomElement &trEl : AiWordXml::tableRows(tblEl)) {
        AiWordTableRow row;
        row.rowIndex = rIdx;
        const QDomElement trPr = firstChildByLocal(trEl, QStringLiteral("trPr"));
        row.isHeader = !firstChildByLocal(trPr, QStringLiteral("tblHeader")).isNull();

        int cIdx = 0;
        int visCol = 0;
        const int gridBefore = attrByLocal(firstChildByLocal(trPr, QStringLiteral("gridBefore")), QStringLiteral("val")).toInt();
        for (const QDomElement &tcEl : AiWordXml::rowCells(trEl)) {
            AiWordTableCell cell;
            cell.gridCol = gridBefore + visCol;
            cell.rowIndex = rIdx;
            cell.colIndex = cIdx;

            const QDomElement tcPr = firstChildByLocal(tcEl, QStringLiteral("tcPr"));
            const QDomElement gs = firstChildByLocal(tcPr, QStringLiteral("gridSpan"));
            if (!gs.isNull()) {
                bool ok = false;
                const int spanVal = attrByLocal(gs, QStringLiteral("val")).toInt(&ok);
                if (ok && spanVal > 1) {
                    cell.gridSpan = qMin(spanVal, 1024); // Word itself allows 63
                    tbl.hasMergedCells = true;
                }
            }
            const QDomElement vm = firstChildByLocal(tcPr, QStringLiteral("vMerge"));
            if (!vm.isNull()) {
                const QString vmVal = attrByLocal(vm, QStringLiteral("val")).trimmed().toLower();
                cell.vMerge = vmVal.isEmpty() ? QStringLiteral("continue") : vmVal;
                tbl.hasMergedCells = true;
            }

            const QString cellPath = QStringLiteral("%1/tr[%2]/tc[%3]").arg(tblPath).arg(rIdx).arg(cIdx);
            int cellOrder = 0;
            parseBlockContainer(tcEl, cellPath, tableNestingDepth + 1, st, cell.blocks, cellOrder);
            tbl.nestedTablesCount += cell.nestedTableCount();

            visCol += cell.gridSpan;
            row.cells.append(cell);
            cIdx++;
        }
        tbl.totalCols = qMax(tbl.totalCols, visCol);
        tbl.rows.append(row);
        rIdx++;
    }

    if (!tbl.rows.isEmpty() && !tbl.rows.first().cells.isEmpty()) {
        tbl.locator.expectedFragment = tbl.rows.first().cells.first().plainText().trimmed().left(120);
    }
    return tbl;
}

void parseBlockContainer(const QDomElement &containerEl,
                         const QString &basePath,
                         int tableNestingDepth,
                         ParseState &st,
                         QList<AiWordBlock> &blocksOut,
                         int &localOrderCounter)
{
    int pIdx = 0;
    int tIdx = 0;
    int sIdx = 0;
    int cIdx = 0;

    for (QDomElement ch = containerEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (AiToolCancellation::isCancelled()) return;
        const QString lt = localTag(ch);
        if (lt == QLatin1String("p")) {
            const QString bPath = QStringLiteral("%1/p[%2]").arg(basePath).arg(pIdx++);
            ParagraphWalkContext pCtx;
            pCtx.st = &st;
            pCtx.revisionSha256 = st.revisionSha256;
            pCtx.partPath = st.partPath;
            pCtx.blockPath = bPath;
            pCtx.relsById = st.relsById;
            pCtx.modelFields = st.model ? &st.model->fields : nullptr;
            pCtx.modelTrackedChanges = st.model ? &st.model->trackedChanges : nullptr;
            walkParagraphContent(ch, pCtx, QString());
            finishReadable(pCtx);

            AiWordParagraph &p = pCtx.para;
            if (st.numbering) p.numberText = st.numbering->next(firstChildByLocal(ch, QStringLiteral("pPr")));
            p.locator.revisionSha256 = st.revisionSha256;
            p.locator.partPath = st.partPath;
            p.locator.blockPath = bPath;
            p.locator.paraId = attrByLocal(ch, QStringLiteral("paraId")).trimmed();
            p.locator.expectedFragment = p.text.trimmed().left(120);
            p.locator.startOffset = 0;
            p.locator.endOffset = p.text.size();

            p.headingLevel = detectParagraphHeadingLevel(ch, p.text,
                                                         st.styleLevels ? *st.styleLevels : QHash<QString, int>{},
                                                         p.styleId, p.hasSectionBreak);
            p.sectionIndex = st.sectionIndex;
            p.parentHeadingText = st.activeHeadingText;
            p.parentHeadingBlockIndex = st.activeHeadingOrderIndex;

            const int ordIdx = localOrderCounter++;
            if (tableNestingDepth == 0 && p.headingLevel > 0 && !p.text.trimmed().isEmpty()) {
                st.activeHeadingText = p.text.trimmed().left(180);
                st.activeHeadingOrderIndex = ordIdx;
            }

            AiWordBlock blk;
            blk.kind = AiWordBlock::Kind::Paragraph;
            blk.orderIndex = ordIdx;
            blk.sectionIndex = st.sectionIndex;
            blk.parentHeadingText = p.parentHeadingText;
            blk.parentHeadingBlockIndex = p.parentHeadingBlockIndex;
            blk.paragraph = p;
            blocksOut.append(blk);

            if (tableNestingDepth == 0 && p.hasSectionBreak) {
                st.sectionIndex++;
            }
        } else if (lt == QLatin1String("tbl")) {
            const QString bPath = QStringLiteral("%1/tbl[%2]").arg(basePath).arg(tIdx++);
            AiWordTable tbl = parseTableElement(ch, bPath, tableNestingDepth, st);

            AiWordBlock blk;
            blk.kind = AiWordBlock::Kind::Table;
            blk.orderIndex = localOrderCounter++;
            blk.sectionIndex = tbl.sectionIndex;
            blk.parentHeadingText = tbl.parentHeadingText;
            blk.parentHeadingBlockIndex = tbl.parentHeadingBlockIndex;
            blk.table = tbl;
            blocksOut.append(blk);
        } else if (lt == QLatin1String("sdt")) {
            const QString bPath = QStringLiteral("%1/sdt[%2]").arg(basePath).arg(sIdx++);
            const QDomElement sdtPr = firstChildByLocal(ch, QStringLiteral("sdtPr"));
            const QDomElement sdtContent = firstChildByLocal(ch, QStringLiteral("sdtContent"));
            AiWordBlock blk;
            blk.kind = AiWordBlock::Kind::ContentControl;
            blk.orderIndex = localOrderCounter++;
            blk.sectionIndex = st.sectionIndex;
            blk.parentHeadingText = st.activeHeadingText;
            blk.parentHeadingBlockIndex = st.activeHeadingOrderIndex;
            blk.sdtTag = attrByLocal(firstChildByLocal(sdtPr, QStringLiteral("tag")), QStringLiteral("val")).trimmed();
            blk.sdtAlias = attrByLocal(firstChildByLocal(sdtPr, QStringLiteral("alias")), QStringLiteral("val")).trimmed();
            if (!sdtContent.isNull()) {
                int subOrder = 0;
                // Keep top-level table numbering aligned with AiWordProEngine for direct tables inside top-level sdt
                const int subDepth = (tableNestingDepth == 0) ? 0 : tableNestingDepth;
                parseBlockContainer(sdtContent, bPath + QStringLiteral("/sdtContent"), subDepth, st, blk.sdtBlocks, subOrder);
            }
            blocksOut.append(blk);
        } else if (lt == QLatin1String("AlternateContent")) {
            const QDomElement branch = selectSingleAlternateBranch(ch);
            if (!branch.isNull()) {
                parseBlockContainer(branch, basePath + QStringLiteral("/AlternateContent"), tableNestingDepth, st, blocksOut, localOrderCounter);
            }
        } else if (lt == QLatin1String("customXml")) {
            parseBlockContainer(ch, QStringLiteral("%1/customXml[%2]").arg(basePath).arg(cIdx++), tableNestingDepth, st, blocksOut, localOrderCounter);
        } else if (lt == QLatin1String("altChunk") && st.model) {
            if (!st.model->unsupportedFeatures.contains(QStringLiteral("alt_chunk"))) st.model->unsupportedFeatures.append(QStringLiteral("alt_chunk"));
            st.model->limitations.append(QStringLiteral("В документ вложен другой документ (altChunk, часть %1): его текст не прочитан. Word покажет его при открытии.")
                                             .arg(st.relsById ? st.relsById->value(attrByLocal(ch, QStringLiteral("id"))) : QString()));
        }
    }
}

void countParaIdsInBlocks(const QList<AiWordBlock> &blocks, QHash<QString, int> &counts)
{
    for (const AiWordBlock &b : blocks) {
        if (b.kind == AiWordBlock::Kind::Paragraph) {
            if (!b.paragraph.locator.paraId.isEmpty()) {
                counts[b.paragraph.locator.paraId] += 1;
            }
        } else if (b.kind == AiWordBlock::Kind::Table) {
            for (const AiWordTableRow &row : b.table.rows) {
                for (const AiWordTableCell &cell : row.cells) {
                    countParaIdsInBlocks(cell.blocks, counts);
                }
            }
        } else if (b.kind == AiWordBlock::Kind::ContentControl) {
            countParaIdsInBlocks(b.sdtBlocks, counts);
        }
    }
}

void markParaIdUniqueness(QList<AiWordBlock> &blocks, const QHash<QString, int> &counts)
{
    for (AiWordBlock &b : blocks) {
        if (b.kind == AiWordBlock::Kind::Paragraph) {
            const QString &pid = b.paragraph.locator.paraId;
            b.paragraph.locator.paraIdUnique = (!pid.isEmpty() && counts.value(pid, 0) == 1);
        } else if (b.kind == AiWordBlock::Kind::Table) {
            for (AiWordTableRow &row : b.table.rows) {
                for (AiWordTableCell &cell : row.cells) {
                    markParaIdUniqueness(cell.blocks, counts);
                }
            }
        } else if (b.kind == AiWordBlock::Kind::ContentControl) {
            markParaIdUniqueness(b.sdtBlocks, counts);
        }
    }
}

void collectParagraphsFlat(const QList<AiWordBlock> &blocks, QList<const AiWordParagraph *> &out)
{
    for (const AiWordBlock &b : blocks) {
        if (b.kind == AiWordBlock::Kind::Paragraph) {
            out.append(&b.paragraph);
        } else if (b.kind == AiWordBlock::Kind::Table) {
            for (const AiWordTableRow &row : b.table.rows) {
                for (const AiWordTableCell &cell : row.cells) {
                    collectParagraphsFlat(cell.blocks, out);
                }
            }
        } else if (b.kind == AiWordBlock::Kind::ContentControl) {
            collectParagraphsFlat(b.sdtBlocks, out);
        }
    }
}

void collectTopLevelTables(const QList<AiWordBlock> &blocks, QList<const AiWordTable *> &out)
{
    for (const AiWordBlock &b : blocks) {
        if (b.kind == AiWordBlock::Kind::Table) {
            out.append(&b.table);
        } else if (b.kind == AiWordBlock::Kind::ContentControl) {
            collectTopLevelTables(b.sdtBlocks, out);
        }
    }
}

QHash<QString, QString> relsMapForSource(const AiOoxmlPackageAudit &audit, const QString &sourcePart)
{
    QHash<QString, QString> map;
    for (const AiOoxmlRelationship &r : audit.relationshipsBySource.value(sourcePart)) {
        map.insert(r.id, r.isExternal ? r.target : r.resolvedPartPath);
    }
    return map;
}

void appendUniqueStr(QStringList &list, const QString &s)
{
    if (!s.isEmpty() && !list.contains(s)) list.append(s);
}

QList<AiWordNote> parseNotesPart(const AiOoxmlPackage &pkg,
                                 const AiOoxmlPackageAudit &audit,
                                 const QString &partPath,
                                 const QString &noteKind,
                                 const QString &itemTag,
                                 const QHash<QString, int> &styleLevels,
                                 AiWordDocumentModel *model,
                                 QStringList &errorsOut)
{
    QList<AiWordNote> out;
    if (!pkg.hasPart(partPath)) return out;

    QDomDocument ndom;
    if (!AiOoxmlPackage::setDomContentPreserveSpaces(ndom, pkg.partBytes(partPath))) {
        errorsOut.append(QStringLiteral("Не удалось разобрать XML-часть заметок '%1'.").arg(partPath));
        return out;
    }

    const QHash<QString, QString> rels = relsMapForSource(audit, partPath);
    const QDomElement root = ndom.documentElement();
    int noteSeq = 0;
    for (const QDomElement &ne : directChildrenByLocal(root, itemTag)) {
        const QString noteType = attrByLocal(ne, QStringLiteral("type")).trimmed().toLower();
        if (noteType == QLatin1String("separator") || noteType == QLatin1String("continuationseparator")) {
            continue;
        }
        AiWordNote note;
        note.id = attrByLocal(ne, QStringLiteral("id")).trimmed();
        note.noteKind = noteKind;
        note.noteType = noteType.isEmpty() ? QStringLiteral("normal") : noteType;

        ParseState st;
        st.revisionSha256 = model->revisionSha256;
        st.partPath = partPath;
        st.relsById = &rels;
        st.styleLevels = &styleLevels;
        st.model = model;
        int ord = 0;
        parseBlockContainer(ne, QStringLiteral("%1[%2]").arg(itemTag).arg(noteSeq++), 0, st, note.blocks, ord);

        QHash<QString, int> pidCounts;
        countParaIdsInBlocks(note.blocks, pidCounts);
        markParaIdUniqueness(note.blocks, pidCounts);

        QStringList lines;
        for (const AiWordBlock &b : note.blocks) {
            const QString bt = b.readableText().trimmed();
            if (!bt.isEmpty()) lines.append(bt);
        }
        note.text = lines.join(QStringLiteral("\n"));
        out.append(note);
    }
    return out;
}

} // namespace

QJsonObject AiWordLocator::toJson() const
{
    return QJsonObject{
        {QStringLiteral("revision_sha256"), revisionSha256},
        {QStringLiteral("part_path"), partPath},
        {QStringLiteral("block_path"), blockPath},
        {QStringLiteral("para_id"), paraId},
        {QStringLiteral("para_id_unique"), paraIdUnique},
        {QStringLiteral("expected_fragment"), expectedFragment},
        {QStringLiteral("start_offset"), startOffset},
        {QStringLiteral("end_offset"), endOffset}
    };
}

QJsonObject AiWordTextSpan::toJson() const
{
    QJsonObject o{
        {QStringLiteral("text_start"), textStart},
        {QStringLiteral("text_length"), textLength},
        {QStringLiteral("run_index"), runIndex},
        {QStringLiteral("xml_node_path"), xmlNodePath},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("text"), text}
    };
    if (!hyperlinkRelId.isEmpty()) o.insert(QStringLiteral("hyperlink_rel_id"), hyperlinkRelId);
    if (!hyperlinkTarget.isEmpty()) o.insert(QStringLiteral("hyperlink_target"), hyperlinkTarget);
    if (!revisionId.isEmpty()) o.insert(QStringLiteral("revision_id"), revisionId);
    if (!revisionAuthor.isEmpty()) o.insert(QStringLiteral("revision_author"), revisionAuthor);
    if (!revisionDate.isEmpty()) o.insert(QStringLiteral("revision_date"), revisionDate);
    return o;
}

QJsonObject AiWordField::toJson() const
{
    return QJsonObject{
        {QStringLiteral("instruction"), instruction},
        {QStringLiteral("cached_result"), cachedResult},
        {QStringLiteral("is_complex"), isComplex},
        {QStringLiteral("part_path"), partPath},
        {QStringLiteral("block_path"), blockPath}
    };
}

QJsonObject AiWordTrackedChange::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("author"), author},
        {QStringLiteral("date"), date},
        {QStringLiteral("text"), text},
        {QStringLiteral("locator"), locator.toJson()}
    };
}

QJsonObject AiWordComment::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("author"), author},
        {QStringLiteral("initials"), initials},
        {QStringLiteral("date"), date},
        {QStringLiteral("text"), text},
        {QStringLiteral("anchor_part_path"), anchorPartPath},
        {QStringLiteral("anchor_block_path"), anchorBlockPath}
    };
}

QJsonObject AiWordParagraph::toJson(bool includeSpans) const
{
    QJsonObject o{
        {QStringLiteral("locator"), locator.toJson()},
        {QStringLiteral("text"), text},
        {QStringLiteral("style_id"), styleId},
        {QStringLiteral("heading_level"), headingLevel},
        {QStringLiteral("section_index"), sectionIndex},
        {QStringLiteral("parent_heading"), parentHeadingText},
        {QStringLiteral("parent_heading_block_index"), parentHeadingBlockIndex},
        {QStringLiteral("has_drawing"), hasDrawing},
        {QStringLiteral("has_math"), hasMath},
        {QStringLiteral("readable_text"), readable},
        {QStringLiteral("number"), numberText},
        {QStringLiteral("has_page_break"), hasPageBreak},
        {QStringLiteral("has_section_break"), hasSectionBreak}
    };
    if (!deletedText.isEmpty()) o.insert(QStringLiteral("deleted_text"), deletedText);
    if (!bookmarkNames.isEmpty()) o.insert(QStringLiteral("bookmarks"), QJsonArray::fromStringList(bookmarkNames));
    if (!footnoteIds.isEmpty()) o.insert(QStringLiteral("footnote_ids"), QJsonArray::fromStringList(footnoteIds));
    if (!endnoteIds.isEmpty()) o.insert(QStringLiteral("endnote_ids"), QJsonArray::fromStringList(endnoteIds));
    if (includeSpans) {
        QJsonArray arr;
        for (const AiWordTextSpan &sp : spans) arr.append(sp.toJson());
        o.insert(QStringLiteral("spans"), arr);
    }
    return o;
}

QString AiWordTableCell::plainText() const
{
    QStringList parts;
    for (const AiWordBlock &b : blocks) {
        const QString t = b.plainText().trimmed();
        if (!t.isEmpty()) parts.append(t);
    }
    return parts.join(QStringLiteral("\n"));
}

QString AiWordTableCell::readableText() const
{
    QStringList parts;
    for (const AiWordBlock &b : blocks) {
        const QString t = b.readableText().trimmed();
        if (!t.isEmpty()) parts.append(t);
    }
    return parts.join(QStringLiteral("\n"));
}

int AiWordTableCell::nestedTableCount() const
{
    int cnt = 0;
    for (const AiWordBlock &b : blocks) {
        if (b.kind == AiWordBlock::Kind::Table) {
            cnt += 1 + b.table.nestedTablesCount;
        } else if (b.kind == AiWordBlock::Kind::ContentControl) {
            for (const AiWordBlock &sb : b.sdtBlocks) {
                if (sb.kind == AiWordBlock::Kind::Table) cnt += 1 + sb.table.nestedTablesCount;
            }
        }
    }
    return cnt;
}

QJsonObject AiWordTableCell::toJson() const
{
    QJsonArray bArr;
    for (const AiWordBlock &b : blocks) bArr.append(b.toJson());
    QJsonObject o{
        {QStringLiteral("row_index"), rowIndex},
        {QStringLiteral("col_index"), colIndex},
        {QStringLiteral("grid_span"), gridSpan},
        {QStringLiteral("text"), plainText()},
        {QStringLiteral("blocks"), bArr}
    };
    if (!vMerge.isEmpty()) o.insert(QStringLiteral("v_merge"), vMerge);
    return o;
}

QJsonObject AiWordTableRow::toJson() const
{
    QJsonArray cArr;
    for (const AiWordTableCell &c : cells) cArr.append(c.toJson());
    return QJsonObject{
        {QStringLiteral("row_index"), rowIndex},
        {QStringLiteral("is_header"), isHeader},
        {QStringLiteral("cells"), cArr}
    };
}

QJsonObject AiWordTable::toJson() const
{
    QJsonArray rArr;
    for (const AiWordTableRow &r : rows) rArr.append(r.toJson());
    QJsonArray wArr;
    for (int w : gridColWidthsDxa) wArr.append(w);
    return QJsonObject{
        {QStringLiteral("locator"), locator.toJson()},
        {QStringLiteral("table_index"), tableIndex},
        {QStringLiteral("nesting_depth"), nestingDepth},
        {QStringLiteral("section_index"), sectionIndex},
        {QStringLiteral("parent_heading"), parentHeadingText},
        {QStringLiteral("parent_heading_block_index"), parentHeadingBlockIndex},
        {QStringLiteral("rows_count"), rows.size()},
        {QStringLiteral("total_cols"), totalCols},
        {QStringLiteral("has_merged_cells"), hasMergedCells},
        {QStringLiteral("nested_tables_count"), nestedTablesCount},
        {QStringLiteral("grid_col_widths_dxa"), wArr},
        {QStringLiteral("rows"), rArr}
    };
}

QString AiWordBlock::plainText() const
{
    if (kind == Kind::Paragraph) {
        return paragraph.text;
    }
    if (kind == Kind::Table) {
        QStringList rowsTxt;
        for (const AiWordTableRow &r : table.rows) {
            QStringList cellsTxt;
            for (const AiWordTableCell &c : r.cells) {
                cellsTxt.append(c.plainText());
            }
            rowsTxt.append(cellsTxt.join(QStringLiteral(" | ")));
        }
        return rowsTxt.join(QStringLiteral("\n"));
    }
    QStringList sub;
    for (const AiWordBlock &sb : sdtBlocks) {
        const QString t = sb.plainText().trimmed();
        if (!t.isEmpty()) sub.append(t);
    }
    return sub.join(QStringLiteral("\n"));
}

QString AiWordBlock::readableText() const
{
    QStringList out;
    if (kind == Kind::Paragraph) {
        return paragraph.numberText.isEmpty() ? paragraph.readable : (paragraph.numberText + QLatin1Char(' ') + paragraph.readable);
    }
    if (kind == Kind::Table) {
        for (const AiWordTableRow &r : table.rows) {
            QStringList cells;
            for (const AiWordTableCell &c : r.cells) cells.append(c.readableText());
            out.append(cells.join(QStringLiteral(" | ")));
        }
    } else {
        for (const AiWordBlock &b : sdtBlocks) {
            const QString t = b.readableText().trimmed();
            if (!t.isEmpty()) out.append(t);
        }
    }
    return out.join(QLatin1Char('\n'));
}

QJsonObject AiWordBlock::toJson() const
{
    QJsonObject o{
        {QStringLiteral("order_index"), orderIndex},
        {QStringLiteral("section_index"), sectionIndex},
        {QStringLiteral("parent_heading"), parentHeadingText},
        {QStringLiteral("parent_heading_block_index"), parentHeadingBlockIndex}
    };
    if (kind == Kind::Paragraph) {
        o.insert(QStringLiteral("kind"), QStringLiteral("paragraph"));
        o.insert(QStringLiteral("paragraph"), paragraph.toJson());
    } else if (kind == Kind::Table) {
        o.insert(QStringLiteral("kind"), QStringLiteral("table"));
        o.insert(QStringLiteral("table"), table.toJson());
    } else {
        o.insert(QStringLiteral("kind"), QStringLiteral("content_control"));
        o.insert(QStringLiteral("sdt_tag"), sdtTag);
        o.insert(QStringLiteral("sdt_alias"), sdtAlias);
        QJsonArray subArr;
        for (const AiWordBlock &sb : sdtBlocks) subArr.append(sb.toJson());
        o.insert(QStringLiteral("blocks"), subArr);
    }
    return o;
}

QString AiWordPartModel::plainText() const
{
    QStringList out;
    for (const AiWordBlock &b : blocks) {
        const QString t = b.plainText().trimmed();
        if (!t.isEmpty()) out.append(t);
    }
    return out.join(QStringLiteral("\n"));
}

QJsonObject AiWordPartModel::toJson() const
{
    QJsonArray bArr;
    for (const AiWordBlock &b : blocks) bArr.append(b.toJson());
    return QJsonObject{
        {QStringLiteral("part_path"), partPath},
        {QStringLiteral("part_role"), partRole},
        {QStringLiteral("blocks_count"), blocks.size()},
        {QStringLiteral("blocks"), bArr}
    };
}

QJsonObject AiWordNote::toJson() const
{
    QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("note_kind"), noteKind},
        {QStringLiteral("note_type"), noteType},
        {QStringLiteral("text"), text}
    };
    if (number > 0) o.insert(QStringLiteral("number"), number); // as in the mark "[сноска N]" of the text
    return o;
}

bool AiWordDocumentModel::loadFromFile(const QString &docxPath,
                                         AiWordDocumentModel &outModel,
                                         QString *errOut,
                                         const AiOoxmlLimits &limits)
{
    AiOoxmlPackage pkg;
    if (!pkg.open(docxPath, limits, errOut)) {
        return false;
    }
    return loadFromPackage(pkg, outModel, errOut);
}

bool AiWordDocumentModel::loadFromPackage(const AiOoxmlPackage &pkg,
                                            AiWordDocumentModel &outModel,
                                            QString *errOut)
{
    outModel = AiWordDocumentModel{};
    if (!pkg.isOpen()) {
        if (errOut) *errOut = QStringLiteral("OOXML-пакет не открыт.");
        return false;
    }
    if (AiToolCancellation::isCancelled()) {
        if (errOut) *errOut = QStringLiteral("Разбор модели Word отменён пользователем.");
        return false;
    }

    outModel.sourcePath = pkg.packagePath();
    outModel.revisionSha256 = QString::fromLatin1(pkg.packageSha256().toHex());
    outModel.packageAudit = pkg.audit();

    QString mainPart = pkg.mainDocumentPartPath();
    if (mainPart.isEmpty() && pkg.hasPart(QStringLiteral("word/document.xml"))) {
        mainPart = QStringLiteral("word/document.xml");
    }
    if (mainPart.isEmpty() || !pkg.hasPart(mainPart)) {
        const QString msg = QStringLiteral("Некорректный документ Word: отсутствует '%1'.")
                                .arg(mainPart.isEmpty() ? QStringLiteral("word/document.xml") : mainPart);
        outModel.parseErrors.append(msg);
        if (errOut) *errOut = msg;
        return false;
    }

    // 1. Parse word/styles.xml (resolve from rels if customized, fallback word/styles.xml)
    QString stylesPart = QStringLiteral("word/styles.xml");
    for (const AiOoxmlRelationship &r : outModel.packageAudit.relationshipsBySource.value(mainPart)) {
        if (!r.isExternal && r.type.endsWith(QStringLiteral("/styles"), Qt::CaseInsensitive) && !r.resolvedPartPath.isEmpty()) {
            stylesPart = r.resolvedPartPath;
            break;
        }
    }
    if (pkg.hasPart(stylesPart)) {
        parseStylesXml(pkg.partBytes(stylesPart), outModel.headingLevelsByStyleId, outModel.styleIdByHeadingLevel);
    }

    // What styles and numbering.xml do to the visible text
    auto partOfRole = [&](const QString &role, const QString &usual) {
        const QString found = AiWordXml::partByRelType(pkg, outModel.packageAudit, role);
        return found.isEmpty() ? usual : found;
    };
    AiWordXml::Numbering numbering;
    QHash<QString, TextLook> styleLooks;
    QHash<QString, int> footnoteNumbers, endnoteNumbers;
    {
        QDomDocument styles, numbers;
        const QString numberingPart = partOfRole(QStringLiteral("numbering"), QStringLiteral("word/numbering.xml"));
        if (pkg.hasPart(stylesPart)) AiOoxmlPackage::setDomContentPreserveSpaces(styles, pkg.partBytes(stylesPart));
        if (pkg.hasPart(numberingPart)) AiOoxmlPackage::setDomContentPreserveSpaces(numbers, pkg.partBytes(numberingPart));
        numbering.load(numbers.documentElement(), styles.documentElement());
        for (const QDomElement &s : directChildrenByLocal(styles.documentElement(), QStringLiteral("style"))) {
            if (attrByLocal(s, QStringLiteral("type")) == QLatin1String("character")) styleLooks.insert(attrByLocal(s, QStringLiteral("styleId")), lookOf(firstChildByLocal(s, QStringLiteral("rPr")), ParagraphWalkContext()));
        }
    }

    // 2. Parse main document part
    {
        QDomDocument dom;
        QString why;
        if (!AiOoxmlPackage::setDomContentPreserveSpaces(dom, pkg.partBytes(mainPart), &why)) {
            const QString msg = QStringLiteral("Не удалось разобрать XML-структуру '%1': %2.").arg(mainPart, why);
            outModel.parseErrors.append(msg);
            if (errOut) *errOut = msg;
            return false;
        }
        const QDomElement body = firstChildByLocal(dom.documentElement(), QStringLiteral("body"));
        if (body.isNull()) {
            const QString msg = QStringLiteral("В '%1' отсутствует элемент <w:body>.").arg(mainPart);
            outModel.parseErrors.append(msg);
            if (errOut) *errOut = msg;
            return false;
        }

        const QHash<QString, QString> mainRels = relsMapForSource(outModel.packageAudit, mainPart);
        outModel.mainBody.partPath = mainPart;
        outModel.mainBody.partRole = QStringLiteral("main");

        ParseState st;
        st.revisionSha256 = outModel.revisionSha256;
        st.partPath = mainPart;
        st.relsById = &mainRels;
        st.styleLevels = &outModel.headingLevelsByStyleId;
        st.model = &outModel;
        st.styleLooks = &styleLooks;

        st.numbering = &numbering;
        st.footnoteNumbers = &footnoteNumbers;
        st.endnoteNumbers = &endnoteNumbers;

        int ord = 0;
        parseBlockContainer(body, QStringLiteral("body"), 0, st, outModel.mainBody.blocks, ord);
        outModel.sectionsCount = qMax(1, st.sectionIndex + 1);

        QHash<QString, int> pidCounts;
        countParaIdsInBlocks(outModel.mainBody.blocks, pidCounts);
        markParaIdUniqueness(outModel.mainBody.blocks, pidCounts);
    }

    // 3. Parse headers and footers
    QStringList allParts = pkg.partPaths();
    std::sort(allParts.begin(), allParts.end());
    QHash<QString, QString> roleByPart; // headers and footers are known by their relationship, not by the file name
    for (const AiOoxmlRelationship &r : outModel.packageAudit.relationshipsBySource.value(mainPart)) {
        if (!r.isExternal && (r.type.endsWith(QLatin1String("/header")) || r.type.endsWith(QLatin1String("/footer")))) roleByPart.insert(r.resolvedPartPath, r.type.section(QLatin1Char('/'), -1));
    }
    for (const QString &p : allParts) {
        if (AiToolCancellation::isCancelled()) {
            if (errOut) *errOut = QStringLiteral("Разбор колонтитулов Word отменён.");
            return false;
        }
        const QString lower = p.toLower();
        const QString role = roleByPart.value(p);
        const bool isHdr = role.isEmpty() ? lower.startsWith(QStringLiteral("word/header")) && lower.endsWith(QStringLiteral(".xml")) : role == QLatin1String("header");
        const bool isFtr = role.isEmpty() ? lower.startsWith(QStringLiteral("word/footer")) && lower.endsWith(QStringLiteral(".xml")) : role == QLatin1String("footer");
        if (!isHdr && !isFtr) continue;

        QDomDocument hfDom;
        if (!AiOoxmlPackage::setDomContentPreserveSpaces(hfDom, pkg.partBytes(p))) {
            outModel.parseErrors.append(QStringLiteral("Не удалось разобрать колонтитул '%1'.").arg(p));
            continue;
        }
        const QHash<QString, QString> hfRels = relsMapForSource(outModel.packageAudit, p);
        AiWordPartModel pm;
        pm.partPath = p;
        pm.partRole = isHdr ? QStringLiteral("header") : QStringLiteral("footer");

        ParseState st;
        st.revisionSha256 = outModel.revisionSha256;
        st.partPath = p;
        st.relsById = &hfRels;
        st.styleLevels = &outModel.headingLevelsByStyleId;
        st.model = &outModel;
        st.styleLooks = &styleLooks;
        int ord = 0;
        parseBlockContainer(hfDom.documentElement(), isHdr ? QStringLiteral("hdr") : QStringLiteral("ftr"), 0, st, pm.blocks, ord);

        QHash<QString, int> pidCounts;
        countParaIdsInBlocks(pm.blocks, pidCounts);
        markParaIdUniqueness(pm.blocks, pidCounts);

        if (isHdr) outModel.headers.append(pm);
        else outModel.footers.append(pm);
    }

    // 4. Parse footnotes and endnotes
    outModel.footnotes = parseNotesPart(
        pkg, outModel.packageAudit, partOfRole(QStringLiteral("footnotes"), QStringLiteral("word/footnotes.xml")),
        QStringLiteral("footnote"), QStringLiteral("footnote"),
        outModel.headingLevelsByStyleId, &outModel, outModel.parseErrors);
    outModel.endnotes = parseNotesPart(
        pkg, outModel.packageAudit, partOfRole(QStringLiteral("endnotes"), QStringLiteral("word/endnotes.xml")),
        QStringLiteral("endnote"), QStringLiteral("endnote"),
        outModel.headingLevelsByStyleId, &outModel, outModel.parseErrors);

    for (AiWordNote &n : outModel.footnotes) n.number = footnoteNumbers.value(n.id);
    for (AiWordNote &n : outModel.endnotes) n.number = endnoteNumbers.value(n.id);

    // 5. Parse word/comments.xml
    const QString commentsPart = partOfRole(QStringLiteral("comments"), QStringLiteral("word/comments.xml"));
    if (pkg.hasPart(commentsPart)) {
        QDomDocument cdom;
        if (!AiOoxmlPackage::setDomContentPreserveSpaces(cdom, pkg.partBytes(commentsPart))) {
            outModel.parseErrors.append(QStringLiteral("Не удалось разобрать примечания документа."));
        } else {
            for (const QDomElement &ce : directChildrenByLocal(cdom.documentElement(), QStringLiteral("comment"))) {
                AiWordComment cm;
                cm.id = attrByLocal(ce, QStringLiteral("id")).trimmed();
                cm.author = attrByLocal(ce, QStringLiteral("author")).trimmed();
                cm.initials = attrByLocal(ce, QStringLiteral("initials")).trimmed();
                cm.date = attrByLocal(ce, QStringLiteral("date")).trimmed();

                ParagraphWalkContext cCtx;
                cCtx.partPath = commentsPart;
                QStringList lines;
                for (const QDomElement &cp : directChildrenByLocal(ce, QStringLiteral("p"))) {
                    ParagraphWalkContext oneCtx;
                    walkParagraphContent(cp, oneCtx, QString());
                    const QString t = oneCtx.para.text.trimmed();
                    if (!t.isEmpty()) lines.append(t);
                }
                cm.text = lines.join(QStringLiteral("\n"));
                outModel.comments.append(cm);
            }
        }
    }

    // 6. Parse docProps/custom.xml
    if (pkg.hasPart(QStringLiteral("docProps/custom.xml"))) {
        QDomDocument pdom;
        if (AiOoxmlPackage::setDomContent(pdom, pkg.partBytes(QStringLiteral("docProps/custom.xml")))) {
            for (const QDomElement &pe : directChildrenByLocal(pdom.documentElement(), QStringLiteral("property"))) {
                const QString name = attrByLocal(pe, QStringLiteral("name")).trimmed();
                if (!name.isEmpty()) {
                    outModel.customProperties.insert(name, pe.text().trimmed());
                }
            }
        }
    }

    // 7. Consolidate unsupported features and limitations
    for (const QString &uf : outModel.packageAudit.unsupportedFeatures) {
        appendUniqueStr(outModel.unsupportedFeatures, uf);
    }
    if (outModel.packageAudit.hasMacros) {
        appendUniqueStr(outModel.unsupportedFeatures, QStringLiteral("vba_macros"));
    }
    if (outModel.packageAudit.hasDigitalSignatures) {
        appendUniqueStr(outModel.unsupportedFeatures, QStringLiteral("digital_signatures"));
    }
    for (const QString &w : outModel.packageAudit.warnings) {
        appendUniqueStr(outModel.limitations, w);
    }
    if (!outModel.packageAudit.ok) {
        for (const QString &e : outModel.packageAudit.errors) {
            appendUniqueStr(outModel.limitations, e);
        }
    }

    outModel.complete = outModel.packageAudit.ok && outModel.parseErrors.isEmpty();
    return true;
}

QList<const AiWordTable *> AiWordDocumentModel::topLevelTables() const
{
    QList<const AiWordTable *> out;
    collectTopLevelTables(mainBody.blocks, out);
    return out;
}

const AiWordParagraph *AiWordDocumentModel::findParagraphByLocator(const AiWordLocator &locator,
                                                                   bool *ambiguousOut) const
{
    if (ambiguousOut) *ambiguousOut = false;

    QList<const AiWordParagraph *> allParas;
    auto scanPart = [&](const AiWordPartModel &pm) {
        if (!locator.partPath.isEmpty() &&
            pm.partPath.compare(locator.partPath, Qt::CaseInsensitive) != 0) {
            return;
        }
        collectParagraphsFlat(pm.blocks, allParas);
    };
    scanPart(mainBody);
    for (const AiWordPartModel &h : headers) scanPart(h);
    for (const AiWordPartModel &f : footers) scanPart(f);
    if (locator.partPath.compare(QStringLiteral("word/footnotes.xml"), Qt::CaseInsensitive) == 0 ||
        locator.partPath.isEmpty()) {
        for (const AiWordNote &n : footnotes) collectParagraphsFlat(n.blocks, allParas);
    }
    if (locator.partPath.compare(QStringLiteral("word/endnotes.xml"), Qt::CaseInsensitive) == 0 ||
        locator.partPath.isEmpty()) {
        for (const AiWordNote &n : endnotes) collectParagraphsFlat(n.blocks, allParas);
    }

    // 1. Primary: w14:paraId when present and unique
    if (!locator.paraId.isEmpty()) {
        QList<const AiWordParagraph *> hits;
        for (const AiWordParagraph *p : allParas) {
            if (p->locator.paraId == locator.paraId) {
                hits.append(p);
            }
        }
        if (hits.size() == 1) return hits.first();
        if (hits.size() >= 2) {
            if (ambiguousOut) *ambiguousOut = true;
            return nullptr;
        }
    }

    // 2. Structural block_path within part
    if (!locator.blockPath.isEmpty()) {
        for (const AiWordParagraph *p : allParas) {
            if (p->locator.blockPath == locator.blockPath) {
                if (locator.expectedFragment.isEmpty() ||
                    p->text.contains(locator.expectedFragment)) {
                    return p;
                }
            }
        }
    }

    // 3. Fallback: expected fragment (stop if ambiguous / >= 2 candidates!)
    if (!locator.expectedFragment.isEmpty()) {
        QList<const AiWordParagraph *> hits;
        for (const AiWordParagraph *p : allParas) {
            if (p->text.trimmed().contains(locator.expectedFragment)) {
                hits.append(p);
            }
        }
        if (hits.size() == 1) return hits.first();
        if (hits.size() >= 2) {
            if (ambiguousOut) *ambiguousOut = true;
            return nullptr;
        }
    }

    return nullptr;
}

QJsonObject AiWordDocumentModel::toSummaryJson() const
{
    QJsonObject customObj;
    for (auto it = customProperties.constBegin(); it != customProperties.constEnd(); ++it) {
        customObj.insert(it.key(), it.value());
    }
    return QJsonObject{
        {QStringLiteral("source_path"), sourcePath},
        {QStringLiteral("revision_sha256"), revisionSha256},
        {QStringLiteral("complete"), complete},
        {QStringLiteral("sections_count"), sectionsCount},
        {QStringLiteral("main_blocks_count"), mainBody.blocks.size()},
        {QStringLiteral("top_level_tables_count"), topLevelTables().size()},
        {QStringLiteral("headers_count"), headers.size()},
        {QStringLiteral("footers_count"), footers.size()},
        {QStringLiteral("footnotes_count"), footnotes.size()},
        {QStringLiteral("endnotes_count"), endnotes.size()},
        {QStringLiteral("comments_count"), comments.size()},
        {QStringLiteral("fields_count"), fields.size()},
        {QStringLiteral("tracked_changes_count"), trackedChanges.size()},
        {QStringLiteral("custom_properties"), customObj},
        {QStringLiteral("unsupported_features"), QJsonArray::fromStringList(unsupportedFeatures)},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)},
        {QStringLiteral("parse_errors"), QJsonArray::fromStringList(parseErrors)}
    };
}
