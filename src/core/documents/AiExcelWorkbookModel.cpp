#include "AiExcelWorkbookModel.h"

#include "AiToolCancellation.h"

#include <QDomDocument>
#include <QJsonArray>
#include <QRegularExpression>
#include <algorithm>
#include <functional>

namespace {

qint64 xlCellKey(int row, int col)
{
    return (static_cast<qint64>(row) << 20) | static_cast<qint64>(col);
}

QString xlLocalTag(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString t = el.tagName();
    const int c = t.indexOf(QLatin1Char(':'));
    return c >= 0 ? t.mid(c + 1) : t;
}

QString xlAttrLocal(const QDomElement &el, const QString &localName)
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

QDomElement xlFirstChildByLocal(const QDomElement &parent, const QString &localName)
{
    for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (xlLocalTag(ch) == localName) return ch;
    }
    return {};
}

QList<QDomElement> xlDirectChildrenByLocal(const QDomElement &parent, const QString &localName)
{
    QList<QDomElement> out;
    for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (xlLocalTag(ch) == localName) out.append(ch);
    }
    return out;
}

bool parseCellCoord(const QString &refRaw, int &rowOut, int &colOut)
{
    static const QRegularExpression re(QStringLiteral("^\\$?([A-Za-z]{1,3})\\$?(\\d{1,7})$"));
    const auto m = re.match(refRaw.trimmed());
    if (!m.hasMatch()) return false;
    const QString colStr = m.captured(1).toUpper();
    int col = 0;
    for (const QChar ch : colStr) {
        col = col * 26 + (ch.unicode() - 'A' + 1);
    }
    bool ok = false;
    const int row = m.captured(2).toInt(&ok);
    if (!ok || row <= 0 || col <= 0) return false;
    rowOut = row;
    colOut = col;
    return true;
}

QString colNumToLetters(int col)
{
    QString out;
    int n = col;
    while (n > 0) {
        const int rem = (n - 1) % 26;
        out.prepend(QChar('A' + rem));
        n = (n - 1) / 26;
    }
    return out;
}

QString makeCellRef(int row, int col)
{
    return colNumToLetters(col) + QString::number(row);
}

QString makeFullAddr(const QString &sheetName, const QString &cellRef)
{
    return sheetName + QLatin1Char('!') + cellRef.toUpper();
}

QString stripStringLiterals(const QString &formula)
{
    QString out;
    out.reserve(formula.size());
    bool inStr = false;
    for (int i = 0; i < formula.size(); ++i) {
        const QChar c = formula.at(i);
        if (c == QLatin1Char('"')) {
            if (inStr && i + 1 < formula.size() && formula.at(i + 1) == QLatin1Char('"')) {
                out.append(QLatin1Char(' '));
                out.append(QLatin1Char(' '));
                ++i;
            } else {
                inStr = !inStr;
                out.append(QLatin1Char(' '));
            }
        } else {
            out.append(inStr ? QLatin1Char(' ') : c);
        }
    }
    return out;
}

// Shifts relative cell references inside a shared formula expression by (deltaRow, deltaCol),
// keeping $-anchored coordinates fixed and ignoring quoted string literals.
QString expandSharedFormulaExpr(const QString &masterExpr, int deltaRow, int deltaCol)
{
    if (deltaRow == 0 && deltaCol == 0) return masterExpr;
    static const QRegularExpression cellRe(
        QStringLiteral("(?<![A-Za-z0-9_\\.\\$])(\\$?)([A-Z]{1,3})(\\$?)(\\d{1,7})(?![A-Za-z0-9_\\(])"));

    QString out;
    out.reserve(masterExpr.size() + 16);
    int i = 0;
    while (i < masterExpr.size()) {
        if (masterExpr.at(i) == QLatin1Char('"')) {
            const int strStart = i++;
            while (i < masterExpr.size()) {
                if (masterExpr.at(i) == QLatin1Char('"')) {
                    if (i + 1 < masterExpr.size() && masterExpr.at(i + 1) == QLatin1Char('"')) {
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                ++i;
            }
            out.append(masterExpr.mid(strStart, i - strStart));
            continue;
        }
        int nextQuote = masterExpr.indexOf(QLatin1Char('"'), i);
        if (nextQuote < 0) nextQuote = masterExpr.size();
        const QString seg = masterExpr.mid(i, nextQuote - i);

        int lastPos = 0;
        auto it = cellRe.globalMatch(seg);
        while (it.hasNext()) {
            const auto m = it.next();
            out.append(seg.mid(lastPos, m.capturedStart() - lastPos));
            const bool colAbs = !m.captured(1).isEmpty();
            const QString colStr = m.captured(2);
            const bool rowAbs = !m.captured(3).isEmpty();
            const int origRow = m.captured(4).toInt();

            int origCol = 0;
            for (const QChar ch : colStr) origCol = origCol * 26 + (ch.unicode() - 'A' + 1);

            const int newCol = colAbs ? origCol : qMax(1, origCol + deltaCol);
            const int newRow = rowAbs ? origRow : qMax(1, origRow + deltaRow);
            out.append(m.captured(1));
            out.append(colNumToLetters(newCol));
            out.append(m.captured(3));
            out.append(QString::number(newRow));
            lastPos = m.capturedEnd();
        }
        out.append(seg.mid(lastPos));
        i = nextQuote;
    }
    return out;
}

QList<QPair<int, int>> parseMergeBounds(const QString &refStr)
{
    const QStringList parts = refStr.trimmed().split(QLatin1Char(':'));
    int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
    if (parts.size() >= 1 && parseCellCoord(parts.at(0), r1, c1)) {
        if (parts.size() >= 2 && parseCellCoord(parts.at(1), r2, c2)) {
            return {{qMin(r1, r2), qMin(c1, c2)}, {qMax(r1, r2), qMax(c1, c2)}};
        }
        return {{r1, c1}, {r1, c1}};
    }
    return {};
}

QString normalizeSheetPrefix(QString raw)
{
    raw = raw.trimmed();
    if (raw.startsWith(QLatin1Char('\'')) && raw.endsWith(QLatin1Char('\'')) && raw.size() >= 2) {
        raw = raw.mid(1, raw.size() - 2);
        raw.replace(QStringLiteral("''"), QStringLiteral("'"));
    }
    return raw;
}

void appendUniqueStr(QStringList &list, const QString &val)
{
    if (!val.isEmpty() && !list.contains(val)) list.append(val);
}

QString resolveSheetExactName(const QList<AiExcelSheetSnapshot> &sheets, const QString &candidate)
{
    for (const AiExcelSheetSnapshot &s : sheets) {
        if (s.name.compare(candidate, Qt::CaseInsensitive) == 0) return s.name;
    }
    return {};
}

} // namespace

QJsonObject AiExcelDefinedName::toJson() const
{
    return QJsonObject{
        {QStringLiteral("name"), name},
        {QStringLiteral("local_sheet_name"), localSheetName},
        {QStringLiteral("formula_ref"), formulaRef},
        {QStringLiteral("is_external"), isExternal}
    };
}

QJsonObject AiExcelDependencyEdge::toJson() const
{
    return QJsonObject{
        {QStringLiteral("from"), fromAddress},
        {QStringLiteral("to"), toTarget},
        {QStringLiteral("kind"), kind}
    };
}

QJsonObject AiExcelDependencyGraph::toJson() const
{
    QJsonArray edgeArr;
    for (const AiExcelDependencyEdge &e : edges) edgeArr.append(e.toJson());
    QStringList cyc = cyclicCells.values();
    std::sort(cyc.begin(), cyc.end());
    QStringList ext = externalDependencyCells.values();
    std::sort(ext.begin(), ext.end());
    QStringList unk = unknownDependencyCells.values();
    std::sort(unk.begin(), unk.end());
    return QJsonObject{
        {QStringLiteral("edges"), edgeArr},
        {QStringLiteral("cyclic_cells"), QJsonArray::fromStringList(cyc)},
        {QStringLiteral("external_dependency_cells"), QJsonArray::fromStringList(ext)},
        {QStringLiteral("unknown_dependency_cells"), QJsonArray::fromStringList(unk)},
        {QStringLiteral("topological_order"), QJsonArray::fromStringList(topologicalOrder)}
    };
}

QJsonObject AiExcelFormulaDiffItem::toJson() const
{
    return QJsonObject{
        {QStringLiteral("address"), address},
        {QStringLiteral("old_formula"), oldFormula},
        {QStringLiteral("new_formula"), newFormula},
        {QStringLiteral("old_cached"), oldCached},
        {QStringLiteral("new_cached"), newCached},
        {QStringLiteral("identical_cache_formula_changed"), identicalCacheFormulaChanged},
        {QStringLiteral("recalc_state_new"), recalcStateNew}
    };
}

bool AiExcelWorkbookModel::loadFromFile(const QString &xlsxPath,
                                          AiExcelWorkbookModel &outModel,
                                          QString *errOut,
                                          const AiOoxmlLimits &limits)
{
    AiOoxmlPackage pkg;
    if (!pkg.open(xlsxPath, limits, errOut)) {
        return false;
    }
    return loadFromPackage(pkg, outModel, errOut);
}

bool AiExcelWorkbookModel::loadFromPackage(const AiOoxmlPackage &pkg,
                                             AiExcelWorkbookModel &outModel,
                                             QString *errOut)
{
    outModel = AiExcelWorkbookModel{};
    if (!pkg.isOpen()) {
        if (errOut) *errOut = QStringLiteral("OOXML-пакет Excel не открыт.");
        return false;
    }
    if (AiToolCancellation::isCancelled()) {
        if (errOut) *errOut = QStringLiteral("Чтение модели Excel отменено пользователем.");
        return false;
    }

    outModel.sourcePath = pkg.packagePath();
    outModel.revisionSha256 = QString::fromLatin1(pkg.packageSha256().toHex());
    outModel.packageAudit = pkg.audit();

    QString wbPart = pkg.mainDocumentPartPath();
    if (wbPart.isEmpty() && pkg.hasPart(QStringLiteral("xl/workbook.xml"))) {
        wbPart = QStringLiteral("xl/workbook.xml");
    }
    if (wbPart.isEmpty() || !pkg.hasPart(wbPart)) {
        const QString msg = QStringLiteral("Некорректный файл Excel: отсутствует 'xl/workbook.xml'.");
        outModel.parseErrors.append(msg);
        if (errOut) *errOut = msg;
        return false;
    }

    // 1. Parse xl/sharedStrings.xml if present
    QStringList sharedStrings;
    if (pkg.hasPart(QStringLiteral("xl/sharedStrings.xml"))) {
        QDomDocument ssDom;
        if (!ssDom.setContent(pkg.partBytes(QStringLiteral("xl/sharedStrings.xml")))) {
            outModel.parseErrors.append(QStringLiteral("Не удалось разобрать 'xl/sharedStrings.xml'."));
        } else {
            for (const QDomElement &si : xlDirectChildrenByLocal(ssDom.documentElement(), QStringLiteral("si"))) {
                const QDomElement directT = xlFirstChildByLocal(si, QStringLiteral("t"));
                if (!directT.isNull()) {
                    sharedStrings.append(directT.text());
                } else {
                    QString txt;
                    for (const QDomElement &r : xlDirectChildrenByLocal(si, QStringLiteral("r"))) {
                        const QDomElement rt = xlFirstChildByLocal(r, QStringLiteral("t"));
                        if (!rt.isNull()) txt += rt.text();
                    }
                    sharedStrings.append(txt);
                }
            }
        }
    }

    // 2. Parse xl/workbook.xml (<sheet> + <definedNames>) and resolve worksheet parts
    QDomDocument wbDom;
    if (!wbDom.setContent(pkg.partBytes(wbPart))) {
        const QString msg = QStringLiteral("Не удалось разобрать XML-структуру '%1'.").arg(wbPart);
        outModel.parseErrors.append(msg);
        if (errOut) *errOut = msg;
        return false;
    }

    QHash<QString, QString> relTargetById;
    for (const AiOoxmlRelationship &r : outModel.packageAudit.relationshipsBySource.value(wbPart)) {
        relTargetById.insert(r.id, r.isExternal ? r.target : r.resolvedPartPath);
    }

    struct SheetMeta {
        QString name;
        QString sheetId;
        bool hidden = false;
        QString partPath;
    };
    QList<SheetMeta> sheetMetas;

    const QDomElement wbRoot = wbDom.documentElement();
    const QDomElement sheetsEl = xlFirstChildByLocal(wbRoot, QStringLiteral("sheets"));
    int fallbackIdx = 1;
    for (const QDomElement &shEl : xlDirectChildrenByLocal(sheetsEl, QStringLiteral("sheet"))) {
        SheetMeta sm;
        sm.name = xlAttrLocal(shEl, QStringLiteral("name")).trimmed();
        sm.sheetId = xlAttrLocal(shEl, QStringLiteral("sheetId")).trimmed();
        const QString state = xlAttrLocal(shEl, QStringLiteral("state")).trimmed().toLower();
        sm.hidden = (state == QLatin1String("hidden") || state == QLatin1String("veryhidden"));
        const QString rid = xlAttrLocal(shEl, QStringLiteral("id")).trimmed();
        sm.partPath = relTargetById.value(rid);
        if (sm.partPath.isEmpty()) {
            sm.partPath = QStringLiteral("xl/worksheets/sheet%1.xml").arg(fallbackIdx);
        }
        fallbackIdx++;
        if (!sm.name.isEmpty()) sheetMetas.append(sm);
    }

    const QDomElement defNamesEl = xlFirstChildByLocal(wbRoot, QStringLiteral("definedNames"));
    for (const QDomElement &dnEl : xlDirectChildrenByLocal(defNamesEl, QStringLiteral("definedName"))) {
        AiExcelDefinedName dn;
        dn.name = xlAttrLocal(dnEl, QStringLiteral("name")).trimmed();
        if (dn.name.isEmpty()) continue;
        const QString localIdxStr = xlAttrLocal(dnEl, QStringLiteral("localSheetId")).trimmed();
        if (!localIdxStr.isEmpty()) {
            bool ok = false;
            const int lIdx = localIdxStr.toInt(&ok);
            if (ok && lIdx >= 0 && lIdx < sheetMetas.size()) {
                dn.localSheetName = sheetMetas.at(lIdx).name;
            }
        }
        dn.formulaRef = dnEl.text().trimmed();
        dn.isExternal = dn.formulaRef.contains(QLatin1Char('[')) && dn.formulaRef.contains(QLatin1Char(']'));
        outModel.definedNames.append(dn);
    }

    // 3. Parse every worksheet XML (cells, merges, hidden rows, shared formulas)
    struct SharedFormulaDef {
        int baseRow = 0;
        int baseCol = 0;
        QString masterExpr;
        QString refRange;
    };

    for (const SheetMeta &sm : sheetMetas) {
        if (AiToolCancellation::isCancelled()) {
            if (errOut) *errOut = QStringLiteral("Чтение листов Excel отменено.");
            return false;
        }
        AiExcelSheetSnapshot snap;
        snap.name = sm.name;
        snap.sheetId = sm.sheetId;
        snap.hidden = sm.hidden;
        for (const AiExcelDefinedName &dn : outModel.definedNames) {
            if (dn.localSheetName.isEmpty() ||
                dn.localSheetName.compare(sm.name, Qt::CaseInsensitive) == 0) {
                snap.definedNames.insert(dn.name, dn.formulaRef);
            }
        }

        if (!pkg.hasPart(sm.partPath)) {
            outModel.parseErrors.append(QStringLiteral("Отсутствует часть листа '%1' (%2).").arg(sm.partPath, sm.name));
            outModel.sheets.append(snap);
            continue;
        }

        QDomDocument sDom;
        if (!sDom.setContent(pkg.partBytes(sm.partPath))) {
            outModel.parseErrors.append(QStringLiteral("Не удалось разобрать XML листа '%1'.").arg(sm.partPath));
            outModel.sheets.append(snap);
            continue;
        }

        const QDomElement wsRoot = sDom.documentElement();
        const QDomElement mergeCellsEl = xlFirstChildByLocal(wsRoot, QStringLiteral("mergeCells"));
        struct MergeRect { int r1; int c1; int r2; int c2; QString ref; };
        QList<MergeRect> mergeRects;
        for (const QDomElement &mc : xlDirectChildrenByLocal(mergeCellsEl, QStringLiteral("mergeCell"))) {
            const QString ref = xlAttrLocal(mc, QStringLiteral("ref")).trimmed();
            if (ref.isEmpty()) continue;
            snap.merges.append(ref);
            const auto bounds = parseMergeBounds(ref);
            if (bounds.size() == 2) {
                mergeRects.append(MergeRect{bounds.at(0).first, bounds.at(0).second,
                                            bounds.at(1).first, bounds.at(1).second, ref});
            }
        }

        QHash<int, SharedFormulaDef> sharedMasterByIdx;
        struct PendingSharedCell {
            qint64 key = 0;
            int si = -1;
        };
        QList<PendingSharedCell> pendingShared;

        const QDomElement sheetDataEl = xlFirstChildByLocal(wsRoot, QStringLiteral("sheetData"));
        for (const QDomElement &rowEl : xlDirectChildrenByLocal(sheetDataEl, QStringLiteral("row"))) {
            const int rowNum = xlAttrLocal(rowEl, QStringLiteral("r")).toInt();
            const bool rowHidden = (xlAttrLocal(rowEl, QStringLiteral("hidden")).trimmed() == QLatin1String("1") ||
                                    xlAttrLocal(rowEl, QStringLiteral("hidden")).trimmed().compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0);
            if (rowHidden && rowNum > 0) snap.hiddenRows.insert(rowNum);

            for (const QDomElement &cEl : xlDirectChildrenByLocal(rowEl, QStringLiteral("c"))) {
                const QString ref = xlAttrLocal(cEl, QStringLiteral("r")).trimmed().toUpper();
                int r = 0, col = 0;
                if (!parseCellCoord(ref, r, col)) continue;
                snap.maxRow = qMax(snap.maxRow, r);
                snap.maxCol = qMax(snap.maxCol, col);

                AiExcelCellSnapshot cs;
                cs.row = r;
                cs.col = col;
                cs.ref = ref;
                cs.type = xlAttrLocal(cEl, QStringLiteral("t")).trimmed();
                cs.isHiddenRow = rowHidden || snap.hiddenRows.contains(r);

                for (const MergeRect &mr : mergeRects) {
                    if (r >= mr.r1 && r <= mr.r2 && col >= mr.c1 && col <= mr.c2) {
                        cs.mergedRange = mr.ref;
                        break;
                    }
                }

                const QDomElement fEl = xlFirstChildByLocal(cEl, QStringLiteral("f"));
                const QDomElement vEl = xlFirstChildByLocal(cEl, QStringLiteral("v"));
                const QDomElement isEl = xlFirstChildByLocal(cEl, QStringLiteral("is"));

                if (!fEl.isNull()) {
                    const QString fType = xlAttrLocal(fEl, QStringLiteral("t")).trimmed().toLower();
                    cs.formula = fEl.text().trimmed();
                    if (fType == QLatin1String("shared")) {
                        cs.isSharedFormula = true;
                        cs.sharedFormulaRef = xlAttrLocal(fEl, QStringLiteral("ref")).trimmed();
                        bool siOk = false;
                        const int si = xlAttrLocal(fEl, QStringLiteral("si")).toInt(&siOk);
                        if (siOk) {
                            cs.sharedFormulaIndex = si;
                            if (!cs.formula.isEmpty()) {
                                sharedMasterByIdx.insert(si, SharedFormulaDef{r, col, cs.formula, cs.sharedFormulaRef});
                                cs.expandedFormula = cs.formula;
                            } else {
                                pendingShared.append(PendingSharedCell{xlCellKey(r, col), si});
                            }
                        }
                    } else {
                        cs.expandedFormula = cs.formula;
                    }
                }

                if (!vEl.isNull()) {
                    const QString rawV = vEl.text();
                    if (cs.type == QLatin1String("s")) {
                        bool ok = false;
                        const int sIdx = rawV.toInt(&ok);
                        if (ok && sIdx >= 0 && sIdx < sharedStrings.size()) {
                            cs.hasCachedValue = true;
                            cs.cachedValue = sharedStrings.at(sIdx);
                        }
                    } else {
                        cs.hasCachedValue = !rawV.isEmpty();
                        cs.cachedValue = rawV;
                        if (cs.type == QLatin1String("e") || rawV.startsWith(QLatin1Char('#'))) {
                            cs.isError = true;
                        } else if (cs.type.isEmpty() || cs.type == QLatin1String("n")) {
                            bool numOk = false;
                            const double dv = rawV.toDouble(&numOk);
                            if (numOk) {
                                cs.hasNumeric = true;
                                cs.numericValue = dv;
                            }
                        }
                    }
                } else if (cs.type == QLatin1String("inlineStr") && !isEl.isNull()) {
                    const QDomElement tEl = xlFirstChildByLocal(isEl, QStringLiteral("t"));
                    cs.hasCachedValue = true;
                    cs.cachedValue = tEl.text();
                }

                cs.valueHistory.append(
                    cs.hasCachedValue
                        ? (QStringLiteral("initial:") + cs.cachedValue)
                        : QStringLiteral("initial:<uncached>"));

                snap.cells.insert(xlCellKey(r, col), cs);
            }
        }

        // Expand any slave shared formulas cleanly against their master
        for (const PendingSharedCell &ps : pendingShared) {
            if (!snap.cells.contains(ps.key)) continue;
            AiExcelCellSnapshot &cs = snap.cells[ps.key];
            if (sharedMasterByIdx.contains(ps.si)) {
                const SharedFormulaDef &def = sharedMasterByIdx.value(ps.si);
                const QString expanded = expandSharedFormulaExpr(def.masterExpr, cs.row - def.baseRow, cs.col - def.baseCol);
                cs.formula = expanded;
                cs.expandedFormula = expanded;
                if (cs.sharedFormulaRef.isEmpty()) cs.sharedFormulaRef = def.refRange;
            } else {
                outModel.parseErrors.append(QStringLiteral("Не найдена главная shared-формула si=%1 для %2!%3.")
                                                .arg(ps.si).arg(snap.name, cs.ref));
            }
        }

        outModel.sheets.append(snap);
    }

    // 4. Build formula dependency graph across all sheets (ranges, defined names, external, unknown, cycles)
    static const QRegularExpression kExternalRefRe(
        QStringLiteral("\\[[^\\]]+\\](?:[^!\\s,);+\\-*/]*!)?(?:\\$?[A-Za-z]{1,3}\\$?\\d+(?::\\$?[A-Za-z]{1,3}\\$?\\d+)?)?|https?://\\S+"));
    static const QRegularExpression kErrTokRe(QStringLiteral("#(?:REF!|NAME\\?|VALUE!|DIV/0!|N/A|NUM!|NULL!)"));
    static const QRegularExpression kRefOrRangeRe(
        QStringLiteral("(?<![A-Za-z0-9_\\.])(?:(?:'([^']+)'|([A-Za-z0-9_\\.\\x{0400}-\\x{04FF}]+))!)?(\\$?[A-Za-z]{1,3}\\$?\\d{1,7})(?::(\\$?[A-Za-z]{1,3}\\$?\\d{1,7}))?(?![A-Za-z0-9_\\(])"));
    static const QRegularExpression kBareIdentRe(
        QStringLiteral("(?<![A-Za-z0-9_\\.\\$!:])((?>[A-Za-z_\\x{0400}-\\x{04FF}][A-Za-z0-9_\\.\\x{0400}-\\x{04FF}]*))(?!\\s*\\()"));

    QHash<QString, QPair<int, int>> cellLocByAddr;
    for (int sIdx = 0; sIdx < outModel.sheets.size(); ++sIdx) {
        const AiExcelSheetSnapshot &sh = outModel.sheets.at(sIdx);
        for (auto it = sh.cells.constBegin(); it != sh.cells.constEnd(); ++it) {
            cellLocByAddr.insert(makeFullAddr(sh.name, it.value().ref), qMakePair(sIdx, it.value().row));
        }
    }

    auto resolveFormulaTargets = [&](const QString &fromAddr,
                                     const QString &currentSheet,
                                     const QString &exprRaw,
                                     int depth,
                                     const auto &selfRef) -> void {
        if (depth > 4) return;
        QString expr = stripStringLiterals(exprRaw);
        if (expr.isEmpty()) return;

        // 4a. External workbook/URI references
        {
            auto it = kExternalRefRe.globalMatch(expr);
            while (it.hasNext()) {
                const auto m = it.next();
                outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, m.captured(0), QStringLiteral("external")});
                outModel.graph.externalDependencyCells.insert(fromAddr);
            }
            expr.replace(kExternalRefRe, QStringLiteral(" "));
        }

        // 4b. Explicit formula error literals (#REF!, #NAME?, ...)
        if (kErrTokRe.match(expr).hasMatch()) {
            outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, kErrTokRe.match(expr).captured(0), QStringLiteral("unknown")});
            outModel.graph.unknownDependencyCells.insert(fromAddr);
            expr.replace(kErrTokRe, QStringLiteral(" "));
        }

        // 4c. Sheet-qualified or local cell / range references
        QVector<QPair<int, int>> matchedSpans;
        {
            auto it = kRefOrRangeRe.globalMatch(expr);
            while (it.hasNext()) {
                const auto m = it.next();
                matchedSpans.append({m.capturedStart(), m.capturedEnd()});

                QString rawSheet = !m.captured(1).isEmpty() ? m.captured(1) : m.captured(2);
                const bool hasSheetQualifier = !rawSheet.isEmpty();
                const QString normSheet = hasSheetQualifier ? normalizeSheetPrefix(rawSheet) : currentSheet;
                const QString resolvedSheet = resolveSheetExactName(outModel.sheets, normSheet);

                const QString cStartRaw = m.captured(3);
                const QString cEndRaw = m.captured(4);
                int r1 = 0, c1 = 0;
                if (!parseCellCoord(cStartRaw, r1, c1)) continue;
                const QString cleanStart = makeCellRef(r1, c1);

                if (resolvedSheet.isEmpty()) {
                    const QString targetLabel = normSheet + QLatin1Char('!') + cleanStart;
                    outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, targetLabel, QStringLiteral("unknown")});
                    outModel.graph.unknownDependencyCells.insert(fromAddr);
                    continue;
                }

                if (cEndRaw.isEmpty()) {
                    const QString tgt = makeFullAddr(resolvedSheet, cleanStart);
                    outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, tgt, QStringLiteral("cell")});
                    appendUniqueStr(outModel.graph.dependenciesByCell[fromAddr], tgt);
                    appendUniqueStr(outModel.graph.dependentsByCell[tgt], fromAddr);
                } else {
                    int r2 = 0, c2 = 0;
                    if (!parseCellCoord(cEndRaw, r2, c2)) continue;
                    const int minR = qMin(r1, r2), maxR = qMax(r1, r2);
                    const int minC = qMin(c1, c2), maxC = qMax(c1, c2);
                    const QString cleanEnd = makeCellRef(maxR, maxC);
                    const QString rangeLabel = makeFullAddr(resolvedSheet, makeCellRef(minR, minC)) + QLatin1Char(':') + cleanEnd;
                    outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, rangeLabel, QStringLiteral("range")});

                    const qint64 area = static_cast<qint64>(maxR - minR + 1) * static_cast<qint64>(maxC - minC + 1);
                    if (area <= 500) {
                        for (int rr = minR; rr <= maxR; ++rr) {
                            for (int cc = minC; cc <= maxC; ++cc) {
                                const QString tgt = makeFullAddr(resolvedSheet, makeCellRef(rr, cc));
                                appendUniqueStr(outModel.graph.dependenciesByCell[fromAddr], tgt);
                                appendUniqueStr(outModel.graph.dependentsByCell[tgt], fromAddr);
                            }
                        }
                    } else {
                        const AiExcelSheetSnapshot *shPtr = outModel.findSheet(resolvedSheet);
                        if (shPtr) {
                            for (auto cit = shPtr->cells.constBegin(); cit != shPtr->cells.constEnd(); ++cit) {
                                const AiExcelCellSnapshot &cSnap = cit.value();
                                if (cSnap.row >= minR && cSnap.row <= maxR && cSnap.col >= minC && cSnap.col <= maxC) {
                                    const QString tgt = makeFullAddr(resolvedSheet, cSnap.ref);
                                    appendUniqueStr(outModel.graph.dependenciesByCell[fromAddr], tgt);
                                    appendUniqueStr(outModel.graph.dependentsByCell[tgt], fromAddr);
                                }
                            }
                        }
                    }
                }
            }
        }

        // Mask out matched cell/range refs before scanning bare identifiers for defined names or unknown symbols
        QString remainder = expr;
        for (int i = matchedSpans.size() - 1; i >= 0; --i) {
            const int st = matchedSpans.at(i).first;
            const int ln = matchedSpans.at(i).second - st;
            for (int k = 0; k < ln; ++k) remainder[st + k] = QLatin1Char(' ');
        }

        auto idIt = kBareIdentRe.globalMatch(remainder);
        while (idIt.hasNext()) {
            const QString tok = idIt.next().captured(1);
            const QString tokUp = tok.toUpper();
            if (tokUp == QLatin1String("TRUE") || tokUp == QLatin1String("FALSE")) continue;

            const AiExcelDefinedName *matchedDn = nullptr;
            for (const AiExcelDefinedName &dn : outModel.definedNames) {
                if (dn.name.compare(tok, Qt::CaseInsensitive) == 0 &&
                    dn.localSheetName.compare(currentSheet, Qt::CaseInsensitive) == 0) {
                    matchedDn = &dn;
                    break;
                }
            }
            if (!matchedDn) {
                for (const AiExcelDefinedName &dn : outModel.definedNames) {
                    if (dn.name.compare(tok, Qt::CaseInsensitive) == 0 && dn.localSheetName.isEmpty()) {
                        matchedDn = &dn;
                        break;
                    }
                }
            }
            if (matchedDn) {
                outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, matchedDn->name, QStringLiteral("defined_name")});
                if (matchedDn->isExternal) {
                    outModel.graph.externalDependencyCells.insert(fromAddr);
                } else {
                    selfRef(fromAddr, currentSheet, matchedDn->formulaRef, depth + 1, selfRef);
                }
            } else {
                outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, tok, QStringLiteral("unknown")});
                outModel.graph.unknownDependencyCells.insert(fromAddr);
            }
        }
    };

    for (AiExcelSheetSnapshot &sh : outModel.sheets) {
        for (auto it = sh.cells.begin(); it != sh.cells.end(); ++it) {
            AiExcelCellSnapshot &cs = it.value();
            if (cs.formula.isEmpty()) continue;
            const QString expr = !cs.expandedFormula.isEmpty() ? cs.expandedFormula : cs.formula;
            const QString fromAddr = makeFullAddr(sh.name, cs.ref);
            resolveFormulaTargets(fromAddr, sh.name, expr, 0, resolveFormulaTargets);
            cs.directDependencies = outModel.graph.dependenciesByCell.value(fromAddr);
        }
    }

    // 5. 3-color DFS cycle detection + topological ordering across dependency graph
    {
        QHash<QString, int> color; // 0=white, 1=gray, 2=black
        QStringList stack;
        QSet<QString> formulaCellSet;
        QStringList allFormulaAddrs;
        for (const AiExcelSheetSnapshot &sh : outModel.sheets) {
            for (auto it = sh.cells.constBegin(); it != sh.cells.constEnd(); ++it) {
                if (!it.value().formula.isEmpty()) {
                    const QString fa = makeFullAddr(sh.name, it.value().ref);
                    if (!formulaCellSet.contains(fa)) {
                        formulaCellSet.insert(fa);
                        allFormulaAddrs.append(fa);
                    }
                }
            }
        }
        std::sort(allFormulaAddrs.begin(), allFormulaAddrs.end());

        std::function<void(const QString &)> dfs = [&](const QString &u) {
            const int st = color.value(u, 0);
            if (st == 2) return;
            if (st == 1) {
                const int idx = stack.indexOf(u);
                if (idx >= 0) {
                    for (int k = idx; k < stack.size(); ++k) {
                        outModel.graph.cyclicCells.insert(stack.at(k));
                    }
                }
                return;
            }
            color.insert(u, 1);
            stack.append(u);
            const QStringList deps = outModel.graph.dependenciesByCell.value(u);
            for (const QString &v : deps) {
                dfs(v);
            }
            stack.removeLast();
            color.insert(u, 2);
            if (!outModel.graph.cyclicCells.contains(u) &&
                formulaCellSet.contains(u)) {
                outModel.graph.topologicalOrder.append(u);
            }
        };

        for (const QString &u : allFormulaAddrs) {
            if (color.value(u, 0) == 0) dfs(u);
        }
    }

    // 6. Finalize valueType & recalcState safely (cyclic/external/unknown NEVER turn into 0!)
    for (AiExcelSheetSnapshot &sh : outModel.sheets) {
        for (auto it = sh.cells.begin(); it != sh.cells.end(); ++it) {
            AiExcelCellSnapshot &cs = it.value();
            const QString addr = makeFullAddr(sh.name, cs.ref);

            if (!cs.formula.isEmpty()) {
                if (outModel.graph.cyclicCells.contains(addr)) {
                    cs.recalcState = QStringLiteral("cyclic");
                    cs.valueType = QStringLiteral("formula_cyclic");
                    cs.hasNumeric = false;
                    cs.numericValue = 0.0;
                } else if (outModel.graph.externalDependencyCells.contains(addr)) {
                    cs.recalcState = QStringLiteral("external_ref");
                    cs.valueType = QStringLiteral("formula_external");
                    cs.hasNumeric = false;
                    cs.numericValue = 0.0;
                } else if (outModel.graph.unknownDependencyCells.contains(addr)) {
                    cs.recalcState = QStringLiteral("unknown_ref");
                    cs.valueType = QStringLiteral("formula_unknown");
                    cs.hasNumeric = false;
                    cs.numericValue = 0.0;
                } else if (cs.isError) {
                    cs.recalcState = QStringLiteral("error");
                    cs.valueType = QStringLiteral("formula_error");
                    cs.hasNumeric = false;
                } else if (cs.hasCachedValue) {
                    cs.recalcState = QStringLiteral("cached_pending_recalc");
                    cs.valueType = QStringLiteral("formula_cached");
                } else {
                    cs.recalcState = QStringLiteral("uncached");
                    cs.valueType = QStringLiteral("formula_uncached");
                }
            } else if (cs.isError) {
                cs.recalcState = QStringLiteral("error");
                cs.valueType = QStringLiteral("error");
            } else if (cs.type == QLatin1String("b")) {
                cs.recalcState = QStringLiteral("literal");
                cs.valueType = QStringLiteral("bool");
            } else if (cs.type == QLatin1String("s") || cs.type == QLatin1String("str") || cs.type == QLatin1String("inlineStr")) {
                cs.recalcState = QStringLiteral("literal");
                cs.valueType = QStringLiteral("text");
            } else if (cs.hasNumeric) {
                cs.recalcState = QStringLiteral("literal");
                cs.valueType = QStringLiteral("number");
            } else {
                cs.recalcState = QStringLiteral("literal");
                cs.valueType = QStringLiteral("empty");
            }
        }
    }

    for (const QString &w : outModel.packageAudit.warnings) appendUniqueStr(outModel.limitations, w);
    if (!outModel.packageAudit.ok) {
        for (const QString &e : outModel.packageAudit.errors) appendUniqueStr(outModel.limitations, e);
    }
    if (!outModel.graph.cyclicCells.isEmpty()) {
        outModel.limitations.append(QStringLiteral("Обнаружены циклические ссылки в %1 ячейках.")
                                        .arg(outModel.graph.cyclicCells.size()));
    }
    if (!outModel.graph.externalDependencyCells.isEmpty()) {
        outModel.limitations.append(QStringLiteral("Обнаружены внешние ссылки на сторонние книги в %1 ячейках.")
                                        .arg(outModel.graph.externalDependencyCells.size()));
    }
    if (!outModel.graph.unknownDependencyCells.isEmpty()) {
        outModel.limitations.append(QStringLiteral("Обнаружены неразрешённые ссылки/имена в %1 ячейках.")
                                        .arg(outModel.graph.unknownDependencyCells.size()));
    }

    outModel.complete = outModel.packageAudit.ok && outModel.parseErrors.isEmpty();
    return true;
}

const AiExcelSheetSnapshot *AiExcelWorkbookModel::findSheet(const QString &sheetName) const
{
    for (const AiExcelSheetSnapshot &sh : sheets) {
        if (sh.name.compare(sheetName, Qt::CaseInsensitive) == 0) return &sh;
    }
    return nullptr;
}

const AiExcelCellSnapshot *AiExcelWorkbookModel::findCell(const QString &sheetName, const QString &cellRef) const
{
    const AiExcelSheetSnapshot *sh = findSheet(sheetName);
    if (!sh) return nullptr;
    int r = 0, c = 0;
    if (!parseCellCoord(cellRef, r, c)) return nullptr;
    const auto it = sh->cells.constFind(xlCellKey(r, c));
    return (it != sh->cells.constEnd()) ? &it.value() : nullptr;
}

QList<AiExcelFormulaDiffItem> AiExcelWorkbookModel::diffFormulasAgainst(const AiExcelWorkbookModel &newer) const
{
    QList<AiExcelFormulaDiffItem> out;
    QSet<QString> allSheetNames;
    for (const AiExcelSheetSnapshot &s : sheets) allSheetNames.insert(s.name);
    for (const AiExcelSheetSnapshot &s : newer.sheets) allSheetNames.insert(s.name);
    QStringList sortedSheets = allSheetNames.values();
    std::sort(sortedSheets.begin(), sortedSheets.end());

    for (const QString &shName : sortedSheets) {
        const AiExcelSheetSnapshot *sOld = findSheet(shName);
        const AiExcelSheetSnapshot *sNew = newer.findSheet(shName);
        QSet<QString> refs;
        if (sOld) for (const AiExcelCellSnapshot &c : sOld->cells) refs.insert(c.ref);
        if (sNew) for (const AiExcelCellSnapshot &c : sNew->cells) refs.insert(c.ref);
        QStringList sortedRefs = refs.values();
        std::sort(sortedRefs.begin(), sortedRefs.end());

        for (const QString &ref : sortedRefs) {
            const AiExcelCellSnapshot *cOld = sOld ? findCell(shName, ref) : nullptr;
            const AiExcelCellSnapshot *cNew = sNew ? newer.findCell(shName, ref) : nullptr;
            const QString fOld = cOld ? (!cOld->expandedFormula.isEmpty() ? cOld->expandedFormula : cOld->formula) : QString();
            const QString fNew = cNew ? (!cNew->expandedFormula.isEmpty() ? cNew->expandedFormula : cNew->formula) : QString();
            const QString vOld = cOld ? cOld->cachedValue : QString();
            const QString vNew = cNew ? cNew->cachedValue : QString();
            const bool formulaChanged = (fOld != fNew);
            if (formulaChanged || (vOld != vNew && (!fOld.isEmpty() || !fNew.isEmpty()))) {
                AiExcelFormulaDiffItem item;
                item.address = makeFullAddr(shName, ref);
                item.oldFormula = fOld;
                item.newFormula = fNew;
                item.oldCached = vOld;
                item.newCached = vNew;
                item.identicalCacheFormulaChanged = formulaChanged && (vOld == vNew);
                item.recalcStateNew = cNew ? cNew->recalcState : QStringLiteral("removed");
                out.append(item);
            }
        }
    }
    return out;
}

QJsonObject AiExcelWorkbookModel::toSummaryJson() const
{
    QJsonArray shArr;
    for (const AiExcelSheetSnapshot &s : sheets) {
        shArr.append(QJsonObject{
            {QStringLiteral("name"), s.name},
            {QStringLiteral("sheet_id"), s.sheetId},
            {QStringLiteral("hidden"), s.hidden},
            {QStringLiteral("max_row"), s.maxRow},
            {QStringLiteral("max_col"), s.maxCol},
            {QStringLiteral("cells_count"), s.cells.size()},
            {QStringLiteral("merges_count"), s.merges.size()}
        });
    }
    return QJsonObject{
        {QStringLiteral("source_path"), sourcePath},
        {QStringLiteral("revision_sha256"), revisionSha256},
        {QStringLiteral("complete"), complete},
        {QStringLiteral("sheets"), shArr},
        {QStringLiteral("defined_names_count"), definedNames.size()},
        {QStringLiteral("dependency_graph"), graph.toJson()},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)},
        {QStringLiteral("parse_errors"), QJsonArray::fromStringList(parseErrors)}
    };
}
