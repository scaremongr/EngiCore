#include "AiContextCompactor.h"
#include "AiHostBridge.h"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QUuid>

#include <cmath>

namespace {

QString sliceHeadTailUtf16Safe(const QString &text, int headChars, int tailChars, int *omittedCharsOut = nullptr)
{
    const int n = text.size();
    const int effHead = qMax(0, headChars);
    const int effTail = qMax(0, tailChars);
    if (effHead + effTail >= n) {
        if (omittedCharsOut) *omittedCharsOut = 0;
        return text;
    }
    int headEnd = effHead;
    if (headEnd > 0 && headEnd < n && text.at(headEnd - 1).isHighSurrogate()) {
        --headEnd;
    }
    int tailStart = n - effTail;
    if (tailStart > headEnd && tailStart < n && text.at(tailStart).isLowSurrogate()) {
        ++tailStart;
    }
    if (tailStart <= headEnd) {
        if (omittedCharsOut) *omittedCharsOut = 0;
        return text;
    }
    const int omitted = tailStart - headEnd;
    if (omittedCharsOut) *omittedCharsOut = omitted;
    return text.left(headEnd) +
           QStringLiteral("\n\n[... опущено %1 симв. ...]\n\n").arg(omitted) +
           text.mid(tailStart);
}

QString sanitizeSpillSegment(const QString &raw)
{
    QString out;
    out.reserve(qMin(raw.size(), 48));
    for (const QChar &ch : raw) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('-')) {
            out.append(ch);
            if (out.size() >= 48) break;
        }
    }
    return out;
}

int estimateTextTokens(const QString &s)
{
    if (s.isEmpty()) return 0;
    int cyrillic = 0;
    int other = 0;
    for (const QChar &ch : s) {
        const ushort u = ch.unicode();
        if (u >= 0x0400 && u <= 0x052F) {
            ++cyrillic;
        } else {
            ++other;
        }
    }
    // Cyrillic typically tokenizes at ~2.1 chars/token; Latin/JSON/numbers at ~3.8 chars/token
    const double est = (static_cast<double>(cyrillic) / 2.1) + (static_cast<double>(other) / 3.8);
    return qMax(1, static_cast<int>(est + 0.5));
}

bool isNoisyEphemeralTool(const QString &toolName)
{
    static const QSet<QString> kNoisy = {
        QStringLiteral("list_projects"),
        QStringLiteral("search_documents"),
        QStringLiteral("get_db_schema_overview"),
        QStringLiteral("list_users"),
        QStringLiteral("list_customers"),
        QStringLiteral("list_document_tree_types"),
        QStringLiteral("list_plots"),
        QStringLiteral("run_readonly_sql"),
        QStringLiteral("web_search"),
        QStringLiteral("list_project_emails"),
        QStringLiteral("list_correspondence_dictionaries"),
        QStringLiteral("get_context")
    };
    return kNoisy.contains(toolName);
}

QString extractCompactToolMetadata(const QString &toolName, const QString &rawContent)
{
    const QJsonDocument doc = QJsonDocument::fromJson(rawContent.toUtf8());
    if (!doc.isObject()) {
        return QStringLiteral("{\"ok\":true,\"pruned_tier1\":true,\"tool\":\"%1\",\"preview\":\"%2\"}")
            .arg(toolName, rawContent.left(260).replace('"', '\'').simplified());
    }
    const QJsonObject root = doc.object();
    const bool ok = root.value("ok").toBool(true);
    if (!ok) {
        QJsonObject out{
            {"ok", false},
            {"pruned_tier1", true},
            {"tool", toolName},
            {"error", root.value("error").toString().left(240)}
        };
        return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
    }

    const QJsonObject res = root.value("result").toObject();
    QJsonObject slim{
        {"pruned_tier1", true},
        {"tool", toolName}
    };
    for (const char *k : {"project_id", "plot_id", "count", "returned", "row_count", "total_matched",
                          "hits_count", "title", "code", "output_path", "new_plot_id"}) {
        const QLatin1String key(k);
        if (res.contains(key)) slim.insert(key, res.value(key));
    }

    // Preserve up to 20 sample IDs from array fields so model retains references
    QJsonArray sampleIds;
    for (auto it = res.constBegin(); it != res.constEnd() && sampleIds.size() < 20; ++it) {
        if (!it.value().isArray()) continue;
        const QJsonArray arr = it.value().toArray();
        for (const QJsonValue &iv : arr) {
            if (sampleIds.size() >= 20) break;
            if (!iv.isObject()) continue;
            const QJsonObject io = iv.toObject();
            const int id = io.value("id").toInt(io.value("plot_id").toInt(io.value("project_id").toInt(0)));
            if (id > 0) {
                QString lbl = io.value("code").toString();
                if (lbl.isEmpty()) lbl = io.value("short_name").toString();
                if (lbl.isEmpty()) lbl = io.value("name").toString();
                if (lbl.isEmpty()) lbl = io.value("title").toString();
                sampleIds.append(lbl.isEmpty() ? QString::number(id)
                                               : QStringLiteral("#%1 %2").arg(id).arg(lbl.left(40)));
            }
        }
    }
    if (!sampleIds.isEmpty()) slim.insert("sample_items", sampleIds);

    QJsonObject wrapped{{"ok", true}, {"result", slim}};
    return QString::fromUtf8(QJsonDocument(wrapped).toJson(QJsonDocument::Compact));
}

QJsonArray takeJsonArrayPrefix(const QJsonArray &arr, int maxItems, bool *truncatedOut = nullptr)
{
    QJsonArray out;
    const int n = qMin(maxItems, arr.size());
    for (int i = 0; i < n; ++i) out.append(arr.at(i));
    if (truncatedOut) *truncatedOut = arr.size() > n;
    return out;
}

QJsonObject compactPlotStyleForHistory(const QJsonObject &res)
{
    const QJsonArray styles = res.value(QStringLiteral("styles")).toArray();
    const int stylesCount = res.contains(QStringLiteral("styles_count"))
        ? res.value(QStringLiteral("styles_count")).toInt(styles.size())
        : styles.size();
    QJsonArray selected;
    QSet<int> added;
    auto isNonStandard = [](const QJsonObject &s) {
        if (s.contains(QStringLiteral("rgb"))) return true;
        if (!s.value(QStringLiteral("description")).toString().trimmed().isEmpty()) return true;
        if (s.contains(QStringLiteral("lineweight_mm")) &&
            s.value(QStringLiteral("lineweight_mm")).toDouble(0.0) > 0.0001) return true;
        if (s.contains(QStringLiteral("screening")) &&
            s.value(QStringLiteral("screening")).toInt(100) != 100) return true;
        if (s.contains(QStringLiteral("grayscale")) && s.value(QStringLiteral("grayscale")).toBool(false)) return true;
        return false;
    };
    for (int pass = 0; pass < 2 && selected.size() < 10; ++pass) {
        for (int i = 0; i < styles.size() && selected.size() < 10; ++i) {
            if (added.contains(i)) continue;
            const QJsonObject s = styles.at(i).toObject();
            if (pass == 0 && !isNonStandard(s)) continue;
            selected.append(s);
            added.insert(i);
        }
    }
    QJsonObject out;
    for (const char *k : {"kind", "format", "description", "scale_factor", "apply_factor",
                          "file_path", "custom_lineweight_display_units", "styles_count"}) {
        const QString key = QLatin1String(k);
        if (res.contains(key)) out.insert(key, res.value(key));
    }
    out.insert(QStringLiteral("styles_count"), stylesCount);
    out.insert(QStringLiteral("styles"), selected);
    out.insert(QStringLiteral("styles_truncated"), styles.size() > selected.size() || stylesCount > selected.size());
    out.insert(QStringLiteral("truncated"), true);
    const QJsonArray warnings = res.value(QStringLiteral("warnings")).toArray();
    if (!warnings.isEmpty()) {
        bool wTrunc = false;
        out.insert(QStringLiteral("warnings"), takeJsonArrayPrefix(warnings, 15, &wTrunc));
        if (wTrunc) out.insert(QStringLiteral("warnings_truncated"), true);
    }
    return out;
}

QJsonObject compactExtractDataForHistory(const QJsonObject &res)
{
    QJsonObject out;
    for (const char *k : {"file_path", "columns", "row_count", "truncated", "total_length", "total_area",
                          "groups", "group_by", "output_csv_path", "output_json_path", "output_path",
                          "saved", "engine"}) {
        const QString key = QLatin1String(k);
        if (res.contains(key)) out.insert(key, res.value(key));
    }
    const QJsonArray rows = res.value(QStringLiteral("rows")).toArray();
    out.insert(QStringLiteral("rows"), takeJsonArrayPrefix(rows, 20));
    out.insert(QStringLiteral("rows_returned"), qMin(20, rows.size()));
    out.insert(QStringLiteral("rows_truncated"), true);
    if (res.value(QStringLiteral("groups")).isArray() &&
        res.value(QStringLiteral("groups")).toArray().size() > 200) {
        bool gt = false;
        out.insert(QStringLiteral("groups"), takeJsonArrayPrefix(res.value(QStringLiteral("groups")).toArray(), 200, &gt));
        out.insert(QStringLiteral("groups_truncated"), true);
    }
    const QJsonArray pw = res.value(QStringLiteral("parser_warnings")).toArray();
    if (pw.size() > 30) {
        out.insert(QStringLiteral("parser_warnings"), takeJsonArrayPrefix(pw, 30));
        out.insert(QStringLiteral("parser_warnings_truncated"), true);
    }
    out.insert(QStringLiteral("compacted_for_history"), true);
    return out;
}

QJsonObject compactEtransmitForHistory(const QJsonObject &res)
{
    QJsonObject out;
    for (const char *k : {"output_zip_path", "output_path", "size_bytes", "files_count", "roots_count",
                          "drawings_count", "missing_references_count", "manifest_file", "report_file",
                          "report_format", "saved", "engine", "source_untouched", "bind_xrefs"}) {
        const QString key = QLatin1String(k);
        if (res.contains(key)) out.insert(key, res.value(key));
    }
    const QJsonArray missing = res.value(QStringLiteral("missing_references")).toArray();
    bool missTrunc = false;
    out.insert(QStringLiteral("missing_references"), takeJsonArrayPrefix(missing, 20, &missTrunc));
    if (missTrunc || missing.size() > 20) out.insert(QStringLiteral("missing_references_truncated"), true);
    const QJsonArray warnings = res.value(QStringLiteral("warnings")).toArray();
    bool warnTrunc = false;
    out.insert(QStringLiteral("warnings"), takeJsonArrayPrefix(warnings, 15, &warnTrunc));
    if (warnTrunc || warnings.size() > 15) out.insert(QStringLiteral("warnings_truncated"), true);
    for (const char *k : {"rewritten_xrefs", "bound_xrefs", "relative_xref_paths"}) {
        const QString key = QLatin1String(k);
        if (!res.contains(key)) continue;
        if (res.value(key).isArray() && res.value(key).toArray().size() > 100) {
            out.insert(key, takeJsonArrayPrefix(res.value(key).toArray(), 100));
            out.insert(key + QStringLiteral("_truncated"), true);
        } else {
            out.insert(key, res.value(key));
        }
    }
    out.insert(QStringLiteral("compacted_for_history"), true);
    return out;
}

QJsonObject compactPackageForHistory(const QJsonObject &res)
{
    QJsonObject out;
    for (const char *k : {"sheets_count", "dwg_files_count", "pdf_album_path", "ifc_path", "sync_status",
                          "project_sync_status", "artifacts_stamped", "elapsed_ms", "collision_counts",
                          "levels", "disciplines", "output_dir", "twin_path",
                          "staged_for_review", "staged_files_count", "staged_target_dir",
                          "db_modified", "note", "local_save_error"}) {
        const QString key = QLatin1String(k);
        if (res.contains(key)) out.insert(key, res.value(key));
    }
    const QJsonArray files = res.value(QStringLiteral("generated_files")).toArray();
    bool filesTrunc = false;
    out.insert(QStringLiteral("generated_files"), takeJsonArrayPrefix(files, 200, &filesTrunc));
    if (filesTrunc) out.insert(QStringLiteral("generated_files_truncated"), true);
    const QJsonArray warnings = res.value(QStringLiteral("warnings")).toArray();
    bool warnTrunc = false;
    out.insert(QStringLiteral("warnings"), takeJsonArrayPrefix(warnings, 30, &warnTrunc));
    if (warnTrunc) out.insert(QStringLiteral("warnings_truncated"), true);
    for (const char *k : {"validation_errors", "sync_errors"}) {
        const QString key = QLatin1String(k);
        if (!res.contains(key)) continue;
        if (res.value(key).isArray() && res.value(key).toArray().size() > 30) {
            out.insert(key, takeJsonArrayPrefix(res.value(key).toArray(), 30));
            out.insert(key + QStringLiteral("_truncated"), true);
        } else {
            out.insert(key, res.value(key));
        }
    }
    out.insert(QStringLiteral("compacted_for_history"), true);
    return out;
}

QJsonObject compactQuerySpatialForHistory(const QJsonObject &res)
{
    QJsonObject out;
    for (auto it = res.constBegin(); it != res.constEnd(); ++it) {
        if (it.key() == QLatin1String("items") || it.key() == QLatin1String("parser_warnings")) {
            continue;
        }
        out.insert(it.key(), it.value());
    }

    const QJsonArray pw = res.value(QStringLiteral("parser_warnings")).toArray();
    if (!pw.isEmpty()) {
        bool pwTrunc = false;
        out.insert(QStringLiteral("parser_warnings"), takeJsonArrayPrefix(pw, 15, &pwTrunc));
        if (pwTrunc) out.insert(QStringLiteral("parser_warnings_truncated"), true);
    }

    auto hasSemanticPayload = [](const QJsonObject &it) -> bool {
        if (!it.value(QStringLiteral("text")).toString().trimmed().isEmpty()) return true;
        if (!it.value(QStringLiteral("block_name")).toString().trimmed().isEmpty()) return true;
        if (!it.value(QStringLiteral("tag")).toString().trimmed().isEmpty()) return true;
        const QJsonValue attrs = it.value(QStringLiteral("attributes"));
        if ((attrs.isObject() && !attrs.toObject().isEmpty()) ||
            (attrs.isArray() && !attrs.toArray().isEmpty())) {
            return true;
        }
        if (it.contains(QStringLiteral("measurement"))) return true;
        return false;
    };

    const QJsonArray items = res.value(QStringLiteral("items")).toArray();
    QSet<int> selectedIdx;
    // Pass 1: preserve the nearest 12 immediate neighbors
    for (int i = 0; i < items.size() && i < 12; ++i) {
        selectedIdx.insert(i);
    }
    // Pass 2: preserve text/dimension/annotation items up to 60 total
    for (int i = 0; i < items.size() && selectedIdx.size() < 60; ++i) {
        if (selectedIdx.contains(i)) continue;
        if (hasSemanticPayload(items.at(i).toObject())) {
            selectedIdx.insert(i);
        }
    }
    // Pass 3: fill up to 40 nearest items if few semantic items were present
    for (int i = 0; i < items.size() && selectedIdx.size() < 40; ++i) {
        selectedIdx.insert(i);
    }

    QJsonArray selectedItems;
    for (int i = 0; i < items.size(); ++i) {
        if (selectedIdx.contains(i)) {
            selectedItems.append(items.at(i));
        }
    }
    out.insert(QStringLiteral("items"), selectedItems);
    out.insert(QStringLiteral("items_returned_in_history"), selectedItems.size());
    if (selectedItems.size() < items.size()) {
        out.insert(QStringLiteral("items_truncated"), true);
        out.insert(QStringLiteral("items_omitted_geometry_count"), items.size() - selectedItems.size());
    }
    out.insert(QStringLiteral("compacted_for_history"), true);
    return out;
}

bool isHistoryDigestTool(const QString &toolName)
{
    static const QSet<QString> kTools = {
        QStringLiteral("manage_dwg_plot_style"),
        QStringLiteral("extract_dwg_data"),
        QStringLiteral("query_dwg_spatial"),
        QStringLiteral("package_dwg_etransmit"),
        QStringLiteral("build_project_package_from_twin")
    };
    return kTools.contains(toolName);
}

QString extractReadDocSignature(const QString &rawContent)
{
    const QJsonDocument doc = QJsonDocument::fromJson(rawContent.toUtf8());
    if (!doc.isObject()) return QString();
    const QJsonObject root = doc.object();
    if (!root.value("ok").toBool()) return QString();
    const QJsonObject res = root.value("result").toObject();
    const int pid = res.value("plot_id").toInt(0);
    const QString title = res.value("title").toString();
    const int off = res.value("offset_chars").toInt(0);
    const int page = res.value("start_page").toInt(0);
    if (pid <= 0 && title.isEmpty()) return QString();
    return QStringLiteral("%1|%2|%3|%4").arg(pid).arg(title).arg(off).arg(page);
}

QString formatMessageForSummarizer(const QJsonObject &m, int maxToolChars)
{
    const QString role = m.value("role").toString();
    if (role == QStringLiteral("user")) {
        if (m.value("content").isString()) {
            return QStringLiteral("### Инженер:\n%1").arg(m.value("content").toString().left(4000));
        }
        QStringList parts;
        for (const QJsonValue &pv : m.value("content").toArray()) {
            const QJsonObject po = pv.toObject();
            if (po.value("type").toString() == QStringLiteral("text")) {
                parts << po.value("text").toString();
            } else if (po.value("type").toString() == QStringLiteral("image_url")) {
                parts << QStringLiteral("[приложено изображение]");
            }
        }
        return QStringLiteral("### Инженер:\n%1").arg(parts.join(QStringLiteral("\n")).left(4000));
    }

    if (role == QStringLiteral("assistant")) {
        QStringList parts;
        const QString txt = m.value("content").toString().trimmed();
        if (!txt.isEmpty()) parts << txt.left(4500);
        const QJsonArray tcs = m.value("tool_calls").toArray();
        if (!tcs.isEmpty()) {
            QStringList calls;
            for (const QJsonValue &tv : tcs) {
                const QJsonObject fn = tv.toObject().value("function").toObject();
                calls << QStringLiteral("%1(%2)")
                             .arg(fn.value("name").toString(),
                                  fn.value("arguments").toString().left(220));
            }
            parts << (QStringLiteral("[Вызовы инструментов: ") + calls.join(QStringLiteral("; ")) + QStringLiteral("]"));
        }
        return parts.isEmpty() ? QString() : (QStringLiteral("### ИИ-Инженер:\n") + parts.join(QStringLiteral("\n")));
    }

    if (role == QStringLiteral("tool")) {
        const QString name = m.value("name").toString();
        const QString content = m.value("content").toString();
        if (content.size() <= maxToolChars) {
            return QStringLiteral("### Результат %1:\n%2").arg(name, content);
        }
        // Keep head + tail for long tool outputs so totals/summary fields at the end are preserved!
        const int head = (maxToolChars * 3) / 4;
        const int tail = maxToolChars - head;
        return QStringLiteral("### Результат %1 (усечено для сводки, исходно %2 симв.):\n%3\n...[пропущено]...\n%4")
            .arg(name)
            .arg(content.size())
            .arg(content.left(head), content.right(tail));
    }

    return QString();
}

} // namespace

QString AiContextCompactor::compactToolResultForHistory(const QString &toolName,
                                                        const QString &rawContent,
                                                        int maxChars)
{
    if (rawContent.isEmpty() || !isHistoryDigestTool(toolName)) return rawContent;
    const QJsonDocument doc = QJsonDocument::fromJson(rawContent.toUtf8());
    if (!doc.isObject()) return rawContent;
    QJsonObject root = doc.object();
    if (!root.value(QStringLiteral("ok")).toBool(true)) return rawContent;
    const bool wrapped = root.value(QStringLiteral("result")).isObject();
    const QJsonObject payload = wrapped ? root.value(QStringLiteral("result")).toObject() : root;
    QJsonObject compact = payload;
    bool changed = false;
    if (toolName == QLatin1String("manage_dwg_plot_style") && payload.value(QStringLiteral("styles")).isArray()) {
        compact = compactPlotStyleForHistory(payload);
        changed = true;
    } else if (toolName == QLatin1String("extract_dwg_data") && payload.value(QStringLiteral("rows")).isArray()) {
        const int payloadBytes = QJsonDocument(payload).toJson(QJsonDocument::Compact).size();
        if (payloadBytes > 24 * 1024 || rawContent.toUtf8().size() > 24 * 1024) {
            compact = compactExtractDataForHistory(payload);
            changed = true;
        }
    } else if (toolName == QLatin1String("query_dwg_spatial") && payload.value(QStringLiteral("items")).isArray()) {
        const int payloadBytes = QJsonDocument(payload).toJson(QJsonDocument::Compact).size();
        if (payloadBytes > 16 * 1024 || rawContent.toUtf8().size() > 16 * 1024) {
            compact = compactQuerySpatialForHistory(payload);
            changed = true;
        }
    } else if (toolName == QLatin1String("package_dwg_etransmit")) {
        compact = compactEtransmitForHistory(payload);
        changed = true;
    } else if (toolName == QLatin1String("build_project_package_from_twin")) {
        compact = compactPackageForHistory(payload);
        changed = true;
    }
    if (!changed) return rawContent;

    auto wrapResult = [&](const QJsonObject &payloadCompact) {
        QJsonObject outRoot;
        if (wrapped) {
            outRoot = root;
            outRoot.insert(QStringLiteral("result"), payloadCompact);
        } else {
            outRoot = QJsonObject{{QStringLiteral("ok"), root.value(QStringLiteral("ok")).toBool(true)},
                                  {QStringLiteral("result"), payloadCompact}};
        }
        outRoot.insert(QStringLiteral("compacted_for_history"), true);
        outRoot.insert(QStringLiteral("original_chars"), rawContent.size());
        return outRoot;
    };
    QByteArray bytes = QJsonDocument(wrapResult(compact)).toJson(QJsonDocument::Compact);

    // Hard budget clamp (e.g. pathological synthetic metadata arrays): drop bulky trailing arrays.
    if (maxChars > 0 && bytes.size() > maxChars) {
        if (toolName == QLatin1String("extract_dwg_data")) {
            if (compact.value(QStringLiteral("rows")).isArray()) {
                compact.insert(QStringLiteral("rows"), takeJsonArrayPrefix(compact.value(QStringLiteral("rows")).toArray(), 5));
                compact.insert(QStringLiteral("rows_truncated"), true);
            }
            if (compact.value(QStringLiteral("groups")).isArray()) {
                compact.insert(QStringLiteral("groups"), takeJsonArrayPrefix(compact.value(QStringLiteral("groups")).toArray(), 30));
                compact.insert(QStringLiteral("groups_truncated"), true);
            }
            if (compact.value(QStringLiteral("columns")).isArray() && compact.value(QStringLiteral("columns")).toArray().size() > 200) {
                compact.insert(QStringLiteral("columns"), takeJsonArrayPrefix(compact.value(QStringLiteral("columns")).toArray(), 200));
                compact.insert(QStringLiteral("columns_truncated"), true);
            }
        } else if (toolName == QLatin1String("query_dwg_spatial")) {
            if (compact.value(QStringLiteral("items")).isArray()) {
                const QJsonArray curItems = compact.value(QStringLiteral("items")).toArray();
                if (curItems.size() > 25) {
                    compact.insert(QStringLiteral("items"), takeJsonArrayPrefix(curItems, 25));
                    compact.insert(QStringLiteral("items_truncated"), true);
                }
            }
            if (compact.value(QStringLiteral("parser_warnings")).isArray()) {
                compact.insert(QStringLiteral("parser_warnings"), takeJsonArrayPrefix(compact.value(QStringLiteral("parser_warnings")).toArray(), 5));
                compact.insert(QStringLiteral("parser_warnings_truncated"), true);
            }
        } else if (toolName == QLatin1String("manage_dwg_plot_style")) {
            if (compact.value(QStringLiteral("styles")).isArray()) {
                compact.insert(QStringLiteral("styles"), takeJsonArrayPrefix(compact.value(QStringLiteral("styles")).toArray(), 5));
                compact.insert(QStringLiteral("styles_truncated"), true);
            }
        } else if (toolName == QLatin1String("package_dwg_etransmit")) {
            if (compact.value(QStringLiteral("missing_references")).isArray()) {
                compact.insert(QStringLiteral("missing_references"), takeJsonArrayPrefix(compact.value(QStringLiteral("missing_references")).toArray(), 5));
                compact.insert(QStringLiteral("missing_references_truncated"), true);
            }
            if (compact.value(QStringLiteral("warnings")).isArray()) {
                compact.insert(QStringLiteral("warnings"), takeJsonArrayPrefix(compact.value(QStringLiteral("warnings")).toArray(), 5));
                compact.insert(QStringLiteral("warnings_truncated"), true);
            }
            for (const char *k : {"rewritten_xrefs", "bound_xrefs", "relative_xref_paths"}) {
                const QString key = QLatin1String(k);
                if (compact.value(key).isArray()) {
                    compact.insert(key, takeJsonArrayPrefix(compact.value(key).toArray(), 10));
                    compact.insert(key + QStringLiteral("_truncated"), true);
                }
            }
        } else if (toolName == QLatin1String("build_project_package_from_twin")) {
            if (compact.value(QStringLiteral("generated_files")).isArray()) {
                compact.insert(QStringLiteral("generated_files"), takeJsonArrayPrefix(compact.value(QStringLiteral("generated_files")).toArray(), 60));
                compact.insert(QStringLiteral("generated_files_truncated"), true);
            }
            if (compact.value(QStringLiteral("warnings")).isArray()) {
                compact.insert(QStringLiteral("warnings"), takeJsonArrayPrefix(compact.value(QStringLiteral("warnings")).toArray(), 10));
                compact.insert(QStringLiteral("warnings_truncated"), true);
            }
        }
        bytes = QJsonDocument(wrapResult(compact)).toJson(QJsonDocument::Compact);
        if (bytes.size() > maxChars) {
            QJsonObject tiny{
                {QStringLiteral("ok"), root.value(QStringLiteral("ok")).toBool(true)},
                {QStringLiteral("truncated_for_context"), true},
                {QStringLiteral("compacted_for_history"), true},
                {QStringLiteral("tool"), toolName},
                {QStringLiteral("original_chars"), rawContent.size()},
                {QStringLiteral("preview"), QString::fromUtf8(bytes).left(qMax(256, maxChars - 400))}
            };
            bytes = QJsonDocument(tiny).toJson(QJsonDocument::Compact);
        }
    }
    return QString::fromUtf8(bytes);
}

int AiContextCompactor::estimateSingleMessageTokens(const QJsonObject &msg)
{
    int tokens = 6; // per-message role/framing overhead
    const QJsonValue content = msg.value("content");
    if (content.isString()) {
        tokens += estimateTextTokens(content.toString());
    } else if (content.isArray()) {
        for (const QJsonValue &pv : content.toArray()) {
            const QJsonObject po = pv.toObject();
            if (po.value("type").toString() == QStringLiteral("image_url")) {
                tokens += 1200; // typical tile cost of an engineering scan/drawing page
            } else if (po.value("type").toString() == QStringLiteral("text")) {
                tokens += estimateTextTokens(po.value("text").toString());
            }
        }
    }
    if (msg.contains("tool_calls")) {
        const QByteArray tcJson = QJsonDocument(msg.value("tool_calls").toArray()).toJson(QJsonDocument::Compact);
        tokens += estimateTextTokens(QString::fromUtf8(tcJson));
    }
    return tokens;
}

int AiContextCompactor::estimateMessagesTokens(const QJsonArray &messages,
                                               int lastKnownPromptTokens,
                                               int msgCountAtLastPrompt)
{
    if (lastKnownPromptTokens > 0 && msgCountAtLastPrompt > 0 && msgCountAtLastPrompt <= messages.size()) {
        int delta = 0;
        for (int i = msgCountAtLastPrompt; i < messages.size(); ++i) {
            delta += estimateSingleMessageTokens(messages.at(i).toObject());
        }
        return lastKnownPromptTokens + delta;
    }

    int total = 0;
    for (const QJsonValue &mv : messages) {
        total += estimateSingleMessageTokens(mv.toObject());
    }
    // Add modest overhead for tool schema definitions (~3500 tokens) when estimating cold
    if (total > 0 && lastKnownPromptTokens <= 0) {
        total += 3500;
    }
    return total;
}

int AiContextCompactor::effectiveAutoCompactionBudget(int contextWindowTokens)
{
    const int safeWin = qMax(4096, contextWindowTokens);
    return qMin(safeWin, kAutoCompactionSoftBudgetCap);
}

AiContextUsage AiContextCompactor::assessUsage(const QJsonArray &messages,
                                               int contextWindowTokens,
                                               int lastKnownPromptTokens,
                                               int msgCountAtLastPrompt)
{
    AiContextUsage u;
    u.contextWindowTokens = qMax(4096, contextWindowTokens);
    u.estimatedTokens = estimateMessagesTokens(messages, lastKnownPromptTokens, msgCountAtLastPrompt);
    u.percent = qMax(0, static_cast<int>((static_cast<qint64>(u.estimatedTokens) * 100LL) / u.contextWindowTokens));

    const int autoBudget = effectiveAutoCompactionBudget(u.contextWindowTokens);
    const int budgetPercent = qMax(0, static_cast<int>((static_cast<qint64>(u.estimatedTokens) * 100LL) / autoBudget));

    if (budgetPercent >= kTier2ThresholdPercent && messages.size() > 10) {
        u.recommendedAction = AiCompactionAction::Tier2Semantic;
    } else if (budgetPercent >= kTier1ThresholdPercent && messages.size() > 8) {
        u.recommendedAction = AiCompactionAction::Tier1Surgical;
    } else {
        u.recommendedAction = AiCompactionAction::None;
    }
    return u;
}

AiPruneStats AiContextCompactor::applyTier1SurgicalPrune(QJsonArray &messages, int keepTail)
{
    AiPruneStats stats;
    if (messages.size() <= 4) return stats;
    stats.tokensBefore = estimateMessagesTokens(messages);

    // Pass A: Strip base64 Vision images older than the last 2 messages (keeping all OCR / text blocks)
    const int imgStopAt = qMax(1, messages.size() - 2);
    for (int i = 1; i < imgStopAt; ++i) {
        QJsonObject msg = messages.at(i).toObject();
        if (!msg.value("content").isArray()) continue;
        const QJsonArray arr = msg.value("content").toArray();
        QStringList textParts;
        int strippedHere = 0;
        for (const QJsonValue &pv : arr) {
            const QJsonObject p = pv.toObject();
            if (p.value("type").toString() == QStringLiteral("image_url")) {
                ++strippedHere;
            } else if (p.value("type").toString() == QStringLiteral("text")) {
                const QString t = p.value("text").toString().trimmed();
                if (!t.isEmpty()) textParts.append(t);
            }
        }
        if (strippedHere > 0) {
            if (textParts.isEmpty()) {
                textParts.append(QStringLiteral("[Изображения страниц уже проанализированы ранее; для повторного просмотра используй inspect_document_images.]"));
            }
            msg.insert("content", textParts.join(QStringLiteral("\n")));
            messages[i] = msg;
            stats.imagesStripped += strippedHere;
            stats.changed = true;
        }
    }

    // Pass B: Prune ONLY noisy/ephemeral/failed tool outputs and superseded duplicate reads older than keepTail.
    // Unique read_document_content, inspect_dwg, audit_*, engineering_calc, parse_expertise_remarks stay 100% UNTOUCHED!
    const int safeTail = qBound(4, keepTail, qMax(4, messages.size() - 1));
    const int compressEnd = messages.size() - safeTail;
    if (compressEnd <= 1) {
        stats.tokensAfter = estimateMessagesTokens(messages);
        return stats;
    }

    // Index latest occurrence of every read_document_content signature across the ENTIRE history
    QHash<QString, int> latestReadIndex;
    for (int i = 1; i < messages.size(); ++i) {
        const QJsonObject msg = messages.at(i).toObject();
        if (msg.value("role").toString() == QStringLiteral("tool") &&
            msg.value("name").toString() == QStringLiteral("read_document_content")) {
            const QString sig = extractReadDocSignature(msg.value("content").toString());
            if (!sig.isEmpty()) {
                latestReadIndex.insert(sig, i);
            }
        }
    }

    for (int i = 1; i < compressEnd; ++i) {
        QJsonObject msg = messages.at(i).toObject();
        if (msg.value("role").toString() != QStringLiteral("tool")) continue;
        const QString toolName = msg.value("name").toString();
        const QString content = msg.value("content").toString();
        if (content.size() <= 650 || content.contains(QStringLiteral("\"pruned_tier1\":true"))) {
            continue;
        }

        // Case 1: Duplicate earlier read_document_content superseded by a later identical read
        if (toolName == QStringLiteral("read_document_content")) {
            const QString sig = extractReadDocSignature(content);
            if (!sig.isEmpty() && latestReadIndex.value(sig, -1) > i) {
                msg.insert("content", QStringLiteral("{\"ok\":true,\"pruned_tier1\":true,\"tool\":\"read_document_content\","
                                                     "\"note\":\"Дубликат: этот же фрагмент документа присутствует ниже в более свежем сообщении.\"}"));
                messages[i] = msg;
                stats.duplicateReadsPruned++;
                stats.changed = true;
            }
            continue;
        }

        // Case 1b: Heavy verbose tool output (QUOTA03) — deterministic compact digest for history.
        if (isHistoryDigestTool(toolName) && !content.contains(QStringLiteral("\"ok\":false"))) {
            const QString digest = AiContextCompactor::compactToolResultForHistory(toolName, content, 24576);
            if (digest.size() + 100 < content.size()) {
                msg.insert("content", digest);
                messages[i] = msg;
                stats.noisyToolsPruned++;
                stats.changed = true;
                continue;
            }
        }

        // Case 2: Failed tool call OR noisy/ephemeral listing tool
        const bool isFailed = content.contains(QStringLiteral("\"ok\":false"));
        if (isFailed || isNoisyEphemeralTool(toolName)) {
            const QString slim = extractCompactToolMetadata(toolName, content);
            if (slim.size() + 100 < content.size()) {
                msg.insert("content", slim);
                messages[i] = msg;
                stats.noisyToolsPruned++;
                stats.changed = true;
            }
        }
    }

    stats.tokensAfter = estimateMessagesTokens(messages);
    return stats;
}

AiPruneStats AiContextCompactor::pruneOversizedToolResults(QJsonArray &messages,
                                                           int keepTail,
                                                           int thresholdChars,
                                                           int headChars,
                                                           int tailChars)
{
    AiPruneStats stats;
    stats.tokensBefore = estimateMessagesTokens(messages);
    stats.tokensAfter = stats.tokensBefore;

    const int splitIdx = findSafeSplitIndex(messages, keepTail);
    if (splitIdx <= 2 || thresholdChars <= 0) {
        return stats;
    }

    for (int i = 1; i < splitIdx; ++i) {
        QJsonObject msg = messages.at(i).toObject();
        if (msg.value(QStringLiteral("role")).toString() != QLatin1String("tool")) {
            continue;
        }
        const QString content = msg.value(QStringLiteral("content")).toString();
        if (content.size() <= thresholdChars || content.contains(QStringLiteral("\"pruned_head_tail\":true"))) {
            continue;
        }
        int omitted = 0;
        const QString sliced = sliceHeadTailUtf16Safe(content, headChars, tailChars, &omitted);
        if (omitted <= 0 || sliced.size() + 120 >= content.size()) {
            continue;
        }
        const QJsonObject wrapped{
            {QStringLiteral("pruned_head_tail"), true},
            {QStringLiteral("original_chars"), content.size()},
            {QStringLiteral("omitted_chars"), omitted},
            {QStringLiteral("preview"), sliced}
        };
        msg.insert(QStringLiteral("content"), QString::fromUtf8(QJsonDocument(wrapped).toJson(QJsonDocument::Compact)));
        messages[i] = msg;
        ++stats.noisyToolsPruned;
        stats.changed = true;
    }

    stats.tokensAfter = estimateMessagesTokens(messages);
    return stats;
}

AiToolSpillResult AiContextCompactor::spillOversizedToolResult(const QString &toolName,
                                                               const QString &rawContent,
                                                               int maxInlineChars,
                                                               const QString &spillDir,
                                                               const QString &callId)
{
    AiToolSpillResult res;
    res.originalChars = rawContent.size();
    res.contentForHistory = rawContent;
    if (maxInlineChars <= 0 || rawContent.size() <= maxInlineChars) {
        return res;
    }

    res.spilled = true;
    QString savedPath;
    if (!spillDir.trimmed().isEmpty()) {
        QDir dir(spillDir);
        if (dir.mkpath(QStringLiteral("."))) {
            QString safeTool = sanitizeSpillSegment(toolName);
            if (safeTool.isEmpty()) safeTool = QStringLiteral("tool");
            QString safeId = sanitizeSpillSegment(callId);
            if (safeId.isEmpty()) safeId = QUuid::createUuid().toString(QUuid::Id128).left(10);
            const QString candidate = dir.filePath(QStringLiteral("%1_%2.txt").arg(safeTool, safeId));
            QFile f(candidate);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                const QByteArray bytes = rawContent.toUtf8();
                if (f.write(bytes) == bytes.size()) {
                    savedPath = QDir::toNativeSeparators(QDir::cleanPath(candidate));
                }
                f.close();
            }
        }
    }
    res.spillFilePath = savedPath;

    const int wrapperOverhead = 450 + savedPath.size();
    const int rawBudget = qMax(200, maxInlineChars - wrapperOverhead);
    // When the full verbatim payload is safely persisted to spill_file_path on disk,
    // keep a compact head+tail preview (<= 10,000 raw chars, <= ~14–15K after JSON escaping)
    // so escaping quotes never bloats the history wrapper past maxInlineChars or triggers premature Tier-2 compaction.
    // When disk spill failed (savedPath empty), scale by 80% to account for JSON escaping.
    const int previewBudget = !savedPath.isEmpty()
        ? qMin(rawBudget, 10000)
        : qMax(200, (rawBudget * 80) / 100);
    const int headBudget = (previewBudget * 65) / 100;
    const int tailBudget = qMax(0, previewBudget - headBudget);
    int omitted = 0;
    const QString preview = sliceHeadTailUtf16Safe(rawContent, headBudget, tailBudget, &omitted);
    res.omittedChars = omitted;

    const bool okFlag = !rawContent.contains(QStringLiteral("\"ok\":false"));
    QJsonObject trimmedObj{
        {QStringLiteral("ok"), okFlag},
        {QStringLiteral("truncated_for_context"), true},
        {QStringLiteral("original_chars"), rawContent.size()},
        {QStringLiteral("omitted_chars"), omitted},
        {QStringLiteral("note"),
         savedPath.isEmpty()
             ? QStringLiteral("Результат инструмента усечён (сохранены начало и конец). Используйте offset_chars/start_page для постраничного чтения.")
             : QStringLiteral("Результат инструмента велик и полностью сохранён на диск (spill_file_path). Ниже показаны начало и конец; при необходимости дочитайте нужный фрагмент через offset_chars/start_page.")},
        {QStringLiteral("preview"), preview}
    };
    if (!savedPath.isEmpty()) {
        trimmedObj.insert(QStringLiteral("spill_file_path"), savedPath);
    }
    res.contentForHistory = QString::fromUtf8(QJsonDocument(trimmedObj).toJson(QJsonDocument::Compact));
    return res;
}

int AiContextCompactor::findSafeSplitIndex(const QJsonArray &messages, int keepTail)
{
    if (messages.size() <= 5) return -1;
    const int desiredTail = qBound(4, keepTail, messages.size() - 2);
    int split = qMax(2, messages.size() - desiredTail);

    auto isToolMsg = [&](int idx) -> bool {
        return idx >= 0 && idx < messages.size() &&
               messages.at(idx).toObject().value("role").toString() == QStringLiteral("tool");
    };
    auto isAssistantWithTools = [&](int idx) -> bool {
        if (idx < 0 || idx >= messages.size()) return false;
        const QJsonObject o = messages.at(idx).toObject();
        return o.value("role").toString() == QStringLiteral("assistant") &&
               !o.value("tool_calls").toArray().isEmpty();
    };

    // Walk backward first (prefer preserving complete recent tool group rather than dropping it)
    int back = split;
    while (back > 2 && isToolMsg(back)) {
        --back;
    }
    if (back > 2 && isToolMsg(back)) {
        // Unable to step before tool group cleanly; walk forward instead
        int fwd = split;
        while (fwd < messages.size() && isToolMsg(fwd)) {
            ++fwd;
        }
        if (fwd >= messages.size() - 1) return -1;
        return fwd;
    }
    // Also ensure messages[back - 1] is NOT an assistant(tool_calls) whose tool responses start at `back`
    if (back > 2 && isAssistantWithTools(back - 1) && isToolMsg(back)) {
        --back;
    }
    if (back <= 2) {
        int fwd = split;
        while (fwd < messages.size() && isToolMsg(fwd)) {
            ++fwd;
        }
        if (fwd <= 2 || fwd >= messages.size()) return -1;
        return fwd;
    }
    return back;
}

QJsonArray AiContextCompactor::buildSemanticCompactionRequest(const QJsonArray &messages,
                                                              int keepTail,
                                                              int *outSplitIndex)
{
    const int split = findSafeSplitIndex(messages, keepTail);
    if (outSplitIndex) *outSplitIndex = split;
    if (split <= 2) return QJsonArray();

    // Budget per tool message so the summarizer prompt itself stays well inside limits (~100K chars max)
    const int countToSummarize = split - 1;
    const int maxToolChars = qBound(1200, 90000 / qMax(1, countToSummarize), 6000);

    QStringList transcriptBlocks;
    int totalChars = 0;
    constexpr int kMaxTotalInputChars = 110000;
    for (int i = 1; i < split; ++i) {
        const QString block = formatMessageForSummarizer(messages.at(i).toObject(), maxToolChars);
        if (block.isEmpty()) continue;
        if (totalChars + block.size() > kMaxTotalInputChars) {
            const int remain = kMaxTotalInputChars - totalChars;
            if (remain > 400) {
                transcriptBlocks << block.left(remain);
            }
            transcriptBlocks << QStringLiteral("[...часть промежуточных технических выводов усечена...]");
            break;
        }
        transcriptBlocks << block;
        totalChars += block.size();
    }

    const QString sysPrompt = QStringLiteral(
        "Ты — технический ассистент сжатия контекста для ИИ-инженера (%1).\n"
        "Твоя задача — сжать приведённый фрагмент рабочего диалога в ТОЧНУЮ структурированную инженерную сводку (Markdown), "
        "по которой агент сможет без потерь продолжить работу.\n\n"
        "ОБЯЗАТЕЛЬНЫЕ РАЗДЕЛЫ СВОДКИ (ничего не выдумывай, пиши только факты из диалога):\n"
        "1. **Цель и текущий прогресс** — чего хочет инженер, что уже выполнено, что осталось сделать.\n"
        "2. **Точные идентификаторы и пути** — ВСЕ упоминавшиеся `project_id`, `plot_id`, `task_id`, `techspec_id`, "
        "`letter_id`, `contract_id`, `bim_id`, номера томов, шифры, версии и пути к созданным локальным файлам (`output_path`).\n"
        "3. **Инженерные факты, расчёты и замечания** — все конкретные числа (мощности, диаметры, суммы, сроки ТУ, даты), "
        "выявленные ошибки/нестыковки/устаревшие ГОСТ и СП с привязкой к документам/разделам/листам.\n"
        "4. **Уже прочитанные документы** — перечень `plot_id`/файлов (и смещений/страниц), содержимое которых уже прочитано, "
        "чтобы агент НЕ перечитывал их повторно.\n"
        "5. **Решения и ограничения инженера** — выбранные варианты, предпочтения, согласованные или отложенные правки.\n\n"
        "Будь максимально конкретным и компактным (до 6000 символов). Не пиши вводных фраз — сразу давай структурированную сводку.").arg(AiHostRegistry::identity().productName);

    QJsonArray req;
    req.append(QJsonObject{{"role", "system"}, {"content", sysPrompt}});
    req.append(QJsonObject{
        {"role", "user"},
        {"content", QStringLiteral("Сожми следующую часть диалога в структурированную инженерную сводку:\n\n%1")
                        .arg(transcriptBlocks.join(QStringLiteral("\n\n")))}
    });
    return req;
}

QJsonArray AiContextCompactor::buildCacheFriendlyCompactionRequest(const QJsonArray &messages,
                                                                   int keepTail,
                                                                   int *outSplitIndex)
{
    const int split = findSafeSplitIndex(messages, keepTail);
    if (outSplitIndex) *outSplitIndex = split;
    if (split <= 2) return QJsonArray();

    QJsonArray req;
    for (int i = 0; i < split; ++i) {
        req.append(messages.at(i));
    }
    const QString instruction = QStringLiteral(
        "Выполни контрольное сжатие контекста (CONTEXT CHECKPOINT COMPACTION) для продолжения задачи.\n"
        "НЕ вызывай инструменты — верни ТОЛЬКО структурированную инженерную сводку в Markdown (до 6000 символов).\n\n"
        "Обязательно включи:\n"
        "1. **Цель и текущий прогресс** — что запросил инженер, что выполнено, что осталось.\n"
        "2. **Точные идентификаторы, шифры, пути и ревизии** — все `project_id`, `plot_id`, `output_path`, версии файлов.\n"
        "3. **Инженерные факты, числа и замечания** — все расчёты, размеры, выявленные ошибки/расхождения.\n"
        "4. **Уже прочитанные документы** — список файлов/страниц, которые НЕ нужно перечитывать.\n"
        "5. **Решения и ограничения инженера** — согласованные варианты и открытые вопросы.\n\n"
        "Не пиши вводных фраз и не вызывай инструменты — только готовая сводка.");
    req.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), instruction}
    });
    return req;
}

namespace {

const QString kPinnedBriefHeader = QStringLiteral(
    "[Закреплённое исходное ТЗ инженера — сохраняется дословно при сжатии контекста, не переспрашивай эти параметры:]\n");
const QString kSummarySeparator = QStringLiteral("\n\n---\n\n");
const QString kSummaryHeader = QStringLiteral(
    "[Сжатая инженерная сводка предыдущей части диалога — все ID, цифры, замечания и решения сохранены. "
    "Документы из раздела «Уже прочитанные документы» НЕ перечитывай повторно без необходимости:]\n\n");

QString extractMessageTextForPin(const QJsonObject &msg)
{
    const QJsonValue content = msg.value(QStringLiteral("content"));
    if (content.isString()) {
        return content.toString();
    }
    if (content.isArray()) {
        QStringList parts;
        for (const QJsonValue &pv : content.toArray()) {
            const QJsonObject po = pv.toObject();
            if (po.value(QStringLiteral("type")).toString() == QLatin1String("text")) {
                const QString t = po.value(QStringLiteral("text")).toString();
                if (!t.isEmpty()) parts.append(t);
            }
        }
        return parts.join(QLatin1Char('\n'));
    }
    return QString();
}

QString extractPinnedBrief(const QJsonArray &messages, int splitIndex)
{
    const int limit = qMin(splitIndex, messages.size());
    // 1. Reuse already-pinned brief verbatim across repeated compactions
    for (int i = 1; i < limit; ++i) {
        const QJsonObject m = messages.at(i).toObject();
        if (m.value(QStringLiteral("role")).toString() != QLatin1String("user")) continue;
        const QString text = extractMessageTextForPin(m);
        const int hPos = text.indexOf(kPinnedBriefHeader);
        if (hPos >= 0) {
            const int bodyStart = hPos + kPinnedBriefHeader.size();
            const QString sepAndSum = kSummarySeparator + kSummaryHeader;
            const int sepPos = text.indexOf(sepAndSum, bodyStart);
            const QString extracted = (sepPos >= 0 ? text.mid(bodyStart, sepPos - bodyStart) : text.mid(bodyStart)).trimmed();
            if (!extracted.isEmpty()) {
                return extracted;
            }
        }
    }
    // 2. Otherwise capture the first genuine user message verbatim (skipping legacy summaries)
    for (int i = 1; i < limit; ++i) {
        const QJsonObject m = messages.at(i).toObject();
        if (m.value(QStringLiteral("role")).toString() != QLatin1String("user")) continue;
        const QString text = extractMessageTextForPin(m).trimmed();
        if (text.isEmpty() || text.startsWith(QLatin1String("[Сжатая инженерная сводка"))) {
            continue;
        }
        if (text.size() > 12000) {
            return sliceHeadTailUtf16Safe(text, 8000, 3800);
        }
        return text;
    }
    return QString();
}

} // namespace

QJsonArray AiContextCompactor::applySemanticSummary(const QJsonArray &messages,
                                                    int splitIndex,
                                                    const QString &summaryMarkdown)
{
    if (messages.isEmpty() || splitIndex <= 1 || splitIndex >= messages.size()) {
        return messages;
    }
    const QString cleanSummary = summaryMarkdown.trimmed();
    if (cleanSummary.isEmpty()) return messages;

    const QString pinnedBrief = extractPinnedBrief(messages, splitIndex);
    const QString combined = pinnedBrief.isEmpty()
        ? (kSummaryHeader + cleanSummary.left(12000))
        : (kPinnedBriefHeader + pinnedBrief + kSummarySeparator + kSummaryHeader + cleanSummary.left(12000));

    QJsonArray out;
    out.append(messages.at(0)); // Preserve original system prompt verbatim
    out.append(QJsonObject{
        {"role", "user"},
        {"content", combined}
    });
    // Preserve strict user/assistant alternation (required by Anthropic Claude & strict gateways):
    // insert synthetic assistant ACK only when the next preserved message starts with role="user".
    if (messages.at(splitIndex).toObject().value("role").toString() == QStringLiteral("user")) {
        out.append(QJsonObject{
            {"role", "assistant"},
            {"content", QStringLiteral(
                "Принял структурированную сводку предыдущей части диалога. Продолжаю работу с учётом всех "
                "зафиксированных ID, технических параметров, замечаний и уже прочитанных документов.")}
        });
    }
    for (int i = splitIndex; i < messages.size(); ++i) {
        out.append(messages.at(i));
    }
    return out;
}

bool AiContextCompactor::applyDeterministicFallbackDigest(QJsonArray &messages, int keepTail)
{
    const int split = findSafeSplitIndex(messages, keepTail);
    if (split <= 2) return false;

    QStringList userGoals;
    QStringList assistantConclusions;
    QStringList readDocs;
    QSet<QString> seenReadDocs;
    QStringList keyIds;
    QSet<QString> seenIds;

    for (int i = 1; i < split; ++i) {
        const QJsonObject m = messages.at(i).toObject();
        const QString role = m.value("role").toString();
        if (role == QStringLiteral("user")) {
            const QString txt = m.value("content").isString()
                ? m.value("content").toString().simplified()
                : QStringLiteral("[сообщение с изображениями]");
            if (!txt.isEmpty()) userGoals << (QStringLiteral("- ") + txt.left(300));
        } else if (role == QStringLiteral("assistant")) {
            const QString txt = m.value("content").toString().simplified();
            if (!txt.isEmpty()) assistantConclusions << (QStringLiteral("- ") + txt.left(450));
        } else if (role == QStringLiteral("tool")) {
            const QString toolName = m.value("name").toString();
            const QJsonDocument doc = QJsonDocument::fromJson(m.value("content").toString().toUtf8());
            if (!doc.isObject() || !doc.object().value("ok").toBool()) continue;
            const QJsonObject res = doc.object().value("result").toObject();
            const int pid = res.value("plot_id").toInt(res.value("new_plot_id").toInt(0));
            const int projId = res.value("project_id").toInt(0);
            const QString title = res.value("title").toString();
            const QString outPath = res.value("output_path").toString();

            if (projId > 0) {
                const QString tag = QStringLiteral("project_id=%1").arg(projId);
                if (!seenIds.contains(tag)) { seenIds.insert(tag); keyIds << tag; }
            }
            if (pid > 0) {
                const QString tag = title.isEmpty()
                    ? QStringLiteral("plot_id=%1").arg(pid)
                    : QStringLiteral("plot_id=%1 (%2)").arg(pid).arg(title.left(60));
                if (!seenIds.contains(tag)) { seenIds.insert(tag); keyIds << tag; }
            }
            if (!outPath.isEmpty()) {
                const QString tag = QStringLiteral("черновик: %1").arg(outPath);
                if (!seenIds.contains(tag)) { seenIds.insert(tag); keyIds << tag; }
            }
            if (toolName == QStringLiteral("read_document_content") ||
                toolName == QStringLiteral("inspect_dwg") ||
                toolName == QStringLiteral("audit_dwg")) {
                const QString rd = QStringLiteral("%1: plot_id=%2 %3 (offset=%4, page=%5)")
                    .arg(toolName)
                    .arg(pid)
                    .arg(title.left(60))
                    .arg(res.value("offset_chars").toInt(0))
                    .arg(res.value("start_page").toInt(0));
                if (!seenReadDocs.contains(rd)) { seenReadDocs.insert(rd); readDocs << (QStringLiteral("- ") + rd); }
            }
        }
    }

    QStringList md;
    if (!userGoals.isEmpty()) md << (QStringLiteral("## Запросы инженера\n") + userGoals.join('\n'));
    if (!keyIds.isEmpty()) md << (QStringLiteral("## Зафиксированные ID и файлы\n- ") + keyIds.join(QStringLiteral("\n- ")));
    if (!readDocs.isEmpty()) md << (QStringLiteral("## Уже прочитанные документы\n") + readDocs.join('\n'));
    if (!assistantConclusions.isEmpty()) md << (QStringLiteral("## Промежуточные выводы ИИ\n") + assistantConclusions.join('\n'));

    const QString summary = md.join(QStringLiteral("\n\n"));
    if (summary.isEmpty()) return false;

    messages = applySemanticSummary(messages, split, summary);
    return true;
}

bool AiContextCompactor::isContextOverflowError(const QString &errorText)
{
    const QString low = errorText.toLower();
    return low.contains(QStringLiteral("context_length_exceeded")) ||
           low.contains(QStringLiteral("maximum context length")) ||
           low.contains(QStringLiteral("context length")) ||
           low.contains(QStringLiteral("context window")) ||
           low.contains(QStringLiteral("prompt is too long")) ||
           low.contains(QStringLiteral("too many tokens")) ||
           low.contains(QStringLiteral("tokens exceed")) ||
           low.contains(QStringLiteral("input is too long")) ||
           low.contains(QStringLiteral("max_tokens")) && low.contains(QStringLiteral("exceed"));
}

bool AiContextCompactor::looksLikeLeakedReasoning(const QString &summaryText)
{
    const QString head = summaryText.trimmed().left(240).toLower();
    if (head.isEmpty()) {
        return true;
    }
    static const char *const kLeakMarkers[] = {
        "we need produce",
        "we need to produce",
        "we need to summarize",
        "we need to compress",
        "let's parse",
        "let's analyze",
        "let's summarize",
        "let's review",
        "okay, let's",
        "first, let's",
        "i need to summarize",
        "the user wants",
        "<think>"
    };
    for (const char *m : kLeakMarkers) {
        if (head.contains(QLatin1String(m))) {
            return true;
        }
    }
    return false;
}

AiContextCompactor::ReasoningLoopInfo AiContextCompactor::detectReasoningLoop(const QString &reasoning, int maxSafeChars)
{
    ReasoningLoopInfo info;
    info.originalChars = reasoning.size();
    if (reasoning.size() < 2400) {
        return info;
    }

    auto cycleSliceSimilarity = [](const QString &a, const QString &b) -> double {
        const QString sa = a.simplified();
        const QString sb = b.simplified();
        if (sa.isEmpty() || sb.isEmpty()) {
            return 0.0;
        }
        if (sa == sb) {
            return 1.0;
        }
        const int minLen = qMin(sa.size(), sb.size());
        const int kWin = (minLen < 16) ? 4 : 8;
        const int kStep = (kWin == 8) ? 4 : 2;

        auto buildShingles = [kWin, kStep](const QString &s) -> QSet<QString> {
            QSet<QString> out;
            if (s.size() < kWin) {
                out.insert(s);
                return out;
            }
            out.reserve((s.size() - kWin) / kStep + 2);
            for (int i = 0; i + kWin <= s.size(); i += kStep) {
                out.insert(s.mid(i, kWin));
            }
            return out;
        };

        const QSet<QString> setA = buildShingles(sa);
        const QSet<QString> setB = buildShingles(sb);
        if (setA.isEmpty() || setB.isEmpty()) {
            return 0.0;
        }
        const QSet<QString> &smaller = (setA.size() <= setB.size()) ? setA : setB;
        const QSet<QString> &larger = (setA.size() <= setB.size()) ? setB : setA;
        int intersectCount = 0;
        for (const QString &sh : smaller) {
            if (larger.contains(sh)) {
                ++intersectCount;
            }
        }
        return (2.0 * double(intersectCount)) / double(setA.size() + setB.size());
    };

    auto extractNumericTokens = [](const QString &s) -> QStringList {
        QStringList out;
        const int n = s.size();
        int i = 0;
        while (i < n) {
            if (s.at(i).isDigit()) {
                int j = i + 1;
                while (j < n) {
                    const QChar ch = s.at(j);
                    if (ch.isDigit()) {
                        ++j;
                    } else if ((ch == QLatin1Char('.') || ch == QLatin1Char(',')) &&
                               j + 1 < n && s.at(j + 1).isDigit()) {
                        j += 2;
                    } else {
                        break;
                    }
                }
                out.append(s.mid(i, j - i));
                i = j;
            } else {
                ++i;
            }
        }
        return out;
    };

    auto hasDistinctNumericProgression = [&extractNumericTokens](const QString &a, const QString &b) -> bool {
        const QStringList numsA = extractNumericTokens(a);
        const QStringList numsB = extractNumericTokens(b);
        if (numsA.isEmpty() || numsB.isEmpty()) {
            return false;
        }
        if (numsA == numsB) {
            return false;
        }
        QHash<QString, int> freqA;
        freqA.reserve(numsA.size());
        for (const QString &tok : numsA) {
            ++freqA[tok];
        }
        int overlap = 0;
        for (const QString &tok : numsB) {
            auto it = freqA.find(tok);
            if (it != freqA.end() && it.value() > 0) {
                ++overlap;
                --it.value();
            }
        }
        const double ratio = (2.0 * double(overlap)) / double(numsA.size() + numsB.size());
        return ratio < 0.85;
    };

    // Rule A: Fast backward tail-anchor period check (catches exact & near-exact cyclic loops in microseconds)
    {
        const int winLen = qMin(12000, reasoning.size());
        const int baseOffset = reasoning.size() - winLen;
        const QString tail = reasoning.mid(baseOffset).toLower();
        static const int kAnchorOffsets[] = { 70, 260, 620 };
        constexpr int kAnchorLen = 42;

        for (int backOff : kAnchorOffsets) {
            if (tail.size() < backOff + kAnchorLen + 100) continue;
            const int anchorPos = tail.size() - backOff - kAnchorLen;
            const QString anchor = tail.mid(anchorPos, kAnchorLen);
            if (anchor.trimmed().size() < 28) continue;

            QList<int> hits;
            int searchFrom = anchorPos;
            while (searchFrom >= 0 && hits.size() < 10) {
                const int found = tail.lastIndexOf(anchor, searchFrom);
                if (found < 0) break;
                hits.append(found);
                searchFrom = found - 1;
            }
            if (hits.size() >= 3) {
                const int d0 = hits[0] - hits[1];
                const int d1 = hits[1] - hits[2];
                if (d0 >= 28 && d0 <= 2800 && std::abs(d1 - d0) <= qMax(36, d0 / 4)) {
                    const QString slice0 = tail.mid(hits[1], d0);
                    const QString slice1 = tail.mid(hits[2], d1);
                    const double sim01 = cycleSliceSimilarity(slice0, slice1);
                    if (sim01 >= 0.94 && !hasDistinctNumericProgression(slice0, slice1)) {
                        info.loopDetected = true;
                        info.reason = QStringLiteral("повторяющийся цикл рассуждений (период ~%1 симв.)").arg(d0);
                        info.loopStartHint = baseOffset + hits.last();
                        return info;
                    }
                }
            }
            if (hits.size() >= 4) {
                // Check if spacings are periodic OR dense enough AND cycle bodies actually repeat
                const int d0 = hits[0] - hits[1];
                const int d1 = hits[1] - hits[2];
                const int d2 = hits[2] - hits[3];
                if (d0 >= 24 && d0 <= 2800) {
                    int matchingSpacings = 0;
                    for (int k = 1; k + 1 < hits.size(); ++k) {
                        const int dk = hits[k] - hits[k + 1];
                        if (std::abs(dk - d0) <= qMax(24, d0 / 5)) {
                            ++matchingSpacings;
                        }
                    }
                    const QString slice0 = tail.mid(hits[1], d0);
                    const QString slice1 = tail.mid(hits[2], d1);
                    const QString slice2 = tail.mid(hits[3], d2);
                    const double sim01 = cycleSliceSimilarity(slice0, slice1);
                    const double sim12 = cycleSliceSimilarity(slice1, slice2);
                    const bool prog01 = hasDistinctNumericProgression(slice0, slice1);
                    const bool prog12 = hasDistinctNumericProgression(slice1, slice2);
                    if ((matchingSpacings >= 2 && ((sim01 >= 0.92 && !prog01) || (sim12 >= 0.92 && !prog12))) ||
                        (hits.size() >= 5 && sim01 >= 0.90 && sim12 >= 0.90 && !prog01 && !prog12)) {
                        info.loopDetected = true;
                        info.reason = QStringLiteral("повторяющийся цикл рассуждений (период ~%1 симв.)").arg(d0);
                        info.loopStartHint = baseOffset + hits.last();
                        return info;
                    }
                }
            }
        }
    }

    // Rule B: Repeated normalized sentence / paragraph blocks (zero-regex O(N) scan — 30-50x faster than PCRE2!)
    {
        const int winLen = qMin(16000, reasoning.size());
        const int baseOffset = reasoning.size() - winLen;
        const QString tail = reasoning.mid(baseOffset);

        QHash<QString, int> totalCount;
        QHash<QString, int> recentCount;
        QHash<QString, int> firstPos;
        QString prevKey;
        int consecutive = 0;
        int recentTotalChars = 0;
        int recentDupChars = 0;
        int bestCnt = 0;
        int bestRecentCnt = 0;
        int bestKeyLen = 0;
        int bestFirstPos = 0;

        const int recentBoundary = qMax(0, tail.size() - 4500);
        auto processSegment = [&](int start, int end) -> bool {
            if (end - start < 35) return false;
            const QString key = tail.mid(start, end - start).simplified().toLower();
            if (key.size() < 35) return false;
            const int cnt = ++totalCount[key];
            if (cnt == 1) firstPos.insert(key, start);
            int recCnt = recentCount.value(key, 0);
            if (start >= recentBoundary) {
                recCnt = ++recentCount[key];
                recentTotalChars += key.size();
                if (cnt >= 2) {
                    recentDupChars += key.size();
                }
            }
            if (key == prevKey) {
                ++consecutive;
                if (consecutive >= 3) {
                    info.loopDetected = true;
                    info.reason = QStringLiteral("повтор одной и той же мысли %1 раза подряд").arg(consecutive);
                    info.loopStartHint = baseOffset + firstPos.value(key, start);
                    return true;
                }
            } else {
                prevKey = key;
                consecutive = 1;
            }
            if (key.size() >= 45 && cnt >= 4 && recCnt >= 2) {
                if (cnt > bestCnt || (cnt == bestCnt && key.size() > bestKeyLen)) {
                    bestCnt = cnt;
                    bestRecentCnt = recCnt;
                    bestKeyLen = key.size();
                    bestFirstPos = firstPos.value(key, start);
                }
            }
            return false;
        };

        const int n = tail.size();
        int segStart = 0;
        for (int i = 0; i < n; ++i) {
            const QChar ch = tail.at(i);
            if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) {
                if (processSegment(segStart, i)) return info;
                while (i + 1 < n && (tail.at(i + 1) == QLatin1Char('\n') || tail.at(i + 1) == QLatin1Char('\r'))) {
                    ++i;
                }
                segStart = i + 1;
            } else if ((ch == QLatin1Char('.') || ch == QLatin1Char('!') || ch == QLatin1Char('?')) &&
                       i + 1 < n && tail.at(i + 1).isSpace()) {
                if (processSegment(segStart, i + 1)) return info;
                int j = i + 1;
                while (j < n && tail.at(j).isSpace()) ++j;
                segStart = j;
                i = j - 1;
            }
        }
        if (segStart < n) {
            if (processSegment(segStart, n)) return info;
        }
        if (bestCnt >= 4) {
            const double recentDupRatio = (recentTotalChars > 0)
                ? (double(recentDupChars) / double(recentTotalChars))
                : 0.0;
            if ((recentTotalChars >= 1200 && recentDupRatio >= 0.50) ||
                (bestKeyLen >= 110 && bestCnt >= 5 && bestRecentCnt >= 3)) {
                info.loopDetected = true;
                info.reason = QStringLiteral("многократный повтор блока рассуждений (%1 раз)").arg(bestCnt);
                info.loopStartHint = baseOffset + bestFirstPos;
                return info;
            }
        }
    }

    // Rule C: Paraphrased self-doubt / churn loop (zero-regex O(N) word tokenizer + 4-gram ratio over final 10K chars)
    if (reasoning.size() >= 28000) {
        const int winLen = qMin(10000, reasoning.size());
        const QString tail = reasoning.right(winLen).toLower();
        QStringList words;
        words.reserve(1800);
        const int n = tail.size();
        int wStart = -1;
        for (int i = 0; i <= n; ++i) {
            const bool isWord = (i < n) && (tail.at(i).isLetterOrNumber() || tail.at(i) == QLatin1Char('_'));
            if (isWord) {
                if (wStart < 0) wStart = i;
            } else if (wStart >= 0) {
                if (i - wStart >= 2) {
                    words.append(tail.mid(wStart, i - wStart));
                }
                wStart = -1;
            }
        }
        if (words.size() >= 360) {
            const int total4 = words.size() - 3;
            QSet<QString> unique4;
            unique4.reserve(total4);
            for (int i = 0; i < total4; ++i) {
                unique4.insert(words[i] + QChar(' ') + words[i + 1] + QChar(' ') + words[i + 2] + QChar(' ') + words[i + 3]);
            }
            const double uniqueRatio = double(unique4.size()) / double(total4);
            // Catch severe churn (< 22% unique 4-grams) at 28k+, and slower repetitive self-doubt (< 32% unique) at 60k+,
            // unless the second half of the tail introduces fresh numeric values (>= 8 new distinct numbers).
            if (uniqueRatio < 0.22 || (reasoning.size() >= 60000 && uniqueRatio < 0.32)) {
                const int half = tail.size() / 2;
                const QStringList firstHalfNums = extractNumericTokens(tail.left(half));
                const QStringList secondHalfNums = extractNumericTokens(tail.mid(half));
                QSet<QString> firstSet(firstHalfNums.begin(), firstHalfNums.end());
                QSet<QString> newSecondSet;
                for (const QString &tok : secondHalfNums) {
                    if (!firstSet.contains(tok)) {
                        newSecondSet.insert(tok);
                    }
                }
                if (newSecondSet.size() < 8) {
                    info.loopDetected = true;
                    info.isHardCapOnly = false;
                    info.reason = QStringLiteral("циклическое повторение одних и тех же формулировок (уникальность %1%)")
                                      .arg(qRound(uniqueRatio * 100.0));
                    info.loopStartHint = qMax(0, reasoning.size() - winLen);
                    return info;
                }
            }
        }
    }

    // Rule D: Hard runaway safety cap on pure CoT with no answer / tool call
    // Checked AFTER Rules A/B/C so genuine loops are always classified as loops, while productive long CAD-script planning
    // gets a generous cap (default 120k chars) and is cleanly flagged as isHardCapOnly=true (no misleading "loop" label!).
    if (maxSafeChars > 0 && reasoning.size() >= maxSafeChars) {
        info.loopDetected = true;
        info.isHardCapOnly = true;
        info.reason = QStringLiteral("достигнут безопасный лимит непрерывных рассуждений (%1 тыс. симв.)")
                          .arg(reasoning.size() / 1000);
        info.loopStartHint = maxSafeChars / 2;
        return info;
    }

    return info;
}

QString AiContextCompactor::extractUsefulReasoningExcerpt(const QString &rawReasoning,
                                                          int maxChars,
                                                          int *removedLoopCharsOut)
{
    QString text = rawReasoning;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text = text.trimmed();
    if (text.isEmpty()) {
        if (removedLoopCharsOut) *removedLoopCharsOut = 0;
        return QString();
    }

    const int origLen = text.size();

    // Split into paragraphs (or sentences when the model emitted a single giant paragraph without newlines)
    QStringList rawUnits;
    const QStringList lines = text.split(QChar('\n'), Qt::SkipEmptyParts);
    if (lines.size() >= 6) {
        rawUnits = lines;
    } else {
        static const QRegularExpression sentRe(QStringLiteral(R"((?<=[.!?])\s+|\n+)"));
        rawUnits = text.split(sentRe, Qt::SkipEmptyParts);
    }

    // Walk forward keeping unique pre-loop reasoning; stop immediately once we hit a dense repeating tail
    QStringList kept;
    kept.reserve(rawUnits.size());
    QHash<QString, int> seenCounts;
    QList<bool> recentDupWindow;
    int recentDupCount = 0;

    auto trimInlineSelfRepeat = [](const QString &u) -> QString {
        if (u.size() < 260) return u;
        const QString low = u.toLower();
        const QString probe = low.mid(u.size() - 80, 40);
        if (probe.trimmed().size() < 24) return u;
        int first = low.indexOf(probe);
        if (first < 0) return u;
        int second = low.indexOf(probe, first + 24);
        int third = (second > 0) ? low.indexOf(probe, second + 24) : -1;
        if (third > 0) {
            return u.left(second).trimmed();
        }
        return u;
    };

    for (const QString &rawUnit : rawUnits) {
        const QString unit = trimInlineSelfRepeat(rawUnit.trimmed());
        if (unit.isEmpty()) continue;

        const QString key = unit.simplified().toLower();
        bool isDup = false;
        if (key.size() >= 35) {
            const int cnt = ++seenCounts[key];
            if (cnt >= 2) {
                isDup = true;
            }
        }

        recentDupWindow.append(isDup);
        if (isDup) ++recentDupCount;
        if (recentDupWindow.size() > 6) {
            if (recentDupWindow.takeFirst()) --recentDupCount;
        }

        if (recentDupCount >= 3) {
            // Entered the repeating loop tail — discard everything from here onward!
            break;
        }
        if (!isDup) {
            kept.append(unit);
        }
    }

    QString cleaned = kept.join(QStringLiteral("\n")).trimmed();
    if (cleaned.isEmpty()) {
        cleaned = text.left(qMin(maxChars, text.size())).trimmed();
    }

    if (removedLoopCharsOut) {
        *removedLoopCharsOut = qMax(0, origLen - cleaned.size());
    }

    const int cap = qBound(800, maxChars, 20000);
    if (cleaned.size() <= cap) {
        return cleaned;
    }

    // Keep opening framing/plan (~38%) + latest unique pre-loop conclusions (~58%) snapped to clean boundaries
    const int headBudget = int(cap * 0.38);
    const int tailBudget = cap - headBudget - 64;

    int headCut = cleaned.lastIndexOf(QChar('\n'), headBudget);
    if (headCut < headBudget / 2) headCut = cleaned.lastIndexOf(QChar(' '), headBudget);
    if (headCut <= 0) headCut = headBudget;

    const int tailTargetStart = qMax(headCut + 1, cleaned.size() - tailBudget);
    int tailStart = cleaned.indexOf(QChar('\n'), tailTargetStart);
    if (tailStart < 0 || cleaned.size() - tailStart < tailBudget / 2) {
        tailStart = cleaned.indexOf(QChar(' '), tailTargetStart);
    }
    if (tailStart < 0 || tailStart >= cleaned.size()) {
        tailStart = tailTargetStart;
    }

    return cleaned.left(headCut).trimmed() +
           QStringLiteral("\n\n[…промежуточная часть рассуждений сокращена…]\n\n") +
           cleaned.mid(tailStart).trimmed();
}
