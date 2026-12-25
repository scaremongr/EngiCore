#include "AiWordEditEngine.h"
#include "AiOoxmlPackage.h"

#include "AiToolCancellation.h"

#include <QDir>
#include <QDomDocument>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace {

QString domLocalTag(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString t = el.tagName();
    const int colon = t.indexOf(QLatin1Char(':'));
    return colon >= 0 ? t.mid(colon + 1) : t;
}

QString domAttrLocal(const QDomElement &el, const QString &localName)
{
    if (el.isNull()) return {};
    const QDomNamedNodeMap attrs = el.attributes();
    for (int i = 0; i < attrs.count(); ++i) {
        const QDomAttr a = attrs.item(i).toAttr();
        const QString n = a.name();
        const int colon = n.indexOf(QLatin1Char(':'));
        const QString loc = (colon >= 0) ? n.mid(colon + 1) : n;
        if (loc == localName) return a.value();
    }
    return {};
}

bool containsNonWsTextDeep(const QDomElement &el)
{
    const QString lt = domLocalTag(el);
    if (lt == QLatin1String("t") || lt == QLatin1String("delText")) {
        return !el.text().isEmpty();
    }
    if (lt == QLatin1String("drawing") || lt == QLatin1String("pict")) return true;
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (containsNonWsTextDeep(ch)) return true;
    }
    return false;
}

QDomElement selectSingleAltBranch(const QDomElement &altEl)
{
    QDomElement fallback;
    QDomElement firstChoice;
    for (QDomElement ch = altEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = domLocalTag(ch);
        if (lt == QLatin1String("Choice")) {
            if (firstChoice.isNull()) firstChoice = ch;
            if (containsNonWsTextDeep(ch)) return ch;
        } else if (lt == QLatin1String("Fallback") && fallback.isNull()) {
            fallback = ch;
        }
    }
    return !firstChoice.isNull() ? firstChoice : fallback;
}

struct EditablePiece {
    int start = 0;
    int end = 0;
    int runIndex = -1;
    QDomElement runEl;
    QDomElement tEl;
};

struct EditableSegment {
    QString text;
    QList<EditablePiece> pieces;
};

struct EditableParagraph {
    QString partPath;
    QString partRole; // "body", "header", "footer"
    QString blockPath;
    bool inTable = false;
    QDomElement pEl;
    QList<EditableSegment> segments;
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

bool runHasProtectedNonTextContent(const QDomElement &runEl)
{
    for (QDomElement ch = runEl.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = domLocalTag(ch);
        if (lt != QLatin1String("rPr")) {
            return true;
        }
    }
    return false;
}

void collectParagraphSegments(const QDomElement &pEl, EditableParagraph &epOut)
{
    EditableSegment curSeg;
    auto flushSegment = [&]() {
        if (!curSeg.pieces.isEmpty()) {
            epOut.segments.append(curSeg);
            curSeg = EditableSegment{};
        }
    };

    int runIdxCounter = 0;
    bool inComplexField = false;

    std::function<void(const QDomElement &)> walkContainer = [&](const QDomElement &parent) {
        for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const QString lt = domLocalTag(ch);
            // Transparent boundaries: bookmarks, spell-check proofErr, comment range markers
            if (lt == QLatin1String("pPr") ||
                lt == QLatin1String("proofErr") ||
                lt == QLatin1String("bookmarkStart") ||
                lt == QLatin1String("bookmarkEnd") ||
                lt == QLatin1String("commentRangeStart") ||
                lt == QLatin1String("commentRangeEnd")) {
                continue;
            }
            if (lt == QLatin1String("AlternateContent")) {
                const QDomElement branch = selectSingleAltBranch(ch);
                if (!branch.isNull()) walkContainer(branch);
                continue;
            }
            // Protected boundaries: never span replacement across hyperlinks, tracked changes, math, or fields
            if (lt == QLatin1String("hyperlink") ||
                lt == QLatin1String("ins") ||
                lt == QLatin1String("del") ||
                lt == QLatin1String("oMath") ||
                lt == QLatin1String("oMathPara") ||
                lt == QLatin1String("fldSimple") ||
                lt == QLatin1String("sdt")) {
                flushSegment();
                continue;
            }
            if (lt == QLatin1String("r")) {
                const int rIdx = runIdxCounter++;
                // Check if this run contains field markers or protected media/breaks
                bool runStartsBreak = false;
                for (QDomElement rc = ch.firstChildElement(); !rc.isNull(); rc = rc.nextSiblingElement()) {
                    const QString rlt = domLocalTag(rc);
                    if (rlt == QLatin1String("fldChar")) {
                        const QString ft = domAttrLocal(rc, QStringLiteral("fldCharType")).trimmed().toLower();
                        if (ft == QLatin1String("begin")) inComplexField = true;
                        else if (ft == QLatin1String("end")) inComplexField = false;
                        runStartsBreak = true;
                    } else if (rlt == QLatin1String("instrText") ||
                               rlt == QLatin1String("delInstrText") ||
                               rlt == QLatin1String("drawing") ||
                               rlt == QLatin1String("pict") ||
                               rlt == QLatin1String("tab") ||
                               rlt == QLatin1String("br") ||
                               rlt == QLatin1String("cr") ||
                               rlt == QLatin1String("footnoteReference") ||
                               rlt == QLatin1String("endnoteReference")) {
                        runStartsBreak = true;
                    }
                }
                if (inComplexField || runStartsBreak) {
                    flushSegment();
                    continue;
                }
                for (QDomElement rc = ch.firstChildElement(); !rc.isNull(); rc = rc.nextSiblingElement()) {
                    if (domLocalTag(rc) == QLatin1String("t")) {
                        const QString pieceTxt = rc.text();
                        EditablePiece pc;
                        pc.start = curSeg.text.size();
                        pc.end = pc.start + pieceTxt.size();
                        pc.runIndex = rIdx;
                        pc.runEl = ch;
                        pc.tEl = rc;
                        curSeg.text += pieceTxt;
                        curSeg.pieces.append(pc);
                    }
                }
                continue;
            }
            flushSegment();
        }
    };

    walkContainer(pEl);
    flushSegment();
}

void collectPartEditableParagraphs(const QDomElement &container,
                                   const QString &partPath,
                                   const QString &partRole,
                                   const QString &basePath,
                                   bool inTable,
                                   QList<EditableParagraph> &out)
{
    int pIdx = 0;
    int tIdx = 0;
    int sIdx = 0;
    for (QDomElement ch = container.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = domLocalTag(ch);
        if (lt == QLatin1String("p")) {
            EditableParagraph ep;
            ep.partPath = partPath;
            ep.partRole = partRole;
            ep.blockPath = QStringLiteral("%1/p[%2]").arg(basePath).arg(pIdx++);
            ep.inTable = inTable;
            ep.pEl = ch;
            collectParagraphSegments(ch, ep);
            out.append(ep);
        } else if (lt == QLatin1String("tbl")) {
            const QString tPath = QStringLiteral("%1/tbl[%2]").arg(basePath).arg(tIdx++);
            int rIdx = 0;
            for (QDomElement tr = ch.firstChildElement(); !tr.isNull(); tr = tr.nextSiblingElement()) {
                if (domLocalTag(tr) != QLatin1String("tr")) continue;
                int cIdx = 0;
                for (QDomElement tc = tr.firstChildElement(); !tc.isNull(); tc = tc.nextSiblingElement()) {
                    if (domLocalTag(tc) != QLatin1String("tc")) continue;
                    const QString cPath = QStringLiteral("%1/tr[%2]/tc[%3]").arg(tPath).arg(rIdx).arg(cIdx++);
                    collectPartEditableParagraphs(tc, partPath, partRole, cPath, true, out);
                }
                rIdx++;
            }
        } else if (lt == QLatin1String("sdt")) {
            const QString sPath = QStringLiteral("%1/sdt[%2]").arg(basePath).arg(sIdx++);
            for (QDomElement sc = ch.firstChildElement(); !sc.isNull(); sc = sc.nextSiblingElement()) {
                if (domLocalTag(sc) == QLatin1String("sdtContent")) {
                    collectPartEditableParagraphs(sc, partPath, partRole, sPath + QStringLiteral("/sdtContent"), inTable, out);
                }
            }
        } else if (lt == QLatin1String("AlternateContent")) {
            const QDomElement branch = selectSingleAltBranch(ch);
            if (!branch.isNull()) {
                collectPartEditableParagraphs(branch, partPath, partRole, basePath + QStringLiteral("/AlternateContent"), inTable, out);
            }
        }
    }
}

bool paragraphMatchesScope(const EditableParagraph &ep, const QString &scopeRaw)
{
    const QString sc = scopeRaw.trimmed().toLower();
    if (sc.isEmpty() || sc == QLatin1String("all")) return true;
    if (sc == QLatin1String("body")) return ep.partRole == QLatin1String("body");
    if (sc == QLatin1String("headers")) return ep.partRole == QLatin1String("header");
    if (sc == QLatin1String("footers")) return ep.partRole == QLatin1String("footer");
    if (sc == QLatin1String("tables")) return ep.inTable;
    if (sc == QLatin1String("header_tables")) return ep.partRole == QLatin1String("header") && ep.inTable;
    if (sc == QLatin1String("footer_tables")) return ep.partRole == QLatin1String("footer") && ep.inTable;
    return ep.partPath.compare(scopeRaw.trimmed(), Qt::CaseInsensitive) == 0;
}

bool hasNonEmptyLocator(const AiWordLocator &loc)
{
    return !loc.paraId.trimmed().isEmpty() ||
           !loc.blockPath.trimmed().isEmpty() ||
           !loc.expectedFragment.trimmed().isEmpty();
}

struct PlannedMatch {
    QString opId;
    int opIndex = 0;
    int partIdx = 0;
    int paraIdx = 0;
    int segIdx = 0;
    int start = 0;
    int end = 0;
    QString oldText;
    QString newText;
    bool spannedMultipleRuns = false;
};

struct PartDomState {
    QString partPath;
    QString partRole;
    QDomDocument dom;
    QList<EditableParagraph> paragraphs;
    bool modified = false;
};

} // namespace

QJsonObject AiWordAppliedReplacement::toJson() const
{
    return QJsonObject{
        {QStringLiteral("op_id"), opId},
        {QStringLiteral("part_path"), partPath},
        {QStringLiteral("block_path"), blockPath},
        {QStringLiteral("start_offset"), startOffset},
        {QStringLiteral("end_offset"), endOffset},
        {QStringLiteral("old_text"), oldText},
        {QStringLiteral("new_text"), newText},
        {QStringLiteral("spanned_multiple_runs"), spannedMultipleRuns}
    };
}

QJsonObject AiWordBatchReplaceResult::toJson() const
{
    QJsonObject byOpObj;
    for (auto it = replacementsByOp.constBegin(); it != replacementsByOp.constEnd(); ++it) {
        byOpObj.insert(it.key(), it.value());
    }
    QJsonArray appliedArr;
    for (const AiWordAppliedReplacement &ar : applied) {
        appliedArr.append(ar.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("source_revision_sha256"), sourceRevisionSha256},
        {QStringLiteral("total_replacements"), totalReplacements},
        {QStringLiteral("replacements_by_op"), byOpObj},
        {QStringLiteral("applied"), appliedArr},
        {QStringLiteral("commit_report"), commitReport.toJson()},
        {QStringLiteral("error"), error}
    };
}

bool AiWordEditEngine::applyBatchReplacements(const AiWordBatchReplaceRequest &req,
                                              AiWordBatchReplaceResult &resOut)
{
    resOut = AiWordBatchReplaceResult{};
    resOut.outputPath = QDir::toNativeSeparators(req.outputPath);

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Пакетная замена Word отменена пользователем.");
        return false;
    }
    if (req.sourcePath.trimmed().isEmpty() || req.outputPath.trimmed().isEmpty()) {
        resOut.error = QStringLiteral("Укажите непустые пути sourcePath и outputPath.");
        return false;
    }
    if (req.ops.isEmpty()) {
        resOut.error = QStringLiteral("Список операций замены ops пуст.");
        return false;
    }

    // 1. Open immutable source snapshot via AiOoxmlPackage + AiWordDocumentModel
    AiOoxmlPackage pkg;
    QString openErr;
    if (!pkg.open(req.sourcePath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr)) {
        resOut.error = openErr;
        return false;
    }
    resOut.sourceRevisionSha256 = QString::fromLatin1(pkg.packageSha256().toHex());
    if (!req.expectedRevisionSha256.trimmed().isEmpty() &&
        resOut.sourceRevisionSha256.compare(req.expectedRevisionSha256.trimmed(), Qt::CaseInsensitive) != 0) {
        resOut.error = QStringLiteral("Хеш ревизии документа изменился (ожидался %1, фактически %2).")
                           .arg(req.expectedRevisionSha256.trimmed(), resOut.sourceRevisionSha256);
        return false;
    }

    AiWordDocumentModel model;
    if (!AiWordDocumentModel::loadFromPackage(pkg, model, &openErr)) {
        resOut.error = openErr;
        return false;
    }
    if (pkg.audit().hasDigitalSignatures && !req.allowDropSignatures) {
        resOut.error = QStringLiteral("Документ содержит электронную подпись; правка копии запрещена без явного разрешения на сброс подписи.");
        return false;
    }

    // 2. Load candidate editable XML parts (main body + headers + footers)
    QList<PartDomState> parts;
    auto addPart = [&](const QString &partPath, const QString &partRole, const QString &rootBase) -> bool {
        if (!pkg.hasPart(partPath)) return true;
        PartDomState st;
        st.partPath = partPath;
        st.partRole = partRole;
        if (!AiOoxmlPackage::setDomContentPreserveSpaces(st.dom, pkg.partBytes(partPath))) {
            resOut.error = QStringLiteral("Не удалось разобрать XML-часть '%1'.").arg(partPath);
            return false;
        }
        QDomElement rootContainer = st.dom.documentElement();
        if (partRole == QLatin1String("body")) {
            for (QDomElement ch = rootContainer.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                if (domLocalTag(ch) == QLatin1String("body")) {
                    rootContainer = ch;
                    break;
                }
            }
        }
        collectPartEditableParagraphs(rootContainer, partPath, partRole, rootBase, false, st.paragraphs);
        parts.append(st);
        return true;
    };

    const QString mainPart = !model.mainBody.partPath.isEmpty() ? model.mainBody.partPath : QStringLiteral("word/document.xml");
    if (!addPart(mainPart, QStringLiteral("body"), QStringLiteral("body"))) return false;
    for (const AiWordPartModel &hp : model.headers) {
        if (!addPart(hp.partPath, QStringLiteral("header"), QStringLiteral("hdr"))) return false;
    }
    for (const AiWordPartModel &fp : model.footers) {
        if (!addPart(fp.partPath, QStringLiteral("footer"), QStringLiteral("ftr"))) return false;
    }

    // 3. Phase 1: Resolve ALL operations against the initial snapshot before touching anything
    QList<PlannedMatch> allPlanned;
    for (int opIdx = 0; opIdx < req.ops.size(); ++opIdx) {
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Пакетная замена Word отменена пользователем.");
            return false;
        }
        const AiWordReplaceOp &op = req.ops.at(opIdx);
        const QString opId = op.opId.trimmed().isEmpty()
                                 ? QStringLiteral("op_%1").arg(opIdx + 1)
                                 : op.opId.trimmed();
        if (op.findText.isEmpty()) {
            resOut.error = QStringLiteral("Операция '%1' имеет пустой текст поиска findText.").arg(opId);
            return false;
        }

        QRegularExpression rx;
        if (op.useRegex) {
            QRegularExpression::PatternOptions opts = op.caseSensitive
                                                          ? QRegularExpression::NoPatternOption
                                                          : QRegularExpression::CaseInsensitiveOption;
            rx = QRegularExpression(op.findText, opts);
            if (!rx.isValid()) {
                resOut.error = QStringLiteral("Операция '%1' содержит некорректное регулярное выражение '%2': %3")
                                   .arg(opId, op.findText, rx.errorString());
                return false;
            }
        }

        bool filterByTargetPara = false;
        QString targetPartPath;
        QString targetBlockPath;
        if (hasNonEmptyLocator(op.targetLocator)) {
            bool ambig = false;
            const AiWordParagraph *targetP = model.findParagraphByLocator(op.targetLocator, &ambig);
            if (ambig) {
                resOut.error = QStringLiteral("Локатор операции '%1' неоднозначен (найдено >= 2 кандидатов).").arg(opId);
                return false;
            }
            if (!targetP) {
                resOut.error = QStringLiteral("Целевой абзац для операции '%1' не найден по локатору.").arg(opId);
                return false;
            }
            filterByTargetPara = true;
            targetPartPath = targetP->locator.partPath;
            targetBlockPath = targetP->locator.blockPath;
        }

        int opMatchedCount = 0;
        for (int ptIdx = 0; ptIdx < parts.size(); ++ptIdx) {
            const PartDomState &pt = parts.at(ptIdx);
            for (int pIdx = 0; pIdx < pt.paragraphs.size(); ++pIdx) {
                const EditableParagraph &ep = pt.paragraphs.at(pIdx);
                if (!paragraphMatchesScope(ep, op.scope)) continue;
                if (filterByTargetPara &&
                    (ep.partPath.compare(targetPartPath, Qt::CaseInsensitive) != 0 ||
                     ep.blockPath != targetBlockPath)) {
                    continue;
                }

                for (int sIdx = 0; sIdx < ep.segments.size(); ++sIdx) {
                    const EditableSegment &seg = ep.segments.at(sIdx);
                    if (seg.text.isEmpty()) continue;

                    if (op.useRegex) {
                        auto it = rx.globalMatch(seg.text);
                        while (it.hasNext()) {
                            const QRegularExpressionMatch m = it.next();
                            const int mStart = m.capturedStart();
                            const int mLen = m.capturedLength();
                            if (mLen <= 0) continue;
                            const int mEnd = mStart + mLen;

                            int firstPieceRun = -1;
                            bool multiRun = false;
                            for (const EditablePiece &pc : seg.pieces) {
                                if (pc.end > mStart && pc.start < mEnd) {
                                    if (firstPieceRun < 0) firstPieceRun = pc.runIndex;
                                    else if (pc.runIndex != firstPieceRun) multiRun = true;
                                }
                            }
                            allPlanned.append(PlannedMatch{
                                opId, opIdx, ptIdx, pIdx, sIdx, mStart, mEnd,
                                m.captured(0), op.replaceText, multiRun
                            });
                            opMatchedCount++;
                            if (op.maxReplacements > 0 && opMatchedCount >= op.maxReplacements) break;
                        }
                    } else {
                        const Qt::CaseSensitivity cs = op.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
                        int pos = 0;
                        while (pos <= seg.text.size() - op.findText.size()) {
                            const int idx = seg.text.indexOf(op.findText, pos, cs);
                            if (idx < 0) break;
                            const int mEnd = idx + op.findText.size();

                            int firstPieceRun = -1;
                            bool multiRun = false;
                            for (const EditablePiece &pc : seg.pieces) {
                                if (pc.end > idx && pc.start < mEnd) {
                                    if (firstPieceRun < 0) firstPieceRun = pc.runIndex;
                                    else if (pc.runIndex != firstPieceRun) multiRun = true;
                                }
                            }
                            allPlanned.append(PlannedMatch{
                                opId, opIdx, ptIdx, pIdx, sIdx, idx, mEnd,
                                seg.text.mid(idx, op.findText.size()), op.replaceText, multiRun
                            });
                            opMatchedCount++;
                            pos = mEnd;
                            if (op.maxReplacements > 0 && opMatchedCount >= op.maxReplacements) break;
                        }
                    }
                    if (op.maxReplacements > 0 && opMatchedCount >= op.maxReplacements) break;
                }
                if (op.maxReplacements > 0 && opMatchedCount >= op.maxReplacements) break;
            }
            if (op.maxReplacements > 0 && opMatchedCount >= op.maxReplacements) break;
        }

        resOut.replacementsByOp.insert(opId, opMatchedCount);
        if (op.requireMatch && opMatchedCount == 0) {
            resOut.error = QStringLiteral("Обязательная операция '%1' (поиск '%2') не нашла совпадений; пакет отменён без записи.")
                               .arg(opId, op.findText);
            return false;
        }
    }

    // 4. Verify zero overlapping ranges across ALL operations within the same segment
    {
        QHash<QString, QList<PlannedMatch>> bySegment;
        for (const PlannedMatch &pm : allPlanned) {
            const QString key = QStringLiteral("%1|%2|%3").arg(pm.partIdx).arg(pm.paraIdx).arg(pm.segIdx);
            bySegment[key].append(pm);
        }
        for (auto it = bySegment.begin(); it != bySegment.end(); ++it) {
            QList<PlannedMatch> &list = it.value();
            std::sort(list.begin(), list.end(), [](const PlannedMatch &a, const PlannedMatch &b) {
                if (a.start != b.start) return a.start < b.start;
                return a.end < b.end;
            });
            for (int i = 1; i < list.size(); ++i) {
                const PlannedMatch &prev = list.at(i - 1);
                const PlannedMatch &curr = list.at(i);
                if (curr.start < prev.end) {
                    const QString pPath = parts.at(curr.partIdx).paragraphs.at(curr.paraIdx).blockPath;
                    resOut.error = QStringLiteral("Обнаружено пересечение замен в '%1': '%2' (%3..%4) пересекается с '%5' (%6..%7).")
                                       .arg(pPath, prev.opId).arg(prev.start).arg(prev.end)
                                       .arg(curr.opId).arg(curr.start).arg(curr.end);
                    return false;
                }
            }
        }
    }

    // 5. Phase 2: Apply replacements in reverse offset order within each segment
    std::sort(allPlanned.begin(), allPlanned.end(), [](const PlannedMatch &a, const PlannedMatch &b) {
        if (a.partIdx != b.partIdx) return a.partIdx < b.partIdx;
        if (a.paraIdx != b.paraIdx) return a.paraIdx < b.paraIdx;
        if (a.segIdx != b.segIdx) return a.segIdx < b.segIdx;
        return a.start > b.start;
    });

    for (const PlannedMatch &pm : allPlanned) {
        PartDomState &pt = parts[pm.partIdx];
        EditableParagraph &ep = pt.paragraphs[pm.paraIdx];
        EditableSegment &seg = ep.segments[pm.segIdx];

        int firstIdx = -1;
        int lastIdx = -1;
        for (int i = 0; i < seg.pieces.size(); ++i) {
            const EditablePiece &pc = seg.pieces.at(i);
            if (pc.end > pm.start && pc.start < pm.end) {
                if (firstIdx < 0) firstIdx = i;
                lastIdx = i;
            }
        }
        if (firstIdx < 0) continue;

        if (firstIdx == lastIdx) {
            EditablePiece &pc = seg.pieces[firstIdx];
            const int localStart = pm.start - pc.start;
            const int localLen = pm.end - pm.start;
            QString curTxt = pc.tEl.text();
            curTxt.replace(localStart, localLen, pm.newText);
            setDomTextPreserve(pt.dom, pc.tEl, curTxt);
        } else {
            // Span across multiple runs/t-nodes: write replacement text into the first piece (preserving its run formatting),
            // trim or remove completely consumed subsequent pieces/runs safely.
            EditablePiece &firstPc = seg.pieces[firstIdx];
            const int firstLocalStart = pm.start - firstPc.start;
            const QString firstPrefix = firstPc.tEl.text().left(firstLocalStart);
            setDomTextPreserve(pt.dom, firstPc.tEl, firstPrefix + pm.newText);

            for (int k = lastIdx; k > firstIdx; --k) {
                EditablePiece &pc = seg.pieces[k];
                const int pieceLen = pc.end - pc.start;
                const int consumeEnd = qMin(pieceLen, pm.end - pc.start);
                const QString suffix = pc.tEl.text().mid(consumeEnd);
                if (!suffix.isEmpty()) {
                    setDomTextPreserve(pt.dom, pc.tEl, suffix);
                } else {
                    QDomNode parentRun = pc.tEl.parentNode();
                    parentRun.removeChild(pc.tEl);
                    if (!pc.runEl.isNull() && !runHasProtectedNonTextContent(pc.runEl)) {
                        QDomNode grandParent = pc.runEl.parentNode();
                        if (!grandParent.isNull()) grandParent.removeChild(pc.runEl);
                    }
                }
            }
        }

        pt.modified = true;
        resOut.totalReplacements++;
        resOut.applied.append(AiWordAppliedReplacement{
            pm.opId, ep.partPath, ep.blockPath, pm.start, pm.end, pm.oldText, pm.newText, pm.spannedMultipleRuns
        });
    }

    // 6. Phase 3: Commit only modified parts atomically via AiOoxmlPackage::commitDraftToFile
    QHash<QString, QByteArray> modParts;
    QSet<QString> allowedParts;
    for (const PartDomState &pt : parts) {
        if (!pt.modified) continue;
        QByteArray outBytes = pt.dom.toByteArray(-1);
        if (!outBytes.trimmed().startsWith("<?xml")) {
            outBytes.prepend("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n");
        }
        modParts.insert(pt.partPath, outBytes);
        allowedParts.insert(pt.partPath);
    }

    if (modParts.isEmpty()) {
        resOut.error = QStringLiteral("Ни одна часть документа не была изменена.");
        return false;
    }

    if (!pkg.commitDraftToFile(req.outputPath,
                               modParts,
                               allowedParts,
                               QSet<QString>{},
                               req.allowDropSignatures,
                               req.overwriteDest,
                               resOut.commitReport)) {
        resOut.error = resOut.commitReport.error;
        return false;
    }

    resOut.ok = true;
    return true;
}
