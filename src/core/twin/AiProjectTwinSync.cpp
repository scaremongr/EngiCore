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

double round3(double v)
{
    return std::round(v * 1000.0) / 1000.0;
}

void appendUniqueStr(QStringList &list, const QString &value)
{
    if (!value.isEmpty() && !list.contains(value)) {
        list.append(value);
    }
}

QList<int> topologicalOrderIndices(const QList<AiTwinArtifact> &artifacts)
{
    const int n = static_cast<int>(artifacts.size());
    QList<int> order;
    order.reserve(n);
    if (n == 0) return order;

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
            if (!idxByLowerId.contains(dk)) continue;
            const int u = idxByLowerId.value(dk);
            if (u == i || seenDeps.contains(u)) continue;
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
        if (visited[u]) continue;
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
    if (k == QLatin1String("xlsx")) return QStringLiteral("recalculate_xlsx_boq");
    if (k == QLatin1String("docx")) return QStringLiteral("update_docx_tables");
    if (k == QLatin1String("pdf")) return QStringLiteral("republish_pdf_album");
    return QStringLiteral("regenerate_artifact");
}

bool anchorUsesChangedAxis(const AiAxisAnchor &anchor,
                           const QSet<QString> &changedAxisX,
                           const QSet<QString> &changedAxisY)
{
    return changedAxisX.contains(normKey(anchor.axisX)) ||
           changedAxisY.contains(normKey(anchor.axisY));
}

bool stringListUsesAnyKey(const QStringList &items, const QSet<QString> &keys)
{
    for (const QString &s : items) {
        if (keys.contains(normKey(s))) return true;
    }
    return false;
}

QString formatAxisCoord(double coordMm)
{
    if (std::abs(coordMm - std::round(coordMm)) < 1e-6) {
        return QString::number(static_cast<qint64>(std::llround(coordMm)));
    }
    return QString::number(coordMm, 'f', 1);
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

} // namespace

QJsonObject AiAxisDelta::toJson() const
{
    return QJsonObject{
        {QStringLiteral("axis"), axis},
        {QStringLiteral("from_mm"), fromMm},
        {QStringLiteral("to_mm"), toMm}
    };
}

QJsonObject AiLevelDelta::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("change_kind"), changeKind},
        {QStringLiteral("from_elevation_mm"), fromElevationMm},
        {QStringLiteral("to_elevation_mm"), toElevationMm},
        {QStringLiteral("from_clear_height_mm"), fromClearHeightMm},
        {QStringLiteral("to_clear_height_mm"), toClearHeightMm}
    };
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
    QJsonArray axArr;
    for (const AiAxisDelta &d : axesChanged) axArr.append(d.toJson());
    QJsonArray lvlArr;
    for (const AiLevelDelta &d : levelsChanged) lvlArr.append(d.toJson());
    QJsonArray drvArr;
    for (const AiDerivedDelta &d : derivedDeltas) drvArr.append(d.toJson());
    QJsonArray stDetArr;
    for (const AiStaleArtifactEntry &s : staleArtifactDetails) stDetArr.append(s.toJson());

    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("has_changes"), hasChanges},
        {QStringLiteral("old_ir_sha256"), oldIrSha256},
        {QStringLiteral("new_ir_sha256"), newIrSha256},
        {QStringLiteral("axes_changed"), axArr},
        {QStringLiteral("levels_changed"), lvlArr},
        {QStringLiteral("elements_added"), QJsonArray::fromStringList(elementsAdded)},
        {QStringLiteral("elements_removed"), QJsonArray::fromStringList(elementsRemoved)},
        {QStringLiteral("elements_modified"), QJsonArray::fromStringList(elementsModified)},
        {QStringLiteral("derived_deltas"), drvArr},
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
        {QStringLiteral("ir_sha256"), irSha256},
        {QStringLiteral("project_root_dir"), projectRootDir},
        {QStringLiteral("step_count"), steps.size()},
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
        if (errOut) *errOut = QStringLiteral("Переопределение sheet_overrides должно содержать 'semantic_id' и 'layout'.");
        return false;
    }
    item.offsetDxMm = obj.value(QStringLiteral("offset_dx_mm")).toDouble(0.0);
    item.offsetDyMm = obj.value(QStringLiteral("offset_dy_mm")).toDouble(0.0);
    if (!std::isfinite(item.offsetDxMm) || !std::isfinite(item.offsetDyMm)) {
        if (errOut) *errOut = QStringLiteral("Смещения offset_dx_mm/offset_dy_mm должны быть конечными числами.");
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
        if (!AiSheetAnnotationOverride::fromJson(arr.at(i).toObject(), item, errOut)) return false;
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

QStringList AiSheetOverrides::findOrphanedSemanticIds(const AiBuildingIr &ir) const
{
    QStringList orphaned;
    int stairCount = 0;
    for (const AiBuildingShaft &s : ir.shafts) {
        if (s.kind == QLatin1String("stair")) ++stairCount;
    }

    for (const AiSheetAnnotationOverride &item : overrides) {
        const QString sid = item.semanticId.trimmed();
        const QString low = sid.toLower();
        bool knownPrefix = false;
        bool validRef = true;

        if (low.startsWith(QLatin1String("dim:axis:"))) {
            knownPrefix = true;
            const QString pair = sid.mid(9).trimmed();
            const QStringList parts = pair.split(QLatin1Char('-'), Qt::SkipEmptyParts);
            if (parts.size() != 2) {
                validRef = false;
            } else {
                const QString a = parts[0].trimmed();
                const QString b = parts[1].trimmed();
                const bool bothX = (ir.grid.findAxisX(a) != nullptr && ir.grid.findAxisX(b) != nullptr);
                const bool bothY = (ir.grid.findAxisY(a) != nullptr && ir.grid.findAxisY(b) != nullptr);
                validRef = bothX || bothY;
            }
        } else if (low.startsWith(QLatin1String("axis:x:"))) {
            knownPrefix = true;
            validRef = (ir.grid.findAxisX(sid.mid(7)) != nullptr);
        } else if (low.startsWith(QLatin1String("axis:y:"))) {
            knownPrefix = true;
            validRef = (ir.grid.findAxisY(sid.mid(7)) != nullptr);
        } else if (low.startsWith(QLatin1String("tag:room:")) || low.startsWith(QLatin1String("room:"))) {
            knownPrefix = true;
            const QString target = low.startsWith(QLatin1String("tag:room:")) ? sid.mid(9).trimmed() : sid.mid(5).trimmed();
            validRef = false;
            for (const AiBuildingRoom &r : ir.rooms) {
                if (r.id.compare(target, Qt::CaseInsensitive) == 0 ||
                    r.number.compare(target, Qt::CaseInsensitive) == 0) {
                    validRef = true;
                    break;
                }
            }
        } else if (low.startsWith(QLatin1String("callout:stair:"))) {
            knownPrefix = true;
            const QString target = sid.mid(14).trimmed();
            validRef = false;
            if (ir.findShaft(target) != nullptr) {
                validRef = true;
            } else {
                bool numOk = false;
                const int idx = target.toInt(&numOk);
                if (numOk && idx >= 1 && idx <= stairCount) {
                    validRef = true;
                }
            }
        } else if (low.startsWith(QLatin1String("shaft:"))) {
            knownPrefix = true;
            validRef = (ir.findShaft(sid.mid(6)) != nullptr);
        } else if (low.startsWith(QLatin1String("wall:"))) {
            knownPrefix = true;
            validRef = (ir.findWall(sid.mid(5)) != nullptr);
        } else if (low.startsWith(QLatin1String("opening:"))) {
            knownPrefix = true;
            const QString target = sid.mid(8).trimmed();
            validRef = false;
            for (const AiBuildingOpening &o : ir.openings) {
                if (o.id.compare(target, Qt::CaseInsensitive) == 0 ||
                    o.mark.compare(target, Qt::CaseInsensitive) == 0) {
                    validRef = true;
                    break;
                }
            }
        } else if (low.startsWith(QLatin1String("panel:"))) {
            knownPrefix = true;
            validRef = (ir.findPanel(sid.mid(6)) != nullptr);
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
        {QStringLiteral("ir_sha256"), irSha256},
        {QStringLiteral("estimated_tokens"), estimatedTokens},
        {QStringLiteral("truncated"), truncated},
        {QStringLiteral("markdown"), markdown}
    };
}

AiTwinDiffReport AiProjectTwinSync::diffProjectTwin(const AiBuildingIr &oldIr, const AiBuildingIr &newIr)
{
    AiTwinDiffReport report;
    report.ok = true;
    report.oldIrSha256 = oldIr.computeModelSha256();
    report.newIrSha256 = newIr.computeModelSha256();

    QSet<QString> changedTokens;
    QSet<QString> changedAxisXKeys;
    QSet<QString> changedAxisYKeys;
    QSet<QString> changedLevelKeys;
    QSet<QString> changedWallTypeKeys;
    QSet<QString> changedWallKeys;

    if (oldIr.project.toJson() != newIr.project.toJson()) {
        appendUniqueStr(report.elementsModified, QStringLiteral("project"));
        changedTokens.insert(QStringLiteral("project"));
    }

    auto diffAxes = [&](const QList<AiGridAxis> &oldAxes, const QList<AiGridAxis> &newAxes,
                        const QString &dirPrefix, QSet<QString> &changedOut) {
        QHash<QString, AiGridAxis> oldMap;
        for (const AiGridAxis &a : oldAxes) oldMap.insert(normKey(a.id), a);
        QHash<QString, AiGridAxis> newMap;
        for (const AiGridAxis &a : newAxes) newMap.insert(normKey(a.id), a);

        for (const AiGridAxis &a : newAxes) {
            const QString k = normKey(a.id);
            if (!oldMap.contains(k)) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("axis:%1%2").arg(dirPrefix, a.id));
                changedOut.insert(k);
                changedTokens.insert(QStringLiteral("grid"));
                changedTokens.insert(QStringLiteral("%1%2").arg(dirPrefix, k));
                changedTokens.insert(QStringLiteral("axis:%1%2").arg(dirPrefix, k));
            } else {
                const AiGridAxis &oa = oldMap[k];
                if (std::abs(oa.coordMm - a.coordMm) > kDiffEps) {
                    report.axesChanged.append(AiAxisDelta{dirPrefix + a.id, oa.coordMm, a.coordMm});
                    changedOut.insert(k);
                    changedTokens.insert(QStringLiteral("grid"));
                    changedTokens.insert(QStringLiteral("%1%2").arg(dirPrefix, k));
                    changedTokens.insert(QStringLiteral("axis:%1%2").arg(dirPrefix, k));
                }
            }
        }
        for (const AiGridAxis &oa : oldAxes) {
            const QString k = normKey(oa.id);
            if (!newMap.contains(k)) {
                appendUniqueStr(report.elementsRemoved, QStringLiteral("axis:%1%2").arg(dirPrefix, oa.id));
                changedOut.insert(k);
                changedTokens.insert(QStringLiteral("grid"));
                changedTokens.insert(QStringLiteral("%1%2").arg(dirPrefix, k));
                changedTokens.insert(QStringLiteral("axis:%1%2").arg(dirPrefix, k));
            }
        }
    };
    diffAxes(oldIr.grid.x, newIr.grid.x, QStringLiteral("x:"), changedAxisXKeys);
    diffAxes(oldIr.grid.y, newIr.grid.y, QStringLiteral("y:"), changedAxisYKeys);

    {
        QHash<QString, AiBuildingLevel> oldLvlMap, newLvlMap;
        for (const AiBuildingLevel &l : oldIr.levels) oldLvlMap.insert(normKey(l.id), l);
        for (const AiBuildingLevel &l : newIr.levels) newLvlMap.insert(normKey(l.id), l);

        for (const AiBuildingLevel &nl : newIr.levels) {
            const QString k = normKey(nl.id);
            if (!oldLvlMap.contains(k)) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("level:%1").arg(nl.id));
                report.levelsChanged.append(AiLevelDelta{nl.id, 0.0, nl.elevationMm, 0.0, nl.clearHeightMm, QStringLiteral("added")});
                changedLevelKeys.insert(k);
                changedTokens.insert(QStringLiteral("levels"));
                changedTokens.insert(QStringLiteral("level:%1").arg(k));
            } else {
                const AiBuildingLevel &ol = oldLvlMap[k];
                if (ol.toJson() != nl.toJson()) {
                    report.levelsChanged.append(AiLevelDelta{
                        nl.id, ol.elevationMm, nl.elevationMm, ol.clearHeightMm, nl.clearHeightMm, QStringLiteral("modified")
                    });
                    changedLevelKeys.insert(k);
                    changedTokens.insert(QStringLiteral("levels"));
                    changedTokens.insert(QStringLiteral("level:%1").arg(k));
                }
            }
        }
        for (const AiBuildingLevel &ol : oldIr.levels) {
            const QString k = normKey(ol.id);
            if (!newLvlMap.contains(k)) {
                appendUniqueStr(report.elementsRemoved, QStringLiteral("level:%1").arg(ol.id));
                report.levelsChanged.append(AiLevelDelta{ol.id, ol.elevationMm, 0.0, ol.clearHeightMm, 0.0, QStringLiteral("removed")});
                changedLevelKeys.insert(k);
                changedTokens.insert(QStringLiteral("levels"));
                changedTokens.insert(QStringLiteral("level:%1").arg(k));
            }
        }
    }

    {
        QHash<QString, AiWallType> oldWtMap, newWtMap;
        for (const AiWallType &wt : oldIr.wallTypes) oldWtMap.insert(normKey(wt.id), wt);
        for (const AiWallType &wt : newIr.wallTypes) newWtMap.insert(normKey(wt.id), wt);
        for (const AiWallType &wt : newIr.wallTypes) {
            const QString k = normKey(wt.id);
            if (!oldWtMap.contains(k) || oldWtMap[k].toJson() != wt.toJson()) {
                changedWallTypeKeys.insert(k);
                changedTokens.insert(QStringLiteral("wall_types"));
            }
        }
        for (const AiWallType &wt : oldIr.wallTypes) {
            const QString k = normKey(wt.id);
            if (!newWtMap.contains(k)) {
                changedWallTypeKeys.insert(k);
                changedTokens.insert(QStringLiteral("wall_types"));
            }
        }
    }

    {
        QHash<QString, AiBuildingWall> oldWMap, newWMap;
        for (const AiBuildingWall &w : oldIr.walls) oldWMap.insert(normKey(w.id), w);
        for (const AiBuildingWall &w : newIr.walls) newWMap.insert(normKey(w.id), w);

        for (const AiBuildingWall &nw : newIr.walls) {
            const QString k = normKey(nw.id);
            if (!oldWMap.contains(k)) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("wall:%1").arg(nw.id));
                changedWallKeys.insert(k);
                changedTokens.insert(QStringLiteral("walls"));
                changedTokens.insert(QStringLiteral("wall:%1").arg(k));
            } else {
                const AiBuildingWall &ow = oldWMap[k];
                const bool touchedByAxis =
                    anchorUsesChangedAxis(nw.from, changedAxisXKeys, changedAxisYKeys) ||
                    anchorUsesChangedAxis(nw.to, changedAxisXKeys, changedAxisYKeys);
                const bool touchedByRef =
                    changedLevelKeys.contains(normKey(nw.level)) ||
                    changedWallTypeKeys.contains(normKey(nw.type));
                if (ow.toJson() != nw.toJson() || touchedByAxis || touchedByRef) {
                    appendUniqueStr(report.elementsModified, QStringLiteral("wall:%1").arg(nw.id));
                    changedWallKeys.insert(k);
                    changedTokens.insert(QStringLiteral("walls"));
                    changedTokens.insert(QStringLiteral("wall:%1").arg(k));

                    AiResolvedWall oldRW, newRW;
                    if (oldIr.resolveWall(ow, oldRW) && newIr.resolveWall(nw, newRW) &&
                        std::abs(oldRW.lengthMm - newRW.lengthMm) > 1e-2) {
                        report.derivedDeltas.append(AiDerivedDelta{
                            QStringLiteral("wall_length"),
                            QStringLiteral("wall:%1").arg(nw.id),
                            round3(oldRW.lengthMm),
                            round3(newRW.lengthMm),
                            QStringLiteral("mm")
                        });
                    }
                }
            }
        }
        for (const AiBuildingWall &ow : oldIr.walls) {
            const QString k = normKey(ow.id);
            if (!newWMap.contains(k)) {
                appendUniqueStr(report.elementsRemoved, QStringLiteral("wall:%1").arg(ow.id));
                changedWallKeys.insert(k);
                changedTokens.insert(QStringLiteral("walls"));
                changedTokens.insert(QStringLiteral("wall:%1").arg(k));
            }
        }
    }

    {
        QHash<QString, AiBuildingOpening> oldOMap, newOMap;
        for (const AiBuildingOpening &o : oldIr.openings) oldOMap.insert(normKey(o.id), o);
        for (const AiBuildingOpening &o : newIr.openings) newOMap.insert(normKey(o.id), o);

        for (const AiBuildingOpening &no : newIr.openings) {
            const QString k = normKey(no.id);
            if (!oldOMap.contains(k)) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("opening:%1").arg(no.id));
                changedTokens.insert(QStringLiteral("openings"));
                changedTokens.insert(QStringLiteral("opening:%1").arg(k));
            } else {
                const AiBuildingOpening &oo = oldOMap[k];
                if (oo.toJson() != no.toJson() || changedWallKeys.contains(normKey(no.hostWallId))) {
                    appendUniqueStr(report.elementsModified, QStringLiteral("opening:%1").arg(no.id));
                    changedTokens.insert(QStringLiteral("openings"));
                    changedTokens.insert(QStringLiteral("opening:%1").arg(k));
                }
            }
        }
        for (const AiBuildingOpening &oo : oldIr.openings) {
            const QString k = normKey(oo.id);
            if (!newOMap.contains(k)) {
                appendUniqueStr(report.elementsRemoved, QStringLiteral("opening:%1").arg(oo.id));
                changedTokens.insert(QStringLiteral("openings"));
                changedTokens.insert(QStringLiteral("opening:%1").arg(k));
            }
        }
    }

    {
        QHash<QString, AiBuildingShaft> oldSMap, newSMap;
        for (const AiBuildingShaft &s : oldIr.shafts) oldSMap.insert(normKey(s.id), s);
        for (const AiBuildingShaft &s : newIr.shafts) newSMap.insert(normKey(s.id), s);

        for (const AiBuildingShaft &ns : newIr.shafts) {
            const QString k = normKey(ns.id);
            if (!oldSMap.contains(k)) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("shaft:%1").arg(ns.id));
                changedTokens.insert(QStringLiteral("shafts"));
                changedTokens.insert(QStringLiteral("shaft:%1").arg(k));
            } else {
                const AiBuildingShaft &os = oldSMap[k];
                const bool touched =
                    anchorUsesChangedAxis(ns.anchor, changedAxisXKeys, changedAxisYKeys) ||
                    stringListUsesAnyKey(ns.levels, changedLevelKeys);
                if (os.toJson() != ns.toJson() || touched) {
                    appendUniqueStr(report.elementsModified, QStringLiteral("shaft:%1").arg(ns.id));
                    changedTokens.insert(QStringLiteral("shafts"));
                    changedTokens.insert(QStringLiteral("shaft:%1").arg(k));
                }
            }
        }
        for (const AiBuildingShaft &os : oldIr.shafts) {
            const QString k = normKey(os.id);
            if (!newSMap.contains(k)) {
                appendUniqueStr(report.elementsRemoved, QStringLiteral("shaft:%1").arg(os.id));
                changedTokens.insert(QStringLiteral("shafts"));
                changedTokens.insert(QStringLiteral("shaft:%1").arg(k));
            }
        }
    }

    {
        QHash<QString, AiBuildingRoom> oldRMap, newRMap;
        for (const AiBuildingRoom &r : oldIr.rooms) oldRMap.insert(normKey(r.id), r);
        for (const AiBuildingRoom &r : newIr.rooms) newRMap.insert(normKey(r.id), r);

        for (const AiBuildingRoom &nr : newIr.rooms) {
            const QString k = normKey(nr.id);
            if (!oldRMap.contains(k)) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("room:%1").arg(nr.id));
                changedTokens.insert(QStringLiteral("rooms"));
                changedTokens.insert(QStringLiteral("room:%1").arg(k));
            } else {
                const AiBuildingRoom &oroom = oldRMap[k];
                const bool axisTouched = nr.boundsAxes.valid &&
                    (anchorUsesChangedAxis(nr.boundsAxes.minAnchor, changedAxisXKeys, changedAxisYKeys) ||
                     anchorUsesChangedAxis(nr.boundsAxes.maxAnchor, changedAxisXKeys, changedAxisYKeys));
                const bool refTouched = changedLevelKeys.contains(normKey(nr.level)) ||
                    stringListUsesAnyKey(nr.wallIds, changedWallKeys);
                bool areaDeltaEmitted = false;
                if (std::abs(oroom.areaM2 - nr.areaM2) > kDiffEps) {
                    report.derivedDeltas.append(AiDerivedDelta{
                        QStringLiteral("room_area"),
                        QStringLiteral("room:%1").arg(nr.id),
                        round3(oroom.areaM2),
                        round3(nr.areaM2),
                        QStringLiteral("m2")
                    });
                    areaDeltaEmitted = true;
                } else if (nr.boundsAxes.valid) {
                    AiRectMm oldRect, newRect;
                    if (oldIr.resolveRoomBounds(oroom, oldRect) && newIr.resolveRoomBounds(nr, newRect) &&
                        std::abs(oldRect.areaM2() - newRect.areaM2()) > kDiffEps) {
                        report.derivedDeltas.append(AiDerivedDelta{
                            QStringLiteral("room_area"),
                            QStringLiteral("room:%1").arg(nr.id),
                            round3(oldRect.areaM2()),
                            round3(newRect.areaM2()),
                            QStringLiteral("m2")
                        });
                        areaDeltaEmitted = true;
                    }
                }
                if (oroom.toJson() != nr.toJson() || axisTouched || refTouched || areaDeltaEmitted) {
                    appendUniqueStr(report.elementsModified, QStringLiteral("room:%1").arg(nr.id));
                    changedTokens.insert(QStringLiteral("rooms"));
                    changedTokens.insert(QStringLiteral("room:%1").arg(k));
                }
            }
        }
        for (const AiBuildingRoom &oroom : oldIr.rooms) {
            const QString k = normKey(oroom.id);
            if (!newRMap.contains(k)) {
                appendUniqueStr(report.elementsRemoved, QStringLiteral("room:%1").arg(oroom.id));
                changedTokens.insert(QStringLiteral("rooms"));
                changedTokens.insert(QStringLiteral("room:%1").arg(k));
            }
        }
    }

    const double oldTotalArea = oldIr.totalDeclaredRoomAreaM2();
    const double newTotalArea = newIr.totalDeclaredRoomAreaM2();
    if (std::abs(oldTotalArea - newTotalArea) > kDiffEps) {
        report.derivedDeltas.append(AiDerivedDelta{
            QStringLiteral("total_area"),
            QStringLiteral("project:total_area"),
            round3(oldTotalArea),
            round3(newTotalArea),
            QStringLiteral("m2")
        });
    }

    if (oldIr.roof.toJson() != newIr.roof.toJson() || oldIr.roof.present != newIr.roof.present) {
        appendUniqueStr(report.elementsModified, QStringLiteral("roof"));
        changedTokens.insert(QStringLiteral("roof"));
    }

    {
        QHash<QString, AiElectricalPanel> oldPMap, newPMap;
        for (const AiElectricalPanel &p : oldIr.mep.electricalPanels) oldPMap.insert(normKey(p.id), p);
        for (const AiElectricalPanel &p : newIr.mep.electricalPanels) newPMap.insert(normKey(p.id), p);

        for (const AiElectricalPanel &np : newIr.mep.electricalPanels) {
            const QString k = normKey(np.id);
            if (!oldPMap.contains(k)) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("panel:%1").arg(np.id));
                changedTokens.insert(QStringLiteral("mep"));
                changedTokens.insert(QStringLiteral("panel:%1").arg(k));
            } else {
                const AiElectricalPanel &op = oldPMap[k];
                const bool touched = changedLevelKeys.contains(normKey(np.level)) ||
                    changedWallKeys.contains(normKey(np.hostWallId));
                const double oldKw = op.totalInstalledPowerKw();
                const double newKw = np.totalInstalledPowerKw();
                if (std::abs(oldKw - newKw) > kDiffEps) {
                    report.derivedDeltas.append(AiDerivedDelta{
                        QStringLiteral("panel_power"),
                        QStringLiteral("panel:%1").arg(np.id),
                        round3(oldKw),
                        round3(newKw),
                        QStringLiteral("kW")
                    });
                }
                if (op.toJson() != np.toJson() || touched) {
                    appendUniqueStr(report.elementsModified, QStringLiteral("panel:%1").arg(np.id));
                    changedTokens.insert(QStringLiteral("mep"));
                    changedTokens.insert(QStringLiteral("panel:%1").arg(k));
                }
            }
        }
        for (const AiElectricalPanel &op : oldIr.mep.electricalPanels) {
            const QString k = normKey(op.id);
            if (!newPMap.contains(k)) {
                appendUniqueStr(report.elementsRemoved, QStringLiteral("panel:%1").arg(op.id));
                changedTokens.insert(QStringLiteral("mep"));
                changedTokens.insert(QStringLiteral("panel:%1").arg(k));
            }
        }
    }

    const double oldTotalKw = oldIr.totalElectricalPowerKw();
    const double newTotalKw = newIr.totalElectricalPowerKw();
    if (std::abs(oldTotalKw - newTotalKw) > kDiffEps) {
        report.derivedDeltas.append(AiDerivedDelta{
            QStringLiteral("total_electrical_power"),
            QStringLiteral("mep:total_electrical_power"),
            round3(oldTotalKw),
            round3(newTotalKw),
            QStringLiteral("kW")
        });
    }

    if (oldIr.mep.heating.toJson() != newIr.mep.heating.toJson() ||
        oldIr.mep.heating.present != newIr.mep.heating.present) {
        appendUniqueStr(report.elementsModified, QStringLiteral("mep:heating"));
        changedTokens.insert(QStringLiteral("mep"));
        if (std::abs(oldIr.mep.heating.designHeatLossKw - newIr.mep.heating.designHeatLossKw) > kDiffEps) {
            report.derivedDeltas.append(AiDerivedDelta{
                QStringLiteral("heating_load"),
                QStringLiteral("mep:heating"),
                round3(oldIr.mep.heating.designHeatLossKw),
                round3(newIr.mep.heating.designHeatLossKw),
                QStringLiteral("kW")
            });
        }
    }

    // Universal 2-layer diff: parameters, nodes, constraints + domain derived deltas
    {
        const QStringList oldParamKeys = oldIr.parameters.keys();
        const QStringList newParamKeys = newIr.parameters.keys();
        for (const QString &k : newParamKeys) {
            if (!oldIr.parameters.contains(k)) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("param:%1").arg(k));
                changedTokens.insert(QStringLiteral("parameters"));
                changedTokens.insert(QStringLiteral("param:%1").arg(normKey(k)));
            } else if (oldIr.parameters.value(k) != newIr.parameters.value(k)) {
                appendUniqueStr(report.elementsModified, QStringLiteral("param:%1").arg(k));
                changedTokens.insert(QStringLiteral("parameters"));
                changedTokens.insert(QStringLiteral("param:%1").arg(normKey(k)));
            }
        }
        for (const QString &k : oldParamKeys) {
            if (!newIr.parameters.contains(k)) {
                appendUniqueStr(report.elementsRemoved, QStringLiteral("param:%1").arg(k));
                changedTokens.insert(QStringLiteral("parameters"));
                changedTokens.insert(QStringLiteral("param:%1").arg(normKey(k)));
            }
        }

        auto indexArrayById = [](const QJsonArray &arr) -> QHash<QString, QJsonObject> {
            QHash<QString, QJsonObject> map;
            for (const QJsonValue &v : arr) {
                const QJsonObject obj = v.toObject();
                const QString id = obj.value(QStringLiteral("id")).toString().trimmed();
                if (!id.isEmpty()) {
                    map.insert(normKey(id), obj);
                }
            }
            return map;
        };

        const QHash<QString, QJsonObject> oldNodes = indexArrayById(oldIr.nodes);
        const QHash<QString, QJsonObject> newNodes = indexArrayById(newIr.nodes);
        for (auto it = newNodes.constBegin(); it != newNodes.constEnd(); ++it) {
            const QString id = it.value().value(QStringLiteral("id")).toString().trimmed();
            if (!oldNodes.contains(it.key())) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("node:%1").arg(id));
                changedTokens.insert(QStringLiteral("nodes"));
                changedTokens.insert(QStringLiteral("node:%1").arg(it.key()));
            } else if (oldNodes.value(it.key()) != it.value()) {
                appendUniqueStr(report.elementsModified, QStringLiteral("node:%1").arg(id));
                changedTokens.insert(QStringLiteral("nodes"));
                changedTokens.insert(QStringLiteral("node:%1").arg(it.key()));
            }
        }
        for (auto it = oldNodes.constBegin(); it != oldNodes.constEnd(); ++it) {
            if (!newNodes.contains(it.key())) {
                const QString id = it.value().value(QStringLiteral("id")).toString().trimmed();
                appendUniqueStr(report.elementsRemoved, QStringLiteral("node:%1").arg(id));
                changedTokens.insert(QStringLiteral("nodes"));
                changedTokens.insert(QStringLiteral("node:%1").arg(it.key()));
            }
        }

        const QHash<QString, QJsonObject> oldCons = indexArrayById(oldIr.constraints);
        const QHash<QString, QJsonObject> newCons = indexArrayById(newIr.constraints);
        for (auto it = newCons.constBegin(); it != newCons.constEnd(); ++it) {
            const QString id = it.value().value(QStringLiteral("id")).toString().trimmed();
            if (!oldCons.contains(it.key())) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("constraint:%1").arg(id));
                changedTokens.insert(QStringLiteral("constraints"));
                changedTokens.insert(QStringLiteral("constraint:%1").arg(it.key()));
            } else if (oldCons.value(it.key()) != it.value()) {
                appendUniqueStr(report.elementsModified, QStringLiteral("constraint:%1").arg(id));
                changedTokens.insert(QStringLiteral("constraints"));
                changedTokens.insert(QStringLiteral("constraint:%1").arg(it.key()));
            }
        }
        for (auto it = oldCons.constBegin(); it != oldCons.constEnd(); ++it) {
            if (!newCons.contains(it.key())) {
                const QString id = it.value().value(QStringLiteral("id")).toString().trimmed();
                appendUniqueStr(report.elementsRemoved, QStringLiteral("constraint:%1").arg(id));
                changedTokens.insert(QStringLiteral("constraints"));
                changedTokens.insert(QStringLiteral("constraint:%1").arg(it.key()));
            }
        }

        if (const IAiTwinDomainPack *pack = AiTwinDomainRegistry::instance().findPack(newIr.effectiveDomain())) {
            pack->collectDerivedDeltas(oldIr, newIr, report.derivedDeltas);
        }
    }

    report.hasChanges = (report.oldIrSha256 != report.newIrSha256) ||
                        !report.axesChanged.isEmpty() ||
                        !report.levelsChanged.isEmpty() ||
                        !report.elementsAdded.isEmpty() ||
                        !report.elementsRemoved.isEmpty() ||
                        !report.elementsModified.isEmpty();

    if (report.hasChanges) {
        changedTokens.insert(QStringLiteral("twin"));
        const QList<AiTwinArtifact> &artList = !newIr.artifacts.isEmpty() ? newIr.artifacts : oldIr.artifacts;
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
                                               const AiBuildingIr &ir,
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
    if (!ir.artifacts.isEmpty() && up.cdUp()) {
        int hitsParent = 0;
        int hitsUp = 0;
        for (const AiTwinArtifact &a : ir.artifacts) {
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

AiProjectSyncReport AiProjectTwinSync::checkProjectSync(const AiBuildingIr &ir,
                                                        const QString &projectRootDir,
                                                        const AiSheetOverrides *overrides)
{
    AiProjectSyncReport report;
    report.ok = true;
    report.projectRootDir = projectRootDir;
    report.currentIrSha256 = ir.computeModelSha256();
    report.totalArtifacts = static_cast<int>(ir.artifacts.size());

    const QList<int> topoOrder = topologicalOrderIndices(ir.artifacts);
    QHash<QString, QString> stateByLowerId;

    for (int idx : topoOrder) {
        const AiTwinArtifact &a = ir.artifacts[idx];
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
        report.orphanedOverrides = overrides->findOrphanedSemanticIds(ir);
    }

    report.inSync = (report.staleCount == 0 && report.missingCount == 0);
    return report;
}

AiProjectSyncReport AiProjectTwinSync::checkProjectSyncFromFile(const QString &twinFilePath,
                                                                const QString &explicitRootDir,
                                                                const QString &explicitOverridesPath)
{
    AiBuildingIr ir;
    QString err;
    if (!AiBuildingIr::loadFromFile(twinFilePath, ir, &err)) {
        AiProjectSyncReport fail;
        fail.ok = false;
        fail.error = err;
        fail.twinPath = twinFilePath;
        return fail;
    }

    const QString rootDir = inferProjectRootDir(twinFilePath, ir, explicitRootDir);
    AiSheetOverrides ov;
    bool hasOverrides = false;

    if (!explicitOverridesPath.trimmed().isEmpty()) {
        if (!AiSheetOverrides::loadFromFile(explicitOverridesPath, ov, &err)) {
            AiProjectSyncReport fail;
            fail.ok = false;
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

    AiProjectSyncReport report = checkProjectSync(ir, rootDir, hasOverrides ? &ov : nullptr);
    report.twinPath = QDir::cleanPath(QFileInfo(twinFilePath).absoluteFilePath());
    return report;
}

bool AiProjectTwinSync::stampArtifactSynced(AiBuildingIr &ir,
                                            const QString &logicalId,
                                            const QString &projectRootDir,
                                            QString *errOut)
{
    AiTwinArtifact *art = ir.findArtifactMutable(logicalId);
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
    art->sourceIrSha256 = ir.computeModelSha256();
    art->fileSha256 = fileHash;
    art->status = QStringLiteral("up_to_date");
    return true;
}

bool AiProjectTwinSync::isIrManagedLayer(const QString &layerName)
{
    return layerName.trimmed().startsWith(QLatin1String("IR_"), Qt::CaseInsensitive);
}

AiCascadePlan AiProjectTwinSync::buildCascadePlan(const AiBuildingIr &ir,
                                                  const AiProjectSyncReport &syncReport,
                                                  const AiSheetOverrides *overrides)
{
    AiCascadePlan plan;
    plan.ok = syncReport.ok;
    plan.requiresUserApproval = true;
    plan.irSha256 = ir.computeModelSha256();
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
        step.preservesUserLayers = (st.kind == QLatin1String("dwg"));
        step.appliesSheetOverrides = (st.kind == QLatin1String("dwg") && overrides != nullptr && !overrides->overrides.isEmpty());
        step.reason = st.reason;
        plan.steps.append(step);
    }

    if (plan.steps.isEmpty()) {
        plan.summary = QStringLiteral("Все артефакты актуальны, каскадное обновление не требуется.");
    } else {
        plan.summary = QStringLiteral("Подготовлен план каскадного обновления (%1 шаг.) через AiDraftTransaction с сохранением пользовательских слоёв.")
                           .arg(plan.steps.size());
    }
    return plan;
}

AiProjectDigest AiProjectTwinSync::generateProjectDigest(const AiBuildingIr &ir,
                                                         const AiProjectSyncReport *syncReport,
                                                         int maxTokens)
{
    AiProjectDigest out;
    out.irSha256 = ir.computeModelSha256();

    auto buildHeaderAndGrid = [&]() -> QString {
        QStringList lines;
        lines << QStringLiteral("## Project Twin: %1 — %2").arg(ir.project.code, ir.project.name);
        lines << QStringLiteral("- Домен: %1 | Стадия: %2 | Профиль: %3 | IR SHA-256: `%4`")
                     .arg(ir.effectiveDomain(), ir.project.stage, ir.project.standardsProfile, out.irSha256.left(12));
        if (!ir.isAecDomain()) {
            lines << QStringLiteral("- Универсальное ядро: параметров=%1, datums(X/Y/Z)=%2/%3/%4, узлов=%5, ограничений=%6, артефактов=%7")
                         .arg(ir.parameters.size())
                         .arg(ir.grid.x.size())
                         .arg(ir.grid.y.size())
                         .arg(ir.levels.size())
                         .arg(ir.nodes.size())
                         .arg(ir.constraints.size())
                         .arg(ir.artifacts.size());
            return lines.join(QLatin1Char('\n'));
        }
        const double declArea = ir.totalDeclaredRoomAreaM2();
        lines << QStringLiteral("- Площадь: %1 м² (помещений: %2) | Сетка X/Y: %3×%4 | Уровней: %5")
                     .arg(declArea, 0, 'f', 1)
                     .arg(ir.rooms.size())
                     .arg(ir.grid.x.size())
                     .arg(ir.grid.y.size())
                     .arg(ir.levels.size());

        QStringList xParts, yParts;
        for (const AiGridAxis &ax : ir.grid.x) xParts << QStringLiteral("%1=%2").arg(ax.id, formatAxisCoord(ax.coordMm));
        for (const AiGridAxis &ax : ir.grid.y) yParts << QStringLiteral("%1=%2").arg(ax.id, formatAxisCoord(ax.coordMm));
        lines << QStringLiteral("- Оси X (мм): %1").arg(xParts.join(QStringLiteral(", ")));
        lines << QStringLiteral("- Оси Y (мм): %1").arg(yParts.join(QStringLiteral(", ")));

        QStringList lvlParts;
        for (const AiBuildingLevel &l : ir.levels) {
            lvlParts << QStringLiteral("%1(%2: z=%3, h=%4)").arg(l.id, l.name)
                            .arg(formatAxisCoord(l.elevationMm))
                            .arg(formatAxisCoord(l.clearHeightMm));
        }
        lines << QStringLiteral("- Уровни: %1").arg(lvlParts.join(QStringLiteral("; ")));
        return lines.join(QLatin1Char('\n'));
    };

    auto buildDetails = [&](bool includeRoomsList, bool includeMepGroups) -> QString {
        QStringList lines;
        lines << buildHeaderAndGrid();
        if (!ir.isAecDomain()) {
            if (!ir.parameters.isEmpty()) {
                QStringList pParts;
                for (auto it = ir.parameters.constBegin(); it != ir.parameters.constEnd(); ++it) {
                    const QString valStr = it.value().isObject()
                        ? QString::number(it.value().toObject().value(QStringLiteral("value")).toDouble())
                        : it.value().toVariant().toString();
                    pParts << QStringLiteral("%1=%2").arg(it.key(), valStr);
                }
                lines << QStringLiteral("- Параметры: %1").arg(pParts.join(QStringLiteral(", ")));
            }
            if (!ir.nodes.isEmpty()) {
                QStringList nParts;
                for (const QJsonValue &nv : ir.nodes) {
                    const QJsonObject no = nv.toObject();
                    nParts << QStringLiteral("%1(%2)").arg(no.value(QStringLiteral("id")).toString(),
                                                          no.value(QStringLiteral("kind")).toString());
                }
                lines << QStringLiteral("- Узлы: %1").arg(nParts.join(QStringLiteral("; ")));
            }
            if (!ir.constraints.isEmpty()) {
                lines << QStringLiteral("- Ограничений: %1").arg(ir.constraints.size());
            }
            if (syncReport) {
                lines << QStringLiteral("- Синхронизация: %1 (%2/%3 актуальны, устарело=%4, отсутствует=%5)")
                             .arg(syncReport->inSync ? QStringLiteral("IN_SYNC") : QStringLiteral("OUT_OF_SYNC"))
                             .arg(syncReport->upToDateCount)
                             .arg(syncReport->totalArtifacts)
                             .arg(syncReport->staleCount)
                             .arg(syncReport->missingCount);
            }
            return lines.join(QLatin1Char('\n'));
        }
        lines << QStringLiteral("- Конструкции: типов стен=%1, стен=%2, проёмов=%3, шахт=%4")
                     .arg(ir.wallTypes.size()).arg(ir.walls.size()).arg(ir.openings.size()).arg(ir.shafts.size());

        if (!ir.shafts.isEmpty()) {
            QStringList shParts;
            for (const AiBuildingShaft &s : ir.shafts) {
                AiRectMm r;
                if (ir.resolveShaftBounds(s, r)) {
                    shParts << QStringLiteral("%1(%2 [%3]: %4..%5 x %6..%7)")
                                   .arg(s.id, s.kind, s.levels.join(QLatin1Char(',')))
                                   .arg(formatAxisCoord(r.minX), formatAxisCoord(r.maxX),
                                        formatAxisCoord(r.minY), formatAxisCoord(r.maxY));
                }
            }
            if (!shParts.isEmpty()) {
                lines << QStringLiteral("- Шахты: %1").arg(shParts.join(QStringLiteral("; ")));
            }
        }

        if (includeRoomsList && !ir.rooms.isEmpty()) {
            QStringList rParts;
            for (const AiBuildingRoom &r : ir.rooms) {
                rParts << QStringLiteral("%1(%2, %3): %4 м²")
                              .arg(r.number.isEmpty() ? r.id : r.number, r.name, r.level)
                              .arg(r.areaM2, 0, 'f', 1);
            }
            lines << QStringLiteral("- Помещения: %1").arg(rParts.join(QStringLiteral("; ")));
        }

        if (ir.roof.present) {
            lines << QStringLiteral("- Кровля: %1, база %2, конёк %3 мм, уклон %4°")
                         .arg(ir.roof.type, ir.roof.baseLevel)
                         .arg(formatAxisCoord(ir.roof.ridgeElevationMm))
                         .arg(ir.roof.slopeDeg, 0, 'f', 1);
        }

        if (ir.mep.present) {
            lines << QStringLiteral("- Инженерия: щитов=%1, ЭОМ Pу=%2 кВт, теплопотери=%3 кВт, котёл=%4 кВт")
                         .arg(ir.mep.electricalPanels.size())
                         .arg(ir.totalElectricalPowerKw(), 0, 'f', 1)
                         .arg(ir.mep.heating.designHeatLossKw, 0, 'f', 1)
                         .arg(ir.mep.heating.boilerKw, 0, 'f', 1);
            if (includeMepGroups) {
                for (const AiElectricalPanel &p : ir.mep.electricalPanels) {
                    QStringList gParts;
                    for (const AiElectricalGroup &g : p.groups) {
                        gParts << QStringLiteral("%1=%2кВт(%3)").arg(g.id).arg(g.powerKw, 0, 'f', 1).arg(g.breaker);
                    }
                    lines << QStringLiteral("  - %1 (%2): %3").arg(p.id, p.name, gParts.join(QStringLiteral(", ")));
                }
            }
        }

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
        } else if (!ir.artifacts.isEmpty()) {
            QStringList artParts;
            for (const AiTwinArtifact &a : ir.artifacts) {
                artParts << QStringLiteral("%1[%2]").arg(a.path, a.status);
            }
            lines << QStringLiteral("- Артефакты (%1): %2").arg(ir.artifacts.size()).arg(artParts.join(QStringLiteral(", ")));
        }

        return lines.join(QLatin1Char('\n'));
    };

    const QString fullMd = buildDetails(true, true);
    if (AiContextBudgetManager::estimateTextTokens(fullMd) <= maxTokens) {
        out.markdown = fullMd;
        out.estimatedTokens = AiContextBudgetManager::estimateTextTokens(out.markdown);
        out.truncated = false;
        return out;
    }

    const QString midMd = buildDetails(true, false);
    if (AiContextBudgetManager::estimateTextTokens(midMd) <= maxTokens) {
        out.markdown = midMd;
        out.estimatedTokens = AiContextBudgetManager::estimateTextTokens(out.markdown);
        out.truncated = true;
        return out;
    }

    const QString compactMd = buildDetails(false, false);
    if (AiContextBudgetManager::estimateTextTokens(compactMd) <= maxTokens) {
        out.markdown = compactMd;
        out.estimatedTokens = AiContextBudgetManager::estimateTextTokens(out.markdown);
        out.truncated = true;
        return out;
    }

    bool trimmed = false;
    out.markdown = fitMarkdownToTokenBudget(buildHeaderAndGrid(), maxTokens, trimmed);
    out.estimatedTokens = AiContextBudgetManager::estimateTextTokens(out.markdown);
    out.truncated = true;
    return out;
}
