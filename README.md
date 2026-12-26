# EngiCore

[English](README.en.md) · [Скачать](https://github.com/scaremongr/EngiCore/releases) · [Памятка пользователя](docs/USER_QUICKSTART.md) · [Руководство по SDK](docs/SDK_DMS_INTEGRATION_GUIDE.md) · [Что нового в 1.0.0](docs/RELEASE_NOTES_1.0.0.md)

EngiCore — ИИ-помощник инженера, который работает с файлами проекта: чертит и правит DWG/DXF, строит 3D-модели, выполняет расчёты, собирает документы Word, Excel и PDF и сверяет их между собой. AutoCAD, MS Office и Python для этого не нужны.

| Продукт | Для кого | Что это |
|---|---|---|
| **AiEngineer** | инженер, ГИП, нормоконтролёр | настольное приложение для Windows: чат, проводник, предпросмотр, CAD-студия, 3D-просмотр |
| **AiCoreCheck** | BIM/CAD-менеджер, разработчик, ИИ-агент | консольная сверка комплектов и MCP-сервер для Claude Desktop, Cursor, VS Code и других сред |
| **AiCore SDK** | разработчик PDM/DMS | готовые библиотеки C++/Qt 6, которые встраивают чат и инструменты в корпоративную систему |

## Запуск за минуту

1. Скачайте `AiEngineer-<версия>-win64-portable.zip` со страницы [Releases](https://github.com/scaremongr/EngiCore/releases). Если релиз ещё не опубликован, возьмите артефакт `AiEngineer-win64-portable` из последнего успешного запуска [EngiCore Release & Artifacts](https://github.com/scaremongr/EngiCore/actions/workflows/release.yml). Для артефактов нужен вход в GitHub.
2. Распакуйте архив в обычную папку и запустите `AiEngineer.cmd`.
3. Мастер первого запуска проверит движки, найдёт локальные модели и установленные CLI и предложит открыть демо-проект.

Нужна 64-разрядная Windows 10 или 11. Qt, библиотеки Visual C++ и движок DWG уже в архиве.

| Архив | Содержимое |
|---|---|
| `AiEngineer-<версия>-win64-portable.zip` | приложение, CLI, движок DWG, три демо-проекта |
| `AiCoreCheck-<версия>-win64-cli-mcp.zip` | CLI и MCP-сервер без окна |
| `AiCoreCheck-<версия>-linux-x64.tar.gz` | то же для Linux |
| `AiCoreSDK-<версия>-win64-msvc2022-qt6.10.1-release.zip`, `…-debug.zip` | SDK для сборок Release и Debug |

Контрольные суммы архивов лежат в `SHA256SUMS.txt`.

## Что умеет

### Чертежи DWG и DXF

- Чтение, построение и точечная правка чертежей собственным движком `AiDwgCore`.
- Процедурные чертежи через `cad_script`: контуры, массивы, штриховки, размеры, таблицы.
- Привязка к осям и объектам: `@axis:2+125`, `@handle:1A4.end`.
- Сессии правки `DwgEditSession` с контрольными точками, отменой и повтором. Рассчитаны на чертежи от 50 000 объектов.
- Проверка листа: наложения, мелкий текст, обрезанные виды. Проблемные места показываются крупно.

### 3D, OpenBIM и облака точек

- Детали и сборки из примитивов, булевы операции, отверстия, массивы, сопряжения `mates[]`.
- Экспорт в IFC4 и STEP AP214, чтение IFC и STEP встроенным движком.
- Поэтажные планы и вертикальные разрезы DXF из лазерных облаков точек (`.las` 1.2–1.4, `.ply`, `.xyz`, `.pts`) с картой плотности PNG.
- Материалы, масса и центр тяжести. Масса попадает в основную надпись.
- Виды и разрезы из 3D с невидимыми линиями и штриховкой по ЕСКД и ISO.
- Project Twin: единая модель объекта, из которой строятся планы, разрезы и IFC, с контролем устаревших файлов.

### Расчёты

- `AiEngineeringSolver`: выражения с единицами СИ, матрицы, системы линейных уравнений, поиск корней, проверки `assert`.
- Готовые методики: нагрузки и кабели (I_B ≤ I_n ≤ I_z), токи КЗ, воздуховоды, трубопроводы, теплопотери, предварительный подбор конструкций.

### Документы, PDF и сканы

- DOCX и XLSX без MS Office: создание, правка, сравнение версий, живые формулы.
- Таблицы и основные надписи из PDF с сохранением строк и столбцов.
- Redline-Diff двух ревизий PDF, перевод векторных и сканированных PDF (а также растровых сканов PNG/JPG/TIFF) в DXF.
- Сборка томов с титулом, содержанием и сквозной нумерацией.
- Сверка спецификаций между DWG, Excel, Word и PDF.

### Стандарты оформления

Профили `RU_GOST`, `ISO_5457`, `ASME_Y14` и `UNIVERSAL` задают форматы, основную надпись и правила оформления.

## Контроль изменений

- **📝 План (PlanStaging).** Новые файлы и правки готовятся в черновике. Вы видите «Было → Стало» и утверждаете план целиком или отклоняете.
- **✋ Подтв.** Приложение спрашивает перед каждым изменением.
- **⚡ Автономно (Autonomous).** Изменения сохраняются сразу.

Последние изменения файлов откатываются одной кнопкой. Готовый файл сразу виден в панели предпросмотра рядом с диалогом: DWG, PDF и 3D обновляются на месте, область чертежа можно выделить и отправить ИИ.

## Данные и безопасность

- DLP-щит обратимо маскирует организации, людей, реквизиты и ваши термины до отправки модели.
- Политика провайдеров разрешает все модели, только локальные и российские или только локальные.
- `AiEngineer.cmd --local-pilot` запускает сверку без сетевых обращений.
- На Windows ключи API хранятся зашифрованными средствами DPAPI.

## Какие модели подключаются

| Способ | Варианты |
|---|---|
| Облачный API | OpenRouter, OpenAI, Anthropic Claude (включая режим размышлений), Google Gemini, DeepSeek, GigaChat, YandexGPT, любой OpenAI-совместимый шлюз |
| Локально | Ollama, vLLM, LM Studio |
| По подписке через CLI | Claude Code, OpenAI Codex, Gemini CLI, с передачей изображений |
| Из внешней среды | любой MCP-клиент через `AiCoreCheck --mcp` |

### MCP

```powershell
.\AiCoreCheck.cmd --mcp --workspace "C:\Projects\Workshop" --mode plan
```

Режимы: `readonly` (по умолчанию), `plan` и `autonomous`. Чтение и запись ограничены указанными папками. Настройки для Claude Desktop, Cursor и VS Code приведены в [памятке](docs/USER_QUICKSTART.md#5-подключение-к-claude-desktop-cursor-и-vs-code).

## Демо-проекты

| Папка | О чём |
|---|---|
| [house_2f_pilot](examples/house_2f_pilot/README.md) | двухэтажный дом: АР, КР, инженерные сети, IFC4, ВОР, записка, PDF-альбом |
| [mech_reducer_eskd_iso](examples/mech_reducer_eskd_iso/README.md) | приводной узел: вал и болты, 3D, чертёж по ЕСКД и ISO, спецификация |
| [mep_power_and_hvac](examples/mep_power_and_hvac/README.md) | мастерская: щит, токи КЗ, воздуховоды, схема DWG, расчёт в Excel |

В каждой папке есть готовые промпты.

## Встраивание в PDM/DMS

SDK подключается одной строкой в qmake или через `find_package` в CMake:

```qmake
AICORE_SDK_DIR = C:/SDK/AiCoreSDK-1.0.0
include($$AICORE_SDK_DIR/aicore_sdk.pri)
```

```cmake
find_package(AiCore CONFIG REQUIRED)
target_link_libraries(my_dms PRIVATE AiCore::Core AiCore::Ui)
```

Хост реализует `IAiHostBridge` для карточек и версий документов и `IAiToolProvider` для своих инструментов. Порядок действий описан в [руководстве по SDK](docs/SDK_DMS_INTEGRATION_GUIDE.md), рабочий пример лежит в [examples/sdk_dms_host_sample](examples/sdk_dms_host_sample).

## Архитектура

```mermaid
flowchart TB
    App["AiEngineer<br/>app/"] --> Ui["AiCoreUi<br/>src/ui"]
    Dms["PDM/DMS заказчика"] --> Ui
    Cli["AiCoreCheck<br/>cli/"] --> Core
    Ide["Claude Desktop, Cursor, VS Code"] -- MCP --> Cli
    Ui --> Core["AiCore<br/>src/core, C++20 и Qt 6"]
    Core -- JSON --> Dwg["AiDwgCore<br/>dwg_core, C#"]
    Core --> Llm["Модели ИИ"]
    Dms -. "IAiHostBridge, IAiToolProvider" .-> Core
```

| Каталог | Содержимое |
|---|---|
| `src/core` | `AiCore`: агент, инструменты, документы, расчёты, 3D, безопасность. Без Qt Widgets |
| `src/ui` | `AiCoreUi`: чат, проверка плана, CAD-студия, 3D-просмотр |
| `app`, `cli` | `AiEngineer` и `AiCoreCheck` |
| `dwg_core` | `AiDwgCore`, отдельный процесс: .NET Framework 4.8 в Windows-архивах, .NET 8 в Linux |
| `tests` | наборы QTest на синтетических данных |

## Сборка из исходников

### Windows

Visual Studio 2022 (MSVC x64), Qt 6.10.1 с модулем Qt PDF, CMake, .NET Framework 4.8 Developer Pack.

```powershell
msbuild dwg_core\AiDwgCore.csproj /restore /t:Build /p:Configuration=Release /p:Platform=x64 /p:TargetFrameworks=net48
cmake -S . -B build_cmake -DCMAKE_PREFIX_PATH="C:/Qt/6.10.1/msvc2022_64"
cmake --build build_cmake --config Release --parallel
.\run_ai_engineer.cmd
```

Полная проверка: `powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All`.

### Linux

Ubuntu 24.04, Qt 6 с модулем Qt PDF, .NET 8 SDK, CMake и Ninja. Список пакетов есть в [release.yml](.github/workflows/release.yml), шаг «Install Linux Qt6 & font dependencies».

```bash
bash ./tools/verify_linux.sh --all
```

Скрипт собирает `AiDwgCore` и C++-часть в `build_linux` и запускает все тесты. Готовые архивы для Linux содержат только CLI и MCP-сервер.

Параметры CMake: `AICORE_BUILD_UI`, `AICORE_BUILD_APP`, `AICORE_BUILD_CLI`, `AICORE_BUILD_TESTS`, `AICORE_BUILD_SHARED`. По умолчанию все включены.

## Ограничения версии 1.0

- Чертежи и расчёты готовятся автоматически. Перед выпуском их проверяет инженер.
- Настольное приложение `AiEngineer` выпускается для 64-разрядной Windows; для Linux поставляются консольная программа `AiCoreCheck`, MCP-сервер и headless-ядро `AiCore`.

## Документация

[Памятка пользователя](docs/USER_QUICKSTART.md) · [Руководство по SDK](docs/SDK_DMS_INTEGRATION_GUIDE.md) · [Контракт CLI](docs/CLI_CHECK_CONTRACT.md) · [Проверки и CI](docs/VERIFICATION_AND_CI.md) · [Лицензии компонентов](docs/THIRD_PARTY_LICENSES.md) · [Участникам разработки](AGENTS.md)
