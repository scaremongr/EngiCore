#include "AiStandaloneHostBridge.h"
#include "AiStandaloneMainWindow.h"
#include "AiPrivacyShield.h"
#include "AiRuntimeTelemetry.h"

#include <QApplication>
#include <QDir>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

/// Redirect QSettings away from the user's real HKCU / config dir.
/// Must be called before the first QSettings access.
bool usePrivateSettings(const QString &dirPath)
{
    QDir d(dirPath);
    if (!d.exists() && !d.mkpath(QStringLiteral("."))) return false;
#ifdef Q_OS_WIN
    HKEY root = nullptr;
    const std::wstring file = QDir::toNativeSeparators(d.filePath(QStringLiteral("settings.dat"))).toStdWString();
    return RegLoadAppKeyW(file.c_str(), &root, KEY_ALL_ACCESS, 0, 0) == ERROR_SUCCESS
        && RegOverridePredefKey(HKEY_CURRENT_USER, root) == ERROR_SUCCESS;
#else
    return qputenv("XDG_CONFIG_HOME", dirPath.toLocal8Bit());
#endif
}

} // namespace

int main(int argc, char *argv[])
{
    QTemporaryDir smokeSettings;
    const bool wantsSmoke = std::any_of(argv + 1, argv + argc, [](const char *a) { return std::strcmp(a, "--smoke-test") == 0; });
    const bool wantsIsolated = std::any_of(argv + 1, argv + argc, [](const char *a) { return std::strcmp(a, "--isolated-settings") == 0; });
    const QString envSettingsDir = qEnvironmentVariable("AICORE_SETTINGS_DIR").trimmed();
    if (wantsSmoke || wantsIsolated || !envSettingsDir.isEmpty()) {
        const QString targetDir = !envSettingsDir.isEmpty()
            ? envSettingsDir
            : (smokeSettings.isValid() ? smokeSettings.path() : QString());
        if (targetDir.isEmpty() || !usePrivateSettings(targetDir)) {
            return 3;
        }
    }
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("AiEngineer"));
    app.setOrganizationName(QStringLiteral("AiCore"));
    app.setApplicationVersion(QStringLiteral("1.0.0"));

    QStringList args = app.arguments().mid(1);
    const bool smokeTest = args.removeAll(QStringLiteral("--smoke-test")) > 0;
    args.removeAll(QStringLiteral("--isolated-settings"));
    const bool localPilotFlag = args.removeAll(QStringLiteral("--local-pilot")) > 0;
    if (localPilotFlag) {
        AiPrivacyShield::setRuntimeProfile(AiRuntimeProfile::LocalPilot);
    }

    AiRuntimeTelemetry::instance().startGuiWatchdog(40, 400);
    AiStandaloneHostBridge::install();

    AiStandaloneMainWindow win;
    if (!args.isEmpty()) {
        win.openInitialPaths(args);
    }
    win.show();
    if (smokeTest) {
        QTimer::singleShot(350, &win, &QWidget::close);
    }

    const int rc = app.exec();
    AiRuntimeTelemetry::instance().stopGuiWatchdog();
    return rc;
}
