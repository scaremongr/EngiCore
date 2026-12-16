#include "AiChangeRegisterService.h"
#include "contracts/AiCoreContracts.h"
#include "runtime/AiRunContext.h"
#include "AiPrivacyShield.h"
#include "AiToolCancellation.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>

#include <atomic>
#include <cstdio>
#include <thread>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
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

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("AiCoreCheck"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0"));

    // Enforce zero external cloud/LLM/bridge/scheduler calls for headless pilot verification
    const AiScopedRuntimeProfile localPilotGuard(AiRuntimeProfile::LocalPilot);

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

    parser.addOption(inputOpt);
    parser.addOption(outOpt);
    parser.addOption(jsonNameOpt);
    parser.addOption(xlsxNameOpt);
    parser.addOption(noXlsxOpt);
    parser.addOption(cancelFileOpt);

    if (!parser.parse(app.arguments())) {
        return failWithError(parser.errorText(), 2);
    }
    if (parser.isSet(QStringLiteral("help"))) {
        parser.showHelp(0);
    }
    if (parser.isSet(QStringLiteral("version"))) {
        parser.showVersion();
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
