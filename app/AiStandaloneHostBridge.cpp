#include "AiStandaloneHostBridge.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QHash>
#include <QPalette>
#include <QSettings>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTranslator>

namespace {

/// Russian texts of the toolkit itself: buttons of message boxes, edit menus, file list headers. The release is packed
/// without the translation files of Qt, so the few texts that the user meets live here.
class ToolkitTexts : public QTranslator
{
public:
    using QTranslator::QTranslator;
    bool isEmpty() const override { return false; }
    QString translate(const char *context, const char *source, const char *, int) const override
    {
        if (!context || context[0] != 'Q' || !source || qstrcmp(context, "QShortcut") == 0) return QString();
        static const QHash<QByteArray, QString> kTexts = {
            {"OK", QStringLiteral("ОК")}, {"&OK", QStringLiteral("&ОК")},
            {"Save", QStringLiteral("Сохранить")}, {"Save All", QStringLiteral("Сохранить все")},
            {"Open", QStringLiteral("Открыть")}, {"Close", QStringLiteral("Закрыть")},
            {"&Yes", QStringLiteral("&Да")}, {"Yes to &All", QStringLiteral("Да для &всех")},
            {"&No", QStringLiteral("&Нет")}, {"N&o to All", QStringLiteral("Н&ет для всех")},
            {"Cancel", QStringLiteral("Отмена")}, {"Discard", QStringLiteral("Не сохранять")},
            {"Don't Save", QStringLiteral("Не сохранять")}, {"Apply", QStringLiteral("Применить")},
            {"Reset", QStringLiteral("Сбросить")}, {"Restore Defaults", QStringLiteral("По умолчанию")},
            {"Help", QStringLiteral("Справка")}, {"Abort", QStringLiteral("Прервать")},
            {"Retry", QStringLiteral("Повторить")}, {"Ignore", QStringLiteral("Пропустить")},
            {"Show Details...", QStringLiteral("Подробнее…")}, {"Hide Details...", QStringLiteral("Скрыть подробности")},
            {"&Undo", QStringLiteral("&Отменить")}, {"&Redo", QStringLiteral("&Повторить")},
            {"Cu&t", QStringLiteral("&Вырезать")}, {"&Copy", QStringLiteral("&Копировать")},
            {"&Paste", QStringLiteral("Вст&авить")}, {"Delete", QStringLiteral("Удалить")},
            {"Select All", QStringLiteral("Выделить всё")}, {"&Select All", QStringLiteral("&Выделить всё")},
            {"Copy &Link Location", QStringLiteral("Копировать &адрес ссылки")},
            {"&Step up", QStringLiteral("&Больше")}, {"Step &down", QStringLiteral("&Меньше")},
            {"Name", QStringLiteral("Имя")}, {"Size", QStringLiteral("Размер")},
            {"Type", QStringLiteral("Тип")}, {"Kind", QStringLiteral("Тип")},
            {"Date Modified", QStringLiteral("Изменён")}};
        return kTexts.value(QByteArray::fromRawData(source, qsizetype(qstrlen(source))));
    }
};

} // namespace

AiStandaloneHostBridge::AiStandaloneHostBridge(QObject *parent)
    : QObject(parent)
{
    const AiHostAppIdentity id = appIdentity();
    QSettings st(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);
    mThemeMode = qBound(0, st.value(QStringLiteral("ui/theme_mode"), 0).toInt(), 2);
}

AiStandaloneHostBridge &AiStandaloneHostBridge::instance()
{
    static AiStandaloneHostBridge sInstance;
    return sInstance;
}

void AiStandaloneHostBridge::install()
{
    auto &inst = instance();
    AiHostRegistry::setHost(&inst);
    if (auto *app = QCoreApplication::instance(); app && !app->property("aiToolkitTexts").toBool()) {
        app->setProperty("aiToolkitTexts", true);
        app->installTranslator(new ToolkitTexts(app));
    }
    inst.applyApplicationPalette();
}

AiHostAppIdentity AiStandaloneHostBridge::appIdentity() const
{
    AiHostAppIdentity id;
    id.settingsOrg = QStringLiteral("AiCore");
    id.settingsApp = QStringLiteral("AiAssistant");
    id.displayName = QStringLiteral("AiEngineer (AiCore)");
    id.pipePrefix = QStringLiteral("aicore-ai");
    id.tempSubdir = QStringLiteral("aicore_ai");
    id.dpapiEntropy = QByteArrayLiteral("AiCore.Secrets.v1");
    id.dpapiDescription = QStringLiteral("AiCore Secret");
    id.gpoRegistryPath = QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Policies\\AiCore\\AiAssistant");
    id.gpoDisplayPath = QStringLiteral("HKLM\\SOFTWARE\\Policies\\AiCore\\AiAssistant");
    id.configExportSchema = QStringLiteral("aicore_ai_config_v1");
    id.configExportDefaultFile = QStringLiteral("aicore_ai_config.json");
    id.httpUserAgent = QStringLiteral("AiEngineer-AiCore/1.0");
    id.httpReferer = QStringLiteral("https://aicore.local");
    id.httpTitle = QStringLiteral("AiEngineer (AiCore)");
    id.bridgeWritesEnvVar = QStringLiteral("AICORE_AI_BRIDGE_ALLOW_WRITES");
    id.productName = QStringLiteral("AiEngineer");
    id.storageLabelNom = QStringLiteral("Проект");
    id.storageLabelLoc = QStringLiteral("в рабочей папке");
    id.storageLabelAcc = QStringLiteral("в рабочую папку");
    id.storageLabelGen = QStringLiteral("рабочей папки");
    id.hostExecutableName = QStringLiteral("AiEngineer.exe");
    id.appDataSubdir = QStringLiteral("AiEngineer_AI");
    return id;
}

bool AiStandaloneHostBridge::isEffectiveDarkTheme() const
{
    if (mThemeMode == DarkTheme) return true;
    if (mThemeMode == LightTheme) return false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark;
#else
    return QGuiApplication::palette().color(QPalette::Window).lightness() < 128;
#endif
}

void AiStandaloneHostBridge::setThemeMode(int mode)
{
    const int clamped = qBound(0, mode, 2);
    if (clamped == mThemeMode) return;
    mThemeMode = clamped;

    const AiHostAppIdentity id = appIdentity();
    QSettings st(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);
    st.setValue(QStringLiteral("ui/theme_mode"), mThemeMode);

    applyApplicationPalette();
    emit themeChanged();
}

void AiStandaloneHostBridge::connectThemeChanged(QObject *receiver, std::function<void()> callback) const
{
    if (!receiver || !callback) return;
    QObject::connect(this, &AiStandaloneHostBridge::themeChanged, receiver, [cb = std::move(callback)]() {
        cb();
    });
}

void AiStandaloneHostBridge::applyApplicationPalette()
{
    auto *app = qobject_cast<QApplication *>(QCoreApplication::instance());
    if (!app) return;

    if (mThemeMode == SystemTheme) {
        if (QStyle *fusion = QStyleFactory::create(QStringLiteral("Fusion"))) {
            app->setStyle(fusion);
        }
        app->setPalette(app->style()->standardPalette());
        return;
    }

    if (QStyle *fusion = QStyleFactory::create(QStringLiteral("Fusion"))) {
        app->setStyle(fusion);
    }

    QPalette pal;
    if (mThemeMode == DarkTheme) {
        pal.setColor(QPalette::Window, QColor(0x18, 0x1c, 0x24));
        pal.setColor(QPalette::WindowText, QColor(0xe5, 0xe7, 0xeb));
        pal.setColor(QPalette::Base, QColor(0x11, 0x15, 0x1c));
        pal.setColor(QPalette::AlternateBase, QColor(0x1e, 0x24, 0x30));
        pal.setColor(QPalette::ToolTipBase, QColor(0x1f, 0x29, 0x37));
        pal.setColor(QPalette::ToolTipText, QColor(0xf3, 0xf4, 0xf6));
        pal.setColor(QPalette::Text, QColor(0xe5, 0xe7, 0xeb));
        pal.setColor(QPalette::Button, QColor(0x23, 0x2a, 0x37));
        pal.setColor(QPalette::ButtonText, QColor(0xe5, 0xe7, 0xeb));
        pal.setColor(QPalette::BrightText, Qt::white);
        pal.setColor(QPalette::Link, QColor(0x60, 0xa5, 0xfa));
        pal.setColor(QPalette::Highlight, QColor(0x25, 0x63, 0xeb));
        pal.setColor(QPalette::HighlightedText, Qt::white);
        pal.setColor(QPalette::PlaceholderText, QColor(0x88, 0x92, 0xa4));
        pal.setColor(QPalette::Mid, QColor(0x33, 0x3d, 0x4f));
    } else {
        pal.setColor(QPalette::Window, QColor(0xf8, 0xfa, 0xfc));
        pal.setColor(QPalette::WindowText, QColor(0x11, 0x18, 0x27));
        pal.setColor(QPalette::Base, Qt::white);
        pal.setColor(QPalette::AlternateBase, QColor(0xf1, 0xf5, 0xf9));
        pal.setColor(QPalette::ToolTipBase, Qt::white);
        pal.setColor(QPalette::ToolTipText, QColor(0x11, 0x18, 0x27));
        pal.setColor(QPalette::Text, QColor(0x11, 0x18, 0x27));
        pal.setColor(QPalette::Button, QColor(0xf1, 0xf5, 0xf9));
        pal.setColor(QPalette::ButtonText, QColor(0x11, 0x18, 0x27));
        pal.setColor(QPalette::BrightText, Qt::red);
        pal.setColor(QPalette::Link, QColor(0x25, 0x63, 0xeb));
        pal.setColor(QPalette::Highlight, QColor(0x25, 0x63, 0xeb));
        pal.setColor(QPalette::HighlightedText, Qt::white);
        pal.setColor(QPalette::PlaceholderText, QColor(0x6b, 0x72, 0x80));
        pal.setColor(QPalette::Mid, QColor(0xcb, 0xd5, 0xe1));
    }
    app->setPalette(pal);
}
