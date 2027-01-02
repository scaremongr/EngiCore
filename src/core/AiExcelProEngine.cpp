#include "AiExcelProEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "documents/AiOoxmlPackage.h"
#include "AiCadOfficeEngine.h"
#include "AiOoxmlArchive.h"
#include "AiToolCancellation.h"
#include "documents/AiExcelCellText.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiExcelSpecReader.h"
#include "documents/AiExcelWorkbookModel.h"

#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QUuid>
#include <QtMath>
#include <algorithm>
#include <climits>
#include <cmath>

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
    bool isDate = false; // shown as a date or time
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

/// `problemsOut` receives what the file lacks: sheets without data, cells whose text is not in the text table. Without it such a
/// file is an error, because a comparison with it would show false differences.
bool parseXlsxWorkbook(const QString &inputPath, QList<ParsedSheet> &sheetsOut, QString *errOut, QStringList *problemsOut = nullptr)
{
    QStringList problems;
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
        if (!AiOoxmlPackage::setDomContent(dom, bytes)) return true;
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
    if (!AiExcelWorkbookModel::parseSpreadsheetXml(wbBytes, wbDom, &zipErr)) {
        if (errOut) *errOut = QStringLiteral("Ошибка разбора xl/workbook.xml. %1").arg(zipErr);
        return false;
    }
    if (wbDom.elementsByTagName(QStringLiteral("sheet")).isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В файле «%1» нет ни одного листа Excel: файл повреждён или это документ другого типа.").arg(QFileInfo(inputPath).fileName());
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

    // Styles that show a number as a date
    QSet<int> dateStyles;
    QByteArray stylesBytes;
    QDomDocument stylesDom;
    const QString stylesPart = partByType.value(QStringLiteral("styles"));
    if (archive.hasPart(stylesPart) && archive.readPart(stylesPart, stylesBytes, nullptr) && AiExcelWorkbookModel::parseSpreadsheetXml(stylesBytes, stylesDom)) {
        QSet<int> dateFormats;
        for (int i : {14, 15, 16, 17, 18, 19, 20, 21, 22, 45, 46, 47}) dateFormats.insert(i);
        const QDomElement root = stylesDom.documentElement();
        static const QRegularExpression notCode(QStringLiteral("\"[^\"]*\"|\\[[^\\]]*\\]|\\\\.|_.|General|Основной"), QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression dateCode(QStringLiteral("[dmyhsдмгч]"), QRegularExpression::CaseInsensitiveOption);
        for (QDomElement f = root.firstChildElement(QStringLiteral("numFmts")).firstChildElement(QStringLiteral("numFmt")); !f.isNull(); f = f.nextSiblingElement(QStringLiteral("numFmt"))) {
            if (f.attribute(QStringLiteral("formatCode")).remove(notCode).contains(dateCode)) dateFormats.insert(f.attribute(QStringLiteral("numFmtId")).toInt());
        }
        int i = 0;
        for (QDomElement xf = root.firstChildElement(QStringLiteral("cellXfs")).firstChildElement(QStringLiteral("xf")); !xf.isNull(); xf = xf.nextSiblingElement(QStringLiteral("xf")), ++i) {
            if (dateFormats.contains(xf.attribute(QStringLiteral("numFmtId")).toInt())) dateStyles.insert(i);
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
        if (!archive.hasPart(ps.relTarget)) {
            problems << QStringLiteral("Лист «%1» не прочитан: в файле нет его данных (%2).").arg(ps.name, ps.relTarget);
            continue;
        }
        int lostTexts = 0;
        int badRefs = 0;
        QByteArray wsBytes;
        if (!archive.readPart(ps.relTarget, wsBytes, &zipErr)) {
            if (errOut) *errOut = zipErr;
            return false;
        }
        QDomDocument sDom;
        if (!AiExcelWorkbookModel::parseSpreadsheetXml(wsBytes, sDom, &zipErr)) {
            if (errOut) *errOut = QStringLiteral("Лист «%1» (%2) повреждён и не прочитан. %3").arg(ps.name, ps.relTarget, zipErr);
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
            if (rowNum > ps.maxRow && rowNum <= 1048576) ps.maxRow = rowNum;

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
                if (pc.row < 1 || pc.row > 1048576 || pc.col < 1 || pc.col > 16384) {
                    ++badRefs;
                    continue;
                }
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
                    const bool found = okIdx && sIdx >= 0 && sIdx < sharedStrings.size();
                    if (found) pc.displayText = sharedStrings.at(sIdx);
                    else if (!vEl.isNull()) ++lostTexts;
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
                    pc.isDate = true;
                } else if (pc.type == QLatin1String("str")) {
                    pc.displayText = pc.rawValue; // text, even when it reads like a number
                } else {
                    pc.displayText = pc.rawValue;
                    bool okNum = false;
                    const double num = pc.rawValue.trimmed().toDouble(&okNum);
                    if (okNum && !pc.rawValue.trimmed().isEmpty()) {
                        pc.hasNumeric = true;
                        pc.numericValue = num;
                        pc.isDate = dateStyles.contains(cEl.attribute(QStringLiteral("s")).toInt());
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
        if (badRefs > 0) {
            problems << QStringLiteral("Лист «%1»: %2 ячеек с адресом за пределами листа Excel не прочитаны.").arg(ps.name).arg(badRefs);
        }
        if (lostTexts > 0) {
            problems << QStringLiteral("Лист «%1»: текст %2 ячеек не прочитан, в файле повреждена или отсутствует таблица текстов (%3).")
                            .arg(ps.name).arg(lostTexts).arg(ssPart);
        }
    }
    if (problemsOut) {
        *problemsOut = problems;
    } else if (!problems.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Файл «%1» повреждён. %2").arg(QFileInfo(inputPath).fileName(), problems.mid(0, 3).join(QLatin1Char(' ')));
        return false;
    }
    return true;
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
    QStringList damaged;
    if (!parseXlsxWorkbook(filePath, sheets, &err, &damaged)) {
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

    QJsonObject out{
        {"file_path", filePath},
        {"file_name", QFileInfo(filePath).fileName()},
        {"sheet_count", sheets.size()},
        {"hidden_sheet_count", hiddenSheetCount},
        {"total_formulas", totalFormulas},
        {"total_error_cells", totalErrors},
        {"sheets", sheetsArr}
    };
    if (!damaged.isEmpty()) out.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(damaged));
    return makeOk(out);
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
            cs.isDate = pc.isDate;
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

QJsonObject AiExcelProEngine::auditExcelFormulas(const QJsonObject &args)
{
    const QString filePath = args.value("file_path").toString().trimmed();
    if (filePath.isEmpty()) {
        return makeError(QStringLiteral("Не указан file_path или plot_id документа Excel."));
    }

    QList<ParsedSheet> sheets;
    QString err;
    QStringList damaged;
    if (!parseXlsxWorkbook(filePath, sheets, &err, &damaged)) {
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

        // Filled cells by row and by column: a sheet may name a million rows and hold three cells.
        QHash<int, QList<ParsedCell>> rowCells;
        QMap<int, QMap<int, const ParsedCell *>> columns;
        for (auto it = ps.cells.constBegin(); it != ps.cells.constEnd(); ++it) {
            rowCells[it.value().row].append(it.value());
            columns[it.value().col].insert(it.value().row, &it.value());
        }

        // Check 1: Hidden rows containing numeric data
        int hiddenDataRows = 0;
        for (int hr : ps.hiddenRows) {
            for (const ParsedCell &pc : rowCells.value(hr)) {
                if (pc.hasNumeric) {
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
        QMap<int, QMap<int, QString>> rowTexts;
        for (auto it = ps.cells.constBegin(); it != ps.cells.constEnd(); ++it) {
            const ParsedCell &pc = it.value();
            if (!pc.hasNumeric && !pc.displayText.trimmed().isEmpty()) {
                rowTexts[pc.row].insert(pc.col, pc.displayText);
            }
        }
        // The label is one of the first two texts of the row; "Всего" in a remark is not a label.
        QSet<int> totalsRows;
        for (auto it = rowTexts.constBegin(); it != rowTexts.constEnd(); ++it) {
            const QStringList texts = it.value().values().mid(0, 2);
            for (const QString &t : texts) if (AiExcelSpecReader::isTotalLabel(t)) totalsRows.insert(it.key());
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
                    if (AiToolCancellation::isCancelled()) return makeError(QStringLiteral("Проверка формул остановлена пользователем."));
                    for (auto colIt = columns.lowerBound(minC); colIt != columns.end() && colIt.key() <= maxC; ++colIt) {
                        for (auto cit = colIt.value().lowerBound(minR); cit != colIt.value().end() && cit.key() <= maxR; ++cit) {
                            if (cit.value()->hasNumeric) {
                                computed += cit.value()->numericValue;
                            } else if (!cit.value()->formula.isEmpty()) {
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
                            !totalsRows.contains(missedRow)) {
                            addIssue(QStringLiteral("warning"), QStringLiteral("sum_range_missed_row"), ps.name, pc.ref,
                                     QStringLiteral("Формула =%1 в %2 не захватывает строку %3 (ячейка %4 = %5) прямо перед итогом!")
                                         .arg(pc.formula, pc.ref).arg(missedRow).arg(mit.value().ref).arg(mit.value().displayText));
                        }
                    }
                }
            }
        }

        // Check 3: Hardcoded numbers in ИТОГО / ВСЕГО / НДС rows (classic expertise rejection cause!)
        QList<int> sortedTotals = totalsRows.values();
        std::sort(sortedTotals.begin(), sortedTotals.end());
        for (int r : sortedTotals) {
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

        // Check 4: a formula or a number that breaks the pattern of its column
        for (auto colIt = columns.constBegin(); colIt != columns.constEnd(); ++colIt) {
            const int c = colIt.key();
            if (AiToolCancellation::isCancelled()) return makeError(QStringLiteral("Проверка формул остановлена пользователем."));
            QHash<QString, int> patternCounts;
            QMap<int, QString> patterns; // row -> formula with relative addresses
            for (auto it = colIt.value().constBegin(); it != colIt.value().constEnd(); ++it) {
                const int r = it.key();
                if (it.value()->formula.isEmpty() || totalsRows.contains(r)) continue;
                const QString &formula = it.value()->formula;
                const auto sm = sumRangeRe.match(formula);
                const bool subtotal = formula.startsWith(QLatin1String("SUBTOTAL("), Qt::CaseInsensitive) ||
                    (sm.hasMatch() && lettersToCol(sm.captured(1)) == c && !formula.contains(QLatin1Char('$')));
                if (subtotal) continue;
                const QString pat = AiExcelWorkbookModel::relativeFormula(formula, r, c);
                patternCounts[pat] += 1;
                patterns.insert(r, pat);
            }
            if (patterns.size() < 3) continue;
            const QList<int> formulaRows = patterns.keys();
            int dominantCnt = 0;
            for (int count : patternCounts) dominantCnt = qMax(dominantCnt, count);
            if (dominantCnt < 3) continue;
            int sampleRow = 0;
            for (int r : formulaRows) if (sampleRow == 0 && patternCounts.value(patterns.value(r)) == dominantCnt) sampleRow = r;
            const QString dominant = patterns.value(sampleRow);
            const ParsedCell sample = ps.cells.value(cellKey(sampleRow, c));
            const QString sampleText = QStringLiteral("%1: =%2").arg(sample.ref, sample.formula);
            // Three or more equal formulas are a block of their own, not a slip.
            for (int r : formulaRows) {
                const QString pat = patterns.value(r);
                if (pat == dominant || patternCounts.value(pat) > 2 || dominantCnt * 10 < patterns.size() * 6) continue;
                if (r == formulaRows.first() && dominant.contains(QLatin1String("R[-"))) continue; // the start of a running total
                const ParsedCell pc = ps.cells.value(cellKey(r, c));
                addIssue(QStringLiteral("warning"), QStringLiteral("inconsistent_formula"), ps.name, pc.ref,
                         QStringLiteral("Формула =%1 в %2 отличается от остальных формул столбца (например, %3). Проверьте, не ошибка ли это.")
                             .arg(pc.formula, pc.ref, sampleText));
            }
            const int firstFR = formulaRows.first();
            const int lastFR = formulaRows.last();
            for (auto it = colIt.value().lowerBound(firstFR); it != colIt.value().constEnd() && it.key() <= lastFR; ++it) {
                if (totalsRows.contains(it.key())) continue;
                if (it.value()->hasNumeric && it.value()->formula.isEmpty()) {
                    addIssue(QStringLiteral("warning"), QStringLiteral("hardcoded_in_formula_column"), ps.name, it.value()->ref,
                             QStringLiteral("Ячейка %1 содержит число %2 вручную внутри столбца формул (шаблон: %3).")
                                 .arg(it.value()->ref, it.value()->displayText, sampleText));
                }
            }
        }
    }

    for (const QString &d : damaged) {
        ++errorCount;
        issues.append(QJsonObject{{"severity", "error"}, {"code", "damaged_file"}, {"message", d}});
    }

    AiExcelWorkbookEvalReport evalReport;
    QString evalErr;
    int evaluatedFormulasCount = 0;
    if (AiExcelFormulaEvaluator::evaluateFile(filePath, evalReport, &evalErr) && evalReport.ok) {
        for (auto it = evalReport.cellsByAddress.constBegin(); it != evalReport.cellsByAddress.constEnd(); ++it) {
            if (it.value().status == QLatin1String("evaluated")) ++evaluatedFormulasCount;
        }
        QStringList staleAddrs = evalReport.staleCacheAddresses;
        staleAddrs.sort();
        for (const QString &addr : staleAddrs) {
            const AiExcelEvalCellResult cr = evalReport.cellsByAddress.value(addr);
            addIssue(QStringLiteral("warning"),
                     QStringLiteral("stale_cached_value"),
                     cr.sheetName,
                     cr.cellRef,
                     QStringLiteral("Устаревший кэш формулы в %1!%2: сохранено «%3», вычислено «%4».")
                         .arg(cr.sheetName, cr.cellRef, cr.cachedValue, cr.computed.toDisplayString()),
                     QJsonObject{
                         {QStringLiteral("cached_value"), cr.cachedValue},
                         {QStringLiteral("computed_value"), cr.computed.toDisplayString()},
                         {QStringLiteral("formula"), cr.formula}
                     });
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
        {"evaluated_formulas_count", evaluatedFormulasCount},
        {"stale_cache_count", evalReport.staleCacheAddresses.size()},
        {"warnings", QJsonArray::fromStringList(damaged)},
        {"sum_formulas_verified", sumFormulasVerified},
        {"error_count", errorCount},
        {"warning_count", warningCount},
        {"issues", issues},
        {"summary", QStringLiteral("Аудит Excel (%1): листов %2, формул %3 (SUM проверено: %4, вычислено: %5, устаревший кэш: %6), ошибок: %7, предупреждений: %8.")
                        .arg(QFileInfo(filePath).fileName())
                        .arg(sheets.size())
                        .arg(formulasChecked)
                        .arg(sumFormulasVerified)
                        .arg(evaluatedFormulasCount)
                        .arg(evalReport.staleCacheAddresses.size())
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
        if (args.contains("rows")) s0.insert("rows", args.value("rows").toArray());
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
    bool rowsGiven = false;
    for (const QJsonValue &sv : sheetsSpec) {
        const QJsonObject sh = sv.toObject();
        totalHeaders += sh.value("headers").toArray().size();
        totalDataRows += sh.value("rows").toArray().size();
        rowsGiven |= sh.contains("rows");
        totalDataRows += sh.value("totals_row").toArray().isEmpty() ? 0 : 1;
    }
    if (totalHeaders == 0 && totalDataRows == 0) {
        return makeError(QStringLiteral(
            "Переданы пустые данные для build_excel_pro (0 заголовков и 0 строк на всех листах). "
            "Ожидаемые ключи: name, title, headers, rows, col_widths, totals_row."));
    }
    if (totalDataRows == 0 && !rowsGiven) {
        return makeError(QStringLiteral(
            "Не переданы строки таблицы: параметр rows (массив строк) отсутствует, файл не создан. "
            "Если нужен пустой бланк только с заголовками, передайте rows: []."));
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
    const QString stylesTemplate = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
        "<numFmts count=\"%1\"><numFmt numFmtId=\"164\" formatCode=\"#,##0.00\"/><numFmt numFmtId=\"165\" formatCode=\"0.0%\"/>"
        "<numFmt numFmtId=\"166\" formatCode=\"#,##0.00########\"/>%2</numFmts>"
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
        "<cellXfs count=\"%3\">"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
        "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"2\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\" applyAlignment=\"1\"><alignment horizontal=\"left\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"3\" fillId=\"2\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"left\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"1\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"164\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"165\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"3\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"left\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"164\" fontId=\"3\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"1\" fontId=\"3\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"3\" fillId=\"4\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"left\" vertical=\"center\" wrapText=\"1\"/></xf>"
        "<xf numFmtId=\"166\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"166\" fontId=\"3\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>"
        "%4</cellXfs>"
        "<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles>"
        "</styleSheet>");
    // 13, 14: like 7 and 10 for columns with more than two decimals. From 15 on: requested formats, plain and bold.
    QStringList extraFormats;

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

    QStringList warnings;
    // Excel limits sheet names; formulas that use the requested name must use the final one.
    QStringList finalNames;
    QList<QPair<QRegularExpression, QString>> renamedInFormulas;
    for (int i = 0; i < sheetsSpec.size(); ++i) {
        const QString asked = sheetsSpec.at(i).toObject().value("name").toString(QStringLiteral("Лист%1").arg(i + 1));
        const QString name = sanitizeSheetName(AiExcelCellText::cleanXml(asked), usedSheetNames);
        usedSheetNames.insert(name.toLower());
        finalNames.append(name);
        if (name == asked) continue;
        warnings.append(QStringLiteral("Лист «%1» назван «%2»: исходное имя не подходит для Excel или повторяется.").arg(asked, name));
        if (asked.trimmed().isEmpty()) continue;
        QString quoted = asked, target = name;
        quoted.replace(QLatin1Char('\''), QStringLiteral("''"));
        target.replace(QLatin1Char('\''), QStringLiteral("''"));
        renamedInFormulas.append({QRegularExpression(QStringLiteral("(?:'%1'|(?<![\\w'.])%2)!").arg(QRegularExpression::escape(quoted), QRegularExpression::escape(asked)),
                                                     QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption),
                                  QLatin1Char('\'') + target.replace(QLatin1Char('\\'), QStringLiteral("\\\\")) + QStringLiteral("'!")});
    }

    for (int sIdx = 0; sIdx < sheetsSpec.size(); ++sIdx) {
        const QJsonObject sh = sheetsSpec.at(sIdx).toObject();
        const QString sheetName = finalNames.at(sIdx);

        const QString title = sh.value("title").toString().trimmed();
        const QString subtitle = sh.value("subtitle").toString().trimmed();
        const QJsonArray headers = sh.value("headers").toArray();
        QStringList headerTexts;
        for (const QJsonValue &hv : headers) {
            const QJsonObject ho = hv.toObject();
            headerTexts.append(hv.isObject() ? ho.value(ho.contains("value") ? "value" : ho.contains("text") ? "text" : "name").toVariant().toString()
                                             : hv.toVariant().toString());
        }
        // A row given as {"Поз.": 1, "Наименование": "..."}
        auto headerIndex = [&](const QString &key) {
            for (int i = 0; i < headerTexts.size(); ++i) {
                if (headerTexts.at(i).simplified().compare(key.simplified(), Qt::CaseInsensitive) == 0) return i;
            }
            return -1;
        };
        QStringList unknownKeys;
        auto recordToRow = [&](const QJsonObject &ro) {
            QJsonArray rowArr;
            for (int i = 0; i < headerTexts.size(); ++i) rowArr.append(QJsonValue());
            for (auto it = ro.constBegin(); it != ro.constEnd(); ++it) {
                const int i = headerIndex(it.key());
                if (i >= 0) rowArr[i] = it.value();
                else if (!unknownKeys.contains(it.key())) unknownKeys.append(it.key());
            }
            return rowArr;
        };
        auto isRecord = [&](const QJsonValue &v) {
            const QStringList keys = v.toObject().keys();
            return std::any_of(keys.begin(), keys.end(), [&](const QString &k) { return headerIndex(k) >= 0; });
        };
        const QJsonArray rawRows = sh.value("rows").toArray();
        QJsonArray rows;
        const bool anyArray = std::any_of(rawRows.begin(), rawRows.end(), [](const QJsonValue &v) { return v.isArray(); });
        const bool anyRecord = std::any_of(rawRows.begin(), rawRows.end(), isRecord);
        if (!rawRows.isEmpty() && !anyArray && !anyRecord) {
            if (rawRows.at(0).isObject() && headers.size() > 1 && rawRows.size() != headers.size()) {
                return makeError(QStringLiteral(
                    "Лист «%1»: поле rows должно быть 2D-массивом строк [[ячейка1, ячейка2, ...], ...], "
                    "а передан одномерный массив из %2 объектов (при %3 столбцах в headers). "
                    "Передайте каждую строку отдельным подмассивом из %3 элементов.")
                    .arg(sheetName).arg(rawRows.size()).arg(headers.size()));
            }
            rows = QJsonArray{QJsonValue(rawRows)}; // one row given without the outer array
        } else {
            for (int i = 0; i < rawRows.size(); ++i) {
                const QJsonValue rv = rawRows.at(i);
                if (rv.isArray()) rows.append(rv);
                else if (rv.isObject() && isRecord(rv)) rows.append(recordToRow(rv.toObject()));
                else if (!rv.isNull()) {
                    return makeError(QStringLiteral("Лист «%1», строка %2: ожидался массив ячеек%3.")
                                         .arg(sheetName).arg(i + 1).arg(headers.isEmpty() ? QString() : QStringLiteral(" или объект с ключами из headers")));
                }
            }
        }
        if (!unknownKeys.isEmpty()) {
            warnings.append(QStringLiteral("Лист «%1»: значения с ключами «%2» не записаны, таких столбцов нет в headers.").arg(sheetName, unknownKeys.join(QStringLiteral("», «"))));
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
        maxCols = qMax(maxCols, totalsRow.first().isArray() ? totalsRow.first().toArray().size() : totalsRow.size());
        if (maxCols <= 0) maxCols = 1;

        // How the numeric-looking texts of each column are stored: by the header, then by the column itself.
        QList<AiExcelCellText::Place> places(maxCols, AiExcelCellText::Place::Unknown);
        QList<QChar> commas(maxCols);
        QList<bool> fineDecimals(maxCols, false);
        for (int c = 0; c < maxCols; ++c) {
            QStringList texts;
            bool allPlain = true, allNumbers = true;
            QSet<int> decimals;
            for (const QJsonValue &rv : rows) {
                const QJsonValue v = rv.toArray().at(c);
                const double number = v.isObject() ? v.toObject().value("value").toDouble() : v.toDouble();
                if (qAbs(number * 100.0 - std::round(number * 100.0)) > 1e-6 * qMax(1.0, qAbs(number))) fineDecimals[c] = true;
                if (!v.isString()) continue;
                const QString s = v.toString().trimmed();
                if (s.isEmpty() || s.startsWith(QLatin1Char('='))) continue;
                texts.append(s);
                double d = 0.0;
                allPlain = allPlain && AiExcelCellText::isPlainNumber(s) && !s.contains(QLatin1Char('.'));
                const auto reading = AiExcelCellText::readNumber(s, &d);
                allNumbers = allNumbers && reading == AiExcelCellText::Reading::Exact && !s.startsWith(QLatin1String("00"));
                const int sep = qMax(s.lastIndexOf(QLatin1Char('.')), s.lastIndexOf(QLatin1Char(',')));
                decimals.insert(sep < 0 ? 0 : s.size() - sep - 1);
                if (reading == AiExcelCellText::Reading::Exact && s.size() - sep - 1 > 2 && sep >= 0) fineDecimals[c] = true;
            }
            commas[c] = AiExcelCellText::commaMeaning(texts);
            const QString role = AiExcelSpecReader::headerRole(headerTexts.value(c));
            static const QSet<QString> numeric = {QStringLiteral("qty"), QStringLiteral("mass"), QStringLiteral("cost_unit"), QStringLiteral("cost_total")};
            if (numeric.contains(role)) places[c] = AiExcelCellText::Place::Numbers;
            else if (role == QLatin1String("pos")) places[c] = allPlain ? AiExcelCellText::Place::Unknown : AiExcelCellText::Place::Text;
            else if (!role.isEmpty()) places[c] = AiExcelCellText::Place::Text;
            // "12.50" next to "3.10" are prices; "1.1" next to "1.10" are not numbers.
            else if (texts.size() > 1 && allNumbers && decimals.size() == 1 && !decimals.contains(0)) places[c] = AiExcelCellText::Place::Numbers;
        }

        QVector<double> autoWidths(maxCols, 10.0);
        auto trackWidth = [&](int c0, const QString &txt) {
            if (c0 < 0 || c0 >= maxCols) return;
            const QStringList lines = txt.split('\n');
            for (const QString &ln : lines) {
                const double w = qMin(56.0, qMax(8.0, ln.size() * 1.18 + 3.0));
                if (w > autoWidths[c0]) autoWidths[c0] = w;
            }
        };

        QSet<qint64> filled; // data cells with content
        QHash<qint64, double> numericGrid; // for automatic cached value of =SUM(...)
        QStringList merges;
        QSet<QString> ownMerges;
        static const QRegularExpression validMergeRe(QStringLiteral("^[A-Za-z]{1,3}\\d+:[A-Za-z]{1,3}\\d+$"));
        for (const QJsonValue &mv : userMerges) {
            const QString m = mv.toString().trimmed().toUpper();
            if (!m.isEmpty() && validMergeRe.match(m).hasMatch()) {
                const QStringList parts = m.split(QLatin1Char(':'));
                if (parts.size() == 2 && parts[0] != parts[1] && !merges.contains(m)) {
                    merges.append(m);
                    ownMerges.insert(m);
                }
            } else {
                warnings.append(QStringLiteral("Лист «%1»: объединение «%2» не записано, это не диапазон ячеек.").arg(sheetName, mv.toString()));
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
                const QString hTxt = headerTexts.value(c);
                trackWidth(c, hTxt);
                const int estLines = qMax(1, static_cast<int>(qCeil(hTxt.size() / 22.0)));
                hRowHt = qMax(hRowHt, estLines * 14.5 + 8.0);
                hCells += QStringLiteral("<c r=\"%1%2\" s=\"3\" t=\"inlineStr\"><is><t xml:space=\"preserve\">%3</t></is></c>")
                              .arg(colToLetters(c + 1)).arg(curRow).arg(AiCadOfficeEngine::xmlEscape(hTxt));
            }
            rowsXml += QStringLiteral("<row r=\"%1\" ht=\"%2\" customHeight=\"1\">")
                           .arg(curRow)
                           .arg(QString::number(qMin(60.0, hRowHt), 'f', 1))
                       + hCells + QStringLiteral("</row>");
            ++curRow;
        }

        auto cellWarning = [&](int c, const QString &what) {
            warnings.append(QStringLiteral("Лист «%1», %2%3: %4.").arg(sheetName, colToLetters(c + 1)).arg(curRow).arg(what));
        };
        // Number or text, by the rules of the column; nothing is dropped.
        auto readText = [&](int c, const QString &s, bool isTotals, QString &textVal, bool &isNum, double &numVal) {
            AiExcelCellText::Place place = isTotals && places.at(c) == AiExcelCellText::Place::Text ? AiExcelCellText::Place::Unknown : places.at(c);
            QString src = s;
            if (AiExcelCellText::readNumber(s, &numVal) == AiExcelCellText::Reading::Ambiguous && !commas.at(c).isNull()) {
                src.replace(QLatin1String(","), commas.at(c) == QLatin1Char('.') ? QStringLiteral(".") : QString());
            }
            AiExcelCellText::Value v = AiExcelCellText::interpret(src, place);
            if (v.kind == AiExcelCellText::Value::Kind::Number) {
                isNum = true;
                numVal = v.number;
                return;
            }
            textVal = s;
            if (v.kind == AiExcelCellText::Value::Kind::Rejected) {
                if (s.size() > 32767) textVal = s.left(32767);
                cellWarning(c, (s.size() > 32767 ? QStringLiteral("текст обрезан: ") : QStringLiteral("записано как текст: ")) + v.note);
            } else if (!v.note.isEmpty()) {
                cellWarning(c, v.note);
            }
        };
        auto appendDataRow = [&](const QJsonArray &rowArr, bool isTotals) {
            QString cellsXml;
            double rowHt = isTotals ? 21.0 : 18.0;
            for (int c = 0; c < maxCols; ++c) {
                const QJsonValue cv = (c < rowArr.size()) ? rowArr.at(c) : QJsonValue();
                QString formula;
                QString textVal;
                bool isNum = false;
                double numVal = 0.0;
                bool isBool = false;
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
                    } else if (vv.isBool()) {
                        isBool = true;
                        numVal = vv.toBool() ? 1.0 : 0.0;
                    } else if (vv.isString() && !numFmt.isEmpty() && !literalCell) {
                        readText(c, vv.toString(), isTotals, textVal, isNum, numVal);
                    } else if (vv.isString()) {
                        textVal = literalCell ? sanitizeLiteralCellText(vv.toString()) : vv.toString();
                    } else if (literalCell && !co.value("formula").toString().isEmpty()) {
                        textVal = sanitizeLiteralCellText(co.value("formula").toString());
                    } else if (formula.isEmpty() && !vv.isNull()) {
                        cellWarning(c, QStringLiteral("ячейка пуста, у объекта нет поля value или formula (есть: %1)").arg(co.keys().join(QStringLiteral(", "))));
                    }
                } else if (cv.isDouble()) {
                    isNum = true;
                    numVal = cv.toDouble();
                } else if (cv.isString()) {
                    const QString sv = cv.toString();
                    if (!preventFormulaInjection && sv.trimmed().startsWith('=')) {
                        formula = sv.trimmed();
                    } else if (preventFormulaInjection) {
                        const QString safe = sanitizeLiteralCellText(sv);
                        if (safe == sv || AiExcelCellText::readNumber(sv, &numVal) != AiExcelCellText::Reading::NotNumber) readText(c, sv, isTotals, textVal, isNum, numVal);
                        else textVal = safe;
                    } else {
                        readText(c, sv, isTotals, textVal, isNum, numVal);
                    }
                } else if (cv.isBool()) {
                    isBool = true;
                    numVal = cv.toBool() ? 1.0 : 0.0;
                } else if (cv.isArray()) {
                    textVal = QString::fromUtf8(QJsonDocument(cv.toArray()).toJson(QJsonDocument::Compact));
                    cellWarning(c, QStringLiteral("передан вложенный массив, он записан как текст"));
                }

                if (!formula.isEmpty()) {
                    for (const auto &rn : renamedInFormulas) formula.replace(rn.first, rn.second);
                    QString stored, why;
                    if (AiExcelCellText::storageFormula(formula, stored, &why)) {
                        formula = stored;
                    } else {
                        cellWarning(c, why + QStringLiteral("; записано как текст"));
                        textVal = formula;
                        formula.clear();
                    }
                }

                // Select style ID
                int styleId = isTotals ? 9 : 4;
                if (!formula.isEmpty() || isNum) {
                    const bool isInt = isNum && (numVal == static_cast<qint64>(numVal)) && numFmt != QLatin1String("#,##0.00");
                    static const QStringList builtIn = {QString(), QStringLiteral("0"), QStringLiteral("0.0%"), QStringLiteral("#,##0.00"), QStringLiteral("General")};
                    if (numFmt == QLatin1String("0.0%")) {
                        styleId = 8;
                    } else if (!builtIn.contains(numFmt)) {
                        int i = extraFormats.indexOf(numFmt);
                        if (i < 0) {
                            i = extraFormats.size();
                            extraFormats.append(numFmt);
                        }
                        styleId = 15 + 2 * i + (isTotals ? 1 : 0);
                    } else if (!isInt && fineDecimals.at(c) && numFmt.isEmpty()) {
                        styleId = isTotals ? 14 : 13;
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

                if (isNum || isBool || !formula.isEmpty()) filled.insert(cellKey(curRow, c + 1));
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
                } else if (isBool) {
                    cellsXml += QStringLiteral("<c r=\"%1\" s=\"%2\" t=\"b\"><v>%3</v></c>").arg(ref).arg(styleId).arg(int(numVal));
                } else if (isNum) {
                    numericGrid.insert(cellKey(curRow, c + 1), numVal);
                    const QString numStr = AiExcelCellText::numberText(numVal);
                    trackWidth(c, numStr);
                    cellsXml += QStringLiteral("<c r=\"%1\" s=\"%2\"><v>%3</v></c>")
                                    .arg(ref).arg(styleId).arg(numStr);
                } else {
                    if (!textVal.isEmpty()) filled.insert(cellKey(curRow, c + 1));
                    trackWidth(c, textVal);
                    const int colChars = qMax(14, static_cast<int>(autoWidths[c]));
                    const int linesNeeded = qMax(textVal.count('\n') + 1,
                                                 static_cast<int>(qCeil(double(textVal.size()) / double(colChars))));
                    rowHt = qMax(rowHt, qMin(96.0, linesNeeded * 14.5 + 5.0));
                    cellsXml += QStringLiteral("<c r=\"%1\" s=\"%2\" t=\"inlineStr\"><is><t xml:space=\"preserve\">%3</t></is></c>")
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
        if (!totalsRow.isEmpty() && totalsRow.first().isArray()) { // several totals, e.g. one for each unit
            for (const QJsonValue &tv : totalsRow) appendDataRow(tv.toArray(), true);
        } else if (!totalsRow.isEmpty()) {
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

        // Overlapping merges make Excel repair the file; the ones added for titles come last.
        QList<MergeBox> kept;
        QStringList allMerges = merges;
        merges.clear();
        for (int pass = 0; pass < 2; ++pass) for (const QString &m : allMerges) {
            const bool own = ownMerges.contains(m);
            MergeBox box;
            if (own != (pass == 1) || !parseMergeRange(m, box)) continue;
            const bool overlaps = std::any_of(kept.begin(), kept.end(), [&](const MergeBox &k) { return box.r1 <= k.r2 && box.r2 >= k.r1 && box.c1 <= k.c2 && box.c2 >= k.c1; });
            if (overlaps) {
                if (own) warnings.append(QStringLiteral("Лист «%1»: объединение %2 не записано, оно пересекается с другим.").arg(sheetName, m));
                continue;
            }
            kept.append(box);
            merges.append(m);
            if (!own) continue;
            for (qint64 key : filled) {
                const int r = int(key >> 20), c = int(key & 0xFFFFF);
                if (r < box.r1 || r > box.r2 || c < box.c1 || c > box.c2 || (r == box.r1 && c == box.c1)) continue;
                warnings.append(QStringLiteral("Лист «%1»: объединение %2 закрывает значение в %3%4.").arg(sheetName, m, colToLetters(c)).arg(r));
            }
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
    QString extraNumFmts, extraXfs;
    for (int i = 0; i < extraFormats.size(); ++i) {
        extraNumFmts += QStringLiteral("<numFmt numFmtId=\"%1\" formatCode=\"").arg(167 + i) + AiCadOfficeEngine::xmlEscape(extraFormats.at(i)) + QStringLiteral("\"/>");
        for (const QString &look : {QStringLiteral("fontId=\"0\" fillId=\"0\""), QStringLiteral("fontId=\"3\" fillId=\"3\" applyFont=\"1\" applyFill=\"1\"")}) {
            extraXfs += QStringLiteral("<xf numFmtId=\"%1\" %2 borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"right\" vertical=\"center\"/></xf>")
                            .arg(167 + i).arg(look);
        }
    }
    QString stylesXml = stylesTemplate;
    stylesXml.replace(QLatin1String("%1"), QString::number(3 + extraFormats.size()));
    stylesXml.replace(QLatin1String("%3"), QString::number(15 + 2 * extraFormats.size()));
    stylesXml.replace(QLatin1String("%4"), extraXfs);
    stylesXml.replace(QLatin1String("%2"), extraNumFmts);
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
        if (AiExcelFormulaEvaluator::applyTargetedEdits(rReq, rRes) && rRes.ok && QFileInfo::exists(tmpRefreshed) &&
            AiFileBoundaryPolicy::atomicReplaceFile(tmpRefreshed, outputPath, true)) {
            if (!rRes.afterEval.requiresExternalRecalcAddresses.isEmpty()) {
                warnings.append(QStringLiteral("Значения этих формул посчитает только Excel при открытии файла: %1.")
                                    .arg(rRes.afterEval.requiresExternalRecalcAddresses.mid(0, 20).join(QStringLiteral(", "))));
            }
            if (!rRes.afterEval.errorAddresses.isEmpty()) {
                warnings.append(QStringLiteral("Формулы с ошибкой: %1.").arg(rRes.afterEval.errorAddresses.mid(0, 20).join(QStringLiteral(", "))));
            }
        } else {
            if (QFileInfo::exists(tmpRefreshed)) QFile::remove(tmpRefreshed);
            warnings.append(QStringLiteral("Значения формул не посчитаны (%1); Excel посчитает их при открытии файла.").arg(rRes.error));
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
    if (!warnings.isEmpty()) {
        const int count = warnings.size();
        QJsonArray list = QJsonArray::fromStringList(warnings.mid(0, 50));
        if (count > 50) list.append(QStringLiteral("... и ещё %1").arg(count - 50));
        res.insert("warnings", list);
    }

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

namespace {

/// "шт." = "шт", "м²" = "кв. м" = "м2": spelling of a unit does not make another unit.
QString unitKey(const QString &unit)
{
    QString u = unit.toLower().simplified();
    u.remove(QLatin1Char('.')).remove(QLatin1Char(' '));
    static const QHash<QString, QString> same = {
        {QStringLiteral("м²"), QStringLiteral("м2")}, {QStringLiteral("квм"), QStringLiteral("м2")}, {QStringLiteral("м³"), QStringLiteral("м3")},
        {QStringLiteral("кубм"), QStringLiteral("м3")}, {QStringLiteral("комплект"), QStringLiteral("компл")}, {QStringLiteral("комплекта"), QStringLiteral("компл")},
        {QStringLiteral("комплектов"), QStringLiteral("компл")}, {QStringLiteral("к-т"), QStringLiteral("компл")}, {QStringLiteral("штук"), QStringLiteral("шт")},
        {QStringLiteral("штука"), QStringLiteral("шт")}, {QStringLiteral("штуки"), QStringLiteral("шт")}, {QStringLiteral("тн"), QStringLiteral("т")},
        {QStringLiteral("тонн"), QStringLiteral("т")}, {QStringLiteral("тонна"), QStringLiteral("т")}, {QStringLiteral("мп"), QStringLiteral("пм")},
        {QStringLiteral("погм"), QStringLiteral("пм")}, {QStringLiteral("мпог"), QStringLiteral("пм")}};
    return same.value(u, u);
}

/// Case, spaces, "ё", the letter used in "3х1,5" and the decimal sign do not make another item.
QString itemKey(const QString &text)
{
    static const QRegularExpression times(QStringLiteral("(?<=[0-9]) ?[xх×*] ?(?=[0-9])"));
    static const QRegularExpression comma(QStringLiteral("(?<=[0-9]),(?=[0-9])"));
    QString t = text.toLower().simplified();
    t.replace(QChar(0x0451), QChar(0x0435));
    t.replace(times, QStringLiteral("x"));
    t.replace(comma, QStringLiteral("."));
    return t;
}

} // namespace

QJsonObject AiExcelProEngine::mergeExcelSpecs(const QJsonObject &args)
{
    const QJsonArray sources = args.value("sources").toArray();
    if (sources.size() < 2) {
        return makeError(QStringLiteral("Передайте массив sources минимум из 2 файлов Excel для сводки/объединения."));
    }
    const bool single = args.value("mode").toString().trimmed().toLower() == QLatin1String("single_table");
    const QString title = args.value("title").toString(QStringLiteral("Сводная ведомость / спецификация"));

    struct Line {
        QString name, mark, code, unit;
        double qty = 0.0;
        double cost = 0.0;
        bool hasCost = false;
        QStringList sections;
    };
    QMap<QString, Line> lines;               // the summary
    QList<Line> all;                         // every item in source order, sections = {label}
    QHash<QString, QString> unitName;        // unit key -> spelling used in the result
    QHash<QString, QSet<QString>> variants;  // name and unit -> different marks and codes
    QJsonArray sourceSheets, uncertainRows, uncertainOut;
    QStringList warnings;
    QSet<QString> seenPaths;
    int sourceRows = 0, sourcesRead = 0, withoutCost = 0, costFromPrice = 0;
    bool complete = true, anyCost = false, anyMark = false, anyCode = false;

    for (const QJsonValue &sv : sources) {
        if (AiToolCancellation::isCancelled()) return makeError(QStringLiteral("Объединение спецификаций остановлено пользователем."));
        const QJsonObject so = sv.toObject();
        const QString path = sv.isString() ? sv.toString().trimmed() : so.value("file_path").toString().trimmed();
        QString label = so.value("label").toString().trimmed();
        if (label.isEmpty()) label = QFileInfo(path).completeBaseName();

        QJsonObject options;
        for (const char *k : {"include_hidden", "qty_column"}) {
            const QString key = QLatin1String(k);
            if (so.contains(key) || args.contains(key)) options.insert(key, so.contains(key) ? so.value(key) : args.value(key));
        }
        AiExcelSpecExtractResult spec;
        QList<AiExcelSheetSnapshot> book;
        QString err;
        if (!extractSpecificationItems(path, options, spec, &err) || !readWorkbookForCompare(path, book, &err)) {
            warnings.append(QStringLiteral("Пропущен источник «%1»: %2").arg(label, err));
            complete = false;
            continue;
        }
        const QString canonical = QFileInfo(path).canonicalFilePath();
        if (seenPaths.contains(canonical)) warnings.append(QStringLiteral("Файл «%1» передан несколько раз, его количества учтены каждый раз.").arg(QFileInfo(path).fileName()));
        seenPaths.insert(canonical);
        for (const QString &w : spec.warnings) warnings.append(QStringLiteral("%1: %2").arg(label, w));
        complete = complete && spec.complete;
        if (spec.items.isEmpty() && spec.uncertainItems.isEmpty()) {
            warnings.append(QStringLiteral("Источник «%1»: позиции не найдены (нужны столбцы наименования и количества).").arg(label));
            complete = false;
            continue;
        }
        ++sourcesRead;

        // Quantities given by formulas that were saved without values
        QList<AiExcelSpecItem> items = spec.items, unclear;
        AiExcelWorkbookEvalReport eval;
        for (AiExcelSpecItem u : spec.uncertainItems) {
            if (u.qtyValueType == QLatin1String("formula_uncertain")) {
                if (!eval.ok) AiExcelFormulaEvaluator::evaluateFile(path, eval);
                const AiExcelEvalCellResult r = eval.cellsByAddress.value(u.qtyAddress);
                if (r.status == QLatin1String("evaluated") && r.computed.kind == AiExcelEvalValue::Kind::Number) {
                    u.qty = r.computed.numberValue;
                    warnings.append(QStringLiteral("%1: количество %2 посчитано по формуле %3, в файле значения нет.").arg(label, u.qtyAddress, u.qtyFormula));
                    items.append(u);
                    continue;
                }
            }
            unclear.append(u);
        }
        std::stable_sort(items.begin(), items.end(), [](const AiExcelSpecItem &a, const AiExcelSpecItem &b) { return a.sheet == b.sheet && a.row < b.row; });

        for (const AiExcelSpecItem &it : items) {
            Line one;
            one.name = it.fullName;
            one.mark = it.mark == it.name ? QString() : it.mark;
            one.code = it.code == it.name ? QString() : it.code;
            const QString uk = unitKey(it.unit);
            if (!unitName.contains(uk)) unitName.insert(uk, it.unit);
            one.unit = unitName.value(uk);
            one.qty = it.qty;
            one.hasCost = it.hasTotalCost || it.hasUnitCost;
            one.cost = it.hasTotalCost ? it.totalCost : it.hasUnitCost ? it.qty * it.unitCost : 0.0;
            costFromPrice += !it.hasTotalCost && it.hasUnitCost;
            withoutCost += !one.hasCost;
            one.sections = QStringList{label};
            all.append(one);
            anyCost = anyCost || one.hasCost;
            anyMark = anyMark || !one.mark.isEmpty();
            anyCode = anyCode || !one.code.isEmpty();

            const QString nameKey = itemKey(one.name) + QLatin1Char('|') + uk;
            const QString kind = itemKey(one.mark) + QLatin1Char('|') + itemKey(one.code);
            variants[nameKey].insert(kind);
            Line &sum = lines[nameKey + QLatin1Char('|') + kind];
            if (sum.name.isEmpty()) {
                const Line first = one;
                sum = first;
                continue;
            }
            sum.qty += one.qty;
            sum.cost += one.cost;
            sum.hasCost = sum.hasCost || one.hasCost;
            if (!sum.sections.contains(label)) sum.sections.append(label);
        }
        sourceRows += items.size() + unclear.size();
        for (const AiExcelSpecItem &u : unclear) {
            auto text = [](const QString &s) { return QJsonValue(QJsonObject{{"value", s}}); };
            uncertainRows.append(QJsonArray{text(label), text(u.sheet), u.row, text(u.name), text(u.mark), text(u.unit), text(u.qtyCachedValue), text(u.uncertaintyReason)});
            uncertainOut.append(QJsonObject{{"source", label}, {"cell", u.qtyAddress}, {"name", u.name}, {"unit", u.unit}, {"reason", u.uncertaintyReason}});
        }

        // A copy of each source table: values as they are, without total rows
        if (single) continue;
        for (const AiExcelSpecSheetSummary &sum : spec.sheets) {
            if (sum.tablesCount == 0) continue;
            const auto sh = std::find_if(book.begin(), book.end(), [&](const AiExcelSheetSnapshot &s) { return s.name == sum.name; });
            if (sh == book.end()) continue;
            QSet<int> left;
            for (const AiExcelSpecSkippedRow &s : spec.skippedRows) {
                if (s.sheet == sum.name && (s.reason == QLatin1String("total") || s.reason == QLatin1String("hidden"))) left.insert(s.row);
            }
            QJsonArray headers, rows;
            for (int c = 1; c <= sh->maxCol; ++c) {
                QStringList parts;
                for (int r = sum.headerRowStart; r <= sum.headerRowEnd; ++r) {
                    const QString t = sh->cells.value(cellKey(r, c)).cachedValue.trimmed();
                    if (!t.isEmpty() && t.toInt() == 0 && !parts.contains(t)) parts.append(t);
                }
                headers.append(parts.join(QLatin1Char(' ')));
            }
            for (int r = sum.headerRowEnd + 1; r <= sh->maxRow; ++r) {
                if (left.contains(r)) continue;
                QJsonArray row;
                bool any = false;
                for (int c = 1; c <= sh->maxCol; ++c) {
                    const AiExcelCellSnapshot cell = sh->cells.value(cellKey(r, c));
                    any = any || !cell.cachedValue.isEmpty() || !cell.formula.isEmpty();
                    if (cell.isDate && cell.hasNumeric) row.append(QJsonObject{{"value", cell.numericValue}, {"num_format", QStringLiteral("dd.mm.yyyy")}});
                    else if (cell.hasNumeric) row.append(cell.numericValue);
                    else row.append(QJsonObject{{"value", cell.cachedValue.isEmpty() && !cell.formula.isEmpty() ? QStringLiteral("(нет значения: =%1)").arg(cell.formula) : cell.cachedValue}});
                }
                if (any) rows.append(row);
            }
            const QString name = spec.sheets.size() > 1 ? label.left(18) + QStringLiteral(" - ") + sum.name : label;
            sourceSheets.append(QJsonObject{{"name", name.left(31)}, {"title", QStringLiteral("%1 — %2").arg(title, label)}, {"headers", headers}, {"rows", rows}});
        }
    }

    if (all.isEmpty() && uncertainRows.isEmpty()) {
        return makeError(QStringLiteral("Не удалось извлечь строки спецификаций ни из одного источника Excel. %1").arg(warnings.join(QLatin1Char(' '))).trimmed());
    }

    auto rounded = [](double v) { return QString::number(v, 'g', 13).toDouble(); }; // 0.1 + 0.2 = 0.3
    int similar = 0;
    for (const QSet<QString> &v : variants) similar += v.size() > 1;
    if (similar > 0) warnings.append(QStringLiteral("Наименований с разной маркой или кодом: %1; такие позиции не объединены.").arg(similar));
    if (anyCost && withoutCost > 0) warnings.append(QStringLiteral("Стоимость не указана у %1 из %2 позиций, итоговая сумма неполная.").arg(withoutCost).arg(all.size()));
    if (costFromPrice > 0) warnings.append(QStringLiteral("Стоимость %1 позиций посчитана как количество, умноженное на цену единицы.").arg(costFromPrice));
    if (!uncertainRows.isEmpty()) warnings.append(QStringLiteral("Не учтено строк: %1, их количество неясно; они перечислены на листе «Не учтено».").arg(uncertainRows.size()));

    // Quantities in different units cannot be added up: one total for each unit
    QStringList units;
    for (const Line &l : all) if (!units.contains(l.unit)) units.append(l.unit);
    const bool mixed = units.size() > 1;
    const QString noUnit = QStringLiteral("—");
    if (mixed) warnings.append(QStringLiteral("Итоги даны отдельно по каждой единице измерения."));
    auto text = [](const QString &s) { return QJsonValue(QJsonObject{{"value", s}}); };
    auto unitText = [&](const Line &l) { return text(mixed && l.unit.isEmpty() ? noUnit : l.unit); };
    auto extras = [&](QJsonArray &row, const Line &l) {
        if (anyMark) row.append(text(l.mark));
        if (anyCode) row.append(text(l.code));
    };
    const int firstRow = title.trimmed().isEmpty() ? 2 : 3;
    auto totals = [&](int rowCount, int nameCol, bool cost, const QString &note) {
        const QString last = QString::number(firstRow + rowCount - 1), first = QString::number(firstRow);
        auto range = [&](int col) { return colToLetters(col) + first + QLatin1Char(':') + colToLetters(col) + last; };
        QJsonArray out;
        for (const QString &u : mixed ? units : QStringList{QString()}) {
            const QString shown = u.isEmpty() ? noUnit : u;
            QJsonArray row;
            for (int c = 1; c < nameCol; ++c) row.append(QString());
            row.append(mixed ? QStringLiteral("ИТОГО, %1:").arg(shown) : QStringLiteral("ИТОГО:"));
            row.append(text(mixed ? shown : units.value(0)));
            row.append(mixed ? QStringLiteral("=SUMIF(%1,\"%2\",%3)").arg(range(nameCol + 1), QString(shown).replace(QLatin1Char('"'), QStringLiteral("\"\"")), range(nameCol + 2))
                             : QStringLiteral("=SUM(%1)").arg(range(nameCol + 2)));
            out.append(row);
        }
        if (cost) {
            if (mixed) {
                QJsonArray row;
                for (int c = 1; c < nameCol; ++c) row.append(QString());
                row.append(QStringLiteral("ИТОГО, стоимость:"));
                row.append(QString());
                row.append(QString());
                out.append(row);
            }
            QJsonArray lastRow = out.last().toArray();
            lastRow.append(QStringLiteral("=SUM(%1)").arg(range(nameCol + 3)));
            out[out.size() - 1] = lastRow;
        }
        if (!note.isEmpty()) {
            QJsonArray row = out.first().toArray();
            while (row.size() < nameCol + 2 + int(cost) + int(anyMark) + int(anyCode)) row.append(QString());
            row.append(note);
            out[0] = row;
        }
        return out;
    };

    QJsonArray headers, rows, totalsRows;
    if (single) {
        headers = QJsonArray{QStringLiteral("№"), QStringLiteral("Раздел"), QStringLiteral("Наименование"),
                             QStringLiteral("Ед. изм."), QStringLiteral("Кол-во"), QStringLiteral("Сумма")};
        for (const Line &l : all) {
            QJsonArray row{rows.size() + 1, text(l.sections.first()), text(l.name), unitText(l), rounded(l.qty), l.hasCost ? QJsonValue(rounded(l.cost)) : QJsonValue(QString())};
            extras(row, l);
            rows.append(row);
        }
        totalsRows = totals(rows.size(), 3, true, QString());
    } else {
        headers = QJsonArray{QStringLiteral("Поз."), QStringLiteral("Наименование"), QStringLiteral("Ед. изм."), QStringLiteral("Сумм. кол-во")};
        if (anyCost) headers.append(QStringLiteral("Сумма"));
        for (const Line &l : lines) {
            QJsonArray row{rows.size() + 1, text(l.name), unitText(l), rounded(l.qty)};
            if (anyCost) row.append(l.hasCost ? QJsonValue(rounded(l.cost)) : QJsonValue(QString()));
            extras(row, l);
            row.append(text(l.sections.join(QStringLiteral(", "))));
            rows.append(row);
        }
        totalsRows = totals(rows.size(), 2, anyCost, QStringLiteral("Позиций: %1").arg(rows.size()));
    }
    if (anyMark) headers.append(QStringLiteral("Тип, марка"));
    if (anyCode) headers.append(QStringLiteral("Код"));
    if (!single) headers.append(QStringLiteral("Разделы / источники"));

    QJsonArray finalSheets{QJsonObject{{"name", QStringLiteral("Сводная")}, {"title", title}, {"headers", headers}, {"rows", rows},
                                       {"totals_row", rows.isEmpty() ? QJsonArray() : totalsRows}}};
    if (!uncertainRows.isEmpty()) {
        finalSheets.append(QJsonObject{
            {"name", QStringLiteral("Не учтено")},
            {"title", QStringLiteral("Строки, количество которых нужно уточнить")},
            {"headers", QJsonArray{QStringLiteral("Источник"), QStringLiteral("Лист"), QStringLiteral("Строка"), QStringLiteral("Наименование"),
                                   QStringLiteral("Тип, марка"), QStringLiteral("Ед. изм."), QStringLiteral("В ячейке"), QStringLiteral("Причина")}},
            {"rows", uncertainRows}});
    }
    for (const QJsonValue &sv : sourceSheets) finalSheets.append(sv);

    QJsonObject buildArgs = args;
    buildArgs.insert("sheets", finalSheets);
    QJsonObject res = buildExcelPro(buildArgs);
    if (!res.value("ok").toBool()) return res;

    QJsonObject rObj = res.value("result").toObject();
    rObj.insert("sources_merged", sourcesRead);
    rObj.insert("total_source_rows", sourceRows);
    rObj.insert("unique_positions", lines.size());
    rObj.insert("complete", complete && uncertainRows.isEmpty());
    if (!uncertainOut.isEmpty()) {
        QJsonArray shown;
        for (int i = 0; i < qMin<int>(uncertainOut.size(), 100); ++i) shown.append(uncertainOut.at(i));
        rObj.insert("uncertain_items", shown);
        rObj.insert("uncertain_count", uncertainOut.size());
    }
    QJsonArray allWarnings;
    for (int i = 0; i < qMin<int>(warnings.size(), 50); ++i) allWarnings.append(warnings.at(i));
    if (warnings.size() > 50) allWarnings.append(QStringLiteral("... и ещё %1").arg(warnings.size() - 50));
    for (const QJsonValue &w : rObj.value("warnings").toArray()) allWarnings.append(w);
    if (!allWarnings.isEmpty()) rObj.insert("warnings", allWarnings);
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
        if (rf.open(QIODevice::ReadOnly) && AiOoxmlPackage::setDomContent(rdom, &rf)) {
            const QDomNodeList rels = rdom.elementsByTagName(QStringLiteral("Relationship"));
            for (int i = 0; i < rels.count(); ++i) {
                const QDomElement el = rels.at(i).toElement();
                ridToTarget.insert(el.attribute(QStringLiteral("Id")), el.attribute(QStringLiteral("Target")));
            }
        }
    }
    QFile wf(workDir + QStringLiteral("/xl/workbook.xml"));
    QDomDocument wbDom;
    if (!wf.open(QIODevice::ReadOnly) || !AiExcelWorkbookModel::parseSpreadsheetXml(wf.readAll(), wbDom)) return out;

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

/// Text cells and number cells of a worksheet, and the ranges in which single cells cannot be edited.
struct CellRules
{
    QSet<QString> textStyles; // style indexes with the "@" format

    AiExcelCellText::Place placeOf(const QDomElement &cEl, const QStringList &sharedStrings) const
    {
        if (cEl.isNull()) return AiExcelCellText::Place::Unknown;
        if (textStyles.contains(cEl.attribute(QStringLiteral("s")))) return AiExcelCellText::Place::Text;
        const QString t = cEl.attribute(QStringLiteral("t"));
        const QString v = cEl.firstChildElement(QStringLiteral("v")).text();
        if ((t.isEmpty() || t == QLatin1String("n")) && !v.trimmed().isEmpty()) return AiExcelCellText::Place::Numbers;
        QString text;
        if (t == QLatin1String("s")) text = sharedStrings.value(v.toInt());
        else if (t == QLatin1String("inlineStr")) text = AiExcelWorkbookModel::richText(cEl.firstChildElement(QStringLiteral("is")));
        // Numbers kept as text here ("1.10", "0042") are kept so on purpose.
        double number = 0.0;
        return AiExcelCellText::readNumber(text, &number) == AiExcelCellText::Reading::NotNumber
            ? AiExcelCellText::Place::Unknown : AiExcelCellText::Place::Text;
    }
};

/// Writes a value supplied by the user or a model. Returns an explanation when nothing was written.
QString writeExcelCellValue(QDomDocument &dom, QDomElement &cEl, const QJsonValue &val, AiExcelCellText::Place place,
                            QStringList &notes, const QString &explicitFormula = QString())
{
    const QString ref = cEl.attribute(QStringLiteral("r"));
    QString formula = explicitFormula.trimmed();
    if (formula.isEmpty() && val.isString() && val.toString().trimmed().startsWith(QLatin1Char('='))) formula = val.toString();
    AiExcelCellText::Value text;
    if (!formula.isEmpty()) {
        QString err;
        if (!AiExcelCellText::storageFormula(formula, formula, &err)) return ref + QStringLiteral(": ") + err;
    } else if (val.isObject() || val.isArray()) {
        return ref + QStringLiteral(": значение ячейки должно быть текстом, числом или логическим значением");
    } else if (val.isString()) {
        QString s = val.toString();
        static const QRegularExpression quotedNumber(QStringLiteral("^'[=+@0-9-]"));
        if (s.contains(quotedNumber)) { // Excel's own way to say "this is text"
            s.remove(0, 1);
            place = AiExcelCellText::Place::Text;
        }
        text = AiExcelCellText::interpret(s, place);
        if (text.kind == AiExcelCellText::Value::Kind::Rejected) return ref + QStringLiteral(": ") + text.note;
        if (!text.note.isEmpty()) notes.append(ref + QStringLiteral(": ") + text.note);
    }

    // Keep the style attribute; drop the old content and the link to a dynamic-array description.
    while (cEl.hasChildNodes()) cEl.removeChild(cEl.firstChild());
    for (const char *a : {"t", "cm", "vm"}) cEl.removeAttribute(QLatin1String(a));
    auto child = [&](const QString &tag, const QString &content) {
        QDomElement e = dom.createElement(tag);
        e.appendChild(dom.createTextNode(content));
        cEl.appendChild(e);
    };
    if (!formula.isEmpty()) {
        child(QStringLiteral("f"), formula);
    } else if (val.isBool()) {
        cEl.setAttribute(QStringLiteral("t"), QStringLiteral("b"));
        child(QStringLiteral("v"), val.toBool() ? QStringLiteral("1") : QStringLiteral("0"));
    } else if (val.isDouble() || (val.isString() && text.kind == AiExcelCellText::Value::Kind::Number)) {
        child(QStringLiteral("v"), AiExcelCellText::numberText(val.isDouble() ? val.toDouble() : text.number));
    } else if (!text.text.isEmpty()) {
        // inlineStr: shared strings may be used by other cells
        cEl.setAttribute(QStringLiteral("t"), QStringLiteral("inlineStr"));
        QDomElement isEl = dom.createElement(QStringLiteral("is"));
        QDomElement tEl = dom.createElement(QStringLiteral("t"));
        tEl.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
        tEl.appendChild(dom.createTextNode(text.text));
        isEl.appendChild(tEl);
        cEl.appendChild(isEl);
    }
    return {};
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
                    int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
                    if (parseCellRef(parts.first(), r1, c1) && parseCellRef(parts.last(), r2, c2)) {
                        if (r1 >= thresholdRow1) r1 = qMax(1, r1 + delta);
                        if (r2 >= thresholdRow1) r2 = qMax(r1, r2 + delta);
                        const QString last = parts.size() > 1 ? QLatin1Char(':') + colToLetters(c2) + QString::number(r2) : QString();
                        fEl.setAttribute(QStringLiteral("ref"), colToLetters(c1) + QString::number(r1) + last);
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

void updateSheetDimension(QDomDocument &dom)
{
    QDomElement ws = dom.documentElement();
    QDomElement sheetData = ws.firstChildElement(QStringLiteral("sheetData"));
    if (sheetData.isNull()) return;
    int minR = INT_MAX, maxR = 0, minC = INT_MAX, maxC = 0;
    for (QDomElement rowEl = sheetData.firstChildElement(QStringLiteral("row")); !rowEl.isNull(); rowEl = rowEl.nextSiblingElement(QStringLiteral("row"))) {
        int rowMax = 0;
        for (QDomElement cEl = rowEl.firstChildElement(QStringLiteral("c")); !cEl.isNull(); cEl = cEl.nextSiblingElement(QStringLiteral("c"))) {
            int cr = 0, cc = 0;
            if (parseCellRef(cEl.attribute(QStringLiteral("r")), cr, cc)) {
                minR = qMin(minR, cr); maxR = qMax(maxR, cr);
                minC = qMin(minC, cc); maxC = qMax(maxC, cc);
                rowMax = qMax(rowMax, cc);
            }
        }
        // spans is an optional hint; a wrong one hides cells from some readers
        if (rowEl.hasAttribute(QStringLiteral("spans")) && rowEl.attribute(QStringLiteral("spans")).section(QLatin1Char(':'), 1).toInt() < rowMax) rowEl.removeAttribute(QStringLiteral("spans"));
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
        if (f.open(QIODevice::ReadOnly) && AiOoxmlPackage::setDomContent(ctDom, &f)) {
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
    if (wf.open(QIODevice::ReadOnly) && AiExcelWorkbookModel::parseSpreadsheetXml(wf.readAll(), wbDom)) {
        wf.close();
        QDomElement root = wbDom.documentElement();
        if (!root.isNull()) {
            AiExcelCellText::requireCalcOnLoad(wbDom);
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
        if (!f.open(QIODevice::ReadOnly) || !AiExcelWorkbookModel::parseSpreadsheetXml(f.readAll(), dom)) {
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
        if (sf.open(QIODevice::ReadOnly) && AiExcelWorkbookModel::parseSpreadsheetXml(sf.readAll(), sdom)) {
            for (QDomElement si = sdom.documentElement().firstChildElement(QStringLiteral("si")); !si.isNull(); si = si.nextSiblingElement(QStringLiteral("si"))) {
                sharedStrings.append(AiExcelWorkbookModel::richText(si));
            }
        }
    }

    CellRules rules;
    {
        QFile sf(workDir + QStringLiteral("/xl/styles.xml"));
        QDomDocument sdom;
        if (sf.open(QIODevice::ReadOnly) && AiExcelWorkbookModel::parseSpreadsheetXml(sf.readAll(), sdom)) {
            int i = 0;
            for (QDomElement xf = sdom.documentElement().firstChildElement(QStringLiteral("cellXfs")).firstChildElement(QStringLiteral("xf")); !xf.isNull(); xf = xf.nextSiblingElement(QStringLiteral("xf")), ++i) {
                if (xf.attribute(QStringLiteral("numFmtId")) == QLatin1String("49")) rules.textStyles.insert(QString::number(i));
            }
        }
    }
    auto addressOf = [&](int sIdx, int row, int col) {
        return sheets.at(sIdx).name + QLatin1Char('!') + colToLetters(col) + QString::number(row);
    };
    auto writeValue = [&](int sIdx, QDomDocument &dom, QDomElement &cEl, const QJsonValue &v, AiExcelCellText::Place place, const QString &formula) -> bool {
        QStringList notes;
        const QString refused = writeExcelCellValue(dom, cEl, v, place, notes, formula);
        if (!refused.isEmpty()) {
            statsOut.warnings.append(QStringLiteral("Лист «%1», %2. Ячейка не изменена.").arg(sheets.at(sIdx).name, refused));
            return false;
        }
        for (const QString &n : notes) statsOut.warnings.append(QStringLiteral("Лист «%1», %2.").arg(sheets.at(sIdx).name, n));
        statsOut.changedAddresses.append(sheets.at(sIdx).name + QLatin1Char('!') + cEl.attribute(QStringLiteral("r")));
        dirtySheets.insert(sIdx);
        return true;
    };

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
                    out.append(AiExcelCellText::cleanXml(replacements.value(m.captured(0)).toVariant().toString()));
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
                                        // A plain number after a replacement stays text, as it was.
                                        if (writeValue(targetIdx, *dom, cEl, upd.startsWith(QLatin1Char('=')) ? QJsonValue(QLatin1Char('\'') + upd) : QJsonValue(upd),
                                                       AiExcelCellText::Place::Text, QString())) statsOut.replacementsApplied += hits;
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
                                        statsOut.cellsMoved = true;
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
                            statsOut.cellsMoved = true; // the cells that show these texts are not listed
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
                                statsOut.cellsMoved = true;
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
            statsOut.cellsMoved = true;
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
        QHash<int, AiExcelCellText::Place> colPlace;
        QString tmplHt, tmplCustomHt;
        if (!templateRowEl.isNull()) {
            tmplHt = templateRowEl.attribute(QStringLiteral("ht"));
            tmplCustomHt = templateRowEl.attribute(QStringLiteral("customHeight"));
            for (QDomElement cEl = templateRowEl.firstChildElement(QStringLiteral("c")); !cEl.isNull(); cEl = cEl.nextSiblingElement(QStringLiteral("c"))) {
                int cr = 0, cc = 0;
                if (!parseCellRef(cEl.attribute(QStringLiteral("r")), cr, cc)) continue;
                colPlace.insert(cc, rules.placeOf(cEl, sharedStrings));
                if (cEl.hasAttribute(QStringLiteral("s"))) colStyleMap.insert(cc, cEl.attribute(QStringLiteral("s")));
            }
        }

        const int insertAtRow1 = (beforeRowReq > 0) ? beforeRowReq : (maxExistingRow + 1);
        const int nInsert = rowsData.size();
        if (beforeRowReq > 0 && beforeRowReq <= maxExistingRow) {
            shiftWorksheetRows(*dom, sheets[sIdx].name, structPlan.sheetOrder, insertAtRow1, nInsert);
            statsOut.cellsMoved = true;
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
                if (cells.at(ci).isNull()) continue;
                writeValue(sIdx, *dom, cEl, cells.at(ci), colPlace.value(col1, AiExcelCellText::Place::Unknown), QString());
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
                updateSheetDimension(it.value());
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
            statsOut.warnings.append(refStats.warnings);
            for (const QString &sn : refStats.touchedSheets) {
                if (!statsOut.editedSheets.contains(sn)) statsOut.editedSheets.append(sn);
            }
        }
    }

    // 4. Targeted cell edits: [{sheet?, cell: "B5"|"Sheet2!B5", row?, col?, value?, formula?}]
    QHash<int, QList<MergeBox>> arrayRanges; // {=...} formulas and data tables by sheet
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

        if (!cobj.contains(QStringLiteral("value")) && cobj.value("formula").toString().trimmed().isEmpty()) {
            statsOut.warnings.append(QStringLiteral("edit_cells: для %1 не указано ни value, ни formula; ячейка не изменена. Для очистки передайте value: null.").arg(addressOf(sIdx, row1, col1)));
            continue;
        }

        // What cannot be edited one cell at a time, and the first cell of a shared formula
        QDomElement oldCell, cellAbove;
        QString refusal;
        const bool firstEdit = !arrayRanges.contains(sIdx);
        QList<MergeBox> &arrays = arrayRanges[sIdx];
        for (QDomElement rEl = sheetData.firstChildElement(QStringLiteral("row")); !rEl.isNull(); rEl = rEl.nextSiblingElement(QStringLiteral("row"))) {
            const int rn = rEl.attribute(QStringLiteral("r")).toInt();
            if (!firstEdit && rn != row1 && rn != row1 - 1) continue;
            for (QDomElement c = rEl.firstChildElement(QStringLiteral("c")); !c.isNull(); c = c.nextSiblingElement(QStringLiteral("c"))) {
                int cr = 0, cc = 0;
                if (!parseCellRef(c.attribute(QStringLiteral("r")), cr, cc)) continue;
                if (cc == col1 && rn == row1) oldCell = c;
                if (cc == col1 && rn == row1 - 1) cellAbove = c;
                if (!firstEdit) continue;
                const QDomElement f = c.firstChildElement(QStringLiteral("f"));
                const QString ft = f.attribute(QStringLiteral("t"));
                MergeBox box;
                if ((ft == QLatin1String("array") || ft == QLatin1String("dataTable")) && f.attribute(QStringLiteral("ref")).contains(QLatin1Char(':')) &&
                    parseMergeRange(f.attribute(QStringLiteral("ref")), box)) arrays.append(box);
            }
        }
        for (const MergeBox &box : arrays) {
            if (row1 < box.r1 || row1 > box.r2 || col1 < box.c1 || col1 > box.c2) continue;
            refusal = QStringLiteral("входит в формулу массива или таблицу данных %1; Excel не позволяет менять её часть").arg(box.ref);
        }
        const QDomElement mergeCells = dom->documentElement().firstChildElement(QStringLiteral("mergeCells"));
        for (QDomElement mc = mergeCells.firstChildElement(QStringLiteral("mergeCell")); !mc.isNull(); mc = mc.nextSiblingElement(QStringLiteral("mergeCell"))) {
            MergeBox box;
            if (!parseMergeRange(mc.attribute(QStringLiteral("ref")), box) || row1 < box.r1 || row1 > box.r2 || col1 < box.c1 || col1 > box.c2) continue;
            if ((row1 != box.r1 || col1 != box.c1) && !cobj.value("value").isNull()) {
                refusal = QStringLiteral("скрыта внутри объединения %1; запишите значение в %2").arg(box.ref, colToLetters(box.c1) + QString::number(box.r1));
            }
        }
        if (!refusal.isEmpty()) {
            statsOut.warnings.append(QStringLiteral("edit_cells: ячейка %1 %2. Ячейка не изменена.").arg(addressOf(sIdx, row1, col1), refusal));
            continue;
        }
        const QDomElement oldF = oldCell.firstChildElement(QStringLiteral("f"));
        if (oldF.attribute(QStringLiteral("t")) == QLatin1String("shared") && !oldF.text().trimmed().isEmpty()) {
            const QSet<int> group{oldF.attribute(QStringLiteral("si")).toInt()};
            QString expErr;
            if (!AiExcelStructuralRefPlan::expandSharedFormulasInWorksheet(*dom, sheets[sIdx].name, nullptr, &expErr, &group)) {
                statsOut.warnings.append(expErr);
                continue;
            }
        }

        // A new cell takes the style of the cell above
        const QDomElement model = oldCell.isNull() || (!oldCell.hasChildNodes() && !oldCell.hasAttribute(QStringLiteral("s"))) ? cellAbove : oldCell;
        AiExcelCellText::Place place = rules.placeOf(model, sharedStrings);
        const QString type = cobj.value("value_type").toString().trimmed().toLower();
        if (type == QLatin1String("text")) place = AiExcelCellText::Place::Text;
        else if (type == QLatin1String("number")) place = AiExcelCellText::Place::Numbers;
        const bool isNew = oldCell.isNull();
        QDomElement rowEl = findOrCreateWorksheetRow(*dom, sheetData, row1);
        QDomElement cEl = findOrCreateWorksheetCell(*dom, rowEl, row1, col1, cellAbove.attribute(QStringLiteral("s")));
        const QJsonValue value = cobj.value("value").isUndefined() ? QJsonValue() : cobj.value("value");
        if (writeValue(sIdx, *dom, cEl, value, place, cobj.value("formula").toString())) statsOut.cellsEdited++;
        else if (isNew) rowEl.removeChild(cEl);
    }

    // 5. Save dirty worksheets (invalidating formula cached <v> + updating <dimension>) & finalize workbook recalc
    if (!dirtySheets.isEmpty() || structuralDependentsApplied) {
        QList<int> sortedDirty = dirtySheets.values();
        std::sort(sortedDirty.begin(), sortedDirty.end());
        for (int sIdx : sortedDirty) {
            auto it = loadedSheets.find(sIdx);
            if (it == loadedSheets.end()) continue;
            updateSheetDimension(it.value());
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
