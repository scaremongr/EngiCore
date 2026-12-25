#include "AiExcelWorkbookModel.h"
#include "AiOoxmlPackage.h"

#include "AiToolCancellation.h"

#include <QDir>
#include <QDirIterator>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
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

bool readTablePart(const QDomDocument &dom, AiExcelTable &t)
{
    const QDomElement root = dom.documentElement();
    if (xlLocalTag(root) != QLatin1String("table")) return false;
    t.name = xlAttrLocal(root, QStringLiteral("displayName")).trimmed();
    if (t.name.isEmpty()) t.name = xlAttrLocal(root, QStringLiteral("name")).trimmed();
    const auto b = parseMergeBounds(xlAttrLocal(root, QStringLiteral("ref")));
    if (t.name.isEmpty() || b.size() != 2) return false;
    t.row1 = b.at(0).first;
    t.col1 = b.at(0).second;
    t.row2 = b.at(1).first;
    t.col2 = b.at(1).second;
    const QString header = xlAttrLocal(root, QStringLiteral("headerRowCount"));
    t.headerRows = header.isEmpty() ? 1 : header.toInt();
    t.totalsRows = xlAttrLocal(root, QStringLiteral("totalsRowCount")).toInt();
    static const QRegularExpression escRe(QStringLiteral("_x([0-9A-Fa-f]{4})_"));
    for (const QDomElement &c : xlDirectChildrenByLocal(xlFirstChildByLocal(root, QStringLiteral("tableColumns")), QStringLiteral("tableColumn"))) {
        QString name = xlAttrLocal(c, QStringLiteral("name"));
        for (auto m = escRe.match(name); m.hasMatch(); m = escRe.match(name, m.capturedStart() + 1))
            name.replace(m.capturedStart(), m.capturedLength(), QChar(m.captured(1).toUShort(nullptr, 16)));
        t.columns.append(name.simplified());
    }
    return t.columns.size() == t.col2 - t.col1 + 1;
}

/// A1 form of the bracket part of a structured reference ("" = the whole data body).
QString tableRefToA1(const AiExcelTable &t, const QString &inner, int currentRow)
{
    const QString refErr = QStringLiteral("#REF!");
    bool thisRow = false, all = false, headers = false, totals = false, data = false;
    int c1 = 0, c2 = t.columns.size() - 1;
    bool ok = true;
    auto column = [&](const QString &raw) {
        QString name;
        for (int i = 0; i < raw.size(); ++i) {
            if (raw.at(i) == QLatin1Char('\'') && i + 1 < raw.size()) ++i;
            name += raw.at(i);
        }
        name = name.simplified();
        for (int i = 0; i < t.columns.size(); ++i) if (t.columns.at(i).compare(name, Qt::CaseInsensitive) == 0) return i;
        ok = false;
        return 0;
    };
    auto special = [&](const QString &raw) {
        const QString s = raw.trimmed().toLower();
        if (s == QLatin1String("#all")) all = true;
        else if (s == QLatin1String("#headers")) headers = true;
        else if (s == QLatin1String("#totals")) totals = true;
        else if (s == QLatin1String("#data")) data = true;
        else if (s == QLatin1String("#this row")) thisRow = true;
        else ok = false;
    };

    QString s = inner.trimmed();
    if (s.startsWith(QLatin1Char('@'))) {
        thisRow = true;
        s = s.mid(1).trimmed();
    }
    if (s.startsWith(QLatin1Char('['))) {
        QStringList cols;
        for (int i = 0; i < s.size() && ok;) {
            const QChar ch = s.at(i);
            if (ch != QLatin1Char('[')) {
                ok = ch.isSpace() || ch == QLatin1Char(',') || ch == QLatin1Char(':');
                ++i;
                continue;
            }
            int e = i + 1;
            while (e < s.size() && s.at(e) != QLatin1Char(']')) e += s.at(e) == QLatin1Char('\'') ? 2 : 1;
            const QString item = s.mid(i + 1, e - i - 1);
            if (item.startsWith(QLatin1Char('#'))) special(item);
            else cols.append(item);
            i = e + 1;
        }
        if (cols.size() > 2) ok = false;
        if (!cols.isEmpty()) {
            c1 = column(cols.first());
            c2 = column(cols.last());
        }
    } else if (s.startsWith(QLatin1Char('#'))) {
        special(s);
    } else if (!s.isEmpty()) {
        c1 = c2 = column(s);
    }
    if (!ok) return refErr;

    const int d1 = t.row1 + t.headerRows, d2 = t.row2 - t.totalsRows;
    int r1 = d1, r2 = d2;
    if (thisRow) {
        if (currentRow < d1 || currentRow > d2) return QStringLiteral("#VALUE!");
        r1 = r2 = currentRow;
    } else if (all) {
        r1 = t.row1;
        r2 = t.row2;
    } else if (headers || totals) {
        if ((headers && t.headerRows == 0) || (totals && t.totalsRows == 0)) return refErr;
        r1 = headers ? t.row1 : (data ? d1 : t.row2);
        r2 = totals ? t.row2 : (data ? d2 : t.row1);
    }
    if (c1 > c2) std::swap(c1, c2);
    QString sheet = t.sheetName;
    sheet.replace(QLatin1Char('\''), QStringLiteral("''"));
    const QString a = QStringLiteral("$%1$%2").arg(colNumToLetters(t.col1 + c1)).arg(r1);
    const QString b = QStringLiteral("$%1$%2").arg(colNumToLetters(t.col1 + c2)).arg(r2);
    // A column with one data row stays a range: SUMIF and INDEX need one.
    return QStringLiteral("'%1'!%2").arg(sheet, thisRow && c1 == c2 ? a : a + QLatin1Char(':') + b);
}

} // namespace

QJsonObject AiExcelTable::toJson() const
{
    return QJsonObject{
        {QStringLiteral("name"), name},
        {QStringLiteral("sheet_name"), sheetName},
        {QStringLiteral("ref"), makeCellRef(row1, col1) + QLatin1Char(':') + makeCellRef(row2, col2)},
        {QStringLiteral("header_rows"), headerRows},
        {QStringLiteral("totals_rows"), totalsRows},
        {QStringLiteral("columns"), QJsonArray::fromStringList(columns)}
    };
}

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
        outModel.definedNames.append(dn);
    }

    // 2b. Structured tables: names and columns are needed before any formula is read
    for (const SheetMeta &sm : sheetMetas) {
        for (const AiOoxmlRelationship &r : outModel.packageAudit.relationshipsBySource.value(sm.partPath)) {
            if (r.isExternal || !r.type.endsWith(QLatin1String("/table")) || !pkg.hasPart(r.resolvedPartPath)) continue;
            QDomDocument tDom;
            AiExcelTable t;
            if (!tDom.setContent(pkg.partBytes(r.resolvedPartPath)) || !readTablePart(tDom, t)) {
                outModel.parseErrors.append(QStringLiteral("Не удалось разобрать таблицу Excel '%1'.").arg(r.resolvedPartPath));
                continue;
            }
            t.sheetName = sm.name;
            t.partPath = r.resolvedPartPath;
            outModel.tables.append(t);
        }
    }
    for (AiExcelDefinedName &dn : outModel.definedNames) {
        dn.resolvedRef = resolveStructuredRefs(dn.formulaRef, dn.localSheetName, 0, 0, outModel.tables);
        dn.isExternal = dn.resolvedRef.contains(QLatin1Char('[')) && dn.resolvedRef.contains(QLatin1Char(']'));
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
        for (const bool local : {false, true}) {
            for (const AiExcelDefinedName &dn : outModel.definedNames) {
                if (local ? dn.localSheetName.compare(sm.name, Qt::CaseInsensitive) == 0 : dn.localSheetName.isEmpty()) {
                    snap.definedNames.insert(dn.name, dn.formulaRef);
                }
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
                        cs.isArrayFormula = fType == QLatin1String("array");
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
        if (depth > 16) { // Names that refer to each other
            outModel.graph.unknownDependencyCells.insert(fromAddr);
            return;
        }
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

        // 4b.5 3D sheet-span references (e.g. Sheet1:Sheet3!D10 or 'Sheet 1:Sheet 3'!A1:B2)
        static const QRegularExpression kRef3dRe(
            QStringLiteral("(?<![A-Za-z0-9_\\.])(?:'([^':]+):([^']+)'|([A-Za-z0-9_\\.\\x{0400}-\\x{04FF}]+):([A-Za-z0-9_\\.\\x{0400}-\\x{04FF}]+))!(\\$?[A-Za-z]{1,3}\\$?\\d{1,7})(?::(\\$?[A-Za-z]{1,3}\\$?\\d{1,7}))?(?![A-Za-z0-9_\\(])"));
        {
            QVector<QPair<int, int>> spans3d;
            auto it3d = kRef3dRe.globalMatch(expr);
            while (it3d.hasNext()) {
                const auto m = it3d.next();
                spans3d.append({m.capturedStart(), m.capturedEnd()});
                const QString rawS1 = !m.captured(1).isEmpty() ? m.captured(1) : m.captured(3);
                const QString rawS2 = !m.captured(2).isEmpty() ? m.captured(2) : m.captured(4);
                const QString s1Name = resolveSheetExactName(outModel.sheets, normalizeSheetPrefix(rawS1));
                const QString s2Name = resolveSheetExactName(outModel.sheets, normalizeSheetPrefix(rawS2));
                int r1 = 0, c1 = 0;
                if (!parseCellCoord(m.captured(5), r1, c1)) continue;
                int r2 = r1, c2 = c1;
                if (!m.captured(6).isEmpty() && !parseCellCoord(m.captured(6), r2, c2)) continue;
                int sIdx1 = -1, sIdx2 = -1;
                for (int si = 0; si < outModel.sheets.size(); ++si) {
                    if (outModel.sheets.at(si).name == s1Name) sIdx1 = si;
                    if (outModel.sheets.at(si).name == s2Name) sIdx2 = si;
                }
                if (sIdx1 < 0 || sIdx2 < 0) {
                    outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, m.captured(0), QStringLiteral("unknown")});
                    outModel.graph.unknownDependencyCells.insert(fromAddr);
                    continue;
                }
                const int minR = qMin(r1, r2), maxR = qMax(r1, r2);
                const int minC = qMin(c1, c2), maxC = qMax(c1, c2);
                for (int si = qMin(sIdx1, sIdx2); si <= qMax(sIdx1, sIdx2); ++si) {
                    const QString &sn = outModel.sheets.at(si).name;
                    for (int rr = minR; rr <= maxR; ++rr) {
                        for (int cc = minC; cc <= maxC; ++cc) {
                            const QString tgt = makeFullAddr(sn, makeCellRef(rr, cc));
                            outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, tgt, QStringLiteral("cell")});
                            appendUniqueStr(outModel.graph.dependenciesByCell[fromAddr], tgt);
                            appendUniqueStr(outModel.graph.dependentsByCell[tgt], fromAddr);
                        }
                    }
                }
            }
            for (int i = spans3d.size() - 1; i >= 0; --i) {
                expr.replace(spans3d.at(i).first, spans3d.at(i).second - spans3d.at(i).first,
                             QString(spans3d.at(i).second - spans3d.at(i).first, QLatin1Char(' ')));
            }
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

        // Sheet-qualified names: Sheet2!Total
        static const QRegularExpression kSheetNameRefRe(
            QStringLiteral("(?:'([^']+)'|([A-Za-z0-9_\\.\\x{0400}-\\x{04FF}]+))!([A-Za-z_\\x{0400}-\\x{04FF}][A-Za-z0-9_\\.\\x{0400}-\\x{04FF}]*)"));
        {
            QString masked = remainder;
            auto it = kSheetNameRefRe.globalMatch(remainder);
            while (it.hasNext()) {
                const auto m = it.next();
                const QString sheet = resolveSheetExactName(outModel.sheets, m.captured(1).isEmpty() ? m.captured(2) : m.captured(1));
                const AiExcelDefinedName *dn = sheet.isEmpty() ? nullptr : outModel.findDefinedName(m.captured(3), sheet);
                if (!dn) continue; // reported as unknown by the scan below
                outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, dn->name, QStringLiteral("defined_name")});
                if (dn->isExternal) outModel.graph.externalDependencyCells.insert(fromAddr);
                else selfRef(fromAddr, sheet, dn->resolvedRef, depth + 1, selfRef);
                masked.replace(m.capturedStart(), m.capturedLength(), QString(m.capturedLength(), QLatin1Char(' ')));
            }
            remainder = masked;
        }

        auto idIt = kBareIdentRe.globalMatch(remainder);
        while (idIt.hasNext()) {
            const QString tok = idIt.next().captured(1);
            const QString tokUp = tok.toUpper();
            if (tokUp == QLatin1String("TRUE") || tokUp == QLatin1String("FALSE")) continue;

            const AiExcelDefinedName *matchedDn = outModel.findDefinedName(tok, currentSheet);
            if (matchedDn) {
                outModel.graph.edges.append(AiExcelDependencyEdge{fromAddr, matchedDn->name, QStringLiteral("defined_name")});
                if (matchedDn->isExternal) {
                    outModel.graph.externalDependencyCells.insert(fromAddr);
                } else {
                    selfRef(fromAddr, currentSheet, matchedDn->resolvedRef, depth + 1, selfRef);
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
            const QString resolved = resolveStructuredRefs(expr, sh.name, cs.row, cs.col, outModel.tables);
            if (resolved != expr) cs.resolvedFormula = resolved;
            resolveFormulaTargets(fromAddr, sh.name, resolved, 0, resolveFormulaTargets);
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

const AiExcelDefinedName *AiExcelWorkbookModel::findDefinedName(const QString &name, const QString &sheetName) const
{
    const AiExcelDefinedName *global = nullptr;
    for (const AiExcelDefinedName &dn : definedNames) {
        if (dn.name.compare(name, Qt::CaseInsensitive) != 0) continue;
        if (dn.localSheetName.isEmpty()) {
            if (!global) global = &dn;
        } else if (dn.localSheetName.compare(sheetName, Qt::CaseInsensitive) == 0) {
            return &dn;
        }
    }
    return global;
}

QString AiExcelWorkbookModel::resolveStructuredRefs(const QString &formula,
                                                    const QString &sheetName,
                                                    int row1,
                                                    int col1,
                                                    const QList<AiExcelTable> &tables)
{
    if (tables.isEmpty() || formula.isEmpty()) return formula;
    const AiExcelTable *own = nullptr; // [@Col] refers to the table around the cell
    for (const AiExcelTable &t : tables) {
        if (t.sheetName.compare(sheetName, Qt::CaseInsensitive) == 0 && row1 >= t.row1 && row1 <= t.row2 &&
            col1 >= t.col1 && col1 <= t.col2) own = &t;
    }
    auto findTable = [&](const QString &n) -> const AiExcelTable * {
        for (const AiExcelTable &t : tables) if (t.name.compare(n, Qt::CaseInsensitive) == 0) return &t;
        return nullptr;
    };
    auto isIdent = [](QChar c) {
        return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('.') || c == QLatin1Char('\\') || c == QLatin1Char('?');
    };
    auto closing = [&](int open) { // index of the matching ']', honouring the ' escape; -1 if none
        int depth = 0;
        for (int k = open; k < formula.size(); ++k) {
            const QChar c = formula.at(k);
            if (c == QLatin1Char('\'')) ++k;
            else if (c == QLatin1Char('[')) ++depth;
            else if (c == QLatin1Char(']') && --depth == 0) return k;
        }
        return -1;
    };

    QString out;
    const int n = formula.size();
    int i = 0;
    while (i < n) {
        const QChar ch = formula.at(i);
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) { // text literal or quoted sheet name
            int k = i + 1;
            while (k < n) {
                if (formula.at(k) != ch) { ++k; continue; }
                if (k + 1 < n && formula.at(k + 1) == ch) { k += 2; continue; }
                break;
            }
            out += formula.mid(i, k + 1 - i);
            i = k + 1;
            continue;
        }
        if (ch == QLatin1Char('[')) {
            const int e = closing(i);
            if (e < 0) return formula;
            const QChar after = e + 1 < n ? formula.at(e + 1) : QChar();
            QString ref;
            if (own && !isIdent(after) && after != QLatin1Char('!') && after != QLatin1Char('\''))
                ref = tableRefToA1(*own, formula.mid(i + 1, e - i - 1), row1);
            out += ref.isEmpty() ? formula.mid(i, e + 1 - i) : ref;
            i = e + 1;
            continue;
        }
        if (ch.isLetter() || ch == QLatin1Char('_') || ch == QLatin1Char('\\')) {
            const int start = i;
            while (i < n && isIdent(formula.at(i))) ++i;
            const QString ident = formula.mid(start, i - start);
            const bool qualified = start > 0 && (formula.at(start - 1) == QLatin1Char('!') || formula.at(start - 1) == QLatin1Char('$'));
            const AiExcelTable *t = qualified ? nullptr : findTable(ident);
            const QChar next = i < n ? formula.at(i) : QChar();
            if (next == QLatin1Char('[')) {
                const int e = closing(i);
                if (e < 0) return formula;
                out += t ? tableRefToA1(*t, formula.mid(i + 1, e - i - 1), row1) : formula.mid(start, e + 1 - start);
                i = e + 1;
            } else {
                out += t && next != QLatin1Char('(') && next != QLatin1Char('!') ? tableRefToA1(*t, QString(), row1) : ident;
            }
            continue;
        }
        if (ch.isDigit() || ch == QLatin1Char('$')) { // keep A1-like tails such as $AB12 together
            const int start = i++;
            while (i < n && isIdent(formula.at(i))) ++i;
            out += formula.mid(start, i - start);
            continue;
        }
        out += ch;
        ++i;
    }
    return out;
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
        {QStringLiteral("tables_count"), tables.size()},
        {QStringLiteral("dependency_graph"), graph.toJson()},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)},
        {QStringLiteral("parse_errors"), QJsonArray::fromStringList(parseErrors)}
    };
}

namespace {

static constexpr int kExcelMaxRow = 1048576;
static constexpr int kExcelMaxCol = 16384; // XFD

bool isExcelIdentStart(QChar ch)
{
    return ch.isLetter() || ch == QLatin1Char('_') || ch == QLatin1Char('\\');
}

bool isExcelIdentChar(QChar ch)
{
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('.') || ch == QLatin1Char('\\');
}

bool isExcelSheetNameUnquotedChar(QChar ch)
{
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('.');
}

bool tryParseColLettersStrict(QStringView colStr, int &colOut)
{
    if (colStr.isEmpty() || colStr.size() > 3) return false;
    int col = 0;
    for (const QChar ch : colStr) {
        const ushort u = ch.unicode();
        if (u >= 'A' && u <= 'Z') col = col * 26 + (u - 'A' + 1);
        else if (u >= 'a' && u <= 'z') col = col * 26 + (u - 'a' + 1);
        else return false;
    }
    if (col <= 0 || col > kExcelMaxCol) return false;
    colOut = col;
    return true;
}

struct ParsedRefEndpoint {
    bool isWholeRow = false;
    bool colAbs = false;
    QString colText;
    int col = 0;
    bool rowAbs = false;
    int row = 0;
    int endPos = 0;
};

bool tryParseCellRefAt(const QString &s, int pos, ParsedRefEndpoint &out)
{
    const int n = s.size();
    int i = pos;
    out = ParsedRefEndpoint{};
    if (i < n && s.at(i) == QLatin1Char('$')) {
        out.colAbs = true;
        ++i;
    }
    const int colStart = i;
    while (i < n) {
        const ushort u = s.at(i).unicode();
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z')) ++i;
        else break;
    }
    if (i == colStart || i - colStart > 3) return false;
    const QString colStr = s.mid(colStart, i - colStart);
    if (!tryParseColLettersStrict(colStr, out.col)) return false;

    if (i < n && s.at(i) == QLatin1Char('$')) {
        out.rowAbs = true;
        ++i;
    }
    const int rowStart = i;
    while (i < n && s.at(i).isDigit()) ++i;
    if (i == rowStart || i - rowStart > 7) return false;

    // Must NOT be immediately followed by identifier chars, '(', or '!' (avoids matching A1_name, LOG10(, Sheet2!...)
    if (i < n) {
        const QChar next = s.at(i);
        if (isExcelIdentChar(next) || next == QLatin1Char('(') || next == QLatin1Char('!')) {
            return false;
        }
    }

    bool ok = false;
    const int row = s.mid(rowStart, i - rowStart).toInt(&ok);
    if (!ok || row <= 0 || row > kExcelMaxRow) return false;

    out.colText = colStr;
    out.row = row;
    out.endPos = i;
    return true;
}

bool tryParseRowOnlyAt(const QString &s, int pos, ParsedRefEndpoint &out)
{
    const int n = s.size();
    int i = pos;
    out = ParsedRefEndpoint{};
    out.isWholeRow = true;
    if (i < n && s.at(i) == QLatin1Char('$')) {
        out.rowAbs = true;
        ++i;
    }
    const int rowStart = i;
    while (i < n && s.at(i).isDigit()) ++i;
    if (i == rowStart || i - rowStart > 7) return false;
    bool ok = false;
    const int row = s.mid(rowStart, i - rowStart).toInt(&ok);
    if (!ok || row <= 0 || row > kExcelMaxRow) return false;
    out.row = row;
    out.endPos = i;
    return true;
}

bool tryParseQuotedSheetTokenAt(const QString &s, int pos, QString &unquotedOut, int &endPosOut, bool &malformedOut)
{
    malformedOut = false;
    if (pos >= s.size() || s.at(pos) != QLatin1Char('\'')) return false;
    int i = pos + 1;
    const int n = s.size();
    QString val;
    bool closed = false;
    while (i < n) {
        if (s.at(i) == QLatin1Char('\'')) {
            if (i + 1 < n && s.at(i + 1) == QLatin1Char('\'')) {
                val.append(QLatin1Char('\''));
                i += 2;
                continue;
            }
            ++i;
            closed = true;
            break;
        }
        val.append(s.at(i));
        ++i;
    }
    if (!closed) {
        malformedOut = true;
        return false;
    }
    unquotedOut = val;
    endPosOut = i;
    return true;
}

bool tryParseSheetQualifierAt(const QString &s,
                              int pos,
                              QString &sheet1Out,
                              QString &sheet2Out,
                              bool &is3DOut,
                              int &afterBangOut,
                              bool &malformedOut)
{
    is3DOut = false;
    malformedOut = false;
    sheet1Out.clear();
    sheet2Out.clear();
    const int n = s.size();
    if (pos >= n) return false;

    if (s.at(pos) == QLatin1Char('\'')) {
        int end1 = pos;
        if (!tryParseQuotedSheetTokenAt(s, pos, sheet1Out, end1, malformedOut)) {
            return false;
        }
        if (end1 < n && s.at(end1) == QLatin1Char('!')) {
            // Check for Excel 3D syntax inside single quotes: 'Sheet1:Sheet3'!A1
            const int colonInside = sheet1Out.indexOf(QLatin1Char(':'));
            if (colonInside > 0 && colonInside + 1 < sheet1Out.size()) {
                sheet2Out = sheet1Out.mid(colonInside + 1);
                sheet1Out = sheet1Out.left(colonInside);
                is3DOut = true;
            }
            afterBangOut = end1 + 1;
            return true;
        }
        if (end1 < n && s.at(end1) == QLatin1Char(':')) {
            int pos2 = end1 + 1;
            int end2 = pos2;
            if (pos2 < n && s.at(pos2) == QLatin1Char('\'')) {
                if (!tryParseQuotedSheetTokenAt(s, pos2, sheet2Out, end2, malformedOut)) {
                    return false;
                }
            } else {
                while (end2 < n && isExcelSheetNameUnquotedChar(s.at(end2))) ++end2;
                sheet2Out = s.mid(pos2, end2 - pos2);
            }
            if (!sheet2Out.isEmpty() && end2 < n && s.at(end2) == QLatin1Char('!')) {
                is3DOut = true;
                afterBangOut = end2 + 1;
                return true;
            }
        }
        return false;
    }

    // Unquoted sheet name: Sheet1! or Sheet1:Sheet3!
    if (!isExcelSheetNameUnquotedChar(s.at(pos))) return false;
    int end1 = pos;
    while (end1 < n && isExcelSheetNameUnquotedChar(s.at(end1))) ++end1;
    if (end1 == pos) return false;
    if (end1 < n && s.at(end1) == QLatin1Char('!')) {
        sheet1Out = s.mid(pos, end1 - pos);
        afterBangOut = end1 + 1;
        return true;
    }
    if (end1 < n && s.at(end1) == QLatin1Char(':')) {
        const int pos2 = end1 + 1;
        int end2 = pos2;
        while (end2 < n && isExcelSheetNameUnquotedChar(s.at(end2))) ++end2;
        if (end2 > pos2 && end2 < n && s.at(end2) == QLatin1Char('!')) {
            sheet1Out = s.mid(pos, end1 - pos);
            sheet2Out = s.mid(pos2, end2 - pos2);
            is3DOut = true;
            afterBangOut = end2 + 1;
            return true;
        }
    }
    return false;
}

bool sheetRangeContainsTarget(const QStringList &sheetOrder,
                              const QString &s1,
                              const QString &s2,
                              const QString &targetSheetName)
{
    int i1 = -1, i2 = -1, it = -1;
    for (int i = 0; i < sheetOrder.size(); ++i) {
        if (sheetOrder.at(i).compare(s1, Qt::CaseInsensitive) == 0) i1 = i;
        if (sheetOrder.at(i).compare(s2, Qt::CaseInsensitive) == 0) i2 = i;
        if (sheetOrder.at(i).compare(targetSheetName, Qt::CaseInsensitive) == 0) it = i;
    }
    if (it < 0) return false;
    if (i1 < 0 || i2 < 0) {
        // Conservative refusal when endpoints can't be resolved unambiguously
        return true;
    }
    const int lo = qMin(i1, i2);
    const int hi = qMax(i1, i2);
    return it >= lo && it <= hi;
}

QString formatRefEndpoint(const ParsedRefEndpoint &ep, int newRow)
{
    if (ep.isWholeRow) {
        return (ep.rowAbs ? QStringLiteral("$") : QString()) + QString::number(newRow);
    }
    return (ep.colAbs ? QStringLiteral("$") : QString()) + ep.colText +
           (ep.rowAbs ? QStringLiteral("$") : QString()) + QString::number(newRow);
}

QString normalizeZipRelPath(const QString &basePartDir, QString rawTarget)
{
    rawTarget = rawTarget.trimmed().replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (rawTarget.startsWith(QLatin1Char('/'))) {
        rawTarget = rawTarget.mid(1);
    } else if (!basePartDir.isEmpty()) {
        rawTarget = basePartDir + QLatin1Char('/') + rawTarget;
    }
    QStringList outParts;
    for (const QString &seg : rawTarget.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (seg == QLatin1String(".")) continue;
        if (seg == QLatin1String("..")) {
            if (!outParts.isEmpty()) outParts.removeLast();
            continue;
        }
        outParts.append(seg);
    }
    return outParts.join(QLatin1Char('/'));
}

QString partDirOf(const QString &partPath)
{
    const int slash = partPath.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? partPath.left(slash) : QString();
}

QString relsFileForPart(const QString &partPath)
{
    const int slash = partPath.lastIndexOf(QLatin1Char('/'));
    if (slash < 0) return QStringLiteral("_rels/") + partPath + QStringLiteral(".rels");
    return partPath.left(slash) + QStringLiteral("/_rels/") + partPath.mid(slash + 1) + QStringLiteral(".rels");
}

bool readStrictDomFile(const QString &path, QDomDocument &domOut, QString *errOut)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть XML-часть '%1'.").arg(path);
        return false;
    }
    QString xmlErr;
    int xmlLine = 0;
    int xmlCol = 0;
    const bool ok = AiOoxmlPackage::setDomContentPreserveSpaces(domOut, f.readAll(), &xmlErr, &xmlLine, &xmlCol);
    if (!ok) {
        if (errOut) {
            *errOut = QStringLiteral("Ошибка XML в '%1' (%2:%3): %4")
                          .arg(path).arg(xmlLine).arg(xmlCol).arg(xmlErr);
        }
        return false;
    }
    return !domOut.documentElement().isNull();
}

bool writeUtf8DomFile(const QString &path, const QDomDocument &dom, QString *errOut)
{
    QByteArray raw = dom.toByteArray(-1);
    if (!raw.trimmed().startsWith("<?xml")) {
        raw.prepend("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n");
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Не удалось записать XML-часть '%1'.").arg(path);
        return false;
    }
    const qint64 written = f.write(raw);
    f.close();
    if (written != raw.size()) {
        if (errOut) *errOut = QStringLiteral("Неполная запись XML-части '%1'.").arg(path);
        return false;
    }
    return true;
}

bool sqrefOverlapsMinRow(const QString &sqref, int minRow1)
{
    const QStringList tokens = sqref.split(QRegularExpression(QStringLiteral("[\\s,;]+")), Qt::SkipEmptyParts);
    for (const QString &tok : tokens) {
        const QStringList parts = tok.split(QLatin1Char(':'));
        int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
        if (parts.size() >= 1 && parseCellCoord(parts.at(0), r1, c1)) {
            if (r1 >= minRow1) return true;
        }
        if (parts.size() >= 2 && parseCellCoord(parts.at(1), r2, c2)) {
            if (r2 >= minRow1) return true;
        }
    }
    return false;
}

int resolveSheetIdxByJsonSpec(const QList<QPair<QString, QString>> &sheets, const QJsonValue &sheetSpec, int defaultIdx)
{
    if (sheets.isEmpty()) return -1;
    if (sheetSpec.isUndefined() || sheetSpec.isNull()) return qBound(0, defaultIdx, sheets.size() - 1);
    if (sheetSpec.isDouble()) {
        const int idx = sheetSpec.toInt(-1);
        return (idx >= 0 && idx < sheets.size()) ? idx : -1;
    }
    const QString s = sheetSpec.toString().trimmed();
    if (s.isEmpty()) return qBound(0, defaultIdx, sheets.size() - 1);
    for (int i = 0; i < sheets.size(); ++i) {
        if (sheets.at(i).first.compare(s, Qt::CaseInsensitive) == 0) return i;
    }
    bool ok = false;
    const int idx = s.toInt(&ok);
    if (ok && idx >= 0 && idx < sheets.size()) return idx;
    return -1;
}

QJsonArray asJsonArrayOrSingle(const QJsonValue &v)
{
    if (v.isArray()) return v.toArray();
    if (v.isObject() && !v.toObject().isEmpty()) return QJsonArray{v};
    return {};
}

bool shiftSingleRangeStringForRowOp(const QString &refStr,
                                    int thresholdRow1,
                                    int delta,
                                    bool isAutoFilter,
                                    QString &newRefOut,
                                    QString &errOut)
{
    const QStringList parts = refStr.trimmed().split(QLatin1Char(':'));
    if (parts.size() != 2) {
        newRefOut = refStr;
        return true;
    }
    int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
    if (!parseCellCoord(parts.at(0), r1, c1) || !parseCellCoord(parts.at(1), r2, c2)) {
        newRefOut = refStr;
        return true;
    }
    int lo = qMin(r1, r2), hi = qMax(r1, r2);
    if (delta > 0) {
        if (lo >= thresholdRow1) lo += delta;
        if (hi >= thresholdRow1) hi += delta;
        if (hi > kExcelMaxRow) {
            errOut = QStringLiteral("Сдвиг строк превышает предел строк Excel (%1).").arg(kExcelMaxRow);
            return false;
        }
    } else {
        const int delStart = thresholdRow1;
        const int delEnd = thresholdRow1 - delta - 1;
        if (isAutoFilter && lo >= delStart && lo <= delEnd) {
            errOut = QStringLiteral("Удаление строки заголовка autoFilter (%1) не поддерживается.").arg(lo);
            return false;
        }
        if (lo >= delStart && hi <= delEnd) {
            errOut = QStringLiteral("Удаление всех строк диапазона '%1' не поддерживается.").arg(refStr);
            return false;
        }
        if (lo > delEnd) lo += delta;
        else if (lo >= delStart) lo = delStart;
        if (hi > delEnd) hi += delta;
        else if (hi >= delStart) hi = qMax(lo, delStart - 1);
    }
    newRefOut = colNumToLetters(qMin(c1, c2)) + QString::number(lo) + QLatin1Char(':') +
                colNumToLetters(qMax(c1, c2)) + QString::number(hi);
    return true;
}

void collectChartPartsFromWorkbook(const QString &workDir,
                                   const QList<QPair<QString, QString>> &sheetParts,
                                   QStringList &chartPartsOut)
{
    QSet<QString> seen;
    auto addChart = [&](const QString &relPath) {
        if (relPath.isEmpty()) return;
        const QString full = workDir + QLatin1Char('/') + relPath;
        if (QFileInfo::exists(full) && !seen.contains(relPath)) {
            seen.insert(relPath);
            chartPartsOut.append(relPath);
        }
    };

    auto readRels = [&](const QString &ownerPart) {
        QList<QPair<QString, QString>> res; // (type, resolvedPartPath)
        const QString relsFull = workDir + QLatin1Char('/') + relsFileForPart(ownerPart);
        if (!QFileInfo::exists(relsFull)) return res;
        QDomDocument rDom;
        if (!readStrictDomFile(relsFull, rDom, nullptr)) return res;
        const QString baseDir = partDirOf(ownerPart);
        for (const QDomElement &rel : xlDirectChildrenByLocal(rDom.documentElement(), QStringLiteral("Relationship"))) {
            const QString mode = xlAttrLocal(rel, QStringLiteral("TargetMode"));
            if (mode.compare(QStringLiteral("External"), Qt::CaseInsensitive) == 0) continue;
            const QString type = xlAttrLocal(rel, QStringLiteral("Type"));
            const QString target = normalizeZipRelPath(baseDir, xlAttrLocal(rel, QStringLiteral("Target")));
            res.append({type, target});
        }
        return res;
    };

    for (const auto &sp : sheetParts) {
        for (const auto &rel : readRels(sp.second)) {
            if (rel.first.contains(QLatin1String("/chart"), Qt::CaseInsensitive) &&
                !rel.first.contains(QLatin1String("chartsheet"), Qt::CaseInsensitive)) {
                addChart(rel.second);
            } else if (rel.first.contains(QLatin1String("/drawing"), Qt::CaseInsensitive)) {
                for (const auto &drel : readRels(rel.second)) {
                    if (drel.first.contains(QLatin1String("/chart"), Qt::CaseInsensitive)) {
                        addChart(drel.second);
                    }
                }
            }
        }
    }

    // Fallback scan of xl/charts/*.xml so no chartsheet/non-standard-rel chart is missed
    const QString chartsDir = workDir + QStringLiteral("/xl/charts");
    if (QDir(chartsDir).exists()) {
        QDirIterator it(chartsDir, {QStringLiteral("*.xml")}, QDir::Files);
        while (it.hasNext()) {
            const QString abs = it.next();
            const QString rel = QDir(workDir).relativeFilePath(abs).replace(QLatin1Char('\\'), QLatin1Char('/'));
            addChart(rel);
        }
    }
    std::sort(chartPartsOut.begin(), chartPartsOut.end());
}

void removeChartFormulaCaches(QDomElement &fParent)
{
    QDomElement ch = fParent.firstChildElement();
    while (!ch.isNull()) {
        QDomElement next = ch.nextSiblingElement();
        const QString loc = xlLocalTag(ch);
        if (loc == QLatin1String("numCache") ||
            loc == QLatin1String("strCache") ||
            loc == QLatin1String("multiLvlStrCache")) {
            fParent.removeChild(ch);
        }
        ch = next;
    }
}

void collectChartFormulaElements(const QDomElement &el, QList<QDomElement> &out)
{
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (xlLocalTag(ch) == QLatin1String("f")) {
            out.append(ch);
        } else {
            collectChartFormulaElements(ch, out);
        }
    }
}

bool formulaMayReferenceSheet(const QString &formula,
                              const QString &targetSheetName,
                              const QString &currentSheetName)
{
    if (currentSheetName.compare(targetSheetName, Qt::CaseInsensitive) == 0) return true;
    return formula.contains(targetSheetName, Qt::CaseInsensitive);
}

bool worksheetHasSharedFormulas(const QDomDocument &wsDom)
{
    const QDomElement sheetData = xlFirstChildByLocal(wsDom.documentElement(), QStringLiteral("sheetData"));
    if (sheetData.isNull()) return false;
    for (QDomElement rEl = sheetData.firstChildElement(); !rEl.isNull(); rEl = rEl.nextSiblingElement()) {
        if (xlLocalTag(rEl) != QLatin1String("row")) continue;
        for (QDomElement cEl = rEl.firstChildElement(); !cEl.isNull(); cEl = cEl.nextSiblingElement()) {
            if (xlLocalTag(cEl) != QLatin1String("c")) continue;
            const QDomElement fEl = xlFirstChildByLocal(cEl, QStringLiteral("f"));
            if (!fEl.isNull() && xlAttrLocal(fEl, QStringLiteral("t")).trimmed().compare(QStringLiteral("shared"), Qt::CaseInsensitive) == 0) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

QString AiExcelStructuralRefPlan::rewriteFormulaForRowShift(const QString &formula,
                                                            const QString &currentSheetName,
                                                            const QString &targetSheetName,
                                                            const QStringList &sheetOrder,
                                                            int thresholdRow1,
                                                            int delta,
                                                            int formulaOriginalRow1,
                                                            bool isChartFormula,
                                                            bool &changedOut,
                                                            QString &unsupportedReasonOut)
{
    changedOut = false;
    unsupportedReasonOut.clear();
    if (formula.isEmpty() || delta == 0) return formula;

    static const QRegularExpression aggPrefixRe(
        QStringLiteral(R"((?:SUM|SUMIF|SUMIFS|AVERAGE|AVERAGEIF|AVERAGEIFS|MIN|MAX|COUNT|COUNTA|SUBTOTAL|AGGREGATE|СУММ|СУММЕСЛИ|СУММЕСЛИМН|СРЗНАЧ|МИН|МАКС|СЧЁТ|СЧЕТ|СЧЁТЗ|СЧЕТЗ|ПРОМЕЖУТОЧНЫЕ\.ИТОГИ)\s*\([^()]*$)"),
        QRegularExpression::CaseInsensitiveOption);

    const bool isSameSheet = !currentSheetName.isEmpty() &&
                             currentSheetName.compare(targetSheetName, Qt::CaseInsensitive) == 0;

    auto shiftRangeRows = [&](const ParsedRefEndpoint &ep1,
                              const ParsedRefEndpoint &ep2,
                              int exprStartPos,
                              bool &becameRefErr) -> QPair<int, int> {
        becameRefErr = false;
        int r1 = ep1.row;
        int r2 = ep2.row;
        const int lo = qMin(r1, r2);
        const int hi = qMax(r1, r2);

        if (delta > 0) {
            int newLo = (lo >= thresholdRow1) ? (lo + delta) : lo;
            int newHi = (hi >= thresholdRow1) ? (hi + delta) : hi;

            // Preserve Excel-style totals-row expansion when inserting immediately before a local summary row
            if (!isChartFormula && isSameSheet &&
                formulaOriginalRow1 >= thresholdRow1 &&
                lo < thresholdRow1 && hi == thresholdRow1 - 1) {
                const bool sameColVertical = (!ep1.isWholeRow && !ep2.isWholeRow && ep1.col == ep2.col);
                const bool insideAggFn = aggPrefixRe.match(formula.left(exprStartPos)).hasMatch();
                if (sameColVertical || insideAggFn) {
                    newHi = hi + delta;
                }
            }
            if (newLo > kExcelMaxRow || newHi > kExcelMaxRow) {
                unsupportedReasonOut = QStringLiteral("row_limit_exceeded");
                return {r1, r2};
            }
            return (r1 <= r2) ? qMakePair(newLo, newHi) : qMakePair(newHi, newLo);
        }

        // Delete [delStart .. delEnd]
        const int delStart = thresholdRow1;
        const int delEnd = thresholdRow1 - delta - 1;
        if (lo >= delStart && hi <= delEnd) {
            becameRefErr = true;
            return {0, 0};
        }
        int newLo = lo;
        if (lo > delEnd) newLo = lo + delta;
        else if (lo >= delStart) newLo = delStart;
        int newHi = hi;
        if (hi > delEnd) newHi = hi + delta;
        else if (hi >= delStart) newHi = qMax(newLo, delStart - 1);
        return (r1 <= r2) ? qMakePair(newLo, newHi) : qMakePair(newHi, newLo);
    };

    auto shiftSingleRow = [&](int rowNum, bool &becameRefErr) -> int {
        becameRefErr = false;
        if (delta > 0) {
            const int nr = (rowNum >= thresholdRow1) ? (rowNum + delta) : rowNum;
            if (nr > kExcelMaxRow) {
                unsupportedReasonOut = QStringLiteral("row_limit_exceeded");
                return rowNum;
            }
            return nr;
        }
        const int delStart = thresholdRow1;
        const int delEnd = thresholdRow1 - delta - 1;
        if (rowNum > delEnd) return rowNum + delta;
        if (rowNum >= delStart) {
            becameRefErr = true;
            return 0;
        }
        return rowNum;
    };

    QString out;
    out.reserve(formula.size() + 16);
    const int n = formula.size();
    int i = 0;

    while (i < n) {
        const QChar ch = formula.at(i);

        // 1. Double-quoted string literal: emit verbatim (handling "" escape)
        if (ch == QLatin1Char('"')) {
            const int start = i++;
            bool closed = false;
            while (i < n) {
                if (formula.at(i) == QLatin1Char('"')) {
                    if (i + 1 < n && formula.at(i + 1) == QLatin1Char('"')) {
                        i += 2;
                        continue;
                    }
                    ++i;
                    closed = true;
                    break;
                }
                ++i;
            }
            if (!closed) {
                unsupportedReasonOut = QStringLiteral("unterminated_string_literal");
                return formula;
            }
            out.append(formula.mid(start, i - start));
            continue;
        }

        // 2. Error literals (#REF!, #NAME?, #DIV/0!, etc.): emit verbatim
        if (ch == QLatin1Char('#')) {
            const int start = i++;
            while (i < n && (formula.at(i).isLetterOrNumber() || formula.at(i) == QLatin1Char('/') ||
                             formula.at(i) == QLatin1Char('!') || formula.at(i) == QLatin1Char('?'))) {
                const QChar cur = formula.at(i++);
                if (cur == QLatin1Char('!') || cur == QLatin1Char('?')) break;
            }
            out.append(formula.mid(start, i - start));
            continue;
        }

        // 3. External workbook reference bracket [Book.xlsx]Sheet!A1: emit verbatim until whitespace/operator
        if (ch == QLatin1Char('[')) {
            const int start = i++;
            while (i < n && formula.at(i) != QLatin1Char(']')) ++i;
            if (i < n) ++i;
            // Consume optional following sheet!ref so external workbook refs are never shifted
            while (i < n && (isExcelSheetNameUnquotedChar(formula.at(i)) || formula.at(i) == QLatin1Char('\'') ||
                             formula.at(i) == QLatin1Char('!') || formula.at(i) == QLatin1Char('$') ||
                             formula.at(i) == QLatin1Char(':'))) {
                if (formula.at(i) == QLatin1Char('\'')) {
                    QString dummy;
                    int endQ = i;
                    bool bad = false;
                    if (tryParseQuotedSheetTokenAt(formula, i, dummy, endQ, bad) && !bad) {
                        i = endQ;
                        continue;
                    }
                    break;
                }
                ++i;
            }
            out.append(formula.mid(start, i - start));
            continue;
        }

        // 4. Sheet-qualified reference (quoted '...'! or unquoted Sheet!) or 3D ref
        const bool prevIsIdentBoundary = (i == 0) ||
                                         (!isExcelIdentChar(formula.at(i - 1)) &&
                                          formula.at(i - 1) != QLatin1Char('$') &&
                                          formula.at(i - 1) != QLatin1Char('!'));
        if (prevIsIdentBoundary && (ch == QLatin1Char('\'') || isExcelSheetNameUnquotedChar(ch))) {
            QString s1, s2;
            bool is3D = false;
            int afterBang = i;
            bool badSheet = false;
            if (tryParseSheetQualifierAt(formula, i, s1, s2, is3D, afterBang, badSheet)) {
                if (is3D) {
                    if (sheetRangeContainsTarget(sheetOrder, s1, s2, targetSheetName)) {
                        unsupportedReasonOut = QStringLiteral("unsupported_3d_reference:%1:%2").arg(s1, s2);
                        return formula;
                    }
                    out.append(formula.mid(i, afterBang - i));
                    i = afterBang;
                    continue;
                }
                const QString rawPrefix = formula.mid(i, afterBang - i);
                const bool applies = (s1.compare(targetSheetName, Qt::CaseInsensitive) == 0);

                // Check cell or row range immediately after Sheet!
                ParsedRefEndpoint ep1;
                if (tryParseCellRefAt(formula, afterBang, ep1)) {
                    int posAfter1 = ep1.endPos;
                    if (posAfter1 < n && formula.at(posAfter1) == QLatin1Char(':')) {
                        int rhsStart = posAfter1 + 1;
                        QString repeatedPrefix;
                        // Handle rare repeated sheet qualifier: Main!A1:Main!A3
                        {
                            QString rs1, rs2;
                            bool rIs3D = false;
                            int rAfterBang = rhsStart;
                            bool rBad = false;
                            if (tryParseSheetQualifierAt(formula, rhsStart, rs1, rs2, rIs3D, rAfterBang, rBad) &&
                                !rIs3D && rs1.compare(s1, Qt::CaseInsensitive) == 0) {
                                repeatedPrefix = formula.mid(rhsStart, rAfterBang - rhsStart);
                                rhsStart = rAfterBang;
                            }
                        }
                        ParsedRefEndpoint ep2;
                        if (tryParseCellRefAt(formula, rhsStart, ep2)) {
                            if (applies) {
                                bool refErr = false;
                                const auto nr = shiftRangeRows(ep1, ep2, i, refErr);
                                if (!unsupportedReasonOut.isEmpty()) return formula;
                                if (refErr) {
                                    out.append(QStringLiteral("#REF!"));
                                    changedOut = true;
                                } else {
                                    const QString rebuilt = rawPrefix + formatRefEndpoint(ep1, nr.first) +
                                                            QLatin1Char(':') + repeatedPrefix +
                                                            formatRefEndpoint(ep2, nr.second);
                                    if (rebuilt != formula.mid(i, ep2.endPos - i)) changedOut = true;
                                    out.append(rebuilt);
                                }
                            } else {
                                out.append(formula.mid(i, ep2.endPos - i));
                            }
                            i = ep2.endPos;
                            continue;
                        }
                    }
                    if (applies) {
                        bool refErr = false;
                        const int nr = shiftSingleRow(ep1.row, refErr);
                        if (!unsupportedReasonOut.isEmpty()) return formula;
                        if (refErr) {
                            out.append(QStringLiteral("#REF!"));
                            changedOut = true;
                        } else {
                            const QString rebuilt = rawPrefix + formatRefEndpoint(ep1, nr);
                            if (rebuilt != formula.mid(i, ep1.endPos - i)) changedOut = true;
                            out.append(rebuilt);
                        }
                    } else {
                        out.append(formula.mid(i, ep1.endPos - i));
                    }
                    i = ep1.endPos;
                    continue;
                }

                // Whole-row range after Sheet!: e.g. Main!$1:$3
                ParsedRefEndpoint rep1;
                if (tryParseRowOnlyAt(formula, afterBang, rep1) &&
                    rep1.endPos < n && formula.at(rep1.endPos) == QLatin1Char(':')) {
                    ParsedRefEndpoint rep2;
                    if (tryParseRowOnlyAt(formula, rep1.endPos + 1, rep2)) {
                        if (rep2.endPos >= n || !isExcelIdentChar(formula.at(rep2.endPos))) {
                            if (applies) {
                                bool refErr = false;
                                const auto nr = shiftRangeRows(rep1, rep2, i, refErr);
                                if (!unsupportedReasonOut.isEmpty()) return formula;
                                if (refErr) {
                                    out.append(QStringLiteral("#REF!"));
                                    changedOut = true;
                                } else {
                                    const QString rebuilt = rawPrefix + formatRefEndpoint(rep1, nr.first) +
                                                            QLatin1Char(':') + formatRefEndpoint(rep2, nr.second);
                                    if (rebuilt != formula.mid(i, rep2.endPos - i)) changedOut = true;
                                    out.append(rebuilt);
                                }
                            } else {
                                out.append(formula.mid(i, rep2.endPos - i));
                            }
                            i = rep2.endPos;
                            continue;
                        }
                    }
                }

                // Otherwise (e.g. Sheet!DefinedName or Sheet!$A:$B), emit qualifier verbatim
                out.append(rawPrefix);
                i = afterBang;
                continue;
            }
            if (badSheet) {
                unsupportedReasonOut = QStringLiteral("unterminated_quoted_sheet_name");
                return formula;
            }
        }

        // 5. Unqualified cell / range / whole-row ref
        if (prevIsIdentBoundary && (ch == QLatin1Char('$') || ch.isLetter() || ch.isDigit())) {
            ParsedRefEndpoint ep1;
            if (tryParseCellRefAt(formula, i, ep1)) {
                if (ep1.endPos < n && formula.at(ep1.endPos) == QLatin1Char(':')) {
                    ParsedRefEndpoint ep2;
                    if (tryParseCellRefAt(formula, ep1.endPos + 1, ep2)) {
                        if (isSameSheet) {
                            bool refErr = false;
                            const auto nr = shiftRangeRows(ep1, ep2, i, refErr);
                            if (!unsupportedReasonOut.isEmpty()) return formula;
                            if (refErr) {
                                out.append(QStringLiteral("#REF!"));
                                changedOut = true;
                            } else {
                                const QString rebuilt = formatRefEndpoint(ep1, nr.first) +
                                                        QLatin1Char(':') + formatRefEndpoint(ep2, nr.second);
                                if (rebuilt != formula.mid(i, ep2.endPos - i)) changedOut = true;
                                out.append(rebuilt);
                            }
                        } else {
                            out.append(formula.mid(i, ep2.endPos - i));
                        }
                        i = ep2.endPos;
                        continue;
                    }
                }
                if (isSameSheet) {
                    bool refErr = false;
                    const int nr = shiftSingleRow(ep1.row, refErr);
                    if (!unsupportedReasonOut.isEmpty()) return formula;
                    if (refErr) {
                        out.append(QStringLiteral("#REF!"));
                        changedOut = true;
                    } else {
                        const QString rebuilt = formatRefEndpoint(ep1, nr);
                        if (rebuilt != formula.mid(i, ep1.endPos - i)) changedOut = true;
                        out.append(rebuilt);
                    }
                } else {
                    out.append(formula.mid(i, ep1.endPos - i));
                }
                i = ep1.endPos;
                continue;
            }

            // Whole-row range (unqualified): e.g. $1:$3
            ParsedRefEndpoint rep1;
            if (tryParseRowOnlyAt(formula, i, rep1) &&
                rep1.endPos < n && formula.at(rep1.endPos) == QLatin1Char(':')) {
                ParsedRefEndpoint rep2;
                if (tryParseRowOnlyAt(formula, rep1.endPos + 1, rep2) &&
                    (rep2.endPos >= n || !isExcelIdentChar(formula.at(rep2.endPos)))) {
                    if (isSameSheet) {
                        bool refErr = false;
                        const auto nr = shiftRangeRows(rep1, rep2, i, refErr);
                        if (!unsupportedReasonOut.isEmpty()) return formula;
                        if (refErr) {
                            out.append(QStringLiteral("#REF!"));
                            changedOut = true;
                        } else {
                            const QString rebuilt = formatRefEndpoint(rep1, nr.first) +
                                                    QLatin1Char(':') + formatRefEndpoint(rep2, nr.second);
                            if (rebuilt != formula.mid(i, rep2.endPos - i)) changedOut = true;
                            out.append(rebuilt);
                        }
                    } else {
                        out.append(formula.mid(i, rep2.endPos - i));
                    }
                    i = rep2.endPos;
                    continue;
                }
            }
        }

        // 6. Function call / identifier check (detect INDIRECT / OFFSET dynamic addressing)
        if (prevIsIdentBoundary && isExcelIdentStart(ch)) {
            const int start = i++;
            while (i < n && isExcelIdentChar(formula.at(i))) ++i;
            const QString ident = formula.mid(start, i - start);
            int look = i;
            while (look < n && formula.at(look).isSpace()) ++look;
            if (look < n && formula.at(look) == QLatin1Char('(')) {
                const QString upper = ident.toUpper();
                if (upper == QLatin1String("INDIRECT") || upper == QLatin1String("OFFSET")) {
                    unsupportedReasonOut = QStringLiteral("unsupported_dynamic_reference:%1").arg(upper);
                    return formula;
                }
            }
            out.append(ident);
            continue;
        }

        out.append(ch);
        ++i;
    }

    return out;
}

namespace {

/// Shifts a space-separated sqref. Fully deleted areas are dropped. baseBefore/baseAfter are the
/// first cell the rule formulas refer to and the original cell that becomes the first one.
bool shiftSqref(const QString &sqref, int threshold, int delta, QString &out,
                QPair<int, int> &baseBefore, QPair<int, int> &baseAfter, QString *errOut)
{
    QStringList kept;
    baseBefore = baseAfter = {0, 0};
    const int delEnd = threshold - delta - 1;
    for (const QString &tok : sqref.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts)) {
        const auto b = parseMergeBounds(tok);
        if (b.size() != 2) { // whole columns such as A:A do not move with rows
            kept.append(tok);
            continue;
        }
        int lo = b.at(0).first, hi = b.at(1).first;
        if (baseBefore.first == 0) baseBefore = {lo, b.at(0).second};
        int firstKept = lo;
        if (delta > 0) {
            if (lo >= threshold) lo += delta;
            if (hi >= threshold) hi += delta;
            if (hi > kExcelMaxRow) {
                if (errOut) *errOut = QStringLiteral("диапазон '%1' выходит за последнюю строку Excel.").arg(tok);
                return false;
            }
        } else {
            if (lo >= threshold && hi <= delEnd) continue;
            if (lo >= threshold && lo <= delEnd) firstKept = delEnd + 1;
            lo = lo > delEnd ? lo + delta : qMin(lo, threshold);
            hi = hi > delEnd ? hi + delta : qMin(hi, threshold - 1);
        }
        if (baseAfter.first == 0) baseAfter = {firstKept, b.at(0).second};
        const QString a = makeCellRef(lo, b.at(0).second), z = makeCellRef(hi, b.at(1).second);
        kept.append(a == z ? a : a + QLatin1Char(':') + z);
    }
    out = kept.join(QLatin1Char(' '));
    return true;
}

void setElementText(QDomElement el, const QString &text)
{
    while (el.hasChildNodes()) el.removeChild(el.firstChild());
    el.appendChild(el.ownerDocument().createTextNode(text));
}

/// Formula-bearing leaves of a rule: formula, formula1, formula2 and xm:f.
void collectRuleFormulas(const QDomElement &el, QList<QDomElement> &out)
{
    static const QSet<QString> tags = {QStringLiteral("formula"), QStringLiteral("formula1"), QStringLiteral("formula2"), QStringLiteral("f")};
    if (el.firstChildElement().isNull()) {
        if (tags.contains(xlLocalTag(el))) out.append(el);
        return;
    }
    for (QDomElement c = el.firstChildElement(); !c.isNull(); c = c.nextSiblingElement()) collectRuleFormulas(c, out);
}

/// Elements that own an sqref: attribute form (main schema) or an xm:sqref child (x14).
void collectSqrefOwners(const QDomElement &el, QList<QDomElement> &out)
{
    const QString tag = xlLocalTag(el);
    if (tag == QLatin1String("sheetData") || tag == QLatin1String("sheetViews")) return;
    if (el.hasAttribute(QStringLiteral("sqref")) || !xlFirstChildByLocal(el, QStringLiteral("sqref")).isNull()) {
        out.append(el);
        return;
    }
    for (QDomElement c = el.firstChildElement(); !c.isNull(); c = c.nextSiblingElement()) collectSqrefOwners(c, out);
}

/// Removes an emptied rule together with containers that must not stay empty.
void removeWithEmptyParents(QDomElement el)
{
    while (true) {
        QDomElement parent = el.parentNode().toElement();
        if (parent.isNull()) return;
        parent.removeChild(el);
        if (parent.parentNode().toElement().isNull()) return; // <worksheet> itself
        int left = 0;
        for (QDomElement c = parent.firstChildElement(); !c.isNull(); c = c.nextSiblingElement()) ++left;
        if (left > 0) {
            if (parent.hasAttribute(QStringLiteral("count"))) parent.setAttribute(QStringLiteral("count"), left);
            return;
        }
        el = parent;
    }
}

bool shiftSortRefs(const QDomElement &el, int threshold, int delta, bool &changed)
{
    for (QDomElement c = el.firstChildElement(); !c.isNull(); c = c.nextSiblingElement()) {
        const QString tag = xlLocalTag(c);
        if (tag == QLatin1String("sheetData")) continue;
        if (tag == QLatin1String("sortState") || tag == QLatin1String("sortCondition")) {
            const QString ref = xlAttrLocal(c, QStringLiteral("ref"));
            QString next, err;
            if (shiftSingleRangeStringForRowOp(ref, threshold, delta, false, next, err) && next != ref) {
                c.setAttribute(QStringLiteral("ref"), next);
                changed = true;
            }
        }
        shiftSortRefs(c, threshold, delta, changed);
    }
    return true;
}

} // namespace

bool AiExcelStructuralRefPlan::shiftWorksheetMetadata(QDomDocument &wsDom,
                                                      const QString &currentSheetName,
                                                      const QString &targetSheetName,
                                                      const QStringList &sheetOrder,
                                                      int thresholdRow1,
                                                      int delta,
                                                      bool *changedOut,
                                                      QString *errOut)
{
    if (changedOut) *changedOut = false;
    bool changed = false;
    const bool same = currentSheetName.compare(targetSheetName, Qt::CaseInsensitive) == 0;
    QList<QDomElement> owners;
    collectSqrefOwners(wsDom.documentElement(), owners);
    for (const QDomElement &owner : owners) {
        QDomElement el = owner;
        QDomElement child = xlFirstChildByLocal(el, QStringLiteral("sqref"));
        const bool asAttr = el.hasAttribute(QStringLiteral("sqref"));
        const QString before = asAttr ? el.attribute(QStringLiteral("sqref")) : child.text();
        QString after = before;
        QPair<int, int> b0, b1;
        if (same) {
            if (!shiftSqref(before, thresholdRow1, delta, after, b0, b1, errOut)) return false;
            if (after.isEmpty() && !before.trimmed().isEmpty()) {
                removeWithEmptyParents(el);
                changed = true;
                continue;
            }
        }
        QList<QDomElement> formulas;
        collectRuleFormulas(el, formulas);
        for (const QDomElement &f : formulas) {
            const QString old = f.text();
            QString cur = old;
            // Relative references count from the first cell: when it is deleted, move the base first.
            if (b0.first > 0 && b1.first > 0) cur = expandSharedFormulaExpr(cur, b1.first - b0.first, b1.second - b0.second);
            bool ch = false;
            QString unsup;
            const QString next = rewriteFormulaForRowShift(cur, currentSheetName, targetSheetName, sheetOrder,
                                                           thresholdRow1, delta, 0, false, ch, unsup);
            if (!unsup.isEmpty()) {
                // INDIRECT/OFFSET cannot be rewritten; a rule that does not move keeps its meaning.
                if (after == before && !unsup.startsWith(QLatin1String("unsupported_3d"))) continue;
                if (errOut) *errOut = QStringLiteral("правило для '%1' содержит неподдерживаемую зависимость (%2).").arg(before, unsup);
                return false;
            }
            if (next != old) {
                setElementText(f, next);
                changed = true;
            }
        }
        if (after != before) {
            if (asAttr) el.setAttribute(QStringLiteral("sqref"), after);
            else setElementText(child, after);
            changed = true;
        }
    }
    if (same) shiftSortRefs(wsDom.documentElement(), thresholdRow1, delta, changed);
    if (changedOut) *changedOut = changed;
    return true;
}

bool AiExcelStructuralRefPlan::shiftTablePart(QDomDocument &tableDom,
                                              const QString &tableSheetName,
                                              const QString &targetSheetName,
                                              const QStringList &sheetOrder,
                                              int thresholdRow1,
                                              int delta,
                                              bool *changedOut,
                                              QString *errOut)
{
    if (changedOut) *changedOut = false;
    auto fail = [&](const QString &m) {
        if (errOut) *errOut = m;
        return false;
    };
    bool changed = false;
    QDomElement root = tableDom.documentElement();
    if (tableSheetName.compare(targetSheetName, Qt::CaseInsensitive) == 0) {
        AiExcelTable t;
        if (!readTablePart(tableDom, t)) return fail(QStringLiteral("некорректное описание таблицы Excel на листе '%1'.").arg(tableSheetName));
        if (delta < 0) {
            const int delEnd = thresholdRow1 - delta - 1;
            const int d1 = t.row1 + t.headerRows, d2 = t.row2 - t.totalsRows;
            auto hits = [&](int a, int b) { return qMin(b, delEnd) - qMax(a, thresholdRow1) + 1; };
            if (t.headerRows > 0 && hits(t.row1, d1 - 1) > 0)
                return fail(QStringLiteral("удаляется строка заголовка таблицы '%1'.").arg(t.name));
            if (t.totalsRows > 0 && hits(d2 + 1, t.row2) > 0)
                return fail(QStringLiteral("удаляется строка итогов таблицы '%1'.").arg(t.name));
            if (hits(d1, d2) >= d2 - d1 + 1)
                return fail(QStringLiteral("удаляются все строки данных таблицы '%1'.").arg(t.name));
        }
        QList<QDomElement> refs{root};
        const QDomElement af = xlFirstChildByLocal(root, QStringLiteral("autoFilter"));
        if (!af.isNull()) refs.append(af);
        for (QDomElement &el : refs) {
            const QString ref = xlAttrLocal(el, QStringLiteral("ref"));
            QString next, err;
            if (!shiftSingleRangeStringForRowOp(ref, thresholdRow1, delta, false, next, err)) return fail(err);
            if (next != ref) {
                el.setAttribute(QStringLiteral("ref"), next);
                changed = true;
            }
        }
        shiftSortRefs(root, thresholdRow1, delta, changed);
    }
    for (const QDomElement &col : xlDirectChildrenByLocal(xlFirstChildByLocal(root, QStringLiteral("tableColumns")), QStringLiteral("tableColumn"))) {
        for (const char *tag : {"calculatedColumnFormula", "totalsRowFormula"}) {
            const QDomElement f = xlFirstChildByLocal(col, QLatin1String(tag));
            if (f.isNull()) continue;
            bool ch = false;
            QString unsup;
            const QString next = rewriteFormulaForRowShift(f.text(), tableSheetName, targetSheetName, sheetOrder,
                                                           thresholdRow1, delta, 0, false, ch, unsup);
            if (!unsup.isEmpty()) return fail(QStringLiteral("формула столбца таблицы содержит неподдерживаемую зависимость (%1).").arg(unsup));
            if (ch) {
                setElementText(f, next);
                changed = true;
            }
        }
    }
    if (changedOut) *changedOut = changed;
    return true;
}

bool AiExcelStructuralRefPlan::expandSharedFormulasInWorksheet(QDomDocument &wsDom,
                                                               const QString &sheetName,
                                                               int *expandedCountOut,
                                                               QString *errOut)
{
    if (expandedCountOut) *expandedCountOut = 0;
    QDomElement sheetData = xlFirstChildByLocal(wsDom.documentElement(), QStringLiteral("sheetData"));
    if (sheetData.isNull()) return true;

    struct MasterInfo {
        int baseRow = 0;
        int baseCol = 0;
        QString masterExpr;
    };
    QHash<int, MasterInfo> masters;
    QList<QPair<QDomElement, int>> pendingSlaves; // (fEl, si)
    QList<QPair<int, int>> slaveCoords;
    int expanded = 0;

    for (QDomElement rowEl = sheetData.firstChildElement(); !rowEl.isNull(); rowEl = rowEl.nextSiblingElement()) {
        if (xlLocalTag(rowEl) != QLatin1String("row")) continue;
        for (QDomElement cEl = rowEl.firstChildElement(); !cEl.isNull(); cEl = cEl.nextSiblingElement()) {
            if (xlLocalTag(cEl) != QLatin1String("c")) continue;
            QDomElement fEl = xlFirstChildByLocal(cEl, QStringLiteral("f"));
            if (fEl.isNull()) continue;
            if (xlAttrLocal(fEl, QStringLiteral("t")).trimmed().compare(QStringLiteral("shared"), Qt::CaseInsensitive) != 0) {
                continue;
            }
            int r = 0, c = 0;
            if (!parseCellCoord(xlAttrLocal(cEl, QStringLiteral("r")), r, c)) continue;
            bool siOk = false;
            const int si = xlAttrLocal(fEl, QStringLiteral("si")).toInt(&siOk);
            const QString txt = fEl.text().trimmed();
            if (!txt.isEmpty()) {
                if (siOk) masters.insert(si, MasterInfo{r, c, txt});
                fEl.removeAttribute(QStringLiteral("t"));
                fEl.removeAttribute(QStringLiteral("ref"));
                fEl.removeAttribute(QStringLiteral("si"));
                ++expanded;
            } else {
                if (!siOk) {
                    if (errOut) {
                        *errOut = QStringLiteral("Общая формула на листе '%1' (ячейка %2) не содержит индекса si.")
                                      .arg(sheetName, xlAttrLocal(cEl, QStringLiteral("r")));
                    }
                    return false;
                }
                pendingSlaves.append({fEl, si});
                slaveCoords.append({r, c});
            }
        }
    }

    for (int k = 0; k < pendingSlaves.size(); ++k) {
        const int si = pendingSlaves.at(k).second;
        if (!masters.contains(si)) {
            if (errOut) {
                *errOut = QStringLiteral("Отсутствует главная shared-формула si=%1 на листе '%2'.")
                              .arg(si).arg(sheetName);
            }
            return false;
        }
        const MasterInfo &m = masters.value(si);
        const int r = slaveCoords.at(k).first;
        const int c = slaveCoords.at(k).second;
        const QString expandedExpr = expandSharedFormulaExpr(m.masterExpr, r - m.baseRow, c - m.baseCol);
        QDomElement fEl = pendingSlaves.at(k).first;
        while (fEl.hasChildNodes()) fEl.removeChild(fEl.firstChild());
        fEl.appendChild(wsDom.createTextNode(expandedExpr));
        fEl.removeAttribute(QStringLiteral("t"));
        fEl.removeAttribute(QStringLiteral("ref"));
        fEl.removeAttribute(QStringLiteral("si"));
        ++expanded;
    }

    if (expandedCountOut) *expandedCountOut = expanded;
    return true;
}

bool AiExcelStructuralRefPlan::buildAndValidateFromArgs(const QString &workDir,
                                                        const QJsonObject &args,
                                                        AiExcelStructuralRefPlan &planOut,
                                                        QString *errOut)
{
    planOut = AiExcelStructuralRefPlan{};
    auto fail = [&](const QString &msg) -> bool {
        planOut.error = msg;
        if (errOut) *errOut = msg;
        return false;
    };

    const QJsonArray deleteRowsArr = asJsonArrayOrSingle(args.value(QStringLiteral("delete_rows")));
    const QJsonArray insertRowsArr = asJsonArrayOrSingle(args.value(QStringLiteral("insert_rows")));
    if (deleteRowsArr.isEmpty() && insertRowsArr.isEmpty()) {
        return true; // No structural row edits requested
    }

    // 1. Load workbook sheet list strictly
    const QString wbPath = workDir + QStringLiteral("/xl/workbook.xml");
    if (!QFileInfo::exists(wbPath)) {
        return fail(QStringLiteral("Не найден xl/workbook.xml при планировании структурной правки Excel."));
    }
    QDomDocument wbDom;
    if (!readStrictDomFile(wbPath, wbDom, errOut)) {
        planOut.error = errOut ? *errOut : QStringLiteral("Ошибка чтения xl/workbook.xml.");
        return false;
    }

    QHash<QString, QString> ridToTarget;
    {
        const QString wbRelsPath = workDir + QStringLiteral("/xl/_rels/workbook.xml.rels");
        if (QFileInfo::exists(wbRelsPath)) {
            QDomDocument rDom;
            if (!readStrictDomFile(wbRelsPath, rDom, errOut)) {
                planOut.error = errOut ? *errOut : QStringLiteral("Ошибка чтения xl/_rels/workbook.xml.rels.");
                return false;
            }
            for (const QDomElement &rel : xlDirectChildrenByLocal(rDom.documentElement(), QStringLiteral("Relationship"))) {
                const QString id = xlAttrLocal(rel, QStringLiteral("Id"));
                const QString target = normalizeZipRelPath(QStringLiteral("xl"), xlAttrLocal(rel, QStringLiteral("Target")));
                if (!id.isEmpty() && !target.isEmpty()) ridToTarget.insert(id, target);
            }
        }
    }

    QList<QPair<QString, QString>> sheetParts;
    const QDomElement sheetsEl = xlFirstChildByLocal(wbDom.documentElement(), QStringLiteral("sheets"));
    int fallbackIdx = 1;
    for (const QDomElement &sEl : xlDirectChildrenByLocal(sheetsEl, QStringLiteral("sheet"))) {
        const QString name = xlAttrLocal(sEl, QStringLiteral("name"));
        const QString rid = xlAttrLocal(sEl, QStringLiteral("id"));
        QString part = ridToTarget.value(rid);
        if (part.isEmpty()) part = QStringLiteral("xl/worksheets/sheet%1.xml").arg(fallbackIdx);
        ++fallbackIdx;
        if (!name.isEmpty()) {
            sheetParts.append({name, part});
            planOut.sheetOrder.append(name);
            planOut.sheetPartByName.insert(name, part);
        }
    }
    if (sheetParts.isEmpty()) {
        return fail(QStringLiteral("В книге Excel не найдено ни одного листа."));
    }

    // Load initial maxRow per sheet for accurate insert_rows shift detection
    QHash<int, int> maxRowBySheetIdx;
    QHash<QString, QDomDocument> sheetDoms;
    for (int i = 0; i < sheetParts.size(); ++i) {
        const QString full = workDir + QLatin1Char('/') + sheetParts.at(i).second;
        if (!QFileInfo::exists(full)) continue;
        QDomDocument sDom;
        if (!readStrictDomFile(full, sDom, errOut)) {
            planOut.error = errOut ? *errOut : QStringLiteral("Ошибка чтения листа '%1'.").arg(sheetParts.at(i).first);
            return false;
        }
        int maxR = 0;
        const QDomElement sheetData = xlFirstChildByLocal(sDom.documentElement(), QStringLiteral("sheetData"));
        for (QDomElement rEl = sheetData.firstChildElement(); !rEl.isNull(); rEl = rEl.nextSiblingElement()) {
            if (xlLocalTag(rEl) != QLatin1String("row")) continue;
            maxR = qMax(maxR, xlAttrLocal(rEl, QStringLiteral("r")).toInt());
        }
        maxRowBySheetIdx.insert(i, maxR);
        sheetDoms.insert(sheetParts.at(i).first, sDom);
    }

    // 2. Build ordered op list matching AiExcelProEngine::applyAdvancedEditsToWorkDir
    for (const QJsonValue &dv : deleteRowsArr) {
        const QJsonObject dobj = dv.toObject();
        const int sIdx = resolveSheetIdxByJsonSpec(sheetParts,
                                                   dobj.contains(QStringLiteral("sheet")) ? dobj.value(QStringLiteral("sheet"))
                                                                                          : args.value(QStringLiteral("sheet")),
                                                   0);
        if (sIdx < 0) continue; // preserve existing warning/no-op behavior for unknown sheet name
        QSet<int> toDelete;
        if (dobj.contains(QStringLiteral("rows")) && dobj.value(QStringLiteral("rows")).isArray()) {
            for (const QJsonValue &rv : dobj.value(QStringLiteral("rows")).toArray()) {
                const int r = rv.toInt(0);
                if (r > 0) toDelete.insert(r);
            }
        } else {
            const int startRow = dobj.value(QStringLiteral("start_row")).toInt(dobj.value(QStringLiteral("row")).toInt(0));
            const int count = qBound(1, dobj.value(QStringLiteral("count")).toInt(1), 5000);
            if (startRow > 0) {
                for (int r = startRow; r < startRow + count; ++r) toDelete.insert(r);
            }
        }
        if (toDelete.isEmpty()) continue;
        QList<int> sortedDesc = toDelete.values();
        std::sort(sortedDesc.begin(), sortedDesc.end(), std::greater<int>());
        for (int delRow : sortedDesc) {
            AiExcelStructuralEditOp op;
            op.kind = AiExcelStructuralEditOp::Kind::DeleteRows;
            op.sheetName = sheetParts.at(sIdx).first;
            op.sheetIndex = sIdx;
            op.startRow1 = delRow;
            op.count = 1;
            planOut.ops.append(op);
            if (maxRowBySheetIdx.value(sIdx) >= delRow) {
                maxRowBySheetIdx[sIdx] = qMax(0, maxRowBySheetIdx.value(sIdx) - 1);
            }
        }
    }

    for (const QJsonValue &iv : insertRowsArr) {
        const QJsonObject iobj = iv.toObject();
        const int sIdx = resolveSheetIdxByJsonSpec(sheetParts,
                                                   iobj.contains(QStringLiteral("sheet")) ? iobj.value(QStringLiteral("sheet"))
                                                                                          : args.value(QStringLiteral("sheet")),
                                                   0);
        if (sIdx < 0) continue;
        QJsonArray rowsData = iobj.value(QStringLiteral("rows")).toArray();
        if (rowsData.isEmpty()) {
            for (const char *altKey : {"values", "row", "cells", "data"}) {
                const QJsonValue altVal = iobj.value(QLatin1String(altKey));
                if (altVal.isArray() && !altVal.toArray().isEmpty()) {
                    rowsData = altVal.toArray();
                    break;
                }
            }
        }
        if (rowsData.isEmpty()) continue;
        if (!rowsData.at(0).isArray()) rowsData = QJsonArray{QJsonValue(rowsData)};
        int beforeRowReq = iobj.value(QStringLiteral("before_row")).toInt(0);
        if (beforeRowReq <= 0) {
            for (const char *altRowKey : {"before_row_id", "before", "row_index", "at_row", "row_number"}) {
                const int v = iobj.value(QLatin1String(altRowKey)).toInt(0);
                if (v > 0) {
                    beforeRowReq = v;
                    break;
                }
            }
        }
        const int nInsert = rowsData.size();
        const int curMax = maxRowBySheetIdx.value(sIdx);
        if (beforeRowReq > 0 && beforeRowReq <= curMax) {
            AiExcelStructuralEditOp op;
            op.kind = AiExcelStructuralEditOp::Kind::InsertRows;
            op.sheetName = sheetParts.at(sIdx).first;
            op.sheetIndex = sIdx;
            op.startRow1 = beforeRowReq;
            op.count = nInsert;
            planOut.ops.append(op);
            maxRowBySheetIdx[sIdx] = curMax + nInsert;
        } else {
            maxRowBySheetIdx[sIdx] = qMax(curMax, (beforeRowReq > 0 ? beforeRowReq : curMax + 1) + nInsert - 1);
        }
    }

    if (planOut.ops.isEmpty()) {
        return true; // Only append-at-end inserts (no existing row indices move)
    }

    // Determine min threshold row per targeted sheet
    QHash<QString, int> minThresholdBySheet;
    for (const AiExcelStructuralEditOp &op : planOut.ops) {
        const auto it = minThresholdBySheet.constFind(op.sheetName);
        if (it == minThresholdBySheet.constEnd() || op.startRow1 < it.value()) {
            minThresholdBySheet.insert(op.sheetName, op.startRow1);
        }
    }

    // 3. Discover charts & check unsupported OOXML parts (PivotTables / Excel Tables)
    collectChartPartsFromWorkbook(workDir, sheetParts, planOut.chartPartPaths);

    // Check pivot caches referencing any targeted sheet
    const QString pivotCacheDir = workDir + QStringLiteral("/xl/pivotCache");
    if (QDir(pivotCacheDir).exists()) {
        QDirIterator it(pivotCacheDir, {QStringLiteral("*.xml")}, QDir::Files);
        while (it.hasNext()) {
            QDomDocument pcDom;
            if (!readStrictDomFile(it.next(), pcDom, nullptr)) {
                return fail(QStringLiteral("Структурная правка отклонена: не удалось разобрать сводную таблицу (pivotCache)."));
            }
            const QDomNodeList wsSources = pcDom.elementsByTagName(QStringLiteral("worksheetSource"));
            for (int i = 0; i < wsSources.count(); ++i) {
                const QString srcSheet = xlAttrLocal(wsSources.at(i).toElement(), QStringLiteral("sheet"));
                if (minThresholdBySheet.contains(srcSheet)) {
                    return fail(QStringLiteral("Структурная правка отклонена: лист '%1' используется сводной таблицей (PivotTable).").arg(srcSheet));
                }
            }
        }
    }

    // Check targeted sheets for unsupported metadata & formulas
    for (auto it = minThresholdBySheet.constBegin(); it != minThresholdBySheet.constEnd(); ++it) {
        const QString &shName = it.key();
        const int minRow = it.value();
        if (!sheetDoms.contains(shName)) continue;
        const QDomElement wsRoot = sheetDoms[shName].documentElement();

        const QDomElement hls = xlFirstChildByLocal(wsRoot, QStringLiteral("hyperlinks"));
        for (const QDomElement &hl : xlDirectChildrenByLocal(hls, QStringLiteral("hyperlink"))) {
            if (sqrefOverlapsMinRow(xlAttrLocal(hl, QStringLiteral("ref")), minRow)) {
                return fail(QStringLiteral("Структурная правка отклонена: лист '%1' содержит гиперссылки, затрагиваемые сдвигом строк.").arg(shName));
            }
        }

        const QDomElement rowBreaks = xlFirstChildByLocal(wsRoot, QStringLiteral("rowBreaks"));
        for (const QDomElement &brk : xlDirectChildrenByLocal(rowBreaks, QStringLiteral("brk"))) {
            if (xlAttrLocal(brk, QStringLiteral("id")).toInt() >= minRow) {
                return fail(QStringLiteral("Структурная правка отклонена: лист '%1' содержит разрывы страниц (rowBreaks), затрагиваемые сдвигом строк.").arg(shName));
            }
        }

        // Validate autoFilter ref transform across ops for this sheet
        const QDomElement afEl = xlFirstChildByLocal(wsRoot, QStringLiteral("autoFilter"));
        if (!afEl.isNull()) {
            QString curRef = xlAttrLocal(afEl, QStringLiteral("ref"));
            for (const AiExcelStructuralEditOp &op : planOut.ops) {
                if (op.sheetName != shName) continue;
                const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
                QString nextRef, afErr;
                if (!shiftSingleRangeStringForRowOp(curRef, op.startRow1, delta, true, nextRef, afErr)) {
                    return fail(QStringLiteral("Структурная правка отклонена: %1").arg(afErr));
                }
                curRef = nextRef;
            }
        }
    }

    // 3b. Dry-run conditional formatting / data validation on every sheet and every table part
    for (const auto &sp : sheetParts) {
        if (sheetDoms.contains(sp.first)) {
            QDomDocument sim = sheetDoms[sp.first].cloneNode(true).toDocument();
            for (const AiExcelStructuralEditOp &op : planOut.ops) {
                const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
                QString err;
                if (!shiftWorksheetMetadata(sim, sp.first, op.sheetName, planOut.sheetOrder, op.startRow1, delta, nullptr, &err)) {
                    return fail(QStringLiteral("Структурная правка отклонена: лист '%1', %2").arg(sp.first, err));
                }
            }
        }
        const QString relsPath = workDir + QLatin1Char('/') + relsFileForPart(sp.second);
        QDomDocument rDom;
        if (!QFileInfo::exists(relsPath) || !readStrictDomFile(relsPath, rDom, nullptr)) continue;
        for (const QDomElement &rel : xlDirectChildrenByLocal(rDom.documentElement(), QStringLiteral("Relationship"))) {
            if (!xlAttrLocal(rel, QStringLiteral("Type")).endsWith(QLatin1String("/table"))) continue;
            const QString part = normalizeZipRelPath(partDirOf(sp.second), xlAttrLocal(rel, QStringLiteral("Target")));
            QDomDocument tDom;
            if (!readStrictDomFile(workDir + QLatin1Char('/') + part, tDom, nullptr)) {
                return fail(QStringLiteral("Структурная правка отклонена: не удалось разобрать таблицу Excel '%1'.").arg(part));
            }
            for (const AiExcelStructuralEditOp &op : planOut.ops) {
                const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
                QString err;
                if (!shiftTablePart(tDom, sp.first, op.sheetName, planOut.sheetOrder, op.startRow1, delta, nullptr, &err)) {
                    return fail(QStringLiteral("Структурная правка отклонена: %1").arg(err));
                }
            }
            planOut.tableSheetByPart.insert(part, sp.first);
        }
    }

    // 4. Dry-run formula validation across ALL worksheets (including shared formula expansion checks)
    for (const auto &sp : sheetParts) {
        const QString &shName = sp.first;
        if (!sheetDoms.contains(shName)) continue;
        QDomDocument simDom = sheetDoms[shName].cloneNode(true).toDocument();
        const bool hasShared = worksheetHasSharedFormulas(simDom);
        if (hasShared) {
            QString expErr;
            if (!expandSharedFormulasInWorksheet(simDom, shName, nullptr, &expErr)) {
                if (minThresholdBySheet.contains(shName)) {
                    return fail(QStringLiteral("Структурная правка отклонена: %1").arg(expErr));
                }
                continue;
            }
        }

        const QDomElement sheetData = xlFirstChildByLocal(simDom.documentElement(), QStringLiteral("sheetData"));
        bool sheetAffectedByShift = minThresholdBySheet.contains(shName);
        for (QDomElement rEl = sheetData.firstChildElement(); !rEl.isNull(); rEl = rEl.nextSiblingElement()) {
            if (xlLocalTag(rEl) != QLatin1String("row")) continue;
            const int origRow = xlAttrLocal(rEl, QStringLiteral("r")).toInt();
            for (QDomElement cEl = rEl.firstChildElement(); !cEl.isNull(); cEl = cEl.nextSiblingElement()) {
                if (xlLocalTag(cEl) != QLatin1String("c")) continue;
                const QDomElement fEl = xlFirstChildByLocal(cEl, QStringLiteral("f"));
                if (fEl.isNull()) continue;
                const QString fType = xlAttrLocal(fEl, QStringLiteral("t")).trimmed().toLower();
                const QString origFormula = fEl.text();
                if ((fType == QLatin1String("array") || fType == QLatin1String("datatable")) &&
                    (minThresholdBySheet.contains(shName) || !origFormula.isEmpty())) {
                    // Check if array/dataTable formula belongs to shifted sheet or references one
                    bool hitsTarget = minThresholdBySheet.contains(shName);
                    for (auto mtIt = minThresholdBySheet.constBegin(); !hitsTarget && mtIt != minThresholdBySheet.constEnd(); ++mtIt) {
                        hitsTarget = formulaMayReferenceSheet(origFormula, mtIt.key(), shName);
                    }
                    if (hitsTarget) {
                        return fail(QStringLiteral("Структурная правка отклонена: лист '%1' (ячейка %2) содержит формулу типа '%3', не поддерживаемую при сдвиге строк.")
                                        .arg(shName, xlAttrLocal(cEl, QStringLiteral("r")), fType));
                    }
                }

                QString curF = origFormula;
                for (const AiExcelStructuralEditOp &op : planOut.ops) {
                    const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
                    bool ch = false;
                    QString unsup;
                    const QString nextF = rewriteFormulaForRowShift(curF, shName, op.sheetName,
                                                                    planOut.sheetOrder, op.startRow1,
                                                                    delta, origRow, false, ch, unsup);
                    if (!unsup.isEmpty()) {
                        return fail(QStringLiteral("Структурная правка отклонена: формула %1!%2 содержит неподдерживаемую зависимость (%3).")
                                        .arg(shName, xlAttrLocal(cEl, QStringLiteral("r")), unsup));
                    }
                    if (ch) {
                        curF = nextF;
                        sheetAffectedByShift = true;
                    }
                }
            }
        }
        if (hasShared && sheetAffectedByShift) {
            planOut.sheetsNeedingSharedExpand.insert(shName);
        }
    }

    // 5. Dry-run chart formula validation across ALL charts
    for (const QString &chartRel : planOut.chartPartPaths) {
        QDomDocument cDom;
        if (!readStrictDomFile(workDir + QLatin1Char('/') + chartRel, cDom, errOut)) {
            return fail(QStringLiteral("Структурная правка отклонена: не удалось разобрать XML диаграммы '%1'.").arg(chartRel));
        }
        QList<QDomElement> fNodes;
        collectChartFormulaElements(cDom.documentElement(), fNodes);
        for (const QDomElement &fEl : fNodes) {
            QString curF = fEl.text();
            if (curF.trimmed().isEmpty()) continue;
            for (const AiExcelStructuralEditOp &op : planOut.ops) {
                const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
                bool ch = false;
                QString unsup;
                const QString nextF = rewriteFormulaForRowShift(curF, QString(), op.sheetName,
                                                                planOut.sheetOrder, op.startRow1,
                                                                delta, 0, true, ch, unsup);
                if (!unsup.isEmpty()) {
                    return fail(QStringLiteral("Структурная правка отклонена: серия диаграммы '%1' содержит неподдерживаемую зависимость (%2).")
                                    .arg(chartRel, unsup));
                }
                if (ch && nextF.contains(QStringLiteral("#REF!"))) {
                    return fail(QStringLiteral("Структурная правка отклонена: удаление строк обнуляет серию диаграммы '%1' (%2 -> %3).")
                                    .arg(chartRel, curF, nextF));
                }
                if (ch) curF = nextF;
            }
        }
    }

    // 6. Dry-run definedNames validation in xl/workbook.xml
    const QDomElement defNamesEl = xlFirstChildByLocal(wbDom.documentElement(), QStringLiteral("definedNames"));
    for (const QDomElement &dnEl : xlDirectChildrenByLocal(defNamesEl, QStringLiteral("definedName"))) {
        const QString dnName = xlAttrLocal(dnEl, QStringLiteral("name"));
        const QString localIdxStr = xlAttrLocal(dnEl, QStringLiteral("localSheetId")).trimmed();
        QString scopedSheet;
        if (!localIdxStr.isEmpty()) {
            bool ok = false;
            const int lIdx = localIdxStr.toInt(&ok);
            if (ok && lIdx >= 0 && lIdx < sheetParts.size()) {
                scopedSheet = sheetParts.at(lIdx).first;
            }
        }
        QString curF = dnEl.text();
        if (curF.trimmed().isEmpty()) continue;
        for (const AiExcelStructuralEditOp &op : planOut.ops) {
            const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
            bool ch = false;
            QString unsup;
            const QString nextF = rewriteFormulaForRowShift(curF, scopedSheet, op.sheetName,
                                                            planOut.sheetOrder, op.startRow1,
                                                            delta, 0, false, ch, unsup);
            if (!unsup.isEmpty()) {
                return fail(QStringLiteral("Структурная правка отклонена: именованный диапазон '%1' содержит неподдерживаемую зависимость (%2).")
                                .arg(dnName, unsup));
            }
            if (ch && nextF.contains(QStringLiteral("#REF!")) &&
                (dnName.compare(QStringLiteral("_xlnm.Print_Area"), Qt::CaseInsensitive) == 0 ||
                 dnName.compare(QStringLiteral("_xlnm.Print_Titles"), Qt::CaseInsensitive) == 0)) {
                return fail(QStringLiteral("Структурная правка отклонена: удаление строк нарушает область печати '%1' (%2).")
                                .arg(dnName, curF));
            }
            if (ch) curF = nextF;
        }
    }

    return true;
}

bool AiExcelStructuralRefPlan::applyExternalDependents(const QString &workDir,
                                                       const AiExcelStructuralRefPlan &plan,
                                                       AiExcelStructuralRefStats &statsOut,
                                                       QString *errOut)
{
    if (plan.ops.isEmpty()) return true;

    QSet<QString> targetSheets;
    for (const AiExcelStructuralEditOp &op : plan.ops) targetSheets.insert(op.sheetName);

    // 1. Cross-sheet formulas on every NON-target worksheet
    for (const QString &shName : plan.sheetOrder) {
        if (targetSheets.contains(shName)) continue;
        const QString relPath = plan.sheetPartByName.value(shName);
        if (relPath.isEmpty()) continue;
        const QString fullPath = workDir + QLatin1Char('/') + relPath;
        if (!QFileInfo::exists(fullPath)) continue;

        QDomDocument wsDom;
        if (!readStrictDomFile(fullPath, wsDom, errOut)) return false;

        bool modified = false;
        if (plan.sheetsNeedingSharedExpand.contains(shName)) {
            int expCnt = 0;
            if (!expandSharedFormulasInWorksheet(wsDom, shName, &expCnt, errOut)) return false;
            statsOut.sharedFormulasExpanded += expCnt;
            if (expCnt > 0) modified = true;
        }

        const QDomElement sheetData = xlFirstChildByLocal(wsDom.documentElement(), QStringLiteral("sheetData"));
        for (QDomElement rEl = sheetData.firstChildElement(); !rEl.isNull(); rEl = rEl.nextSiblingElement()) {
            if (xlLocalTag(rEl) != QLatin1String("row")) continue;
            const int origRow = xlAttrLocal(rEl, QStringLiteral("r")).toInt();
            for (QDomElement cEl = rEl.firstChildElement(); !cEl.isNull(); cEl = cEl.nextSiblingElement()) {
                if (xlLocalTag(cEl) != QLatin1String("c")) continue;
                QDomElement fEl = xlFirstChildByLocal(cEl, QStringLiteral("f"));
                if (fEl.isNull()) continue;
                const QString origF = fEl.text();
                QString curF = origF;
                bool cellChanged = false;
                for (const AiExcelStructuralEditOp &op : plan.ops) {
                    const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
                    bool ch = false;
                    QString unsup;
                    const QString nextF = rewriteFormulaForRowShift(curF, shName, op.sheetName,
                                                                    plan.sheetOrder, op.startRow1,
                                                                    delta, origRow, false, ch, unsup);
                    if (!unsup.isEmpty()) {
                        if (errOut) *errOut = unsup;
                        return false;
                    }
                    if (ch) {
                        curF = nextF;
                        cellChanged = true;
                    }
                }
                if (cellChanged) {
                    while (fEl.hasChildNodes()) fEl.removeChild(fEl.firstChild());
                    fEl.appendChild(wsDom.createTextNode(curF));
                    // Drop stale cached <v> and cache-only type attribute on rewritten formula cell
                    const QDomElement vEl = xlFirstChildByLocal(cEl, QStringLiteral("v"));
                    if (!vEl.isNull()) cEl.removeChild(vEl);
                    const QString tAttr = xlAttrLocal(cEl, QStringLiteral("t"));
                    if (tAttr == QLatin1String("str") || tAttr == QLatin1String("b") ||
                        tAttr == QLatin1String("e") || tAttr == QLatin1String("d")) {
                        cEl.removeAttribute(QStringLiteral("t"));
                    }
                    ++statsOut.crossSheetFormulasRewritten;
                    modified = true;
                }
            }
        }

        for (const AiExcelStructuralEditOp &op : plan.ops) {
            const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
            bool ch = false;
            if (!shiftWorksheetMetadata(wsDom, shName, op.sheetName, plan.sheetOrder, op.startRow1, delta, &ch, errOut)) return false;
            modified = modified || ch;
        }

        if (modified) {
            if (!writeUtf8DomFile(fullPath, wsDom, errOut)) return false;
            appendUniqueStr(statsOut.touchedSheets, shName);
        }
    }

    // 1b. Structured tables
    for (auto it = plan.tableSheetByPart.constBegin(); it != plan.tableSheetByPart.constEnd(); ++it) {
        const QString fullPath = workDir + QLatin1Char('/') + it.key();
        QDomDocument tDom;
        if (!readStrictDomFile(fullPath, tDom, errOut)) return false;
        bool modified = false;
        for (const AiExcelStructuralEditOp &op : plan.ops) {
            const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
            bool ch = false;
            if (!shiftTablePart(tDom, it.value(), op.sheetName, plan.sheetOrder, op.startRow1, delta, &ch, errOut)) return false;
            modified = modified || ch;
        }
        if (modified) {
            if (!writeUtf8DomFile(fullPath, tDom, errOut)) return false;
            ++statsOut.tablesUpdated;
        }
    }

    // 2. Charts (xl/charts/*.xml): rewrite <c:f> and remove stale <c:numCache>/<c:strCache>/<c:multiLvlStrCache>
    for (const QString &chartRel : plan.chartPartPaths) {
        const QString fullPath = workDir + QLatin1Char('/') + chartRel;
        if (!QFileInfo::exists(fullPath)) continue;
        QDomDocument cDom;
        if (!readStrictDomFile(fullPath, cDom, errOut)) return false;
        QList<QDomElement> fNodes;
        collectChartFormulaElements(cDom.documentElement(), fNodes);
        bool modified = false;
        for (QDomElement &fEl : fNodes) {
            const QString origF = fEl.text();
            if (origF.trimmed().isEmpty()) continue;
            QString curF = origF;
            bool changed = false;
            for (const AiExcelStructuralEditOp &op : plan.ops) {
                const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
                bool ch = false;
                QString unsup;
                const QString nextF = rewriteFormulaForRowShift(curF, QString(), op.sheetName,
                                                                plan.sheetOrder, op.startRow1,
                                                                delta, 0, true, ch, unsup);
                if (!unsup.isEmpty()) {
                    if (errOut) *errOut = unsup;
                    return false;
                }
                if (ch) {
                    curF = nextF;
                    changed = true;
                }
            }
            if (changed) {
                while (fEl.hasChildNodes()) fEl.removeChild(fEl.firstChild());
                fEl.appendChild(cDom.createTextNode(curF));
                QDomElement parent = fEl.parentNode().toElement();
                if (!parent.isNull()) {
                    const bool hadCache = !xlFirstChildByLocal(parent, QStringLiteral("numCache")).isNull() ||
                                          !xlFirstChildByLocal(parent, QStringLiteral("strCache")).isNull() ||
                                          !xlFirstChildByLocal(parent, QStringLiteral("multiLvlStrCache")).isNull();
                    if (hadCache) {
                        removeChartFormulaCaches(parent);
                        ++statsOut.chartCachesInvalidated;
                    }
                }
                ++statsOut.chartFormulasRewritten;
                modified = true;
            }
        }
        if (modified) {
            if (!writeUtf8DomFile(fullPath, cDom, errOut)) return false;
            appendUniqueStr(statsOut.touchedCharts, chartRel);
        }
    }

    // 3. Workbook definedNames (xl/workbook.xml)
    const QString wbPath = workDir + QStringLiteral("/xl/workbook.xml");
    if (QFileInfo::exists(wbPath)) {
        QDomDocument wbDom;
        if (!readStrictDomFile(wbPath, wbDom, errOut)) return false;
        const QDomElement defNamesEl = xlFirstChildByLocal(wbDom.documentElement(), QStringLiteral("definedNames"));
        bool wbChanged = false;
        for (QDomElement dnEl : xlDirectChildrenByLocal(defNamesEl, QStringLiteral("definedName"))) {
            const QString localIdxStr = xlAttrLocal(dnEl, QStringLiteral("localSheetId")).trimmed();
            QString scopedSheet;
            if (!localIdxStr.isEmpty()) {
                bool ok = false;
                const int lIdx = localIdxStr.toInt(&ok);
                if (ok && lIdx >= 0 && lIdx < plan.sheetOrder.size()) {
                    scopedSheet = plan.sheetOrder.at(lIdx);
                }
            }
            const QString origF = dnEl.text();
            if (origF.trimmed().isEmpty()) continue;
            QString curF = origF;
            bool changed = false;
            for (const AiExcelStructuralEditOp &op : plan.ops) {
                const int delta = (op.kind == AiExcelStructuralEditOp::Kind::InsertRows) ? op.count : -op.count;
                bool ch = false;
                QString unsup;
                const QString nextF = rewriteFormulaForRowShift(curF, scopedSheet, op.sheetName,
                                                                plan.sheetOrder, op.startRow1,
                                                                delta, 0, false, ch, unsup);
                if (!unsup.isEmpty()) {
                    if (errOut) *errOut = unsup;
                    return false;
                }
                if (ch) {
                    curF = nextF;
                    changed = true;
                }
            }
            if (changed) {
                while (dnEl.hasChildNodes()) dnEl.removeChild(dnEl.firstChild());
                dnEl.appendChild(wbDom.createTextNode(curF));
                ++statsOut.definedNamesRewritten;
                wbChanged = true;
            }
        }
        if (wbChanged) {
            if (!writeUtf8DomFile(wbPath, wbDom, errOut)) return false;
            statsOut.workbookXmlModified = true;
        }
    }

    return true;
}
