#include "MockDmsHost.h"

#include "AiAgentService.h"
#include "AiCoreSdk.h"
#include "AiCore_global.h"
#include "AiDwgEngine.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cstdio>

#ifdef AICORE_HAS_UI
#include "AiChatDockWidget.h"
#include <QApplication>
int verifyDockHeaderStandaloneSize();
#else
#include <QCoreApplication>
#endif

namespace {

bool check(bool cond, const char *msg)
{
    if (!cond) {
        std::fprintf(stderr, "CHECK FAILED: %s\n", msg);
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char *argv[])
{
#ifdef AICORE_HAS_UI
    QApplication app(argc, argv);
#else
    QCoreApplication app(argc, argv);
#endif
    app.setOrganizationName(QStringLiteral("MockCorpDMS"));
    app.setApplicationName(QStringLiteral("SdkDmsHostSample"));

    QCommandLineParser parser;
    QCommandLineOption sdkRootOpt(QStringLiteral("sdk-root"), QStringLiteral("Path to unpacked AiCore SDK"), QStringLiteral("dir"));
    QCommandLineOption dwgCoreOpt(QStringLiteral("dwg-core"), QStringLiteral("Explicit path to AiDwgCore executable"), QStringLiteral("path"));
    parser.addOption(sdkRootOpt);
    parser.addOption(dwgCoreOpt);
    parser.process(app);

    // 1. Verify binary ABI contract (match passes, mismatch fails)
    QString err;
    if (!check(aiCoreVerifyHostAbi(AICORE_ABI_VERSION, &err), "ABI match check failed")) return 1;
    if (!check(!aiCoreVerifyHostAbi(AICORE_ABI_VERSION + 42, &err), "ABI mismatch must fail")) return 2;
    if (!check(!err.isEmpty(), "ABI mismatch error text must be non-empty")) return 3;

    QTemporaryDir tempRoot;
    if (!check(tempRoot.isValid(), "Failed to create temporary DMS vault directory")) return 4;

    // 2. Initialize isolated AiCoreSdk paths
    AiSdkInitConfig sdkCfg;
    sdkCfg.sdkRootDir = parser.value(sdkRootOpt).trimmed();
    sdkCfg.dwgCoreExecutablePath = parser.value(dwgCoreOpt).trimmed();
    sdkCfg.tempRootDir = tempRoot.filePath(QStringLiteral("sdk_tmp"));
    sdkCfg.appDataRootDir = tempRoot.filePath(QStringLiteral("sdk_data"));
    sdkCfg.preferIsolatedPaths = true;
    QDir().mkpath(sdkCfg.tempRootDir);
    QDir().mkpath(sdkCfg.appDataRootDir);

    if (!AiCoreSdk::initialize(sdkCfg, &err)) {
        std::fprintf(stderr, "AiCoreSdk::initialize failed: %s\n", qPrintable(err));
        return 5;
    }

    const QString dwgCoreExe = AiDwgEngine::findDwgCoreExe();
    if (!check(!dwgCoreExe.isEmpty() && QFileInfo::exists(dwgCoreExe), "AiDwgCore executable not resolved via SDK")) {
        return 6;
    }

    // 3. Seed mock SQLite DMS vault (creates plot_101.dwg, plot_102_axes.dwg XRef, .ctb, plot_103_spec.xlsx)
    MockDmsHostBridge dmsHost(tempRoot.filePath(QStringLiteral("vault")));
    if (!dmsHost.init(&err)) {
        std::fprintf(stderr, "MockDmsHostBridge::init failed: %s\n", qPrintable(err));
        return 7;
    }
    MockDmsToolProvider dmsProvider(&dmsHost);

    {
        // 4. Mount host & provider via RAII AiHostScopeGuard and validate zero conflicts
        AiHostScopeGuard guard(&dmsHost, {&dmsProvider}, 5000);
        QStringList warnings;
        if (!AiHostRegistry::validateRegisteredProviders(&warnings)) {
            std::fprintf(stderr, "validateRegisteredProviders failed: %s\n", qPrintable(warnings.join(QStringLiteral("; "))));
            return 8;
        }
        if (!check(AiAgentService::allToolGroupIds().contains(QStringLiteral("dms_archive")),
                   "Progressive group 'dms_archive' missing")) {
            return 9;
        }

        // 5. Execute all 4 custom DMS tools via AiAgentService
        AiAgentService service;
        const QJsonObject findRes = service.executeToolTrusted(
            QStringLiteral("dms_find_documents"),
            QJsonObject{{QStringLiteral("project_id"), 7001}});
        if (!check(findRes.value(QStringLiteral("ok")).toBool()
                       && findRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("count")).toInt() == 3,
                   "dms_find_documents did not return 3 seeded documents")) {
            return 10;
        }

        const QJsonObject stageArgs{
            {QStringLiteral("plot_id"), 101},
            {QStringLiteral("attribute"), QStringLiteral("notes")},
            {QStringLiteral("value"), QStringLiteral("Проверено нормоконтролем СЭД")}
        };
        QList<AiHostDiffRow> diffRows;
        if (!check(dmsHost.buildHostPlanDiffRows(QStringLiteral("dms_stage_card_attribute"), stageArgs, diffRows)
                       && !diffRows.isEmpty()
                       && diffRows.first().newValue == QStringLiteral("Проверено нормоконтролем СЭД"),
                   "buildHostPlanDiffRows failed for dms_stage_card_attribute")) {
            return 11;
        }

        const QJsonObject stageRes = service.executeToolTrusted(QStringLiteral("dms_stage_card_attribute"), stageArgs);
        if (!check(stageRes.value(QStringLiteral("ok")).toBool(), "dms_stage_card_attribute failed")) {
            return 12;
        }

        const QJsonObject noteRes = service.executeToolTrusted(
            QStringLiteral("dms_register_review_note"),
            QJsonObject{
                {QStringLiteral("plot_id"), 101},
                {QStringLiteral("severity"), QStringLiteral("info")},
                {QStringLiteral("note_text"), QStringLiteral("Замечание от SDK-хоста")}
            });
        if (!check(noteRes.value(QStringLiteral("ok")).toBool(), "dms_register_review_note failed")) {
            return 13;
        }

        const QJsonObject cardRes = service.executeToolTrusted(
            QStringLiteral("dms_get_card_details"),
            QJsonObject{{QStringLiteral("plot_id"), 101}});
        const QJsonObject cardData = cardRes.value(QStringLiteral("result")).toObject();
        if (!check(cardRes.value(QStringLiteral("ok")).toBool()
                       && cardData.value(QStringLiteral("xrefs")).toArray().size() == 1
                       && cardData.value(QStringLiteral("companion_files")).toArray().size() == 1
                       && cardData.value(QStringLiteral("staged_attributes")).toArray().size() == 1,
                   "dms_get_card_details missing XRef, companion .ctb, or staged attribute")) {
            return 14;
        }

        // 6. Inspect drawing plot_id=101 via AiDwgEngine + AiDwgCore
        const QJsonObject insp = AiDwgEngine::inspectDwg(QJsonObject{{QStringLiteral("plot_id"), 101}});
        if (!insp.value(QStringLiteral("ok")).toBool()) {
            std::fprintf(stderr, "AiDwgEngine::inspectDwg(plot_id=101) failed: %s\n",
                         qPrintable(insp.value(QStringLiteral("error")).toString()));
            return 15;
        }

        // 7. Verify DLP redaction using host-provided corporate catalog
        AiPrivacyConfig pCfg = AiPrivacyShield::config();
        pCfg.dlpMaskingScope = AiPrivacyScope::ForeignOnly;
        const AiDlpEntityCatalog dlpCat = dmsHost.buildDlpEntityCatalog({7001}, pCfg);
        AiDlpVault vault;
        vault.setEntityCatalog(dlpCat);
        const QString sampleText = QStringLiteral(
            "Заказчик ООО «Северстройпроект», адрес г. Тюмень, ул. Республики, д. 45, ГИП Иванов Пётр Сергеевич.");
        const QString masked = vault.maskText(sampleText);
        if (!check(!masked.contains(QStringLiteral("Северстройпроект"))
                       && !masked.contains(QStringLiteral("Республики"))
                       && !masked.contains(QStringLiteral("Иванов Пётр Сергеевич")),
                   "DLP vault did not redact corporate host entities")) {
            std::fprintf(stderr, "Masked output was: %s\n", qPrintable(masked));
            return 16;
        }

        // 8. Verify offscreen AiChatDockWidget isolation & document attachment when UI library present
#ifdef AICORE_HAS_UI
        if (!check(verifyDockHeaderStandaloneSize() > 0, "AiChatDockWidget standalone header TU failed")) {
            return 17;
        }
        AiChatDockWidget dock(&service, nullptr);
        dock.attachDocuments({{101, QStringLiteral("АР-01 План 1-го этажа")}}, false);
        app.processEvents();
#endif
    }

    // 9. Verify clean RAII teardown
    if (!check(!AiHostRegistry::hasCustomHost(), "Host bridge was not reverted after AiHostScopeGuard exit")) {
        return 18;
    }
    if (!check(!AiHostRegistry::globalToolProviders().contains(&dmsProvider),
               "DMS tool provider was not unregistered after AiHostScopeGuard exit")) {
        return 19;
    }

    AiCoreSdk::reset();
    std::printf("SDK_DMS_HOST_SAMPLE: ALL CHECKS PASSED (abi=%d, sdk=%s, dwg_core=%s)\n",
                aiCoreAbiVersion(),
                aiCoreSdkVersion(),
                qPrintable(dwgCoreExe));
    return 0;
}
