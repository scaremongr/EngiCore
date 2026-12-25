#ifdef AICORE_HAS_UI
// Must be the VERY FIRST AiCore/AiCoreUi header included in this translation unit
// to prove at compile time that AiChatDockWidget.h requires zero internal headers.
#include "AiChatDockWidget.h"
#endif

#include "AiCoreSdk.h"
#include "AiCore_global.h"
#include "AiDwgEngine.h"
#include "AiHostBridge.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#ifdef AICORE_HAS_UI
#include "AiAgentService.h"
#endif

class AiSdkIsolationTests : public QObject
{
    Q_OBJECT

private slots:
    void cleanup()
    {
        AiCoreSdk::reset();
    }

    void testAbiVersionAndVerifyContract()
    {
        QCOMPARE(aiCoreAbiVersion(), AICORE_ABI_VERSION);
        QVERIFY(AICORE_ABI_VERSION >= 1);
        QCOMPARE(QString::fromLatin1(aiCoreSdkVersion()), QString::fromLatin1(AICORE_SDK_VERSION_STR));

        QString err = QStringLiteral("stale");
        QVERIFY(aiCoreVerifyHostAbi(AICORE_ABI_VERSION, &err));
        QVERIFY(err.isEmpty());

        QVERIFY(!aiCoreVerifyHostAbi(AICORE_ABI_VERSION + 1, &err));
        QVERIFY(err.contains(QString::number(AICORE_ABI_VERSION + 1)));
        QVERIFY(err.contains(QString::number(AICORE_ABI_VERSION)));
        QVERIFY(err.contains(QString::fromLatin1(AICORE_SDK_VERSION_STR)));

        QVERIFY(!aiCoreVerifyHostAbi(0, &err));
        QVERIFY(!err.isEmpty());

        QVERIFY(!aiCoreVerifyHostAbi(-1, nullptr));
    }

    void testSdkInitConfigIsolatedPathsAndValidation()
    {
        const bool origEnvSet = qEnvironmentVariableIsSet("AICORE_DWG_CORE");
        const QByteArray origEnvVal = origEnvSet ? qgetenv("AICORE_DWG_CORE") : QByteArray();
        auto restoreEnv = qScopeGuard([&]() {
            AiCoreSdk::reset();
            if (origEnvSet) {
                qputenv("AICORE_DWG_CORE", origEnvVal);
            } else {
                qunsetenv("AICORE_DWG_CORE");
            }
        });

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        const QString sdkRoot = tempDir.filePath(QStringLiteral("sdk_root"));
        const QString isoTemp = tempDir.filePath(QStringLiteral("iso_temp"));
        const QString isoData = tempDir.filePath(QStringLiteral("iso_appdata"));
        const QString shxDir1 = tempDir.filePath(QStringLiteral("shx_gost"));
        const QString shxDir2 = tempDir.filePath(QStringLiteral("shx_corp"));
        QVERIFY(QDir().mkpath(sdkRoot + QStringLiteral("/bin/release/AiDwgCore")));
        QVERIFY(QDir().mkpath(isoTemp));
        QVERIFY(QDir().mkpath(isoData));
        QVERIFY(QDir().mkpath(shxDir1));
        QVERIFY(QDir().mkpath(shxDir2));

#ifdef Q_OS_WIN
        const QString fakeBin = sdkRoot + QStringLiteral("/bin/release/AiDwgCore/AiDwgCore.exe");
#else
        const QString fakeBin = sdkRoot + QStringLiteral("/bin/release/AiDwgCore/AiDwgCore");
#endif
        {
            QFile f(fakeBin);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("synthetic-dwg-core");
            f.close();
        }

        // Reject invalid sdkRootDir without mutating initialized state
        QVERIFY(!AiCoreSdk::isInitialized());
        AiSdkInitConfig badRootCfg;
        badRootCfg.sdkRootDir = tempDir.filePath(QStringLiteral("does_not_exist"));
        QString err;
        QVERIFY(!AiCoreSdk::initialize(badRootCfg, &err));
        QVERIFY(!err.isEmpty());
        QVERIFY(!AiCoreSdk::isInitialized());

        // Reject invalid dwgCoreExecutablePath without mutating initialized state
        AiSdkInitConfig badExeCfg;
        badExeCfg.sdkRootDir = sdkRoot;
        badExeCfg.dwgCoreExecutablePath = tempDir.filePath(QStringLiteral("missing_AiDwgCore"));
        QVERIFY(!AiCoreSdk::initialize(badExeCfg, &err));
        QVERIFY(!err.isEmpty());
        QVERIFY(!AiCoreSdk::isInitialized());

        // Valid isolated config using sdkRootDir auto-discovery
        AiSdkInitConfig cfg;
        cfg.sdkRootDir = sdkRoot;
        cfg.tempRootDir = isoTemp;
        cfg.appDataRootDir = isoData;
        cfg.additionalShxDirs = {shxDir1, shxDir2, shxDir1};
        cfg.preferIsolatedPaths = true;
        QVERIFY2(AiCoreSdk::initialize(cfg, &err), qPrintable(err));
        QVERIFY(AiCoreSdk::isInitialized());
        QVERIFY(err.isEmpty());

        const AiSdkInitConfig snap = AiCoreSdk::config();
        QCOMPARE(snap.sdkRootDir, QDir::cleanPath(sdkRoot));
        QCOMPARE(snap.tempRootDir, QDir::cleanPath(isoTemp));
        QCOMPARE(snap.appDataRootDir, QDir::cleanPath(isoData));
        QCOMPARE(snap.additionalShxDirs.size(), 2);
        QCOMPARE(AiCoreSdk::resolvedShxDirs().size(), 2);

        const QString expectedBin = QDir::cleanPath(QFileInfo(fakeBin).absoluteFilePath());
        QCOMPARE(AiCoreSdk::resolvedDwgCoreExecutable(), expectedBin);
        QVERIFY(AiCoreSdk::resolvedDwgCoreSearchPaths().contains(expectedBin));

        // Verify IAiHostBridge default methods honor AiCoreSdk::config()
        IAiHostBridge defaultBridge;
        QCOMPARE(defaultBridge.tempDataDir(), QDir::cleanPath(isoTemp));
        QCOMPARE(defaultBridge.baseDataDir(), QDir::cleanPath(isoData));
        QVERIFY(defaultBridge.additionalDwgCoreSearchPaths().contains(expectedBin));

        // Verify AiDwgEngine::findDwgCoreExe() picks up the isolated path override
        QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(AiDwgEngine::findDwgCoreExe())), expectedBin);

        // Verify explicit dwgCoreExecutablePath takes priority over sdkRootDir
        const QString explicitBin = tempDir.filePath(QStringLiteral("explicit_dwg_core"));
        {
            QFile ef(explicitBin);
            QVERIFY(ef.open(QIODevice::WriteOnly | QIODevice::Truncate));
            ef.write("explicit-binary");
            ef.close();
        }
        cfg.dwgCoreExecutablePath = explicitBin;
        QVERIFY2(AiCoreSdk::initialize(cfg, &err), qPrintable(err));
        QCOMPARE(AiCoreSdk::resolvedDwgCoreExecutable(), QDir::cleanPath(QFileInfo(explicitBin).absoluteFilePath()));
        QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(AiDwgEngine::findDwgCoreExe())),
                 QDir::cleanPath(QFileInfo(explicitBin).absoluteFilePath()));

        // Verify reset() clears config and restores original env var
        AiCoreSdk::reset();
        QVERIFY(!AiCoreSdk::isInitialized());
        QVERIFY(AiCoreSdk::config().sdkRootDir.isEmpty());
        QVERIFY(defaultBridge.tempDataDir().isEmpty());
        QVERIFY(defaultBridge.baseDataDir().isEmpty());
        QCOMPARE(qEnvironmentVariableIsSet("AICORE_DWG_CORE"), origEnvSet);
        if (origEnvSet) {
            QCOMPARE(qgetenv("AICORE_DWG_CORE"), origEnvVal);
        }
    }

    void testDockWidgetPublicHeaderIsolation()
    {
#ifdef AICORE_HAS_UI
        // Runtime confirmation that public header does not directly include private UI/core headers
#ifdef AICORE_SOURCE_DIR
        const QString headerPath = QStringLiteral(AICORE_SOURCE_DIR "/src/ui/AiChatDockWidget.h");
        if (QFileInfo::exists(headerPath)) {
            QFile f(headerPath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QString text = QString::fromUtf8(f.readAll());
            for (const QString &forbidden : {
                     QStringLiteral("AiSessionsSidebar.h"),
                     QStringLiteral("AiSettingsDialog.h"),
                     QStringLiteral("AiTranscriptRenderer.h"),
                     QStringLiteral("AiCronSchedule.h"),
                     QStringLiteral("AiAgentService.h"),
                     QStringLiteral("AiLlmClient.h"),
                     QStringLiteral("AiPrivacyShield.h")
                 }) {
                QVERIFY2(!text.contains(QStringLiteral("\"%1\"").arg(forbidden)),
                         qPrintable(QStringLiteral("AiChatDockWidget.h must not include %1").arg(forbidden)));
            }
        }
#endif

        // Instantiate and destroy AiChatDockWidget cleanly offscreen using isolated temp AppData
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        AiSdkInitConfig cfg;
        cfg.tempRootDir = tempDir.filePath(QStringLiteral("tmp"));
        cfg.appDataRootDir = tempDir.filePath(QStringLiteral("data"));
        QVERIFY(QDir().mkpath(cfg.tempRootDir));
        QVERIFY(QDir().mkpath(cfg.appDataRootDir));
        QVERIFY(AiCoreSdk::initialize(cfg));

        AiAgentService svc;
        AiChatDockWidget dock(&svc, nullptr);
        QVERIFY(dock.minimumSizeHint().isValid());
        QVERIFY(!dock.activeSessionId().isEmpty());
        dock.setEmbeddedMode(true);
#else
        QVERIFY(true);
#endif
    }

    void testRuntimeCapabilitiesProbe()
    {
        const QJsonObject probe = AiCoreSdk::probeRuntimeCapabilities();
        QCOMPARE(probe.value(QStringLiteral("abi_version")).toInt(), AICORE_ABI_VERSION);
        QCOMPARE(probe.value(QStringLiteral("sdk_version")).toString(), QString::fromLatin1(AICORE_SDK_VERSION_STR));
        QVERIFY2(probe.value(QStringLiteral("sqlite_available")).toBool(),
                 qPrintable(QStringLiteral("QSQLITE missing: %1").arg(probe.value(QStringLiteral("sqlite_error")).toString())));
        QVERIFY2(probe.value(QStringLiteral("sqlite_fts5")).toBool(),
                 qPrintable(QStringLiteral("SQLite FTS5 missing: %1").arg(probe.value(QStringLiteral("sqlite_error")).toString())));
        QVERIFY2(probe.value(QStringLiteral("jpeg_write_ok")).toBool(),
                 "JPEG image format plugin failed to encode JPEG bytes");
        QVERIFY2(probe.value(QStringLiteral("has_png")).toBool(), "PNG image format missing");
        QVERIFY2(probe.value(QStringLiteral("tls_supported")).toBool(),
                 qPrintable(QStringLiteral("TLS backend unavailable (backend=%1)").arg(probe.value(QStringLiteral("tls_backend")).toString())));
    }
};

QTEST_MAIN(AiSdkIsolationTests)
#include "tst_AiSdkIsolation.moc"
