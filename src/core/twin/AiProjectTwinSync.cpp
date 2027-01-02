#include "twin/AiProjectTwinSync.h"
#include "../AiFileBoundaryPolicy.h"
#include "twin/AiTwinDwgProjector.h"
#include "AiBimEngine.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"
#include "AiToolCancellation.h"
#include "AiWordProEngine.h"
#include "artifacts/AiDraftTransaction.h"
#include "documents/AiExcelWorkbookModel.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiRunContext.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>
#include <vector>

namespace {

constexpr double kDiffEps = 1e-4;

// Same value for an engineer: the order of keys and elements with ids does not matter, lengths are equal within 1e-4 mm.
bool sameJson(const QJsonValue &a, const QJsonValue &b, const QString &key = QString())
{
    if (a.isDouble() && b.isDouble()) {
        const double x = a.toDouble(), y = b.toDouble(), d = std::abs(x - y);
        return key.endsWith(QLatin1String("_mm")) ? d <= kDiffEps : d <= 1e-9 * std::max(std::abs(x), std::abs(y));
    }
    if (a.isArray() && b.isArray()) {
        const QJsonArray x = a.toArray(), y = b.toArray();
        if (x.size() != y.size()) return false;
        QHash<QString, QJsonValue> byId;
        for (const QJsonValue &v : y) {
            const QString id = v.toObject().value(QStringLiteral("id")).toString();
            if (!id.isEmpty()) byId.insert(id, v);
        }
        const bool keyed = byId.size() == y.size();
        for (int i = 0; i < x.size(); ++i) {
            const QJsonValue other = keyed ? byId.value(x.at(i).toObject().value(QStringLiteral("id")).toString(), QJsonValue(QJsonValue::Undefined)) : y.at(i);
            if (!sameJson(x.at(i), other, key)) return false;
        }
        return true;
    }
    if (a.isObject() && b.isObject()) {
        const QJsonObject x = a.toObject(), y = b.toObject();
        auto covers = [](const QJsonObject &from, const QJsonObject &to, bool compare) {
            for (auto it = from.constBegin(); it != from.constEnd(); ++it) {
                const bool zeroShift = (it.key() == QLatin1String("dx_mm") || it.key() == QLatin1String("dy_mm")) && it.value().toDouble(1.0) == 0.0;
                if (!to.contains(it.key()) ? !zeroShift : (compare && !sameJson(it.value(), to.value(it.key()), it.key()))) return false;
            }
            return true;
        };
        return covers(x, y, true) && covers(y, x, false);
    }
    return a == b;
}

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

bool isDwgArtifactKind(const QString &kind)
{
    const QString k = normKey(kind);
    return k == QLatin1String("dwg") || k.startsWith(QLatin1String("dwg_"));
}

QString cascadeActionForKind(const QString &kind)
{
    const QString k = normKey(kind);
    if (isDwgArtifactKind(k)) return QStringLiteral("regenerate_dwg_ir_layers");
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
    return AiFileBoundaryPolicy::writeFileAtomic(cleanPath, QJsonDocument(toJson()).toJson(QJsonDocument::Indented), errOut);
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

    // Lists whose elements need nothing but "added / modified / removed" by id, in the order of the model.
    auto diffById = [&report](const auto &oldList, const auto &newList, const QString &prefix, const std::function<void(const QString &)> &changed) {
        QHash<QString, QJsonObject> before, after;
        for (const auto &e : oldList) before.insert(normKey(e.id), e.toJson());
        for (const auto &e : newList) after.insert(normKey(e.id), e.toJson());
        for (const auto &e : newList) {
            const QString k = normKey(e.id);
            const bool added = !before.contains(k);
            if (!added && sameJson(before.value(k), after.value(k))) continue;
            appendUniqueStr(added ? report.elementsAdded : report.elementsModified, prefix + e.id);
            changed(k);
        }
        for (const auto &e : oldList) {
            const QString k = normKey(e.id);
            if (after.contains(k)) continue;
            appendUniqueStr(report.elementsRemoved, prefix + e.id);
            changed(k);
        }
    };
    auto diffKeys = [&](const QJsonObject &before, const QJsonObject &after, const QString &prefix) {
        for (const QString &k : after.keys()) {
            if (!before.contains(k)) appendUniqueStr(report.elementsAdded, prefix + k);
            else if (!sameJson(before.value(k), after.value(k), k)) appendUniqueStr(report.elementsModified, prefix + k);
            else continue;
            changedTokens.insert(prefix + normKey(k));
        }
        for (const QString &k : before.keys()) {
            if (after.contains(k)) continue;
            appendUniqueStr(report.elementsRemoved, prefix + k);
            changedTokens.insert(prefix + normKey(k));
        }
    };

    if (oldIr.effectiveDomain() != newIr.effectiveDomain()) {
        appendUniqueStr(report.elementsModified, QStringLiteral("domain"));
        changedTokens.insert(QStringLiteral("domain"));
    }
    diffKeys(oldIr.domainDataExtra, newIr.domainDataExtra, QStringLiteral("data:"));
    diffKeys(oldIr.datumsExtra, newIr.datumsExtra, QStringLiteral("data:"));
    diffKeys(oldIr.rootExtra, newIr.rootExtra, QStringLiteral("data:"));

    if (!sameJson(oldIr.project.toJson(), newIr.project.toJson())) {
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
                } else if (!sameJson(oa.toJson(), a.toJson())) {
                    appendUniqueStr(report.elementsModified, QStringLiteral("axis:%1%2").arg(dirPrefix, a.id));
                    changedTokens.insert(QStringLiteral("grid"));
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
                if (!sameJson(ol.toJson(), nl.toJson())) {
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
        diffById(oldIr.wallTypes, newIr.wallTypes, QStringLiteral("wall_type:"), [&](const QString &k) {
            changedWallTypeKeys.insert(k);
            changedTokens.insert(QStringLiteral("wall_types"));
            changedTokens.insert(QStringLiteral("wall_type:%1").arg(k));
        });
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
                if (!sameJson(ow.toJson(), nw.toJson()) || touchedByAxis || touchedByRef) {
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
                if (!sameJson(oo.toJson(), no.toJson()) || changedWallKeys.contains(normKey(no.hostWallId))) {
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
                if (!sameJson(os.toJson(), ns.toJson()) || touched) {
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
                if (!sameJson(oroom.toJson(), nr.toJson()) || axisTouched || refTouched || areaDeltaEmitted) {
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

    if (!sameJson(oldIr.roof.toJson(), newIr.roof.toJson()) || oldIr.roof.present != newIr.roof.present) {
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
                if (!sameJson(op.toJson(), np.toJson()) || touched) {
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

    if (!sameJson(oldIr.mep.heating.toJson(), newIr.mep.heating.toJson()) ||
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

    {
        auto mepChanged = [&](const QString &) { changedTokens.insert(QStringLiteral("mep")); };
        diffById(oldIr.mep.systems, newIr.mep.systems, QStringLiteral("mep_system:"), mepChanged);
        diffById(oldIr.mep.segments, newIr.mep.segments, QStringLiteral("mep_segment:"), mepChanged);
        diffById(oldIr.mep.terminals, newIr.mep.terminals, QStringLiteral("mep_terminal:"), mepChanged);
        QHash<QString, double> oldLength;
        for (const AiMepSegment &g : oldIr.mep.segments) oldLength.insert(normKey(g.id), g.lengthMm());
        for (const AiMepSegment &g : newIr.mep.segments) {
            const double before = oldLength.value(normKey(g.id), g.lengthMm());
            if (std::abs(before - g.lengthMm()) > 1e-2) {
                report.derivedDeltas.append(AiDerivedDelta{QStringLiteral("mep_segment_length"), QStringLiteral("mep_segment:%1").arg(g.id),
                                                           round3(before), round3(g.lengthMm()), QStringLiteral("mm")});
            }
        }
        if (!sameJson(oldIr.mep.extra, newIr.mep.extra)) {
            appendUniqueStr(report.elementsModified, QStringLiteral("mep"));
            changedTokens.insert(QStringLiteral("mep"));
        }
    }

    {
        diffById(oldIr.interfaceRequests, newIr.interfaceRequests, QStringLiteral("interface_request:"), [&](const QString &) {
            changedTokens.insert(QStringLiteral("interface_requests"));
        });
        diffById(oldIr.ports, newIr.ports, QStringLiteral("port:"), [&](const QString &) {
            changedTokens.insert(QStringLiteral("ports"));
        });
        diffById(oldIr.routes3d, newIr.routes3d, QStringLiteral("route_3d:"), [&](const QString &) {
            changedTokens.insert(QStringLiteral("routes_3d"));
        });
        diffById(oldIr.workPackages, newIr.workPackages, QStringLiteral("work_package:"), [&](const QString &) {
            changedTokens.insert(QStringLiteral("work_packages"));
        });
        auto structChanged = [&](const QString &) { changedTokens.insert(QStringLiteral("structural")); };
        diffById(oldIr.structural.footings, newIr.structural.footings, QStringLiteral("footing:"), structChanged);
        diffById(oldIr.structural.columns, newIr.structural.columns, QStringLiteral("column:"), structChanged);
        diffById(oldIr.structural.beams, newIr.structural.beams, QStringLiteral("beam:"), structChanged);
        diffById(oldIr.structural.slabs, newIr.structural.slabs, QStringLiteral("struct_slab:"), structChanged);
        diffById(oldIr.structural.members, newIr.structural.members, QStringLiteral("member:"), structChanged);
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
            } else if (!sameJson(oldIr.parameters.value(k), newIr.parameters.value(k), k)) {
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
        for (const QJsonValue &entry : newIr.nodes) {
            const auto it = newNodes.constFind(normKey(entry.toObject().value(QStringLiteral("id")).toString().trimmed()));
            if (it == newNodes.constEnd()) continue;
            const QString id = it.value().value(QStringLiteral("id")).toString().trimmed();
            if (!oldNodes.contains(it.key())) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("node:%1").arg(id));
                changedTokens.insert(QStringLiteral("nodes"));
                changedTokens.insert(QStringLiteral("node:%1").arg(it.key()));
            } else if (!sameJson(oldNodes.value(it.key()), it.value())) {
                appendUniqueStr(report.elementsModified, QStringLiteral("node:%1").arg(id));
                changedTokens.insert(QStringLiteral("nodes"));
                changedTokens.insert(QStringLiteral("node:%1").arg(it.key()));
            }
        }
        for (const QJsonValue &entry : oldIr.nodes) {
            const auto it = oldNodes.constFind(normKey(entry.toObject().value(QStringLiteral("id")).toString().trimmed()));
            if (it == oldNodes.constEnd()) continue;
            if (!newNodes.contains(it.key())) {
                const QString id = it.value().value(QStringLiteral("id")).toString().trimmed();
                appendUniqueStr(report.elementsRemoved, QStringLiteral("node:%1").arg(id));
                changedTokens.insert(QStringLiteral("nodes"));
                changedTokens.insert(QStringLiteral("node:%1").arg(it.key()));
            }
        }

        const QHash<QString, QJsonObject> oldCons = indexArrayById(oldIr.constraints);
        const QHash<QString, QJsonObject> newCons = indexArrayById(newIr.constraints);
        for (const QJsonValue &entry : newIr.constraints) {
            const auto it = newCons.constFind(normKey(entry.toObject().value(QStringLiteral("id")).toString().trimmed()));
            if (it == newCons.constEnd()) continue;
            const QString id = it.value().value(QStringLiteral("id")).toString().trimmed();
            if (!oldCons.contains(it.key())) {
                appendUniqueStr(report.elementsAdded, QStringLiteral("constraint:%1").arg(id));
                changedTokens.insert(QStringLiteral("constraints"));
                changedTokens.insert(QStringLiteral("constraint:%1").arg(it.key()));
            } else if (!sameJson(oldCons.value(it.key()), it.value())) {
                appendUniqueStr(report.elementsModified, QStringLiteral("constraint:%1").arg(id));
                changedTokens.insert(QStringLiteral("constraints"));
                changedTokens.insert(QStringLiteral("constraint:%1").arg(it.key()));
            }
        }
        for (const QJsonValue &entry : oldIr.constraints) {
            const auto it = oldCons.constFind(normKey(entry.toObject().value(QStringLiteral("id")).toString().trimmed()));
            if (it == oldCons.constEnd()) continue;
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

    // Not by the hash: another order of elements or a float tail changes the hash, not the project.
    report.hasChanges = !report.axesChanged.isEmpty() ||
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

bool AiProjectTwinSync::mayWriteTwinTo(const QString &filePath, const AiBuildingIr &ir, bool replaceExisting, QString *errOut, bool extracted)
{
    auto refuse = [&](const QString &why) {
        if (errOut) *errOut = why;
        return false;
    };
    const QFileInfo fi(filePath);
    if (fi.suffix().compare(QLatin1String("json"), Qt::CaseInsensitive) != 0) {
        return refuse(QStringLiteral("Модель проекта сохраняется только в файл .json, а указан '%1'. Файл не изменён.").arg(fi.fileName()));
    }
    if (!fi.exists() || fi.size() == 0) return true;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return refuse(QStringLiteral("Не удалось прочитать существующий файл '%1': %2").arg(fi.fileName(), f.errorString()));
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    const QString other = QStringLiteral(" Файл не изменён. Укажите другой output_path.");
    if (!root.value(QStringLiteral("schema_version")).isDouble() || !root.value(QStringLiteral("project")).isObject()) {
        return refuse(QStringLiteral("Файл '%1' уже существует и не является читаемой моделью проекта.").arg(fi.fileName()) + other);
    }
    AiBuildingIr current;
    QString err;
    if (!AiBuildingIr::fromJson(root, current, &err)) {
        return refuse(QStringLiteral("В файле '%1' лежит модель, которую эта версия не читает: %2").arg(fi.fileName(), err) + other);
    }
    if (replaceExisting) return true;
    const QString hint = QStringLiteral(" Файл не изменён. Укажите другой output_path или replace_existing=true, если замена нужна.");
    if (normKey(current.project.code) != normKey(ir.project.code)) {
        return refuse(QStringLiteral("В файле '%1' лежит модель другого проекта (шифр '%2', сохраняется '%3').")
                          .arg(fi.fileName(), current.project.code, ir.project.code) + hint);
    }
    if (extracted && !current.parameters.contains(QStringLiteral("extracted_from_dwg"))) {
        return refuse(QStringLiteral("Файл '%1' содержит модель, составленную не извлечением из чертежа; извлечение заменило бы её приближённой.").arg(fi.fileName()) + hint);
    }
    return true;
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
        } else if (a.isExtractionSource()) {
            if (!a.fileSha256.isEmpty() && st.actualFileSha256 != a.fileSha256) {
                st.state = QStringLiteral("modified_externally");
                st.reason = QStringLiteral("Исходный чертёж изменён после извлечения модели: извлеките модель заново.");
                ++report.staleCount;
                report.staleArtifacts.append(a.path);
            } else {
                st.state = QStringLiteral("up_to_date");
                st.reason = QStringLiteral("Исходный чертёж: из него извлечена модель, обновление его не меняет.");
                ++report.upToDateCount;
            }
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
    QStringList sources;
    for (const AiArtifactSyncStatus &st : syncReport.artifacts) {
        const AiTwinArtifact *known = ir.findArtifact(st.logicalId);
        if (known && known->isExtractionSource()) {
            sources << st.path;
            continue;
        }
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
        step.preservesUserLayers = isDwgArtifactKind(st.kind);
        step.appliesSheetOverrides = (isDwgArtifactKind(st.kind) && overrides != nullptr && !overrides->overrides.isEmpty());
        step.reason = st.reason;
        plan.steps.append(step);
    }

    if (plan.steps.isEmpty()) {
        plan.summary = QStringLiteral("Все артефакты актуальны, каскадное обновление не требуется.");
    } else {
        plan.summary = QStringLiteral("Подготовлен план каскадного обновления (%1 шаг.) через AiDraftTransaction с сохранением пользовательских слоёв.")
                           .arg(plan.steps.size());
    }
    if (!sources.isEmpty()) {
        plan.summary += QStringLiteral(" Исходные чертежи не меняются: %1.").arg(sources.join(QStringLiteral(", ")));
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

namespace {

bool isPathInsideProjectRoot(const QString &projectRootDir, const QString &candidateAbsPath, const QString &relRaw)
{
    const QString normRel = QDir::fromNativeSeparators(relRaw.trimmed());
    if (normRel.isEmpty() || QFileInfo(normRel).isAbsolute()) {
        return false;
    }
    const QStringList parts = normRel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &p : parts) {
        if (p == QLatin1String("..")) {
            return false;
        }
    }
    QString cleanRoot = QDir::cleanPath(QFileInfo(projectRootDir).absoluteFilePath());
    QString cleanTarget = QDir::cleanPath(QFileInfo(candidateAbsPath).absoluteFilePath());
    if (!cleanRoot.endsWith(QLatin1Char('/'))) {
        cleanRoot += QLatin1Char('/');
    }
#ifdef Q_OS_WIN
    return cleanTarget.startsWith(cleanRoot, Qt::CaseInsensitive);
#else
    return cleanTarget.startsWith(cleanRoot, Qt::CaseSensitive);
#endif
}

QString inferCascadeLevelId(const AiBuildingIr &ir, const AiCascadeStep &step)
{
    const QString hint = (step.logicalId + QLatin1Char(' ') + step.path).toLower();
    static const QRegularExpression reFloor(QStringLiteral("(?:^|[^0-9])(l|floor|plan_?|et|эт)([1-9])(?:$|[^0-9])|([1-9])(?:f|эт)"));
    const QRegularExpressionMatch m = reFloor.match(hint);
    QString wantNum = m.captured(2);
    if (wantNum.isEmpty()) wantNum = m.captured(3);
    if (!wantNum.isEmpty()) {
        const QString targetLvl = QStringLiteral("L%1").arg(wantNum);
        for (const AiBuildingLevel &l : ir.levels) {
            if (l.id.compare(targetLvl, Qt::CaseInsensitive) == 0) {
                return l.id;
            }
        }
        bool ok = false;
        const int idx = wantNum.toInt(&ok) - 1;
        if (ok && idx >= 0 && idx < ir.levels.size()) {
            return ir.levels.at(idx).id;
        }
    }
    return AiTwinDwgProjector::resolveDefaultLevelId(ir);
}

QString inferCascadeDiscipline(const AiCascadeStep &step)
{
    const QString hint = (step.logicalId + QLatin1Char(' ') + step.path).toLower();
    if (hint.contains(QLatin1String("eom")) || hint.contains(QLatin1String("эом"))) return QStringLiteral("EOM");
    if (hint.contains(QLatin1String("_ov")) || hint.contains(QLatin1String("/ov")) || hint.contains(QLatin1String("ов"))) return QStringLiteral("OV");
    if (hint.contains(QLatin1String("_vk")) || hint.contains(QLatin1String("/vk")) || hint.contains(QLatin1String("вк"))) return QStringLiteral("VK");
    if (hint.contains(QLatin1String("_kr")) || hint.contains(QLatin1String("/kr")) || hint.contains(QLatin1String("кр"))) return QStringLiteral("KR");
    return QStringLiteral("AR");
}

QJsonObject buildSyncBoqExcelArgs(const AiBuildingIr &ir, const QString &stagingPath)
{
    QJsonArray roomRows;
    for (const AiBuildingRoom &r : ir.rooms) {
        roomRows.append(QJsonArray{r.number, r.name, r.level, r.areaM2});
    }
    if (roomRows.isEmpty()) {
        roomRows.append(QJsonArray{QStringLiteral("—"), QStringLiteral("Без помещений"), QStringLiteral("L1"), 0.0});
    }

    QJsonArray gridRows;
    for (const AiGridAxis &ax : ir.grid.x) {
        gridRows.append(QJsonArray{QStringLiteral("X"), ax.id, ax.coordMm});
    }
    for (const AiGridAxis &ay : ir.grid.y) {
        gridRows.append(QJsonArray{QStringLiteral("Y"), ay.id, ay.coordMm});
    }

    return QJsonObject{
        {QStringLiteral("output_path"), QDir::toNativeSeparators(stagingPath)},
        {QStringLiteral("also_export_pdf"), false},
        {QStringLiteral("sheets"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Экспликация")},
                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Номер"), QStringLiteral("Наименование"), QStringLiteral("Уровень"), QStringLiteral("Площадь, м²")}},
                {QStringLiteral("rows"), roomRows}
            },
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Сетка_осей")},
                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Направление"), QStringLiteral("Ось"), QStringLiteral("Координата, мм")}},
                {QStringLiteral("rows"), gridRows}
            }
        }}
    };
}

QJsonObject buildSyncSummaryDocxArgs(const AiBuildingIr &ir, const QString &stagingPath)
{
    QJsonArray blocks;
    blocks.append(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("heading")},
        {QStringLiteral("level"), 1},
        {QStringLiteral("text"), QStringLiteral("Пояснительная записка (обновлено по Project Twin %1)").arg(ir.project.code)}
    });
    blocks.append(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("paragraph")},
        {QStringLiteral("text"),
         QStringLiteral("Проект: %1 (%2). Стадия: %3. Общая площадь помещений: %4 м². Осей X/Y: %5/%6.")
             .arg(ir.project.name, ir.project.code, ir.project.stage)
             .arg(ir.totalDeclaredRoomAreaM2(), 0, 'f', 2)
             .arg(ir.grid.x.size())
             .arg(ir.grid.y.size())}
    });
    return QJsonObject{
        {QStringLiteral("output_path"), QDir::toNativeSeparators(stagingPath)},
        {QStringLiteral("title"), ir.project.name.isEmpty() ? ir.project.code : ir.project.name},
        {QStringLiteral("code"), ir.project.code},
        {QStringLiteral("also_export_pdf"), false},
        {QStringLiteral("blocks"), blocks}
    };
}

} // namespace

QJsonObject AiCascadeStepExecution::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("order"), order},
        {QStringLiteral("logical_id"), logicalId},
        {QStringLiteral("path"), path},
        {QStringLiteral("resolved_path"), QDir::toNativeSeparators(resolvedPath)},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("action"), action},
        {QStringLiteral("status"), status},
        {QStringLiteral("preserves_user_layers"), preservesUserLayers},
        {QStringLiteral("ir_merge_applied"), irMergeApplied},
        {QStringLiteral("removed_ir_entities"), removedIrEntities},
        {QStringLiteral("preserved_user_entities"), preservedUserEntities},
        {QStringLiteral("preserved_user_layers"), QJsonArray::fromStringList(preservedUserLayers)}
    };
    if (!stagingPath.isEmpty()) obj.insert(QStringLiteral("staging_path"), QDir::toNativeSeparators(stagingPath));
    if (!journalPath.isEmpty()) obj.insert(QStringLiteral("journal_path"), QDir::toNativeSeparators(journalPath));
    if (!transactionId.isEmpty()) obj.insert(QStringLiteral("transaction_id"), transactionId);
    if (!artifactSha256.isEmpty()) obj.insert(QStringLiteral("artifact_sha256"), artifactSha256);
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

QJsonObject AiCascadeExecutionReport::toJson() const
{
    QJsonArray stepArr;
    for (const AiCascadeStepExecution &s : steps) {
        stepArr.append(s.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error"), error},
        {QStringLiteral("mode"), mode},
        {QStringLiteral("twin_path"), QDir::toNativeSeparators(twinPath)},
        {QStringLiteral("project_root"), QDir::toNativeSeparators(projectRootDir)},
        {QStringLiteral("ir_sha256"), irSha256},
        {QStringLiteral("twin_updated"), twinUpdated},
        {QStringLiteral("applied_count"), appliedCount},
        {QStringLiteral("staged_count"), stagedCount},
        {QStringLiteral("skipped_count"), skippedCount},
        {QStringLiteral("failed_count"), failedCount},
        {QStringLiteral("cascade_plan"), plan.toJson()},
        {QStringLiteral("steps"), stepArr}
    };
}

AiCascadeExecutionReport AiProjectTwinSync::propagateProjectChanges(
    const QString &twinFilePath,
    const AiRunContext &runCtx,
    const AiCascadeExecutionOptions &opts)
{
    AiCascadeExecutionReport report;
    const QString cleanTwin = twinFilePath.trimmed();
    if (cleanTwin.isEmpty()) {
        report.error = QStringLiteral("Не указан путь к файлу project_twin.json для propagate_project_changes.");
        return report;
    }

    AiBuildingIr ir;
    QString err;
    if (!AiBuildingIr::loadFromFile(cleanTwin, ir, &err)) {
        report.error = err.isEmpty() ? QStringLiteral("Не удалось загрузить project_twin.json.") : err;
        return report;
    }

    const AiIrValidationReport valRep = ir.validate();
    if (!valRep.ok) {
        QStringList firstErrors;
        for (int i = 0; i < std::min<int>(3, valRep.errors.size()); ++i) {
            firstErrors.append(valRep.errors.at(i).message);
        }
        report.error = QStringLiteral("Модель project_twin.json не прошла валидацию (%1): %2")
                           .arg(valRep.errors.size()).arg(firstErrors.join(QStringLiteral("; ")));
        return report;
    }

    const QString absTwin = QFileInfo(cleanTwin).absoluteFilePath();
    const QString rootDir = inferProjectRootDir(absTwin, ir, opts.projectRootDir);
    report.twinPath = absTwin;
    report.projectRootDir = rootDir;
    report.irSha256 = ir.computeModelSha256();

    // Validate filterLogicalIds against declared artifacts upfront
    QSet<QString> filterSet;
    for (const QString &fid : opts.filterLogicalIds) {
        const QString cleanId = fid.trimmed();
        if (cleanId.isEmpty()) continue;
        bool exists = false;
        for (const AiTwinArtifact &a : ir.artifacts) {
            if (normKey(a.logicalId) == normKey(cleanId)) {
                if (a.isExtractionSource()) {
                    report.error = QStringLiteral("'%1' — исходный чертёж, из него извлечена модель. Он не обновляется. Постройте новый чертёж: build_dwg_from_twin с другим output_path.").arg(cleanId);
                    return report;
                }
                exists = true;
                break;
            }
        }
        if (!exists) {
            report.error = QStringLiteral("Указанный logical_id '%1' не найден среди артефактов project_twin.json.").arg(cleanId);
            return report;
        }
        filterSet.insert(normKey(cleanId));
    }

    QString ovPath = opts.overridesPath.trimmed();
    if (ovPath.isEmpty()) {
        const QString sib = QFileInfo(absTwin).dir().filePath(QStringLiteral("sheet_overrides.json"));
        if (QFileInfo::exists(sib)) {
            ovPath = sib;
        }
    }
    AiSheetOverrides overrides;
    bool hasOverrides = false;
    if (!ovPath.isEmpty() && QFileInfo::exists(ovPath)) {
        if (!AiSheetOverrides::loadFromFile(ovPath, overrides, &err)) {
            report.error = err.isEmpty() ? QStringLiteral("Ошибка чтения sheet_overrides.json.") : err;
            return report;
        }
        hasOverrides = true;
    }

    const AiProjectSyncReport syncRep = checkProjectSync(ir, rootDir, hasOverrides ? &overrides : nullptr);
    AiCascadePlan fullPlan = buildCascadePlan(ir, syncRep, hasOverrides ? &overrides : nullptr);
    if (!filterSet.isEmpty()) {
        QList<AiCascadeStep> filtered;
        int ord = 0;
        for (AiCascadeStep s : fullPlan.steps) {
            if (filterSet.contains(normKey(s.logicalId))) {
                s.order = ++ord;
                filtered.append(s);
            }
        }
        fullPlan.steps = filtered;
    }
    report.plan = fullPlan;

    if (opts.dryRun || (!opts.stageOnly && !opts.applyChanges)) {
        report.mode = QStringLiteral("dry_run");
        for (const AiCascadeStep &st : fullPlan.steps) {
            AiCascadeStepExecution ex;
            ex.order = st.order;
            ex.logicalId = st.logicalId;
            ex.path = st.path;
            ex.resolvedPath = QDir(rootDir).absoluteFilePath(st.path);
            ex.kind = st.kind;
            ex.action = st.action;
            ex.preservesUserLayers = st.preservesUserLayers;
            ex.status = QStringLiteral("planned");
            report.steps.append(ex);
        }
        report.ok = true;
        return report;
    }

    report.mode = opts.stageOnly ? QStringLiteral("staged") : QStringLiteral("applied");
    if (fullPlan.steps.isEmpty()) {
        report.ok = true;
        return report;
    }

    const QString runTag = QUuid::createUuid().toString(QUuid::Id128).left(10);
    const QString workTempDir = opts.tempDir.trimmed().isEmpty()
        ? QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_sync03_%1").arg(runTag))
        : QFileInfo(opts.tempDir.trimmed()).absoluteFilePath();
    const QString journalDir = opts.journalDir.trimmed().isEmpty()
        ? QDir(workTempDir).filePath(QStringLiteral("journals"))
        : QFileInfo(opts.journalDir.trimmed()).absoluteFilePath();
    const QString durableDraftDir = QDir(workTempDir).filePath(QStringLiteral("staged"));

    QDir().mkpath(workTempDir);
    QDir().mkpath(journalDir);
    QDir().mkpath(durableDraftDir);

    QStringList protectedPaths{absTwin};
    if (hasOverrides && !ovPath.isEmpty()) {
        protectedPaths.append(QFileInfo(ovPath).absoluteFilePath());
    }
    const QString twinSha = computeFileSha256(absTwin);
    QList<AiDocumentRef> baseRefs;
    {
        AiDocumentRef ref;
        ref.logicalId = QStringLiteral("project_twin");
        ref.sourceKind = QStringLiteral("local_file");
        ref.sha256 = twinSha;
        ref.format = QStringLiteral("json");
        ref.displayPath = absTwin;
        baseRefs.append(ref);
    }

    for (const AiCascadeStep &step : fullPlan.steps) {
        if (AiToolCancellation::isCancelled() || runCtx.isCancelled()) {
            report.error = QStringLiteral("Каскадное обновление отменено до завершения.");
            report.ok = false;
            return report;
        }

        AiCascadeStepExecution ex;
        ex.order = step.order;
        ex.logicalId = step.logicalId;
        ex.path = step.path;
        ex.kind = step.kind;
        ex.action = step.action;
        ex.preservesUserLayers = step.preservesUserLayers;
        ex.resolvedPath = QDir(rootDir).absoluteFilePath(step.path);

        if (!isPathInsideProjectRoot(rootDir, ex.resolvedPath, step.path)) {
            ex.status = QStringLiteral("failed");
            ex.error = QStringLiteral("Путь артефакта '%1' выходит за границы корня проекта.").arg(step.path);
            report.steps.append(ex);
            report.failedCount++;
            continue;
        }

        const QString kLower = normKey(step.kind);
        const bool supportedDwg = isDwgArtifactKind(kLower);
        const bool supportedXlsx = (kLower == QLatin1String("xlsx"));
        const bool supportedDocx = (kLower == QLatin1String("docx"));
        const bool supportedIfc = (kLower == QLatin1String("ifc"));
        const bool supportedPdf = (kLower == QLatin1String("pdf"));

        if (!supportedDwg && !supportedXlsx && !supportedDocx && !supportedIfc && !supportedPdf) {
            ex.status = QStringLiteral("skipped");
            ex.error = QStringLiteral("Формат '%1' не поддерживается каскадной синхронизацией.").arg(step.kind);
            report.steps.append(ex);
            report.skippedCount++;
            continue;
        }

        const QString fmt = supportedDwg ? QStringLiteral("dwg") : kLower;
        QString txErr;
        AiDraftTransaction tx;
        if (!tx.begin(runCtx, fmt, protectedPaths, ex.resolvedPath, rootDir, workTempDir, journalDir, true, &txErr)) {
            ex.status = QStringLiteral("failed");
            ex.error = txErr;
            report.steps.append(ex);
            report.failedCount++;
            continue;
        }

        bool producedOk = false;
        if (supportedDwg) {
            const QString idLower = step.logicalId.trimmed().toLower();
            const QString pathLower = step.path.trimmed().toLower();
            const bool isSecOrFac = idLower.contains(QLatin1String("sec")) ||
                                    idLower.contains(QLatin1String("fac")) ||
                                    idLower.contains(QLatin1String("elev")) ||
                                    pathLower.contains(QLatin1String("section")) ||
                                    pathLower.contains(QLatin1String("facade")) ||
                                    pathLower.contains(QStringLiteral("разрез")) ||
                                    pathLower.contains(QStringLiteral("фасад"));
            QJsonObject dwgArgs;
            if (isSecOrFac) {
                AiTwinProjectionOptions projOpts;
                if (const AiTwinArtifact *known = ir.findArtifact(step.logicalId)) { // keep the number of the sheet in the album
                    const QString number = known->extra.value(QStringLiteral("sheet_number")).toString();
                    if (!number.isEmpty()) projOpts.sheetNumber = number;
                }
                AiTwinMultiViewBundle bundle;
                QString projErr;
                if (!AiTwinDwgProjector::projectElevationsAndSections(ir, projOpts, bundle, hasOverrides ? &overrides : nullptr, &projErr)) {
                    tx.abort(projErr);
                    ex.status = QStringLiteral("failed");
                    ex.error = projErr;
                    ex.journalPath = tx.journalFilePath();
                    ex.transactionId = tx.receipt().transactionId;
                    report.steps.append(ex);
                    report.failedCount++;
                    continue;
                }
                dwgArgs = bundle.toDwgBuilderRequestJson(tx.stagingPath(), opts.renderPreviews);
            } else {
                AiTwinProjectionOptions projOpts;
                projOpts.levelId = inferCascadeLevelId(ir, step);
                projOpts.discipline = inferCascadeDiscipline(step);
                if (const AiTwinArtifact *known = ir.findArtifact(step.logicalId)) { // keep the number of the sheet in the album
                    const QString number = known->extra.value(QStringLiteral("sheet_number")).toString();
                    if (!number.isEmpty()) projOpts.sheetNumber = number;
                }
                AiLayout2dScene scene;
                QString projErr;
                if (!AiTwinDwgProjector::projectPlan(ir, projOpts, scene, hasOverrides ? &overrides : nullptr, &projErr)) {
                    tx.abort(projErr);
                    ex.status = QStringLiteral("failed");
                    ex.error = projErr;
                    ex.journalPath = tx.journalFilePath();
                    ex.transactionId = tx.receipt().transactionId;
                    report.steps.append(ex);
                    report.failedCount++;
                    continue;
                }
                dwgArgs = scene.toDwgBuilderRequestJson(tx.stagingPath(), opts.renderPreviews);
            }
            if (QFileInfo::exists(ex.resolvedPath)) {
                dwgArgs.insert(QStringLiteral("template_path"), QDir::toNativeSeparators(ex.resolvedPath));
                dwgArgs.insert(QStringLiteral("replace_ir_layers_only"), true);
            }
            const QJsonObject dwgResp = AiDwgEngine::buildDwgDrawing(dwgArgs);
            if (!dwgResp.value(QStringLiteral("ok")).toBool(false)) {
                const QString dErr = dwgResp.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка перестроения DWG."));
                tx.abort(dErr);
                ex.status = QStringLiteral("failed");
                ex.error = dErr;
                ex.journalPath = tx.journalFilePath();
                ex.transactionId = tx.receipt().transactionId;
                report.steps.append(ex);
                report.failedCount++;
                continue;
            }
            const QJsonObject dRes = dwgResp.value(QStringLiteral("result")).toObject();
            ex.irMergeApplied = dRes.value(QStringLiteral("ir_merge_applied")).toBool(false);
            ex.removedIrEntities = dRes.value(QStringLiteral("removed_ir_entities")).toInt(0);
            ex.preservedUserEntities = dRes.value(QStringLiteral("preserved_user_entities")).toInt(0);
            for (const QJsonValue &lv : dRes.value(QStringLiteral("preserved_user_layers")).toArray()) {
                ex.preservedUserLayers.append(lv.toString());
            }
            producedOk = true;
        } else if (supportedXlsx) {
            QJsonObject xlResp;
            if (QFileInfo::exists(ex.resolvedPath)) {
                // Non-destructive transactional update of existing workbook: preserve ALL user sheets, formulas & formatting
                QJsonObject repl{
                    {QStringLiteral("{{project_code}}"), ir.project.code},
                    {QStringLiteral("{{project_name}}"), ir.project.name},
                    {QStringLiteral("{{total_area_m2}}"), QString::number(ir.totalDeclaredRoomAreaM2(), 'f', 2)},
                    {QStringLiteral("{{total_power_kw}}"), QString::number(ir.totalElectricalPowerKw(), 'f', 2)},
                    {QStringLiteral("{{model_sha256}}"), report.irSha256.left(12)}
                };
                const QHash<QString, double> evalParams = ir.evaluateNumericParameters();
                for (auto pit = evalParams.constBegin(); pit != evalParams.constEnd(); ++pit) {
                    repl.insert(QStringLiteral("{{param:%1}}").arg(pit.key()), QString::number(pit.value(), 'g', 10));
                    repl.insert(QStringLiteral("{{%1}}").arg(pit.key()), QString::number(pit.value(), 'g', 10));
                }
                QJsonArray cellEdits;
                AiExcelWorkbookModel wb;
                if (AiExcelWorkbookModel::loadFromFile(ex.resolvedPath, wb, nullptr)) {
                    QHash<QString, double> roomAreaByNumOrName;
                    for (const AiBuildingRoom &r : ir.rooms) {
                        const double aVal = (r.areaM2 > 0.0) ? r.areaM2 : (r.hasPolygonMm() ? r.polygonAreaM2() : 0.0);
                        if (!r.number.trimmed().isEmpty()) roomAreaByNumOrName.insert(r.number.trimmed().toLower(), aVal);
                        if (!r.name.trimmed().isEmpty()) roomAreaByNumOrName.insert(r.name.trimmed().toLower(), aVal);
                    }
                    QHash<QString, double> axisCoordByKey;
                    for (const AiGridAxis &ax : ir.grid.x) {
                        axisCoordByKey.insert(QStringLiteral("x|") + ax.id.trimmed().toLower(), ax.coordMm);
                    }
                    for (const AiGridAxis &ay : ir.grid.y) {
                        axisCoordByKey.insert(QStringLiteral("y|") + ay.id.trimmed().toLower(), ay.coordMm);
                    }
                    auto cellText = [](const AiExcelSheetSnapshot &sh, int r, int c) -> QString {
                        const auto it = sh.cells.constFind((qint64(r) << 20) | c);
                        if (it == sh.cells.constEnd()) return {};
                        return it.value().cachedValue.trimmed();
                    };
                    for (const AiExcelSheetSnapshot &sh : wb.sheets) {
                        const bool isExplication = sh.name.contains(QStringLiteral("Эксплик"), Qt::CaseInsensitive) ||
                                                   sh.name.contains(QStringLiteral("Room"), Qt::CaseInsensitive);
                        const bool isGridSheet = sh.name.contains(QStringLiteral("Сетка"), Qt::CaseInsensitive) ||
                                                 sh.name.contains(QStringLiteral("Оси"), Qt::CaseInsensitive) ||
                                                 sh.name.contains(QStringLiteral("Grid"), Qt::CaseInsensitive);
                        int areaCol = -1;
                        int coordCol = -1;
                        for (int c = 1; c <= sh.maxCol; ++c) {
                            const QString hdr = cellText(sh, 1, c).toLower();
                            if (hdr.contains(QStringLiteral("площ")) || hdr.contains(QStringLiteral("area"))) {
                                areaCol = c;
                            }
                            if (hdr.contains(QStringLiteral("координ")) || hdr.contains(QStringLiteral("coord"))) {
                                coordCol = c;
                            }
                        }
                        if (areaCol < 0 && isExplication) {
                            areaCol = (sh.maxCol >= 4) ? 4 : 3;
                        }
                        if (coordCol < 0 && isGridSheet && sh.maxCol >= 3) {
                            coordCol = 3;
                        }
                        for (int r = 1; r <= sh.maxRow; ++r) {
                            const QString c1 = cellText(sh, r, 1).toLower();
                            const QString c2 = cellText(sh, r, 2).toLower();
                            if (isExplication && areaCol >= 1 && r > 1) {
                                double targetArea = -1.0;
                                if (roomAreaByNumOrName.contains(c1)) targetArea = roomAreaByNumOrName.value(c1);
                                else if (roomAreaByNumOrName.contains(c2)) targetArea = roomAreaByNumOrName.value(c2);
                                if (targetArea >= 0.0) {
                                    cellEdits.append(QJsonObject{
                                        {QStringLiteral("sheet"), sh.name},
                                        {QStringLiteral("row"), r},
                                        {QStringLiteral("col"), areaCol},
                                        {QStringLiteral("value"), targetArea}
                                    });
                                }
                            }
                            if (isGridSheet && coordCol >= 1 && r > 1) {
                                const QString axisKey = c1 + QLatin1Char('|') + c2;
                                if (axisCoordByKey.contains(axisKey)) {
                                    cellEdits.append(QJsonObject{
                                        {QStringLiteral("sheet"), sh.name},
                                        {QStringLiteral("row"), r},
                                        {QStringLiteral("col"), coordCol},
                                        {QStringLiteral("value"), axisCoordByKey.value(axisKey)}
                                    });
                                }
                            }
                            if (c1.contains(QStringLiteral("общая площадь")) || c1.contains(QStringLiteral("total_area"))) {
                                cellEdits.append(QJsonObject{
                                    {QStringLiteral("sheet"), sh.name},
                                    {QStringLiteral("row"), r},
                                    {QStringLiteral("col"), 2},
                                    {QStringLiteral("value"), ir.totalDeclaredRoomAreaM2()}
                                });
                            }
                            if (c1.contains(QStringLiteral("суммарная мощность")) || c1.contains(QStringLiteral("total_power"))) {
                                cellEdits.append(QJsonObject{
                                    {QStringLiteral("sheet"), sh.name},
                                    {QStringLiteral("row"), r},
                                    {QStringLiteral("col"), 2},
                                    {QStringLiteral("value"), ir.totalElectricalPowerKw()}
                                });
                            }
                        }
                    }
                }
                QJsonObject editArgs{
                    {QStringLiteral("file_path"), ex.resolvedPath},
                    {QStringLiteral("output_path"), tx.stagingPath()},
                    {QStringLiteral("overwrite_dest"), true},
                    {QStringLiteral("replacements"), repl}
                };
                if (!cellEdits.isEmpty()) editArgs.insert(QStringLiteral("edit_cells"), cellEdits);
                xlResp = AiCadOfficeEngine::editExcelDocument(editArgs);
            } else {
                xlResp = AiExcelProEngine::buildExcelPro(buildSyncBoqExcelArgs(ir, tx.stagingPath()));
            }
            if (!xlResp.value(QStringLiteral("ok")).toBool(false)) {
                const QString xErr = xlResp.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка обновления XLSX."));
                tx.abort(xErr);
                ex.status = QStringLiteral("failed");
                ex.error = xErr;
                ex.journalPath = tx.journalFilePath();
                ex.transactionId = tx.receipt().transactionId;
                report.steps.append(ex);
                report.failedCount++;
                continue;
            }
            producedOk = true;
        } else if (supportedDocx) {
            QJsonObject dxResp;
            if (QFileInfo::exists(ex.resolvedPath)) {
                // Non-destructive transactional update of existing DOCX: preserve ALL user sections, styles, headers & tables
                QJsonObject repl{
                    {QStringLiteral("{{project_code}}"), ir.project.code},
                    {QStringLiteral("{{project_name}}"), ir.project.name},
                    {QStringLiteral("{{total_area_m2}}"), QString::number(ir.totalDeclaredRoomAreaM2(), 'f', 2)},
                    {QStringLiteral("{{total_power_kw}}"), QString::number(ir.totalElectricalPowerKw(), 'f', 2)},
                    {QStringLiteral("{{model_sha256}}"), report.irSha256.left(12)}
                };
                const QHash<QString, double> evalParams = ir.evaluateNumericParameters();
                for (auto pit = evalParams.constBegin(); pit != evalParams.constEnd(); ++pit) {
                    repl.insert(QStringLiteral("{{param:%1}}").arg(pit.key()), QString::number(pit.value(), 'g', 10));
                    repl.insert(QStringLiteral("{{%1}}").arg(pit.key()), QString::number(pit.value(), 'g', 10));
                }
                QJsonObject docProps{
                    {QStringLiteral("TotalAreaM2"), QString::number(ir.totalDeclaredRoomAreaM2(), 'f', 2)},
                    {QStringLiteral("TotalPowerKw"), QString::number(ir.totalElectricalPowerKw(), 'f', 2)},
                    {QStringLiteral("ProjectCode"), ir.project.code},
                    {QStringLiteral("TwinSha256"), report.irSha256.left(12)}
                };
                dxResp = AiCadOfficeEngine::editWordDocument(QJsonObject{
                    {QStringLiteral("file_path"), ex.resolvedPath},
                    {QStringLiteral("output_path"), tx.stagingPath()},
                    {QStringLiteral("overwrite_dest"), true},
                    {QStringLiteral("replacements"), repl},
                    {QStringLiteral("doc_properties"), docProps}
                });
            } else {
                dxResp = AiCadOfficeEngine::buildGostDocx(buildSyncSummaryDocxArgs(ir, tx.stagingPath()));
            }
            if (!dxResp.value(QStringLiteral("ok")).toBool(false)) {
                const QString wErr = dxResp.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка обновления DOCX."));
                tx.abort(wErr);
                ex.status = QStringLiteral("failed");
                ex.error = wErr;
                ex.journalPath = tx.journalFilePath();
                ex.transactionId = tx.receipt().transactionId;
                report.steps.append(ex);
                report.failedCount++;
                continue;
            }
            producedOk = true;
        } else if (supportedIfc) {
            const QJsonObject ifcResp = AiBimEngine::buildIfcFromTwin(QJsonObject{
                {QStringLiteral("twin_json"), ir.toJson(false)},
                {QStringLiteral("output_path"), tx.stagingPath()},
                {QStringLiteral("overwrite_dest"), true}
            });
            if (!ifcResp.value(QStringLiteral("ok")).toBool(false)) {
                const QString iErr = ifcResp.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка пересборки IFC."));
                tx.abort(iErr);
                ex.status = QStringLiteral("failed");
                ex.error = iErr;
                ex.journalPath = tx.journalFilePath();
                ex.transactionId = tx.receipt().transactionId;
                report.steps.append(ex);
                report.failedCount++;
                continue;
            }
            producedOk = true;
        } else if (supportedPdf) {
            QJsonArray dwgFiles;
            for (const AiTwinArtifact &a : ir.artifacts) {
                if (isDwgArtifactKind(normKey(a.kind))) {
                    const QString absDwg = QDir::isAbsolutePath(a.path) ? a.path : QDir(rootDir).filePath(a.path);
                    if (QFileInfo::exists(absDwg)) dwgFiles.append(absDwg);
                }
            }
            if (dwgFiles.isEmpty()) {
                tx.abort(QStringLiteral("Не найдено DWG-артефактов для пересборки PDF-альбома."));
                ex.status = QStringLiteral("skipped");
                ex.error = QStringLiteral("Нет исходных DWG-файлов для публикации PDF.");
                report.steps.append(ex);
                report.skippedCount++;
                continue;
            }
            const QJsonObject pdfResp = AiDwgEngine::publishDwgAlbum(QJsonObject{
                {QStringLiteral("files"), dwgFiles},
                {QStringLiteral("output_path"), tx.stagingPath()},
                {QStringLiteral("overwrite_dest"), true}
            });
            if (!pdfResp.value(QStringLiteral("ok")).toBool(false)) {
                const QString pErr = pdfResp.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка публикации PDF-альбома."));
                tx.abort(pErr);
                ex.status = QStringLiteral("failed");
                ex.error = pErr;
                ex.journalPath = tx.journalFilePath();
                ex.transactionId = tx.receipt().transactionId;
                report.steps.append(ex);
                report.failedCount++;
                continue;
            }
            producedOk = true;
        }

        if (!producedOk || !tx.stageProducedArtifact(baseRefs, QStringLiteral("sync03_v1"), true, &txErr) ||
            !tx.markReviewed(step.reason, &txErr)) {
            if (txErr.isEmpty()) txErr = QStringLiteral("Не удалось зафиксировать черновик AiDraftTransaction.");
            tx.abort(txErr);
            ex.status = QStringLiteral("failed");
            ex.error = txErr;
            ex.journalPath = tx.journalFilePath();
            ex.transactionId = tx.receipt().transactionId;
            report.steps.append(ex);
            report.failedCount++;
            continue;
        }

        ex.transactionId = tx.receipt().transactionId;
        ex.journalPath = tx.journalFilePath();
        ex.artifactSha256 = tx.receipt().artifact.sha256;

        if (opts.stageOnly) {
            const QString durablePath = QDir(durableDraftDir).filePath(
                QStringLiteral("%1_%2").arg(ex.transactionId, QFileInfo(ex.resolvedPath).fileName()));
            if (QFileInfo::exists(durablePath)) QFile::remove(durablePath);
            if (!QFile::copy(tx.stagingPath(), durablePath)) {
                tx.abort(QStringLiteral("Не удалось сохранить предпросмотр черновика в %1.").arg(durablePath));
                ex.status = QStringLiteral("failed");
                ex.error = QStringLiteral("Не удалось скопировать черновик для Plan Review.");
                report.steps.append(ex);
                report.failedCount++;
                continue;
            }
            ex.stagingPath = durablePath;
            ex.status = QStringLiteral("staged");
            report.steps.append(ex);
            report.stagedCount++;
            continue;
        }

        const QString idemKey = QStringLiteral("sync03_%1_%2").arg(step.logicalId, report.irSha256.left(12));
        if (!tx.approve(opts.approver, opts.approvalPurpose, idemKey, 0, 0, &txErr)) {
            tx.abort(txErr);
            ex.status = QStringLiteral("failed");
            ex.error = txErr;
            report.steps.append(ex);
            report.failedCount++;
            continue;
        }

        QDir().mkpath(QFileInfo(ex.resolvedPath).absolutePath());

        AiPublishReceipt receipt;
        if (!tx.commitLocal(0, receipt)) {
            ex.status = QStringLiteral("failed");
            ex.error = receipt.error;
            report.steps.append(ex);
            report.failedCount++;
            continue;
        }

        QString stampErr;
        if (!stampArtifactSynced(ir, step.logicalId, rootDir, &stampErr)) {
            ex.status = QStringLiteral("failed");
            ex.error = stampErr;
            report.steps.append(ex);
            report.failedCount++;
            continue;
        }

        ex.status = QStringLiteral("applied");
        ex.artifactSha256 = receipt.releasedSha256;
        report.steps.append(ex);
        report.appliedCount++;
    }

    if (opts.applyChanges && report.appliedCount > 0) {
        QString saveErr;
        if (!ir.saveToFile(absTwin, &saveErr)) {
            report.error = saveErr;
            report.ok = false;
            return report;
        }
        report.twinUpdated = true;
    }

    report.ok = (report.failedCount == 0 && report.error.isEmpty());
    return report;
}

namespace {

QString normalizeScopePath(const QString &raw)
{
    QString s = raw.trimmed().toLower().replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (s.startsWith(QLatin1Char('/'))) s.remove(0, 1);
    while (s.endsWith(QLatin1Char('/'))) s.chop(1);
    return s;
}

bool isCoordinatorScope(const QString &normScope)
{
    return normScope == QLatin1String("coord") || normScope == QLatin1String("coordinator");
}

bool scopeAllowsTarget(const QString &callerNorm, const QString &ownerNorm)
{
    if (isCoordinatorScope(callerNorm)) return true;
    if (ownerNorm.isEmpty()) return true;
    if (callerNorm.isEmpty()) return false;
    return ownerNorm == callerNorm || ownerNorm.startsWith(callerNorm + QLatin1Char('/'));
}

bool isScopeFrozen(const QString &ownerNorm, const QJsonArray &frozenArr)
{
    if (ownerNorm.isEmpty()) return false;
    for (const QJsonValue &v : frozenArr) {
        const QString fz = normalizeScopePath(v.toString());
        if (fz.isEmpty()) continue;
        if (ownerNorm == fz || ownerNorm.startsWith(fz + QLatin1Char('/'))) {
            return true;
        }
    }
    return false;
}

QString lookupOwnerForTarget(const QJsonObject &ownersObj, const QString &section, const QString &id)
{
    const QString secNorm = section.trimmed();
    const QString topSec = secNorm.section(QLatin1Char('.'), 0, 0);
    const QString leafSec = secNorm.section(QLatin1Char('.'), -1, -1);
    QStringList candidates;
    if (!id.trimmed().isEmpty()) {
        candidates << QStringLiteral("%1:%2").arg(secNorm, id.trimmed());
        candidates << QStringLiteral("%1:%2").arg(leafSec, id.trimmed());
    }
    candidates << QStringLiteral("section:%1").arg(secNorm);
    candidates << QStringLiteral("section:%1").arg(topSec);

    for (const QString &c : candidates) {
        for (auto it = ownersObj.constBegin(); it != ownersObj.constEnd(); ++it) {
            if (it.key().trimmed().compare(c, Qt::CaseInsensitive) == 0 && it.value().isString()) {
                return normalizeScopePath(it.value().toString());
            }
        }
    }
    return {};
}

QJsonObject ensureOwnersContainer(QJsonObject &ownerScopes)
{
    return ownerScopes.value(QStringLiteral("owners")).toObject();
}

bool getNestedValue(const QJsonObject &root, const QStringList &parts, QJsonValue &out)
{
    QJsonValue cur = root;
    for (const QString &p : parts) {
        if (!cur.isObject()) return false;
        const QJsonObject o = cur.toObject();
        if (!o.contains(p)) {
            out = QJsonValue(QJsonValue::Undefined);
            return false;
        }
        cur = o.value(p);
    }
    out = cur;
    return true;
}

bool setNestedValue(QJsonObject &obj, const QStringList &parts, int idx, const QJsonValue &val, bool remove)
{
    if (parts.isEmpty() || idx >= parts.size()) return false;
    const QString &key = parts.at(idx);
    if (idx == parts.size() - 1) {
        if (remove) {
            obj.remove(key);
        } else {
            obj.insert(key, val);
        }
        return true;
    }
    QJsonObject child = obj.value(key).isObject() ? obj.value(key).toObject() : QJsonObject{};
    if (!setNestedValue(child, parts, idx + 1, val, remove)) return false;
    obj.insert(key, child);
    return true;
}

struct PatchJournalSummary
{
    int lastRevision = 0;
    QStringList changedSinceBase;
    bool foundBase = false;
};

PatchJournalSummary readPatchJournal(const QString &journalPath, const QString &baseShaLower)
{
    PatchJournalSummary sum;
    QFile f(journalPath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return sum;
    QStringList collected;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine().trimmed();
        if (line.isEmpty()) continue;
        const QJsonDocument d = QJsonDocument::fromJson(line);
        if (!d.isObject()) continue;
        const QJsonObject rec = d.object();
        const int rev = rec.value(QStringLiteral("revision")).toInt(0);
        if (rev > sum.lastRevision) sum.lastRevision = rev;
        if (!baseShaLower.isEmpty()) {
            const QString recBase = rec.value(QStringLiteral("base_ir_sha256")).toString().trimmed().toLower();
            const QString recNew = rec.value(QStringLiteral("new_ir_sha256")).toString().trimmed().toLower();
            if (sum.foundBase) {
                for (const QJsonValue &sv : rec.value(QStringLiteral("changed_sections")).toArray()) {
                    const QString sn = sv.toString().trimmed();
                    if (!sn.isEmpty() && !collected.contains(sn)) collected.append(sn);
                }
            } else if (recBase == baseShaLower) {
                sum.foundBase = true;
                for (const QJsonValue &sv : rec.value(QStringLiteral("changed_sections")).toArray()) {
                    const QString sn = sv.toString().trimmed();
                    if (!sn.isEmpty() && !collected.contains(sn)) collected.append(sn);
                }
            } else if (recNew == baseShaLower) {
                sum.foundBase = true;
            }
        }
    }
    sum.changedSinceBase = collected;
    return sum;
}

bool appendPatchJournalLine(const QString &journalPath, const QJsonObject &record, QString *errOut)
{
    QFile f(journalPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) {
        if (errOut) *errOut = QStringLiteral("Cannot open patch journal '%1': %2").arg(journalPath, f.errorString());
        return false;
    }
    const QByteArray line = QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
    if (f.write(line) != line.size()) {
        if (errOut) *errOut = QStringLiteral("Short write on patch journal '%1'.").arg(journalPath);
        return false;
    }
    return true;
}

} // namespace

bool AiTwinPatchOp::fromJson(const QJsonObject &obj, AiTwinPatchOp &out, QString *errOut)
{
    out = AiTwinPatchOp{};
    out.op = obj.value(QStringLiteral("op")).toString().trimmed().toLower();
    out.section = obj.value(QStringLiteral("section")).toString().trimmed();
    out.id = obj.value(QStringLiteral("id")).toString().trimmed();
    out.key = obj.value(QStringLiteral("key")).toString().trimmed();
    out.value = obj.value(QStringLiteral("value"));
    out.target = obj.value(QStringLiteral("target")).toString().trimmed();
    out.scope = obj.value(QStringLiteral("scope")).toString().trimmed();

    static const QSet<QString> kAllowedOps = {
        QStringLiteral("upsert_by_id"),
        QStringLiteral("remove_by_id"),
        QStringLiteral("set_field"),
        QStringLiteral("remove_field"),
        QStringLiteral("claim_scope"),
        QStringLiteral("freeze_scope"),
        QStringLiteral("unfreeze_scope")
    };
    if (!kAllowedOps.contains(out.op)) {
        if (errOut) *errOut = QStringLiteral("Unsupported patch op: '%1'.").arg(out.op);
        return false;
    }
    return true;
}

QJsonObject AiTwinPatchReport::toJson() const
{
    QJsonObject o{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("file_path"), filePath},
        {QStringLiteral("owner_scope"), ownerScope},
        {QStringLiteral("base_ir_sha256"), baseIrSha256},
        {QStringLiteral("current_ir_sha256"), currentIrSha256},
        {QStringLiteral("new_ir_sha256"), newIrSha256},
        {QStringLiteral("revision"), revision},
        {QStringLiteral("applied_ops_count"), appliedOpsCount},
        {QStringLiteral("journal_path"), journalPath}
    };
    QJsonArray cs;
    for (const QString &s : changedSections) cs.append(s);
    o.insert(QStringLiteral("changed_sections"), cs);
    if (!errorCode.isEmpty()) o.insert(QStringLiteral("error_code"), errorCode);
    if (!error.isEmpty()) o.insert(QStringLiteral("error"), error);
    if (!hint.isEmpty()) o.insert(QStringLiteral("hint"), hint);
    if (!validation.isEmpty()) o.insert(QStringLiteral("validation"), validation);
    return o;
}

QString AiProjectTwinSync::patchJournalPathForTwin(const QString &twinFilePath)
{
    return twinFilePath + QStringLiteral(".journal.jsonl");
}

AiTwinPatchReport AiProjectTwinSync::applyTwinPatch(const AiTwinPatchRequest &request)
{
    AiTwinPatchReport rep;
    rep.filePath = QDir::cleanPath(QFileInfo(request.filePath).absoluteFilePath());
    rep.ownerScope = normalizeScopePath(request.ownerScope);
    rep.baseIrSha256 = request.baseIrSha256.trimmed();
    rep.journalPath = patchJournalPathForTwin(rep.filePath);

    if (request.filePath.trimmed().isEmpty()) {
        rep.errorCode = QStringLiteral("invalid_input");
        rep.error = QStringLiteral("file_path is required for apply_twin_patch.");
        return rep;
    }
    if (!QFileInfo::exists(rep.filePath)) {
        rep.errorCode = QStringLiteral("load_failed");
        rep.error = QStringLiteral("Twin file does not exist: %1").arg(rep.filePath);
        return rep;
    }

    AiBuildingIr currentIr;
    QString loadErr;
    if (!AiBuildingIr::loadFromFile(rep.filePath, currentIr, &loadErr)) {
        rep.errorCode = QStringLiteral("load_failed");
        rep.error = loadErr.isEmpty() ? QStringLiteral("Failed to load project twin.") : loadErr;
        return rep;
    }
    rep.currentIrSha256 = currentIr.computeModelSha256();

    const QString baseLower = rep.baseIrSha256.toLower();
    const PatchJournalSummary journal = readPatchJournal(rep.journalPath, baseLower);

    // 1. Optimistic concurrency check (no 3-way merge)
    if (!baseLower.isEmpty() && baseLower != rep.currentIrSha256.toLower()) {
        rep.errorCode = QStringLiteral("stale_base_ir");
        rep.error = QStringLiteral("Model changed since base_ir_sha256 (%1 != %2). Reload current twin slice and re-apply patch.")
                        .arg(rep.baseIrSha256, rep.currentIrSha256);
        rep.changedSections = journal.changedSinceBase.isEmpty()
            ? QStringList{QStringLiteral("model")}
            : journal.changedSinceBase;
        return rep;
    }

    // 2. Apply operations on a raw JSON copy preserving all unknown extra fields
    QFile rf(rep.filePath);
    if (!rf.open(QIODevice::ReadOnly)) {
        rep.errorCode = QStringLiteral("load_failed");
        rep.error = QStringLiteral("Failed to read twin file bytes.");
        return rep;
    }
    const QJsonDocument rawDoc = QJsonDocument::fromJson(rf.readAll());
    rf.close();
    if (!rawDoc.isObject()) {
        rep.errorCode = QStringLiteral("load_failed");
        rep.error = QStringLiteral("Twin file root is not a JSON object.");
        return rep;
    }

    QJsonObject docObj = rawDoc.object();
    QJsonObject ownerScopesObj = docObj.value(QStringLiteral("owner_scopes")).toObject();
    QJsonObject ownersObj = ensureOwnersContainer(ownerScopesObj);
    QJsonArray frozenArr = ownerScopesObj.value(QStringLiteral("frozen")).toArray();

    auto denyOwnership = [&](const QString &targetDesc, const QString &owner, bool frozen) -> AiTwinPatchReport {
        rep.ok = false;
        rep.errorCode = QStringLiteral("scope_ownership_violation");
        rep.error = frozen
            ? QStringLiteral("Scope '%1' is frozen (target '%2'); caller '%3' cannot modify it.").arg(owner, targetDesc, rep.ownerScope)
            : QStringLiteral("Target '%1' is owned by '%2'; caller '%3' cannot modify it.").arg(targetDesc, owner, rep.ownerScope);
        rep.hint = QStringLiteral("Submit a structured request in interface_requests[] addressed to '%1' (or run as 'coord').").arg(owner);
        return rep;
    };

    for (const AiTwinPatchOp &op : request.ops) {
        if (op.op == QLatin1String("claim_scope")) {
            const QString target = op.target.trimmed();
            const QString newScope = normalizeScopePath(op.scope.isEmpty() ? rep.ownerScope : op.scope);
            if (target.isEmpty() || newScope.isEmpty()) {
                rep.errorCode = QStringLiteral("invalid_input");
                rep.error = QStringLiteral("claim_scope requires non-empty target and scope.");
                return rep;
            }
            const QString existingOwner = ownersObj.value(target).toString().trimmed().toLower();
            if (!isCoordinatorScope(rep.ownerScope) && !existingOwner.isEmpty() && !scopeAllowsTarget(rep.ownerScope, existingOwner)) {
                return denyOwnership(target, existingOwner, isScopeFrozen(existingOwner, frozenArr));
            }
            ownersObj.insert(target, newScope);
            appendUniqueStr(rep.changedSections, QStringLiteral("owner_scopes"));
            rep.appliedOpsCount++;
            continue;
        }
        if (op.op == QLatin1String("freeze_scope") || op.op == QLatin1String("unfreeze_scope")) {
            const QString targetScope = normalizeScopePath(op.scope.isEmpty() ? rep.ownerScope : op.scope);
            if (targetScope.isEmpty()) {
                rep.errorCode = QStringLiteral("invalid_input");
                rep.error = QStringLiteral("%1 requires non-empty scope.").arg(op.op);
                return rep;
            }
            if (!isCoordinatorScope(rep.ownerScope) && !scopeAllowsTarget(rep.ownerScope, targetScope)) {
                return denyOwnership(targetScope, targetScope, false);
            }
            QJsonArray nextFrozen;
            bool exists = false;
            for (const QJsonValue &fv : frozenArr) {
                const QString cur = normalizeScopePath(fv.toString());
                if (cur == targetScope) {
                    exists = true;
                    if (op.op == QLatin1String("unfreeze_scope")) continue;
                }
                nextFrozen.append(fv.toString());
            }
            if (op.op == QLatin1String("freeze_scope") && !exists) {
                nextFrozen.append(targetScope);
            }
            frozenArr = nextFrozen;
            appendUniqueStr(rep.changedSections, QStringLiteral("owner_scopes"));
            rep.appliedOpsCount++;
            continue;
        }

        if (op.section.isEmpty()) {
            rep.errorCode = QStringLiteral("invalid_input");
            rep.error = QStringLiteral("Patch op '%1' requires non-empty section.").arg(op.op);
            return rep;
        }
        const QStringList parts = op.section.split(QLatin1Char('.'), Qt::SkipEmptyParts);
        const QString topSection = parts.first();

        if (op.op == QLatin1String("upsert_by_id") || op.op == QLatin1String("remove_by_id")) {
            QString elemId = op.id;
            if (elemId.isEmpty() && op.value.isObject()) {
                elemId = op.value.toObject().value(QStringLiteral("id")).toString().trimmed();
            }
            if (elemId.isEmpty()) {
                rep.errorCode = QStringLiteral("invalid_input");
                rep.error = QStringLiteral("Patch op '%1' on '%2' requires non-empty id.").arg(op.op, op.section);
                return rep;
            }

            const QString targetKey = QStringLiteral("%1:%2").arg(op.section, elemId);
            const bool isInterfaceReqSection = (op.section == QLatin1String("interface_requests"));
            const QString existingOwner = lookupOwnerForTarget(ownersObj, op.section, elemId);
            if (!isInterfaceReqSection && !isCoordinatorScope(rep.ownerScope)) {
                if (!existingOwner.isEmpty() && (isScopeFrozen(existingOwner, frozenArr) || !scopeAllowsTarget(rep.ownerScope, existingOwner))) {
                    return denyOwnership(targetKey, existingOwner, isScopeFrozen(existingOwner, frozenArr));
                }
            }

            QJsonValue curVal;
            QJsonArray arr;
            if (getNestedValue(docObj, parts, curVal)) {
                if (!curVal.isArray()) {
                    rep.errorCode = QStringLiteral("invalid_input");
                    rep.error = QStringLiteral("Section '%1' is not an array.").arg(op.section);
                    return rep;
                }
                arr = curVal.toArray();
            }

            int foundIdx = -1;
            for (int i = 0; i < arr.size(); ++i) {
                if (arr.at(i).isObject() &&
                    arr.at(i).toObject().value(QStringLiteral("id")).toString().trimmed().compare(elemId, Qt::CaseInsensitive) == 0) {
                    foundIdx = i;
                    break;
                }
            }

            if (isInterfaceReqSection && !isCoordinatorScope(rep.ownerScope)) {
                if (op.op == QLatin1String("remove_by_id")) {
                    const QString reqTo = (foundIdx >= 0)
                        ? normalizeScopePath(arr.at(foundIdx).toObject().value(QStringLiteral("to_scope")).toString())
                        : QString();
                    if (!reqTo.isEmpty() && !scopeAllowsTarget(rep.ownerScope, reqTo)) {
                        return denyOwnership(targetKey, reqTo, false);
                    }
                } else if (op.value.isObject()) {
                    const QJsonObject itemPreview = op.value.toObject();
                    const QString incomingStatus = itemPreview.value(QStringLiteral("status")).toString().trimmed().toLower();
                    const QString effectiveStatus = incomingStatus.isEmpty() ? QStringLiteral("open") : incomingStatus;
                    const QString existingTo = (foundIdx >= 0)
                        ? normalizeScopePath(arr.at(foundIdx).toObject().value(QStringLiteral("to_scope")).toString())
                        : QString();
                    const QString itemTo = normalizeScopePath(itemPreview.value(QStringLiteral("to_scope")).toString());
                    const QString requiredTo = !existingTo.isEmpty() ? existingTo : itemTo;
                    if (foundIdx < 0 && effectiveStatus == QLatin1String("open")) {
                        // Any scope may open a NEW interface request addressed to another (even frozen) scope.
                    } else if (requiredTo.isEmpty() || !scopeAllowsTarget(rep.ownerScope, requiredTo)) {
                        return denyOwnership(targetKey, requiredTo.isEmpty() ? QStringLiteral("coord") : requiredTo, false);
                    }
                }
            }

            if (op.op == QLatin1String("upsert_by_id")) {
                if (!op.value.isObject()) {
                    rep.errorCode = QStringLiteral("invalid_input");
                    rep.error = QStringLiteral("upsert_by_id requires an object value.");
                    return rep;
                }
                QJsonObject itemObj = op.value.toObject();
                if (itemObj.value(QStringLiteral("id")).toString().trimmed().isEmpty()) {
                    itemObj.insert(QStringLiteral("id"), elemId);
                }
                if (isInterfaceReqSection && itemObj.value(QStringLiteral("status")).toString().trimmed().isEmpty()) {
                    itemObj.insert(QStringLiteral("status"), QStringLiteral("open"));
                }
                if (foundIdx >= 0) {
                    arr.replace(foundIdx, itemObj);
                } else {
                    arr.append(itemObj);
                    if (!isInterfaceReqSection && !rep.ownerScope.isEmpty() && !isCoordinatorScope(rep.ownerScope) && existingOwner.isEmpty()) {
                        ownersObj.insert(targetKey, rep.ownerScope);
                    }
                }
            } else {
                if (foundIdx >= 0) {
                    arr.removeAt(foundIdx);
                }
            }

            setNestedValue(docObj, parts, 0, arr, false);
            appendUniqueStr(rep.changedSections, topSection);
            if (op.section != topSection) appendUniqueStr(rep.changedSections, op.section);
            rep.appliedOpsCount++;
            continue;
        }

        if (op.op == QLatin1String("set_field") || op.op == QLatin1String("remove_field")) {
            QStringList fieldParts = parts;
            if (!op.key.isEmpty()) fieldParts.append(op.key);
            const QString targetKey = fieldParts.join(QLatin1Char('.'));
            const QString existingOwner = lookupOwnerForTarget(ownersObj, op.section, op.key);
            if (!isCoordinatorScope(rep.ownerScope)) {
                if (!existingOwner.isEmpty() && (isScopeFrozen(existingOwner, frozenArr) || !scopeAllowsTarget(rep.ownerScope, existingOwner))) {
                    return denyOwnership(targetKey, existingOwner, isScopeFrozen(existingOwner, frozenArr));
                }
            }
            setNestedValue(docObj, fieldParts, 0, op.value, op.op == QLatin1String("remove_field"));
            appendUniqueStr(rep.changedSections, topSection);
            if (op.section != topSection) appendUniqueStr(rep.changedSections, op.section);
            rep.appliedOpsCount++;
            continue;
        }

        rep.errorCode = QStringLiteral("invalid_input");
        rep.error = QStringLiteral("Unsupported patch op: '%1'.").arg(op.op);
        return rep;
    }

    if (!ownersObj.isEmpty() || !frozenArr.isEmpty()) {
        ownerScopesObj.insert(QStringLiteral("owners"), ownersObj);
        if (!frozenArr.isEmpty()) {
            ownerScopesObj.insert(QStringLiteral("frozen"), frozenArr);
        } else {
            ownerScopesObj.remove(QStringLiteral("frozen"));
        }
        docObj.insert(QStringLiteral("owner_scopes"), ownerScopesObj);
    }

    // 3. Re-parse and validate via AiBuildingIr
    AiBuildingIr nextIr;
    QString parseErr;
    if (!AiBuildingIr::fromJson(docObj, nextIr, &parseErr)) {
        rep.errorCode = QStringLiteral("validation_failed");
        rep.error = parseErr.isEmpty() ? QStringLiteral("Patched JSON failed Building IR v1 parse.") : parseErr;
        return rep;
    }

    if (request.validateAfter) {
        const AiIrValidationReport val = nextIr.validate();
        rep.validation = val.toJson();
        if (request.failOnValidationErrors && !val.ok) {
            rep.errorCode = QStringLiteral("validation_failed");
            rep.error = QStringLiteral("Patched twin failed validation with %1 error(s).").arg(val.errors.size());
            return rep;
        }
    }

    // 4. Atomic save (temp -> rename) preserving all raw unknown fields
    const QByteArray outBytes = QJsonDocument(docObj).toJson(QJsonDocument::Indented);
    QString saveErr;
    if (!AiFileBoundaryPolicy::writeFileAtomic(rep.filePath, outBytes, &saveErr)) {
        rep.errorCode = QStringLiteral("save_failed");
        rep.error = saveErr;
        return rep;
    }

    rep.newIrSha256 = nextIr.computeModelSha256();
    rep.revision = journal.lastRevision + 1;

    QJsonArray csArr;
    for (const QString &s : rep.changedSections) csArr.append(s);
    const QJsonObject jRec{
        {QStringLiteral("revision"), rep.revision},
        {QStringLiteral("timestamp_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {QStringLiteral("owner_scope"), rep.ownerScope},
        {QStringLiteral("base_ir_sha256"), rep.currentIrSha256},
        {QStringLiteral("new_ir_sha256"), rep.newIrSha256},
        {QStringLiteral("changed_sections"), csArr},
        {QStringLiteral("ops_count"), rep.appliedOpsCount}
    };
    QString jErr;
    if (!appendPatchJournalLine(rep.journalPath, jRec, &jErr)) {
        rep.hint = jErr;
    }

    rep.ok = true;
    return rep;
}

QJsonObject AiProjectTwinSync::exportInterfaceRequestsJson(const AiBuildingIr &ir)
{
    int openCount = 0;
    int acceptedCount = 0;
    int rejectedCount = 0;
    int resolvedCount = 0;
    QJsonArray reqArr;
    for (const AiInterfaceRequest &r : ir.interfaceRequests) {
        const QString st = r.status.trimmed().toLower();
        if (st == QLatin1String("accepted")) {
            acceptedCount++;
        } else if (st == QLatin1String("rejected")) {
            rejectedCount++;
        } else if (st == QLatin1String("resolved")) {
            resolvedCount++;
        } else {
            openCount++;
        }
        reqArr.append(r.toJson());
    }
    return QJsonObject{
        {QStringLiteral("domain"), ir.effectiveDomain()},
        {QStringLiteral("project_code"), ir.project.code},
        {QStringLiteral("total_count"), ir.interfaceRequests.size()},
        {QStringLiteral("open_count"), openCount},
        {QStringLiteral("accepted_count"), acceptedCount},
        {QStringLiteral("rejected_count"), rejectedCount},
        {QStringLiteral("resolved_count"), resolvedCount},
        {QStringLiteral("requests"), reqArr}
    };
}

QString AiProjectTwinSync::exportInterfaceRequestsMarkdown(const AiBuildingIr &ir)
{
    auto esc = [](QString s) {
        return s.replace(QLatin1Char('|'), QStringLiteral("\\|")).replace(QLatin1Char('\n'), QStringLiteral(" "));
    };
    QStringList lines;
    lines << QStringLiteral("# Interface Requests (%1)").arg(ir.project.code.isEmpty() ? ir.effectiveDomain() : ir.project.code);
    lines << QString();
    lines << QStringLiteral("| ID | From -> To | Kind | Target | Status | Reason | Resolution |");
    lines << QStringLiteral("| --- | --- | --- | --- | --- | --- | --- |");
    for (const AiInterfaceRequest &r : ir.interfaceRequests) {
        lines << QStringLiteral("| %1 | %2 -> %3 | %4 | %5 | %6 | %7 | %8 |")
                     .arg(esc(r.id),
                          esc(r.fromScope),
                          esc(r.toScope),
                          esc(r.kind),
                          esc(r.targetElementId),
                          esc(r.status.isEmpty() ? QStringLiteral("open") : r.status),
                          esc(r.reason),
                          esc(r.resolutionRef));
    }
    if (ir.interfaceRequests.isEmpty()) {
        lines << QStringLiteral("| — | — | — | — | — | No requests | — |");
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}
