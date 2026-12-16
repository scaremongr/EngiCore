# AiCore — Независимый инженерный AI / CAD / Office / BIM SDK

**AiCore** — самодостаточный набор библиотек на C++/Qt 6 и C#/.NET 4.8 для автоматизации инженерных документов, чертежей, OpenBIM-моделей и AI-агентов. Работает **полностью автономно** (на локальных файлах и JSON/SQLite), без привязки к какой-либо базе проектов или ERP/DMS, и легко встраивается в любые десктопные/серверные системы через тонкий API плагинов (`IAiHostBridge` + `IAiToolProvider`).

---

## Архитектура

```
ai_core/
├── dwg_core/          # AiDwgCore.exe (.NET 4.8, ACadSharp + Jint JS CAD + SkiaSharp/PDF)
├── src/
│   ├── core/          # AiCore.dll (Qt6: Core, Gui, Network, Sql, Xml, Pdf — БЕЗ QtWidgets!)
│   │   ├── AiHostBridge.h/.cpp        — API интеграции с хост-системой и реестр плагинов
│   │   ├── AiAgentService.h/.cpp      — Реестр 52 универсальных инструментов, Loop Breaker, прогрессивная загрузка
│   │   ├── AiWordProEngine.*          — GOST DOCX: сборка, ревью (примечания + Track Changes), правка, слияние
│   │   ├── AiExcelProEngine.*         — Excel Pro: сборка, аудит формул, сводки ВОР/спецификаций
│   │   ├── AiDwgEngine.*              — Гибридное CAD-ядро (AiDwgCore + AutoCAD accoreconsole), рендер, diff, MEP, ВОР
│   │   ├── AiBimEngine.*              — OpenBIM IFC 2x3/4: аудит МГЭ/СП 333, ВОР/экспликация, GlobalId diff
│   │   ├── AiCadOfficeEngine.*        — Универсальное чтение DOCX/XLSX/PDF/OCR, сборка PDF-буклетов
│   │   ├── AiDeliverableEngine.*      — ИУЛ (MD5/CRC32), сборка томов 783/пр, перекрёстный аудит
│   │   ├── AiEngineeringTools.*       — Инженерный калькулятор, аудит ГОСТ/СП, сравнение версий
│   │   ├── AiArchiveIndex.*           — Локальный полнотекстовый индекс SQLite FTS5
│   │   ├── AiLlmClient.*              — OpenAI/OpenRouter/GigaChat/Ollama SSE-клиент + DPAPI-хранилище ключей
│   │   ├── AiPrivacyShield.*          — Обратимый DLP-щит (маскирование реквизитов, ФИО, организаций, терминов)
│   │   ├── AiSchedulerManager.*       — Планировщик задач по расписанию (cron / разовые запуски)
│   │   ├── AiSessionStore.*           — Локальное (JSON) + опциональное хост-хранилище сессий и базы знаний
│   │   └── AiBridgeServer.*           — Локальный Named Pipe мост (MCP)
│   └── ui/            # AiCoreUi.dll (Qt6: Core, Gui, Widgets, Pdf — БЕЗ QtSql!)
│       ├── AiChatDockWidget.*         — Встраиваемая панель ИИ-чата (вкладки, сессии, Plan Mode)
│       ├── AiDrawingMarkupDialog.*    — Интерактивная CAD-студия (тайлы, привязки OSnap, аннотации, облака)
│       ├── AiPlanReviewDialog.*       — Диалог ревью и утверждения плана действий с diff «Было → Стало»
│       ├── AiSettingsDialog.*         — Настройки провайдеров LLM, приватности/DLP и режимов работы
│       ├── AiMarkdownViewer.*         — Просмотрщик Markdown-отчётов и чертежей
│       └── AiSchedulesUi.*            — Менеджер расписаний (cron)
├── app/               # AiEngineer.exe — готовый автономный десктопный фронтенд (Qt6)
│   ├── AiStandaloneMainWindow.*       — Главное окно (чат, настройки, темы, статус-бар, MCP)
│   ├── AiWorkspaceExplorer.*          — Проводник локальной папки с фильтрами и 1-клик действиями
│   ├── AiStandaloneHostBridge.*       — Автономный Host Bridge с живым переключением Светлая/Тёмная тема
│   └── main.cpp                       — Точка входа (поддерживает передачу файлов/папок аргументами CLI)
└── tests/             # Автономный набор QTest (AiCoreTests) — 0 ссылок на хост-систему
```

---

## Автономная сборка

### Вариант 1: CMake (рекомендуется для новых проектов)

```powershell
cmake -S ai_core -B ai_core/build_cmake -DCMAKE_PREFIX_PATH="C:/Qt/6.10.1/msvc2022_64" -DAICORE_BUILD_TESTS=ON
cmake --build ai_core/build_cmake --config Release --parallel
ctest --test-dir ai_core/build_cmake -C Release --output-on-failure
```

Опции CMake:
- `-DAICORE_BUILD_UI=OFF` — сборка только headless-ядра `AiCore` (без `Qt6::Widgets`, подходит для CLI/сервисов).
- `-DAICORE_BUILD_APP=OFF` — без сборки десктопного приложения `AiEngineer.exe`.
- `-DAICORE_BUILD_SHARED=OFF` — статическая сборка (`AICORE_STATIC`).
- `-DAICORE_BUILD_TESTS=OFF` — без сборки тестов.

Запуск автономного фронтенда `AiEngineer.exe`:
```powershell
# Готовый лаунчер (сам находит Qt6, Release/Debug сборку и AiDwgCore.exe;
# поддерживает перетаскивание файлов/папок на .cmd в Проводнике Windows):
ai_core\run_ai_engineer.cmd [опционально_папка_или_файлы...]

# Или напрямую после деплоя Qt:
ai_core/build_cmake/bin/Release/AiEngineer.exe [опционально_папка_или_файлы...]
```
Приложение автоматически подхватывает `AiDwgCore.exe` (рядом в `AiDwgCore/AiDwgCore.exe`, в `dwg_core/bin/x64/{Release,Debug}/` или через переменную `AICORE_DWG_CORE`), хранит настройки и DPAPI-ключи в пространстве `AiCore/AiAssistant`, поддерживает Drag & Drop файлов и папок, проводник по диску с 1-клик проверками DWG/Word/Excel/PDF/IFC и интерактивную CAD-студию разметки.

Подключение в чужом `CMakeLists.txt`:
```cmake
add_subdirectory(path/to/ai_core)
target_link_libraries(my_app PRIVATE AiCore::Core AiCore::Ui)
```

### Вариант 2: qmake

```powershell
qmake ai_core/AiCoreAll.pro -r -spec win32-msvc CONFIG+=release
jom -j 8
```

Подключение в чужом `.pro`:
```qmake
include(path/to/ai_core/ai_core_use.pri)
```

### Сборка чертёжного ядра C# (`AiDwgCore`)

```powershell
msbuild /m ai_core/dwg_core/AiDwgCore.csproj /t:Restore,Build /p:Configuration=Release /p:Platform=x64
```
Опциональный параметр `/p:AiDwgCoreDeployDir="C:\my_app\bin\AiDwgCore\"` автоматически копирует собранный `AiDwgCore.exe` и его зависимости в каталог вашего приложения.

---

## Интеграция с хост-приложением (API расширения)

Без дополнительной настройки `AiCore` работает в автономном режиме (52 универсальных инструмента, локальные файлы и JSON-сессии). Чтобы подключить собственную СУБД, архив документов или доменные инструменты:

```cpp
#include "AiHostBridge.h"
#include "AiAgentService.h"

class MyHostBridge : public IAiHostBridge {
public:
    AiHostAppIdentity appIdentity() const override {
        AiHostAppIdentity id;
        id.settingsOrg = "MyCompany";
        id.settingsApp = "MyCadApp";
        id.displayName = "AI-Инженер (MyCadApp)";
        return id;
    }
    bool downloadDocumentFile(int docId, const QString &destPath, QString *errOut) const override {
        // Выгрузка файла из вашей PDM/DMS
        return myDmsDownload(docId, destPath, errOut);
    }
};

class MyErpToolProvider : public IAiToolProvider {
public:
    QString providerId() const override { return "my_erp"; }
    QJsonArray toolDefinitions() const override { /* JSON-схемы ваших инструментов */ }
    bool handlesTool(const QString &name) const override { return name == "my_erp_query"; }
    QJsonObject executeTool(const QString &name, const QJsonObject &args) override {
        return AiAgentService::makeOk(QJsonObject{{"status", "ok"}});
    }
};

// При запуске приложения (или лениво через registerDefaultHostFactory):
AiHostRegistry::setHost(&myHostBridge);
AiHostRegistry::registerToolProvider(&myErpToolProvider);
```

Пример полной продакшен-интеграции с корпоративной системой документооборота см. в `qt/AiLib/` (`AiVProjectHostBridge` + `AiVProjectToolProvider`).
