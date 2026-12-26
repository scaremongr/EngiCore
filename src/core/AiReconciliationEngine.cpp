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
    if (qMin(keyA.size(), keyB.size()) >= 4 && (keyA.contains(keyB) || keyB.contains(keyA))) {
        return true;
    }
    const QStringList tokA = splitNormalizedTokens(rawA);
    const QStringList tokB = splitNormalizedTokens(rawB);
    for (const QString &ta : tokA) {
        if (ta.size() < 4) continue;
        for (const QString &tb : tokB) {
            if (tb.size() < 4) continue;
            if (ta == tb || ta.startsWith(tb) || tb.startsWith(ta)) {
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
};

struct AggregatedSpecGroup {
    QString canonicalKey;
    QString rawKey;
    QString displayName;
    bool viaDictionary = false;
    double totalQty = 0.0;
    QList<AiReconcileSpecSource> sources;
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

QString collectCommonUnit(const QList<AiReconcileSpecSource> &sources)
{
    QString firstUnit;
    for (const AiReconcileSpecSource &s : sources) {
        const QString u = s.unit.trimmed();
        if (!u.isEmpty()) {
            if (firstUnit.isEmpty()) firstUnit = u;
            else if (firstUnit.compare(u, Qt::CaseInsensitive) != 0) {
                return QStringLiteral("%1 / %2").arg(firstUnit, u);
            }
        }
    }
    return firstUnit;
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

/// Factor to the base unit of its kind ("m", "m2", "m3", "kg"); 0 when the unit is not metric.
double metricFactor(const QString &unitRaw, QString &baseOut)
{
    static const QHash<QString, QPair<QString, double>> map = {
        {QStringLiteral("мм"), {QStringLiteral("m"), 0.001}}, {QStringLiteral("mm"), {QStringLiteral("m"), 0.001}},
        {QStringLiteral("см"), {QStringLiteral("m"), 0.01}}, {QStringLiteral("cm"), {QStringLiteral("m"), 0.01}},
        {QStringLiteral("км"), {QStringLiteral("m"), 1000.0}}, {QStringLiteral("km"), {QStringLiteral("m"), 1000.0}},
        {QStringLiteral("кг"), {QStringLiteral("kg"), 1.0}}, {QStringLiteral("kg"), {QStringLiteral("kg"), 1.0}},
        {QStringLiteral("г"), {QStringLiteral("kg"), 0.001}}, {QStringLiteral("g"), {QStringLiteral("kg"), 0.001}},
        {QStringLiteral("т"), {QStringLiteral("kg"), 1000.0}}, {QStringLiteral("t"), {QStringLiteral("kg"), 1000.0}}};
    const auto it = map.constFind(AiReconciliationEngine::normalizeUnit(unitRaw));
    if (it != map.constEnd()) {
        baseOut = it->first;
        return it->second;
    }
    const QString dim = AiReconciliationEngine::unitDimension(unitRaw);
    if (dim == QLatin1String("length")) baseOut = QStringLiteral("m");
    else if (dim == QLatin1String("area")) baseOut = QStringLiteral("m2");
    else if (dim == QLatin1String("volume")) baseOut = QStringLiteral("m3");
    else return 0.0;
    return 1.0;
}

struct SpecSide {
    QString displayName;
    QString unit;        // As printed; the base unit when rows use several units of one kind
    QString base;        // Common unit of `qty`
    double qty = 0.0;
    bool mixed = false;  // Units of different kinds ("a / b"): there is no total
    bool viaDictionary = false;
    QList<AiReconcileSpecSource> sources;
};

QMap<QString, SpecSide> groupSpecification(QList<AiReconcileSpecSource> rows, const QHash<QString, QString> &dict)
{
    std::sort(rows.begin(), rows.end(), [](const AiReconcileSpecSource &a, const AiReconcileSpecSource &b) {
        if (a.file != b.file) return a.file < b.file;
        if (a.sheet != b.sheet) return a.sheet < b.sheet;
        if (a.row != b.row) return a.row < b.row;
        return a.address < b.address;
    });
    QMap<QString, SpecSide> out;
    for (const AiReconcileSpecSource &src : rows) {
        const QString text = src.mark.trimmed().isEmpty() ? src.name.trimmed() : src.mark.trimmed();
        QString key = AiReconciliationEngine::normalizeKey(text);
        if (key.isEmpty()) continue;
        const bool alias = dict.contains(key);
        if (alias) key = dict.value(key);
        QString base;
        const double factor = metricFactor(src.unit, base);
        if (factor <= 0.0) {
            base = AiReconciliationEngine::unitDimension(src.unit) == QLatin1String("discrete")
                       ? QStringLiteral("discrete") : AiReconciliationEngine::normalizeUnit(src.unit);
        }
        SpecSide &g = out[key];
        if (g.sources.isEmpty()) {
            g.displayName = text;
            g.unit = src.unit.trimmed();
            g.base = base;
        } else if (g.base != base) {
            g.mixed = true;
            g.unit += QStringLiteral(" / ") + src.unit.trimmed();
        } else if (factor > 0.0 && AiReconciliationEngine::normalizeUnit(g.unit) != AiReconciliationEngine::normalizeUnit(src.unit)) {
            g.unit = base;
        }
        g.viaDictionary = g.viaDictionary || alias;
        g.qty += src.qty * (factor > 0.0 ? factor : 1.0);
        g.sources.append(src);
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
    static const QRegularExpression nonAlnum(QStringLiteral("[^A-ZА-Я0-9]"));
    k.remove(nonAlnum);
    return k;
}

QString AiReconciliationEngine::normalizeUnit(const QString &unitRaw)
{
    QString u = unitRaw.trimmed().toLower();
    u.replace(QChar(0x00B2), QLatin1Char('2')); // ² -> 2
    u.replace(QChar(0x00B3), QLatin1Char('3')); // ³ -> 3
    while (u.endsWith(QLatin1Char('.'))) u.chop(1);
    return u.trimmed();
}

QString AiReconciliationEngine::unitDimension(const QString &unitRaw)
{
    const QString u = normalizeUnit(unitRaw);
    if (u.isEmpty() || defaultDiscreteUnits().contains(u)) {
        return QStringLiteral("discrete");
    }
    static const QSet<QString> kLengthUnits = {
        QStringLiteral("м"), QStringLiteral("m"), QStringLiteral("п.м"),
        QStringLiteral("пог.м"), QStringLiteral("пог м"), QStringLiteral("пм"),
        QStringLiteral("мп"), QStringLiteral("lm"), QStringLiteral("mm"),
        QStringLiteral("мм"), QStringLiteral("cm"), QStringLiteral("см"),
        QStringLiteral("km"), QStringLiteral("км")
    };
    static const QSet<QString> kAreaUnits = {
        QStringLiteral("м2"), QStringLiteral("m2"), QStringLiteral("кв.м"),
        QStringLiteral("кв м"), QStringLiteral("квм"), QStringLiteral("sqm"),
        QStringLiteral("sq.m")
    };
    static const QSet<QString> kVolumeUnits = {
        QStringLiteral("м3"), QStringLiteral("m3"), QStringLiteral("куб.м"),
        QStringLiteral("куб м"), QStringLiteral("кубм"), QStringLiteral("cbm"),
        QStringLiteral("cu.m")
    };
    if (kLengthUnits.contains(u)) return QStringLiteral("length");
    if (kAreaUnits.contains(u)) return QStringLiteral("area");
    if (kVolumeUnits.contains(u)) return QStringLiteral("volume");
    return QStringLiteral("unknown");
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
        QStringLiteral("комплект"),
        QStringLiteral("уп")
    };
}

bool AiReconciliationEngine::isUnitCompatible(const QString &unitRaw, const QSet<QString> &allowedUnits)
{
    const QSet<QString> eff = allowedUnits.isEmpty() ? defaultDiscreteUnits() : allowedUnits;
    const QString norm = normalizeUnit(unitRaw);
    return eff.contains(norm);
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
    QSet<QString> specKnownKeys;
    for (const AiReconcileSpecSource &src : sortedSpec) {
        const QString keyText = !src.mark.trimmed().isEmpty() ? src.mark.trimmed() : src.name.trimmed();
        const QString nk = normalizeKey(keyText);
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
    QMap<QString, AggregatedSpecGroup> specGroups;
    for (const AiReconcileSpecSource &src : sortedSpec) {
        const QString keyText = !src.mark.trimmed().isEmpty() ? src.mark.trimmed() : src.name.trimmed();
        const QString rawKey = normalizeKey(keyText);
        if (rawKey.isEmpty()) continue;

        QString canonKey = rawKey;
        bool viaDict = false;
        if (dictMap.contains(rawKey)) {
            canonKey = dictMap.value(rawKey);
            viaDict = true;
        }

        auto &grp = specGroups[canonKey];
        grp.canonicalKey = canonKey;
        if (grp.rawKey.isEmpty()) grp.rawKey = rawKey;
        if (grp.displayName.isEmpty()) grp.displayName = keyText;
        grp.viaDictionary = grp.viaDictionary || viaDict;
        grp.totalQty += src.qty;
        grp.sources.append(src);
    }

    // 4. Stage 1: Exact canonical key or project_dictionary matches
    QSet<QString> matchedDwgKeys;
    QSet<QString> matchedSpecKeys;

    for (auto dit = dwgGroups.constBegin(); dit != dwgGroups.constEnd(); ++dit) {
        const QString &key = dit.key();
        if (!specGroups.contains(key)) continue;

        matchedDwgKeys.insert(key);
        matchedSpecKeys.insert(key);

        const AggregatedDwgGroup &dGrp = dit.value();
        const AggregatedSpecGroup &sGrp = specGroups.value(key);
        const bool usedDict = dGrp.viaDictionary || sGrp.viaDictionary;
        const QString ruleId = usedDict ? QStringLiteral("project_dictionary") : QStringLiteral("exact_key");
        const QString unitStr = collectCommonUnit(sGrp.sources);
        const bool unitOk = areUnitsDimensionCompatible(dGrp.dwgUnit, unitStr, options.allowedUnits);
        const double delta = sGrp.totalQty - dGrp.totalQty;
        const double absDiff = qAbs(delta);

        AiReconciliationEntry entry;
        entry.itemKey = key;
        entry.ruleId = ruleId;
        entry.dwgItem = dGrp.displayName;
        entry.specItem = sGrp.displayName;
        entry.dwgQty = dGrp.totalQty;
        entry.specQty = sGrp.totalQty;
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
        } else if (absDiff < 0.001) {
            entry.resultType = QStringLiteral("matched");
            entry.explanation = QStringLiteral("Правило '%1': полное совпадение DWG=%2 и Спецификация=%3 (%4%5).")
                                    .arg(ruleId).arg(entry.dwgQty, 0, 'g', 6).arg(entry.specQty, 0, 'g', 6).arg(scopeNote, multSuffix);
            ++res.matchedCount;
        } else {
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
            const AggregatedSpecGroup &sGrp = specGroups.value(sk);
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
                    {QStringLiteral("qty"), sGrp.totalQty},
                    {QStringLiteral("unit"), collectCommonUnit(sGrp.sources)},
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
        const AggregatedSpecGroup &sGrp = specGroups.value(sk);
        AiReconciliationEntry entry;
        entry.itemKey = sk;
        entry.ruleId = QStringLiteral("only_in_spec");
        entry.resultType = QStringLiteral("only_in_spec");
        entry.specItem = sGrp.displayName;
        entry.specQty = sGrp.totalQty;
        entry.delta = sGrp.totalQty;
        entry.absDiff = sGrp.totalQty;
        entry.unit = collectCommonUnit(sGrp.sources);
        entry.unitCompatible = isUnitCompatible(entry.unit, options.allowedUnits);
        entry.specSources = buildSpecSourcesJson(sGrp.sources);
        entry.inputVersions = options.inputVersions;
        entry.explanation = QStringLiteral("Позиция '%1' (Спецификация=%2%3) присутствует только в спецификации и отсутствует на чертежах (область: %4).")
                                .arg(sGrp.displayName)
                                .arg(sGrp.totalQty, 0, 'g', 6)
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

AiPdfSpecExtraction AiReconciliationEngine::specSourcesFromPdfTables(const QString &file,
                                                                    const QString &fileSha256,
                                                                    const QJsonArray &pages)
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
                item.sheet = QStringLiteral("PDF_P%1_T%2").arg(pageNo).arg(t + 1);
                item.row = r + 1;
                item.name = name;
                item.mark = mark;
                item.code = code;
                item.unit = unit;
                item.address = QStringLiteral("стр.%1:T%2:R%3").arg(pageNo).arg(t + 1).arg(r + 1);
                item.qtyRef = item.nameRef = item.address;
                item.valueType = QStringLiteral("pdf_text");
                item.templateKind = QStringLiteral("pdf_spec_table");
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
    const QMap<QString, SpecSide> l = groupSpecification(left, dict), r = groupSpecification(right, dict);

    QMap<QString, int> counts{{QStringLiteral("matched"), 0}, {QStringLiteral("quantity_mismatch"), 0},
                              {QStringLiteral("unit_mismatch"), 0}, {QStringLiteral("ambiguous"), 0},
                              {QStringLiteral("only_in_left"), 0}, {QStringLiteral("only_in_right"), 0}};
    QJsonArray items;
    const auto side = [](const SpecSide &s) {
        double printed = 0.0;
        for (const AiReconcileSpecSource &src : s.sources) printed += src.qty;
        QJsonObject o{{QStringLiteral("item"), s.displayName}, {QStringLiteral("unit"), s.unit},
                      {QStringLiteral("sources"), buildSpecSourcesJson(s.sources)}};
        if (!s.mixed) o.insert(QStringLiteral("qty"), s.unit == s.base ? s.qty : printed);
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
                o.insert(QStringLiteral("delta"), b->qty - a->qty);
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
            } else if (qAbs(a.qty - b.qty) <= 1e-6 * qMax(1.0, qMax(qAbs(a.qty), qAbs(b.qty)))) {
                add(it.key(), QStringLiteral("matched"), &a, &b, QStringLiteral("Количество совпадает."));
            } else {
                add(it.key(), QStringLiteral("quantity_mismatch"), &a, &b, QStringLiteral("Количество различается."));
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
