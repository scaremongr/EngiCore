#include "AiReconciliationEngine.h"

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
