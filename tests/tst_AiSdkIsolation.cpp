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
#include <QJsonArray>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifdef AICORE_HAS_UI
#include "AiAgentService.h"
#include "AiQualityBar.h"
#endif

namespace {

class MockSdkToolProvider final : public IAiToolProvider
{
public:
    MockSdkToolProvider(QString id, QJsonArray defs)
        : mId(std::move(id)), mDefs(std::move(defs))
    {
    }

    QString providerId() const override { return mId; }
    QJsonArray toolDefinitions() const override { return mDefs; }
    bool handlesTool(const QString &toolName) const override
    {
        for (const QJsonValue &v : mDefs) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("name")).toString() == toolName) {
                return true;
            }
        }
        return false;
    }
    QJsonObject executeTool(const QString &toolName, const QJsonObject &arguments) override
    {
        Q_UNUSED(arguments);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("tool"), toolName}};
    }

private:
    QString mId;
    QJsonArray mDefs;
};

class MockSdkDrainHost final : public IAiHostBridge
{
public:
    void enqueueBackgroundIo(bool needsRemoteDb, std::function<void()> work) const override
    {
        Q_UNUSED(needsRemoteDb);
        if (!work) return;
        std::lock_guard<std::mutex> lk(mMutex);
        mWorkers.emplace_back([work = std::move(work)]() { work(); });
    }

    void waitBackgroundIoIdle(int timeoutMs) const override
    {
        Q_UNUSED(timeoutMs);
        waitCalled.store(true, std::memory_order_release);
        std::vector<std::thread> toJoin;
        {
            std::lock_guard<std::mutex> lk(mMutex);
            toJoin.swap(mWorkers);
        }
        for (std::thread &t : toJoin) {
            if (t.joinable()) {
                t.join();
            }
        }
    }

    mutable std::atomic_bool waitCalled{false};

private:
    mutable std::mutex mMutex;
    mutable std::vector<std::thread> mWorkers;
};

QJsonObject makeSimpleToolDef(const QString &name)
{
    return QJsonObject{
        {QStringLiteral("name"), name},
        {QStringLiteral("description"), QStringLiteral("Synthetic SDK test tool")},
        {QStringLiteral("inputSchema"), QJsonObject{
             {QStringLiteral("type"), QStringLiteral("object")},
             {QStringLiteral("properties"), QJsonObject{}}
         }}
    };
}

} // namespace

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

        // W8-R1-01/R7: ABI v4 + matching Core/UI build revision contract
        QCOMPARE(AICORE_ABI_VERSION, 4);
        const QString coreRev = QString::fromLatin1(aiCoreBuildRevision()).trimmed();
        QVERIFY(!coreRev.isEmpty());
        QVERIFY(coreRev != QLatin1String("unknown"));
#ifdef AICORE_HAS_UI
        QCOMPARE(aiCoreUiAbiVersion(), aiCoreAbiVersion());
        const QString uiRev = QString::fromLatin1(aiCoreUiBuildRevision()).trimmed();
        QVERIFY(!uiRev.isEmpty());
        QCOMPARE(uiRev, coreRev);
#endif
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

    void testHostRegistryDuplicateProviderAndValidation()
    {
        MockSdkToolProvider pEmpty(QString(), QJsonArray{makeSimpleToolDef(QStringLiteral("empty_id_tool"))});
        MockSdkToolProvider p1(QStringLiteral("sdk_alpha"), QJsonArray{makeSimpleToolDef(QStringLiteral("alpha_unique"))});
        MockSdkToolProvider p1DupCase(QStringLiteral("SDK_ALPHA"), QJsonArray{makeSimpleToolDef(QStringLiteral("alpha_other"))});
        MockSdkToolProvider pConflict(QStringLiteral("sdk_beta"), QJsonArray{
            makeSimpleToolDef(QStringLiteral("alpha_unique")),
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("bad_schema_tool")},
                {QStringLiteral("inputSchema"), QStringLiteral("not-an-object")}
            }
        });

        auto cleanupProviders = qScopeGuard([&]() {
            AiHostRegistry::unregisterToolProvider(&pConflict);
            AiHostRegistry::unregisterToolProvider(&p1DupCase);
            AiHostRegistry::unregisterToolProvider(&p1);
            AiHostRegistry::unregisterToolProvider(&pEmpty);
        });

        QString err;
        QVERIFY(!AiHostRegistry::tryRegisterToolProvider(nullptr, &err));
        QVERIFY(!err.isEmpty());

        QVERIFY(!AiHostRegistry::tryRegisterToolProvider(&pEmpty, &err));
        QVERIFY(err.contains(QStringLiteral("empty")));

        const quint64 gen0 = AiHostRegistry::toolProvidersGeneration();
        QVERIFY2(AiHostRegistry::tryRegisterToolProvider(&p1, &err), qPrintable(err));
        const quint64 gen1 = AiHostRegistry::toolProvidersGeneration();
        QVERIFY(gen1 > gen0);

        // Same pointer & case-insensitive duplicate providerId must be rejected without bumping generation
        QVERIFY(!AiHostRegistry::tryRegisterToolProvider(&p1, &err));
        QVERIFY(!AiHostRegistry::tryRegisterToolProvider(&p1DupCase, &err));
        QVERIFY(err.contains(QStringLiteral("Duplicate")));
        QCOMPARE(AiHostRegistry::toolProvidersGeneration(), gen1);

        QStringList warnings;
        QVERIFY2(AiHostRegistry::validateRegisteredProviders(&warnings),
                 qPrintable(warnings.join(QStringLiteral("; "))));
        QVERIFY(warnings.isEmpty());

        // Second provider with conflicting tool name and invalid inputSchema fails validation
        QVERIFY2(AiHostRegistry::tryRegisterToolProvider(&pConflict, &err), qPrintable(err));
        QVERIFY(!AiHostRegistry::validateRegisteredProviders(&warnings));
        const QString joined = warnings.join(QStringLiteral("\n"));
        QVERIFY2(joined.contains(QStringLiteral("alpha_unique"))
                     && joined.contains(QStringLiteral("sdk_alpha"))
                     && joined.contains(QStringLiteral("sdk_beta")),
                 qPrintable(joined));
        QVERIFY2(joined.contains(QStringLiteral("bad_schema_tool")), qPrintable(joined));
    }

    void testHostScopeGuardLifecycleAndIoDrain()
    {
        QVERIFY(!AiHostRegistry::hasCustomHost());
        MockSdkDrainHost host;
        MockSdkToolProvider provider(QStringLiteral("scoped_dms"), QJsonArray{makeSimpleToolDef(QStringLiteral("scoped_dms_ping"))});
        std::atomic_bool bgFinished{false};

        {
            AiHostScopeGuard guard(&host, {&provider}, 3000);
            QVERIFY(guard.isActive());
            QVERIFY(AiHostRegistry::hasCustomHost());
            QCOMPARE(AiHostRegistry::host(), static_cast<IAiHostBridge *>(&host));
            QVERIFY(AiHostRegistry::globalToolProviders().contains(&provider));

            host.enqueueBackgroundIo(false, [&bgFinished]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
                bgFinished.store(true, std::memory_order_release);
            });
            QVERIFY(!bgFinished.load(std::memory_order_acquire));
        }

        // Guard exit must have unregistered provider, restored default host, and drained background IO
        QVERIFY(host.waitCalled.load(std::memory_order_acquire));
        QVERIFY(bgFinished.load(std::memory_order_acquire));
        QVERIFY(!AiHostRegistry::hasCustomHost());
        QVERIFY(!AiHostRegistry::globalToolProviders().contains(&provider));
    }

    void testHostRegistryMultithreadedStress()
    {
        constexpr int kWriterCount = 4;
        constexpr int kReaderCount = 4;
        constexpr int kIterations = 200;

        // Keep providers & hosts alive across the entire concurrent stress test
        std::vector<std::unique_ptr<MockSdkToolProvider>> providers;
        std::vector<std::unique_ptr<IAiHostBridge>> hosts;
        for (int w = 0; w < kWriterCount; ++w) {
            providers.push_back(std::make_unique<MockSdkToolProvider>(
                QStringLiteral("stress_provider_%1").arg(w),
                QJsonArray{makeSimpleToolDef(QStringLiteral("stress_tool_%1").arg(w))}));
            hosts.push_back(std::make_unique<IAiHostBridge>());
        }

        std::atomic_bool done{false};
        std::atomic_int readSamples{0};
        std::atomic_int writeOps{0};
        std::atomic_bool genMonotonicOk{true};
        std::atomic_bool hostNonNullOk{true};
        std::vector<std::thread> threads;

        for (int r = 0; r < kReaderCount; ++r) {
            threads.emplace_back([&]() {
                quint64 lastGen = 0;
                while (!done.load(std::memory_order_acquire)) {
                    const quint64 g1 = AiHostRegistry::toolProvidersGeneration();
                    if (g1 < lastGen) {
                        genMonotonicOk.store(false, std::memory_order_release);
                    }
                    lastGen = g1;
                    IAiHostBridge *h = AiHostRegistry::host();
                    if (h == nullptr) {
                        hostNonNullOk.store(false, std::memory_order_release);
                    }
                    (void)AiHostRegistry::hasCustomHost();
                    const QList<IAiToolProvider *> list = AiHostRegistry::globalToolProviders();
                    Q_UNUSED(list);
                    QStringList warns;
                    (void)AiHostRegistry::validateRegisteredProviders(&warns);
                    readSamples.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }

        for (int w = 0; w < kWriterCount; ++w) {
            threads.emplace_back([&, w]() {
                for (int i = 0; i < kIterations; ++i) {
                    QString err;
                    (void)AiHostRegistry::tryRegisterToolProvider(providers[w].get(), &err);
                    if (w == 0 && (i % 4 == 0)) {
                        AiHostRegistry::setHost(hosts[i % kWriterCount].get());
                    }
                    std::this_thread::yield();
                    AiHostRegistry::unregisterToolProvider(providers[w].get());
                    if (w == 0 && (i % 4 == 0)) {
                        AiHostRegistry::setHost(nullptr);
                    }
                    writeOps.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }

        for (int idx = kReaderCount; idx < static_cast<int>(threads.size()); ++idx) {
            threads[idx].join();
        }
        done.store(true, std::memory_order_release);
        for (int idx = 0; idx < kReaderCount; ++idx) {
            threads[idx].join();
        }

        AiHostRegistry::setHost(nullptr);
        for (auto &p : providers) {
            AiHostRegistry::unregisterToolProvider(p.get());
        }

        QVERIFY(genMonotonicOk.load(std::memory_order_acquire));
        QVERIFY(hostNonNullOk.load(std::memory_order_acquire));
        QCOMPARE(writeOps.load(), kWriterCount * kIterations);
        QVERIFY(readSamples.load() > 0);
        QVERIFY(!AiHostRegistry::hasCustomHost());
    }
};

QTEST_MAIN(AiSdkIsolationTests)
#include "tst_AiSdkIsolation.moc"
