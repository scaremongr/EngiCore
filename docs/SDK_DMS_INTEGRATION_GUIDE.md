# AiCore SDK: встраивание в систему документооборота

Руководство для разработчиков PDM, СЭД и других приложений на C++20 и Qt 6. После подключения ваши пользователи получают инженерный чат внутри вашего приложения. ИИ читает карточки и чертежи из вашего архива, готовит правки, а записывает их только после утверждения человеком.

Исходники AiCore для этого не нужны: достаточно готового архива SDK. Версия SDK — 1.0.0, версия ABI — 1.

**Содержание:** [1. Состав SDK](#1-состав-sdk) · [2. Получение и проверка](#2-получение-и-проверка-sha-256) · [3. Подключение к сборке](#3-подключение-к-сборке) · [4. Запуск и завершение](#4-запуск-и-завершение) · [5. Мост к архиву](#5-мост-к-архиву-iaihostbridge) · [6. Свои инструменты](#6-свои-инструменты-iaitoolprovider) · [7. Корпоративная политика](#7-корпоративная-политика) · [8. Проверка перед выпуском](#8-проверка-перед-выпуском) · [9. Частые ошибки](#9-частые-ошибки)

## 1. Состав SDK

На каждую конфигурацию выпускается отдельный архив:

- `AiCoreSDK-1.0.0-win64-msvc2022-qt6.10.1-release.zip`
- `AiCoreSDK-1.0.0-win64-msvc2022-qt6.10.1-debug.zip`

```text
AiCoreSDK-1.0.0/
├── include/AiCore/           заголовки ядра
├── include/AiCoreUi/         заголовки виджетов чата
├── bin/release/              AiCore.dll, AiCoreUi.dll
│   └── AiDwgCore/            отдельный процесс для DWG/DXF (.NET Framework 4.8)
├── lib/release/              AiCore.lib, AiCoreUi.lib и .pdb
├── aicore_sdk.pri            подключение для qmake
├── cmake/                    AiCoreConfig.cmake, AiCoreConfigVersion.cmake
└── sdk_manifest.json         список файлов с SHA-256
```

В отладочном архиве вместо `release` стоит `debug`.

| Требование | Значение |
|---|---|
| Компилятор | MSVC 2022 x64, C++20 |
| Qt | 6.10.1 MSVC x64: Core, Gui, Network, Sql, Xml, Pdf; для чата ещё Widgets |
| На машине пользователя | .NET Framework 4.8 (для `AiDwgCore`) |

Библиотеки Qt в архив не входят, их поставляет ваше приложение. Собирайте его той же версией Qt и той же конфигурацией: смешивать Debug и Release в MSVC нельзя.

`AiCoreUi.dll` нужна только для чата. Серверу или консольной утилите достаточно `AiCore.dll`.

## 2. Получение и проверка SHA-256

Скрипт [`tools/fetch_aicore_sdk.ps1`](../tools/fetch_aicore_sdk.ps1) скачивает архив, сверяет контрольную сумму, распаковывает и при необходимости копирует файлы к вашему приложению. Скопируйте его в свой репозиторий: в архив SDK он не входит.

Зафиксируйте версию в файле `aicore-sdk.json`:

```json
{
  "version": "1.0.0",
  "configs": {
    "release": {
      "url": "https://github.com/scaremongr/EngiCore/releases/download/v1.0.0/AiCoreSDK-1.0.0-win64-msvc2022-qt6.10.1-release.zip",
      "sha256": "<значение из SHA256SUMS.txt>"
    },
    "debug": {
      "url": "https://github.com/scaremongr/EngiCore/releases/download/v1.0.0/AiCoreSDK-1.0.0-win64-msvc2022-qt6.10.1-debug.zip",
      "sha256": "<значение из SHA256SUMS.txt>"
    }
  }
}
```

Суммы опубликованы в `SHA256SUMS.txt` рядом с архивами. **Не оставляйте `sha256` пустым:** скрипт тогда распакует архив без проверки. В `url` можно указать и локальный путь, сетевую папку или FTP.

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\fetch_aicore_sdk.ps1 `
    -Config Release -ManifestPath .\aicore-sdk.json `
    -DestRoot .\third_party\AiCoreSDK -DeployBinDir .\bin\Release
```

| Параметр | Назначение |
|---|---|
| `-Config` | `Release` (по умолчанию) или `Debug` |
| `-ManifestPath` | Файл с версией, по умолчанию `aicore-sdk.json` |
| `-DestRoot` | Куда распаковать. SDK окажется в подпапке с номером версии |
| `-DeployBinDir` | Куда скопировать DLL и `AiDwgCore` |
| `-DeployLibDir`, `-DeploySymbolsDir` | Куда скопировать `.lib` и `.pdb` |
| `-Force` | Скачать заново, даже если версия уже распакована |

- Повторный запуск берёт распакованную версию и сумму заново не считает. Если есть сомнения в файлах, добавьте `-Force`.
- `-Force` удаляет всю папку версии. Если там лежали обе конфигурации, вторую придётся скачать повторно.
- Переменная окружения `AICORE_SDK_DIR` отключает скачивание: скрипт возьмёт SDK из указанной папки.

## 3. Подключение к сборке

### qmake

```qmake
AICORE_SDK_DIR = $$PWD/third_party/AiCoreSDK/1.0.0
include($$AICORE_SDK_DIR/aicore_sdk.pri)
```

Файл сам добавляет модули Qt, пути к заголовкам и библиотеки нужной конфигурации. Чтобы собрать приложение без виджетов, до `include` задайте `AICORE_NO_UI = 1`.

Если вы переключаетесь между готовым SDK и исходниками AiCore, подключайте `ai_core_use.pri` из репозитория AiCore. При заданной `AICORE_SDK_DIR` он использует SDK, иначе собирает исходники.

### CMake

```cmake
list(APPEND CMAKE_PREFIX_PATH "${CMAKE_SOURCE_DIR}/third_party/AiCoreSDK/1.0.0")
find_package(AiCore CONFIG REQUIRED)

target_link_libraries(MyDms PRIVATE AiCore::Core)

if(TARGET AiCore::Ui)          # есть, если найден Qt6::Widgets
    target_link_libraries(MyDms PRIVATE AiCore::Ui)
endif()

if(MSVC)
    target_compile_options(MyDms PRIVATE /Zc:__cplusplus /utf-8)
endif()
```

Для CMake распаковывайте Release и Debug в разные папки, задав каждой свой `-DestRoot`. Файл `AiCoreConfig.cmake` в раздельном архиве знает только свою конфигурацию, и второй архив перезапишет первый. На qmake это не влияет.

### Что положить рядом с приложением

Скопируйте содержимое `bin/release` в папку с вашим `.exe`: обе DLL и папку `AiDwgCore` целиком. Библиотеки Qt добавит `windeployqt`.

## 4. Запуск и завершение

Порядок важен:

1. Проверить ABI.
2. Вызвать `AiCoreSdk::initialize`.
3. Создать мост и поставщик инструментов.
4. Подключить их через `AiHostScopeGuard`.
5. Создать `AiAgentService` и чат.

Завершение идёт в обратном порядке. Если объявить объекты в этой последовательности, C++ разрушит их правильно сам.

Классы `CorpArchive`, `CorpDmsBridge` и `CorpDmsToolProvider` в примере — ваши. Два последних разобраны в разделах 5 и 6.

```cpp
// main.cpp
#include "AiAgentService.h"
#include "AiChatDockWidget.h"
#include "AiCoreSdk.h"
#include "AiCore_global.h"
#include "AiHostBridge.h"

#include <QApplication>
#include <QDir>
#include <QMainWindow>
#include <QMessageBox>
#include <QStandardPaths>

int runDmsApplication(QApplication &app, CorpArchive &archive)
{
    QString err;

    // 1. Заголовки и DLL должны быть от одной версии SDK.
    if (!aiCoreVerifyHostAbi(AICORE_ABI_VERSION, &err)) {
        QMessageBox::critical(nullptr, QStringLiteral("AiCore"), err);
        return 1;
    }

    // 2. Пути SDK. Эти папки принадлежат вашему приложению.
    AiSdkInitConfig cfg;
    cfg.sdkRootDir = QCoreApplication::applicationDirPath();
    cfg.tempRootDir = QDir::temp().filePath(QStringLiteral("CorpDms/ai"));
    cfg.appDataRootDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(cfg.tempRootDir);
    QDir().mkpath(cfg.appDataRootDir);
    if (!AiCoreSdk::initialize(cfg, &err)) {
        QMessageBox::critical(nullptr, QStringLiteral("AiCore"), err);
        return 2;
    }
    if (AiCoreSdk::resolvedDwgCoreExecutable().isEmpty()) {
        qWarning("AiDwgCore not found: DWG tools will be unavailable");
    }

    int exitCode = 0;
    {
        // 3. Мост и инструменты должны жить дольше, чем guard.
        CorpDmsBridge bridge(archive);
        CorpDmsToolProvider tools(archive);

        // 4. Подключение. Деструктор guard всё отключит.
        AiHostScopeGuard guard(&bridge, {&tools});
        QStringList problems;
        if (!AiHostRegistry::validateRegisteredProviders(&problems)) {
            qWarning("AiCore providers: %s", qPrintable(problems.join(QStringLiteral("; "))));
        }

        // 5. Сервис и чат. Они разрушаются раньше guard.
        AiAgentService service;
        QMainWindow window;
        auto *chat = new AiChatDockWidget(&service, nullptr, &window);
        window.addDockWidget(Qt::RightDockWidgetArea, chat);
        chat->attachDocuments({{101, QStringLiteral("АР-01 План 1-го этажа")}}, false);
        window.show();

        exitCode = app.exec();
    }

    // 6. Возвращает переменные окружения и пути в исходное состояние.
    AiCoreSdk::reset();
    return exitCode;
}
```

- **`initialize` не требует `AiDwgCore`.** Он вернёт `true`, даже если исполняемый файл не найден, поэтому проверяйте `resolvedDwgCoreExecutable()`. Точный путь можно задать в `cfg.dwgCoreExecutablePath`.
- **Реестр не владеет вашими объектами.** `AiHostScopeGuard` хранит только указатели и ничего не удаляет.
- **Порядок отключения в guard:** инструменты, затем мост, затем ожидание фоновых операций, по умолчанию до 5 секунд. Срок задаёт третий аргумент конструктора.
- **Диагностика:** `AiCoreSdk::probeRuntimeCapabilities()` возвращает JSON с найденными путями и возможностями. Приложите его к обращению в поддержку.

Полезные методы `AiChatDockWidget`:

| Метод | Что делает |
|---|---|
| `attachDocuments(docs, startReview)` | Прикладывает документы архива. С `startReview = true` сразу начинает проверку |
| `attachLocalFiles`, `attachLocalFolders` | Прикладывает файлы и папки с диска |
| `openSettings` | Открывает настройки моделей |

## 5. Мост к архиву: `IAiHostBridge`

Мост отвечает на вопросы ядра о вашем архиве. Все методы виртуальные и имеют безопасную реализацию по умолчанию, поэтому начните с чтения и добавляйте остальное постепенно.

| Этап | Методы | Что получает пользователь |
|---|---|---|
| 1. Чтение | `appIdentity`, `isHostReady`, `getDocumentInfo`, `downloadDocumentFile` | ИИ видит карточку и содержимое документа |
| 2. Чертежи | `prepareCachedDrawing`, `resolveDrawingXrefs`, `resolveDrawingCompanionFiles` | DWG открывается с внешними ссылками, шрифтами и стилями печати |
| 3. Навигация | `getProjectInfo`, `listProjectsSummary`, `listProjectDrawings`, методы дерева | ИИ ориентируется в проекте и находит раздел для нового документа |
| 4. Запись | `uploadDocument`, `createDocumentVersion`, `updateCurrentDocumentFile` | После утверждения в архиве появляются новые документы и версии |
| 5. Управление | `loadEnterpriseAdminPolicy`, `buildDlpEntityCatalog`, `hostSystemPromptAddendum`, `buildHostPlanDiffRows` | Политика компании, маскирование, правила работы, понятные карточки изменений |

Ниже полный пример. `CorpArchive` обозначает ваш слой доступа к архиву, замените его своим.

```cpp
// CorpArchive.h — ваш слой доступа к данным
#include <QHash>
#include <QString>
#include <QStringList>

struct CorpCard {
    int id = 0;
    int projectId = 0;
    QString code;
    QString title;
    QString status;
    int version = 1;
    bool userCanRead = true;
    QString cachedFile;               // локальная копия, которой владеет ваш кэш
    QHash<QString, QString> xrefs;    // имя ссылки в DWG -> локальный файл
    QString supportDir;               // папка с SHX, CTB и растрами
};

class CorpArchive
{
public:
    virtual ~CorpArchive() = default;
    virtual bool isOnline() const = 0;
    virtual bool card(int id, CorpCard &out) const = 0;
    virtual int addVersion(int id, const QString &file, const QString &comment, QString &err) = 0;
    virtual int addDocument(int projectId, const QString &file, const QString &operationKey, QString &err) = 0;
    virtual bool setStatus(int id, const QString &status, QString &err) = 0;
};
```

```cpp
// CorpDmsBridge.h
#include "AiHostBridge.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

class CorpDmsBridge final : public IAiHostBridge
{
public:
    explicit CorpDmsBridge(CorpArchive &archive) : m_archive(archive) {}

    // ── Этап 1. Чтение ──────────────────────────────────────────────
    AiHostAppIdentity appIdentity() const override
    {
        AiHostAppIdentity id;
        id.settingsOrg = QStringLiteral("CorpSoft");
        id.settingsApp = QStringLiteral("CorpDmsAi");
        id.displayName = QStringLiteral("ИИ-помощник Corp DMS");
        id.productName = QStringLiteral("CorpDms");
        id.pipePrefix = QStringLiteral("corpdms-ai");
        id.tempSubdir = QStringLiteral("corpdms_ai");
        id.appDataSubdir = QStringLiteral("CorpDmsAi");
        return id;
    }

    bool isHostReady() const override { return m_archive.isOnline(); }

    bool getDocumentInfo(int docId, AiHostDocumentInfo &out) const override
    {
        CorpCard c;
        if (!m_archive.card(docId, c)) return false;      // документа нет
        out = AiHostDocumentInfo{};
        out.id = c.id;
        out.projectId = c.projectId;
        out.code = c.code;
        out.name = c.title;
        out.displayTitle = c.code + QStringLiteral(" — ") + c.title;
        out.extension = QFileInfo(c.cachedFile).suffix().toLower();
        out.versionInt = QString::number(c.version);
        out.isCadDrawing = out.extension == QLatin1String("dwg");
        out.canLoad = c.userCanRead;                      // документ есть, но прав нет
        return true;
    }

    bool downloadDocumentFile(int docId, const QString &destPath, QString *errOut) const override
    {
        CorpCard c;
        if (!m_archive.card(docId, c) || !c.userCanRead) {
            if (errOut) *errOut = QStringLiteral("Документ #%1 недоступен").arg(docId);
            return false;
        }
        QDir().mkpath(QFileInfo(destPath).absolutePath());
        QFile::remove(destPath);
        if (!QFile::copy(c.cachedFile, destPath)) {
            if (errOut) *errOut = QStringLiteral("Не удалось скопировать файл в %1").arg(destPath);
            return false;
        }
        return true;
    }

    // ── Этап 2. Чертежи ─────────────────────────────────────────────
    bool prepareCachedDrawing(int docId, QString &outPath, quint64 *outDwgId,
                              bool *outNeedsCleanup, QString *errOut) const override
    {
        CorpCard c;
        if (!m_archive.card(docId, c) || !c.userCanRead || !QFileInfo::exists(c.cachedFile)) {
            if (errOut) *errOut = QStringLiteral("Чертёж #%1 недоступен").arg(docId);
            return false;
        }
        outPath = c.cachedFile;
        if (outDwgId) *outDwgId = static_cast<quint64>(docId);
        if (outNeedsCleanup) *outNeedsCleanup = false;    // файл из вашего кэша, удалять нельзя
        return true;
    }

    void resolveDrawingXrefs(int hostDocId, QJsonObject &xrefMapOut, QJsonArray &xrefMetaOut,
                             QStringList *, quint64) const override
    {
        CorpCard c;
        if (!m_archive.card(hostDocId, c)) return;
        for (auto it = c.xrefs.cbegin(); it != c.xrefs.cend(); ++it) {
            xrefMapOut.insert(it.key(), it.value());
            xrefMetaOut.append(QJsonObject{{QStringLiteral("xref_name"), it.key()},
                                           {QStringLiteral("path"), it.value()}});
        }
    }

    void resolveDrawingCompanionFiles(int hostDocId, QString &supportDirOut, QJsonArray &filesMetaOut,
                                      QStringList *, quint64) const override
    {
        CorpCard c;
        if (!m_archive.card(hostDocId, c) || c.supportDir.isEmpty()) return;
        supportDirOut = c.supportDir;
        const QStringList files = QDir(c.supportDir).entryList(QDir::Files);
        for (const QString &name : files) {
            filesMetaOut.append(QJsonObject{{QStringLiteral("file_name"), name}});
        }
    }

    // ── Этап 4. Запись ──────────────────────────────────────────────
    QJsonObject createDocumentVersion(int docId, const QString &localFilePath,
                                      const QString &, const QString &,
                                      const QString &comment, int) const override
    {
        QString err;
        const int version = m_archive.addVersion(docId, localFilePath, comment, err);
        if (version <= 0) return failure(err);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("uploaded"), true},
                           {QStringLiteral("plot_id"), docId},
                           {QStringLiteral("version_int"), QString::number(version)}};
    }

    QJsonObject uploadDocument(const QString &localFilePath, const QJsonObject &args) const override
    {
        QString err;
        const int id = m_archive.addDocument(args.value(QStringLiteral("project_id")).toInt(), localFilePath,
                                             args.value(QStringLiteral("idempotency_key")).toString(), err);
        if (id <= 0) return failure(err);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("uploaded"), true},
                           {QStringLiteral("plot_id"), id}};
    }

    // ── Этап 5. Управление ──────────────────────────────────────────
    QString hostSystemPromptAddendum() const override
    {
        return QStringLiteral(
            "Документы архива Corp DMS обозначай шифром и номером карточки. "
            "Выпущенный документ меняй только новой версией с комментарием.");
    }

    QJsonObject loadEnterpriseAdminPolicy() const override
    {
        return QJsonObject{
            {QStringLiteral("allowed_policy"), 1},            // локальные и российские модели
            {QStringLiteral("dlp_masking_scope"), 2},         // маскировать для всех внешних
            {QStringLiteral("allow_autonomous_mode"), false},
            {QStringLiteral("force_audit_log"), true}
        };
    }

    bool buildHostPlanDiffRows(const QString &toolName, const QJsonObject &args,
                               QList<AiHostDiffRow> &rowsOut) const override
    {
        if (toolName != QLatin1String("corp_set_card_status")) return false;
        const int id = args.value(QStringLiteral("plot_id")).toInt();
        CorpCard c;
        if (!m_archive.card(id, c)) return false;
        AiHostDiffRow row;
        row.kind = AiHostDiffRow::Kind::Changed;
        row.field = QStringLiteral("%1: статус").arg(c.code);
        row.oldValue = c.status;
        row.newValue = args.value(QStringLiteral("status")).toString();
        rowsOut.append(row);
        return true;
    }

private:
    static QJsonObject failure(const QString &err)
    {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("uploaded"), false},
                           {QStringLiteral("error"), err},
                           {QStringLiteral("upload_error"), err}};
    }

    CorpArchive &m_archive;
};
```

### Правила, которые легко пропустить

**Доступ.** Если документа нет, верните `false`. Если он есть, но у пользователя нет прав, верните `true` и `canLoad = false`. Ядро показывает эти случаи по-разному. Права проверяйте на своей стороне в каждом методе.

**Внешние ссылки.** Ключ в `xrefMapOut` — имя ссылки, как оно записано в DWG, значение — полный путь к локальному файлу.

**Временные файлы.** Держите связанные чертежи и файлы поддержки в своём кэше. Списки для очистки ядро передаёт не всегда: при некоторых вызовах указатель равен `nullptr`.

**Поток.** Файлы поддержки ядро запрашивает только из главного потока. Подготовьте их заранее, чтобы не задерживать интерфейс.

**Ответ на запись.** Возвращайте сразу и `ok`, и `uploaded`. Разные части ядра смотрят на разные поля.

**Повторная отправка.** При публикации нового документа через `AiHostRevisionCoordinator` в `args` приходит `idempotency_key`. Сохраните его вместе с документом: повтор с тем же ключом должен вернуть уже созданную запись. В `createDocumentVersion` ключ не передаётся, поэтому повтор после перезапуска приложения отслеживайте сами, например по SHA-256 файла.

### Публикация с защитой от чужих правок

Пока ИИ готовил результат, исходный документ могли изменить. `AiHostRevisionCoordinator::publishWithVersionGuard` перед записью сверяет версии и SHA-256 исходников:

```cpp
// PublishExample.cpp
#include "AiHostRevisionCoordinator.h"

AiHostPublishResult publishReviewed(const CorpDmsBridge &bridge, int docId, const QString &file,
                                    const QList<AiHostSourceGuard> &sources,
                                    QHash<QString, QJsonObject> &publishedKeys)
{
    AiHostPublishRequest req;
    req.targetDocId = docId;                 // 0 — создать новый документ
    req.localArtifactPath = file;
    req.idempotencyKey = QStringLiteral("doc-%1-%2").arg(docId).arg(QFileInfo(file).fileName());
    req.comment = QStringLiteral("Подготовлено ИИ, проверено инженером");
    req.expectedSourceGuards = sources;      // версии, на которых основан результат
    return AiHostRevisionCoordinator::publishWithVersionGuard(bridge, req, publishedKeys);
}
```

| Поле результата | Значение |
|---|---|
| `ok` | Документ записан |
| `rejectedStale` | Исходник изменился. Записи не было, причины — в `versionConflicts` |
| `deduplicatedReplay` | Этот ключ уже публиковали. Второй записи не будет |
| `blockedByPolicy` | Включён локальный пилотный профиль, запись в архив запрещена |

Подробнее о контракте: [HOST_INTEGRATION_C01.md](HOST_INTEGRATION_C01.md).

## 6. Свои инструменты: `IAiToolProvider`

Мост отвечает на запросы ядра. Инструменты дают модели новые действия: найти карточку, сменить статус, запустить согласование.

```cpp
// CorpDmsToolProvider.h
#include "AiAgentService.h"
#include "AiHostBridge.h"

class CorpDmsToolProvider final : public IAiToolProvider
{
public:
    explicit CorpDmsToolProvider(CorpArchive &archive) : m_archive(archive) {}

    QString providerId() const override { return QStringLiteral("corp_dms"); }

    QJsonArray toolDefinitions() const override
    {
        const QJsonObject integer{{QStringLiteral("type"), QStringLiteral("integer")}};
        const QJsonObject string{{QStringLiteral("type"), QStringLiteral("string")}};
        return QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("corp_get_card")},
                {QStringLiteral("description"), QStringLiteral("Читает карточку документа Corp DMS.")},
                {QStringLiteral("readOnly"), true},
                {QStringLiteral("category"), QStringLiteral("corp_archive")},
                {QStringLiteral("inputSchema"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), QJsonObject{{QStringLiteral("plot_id"), integer}}},
                    {QStringLiteral("required"), QJsonArray{QStringLiteral("plot_id")}}}}},
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("corp_set_card_status")},
                {QStringLiteral("description"), QStringLiteral("Меняет статус карточки документа Corp DMS.")},
                {QStringLiteral("readOnly"), false},
                {QStringLiteral("category"), QStringLiteral("corp_archive")},
                {QStringLiteral("inputSchema"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), QJsonObject{{QStringLiteral("plot_id"), integer},
                                                               {QStringLiteral("status"), string}}},
                    {QStringLiteral("required"), QJsonArray{QStringLiteral("plot_id"),
                                                            QStringLiteral("status")}}}}}
        };
    }

    QHash<QString, QSet<QString>> toolGroups() const override
    {
        return {{QStringLiteral("corp_archive"),
                 {QStringLiteral("corp_get_card"), QStringLiteral("corp_set_card_status")}}};
    }

    QStringList extraToolGroupOrder() const override { return {QStringLiteral("corp_archive")}; }

    QHash<QString, QString> toolGroupDescriptions() const override
    {
        return {{QStringLiteral("corp_archive"), QStringLiteral("Карточки и статусы документов Corp DMS")}};
    }

    QSet<QString> detectToolGroups(const QString &userMessageLower, const QStringList &) const override
    {
        if (userMessageLower.contains(QStringLiteral("карточк"))
            || userMessageLower.contains(QStringLiteral("статус"))) {
            return {QStringLiteral("corp_archive")};
        }
        return {};
    }

    bool handlesTool(const QString &toolName) const override
    {
        return toolName == QLatin1String("corp_get_card")
            || toolName == QLatin1String("corp_set_card_status");
    }

    QJsonObject executeTool(const QString &toolName, const QJsonObject &args) override
    {
        const int id = args.value(QStringLiteral("plot_id")).toInt();
        CorpCard c;
        if (!m_archive.card(id, c) || !c.userCanRead) {
            return error(QStringLiteral("Документ #%1 недоступен").arg(id));
        }
        if (toolName == QLatin1String("corp_get_card")) {
            return AiAgentService::makeOk(QJsonObject{
                {QStringLiteral("plot_id"), c.id},
                {QStringLiteral("code"), c.code},
                {QStringLiteral("title"), c.title},
                {QStringLiteral("status"), c.status},
                {QStringLiteral("version"), c.version}});
        }
        if (toolName == QLatin1String("corp_set_card_status")) {
            QString err;
            const QString status = args.value(QStringLiteral("status")).toString();
            if (!m_archive.setStatus(id, status, err)) return error(err);
            return AiAgentService::makeOk(QJsonObject{{QStringLiteral("plot_id"), id},
                                                      {QStringLiteral("status"), status}});
        }
        return error(QStringLiteral("Неизвестный инструмент: %1").arg(toolName));
    }

private:
    static QJsonObject error(const QString &text)
    {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), text}};
    }

    CorpArchive &m_archive;
};
```

### Утверждение изменений

Поле `readOnly` определяет, когда выполнится инструмент:

| Режим чата | `readOnly: true` | `readOnly: false` |
|---|---|---|
| **📝 План** (`PlanStaging`) | Выполняется | Становится карточкой плана. `executeTool` вызывается только после утверждения |
| **✋ Подтв.** (`AskBeforeWrite`) | Выполняется | Чат спрашивает перед каждым изменением |
| **⚡ Автономно** (`Autonomous`) | Выполняется | Выполняется сразу, если режим разрешён политикой |

**Любой инструмент, который что-то меняет, обязан иметь `readOnly: false`.** Ядро верит этому полю: с ошибочным `true` изменение пройдёт без утверждения.

Если модель за один ход несколько раз изменит одну карточку, в плане останется одна запись с последним значением. Строки «было — стало» берутся из `buildHostPlanDiffRows` вашего моста. Делать собственное окно подтверждения не нужно.

> Карточки плана создаёт чат (`AiChatDockWidget`). Если ваш код сам вызывает `AiAgentService::executeTool` или `executeToolTrusted`, инструмент выполнится сразу. Для таких вызовов подтверждение организуйте сами или передайте контекст `AiToolExecutionContext::makeReadOnly()`: он запрещает любые изменения.

### Группы открываются сами

Модель не видит все инструменты сразу, это экономит контекст. Ваша группа откроется в одном из случаев:

- `detectToolGroups` узнал тему в сообщении пользователя;
- модель выбрала группу по описанию из `toolGroupDescriptions`;
- модель вызвала инструмент из закрытой группы.

Если инструмент нужен почти в каждом разговоре, верните его имя из `coreToolNames()`.

### Параметры приводятся к схеме

До вызова `executeTool` ядро исправляет типичные неточности модели:

| Модель прислала | Вы получите |
|---|---|
| `"doc_id": "77"` | `"plot_id": 77` |
| `"document_id"` или `"id"` | `"plot_id"` |
| `"proj_id"` | `"project_id"` |
| `"true"` для логического поля | `true` |
| `"include_histroy"` вместо `include_history` | Вызова не будет, модель получит подсказку с верным именем |

Поэтому называйте идентификаторы документа и проекта `plot_id` и `project_id` и точно описывайте типы в `inputSchema`. Проверку прав и допустимых значений это не заменяет.

### Долгие операции

`executeTool` работает в вызывающем потоке, обычно в главном. Всё, что занимает заметное время, выносите в фон:

- **Тяжёлая обработка:** `isHeavyBackgroundTool`, `prepareBackgroundTool`, `executeBackgroundTool`, `finalizeBackgroundTool`.
- **Чтение из базы:** `isAsyncDbReadTool`, `prepareAsyncDbToolArgs`, `executeAsyncDbReadTool`. Соединение `QSqlDatabase` открывайте в том же потоке, где его используете.

## 7. Корпоративная политика

`loadEnterpriseAdminPolicy()` возвращает JSON с ограничениями компании. Имена ключей пишутся через подчёркивание. Неизвестные ключи ядро молча пропускает, поэтому опечатка означает, что ограничение не действует.

| Ключ | Значение |
|---|---|
| `allowed_policy` | `0` — любые модели, `1` — локальные и российские, `2` — только локальные |
| `dlp_masking_scope` | `0` — не маскировать, `1` — для зарубежных моделей, `2` — для всех внешних |
| `allow_autonomous_mode` | Разрешить работу без утверждения |
| `allow_mcp_bridge` | Разрешить подключение внешних ИИ-клиентов |
| `allow_scheduled_tasks` | Разрешить задачи по расписанию |
| `allow_user_custom_providers` | Разрешить пользователю добавлять свои модели |
| `read_only_db_mode` | Запретить запись в архив |
| `blocked_project_ids` | Проекты, которые нельзя обрабатывать с ИИ |
| `confidential_project_ids` | Проекты с усиленной защитой |
| `custom_protected_terms` | Слова, которые нужно маскировать всегда |
| `web_search_allowed` | Разрешить поиск в интернете |
| `force_audit_log` | Обязательный журнал действий |
| `daily_request_quota_per_user` | Дневной лимит запросов на пользователя |
| `corporate_profiles` | Готовые подключения к моделям компании |

Подключение к корпоративной модели:

```json
{
  "allowed_policy": 2,
  "allow_user_custom_providers": false,
  "corporate_profiles": [
    {
      "id": "corp-llm",
      "display_name": "Модель компании",
      "provider": 1,
      "base_url": "http://llm.corp.local:8000/v1",
      "model": "corp-model",
      "context_window_tokens": 131072
    }
  ]
}
```

`provider: 1` означает сервер с API, совместимым с OpenAI (LM Studio, vLLM). Полный список — `AiProviderType` в `AiLlmClient.h`. Общий ключ можно передать в поле `api_key`, но он попадёт на компьютер каждого пользователя. Безопаснее выдать личные ключи или закрыть модель корпоративным шлюзом.

Те же ограничения можно раздать групповой политикой Windows. Раздел реестра задаёт `appIdentity().gpoRegistryPath`.

Чтобы маскировать названия организаций и фамилии из архива, реализуйте `buildDlpEntityCatalog`. Рабочий вариант есть в [примере SDK](../examples/sdk_dms_host_sample/MockDmsHost.cpp).

## 8. Проверка перед выпуском

В репозитории есть готовый эмулятор СЭД: [`examples/sdk_dms_host_sample`](../examples/sdk_dms_host_sample/). Он собирается только по архиву SDK и проходит весь путь: ABI, запуск, мост, четыре инструмента, чтение DWG, маскирование, чат и отключение. Соберите его первым: если он работает, SDK и окружение в порядке.

```powershell
qmake SdkDmsHostSample.pro AICORE_SDK_DIR=C:\SDK\AiCoreSDK\1.0.0
nmake release
.\release\SdkDmsHostSample.exe --sdk-root C:\SDK\AiCoreSDK\1.0.0
```

Перед запуском добавьте в `PATH` папки `bin` из Qt и `bin\release` из SDK. Код возврата `0` означает, что все проверки прошли.

> Метод `loadEnterpriseAdminPolicy()` в эмуляторе использует другие имена ключей, и ядро их не применяет. Для своей политики берите ключи из раздела 7.

Затем проверьте своё приложение:

- [ ] `validateRegisteredProviders()` возвращает `true` без замечаний.
- [ ] Документ без прав доступа не открывается ни через мост, ни через инструмент.
- [ ] DWG с внешними ссылками, SHX и CTB выглядит так же, как в вашей системе.
- [ ] В режиме «План» архив не меняется до утверждения.
- [ ] После отклонения плана в архиве нет следов.
- [ ] Повторная публикация не создаёт второй документ.
- [ ] Запрещённая политикой модель действительно недоступна.
- [ ] Приложение закрывается без зависаний, в том числе во время ответа модели.

## 9. Частые ошибки

| Симптом | Причина и решение |
|---|---|
| `aiCoreVerifyHostAbi` возвращает `false` | Заголовки и DLL от разных версий. Обновите SDK целиком и пересоберите приложение |
| Приложение не запускается, не найдена DLL | Рядом нет Qt или `AiCore.dll`. Выполните `windeployqt` и скопируйте `bin\release` |
| Падение при передаче строк или списков | Смешаны Debug и Release либо разные версии Qt |
| CMake находит SDK, но не конфигурацию | Release и Debug распакованы в одну папку. Разнесите их, см. раздел 3 |
| Инструменты DWG недоступны | `resolvedDwgCoreExecutable()` пуст. Проверьте папку `AiDwgCore` и .NET Framework 4.8 |
| Инструмент не появляется у модели | Повтор `providerId()` или имени инструмента. Смотрите вывод `validateRegisteredProviders` |
| Изменение прошло без утверждения | У инструмента указано `readOnly: true` или разрешён автономный режим |
| Ограничение политики не действует | Опечатка в имени ключа. Сверьтесь с разделом 7 |
| Падение при закрытии | Мост или инструменты удалены раньше, чем `AiHostScopeGuard` |

Заголовки с полным контрактом: `AiCoreSdk.h`, `AiHostBridge.h`, `AiHostRevisionCoordinator.h`, `AiAgentService.h`, `AiChatDockWidget.h`.
