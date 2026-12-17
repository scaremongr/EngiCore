#include "twin/AiProjectTwinSync.h"
#include "runtime/AiContextBudgetManager.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>
#include <vector>

namespace {

constexpr double kDiffEps = 1e-4;

QString normKey(const QString &s)
{
    return s.trimmed().toLower();
}

void appendUniqueStr(QStringList &list, const QString &value)
{
    if (!value.isEmpty() && !list.contains(value)) {
        list.append(value);
    }
}

bool jsonValuesDiffer(const QJsonValue &a, const QJsonValue &b)
{
    if (a.isDouble() && b.isDouble()) {
        return std::abs(a.toDouble() - b.toDouble()) > kDiffEps;
    }
    return a != b;
}

bool sameDatum(const AiDatumAxis &a, const AiDatumAxis &b)
{
    return a.id == b.id &&
           a.name == b.name &&
           std::abs(a.coordMm - b.coordMm) <= kDiffEps &&
           a.meta == b.meta;
}

bool sameParameter(const AiTwinParameter &a, const AiTwinParameter &b)
{
    return !jsonValuesDiffer(a.value, b.value) &&
           a.unit == b.unit &&
           a.formula == b.formula &&
           a.description == b.description;
}

bool sameNode(const AiTwinNode &a, const AiTwinNode &b)
{
    return a.id == b.id &&
           a.kind == b.kind &&
           a.parentId == b.parentId &&
           a.hostId == b.hostId &&
           a.datumRef == b.datumRef &&
           a.props == b.props &&
           a.material == b.material &&
           a.layer == b.layer;
}

bool sameConstraint(const AiTwinConstraint &a, const AiTwinConstraint &b)
{
    return a.id == b.id &&
           a.kind == b.kind &&
           a.sourceId == b.sourceId &&
           a.targetId == b.targetId &&
           a.params == b.params;
}

bool projectMetaDiffer(const AiTwinProjectMeta &a, const AiTwinProjectMeta &b)
{
    return a.code != b.code ||
           a.name != b.name ||
           a.stage != b.stage ||
           a.units != b.units ||
           a.standardsProfile != b.standardsProfile ||
           a.metrics != b.metrics;
}

QString stripAxisPrefix(const QString &ref)
{
    const QString trimmed = ref.trimmed();
    const QString low = trimmed.toLower();
    if (low.startsWith(QLatin1String("x:")) ||
        low.startsWith(QLatin1String("y:")) ||
        low.startsWith(QLatin1String("z:"))) {
        return trimmed.mid(2).trimmed();
    }
    return trimmed;
}

bool datumRefAffected(const QString &datumRef,
                      const QSet<QString> &changedDatumX,
                      const QSet<QString> &changedDatumY,
                      const QSet<QString> &changedDatumZ)
{
    const QString raw = datumRef.trimmed();
    if (raw.isEmpty()) {
        return false;
    }
    const QString low = raw.toLower();
    if (low.startsWith(QLatin1String("x:"))) {
        return changedDatumX.contains(normKey(raw.mid(2)));
    }
    if (low.startsWith(QLatin1String("y:"))) {
        return changedDatumY.contains(normKey(raw.mid(2)));
    }
    if (low.startsWith(QLatin1String("z:"))) {
        return changedDatumZ.contains(normKey(raw.mid(2)));
    }
    const QString stripped = normKey(stripAxisPrefix(raw));
    return changedDatumX.contains(stripped) ||
           changedDatumY.contains(stripped) ||
           changedDatumZ.contains(stripped);
}

QList<int> topologicalOrderIndices(const QList<AiTwinArtifact> &artifacts)
{
    const int n = static_cast<int>(artifacts.size());
    QList<int> order;
    order.reserve(n);
    if (n == 0) {
        return order;
    }

    QHash<QString, int> idxByLowerId;
    for (int i = 0; i < n; ++i) {
        const QString k = normKey(artifacts[i].logicalId);
        if (!k.isEmpty() && !idxByLowerId.contains(k)) {
            idxByLowerId.insert(k, i);
        }
    }

    QVector<QList<int>> adj(n);
    QVector<int> inDegree(n, 0);
    for (int i = 0; i < n; ++i) {
        QSet<int> seenDeps;
        for (const QString &dep : artifacts[i].dependsOn) {
            const QString dk = normKey(dep);
            if (!idxByLowerId.contains(dk)) {
                continue;
            }
            const int u = idxByLowerId.value(dk);
            if (u == i || seenDeps.contains(u)) {
                continue;
            }
            seenDeps.insert(u);
            adj[u].append(i);
            ++inDegree[i];
        }
    }

    std::priority_queue<int, std::vector<int>, std::greater<int>> ready;
    for (int i = 0; i < n; ++i) {
        if (inDegree[i] == 0) {
            ready.push(i);
        }
    }

    QVector<bool> visited(n, false);
    while (!ready.empty()) {
        const int u = ready.top();
        ready.pop();
        if (visited[u]) {
            continue;
        }
        visited[u] = true;
        order.append(u);
        for (int v : adj[u]) {
            --inDegree[v];
            if (inDegree[v] == 0) {
                ready.push(v);
            }
        }
    }

    for (int i = 0; i < n; ++i) {
        if (!visited[i]) {
            order.append(i);
        }
    }
    return order;
}

QString cascadeActionForKind(const QString &kind)
{
    const QString k = normKey(kind);
    if (k == QLatin1String("dwg")) return QStringLiteral("regenerate_dwg_ir_layers");
    if (k == QLatin1String("ifc")) return QStringLiteral("regenerate_ifc");
    if (k == QLatin1String("step") || k == QLatin1String("stp")) return QStringLiteral("regenerate_step");
    if (k == QLatin1String("iges") || k == QLatin1String("igs")) return QStringLiteral("regenerate_iges");
    if (k == QLatin1String("xlsx")) return QStringLiteral("recalculate_xlsx_schedules");
    if (k == QLatin1String("docx")) return QStringLiteral("update_docx_tables");
    if (k == QLatin1String("pdf")) return QStringLiteral("republish_pdf_album");
    return QStringLiteral("regenerate_artifact");
}

QString formatCoord(double coordMm)
{
    if (std::abs(coordMm - std::round(coordMm)) < 1e-6) {
        return QString::number(static_cast<qint64>(std::llround(coordMm)));
    }
    return QString::number(coordMm, 'f', 1);
}

QString formatJsonValueCompact(const QJsonValue &val)
{
    if (val.isDouble()) {
        return formatCoord(val.toDouble());
    }
    if (val.isBool()) {
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    }
    if (val.isString()) {
        return val.toString();
    }
    if (val.isArray()) {
        return QStringLiteral("[%1 items]").arg(val.toArray().size());
    }
    if (val.isObject()) {
        return QStringLiteral("{%1 keys}").arg(val.toObject().size());
    }
    return QStringLiteral("null");
}

QString fitMarkdownToTokenBudget(QString md, int maxTokens, bool &truncatedOut)
{
    truncatedOut = false;
    if (maxTokens <= 0) {
        truncatedOut = !md.isEmpty();
        return QString();
    }
    if (AiContextBudgetManager::estimateTextTokens(md) <= maxTokens) {
        return md;
    }
    truncatedOut = true;
    const QString suffix = QStringLiteral("\n...[truncated]");
    QStringList lines = md.split(QLatin1Char('\n'));
    while (lines.size() > 1) {
        lines.removeLast();
        const QString cand = lines.join(QLatin1Char('\n')) + suffix;
        if (AiContextBudgetManager::estimateTextTokens(cand) <= maxTokens) {
            return cand;
        }
    }
    QString cur = md;
    while (!cur.isEmpty() && AiContextBudgetManager::estimateTextTokens(cur + QStringLiteral("...")) > maxTokens) {
        cur.chop(std::max<qsizetype>(1, cur.size() / 8));
    }
    if (cur.isEmpty()) {
        return QString();
    }
    return cur + QStringLiteral("...");
}

QString extractTrailingIdAfterColon(const QString &label)
{
    const qsizetype idx = label.lastIndexOf(QLatin1Char(':'));
    return idx >= 0 ? normKey(label.mid(idx + 1)) : normKey(label);
}

} // namespace

QJsonObject AiParamDelta::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("name"), name},
        {QStringLiteral("change_kind"), changeKind},
        {QStringLiteral("from"), fromValue},
        {QStringLiteral("to"), toValue}
    };
    if (!unit.isEmpty()) {
        obj.insert(QStringLiteral("unit"), unit);
    }
    return obj;
}

QJsonObject AiDatumDelta::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("axis"), axis},
        {QStringLiteral("change_kind"), changeKind},
        {QStringLiteral("from_mm"), fromMm},
        {QStringLiteral("to_mm"), toMm}
    };
    if (!fromMeta.isEmpty()) {
        obj.insert(QStringLiteral("from_meta"), fromMeta);
    }
    if (!toMeta.isEmpty()) {
        obj.insert(QStringLiteral("to_meta"), toMeta);
    }
    return obj;
}

QJsonObject AiStaleArtifactEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("logical_id"), logicalId},
        {QStringLiteral("path"), path},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("reason"), reason},
        {QStringLiteral("triggered_by"), QJsonArray::fromStringList(triggeredBy)}
    };
}

QJsonObject AiTwinDiffReport::toJson() const
{
    QJsonArray pArr;
    for (const AiParamDelta &d : parametersChanged) pArr.append(d.toJson());
    QJsonArray dArr;
    for (const AiDatumDelta &d : datumsChanged) dArr.append(d.toJson());
    QJsonArray stDetArr;
    for (const AiStaleArtifactEntry &s : staleArtifactDetails) stDetArr.append(s.toJson());

    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("domain"), domain},
        {QStringLiteral("has_changes"), hasChanges},
        {QStringLiteral("old_ir_sha256"), oldIrSha256},
        {QStringLiteral("new_ir_sha256"), newIrSha256},
        {QStringLiteral("parameters_changed"), pArr},
        {QStringLiteral("datums_changed"), dArr},
        {QStringLiteral("nodes_added"), QJsonArray::fromStringList(nodesAdded)},
        {QStringLiteral("nodes_removed"), QJsonArray::fromStringList(nodesRemoved)},
        {QStringLiteral("nodes_modified"), QJsonArray::fromStringList(nodesModified)},
        {QStringLiteral("constraints_changed"), QJsonArray::fromStringList(constraintsChanged)},
        {QStringLiteral("derived_deltas"), derivedDeltas},
        {QStringLiteral("stale_artifacts"), QJsonArray::fromStringList(staleArtifacts)},
        {QStringLiteral("stale_artifact_details"), stDetArr}
    };
    if (!error.isEmpty()) {
        obj.insert(QStringLiteral("error"), error);
    }
    return obj;
}

QJsonObject AiArtifactSyncStatus::toJson() const
{
    return QJsonObject{
        {QStringLiteral("logical_id"), logicalId},
        {QStringLiteral("path"), path},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("state"), state},
        {QStringLiteral("exists_on_disk"), existsOnDisk},
        {QStringLiteral("file_size_bytes"), fileSizeBytes},
        {QStringLiteral("actual_file_sha256"), actualFileSha256},
        {QStringLiteral("recorded_file_sha256"), recordedFileSha256},
        {QStringLiteral("recorded_source_ir_sha256"), recordedSourceIrSha256},
        {QStringLiteral("current_ir_sha256"), currentIrSha256},
        {QStringLiteral("reason"), reason},
        {QStringLiteral("stale_dependencies"), QJsonArray::fromStringList(staleDependencies)}
    };
}

QJsonObject AiProjectSyncReport::toJson() const
{
    QJsonArray artArr;
    for (const AiArtifactSyncStatus &a : artifacts) artArr.append(a.toJson());
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("domain"), domain},
        {QStringLiteral("in_sync"), inSync},
        {QStringLiteral("twin_path"), twinPath},
        {QStringLiteral("project_root_dir"), projectRootDir},
        {QStringLiteral("current_ir_sha256"), currentIrSha256},
        {QStringLiteral("total_artifacts"), totalArtifacts},
        {QStringLiteral("up_to_date_count"), upToDateCount},
        {QStringLiteral("stale_count"), staleCount},
        {QStringLiteral("missing_count"), missingCount},
        {QStringLiteral("stale_artifacts"), QJsonArray::fromStringList(staleArtifacts)},
        {QStringLiteral("missing_artifacts"), QJsonArray::fromStringList(missingArtifacts)},
        {QStringLiteral("artifacts"), artArr},
        {QStringLiteral("sheet_overrides_count"), sheetOverridesCount},
        {QStringLiteral("orphaned_overrides"), QJsonArray::fromStringList(orphanedOverrides)}
    };
    if (!error.isEmpty()) {
        obj.insert(QStringLiteral("error"), error);
    }
    return obj;
}

QJsonObject AiCascadeStep::toJson() const
{
    return QJsonObject{
        {QStringLiteral("order"), order},
        {QStringLiteral("logical_id"), logicalId},
        {QStringLiteral("path"), path},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("action"), action},
        {QStringLiteral("preserves_user_layers"), preservesUserLayers},
        {QStringLiteral("applies_sheet_overrides"), appliesSheetOverrides},
        {QStringLiteral("reason"), reason}
    };
}

QJsonObject AiCascadePlan::toJson() const
{
    QJsonArray stArr;
    for (const AiCascadeStep &s : steps) stArr.append(s.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("requires_user_approval"), requiresUserApproval},
        {QStringLiteral("domain"), domain},
        {QStringLiteral("ir_sha256"), irSha256},
        {QStringLiteral("project_root_dir"), projectRootDir},
        {QStringLiteral("step_count"), static_cast<int>(steps.size())},
        {QStringLiteral("steps"), stArr},
        {QStringLiteral("summary"), summary}
    };
}

QJsonObject AiSheetAnnotationOverride::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("semantic_id"), semanticId},
        {QStringLiteral("layout"), layout},
        {QStringLiteral("offset_dx_mm"), offsetDxMm},
        {QStringLiteral("offset_dy_mm"), offsetDyMm},
        {QStringLiteral("hidden"), hidden}
    };
    if (hasLabelOverride || !labelOverride.isEmpty()) {
        obj.insert(QStringLiteral("label_override"), labelOverride);
    }
    if (!note.isEmpty()) {
        obj.insert(QStringLiteral("note"), note);
    }
    return obj;
}

bool AiSheetAnnotationOverride::fromJson(const QJsonObject &obj, AiSheetAnnotationOverride &out, QString *errOut)
{
    AiSheetAnnotationOverride item;
    item.semanticId = obj.value(QStringLiteral("semantic_id")).toString().trimmed();
    item.layout = obj.value(QStringLiteral("layout")).toString().trimmed();
    if (item.semanticId.isEmpty() || item.layout.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("Переопределение sheet_overrides должно содержать 'semantic_id' и 'layout'.");
        }
        return false;
    }
    item.offsetDxMm = obj.value(QStringLiteral("offset_dx_mm")).toDouble(0.0);
    item.offsetDyMm = obj.value(QStringLiteral("offset_dy_mm")).toDouble(0.0);
    if (!std::isfinite(item.offsetDxMm) || !std::isfinite(item.offsetDyMm)) {
        if (errOut) {
            *errOut = QStringLiteral("Смещения offset_dx_mm/offset_dy_mm должны быть конечными числами.");
        }
        return false;
    }
    if (obj.contains(QStringLiteral("label_override")) && obj.value(QStringLiteral("label_override")).isString()) {
        item.hasLabelOverride = true;
        item.labelOverride = obj.value(QStringLiteral("label_override")).toString();
    }
    item.hidden = obj.value(QStringLiteral("hidden")).toBool(false);
    item.note = obj.value(QStringLiteral("note")).toString().trimmed();
    out = item;
    return true;
}

QJsonObject AiSheetOverrides::toJson() const
{
    QJsonArray arr;
    for (const AiSheetAnnotationOverride &item : overrides) {
        arr.append(item.toJson());
    }
    QJsonObject obj{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("overrides"), arr}
    };
    if (!projectCode.isEmpty()) {
        obj.insert(QStringLiteral("project_code"), projectCode);
    }
    return obj;
}

bool AiSheetOverrides::fromJson(const QJsonObject &obj, AiSheetOverrides &out, QString *errOut)
{
    int ver = kSupportedSchemaVersion;
    if (obj.contains(QStringLiteral("schema_version"))) {
        if (!obj.value(QStringLiteral("schema_version")).isDouble()) {
            if (errOut) *errOut = QStringLiteral("Некорректное поле 'schema_version' в sheet_overrides.json.");
            return false;
        }
        ver = obj.value(QStringLiteral("schema_version")).toInt(-1);
        if (ver != kSupportedSchemaVersion) {
            if (errOut) {
                *errOut = QStringLiteral("Неподдерживаемая версия sheet_overrides.json: %1 (ожидается %2).")
                              .arg(ver).arg(kSupportedSchemaVersion);
            }
            return false;
        }
    }
    if (!obj.value(QStringLiteral("overrides")).isArray()) {
        if (errOut) *errOut = QStringLiteral("Файл sheet_overrides.json должен содержать массив 'overrides'.");
        return false;
    }

    AiSheetOverrides res;
    res.schemaVersion = ver;
    res.projectCode = obj.value(QStringLiteral("project_code")).toString().trimmed();
    const QJsonArray arr = obj.value(QStringLiteral("overrides")).toArray();
    for (int i = 0; i < arr.size(); ++i) {
        if (!arr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент overrides[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiSheetAnnotationOverride item;
        if (!AiSheetAnnotationOverride::fromJson(arr.at(i).toObject(), item, errOut)) {
            return false;
        }
        res.overrides.append(item);
    }
    out = res;
    return true;
}

bool AiSheetOverrides::loadFromFile(const QString &filePath, AiSheetOverrides &out, QString *errOut)
{
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан путь к sheet_overrides.json.");
        return false;
    }
    QFile f(cleanPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть '%1': %2").arg(cleanPath, f.errorString());
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) {
            *errOut = QStringLiteral("Ошибка JSON в '%1': %2").arg(cleanPath, pe.errorString());
        }
        return false;
    }
    return fromJson(doc.object(), out, errOut);
}

bool AiSheetOverrides::saveToFile(const QString &filePath, QString *errOut) const
{
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан путь сохранения sheet_overrides.json.");
        return false;
    }
    const QFileInfo fi(cleanPath);
    if (!fi.absolutePath().isEmpty() && !QDir().mkpath(fi.absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать каталог '%1'.").arg(fi.absolutePath());
        return false;
    }
    QFile f(cleanPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Не удалось записать '%1': %2").arg(cleanPath, f.errorString());
        return false;
    }
    const QByteArray bytes = QJsonDocument(toJson()).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size()) {
        if (errOut) *errOut = QStringLiteral("Ошибка записи '%1': %2").arg(cleanPath, f.errorString());
        return false;
    }
    return true;
}

void AiSheetOverrides::upsertOverride(const AiSheetAnnotationOverride &item)
{
    for (int i = 0; i < overrides.size(); ++i) {
        if (overrides[i].semanticId.compare(item.semanticId, Qt::CaseInsensitive) == 0 &&
            overrides[i].layout.compare(item.layout, Qt::CaseInsensitive) == 0) {
            overrides[i] = item;
            return;
        }
    }
    overrides.append(item);
}

const AiSheetAnnotationOverride *AiSheetOverrides::findOverride(const QString &semanticId,
                                                                const QString &layout) const
{
    const QString sid = semanticId.trimmed();
    const QString lay = layout.trimmed();
    for (const AiSheetAnnotationOverride &item : overrides) {
        if (item.semanticId.compare(sid, Qt::CaseInsensitive) == 0 &&
            item.layout.compare(lay, Qt::CaseInsensitive) == 0) {
            return &item;
        }
    }
    return nullptr;
}

QStringList AiSheetOverrides::findOrphanedSemanticIds(const AiProjectTwin &twin) const
{
    QStringList orphaned;
    QSet<QString> nodeIdsLower;
    for (const AiTwinNode &n : twin.nodes) {
        if (!n.id.trimmed().isEmpty()) {
            nodeIdsLower.insert(normKey(n.id));
        }
    }
    const auto pack = AiTwinDomainRegistry::instance().findPack(twin.domain);

    for (const AiSheetAnnotationOverride &item : overrides) {
        const QString sid = item.semanticId.trimmed();
        const QString low = sid.toLower();
        bool knownPrefix = false;
        bool validRef = true;

        if (low.startsWith(QLatin1String("dim:axis:")) || low.startsWith(QLatin1String("dim:datum:"))) {
            knownPrefix = true;
            const qsizetype prefixLen = low.startsWith(QLatin1String("dim:axis:")) ? 9 : 10;
            const QString pair = sid.mid(prefixLen).trimmed();
            const QStringList parts = pair.split(QLatin1Char('-'), Qt::SkipEmptyParts);
            if (parts.size() != 2) {
                validRef = false;
            } else {
                const QString a = parts[0].trimmed();
                const QString b = parts[1].trimmed();
                const bool bothX = (twin.datums.findX(a) != nullptr && twin.datums.findX(b) != nullptr);
                const bool bothY = (twin.datums.findY(a) != nullptr && twin.datums.findY(b) != nullptr);
                const bool bothZ = (twin.datums.findZ(a) != nullptr && twin.datums.findZ(b) != nullptr);
                validRef = bothX || bothY || bothZ;
            }
        } else if (low.startsWith(QLatin1String("axis:x:")) || low.startsWith(QLatin1String("datum:x:"))) {
            knownPrefix = true;
            const qsizetype prefixLen = low.startsWith(QLatin1String("axis:x:")) ? 7 : 8;
            validRef = (twin.datums.findX(sid.mid(prefixLen)) != nullptr);
        } else if (low.startsWith(QLatin1String("axis:y:")) || low.startsWith(QLatin1String("datum:y:"))) {
            knownPrefix = true;
            const qsizetype prefixLen = low.startsWith(QLatin1String("axis:y:")) ? 7 : 8;
            validRef = (twin.datums.findY(sid.mid(prefixLen)) != nullptr);
        } else if (low.startsWith(QLatin1String("datum:z:"))) {
            knownPrefix = true;
            validRef = (twin.datums.findZ(sid.mid(8)) != nullptr);
        } else if (low.startsWith(QLatin1String("node:")) ||
                   low.startsWith(QLatin1String("tag:node:")) ||
                   low.startsWith(QLatin1String("callout:part:"))) {
            knownPrefix = true;
            QString target;
            if (low.startsWith(QLatin1String("node:"))) {
                target = sid.mid(5).trimmed();
            } else if (low.startsWith(QLatin1String("tag:node:"))) {
                target = sid.mid(9).trimmed();
            } else {
                target = sid.mid(13).trimmed();
            }
            validRef = nodeIdsLower.contains(normKey(target));
        } else if (pack && pack->recognizesSemanticPrefix(sid)) {
            knownPrefix = true;
            validRef = pack->hasSemanticTarget(twin, sid);
        }

        if (knownPrefix && !validRef) {
            appendUniqueStr(orphaned, sid);
        }
    }
    return orphaned;
}

QJsonObject AiProjectDigest::toJson() const
{
    return QJsonObject{
        {QStringLiteral("markdown"), markdown},
        {QStringLiteral("domain"), domain},
        {QStringLiteral("ir_sha256"), irSha256},
        {QStringLiteral("estimated_tokens"), estimatedTokens},
        {QStringLiteral("truncated"), truncated}
    };
}

AiTwinDiffReport AiProjectTwinSync::diffProjectTwin(const AiProjectTwin &oldTwin, const AiProjectTwin &newTwin)
{
    AiTwinDiffReport report;
    report.ok = true;
    report.domain = !newTwin.domain.isEmpty() ? newTwin.domain : oldTwin.domain;
    report.oldIrSha256 = oldTwin.computeModelSha256();
    report.newIrSha256 = newTwin.computeModelSha256();

    QSet<QString> changedTokens;
    QSet<QString> changedDatumX;
    QSet<QString> changedDatumY;
    QSet<QString> changedDatumZ;
    QSet<QString> changedParamKeys;
    QSet<QString> changedEntityIds;

    if (projectMetaDiffer(oldTwin.project, newTwin.project) ||
        oldTwin.domain != newTwin.domain ||
        oldTwin.schemaVersion != newTwin.schemaVersion) {
        changedTokens.insert(QStringLiteral("project"));
    }

    // 1. Universal parameters
    {
        QHash<QString, AiTwinParameter> oldPMap, newPMap;
        QStringList allKeys;
        for (auto it = oldTwin.parameters.cbegin(); it != oldTwin.parameters.cend(); ++it) {
            const QString display = it.value().name.isEmpty() ? it.key() : it.value().name;
            const QString k = normKey(display);
            oldPMap.insert(k, it.value());
            appendUniqueStr(allKeys, k);
        }
        for (auto it = newTwin.parameters.cbegin(); it != newTwin.parameters.cend(); ++it) {
            const QString display = it.value().name.isEmpty() ? it.key() : it.value().name;
            const QString k = normKey(display);
            newPMap.insert(k, it.value());
            appendUniqueStr(allKeys, k);
        }
        std::sort(allKeys.begin(), allKeys.end());

        for (const QString &k : allKeys) {
            const bool inOld = oldPMap.contains(k);
            const bool inNew = newPMap.contains(k);
            if (!inOld && inNew) {
                const AiTwinParameter &np = newPMap[k];
                const QString name = np.name.isEmpty() ? k : np.name;
                report.parametersChanged.append(AiParamDelta{
                    name,
                    QStringLiteral("added"),
                    QJsonValue(),
                    np.value,
                    np.unit
                });
                changedParamKeys.insert(k);
                changedTokens.insert(QStringLiteral("parameters"));
                changedTokens.insert(QStringLiteral("param:%1").arg(k));
            } else if (inOld && !inNew) {
                const AiTwinParameter &op = oldPMap[k];
                const QString name = op.name.isEmpty() ? k : op.name;
                report.parametersChanged.append(AiParamDelta{
                    name,
                    QStringLiteral("removed"),
                    op.value,
                    QJsonValue(),
                    op.unit
                });
                changedParamKeys.insert(k);
                changedTokens.insert(QStringLiteral("parameters"));
                changedTokens.insert(QStringLiteral("param:%1").arg(k));
            } else if (inOld && inNew) {
                const AiTwinParameter &op = oldPMap[k];
                const AiTwinParameter &np = newPMap[k];
                if (!sameParameter(op, np)) {
                    const QString name = !np.name.isEmpty() ? np.name : op.name;
                    report.parametersChanged.append(AiParamDelta{
                        name,
                        QStringLiteral("modified"),
                        op.value,
                        np.value,
                        !np.unit.isEmpty() ? np.unit : op.unit
                    });
                    changedParamKeys.insert(k);
                    changedTokens.insert(QStringLiteral("parameters"));
                    changedTokens.insert(QStringLiteral("param:%1").arg(k));
                }
            }
        }
    }

    // 2. Universal datums (x / y / z)
    auto diffDatumFamily = [&](const QString &prefix,
                               const QList<AiDatumAxis> &oldList,
                               const QList<AiDatumAxis> &newList,
                               QSet<QString> &changedIdSet) {
        QHash<QString, AiDatumAxis> oldMap, newMap;
        for (const AiDatumAxis &d : oldList) oldMap.insert(normKey(d.id), d);
        for (const AiDatumAxis &d : newList) newMap.insert(normKey(d.id), d);

        for (const AiDatumAxis &nd : newList) {
            const QString k = normKey(nd.id);
            const QString axisLabel = QStringLiteral("%1:%2").arg(prefix, nd.id);
            if (!oldMap.contains(k)) {
                report.datumsChanged.append(AiDatumDelta{
                    axisLabel,
                    QStringLiteral("added"),
                    0.0,
                    nd.coordMm,
                    QJsonObject(),
                    nd.meta
                });
                changedIdSet.insert(k);
                changedEntityIds.insert(k);
                changedTokens.insert(QStringLiteral("datums"));
                changedTokens.insert(QStringLiteral("datums.%1").arg(prefix));
                changedTokens.insert(QStringLiteral("datum:%1:%2").arg(prefix, k));
            } else {
                const AiDatumAxis &od = oldMap[k];
                if (!sameDatum(od, nd)) {
                    report.datumsChanged.append(AiDatumDelta{
                        axisLabel,
                        QStringLiteral("modified"),
                        od.coordMm,
                        nd.coordMm,
                        od.meta,
                        nd.meta
                    });
                    changedIdSet.insert(k);
                    changedEntityIds.insert(k);
                    changedTokens.insert(QStringLiteral("datums"));
                    changedTokens.insert(QStringLiteral("datums.%1").arg(prefix));
                    changedTokens.insert(QStringLiteral("datum:%1:%2").arg(prefix, k));
                }
            }
        }
        for (const AiDatumAxis &od : oldList) {
            const QString k = normKey(od.id);
            if (!newMap.contains(k)) {
                report.datumsChanged.append(AiDatumDelta{
                    QStringLiteral("%1:%2").arg(prefix, od.id),
                    QStringLiteral("removed"),
                    od.coordMm,
                    0.0,
                    od.meta,
                    QJsonObject()
                });
                changedIdSet.insert(k);
                changedEntityIds.insert(k);
                changedTokens.insert(QStringLiteral("datums"));
                changedTokens.insert(QStringLiteral("datums.%1").arg(prefix));
                changedTokens.insert(QStringLiteral("datum:%1:%2").arg(prefix, k));
            }
        }
    };

    diffDatumFamily(QStringLiteral("x"), oldTwin.datums.x, newTwin.datums.x, changedDatumX);
    diffDatumFamily(QStringLiteral("y"), oldTwin.datums.y, newTwin.datums.y, changedDatumY);
    diffDatumFamily(QStringLiteral("z"), oldTwin.datums.z, newTwin.datums.z, changedDatumZ);

    // 3. Universal nodes
    {
        QHash<QString, AiTwinNode> oldNMap, newNMap;
        for (const AiTwinNode &n : oldTwin.nodes) oldNMap.insert(normKey(n.id), n);
        for (const AiTwinNode &n : newTwin.nodes) newNMap.insert(normKey(n.id), n);

        QSet<QString> changedNodeKeys;
        for (const AiTwinNode &nn : newTwin.nodes) {
            const QString k = normKey(nn.id);
            const QString label = QStringLiteral("%1:%2")
                                      .arg(nn.kind.isEmpty() ? QStringLiteral("node") : nn.kind, nn.id);
            if (!oldNMap.contains(k)) {
                appendUniqueStr(report.nodesAdded, label);
                changedNodeKeys.insert(k);
                changedEntityIds.insert(k);
                changedTokens.insert(QStringLiteral("nodes"));
                changedTokens.insert(QStringLiteral("node:%1").arg(k));
            } else {
                const AiTwinNode &on = oldNMap[k];
                const bool touchedDatum = datumRefAffected(nn.datumRef, changedDatumX, changedDatumY, changedDatumZ);
                if (!sameNode(on, nn) || touchedDatum) {
                    appendUniqueStr(report.nodesModified, label);
                    changedNodeKeys.insert(k);
                    changedEntityIds.insert(k);
                    changedTokens.insert(QStringLiteral("nodes"));
                    changedTokens.insert(QStringLiteral("node:%1").arg(k));
                }
            }
        }
        for (const AiTwinNode &on : oldTwin.nodes) {
            const QString k = normKey(on.id);
            if (!newNMap.contains(k)) {
                const QString label = QStringLiteral("%1:%2")
                                          .arg(on.kind.isEmpty() ? QStringLiteral("node") : on.kind, on.id);
                appendUniqueStr(report.nodesRemoved, label);
                changedNodeKeys.insert(k);
                changedEntityIds.insert(k);
                changedTokens.insert(QStringLiteral("nodes"));
                changedTokens.insert(QStringLiteral("node:%1").arg(k));
            }
        }

        // Propagate parent/host dependency across universal node tree
        bool propagated = true;
        while (propagated) {
            propagated = false;
            for (const AiTwinNode &nn : newTwin.nodes) {
                const QString k = normKey(nn.id);
                if (changedNodeKeys.contains(k) || !oldNMap.contains(k)) {
                    continue;
                }
                const bool parentChanged = !nn.parentId.trimmed().isEmpty() &&
                                           changedNodeKeys.contains(normKey(nn.parentId));
                const bool hostChanged = !nn.hostId.trimmed().isEmpty() &&
                                         changedNodeKeys.contains(normKey(nn.hostId));
                if (parentChanged || hostChanged) {
                    const QString label = QStringLiteral("%1:%2")
                                              .arg(nn.kind.isEmpty() ? QStringLiteral("node") : nn.kind, nn.id);
                    appendUniqueStr(report.nodesModified, label);
                    changedNodeKeys.insert(k);
                    changedEntityIds.insert(k);
                    changedTokens.insert(QStringLiteral("nodes"));
                    changedTokens.insert(QStringLiteral("node:%1").arg(k));
                    propagated = true;
                }
            }
        }
    }

    // 4. Delegate domain-specific diff and derived calculations to registered domain pack
    const auto pack = AiTwinDomainRegistry::instance().findPack(report.domain);
    if (pack) {
        QStringList domAdded;
        QStringList domModified;
        QStringList domRemoved;
        pack->collectDomainDiff(oldTwin,
                                newTwin,
                                changedDatumX,
                                changedDatumY,
                                changedDatumZ,
                                changedParamKeys,
                                domAdded,
                                domModified,
                                domRemoved,
                                changedTokens);
        for (const QString &s : domAdded) {
            appendUniqueStr(report.nodesAdded, s);
            changedEntityIds.insert(normKey(s));
            changedEntityIds.insert(extractTrailingIdAfterColon(s));
        }
        for (const QString &s : domModified) {
            appendUniqueStr(report.nodesModified, s);
            changedEntityIds.insert(normKey(s));
            changedEntityIds.insert(extractTrailingIdAfterColon(s));
        }
        for (const QString &s : domRemoved) {
            appendUniqueStr(report.nodesRemoved, s);
            changedEntityIds.insert(normKey(s));
            changedEntityIds.insert(extractTrailingIdAfterColon(s));
        }
        report.derivedDeltas = pack->computeDerivedDeltas(oldTwin, newTwin);
    }

    if (oldTwin.domainData != newTwin.domainData) {
        changedTokens.insert(QStringLiteral("domain_data"));
        if (!pack) {
            appendUniqueStr(report.nodesModified, QStringLiteral("domain_data"));
        }
    }

    // 5. Universal constraints (evaluated after domain diff so endpoint modifications are known)
    {
        QHash<QString, AiTwinConstraint> oldCMap, newCMap;
        for (const AiTwinConstraint &c : oldTwin.constraints) oldCMap.insert(normKey(c.id), c);
        for (const AiTwinConstraint &c : newTwin.constraints) newCMap.insert(normKey(c.id), c);

        for (const AiTwinConstraint &nc : newTwin.constraints) {
            const QString k = normKey(nc.id);
            if (!oldCMap.contains(k)) {
                appendUniqueStr(report.constraintsChanged, nc.id);
                changedTokens.insert(QStringLiteral("constraints"));
                changedTokens.insert(QStringLiteral("constraint:%1").arg(k));
            } else {
                const AiTwinConstraint &oc = oldCMap[k];
                const bool endpointsTouched = changedEntityIds.contains(normKey(nc.sourceId)) ||
                                              changedEntityIds.contains(normKey(nc.targetId));
                if (!sameConstraint(oc, nc) || endpointsTouched) {
                    appendUniqueStr(report.constraintsChanged, nc.id);
                    changedTokens.insert(QStringLiteral("constraints"));
                    changedTokens.insert(QStringLiteral("constraint:%1").arg(k));
                }
            }
        }
        for (const AiTwinConstraint &oc : oldTwin.constraints) {
            const QString k = normKey(oc.id);
            if (!newCMap.contains(k)) {
                appendUniqueStr(report.constraintsChanged, oc.id);
                changedTokens.insert(QStringLiteral("constraints"));
                changedTokens.insert(QStringLiteral("constraint:%1").arg(k));
            }
        }
    }

    report.hasChanges = (report.oldIrSha256 != report.newIrSha256) ||
                        (oldTwin.domain != newTwin.domain) ||
                        (oldTwin.schemaVersion != newTwin.schemaVersion) ||
                        !report.parametersChanged.isEmpty() ||
                        !report.datumsChanged.isEmpty() ||
                        !report.nodesAdded.isEmpty() ||
                        !report.nodesRemoved.isEmpty() ||
                        !report.nodesModified.isEmpty() ||
                        !report.constraintsChanged.isEmpty() ||
                        !report.derivedDeltas.isEmpty();

    if (report.hasChanges) {
        changedTokens.insert(QStringLiteral("twin"));
        const QList<AiTwinArtifact> &artList = !newTwin.artifacts.isEmpty() ? newTwin.artifacts : oldTwin.artifacts;
        const QList<int> topoOrder = topologicalOrderIndices(artList);
        QSet<QString> staleIds;

        for (int idx : topoOrder) {
            const AiTwinArtifact &a = artList[idx];
            QStringList triggeredBy;
            if (a.dependsOn.isEmpty()) {
                triggeredBy.append(QStringLiteral("twin"));
            } else {
                for (const QString &dep : a.dependsOn) {
                    const QString dk = normKey(dep);
                    if (staleIds.contains(dk)) {
                        appendUniqueStr(triggeredBy, QStringLiteral("artifact:%1").arg(dep));
                    } else if (changedTokens.contains(dk)) {
                        appendUniqueStr(triggeredBy, dep);
                    }
                }
            }
            if (!triggeredBy.isEmpty()) {
                staleIds.insert(normKey(a.logicalId));
                appendUniqueStr(report.staleArtifacts, a.path);
                report.staleArtifactDetails.append(AiStaleArtifactEntry{
                    a.logicalId,
                    a.path,
                    a.kind,
                    QStringLiteral("Затронута цепочка зависимостей (%1).").arg(triggeredBy.join(QStringLiteral(", "))),
                    triggeredBy
                });
            }
        }
    }

    return report;
}

QString AiProjectTwinSync::computeFileSha256(const QString &filePath, QString *errOut)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось прочитать '%1': %2").arg(filePath, f.errorString());
        return QString();
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) {
        if (errOut) *errOut = QStringLiteral("Не удалось вычислить SHA-256 для '%1'.").arg(filePath);
        return QString();
    }
    return QString::fromLatin1(hash.result().toHex());
}

QString AiProjectTwinSync::inferProjectRootDir(const QString &twinFilePath,
                                               const AiProjectTwin &twin,
                                               const QString &explicitRootDir)
{
    if (!explicitRootDir.trimmed().isEmpty()) {
        return QDir::cleanPath(QFileInfo(explicitRootDir.trimmed()).absoluteFilePath());
    }
    const QString cleanTwin = twinFilePath.trimmed();
    if (cleanTwin.isEmpty()) {
        return QString();
    }
    const QFileInfo fi(cleanTwin);
    QDir parentDir = fi.absoluteDir();
    if (parentDir.dirName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) == 0) {
        QDir up = parentDir;
        if (up.cdUp()) {
            return QDir::cleanPath(up.absolutePath());
        }
    }
    QDir up = parentDir;
    if (!twin.artifacts.isEmpty() && up.cdUp()) {
        int hitsParent = 0;
        int hitsUp = 0;
        for (const AiTwinArtifact &a : twin.artifacts) {
            if (QFileInfo::exists(parentDir.filePath(a.path))) ++hitsParent;
            if (QFileInfo::exists(up.filePath(a.path))) ++hitsUp;
        }
        if (hitsParent == 0 && hitsUp > 0) {
            return QDir::cleanPath(up.absolutePath());
        }
    }
    return QDir::cleanPath(parentDir.absolutePath());
}

QString AiProjectTwinSync::findProjectTwinInFolder(const QString &folderPath, bool allowExampleFallback)
{
    const QString cleanFolder = folderPath.trimmed();
    if (cleanFolder.isEmpty()) return QString();
    const QDir dir(cleanFolder);
    if (!dir.exists()) return QString();

    const QStringList candidates = {
        QStringLiteral("project_twin.json"),
        QStringLiteral("00_Brief/project_twin.json")
    };
    for (const QString &rel : candidates) {
        const QString p = dir.filePath(rel);
        if (QFileInfo::exists(p) && QFileInfo(p).isFile()) {
            return QDir::cleanPath(QFileInfo(p).absoluteFilePath());
        }
    }
    if (allowExampleFallback) {
        const QString ex = dir.filePath(QStringLiteral("00_Brief/project_twin.example.json"));
        if (QFileInfo::exists(ex) && QFileInfo(ex).isFile()) {
            return QDir::cleanPath(QFileInfo(ex).absoluteFilePath());
        }
    }
    return QString();
}

AiProjectSyncReport AiProjectTwinSync::checkProjectSync(const AiProjectTwin &twin,
                                                        const QString &projectRootDir,
                                                        const AiSheetOverrides *overrides)
{
    AiProjectSyncReport report;
    report.ok = true;
    report.domain = twin.domain;
    report.projectRootDir = projectRootDir;
    report.currentIrSha256 = twin.computeModelSha256();
    report.totalArtifacts = static_cast<int>(twin.artifacts.size());

    const QList<int> topoOrder = topologicalOrderIndices(twin.artifacts);
    QHash<QString, QString> stateByLowerId;

    for (int idx : topoOrder) {
        const AiTwinArtifact &a = twin.artifacts[idx];
        AiArtifactSyncStatus st;
        st.logicalId = a.logicalId;
        st.path = a.path;
        st.kind = a.kind;
        st.recordedFileSha256 = a.fileSha256;
        st.recordedSourceIrSha256 = a.sourceIrSha256;
        st.currentIrSha256 = report.currentIrSha256;

        const QString resolvedPath = (QFileInfo(a.path).isAbsolute() || projectRootDir.isEmpty())
            ? a.path
            : QDir(projectRootDir).filePath(a.path);
        const QFileInfo fi(resolvedPath);
        st.existsOnDisk = fi.exists() && fi.isFile();
        if (st.existsOnDisk) {
            st.fileSizeBytes = fi.size();
            st.actualFileSha256 = computeFileSha256(resolvedPath);
        }

        for (const QString &dep : a.dependsOn) {
            const QString dk = normKey(dep);
            if (stateByLowerId.contains(dk) && stateByLowerId.value(dk) != QLatin1String("up_to_date")) {
                appendUniqueStr(st.staleDependencies, dep);
            }
        }

        if (!st.existsOnDisk) {
            st.state = QStringLiteral("missing");
            st.reason = QStringLiteral("Файл артефакта отсутствует на диске.");
            ++report.missingCount;
            report.missingArtifacts.append(a.path);
        } else if (a.sourceIrSha256.isEmpty() || a.sourceIrSha256 != report.currentIrSha256) {
            st.state = QStringLiteral("stale_ir");
            st.reason = a.sourceIrSha256.isEmpty()
                ? QStringLiteral("Артефакт не привязан к source_ir_sha256 текущей модели.")
                : QStringLiteral("Модель project_twin.json изменилась после сборки артефакта.");
            ++report.staleCount;
            report.staleArtifacts.append(a.path);
        } else if (a.fileSha256.isEmpty()) {
            st.state = QStringLiteral("stale_ir");
            st.reason = QStringLiteral("В реестре отсутствует зафиксированный file_sha256.");
            ++report.staleCount;
            report.staleArtifacts.append(a.path);
        } else if (st.actualFileSha256 != a.fileSha256) {
            st.state = QStringLiteral("modified_externally");
            st.reason = QStringLiteral("Файл изменён на диске (SHA-256 не совпадает с реестром).");
            ++report.staleCount;
            report.staleArtifacts.append(a.path);
        } else if (!st.staleDependencies.isEmpty()) {
            st.state = QStringLiteral("stale_dependency");
            st.reason = QStringLiteral("Устарел один из входных артефактов: %1.")
                            .arg(st.staleDependencies.join(QStringLiteral(", ")));
            ++report.staleCount;
            report.staleArtifacts.append(a.path);
        } else {
            st.state = QStringLiteral("up_to_date");
            st.reason = QStringLiteral("Актуален (IR SHA-256 и file SHA-256 совпадают).");
            ++report.upToDateCount;
        }

        stateByLowerId.insert(normKey(a.logicalId), st.state);
        report.artifacts.append(st);
    }

    if (overrides) {
        report.sheetOverridesCount = static_cast<int>(overrides->overrides.size());
        report.orphanedOverrides = overrides->findOrphanedSemanticIds(twin);
    }

    report.inSync = (report.staleCount == 0 && report.missingCount == 0);
    return report;
}

AiProjectSyncReport AiProjectTwinSync::checkProjectSyncFromFile(const QString &twinFilePath,
                                                                const QString &explicitRootDir,
                                                                const QString &explicitOverridesPath)
{
    AiProjectTwin twin;
    QString err;
    if (!AiProjectTwin::loadFromFile(twinFilePath, twin, &err)) {
        AiProjectSyncReport fail;
        fail.ok = false;
        fail.error = err;
        fail.twinPath = twinFilePath;
        return fail;
    }

    const QString rootDir = inferProjectRootDir(twinFilePath, twin, explicitRootDir);
    AiSheetOverrides ov;
    bool hasOverrides = false;

    if (!explicitOverridesPath.trimmed().isEmpty()) {
        if (!AiSheetOverrides::loadFromFile(explicitOverridesPath, ov, &err)) {
            AiProjectSyncReport fail;
            fail.ok = false;
            fail.domain = twin.domain;
            fail.error = err;
            fail.twinPath = twinFilePath;
            fail.projectRootDir = rootDir;
            return fail;
        }
        hasOverrides = true;
    } else {
        const QDir twinDir = QFileInfo(twinFilePath).absoluteDir();
        const QStringList candidates = {
            twinDir.filePath(QStringLiteral("sheet_overrides.json")),
            QDir(rootDir).filePath(QStringLiteral("00_Brief/sheet_overrides.json")),
            QDir(rootDir).filePath(QStringLiteral("sheet_overrides.json"))
        };
        for (const QString &cand : candidates) {
            if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
                if (!AiSheetOverrides::loadFromFile(cand, ov, &err)) {
                    AiProjectSyncReport fail;
                    fail.ok = false;
                    fail.domain = twin.domain;
                    fail.error = err;
                    fail.twinPath = twinFilePath;
                    fail.projectRootDir = rootDir;
                    return fail;
                }
                hasOverrides = true;
                break;
            }
        }
    }

    AiProjectSyncReport report = checkProjectSync(twin, rootDir, hasOverrides ? &ov : nullptr);
    report.twinPath = QDir::cleanPath(QFileInfo(twinFilePath).absoluteFilePath());
    return report;
}

bool AiProjectTwinSync::stampArtifactSynced(AiProjectTwin &twin,
                                            const QString &logicalId,
                                            const QString &projectRootDir,
                                            QString *errOut)
{
    AiTwinArtifact *art = twin.findArtifactMutable(logicalId);
    if (!art) {
        if (errOut) *errOut = QStringLiteral("Артефакт '%1' не найден в реестре.").arg(logicalId);
        return false;
    }
    const QString resolvedPath = (QFileInfo(art->path).isAbsolute() || projectRootDir.isEmpty())
        ? art->path
        : QDir(projectRootDir).filePath(art->path);
    const QString fileHash = computeFileSha256(resolvedPath, errOut);
    if (fileHash.isEmpty()) {
        return false;
    }
    art->sourceIrSha256 = twin.computeModelSha256();
    art->fileSha256 = fileHash;
    art->status = QStringLiteral("up_to_date");
    return true;
}

bool AiProjectTwinSync::isIrManagedLayer(const QString &layerName)
{
    return layerName.trimmed().startsWith(QLatin1String("IR_"), Qt::CaseInsensitive);
}

AiCascadePlan AiProjectTwinSync::buildCascadePlan(const AiProjectTwin &twin,
                                                  const AiProjectSyncReport &syncReport,
                                                  const AiSheetOverrides *overrides)
{
    AiCascadePlan plan;
    plan.ok = syncReport.ok;
    plan.requiresUserApproval = true;
    plan.domain = twin.domain;
    plan.irSha256 = twin.computeModelSha256();
    plan.projectRootDir = syncReport.projectRootDir;

    int seq = 0;
    for (const AiArtifactSyncStatus &st : syncReport.artifacts) {
        if (st.state == QLatin1String("up_to_date")) {
            continue;
        }
        ++seq;
        AiCascadeStep step;
        step.order = seq;
        step.logicalId = st.logicalId;
        step.path = st.path;
        step.kind = st.kind;
        step.action = cascadeActionForKind(st.kind);
        step.preservesUserLayers = (normKey(st.kind) == QLatin1String("dwg"));
        step.appliesSheetOverrides = (normKey(st.kind) == QLatin1String("dwg") &&
                                      overrides != nullptr &&
                                      !overrides->overrides.isEmpty());
        step.reason = st.reason;
        plan.steps.append(step);
    }

    if (plan.steps.isEmpty()) {
        plan.summary = QStringLiteral("Все артефакты актуальны, каскадное обновление не требуется.");
    } else {
        plan.summary = QStringLiteral("Подготовлен план каскадного обновления (%1 шаг.) через AiDraftTransaction с сохранением пользовательских слоёв.")
                           .arg(static_cast<int>(plan.steps.size()));
    }
    return plan;
}

AiProjectDigest AiProjectTwinSync::generateProjectDigest(const AiProjectTwin &twin,
                                                         const AiProjectSyncReport *syncReport,
                                                         int maxTokens)
{
    AiProjectDigest out;
    out.domain = twin.domain;
    out.irSha256 = twin.computeModelSha256();

    const auto pack = AiTwinDomainRegistry::instance().findPack(twin.domain);

    auto buildHeaderAndDatums = [&]() -> QString {
        QStringList lines;
        const QString title = (!twin.project.code.isEmpty() && !twin.project.name.isEmpty())
            ? QStringLiteral("%1 — %2").arg(twin.project.code, twin.project.name)
            : (!twin.project.name.isEmpty() ? twin.project.name : twin.project.code);
        lines << QStringLiteral("## Project Twin: %1").arg(title.isEmpty() ? QStringLiteral("untitled") : title);
        lines << QStringLiteral("- Домен: %1 | Стадия: %2 | Профиль: %3 | Ед.: %4 | IR SHA-256: `%5`")
                     .arg(twin.domain.isEmpty() ? QStringLiteral("generic") : twin.domain,
                          twin.project.stage.isEmpty() ? QStringLiteral("-") : twin.project.stage,
                          twin.project.standardsProfile.isEmpty() ? QStringLiteral("-") : twin.project.standardsProfile,
                          twin.project.units.isEmpty() ? QStringLiteral("mm") : twin.project.units,
                          out.irSha256.left(12));

        QString statsLine = QStringLiteral("- Базовая структура: параметров=%1 | Datums X/Y/Z=%2/%3/%4 | узлов=%5 | ограничений=%6")
                                .arg(static_cast<int>(twin.parameters.size()))
                                .arg(static_cast<int>(twin.datums.x.size()))
                                .arg(static_cast<int>(twin.datums.y.size()))
                                .arg(static_cast<int>(twin.datums.z.size()))
                                .arg(static_cast<int>(twin.nodes.size()))
                                .arg(static_cast<int>(twin.constraints.size()));
        if (!twin.project.metrics.isEmpty()) {
            QStringList metricParts;
            const QStringList keys = twin.project.metrics.keys();
            for (const QString &mk : keys) {
                metricParts << QStringLiteral("%1=%2").arg(mk, formatJsonValueCompact(twin.project.metrics.value(mk)));
            }
            statsLine += QStringLiteral(" | Метрики: %1").arg(metricParts.join(QStringLiteral(", ")));
        }
        lines << statsLine;

        if (!twin.datums.x.isEmpty()) {
            QStringList xParts;
            for (const AiDatumAxis &ax : twin.datums.x) {
                xParts << QStringLiteral("%1=%2").arg(ax.id, formatCoord(ax.coordMm));
            }
            lines << QStringLiteral("- Datums X (мм): %1").arg(xParts.join(QStringLiteral(", ")));
        }
        if (!twin.datums.y.isEmpty()) {
            QStringList yParts;
            for (const AiDatumAxis &ax : twin.datums.y) {
                yParts << QStringLiteral("%1=%2").arg(ax.id, formatCoord(ax.coordMm));
            }
            lines << QStringLiteral("- Datums Y (мм): %1").arg(yParts.join(QStringLiteral(", ")));
        }
        if (!twin.datums.z.isEmpty()) {
            QStringList zParts;
            for (const AiDatumAxis &ax : twin.datums.z) {
                if (!ax.name.isEmpty() && ax.name != ax.id) {
                    zParts << QStringLiteral("%1(%2=%3)").arg(ax.id, ax.name, formatCoord(ax.coordMm));
                } else {
                    zParts << QStringLiteral("%1=%2").arg(ax.id, formatCoord(ax.coordMm));
                }
            }
            lines << QStringLiteral("- Datums Z (мм): %1").arg(zParts.join(QStringLiteral("; ")));
        }
        return lines.join(QLatin1Char('\n'));
    };

    auto buildSyncSection = [&]() -> QString {
        QStringList lines;
        if (syncReport) {
            lines << QStringLiteral("- Синхронизация: %1 (%2/%3 актуальны, устарело=%4, отсутствует=%5)")
                         .arg(syncReport->inSync ? QStringLiteral("IN_SYNC") : QStringLiteral("OUT_OF_SYNC"))
                         .arg(syncReport->upToDateCount)
                         .arg(syncReport->totalArtifacts)
                         .arg(syncReport->staleCount)
                         .arg(syncReport->missingCount);
            if (!syncReport->staleArtifacts.isEmpty()) {
                lines << QStringLiteral("  - Устарели: %1").arg(syncReport->staleArtifacts.join(QStringLiteral(", ")));
            }
            if (!syncReport->missingArtifacts.isEmpty()) {
                lines << QStringLiteral("  - Отсутствуют: %1").arg(syncReport->missingArtifacts.join(QStringLiteral(", ")));
            }
        } else if (!twin.artifacts.isEmpty()) {
            QStringList artParts;
            for (const AiTwinArtifact &a : twin.artifacts) {
                artParts << QStringLiteral("%1[%2]").arg(a.path, a.status);
            }
            lines << QStringLiteral("- Артефакты (%1): %2")
                         .arg(static_cast<int>(twin.artifacts.size()))
                         .arg(artParts.join(QStringLiteral(", ")));
        }
        return lines.join(QLatin1Char('\n'));
    };

    auto buildFullOrMid = [&](bool includeNodesAndConstraints, bool includeDomainBlock) -> QString {
        QStringList blocks;
        blocks << buildHeaderAndDatums();

        if (!twin.parameters.isEmpty()) {
            QStringList pParts;
            for (auto it = twin.parameters.cbegin(); it != twin.parameters.cend(); ++it) {
                const QString name = it.value().name.isEmpty() ? it.key() : it.value().name;
                const QString unitSuffix = it.value().unit.isEmpty() ? QString() : (QStringLiteral(" ") + it.value().unit);
                pParts << QStringLiteral("%1=%2%3").arg(name, formatJsonValueCompact(it.value().value), unitSuffix);
            }
            blocks << QStringLiteral("- Параметры: %1").arg(pParts.join(QStringLiteral(", ")));
        }

        if (includeNodesAndConstraints) {
            if (!twin.nodes.isEmpty()) {
                QStringList nParts;
                if (twin.nodes.size() <= 16) {
                    for (const AiTwinNode &n : twin.nodes) {
                        QString item = n.id;
                        if (!n.kind.isEmpty()) item += QStringLiteral("[%1]").arg(n.kind);
                        if (!n.datumRef.isEmpty()) item += QStringLiteral("@%1").arg(n.datumRef);
                        nParts << item;
                    }
                    blocks << QStringLiteral("- Узлы: %1").arg(nParts.join(QStringLiteral("; ")));
                } else {
                    QHash<QString, int> byKind;
                    for (const AiTwinNode &n : twin.nodes) {
                        const QString k = n.kind.isEmpty() ? QStringLiteral("node") : n.kind;
                        byKind[k] = byKind.value(k, 0) + 1;
                    }
                    QStringList keys = byKind.keys();
                    std::sort(keys.begin(), keys.end());
                    for (const QString &k : keys) {
                        nParts << QStringLiteral("%1=%2").arg(k).arg(byKind.value(k));
                    }
                    blocks << QStringLiteral("- Узлы по типам: %1").arg(nParts.join(QStringLiteral(", ")));
                }
            }
            if (!twin.constraints.isEmpty()) {
                QStringList cParts;
                for (const AiTwinConstraint &c : twin.constraints) {
                    cParts << QStringLiteral("%1(%2: %3->%4)").arg(c.id, c.kind, c.sourceId, c.targetId);
                }
                blocks << QStringLiteral("- Ограничения: %1").arg(cParts.join(QStringLiteral("; ")));
            }
        }

        if (includeDomainBlock) {
            if (pack) {
                const QString domainMd = pack->formatDomainDigest(twin).trimmed();
                if (!domainMd.isEmpty()) {
                    blocks << domainMd;
                }
            } else if (!twin.domainData.isEmpty()) {
                QStringList dParts;
                const QStringList keys = twin.domainData.keys();
                for (const QString &dk : keys) {
                    dParts << QStringLiteral("%1=%2").arg(dk, formatJsonValueCompact(twin.domainData.value(dk)));
                }
                blocks << QStringLiteral("- Доменные данные: %1").arg(dParts.join(QStringLiteral(", ")));
            }
        }

        const QString syncSec = buildSyncSection();
        if (!syncSec.isEmpty()) {
            blocks << syncSec;
        }
        return blocks.join(QLatin1Char('\n'));
    };

    const QString fullMd = buildFullOrMid(true, true);
    if (AiContextBudgetManager::estimateTextTokens(fullMd) <= maxTokens) {
        out.markdown = fullMd;
        out.estimatedTokens = AiContextBudgetManager::estimateTextTokens(out.markdown);
        out.truncated = false;
        return out;
    }

    const QString midMd = buildFullOrMid(false, true);
    if (AiContextBudgetManager::estimateTextTokens(midMd) <= maxTokens) {
        out.markdown = midMd;
        out.estimatedTokens = AiContextBudgetManager::estimateTextTokens(out.markdown);
        out.truncated = true;
        return out;
    }

    const QString compactMd = buildFullOrMid(false, false);
    if (AiContextBudgetManager::estimateTextTokens(compactMd) <= maxTokens) {
        out.markdown = compactMd;
        out.estimatedTokens = AiContextBudgetManager::estimateTextTokens(out.markdown);
        out.truncated = true;
        return out;
    }

    bool trimmed = false;
    out.markdown = fitMarkdownToTokenBudget(buildHeaderAndDatums(), maxTokens, trimmed);
    out.estimatedTokens = AiContextBudgetManager::estimateTextTokens(out.markdown);
    out.truncated = true;
    return out;
}
