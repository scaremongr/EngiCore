#ifndef AISTANDALONEHOSTBRIDGE_H
#define AISTANDALONEHOSTBRIDGE_H

#include "AiHostBridge.h"

#include <QObject>
#include <QString>
#include <functional>

/// Standalone desktop Host Bridge for AiEngineer (zero VProject / DB dependency).
/// Adds live Light / Dark / System theme switching and local workspace path helpers
/// while keeping AiCore in pure standalone mode (hasHostDomainGuide() == false).
class AiStandaloneHostBridge : public QObject, public IAiHostBridge
{
    Q_OBJECT
public:
    enum ThemeMode {
        SystemTheme = 0,
        LightTheme = 1,
        DarkTheme = 2
    };

    static AiStandaloneHostBridge &instance();
    static void install();

    void setThemeMode(int mode);
    int themeMode() const { return mThemeMode; }
    bool isEffectiveDarkTheme() const;

    AiHostAppIdentity appIdentity() const override;
    bool isHostReady() const override { return true; }
    int themeOverride() const override { return mThemeMode; }
    void connectThemeChanged(QObject *receiver, std::function<void()> callback) const override;
    bool hasHostDomainGuide() const override { return false; }

signals:
    void themeChanged();

private:
    explicit AiStandaloneHostBridge(QObject *parent = nullptr);
    void applyApplicationPalette();

    int mThemeMode = SystemTheme;
};

#endif // AISTANDALONEHOSTBRIDGE_H
