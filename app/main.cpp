#include "AiStandaloneHostBridge.h"
#include "AiStandaloneMainWindow.h"
#include "AiPrivacyShield.h"

#include <QApplication>
#include <QStringList>
#include <QTimer>

int main(int argc, char *argv[])
{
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
