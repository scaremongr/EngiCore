#include "AiWordStructureEditor.h"
#include "AiOoxmlPackage.h"

#include "AiToolCancellation.h"

#include <QDir>
#include <QDomDocument>
#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <QVector>

namespace {

QString sLocalTag(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString t = el.tagName();
    const int c = t.indexOf(QLatin1Char(':'));
    return c >= 0 ? t.mid(c + 1) : t;
}

QString sAttrLocal(const QDomElement &el, const QString &localName)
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

QDomElement sFirstChildByLocal(const QDomElement &parent, const QString &localName)
{
    for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (sLocalTag(ch) == localName) return ch;
    }
    return {};
}

QList<QDomElement> sDirectChildrenByLocal(const QDomElement &parent, const QString &localName)
{
    QList<QDomElement> out;
    for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (sLocalTag(ch) == localName) out.append(ch);
    }
    return out;
}

int readCellGridSpan(const QDomElement &tc)
{
    const QDomElement tcPr = sFirstChildByLocal(tc, QStringLiteral("tcPr"));
    const QDomElement gs = sFirstChildByLocal(tcPr, QStringLiteral("gridSpan"));
    if (gs.isNull()) return 1;
    bool ok = false;
    const int val = sAttrLocal(gs, QStringLiteral("val")).toInt(&ok);
    return (ok && val >= 1) ? val : -1;
}

QString readCellVMerge(const QDomElement &tc, bool *hasVMergeOut = nullptr)
{
    const QDomElement tcPr = sFirstChildByLocal(tc, QStringLiteral("tcPr"));
    const QDomElement vm = sFirstChildByLocal(tcPr, QStringLiteral("vMerge"));
    if (vm.isNull()) {
        if (hasVMergeOut) *hasVMergeOut = false;
        return {};
    }
    if (hasVMergeOut) *hasVMergeOut = true;
    const QString v = sAttrLocal(vm, QStringLiteral("val")).trimmed().toLower();
    return v.isEmpty() ? QStringLiteral("continue") : v;
}

void ensureChildElement(QDomDocument &dom, QDomElement &parent, const QString &tagName, bool prepend)
{
    if (!sFirstChildByLocal(parent, tagName.mid(tagName.indexOf(QLatin1Char(':')) + 1)).isNull()) return;
    QDomElement el = dom.createElement(tagName);
    if (prepend && !parent.firstChild().isNull()) {
        parent.insertBefore(el, parent.firstChild());
    } else {
        parent.appendChild(el);
    }
}

void setTcWidth(QDomDocument &dom, QDomElement &tc, int widthDxa)
{
    ensureChildElement(dom, tc, QStringLiteral("w:tcPr"), true);
    QDomElement tcPr = sFirstChildByLocal(tc, QStringLiteral("tcPr"));
    QDomElement tcW = sFirstChildByLocal(tcPr, QStringLiteral("tcW"));
    if (tcW.isNull()) {
        tcW = dom.createElement(QStringLiteral("w:tcW"));
        if (!tcPr.firstChild().isNull()) tcPr.insertBefore(tcW, tcPr.firstChild());
        else tcPr.appendChild(tcW);
    }
    tcW.setAttribute(QStringLiteral("w:w"), QString::number(qMax(120, widthDxa)));
    tcW.setAttribute(QStringLiteral("w:type"), QStringLiteral("dxa"));
}

void setTcGridSpan(QDomDocument &dom, QDomElement &tc, int span)
{
    ensureChildElement(dom, tc, QStringLiteral("w:tcPr"), true);
    QDomElement tcPr = sFirstChildByLocal(tc, QStringLiteral("tcPr"));
    QDomElement existing = sFirstChildByLocal(tcPr, QStringLiteral("gridSpan"));
    if (span <= 1) {
        if (!existing.isNull()) tcPr.removeChild(existing);
        return;
    }
    if (existing.isNull()) {
        existing = dom.createElement(QStringLiteral("w:gridSpan"));
        const QDomElement tcW = sFirstChildByLocal(tcPr, QStringLiteral("tcW"));
        if (!tcW.isNull()) tcPr.insertAfter(existing, tcW);
        else tcPr.appendChild(existing);
    }
    existing.setAttribute(QStringLiteral("w:val"), QString::number(span));
}

void setTcVMerge(QDomDocument &dom, QDomElement &tc, const QString &mode /* "", "restart", "continue" */)
{
    ensureChildElement(dom, tc, QStringLiteral("w:tcPr"), true);
    QDomElement tcPr = sFirstChildByLocal(tc, QStringLiteral("tcPr"));
    QDomElement existing = sFirstChildByLocal(tcPr, QStringLiteral("vMerge"));
    if (mode.isEmpty()) {
        if (!existing.isNull()) tcPr.removeChild(existing);
        return;
    }
    if (existing.isNull()) {
        existing = dom.createElement(QStringLiteral("w:vMerge"));
        const QDomElement after = !sFirstChildByLocal(tcPr, QStringLiteral("gridSpan")).isNull()
                                      ? sFirstChildByLocal(tcPr, QStringLiteral("gridSpan"))
                                      : sFirstChildByLocal(tcPr, QStringLiteral("tcW"));
        if (!after.isNull()) tcPr.insertAfter(existing, after);
        else tcPr.appendChild(existing);
    }
    if (mode == QLatin1String("restart")) {
        existing.setAttribute(QStringLiteral("w:val"), QStringLiteral("restart"));
    } else {
        existing.removeAttribute(QStringLiteral("w:val"));
    }
}

QDomElement buildSimpleTc(QDomDocument &dom, int widthDxa, const QString &text)
{
    QDomElement tc = dom.createElement(QStringLiteral("w:tc"));
    QDomElement tcPr = dom.createElement(QStringLiteral("w:tcPr"));
    QDomElement tcW = dom.createElement(QStringLiteral("w:tcW"));
    tcW.setAttribute(QStringLiteral("w:w"), QString::number(qMax(120, widthDxa)));
    tcW.setAttribute(QStringLiteral("w:type"), QStringLiteral("dxa"));
    tcPr.appendChild(tcW);
    tc.appendChild(tcPr);

    QDomElement p = dom.createElement(QStringLiteral("w:p"));
    if (!text.isEmpty()) {
        QDomElement r = dom.createElement(QStringLiteral("w:r"));
        QDomElement t = dom.createElement(QStringLiteral("w:t"));
        t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
        t.appendChild(dom.createTextNode(text));
        r.appendChild(t);
        p.appendChild(r);
    }
    tc.appendChild(p);
    return tc;
}

QList<int> readTblGridWidths(const QDomElement &tblEl)
{
    QList<int> out;
    const QDomElement grid = sFirstChildByLocal(tblEl, QStringLiteral("tblGrid"));
    for (const QDomElement &gc : sDirectChildrenByLocal(grid, QStringLiteral("gridCol"))) {
        bool ok = false;
        const int w = sAttrLocal(gc, QStringLiteral("w")).toInt(&ok);
        out.append((ok && w > 0) ? w : 2000);
    }
    return out;
}

bool findCellAtVisualCol(const QDomElement &tr, int targetCol, QDomElement &cellOut, int &cellStartColOut, int &cellSpanOut)
{
    int col = 0;
    for (const QDomElement &tc : sDirectChildrenByLocal(tr, QStringLiteral("tc"))) {
        const int span = qMax(1, readCellGridSpan(tc));
        if (targetCol >= col && targetCol < col + span) {
            cellOut = tc;
            cellStartColOut = col;
            cellSpanOut = span;
            return true;
        }
        col += span;
    }
    return false;
}

QString extractFirstParagraphPlainText(const QDomElement &tc)
{
    const QDomElement p = sFirstChildByLocal(tc, QStringLiteral("p"));
    if (p.isNull()) return {};
    QString out;
    for (QDomElement ch = p.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (sLocalTag(ch) == QLatin1String("r")) {
            for (const QDomElement &t : sDirectChildrenByLocal(ch, QStringLiteral("t"))) {
                out += t.text();
            }
        }
    }
    return out;
}

struct IndexedPartDom {
    QString partPath;
    QDomDocument dom;
    QHash<QString, QDomElement> blockByPath;
    QHash<QString, QDomElement> paraById;
    bool modified = false;
    QList<QDomElement> touchedTables;
};

void indexBlockContainer(const QDomElement &container,
                         const QString &basePath,
                         IndexedPartDom &partOut)
{
    int pIdx = 0;
    int tIdx = 0;
    int sIdx = 0;
    for (QDomElement ch = container.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = sLocalTag(ch);
        if (lt == QLatin1String("p")) {
            const QString bp = QStringLiteral("%1/p[%2]").arg(basePath).arg(pIdx++);
            partOut.blockByPath.insert(bp, ch);
            const QString pid = sAttrLocal(ch, QStringLiteral("paraId")).trimmed();
            if (!pid.isEmpty() && !partOut.paraById.contains(pid)) {
                partOut.paraById.insert(pid, ch);
            }
        } else if (lt == QLatin1String("tbl")) {
            const QString bp = QStringLiteral("%1/tbl[%2]").arg(basePath).arg(tIdx++);
            partOut.blockByPath.insert(bp, ch);
            int rIdx = 0;
            for (const QDomElement &tr : sDirectChildrenByLocal(ch, QStringLiteral("tr"))) {
                int cIdx = 0;
                for (const QDomElement &tc : sDirectChildrenByLocal(tr, QStringLiteral("tc"))) {
                    const QString cp = QStringLiteral("%1/tr[%2]/tc[%3]").arg(bp).arg(rIdx).arg(cIdx++);
                    indexBlockContainer(tc, cp, partOut);
                }
                rIdx++;
            }
        } else if (lt == QLatin1String("sdt")) {
            const QString bp = QStringLiteral("%1/sdt[%2]").arg(basePath).arg(sIdx++);
            partOut.blockByPath.insert(bp, ch);
            for (const QDomElement &sc : sDirectChildrenByLocal(ch, QStringLiteral("sdtContent"))) {
                indexBlockContainer(sc, bp + QStringLiteral("/sdtContent"), partOut);
            }
        }
    }
}

struct ResolvedOp {
    AiWordStructureOp op;
    QString opId;
    int partIdx = 0;
    QDomElement targetEl;
    QDomElement anchorEl;
};

} // namespace

QJsonObject AiWordStructureEditResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("source_revision_sha256"), sourceRevisionSha256},
        {QStringLiteral("ops_applied"), opsApplied},
        {QStringLiteral("applied_op_ids"), QJsonArray::fromStringList(appliedOpIds)},
        {QStringLiteral("commit_report"), commitReport.toJson()},
        {QStringLiteral("error"), error}
    };
}

bool AiWordStructureEditor::validateTableGrid(const QDomElement &tblEl, QString *errOut)
{
    if (tblEl.isNull() || sLocalTag(tblEl) != QLatin1String("tbl")) {
        if (errOut) *errOut = QStringLiteral("Целевой узел не является таблицей <w:tbl>.");
        return false;
    }

    const QDomElement grid = sFirstChildByLocal(tblEl, QStringLiteral("tblGrid"));
    const QList<QDomElement> gridCols = sDirectChildrenByLocal(grid, QStringLiteral("gridCol"));
    if (gridCols.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Таблица не содержит <w:tblGrid>/<w:gridCol>.");
        return false;
    }
    for (int i = 0; i < gridCols.size(); ++i) {
        bool ok = false;
        const int w = sAttrLocal(gridCols.at(i), QStringLiteral("w")).toInt(&ok);
        if (!ok || w <= 0) {
            if (errOut) *errOut = QStringLiteral("Недопустимая ширина столбца %1 в <w:tblGrid>.").arg(i);
            return false;
        }
    }

    const QList<QDomElement> rows = sDirectChildrenByLocal(tblEl, QStringLiteral("tr"));
    if (rows.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Таблица должна содержать минимум одну строку <w:tr>.");
        return false;
    }

    const int expectedCols = gridCols.size();
    QVector<bool> vMergeActive(expectedCols, false);

    for (int r = 0; r < rows.size(); ++r) {
        const QList<QDomElement> cells = sDirectChildrenByLocal(rows.at(r), QStringLiteral("tc"));
        if (cells.isEmpty()) {
            if (errOut) *errOut = QStringLiteral("Строка %1 таблицы не содержит ни одной ячейки <w:tc>.").arg(r);
            return false;
        }
        int colSum = 0;
        for (int c = 0; c < cells.size(); ++c) {
            const QDomElement &tc = cells.at(c);
            const int span = readCellGridSpan(tc);
            if (span < 1 || colSum + span > expectedCols) {
                if (errOut) {
                    *errOut = QStringLiteral("Строка %1 выходит за пределы сетки (<w:gridCol> count=%2).")
                                  .arg(r).arg(expectedCols);
                }
                return false;
            }
            if (sFirstChildByLocal(tc, QStringLiteral("p")).isNull()) {
                if (errOut) {
                    *errOut = QStringLiteral("Ячейка [%1,%2] должна содержать хотя бы один <w:p>.").arg(r).arg(c);
                }
                return false;
            }
            bool hasVm = false;
            const QString vm = readCellVMerge(tc, &hasVm);
            if (hasVm && vm != QLatin1String("restart")) {
                for (int k = 0; k < span; ++k) {
                    if (!vMergeActive[colSum + k]) {
                        if (errOut) {
                            *errOut = QStringLiteral("Ячейка [%1,%2] имеет vMerge продолжения без предшествующего vMerge=restart.")
                                          .arg(r).arg(colSum + k);
                        }
                        return false;
                    }
                }
            } else {
                for (int k = 0; k < span; ++k) {
                    vMergeActive[colSum + k] = (hasVm && vm == QLatin1String("restart"));
                }
            }
            colSum += span;
        }
        if (colSum != expectedCols) {
            if (errOut) {
                *errOut = QStringLiteral("Несогласованная сетка таблицы: в строке %1 сумма столбцов=%2 вместо %3.")
                              .arg(r).arg(colSum).arg(expectedCols);
            }
            return false;
        }
    }
    return true;
}

bool AiWordStructureEditor::applyStructuralEdits(const AiWordStructureEditRequest &req,
                                                 AiWordStructureEditResult &resOut)
{
    resOut = AiWordStructureEditResult{};
    resOut.outputPath = QDir::toNativeSeparators(req.outputPath);

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Структурная правка Word отменена пользователем.");
        return false;
    }
    if (req.sourcePath.trimmed().isEmpty() || req.outputPath.trimmed().isEmpty()) {
        resOut.error = QStringLiteral("Укажите непустые пути sourcePath и outputPath.");
        return false;
    }
    if (req.ops.isEmpty()) {
        resOut.error = QStringLiteral("Список структурных операций ops пуст.");
        return false;
    }

    AiOoxmlPackage pkg;
    QString err;
    if (!pkg.open(req.sourcePath, AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
        resOut.error = err;
        return false;
    }
    resOut.sourceRevisionSha256 = QString::fromLatin1(pkg.packageSha256().toHex());
    if (!req.expectedRevisionSha256.trimmed().isEmpty() &&
        resOut.sourceRevisionSha256.compare(req.expectedRevisionSha256.trimmed(), Qt::CaseInsensitive) != 0) {
        resOut.error = QStringLiteral("Хеш ревизии документа изменился (ожидался %1, фактически %2).")
                           .arg(req.expectedRevisionSha256.trimmed(), resOut.sourceRevisionSha256);
        return false;
    }
    if (pkg.audit().hasDigitalSignatures && !req.allowDropSignatures) {
        resOut.error = QStringLiteral("Документ содержит электронную подпись; изменение запрещено без явного разрешения.");
        return false;
    }

    // Load required parts once and index ALL snapshot block paths before any mutation
    QList<IndexedPartDom> partStates;
    QHash<QString, int> partIdxByPathLower;

    auto ensurePartLoaded = [&](const QString &partPathRaw, int &idxOut) -> bool {
        const QString norm = AiOoxmlPackage::normalizePartPath(
            partPathRaw.trimmed().isEmpty() ? QStringLiteral("word/document.xml") : partPathRaw);
        const QString low = norm.toLower();
        if (partIdxByPathLower.contains(low)) {
            idxOut = partIdxByPathLower.value(low);
            return true;
        }
        if (!pkg.hasPart(norm)) {
            resOut.error = QStringLiteral("Часть '%1' отсутствует в пакете Word.").arg(norm);
            return false;
        }
        IndexedPartDom st;
        st.partPath = norm;
        if (!AiOoxmlPackage::setDomContentPreserveSpaces(st.dom, pkg.partBytes(norm))) {
            resOut.error = QStringLiteral("Не удалось разобрать XML-часть '%1'.").arg(norm);
            return false;
        }
        QDomElement rootContainer = st.dom.documentElement();
        QString basePrefix = QStringLiteral("body");
        if (low == QLatin1String("word/document.xml")) {
            rootContainer = sFirstChildByLocal(rootContainer, QStringLiteral("body"));
        } else if (low.contains(QStringLiteral("/header"))) {
            basePrefix = QStringLiteral("hdr");
        } else if (low.contains(QStringLiteral("/footer"))) {
            basePrefix = QStringLiteral("ftr");
        }
        if (rootContainer.isNull()) {
            resOut.error = QStringLiteral("В части '%1' не найден корневой контейнер блоков.").arg(norm);
            return false;
        }
        indexBlockContainer(rootContainer, basePrefix, st);
        idxOut = partStates.size();
        partIdxByPathLower.insert(low, idxOut);
        partStates.append(st);
        return true;
    };

    // Phase 1: Resolve EVERY op's target & anchor handles on the initial snapshot
    QList<ResolvedOp> resolvedOps;
    QSet<QString> deletedKeys;

    for (int i = 0; i < req.ops.size(); ++i) {
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Структурная правка Word отменена.");
            return false;
        }
        const AiWordStructureOp &op = req.ops.at(i);
        const QString opId = op.opId.trimmed().isEmpty()
                                 ? QStringLiteral("struct_op_%1").arg(i + 1)
                                 : op.opId.trimmed();
        int pIdx = -1;
        if (!ensurePartLoaded(op.partPath, pIdx)) return false;
        const IndexedPartDom &pt = partStates.at(pIdx);

        QDomElement targetEl;
        if (!op.targetParaId.trimmed().isEmpty()) {
            targetEl = pt.paraById.value(op.targetParaId.trimmed());
        }
        if (targetEl.isNull() && !op.targetBlockPath.trimmed().isEmpty()) {
            targetEl = pt.blockByPath.value(op.targetBlockPath.trimmed());
        }
        if (targetEl.isNull()) {
            resOut.error = QStringLiteral("Операция '%1': целевой узел ('%2') не найден в исходном снимке '%3'.")
                               .arg(opId, op.targetBlockPath.isEmpty() ? op.targetParaId : op.targetBlockPath, pt.partPath);
            return false;
        }

        const QString targetKey = QStringLiteral("%1|%2").arg(pIdx).arg(
            op.targetBlockPath.isEmpty() ? op.targetParaId : op.targetBlockPath);
        if (deletedKeys.contains(targetKey)) {
            resOut.error = QStringLiteral("Конфликт операций: '%1' обращается к уже удаляемому блоку '%2'.")
                               .arg(opId, op.targetBlockPath);
            return false;
        }

        ResolvedOp ro;
        ro.op = op;
        ro.opId = opId;
        ro.partIdx = pIdx;
        ro.targetEl = targetEl;

        if (op.kind == AiWordStructureOp::Kind::MoveBlock) {
            if (op.anchorBlockPath.trimmed().isEmpty()) {
                resOut.error = QStringLiteral("Операция MoveBlock '%1' требует anchorBlockPath.").arg(opId);
                return false;
            }
            ro.anchorEl = pt.blockByPath.value(op.anchorBlockPath.trimmed());
            if (ro.anchorEl.isNull()) {
                resOut.error = QStringLiteral("Операция MoveBlock '%1': якорный блок '%2' не найден.")
                                   .arg(opId, op.anchorBlockPath);
                return false;
            }
            if (ro.anchorEl == ro.targetEl) {
                resOut.error = QStringLiteral("Операция MoveBlock '%1': цель и якорь совпадают.").arg(opId);
                return false;
            }
            const QString anchorKey = QStringLiteral("%1|%2").arg(pIdx).arg(op.anchorBlockPath.trimmed());
            if (deletedKeys.contains(anchorKey)) {
                resOut.error = QStringLiteral("Конфликт MoveBlock '%1': якорный блок '%2' удаляется.")
                                   .arg(opId, op.anchorBlockPath);
                return false;
            }
        } else if (op.kind == AiWordStructureOp::Kind::DeleteBlock) {
            deletedKeys.insert(targetKey);
        }

        resolvedOps.append(ro);
    }

    // Phase 2: Execute mutations using pre-resolved DOM node handles
    for (const ResolvedOp &ro : resolvedOps) {
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Структурная правка Word отменена.");
            return false;
        }
        IndexedPartDom &pt = partStates[ro.partIdx];
        QDomDocument &dom = pt.dom;
        QDomElement target = ro.targetEl;
        const AiWordStructureOp &op = ro.op;

        auto markTableTouched = [&](const QDomElement &tbl) {
            if (!pt.touchedTables.contains(tbl)) pt.touchedTables.append(tbl);
            pt.modified = true;
        };

        switch (op.kind) {
        case AiWordStructureOp::Kind::DeleteBlock: {
            QDomNode parent = target.parentNode();
            if (parent.isNull()) {
                resOut.error = QStringLiteral("DeleteBlock '%1': у узла нет родителя.").arg(ro.opId);
                return false;
            }
            // If deleting a paragraph carrying <w:sectPr>, preserve section break cleanly as an empty spacer
            const QDomElement pPr = sFirstChildByLocal(target, QStringLiteral("pPr"));
            const QDomElement sectPr = (sLocalTag(target) == QLatin1String("p"))
                                           ? sFirstChildByLocal(pPr, QStringLiteral("sectPr"))
                                           : QDomElement();
            if (!sectPr.isNull()) {
                QDomElement replacement = dom.createElement(QStringLiteral("w:p"));
                QDomElement npPr = dom.createElement(QStringLiteral("w:pPr"));
                npPr.appendChild(sectPr.cloneNode(true));
                replacement.appendChild(npPr);
                parent.replaceChild(replacement, target);
            } else {
                parent.removeChild(target);
            }
            pt.modified = true;
            break;
        }
        case AiWordStructureOp::Kind::MoveBlock: {
            QDomNode anchorParent = ro.anchorEl.parentNode();
            if (anchorParent.isNull() || anchorParent != target.parentNode()) {
                resOut.error = QStringLiteral("MoveBlock '%1': поддерживается перенос блоков внутри общего контейнера.")
                                   .arg(ro.opId);
                return false;
            }
            if (op.insertBefore) {
                anchorParent.insertBefore(target, ro.anchorEl);
            } else {
                anchorParent.insertAfter(target, ro.anchorEl);
            }
            pt.modified = true;
            break;
        }
        case AiWordStructureOp::Kind::EditCellTextPreservingChildren: {
            if (sLocalTag(target) != QLatin1String("tbl")) {
                resOut.error = QStringLiteral("EditCellText '%1': цель не является таблицей.").arg(ro.opId);
                return false;
            }
            const QList<QDomElement> rows = sDirectChildrenByLocal(target, QStringLiteral("tr"));
            if (op.rowIndex < 0 || op.rowIndex >= rows.size()) {
                resOut.error = QStringLiteral("EditCellText '%1': строка %2 вне диапазона (0..%3).")
                                   .arg(ro.opId).arg(op.rowIndex).arg(rows.size() - 1);
                return false;
            }
            QDomElement tc;
            int sc = 0, sp = 1;
            if (!findCellAtVisualCol(rows.at(op.rowIndex), op.colIndex, tc, sc, sp)) {
                resOut.error = QStringLiteral("EditCellText '%1': столбец %2 в строке %3 не найден.")
                                   .arg(ro.opId).arg(op.colIndex).arg(op.rowIndex);
                return false;
            }
            QDomElement p = sFirstChildByLocal(tc, QStringLiteral("p"));
            if (p.isNull()) {
                p = dom.createElement(QStringLiteral("w:p"));
                const QDomElement tcPr = sFirstChildByLocal(tc, QStringLiteral("tcPr"));
                if (!tcPr.isNull()) tc.insertAfter(p, tcPr);
                else tc.insertBefore(p, tc.firstChild());
            }
            // Remove direct plain-text <w:r> nodes in first <w:p> (preserving bookmarks, hyperlinks, drawings, nested tables!)
            QDomElement preservedRPr;
            QList<QDomElement> plainRunsToRemove;
            QDomElement insertAfterRef;
            for (QDomElement ch = p.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                const QString lt = sLocalTag(ch);
                if (lt == QLatin1String("pPr") || lt == QLatin1String("bookmarkStart")) {
                    insertAfterRef = ch;
                } else if (lt == QLatin1String("r")) {
                    bool hasProtected = false;
                    for (QDomElement rc = ch.firstChildElement(); !rc.isNull(); rc = rc.nextSiblingElement()) {
                        const QString rlt = sLocalTag(rc);
                        if (rlt != QLatin1String("rPr") && rlt != QLatin1String("t")) {
                            hasProtected = true;
                            break;
                        }
                    }
                    if (!hasProtected) {
                        if (preservedRPr.isNull()) {
                            preservedRPr = sFirstChildByLocal(ch, QStringLiteral("rPr"));
                        }
                        plainRunsToRemove.append(ch);
                    }
                }
            }
            for (const QDomElement &rem : plainRunsToRemove) {
                p.removeChild(rem);
            }
            QDomElement newR = dom.createElement(QStringLiteral("w:r"));
            if (!preservedRPr.isNull()) newR.appendChild(preservedRPr.cloneNode(true));
            QDomElement newT = dom.createElement(QStringLiteral("w:t"));
            newT.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
            newT.appendChild(dom.createTextNode(op.cellText));
            newR.appendChild(newT);
            if (!insertAfterRef.isNull()) p.insertAfter(newR, insertAfterRef);
            else if (!p.firstChild().isNull()) p.insertBefore(newR, p.firstChild());
            else p.appendChild(newR);

            markTableTouched(target);
            break;
        }
        case AiWordStructureOp::Kind::InsertTableRow: {
            if (sLocalTag(target) != QLatin1String("tbl")) {
                resOut.error = QStringLiteral("InsertTableRow '%1': цель не является таблицей.").arg(ro.opId);
                return false;
            }
            const QList<int> colWidths = readTblGridWidths(target);
            if (colWidths.isEmpty()) {
                resOut.error = QStringLiteral("InsertTableRow '%1': отсутствует <w:tblGrid>.").arg(ro.opId);
                return false;
            }
            const QList<QDomElement> rows = sDirectChildrenByLocal(target, QStringLiteral("tr"));
            if (rows.isEmpty()) {
                resOut.error = QStringLiteral("InsertTableRow '%1': таблица не имеет строк.").arg(ro.opId);
                return false;
            }
            const int anchorIdx = (op.rowIndex < 0) ? (rows.size() - 1) : qBound(0, op.rowIndex, rows.size() - 1);
            QDomElement newTr = dom.createElement(QStringLiteral("w:tr"));
            for (int c = 0; c < colWidths.size(); ++c) {
                newTr.appendChild(buildSimpleTc(dom, colWidths.at(c), op.rowTexts.value(c)));
            }
            if (op.insertBefore && op.rowIndex >= 0) {
                target.insertBefore(newTr, rows.at(anchorIdx));
            } else {
                target.insertAfter(newTr, rows.at(anchorIdx));
            }
            markTableTouched(target);
            break;
        }
        case AiWordStructureOp::Kind::DeleteTableRow: {
            if (sLocalTag(target) != QLatin1String("tbl")) {
                resOut.error = QStringLiteral("DeleteTableRow '%1': цель не является таблицей.").arg(ro.opId);
                return false;
            }
            const QList<QDomElement> rows = sDirectChildrenByLocal(target, QStringLiteral("tr"));
            if (rows.size() <= 1 || op.rowIndex < 0 || op.rowIndex >= rows.size()) {
                resOut.error = QStringLiteral("DeleteTableRow '%1': невозможно удалить строку %2 (всего строк=%3).")
                                   .arg(ro.opId).arg(op.rowIndex).arg(rows.size());
                return false;
            }
            // If deleted row started a vMerge on next row, clear continuation or promote to restart
            if (op.rowIndex + 1 < rows.size()) {
                for (QDomElement nextTc : sDirectChildrenByLocal(rows.at(op.rowIndex + 1), QStringLiteral("tc"))) {
                    bool hasVm = false;
                    if (readCellVMerge(nextTc, &hasVm) == QLatin1String("continue")) {
                        setTcVMerge(dom, nextTc, QString());
                    }
                }
            }
            target.removeChild(rows.at(op.rowIndex));
            markTableTouched(target);
            break;
        }
        case AiWordStructureOp::Kind::InsertTableColumn: {
            if (sLocalTag(target) != QLatin1String("tbl")) {
                resOut.error = QStringLiteral("InsertTableColumn '%1': цель не является таблицей.").arg(ro.opId);
                return false;
            }
            QDomElement grid = sFirstChildByLocal(target, QStringLiteral("tblGrid"));
            const QList<QDomElement> gridCols = sDirectChildrenByLocal(grid, QStringLiteral("gridCol"));
            if (gridCols.isEmpty()) {
                resOut.error = QStringLiteral("InsertTableColumn '%1': отсутствует <w:tblGrid>.").arg(ro.opId);
                return false;
            }
            const int insCol = (op.colIndex < 0)
                                   ? gridCols.size()
                                   : qBound(0, op.insertBefore ? op.colIndex : (op.colIndex + 1), gridCols.size());
            const int w = qMax(240, op.newColWidthDxa);
            QDomElement newGc = dom.createElement(QStringLiteral("w:gridCol"));
            newGc.setAttribute(QStringLiteral("w:w"), QString::number(w));
            if (insCol < gridCols.size()) grid.insertBefore(newGc, gridCols.at(insCol));
            else grid.appendChild(newGc);

            const QList<QDomElement> rows = sDirectChildrenByLocal(target, QStringLiteral("tr"));
            for (int r = 0; r < rows.size(); ++r) {
                QDomElement rowEl = rows.at(r);
                const QList<QDomElement> cells = sDirectChildrenByLocal(rowEl, QStringLiteral("tc"));
                int curCol = 0;
                QDomElement beforeTc;
                for (const QDomElement &tc : cells) {
                    const int span = qMax(1, readCellGridSpan(tc));
                    if (insCol > curCol && insCol < curCol + span) {
                        // Inserting inside horizontally merged cell -> widen gridSpan instead of corrupting grid!
                        QDomElement modTc = tc;
                        setTcGridSpan(dom, modTc, span + 1);
                        beforeTc = QDomElement();
                        curCol = -1;
                        break;
                    }
                    if (insCol == curCol) {
                        beforeTc = tc;
                        break;
                    }
                    curCol += span;
                }
                if (curCol != -1) {
                    QDomElement newTc = buildSimpleTc(dom, w, op.rowTexts.value(r));
                    if (!beforeTc.isNull()) rowEl.insertBefore(newTc, beforeTc);
                    else rowEl.appendChild(newTc);
                }
            }
            markTableTouched(target);
            break;
        }
        case AiWordStructureOp::Kind::DeleteTableColumn: {
            if (sLocalTag(target) != QLatin1String("tbl")) {
                resOut.error = QStringLiteral("DeleteTableColumn '%1': цель не является таблицей.").arg(ro.opId);
                return false;
            }
            QDomElement grid = sFirstChildByLocal(target, QStringLiteral("tblGrid"));
            const QList<QDomElement> gridCols = sDirectChildrenByLocal(grid, QStringLiteral("gridCol"));
            if (gridCols.size() <= 1 || op.colIndex < 0 || op.colIndex >= gridCols.size()) {
                resOut.error = QStringLiteral("DeleteTableColumn '%1': некорректный индекс столбца %2 (всего %3).")
                                   .arg(ro.opId).arg(op.colIndex).arg(gridCols.size());
                return false;
            }
            grid.removeChild(gridCols.at(op.colIndex));
            const QList<QDomElement> rows = sDirectChildrenByLocal(target, QStringLiteral("tr"));
            for (QDomElement rowEl : rows) {
                QDomElement tc;
                int startCol = 0, span = 1;
                if (findCellAtVisualCol(rowEl, op.colIndex, tc, startCol, span)) {
                    if (span > 1) {
                        setTcGridSpan(dom, tc, span - 1);
                    } else {
                        rowEl.removeChild(tc);
                    }
                }
            }
            markTableTouched(target);
            break;
        }
        case AiWordStructureOp::Kind::SetColumnWidths: {
            if (sLocalTag(target) != QLatin1String("tbl")) {
                resOut.error = QStringLiteral("SetColumnWidths '%1': цель не является таблицей.").arg(ro.opId);
                return false;
            }
            QDomElement grid = sFirstChildByLocal(target, QStringLiteral("tblGrid"));
            const QList<QDomElement> gridCols = sDirectChildrenByLocal(grid, QStringLiteral("gridCol"));
            if (op.colWidthsDxa.size() != gridCols.size()) {
                resOut.error = QStringLiteral("SetColumnWidths '%1': передано %2 ширин, но в таблице %3 столбцов.")
                                   .arg(ro.opId).arg(op.colWidthsDxa.size()).arg(gridCols.size());
                return false;
            }
            for (int w : op.colWidthsDxa) {
                if (w <= 0) {
                    resOut.error = QStringLiteral("SetColumnWidths '%1': ширина столбца должна быть > 0.").arg(ro.opId);
                    return false;
                }
            }
            for (int c = 0; c < gridCols.size(); ++c) {
                QDomElement gc = gridCols.at(c);
                gc.setAttribute(QStringLiteral("w:w"), QString::number(op.colWidthsDxa.at(c)));
            }
            for (QDomElement rowEl : sDirectChildrenByLocal(target, QStringLiteral("tr"))) {
                int col = 0;
                for (QDomElement tc : sDirectChildrenByLocal(rowEl, QStringLiteral("tc"))) {
                    const int span = qMax(1, readCellGridSpan(tc));
                    int wSum = 0;
                    for (int k = 0; k < span && col + k < op.colWidthsDxa.size(); ++k) {
                        wSum += op.colWidthsDxa.at(col + k);
                    }
                    setTcWidth(dom, tc, wSum);
                    col += span;
                }
            }
            markTableTouched(target);
            break;
        }
        case AiWordStructureOp::Kind::MergeCells: {
            if (sLocalTag(target) != QLatin1String("tbl")) {
                resOut.error = QStringLiteral("MergeCells '%1': цель не является таблицей.").arg(ro.opId);
                return false;
            }
            const QList<int> colWidths = readTblGridWidths(target);
            const QList<QDomElement> rows = sDirectChildrenByLocal(target, QStringLiteral("tr"));
            if (op.rowIndex < 0 || op.endRowIndex >= rows.size() || op.rowIndex > op.endRowIndex ||
                op.colIndex < 0 || op.endColIndex >= colWidths.size() || op.colIndex > op.endColIndex ||
                (op.rowIndex == op.endRowIndex && op.colIndex == op.endColIndex)) {
                resOut.error = QStringLiteral("MergeCells '%1': недопустимый диапазон (%2,%3)..(%4,%5).")
                                   .arg(ro.opId).arg(op.rowIndex).arg(op.colIndex).arg(op.endRowIndex).arg(op.endColIndex);
                return false;
            }
            const int hSpan = op.endColIndex - op.colIndex + 1;
            int mergedWidthSum = 0;
            for (int c = op.colIndex; c <= op.endColIndex; ++c) mergedWidthSum += colWidths.at(c);

            for (int r = op.rowIndex; r <= op.endRowIndex; ++r) {
                QDomElement rowEl = rows.at(r);
                QList<QDomElement> cellsToAbsorb;
                QDomElement anchorTc;
                int curCol = 0;
                for (const QDomElement &tc : sDirectChildrenByLocal(rowEl, QStringLiteral("tc"))) {
                    const int span = qMax(1, readCellGridSpan(tc));
                    if (curCol == op.colIndex && span == 1) {
                        anchorTc = tc;
                    } else if (curCol > op.colIndex && curCol + span - 1 <= op.endColIndex && span == 1) {
                        cellsToAbsorb.append(tc);
                    } else if (!(curCol + span <= op.colIndex || curCol > op.endColIndex)) {
                        resOut.error = QStringLiteral("MergeCells '%1': конфликт с существующим объединением в строке %2.")
                                           .arg(ro.opId).arg(r);
                        return false;
                    }
                    curCol += span;
                }
                if (anchorTc.isNull() || cellsToAbsorb.size() != (hSpan - 1)) {
                    resOut.error = QStringLiteral("MergeCells '%1': некорректные ячейки для объединения в строке %2.")
                                       .arg(ro.opId).arg(r);
                    return false;
                }
                for (const QDomElement &absTc : cellsToAbsorb) {
                    rowEl.removeChild(absTc);
                }
                setTcWidth(dom, anchorTc, mergedWidthSum);
                if (hSpan > 1) setTcGridSpan(dom, anchorTc, hSpan);
                if (op.endRowIndex > op.rowIndex) {
                    setTcVMerge(dom, anchorTc, (r == op.rowIndex) ? QStringLiteral("restart") : QStringLiteral("continue"));
                }
            }
            markTableTouched(target);
            break;
        }
        case AiWordStructureOp::Kind::SplitCell: {
            if (sLocalTag(target) != QLatin1String("tbl")) {
                resOut.error = QStringLiteral("SplitCell '%1': цель не является таблицей.").arg(ro.opId);
                return false;
            }
            const QList<int> colWidths = readTblGridWidths(target);
            const QList<QDomElement> rows = sDirectChildrenByLocal(target, QStringLiteral("tr"));
            if (op.rowIndex < 0 || op.rowIndex >= rows.size() || op.colIndex < 0 || op.colIndex >= colWidths.size()) {
                resOut.error = QStringLiteral("SplitCell '%1': координаты (%2,%3) вне таблицы.")
                                   .arg(ro.opId).arg(op.rowIndex).arg(op.colIndex);
                return false;
            }
            QDomElement startTc;
            int sc = 0, span = 1;
            if (!findCellAtVisualCol(rows.at(op.rowIndex), op.colIndex, startTc, sc, span)) {
                resOut.error = QStringLiteral("SplitCell '%1': ячейка (%2,%3) не найдена.")
                                   .arg(ro.opId).arg(op.rowIndex).arg(op.colIndex);
                return false;
            }
            bool hasVm = false;
            const QString vm = readCellVMerge(startTc, &hasVm);
            const int endR = [&]() {
                if (!hasVm || vm != QLatin1String("restart")) return op.rowIndex;
                int lastR = op.rowIndex;
                for (int r = op.rowIndex + 1; r < rows.size(); ++r) {
                    QDomElement nextTc;
                    int nsc = 0, nsp = 1;
                    if (!findCellAtVisualCol(rows.at(r), sc, nextTc, nsc, nsp)) break;
                    bool nvm = false;
                    if (readCellVMerge(nextTc, &nvm) == QLatin1String("continue")) lastR = r;
                    else break;
                }
                return lastR;
            }();

            for (int r = op.rowIndex; r <= endR; ++r) {
                QDomElement rowEl = rows.at(r);
                QDomElement rowTc;
                int rsc = 0, rspan = 1;
                if (!findCellAtVisualCol(rowEl, sc, rowTc, rsc, rspan)) continue;
                setTcVMerge(dom, rowTc, QString());
                if (rspan > 1) {
                    setTcGridSpan(dom, rowTc, 1);
                    setTcWidth(dom, rowTc, colWidths.value(sc, 2000));
                    QDomElement after = rowTc;
                    for (int k = 1; k < rspan; ++k) {
                        QDomElement splitTc = buildSimpleTc(dom, colWidths.value(sc + k, 2000), QString());
                        rowEl.insertAfter(splitTc, after);
                        after = splitTc;
                    }
                }
            }
            markTableTouched(target);
            break;
        }
        }
        resOut.appliedOpIds.append(ro.opId);
        resOut.opsApplied++;
    }

    // Phase 3: Validate EVERY touched table grid strictly BEFORE touching disk!
    for (const IndexedPartDom &pt : partStates) {
        if (!pt.modified) continue;
        for (const QDomElement &tbl : pt.touchedTables) {
            QString gridErr;
            if (!validateTableGrid(tbl, &gridErr)) {
                resOut.error = QStringLiteral("Нарушена сетка таблицы после правки в '%1': %2")
                                   .arg(pt.partPath, gridErr);
                resOut.opsApplied = 0;
                resOut.appliedOpIds.clear();
                return false;
            }
        }
    }

    // Phase 4: Commit ONLY modified parts atomically via AiOoxmlPackage::commitDraftToFile
    QHash<QString, QByteArray> modParts;
    QSet<QString> allowedParts;
    for (const IndexedPartDom &pt : partStates) {
        if (!pt.modified) continue;
        QByteArray outBytes = pt.dom.toByteArray(-1);
        if (!outBytes.trimmed().startsWith("<?xml")) {
            outBytes.prepend("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n");
        }
        modParts.insert(pt.partPath, outBytes);
        allowedParts.insert(pt.partPath);
    }

    if (modParts.isEmpty()) {
        resOut.error = QStringLiteral("Ни одна часть документа не изменилась.");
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
        resOut.opsApplied = 0;
        resOut.appliedOpIds.clear();
        return false;
    }

    resOut.ok = true;
    return true;
}
