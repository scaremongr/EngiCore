#include "AiStandaloneHostBridge.h"
#include "AiStandaloneMainWindow.h"
#include "AiPrivacyShield.h"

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

/// The smoke test opens and closes the window on the machine of the person who builds: it must not save anything
/// into that person's settings. Called before the first QSettings.
bool usePrivateSettings(const QTemporaryDir &dir)
{
    if (!dir.isValid()) return false;
#ifdef Q_OS_WIN
    HKEY root = nullptr;
    const std::wstring file = QDir::toNativeSeparators(dir.filePath(QStringLiteral("settings.dat"))).toStdWString();
    return RegLoadAppKeyW(file.c_str(), &root, KEY_ALL_ACCESS, 0, 0) == ERROR_SUCCESS
        && RegOverridePredefKey(HKEY_CURRENT_USER, root) == ERROR_SUCCESS;
#else
    return qputenv("XDG_CONFIG_HOME", dir.path().toLocal8Bit());
#endif
}

} // namespace

int main(int argc, char *argv[])
{
    QTemporaryDir smokeSettings;
    if (std::any_of(argv + 1, argv + argc, [](const char *a) { return std::strcmp(a, "--smoke-test") == 0; })
        && !usePrivateSettings(smokeSettings)) {
        return 3;
    }
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("AiEngineer"));
    app.setOrganizationName(QStringLiteral("AiCore"));
    app.setApplicationVersion(QStringLiteral("1.0.0"));

    QStringList args = app.arguments().mid(1);
    const bool smokeTest = args.removeAll(QStringLiteral("--smoke-test")) > 0;
    const bool localPilotFlag = args.removeAll(QStringLiteral("--local-pilot")) > 0;
    if (localPilotFlag) {
        AiPrivacyShield::setRuntimeProfile(AiRuntimeProfile::LocalPilot);
    }

    AiStandaloneHostBridge::install();

    AiStandaloneMainWindow win;
    if (!args.isEmpty()) {
        win.openInitialPaths(args);
    }
    win.show();
    if (smokeTest) {
        QTimer::singleShot(350, &win, &QWidget::close);
    }

    return app.exec();
}
