#include "AiChangeRegisterService.h"
#include "AiFileBoundaryPolicy.h"
#include "contracts/AiCoreContracts.h"
#include "AiDeliverableEngine.h"
#include "AiEngineeringTools.h"
#include "AiExcelProEngine.h"
#include "AiReconciliationEngine.h"
#include "AiToolCancellation.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QtMath>
#include <algorithm>

namespace {

QString resolvePathRelToBase(const QString &rawPath, const QString &baseDir)
{
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) return {};
    const QFileInfo fi(trimmed);
    if (fi.isAbsolute() || baseDir.trimmed().isEmpty()) {
        return QDir::cleanPath(trimmed);
    }
    return QDir::cleanPath(QDir(baseDir).filePath(trimmed));
}

QJsonArray normalizeManifestEntries(const QJsonArray &raw, const QString &baseDir)
{
    QJsonArray out;
    for (const QJsonValue &v : raw) {
        if (v.isString()) {
            out.append(QJsonObject{{QStringLiteral("file_path"), resolvePathRelToBase(v.toString(), baseDir)}});
        } else if (v.isObject()) {
            QJsonObject o = v.toObject();
            if (o.contains(QStringLiteral("file_path"))) {
                o.insert(QStringLiteral("file_path"), resolvePathRelToBase(o.value(QStringLiteral("file_path")).toString(), baseDir));
            } else if (o.contains(QStringLiteral("path"))) {
                o.insert(QStringLiteral("file_path"), resolvePathRelToBase(o.value(QStringLiteral("path")).toString(), baseDir));
            }
            out.append(o);
        }
    }
    return out;
}

QJsonArray extractAuditFilesArg(const AiPackageSnapshot &snap)
{
    QJsonArray filesArr;
    for (const AiPackageDocumentEntry &d : snap.documents) {
        QJsonObject o{
            {QStringLiteral("file_path"), d.filePath},
            {QStringLiteral("label"), d.relativePath.isEmpty() ? d.fileName : d.relativePath}
        };
        if (d.plotId > 0) o.insert(QStringLiteral("plot_id"), d.plotId);
        filesArr.append(o);
    }
    return filesArr;
}

struct PackageQuantities {
    QMap<QString, QPair<QString, double>> dwg;
    QMap<QString, QPair<QString, double>> spec;
    QSet<QString> matchedKeys;
};

PackageQuantities extractPackageQuantities(const QJsonObject &auditResult)
{
    PackageQuantities pq;
    // Start with raw extracted quantities (important when cross-check could not run due to missing/broken counterpart)
    const QJsonObject eq = auditResult.value(QStringLiteral("extracted_quantities")).toObject();
    const QJsonObject eqDwg = eq.value(QStringLiteral("dwg")).toObject();
    for (auto it = eqDwg.constBegin(); it != eqDwg.constEnd(); ++it) {
        const QJsonObject o = it.value().toObject();
        const QString ck = AiReconciliationEngine::normalizeKey(o.value(QStringLiteral("name")).toString(it.key()));
        if (!ck.isEmpty()) {
            pq.dwg.insert(ck, qMakePair(o.value(QStringLiteral("name")).toString(it.key()), o.value(QStringLiteral("qty")).toDouble(0.0)));
        }
    }
    const QJsonObject eqSpec = eq.value(QStringLiteral("spec")).toObject();
    for (auto it = eqSpec.constBegin(); it != eqSpec.constEnd(); ++it) {
        const QJsonObject o = it.value().toObject();
        const QString ck = AiReconciliationEngine::normalizeKey(o.value(QStringLiteral("name")).toString(it.key()));
        if (!ck.isEmpty()) {
            pq.spec.insert(ck, qMakePair(o.value(QStringLiteral("name")).toString(it.key()), o.value(QStringLiteral("qty")).toDouble(0.0)));
        }
    }

    // Override with scope-accurate values from AiReconciliationEngine when present
    const QJsonObject rec = auditResult.value(QStringLiteral("reconciliation")).toObject();
    for (const QJsonValue &iv : rec.value(QStringLiteral("items")).toArray()) {
        const QJsonObject io = iv.toObject();
        const QString key = AiReconciliationEngine::normalizeKey(io.value(QStringLiteral("item_key")).toString());
        const QString rt = io.value(QStringLiteral("result_type")).toString();
        if (key.isEmpty()) continue;

        if (!io.value(QStringLiteral("dwg_item")).toString().isEmpty()) {
            pq.dwg.insert(key, qMakePair(io.value(QStringLiteral("dwg_item")).toString(), io.value(QStringLiteral("dwg_qty")).toDouble(0.0)));
        }
        if (!io.value(QStringLiteral("spec_item")).toString().isEmpty()) {
            pq.spec.insert(key, qMakePair(io.value(QStringLiteral("spec_item")).toString(), io.value(QStringLiteral("spec_qty")).toDouble(0.0)));
        }
        if (rt == QLatin1String("matched")) {
            pq.matchedKeys.insert(key);
        }
    }
    return pq;
}

const QString kAuditFindingRule = QStringLiteral("audit_finding");
const QString kDrawingQuality = QStringLiteral("Чертёж DWG");

struct RemarkRecord {
    QString remarkKey;
    QString ruleId;
    QString itemKey;
    QString itemLabel;
    QString resultType;
    double dwgQty = 0.0;
    double specQty = 0.0;
    double absDiff = 0.0;
    QString unit;
    QJsonArray dwgSources;
    QJsonArray specSources;
    QString explanation;
};

struct PeriodQty {
    QString label;
    QJsonValue qty = QJsonValue::Null; // as printed, in `unit`; null = the item is absent
    QString unit;
    double inBase = 0.0;
    QString base;

    static PeriodQty of(const QString &label, double qty, const QString &unit)
    {
        PeriodQty q;
        q.label = label;
        q.qty = qty;
        q.unit = unit;
        q.inBase = qty * AiReconciliationEngine::unitToBase(unit, q.base);
        return q;
    }
    bool present() const { return !qty.isNull(); }
    /// Revisions are compared exactly: a small change is a change, only the unit may be written differently.
    bool differs(const PeriodQty &o) const
    {
        if (present() != o.present()) return true;
        return present() && (base != o.base || qAbs(inBase - o.inBase) > 1e-9 * qMax(1.0, qAbs(inBase)));
    }
    QString text() const { return present() ? QStringLiteral("%1 %2").arg(QString::number(qty.toDouble(), 'g', 10), unit).trimmed() : QStringLiteral("нет"); }
};

struct PeriodItem {
    PeriodQty previousDwg, currentDwg, previousSpec, currentSpec;
};

/// Quantities of both revisions under the same item keys: names, units and dictionary rules are applied to both alike.
QMap<QString, PeriodItem> comparePeriod(const AiAuditedQuantities &prev, const AiAuditedQuantities &curr, const AiReconciliationOptions &options)
{
    QMap<QString, PeriodItem> items;
    for (const QJsonValue &v : AiReconciliationEngine::reconcileSpecifications(prev.specification, curr.specification, options).value(QStringLiteral("items")).toArray()) {
        const QJsonObject o = v.toObject();
        PeriodItem &item = items[o.value(QStringLiteral("item_key")).toString()];
        const auto side = [&o](const QString &key) {
            const QJsonObject q = o.value(key).toObject();
            if (q.isEmpty()) return PeriodQty{};
            PeriodQty r = PeriodQty::of(q.value(QStringLiteral("item")).toString(), q.value(QStringLiteral("qty")).toDouble(), q.value(QStringLiteral("unit")).toString());
            if (!q.contains(QStringLiteral("qty"))) { // rows in units of different kinds: no total, the set of totals is compared
                QStringList parts;
                const QJsonObject byUnit = q.value(QStringLiteral("qty_by_unit")).toObject();
                for (auto it = byUnit.constBegin(); it != byUnit.constEnd(); ++it) parts << QStringLiteral("%1 %2").arg(QString::number(it.value().toDouble(), 'g', 10), it.key());
                r.base = r.unit = parts.join(QStringLiteral(" + "));
            }
            return r;
        };
        item.previousSpec = side(QStringLiteral("left"));
        item.currentSpec = side(QStringLiteral("right"));
    }

    AiReconciliationOptions opts = options;
    const QList<AiReconcileSpecSource> spec = prev.specification + curr.specification;
    QSet<QString> specKeys;
    for (const AiReconcileSpecSource &r : spec) for (const QString &n : {r.mark, r.name}) specKeys.insert(AiReconciliationEngine::normalizeKey(n));
    opts.knownItemKeys = specKeys;
    for (const AiAuditedQuantities *rev : {&prev, &curr}) {
        for (const AiReconcileDwgInsert &i : rev->inserts) opts.knownItemKeys.insert(AiReconciliationEngine::normalizeKey(i.name.isEmpty() ? i.blockName : i.name));
    }
    opts.knownItemKeys.remove(QString());
    for (const AiAuditedQuantities *rev : {&prev, &curr}) {
        QList<AiReconcileDwgInsert> inserts = rev->inserts;
        for (const AiReconcileDwgInsert &m : rev->measuredLayers) {
            if (specKeys.contains(AiReconciliationEngine::normalizeKey(m.name))) inserts << m;
        }
        for (const AiReconciliationEntry &e : AiReconciliationEngine::reconcile(inserts, spec, opts).items) {
            if (e.dwgItem.isEmpty()) continue;
            (rev == &prev ? items[e.itemKey].previousDwg : items[e.itemKey].currentDwg) = PeriodQty::of(e.dwgItem, e.dwgQty, e.unit);
        }
    }
    return items;
}

/// Files whose quantities are missing or incomplete, by side: drawings and specifications.
void unreadSides(const QJsonObject &audit, bool &dwg, bool &spec)
{
    for (const QJsonValue &v : audit.value(QStringLiteral("files_status")).toArray()) {
        const QJsonObject f = v.toObject();
        const QString status = f.value(QStringLiteral("status")).toString();
        bool unread = status == QLatin1String("failed") || status == QLatin1String("missing");
        for (const QJsonValue &sv : f.value(QStringLiteral("checks_skipped")).toArray()) {
            const QString skipped = sv.toString();
            unread = unread || skipped == QLatin1String("all") || skipped.startsWith(QLatin1String("uncertain_quantity")) ||
                     skipped == QLatin1String("pages_without_text_layer") || skipped == QLatin1String("full_dwg_items") ||
                     skipped == QLatin1String("inspect_dwg") || skipped == QLatin1String("extract_specification_items") ||
                     skipped == QLatin1String("read_document_content") || skipped == QLatin1String("full_document_text");
        }
        if (!unread) continue;
        const QString ext = QFileInfo(f.value(QStringLiteral("document")).toString()).suffix().toLower();
        (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") ? dwg : spec) = true;
    }
}

/// A register must not replace one of the documents it was made from.
QString outputError(const QJsonObject &registerJson, const QString &path)
{
    QStringList inputs;
    for (const QString &side : {QStringLiteral("previous_snapshot"), QStringLiteral("current_snapshot")}) {
        for (const QJsonValue &v : registerJson.value(side).toObject().value(QStringLiteral("documents")).toArray()) {
            inputs << v.toObject().value(QStringLiteral("file_path")).toString();
        }
    }
    return AiFileBoundaryPolicy::outputOverInputError({path}, inputs);
}

/// Quantities do not count, so that a contradiction stays the same remark when only they change. Names in «» are kept.
QString withoutQuantities(const QString &text)
{
    static const QRegularExpression part(QStringLiteral("«[^»]*»|[^\\d.,\\s«]+"));
    QString out;
    for (auto it = part.globalMatch(text); it.hasNext();) out += it.next().captured();
    return out;
}

QMap<QString, RemarkRecord> extractOpenRemarksFromAudit(const QJsonObject &auditResult)
{
    QMap<QString, RemarkRecord> map;
    const QJsonObject rec = auditResult.value(QStringLiteral("reconciliation")).toObject();
    for (const QJsonValue &iv : rec.value(QStringLiteral("items")).toArray()) {
        const QJsonObject io = iv.toObject();
        const QString rt = io.value(QStringLiteral("result_type")).toString();
        if (rt == QLatin1String("matched")) continue;

        const QString ruleId = io.value(QStringLiteral("rule_id")).toString(rt);
        const QString itemKey = io.value(QStringLiteral("item_key")).toString();
        if (itemKey.isEmpty()) continue;

        RemarkRecord r;
        r.remarkKey = QStringLiteral("%1::%2").arg(ruleId, itemKey);
        r.ruleId = ruleId;
        r.itemKey = itemKey;
        r.itemLabel = !io.value(QStringLiteral("dwg_item")).toString().isEmpty()
            ? io.value(QStringLiteral("dwg_item")).toString()
            : io.value(QStringLiteral("spec_item")).toString();
        r.resultType = rt;
        r.dwgQty = io.value(QStringLiteral("dwg_qty")).toDouble(0.0);
        r.specQty = io.value(QStringLiteral("spec_qty")).toDouble(0.0);
        r.absDiff = io.value(QStringLiteral("abs_diff")).toDouble(0.0);
        r.unit = io.value(QStringLiteral("unit")).toString();
        r.dwgSources = io.value(QStringLiteral("dwg_sources")).toArray();
        r.specSources = io.value(QStringLiteral("spec_sources")).toArray();
        r.explanation = io.value(QStringLiteral("explanation")).toString();
        map.insert(r.remarkKey, r);
    }

    // Contradictions and errors outside the drawing check above. What could not be read or counted is listed among the
    // unchecked items. Drawing quality has its own note: the audit shows only the first issues of a drawing, so nobody
    // could tell a corrected one from one that is no longer shown.
    static const QSet<QString> tracked{
        QStringLiteral("Сверка спецификаций"), QStringLiteral("Сверка PDF-спецификация ↔ Excel"), QStringLiteral("Excel / формулы"),
        QStringLiteral("Реквизиты комплекта"), QStringLiteral("Устаревшие ГОСТ / СП"), QStringLiteral("PDF-том")};
    for (const QJsonValue &fv : auditResult.value(QStringLiteral("findings")).toArray()) {
        const QJsonObject f = fv.toObject();
        const QString category = f.value(QStringLiteral("category")).toString();
        if (f.value(QStringLiteral("severity")).toString() == QLatin1String("info") || !tracked.contains(category)) {
            continue;
        }
        RemarkRecord r;
        r.ruleId = kAuditFindingRule;
        r.itemLabel = f.value(QStringLiteral("document")).toString();
        r.itemKey = category + QLatin1Char('|') + r.itemLabel;
        r.resultType = f.value(QStringLiteral("severity")).toString();
        r.explanation = QStringLiteral("%1: %2").arg(category, f.value(QStringLiteral("problem")).toString());
        const QString problem = f.value(QStringLiteral("problem")).toString();
        const QString base = r.ruleId + QStringLiteral("::") + r.itemKey + QLatin1Char('|') +
                             (category.startsWith(QStringLiteral("Сверка")) ? withoutQuantities(problem) : problem);
        r.remarkKey = base;
        for (int n = 2; map.contains(r.remarkKey); ++n) r.remarkKey = base + QStringLiteral("#%1").arg(n);
        map.insert(r.remarkKey, r);
    }
    return map;
}

/// Gives the earlier remarks the present file names. False if a document behind them left the package:
/// its remarks are then gone together with it, not corrected.
bool followRenamedDocuments(const QJsonObject &before, const QJsonObject &now, const AiRevisionPairingResult &pairing,
                            QMap<QString, RemarkRecord> &remarks)
{
    QHash<QString, QString> nameById, renamed;
    QSet<QString> names;
    for (const QJsonValue &v : now.value(QStringLiteral("documents")).toArray()) {
        const QJsonObject d = v.toObject();
        nameById.insert(d.value(QStringLiteral("logical_id")).toString(), d.value(QStringLiteral("file_name")).toString());
        names.insert(d.value(QStringLiteral("file_name")).toString());
    }
    for (const AiRevisionPair &p : pairing.pairs) renamed.insert(p.previous.fileName, p.current.fileName);
    bool allKept = true;
    for (const QJsonValue &v : before.value(QStringLiteral("documents")).toArray()) {
        const QJsonObject d = v.toObject();
        const QString name = d.value(QStringLiteral("file_name")).toString();
        if (renamed.contains(name)) continue;
        const QString byId = nameById.value(d.value(QStringLiteral("logical_id")).toString());
        if (names.contains(name)) continue;
        if (byId.isEmpty()) allKept = false;
        else renamed.insert(name, byId);
    }
    const QStringList keys = remarks.keys();
    for (const QString &key : keys) {
        RemarkRecord r = remarks.value(key);
        if (r.ruleId != kAuditFindingRule) continue;
        for (auto it = renamed.constBegin(); it != renamed.constEnd(); ++it) {
            if (it.key().isEmpty() || it.key() == it.value()) continue;
            for (QString *t : {&r.itemKey, &r.itemLabel, &r.remarkKey}) t->replace(it.key(), it.value());
        }
        if (r.remarkKey == key || remarks.contains(r.remarkKey)) continue;
        remarks.remove(key);
        remarks.insert(r.remarkKey, r);
    }
    return allKept;
}

QMap<QString, RemarkRecord> extractOpenRemarksFromPriorRegister(const QJsonObject &priorReg)
{
    QMap<QString, RemarkRecord> map;
    for (const QJsonValue &rv : priorReg.value(QStringLiteral("remarks")).toArray()) {
        const QJsonObject ro = rv.toObject();
        const QString ls = ro.value(QStringLiteral("lifecycle_state")).toString();
        if (ls == QLatin1String("closed")) continue;
        const QString rk = ro.value(QStringLiteral("remark_key")).toString();
        if (rk.isEmpty()) continue;

        RemarkRecord r;
        r.remarkKey = rk;
        r.ruleId = ro.value(QStringLiteral("rule_id")).toString();
        r.itemKey = ro.value(QStringLiteral("item_key")).toString();
        r.itemLabel = ro.value(QStringLiteral("item_label")).toString();
        r.resultType = ro.value(QStringLiteral("current_state")).toString();
        r.dwgQty = ro.value(QStringLiteral("current_dwg_qty")).toDouble(0.0);
        r.specQty = ro.value(QStringLiteral("current_spec_qty")).toDouble(0.0);
        r.absDiff = ro.value(QStringLiteral("current_abs_diff")).toDouble(0.0);
        r.unit = ro.value(QStringLiteral("unit")).toString();
        const QJsonObject srcs = ro.value(QStringLiteral("sources")).toObject();
        r.dwgSources = srcs.value(QStringLiteral("dwg_sources")).toArray();
        r.specSources = srcs.value(QStringLiteral("spec_sources")).toArray();
        r.explanation = ro.value(QStringLiteral("justification")).toString();
        map.insert(r.remarkKey, r);
    }
    return map;
}

QString summarizeSourcesList(const QJsonArray &dwgSources, const QJsonArray &specSources)
{
    QStringList parts;
    if (!dwgSources.isEmpty()) {
        QStringList dwgIds;
        for (int i = 0; i < qMin(dwgSources.size(), 4); ++i) {
            const QJsonObject o = dwgSources.at(i).toObject();
            dwgIds << QStringLiteral("%1[%2]").arg(o.value(QStringLiteral("file")).toString(), o.value(QStringLiteral("insert_id")).toString());
        }
        if (dwgSources.size() > 4) dwgIds << QStringLiteral("+%1").arg(dwgSources.size() - 4);
        parts << QStringLiteral("DWG: ") + dwgIds.join(QStringLiteral(", "));
    }
    if (!specSources.isEmpty()) {
        QStringList specIds;
        for (int i = 0; i < qMin(specSources.size(), 4); ++i) {
            const QJsonObject o = specSources.at(i).toObject();
            specIds << QStringLiteral("%1:%2").arg(o.value(QStringLiteral("file")).toString(), o.value(QStringLiteral("address")).toString());
        }
        parts << QStringLiteral("XLSX: ") + specIds.join(QStringLiteral(", "));
    }
    return parts.join(QStringLiteral(" | "));
}

} // namespace

bool AiChangeRegisterRequest::fromManifestJson(const QJsonObject &manifest,
                                               const QString &baseDir,
                                               AiChangeRegisterRequest &out,
                                               QString *errOut)
{
    if (manifest.contains(QStringLiteral("schema_version"))) {
        const QJsonValue sv = manifest.value(QStringLiteral("schema_version"));
        if (!sv.isDouble() || sv.toInt(-1) != 1) {
            if (errOut) *errOut = QStringLiteral("Неподдерживаемая schema_version манифеста: %1").arg(sv.toVariant().toString());
            return false;
        }
    }

    out = AiChangeRegisterRequest{};

    auto loadPackageSide = [&](const QString &key, QString &labelOut, QString &rootOut, QJsonArray &entriesOut) {
        const QJsonValue val = manifest.value(key);
        if (val.isArray()) {
            entriesOut = normalizeManifestEntries(val.toArray(), baseDir);
        } else if (val.isObject()) {
            const QJsonObject po = val.toObject();
            if (!po.value(QStringLiteral("label")).toString().trimmed().isEmpty()) {
                labelOut = po.value(QStringLiteral("label")).toString().trimmed();
            }
            if (!po.value(QStringLiteral("root_dir")).toString().trimmed().isEmpty()) {
                rootOut = resolvePathRelToBase(po.value(QStringLiteral("root_dir")).toString(), baseDir);
            }
            const QJsonArray arr = po.contains(QStringLiteral("files"))
                ? po.value(QStringLiteral("files")).toArray()
                : po.value(QStringLiteral("documents")).toArray();
            entriesOut = normalizeManifestEntries(arr, rootOut.isEmpty() ? baseDir : rootOut);
        }
    };

    loadPackageSide(QStringLiteral("previous"), out.previousLabel, out.previousRootDir, out.previousEntries);
    loadPackageSide(QStringLiteral("current"), out.currentLabel, out.currentRootDir, out.currentEntries);

    if (out.currentEntries.isEmpty() && out.previousEntries.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Манифест не содержит ни previous, ни current файлов.");
        return false;
    }

    for (const QJsonValue &bv : manifest.value(QStringLiteral("manual_bindings")).toArray()) {
        const QJsonObject bo = bv.toObject();
        AiManualRevisionBinding b;
        b.previousKey = bo.value(QStringLiteral("previous_key")).toString(bo.value(QStringLiteral("previous")).toString());
        b.currentKey = bo.value(QStringLiteral("current_key")).toString(bo.value(QStringLiteral("current")).toString());
        b.reason = bo.value(QStringLiteral("reason")).toString();
        if (!b.previousKey.isEmpty() && !b.currentKey.isEmpty()) {
            out.manualBindings.append(b);
        }
    }

    if (manifest.contains(QStringLiteral("counting_scope"))) {
        out.countingScope = manifest.value(QStringLiteral("counting_scope")).toString(QStringLiteral("model_only"));
    }
    out.dedupPaperRepeats = manifest.value(QStringLiteral("dedup_paper_repeats")).toBool(false);
    out.projectDictionary = manifest.value(QStringLiteral("project_dictionary")).toObject();
    out.allowedUnits = manifest.value(QStringLiteral("allowed_units")).toArray();
    out.checkNorms = manifest.value(QStringLiteral("check_norms")).toBool(false);
    out.checkDwgClashes = manifest.value(QStringLiteral("check_dwg_clashes")).toBool(false);

    if (manifest.value(QStringLiteral("previous_register")).isObject()) {
        out.previousRegisterJson = manifest.value(QStringLiteral("previous_register")).toObject();
    } else if (!manifest.value(QStringLiteral("previous_register_path")).toString().trimmed().isEmpty()) {
        const QString regPath = resolvePathRelToBase(manifest.value(QStringLiteral("previous_register_path")).toString(), baseDir);
        QFile rf(regPath);
        if (!rf.open(QIODevice::ReadOnly)) {
            if (errOut) *errOut = QStringLiteral("Не удалось прочитать previous_register_path: %1").arg(regPath);
            return false;
        }
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(rf.readAll(), &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            if (errOut) *errOut = QStringLiteral("Ошибка JSON в previous_register_path (%1): %2").arg(regPath, pe.errorString());
            return false;
        }
        out.previousRegisterJson = doc.object();
    }
    return true;
}

AiChangeRegisterResult AiChangeRegisterService::run(const AiChangeRegisterRequest &request)
{
    AiChangeRegisterResult res;
    if (request.currentEntries.isEmpty() && request.previousEntries.isEmpty()) {
        res.error = QStringLiteral("Не переданы документы ни для предыдущей, ни для текущей ревизии.");
        return res;
    }

    auto checkCancelled = [&]() -> bool {
        if (AiToolCancellation::isCancelled()) {
            res.ok = false;
            res.cancelled = true;
            res.error = QStringLiteral("Расчёт ведомости изменений остановлен пользователем.");
            return true;
        }
        return false;
    };

    if (checkCancelled()) return res;

    // 1. Capture snapshots for previous & current packages and pair them deterministically
    QString snapErr;
    const AiPackageSnapshot prevSnap = AiPackageSnapshot::captureFromManifestEntries(
        request.previousLabel, request.previousEntries, request.previousRootDir, &snapErr);
    if (checkCancelled()) return res;

    const AiPackageSnapshot currSnap = AiPackageSnapshot::captureFromManifestEntries(
        request.currentLabel, request.currentEntries, request.currentRootDir, &snapErr);
    if (checkCancelled()) return res;

    const AiRevisionPairingResult pairing = AiPackageSnapshot::pairRevisions(
        prevSnap, currSnap, request.manualBindings);

    // 2. Execute audits on previous & current packages cleanly
    AiAuditedQuantities prevRows, currRows;
    auto runPackageAudit = [&](const AiPackageSnapshot &snap, AiAuditedQuantities &rows) -> QJsonObject {
        if (snap.documents.isEmpty()) return QJsonObject{};
        return AiDeliverableEngine::auditCrossDocumentConsistency(QJsonObject{
            {QStringLiteral("files"), extractAuditFilesArg(snap)},
            {QStringLiteral("counting_scope"), request.countingScope},
            {QStringLiteral("dedup_paper_repeats"), request.dedupPaperRepeats},
            {QStringLiteral("project_dictionary"), request.projectDictionary},
            {QStringLiteral("allowed_units"), request.allowedUnits},
            {QStringLiteral("check_norms"), request.checkNorms},
            {QStringLiteral("check_dwg_clashes"), request.checkDwgClashes},
            {QStringLiteral("generate_report_docx"), false},
            {QStringLiteral("generate_report_xlsx"), false}
        }, &rows);
    };

    QJsonObject prevAuditResult;
    QString prevAuditError;
    if (!prevSnap.documents.isEmpty()) {
        const QJsonObject prevWrap = runPackageAudit(prevSnap, prevRows);
        if (checkCancelled()) return res;
        if (prevWrap.value(QStringLiteral("ok")).toBool()) {
            prevAuditResult = prevWrap.value(QStringLiteral("result")).toObject();
        } else {
            prevAuditError = prevWrap.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка аудита предыдущего комплекта."));
        }
    }

    QJsonObject currAuditResult;
    if (!currSnap.documents.isEmpty()) {
        const QJsonObject currWrap = runPackageAudit(currSnap, currRows);
        if (checkCancelled()) return res;
        if (!currWrap.value(QStringLiteral("ok")).toBool()) {
            res.error = currWrap.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка аудита текущего комплекта."));
            res.cancelled = AiToolCancellation::isCancelled();
            return res;
        }
        currAuditResult = currWrap.value(QStringLiteral("result")).toObject();
    }

    // 3. Document-level revision diffs for modified paired files
    QJsonArray docChangesArr;
    QStringList incompleteDocDiffReasons;
    for (const AiRevisionPair &pair : pairing.pairs) {
        if (checkCancelled()) return res;
        if (pair.status == QLatin1String("unchanged")) continue;
        QJsonObject dc{
            {QStringLiteral("pair_id"), pair.pairId},
            {QStringLiteral("status"), pair.status},
            {QStringLiteral("role"), pair.role},
            {QStringLiteral("format"), pair.format},
            {QStringLiteral("previous_file"), pair.previous.relativePath},
            {QStringLiteral("current_file"), pair.current.relativePath},
            {QStringLiteral("match_rule"), pair.matchRule},
            {QStringLiteral("content_changed"), pair.contentChanged}
        };
        if (pair.contentChanged && pair.previous.readStatus == QLatin1String("ok") && pair.current.readStatus == QLatin1String("ok")) {
            const QJsonObject cmp = AiEngineeringTools::compareDocumentVersions(QJsonObject{
                {QStringLiteral("file_path_old"), pair.previous.filePath},
                {QStringLiteral("file_path_new"), pair.current.filePath},
                {QStringLiteral("label_old"), pair.previous.relativePath},
                {QStringLiteral("label_new"), pair.current.relativePath}
            });
            AiOperationResult cmpOp;
            QString adapterErr;
            if (AiLegacyContractAdapter::fromLegacyComparisonResponse(cmp, pair.pairId, cmpOp, &adapterErr)) {
                dc.insert(QStringLiteral("operation_coverage"), cmpOp.coverageSummaryJson());
                QStringList cmpReasons;
                if (!cmpOp.isCompleteForRequiredAreas(&cmpReasons) && !cmpReasons.isEmpty()) {
                    incompleteDocDiffReasons << QStringLiteral("%1: %2").arg(pair.current.relativePath, cmpReasons.join(QStringLiteral("; ")));
                }
            } else if (!adapterErr.isEmpty()) {
                incompleteDocDiffReasons << QStringLiteral("%1: %2").arg(pair.current.relativePath, adapterErr);
            }
            if (cmp.value(QStringLiteral("ok")).toBool()) {
                dc.insert(QStringLiteral("diff_summary"), cmp.value(QStringLiteral("result")).toObject());
            } else {
                dc.insert(QStringLiteral("diff_error"), cmp.value(QStringLiteral("error")).toString());
            }
        }
        docChangesArr.append(dc);
    }

    for (const bool wasAdded : {true, false}) {
        for (const AiPackageDocumentEntry &d : wasAdded ? pairing.added : pairing.removed) {
            docChangesArr.append(QJsonObject{
                {QStringLiteral("status"), wasAdded ? QStringLiteral("added") : QStringLiteral("removed")},
                {QStringLiteral("role"), d.role},
                {QStringLiteral("format"), d.format},
                {QStringLiteral("previous_file"), wasAdded ? QString() : d.relativePath},
                {QStringLiteral("current_file"), wasAdded ? d.relativePath : QString()},
                {QStringLiteral("content_changed"), true}
            });
        }
    }

    // 4. Period changes across DWG & Spec item quantities
    const PackageQuantities currQty = extractPackageQuantities(currAuditResult);
    const bool currFilesHadFailureOrMissing =
        currAuditResult.value(QStringLiteral("files_summary")).toObject().value(QStringLiteral("failed")).toInt(0) > 0 ||
        currAuditResult.value(QStringLiteral("files_summary")).toObject().value(QStringLiteral("missing")).toInt(0) > 0;
    const bool currCrossExecuted = currAuditResult.value(QStringLiteral("cross_check")).toObject().value(QStringLiteral("executed")).toBool(false);
    const bool currComplete = currAuditResult.value(QStringLiteral("complete")).toBool(false);

    bool prevDwgUnread = !prevAuditError.isEmpty(), prevSpecUnread = prevDwgUnread, currDwgUnread = false, currSpecUnread = false;
    unreadSides(prevAuditResult, prevDwgUnread, prevSpecUnread);
    unreadSides(currAuditResult, currDwgUnread, currSpecUnread);

    AiReconciliationOptions periodOptions;
    periodOptions.countingScope = AiReconciliationEngine::parseCountingScope(request.countingScope);
    periodOptions.dedupPaperSpaceDuplicates = request.dedupPaperRepeats;
    for (const QJsonValue &v : request.allowedUnits) periodOptions.allowedUnits.insert(AiReconciliationEngine::normalizeUnit(v.toString()));
    for (auto it = request.projectDictionary.constBegin(); it != request.projectDictionary.constEnd(); ++it) {
        periodOptions.projectDictionary.insert(it.key(), it.value().toString());
    }

    // Without the previous revision nothing is known about changes: every item would look like a new one.
    const bool periodKnown = !prevSnap.documents.isEmpty();
    const QMap<QString, PeriodItem> period = periodKnown ? comparePeriod(prevRows, currRows, periodOptions) : QMap<QString, PeriodItem>{};
    QJsonArray periodChangesArr;
    int periodChangedCount = 0;
    for (auto it = period.constBegin(); it != period.constEnd(); ++it) {
        const PeriodItem &q = it.value();
        const bool dwgChanged = q.previousDwg.differs(q.currentDwg);
        const bool specChanged = q.previousSpec.differs(q.currentSpec);
        const bool readUnknown = (dwgChanged && (prevDwgUnread || currDwgUnread)) || (specChanged && (prevSpecUnread || currSpecUnread));
        const QString dwgText = QStringLiteral("%1 → %2").arg(q.previousDwg.text(), q.currentDwg.text());
        const QString specText = QStringLiteral("%1 → %2").arg(q.previousSpec.text(), q.currentSpec.text());

        QString changeKind = QStringLiteral("unchanged");
        QString summaryText = QStringLiteral("Без изменений за период");
        if (readUnknown) {
            changeKind = QStringLiteral("read_error_unknown");
            summaryText = QStringLiteral("Изменение не подтверждено: часть документов не прочитана полностью. Прочитано: чертежи %1, спецификация %2").arg(dwgText, specText);
        } else if (dwgChanged && specChanged) {
            changeKind = QStringLiteral("coordinated_change");
            const bool agree = !q.currentDwg.differs(q.currentSpec);
            summaryText = (agree ? QStringLiteral("Согласованное изменение DWG (%1) и Спецификации (%2)")
                                 : QStringLiteral("Изменены и DWG (%1), и Спецификация (%2); количества после изменения не равны")).arg(dwgText, specText);
        } else if (dwgChanged) {
            changeKind = QStringLiteral("dwg_only_change");
            summaryText = QStringLiteral("Изменение схемы DWG (%1), спецификация: %2").arg(dwgText, q.currentSpec.text());
        } else if (specChanged) {
            changeKind = QStringLiteral("spec_only_change");
            summaryText = QStringLiteral("Изменение спецификации (%1), схема DWG: %2").arg(specText, q.currentDwg.text());
        }
        if (dwgChanged || specChanged) ++periodChangedCount;

        const auto delta = [](const PeriodQty &before, const PeriodQty &after) -> QJsonValue {
            if (!before.present() && !after.present()) return 0.0;
            if (before.present() && after.present() && before.base != after.base) return QJsonValue::Null;
            QString base;
            const double factor = AiReconciliationEngine::unitToBase(after.present() ? after.unit : before.unit, base);
            const double d = ((after.present() ? after.inBase : 0.0) - (before.present() ? before.inBase : 0.0)) / factor;
            return QString::number(d, 'g', 12).toDouble(); // without the tail of binary arithmetic
        };
        QString label;
        for (const PeriodQty *x : {&q.currentDwg, &q.currentSpec, &q.previousDwg, &q.previousSpec}) if (label.isEmpty()) label = x->label;
        periodChangesArr.append(QJsonObject{
            {QStringLiteral("item_key"), it.key()},
            {QStringLiteral("item_label"), label},
            {QStringLiteral("previous_dwg_qty"), q.previousDwg.qty},
            {QStringLiteral("previous_spec_qty"), q.previousSpec.qty},
            {QStringLiteral("current_dwg_qty"), q.currentDwg.qty},
            {QStringLiteral("current_spec_qty"), q.currentSpec.qty},
            {QStringLiteral("previous_spec_unit"), q.previousSpec.unit},
            {QStringLiteral("current_spec_unit"), q.currentSpec.unit},
            {QStringLiteral("dwg_unit"), q.currentDwg.present() ? q.currentDwg.unit : q.previousDwg.unit},
            {QStringLiteral("dwg_delta"), delta(q.previousDwg, q.currentDwg)},
            {QStringLiteral("spec_delta"), delta(q.previousSpec, q.currentSpec)},
            {QStringLiteral("dwg_changed"), dwgChanged},
            {QStringLiteral("spec_changed"), specChanged},
            {QStringLiteral("change_kind"), changeKind},
            {QStringLiteral("summary"), summaryText}
        });
    }

    // 5. Recheck remarks lifecycle (new / recurring / closed / unknown_unconfirmed)
    QMap<QString, RemarkRecord> prevRemarks = !request.previousRegisterJson.isEmpty()
        ? extractOpenRemarksFromPriorRegister(request.previousRegisterJson)
        : extractOpenRemarksFromAudit(prevAuditResult);
    const QMap<QString, RemarkRecord> currRemarks = extractOpenRemarksFromAudit(currAuditResult);

    // Registers of earlier versions kept neither the audit findings nor the dots in item keys (К1.1 was К11).
    const bool priorIsOld = !request.previousRegisterJson.isEmpty() && !request.previousRegisterJson.value(QStringLiteral("tracks_audit_findings")).toBool();
    if (priorIsOld) {
        const QStringList oldKeys = prevRemarks.keys();
        for (const QString &old : oldKeys) {
            RemarkRecord r = prevRemarks.value(old);
            const QString key = AiReconciliationEngine::normalizeKey(r.itemLabel);
            if (key.isEmpty() || key == r.itemKey || currRemarks.contains(old)) continue;
            const QString renamed = QStringLiteral("%1::%2").arg(r.ruleId, key);
            if (prevRemarks.contains(renamed) || !(currRemarks.contains(renamed) || currQty.matchedKeys.contains(key))) continue;
            r.itemKey = key;
            r.remarkKey = renamed;
            prevRemarks.remove(old);
            prevRemarks.insert(renamed, r);
        }
    }
    const bool documentsKept = followRenamedDocuments(
        request.previousRegisterJson.isEmpty() ? prevSnap.toJson() : request.previousRegisterJson.value(QStringLiteral("current_snapshot")).toObject(),
        currSnap.toJson(), request.previousRegisterJson.isEmpty() ? pairing : AiRevisionPairingResult(), prevRemarks);

    QSet<QString> allRemarkKeys;
    for (auto it = prevRemarks.constBegin(); it != prevRemarks.constEnd(); ++it) allRemarkKeys.insert(it.key());
    for (auto it = currRemarks.constBegin(); it != currRemarks.constEnd(); ++it) allRemarkKeys.insert(it.key());
    QStringList sortedRemarkKeys = allRemarkKeys.values();
    sortedRemarkKeys.sort();

    // Pre-build unchecked items list before freshness check
    QJsonArray uncheckedArr;
    auto addUnchecked = [&](const QString &category, const QString &target, const QString &status, const QString &reason) {
        uncheckedArr.append(QJsonObject{
            {QStringLiteral("category"), category},
            {QStringLiteral("target"), target},
            {QStringLiteral("status"), status},
            {QStringLiteral("reason"), reason}
        });
    };

    for (const bool current : {true, false}) {
        for (const QJsonValue &fsv : (current ? currAuditResult : prevAuditResult).value(QStringLiteral("files_status")).toArray()) {
            const QJsonObject fso = fsv.toObject();
            const QString fst = fso.value(QStringLiteral("status")).toString();
            if (fst == QLatin1String("checked")) continue;
            QStringList errs;
            for (const QJsonValue &ev : fso.value(QStringLiteral("errors")).toArray()) errs << ev.toString();
            for (const QJsonValue &sv : fso.value(QStringLiteral("checks_skipped")).toArray()) errs << sv.toString();
            const QString why = errs.isEmpty() ? QStringLiteral("Неполная проверка файла") : errs.join(QStringLiteral("; "));
            addUnchecked(QStringLiteral("file_read"), fso.value(QStringLiteral("document")).toString(), fst,
                         current ? why : QStringLiteral("Предыдущая ревизия: %1").arg(why));
        }
    }
    if (!prevAuditError.isEmpty()) {
        addUnchecked(QStringLiteral("incomplete_check"), QStringLiteral("Предыдущая ревизия"), QStringLiteral("incomplete"), prevAuditError);
    }
    for (const QJsonValue &ir : currAuditResult.value(QStringLiteral("incomplete_reasons")).toArray()) {
        addUnchecked(QStringLiteral("incomplete_check"), QStringLiteral("Текущая ревизия"), QStringLiteral("incomplete"), ir.toString());
    }
    for (const AiAmbiguousRevisionGroup &ag : pairing.ambiguous) {
        addUnchecked(QStringLiteral("ambiguous_pairing"), ag.key, QStringLiteral("ambiguous"), ag.reason);
    }
    for (const QString &dr : incompleteDocDiffReasons) {
        addUnchecked(QStringLiteral("document_comparison"), QStringLiteral("Попарное сравнение ревизий"), QStringLiteral("incomplete"), dr);
    }

    QJsonArray remarksArr;
    for (const QString &rk : sortedRemarkKeys) {
        const bool inPrev = prevRemarks.contains(rk);
        const bool inCurr = currRemarks.contains(rk);
        const RemarkRecord &base = inCurr ? currRemarks.value(rk) : prevRemarks.value(rk);
        const RemarkRecord prevRec = prevRemarks.value(rk);

        QString lifecycleState;
        QString verStatus;
        bool closedConfirmed = false;
        QString currentState;
        QString justification;

        if (inCurr && !inPrev) {
            lifecycleState = QStringLiteral("new");
            verStatus = currComplete ? QStringLiteral("verified") : QStringLiteral("partial");
            currentState = base.resultType;
            justification = base.explanation;
            if (priorIsOld && base.ruleId == kAuditFindingRule) justification += QStringLiteral(" (В прошлом реестре такие замечания не велись, поэтому оно могло быть и раньше.)");
            ++res.newRemarksCount;
            ++res.openRemarksCount;
        } else if (inCurr && inPrev) {
            lifecycleState = QStringLiteral("recurring");
            verStatus = currComplete ? QStringLiteral("verified") : QStringLiteral("partial");
            currentState = base.resultType;
            justification = QStringLiteral("Повторное замечание с прошлой ревизии: %1").arg(base.explanation);
            ++res.recurringRemarksCount;
            ++res.openRemarksCount;
        } else {
            // Was open previously, absent from current open remarks -> verify whether closure is provably confirmed!
            const bool goneFinding = base.ruleId == kAuditFindingRule && documentsKept && !currFilesHadFailureOrMissing && currComplete;
            const bool matchedNow = currCrossExecuted && currQty.matchedKeys.contains(base.itemKey) && !currFilesHadFailureOrMissing && currComplete;
            if (goneFinding) {
                lifecycleState = QStringLiteral("closed");
                verStatus = QStringLiteral("verified");
                closedConfirmed = true;
                currentState = QStringLiteral("not_found");
                justification = QStringLiteral("Полная проверка тех же документов больше не находит это замечание. Было: %1").arg(base.explanation);
                ++res.closedRemarksCount;
            } else if (matchedNow) {
                lifecycleState = QStringLiteral("closed");
                verStatus = QStringLiteral("verified");
                closedConfirmed = true;
                currentState = QStringLiteral("matched");
                justification = QStringLiteral("Прежнее замечание закрыто и подтверждено двусторонней сверкой (DWG=%1, Спецификация=%2).")
                                    .arg(currQty.dwg.value(base.itemKey).second, 0, 'g', 6)
                                    .arg(currQty.spec.value(base.itemKey).second, 0, 'g', 6);
                ++res.closedRemarksCount;
            } else {
                lifecycleState = QStringLiteral("unknown_unconfirmed");
                verStatus = QStringLiteral("unverified");
                closedConfirmed = false;
                currentState = QStringLiteral("unknown");
                const QString ccReason = currAuditResult.value(QStringLiteral("cross_check")).toObject().value(QStringLiteral("reason")).toString();
                justification = QStringLiteral("Состояние неизвестно, закрытие прежнего замечания (%1) не подтверждено%2.")
                                    .arg(rk, ccReason.isEmpty() ? QString() : (QStringLiteral(": ") + ccReason));
                ++res.unknownRemarksCount;
                ++res.openRemarksCount;
                addUnchecked(QStringLiteral("unconfirmed_remark"), base.itemLabel.isEmpty() ? rk : base.itemLabel,
                             QStringLiteral("unknown_unconfirmed"), justification);
            }
        }

        const double curD = currQty.dwg.contains(base.itemKey) ? currQty.dwg.value(base.itemKey).second : 0.0;
        const double curS = currQty.spec.contains(base.itemKey) ? currQty.spec.value(base.itemKey).second : 0.0;

        remarksArr.append(QJsonObject{
            {QStringLiteral("remark_key"), rk},
            {QStringLiteral("rule_id"), base.ruleId},
            {QStringLiteral("item_key"), base.itemKey},
            {QStringLiteral("item_label"), base.itemLabel},
            {QStringLiteral("lifecycle_state"), lifecycleState},
            {QStringLiteral("verification_status"), verStatus},
            {QStringLiteral("closed_confirmed"), closedConfirmed},
            {QStringLiteral("previous_state"), inPrev ? prevRec.resultType : QStringLiteral("none")},
            {QStringLiteral("current_state"), currentState},
            {QStringLiteral("previous_dwg_qty"), inPrev && prevRec.ruleId != kAuditFindingRule ? QJsonValue(prevRec.dwgQty) : QJsonValue::Null},
            {QStringLiteral("previous_spec_qty"), inPrev && prevRec.ruleId != kAuditFindingRule ? QJsonValue(prevRec.specQty) : QJsonValue::Null},
            {QStringLiteral("current_dwg_qty"), currQty.dwg.contains(base.itemKey) ? QJsonValue(curD) : QJsonValue::Null},
            {QStringLiteral("current_spec_qty"), currQty.spec.contains(base.itemKey) ? QJsonValue(curS) : QJsonValue::Null},
            {QStringLiteral("current_abs_diff"), inCurr ? base.absDiff : (currQty.dwg.contains(base.itemKey) && currQty.spec.contains(base.itemKey) ? qAbs(curS - curD) : 0.0)},
            {QStringLiteral("unit"), base.unit},
            {QStringLiteral("sources"), QJsonObject{
                {QStringLiteral("dwg_sources"), base.dwgSources},
                {QStringLiteral("spec_sources"), base.specSources},
                {QStringLiteral("summary"), summarizeSourcesList(base.dwgSources, base.specSources)}
            }},
            {QStringLiteral("justification"), justification}
        });
    }

    // 6. Freshness / mid-run modification guard (B04 integration)
    const AiFreshnessCheckResult prevFresh = AiPackageSnapshot::verifyFreshness(prevSnap);
    const AiFreshnessCheckResult currFresh = AiPackageSnapshot::verifyFreshness(currSnap);
    QStringList staleReasons;
    staleReasons << prevFresh.reasons << currFresh.reasons;
    const bool isStale = prevFresh.stale || currFresh.stale;
    if (isStale) {
        for (const QString &sr : staleReasons) {
            addUnchecked(QStringLiteral("stale_input"), QStringLiteral("Изменение файла в ходе расчёта"), QStringLiteral("stale"), sr);
        }
    }

    res.stale = isStale;
    res.uncheckedCount = uncheckedArr.size();
    const bool overallComplete = currComplete && !prevDwgUnread && !prevSpecUnread && !isStale && res.unknownRemarksCount == 0 && pairing.ambiguous.isEmpty();
    res.complete = overallComplete;
    res.verificationStatus = isStale
        ? QStringLiteral("stale")
        : (overallComplete ? QStringLiteral("verified") : QStringLiteral("partial"));

    // Deterministic register_id from inputs & lifecycle counts (so repeat runs produce identical ID & content)
    QCryptographicHash ridHash(QCryptographicHash::Sha256);
    ridHash.addData(prevSnap.snapshotId.toUtf8());
    ridHash.addData(QByteArrayLiteral("|"));
    ridHash.addData(currSnap.snapshotId.toUtf8());
    ridHash.addData(QByteArrayLiteral("|"));
    ridHash.addData(request.countingScope.toUtf8());
    const QString registerId = QStringLiteral("reg_") + QString::fromLatin1(ridHash.result().toHex().left(16));

    QJsonObject regObj{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("register_id"), registerId},
        {QStringLiteral("generated_at_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {QStringLiteral("complete"), res.complete},
        {QStringLiteral("incomplete"), !res.complete},
        {QStringLiteral("stale"), res.stale},
        {QStringLiteral("verification_status"), res.verificationStatus},
        {QStringLiteral("counting_scope"), request.countingScope},
        {QStringLiteral("tracks_audit_findings"), true},
        {QStringLiteral("summary"), QJsonObject{
            {QStringLiteral("period_changes_count"), periodChangedCount},
            {QStringLiteral("document_changes_count"), docChangesArr.size()},
            {QStringLiteral("remarks_total"), remarksArr.size()},
            {QStringLiteral("open_remarks"), res.openRemarksCount},
            {QStringLiteral("new_remarks"), res.newRemarksCount},
            {QStringLiteral("recurring_remarks"), res.recurringRemarksCount},
            {QStringLiteral("closed_remarks"), res.closedRemarksCount},
            {QStringLiteral("unknown_unconfirmed_remarks"), res.unknownRemarksCount},
            {QStringLiteral("unchecked_items_count"), res.uncheckedCount},
            {QStringLiteral("ambiguous_pairs_count"), pairing.ambiguous.size()}
        }},
        {QStringLiteral("previous_snapshot"), prevSnap.toJson()},
        {QStringLiteral("current_snapshot"), currSnap.toJson()},
        {QStringLiteral("pairing"), pairing.toJson()},
        {QStringLiteral("document_changes"), docChangesArr},
        {QStringLiteral("period_changes"), periodChangesArr},
        {QStringLiteral("remarks"), remarksArr},
        {QStringLiteral("unchecked_items"), uncheckedArr},
        {QStringLiteral("stale_reasons"), QJsonArray::fromStringList(staleReasons)},
        {QStringLiteral("previous_audit_summary"), QJsonObject{
            {QStringLiteral("complete"), prevAuditResult.value(QStringLiteral("complete")).toBool(false)},
            {QStringLiteral("status"), prevAuditResult.value(QStringLiteral("status")).toString()},
            {QStringLiteral("cross_check"), prevAuditResult.value(QStringLiteral("cross_check")).toObject()}
        }},
        {QStringLiteral("current_audit_summary"), QJsonObject{
            {QStringLiteral("complete"), currAuditResult.value(QStringLiteral("complete")).toBool(false)},
            {QStringLiteral("status"), currAuditResult.value(QStringLiteral("status")).toString()},
            {QStringLiteral("cross_check"), currAuditResult.value(QStringLiteral("cross_check")).toObject()}
        }}
    };

    QStringList qualityFiles;
    for (const QJsonValue &v : currAuditResult.value(QStringLiteral("findings")).toArray()) {
        const QJsonObject f = v.toObject();
        const QString name = f.value(QStringLiteral("document")).toString();
        if (f.value(QStringLiteral("category")).toString() == kDrawingQuality && !qualityFiles.contains(name)) qualityFiles << name;
    }
    if (!qualityFiles.isEmpty()) {
        regObj.insert(QStringLiteral("drawing_quality_note"),
                      QStringLiteral("Замечания к качеству чертежей в реестр не входят. Они есть в файлах: %1. Полный список даёт audit_dwg.").arg(qualityFiles.join(QStringLiteral(", "))));
    }

    regObj.insert(QStringLiteral("period_compared"), periodKnown);
    if (!periodKnown) {
        regObj.insert(QStringLiteral("period_note"), QStringLiteral("Файлы предыдущей ревизии не переданы: изменения за период не определялись, проверен только текущий комплект."));
    }

    res.ok = true;
    res.registerJson = regObj;
    const AiOperationResult opResult = AiLegacyContractAdapter::fromChangeRegisterResult(res, registerId);
    regObj.insert(QStringLiteral("operation_result"), opResult.toJson());
    res.registerJson = regObj;
    return res;
}

bool AiChangeRegisterService::exportJson(const QJsonObject &registerJson, const QString &jsonPath, QString *errOut)
{
    if (const QString clash = outputError(registerJson, jsonPath); !clash.isEmpty()) {
        if (errOut) *errOut = clash;
        return false;
    }
    const QFileInfo fi(jsonPath);
    if (!fi.dir().exists() && !QDir().mkpath(fi.dir().absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать каталог для JSON: %1").arg(fi.dir().absolutePath());
        return false;
    }
    QSaveFile f(jsonPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть JSON для записи: %1").arg(f.errorString());
        return false;
    }
    const QByteArray data = QJsonDocument(registerJson).toJson(QJsonDocument::Indented);
    if (f.write(data) != data.size() || !AiFileBoundaryPolicy::commitChecked(f)) {
        if (errOut) *errOut = QStringLiteral("Ошибка фиксации JSON-файла: %1").arg(f.errorString());
        return false;
    }
    return true;
}

bool AiChangeRegisterService::exportXlsx(const QJsonObject &registerJson, const QString &xlsxPath, QString *errOut)
{
    if (const QString clash = outputError(registerJson, xlsxPath); !clash.isEmpty()) {
        if (errOut) *errOut = clash;
        return false;
    }
    const QFileInfo fi(xlsxPath);
    if (!fi.dir().exists() && !QDir().mkpath(fi.dir().absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать каталог для XLSX: %1").arg(fi.dir().absolutePath());
        return false;
    }

    const QJsonObject sum = registerJson.value(QStringLiteral("summary")).toObject();
    const bool complete = registerJson.value(QStringLiteral("complete")).toBool(false);
    const bool stale = registerJson.value(QStringLiteral("stale")).toBool(false);
    const QString verStatus = registerJson.value(QStringLiteral("verification_status")).toString();

    auto numOrText = [](const QJsonValue &v) -> QString {
        if (v.isNull() || v.isUndefined()) return QStringLiteral("н/д");
        if (v.isDouble()) return QString::number(v.toDouble(), 'g', 8);
        return v.toVariant().toString();
    };

    // Sheet 1: Сводка (strictly reflects JSON)
    QJsonArray summaryRows{
        QJsonArray{QStringLiteral("Идентификатор ведомости"), registerJson.value(QStringLiteral("register_id")).toString()},
        QJsonArray{QStringLiteral("Статус проверки"), verStatus},
        QJsonArray{QStringLiteral("Полнота расчёта (complete)"), complete ? QStringLiteral("ПОЛНАЯ") : QStringLiteral("НЕПОЛНАЯ")},
        QJsonArray{QStringLiteral("Актуальность файлов (stale)"), stale ? QStringLiteral("УСТАРЕЛА") : QStringLiteral("АКТУАЛЬНА")},
        QJsonArray{QStringLiteral("Область подсчёта"), registerJson.value(QStringLiteral("counting_scope")).toString()},
        QJsonArray{QStringLiteral("Изменений позиций за период"), sum.value(QStringLiteral("period_changes_count")).toInt()},
        QJsonArray{QStringLiteral("Всего замечаний"), sum.value(QStringLiteral("remarks_total")).toInt()},
        QJsonArray{QStringLiteral("Открытых замечаний (всего)"), sum.value(QStringLiteral("open_remarks")).toInt()},
        QJsonArray{QStringLiteral("Новых замечаний (new)"), sum.value(QStringLiteral("new_remarks")).toInt()},
        QJsonArray{QStringLiteral("Повторных замечаний (recurring)"), sum.value(QStringLiteral("recurring_remarks")).toInt()},
        QJsonArray{QStringLiteral("Закрытых замечаний (closed)"), sum.value(QStringLiteral("closed_remarks")).toInt()},
        QJsonArray{QStringLiteral("Неподтверждённых замечаний (unknown_unconfirmed)"), sum.value(QStringLiteral("unknown_unconfirmed_remarks")).toInt()},
        QJsonArray{QStringLiteral("Непроверенных элементов"), sum.value(QStringLiteral("unchecked_items_count")).toInt()}
    };

    if (registerJson.contains(QStringLiteral("period_note"))) {
        summaryRows.append(QJsonArray{QStringLiteral("Изменения за период"), registerJson.value(QStringLiteral("period_note")).toString()});
    }

    // Sheet 2: Изменения_ревизий
    QJsonArray changeRows;
    for (const QJsonValue &pv : registerJson.value(QStringLiteral("period_changes")).toArray()) {
        const QJsonObject p = pv.toObject();
        changeRows.append(QJsonArray{
            p.value(QStringLiteral("item_key")).toString(),
            p.value(QStringLiteral("item_label")).toString(),
            numOrText(p.value(QStringLiteral("previous_dwg_qty"))),
            numOrText(p.value(QStringLiteral("previous_spec_qty"))),
            numOrText(p.value(QStringLiteral("current_dwg_qty"))),
            numOrText(p.value(QStringLiteral("current_spec_qty"))),
            p.value(QStringLiteral("change_kind")).toString(),
            p.value(QStringLiteral("summary")).toString()
        });
    }

    for (const QJsonValue &dv : registerJson.value(QStringLiteral("document_changes")).toArray()) {
        const QJsonObject d = dv.toObject();
        const QString status = d.value(QStringLiteral("status")).toString();
        const QString file = d.value(QStringLiteral("current_file")).toString().isEmpty() ? d.value(QStringLiteral("previous_file")).toString()
                                                                                         : d.value(QStringLiteral("current_file")).toString();
        changeRows.append(QJsonArray{QString(), file, QString(), QString(), QString(), QString(), QStringLiteral("document_%1").arg(status),
                                     status == QLatin1String("added") ? QStringLiteral("Документ добавлен в комплект")
                                     : status == QLatin1String("removed") ? QStringLiteral("Документ исключён из комплекта")
                                                                          : QStringLiteral("Документ изменён")});
    }

    // Sheet 3: Замечания
    QJsonArray remarkRows;
    for (const QJsonValue &rv : registerJson.value(QStringLiteral("remarks")).toArray()) {
        const QJsonObject r = rv.toObject();
        remarkRows.append(QJsonArray{
            r.value(QStringLiteral("remark_key")).toString(),
            r.value(QStringLiteral("item_label")).toString(),
            r.value(QStringLiteral("rule_id")).toString(),
            r.value(QStringLiteral("lifecycle_state")).toString(),
            r.value(QStringLiteral("verification_status")).toString(),
            r.value(QStringLiteral("closed_confirmed")).toBool() ? QStringLiteral("ДА") : QStringLiteral("НЕТ"),
            numOrText(r.value(QStringLiteral("previous_dwg_qty"))),
            numOrText(r.value(QStringLiteral("previous_spec_qty"))),
            numOrText(r.value(QStringLiteral("current_dwg_qty"))),
            numOrText(r.value(QStringLiteral("current_spec_qty"))),
            numOrText(r.value(QStringLiteral("current_abs_diff"))),
            r.value(QStringLiteral("sources")).toObject().value(QStringLiteral("summary")).toString(),
            r.value(QStringLiteral("justification")).toString()
        });
    }

    // Sheet 4: Непроверенные
    QJsonArray uncheckedRows;
    for (const QJsonValue &uv : registerJson.value(QStringLiteral("unchecked_items")).toArray()) {
        const QJsonObject u = uv.toObject();
        uncheckedRows.append(QJsonArray{
            u.value(QStringLiteral("category")).toString(),
            u.value(QStringLiteral("target")).toString(),
            u.value(QStringLiteral("status")).toString(),
            u.value(QStringLiteral("reason")).toString()
        });
    }

    const QJsonArray sheets{
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("Сводка")},
            {QStringLiteral("title"), QStringLiteral("Сводная ведомость изменений и повторной проверки")},
            {QStringLiteral("headers"), QJsonArray{QStringLiteral("Показатель"), QStringLiteral("Значение")}},
            {QStringLiteral("rows"), summaryRows}
        },
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("Изменения_ревизий")},
            {QStringLiteral("title"), QStringLiteral("Изменения за период между ревизиями")},
            {QStringLiteral("headers"), QJsonArray{
                QStringLiteral("Ключ"), QStringLiteral("Позиция"), QStringLiteral("Раньше DWG"),
                QStringLiteral("Раньше XLSX"), QStringLiteral("Сейчас DWG"), QStringLiteral("Сейчас XLSX"),
                QStringLiteral("Тип изменения"), QStringLiteral("Описание")
            }},
            {QStringLiteral("rows"), changeRows}
        },
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("Замечания")},
            {QStringLiteral("title"), QStringLiteral("Состояние замечаний и подтверждение закрытия")},
            {QStringLiteral("headers"), QJsonArray{
                QStringLiteral("Ключ замечания"), QStringLiteral("Позиция"), QStringLiteral("Правило"),
                QStringLiteral("Жизненный цикл"), QStringLiteral("Статус проверки"), QStringLiteral("Закрытие подтверждено"),
                QStringLiteral("Раньше DWG"), QStringLiteral("Раньше XLSX"), QStringLiteral("Сейчас DWG"),
                QStringLiteral("Сейчас XLSX"), QStringLiteral("Расхождение"), QStringLiteral("Источники"),
                QStringLiteral("Обоснование")
            }},
            {QStringLiteral("rows"), remarkRows}
        },
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("Непроверенные")},
            {QStringLiteral("title"), QStringLiteral("Непроверенные позиции, отказы чтения и неоднозначности")},
            {QStringLiteral("headers"), QJsonArray{
                QStringLiteral("Категория"), QStringLiteral("Объект"), QStringLiteral("Состояние"), QStringLiteral("Причина")
            }},
            {QStringLiteral("rows"), uncheckedRows}
        }
    };

    const QJsonObject buildRes = AiExcelProEngine::buildExcelPro(QJsonObject{
        {QStringLiteral("output_path"), xlsxPath},
        {QStringLiteral("prevent_formula_injection"), true},
        {QStringLiteral("sheets"), sheets}
    });
    if (!buildRes.value(QStringLiteral("ok")).toBool()) {
        if (errOut) *errOut = buildRes.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка экспорта XLSX-ведомости."));
        return false;
    }
    return true;
}
