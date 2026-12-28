#include "AiReconciliationEngine.h"
#include "AiExcelProEngine.h"

#include <QMap>
#include <QRegularExpression>
#include <QtMath>
#include <algorithm>

namespace {

bool isIgnoredTechnicalBlock(const QString &name, const QStringList &extraPatterns)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('*'))) {
        return true;
    }
    if (trimmed.contains(QStringLiteral("STAMP"), Qt::CaseInsensitive) ||
        trimmed.contains(QStringLiteral("ШТАМП"), Qt::CaseInsensitive) ||
        trimmed.contains(QStringLiteral("FORMAT"), Qt::CaseInsensitive) ||
        trimmed.contains(QStringLiteral("РАМКА"), Qt::CaseInsensitive)) {
        return true;
    }
    for (const QString &pat : extraPatterns) {
        const QString p = pat.trimmed();
        if (!p.isEmpty() && trimmed.contains(p, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

QString foldHomoglyphsUpper(QString s)
{
    s = s.toUpper();
    s.replace(QChar(0x0401), QChar(0x0415)); // Ё -> Е
    s.replace(QChar(0x0410), QLatin1Char('A')); // А
    s.replace(QChar(0x0412), QLatin1Char('B')); // В
    s.replace(QChar(0x0421), QLatin1Char('C')); // С
    s.replace(QChar(0x0415), QLatin1Char('E')); // Е
    s.replace(QChar(0x041D), QLatin1Char('H')); // Н
    s.replace(QChar(0x041A), QLatin1Char('K')); // К
    s.replace(QChar(0x041C), QLatin1Char('M')); // М
    s.replace(QChar(0x041E), QLatin1Char('O')); // О
    s.replace(QChar(0x0420), QLatin1Char('P')); // Р
    s.replace(QChar(0x0422), QLatin1Char('T')); // Т
    s.replace(QChar(0x0425), QLatin1Char('X')); // Х
    s.replace(QChar(0x0423), QLatin1Char('Y')); // У
    s.replace(QChar(0x00D7), QLatin1Char('X')); // ×
    for (const char16_t diameter : {u'\u00D8', u'\u2300', u'\u2205', u'\u03A6'}) s.replace(QChar(diameter), QChar(0x0424)); // Ø ⌀ ∅ Φ -> Ф
    return s;
}

bool matchGroupRangeExpression(const QString &val, int *spanOut = nullptr)
{
    static const QRegularExpression rangeRe(QStringLiteral("^([A-Za-zА-Яа-яЁё_-]*)(\\d+)\\s*(?:\\.\\.|\\-|—)\\s*\\1(\\d+)$"));
    const auto m = rangeRe.match(val.trimmed());
    if (!m.hasMatch()) return false;
    const int startIdx = m.captured(2).toInt();
    const int endIdx = m.captured(3).toInt();
    const int span = qAbs(endIdx - startIdx) + 1;
    if (span < 2 || span > 1000) return false;
    if (spanOut) *spanOut = span;
    return true;
}

QString resolveEffectiveInsertBlockName(const AiReconcileDwgInsert &ins)
{
    const QString eff = ins.effectiveBlockName.trimmed();
    if (!eff.isEmpty() && !eff.startsWith(QLatin1Char('*'))) {
        return eff;
    }
    const QString attrEff = ins.attributes.value(QStringLiteral("effective_block_name")).toString().trimmed();
    if (!attrEff.isEmpty() && !attrEff.startsWith(QLatin1Char('*'))) {
        return attrEff;
    }
    const QString attrEffUp = ins.attributes.value(QStringLiteral("EFFECTIVE_BLOCK_NAME")).toString().trimmed();
    if (!attrEffUp.isEmpty() && !attrEffUp.startsWith(QLatin1Char('*'))) {
        return attrEffUp;
    }
    const QString nm = ins.name.trimmed();
    if (!nm.isEmpty() && !nm.startsWith(QLatin1Char('*'))) {
        return nm;
    }
    const QString bn = ins.blockName.trimmed();
    if (!bn.isEmpty() && !bn.startsWith(QLatin1Char('*'))) {
        return bn;
    }
    return !nm.isEmpty() ? nm : bn;
}

QString resolveInsertSemanticKey(const AiReconcileDwgInsert &ins,
                                 const QSet<QString> &specKeys,
                                 const QHash<QString, QString> &dictMap,
                                 QString *rawAttrKeyUsedOut = nullptr)
{
    const QString fallback = resolveEffectiveInsertBlockName(ins);
    // Measured quantities (length/area/volume) carry their explicit semantic name in ins.name / MARK
    static const QStringList kHighPriorityAttrs = {
        QStringLiteral("MARK"), QStringLiteral("МАРКА"),
        QStringLiteral("TYPE"), QStringLiteral("ТИП"),
        QStringLiteral("MODEL"), QStringLiteral("МОДЕЛЬ"),
        QStringLiteral("CODE"), QStringLiteral("КОД"),
        QStringLiteral("НАИМЕНОВАНИЕ"), QStringLiteral("NAME"),
        QStringLiteral("DN")
    };
    static const QStringList kLowPriorityAttrs = {
        QStringLiteral("POS"), QStringLiteral("ПОЗ"), QStringLiteral("TAG")
    };

    auto lookupAttr = [&](const QStringList &keys, QString *matchedKeyOut) -> QString {
        QHash<QString, QString> upperAttrs;
        for (auto it = ins.attributes.constBegin(); it != ins.attributes.constEnd(); ++it) {
            const QString val = it.value().toVariant().toString().trimmed();
            if (!val.isEmpty()) {
                upperAttrs.insert(it.key().trimmed().toUpper(), val);
            }
        }
        for (const QString &k : keys) {
            const auto it = upperAttrs.constFind(k);
            if (it == upperAttrs.constEnd()) continue;
            const QString &val = it.value();
            if (matchGroupRangeExpression(val)) continue; // "QF1..QF4" is a multiplier, not item identity
            if (matchedKeyOut) *matchedKeyOut = k;
            return val;
        }
        return {};
    };

    QString matchedKey;
    QString highVal = lookupAttr(kHighPriorityAttrs, &matchedKey);
    if (!highVal.isEmpty()) {
        // Combine MARK + DN if MARK doesn't already carry DN and DN is present? Keep pure MARK when present.
        if (rawAttrKeyUsedOut) *rawAttrKeyUsedOut = matchedKey;
        return highVal;
    }

    QString lowVal = lookupAttr(kLowPriorityAttrs, &matchedKey);
    if (!lowVal.isEmpty()) {
        const QString normLow = AiReconciliationEngine::normalizeKey(lowVal);
        const QString normFb = AiReconciliationEngine::normalizeKey(fallback);
        const bool lowKnown = specKeys.contains(normLow) || dictMap.contains(normLow);
        const bool fbKnown = specKeys.contains(normFb) || dictMap.contains(normFb);
        if (!lowKnown && fbKnown) {
            return fallback;
        }
        if (rawAttrKeyUsedOut) *rawAttrKeyUsedOut = matchedKey;
        return lowVal;
    }

    return fallback;
}

double resolveInsertMultiplier(const AiReconcileDwgInsert &ins, QString *noteOut)
{
    if (ins.groupMultiplier > 0.0) {
        return ins.groupMultiplier;
    }
    // Check explicit numeric count/quantity attributes first
    static const QStringList kQtyAttrKeys = {
        QStringLiteral("QTY"), QStringLiteral("COUNT"),
        QStringLiteral("КОЛ"), QStringLiteral("КОЛ_ВО"), QStringLiteral("QUANTITY")
    };
    for (auto it = ins.attributes.constBegin(); it != ins.attributes.constEnd(); ++it) {
        const QString upKey = it.key().trimmed().toUpper();
        if (kQtyAttrKeys.contains(upKey)) {
            const QString val = it.value().toVariant().toString().trimmed().replace(QLatin1Char(','), QLatin1Char('.'));
            bool ok = false;
            const double d = val.toDouble(&ok);
            if (ok && d > 0.0 && d <= 10000.0) {
                if (noteOut) *noteOut = QStringLiteral("групповой атрибут %1=%2").arg(upKey).arg(d);
                return d;
            }
        }
    }
    // Check explicit numeric range notation in TAG / MARK / ПОЗ attributes (e.g. "QF1..QF4")
    static const QStringList kRangeAttrKeys = {
        QStringLiteral("TAG"), QStringLiteral("MARK"), QStringLiteral("ПОЗ"), QStringLiteral("POS")
    };
    for (auto it = ins.attributes.constBegin(); it != ins.attributes.constEnd(); ++it) {
        const QString upKey = it.key().trimmed().toUpper();
        if (!kRangeAttrKeys.contains(upKey)) continue;
        const QString val = it.value().toString().trimmed();
        int span = 0;
        if (matchGroupRangeExpression(val, &span)) {
            if (noteOut) *noteOut = QStringLiteral("групповое обозначение %1='%2' (x%3)").arg(upKey, val).arg(span);
            return static_cast<double>(span);
        }
    }
    return 1.0;
}

QStringList splitNormalizedTokens(const QString &raw)
{
    static const QSet<QString> kStopTokens = {
        QStringLiteral("ONLY"), QStringLiteral("ITEM"), QStringLiteral("SPEC"),
        QStringLiteral("TEST"), QStringLiteral("UNIT"), QStringLiteral("TYPE"),
        QStringLiteral("NAME"), QStringLiteral("DWG"),  QStringLiteral("XLSX")
    };
    static const QRegularExpression sepRe(QStringLiteral("[^A-ZА-ЯЁ0-9]+"));
    const QString up = foldHomoglyphsUpper(raw);
    QStringList parts = up.split(sepRe, Qt::SkipEmptyParts);
    QStringList filtered;
    for (const QString &p : parts) {
        if (p.size() >= 4 && !kStopTokens.contains(p)) {
            filtered.append(p);
        }
    }
    return filtered;
}

bool keysAreSimilar(const QString &keyA,
                    const QString &rawA,
                    const QString &keyB,
                    const QString &rawB)
{
    if (keyA.isEmpty() || keyB.isEmpty()) return false;
    if (keyA == keyB) return true;
    // Two marks of one series ("КЛОП-1" and "КЛОП-10") are different items, not two spellings of one.
    static const QRegularExpression series(QStringLiteral("^(\\p{L}+)[-.]?(\\d[\\d.X-]*)$"));
    const auto ma = series.match(keyA), mb = series.match(keyB);
    if (ma.hasMatch() && mb.hasMatch() && ma.captured(1) == mb.captured(1)) return false;
    // "КЛОП-1" is not a part of "КЛОП-10": the number must end where the shorter key ends.
    const auto holds = [](const QString &whole, const QString &part) {
        for (qsizetype at = whole.indexOf(part); at >= 0; at = whole.indexOf(part, at + 1)) {
            const auto digit = [&whole](qsizetype i) { return i >= 0 && i < whole.size() && whole.at(i).isDigit(); };
            const qsizetype end = at + part.size();
            if (!(part.front().isDigit() && digit(at - 1)) && !(part.back().isDigit() && digit(end))) return true;
        }
        return false;
    };
    if (qMin(keyA.size(), keyB.size()) >= 4 && (holds(keyA, keyB) || holds(keyB, keyA))) {
        return true;
    }
    const QStringList tokA = splitNormalizedTokens(rawA);
    const QStringList tokB = splitNormalizedTokens(rawB);
    for (const QString &ta : tokA) {
        if (ta.size() < 4) continue;
        for (const QString &tb : tokB) {
            if (tb.size() < 4) continue;
            if (holds(ta, tb) || holds(tb, ta)) {
                return true;
            }
        }
    }
    return false;
}

struct AggregatedDwgGroup {
    QString canonicalKey;
    QString rawKey;
    QString displayName;
    QString dwgUnit;
    bool viaDictionary = false;
    double totalQty = 0.0;
    QList<AiReconcileDwgInsert> inserts;
    QStringList multiplierNotes;

    /// A name can stand for blocks, for the length and for the area of a layer: only one kind is counted.
    void keepKind(const QString &wantedBase)
    {
        QStringList bases;
        for (const AiReconcileDwgInsert &i : inserts) {
            QString b;
            AiReconciliationEngine::unitToBase(i.unit, b);
            if (!bases.contains(b)) bases << b;
        }
        const QString base = bases.contains(wantedBase) ? wantedBase : bases.contains(QStringLiteral("discrete")) ? QStringLiteral("discrete") : bases.value(0);
        QList<AiReconcileDwgInsert> kept;
        totalQty = 0.0;
        for (const AiReconcileDwgInsert &i : inserts) {
            QString b;
            const double factor = AiReconciliationEngine::unitToBase(i.unit, b);
            if (b != base) continue;
            totalQty += i.groupMultiplier * factor;
            dwgUnit = factor == 1.0 ? i.unit.trimmed() : base;
            kept << i;
        }
        inserts = kept;
    }
};

QJsonArray buildDwgSourcesJson(const QList<AiReconcileDwgInsert> &inserts)
{
    QJsonArray arr;
    for (const AiReconcileDwgInsert &ins : inserts) {
        const QString effName = resolveEffectiveInsertBlockName(ins);
        QJsonObject obj{
            {QStringLiteral("file"), ins.file},
            {QStringLiteral("insert_id"), ins.insertId},
            {QStringLiteral("handle"), ins.handle},
            {QStringLiteral("name"), effName.isEmpty() ? ins.name : effName},
            {QStringLiteral("block_name"), effName.isEmpty() ? ins.blockName : effName},
            {QStringLiteral("effective_block_name"), effName},
            {QStringLiteral("layer"), ins.layer},
            {QStringLiteral("layout"), ins.layout},
            {QStringLiteral("space"), ins.space},
            {QStringLiteral("is_paper_space"), ins.isPaperSpace},
            {QStringLiteral("is_xref"), ins.isXref},
            {QStringLiteral("source_kind"), ins.sourceKind},
            {QStringLiteral("multiplier"), ins.groupMultiplier > 0.0 ? ins.groupMultiplier : 1.0}
        };
        if (!ins.blockName.trimmed().isEmpty() && ins.blockName.trimmed() != effName) {
            obj.insert(QStringLiteral("raw_block_name"), ins.blockName.trimmed());
        }
        if (!ins.xrefName.isEmpty()) obj.insert(QStringLiteral("xref_name"), ins.xrefName);
        if (!ins.fileSha256.isEmpty()) obj.insert(QStringLiteral("file_sha256"), ins.fileSha256);
        arr.append(obj);
    }
    return arr;
}

QJsonArray buildSpecSourcesJson(const QList<AiReconcileSpecSource> &sources)
{
    QJsonArray arr;
    for (const AiReconcileSpecSource &s : sources) {
        QJsonObject obj{
            {QStringLiteral("file"), s.file},
            {QStringLiteral("sheet"), s.sheet},
            {QStringLiteral("row"), s.row},
            {QStringLiteral("name"), s.name},
            {QStringLiteral("mark"), s.mark},
            {QStringLiteral("code"), s.code},
            {QStringLiteral("name_ref"), s.nameRef},
            {QStringLiteral("qty_ref"), s.qtyRef},
            {QStringLiteral("address"), s.address},
            {QStringLiteral("unit"), s.unit},
            {QStringLiteral("qty"), s.qty},
            {QStringLiteral("formula"), s.formula},
            {QStringLiteral("has_cache"), s.hasCache},
            {QStringLiteral("value_type"), s.valueType},
            {QStringLiteral("template_kind"), s.templateKind}
        };
        if (!s.fileSha256.isEmpty()) obj.insert(QStringLiteral("file_sha256"), s.fileSha256);
        arr.append(obj);
    }
    return arr;
}

// ── Specifications in PDF tables ────────────────────────────────────────────
struct PdfSpecColumns {
    int name = -1, mark = -1, code = -1, unit = -1, qty = -1, pos = -1;
    int count = 0;
    bool englishNumbers = false; // "1,250" is one thousand two hundred and fifty
    bool valid() const { return qty >= 0 && (name >= 0 || mark >= 0); }
};

QString pdfHeaderRole(const QString &text)
{
    const QString h = text.toLower().simplified();
    if (h == QStringLiteral("обозначение") || h == QLatin1String("part number") || h == QLatin1String("part no.") ||
        h == QLatin1String("part no") || h == QLatin1String("designation")) {
        return QStringLiteral("code");
    }
    if (h == QLatin1String("item no.") || h == QLatin1String("item no")) return QStringLiteral("pos");
    if (h == QLatin1String("qty.") || h == QLatin1String("quant.")) return QStringLiteral("qty");
    if (h == QLatin1String("uom") || h == QLatin1String("units") || h == QLatin1String("unit of measure")) return QStringLiteral("unit");
    if (h == QLatin1String("type") || h == QLatin1String("mark") || h == QLatin1String("model")) return QStringLiteral("mark");
    const QString role = AiExcelProEngine::classifySpecHeader(h);
    // Page counts of a table of contents and "Кол.уч" of a title block are not item quantities.
    if (role == QLatin1String("qty") &&
        (h.contains(QStringLiteral("стр")) || h.contains(QStringLiteral("лист")) || h.contains(QStringLiteral("уч")) ||
         h.contains(QStringLiteral("page")) || h.contains(QStringLiteral("sheet")))) {
        return {};
    }
    return role;
}

/// Header of up to three text lines starting at `from`; `endOut` is the first data row.
PdfSpecColumns pdfSpecHeader(const QJsonArray &rows, int from, int &endOut)
{
    QStringList joined;
    for (int r = from; r < qMin(from + 3, int(rows.size())); ++r) {
        const QJsonArray cells = rows.at(r).toArray();
        while (joined.size() < cells.size()) joined.append(QString());
        for (int c = 0; c < cells.size(); ++c) {
            joined[c] = (joined.at(c) + QLatin1Char(' ') + cells.at(c).toString()).simplified();
        }
        PdfSpecColumns cols;
        cols.count = int(joined.size());
        for (int c = 0; c < joined.size(); ++c) {
            const QString role = pdfHeaderRole(joined.at(c));
            const bool item = role == QLatin1String("name") && joined.at(c).compare(QLatin1String("item"), Qt::CaseInsensitive) == 0;
            if (role == QLatin1String("name")) {
                const bool overItem = cols.name >= 0 && joined.at(cols.name).compare(QLatin1String("item"), Qt::CaseInsensitive) == 0;
                if (cols.name < 0 || (overItem && !item)) {
                    if (overItem) cols.pos = cols.name;
                    cols.name = c;
                }
            } else if (role == QLatin1String("mark") && cols.mark < 0) cols.mark = c;
            else if (role == QLatin1String("code") && cols.code < 0) cols.code = c;
            else if (role == QLatin1String("unit") && cols.unit < 0) cols.unit = c;
            else if (role == QLatin1String("qty") && cols.qty < 0) cols.qty = c;
            else if (role == QLatin1String("pos") && cols.pos < 0) cols.pos = c;
        }
        if (cols.valid()) {
            static const QRegularExpression cyrillic(QStringLiteral("[А-Яа-яЁё]"));
            cols.englishNumbers = !joined.join(QLatin1Char(' ')).contains(cyrillic);
            endOut = r + 1;
            return cols;
        }
    }
    return {};
}

/// "4", "12,5", "1 250", "4 шт."; the unit printed in the quantity cell goes to `unitOut`.
bool parsePdfQuantity(const QString &raw, bool englishNumbers, double &qtyOut, QString &unitOut)
{
    static const QRegularExpression re(QStringLiteral(
        "^(\\d{1,3}(?:[ \\x{00A0}\\x{202F}]\\d{3})+|\\d+(?:,\\d{3})*)([.,]\\d+)?\\s*([\\p{L}][\\p{L}0-9²³./ ]{0,11})?$"));
    const QRegularExpressionMatch m = re.match(raw.trimmed());
    if (!m.hasMatch()) return false;
    QString whole = m.captured(1), fraction = m.captured(2);
    const int comma = int(whole.indexOf(QLatin1Char(',')));
    if (comma >= 0) {
        if (englishNumbers) {
            whole.remove(QLatin1Char(','));
        } else {
            if (whole.count(QLatin1Char(',')) > 1 || !fraction.isEmpty()) return false;
            fraction = whole.mid(comma);
            whole = whole.left(comma);
        }
    } else if (englishNumbers && fraction.startsWith(QLatin1Char(','))) {
        return false;
    }
    whole.remove(QLatin1Char(' ')).remove(QChar(0x00A0)).remove(QChar(0x202F));
    fraction.replace(QLatin1Char(','), QLatin1Char('.'));
    bool ok = false;
    qtyOut = (whole + fraction).toDouble(&ok);
    if (ok && !m.captured(3).isEmpty()) unitOut = m.captured(3).trimmed();
    return ok;
}

/// "ГОСТ 3262-75" in the mark column names a standard shared by many items, not the item itself.
bool isStandardReference(const QString &mark)
{
    static const QRegularExpression re(QStringLiteral("^(?:ГОСТ|ОСТ|СТО|ТУ|СП|СНИП|СЕРИЯ|DIN|ISO|EN|IEC|ASTM)(?![A-ZА-ЯЁa-zа-яё])"),
                                       QRegularExpression::CaseInsensitiveOption);
    return re.match(mark.trimmed()).hasMatch();
}

QString specItemText(const AiReconcileSpecSource &src)
{
    const QString mark = src.mark.trimmed(), name = src.name.trimmed();
    return mark.isEmpty() || (!name.isEmpty() && isStandardReference(mark)) ? name : mark;
}

/// The other half of the pair "mark + name"; it matters when several items share the first one.
QString specOtherText(const AiReconcileSpecSource &src)
{
    const QString text = specItemText(src), mark = src.mark.trimmed();
    return text == mark ? src.name.trimmed() : mark;
}

/// Digits after the decimal point that the quantity really has.
int decimalsOf(double v)
{
    const QString t = QString::number(v, 'g', 12);
    const int dot = int(t.indexOf(QLatin1Char('.')));
    return dot < 0 || t.contains(QLatin1Char('e')) ? 0 : int(t.size()) - dot - 1;
}

/// Equal, or one value is the other one rounded to the digits it is written with (at most 0.5 % apart).
bool sameQuantity(double a, double b, bool measured)
{
    const double top = qMax(qAbs(a), qAbs(b));
    if (qAbs(a - b) <= 1e-6 * qMax(1.0, top)) return true;
    if (!measured || qAbs(a - b) > 0.005 * top) return false;
    const double step = qPow(10.0, -qMin(decimalsOf(a), decimalsOf(b)));
    return qAbs(a - b) <= 0.5 * step * (1.0 + 1e-9);
}

struct SpecSide {
    QString displayName;
    QString unit;        // As printed; the base unit when rows use several units of one kind
    QString base;        // Common unit of `qty`
    double unitFactor = 1.0;
    double qty = 0.0;    // In the base unit
    bool mixed = false;  // Units of different kinds ("a / b"): there is no total
    bool viaDictionary = false;
    QMap<QString, double> parts; // Document (and sheet of a workbook) -> quantity in the base unit
    QList<AiReconcileSpecSource> sources;

    double printed() const { return qty / unitFactor; }
    /// The same quantity stands in several documents: a repeat, or equal parts of the whole.
    bool repeated() const
    {
        if (parts.size() < 2 || mixed) return false;
        return std::all_of(parts.cbegin(), parts.cend(), [this](double v) { return sameQuantity(v, parts.first(), false); });
    }
    QString partsText() const
    {
        QStringList t;
        for (auto it = parts.cbegin(); it != parts.cend(); ++it) {
            t << QStringLiteral("%1 — %2").arg(it.key(), QString::number(it.value() / unitFactor, 'g', 10));
        }
        return t.join(QStringLiteral("; "));
    }
};

/// `splitShared`: keys that several items have in common; their rows are told apart by name and mark together.
QMap<QString, SpecSide> groupSpecification(QList<AiReconcileSpecSource> rows, const QHash<QString, QString> &dict,
                                           const QSet<QString> &splitShared = {})
{
    std::sort(rows.begin(), rows.end(), [](const AiReconcileSpecSource &a, const AiReconcileSpecSource &b) {
        if (a.file != b.file) return a.file < b.file;
        if (a.sheet != b.sheet) return a.sheet < b.sheet;
        if (a.row != b.row) return a.row < b.row;
        return a.address < b.address;
    });
    QMap<QString, SpecSide> out;
    for (const AiReconcileSpecSource &src : rows) {
        QString text = specItemText(src);
        QString key = AiReconciliationEngine::normalizeKey(text);
        if (key.isEmpty()) continue;
        const bool alias = dict.contains(key);
        if (alias) key = dict.value(key);
        else if (splitShared.contains(key)) {
            const QString other = specOtherText(src);
            key += QLatin1Char('|') + AiReconciliationEngine::normalizeKey(other);
            text = (other + QLatin1Char(' ') + text).simplified();
        }
        QString base;
        const double factor = AiReconciliationEngine::unitToBase(src.unit, base);
        SpecSide &g = out[key];
        if (g.sources.isEmpty()) {
            g.displayName = text;
            g.unit = src.unit.trimmed();
            g.base = base;
            g.unitFactor = factor;
        } else if (g.base != base) {
            if (!g.mixed || !g.unit.endsWith(src.unit.trimmed())) g.unit += QStringLiteral(" / ") + src.unit.trimmed();
            g.mixed = true;
        } else if (!qFuzzyCompare(g.unitFactor, factor)) {
            g.unit = base;
            g.unitFactor = 1.0;
        }
        g.viaDictionary = g.viaDictionary || alias;
        g.qty += src.qty * factor;
        const bool workbook = src.templateKind != QLatin1String("pdf_spec_table") && src.templateKind != QLatin1String("docx_spec_table");
        g.parts[workbook && !src.sheet.isEmpty() ? src.file + QStringLiteral(", ") + src.sheet : src.file] += src.qty * factor;
        g.sources.append(src);
    }
    return out;
}

/// Keys that different items of one specification share, when the other specification lists those items too.
QSet<QString> sharedSpecKeys(const QList<AiReconcileSpecSource> &left, const QList<AiReconcileSpecSource> &right)
{
    const auto collect = [](const QList<AiReconcileSpecSource> &rows) {
        QHash<QString, QSet<QString>> m;
        for (const AiReconcileSpecSource &r : rows) {
            m[AiReconciliationEngine::normalizeKey(specItemText(r))].insert(AiReconciliationEngine::normalizeKey(specOtherText(r)));
        }
        return m;
    };
    const QHash<QString, QSet<QString>> l = collect(left), r = collect(right);
    QSet<QString> out;
    for (auto it = l.constBegin(); it != l.constEnd(); ++it) {
        const QSet<QString> other = r.value(it.key());
        if ((it->size() > 1 || other.size() > 1) && it->intersects(other)) out.insert(it.key());
    }
    return out;
}

} // namespace

QJsonObject AiReconciliationExcludedEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("item_key"), itemKey},
        {QStringLiteral("name"), name},
        {QStringLiteral("insert_id"), insertId},
        {QStringLiteral("handle"), handle},
        {QStringLiteral("space"), space},
        {QStringLiteral("layout"), layout},
        {QStringLiteral("source_kind"), sourceKind},
        {QStringLiteral("file"), file},
        {QStringLiteral("reason"), reason}
    };
}

QJsonObject AiReconciliationEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("item_key"), itemKey},
        {QStringLiteral("rule_id"), ruleId},
        {QStringLiteral("result_type"), resultType},
        {QStringLiteral("dwg_item"), dwgItem},
        {QStringLiteral("spec_item"), specItem},
        {QStringLiteral("dwg_qty"), dwgQty},
        {QStringLiteral("spec_qty"), specQty},
        {QStringLiteral("delta"), delta},
        {QStringLiteral("abs_diff"), absDiff},
        {QStringLiteral("unit"), unit},
        {QStringLiteral("unit_compatible"), unitCompatible},
        {QStringLiteral("dwg_sources"), dwgSources},
        {QStringLiteral("spec_sources"), specSources},
        {QStringLiteral("candidates"), candidates},
        {QStringLiteral("input_versions"), inputVersions},
        {QStringLiteral("explanation"), explanation}
    };
}

QJsonObject AiReconciliationResult::toJson() const
{
    QJsonArray itemsArr;
    for (const AiReconciliationEntry &e : items) {
        itemsArr.append(e.toJson());
    }
    QJsonArray exclArr;
    for (const AiReconciliationExcludedEntry &x : excludedItems) {
        exclArr.append(x.toJson());
    }
    return QJsonObject{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("rules_version"), rulesVersion},
        {QStringLiteral("counting_scope"), countingScope},
        {QStringLiteral("summary"), QJsonObject{
            {QStringLiteral("total_entries"), items.size()},
            {QStringLiteral("matched"), matchedCount},
            {QStringLiteral("quantity_mismatch"), mismatchCount},
            {QStringLiteral("only_in_dwg"), onlyInDwgCount},
            {QStringLiteral("only_in_spec"), onlyInSpecCount},
            {QStringLiteral("ambiguous"), ambiguousCount},
            {QStringLiteral("unit_mismatch"), unitMismatchCount},
            {QStringLiteral("excluded_inserts"), excludedCount}
        }},
        {QStringLiteral("items"), itemsArr},
        {QStringLiteral("excluded_items"), exclArr},
        {QStringLiteral("input_versions"), inputVersions}
    };
}

QString AiReconciliationEngine::normalizeKey(const QString &raw)
{
    QString k = foldHomoglyphsUpper(raw.trimmed());
    k.replace(QChar(0x2013), QLatin1Char('-'));
    k.replace(QChar(0x2014), QLatin1Char('-'));
    // A separator between digits is part of the item: 1.1 is not 11, 25x2.5 is not 25x25.
    static const QRegularExpression between(QStringLiteral("(?<=[0-9])([^A-ZА-Я0-9]+)(?=[0-9])"));
    static const QRegularExpression nonAlnum(QStringLiteral("[^A-ZА-Я0-9.\\-]|(?<![0-9])[.\\-]|[.\\-](?![0-9])"));
    QString out;
    qsizetype from = 0;
    for (auto it = between.globalMatch(k); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        const QString sep = m.captured(1).trimmed();
        out += k.mid(from, m.capturedStart(1) - from);
        out += sep == QLatin1String(".") || sep == QLatin1String(",") ? QLatin1Char('.') : sep == QLatin1String("*") ? QLatin1Char('X') : QLatin1Char('-');
        from = m.capturedEnd(1);
    }
    out += k.mid(from);
    return out.remove(nonAlnum);
}

QString AiReconciliationEngine::normalizeUnit(const QString &unitRaw)
{
    QString u = unitRaw.simplified().toLower(); // simplified() also takes non-breaking spaces
    u.replace(QChar(0x00B2), QLatin1Char('2')); // ² -> 2
    u.replace(QChar(0x00B3), QLatin1Char('3')); // ³ -> 3
    u.remove(QLatin1Char('^'));
    while (u.endsWith(QLatin1Char('.'))) u.chop(1);
    return u.trimmed();
}

double AiReconciliationEngine::unitToBase(const QString &unitRaw, QString &baseOut)
{
    using Unit = QPair<const char *, double>;
    static const QHash<QString, Unit> units = [] {
        QHash<QString, Unit> m;
        const auto add = [&m](const char *base, double factor, const char *names) {
            for (const QString &n : QString::fromUtf8(names).split(QLatin1Char('|'))) m.insert(n, {base, factor});
        };
        add("discrete", 1.0, "|шт|штук|штука|штуки|pcs|pc|ea|ед|компл|комплект|комплекта|комплектов|к-т|set");
        add("m", 1.0, "м|m|п.м|п. м|п м|пм|пог.м|пог. м|пог м|м.п|м. п|м п|мп|м.пог|м. пог|м пог|lm");
        add("m", 0.001, "мм|mm");
        add("m", 0.01, "см|cm");
        add("m", 0.1, "дм");
        add("m", 1000.0, "км|km");
        add("m2", 1.0, "м2|м 2|m2|кв.м|кв. м|кв м|квм|м.кв|м кв|sqm|sq.m");
        add("m2", 1e-4, "см2|cm2");
        add("m2", 1e-6, "мм2|mm2");
        add("m2", 1e4, "га|ha");
        add("m3", 1.0, "м3|м 3|m3|куб.м|куб. м|куб м|кубм|м.куб|м куб|cbm|cu.m");
        add("m3", 0.001, "л|литр|литра|литров|l|дм3");
        add("kg", 1.0, "кг|kg");
        add("kg", 0.001, "г|гр|g");
        add("kg", 1000.0, "т|тн|тонн|тонна|тонны|t");
        add("W", 1.0, "вт|w");
        add("W", 1000.0, "квт|kw");
        add("W", 1e6, "мвт|mw");
        add("VA", 1.0, "ва|va");
        add("VA", 1000.0, "ква|kva");
        add("A", 1.0, "а|a");
        add("A", 0.001, "ма|ma");
        add("V", 1.0, "в|v");
        add("V", 1000.0, "кв|kv");
        add("N", 1.0, "н|n");
        add("N", 1000.0, "кн|kn");
        add("Pa", 1.0, "па|pa");
        add("Pa", 1000.0, "кпа|kpa");
        add("Pa", 1e6, "мпа|mpa");
        return m;
    }();
    static const QRegularExpression multiple(QStringLiteral("^(10|100|1000|тыс)\\.?\\s*(\\D.*)$")); // "100 м", "тыс. шт"
    QString u = normalizeUnit(unitRaw);
    double times = 1.0;
    const QRegularExpressionMatch m = multiple.match(u);
    if (m.hasMatch()) {
        times = m.captured(1) == QStringLiteral("тыс") ? 1000.0 : m.captured(1).toDouble();
        u = m.captured(2);
    }
    const auto it = units.constFind(u);
    if (it == units.constEnd()) {
        baseOut = u;
        return times;
    }
    baseOut = QLatin1String(it->first);
    return it->second * times;
}

QString AiReconciliationEngine::unitDimension(const QString &unitRaw)
{
    QString base;
    unitToBase(unitRaw, base);
    static const QHash<QString, QString> dims = {{QStringLiteral("discrete"), QStringLiteral("discrete")},
                                                 {QStringLiteral("m"), QStringLiteral("length")},
                                                 {QStringLiteral("m2"), QStringLiteral("area")},
                                                 {QStringLiteral("m3"), QStringLiteral("volume")},
                                                 {QStringLiteral("kg"), QStringLiteral("mass")}};
    return dims.value(base, QStringLiteral("unknown"));
}

bool AiReconciliationEngine::areUnitsDimensionCompatible(const QString &dwgUnit,
                                                         const QString &specUnit,
                                                         const QSet<QString> &allowedUnits)
{
    if (dwgUnit.trimmed().isEmpty()) {
        return isUnitCompatible(specUnit, allowedUnits);
    }
    if (!allowedUnits.isEmpty() && allowedUnits.contains(normalizeUnit(specUnit))) {
        return true;
    }
    const QString dDim = unitDimension(dwgUnit);
    const QString sDim = unitDimension(specUnit);
    return dDim != QStringLiteral("unknown") && dDim == sDim;
}

QSet<QString> AiReconciliationEngine::defaultDiscreteUnits()
{
    return {
        QString(),
        QStringLiteral("шт"),
        QStringLiteral("pcs"),
        QStringLiteral("pc"),
        QStringLiteral("ед"),
        QStringLiteral("компл"),
        QStringLiteral("комплект")
    };
}

bool AiReconciliationEngine::isUnitCompatible(const QString &unitRaw, const QSet<QString> &allowedUnits)
{
    const QSet<QString> eff = allowedUnits.isEmpty() ? defaultDiscreteUnits() : allowedUnits;
    if (eff.contains(normalizeUnit(unitRaw))) return true;
    QString base;
    unitToBase(unitRaw, base);
    return allowedUnits.isEmpty() && base == QLatin1String("discrete");
}

AiCountingScope AiReconciliationEngine::parseCountingScope(const QString &scopeStr)
{
    const QString s = scopeStr.trimmed().toLower();
    if (s == QLatin1String("model_and_paper") || s == QLatin1String("paper")) {
        return AiCountingScope::ModelAndPaper;
    }
    if (s == QLatin1String("model_and_xref") || s == QLatin1String("xref")) {
        return AiCountingScope::ModelAndXref;
    }
    if (s == QLatin1String("all")) {
        return AiCountingScope::All;
    }
    return AiCountingScope::ModelOnly;
}

QString AiReconciliationEngine::countingScopeName(AiCountingScope scope)
{
    switch (scope) {
    case AiCountingScope::ModelOnly: return QStringLiteral("model_only");
    case AiCountingScope::ModelAndPaper: return QStringLiteral("model_and_paper");
    case AiCountingScope::ModelAndXref: return QStringLiteral("model_and_xref");
    case AiCountingScope::All: return QStringLiteral("all");
    }
    return QStringLiteral("model_only");
}

AiReconciliationResult AiReconciliationEngine::reconcile(const QList<AiReconcileDwgInsert> &dwgInserts,
                                                         const QList<AiReconcileSpecSource> &specSources,
                                                         const AiReconciliationOptions &options)
{
    AiReconciliationResult res;
    res.countingScope = countingScopeName(options.countingScope);
    res.inputVersions = options.inputVersions;

    // Normalize caller-provided project dictionary (both alias -> canonical)
    QHash<QString, QString> dictMap;
    for (auto it = options.projectDictionary.constBegin(); it != options.projectDictionary.constEnd(); ++it) {
        const QString aliasNorm = normalizeKey(it.key());
        const QString targetNorm = normalizeKey(it.value());
        if (!aliasNorm.isEmpty() && !targetNorm.isEmpty()) {
            dictMap.insert(aliasNorm, targetNorm);
        }
    }

    // 1. Canonical sort of inputs before filtering/aggregation (guarantees permutation invariance)
    QList<AiReconcileDwgInsert> sortedInserts = dwgInserts;
    std::sort(sortedInserts.begin(), sortedInserts.end(), [](const AiReconcileDwgInsert &a, const AiReconcileDwgInsert &b) {
        if (a.file != b.file) return a.file < b.file;
        if (a.space != b.space) return a.space < b.space;
        if (a.layout != b.layout) return a.layout < b.layout;
        if (a.handle != b.handle) return a.handle < b.handle;
        return a.insertId < b.insertId;
    });

    QList<AiReconcileSpecSource> sortedSpec = specSources;
    std::sort(sortedSpec.begin(), sortedSpec.end(), [](const AiReconcileSpecSource &a, const AiReconcileSpecSource &b) {
        if (a.file != b.file) return a.file < b.file;
        if (a.sheet != b.sheet) return a.sheet < b.sheet;
        if (a.row != b.row) return a.row < b.row;
        return a.qtyRef < b.qtyRef;
    });

    // Build normalized spec keys upfront so low-priority TAG/POS fallback works cleanly
    QSet<QString> specKnownKeys = options.knownItemKeys;
    for (const AiReconcileSpecSource &src : sortedSpec) {
        const QString nk = normalizeKey(specItemText(src));
        if (!nk.isEmpty()) specKnownKeys.insert(nk);
    }

    // Track model-space keys per file for optional paper duplicate detection
    QSet<QString> modelKeysPresent;
    for (const AiReconcileDwgInsert &ins : sortedInserts) {
        const QString bName = resolveEffectiveInsertBlockName(ins);
        const QString semName = resolveInsertSemanticKey(ins, specKnownKeys, dictMap);
        const QString rawKey = normalizeKey(semName);
        if (!ins.isPaperSpace && !ins.isXref && !rawKey.isEmpty() && !isIgnoredTechnicalBlock(bName, options.excludeNamePatterns)) {
            modelKeysPresent.insert(ins.file + QLatin1Char('|') + rawKey);
        }
    }

    const bool allowPaper = (options.countingScope == AiCountingScope::ModelAndPaper || options.countingScope == AiCountingScope::All);
    const bool allowXref = (options.countingScope == AiCountingScope::ModelAndXref || options.countingScope == AiCountingScope::All);

    // 2. Filter & aggregate DWG inserts
    QMap<QString, AggregatedDwgGroup> dwgGroups;
    for (const AiReconcileDwgInsert &origIns : sortedInserts) {
        const QString bName = resolveEffectiveInsertBlockName(origIns);
        const QString semName = resolveInsertSemanticKey(origIns, specKnownKeys, dictMap);
        const QString rawKey = normalizeKey(semName);

        auto recordExcluded = [&](const QString &reason) {
            AiReconciliationExcludedEntry ex;
            ex.itemKey = rawKey;
            ex.name = semName;
            ex.insertId = origIns.insertId;
            ex.handle = origIns.handle;
            ex.space = origIns.space;
            ex.layout = origIns.layout;
            ex.sourceKind = origIns.sourceKind;
            ex.file = origIns.file;
            ex.reason = reason;
            res.excludedItems.append(ex);
        };

        if (isIgnoredTechnicalBlock(bName, options.excludeNamePatterns) || rawKey.isEmpty()) {
            recordExcluded(QStringLiteral("excluded_stamp_or_frame"));
            continue;
        }
        const bool isXref = origIns.isXref || (origIns.sourceKind == QLatin1String("xref"));
        if (isXref && !allowXref) {
            recordExcluded(QStringLiteral("excluded_xref"));
            continue;
        }
        const bool isPaper = origIns.isPaperSpace || (origIns.space == QLatin1String("PaperSpace"));
        if (isPaper && !allowPaper) {
            recordExcluded(QStringLiteral("excluded_paper_space"));
            continue;
        }
        if (isPaper && allowPaper && options.dedupPaperSpaceDuplicates &&
            modelKeysPresent.contains(origIns.file + QLatin1Char('|') + rawKey)) {
            recordExcluded(QStringLiteral("excluded_paper_duplicate"));
            continue;
        }

        AiReconcileDwgInsert ins = origIns;
        QString multNote;
        const double mult = resolveInsertMultiplier(ins, &multNote);
        ins.groupMultiplier = mult;

        QString canonKey = rawKey;
        bool viaDict = false;
        if (dictMap.contains(rawKey)) {
            canonKey = dictMap.value(rawKey);
            viaDict = true;
        }

        auto &grp = dwgGroups[canonKey];
        grp.canonicalKey = canonKey;
        if (grp.rawKey.isEmpty()) grp.rawKey = rawKey;
        if (grp.displayName.isEmpty()) grp.displayName = semName;
        if (!ins.unit.trimmed().isEmpty() && grp.dwgUnit.isEmpty()) {
            grp.dwgUnit = ins.unit.trimmed();
        }
        grp.viaDictionary = grp.viaDictionary || viaDict;
        grp.totalQty += mult;
        grp.inserts.append(ins);
        if (!multNote.isEmpty() && !grp.multiplierNotes.contains(multNote)) {
            grp.multiplierNotes.append(multNote);
        }
    }
    res.excludedCount = res.excludedItems.size();

    // 3. Aggregate Spec sources (deterministic sorted order already applied)
    const QMap<QString, SpecSide> specGroups = groupSpecification(sortedSpec, dictMap);
    for (auto it = dwgGroups.begin(); it != dwgGroups.end(); ++it) it->keepKind(specGroups.value(it.key()).base);

    // 4. Stage 1: Exact canonical key or project_dictionary matches
    QSet<QString> matchedDwgKeys;
    QSet<QString> matchedSpecKeys;

    for (auto dit = dwgGroups.constBegin(); dit != dwgGroups.constEnd(); ++dit) {
        const QString &key = dit.key();
        if (!specGroups.contains(key)) continue;

        matchedDwgKeys.insert(key);
        matchedSpecKeys.insert(key);

        const AggregatedDwgGroup &dGrp = dit.value();
        const SpecSide sGrp = specGroups.value(key);
        const bool usedDict = dGrp.viaDictionary || sGrp.viaDictionary;
        const QString ruleId = usedDict ? QStringLiteral("project_dictionary") : QStringLiteral("exact_key");
        const QString unitStr = sGrp.unit;
        const bool unitOk = !sGrp.mixed && areUnitsDimensionCompatible(dGrp.dwgUnit, unitStr, options.allowedUnits);
        // Both quantities in the unit of the specification
        QString dwgBase;
        unitToBase(dGrp.dwgUnit, dwgBase);
        const double toSpec = unitOk && dwgBase == sGrp.base ? 1.0 / sGrp.unitFactor : 1.0;
        const double dwgQty = dGrp.totalQty * toSpec, specQty = sGrp.printed();
        const double delta = specQty - dwgQty;
        const double absDiff = qAbs(delta);
        const bool measured = sGrp.base != QLatin1String("discrete");

        AiReconciliationEntry entry;
        entry.itemKey = key;
        entry.ruleId = ruleId;
        entry.dwgItem = dGrp.displayName;
        entry.specItem = sGrp.displayName;
        entry.dwgQty = dwgQty;
        entry.specQty = specQty;
        entry.delta = delta;
        entry.absDiff = absDiff;
        entry.unit = unitStr.isEmpty() ? dGrp.dwgUnit : unitStr;
        entry.unitCompatible = unitOk;
        entry.dwgSources = buildDwgSourcesJson(dGrp.inserts);
        entry.specSources = buildSpecSourcesJson(sGrp.sources);
        entry.inputVersions = options.inputVersions;

        QString multSuffix;
        if (!dGrp.multiplierNotes.isEmpty()) {
            multSuffix = QStringLiteral("; учтено: ") + dGrp.multiplierNotes.join(QStringLiteral(", "));
        }
        const QString scopeNote = QStringLiteral("область: %1").arg(res.countingScope);

        if (!unitOk) {
            entry.resultType = QStringLiteral("unit_mismatch");
            entry.explanation = dGrp.dwgUnit.isEmpty()
                ? QStringLiteral("Правило '%1': несовместимая единица измерения '%2' в спецификации для штучных вставок блоков (%3%4).")
                      .arg(ruleId, unitStr, scopeNote, multSuffix)
                : QStringLiteral("Правило '%1': несовместимые единицы измерения DWG='%2' и Спецификация='%3' (%4%5).")
                      .arg(ruleId, dGrp.dwgUnit, unitStr, scopeNote, multSuffix);
            ++res.unitMismatchCount;
        } else if (sameQuantity(dwgQty, specQty, measured) || (absDiff < 0.001 && !measured)) {
            if (absDiff > 1e-6 * qMax(1.0, dwgQty)) multSuffix += QStringLiteral("; с учётом округления");
            entry.resultType = QStringLiteral("matched");
            entry.explanation = QStringLiteral("Правило '%1': полное совпадение DWG=%2 и Спецификация=%3 (%4%5).")
                                    .arg(ruleId).arg(entry.dwgQty, 0, 'g', 6).arg(entry.specQty, 0, 'g', 6).arg(scopeNote, multSuffix);
            ++res.matchedCount;
        } else if (sGrp.repeated() && sameQuantity(dwgQty, sGrp.parts.first() / sGrp.unitFactor, measured)) {
            entry.ruleId = QStringLiteral("repeated_in_documents");
            entry.resultType = QStringLiteral("ambiguous");
            entry.explanation = QStringLiteral("Позиция '%1' записана в нескольких местах с одним количеством (%2). Если это повтор, количество совпадает с DWG (%3); если это части целого, в сумме %4 и есть расхождение.")
                                    .arg(sGrp.displayName, sGrp.partsText(), QString::number(dwgQty, 'g', 6), QString::number(specQty, 'g', 6));
            ++res.ambiguousCount;
        } else {
            if (sGrp.parts.size() > 1) multSuffix += QStringLiteral("; сложено: ") + sGrp.partsText();
            entry.resultType = QStringLiteral("quantity_mismatch");
            entry.explanation = QStringLiteral("Правило '%1': расхождение на %2 (DWG=%3, Спецификация=%4; %5%6).")
                                    .arg(ruleId).arg(absDiff, 0, 'g', 6).arg(entry.dwgQty, 0, 'g', 6).arg(entry.specQty, 0, 'g', 6).arg(scopeNote, multSuffix);
            ++res.mismatchCount;
        }
        res.items.append(entry);
    }

    // 5. Stage 2: Similarity candidate detection (NEVER pick first substring silently!) & one-sided classification
    QStringList remDwgKeys;
    for (auto it = dwgGroups.constBegin(); it != dwgGroups.constEnd(); ++it) {
        if (!matchedDwgKeys.contains(it.key())) remDwgKeys.append(it.key());
    }
    QStringList remSpecKeys;
    for (auto it = specGroups.constBegin(); it != specGroups.constEnd(); ++it) {
        if (!matchedSpecKeys.contains(it.key())) remSpecKeys.append(it.key());
    }

    QSet<QString> coveredSpecKeys;
    for (const QString &dk : remDwgKeys) {
        const AggregatedDwgGroup &dGrp = dwgGroups.value(dk);
        QJsonArray candArr;
        QStringList candNames;
        QStringList strongContainmentSpecKeys;
        for (const QString &sk : remSpecKeys) {
            const SpecSide sGrp = specGroups.value(sk);
            if (keysAreSimilar(dk, dGrp.displayName, sk, sGrp.displayName)) {
                candNames.append(sGrp.displayName);
                QStringList addrs;
                for (const AiReconcileSpecSource &src : sGrp.sources) {
                    if (!src.address.isEmpty()) addrs.append(src.address);
                }
                candArr.append(QJsonObject{
                    {QStringLiteral("side"), QStringLiteral("spec")},
                    {QStringLiteral("item_key"), sk},
                    {QStringLiteral("name"), sGrp.displayName},
                    {QStringLiteral("qty"), sGrp.printed()},
                    {QStringLiteral("unit"), sGrp.unit},
                    {QStringLiteral("addresses"), QJsonArray::fromStringList(addrs)}
                });
                const bool strongContain = qMin(dk.size(), sk.size()) >= 4 &&
                                           (dk.contains(sk) || sk.contains(dk));
                if (strongContain) {
                    strongContainmentSpecKeys.append(sk);
                }
            }
        }
        // Only suppress spec keys from only_in_spec when ambiguity is small (<= 2) AND strong whole-key containment holds;
        // never let a generic unmatched block (e.g. VALVE) swallow 7 missing spec items!
        if (candArr.size() <= 2 && strongContainmentSpecKeys.size() == candArr.size()) {
            for (const QString &sk : strongContainmentSpecKeys) {
                coveredSpecKeys.insert(sk);
            }
        }

        AiReconciliationEntry entry;
        entry.itemKey = dk;
        entry.dwgItem = dGrp.displayName;
        entry.dwgQty = dGrp.totalQty;
        entry.dwgSources = buildDwgSourcesJson(dGrp.inserts);
        entry.inputVersions = options.inputVersions;

        if (!candArr.isEmpty()) {
            entry.ruleId = QStringLiteral("ambiguous_candidates");
            entry.resultType = QStringLiteral("ambiguous");
            entry.candidates = candArr;
            entry.delta = -dGrp.totalQty;
            entry.absDiff = dGrp.totalQty;
            entry.explanation = QStringLiteral("Неоднозначное соответствие (DWG='%1', кол-во %2): найдены похожие кандидаты в спецификации [%3]. Автовыбор подстроки запрещён — требуется правило словаря проекта.")
                                    .arg(dGrp.displayName)
                                    .arg(dGrp.totalQty, 0, 'g', 6)
                                    .arg(candNames.join(QStringLiteral(", ")));
            ++res.ambiguousCount;
        } else {
            entry.ruleId = QStringLiteral("only_in_dwg");
            entry.resultType = QStringLiteral("only_in_dwg");
            entry.delta = -dGrp.totalQty;
            entry.absDiff = dGrp.totalQty;
            entry.explanation = QStringLiteral("Позиция '%1' (DWG=%2, область: %3) присутствует только на чертеже и отсутствует в спецификации.")
                                    .arg(dGrp.displayName).arg(dGrp.totalQty, 0, 'g', 6).arg(res.countingScope);
            ++res.onlyInDwgCount;
        }
        res.items.append(entry);
    }

    for (const QString &sk : remSpecKeys) {
        if (coveredSpecKeys.contains(sk)) {
            continue;
        }
        const SpecSide sGrp = specGroups.value(sk);
        AiReconciliationEntry entry;
        entry.itemKey = sk;
        entry.ruleId = QStringLiteral("only_in_spec");
        entry.resultType = QStringLiteral("only_in_spec");
        entry.specItem = sGrp.displayName;
        entry.specQty = sGrp.printed();
        entry.delta = sGrp.printed();
        entry.absDiff = sGrp.printed();
        entry.unit = sGrp.unit;
        entry.unitCompatible = isUnitCompatible(entry.unit, options.allowedUnits);
        entry.specSources = buildSpecSourcesJson(sGrp.sources);
        entry.inputVersions = options.inputVersions;
        entry.explanation = QStringLiteral("Позиция '%1' (Спецификация=%2%3) присутствует только в спецификации и отсутствует на чертежах (область: %4).")
                                .arg(sGrp.displayName)
                                .arg(sGrp.printed(), 0, 'g', 6)
                                .arg(entry.unit.isEmpty() ? QString() : (QStringLiteral(" ") + entry.unit))
                                .arg(res.countingScope);
        ++res.onlyInSpecCount;
        res.items.append(entry);
    }

    // 6. Final deterministic ordering of result entries
    std::sort(res.items.begin(), res.items.end(), [](const AiReconciliationEntry &a, const AiReconciliationEntry &b) {
        if (a.itemKey != b.itemKey) return a.itemKey < b.itemKey;
        if (a.resultType != b.resultType) return a.resultType < b.resultType;
        if (a.dwgItem != b.dwgItem) return a.dwgItem < b.dwgItem;
        return a.specItem < b.specItem;
    });

    return res;
}

AiPdfSpecExtraction AiReconciliationEngine::specSourcesFromWordTables(const QString &file, const QString &fileSha256, const QJsonArray &tables)
{
    QJsonArray pageTables;
    for (const QJsonValue &t : tables) pageTables.append(QJsonObject{{QStringLiteral("rows"), t.isArray() ? t.toArray() : t.toObject().value(QStringLiteral("rows")).toArray()}});
    return specSourcesFromTables(file, fileSha256, QJsonArray{QJsonObject{{QStringLiteral("page_number"), 0}, {QStringLiteral("structured_tables"), pageTables}}});
}

AiPdfSpecExtraction AiReconciliationEngine::specSourcesFromPdfTables(const QString &file, const QString &fileSha256, const QJsonArray &pages)
{
    return specSourcesFromTables(file, fileSha256, pages);
}

/// Page number 0 stands for a Word document: its cells are whole, so a row never continues the row above.
AiPdfSpecExtraction AiReconciliationEngine::specSourcesFromTables(const QString &file, const QString &fileSha256, const QJsonArray &pages)
{
    AiPdfSpecExtraction out;
    static const QRegularExpression totalRow(QStringLiteral("^(?:итого|всего|total|subtotal|grand total)(?![\\p{L}])"),
                                             QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression digits(QStringLiteral("^\\d{1,2}$"));
    static const QRegularExpression anyDigit(QStringLiteral("\\d"));
    static const QRegularExpression startsLetterLower(QStringLiteral("^\\p{Ll}"));
    static const QRegularExpression startsLower(QStringLiteral("^[\\p{Ll}0-9(]"));

    PdfSpecColumns previous; // Specification still open at the end of the previous page
    int previousPage = 0;
    for (const QJsonValue &pv : pages) {
        const QJsonObject page = pv.toObject();
        const int pageNo = page.value(QStringLiteral("page_number")).toInt();
        const QJsonArray tables = page.value(QStringLiteral("structured_tables")).toArray();
        PdfSpecColumns lastOnPage;
        for (int t = 0; t < tables.size(); ++t) {
            const QJsonArray rows = tables.at(t).toObject().value(QStringLiteral("rows")).toArray();
            PdfSpecColumns cols;
            int first = 0;
            bool ownHeader = true;
            for (int r = 0; r < qMin(4, int(rows.size())) && !cols.valid(); ++r) cols = pdfSpecHeader(rows, r, first);
            if (!cols.valid()) {
                const int width = rows.isEmpty() ? 0 : int(rows.first().toArray().size());
                if (t != 0 || !previous.valid() || previousPage != pageNo - 1 || width != previous.count) continue;
                cols = previous;
                first = 0;
                ownHeader = false;
            }
            ++out.specTables;
            lastOnPage = cols;

            // A cell printed on several lines gives several rows: the quantity stands on one of them
            // and the other lines hold only a piece of the name or of the mark.
            struct Pending { QString name, mark; bool set = false; } heading;
            AiReconcileSpecSource item;
            QString reason;
            bool open = false, nameFromAbove = false;
            const auto flush = [&]() {
                if (!open) return;
                open = false;
                if (totalRow.match(item.name.isEmpty() ? item.mark : item.name).hasMatch()) return;
                if (item.name.isEmpty()) item.name = item.mark;
                if (item.name.isEmpty()) reason = QStringLiteral("В строке с количеством не распознано наименование.");
                if (reason.isEmpty()) {
                    out.items.append(item);
                } else {
                    out.uncertainItems.append(QJsonObject{{QStringLiteral("address"), item.address},
                                                          {QStringLiteral("name"), item.name},
                                                          {QStringLiteral("reason"), reason}});
                }
            };
            for (int r = first; r < rows.size(); ++r) {
                const QJsonArray cells = rows.at(r).toArray();
                const auto cell = [&cells](int c) { return c >= 0 ? cells.at(c).toString().simplified() : QString(); };
                int filled = 0, numbered = 0;
                for (int c = 0; c < cells.size(); ++c) {
                    const QString v = cell(c);
                    filled += !v.isEmpty();
                    numbered += digits.match(v).hasMatch() && v.toInt() == c + 1;
                }
                if (filled == 0 || (filled >= 3 && numbered == filled)) continue; // "1 2 3 4" under the header
                const QString name = cell(cols.name), mark = cell(cols.mark), qty = cell(cols.qty);
                const QString pos = cell(cols.pos), unit = cell(cols.unit), code = cell(cols.code);
                if (qty.isEmpty() && pos.isEmpty() && unit.isEmpty() && code.isEmpty()) {
                    if (name.isEmpty() && mark.isEmpty()) continue;
                    const QString tail = item.name.right(1);
                    if (pageNo == 0) continue; // A section heading inside a Word table
                    const bool continues = open && (nameFromAbove || startsLower.match(name.isEmpty() ? mark : name).hasMatch() ||
                                                    tail == QLatin1String(",") || tail == QLatin1String("-"));
                    if (continues) {
                        item.name = (item.name + QLatin1Char(' ') + name).simplified();
                        item.mark = (item.mark + QLatin1Char(' ') + mark).simplified();
                    } else {
                        flush();
                        heading = Pending{name, mark, true};
                    }
                    continue;
                }
                // The second line of a header ("изм." under "Ед.") is not an item without a quantity.
                if (ownHeader && r <= first + 1 && !open && qty.isEmpty() && pos.isEmpty() &&
                    (unit.isEmpty() || unitDimension(unit) == QLatin1String("unknown")) &&
                    !(name + mark + unit + code).contains(anyDigit)) {
                    continue;
                }
                flush();
                item = AiReconcileSpecSource{};
                reason.clear();
                nameFromAbove = false;
                item.file = file;
                item.fileSha256 = fileSha256;
                item.sheet = pageNo == 0 ? QStringLiteral("DOCX_T%1").arg(t + 1) : QStringLiteral("PDF_P%1_T%2").arg(pageNo).arg(t + 1);
                item.row = r + 1;
                item.name = name;
                item.mark = mark;
                item.code = code;
                item.unit = unit;
                item.address = pageNo == 0 ? QStringLiteral("T%1:R%2").arg(t + 1).arg(r + 1)
                                           : QStringLiteral("стр.%1:T%2:R%3").arg(pageNo).arg(t + 1).arg(r + 1);
                item.qtyRef = item.nameRef = item.address;
                item.valueType = pageNo == 0 ? QStringLiteral("docx_text") : QStringLiteral("pdf_text");
                item.templateKind = pageNo == 0 ? QStringLiteral("docx_spec_table") : QStringLiteral("pdf_spec_table");
                if (name.isEmpty() && mark.isEmpty() && heading.set) {
                    item.name = heading.name;
                    item.mark = heading.mark;
                    nameFromAbove = true;
                }
                else if (heading.set && startsLetterLower.match(name).hasMatch()) {
                    item.name = heading.name + QLatin1Char(' ') + name; // Quantity on the middle line of the cell
                    nameFromAbove = true;
                }
                heading = Pending{};
                QString inlineUnit;
                if (qty.isEmpty()) {
                    reason = QStringLiteral("Количество не указано.");
                } else if (!parsePdfQuantity(qty, cols.englishNumbers, item.qty, inlineUnit)) {
                    reason = QStringLiteral("Количество «%1» не является числом.").arg(qty);
                } else if (item.unit.isEmpty()) {
                    item.unit = inlineUnit;
                }
                open = true;
            }
            flush();
        }
        previous = lastOnPage;
        previousPage = pageNo;
    }
    return out;
}

QJsonObject AiReconciliationEngine::reconcileSpecifications(const QList<AiReconcileSpecSource> &left,
                                                            const QList<AiReconcileSpecSource> &right,
                                                            const AiReconciliationOptions &options)
{
    QHash<QString, QString> dict;
    for (auto it = options.projectDictionary.constBegin(); it != options.projectDictionary.constEnd(); ++it) {
        const QString alias = normalizeKey(it.key()), target = normalizeKey(it.value());
        if (!alias.isEmpty() && !target.isEmpty()) dict.insert(alias, target);
    }
    const QSet<QString> shared = sharedSpecKeys(left, right);
    const QMap<QString, SpecSide> l = groupSpecification(left, dict, shared), r = groupSpecification(right, dict, shared);

    QMap<QString, int> counts{{QStringLiteral("matched"), 0}, {QStringLiteral("quantity_mismatch"), 0},
                              {QStringLiteral("unit_mismatch"), 0}, {QStringLiteral("ambiguous"), 0},
                              {QStringLiteral("only_in_left"), 0}, {QStringLiteral("only_in_right"), 0}};
    QJsonArray items;
    const auto side = [](const SpecSide &s) {
        QJsonObject o{{QStringLiteral("item"), s.displayName}, {QStringLiteral("unit"), s.unit},
                      {QStringLiteral("sources"), buildSpecSourcesJson(s.sources)}};
        if (!s.mixed) {
            o.insert(QStringLiteral("qty"), s.printed());
        } else {
            QMap<QString, double> totals;
            for (const AiReconcileSpecSource &src : s.sources) {
                QString base;
                const double factor = unitToBase(src.unit, base);
                totals[base] += src.qty * factor;
            }
            QJsonObject byUnit;
            for (auto it = totals.constBegin(); it != totals.constEnd(); ++it) byUnit.insert(it.key(), it.value());
            o.insert(QStringLiteral("qty_by_unit"), byUnit);
        }
        return o;
    };
    const auto add = [&](const QString &key, const QString &type, const SpecSide *a, const SpecSide *b,
                         const QString &explanation, const QJsonArray &candidates = {}) {
        ++counts[type];
        QJsonObject o{{QStringLiteral("item_key"), key}, {QStringLiteral("result_type"), type},
                      {QStringLiteral("explanation"), explanation}};
        if (a) o.insert(QStringLiteral("left"), side(*a));
        if (b) o.insert(QStringLiteral("right"), side(*b));
        if (a && b) {
            o.insert(QStringLiteral("rule_id"), a->viaDictionary || b->viaDictionary ? QStringLiteral("project_dictionary")
                                                                                     : QStringLiteral("exact_key"));
            if (type == QLatin1String("matched") || type == QLatin1String("quantity_mismatch")) {
                o.insert(QStringLiteral("delta"), QString::number(b->qty - a->qty, 'g', 12).toDouble()); // without the binary tail
                o.insert(QStringLiteral("delta_unit"), a->base == QLatin1String("discrete") ? a->unit : a->base);
            }
        }
        if (!candidates.isEmpty()) o.insert(QStringLiteral("candidates"), candidates);
        items.append(o);
    };

    for (auto it = l.constBegin(); it != l.constEnd(); ++it) {
        const SpecSide &a = it.value();
        const auto rit = r.constFind(it.key());
        if (rit != r.constEnd()) {
            const SpecSide &b = rit.value();
            if (a.mixed || b.mixed || a.base != b.base) {
                add(it.key(), QStringLiteral("unit_mismatch"), &a, &b,
                    QStringLiteral("Единицы измерения не сопоставимы: «%1» и «%2».").arg(a.unit, b.unit));
                continue;
            }
            // Compared in the finer of the two printed units, so that rounding is seen in the digits that are written.
            const bool measured = a.base != QLatin1String("discrete");
            const double unit = qMin(a.unitFactor, b.unitFactor), coarse = qMax(a.unitFactor, b.unitFactor);
            const auto same = [&](double x, double y) { return sameQuantity(x / coarse, y / coarse, measured) || sameQuantity(x / unit, y / unit, measured); };
            if (same(a.qty, b.qty)) {
                add(it.key(), QStringLiteral("matched"), &a, &b, sameQuantity(a.qty, b.qty, false) ? QStringLiteral("Количество совпадает.")
                                                                                                    : QStringLiteral("Количество совпадает с учётом округления."));
            } else if ((a.repeated() && (same(a.parts.first(), b.qty) || (b.repeated() && same(a.parts.first(), b.parts.first())))) ||
                       (b.repeated() && same(a.qty, b.parts.first()))) {
                add(it.key(), QStringLiteral("ambiguous"), &a, &b,
                    QStringLiteral("Одно и то же количество записано в нескольких местах (%1). Если это повтор, спецификации совпадают; если это части целого, есть расхождение.")
                        .arg((a.repeated() ? a : b).partsText()));
            } else {
                QString why = QStringLiteral("Количество различается.");
                for (const SpecSide *x : {&a, &b}) if (x->parts.size() > 1) why += QStringLiteral(" Сложено: %1.").arg(x->partsText());
                add(it.key(), QStringLiteral("quantity_mismatch"), &a, &b, why);
            }
            continue;
        }
        QJsonArray candidates;
        for (auto cit = r.constBegin(); cit != r.constEnd(); ++cit) {
            if (!l.contains(cit.key()) && keysAreSimilar(it.key(), a.displayName, cit.key(), cit->displayName)) {
                candidates.append(cit->displayName);
            }
        }
        if (candidates.isEmpty()) {
            add(it.key(), QStringLiteral("only_in_left"), &a, nullptr, QStringLiteral("Позиции нет во второй спецификации."));
        } else {
            add(it.key(), QStringLiteral("ambiguous"), &a, nullptr,
                QStringLiteral("Точного совпадения нет, есть похожие позиции: требуется правило словаря проекта."), candidates);
        }
    }
    for (auto it = r.constBegin(); it != r.constEnd(); ++it) {
        if (!l.contains(it.key())) {
            add(it.key(), QStringLiteral("only_in_right"), nullptr, &it.value(), QStringLiteral("Позиции нет в первой спецификации."));
        }
    }
    QJsonObject summary;
    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) summary.insert(it.key(), it.value());
    return QJsonObject{{QStringLiteral("counts"), summary}, {QStringLiteral("items"), items}};
}
