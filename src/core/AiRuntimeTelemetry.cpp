#include "AiRuntimeTelemetry.h"
#include "AiHostBridge.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QTimeZone>
#include <QTimer>
#include <QUuid>

#include <array>
#include <chrono>
#include <exception>

namespace {

constexpr int kMaxRingEvents = 256;
constexpr qint64 kMaxLogFileBytes = 2 * 1024 * 1024; // 2 MB per rotated file
constexpr qint64 kWindowMs = 60000;                  // 60s tumbling aggregation window
constexpr qint64 kRateLimitMs = 60000;               // 1 emitted group / 60s / fingerprint / process
constexpr qint64 kPendingTtlMs = 300000;             // 5 min TTL for pending closed groups
constexpr qint64 kRollingHourMs = 3600000;           // 1 hour rolling window
constexpr int kMaxSessionNormalGroups = 20;
constexpr int kMaxSessionReserveGroups = 5;          // severity 3-4 only
constexpr int kMaxProcessHourGroups = 100;
constexpr int kMaxOpenPlusPendingGroups = 100;
constexpr int kMaxDetailsUtf8Bytes = 2048;
constexpr int kMaxRetries = 3;
constexpr int kMaxPendingMetricsEntries = 256;
constexpr qint64 kGuiStallRemoteThresholdMs = 600;
constexpr qint64 kGuiHeavyCallThresholdMs = 350;
constexpr qint64 kToolSlowThresholdMs = 15000;

thread_local bool sInTelemetryDispatch = false;

struct DispatchGuard
{
    bool active = false;
    DispatchGuard()
    {
        if (!sInTelemetryDispatch) {
            sInTelemetryDispatch = true;
            active = true;
        }
    }
    ~DispatchGuard()
    {
        if (active) sInTelemetryDispatch = false;
    }
};

QMutex &telemetryMutex()
{
    static QMutex m;
    return m;
}

QElapsedTimer &watchdogClock()
{
    static QElapsedTimer clk;
    return clk;
}

QElapsedTimer &monotonicFallbackClock()
{
    static QElapsedTimer clk = []() {
        QElapsedTimer t;
        t.start();
        return t;
    }();
    return clk;
}

QString generateUuidV4()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
}

bool isValidUuid(const QString &s)
{
    static const QRegularExpression re(
        QStringLiteral("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"));
    return re.match(s).hasMatch();
}

QString formatUtcIso(qint64 epochMs)
{
    return QDateTime::fromMSecsSinceEpoch(epochMs, QTimeZone::utc()).toString(Qt::ISODate);
}

QString formatUtcDate(qint64 epochMs)
{
    return QDateTime::fromMSecsSinceEpoch(epochMs, QTimeZone::utc()).toString(QStringLiteral("yyyy-MM-dd"));
}

QString sanitizeShortSummary(const QString &s, int maxLen = 280)
{
    QString out = s.simplified();
    if (out.size() > maxLen) out = out.left(maxLen - 1) + QStringLiteral("…");
    return out;
}

QString clampStr(const QString &raw, int maxLen, const QString &fallback)
{
    const QString s = raw.trimmed();
    if (s.isEmpty()) return fallback;
    return s.size() > maxLen ? s.left(maxLen) : s;
}

QString allowOrDefault(const QString &raw, const QSet<QString> &allowed, const QString &fallback)
{
    const QString s = raw.trimmed().toLower();
    return allowed.contains(s) ? s : fallback;
}

const QSet<QString> &allowedEnvironments()
{
    static const QSet<QString> s = {QStringLiteral("prod"), QStringLiteral("pilot"), QStringLiteral("test")};
    return s;
}

const QSet<QString> &allowedHostKinds()
{
    static const QSet<QString> s = {QStringLiteral("vproject"), QStringLiteral("standalone")};
    return s;
}

const QSet<QString> &allowedKinds()
{
    static const QSet<QString> s = {
        QStringLiteral("gui_stall"),
        QStringLiteral("gui_thread_heavy_tool"),
        QStringLiteral("tool_error"),
        QStringLiteral("chat_error"),
        QStringLiteral("tool_slow"),
        QStringLiteral("deliverable_anomaly")
    };
    return s;
}

const QSet<QString> &allowedStages()
{
    static const QSet<QString> s = {
        QStringLiteral("startup"), QStringLiteral("host_init"), QStringLiteral("db_init"),
        QStringLiteral("policy"), QStringLiteral("chat_idle"), QStringLiteral("turn_dispatch"),
        QStringLiteral("model_request"), QStringLiteral("tool_execution"), QStringLiteral("deliverable_verify"),
        QStringLiteral("ui_present"), QStringLiteral("ui_preview"), QStringLiteral("ui_input"),
        QStringLiteral("shutdown"), QStringLiteral("unknown"), QStringLiteral("not_used")
    };
    return s;
}

const QSet<QString> &allowedRunnerTypes()
{
    static const QSet<QString> s = {
        QStringLiteral("agent_runner"), QStringLiteral("legacy_chat"), QStringLiteral("parallel_read"),
        QStringLiteral("plan_staging"), QStringLiteral("cli_check"), QStringLiteral("unknown"),
        QStringLiteral("not_used")
    };
    return s;
}

const QSet<QString> &allowedExecutionModes()
{
    static const QSet<QString> s = {
        QStringLiteral("interactive"), QStringLiteral("batch"), QStringLiteral("replay"),
        QStringLiteral("headless"), QStringLiteral("unknown"), QStringLiteral("not_used")
    };
    return s;
}

const QSet<QString> &allowedProviderTypes()
{
    static const QSet<QString> s = {
        QStringLiteral("openai_compat"), QStringLiteral("anthropic"), QStringLiteral("gemini"),
        QStringLiteral("ollama"), QStringLiteral("cli_subscription"), QStringLiteral("local_replay"),
        QStringLiteral("unknown"), QStringLiteral("not_used")
    };
    return s;
}

const QSet<QString> &allowedUnits()
{
    static const QSet<QString> s = {
        QStringLiteral("tool_attempt"), QStringLiteral("turn"), QStringLiteral("model_request"),
        QStringLiteral("admission"), QStringLiteral("gui_observation"), QStringLiteral("delivery")
    };
    return s;
}

const QSet<QString> &standardToolNames()
{
    static const QSet<QString> s = {
        QStringLiteral("analyze_mep_network"), QStringLiteral("ask_user_options"),
        QStringLiteral("assemble_expertise_booklet"), QStringLiteral("assemble_volume_release"),
        QStringLiteral("audit_dwg"), QStringLiteral("audit_excel_formulas"),
        QStringLiteral("audit_ifc_model"), QStringLiteral("audit_normative_references"),
        QStringLiteral("audit_project_consistency"), QStringLiteral("audit_purge_dwg"),
        QStringLiteral("build_cad_3d"), QStringLiteral("build_dwg"),
        QStringLiteral("build_dwg_drawing"), QStringLiteral("build_dwg_from_twin"),
        QStringLiteral("build_excel_pro"), QStringLiteral("build_expertise_response_docx"),
        QStringLiteral("build_gost_docx"), QStringLiteral("build_gost_xlsx"),
        QStringLiteral("build_ifc_from_twin"), QStringLiteral("build_project_package_from_twin"),
        QStringLiteral("build_revision_change_register"), QStringLiteral("check_project_sync"),
        QStringLiteral("compare_document_versions"), QStringLiteral("convert_cad_bim"),
        QStringLiteral("convert_to_pdf"), QStringLiteral("coordinate_project_drawings"),
        QStringLiteral("create_dwg_drawing"), QStringLiteral("delegate_engineering_task"),
        QStringLiteral("delegate_specialist"), QStringLiteral("detect_ifc_clashes"),
        QStringLiteral("diff_dwg_drawings"), QStringLiteral("diff_ifc_models"),
        QStringLiteral("diff_project_twin"), QStringLiteral("dwg_edit_session"),
        QStringLiteral("edit_dwg_attributes"), QStringLiteral("edit_excel_document"),
        QStringLiteral("edit_word_document"), QStringLiteral("enable_tool_group"),
        QStringLiteral("engineering_calc"), QStringLiteral("extract_dwg_boq"),
        QStringLiteral("extract_dwg_data"), QStringLiteral("extract_dwg_spec_data"),
        QStringLiteral("extract_ifc_boq"), QStringLiteral("extract_twin_from_dwg"),
        QStringLiteral("fetch_web_page"), QStringLiteral("fix_dwg_layers"),
        QStringLiteral("generate_iul_docx"), QStringLiteral("generate_word_redline"),
        QStringLiteral("get_context"), QStringLiteral("get_domain_guide"),
        QStringLiteral("get_domain_knowledge"), QStringLiteral("get_plot_details"),
        QStringLiteral("inspect_cad_pattern"), QStringLiteral("inspect_document_images"),
        QStringLiteral("inspect_dwg"), QStringLiteral("inspect_excel_structure"),
        QStringLiteral("inspect_pdf_booklet"), QStringLiteral("inspect_project_twin"),
        QStringLiteral("inspect_step_iges"), QStringLiteral("inspect_word_structure"),
        QStringLiteral("link_cross_source_revisions"), QStringLiteral("list_attached_folder"),
        QStringLiteral("list_plots"), QStringLiteral("load_document_file"),
        QStringLiteral("manage_dwg_layer_state"), QStringLiteral("manage_dwg_plot_style"),
        QStringLiteral("manage_dwg_tables"), QStringLiteral("manage_project_knowledge"),
        QStringLiteral("manage_schedule"), QStringLiteral("merge_excel_specs"),
        QStringLiteral("merge_pdf_files"), QStringLiteral("merge_word_documents"),
        QStringLiteral("modify_dwg_geometry"), QStringLiteral("open_ui_view"),
        QStringLiteral("package_dwg_etransmit"), QStringLiteral("parse_expertise_remarks"),
        QStringLiteral("plan_project_team"), QStringLiteral("project_2d_elevations_and_sections"),
        QStringLiteral("propagate_project_changes"), QStringLiteral("publish_dwg_album"),
        QStringLiteral("query_dwg_spatial"), QStringLiteral("query_project_graph"),
        QStringLiteral("read_document_content"), QStringLiteral("read_knowledge_base"),
        QStringLiteral("read_pdf_pages"), QStringLiteral("read_spilled_tool_output"),
        QStringLiteral("recalculate_excel_formulas"), QStringLiteral("render_dwg_preview"),
        QStringLiteral("render_dwg_region"), QStringLiteral("render_ifc_views"),
        QStringLiteral("replace_dwg_text"), QStringLiteral("request_tool_group"),
        QStringLiteral("review_word_document"), QStringLiteral("run_autocad_script"),
        QStringLiteral("run_engineering_calc"), QStringLiteral("save_local_file"),
        QStringLiteral("save_project_twin"), QStringLiteral("apply_twin_patch"), QStringLiteral("route_3d_connections"), QStringLiteral("search_documents"),
        QStringLiteral("search_knowledge_base"), QStringLiteral("search_plots"),
        QStringLiteral("search_web_images"), QStringLiteral("search_workspace_files"),
        QStringLiteral("slice_ifc_to_dwg"), QStringLiteral("solve_engineering_calc"),
        QStringLiteral("solve_engineering_notebook"), QStringLiteral("validate_project_twin"),
        QStringLiteral("verify_mep_graph"), QStringLiteral("wblock_export_dwg"),
        QStringLiteral("web_search"), QStringLiteral("write_workspace_file"),
        QStringLiteral("none"), QStringLiteral("other")
    };
    return s;
}

QString normalizeToolName(const QString &raw)
{
    const QString s = raw.trimmed().toLower();
    if (s.isEmpty()) return QStringLiteral("none");
    if (standardToolNames().contains(s)) return s;
    return QStringLiteral("other");
}

QString normalizeProviderType(const QString &raw)
{
    const QString s = raw.trimmed().toLower();
    if (s.isEmpty()) return QStringLiteral("not_used");
    if (allowedProviderTypes().contains(s)) return s;
    if (s.contains(QLatin1String("openai")) || s.contains(QLatin1String("deepseek")) ||
        s.contains(QLatin1String("qwen")) || s.contains(QLatin1String("groq")) ||
        s.contains(QLatin1String("openrouter")) || s.contains(QLatin1String("compat")) ||
        s.contains(QLatin1String("vllm")) || s.contains(QLatin1String("lmstudio"))) {
        return QStringLiteral("openai_compat");
    }
    if (s.contains(QLatin1String("anthropic")) || s.contains(QLatin1String("claude"))) {
        return QStringLiteral("anthropic");
    }
    if (s.contains(QLatin1String("gemini")) || s.contains(QLatin1String("google"))) {
        return QStringLiteral("gemini");
    }
    if (s.contains(QLatin1String("ollama"))) return QStringLiteral("ollama");
    if (s.contains(QLatin1String("cli")) || s.contains(QLatin1String("codex")) ||
        s.contains(QLatin1String("subscription"))) {
        return QStringLiteral("cli_subscription");
    }
    if (s.contains(QLatin1String("replay"))) return QStringLiteral("local_replay");
    return QStringLiteral("unknown");
}

const QSet<QString> &cancellationCodes()
{
    static const QSet<QString> s = {
        QStringLiteral("cancelled"), QStringLiteral("canceled"),
        QStringLiteral("user_cancelled"), QStringLiteral("user_canceled"),
        QStringLiteral("tool_cancelled"), QStringLiteral("request_cancelled"),
        QStringLiteral("aborted"), QStringLiteral("abort")
    };
    return s;
}

const QSet<QString> &policyDenialCodes()
{
    static const QSet<QString> s = {
        QStringLiteral("denied"), QStringLiteral("policy_denied"),
        QStringLiteral("permission_denied"), QStringLiteral("access_denied"),
        QStringLiteral("user_declined"), QStringLiteral("plan_staged"),
        QStringLiteral("staged_for_review"), QStringLiteral("unknown_channel"),
        QStringLiteral("legacy_tool_forbidden"), QStringLiteral("hidden_tool_forbidden"),
        QStringLiteral("unknown_tool"), QStringLiteral("invalid_tool_argument"),
        QStringLiteral("unknown_argument"), QStringLiteral("incompatible_write_action"),
        QStringLiteral("external_process_forbidden"), QStringLiteral("network_disabled"),
        QStringLiteral("project_mutation_forbidden"), QStringLiteral("schedule_mutation_forbidden"),
        QStringLiteral("schedule_read_forbidden"), QStringLiteral("local_cad_forbidden"),
        QStringLiteral("local_export_forbidden"), QStringLiteral("temp_file_forbidden"),
        QStringLiteral("program_path_forbidden"), QStringLiteral("output_exists_forbidden"),
        QStringLiteral("network_path_forbidden"), QStringLiteral("read_path_outside_boundary"),
        QStringLiteral("write_path_outside_boundary"), QStringLiteral("misleading_path_forbidden"),
        QStringLiteral("overwrite_source_forbidden"), QStringLiteral("folder_too_large_to_check"),
        QStringLiteral("input_file_unreadable"), QStringLiteral("abab_cycle_detected"),
        QStringLiteral("repeat_error_loop"), QStringLiteral("repeat_same_call"),
        QStringLiteral("loop_breaker_tripped"), QStringLiteral("state_version_conflict"),
        QStringLiteral("run_expired"), QStringLiteral("run_paused"),
        QStringLiteral("run_cancelled"), QStringLiteral("channel_not_allowed")
    };
    return s;
}

const QSet<QString> &knownTechnicalToolErrorCodes()
{
    static const QSet<QString> s = {
        QStringLiteral("io_write_failed"), QStringLiteral("io_read_failed"),
        QStringLiteral("io_error"), QStringLiteral("timeout"),
        QStringLiteral("process_failed"), QStringLiteral("process_timeout"),
        QStringLiteral("process_crash"), QStringLiteral("parse_error"),
        QStringLiteral("invalid_json"), QStringLiteral("schema_error"),
        QStringLiteral("tool_failed"), QStringLiteral("execution_failed"),
        QStringLiteral("not_found"), QStringLiteral("file_not_found"),
        QStringLiteral("network_error"), QStringLiteral("connection_failed"),
        QStringLiteral("rate_limited"), QStringLiteral("auth_failed"),
        QStringLiteral("dwg_core_failed"), QStringLiteral("dwg_error"),
        QStringLiteral("render_failed"), QStringLiteral("office_error"),
        QStringLiteral("pdf_error"), QStringLiteral("excel_error"),
        QStringLiteral("word_error"), QStringLiteral("ifc_error"),
        QStringLiteral("db_error"), QStringLiteral("internal_error"),
        QStringLiteral("empty_output"), QStringLiteral("verification_failed"),
        QStringLiteral("edit_verification_failed"), QStringLiteral("error"),
        QStringLiteral("failed")
    };
    return s;
}

const QSet<QString> &knownChatErrorCodes()
{
    static const QSet<QString> s = {
        QStringLiteral("http_400"), QStringLiteral("http_401"), QStringLiteral("http_403"),
        QStringLiteral("http_404"), QStringLiteral("http_408"), QStringLiteral("http_409"),
        QStringLiteral("http_422"), QStringLiteral("http_429"), QStringLiteral("http_4xx"),
        QStringLiteral("http_500"), QStringLiteral("http_502"), QStringLiteral("http_503"),
        QStringLiteral("http_504"), QStringLiteral("http_5xx"),
        QStringLiteral("network_error"), QStringLiteral("timeout"),
        QStringLiteral("connection_refused"), QStringLiteral("connection_reset"),
        QStringLiteral("tls_error"), QStringLiteral("ssl_error"), QStringLiteral("dns_error"),
        QStringLiteral("rate_limited"), QStringLiteral("quota_exceeded"),
        QStringLiteral("auth_failed"), QStringLiteral("invalid_response"),
        QStringLiteral("empty_response"), QStringLiteral("parse_error"),
        QStringLiteral("stream_error"), QStringLiteral("stream_timeout"),
        QStringLiteral("context_length_exceeded"), QStringLiteral("model_error"),
        QStringLiteral("provider_error"), QStringLiteral("edit_verification_failed"),
        QStringLiteral("stale_artifact"), QStringLiteral("budget_exhausted"),
        QStringLiteral("policy_blocked"), QStringLiteral("empty_output"),
        QStringLiteral("reasoning_loop_detected"),
        QStringLiteral("runner_error"), QStringLiteral("failed"), QStringLiteral("error")
    };
    return s;
}

enum class ToolFailureClass {
    Cancelled,
    PolicyDenied,
    TechnicalError,
    Unclassified
};

ToolFailureClass classifyToolFailure(const QString &rawCode, QString *normalizedCodeOut)
{
    const QString code = rawCode.trimmed().toLower();
    if (cancellationCodes().contains(code)) {
        if (normalizedCodeOut) *normalizedCodeOut = QStringLiteral("cancelled");
        return ToolFailureClass::Cancelled;
    }
    if (policyDenialCodes().contains(code)) {
        if (normalizedCodeOut) *normalizedCodeOut = code;
        return ToolFailureClass::PolicyDenied;
    }
    if (knownTechnicalToolErrorCodes().contains(code)) {
        if (normalizedCodeOut) *normalizedCodeOut = code;
        return ToolFailureClass::TechnicalError;
    }
    static const QRegularExpression reHttp(QStringLiteral("^http_([45]\\d\\d)$"));
    if (reHttp.match(code).hasMatch()) {
        if (normalizedCodeOut) *normalizedCodeOut = code;
        return ToolFailureClass::TechnicalError;
    }
    if (normalizedCodeOut) *normalizedCodeOut = QStringLiteral("unclassified");
    return ToolFailureClass::Unclassified;
}

QString classifyOperationClass(const QString &activeOp)
{
    const QString s = activeOp.trimmed().toLower();
    if (s.contains(QLatin1String("dwg_build")) || s.contains(QLatin1String("build_dwg")) ||
        s.contains(QLatin1String("modify_dwg"))) {
        return QStringLiteral("dwg_build");
    }
    if (s.contains(QLatin1String("dwg_render")) || s.contains(QLatin1String("render_dwg")) ||
        s.contains(QLatin1String("preview")) || s.contains(QLatin1String("image_viewer"))) {
        return QStringLiteral("dwg_render");
    }
    if (s.contains(QLatin1String("office")) || s.contains(QLatin1String("word")) ||
        s.contains(QLatin1String("excel")) || s.contains(QLatin1String("docx")) ||
        s.contains(QLatin1String("xlsx")) || s.contains(QLatin1String("pdf"))) {
        return QStringLiteral("office_render");
    }
    if (s.contains(QLatin1String("admin_")) || s.contains(QLatin1String("db_")) ||
        s.contains(QLatin1String("db")) || s.contains(QLatin1String("sql")) ||
        s.contains(QLatin1String("get_context")) || s.contains(QLatin1String("plot")) ||
        s.contains(QLatin1String("project")) || s.contains(QLatin1String("export")) ||
        s.contains(QLatin1String("load_doc")) || s.contains(QLatin1String("query"))) {
        return QStringLiteral("db_wait");
    }
    if (s.contains(QLatin1String("ui_")) || s.contains(QLatin1String("layout")) ||
        s.contains(QLatin1String("paint")) || s.contains(QLatin1String("resize")) ||
        s.contains(QLatin1String("markdown")) || s.contains(QLatin1String("transcript")) ||
        s.contains(QLatin1String("session")) || s.contains(QLatin1String("file_dialog")) ||
        s.contains(QLatin1String("ui"))) {
        return QStringLiteral("ui_layout");
    }
    return QStringLiteral("unknown");
}

QString classifyGuiStallStage(const QString &activeOp)
{
    const QString s = activeOp.trimmed().toLower();
    if (s.startsWith(QLatin1String("prepare_tool:")) ||
        s.startsWith(QLatin1String("ui_tool_executed:")) ||
        s.startsWith(QLatin1String("tool:")) ||
        s.startsWith(QLatin1String("assess_mutating_tool:"))) {
        return QStringLiteral("tool_execution");
    }
    if (s.contains(QLatin1String("ui_preview")) ||
        s.contains(QLatin1String("preview")) ||
        s.contains(QLatin1String("render_dwg")) ||
        s.contains(QLatin1String("image_viewer"))) {
        return QStringLiteral("ui_preview");
    }
    if (s.contains(QLatin1String("ui_append")) ||
        s.contains(QLatin1String("ui_render")) ||
        s.contains(QLatin1String("ui_session")) ||
        s.contains(QLatin1String("ui_markdown")) ||
        s.contains(QLatin1String("ui_publish")) ||
        s.contains(QLatin1String("ui_send"))) {
        return QStringLiteral("ui_present");
    }
    if (s.startsWith(QLatin1String("admin_")) ||
        s.startsWith(QLatin1String("policy:")) ||
        s.contains(QLatin1String("enterprise_policy"))) {
        return QStringLiteral("policy");
    }
    if (s.startsWith(QLatin1String("db_")) || s.startsWith(QLatin1String("host_db:"))) {
        return QStringLiteral("db_init");
    }
    if (s.startsWith(QLatin1String("startup:"))) {
        return QStringLiteral("startup");
    }
    if (s.startsWith(QLatin1String("host_init:"))) {
        return QStringLiteral("host_init");
    }
    return QStringLiteral("ui_input");
}

QString extractGuiStallToolName(const QString &activeOp)
{
    const QString s = activeOp.trimmed().toLower();
    static const QStringList kPrefixes = {
        QStringLiteral("prepare_tool:"),
        QStringLiteral("ui_tool_executed:"),
        QStringLiteral("tool:"),
        QStringLiteral("assess_mutating_tool:")
    };
    for (const QString &pref : kPrefixes) {
        if (s.startsWith(pref)) {
            const QString tool = s.mid(pref.size()).trimmed();
            return normalizeToolName(tool);
        }
    }
    return QStringLiteral("none");
}

QString extractHttpClass(const QString &code)
{
    const QString c = code.trimmed().toLower();
    if (c == QLatin1String("http_4xx") || c == QLatin1String("rate_limited") || c == QLatin1String("auth_failed")) {
        return QStringLiteral("4xx");
    }
    if (c == QLatin1String("http_5xx")) return QStringLiteral("5xx");
    static const QRegularExpression reHttp(QStringLiteral("(?:^|_)([45])\\d\\d(?:$|_)"));
    const QRegularExpressionMatch m = reHttp.match(c);
    if (m.hasMatch()) {
        return m.captured(1) == QLatin1String("4") ? QStringLiteral("4xx") : QStringLiteral("5xx");
    }
    return QStringLiteral("none");
}

int histogramBucketIndex(qint64 durationMs)
{
    if (durationMs < 100) return 0;
    if (durationMs < 350) return 1;
    if (durationMs < 600) return 2;
    if (durationMs < 1000) return 3;
    if (durationMs < 5000) return 4;
    if (durationMs < 15000) return 5;
    return 6;
}

QString attemptBucketFor(int attempt)
{
    if (attempt <= 1) return QStringLiteral("1");
    if (attempt == 2) return QStringLiteral("2");
    return QStringLiteral("3+");
}

QString normalizeDeliverableFormat(const QString &raw)
{
    const QString s = raw.trimmed().toLower();
    static const QSet<QString> allowed = {
        QStringLiteral("dwg"), QStringLiteral("dxf"), QStringLiteral("pdf"),
        QStringLiteral("xlsx"), QStringLiteral("docx"), QStringLiteral("ifc"),
        QStringLiteral("step"), QStringLiteral("png"), QStringLiteral("other")
    };
    if (allowed.contains(s)) return s;
    for (const QString &fmt : {QStringLiteral("dwg"), QStringLiteral("dxf"), QStringLiteral("pdf"),
                               QStringLiteral("xlsx"), QStringLiteral("docx"), QStringLiteral("ifc"),
                               QStringLiteral("step"), QStringLiteral("png")}) {
        const QRegularExpression rx(QStringLiteral("(?:^|[^a-z0-9])%1(?:$|[^a-z0-9])").arg(fmt));
        if (rx.match(s).hasMatch()) return fmt;
    }
    return QStringLiteral("other");
}

QString normalizeDeliverableReason(const QString &raw)
{
    const QString s = raw.trimmed().toLower();
    if (s.contains(QLatin1String("stale"))) return QStringLiteral("stale");
    if (s.contains(QLatin1String("missing"))) return QStringLiteral("missing");
    if (s.contains(QLatin1String("unverified"))) return QStringLiteral("unverified");
    if (s.contains(QLatin1String("duplicate")) || s.contains(QLatin1String("same-kind")) ||
        s.contains(QLatin1String("same_kind")) || s.contains(QLatin1String("slots"))) {
        return QStringLiteral("duplicate");
    }
    return QStringLiteral("unverified");
}

QString errorCodeForDeliverableReason(const QString &reason)
{
    if (reason == QLatin1String("stale")) return QStringLiteral("stale_revision");
    if (reason == QLatin1String("missing")) return QStringLiteral("missing_deliverable");
    if (reason == QLatin1String("duplicate")) return QStringLiteral("duplicate_deliverable");
    return QStringLiteral("unverified_deliverable");
}

void mergeDetails(QJsonObject &dst, const QJsonObject &incoming, bool &clockSkewFlag)
{
    bool mixed = dst.value(QStringLiteral("details_mixed")).toBool(false) ||
                 incoming.value(QStringLiteral("details_mixed")).toBool(false);
    const bool skew = clockSkewFlag ||
                      dst.value(QStringLiteral("clock_skew")).toBool(false) ||
                      incoming.value(QStringLiteral("clock_skew")).toBool(false);

    QJsonObject merged;
    const QStringList dstKeys = dst.keys();
    for (const QString &k : dstKeys) {
        if (k == QLatin1String("clock_skew") || k == QLatin1String("details_mixed")) continue;
        if (incoming.contains(k) && incoming.value(k) == dst.value(k)) {
            merged.insert(k, dst.value(k));
        } else {
            mixed = true;
        }
    }
    for (auto it = incoming.constBegin(); it != incoming.constEnd(); ++it) {
        const QString &k = it.key();
        if (k == QLatin1String("clock_skew") || k == QLatin1String("details_mixed")) continue;
        if (!dst.contains(k)) {
            mixed = true;
        }
    }
    if (skew) merged.insert(QStringLiteral("clock_skew"), true);
    if (mixed) merged.insert(QStringLiteral("details_mixed"), true);
    dst = merged;
}

QByteArray compactUtf8(const QJsonObject &obj)
{
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

struct TelemetryContext
{
    QString environment = QStringLiteral("test");
    QString hostKind = QStringLiteral("standalone");
    QString buildId = QStringLiteral("unknown");
    QString aicoreBuildId = QStringLiteral("unknown");
    QString dwgBuildId = QStringLiteral("unknown");
    QString appVersion = QStringLiteral("unknown");
    QString aicoreVersion = QStringLiteral("unknown");
    QString dwgCoreVersion = QStringLiteral("unknown");
    QString qtVersion = QString::fromLatin1(qVersion());
    QString installationId; // UUID v4 or empty (-> null)
    QString runnerType = QStringLiteral("unknown");
    QString executionMode = QStringLiteral("unknown");
    bool remoteEnabled = false;

    bool contextSignatureDiffersFrom(const TelemetryContext &o) const
    {
        return environment != o.environment || hostKind != o.hostKind ||
               buildId != o.buildId || aicoreBuildId != o.aicoreBuildId ||
               dwgBuildId != o.dwgBuildId || appVersion != o.appVersion ||
               aicoreVersion != o.aicoreVersion || dwgCoreVersion != o.dwgCoreVersion ||
               qtVersion != o.qtVersion || installationId != o.installationId ||
               remoteEnabled != o.remoteEnabled;
    }
};

struct AnomalyGroup
{
    QString groupKey;
    QString eventId;
    QString fingerprint;
    QString kind;
    int severity = 1;
    QString stage;
    QString runnerType;
    QString executionMode;
    QString providerType;
    QString toolName;
    QString errorCode;

    TelemetryContext ctx;
    QString processId;
    QString sessionId; // UUID v4 or empty -> null
    QString runId;     // UUID v4 or empty -> null
    quint64 sinkGeneration = 0;

    qint64 firstMonoMs = 0;
    qint64 closedMonoMs = 0;
    qint64 firstWallMs = 0;
    qint64 lastWallMs = 0;
    bool clockSkew = false;

    int occurrenceCount = 0;
    bool hasDuration = false;
    bool durationMixed = false;
    qint64 firstDurationMs = 0;
    qint64 maxDurationMs = 0;
    qint64 totalDurationMs = 0;

    QJsonObject details;
    int retryCount = 0;
    QJsonObject frozenRecord; // immutable once closed

    QJsonObject buildRecord() const
    {
        if (!frozenRecord.isEmpty()) return frozenRecord;
        QJsonObject det = details;
        if (clockSkew) det.insert(QStringLiteral("clock_skew"), true);
        if (durationMixed) det.insert(QStringLiteral("details_mixed"), true);

        QJsonObject ev;
        ev.insert(QStringLiteral("event_id"), eventId);
        ev.insert(QStringLiteral("schema_version"), 1);
        ev.insert(QStringLiteral("fingerprint_version"), 1);
        ev.insert(QStringLiteral("occurred_at"), formatUtcIso(firstWallMs));
        ev.insert(QStringLiteral("last_occurred_at"), formatUtcIso(qMax(firstWallMs, lastWallMs)));
        ev.insert(QStringLiteral("build_id"), ctx.buildId);
        ev.insert(QStringLiteral("aicore_build_id"), ctx.aicoreBuildId);
        ev.insert(QStringLiteral("dwg_build_id"), ctx.dwgBuildId);
        ev.insert(QStringLiteral("app_version"), ctx.appVersion);
        ev.insert(QStringLiteral("aicore_version"), ctx.aicoreVersion);
        ev.insert(QStringLiteral("dwg_core_version"), ctx.dwgCoreVersion);
        ev.insert(QStringLiteral("qt_version"), ctx.qtVersion);
        ev.insert(QStringLiteral("environment"), ctx.environment);
        ev.insert(QStringLiteral("host_kind"), ctx.hostKind);
        ev.insert(QStringLiteral("installation_id"),
                  ctx.installationId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(ctx.installationId));
        ev.insert(QStringLiteral("process_id"), processId);
        ev.insert(QStringLiteral("session_id"),
                  sessionId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(sessionId));
        ev.insert(QStringLiteral("run_id"),
                  runId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(runId));
        ev.insert(QStringLiteral("kind"), kind);
        ev.insert(QStringLiteral("severity"), severity);
        ev.insert(QStringLiteral("stage"), stage);
        ev.insert(QStringLiteral("runner_type"), runnerType);
        ev.insert(QStringLiteral("execution_mode"), executionMode);
        ev.insert(QStringLiteral("provider_type"), providerType);
        ev.insert(QStringLiteral("tool_name"), toolName);
        ev.insert(QStringLiteral("error_code"), errorCode);
        ev.insert(QStringLiteral("fingerprint"), fingerprint);
        ev.insert(QStringLiteral("occurrence_count"), occurrenceCount);
        if (hasDuration && !durationMixed) {
            ev.insert(QStringLiteral("duration_ms"), firstDurationMs);
            ev.insert(QStringLiteral("max_duration_ms"), maxDurationMs);
            ev.insert(QStringLiteral("total_duration_ms"), totalDurationMs);
        } else {
            ev.insert(QStringLiteral("duration_ms"), QJsonValue::Null);
            ev.insert(QStringLiteral("max_duration_ms"), QJsonValue::Null);
            ev.insert(QStringLiteral("total_duration_ms"), QJsonValue::Null);
        }
        ev.insert(QStringLiteral("details"), det);
        return ev;
    }

    void freeze(qint64 nowMono)
    {
        if (frozenRecord.isEmpty()) {
            closedMonoMs = nowMono;
            frozenRecord = buildRecord();
        }
    }
};

struct MetricsEntry
{
    QString bucketDate;
    TelemetryContext ctx;
    QString runnerType;
    QString executionMode;
    QString providerType;
    QString toolName;
    QString unit;

    qint64 completed = 0;
    qint64 succeeded = 0;
    qint64 technicalFailed = 0;
    qint64 cancelled = 0;
    qint64 denied = 0;
    qint64 unknown = 0;

    qint64 timedCount = 0;
    qint64 totalDurationMs = 0;
    qint64 maxDurationMs = 0;
    std::array<qint64, 7> histogram{};

    qint64 observedMs = 0;
    qint64 stalls = 0;
    qint64 eligible = 0;
    qint64 dropped = 0;

    QJsonObject toJson() const
    {
        QJsonArray hb;
        for (qint64 c : histogram) hb.append(c);
        return QJsonObject{
            {QStringLiteral("bucket_date"), bucketDate},
            {QStringLiteral("build_id"), ctx.buildId},
            {QStringLiteral("aicore_build_id"), ctx.aicoreBuildId},
            {QStringLiteral("dwg_build_id"), ctx.dwgBuildId},
            {QStringLiteral("app_version"), ctx.appVersion},
            {QStringLiteral("aicore_version"), ctx.aicoreVersion},
            {QStringLiteral("dwg_core_version"), ctx.dwgCoreVersion},
            {QStringLiteral("qt_version"), ctx.qtVersion},
            {QStringLiteral("environment"), ctx.environment},
            {QStringLiteral("host_kind"), ctx.hostKind},
            {QStringLiteral("runner_type"), runnerType},
            {QStringLiteral("execution_mode"), executionMode},
            {QStringLiteral("provider_type"), providerType},
            {QStringLiteral("tool_name"), toolName},
            {QStringLiteral("unit"), unit},
            {QStringLiteral("completed"), completed},
            {QStringLiteral("succeeded"), succeeded},
            {QStringLiteral("technical_failed"), technicalFailed},
            {QStringLiteral("cancelled"), cancelled},
            {QStringLiteral("denied"), denied},
            {QStringLiteral("unknown"), unknown},
            {QStringLiteral("timed_count"), timedCount},
            {QStringLiteral("total_duration_ms"), totalDurationMs},
            {QStringLiteral("max_duration_ms"), maxDurationMs},
            {QStringLiteral("histogram_buckets"), hb},
            {QStringLiteral("observed_ms"), observedMs},
            {QStringLiteral("stalls"), stalls},
            {QStringLiteral("eligible"), eligible},
            {QStringLiteral("dropped"), dropped}
        };
    }
};

struct InFlightMetricsBatch
{
    QString batchId;
    QJsonObject payload;
    int retryCount = 0;
    quint64 sinkGeneration = 0;
};

struct TelemetryState
{
    QString processId = generateUuidV4();
    QString sessionId = generateUuidV4();
    QHash<QString, QString> runUuidByLogicalId;
    QString anonymousActiveRunUuid;

    TelemetryContext ctx;
    AiRuntimeTelemetry::AnomalySinkFn anomalySink;
    AiRuntimeTelemetry::MetricsDeltaSinkFn metricsSink;
    quint64 sinkToken = 0;
    quint64 nextSinkToken = 1;

    std::function<qint64()> monoClockFn;
    std::function<qint64()> wallClockFn;

    QHash<QString, AnomalyGroup> openGroups;       // groupKey -> open group
    QList<AnomalyGroup> pendingQueue;              // closed groups waiting to send or retry
    QHash<QString, AnomalyGroup> inFlightGroups;   // event_id -> group
    QHash<QString, qint64> lastEmittedMonoByFp;    // fingerprint -> mono ms of last emit
    QList<qint64> processGroupTimestampsMono;      // rolling 1h timestamps of new groups

    int sessionNormalUsed = 0;
    int sessionReserveUsed = 0;

    QHash<QString, qint64> droppedByReason;
    qint64 ackedGroups = 0;
    qint64 ackedOccurrences = 0;
    qint64 lastAckWallMs = 0;

    QHash<QString, MetricsEntry> pendingMetrics;
    QList<InFlightMetricsBatch> retryMetricsBatches;
    QHash<QString, InFlightMetricsBatch> inFlightMetricsBatches;
    qint64 ackedMetricsBatches = 0;

    std::atomic<qint64> sinkErrors{0};
    std::atomic<qint64> recursionSuppressed{0};

    qint64 nowMonoMs() const
    {
        if (monoClockFn) return monoClockFn();
        return monotonicFallbackClock().elapsed();
    }

    qint64 nowWallUtcMs() const
    {
        if (wallClockFn) return wallClockFn();
        return QDateTime::currentMSecsSinceEpoch();
    }

    void addDrop(const QString &reason, qint64 count)
    {
        if (count <= 0) return;
        droppedByReason[reason] = droppedByReason.value(reason, 0) + count;
    }

    QString resolveRunUuidLocked(const QString &logicalRunOrSessionId) const
    {
        const QString key = logicalRunOrSessionId.trimmed();
        if (key.isEmpty()) return QString();
        if (runUuidByLogicalId.contains(key)) return runUuidByLogicalId.value(key);
        if (isValidUuid(key)) {
            for (const QString &v : runUuidByLogicalId) {
                if (v.compare(key, Qt::CaseInsensitive) == 0) return v;
            }
            if (!anonymousActiveRunUuid.isEmpty() &&
                anonymousActiveRunUuid.compare(key, Qt::CaseInsensitive) == 0) {
                return anonymousActiveRunUuid;
            }
        }
        return QString();
    }

    QString buildGroupKey(const QString &fp, const QString &runUuid) const
    {
        return QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8|%9|%10")
            .arg(processId, sessionId, runUuid, QString::number(sinkToken),
                 ctx.environment, ctx.hostKind, ctx.buildId, ctx.aicoreBuildId,
                 ctx.dwgBuildId, fp);
    }

    void pruneProcessHourLocked(qint64 nowMono)
    {
        while (!processGroupTimestampsMono.isEmpty() &&
               (nowMono - processGroupTimestampsMono.first() >= kRollingHourMs)) {
            processGroupTimestampsMono.removeFirst();
        }
    }

    void expirePendingLocked(qint64 nowMono)
    {
        for (int i = pendingQueue.size() - 1; i >= 0; --i) {
            if (nowMono - pendingQueue.at(i).closedMonoMs >= kPendingTtlMs) {
                addDrop(QStringLiteral("ttl_expired"), pendingQueue.at(i).occurrenceCount);
                pendingQueue.removeAt(i);
            }
        }
    }

    void closeExpiredWindowsLocked(qint64 nowMono, bool forceAll)
    {
        QStringList toClose;
        for (auto it = openGroups.cbegin(); it != openGroups.cend(); ++it) {
            if (forceAll || (nowMono - it.value().firstMonoMs >= kWindowMs)) {
                toClose.append(it.key());
            }
        }
        for (const QString &k : toClose) {
            AnomalyGroup g = openGroups.take(k);
            g.freeze(nowMono);
            pendingQueue.append(std::move(g));
        }
    }

    bool evictLowestPriorityPendingLocked()
    {
        if (pendingQueue.isEmpty()) return false;
        int victimIdx = -1;
        for (int i = 0; i < pendingQueue.size(); ++i) {
            if (victimIdx < 0) {
                victimIdx = i;
                continue;
            }
            const auto &cand = pendingQueue.at(i);
            const auto &cur = pendingQueue.at(victimIdx);
            if (cand.severity < cur.severity ||
                (cand.severity == cur.severity && cand.closedMonoMs < cur.closedMonoMs)) {
                victimIdx = i;
            }
        }
        if (victimIdx < 0) return false;
        addDrop(QStringLiteral("queue_full"), pendingQueue.at(victimIdx).occurrenceCount);
        pendingQueue.removeAt(victimIdx);
        return true;
    }

    void discardUnsentForContextLocked(const QString &reason)
    {
        for (auto it = openGroups.cbegin(); it != openGroups.cend(); ++it) {
            addDrop(reason, it.value().occurrenceCount);
        }
        openGroups.clear();
        for (const auto &g : pendingQueue) {
            addDrop(reason, g.occurrenceCount);
        }
        pendingQueue.clear();
        // In-flight batches stay in their maps only for ACK bookkeeping, or drop old generation
        inFlightGroups.clear();
        pendingMetrics.clear();
        retryMetricsBatches.clear();
        inFlightMetricsBatches.clear();
    }

    void enqueueRemoteAnomalyLocked(const QString &kind,
                                    int severity,
                                    const QString &stage,
                                    const QString &runnerType,
                                    const QString &executionMode,
                                    const QString &providerType,
                                    const QString &toolName,
                                    const QString &errorCode,
                                    const QString &runUuid,
                                    bool hasDuration,
                                    qint64 durationMs,
                                    const QJsonObject &details)
    {
        if (!ctx.remoteEnabled || sinkToken == 0 || !anomalySink) return;
        if (!allowedKinds().contains(kind)) return;

        // Validate details flat scalar & UTF-8 byte cap before accepting
        if (compactUtf8(details).size() > kMaxDetailsUtf8Bytes) {
            addDrop(QStringLiteral("details_too_large"), 1);
            return;
        }
        for (auto it = details.constBegin(); it != details.constEnd(); ++it) {
            if (it.value().isObject() || it.value().isArray()) {
                addDrop(QStringLiteral("invalid_details"), 1);
                return;
            }
        }

        const QString safeStage = allowOrDefault(stage, allowedStages(), QStringLiteral("unknown"));
        const QString safeRunner = allowOrDefault(runnerType, allowedRunnerTypes(), QStringLiteral("unknown"));
        const QString safeMode = allowOrDefault(executionMode, allowedExecutionModes(), QStringLiteral("unknown"));
        const QString safeProv = allowOrDefault(providerType, allowedProviderTypes(), QStringLiteral("not_used"));
        const QString safeTool = normalizeToolName(toolName);
        const QString safeErr = errorCode.trimmed().toLower().isEmpty()
            ? QStringLiteral("none")
            : errorCode.trimmed().toLower().left(64);
        const int safeSev = qBound(1, severity, 4);

        const QString fp = AiRuntimeTelemetry::computeFingerprintV1(
            1, kind, safeStage, safeTool, safeProv, safeErr, safeRunner, safeMode);

        const qint64 nowMono = nowMonoMs();
        const qint64 nowWall = nowWallUtcMs();
        closeExpiredWindowsLocked(nowMono, /*forceAll=*/false);
        expirePendingLocked(nowMono);
        pruneProcessHourLocked(nowMono);

        const QString groupKey = buildGroupKey(fp, runUuid);
        auto openIt = openGroups.find(groupKey);
        if (openIt != openGroups.end()) {
            AnomalyGroup &g = openIt.value();
            if (nowWall < g.lastWallMs || nowWall < g.firstWallMs) {
                g.clockSkew = true;
            } else {
                g.lastWallMs = nowWall;
            }
            g.severity = qMax(g.severity, safeSev);
            g.occurrenceCount += 1;
            if (g.hasDuration != hasDuration) {
                g.durationMixed = true;
            } else if (hasDuration) {
                const qint64 d = qMax<qint64>(0, durationMs);
                g.maxDurationMs = qMax(g.maxDurationMs, d);
                g.totalDurationMs += d;
            }
            mergeDetails(g.details, details, g.clockSkew);
            if (compactUtf8(g.details).size() > kMaxDetailsUtf8Bytes) {
                g.details = QJsonObject{{QStringLiteral("details_mixed"), true}};
                if (g.clockSkew) g.details.insert(QStringLiteral("clock_skew"), true);
            }
            return;
        }

        // Opening a brand-new group: enforce quotas
        bool consumedReserve = false;
        if (sessionNormalUsed < kMaxSessionNormalGroups) {
            ++sessionNormalUsed;
        } else if (safeSev >= 3 && sessionReserveUsed < kMaxSessionReserveGroups) {
            ++sessionReserveUsed;
            consumedReserve = true;
        } else {
            addDrop(safeSev >= 3 ? QStringLiteral("session_reserve_exhausted")
                                 : QStringLiteral("session_quota"), 1);
            return;
        }

        if (processGroupTimestampsMono.size() >= kMaxProcessHourGroups) {
            if (consumedReserve) --sessionReserveUsed;
            else --sessionNormalUsed;
            addDrop(QStringLiteral("process_hour_quota"), 1);
            return;
        }

        if (openGroups.size() + pendingQueue.size() >= kMaxOpenPlusPendingGroups) {
            if (!evictLowestPriorityPendingLocked()) {
                if (consumedReserve) --sessionReserveUsed;
                else --sessionNormalUsed;
                addDrop(QStringLiteral("queue_full"), 1);
                return;
            }
        }

        processGroupTimestampsMono.append(nowMono);

        AnomalyGroup g;
        g.groupKey = groupKey;
        g.eventId = generateUuidV4();
        g.fingerprint = fp;
        g.kind = kind;
        g.severity = safeSev;
        g.stage = safeStage;
        g.runnerType = safeRunner;
        g.executionMode = safeMode;
        g.providerType = safeProv;
        g.toolName = safeTool;
        g.errorCode = safeErr;
        g.ctx = ctx;
        g.processId = processId;
        g.sessionId = sessionId;
        g.runId = runUuid;
        g.sinkGeneration = sinkToken;
        g.firstMonoMs = nowMono;
        g.firstWallMs = nowWall;
        g.lastWallMs = nowWall;
        g.occurrenceCount = 1;
        g.hasDuration = hasDuration;
        if (hasDuration) {
            const qint64 d = qMax<qint64>(0, durationMs);
            g.firstDurationMs = d;
            g.maxDurationMs = d;
            g.totalDurationMs = d;
        }
        g.details = details;
        openGroups.insert(groupKey, std::move(g));
    }

    void recordMetricsDeltaLocked(const QString &rawUnit,
                                  const QString &rawOutcome,
                                  qint64 durationMs,
                                  const QJsonObject &dims)
    {
        if (!ctx.remoteEnabled) return;
        const QString unit = allowOrDefault(rawUnit, allowedUnits(), QString());
        if (unit.isEmpty()) return;

        const QString runnerType = allowOrDefault(
            dims.value(QStringLiteral("runner_type")).toString(ctx.runnerType),
            allowedRunnerTypes(), QStringLiteral("unknown"));
        const QString execMode = allowOrDefault(
            dims.value(QStringLiteral("execution_mode")).toString(ctx.executionMode),
            allowedExecutionModes(), QStringLiteral("unknown"));
        const QString provType = normalizeProviderType(
            dims.value(QStringLiteral("provider_type")).toString());
        const QString toolName = normalizeToolName(
            dims.value(QStringLiteral("tool_name")).toString(QStringLiteral("none")));
        const QString bucketDate = formatUtcDate(nowWallUtcMs());

        const QString key = QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8|%9|%10")
            .arg(bucketDate, unit, ctx.environment, ctx.hostKind, ctx.buildId,
                 ctx.aicoreBuildId, runnerType, execMode, provType, toolName);

        auto it = pendingMetrics.find(key);
        if (it == pendingMetrics.end()) {
            if (pendingMetrics.size() >= kMaxPendingMetricsEntries) {
                addDrop(QStringLiteral("metrics_buffer_full"), 1);
                return;
            }
            MetricsEntry e;
            e.bucketDate = bucketDate;
            e.ctx = ctx;
            e.runnerType = runnerType;
            e.executionMode = execMode;
            e.providerType = provType;
            e.toolName = toolName;
            e.unit = unit;
            it = pendingMetrics.insert(key, e);
        }

        MetricsEntry &entry = it.value();
        const QString out = rawOutcome.trimmed().toLower();
        if (!out.isEmpty()) {
            if (out == QLatin1String("succeeded") || out == QLatin1String("ok") || out == QLatin1String("success")) {
                entry.succeeded += 1;
                entry.completed += 1;
            } else if (out == QLatin1String("technical_failed") || out == QLatin1String("error") ||
                       out == QLatin1String("failed") || out == QLatin1String("tool_error")) {
                entry.technicalFailed += 1;
                entry.completed += 1;
            } else if (out == QLatin1String("cancelled") || out == QLatin1String("canceled") ||
                       out == QLatin1String("aborted")) {
                entry.cancelled += 1;
                entry.completed += 1;
            } else if (out == QLatin1String("denied")) {
                if (unit == QLatin1String("admission")) {
                    entry.denied += 1;
                    entry.completed += 1;
                } else {
                    // Never record 'denied' outside unit='admission'
                    entry.unknown += 1;
                    entry.completed += 1;
                }
            } else if (out == QLatin1String("unknown")) {
                entry.unknown += 1;
                entry.completed += 1;
            } else {
                entry.unknown += 1;
                entry.completed += 1;
            }
        }

        if (durationMs >= 0) {
            entry.timedCount += 1;
            entry.totalDurationMs += durationMs;
            entry.maxDurationMs = qMax(entry.maxDurationMs, durationMs);
            entry.histogram[static_cast<size_t>(histogramBucketIndex(durationMs))] += 1;
        }

        if (dims.contains(QStringLiteral("observed_ms"))) {
            entry.observedMs += qMax<qint64>(0, dims.value(QStringLiteral("observed_ms")).toVariant().toLongLong());
        }
        if (dims.contains(QStringLiteral("stalls"))) {
            entry.stalls += qMax<qint64>(0, dims.value(QStringLiteral("stalls")).toVariant().toLongLong());
        }
        if (dims.contains(QStringLiteral("eligible"))) {
            entry.eligible += qMax<qint64>(0, dims.value(QStringLiteral("eligible")).toVariant().toLongLong());
        }
        if (dims.contains(QStringLiteral("dropped"))) {
            entry.dropped += qMax<qint64>(0, dims.value(QStringLiteral("dropped")).toVariant().toLongLong());
        }
    }
};

TelemetryState &state()
{
    static TelemetryState st;
    return st;
}

} // namespace

AiRuntimeTelemetry &AiRuntimeTelemetry::instance()
{
    static AiRuntimeTelemetry inst;
    return inst;
}

AiRuntimeTelemetry::~AiRuntimeTelemetry()
{
    stopGuiWatchdog();
}

void AiRuntimeTelemetry::setLogFilePath(const QString &path)
{
    QMutexLocker lk(&telemetryMutex());
    mCustomLogPath = path.trimmed();
}

QString AiRuntimeTelemetry::resolveLogPathLocked() const
{
    if (!mCustomLogPath.isEmpty()) return mCustomLogPath;
    const QString env = qEnvironmentVariable("AICORE_TELEMETRY_PATH").trimmed();
    if (!env.isEmpty()) return env;

    QString baseDir;
    if (AiHostRegistry::host()) {
        baseDir = AiHostRegistry::host()->baseDataDir().trimmed();
    }
    if (baseDir.isEmpty()) {
        baseDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    }
    if (baseDir.isEmpty()) {
        baseDir = QDir::tempPath();
    }
    return QDir(baseDir).filePath(QStringLiteral("diagnostics/ai_flight_recorder.jsonl"));
}

QString AiRuntimeTelemetry::logFilePath() const
{
    QMutexLocker lk(&telemetryMutex());
    return resolveLogPathLocked();
}

void AiRuntimeTelemetry::startGuiWatchdog(int beatIntervalMs, int stallThresholdMs)
{
    if (!QCoreApplication::instance()) return;
    if (QThread::currentThread() != QCoreApplication::instance()->thread()) return;
    if (mWatchdogRunning.exchange(true)) return;

    mStallThresholdMs.store(qBound(100, stallThresholdMs, 30000), std::memory_order_relaxed);
    mMaxObservedStallMs.store(0, std::memory_order_relaxed);
    watchdogClock().restart();
    mLastBeatMs.store(0, std::memory_order_relaxed);

    mBeatTimer = new QTimer(QCoreApplication::instance());
    mBeatTimer->setInterval(qBound(15, beatIntervalMs, 250));
    auto lastPeriodicFlushMs = std::make_shared<qint64>(0);
    auto lastObservationMs = std::make_shared<qint64>(0);
    QObject::connect(mBeatTimer, &QTimer::timeout, mBeatTimer, [this, lastPeriodicFlushMs, lastObservationMs]() {
        const qint64 nowMs = watchdogClock().elapsed();
        const qint64 deltaObsMs = qMax<qint64>(0, nowMs - *lastObservationMs);
        *lastObservationMs = nowMs;
        if (deltaObsMs > 0) {
            mPendingObservedMs.fetch_add(deltaObsMs, std::memory_order_relaxed);
        }
        mLastBeatMs.store(nowMs, std::memory_order_relaxed);
        if (nowMs - *lastPeriodicFlushMs >= 15000) {
            *lastPeriodicFlushMs = nowMs;
            flushPendingTelemetry(false);
        }
    });
    mBeatTimer->start();

    mWatchdogThread = std::thread([this]() {
        bool inStallEpisode = false;
        qint64 episodePeakMs = 0;
        QString episodeOp;
        QString episodeSession;
        qint64 lastBeatObserved = 0;

        while (mWatchdogRunning.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            if (!mWatchdogRunning.load(std::memory_order_relaxed)) break;

            const qint64 now = watchdogClock().elapsed();
            const qint64 beat = mLastBeatMs.load(std::memory_order_relaxed);
            const qint64 stall = now - beat;
            const int thresh = mStallThresholdMs.load(std::memory_order_relaxed);

            qint64 prevMax = mMaxObservedStallMs.load(std::memory_order_relaxed);
            while (stall > prevMax && !mMaxObservedStallMs.compare_exchange_weak(prevMax, stall)) {}

            if (stall >= thresh) {
                if (!inStallEpisode) {
                    inStallEpisode = true;
                    episodePeakMs = stall;
                    lastBeatObserved = beat;
                    QMutexLocker lk(&telemetryMutex());
                    episodeOp = mActiveGuiOp;
                    episodeSession = mActiveSessionId;
                } else {
                    if (stall > episodePeakMs) episodePeakMs = stall;
                    if (episodeOp.isEmpty()) {
                        QMutexLocker lk(&telemetryMutex());
                        if (!mActiveGuiOp.isEmpty()) episodeOp = mActiveGuiOp;
                        if (episodeSession.isEmpty()) episodeSession = mActiveSessionId;
                    }
                }
            } else if (inStallEpisode && beat != lastBeatObserved) {
                recordGuiStall(episodePeakMs, episodeOp, episodeSession);
                inStallEpisode = false;
                episodePeakMs = 0;
                episodeOp.clear();
                episodeSession.clear();
            }
        }
        if (inStallEpisode && episodePeakMs >= mStallThresholdMs.load(std::memory_order_relaxed)) {
            recordGuiStall(episodePeakMs, episodeOp, episodeSession);
        }
    });
}

void AiRuntimeTelemetry::stopGuiWatchdog()
{
    if (!mWatchdogRunning.exchange(false)) return;
    if (mWatchdogThread.joinable()) {
        mWatchdogThread.join();
    }
    if (mBeatTimer) {
        if (QCoreApplication::instance() &&
            QThread::currentThread() == mBeatTimer->thread()) {
            mBeatTimer->stop();
            delete mBeatTimer;
        }
        mBeatTimer = nullptr;
    }
}

void AiRuntimeTelemetry::setActiveGuiOperation(const QString &opTag, const QString &sessionId)
{
    QMutexLocker lk(&telemetryMutex());
    mActiveGuiOp = opTag.trimmed();
    if (!sessionId.trimmed().isEmpty()) {
        mActiveSessionId = sessionId.trimmed();
    }
}

void AiRuntimeTelemetry::clearActiveGuiOperation(const QString &expectedOpTag)
{
    QMutexLocker lk(&telemetryMutex());
    if (expectedOpTag.isEmpty() || mActiveGuiOp == expectedOpTag.trimmed()) {
        mActiveGuiOp.clear();
    }
}

void AiRuntimeTelemetry::appendJsonLineLocked(const QJsonObject &ev)
{
    const QString path = resolveLogPathLocked();
    if (path.isEmpty()) return;

    const QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());

    if (fi.exists() && fi.size() >= kMaxLogFileBytes) {
        const QString rot2 = path + QStringLiteral(".2");
        const QString rot1 = path + QStringLiteral(".1");
        QFile::remove(rot2);
        if (QFileInfo::exists(rot1)) QFile::rename(rot1, rot2);
        QFile::rename(path, rot1);
    }

    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        f.write(QJsonDocument(ev).toJson(QJsonDocument::Compact));
        f.write("\n");
        f.close();
    }
    // File write errors are intentionally NOT logged back into telemetry (zero recursion).
}

void AiRuntimeTelemetry::recordEvent(const QString &kind, const QJsonObject &fields)
{
    if (sInTelemetryDispatch) {
        state().recursionSuppressed.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    DispatchGuard dg;

    QJsonObject ev = fields;
    ev.insert(QStringLiteral("ts"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    ev.insert(QStringLiteral("kind"), kind);
    const bool isGui = QCoreApplication::instance() &&
                       (QThread::currentThread() == QCoreApplication::instance()->thread());
    if (!ev.contains(QStringLiteral("on_gui_thread"))) {
        ev.insert(QStringLiteral("on_gui_thread"), isGui);
    }

    QMutexLocker lk(&telemetryMutex());
    mRingBuffer.append(ev);
    while (mRingBuffer.size() > kMaxRingEvents) {
        mRingBuffer.removeFirst();
    }
    appendJsonLineLocked(ev);
}

void AiRuntimeTelemetry::recordGuiStall(qint64 stallMs, const QString &activeOp, const QString &sessionId)
{
    if (sInTelemetryDispatch) {
        state().recursionSuppressed.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    QJsonObject o{
        {QStringLiteral("stall_ms"), stallMs},
        {QStringLiteral("active_operation"), activeOp.isEmpty() ? QStringLiteral("unknown") : activeOp},
        {QStringLiteral("on_gui_thread"), true}
    };
    if (!sessionId.isEmpty()) o.insert(QStringLiteral("session_id"), sessionId);
    qWarning().noquote() << QStringLiteral("[AiTelemetry] GUI_STALL %1ms op=%2")
                                .arg(stallMs).arg(o.value(QStringLiteral("active_operation")).toString());
    recordEvent(QStringLiteral("gui_stall"), o);

    // Remote threshold >= 600ms (local threshold 400ms preserved in watchdog)
    if (stallMs >= kGuiStallRemoteThresholdMs) {
        QMutexLocker lk(&telemetryMutex());
        auto &st = state();
        // For GUI stalls without an explicit associated run, keep run_id NULL.
        const QString runUuid = st.resolveRunUuidLocked(sessionId);
        const QJsonObject det{
            {QStringLiteral("operation_class"), classifyOperationClass(activeOp)},
            {QStringLiteral("recovered"), true}
        };
        st.enqueueRemoteAnomalyLocked(
            QStringLiteral("gui_stall"), 3, classifyGuiStallStage(activeOp),
            st.ctx.runnerType, st.ctx.executionMode, QStringLiteral("not_used"),
            extractGuiStallToolName(activeOp), QStringLiteral("gui_stall_timeout"),
            runUuid, /*hasDuration=*/true, stallMs, det);
        st.recordMetricsDeltaLocked(
            QStringLiteral("gui_observation"), QString(), -1,
            QJsonObject{{QStringLiteral("stalls"), 1},
                        {QStringLiteral("runner_type"), st.ctx.runnerType},
                        {QStringLiteral("execution_mode"), st.ctx.executionMode}});
    }
}

void AiRuntimeTelemetry::recordToolExecution(const QString &toolName,
                                             qint64 durationMs,
                                             bool ok,
                                             bool ranOnGuiThread,
                                             bool isHeavyTool,
                                             const QString &errorCode,
                                             const QString &errorSummary,
                                             const QString &sessionId)
{
    if (sInTelemetryDispatch) {
        state().recursionSuppressed.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    QString normErrCode;
    ToolFailureClass failClass = ToolFailureClass::Unclassified;
    if (!ok) {
        failClass = classifyToolFailure(errorCode, &normErrCode);
    }

    QJsonObject base{
        {QStringLiteral("tool"), toolName},
        {QStringLiteral("duration_ms"), durationMs},
        {QStringLiteral("ok"), ok},
        {QStringLiteral("on_gui_thread"), ranOnGuiThread},
        {QStringLiteral("is_heavy_tool"), isHeavyTool}
    };
    if (!sessionId.isEmpty()) base.insert(QStringLiteral("session_id"), sessionId);
    if (!ok) {
        base.insert(QStringLiteral("error_code"), normErrCode);
    } else if (!errorCode.isEmpty()) {
        base.insert(QStringLiteral("error_code"), errorCode);
    }
    if (!errorSummary.isEmpty()) base.insert(QStringLiteral("error"), sanitizeShortSummary(errorSummary));

    if (ranOnGuiThread && (isHeavyTool || durationMs >= kGuiHeavyCallThresholdMs)) {
        qWarning().noquote() << QStringLiteral("[AiTelemetry] GUI_THREAD_HEAVY_TOOL tool=%1 dur=%2ms")
                                    .arg(toolName).arg(durationMs);
        recordEvent(QStringLiteral("gui_thread_heavy_tool"), base);

        QMutexLocker lk(&telemetryMutex());
        auto &st = state();
        const QString runUuid = st.resolveRunUuidLocked(sessionId);
        const QJsonObject det{
            {QStringLiteral("heavy"), isHeavyTool},
            {QStringLiteral("on_gui_thread"), true}
        };
        st.enqueueRemoteAnomalyLocked(
            QStringLiteral("gui_thread_heavy_tool"), 2, QStringLiteral("tool_execution"),
            st.ctx.runnerType, st.ctx.executionMode, QStringLiteral("not_used"),
            toolName, QStringLiteral("heavy_on_gui_thread"),
            runUuid, /*hasDuration=*/(durationMs >= 0), durationMs, det);
    }

    if (!ok) {
        recordEvent(QStringLiteral("tool_error"), base);
        // Only technical errors with recognized normalized code go to remote sink.
        // Cancellations, policy denials, and unclassified codes stay strictly local.
        if (failClass == ToolFailureClass::TechnicalError) {
            QMutexLocker lk(&telemetryMutex());
            auto &st = state();
            const QString runUuid = st.resolveRunUuidLocked(sessionId);
            const bool retryable = (normErrCode == QLatin1String("timeout") ||
                                    normErrCode == QLatin1String("network_error") ||
                                    normErrCode == QLatin1String("connection_failed") ||
                                    normErrCode == QLatin1String("rate_limited") ||
                                    normErrCode == QLatin1String("io_write_failed") ||
                                    normErrCode == QLatin1String("process_timeout"));
            const QJsonObject det{
                {QStringLiteral("retryable"), retryable},
                {QStringLiteral("attempt_bucket"), attemptBucketFor(1)}
            };
            st.enqueueRemoteAnomalyLocked(
                QStringLiteral("tool_error"), 3, QStringLiteral("tool_execution"),
                st.ctx.runnerType, st.ctx.executionMode, QStringLiteral("not_used"),
                toolName, normErrCode,
                runUuid, /*hasDuration=*/(durationMs >= 0), durationMs, det);
        }
    } else if (durationMs >= kToolSlowThresholdMs) {
        recordEvent(QStringLiteral("tool_slow"), base);
        QMutexLocker lk(&telemetryMutex());
        auto &st = state();
        const QString runUuid = st.resolveRunUuidLocked(sessionId);
        const QJsonObject det{{QStringLiteral("heavy"), isHeavyTool}};
        st.enqueueRemoteAnomalyLocked(
            QStringLiteral("tool_slow"), 2, QStringLiteral("tool_execution"),
            st.ctx.runnerType, st.ctx.executionMode, QStringLiteral("not_used"),
            toolName, QStringLiteral("slow_tool"),
            runUuid, /*hasDuration=*/true, durationMs, det);
    }
}

void AiRuntimeTelemetry::recordChatError(const QString &provider,
                                         const QString &model,
                                         const QString &errorCode,
                                         const QString &errorSummary,
                                         const QString &sessionId)
{
    if (sInTelemetryDispatch) {
        state().recursionSuppressed.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    const QString rawCode = errorCode.trimmed().toLower();
    const bool isCancelled = cancellationCodes().contains(rawCode);
    QString normErr = rawCode;
    bool isKnown = knownChatErrorCodes().contains(rawCode);
    if (!isKnown) {
        static const QRegularExpression reHttp(QStringLiteral("^http_([45]\\d\\d)$"));
        isKnown = reHttp.match(rawCode).hasMatch();
    }
    if (!isKnown && !isCancelled) {
        normErr = QStringLiteral("unclassified");
    }

    QJsonObject o{
        {QStringLiteral("provider"), provider},
        {QStringLiteral("model"), model},
        {QStringLiteral("error_code"), isCancelled ? QStringLiteral("cancelled") : normErr},
        {QStringLiteral("error"), sanitizeShortSummary(errorSummary)}
    };
    if (!sessionId.isEmpty()) o.insert(QStringLiteral("session_id"), sessionId);
    recordEvent(QStringLiteral("chat_error"), o);

    if (isCancelled || !isKnown) return;

    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    const QString runUuid = st.resolveRunUuidLocked(sessionId);
    const QString provType = normalizeProviderType(provider);
    const QJsonObject det{
        {QStringLiteral("http_class"), extractHttpClass(normErr)},
        {QStringLiteral("streaming"), false}
    };
    st.enqueueRemoteAnomalyLocked(
        QStringLiteral("chat_error"), 3, QStringLiteral("model_request"),
        st.ctx.runnerType, st.ctx.executionMode, provType,
        QStringLiteral("none"), normErr,
        runUuid, /*hasDuration=*/false, -1, det);
}

void AiRuntimeTelemetry::recordDeliverableAnomaly(const QString &sessionId, const QString &details)
{
    if (sInTelemetryDispatch) {
        state().recursionSuppressed.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    QJsonObject o{
        {QStringLiteral("details"), sanitizeShortSummary(details, 400)}
    };
    if (!sessionId.isEmpty()) o.insert(QStringLiteral("session_id"), sessionId);
    recordEvent(QStringLiteral("deliverable_anomaly"), o);

    QString reason = normalizeDeliverableReason(details);
    QString format = normalizeDeliverableFormat(details);
    QString toolName = QStringLiteral("none");
    int expectedCount = 0;
    int actualCount = 0;
    bool hasExpected = false;
    bool hasActual = false;

    const QByteArray rawUtf8 = details.trimmed().toUtf8();
    if (rawUtf8.startsWith('{')) {
        const QJsonDocument doc = QJsonDocument::fromJson(rawUtf8);
        if (doc.isObject()) {
            const QJsonObject j = doc.object();
            if (j.contains(QStringLiteral("reason"))) {
                reason = normalizeDeliverableReason(j.value(QStringLiteral("reason")).toString());
            }
            if (j.contains(QStringLiteral("format"))) {
                format = normalizeDeliverableFormat(j.value(QStringLiteral("format")).toString());
            }
            if (j.contains(QStringLiteral("tool_name"))) {
                toolName = normalizeToolName(j.value(QStringLiteral("tool_name")).toString());
            }
            if (j.contains(QStringLiteral("expected_count"))) {
                expectedCount = qBound(0, j.value(QStringLiteral("expected_count")).toInt(0), 65535);
                hasExpected = true;
            }
            if (j.contains(QStringLiteral("actual_count"))) {
                actualCount = qBound(0, j.value(QStringLiteral("actual_count")).toInt(0), 65535);
                hasActual = true;
            }
        }
    } else {
        static const QRegularExpression reCount(QStringLiteral("(\\d+)\\s+same[-_ ]kind"));
        const QRegularExpressionMatch m = reCount.match(details.toLower());
        if (m.hasMatch()) {
            actualCount = qBound(0, m.captured(1).toInt(), 65535);
            expectedCount = 3;
            hasExpected = true;
            hasActual = true;
        }
    }

    QJsonObject det{
        {QStringLiteral("reason"), reason},
        {QStringLiteral("format"), format}
    };
    if (hasExpected) det.insert(QStringLiteral("expected_count"), expectedCount);
    if (hasActual) det.insert(QStringLiteral("actual_count"), actualCount);

    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    const QString runUuid = st.resolveRunUuidLocked(sessionId);
    st.enqueueRemoteAnomalyLocked(
        QStringLiteral("deliverable_anomaly"), 4, QStringLiteral("deliverable_verify"),
        st.ctx.runnerType, st.ctx.executionMode, QStringLiteral("not_used"),
        toolName, errorCodeForDeliverableReason(reason),
        runUuid, /*hasDuration=*/false, -1, det);
}

void AiRuntimeTelemetry::recordAuditWriteError(const QString &errorSummary)
{
    // Strictly LOCAL — never enqueued to remote anomaly sink.
    recordEvent(QStringLiteral("audit_write_error"), QJsonObject{
        {QStringLiteral("error"), sanitizeShortSummary(errorSummary, 320)}
    });
}

void AiRuntimeTelemetry::recordEnterprisePolicyStatus(bool loaded, int corporateProfilesCount, const QString &note)
{
    // Strictly LOCAL — never enqueued to remote anomaly sink.
    QJsonObject o{
        {QStringLiteral("loaded"), loaded},
        {QStringLiteral("corporate_profiles_count"), corporateProfilesCount}
    };
    if (!note.isEmpty()) o.insert(QStringLiteral("note"), sanitizeShortSummary(note));
    recordEvent(QStringLiteral("enterprise_policy_status"), o);
}

quint64 AiRuntimeTelemetry::registerTelemetrySink(AnomalySinkFn anomalySink, MetricsDeltaSinkFn metricsSink)
{
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    const quint64 token = st.nextSinkToken++;
    st.sinkToken = token;
    st.anomalySink = std::move(anomalySink);
    st.metricsSink = std::move(metricsSink);
    return token;
}

void AiRuntimeTelemetry::unregisterTelemetrySink(quint64 token)
{
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    if (token == 0 || st.sinkToken != token) return;
    st.discardUnsentForContextLocked(QStringLiteral("sink_unregistered"));
    st.sinkToken = 0;
    st.anomalySink = {};
    st.metricsSink = {};
}

void AiRuntimeTelemetry::setTelemetryContext(const QJsonObject &ctxObj)
{
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    TelemetryContext next = st.ctx;

    if (ctxObj.contains(QStringLiteral("env"))) {
        next.environment = allowOrDefault(ctxObj.value(QStringLiteral("env")).toString(),
                                          allowedEnvironments(), next.environment);
    }
    if (ctxObj.contains(QStringLiteral("environment"))) {
        next.environment = allowOrDefault(ctxObj.value(QStringLiteral("environment")).toString(),
                                          allowedEnvironments(), next.environment);
    }
    if (ctxObj.contains(QStringLiteral("host_kind"))) {
        next.hostKind = allowOrDefault(ctxObj.value(QStringLiteral("host_kind")).toString(),
                                       allowedHostKinds(), next.hostKind);
    }
    if (ctxObj.contains(QStringLiteral("build_id"))) {
        next.buildId = clampStr(ctxObj.value(QStringLiteral("build_id")).toString(), 64, QStringLiteral("unknown"));
    }
    if (ctxObj.contains(QStringLiteral("aicore_build_id"))) {
        next.aicoreBuildId = clampStr(ctxObj.value(QStringLiteral("aicore_build_id")).toString(), 64, QStringLiteral("unknown"));
    }
    if (ctxObj.contains(QStringLiteral("dwg_build_id"))) {
        next.dwgBuildId = clampStr(ctxObj.value(QStringLiteral("dwg_build_id")).toString(), 64, QStringLiteral("unknown"));
    }
    if (ctxObj.contains(QStringLiteral("app_version"))) {
        next.appVersion = clampStr(ctxObj.value(QStringLiteral("app_version")).toString(), 48, QStringLiteral("unknown"));
    }
    if (ctxObj.contains(QStringLiteral("aicore_version"))) {
        next.aicoreVersion = clampStr(ctxObj.value(QStringLiteral("aicore_version")).toString(), 48, QStringLiteral("unknown"));
    }
    if (ctxObj.contains(QStringLiteral("dwg_core_version"))) {
        next.dwgCoreVersion = clampStr(ctxObj.value(QStringLiteral("dwg_core_version")).toString(), 48, QStringLiteral("unknown"));
    }
    if (ctxObj.contains(QStringLiteral("qt_version"))) {
        next.qtVersion = clampStr(ctxObj.value(QStringLiteral("qt_version")).toString(), 48, QString::fromLatin1(qVersion()));
    }
    if (ctxObj.contains(QStringLiteral("installation_id"))) {
        const QString inst = ctxObj.value(QStringLiteral("installation_id")).toString().trimmed().toLower();
        next.installationId = isValidUuid(inst) ? inst : QString();
    }
    if (ctxObj.contains(QStringLiteral("runner_type"))) {
        next.runnerType = allowOrDefault(ctxObj.value(QStringLiteral("runner_type")).toString(),
                                         allowedRunnerTypes(), next.runnerType);
    }
    if (ctxObj.contains(QStringLiteral("execution_mode"))) {
        next.executionMode = allowOrDefault(ctxObj.value(QStringLiteral("execution_mode")).toString(),
                                            allowedExecutionModes(), next.executionMode);
    }
    if (ctxObj.contains(QStringLiteral("remote_enabled"))) {
        next.remoteEnabled = ctxObj.value(QStringLiteral("remote_enabled")).toBool(false);
    } else if (ctxObj.contains(QStringLiteral("enabled"))) {
        next.remoteEnabled = ctxObj.value(QStringLiteral("enabled")).toBool(false);
    }

    if (st.ctx.remoteEnabled && !next.remoteEnabled) {
        st.discardUnsentForContextLocked(QStringLiteral("disabled"));
        mPendingObservedMs.store(0, std::memory_order_relaxed);
    } else if (!st.ctx.remoteEnabled && next.remoteEnabled) {
        // Discard any GUI observation duration accumulated while remote telemetry was disabled.
        mPendingObservedMs.store(0, std::memory_order_relaxed);
    } else if (st.ctx.contextSignatureDiffersFrom(next)) {
        st.closeExpiredWindowsLocked(st.nowMonoMs(), /*forceAll=*/true);
    }
    st.ctx = next;
}

void AiRuntimeTelemetry::flushPendingTelemetry(bool forceCloseWindows)
{
    AnomalySinkFn anomalySinkCopy;
    MetricsDeltaSinkFn metricsSinkCopy;
    QList<QJsonObject> anomaliesToEmit;
    QList<QJsonObject> metricsToEmit;

    {
        QMutexLocker lk(&telemetryMutex());
        auto &st = state();
        const qint64 nowMono = st.nowMonoMs();
        st.closeExpiredWindowsLocked(nowMono, forceCloseWindows);
        st.expirePendingLocked(nowMono);

        const qint64 pendingObsMs = mPendingObservedMs.exchange(0, std::memory_order_relaxed);
        if (pendingObsMs > 0 && st.ctx.remoteEnabled) {
            st.recordMetricsDeltaLocked(
                QStringLiteral("gui_observation"), QString(), -1,
                QJsonObject{{QStringLiteral("observed_ms"), pendingObsMs},
                            {QStringLiteral("runner_type"), st.ctx.runnerType},
                            {QStringLiteral("execution_mode"), st.ctx.executionMode}});
        }

        if (!st.ctx.remoteEnabled || st.sinkToken == 0) {
            return;
        }

        anomalySinkCopy = st.anomalySink;
        metricsSinkCopy = st.metricsSink;

        if (anomalySinkCopy) {
            // Stable order: higher severity first, then oldest closedMonoMs
            for (int i = 0; i < st.pendingQueue.size();) {
                const auto &g = st.pendingQueue.at(i);
                const bool isRetry = (g.retryCount > 0);
                const qint64 lastEmit = st.lastEmittedMonoByFp.value(g.fingerprint, -kRateLimitMs - 1);
                if (!isRetry && (nowMono - lastEmit < kRateLimitMs)) {
                    ++i;
                    continue;
                }
                AnomalyGroup taken = st.pendingQueue.takeAt(i);
                if (!isRetry) {
                    st.lastEmittedMonoByFp.insert(taken.fingerprint, nowMono);
                }
                const QJsonObject rec = taken.buildRecord();
                anomaliesToEmit.append(rec);
                st.inFlightGroups.insert(taken.eventId, std::move(taken));
            }
        }

        if (metricsSinkCopy) {
            for (auto &batch : st.retryMetricsBatches) {
                metricsToEmit.append(batch.payload);
                st.inFlightMetricsBatches.insert(batch.batchId, batch);
            }
            st.retryMetricsBatches.clear();

            if (!st.pendingMetrics.isEmpty()) {
                QJsonArray entriesArr;
                for (auto it = st.pendingMetrics.cbegin(); it != st.pendingMetrics.cend(); ++it) {
                    entriesArr.append(it.value().toJson());
                }
                st.pendingMetrics.clear();

                const QString batchId = generateUuidV4();
                const QJsonObject batchObj{
                    {QStringLiteral("schema_version"), 1},
                    {QStringLiteral("batch_id"), batchId},
                    {QStringLiteral("emitted_at_utc"), formatUtcIso(st.nowWallUtcMs())},
                    {QStringLiteral("entries"), entriesArr}
                };
                InFlightMetricsBatch inf;
                inf.batchId = batchId;
                inf.payload = batchObj;
                inf.sinkGeneration = st.sinkToken;
                st.inFlightMetricsBatches.insert(batchId, inf);
                metricsToEmit.append(batchObj);
            }
        }
    }

    // Invoke callbacks OUTSIDE mutex under recursion guard.
    if (anomalySinkCopy && !anomaliesToEmit.isEmpty()) {
        for (const QJsonObject &rec : anomaliesToEmit) {
            DispatchGuard dg;
            try {
                anomalySinkCopy(rec);
            } catch (...) {
                state().sinkErrors.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    if (metricsSinkCopy && !metricsToEmit.isEmpty()) {
        for (const QJsonObject &batch : metricsToEmit) {
            DispatchGuard dg;
            try {
                metricsSinkCopy(batch);
            } catch (...) {
                state().sinkErrors.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
}

void AiRuntimeTelemetry::notifyTelemetryAck(const QString &eventIdOrBatchId,
                                            const QString &status,
                                            bool isMetricsBatch)
{
    const QString id = eventIdOrBatchId.trimmed().toLower();
    const QString stLower = status.trimmed().toLower();
    if (id.isEmpty()) return;

    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    const qint64 nowMono = st.nowMonoMs();
    const qint64 nowWall = st.nowWallUtcMs();

    if (isMetricsBatch) {
        auto it = st.inFlightMetricsBatches.find(id);
        if (it == st.inFlightMetricsBatches.end()) return;
        InFlightMetricsBatch batch = it.value();
        st.inFlightMetricsBatches.erase(it);

        if (stLower == QLatin1String("accepted") || stLower == QLatin1String("duplicate")) {
            st.ackedMetricsBatches += 1;
            st.lastAckWallMs = nowWall;
        } else if (stLower == QLatin1String("failed")) {
            if (batch.retryCount < kMaxRetries) {
                batch.retryCount += 1;
                st.retryMetricsBatches.append(std::move(batch));
            } else {
                st.addDrop(QStringLiteral("metrics_retry_exhausted"), 1);
            }
        } else {
            st.addDrop(QStringLiteral("metrics_rejected"), 1);
        }
        return;
    }

    auto it = st.inFlightGroups.find(id);
    if (it == st.inFlightGroups.end()) return; // idempotent duplicate or unknown ID
    AnomalyGroup g = it.value();
    st.inFlightGroups.erase(it);

    if (stLower == QLatin1String("accepted") || stLower == QLatin1String("duplicate")) {
        st.ackedGroups += 1;
        st.ackedOccurrences += g.occurrenceCount;
        st.lastAckWallMs = nowWall;
    } else if (stLower == QLatin1String("failed")) {
        if (g.retryCount < kMaxRetries) {
            g.retryCount += 1;
            g.closedMonoMs = nowMono;
            if (st.openGroups.size() + st.pendingQueue.size() >= kMaxOpenPlusPendingGroups) {
                if (!st.evictLowestPriorityPendingLocked()) {
                    st.addDrop(QStringLiteral("queue_full"), g.occurrenceCount);
                    return;
                }
            }
            st.pendingQueue.append(std::move(g));
        } else {
            st.addDrop(QStringLiteral("retry_exhausted"), g.occurrenceCount);
        }
    } else {
        st.addDrop(QStringLiteral("rejected"), g.occurrenceCount);
    }
}

QString AiRuntimeTelemetry::rotateSession(const QString &reason)
{
    Q_UNUSED(reason);
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    st.closeExpiredWindowsLocked(st.nowMonoMs(), /*forceAll=*/true);
    st.sessionId = generateUuidV4();
    // Preserve active run UUID bindings across session/tab switches so
    // background runs keep their run_id until endRunUuid() or reset.
    st.sessionNormalUsed = 0;
    st.sessionReserveUsed = 0;
    return st.sessionId;
}

QString AiRuntimeTelemetry::beginRunUuid(const QString &logicalRunId)
{
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    const QString uuid = generateUuidV4();
    const QString key = logicalRunId.trimmed();
    if (key.isEmpty()) {
        st.anonymousActiveRunUuid = uuid;
    } else {
        st.runUuidByLogicalId.insert(key, uuid);
    }
    return uuid;
}

void AiRuntimeTelemetry::endRunUuid(const QString &logicalRunId)
{
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    const QString key = logicalRunId.trimmed();
    if (key.isEmpty()) {
        st.anonymousActiveRunUuid.clear();
    } else {
        st.runUuidByLogicalId.remove(key);
    }
}

QString AiRuntimeTelemetry::processUuid() const
{
    QMutexLocker lk(&telemetryMutex());
    return state().processId;
}

QString AiRuntimeTelemetry::currentSessionUuid() const
{
    QMutexLocker lk(&telemetryMutex());
    return state().sessionId;
}

QString AiRuntimeTelemetry::currentRunUuid(const QString &logicalRunId) const
{
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    const QString key = logicalRunId.trimmed();
    if (key.isEmpty()) return st.anonymousActiveRunUuid;
    return st.runUuidByLogicalId.value(key);
}

void AiRuntimeTelemetry::recordMetricsDelta(const QString &unit,
                                            const QString &outcome,
                                            qint64 durationMs,
                                            const QJsonObject &dims)
{
    if (sInTelemetryDispatch) {
        state().recursionSuppressed.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    QMutexLocker lk(&telemetryMutex());
    state().recordMetricsDeltaLocked(unit, outcome, durationMs, dims);
}

void AiRuntimeTelemetry::recordAdmissionDecision(const QString &toolName,
                                                 const QString &denialCode,
                                                 const QJsonObject &dims)
{
    Q_UNUSED(denialCode);
    if (sInTelemetryDispatch) {
        state().recursionSuppressed.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    QJsonObject d = dims;
    if (!d.contains(QStringLiteral("tool_name"))) {
        d.insert(QStringLiteral("tool_name"), normalizeToolName(toolName));
    }
    QMutexLocker lk(&telemetryMutex());
    state().recordMetricsDeltaLocked(QStringLiteral("admission"), QStringLiteral("denied"), -1, d);
}

QString AiRuntimeTelemetry::computeFingerprintV1(int fpVersion,
                                                 const QString &kind,
                                                 const QString &stage,
                                                 const QString &toolName,
                                                 const QString &providerType,
                                                 const QString &errorCode,
                                                 const QString &runnerType,
                                                 const QString &executionMode)
{
    const QJsonArray arr{
        fpVersion,
        kind,
        stage,
        toolName,
        providerType,
        errorCode,
        runnerType,
        executionMode
    };
    const QByteArray canonical = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(canonical, QCryptographicHash::Sha256).toHex());
}

void AiRuntimeTelemetry::setClockOverride(std::function<qint64()> monotonicMsFn,
                                          std::function<qint64()> wallUtcMsFn)
{
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    st.monoClockFn = std::move(monotonicMsFn);
    st.wallClockFn = std::move(wallUtcMsFn);
}

void AiRuntimeTelemetry::clearClockOverride()
{
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    st.monoClockFn = {};
    st.wallClockFn = {};
}

void AiRuntimeTelemetry::resetTelemetryStateForTests()
{
    QMutexLocker lk(&telemetryMutex());
    auto &st = state();
    st.processId = generateUuidV4();
    st.sessionId = generateUuidV4();
    st.runUuidByLogicalId.clear();
    st.anonymousActiveRunUuid.clear();
    st.ctx = TelemetryContext{};
    st.anomalySink = {};
    st.metricsSink = {};
    st.sinkToken = 0;
    st.monoClockFn = {};
    st.wallClockFn = {};
    st.openGroups.clear();
    st.pendingQueue.clear();
    st.inFlightGroups.clear();
    st.lastEmittedMonoByFp.clear();
    st.processGroupTimestampsMono.clear();
    st.sessionNormalUsed = 0;
    st.sessionReserveUsed = 0;
    st.droppedByReason.clear();
    st.ackedGroups = 0;
    st.ackedOccurrences = 0;
    st.lastAckWallMs = 0;
    st.pendingMetrics.clear();
    st.retryMetricsBatches.clear();
    st.inFlightMetricsBatches.clear();
    st.ackedMetricsBatches = 0;
    st.sinkErrors.store(0, std::memory_order_relaxed);
    st.recursionSuppressed.store(0, std::memory_order_relaxed);
    mPendingObservedMs.store(0, std::memory_order_relaxed);
}

QJsonObject AiRuntimeTelemetry::telemetryPipelineStats() const
{
    QMutexLocker lk(&telemetryMutex());
    const auto &st = state();
    QJsonObject droppedObj;
    qint64 totalDropped = 0;
    for (auto it = st.droppedByReason.cbegin(); it != st.droppedByReason.cend(); ++it) {
        droppedObj.insert(it.key(), it.value());
        totalDropped += it.value();
    }
    return QJsonObject{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("remote_enabled"), st.ctx.remoteEnabled},
        {QStringLiteral("sink_registered"), st.sinkToken != 0 && static_cast<bool>(st.anomalySink)},
        {QStringLiteral("sink_generation"), static_cast<qint64>(st.sinkToken)},
        {QStringLiteral("process_id"), st.processId},
        {QStringLiteral("session_id"), st.sessionId},
        {QStringLiteral("open_groups"), st.openGroups.size()},
        {QStringLiteral("pending_groups"), st.pendingQueue.size()},
        {QStringLiteral("in_flight_groups"), st.inFlightGroups.size()},
        {QStringLiteral("acked_groups"), st.ackedGroups},
        {QStringLiteral("acked_occurrences"), st.ackedOccurrences},
        {QStringLiteral("session_normal_used"), st.sessionNormalUsed},
        {QStringLiteral("session_reserve_used"), st.sessionReserveUsed},
        {QStringLiteral("process_hour_used"), st.processGroupTimestampsMono.size()},
        {QStringLiteral("dropped_by_reason"), droppedObj},
        {QStringLiteral("total_dropped_episodes"), totalDropped},
        {QStringLiteral("sink_errors"), st.sinkErrors.load(std::memory_order_relaxed)},
        {QStringLiteral("recursion_suppressed"), st.recursionSuppressed.load(std::memory_order_relaxed)},
        {QStringLiteral("pending_metrics_entries"), st.pendingMetrics.size()},
        {QStringLiteral("in_flight_metrics_batches"), st.inFlightMetricsBatches.size()},
        {QStringLiteral("acked_metrics_batches"), st.ackedMetricsBatches},
        {QStringLiteral("last_ack_utc"), st.lastAckWallMs > 0 ? QJsonValue(formatUtcIso(st.lastAckWallMs)) : QJsonValue(QJsonValue::Null)}
    };
}

QList<QJsonObject> AiRuntimeTelemetry::recentEvents(int maxCount, const QString &kindFilter) const
{
    QMutexLocker lk(&telemetryMutex());
    QList<QJsonObject> out;
    for (int i = mRingBuffer.size() - 1; i >= 0; --i) {
        const auto &ev = mRingBuffer.at(i);
        if (!kindFilter.isEmpty() && ev.value(QStringLiteral("kind")).toString() != kindFilter) {
            continue;
        }
        out.prepend(ev);
        if (maxCount > 0 && out.size() >= maxCount) break;
    }
    return out;
}

int AiRuntimeTelemetry::countEventsByKind(const QString &kind) const
{
    QMutexLocker lk(&telemetryMutex());
    int cnt = 0;
    for (const auto &ev : mRingBuffer) {
        if (ev.value(QStringLiteral("kind")).toString() == kind) ++cnt;
    }
    return cnt;
}

QJsonObject AiRuntimeTelemetry::buildDiagnosticSummary() const
{
    QMutexLocker lk(&telemetryMutex());
    QJsonObject counts;
    for (const auto &ev : mRingBuffer) {
        const QString k = ev.value(QStringLiteral("kind")).toString();
        counts.insert(k, counts.value(k).toInt(0) + 1);
    }
    QJsonArray recentArr;
    const int start = qMax(0, mRingBuffer.size() - 50);
    for (int i = start; i < mRingBuffer.size(); ++i) {
        recentArr.append(mRingBuffer.at(i));
    }
    return QJsonObject{
        {QStringLiteral("generated_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {QStringLiteral("log_path"), resolveLogPathLocked()},
        {QStringLiteral("watchdog_running"), mWatchdogRunning.load(std::memory_order_relaxed)},
        {QStringLiteral("max_gui_stall_ms"), mMaxObservedStallMs.load(std::memory_order_relaxed)},
        {QStringLiteral("total_buffered_events"), mRingBuffer.size()},
        {QStringLiteral("counts_by_kind"), counts},
        {QStringLiteral("recent_events"), recentArr}
    };
}

bool AiRuntimeTelemetry::exportDiagnosticReport(const QString &filePath, QString *errOut) const
{
    const QJsonObject summary = buildDiagnosticSummary();
    QFileInfo fi(filePath);
    QDir().mkpath(fi.absolutePath());
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = f.errorString();
        return false;
    }
    f.write(QJsonDocument(summary).toJson(QJsonDocument::Indented));
    f.close();
    return true;
}

void AiRuntimeTelemetry::clearInMemoryEvents()
{
    QMutexLocker lk(&telemetryMutex());
    mRingBuffer.clear();
    mMaxObservedStallMs.store(0, std::memory_order_relaxed);
}
