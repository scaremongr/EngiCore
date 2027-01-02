#include "AiToolAccessPolicy.h"
#include "AiAgentService.h"
#include "contracts/AiContractValidator.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>

#include <algorithm>

namespace {

bool hasNonEmptyStr(const QJsonObject &obj, const char *key)
{
    return !obj.value(QLatin1String(key)).toString().trimmed().isEmpty();
}

bool hasPositiveInt(const QJsonObject &obj, const char *key)
{
    return obj.value(QLatin1String(key)).toInt(0) > 0;
}

bool hasUploadTargetArgs(const QJsonObject &obj, bool projectIdMeansUpload)
{
    if (obj.value(QStringLiteral("save_as_new_version")).toBool(false) ||
        obj.value(QStringLiteral("upload_to_project")).toBool(false)) {
        return true;
    }
    if (hasPositiveInt(obj, "target_project_id") ||
        hasPositiveInt(obj, "upload_project_id") ||
        hasPositiveInt(obj, "upload_plot_id")) {
        return true;
    }
    if (projectIdMeansUpload && hasPositiveInt(obj, "project_id")) {
        return true;
    }
    return false;
}

AiToolDescriptor makeDesc(const char *name,
                          const char *category,
                          AiToolEffects effects,
                          bool hiddenLegacy,
                          bool readOnlyByDefault,
                          const char *summary)
{
    AiToolDescriptor d;
    d.name = QString::fromLatin1(name);
    d.category = QString::fromLatin1(category);
    d.baseEffects = effects;
    d.hiddenLegacy = hiddenLegacy;
    d.readOnlyByDefault = readOnlyByDefault;
    d.summary = QString::fromUtf8(summary);
    return d;
}

} // namespace

AiToolExecutionContext AiToolExecutionContext::makeTrustedProgrammatic(const QString &channel)
{
    AiToolExecutionContext ctx;
    ctx.mode = AiToolAccessMode::TrustedProgrammatic;
    ctx.channel = channel;
    ctx.allowLocalExport = true;
    ctx.allowNetwork = true;
    ctx.allowExternalProcesses = true;
    ctx.allowManagedLocalCad = true;
    ctx.allowScheduleRead = true;
    ctx.allowScheduleMutate = true;
    ctx.allowProjectMutate = true;
    ctx.allowTempFiles = true;
    ctx.allowBridgeWrites = false;
    ctx.isTrustedCaller = true;
    ctx.allowLegacyHiddenTools = false;
    return ctx;
}

AiToolExecutionContext AiToolExecutionContext::makeReadOnly(const QString &channel, bool allowLocalExport)
{
    AiToolExecutionContext ctx;
    ctx.mode = AiToolAccessMode::ReadOnly;
    ctx.channel = channel;
    ctx.allowLocalExport = allowLocalExport;
    ctx.allowNetwork = false;
    ctx.allowExternalProcesses = false;
    ctx.allowManagedLocalCad = true;
    ctx.allowScheduleRead = true;
    ctx.allowScheduleMutate = false;
    ctx.allowProjectMutate = false;
    ctx.allowTempFiles = true;
    ctx.allowBridgeWrites = false;
    ctx.isTrustedCaller = false;
    ctx.allowLegacyHiddenTools = false;
    ctx.forceNoDbUpload = true;
    ctx.fileBoundary.blockNetworkPaths = true;
    return ctx;
}

AiToolExecutionContext AiToolExecutionContext::makeLocalPilot(const QString &channel,
                                                              bool allowLocalExport,
                                                              bool allowScheduleRead)
{
    AiToolExecutionContext ctx;
    ctx.mode = AiToolAccessMode::LocalPilot;
    ctx.channel = channel;
    ctx.allowLocalExport = allowLocalExport;
    ctx.allowNetwork = false;
    ctx.allowExternalProcesses = false;
    ctx.allowManagedLocalCad = true;
    ctx.allowScheduleRead = allowScheduleRead;
    ctx.allowScheduleMutate = false;
    ctx.allowProjectMutate = false;
    ctx.allowTempFiles = true;
    ctx.allowBridgeWrites = false;
    ctx.isTrustedCaller = false;
    ctx.allowLegacyHiddenTools = false;
    ctx.forceNoDbUpload = true;
    ctx.fileBoundary.blockNetworkPaths = true;
    return ctx;
}

AiToolExecutionContext AiToolExecutionContext::makeEvalSandbox(const QString &channel)
{
    AiToolExecutionContext ctx;
    ctx.mode = AiToolAccessMode::EvalSandbox;
    ctx.channel = channel;
    ctx.allowLocalExport = true;
    ctx.allowNetwork = true;
    ctx.allowExternalProcesses = true;
    ctx.allowManagedLocalCad = true;
    ctx.allowScheduleRead = true;
    ctx.allowScheduleMutate = false;
    ctx.allowProjectMutate = false;
    ctx.allowTempFiles = true;
    ctx.allowBridgeWrites = false;
    ctx.isTrustedCaller = false;
    ctx.allowLegacyHiddenTools = false;
    ctx.forceNoDbUpload = true;
    ctx.forceSandboxTempOnly = true;
    return ctx;
}

AiToolExecutionContext AiToolExecutionContext::makeExternalBridge(bool allowWrites, const QString &channel)
{
    AiToolExecutionContext ctx;
    ctx.mode = AiToolAccessMode::ExternalBridge;
    ctx.channel = channel;
    ctx.allowLocalExport = allowWrites;
    ctx.allowNetwork = true;
    ctx.allowExternalProcesses = allowWrites;
    ctx.allowManagedLocalCad = true;
    ctx.allowScheduleRead = true;
    ctx.allowScheduleMutate = allowWrites;
    ctx.allowProjectMutate = allowWrites;
    ctx.allowTempFiles = true;
    ctx.allowBridgeWrites = allowWrites;
    ctx.isTrustedCaller = false;
    ctx.allowLegacyHiddenTools = false;
    ctx.forceNoDbUpload = !allowWrites;
    return ctx;
}

namespace {
/// Folders allowed by both lists. An empty list allows nothing, so the result is empty as well.
QStringList commonRoots(const QStringList &a, const QStringList &b)
{
    QStringList out;
    const auto addInside = [&out](const QStringList &paths, const QStringList &roots) {
        QStringList canonRoots;
        for (const QString &r : roots) canonRoots << AiFileBoundaryPolicy::resolveCanonicalPath(r, false);
        canonRoots.removeAll(QString());
        for (const QString &p : paths) {
            const QString canon = AiFileBoundaryPolicy::resolveCanonicalPath(p, false);
            if (!canon.isEmpty() && !out.contains(p) &&
                AiFileBoundaryPolicy::isCanonicalPathInsideRoots(canon, canonRoots)) {
                out << p;
            }
        }
    };
    addInside(a, b);
    addInside(b, a);
    return out;
}

/// Python code written by the model. It runs with all rights of the user.
bool runsModelCode(const QString &toolName, AiToolEffects effects)
{
    return toolName == QLatin1String("build_cad_3d") && effects.testFlag(AiToolEffect::ExternalProcess);
}
} // namespace

bool AiToolAccessPolicy::runsArbitraryCode(const QString &toolName, const QJsonObject &normalizedArgs)
{
    return runsModelCode(toolName, evaluateEffects(toolName, normalizedArgs));
}

AiToolExecutionContext AiToolExecutionContext::makeInteractiveChat(int executionModeInt,
                                                                   const QStringList &attachedFolders,
                                                                   bool allowNetwork)
{
    AiToolExecutionContext ctx;
    if (executionModeInt <= 0) {
        ctx.mode = AiToolAccessMode::InteractivePlanStaging;
    } else if (executionModeInt == 1) {
        ctx.mode = AiToolAccessMode::InteractiveAskBeforeWrite;
    } else {
        ctx.mode = AiToolAccessMode::InteractiveAutonomous;
    }
    ctx.channel = QStringLiteral("chat");
    ctx.allowLocalExport = true;
    ctx.allowNetwork = allowNetwork;
    ctx.allowExternalProcesses = true;
    ctx.allowManagedLocalCad = true;
    ctx.allowScheduleRead = true;
    ctx.allowScheduleMutate = true;
    ctx.allowProjectMutate = true;
    ctx.allowTempFiles = true;
    ctx.allowBridgeWrites = false;
    ctx.isTrustedCaller = false;
    ctx.allowLegacyHiddenTools = false;
    ctx.trustedAllowedFolders = attachedFolders;
    if (ctx.mode == AiToolAccessMode::InteractivePlanStaging) {
        ctx.forceNoDbUpload = true;
        ctx.forceSandboxTempOnly = true;
    } else if (ctx.mode == AiToolAccessMode::InteractiveAutonomous && !attachedFolders.isEmpty()) {
        ctx.fileBoundary.allowTransactionalInPlaceUpdate = true;
    }
    return ctx;
}

AiToolExecutionContext AiToolExecutionContext::makeApprovedPlanAction(const QStringList &attachedFolders,
                                                                      bool allowNetwork)
{
    AiToolExecutionContext ctx;
    ctx.mode = AiToolAccessMode::InteractiveAutonomous;
    ctx.channel = QStringLiteral("plan_apply");
    ctx.allowLocalExport = true;
    ctx.allowNetwork = allowNetwork;
    ctx.allowExternalProcesses = true;
    ctx.allowManagedLocalCad = true;
    ctx.allowScheduleRead = true;
    ctx.allowScheduleMutate = true;
    ctx.allowProjectMutate = true;
    ctx.allowTempFiles = true;
    ctx.allowBridgeWrites = false;
    ctx.isTrustedCaller = false;
    ctx.allowLegacyHiddenTools = false;
    ctx.trustedAllowedFolders = attachedFolders;
    return ctx;
}

AiToolExecutionContext AiToolExecutionContext::intersectWith(const AiToolExecutionContext &policyFloor) const
{
    if (policyFloor.mode == AiToolAccessMode::TrustedProgrammatic &&
        !policyFloor.fileBoundary.enforceBoundaries &&
        !policyFloor.fileBoundary.blockNetworkPaths) {
        return *this;
    }
    AiToolExecutionContext out = *this;
    if (policyFloor.mode == AiToolAccessMode::LocalPilot ||
        policyFloor.mode == AiToolAccessMode::ReadOnly) {
        out.mode = policyFloor.mode;
    }
    out.allowLocalExport = out.allowLocalExport && policyFloor.allowLocalExport;
    out.allowNetwork = out.allowNetwork && policyFloor.allowNetwork;
    out.allowExternalProcesses = out.allowExternalProcesses && policyFloor.allowExternalProcesses;
    out.allowManagedLocalCad = out.allowManagedLocalCad && policyFloor.allowManagedLocalCad;
    out.allowScheduleRead = out.allowScheduleRead && policyFloor.allowScheduleRead;
    out.allowScheduleMutate = out.allowScheduleMutate && policyFloor.allowScheduleMutate;
    out.allowProjectMutate = out.allowProjectMutate && policyFloor.allowProjectMutate;
    out.allowTempFiles = out.allowTempFiles && policyFloor.allowTempFiles;
    out.allowLegacyHiddenTools = out.allowLegacyHiddenTools && policyFloor.allowLegacyHiddenTools;
    out.isTrustedCaller = out.isTrustedCaller && policyFloor.isTrustedCaller;
    out.enforceChannelAllowlist = out.enforceChannelAllowlist || policyFloor.enforceChannelAllowlist;
    out.forceNoDbUpload = out.forceNoDbUpload || policyFloor.forceNoDbUpload;
    out.forceSandboxTempOnly = out.forceSandboxTempOnly || policyFloor.forceSandboxTempOnly;
    if (!out.allowProjectMutate) {
        out.allowBridgeWrites = false;
    }
    out.fileBoundary.blockNetworkPaths =
        out.fileBoundary.blockNetworkPaths || policyFloor.fileBoundary.blockNetworkPaths;
    if (policyFloor.fileBoundary.enforceBoundaries) {
        if (!out.fileBoundary.enforceBoundaries) {
            out.fileBoundary = policyFloor.fileBoundary;
            out.fileBoundary.blockNetworkPaths =
                out.fileBoundary.blockNetworkPaths || fileBoundary.blockNetworkPaths;
        } else {
            // With boundaries on, the attached folders may be read too, and the output folder may be written.
            const auto writable = [](const AiFileBoundaryContext &c) {
                return c.workspaceOutputRoot.isEmpty() ? c.allowedWriteRoots
                                                       : c.allowedWriteRoots + QStringList{c.workspaceOutputRoot};
            };
            const auto isInside = [](const QString &path, const QStringList &roots) {
                return !path.isEmpty() && commonRoots({path}, roots).contains(path);
            };
            out.fileBoundary.allowedReadRoots =
                commonRoots(fileBoundary.allowedReadRoots,
                            policyFloor.fileBoundary.allowedReadRoots + policyFloor.trustedAllowedFolders);
            out.fileBoundary.allowedWriteRoots =
                commonRoots(fileBoundary.allowedWriteRoots, policyFloor.fileBoundary.allowedWriteRoots);
            if (!isInside(fileBoundary.workspaceOutputRoot, writable(policyFloor.fileBoundary))) {
                const QString floorOutput = policyFloor.fileBoundary.workspaceOutputRoot;
                out.fileBoundary.workspaceOutputRoot =
                    isInside(floorOutput, writable(fileBoundary)) ? floorOutput : QString();
            }
            if (out.fileBoundary.tempWorkingRoot.isEmpty()) {
                out.fileBoundary.tempWorkingRoot = policyFloor.fileBoundary.tempWorkingRoot;
            }
            out.fileBoundary.allowTempReads =
                out.fileBoundary.allowTempReads && policyFloor.fileBoundary.allowTempReads;
            out.fileBoundary.allowTempWrites =
                out.fileBoundary.allowTempWrites && policyFloor.fileBoundary.allowTempWrites;
            out.fileBoundary.allowOverwriteExisting =
                out.fileBoundary.allowOverwriteExisting && policyFloor.fileBoundary.allowOverwriteExisting;
            out.fileBoundary.allowTransactionalInPlaceUpdate =
                out.fileBoundary.allowTransactionalInPlaceUpdate && policyFloor.fileBoundary.allowTransactionalInPlaceUpdate;
        }
    }
    if (trustedAllowedFolders.isEmpty()) {
        // Without boundaries "no folder attached" sets no limit. With them it grants nothing.
        if (!fileBoundary.enforceBoundaries) out.trustedAllowedFolders = policyFloor.trustedAllowedFolders;
    } else if (policyFloor.fileBoundary.enforceBoundaries || !policyFloor.trustedAllowedFolders.isEmpty()) {
        QStringList limit = policyFloor.trustedAllowedFolders;
        if (policyFloor.fileBoundary.enforceBoundaries) limit += policyFloor.fileBoundary.allowedReadRoots;
        out.trustedAllowedFolders = commonRoots(trustedAllowedFolders, limit);
        // No folder in common must not turn into "no folder attached, everything is allowed".
        if (out.trustedAllowedFolders.isEmpty()) out.fileBoundary.enforceBoundaries = true;
    }
    if (out.sessionSpillDir.isEmpty() && !policyFloor.sessionSpillDir.isEmpty()) {
        out.sessionSpillDir = policyFloor.sessionSpillDir;
    }
    return out;
}

bool AiToolAccessDecision::isEffectivelyReadOnly() const
{
    const AiToolEffects mutatingMask =
        AiToolEffect::ExportFile |
        AiToolEffect::MutateProject |
        AiToolEffect::ScheduleMutate |
        AiToolEffect::LegacyArbitraryScript |
        AiToolEffect::ExternalProcess;
    return (effects & mutatingMask) == AiToolEffect::None;
}

const QList<AiToolDescriptor> &AiToolAccessPolicy::coreToolDescriptors()
{
    static const QList<AiToolDescriptor> kDescriptors = []() {
        using E = AiToolEffect;
        QList<AiToolDescriptor> list;
        list.reserve(60);

        // ── Context & UI discovery ──────────────────────────────────────────
        list << makeDesc("get_context", "context", E::ReadInput, false, true, "Session context and host capabilities");
        list << makeDesc("get_domain_guide", "context", E::ReadInput, false, true, "Static domain glossary and guides");
        list << makeDesc("enable_tool_group", "context", E::None, false, true, "Expand progressive tool group visibility");
        list << makeDesc("request_tool_group", "context", E::None, false, true, "Alias of enable_tool_group: activate specialized tool groups such as cad_utilities");
        list << makeDesc("read_spilled_tool_output", "core", E::ReadInput, false, true, "Read a paged chunk of a spilled tool output from the current session");
        list << makeDesc("delegate_engineering_task", "runtime", E::ReadInput, false, false, "Delegate a bounded domain-neutral engineering sub-task to an isolated sub-agent");
        list << makeDesc("list_attached_folder", "context", E::ReadInput, false, true, "List files inside caller-attached folders");
        list << makeDesc("query_project_graph", "context", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Incremental SQLite/FTS5 project semantic graph search, impact analysis, and revision/health audit");
        list << makeDesc("ask_user_options", "ui", E::UiInteraction, false, true, "Present structured choice UI to user");

        // ── Scheduler ───────────────────────────────────────────────────────
        list << makeDesc("manage_schedule", "scheduler", E::ScheduleRead, false, false, "List or mutate local scheduled tasks");

        // ── Web (network) ───────────────────────────────────────────────────
        list << makeDesc("web_search", "web", E::Network, false, true, "External HTTP web search");
        list << makeDesc("search_web_images", "web", E::Network | E::CreateTempFile, false, true, "External HTTP image search + local preview download");
        list << makeDesc("fetch_web_page", "web", E::Network | E::CreateTempFile, false, true, "External HTTP page/document download");

        // ── Word / Office / PDF readers ─────────────────────────────────────
        list << makeDesc("read_document_content", "cad_office", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Read Office/PDF/OCR/DWG content");
        list << makeDesc("inspect_document_images", "cad_office", E::ReadInput | E::CreateTempFile, false, true, "Render PDF/image pages for inspection");
        list << makeDesc("inspect_word_structure", "cad_office", E::ReadInput | E::CreateTempFile, false, true, "Inspect DOCX/DOC/RTF structure");
        list << makeDesc("inspect_pdf_booklet", "documents", E::ReadInput, false, true, "Inspect PDF booklet compliance");
        list << makeDesc("inspect_excel_structure", "office", E::ReadInput | E::CreateTempFile, false, true, "Inspect XLSX/XLS structure and formulas");
        list << makeDesc("audit_excel_formulas", "office", E::ReadInput | E::CreateTempFile, false, true, "Audit XLSX/XLS formulas");

        // ── Engineering & BIM analysis ──────────────────────────────────────
        list << makeDesc("engineering_calc", "engineering", E::None, false, true, "Pure C++ engineering math and unit conversions");
        list << makeDesc("run_engineering_calc", "engineering", E::None, false, true, "Deterministic normative engineering calculator registry");
        list << makeDesc("solve_engineering_notebook", "engineering", E::None, false, true, "Sandboxed pure C++ engineering calculation notebook with matrices, solve_linear, solve_root, and SI units");
        list << makeDesc("verify_mep_graph", "engineering", E::None, false, true, "Extract MEP network graph and verify branches against normative calculation procedures");
        list << makeDesc("link_cross_source_revisions", "engineering", E::None, false, true, "Reconcile cross-source IFC/DWG/XLSX/PDF quantities with provenance and incremental discipline register");
        list << makeDesc("audit_normative_references", "engineering", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Audit normative references locally (optional online verify)");
        list << makeDesc("compare_document_versions", "engineering", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Compare two versions of DOCX/XLSX/DWG/PDF");
        list << makeDesc("audit_ifc_model", "bim", E::ReadInput, false, true, "Audit IFC model (optional XLSX report export)");
        list << makeDesc("extract_ifc_boq", "bim", E::ReadInput, false, true, "Extract IFC BOQ (optional XLSX export)");
        list << makeDesc("diff_ifc_models", "bim", E::ReadInput, false, true, "Compare two IFC models");
        list << makeDesc("detect_ifc_clashes", "bim", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "3D spatial clash detection on IFC models with optional BCF 2.1/3.0 export");
        list << makeDesc("build_ifc_from_twin", "bim", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Build OpenBIM IFC4 STEP model from project_twin.json");
        list << makeDesc("slice_ifc_to_dwg", "bim", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Slice 3D IFC plans, sections, and facades to 2D DWG");
        list << makeDesc("render_ifc_views", "bim", E::ReadInput | E::CreateTempFile, false, true, "Render headless multi-view PNGs from 3D IFC");
        list << makeDesc("inspect_step_iges", "bim", E::ReadInput | E::CreateTempFile | E::ExternalProcess, false, false, "Inspect or convert 3D STEP/IGES files via optional external FreeCAD/OpenCASCADE CLI");
        list << makeDesc("build_cad_3d", "bim", E::ReadInput | E::CreateTempFile | E::ExportFile | E::ExternalProcess, false, false, "Universal parametric 3D CAD & optional FreeCAD/CadQuery/build123d B-Rep builder with synchronized 2D DWG & Vision renders");
        list << makeDesc("inspect_project_twin", "bim", E::ReadInput, false, true, "Inspect Building IR v1 project_twin.json and compact digest");
        list << makeDesc("validate_project_twin", "bim", E::ReadInput, false, true, "Validate Building IR v1 project_twin.json against all 6 rules");
        list << makeDesc("save_project_twin", "bim", E::ReadInput, false, false, "Author, validate, update, or stamp Building IR v1 project_twin.json (or inspect schema via get_schema=true)");
        list << makeDesc("apply_twin_patch", "bim", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Atomically patch project_twin.json with owner_scope and base_ir_sha256 check");
        list << makeDesc("route_3d_connections", "bim", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Route orthogonal 3D connections between ports[] avoiding obstacles with clearances, corridors, slope, and auto interface_requests[]");
        list << makeDesc("diff_project_twin", "bim", E::ReadInput, false, true, "Compute semantic diff and stale artifacts between two project_twin.json versions");
        list << makeDesc("check_project_sync", "bim", E::ReadInput, false, true, "Check deliverable SHA-256 sync state against project_twin.json");
        list << makeDesc("build_dwg_from_twin", "bim", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Project validated project_twin.json deterministically to 2D DWG via Layer 1/2 engine");
        list << makeDesc("project_2d_elevations_and_sections", "bim", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Generate 2D architectural section(s) and 4 orthogonal facades DWG from validated project_twin.json");
        list << makeDesc("build_project_package_from_twin", "bim", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "One-call batch package from project_twin.json: full levels x disciplines DWG matrix, elevations/sections, IFC4, PDF album, IN_SYNC artifact stamps");
        list << makeDesc("extract_twin_from_dwg", "bim", E::ReadInput | E::ManagedLocalCad, false, false, "Extract partial/full project_twin.json (datums, rooms, contours, blocks, tables) from existing DWG file(s)");
        list << makeDesc("propagate_project_changes", "bim", E::ReadInput | E::ManagedLocalCad, false, false, "Execute or stage SYNC03 cascade updates from project_twin.json via AiDraftTransaction preserving non-IR_* user layers");
        list << makeDesc("plan_project_team", "bim", E::ReadInput, false, true, "Decompose project task into isolated AR/KR/MEP/NormController sub-tasks over project_twin.json");
        list << makeDesc("parse_expertise_remarks", "expertise", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Parse expertise remarks document");

        // ── DWG analysis (AiDwgCore managed local CAD) ──────────────────────
        list << makeDesc("inspect_dwg", "cad_office", E::ReadInput | E::ManagedLocalCad, false, true, "Inspect DWG/DXF via AiDwgCore");
        list << makeDesc("audit_dwg", "cad_office", E::ReadInput | E::ManagedLocalCad, false, true, "Audit DWG/DXF via AiDwgCore");
        list << makeDesc("render_dwg_preview", "cad_office", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Render DWG preview PNG (optional AutoCAD plot or export)");
        list << makeDesc("render_dwg_region", "cad_office", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Render DWG region PNG (optional PDF/SVG export)");
        list << makeDesc("query_dwg_spatial", "cad_office", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Spatial/topology/clash query via AiDwgCore");

        // ── DWG analysis with optional output / upload ──────────────────────
        list << makeDesc("diff_dwg_drawings", "cad_office", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, false, "Diff DWG revisions (optional revision clouds DWG + upload)");
        list << makeDesc("coordinate_project_drawings", "cad_office", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, false, "Cross-discipline DWG clash coordination (optional merged DWG + upload)");
        list << makeDesc("analyze_mep_network", "cad_office", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, false, "MEP network calculation (optional annotated DWG + upload)");
        list << makeDesc("extract_dwg_boq", "cad_office", E::ReadInput | E::ManagedLocalCad, false, false, "Extract DWG BOQ (optional GOST spec DWG + upload)");

        // ── Cross-document audit ────────────────────────────────────────────
        list << makeDesc("audit_project_consistency", "deliverables", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Cross-document package consistency audit (optional DOCX/XLSX export)");

        // ── Word / Excel / PDF / DWG mutators and generators ────────────────
        list << makeDesc("edit_word_document", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Edit existing Word document");
        list << makeDesc("review_word_document", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Add review comments and track changes to Word document");
        list << makeDesc("convert_to_pdf", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ExternalProcess, false, false, "Convert Office document to PDF via COM/LibreOffice");
        list << makeDesc("merge_word_documents", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Merge multiple Word documents");
        list << makeDesc("edit_excel_document", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Edit existing Excel workbook");
        list << makeDesc("edit_dwg_attributes", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Edit DWG block attributes");
        list << makeDesc("replace_dwg_text", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Replace DWG text and attributes");
        list << makeDesc("fix_dwg_layers", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Standardize DWG layers and properties");
        list << makeDesc("audit_purge_dwg", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Audit and purge DWG");
        list << makeDesc("manage_dwg_layer_state", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Export/inspect/apply AutoCAD Layer State (.las) natively via AiDwgCore");
        list << makeDesc("write_workspace_file", "cad_office", E::ExportFile | E::CreateTempFile, false, false, "Write any workspace file (text/base64, any extension) strictly inside attached folders");
        list << makeDesc("run_autocad_script", "cad_office", E::ReadInput | E::ExternalProcess | E::ExportFile | E::CreateTempFile, false, false, "Run arbitrary AutoCAD Core Console .scr/AutoLISP on an isolated DWG copy");
        list << makeDesc("manage_dwg_plot_style", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Inspect/export AutoCAD plot style tables (.ctb/.stb) natively");
        list << makeDesc("package_dwg_etransmit", "cad_office", E::ReadInput | E::CreateTempFile | E::ExportFile | E::ManagedLocalCad, false, false, "Package DWG with XRefs/rasters/support files into an ETRANSMIT ZIP");
        list << makeDesc("manage_dwg_tables", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Native multi-pass PURGE and DWG style/table/layout management");
        list << makeDesc("extract_dwg_data", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Native DATAEXTRACTION-style universal entity table extractor (CSV/JSON)");
        list << makeDesc("wblock_export_dwg", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Native WBLOCK exporter of selected entities to a clean DWG");
        list << makeDesc("inspect_cad_pattern", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Inspect/export AutoCAD .lin line types and .pat hatch patterns");
        list << makeDesc("build_dwg_drawing", "cad_office", E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Build new DWG drawing via AiDwgCore");
        list << makeDesc("modify_dwg_geometry", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Modify DWG geometry via AiDwgCore");
        list << makeDesc("convert_cad_bim", "cad_office", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, false, "Convert PDF/IFC/GIS or inspect IFC");
        list << makeDesc("publish_dwg_album", "cad_office", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad, false, false, "Publish multi-page PDF album from DWG");
        list << makeDesc("build_gost_docx", "cad_office", E::ExportFile | E::CreateTempFile, false, false, "Build GOST Word DOCX");
        list << makeDesc("build_expertise_response_docx", "expertise", E::ExportFile | E::CreateTempFile, false, false, "Build expertise response DOCX");
        list << makeDesc("merge_pdf_files", "documents", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Merge PDF and image files");
        list << makeDesc("build_excel_pro", "office", E::ExportFile | E::CreateTempFile, false, false, "Build formatted GOST Excel workbook");
        list << makeDesc("merge_excel_specs", "office", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Merge multiple Excel specifications");
        list << makeDesc("generate_iul_docx", "deliverables", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Generate GOST ИУЛ DOCX");
        list << makeDesc("assemble_expertise_booklet", "deliverables", E::ReadInput | E::ExportFile | E::CreateTempFile | E::ManagedLocalCad | E::ExternalProcess, false, false, "Assemble full expertise PDF booklet and ИУЛ");
        list << makeDesc("generate_word_redline", "word", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Compare two DOCX files and generate OOXML Track Changes Redline");
        list << makeDesc("recalculate_excel_formulas", "excel", E::ReadInput, false, true, "Evaluate Excel formulas locally and optionally apply targeted cell edits");
        list << makeDesc("read_pdf_pages", "expertise", E::ReadInput, false, true, "Read PDF pages with rotation normalization, cropped regions, and optional OCR");
        list << makeDesc("assemble_volume_release", "deliverables", E::ReadInput | E::ExportFile | E::CreateTempFile, false, false, "Assemble volume PDF package, sheet index, bookmarks, and SHA-256 manifest");
        list << makeDesc("search_workspace_files", "local_folders", E::ReadInput | E::CreateTempFile, false, true, "Index and FTS5-search workspace files via AiArchiveIndex");
        list << makeDesc("manage_project_knowledge", "local_folders", E::ReadInput | E::CreateTempFile, false, false, "Upsert/query/history/revert versioned project knowledge via AiProjectKnowledgeIndex");
        list << makeDesc("build_revision_change_register", "deliverables", E::ReadInput | E::CreateTempFile | E::ManagedLocalCad, false, true, "Build two-revision change register via AiChangeRegisterService (optional JSON/XLSX export)");

        // ── Hidden / Legacy tools (not exposed in core schema) ──────────────
        list << makeDesc("create_dwg_drawing", "cad_office",
                         E::LegacyArbitraryScript | E::ExternalProcess | E::ExportFile | E::CreateTempFile,
                         true, false, "Legacy arbitrary AutoCAD LISP/script tool");
        list << makeDesc("extract_dwg_spec_data", "cad_office",
                         E::ReadInput | E::ManagedLocalCad,
                         true, true, "Hidden legacy batch spec extractor");
        list << makeDesc("build_gost_xlsx", "cad_office",
                         E::ExportFile | E::CreateTempFile,
                         true, false, "Hidden legacy GOST XLSX generator");

        return list;
    }();
    return kDescriptors;
}

bool AiToolAccessPolicy::hasCoreDescriptor(const QString &toolName)
{
    for (const AiToolDescriptor &d : coreToolDescriptors()) {
        if (d.name == toolName) {
            return true;
        }
    }
    return false;
}

AiToolDescriptor AiToolAccessPolicy::descriptorForTool(const QString &toolName,
                                                       const QJsonArray &registeredToolDefs)
{
    for (const AiToolDescriptor &d : coreToolDescriptors()) {
        if (d.name == toolName) {
            return d;
        }
    }

    for (const QJsonValue &val : registeredToolDefs) {
        const QJsonObject def = val.toObject();
        if (def.value(QStringLiteral("name")).toString() == toolName) {
            AiToolDescriptor d;
            d.name = toolName;
            d.category = def.value(QStringLiteral("category")).toString();
            d.readOnlyByDefault = def.value(QStringLiteral("readOnly")).toBool(false);
            d.hiddenLegacy = false;
            if (toolName == QLatin1String("open_ui_view")) {
                d.baseEffects = AiToolEffect::UiInteraction | AiToolEffect::ReadInput;
            } else if (toolName == QLatin1String("open_plot_in_editor")) {
                d.baseEffects = AiToolEffect::UiInteraction | AiToolEffect::ReadInput;
            } else if (d.readOnlyByDefault) {
                d.baseEffects = AiToolEffect::ReadInput;
            } else {
                d.baseEffects = AiToolEffect::MutateProject;
            }
            return d;
        }
    }

    AiToolDescriptor unknown;
    unknown.name = toolName;
    unknown.readOnlyByDefault = false;
    unknown.baseEffects = AiToolEffect::None;
    return unknown;
}

QString AiToolAccessPolicy::normalizeScheduleAction(const QString &rawAction,
                                                    bool *isValidOut,
                                                    bool *implicitEnableSetOut,
                                                    bool *implicitEnableValOut)
{
    if (implicitEnableSetOut) *implicitEnableSetOut = false;
    if (implicitEnableValOut) *implicitEnableValOut = true;

    QString action = rawAction.trimmed().toLower();
    if (action.isEmpty() ||
        action == QLatin1String("list") ||
        action == QLatin1String("get") ||
        action == QLatin1String("show") ||
        action == QLatin1String("ls")) {
        if (isValidOut) *isValidOut = true;
        return QStringLiteral("list");
    }
    if (action == QLatin1String("create") ||
        action == QLatin1String("add") ||
        action == QLatin1String("schedule") ||
        action == QLatin1String("new")) {
        if (isValidOut) *isValidOut = true;
        return QStringLiteral("create");
    }
    if (action == QLatin1String("update") ||
        action == QLatin1String("edit") ||
        action == QLatin1String("modify")) {
        if (isValidOut) *isValidOut = true;
        return QStringLiteral("update");
    }
    if (action == QLatin1String("pause") ||
        action == QLatin1String("disable")) {
        if (isValidOut) *isValidOut = true;
        if (implicitEnableSetOut) *implicitEnableSetOut = true;
        if (implicitEnableValOut) *implicitEnableValOut = false;
        return QStringLiteral("update");
    }
    if (action == QLatin1String("resume") ||
        action == QLatin1String("enable")) {
        if (isValidOut) *isValidOut = true;
        if (implicitEnableSetOut) *implicitEnableSetOut = true;
        if (implicitEnableValOut) *implicitEnableValOut = true;
        return QStringLiteral("update");
    }
    if (action == QLatin1String("delete") ||
        action == QLatin1String("remove") ||
        action == QLatin1String("cancel") ||
        action == QLatin1String("rm")) {
        if (isValidOut) *isValidOut = true;
        return QStringLiteral("delete");
    }
    if (action == QLatin1String("run_now") ||
        action == QLatin1String("trigger") ||
        action == QLatin1String("run") ||
        action == QLatin1String("test")) {
        if (isValidOut) *isValidOut = true;
        return QStringLiteral("run_now");
    }
    if (action == QLatin1String("list_checkpoints") ||
        action == QLatin1String("checkpoints")) {
        if (isValidOut) *isValidOut = true;
        return QStringLiteral("list_checkpoints");
    }

    if (isValidOut) *isValidOut = false;
    return action;
}

const QStringList &AiToolAccessPolicy::knownChannels()
{
    static const QStringList kChannels = {
        QStringLiteral("programmatic"),
        QStringLiteral("trusted_api"),
        QStringLiteral("interactive_chat"),
        QStringLiteral("chat"),
        QStringLiteral("cli_headless"),
        QStringLiteral("eval"),
        QStringLiteral("bridge"),
        QStringLiteral("scheduler"),
        QStringLiteral("plan_review"),
        QStringLiteral("plan_apply"),
        QStringLiteral("local_pilot"),
        QStringLiteral("local_pilot_trusted"),
        QStringLiteral("forced_local_pilot"),
        QStringLiteral("readonly"),
        QStringLiteral("test_harness")
    };
    return kChannels;
}

bool AiToolAccessPolicy::isKnownChannel(const QString &channel)
{
    const QString clean = channel.trimmed().toLower();
    if (clean.isEmpty()) {
        return false;
    }
    return knownChannels().contains(clean);
}

QJsonObject AiToolAccessPolicy::stripReservedServiceArgs(const QJsonObject &rawArgs,
                                                         QStringList *strippedKeysOut)
{
    QJsonObject clean;
    for (auto it = rawArgs.constBegin(); it != rawArgs.constEnd(); ++it) {
        if (it.key().startsWith(QLatin1Char('_')) || it.key() == QLatin1String("run_id")) {
            if (strippedKeysOut) {
                strippedKeysOut->append(it.key());
            }
            continue;
        }
        clean.insert(it.key(), it.value());
    }
    return clean;
}

QStringList AiToolAccessPolicy::effectNames(AiToolEffects effects)
{
    QStringList out;
    auto addIf = [&](AiToolEffect flag, const char *label) {
        if (effects.testFlag(flag)) {
            out.append(QString::fromLatin1(label));
        }
    };
    addIf(AiToolEffect::ReadInput, "ReadInput");
    addIf(AiToolEffect::CreateTempFile, "CreateTempFile");
    addIf(AiToolEffect::ExportFile, "ExportFile");
    addIf(AiToolEffect::MutateProject, "MutateProject");
    addIf(AiToolEffect::ScheduleRead, "ScheduleRead");
    addIf(AiToolEffect::ScheduleMutate, "ScheduleMutate");
    addIf(AiToolEffect::Network, "Network");
    addIf(AiToolEffect::ExternalProcess, "ExternalProcess");
    addIf(AiToolEffect::ManagedLocalCad, "ManagedLocalCad");
    addIf(AiToolEffect::LegacyArbitraryScript, "LegacyArbitraryScript");
    addIf(AiToolEffect::UiInteraction, "UiInteraction");
    return out;
}

QString AiToolAccessPolicy::accessModeName(AiToolAccessMode mode)
{
    switch (mode) {
    case AiToolAccessMode::TrustedProgrammatic: return QStringLiteral("TrustedProgrammatic");
    case AiToolAccessMode::InteractivePlanStaging: return QStringLiteral("InteractivePlanStaging");
    case AiToolAccessMode::InteractiveAskBeforeWrite: return QStringLiteral("InteractiveAskBeforeWrite");
    case AiToolAccessMode::InteractiveAutonomous: return QStringLiteral("InteractiveAutonomous");
    case AiToolAccessMode::ReadOnly: return QStringLiteral("ReadOnly");
    case AiToolAccessMode::LocalPilot: return QStringLiteral("LocalPilot");
    case AiToolAccessMode::EvalSandbox: return QStringLiteral("EvalSandbox");
    case AiToolAccessMode::ExternalBridge: return QStringLiteral("ExternalBridge");
    }
    return QStringLiteral("Unknown");
}

AiToolEffects AiToolAccessPolicy::evaluateEffects(const QString &toolName,
                                                  const QJsonObject &normalizedArgs,
                                                  const QJsonArray &registeredToolDefs)
{
    const AiToolDescriptor desc = descriptorForTool(toolName, registeredToolDefs);
    AiToolEffects eff = desc.baseEffects;

    if (toolName == QLatin1String("read_spilled_tool_output")
        || (toolName == QLatin1String("read_document_content")
            && normalizedArgs.contains(QStringLiteral("spill_id")))) {
        return AiToolEffect::ReadInput;
    }

    if (toolName == QLatin1String("delegate_engineering_task")) {
        if (normalizedArgs.value(QStringLiteral("allow_writes")).toBool(false)) {
            return AiToolEffect::ReadInput | AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        return AiToolEffect::ReadInput;
    }

    if (toolName == QLatin1String("manage_schedule")) {
        bool validAction = false;
        const QString act = normalizeScheduleAction(
            normalizedArgs.value(QStringLiteral("action")).toString(), &validAction);
        if (validAction && (act == QLatin1String("list") || act == QLatin1String("list_checkpoints"))) {
            return AiToolEffect::ScheduleRead;
        }
        return AiToolEffect::ScheduleMutate;
    }

    if (toolName == QLatin1String("manage_dwg_layer_state")) {
        const QString act = normalizedArgs.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (act == QLatin1String("inspect")) {
            return AiToolEffect::ReadInput;
        }
        return AiToolEffect::ReadInput | AiToolEffect::ExportFile | AiToolEffect::CreateTempFile | AiToolEffect::ManagedLocalCad;
    }

    if (toolName == QLatin1String("manage_dwg_plot_style")) {
        const QString act = normalizedArgs.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (act == QLatin1String("inspect")) return AiToolEffect::ReadInput;
        return AiToolEffect::ReadInput | AiToolEffect::ExportFile | AiToolEffect::CreateTempFile | AiToolEffect::ManagedLocalCad;
    }

    if (toolName == QLatin1String("manage_dwg_tables")) {
        const QString act = normalizedArgs.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (act == QLatin1String("list")) return AiToolEffect::ReadInput;
        return AiToolEffect::ReadInput | AiToolEffect::ExportFile | AiToolEffect::CreateTempFile | AiToolEffect::ManagedLocalCad;
    }

    if (toolName == QLatin1String("extract_dwg_data")) {
        AiToolEffects e = AiToolEffect::ReadInput;
        if (hasNonEmptyStr(normalizedArgs, "output_csv_path") || hasNonEmptyStr(normalizedArgs, "output_json_path")) {
            e |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        return e;
    }

    if (toolName == QLatin1String("compare_document_versions") || toolName == QLatin1String("diff_ifc_models")) {
        const bool writes = hasNonEmptyStr(normalizedArgs, "output_diff_pdf") || hasNonEmptyStr(normalizedArgs, "output_bcf_path") ||
                            hasNonEmptyStr(normalizedArgs, "export_dxf_path");
        return writes ? eff | AiToolEffect::ExportFile : eff;
    }

    if (toolName == QLatin1String("inspect_cad_pattern")) {
        const QString act = normalizedArgs.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (act == QLatin1String("export") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            return AiToolEffect::ReadInput | AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        return AiToolEffect::ReadInput;
    }

    if (toolName == QLatin1String("search_workspace_files") || toolName == QLatin1String("manage_project_knowledge")) {
        // The search index is a cache of the program. A named database is a file, and a stored note reaches later chats.
        const QString action = normalizedArgs.value(QStringLiteral("action")).toString().trimmed().toLower();
        const bool writes = hasNonEmptyStr(normalizedArgs, "db_path") || action == QLatin1String("upsert") ||
                            action == QLatin1String("revert");
        return writes ? eff | AiToolEffect::ExportFile : eff;
    }

    if (toolName == QLatin1String("inspect_pdf_booklet")) {
        if (hasNonEmptyStr(normalizedArgs, "export_dxf_path") ||
            hasNonEmptyStr(normalizedArgs, "output_diff_pdf") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        if (hasNonEmptyStr(normalizedArgs, "compare_with_path")) {
            eff |= AiToolEffect::CreateTempFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("audit_project_consistency")) {
        if (normalizedArgs.value(QStringLiteral("generate_report_docx")).toBool(false) ||
            normalizedArgs.value(QStringLiteral("generate_report_xlsx")).toBool(false) ||
            hasNonEmptyStr(normalizedArgs, "report_docx_path") ||
            hasNonEmptyStr(normalizedArgs, "report_xlsx_path") ||
            hasNonEmptyStr(normalizedArgs, "export_report_docx") ||
            hasNonEmptyStr(normalizedArgs, "export_report_xlsx") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("build_revision_change_register")) {
        if (hasNonEmptyStr(normalizedArgs, "output_json_path") ||
            hasNonEmptyStr(normalizedArgs, "output_xlsx_path") ||
            hasNonEmptyStr(normalizedArgs, "output_xlsx") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("audit_ifc_model")) {
        if (hasNonEmptyStr(normalizedArgs, "export_report_xlsx") ||
            hasNonEmptyStr(normalizedArgs, "output_xlsx") ||
            hasNonEmptyStr(normalizedArgs, "output_bcf_path") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("web_search")) {
        if (hasNonEmptyStr(normalizedArgs, "url")) eff |= AiToolEffect::CreateTempFile; // downloaded document
        return eff;
    }

    if (toolName == QLatin1String("extract_ifc_boq")) {
        if (hasNonEmptyStr(normalizedArgs, "output_xlsx") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("render_ifc_views")) {
        if (hasNonEmptyStr(normalizedArgs, "output_dir") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("inspect_step_iges")) {
        const QString mode = normalizedArgs.value(QStringLiteral("mode")).toString(QStringLiteral("inspect")).trimmed().toLower();
        if (mode == QLatin1String("capabilities")) {
            return AiToolEffect::None;
        }
        const QString fp = normalizedArgs.value(QStringLiteral("file_path")).toString().trimmed();
        const bool isStepFile = fp.endsWith(QStringLiteral(".step"), Qt::CaseInsensitive) ||
                                fp.endsWith(QStringLiteral(".stp"), Qt::CaseInsensitive);
        const QString cli = normalizedArgs.value(QStringLiteral("adapter_cli_path")).toString().trimmed();
        const bool explicitNative = cli.compare(QLatin1String("__none__"), Qt::CaseInsensitive) == 0 ||
                                    cli.compare(QLatin1String("native"), Qt::CaseInsensitive) == 0 ||
                                    (cli.isEmpty() && normalizedArgs.value(QStringLiteral("skip_system_discovery")).toBool(false));
        if (isStepFile && explicitNative) {
            eff &= ~AiToolEffects(AiToolEffect::ExternalProcess);
        }
        if ((!mode.isEmpty() && mode != QLatin1String("inspect")) ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile;
            if (mode == QLatin1String("convert_to_dwg") || mode == QLatin1String("convert_to_dxf")) {
                eff |= AiToolEffect::ManagedLocalCad;
            }
        }
        return eff;
    }

    if (toolName == QLatin1String("build_cad_3d")) {
        QString mode = normalizedArgs.value(QStringLiteral("mode")).toString().trimmed().toLower();
        if (mode.isEmpty()) {
            if (hasNonEmptyStr(normalizedArgs, "script")) {
                mode = QStringLiteral("execute_script");
            } else if (!normalizedArgs.value(QStringLiteral("parts")).toArray().isEmpty()) {
                mode = QStringLiteral("build_parametric");
            } else {
                mode = QStringLiteral("capabilities");
            }
        }
        if (mode == QLatin1String("capabilities")) {
            return AiToolEffect::None;
        }
        if (mode == QLatin1String("build_parametric")) {
            return AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        return AiToolEffect::ExternalProcess | AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
    }

    if (toolName == QLatin1String("recalculate_excel_formulas")) {
        if (hasNonEmptyStr(normalizedArgs, "output_path") ||
            !normalizedArgs.value(QStringLiteral("edits")).toArray().isEmpty()) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("audit_normative_references")) {
        if (normalizedArgs.value(QStringLiteral("verify_online")).toBool(false)) {
            eff |= AiToolEffect::Network;
        }
        return eff;
    }

    if (toolName == QLatin1String("render_dwg_preview")) {
        if (normalizedArgs.value(QStringLiteral("use_autocad_plot")).toBool(false)) {
            eff |= AiToolEffect::ExternalProcess;
        }
        if (hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("render_dwg_region")) {
        const QString ef = normalizedArgs.value(QStringLiteral("export_format")).toString().trimmed().toLower();
        if (ef == QLatin1String("pdf") || ef == QLatin1String("svg") || ef == QLatin1String("both") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("diff_dwg_drawings")) {
        if (normalizedArgs.value(QStringLiteral("add_revision_clouds")).toBool(false) ||
            hasNonEmptyStr(normalizedArgs, "output_revcloud_path") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile;
        }
        if (hasUploadTargetArgs(normalizedArgs, false)) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::MutateProject;
        }
        return eff;
    }

    if (toolName == QLatin1String("coordinate_project_drawings")) {
        if (normalizedArgs.value(QStringLiteral("save_merged_dwg")).toBool(false) ||
            hasNonEmptyStr(normalizedArgs, "output_dwg") ||
            hasNonEmptyStr(normalizedArgs, "output_merged_dwg") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile;
        }
        if (hasUploadTargetArgs(normalizedArgs, false)) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::MutateProject;
        }
        return eff;
    }

    if (toolName == QLatin1String("analyze_mep_network")) {
        if (normalizedArgs.value(QStringLiteral("annotate_dwg")).toBool(false) ||
            hasNonEmptyStr(normalizedArgs, "output_annotated_dwg") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile;
        }
        if (hasUploadTargetArgs(normalizedArgs, false)) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::MutateProject;
        }
        return eff;
    }

    if (toolName == QLatin1String("extract_dwg_boq")) {
        if (normalizedArgs.value(QStringLiteral("generate_spec_dwg")).toBool(false) ||
            hasNonEmptyStr(normalizedArgs, "output_spec_dwg") ||
            hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        if (hasUploadTargetArgs(normalizedArgs, false)) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile | AiToolEffect::MutateProject;
        }
        return eff;
    }

    if (toolName == QLatin1String("extract_twin_from_dwg")) {
        if (hasNonEmptyStr(normalizedArgs, "output_path")) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("save_project_twin")) {
        if (normalizedArgs.value(QStringLiteral("get_schema")).toBool(false)) {
            return AiToolEffect::ReadInput;
        }
        eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        return eff;
    }

    if (toolName == QLatin1String("propagate_project_changes")) {
        if (normalizedArgs.value(QStringLiteral("apply")).toBool(false)) {
            eff |= AiToolEffect::ExportFile | AiToolEffect::CreateTempFile;
        } else if (normalizedArgs.value(QStringLiteral("stage_only")).toBool(false)) {
            eff |= AiToolEffect::CreateTempFile;
        }
        return eff;
    }

    if (toolName == QLatin1String("publish_dwg_album")) {
        if (hasUploadTargetArgs(normalizedArgs, false)) {
            eff |= AiToolEffect::MutateProject;
        }
        return eff;
    }

    if (toolName == QLatin1String("convert_cad_bim")) {
        const QString mode = normalizedArgs.value(QStringLiteral("mode")).toString().trimmed().toLower();
        if (mode == QLatin1String("ifc_inspect")) {
            return AiToolEffect::ReadInput;
        }
        eff |= AiToolEffect::ExportFile;
        if (hasUploadTargetArgs(normalizedArgs, true)) {
            eff |= AiToolEffect::MutateProject;
        }
        return eff;
    }

    if (toolName == QLatin1String("convert_to_pdf")) {
        if (hasUploadTargetArgs(normalizedArgs, true)) {
            eff |= AiToolEffect::MutateProject;
        }
        return eff;
    }

    if (toolName == QLatin1String("edit_word_document") ||
        toolName == QLatin1String("review_word_document") ||
        toolName == QLatin1String("merge_word_documents") ||
        toolName == QLatin1String("build_gost_docx") ||
        toolName == QLatin1String("build_expertise_response_docx") ||
        toolName == QLatin1String("generate_iul_docx") ||
        toolName == QLatin1String("edit_excel_document") ||
        toolName == QLatin1String("build_excel_pro") ||
        toolName == QLatin1String("merge_excel_specs") ||
        toolName == QLatin1String("merge_pdf_files") ||
        toolName == QLatin1String("assemble_expertise_booklet")) {
        if (normalizedArgs.value(QStringLiteral("also_export_pdf")).toBool(false) ||
            normalizedArgs.value(QStringLiteral("iul_to_pdf")).toBool(false)) {
            eff |= AiToolEffect::ExternalProcess;
        }
        const bool projectIdIsUploadTarget =
            (toolName == QLatin1String("merge_word_documents") ||
             toolName == QLatin1String("build_gost_docx") ||
             toolName == QLatin1String("build_expertise_response_docx") ||
             toolName == QLatin1String("generate_iul_docx") ||
             toolName == QLatin1String("build_excel_pro") ||
             toolName == QLatin1String("merge_excel_specs"));
        if (hasUploadTargetArgs(normalizedArgs, projectIdIsUploadTarget)) {
            eff |= AiToolEffect::MutateProject;
        }
        return eff;
    }

    if (toolName == QLatin1String("edit_dwg_attributes") ||
        toolName == QLatin1String("replace_dwg_text") ||
        toolName == QLatin1String("fix_dwg_layers") ||
        toolName == QLatin1String("audit_purge_dwg") ||
        toolName == QLatin1String("modify_dwg_geometry") ||
        toolName == QLatin1String("build_dwg_drawing") ||
        toolName == QLatin1String("build_dwg_from_twin") ||
        toolName == QLatin1String("project_2d_elevations_and_sections")) {
        if (normalizedArgs.value(QStringLiteral("use_autocad")).toBool(false)) {
            eff |= AiToolEffect::ExternalProcess;
        }
        const bool projectIdIsUploadTarget =
            (toolName == QLatin1String("build_dwg_drawing") ||
             toolName == QLatin1String("build_dwg_from_twin") ||
             toolName == QLatin1String("project_2d_elevations_and_sections"));
        if (hasUploadTargetArgs(normalizedArgs, projectIdIsUploadTarget)) {
            eff |= AiToolEffect::MutateProject;
        }
        return eff;
    }

    if (toolName == QLatin1String("open_plot_in_editor")) {
        const QString m = normalizedArgs.value(QStringLiteral("mode")).toString(QStringLiteral("view")).trimmed().toLower();
        if (m == QLatin1String("edit")) {
            return AiToolEffect::UiInteraction | AiToolEffect::MutateProject;
        }
        return AiToolEffect::UiInteraction | AiToolEffect::ReadInput;
    }

    return eff;
}

AiToolAccessDecision AiToolAccessPolicy::evaluate(const QString &toolName,
                                                  const QJsonObject &rawArgs,
                                                  const AiToolExecutionContext &ctx,
                                                  const QJsonArray &registeredToolDefs)
{
    AiToolAccessDecision dec;
    dec.toolName = toolName;
    dec.accessModeName = accessModeName(ctx.mode);

    if (ctx.enforceChannelAllowlist && !isKnownChannel(ctx.channel)) {
        dec.denialCode = QStringLiteral("unknown_channel");
        dec.denialReason = QStringLiteral("Неизвестный или неразрешённый канал запуска инструмента: '%1'.").arg(ctx.channel);
        return dec;
    }

    QJsonObject sanitized = rawArgs;
    if (!ctx.isTrustedCaller) {
        sanitized = stripReservedServiceArgs(rawArgs, &dec.strippedReservedKeys);
    }

    dec.normalizedArgs = AiAgentService::normalizeToolArguments(toolName, sanitized);

    const AiToolDescriptor coreOrProviderDesc = descriptorForTool(toolName, registeredToolDefs);
    dec.hiddenLegacy = coreOrProviderDesc.hiddenLegacy;

    for (const QJsonValue &val : registeredToolDefs) {
        if (val.toObject().value(QStringLiteral("name")).toString() == toolName) {
            dec.registered = true;
            break;
        }
    }

    auto buildEffectiveArgs = [&]() {
        QJsonObject eff = dec.normalizedArgs;
        eff.insert(QStringLiteral("_access_mode"), accessModeName(ctx.mode));
        eff.insert(QStringLiteral("_channel"), ctx.channel);
        if (!ctx.trustedAllowedFolders.isEmpty()) {
            eff.insert(QStringLiteral("_allowed_folders"), QJsonArray::fromStringList(ctx.trustedAllowedFolders));
        }
        if (ctx.forceNoDbUpload) {
            eff.insert(QStringLiteral("_no_db_upload"), true);
        }
        if (ctx.forceSandboxTempOnly) {
            eff.insert(QStringLiteral("_sandbox_temp_only"), true);
        }
        if (!ctx.continuedFromDraft.isEmpty()) {
            eff.insert(QStringLiteral("_continued_from_draft"), ctx.continuedFromDraft);
        }
        if (!ctx.sessionSpillDir.isEmpty()) {
            eff.insert(QStringLiteral("_spill_dir"), ctx.sessionSpillDir);
        }
        return eff;
    };

    // 1. Block legacy/hidden tools explicitly in agent/policy evaluation
    if (dec.hiddenLegacy) {
        dec.effects = coreOrProviderDesc.baseEffects;
        if (!(ctx.isTrustedCaller && ctx.allowLegacyHiddenTools)) {
            if (toolName == QLatin1String("create_dwg_drawing")) {
                dec.denialCode = QStringLiteral("legacy_tool_forbidden");
                dec.denialReason = QStringLiteral(
                    "Операция «create_dwg_drawing» (произвольный CAD-скрипт) отключена в политике безопасности инструментов. "
                    "Используйте контролируемый автономный инструмент «build_dwg_drawing».");
            } else {
                dec.denialCode = QStringLiteral("hidden_tool_forbidden");
                dec.denialReason = QStringLiteral(
                    "Скрытый устаревший инструмент «%1» недоступен в выбранном режиме доступа.").arg(toolName);
            }
            return dec;
        }
    }

    // 2. Reject unknown/unregistered tools unless explicitly allowed hidden legacy
    if (!dec.registered && !dec.hiddenLegacy) {
        const QStringList hints = AiAgentService::suggestSimilarToolNames(toolName, 3);
        const QString hintStr = hints.isEmpty()
            ? QString()
            : QStringLiteral(" Ближайшие доступные инструменты: %1. Если нужная группа ещё не подключена, вызовите enable_tool_group.")
                  .arg(hints.join(QStringLiteral(", ")));
        dec.denialCode = QStringLiteral("unknown_tool");
        dec.denialReason = QStringLiteral("Неизвестный или незарегистрированный инструмент: %1.%2").arg(toolName, hintStr);
        return dec;
    }

    // 3. Argument-level validation before capability checks
    if (toolName == QLatin1String("manage_schedule")) {
        bool validAction = false;
        const QString rawAction = dec.normalizedArgs.value(QStringLiteral("action")).toString();
        normalizeScheduleAction(rawAction, &validAction);
        if (!validAction) {
            dec.denialCode = QStringLiteral("invalid_tool_argument");
            dec.denialReason = QStringLiteral(
                "Неизвестное действие расписания «%1». Допустимые действия: create, list, update, delete, run_now.")
                .arg(rawAction);
            return dec;
        }
    } else if (toolName == QLatin1String("modify_dwg_geometry")) {
        QString writeErr;
        if (!AiContractValidator::validateWriteActionRequest(toolName, QString(), dec.normalizedArgs, &writeErr)) {
            dec.denialCode = QStringLiteral("incompatible_write_action");
            dec.denialReason = writeErr;
            return dec;
        }
    }

    // 4. Evaluate concrete side effects for tool + arguments
    dec.effects = evaluateEffects(toolName, dec.normalizedArgs, registeredToolDefs);

    // ECO03: arbitrary AutoCAD Core Console scripts are allowed ONLY in the interactive
    // chat (Autonomous immediately / PlanStaging after approval) or trusted programmatic API.
    // Background cron, Bridge/MCP, Eval sandbox, LocalPilot and ReadOnly channels stay locked.
    if (runsModelCode(toolName, dec.effects)) {
        const QString ch = ctx.channel.trimmed().toLower();
        const bool forbiddenChannel = (ch == QLatin1String("scheduler") || ch == QLatin1String("bridge") ||
                                       ch == QLatin1String("eval") || ch == QLatin1String("local_pilot") ||
                                       ch == QLatin1String("local_pilot_trusted") || ch == QLatin1String("forced_local_pilot") ||
                                       ch == QLatin1String("readonly") || ch == QLatin1String("cli_headless") ||
                                       ch == QLatin1String("plan_review"));
        const bool interactiveMode = (ctx.mode == AiToolAccessMode::InteractiveAutonomous ||
                                      ctx.mode == AiToolAccessMode::InteractivePlanStaging ||
                                      ctx.mode == AiToolAccessMode::InteractiveAskBeforeWrite);
        const bool interactiveChannel = (ch == QLatin1String("chat") || ch == QLatin1String("interactive_chat") ||
                                         ch == QLatin1String("plan_apply"));
        const bool trustedDirect = (ctx.mode == AiToolAccessMode::TrustedProgrammatic && !forbiddenChannel);
        if (!forbiddenChannel && ((interactiveMode && interactiveChannel) || trustedDirect)) {
            // allowed — continue with normal capability checks (export/temp/external process flags).
        } else {
            dec.denialCode = QStringLiteral("external_process_forbidden");
            dec.denialReason = QStringLiteral(
                "Запуск произвольного сценария (%3) запрещён в текущем режиме доступа «%1» (канал %2). "
                "Он разрешён только в интерактивном чате после подтверждения.")
                .arg(accessModeName(ctx.mode), ctx.channel, toolName);
            return dec;
        }
    }

    // 5. Enforce capabilities in a fixed deterministic order so denial codes & messages
    //    are identical across direct calls, background preparation, bridge, eval, and UI.
    if (dec.effects.testFlag(AiToolEffect::LegacyArbitraryScript) &&
        !(ctx.isTrustedCaller && ctx.allowLegacyHiddenTools)) {
        dec.denialCode = QStringLiteral("legacy_tool_forbidden");
        dec.denialReason = QStringLiteral(
            "Операция «%1» использует произвольный внешний CAD-скрипт и запрещена политикой доступа.")
            .arg(toolName);
        return dec;
    }
    if (dec.effects.testFlag(AiToolEffect::Network) && !ctx.allowNetwork) {
        dec.denialCode = QStringLiteral("network_disabled");
        dec.denialReason = QStringLiteral(
            "Сетевые операции для инструмента «%1» запрещены в текущем режиме доступа.")
            .arg(toolName);
        return dec;
    }
    if (dec.effects.testFlag(AiToolEffect::MutateProject) && !ctx.allowProjectMutate) {
        dec.denialCode = QStringLiteral("project_mutation_forbidden");
        dec.denialReason = QStringLiteral(
            "Изменение проекта или загрузка документов для инструмента «%1» запрещены в текущем режиме доступа.")
            .arg(toolName);
        return dec;
    }
    if (dec.effects.testFlag(AiToolEffect::ScheduleMutate) && !ctx.allowScheduleMutate) {
        dec.denialCode = QStringLiteral("schedule_mutation_forbidden");
        dec.denialReason = QStringLiteral(
            "Изменение или запуск расписаний («%1») запрещены в текущем режиме доступа; разрешён только просмотр (action=\"list\").")
            .arg(toolName);
        return dec;
    }
    if (dec.effects.testFlag(AiToolEffect::ScheduleRead) && !ctx.allowScheduleRead) {
        dec.denialCode = QStringLiteral("schedule_read_forbidden");
        dec.denialReason = QStringLiteral(
            "Чтение расписаний («%1») запрещено в текущем режиме доступа.")
            .arg(toolName);
        return dec;
    }
    if (dec.effects.testFlag(AiToolEffect::ExternalProcess) && !ctx.allowExternalProcesses) {
        dec.denialCode = QStringLiteral("external_process_forbidden");
        dec.denialReason = QStringLiteral(
            "Запуск внешнего процесса (COM/AutoCAD/LibreOffice) для инструмента «%1» запрещён в текущем режиме доступа.")
            .arg(toolName);
        return dec;
    }
    if (dec.effects.testFlag(AiToolEffect::ManagedLocalCad) && !ctx.allowManagedLocalCad) {
        dec.denialCode = QStringLiteral("local_cad_forbidden");
        dec.denialReason = QStringLiteral(
            "Локальный CAD-обработчик для инструмента «%1» запрещён в текущем режиме доступа.")
            .arg(toolName);
        return dec;
    }
    if (dec.effects.testFlag(AiToolEffect::ExportFile) && !ctx.allowLocalExport) {
        dec.denialCode = QStringLiteral("local_export_forbidden");
        dec.denialReason = QStringLiteral(
            "Создание или экспорт выходного файла для инструмента «%1» запрещены в текущем режиме доступа.")
            .arg(toolName);
        return dec;
    }
    if (dec.effects.testFlag(AiToolEffect::CreateTempFile) && !ctx.allowTempFiles) {
        dec.denialCode = QStringLiteral("temp_file_forbidden");
        dec.denialReason = QStringLiteral(
            "Создание временных файлов для инструмента «%1» запрещено в текущем режиме доступа.")
            .arg(toolName);
        return dec;
    }

    // A model must not choose which program is started.
    if (!ctx.isTrustedCaller) {
        const QString adapter = dec.normalizedArgs.value(QStringLiteral("adapter_cli_path")).toString().trimmed();
        const bool off = adapter.compare(QLatin1String("__none__"), Qt::CaseInsensitive) == 0 ||
                         adapter.compare(QLatin1String("disabled"), Qt::CaseInsensitive) == 0;
        // "capabilities" only looks whether the file exists.
        const bool runs = dec.normalizedArgs.value(QStringLiteral("mode")).toString().trimmed().compare(
                              QLatin1String("capabilities"), Qt::CaseInsensitive) != 0;
        if (!adapter.isEmpty() && !off && runs) {
            dec.denialCode = QStringLiteral("program_path_forbidden");
            dec.denialReason = QStringLiteral(
                "Путь к программе (adapter_cli_path) нельзя задать из чата: её укажет администратор переменной среды "
                "AICORE_MECH3D_CLI. Повторите вызов без adapter_cli_path.");
            return dec;
        }
        const QString console = dec.normalizedArgs.value(QStringLiteral("autocad_console_path")).toString().trimmed();
        const QString consoleCanon = AiFileBoundaryPolicy::resolveCanonicalPath(console, false);
        QStringList writable{AiFileBoundaryPolicy::resolveCanonicalPath(QDir::tempPath(), false)};
        for (const QString &f : ctx.trustedAllowedFolders) writable << AiFileBoundaryPolicy::resolveCanonicalPath(f, false);
        writable.removeAll(QString());
        if (QFileInfo(console).isFile() &&
            (consoleCanon.isEmpty() || AiFileBoundaryPolicy::isCanonicalPathInsideRoots(consoleCanon, writable))) {
            dec.denialCode = QStringLiteral("program_path_forbidden");
            dec.denialReason = QStringLiteral(
                "autocad_console_path указывает на рабочую, временную или сетевую папку. Программу оттуда запускать нельзя; "
                "повторите вызов без autocad_console_path.");
            return dec;
        }
    }

    // With an attached folder the boundary check below does this.
    if (!ctx.isTrustedCaller && !ctx.fileBoundary.enforceBoundaries && !ctx.fileBoundary.allowOverwriteExisting &&
        !ctx.fileBoundary.allowTransactionalInPlaceUpdate &&
        ctx.channel == QLatin1String("chat") && ctx.mode != AiToolAccessMode::InteractivePlanStaging) {
        QList<AiFileBoundaryPathEntry> reads, writes;
        AiFileBoundaryPolicy::extractToolPaths(toolName, dec.normalizedArgs, reads, writes);
        const QStringList ownTemp{AiFileBoundaryPolicy::resolveCanonicalPath(QDir::tempPath() + QStringLiteral("/vproject_ai"), false)};
        // Files a tool puts into a folder under the given name.
        const QString name = dec.normalizedArgs.value(QStringLiteral("name")).toString().trimmed();
        const QString dir = dec.normalizedArgs.value(QStringLiteral("output_dir")).toString().trimmed();
        if (!name.isEmpty() && !dir.isEmpty()) {
            for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::Files | QDir::Hidden)) {
                if (fi.completeBaseName().compare(name, Qt::CaseInsensitive) == 0) {
                    writes.append(AiFileBoundaryPathEntry{QStringLiteral("output_dir"), fi.absoluteFilePath(), true});
                }
            }
        }
        for (const AiFileBoundaryPathEntry &w : std::as_const(writes)) {
            const QString canon = AiFileBoundaryPolicy::resolveCanonicalPath(w.rawPath, false);
            if (canon.isEmpty() || !QFileInfo(canon).isFile() ||
                AiFileBoundaryPolicy::isCanonicalPathInsideRoots(canon, ownTemp) ||
                std::any_of(reads.cbegin(), reads.cend(), [&](const AiFileBoundaryPathEntry &r) {
                    return AiFileBoundaryPolicy::areSameCanonicalPath(r.rawPath, canon); // editing in place
                })) {
                continue;
            }
            dec.denialCode = QStringLiteral("output_exists_forbidden");
            dec.denialReason = QStringLiteral(
                "Файл «%1» (поле «%2») уже существует и не будет заменён. Укажите другое имя.").arg(w.rawPath, w.fieldPath);
            return dec;
        }
    }

    if (ctx.fileBoundary.enforceBoundaries || ctx.fileBoundary.blockNetworkPaths) {
        const AiFileBoundaryCheckResult fb = AiFileBoundaryPolicy::validate(
            toolName, dec.normalizedArgs, ctx.fileBoundary, ctx.trustedAllowedFolders);
        if (!fb.allowed) {
            dec.denialCode = fb.denialCode;
            dec.denialReason = fb.denialReason;
            return dec;
        }
    }

    {
        QList<AiFileBoundaryPathEntry> reads, writes;
        AiFileBoundaryPolicy::extractToolPaths(toolName, dec.normalizedArgs, reads, writes);
        // Fields that always name a file. The others may name a folder and are only checked for size and access.
        static const QRegularExpression fileField(QStringLiteral("(?:file|dwg|las|image|template)_path(?:\\[\\d+\\])?$"));
        const QStringList roots = ctx.fileBoundary.allowedReadRoots + ctx.trustedAllowedFolders;
        for (const AiFileBoundaryPathEntry &r : std::as_const(reads)) {
            if (AiFileBoundaryPolicy::isNetworkOrUncPath(r.rawPath)) continue;
            const bool relative = !QFileInfo(r.rawPath).isAbsolute() && roots.size() == 1;
            const QString path = relative ? QDir(roots.first()).filePath(r.rawPath) : r.rawPath;
            if (QFileInfo(path).isDir() && !fileField.match(r.fieldPath).hasMatch()) continue;
            const QString why = AiFileBoundaryPolicy::inputFileError(path);
            if (why.isEmpty()) continue;
            dec.denialCode = QStringLiteral("input_file_unreadable");
            dec.denialReason = why;
            return dec;
        }
    }

    dec.allowed = true;
    dec.effectiveArgs = buildEffectiveArgs();
    AiFileBoundaryPolicy::injectBoundaryContextArgs(
        dec.effectiveArgs, ctx.fileBoundary, ctx.trustedAllowedFolders);
    return dec;
}

QJsonObject AiToolAccessPolicy::makeDeniedResponse(const AiToolAccessDecision &decision)
{
    return QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("denied"), true},
        {QStringLiteral("denial_code"), decision.denialCode},
        {QStringLiteral("access_mode"), decision.accessModeName},
        {QStringLiteral("effects"), QJsonArray::fromStringList(effectNames(decision.effects))},
        {QStringLiteral("error"), decision.denialReason}
    };
}
