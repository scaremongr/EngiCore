#include "AiExcelSpecReader.h"

#include "../AiExcelProEngine.h"
#include "../AiToolCancellation.h"
#include "AiExcelCellText.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace {

QRegularExpression rx(const QString &pattern)
{
    return QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
}

/// Lower case, "ё" as "е", words broken by a hyphen at a line end joined again.
QString normalized(const QString &text)
{
    static const QRegularExpression wrapped(QStringLiteral("-[ \\t]*[\\r\\n]+[ \\t]*"));
    QString t = text.toLower();
    t.replace(QChar(0x0451), QChar(0x0435));
    t.remove(QChar(0x00AD));
    t.replace(wrapped, QString());
    return t.simplified();
}

const QString &unitPattern()
{
    static const QString p = QStringLiteral(
        "(?:тыс\\.? ?|1000 ?|100 ?|10 ?)?(?:шт(?:ук[аи]?)?|компл(?:ект(?:а|ов)?)?|к-т|пог\\.? ?м|п\\.? ?м|м\\.? ?п|м\\.? ?пог|м ?[23]|м[²³]|кв\\.? ?м|куб\\.? ?м"
        "|км|мм|см|м|кг|тонн[аы]?|тн|т|гр?|литр(?:а|ов)?|л|уп(?:ак(?:овк[аи])?)?|рул(?:он(?:а|ов)?)?|пар[аы]?|ед|бухт[аы]?|лист(?:а|ов)?|баллон(?:а|ов)?|мест[оа]?"
        "|чел\\.?-? ?ч|маш\\.?-? ?ч|pcs|pc|ea|set|m[23]?|kg|km)\\.?");
    return p;
}

/// One header row group of a worksheet table and the columns it describes.
struct Table
{
    int col1 = 1, col2 = 1;
    int pos = -1, name = -1, mark = -1, code = -1, designation = -1, unit = -1, costUnit = -1, costTotal = -1;
    QList<int> qty;   // all quantity columns
    int chosenQty = -1;
    QString qtyUnit;
    QHash<int, QString> heads;
    QChar comma;
    bool valid() const { return !qty.isEmpty() && (name > 0 || mark > 0); }
};

struct Header
{
    int first = 0, last = 0;
    QList<Table> tables;
};

class SheetReader
{
public:
    explicit SheetReader(const AiExcelSheetSnapshot &sheet) : sh(sheet)
    {
        static const QRegularExpression refRe(QStringLiteral("^\\$?([A-Z]{1,3})\\$?([0-9]+):\\$?([A-Z]{1,3})\\$?([0-9]+)$"), QRegularExpression::CaseInsensitiveOption);
        for (const QString &m : sh.merges) {
            const auto x = refRe.match(m.trimmed());
            if (!x.hasMatch()) continue;
            const int r1 = x.captured(2).toInt(), r2 = qMin(x.captured(4).toInt(), sh.maxRow);
            const int c1 = columnNumber(x.captured(1)), c2 = qMin(columnNumber(x.captured(3)), sh.maxCol);
            for (int r = r1; r <= r2; ++r) for (int c = c1; c <= c2; ++c) merged.insert(key(r, c), {r1, c1, r2, c2});
        }
        for (const AiExcelCellSnapshot &c : sh.cells) if (!shown(c).isEmpty() || !c.formula.isEmpty()) columnsByRow[c.row].append(c.col);
        for (QList<int> &cols : columnsByRow) std::sort(cols.begin(), cols.end());
    }

    struct Area { int r1 = 0, c1 = 0, r2 = 0, c2 = 0; };

    const AiExcelSheetSnapshot &sh;
    QHash<qint64, Area> merged;
    QHash<int, QList<int>> columnsByRow; // columns with content

    static qint64 key(int r, int c) { return (qint64(r) << 20) | c; }
    static int columnNumber(const QString &letters)
    {
        int n = 0;
        for (QChar ch : letters.toUpper()) n = n * 26 + ch.unicode() - 'A' + 1;
        return n;
    }
    static QString columnLetters(int col)
    {
        QString s;
        for (; col > 0; col = (col - 1) / 26) s.prepend(QChar(char16_t(u'A' + (col - 1) % 26)));
        return s;
    }
    static QString shown(const AiExcelCellSnapshot &c) { return c.cachedValue.trimmed(); }

    AiExcelCellSnapshot cell(int r, int c) const { return c > 0 ? sh.cells.value(key(r, c)) : AiExcelCellSnapshot{}; }
    QString text(int r, int c) const { return c > 0 ? shown(cell(r, c)) : QString(); }
    /// Text of the merged area the cell belongs to.
    QString areaText(int r, int c) const
    {
        const auto it = c > 0 ? merged.constFind(key(r, c)) : merged.constEnd();
        return it == merged.constEnd() ? text(r, c) : text(it.value().r1, it.value().c1);
    }
    QString address(int r, int c) const { return sh.name + QLatin1Char('!') + columnLetters(c) + QString::number(r); }
    QString rowText(int r, int c1 = 1, int c2 = 1 << 19) const
    {
        QStringList t;
        for (int c : columnsByRow.value(r)) if (c >= c1 && c <= c2 && !text(r, c).isEmpty()) t.append(text(r, c));
        return t.join(QLatin1Char(' '));
    }
    static bool isNumberText(const QString &t)
    {
        double v = 0.0;
        return AiExcelCellText::readNumber(t, &v) != AiExcelCellText::Reading::NotNumber;
    }

    /// "1 2 3 4 ..." under a header.
    /// A row "1 | 2 | 3" under the header.
    bool isColumnNumbers(int r, int c1, int c2, int least = 3) const
    {
        int next = 1;
        for (int c : columnsByRow.value(r)) {
            if (c < c1 || c > c2) continue;
            if (text(r, c) != QString::number(next)) return false;
            ++next;
        }
        return next > least;
    }

    QString role(const QString &t)
    {
        auto it = roles.constFind(t);
        if (it == roles.constEnd()) it = roles.insert(t, AiExcelSpecReader::headerRole(t));
        return it.value();
    }

    /// True when the row holds words only; a header never contains values or formulas.
    bool wordsOnly(int r) const
    {
        for (int c : columnsByRow.value(r)) {
            const AiExcelCellSnapshot x = cell(r, c);
            if (!x.formula.isEmpty() || x.hasNumeric || x.isError || isNumberText(shown(x))) return false;
        }
        return true;
    }

    bool headerAt(int r, bool firstOnSheet, Header &out)
    {
        const QList<int> cols = columnsByRow.value(r);
        if (cols.size() < 2 || !wordsOnly(r)) return false;
        QSet<QString> found;
        int withRole = 0;
        for (int c : cols) {
            const QString t = text(r, c);
            const QString x = t.size() <= 200 ? role(t) : QString();
            if (x.isEmpty()) continue;
            found.insert(x);
            ++withRole;
        }
        const bool named = found.contains(QStringLiteral("name")) || found.contains(QStringLiteral("mark"));
        if (found.size() < 2 || (!named && !found.contains(QStringLiteral("qty")))) return false;

        out = Header{};
        out.first = out.last = r;
        for (int c = 1; c <= sh.maxCol; ++c) {
            const auto it = merged.constFind(key(r, c));
            if (it != merged.constEnd() && it.value().r2 <= r + 4) out.last = qMax(out.last, it.value().r2);
        }
        if (out.last == r && r < sh.maxRow && wordsOnly(r + 1) && !columnsByRow.value(r + 1).isEmpty()) {
            // A second line of captions: under wide captions, or the same captions in another language.
            const QList<Table> above = tablesFrom(r, r);
            const int nameCol = above.isEmpty() ? -1 : qMax(above.first().name, above.first().mark);
            int roleCount = 0, underWide = 0;
            const QList<int> next = columnsByRow.value(r + 1);
            for (int c : next) {
                if (!role(text(r + 1, c)).isEmpty()) ++roleCount;
                const auto it = merged.constFind(key(r, c));
                if ((it != merged.constEnd() && it.value().c2 > it.value().c1) || text(r, c).isEmpty()) ++underWide;
            }
            const bool repeat = roleCount >= 2 && roleCount * 10 >= next.size() * 6;
            const bool captions = nameCol > 0 && text(r + 1, nameCol).isEmpty() && underWide == next.size() && next.size() >= 2;
            if (repeat || captions) out.last = r + 1;
        }
        out.tables = tablesFrom(out.first, out.last);
        if (out.tables.isEmpty()) return false;
        // Below an existing table a row of words is a new header only when that is evident.
        if (!firstOnSheet && found.size() < 3 && withRole < cols.size() && !(named && found.contains(QStringLiteral("qty")))) return false;
        if (out.last < sh.maxRow && isColumnNumbers(out.last + 1, 1, sh.maxCol)) ++out.last;
        return true;
    }

    QList<Table> tablesFrom(int r1, int r2)
    {
        QHash<int, QString> heads, rolesByCol;
        for (int c = 1; c <= sh.maxCol; ++c) {
            QStringList parts;
            for (int r = r1; r <= r2; ++r) {
                if (isColumnNumbers(r, 1, sh.maxCol)) continue;
                const QString t = areaText(r, c);
                if (!t.isEmpty() && !parts.contains(t)) parts.append(t);
            }
            if (parts.isEmpty()) continue;
            heads.insert(c, parts.join(QLatin1Char(' ')));
            rolesByCol.insert(c, role(heads.value(c)));
        }
        auto tableFollows = [&](int from) {
            bool named = false, counted = false;
            for (int c = from; c <= sh.maxCol; ++c) {
                named = named || rolesByCol.value(c) == QLatin1String("name");
                counted = counted || rolesByCol.value(c) == QLatin1String("qty");
            }
            return named && counted;
        };
        QList<Table> out;
        Table t;
        bool nameIsItem = false;
        auto close = [&](int lastCol) {
            t.col2 = lastCol;
            if (t.code < 0) t.code = t.designation;
            for (int c = t.col1; c <= lastCol; ++c) if (heads.contains(c)) t.heads.insert(c, heads.value(c));
            if (t.name < 0 && t.mark > 0) {
                t.name = t.mark;
                t.mark = -1;
            }
            if (t.valid()) out.append(t);
        };
        for (int c = 1; c <= sh.maxCol; ++c) {
            const QString x = rolesByCol.value(c);
            if (x.isEmpty()) continue;
            if ((x == QLatin1String("name") || x == QLatin1String("pos")) && t.name > 0 && !t.qty.isEmpty() && tableFollows(c)) {
                close(c - 1);
                t = Table{};
                t.col1 = c;
            }
            const QString low = heads.value(c).trimmed().toLower();
            if (x == QLatin1String("name")) {
                // "Item | Description": Item is the position number when a description follows.
                const bool better = t.name > 0 && low.contains(QStringLiteral("наименован")) && !t.heads.value(-1).contains(QStringLiteral("наименован"));
                if (t.name < 0 || nameIsItem || better) {
                    if (nameIsItem && t.pos < 0) t.pos = t.name;
                    t.name = c;
                    t.heads.insert(-1, low);
                    nameIsItem = low == QLatin1String("item");
                }
            } else if (x == QLatin1String("qty")) {
                t.qty.append(c);
            } else {
                int *slot = x == QLatin1String("mark") ? &t.mark : x == QLatin1String("code") ? &t.code : x == QLatin1String("designation") ? &t.designation
                    : x == QLatin1String("unit") ? &t.unit : x == QLatin1String("pos") ? &t.pos : x == QLatin1String("cost_unit") ? &t.costUnit
                    : x == QLatin1String("cost_total") ? &t.costTotal : nullptr;
                if (slot && *slot < 0) *slot = c;
            }
        }
        close(sh.maxCol);
        return out;
    }

private:
    QHash<QString, QString> roles;
};

struct Quantity
{
    QString type = QStringLiteral("empty");
    bool reliable = false;
    double value = 0.0;
    QString unit;
    QString problem;
    int col = -1;
};

Quantity readQuantity(const SheetReader &rd, int row, int col, QChar comma)
{
    Quantity q;
    q.col = col;
    const AiExcelCellSnapshot c = rd.cell(row, col);
    const QString shown = SheetReader::shown(c);
    const QString at = rd.address(row, col);
    const bool formula = !c.formula.isEmpty();
    if (c.isError) {
        q.type = QStringLiteral("error");
        q.problem = QStringLiteral("Ошибка Excel (%1) в ячейке %2.").arg(shown, at);
        return q;
    }
    if (formula && (!c.hasCachedValue || shown.isEmpty())) {
        q.type = QStringLiteral("formula_uncertain");
        q.problem = QStringLiteral("Формула =%1 в %2 не имеет кэшированного значения <v> (пересчёт не выполнялся).").arg(c.formula, at);
        return q;
    }
    if (shown.isEmpty()) return q;
    if (c.isDate) {
        q.type = QStringLiteral("text");
        q.problem = QStringLiteral("Количество в %1 показано как дата (Excel мог превратить дробь в дату); исходное число неизвестно.").arg(at);
        return q;
    }
    q.type = formula ? QStringLiteral("formula_cached") : QStringLiteral("number");
    if (c.hasNumeric) {
        q.reliable = true;
        q.value = c.numericValue;
        return q;
    }
    static const QRegularExpression withUnit = rx(QStringLiteral("^([+\\-\\x{2212}]?[0-9][0-9 .,\\x{00A0}\\x{202F}]*?) ?(%1)$").arg(unitPattern()));
    QString number = shown;
    const auto m = withUnit.match(shown);
    if (m.hasMatch()) {
        number = m.captured(1).trimmed();
        q.unit = m.captured(2);
    }
    const AiExcelCellText::Reading reading = AiExcelCellText::readNumber(number, &q.value);
    if (reading == AiExcelCellText::Reading::Ambiguous) {
        if (comma == QLatin1Char(',')) q.value = QString(number).remove(QLatin1Char(',')).toDouble();
        if (comma.isNull()) {
            q.type = QStringLiteral("text");
            q.problem = QStringLiteral("Количество «%1» в %2 можно прочитать как %3 или как %4; уточните разделитель.")
                            .arg(shown, at, AiExcelCellText::numberText(q.value), QString(number).remove(QLatin1Char(',')));
            return q;
        }
    }
    if (reading == AiExcelCellText::Reading::NotNumber) {
        q.type = formula ? QStringLiteral("formula_uncertain") : QStringLiteral("text");
        q.problem = formula
            ? QStringLiteral("Формула =%1 в %2 не содержит числового кэша (неизвестные формулы не исполняются).").arg(c.formula, at)
            : QStringLiteral("Нечисловое количество '%1' в %2.").arg(shown, at);
        return q;
    }
    q.reliable = true;
    return q;
}

} // namespace

QString AiExcelSpecReader::headerRole(const QString &headerText)
{
    const QString h = normalized(headerText);
    if (h.isEmpty()) return {};
    auto has = [&](const QString &pattern) { return h.contains(rx(pattern)); };

    static const QRegularExpression cost = rx(QStringLiteral("стоимост|\\bцен[аы]\\b|\\bсумма\\b|\\bprice\\b|\\bcost\\b|\\bamount\\b"));
    static const QRegularExpression perUnit = rx(QStringLiteral("\\bед\\b|единиц|за 1|\\bцен|price|unit|\\b1 ?%1(?: |,|$)").arg(unitPattern()));
    static const QRegularExpression overall = rx(QStringLiteral("всего|итого|общ|total|сумма|amount"));
    if (h.contains(cost)) return h.contains(overall) || !h.contains(perUnit) ? QStringLiteral("cost_total") : QStringLiteral("cost_unit");
    if (has(QStringLiteral("\\bмасс[аы]|\\bвес\\b|\\bweight\\b|\\bmass\\b"))) return QStringLiteral("mass");
    if (has(QStringLiteral("поставщик|изготовит|производител|supplier|manufacturer|vendor|\\bзавод"))) return QStringLiteral("supplier");
    if (has(QStringLiteral("^(?:примечан|прим\\.?$|remark|note|comment|комментар)"))) return QStringLiteral("note");
    if (h.contains(QStringLiteral("обозначение документа"))) return QStringLiteral("mark");
    if (has(QStringLiteral("\\bпоз(?:иция|\\b)")) && h.contains(QStringLiteral("марка"))) return QStringLiteral("pos"); // ГОСТ 21.501: "Марка, поз."
    if (h.contains(QStringLiteral("тип, марка"))) return QStringLiteral("mark");
    if (has(QStringLiteral("^(?:код|шифр|артикул|part (?:number|no)|code\\b|каталожный)|код продук|артикул"))) return QStringLiteral("code");
    if (has(QStringLiteral("^(?:наименование )?(?:ед\\b|единиц|units?$|uom$|unit of)|ед\\.? ?изм|единиц[аы] измер"))) return QStringLiteral("unit");

    // "Кол-во жил", "Кол. уч.", "Кол-во листов" count something else.
    static const QRegularExpression qty = rx(QStringLiteral(
        "\\bкол-?во\\b|\\bколичеств|^кол[.\\-]*(?:$|[ ,(])|\\bкол\\.|\\bqty\\b|\\bquantity\\b|^quant\\.?$"
        "|^(?:общий |проектный )?об[ъь]емы?(?: работ| по проекту| всего| итого)?(?:$| ?[,.(])"));
    static const QRegularExpression otherCount = rx(QStringLiteral("кол[а-я.\\-]* ?(?:жил|полюс|фаз|уч|лист|стр|модул|контакт|групп)"));
    if (h.contains(qty) && !h.contains(otherCount)) return QStringLiteral("qty");

    if (has(QStringLiteral("наименован|оборудован|^описание|^вид(?:ы)? работ|^номенклатура|^материал(?:ы)?$|^item$|description|^name$"))) return QStringLiteral("name");
    if (has(QStringLiteral("марка|^тип(?:$|[ ,./])|^модель|^(?:type|mark|model)$"))) return QStringLiteral("mark");
    if (has(QStringLiteral("^обозначение"))) return QStringLiteral("designation");
    if (has(QStringLiteral("^поз|^№|^n ?п/?п|^п/п|^(?:pos|no|item no)\\.?$|^номер п/п"))) return QStringLiteral("pos");
    if (h.contains(QStringLiteral("единиц"))) return QStringLiteral("unit");
    return {};
}

QString AiExcelSpecReader::headerUnit(const QString &headerText)
{
    static const QRegularExpression re = rx(QStringLiteral("[,(] ?(%1) ?\\)?$").arg(unitPattern()));
    return re.match(normalized(headerText)).captured(1);
}

bool AiExcelSpecReader::isTotalLabel(const QString &cellText)
{
    static const QRegularExpression re = rx(QStringLiteral(
        "^(?:итого|всего|итог|(?:sub|grand )?total(?: (?:for|by|cost|amount|sum).*)?[:. ]*$|в том числе ндс|в т\\.? ?ч\\.? ндс|ндс\\b|к оплате|общая стоимость|сумма (?:с|без) ндс|сумма[:. ]*$)"));
    return normalized(cellText).contains(re);
}

QString AiExcelProEngine::classifySpecHeader(const QString &headerLower)
{
    static const QSet<QString> known = {QStringLiteral("mark"), QStringLiteral("name"), QStringLiteral("qty"),
                                        QStringLiteral("unit"), QStringLiteral("code"), QStringLiteral("pos")};
    const QString role = AiExcelSpecReader::headerRole(headerLower);
    if (known.contains(role)) return role;
    // Callers decide themselves about counts of other things ("Кол-во страниц").
    static const QRegularExpression count = rx(QStringLiteral("кол-во|количеств|^кол\\."));
    return role.isEmpty() && headerLower.contains(count) ? QStringLiteral("qty") : QString();
}

bool AiExcelProEngine::extractSpecificationItems(const QString &filePath,
                                                 const QJsonObject &options,
                                                 AiExcelSpecExtractResult &out,
                                                 QString *errOut)
{
    out = AiExcelSpecExtractResult{};
    out.filePath = filePath;
    auto cancelled = [&]() {
        if (!AiToolCancellation::isCancelled()) return false;
        out = AiExcelSpecExtractResult{};
        if (errOut) *errOut = QStringLiteral("Чтение спецификации Excel остановлено пользователем.");
        return true;
    };
    if (cancelled()) return false;
    QList<AiExcelSheetSnapshot> book;
    if (!readWorkbookForCompare(filePath, book, errOut)) return false;

    const bool includeHidden = options.value(QStringLiteral("include_hidden")).toBool(false);
    const QString askedQty = options.value(QStringLiteral("qty_column")).toString().trimmed();
    QStringList allText;
    out.complete = true;

    for (const AiExcelSheetSnapshot &sh : book) {
        AiExcelSpecSheetSummary sum;
        sum.name = sh.name;
        sum.hidden = sh.hidden;
        sum.totalRows = sh.maxRow;
        sum.totalCols = sh.maxCol;
        sum.templateKind = QStringLiteral("simple_spec");
        if (sh.hidden && !includeHidden) {
            sum.skippedHiddenRows = sh.maxRow;
            out.totalHiddenRowsSkipped += sh.maxRow;
            if (!sh.cells.isEmpty()) out.warnings.append(QStringLiteral("Скрытый лист «%1» не прочитан.").arg(sh.name));
            out.sheets.append(sum);
            continue;
        }

        SheetReader rd(sh);
        auto skip = [&](int row, const char *reason, const QString &text) {
            out.skippedRows.append({sh.name, row, QLatin1String(reason), text});
        };

        // 1. Every header of the sheet: tables may follow each other and stand side by side.
        QList<Header> headers;
        for (int r = 1; r <= sh.maxRow; ++r) {
            if ((r % 256) == 0 && cancelled()) return false;
            if (!includeHidden && sh.hiddenRows.contains(r)) continue;
            Header h;
            if (!rd.headerAt(r, headers.isEmpty(), h)) continue;
            headers.append(h);
            r = h.last;
        }
        for (int i = 0; i < headers.size(); ++i) {
            Header &h = headers[i];
            const int end = i + 1 < headers.size() ? headers.at(i + 1).first - 1 : sh.maxRow;
            sum.tablesCount += h.tables.size();
            for (Table &t : h.tables) {
                QStringList texts;
                for (int c : t.qty) for (int r = h.last + 1; r <= end; ++r) if (!rd.text(r, c).isEmpty()) texts.append(rd.text(r, c));
                t.comma = AiExcelCellText::commaMeaning(texts);
                t.chosenQty = t.qty.size() == 1 ? t.qty.first() : -1;
                if (t.chosenQty < 0) {
                    QList<int> asked, overall;
                    static const QRegularExpression total = rx(QStringLiteral("всего|итого|общ|total"));
                    for (int c : t.qty) {
                        if (!askedQty.isEmpty() && (askedQty.compare(SheetReader::columnLetters(c), Qt::CaseInsensitive) == 0 ||
                                                    t.heads.value(c).contains(askedQty, Qt::CaseInsensitive))) asked.append(c);
                        if (t.heads.value(c).contains(total)) overall.append(c);
                    }
                    if (asked.size() == 1) t.chosenQty = asked.first();
                    else if (overall.size() == 1) t.chosenQty = overall.first();
                    if (asked.size() != 1 && i == 0) {
                        out.warnings.append(t.chosenQty > 0
                            ? QStringLiteral("Лист «%1»: столбцов количества %2, взят «%3» (%4).").arg(sh.name).arg(t.qty.size()).arg(t.heads.value(t.chosenQty), SheetReader::columnLetters(t.chosenQty))
                            : QStringLiteral("Лист «%1»: столбцов количества %2 и общего среди них нет; строки с разными значениями требуют уточнения.").arg(sh.name).arg(t.qty.size()));
                    }
                }
                t.qtyUnit = AiExcelSpecReader::headerUnit(t.heads.value(t.chosenQty > 0 ? t.chosenQty : t.qty.first()));
            }
        }
        if (!headers.isEmpty()) {
            sum.headerRowStart = headers.first().first;
            sum.headerRowEnd = headers.first().last;
            const Table &t = headers.first().tables.first();
            if (t.pos > 0 && (t.mark > 0 || t.code > 0)) sum.templateKind = QStringLiteral("gost_21_110");
        }

        // 2. Rows. Each non-empty one becomes an item, an uncertain item or a skipped row with a reason.
        int current = -1;
        int unreadRows = 0, hiddenWithNumbers = 0;
        QString baseName, lastMark, lastUnit;
        const int dataStart = sum.headerRowEnd + 1;
        for (int r = 1; r <= sh.maxRow; ++r) {
            if ((r % 128) == 0 && cancelled()) return false;
            if (r >= dataStart) ++out.totalRowsScanned;
            const QList<int> cols = rd.columnsByRow.value(r);
            const bool hidden = sh.hiddenRows.contains(r);
            if (hidden && !includeHidden) {
                if (r >= dataStart) {
                    ++sum.skippedHiddenRows;
                    ++out.totalHiddenRowsSkipped;
                }
                if (cols.isEmpty()) continue;
                skip(r, "hidden", rd.rowText(r));
                hiddenWithNumbers += std::any_of(cols.begin(), cols.end(), [&](int c) { return rd.cell(r, c).hasNumeric; });
                continue;
            }
            if (cols.isEmpty()) continue;
            const QString rowText = rd.rowText(r);
            if (!rowText.isEmpty()) allText.append(rowText);
            if (current + 1 < headers.size() && r >= headers.at(current + 1).first) {
                ++current;
                baseName.clear();
                lastMark.clear();
                lastUnit.clear();
            }
            if (current < 0) {
                skip(r, headers.isEmpty() ? "no_table" : "above_table", rowText);
                int numbers = 0, words = 0;
                for (int c : cols) {
                    if (rd.cell(r, c).isDate) continue;
                    if (rd.cell(r, c).hasNumeric || SheetReader::isNumberText(rd.text(r, c)) || rd.text(r, c).isEmpty()) ++numbers;
                    else ++words;
                }
                if (numbers > 0 && words > 0 && (headers.isEmpty() || numbers + words > 2)) ++unreadRows;
                continue;
            }
            if (r <= headers.at(current).last) {
                skip(r, "header", rowText);
                continue;
            }

            for (const Table &t : headers.at(current).tables) {
                const QString here = rd.rowText(r, t.col1, t.col2);
                const bool any = std::any_of(cols.begin(), cols.end(), [&](int c) { return c >= t.col1 && c <= t.col2; });
                if (!any) continue;
                if (rd.isColumnNumbers(r, t.col1, t.col2, r == headers.at(current).last + 1 ? 2 : 3) && SheetReader::isNumberText(rd.text(r, t.name))) {
                    skip(r, "column_numbers", here);
                    continue;
                }

                // Texts, taking a merged area once: name and mark may share one wide cell.
                const auto nameArea = rd.merged.constFind(SheetReader::key(r, t.name));
                auto value = [&](int c) {
                    if (c <= 0) return QString();
                    const auto a = rd.merged.constFind(SheetReader::key(r, c));
                    if (a != rd.merged.constEnd() && c != t.name && a.value().c1 != c) return QString();
                    return rd.areaText(r, c);
                };
                QString name = value(t.name), mark = value(t.mark), code = value(t.code), unit = value(t.unit);
                const QString pos = value(t.pos);

                QString firstWords;
                for (int c : cols) {
                    if (c < t.col1 || c > t.col2 || rd.text(r, c).isEmpty() || SheetReader::isNumberText(rd.text(r, c))) continue;
                    // The label of a total stands before the numbers; "всего по проекту 5" in a remark is not one.
                    if (name.isEmpty() && mark.isEmpty() && code.isEmpty() && c < t.qty.first()) firstWords = rd.text(r, c);
                    break;
                }
                const bool english = normalized(name + firstWords).contains(QLatin1String("total"));
                bool total = AiExcelSpecReader::isTotalLabel(name) || AiExcelSpecReader::isTotalLabel(pos) || AiExcelSpecReader::isTotalLabel(firstWords) ||
                    (name.isEmpty() && (AiExcelSpecReader::isTotalLabel(mark) || AiExcelSpecReader::isTotalLabel(code)));
                if (total && english && !(unit.isEmpty() && mark.isEmpty()) ) total = false;

                // The quantity: one column, or several that agree
                QList<Quantity> found;
                for (int c : t.chosenQty > 0 ? QList<int>{t.chosenQty} : t.qty) {
                    const Quantity q = readQuantity(rd, r, c, t.comma);
                    if (q.type != QLatin1String("empty")) found.append(q);
                }
                Quantity q = found.value(0);
                if (found.size() > 1) {
                    bool same = true;
                    QStringList list;
                    for (const Quantity &x : found) {
                        same = same && x.reliable && x.value == q.value;
                        list.append(QStringLiteral("%1 = %2").arg(t.heads.value(x.col), rd.text(r, x.col)));
                    }
                    if (!same) {
                        q.reliable = false;
                        q.type = QStringLiteral("text");
                        q.problem = QStringLiteral("Несколько количеств в строке %1!%2: %3. Укажите нужный столбец (qty_column).").arg(sh.name).arg(r).arg(list.join(QStringLiteral("; ")));
                    }
                }
                if (q.col < 0) q.col = t.chosenQty > 0 ? t.chosenQty : t.qty.first();
                const bool hasQty = q.type != QLatin1String("empty");
                const AiExcelCellSnapshot qtyCell = rd.cell(r, q.col);

                static const QRegularExpression sumRe(QStringLiteral("^=?\\s*(?:SUM|SUBTOTAL)\\("), QRegularExpression::CaseInsensitiveOption);
                if (total || (name.isEmpty() && mark.isEmpty() && code.isEmpty() && qtyCell.formula.contains(sumRe))) {
                    ++sum.skippedTotalsRows;
                    ++out.totalTotalsRowsSkipped;
                    skip(r, "total", here);
                    continue;
                }
                const bool banner = nameArea != rd.merged.constEnd() && nameArea.value().c2 - nameArea.value().c1 >= 2 && nameArea.value().r1 == r;
                const auto qtyArea = rd.merged.constFind(SheetReader::key(r, q.col));
                const bool sharedQty = !hasQty && qtyArea != rd.merged.constEnd() && qtyArea.value().r1 < r && !rd.text(qtyArea.value().r1, qtyArea.value().c1).isEmpty();
                const AiExcelCellSnapshot unitCostCell = rd.cell(r, t.costUnit), totalCostCell = rd.cell(r, t.costTotal);
                const bool hasCost = !SheetReader::shown(unitCostCell).isEmpty() || !SheetReader::shown(totalCostCell).isEmpty();
                static const QRegularExpression digit(QStringLiteral("[0-9.,+-]"));
                const bool described = !unit.isEmpty() || !mark.isEmpty() || !code.isEmpty() || hasCost;
                if ((!hasQty && !sharedQty && (banner || !described)) || (name.isEmpty() && mark.isEmpty() && code.isEmpty() && !q.reliable && !sharedQty &&
                     q.type != QLatin1String("error") && q.type != QLatin1String("formula_uncertain") && !rd.text(r, q.col).left(1).contains(digit))) {
                    ++sum.skippedSectionRows;
                    skip(r, "section", here);
                    continue;
                }

                // "То же" and ditto marks repeat the row above.
                static const QRegularExpression ditto = rx(QStringLiteral("^(?:то же|тоже|[-–—]? ?[\"”»] ?[-–—]?|[-–—]? ?// ?[-–—]?)$"));
                if (mark.contains(ditto)) mark = lastMark;
                if (unit.contains(ditto)) unit = lastUnit;
                static const QRegularExpression sameName = rx(QStringLiteral("^(?:то же|тоже)\\b[ ,.:;-]*"));
                QString fullName = name;
                if (name.contains(ditto) || name.contains(sameName)) {
                    const QString rest = name.contains(ditto) ? QString() : QString(name).remove(sameName);
                    if (!baseName.isEmpty()) fullName = rest.isEmpty() ? baseName : baseName + QStringLiteral(", ") + rest;
                } else if (!name.isEmpty()) {
                    baseName = name;
                }
                lastMark = mark;
                lastUnit = unit;

                AiExcelSpecItem item;
                item.sheet = sh.name;
                item.sheetHidden = sh.hidden;
                item.row = r;
                item.position = pos;
                item.name = !name.isEmpty() ? name : !mark.isEmpty() ? mark : code;
                item.fullName = !fullName.isEmpty() ? fullName : item.name;
                item.mark = mark;
                item.code = code;
                item.unit = !unit.isEmpty() ? unit : !q.unit.isEmpty() ? q.unit : t.qtyUnit;
                item.nameRef = SheetReader::columnLetters(t.name) + QString::number(r);
                item.qtyRef = SheetReader::columnLetters(q.col) + QString::number(r);
                item.unitRef = t.unit > 0 ? SheetReader::columnLetters(t.unit) + QString::number(r) : QString();
                item.qtyAddress = rd.address(r, q.col);
                item.qtyFormula = qtyCell.formula.isEmpty() ? QString() : QLatin1Char('=') + qtyCell.formula;
                item.qtyHasCachedValue = qtyCell.hasCachedValue;
                item.qtyCachedValue = qtyCell.cachedValue;
                item.qtyValueType = q.type;
                item.hasReliableQty = q.reliable;
                item.qty = q.reliable ? q.value : 0.0;
                item.uncertaintyReason = q.problem;
                item.isHiddenRow = hidden;
                item.templateKind = sum.templateKind;
                auto cost = [&](const AiExcelCellSnapshot &c, bool &has, double &v) {
                    if (c.isError || c.isDate) return;
                    if (c.hasNumeric) {
                        has = true;
                        v = c.numericValue;
                    } else {
                        has = AiExcelCellText::readNumber(SheetReader::shown(c), &v) == AiExcelCellText::Reading::Exact;
                    }
                };
                cost(unitCostCell, item.hasUnitCost, item.unitCost);
                cost(totalCostCell, item.hasTotalCost, item.totalCost);

                if (item.hasReliableQty && !q.unit.isEmpty() && !unit.isEmpty() && normalized(q.unit).remove(QLatin1Char('.')) != normalized(unit).remove(QLatin1Char('.'))) {
                    item.hasReliableQty = false;
                    item.qtyValueType = QStringLiteral("text");
                    item.uncertaintyReason = QStringLiteral("В %1 указано «%2», а единица измерения строки «%3».").arg(item.qtyAddress, SheetReader::shown(qtyCell), unit);
                } else if (sharedQty) {
                    item.uncertaintyReason = QStringLiteral("Количество для строки %1!%2 объединено со строкой %3; оно учтено там один раз.").arg(sh.name).arg(r).arg(qtyArea.value().r1);
                } else if (!hasQty) {
                    item.uncertaintyReason = QStringLiteral("Пустое значение количества в %1 для позиции «%2».").arg(item.qtyAddress, item.name);
                } else if (item.name.isEmpty()) {
                    item.hasReliableQty = false;
                    item.uncertaintyReason = QStringLiteral("Количество %1 в %2 указано без наименования.").arg(rd.text(r, q.col), item.qtyAddress);
                }

                if (item.hasReliableQty) {
                    ++sum.itemsCount;
                    out.items.append(item);
                } else {
                    ++sum.uncertainCount;
                    out.uncertainItems.append(item);
                    out.hasUncertainQuantities = true;
                }
            }
        }

        if (hiddenWithNumbers > 0) {
            out.warnings.append(QStringLiteral("Лист «%1»: скрытых строк с числами %2, они не учтены.").arg(sh.name).arg(hiddenWithNumbers));
        }
        if (unreadRows >= 2) {
            out.complete = false;
            out.warnings.append(headers.isEmpty()
                ? QStringLiteral("Лист «%1»: таблица с числами не прочитана (строк: %2), не найдены столбцы наименования и количества.").arg(sh.name).arg(unreadRows)
                : QStringLiteral("Лист «%1»: выше строки %2 есть таблица с числами (строк: %3), она не прочитана.").arg(sh.name).arg(sum.headerRowStart).arg(unreadRows));
        }
        out.sheets.append(sum);
    }

    out.allText = allText.join(QLatin1Char('\n'));
    return true;
}
