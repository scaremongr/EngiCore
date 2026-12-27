#include "AiAciRecoveryAdvisor.h"

#include "AiOoxmlArchive.h"
#include "runtime/AiProjectSemanticGraph.h"

#include <QDir>
#include <QDirIterator>
#include <QDomDocument>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <vector>

namespace {

int levenshtein(const QString &a, const QString &b)
{
    const int n = a.size();
    const int m = b.size();
    if (n == 0) return m;
    if (m == 0) return n;
    std::vector<int> prev(static_cast<size_t>(m + 1)), cur(static_cast<size_t>(m + 1));
    for (int j = 0; j <= m; ++j) prev[static_cast<size_t>(j)] = j;
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[static_cast<size_t>(j)] = std::min({
                prev[static_cast<size_t>(j)] + 1,
                cur[static_cast<size_t>(j - 1)] + 1,
                prev[static_cast<size_t>(j - 1)] + cost
            });
        }
        prev.swap(cur);
    }
    return prev[static_cast<size_t>(m)];
}

double similarityScore(const QString &query, const QString &candidate)
{
    const QString qa = AiProjectSemanticGraph::normalizeEngineeringKey(query);
    const QString ca = AiProjectSemanticGraph::normalizeEngineeringKey(candidate);
    if (qa.isEmpty() || ca.isEmpty()) return 0.0;
    if (qa == ca) return 1.0;
    double bonus = 0.0;
    if (ca.startsWith(qa) || qa.startsWith(ca)) bonus += 0.35;
    else if (ca.contains(qa) || qa.contains(ca)) bonus += 0.25;
    const int dist = levenshtein(qa, ca);
    const int maxLen = std::max<int>(1, std::max(qa.size(), ca.size()));
    const double levSim = 1.0 - static_cast<double>(dist) / static_cast<double>(maxLen);
    return std::clamp(levSim + bonus, 0.0, 1.0);
}

QStringList readXlsxSheetNamesFast(const QString &xlsxPath, const QString &graphDbPath)
{
    QStringList sheets;
    // 1. Try cached project graph first (< 1ms)
    if (!graphDbPath.isEmpty() && QFileInfo::exists(graphDbPath)) {
        AiProjectSemanticGraph g(graphDbPath);
        const QString dk = AiProjectSemanticGraph::canonicalDocKeyForFile(xlsxPath);
        for (const auto &e : g.entitiesForDocument(dk)) {
            if (e.entityKind == QLatin1String("sheet") && !e.rawKey.isEmpty() && !sheets.contains(e.rawKey)) {
                sheets.append(e.rawKey);
            }
        }
        if (!sheets.isEmpty()) return sheets;
    }

    // 2. Lightweight ZIP read of ONLY xl/workbook.xml (< 2ms, zero row parsing)
    if (QFileInfo::exists(xlsxPath)) {
        AiOoxmlArchive arc;
        QByteArray wbXml;
        if (arc.open(xlsxPath) && arc.readPart(QStringLiteral("xl/workbook.xml"), wbXml) && !wbXml.isEmpty()) {
            QDomDocument dom;
            if (dom.setContent(wbXml)) {
                const QDomNodeList nodes = dom.elementsByTagName(QStringLiteral("sheet"));
                for (int i = 0; i < nodes.size(); ++i) {
                    const QString name = nodes.at(i).toElement().attribute(QStringLiteral("name")).trimmed();
                    if (!name.isEmpty() && !sheets.contains(name)) {
                        sheets.append(name);
                    }
                }
            }
        }
    }
    return sheets;
}

QString firstArgString(const QJsonObject &args, const QStringList &keys, QString *matchedKeyOut = nullptr)
{
    for (const QString &k : keys) {
        const QString v = args.value(k).toString().trimmed();
        if (!v.isEmpty()) {
            if (matchedKeyOut) *matchedKeyOut = k;
            return v;
        }
    }
    return {};
}

QString quoteList(const QStringList &items, int maxItems = 6)
{
    QStringList parts;
    const int n = std::min<int>(items.size(), maxItems);
    for (int i = 0; i < n; ++i) {
        parts << QStringLiteral("'%1'").arg(items[i]);
    }
    return QStringLiteral("[%1]").arg(parts.join(QStringLiteral(", ")));
}

bool looksLikeZeroMatch(const QString &toolName, const QJsonObject &args, const QJsonObject &res)
{
    if (!res.value(QStringLiteral("ok")).toBool()) return true;
    const QJsonObject payload = res.value(QStringLiteral("result")).toObject();
    if (payload.isEmpty()) return false;

    if (toolName == QLatin1String("query_project_graph")) {
        if (payload.contains(QStringLiteral("hits_count")) && payload.value(QStringLiteral("hits_count")).toInt() == 0) {
            return true;
        }
        if (payload.contains(QStringLiteral("affected_documents_count")) &&
            payload.value(QStringLiteral("affected_documents_count")).toInt() == 0) {
            return true;
        }
    }
    if (toolName == QLatin1String("inspect_dwg") || toolName == QLatin1String("query_dwg_spatial")) {
        const bool hasLayerArg = !args.value(QStringLiteral("layer")).toString().trimmed().isEmpty() ||
                                 !args.value(QStringLiteral("layers")).toArray().isEmpty();
        if (hasLayerArg) {
            const int texts = payload.value(QStringLiteral("texts")).toArray().size();
            const int inserts = payload.value(QStringLiteral("block_inserts")).toArray().size();
            const int ents = payload.value(QStringLiteral("entities")).toArray().size();
            if (texts == 0 && inserts == 0 && ents == 0) {
                return true;
            }
        }
    }
    if (payload.contains(QStringLiteral("total_matched")) && payload.value(QStringLiteral("total_matched")).toInt() == 0) {
        return true;
    }
    return false;
}

} // namespace

QJsonObject AiAciRecoveryAdvice::toJson() const
{
    QJsonArray candArr;
    for (const QString &c : candidates) candArr.append(c);
    return QJsonObject{
        {QStringLiteral("has_advice"), hasAdvice},
        {QStringLiteral("failure_kind"), failureKind},
        {QStringLiteral("recovery_hint"), recoveryHint},
        {QStringLiteral("suggested_fix_args"), suggestedFixArgs},
        {QStringLiteral("candidates"), candArr},
        {QStringLiteral("elapsed_ms"), elapsedMs}
    };
}

AiAciRecoveryAdvice AiAciRecoveryAdvisor::advise(const QString &toolName,
                                                 const QJsonObject &arguments,
                                                 const QJsonObject &toolResult,
                                                 const QString &workspaceDir,
                                                 const QString &graphDbPath)
{
    QElapsedTimer timer;
    timer.start();

    AiAciRecoveryAdvice adv;
    const bool ok = toolResult.value(QStringLiteral("ok")).toBool();
    const bool zeroMatch = looksLikeZeroMatch(toolName, arguments, toolResult);
    if (ok && !zeroMatch) {
        adv.elapsedMs = timer.elapsed();
        return adv;
    }

    const QString errText = toolResult.value(QStringLiteral("error")).toString();
    const QString errLower = errText.toLower();
    const QJsonObject payload = toolResult.value(QStringLiteral("result")).toObject();

    // ── 1. Missing Excel sheet ─────────────────────────────────────────────
    QString sheetArgKey;
    QString requestedSheet = firstArgString(arguments, {QStringLiteral("sheet"), QStringLiteral("sheet_name")}, &sheetArgKey);
    if (requestedSheet.isEmpty() && arguments.value(QStringLiteral("edit_cells")).isArray()) {
        const QJsonArray ec = arguments.value(QStringLiteral("edit_cells")).toArray();
        if (!ec.isEmpty()) {
            requestedSheet = ec.first().toObject().value(QStringLiteral("sheet")).toString().trimmed();
            sheetArgKey = QStringLiteral("sheet");
        }
    }
    QString fileArgKey;
    const QString filePath = firstArgString(
        arguments,
        {QStringLiteral("file_path"), QStringLiteral("input_path"), QStringLiteral("file_path_old"),
         QStringLiteral("file_path_new"), QStringLiteral("compare_with_path")},
        &fileArgKey);

    const bool sheetError = !requestedSheet.isEmpty() &&
        (!ok || errLower.contains(QStringLiteral("лист")) || errLower.contains(QStringLiteral("sheet")));
    if (sheetError && !filePath.isEmpty() && filePath.endsWith(QStringLiteral(".xlsx"), Qt::CaseInsensitive) &&
        QFileInfo::exists(filePath)) {
        const QStringList sheets = readXlsxSheetNamesFast(filePath, graphDbPath);
        if (!sheets.isEmpty() && !sheets.contains(requestedSheet, Qt::CaseInsensitive)) {
            QString best = sheets.first();
            double bestScore = -1.0;
            for (const QString &s : sheets) {
                const double sc = similarityScore(requestedSheet, s);
                if (sc > bestScore) {
                    bestScore = sc;
                    best = s;
                }
            }
            adv.hasAdvice = true;
            adv.failureKind = QStringLiteral("sheet_not_found");
            adv.candidates = sheets;
            adv.suggestedFixArgs.insert(sheetArgKey.isEmpty() ? QStringLiteral("sheet") : sheetArgKey, best);
            adv.recoveryHint = QStringLiteral("Лист '%1' не найден в %2; доступные листы: %3. Повторите вызов с %4='%5'.")
                                   .arg(requestedSheet,
                                        QFileInfo(filePath).fileName(),
                                        quoteList(sheets),
                                        sheetArgKey.isEmpty() ? QStringLiteral("sheet") : sheetArgKey,
                                        best);
            adv.elapsedMs = timer.elapsed();
            return adv;
        }
    }

    // ── 2. Empty or missing DWG/DXF layer ──────────────────────────────────
    QString layerArgKey;
    QString requestedLayer = firstArgString(arguments, {QStringLiteral("layer")}, &layerArgKey);
    if (requestedLayer.isEmpty() && arguments.value(QStringLiteral("layers")).isArray()) {
        const QJsonArray la = arguments.value(QStringLiteral("layers")).toArray();
        if (!la.isEmpty()) {
            requestedLayer = la.first().toString().trimmed();
            layerArgKey = QStringLiteral("layers");
        }
    }
    if (!requestedLayer.isEmpty() && (zeroMatch || errLower.contains(QStringLiteral("слой")) || errLower.contains(QStringLiteral("layer")))) {
        struct LayerInfo {
            QString name;
            int count = 0;
            double score = 0.0;
        };
        QList<LayerInfo> layers;
        // Prefer layers returned directly in payload (0 ms!)
        const QJsonArray resLayers = payload.value(QStringLiteral("layers")).toArray();
        for (const QJsonValue &lv : resLayers) {
            const QJsonObject lo = lv.toObject();
            const QString nm = lo.value(QStringLiteral("name")).toString().trimmed();
            const int cnt = lo.value(QStringLiteral("entity_count")).toInt(0);
            if (!nm.isEmpty() && nm.compare(requestedLayer, Qt::CaseInsensitive) != 0) {
                layers.append(LayerInfo{nm, cnt, similarityScore(requestedLayer, nm)});
            }
        }
        // Fallback: cached project graph layers for this file
        if (layers.isEmpty() && !graphDbPath.isEmpty() && QFileInfo::exists(graphDbPath) && !filePath.isEmpty()) {
            AiProjectSemanticGraph g(graphDbPath);
            for (const auto &e : g.entitiesForDocument(AiProjectSemanticGraph::canonicalDocKeyForFile(filePath))) {
                if (e.entityKind == QLatin1String("layer") &&
                    e.rawKey.compare(requestedLayer, Qt::CaseInsensitive) != 0) {
                    const int cnt = e.extra.value(QStringLiteral("entity_count")).toInt(1);
                    layers.append(LayerInfo{e.rawKey, cnt, similarityScore(requestedLayer, e.rawKey)});
                }
            }
        }
        // Prefer non-empty layers ranked by similarity then entity count
        std::sort(layers.begin(), layers.end(), [](const LayerInfo &a, const LayerInfo &b) {
            const bool aNonEmpty = a.count > 0;
            const bool bNonEmpty = b.count > 0;
            if (aNonEmpty != bNonEmpty) return aNonEmpty > bNonEmpty;
            if (std::abs(a.score - b.score) > 0.05) return a.score > b.score;
            return a.count > b.count;
        });

        QStringList topFormatted;
        for (int i = 0; i < std::min<int>(layers.size(), 5); ++i) {
            if (layers[i].count == 0 && !topFormatted.isEmpty()) break;
            adv.candidates.append(layers[i].name);
            topFormatted << QStringLiteral("'%1' (%2 объектов)").arg(layers[i].name).arg(layers[i].count);
        }
        if (!adv.candidates.isEmpty()) {
            const QString best = adv.candidates.first();
            adv.hasAdvice = true;
            adv.failureKind = QStringLiteral("layer_empty_or_not_found");
            if (layerArgKey == QLatin1String("layers")) {
                adv.suggestedFixArgs.insert(QStringLiteral("layers"), QJsonArray{best});
            } else {
                adv.suggestedFixArgs.insert(QStringLiteral("layer"), best);
            }
            adv.recoveryHint = QStringLiteral("Слой '%1' пуст или не найден; близкие непустые слои в файле: [%2]. Повторите вызов с %3='%4'.")
                                   .arg(requestedLayer,
                                        topFormatted.join(QStringLiteral(", ")),
                                        layerArgKey.isEmpty() ? QStringLiteral("layer") : layerArgKey,
                                        best);
            adv.elapsedMs = timer.elapsed();
            return adv;
        }
    }

    // ── 3. Missing file_path -> suggest closest real file ──────────────────
    if (!ok && !filePath.isEmpty() && !QFileInfo::exists(filePath)) {
        const QFileInfo reqFi(filePath);
        const QString reqName = reqFi.fileName();
        QStringList searchDirs;
        if (!reqFi.absolutePath().isEmpty() && QFileInfo(reqFi.absolutePath()).isDir()) {
            searchDirs.append(reqFi.absolutePath());
        }
        if (!workspaceDir.isEmpty() && QFileInfo(workspaceDir).isDir() && !searchDirs.contains(workspaceDir)) {
            searchDirs.append(workspaceDir);
        }

        struct FileCand {
            QString path;
            double score = 0.0;
        };
        QList<FileCand> cands;
        QSet<QString> seen;

        // Check cached graph docs first
        if (!graphDbPath.isEmpty() && QFileInfo::exists(graphDbPath)) {
            AiProjectSemanticGraph g(graphDbPath);
            for (const auto &d : g.listDocuments()) {
                if (d.filePath.isEmpty() || seen.contains(d.filePath)) continue;
                seen.insert(d.filePath);
                cands.append(FileCand{d.filePath, similarityScore(reqName, QFileInfo(d.filePath).fileName())});
            }
        }
        // Check sibling/workspace directory (bounded to 120 entries for <5ms speed)
        for (const QString &sd : searchDirs) {
            QDir dir(sd);
            const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::Readable, QDir::Name);
            int scanned = 0;
            for (const QFileInfo &efi : entries) {
                if (++scanned > 120) break;
                const QString ap = efi.absoluteFilePath();
                if (seen.contains(ap)) continue;
                seen.insert(ap);
                cands.append(FileCand{ap, similarityScore(reqName, efi.fileName())});
            }
        }

        std::sort(cands.begin(), cands.end(), [](const FileCand &a, const FileCand &b) {
            return a.score > b.score;
        });

        if (!cands.isEmpty() && cands.first().score >= 0.35) {
            const QString bestPath = cands.first().path;
            for (int i = 0; i < std::min<int>(cands.size(), 4); ++i) {
                adv.candidates.append(cands[i].path);
            }
            adv.hasAdvice = true;
            adv.failureKind = QStringLiteral("file_not_found");
            adv.suggestedFixArgs.insert(fileArgKey.isEmpty() ? QStringLiteral("file_path") : fileArgKey, bestPath);
            QStringList baseNames;
            for (const QString &p : adv.candidates) baseNames << QFileInfo(p).fileName();
            adv.recoveryHint = QStringLiteral("Файл '%1' не найден; ближайшие реальные файлы: %2. Повторите вызов с %3='%4'.")
                                   .arg(reqName,
                                        quoteList(baseNames),
                                        fileArgKey.isEmpty() ? QStringLiteral("file_path") : fileArgKey,
                                        bestPath);
            adv.elapsedMs = timer.elapsed();
            return adv;
        }
    }

    // ── 4. Missing DWG handle -> suggest real handles from graph ───────────
    const bool hasHandleArg = !arguments.value(QStringLiteral("handle")).toString().trimmed().isEmpty() ||
                              !arguments.value(QStringLiteral("handles")).toArray().isEmpty();
    if (!ok && (hasHandleArg || errLower.contains(QStringLiteral("handle"))) &&
        !graphDbPath.isEmpty() && QFileInfo::exists(graphDbPath) && !filePath.isEmpty()) {
        AiProjectSemanticGraph g(graphDbPath);
        const auto ents = g.entitiesForDocument(AiProjectSemanticGraph::canonicalDocKeyForFile(filePath));
        QStringList handles;
        for (const auto &e : ents) {
            if (!e.locator.dwgHandle.isEmpty() && !handles.contains(e.locator.dwgHandle)) {
                handles.append(e.locator.dwgHandle);
                if (handles.size() >= 6) break;
            }
        }
        if (!handles.isEmpty()) {
            adv.hasAdvice = true;
            adv.failureKind = QStringLiteral("handle_not_found");
            adv.candidates = handles;
            if (arguments.contains(QStringLiteral("handles"))) {
                adv.suggestedFixArgs.insert(QStringLiteral("handles"), QJsonArray{handles.first()});
            } else {
                adv.suggestedFixArgs.insert(QStringLiteral("handle"), handles.first());
            }
            adv.recoveryHint = QStringLiteral("Указанный DWG handle не найден в %1; доступные реальные handle: %2.")
                                   .arg(QFileInfo(filePath).fileName(), quoteList(handles));
            adv.elapsedMs = timer.elapsed();
            return adv;
        }
    }

    // ── 5. Zero-hit entity / mark search -> suggest closest keys in graph ──
    const QString queryStr = firstArgString(arguments, {QStringLiteral("query"), QStringLiteral("target")});
    if (zeroMatch && !queryStr.isEmpty() && !graphDbPath.isEmpty() && QFileInfo::exists(graphDbPath)) {
        AiProjectSemanticGraph g(graphDbPath);
        struct KeyCand {
            QString raw;
            double score = 0.0;
        };
        QHash<QString, KeyCand> byNorm;
        for (const auto &d : g.listDocuments()) {
            for (const auto &e : g.entitiesForDocument(d.docKey)) {
                if (e.entityKind != QLatin1String("equipment_mark") &&
                    e.entityKind != QLatin1String("spec_item") &&
                    e.entityKind != QLatin1String("eskd_code") &&
                    e.entityKind != QLatin1String("doc_code") &&
                    e.entityKind != QLatin1String("axis")) {
                    continue;
                }
                if (e.rawKey.isEmpty() || byNorm.contains(e.normalizedKey)) continue;
                const double sc = similarityScore(queryStr, e.rawKey);
                if (sc >= 0.35) {
                    byNorm.insert(e.normalizedKey, KeyCand{e.rawKey, sc});
                }
            }
        }
        QList<KeyCand> ranked = byNorm.values();
        std::sort(ranked.begin(), ranked.end(), [](const KeyCand &a, const KeyCand &b) {
            return a.score > b.score;
        });
        if (!ranked.isEmpty()) {
            for (int i = 0; i < std::min<int>(ranked.size(), 5); ++i) {
                adv.candidates.append(ranked[i].raw);
            }
            adv.hasAdvice = true;
            adv.failureKind = QStringLiteral("entity_not_found");
            adv.suggestedFixArgs.insert(QStringLiteral("query"), ranked.first().raw);
            adv.recoveryHint = QStringLiteral("По запросу '%1' найдено 0 совпадений; близкие марки/шифры в графе проекта: %2. Повторите с query='%3'.")
                                   .arg(queryStr, quoteList(adv.candidates), ranked.first().raw);
            adv.elapsedMs = timer.elapsed();
            return adv;
        }
    }

    // ── 6. Invalid cell range or scale format ──────────────────────────────
    QString scaleKey;
    const QString scaleVal = firstArgString(arguments, {QStringLiteral("scale"), QStringLiteral("drawing_scale")}, &scaleKey);
    if (!ok && !scaleVal.isEmpty() && (errLower.contains(QStringLiteral("scale")) || errLower.contains(QStringLiteral("масштаб")))) {
        static const QRegularExpression numRe(QStringLiteral("^(\\d{1,5})$"));
        const auto m = numRe.match(scaleVal);
        if (m.hasMatch()) {
            const QString fixed = QStringLiteral("1:%1").arg(m.captured(1));
            adv.hasAdvice = true;
            adv.failureKind = QStringLiteral("invalid_scale");
            adv.candidates = {fixed};
            adv.suggestedFixArgs.insert(scaleKey, fixed);
            adv.recoveryHint = QStringLiteral("Неверный формат масштаба '%1'; используйте '%2'.").arg(scaleVal, fixed);
            adv.elapsedMs = timer.elapsed();
            return adv;
        }
    }

    QString rangeKey;
    const QString rangeVal = firstArgString(arguments, {QStringLiteral("range"), QStringLiteral("cell")}, &rangeKey);
    if (!ok && !rangeVal.isEmpty() && (errLower.contains(QStringLiteral("range")) || errLower.contains(QStringLiteral("диапазон")) || errLower.contains(QStringLiteral("cell")))) {
        static const QRegularExpression revCellRe(QStringLiteral("^(\\d+)([A-Za-z]+)$"));
        const auto m = revCellRe.match(rangeVal);
        if (m.hasMatch()) {
            const QString fixed = m.captured(2).toUpper() + m.captured(1);
            adv.hasAdvice = true;
            adv.failureKind = QStringLiteral("invalid_cell_range");
            adv.candidates = {fixed};
            adv.suggestedFixArgs.insert(rangeKey, fixed);
            adv.recoveryHint = QStringLiteral("Неверный адрес ячейки '%1'; используйте A1-формат '%2'.").arg(rangeVal, fixed);
            adv.elapsedMs = timer.elapsed();
            return adv;
        }
    }

    adv.elapsedMs = timer.elapsed();
    return adv;
}

QJsonObject AiAciRecoveryAdvisor::enrichToolResultIfNeeded(const QString &toolName,
                                                           const QJsonObject &arguments,
                                                           const QJsonObject &toolResult,
                                                           const QString &workspaceDir,
                                                           const QString &graphDbPath)
{
    if (toolResult.contains(QStringLiteral("recovery_hint"))) {
        return toolResult;
    }
    const AiAciRecoveryAdvice adv = advise(toolName, arguments, toolResult, workspaceDir, graphDbPath);
    if (!adv.hasAdvice) {
        return toolResult;
    }
    QJsonObject enriched = toolResult;
    enriched.insert(QStringLiteral("recovery_hint"), adv.recoveryHint);
    if (!adv.suggestedFixArgs.isEmpty()) {
        enriched.insert(QStringLiteral("suggested_fix_args"), adv.suggestedFixArgs);
    }
    enriched.insert(QStringLiteral("recovery_failure_kind"), adv.failureKind);
    return enriched;
}
