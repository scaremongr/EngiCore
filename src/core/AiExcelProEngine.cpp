#include "AiExcelProEngine.h"
#include "documents/AiOoxmlPackage.h"
#include "AiCadOfficeEngine.h"
#include "AiOoxmlArchive.h"
#include "AiToolCancellation.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiExcelWorkbookModel.h"

#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QUuid>
#include <QtMath>
#include <algorithm>
#include <climits>

namespace {

struct ParsedCell {
    int row = 0; // 1-based
    int col = 0; // 1-based
    QString ref; // e.g. "B5"
    QString type; // "s", "inlineStr", "str", "b", "e", or "" (numeric)
    QString formula;
    bool hasCachedValue = false;
    QString rawValue;
    QString displayText;
    bool hasNumeric = false;
    double numericValue = 0.0;
    bool isError = false;
};

struct ParsedSheet {
    QString name;
    QString state; // "", "hidden", "veryHidden"
    QString relTarget;
    int sheetIndex = 0; // 0-based
    int maxRow = 0;
    int maxCol = 0;
    QStringList merges;
    QString orientation; // "portrait" | "landscape"
    QString paperSize;   // "A4" | "A3" | ...
    int fitToWidth = 0;
    int fitToHeight = 0;
    QString printArea;
    QString printTitles;
    QSet<int> hiddenRows;
    QHash<qint64, ParsedCell> cells; // key = (qint64(row) << 20) | col
};

qint64 cellKey(int row, int col)
{
    return (static_cast<qint64>(row) << 20) | static_cast<qint64>(col);
}

QString colToLetters(int col1)
{
    QString out;
    int c = col1;
    while (c > 0) {
        const int rem = (c - 1) % 26;
        out.prepend(QChar('A' + rem));
        c = (c - 1) / 26;
    }
    return out.isEmpty() ? QStringLiteral("A") : out;
}

int lettersToCol(const QString &letters)
{
    int col = 0;
    for (const QChar &ch : letters.toUpper()) {
        if (ch < QChar('A') || ch > QChar('Z')) break;
        col = col * 26 + (ch.unicode() - 'A' + 1);
    }
    return col;
}

bool parseCellRef(const QString &ref, int &rowOut, int &colOut)
{
    static const QRegularExpression re(QStringLiteral("^\\$?([A-Za-z]+)\\$?(\\d+)$"));
    const auto m = re.match(ref.trimmed());
    if (!m.hasMatch()) return false;
    colOut = lettersToCol(m.captured(1));
    rowOut = m.captured(2).toInt();
    return rowOut > 0 && colOut > 0;
}

QString paperSizeName(int code)
{
    switch (code) {
    case 8: return QStringLiteral("A3");
    case 9: return QStringLiteral("A4");
    case 11: return QStringLiteral("A5");
    case 1: return QStringLiteral("Letter");
    default: return code > 0 ? QStringLiteral("Code %1").arg(code) : QStringLiteral("A4");
    }
}

int paperSizeCode(const QString &name)
{
    const QString u = name.trimmed().toUpper();
    if (u == QLatin1String("A3")) return 8;
    if (u == QLatin1String("A5")) return 11;
    if (u == QLatin1String("LETTER")) return 1;
    return 9; // A4
}

QString sanitizeSheetName(QString name, const QSet<QString> &used)
{
    static const QRegularExpression badRe(QStringLiteral("[\\\\/:\\?\\*\\[\\]]"));
    name.replace(badRe, QStringLiteral("_"));
    name = name.trimmed();
    // Excel forbids leading/trailing apostrophes and the reserved sheet name "History"
    while (name.startsWith(QLatin1Char('\''))) name.remove(0, 1);
    while (name.endsWith(QLatin1Char('\''))) name.chop(1);
    name = name.trimmed();
    if (name.isEmpty() || name.compare(QStringLiteral("History"), Qt::CaseInsensitive) == 0) {
        name = QStringLiteral("Лист");
    }
    if (name.size() > 31) name = name.left(31);
    QString candidate = name;
    int suffix = 2;
    while (used.contains(candidate.toLower())) {
        const QString sfx = QStringLiteral("_%1").arg(suffix++);
        candidate = name.left(31 - sfx.size()) + sfx;
    }
    return candidate;
}

bool parseXlsxWorkbook(const QString &inputPath, QList<ParsedSheet> &sheetsOut, QString *errOut)
{
    QString workXlsx = inputPath;
    QTemporaryDir convTmp;
    const QFileInfo fi(inputPath);
    if (!fi.exists() || !fi.isFile()) {
        if (errOut) *errOut = QStringLiteral("Файл Excel не найден: %1").arg(inputPath);
        return false;
    }
    if (fi.suffix().compare(QStringLiteral("xls"), Qt::CaseInsensitive) == 0) {
        if (!convTmp.isValid()) {
            if (errOut) *errOut = QStringLiteral("Не удалось создать временный каталог.");
            return false;
        }
        const QString converted = convTmp.filePath(fi.completeBaseName() + QStringLiteral(".xlsx"));
        QString cErr;
        if (!AiCadOfficeEngine::convertOfficeToFile(inputPath, converted, true, 51, false, &cErr)) {
            if (errOut) *errOut = QStringLiteral("Не удалось конвертировать .xls в .xlsx: %1").arg(cErr);
            return false;
        }
        workXlsx = converted;
    }

    AiOoxmlArchive archive;
    QString zipErr;
    if (!archive.open(workXlsx, AiOoxmlArchive::effectiveDefaultLimits(), &zipErr)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть .xlsx: %1").arg(zipErr);
        return false;
    }

    // 1. The workbook part and what it refers to
    auto targetsOf = [&](const QString &part, QHash<QString, QString> &byId, QHash<QString, QString> &byType) -> bool {
        const QString dir = part.section(QLatin1Char('/'), 0, -2);
        const QString rels = (dir.isEmpty() ? QString() : dir + QLatin1Char('/')) + QStringLiteral("_rels/")
            + part.section(QLatin1Char('/'), -1) + QStringLiteral(".rels");
        if (!archive.hasPart(rels)) return true;
        QByteArray bytes;
        if (!archive.readPart(rels, bytes, &zipErr)) return false;
        QDomDocument dom;
        if (!dom.setContent(bytes)) return true;
        for (QDomElement el = dom.documentElement().firstChildElement(); !el.isNull(); el = el.nextSiblingElement()) {
            const QString resolved = AiOoxmlArchive::resolveRelativePartPath(dir, el.attribute(QStringLiteral("Target")));
            if (resolved.isEmpty()) continue;
            byId.insert(el.attribute(QStringLiteral("Id")), resolved);
            byType.insert(el.attribute(QStringLiteral("Type")).section(QLatin1Char('/'), -1), resolved);
        }
        return true;
    };
    QHash<QString, QString> ridToTarget, partByType, packageRids, packageTypes;
    if (!targetsOf(QString(), packageRids, packageTypes)) {
        if (errOut) *errOut = zipErr;
        return false;
    }
    QString wbPart = packageTypes.value(QStringLiteral("officeDocument"));
    if (!archive.hasPart(wbPart)) wbPart = QStringLiteral("xl/workbook.xml");
    if (!targetsOf(wbPart, ridToTarget, partByType)) {
        if (errOut) *errOut = zipErr;
        return false;
    }

    // 2. Shared strings (optional)
    QStringList sharedStrings;
    const QString ssPart = partByType.value(QStringLiteral("sharedStrings"), QStringLiteral("xl/sharedStrings.xml"));
    if (archive.hasPart(ssPart)) {
        QByteArray ssBytes;
        if (!archive.readPart(ssPart, ssBytes, &zipErr)) {
            if (errOut) *errOut = zipErr;
            return false;
        }
        QDomDocument dom;
        if (!AiExcelWorkbookModel::parseSpreadsheetXml(ssBytes, dom, &zipErr)) {
            if (errOut) *errOut = QStringLiteral("Не удалось прочитать тексты книги (%1): %2").arg(ssPart, zipErr);
            return false;
        }
        for (QDomElement si = dom.documentElement().firstChildElement(QStringLiteral("si")); !si.isNull(); si = si.nextSiblingElement(QStringLiteral("si"))) {
            sharedStrings.append(AiExcelWorkbookModel::richText(si));
        }
    }

    // 3. Load the workbook part (sheets + definedNames for Print_Area / Print_Titles)
    QByteArray wbBytes;
    if (!archive.readPart(wbPart, wbBytes, &zipErr)) {
        if (archive.hasPart(wbPart)) {
            if (errOut) *errOut = zipErr;
        } else {
            if (errOut) *errOut = QStringLiteral("В архиве отсутствует xl/workbook.xml — файл не является корректным .xlsx.");
        }
        return false;
    }
    QDomDocument wbDom;
    if (!AiExcelWorkbookModel::parseSpreadsheetXml(wbBytes, wbDom)) {
        if (errOut) *errOut = QStringLiteral("Ошибка разбора xl/workbook.xml.");
        return false;
    }
    const QString date1904Attr = wbDom.documentElement().firstChildElement(QStringLiteral("workbookPr")).attribute(QStringLiteral("date1904"));
    const bool date1904 = date1904Attr == QLatin1String("1") || date1904Attr == QLatin1String("true");

    const QDomNodeList sheetNodes = wbDom.elementsByTagName(QStringLiteral("sheet"));
    for (int i = 0; i < sheetNodes.size(); ++i) {
        const QDomElement el = sheetNodes.at(i).toElement();
        ParsedSheet ps;
        ps.sheetIndex = i;
        ps.name = el.attribute(QStringLiteral("name"));
        const QString state = el.attribute(QStringLiteral("state")).trimmed();
        if (state == QLatin1String("hidden") || state == QLatin1String("veryHidden")) ps.state = state;
        QString rid = el.attribute(QStringLiteral("r:id"));
        if (rid.isEmpty()) rid = el.attribute(QStringLiteral("id"));
        QString target = ridToTarget.value(rid);
        if (target.isEmpty()) target = QStringLiteral("xl/worksheets/sheet%1.xml").arg(i + 1);
        ps.relTarget = target;
        sheetsOut.append(ps);
    }

    const QDomNodeList defNames = wbDom.elementsByTagName(QStringLiteral("definedName"));
    for (int i = 0; i < defNames.size(); ++i) {
        const QDomElement el = defNames.at(i).toElement();
        const QString dName = el.attribute(QStringLiteral("name"));
        const int localId = el.attribute(QStringLiteral("localSheetId"), QStringLiteral("-1")).toInt();
        if (localId >= 0 && localId < sheetsOut.size()) {
            if (dName == QLatin1String("_xlnm.Print_Area")) {
                sheetsOut[localId].printArea = el.text().trimmed();
            } else if (dName == QLatin1String("_xlnm.Print_Titles")) {
                sheetsOut[localId].printTitles = el.text().trimmed();
            }
        }
    }

    // 4. Parse each worksheet XML
    static const QSet<QString> kExcelErrors = {
        QStringLiteral("#REF!"), QStringLiteral("#DIV/0!"), QStringLiteral("#VALUE!"),
        QStringLiteral("#NAME?"), QStringLiteral("#N/A"), QStringLiteral("#NUM!"), QStringLiteral("#NULL!")
    };

    for (ParsedSheet &ps : sheetsOut) {
        if (AiToolCancellation::isCancelled()) {
            if (errOut) *errOut = QStringLiteral("Чтение Excel остановлено пользователем.");
            return false;
        }
        if (!archive.hasPart(ps.relTarget)) continue;
        QByteArray wsBytes;
        if (!archive.readPart(ps.relTarget, wsBytes, &zipErr)) {
            if (errOut) *errOut = zipErr;
            return false;
        }
        QDomDocument sDom;
        if (!AiExcelWorkbookModel::parseSpreadsheetXml(wsBytes, sDom)) {
            if (errOut) *errOut = QStringLiteral("Ошибка разбора XML листа %1.").arg(ps.relTarget);
            return false;
        }

        // Page setup
        const QDomNodeList psNodes = sDom.elementsByTagName(QStringLiteral("pageSetup"));
        if (!psNodes.isEmpty()) {
            const QDomElement pse = psNodes.at(0).toElement();
            ps.orientation = pse.attribute(QStringLiteral("orientation"), QStringLiteral("portrait"));
            ps.paperSize = paperSizeName(pse.attribute(QStringLiteral("paperSize"), QStringLiteral("9")).toInt());
            ps.fitToWidth = pse.attribute(QStringLiteral("fitToWidth"), QStringLiteral("0")).toInt();
            ps.fitToHeight = pse.attribute(QStringLiteral("fitToHeight"), QStringLiteral("0")).toInt();
        }

        // Merged cells
        const QDomNodeList mergeNodes = sDom.elementsByTagName(QStringLiteral("mergeCell"));
        for (int m = 0; m < mergeNodes.size(); ++m) {
            const QString ref = mergeNodes.at(m).toElement().attribute(QStringLiteral("ref"));
            if (!ref.isEmpty()) ps.merges.append(ref);
        }

        // Rows and cells
        struct SharedMaster { QString formula; int row; int col; };
        QHash<QString, SharedMaster> sharedMasters;
        QList<QPair<qint64, QString>> sharedPending;
        const QDomNodeList rowNodes = sDom.elementsByTagName(QStringLiteral("row"));
        for (int rIdx = 0; rIdx < rowNodes.size(); ++rIdx) {
            const QDomElement rowEl = rowNodes.at(rIdx).toElement();
            const int rowNum = rowEl.attribute(QStringLiteral("r"), QString::number(rIdx + 1)).toInt();
            if (rowEl.attribute(QStringLiteral("hidden")) == QLatin1String("1") ||
                rowEl.attribute(QStringLiteral("hidden")).compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) {
                ps.hiddenRows.insert(rowNum);
            }
            if (rowNum > ps.maxRow) ps.maxRow = rowNum;

            int autoCol = 0;
            for (QDomElement cEl = rowEl.firstChildElement(QStringLiteral("c"));
                 !cEl.isNull();
                 cEl = cEl.nextSiblingElement(QStringLiteral("c"))) {
                ++autoCol;
                ParsedCell pc;
                pc.ref = cEl.attribute(QStringLiteral("r"));
                int rParsed = rowNum;
                int cParsed = autoCol;
                if (!pc.ref.isEmpty() && parseCellRef(pc.ref, rParsed, cParsed)) {
                    autoCol = cParsed;
                } else {
                    pc.ref = colToLetters(cParsed) + QString::number(rParsed);
                }
                pc.row = rParsed;
                pc.col = cParsed;
                if (pc.row > ps.maxRow) ps.maxRow = pc.row;
                if (pc.col > ps.maxCol) ps.maxCol = pc.col;

                pc.type = cEl.attribute(QStringLiteral("t"));
                const QDomElement fEl = cEl.firstChildElement(QStringLiteral("f"));
                if (!fEl.isNull()) {
                    pc.formula = fEl.text().trimmed();
                    // Cells of a shared formula carry only its index: give each its own formula.
                    if (fEl.attribute(QStringLiteral("t")) == QLatin1String("shared")) {
                        const QString si = fEl.attribute(QStringLiteral("si"));
                        if (!pc.formula.isEmpty()) {
                            sharedMasters.insert(si, {pc.formula, pc.row, pc.col});
                        } else if (sharedMasters.contains(si)) {
                            const SharedMaster m = sharedMasters.value(si);
                            pc.formula = AiExcelWorkbookModel::shiftFormula(m.formula, pc.row - m.row, pc.col - m.col);
                        } else {
                            pc.formula = QStringLiteral("SHARED_FORMULA_%1").arg(si);
                            sharedPending.append({cellKey(pc.row, pc.col), si});
                        }
                    }
                }
                const QDomElement vEl = cEl.firstChildElement(QStringLiteral("v"));
                if (!vEl.isNull()) {
                    pc.hasCachedValue = true;
                    pc.rawValue = vEl.text();
                }

                if (pc.type == QLatin1String("s")) {
                    bool okIdx = false;
                    const int sIdx = pc.rawValue.toInt(&okIdx);
                    pc.displayText = (okIdx && sIdx >= 0 && sIdx < sharedStrings.size())
                        ? sharedStrings.at(sIdx)
                        : pc.rawValue;
                } else if (pc.type == QLatin1String("inlineStr")) {
                    const QDomElement isEl = cEl.firstChildElement(QStringLiteral("is"));
                    pc.displayText = AiExcelWorkbookModel::richText(isEl);
                } else if (pc.type == QLatin1String("b")) {
                    pc.displayText = (pc.rawValue == QLatin1String("1")) ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
                } else if (pc.type == QLatin1String("e")) {
                    pc.displayText = pc.rawValue;
                    pc.isError = true;
                } else if (pc.type == QLatin1String("d")) {
                    pc.displayText = pc.rawValue;
                    pc.hasNumeric = AiExcelWorkbookModel::isoDateToSerial(pc.rawValue, date1904, pc.numericValue);
                } else if (pc.type == QLatin1String("str")) {
                    pc.displayText = pc.rawValue; // text, even when it reads like a number
                } else {
                    pc.displayText = pc.rawValue;
                    bool okNum = false;
                    const double num = pc.rawValue.trimmed().toDouble(&okNum);
                    if (okNum && !pc.rawValue.trimmed().isEmpty()) {
                        pc.hasNumeric = true;
                        pc.numericValue = num;
                    }
                }

                if (kExcelErrors.contains(pc.displayText.trimmed().toUpper())) {
                    pc.isError = true;
                }
                if (!pc.displayText.isEmpty() || !pc.formula.isEmpty() || pc.isError) {
                    ps.cells.insert(cellKey(pc.row, pc.col), pc);
                }
            }
        }
        for (const auto &child : sharedPending) {
            if (!sharedMasters.contains(child.second)) continue;
            const SharedMaster m = sharedMasters.value(child.second);
            ParsedCell &pc = ps.cells[child.first];
            pc.formula = AiExcelWorkbookModel::shiftFormula(m.formula, pc.row - m.row, pc.col - m.col);
        }
    }
    return true;
}

QString normalizeFormulaPattern(QString f)
{
    f = f.trimmed().toUpper();
    if (f.startsWith('=')) f.remove(0, 1);
    static const QRegularExpression cellNumRe(QStringLiteral("([A-Z]+)\\$?\\d+"));
    f.replace(cellNumRe, QStringLiteral("\\1#"));
    return f;
}

bool isTotalsRowLabel(const QString &rowTextLow)
{
    static const QStringList kKeywords = {
        QStringLiteral("итого"), QStringLiteral("всего"), QStringLiteral("total"),
        QStringLiteral("в том числе ндс"), QStringLiteral("в т.ч. ндс"),
        QStringLiteral("к оплате"), QStringLiteral("общая стоимость"),
        QStringLiteral("сумма с ндс"), QStringLiteral("сумма без ндс")
    };
    for (const QString &kw : kKeywords) {
        if (rowTextLow.contains(kw)) return true;
    }
    return false;
}

struct MergeBox {
    int r1 = 0;
    int c1 = 0;
    int r2 = 0;
    int c2 = 0;
    QString ref;
};

bool parseMergeRange(const QString &rangeRef, MergeBox &boxOut)
{
    const QString trimmed = rangeRef.trimmed();
    const int colon = trimmed.indexOf(QLatin1Char(':'));
    if (colon < 0) {
        int r = 0, c = 0;
        if (!parseCellRef(trimmed, r, c)) return false;
        boxOut = MergeBox{r, c, r, c, trimmed};
        return true;
    }
    int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
    if (!parseCellRef(trimmed.left(colon), r1, c1) ||
        !parseCellRef(trimmed.mid(colon + 1), r2, c2)) {
        return false;
    }
    boxOut = MergeBox{qMin(r1, r2), qMin(c1, c2), qMax(r1, r2), qMax(c1, c2), trimmed};
    return true;
}

QList<MergeBox> buildMergeBoxes(const QStringList &merges)
{
    QList<MergeBox> out;
    out.reserve(merges.size());
    for (const QString &m : merges) {
        MergeBox b;
        if (parseMergeRange(m, b)) {
            out.append(b);
        }
    }
    return out;
}

const MergeBox *findMergeAt(const QList<MergeBox> &boxes, int row, int col)
{
    for (const MergeBox &b : boxes) {
        if (row >= b.r1 && row <= b.r2 && col >= b.c1 && col <= b.c2) {
            return &b;
        }
    }
    return nullptr;
}

QString resolvedCellText(const ParsedSheet &ps, const QList<MergeBox> &boxes, int row, int col)
{
    auto it = ps.cells.constFind(cellKey(row, col));
    if (it != ps.cells.constEnd()) {
        const QString t = it.value().displayText.trimmed();
        if (!t.isEmpty()) return t;
        if (!it.value().formula.isEmpty()) return QStringLiteral("=") + it.value().formula;
    }
    if (const MergeBox *mb = findMergeAt(boxes, row, col)) {
        auto mit = ps.cells.constFind(cellKey(mb->r1, mb->c1));
        if (mit != ps.cells.constEnd()) {
            const QString mt = mit.value().displayText.trimmed();
            if (!mt.isEmpty()) return mt;
            if (!mit.value().formula.isEmpty()) return QStringLiteral("=") + mit.value().formula;
        }
    }
    return QString();
}

bool isColumnIndexBannerRow(const ParsedSheet &ps, int row, int maxCol)
{
    int digitsCount = 0;
    int nonEmpty = 0;
    for (int c = 1; c <= maxCol; ++c) {
        auto it = ps.cells.constFind(cellKey(row, c));
        if (it == ps.cells.constEnd()) continue;
        const QString t = it.value().displayText.trimmed();
        if (t.isEmpty()) continue;
        ++nonEmpty;
        bool okInt = false;
        const int v = t.toInt(&okInt);
        if (okInt && v >= 1 && v <= 20) ++digitsCount;
    }
    return nonEmpty >= 3 && digitsCount == nonEmpty;
}

} // namespace

QJsonObject AiExcelProEngine::makeOk(const QJsonValue &result)
{
    return QJsonObject{{"ok", true}, {"result", result}};
}

QString AiExcelProEngine::sanitizeLiteralCellText(const QString &text)
{
    if (text.isEmpty()) return text;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return text;
    const QChar firstTrim = trimmed.at(0);
    const QChar firstRaw = text.at(0);
    if (firstTrim == QLatin1Char('=') || firstTrim == QLatin1Char('+') ||
        firstTrim == QLatin1Char('-') || firstTrim == QLatin1Char('@') ||
        firstRaw == QLatin1Char('\t') || firstRaw == QLatin1Char('\r')) {
        if (text.startsWith(QLatin1Char('\''))) return text;
        return QStringLiteral("'") + text;
    }
    return text;
}

QJsonObject AiExcelProEngine::makeError(const QString &message)
{
    return QJsonObject{{"ok", false}, {"error", message}};
}

QJsonObject AiExcelProEngine::inspectExcelStructure(const QJsonObject &args)
{
    const QString filePath = args.value("file_path").toString().trimmed();
    if (filePath.isEmpty()) {
        return makeError(QStringLiteral("Не указан file_path или plot_id документа Excel."));
    }
    const int previewRows = qBound(1, args.value("preview_rows").toInt(15), 80);
    const int maxFormulaSamples = qBound(5, args.value("max_formulas").toInt(60), 300);

    QList<ParsedSheet> sheets;
    QString err;
    if (!parseXlsxWorkbook(filePath, sheets, &err)) {
        return makeError(err);
    }

    QJsonArray sheetsArr;
    int totalFormulas = 0;
    int totalErrors = 0;
    int hiddenSheetCount = 0;

    for (const ParsedSheet &ps : sheets) {
        if (!ps.state.isEmpty()) ++hiddenSheetCount;

        int formulaCount = 0;
        QJsonArray formulaSamples;
        QJsonArray errorCells;

        for (auto it = ps.cells.constBegin(); it != ps.cells.constEnd(); ++it) {
            const ParsedCell &pc = it.value();
            if (!pc.formula.isEmpty()) {
                ++formulaCount;
                if (formulaSamples.size() < maxFormulaSamples) {
                    formulaSamples.append(QJsonObject{
                        {"cell", pc.ref},
                        {"formula", QStringLiteral("=") + pc.formula},
                        {"cached_value", pc.displayText}
                    });
                }
            }
            if (pc.isError) {
                ++totalErrors;
                errorCells.append(QJsonObject{
                    {"cell", pc.ref},
                    {"error", pc.displayText},
                    {"formula", pc.formula.isEmpty() ? QString() : (QStringLiteral("=") + pc.formula)}
                });
            }
        }
        totalFormulas += formulaCount;

        // Build clean preview rows
        QJsonArray previewArr;
        const int rLimit = qMin(ps.maxRow, previewRows);
        const int cLimit = qMin(ps.maxCol, 20);
        for (int r = 1; r <= rLimit; ++r) {
            QJsonArray rowVals;
            bool nonEmpty = false;
            for (int c = 1; c <= cLimit; ++c) {
                const auto it = ps.cells.constFind(cellKey(r, c));
                QString txt;
                if (it != ps.cells.constEnd()) {
                    txt = it.value().displayText;
                    if (txt.isEmpty() && !it.value().formula.isEmpty()) {
                        txt = QStringLiteral("=") + it.value().formula;
                    }
                    if (txt.size() > 120) txt = txt.left(117) + QStringLiteral("...");
                    if (!txt.isEmpty()) nonEmpty = true;
                }
                rowVals.append(txt);
            }
            if (nonEmpty) {
                previewArr.append(QJsonObject{{"row", r}, {"cells", rowVals}});
            }
        }

        QJsonArray mergesArr;
        for (const QString &m : ps.merges) mergesArr.append(m);

        sheetsArr.append(QJsonObject{
            {"index", ps.sheetIndex},
            {"name", ps.name},
            {"hidden", !ps.state.isEmpty()},
            {"state", ps.state.isEmpty() ? QStringLiteral("visible") : ps.state},
            {"rows", ps.maxRow},
            {"cols", ps.maxCol},
            {"non_empty_cells", ps.cells.size()},
            {"hidden_rows_count", ps.hiddenRows.size()},
            {"formula_count", formulaCount},
            {"error_cells", errorCells},
            {"merges", mergesArr},
            {"print_setup", QJsonObject{
                {"orientation", ps.orientation.isEmpty() ? QStringLiteral("portrait") : ps.orientation},
                {"paper_size", ps.paperSize.isEmpty() ? QStringLiteral("A4") : ps.paperSize},
                {"fit_to_width", ps.fitToWidth},
                {"fit_to_height", ps.fitToHeight},
                {"print_area", ps.printArea},
                {"print_titles", ps.printTitles}
            }},
            {"formula_samples", formulaSamples},
            {"preview_rows", previewArr}
        });
    }

    return makeOk(QJsonObject{
        {"file_path", filePath},
        {"file_name", QFileInfo(filePath).fileName()},
        {"sheet_count", sheets.size()},
        {"hidden_sheet_count", hiddenSheetCount},
        {"total_formulas", totalFormulas},
        {"total_error_cells", totalErrors},
        {"sheets", sheetsArr}
    });
}

bool AiExcelProEngine::readWorkbookForCompare(const QString &filePath,
                                              QList<AiExcelSheetSnapshot> &sheetsOut,
                                              QString *errOut)
{
    sheetsOut.clear();
    if (AiToolCancellation::isCancelled()) {
        if (errOut) *errOut = QStringLiteral("Чтение Excel остановлено пользователем.");
        return false;
    }
    QList<ParsedSheet> parsed;
    if (!parseXlsxWorkbook(filePath, parsed, errOut)) {
        return false;
    }
    sheetsOut.reserve(parsed.size());
    for (const ParsedSheet &ps : parsed) {
        if (AiToolCancellation::isCancelled()) {
            sheetsOut.clear();
            if (errOut) *errOut = QStringLiteral("Чтение Excel остановлено пользователем.");
            return false;
        }
        AiExcelSheetSnapshot snap;
        snap.name = ps.name;
        snap.hidden = !ps.state.isEmpty();
        snap.maxRow = ps.maxRow;
        snap.maxCol = ps.maxCol;
        snap.merges = ps.merges;
        snap.hiddenRows = ps.hiddenRows;
        const QList<MergeBox> mergeBoxes = buildMergeBoxes(ps.merges);
        for (auto it = ps.cells.cbegin(); it != ps.cells.cend(); ++it) {
            const ParsedCell &pc = it.value();
            AiExcelCellSnapshot cs;
            cs.row = pc.row;
            cs.col = pc.col;
            cs.ref = pc.ref;
            cs.type = pc.type;
            cs.formula = pc.formula;
            cs.hasCachedValue = pc.hasCachedValue;
            cs.cachedValue = pc.displayText;
            cs.hasNumeric = pc.hasNumeric;
            cs.numericValue = pc.numericValue;
            cs.isError = pc.isError;
            cs.isHiddenRow = ps.hiddenRows.contains(pc.row);
            if (const MergeBox *mb = findMergeAt(mergeBoxes, pc.row, pc.col)) {
                cs.mergedRange = mb->ref;
            }
            snap.cells.insert(it.key(), cs);
        }
        sheetsOut.append(snap);
    }
    return true;
}

QString AiExcelProEngine::classifySpecHeader(const QString &headerLower)
{
    const QString &hLow = headerLower;
    if (hLow.isEmpty()) return {};
    if (hLow.contains(QStringLiteral("тип, марка")) ||
        hLow.contains(QStringLiteral("обозначение документа"))) {
        return QStringLiteral("mark");
    }
    if (hLow.contains(QStringLiteral("наименован")) ||
        hLow.contains(QStringLiteral("оборудован")) ||
        hLow == QLatin1String("item") ||
        hLow.contains(QStringLiteral("description")) ||
        hLow == QLatin1String("name")) {
        return QStringLiteral("name");
    }
    if (hLow.contains(QStringLiteral("марка")) || hLow == QStringLiteral("тип")) {
        return QStringLiteral("mark");
    }
    if (hLow.contains(QStringLiteral("кол-во")) ||
        hLow.contains(QStringLiteral("количеств")) ||
        hLow == QStringLiteral("кол") ||
        hLow.startsWith(QStringLiteral("кол.")) ||
        hLow == QLatin1String("qty") ||
        hLow.contains(QStringLiteral("quantity"))) {
        return QStringLiteral("qty");
    }
    if (hLow.contains(QStringLiteral("ед. изм")) ||
        hLow.contains(QStringLiteral("единиц")) ||
        hLow == QStringLiteral("ед") ||
        hLow == QStringLiteral("ед.") ||
        hLow == QLatin1String("unit")) {
        return QStringLiteral("unit");
    }
    if (hLow.contains(QStringLiteral("код продук")) ||
        hLow == QStringLiteral("код") ||
        hLow.contains(QStringLiteral("артикул")) ||
        hLow == QLatin1String("code")) {
        return QStringLiteral("code");
    }
    if (hLow.startsWith(QStringLiteral("поз")) || hLow == QStringLiteral("№") ||
        hLow == QLatin1String("pos")) {
        return QStringLiteral("pos");
    }
    return {};
}

bool AiExcelProEngine::extractSpecificationItems(const QString &filePath,
                                                 const QJsonObject &options,
                                                 AiExcelSpecExtractResult &out,
                                                 QString *errOut)
{
    out = AiExcelSpecExtractResult{};
    out.filePath = filePath;
    if (AiToolCancellation::isCancelled()) {
        if (errOut) *errOut = QStringLiteral("Чтение спецификации Excel остановлено пользователем.");
        return false;
    }

    QList<ParsedSheet> parsed;
    if (!parseXlsxWorkbook(filePath, parsed, errOut)) {
        return false;
    }

    const bool includeHidden = options.value(QStringLiteral("include_hidden")).toBool(false);
    QStringList allTextChunks;

    for (const ParsedSheet &ps : parsed) {
        if (AiToolCancellation::isCancelled()) {
            out = AiExcelSpecExtractResult{};
            if (errOut) *errOut = QStringLiteral("Чтение спецификации Excel остановлено пользователем.");
            return false;
        }

        const bool sheetHidden = !ps.state.isEmpty();
        AiExcelSpecSheetSummary shSum;
        shSum.name = ps.name;
        shSum.hidden = sheetHidden;
        shSum.totalRows = ps.maxRow;
        shSum.totalCols = ps.maxCol;

        if (sheetHidden && !includeHidden) {
            shSum.skippedHiddenRows = ps.maxRow;
            out.totalHiddenRowsSkipped += ps.maxRow;
            out.sheets.append(shSum);
            continue;
        }

        const QList<MergeBox> mergeBoxes = buildMergeBoxes(ps.merges);
        const int scanHeaderLimit = qMin(ps.maxRow, 40);
        const int colLimit = qMax(ps.maxCol, 1);

        int nameCol = -1;
        int markCol = -1;
        int codeCol = -1;
        int unitCol = -1;
        int qtyCol = -1;
        int posCol = -1;
        int itemCol = -1; // Name column taken from a bare "Item" header

        // Locate header band (single row or multi-row merged GOST 21.110 header)
        for (int r = 1; r <= scanHeaderLimit; ++r) {
            if (!includeHidden && ps.hiddenRows.contains(r)) continue;
            QSet<QString> rolesHit;
            for (int c = 1; c <= colLimit; ++c) {
                const QString role = classifySpecHeader(resolvedCellText(ps, mergeBoxes, r, c).toLower());
                if (!role.isEmpty()) rolesHit.insert(role);
            }
            if (rolesHit.size() >= 2 && (rolesHit.contains(QStringLiteral("name")) || rolesHit.contains(QStringLiteral("mark")) || rolesHit.contains(QStringLiteral("qty")))) {
                shSum.headerRowStart = r;
                shSum.headerRowEnd = r;

                // Extend vertically across merged header spans or immediate sub-header keywords
                bool extended = false;
                for (const MergeBox &mb : mergeBoxes) {
                    if (mb.r1 <= r && mb.r2 > shSum.headerRowEnd && mb.r2 <= r + 3) {
                        shSum.headerRowEnd = mb.r2;
                        extended = true;
                    }
                }
                if (!extended && r + 1 <= ps.maxRow) {
                    int subHits = 0;
                    for (int c = 1; c <= colLimit; ++c) {
                        if (!classifySpecHeader(resolvedCellText(ps, mergeBoxes, r + 1, c).toLower()).isEmpty()) {
                            ++subHits;
                        }
                    }
                    if (subHits >= 2) shSum.headerRowEnd = r + 1;
                }
                if (shSum.headerRowEnd + 1 <= ps.maxRow && isColumnIndexBannerRow(ps, shSum.headerRowEnd + 1, colLimit)) {
                    shSum.headerRowEnd += 1;
                }

                // Resolve combined column headers over headerRowStart..headerRowEnd
                for (int c = 1; c <= colLimit; ++c) {
                    QStringList parts;
                    for (int hr = shSum.headerRowStart; hr <= shSum.headerRowEnd; ++hr) {
                        if (isColumnIndexBannerRow(ps, hr, colLimit)) continue;
                        const QString cellTxt = resolvedCellText(ps, mergeBoxes, hr, c);
                        if (!cellTxt.isEmpty() && !parts.contains(cellTxt)) {
                            parts << cellTxt;
                        }
                    }
                    const QString joinedLow = parts.join(QStringLiteral(" ")).toLower();
                    const QString role = classifySpecHeader(joinedLow);
                    // "Item | Description | Qty": Item is the position number when a description follows.
                    if (role == QLatin1String("name") && itemCol == nameCol) {
                        if (nameCol >= 0 && posCol < 0) posCol = nameCol;
                        nameCol = c;
                        itemCol = joinedLow == QLatin1String("item") ? c : -2;
                    }
                    else if (role == QLatin1String("mark") && markCol < 0) markCol = c;
                    else if (role == QLatin1String("qty") && qtyCol < 0) qtyCol = c;
                    else if (role == QLatin1String("unit") && unitCol < 0) unitCol = c;
                    else if (role == QLatin1String("code") && codeCol < 0) codeCol = c;
                    else if (role == QLatin1String("pos") && posCol < 0) posCol = c;
                }
                if (nameCol < 0 && markCol >= 0) {
                    nameCol = markCol;
                    markCol = -1;
                }
                break;
            }
        }

        shSum.templateKind = (posCol >= 0 && (markCol >= 0 || codeCol >= 0))
            ? QStringLiteral("gost_21_110")
            : QStringLiteral("simple_spec");

        // Capture visible text across header / pre-header rows too (for project code checks)
        const int dataStart = (shSum.headerRowEnd > 0) ? (shSum.headerRowEnd + 1) : 1;
        for (int r = 1; r < dataStart; ++r) {
            if (!includeHidden && ps.hiddenRows.contains(r)) continue;
            QStringList rTxts;
            for (int c = 1; c <= colLimit; ++c) {
                const QString t = ps.cells.value(cellKey(r, c)).displayText.trimmed();
                if (!t.isEmpty()) rTxts << t;
            }
            if (!rTxts.isEmpty()) allTextChunks << rTxts.join(QStringLiteral(" "));
        }

        for (int r = dataStart; r <= ps.maxRow; ++r) {
            if ((r % 128) == 0 && AiToolCancellation::isCancelled()) {
                out = AiExcelSpecExtractResult{};
                if (errOut) *errOut = QStringLiteral("Чтение спецификации Excel остановлено пользователем.");
                return false;
            }
            ++out.totalRowsScanned;

            const bool rowHidden = ps.hiddenRows.contains(r);
            if (rowHidden && !includeHidden) {
                ++shSum.skippedHiddenRows;
                ++out.totalHiddenRowsSkipped;
                continue;
            }

            QStringList visibleRowTxts;
            for (int c = 1; c <= colLimit; ++c) {
                auto it = ps.cells.constFind(cellKey(r, c));
                if (it != ps.cells.constEnd()) {
                    const QString t = it.value().displayText.trimmed();
                    if (!t.isEmpty()) visibleRowTxts << t;
                }
            }
            if (!visibleRowTxts.isEmpty()) {
                allTextChunks << visibleRowTxts.join(QStringLiteral(" "));
            }
            if (visibleRowTxts.isEmpty()) continue;

            if (nameCol < 0 || qtyCol < 0) continue;

            // Check totals row exclusion
            const QString rowLow = visibleRowTxts.join(QStringLiteral(" ")).toLower();
            if (isTotalsRowLabel(rowLow)) {
                ++shSum.skippedTotalsRows;
                ++out.totalTotalsRowsSkipped;
                continue;
            }

            // Skip pure GOST column-index banner if repeated on continuation page
            if (isColumnIndexBannerRow(ps, r, colLimit)) continue;

            // Check full-width merged section banner (spanning >=3 columns across nameCol with no qty value)
            if (const MergeBox *nameMerge = findMergeAt(mergeBoxes, r, nameCol)) {
                const bool hasQtyCell = ps.cells.contains(cellKey(r, qtyCol));
                if ((nameMerge->c2 - nameMerge->c1 + 1) >= 3 && !hasQtyCell) {
                    ++shSum.skippedSectionRows;
                    continue;
                }
            }

            const ParsedCell nameCell = ps.cells.value(cellKey(r, nameCol));
            const ParsedCell markCell = (markCol > 0) ? ps.cells.value(cellKey(r, markCol)) : ParsedCell{};
            const ParsedCell codeCell = (codeCol > 0) ? ps.cells.value(cellKey(r, codeCol)) : ParsedCell{};
            const ParsedCell unitCell = (unitCol > 0) ? ps.cells.value(cellKey(r, unitCol)) : ParsedCell{};
            const ParsedCell qtyCell = ps.cells.value(cellKey(r, qtyCol));

            QString itemName = nameCell.displayText.trimmed();
            const QString itemMark = markCell.displayText.trimmed();
            if (itemName.isEmpty()) itemName = itemMark;

            const bool qtyHasAnyContent = !qtyCell.formula.isEmpty() || !qtyCell.displayText.trimmed().isEmpty() || qtyCell.isError;
            if (itemName.isEmpty() && !qtyHasAnyContent) continue;

            const QString itemUnit = unitCell.displayText.trimmed();
            const QString itemCode = codeCell.displayText.trimmed();
            const QString nameRef = nameCell.ref.isEmpty() ? (colToLetters(nameCol) + QString::number(r)) : nameCell.ref;
            const QString qtyRef = qtyCell.ref.isEmpty() ? (colToLetters(qtyCol) + QString::number(r)) : qtyCell.ref;
            const QString unitRef = (unitCol > 0) ? (unitCell.ref.isEmpty() ? (colToLetters(unitCol) + QString::number(r)) : unitCell.ref) : QString();
            const QString qtyAddress = QStringLiteral("%1!%2").arg(ps.name, qtyRef);

            AiExcelSpecItem item;
            item.sheet = ps.name;
            item.sheetHidden = sheetHidden;
            item.row = r;
            item.name = itemName;
            item.mark = itemMark;
            item.code = itemCode;
            item.unit = itemUnit;
            item.nameRef = nameRef;
            item.qtyRef = qtyRef;
            item.unitRef = unitRef;
            item.qtyAddress = qtyAddress;
            item.qtyHasCachedValue = qtyCell.hasCachedValue;
            item.qtyCachedValue = qtyCell.displayText;
            item.isHiddenRow = rowHidden;
            item.templateKind = shSum.templateKind;

            if (qtyCell.isError) {
                item.qtyValueType = QStringLiteral("error");
                item.qtyFormula = qtyCell.formula.isEmpty() ? QString() : (qtyCell.formula.startsWith(QLatin1Char('=')) ? qtyCell.formula : (QStringLiteral("=") + qtyCell.formula));
                item.hasReliableQty = false;
                item.uncertaintyReason = QStringLiteral("Ошибка Excel (%1) в ячейке %2.")
                                             .arg(qtyCell.displayText, qtyAddress);
            } else if (!qtyCell.formula.isEmpty()) {
                item.qtyFormula = qtyCell.formula.startsWith(QLatin1Char('='))
                    ? qtyCell.formula
                    : (QStringLiteral("=") + qtyCell.formula);
                if (qtyCell.hasCachedValue && qtyCell.hasNumeric) {
                    item.qtyValueType = QStringLiteral("formula_cached");
                    item.hasReliableQty = true;
                    item.qty = qtyCell.numericValue;
                } else if (qtyCell.hasCachedValue && !qtyCell.displayText.trimmed().isEmpty()) {
                    bool okD = false;
                    const double parsedVal = qtyCell.displayText.trimmed().remove(QLatin1Char(' ')).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&okD);
                    if (okD) {
                        item.qtyValueType = QStringLiteral("formula_cached");
                        item.hasReliableQty = true;
                        item.qty = parsedVal;
                    } else {
                        item.qtyValueType = QStringLiteral("formula_uncertain");
                        item.hasReliableQty = false;
                        item.uncertaintyReason = QStringLiteral("Формула %1 в %2 не содержит числового кэша (неизвестные формулы не исполняются).")
                                                     .arg(item.qtyFormula, qtyAddress);
                    }
                } else {
                    item.qtyValueType = QStringLiteral("formula_uncertain");
                    item.hasReliableQty = false;
                    item.uncertaintyReason = QStringLiteral("Формула %1 в %2 не имеет кэшированного значения <v> (пересчёт не выполнялся).")
                                                 .arg(item.qtyFormula, qtyAddress);
                }
            } else if (qtyCell.hasNumeric) {
                item.qtyValueType = QStringLiteral("number");
                item.hasReliableQty = true;
                item.qty = qtyCell.numericValue;
            } else if (!qtyCell.displayText.trimmed().isEmpty()) {
                bool okD = false;
                const double parsedVal = qtyCell.displayText.trimmed().remove(QLatin1Char(' ')).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&okD);
                if (okD) {
                    item.qtyValueType = QStringLiteral("number");
                    item.hasReliableQty = true;
                    item.qty = parsedVal;
                } else {
                    item.qtyValueType = QStringLiteral("text");
                    item.hasReliableQty = false;
                    item.uncertaintyReason = QStringLiteral("Нечисловое количество '%1' в %2.")
                                                 .arg(qtyCell.displayText.trimmed(), qtyAddress);
                }
            } else {
                // Only treat empty qty as uncertain item if structural fields (unit/mark/code) indicate an equipment line;
                // otherwise an isolated single-column label without unit/mark/code is treated as a section header.
                if (itemUnit.isEmpty() && itemMark.isEmpty() && itemCode.isEmpty()) {
                    ++shSum.skippedSectionRows;
                    continue;
                }
                item.qtyValueType = QStringLiteral("empty");
                item.hasReliableQty = false;
                item.uncertaintyReason = QStringLiteral("Пустое значение количества в %1 для позиции «%2».")
                                             .arg(qtyAddress, itemName);
            }

            if (item.hasReliableQty && !itemName.isEmpty()) {
                ++shSum.itemsCount;
                out.items.append(item);
            } else if (!itemName.isEmpty() && !item.uncertaintyReason.isEmpty()) {
                ++shSum.uncertainCount;
                out.uncertainItems.append(item);
                out.hasUncertainQuantities = true;
            }
        }

        out.sheets.append(shSum);
    }

    out.allText = allTextChunks.join(QStringLiteral("\n"));
    out.complete = true;
    return true;
}

QJsonObject AiExcelProEngine::auditExcelFormulas(const QJsonObject &args)
{
    const QString filePath = args.value("file_path").toString().trimmed();
    if (filePath.isEmpty()) {
        return makeError(QStringLiteral("Не указан file_path или plot_id документа Excel."));
    }

    QList<ParsedSheet> sheets;
    QString err;
    if (!parseXlsxWorkbook(filePath, sheets, &err)) {
        return makeError(err);
    }

    QJsonArray issues;
    int errorCount = 0;
    int warningCount = 0;
    int formulasChecked = 0;
    int sumFormulasVerified = 0;

    auto addIssue = [&](const QString &severity,
                        const QString &code,
                        const QString &sheetName,
                        const QString &cellRef,
                        const QString &msg,
                        const QJsonObject &extra = QJsonObject()) {
        if (severity == QLatin1String("error")) ++errorCount;
        else ++warningCount;
        QJsonObject obj{
            {"severity", severity},
            {"code", code},
            {"sheet", sheetName},
            {"cell", cellRef},
            {"message", msg}
        };
        for (auto it = extra.constBegin(); it != extra.constEnd(); ++it) {
            obj.insert(it.key(), it.value());
        }
        issues.append(obj);
    };

    static const QRegularExpression sumRangeRe(
        QStringLiteral("^=?\\s*(?:SUM|СУММ)\\s*\\(\\s*\\$?([A-Za-z]+)\\$?(\\d+)\\s*:\\s*\\$?([A-Za-z]+)\\$?(\\d+)\\s*\\)$"),
        QRegularExpression::CaseInsensitiveOption);

    for (const ParsedSheet &ps : sheets) {
        // Check 0: Hidden sheets containing data
        if (!ps.state.isEmpty() && !ps.cells.isEmpty()) {
            addIssue(QStringLiteral("warning"), QStringLiteral("hidden_sheet_with_data"), ps.name, QString(),
                     QStringLiteral("Скрытый лист «%1» содержит %2 непустых ячеек — перед сдачей в экспертизу проверьте, нет ли там лишних данных.")
                         .arg(ps.name).arg(ps.cells.size()));
        }

        // Check 1: Hidden rows containing numeric data
        int hiddenDataRows = 0;
        for (int hr : ps.hiddenRows) {
            for (int c = 1; c <= ps.maxCol; ++c) {
                const auto it = ps.cells.constFind(cellKey(hr, c));
                if (it != ps.cells.constEnd() && it.value().hasNumeric) {
                    ++hiddenDataRows;
                    break;
                }
            }
        }
        if (hiddenDataRows > 0) {
            addIssue(QStringLiteral("warning"), QStringLiteral("hidden_rows_with_numbers"), ps.name, QString(),
                     QStringLiteral("Обнаружено скрытых строк с числовыми значениями: %1 (могут неожиданно попадать в SUM).").arg(hiddenDataRows));
        }

        // Precompute row text labels for totals detection
        QHash<int, QString> rowTextsLow;
        QHash<int, QList<ParsedCell>> rowCells;
        for (auto it = ps.cells.constBegin(); it != ps.cells.constEnd(); ++it) {
            const ParsedCell &pc = it.value();
            rowCells[pc.row].append(pc);
            if (!pc.hasNumeric && !pc.displayText.trimmed().isEmpty()) {
                rowTextsLow[pc.row] += QStringLiteral(" ") + pc.displayText.toLower();
            }
        }

        // Check 2: Formula errors + SUM() range & cached-value checks
        for (auto it = ps.cells.constBegin(); it != ps.cells.constEnd(); ++it) {
            const ParsedCell &pc = it.value();
            if (pc.isError) {
                addIssue(QStringLiteral("error"), QStringLiteral("formula_error"), ps.name, pc.ref,
                         QStringLiteral("Ошибка вычисления %1 в ячейке %2%3.")
                             .arg(pc.displayText, pc.ref,
                                  pc.formula.isEmpty() ? QString() : QStringLiteral(" (формула =%1)").arg(pc.formula)));
            }
            if (!pc.formula.isEmpty()) {
                ++formulasChecked;
                const auto sm = sumRangeRe.match(pc.formula);
                if (sm.hasMatch()) {
                    ++sumFormulasVerified;
                    const int c1 = lettersToCol(sm.captured(1));
                    const int r1 = sm.captured(2).toInt();
                    const int c2 = lettersToCol(sm.captured(3));
                    const int r2 = sm.captured(4).toInt();
                    const int minC = qMin(c1, c2), maxC = qMax(c1, c2);
                    const int minR = qMin(r1, r2), maxR = qMax(r1, r2);

                    double computed = 0.0;
                    bool allNumbersKnown = true;
                    for (int rr = minR; rr <= maxR; ++rr) {
                        for (int cc = minC; cc <= maxC; ++cc) {
                            const auto cit = ps.cells.constFind(cellKey(rr, cc));
                            if (cit == ps.cells.constEnd()) continue;
                            if (cit.value().hasNumeric) {
                                computed += cit.value().numericValue;
                            } else if (!cit.value().formula.isEmpty()) {
                                allNumbersKnown = false;
                            }
                        }
                    }

                    if (allNumbersKnown && pc.hasNumeric && qAbs(computed - pc.numericValue) > 0.015) {
                        addIssue(QStringLiteral("error"), QStringLiteral("sum_cache_mismatch"), ps.name, pc.ref,
                                 QStringLiteral("Кэшированное значение =%1 в %2 (%3) не совпадает с фактической суммой ячеек (%4). Пересчитайте книгу в Excel.")
                                     .arg(pc.formula, pc.ref)
                                     .arg(pc.numericValue, 0, 'f', 2)
                                     .arg(computed, 0, 'f', 2),
                                 QJsonObject{{"cached", pc.numericValue}, {"computed", computed}});
                    }

                    // Check off-by-one: numeric data row immediately between maxR and pc.row not included in SUM!
                    if (minC == maxC && pc.col == minC && pc.row > maxR + 1) {
                        const int missedRow = maxR + 1;
                        const auto mit = ps.cells.constFind(cellKey(missedRow, minC));
                        if (mit != ps.cells.constEnd() && mit.value().hasNumeric &&
                            !isTotalsRowLabel(rowTextsLow.value(missedRow))) {
                            addIssue(QStringLiteral("warning"), QStringLiteral("sum_range_missed_row"), ps.name, pc.ref,
                                     QStringLiteral("Формула =%1 в %2 не захватывает строку %3 (ячейка %4 = %5) прямо перед итогом!")
                                         .arg(pc.formula, pc.ref).arg(missedRow).arg(mit.value().ref).arg(mit.value().displayText));
                        }
                    }
                }
            }
        }

        // Check 3: Hardcoded numbers in ИТОГО / ВСЕГО / НДС rows (classic expertise rejection cause!)
        for (auto rit = rowTextsLow.constBegin(); rit != rowTextsLow.constEnd(); ++rit) {
            const int r = rit.key();
            if (!isTotalsRowLabel(rit.value())) continue;
            for (const ParsedCell &pc : rowCells.value(r)) {
                if (pc.hasNumeric && pc.formula.isEmpty()) {
                    // Check if there are >= 2 numeric values in this column above row r (meaning it really summarizes a column!)
                    int aboveNums = 0;
                    for (int rr = qMax(1, r - 40); rr < r; ++rr) {
                        const auto ait = ps.cells.constFind(cellKey(rr, pc.col));
                        if (ait != ps.cells.constEnd() && ait.value().hasNumeric) ++aboveNums;
                    }
                    if (aboveNums >= 2) {
                        addIssue(QStringLiteral("error"), QStringLiteral("hardcoded_total"), ps.name, pc.ref,
                                 QStringLiteral("В итоговой строке %1 (ячейка %2) число %3 вбито вручную вместо формулы (=SUM / расчёта)!")
                                     .arg(r).arg(pc.ref, pc.displayText));
                    }
                }
            }
        }

        // Check 4: Inconsistent column formulas (a hardcoded number breaking a vertical formula run)
        for (int c = 1; c <= ps.maxCol; ++c) {
            QHash<QString, int> patternCounts;
            QList<int> formulaRows;
            for (int r = 1; r <= ps.maxRow; ++r) {
                const auto it = ps.cells.constFind(cellKey(r, c));
                if (it != ps.cells.constEnd() && !it.value().formula.isEmpty() && !isTotalsRowLabel(rowTextsLow.value(r))) {
                    const QString pat = normalizeFormulaPattern(it.value().formula);
                    if (!pat.startsWith(QStringLiteral("SUM("))) {
                        patternCounts[pat] += 1;
                        formulaRows.append(r);
                    }
                }
            }
            if (formulaRows.size() < 3) continue;
            QString dominantPat;
            int dominantCnt = 0;
            for (auto pit = patternCounts.constBegin(); pit != patternCounts.constEnd(); ++pit) {
                if (pit.value() > dominantCnt) {
                    dominantCnt = pit.value();
                    dominantPat = pit.key();
                }
            }
            if (dominantCnt < 3) continue;
            const int firstFR = formulaRows.first();
            const int lastFR = formulaRows.last();
            for (int r = firstFR; r <= lastFR; ++r) {
                if (isTotalsRowLabel(rowTextsLow.value(r))) continue;
                const auto it = ps.cells.constFind(cellKey(r, c));
                if (it != ps.cells.constEnd() && it.value().hasNumeric && it.value().formula.isEmpty()) {
                    addIssue(QStringLiteral("warning"), QStringLiteral("hardcoded_in_formula_column"), ps.name, it.value().ref,
                             QStringLiteral("Ячейка %1 содержит число %2 вручную внутри столбца формул (шаблон: %3).")
                                 .arg(it.value().ref, it.value().displayText, dominantPat));
                }
            }
        }
    }

    const QString status = errorCount > 0 ? QStringLiteral("errors")
                         : (warningCount > 0 ? QStringLiteral("warnings") : QStringLiteral("ok"));

    return makeOk(QJsonObject{
        {"file_path", filePath},
        {"file_name", QFileInfo(filePath).fileName()},
        {"status", status},
        {"sheets_audited", sheets.size()},
        {"formulas_checked", formulasChecked},
        {"sum_formulas_verified", sumFormulasVerified},
        {"error_count", errorCount},
        {"warning_count", warningCount},
        {"issues", issues},
        {"summary", QStringLiteral("Аудит Excel (%1): листов %2, формул %3 (SUM проверено: %4), ошибок: %5, предупреждений: %6.")
                        .arg(QFileInfo(filePath).fileName())
                        .arg(sheets.size())
                        .arg(formulasChecked)
                        .arg(sumFormulasVerified)
                        .arg(errorCount)
                        .arg(warningCount)}
    });
}

QJsonValue sanitizeExcelDirtyJsonKeys(const QJsonValue &v)
{
    if (v.isArray()) {
        const QJsonArray arr = v.toArray();
        QJsonArray out;
        for (const QJsonValue &iv : arr) out.append(sanitizeExcelDirtyJsonKeys(iv));
        return out;
    }
    if (!v.isObject()) return v;
    const QJsonObject obj = v.toObject();
    QJsonObject out;
    auto cleanKey = [](const QString &k) {
        QString c = k.trimmed();
        while (c.endsWith(QLatin1Char(':'))) c.chop(1);
        return c.trimmed();
    };
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (it.key() == cleanKey(it.key())) out.insert(it.key(), sanitizeExcelDirtyJsonKeys(it.value()));
    }
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString ck = cleanKey(it.key());
        if (it.key() != ck && !ck.isEmpty() && !out.contains(ck)) out.insert(ck, sanitizeExcelDirtyJsonKeys(it.value()));
    }
    return out;
}

QJsonObject AiExcelProEngine::buildExcelPro(const QJsonObject &rawArgs)
{
    const QJsonObject args = sanitizeExcelDirtyJsonKeys(rawArgs).toObject();
    QString outputPath = args.value("output_path").toString().trimmed();
    if (outputPath.isEmpty()) {
        const QString base = args.value("title").toString(QStringLiteral("gost_table")).trimmed();
        QString safe = base;
        safe.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
        if (safe.size() > 48) safe = safe.left(48);
        if (safe.isEmpty()) safe = QStringLiteral("gost_table");
        outputPath = QDir(AiCadOfficeEngine::defaultTempDir()).filePath(
            QStringLiteral("%1_%2.xlsx").arg(safe, QUuid::createUuid().toString(QUuid::Id128).left(6)));
    }
    if (!outputPath.endsWith(QStringLiteral(".xlsx"), Qt::CaseInsensitive)) {
        outputPath += QStringLiteral(".xlsx");
    }
    QDir().mkpath(QFileInfo(outputPath).absolutePath());

    QJsonArray sheetsSpec = args.value("sheets").toArray();
    if (sheetsSpec.isEmpty()) {
        // Single-sheet shorthand
        QJsonObject s0;
        s0.insert("name", args.value("sheet_name").toString(QStringLiteral("Спецификация")));
        s0.insert("title", args.value("title").toString());
        s0.insert("subtitle", args.value("subtitle").toString());
        s0.insert("headers", args.value("headers").toArray());
        s0.insert("rows", args.value("rows").toArray());
        s0.insert("totals_row", args.value("totals_row").toArray());
        s0.insert("merges", args.value("merges").toArray());
        s0.insert("col_widths", args.value("col_widths").toArray());
        s0.insert("orientation", args.value("orientation").toString(QStringLiteral("landscape")));
        s0.insert("paper_size", args.value("paper_size").toString(QStringLiteral("A4")));
        s0.insert("fit_to_width", args.value("fit_to_width").toInt(1));
        s0.insert("freeze_rows", args.value("freeze_rows").toInt(0));
        s0.insert("repeat_header_rows", args.value("repeat_header_rows").toString());
        sheetsSpec.append(s0);
    }

    int totalHeaders = 0;
    int totalDataRows = 0;
    for (const QJsonValue &sv : sheetsSpec) {
        const QJsonObject sh = sv.toObject();
        totalHeaders += sh.value("headers").toArray().size();
        totalDataRows += sh.value("rows").toArray().size();
        totalDataRows += sh.value("totals_row").toArray().isEmpty() ? 0 : 1;
    }
    if (totalHeaders == 0 && totalDataRows == 0) {
        return makeError(QStringLiteral(
            "Переданы пустые данные для build_excel_pro (0 заголовков и 0 строк на всех листах). "
            "Ожидаемые ключи: name, title, headers, rows, col_widths, totals_row."));
    }

    // Style indices in xl/styles.xml:
    //  0: default plain (Arial 10)
    //  1: title (Arial 12 bold, center, no border)
    //  2: subtitle (Arial 9 italic, left, no border)
    //  3: table header (Arial 10 bold, center, wrap, gray fill E8ECF0, thin border)
    //  4: data text left (Arial 10, left, wrap, thin border)
    //  5: data center (Arial 10, center, wrap, thin border)
    //  6: data integer right (Arial 10, right, numFmt 0, thin border)
    //  7: data decimal right (Arial 10, right, numFmt #,##0.00, thin border)
    //  8: data percent right (Arial 10, right, numFmt 0.0%, thin border)
    //  9: totals bold left (Arial 10 bold, left, fill F3F4F6, thin border)
    // 10: totals bold decimal right (Arial 10 bold, right, numFmt #,##0.00, fill F3F4F6, thin border)
    // 11: totals bold integer right (Arial 10 bold, right, numFmt 0, fill F3F4F6, thin border)
    // 12: bold section header (Arial 10 bold, left, fill EDF2F7, thin border)
    const QString stylesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
        "<numFmts count=\"1\"><numFmt numFmtId=\"164\" formatCode=\"#,##0.00\"/></numFmts>"
        "<fonts count=\"4\">"
        "<font><sz val=\"10\"/><name val=\"Arial\"/></font>"
        "<font><b/><sz val=\"12\"/><name val=\"Arial\"/></font>"
        "<font><i/><sz val=\"9\"/><color rgb=\"FF4B5563\"/><name val=\"Arial\"/></font>"
        "<font><b/><sz val=\"10\"/><name val=\"Arial\"/></font>"
        "</fonts>"
        "<fills count=\"5\">"
        "<fill><patternFill patternType=\"none\"/></fill>"
        "<fill><patternFill patternType=\"gray125\"/></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FFE8ECF0\"/><bgColor indexed=\"64\"/></patternFill></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FFF3F4F6\"/><bgColor indexed=\"64\"/></patternFill></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FFEDF2F7\"/><bgColor indexed=\"64\"/></patternFill></fill>"
        "</fills>"
        "<borders count=\"2\">"
        "<border><left/><right/><top/><bottom/><diagonal/></border>"
        "<border>"
        "<left style=\"thin\"><color auto=\"1\"/></left>"
        "<right style=\"thin\"><color auto=\"1\"/></right>"
        "<top style=\"thin\"><color auto=\"1\"/></top>"
        "<bottom style=\"thin\"><color auto=\"1\"/></bottom>"
        "<diagonal/>"
        "</border>"
        "</borders>"
        "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
        "<cellXfs count=\"13\">"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
        "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"2\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\" applyAlignment=\"1\"><alignment horizontal=\"left\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"3\" fillId=\"2\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"left\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"1\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"164\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"10\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"3\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"left\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"164\" fontId=\"3\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"1\" fontId=\"3\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"3\" fillId=\"4\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"left\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "</cellXfs>"
        "</styleSheet>");

    QList<QPair<QString, QByteArray>> zipEntries;
    QString contentTypesOverrides;
    QString wbSheetsXml;
    QString wbDefinedNamesXml;
    QString wbRelsXml;
    QSet<QString> usedSheetNames;
    QJsonArray sheetsCreatedSummary;
    int totalFormulasWritten = 0;

    static const QRegularExpression simpleSumRe(
        QStringLiteral("^SUM\\(([A-Za-z]+)(\\d+):([A-Za-z]+)(\\d+)\\)$"),
        QRegularExpression::CaseInsensitiveOption);

    for (int sIdx = 0; sIdx < sheetsSpec.size(); ++sIdx) {
        const QJsonObject sh = sheetsSpec.at(sIdx).toObject();
        const QString sheetName = sanitizeSheetName(
            sh.value("name").toString(QStringLiteral("Лист%1").arg(sIdx + 1)),
            usedSheetNames);
        usedSheetNames.insert(sheetName.toLower());

        const QString title = sh.value("title").toString().trimmed();
        const QString subtitle = sh.value("subtitle").toString().trimmed();
        const QJsonArray headers = sh.value("headers").toArray();
        QJsonArray rows = sh.value("rows").toArray();
        if (!rows.isEmpty() && !rows.at(0).isArray()) {
            if (rows.at(0).isObject()) {
                // Check if objects are header-keyed row records (e.g. [{"Поз.": 1, "Наименование": "..."}])
                const QJsonObject firstObj = rows.at(0).toObject();
                bool matchesHeaderKeys = false;
                for (const QJsonValue &hv : headers) {
                    if (firstObj.contains(hv.toString())) {
                        matchesHeaderKeys = true;
                        break;
                    }
                }
                if (matchesHeaderKeys && !headers.isEmpty()) {
                    QJsonArray mapped;
                    for (const QJsonValue &rv : rows) {
                        const QJsonObject ro = rv.toObject();
                        QJsonArray rowArr;
                        for (const QJsonValue &hv : headers) {
                            rowArr.append(ro.value(hv.toString()));
                        }
                        mapped.append(rowArr);
                    }
                    rows = mapped;
                } else if (headers.size() > 1 && rows.size() != headers.size()) {
                    return makeError(QStringLiteral(
                        "Лист «%1»: поле rows должно быть 2D-массивом строк [[ячейка1, ячейка2, ...], ...], "
                        "а передан одномерный массив из %2 объектов (при %3 столбцах в headers). "
                        "Передайте каждую строку отдельным подмассивом из %3 элементов.")
                        .arg(sheetName).arg(rows.size()).arg(headers.size()));
                } else {
                    rows = QJsonArray{QJsonValue(rows)};
                }
            } else {
                // Normalize flat 1-row scalar array (e.g. ["C1", "ВВГ"]) into a 1-row 2D array
                rows = QJsonArray{QJsonValue(rows)};
            }
        }
        const QJsonArray totalsRow = sh.value("totals_row").toArray();
        const QJsonArray userMerges = sh.value("merges").toArray();
        const QJsonArray userColWidths = sh.value("col_widths").toArray();
        const bool preventFormulaInjection = sh.contains("prevent_formula_injection")
            ? sh.value("prevent_formula_injection").toBool(false)
            : args.value("prevent_formula_injection").toBool(false);
        const QString orientation = sh.value("orientation").toString(QStringLiteral("landscape")).toLower() == QLatin1String("portrait")
            ? QStringLiteral("portrait") : QStringLiteral("landscape");
        const int pSizeCode = paperSizeCode(sh.value("paper_size").toString(QStringLiteral("A4")));
        const int fitW = qBound(0, sh.value("fit_to_width").toInt(1), 10);
        const int fitH = qBound(0, sh.value("fit_to_height").toInt(0), 50);

        int maxCols = headers.size();
        for (const QJsonValue &rv : rows) {
            if (rv.isArray()) maxCols = qMax(maxCols, rv.toArray().size());
        }
        maxCols = qMax(maxCols, totalsRow.size());
        if (maxCols <= 0) maxCols = 1;

        QVector<double> autoWidths(maxCols, 10.0);
        auto trackWidth = [&](int c0, const QString &txt) {
            if (c0 < 0 || c0 >= maxCols) return;
            const QStringList lines = txt.split('\n');
            for (const QString &ln : lines) {
                const double w = qMin(56.0, qMax(8.0, ln.size() * 1.18 + 3.0));
                if (w > autoWidths[c0]) autoWidths[c0] = w;
            }
        };

        QHash<qint64, double> numericGrid; // for automatic cached value of =SUM(...)
        QStringList merges;
        static const QRegularExpression validMergeRe(QStringLiteral("^[A-Za-z]{1,3}\\d+:[A-Za-z]{1,3}\\d+$"));
        for (const QJsonValue &mv : userMerges) {
            const QString m = mv.toString().trimmed().toUpper();
            if (!m.isEmpty() && validMergeRe.match(m).hasMatch()) {
                const QStringList parts = m.split(QLatin1Char(':'));
                if (parts.size() == 2 && parts[0] != parts[1] && !merges.contains(m)) {
                    merges.append(m);
                }
            }
        }

        QString rowsXml;
        int curRow = 1;

        // Optional Title row
        if (!title.isEmpty()) {
            const QString ref = QStringLiteral("A%1").arg(curRow);
            rowsXml += QStringLiteral("<row r=\"%1\" ht=\"24\" customHeight=\"1\">"
                                      "<c r=\"%2\" s=\"1\" t=\"inlineStr\"><is><t>%3</t></is></c></row>")
                           .arg(curRow)
                           .arg(ref, AiCadOfficeEngine::xmlEscape(title));
            if (maxCols > 1) {
                const QString mRef = QStringLiteral("A%1:%2%3").arg(curRow).arg(colToLetters(maxCols)).arg(curRow);
                if (!merges.contains(mRef)) merges.append(mRef);
            }
            ++curRow;
        }

        // Optional Subtitle row
        if (!subtitle.isEmpty()) {
            const QString ref = QStringLiteral("A%1").arg(curRow);
            rowsXml += QStringLiteral("<row r=\"%1\" ht=\"18\" customHeight=\"1\">"
                                      "<c r=\"%2\" s=\"2\" t=\"inlineStr\"><is><t>%3</t></is></c></row>")
                           .arg(curRow)
                           .arg(ref, AiCadOfficeEngine::xmlEscape(subtitle));
            if (maxCols > 1) {
                const QString mRef = QStringLiteral("A%1:%2%3").arg(curRow).arg(colToLetters(maxCols)).arg(curRow);
                if (!merges.contains(mRef)) merges.append(mRef);
            }
            ++curRow;
        }

        const int headerRowNum = headers.isEmpty() ? 0 : curRow;
        if (!headers.isEmpty()) {
            double hRowHt = 24.0;
            QString hCells;
            for (int c = 0; c < maxCols; ++c) {
                const QString hTxt = (c < headers.size()) ? headers.at(c).toString() : QString();
                trackWidth(c, hTxt);
                const int estLines = qMax(1, static_cast<int>(qCeil(hTxt.size() / 22.0)));
                hRowHt = qMax(hRowHt, estLines * 14.5 + 8.0);
                hCells += QStringLiteral("<c r=\"%1%2\" s=\"3\" t=\"inlineStr\"><is><t>%3</t></is></c>")
                              .arg(colToLetters(c + 1)).arg(curRow).arg(AiCadOfficeEngine::xmlEscape(hTxt));
            }
            rowsXml += QStringLiteral("<row r=\"%1\" ht=\"%2\" customHeight=\"1\">")
                           .arg(curRow)
                           .arg(QString::number(qMin(60.0, hRowHt), 'f', 1))
                       + hCells + QStringLiteral("</row>");
            ++curRow;
        }

        auto appendDataRow = [&](const QJsonArray &rowArr, bool isTotals) {
            QString cellsXml;
            double rowHt = isTotals ? 21.0 : 18.0;
            for (int c = 0; c < maxCols; ++c) {
                const QJsonValue cv = (c < rowArr.size()) ? rowArr.at(c) : QJsonValue();
                QString formula;
                QString textVal;
                bool isNum = false;
                double numVal = 0.0;
                bool bold = isTotals;
                QString align;
                QString numFmt;

                if (cv.isObject()) {
                    const QJsonObject co = cv.toObject();
                    const bool literalCell = co.value("literal").toBool(false) ||
                                             (preventFormulaInjection && !co.value("allow_formula").toBool(false));
                    if (!literalCell) {
                        formula = co.value("formula").toString().trimmed();
                    }
                    if (co.value("bold").toBool(false)) bold = true;
                    align = co.value("align").toString().trimmed().toLower();
                    numFmt = co.value("num_format").toString().trimmed();
                    const QJsonValue vv = co.value("value");
                    if (vv.isDouble()) {
                        isNum = true;
                        numVal = vv.toDouble();
                    } else if (vv.isString()) {
                        textVal = literalCell ? sanitizeLiteralCellText(vv.toString()) : vv.toString();
                    } else if (literalCell && !co.value("formula").toString().isEmpty()) {
                        textVal = sanitizeLiteralCellText(co.value("formula").toString());
                    }
                } else if (cv.isDouble()) {
                    isNum = true;
                    numVal = cv.toDouble();
                } else if (cv.isString()) {
                    const QString sv = cv.toString();
                    if (!preventFormulaInjection && sv.trimmed().startsWith('=')) {
                        formula = sv.trimmed();
                    } else {
                        // Parse pure numeric strings only if not leading-zero codes (like "01" or "1.2.3")
                        bool okD = false;
                        const QString st = sv.trimmed();
                        if (!st.isEmpty() && !st.startsWith('+') &&
                            !(st.size() > 1 && st.startsWith('0') && !st.startsWith("0."))) {
                            const double d = st.toDouble(&okD);
                            if (okD) {
                                isNum = true;
                                numVal = d;
                            } else {
                                textVal = preventFormulaInjection ? sanitizeLiteralCellText(sv) : sv;
                            }
                        } else {
                            textVal = preventFormulaInjection ? sanitizeLiteralCellText(sv) : sv;
                        }
                    }
                }

                if (formula.startsWith('=')) formula.remove(0, 1);

                // Select style ID
                int styleId = isTotals ? 9 : 4;
                if (!formula.isEmpty() || isNum) {
                    const bool isInt = isNum && (numVal == static_cast<qint64>(numVal)) && numFmt != QLatin1String("#,##0.00");
                    if (numFmt == QLatin1String("0.0%")) {
                        styleId = 8;
                    } else if (isTotals) {
                        styleId = isInt ? 11 : 10;
                    } else {
                        styleId = isInt ? 6 : 7;
                    }
                } else {
                    if (bold && !isTotals) styleId = 12;
                    else if (align == QLatin1String("center")) styleId = 5;
                    else styleId = isTotals ? 9 : 4;
                }

                const QString ref = colToLetters(c + 1) + QString::number(curRow);
                if (!formula.isEmpty()) {
                    ++totalFormulasWritten;
                    QString cachedXml;
                    const auto sm = simpleSumRe.match(formula);
                    if (sm.hasMatch()) {
                        const int sc1 = lettersToCol(sm.captured(1));
                        const int sr1 = sm.captured(2).toInt();
                        const int sc2 = lettersToCol(sm.captured(3));
                        const int sr2 = sm.captured(4).toInt();
                        double acc = 0.0;
                        for (int rr = qMin(sr1, sr2); rr <= qMax(sr1, sr2); ++rr) {
                            for (int cc = qMin(sc1, sc2); cc <= qMax(sc1, sc2); ++cc) {
                                acc += numericGrid.value(cellKey(rr, cc), 0.0);
                            }
                        }
                        numericGrid.insert(cellKey(curRow, c + 1), acc);
                        cachedXml = QStringLiteral("<v>%1</v>").arg(QString::number(acc, 'g', 12));
                        trackWidth(c, QString::number(acc, 'f', 2));
                    } else if (isNum) {
                        numericGrid.insert(cellKey(curRow, c + 1), numVal);
                        cachedXml = QStringLiteral("<v>%1</v>").arg(QString::number(numVal, 'g', 12));
                    }
                    cellsXml += QStringLiteral("<c r=\"%1\" s=\"%2\"><f>%3</f>%4</c>")
                                    .arg(ref).arg(styleId)
                                    .arg(AiCadOfficeEngine::xmlEscape(formula), cachedXml);
                } else if (isNum) {
                    numericGrid.insert(cellKey(curRow, c + 1), numVal);
                    const QString numStr = QString::number(numVal, 'g', 15);
                    trackWidth(c, numStr);
                    cellsXml += QStringLiteral("<c r=\"%1\" s=\"%2\"><v>%3</v></c>")
                                    .arg(ref).arg(styleId).arg(numStr);
                } else {
                    trackWidth(c, textVal);
                    const int colChars = qMax(14, static_cast<int>(autoWidths[c]));
                    const int linesNeeded = qMax(textVal.count('\n') + 1,
                                                 static_cast<int>(qCeil(double(textVal.size()) / double(colChars))));
                    rowHt = qMax(rowHt, qMin(96.0, linesNeeded * 14.5 + 5.0));
                    cellsXml += QStringLiteral("<c r=\"%1\" s=\"%2\" t=\"inlineStr\"><is><t>%3</t></is></c>")
                                    .arg(ref).arg(styleId).arg(AiCadOfficeEngine::xmlEscape(textVal));
                }
            }
            rowsXml += QStringLiteral("<row r=\"%1\" ht=\"%2\" customHeight=\"1\">%3</row>")
                           .arg(curRow).arg(QString::number(rowHt, 'f', 1), cellsXml);
            ++curRow;
        };

        for (const QJsonValue &rv : rows) {
            if (rv.isArray()) appendDataRow(rv.toArray(), false);
        }
        if (!totalsRow.isEmpty()) {
            appendDataRow(totalsRow, true);
        }

        // Column widths XML
        QString colsXml = QStringLiteral("<cols>");
        for (int c = 0; c < maxCols; ++c) {
            double w = autoWidths[c];
            if (c < userColWidths.size()) {
                const QJsonValue cwVal = userColWidths.at(c);
                const double cw = cwVal.isString() ? cwVal.toString().trimmed().toDouble() : cwVal.toDouble(0.0);
                if (cw > 1.0) w = cw;
            }
            colsXml += QStringLiteral("<col min=\"%1\" max=\"%1\" width=\"%2\" customWidth=\"1\"/>")
                           .arg(c + 1).arg(QString::number(w, 'f', 1));
        }
        colsXml += QStringLiteral("</cols>");

        // Freeze panes (default to freezing below headerRowNum if freeze_rows not specified and headers exist)
        const int freezeRows = sh.contains("freeze_rows") ? sh.value("freeze_rows").toInt(0) : headerRowNum;
        QString sheetViewsXml = QStringLiteral("<sheetViews><sheetView workbookViewId=\"0\"");
        if (sIdx == 0) sheetViewsXml += QStringLiteral(" tabSelected=\"1\"");
        if (freezeRows > 0) {
            sheetViewsXml += QStringLiteral("><pane ySplit=\"%1\" topLeftCell=\"A%2\" activePane=\"bottomLeft\" state=\"frozen\"/></sheetView></sheetViews>")
                                 .arg(freezeRows).arg(freezeRows + 1);
        } else {
            sheetViewsXml += QStringLiteral("/></sheetViews>");
        }

        // Merged cells XML
        QString mergesXml;
        if (!merges.isEmpty()) {
            mergesXml = QStringLiteral("<mergeCells count=\"%1\">").arg(merges.size());
            for (const QString &m : merges) {
                mergesXml += QStringLiteral("<mergeCell ref=\"%1\"/>").arg(AiCadOfficeEngine::xmlEscape(m));
            }
            mergesXml += QStringLiteral("</mergeCells>");
        }

        // Print_Titles defined name (repeat header row on every printed page!)
        QString repeatRows = sh.value("repeat_header_rows").toString().trimmed();
        if (repeatRows.isEmpty() && headerRowNum > 0) {
            repeatRows = QStringLiteral("1:%1").arg(headerRowNum);
        }
        if (!repeatRows.isEmpty()) {
            QString quotedSheet = sheetName;
            quotedSheet.replace('\'', QStringLiteral("''"));
            QString normRows = repeatRows;
            if (!normRows.contains('$')) {
                const QStringList parts = normRows.split(':');
                if (parts.size() == 2) {
                    normRows = QStringLiteral("$%1:$%2").arg(parts[0].trimmed(), parts[1].trimmed());
                } else {
                    normRows = QStringLiteral("$%1:$%1").arg(normRows.trimmed());
                }
            }
            wbDefinedNamesXml += QStringLiteral(
                "<definedName name=\"_xlnm.Print_Titles\" localSheetId=\"%1\">'%2'!%3</definedName>")
                .arg(sIdx)
                .arg(AiCadOfficeEngine::xmlEscape(quotedSheet), AiCadOfficeEngine::xmlEscape(normRows));
        }

        const QString sheetPrXml = (fitW > 0 || fitH > 0)
            ? QStringLiteral("<sheetPr><pageSetUpPr fitToPage=\"1\"/></sheetPr>")
            : QString();

        // Assemble sheetXml directly via concatenation (NEVER chain .arg() over user-supplied rowsXml,
        // otherwise literal "%1"/"%2" inside user cell text would get substituted by pSizeCode/orientation!)
        QString sheetXml;
        sheetXml.reserve(rowsXml.size() + colsXml.size() + 512);
        sheetXml += QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">");
        sheetXml += sheetPrXml;
        sheetXml += sheetViewsXml;
        sheetXml += colsXml;
        sheetXml += QStringLiteral("<sheetData>");
        sheetXml += rowsXml;
        sheetXml += QStringLiteral("</sheetData>");
        sheetXml += mergesXml;
        sheetXml += QStringLiteral("<pageMargins left=\"0.4\" right=\"0.4\" top=\"0.5\" bottom=\"0.5\" header=\"0.2\" footer=\"0.2\"/>");
        sheetXml += QStringLiteral("<pageSetup paperSize=\"%1\" orientation=\"%2\" fitToWidth=\"%3\" fitToHeight=\"%4\"/>")
                        .arg(pSizeCode)
                        .arg(orientation)
                        .arg(fitW)
                        .arg(fitH);
        sheetXml += QStringLiteral("</worksheet>");

        const QString shPath = QStringLiteral("xl/worksheets/sheet%1.xml").arg(sIdx + 1);
        zipEntries.append({shPath, sheetXml.toUtf8()});

        contentTypesOverrides += QStringLiteral(
            "<Override PartName=\"/%1\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>")
            .arg(shPath);
        wbSheetsXml += QStringLiteral("<sheet name=\"%1\" sheetId=\"%2\" r:id=\"rId%2\"/>")
                           .arg(AiCadOfficeEngine::xmlEscape(sheetName))
                           .arg(sIdx + 1);
        wbRelsXml += QStringLiteral(
            "<Relationship Id=\"rId%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet%1.xml\"/>")
            .arg(sIdx + 1);

        sheetsCreatedSummary.append(QJsonObject{
            {"name", sheetName},
            {"rows", curRow - 1},
            {"cols", maxCols},
            {"merges", merges.size()}
        });
    }

    const QString contentTypesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
        "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
        "%1</Types>").arg(contentTypesOverrides);

    const QString rootRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
        "</Relationships>");

    const QString stylesRelId = QStringLiteral("rId%1").arg(sheetsSpec.size() + 1);
    wbRelsXml += QStringLiteral(
        "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>")
        .arg(stylesRelId);

    const QString wbRelsFull = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">%1</Relationships>")
        .arg(wbRelsXml);

    const QString defNamesBlock = wbDefinedNamesXml.isEmpty()
        ? QString()
        : QStringLiteral("<definedNames>%1</definedNames>").arg(wbDefinedNamesXml);

    const QString workbookXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<sheets>%1</sheets>%2<calcPr calcId=\"191029\" fullCalcOnLoad=\"1\"/></workbook>")
        .arg(wbSheetsXml, defNamesBlock);

    zipEntries.prepend({"[Content_Types].xml", contentTypesXml.toUtf8()});
    zipEntries.prepend({"_rels/.rels", rootRelsXml.toUtf8()});
    zipEntries.append({"xl/workbook.xml", workbookXml.toUtf8()});
    zipEntries.append({"xl/_rels/workbook.xml.rels", wbRelsFull.toUtf8()});
    zipEntries.append({"xl/styles.xml", stylesXml.toUtf8()});

    if (!AiCadOfficeEngine::writeStoreZip(outputPath, zipEntries)) {
        return makeError(QStringLiteral("Не удалось записать файл Excel: %1").arg(outputPath));
    }

    // W3-14: Automatically compute and embed cached <v> values for all supported formulas without Excel
    if (totalFormulasWritten > 0) {
        const QString tmpRefreshed = outputPath + QStringLiteral(".recalc_tmp");
        AiExcelTargetedEditRequest rReq;
        rReq.sourcePath = outputPath;
        rReq.outputPath = tmpRefreshed;
        rReq.overwriteDest = true;
        rReq.updateComputedCaches = true;
        AiExcelTargetedEditResult rRes;
        if (AiExcelFormulaEvaluator::applyTargetedEdits(rReq, rRes) && rRes.ok && QFileInfo::exists(tmpRefreshed)) {
            QFile::remove(outputPath);
            QFile::rename(tmpRefreshed, outputPath);
        } else if (QFileInfo::exists(tmpRefreshed)) {
            QFile::remove(tmpRefreshed);
        }
    }

    QJsonObject res{
        {"output_path", outputPath},
        {"file_path", outputPath},
        {"file_name", QFileInfo(outputPath).fileName()},
        {"size_bytes", QFileInfo(outputPath).size()},
        {"sheet_count", sheetsSpec.size()},
        {"formulas_written", totalFormulasWritten},
        {"sheets", sheetsCreatedSummary}
    };

    if (args.value("also_export_pdf").toBool(false)) {
        const QString pdfPath = outputPath.left(outputPath.size() - 5) + QStringLiteral(".pdf");
        const QJsonObject pdfRes = AiCadOfficeEngine::convertToPdf(QJsonObject{
            {"file_path", outputPath},
            {"output_path", pdfPath}
        });
        res.insert("pdf_exported", pdfRes.value("ok").toBool());
        if (pdfRes.value("ok").toBool()) {
            res.insert("pdf_path", pdfRes.value("result").toObject().value("output_path").toString(pdfPath));
        } else {
            res.insert("pdf_error", pdfRes.value("error").toString());
        }
    }

    return makeOk(res);
}

QJsonObject AiExcelProEngine::mergeExcelSpecs(const QJsonObject &args)
{
    const QJsonArray sources = args.value("sources").toArray();
    if (sources.size() < 2) {
        return makeError(QStringLiteral("Передайте массив sources минимум из 2 файлов Excel для сводки/объединения."));
    }
    const QString mode = args.value("mode").toString(QStringLiteral("summary_and_sheets")).trimmed().toLower();
    const QString title = args.value("title").toString(QStringLiteral("Сводная ведомость / спецификация"));

    struct AggItem {
        QString name;
        QString unit;
        double totalQty = 0.0;
        double totalCost = 0.0;
        bool hasCost = false;
        QStringList sections;
    };
    QMap<QString, AggItem> aggMap;
    QJsonArray sheetsOut;
    QJsonArray unifiedRows;
    int totalRowsMerged = 0;
    QJsonArray warnings;

    auto findColIdx = [](const QStringList &hdrs, const QStringList &needles) -> int {
        for (int i = 0; i < hdrs.size(); ++i) {
            const QString h = hdrs[i].toLower();
            for (const QString &n : needles) {
                if (h.contains(n)) return i;
            }
        }
        return -1;
    };

    for (int idx = 0; idx < sources.size(); ++idx) {
        const QJsonValue sv = sources.at(idx);
        const QString path = sv.isString() ? sv.toString().trimmed() : sv.toObject().value("file_path").toString().trimmed();
        const QString label = sv.isObject() && !sv.toObject().value("label").toString().trimmed().isEmpty()
            ? sv.toObject().value("label").toString().trimmed()
            : QFileInfo(path).completeBaseName();

        QList<ParsedSheet> parsed;
        QString pErr;
        if (!parseXlsxWorkbook(path, parsed, &pErr) || parsed.isEmpty()) {
            warnings.append(QStringLiteral("Пропущен источник «%1»: %2").arg(label, pErr.isEmpty() ? QStringLiteral("пустая книга") : pErr));
            continue;
        }
        const ParsedSheet &ps = parsed.first();
        if (ps.maxRow <= 0 || ps.maxCol <= 0) continue;

        // Detect header row (first row with >= 2 non-numeric text headers)
        int hdrRow = 1;
        for (int r = 1; r <= qMin(ps.maxRow, 10); ++r) {
            int txtCnt = 0;
            for (int c = 1; c <= ps.maxCol; ++c) {
                const auto it = ps.cells.constFind(cellKey(r, c));
                if (it != ps.cells.constEnd() && !it.value().hasNumeric && !it.value().displayText.trimmed().isEmpty()) {
                    ++txtCnt;
                }
            }
            if (txtCnt >= 2) {
                hdrRow = r;
                break;
            }
        }

        QStringList hdrs;
        QJsonArray shHeaders;
        for (int c = 1; c <= ps.maxCol; ++c) {
            const auto it = ps.cells.constFind(cellKey(hdrRow, c));
            const QString h = (it != ps.cells.constEnd()) ? it.value().displayText.trimmed() : QStringLiteral("Кол.%1").arg(c);
            hdrs.append(h);
            shHeaders.append(h);
        }

        const int nameCol = findColIdx(hdrs, {QStringLiteral("наименован"), QStringLiteral("позиц"), QStringLiteral("оборудован"), QStringLiteral("работ"), QStringLiteral("name")});
        // Avoid matching "ед" inside unrelated words like "Сведения" — match explicit unit markers!
        int unitCol = findColIdx(hdrs, {QStringLiteral("ед. изм"), QStringLiteral("ед.изм"), QStringLiteral("единиц"), QStringLiteral("изм."), QStringLiteral("unit")});
        if (unitCol < 0) {
            for (int hi = 0; hi < hdrs.size(); ++hi) {
                const QString hl = hdrs[hi].trimmed().toLower();
                if (hl == QStringLiteral("ед") || hl == QStringLiteral("ед.") || hl.startsWith(QStringLiteral("ед "))) {
                    unitCol = hi;
                    break;
                }
            }
        }
        const int qtyCol = findColIdx(hdrs, {QStringLiteral("кол"), QStringLiteral("объём"), QStringLiteral("объем"), QStringLiteral("qty"), QStringLiteral("масс")});
        const int costCol = findColIdx(hdrs, {QStringLiteral("стоим"), QStringLiteral("сумм"), QStringLiteral("итого"), QStringLiteral("cost")});

        QJsonArray shRows;
        for (int r = hdrRow + 1; r <= ps.maxRow; ++r) {
            QJsonArray rArr;
            QString rowJoinedLow;
            bool hasAny = false;
            for (int c = 1; c <= ps.maxCol; ++c) {
                const auto it = ps.cells.constFind(cellKey(r, c));
                if (it != ps.cells.constEnd()) {
                    hasAny = true;
                    rowJoinedLow += QStringLiteral(" ") + it.value().displayText.toLower();
                    if (it.value().hasNumeric) rArr.append(it.value().numericValue);
                    else rArr.append(it.value().displayText);
                } else {
                    rArr.append(QString());
                }
            }
            if (!hasAny || isTotalsRowLabel(rowJoinedLow)) continue;
            shRows.append(rArr);
            ++totalRowsMerged;

            const int effNameCol = (nameCol >= 0) ? nameCol : (ps.maxCol >= 2 ? 1 : 0);
            const QString itemName = (effNameCol < rArr.size()) ? rArr.at(effNameCol).toVariant().toString().trimmed() : QString();
            const QString itemUnit = (unitCol >= 0 && unitCol < rArr.size()) ? rArr.at(unitCol).toVariant().toString().trimmed() : QString();
            const double itemQty = (qtyCol >= 0 && qtyCol < rArr.size()) ? rArr.at(qtyCol).toDouble(0.0) : 0.0;
            const bool hasCostVal = (costCol >= 0 && costCol < rArr.size() && rArr.at(costCol).isDouble());
            const double itemCost = hasCostVal ? rArr.at(costCol).toDouble(0.0) : 0.0;

            if (!itemName.isEmpty()) {
                const QString aggKey = itemName.toLower() + QStringLiteral("|") + itemUnit.toLower();
                AggItem &ai = aggMap[aggKey];
                if (ai.name.isEmpty()) {
                    ai.name = itemName;
                    ai.unit = itemUnit;
                }
                ai.totalQty += itemQty;
                if (hasCostVal) {
                    ai.hasCost = true;
                    ai.totalCost += itemCost;
                }
                if (!ai.sections.contains(label)) ai.sections.append(label);

                unifiedRows.append(QJsonArray{
                    unifiedRows.size() + 1,
                    label,
                    itemName,
                    itemUnit,
                    itemQty,
                    hasCostVal ? QJsonValue(itemCost) : QJsonValue(QString())
                });
            }
        }

        if (mode != QLatin1String("single_table")) {
            sheetsOut.append(QJsonObject{
                {"name", label},
                {"title", QStringLiteral("%1 — %2").arg(title, label)},
                {"headers", shHeaders},
                {"rows", shRows}
            });
        }
    }

    if (totalRowsMerged == 0) {
        return makeError(QStringLiteral("Не удалось извлечь строки спецификаций ни из одного источника Excel."));
    }

    // Build consolidated summary sheet
    QJsonArray summaryRows;
    int pos = 1;
    bool anyCost = false;
    for (auto it = aggMap.constBegin(); it != aggMap.constEnd(); ++it) {
        if (it.value().hasCost) anyCost = true;
    }
    const int dataStartRow = title.trimmed().isEmpty() ? 2 : 3; // row 1 = title (if non-empty), next = headers
    for (auto it = aggMap.constBegin(); it != aggMap.constEnd(); ++it) {
        const AggItem &ai = it.value();
        QJsonArray row{pos++, ai.name, ai.unit, ai.totalQty};
        if (anyCost) row.append(ai.totalCost);
        row.append(ai.sections.join(QStringLiteral(", ")));
        summaryRows.append(row);
    }

    QJsonArray summaryHeaders{QStringLiteral("Поз."), QStringLiteral("Наименование"), QStringLiteral("Ед. изм."), QStringLiteral("Сумм. кол-во")};
    if (anyCost) summaryHeaders.append(QStringLiteral("Сумма"));
    summaryHeaders.append(QStringLiteral("Разделы / источники"));

    const int lastDataRow = dataStartRow + summaryRows.size() - 1;
    QJsonArray totalsRow{QString(), QStringLiteral("ИТОГО:"), QString(),
                         QStringLiteral("=SUM(D%1:D%2)").arg(dataStartRow).arg(lastDataRow)};
    if (anyCost) totalsRow.append(QStringLiteral("=SUM(E%1:E%2)").arg(dataStartRow).arg(lastDataRow));
    totalsRow.append(QStringLiteral("Позиций: %1").arg(summaryRows.size()));

    QJsonArray finalSheets;
    if (mode == QLatin1String("single_table")) {
        const int uLast = dataStartRow + unifiedRows.size() - 1;
        finalSheets.append(QJsonObject{
            {"name", QStringLiteral("Сводная")},
            {"title", title},
            {"headers", QJsonArray{QStringLiteral("№"), QStringLiteral("Раздел"), QStringLiteral("Наименование"),
                                   QStringLiteral("Ед. изм."), QStringLiteral("Кол-во"), QStringLiteral("Сумма")}},
            {"rows", unifiedRows},
            {"totals_row", QJsonArray{QString(), QString(), QStringLiteral("ИТОГО:"), QString(),
                                      QStringLiteral("=SUM(E%1:E%2)").arg(dataStartRow).arg(uLast),
                                      QStringLiteral("=SUM(F%1:F%2)").arg(dataStartRow).arg(uLast)}}
        });
    } else {
        finalSheets.append(QJsonObject{
            {"name", QStringLiteral("Сводная")},
            {"title", title},
            {"headers", summaryHeaders},
            {"rows", summaryRows},
            {"totals_row", totalsRow}
        });
        for (const QJsonValue &sv : sheetsOut) finalSheets.append(sv);
    }

    QJsonObject buildArgs = args;
    buildArgs.insert("sheets", finalSheets);
    QJsonObject res = buildExcelPro(buildArgs);
    if (!res.value("ok").toBool()) return res;

    QJsonObject rObj = res.value("result").toObject();
    rObj.insert("sources_merged", sources.size());
    rObj.insert("total_source_rows", totalRowsMerged);
    rObj.insert("unique_positions", aggMap.size());
    if (!warnings.isEmpty()) rObj.insert("warnings", warnings);
    return makeOk(rObj);
}

QString AiExcelProEngine::renderHtmlPreview(const QString &xlsxPath, bool darkTheme, int maxRows, int maxCols)
{
    QList<ParsedSheet> sheets;
    QString err;
    if (!parseXlsxWorkbook(xlsxPath, sheets, &err) || sheets.isEmpty()) {
        return QStringLiteral("<div style='color:#ef4444;'>Предпросмотр Excel недоступен: %1</div>").arg(err.toHtmlEscaped());
    }

    const QString borderCol = darkTheme ? QStringLiteral("#475569") : QStringLiteral("#cbd5e1");
    const QString thBg = darkTheme ? QStringLiteral("#1e293b") : QStringLiteral("#f1f5f9");
    const QString tdBg = darkTheme ? QStringLiteral("#0f172a") : QStringLiteral("#ffffff");
    const QString fg = darkTheme ? QStringLiteral("#e2e8f0") : QStringLiteral("#1e293b");
    const QString fColor = darkTheme ? QStringLiteral("#93c5fd") : QStringLiteral("#1d4ed8");

    QString html;
    const int sheetLim = qMin(sheets.size(), 3);
    for (int s = 0; s < sheetLim; ++s) {
        const ParsedSheet &ps = sheets.at(s);
        html += QStringLiteral("<div style='font-weight:bold; margin:6px 0 3px 0; color:%1;'>📊 Лист «%2» (%3×%4)</div>")
                    .arg(fColor, ps.name.toHtmlEscaped()).arg(ps.maxRow).arg(ps.maxCol);
        html += QStringLiteral("<table border='1' cellspacing='0' cellpadding='3' style='border-collapse:collapse; border-color:%1; color:%2; font-size:90%;'>")
                    .arg(borderCol, fg);
        const int rLim = qMin(ps.maxRow, maxRows);
        const int cLim = qMin(ps.maxCol, maxCols);
        for (int r = 1; r <= rLim; ++r) {
            html += QStringLiteral("<tr>");
            for (int c = 1; c <= cLim; ++c) {
                const auto it = ps.cells.constFind(cellKey(r, c));
                QString cellHtml;
                if (it != ps.cells.constEnd()) {
                    const ParsedCell &pc = it.value();
                    cellHtml = pc.displayText.toHtmlEscaped();
                    if (!pc.formula.isEmpty()) {
                        cellHtml += QStringLiteral(" <span style='color:%1; font-size:82%;'>[=%2]</span>")
                                        .arg(fColor, pc.formula.left(28).toHtmlEscaped());
                    }
                }
                const QString bg = (r <= 2) ? thBg : tdBg;
                html += QStringLiteral("<td style='background:%1; padding:2px 5px;'>%2</td>").arg(bg, cellHtml);
            }
            html += QStringLiteral("</tr>");
        }
        html += QStringLiteral("</table>");
        if (ps.maxRow > rLim) {
            html += QStringLiteral("<div style='color:#94a3b8; font-size:85%;'>… показаны первые %1 из %2 строк</div>").arg(rLim).arg(ps.maxRow);
        }
    }
    return html;
}

namespace {

struct WorkbookSheetRef {
    int index = 0;
    QString name;
    QString relPath; // e.g. "xl/worksheets/sheet1.xml"
};

QList<WorkbookSheetRef> loadWorkbookSheetRefs(const QString &workDir)
{
    QList<WorkbookSheetRef> out;
    QHash<QString, QString> ridToTarget;
    {
        QFile rf(workDir + QStringLiteral("/xl/_rels/workbook.xml.rels"));
        QDomDocument rdom;
        if (rf.open(QIODevice::ReadOnly) && rdom.setContent(&rf)) {
            const QDomNodeList rels = rdom.elementsByTagName(QStringLiteral("Relationship"));
            for (int i = 0; i < rels.count(); ++i) {
                const QDomElement el = rels.at(i).toElement();
                ridToTarget.insert(el.attribute(QStringLiteral("Id")), el.attribute(QStringLiteral("Target")));
            }
        }
    }
    QFile wf(workDir + QStringLiteral("/xl/workbook.xml"));
    QDomDocument wbDom;
    if (!wf.open(QIODevice::ReadOnly) || !wbDom.setContent(&wf)) return out;

    const QDomNodeList sheetNodes = wbDom.elementsByTagName(QStringLiteral("sheet"));
    for (int i = 0; i < sheetNodes.count(); ++i) {
        const QDomElement el = sheetNodes.at(i).toElement();
        QString rid = el.attribute(QStringLiteral("r:id"));
        if (rid.isEmpty()) rid = el.attribute(QStringLiteral("id"));
        QString target = ridToTarget.value(rid);
        if (target.isEmpty()) target = QStringLiteral("worksheets/sheet%1.xml").arg(i + 1);
        while (target.startsWith('/')) target.remove(0, 1);
        if (!target.startsWith(QStringLiteral("xl/"))) target = QStringLiteral("xl/") + target;
        out.append({i, el.attribute(QStringLiteral("name")), target});
    }
    return out;
}

int resolveSheetIndex(const QList<WorkbookSheetRef> &sheets, const QJsonValue &sheetSpec, int defaultIdx = 0)
{
    if (sheets.isEmpty()) return -1;
    if (sheetSpec.isUndefined() || sheetSpec.isNull()) return qBound(0, defaultIdx, sheets.size() - 1);
    if (sheetSpec.isDouble()) {
        const int idx = sheetSpec.toInt(-1);
        return (idx >= 0 && idx < sheets.size()) ? idx : -1;
    }
    const QString s = sheetSpec.toString().trimmed();
    if (s.isEmpty()) return qBound(0, defaultIdx, sheets.size() - 1);
    // Exact case-insensitive name match first
    for (int i = 0; i < sheets.size(); ++i) {
        if (sheets[i].name.compare(s, Qt::CaseInsensitive) == 0) return i;
    }
    // Numeric index fallback ("0", "1")
    bool ok = false;
    const int idx = s.toInt(&ok);
    if (ok && idx >= 0 && idx < sheets.size()) return idx;
    return -1;
}

void writeExcelCellValue(QDomDocument &dom, QDomElement &cEl, const QJsonValue &val, const QString &explicitFormula = QString())
{
    // Keep existing style attribute s="..." intact! Clear value/formula/inlineStr children.
    while (cEl.hasChildNodes()) cEl.removeChild(cEl.firstChild());

    QString formula = explicitFormula.trimmed();
    if (formula.isEmpty() && val.isString() && val.toString().trimmed().startsWith(QLatin1Char('='))) {
        formula = val.toString().trimmed();
    }
    if (!formula.isEmpty()) {
        if (formula.startsWith(QLatin1Char('='))) formula.remove(0, 1);
        cEl.removeAttribute(QStringLiteral("t"));
        QDomElement fEl = dom.createElement(QStringLiteral("f"));
        fEl.appendChild(dom.createTextNode(formula));
        cEl.appendChild(fEl);
        return;
    }

    if (val.isNull() || val.isUndefined()) {
        cEl.removeAttribute(QStringLiteral("t"));
        return;
    }
    if (val.isBool()) {
        cEl.setAttribute(QStringLiteral("t"), QStringLiteral("b"));
        QDomElement vEl = dom.createElement(QStringLiteral("v"));
        vEl.appendChild(dom.createTextNode(val.toBool() ? QStringLiteral("1") : QStringLiteral("0")));
        cEl.appendChild(vEl);
        return;
    }
    if (val.isDouble()) {
        cEl.removeAttribute(QStringLiteral("t"));
        QDomElement vEl = dom.createElement(QStringLiteral("v"));
        vEl.appendChild(dom.createTextNode(QString::number(val.toDouble(), 'g', 15)));
        cEl.appendChild(vEl);
        return;
    }

    const QString sVal = val.toVariant().toString();
    if (sVal.isEmpty()) {
        cEl.removeAttribute(QStringLiteral("t"));
        return;
    }
    // Use inlineStr so targeted edits never mutate sharedStrings.xml entries referenced by other cells/sheets
    cEl.setAttribute(QStringLiteral("t"), QStringLiteral("inlineStr"));
    QDomElement isEl = dom.createElement(QStringLiteral("is"));
    QDomElement tEl = dom.createElement(QStringLiteral("t"));
    tEl.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
    tEl.appendChild(dom.createTextNode(sVal));
    isEl.appendChild(tEl);
    cEl.appendChild(isEl);
}

QDomElement findOrCreateWorksheetRow(QDomDocument &dom, QDomElement &sheetData, int targetRow1)
{
    QDomElement insertBefore;
    for (QDomElement r = sheetData.firstChildElement(QStringLiteral("row")); !r.isNull(); r = r.nextSiblingElement(QStringLiteral("row"))) {
        const int rn = r.attribute(QStringLiteral("r")).toInt();
        if (rn == targetRow1) return r;
        if (rn > targetRow1) {
            insertBefore = r;
            break;
        }
    }
    QDomElement newRow = dom.createElement(QStringLiteral("row"));
    newRow.setAttribute(QStringLiteral("r"), QString::number(targetRow1));
    if (!insertBefore.isNull()) sheetData.insertBefore(newRow, insertBefore);
    else sheetData.appendChild(newRow);
    return newRow;
}

QDomElement findOrCreateWorksheetCell(QDomDocument &dom, QDomElement &rowEl, int row1, int col1, const QString &fallbackStyle = QString())
{
    const QString targetRef = colToLetters(col1) + QString::number(row1);
    QDomElement insertBefore;
    for (QDomElement c = rowEl.firstChildElement(QStringLiteral("c")); !c.isNull(); c = c.nextSiblingElement(QStringLiteral("c"))) {
        int r = 0, col = 0;
        if (parseCellRef(c.attribute(QStringLiteral("r")), r, col)) {
            if (col == col1) return c;
            if (col > col1) {
                insertBefore = c;
                break;
            }
        }
    }
    QDomElement newC = dom.createElement(QStringLiteral("c"));
    newC.setAttribute(QStringLiteral("r"), targetRef);
    if (!fallbackStyle.isEmpty()) newC.setAttribute(QStringLiteral("s"), fallbackStyle);
    if (!insertBefore.isNull()) rowEl.insertBefore(newC, insertBefore);
    else rowEl.appendChild(newC);
    return newC;
}

void shiftWorksheetRows(QDomDocument &dom,
                        const QString &sheetName,
                        const QStringList &sheetOrder,
                        int thresholdRow1,
                        int delta)
{
    if (delta == 0) return;
    QDomElement ws = dom.documentElement();
    QDomElement sheetData = ws.firstChildElement(QStringLiteral("sheetData"));
    if (sheetData.isNull()) return;

    // 1. Shift <row r="..."> and every child <c r="COL+ROW"> and formula refs via unified rewriter
    for (QDomElement rowEl = sheetData.firstChildElement(QStringLiteral("row")); !rowEl.isNull(); rowEl = rowEl.nextSiblingElement(QStringLiteral("row"))) {
        const int origRow = rowEl.attribute(QStringLiteral("r")).toInt();
        int r = origRow;
        const bool rowShifted = (r >= thresholdRow1);
        if (rowShifted) {
            r += delta;
            rowEl.setAttribute(QStringLiteral("r"), QString::number(r));
        }
        for (QDomElement cEl = rowEl.firstChildElement(QStringLiteral("c")); !cEl.isNull(); cEl = cEl.nextSiblingElement(QStringLiteral("c"))) {
            if (rowShifted) {
                int cr = 0, cc = 0;
                if (parseCellRef(cEl.attribute(QStringLiteral("r")), cr, cc)) {
                    cEl.setAttribute(QStringLiteral("r"), colToLetters(cc) + QString::number(r));
                }
            }
            QDomElement fEl = cEl.firstChildElement(QStringLiteral("f"));
            if (!fEl.isNull()) {
                const QString oldF = fEl.text();
                bool changed = false;
                QString unsup;
                const QString newF = AiExcelStructuralRefPlan::rewriteFormulaForRowShift(
                    oldF, sheetName, sheetName, sheetOrder, thresholdRow1, delta, origRow, false, changed, unsup);
                if (changed && unsup.isEmpty()) {
                    while (fEl.hasChildNodes()) fEl.removeChild(fEl.firstChild());
                    fEl.appendChild(dom.createTextNode(newF));
                    const QDomElement vEl = cEl.firstChildElement(QStringLiteral("v"));
                    if (!vEl.isNull()) cEl.removeChild(vEl);
                    const QString tAttr = cEl.attribute(QStringLiteral("t"));
                    if (tAttr == QLatin1String("str") || tAttr == QLatin1String("b") ||
                        tAttr == QLatin1String("e") || tAttr == QLatin1String("d")) {
                        cEl.removeAttribute(QStringLiteral("t"));
                    }
                }
                if (fEl.hasAttribute(QStringLiteral("ref"))) {
                    const QStringList parts = fEl.attribute(QStringLiteral("ref")).split(':');
                    if (parts.size() == 2) {
                        int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
                        if (parseCellRef(parts[0], r1, c1) && parseCellRef(parts[1], r2, c2)) {
                            if (r1 >= thresholdRow1) r1 = qMax(1, r1 + delta);
                            if (r2 >= thresholdRow1) r2 = qMax(r1, r2 + delta);
                            fEl.setAttribute(QStringLiteral("ref"), colToLetters(c1) + QString::number(r1) + QLatin1Char(':') + colToLetters(c2) + QString::number(r2));
                        }
                    }
                }
            }
        }
    }

    // 2. Shift <mergeCells><mergeCell ref="A5:C7"/>
    QDomElement mergeCells = ws.firstChildElement(QStringLiteral("mergeCells"));
    if (!mergeCells.isNull()) {
        QList<QDomElement> toDrop;
        int kept = 0;
        for (QDomElement mc = mergeCells.firstChildElement(QStringLiteral("mergeCell")); !mc.isNull(); mc = mc.nextSiblingElement(QStringLiteral("mergeCell"))) {
            const QStringList parts = mc.attribute(QStringLiteral("ref")).split(':');
            if (parts.size() != 2) { kept++; continue; }
            int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
            if (!parseCellRef(parts[0], r1, c1) || !parseCellRef(parts[1], r2, c2)) { kept++; continue; }
            if (delta > 0) {
                if (r1 >= thresholdRow1) r1 += delta;
                if (r2 >= thresholdRow1) r2 += delta;
            } else {
                const int delEnd = thresholdRow1 - delta - 1;
                if (r1 >= thresholdRow1 && r2 <= delEnd) {
                    toDrop.append(mc);
                    continue;
                }
                if (r1 > delEnd) r1 += delta;
                else if (r1 >= thresholdRow1) r1 = thresholdRow1;
                if (r2 > delEnd) r2 += delta;
                else if (r2 >= thresholdRow1) r2 = qMax(r1, thresholdRow1 - 1);
                if (r1 == r2 && c1 == c2) {
                    toDrop.append(mc);
                    continue;
                }
            }
            mc.setAttribute(QStringLiteral("ref"), colToLetters(c1) + QString::number(r1) + QLatin1Char(':') + colToLetters(c2) + QString::number(r2));
            kept++;
        }
        for (const QDomElement &mc : toDrop) mergeCells.removeChild(mc);
        if (kept == 0) ws.removeChild(mergeCells);
        else mergeCells.setAttribute(QStringLiteral("count"), QString::number(kept));
    }

    // 3. Shift <autoFilter ref="A1:D10"/>
    QDomElement autoFilter = ws.firstChildElement(QStringLiteral("autoFilter"));
    if (!autoFilter.isNull()) {
        const QStringList parts = autoFilter.attribute(QStringLiteral("ref")).split(':');
        if (parts.size() == 2) {
            int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
            if (parseCellRef(parts[0], r1, c1) && parseCellRef(parts[1], r2, c2)) {
                int lo = qMin(r1, r2), hi = qMax(r1, r2);
                if (delta > 0) {
                    if (lo >= thresholdRow1) lo += delta;
                    if (hi >= thresholdRow1) hi += delta;
                } else {
                    const int delEnd = thresholdRow1 - delta - 1;
                    if (lo > delEnd) lo += delta;
                    else if (lo >= thresholdRow1) lo = thresholdRow1;
                    if (hi > delEnd) hi += delta;
                    else if (hi >= thresholdRow1) hi = qMax(lo, thresholdRow1 - 1);
                }
                autoFilter.setAttribute(QStringLiteral("ref"),
                                        colToLetters(qMin(c1, c2)) + QString::number(lo) + QLatin1Char(':') +
                                        colToLetters(qMax(c1, c2)) + QString::number(hi));
            }
        }
    }

    // 4. Conditional formatting, data validation, sort ranges and their x14 extensions.
    // The same call has already succeeded on a copy in buildAndValidateFromArgs.
    AiExcelStructuralRefPlan::shiftWorksheetMetadata(dom, sheetName, sheetName, sheetOrder, thresholdRow1, delta);
}

void updateSheetDimensionAndInvalidateFormulas(QDomDocument &dom)
{
    QDomElement ws = dom.documentElement();
    QDomElement sheetData = ws.firstChildElement(QStringLiteral("sheetData"));
    if (sheetData.isNull()) return;
    int minR = INT_MAX, maxR = 0, minC = INT_MAX, maxC = 0;
    for (QDomElement rowEl = sheetData.firstChildElement(QStringLiteral("row")); !rowEl.isNull(); rowEl = rowEl.nextSiblingElement(QStringLiteral("row"))) {
        const int r = rowEl.attribute(QStringLiteral("r")).toInt();
        if (r > 0) { minR = qMin(minR, r); maxR = qMax(maxR, r); }
        for (QDomElement cEl = rowEl.firstChildElement(QStringLiteral("c")); !cEl.isNull(); cEl = cEl.nextSiblingElement(QStringLiteral("c"))) {
            int cr = 0, cc = 0;
            if (parseCellRef(cEl.attribute(QStringLiteral("r")), cr, cc)) {
                minR = qMin(minR, cr); maxR = qMax(maxR, cr);
                minC = qMin(minC, cc); maxC = qMax(maxC, cc);
            }
            QDomElement fEl = cEl.firstChildElement(QStringLiteral("f"));
            if (!fEl.isNull()) {
                QDomElement cachedV = cEl.firstChildElement(QStringLiteral("v"));
                if (!cachedV.isNull()) cEl.removeChild(cachedV);
                const QString tAttr = cEl.attribute(QStringLiteral("t"));
                if (tAttr == QLatin1String("str") || tAttr == QLatin1String("b") ||
                    tAttr == QLatin1String("e") || tAttr == QLatin1String("d")) {
                    cEl.removeAttribute(QStringLiteral("t"));
                }
            }
        }
    }
    QDomElement dimEl = ws.firstChildElement(QStringLiteral("dimension"));
    if (!dimEl.isNull() && maxR > 0 && maxC > 0) {
        dimEl.setAttribute(QStringLiteral("ref"),
                           colToLetters(minC) + QString::number(minR) + QLatin1Char(':') + colToLetters(maxC) + QString::number(maxR));
    }
}

void finalizeWorkbookRecalculation(const QString &workDir)
{
    // 1. Remove stale xl/calcChain.xml and its references in [Content_Types].xml & workbook.xml.rels
    const QString calcChainPath = workDir + QStringLiteral("/xl/calcChain.xml");
    if (QFileInfo::exists(calcChainPath)) {
        QFile::remove(calcChainPath);
    }
    {
        const QString ctPath = workDir + QStringLiteral("/[Content_Types].xml");
        QDomDocument ctDom;
        QFile f(ctPath);
        if (f.open(QIODevice::ReadOnly) && ctDom.setContent(&f)) {
            f.close();
            bool changed = false;
            const QDomNodeList ovs = ctDom.elementsByTagName(QStringLiteral("Override"));
            QList<QDomNode> drop;
            for (int i = 0; i < ovs.count(); ++i) {
                if (ovs.at(i).toElement().attribute(QStringLiteral("PartName")).compare(QStringLiteral("/xl/calcChain.xml"), Qt::CaseInsensitive) == 0) {
                    drop.append(ovs.at(i));
                }
            }
            for (const QDomNode &n : drop) { n.parentNode().removeChild(n); changed = true; }
            if (changed && f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(ctDom.toByteArray(-1));
            }
        }
    }
    {
        const QString relsPath = workDir + QStringLiteral("/xl/_rels/workbook.xml.rels");
        QDomDocument rDom;
        QFile f(relsPath);
        if (f.open(QIODevice::ReadOnly) && AiOoxmlPackage::setDomContentPreserveSpaces(rDom, &f)) {
            f.close();
            bool changed = false;
            const QDomNodeList rels = rDom.elementsByTagName(QStringLiteral("Relationship"));
            QList<QDomNode> drop;
            for (int i = 0; i < rels.count(); ++i) {
                const QString tgt = rels.at(i).toElement().attribute(QStringLiteral("Target")).toLower();
                if (tgt.endsWith(QStringLiteral("calcchain.xml"))) drop.append(rels.at(i));
            }
            for (const QDomNode &n : drop) { n.parentNode().removeChild(n); changed = true; }
            if (changed && f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(rDom.toByteArray(-1));
            }
        }
    }

    // 2. Ensure <calcPr fullCalcOnLoad="1"/> in xl/workbook.xml
    const QString wbPath = workDir + QStringLiteral("/xl/workbook.xml");
    QDomDocument wbDom;
    QFile wf(wbPath);
    if (wf.open(QIODevice::ReadOnly) && wbDom.setContent(&wf)) {
        wf.close();
        QDomElement root = wbDom.documentElement();
        if (!root.isNull()) {
            QDomElement calcPr = root.firstChildElement(QStringLiteral("calcPr"));
            if (calcPr.isNull()) {
                calcPr = wbDom.createElement(QStringLiteral("calcPr"));
                calcPr.setAttribute(QStringLiteral("calcId"), QStringLiteral("191029"));
                root.appendChild(calcPr);
            }
            calcPr.setAttribute(QStringLiteral("fullCalcOnLoad"), QStringLiteral("1"));
            if (wf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                wf.write(wbDom.toByteArray(-1));
            }
        }
    }
}

} // namespace

void AiExcelProEngine::applyAdvancedEditsToWorkDir(const QString &workDir,
                                                   const QJsonObject &args,
                                                   ExcelEditStats &statsOut)
{
    const QList<WorkbookSheetRef> sheets = loadWorkbookSheetRefs(workDir);
    if (sheets.isEmpty()) {
        statsOut.warnings.append(QStringLiteral("Не удалось загрузить список листов из xl/workbook.xml."));
        return;
    }
    QStringList sheetNamesList;
    for (const auto &sh : sheets) sheetNamesList.append(QStringLiteral("\"%1\" (индекс %2)").arg(sh.name).arg(sh.index));
    const QString availableSheetsHint = sheetNamesList.join(QStringLiteral(", "));

    // Cache loaded worksheet DOMs so multiple operations on the same sheet apply cleanly in one save pass
    QHash<int, QDomDocument> loadedSheets;
    QSet<int> dirtySheets;

    auto ensureSheetLoaded = [&](int sIdx) -> QDomDocument* {
        if (sIdx < 0 || sIdx >= sheets.size()) return nullptr;
        auto it = loadedSheets.find(sIdx);
        if (it != loadedSheets.end()) return &it.value();
        const QString fullPath = workDir + QLatin1Char('/') + sheets[sIdx].relPath;
        QFile f(fullPath);
        QDomDocument dom;
        if (!f.open(QIODevice::ReadOnly) || !AiOoxmlPackage::setDomContentPreserveSpaces(dom, &f)) {
            statsOut.warnings.append(QStringLiteral("Не удалось прочитать лист «%1» (%2).").arg(sheets[sIdx].name, sheets[sIdx].relPath));
            return nullptr;
        }
        return &loadedSheets.insert(sIdx, dom).value();
    };

    // Load sharedStrings table (read-only lookup for sheet-scoped replacements)
    QStringList sharedStrings;
    {
        QFile sf(workDir + QStringLiteral("/xl/sharedStrings.xml"));
        QDomDocument sdom;
        if (sf.open(QIODevice::ReadOnly) && AiOoxmlPackage::setDomContentPreserveSpaces(sdom, &sf)) {
            const QDomNodeList sis = sdom.elementsByTagName(QStringLiteral("si"));
            sharedStrings.reserve(sis.count());
            for (int i = 0; i < sis.count(); ++i) {
                QString txt;
                const QDomNodeList ts = sis.at(i).toElement().elementsByTagName(QStringLiteral("t"));
                for (int j = 0; j < ts.count(); ++j) txt += ts.at(j).toElement().text();
                sharedStrings.append(txt);
            }
        }
    }

    // 1. Single-pass text replacements (optional sheet scope; if sheet omitted -> all sheets + sharedStrings.xml)
    const QJsonObject replacements = args.value("replacements").toObject();
    if (!replacements.isEmpty()) {
        QStringList keys;
        for (auto it = replacements.constBegin(); it != replacements.constEnd(); ++it) {
            if (!it.key().isEmpty()) keys.append(it.key());
        }
        if (!keys.isEmpty()) {
            std::sort(keys.begin(), keys.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
            QStringList escaped;
            for (const QString &k : keys) escaped.append(QRegularExpression::escape(k));
            const QRegularExpression singlePassRe(escaped.join(QLatin1Char('|')));

            auto singlePassReplace = [&](const QString &src, int &hits) -> QString {
                hits = 0;
                QString out;
                out.reserve(src.size() + 16);
                int lastPos = 0;
                auto it = singlePassRe.globalMatch(src);
                while (it.hasNext()) {
                    const auto m = it.next();
                    out.append(src.mid(lastPos, m.capturedStart() - lastPos));
                    out.append(replacements.value(m.captured(0)).toVariant().toString());
                    lastPos = m.capturedEnd();
                    ++hits;
                }
                if (hits == 0) return src;
                out.append(src.mid(lastPos));
                return out;
            };

            const bool hasSheetScope = args.contains("sheet") && !args.value("sheet").isNull() &&
                                       !(args.value("sheet").isString() && args.value("sheet").toString().trimmed().isEmpty());
            if (hasSheetScope) {
                const int targetIdx = resolveSheetIndex(sheets, args.value("sheet"), -1);
                if (targetIdx < 0) {
                    statsOut.warnings.append(QStringLiteral("replacements: лист «%1» не найден. Доступные листы: %2.")
                                                 .arg(args.value("sheet").toVariant().toString(), availableSheetsHint));
                } else if (QDomDocument *dom = ensureSheetLoaded(targetIdx)) {
                    QDomElement sheetData = dom->documentElement().firstChildElement(QStringLiteral("sheetData"));
                    for (QDomElement rowEl = sheetData.firstChildElement(QStringLiteral("row")); !rowEl.isNull(); rowEl = rowEl.nextSiblingElement(QStringLiteral("row"))) {
                        for (QDomElement cEl = rowEl.firstChildElement(QStringLiteral("c")); !cEl.isNull(); cEl = cEl.nextSiblingElement(QStringLiteral("c"))) {
                            const QString tAttr = cEl.attribute(QStringLiteral("t"));
                            if (tAttr == QStringLiteral("s")) {
                                const int ssIdx = cEl.firstChildElement(QStringLiteral("v")).text().toInt();
                                if (ssIdx >= 0 && ssIdx < sharedStrings.size()) {
                                    int hits = 0;
                                    const QString upd = singlePassReplace(sharedStrings[ssIdx], hits);
                                    if (hits > 0 && upd != sharedStrings[ssIdx]) {
                                        writeExcelCellValue(*dom, cEl, upd);
                                        statsOut.replacementsApplied += hits;
                                        dirtySheets.insert(targetIdx);
                                    }
                                }
                            } else if (tAttr == QStringLiteral("inlineStr")) {
                                const QDomNodeList tNodes = cEl.elementsByTagName(QStringLiteral("t"));
                                for (int k = 0; k < tNodes.count(); ++k) {
                                    QDomElement t = tNodes.at(k).toElement();
                                    int hits = 0;
                                    const QString upd = singlePassReplace(t.text(), hits);
                                    if (hits > 0 && upd != t.text()) {
                                        t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                                        while (t.hasChildNodes()) t.removeChild(t.firstChild());
                                        t.appendChild(dom->createTextNode(upd));
                                        statsOut.replacementsApplied += hits;
                                        dirtySheets.insert(targetIdx);
                                    }
                                }
                            }
                        }
                    }
                }
            } else {
                // Workbook-wide single-pass replacement across sharedStrings.xml and inlineStr in sheets
                const QString ssPath = workDir + QStringLiteral("/xl/sharedStrings.xml");
                if (QFileInfo::exists(ssPath)) {
                    QFile f(ssPath);
                    QDomDocument sdom;
                    if (f.open(QIODevice::ReadOnly) && AiOoxmlPackage::setDomContentPreserveSpaces(sdom, &f)) {
                        f.close();
                        bool modified = false;
                        const QDomNodeList tNodes = sdom.elementsByTagName(QStringLiteral("t"));
                        for (int i = 0; i < tNodes.count(); ++i) {
                            QDomElement t = tNodes.at(i).toElement();
                            int hits = 0;
                            const QString upd = singlePassReplace(t.text(), hits);
                            if (hits > 0 && upd != t.text()) {
                                t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                                while (t.hasChildNodes()) t.removeChild(t.firstChild());
                                t.appendChild(sdom.createTextNode(upd));
                                statsOut.replacementsApplied += hits;
                                modified = true;
                            }
                        }
                        if (modified && f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                            f.write(sdom.toByteArray(-1));
                            for (int i = 0; i < sheets.size(); ++i) {
                                ensureSheetLoaded(i);
                                dirtySheets.insert(i);
                            }
                        }
                    }
                }
                for (int sIdx = 0; sIdx < sheets.size(); ++sIdx) {
                    if (QDomDocument *dom = ensureSheetLoaded(sIdx)) {
                        const QDomNodeList tNodes = dom->elementsByTagName(QStringLiteral("t"));
                        for (int k = 0; k < tNodes.count(); ++k) {
                            QDomElement t = tNodes.at(k).toElement();
                            int hits = 0;
                            const QString upd = singlePassReplace(t.text(), hits);
                            if (hits > 0 && upd != t.text()) {
                                t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                                while (t.hasChildNodes()) t.removeChild(t.firstChild());
                                t.appendChild(dom->createTextNode(upd));
                                statsOut.replacementsApplied += hits;
                                dirtySheets.insert(sIdx);
                            }
                        }
                    }
                }
            }
        }
    }

    auto asArrayOrSingleObject = [](const QJsonValue &v) -> QJsonArray {
        if (v.isArray()) return v.toArray();
        if (v.isObject() && !v.toObject().isEmpty()) return QJsonArray{v};
        return {};
    };

    // Pre-flight validation of unified structural reference plan (XLS-02)
    AiExcelStructuralRefPlan structPlan;
    QString structPlanErr;
    if (!AiExcelStructuralRefPlan::buildAndValidateFromArgs(workDir, args, structPlan, &structPlanErr)) {
        statsOut.warnings.append(structPlanErr);
        return;
    }

    QSet<int> expandedSharedSheetIdx;
    auto ensureSharedExpandedIfNeeded = [&](int sIdx, QDomDocument &dom) -> bool {
        if (expandedSharedSheetIdx.contains(sIdx)) return true;
        if (!structPlan.sheetsNeedingSharedExpand.contains(sheets[sIdx].name)) return true;
        int expCnt = 0;
        QString expErr;
        if (!AiExcelStructuralRefPlan::expandSharedFormulasInWorksheet(dom, sheets[sIdx].name, &expCnt, &expErr)) {
            statsOut.warnings.append(expErr);
            return false;
        }
        expandedSharedSheetIdx.insert(sIdx);
        return true;
    };

    // 2. Delete rows: [{sheet?, start_row, count?}] or [{sheet?, rows: [5, 7]}]
    const QJsonArray deleteRowsArr = asArrayOrSingleObject(args.value("delete_rows"));
    for (const QJsonValue &dv : deleteRowsArr) {
        const QJsonObject dobj = dv.toObject();
        const int sIdx = resolveSheetIndex(sheets, dobj.contains("sheet") ? dobj.value("sheet") : args.value("sheet"), 0);
        if (sIdx < 0) {
            statsOut.warnings.append(QStringLiteral("delete_rows: лист не найден. Доступные листы: %1.").arg(availableSheetsHint));
            continue;
        }
        QDomDocument *dom = ensureSheetLoaded(sIdx);
        if (!dom) continue;
        if (!ensureSharedExpandedIfNeeded(sIdx, *dom)) continue;
        QDomElement sheetData = dom->documentElement().firstChildElement(QStringLiteral("sheetData"));
        if (sheetData.isNull()) continue;

        QSet<int> toDelete;
        if (dobj.contains("rows") && dobj.value("rows").isArray()) {
            for (const QJsonValue &rv : dobj.value("rows").toArray()) {
                const int r = rv.toInt(0);
                if (r > 0) toDelete.insert(r);
            }
        } else {
            const int startRow = dobj.value("start_row").toInt(dobj.value("row").toInt(0));
            const int count = qBound(1, dobj.value("count").toInt(1), 5000);
            if (startRow > 0) {
                for (int r = startRow; r < startRow + count; ++r) toDelete.insert(r);
            }
        }
        if (toDelete.isEmpty()) continue;

        QList<int> sortedDesc = toDelete.values();
        std::sort(sortedDesc.begin(), sortedDesc.end(), std::greater<int>());
        for (int delRow : sortedDesc) {
            // Remove matching <row r="delRow"> if present
            for (QDomElement rEl = sheetData.firstChildElement(QStringLiteral("row")); !rEl.isNull(); rEl = rEl.nextSiblingElement(QStringLiteral("row"))) {
                if (rEl.attribute(QStringLiteral("r")).toInt() == delRow) {
                    sheetData.removeChild(rEl);
                    break;
                }
            }
            shiftWorksheetRows(*dom, sheets[sIdx].name, structPlan.sheetOrder, delRow, -1);
            statsOut.rowsDeleted++;
            dirtySheets.insert(sIdx);
        }
    }

    // 3. Insert rows: [{sheet?, before_row?: 5 (1-based; <=0 = append), rows: [[v1, v2, ...], ...]}]
    const QJsonArray insertRowsArr = asArrayOrSingleObject(args.value("insert_rows"));
    for (const QJsonValue &iv : insertRowsArr) {
        const QJsonObject iobj = iv.toObject();
        const int sIdx = resolveSheetIndex(sheets, iobj.contains("sheet") ? iobj.value("sheet") : args.value("sheet"), 0);
        if (sIdx < 0) {
            statsOut.warnings.append(QStringLiteral("insert_rows: лист не найден. Доступные листы: %1.").arg(availableSheetsHint));
            continue;
        }
        QJsonArray rowsData = iobj.value("rows").toArray();
        if (rowsData.isEmpty()) {
            for (const char *altKey : {"values", "row", "cells", "data"}) {
                const QJsonValue altVal = iobj.value(QLatin1String(altKey));
                if (altVal.isArray() && !altVal.toArray().isEmpty()) {
                    rowsData = altVal.toArray();
                    break;
                }
            }
        }
        if (rowsData.isEmpty()) {
            statsOut.warnings.append(QStringLiteral(
                "insert_rows: не переданы значения вставляемых строк (массив \"rows\"). "
                "Ожидаемый формат: {\"sheet\": \"ИмяЛиста\", \"before_row\": 5, \"rows\": [[значение1, значение2, ...]]}."));
            continue;
        }
        if (!rowsData.at(0).isArray()) rowsData = QJsonArray{QJsonValue(rowsData)};

        QDomDocument *dom = ensureSheetLoaded(sIdx);
        if (!dom) continue;
        if (!ensureSharedExpandedIfNeeded(sIdx, *dom)) continue;
        QDomElement sheetData = dom->documentElement().firstChildElement(QStringLiteral("sheetData"));
        if (sheetData.isNull()) {
            sheetData = dom->createElement(QStringLiteral("sheetData"));
            dom->documentElement().appendChild(sheetData);
        }

        int maxExistingRow = 0;
        QDomElement templateRowEl;
        int beforeRowReq = iobj.value("before_row").toInt(0);
        if (beforeRowReq <= 0) {
            for (const char *altRowKey : {"before_row_id", "before", "row_index", "at_row", "row_number"}) {
                const int v = iobj.value(QLatin1String(altRowKey)).toInt(0);
                if (v > 0) {
                    beforeRowReq = v;
                    break;
                }
            }
        }
        for (QDomElement rEl = sheetData.firstChildElement(QStringLiteral("row")); !rEl.isNull(); rEl = rEl.nextSiblingElement(QStringLiteral("row"))) {
            const int rn = rEl.attribute(QStringLiteral("r")).toInt();
            maxExistingRow = qMax(maxExistingRow, rn);
            if (beforeRowReq > 0 && rn == beforeRowReq) templateRowEl = rEl;
            else if (templateRowEl.isNull() || (beforeRowReq <= 0 && rn == maxExistingRow) || (beforeRowReq > 0 && rn == beforeRowReq - 1)) {
                templateRowEl = rEl;
            }
        }

        // Capture column style map & row height from template row before shifting
        QHash<int, QString> colStyleMap;
        QString tmplHt, tmplCustomHt;
        if (!templateRowEl.isNull()) {
            tmplHt = templateRowEl.attribute(QStringLiteral("ht"));
            tmplCustomHt = templateRowEl.attribute(QStringLiteral("customHeight"));
            for (QDomElement cEl = templateRowEl.firstChildElement(QStringLiteral("c")); !cEl.isNull(); cEl = cEl.nextSiblingElement(QStringLiteral("c"))) {
                int cr = 0, cc = 0;
                if (parseCellRef(cEl.attribute(QStringLiteral("r")), cr, cc) && cEl.hasAttribute(QStringLiteral("s"))) {
                    colStyleMap.insert(cc, cEl.attribute(QStringLiteral("s")));
                }
            }
        }

        const int insertAtRow1 = (beforeRowReq > 0) ? beforeRowReq : (maxExistingRow + 1);
        const int nInsert = rowsData.size();
        if (beforeRowReq > 0 && beforeRowReq <= maxExistingRow) {
            shiftWorksheetRows(*dom, sheets[sIdx].name, structPlan.sheetOrder, insertAtRow1, nInsert);
        }

        for (int ri = 0; ri < nInsert; ++ri) {
            const int curRow1 = insertAtRow1 + ri;
            QDomElement rowEl = findOrCreateWorksheetRow(*dom, sheetData, curRow1);
            if (!tmplHt.isEmpty()) rowEl.setAttribute(QStringLiteral("ht"), tmplHt);
            if (!tmplCustomHt.isEmpty()) rowEl.setAttribute(QStringLiteral("customHeight"), tmplCustomHt);
            const QJsonArray cells = rowsData.at(ri).toArray();
            for (int ci = 0; ci < cells.size(); ++ci) {
                const int col1 = ci + 1;
                QDomElement cEl = findOrCreateWorksheetCell(*dom, rowEl, curRow1, col1, colStyleMap.value(col1));
                writeExcelCellValue(*dom, cEl, cells.at(ci));
            }
            statsOut.rowsInserted++;
        }
        dirtySheets.insert(sIdx);
    }

    // 3b. Flush dirty sheets and apply cross-sheet, chart & definedName updates from the unified plan
    bool structuralDependentsApplied = false;
    if (!structPlan.ops.isEmpty()) {
        if (!dirtySheets.isEmpty()) {
            QList<int> sortedDirty = dirtySheets.values();
            std::sort(sortedDirty.begin(), sortedDirty.end());
            for (int sIdx : sortedDirty) {
                auto it = loadedSheets.find(sIdx);
                if (it == loadedSheets.end()) continue;
                updateSheetDimensionAndInvalidateFormulas(it.value());
                const QString fullPath = workDir + QLatin1Char('/') + sheets[sIdx].relPath;
                QFile f(fullPath);
                if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    f.write(it.value().toByteArray(-1));
                }
                if (!statsOut.editedSheets.contains(sheets[sIdx].name)) {
                    statsOut.editedSheets.append(sheets[sIdx].name);
                }
            }
            loadedSheets.clear();
            dirtySheets.clear();
        }
        AiExcelStructuralRefStats refStats;
        QString depErr;
        if (!AiExcelStructuralRefPlan::applyExternalDependents(workDir, structPlan, refStats, &depErr)) {
            statsOut.warnings.append(QStringLiteral("Ошибка обновления зависимых ссылок: %1").arg(depErr));
        } else {
            structuralDependentsApplied = true;
            for (const QString &sn : refStats.touchedSheets) {
                if (!statsOut.editedSheets.contains(sn)) statsOut.editedSheets.append(sn);
            }
        }
    }

    // 4. Targeted cell edits: [{sheet?, cell: "B5"|"Sheet2!B5", row?, col?, value?, formula?}]
    const QJsonArray editCellsArr = asArrayOrSingleObject(args.value("edit_cells"));
    for (const QJsonValue &cv : editCellsArr) {
        const QJsonObject cobj = cv.toObject();
        QString cellStr = cobj.value("cell").toString().trimmed();
        QJsonValue sheetSpec = cobj.contains("sheet") ? cobj.value("sheet") : args.value("sheet");

        // Support "SheetName!B5" syntax directly in cell
        const int bangPos = cellStr.lastIndexOf(QLatin1Char('!'));
        if (bangPos > 0) {
            QString shPart = cellStr.left(bangPos).trimmed();
            if (shPart.startsWith(QLatin1Char('\'')) && shPart.endsWith(QLatin1Char('\'')) && shPart.size() >= 2) {
                shPart = shPart.mid(1, shPart.size() - 2).replace(QStringLiteral("''"), QStringLiteral("'"));
            }
            sheetSpec = shPart;
            cellStr = cellStr.mid(bangPos + 1).trimmed();
        }

        int row1 = cobj.value("row").toInt(0);
        int col1 = cobj.value("col").toInt(0);
        if (!cellStr.isEmpty()) {
            if (!parseCellRef(cellStr, row1, col1)) {
                statsOut.warnings.append(QStringLiteral("edit_cells: некорректный адрес ячейки «%1».").arg(cellStr));
                continue;
            }
        }
        if (row1 <= 0 || col1 <= 0) {
            statsOut.warnings.append(QStringLiteral("edit_cells: укажите cell (например 'B5') или row/col >= 1."));
            continue;
        }

        const int sIdx = resolveSheetIndex(sheets, sheetSpec, 0);
        if (sIdx < 0) {
            statsOut.warnings.append(QStringLiteral("edit_cells: лист «%1» не найден. Доступные листы: %2.")
                                         .arg(sheetSpec.toVariant().toString(), availableSheetsHint));
            continue;
        }
        QDomDocument *dom = ensureSheetLoaded(sIdx);
        if (!dom) continue;
        QDomElement sheetData = dom->documentElement().firstChildElement(QStringLiteral("sheetData"));
        if (sheetData.isNull()) {
            sheetData = dom->createElement(QStringLiteral("sheetData"));
            dom->documentElement().appendChild(sheetData);
        }

        // Borrow style from row above if creating a brand-new cell
        QString fallbackStyle;
        if (row1 > 1) {
            const QString prevRef = colToLetters(col1) + QString::number(row1 - 1);
            for (QDomElement rEl = sheetData.firstChildElement(QStringLiteral("row")); !rEl.isNull(); rEl = rEl.nextSiblingElement(QStringLiteral("row"))) {
                if (rEl.attribute(QStringLiteral("r")).toInt() == row1 - 1) {
                    for (QDomElement cEl = rEl.firstChildElement(QStringLiteral("c")); !cEl.isNull(); cEl = cEl.nextSiblingElement(QStringLiteral("c"))) {
                        if (cEl.attribute(QStringLiteral("r")).compare(prevRef, Qt::CaseInsensitive) == 0) {
                            fallbackStyle = cEl.attribute(QStringLiteral("s"));
                            break;
                        }
                    }
                    break;
                }
            }
        }

        QDomElement rowEl = findOrCreateWorksheetRow(*dom, sheetData, row1);
        QDomElement cEl = findOrCreateWorksheetCell(*dom, rowEl, row1, col1, fallbackStyle);
        writeExcelCellValue(*dom, cEl, cobj.value("value"), cobj.value("formula").toString());
        statsOut.cellsEdited++;
        dirtySheets.insert(sIdx);
    }

    // 5. Save dirty worksheets (invalidating formula cached <v> + updating <dimension>) & finalize workbook recalc
    if (!dirtySheets.isEmpty() || structuralDependentsApplied) {
        QList<int> sortedDirty = dirtySheets.values();
        std::sort(sortedDirty.begin(), sortedDirty.end());
        for (int sIdx : sortedDirty) {
            auto it = loadedSheets.find(sIdx);
            if (it == loadedSheets.end()) continue;
            updateSheetDimensionAndInvalidateFormulas(it.value());
            const QString fullPath = workDir + QLatin1Char('/') + sheets[sIdx].relPath;
            QFile f(fullPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(it.value().toByteArray(-1));
            }
            if (!statsOut.editedSheets.contains(sheets[sIdx].name)) {
                statsOut.editedSheets.append(sheets[sIdx].name);
            }
        }
        finalizeWorkbookRecalculation(workDir);
    }
}
