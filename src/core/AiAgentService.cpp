#include "AiAgentService.h"
#include "AiFileBoundaryPolicy.h"
#include "runtime/AiAciRecoveryAdvisor.h"
#include "runtime/AiArtifactVisualReviewer.h"
#include "runtime/AiProjectKnowledgeIndex.h"
#include "runtime/AiProjectSemanticGraph.h"
#include "runtime/AiRunContext.h"
#include "runtime/AiSpecialistDelegator.h"
#include "AiArchiveIndex.h"
#include "AiBimEngine.h"
#include "AiCadOfficeEngine.h"
#include "AiChangeRegisterService.h"
#include "AiDeliverableEngine.h"
#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "engineering/AiBcfIssueExporter.h"
#include "engineering/AiCalcRegistry.h"
#include "engineering/AiComponentLibraryRegistry.h"
#include "engineering/AiSpatial3dRouter.h"
#include "engineering/AiStepExchange.h"
#include "engineering/AiSystemSolvers.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"
#include "AiRuntimeTelemetry.h"
#include "AiSchedulerManager.h"
#include "AiToolCancellation.h"
#include "AiWebTools.h"
#include "AiWordProEngine.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiVolumeReleaseAssembler.h"
#include "documents/AiWordDiffRedlineEngine.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiProjectTwinSync.h"
#include "twin/AiTwinDwgProjector.h"
#include "twin/AiTwinDwgExtractor.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <cmath>
#include <QPdfDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QCryptographicHash>
#include <QVector>
#include <QUuid>
#include <algorithm>

AiAgentService::AiAgentService(QObject *parent)
    : QObject(parent)
{
}

void AiAgentService::addToolProvider(IAiToolProvider *provider)
{
    if (!provider || mExtraProviders.contains(provider)) return;
    mExtraProviders.append(provider);
    ++mInstanceProviderGen;
}

void AiAgentService::removeToolProvider(IAiToolProvider *provider)
{
    if (mExtraProviders.removeAll(provider) > 0) {
        ++mInstanceProviderGen;
    }
}

QList<IAiToolProvider *> AiAgentService::activeToolProviders() const
{
    QList<IAiToolProvider *> out = AiHostRegistry::globalToolProviders();
    for (IAiToolProvider *p : mExtraProviders) {
        if (p && !out.contains(p)) {
            out.append(p);
        }
    }
    return out;
}

QJsonArray AiAgentService::toolDefinitions() const
{
    QJsonArray merged = coreToolDefinitions();
    QHash<QString, int> nameToIndex;
    for (int i = 0; i < merged.size(); ++i) {
        const QString n = merged.at(i).toObject().value(QStringLiteral("name")).toString();
        if (!n.isEmpty()) nameToIndex.insert(n, i);
    }

    const QList<IAiToolProvider *> providers = activeToolProviders();
    for (IAiToolProvider *p : providers) {
        if (!p) continue;
        const QJsonArray pDefs = p->toolDefinitions();
        for (const QJsonValue &v : pDefs) {
            const QJsonObject def = v.toObject();
            const QString n = def.value(QStringLiteral("name")).toString();
            if (n.isEmpty()) continue;
            auto it = nameToIndex.constFind(n);
            if (it != nameToIndex.constEnd()) {
                merged[it.value()] = def; // allow host provider to override e.g. get_context
            } else {
                nameToIndex.insert(n, merged.size());
                merged.append(def);
            }
        }
    }
    return merged;
}

AiToolScope AiAgentService::toolScopeFromInt(int value)
{
    return (value == static_cast<int>(AiToolScope::All)) ? AiToolScope::All : AiToolScope::Auto;
}

QString AiAgentService::toolScopeLabel(AiToolScope scope)
{
    switch (scope) {
    case AiToolScope::All:  return QStringLiteral("Все");
    case AiToolScope::Auto: return QStringLiteral("Авто (умный подбор)");
    }
    return QStringLiteral("Авто (умный подбор)");
}

namespace {

QString shortenCompactDesc(const QString &src, int maxChars)
{
    QString s = src.simplified();
    const int exIdx = s.indexOf(QStringLiteral("Example"), 0, Qt::CaseInsensitive);
    if (exIdx > 24) s = s.left(exIdx).trimmed();
    if (s.size() <= maxChars) return s;
    const int dotPos = s.indexOf(QStringLiteral(". "), 20);
    if (dotPos > 0 && dotPos <= maxChars) return s.left(dotPos + 1);
    const int sp = s.lastIndexOf(QChar(' '), maxChars - 1);
    return (sp > 16 ? s.left(sp) : s.left(maxChars - 1)) + QStringLiteral("…");
}

QString extractCompactStructuralHint(const QString &rawDesc, int maxChars = 84)
{
    const QString raw = rawDesc.simplified();
    const int ob = raw.indexOf(QLatin1Char('{'));
    if (ob >= 0) {
        int depth = 0;
        int cb = -1;
        for (int i = ob; i < raw.size(); ++i) {
            if (raw[i] == QLatin1Char('{')) ++depth;
            else if (raw[i] == QLatin1Char('}')) {
                if (--depth == 0) { cb = i; break; }
            }
        }
        if (cb > ob && (cb - ob + 1) <= maxChars) {
            return raw.mid(ob, cb - ob + 1);
        }
        return raw.mid(ob, qMin(maxChars - 2, raw.size() - ob)).trimmed() + QStringLiteral("…}");
    }
    return shortenCompactDesc(raw, qMin(48, maxChars));
}

bool isSemanticallyCriticalField(const QString &propName, const QString &desc, const QJsonObject &schema)
{
    const QString p = propName.toLower();
    if (schema.contains(QStringLiteral("enum"))) return true;
    if (p == QLatin1String("action") || p == QLatin1String("mode") || p == QLatin1String("format") ||
        p == QLatin1String("scale") || p == QLatin1String("scale_denominator") ||
        p == QLatin1String("standard_profile") || p == QLatin1String("standards_profile") ||
        p == QLatin1String("encoding") || p == QLatin1String("line_endings") ||
        p == QLatin1String("bbox") || p == QLatin1String("base_point") ||
        p == QLatin1String("pick_point") || p == QLatin1String("origin") ||
        p == QLatin1String("units") || p == QLatin1String("paper_units") ||
        p == QLatin1String("start_page") || p == QLatin1String("max_pages") ||
        p == QLatin1String("offset_chars") || p == QLatin1String("max_chars") ||
        p == QLatin1String("sheet") || p == QLatin1String("orientation") ||
        p.endsWith(QLatin1String("_mm")) || p.endsWith(QLatin1String("_deg")) ||
        p.endsWith(QLatin1String("_sec")) || p.endsWith(QLatin1String("_ms")) ||
        p.endsWith(QLatin1String("_index")) || p.endsWith(QLatin1String("_row")) ||
        p.endsWith(QLatin1String("_col"))) {
        return true;
    }
    const QString d = desc.toLower();
    if (d.contains(QLatin1String("0-based")) || d.contains(QLatin1String("1-based")) ||
        d.contains(QLatin1String("1:")) || d.contains(QLatin1String("millimeter")) ||
        d.contains(QLatin1String(" in mm")) || d.contains(QLatin1String("(mm)")) ||
        d.contains(QLatin1String("degree")) || d.contains(QLatin1String("seconds")) ||
        d.contains(QLatin1String("мм")) || d.contains(QLatin1String("град")) ||
        d.contains(QLatin1String("сек")) || d.contains(QLatin1String("с 1"))) {
        return true;
    }
    return false;
}

QString extractSemanticMicroHint(const QString &propName, const QString &rawDesc, int maxChars = 56)
{
    const QString s = rawDesc.simplified();
    if (s.isEmpty()) return QString();
    const QString p = propName.toLower();
    QStringList tags;
    const QString low = s.toLower();
    if (low.contains(QLatin1String("1-based"))) tags.append(QStringLiteral("1-based"));
    else if (low.contains(QLatin1String("0-based"))) tags.append(QStringLiteral("0-based"));

    if (p.endsWith(QLatin1String("_mm")) || low.contains(QLatin1String("(mm)")) ||
        low.contains(QLatin1String("in mm")) || low.contains(QLatin1String("millimeter")) ||
        low.contains(QLatin1String(" мм"))) {
        tags.append(QStringLiteral("mm"));
    } else if (p.endsWith(QLatin1String("_deg")) || low.contains(QLatin1String("degree")) ||
               low.contains(QLatin1String("град"))) {
        tags.append(QStringLiteral("deg"));
    } else if (p.endsWith(QLatin1String("_sec")) || low.contains(QLatin1String("seconds"))) {
        tags.append(QStringLiteral("sec"));
    } else if (p.endsWith(QLatin1String("_ms")) || low.contains(QLatin1String("millisecond"))) {
        tags.append(QStringLiteral("ms"));
    }
    if ((p == QLatin1String("scale") || p == QLatin1String("scale_denominator") || low.contains(QLatin1String("1:"))) &&
        !low.contains(QLatin1String("dimscale"))) {
        tags.append(QStringLiteral("e.g. '1:100' or 100"));
    }
    if (tags.isEmpty()) {
        return shortenCompactDesc(s, maxChars);
    }
    const QString tagPrefix = tags.join(QStringLiteral(", "));
    const int rem = maxChars - tagPrefix.size() - 3;
    if (rem >= 16) {
        const QString base = shortenCompactDesc(s, rem);
        if (base.contains(tags.first(), Qt::CaseInsensitive)) {
            return shortenCompactDesc(s, maxChars);
        }
        return tagPrefix + QStringLiteral(" — ") + base;
    }
    return tagPrefix;
}

QJsonObject compactToolSchema(const QJsonObject &schema, int depth, const QString &propName = QString())
{
    QJsonObject out;
    const QString schemaType = schema.value(QStringLiteral("type")).toString();
    const QJsonObject itemsObj = schema.value(QStringLiteral("items")).toObject();
    const bool isUntypedObject = (schemaType == QLatin1String("object")) && !schema.contains(QStringLiteral("properties"));
    const bool isUntypedArray = (schemaType == QLatin1String("array")) &&
        (!schema.contains(QStringLiteral("items")) ||
         (itemsObj.value(QStringLiteral("type")).toString() == QLatin1String("object") &&
          !itemsObj.contains(QStringLiteral("properties"))));
    const bool isKeyStringSpec = (depth == 1) && (schemaType == QLatin1String("string")) &&
        (propName == QLatin1String("cad_script") || propName == QLatin1String("spec_json"));
    const QString rawDesc = schema.value(QStringLiteral("description")).toString();
    const bool isCriticalSemantic = (depth == 1) && !rawDesc.isEmpty() &&
        isSemanticallyCriticalField(propName, rawDesc, schema);
    const bool keepCompactDesc = (depth == 1) && (isUntypedObject || isUntypedArray || isKeyStringSpec || isCriticalSemantic);

    for (auto it = schema.constBegin(); it != schema.constEnd(); ++it) {
        const QString k = it.key();
        const QJsonValue v = it.value();
        if (k == QLatin1String("additionalProperties")) {
            if ((isUntypedObject || depth >= 2) && v.toBool(false)) {
                out.insert(k, v);
            }
            continue;
        }
        if (k == QLatin1String("description")) {
            if (keepCompactDesc && v.isString()) {
                if (propName == QLatin1String("cad_script")) {
                    out.insert(k, QStringLiteral(
                        "JS CAD: cad.layer, line, union/subtract, dim/dimRadius/dimDiameter, addPaperTable. API: get_domain_guide(topic='cad_script')."));
                } else if (propName == QLatin1String("spec_json")) {
                    out.insert(k, QStringLiteral("Fallback: full JSON args string."));
                } else if (isUntypedObject || isUntypedArray) {
                    out.insert(k, extractCompactStructuralHint(v.toString(), 68));
                } else {
                    out.insert(k, extractSemanticMicroHint(propName, v.toString(), 56));
                }
            }
            continue;
        }
        if (k == QLatin1String("properties") && v.isObject()) {
            if (depth > 2) continue;
            QJsonObject propsOut;
            const QJsonObject propsIn = v.toObject();
            for (auto pit = propsIn.constBegin(); pit != propsIn.constEnd(); ++pit) {
                propsOut.insert(pit.key(), pit.value().isObject()
                    ? QJsonValue(compactToolSchema(pit.value().toObject(), depth + 1, pit.key()))
                    : pit.value());
            }
            out.insert(k, propsOut);
        } else if (k == QLatin1String("items") && v.isObject()) {
            out.insert(k, compactToolSchema(v.toObject(), depth + 1, propName));
        } else if (k == QLatin1String("anyOf") && v.isArray()) {
            QJsonArray compactedBranches;
            for (const QJsonValue &br : v.toArray()) {
                compactedBranches.append(br.isObject()
                    ? QJsonValue(compactToolSchema(br.toObject(), depth, propName))
                    : br);
            }
            out.insert(k, compactedBranches);
        } else {
            out.insert(k, v);
        }
    }
    return out;
}

QHash<QString, QSet<QString>> mergedToolGroupsMap(const QList<IAiToolProvider *> &providers)
{
    QHash<QString, QSet<QString>> map = {
        {QStringLiteral("word"), {
            QStringLiteral("edit_word_document"), QStringLiteral("review_word_document"),
            QStringLiteral("generate_word_redline"), QStringLiteral("build_gost_docx"),
            QStringLiteral("merge_word_documents"), QStringLiteral("convert_to_pdf"),
            QStringLiteral("compare_document_versions"), QStringLiteral("audit_normative_references")
        }},
        {QStringLiteral("excel"), {
            QStringLiteral("audit_excel_formulas"), QStringLiteral("recalculate_excel_formulas"),
            QStringLiteral("build_excel_pro"),
            QStringLiteral("edit_excel_document"),
            QStringLiteral("merge_excel_specs"), QStringLiteral("convert_to_pdf"),
            QStringLiteral("compare_document_versions")
        }},
        {QStringLiteral("dwg_analysis"), {
            QStringLiteral("audit_dwg"), QStringLiteral("render_dwg_preview"),
            QStringLiteral("render_dwg_region"), QStringLiteral("query_dwg_spatial"),
            QStringLiteral("diff_dwg_drawings"), QStringLiteral("coordinate_project_drawings"),
            QStringLiteral("analyze_mep_network"), QStringLiteral("extract_dwg_boq"),
            QStringLiteral("extract_twin_from_dwg"),
            QStringLiteral("compare_document_versions")
        }},
        {QStringLiteral("bim"), {
            QStringLiteral("audit_ifc_model"), QStringLiteral("extract_ifc_boq"),
            QStringLiteral("diff_ifc_models"), QStringLiteral("detect_ifc_clashes"),
            QStringLiteral("convert_cad_bim"),
            QStringLiteral("build_ifc_from_twin"), QStringLiteral("slice_ifc_to_dwg"),
            QStringLiteral("render_ifc_views"), QStringLiteral("inspect_step_iges"),
            QStringLiteral("build_cad_3d"),
            QStringLiteral("inspect_project_twin"), QStringLiteral("validate_project_twin"),
            QStringLiteral("save_project_twin"), QStringLiteral("apply_twin_patch"),
            QStringLiteral("route_3d_connections"),
            QStringLiteral("diff_project_twin"), QStringLiteral("check_project_sync"),
            QStringLiteral("build_dwg_from_twin"), QStringLiteral("project_2d_elevations_and_sections"),
            QStringLiteral("build_project_package_from_twin"),
            QStringLiteral("extract_twin_from_dwg"),
            QStringLiteral("propagate_project_changes"),
            QStringLiteral("plan_project_team")
        }},
        {QStringLiteral("dwg_edit"), {
            QStringLiteral("build_dwg_drawing"), QStringLiteral("build_dwg_from_twin"),
            QStringLiteral("save_project_twin"), QStringLiteral("apply_twin_patch"),
            QStringLiteral("route_3d_connections"),
            QStringLiteral("project_2d_elevations_and_sections"), QStringLiteral("slice_ifc_to_dwg"),
            QStringLiteral("propagate_project_changes"),
            QStringLiteral("modify_dwg_geometry"),
            QStringLiteral("edit_dwg_attributes"), QStringLiteral("replace_dwg_text"),
            QStringLiteral("fix_dwg_layers"), QStringLiteral("audit_purge_dwg"),
            QStringLiteral("manage_dwg_layer_state"), QStringLiteral("write_workspace_file"),
            QStringLiteral("manage_dwg_plot_style"), QStringLiteral("package_dwg_etransmit"),
            QStringLiteral("manage_dwg_tables"), QStringLiteral("extract_dwg_data"),
            QStringLiteral("wblock_export_dwg"), QStringLiteral("inspect_cad_pattern"),
            QStringLiteral("publish_dwg_album"), QStringLiteral("convert_cad_bim"),
            QStringLiteral("render_dwg_preview"), QStringLiteral("render_dwg_region"),
            QStringLiteral("build_project_package_from_twin")
        }},
        {QStringLiteral("cad_utilities"), {
            QStringLiteral("manage_dwg_plot_style"), QStringLiteral("package_dwg_etransmit"),
            QStringLiteral("manage_dwg_tables"), QStringLiteral("extract_dwg_data"),
            QStringLiteral("wblock_export_dwg"), QStringLiteral("inspect_cad_pattern"),
            QStringLiteral("run_autocad_script")
        }},
        {QStringLiteral("expertise_pdf"), {
            QStringLiteral("inspect_pdf_booklet"), QStringLiteral("read_pdf_pages"),
            QStringLiteral("merge_pdf_files"),
            QStringLiteral("convert_to_pdf"), QStringLiteral("generate_iul_docx"),
            QStringLiteral("assemble_expertise_booklet"), QStringLiteral("assemble_volume_release"),
            QStringLiteral("audit_project_consistency"), QStringLiteral("build_revision_change_register"),
            QStringLiteral("parse_expertise_remarks"), QStringLiteral("build_expertise_response_docx"),
            QStringLiteral("audit_normative_references"), QStringLiteral("compare_document_versions"),
            QStringLiteral("query_project_graph")
        }},
        {QStringLiteral("scheduler"), {
            QStringLiteral("manage_schedule")
        }},
        {QStringLiteral("local_folders"), {
            QStringLiteral("list_attached_folder"),
            QStringLiteral("query_project_graph"),
            QStringLiteral("search_workspace_files"),
            QStringLiteral("manage_project_knowledge"),
            QStringLiteral("write_workspace_file"),
            QStringLiteral("manage_dwg_layer_state"),
            QStringLiteral("manage_dwg_plot_style"), QStringLiteral("package_dwg_etransmit"),
            QStringLiteral("manage_dwg_tables"), QStringLiteral("extract_dwg_data"),
            QStringLiteral("wblock_export_dwg"), QStringLiteral("inspect_cad_pattern")
        }}
    };

    for (IAiToolProvider *p : providers) {
        if (!p) continue;
        const QHash<QString, QSet<QString>> pg = p->toolGroups();
        for (auto it = pg.constBegin(); it != pg.constEnd(); ++it) {
            QSet<QString> &dst = map[it.key()];
            for (const QString &t : it.value()) {
                dst.insert(t);
            }
        }
    }
    // `dwg_editing` is an alias for the DWG editing group (ECO tools are also exposed there).
    if (map.contains(QStringLiteral("dwg_edit")) && !map.contains(QStringLiteral("dwg_editing"))) {
        map.insert(QStringLiteral("dwg_editing"), map.value(QStringLiteral("dwg_edit")));
    }
    return map;
}

QSet<QString> mergedProgressiveCoreTools(const QList<IAiToolProvider *> &providers)
{
    QSet<QString> core = {
        QStringLiteral("enable_tool_group"),
        QStringLiteral("read_spilled_tool_output"),
        QStringLiteral("delegate_engineering_task"),
        QStringLiteral("get_context"),
        QStringLiteral("get_domain_guide"),
        QStringLiteral("query_project_graph"),
        QStringLiteral("read_document_content"),
        QStringLiteral("inspect_document_images"),
        QStringLiteral("inspect_word_structure"),
        QStringLiteral("inspect_excel_structure"),
        QStringLiteral("inspect_dwg"),
        QStringLiteral("manage_dwg_layer_state"),
        QStringLiteral("write_workspace_file"),
        QStringLiteral("request_tool_group"),
        QStringLiteral("engineering_calc"),
        QStringLiteral("run_engineering_calc"),
        QStringLiteral("solve_engineering_notebook"),
        QStringLiteral("verify_mep_graph"),
        QStringLiteral("link_cross_source_revisions"),
        QStringLiteral("ask_user_options"),
        QStringLiteral("web_search"),
        QStringLiteral("search_web_images"),
        QStringLiteral("fetch_web_page")
    };
    for (IAiToolProvider *p : providers) {
        if (!p) continue;
        for (const QString &t : p->coreToolNames()) {
            core.insert(t);
        }
    }
    return core;
}

int levenshteinDistance(const QString &a, const QString &b)
{
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());
    if (n == 0) return m;
    if (m == 0) return n;
    QVector<int> prev(m + 1), cur(m + 1);
    for (int j = 0; j <= m; ++j) prev[j] = j;
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[j] = qMin(qMin(prev[j] + 1, cur[j - 1] + 1), prev[j - 1] + cost);
        }
        prev.swap(cur);
    }
    return prev[m];
}

const QSet<QString> &universalHeavyBackgroundTools()
{
    static const QSet<QString> kHeavyTools = {
        QStringLiteral("read_document_content"),
        QStringLiteral("inspect_document_images"),
        QStringLiteral("inspect_dwg"),
        QStringLiteral("audit_dwg"),
        QStringLiteral("render_dwg_preview"),
        QStringLiteral("render_dwg_region"),
        QStringLiteral("query_dwg_spatial"),
        QStringLiteral("diff_dwg_drawings"),
        QStringLiteral("convert_cad_bim"),
        QStringLiteral("coordinate_project_drawings"),
        QStringLiteral("analyze_mep_network"),
        QStringLiteral("publish_dwg_album"),
        QStringLiteral("extract_dwg_boq"),
        QStringLiteral("edit_word_document"),
        QStringLiteral("edit_excel_document"),
        QStringLiteral("edit_dwg_attributes"),
        QStringLiteral("replace_dwg_text"),
        QStringLiteral("fix_dwg_layers"),
        QStringLiteral("audit_purge_dwg"),
        QStringLiteral("modify_dwg_geometry"),
        QStringLiteral("manage_dwg_layer_state"),
        QStringLiteral("run_autocad_script"),
        QStringLiteral("manage_dwg_plot_style"),
        QStringLiteral("package_dwg_etransmit"),
        QStringLiteral("manage_dwg_tables"),
        QStringLiteral("extract_dwg_data"),
        QStringLiteral("wblock_export_dwg"),
        QStringLiteral("inspect_cad_pattern"),
        QStringLiteral("build_dwg_drawing"),
        QStringLiteral("build_dwg_from_twin"),
        QStringLiteral("build_project_package_from_twin"),
        QStringLiteral("project_2d_elevations_and_sections"),
        QStringLiteral("extract_twin_from_dwg"),
        QStringLiteral("propagate_project_changes"),
        QStringLiteral("build_gost_docx"),
        QStringLiteral("parse_expertise_remarks"),
        QStringLiteral("build_expertise_response_docx"),
        QStringLiteral("web_search"),
        QStringLiteral("search_web_images"),
        QStringLiteral("fetch_web_page"),
        QStringLiteral("audit_normative_references"),
        QStringLiteral("compare_document_versions"),
        QStringLiteral("inspect_pdf_booklet"),
        QStringLiteral("read_pdf_pages"),
        QStringLiteral("merge_pdf_files"),
        QStringLiteral("inspect_word_structure"),
        QStringLiteral("review_word_document"),
        QStringLiteral("generate_word_redline"),
        QStringLiteral("convert_to_pdf"),
        QStringLiteral("merge_word_documents"),
        QStringLiteral("inspect_excel_structure"),
        QStringLiteral("audit_excel_formulas"),
        QStringLiteral("recalculate_excel_formulas"),
        QStringLiteral("build_excel_pro"),
        QStringLiteral("merge_excel_specs"),
        QStringLiteral("generate_iul_docx"),
        QStringLiteral("assemble_expertise_booklet"),
        QStringLiteral("assemble_volume_release"),
        QStringLiteral("audit_project_consistency"),
        QStringLiteral("build_revision_change_register"),
        QStringLiteral("inspect_project_twin"),
        QStringLiteral("validate_project_twin"),
        QStringLiteral("diff_project_twin"),
        QStringLiteral("check_project_sync"),
        QStringLiteral("audit_ifc_model"),
        QStringLiteral("extract_ifc_boq"),
        QStringLiteral("diff_ifc_models"),
        QStringLiteral("detect_ifc_clashes"),
        QStringLiteral("build_ifc_from_twin"),
        QStringLiteral("slice_ifc_to_dwg"),
        QStringLiteral("render_ifc_views"),
        QStringLiteral("inspect_step_iges"),
        QStringLiteral("build_cad_3d")
    };
    return kHeavyTools;
}

QString defaultScopedSqlitePath(const QString &prefix, const QString &scopeKey)
{
    const QByteArray hash = QCryptographicHash::hash(scopeKey.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    const QString dir = QDir::temp().filePath(QStringLiteral("aicore_w315_db"));
    QDir().mkpath(dir);
    return QDir(dir).filePath(QStringLiteral("%1_%2.sqlite").arg(prefix, QString::fromLatin1(hash)));
}

bool isDirInsideAllowedRoots(const QString &candidatePath, const QStringList &allowedRoots)
{
    if (allowedRoots.isEmpty()) return true;
    QStringList roots;
    for (const QString &root : allowedRoots) roots << AiFileBoundaryPolicy::realPath(root);
    roots.removeAll(QString());
    return AiFileBoundaryPolicy::isCanonicalPathInsideRoots(AiFileBoundaryPolicy::realPath(candidatePath), roots);
}

/// Places where the model may name its own database: the attached folders and the temporary folder.
bool isDatabasePathAllowed(const QString &dbPath, const AiToolExecutionContext &ctx)
{
    if (ctx.isTrustedCaller && ctx.trustedAllowedFolders.isEmpty()) return true;
    const QString canon = AiFileBoundaryPolicy::resolveCanonicalPath(dbPath, false);
    QStringList roots;
    for (const QString &r : ctx.trustedAllowedFolders + QStringList{QDir::tempPath()}) {
        roots << AiFileBoundaryPolicy::resolveCanonicalPath(r, false);
    }
    roots.removeAll(QString());
    return !canon.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(canon, roots);
}

QJsonObject execQueryProjectGraphTool(const QJsonObject &arguments, const AiToolExecutionContext &ctx)
{
    const QString mode = arguments.value(QStringLiteral("mode")).toString(QStringLiteral("search")).trimmed().toLower();
    const int projectId = arguments.value(QStringLiteral("project_id")).toInt(0);
    QString projectDir = arguments.value(QStringLiteral("project_dir")).toString().trimmed();
    if (projectDir.isEmpty()) projectDir = arguments.value(QStringLiteral("folder_path")).toString().trimmed();
    if (projectDir.isEmpty()) projectDir = arguments.value(QStringLiteral("dir_path")).toString().trimmed();
    if (projectDir.isEmpty() && projectId <= 0 && !ctx.trustedAllowedFolders.isEmpty()) {
        projectDir = ctx.trustedAllowedFolders.first();
    }

    if (projectDir.isEmpty() && projectId <= 0) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Specify project_dir (or attach a project folder) or project_id for query_project_graph.")}
        };
    }

    // Verify projectDir against trustedAllowedFolders if present
    if (!projectDir.isEmpty() && !ctx.trustedAllowedFolders.isEmpty() &&
        !isDirInsideAllowedRoots(projectDir, ctx.trustedAllowedFolders)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Access denied: project_dir is outside allowed workspace folders.")}
        };
    }

    QString dbPath = arguments.value(QStringLiteral("graph_db_path")).toString().trimmed();
    if (!dbPath.isEmpty()) {
        if (!isDatabasePathAllowed(dbPath, ctx)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("graph_db_path '%1' is outside allowed workspace/temp directories.").arg(dbPath)}
            };
        }
    } else {
        const QString keySrc = projectId > 0
            ? QStringLiteral("host_project:%1").arg(projectId)
            : AiProjectSemanticGraph::canonicalDocKeyForFile(projectDir);
        const QString hash = QString::fromLatin1(
            QCryptographicHash::hash(keySrc.toUtf8(), QCryptographicHash::Sha1).toHex().left(16));
        QString baseTmp = AiHostRegistry::host() ? AiHostRegistry::host()->tempDataDir().trimmed() : QString();
        if (baseTmp.isEmpty()) baseTmp = QDir::tempPath();
        const QString cacheDir = QDir(baseTmp).filePath(QStringLiteral("aicore_project_graph_cache"));
        QDir().mkpath(cacheDir);
        dbPath = QDir(cacheDir).filePath(QStringLiteral("graph_%1.sqlite").arg(hash));
    }

    AiProjectSemanticGraph graph(dbPath);
    AiProjectGraphIndexOptions idxOpts;
    AiProjectGraphIndexStats idxStats;
    if (projectId > 0) {
        idxStats = graph.indexHostProject(AiHostRegistry::host(), projectId, QString(), idxOpts);
    } else {
        idxStats = graph.indexDirectory(projectDir, idxOpts);
    }
    if (!idxStats.ok) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("cancelled"), idxStats.cancelled},
            {QStringLiteral("error"), idxStats.error.isEmpty() ? QStringLiteral("Project graph indexing failed.") : idxStats.error}
        };
    }

    if (mode == QLatin1String("reindex")) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), idxStats.toJson()}
        };
    }

    if (mode == QLatin1String("health_and_revisions") || mode == QLatin1String("health")) {
        const AiGraphHealthReport rep = graph.checkHealthAndRevisions();
        QJsonObject payload = rep.toJson();
        payload.insert(QStringLiteral("index_stats"), idxStats.toJson());
        return QJsonObject{
            {QStringLiteral("ok"), rep.ok},
            {QStringLiteral("result"), payload},
            {QStringLiteral("error"), rep.error}
        };
    }

    const QString query = arguments.value(QStringLiteral("query")).toString(
        arguments.value(QStringLiteral("target")).toString(
            arguments.value(QStringLiteral("target_file")).toString())).trimmed();

    if (mode == QLatin1String("impact")) {
        if (query.isEmpty()) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("query (entity mark, code, axis, or file path) is required for mode='impact'.")}
            };
        }
        AiGraphImpactRequest iReq;
        iReq.target = query;
        iReq.maxHops = arguments.value(QStringLiteral("max_hops")).toInt(2);
        const AiGraphImpactResult iRes = graph.analyzeImpact(iReq);
        QJsonObject payload = iRes.toJson();
        payload.insert(QStringLiteral("index_stats"), idxStats.toJson());
        return QJsonObject{
            {QStringLiteral("ok"), iRes.ok},
            {QStringLiteral("result"), payload},
            {QStringLiteral("error"), iRes.error}
        };
    }

    // Default: "search"
    if (query.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("query is required for mode='search'.")}
        };
    }
    AiGraphSearchRequest sReq;
    sReq.query = query;
    sReq.limit = arguments.value(QStringLiteral("limit")).toInt(25);
    for (const QJsonValue &kv : arguments.value(QStringLiteral("entity_kinds")).toArray()) {
        const QString ks = kv.toString().trimmed();
        if (!ks.isEmpty()) sReq.entityKinds.append(ks);
    }
    const AiGraphSearchResult sRes = graph.search(sReq);
    QJsonObject payload = sRes.toJson();
    payload.insert(QStringLiteral("index_stats"), idxStats.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), sRes.ok},
        {QStringLiteral("result"), payload},
        {QStringLiteral("error"), sRes.error}
    };
}

QJsonObject execSearchWorkspaceFilesTool(const QJsonObject &arguments, const AiToolExecutionContext &ctx)
{
    const QString action = arguments.value(QStringLiteral("action")).toString(QStringLiteral("search")).trimmed().toLower();
    const QString query = arguments.value(QStringLiteral("query")).toString().trimmed();
    const bool reindex = arguments.value(QStringLiteral("reindex")).toBool(false);
    const int limit = qBound(1, arguments.value(QStringLiteral("limit")).toInt(15), 100);
    const QString extFilter = arguments.value(QStringLiteral("extension")).toString().trimmed().toLower().remove(QLatin1Char('.'));

    QStringList dirs;
    const QString singleDir = arguments.value(QStringLiteral("dir_path")).toString().trimmed();
    if (!singleDir.isEmpty()) dirs.append(singleDir);
    for (const QJsonValue &dv : arguments.value(QStringLiteral("directories")).toArray()) {
        const QString d = dv.toString().trimmed();
        if (!d.isEmpty() && !dirs.contains(d)) dirs.append(d);
    }
    if (dirs.isEmpty()) dirs = ctx.trustedAllowedFolders;

    const QStringList allowedRoots = ctx.trustedAllowedFolders;
    for (const QString &d : dirs) {
        if (!allowedRoots.isEmpty() && !isDirInsideAllowedRoots(d, allowedRoots)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Directory '%1' is outside attached workspace folders.").arg(d)}
            };
        }
    }

    QString dbPath = arguments.value(QStringLiteral("db_path")).toString().trimmed();
    if (!dbPath.isEmpty()) {
        if (!isDatabasePathAllowed(dbPath, ctx)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("db_path '%1' is outside allowed workspace/temp directories.").arg(dbPath)}
            };
        }
    } else {
        QStringList keyParts = dirs;
        keyParts.sort();
        dbPath = defaultScopedSqlitePath(QStringLiteral("archive"), keyParts.join(QLatin1Char('|')));
    }

    bool fts5Avail = false;
    QString err;
    if (!AiArchiveIndex::ensureInitialized(dbPath, &fts5Avail, &err)) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }

    auto buildExtensionSet = [&]() -> QSet<QString> {
        QSet<QString> set;
        for (const QJsonValue &ev : arguments.value(QStringLiteral("extensions")).toArray()) {
            const QString e = ev.toString().trimmed().toLower().remove(QLatin1Char('.'));
            if (!e.isEmpty()) set.insert(e);
        }
        if (set.isEmpty()) {
            set = {
                QStringLiteral("txt"), QStringLiteral("md"), QStringLiteral("json"),
                QStringLiteral("csv"), QStringLiteral("xml"), QStringLiteral("ifc"),
                QStringLiteral("docx"), QStringLiteral("xlsx"), QStringLiteral("pdf"),
                QStringLiteral("dwg"), QStringLiteral("dxf")
            };
        }
        return set;
    };

    int indexedCount = 0;
    const AiArchiveStats beforeStats = AiArchiveIndex::stats(0, dbPath);
    const bool shouldIndex = (action == QLatin1String("index")) || reindex ||
                             (action == QLatin1String("search") && (!dirs.isEmpty()) && (beforeStats.totalDocs == 0 || !singleDir.isEmpty() || arguments.contains(QStringLiteral("directories"))));
    if (shouldIndex) {
        const QSet<QString> allowedExts = buildExtensionSet();
        const QHash<QString, QString> existingVers = reindex ? QHash<QString, QString>{} : AiArchiveIndex::loadIndexedVersions(0, dbPath);
        QList<AiArchiveDocRecord> batch;
        for (const QString &d : dirs) {
            QDir dir(d);
            if (!dir.exists()) continue;
            QStringList found;
            AiFileBoundaryPolicy::walkTree(dir.absolutePath(), QDir::Files, [&found](const QFileInfo &f) { found << f.filePath(); return true; });
            for (const QString &fp : std::as_const(found)) {
                const QFileInfo fi(fp);
                const QString ext = fi.suffix().toLower();
                if (!allowedExts.contains(ext)) continue;
                if (!isDirInsideAllowedRoots(fp, allowedRoots.isEmpty() ? dirs : allowedRoots)) continue; // a link leading out
                const QString docKey = QStringLiteral("ws:%1").arg(fi.absoluteFilePath());
                const QString verTag = QStringLiteral("%1:%2").arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch());
                if (!reindex && existingVers.value(docKey) == verTag) continue;

                QString text;
                if (ext == QLatin1String("txt") || ext == QLatin1String("md") || ext == QLatin1String("json") ||
                    ext == QLatin1String("csv") || ext == QLatin1String("xml") || ext == QLatin1String("ifc")) {
                    QFile f(fp);
                    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
                        text = QString::fromUtf8(f.read(512 * 1024));
                    }
                } else {
                    const QJsonObject rc = AiCadOfficeEngine::readDocumentContent(QJsonObject{
                        {QStringLiteral("file_path"), fp},
                        {QStringLiteral("full_read"), true}
                    });
                    if (rc.value(QStringLiteral("ok")).toBool()) {
                        text = AiArchiveIndex::flattenReadResultToText(rc);
                    }
                }
                if (text.trimmed().isEmpty()) continue;

                AiArchiveDocRecord rec;
                rec.docKey = docKey;
                rec.sourceType = QStringLiteral("workspace_file");
                rec.sourceId = 0;
                rec.projectId = 0;
                rec.projectName = dir.dirName();
                rec.versionTag = verTag;
                rec.title = fi.fileName();
                rec.section = dir.relativeFilePath(fi.absolutePath());
                rec.extension = ext;
                rec.content = fi.absoluteFilePath() + QLatin1Char('\n') + text;
                batch.append(rec);
            }
        }
        if (!batch.isEmpty()) {
            if (!AiArchiveIndex::upsertDocuments(batch, dbPath, &err)) {
                return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
            }
            indexedCount = batch.size();
        }
    }

    const AiArchiveStats st = AiArchiveIndex::stats(0, dbPath);
    if (action == QLatin1String("stats") || action == QLatin1String("index")) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("action"), action},
                {QStringLiteral("indexed_files"), indexedCount},
                {QStringLiteral("total_docs"), st.totalDocs},
                {QStringLiteral("total_chars"), st.totalChars},
                {QStringLiteral("fts5_available"), st.fts5Available},
                {QStringLiteral("db_path"), st.dbPath}
            }}
        };
    }

    if (query.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Parameter 'query' is required for action='search'.")}
        };
    }
    bool usedFts5 = false;
    const QList<AiArchiveSearchHit> hits = AiArchiveIndex::search(query, 0, extFilter, QString(), limit, dbPath, &usedFts5, &err);
    if (!err.isEmpty()) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }
    QJsonArray hitsArr;
    for (const AiArchiveSearchHit &h : hits) {
        QString filePath = h.docKey;
        if (filePath.startsWith(QStringLiteral("ws:"))) filePath = filePath.mid(3);
        hitsArr.append(QJsonObject{
            {QStringLiteral("file_path"), filePath},
            {QStringLiteral("title"), h.title},
            {QStringLiteral("extension"), h.extension},
            {QStringLiteral("snippet"), h.snippet},
            {QStringLiteral("score"), h.score}
        });
    }
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), QJsonObject{
            {QStringLiteral("query"), query},
            {QStringLiteral("indexed_files"), indexedCount},
            {QStringLiteral("total_docs"), st.totalDocs},
            {QStringLiteral("used_fts5"), usedFts5},
            {QStringLiteral("hits"), hitsArr}
        }}
    };
}

QJsonObject execManageProjectKnowledgeTool(const QJsonObject &arguments, const AiToolExecutionContext &ctx)
{
    const QString action = arguments.value(QStringLiteral("action")).toString().trimmed().toLower();
    const QString projectId = arguments.value(QStringLiteral("project_id")).toString(QStringLiteral("default")).trimmed();
    QString dbPath = arguments.value(QStringLiteral("db_path")).toString().trimmed();
    if (!dbPath.isEmpty()) {
        if (!isDatabasePathAllowed(dbPath, ctx)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("db_path '%1' is outside allowed workspace/temp directories.").arg(dbPath)}
            };
        }
    } else {
        QStringList keyParts = ctx.trustedAllowedFolders;
        keyParts.sort();
        dbPath = defaultScopedSqlitePath(QStringLiteral("knowledge"), keyParts.join(QLatin1Char('|')) + QLatin1Char('#') + projectId);
    }

    AiProjectKnowledgeIndex idx(dbPath);
    QString err;
    if (!idx.ensureInitialized(&err)) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }

    if (action == QLatin1String("upsert")) {
        const QString entryId = arguments.value(QStringLiteral("entry_id")).toString().trimmed();
        const QString content = arguments.value(QStringLiteral("content")).toString().trimmed();
        if (entryId.isEmpty() || content.isEmpty()) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Parameters 'entry_id' and 'content' are required for upsert.")}
            };
        }
        AiVersionedKnowledgeEntry entry;
        entry.entryId = entryId;
        entry.projectId = projectId;
        entry.title = arguments.value(QStringLiteral("title")).toString(entryId).trimmed();
        entry.marks = arguments.value(QStringLiteral("marks")).toString().trimmed();
        entry.content = content;
        entry.confirmed = true;
        const QString srcRef = arguments.value(QStringLiteral("source_ref")).toString().trimmed();
        if (!srcRef.isEmpty()) {
            entry.sourceRef.logicalId = QFileInfo(srcRef).fileName();
            entry.sourceRef.displayPath = srcRef;
            entry.sourceRef.sha256 = QStringLiteral("ref");
        }
        int assignedVer = 0;
        if (!idx.upsertEntry(entry, &assignedVer, &err)) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("action"), QStringLiteral("upsert")},
                {QStringLiteral("project_id"), projectId},
                {QStringLiteral("entry_id"), entryId},
                {QStringLiteral("version"), assignedVer},
                {QStringLiteral("db_path"), dbPath}
            }}
        };
    }

    if (action == QLatin1String("query")) {
        const QString query = arguments.value(QStringLiteral("query")).toString().trimmed();
        if (query.isEmpty()) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Parameter 'query' is required for query.")}
            };
        }
        const int maxResults = qBound(1, arguments.value(QStringLiteral("max_results")).toInt(5), 50);
        AiKnowledgeQueryStats stats;
        const QList<AiKnowledgeQueryHit> hits = idx.query(projectId, query, {}, 0, maxResults, 50, &stats);
        QJsonArray arr;
        for (const AiKnowledgeQueryHit &h : hits) {
            arr.append(QJsonObject{
                {QStringLiteral("entry"), h.entry.toJson()},
                {QStringLiteral("score"), h.score},
                {QStringLiteral("matched_via_fts5"), h.matchedViaFts5},
                {QStringLiteral("snippet"), h.snippet}
            });
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("action"), QStringLiteral("query")},
                {QStringLiteral("project_id"), projectId},
                {QStringLiteral("used_fts5"), stats.usedFts5},
                {QStringLiteral("hits"), arr}
            }}
        };
    }

    if (action == QLatin1String("history")) {
        const QString entryId = arguments.value(QStringLiteral("entry_id")).toString().trimmed();
        if (entryId.isEmpty()) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Parameter 'entry_id' is required for history.")}
            };
        }
        const QList<AiVersionedKnowledgeEntry> hist = idx.historyForEntry(projectId, entryId);
        QJsonArray arr;
        for (const AiVersionedKnowledgeEntry &e : hist) arr.append(e.toJson());
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("action"), QStringLiteral("history")},
                {QStringLiteral("project_id"), projectId},
                {QStringLiteral("entry_id"), entryId},
                {QStringLiteral("versions"), arr}
            }}
        };
    }

    if (action == QLatin1String("revert")) {
        const QString entryId = arguments.value(QStringLiteral("entry_id")).toString().trimmed();
        const int targetVer = arguments.value(QStringLiteral("target_version")).toInt(0);
        if (entryId.isEmpty() || targetVer <= 0) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Parameters 'entry_id' and 'target_version' (>0) are required for revert.")}
            };
        }
        if (!idx.revertKnowledgeVersion(projectId, entryId, targetVer, &err)) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("action"), QStringLiteral("revert")},
                {QStringLiteral("project_id"), projectId},
                {QStringLiteral("entry_id"), entryId},
                {QStringLiteral("reverted_to_version"), targetVer}
            }}
        };
    }

    return QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"), QStringLiteral("Unknown action '%1' (expected upsert|query|history|revert).").arg(action)}
    };
}

QJsonArray scanRevisionDirEntries(const QString &dirPath)
{
    QJsonArray out;
    QDir root(dirPath);
    if (!root.exists()) return out;
    static const QSet<QString> kAuditExts = {
        QStringLiteral("dwg"), QStringLiteral("dxf"), QStringLiteral("xlsx"),
        QStringLiteral("xls"), QStringLiteral("docx"), QStringLiteral("doc"),
        QStringLiteral("rtf"), QStringLiteral("pdf")
    };
    AiFileBoundaryPolicy::walkTree(root.absolutePath(), QDir::Files, [&](const QFileInfo &fi) {
        const QString fp = fi.filePath();
        if (!kAuditExts.contains(fi.suffix().toLower())) return true;
        const QString rel = root.relativeFilePath(fp);
        out.append(QJsonObject{
            {QStringLiteral("file_path"), fp},
            {QStringLiteral("relative_path"), rel},
            {QStringLiteral("logical_id"), rel}
        });
        return true;
    });
    return out;
}

QJsonObject execBuildRevisionChangeRegisterTool(const QJsonObject &arguments)
{
    AiChangeRegisterRequest req;
    req.previousRootDir = arguments.value(QStringLiteral("previous_dir")).toString().trimmed();
    req.currentRootDir = arguments.value(QStringLiteral("current_dir")).toString().trimmed();
    if (!arguments.value(QStringLiteral("previous_label")).toString().trimmed().isEmpty()) {
        req.previousLabel = arguments.value(QStringLiteral("previous_label")).toString().trimmed();
    }
    if (!arguments.value(QStringLiteral("current_label")).toString().trimmed().isEmpty()) {
        req.currentLabel = arguments.value(QStringLiteral("current_label")).toString().trimmed();
    }
    req.previousEntries = arguments.value(QStringLiteral("previous_entries")).toArray();
    req.currentEntries = arguments.value(QStringLiteral("current_entries")).toArray();
    if (req.previousEntries.isEmpty() && !req.previousRootDir.isEmpty()) {
        if (!QDir(req.previousRootDir).exists()) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("previous_dir does not exist: %1").arg(req.previousRootDir)}
            };
        }
        req.previousEntries = scanRevisionDirEntries(req.previousRootDir);
    }
    if (req.currentEntries.isEmpty() && !req.currentRootDir.isEmpty()) {
        if (!QDir(req.currentRootDir).exists()) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("current_dir does not exist: %1").arg(req.currentRootDir)}
            };
        }
        req.currentEntries = scanRevisionDirEntries(req.currentRootDir);
    }
    if (!arguments.value(QStringLiteral("counting_scope")).toString().trimmed().isEmpty()) {
        req.countingScope = arguments.value(QStringLiteral("counting_scope")).toString().trimmed();
    }
    req.dedupPaperRepeats = arguments.value(QStringLiteral("dedup_paper_repeats")).toBool(false);
    req.projectDictionary = arguments.value(QStringLiteral("project_dictionary")).toObject();
    req.allowedUnits = arguments.value(QStringLiteral("allowed_units")).toArray();
    req.checkNorms = arguments.value(QStringLiteral("check_norms")).toBool(true);
    req.checkDwgClashes = arguments.value(QStringLiteral("check_dwg_clashes")).toBool(false);
    req.previousRegisterJson = arguments.value(QStringLiteral("previous_register_json")).toObject();

    if (req.currentEntries.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("No files found in current_dir / current_entries for change register.")}
        };
    }

    const AiChangeRegisterResult res = AiChangeRegisterService::run(req);
    if (!res.ok) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), res.error.isEmpty() ? QStringLiteral("Failed to build revision change register.") : res.error},
            {QStringLiteral("result"), res.registerJson}
        };
    }

    QString outJson = arguments.value(QStringLiteral("output_json_path")).toString().trimmed();
    QString outXlsx = arguments.value(QStringLiteral("output_xlsx_path")).toString().trimmed();
    const QString genericOut = arguments.value(QStringLiteral("output_path")).toString().trimmed();
    if (!genericOut.isEmpty()) {
        if (genericOut.endsWith(QStringLiteral(".xlsx"), Qt::CaseInsensitive) && outXlsx.isEmpty()) outXlsx = genericOut;
        else if (outJson.isEmpty()) outJson = genericOut;
    }

    QJsonObject resultObj = res.registerJson;
    resultObj.insert(QStringLiteral("verification_status"), res.verificationStatus);
    resultObj.insert(QStringLiteral("open_remarks_count"), res.openRemarksCount);
    resultObj.insert(QStringLiteral("new_remarks_count"), res.newRemarksCount);
    resultObj.insert(QStringLiteral("recurring_remarks_count"), res.recurringRemarksCount);
    resultObj.insert(QStringLiteral("closed_remarks_count"), res.closedRemarksCount);

    QString exportErr;
    if (!outJson.isEmpty()) {
        if (!AiChangeRegisterService::exportJson(res.registerJson, outJson, &exportErr)) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), exportErr}};
        }
        resultObj.insert(QStringLiteral("output_json_path"), outJson);
    }
    if (!outXlsx.isEmpty()) {
        if (!AiChangeRegisterService::exportXlsx(res.registerJson, outXlsx, &exportErr)) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), exportErr}};
        }
        resultObj.insert(QStringLiteral("output_xlsx_path"), outXlsx);
    }

    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), resultObj}};
}

QJsonObject execGenerateWordRedlineTool(const QJsonObject &arguments)
{
    AiWordRedlineRequest req;
    req.oldDocxPath = arguments.value(QStringLiteral("old_file_path")).toString().trimmed();
    req.newDocxPath = arguments.value(QStringLiteral("new_file_path")).toString().trimmed();
    req.outputRedlinePath = arguments.value(QStringLiteral("output_path")).toString().trimmed();
    req.author = arguments.value(QStringLiteral("author")).toString(QStringLiteral("AiCore")).trimmed();
    if (req.author.isEmpty()) req.author = QStringLiteral("AiCore");
    req.overwriteDest = arguments.value(QStringLiteral("overwrite_dest")).toBool(false);

    AiWordRedlineResult res;
    if (!AiWordDiffRedlineEngine::generateRedlineDocx(req, res) || !res.ok) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), res.error.isEmpty() ? QStringLiteral("Не удалось сформировать Redline DOCX.") : res.error},
            {QStringLiteral("result"), res.toJson()}
        };
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), res.toJson()}};
}

QJsonObject execRecalculateExcelFormulasTool(const QJsonObject &arguments)
{
    const QString filePath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    const QString outPath = arguments.value(QStringLiteral("output_path")).toString().trimmed();
    const QJsonArray editsArr = arguments.value(QStringLiteral("edits")).toArray();

    if (!outPath.isEmpty()) {
        AiExcelTargetedEditRequest req;
        req.sourcePath = filePath;
        req.outputPath = outPath;
        req.overwriteDest = arguments.value(QStringLiteral("overwrite_dest")).toBool(false);
        req.updateComputedCaches = true;
        for (const QJsonValue &ev : editsArr) {
            const QJsonObject eo = ev.toObject();
            AiExcelCellEditOp op;
            op.sheetName = eo.value(QStringLiteral("sheet_name")).toString();
            op.cellRef = eo.value(QStringLiteral("cell_ref")).toString();
            if (eo.contains(QStringLiteral("formula")) && !eo.value(QStringLiteral("formula")).toString().isEmpty()) {
                op.kind = AiExcelCellEditOp::Kind::SetFormula;
                op.formula = eo.value(QStringLiteral("formula")).toString();
            } else if (eo.contains(QStringLiteral("text_value"))) {
                op.kind = AiExcelCellEditOp::Kind::SetText;
                op.textValue = eo.value(QStringLiteral("text_value")).toString();
            } else {
                // A missing or unreadable number must not become 0 in the file.
                const QJsonValue nv = eo.value(QStringLiteral("number_value"));
                bool ok = nv.isDouble();
                op.kind = AiExcelCellEditOp::Kind::SetNumber;
                op.numberValue = ok ? nv.toDouble() : nv.toString().trimmed().toDouble(&ok);
                if (!ok || !std::isfinite(op.numberValue)) {
                    return QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error"), QStringLiteral("Правка ячейки «%1» отклонена, файл не записан: укажите number_value числом, text_value или formula.").arg(op.cellRef)}
                    };
                }
            }
            req.edits.append(op);
        }
        AiExcelTargetedEditResult res;
        if (!AiExcelFormulaEvaluator::applyTargetedEdits(req, res) || !res.ok) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), res.error.isEmpty() ? QStringLiteral("Ошибка пересчёта правок Excel.") : res.error},
                {QStringLiteral("result"), res.toJson()}
            };
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), res.toJson()}};
    }

    AiExcelWorkbookEvalReport rep;
    QString err;
    if (!AiExcelFormulaEvaluator::evaluateFile(filePath, rep, &err) || !rep.ok) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), !rep.error.isEmpty() ? rep.error : err},
            {QStringLiteral("result"), rep.toJson()}
        };
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), rep.toJson()}};
}

QJsonObject execReadPdfPagesTool(const QJsonObject &arguments)
{
    AiPdfReadRequest req;
    req.filePath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    req.pageRange = arguments.value(QStringLiteral("page_range")).toString().trimmed();
    req.enableOcr = arguments.value(QStringLiteral("enable_ocr")).toBool(true);
    req.renderDpi = arguments.value(QStringLiteral("render_dpi")).toInt(150);
    req.rotationDegrees = arguments.value(QStringLiteral("rotation_degrees")).toInt(-1);
    req.includeVisionImages = arguments.value(QStringLiteral("include_vision_images")).toBool(false);
    req.ocrLanguages = arguments.value(QStringLiteral("ocr_languages")).toString().trimmed();

    const QJsonValue cropVal = arguments.value(QStringLiteral("crop_rect"));
    if (cropVal.isArray()) {
        const QJsonArray ca = cropVal.toArray();
        if (ca.size() == 4) {
            req.cropNormalizedRect = QRectF(ca.at(0).toDouble(), ca.at(1).toDouble(),
                                            ca.at(2).toDouble(), ca.at(3).toDouble());
        }
    } else if (cropVal.isObject()) {
        const QJsonObject co = cropVal.toObject();
        req.cropNormalizedRect = QRectF(
            co.value(QStringLiteral("x")).toDouble(),
            co.value(QStringLiteral("y")).toDouble(),
            co.value(QStringLiteral("width")).toDouble(co.value(QStringLiteral("w")).toDouble()),
            co.value(QStringLiteral("height")).toDouble(co.value(QStringLiteral("h")).toDouble()));
    }

    AiPdfReadResult out;
    if (!AiPdfDocumentReader::readPdf(req, out) || !out.ok) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), out.error.isEmpty() ? QStringLiteral("Не удалось прочитать PDF.") : out.error},
            {QStringLiteral("result"), out.toJson()}
        };
    }
    QJsonObject resJson = out.toJson();
    if (!out.visionImages.isEmpty()) {
        resJson.insert(QStringLiteral("_vision_images"), out.visionImages);
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), resJson}};
}

QJsonObject execReadSpilledToolOutput(const QJsonObject &arguments)
{
    const QString spillId = arguments.value(QStringLiteral("spill_id")).toString().trimmed();
    static const QRegularExpression validSpillIdRe(QStringLiteral("^[A-Za-z0-9_-]{1,100}$"));
    if (!validSpillIdRe.match(spillId).hasMatch()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Некорректный spill_id '%1'. Разрешены только символы [A-Za-z0-9_-], длина 1..100.").arg(spillId)}
        };
    }
    const QString spillDirRaw = arguments.value(QStringLiteral("_spill_dir")).toString().trimmed();
    if (spillDirRaw.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Каталог spill-файлов текущей сессии не настроен (sessionSpillDir пуст).")}
        };
    }
    const QFileInfo dirFi(spillDirRaw);
    if (!dirFi.exists() || !dirFi.isDir()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Каталог spill-файлов текущей сессии не существует.")}
        };
    }
    const QString canonDir = dirFi.canonicalFilePath();
    if (canonDir.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Не удалось определить канонический путь каталога spill-файлов.")}
        };
    }
    const QString candidate = QDir(canonDir).filePath(spillId + QStringLiteral(".txt"));
    const QFileInfo fileFi(candidate);
    if (!fileFi.exists()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Spill-файл с идентификатором '%1' не найден в текущей сессии.").arg(spillId)}
        };
    }
    if (fileFi.isSymLink()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Доступ к символической ссылке в каталоге spill-файлов запрещён.")}
        };
    }
    const QString canonFile = fileFi.canonicalFilePath();
    const QString canonPrefix = canonDir.endsWith(QLatin1Char('/')) ? canonDir : (canonDir + QLatin1Char('/'));
    if (canonFile.isEmpty() || !canonFile.startsWith(canonPrefix,
#ifdef Q_OS_WIN
                                                      Qt::CaseInsensitive
#else
                                                      Qt::CaseSensitive
#endif
                                                      )) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Доступ за пределы каталога spill-файлов текущей сессии запрещён.")}
        };
    }
    QFile f(canonFile);
    if (!f.open(QIODevice::ReadOnly)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Не удалось открыть spill-файл '%1': %2").arg(spillId, f.errorString())}
        };
    }
    const QString fullText = QString::fromUtf8(f.readAll());
    f.close();

    const int totalChars = fullText.size();
    int offset = qMax(0, arguments.value(QStringLiteral("offset_chars")).toInt(0));
    const int maxChars = qBound(256, arguments.value(QStringLiteral("max_chars")).toInt(12000), 40000);
    if (offset > totalChars) offset = totalChars;
    if (offset > 0 && offset < totalChars && fullText.at(offset).isLowSurrogate()) {
        --offset;
    }
    int end = qMin(totalChars, offset + maxChars);
    if (end > offset && end < totalChars && fullText.at(end - 1).isHighSurrogate()) {
        --end;
    }
    const QString chunk = fullText.mid(offset, end - offset);
    const bool hasMore = end < totalChars;
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), QJsonObject{
            {QStringLiteral("spill_id"), spillId},
            {QStringLiteral("total_chars"), totalChars},
            {QStringLiteral("offset_chars"), offset},
            {QStringLiteral("returned_chars"), chunk.size()},
            {QStringLiteral("has_more"), hasMore},
            {QStringLiteral("next_offset_chars"), hasMore ? end : totalChars},
            {QStringLiteral("content"), chunk}
        }}
    };
}

QJsonObject execReadDocumentContentRouting(const QJsonObject &arguments)
{
    if (arguments.contains(QStringLiteral("spill_id"))) {
        return execReadSpilledToolOutput(arguments);
    }
    if (arguments.value(QStringLiteral("parse_remarks")).toBool(false)) {
        return AiCadOfficeEngine::parseExpertiseRemarks(arguments);
    }
    const QString filePath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    const bool isPdf = filePath.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive);
    const bool wantsPdfTables =
        arguments.value(QStringLiteral("extract_tables")).toBool(false) ||
        !arguments.value(QStringLiteral("page_range")).toString().trimmed().isEmpty() ||
        arguments.contains(QStringLiteral("crop_rect")) ||
        arguments.value(QStringLiteral("rotation_degrees")).toInt(-1) >= 0;

    if (isPdf && wantsPdfTables) {
        QJsonObject pdfArgs = arguments;
        int pageTotal = 0; // start_page and max_pages are a window, not an exact range
        if (arguments.contains(QStringLiteral("start_page")) || arguments.contains(QStringLiteral("max_pages"))) {
            QPdfDocument probe;
            if (AiPdfDocumentReader::ensurePdfRuntime() && probe.load(filePath) == QPdfDocument::Error::None) pageTotal = probe.pageCount();
        }
        if (pdfArgs.value(QStringLiteral("page_range")).toString().trimmed().isEmpty() &&
            (arguments.contains(QStringLiteral("start_page")) || arguments.contains(QStringLiteral("max_pages")))) {
            const int sp = qMax(1, arguments.value(QStringLiteral("start_page")).toInt(1));
            const int mp = arguments.value(QStringLiteral("max_pages")).toInt(0);
            int last = mp > 0 ? sp + mp - 1 : pageTotal;
            if (pageTotal > 0) last = qMin(last, pageTotal);
            if (mp > 0 || sp > 1) {
                pdfArgs.insert(QStringLiteral("page_range"),
                               last <= sp ? QString::number(sp) : QStringLiteral("%1-%2").arg(sp).arg(last));
            }
        }
        if (!pdfArgs.contains(QStringLiteral("include_vision_images")) &&
            arguments.contains(QStringLiteral("crop_rect"))) {
            pdfArgs.insert(QStringLiteral("include_vision_images"),
                           arguments.value(QStringLiteral("include_vision_for_scans")).toBool(true));
        }
        return execReadPdfPagesTool(pdfArgs);
    }
    return AiCadOfficeEngine::readDocumentContent(arguments);
}

QJsonObject execAssembleVolumeReleaseTool(const QJsonObject &arguments)
{
    AiVolumeReleaseRequest req;
    req.volumeCode = arguments.value(QStringLiteral("volume_code")).toString().trimmed();
    req.projectName = arguments.value(QStringLiteral("project_name")).toString().trimmed();
    req.outputDir = arguments.value(QStringLiteral("output_dir")).toString().trimmed();
    req.volumeBaseName = arguments.value(QStringLiteral("volume_base_name")).toString().trimmed();
    req.overwriteDest = arguments.value(QStringLiteral("overwrite_dest")).toBool(false);
    req.frontMatter.titlePage = arguments.value(QStringLiteral("title_page")).toBool(false);
    req.frontMatter.tableOfContents = arguments.value(QStringLiteral("table_of_contents")).toBool(false);
    req.frontMatter.stampPageNumbers = arguments.value(QStringLiteral("stamp_page_numbers")).toBool(false);
    req.frontMatter.pageNumberCorner = arguments.value(QStringLiteral("page_number_corner")).toString().trimmed();
    const QString prof = arguments.value(QStringLiteral("standards_profile")).toString().trimmed();
    if (!prof.isEmpty()) req.frontMatter.standardsProfile = prof;
    req.frontMatter.volumeTitle = arguments.value(QStringLiteral("volume_title")).toString().trimmed();
    req.frontMatter.organization = arguments.value(QStringLiteral("organization")).toString().trimmed();
    req.frontMatter.stage = arguments.value(QStringLiteral("stage")).toString().trimmed();
    req.frontMatter.chiefEngineer = arguments.value(QStringLiteral("chief_engineer")).toString().trimmed();
    req.frontMatter.releaseYear = arguments.value(QStringLiteral("release_year")).toVariant().toString().trimmed();

    int seq = 1;
    for (const QJsonValue &v : arguments.value(QStringLiteral("entries")).toArray()) {
        const QJsonObject eo = v.toObject();
        AiVolumeArtifactEntry e;
        e.artifactId = eo.value(QStringLiteral("artifact_id")).toString();
        if (e.artifactId.isEmpty()) e.artifactId = QStringLiteral("item_%1").arg(seq);
        e.kind = eo.value(QStringLiteral("kind")).toString(QStringLiteral("pdf")).toLower();
        e.title = eo.value(QStringLiteral("title")).toString();
        e.sectionCode = eo.value(QStringLiteral("section_code")).toString();
        e.sourcePath = eo.value(QStringLiteral("source_path")).toString();
        if (e.title.isEmpty()) e.title = QFileInfo(e.sourcePath).completeBaseName();
        req.entries.append(e);
        ++seq;
    }

    AiVolumeReleaseResult res;
    if (!AiVolumeReleaseAssembler::assembleVolume(req, res) || !res.ok) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), res.error.isEmpty() ? QStringLiteral("Сборка тома завершилась с ошибкой.") : res.error},
            {QStringLiteral("result"), res.toJson()}
        };
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), res.toJson()}};
}

// Texts, not only a count: the caller has to know what is wrong with the model and what the sheet leaves out.
void appendDrawingWarnings(QJsonObject &result, const AiIrValidationReport &validation, const QStringList &sceneWarnings)
{
    QJsonArray all = result.value(QStringLiteral("warnings")).toArray();
    for (const AiIrValidationIssue &w : validation.warnings) all.append(QStringLiteral("%1: %2").arg(w.code, w.message));
    for (const QString &w : sceneWarnings) all.append(w);
    result.insert(QStringLiteral("warnings"), all);
}

bool loadTwinFromSourceArgs(const QJsonObject &arguments,
                            const char *fileKey,
                            const char *folderKey,
                            const char *inlineKey,
                            AiBuildingIr &irOut,
                            QString *resolvedPathOut,
                            QString &errOut)
{
    const QString fp = arguments.value(QLatin1String(fileKey)).toString().trimmed();
    if (!fp.isEmpty()) {
        if (resolvedPathOut) *resolvedPathOut = fp;
        return AiBuildingIr::loadFromFile(fp, irOut, &errOut);
    }
    if (folderKey != nullptr) {
        const QString dirPath = arguments.value(QLatin1String(folderKey)).toString().trimmed();
        if (!dirPath.isEmpty()) {
            const QString found = AiProjectTwinSync::findProjectTwinInFolder(dirPath, true);
            if (found.isEmpty()) {
                errOut = QStringLiteral("В папке '%1' не найден файл project_twin.json.").arg(dirPath);
                return false;
            }
            if (resolvedPathOut) *resolvedPathOut = found;
            return AiBuildingIr::loadFromFile(found, irOut, &errOut);
        }
    }
    const QJsonValue inlineVal = arguments.value(QLatin1String(inlineKey));
    if (inlineVal.isObject()) {
        return AiBuildingIr::fromJson(inlineVal.toObject(), irOut, &errOut);
    }
    errOut = QStringLiteral("Укажите %1 или %2.").arg(QLatin1String(fileKey), QLatin1String(inlineKey));
    return false;
}

QJsonObject execInspectProjectTwinTool(const QJsonObject &arguments)
{
    AiBuildingIr ir;
    QString resolvedPath;
    QString err;
    if (!loadTwinFromSourceArgs(arguments, "file_path", "folder_path", "twin_json", ir, &resolvedPath, err)) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }
    const bool includeResolved = arguments.value(QStringLiteral("include_resolved_geometry")).toBool(true);
    const bool includeDigest = arguments.value(QStringLiteral("include_digest")).toBool(true);
    const int digestMaxTokens = qBound(128, arguments.value(QStringLiteral("digest_max_tokens")).toInt(1800), 8000);

    QJsonObject result = ir.buildInspectSummary(includeResolved);
    if (!resolvedPath.isEmpty()) {
        result.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(resolvedPath));
    }
    if (includeDigest) {
        const AiProjectDigest digest = AiProjectTwinSync::generateProjectDigest(ir, nullptr, digestMaxTokens);
        result.insert(QStringLiteral("digest"), digest.toJson());
    }
    int openReqs = 0;
    for (const AiInterfaceRequest &rq : ir.interfaceRequests) {
        if (rq.status == QLatin1String("open")) ++openReqs;
    }
    result.insert(QStringLiteral("ports_count"), ir.ports.size());
    result.insert(QStringLiteral("routes_3d_count"), ir.routes3d.size());
    result.insert(QStringLiteral("constraints_count"), ir.constraints.size());
    result.insert(QStringLiteral("interface_requests_count"), ir.interfaceRequests.size());
    result.insert(QStringLiteral("open_interface_requests_count"), openReqs);
    result.insert(QStringLiteral("work_packages_count"), ir.workPackages.size());
    if (!ir.workPackages.isEmpty()) {
        QJsonArray wpArr;
        for (const AiWorkPackageSpec &wp : ir.workPackages) {
            wpArr.append(wp.toJson());
        }
        result.insert(QStringLiteral("work_packages"), wpArr);
    }
    if (arguments.value(QStringLiteral("list_component_library")).toBool(false)) {
        const QString cDomain = arguments.value(QStringLiteral("component_domain")).toString().trimmed();
        const QString cKind = arguments.value(QStringLiteral("component_kind")).toString().trimmed();
        const QString cTag = arguments.value(QStringLiteral("component_tag")).toString().trimmed();
        const QList<AiComponentDescriptor> comps =
            AiComponentLibraryRegistry::createDefaultRegistry().queryComponents(cDomain, cKind, cTag, true);
        QJsonArray compArr;
        for (const AiComponentDescriptor &c : comps) {
            compArr.append(c.toJson());
        }
        result.insert(QStringLiteral("component_library"), compArr);
        result.insert(QStringLiteral("component_library_count"), compArr.size());
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), result}};
}

QJsonObject execValidateProjectTwinTool(const QJsonObject &arguments)
{
    AiBuildingIr ir;
    QString resolvedPath;
    QString err;
    if (!loadTwinFromSourceArgs(arguments, "file_path", "folder_path", "twin_json", ir, &resolvedPath, err)) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }
    QJsonObject resObj = ir.validate().toJson();
    if (!resolvedPath.isEmpty()) {
        resObj.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(resolvedPath));
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), resObj}};
}

QJsonObject buildProjectTwinSchemaJson()
{
    const QJsonObject minimalExample{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
        {QStringLiteral("project"), QJsonObject{
            {QStringLiteral("code"), QStringLiteral("DEMO-01")},
            {QStringLiteral("name"), QStringLiteral("Двухэтажный жилой дом")},
            {QStringLiteral("stage"), QStringLiteral("Р")},
            {QStringLiteral("units"), QStringLiteral("mm")},
            {QStringLiteral("standards_profile"), QStringLiteral("RU_GOST")},
            {QStringLiteral("metrics"), QJsonObject{
                {QStringLiteral("total_area_m2"), 62.8}
            }}
        }},
        {QStringLiteral("datums"), QJsonObject{
            {QStringLiteral("x"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("1")}, {QStringLiteral("coord_mm"), 0}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("2")}, {QStringLiteral("coord_mm"), 6000}}
            }},
            {QStringLiteral("y"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("А")}, {QStringLiteral("coord_mm"), 0}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("Б")}, {QStringLiteral("coord_mm"), 6000}}
            }},
            {QStringLiteral("z"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("L1")},
                    {QStringLiteral("name"), QStringLiteral("1-й этаж")},
                    {QStringLiteral("coord_mm"), 0},
                    {QStringLiteral("meta"), QJsonObject{{QStringLiteral("slab_thickness_mm"), 200}, {QStringLiteral("clear_height_mm"), 2900}}}
                },
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("L2")},
                    {QStringLiteral("name"), QStringLiteral("2-й этаж")},
                    {QStringLiteral("coord_mm"), 3100},
                    {QStringLiteral("meta"), QJsonObject{{QStringLiteral("slab_thickness_mm"), 200}, {QStringLiteral("clear_height_mm"), 2900}}}
                }
            }}
        }},
        {QStringLiteral("domain_data"), QJsonObject{
            {QStringLiteral("wall_types"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("WT_EXT")},
                    {QStringLiteral("thickness_mm"), 400},
                    {QStringLiteral("load_bearing"), true},
                    {QStringLiteral("material"), QStringLiteral("Газобетон D400")},
                    {QStringLiteral("layer"), QStringLiteral("IR_Стены_Наруж")}
                }
            }},
            {QStringLiteral("walls"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W1_S")}, {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")}, {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}, {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W1_N")}, {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")}, {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}, {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W1_W")}, {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")}, {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}, {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W1_E")}, {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")}, {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}, {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W2_S")}, {QStringLiteral("level"), QStringLiteral("L2")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")}, {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}, {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W2_N")}, {QStringLiteral("level"), QStringLiteral("L2")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")}, {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}, {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W2_W")}, {QStringLiteral("level"), QStringLiteral("L2")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")}, {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}, {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W2_E")}, {QStringLiteral("level"), QStringLiteral("L2")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")}, {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}, {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}}
            }},
            {QStringLiteral("openings"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("DN_1")},
                    {QStringLiteral("mark"), QStringLiteral("ДН-1")},
                    {QStringLiteral("kind"), QStringLiteral("door")},
                    {QStringLiteral("host_wall_id"), QStringLiteral("W1_S")},
                    {QStringLiteral("offset_mm"), 2500},
                    {QStringLiteral("width_mm"), 1000},
                    {QStringLiteral("height_mm"), 2100},
                    {QStringLiteral("sill_mm"), 0},
                    {QStringLiteral("swing"), QStringLiteral("inward")}
                },
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("WIN_1")},
                    {QStringLiteral("mark"), QStringLiteral("ОК-1")},
                    {QStringLiteral("kind"), QStringLiteral("window")},
                    {QStringLiteral("host_wall_id"), QStringLiteral("W1_N")},
                    {QStringLiteral("offset_mm"), 2100},
                    {QStringLiteral("width_mm"), 1800},
                    {QStringLiteral("height_mm"), 1500},
                    {QStringLiteral("sill_mm"), 900}
                }
            }},
            {QStringLiteral("shafts"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("SHAFT_STAIR")},
                    {QStringLiteral("kind"), QStringLiteral("stair")},
                    {QStringLiteral("levels"), QJsonArray{QStringLiteral("L1"), QStringLiteral("L2")}},
                    {QStringLiteral("anchor"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}, {QStringLiteral("dx_mm"), 200}, {QStringLiteral("dy_mm"), -2200}}},
                    {QStringLiteral("width_mm"), 2200},
                    {QStringLiteral("depth_mm"), 2000}
                }
            }},
            {QStringLiteral("rooms"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("R101")}, {QStringLiteral("number"), QStringLiteral("101")}, {QStringLiteral("name"), QStringLiteral("Помещение 1 эт.")}, {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("bounds_mm"), QJsonArray{200, 200, 5800, 5800}}, {QStringLiteral("area_m2"), 31.4}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("R201")}, {QStringLiteral("number"), QStringLiteral("201")}, {QStringLiteral("name"), QStringLiteral("Помещение 2 эт.")}, {QStringLiteral("level"), QStringLiteral("L2")}, {QStringLiteral("bounds_mm"), QJsonArray{200, 200, 5800, 5800}}, {QStringLiteral("area_m2"), 31.4}}
            }},
            {QStringLiteral("roof"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("gable")},
                {QStringLiteral("base_level"), QStringLiteral("L2")},
                {QStringLiteral("ridge_elevation_mm"), 7500},
                {QStringLiteral("slope_deg"), 28.0},
                {QStringLiteral("overhang_mm"), 600},
                {QStringLiteral("ridge_axis"), QStringLiteral("x")}
            }}
        }},
        {QStringLiteral("artifacts"), QJsonArray{
            QJsonObject{{QStringLiteral("logical_id"), QStringLiteral("ar_plan_1f")}, {QStringLiteral("path"), QStringLiteral("01_AR/AR_01_Plan_1F.dwg")}, {QStringLiteral("kind"), QStringLiteral("dwg")}, {QStringLiteral("depends_on"), QJsonArray{QStringLiteral("twin")}}, {QStringLiteral("status"), QStringLiteral("pending")}},
            QJsonObject{{QStringLiteral("logical_id"), QStringLiteral("ar_plan_2f")}, {QStringLiteral("path"), QStringLiteral("01_AR/AR_02_Plan_2F.dwg")}, {QStringLiteral("kind"), QStringLiteral("dwg")}, {QStringLiteral("depends_on"), QJsonArray{QStringLiteral("twin"), QStringLiteral("ar_plan_1f")}}, {QStringLiteral("status"), QStringLiteral("pending")}}
        }}
    };

    return QJsonObject{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
        {QStringLiteral("required_sections"), QJsonArray{
            QStringLiteral("project"),
            QStringLiteral("datums (x, y, z) or flat grid+levels"),
            QStringLiteral("domain_data (wall_types, walls, openings, shafts, rooms, optional roof/mep)"),
            QStringLiteral("artifacts")
        }},
        {QStringLiteral("validation_rules"), QJsonArray{
            QStringLiteral("1. Unique case-insensitive IDs across all sections."),
            QStringLiteral("2. Strictly increasing axes/levels; storey height >= 2000 mm."),
            QStringLiteral("3. Valid host_wall_id, axis_x/axis_y, level, and type references."),
            QStringLiteral("4. Openings fit inside wall bounds without overlap (min 100 mm pier)."),
            QStringLiteral("5. Through-floor stair and wet_mep shafts align consistently across levels."),
            QStringLiteral("6. Room areas and MEP loads are consistent; no door_swing_conflict warnings.")
        }},
        {QStringLiteral("supported_domains"), QJsonArray{QStringLiteral("aec_building_v1"), QStringLiteral("mech_assembly_v1")}},
        {QStringLiteral("roof_types"), QJsonArray{QStringLiteral("flat"), QStringLiteral("gable"), QStringLiteral("hip")}},
        {QStringLiteral("mep_flow_schema"), QStringLiteral("domain_data.mep supports systems[{id,name,kind}], segments[{id,system,level?,kind:'pipe'|'duct'|'cable_tray',diameter_mm?|(width_mm,height_mm),start_mm:[x,y,z],end_mm:[x,y,z],material?,mark?}] -> IFC4 IfcFlowSegment, and terminals[{id,system,level?,kind,name,position_mm:[x,y,z],size_mm:[w,d,h],material?,mark?}] -> IfcFlowTerminal grouped into IfcSystem with Qto_*BaseQuantities.")},
        {QStringLiteral("notes"), QStringLiteral("For incremental updates/stamping of existing project_twin.json, pass file_path (or folder_path) + register_artifacts and/or stamp_synced_logical_ids=['*'].")},
        {QStringLiteral("universal_geometry_3d"), QStringLiteral("ANY node in nodes[] may attach geometry_3d (object or array): kind='extrude_polygon' (polygon [[u,v],...], depth_mm, origin_mm, axis_z, optional axis_x), 'box' (min_mm+max_mm or origin_mm+size_mm), 'cylinder' (radius_mm, depth_mm, origin_mm, axis_z), or 'mesh' (vertices_mm [[x,y,z],...], faces [[i0,i1,i2,...],...]); plus optional material, ifc_class, level, name, props. Use this for any arbitrary 3D form (multi-slope/arched roofs, trusses, brackets, enclosures, vehicles) without hardcoded domain templates.")},
        {QStringLiteral("minimal_example"), minimalExample}
    };
}

QJsonObject execApplyTwinPatchTool(const QJsonObject &arguments)
{
    AiTwinPatchRequest req;
    const QString folderPath = arguments.value(QStringLiteral("folder_path")).toString().trimmed();
    req.filePath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    if (req.filePath.isEmpty() && !folderPath.isEmpty()) {
        req.filePath = AiProjectTwinSync::findProjectTwinInFolder(folderPath, false);
    } else if (!req.filePath.isEmpty() && QFileInfo(req.filePath).isRelative() && !folderPath.isEmpty()) {
        req.filePath = QDir(folderPath).filePath(req.filePath);
    }
    req.baseIrSha256 = arguments.value(QStringLiteral("base_ir_sha256")).toString().trimmed();
    req.ownerScope = arguments.value(QStringLiteral("owner_scope")).toString().trimmed();
    req.validateAfter = arguments.value(QStringLiteral("validate_after")).toBool(true);
    req.failOnValidationErrors = arguments.value(QStringLiteral("fail_on_validation_errors")).toBool(true);

    const QJsonArray opsArr = arguments.value(QStringLiteral("patch_ops")).toArray();
    for (int i = 0; i < opsArr.size(); ++i) {
        if (!opsArr.at(i).isObject()) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error_code"), QStringLiteral("invalid_input")},
                {QStringLiteral("error"), QStringLiteral("patch_ops[%1] must be a JSON object.").arg(i)}
            };
        }
        AiTwinPatchOp op;
        QString opErr;
        if (!AiTwinPatchOp::fromJson(opsArr.at(i).toObject(), op, &opErr)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error_code"), QStringLiteral("invalid_input")},
                {QStringLiteral("error"), opErr}
            };
        }
        req.ops.append(op);
    }

    const QString importBcfPath = arguments.value(QStringLiteral("import_bcf_path")).toString().trimmed();
    int importedBcfCount = 0;
    if (!importBcfPath.isEmpty()) {
        QList<AiInterfaceRequest> importedReqs;
        QString impErr;
        if (!AiBcfIssueExporter::importInterfaceRequestsFromBcf(importBcfPath, importedReqs, &impErr)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error_code"), QStringLiteral("import_failed")},
                {QStringLiteral("error"), impErr.isEmpty() ? QStringLiteral("Failed to import BCF interface requests.") : impErr}
            };
        }
        for (const AiInterfaceRequest &irReq : importedReqs) {
            AiTwinPatchOp impOp;
            impOp.op = QStringLiteral("upsert_by_id");
            impOp.section = QStringLiteral("interface_requests");
            impOp.id = irReq.id;
            impOp.value = irReq.toJson();
            req.ops.append(impOp);
        }
        importedBcfCount = importedReqs.size();
    }

    const QString invalidatePkgId = arguments.value(QStringLiteral("invalidate_work_package_id")).toString().trimmed();
    QStringList invalidatedPkgs;
    if (!invalidatePkgId.isEmpty()) {
        AiBuildingIr wpIr;
        QString loadErr;
        if (req.filePath.isEmpty() || !AiBuildingIr::loadFromFile(req.filePath, wpIr, &loadErr)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error_code"), QStringLiteral("load_failed")},
                {QStringLiteral("error"), loadErr.isEmpty() ? QStringLiteral("Twin file not found for work package invalidation.") : loadErr}
            };
        }
        invalidatedPkgs = AiSpecialistDelegator::invalidateWorkPackageAndDependents(wpIr, invalidatePkgId);
        if (invalidatedPkgs.isEmpty()) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error_code"), QStringLiteral("invalid_input")},
                {QStringLiteral("error"), QStringLiteral("Work package '%1' not found.").arg(invalidatePkgId)}
            };
        }
        if (req.ownerScope.isEmpty()) {
            req.ownerScope = QStringLiteral("coord");
        }
        QJsonArray wpArr;
        for (const AiWorkPackageSpec &wp : wpIr.workPackages) {
            wpArr.append(wp.toJson());
        }
        AiTwinPatchOp wpOp;
        wpOp.op = QStringLiteral("set_field");
        wpOp.section = QStringLiteral("work_packages");
        wpOp.value = wpArr;
        req.ops.append(wpOp);
    }

    const AiTwinPatchReport rep = AiProjectTwinSync::applyTwinPatch(req);
    QJsonObject repJson = rep.toJson();
    if (importedBcfCount > 0) {
        repJson.insert(QStringLiteral("imported_bcf_count"), importedBcfCount);
    }
    if (!invalidatedPkgs.isEmpty()) {
        repJson.insert(QStringLiteral("invalidated_work_packages"), QJsonArray::fromStringList(invalidatedPkgs));
    }
    if (rep.ok) {
        const QString exportMdPath = arguments.value(QStringLiteral("export_interface_requests_md_path")).toString().trimmed();
        const QString exportBcfPath = arguments.value(QStringLiteral("export_interface_requests_bcf_path")).toString().trimmed();
        if (!exportMdPath.isEmpty() || !exportBcfPath.isEmpty()) {
            AiBuildingIr updatedIr;
            QString loadErr;
            if (!AiBuildingIr::loadFromFile(rep.filePath, updatedIr, &loadErr)) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error_code"), QStringLiteral("export_failed")},
                    {QStringLiteral("error"), loadErr}
                };
            }
            if (!exportMdPath.isEmpty()) {
                const QString mdText = AiProjectTwinSync::exportInterfaceRequestsMarkdown(updatedIr);
                QString writeErr;
                if (!AiFileBoundaryPolicy::writeFileAtomic(exportMdPath, mdText.toUtf8(), &writeErr)) {
                    return QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error_code"), QStringLiteral("export_failed")},
                        {QStringLiteral("error"), writeErr}
                    };
                }
                repJson.insert(QStringLiteral("exported_md_path"), exportMdPath);
            }
            if (!exportBcfPath.isEmpty()) {
                const AiBcfExportResult bcfRes = AiBcfIssueExporter::exportInterfaceRequestsToBcf(exportBcfPath, updatedIr);
                if (!bcfRes.ok) {
                    return QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error_code"), QStringLiteral("export_failed")},
                        {QStringLiteral("error"), bcfRes.errorMessage}
                    };
                }
                repJson.insert(QStringLiteral("exported_bcf_path"), exportBcfPath);
                repJson.insert(QStringLiteral("exported_bcf_topics"), bcfRes.exportedTopicCount);
            }
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), repJson}
        };
    }
    QJsonObject errOut = repJson;
    errOut.insert(QStringLiteral("ok"), false);
    return errOut;
}

QJsonObject execRoute3dConnectionsTool(const QJsonObject &arguments)
{
    const QString folderPath = arguments.value(QStringLiteral("folder_path")).toString().trimmed();
    QString filePath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    if (filePath.isEmpty() && !folderPath.isEmpty()) {
        filePath = AiProjectTwinSync::findProjectTwinInFolder(folderPath, false);
    } else if (!filePath.isEmpty() && QFileInfo(filePath).isRelative() && !folderPath.isEmpty()) {
        filePath = QDir(folderPath).filePath(filePath);
    }
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("load_failed")},
            {QStringLiteral("error"), QStringLiteral("Twin file not found: %1").arg(filePath)}
        };
    }

    AiBuildingIr ir;
    QString loadErr;
    if (!AiBuildingIr::loadFromFile(filePath, ir, &loadErr)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("load_failed")},
            {QStringLiteral("error"), loadErr}
        };
    }

    const QString ownerScope = arguments.value(QStringLiteral("owner_scope")).toString().trimmed();
    const bool allowBarriers = arguments.value(QStringLiteral("allow_barrier_penetration")).toBool(true);
    const bool writeToTwin = arguments.value(QStringLiteral("write_to_twin")).toBool(true);

    QList<AiSpatial3dCorridor> corridors;
    for (const QJsonValue &cv : arguments.value(QStringLiteral("corridors")).toArray()) {
        const QJsonObject co = cv.toObject();
        const QJsonArray lo = co.value(QStringLiteral("min_mm")).toArray();
        const QJsonArray hi = co.value(QStringLiteral("max_mm")).toArray();
        if (lo.size() < 3 || hi.size() < 3) continue;
        AiSpatial3dCorridor cor;
        cor.id = co.value(QStringLiteral("id")).toString().trimmed();
        cor.minMm = {lo.at(0).toDouble(), lo.at(1).toDouble(), lo.at(2).toDouble()};
        cor.maxMm = {hi.at(0).toDouble(), hi.at(1).toDouble(), hi.at(2).toDouble()};
        cor.costMultiplier = co.value(QStringLiteral("cost_multiplier")).toDouble(0.45);
        corridors.append(cor);
    }

    QList<AiSpatial3dConnectionSpec> conns;
    const QJsonArray connArr = arguments.value(QStringLiteral("connections")).toArray();
    for (int i = 0; i < connArr.size(); ++i) {
        const QJsonObject co = connArr.at(i).toObject();
        AiSpatial3dConnectionSpec spec;
        spec.id = co.value(QStringLiteral("id")).toString().trimmed();
        if (spec.id.isEmpty()) spec.id = QStringLiteral("RT_%1").arg(i + 1);
        spec.fromPortId = co.value(QStringLiteral("from_port_id")).toString().trimmed();
        spec.toPortId = co.value(QStringLiteral("to_port_id")).toString().trimmed();
        spec.system = co.value(QStringLiteral("system")).toString().trimmed();
        spec.medium = co.value(QStringLiteral("medium")).toString().trimmed();
        spec.kind = co.value(QStringLiteral("kind")).toString(QStringLiteral("pipe")).trimmed().toLower();
        spec.diameterMm = co.value(QStringLiteral("diameter_mm")).toDouble(0.0);
        spec.widthMm = co.value(QStringLiteral("width_mm")).toDouble(0.0);
        spec.heightMm = co.value(QStringLiteral("height_mm")).toDouble(0.0);
        spec.clearanceMm = co.value(QStringLiteral("clearance_mm")).toDouble(25.0);
        spec.minBendRadiusMm = co.value(QStringLiteral("min_bend_radius_mm")).toDouble(0.0);
        spec.slopePct = co.value(QStringLiteral("slope_pct")).toDouble(0.0);
        spec.allowBarrierPenetration = allowBarriers;
        spec.callerScope = ownerScope;
        conns.append(spec);
    }
    if (conns.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("invalid_input")},
            {QStringLiteral("error"), QStringLiteral("connections array must not be empty.")}
        };
    }

    const QString preExpandSha = ir.computeModelSha256();
    const int preExpandPortsCount = ir.ports.size();
    const AiComponentExpandReport expandRep =
        AiComponentLibraryRegistry::createDefaultRegistry().expandTwinComponents(ir, true);

    const AiSpatial3dRouterReport rep = AiSpatial3dRouter::routeTwinConnections(
        ir, conns, corridors, allowBarriers, ownerScope);
    if (!rep.ok) {
        QJsonObject out = rep.toJson();
        out.insert(QStringLiteral("ok"), false);
        return out;
    }

    QJsonObject resJson = rep.toJson();
    if (expandRep.expandedNodes > 0) {
        resJson.insert(QStringLiteral("expanded_components"), expandRep.expandedNodes);
        resJson.insert(QStringLiteral("expanded_ports"), expandRep.addedPorts);
    }
    if (writeToTwin) {
        AiTwinPatchRequest patch;
        patch.filePath = filePath;
        patch.baseIrSha256 = preExpandSha;
        patch.ownerScope = ownerScope.isEmpty() ? QStringLiteral("coord") : ownerScope;
        patch.validateAfter = true;
        patch.failOnValidationErrors = true;
        if (expandRep.expandedNodes > 0) {
            for (const QJsonValue &nv : ir.nodes) {
                const QJsonObject no = nv.toObject();
                const QString nid = no.value(QStringLiteral("id")).toString().trimmed();
                const QString ref = no.value(QStringLiteral("component_ref")).toString(
                    no.value(QStringLiteral("cad_3d_ref")).toString()).trimmed();
                if (!nid.isEmpty() && !ref.isEmpty()) {
                    AiTwinPatchOp nop;
                    nop.op = QStringLiteral("upsert_by_id");
                    nop.section = QStringLiteral("nodes");
                    nop.id = nid;
                    nop.value = no;
                    patch.ops.append(nop);
                }
            }
        }
        if (expandRep.addedPorts > 0) {
            for (int pi = preExpandPortsCount; pi < ir.ports.size(); ++pi) {
                AiTwinPatchOp pop;
                pop.op = QStringLiteral("upsert_by_id");
                pop.section = QStringLiteral("ports");
                pop.id = ir.ports.at(pi).id;
                pop.value = ir.ports.at(pi).toJson();
                patch.ops.append(pop);
            }
        }
        for (const AiTwinRoute3d &rt : rep.routes) {
            AiTwinPatchOp op;
            op.op = QStringLiteral("upsert_by_id");
            op.section = QStringLiteral("routes_3d");
            op.id = rt.id;
            op.value = rt.toJson();
            patch.ops.append(op);
        }
        for (const AiInterfaceRequest &irReq : rep.generatedRequests) {
            AiTwinPatchOp op;
            op.op = QStringLiteral("upsert_by_id");
            op.section = QStringLiteral("interface_requests");
            op.id = irReq.id;
            op.value = irReq.toJson();
            patch.ops.append(op);
        }
        const AiTwinPatchReport patchRep = AiProjectTwinSync::applyTwinPatch(patch);
        if (!patchRep.ok) {
            QJsonObject errObj = patchRep.toJson();
            errObj.insert(QStringLiteral("ok"), false);
            return errObj;
        }
        resJson.insert(QStringLiteral("new_ir_sha256"), patchRep.newIrSha256);
        resJson.insert(QStringLiteral("revision"), patchRep.revision);
        resJson.insert(QStringLiteral("file_path"), patchRep.filePath);
    }

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), resJson}
    };
}

QJsonObject execSaveProjectTwinTool(const QJsonObject &arguments)
{
    if (arguments.value(QStringLiteral("get_schema")).toBool(false)) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), buildProjectTwinSchemaJson()}
        };
    }

    const QString folderPath = arguments.value(QStringLiteral("folder_path")).toString().trimmed();
    const QString projectRoot = arguments.value(QStringLiteral("project_root")).toString().trimmed();
    QString outputPath = arguments.value(QStringLiteral("output_path")).toString().trimmed();
    QString filePath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    const bool hasInlineTwin = arguments.value(QStringLiteral("twin_json")).isObject();

    const QString relBase = !projectRoot.isEmpty() ? projectRoot : folderPath;
    if (!outputPath.isEmpty() && QFileInfo(outputPath).isRelative() && !relBase.isEmpty()) {
        outputPath = QDir(relBase).filePath(outputPath);
    }
    if (!filePath.isEmpty() && QFileInfo(filePath).isRelative() && !relBase.isEmpty()) {
        filePath = QDir(relBase).filePath(filePath);
    }

    QString targetPath = !outputPath.isEmpty() ? outputPath : filePath;
    // Without twin_json the model comes from the existing file: file_path when a separate output_path is given.
    QString sourcePath = !filePath.isEmpty() ? filePath : targetPath;
    if (targetPath.isEmpty() && !folderPath.isEmpty()) {
        if (!hasInlineTwin) {
            sourcePath = AiProjectTwinSync::findProjectTwinInFolder(folderPath, true);
            targetPath = AiProjectTwinSync::findProjectTwinInFolder(folderPath, false); // the example is only a source
        }
        if (targetPath.isEmpty()) {
            targetPath = QDir(folderPath).filePath(QStringLiteral("00_Brief/project_twin.json"));
        }
    }

    AiBuildingIr ir;
    QString err;
    if (hasInlineTwin) {
        if (!AiBuildingIr::fromJson(arguments.value(QStringLiteral("twin_json")).toObject(), ir, &err)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), err.isEmpty() ? QStringLiteral("Не удалось разобрать twin_json.") : err}
            };
        }
    } else if (!sourcePath.isEmpty() && QFileInfo::exists(sourcePath)) {
        if (!AiBuildingIr::loadFromFile(sourcePath, ir, &err)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), err.isEmpty() ? QStringLiteral("Не удалось загрузить существующий project_twin.json.") : err}
            };
        }
    } else {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Передайте twin_json (или вызовите с get_schema=true для получения схемы), либо укажите существующий file_path/folder_path.")}
        };
    }

    const QJsonArray regArr = arguments.value(QStringLiteral("register_artifacts")).toArray();
    for (const QJsonValue &rv : regArr) {
        if (!rv.isObject()) continue;
        const QJsonObject ro = rv.toObject();
        const QString lid = ro.value(QStringLiteral("logical_id")).toString().trimmed();
        if (lid.isEmpty()) continue;
        const QString apath = ro.value(QStringLiteral("path")).toString().trimmed();
        const QString akind = ro.value(QStringLiteral("kind")).toString().trimmed().toLower();
        QStringList deps;
        if (ro.value(QStringLiteral("depends_on")).isArray()) {
            for (const QJsonValue &dv : ro.value(QStringLiteral("depends_on")).toArray()) {
                const QString d = dv.toString().trimmed();
                if (!d.isEmpty()) deps.append(d);
            }
        }
        if (AiTwinArtifact *existing = ir.findArtifactMutable(lid)) {
            if (!apath.isEmpty()) existing->path = apath;
            if (!akind.isEmpty()) existing->kind = akind;
            if (ro.contains(QStringLiteral("depends_on"))) existing->dependsOn = deps;
        } else if (!apath.isEmpty()) {
            AiTwinArtifact na;
            na.logicalId = lid;
            na.path = apath;
            na.kind = akind.isEmpty() ? QFileInfo(apath).suffix().toLower() : akind;
            na.dependsOn = deps;
            na.status = QStringLiteral("pending");
            ir.artifacts.append(na);
        }
    }

    const AiIrValidationReport val = ir.validate();
    int doorSwingConflicts = 0;
    for (const AiIrValidationIssue &w : val.warnings) {
        if (w.code == QLatin1String("door_swing_conflict")) {
            ++doorSwingConflicts;
        }
    }
    const bool failOnDoorConflict = arguments.value(QStringLiteral("fail_on_door_conflict")).toBool(true);
    if (!val.ok || !val.errors.isEmpty() || (failOnDoorConflict && doorSwingConflicts > 0)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Модель project_twin.json не прошла валидацию и не сохранена (errors=%1, door_swing_conflict=%2). Исправьте указанные элементы и повторите сохранение.")
                 .arg(val.errors.size()).arg(doorSwingConflicts)},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("validation"), val.toJson()}
            }}
        };
    }

    if (targetPath.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Укажите output_path, file_path или folder_path для сохранения project_twin.json.")}
        };
    }

    if (!AiProjectTwinSync::mayWriteTwinTo(targetPath, ir, arguments.value(QStringLiteral("replace_existing")).toBool(false), &err)) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }

    QString effectiveRoot = !projectRoot.isEmpty() ? projectRoot : folderPath;
    if (effectiveRoot.isEmpty()) {
        const QFileInfo tfi(targetPath);
        QDir tdir = tfi.absoluteDir();
        if (tdir.dirName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) == 0 && tdir.cdUp()) {
            effectiveRoot = tdir.absolutePath();
        } else {
            effectiveRoot = tfi.absolutePath();
        }
    }

    QJsonArray stampedArtifacts;
    QJsonArray stampErrors;
    const QJsonArray stampArr = arguments.value(QStringLiteral("stamp_synced_logical_ids")).toArray();
    if (!stampArr.isEmpty()) {
        bool stampAll = false;
        QStringList reqIds;
        for (const QJsonValue &sv : stampArr) {
            const QString s = sv.toString().trimmed();
            if (s == QLatin1String("*")) {
                stampAll = true;
            } else if (!s.isEmpty()) {
                reqIds.append(s);
            }
        }
        if (stampAll) {
            for (const AiTwinArtifact &a : ir.artifacts) {
                const QString resolvedArt = QDir(effectiveRoot).absoluteFilePath(a.path);
                if (!QFileInfo::exists(resolvedArt)) {
                    continue;
                }
                QString sErr;
                if (AiProjectTwinSync::stampArtifactSynced(ir, a.logicalId, effectiveRoot, &sErr)) {
                    stampedArtifacts.append(a.logicalId);
                } else if (!sErr.isEmpty()) {
                    stampErrors.append(QStringLiteral("%1: %2").arg(a.logicalId, sErr));
                }
            }
        } else {
            for (const QString &id : reqIds) {
                QString sErr;
                if (AiProjectTwinSync::stampArtifactSynced(ir, id, effectiveRoot, &sErr)) {
                    stampedArtifacts.append(id);
                } else {
                    stampErrors.append(QStringLiteral("%1: %2").arg(id, sErr.isEmpty() ? QStringLiteral("не удалось отметить IN_SYNC") : sErr));
                }
            }
        }
    }

    if (!QDir().mkpath(QFileInfo(targetPath).absolutePath())) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Не удалось создать каталог для сохранения '%1'.").arg(targetPath)}
        };
    }
    QString saveErr;
    if (!ir.saveToFile(targetPath, &saveErr)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), saveErr.isEmpty() ? QStringLiteral("Не удалось сохранить project_twin.json.") : saveErr}
        };
    }

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), QJsonObject{
            {QStringLiteral("file_path"), QDir::toNativeSeparators(targetPath)},
            {QStringLiteral("ir_sha256"), ir.computeModelSha256()},
            {QStringLiteral("domain"), ir.effectiveDomain()},
            {QStringLiteral("levels_count"), ir.levels.size()},
            {QStringLiteral("walls_count"), ir.walls.size()},
            {QStringLiteral("openings_count"), ir.openings.size()},
            {QStringLiteral("rooms_count"), ir.rooms.size()},
            {QStringLiteral("shafts_count"), ir.shafts.size()},
            {QStringLiteral("artifacts_count"), ir.artifacts.size()},
            {QStringLiteral("total_area_m2"), ir.totalDeclaredRoomAreaM2()},
            {QStringLiteral("validation"), val.toJson()},
            {QStringLiteral("stamped_artifacts"), stampedArtifacts},
            {QStringLiteral("stamp_errors"), stampErrors}
        }}
    };
}

QJsonObject execDiffProjectTwinTool(const QJsonObject &arguments)
{
    AiBuildingIr oldIr;
    AiBuildingIr newIr;
    QString err;
    if (!loadTwinFromSourceArgs(arguments, "file_path_old", nullptr, "old_twin", oldIr, nullptr, err)) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }
    if (!loadTwinFromSourceArgs(arguments, "file_path_new", nullptr, "new_twin", newIr, nullptr, err)) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }
    const AiTwinDiffReport diff = AiProjectTwinSync::diffProjectTwin(oldIr, newIr);
    if (!diff.ok) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), diff.error}};
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), diff.toJson()}};
}

QJsonObject execCheckProjectSyncTool(const QJsonObject &arguments)
{
    QString twinPath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    const QString folderPath = arguments.value(QStringLiteral("folder_path")).toString().trimmed();
    if (twinPath.isEmpty() && !folderPath.isEmpty()) {
        twinPath = AiProjectTwinSync::findProjectTwinInFolder(folderPath, true);
    }
    if (twinPath.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Укажите file_path или folder_path к project_twin.json.")}
        };
    }

    const QString overridesPath = arguments.value(QStringLiteral("overrides_path")).toString().trimmed();
    const QString explicitRoot = (!folderPath.isEmpty() &&
                                  QFileInfo(folderPath).fileName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) != 0)
        ? folderPath
        : QString();

    const AiProjectSyncReport syncReport = AiProjectTwinSync::checkProjectSyncFromFile(
        twinPath, explicitRoot, overridesPath);
    if (!syncReport.ok) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), syncReport.error}};
    }

    QJsonObject resObj = syncReport.toJson();
    const bool includePlan = arguments.value(QStringLiteral("include_cascade_plan")).toBool(true);
    const bool includeDigest = arguments.value(QStringLiteral("include_digest")).toBool(false);
    if (includePlan || includeDigest) {
        AiBuildingIr ir;
        QString irErr;
        if (AiBuildingIr::loadFromFile(twinPath, ir, &irErr)) {
            if (includePlan) {
                AiSheetOverrides ov;
                const bool hasOv = !overridesPath.isEmpty() && AiSheetOverrides::loadFromFile(overridesPath, ov);
                const AiCascadePlan plan = AiProjectTwinSync::buildCascadePlan(
                    ir, syncReport, hasOv ? &ov : nullptr);
                resObj.insert(QStringLiteral("cascade_plan"), plan.toJson());
            }
            if (includeDigest) {
                const AiProjectDigest dig = AiProjectTwinSync::generateProjectDigest(ir, &syncReport);
                resObj.insert(QStringLiteral("digest"), dig.toJson());
            }
        }
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), resObj}};
}

QJsonObject execBuildDwgFromTwinTool(const QJsonObject &arguments)
{
    AiBuildingIr ir;
    QString resolvedPath;
    QString err;
    if (!loadTwinFromSourceArgs(arguments, "file_path", "folder_path", "twin_json", ir, &resolvedPath, err)) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }

    const AiIrValidationReport val = ir.validate();
    if (!val.ok) {
        QStringList firstErrors;
        for (int i = 0; i < std::min<int>(val.errors.size(), 3); ++i) {
            firstErrors.append(val.errors.at(i).message);
        }
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Модель project_twin.json не прошла валидацию (%1): %2")
                 .arg(val.errors.size())
                 .arg(firstErrors.join(QStringLiteral("; ")))},
            {QStringLiteral("validation"), val.toJson()}
        };
    }

    QString overridesPath = arguments.value(QStringLiteral("overrides_path")).toString().trimmed();
    if (overridesPath.isEmpty() && !resolvedPath.isEmpty()) {
        const QString sibling = QFileInfo(resolvedPath).dir().filePath(QStringLiteral("sheet_overrides.json"));
        if (QFileInfo::exists(sibling)) {
            overridesPath = sibling;
        }
    }
    AiSheetOverrides overrides;
    bool hasOverrides = false;
    if (!overridesPath.isEmpty() && QFileInfo::exists(overridesPath)) {
        QString ovErr;
        if (!AiSheetOverrides::loadFromFile(overridesPath, overrides, &ovErr)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), ovErr.isEmpty() ? QStringLiteral("Ошибка загрузки sheet_overrides.json.") : ovErr}
            };
        }
        hasOverrides = true;
    }

    AiTwinProjectionOptions opts;
    opts.levelId = arguments.value(QStringLiteral("level")).toString().trimmed();
    const QString disc = arguments.value(QStringLiteral("discipline")).toString().trimmed();
    if (!disc.isEmpty()) opts.discipline = disc;
    const QString vk = arguments.value(QStringLiteral("view_kind")).toString().trimmed();
    if (!vk.isEmpty()) opts.viewKind = vk;
    const QString sax = arguments.value(QStringLiteral("section_axis")).toString().trimmed();
    if (!sax.isEmpty()) opts.sectionAxis = sax;
    if (arguments.contains(QStringLiteral("section_cut_mm")) && !arguments.value(QStringLiteral("section_cut_mm")).isNull()) {
        opts.hasSectionCutCoord = true;
        opts.sectionCutCoordMm = arguments.value(QStringLiteral("section_cut_mm")).toDouble(0.0);
    }
    const QString sname = arguments.value(QStringLiteral("section_name")).toString().trimmed();
    if (!sname.isEmpty()) opts.sectionName = sname;
    const QString sf = arguments.value(QStringLiteral("sheet_format")).toString().trimmed();
    if (!sf.isEmpty()) opts.sheetFormat = sf;
    opts.landscape = arguments.value(QStringLiteral("landscape")).toBool(true);
    opts.requestedScaleDenom = arguments.value(QStringLiteral("scale")).toDouble(0.0);
    opts.sheetName = arguments.value(QStringLiteral("sheet_name")).toString().trimmed();
    const QString snum = arguments.value(QStringLiteral("sheet_number")).toString().trimmed();
    if (!snum.isEmpty()) opts.sheetNumber = snum;
    opts.sheetCode = arguments.value(QStringLiteral("sheet_code")).toString().trimmed();
    opts.drawingTitle = arguments.value(QStringLiteral("title")).toString().trimmed();
    opts.includeRoomExplication = arguments.value(QStringLiteral("include_room_explication")).toBool(true);
    opts.includeOpeningMarks = arguments.value(QStringLiteral("include_opening_marks")).toBool(true);
    opts.includeMepPanels = arguments.value(QStringLiteral("include_mep_panels")).toBool(true);
    opts.failOnValidationErrors = true;

    AiComponentLibraryRegistry::createDefaultRegistry().expandTwinComponents(ir, true);

    AiLayout2dScene scene;
    QString projErr;
    const AiTwinDwgProjector projector;
    if (!projector.project(ir, opts, scene, hasOverrides ? &overrides : nullptr, &projErr)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), projErr.isEmpty() ? QStringLiteral("Ошибка 2D-проекции модели project_twin.json.") : projErr}
        };
    }

    if (arguments.value(QStringLiteral("fail_on_clearance_clash")).toBool(false) && !scene.clearanceClashes.isEmpty()) {
        QJsonArray clashArr;
        for (const AiClearanceClash2d &c : scene.clearanceClashes) {
            clashArr.append(c.toJson());
        }
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Обнаружены пересечения зон открывания/зазоров (%1 шт.).").arg(scene.clearanceClashes.size())},
            {QStringLiteral("clearance_clashes"), clashArr}
        };
    }

    QString outPath = arguments.value(QStringLiteral("output_path")).toString().trimmed();
    if (!outPath.isEmpty() && QFileInfo(outPath).isRelative()) {
        QString baseRoot = arguments.value(QStringLiteral("folder_path")).toString().trimmed();
        if (baseRoot.isEmpty() && !resolvedPath.isEmpty()) {
            const QDir twinDir = QFileInfo(resolvedPath).absoluteDir();
            baseRoot = (twinDir.dirName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) == 0)
                ? QFileInfo(twinDir.absolutePath()).absolutePath()
                : twinDir.absolutePath();
        } else if (!baseRoot.isEmpty() &&
                   QFileInfo(baseRoot).fileName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) == 0) {
            baseRoot = QFileInfo(QFileInfo(baseRoot).absoluteFilePath()).absolutePath();
        }
        if (!baseRoot.isEmpty()) {
            outPath = QDir(baseRoot).filePath(outPath);
        }
    }
    if (!outPath.isEmpty()) {
        QDir().mkpath(QFileInfo(outPath).absolutePath());
    }
    const bool renderPreview = arguments.value(QStringLiteral("also_render_preview")).toBool(true);
    QJsonObject dwgReq = scene.toDwgBuilderRequestJson(outPath, renderPreview);

    static const char *kForwardKeys[] = {
        "target_project_id", "project_id", "upload_to_db", "_no_db_upload", "save_to_project", "doc_code"
    };
    for (const char *k : kForwardKeys) {
        const QString key = QLatin1String(k);
        if (arguments.contains(key)) {
            dwgReq.insert(key, arguments.value(key));
        }
    }

    const QJsonObject dwgResp = AiDwgEngine::buildDwgDrawing(dwgReq);
    if (!dwgResp.value(QStringLiteral("ok")).toBool()) {
        return dwgResp;
    }

    QJsonObject resObj = dwgResp.value(QStringLiteral("result")).toObject();
    const QString effLevel = opts.levelId.isEmpty()
        ? AiTwinDwgProjector::resolveDefaultLevelId(ir)
        : opts.levelId;
    resObj.insert(QStringLiteral("twin_projection"), QJsonObject{
        {QStringLiteral("domain"), ir.effectiveDomain()},
        {QStringLiteral("level"), effLevel},
        {QStringLiteral("view_kind"), opts.viewKind},
        {QStringLiteral("ir_sha256"), ir.computeModelSha256()},
        {QStringLiteral("validation_warnings_count"), val.warnings.size()},
        {QStringLiteral("clearance_clashes_count"), scene.clearanceClashes.size()},
        {QStringLiteral("overrides_applied"), hasOverrides},
        {QStringLiteral("scene_summary"), scene.buildSummaryJson()}
    });
    appendDrawingWarnings(resObj, val, scene.warnings);
    if (!resolvedPath.isEmpty()) {
        resObj.insert(QStringLiteral("twin_file_path"), QDir::toNativeSeparators(resolvedPath));
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), resObj}};
}

QJsonObject execProjectElevationsAndSectionsTool(const QJsonObject &arguments)
{
    AiBuildingIr ir;
    QString resolvedPath;
    QString err;
    if (!loadTwinFromSourceArgs(arguments, "file_path", "folder_path", "twin_json", ir, &resolvedPath, err)) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
    }

    const AiIrValidationReport val = ir.validate();
    if (!val.ok) {
        QStringList firstErrors;
        for (int i = 0; i < std::min<int>(val.errors.size(), 3); ++i) {
            firstErrors.append(val.errors.at(i).message);
        }
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("Модель project_twin.json не прошла валидацию (%1): %2")
                 .arg(val.errors.size())
                 .arg(firstErrors.join(QStringLiteral("; ")))},
            {QStringLiteral("validation"), val.toJson()}
        };
    }

    QString overridesPath = arguments.value(QStringLiteral("overrides_path")).toString().trimmed();
    if (overridesPath.isEmpty() && !resolvedPath.isEmpty()) {
        const QString sibling = QFileInfo(resolvedPath).dir().filePath(QStringLiteral("sheet_overrides.json"));
        if (QFileInfo::exists(sibling)) {
            overridesPath = sibling;
        }
    }
    AiSheetOverrides overrides;
    bool hasOverrides = false;
    if (!overridesPath.isEmpty() && QFileInfo::exists(overridesPath)) {
        QString ovErr;
        if (!AiSheetOverrides::loadFromFile(overridesPath, overrides, &ovErr)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), ovErr.isEmpty() ? QStringLiteral("Ошибка загрузки sheet_overrides.json.") : ovErr}
            };
        }
        hasOverrides = true;
    }

    AiTwinProjectionOptions opts;
    opts.failOnValidationErrors = false;
    const QString sax = arguments.value(QStringLiteral("section_axis")).toString().trimmed();
    if (!sax.isEmpty()) opts.sectionAxis = sax;
    if (arguments.contains(QStringLiteral("section_cut_mm")) && !arguments.value(QStringLiteral("section_cut_mm")).isNull()) {
        opts.hasSectionCutCoord = true;
        opts.sectionCutCoordMm = arguments.value(QStringLiteral("section_cut_mm")).toDouble(0.0);
    }
    const QString sname = arguments.value(QStringLiteral("section_name")).toString().trimmed();
    if (!sname.isEmpty()) opts.sectionName = sname;
    const QString lm = arguments.value(QStringLiteral("layout_mode")).toString().trimmed();
    if (!lm.isEmpty()) opts.layoutMode = lm;
    const QString sf = arguments.value(QStringLiteral("sheet_format")).toString().trimmed();
    if (!sf.isEmpty()) opts.sheetFormat = sf;
    opts.requestedScaleDenom = arguments.value(QStringLiteral("scale")).toDouble(0.0);
    opts.sheetCode = arguments.value(QStringLiteral("sheet_code")).toString().trimmed();
    opts.drawingTitle = arguments.value(QStringLiteral("title")).toString().trimmed();

    const QJsonArray vArr = arguments.value(QStringLiteral("views")).toArray();
    for (const QJsonValue &vv : vArr) {
        const QString s = vv.toString().trimmed();
        if (!s.isEmpty()) {
            opts.views.append(s);
        }
    }

    AiTwinMultiViewBundle bundle;
    QString projErr;
    if (!AiTwinDwgProjector::projectElevationsAndSections(ir, opts, bundle, hasOverrides ? &overrides : nullptr, &projErr)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), projErr.isEmpty() ? QStringLiteral("Ошибка построения разреза и фасадов из project_twin.json.") : projErr}
        };
    }

    QString outPath = arguments.value(QStringLiteral("output_path")).toString().trimmed();
    if (!outPath.isEmpty() && QFileInfo(outPath).isRelative()) {
        QString baseRoot = arguments.value(QStringLiteral("folder_path")).toString().trimmed();
        if (baseRoot.isEmpty() && !resolvedPath.isEmpty()) {
            const QDir twinDir = QFileInfo(resolvedPath).absoluteDir();
            baseRoot = (twinDir.dirName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) == 0)
                ? QFileInfo(twinDir.absolutePath()).absolutePath()
                : twinDir.absolutePath();
        } else if (!baseRoot.isEmpty() &&
                   QFileInfo(baseRoot).fileName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) == 0) {
            baseRoot = QFileInfo(QFileInfo(baseRoot).absoluteFilePath()).absolutePath();
        }
        if (!baseRoot.isEmpty()) {
            outPath = QDir(baseRoot).filePath(outPath);
        }
    }
    if (!outPath.isEmpty()) {
        QDir().mkpath(QFileInfo(outPath).absolutePath());
    }

    const bool renderPreview = arguments.value(QStringLiteral("also_render_preview")).toBool(true);
    QJsonObject dwgReq = bundle.toDwgBuilderRequestJson(outPath, renderPreview);

    static const char *kForwardKeys[] = {
        "target_project_id", "project_id", "upload_to_db", "_no_db_upload", "save_to_project", "doc_code"
    };
    for (const char *k : kForwardKeys) {
        const QString key = QLatin1String(k);
        if (arguments.contains(key)) {
            dwgReq.insert(key, arguments.value(key));
        }
    }

    const QJsonObject dwgResp = AiDwgEngine::buildDwgDrawing(dwgReq);
    if (!dwgResp.value(QStringLiteral("ok")).toBool()) {
        return dwgResp;
    }

    QJsonObject resObj = dwgResp.value(QStringLiteral("result")).toObject();
    QJsonObject tp = bundle.buildSummaryJson();
    tp.insert(QStringLiteral("ir_sha256"), ir.computeModelSha256());
    tp.insert(QStringLiteral("validation_warnings_count"), val.warnings.size());
    tp.insert(QStringLiteral("overrides_applied"), hasOverrides);
    resObj.insert(QStringLiteral("twin_projection"), tp);
    QStringList viewWarnings;
    for (const AiTwinProjectedView &v : bundle.views) viewWarnings += v.scene.warnings;
    viewWarnings.removeDuplicates();
    appendDrawingWarnings(resObj, val, viewWarnings);
    if (!resolvedPath.isEmpty()) {
        resObj.insert(QStringLiteral("twin_file_path"), QDir::toNativeSeparators(resolvedPath));
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), resObj}};
}

namespace {

struct Quota02TempDirGuard {
    QString path;
    ~Quota02TempDirGuard()
    {
        if (!path.isEmpty() && QDir(path).exists()) {
            QDir(path).removeRecursively();
        }
    }
};

QString quota02Token(const QString &raw)
{
    QString out;
    out.reserve(raw.size());
    for (const QChar &ch : raw) {
        out.append(ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('-')
                       ? ch
                       : QLatin1Char('_'));
    }
    while (out.contains(QStringLiteral("__"))) {
        out.replace(QStringLiteral("__"), QStringLiteral("_"));
    }
    while (out.startsWith(QLatin1Char('_')) || out.startsWith(QLatin1Char('-'))) out.remove(0, 1);
    while (out.endsWith(QLatin1Char('_')) || out.endsWith(QLatin1Char('-'))) out.chop(1);
    return out.isEmpty() ? QStringLiteral("x") : out;
}

QStringList quota02StringList(const QJsonValue &value)
{
    QStringList out;
    if (value.isArray()) {
        for (const QJsonValue &v : value.toArray()) {
            const QString s = v.toString().trimmed();
            if (!s.isEmpty() && !out.contains(s, Qt::CaseInsensitive)) out.append(s);
        }
    } else if (value.isString()) {
        for (const QString &part : value.toString().split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts)) {
            const QString s = part.trimmed();
            if (!s.isEmpty() && !out.contains(s, Qt::CaseInsensitive)) out.append(s);
        }
    }
    return out;
}

QStringList quota02Disciplines(const AiBuildingIr &ir)
{
    auto readFrom = [](const QJsonObject &obj, QStringList &out) {
        if (out.isEmpty()) out = quota02StringList(obj.value(QStringLiteral("disciplines")));
    };
    QStringList out;
    readFrom(ir.domainDataExtra, out);
    readFrom(ir.parameters, out);
    if (!out.isEmpty()) return out;

    static const QList<QPair<QString, QString>> kKnown = {
        {QStringLiteral("AR"), QStringLiteral("AR")},
        {QStringLiteral("KR"), QStringLiteral("KR")},
        {QStringLiteral("EOM"), QStringLiteral("EOM")},
        {QStringLiteral("OV"), QStringLiteral("OV")},
        {QStringLiteral("VK"), QStringLiteral("VK")},
        {QStringLiteral("SS"), QStringLiteral("SS")},
        {QStringLiteral("ES"), QStringLiteral("ES")},
        {QStringLiteral("GP"), QStringLiteral("GP")},
        {QStringLiteral("АР"), QStringLiteral("AR")},
        {QStringLiteral("КР"), QStringLiteral("KR")},
        {QStringLiteral("ЭОМ"), QStringLiteral("EOM")},
        {QStringLiteral("ОВ"), QStringLiteral("OV")},
        {QStringLiteral("ВК"), QStringLiteral("VK")}
    };
    for (const AiTwinArtifact &a : ir.artifacts) {
        QString text = (a.logicalId + QLatin1Char(' ') + a.path).toUpper();
        for (int i = 0; i < text.size(); ++i) {
            if (!text.at(i).isLetterOrNumber()) text[i] = QLatin1Char(' ');
        }
        const QStringList tokens = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (const auto &pair : kKnown) {
            if (tokens.contains(pair.first) && !out.contains(pair.second)) out.append(pair.second);
        }
    }
    if (out.isEmpty()) out.append(QStringLiteral("AR"));
    return out;
}

bool quota02LevelHasGeometry(const AiBuildingIr &ir, const QString &levelId)
{
    if (!ir.isAecDomain() || levelId.trimmed().isEmpty()) return true;
    for (const AiBuildingWall &w : ir.walls) {
        if (w.level.compare(levelId, Qt::CaseInsensitive) == 0) return true;
    }
    for (const AiBuildingRoom &r : ir.rooms) {
        if (r.level.trimmed().isEmpty() || r.level.compare(levelId, Qt::CaseInsensitive) == 0) return true;
    }
    for (const AiBuildingShaft &s : ir.shafts) {
        if (s.levels.isEmpty()) continue;
        for (const QString &lv : s.levels) {
            if (lv.compare(levelId, Qt::CaseInsensitive) == 0) return true;
        }
    }
    return false;
}

QStringList quota02CanonicalRoots(const QStringList &rawRoots)
{
    QStringList out;
    for (const QString &r : rawRoots) {
        const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(r, false);
        if (!c.isEmpty() && !out.contains(c, Qt::CaseInsensitive)) out.append(c);
    }
    return out;
}

void quota02ForwardBoundaryArgs(const QJsonObject &src, QJsonObject &dst)
{
    for (const char *k : {"_sandbox_temp_only", "_allowed_folders", "_allowed_write_roots",
                          "_allowed_read_roots", "_block_network_paths", "_workspace_output_root"}) {
        const QString key = QLatin1String(k);
        if (src.contains(key)) dst.insert(key, src.value(key));
    }
    dst.insert(QStringLiteral("_no_db_upload"), true);
}

} // namespace

QJsonObject execBuildProjectPackageFromTwinTool(const QJsonObject &arguments)
{
    QElapsedTimer elapsed;
    elapsed.start();
    auto fail = [&](const QString &error, const QJsonObject &extra = QJsonObject()) {
        QJsonObject out{{QStringLiteral("ok"), false},
                        {QStringLiteral("error"), error},
                        {QStringLiteral("elapsed_ms"), elapsed.elapsed()}};
        for (auto it = extra.constBegin(); it != extra.constEnd(); ++it) {
            out.insert(it.key(), it.value());
        }
        return out;
    };
    auto cancelledFail = [&]() {
        return fail(QStringLiteral("Операция отменена: пакетная генерация прервана, временные файлы удалены."),
                    QJsonObject{{QStringLiteral("cancelled"), true}});
    };
    if (AiToolCancellation::isCancelled()) return cancelledFail();

    // ── 1. Strict output_dir boundary (workspace / attached folder / temp sandbox) ──
    const QString outputDirRaw = arguments.value(QStringLiteral("output_dir")).toString().trimmed();
    if (outputDirRaw.isEmpty()) {
        return fail(QStringLiteral("Укажите output_dir — каталог для DWG/IFC/PDF пакета (внутри рабочей папки)."));
    }
    const bool sandboxOnly = arguments.value(QStringLiteral("_sandbox_temp_only")).toBool(false);
    const QStringList allowedWriteRoots = quota02StringList(arguments.value(QStringLiteral("_allowed_write_roots")));
    const QStringList allowedFolders = quota02StringList(arguments.value(QStringLiteral("_allowed_folders")));
    const QStringList allowedReadRoots = quota02StringList(arguments.value(QStringLiteral("_allowed_read_roots")));
    const QString workspaceOutputRoot = arguments.value(QStringLiteral("_workspace_output_root")).toString().trimmed();

    QString outCandidate = outputDirRaw;
    if (QDir::isRelativePath(outCandidate)) {
        if (sandboxOnly) {
            outCandidate = QDir(AiCadOfficeEngine::defaultTempDir()).filePath(outCandidate);
        } else if (!workspaceOutputRoot.isEmpty()) {
            outCandidate = QDir(workspaceOutputRoot).filePath(outCandidate);
        } else if (!allowedWriteRoots.isEmpty()) {
            outCandidate = QDir(allowedWriteRoots.first()).filePath(outCandidate);
        } else if (!allowedFolders.isEmpty()) {
            outCandidate = QDir(allowedFolders.first()).filePath(outCandidate);
        } else {
            outCandidate = QDir::current().filePath(outCandidate);
        }
    }
    if (AiFileBoundaryPolicy::isNetworkOrUncPath(outputDirRaw) ||
        AiFileBoundaryPolicy::isNetworkOrUncPath(outCandidate)) {
        return fail(QStringLiteral("Сетевой или UNC-путь output_dir запрещён: %1").arg(outputDirRaw),
                    QJsonObject{{QStringLiteral("error_code"), QStringLiteral("network_path_forbidden")}});
    }
    QString outCanonErr;
    const QString outputDirCanon = AiFileBoundaryPolicy::resolveCanonicalPath(
        QDir::cleanPath(QFileInfo(outCandidate).absoluteFilePath()), false, &outCanonErr);
    if (outputDirCanon.isEmpty()) {
        return fail(QStringLiteral("Некорректный или недоступный output_dir «%1»: %2").arg(outputDirRaw, outCanonErr),
                    QJsonObject{{QStringLiteral("error_code"), QStringLiteral("path_outside_allowed_folders")}});
    }
    auto inside = [](const QString &p, const QStringList &roots) {
        return !p.isEmpty() && !roots.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(p, roots);
    };
    if (sandboxOnly) {
        const QStringList tempRoots = quota02CanonicalRoots({QDir::tempPath(), AiCadOfficeEngine::defaultTempDir()});
        if (!inside(outputDirCanon, tempRoots)) {
            return fail(QStringLiteral("В режиме Plan Staging (temp-песочница) output_dir разрешён только внутри temp; путь «%1» вне неё.").arg(outputDirRaw),
                        QJsonObject{{QStringLiteral("error_code"), QStringLiteral("path_outside_allowed_folders")}});
        }
    } else if (!allowedWriteRoots.isEmpty()) {
        if (!inside(outputDirCanon, quota02CanonicalRoots(allowedWriteRoots))) {
            return fail(QStringLiteral("output_dir «%1» выходит за пределы разрешённой рабочей папки вывода.").arg(outputDirRaw),
                        QJsonObject{{QStringLiteral("error_code"), QStringLiteral("write_path_outside_boundary")}});
        }
    } else if (!allowedFolders.isEmpty()) {
        if (!inside(outputDirCanon, quota02CanonicalRoots(allowedFolders))) {
            return fail(QStringLiteral("output_dir «%1» выходит за пределы прикреплённых рабочих папок пользователя.").arg(outputDirRaw),
                        QJsonObject{{QStringLiteral("error_code"), QStringLiteral("write_path_outside_boundary")}});
        }
    }

    // ── 2. Resolve & validate the twin file ──
    QString twinArg = arguments.value(QStringLiteral("twin_path")).toString().trimmed();
    if (twinArg.isEmpty()) twinArg = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    if (twinArg.isEmpty()) {
        return fail(QStringLiteral("Укажите twin_path (или file_path) к project_twin.json."));
    }
    QString twinCandidate = twinArg;
    if (QDir::isRelativePath(twinCandidate)) {
        if (!allowedFolders.isEmpty()) twinCandidate = QDir(allowedFolders.first()).filePath(twinCandidate);
        else if (!allowedWriteRoots.isEmpty()) twinCandidate = QDir(allowedWriteRoots.first()).filePath(twinCandidate);
        else twinCandidate = QDir::current().filePath(twinCandidate);
    }
    const QString twinAbs = AiFileBoundaryPolicy::resolveCanonicalPath(
        QDir::cleanPath(QFileInfo(twinCandidate).absoluteFilePath()), true);
    if (twinAbs.isEmpty() || !QFileInfo::exists(twinAbs) || !QFileInfo(twinAbs).isFile()) {
        return fail(QStringLiteral("Файл project_twin.json не найден: %1").arg(twinArg),
                    QJsonObject{{QStringLiteral("error_code"), QStringLiteral("twin_not_found")}});
    }
    if (!allowedReadRoots.isEmpty() && !inside(twinAbs, quota02CanonicalRoots(allowedReadRoots))) {
        return fail(QStringLiteral("twin_path «%1» выходит за пределы разрешённых источников чтения.").arg(twinArg),
                    QJsonObject{{QStringLiteral("error_code"), QStringLiteral("read_path_outside_boundary")}});
    }
    AiBuildingIr ir;
    QString loadErr;
    if (!AiBuildingIr::loadFromFile(twinAbs, ir, &loadErr)) {
        return fail(loadErr.isEmpty() ? QStringLiteral("Ошибка загрузки project_twin.json.") : loadErr);
    }
    const AiIrValidationReport val = ir.validate();
    if (!val.ok) {
        QJsonArray valErrors;
        QStringList shortErrors;
        for (const AiIrValidationIssue &iss : val.errors) {
            valErrors.append(QStringLiteral("%1: %2").arg(iss.code.isEmpty() ? iss.elementId : iss.code, iss.message));
            if (shortErrors.size() < 5) shortErrors.append(iss.message);
        }
        return fail(QStringLiteral("Модель project_twin.json не прошла валидацию (%1): %2")
                        .arg(val.errors.size()).arg(shortErrors.join(QStringLiteral("; "))),
                    QJsonObject{{QStringLiteral("validation_errors"), valErrors}});
    }
    AiComponentLibraryRegistry::createDefaultRegistry().expandTwinComponents(ir, true);
    const QString projectRoot = AiProjectTwinSync::inferProjectRootDir(
        twinAbs, ir, arguments.value(QStringLiteral("project_root")).toString().trimmed());

    // Optional sheet overrides (sibling file or explicit argument).
    QString overridesPath = arguments.value(QStringLiteral("overrides_path")).toString().trimmed();
    if (overridesPath.isEmpty()) {
        const QString sibling = QFileInfo(twinAbs).dir().filePath(QStringLiteral("sheet_overrides.json"));
        if (QFileInfo::exists(sibling)) overridesPath = sibling;
    }
    AiSheetOverrides overrides;
    bool hasOverrides = false;
    if (!overridesPath.isEmpty() && QFileInfo::exists(overridesPath)) {
        QString ovErr;
        if (!AiSheetOverrides::loadFromFile(overridesPath, overrides, &ovErr)) {
            return fail(ovErr.isEmpty() ? QStringLiteral("Ошибка загрузки sheet_overrides.json.") : ovErr);
        }
        hasOverrides = true;
    }

    // ── 3. Levels × disciplines matrix (universal, derived from twin.json/arguments) ──
    QStringList levels = quota02StringList(arguments.value(QStringLiteral("levels")));
    if (levels.isEmpty()) levels = quota02StringList(arguments.value(QStringLiteral("level_ids")));
    if (levels.isEmpty()) {
        for (const AiBuildingLevel &lv : ir.levels) {
            if (!lv.id.trimmed().isEmpty()) levels.append(lv.id.trimmed());
        }
    }
    if (levels.isEmpty()) {
        // Non-AEC twins without explicit levels still get one generic plan per discipline.
        levels.append(QString());
    } else if (!ir.levels.isEmpty()) {
        QStringList validIds;
        for (const AiBuildingLevel &lv : ir.levels) validIds.append(lv.id);
        for (const QString &lid : levels) {
            if (ir.findLevel(lid) == nullptr) {
                return fail(QStringLiteral("Уровень '%1' не найден в model levels [%2].").arg(lid, validIds.join(QStringLiteral(", "))),
                            QJsonObject{{QStringLiteral("error_code"), QStringLiteral("invalid_level")}});
            }
        }
    }
    QStringList disciplines = quota02StringList(arguments.value(QStringLiteral("disciplines")));
    if (disciplines.isEmpty()) disciplines = quota02Disciplines(ir);
    if (disciplines.isEmpty()) disciplines.append(QStringLiteral("AR"));

    const bool isMechTwin = AiMechAssemblyProjector::isMechDomain(ir.effectiveDomain());
    const bool includeViews = arguments.value(QStringLiteral("include_elevations_and_sections")).toBool(true);
    const bool includeIfc = arguments.value(QStringLiteral("include_ifc")).toBool(true);
    const bool includeStep = arguments.value(QStringLiteral("include_step")).toBool(isMechTwin);
    const bool includePdf = arguments.value(QStringLiteral("include_pdf_album")).toBool(true);
    const bool renderPreview = arguments.value(QStringLiteral("also_render_preview")).toBool(false);
    const QString sheetFormatArg = arguments.value(QStringLiteral("sheet_format")).toString().trimmed();
    const QString sheetFormat = sheetFormatArg.isEmpty() ? QStringLiteral("AUTO") : sheetFormatArg.toUpper();
    const bool landscape = arguments.value(QStringLiteral("landscape")).toBool(true);
    const double requestedScale = arguments.value(QStringLiteral("scale")).toDouble(0.0);
    const bool includeRoomExplication = arguments.value(QStringLiteral("include_room_explication")).toBool(true);
    const bool includeOpeningMarks = arguments.value(QStringLiteral("include_opening_marks")).toBool(true);
    const bool includeMepPanels = arguments.value(QStringLiteral("include_mep_panels")).toBool(true);
    const QString titlePrefix = arguments.value(QStringLiteral("title")).toString().trimmed();
    const QString projectCode = ir.project.code.trimmed();

    if (!QDir().mkpath(outputDirCanon)) {
        return fail(QStringLiteral("Не удалось создать output_dir: %1").arg(QDir::toNativeSeparators(outputDirCanon)));
    }
    const QString stagingDir = QDir(outputDirCanon).filePath(
        QStringLiteral(".aicore_pkg_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(10)));
    if (!QDir().mkpath(stagingDir)) {
        return fail(QStringLiteral("Не удалось создать временный каталог пакета."));
    }
    Quota02TempDirGuard stagingGuard{stagingDir};

    struct PkgOut {
        QString kind; // dwg | ifc | pdf
        QString level;
        QString discipline;
        QString stagingPath;
        QString finalPath;
        QString logicalId;
        QString sheetNumber;
    };
    QList<PkgOut> outputs;
    QStringList warnings;
    QJsonArray visualReviews;
    auto collectVisualReview = [&visualReviews](const QJsonObject &response, const QString &label) {
        const QJsonObject r = response.value(QStringLiteral("result")).toObject();
        const QJsonObject vrDirect = r.value(QStringLiteral("visual_review")).toObject();
        if (!vrDirect.isEmpty()) {
            QJsonObject entry = vrDirect;
            entry.insert(QStringLiteral("sheet"), label);
            visualReviews.append(entry);
            return;
        }
        const QString previewPath = r.value(QStringLiteral("preview_png")).toString(
            r.value(QStringLiteral("image_path")).toString()).trimmed();
        if (!previewPath.isEmpty() && QFileInfo::exists(previewPath)) {
            AiVisualReviewInput vrIn;
            vrIn.artifactPath = previewPath;
            vrIn.artifactKind = QStringLiteral("sheet_2d");
            if (r.value(QStringLiteral("quality_report")).isObject()) {
                vrIn.qualityReport = r.value(QStringLiteral("quality_report")).toObject();
            }
            QJsonObject entry = AiArtifactVisualReviewer::reviewArtifact(vrIn).toJson();
            entry.insert(QStringLiteral("sheet"), label);
            visualReviews.append(entry);
        }
    };
    auto appendResultWarnings = [&warnings](const QJsonObject &response) {
        const QJsonObject r = response.value(QStringLiteral("result")).toObject();
        for (const char *key : {"warnings", "assumptions"}) {
            for (const QJsonValue &v : r.value(QLatin1String(key)).toArray()) {
                const QString text = v.isObject() ? v.toObject().value(QStringLiteral("message")).toString() : v.toString();
                if (!text.trimmed().isEmpty()) warnings << text;
            }
        }
    };
    for (const AiIrValidationIssue &w : val.warnings) {
        warnings.append(QStringLiteral("%1: %2").arg(w.code.isEmpty() ? w.elementId : w.code, w.message));
    }
    QJsonArray validationErrors;
    QJsonArray generatedFiles;
    int sheetsCount = 0;
    int movedAnnotations = 0;
    int unresolvedAnnotations = 0;
    int clearanceClashes = 0;

    auto forwardBoundary = [&](QJsonObject req) {
        quota02ForwardBoundaryArgs(arguments, req);
        return req;
    };

    int sheetSeq = 0;
    const QString baseDisc = disciplines.first();
    QSet<QString> usedArtifactIds;
    auto artifactTokens = [](const AiTwinArtifact &a) {
        QString text = (a.logicalId + QLatin1Char(' ') + a.path).toUpper();
        for (int i = 0; i < text.size(); ++i) {
            if (!text.at(i).isLetterOrNumber()) text[i] = QLatin1Char(' ');
        }
        return text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    };
    auto artifactResolvedAbs = [&](const AiTwinArtifact &a) {
        const QString p = QFileInfo(a.path).isAbsolute() ? a.path : QDir(projectRoot).filePath(a.path);
        return QDir::cleanPath(QFileInfo(p).absoluteFilePath());
    };
    auto artifactInsideOutput = [&](const AiTwinArtifact &a) {
        const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(artifactResolvedAbs(a), false);
        return !c.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(c, QStringList{outputDirCanon});
    };
    auto levelMatchesTokens = [](const QString &lvTok, const QStringList &toks) -> bool {
        if (lvTok.isEmpty()) return true;
        if (toks.contains(lvTok)) return true;
        static const QHash<QString, QStringList> kSynonyms = {
            {QStringLiteral("L1"), {QStringLiteral("1F"), QStringLiteral("F1"), QStringLiteral("1ET"), QStringLiteral("01")}},
            {QStringLiteral("L2"), {QStringLiteral("2F"), QStringLiteral("F2"), QStringLiteral("2ET"), QStringLiteral("02")}},
            {QStringLiteral("L3"), {QStringLiteral("3F"), QStringLiteral("F3"), QStringLiteral("3ET"), QStringLiteral("03")}},
            {QStringLiteral("ATTIC"), {QStringLiteral("CH"), QStringLiteral("ROOF")}}
        };
        if (kSynonyms.contains(lvTok)) {
            for (const QString &syn : kSynonyms.value(lvTok)) {
                if (toks.contains(syn)) return true;
            }
        }
        for (auto it = kSynonyms.constBegin(); it != kSynonyms.constEnd(); ++it) {
            if (it.value().contains(lvTok)) {
                if (toks.contains(it.key())) return true;
                for (const QString &syn : it.value()) {
                    if (toks.contains(syn)) return true;
                }
            }
        }
        return false;
    };
    auto hasAnyOtherLevelToken = [&](const QString &lvTok, const QStringList &toks) -> bool {
        static const QStringList kAllLevels = {
            QStringLiteral("L1"), QStringLiteral("1F"), QStringLiteral("F1"), QStringLiteral("1ET"),
            QStringLiteral("L2"), QStringLiteral("2F"), QStringLiteral("F2"), QStringLiteral("2ET"),
            QStringLiteral("L3"), QStringLiteral("3F"), QStringLiteral("F3"), QStringLiteral("3ET"),
            QStringLiteral("ATTIC"), QStringLiteral("CH"), QStringLiteral("ROOF")
        };
        for (const QString &cand : kAllLevels) {
            if (toks.contains(cand) && !levelMatchesTokens(lvTok, QStringList{cand})) {
                return true;
            }
        }
        return false;
    };
    auto isViewArtifact = [&](const AiTwinArtifact &a, const QStringList &toks) -> bool {
        const QStringList viewTokens = {QStringLiteral("SEC"), QStringLiteral("FAC"), QStringLiteral("ELEV"),
                                        QStringLiteral("VIEWS"), QStringLiteral("SECTION"), QStringLiteral("FACADE")};
        const QString pathLow = a.path.toLower();
        if (pathLow.contains(QStringLiteral("section")) || pathLow.contains(QStringLiteral("facade")) ||
            pathLow.contains(QStringLiteral("views")) || pathLow.contains(QStringLiteral("разрез")) ||
            pathLow.contains(QStringLiteral("фасад"))) {
            return true;
        }
        for (const QString &vt : viewTokens) {
            if (toks.contains(vt)) return true;
        }
        return false;
    };
    auto pickExistingDwgArtifact = [&](const QString &disc, const QString &lv, bool views) -> const AiTwinArtifact * {
        const QString discTok = quota02Token(disc).toUpper();
        const QString lvTok = quota02Token(lv).toUpper();
        // Pass 1: exact discipline + level (including synonyms L1<->1F, L2<->2F, etc.)
        for (const AiTwinArtifact &a : ir.artifacts) {
            if (a.kind.compare(QLatin1String("dwg"), Qt::CaseInsensitive) != 0) continue;
            if (usedArtifactIds.contains(a.logicalId)) continue;
            if (!artifactInsideOutput(a)) continue;
            const QStringList toks = artifactTokens(a);
            const bool isView = isViewArtifact(a, toks);
            if (views) {
                if (isView) return &a;
            } else {
                if (isView) continue;
                if (toks.contains(discTok) && levelMatchesTokens(lvTok, toks)) {
                    return &a;
                }
            }
        }
        // Pass 2: discipline-only non-view artifact with no conflicting level token (e.g. kr_plan / eom_plan)
        if (!views && !lvTok.isEmpty()) {
            for (const AiTwinArtifact &a : ir.artifacts) {
                if (a.kind.compare(QLatin1String("dwg"), Qt::CaseInsensitive) != 0) continue;
                if (usedArtifactIds.contains(a.logicalId)) continue;
                if (!artifactInsideOutput(a)) continue;
                const QStringList toks = artifactTokens(a);
                if (isViewArtifact(a, toks)) continue;
                if (toks.contains(discTok) && !hasAnyOtherLevelToken(lvTok, toks)) {
                    return &a;
                }
            }
        }
        return nullptr;
    };
    auto pickExistingKindArtifact = [&](const QString &kind) -> const AiTwinArtifact * {
        for (const AiTwinArtifact &a : ir.artifacts) {
            if (usedArtifactIds.contains(a.logicalId)) continue;
            if (a.kind.compare(kind, Qt::CaseInsensitive) != 0) continue;
            if (!artifactInsideOutput(a)) continue;
            return &a;
        }
        return nullptr;
    };
    for (const QString &disc : disciplines) {
        const QString discUp = disc.trimmed().toUpper();
        if (ir.isAecDomain() &&
            (discUp == QLatin1String("EOM") || discUp == QLatin1String("ЭОМ")) &&
            ir.mep.electricalPanels.isEmpty()) {
            warnings.append(QStringLiteral(
                "Дисциплина ЭОМ: в project_twin.json не заданы электрощиты/оборудование (mep.electrical_panels пуст) — сформирована архитектурная подоснова."));
        }
        for (const QString &lv : levels) {
            if (AiToolCancellation::isCancelled()) return cancelledFail();
            if (!quota02LevelHasGeometry(ir, lv)) {
                warnings.append(QStringLiteral("Уровень '%1' не содержит геометрии/помещений — листы для дисциплины %2 пропущены.")
                                    .arg(lv, disc));
                continue;
            }
            AiTwinProjectionOptions popts;
            popts.levelId = lv;
            popts.discipline = disc;
            popts.failOnValidationErrors = true;
            popts.sheetFormat = sheetFormat;
            popts.landscape = landscape;
            popts.requestedScaleDenom = requestedScale;
            popts.includeRoomExplication = includeRoomExplication;
            popts.includeOpeningMarks = includeOpeningMarks;
            popts.includeMepPanels = includeMepPanels;
            // The code of the sheet comes from the projector, the same as in build_dwg_from_twin.
            popts.sheetNumber = QString::number(++sheetSeq);
            if (!titlePrefix.isEmpty()) {
                popts.drawingTitle = QStringLiteral("%1 (%2)").arg(titlePrefix, lv.isEmpty() ? disc : lv);
            }
            AiLayout2dScene scene;
            QString projErr;
            const bool projected = (isMechTwin && lv.isEmpty())
                ? AiMechAssemblyProjector().project(ir, popts, scene, hasOverrides ? &overrides : nullptr, &projErr)
                : AiTwinDwgProjector::projectPlan(ir, popts, scene, hasOverrides ? &overrides : nullptr, &projErr);
            if (!projected) {
                return fail(projErr.isEmpty()
                                ? QStringLiteral("Ошибка проекции листа %1/%2.").arg(disc, lv)
                                : projErr,
                            QJsonObject{{QStringLiteral("validation_errors"), validationErrors}});
            }
            if (AiToolCancellation::isCancelled()) return cancelledFail();
            const QString fileName = QStringLiteral("%1_%2_Plan.dwg")
                                         .arg(quota02Token(disc),
                                              lv.trimmed().isEmpty() ? QStringLiteral("generic") : quota02Token(lv));
            PkgOut out;
            out.kind = QStringLiteral("dwg");
            out.level = lv;
            out.discipline = disc;
            out.sheetNumber = popts.sheetNumber;
            out.stagingPath = QDir(stagingDir).filePath(fileName);
            out.finalPath = QDir(outputDirCanon).filePath(fileName);
            if (const AiTwinArtifact *decl = pickExistingDwgArtifact(disc, lv, false)) {
                out.logicalId = decl->logicalId;
                out.finalPath = artifactResolvedAbs(*decl);
                usedArtifactIds.insert(decl->logicalId);
            }
            QJsonObject dwgReq = forwardBoundary(scene.toDwgBuilderRequestJson(out.stagingPath, renderPreview));
            const QJsonObject dwgResp = AiDwgEngine::buildDwgDrawing(dwgReq);
            if (!dwgResp.value(QStringLiteral("ok")).toBool(false)) {
                return fail(dwgResp.value(QStringLiteral("error")).toString(
                                QStringLiteral("Ошибка генерации DWG %1.").arg(fileName)),
                            QJsonObject{{QStringLiteral("validation_errors"), validationErrors}});
            }
            if (AiToolCancellation::isCancelled()) return cancelledFail();
            outputs.append(out);
            warnings += scene.warnings;
            appendResultWarnings(dwgResp);
            if (renderPreview) collectVisualReview(dwgResp, fileName);
            ++sheetsCount;
            movedAnnotations += scene.movedAnnotationsCount;
            unresolvedAnnotations += scene.unresolvedAnnotationsCount;
            clearanceClashes += scene.clearanceClashes.size();
        }
    }

    // Elevations / sections: a single multi-sheet DWG bundle via AiTwinDwgProjector.
    if (includeViews) {
        if (AiToolCancellation::isCancelled()) return cancelledFail();
        AiTwinProjectionOptions vopts;
        vopts.discipline = baseDisc;
        vopts.sheetFormat = sheetFormat;
        vopts.landscape = landscape;
        vopts.requestedScaleDenom = requestedScale;
        vopts.sheetNumber = QString::number(sheetSeq + 1); // one numbering for the whole album
        AiTwinMultiViewBundle bundle;
        QString viewErr;
        if (AiTwinDwgProjector::projectElevationsAndSections(ir, vopts, bundle, hasOverrides ? &overrides : nullptr, &viewErr) &&
            !bundle.views.isEmpty()) {
            const QString fileName = QStringLiteral("%1_Views_Sections_Facades.dwg").arg(quota02Token(baseDisc));
            PkgOut out;
            out.kind = QStringLiteral("dwg");
            out.discipline = baseDisc;
            out.sheetNumber = vopts.sheetNumber;
            out.stagingPath = QDir(stagingDir).filePath(fileName);
            out.finalPath = QDir(outputDirCanon).filePath(fileName);
            if (const AiTwinArtifact *decl = pickExistingDwgArtifact(baseDisc, QString(), true)) {
                out.logicalId = decl->logicalId;
                out.finalPath = artifactResolvedAbs(*decl);
                usedArtifactIds.insert(decl->logicalId);
            }
            QJsonObject dwgReq = forwardBoundary(bundle.toDwgBuilderRequestJson(out.stagingPath, renderPreview));
            const QJsonObject dwgResp = AiDwgEngine::buildDwgDrawing(dwgReq);
            if (!dwgResp.value(QStringLiteral("ok")).toBool(false)) {
                return fail(dwgResp.value(QStringLiteral("error")).toString(
                                QStringLiteral("Ошибка генерации DWG видов %1.").arg(fileName)));
            }
            if (AiToolCancellation::isCancelled()) return cancelledFail();
            outputs.append(out);
            sheetsCount += bundle.views.size();
            appendResultWarnings(dwgResp);
            for (const AiTwinProjectedView &v : bundle.views) warnings += v.scene.warnings;
            for (const AiTwinProjectedView &v : bundle.views) {
                movedAnnotations += v.scene.movedAnnotationsCount;
                unresolvedAnnotations += v.scene.unresolvedAnnotationsCount;
                clearanceClashes += v.scene.clearanceClashes.size();
            }
        } else {
            warnings.append(QStringLiteral("Виды (разрезы/фасады) не сформированы: %1")
                                .arg(viewErr.isEmpty() ? QStringLiteral("проекция недоступна для этой модели") : viewErr));
        }
    }

    // IFC4 export via AiBimEngine/AiIfcBuilder.
    QString ifcFinalPath;
    if (includeIfc) {
        if (AiToolCancellation::isCancelled()) return cancelledFail();
        const QString baseName = projectCode.isEmpty() ? QStringLiteral("Project") : quota02Token(projectCode);
        const QString fileName = QStringLiteral("%1_BIM.ifc").arg(baseName);
        PkgOut out;
        out.kind = QStringLiteral("ifc");
        out.stagingPath = QDir(stagingDir).filePath(fileName);
        out.finalPath = QDir(outputDirCanon).filePath(fileName);
        if (const AiTwinArtifact *decl = pickExistingKindArtifact(QStringLiteral("ifc"))) {
            out.logicalId = decl->logicalId;
            out.finalPath = artifactResolvedAbs(*decl);
            usedArtifactIds.insert(decl->logicalId);
        }
        QJsonObject ifcReq{{QStringLiteral("file_path"), QDir::toNativeSeparators(twinAbs)},
                           {QStringLiteral("output_path"), QDir::toNativeSeparators(out.stagingPath)},
                           {QStringLiteral("schema"), QStringLiteral("IFC4")},
                           {QStringLiteral("run_audit"), false}};
        QJsonObject ifcResp = AiBimEngine::buildIfcFromTwin(ifcReq);
        if (!ifcResp.value(QStringLiteral("ok")).toBool(false)) {
            return fail(ifcResp.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка экспорта IFC4.")));
        }
        if (AiToolCancellation::isCancelled()) return cancelledFail();
        ifcFinalPath = out.finalPath;
        outputs.append(out);
        appendResultWarnings(ifcResp);
    }

    // STEP AP214 export via AiStepExchange (enabled by default for mech_assembly_v1).
    QString stepFinalPath;
    if (includeStep && !ir.nodes.isEmpty()) {
        if (AiToolCancellation::isCancelled()) return cancelledFail();
        const QString baseName = projectCode.isEmpty() ? QStringLiteral("Project") : quota02Token(projectCode);
        const QString fileName = QStringLiteral("%1_Assembly.step").arg(baseName);
        PkgOut out;
        out.kind = QStringLiteral("step");
        out.stagingPath = QDir(stagingDir).filePath(fileName);
        out.finalPath = QDir(outputDirCanon).filePath(fileName);
        if (const AiTwinArtifact *decl = pickExistingKindArtifact(QStringLiteral("step"))) {
            out.logicalId = decl->logicalId;
            out.finalPath = artifactResolvedAbs(*decl);
            usedArtifactIds.insert(decl->logicalId);
        }
        QString stepErr;
        if (!AiStepExchange::exportStepFromTwin(ir, out.stagingPath, &stepErr)) {
            return fail(stepErr.isEmpty() ? QStringLiteral("Ошибка экспорта STEP AP214.") : stepErr);
        }
        if (AiToolCancellation::isCancelled()) return cancelledFail();
        stepFinalPath = out.finalPath;
        outputs.append(out);
    }

    // Merged PDF album via AiDwgEngine::publishDwgAlbum over the generated DWG files.
    QString pdfFinalPath;
    if (includePdf) {
        if (AiToolCancellation::isCancelled()) return cancelledFail();
        QJsonArray drawings;
        for (const PkgOut &o : outputs) {
            if (o.kind == QLatin1String("dwg")) {
                drawings.append(QJsonObject{{QStringLiteral("file_path"), QDir::toNativeSeparators(o.stagingPath)}});
            }
        }
        if (!drawings.isEmpty()) {
            const QString baseName = projectCode.isEmpty() ? QStringLiteral("Project") : quota02Token(projectCode);
            const QString fileName = QStringLiteral("%1_Album.pdf").arg(baseName);
            PkgOut out;
            out.kind = QStringLiteral("pdf");
            out.stagingPath = QDir(stagingDir).filePath(fileName);
            out.finalPath = QDir(outputDirCanon).filePath(fileName);
            if (const AiTwinArtifact *decl = pickExistingKindArtifact(QStringLiteral("pdf"))) {
                out.logicalId = decl->logicalId;
                out.finalPath = artifactResolvedAbs(*decl);
                usedArtifactIds.insert(decl->logicalId);
            }
            QJsonObject albumArgs{
                {QStringLiteral("drawings"), drawings},
                {QStringLiteral("output_mode"), QStringLiteral("merged")},
                {QStringLiteral("output_pdf"), QDir::toNativeSeparators(out.stagingPath)},
                {QStringLiteral("output_dir"), QDir::toNativeSeparators(stagingDir)},
                {QStringLiteral("album_title"), ir.project.name},
                {QStringLiteral("code"), ir.project.code},
                {QStringLiteral("stage"), ir.project.stage},
                {QStringLiteral("render_contact_sheet"), false}
            };
            for (const char *k : {"plot_style", "plot_style_path"}) {
                const QString key = QLatin1String(k);
                if (arguments.contains(key)) albumArgs.insert(key, arguments.value(key));
            }
            albumArgs = forwardBoundary(albumArgs);
            const QJsonObject albumResp = AiDwgEngine::publishDwgAlbum(albumArgs);
            if (!albumResp.value(QStringLiteral("ok")).toBool(false)) {
                return fail(albumResp.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка публикации PDF-альбома.")));
            }
            if (AiToolCancellation::isCancelled()) return cancelledFail();
            if (!QFileInfo::exists(out.stagingPath) || QFileInfo(out.stagingPath).size() <= 0) {
                return fail(QStringLiteral("PDF-альбом не был создан: %1").arg(QDir::toNativeSeparators(out.finalPath)));
            }
            pdfFinalPath = out.finalPath;
            outputs.append(out);
        } else {
            warnings.append(QStringLiteral("Нет DWG-листов для публикации PDF-альбома — альбом пропущен."));
        }
    }

    if (AiToolCancellation::isCancelled()) return cancelledFail();

    // ── 4. Commit all staged files to output_dir (nothing is left half-written in output_dir) ──
    QStringList committedPaths;
    for (const PkgOut &o : outputs) {
        if (QFileInfo::exists(o.finalPath) && !QFile::remove(o.finalPath)) {
            return fail(QStringLiteral("Не удалось перезаписать существующий файл: %1").arg(QDir::toNativeSeparators(o.finalPath)));
        }
        QDir().mkpath(QFileInfo(o.finalPath).absolutePath());
        bool moved = QFile::rename(o.stagingPath, o.finalPath);
        if (!moved) {
            moved = QFile::copy(o.stagingPath, o.finalPath);
            if (moved) QFile::remove(o.stagingPath);
        }
        if (!moved) {
            for (const QString &p : committedPaths) QFile::remove(p);
            return fail(QStringLiteral("Не удалось зафиксировать результат в %1").arg(QDir::toNativeSeparators(o.finalPath)));
        }
        committedPaths.append(o.finalPath);
    }
    stagingGuard.path.clear();
    QDir(stagingDir).removeRecursively();

    // ── 5. Register/stamp generated artifacts as IN_SYNC via AiProjectTwinSync + save twin ──
    int stampedCount = 0;
    QJsonArray syncErrors;
    const QString rootCanon = AiFileBoundaryPolicy::resolveCanonicalPath(projectRoot, false);
    for (PkgOut &o : outputs) {
        const QString finalCanon = AiFileBoundaryPolicy::resolveCanonicalPath(o.finalPath, true);
        QString relPath = QDir::toNativeSeparators(o.finalPath);
        if (!rootCanon.isEmpty() && !finalCanon.isEmpty() &&
            AiFileBoundaryPolicy::isCanonicalPathInsideRoots(finalCanon, QStringList{rootCanon})) {
            relPath = QDir(QDir::fromNativeSeparators(projectRoot)).relativeFilePath(o.finalPath);
            relPath = QDir::fromNativeSeparators(relPath);
        }
        AiTwinArtifact *existing = o.logicalId.isEmpty() ? nullptr : ir.findArtifactMutable(o.logicalId);
        if (!existing) {
            for (AiTwinArtifact &a : ir.artifacts) {
                const QString ap = QFileInfo(a.path).isAbsolute()
                    ? a.path
                    : QDir(projectRoot).filePath(a.path);
                if (AiFileBoundaryPolicy::areSameCanonicalPath(ap, o.finalPath)) {
                    existing = &a;
                    break;
                }
            }
        }
        QString logicalId = existing ? existing->logicalId : QString();
        if (existing) {
            logicalId = existing->logicalId;
            existing->kind = o.kind;
        } else {
            QString baseId = QStringLiteral("pkg_%1").arg(quota02Token(o.kind));
            if (!o.discipline.isEmpty()) baseId += QLatin1Char('_') + quota02Token(o.discipline).toLower();
            if (!o.level.isEmpty()) baseId += QLatin1Char('_') + quota02Token(o.level).toLower();
            if (o.kind == QLatin1String("dwg") && o.level.isEmpty() && o.finalPath.contains(QStringLiteral("Views"))) {
                baseId += QStringLiteral("_views");
            }
            if (o.kind == QLatin1String("pdf")) baseId = QStringLiteral("pkg_album_pdf");
            if (o.kind == QLatin1String("ifc")) baseId = QStringLiteral("pkg_bim_ifc");
            if (o.kind == QLatin1String("step")) baseId = QStringLiteral("pkg_assembly_step");
            logicalId = baseId;
            int suffix = 2;
            while (ir.findArtifact(logicalId) != nullptr) {
                logicalId = QStringLiteral("%1_%2").arg(baseId).arg(suffix++);
            }
            AiTwinArtifact art;
            art.logicalId = logicalId;
            art.path = relPath;
            art.kind = o.kind;
            art.status = QStringLiteral("pending");
            ir.artifacts.append(art);
        }
        o.logicalId = logicalId;
        if (AiTwinArtifact *stored = o.sheetNumber.isEmpty() ? nullptr : ir.findArtifactMutable(logicalId)) {
            stored->extra.insert(QStringLiteral("sheet_number"), o.sheetNumber); // a later rebuild keeps the number
        }
        QString stampErr;
        if (AiProjectTwinSync::stampArtifactSynced(ir, logicalId, projectRoot, &stampErr)) {
            ++stampedCount;
        } else {
            syncErrors.append(QStringLiteral("%1: %2").arg(logicalId, stampErr));
        }
        generatedFiles.append(QDir::toNativeSeparators(o.finalPath));
    }
    const QStringList tempRoots = quota02CanonicalRoots({QDir::tempPath(), AiCadOfficeEngine::defaultTempDir()});
    const bool twinInsideTemp = inside(twinAbs, tempRoots);
    const bool twinInsideWrite = allowedWriteRoots.isEmpty() || inside(twinAbs, quota02CanonicalRoots(allowedWriteRoots));
    const bool writeBackSourceTwin = (!sandboxOnly || twinInsideTemp) && twinInsideWrite;
    const QString twinSaveTarget = writeBackSourceTwin
        ? twinAbs
        : QDir(outputDirCanon).filePath(QFileInfo(twinAbs).fileName());
    QString saveErr;
    if (!ir.saveToFile(twinSaveTarget, &saveErr)) {
        return fail(saveErr.isEmpty() ? QStringLiteral("Не удалось сохранить метаданные синхронизации в project_twin.json.")
                                      : saveErr,
                    QJsonObject{{QStringLiteral("generated_files"), generatedFiles}});
    }
    const AiProjectSyncReport wholeSync = AiProjectTwinSync::checkProjectSync(ir, projectRoot);
    const bool packageInSync = (stampedCount == outputs.size()) && syncErrors.isEmpty();

    QJsonObject result;
    if (!writeBackSourceTwin) {
        result.insert(QStringLiteral("twin_staged_path"), QDir::toNativeSeparators(twinSaveTarget));
        result.insert(QStringLiteral("source_twin_untouched"), true);
    }
    result.insert(QStringLiteral("generated_files"), generatedFiles);
    result.insert(QStringLiteral("sheets_count"), sheetsCount);
    result.insert(QStringLiteral("dwg_files_count"), [&]() {
        int n = 0;
        for (const PkgOut &o : outputs) if (o.kind == QLatin1String("dwg")) ++n;
        return n;
    }());
    result.insert(QStringLiteral("pdf_album_path"), QDir::toNativeSeparators(pdfFinalPath));
    result.insert(QStringLiteral("ifc_path"), QDir::toNativeSeparators(ifcFinalPath));
    if (!stepFinalPath.isEmpty()) {
        result.insert(QStringLiteral("step_path"), QDir::toNativeSeparators(stepFinalPath));
    }
    if (!visualReviews.isEmpty()) {
        result.insert(QStringLiteral("visual_reviews"), visualReviews);
    }
    result.insert(QStringLiteral("sync_status"), packageInSync ? QStringLiteral("IN_SYNC") : QStringLiteral("OUT_OF_SYNC"));
    result.insert(QStringLiteral("project_sync_status"), wholeSync.inSync ? QStringLiteral("IN_SYNC") : QStringLiteral("OUT_OF_SYNC"));
    result.insert(QStringLiteral("artifacts_stamped"), stampedCount);
    result.insert(QStringLiteral("sync_errors"), syncErrors);
    result.insert(QStringLiteral("validation_errors"), validationErrors);
    warnings.removeDuplicates();
    result.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(warnings));
    result.insert(QStringLiteral("collision_counts"), QJsonObject{
        {QStringLiteral("clearance_clashes"), clearanceClashes},
        {QStringLiteral("moved_annotations"), movedAnnotations},
        {QStringLiteral("unresolved_annotations"), unresolvedAnnotations}
    });
    result.insert(QStringLiteral("levels"), QJsonArray::fromStringList(levels));
    result.insert(QStringLiteral("disciplines"), QJsonArray::fromStringList(disciplines));
    result.insert(QStringLiteral("twin_path"), QDir::toNativeSeparators(twinAbs));
    result.insert(QStringLiteral("output_dir"), QDir::toNativeSeparators(outputDirCanon));
    result.insert(QStringLiteral("elapsed_ms"), elapsed.elapsed());
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), result}};
}

bool isOrch01RegistryProcedureName(const QString &nameLower)
{
    return nameLower == QLatin1String("heat_loss_radiators")
        || nameLower == QLatin1String("heat_loss")
        || nameLower == QLatin1String("radiator_sizing")
        || nameLower == QLatin1String("heat_loss_and_radiators")
        || nameLower == QLatin1String("electrical_groups_load_drop")
        || nameLower == QLatin1String("eom_groups")
        || nameLower == QLatin1String("electrical_panel_groups")
        || nameLower == QLatin1String("electrical_groups")
        || nameLower == QLatin1String("short_circuit_phase_zero")
        || nameLower == QLatin1String("short_circuit")
        || nameLower == QLatin1String("short_circuit_loop")
        || nameLower == QLatin1String("phase_zero_loop")
        || nameLower == QLatin1String("ik1")
        || nameLower == QLatin1String("hydraulic_pipe_sizing")
        || nameLower == QLatin1String("pipe_sizing")
        || nameLower == QLatin1String("hvac_pipe_sizing")
        || nameLower == QLatin1String("ov_vk_pipe_sizing")
        || nameLower == QLatin1String("duct_aerodynamics_sizing")
        || nameLower == QLatin1String("duct_sizing")
        || nameLower == QLatin1String("hvac_duct_sizing")
        || nameLower == QLatin1String("aerodynamic_duct_sizing")
        || nameLower == QLatin1String("duct_aerodynamics")
        || nameLower == QLatin1String("preliminary_structural_sizing")
        || nameLower == QLatin1String("structural_sizing")
        || nameLower == QLatin1String("beam_sizing")
        || nameLower == QLatin1String("rafter_sizing")
        || nameLower == QLatin1String("foundation_sizing")
        || AiSystemSolvers::handlesProcedure(AiSystemSolvers::resolveProcedureAlias(nameLower));
}

QJsonObject execRunEngineeringCalcTool(const QJsonObject &arguments)
{
    const QString action = arguments.value(QStringLiteral("action")).toString().trimmed().toLower();
    const QString mode = arguments.value(QStringLiteral("mode")).toString().trimmed().toLower();
    if (action == QLatin1String("list_procedures") || mode == QLatin1String("list_procedures")) {
        QJsonArray procs;
        for (const AiCalcProcedureMeta &meta : AiCalcRegistry::listProcedures()) {
            procs.append(meta.toJson());
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                {QStringLiteral("procedures"), procs},
                {QStringLiteral("available_profiles"), QJsonArray::fromStringList(AiCalcRegistry::availableProfiles())}
            }}
        };
    }

    QString procedure = arguments.value(QStringLiteral("procedure")).toString().trimmed();
    if (procedure.isEmpty()) {
        procedure = arguments.value(QStringLiteral("formula")).toString().trimmed();
    }
    if (procedure.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Missing required 'procedure' parameter for run_engineering_calc.")}
        };
    }

    const QString profileId = arguments.value(QStringLiteral("calc_profile")).toString().trimmed();
    QJsonObject inputs = arguments.value(QStringLiteral("inputs")).toObject();
    if (inputs.isEmpty() && arguments.value(QStringLiteral("params")).isObject()) {
        inputs = arguments.value(QStringLiteral("params")).toObject();
    }
    for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it) {
        const QString &k = it.key();
        if (k == QLatin1String("action")
            || k == QLatin1String("mode")
            || k == QLatin1String("procedure")
            || k == QLatin1String("formula")
            || k == QLatin1String("calc_profile")
            || k == QLatin1String("inputs")
            || k == QLatin1String("params")
            || k == QLatin1String("input_sources")
            || k.startsWith(QLatin1Char('_'))) { // stamped by executeTool() itself
            continue;
        }
        if (!inputs.contains(k)) {
            inputs.insert(k, it.value());
        }
    }

    QMap<QString, QString> inputSources;
    const QJsonObject srcObj = arguments.value(QStringLiteral("input_sources")).toObject();
    for (auto it = srcObj.constBegin(); it != srcObj.constEnd(); ++it) {
        inputSources.insert(it.key(), it.value().toString());
    }

    const AiCalcResult res = AiCalcRegistry::execute(procedure, inputs, profileId, inputSources);
    const QJsonObject resJson = res.toJson();
    if (!res.ok) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), res.errorMessage},
            {QStringLiteral("result"), resJson}
        };
    }
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), resJson}
    };
}

QJsonObject execExtractTwinFromDwgTool(const QJsonObject &arguments)
{
    QStringList paths;
    const QString singlePath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    if (!singlePath.isEmpty()) {
        paths.append(singlePath);
    }
    const QJsonArray arr = arguments.value(QStringLiteral("file_paths")).toArray();
    for (const QJsonValue &v : arr) {
        const QString p = v.toString().trimmed();
        if (!p.isEmpty() && !paths.contains(p)) {
            paths.append(p);
        }
    }
    if (paths.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Укажите file_path или непустой массив file_paths для extract_twin_from_dwg.")}
        };
    }

    AiTwinDwgExtractionOptions opts;
    opts.projectId = arguments.value(QStringLiteral("project_id")).toString().trimmed();
    opts.projectName = arguments.value(QStringLiteral("project_name")).toString().trimmed();
    opts.projectCode = arguments.value(QStringLiteral("project_code")).toString().trimmed();
    opts.stage = arguments.value(QStringLiteral("stage")).toString().trimmed();
    opts.levelId = arguments.value(QStringLiteral("level_id")).toString().trimmed();
    opts.projectRoot = arguments.value(QStringLiteral("project_root")).toString().trimmed();
    opts.discipline = arguments.value(QStringLiteral("discipline")).toString().trimmed();
    opts.domain = arguments.value(QStringLiteral("domain")).toString().trimmed();
    if (arguments.contains(QStringLiteral("datum_dedupe_mm")) && !arguments.value(QStringLiteral("datum_dedupe_mm")).isNull()) {
        opts.datumDedupeMm = qMax(0.1, arguments.value(QStringLiteral("datum_dedupe_mm")).toDouble(25.0));
    }
    opts.outputPath = arguments.value(QStringLiteral("output_path")).toString().trimmed();
    if (!opts.outputPath.isEmpty() && QFileInfo(opts.outputPath).isRelative() && !opts.projectRoot.isEmpty()) {
        opts.outputPath = QDir(opts.projectRoot).filePath(opts.outputPath);
    }
    opts.writeOutput = !opts.outputPath.isEmpty();
    opts.replaceExisting = arguments.value(QStringLiteral("replace_existing")).toBool(false);
    opts.units = arguments.value(QStringLiteral("units")).toString().trimmed();

    const AiTwinDwgExtractionResult res = AiTwinDwgExtractor::extractFromFiles(paths, opts);
    if (!res.ok) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), res.error}
        };
    }
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), res.toJson()}
    };
}

QJsonObject execPropagateProjectChangesTool(const QJsonObject &arguments)
{
    QString twinPath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    QString folderPath = arguments.value(QStringLiteral("folder_path")).toString().trimmed();
    if (twinPath.isEmpty() && !folderPath.isEmpty()) {
        twinPath = AiProjectTwinSync::findProjectTwinInFolder(folderPath, false);
    }
    if (twinPath.isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Не указан file_path (или folder_path с project_twin.json) для propagate_project_changes.")}
        };
    }

    AiCascadeExecutionOptions opts;
    opts.projectRootDir = arguments.value(QStringLiteral("project_root")).toString().trimmed();
    opts.overridesPath = arguments.value(QStringLiteral("overrides_path")).toString().trimmed();
    for (const QJsonValue &lv : arguments.value(QStringLiteral("logical_ids")).toArray()) {
        const QString lid = lv.toString().trimmed();
        if (!lid.isEmpty()) opts.filterLogicalIds.append(lid);
    }
    const bool wantApply = arguments.value(QStringLiteral("apply")).toBool(false);
    const bool wantStage = arguments.value(QStringLiteral("stage_only")).toBool(false);
    const bool wantDryRun = arguments.contains(QStringLiteral("dry_run"))
        ? arguments.value(QStringLiteral("dry_run")).toBool(false)
        : (!wantApply && !wantStage);
    opts.dryRun = wantDryRun;
    opts.stageOnly = !wantDryRun && wantStage;
    opts.applyChanges = !wantDryRun && !wantStage && wantApply;
    opts.renderPreviews = arguments.value(QStringLiteral("also_render_preview")).toBool(false);

    const AiRunContext *scoped = AiScopedRunContext::current();
    const QString fallbackChannel = opts.stageOnly
        ? QStringLiteral("plan_review")
        : (opts.applyChanges ? QStringLiteral("plan_apply") : QStringLiteral("local_pilot"));
    const AiRunContext fallbackCtx = AiRunContext::create(
        fallbackChannel,
        AiToolExecutionContext::makeLocalPilot(QStringLiteral("local_pilot"), true));
    const AiRunContext &runCtx = scoped ? *scoped : fallbackCtx;

    const AiCascadeExecutionReport rep = AiProjectTwinSync::propagateProjectChanges(twinPath, runCtx, opts);
    if (!rep.ok) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), rep.error.isEmpty() ? QStringLiteral("Ошибка каскадного обновления.") : rep.error},
            {QStringLiteral("result"), rep.toJson()}
        };
    }
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), rep.toJson()}
    };
}

} // namespace

QSet<QString> AiAgentService::toolsExcludedForStandardsProfile(const QString &standardsProfileId)
{
    const QString norm = AiDomainGuide::normalizeStandardsProfileId(standardsProfileId);
    if (norm == QLatin1String("RU_GOST")) {
        return {};
    }
    return {
        QStringLiteral("generate_iul_docx"),
        QStringLiteral("assemble_expertise_booklet"),
        QStringLiteral("parse_expertise_remarks"),
        QStringLiteral("build_expertise_response_docx")
    };
}

bool AiAgentService::isToolVisibleForProfile(const QString &toolName, const QString &standardsProfileId)
{
    if (toolName == QLatin1String("enable_tool_group") || toolName == QLatin1String("request_tool_group")) {
        return true;
    }
    IAiHostBridge *host = AiHostRegistry::host();
    const QString rawProfile = standardsProfileId.trimmed().isEmpty()
        ? (host ? host->activeStandardsProfileId() : QStringLiteral("RU_GOST"))
        : standardsProfileId;
    const QString norm = AiDomainGuide::normalizeStandardsProfileId(rawProfile);
    if (toolsExcludedForStandardsProfile(norm).contains(toolName)) {
        return false;
    }
    if (host && host->hiddenToolNamesForProfile(norm).contains(toolName)) {
        return false;
    }
    return true;
}

QJsonArray AiAgentService::openAiToolDefinitions(bool compact, AiToolScope scope) const
{
    IAiHostBridge *host = AiHostRegistry::host();
    const QString rawProfile = host ? host->activeStandardsProfileId() : QStringLiteral("RU_GOST");
    return openAiToolDefinitionsForProfile(compact, rawProfile, scope);
}

namespace {

bool isStandaloneHiddenHostDbKey(const QString &key)
{
    static const QSet<QString> kHidden = {
        QStringLiteral("plot_id"),
        QStringLiteral("plot_id_old"),
        QStringLiteral("plot_id_new"),
        QStringLiteral("plot_ids"),
        QStringLiteral("save_as_new_version"),
        QStringLiteral("target_project_id"),
        QStringLiteral("type_id"),
        QStringLiteral("tree_leaf_name"),
        QStringLiteral("version_comment"),
        QStringLiteral("template_plot_id"),
        QStringLiteral("library_plot_id"),
        QStringLiteral("organization_logo_plot_id"),
        QStringLiteral("upload_plot_id")
    };
    return kHidden.contains(key);
}

QJsonObject stripNestedPlotId(const QJsonObject &schema)
{
    QJsonObject out = schema;
    if (out.contains(QStringLiteral("properties")) && out.value(QStringLiteral("properties")).isObject()) {
        QJsonObject props = out.value(QStringLiteral("properties")).toObject();
        if (props.contains(QStringLiteral("plot_id"))) {
            props.remove(QStringLiteral("plot_id"));
        }
        for (auto it = props.begin(); it != props.end(); ++it) {
            if (it.value().isObject()) {
                it.value() = stripNestedPlotId(it.value().toObject());
            }
        }
        out.insert(QStringLiteral("properties"), props);
    }
    if (out.contains(QStringLiteral("items")) && out.value(QStringLiteral("items")).isObject()) {
        out.insert(QStringLiteral("items"), stripNestedPlotId(out.value(QStringLiteral("items")).toObject()));
    }
    if (out.contains(QStringLiteral("anyOf")) && out.value(QStringLiteral("anyOf")).isArray()) {
        QJsonArray arr = out.value(QStringLiteral("anyOf")).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (arr.at(i).isObject()) {
                arr[i] = stripNestedPlotId(arr.at(i).toObject());
            }
        }
        out.insert(QStringLiteral("anyOf"), arr);
    }
    if (out.contains(QStringLiteral("required")) && out.value(QStringLiteral("required")).isArray()) {
        QJsonArray req;
        for (const QJsonValue &rv : out.value(QStringLiteral("required")).toArray()) {
            if (rv.toString() != QLatin1String("plot_id")) req.append(rv);
        }
        if (req.isEmpty()) out.remove(QStringLiteral("required"));
        else out.insert(QStringLiteral("required"), req);
    }
    return out;
}

QJsonObject filterHostDbSchemaFields(const QJsonObject &schema, bool hasCustomHost)
{
    if (hasCustomHost) return schema;
    QJsonObject out = schema;
    QSet<QString> removedKeys;
    if (out.contains(QStringLiteral("properties")) && out.value(QStringLiteral("properties")).isObject()) {
        QJsonObject props = out.value(QStringLiteral("properties")).toObject();
        for (auto it = props.begin(); it != props.end(); ) {
            const QString k = it.key();
            const QJsonObject po = it.value().toObject();
            const bool isIntProjectId = (k == QLatin1String("project_id") &&
                                         po.value(QStringLiteral("type")).toString() == QLatin1String("integer"));
            if (isStandaloneHiddenHostDbKey(k) || isIntProjectId) {
                removedKeys.insert(k);
                it = props.erase(it);
            } else {
                it.value() = stripNestedPlotId(po);
                ++it;
            }
        }
        out.insert(QStringLiteral("properties"), props);
    }
    if (!removedKeys.isEmpty() && out.contains(QStringLiteral("required")) && out.value(QStringLiteral("required")).isArray()) {
        QJsonArray req;
        for (const QJsonValue &rv : out.value(QStringLiteral("required")).toArray()) {
            if (!removedKeys.contains(rv.toString())) req.append(rv);
        }
        if (req.isEmpty()) out.remove(QStringLiteral("required"));
        else out.insert(QStringLiteral("required"), req);
    }
    return out;
}

} // namespace

QJsonArray AiAgentService::openAiToolDefinitionsForProfile(bool compact,
                                                           const QString &standardsProfileId,
                                                           AiToolScope scope) const
{
    Q_UNUSED(scope);
    const quint64 globalGen = AiHostRegistry::toolProvidersGeneration();
    const bool useGlobalCache = mExtraProviders.isEmpty();
    const bool hasCustomHost = AiHostRegistry::hasCustomHost();

    IAiHostBridge *host = AiHostRegistry::host();
    const QString rawProfile = standardsProfileId.trimmed().isEmpty()
        ? (host ? host->activeStandardsProfileId() : QStringLiteral("RU_GOST"))
        : standardsProfileId;
    const QString normProfile = AiDomainGuide::normalizeStandardsProfileId(rawProfile);

    QSet<QString> hiddenTools = toolsExcludedForStandardsProfile(normProfile);
    if (host) {
        hiddenTools.unite(host->hiddenToolNamesForProfile(normProfile));
    }
    QStringList sortedHidden = hiddenTools.values();
    std::sort(sortedHidden.begin(), sortedHidden.end());
    const QString cacheKey = (hasCustomHost ? QStringLiteral("H1|") : QStringLiteral("H0|"))
        + (compact ? QStringLiteral("1|") : QStringLiteral("0|"))
        + normProfile + QLatin1Char('|') + sortedHidden.join(QLatin1Char(','));

    static QMutex sAllDefsMutex;
    static quint64 sAllDefsGen = 0;
    static QHash<QString, QJsonArray> sAllDefsCache;
    if (useGlobalCache) {
        QMutexLocker lk(&sAllDefsMutex);
        if (sAllDefsGen == globalGen) {
            auto it = sAllDefsCache.constFind(cacheKey);
            if (it != sAllDefsCache.constEnd()) {
                return it.value();
            }
        }
    }

    QJsonArray out;
    const QJsonArray defs = toolDefinitions();
    for (const QJsonValue &val : defs) {
        const QJsonObject def = val.toObject();
        const QString name = def.value("name").toString();
        if (name == QLatin1String("enable_tool_group") || name == QLatin1String("request_tool_group")) continue;
        if (!def.value(QStringLiteral("hiddenAliasOf")).toString().trimmed().isEmpty()) continue;
        if (hiddenTools.contains(name)) continue;

        QJsonObject fn;
        fn.insert("name", name);
        const QString desc = def.value("description").toString();
        fn.insert("description", compact ? shortenCompactDesc(desc, 62) : desc);
        const QJsonObject schema = filterHostDbSchemaFields(def.value("inputSchema").toObject(), hasCustomHost);
        fn.insert("parameters", compact ? compactToolSchema(schema, 0) : schema);

        QJsonObject wrapper;
        wrapper.insert("type", "function");
        wrapper.insert("function", fn);
        out.append(wrapper);
    }

    if (useGlobalCache) {
        QMutexLocker lk(&sAllDefsMutex);
        if (sAllDefsGen != globalGen) {
            sAllDefsCache.clear();
            sAllDefsGen = globalGen;
        }
        if (sAllDefsCache.size() > 64) sAllDefsCache.clear();
        sAllDefsCache.insert(cacheKey, out);
    }
    return out;
}

QStringList AiAgentService::allToolGroupIds()
{
    QStringList ids = {
        QStringLiteral("word"), QStringLiteral("excel"),
        QStringLiteral("dwg_analysis"), QStringLiteral("dwg_edit"), QStringLiteral("cad_utilities"), QStringLiteral("bim"),
        QStringLiteral("expertise_pdf")
    };
    const QList<IAiToolProvider *> providers = AiHostRegistry::globalToolProviders();
    for (IAiToolProvider *p : providers) {
        if (!p) continue;
        for (const QString &gid : p->extraToolGroupOrder()) {
            if (!gid.isEmpty() && !ids.contains(gid)) {
                ids.append(gid);
            }
        }
        const QHash<QString, QSet<QString>> pg = p->toolGroups();
        for (auto it = pg.constBegin(); it != pg.constEnd(); ++it) {
            if (!it.key().isEmpty() && !ids.contains(it.key())) {
                ids.append(it.key());
            }
        }
    }
    for (const QString &tail : {QStringLiteral("scheduler"), QStringLiteral("local_folders"), QStringLiteral("dwg_editing")}) {
        if (!ids.contains(tail)) ids.append(tail);
    }
    return ids;
}

QString AiAgentService::toolGroupDescription(const QString &groupId)
{
    const QList<IAiToolProvider *> providers = AiHostRegistry::globalToolProviders();
    for (IAiToolProvider *p : providers) {
        if (!p) continue;
        const QHash<QString, QString> descs = p->toolGroupDescriptions();
        auto it = descs.constFind(groupId);
        if (it != descs.constEnd() && !it.value().isEmpty()) {
            return it.value();
        }
    }
    if (groupId == QLatin1String("word")) return QStringLiteral("Word: правка, ревью/примечания/Track Changes, сборка ГОСТ DOCX, склейка, PDF");
    if (groupId == QLatin1String("excel")) return QStringLiteral("Excel: аудит формул, правка ячеек/строк, генерация/сводка ВОР и спецификаций");
    if (groupId == QLatin1String("dwg_analysis")) return QStringLiteral("DWG-анализ: нормоконтроль, коллизии, MEP-расчёт, ВОР/спецификация, diff, рендер");
    if (groupId == QLatin1String("dwg_edit")) return QStringLiteral("DWG-правка/черчение: построение и правка геометрии, атрибуты, текст, слои, альбом PDF, IFC/PDF→DWG");
    if (groupId == QLatin1String("cad_utilities")) return QStringLiteral("CAD-утилиты: таблицы стилей печати .ctb/.stb, ETRANSMIT-пакет, таблицы/PURGE, extract_dwg_data, WBLOCK, .lin/.pat-штриховки, скрипты AutoCAD .scr");
    if (groupId == QLatin1String("dwg_editing")) return QStringLiteral("DWG-правка/черчение (алиас dwg_edit): слои/.las, геометрия, атрибуты, текст, файлы рабочей папки, скрипты AutoCAD");
    if (groupId == QLatin1String("bim")) return QStringLiteral("ТИМ / BIM / OpenBIM IFC: входной контроль МГЭ/СП 333, ВОР и экспликация помещений, GlobalId diff");
    if (groupId == QLatin1String("expertise_pdf")) return QStringLiteral("Экспертиза/PDF: инспекция/склейка PDF, ИУЛ (MD5/CRC32), сборка тома 783/пр, замечания, сквозной аудит, аудит ГОСТ/СП");
    if (groupId == QLatin1String("scheduler")) return QStringLiteral("Расписание (cron): создание, просмотр, изменение и удаление автоматических задач по времени");
    if (groupId == QLatin1String("local_folders")) return QStringLiteral("Прикреплённые папки: безопасный read-only просмотр файлов и подпапок внутри папок, переданных инженером в чат");
    return groupId;
}

QSet<QString> AiAgentService::detectToolGroupsForContext(const QString &userMessage,
                                                         const QStringList &attachedExtensions)
{
    QSet<QString> groups;
    for (const QString &rawExt : attachedExtensions) {
        const QString e = rawExt.trimmed().toLower().remove(QChar('.'));
        if (e == QLatin1String("docx") || e == QLatin1String("doc") || e == QLatin1String("rtf")) {
            groups.insert(QStringLiteral("word"));
        } else if (e == QLatin1String("xlsx") || e == QLatin1String("xls") || e == QLatin1String("csv")) {
            groups.insert(QStringLiteral("excel"));
        } else if (e == QLatin1String("dwg") || e == QLatin1String("dxf")) {
            groups.insert(QStringLiteral("dwg_analysis"));
            groups.insert(QStringLiteral("dwg_edit"));
        } else if (e == QLatin1String("ctb") || e == QLatin1String("stb") || e == QLatin1String("lin") ||
                   e == QLatin1String("pat") || e == QLatin1String("las") || e == QLatin1String("scr")) {
            groups.insert(QStringLiteral("cad_utilities"));
            if (e == QLatin1String("las")) groups.insert(QStringLiteral("bim")); // layer states or a laser scan
        } else if (e == QLatin1String("ply") || e == QLatin1String("xyz") || e == QLatin1String("pts")) {
            groups.insert(QStringLiteral("bim"));
        } else if (e == QLatin1String("ifc") || e == QLatin1String("rvt") || e == QLatin1String("nwd") || e == QLatin1String("nwc") ||
                   e == QLatin1String("step") || e == QLatin1String("stp") || e == QLatin1String("iges") || e == QLatin1String("igs") ||
                   e == QLatin1String("stl") || e == QLatin1String("obj")) {
            groups.insert(QStringLiteral("bim"));
        } else if (e == QLatin1String("geojson")) {
            groups.insert(QStringLiteral("dwg_edit"));
            groups.insert(QStringLiteral("dwg_analysis"));
        } else if (e == QLatin1String("pdf")) {
            groups.insert(QStringLiteral("expertise_pdf"));
        }
    }

    const QString t = userMessage.toLower();
    auto hasAny = [&](std::initializer_list<const char *> kws) -> bool {
        for (const char *kw : kws) {
            if (t.contains(QString::fromUtf8(kw))) return true;
        }
        return false;
    };

    if (hasAny({"word", "docx", "пояснительн", " пз", "реценз", "примечан", "исправлен", "track changes", "раздел", "титул", "шаблон"})) {
        groups.insert(QStringLiteral("word"));
    }
    if (hasAny({"excel", "xlsx", "таблиц", "смет", "формул", "вор", "ведомост", "спецификац", "ячейк", "итого", "сводн"})) {
        groups.insert(QStringLiteral("excel"));
    }
    if (hasAny({"dwg", "dxf", "чертеж", "чертёж", "autocad", "xref", "подложк", "коллиз", "штамп", "блок", "уго", "кабел", "воздуховод", "труб", "вентилятор", "светильник", "помещен", "пуэ", "аксонометр", "однолинейн", "армирован", "врс", "профил", "экспликац"})) {
        groups.insert(QStringLiteral("dwg_analysis"));
    }
    if (hasAny({"ctb", "stb", "стил печат", "стиль печати", "перья", "перо ", "plot style", "etransmit", "этрансмит",
                "wblock", "extract_dwg_data", "извлечь данн", "извлечение данн", "data extraction", "штрихов", "pattern",
                ".lin", ".pat", ".las", ".scr", " scr ", "scr-", "autocad script", "скрипт autocad", "autocad", "автокад", "accoreconsole", "core console", "run_autocad_script", ".lsp", "lisp", "таблиц стил", "linetype", "тип линий",
                "purge", "аудит-очист", "таблицы dwg"})) {
        groups.insert(QStringLiteral("cad_utilities"));
    }
    if (hasAny({"bim", "тим", "цим", "ifc", "revit", "renga", "globalid", "входной контроль", "справка тим", "реестр тим", "project_twin", "twin", "двойник", "синхрониз", "step", "stp", "iges", "igs", "stl", "obj", "freecad", "opencascade", "cadquery", "build123d", "твердотельн", "brep",
                "жилой дом", "жилого дома", "жилом доме", "двухэтаж", "одноэтаж", "многоэтаж", "этаж", "коттедж", "здани", "фасад", "разрез", "планировк", "архитектур", "3d", "3д",
                "house", "building", "floor plan", "storey", "elevation", "facade", "digital twin",
                "облако точек", "облака точек", "облаку точек", "облаком точек", "лазерн", "сканирован", "point cloud", "laser scan",
                ".las", ".ply", ".xyz", ".pts", "коллиз", "clash",
                "фланец", "flange", "сборк", "assembly", "сопряжен", "mates", "материал", "material"})) {
        groups.insert(QStringLiteral("bim"));
    }
    if (hasAny({"начерт", "нарису", "постро", "спроектир", "сделай черт", "выпусти черт", "поправь черт", "измени черт", "исправь черт", "атрибут", "слои", "слой", "альбом", "конверт", "ifc", "geojson", "размер", "оси спдс", "аксонометр", "однолинейн", "шкаф", "щит", "профил", "пирог", "гребёнк", "гребенк", "армирован", "врс", "общие данные", "лестниц", "сварн", "план этажа", "облак", "очист", "overkill"})) {
        groups.insert(QStringLiteral("dwg_edit"));
    }
    if (hasAny({"pdf", "иул", "md5", "crc32", "783", "экспертиз", "мгэ", "ггэ", "замечан", "буклет", "том ", "гост", "снип", "нормоконтрол", "сверь", "сравни", "расхожден", "актуальн", "redline", "ревиз", "вектор", "compare", "revision", "reconcil"})) {
        groups.insert(QStringLiteral("expertise_pdf"));
    }
    if (hasAny({"расписан", "cron", "крон", "каждый день", "ежедневн", "еженедельн", "ежечасн",
                "по будням", "по понедельн", "по вторник", "по сред", "по четверг", "по пятниц",
                "напомин", "автозапуск", "запускался", "запускай", "периодич", "регулярн",
                "по времени", "таймер", "будильник", "schedule", "every day", "daily", "weekly"})) {
        groups.insert(QStringLiteral("scheduler"));
    }
    if (hasAny({"папк", "каталог", "директори", "folder"})) {
        groups.insert(QStringLiteral("local_folders"));
    }

    const QList<IAiToolProvider *> providers = AiHostRegistry::globalToolProviders();
    for (IAiToolProvider *p : providers) {
        if (!p) continue;
        const QSet<QString> extra = p->detectToolGroups(t, attachedExtensions);
        for (const QString &g : extra) {
            groups.insert(g);
        }
    }
    return groups;
}

QSet<QString> AiAgentService::progressiveCoreToolNames(const QList<IAiToolProvider *> &extraProviders)
{
    QList<IAiToolProvider *> all = AiHostRegistry::globalToolProviders();
    for (IAiToolProvider *p : extraProviders) {
        if (p && !all.contains(p)) all.append(p);
    }
    return mergedProgressiveCoreTools(all);
}

QHash<QString, QSet<QString>> AiAgentService::toolGroupsMap(const QList<IAiToolProvider *> &extraProviders)
{
    QList<IAiToolProvider *> all = AiHostRegistry::globalToolProviders();
    for (IAiToolProvider *p : extraProviders) {
        if (p && !all.contains(p)) all.append(p);
    }
    return mergedToolGroupsMap(all);
}

QSet<QString> AiAgentService::groupsContainingTool(const QString &toolName)
{
    return groupsContainingTool(toolName, {});
}

QSet<QString> AiAgentService::groupsContainingTool(const QString &toolName,
                                                   const QList<IAiToolProvider *> &extraProviders)
{
    QSet<QString> out;
    const QHash<QString, QSet<QString>> gmap = toolGroupsMap(extraProviders);
    for (auto it = gmap.constBegin(); it != gmap.constEnd(); ++it) {
        if (it.value().contains(toolName)) out.insert(it.key());
    }
    if (toolName == QLatin1String("inspect_word_structure")) out.insert(QStringLiteral("word"));
    else if (toolName == QLatin1String("inspect_excel_structure")) out.insert(QStringLiteral("excel"));
    else if (toolName == QLatin1String("inspect_dwg")) out.insert(QStringLiteral("dwg_analysis"));
    return out;
}

QJsonArray AiAgentService::openAiToolDefinitionsForGroups(bool compact, const QSet<QString> &activeGroups) const
{
    const quint64 globalGen = AiHostRegistry::toolProvidersGeneration();
    const bool useGlobalCache = mExtraProviders.isEmpty();
    const bool hasCustomHost = AiHostRegistry::hasCustomHost();

    IAiHostBridge *host = AiHostRegistry::host();
    const QString normProfile = AiDomainGuide::normalizeStandardsProfileId(
        host ? host->activeStandardsProfileId() : QStringLiteral("RU_GOST"));
    QSet<QString> hiddenTools = toolsExcludedForStandardsProfile(normProfile);
    if (host) {
        hiddenTools.unite(host->hiddenToolNamesForProfile(normProfile));
    }
    QStringList sortedHidden = hiddenTools.values();
    std::sort(sortedHidden.begin(), sortedHidden.end());

    QStringList sortedGroups = activeGroups.values();
    std::sort(sortedGroups.begin(), sortedGroups.end());
    const QString cacheKey = (hasCustomHost ? QStringLiteral("H1|") : QStringLiteral("H0|"))
        + (compact ? QStringLiteral("1|") : QStringLiteral("0|"))
        + normProfile + QLatin1Char('|') + sortedHidden.join(QLatin1Char(','))
        + QLatin1Char('|') + sortedGroups.join(QLatin1Char(','));

    static QMutex sGroupDefsMutex;
    static quint64 sGroupDefsGen = 0;
    static QHash<QString, QJsonArray> sGroupDefsCache;
    if (useGlobalCache) {
        QMutexLocker lk(&sGroupDefsMutex);
        if (sGroupDefsGen == globalGen) {
            auto it = sGroupDefsCache.constFind(cacheKey);
            if (it != sGroupDefsCache.constEnd()) {
                return it.value();
            }
        }
    }

    const QList<IAiToolProvider *> providers = activeToolProviders();
    QSet<QString> allowed = mergedProgressiveCoreTools(providers);
    const QHash<QString, QSet<QString>> gmap = mergedToolGroupsMap(providers);
    for (const QString &gid : activeGroups) {
        const auto it = gmap.constFind(gid);
        if (it != gmap.constEnd()) {
            for (const QString &t : it.value()) allowed.insert(t);
        }
    }

    QJsonArray out;
    const QJsonArray defs = toolDefinitions();
    for (const QJsonValue &val : defs) {
        const QJsonObject def = val.toObject();
        const QString name = def.value("name").toString();
        if (!allowed.contains(name)) continue;
        if (!def.value(QStringLiteral("hiddenAliasOf")).toString().trimmed().isEmpty()) continue;
        const bool isGroupLoader = (name == QLatin1String("enable_tool_group")
                                    || name == QLatin1String("request_tool_group"));
        if (!isGroupLoader && hiddenTools.contains(name)) continue;

        QJsonObject fn;
        fn.insert("name", name);
        const QString desc = def.value("description").toString();
        const bool keepFull = isGroupLoader;
        fn.insert("description", (compact && !keepFull) ? shortenCompactDesc(desc, 96) : desc);
        const QJsonObject schema = filterHostDbSchemaFields(def.value("inputSchema").toObject(), hasCustomHost);
        fn.insert("parameters", (compact && !keepFull) ? compactToolSchema(schema, 0) : schema);

        out.append(QJsonObject{{"type", "function"}, {"function", fn}});
    }

    if (useGlobalCache) {
        QMutexLocker lk(&sGroupDefsMutex);
        if (sGroupDefsGen != globalGen) {
            sGroupDefsCache.clear();
            sGroupDefsGen = globalGen;
        }
        if (sGroupDefsCache.size() > 128) sGroupDefsCache.clear();
        sGroupDefsCache.insert(cacheKey, out);
    }
    return out;
}

QJsonValue sanitizeDirtyJsonKeys(const QJsonValue &v)
{
    if (v.isArray()) {
        QJsonArray arr = v.toArray();
        QJsonArray out;
        for (int i = 0; i < arr.size(); ++i) {
            out.append(sanitizeDirtyJsonKeys(arr.at(i)));
        }
        return out;
    }
    if (!v.isObject()) {
        return v;
    }
    const QJsonObject obj = v.toObject();
    QJsonObject out;
    auto cleanKeyName = [](const QString &k) -> QString {
        QString c = k.trimmed();
        while (c.endsWith(QLatin1Char(':'))) {
            c.chop(1);
        }
        return c.trimmed();
    };
    // Pass 1: preserve already-clean keys verbatim
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString ck = cleanKeyName(it.key());
        if (it.key() == ck) {
            out.insert(it.key(), sanitizeDirtyJsonKeys(it.value()));
        }
    }
    // Pass 2: insert sanitized dirty keys only when clean key isn't already present
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString ck = cleanKeyName(it.key());
        if (it.key() != ck && !ck.isEmpty() && !out.contains(ck)) {
            out.insert(ck, sanitizeDirtyJsonKeys(it.value()));
        }
    }
    return out;
}

double AiAgentService::parseUniversalScaleDenominator(const QJsonValue &val,
                                                     double fallback,
                                                     bool *okOut)
{
    auto fail = [&]() {
        if (okOut) *okOut = false;
        return fallback;
    };
    auto finishOk = [&](double denom) {
        if (std::isnan(denom) || std::isinf(denom) || denom <= 1e-9) return fail();
        if (okOut) *okOut = true;
        return denom;
    };

    if (val.isUndefined() || val.isNull()) return fail();
    if (val.isDouble()) {
        const double v = val.toDouble();
        if (std::isnan(v) || std::isinf(v) || v <= 1e-9) return fail();
        return finishOk(v < 0.2 ? (1.0 / v) : v);
    }
    if (!val.isString()) return fail();

    QString s = val.toString().trimmed();
    if (s.isEmpty()) return fail();
    // Strip optional leading Russian/Latin scale prefix ("М ", "M ")
    if (s.startsWith(QStringLiteral("М")) || s.startsWith(QStringLiteral("м")) ||
        s.startsWith(QLatin1Char('M')) || s.startsWith(QLatin1Char('m'))) {
        s = s.mid(1).trimmed();
    }
    s.replace(QLatin1Char(','), QLatin1Char('.'));

    int sep = s.indexOf(QLatin1Char(':'));
    if (sep <= 0) sep = s.indexOf(QLatin1Char('/'));
    if (sep > 0) {
        bool numOk = false, denOk = false;
        const double num = s.left(sep).trimmed().toDouble(&numOk);
        const double den = s.mid(sep + 1).trimmed().toDouble(&denOk);
        if (!numOk || !denOk || num <= 1e-9 || den <= 1e-9) return fail();
        return finishOk(den / num);
    }

    bool ok = false;
    const double v = s.toDouble(&ok);
    if (!ok || v <= 1e-9) return fail();
    return finishOk(v < 0.2 ? (1.0 / v) : v);
}

QString AiAgentService::formatUniversalScaleLabel(double denom)
{
    if (std::isnan(denom) || std::isinf(denom) || denom <= 1e-9) {
        return QString();
    }
    auto fmtClean = [](double x) -> QString {
        const double r = std::round(x);
        if (std::abs(x - r) < 1e-6) {
            return QString::number(static_cast<qint64>(r));
        }
        QString s = QString::number(x, 'f', 3);
        while (s.endsWith(QLatin1Char('0'))) s.chop(1);
        if (s.endsWith(QLatin1Char('.'))) s.chop(1);
        return s;
    };
    if (denom >= 1.0) {
        return QStringLiteral("1:%1").arg(fmtClean(denom));
    }
    return QStringLiteral("%1:1").arg(fmtClean(1.0 / denom));
}

QJsonObject AiAgentService::normalizeToolArguments(const QString &toolName,
                                                   const QJsonObject &rawArgs,
                                                   QStringList *notesOut,
                                                   const QJsonObject &explicitSchemaProps)
{
    static QMutex sPropsMutex;
    static quint64 sPropsGen = 0;
    static QHash<QString, QJsonObject> sSchemaPropsByTool;
    const quint64 curGen = AiHostRegistry::toolProvidersGeneration();

    QJsonObject schemaProps = explicitSchemaProps;
    if (schemaProps.isEmpty()) {
        QMutexLocker lk(&sPropsMutex);
        if (sPropsGen != curGen || sSchemaPropsByTool.isEmpty()) {
            sSchemaPropsByTool.clear();
            AiAgentService tmp;
            for (const QJsonValue &v : tmp.toolDefinitions()) {
                const QJsonObject d = v.toObject();
                sSchemaPropsByTool.insert(
                    d.value("name").toString(),
                    d.value("inputSchema").toObject().value("properties").toObject());
            }
            sPropsGen = curGen;
        }
        schemaProps = sSchemaPropsByTool.value(toolName);
    }

    QJsonObject args = sanitizeDirtyJsonKeys(rawArgs).toObject();

    // 1. Safe parameter name aliasing
    if (!schemaProps.isEmpty()) {
        // 1a. Special multi-output routing for extract_dwg_data & publish_dwg_album
        static const QStringList kGenericOutputAliases = {
            QStringLiteral("output_path"), QStringLiteral("out_path"), QStringLiteral("output_file"),
            QStringLiteral("dest_path"), QStringLiteral("destination"), QStringLiteral("save_path"),
            QStringLiteral("target_path"), QStringLiteral("out_file")
        };
        if (toolName == QLatin1String("extract_dwg_data")) {
            for (const QString &ak : kGenericOutputAliases) {
                if (!args.contains(ak) || schemaProps.contains(ak)) continue;
                const QString val = args.value(ak).toString().trimmed();
                if (val.endsWith(QLatin1String(".json"), Qt::CaseInsensitive) && !args.contains(QStringLiteral("output_json_path"))) {
                    args.insert(QStringLiteral("output_json_path"), args.take(ak));
                    if (notesOut) notesOut->append(QStringLiteral("%1→output_json_path").arg(ak));
                } else if (!args.contains(QStringLiteral("output_csv_path"))) {
                    args.insert(QStringLiteral("output_csv_path"), args.take(ak));
                    if (notesOut) notesOut->append(QStringLiteral("%1→output_csv_path").arg(ak));
                }
            }
        } else if (toolName == QLatin1String("publish_dwg_album")) {
            for (const QString &ak : kGenericOutputAliases) {
                if (!args.contains(ak) || schemaProps.contains(ak)) continue;
                const QString val = args.value(ak).toString().trimmed();
                if (val.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive) && !args.contains(QStringLiteral("output_pdf"))) {
                    args.insert(QStringLiteral("output_pdf"), args.take(ak));
                    if (notesOut) notesOut->append(QStringLiteral("%1→output_pdf").arg(ak));
                } else if (!val.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive) && !args.contains(QStringLiteral("output_dir"))) {
                    args.insert(QStringLiteral("output_dir"), args.take(ak));
                    if (notesOut) notesOut->append(QStringLiteral("%1→output_dir").arg(ak));
                }
            }
        }

        // 1b. Bidirectional output-file path aliasing across all writing tools
        static const QStringList kCanonicalOutputKeys = {
            QStringLiteral("output_path"), QStringLiteral("output_pdf"), QStringLiteral("output_dwg"),
            QStringLiteral("output_annotated_dwg"), QStringLiteral("output_revcloud_path"),
            QStringLiteral("output_xlsx"), QStringLiteral("export_report_xlsx"),
            QStringLiteral("output_spec_dwg"), QStringLiteral("output_zip_path"),
            QStringLiteral("output_csv_path"), QStringLiteral("output_json_path"),
            QStringLiteral("output_bcf_path"),
            QStringLiteral("output_xlsx_path")
        };
        QStringList allOutSources = kCanonicalOutputKeys;
        for (const QString &g : kGenericOutputAliases) {
            if (!allOutSources.contains(g)) allOutSources.append(g);
        }
        for (const QString &cKey : kCanonicalOutputKeys) {
            if (!schemaProps.contains(cKey) || args.contains(cKey)) continue;
            for (const QString &aKey : allOutSources) {
                if (aKey == cKey || schemaProps.contains(aKey) || !args.contains(aKey)) continue;
                args.insert(cKey, args.take(aKey));
                if (notesOut) notesOut->append(QStringLiteral("%1→%2").arg(aKey, cKey));
                break;
            }
        }

        // 1c. Output directory aliasing (only use output_path as dir if tool has no output_path/output_pdf)
        if (schemaProps.contains(QStringLiteral("output_dir")) && !args.contains(QStringLiteral("output_dir"))) {
            QStringList dirAliases = {
                QStringLiteral("out_dir"), QStringLiteral("output_directory"),
                QStringLiteral("dest_dir"), QStringLiteral("target_dir")
            };
            if (!schemaProps.contains(QStringLiteral("output_path")) &&
                !schemaProps.contains(QStringLiteral("output_pdf"))) {
                dirAliases.append(QStringLiteral("output_path"));
                dirAliases.append(QStringLiteral("out_path"));
            }
            for (const QString &aKey : dirAliases) {
                if (args.contains(aKey) && !schemaProps.contains(aKey)) {
                    args.insert(QStringLiteral("output_dir"), args.take(aKey));
                    if (notesOut) notesOut->append(QStringLiteral("%1→output_dir").arg(aKey));
                    break;
                }
            }
        }

        // 1a. Synthesize {old:new} replacements map BEFORE generic alias {"replace" -> "replacements"}
        //     so {"find":"OLD","replace":"NEW"} is not flattened to {"replacements":"NEW"}.
        if ((toolName == QLatin1String("replace_dwg_text") ||
             toolName == QLatin1String("edit_word_document")) &&
            !args.contains(QStringLiteral("replacements"))) {
            QString findKey;
            for (const char *fk : {"find", "old_text", "search"}) {
                const QString k = QLatin1String(fk);
                if (args.contains(k) && args.value(k).isString() && !args.value(k).toString().isEmpty()) {
                    findKey = k;
                    break;
                }
            }
            QString repKey;
            for (const char *rk : {"replace", "new_text", "replace_with"}) {
                const QString k = QLatin1String(rk);
                if (args.contains(k) && args.value(k).isString()) {
                    repKey = k;
                    break;
                }
            }
            if (!findKey.isEmpty() && !repKey.isEmpty()) {
                const QString findVal = args.value(findKey).toString();
                const QString repVal = args.value(repKey).toString();
                args.insert(QStringLiteral("replacements"), QJsonObject{{findVal, repVal}});
                args.remove(findKey);
                args.remove(repKey);
                if (notesOut) notesOut->append(QStringLiteral("%1/%2→replacements").arg(findKey, repKey));
            }
        }

        struct AliasRule { const char *alias; const char *canonical; };
        static const AliasRule kAliases[] = {
            {"path", "file_path"}, {"filepath", "file_path"}, {"filename", "file_path"},
            {"file", "file_path"}, {"doc_path", "file_path"}, {"docx_path", "file_path"},
            {"xlsx_path", "file_path"}, {"pdf_path", "file_path"}, {"dwg_path", "file_path"},
            {"file_path", "dwg_path"}, {"path", "dwg_path"},
            {"id", "plot_id"}, {"doc_id", "plot_id"}, {"document_id", "plot_id"},
            {"proj_id", "project_id"},
            {"sheet_name", "sheet"}, {"worksheet", "sheet"}, {"sheet_index", "sheet"}, {"target_sheet", "sheet"},
            {"table_idx", "table_index"}, {"tbl_index", "table_index"},
            {"find_replace", "replacements"}, {"replace", "replacements"}, {"text_replacements", "replacements"},
            {"cells", "edit_cells"}, {"cells", "edit_table_cells"},
            {"file_old", "file_path_old"}, {"old_file_path", "file_path_old"}, {"old_file", "file_path_old"},
            {"old_path", "file_path_old"}, {"path_old", "file_path_old"}, {"dwg_old", "file_path_old"},
            {"baseline_path", "file_path_old"}, {"base_file", "file_path_old"},
            {"file_new", "file_path_new"}, {"new_file_path", "file_path_new"}, {"new_file", "file_path_new"},
            {"new_path", "file_path_new"}, {"path_new", "file_path_new"}, {"dwg_new", "file_path_new"},
            {"revised_path", "file_path_new"}, {"target_file", "file_path_new"},
            {"file_path_old", "file_old"}, {"old_file_path", "file_old"}, {"old_file", "file_old"},
            {"old_path", "file_old"}, {"path_old", "file_old"}, {"dwg_old", "file_old"},
            {"baseline_path", "file_old"}, {"base_file", "file_old"},
            {"file_path_new", "file_new"}, {"new_file_path", "file_new"}, {"new_file", "file_new"},
            {"new_path", "file_new"}, {"path_new", "file_new"}, {"dwg_new", "file_new"},
            {"revised_path", "file_new"}, {"target_file", "file_new"},
            {"file_path_old", "old_file_path"}, {"file_old", "old_file_path"}, {"old_file", "old_file_path"},
            {"old_path", "old_file_path"}, {"path_old", "old_file_path"}, {"dwg_old", "old_file_path"},
            {"baseline_path", "old_file_path"}, {"base_file", "old_file_path"},
            {"file_path_new", "new_file_path"}, {"file_new", "new_file_path"}, {"new_file", "new_file_path"},
            {"new_path", "new_file_path"}, {"path_new", "new_file_path"}, {"dwg_new", "new_file_path"},
            {"revised_path", "new_file_path"}, {"target_file", "new_file_path"},
            {"file_path_a", "file_old"}, {"file_path_b", "file_new"},
            {"file_a", "file_old"}, {"file_b", "file_new"},
            {"path_a", "file_old"}, {"path_b", "file_new"},
            {"file_path_a", "file_path_old"}, {"file_path_b", "file_path_new"},
            {"file_a", "file_path_old"}, {"file_b", "file_path_new"},
            {"standards_profile", "standard_profile"}, {"profile", "standard_profile"},
            {"standard_profile", "standards_profile"}, {"profile", "standards_profile"},
            {"scale_denominator", "scale"}, {"scale_denom", "scale"},
            {"scale", "scale_denominator"}, {"scale_denom", "scale_denominator"},
            {"scale", "scale_denom"}, {"scale_denominator", "scale_denom"},
            {"with_frame", "include_gost_frame"}, {"gost_frame", "include_gost_frame"},
            {"designation", "cipher"}, {"document_name", "object_name"},
            {"choices", "options"},
            {"group", "groups"}, {"tool_groups", "groups"},
            {"path", "folder_path"}, {"dir", "folder_path"}, {"directory", "folder_path"}, {"folder", "folder_path"},
            {"project_root", "folder_path"},
            {"files", "sources"}, {"input_files", "sources"},
            {"layer", "layers"},
            {"q", "query"}, {"search", "query"}
        };
        for (const auto &rule : kAliases) {
            const QString aKey = QString::fromLatin1(rule.alias);
            const QString cKey = QString::fromLatin1(rule.canonical);
            if (args.contains(aKey) && !args.contains(cKey) &&
                !schemaProps.contains(aKey) && schemaProps.contains(cKey)) {
                args.insert(cKey, args.take(aKey));
                if (notesOut) notesOut->append(QStringLiteral("%1→%2").arg(aKey, cKey));
            }
        }

        // 1d. Canonicalize recognized standards profile aliases (e.g. ISO_GENERIC -> ISO_5457)
        for (const char *pk : {"standard_profile", "standards_profile"}) {
            const QString pKey = QLatin1String(pk);
            if (args.contains(pKey) && args.value(pKey).isString()) {
                const QString rawProf = args.value(pKey).toString().trimmed();
                if (!rawProf.isEmpty()) {
                    bool recognized = false;
                    const QString canon = AiDomainGuide::normalizeStandardsProfileId(rawProf, &recognized);
                    if (recognized && canon != rawProf) {
                        args.insert(pKey, canon);
                        if (notesOut) notesOut->append(QStringLiteral("%1:%2→%3").arg(pKey, rawProf, canon));
                    }
                }
            }
        }
    }

    // 2b. Tool-specific semantic auto-recovery
    if (toolName == QLatin1String("engineering_calc")) {
        static const QSet<QString> kCalcFormulas = {
            QStringLiteral("three_phase_current"), QStringLiteral("3phase_current"),
            QStringLiteral("single_phase_current"), QStringLiteral("1phase_current"),
            QStringLiteral("voltage_drop"), QStringLiteral("pipe_flow"),
            QStringLiteral("pipe_volume"), QStringLiteral("heat_power"),
            QStringLiteral("steel_pipe_weight"), QStringLiteral("concrete_volume")
        };
        const QString mLow = args.value("mode").toString().trimmed().toLower();
        if (kCalcFormulas.contains(mLow)) {
            if (!args.contains("formula") || args.value("formula").toString().trimmed().isEmpty()) {
                args.insert("formula", mLow);
            }
            args.insert("mode", QStringLiteral("formula"));
            if (notesOut) notesOut->append(QStringLiteral("mode:%1→formula").arg(mLow));
        } else if (isOrch01RegistryProcedureName(mLow)) {
            if (!args.contains("procedure") || args.value("procedure").toString().trimmed().isEmpty()) {
                args.insert("procedure", mLow);
            }
            args.insert("mode", QStringLiteral("registry"));
            if (notesOut) notesOut->append(QStringLiteral("mode:%1→registry").arg(mLow));
        }
    } else if (toolName == QLatin1String("render_dwg_region")) {
        const QString ef = args.value("export_format").toString().trimmed().toLower();
        if (ef == QLatin1String("png") || ef == QLatin1String("jpg") ||
            ef == QLatin1String("jpeg") || ef == QLatin1String("image") || ef == QLatin1String("raster")) {
            args.remove("export_format");
            if (notesOut) notesOut->append(QStringLiteral("export_format:%1→png_default").arg(ef));
        }
    } else if (toolName == QLatin1String("replace_dwg_text") ||
               toolName == QLatin1String("edit_word_document")) {
        if (args.value(QStringLiteral("replacements")).isArray()) {
            const QJsonArray arr = args.value(QStringLiteral("replacements")).toArray();
            QJsonObject mapObj;
            bool convertedAny = false;
            for (const QJsonValue &v : arr) {
                if (!v.isObject()) continue;
                const QJsonObject o = v.toObject();
                QString oldStr;
                for (const char *fk : {"find", "old", "from", "old_text"}) {
                    const QString k = QLatin1String(fk);
                    if (o.contains(k) && o.value(k).isString() && !o.value(k).toString().isEmpty()) {
                        oldStr = o.value(k).toString();
                        break;
                    }
                }
                if (oldStr.isEmpty()) continue;
                bool hasNew = false;
                QString newStr;
                for (const char *rk : {"replace", "new", "to", "new_text"}) {
                    const QString k = QLatin1String(rk);
                    if (o.contains(k) && o.value(k).isString()) {
                        newStr = o.value(k).toString();
                        hasNew = true;
                        break;
                    }
                }
                if (hasNew) {
                    mapObj.insert(oldStr, newStr);
                    convertedAny = true;
                }
            }
            if (convertedAny) {
                args.insert(QStringLiteral("replacements"), mapObj);
                if (notesOut) notesOut->append(QStringLiteral("replacements:arr→obj"));
            }
        }
    } else if (toolName == QLatin1String("merge_word_documents")) {
        if (args.value(QStringLiteral("sources")).isArray()) {
            const QJsonArray arr = args.value(QStringLiteral("sources")).toArray();
            QJsonArray normSources;
            bool convertedAny = false;
            for (const QJsonValue &v : arr) {
                if (v.isString()) {
                    const QString s = v.toString().trimmed();
                    if (!s.isEmpty()) {
                        normSources.append(QJsonObject{{QStringLiteral("file_path"), s}});
                        convertedAny = true;
                    }
                } else {
                    normSources.append(v);
                }
            }
            if (convertedAny) {
                args.insert(QStringLiteral("sources"), normSources);
                if (notesOut) notesOut->append(QStringLiteral("sources:[str]→[{file_path}]"));
            }
        }
    }

    // 2. Type coercion for common mid-tier LLM serialization mistakes
    for (auto it = schemaProps.constBegin(); it != schemaProps.constEnd(); ++it) {
        const QString key = it.key();
        if (!args.contains(key)) continue;
        const QJsonObject pSchema = it.value().toObject();
        const QString expectedType = pSchema.value("type").toString();
        const QJsonValue cur = args.value(key);
        const bool isScaleKey = (key == QLatin1String("scale") ||
                                 key == QLatin1String("scale_denominator") ||
                                 key == QLatin1String("scale_denom"));

        if (isScaleKey && expectedType == QLatin1String("number") && cur.isString()) {
            bool ok = false;
            const double dv = parseUniversalScaleDenominator(cur, 0.0, &ok);
            if (ok) {
                args.insert(key, dv);
                if (notesOut) notesOut->append(QStringLiteral("%1:str→scale_num(%2)").arg(key).arg(dv));
                continue;
            }
        } else if (isScaleKey && expectedType == QLatin1String("string") && cur.isDouble()) {
            bool ok = false;
            const double dv = parseUniversalScaleDenominator(cur, 0.0, &ok);
            if (ok) {
                const QString lbl = formatUniversalScaleLabel(dv);
                args.insert(key, lbl);
                if (notesOut) notesOut->append(QStringLiteral("%1:num→scale_str(%2)").arg(key, lbl));
                continue;
            }
        }

        if (expectedType == QLatin1String("object") && cur.isString()) {
            const QByteArray raw = cur.toString().trimmed().toUtf8();
            if (raw.startsWith('{')) {
                const QJsonDocument parsed = QJsonDocument::fromJson(raw);
                if (parsed.isObject()) {
                    args.insert(key, parsed.object());
                    if (notesOut) notesOut->append(QStringLiteral("%1:str→obj").arg(key));
                }
            }
        } else if (expectedType == QLatin1String("array") && cur.isString()) {
            const QString s = cur.toString().trimmed();
            if (s.startsWith('[')) {
                const QJsonDocument parsed = QJsonDocument::fromJson(s.toUtf8());
                if (parsed.isArray()) {
                    args.insert(key, parsed.array());
                    if (notesOut) notesOut->append(QStringLiteral("%1:str→arr").arg(key));
                }
            } else if (!s.isEmpty() && pSchema.value("items").toObject().value("type").toString() == QLatin1String("string")) {
                args.insert(key, QJsonArray{s});
                if (notesOut) notesOut->append(QStringLiteral("%1:str→[str]").arg(key));
            }
        } else if (expectedType == QLatin1String("integer") && cur.isString()) {
            bool ok = false;
            const int iv = cur.toString().trimmed().toInt(&ok);
            if (ok) {
                args.insert(key, iv);
                if (notesOut) notesOut->append(QStringLiteral("%1:str→int").arg(key));
            }
        } else if (expectedType == QLatin1String("number") && cur.isString()) {
            QString s = cur.toString().trimmed();
            s.replace(QLatin1Char(','), QLatin1Char('.'));
            bool ok = false;
            const double dv = s.toDouble(&ok);
            if (ok) {
                args.insert(key, dv);
                if (notesOut) notesOut->append(QStringLiteral("%1:str→num").arg(key));
            }
        } else if (expectedType == QLatin1String("boolean") && cur.isString()) {
            const QString s = cur.toString().trimmed().toLower();
            if (s == QLatin1String("true") || s == QLatin1String("1") || s == QLatin1String("yes") || s == QLatin1String("да")) {
                args.insert(key, true);
                if (notesOut) notesOut->append(QStringLiteral("%1:str→bool").arg(key));
            } else if (s == QLatin1String("false") || s == QLatin1String("0") || s == QLatin1String("no") || s == QLatin1String("нет")) {
                args.insert(key, false);
                if (notesOut) notesOut->append(QStringLiteral("%1:str→bool").arg(key));
            }
        }
    }

    // 3. Domain-specific nested normalization
    if (toolName == QLatin1String("edit_dwg_attributes") && args.value("updates").isArray()) {
        QJsonArray upd = args.value("updates").toArray();
        bool changed = false;
        for (int i = 0; i < upd.size(); ++i) {
            if (!upd.at(i).isObject()) continue;
            QJsonObject u = upd.at(i).toObject();
            if (!u.contains("new_value")) {
                if (u.contains("value")) {
                    u.insert("new_value", u.take("value"));
                    changed = true;
                    if (notesOut) notesOut->append(QStringLiteral("updates[%1].value→new_value").arg(i));
                } else if (u.contains("text")) {
                    u.insert("new_value", u.take("text"));
                    changed = true;
                    if (notesOut) notesOut->append(QStringLiteral("updates[%1].text→new_value").arg(i));
                }
            }
            upd[i] = u;
        }
        if (changed) args.insert("updates", upd);
    } else if ((toolName == QLatin1String("edit_word_document") || toolName == QLatin1String("review_word_document"))) {
        if (args.value("edit_table_cells").isArray()) {
            QJsonArray cells = args.value("edit_table_cells").toArray();
            bool changed = false;
            for (int i = 0; i < cells.size(); ++i) {
                if (!cells.at(i).isObject()) continue;
                QJsonObject c = cells.at(i).toObject();
                if (!c.contains("text")) {
                    for (const char *alt : {"value", "new_text", "content"}) {
                        if (c.contains(QLatin1String(alt))) {
                            c.insert("text", c.take(QLatin1String(alt)));
                            changed = true;
                            if (notesOut) notesOut->append(QStringLiteral("edit_table_cells[%1].%2→text").arg(i).arg(QLatin1String(alt)));
                            break;
                        }
                    }
                }
                cells[i] = c;
            }
            if (changed) args.insert("edit_table_cells", cells);
        }
        if (args.value("comments").isArray()) {
            QJsonArray cmts = args.value("comments").toArray();
            bool changed = false;
            static const QRegularExpression tblTargetRe(QStringLiteral("^(?:table_index|table|tbl)\\s*[:#]?\\s*(\\d+)$"), QRegularExpression::CaseInsensitiveOption);
            for (int i = 0; i < cmts.size(); ++i) {
                if (!cmts.at(i).isObject()) continue;
                QJsonObject c = cmts.at(i).toObject();
                if (!c.contains("anchor_text") && !c.contains("element_index") && !c.contains("table_index")) {
                    for (const char *alt : {"anchor", "target_text", "quote", "match", "target"}) {
                        const QString ak = QLatin1String(alt);
                        if (!c.contains(ak)) continue;
                        const QString av = c.value(ak).toVariant().toString().trimmed();
                        if (av.isEmpty()) continue;
                        const auto tm = tblTargetRe.match(av);
                        bool numOk = false;
                        const int numIdx = av.toInt(&numOk);
                        if (tm.hasMatch()) {
                            c.insert("table_index", tm.captured(1).toInt());
                            c.remove(ak);
                            changed = true;
                            if (notesOut) notesOut->append(QStringLiteral("comments[%1].%2→table_index").arg(i).arg(ak));
                        } else if (numOk && numIdx >= 0 && (ak == QLatin1String("anchor") || ak == QLatin1String("target"))) {
                            c.insert("element_index", numIdx);
                            c.remove(ak);
                            changed = true;
                            if (notesOut) notesOut->append(QStringLiteral("comments[%1].%2→element_index").arg(i).arg(ak));
                        } else {
                            c.insert("anchor_text", c.take(ak));
                            changed = true;
                            if (notesOut) notesOut->append(QStringLiteral("comments[%1].%2→anchor_text").arg(i).arg(ak));
                        }
                        break;
                    }
                }
                cmts[i] = c;
            }
            if (changed) args.insert("comments", cmts);
        }
    } else if (toolName == QLatin1String("edit_excel_document")) {
        if (!args.contains("sheet") && args.contains("sheet_num")) {
            const QString sn = args.value("sheet_num").toString().trimmed();
            bool pureInt = false;
            sn.toInt(&pureInt);
            if (!sn.isEmpty() && !pureInt) {
                args.insert("sheet", sn);
                if (notesOut) notesOut->append(QStringLiteral("sheet_num→sheet"));
            }
        }
    } else if (toolName == QLatin1String("generate_iul_docx")) {
        if ((!args.contains("files") || args.value("files").toArray().isEmpty())) {
            const QString fp = !args.value("file_path").toString().trimmed().isEmpty()
                ? args.take("file_path").toString().trimmed()
                : args.take("pdf_path").toString().trimmed();
            if (!fp.isEmpty()) {
                args.insert("files", QJsonArray{QJsonObject{{QStringLiteral("file_path"), fp}}});
                if (notesOut) notesOut->append(QStringLiteral("file_path→files[]"));
            }
        }
        if (args.value("files").isArray()) {
            QJsonArray arr = args.value("files").toArray();
            bool changed = false;
            for (int i = 0; i < arr.size(); ++i) {
                if (arr.at(i).isString()) {
                    arr[i] = QJsonObject{{QStringLiteral("file_path"), arr.at(i).toString().trimmed()}};
                    changed = true;
                }
            }
            if (changed) {
                args.insert("files", arr);
                if (notesOut) notesOut->append(QStringLiteral("files[]:str→obj"));
            }
        }
    } else if (toolName == QLatin1String("audit_project_consistency")) {
        if (args.value("files").isArray()) {
            QJsonArray arr = args.value("files").toArray();
            bool changed = false;
            for (int i = 0; i < arr.size(); ++i) {
                if (arr.at(i).isString()) {
                    arr[i] = QJsonObject{{QStringLiteral("file_path"), arr.at(i).toString().trimmed()}};
                    changed = true;
                }
            }
            if (changed) {
                args.insert("files", arr);
                if (notesOut) notesOut->append(QStringLiteral("files[]:str→obj"));
            }
        }
    } else if (toolName == QLatin1String("extract_dwg_boq")) {
        if (args.value("files").isArray()) {
            QJsonArray arr = args.value("files").toArray();
            bool changed = false;
            for (int i = 0; i < arr.size(); ++i) {
                if (arr.at(i).isObject()) {
                    const QString fp = arr.at(i).toObject().value(QStringLiteral("file_path")).toString().trimmed();
                    if (!fp.isEmpty()) {
                        arr[i] = fp;
                        changed = true;
                    }
                }
            }
            if (changed) {
                args.insert("files", arr);
                if (notesOut) notesOut->append(QStringLiteral("files[]:obj→str"));
            }
        }
    } else if (toolName == QLatin1String("engineering_calc")) {
        if (args.value("mode").toString().trimmed().compare(QStringLiteral("expressions"), Qt::CaseInsensitive) == 0) {
            args.insert("mode", QStringLiteral("expression"));
            if (notesOut) notesOut->append(QStringLiteral("mode:expressions→expression"));
        }
    } else if (toolName == QLatin1String("inspect_pdf_booklet")) {
        if (args.contains(QStringLiteral("file_path_new")) &&
            args.value(QStringLiteral("file_path")).toString().trimmed().isEmpty()) {
            args.insert(QStringLiteral("file_path"), args.take(QStringLiteral("file_path_new")));
            if (notesOut) notesOut->append(QStringLiteral("file_path_new→file_path"));
        } else {
            args.remove(QStringLiteral("file_path_new"));
        }
        if (args.contains(QStringLiteral("file_path_old")) &&
            args.value(QStringLiteral("compare_with_path")).toString().trimmed().isEmpty()) {
            args.insert(QStringLiteral("compare_with_path"), args.take(QStringLiteral("file_path_old")));
            if (notesOut) notesOut->append(QStringLiteral("file_path_old→compare_with_path"));
        } else {
            args.remove(QStringLiteral("file_path_old"));
        }
        if (args.contains(QStringLiteral("output_path"))) {
            const QString outPath = args.value(QStringLiteral("output_path")).toString().trimmed();
            if (outPath.endsWith(QStringLiteral(".dxf"), Qt::CaseInsensitive) &&
                args.value(QStringLiteral("export_dxf_path")).toString().trimmed().isEmpty()) {
                args.insert(QStringLiteral("export_dxf_path"), args.take(QStringLiteral("output_path")));
                if (notesOut) notesOut->append(QStringLiteral("output_path→export_dxf_path"));
            } else if (outPath.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) &&
                       args.value(QStringLiteral("output_diff_pdf")).toString().trimmed().isEmpty()) {
                args.insert(QStringLiteral("output_diff_pdf"), args.take(QStringLiteral("output_path")));
                if (notesOut) notesOut->append(QStringLiteral("output_path→output_diff_pdf"));
            }
        }
        if (args.contains(QStringLiteral("scale")) && !args.contains(QStringLiteral("drawing_scale"))) {
            args.insert(QStringLiteral("drawing_scale"), args.take(QStringLiteral("scale")));
            if (notesOut) notesOut->append(QStringLiteral("scale→drawing_scale"));
        }
        if (args.value(QStringLiteral("drawing_scale")).isDouble()) {
            args.insert(QStringLiteral("drawing_scale"), QString::number(args.value(QStringLiteral("drawing_scale")).toDouble()));
            if (notesOut) notesOut->append(QStringLiteral("drawing_scale:num→str"));
        }
        if (args.contains(QStringLiteral("page")) && !args.contains(QStringLiteral("export_page"))) {
            args.insert(QStringLiteral("export_page"), args.take(QStringLiteral("page")));
            if (notesOut) notesOut->append(QStringLiteral("page→export_page"));
        }
    } else if (toolName == QLatin1String("build_cad_3d")) {
        if (args.value(QStringLiteral("mates")).isArray()) {
            QJsonArray mates = args.value(QStringLiteral("mates")).toArray();
            bool changed = false;
            for (int i = 0; i < mates.size(); ++i) {
                if (!mates.at(i).isObject()) continue;
                QJsonObject mo = mates.at(i).toObject();
                const QString mt = mo.value(QStringLiteral("type")).toString().trimmed().toLower();
                if (mt == QLatin1String("concentric")) {
                    mo.insert(QStringLiteral("type"), QStringLiteral("coaxial"));
                    mates[i] = mo;
                    changed = true;
                    if (notesOut) notesOut->append(QStringLiteral("mates[%1].type:concentric→coaxial").arg(i));
                } else if (mt == QLatin1String("parallel")) {
                    mo.insert(QStringLiteral("type"), QStringLiteral("align_axes"));
                    mates[i] = mo;
                    changed = true;
                    if (notesOut) notesOut->append(QStringLiteral("mates[%1].type:parallel→align_axes").arg(i));
                }
            }
            if (changed) args.insert(QStringLiteral("mates"), mates);
        }
    } else if (toolName == QLatin1String("manage_schedule")) {
        bool validAction = false;
        bool implicitEnableSet = false;
        bool implicitEnableVal = true;
        const QString rawAction = args.value(QStringLiteral("action")).toString();
        const QString normAction = AiToolAccessPolicy::normalizeScheduleAction(
            rawAction, &validAction, &implicitEnableSet, &implicitEnableVal);
        if (validAction && !normAction.isEmpty()) {
            if (args.value(QStringLiteral("action")).toString() != normAction) {
                args.insert(QStringLiteral("action"), normAction);
                if (notesOut) notesOut->append(QStringLiteral("action:%1→%2").arg(rawAction, normAction));
            }
            if (implicitEnableSet && !args.contains(QStringLiteral("enabled"))) {
                args.insert(QStringLiteral("enabled"), implicitEnableVal);
                if (notesOut) {
                    notesOut->append(QStringLiteral("enabled→%1")
                        .arg(implicitEnableVal ? QStringLiteral("true") : QStringLiteral("false")));
                }
            }
        }
    }
    return args;
}

AiAgentService::AiUnknownArgsValidation AiAgentService::validateTopLevelArguments(const QString &toolName,
                                                                                  const QJsonObject &normalizedArgs,
                                                                                  const QJsonObject &inputSchema)
{
    AiUnknownArgsValidation res;
    if (normalizedArgs.isEmpty()) return res;

    QJsonObject schema = inputSchema;
    if (schema.isEmpty()) {
        static QMutex sSchemaMutex;
        static quint64 sSchemaGen = 0;
        static QHash<QString, QJsonObject> sSchemaByTool;
        const quint64 curGen = AiHostRegistry::toolProvidersGeneration();
        QMutexLocker lk(&sSchemaMutex);
        if (sSchemaGen != curGen || sSchemaByTool.isEmpty()) {
            sSchemaByTool.clear();
            AiAgentService tmp;
            for (const QJsonValue &v : tmp.toolDefinitions()) {
                const QJsonObject d = v.toObject();
                sSchemaByTool.insert(
                    d.value(QStringLiteral("name")).toString(),
                    d.value(QStringLiteral("inputSchema")).toObject());
            }
            sSchemaGen = curGen;
        }
        schema = sSchemaByTool.value(toolName);
    }

    if (schema.value(QStringLiteral("additionalProperties")).toBool(false)) {
        return res;
    }
    const QJsonObject props = schema.value(QStringLiteral("properties")).toObject();
    if (props.isEmpty()) {
        return res;
    }

    const bool hasCustomHost = AiHostRegistry::hasCustomHost();
    QStringList candidateKeys;
    for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
        const QString k = it.key();
        const bool isIntProjectId = (k == QLatin1String("project_id") &&
                                     it.value().toObject().value(QStringLiteral("type")).toString() == QLatin1String("integer"));
        if (!hasCustomHost && (isStandaloneHiddenHostDbKey(k) || isIntProjectId)) {
            continue;
        }
        candidateKeys.append(k);
    }

    QStringList errorParts;
    for (auto it = normalizedArgs.constBegin(); it != normalizedArgs.constEnd(); ++it) {
        const QString key = it.key();
        if (key.startsWith(QLatin1Char('_')) || key == QLatin1String("run_id")) {
            continue;
        }
        if (props.contains(key)) {
            continue;
        }
        res.unknownKeys.append(key);

        const QString low = key.toLower();
        const QStringList tokens = low.split(QRegularExpression(QStringLiteral("[^a-z0-9]+")), Qt::SkipEmptyParts);
        QList<QPair<int, QString>> scored;
        for (const QString &cand : candidateKeys) {
            const QString cLow = cand.toLower();
            int score = levenshteinDistance(low, cLow) * 10;
            if (cLow.contains(low) || low.contains(cLow)) score -= 25;
            for (const QString &tok : tokens) {
                if (tok.size() >= 2 && cLow.contains(tok)) score -= 8;
            }
            scored.append(qMakePair(score, cand));
        }
        std::sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) {
            if (a.first != b.first) return a.first < b.first;
            return a.second < b.second;
        });

        QStringList top;
        const int limit = qMin(3, scored.size());
        for (int i = 0; i < limit; ++i) {
            top.append(scored.at(i).second);
        }
        res.suggestions.insert(key, QJsonArray::fromStringList(top));
        if (!top.isEmpty()) {
            errorParts.append(QStringLiteral("'%1' (возможно, вы имели в виду: %2)").arg(key, top.join(QStringLiteral(", "))));
        } else {
            errorParts.append(QStringLiteral("'%1'").arg(key));
        }
    }

    if (!res.unknownKeys.isEmpty()) {
        res.ok = false;
        res.error = QStringLiteral("Неизвестный параметр для инструмента '%1': %2. Допустимые поля: %3.")
                        .arg(toolName,
                             errorParts.join(QStringLiteral("; ")),
                             candidateKeys.join(QStringLiteral(", ")));
    }
    return res;
}

QStringList AiAgentService::suggestSimilarToolNames(const QString &unknownName, int maxSuggestions)
{
    static QMutex sNamesMutex;
    static quint64 sNamesGen = 0;
    static QStringList sAllNames;
    static QHash<QString, QString> sAbout;
    const quint64 curGen = AiHostRegistry::toolProvidersGeneration();

    QStringList allNames;
    QHash<QString, QString> about;
    {
        QMutexLocker lk(&sNamesMutex);
        if (sNamesGen != curGen || sAllNames.isEmpty()) {
            sAllNames.clear();
            sAbout.clear();
            AiAgentService tmp;
            for (const QJsonValue &v : tmp.toolDefinitions()) {
                const QString n = v.toObject().value("name").toString();
                if (n.isEmpty()) continue;
                sAllNames.append(n);
                sAbout.insert(n, v.toObject().value("description").toString().left(400).toLower());
            }
            sNamesGen = curGen;
        }
        allNames = sAllNames;
        about = sAbout;
    }

    const QString low = unknownName.trimmed().toLower();
    if (low.isEmpty()) return {};

    QList<QPair<int, QString>> scored;
    // A model that forgot the name usually keeps the action and the object: "merge_pdf", "create_word_document".
    // The object says more than the action, and "document" says almost nothing.
    static const QList<QStringList> kActions = {
        {"create", "build", "make", "generate", "new", "write"}, {"read", "inspect", "open", "get", "parse", "load", "view", "audit", "extract"},
        {"edit", "update", "modify", "change", "replace"}, {"merge", "combine", "join", "assemble"},
        {"check", "audit", "verify", "validate", "review"}, {"compare", "diff"}, {"find", "search", "query"}, {"list"}};
    static const QList<QStringList> kObjects = {
        {"calc", "calculate", "compute", "calculator"}, {"word", "docx", "doc"}, {"excel", "xlsx", "xls", "spreadsheet"},
        {"dwg", "dxf", "cad", "drawing", "autocad"}, {"folder", "directory", "files", "dir"}, {"ifc", "bim"}};
    static const QStringList kVague = {"document", "documents", "file", "tool", "data"};
    const QStringList tokens = low.split(QRegularExpression(QStringLiteral("[^a-z0-9]+")), Qt::SkipEmptyParts);
    for (const QString &cand : allNames) {
        const QString cLow = cand.toLower();
        const QStringList words = cLow.split(QLatin1Char('_'), Qt::SkipEmptyParts);
        int score = levenshteinDistance(low, cLow);
        if (cLow.contains(low) || low.contains(cLow)) score -= 40;
        for (const QString &tok : tokens) {
            if (tok.size() < 2) continue;
            QStringList same{tok};
            bool action = false;
            for (const QStringList &group : kActions) {
                if (group.contains(tok)) { same = group; action = true; break; }
            }
            for (const QStringList &group : kObjects) {
                if (group.contains(tok)) same = group;
            }
            const int weight = kVague.contains(tok) ? 10 : action ? 25 : 40;
            const auto isWord = [&](const QString &w) { return words.contains(w); };
            const auto isMentioned = [&](const QString &w) { return about.value(cand).contains(w); };
            if (isWord(tok)) score -= weight;
            else if (std::any_of(same.cbegin(), same.cend(), isWord)) score -= weight - 5;
            else if (tok.size() >= 4 && cLow.contains(tok)) score -= weight / 2;
            else if (!action && std::any_of(same.cbegin(), same.cend(), isMentioned)) score -= weight / 2;
        }
        scored.append({score, cand});
    }
    std::sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) {
        return a.first < b.first;
    });
    QStringList out;
    for (int i = 0; i < scored.size() && out.size() < qMax(1, maxSuggestions); ++i) {
        out.append(scored[i].second);
    }
    return out;
}

bool AiAgentService::isReadOnlyTool(const QString &toolName) const
{
    if (toolName == QLatin1String("manage_schedule")) {
        return false;
    }
    const QJsonArray defs = toolDefinitions();
    for (const QJsonValue &val : defs) {
        const QJsonObject def = val.toObject();
        if (def.value("name").toString() == toolName) {
            return def.value("readOnly").toBool(false);
        }
    }
    return false;
}

bool AiAgentService::isReadOnlyToolCall(const QString &toolName, const QJsonObject &rawArguments) const
{
    const QJsonArray defs = toolDefinitions();
    const AiToolDescriptor desc = AiToolAccessPolicy::descriptorForTool(toolName, defs);
    bool registered = false;
    for (const QJsonValue &val : defs) {
        if (val.toObject().value(QStringLiteral("name")).toString() == toolName) {
            registered = true;
            break;
        }
    }
    if (!registered || desc.hiddenLegacy) {
        return false;
    }
    const QJsonObject norm = normalizeToolArguments(toolName, AiToolAccessPolicy::stripReservedServiceArgs(rawArguments));
    AiToolAccessDecision tmp;
    tmp.effects = AiToolAccessPolicy::evaluateEffects(toolName, norm, defs);
    return tmp.isEffectivelyReadOnly();
}

void AiAgentService::setDefaultAccessContext(const AiToolExecutionContext &ctx)
{
    mDefaultAccessContext = ctx;
}

AiToolExecutionContext AiAgentService::defaultAccessContext() const
{
    return mDefaultAccessContext;
}

AiToolAccessDecision AiAgentService::evaluateToolAccess(const QString &toolName,
                                                          const QJsonObject &rawArguments,
                                                          const AiToolExecutionContext &ctx) const
{
    const bool hasPolicyFloor =
        (mDefaultAccessContext.mode != AiToolAccessMode::TrustedProgrammatic) ||
        !mDefaultAccessContext.allowLocalExport ||
        !mDefaultAccessContext.allowNetwork ||
        !mDefaultAccessContext.allowExternalProcesses ||
        !mDefaultAccessContext.allowManagedLocalCad ||
        !mDefaultAccessContext.allowScheduleRead ||
        !mDefaultAccessContext.allowScheduleMutate ||
        !mDefaultAccessContext.allowProjectMutate ||
        !mDefaultAccessContext.allowTempFiles ||
        mDefaultAccessContext.forceNoDbUpload ||
        mDefaultAccessContext.fileBoundary.enforceBoundaries ||
        mDefaultAccessContext.fileBoundary.blockNetworkPaths;
    AiToolExecutionContext effectiveCtx = hasPolicyFloor
        ? ctx.intersectWith(mDefaultAccessContext)
        : ctx;
    if (AiPrivacyShield::isLocalPilotProfile()) {
        const AiToolExecutionContext localFloor = AiToolExecutionContext::makeLocalPilot(
            QStringLiteral("forced_local_pilot"), /*allowLocalExport=*/true, /*allowScheduleRead=*/true);
        effectiveCtx = effectiveCtx.intersectWith(localFloor);
    }
    return AiToolAccessPolicy::evaluate(toolName, rawArguments, effectiveCtx, toolDefinitions());
}

AiToolAccessDecision AiAgentService::evaluateToolAccess(const QString &toolName,
                                                          const QJsonObject &rawArguments) const
{
    AiToolExecutionContext effectiveCtx = mDefaultAccessContext;
    if (AiPrivacyShield::isLocalPilotProfile()) {
        const AiToolExecutionContext localFloor = AiToolExecutionContext::makeLocalPilot(
            QStringLiteral("forced_local_pilot"), /*allowLocalExport=*/true, /*allowScheduleRead=*/true);
        effectiveCtx = effectiveCtx.intersectWith(localFloor);
    }
    return AiToolAccessPolicy::evaluate(toolName, rawArguments, effectiveCtx, toolDefinitions());
}

// =========================================================================
// AiToolLoopGuard
// =========================================================================

namespace {

QString buildDwgLogicalKey(const QJsonObject &args)
{
    const QString outPath = QDir::cleanPath(args.value(QStringLiteral("output_path")).toString().trimmed()).toLower();
    if (!outPath.isEmpty()) {
        const QFileInfo fi(outPath);
        static const QRegularExpression kTrialSuffixRe(
            QStringLiteral("(?:[_-]?(?:v|ver|try|test|fix|draft|tmp|temp|attempt|rev)\\d*|\\(\\d+\\))+$"),
            QRegularExpression::CaseInsensitiveOption);
        QString stem = fi.completeBaseName();
        stem.remove(kTrialSuffixRe);
        if (stem.isEmpty()) stem = fi.completeBaseName();
        const QString dir = QDir::cleanPath(fi.path()).toLower();
        const QString ext = fi.suffix().toLower();
        return dir + QLatin1Char('/') + stem + (ext.isEmpty() ? QString() : QLatin1Char('.') + ext);
    }

    const QJsonObject gs = args.value(QStringLiteral("gost_sheet")).toObject();
    const QString code = args.value(QStringLiteral("code")).toString(
        gs.value(QStringLiteral("code")).toString()).trimmed().toLower();
    const QString sheet = args.value(QStringLiteral("sheet")).toString(
        gs.value(QStringLiteral("sheet")).toString()).trimmed().toLower();
    const QString name = args.value(QStringLiteral("name")).toString(
        args.value(QStringLiteral("title")).toString(
            args.value(QStringLiteral("drawing_title")).toString(
                gs.value(QStringLiteral("name")).toString()))).trimmed().toLower();

    if (!code.isEmpty() || !sheet.isEmpty() || !name.isEmpty()) {
        return code + QLatin1Char('|') + sheet + QLatin1Char('|') + name;
    }
    return QStringLiteral("__default_dwg__");
}

QString buildDwgSemanticKey(const QJsonObject &args)
{
    const QJsonObject gs = args.value(QStringLiteral("gost_sheet")).toObject();
    const QString code = args.value(QStringLiteral("code")).toString(
        gs.value(QStringLiteral("code")).toString()).trimmed().toLower();
    const QString sheet = args.value(QStringLiteral("sheet")).toString(
        gs.value(QStringLiteral("sheet")).toString()).trimmed().toLower();
    if (!code.isEmpty() && !sheet.isEmpty()) {
        return QStringLiteral("sem:") + code + QLatin1Char('|') + sheet;
    }
    return {};
}

} // namespace

QString AiToolLoopGuard::canonicalJsonCompact(const QJsonValue &val)
{
    switch (val.type()) {
    case QJsonValue::Object: {
        const QJsonObject obj = val.toObject();
        QStringList keys = obj.keys();
        keys.sort();
        QString out;
        out.append(QLatin1Char('{'));
        for (int i = 0; i < keys.size(); ++i) {
            if (i > 0) out.append(QLatin1Char(','));
            const QString &k = keys.at(i);
            const QByteArray escapedKey = QJsonDocument(QJsonArray{k}).toJson(QJsonDocument::Compact);
            // Strip surrounding '[' and ']' from single-element JSON array encoding
            out.append(QString::fromUtf8(escapedKey.mid(1, escapedKey.size() - 2)));
            out.append(QLatin1Char(':'));
            out.append(canonicalJsonCompact(obj.value(k)));
        }
        out.append(QLatin1Char('}'));
        return out;
    }
    case QJsonValue::Array: {
        const QJsonArray arr = val.toArray();
        QString out;
        out.append(QLatin1Char('['));
        for (int i = 0; i < arr.size(); ++i) {
            if (i > 0) out.append(QLatin1Char(','));
            out.append(canonicalJsonCompact(arr.at(i)));
        }
        out.append(QLatin1Char(']'));
        return out;
    }
    default: {
        const QByteArray enc = QJsonDocument(QJsonArray{val}).toJson(QJsonDocument::Compact);
        return QString::fromUtf8(enc.mid(1, enc.size() - 2));
    }
    }
}

static QString normalizeGuardFileKey(const QJsonObject &normalizedArgs)
{
    for (const QLatin1String key : {
             QLatin1String("file_path"),
             QLatin1String("dwg_path"),
             QLatin1String("path"),
             QLatin1String("input_path"),
             QLatin1String("output_path")}) {
        const QString v = normalizedArgs.value(key).toString().trimmed();
        if (!v.isEmpty()) {
            return QDir::cleanPath(v).toLower();
        }
    }
    return QStringLiteral("__global__");
}

static QString computeLoopGuardErrorSignature(const QString &toolName,
                                              const QJsonObject &toolResult)
{
    QString code = toolResult.value(QStringLiteral("denial_code")).toString().trimmed().toLower();
    if (code.isEmpty()) {
        code = toolResult.value(QStringLiteral("error_code")).toString().trimmed().toLower();
    }
    QString err = toolResult.value(QStringLiteral("error")).toString().trimmed().toLower();
    if (err.isEmpty()) {
        err = toolResult.value(QStringLiteral("result")).toObject().value(QStringLiteral("error")).toString().trimmed().toLower();
    }
    // Strip volatile hex handles, numbers, and whitespace noise so truly identical error classes match
    err.replace(QRegularExpression(QStringLiteral("\\b0x[0-9a-f]+\\b")), QStringLiteral("<hex>"));
    err.replace(QRegularExpression(QStringLiteral("\\b\\d+(\\.\\d+)?\\b")), QStringLiteral("<num>"));
    err.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
    if (err.size() > 120) err = err.left(120);
    return toolName + QLatin1Char('|') + code + QLatin1Char('|') + err;
}

static bool isDwgMutatingGuardTool(const QString &toolName)
{
    return toolName == QLatin1String("modify_dwg_geometry")
        || toolName == QLatin1String("replace_dwg_text")
        || toolName == QLatin1String("edit_dwg_attributes")
        || toolName == QLatin1String("fix_dwg_layers")
        || toolName == QLatin1String("audit_purge_dwg")
        || toolName == QLatin1String("manage_dwg_layer_state")
        || toolName == QLatin1String("run_autocad_script");
}

static QString computeLoopGuardInputStateSalt(const QString &toolName, const QJsonObject &args)
{
    static const QSet<QString> kTwinTools = {
        QStringLiteral("build_project_package_from_twin"),
        QStringLiteral("build_dwg_from_twin"),
        QStringLiteral("build_ifc_from_twin"),
        QStringLiteral("project_2d_elevations_and_sections"),
        QStringLiteral("check_project_sync"),
        QStringLiteral("propagate_project_changes"),
        QStringLiteral("inspect_project_twin"),
        QStringLiteral("validate_project_twin")
    };
    static const QSet<QString> kFileAuditTools = {
        QStringLiteral("audit_dwg"),
        QStringLiteral("audit_ifc_model"),
        QStringLiteral("inspect_dwg"),
        QStringLiteral("audit_excel_formulas"),
        QStringLiteral("inspect_excel_structure"),
        QStringLiteral("inspect_word_structure"),
        QStringLiteral("inspect_pdf_booklet")
    };

    QString targetFile;
    if (kTwinTools.contains(toolName)) {
        for (const char *k : {"twin_path", "file_path"}) {
            const QString cand = args.value(QLatin1String(k)).toString().trimmed();
            if (!cand.isEmpty() && QFileInfo::exists(cand)) {
                targetFile = cand;
                break;
            }
        }
        if (targetFile.isEmpty()) {
            for (const char *dk : {"folder_path", "project_root"}) {
                const QString dirPath = args.value(QLatin1String(dk)).toString().trimmed();
                if (dirPath.isEmpty()) continue;
                const QDir d(dirPath);
                const QString c1 = d.filePath(QStringLiteral("project_twin.json"));
                const QString c2 = d.filePath(QStringLiteral("00_Brief/project_twin.json"));
                if (QFileInfo::exists(c1)) {
                    targetFile = c1;
                    break;
                }
                if (QFileInfo::exists(c2)) {
                    targetFile = c2;
                    break;
                }
            }
        }
    } else if (kFileAuditTools.contains(toolName)) {
        for (const char *k : {"file_path", "dwg_path", "ifc_path", "path"}) {
            const QString cand = args.value(QLatin1String(k)).toString().trimmed();
            if (!cand.isEmpty() && QFileInfo::exists(cand)) {
                targetFile = cand;
                break;
            }
        }
    } else {
        return {};
    }

    if (targetFile.isEmpty()) return {};
    const QFileInfo fi(targetFile);
    if (!fi.exists() || !fi.isFile()) return {};
    constexpr qint64 kMaxHashBytes = 50LL * 1024LL * 1024LL;
    if (fi.size() > kMaxHashBytes) {
        return QStringLiteral("|f:%1:%2").arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch());
    }
    QFile f(targetFile);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) return {};
    const QString sha16 = QString::fromLatin1(hash.result().toHex().left(16));
    return QStringLiteral("|f:%1:%2").arg(fi.size()).arg(sha16);
}

void AiToolLoopGuard::reset()
{
    mExactCallCounts.clear();
    mLastToolName.clear();
    mConsecutiveErrorsOnTool = 0;
    mConsecutiveAnyErrorsOnTool = 0;
    mLastErrorSignature.clear();
    mConsecutiveNoOpsOnTool = 0;
    mHighScoreBuiltDwgs.clear();
    mBuildDwgLogicalCounts.clear();
    mHighScoreRebuildsAfterPass.clear();
    mTotalBuildDwgCalls = 0;
    mSpatialQueriesByFile.clear();
}

AiLoopGuardDecision AiToolLoopGuard::checkBeforeExecute(const QString &toolName, const QJsonObject &normalizedArgs)
{
    AiLoopGuardDecision dec;
    if (toolName.trimmed().isEmpty() || toolName == QLatin1String("ask_user_options")) {
        return dec;
    }

    const QString canonicalArgs = canonicalJsonCompact(normalizedArgs);
    const QString sig = toolName + QLatin1Char('|') + canonicalArgs + computeLoopGuardInputStateSalt(toolName, normalizedArgs);
    const QString argsPreview = canonicalArgs.size() <= 300
        ? canonicalArgs
        : (canonicalArgs.left(300) + QStringLiteral("… (+%1 симв.)").arg(canonicalArgs.size() - 300));
    const int prevCount = mExactCallCounts.value(sig, 0);
    const int count = prevCount + 1;
    dec.repeatCount = count;

    if (count >= 3) {
        mExactCallCounts.insert(sig, count);
        dec.action = AiLoopGuardAction::BlockLoop;
        dec.hint = QStringLiteral(
            "⛔ LOOP BREAKER: инструмент «%1» вызван %2 раза с одинаковыми параметрами (%3). "
            "Повторный вызов заблокирован — смени подход/параметры или немедленно дай итоговый ответ пользователю.")
            .arg(toolName).arg(count).arg(argsPreview);
        return dec;
    }

    if (toolName == mLastToolName && (mConsecutiveErrorsOnTool >= 3 || mConsecutiveAnyErrorsOnTool >= 6)) {
        dec.action = AiLoopGuardAction::BlockLoop;
        dec.repeatCount = qMax(mConsecutiveErrorsOnTool, mConsecutiveAnyErrorsOnTool);
        dec.hint = QStringLiteral(
            "⛔ LOOP BREAKER: инструмент «%1» вернул ошибку %2 раза подряд без прогресса. "
            "Повторный вызов заблокирован — проверь схему/имена параметров, выбери другой инструмент или сообщи пользователю о проблеме.")
            .arg(toolName).arg(dec.repeatCount);
        return dec;
    }

    if (toolName == mLastToolName && mConsecutiveNoOpsOnTool >= 3) {
        dec.action = AiLoopGuardAction::BlockLoop;
        dec.hint = QStringLiteral(
            "⛔ LOOP BREAKER: инструмент «%1» выполнил 0 фактических изменений %2 раза подряд. "
            "Повторный вызов заблокирован — проверь параметры правки или дай итоговый ответ пользователю.")
            .arg(toolName).arg(mConsecutiveNoOpsOnTool);
        return dec;
    }

    if (count == 2) {
        mExactCallCounts.insert(sig, count);
        dec.action = AiLoopGuardAction::WarnRepeat;
        dec.hint = QStringLiteral(
            "⚠️ LOOP BREAKER: инструмент «%1» уже вызывался в этом ходе с точно такими же параметрами (%2). "
            "НЕ повторяй тот же вызов в 3-й раз — используй уже полученный результат, измени параметры или переходи к итоговому ответу!")
            .arg(toolName, argsPreview);
        return dec;
    }

    const QString fileKey = normalizeGuardFileKey(normalizedArgs);

    if (toolName == QLatin1String("build_dwg_drawing")) {
        ++mTotalBuildDwgCalls;
        if (fileKey == QLatin1String("__global__")) {
            mSpatialQueriesByFile.clear();
        } else {
            for (auto it = mSpatialQueriesByFile.begin(); it != mSpatialQueriesByFile.end(); ) {
                if (it.key() == fileKey || it.key().startsWith(fileKey + QLatin1Char('|'))) {
                    it = mSpatialQueriesByFile.erase(it);
                } else {
                    ++it;
                }
            }
        }
        const QString outPath = QDir::cleanPath(normalizedArgs.value(QStringLiteral("output_path")).toString().trimmed()).toLower();
        const QString logicalKey = buildDwgLogicalKey(normalizedArgs);
        const QString semanticKey = buildDwgSemanticKey(normalizedArgs);
        const int buildCount = mBuildDwgLogicalCounts.value(logicalKey, 0) + 1;
        mBuildDwgLogicalCounts.insert(logicalKey, buildCount);

        const bool alreadyHighScore =
            (!outPath.isEmpty() && mHighScoreBuiltDwgs.contains(outPath)) ||
            mHighScoreBuiltDwgs.contains(logicalKey) ||
            (!semanticKey.isEmpty() && mHighScoreBuiltDwgs.contains(semanticKey));
        if (alreadyHighScore) {
            const int afterPass = mHighScoreRebuildsAfterPass.value(logicalKey, 0) + 1;
            mHighScoreRebuildsAfterPass.insert(logicalKey, afterPass);
            dec.repeatCount = buildCount;
            if (afterPass >= 2) {
                dec.action = AiLoopGuardAction::BlockLoop;
                dec.hint = QStringLiteral(
                    "⛔ LOOP BREAKER: чертёж уже построен с высокой оценкой (≥85/100) и пересобирался с нуля повторно (%1-й вызов). "
                    "Повторная пересборка с нуля заблокирована — используй modify_dwg_geometry для точечной правки или дай итоговый ответ пользователю.")
                    .arg(buildCount);
                return dec;
            }
            mExactCallCounts.insert(sig, count);
            dec.action = AiLoopGuardAction::WarnRepeat;
            dec.hint = QStringLiteral(
                "⚠️ Чертёж «%1» уже успешно построен с высокой оценкой (≥85/100, 0 коллизий на листе). "
                "Не пересобирай с нуля — используй modify_dwg_geometry для точечной правки или переходи к итоговому ответу.")
                .arg(normalizedArgs.value(QStringLiteral("output_path")).toString(logicalKey).trimmed());
            return dec;
        }
        if (buildCount >= 4 || mTotalBuildDwgCalls >= 16) {
            dec.action = AiLoopGuardAction::BlockLoop;
            dec.repeatCount = qMax(buildCount, mTotalBuildDwgCalls);
            dec.hint = QStringLiteral(
                "⛔ LOOP BREAKER: превышен лимит сборок DWG с нуля (%1 вызов) или попыток создания пробных копий. "
                "Повторная пересборка с нуля заблокирована — доработай существующий файл точечно через modify_dwg_geometry по quality_report.top_issues или дай итоговый ответ.")
                .arg(dec.repeatCount);
            return dec;
        }
        if (mTotalBuildDwgCalls == 12) {
            mExactCallCounts.insert(sig, count);
            dec.action = AiLoopGuardAction::WarnRepeat;
            dec.repeatCount = mTotalBuildDwgCalls;
            dec.hint = QStringLiteral(
                "⚠️ Внимание: уже %1-й вызов build_dwg_drawing (по этому листу: %2). "
                "Не создавай дополнительные пробные версии DWG — правь существующий файл через modify_dwg_geometry.")
                .arg(mTotalBuildDwgCalls).arg(buildCount);
            return dec;
        }
    } else if (isDwgMutatingGuardTool(toolName)) {
        if (fileKey == QLatin1String("__global__")) {
            mSpatialQueriesByFile.clear();
        } else {
            for (auto it = mSpatialQueriesByFile.begin(); it != mSpatialQueriesByFile.end(); ) {
                if (it.key() == fileKey || it.key().startsWith(fileKey + QLatin1Char('|'))) {
                    it = mSpatialQueriesByFile.erase(it);
                } else {
                    ++it;
                }
            }
        }
    } else if (toolName == QLatin1String("query_dwg_spatial") || toolName == QLatin1String("audit_dwg")) {
        QString spatialKey = fileKey;
        if (toolName == QLatin1String("audit_dwg")) {
            const QString mode = normalizedArgs.value(QStringLiteral("mode")).toString().trimmed().toLower();
            spatialKey = fileKey + QLatin1Char('|') + mode;
        }
        const int sqCount = mSpatialQueriesByFile.value(spatialKey, 0) + 1;
        mSpatialQueriesByFile.insert(spatialKey, sqCount);
        if (sqCount >= 7) {
            dec.action = AiLoopGuardAction::BlockLoop;
            dec.repeatCount = sqCount;
            dec.hint = QStringLiteral(
                "⛔ LOOP BREAKER: выполнено %1 проверок %2 подряд по одному файлу без правки геометрии. "
                "Останови поиск пересечений: используй точные handles и bbox из quality_report.top_issues[] либо переходи к итоговому ответу.")
                .arg(sqCount).arg(toolName);
            return dec;
        }
        if (sqCount == 5) {
            mExactCallCounts.insert(sig, count);
            dec.action = AiLoopGuardAction::WarnRepeat;
            dec.repeatCount = sqCount;
            dec.hint = QStringLiteral(
                "⚠️ Уже 5 проверок %1 по этому файлу без единой правки. "
                "Не сканируй модель вслепую — бери готовые handles и bbox из quality_report.top_issues[] и сразу правь через modify_dwg_geometry.")
                .arg(toolName);
            return dec;
        }
    }

    mExactCallCounts.insert(sig, count);
    return dec;
}

QString AiToolLoopGuard::recordResult(const QString &toolName, const QJsonObject &normalizedArgs, const QJsonObject &toolResult)
{
    if (toolName.trimmed().isEmpty() || toolName == QLatin1String("ask_user_options")) {
        return {};
    }

    const bool ok = toolResult.value("ok").toBool();
    const QJsonObject resObj = toolResult.value("result").toObject();
    const bool hasScriptLog = !resObj.value("script_log").toArray().isEmpty();
    const bool isDiagnosticScript = (toolName == QLatin1String("modify_dwg_geometry") && hasScriptLog);
    const bool noOp = ok && resObj.value("no_effective_changes").toBool(false) && !isDiagnosticScript;

    if (!ok) {
        const QString errSig = computeLoopGuardErrorSignature(toolName, toolResult);
        mConsecutiveNoOpsOnTool = 0;
        if (toolName != mLastToolName) {
            mLastToolName = toolName;
            mLastErrorSignature = errSig;
            mConsecutiveErrorsOnTool = 1;
            mConsecutiveAnyErrorsOnTool = 1;
        } else {
            ++mConsecutiveAnyErrorsOnTool;
            if (errSig == mLastErrorSignature) {
                ++mConsecutiveErrorsOnTool;
            } else {
                // Distinct validation/runtime error means the agent adjusted its call.
                mLastErrorSignature = errSig;
                mConsecutiveErrorsOnTool = 1;
            }
        }
        if (mConsecutiveErrorsOnTool == 2) {
            return QStringLiteral(
                "⚠️ LOOP BREAKER: инструмент «%1» вернул ту же самую ошибку 2 раза подряд. "
                "Внимательно прочитай текст ошибки и исправь имена/формат параметров перед следующей попыткой, иначе 3-й повтор будет заблокирован!")
                .arg(toolName);
        }
        return {};
    }

    if (toolName != mLastToolName) {
        mLastToolName = toolName;
        mConsecutiveNoOpsOnTool = 0;
    }
    mConsecutiveErrorsOnTool = 0;
    mConsecutiveAnyErrorsOnTool = 0;
    mLastErrorSignature.clear();
    if (noOp) {
        ++mConsecutiveNoOpsOnTool;
        if (mConsecutiveNoOpsOnTool == 2) {
            return QStringLiteral(
                "⚠️ LOOP BREAKER: инструмент «%1» 2 раза подряд выполнил 0 фактических изменений (no_effective_changes). "
                "Обязательно проверь и исправь параметры правки (edit_cells / replacements / handles) или сообщи пользователю, что искомое не найдено!")
                .arg(toolName);
        }
        return {};
    }

    mConsecutiveNoOpsOnTool = 0;

    if (toolName == QLatin1String("save_project_twin") ||
        toolName == QLatin1String("build_project_package_from_twin")) {
        mSpatialQueriesByFile.clear();
    }

    if (toolName == QLatin1String("build_dwg_drawing")) {
        const QJsonObject qr = resObj.value("quality_report").toObject();
        const int score = qr.value("score").toInt(-1);
        const int paperCol = qr.value("paper_space_collisions").toInt(-1);
        const bool noFixes = qr.value("actionable_fixes").toArray().isEmpty();
        const QString scriptRefine = resObj.value("script_refinement_hint").toString().trimmed();
        const bool isScript = resObj.contains("script_stats");
        const int scriptEnts = resObj.value("script_stats").toObject().value("entities_created").toInt(0);

        if (!scriptRefine.isEmpty()) {
            return scriptRefine;
        }
        if (score >= 85 && paperCol == 0) {
            if (isScript && scriptEnts > 0 && scriptEnts < 40) {
                return QStringLiteral(
                    "Чертёж построен скриптом (оценка %1/100, %2 примитивов). "
                    "Внимательно осмотри Vision PNG: если объект выглядит слишком схематично или не хватает деталей, "
                    "доработай его за 1 проход через modify_dwg_geometry(cad_script=...) с cad.query/cad.clearLayer; "
                    "если детализация достаточная — переходи к итоговому ответу.")
                    .arg(score).arg(scriptEnts);
            }
            const QString outPath = QDir::cleanPath(resObj.value("output_path").toString(
                normalizedArgs.value("output_path").toString()).trimmed()).toLower();
            if (!outPath.isEmpty()) mHighScoreBuiltDwgs.insert(outPath);
            mHighScoreBuiltDwgs.insert(buildDwgLogicalKey(normalizedArgs));
            const QString semanticKey = buildDwgSemanticKey(normalizedArgs);
            if (!semanticKey.isEmpty()) mHighScoreBuiltDwgs.insert(semanticKey);
            if (noFixes) {
                return QStringLiteral(
                    "Чертёж успешно построен (оценка %1/100, 0 коллизий на листе, 0 замечаний скорера). "
                    "Оцени прикреплённый Vision PNG: если визуальных дефектов нет — не пересобирай чертёж заново и переходи к следующему требованию или итоговому ответу; "
                    "если на рендере заметна неточность, исправь её точечно через modify_dwg_geometry.")
                    .arg(score);
            }
            if (qr.value(QStringLiteral("text_overlaps")).toInt(0) == 0 || score >= 85) {
                return QStringLiteral(
                    "Чертёж уже получил высокую оценку (%1/100, 0 коллизий на листе). "
                    "НЕ пересобирай чертёж с нуля через build_dwg_drawing — при необходимости точечной доработки используй modify_dwg_geometry по quality_report.top_issues или переходи к итоговому ответу.")
                    .arg(score);
            }
        } else {
            const QJsonArray topIssues = qr.value(QStringLiteral("top_issues")).toArray();
            if (!topIssues.isEmpty()) {
                QStringList bullets;
                for (int i = 0; i < qMin(2, topIssues.size()); ++i) {
                    const QJsonObject io = topIssues.at(i).toObject();
                    QStringList hdls;
                    for (const QJsonValue &hv : io.value(QStringLiteral("handles")).toArray())
                        hdls << hv.toString();
                    bullets << QStringLiteral("%1%2 — %3")
                        .arg(io.value(QStringLiteral("summary")).toString(),
                             hdls.isEmpty() ? QString() : QStringLiteral(" [%1]").arg(hdls.join(QLatin1Char(','))),
                             io.value(QStringLiteral("fix_hint")).toString());
                }
                return QStringLiteral(
                    "Оценка чертежа %1/100 (коллизий листа: %2). Главные замечания: %3. "
                    "Максимум 1–2 точечные правки через modify_dwg_geometry по указанным handles/bbox (НЕ создавай пробные копии через build_dwg_drawing).")
                    .arg(score).arg(paperCol).arg(bullets.join(QStringLiteral("; ")));
            }
        }
    }

    return {};
}

QJsonObject AiAgentService::makeOk(const QJsonValue &result)
{
    return QJsonObject{{"ok", true}, {"result", result}};
}

QJsonObject AiAgentService::makeError(const QString &message)
{
    return QJsonObject{{"ok", false}, {"error", message}};
}

// =========================================================================
// Tool Execution & Provider Orchestration
// =========================================================================

QJsonObject AiAgentService::executeTool(const QString &toolName, const QJsonObject &rawArguments)
{
    return executeTool(toolName, rawArguments, mDefaultAccessContext);
}

QJsonObject AiAgentService::executeToolTrusted(const QString &toolName, const QJsonObject &rawArguments)
{
    if (AiPrivacyShield::isLocalPilotProfile()) {
        return executeToolInternal(
            toolName,
            rawArguments,
            AiToolExecutionContext::makeLocalPilot(
                QStringLiteral("local_pilot_trusted"), /*allowLocalExport=*/true, /*allowScheduleRead=*/true),
            /*bypassPolicyFloor=*/false);
    }
    return executeToolInternal(
        toolName,
        rawArguments,
        AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("trusted_api")),
        /*bypassPolicyFloor=*/true);
}

QJsonObject AiAgentService::executeTool(const QString &toolName,
                                         const QJsonObject &rawArguments,
                                         const AiToolExecutionContext &ctx)
{
    return executeToolInternal(toolName, rawArguments, ctx, /*bypassPolicyFloor=*/false);
}

QJsonObject AiAgentService::executeTool(const QString &toolName,
                                         const QJsonObject &rawArguments,
                                         const AiRunContext &runCtx)
{
    QString denialCode;
    QString denialReason;
    if (!runCtx.validate(&denialCode, &denialReason)) {
        AiRuntimeTelemetry::instance().recordAdmissionDecision(
            toolName, denialCode, QJsonObject{{QStringLiteral("provider_type"), QStringLiteral("not_used")}});
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("denied"), true},
            {QStringLiteral("denial_code"), denialCode},
            {QStringLiteral("run_id"), runCtx.runId},
            {QStringLiteral("channel"), runCtx.channel},
            {QStringLiteral("error"), denialReason}
        };
    }

    AiToolExecutionContext ctx = runCtx.accessContext;
    ctx.channel = runCtx.channel;
    ctx.enforceChannelAllowlist = true;

    const AiScopedRunContext scopedRun(runCtx);
    if (runCtx.runtimeProfile == AiRuntimeProfile::LocalPilot) {
        const AiScopedRuntimeProfile pilotGuard(AiRuntimeProfile::LocalPilot);
        return executeToolInternal(toolName, rawArguments, ctx, /*bypassPolicyFloor=*/false);
    }
    return executeToolInternal(toolName, rawArguments, ctx, /*bypassPolicyFloor=*/false);
}

namespace {

/// Tells the model how to correct a wrong path: which file was probably meant, or where files may be written.
void addArgumentHint(const QString &toolName, const QJsonObject &args, const AiFileBoundaryContext &limits, QJsonObject &res,
                 const QJsonObject &schema = {})
{
    if (res.value(QStringLiteral("ok")).toBool() || res.contains(QStringLiteral("hint"))) return;
    // The object with the inputs was forgotten, and the message of the tool knows nothing about its name.
    const QJsonObject properties = schema.value(QStringLiteral("properties")).toObject();
    const QString error = res.value(QStringLiteral("error")).toString();
    if (properties.contains(QStringLiteral("params")) && args.value(QStringLiteral("params")).toObject().isEmpty() &&
        error.contains(QStringLiteral("Missing required input"))) {
        res.insert(QStringLiteral("hint"), QStringLiteral("Исходные данные передаются объектом в параметре params."));
        return;
    }
    if (properties.contains(QStringLiteral("file_path")) && args.value(QStringLiteral("file_path")).toString().trimmed().isEmpty() &&
        error.trimmed().endsWith(QLatin1Char(':'))) {
        res.insert(QStringLiteral("hint"), QStringLiteral("Путь к файлу не передан. Укажите его в параметре file_path."));
        return;
    }
    if (res.value(QStringLiteral("denial_code")).toString() == QLatin1String("write_path_outside_boundary")) {
        const QString root = !limits.workspaceOutputRoot.isEmpty() ? limits.workspaceOutputRoot : limits.allowedWriteRoots.value(0);
        if (!root.isEmpty()) {
            res.insert(QStringLiteral("hint"), QStringLiteral("Файлы можно сохранять только в папку: %1").arg(QDir::toNativeSeparators(root)));
        }
        return;
    }
    QList<AiFileBoundaryPathEntry> reads, writes;
    AiFileBoundaryPolicy::extractToolPaths(toolName, args, reads, writes);
    for (const AiFileBoundaryPathEntry &r : std::as_const(reads)) {
        const QString wanted = QDir::fromNativeSeparators(r.rawPath.trimmed());
        const QFileInfo fi(wanted);
        if (wanted.isEmpty() || AiFileBoundaryPolicy::isNetworkOrUncPath(wanted) || fi.exists()) continue;
        QStringList roots = limits.allowedReadRoots;
        if (roots.isEmpty() && !limits.enforceBoundaries && fi.isAbsolute() && fi.dir().exists()) roots << fi.path();
        if (roots.isEmpty()) return;
        // The same name in another folder first, then files of the same type with the closest name.
        QStringList same;
        QList<QPair<int, QString>> similar;
        int seen = 0;
        QElapsedTimer clock;
        clock.start();
        for (const QString &dir : std::as_const(roots)) {
            AiFileBoundaryPolicy::walkTree(dir, QDir::Files | QDir::NoSymLinks, [&](const QFileInfo &f) {
                if (f.fileName().compare(fi.fileName(), Qt::CaseInsensitive) == 0) same << f.filePath();
                else if (f.suffix().compare(fi.suffix(), Qt::CaseInsensitive) == 0) {
                    similar.append({levenshteinDistance(f.completeBaseName().left(60).toLower(), fi.completeBaseName().left(60).toLower()), f.filePath()});
                }
                return ++seen < 5000 && clock.elapsed() < 1500;
            });
        }
        std::sort(same.begin(), same.end());
        std::sort(similar.begin(), similar.end());
        for (const auto &s : std::as_const(similar)) same << s.second;
        QStringList names;
        for (const QString &f : same.mid(0, 8)) names << QDir::toNativeSeparators(f);
        res.insert(QStringLiteral("hint"),
                   names.isEmpty() ? QStringLiteral("Файла «%1» нет, похожих в папке тоже нет. Список файлов даёт list_attached_folder.").arg(r.rawPath)
                                   : QStringLiteral("Файла «%1» нет. Есть похожие: %2").arg(r.rawPath, names.join(QStringLiteral("; "))));
        return;
    }
}

/// Single-count depth guard for physical tool_attempt metrics across Sink A (executeToolInternal)
/// and Sink B (executeBackgroundTool). Prevents double-counting when Sink A delegates to Sink B.
thread_local int sToolAttemptDepth = 0;

struct ScopedToolAttemptDepth
{
    bool entered = false;
    explicit ScopedToolAttemptDepth(bool track)
    {
        if (track) {
            ++sToolAttemptDepth;
            entered = true;
        }
    }
    ~ScopedToolAttemptDepth()
    {
        if (entered) --sToolAttemptDepth;
    }
};

QJsonObject toolAttemptDims(const QString &toolName)
{
    QString runnerType = QStringLiteral("agent_runner");
    QString execMode = QStringLiteral("interactive");
    if (const AiRunContext *rc = AiScopedRunContext::current()) {
        if (rc->channel.contains(QLatin1String("eval"), Qt::CaseInsensitive) ||
            rc->channel.contains(QLatin1String("replay"), Qt::CaseInsensitive)) {
            execMode = QStringLiteral("replay");
        } else if (rc->channel.contains(QLatin1String("cli"), Qt::CaseInsensitive)) {
            runnerType = QStringLiteral("cli_check");
            execMode = QStringLiteral("headless");
        } else if (rc->channel.contains(QLatin1String("batch"), Qt::CaseInsensitive)) {
            execMode = QStringLiteral("batch");
        }
    }
    return QJsonObject{
        {QStringLiteral("tool_name"), toolName},
        {QStringLiteral("runner_type"), runnerType},
        {QStringLiteral("execution_mode"), execMode},
        {QStringLiteral("provider_type"), QStringLiteral("not_used")}
    };
}

void recordLeafToolOutcome(const QString &toolName, const QJsonObject &res, qint64 elapsedMs)
{
    if (res.value(QStringLiteral("denied")).toBool(false)) {
        const QString dc = res.value(QStringLiteral("denial_code")).toString();
        AiRuntimeTelemetry::instance().recordAdmissionDecision(toolName, dc, toolAttemptDims(toolName));
        return;
    }
    const QString errCode = res.value(QStringLiteral("denial_code")).toString(
        res.value(QStringLiteral("error_code")).toString()).trimmed().toLower();
    const bool isCancelled =
        res.value(QStringLiteral("cancelled")).toBool(false) ||
        AiToolCancellation::isCancelled() ||
        errCode == QLatin1String("cancelled") ||
        errCode == QLatin1String("canceled") ||
        errCode == QLatin1String("aborted") ||
        errCode == QLatin1String("user_cancelled") ||
        errCode == QLatin1String("tool_cancelled");
    const QString outcome = isCancelled
        ? QStringLiteral("cancelled")
        : (res.value(QStringLiteral("ok")).toBool(false)
               ? QStringLiteral("succeeded")
               : QStringLiteral("technical_failed"));
    AiRuntimeTelemetry::instance().recordMetricsDelta(
        QStringLiteral("tool_attempt"), outcome, qMax<qint64>(0, elapsedMs), toolAttemptDims(toolName));
}

} // namespace

QJsonObject AiAgentService::executeToolInternal(const QString &toolName,
                                                 const QJsonObject &rawArguments,
                                                 const AiToolExecutionContext &ctx,
                                                 bool bypassPolicyFloor)
{
    auto silentGuard = AiHostRegistry::host()->createSilentLogGuard();
    const AiToolAccessDecision dec = bypassPolicyFloor
        ? AiToolAccessPolicy::evaluate(toolName, rawArguments, ctx, toolDefinitions())
        : evaluateToolAccess(toolName, rawArguments, ctx);
    if (!dec.allowed) {
        AiRuntimeTelemetry::instance().recordAdmissionDecision(
            toolName, dec.denialCode, toolAttemptDims(toolName));
        QJsonObject denied = AiToolAccessPolicy::makeDeniedResponse(dec);
        addArgumentHint(toolName, dec.normalizedArgs, ctx.fileBoundary, denied);
        return denied;
    }
    const QJsonObject &arguments = dec.effectiveArgs;
    const AiDwgBoundaryScope drawingLimits(arguments);
    QJsonObject effSchema;
    {
        for (const QJsonValue &dv : toolDefinitions()) {
            const QJsonObject dObj = dv.toObject();
            if (dObj.value(QStringLiteral("name")).toString() == toolName) {
                effSchema = dObj.value(QStringLiteral("inputSchema")).toObject();
                break;
            }
        }
        if (!effSchema.isEmpty()) {
            const AiUnknownArgsValidation uCheck = validateTopLevelArguments(toolName, arguments, effSchema);
            if (!uCheck.ok) {
                AiRuntimeTelemetry::instance().recordAdmissionDecision(
                    toolName, QStringLiteral("unknown_argument"), toolAttemptDims(toolName));
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("denial_code"), QStringLiteral("unknown_argument")},
                    {QStringLiteral("unknown_arguments"), QJsonArray::fromStringList(uCheck.unknownKeys)},
                    {QStringLiteral("suggestions"), uCheck.suggestions},
                    {QStringLiteral("error"), uCheck.error}
                };
            }
        }
    }

    auto dispatch = [&]() -> QJsonObject {
        if (toolName == QLatin1String("enable_tool_group") || toolName == QLatin1String("request_tool_group")) {
            const QJsonArray reqGroups = arguments.value("groups").toArray();
            const QStringList validAll = allToolGroupIds();
            QJsonArray activated;
            QJsonArray unknown;
            QJsonObject groupTools;
            const QHash<QString, QSet<QString>> gmap = mergedToolGroupsMap(activeToolProviders());
            for (const QJsonValue &gv : reqGroups) {
                const QString g = gv.toString().trimmed().toLower();
                if (gmap.contains(g)) {
                    activated.append(g);
                    QStringList tlist = gmap.value(g).values();
                    tlist.sort();
                    groupTools.insert(g, QJsonArray::fromStringList(tlist));
                } else if (!g.isEmpty()) {
                    unknown.append(g);
                }
            }
            if (activated.isEmpty()) {
                return makeError(QStringLiteral("Не указана ни одна валидная группа инструментов. Доступные группы: %1.")
                                     .arg(validAll.join(QStringLiteral(", "))));
            }
            QJsonObject out{
                {"activated_groups", activated},
                {"loaded_tools", groupTools},
                {"note", QStringLiteral("Инструменты указанных групп активированы и доступны на следующем шаге.")}
            };
            if (!unknown.isEmpty()) out.insert("unknown_groups", unknown);
            return makeOk(out);
        }

        // Check registered host / plugin tool providers first (allows host overrides like get_context / parse_expertise_remarks)
        const QList<IAiToolProvider *> providers = activeToolProviders();
        for (IAiToolProvider *p : providers) {
            if (p && p->handlesTool(toolName)) {
                return p->executeTool(toolName, arguments);
            }
        }

        // Built-in universal AiCore tools
        if (toolName == QLatin1String("get_context")) return toolGetContext(arguments);
        if (toolName == QLatin1String("get_domain_guide")) return toolGetDomainGuide(arguments);
        if (toolName == QLatin1String("read_spilled_tool_output")
            || (toolName == QLatin1String("read_document_content")
                && arguments.contains(QStringLiteral("spill_id")))) {
            return execReadSpilledToolOutput(arguments);
        }
        if (toolName == QLatin1String("delegate_engineering_task")) {
            return makeError(QStringLiteral(
                "Инструмент delegate_engineering_task должен исполняться через AiAgentRunner с активным транспортом модели."));
        }
        if (toolName == QLatin1String("parse_expertise_remarks")) return AiCadOfficeEngine::parseExpertiseRemarks(arguments);
        if (toolName == QLatin1String("build_expertise_response_docx")) return AiCadOfficeEngine::buildExpertiseResponseDocx(arguments);
        if (toolName == QLatin1String("web_search")) return AiWebTools::webSearch(arguments);
        if (toolName == QLatin1String("search_web_images")) return AiWebTools::searchImages(arguments);
        if (toolName == QLatin1String("fetch_web_page")) return AiWebTools::fetchWebPage(arguments);
        if (toolName == QLatin1String("solve_engineering_notebook")) {
            QJsonObject nbArgs = arguments;
            nbArgs.insert(QStringLiteral("mode"), QStringLiteral("notebook"));
            return AiEngineeringTools::engineeringCalc(nbArgs);
        }
        if (toolName == QLatin1String("run_engineering_calc")) return execRunEngineeringCalcTool(arguments);
        if (toolName == QLatin1String("verify_mep_graph")) return AiBimEngine::verifyMepGraph(arguments);
        if (toolName == QLatin1String("link_cross_source_revisions")) return AiBimEngine::linkCrossSourceRevisions(arguments);
        if (toolName == QLatin1String("engineering_calc")) {
            const QString mode = arguments.value(QStringLiteral("mode")).toString().trimmed().toLower();
            const QString formula = arguments.value(QStringLiteral("formula")).toString().trimmed().toLower();
            const QString procedure = arguments.value(QStringLiteral("procedure")).toString().trimmed().toLower();
            if (mode == QLatin1String("registry")
                || mode == QLatin1String("list_procedures")
                || !procedure.isEmpty()
                || isOrch01RegistryProcedureName(formula)) {
                return execRunEngineeringCalcTool(arguments);
            }
            return AiEngineeringTools::engineeringCalc(arguments);
        }
        if (toolName == QLatin1String("audit_normative_references") ||
            toolName == QLatin1String("compare_document_versions") ||
            toolName == QLatin1String("merge_pdf_files") ||
            toolName == QLatin1String("audit_ifc_model") ||
            toolName == QLatin1String("extract_ifc_boq") ||
            toolName == QLatin1String("diff_ifc_models") ||
            toolName == QLatin1String("detect_ifc_clashes") ||
            toolName == QLatin1String("build_ifc_from_twin") ||
            toolName == QLatin1String("slice_ifc_to_dwg") ||
            toolName == QLatin1String("render_ifc_views") ||
            toolName == QLatin1String("inspect_step_iges") ||
            toolName == QLatin1String("build_cad_3d") ||
            toolName == QLatin1String("edit_word_document") ||
            toolName == QLatin1String("review_word_document") ||
            toolName == QLatin1String("convert_to_pdf") ||
            toolName == QLatin1String("merge_word_documents") ||
            toolName == QLatin1String("inspect_excel_structure") ||
            toolName == QLatin1String("audit_excel_formulas") ||
            toolName == QLatin1String("build_excel_pro") ||
            toolName == QLatin1String("merge_excel_specs") ||
            toolName == QLatin1String("generate_iul_docx") ||
            toolName == QLatin1String("assemble_expertise_booklet") ||
            toolName == QLatin1String("audit_project_consistency") ||
            toolName == QLatin1String("build_revision_change_register") ||
            toolName == QLatin1String("build_dwg_drawing") ||
            toolName == QLatin1String("build_dwg_from_twin") ||
            toolName == QLatin1String("build_project_package_from_twin") ||
            toolName == QLatin1String("project_2d_elevations_and_sections") ||
            toolName == QLatin1String("extract_twin_from_dwg") ||
            toolName == QLatin1String("propagate_project_changes") ||
            toolName == QLatin1String("modify_dwg_geometry") ||
            toolName == QLatin1String("manage_dwg_layer_state") ||
            toolName == QLatin1String("run_autocad_script") ||
            toolName == QLatin1String("manage_dwg_plot_style") ||
            toolName == QLatin1String("package_dwg_etransmit") ||
            toolName == QLatin1String("manage_dwg_tables") ||
            toolName == QLatin1String("extract_dwg_data") ||
            toolName == QLatin1String("wblock_export_dwg") ||
            toolName == QLatin1String("inspect_cad_pattern") ||
            toolName == QLatin1String("diff_dwg_drawings") ||
            toolName == QLatin1String("convert_cad_bim") ||
            toolName == QLatin1String("coordinate_project_drawings") ||
            toolName == QLatin1String("analyze_mep_network") ||
            toolName == QLatin1String("publish_dwg_album") ||
            toolName == QLatin1String("extract_dwg_boq") ||
            toolName == QLatin1String("build_gost_docx")) {
            AiBackgroundToolTask task;
            QString err;
            AiToolAccessDecision prepDec;
            if (bypassPolicyFloor) {
                task.toolName = toolName;
                task.originalArgs = dec.normalizedArgs;
                task.workerArgs = dec.effectiveArgs;
                for (IAiToolProvider *p : providers) {
                    if (p && p->isHeavyBackgroundTool(toolName)) {
                        task.ownerProviderId = p->providerId();
                        if (!p->prepareBackgroundTool(toolName, task.workerArgs, task, &err)) {
                            return makeError(err);
                        }
                        return finalizeBackgroundTool(task, executeBackgroundTool(toolName, task.workerArgs));
                    }
                }
                for (IAiToolProvider *p : providers) {
                    if (p && !p->preprocessUniversalBackgroundTool(toolName, task.workerArgs, task, &err)) {
                        return makeError(err);
                    }
                }
                if (task.workerArgs.value(QStringLiteral("_no_db_upload")).toBool(false)) {
                    task.needsPostUpload = false;
                }
            } else if (!prepareBackgroundTool(toolName, rawArguments, ctx, task, &err, &prepDec)) {
                return !prepDec.allowed && !prepDec.denialCode.isEmpty()
                    ? AiToolAccessPolicy::makeDeniedResponse(prepDec)
                    : makeError(err);
            }
            return finalizeBackgroundTool(task, executeBackgroundTool(toolName, task.workerArgs));
        }
        if (toolName == QLatin1String("inspect_pdf_booklet")) return AiCadOfficeEngine::inspectPdfBooklet(arguments);
        if (toolName == QLatin1String("read_document_content")) return execReadDocumentContentRouting(arguments);
        if (toolName == QLatin1String("inspect_document_images")) return AiCadOfficeEngine::inspectDocumentImages(arguments);
        if (toolName == QLatin1String("inspect_word_structure")) return AiWordProEngine::inspectWordStructure(arguments);
        if (toolName == QLatin1String("generate_word_redline")) return execGenerateWordRedlineTool(arguments);
        if (toolName == QLatin1String("recalculate_excel_formulas")) return execRecalculateExcelFormulasTool(arguments);
        if (toolName == QLatin1String("read_pdf_pages")) return execReadPdfPagesTool(arguments);
        if (toolName == QLatin1String("assemble_volume_release")) return execAssembleVolumeReleaseTool(arguments);
        if (toolName == QLatin1String("inspect_project_twin")) return execInspectProjectTwinTool(arguments);
        if (toolName == QLatin1String("validate_project_twin")) return execValidateProjectTwinTool(arguments);
        if (toolName == QLatin1String("save_project_twin")) return execSaveProjectTwinTool(arguments);
        if (toolName == QLatin1String("apply_twin_patch")) return execApplyTwinPatchTool(arguments);
        if (toolName == QLatin1String("route_3d_connections")) return execRoute3dConnectionsTool(arguments);
        if (toolName == QLatin1String("diff_project_twin")) return execDiffProjectTwinTool(arguments);
        if (toolName == QLatin1String("check_project_sync")) return execCheckProjectSyncTool(arguments);
        if (toolName == QLatin1String("plan_project_team")) return buildProjectTeamPlanJson(arguments);
        if (toolName == QLatin1String("edit_excel_document")) return AiCadOfficeEngine::editExcelDocument(arguments);
        if (toolName == QLatin1String("inspect_dwg")) return AiDwgEngine::inspectDwg(arguments);
        if (toolName == QLatin1String("audit_dwg")) return AiDwgEngine::auditDwg(arguments);
        if (toolName == QLatin1String("render_dwg_preview")) return AiDwgEngine::renderDwgPreview(arguments);
        if (toolName == QLatin1String("render_dwg_region")) return AiDwgEngine::renderDwgRegion(arguments);
        if (toolName == QLatin1String("query_dwg_spatial")) return AiDwgEngine::queryDwgSpatial(arguments);
        if (toolName == QLatin1String("edit_dwg_attributes")) return AiDwgEngine::editDwgAttributes(arguments);
        if (toolName == QLatin1String("replace_dwg_text")) return AiDwgEngine::replaceDwgText(arguments);
        if (toolName == QLatin1String("fix_dwg_layers")) return AiDwgEngine::fixDwgLayers(arguments);
        if (toolName == QLatin1String("audit_purge_dwg")) return AiDwgEngine::auditPurgeDwg(arguments);
        if (toolName == QLatin1String("ask_user_options")) return toolAskUserOptions(arguments);
        if (toolName == QLatin1String("manage_schedule")) return toolManageSchedule(arguments);
        if (toolName == QLatin1String("list_attached_folder")) return toolListAttachedFolder(arguments);
        if (toolName == QLatin1String("query_project_graph")) return execQueryProjectGraphTool(arguments, ctx);
        if (toolName == QLatin1String("search_workspace_files")) return execSearchWorkspaceFilesTool(arguments, ctx);
        if (toolName == QLatin1String("manage_project_knowledge")) return execManageProjectKnowledgeTool(arguments, ctx);
        if (toolName == QLatin1String("write_workspace_file")) return toolWriteWorkspaceFile(arguments, ctx);

        return AiToolAccessPolicy::makeDeniedResponse(dec);
    };

    const bool trackSinkA = (sToolAttemptDepth == 0);
    QElapsedTimer attemptTimer;
    if (trackSinkA) attemptTimer.start();
    QJsonObject res;
    {
        const ScopedToolAttemptDepth depthGuard(trackSinkA);
        res = dispatch();
    }
    if (trackSinkA) {
        recordLeafToolOutcome(toolName, res, attemptTimer.elapsed());
    }
    if (!res.value("ok").toBool() && silentGuard && silentGuard->hasErrors()) {
        res.insert("error", silentGuard->appendToError(res.value("error").toString()));
    }
    addArgumentHint(toolName, arguments, ctx.fileBoundary, res, effSchema);
    // A refusal stays a refusal: the advisor would list the names of files the chat may not see.
    if (!res.value(QStringLiteral("denied")).toBool()) {
        QString wsDir = arguments.value(QStringLiteral("project_dir")).toString().trimmed();
        if (wsDir.isEmpty()) {
            const QString fp = arguments.value(QStringLiteral("file_path")).toString().trimmed();
            if (!fp.isEmpty()) wsDir = QFileInfo(fp).absolutePath();
        }
        if (wsDir.isEmpty() && !ctx.trustedAllowedFolders.isEmpty()) {
            wsDir = ctx.trustedAllowedFolders.first();
        }
        QString graphDb = arguments.value(QStringLiteral("graph_db_path")).toString().trimmed();
        if (graphDb.isEmpty() && !wsDir.isEmpty()) {
            const QString localDb = AiProjectSemanticGraph::defaultDbPathForProjectRoot(wsDir);
            if (QFileInfo::exists(localDb)) {
                graphDb = localDb;
            } else {
                const QString hash = QString::fromLatin1(
                    QCryptographicHash::hash(AiProjectSemanticGraph::canonicalDocKeyForFile(wsDir).toUtf8(),
                                             QCryptographicHash::Sha1).toHex().left(16));
                QString baseTmp = AiHostRegistry::host() ? AiHostRegistry::host()->tempDataDir().trimmed() : QString();
                if (baseTmp.isEmpty()) baseTmp = QDir::tempPath();
                const QString cachedDb = QDir(QDir(baseTmp).filePath(QStringLiteral("aicore_project_graph_cache")))
                                             .filePath(QStringLiteral("graph_%1.sqlite").arg(hash));
                if (QFileInfo::exists(cachedDb)) graphDb = cachedDb;
            }
        }
        if (!ctx.trustedAllowedFolders.isEmpty() && !isDirInsideAllowedRoots(wsDir, ctx.trustedAllowedFolders)) wsDir.clear();
        if (!graphDb.isEmpty() && !isDatabasePathAllowed(graphDb, ctx)) graphDb.clear();
        res = AiAciRecoveryAdvisor::enrichToolResultIfNeeded(toolName, arguments, res, wsDir, graphDb);
    }
    return res;
}

bool AiAgentService::isHeavyBackgroundTool(const QString &toolName)
{
    if (universalHeavyBackgroundTools().contains(toolName)) {
        return true;
    }
    for (IAiToolProvider *p : AiHostRegistry::globalToolProviders()) {
        if (p && p->isHeavyBackgroundTool(toolName)) {
            return true;
        }
    }
    return false;
}

bool AiAgentService::prepareBackgroundTool(const QString &toolName,
                                           const QJsonObject &rawArguments,
                                           AiBackgroundToolTask &taskOut,
                                           QString *errOut)
{
    return prepareBackgroundTool(toolName, rawArguments, mDefaultAccessContext, taskOut, errOut, nullptr);
}

bool AiAgentService::prepareBackgroundTool(const QString &toolName,
                                           const QJsonObject &rawArguments,
                                           const AiToolExecutionContext &ctx,
                                           AiBackgroundToolTask &taskOut,
                                           QString *errOut,
                                           AiToolAccessDecision *decisionOut)
{
    auto silentGuard = AiHostRegistry::host()->createSilentLogGuard();
    const AiToolAccessDecision dec = evaluateToolAccess(toolName, rawArguments, ctx);
    if (decisionOut) {
        *decisionOut = dec;
    }

    taskOut = AiBackgroundToolTask{};
    taskOut.toolName = toolName;
    taskOut.originalArgs = dec.normalizedArgs;
    taskOut.workerArgs = dec.effectiveArgs;
    if (const AiRunContext *curRun = AiScopedRunContext::current()) {
        taskOut.runId = curRun->runId;
        taskOut.runChannel = curRun->channel;
        taskOut.cancelToken = curRun->cancelToken;
    }

    if (!dec.allowed) {
        if (errOut) {
            *errOut = dec.denialReason;
        }
        return false;
    }
    if (AiToolCancellation::isCancelled()) {
        if (errOut) {
            *errOut = QStringLiteral("Операция отменена во время подготовки.");
        }
        return false;
    }

    const QJsonObject &arguments = dec.effectiveArgs;
    const QList<IAiToolProvider *> providers = activeToolProviders();

    // 1. Provider-owned heavy background tool (e.g. index_project_archive / search_archive_content)
    for (IAiToolProvider *p : providers) {
        if (p && p->isHeavyBackgroundTool(toolName)) {
            taskOut.ownerProviderId = p->providerId();
            const bool ok = p->prepareBackgroundTool(toolName, arguments, taskOut, errOut);
            if (!ok && errOut && silentGuard && silentGuard->hasErrors()) {
                *errOut = silentGuard->appendToError(*errOut);
            }
            return ok;
        }
    }

    // 2. Universal heavy background tool: allow providers to pre-process host document IDs / XRefs on caller thread
    bool ok = true;
    for (IAiToolProvider *p : providers) {
        if (!p) continue;
        if (!p->preprocessUniversalBackgroundTool(toolName, arguments, taskOut, errOut)) {
            ok = false;
            break;
        }
    }

    if (ok && arguments.value(QStringLiteral("_no_db_upload")).toBool(false)) {
        taskOut.needsPostUpload = false;
        taskOut.workerArgs.insert(QStringLiteral("_no_db_upload"), true);
    }
    if (!ok && errOut && silentGuard && silentGuard->hasErrors()) {
        *errOut = silentGuard->appendToError(*errOut);
    }
    return ok;
}

bool AiAgentService::prepareBackgroundTool(const QString &toolName,
                                           const QJsonObject &arguments,
                                           const AiRunContext &runCtx,
                                           AiBackgroundToolTask &taskOut,
                                           QString *errOut,
                                           AiToolAccessDecision *decisionOut)
{
    taskOut = AiBackgroundToolTask{};
    taskOut.toolName = toolName;
    taskOut.runId = runCtx.runId;
    taskOut.runChannel = runCtx.channel;
    taskOut.cancelToken = runCtx.cancelToken;

    QString denialCode;
    QString denialReason;
    if (!runCtx.validate(&denialCode, &denialReason)) {
        if (decisionOut) {
            AiToolAccessDecision d;
            d.allowed = false;
            d.toolName = toolName;
            d.denialCode = denialCode;
            d.denialReason = denialReason;
            d.accessModeName = AiToolAccessPolicy::accessModeName(runCtx.accessContext.mode);
            *decisionOut = d;
        }
        if (errOut) {
            *errOut = denialReason;
        }
        return false;
    }

    AiToolExecutionContext ctx = runCtx.accessContext;
    ctx.channel = runCtx.channel;
    ctx.enforceChannelAllowlist = true;

    const AiScopedRunContext scopedRun(runCtx);
    const bool ok = (runCtx.runtimeProfile == AiRuntimeProfile::LocalPilot)
        ? [&]() {
              const AiScopedRuntimeProfile pilotGuard(AiRuntimeProfile::LocalPilot);
              return prepareBackgroundTool(toolName, arguments, ctx, taskOut, errOut, decisionOut);
          }()
        : prepareBackgroundTool(toolName, arguments, ctx, taskOut, errOut, decisionOut);

    taskOut.runId = runCtx.runId;
    taskOut.runChannel = runCtx.channel;
    taskOut.cancelToken = runCtx.cancelToken;
    return ok;
}

QJsonObject AiAgentService::executeBackgroundTool(const QString &toolName, const QJsonObject &workerArgs)
{
    const bool trackSinkB = (sToolAttemptDepth == 0);
    QElapsedTimer bgTimer;
    if (trackSinkB) bgTimer.start();
    const ScopedToolAttemptDepth depthGuard(trackSinkB);
    auto finishBg = [&](const QJsonObject &res) -> QJsonObject {
        if (trackSinkB) {
            recordLeafToolOutcome(toolName, res, bgTimer.elapsed());
        }
        return res;
    };
    auto execBg = [&]() -> QJsonObject {
    const AiDwgBoundaryScope drawingLimits(workerArgs);
    for (IAiToolProvider *p : AiHostRegistry::globalToolProviders()) {
        if (p && p->isHeavyBackgroundTool(toolName)) {
            return p->executeBackgroundTool(toolName, workerArgs);
        }
    }

    if (toolName == QStringLiteral("read_document_content")) return execReadDocumentContentRouting(workerArgs);
    if (toolName == QStringLiteral("inspect_document_images")) return AiCadOfficeEngine::inspectDocumentImages(workerArgs);
    if (toolName == QStringLiteral("edit_word_document")) return AiCadOfficeEngine::editWordDocument(workerArgs);
    if (toolName == QStringLiteral("edit_excel_document")) return AiCadOfficeEngine::editExcelDocument(workerArgs);
    if (toolName == QStringLiteral("build_dwg_drawing")) return AiDwgEngine::buildDwgDrawing(workerArgs);
    if (toolName == QStringLiteral("build_dwg_from_twin")) return execBuildDwgFromTwinTool(workerArgs);
    if (toolName == QStringLiteral("build_project_package_from_twin")) return execBuildProjectPackageFromTwinTool(workerArgs);
    if (toolName == QStringLiteral("project_2d_elevations_and_sections")) return execProjectElevationsAndSectionsTool(workerArgs);
    if (toolName == QStringLiteral("extract_twin_from_dwg")) return execExtractTwinFromDwgTool(workerArgs);
    if (toolName == QStringLiteral("propagate_project_changes")) return execPropagateProjectChangesTool(workerArgs);
    if (toolName == QStringLiteral("modify_dwg_geometry")) return AiDwgEngine::modifyDwgGeometry(workerArgs);
    if (toolName == QStringLiteral("manage_dwg_layer_state")) return AiDwgEngine::manageDwgLayerState(workerArgs);
    if (toolName == QStringLiteral("run_autocad_script")) return AiDwgEngine::runAutocadScript(workerArgs);
    if (toolName == QStringLiteral("manage_dwg_plot_style")) return AiDwgEngine::manageDwgPlotStyle(workerArgs);
    if (toolName == QStringLiteral("package_dwg_etransmit")) return AiDwgEngine::packageDwgEtransmit(workerArgs);
    if (toolName == QStringLiteral("manage_dwg_tables")) return AiDwgEngine::manageDwgTables(workerArgs);
    if (toolName == QStringLiteral("extract_dwg_data")) return AiDwgEngine::extractDwgData(workerArgs);
    if (toolName == QStringLiteral("wblock_export_dwg")) return AiDwgEngine::exportDwgWblock(workerArgs);
    if (toolName == QStringLiteral("inspect_cad_pattern")) return AiDwgEngine::inspectCadPattern(workerArgs);
    if (toolName == QStringLiteral("inspect_dwg")) return AiDwgEngine::inspectDwg(workerArgs);
    if (toolName == QStringLiteral("audit_dwg")) return AiDwgEngine::auditDwg(workerArgs);
    if (toolName == QStringLiteral("render_dwg_preview")) return AiDwgEngine::renderDwgPreview(workerArgs);
    if (toolName == QStringLiteral("render_dwg_region")) return AiDwgEngine::renderDwgRegion(workerArgs);
    if (toolName == QStringLiteral("query_dwg_spatial")) return AiDwgEngine::queryDwgSpatial(workerArgs);
    if (toolName == QStringLiteral("diff_dwg_drawings")) return AiDwgEngine::diffDwgDrawings(workerArgs);
    if (toolName == QStringLiteral("convert_cad_bim")) return AiDwgEngine::convertCadBim(workerArgs);
    if (toolName == QStringLiteral("coordinate_project_drawings")) return AiDwgEngine::coordinateDwgDrawings(workerArgs);
    if (toolName == QStringLiteral("analyze_mep_network")) return AiDwgEngine::analyzeMepNetwork(workerArgs);
    if (toolName == QStringLiteral("publish_dwg_album")) return AiDwgEngine::publishDwgAlbum(workerArgs);
    if (toolName == QStringLiteral("extract_dwg_boq")) return AiDwgEngine::extractDwgBoq(workerArgs);
    if (toolName == QStringLiteral("edit_dwg_attributes")) return AiDwgEngine::editDwgAttributes(workerArgs);
    if (toolName == QStringLiteral("replace_dwg_text")) return AiDwgEngine::replaceDwgText(workerArgs);
    if (toolName == QStringLiteral("fix_dwg_layers")) return AiDwgEngine::fixDwgLayers(workerArgs);
    if (toolName == QStringLiteral("audit_purge_dwg")) return AiDwgEngine::auditPurgeDwg(workerArgs);
    if (toolName == QStringLiteral("build_gost_docx")) return AiCadOfficeEngine::buildGostDocx(workerArgs);
    if (toolName == QStringLiteral("parse_expertise_remarks")) return AiCadOfficeEngine::parseExpertiseRemarks(workerArgs);
    if (toolName == QStringLiteral("build_expertise_response_docx")) return AiCadOfficeEngine::buildExpertiseResponseDocx(workerArgs);
    if (toolName == QStringLiteral("web_search")) return AiWebTools::webSearch(workerArgs);
    if (toolName == QStringLiteral("search_web_images")) return AiWebTools::searchImages(workerArgs);
    if (toolName == QStringLiteral("fetch_web_page")) return AiWebTools::fetchWebPage(workerArgs);
    if (toolName == QStringLiteral("audit_normative_references")) return AiEngineeringTools::auditNormativeReferences(workerArgs);
    if (toolName == QStringLiteral("compare_document_versions")) return AiEngineeringTools::compareDocumentVersions(workerArgs);
    if (toolName == QStringLiteral("inspect_pdf_booklet")) return AiCadOfficeEngine::inspectPdfBooklet(workerArgs);
    if (toolName == QStringLiteral("read_pdf_pages")) return execReadPdfPagesTool(workerArgs);
    if (toolName == QStringLiteral("merge_pdf_files")) return AiCadOfficeEngine::mergePdfFiles(workerArgs);
    if (toolName == QStringLiteral("inspect_word_structure")) return AiWordProEngine::inspectWordStructure(workerArgs);
    if (toolName == QStringLiteral("review_word_document")) return AiWordProEngine::reviewWordDocument(workerArgs);
    if (toolName == QStringLiteral("generate_word_redline")) return execGenerateWordRedlineTool(workerArgs);
    if (toolName == QStringLiteral("convert_to_pdf")) return AiCadOfficeEngine::convertToPdf(workerArgs);
    if (toolName == QStringLiteral("merge_word_documents")) return AiWordProEngine::mergeWordDocuments(workerArgs);
    if (toolName == QStringLiteral("inspect_excel_structure")) return AiExcelProEngine::inspectExcelStructure(workerArgs);
    if (toolName == QStringLiteral("audit_excel_formulas")) return AiExcelProEngine::auditExcelFormulas(workerArgs);
    if (toolName == QStringLiteral("recalculate_excel_formulas")) return execRecalculateExcelFormulasTool(workerArgs);
    if (toolName == QStringLiteral("build_excel_pro")) return AiExcelProEngine::buildExcelPro(workerArgs);
    if (toolName == QStringLiteral("merge_excel_specs")) return AiExcelProEngine::mergeExcelSpecs(workerArgs);
    if (toolName == QStringLiteral("generate_iul_docx")) return AiDeliverableEngine::generateIulDocx(workerArgs);
    if (toolName == QStringLiteral("assemble_expertise_booklet")) return AiDeliverableEngine::assembleExpertiseBooklet(workerArgs);
    if (toolName == QStringLiteral("assemble_volume_release")) return execAssembleVolumeReleaseTool(workerArgs);
    if (toolName == QStringLiteral("audit_project_consistency")) return AiDeliverableEngine::auditCrossDocumentConsistency(workerArgs);
    if (toolName == QStringLiteral("build_revision_change_register")) return execBuildRevisionChangeRegisterTool(workerArgs);
    if (toolName == QStringLiteral("inspect_project_twin")) return execInspectProjectTwinTool(workerArgs);
    if (toolName == QStringLiteral("validate_project_twin")) return execValidateProjectTwinTool(workerArgs);
    if (toolName == QStringLiteral("diff_project_twin")) return execDiffProjectTwinTool(workerArgs);
    if (toolName == QStringLiteral("check_project_sync")) return execCheckProjectSyncTool(workerArgs);
    if (toolName == QStringLiteral("audit_ifc_model")) return AiBimEngine::auditIfcModel(workerArgs);
    if (toolName == QStringLiteral("extract_ifc_boq")) return AiBimEngine::extractIfcBoq(workerArgs);
    if (toolName == QStringLiteral("diff_ifc_models")) return AiBimEngine::diffIfcModels(workerArgs);
    if (toolName == QStringLiteral("detect_ifc_clashes")) return AiBimEngine::detectIfcClashes(workerArgs);
    if (toolName == QStringLiteral("build_ifc_from_twin")) return AiBimEngine::buildIfcFromTwin(workerArgs);
    if (toolName == QStringLiteral("slice_ifc_to_dwg")) return AiBimEngine::sliceIfcToDwg(workerArgs);
    if (toolName == QStringLiteral("render_ifc_views")) return AiBimEngine::renderIfcViews(workerArgs);
    if (toolName == QStringLiteral("inspect_step_iges")) return AiCadOfficeEngine::inspectOrConvertStepIges(workerArgs);
    if (toolName == QStringLiteral("build_cad_3d")) return AiCadOfficeEngine::buildCad3d(workerArgs);
    return makeError(QStringLiteral("Tool '%1' is not supported in background worker.").arg(toolName));
    };
    return finishBg(execBg());
}

QJsonObject AiAgentService::executeBackgroundTool(const QString &toolName,
                                                   const QJsonObject &workerArgs,
                                                   const AiRunContext &runCtx)
{
    QString denialCode;
    QString denialReason;
    if (!runCtx.validate(&denialCode, &denialReason)) {
        AiRuntimeTelemetry::instance().recordAdmissionDecision(
            toolName, denialCode, QJsonObject{{QStringLiteral("provider_type"), QStringLiteral("not_used")}});
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("denied"), true},
            {QStringLiteral("denial_code"), denialCode},
            {QStringLiteral("run_id"), runCtx.runId},
            {QStringLiteral("channel"), runCtx.channel},
            {QStringLiteral("error"), denialReason}
        };
    }
    const AiScopedRunContext scopedRun(runCtx);
    if (runCtx.runtimeProfile == AiRuntimeProfile::LocalPilot) {
        const AiScopedRuntimeProfile pilotGuard(AiRuntimeProfile::LocalPilot);
        return executeBackgroundTool(toolName, workerArgs);
    }
    return executeBackgroundTool(toolName, workerArgs);
}

QJsonObject AiAgentService::finalizeBackgroundTool(const AiBackgroundToolTask &task, const QJsonObject &workerResult)
{
    auto silentGuard = AiHostRegistry::host()->createSilentLogGuard();
    for (const QString &tmp : task.tempFilesToCleanup) {
        if (!tmp.isEmpty() && QFileInfo::exists(tmp)) {
            QFile::remove(tmp);
        }
    }

    QJsonObject finalRes = workerResult;
    if (!finalRes.value("ok").toBool()) {
        if (silentGuard && silentGuard->hasErrors()) {
            finalRes.insert("error", silentGuard->appendToError(finalRes.value("error").toString()));
        }
        QString wsDir = task.originalArgs.value(QStringLiteral("project_dir")).toString().trimmed();
        if (wsDir.isEmpty()) {
            const QString fp = task.originalArgs.value(QStringLiteral("file_path")).toString().trimmed();
            if (!fp.isEmpty()) wsDir = QFileInfo(fp).absolutePath();
        }
        QString graphDb = task.originalArgs.value(QStringLiteral("graph_db_path")).toString().trimmed();
        if (graphDb.isEmpty() && !wsDir.isEmpty()) {
            const QString localDb = AiProjectSemanticGraph::defaultDbPathForProjectRoot(wsDir);
            if (QFileInfo::exists(localDb)) {
                graphDb = localDb;
            } else {
                const QString hash = QString::fromLatin1(
                    QCryptographicHash::hash(AiProjectSemanticGraph::canonicalDocKeyForFile(wsDir).toUtf8(),
                                             QCryptographicHash::Sha1).toHex().left(16));
                QString baseTmp = AiHostRegistry::host() ? AiHostRegistry::host()->tempDataDir().trimmed() : QString();
                if (baseTmp.isEmpty()) baseTmp = QDir::tempPath();
                const QString cachedDb = QDir(QDir(baseTmp).filePath(QStringLiteral("aicore_project_graph_cache")))
                                             .filePath(QStringLiteral("graph_%1.sqlite").arg(hash));
                if (QFileInfo::exists(cachedDb)) graphDb = cachedDb;
            }
        }
        finalRes = AiAciRecoveryAdvisor::enrichToolResultIfNeeded(task.toolName, task.originalArgs, finalRes, wsDir, graphDb);
        return finalRes;
    }

    if (!task.postMergeFields.isEmpty()) {
        QJsonObject rObj = finalRes.value("result").toObject();
        for (auto it = task.postMergeFields.constBegin(); it != task.postMergeFields.constEnd(); ++it) {
            if (!rObj.contains(it.key())) {
                rObj.insert(it.key(), it.value());
            }
        }
        finalRes.insert("result", rObj);
    }

    const QList<IAiToolProvider *> providers = activeToolProviders();
    if (!task.ownerProviderId.isEmpty()) {
        for (IAiToolProvider *p : providers) {
            if (p && p->providerId() == task.ownerProviderId) {
                finalRes = p->finalizeBackgroundTool(task, finalRes);
                break;
            }
        }
        return finalRes;
    }

    for (IAiToolProvider *p : providers) {
        if (p) {
            finalRes = p->postprocessUniversalBackgroundTool(task, finalRes);
        }
    }
    return finalRes;
}

bool AiAgentService::isAsyncDbReadTool(const QString &toolName)
{
    for (IAiToolProvider *p : AiHostRegistry::globalToolProviders()) {
        if (p && p->isAsyncDbReadTool(toolName)) {
            return true;
        }
    }
    return false;
}

QJsonObject AiAgentService::prepareAsyncDbToolArgs(const QString &toolName, const QJsonObject &rawArguments) const
{
    const QJsonObject arguments = normalizeToolArguments(toolName, rawArguments);
    for (IAiToolProvider *p : activeToolProviders()) {
        if (p && p->isAsyncDbReadTool(toolName)) {
            return p->prepareAsyncDbToolArgs(toolName, arguments);
        }
    }
    return arguments;
}

QJsonObject AiAgentService::executeAsyncDbReadTool(const QString &toolName, const QJsonObject &preparedArgs)
{
    for (IAiToolProvider *p : AiHostRegistry::globalToolProviders()) {
        if (p && p->isAsyncDbReadTool(toolName)) {
            return p->executeAsyncDbReadTool(toolName, preparedArgs);
        }
    }
    return makeError(QStringLiteral("Async DB read tool '%1' is not registered.").arg(toolName));
}

// =========================================================================
// Pure SQL Read-Only Safety Guard
// =========================================================================

bool AiAgentService::isSafeReadOnlySql(const QString &sql, QString *reasonOut)
{
    QString trimmed = sql.trimmed();
    if (trimmed.isEmpty()) {
        if (reasonOut) *reasonOut = "SQL query is empty.";
        return false;
    }
    if (trimmed.endsWith(';')) {
        trimmed.chop(1);
        trimmed = trimmed.trimmed();
    }

    QString stripped;
    stripped.reserve(trimmed.size());
    const int n = trimmed.size();
    bool inSingleQuote = false;
    bool inLineComment = false;
    int blockCommentDepth = 0;
    for (int i = 0; i < n; ++i) {
        const QChar c = trimmed.at(i);
        const QChar next = (i + 1 < n) ? trimmed.at(i + 1) : QChar();
        if (inLineComment) {
            if (c == '\n') {
                inLineComment = false;
                stripped.append(' ');
            }
            continue;
        }
        if (blockCommentDepth > 0) {
            if (c == '/' && next == '*') {
                ++blockCommentDepth;
                ++i;
            } else if (c == '*' && next == '/') {
                --blockCommentDepth;
                ++i;
                if (blockCommentDepth == 0) stripped.append(' ');
            }
            continue;
        }
        if (inSingleQuote) {
            if (c == '\'') {
                if (next == '\'') {
                    ++i;
                } else {
                    inSingleQuote = false;
                    stripped.append(' ');
                }
            }
            continue;
        }
        if (c == '-' && next == '-') {
            inLineComment = true;
            ++i;
            continue;
        }
        if (c == '/' && next == '*') {
            blockCommentDepth = 1;
            ++i;
            continue;
        }
        if (c == '\'') {
            inSingleQuote = true;
            stripped.append(' ');
            continue;
        }
        if (c == '$') {
            if (reasonOut) *reasonOut = "Dollar-quoted SQL strings are not allowed in read-only queries.";
            return false;
        }
        stripped.append(c);
    }
    if (inSingleQuote || blockCommentDepth > 0) {
        if (reasonOut) *reasonOut = "Unterminated SQL string literal or comment.";
        return false;
    }

    stripped = stripped.trimmed();
    if (stripped.contains(';')) {
        if (reasonOut) *reasonOut = "Multiple SQL statements are not allowed.";
        return false;
    }

    const QRegularExpression startsRe(R"(^\s*(SELECT|WITH)\b)", QRegularExpression::CaseInsensitiveOption);
    if (!startsRe.match(stripped).hasMatch()) {
        if (reasonOut) *reasonOut = "Only SELECT / WITH ... SELECT statements are permitted.";
        return false;
    }

    const QRegularExpression forbiddenRe(
        R"(\b(INSERT|UPDATE|DELETE|DROP|ALTER|TRUNCATE|CREATE|GRANT|REVOKE|MERGE|EXECUTE|EXEC|CALL|COPY|DO|INTO|LOCK|VACUUM|REINDEX|CLUSTER|DISCARD|PREPARE|DEALLOCATE|LISTEN|NOTIFY|UNLISTEN|SET|RESET)\b)",
        QRegularExpression::CaseInsensitiveOption);
    const auto match = forbiddenRe.match(stripped);
    if (match.hasMatch()) {
        if (reasonOut) *reasonOut = QString("Forbidden SQL keyword: %1").arg(match.captured(1));
        return false;
    }

    const QRegularExpression lockingRe(
        R"(\bFOR\s+(UPDATE|NO\s+KEY\s+UPDATE|SHARE|KEY\s+SHARE)\b)",
        QRegularExpression::CaseInsensitiveOption);
    if (lockingRe.match(stripped).hasMatch()) {
        if (reasonOut) *reasonOut = "Row-locking SELECT ... FOR UPDATE/SHARE clauses are not allowed.";
        return false;
    }

    const QRegularExpression dangerousFnRe(
        R"(\b(pg_sleep|pg_terminate_backend|pg_cancel_backend|pg_read_file|pg_read_binary_file|pg_ls_dir|pg_stat_file|pg_reload_conf|pg_rotate_logfile|setval|nextval|lo_import|lo_export|lo_unlink|lo_create|lo_from_bytea|lo_put|dblink|dblink_exec|dblink_connect)\s*\()",
        QRegularExpression::CaseInsensitiveOption);
    const auto fnMatch = dangerousFnRe.match(stripped);
    if (fnMatch.hasMatch()) {
        if (reasonOut) *reasonOut = QString("Forbidden SQL function in read-only query: %1").arg(fnMatch.captured(1));
        return false;
    }

    return true;
}

// =========================================================================
// Built-in Universal Tools (Context, Guide, User Options, Scheduler, Folders)
// =========================================================================

QJsonObject AiAgentService::toolGetContext(const QJsonObject &args)
{
    const QString schedAction = args.value(QStringLiteral("schedule_action")).toString().trimmed();
    if (!schedAction.isEmpty()) {
        QJsonObject schedArgs = args.value(QStringLiteral("schedule_params")).toObject();
        for (const char *k : {"schedule_id", "title", "cron", "run_at", "delay_minutes",
                              "prompt", "project_id", "enabled", "session_mode", "reveal_mode"}) {
            const QString key = QLatin1String(k);
            if (args.contains(key) && !schedArgs.contains(key)) {
                schedArgs.insert(key, args.value(key));
            }
        }
        schedArgs.insert(QStringLiteral("action"), schedAction);
        return toolManageSchedule(schedArgs);
    }
    auto *host = AiHostRegistry::host();
    const AiHostAppIdentity id = host->appIdentity();
    QJsonObject ctx{
        {"mode", AiHostRegistry::hasCustomHost() ? QStringLiteral("integrated") : QStringLiteral("standalone")},
        {"app_name", id.displayName},
        {"temp_dir", QDir::toNativeSeparators(AiCadOfficeEngine::defaultTempDir())},
        {"dwg_capabilities", AiDwgEngine::capabilities()},
        {"registered_tools_count", toolDefinitions().size()}
    };
    const QString dbName = host->databaseName();
    if (!dbName.isEmpty()) ctx.insert("database_name", dbName);
    const QString userName = host->currentUserDisplayName();
    if (!userName.isEmpty()) ctx.insert("current_user", userName);
    return makeOk(ctx);
}

QJsonObject AiAgentService::toolGetDomainGuide(const QJsonObject &args)
{
    const QString topic = args.value("topic").toString().trimmed();
    const IAiHostBridge *host = AiHostRegistry::host();
    const QString lang = host ? host->activeLocaleLanguage() : QStringLiteral("ru");
    QString src;
    const QString full = AiDomainGuide::loadFullGuideForLanguage(lang, &src);
    const bool isAll = topic.isEmpty() || topic.compare("all", Qt::CaseInsensitive) == 0;
    const QString cookbook = isAll ? QString() : AiDomainGuide::cookbookByTopic(topic, lang);
    const QString text = isAll
        ? full
        : (!cookbook.isEmpty() ? cookbook : AiDomainGuide::guideByTopicForLanguage(topic, lang));
    QJsonArray availTopics;
    for (const QString &t : AiDomainGuide::availableCookbookTopics()) {
        availTopics.append(t);
    }
    return makeOk(QJsonObject{
        {"source", !cookbook.isEmpty() ? QStringLiteral("cookbook") : src},
        {"topic", isAll ? QStringLiteral("all") : topic},
        {"matched_cookbook", !cookbook.isEmpty()},
        {"available_topics", availTopics},
        {"guide", text}
    });
}

QJsonObject AiAgentService::toolAskUserOptions(const QJsonObject &args)
{
    QString question = args.value("question").toString().trimmed();
    if (question.isEmpty()) question = args.value("prompt").toString().trimmed();
    if (question.isEmpty()) question = args.value("title").toString().trimmed();
    const bool allowMultiple = args.value("allow_multiple").toBool(false);

    QJsonValue rawOpts;
    for (const char *key : {"options", "choices", "items", "variants", "buttons", "answers"}) {
        if (args.contains(QLatin1String(key)) && !args.value(QLatin1String(key)).isNull()) {
            rawOpts = args.value(QLatin1String(key));
            break;
        }
    }

    QStringList parsed;
    auto pushOption = [&parsed](QString s) {
        s = s.simplified();
        if (!s.isEmpty() && !parsed.contains(s, Qt::CaseInsensitive)) {
            parsed.append(s);
        }
    };

    auto parseFromArray = [&](const QJsonArray &arr) {
        for (const QJsonValue &v : arr) {
            if (v.isString()) {
                pushOption(v.toString());
            } else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                QString mainTxt;
                for (const char *k : {"label", "title", "text", "name", "option", "value"}) {
                    const QString val = o.value(QLatin1String(k)).toString().trimmed();
                    if (!val.isEmpty()) {
                        mainTxt = val;
                        break;
                    }
                }
                const QString desc = o.value("description").toString().trimmed();
                if (!mainTxt.isEmpty() && !desc.isEmpty() && !mainTxt.contains(desc)) {
                    pushOption(mainTxt + QStringLiteral(" — ") + desc);
                } else if (!mainTxt.isEmpty()) {
                    pushOption(mainTxt);
                } else if (!desc.isEmpty()) {
                    pushOption(desc);
                }
            } else if (v.isDouble()) {
                pushOption(QString::number(v.toDouble()));
            }
        }
    };

    if (rawOpts.isArray()) {
        parseFromArray(rawOpts.toArray());
    } else if (rawOpts.isString()) {
        const QString s = rawOpts.toString().trimmed();
        const QJsonDocument d = QJsonDocument::fromJson(s.toUtf8());
        if (d.isArray()) {
            parseFromArray(d.array());
        } else {
            QStringList lines = s.split('\n', Qt::SkipEmptyParts);
            if (lines.size() < 2 && s.contains(';')) {
                lines = s.split(';', Qt::SkipEmptyParts);
            }
            static const QRegularExpression bulletStripRe(R"(^\s*(?:[-*•]+|\d+[\.\)])\s*)");
            for (QString line : lines) {
                line.remove(bulletStripRe);
                pushOption(line);
            }
        }
    } else if (rawOpts.isObject()) {
        const QJsonObject o = rawOpts.toObject();
        for (auto it = o.constBegin(); it != o.constEnd(); ++it) {
            if (it.value().isString()) pushOption(it.value().toString());
        }
    }

    if (parsed.isEmpty()) {
        return makeError(QStringLiteral(
            "Не переданы варианты в массиве options. Пример корректного вызова: "
            "{\"question\": \"С чего начать?\", \"options\": [\"Вариант 1\", \"Вариант 2\"]}. "
            "Если не удаётся передать массив, просто напишите нумерованный список вариантов в тексте ответа."));
    }

    QJsonArray normalizedOpts;
    for (int i = 0; i < qMin(parsed.size(), 8); ++i) {
        normalizedOpts.append(parsed.at(i));
    }

    return makeOk(QJsonObject{
        {"awaiting_user_choice", true},
        {"question", question.isEmpty() ? QStringLiteral("Выберите вариант:") : question},
        {"options", normalizedOpts},
        {"allow_multiple", allowMultiple}
    });
}

void AiAgentService::setSchedulerManager(AiSchedulerManager *scheduler)
{
    mScheduler = scheduler;
}

AiSchedulerManager *AiAgentService::schedulerManager()
{
    if (!mScheduler) {
        mScheduler = new AiSchedulerManager(this);
    }
    return mScheduler;
}

QJsonObject AiAgentService::toolManageSchedule(const QJsonObject &args)
{
    AiSchedulerManager *mgr = schedulerManager();
    if (!mgr) {
        return makeError(QStringLiteral("Планировщик расписаний недоступен."));
    }
    return mgr->executeTool(args);
}

namespace {

bool isSkippedAttachedDirName(const QString &name)
{
    const QString low = name.trimmed().toLower();
    return low == QLatin1String(".git") ||
           low == QLatin1String(".svn") ||
           low == QLatin1String(".hg") ||
           low == QLatin1String(".vs") ||
           low == QLatin1String("node_modules") ||
           low == QLatin1String("__pycache__") ||
           low == QLatin1String("$recycle.bin") ||
           low == QLatin1String("system volume information");
}

bool isSkippedAttachedFileName(const QString &name)
{
    const QString trimmed = name.trimmed();
    const QString low = trimmed.toLower();
    return trimmed.startsWith(QStringLiteral("~$")) ||
           low == QLatin1String("thumbs.db") ||
           low == QLatin1String("desktop.ini") ||
           low == QLatin1String(".ds_store");
}

QString canonicalDirPath(const QString &path)
{
    const QFileInfo fi(path.trimmed());
    if (!fi.exists() || !fi.isDir()) return {};
    QString c = AiFileBoundaryPolicy::realPath(fi.absoluteFilePath());
    if (c.isEmpty()) c = QDir::cleanPath(fi.absoluteFilePath());
    while (c.size() > 3 && (c.endsWith('/') || c.endsWith('\\'))) c.chop(1);
    return QDir::cleanPath(c);
}

} // namespace

bool AiAgentService::isPathInsideAllowedFolders(const QString &candidatePath, const QStringList &allowedFolderRoots)
{
    const QFileInfo candFi(candidatePath.trimmed());
    if (!candFi.exists()) return false;
    QString cand = AiFileBoundaryPolicy::realPath(candFi.absoluteFilePath());
    if (cand.isEmpty()) return false;
    cand = QDir::cleanPath(cand);
    while (cand.size() > 3 && cand.endsWith('/')) cand.chop(1);

    for (const QString &rawRoot : allowedFolderRoots) {
        const QString root = canonicalDirPath(rawRoot);
        if (root.isEmpty()) continue;
        if (cand.compare(root, Qt::CaseInsensitive) == 0) {
            return true;
        }
        const QString prefix = root.endsWith('/') ? root : (root + QLatin1Char('/'));
        if (cand.startsWith(prefix, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

QJsonObject AiAgentService::inspectAttachedFolderSummary(const QString &folderPath, int maxSampleFiles)
{
    const QString rootCanon = canonicalDirPath(folderPath);
    if (rootCanon.isEmpty()) {
        return QJsonObject{{"exists", false}, {"total_files", 0}};
    }
    const QStringList roots{rootCanon};
    const QDir rootDir(rootCanon);
    int totalFiles = 0;
    int subfolderCount = 0;
    bool scanCapped = false;
    QMap<QString, int> extCounts;
    QStringList sampleRelPaths;
    constexpr int kScanCap = 2000;
    constexpr int kMaxDepth = 5;

    struct DirItem { QString path; int depth; };
    QList<DirItem> queue;
    queue.append({rootCanon, 0});
    int qIdx = 0;
    while (qIdx < queue.size() && totalFiles < kScanCap) {
        const DirItem cur = queue[qIdx++];
        const QDir d(cur.path);
        const QFileInfoList entries = d.entryInfoList(
            QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot,
            QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo &fi : entries) {
            if (fi.isSymLink() || fi.isJunction()) continue;
            if (fi.isDir()) {
                if (isSkippedAttachedDirName(fi.fileName())) continue;
                ++subfolderCount;
                if (cur.depth < kMaxDepth) {
                    const QString subCanon = canonicalDirPath(fi.absoluteFilePath());
                    if (!subCanon.isEmpty() && isPathInsideAllowedFolders(subCanon, roots)) {
                        queue.append({subCanon, cur.depth + 1});
                    }
                }
            } else if (fi.isFile()) {
                if (isSkippedAttachedFileName(fi.fileName())) continue;
                ++totalFiles;
                const QString ext = fi.suffix().toLower();
                extCounts[ext.isEmpty() ? QStringLiteral("(без расш.)") : ext]++;
                if (sampleRelPaths.size() < maxSampleFiles) {
                    sampleRelPaths.append(rootDir.relativeFilePath(fi.absoluteFilePath()));
                }
                if (totalFiles >= kScanCap) {
                    scanCapped = true;
                    break;
                }
            }
        }
    }

    QJsonObject extObj;
    for (auto it = extCounts.cbegin(); it != extCounts.cend(); ++it) {
        extObj.insert(it.key(), it.value());
    }
    QJsonArray sampleArr;
    for (const QString &s : sampleRelPaths) sampleArr.append(s);

    return QJsonObject{
        {"exists", true},
        {"folder_path", QDir::toNativeSeparators(rootCanon)},
        {"folder_name", QFileInfo(rootCanon).fileName()},
        {"total_files", totalFiles},
        {"subfolder_count", subfolderCount},
        {"scan_capped", scanCapped},
        {"extension_counts", extObj},
        {"sample_files", sampleArr}
    };
}

QJsonObject AiAgentService::toolWriteWorkspaceFile(const QJsonObject &args, const AiToolExecutionContext &ctx)
{
    auto fail = [](const QString &code, const QString &message) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), message},
                           {QStringLiteral("error_code"), code}};
    };

    const bool hasText = args.contains(QStringLiteral("content")) &&
                         !args.value(QStringLiteral("content")).isNull() &&
                         !args.value(QStringLiteral("content")).isUndefined();
    const bool hasBase64 = args.contains(QStringLiteral("content_base64")) &&
                           !args.value(QStringLiteral("content_base64")).isNull() &&
                           !args.value(QStringLiteral("content_base64")).isUndefined();
    if (hasText == hasBase64) {
        return fail(QStringLiteral("invalid_arguments"),
                    QStringLiteral("Укажите ровно одно из полей content (текст) ИЛИ content_base64 (любые бинарные данные)."));
    }
    if (hasText && !args.value(QStringLiteral("content")).isString()) {
        return fail(QStringLiteral("invalid_arguments"), QStringLiteral("Поле content должно быть строкой."));
    }
    if (hasBase64 && !args.value(QStringLiteral("content_base64")).isString()) {
        return fail(QStringLiteral("invalid_arguments"), QStringLiteral("Поле content_base64 должно быть строкой Base64."));
    }

    QString encoding = args.value(QStringLiteral("encoding")).toString().trimmed().toLower();
    if (encoding.isEmpty()) encoding = QStringLiteral("utf-8");
    if (encoding != QLatin1String("utf-8") && encoding != QLatin1String("utf-8-bom") &&
        encoding != QLatin1String("cp1251") && encoding != QLatin1String("ascii")) {
        return fail(QStringLiteral("invalid_encoding"),
                    QStringLiteral("Неподдерживаемая encoding: '%1'. Допустимо: utf-8 | utf-8-bom | cp1251 | ascii.").arg(encoding));
    }
    QString lineEndings = args.value(QStringLiteral("line_endings")).toString().trimmed().toLower();
    if (lineEndings.isEmpty()) lineEndings = QStringLiteral("preserve");
    if (lineEndings != QLatin1String("crlf") && lineEndings != QLatin1String("lf") &&
        lineEndings != QLatin1String("preserve")) {
        return fail(QStringLiteral("invalid_line_endings"),
                    QStringLiteral("Неподдерживаемый line_endings: '%1'. Допустимо: crlf | lf | preserve.").arg(lineEndings));
    }
    const bool overwrite = args.contains(QStringLiteral("overwrite"))
        ? args.value(QStringLiteral("overwrite")).toBool(true)
        : true;
    constexpr qint64 kMaxBytes = 25LL * 1024LL * 1024LL;

    QByteArray bytes;
    if (hasBase64) {
        QByteArray raw = args.value(QStringLiteral("content_base64")).toString().trimmed().toLatin1();
        raw.replace("\r", "").replace("\n", "").replace(" ", "").replace("\t", "");
        const QByteArray::FromBase64Result dec = QByteArray::fromBase64Encoding(
            raw, QByteArray::Base64Encoding | QByteArray::AbortOnBase64DecodingErrors);
        if (dec.decodingStatus != QByteArray::Base64DecodingStatus::Ok) {
            return fail(QStringLiteral("invalid_base64"),
                        QStringLiteral("content_base64 не является корректной строкой Base64 (status=%1).").arg(static_cast<int>(dec.decodingStatus)));
        }
        bytes = dec.decoded;
    } else {
        QString text = args.value(QStringLiteral("content")).toString();
        if (lineEndings != QLatin1String("preserve")) {
            text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
            text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
            if (lineEndings == QLatin1String("crlf")) {
                text.replace(QStringLiteral("\n"), QStringLiteral("\r\n"));
            }
        }
        if (encoding == QLatin1String("utf-8")) {
            bytes = text.toUtf8();
        } else if (encoding == QLatin1String("utf-8-bom")) {
            bytes = QByteArray("\xEF\xBB\xBF", 3);
            bytes += text.toUtf8();
        } else if (encoding == QLatin1String("ascii")) {
            for (const QChar ch : text) {
                if (ch.unicode() > 0x7F) {
                    return fail(QStringLiteral("encoding_error"),
                                QStringLiteral("Символ U+%1 нельзя закодировать в ascii (выберите utf-8 или cp1251).")
                                    .arg(QString::number(ch.unicode(), 16).toUpper().rightJustified(4, QLatin1Char('0'))));
                }
            }
            bytes = text.toLatin1();
        } else { // cp1251
            static const ushort kCp1251High[64] = {
                0x0402,0x0403,0x201A,0x0453,0x201E,0x2026,0x2020,0x2021,
                0x20AC,0x2030,0x0409,0x2039,0x040A,0x040C,0x040B,0x040F,
                0x0452,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,
                0x0098,0x2122,0x0459,0x203A,0x045A,0x045D,0x045B,0x045F,
                0x00A0,0x040E,0x045E,0x0408,0x00A4,0x0490,0x00A6,0x00A7,
                0x0401,0x00A9,0x0404,0x00AB,0x00AC,0x00AD,0x00AE,0x0407,
                0x00B0,0x00B1,0x0406,0x0456,0x0491,0x00B5,0x00B6,0x00B7,
                0x0451,0x2116,0x0454,0x00BB,0x0458,0x0405,0x0455,0x0457
            };
            bytes.reserve(text.size());
            for (int i = 0; i < text.size(); ++i) {
                const ushort u = text.at(i).unicode();
                if (u < 0x80) {
                    bytes.append(static_cast<char>(u));
                } else if (u >= 0x0410 && u <= 0x044F) {
                    bytes.append(static_cast<char>(0xC0 + (u - 0x0410)));
                } else {
                    int found = -1;
                    for (int k = 0; k < 64; ++k) {
                        if (kCp1251High[k] == u) { found = k; break; }
                    }
                    if (found < 0) {
                        return fail(QStringLiteral("encoding_error"),
                                    QStringLiteral("Символ U+%1 (позиция %2) невозможно представить в cp1251.")
                                        .arg(QString::number(u, 16).toUpper().rightJustified(4, QLatin1Char('0'))).arg(i));
                    }
                    bytes.append(static_cast<char>(0x80 + found));
                }
            }
        }
    }
    if (bytes.size() > kMaxBytes) {
        return fail(QStringLiteral("file_too_large"),
                    QStringLiteral("Размер содержимого %1 байт превышает лимит %2 МБ.").arg(bytes.size()).arg(kMaxBytes / (1024 * 1024)));
    }

    // ── Hard boundary invariant: the target must stay strictly inside the attached
    // workspace folders (or the temp sandbox in PlanStaging). No extension whitelist. ──
    QString rawPath = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (rawPath.isEmpty()) rawPath = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (rawPath.isEmpty()) rawPath = args.value(QStringLiteral("path")).toString().trimmed();
    if (rawPath.isEmpty()) {
        return fail(QStringLiteral("invalid_arguments"),
                    QStringLiteral("Укажите file_path (или output_path) — путь внутри прикреплённой рабочей папки."));
    }

    QStringList roots;
    for (const QString &r : ctx.trustedAllowedFolders) {
        const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(r, false);
        if (!c.isEmpty() && !roots.contains(c, Qt::CaseInsensitive)) roots.append(c);
    }
    if (roots.isEmpty()) {
        for (const QJsonValue &v : args.value(QStringLiteral("_allowed_folders")).toArray()) {
            const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(v.toString(), false);
            if (!c.isEmpty() && !roots.contains(c, Qt::CaseInsensitive)) roots.append(c);
        }
    }
    const bool interactive = (ctx.mode == AiToolAccessMode::InteractiveAutonomous ||
                              ctx.mode == AiToolAccessMode::InteractivePlanStaging ||
                              ctx.mode == AiToolAccessMode::InteractiveAskBeforeWrite);
    const bool sandboxOnly = ctx.forceSandboxTempOnly || args.value(QStringLiteral("_sandbox_temp_only")).toBool(false);
    auto canonicalRoot = [](const QString &p) { return AiFileBoundaryPolicy::resolveCanonicalPath(p, false); };
    QStringList tempRoots;
    for (const QString &t : {QDir::tempPath(), AiCadOfficeEngine::defaultTempDir()}) {
        const QString c = canonicalRoot(t);
        if (!c.isEmpty() && !tempRoots.contains(c, Qt::CaseInsensitive)) tempRoots.append(c);
    }

    QString cand = rawPath;
    if (QDir::isRelativePath(cand)) {
        if (sandboxOnly) {
            cand = QDir(AiCadOfficeEngine::defaultTempDir()).filePath(cand);
        } else if (!roots.isEmpty()) {
            cand = QDir(roots.first()).filePath(cand);
        } else if (interactive) {
            return fail(QStringLiteral("path_outside_allowed_folders"),
                        QStringLiteral("К этому диалогу не прикреплена локальная рабочая папка — запись «%1» невозможна. "
                                       "Прикрепите папку (📎 → «Прикрепить папку…») или работайте в PlanStaging (temp-песочница).").arg(rawPath));
        }
    }
    const QString canon = canonicalRoot(QDir::cleanPath(QFileInfo(cand).absoluteFilePath()));
    if (canon.isEmpty()) {
        return fail(QStringLiteral("path_outside_allowed_folders"),
                    QStringLiteral("Некорректный или недоступный путь записи: «%1» (сетевые/UNC-пути запрещены).").arg(rawPath));
    }
    auto insideRoots = [](const QString &p, const QStringList &rr) {
        return !p.isEmpty() && !rr.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(p, rr);
    };
    if (sandboxOnly) {
        if (!insideRoots(canon, tempRoots)) {
            return fail(QStringLiteral("path_outside_allowed_folders"),
                        QStringLiteral("В Режиме плана черновик разрешено писать только в temp-песочницу; путь «%1» вне неё.").arg(rawPath));
        }
    } else if (interactive) {
        if (roots.isEmpty() || !insideRoots(canon, roots)) {
            return fail(QStringLiteral("path_outside_allowed_folders"),
                        QStringLiteral("Путь «%1» выходит за пределы прикреплённых рабочих папок пользователя (path traversal запрещён).").arg(rawPath));
        }
        for (const QString &r : roots) {
            if (canon.compare(r, Qt::CaseInsensitive) == 0) {
                return fail(QStringLiteral("path_outside_allowed_folders"),
                            QStringLiteral("Путь «%1» указывает на корень папки, а не на файл внутри неё.").arg(rawPath));
            }
        }
    }
    const QFileInfo targetFi(canon);
    if (targetFi.exists() && targetFi.isDir()) {
        return fail(QStringLiteral("target_is_directory"), QStringLiteral("Целевой путь является каталогом, а не файлом: %1").arg(rawPath));
    }
    const bool existed = targetFi.exists();
    if (existed && !overwrite) {
        return fail(QStringLiteral("file_exists"),
                    QStringLiteral("Целевой файл уже существует, а overwrite=false: %1. Укажите другой путь или overwrite=true (по умолчанию).")
                        .arg(QDir::toNativeSeparators(canon)));
    }
    if (!QDir().mkpath(targetFi.absolutePath())) {
        return fail(QStringLiteral("mkdir_failed"),
                    QStringLiteral("Не удалось создать каталог для записи: %1").arg(targetFi.absolutePath()));
    }
    QSaveFile sf(canon);
    if (!sf.open(QIODevice::WriteOnly)) {
        return fail(QStringLiteral("write_failed"),
                    QStringLiteral("Не удалось открыть целевой файл для атомарной записи: %1 (%2)")
                        .arg(QDir::toNativeSeparators(canon), sf.errorString()));
    }
    if (sf.write(bytes) != bytes.size()) {
        sf.cancelWriting();
        return fail(QStringLiteral("write_failed"),
                    QStringLiteral("Ошибка записи данных в %1: %2").arg(QDir::toNativeSeparators(canon), sf.errorString()));
    }
    if (!overwrite && QFileInfo::exists(canon) && !existed) {
        sf.cancelWriting();
        return fail(QStringLiteral("file_exists"),
                    QStringLiteral("Целевой файл появился во время записи, а overwrite=false: %1").arg(QDir::toNativeSeparators(canon)));
    }
    if (!AiFileBoundaryPolicy::commitChecked(sf)) {
        return fail(QStringLiteral("write_failed"),
                    QStringLiteral("Не удалось атомарно зафиксировать файл %1: %2")
                        .arg(QDir::toNativeSeparators(canon), sf.errorString()));
    }
    const QByteArray sha = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
    return makeOk(QJsonObject{
        {QStringLiteral("saved"), true},
        {QStringLiteral("output_path"), QDir::toNativeSeparators(canon)},
        {QStringLiteral("file_path"), QDir::toNativeSeparators(canon)},
        {QStringLiteral("bytes_written"), static_cast<int>(bytes.size())},
        {QStringLiteral("encoding"), encoding},
        {QStringLiteral("line_endings"), lineEndings},
        {QStringLiteral("overwritten"), existed},
        {QStringLiteral("overwrite"), overwrite},
        {QStringLiteral("sha256"), QString::fromLatin1(sha)},
        {QStringLiteral("extension"), targetFi.suffix().toLower()},
        {QStringLiteral("engine"), QStringLiteral("AiAgentService atomic QSaveFile writer")}
    });
}

QJsonObject AiAgentService::toolListAttachedFolder(const QJsonObject &args)
{
    QStringList allowedRoots;
    for (const QJsonValue &rv : args.value(QStringLiteral("_allowed_folders")).toArray()) {
        const QString c = canonicalDirPath(rv.toString());
        if (!c.isEmpty() && !allowedRoots.contains(c, Qt::CaseInsensitive)) {
            allowedRoots.append(c);
        }
    }
    if (allowedRoots.isEmpty()) {
        return makeError(QStringLiteral(
            "К этому диалогу не прикреплена ни одна локальная папка. "
            "Попросите инженера перетащить папку в чат или нажать 📎 → «Прикрепить папку…»."));
    }

    QStringList targetRoots;
    const QString reqFolder = args.value(QStringLiteral("folder_path")).toString().trimmed();
    if (reqFolder.isEmpty()) {
        targetRoots = allowedRoots;
    } else {
        QString candidate = reqFolder;
        if (!QFileInfo(candidate).isAbsolute() && allowedRoots.size() == 1) {
            candidate = QDir(allowedRoots.first()).filePath(reqFolder);
        }
        const QFileInfo cfi(candidate);
        if (!cfi.exists() || !cfi.isDir()) {
            return makeError(QStringLiteral("Указанная папка не найдена: %1").arg(reqFolder));
        }
        if (!isPathInsideAllowedFolders(candidate, allowedRoots)) {
            return makeError(QStringLiteral(
                "Доступ запрещён: путь «%1» выходит за пределы папок, прикреплённых пользователем к текущему диалогу.")
                .arg(reqFolder));
        }
        targetRoots.append(canonicalDirPath(candidate));
    }

    const bool recursive = args.value(QStringLiteral("recursive")).toBool(true);
    const int maxDepth = recursive ? qBound(0, args.value(QStringLiteral("max_depth")).toInt(5), 10) : 0;
    const int maxFiles = qBound(1, args.value(QStringLiteral("max_files")).toInt(200), 500);
    const QString nameFilter = args.value(QStringLiteral("name_filter")).toString().trimmed().toLower();

    QSet<QString> extFilter;
    for (const QJsonValue &ev : args.value(QStringLiteral("extensions")).toArray()) {
        QString e = ev.toString().trimmed().toLower();
        while (e.startsWith('.')) e.remove(0, 1);
        if (!e.isEmpty()) extFilter.insert(e);
    }

    QJsonArray filesArr;
    QJsonArray subfoldersArr;
    QMap<QString, int> extCounts;
    int totalMatched = 0;
    bool truncated = false;

    for (const QString &scanRoot : targetRoots) {
        const QDir baseDir(scanRoot);
        struct DirItem { QString path; int depth; };
        QList<DirItem> queue;
        queue.append({scanRoot, 0});
        int qIdx = 0;
        while (qIdx < queue.size()) {
            const DirItem cur = queue[qIdx++];
            const QDir d(cur.path);
            const QFileInfoList entries = d.entryInfoList(
                QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot,
                QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
            for (const QFileInfo &fi : entries) {
                if (fi.isSymLink() || fi.isJunction()) continue;
                if (fi.isDir()) {
                    if (isSkippedAttachedDirName(fi.fileName())) continue;
                    const QString subCanon = canonicalDirPath(fi.absoluteFilePath());
                    if (subCanon.isEmpty() || !isPathInsideAllowedFolders(subCanon, allowedRoots)) continue;
                    if (subfoldersArr.size() < 200) {
                        subfoldersArr.append(baseDir.relativeFilePath(subCanon));
                    }
                    if (cur.depth < maxDepth) {
                        queue.append({subCanon, cur.depth + 1});
                    }
                } else if (fi.isFile()) {
                    if (isSkippedAttachedFileName(fi.fileName())) continue;
                    const QString absCanon = AiFileBoundaryPolicy::realPath(fi.absoluteFilePath());
                    if (absCanon.isEmpty() || !isPathInsideAllowedFolders(absCanon, allowedRoots)) continue;

                    const QString ext = fi.suffix().toLower();
                    if (!extFilter.isEmpty() && !extFilter.contains(ext)) continue;

                    const QString rel = baseDir.relativeFilePath(absCanon);
                    if (!nameFilter.isEmpty() && !rel.toLower().contains(nameFilter)) continue;

                    ++totalMatched;
                    extCounts[ext.isEmpty() ? QStringLiteral("(без расш.)") : ext]++;

                    if (filesArr.size() < maxFiles) {
                        filesArr.append(QJsonObject{
                            {"file_path", QDir::toNativeSeparators(absCanon)},
                            {"relative_path", rel},
                            {"name", fi.fileName()},
                            {"ext", ext},
                            {"size_kb", qMax<qint64>(1, (fi.size() + 512) / 1024)},
                            {"modified", fi.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm"))}
                        });
                    } else {
                        truncated = true;
                    }
                }
            }
        }
    }

    QJsonArray rootsNative;
    for (const QString &r : allowedRoots) rootsNative.append(QDir::toNativeSeparators(r));
    QJsonObject extObj;
    for (auto it = extCounts.cbegin(); it != extCounts.cend(); ++it) {
        extObj.insert(it.key(), it.value());
    }

    return makeOk(QJsonObject{
        {"attached_roots", rootsNative},
        {"scanned_folder", targetRoots.size() == 1 ? QDir::toNativeSeparators(targetRoots.first()) : QStringLiteral("(все прикреплённые папки)")},
        {"total_files", totalMatched},
        {"returned_files", filesArr.size()},
        {"truncated", truncated},
        {"extension_counts", extObj},
        {"subfolders", subfoldersArr},
        {"files", filesArr}
    });
}

QJsonObject AiAgentService::buildProjectTeamPlanJson(const QJsonObject &arguments)
{
    AiProjectTeamRequest req;
    req.userGoal = arguments.value(QStringLiteral("user_goal")).toString().trimmed();
    req.twinFilePath = arguments.value(QStringLiteral("file_path")).toString().trimmed();
    req.projectFolderPath = arguments.value(QStringLiteral("folder_path")).toString().trimmed();
    if (arguments.value(QStringLiteral("twin_json")).isObject()) {
        req.inlineTwinJson = arguments.value(QStringLiteral("twin_json")).toObject();
    }
    if (arguments.contains(QStringLiteral("digest_max_tokens"))) {
        req.twinDigestMaxTokens = arguments.value(QStringLiteral("digest_max_tokens")).toInt(1200);
    }
    for (const QJsonValue &dv : arguments.value(QStringLiteral("disciplines")).toArray()) {
        AiSpecialistRole role = AiSpecialistRole::DisciplineAr;
        if (AiSpecialistProposal::roleFromString(dv.toString(), &role)) {
            req.disciplines.append(role);
        }
    }

    QList<AiProjectTeamTaskSpec> plan;
    AiProjectTeamReport meta;
    QString err;
    if (!AiSpecialistDelegator::decomposeProjectTeamPlan(req, plan, &meta, &err)) {
        return makeError(err);
    }

    QJsonArray taskArr;
    for (const AiProjectTeamTaskSpec &t : plan) {
        taskArr.append(t.toJson());
    }
    return makeOk(QJsonObject{
        {QStringLiteral("project_code"), meta.projectCode},
        {QStringLiteral("project_name"), meta.projectName},
        {QStringLiteral("twin_file_path"), QDir::toNativeSeparators(meta.twinFilePath)},
        {QStringLiteral("project_root_dir"), QDir::toNativeSeparators(meta.projectRootDir)},
        {QStringLiteral("ir_sha256"), meta.twinIrSha256},
        {QStringLiteral("in_sync"), meta.twinInSync},
        {QStringLiteral("stale_artifacts_count"), meta.twinStaleArtifactsCount},
        {QStringLiteral("twin_digest_markdown"), meta.twinDigestMarkdown},
        {QStringLiteral("twin_digest_tokens"), meta.twinDigestTokens},
        {QStringLiteral("tasks"), taskArr}
    });
}
