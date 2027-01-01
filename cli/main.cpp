#include "AiAgentService.h"
#include "AiChangeRegisterService.h"
#include "AiDomainGuide.h"
#include "AiEvalEngine.h"
#include "AiEvalStore.h"
#include "artifacts/AiWorkspaceOverlay.h"
#include "contracts/AiCoreContracts.h"
#include "runtime/AiIncrementalCheckRunner.h"
#include "runtime/AiProjectSemanticGraph.h"
#include "runtime/AiRunContext.h"
#include "security/AiChannelAuthzGuard.h"
#include "AiPrivacyShield.h"
#include "AiToolCancellation.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibraryInfo>
#include <QScopeGuard>
#include <QSet>
#include <QUuid>

#include <atomic>
#include <cstdio>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace {

std::atomic_bool gCancelFlag{false};

#ifdef Q_OS_WIN
BOOL WINAPI consoleCtrlHandler(DWORD ctrlType)
{
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT || ctrlType == CTRL_CLOSE_EVENT) {
        gCancelFlag.store(true, std::memory_order_release);
        return TRUE;
    }
    return FALSE;
}
#endif

void printJsonStdout(const QJsonObject &obj)
{
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n';
    std::fwrite(bytes.constData(), 1, static_cast<size_t>(bytes.size()), stdout);
    std::fflush(stdout);
}

/// Captions in previews and PDF need fonts, which Qt provides only to a GUI application. The "offscreen"
/// platform opens no windows. Qt aborts when the plugin is missing, so in that case stay with the plain one.
std::unique_ptr<QCoreApplication> createApplication(int &argc, char **argv)
{
    QString exeDir;
#ifdef Q_OS_WIN
    wchar_t exe[4096];
    const DWORD n = GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe)));
    if (n > 0 && n < std::size(exe)) exeDir = QFileInfo(QString::fromWCharArray(exe, int(n))).absolutePath();
#else
    exeDir = QFileInfo(QFile::symLinkTarget(QStringLiteral("/proc/self/exe"))).absolutePath();
#endif
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    const QString platform = qEnvironmentVariable("QT_QPA_PLATFORM").section(QLatin1Char(':'), 0, 0);

    QStringList dirs = qEnvironmentVariable("QT_QPA_PLATFORM_PLUGIN_PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
    QStringList roots = qEnvironmentVariable("QT_PLUGIN_PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
    roots << exeDir << exeDir + QStringLiteral("/plugins") << QLibraryInfo::path(QLibraryInfo::PluginsPath);
    for (const QString &r : std::as_const(roots)) dirs << r + QStringLiteral("/platforms");
    for (const QString &d : std::as_const(dirs)) {
        if (!QFileInfo::exists(QStringLiteral("%1/q%2.dll").arg(d, platform)) &&
            !QFileInfo::exists(QStringLiteral("%1/libq%2.so").arg(d, platform))) continue;
#ifdef Q_OS_WIN
        if (platform == QLatin1String("offscreen") && !qEnvironmentVariableIsSet("QT_QPA_FONTDIR")) {
            wchar_t win[MAX_PATH];
            const UINT w = GetWindowsDirectoryW(win, MAX_PATH);
            if (w > 0 && w < MAX_PATH) {
                qputenv("QT_QPA_FONTDIR", QDir(QString::fromWCharArray(win, int(w))).filePath(QStringLiteral("Fonts")).toLocal8Bit());
            }
        }
#endif
        return std::make_unique<QGuiApplication>(argc, argv);
    }
    return std::make_unique<QCoreApplication>(argc, argv);
}

int failWithError(const QString &msg, int code = 2)
{
    printJsonStdout(QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("exit_code"), code},
        {QStringLiteral("status"), code == 30 ? QStringLiteral("cancelled") : QStringLiteral("error")},
        {QStringLiteral("error"), msg}
    });
    return code;
}

struct McpServerConfig {
    QStringList workspaces;
    QString mode = QStringLiteral("readonly"); // "readonly" | "plan" | "autonomous"
    QString standardsProfile;
    bool compactTools = false;
    bool localPilot = false;
};

int runMcpStdioServer(const McpServerConfig &cfg)
{
#ifdef Q_OS_WIN
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    std::unique_ptr<AiScopedRuntimeProfile> localPilotGuard;
    if (cfg.localPilot) {
        localPilotGuard = std::make_unique<AiScopedRuntimeProfile>(AiRuntimeProfile::LocalPilot);
    }

    QStringList workspaces;
    for (const QString &w : cfg.workspaces) {
        const QString trimmed = w.trimmed();
        if (trimmed.isEmpty()) continue;
        const QFileInfo fi(trimmed);
        const QString norm = fi.exists()
            ? QDir::cleanPath(fi.canonicalFilePath())
            : QDir::cleanPath(fi.absoluteFilePath());
        if (!norm.isEmpty() && !workspaces.contains(norm)) {
            workspaces.append(norm);
        }
    }

    AiToolExecutionContext ctx;
    if (cfg.mode == QLatin1String("readonly")) {
        ctx = AiToolExecutionContext::makeReadOnly(QStringLiteral("bridge"), false);
        if (!workspaces.isEmpty()) {
            ctx.fileBoundary.enforceBoundaries = true;
            ctx.fileBoundary.allowedReadRoots = workspaces;
            ctx.fileBoundary.allowedWriteRoots.clear();
            ctx.trustedAllowedFolders = workspaces;
        }
    } else {
        const int execMode = (cfg.mode == QLatin1String("plan")) ? 0 : 2;
        ctx = AiToolExecutionContext::makeInteractiveChat(execMode, workspaces, false);
        ctx.channel = QStringLiteral("bridge");
        ctx.forceNoDbUpload = true;
        ctx.allowProjectMutate = false;
        ctx.allowScheduleMutate = false;
        ctx.allowExternalProcesses = false;
        ctx.allowNetwork = false;
        ctx.fileBoundary.enforceBoundaries = true;
        ctx.fileBoundary.allowedReadRoots = workspaces;
        ctx.fileBoundary.allowedWriteRoots = workspaces;
        if (!workspaces.isEmpty()) {
            ctx.fileBoundary.workspaceOutputRoot = workspaces.first();
        }
        ctx.fileBoundary.allowTransactionalInPlaceUpdate =
            (cfg.mode == QLatin1String("autonomous") && !workspaces.isEmpty());
    }
    if (cfg.localPilot) {
        ctx = ctx.intersectWith(AiToolExecutionContext::makeLocalPilot(
            QStringLiteral("local_pilot"),
            cfg.mode == QLatin1String("autonomous"),
            true));
    }
    ctx.sessionSpillDir = QDir(QDir::tempPath()).filePath(
        QStringLiteral("aicore_spills/mcp_%1").arg(QCoreApplication::applicationPid()));

    AiWorkspaceOverlay overlay;
    overlay.configure(cfg.mode == QLatin1String("plan")
                          ? AiWorkspaceOverlayMode::PlanStaging
                          : AiWorkspaceOverlayMode::Autonomous,
                      workspaces);

    AiAgentService service;
    QHash<QString, QSet<QString>> toolSchemaProps;
    auto buildMcpTools = [&]() -> QJsonArray {
        toolSchemaProps.clear();
        QJsonArray mcpTools;
        const QJsonArray defs = service.openAiToolDefinitionsForProfile(
            cfg.compactTools, cfg.standardsProfile, AiToolScope::All);
        for (const QJsonValue &v : defs) {
            const QJsonObject d = v.toObject();
            const QJsonObject fn = d.value(QStringLiteral("function")).isObject()
                ? d.value(QStringLiteral("function")).toObject()
                : d;
            const QString name = fn.value(QStringLiteral("name")).toString();
            if (name.isEmpty()) continue;
            QJsonObject schema = fn.value(QStringLiteral("parameters")).isObject()
                ? fn.value(QStringLiteral("parameters")).toObject()
                : d.value(QStringLiteral("inputSchema")).toObject();
            if (!schema.contains(QStringLiteral("type"))) {
                schema.insert(QStringLiteral("type"), QStringLiteral("object"));
            }
            const QJsonObject props = schema.value(QStringLiteral("properties")).toObject();
            QSet<QString> propKeys;
            for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
                propKeys.insert(it.key());
            }
            toolSchemaProps.insert(name, propKeys);
            mcpTools.append(QJsonObject{
                {QStringLiteral("name"), name},
                {QStringLiteral("description"), fn.value(QStringLiteral("description")).toString()},
                {QStringLiteral("inputSchema"), schema}
            });
        }
        return mcpTools;
    };
    buildMcpTools();

    auto promptDescription = [](const QString &topic) -> QString {
        if (topic == QLatin1String("overview")) return QStringLiteral("Layered engineering overview and safety rules for AiCore.");
        if (topic == QLatin1String("cad_script")) return QStringLiteral("Cookbook for cad.* scripting API and parametric geometry.");
        if (topic == QLatin1String("dwg_edit")) return QStringLiteral("Cookbook for inspecting and modifying existing DWG/DXF drawings.");
        if (topic == QLatin1String("twin_3d")) return QStringLiteral("Cookbook for Building IR / Project Twin and 3D IFC workflows.");
        if (topic == QLatin1String("office_docs")) return QStringLiteral("Cookbook for Word (DOCX), Excel (XLSX), and PDF operations.");
        if (topic == QLatin1String("engineering_calcs")) return QStringLiteral("Cookbook for deterministic engineering calculations and units.");
        if (topic == QLatin1String("mcp_workspace")) return QStringLiteral("Cookbook for MCP workspace boundaries, staging, and previews.");
        return QStringLiteral("Engineering guide topic: %1").arg(topic);
    };

    auto decodeVisionImage = [](const QJsonValue &iv, QString &base64Out, QString &mimeOut) -> bool {
        mimeOut = QStringLiteral("image/png");
        QString raw;
        if (iv.isObject()) {
            const QJsonObject io = iv.toObject();
            const QString explicitMime = io.value(QStringLiteral("mime_type")).toString(
                io.value(QStringLiteral("mimeType")).toString()).trimmed();
            if (!explicitMime.isEmpty()) mimeOut = explicitMime;
            raw = io.value(QStringLiteral("data_url")).toString().trimmed();
            if (raw.isEmpty()) raw = io.value(QStringLiteral("url")).toString().trimmed();
            if (raw.isEmpty()) raw = io.value(QStringLiteral("base64")).toString().trimmed();
            if (raw.isEmpty()) raw = io.value(QStringLiteral("data")).toString().trimmed();
        } else if (iv.isString()) {
            raw = iv.toString().trimmed();
        }
        if (raw.isEmpty()) return false;
        if (raw.startsWith(QLatin1String("data:"), Qt::CaseInsensitive)) {
            const int commaPos = raw.indexOf(QLatin1Char(','));
            if (commaPos < 0) return false;
            const QString meta = raw.mid(5, commaPos - 5);
            const int semiPos = meta.indexOf(QLatin1Char(';'));
            const QString parsedMime = (semiPos >= 0 ? meta.left(semiPos) : meta).trimmed();
            if (!parsedMime.isEmpty()) mimeOut = parsedMime;
            base64Out = raw.mid(commaPos + 1).trimmed();
        } else {
            base64Out = raw;
        }
        return !base64Out.isEmpty();
    };

    bool useContentLengthFraming = false;

    auto writeResponse = [&](const QJsonObject &respObj) {
        const QByteArray payload = QJsonDocument(respObj).toJson(QJsonDocument::Compact);
        if (useContentLengthFraming) {
            const QByteArray hdr = QByteArray("Content-Length: ") + QByteArray::number(payload.size()) + QByteArray("\r\n\r\n");
            std::fwrite(hdr.constData(), 1, static_cast<size_t>(hdr.size()), stdout);
            std::fwrite(payload.constData(), 1, static_cast<size_t>(payload.size()), stdout);
        } else {
            std::fwrite(payload.constData(), 1, static_cast<size_t>(payload.size()), stdout);
            std::fwrite("\n", 1, 1, stdout);
        }
        std::fflush(stdout);
    };

    auto readLineRaw = [](QByteArray &outLine) -> bool {
        outLine.clear();
        int ch = 0;
        while ((ch = std::fgetc(stdin)) != EOF) {
            if (ch == '\n') {
                if (outLine.endsWith('\r')) outLine.chop(1);
                return true;
            }
            outLine.append(static_cast<char>(ch));
        }
        return !outLine.isEmpty();
    };

    auto readExactBytes = [](int n, QByteArray &out) -> bool {
        out.clear();
        out.reserve(n);
        while (out.size() < n) {
            const int ch = std::fgetc(stdin);
            if (ch == EOF) return false;
            out.append(static_cast<char>(ch));
        }
        return true;
    };

    QByteArray line;
    while (!gCancelFlag.load(std::memory_order_acquire) && readLineRaw(line)) {
        const QByteArray trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }

        QByteArray msgBytes;
        if (trimmed.toLower().startsWith("content-length:")) {
            useContentLengthFraming = true;
            bool okLen = false;
            const int contentLen = trimmed.mid(15).trimmed().toInt(&okLen);
            QByteArray hdrLine;
            while (readLineRaw(hdrLine)) {
                if (hdrLine.trimmed().isEmpty()) break;
            }
            if (!okLen || contentLen <= 0 || contentLen > 32 * 1024 * 1024) {
                continue;
            }
            if (!readExactBytes(contentLen, msgBytes)) {
                break;
            }
        } else {
            msgBytes = trimmed;
        }

        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(msgBytes, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QJsonValue::Null},
                {QStringLiteral("error"), QJsonObject{
                    {QStringLiteral("code"), -32700},
                    {QStringLiteral("message"), QStringLiteral("Parse error")}
                }}
            });
            continue;
        }

        const QJsonObject req = doc.object();
        const QJsonValue idVal = req.value(QStringLiteral("id"));
        const bool isNotification = !req.contains(QStringLiteral("id")) || idVal.isNull();
        const QString method = req.value(QStringLiteral("method")).toString();
        const QJsonObject params = req.value(QStringLiteral("params")).toObject();

        if (method == QLatin1String("notifications/initialized") || method.startsWith(QLatin1String("notifications/"))) {
            continue;
        }
        if (isNotification && method.isEmpty()) {
            continue;
        }

        if (method == QLatin1String("initialize")) {
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), idVal},
                {QStringLiteral("result"), QJsonObject{
                    {QStringLiteral("protocolVersion"), QStringLiteral("2024-11-05")},
                    {QStringLiteral("capabilities"), QJsonObject{
                        {QStringLiteral("tools"), QJsonObject{}},
                        {QStringLiteral("prompts"), QJsonObject{{QStringLiteral("listChanged"), false}}}
                    }},
                    {QStringLiteral("serverInfo"), QJsonObject{
                        {QStringLiteral("name"), QStringLiteral("aicore")},
                        {QStringLiteral("version"), QCoreApplication::applicationVersion()}
                    }}
                }}
            });
            continue;
        }

        if (method == QLatin1String("ping")) {
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), idVal},
                {QStringLiteral("result"), QJsonObject{}}
            });
            continue;
        }

        if (method == QLatin1String("tools/list")) {
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), idVal},
                {QStringLiteral("result"), QJsonObject{
                    {QStringLiteral("tools"), buildMcpTools()}
                }}
            });
            continue;
        }

        if (method == QLatin1String("tools/call")) {
            const QString toolName = params.value(QStringLiteral("name")).toString().trimmed();
            const QJsonObject rawArgs = params.value(QStringLiteral("arguments")).toObject();
            QJsonObject callArgs = AiChannelAuthzGuard::stripUntrustedClientEscalationFields(rawArgs);
            if (!cfg.standardsProfile.isEmpty()
                && !callArgs.contains(QStringLiteral("standards_profile"))
                && !callArgs.contains(QStringLiteral("standard_profile"))) {
                const QSet<QString> props = toolSchemaProps.value(toolName);
                if (props.contains(QStringLiteral("standards_profile"))) {
                    callArgs.insert(QStringLiteral("standards_profile"), cfg.standardsProfile);
                } else if (props.contains(QStringLiteral("standard_profile"))) {
                    callArgs.insert(QStringLiteral("standard_profile"), cfg.standardsProfile);
                }
            }

            QJsonObject resObj = (cfg.mode == QLatin1String("readonly"))
                ? service.executeTool(toolName, callArgs, ctx)
                : overlay.executeTool(service, toolName, callArgs, ctx);
            const bool ok = resObj.value(QStringLiteral("ok")).toBool(false);

            QJsonArray imageBlocks;
            if (resObj.value(QStringLiteral("result")).isObject()) {
                QJsonObject inner = resObj.value(QStringLiteral("result")).toObject();
                if (inner.contains(QStringLiteral("_vision_images"))) {
                    const QJsonArray vis = inner.take(QStringLiteral("_vision_images")).toArray();
                    for (const QJsonValue &iv : vis) {
                        QString b64, mime;
                        if (decodeVisionImage(iv, b64, mime)) {
                            imageBlocks.append(QJsonObject{
                                {QStringLiteral("type"), QStringLiteral("image")},
                                {QStringLiteral("data"), b64},
                                {QStringLiteral("mimeType"), mime}
                            });
                        }
                    }
                    inner.insert(QStringLiteral("vision_images_attached"), imageBlocks.size());
                    resObj.insert(QStringLiteral("result"), inner);
                }
            }

            const QString txt = QString::fromUtf8(QJsonDocument(resObj).toJson(QJsonDocument::Compact));
            QJsonArray contentBlocks;
            contentBlocks.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("text")},
                {QStringLiteral("text"), txt}
            });
            for (const QJsonValue &ib : imageBlocks) {
                contentBlocks.append(ib);
            }
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), idVal},
                {QStringLiteral("result"), QJsonObject{
                    {QStringLiteral("content"), contentBlocks},
                    {QStringLiteral("isError"), !ok}
                }}
            });
            continue;
        }

        if (method == QLatin1String("prompts/list")) {
            QJsonArray promptsArr;
            QStringList topics;
            topics << QStringLiteral("overview") << AiDomainGuide::availableCookbookTopics();
            for (const QString &t : topics) {
                promptsArr.append(QJsonObject{
                    {QStringLiteral("name"), t},
                    {QStringLiteral("description"), promptDescription(t)},
                    {QStringLiteral("arguments"), QJsonArray{
                        QJsonObject{
                            {QStringLiteral("name"), QStringLiteral("standards_profile")},
                            {QStringLiteral("description"), QStringLiteral("Optional standards profile ID (RU_GOST, ISO_5457, ASME_Y14, UNIVERSAL).")},
                            {QStringLiteral("required"), false}
                        }
                    }}
                });
            }
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), idVal},
                {QStringLiteral("result"), QJsonObject{
                    {QStringLiteral("prompts"), promptsArr}
                }}
            });
            continue;
        }

        if (method == QLatin1String("prompts/get")) {
            const QString pName = params.value(QStringLiteral("name")).toString().trimmed().toLower();
            QString effProfile = params.value(QStringLiteral("arguments")).toObject()
                .value(QStringLiteral("standards_profile")).toString().trimmed();
            if (effProfile.isEmpty()) effProfile = cfg.standardsProfile;
            QString promptText;
            if (pName == QLatin1String("overview")) {
                promptText = AiDomainGuide::assembleLayeredSystemPrompt(cfg.compactTools, effProfile);
            } else {
                promptText = AiDomainGuide::cookbookByTopic(pName);
            }
            if (promptText.isEmpty()) {
                writeResponse(QJsonObject{
                    {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                    {QStringLiteral("id"), idVal},
                    {QStringLiteral("error"), QJsonObject{
                        {QStringLiteral("code"), -32602},
                        {QStringLiteral("message"), QStringLiteral("Unknown prompt: %1").arg(pName)}
                    }}
                });
                continue;
            }
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), idVal},
                {QStringLiteral("result"), QJsonObject{
                    {QStringLiteral("description"), promptDescription(pName)},
                    {QStringLiteral("messages"), QJsonArray{
                        QJsonObject{
                            {QStringLiteral("role"), QStringLiteral("user")},
                            {QStringLiteral("content"), QJsonObject{
                                {QStringLiteral("type"), QStringLiteral("text")},
                                {QStringLiteral("text"), promptText}
                            }}
                        }
                    }}
                }}
            });
            continue;
        }

        if (!isNotification) {
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), idVal},
                {QStringLiteral("error"), QJsonObject{
                    {QStringLiteral("code"), -32601},
                    {QStringLiteral("message"), QStringLiteral("Method not found: %1").arg(method)}
                }}
            });
        }
    }
    return 0;
}

} // namespace

int main(int argc, char *argv[])
{
    const std::unique_ptr<QCoreApplication> appOwner = createApplication(argc, argv);
    QCoreApplication &app = *appOwner;
    QCoreApplication::setApplicationName(QStringLiteral("AiCoreCheck"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0"));

#ifdef Q_OS_WIN
    SetConsoleCtrlHandler(consoleCtrlHandler, TRUE);
#endif

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Headless two-revision engineering verification CLI (AiCoreCheck B06)"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption inputOpt({QStringLiteral("i"), QStringLiteral("input")},
                                      QStringLiteral("Path to manifest JSON file."), QStringLiteral("manifest"));
    const QCommandLineOption outOpt({QStringLiteral("o"), QStringLiteral("out")},
                                    QStringLiteral("Output directory for register JSON and XLSX."), QStringLiteral("dir"));
    const QCommandLineOption jsonNameOpt(QStringLiteral("json-name"),
                                         QStringLiteral("Output JSON filename (default register.json)."),
                                         QStringLiteral("name"), QStringLiteral("register.json"));
    const QCommandLineOption xlsxNameOpt(QStringLiteral("xlsx-name"),
                                         QStringLiteral("Output XLSX filename (default register.xlsx)."),
                                         QStringLiteral("name"), QStringLiteral("register.xlsx"));
    const QCommandLineOption noXlsxOpt(QStringLiteral("no-xlsx"),
                                       QStringLiteral("Skip writing Excel XLSX report."));
    const QCommandLineOption cancelFileOpt(QStringLiteral("cancel-file"),
                                           QStringLiteral("Cancellation trigger file path."), QStringLiteral("path"));

    // Model Diagnostics / Eval CLI bridge (EVAL01) — completely offline / zero network calls
    const QCommandLineOption evalListOpt(QStringLiteral("eval-list"),
                                         QStringLiteral("List built-in and custom eval cases and presets as JSON."));
    const QCommandLineOption evalPrepareOpt(QStringLiteral("eval-prepare"),
                                            QStringLiteral("Prepare sandbox fixtures & prompts for <case_id> into --out <work_dir>."),
                                            QStringLiteral("case_id"));
    const QCommandLineOption evalGradeOpt(QStringLiteral("eval-grade"),
                                          QStringLiteral("Grade a completed case run (<case_id>) using --work-dir and --trace <trace.json>."),
                                          QStringLiteral("case_id"));
    const QCommandLineOption evalCompareOpt(QStringLiteral("eval-compare"),
                                            QStringLiteral("Compare --candidate <report.json> against --baseline <report.json>."));
    const QCommandLineOption evalImportBaselineOpt(QStringLiteral("eval-import-baseline"),
                                                   QStringLiteral("Import --input <report.json> as a marked golden baseline into --out <reports_dir>."));
    const QCommandLineOption evalRunOpt(QStringLiteral("eval-run"),
                                        QStringLiteral("Run headless eval suite via AiAgentRunner (--preset/--cases, --profile-json, --repeats, --out)."));
    const QCommandLineOption evalAnalyzeTracesOpt(QStringLiteral("eval-analyze-traces"),
                                                  QStringLiteral("Analyze an eval report.json and classify ACI bottlenecks."),
                                                  QStringLiteral("report_json"));
    const QCommandLineOption presetOpt(QStringLiteral("preset"),
                                       QStringLiteral("Eval preset ID for --eval-run (e.g. universal_engineering_hard)."), QStringLiteral("id"));
    const QCommandLineOption casesOpt(QStringLiteral("cases"),
                                      QStringLiteral("Comma-separated eval case IDs for --eval-run."), QStringLiteral("ids"));
    const QCommandLineOption profileJsonOpt(QStringLiteral("profile-json"),
                                            QStringLiteral("Path to provider profile JSON (supports 'mock_responses' for offline replay)."), QStringLiteral("file"));
    const QCommandLineOption repeatsOpt(QStringLiteral("repeats"),
                                        QStringLiteral("Repeat count per case for --eval-run (default 1)."), QStringLiteral("n"), QStringLiteral("1"));
    const QCommandLineOption evalLegacyAutoOutputOpt(QStringLiteral("eval-legacy-auto-output"),
                                                     QStringLiteral("Enable legacy eval_out_%1 auto-output substitution (disabled by default)."));
    const QCommandLineOption workDirOpt(QStringLiteral("work-dir"),
                                        QStringLiteral("Case sandbox working directory containing fixture_meta.json."), QStringLiteral("dir"));
    const QCommandLineOption traceOpt(QStringLiteral("trace"),
                                      QStringLiteral("Trace JSON file for --eval-grade."), QStringLiteral("file"));
    const QCommandLineOption baselineLabelOpt(QStringLiteral("baseline-label"),
                                              QStringLiteral("Label when marking a run as golden baseline."), QStringLiteral("label"));
    const QCommandLineOption labelOpt(QStringLiteral("label"),
                                      QStringLiteral("Label for --eval-import-baseline."), QStringLiteral("label"));
    const QCommandLineOption modelOpt(QStringLiteral("model"),
                                      QStringLiteral("Model identifier for graded run metadata."), QStringLiteral("name"));
    const QCommandLineOption providerOpt(QStringLiteral("provider"),
                                         QStringLiteral("Provider display name for graded run metadata."), QStringLiteral("name"));
    const QCommandLineOption runIdOpt(QStringLiteral("run-id"),
                                      QStringLiteral("Run ID to create or append to inside --out <reports_dir>."), QStringLiteral("id"));
    const QCommandLineOption customCasesDirOpt(QStringLiteral("custom-cases-dir"),
                                               QStringLiteral("Optional directory with custom JSON eval cases."), QStringLiteral("dir"));
    const QCommandLineOption candidateOpt(QStringLiteral("candidate"),
                                          QStringLiteral("Candidate report.json for --eval-compare."), QStringLiteral("file"));
    const QCommandLineOption baselineOpt(QStringLiteral("baseline"),
                                         QStringLiteral("Baseline report.json for --eval-compare."), QStringLiteral("file"));
    const QCommandLineOption outMdOpt(QStringLiteral("out-md"),
                                      QStringLiteral("Optional Markdown output file for --eval-compare / --eval-analyze-traces."), QStringLiteral("file"));
    const QCommandLineOption mcpOpt(QStringLiteral("mcp"),
                                    QStringLiteral("Run stdio Model Context Protocol (MCP) server exposing AiCore tools."));
    const QCommandLineOption workspaceOpt(QStringLiteral("workspace"),
                                          QStringLiteral("Allowed workspace root directory for --mcp (repeatable)."), QStringLiteral("dir"));
    const QCommandLineOption modeOpt(QStringLiteral("mode"),
                                     QStringLiteral("Execution mode for --mcp: readonly | plan | autonomous (default readonly)."),
                                     QStringLiteral("mode"), QStringLiteral("readonly"));
    const QCommandLineOption standardsProfileOpt(QStringLiteral("standards-profile"),
                                                 QStringLiteral("Standards profile ID for --mcp (RU_GOST, ISO_5457, ASME_Y14, UNIVERSAL)."),
                                                 QStringLiteral("id"));
    const QCommandLineOption compactToolsOpt(QStringLiteral("compact-tools"),
                                             QStringLiteral("Expose compact tool schemas in --mcp tools/list or --eval-run."));
    const QCommandLineOption localPilotOpt(QStringLiteral("local-pilot"),
                                           QStringLiteral("Enforce AiRuntimeProfile::LocalPilot inside --mcp or --eval-run."));
    const QCommandLineOption incrementalOpt(QStringLiteral("incremental"),
                                            QStringLiteral("Run fast incremental subgraph CI check over changed files using AiProjectSemanticGraph."));
    const QCommandLineOption changedFileOpt(QStringLiteral("changed-file"),
                                            QStringLiteral("Changed file path for --incremental (repeatable; omit for auto-delta)."),
                                            QStringLiteral("file"));
    const QCommandLineOption graphDbOpt(QStringLiteral("graph-db"),
                                        QStringLiteral("SQLite project semantic graph cache path for --incremental / --impact."),
                                        QStringLiteral("file"));
    const QCommandLineOption junitXmlOpt(QStringLiteral("junit-xml"),
                                         QStringLiteral("Output JUnit XML report path for --incremental (GitLab CI / GitHub Actions)."),
                                         QStringLiteral("file"));
    const QCommandLineOption impactOpt(QStringLiteral("impact"),
                                       QStringLiteral("Run 1..N-hop impact analysis for an entity mark, code, axis, or file path."),
                                       QStringLiteral("entity_or_file"));

    parser.addOption(inputOpt);
    parser.addOption(outOpt);
    parser.addOption(jsonNameOpt);
    parser.addOption(xlsxNameOpt);
    parser.addOption(noXlsxOpt);
    parser.addOption(cancelFileOpt);
    parser.addOption(evalListOpt);
    parser.addOption(evalPrepareOpt);
    parser.addOption(evalGradeOpt);
    parser.addOption(evalCompareOpt);
    parser.addOption(evalImportBaselineOpt);
    parser.addOption(evalRunOpt);
    parser.addOption(evalAnalyzeTracesOpt);
    parser.addOption(presetOpt);
    parser.addOption(casesOpt);
    parser.addOption(profileJsonOpt);
    parser.addOption(repeatsOpt);
    parser.addOption(evalLegacyAutoOutputOpt);
    parser.addOption(workDirOpt);
    parser.addOption(traceOpt);
    parser.addOption(baselineLabelOpt);
    parser.addOption(labelOpt);
    parser.addOption(modelOpt);
    parser.addOption(providerOpt);
    parser.addOption(runIdOpt);
    parser.addOption(customCasesDirOpt);
    parser.addOption(candidateOpt);
    parser.addOption(baselineOpt);
    parser.addOption(outMdOpt);
    parser.addOption(mcpOpt);
    parser.addOption(workspaceOpt);
    parser.addOption(modeOpt);
    parser.addOption(standardsProfileOpt);
    parser.addOption(compactToolsOpt);
    parser.addOption(localPilotOpt);
    parser.addOption(incrementalOpt);
    parser.addOption(changedFileOpt);
    parser.addOption(graphDbOpt);
    parser.addOption(junitXmlOpt);
    parser.addOption(impactOpt);

    if (!parser.parse(app.arguments())) {
        return failWithError(parser.errorText(), 2);
    }
    if (parser.isSet(QStringLiteral("help"))) {
        parser.showHelp(0);
    }
    if (parser.isSet(QStringLiteral("version"))) {
        parser.showVersion();
    }
    if (parser.isSet(incrementalOpt)) {
        const QString cancelFilePath = parser.value(cancelFileOpt).trimmed();
        if (!cancelFilePath.isEmpty() && QFileInfo::exists(cancelFilePath)) {
            gCancelFlag.store(true, std::memory_order_release);
            return failWithError(QStringLiteral("Операция отменена по сигнальному файлу: %1").arg(cancelFilePath), 30);
        }
        QString projRoot = parser.value(inputOpt).trimmed();
        if (projRoot.isEmpty()) projRoot = parser.value(workDirOpt).trimmed();
        if (projRoot.isEmpty()) {
            return failWithError(QStringLiteral("Для --incremental укажите --input <project_dir> (или --work-dir <project_dir>)."), 2);
        }

        AiIncrementalCheckRequest incReq;
        incReq.projectRoot = projRoot;
        incReq.graphDbPath = parser.value(graphDbOpt).trimmed();
        incReq.changedFiles = parser.values(changedFileOpt);
        incReq.junitXmlPath = parser.value(junitXmlOpt).trimmed();
        const QString mdPath = parser.value(outMdOpt).trimmed();
        if (!mdPath.isEmpty()) incReq.markdownReportPath = mdPath;

        AiToolCancelScope cancelScope(&gCancelFlag);
        const AiIncrementalCheckResult incRes = AiIncrementalCheckRunner::run(incReq);
        if (incRes.cancelled || gCancelFlag.load(std::memory_order_acquire)) {
            return failWithError(incRes.error.isEmpty() ? QStringLiteral("Инкрементальная проверка отменена.") : incRes.error, 30);
        }
        if (!incRes.ok) {
            return failWithError(incRes.error.isEmpty() ? QStringLiteral("Ошибка инкрементальной проверки.") : incRes.error, 2);
        }

        const QString outDir = parser.value(outOpt).trimmed();
        QString reportJsonPath;
        if (!outDir.isEmpty()) {
            QDir().mkpath(outDir);
            const QString fname = parser.value(jsonNameOpt).trimmed().isEmpty()
                ? QStringLiteral("incremental_report.json")
                : QFileInfo(parser.value(jsonNameOpt).trimmed()).fileName();
            reportJsonPath = QDir(outDir).filePath(fname);
            QFile rf(reportJsonPath);
            if (!rf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return failWithError(QStringLiteral("Не удалось записать отчёт: %1").arg(reportJsonPath), 2);
            }
            rf.write(QJsonDocument(incRes.toJson()).toJson(QJsonDocument::Indented));
        }

        int exitCode = 0;
        QString statusStr = QStringLiteral("passed");
        if (!incRes.complete) {
            exitCode = 20;
            statusStr = QStringLiteral("incomplete");
        } else if (incRes.blockingCount > 0) {
            exitCode = 10;
            statusStr = QStringLiteral("remarks_open");
        }
        QJsonObject outObj = incRes.toJson();
        outObj.insert(QStringLiteral("exit_code"), exitCode);
        outObj.insert(QStringLiteral("status"), statusStr);
        if (!reportJsonPath.isEmpty()) outObj.insert(QStringLiteral("json_path"), reportJsonPath);
        if (!incReq.junitXmlPath.isEmpty()) outObj.insert(QStringLiteral("junit_xml_path"), incReq.junitXmlPath);
        printJsonStdout(outObj);
        return exitCode;
    }

    if (parser.isSet(impactOpt)) {
        const QString target = parser.value(impactOpt).trimmed();
        QString projRoot = parser.value(inputOpt).trimmed();
        if (projRoot.isEmpty()) projRoot = parser.value(workDirOpt).trimmed();
        if (target.isEmpty() || projRoot.isEmpty()) {
            return failWithError(QStringLiteral("Для --impact укажите --impact <entity_or_file> --input <project_dir>."), 2);
        }
        const QString dbPath = parser.value(graphDbOpt).trimmed().isEmpty()
            ? AiProjectSemanticGraph::defaultDbPathForProjectRoot(projRoot)
            : parser.value(graphDbOpt).trimmed();
        AiProjectSemanticGraph graph(dbPath);
        const auto idxStats = graph.indexDirectory(projRoot);
        if (!idxStats.ok) {
            return failWithError(idxStats.error, idxStats.cancelled ? 30 : 2);
        }
        AiGraphImpactRequest iReq;
        iReq.target = target;
        const AiGraphImpactResult iRes = graph.analyzeImpact(iReq);
        if (!iRes.ok) {
            return failWithError(iRes.error, 2);
        }
        QJsonObject outObj = iRes.toJson();
        outObj.insert(QStringLiteral("exit_code"), 0);
        outObj.insert(QStringLiteral("index_stats"), idxStats.toJson());
        printJsonStdout(outObj);
        return 0;
    }
    if (parser.isSet(mcpOpt)) {
        McpServerConfig mcpCfg;
        mcpCfg.workspaces = parser.values(workspaceOpt);
        mcpCfg.mode = parser.value(modeOpt).trimmed().toLower();
        if (mcpCfg.mode.isEmpty()) mcpCfg.mode = QStringLiteral("readonly");
        if (mcpCfg.mode != QLatin1String("readonly")
            && mcpCfg.mode != QLatin1String("plan")
            && mcpCfg.mode != QLatin1String("autonomous")) {
            return failWithError(
                QStringLiteral("Invalid --mode '%1'. Expected: readonly, plan, or autonomous.").arg(mcpCfg.mode), 2);
        }
        mcpCfg.standardsProfile = parser.value(standardsProfileOpt).trimmed();
        mcpCfg.compactTools = parser.isSet(compactToolsOpt);
        mcpCfg.localPilot = parser.isSet(localPilotOpt);
        return runMcpStdioServer(mcpCfg);
    }

    if (parser.isSet(evalAnalyzeTracesOpt)) {
        const QString reportPath = parser.value(evalAnalyzeTracesOpt).trimmed();
        QFile rf(reportPath);
        if (reportPath.isEmpty() || !rf.exists() || !rf.open(QIODevice::ReadOnly)) {
            return failWithError(QStringLiteral("Cannot open eval report JSON: %1").arg(reportPath), 2);
        }
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(rf.readAll(), &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            return failWithError(QStringLiteral("Invalid eval report JSON: %1").arg(pe.errorString()), 2);
        }
        QString mdSummary;
        const QJsonObject analysis = AiEvalEngine::classifyAciBottlenecksFromJson(doc.object(), &mdSummary);
        const QString outJsonPath = parser.value(outOpt).trimmed();
        if (!outJsonPath.isEmpty()) {
            QDir().mkpath(QFileInfo(outJsonPath).absolutePath());
            QFile outF(outJsonPath);
            if (!outF.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return failWithError(QStringLiteral("Cannot write bottleneck JSON: %1").arg(outJsonPath), 2);
            }
            outF.write(QJsonDocument(analysis).toJson(QJsonDocument::Indented));
        }
        const QString outMdPath = parser.value(outMdOpt).trimmed();
        if (!outMdPath.isEmpty()) {
            QDir().mkpath(QFileInfo(outMdPath).absolutePath());
            QFile mdF(outMdPath);
            if (!mdF.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return failWithError(QStringLiteral("Cannot write bottleneck Markdown: %1").arg(outMdPath), 2);
            }
            mdF.write(mdSummary.toUtf8());
        }
        printJsonStdout(QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("report_path"), QDir::toNativeSeparators(QFileInfo(reportPath).absoluteFilePath())},
            {QStringLiteral("analysis"), analysis}
        });
        return 0;
    }

    if (parser.isSet(evalRunOpt)) {
        std::unique_ptr<AiScopedRuntimeProfile> optLocalGuard;
        if (parser.isSet(localPilotOpt)) {
            optLocalGuard = std::make_unique<AiScopedRuntimeProfile>(AiRuntimeProfile::LocalPilot);
        }
        const QString profPath = parser.value(profileJsonOpt).trimmed();
        if (profPath.isEmpty()) {
            return failWithError(QStringLiteral("Required option: --profile-json <file>."), 2);
        }
        QFile pf(profPath);
        if (!pf.exists() || !pf.open(QIODevice::ReadOnly)) {
            return failWithError(QStringLiteral("Cannot open profile JSON: %1").arg(profPath), 2);
        }
        QJsonParseError pe;
        const QJsonDocument pDoc = QJsonDocument::fromJson(pf.readAll(), &pe);
        if (pe.error != QJsonParseError::NoError || !pDoc.isObject()) {
            return failWithError(QStringLiteral("Invalid profile JSON: %1").arg(pe.errorString()), 2);
        }
        const QJsonObject pObj = pDoc.object();

        AiEvalRunConfig cfg;
        cfg.profile.id = pObj.value(QStringLiteral("id")).toString(QStringLiteral("cli_eval"));
        cfg.profile.displayName = pObj.value(QStringLiteral("name")).toString(pObj.value(QStringLiteral("provider")).toString(QStringLiteral("CLI")));
        cfg.profile.baseUrl = pObj.value(QStringLiteral("base_url")).toString();
        cfg.profile.apiKey = pObj.value(QStringLiteral("api_key")).toString();
        cfg.profile.extraParam = pObj.value(QStringLiteral("extra_param")).toString();
        cfg.profile.ignoreSslErrors = pObj.value(QStringLiteral("ignore_ssl_errors")).toBool(false);
        const QString provStr = pObj.value(QStringLiteral("provider")).toString().trimmed().toLower();
        if (provStr == QLatin1String("codex_cli") || provStr == QLatin1String("codex")) {
            cfg.profile.provider = AiProviderType::CodexCli;
        } else if (provStr == QLatin1String("claude_cli") || provStr == QLatin1String("claude")) {
            cfg.profile.provider = AiProviderType::ClaudeCli;
        } else if (provStr == QLatin1String("gemini_cli") || provStr == QLatin1String("gemini") ||
                   provStr == QLatin1String("antigravity_cli") || provStr == QLatin1String("antigravity") ||
                   provStr == QLatin1String("agy")) {
            cfg.profile.provider = AiProviderType::GeminiCli;
        } else if (provStr == QLatin1String("openai")) {
            cfg.profile.provider = AiProviderType::OpenAI;
        } else if (provStr == QLatin1String("openrouter")) {
            cfg.profile.provider = AiProviderType::OpenRouter;
        } else if (provStr == QLatin1String("deepseek")) {
            cfg.profile.provider = AiProviderType::DeepSeek;
        } else if (provStr == QLatin1String("gigachat")) {
            cfg.profile.provider = AiProviderType::GigaChat;
        } else if (provStr == QLatin1String("yandexgpt") || provStr == QLatin1String("yandex")) {
            cfg.profile.provider = AiProviderType::YandexGpt;
        } else if (provStr == QLatin1String("anthropic") || provStr == QLatin1String("anthropic_claude")) {
            cfg.profile.provider = AiProviderType::AnthropicClaude;
        } else if (provStr == QLatin1String("google_gemini")) {
            cfg.profile.provider = AiProviderType::GoogleGemini;
        } else if (provStr == QLatin1String("custom_openai") || provStr == QLatin1String("custom")) {
            cfg.profile.provider = AiProviderType::CustomOpenAi;
        } else if (provStr == QLatin1String("lmstudio") || provStr == QLatin1String("vllm")) {
            cfg.profile.provider = AiProviderType::LmStudioOrVllm;
        } else if (provStr == QLatin1String("ollama")) {
            cfg.profile.provider = AiProviderType::Ollama;
        } else if (!cfg.profile.baseUrl.trimmed().isEmpty()) {
            cfg.profile.provider = AiProviderType::OpenAI;
        } else {
            cfg.profile.provider = AiProviderType::Ollama;
        }
        const bool isCliProvider =
            (cfg.profile.provider == AiProviderType::CodexCli ||
             cfg.profile.provider == AiProviderType::ClaudeCli ||
             cfg.profile.provider == AiProviderType::GeminiCli);
        cfg.profile.model = pObj.contains(QStringLiteral("model"))
            ? pObj.value(QStringLiteral("model")).toString().trimmed()
            : (isCliProvider ? QString() : QStringLiteral("cli-model"));
        cfg.profile.supportsVision = pObj.value(QStringLiteral("supports_vision")).toBool(false);
        cfg.profile.maxOutputTokens = pObj.value(QStringLiteral("max_output_tokens")).toInt(0);
        cfg.compactTools = parser.isSet(compactToolsOpt);
        cfg.enableStreaming = pObj.value(QStringLiteral("enable_streaming")).toBool(false);
        cfg.repeatCount = qMax(1, parser.value(repeatsOpt).toInt());
        cfg.presetId = parser.value(presetOpt).trimmed();
        cfg.customCasesDir = parser.value(customCasesDirOpt).trimmed();
        cfg.legacyAutoOutputPathFallback = parser.isSet(evalLegacyAutoOutputOpt);
        cfg.outputDir = parser.value(outOpt).trimmed();
        if (cfg.outputDir.isEmpty()) {
            cfg.outputDir = AiEvalEngine::defaultReportsDir();
        }
        QDir().mkpath(cfg.outputDir);

        const QString casesCsv = parser.value(casesOpt).trimmed();
        if (!casesCsv.isEmpty()) {
            for (const QString &cid : casesCsv.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                const QString t = cid.trimmed();
                if (!t.isEmpty()) cfg.selectedCaseIds.append(t);
            }
        } else if (!cfg.presetId.isEmpty()) {
            bool foundPreset = false;
            for (const auto &pr : AiEvalEngine::builtInPresets()) {
                if (pr.id == cfg.presetId) {
                    cfg.selectedCaseIds = pr.caseIds;
                    foundPreset = true;
                    break;
                }
            }
            if (!foundPreset) {
                return failWithError(QStringLiteral("Unknown --preset '%1'.").arg(cfg.presetId), 2);
            }
        }

        // Scripted offline mock transport support for deterministic CLI & CI testing
        class ScriptedEvalTransport final : public IAiModelTransport {
        public:
            explicit ScriptedEvalTransport(QJsonArray script) : mScript(std::move(script)) {}
            bool isOffline() const override { return true; }
            void sendRequest(const AiModelRequest &,
                             StreamTextFn onStreamDelta,
                             FinishedFn onFinished) override {
                Q_UNUSED(onStreamDelta);
                AiLlmResponse resp;
                resp.ok = true;
                if (mIdx < mScript.size()) {
                    const QJsonObject step = mScript.at(mIdx++).toObject();
                    resp.ok = step.value(QStringLiteral("ok")).toBool(true);
                    resp.error = step.value(QStringLiteral("error")).toString();
                    resp.content = step.value(QStringLiteral("content")).toString();
                    resp.reasoning = step.value(QStringLiteral("reasoning")).toString();
                    resp.usage.promptTokens = step.value(QStringLiteral("prompt_tokens")).toInt(100);
                    resp.usage.completionTokens = step.value(QStringLiteral("completion_tokens")).toInt(50);
                    resp.usage.totalTokens = resp.usage.promptTokens + resp.usage.completionTokens;
                    for (const QJsonValue &tv : step.value(QStringLiteral("tool_calls")).toArray()) {
                        const QJsonObject to = tv.toObject();
                        AiToolCall tc;
                        tc.id = to.value(QStringLiteral("id")).toString(QStringLiteral("mock_tc_%1").arg(mIdx));
                        tc.name = to.value(QStringLiteral("name")).toString();
                        const QJsonValue argsVal = to.value(QStringLiteral("arguments"));
                        if (argsVal.isString()) {
                            const QString raw = argsVal.toString();
                            QJsonParseError ape;
                            const QJsonDocument adoc = QJsonDocument::fromJson(raw.toUtf8(), &ape);
                            if (ape.error == QJsonParseError::NoError && adoc.isObject()) {
                                tc.arguments = adoc.object();
                            } else {
                                tc.argumentsParseFailed = true;
                                tc.rawArgumentsSnippet = raw.left(500);
                            }
                        } else if (argsVal.isObject()) {
                            tc.arguments = argsVal.toObject();
                        }
                        resp.toolCalls.append(tc);
                    }
                } else {
                    resp.content = QStringLiteral("Done.");
                }
                if (onFinished) onFinished(QStringLiteral("mock_%1").arg(mIdx), resp);
            }
            void cancel() override {}
        private:
            QJsonArray mScript;
            int mIdx = 0;
        };

        AiAgentService service;
        AiEvalEngine engine(&service);
        if (pObj.contains(QStringLiteral("mock_responses")) && pObj.value(QStringLiteral("mock_responses")).isArray()) {
            cfg.executionMode = QStringLiteral("recorded_replay");
            engine.setCustomModelTransport(std::make_shared<ScriptedEvalTransport>(
                pObj.value(QStringLiteral("mock_responses")).toArray()));
        }

        AiEvalSuiteReport finishedSuite;
        bool suiteDone = false;
        QEventLoop loop;
        QObject::connect(&engine, &AiEvalEngine::caseStarted, &loop,
                         [](int idx, int total, const QString &caseId, const QString &) {
                             fprintf(stderr, "[%d/%d] START %s\n", idx + 1, total, caseId.toUtf8().constData());
                             fflush(stderr);
                         });
        QObject::connect(&engine, &AiEvalEngine::caseFinished, &loop,
                         [](int idx, const AiEvalCaseReport &rep) {
                             const char *status = rep.skipped ? "SKIP" : (rep.passed ? "PASS" : "FAIL");
                             fprintf(stderr, "[%d] %s %s (%d/%d checks, %lld ms)\n",
                                     idx + 1, status, rep.caseId.toUtf8().constData(),
                                     rep.checksPassed, rep.checksTotal,
                                     static_cast<long long>(rep.elapsedMs));
                             fflush(stderr);
                         });
        QObject::connect(&engine, &AiEvalEngine::suiteFinished, &loop,
                         [&](const AiEvalSuiteReport &rep) {
                             finishedSuite = rep;
                             suiteDone = true;
                             loop.quit();
                         });
        engine.startSuite(cfg);
        if (!suiteDone) {
            loop.exec();
        }

        QString mdBottlenecks;
        const QJsonObject bottlenecks = AiEvalEngine::classifyAciBottlenecks(finishedSuite, &mdBottlenecks);
        const QString runDir = finishedSuite.runDir.isEmpty() ? cfg.outputDir : finishedSuite.runDir;
        QDir().mkpath(runDir);
        const QString bnPath = QDir(runDir).filePath(QStringLiteral("bottlenecks.json"));
        {
            QFile bf(bnPath);
            if (bf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                bf.write(QJsonDocument(bottlenecks).toJson(QJsonDocument::Indented));
            }
        }
        const QString outReportPath = QDir(runDir).filePath(QStringLiteral("report.json"));
        if (!QFileInfo::exists(outReportPath)) {
            QFile rf(outReportPath);
            if (rf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                rf.write(QJsonDocument(AiEvalEngine::suiteReportToJson(finishedSuite)).toJson(QJsonDocument::Indented));
            }
        }

        const int evaluated = qMax(0, finishedSuite.totalCases - finishedSuite.skippedCases);
        const bool allPass = (evaluated > 0) && (finishedSuite.passedCases == evaluated);
        printJsonStdout(QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("all_passed"), allPass},
            {QStringLiteral("run_id"), finishedSuite.runId},
            {QStringLiteral("preset_id"), finishedSuite.presetId},
            {QStringLiteral("total_cases"), finishedSuite.totalCases},
            {QStringLiteral("passed_cases"), finishedSuite.passedCases},
            {QStringLiteral("skipped_cases"), finishedSuite.skippedCases},
            {QStringLiteral("quality_score_pct"), finishedSuite.qualityScorePct},
            {QStringLiteral("efficiency_index"), finishedSuite.efficiencyIndex},
            {QStringLiteral("report_path"), QDir::toNativeSeparators(finishedSuite.jsonReportPath.isEmpty() ? outReportPath : finishedSuite.jsonReportPath)},
            {QStringLiteral("bottlenecks_path"), QDir::toNativeSeparators(bnPath)},
            {QStringLiteral("total_incidents"), bottlenecks.value(QStringLiteral("total_incidents")).toInt(0)}
        });
        return allPass ? 0 : 10;
    }

    // Enforce zero external cloud/LLM/bridge/scheduler calls for non-MCP headless verification
    const AiScopedRuntimeProfile localPilotGuard(AiRuntimeProfile::LocalPilot);

    // -------------------------------------------------------------------------
    // Eval CLI bridge subcommands (EVAL01)
    // -------------------------------------------------------------------------
    const QString customCasesDir = parser.value(customCasesDirOpt).trimmed();

    if (parser.isSet(evalListOpt)) {
        const QList<AiEvalBenchmarkPreset> presets = AiEvalEngine::builtInPresets();
        const QList<AiEvalCaseSpec> cases = AiEvalEngine::allAvailableCases(customCasesDir);
        QJsonArray presetsArr;
        for (const auto &p : presets) {
            presetsArr.append(QJsonObject{
                {QStringLiteral("id"), p.id},
                {QStringLiteral("title"), p.title},
                {QStringLiteral("description"), p.description},
                {QStringLiteral("case_ids"), QJsonArray::fromStringList(p.caseIds)}
            });
        }
        QJsonArray casesArr;
        for (const auto &c : cases) {
            casesArr.append(QJsonObject{
                {QStringLiteral("id"), c.id},
                {QStringLiteral("title"), c.title},
                {QStringLiteral("category"), c.category},
                {QStringLiteral("description"), c.description},
                {QStringLiteral("requires_dwg_core"), c.requiresDwgCore},
                {QStringLiteral("max_steps"), c.maxSteps},
                {QStringLiteral("is_custom"), c.isCustom}
            });
        }
        printJsonStdout(QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("presets_count"), presetsArr.size()},
            {QStringLiteral("cases_count"), casesArr.size()},
            {QStringLiteral("presets"), presetsArr},
            {QStringLiteral("cases"), casesArr}
        });
        return 0;
    }

    if (parser.isSet(evalPrepareOpt)) {
        const QString caseId = parser.value(evalPrepareOpt).trimmed();
        const QString prepOutDir = parser.value(outOpt).trimmed();
        if (caseId.isEmpty() || prepOutDir.isEmpty()) {
            return failWithError(QStringLiteral("Обязательные параметры: --eval-prepare <case_id> --out <work_dir>."), 2);
        }
        QDir().mkpath(prepOutDir);

        QStringList prompts, attachExts;
        QJsonObject fixtureMeta;
        QString prepErr;
        bool ok = false;
        bool isCustom = false;
        for (const auto &cs : AiEvalStore::loadCustomCases(customCasesDir)) {
            if (cs.id == caseId) {
                isCustom = true;
                ok = AiEvalEngine::prepareFixturesForCustomCase(cs, prepOutDir, prompts, attachExts, fixtureMeta, &prepErr);
                break;
            }
        }
        if (!isCustom) {
            ok = AiEvalEngine::prepareFixturesForCase(caseId, prepOutDir, prompts, attachExts, fixtureMeta, &prepErr);
        }
        if (!ok) {
            return failWithError(prepErr.isEmpty() ? QStringLiteral("Не удалось подготовить кейс: %1").arg(caseId) : prepErr, 2);
        }

        const QString metaPath = QDir(prepOutDir).filePath(QStringLiteral("fixture_meta.json"));
        const QString promptsPath = QDir(prepOutDir).filePath(QStringLiteral("prompts.json"));
        {
            QFile f(metaPath);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return failWithError(QStringLiteral("Не удалось записать %1").arg(metaPath), 2);
            }
            f.write(QJsonDocument(fixtureMeta).toJson(QJsonDocument::Indented));
        }
        {
            QFile f(promptsPath);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return failWithError(QStringLiteral("Не удалось записать %1").arg(promptsPath), 2);
            }
            f.write(QJsonDocument(QJsonObject{
                {QStringLiteral("case_id"), caseId},
                {QStringLiteral("prompts"), QJsonArray::fromStringList(prompts)},
                {QStringLiteral("attach_exts"), QJsonArray::fromStringList(attachExts)}
            }).toJson(QJsonDocument::Indented));
        }

        printJsonStdout(QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("case_id"), caseId},
            {QStringLiteral("is_custom"), isCustom},
            {QStringLiteral("work_dir"), QDir::toNativeSeparators(QDir(prepOutDir).absolutePath())},
            {QStringLiteral("fixture_meta_path"), QDir::toNativeSeparators(metaPath)},
            {QStringLiteral("prompts_path"), QDir::toNativeSeparators(promptsPath)},
            {QStringLiteral("prompts"), QJsonArray::fromStringList(prompts)},
            {QStringLiteral("attach_exts"), QJsonArray::fromStringList(attachExts)},
            {QStringLiteral("fixture_meta"), fixtureMeta}
        });
        return 0;
    }

    if (parser.isSet(evalGradeOpt)) {
        const QString caseId = parser.value(evalGradeOpt).trimmed();
        const QString workDir = parser.value(workDirOpt).trimmed();
        const QString tracePath = parser.value(traceOpt).trimmed();
        if (caseId.isEmpty() || workDir.isEmpty() || tracePath.isEmpty()) {
            return failWithError(QStringLiteral("Обязательные параметры: --eval-grade <case_id> --work-dir <dir> --trace <trace.json>."), 2);
        }

        QJsonObject fixtureMeta;
        const QString metaPath = QDir(workDir).filePath(QStringLiteral("fixture_meta.json"));
        if (QFileInfo::exists(metaPath)) {
            QFile mf(metaPath);
            if (mf.open(QIODevice::ReadOnly)) {
                fixtureMeta = QJsonDocument::fromJson(mf.readAll()).object();
            }
        }

        QFile tf(tracePath);
        if (!tf.exists() || !tf.open(QIODevice::ReadOnly)) {
            return failWithError(QStringLiteral("Не удалось открыть файл трассы: %1").arg(tracePath), 2);
        }
        QJsonParseError pe;
        const QJsonDocument tDoc = QJsonDocument::fromJson(tf.readAll(), &pe);
        if (pe.error != QJsonParseError::NoError || !tDoc.isObject()) {
            return failWithError(QStringLiteral("Невалидный JSON трассы (%1): %2").arg(tracePath, pe.errorString()), 2);
        }
        const QJsonObject tObj = tDoc.object();

        AiEvalCaseSpec matchedSpec;
        bool foundBuiltin = false;
        for (const auto &c : AiEvalEngine::builtInCases()) {
            if (c.id == caseId) {
                matchedSpec = c;
                foundBuiltin = true;
                break;
            }
        }
        AiEvalCustomCaseSpec matchedCustom;
        bool foundCustom = false;
        if (!foundBuiltin) {
            for (const auto &cs : AiEvalStore::loadCustomCases(customCasesDir)) {
                if (cs.id == caseId) {
                    matchedCustom = cs;
                    foundCustom = true;
                    break;
                }
            }
        }
        if (!foundBuiltin && !foundCustom) {
            return failWithError(QStringLiteral("Неизвестный eval-кейс: %1").arg(caseId), 2);
        }

        AiEvalCaseReport rep;
        rep.caseId = caseId;
        rep.title = foundCustom ? matchedCustom.title : matchedSpec.title;
        rep.category = foundCustom ? matchedCustom.category : matchedSpec.category;
        rep.finalAnswer = tObj.value(QStringLiteral("final_answer")).toString();
        for (const QJsonValue &tv : tObj.value(QStringLiteral("turn_answers")).toArray()) {
            rep.turnAnswers.append(tv.toString());
        }
        for (const QJsonValue &pv : tObj.value(QStringLiteral("user_prompts")).toArray()) {
            rep.userPrompts.append(pv.toString());
        }
        for (const QJsonValue &av : tObj.value(QStringLiteral("generated_artifacts")).toArray()) {
            const QString ap = av.toString().trimmed();
            if (!ap.isEmpty()) rep.generatedArtifacts.append(ap);
        }
        for (const QJsonValue &gv : tObj.value(QStringLiteral("activated_groups")).toArray()) {
            rep.activatedGroups.append(gv.toString());
        }
        rep.stepsCount = tObj.value(QStringLiteral("steps")).toInt(0);
        rep.promptTokens = tObj.value(QStringLiteral("prompt_tokens")).toInt(0);
        rep.completionTokens = tObj.value(QStringLiteral("completion_tokens")).toInt(0);
        rep.cachedTokens = tObj.value(QStringLiteral("cached_tokens")).toInt(0);
        rep.costUsd = tObj.value(QStringLiteral("cost_usd")).toDouble(-1.0);
        rep.elapsedMs = static_cast<qint64>(tObj.value(QStringLiteral("elapsed_ms")).toDouble(0.0));
        rep.llmElapsedMs = static_cast<qint64>(tObj.value(QStringLiteral("llm_elapsed_ms")).toDouble(0.0));
        rep.toolsElapsedMs = static_cast<qint64>(tObj.value(QStringLiteral("tools_elapsed_ms")).toDouble(0.0));
        rep.reasoningChars = tObj.value(QStringLiteral("reasoning_chars")).toInt(0);
        rep.reasoningLoopAborts = tObj.value(QStringLiteral("reasoning_loop_aborts")).toInt(0);
        rep.loopBreakerBlocks = tObj.value(QStringLiteral("loop_breaker_blocks")).toInt(0);
        rep.parseErrorsCount = tObj.value(QStringLiteral("parse_errors")).toInt(0);
        rep.dwgRebuildCount = tObj.value(QStringLiteral("dwg_rebuild_count")).toInt(0);
        rep.skipOrFatalError = tObj.value(QStringLiteral("fatal_error")).toString();

        for (const QJsonValue &tv : tObj.value(QStringLiteral("trace")).toArray()) {
            const QJsonObject to = tv.toObject();
            AiEvalToolTrace tr;
            tr.turnIndex = to.value(QStringLiteral("turn")).toInt(1);
            tr.stepIndex = to.value(QStringLiteral("step")).toInt(1);
            tr.toolName = to.value(QStringLiteral("tool")).toString();
            tr.rawArgs = to.value(QStringLiteral("raw_args")).toObject();
            for (const QJsonValue &nv : to.value(QStringLiteral("normalization")).toArray()) {
                tr.normalizationNotes.append(nv.toString());
            }
            tr.ok = to.value(QStringLiteral("ok")).toBool(true);
            tr.blockedBySandbox = to.value(QStringLiteral("blocked_by_sandbox")).toBool(false);
            tr.resultSummary = to.value(QStringLiteral("result_summary")).toString();
            tr.errorText = to.value(QStringLiteral("error")).toString();
            tr.elapsedMs = static_cast<qint64>(to.value(QStringLiteral("elapsed_ms")).toDouble(0.0));
            if (!tr.ok) rep.toolErrorsCount++;
            if (!tr.normalizationNotes.isEmpty()) rep.normalizedCallsCount++;
            rep.trace.append(tr);
            rep.toolCallsCount++;
        }
        for (const QJsonValue &lv : tObj.value(QStringLiteral("llm_trace")).toArray()) {
            const QJsonObject lo = lv.toObject();
            AiEvalLlmCallTrace lt;
            lt.turnIndex = lo.value(QStringLiteral("turn")).toInt(1);
            lt.stepIndex = lo.value(QStringLiteral("step")).toInt(1);
            lt.ttftMs = static_cast<qint64>(lo.value(QStringLiteral("ttft_ms")).toDouble(-1.0));
            lt.latencyMs = static_cast<qint64>(lo.value(QStringLiteral("latency_ms")).toDouble(0.0));
            lt.promptTokens = lo.value(QStringLiteral("prompt_tokens")).toInt(0);
            lt.completionTokens = lo.value(QStringLiteral("completion_tokens")).toInt(0);
            lt.cachedTokens = lo.value(QStringLiteral("cached_tokens")).toInt(0);
            lt.costUsd = lo.value(QStringLiteral("cost_usd")).toDouble(-1.0);
            lt.reasoningChars = lo.value(QStringLiteral("reasoning_chars")).toInt(0);
            lt.reasoningSnippet = lo.value(QStringLiteral("reasoning_snippet")).toString();
            lt.toolCallsReturned = lo.value(QStringLiteral("tool_calls_returned")).toInt(0);
            lt.reasoningLoopAborted = lo.value(QStringLiteral("reasoning_loop_aborted")).toBool(false);
            lt.loopAbortReason = lo.value(QStringLiteral("loop_abort_reason")).toString();
            lt.ok = lo.value(QStringLiteral("ok")).toBool(true);
            lt.errorText = lo.value(QStringLiteral("error")).toString();
            rep.llmTrace.append(lt);
        }

        if (rep.skipOrFatalError.isEmpty()) {
            if (foundCustom) {
                AiEvalEngine::evaluateCustomCaseOutcome(matchedCustom, fixtureMeta, rep);
            } else {
                AiEvalEngine::evaluateCaseOutcome(caseId, fixtureMeta, rep);
            }
        } else {
            rep.passed = false;
        }

        const QString reportsOutDir = parser.value(outOpt).trimmed();
        const QString baseLabel = parser.value(baselineLabelOpt).trimmed();
        const QString modelName = parser.value(modelOpt).trimmed().isEmpty()
            ? QStringLiteral("external_baseline")
            : parser.value(modelOpt).trimmed();
        const QString providerName = parser.value(providerOpt).trimmed().isEmpty()
            ? QStringLiteral("CLI Baseline")
            : parser.value(providerOpt).trimmed();
        const QString requestedRunId = parser.value(runIdOpt).trimmed();

        AiEvalSuiteReport suite;
        if (!reportsOutDir.isEmpty() && !requestedRunId.isEmpty()) {
            const QString existingJson = QDir(reportsOutDir).filePath(QStringLiteral("runs/%1/report.json").arg(requestedRunId));
            if (QFileInfo::exists(existingJson)) {
                AiEvalStore::loadRun(existingJson, suite);
            }
        }
        if (suite.runId.isEmpty()) {
            suite.runId = requestedRunId;
            suite.startedAt = QDateTime::currentDateTime();
            suite.modelName = modelName;
            suite.providerName = providerName;
            suite.supportsVision = true;
            suite.isBaseline = !baseLabel.isEmpty();
            suite.baselineLabel = baseLabel;
        } else {
            if (!baseLabel.isEmpty()) {
                suite.isBaseline = true;
                suite.baselineLabel = baseLabel;
            }
        }
        suite.finishedAt = QDateTime::currentDateTime();

        int gradedIdx = -1;
        for (int i = 0; i < suite.cases.size(); ++i) {
            if (suite.cases[i].caseId == rep.caseId && suite.cases[i].repeatIndex == rep.repeatIndex) {
                suite.cases[i] = rep;
                gradedIdx = i;
                break;
            }
        }
        if (gradedIdx < 0) {
            gradedIdx = suite.cases.size();
            suite.cases.append(rep);
        }
        suite.totalElapsedMs = 0;
        for (const auto &c : suite.cases) {
            suite.totalElapsedMs += c.elapsedMs;
        }
        AiEvalStore::recomputeDerivedMetrics(suite);

        QString saveErr;
        if (!reportsOutDir.isEmpty()) {
            if (!AiEvalStore::saveRun(suite, reportsOutDir, &saveErr)) {
                return failWithError(saveErr, 2);
            }
        }

        const QJsonObject suiteJson = AiEvalEngine::suiteReportToJson(suite);
        const QJsonArray gradedArr = suiteJson.value(QStringLiteral("cases")).toArray();
        QJsonObject outObj{
            {QStringLiteral("ok"), true},
            {QStringLiteral("case_id"), rep.caseId},
            {QStringLiteral("passed"), rep.passed},
            {QStringLiteral("checks_passed"), rep.checksPassed},
            {QStringLiteral("checks_total"), rep.checksTotal},
            {QStringLiteral("run_id"), suite.runId},
            {QStringLiteral("json_path"), suite.jsonReportPath},
            {QStringLiteral("markdown_path"), suite.markdownReportPath},
            {QStringLiteral("quality_score_pct"), suite.qualityScorePct},
            {QStringLiteral("efficiency_index"), suite.efficiencyIndex},
            {QStringLiteral("case"), (gradedIdx >= 0 && gradedIdx < gradedArr.size()) ? gradedArr.at(gradedIdx) : QJsonValue()}
        };
        printJsonStdout(outObj);
        return 0;
    }

    if (parser.isSet(evalCompareOpt)) {
        const QString candPath = parser.value(candidateOpt).trimmed();
        const QString basePath = parser.value(baselineOpt).trimmed();
        if (candPath.isEmpty() || basePath.isEmpty()) {
            return failWithError(QStringLiteral("Обязательные параметры: --eval-compare --candidate <cand.json> --baseline <base.json>."), 2);
        }
        AiEvalSuiteReport cand, base;
        QString err;
        if (!AiEvalStore::loadRun(candPath, cand, &err) || !AiEvalStore::loadRun(basePath, base, &err)) {
            return failWithError(err, 2);
        }
        const AiEvalBaselineComparison cmp = AiEvalStore::compareAgainstBaseline(cand, base);
        const QString outMd = parser.value(outMdOpt).trimmed();
        if (!outMd.isEmpty()) {
            QDir().mkpath(QFileInfo(outMd).absolutePath());
            QFile mf(outMd);
            if (!mf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return failWithError(QStringLiteral("Не удалось записать Markdown-сравнение: %1").arg(outMd), 2);
            }
            mf.write(AiEvalStore::renderBaselineComparisonMarkdown(cmp).toUtf8());
        }
        QJsonObject res = cmp.toJson();
        res.insert(QStringLiteral("ok"), true);
        if (!outMd.isEmpty()) res.insert(QStringLiteral("markdown_path"), outMd);
        printJsonStdout(res);
        return 0;
    }

    if (parser.isSet(evalImportBaselineOpt)) {
        const QString inReport = parser.value(inputOpt).trimmed();
        const QString label = parser.value(labelOpt).trimmed().isEmpty()
            ? parser.value(baselineLabelOpt).trimmed()
            : parser.value(labelOpt).trimmed();
        const QString reportsOutDir = parser.value(outOpt).trimmed();
        if (inReport.isEmpty() || label.isEmpty()) {
            return failWithError(QStringLiteral("Обязательные параметры: --eval-import-baseline --input <report.json> --label <name>."), 2);
        }
        AiEvalSuiteReport rep;
        QString err;
        if (!AiEvalStore::loadRun(inReport, rep, &err)) {
            return failWithError(err, 2);
        }
        rep.isBaseline = true;
        rep.baselineLabel = label;
        const QString effDir = reportsOutDir.isEmpty() ? AiEvalEngine::defaultReportsDir() : reportsOutDir;
        if (!AiEvalStore::saveRun(rep, effDir, &err)) {
            return failWithError(err, 2);
        }
        printJsonStdout(QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("run_id"), rep.runId},
            {QStringLiteral("json_path"), rep.jsonReportPath},
            {QStringLiteral("markdown_path"), rep.markdownReportPath},
            {QStringLiteral("baseline_label"), rep.baselineLabel}
        });
        return 0;
    }

    const QString inputPath = parser.value(inputOpt).trimmed();
    const QString outDir = parser.value(outOpt).trimmed();
    const QString cancelFilePath = parser.value(cancelFileOpt).trimmed();
    if (inputPath.isEmpty() || outDir.isEmpty()) {
        return failWithError(QStringLiteral("Обязательные параметры: --input <manifest.json> --out <dir>."), 2);
    }

    if (!cancelFilePath.isEmpty() && QFileInfo::exists(cancelFilePath)) {
        gCancelFlag.store(true, std::memory_order_release);
        return failWithError(QStringLiteral("Операция отменена по сигнальному файлу: %1").arg(cancelFilePath), 30);
    }

    QFile mf(inputPath);
    if (!mf.exists() || !mf.open(QIODevice::ReadOnly)) {
        return failWithError(QStringLiteral("Не удалось открыть файл манифеста: %1").arg(inputPath), 2);
    }
    QJsonParseError parseErr;
    const QJsonDocument mDoc = QJsonDocument::fromJson(mf.readAll(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !mDoc.isObject()) {
        return failWithError(QStringLiteral("Невалидный JSON манифеста (%1): %2").arg(inputPath, parseErr.errorString()), 2);
    }

    AiChangeRegisterRequest req;
    QString reqErr;
    const QString baseDir = QFileInfo(inputPath).absolutePath();
    if (!AiChangeRegisterRequest::fromManifestJson(mDoc.object(), baseDir, req, &reqErr)) {
        return failWithError(reqErr, 2);
    }

    std::atomic_bool watchStop{false};
    std::thread cancelWatcher;
    if (!cancelFilePath.isEmpty()) {
        cancelWatcher = std::thread([&]() {
            while (!watchStop.load(std::memory_order_acquire)) {
                if (QFileInfo::exists(cancelFilePath)) {
                    gCancelFlag.store(true, std::memory_order_release);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        });
    }
    auto stopGuard = qScopeGuard([&]() {
        watchStop.store(true, std::memory_order_release);
        if (cancelWatcher.joinable()) {
            cancelWatcher.join();
        }
    });

    AiRunContext cliRun = AiRunContext::create(
        QStringLiteral("cli_headless"),
        AiToolExecutionContext::makeLocalPilot(QStringLiteral("cli_headless"), /*allowLocalExport=*/true, /*allowScheduleRead=*/true),
        QStringLiteral("cli_local"),
        QString(),
        QString());
    cliRun.cancelToken = std::shared_ptr<std::atomic_bool>(std::shared_ptr<void>{}, &gCancelFlag);
    QString runDenyCode, runDenyReason;
    if (!cliRun.validate(&runDenyCode, &runDenyReason)) {
        return failWithError(runDenyReason, runDenyCode == QLatin1String("run_cancelled") ? 30 : 2);
    }

    const AiScopedRunContext runScope(cliRun);
    const AiChangeRegisterResult res = AiChangeRegisterService::run(req);

    if (res.cancelled || gCancelFlag.load(std::memory_order_acquire)) {
        return failWithError(res.error.isEmpty() ? QStringLiteral("Проверка отменена пользователем.") : res.error, 30);
    }
    if (!res.ok) {
        return failWithError(res.error.isEmpty() ? QStringLiteral("Критическая ошибка расчёта ведомости.") : res.error, 2);
    }

    if (!QDir().mkpath(outDir)) {
        return failWithError(QStringLiteral("Не удалось создать выходной каталог: %1").arg(outDir), 2);
    }

    const QString jsonPath = QDir(outDir).filePath(parser.value(jsonNameOpt).trimmed().isEmpty()
        ? QStringLiteral("register.json")
        : QFileInfo(parser.value(jsonNameOpt).trimmed()).fileName());
    QString ioErr;
    if (!AiChangeRegisterService::exportJson(res.registerJson, jsonPath, &ioErr)) {
        return failWithError(ioErr, 2);
    }

    QString xlsxPath;
    if (!parser.isSet(noXlsxOpt)) {
        xlsxPath = QDir(outDir).filePath(parser.value(xlsxNameOpt).trimmed().isEmpty()
            ? QStringLiteral("register.xlsx")
            : QFileInfo(parser.value(xlsxNameOpt).trimmed()).fileName());
        if (!AiChangeRegisterService::exportXlsx(res.registerJson, xlsxPath, &ioErr)) {
            return failWithError(ioErr, 2);
        }
    }

    if (gCancelFlag.load(std::memory_order_acquire)) {
        return failWithError(QStringLiteral("Проверка отменена перед завершением."), 30);
    }

    const quint64 outboundAttempts = AiPrivacyShield::outboundCounters().totalNetworkAttempts();
    int exitCode = 0;
    QString statusStr = QStringLiteral("passed");
    if (!res.complete || res.stale) {
        exitCode = 20;
        statusStr = QStringLiteral("incomplete");
    } else if (res.openRemarksCount > 0) {
        exitCode = 10;
        statusStr = QStringLiteral("remarks_open");
    }

    AiOperationResult opRes;
    QString opErr;
    const QJsonObject opJson = res.registerJson.value(QStringLiteral("operation_result")).toObject();
    const bool hasValidOp = !opJson.isEmpty() && AiOperationResult::fromJson(opJson, opRes, &opErr);

    QJsonObject cliOut{
        {QStringLiteral("ok"), true},
        {QStringLiteral("exit_code"), exitCode},
        {QStringLiteral("status"), statusStr},
        {QStringLiteral("run_id"), cliRun.runId},
        {QStringLiteral("channel"), cliRun.channel},
        {QStringLiteral("register_id"), res.registerJson.value(QStringLiteral("register_id")).toString()},
        {QStringLiteral("complete"), res.complete},
        {QStringLiteral("stale"), res.stale},
        {QStringLiteral("open_remarks"), res.openRemarksCount},
        {QStringLiteral("new_remarks"), res.newRemarksCount},
        {QStringLiteral("recurring_remarks"), res.recurringRemarksCount},
        {QStringLiteral("closed_remarks"), res.closedRemarksCount},
        {QStringLiteral("unknown_unconfirmed_remarks"), res.unknownRemarksCount},
        {QStringLiteral("unchecked_items_count"), res.uncheckedCount},
        {QStringLiteral("json_path"), jsonPath},
        {QStringLiteral("xlsx_path"), xlsxPath},
        {QStringLiteral("outbound_network_attempts"), static_cast<qint64>(outboundAttempts)}
    };
    if (hasValidOp) {
        cliOut.insert(QStringLiteral("operation_schema_version"), opRes.schemaVersion);
        cliOut.insert(QStringLiteral("coverage_summary"), opRes.coverageSummaryJson());
    }
    printJsonStdout(cliOut);
    return exitCode;
}
