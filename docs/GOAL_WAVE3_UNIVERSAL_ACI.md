# AiCore / EngiCore · Волна 3: Universal ACI (`W3-01..W3-18`)

Энергонезависимая память автономного оркестратора `/goal` для ветки `goal/wave3-universal-aci`.
Перед стартом каждой карточки перечитывайте её спецификацию с диска из этого файла.

## Главный архитектурный принцип

**МАКСИМАЛЬНАЯ УНИВЕРСАЛЬНОСТЬ (Zero Domain/Model/OS/Host Hardcode).**
Любое решение должно одинаково чисто работать:
- для любых инженерных областей (строительство/ПГС, машиностроение/ЕСКД, электрика/сети, инфраструктура, произвольное 2D/3D),
- для любых стандартов (`RU_GOST`, `ISO_5457`, `ASME_Y14`, `UNIVERSAL`),
- для любых моделей (API, локальные open-weights, CLI-подписки, внешние MCP-клиенты),
- как на новых проектах с нуля, так и на тяжёлых «грязных» существующих файлах (50 000+ объектов DWG, сложные шаблоны DOCX/XLSX, PDF).

## Протокол оркестратора

1. Ветка: `goal/wave3-universal-aci` от свежего `origin/main`.
2. Конвейер на каждую карточку:
   - Перевести первую свободную карточку `[ ]` (с закрытыми зависимостями) в `[~]`.
   - Реализовать чистое универсальное решение строго в границах карточки; синхронно обновлять `CMakeLists.txt`, qmake (`src/core/AiCore.pri`, `src/ui/AiCoreUi.pri` или `.pro`), и для C# — `dwg_core/AiDwgCore.csproj`.
   - Новые C++-тесты Волны 3 добавлять в `AiCoreWave3Tests` (`tests/tst_AiWave3Aci.cpp`), либо в профильные `tst_AiAgentRuntime.cpp`, `tst_AiEng.cpp`, `tst_AiTwin.cpp`, `DwgCoreSelfTests.cs` (не раздувать `tests/tst_AiCore.cpp`). Минимум 3 сценария на карточку: успех, невалидный/ошибочный вход, граничный случай (или отмена/rollback).
   - Быстрая проверка после каждой карточки: `git diff --check`, `git status --short`, на Linux `bash ./tools/verify_linux.sh --fast`, на Windows точечная пересборка и запуск затронутого теста.
   - Пуш в `goal/wave3-universal-aci` после зелёной локальной проверки.
3. Контрольные ворота Windows CI (Gate Checkpoints — полный зелёный `EngiCore Windows CI` через `gh run watch --exit-status`):
   - **Gate #1:** сразу после `W3-01`
   - **Gate #2:** после `W3-07`
   - **Gate #3:** после `W3-11`
   - **Gate #4:** после `W3-15`
   - **Gate #5 (Финальный):** после `W3-18`
4. Предохранитель (Circuit Breaker): максимум 3 попытки на одну и ту же ошибку сборки/теста в рамках карточки. При неудаче — откатить незакоммиченный дифф, пометить `[!] BLOCKED (<причина и лог>)`, закоммитить статус и идти к следующей независимой карточке.

---

## Таблица очереди (`GOAL_QUEUE`)

| Порядок | ID | Статус | Коммит | Зависимости | Краткое название |
|---:|---|---|---|---|---|
| 1 | `W3-01` | `[x]` | `a87ea81` | — | Починка красного Windows CI + паритет CMake/qmake + `tools/verify_linux.sh` + `AiCoreWave3Tests` |
| 2 | `W3-02` | `[x]` | `e59c9a2` | `W3-01` | Универсальная нормализация параметров, масштабов, профилей и очистка схем от мёртвых полей хоста |
| 3 | `W3-03` | `[x]` | `dddbd55` | `W3-02` | Динамический системный промпт, живой cookbook `get_domain_guide(topic=...)`, семантика Economy/CLI |
| 4 | `W3-04` | `[x]` | `1289e15` | `W3-02` | Устранение Catch-22 итеративной правки + `AiWorkspaceOverlay` для `Autonomous` и `PlanStaging` |
| 5 | `W3-05` | `[x]` | `8f20fed` | `W3-03`, `W3-04` | Единый `AiAgentRunner`, авто-активация групп, честный `LoopGuard` и `VerificationLedger` |
| 6 | `W3-06` | `[x]` | `21395df` | `W3-05` | `EngineeringFactsLedger` при сжатии и пишущие субагенты (`delegate_engineering_task`) |
| 7 | `W3-07` | `[x]` | `02f37bb` | `W3-05` | Полноценный универсальный MCP-сервер (`AiCoreCheck --mcp`) *(CI Gate после W3-07)* |
| 8 | `W3-08` | `[x]` | `b009f44` | `W3-01` | Универсальные координатные привязки и выражения (`CoordinateAnchorResolver`) в `dwg_core` |
| 9 | `W3-09` | `[x]` | `bef10b8` | `W3-08` | Stateful-сессии `DwgEditSession`, кроссплатформенный демон и масштаб 50 000+ объектов |
| 10 | `W3-10` | `[x]` | `babd4d4` | `W3-09` | Современный JS в `CadScriptInterpreter`, макросы, честный `TRIM`, `handle_remap`, `TableEntity` |
| 11 | `W3-11` | `[x]` | `71c5f19`, `f603a97` | `W3-10` | Самоконтроль и авто-ремонт геометрии (`DrawingQualityScorer`, `TopologyEngine`, `MepNetworkAnalyzer`) *(CI Gate после W3-11)* |
| 12 | `W3-12` | `[x]` | `8096862` | `W3-01` | Встроенная песочница инженерных расчётов `AiEngineeringSolver` (СЛАУ, корни, единицы СИ) |
| 13 | `W3-13` | `[x]` | `f8eb2ff` | `W3-12` | Исправление `AiCalcRegistry` ($I_n \le I_z$, КЗ, воздуховоды, балки) и подключение 6 модулей `engineering/*` |
| 14 | `W3-14` | `[x]` | `c991d3b` | `W3-01` | Транзакционные движки Word (`OFF04–OFF09`), авто-пересчёт `<v>` Excel и `crop_rect`/Vision/OCR PDF |
| 15 | `W3-15` | `[x]` | `54c3853` | `W3-13`, `W3-14` | Универсальная сверка (`AiReconciliationEngine`) + инструменты памяти и поиска по папке *(CI Gate после W3-15)* |
| 16 | `W3-16` | `[x]` | `2608294`, `f85f881`, `2fa2b37` | `W3-12`, `W3-14` | Предметно-независимый Project Twin и недеструктивный `propagate_project_changes` |
| 17 | `W3-17` | `[x]` | `5a4ee81` | `W3-01` | Нативные 3D CSG булевы операции (`AiParametric3dEngine`), честный 3D→2D HLR и проёмы плит в `AiIfcBuilder` |
| 18 | `W3-18` | `[x]` | `3215862` | `W3-05`, `W3-11`, `W3-15`, `W3-17` | Headless CLI-матрица оценки моделей, честный грейдинг, `universal_engineering_hard`, анализатор трейсов *(Финальный CI Gate)* |

---

## Полные спецификации карточек

### ФАЗА 0: РАЗБЛОКИРОВКА CI И СКОРОСТЬ РАЗРАБОТКИ

#### W3-01 · Починка красного Windows CI + паритет CMake/qmake + Linux Qt6/.NET8 турбо-прогон (`tools/verify_linux.sh`) + таргет `AiCoreWave3Tests`
- Зависимости: нет.
- Корневые дефекты:
  1) В `CMakeLists.txt` (`AICORE_UI_HEADERS`/`AICORE_UI_SOURCES`) забыты `src/ui/AiPromptLibraryDialog.{h,cpp}` и `src/ui/AiDialogTheme.{h,cpp}` (добавлены только в `src/ui/AiCoreUi.pri`), из-за чего `AiCoreUi.dll` падает с `LNK2001/LNK2019`.
  2) В `tests/tst_AiDrawingUi.cpp` (около строки 3637) использован `AiCadOfficeEngine::copyFileToAllowedLocalPath` без `#include "AiCadOfficeEngine.h"` (`C2653`).
  3) `tests/tst_AiCore.cpp` разросся до 18 866 строк, а `tools/verify.ps1` вызывает `cmake -A x64` без `-T host=x64` и `/bigobj`, роняя 32-битный хост `cl.exe` с `error C1060: compiler is out of heap space`.
- Что сделать:
  1) Синхронизировать `CMakeLists.txt` с `AiCore.pri` и `AiCoreUi.pri`; добавить автоматическую проверку паритета списков исходников CMake vs `.pri` в `tools/verify.ps1` и `tools/verify_linux.sh`.
  2) Починить `#include` в `tests/tst_AiDrawingUi.cpp`; в `tools/verify.ps1` добавить `-T`, `host=x64` для генераторов Visual Studio и `/bigobj` для крупных тестовых таргетов в `CMakeLists.txt`.
  3) Создать новый тестовый таргет `AiCoreWave3Tests` (`tests/tst_AiWave3Aci.cpp` + `tests/AiCoreWave3Tests.pro`) в `CMakeLists.txt`, `AiCoreAll.pro` и `tools/verify.ps1`.
  4) Создать `tools/verify_linux.sh` (`--fast`, `--cad`, `--all`, `--target`, `--test`): при отсутствии пакетов Qt6 на Ubuntu тихо ставит `qt6-base-dev qt6-pdf-dev libfontconfig1 fonts-liberation fonts-dejavu-core jq`, собирает `dwg_core` (`net8.0`) + CMake `build_linux` (`AiCore`, `AiCoreUi`, `AiEngineer`, `AiCoreCheck`, все QTest) и прогоняет их с `QT_QPA_PLATFORM=offscreen` и `AICORE_DWG_CORE`. Добавить быстрый Linux C++/Qt6 job в `.github/workflows/ci-windows.yml`.
- DoD: локальный `tools/verify_linux.sh --all` И полный GitHub Windows CI (`EngiCore Windows CI`) проходят на 100% зелёным (`0 failed, 0 skipped`).

---

### ФАЗА 1: ACI 2.0, ЕДИНЫЙ РАНТАЙМ, VFS И ПАМЯТЬ (БЕЗ ЗАТЫКОВ МОДЕЛИ)

#### W3-02 · Универсальная нормализация параметров, масштабов, профилей и очистка схем от мёртвых полей хоста
- Зависимости: W3-01.
- Файлы: `src/core/AiAgentService.*`, `src/core/AiAgentToolSchemas.cpp`, `src/core/runtime/AiToolCatalog.*`, `tests/tst_AiWave3Aci.cpp`.
- Корневые дефекты: 11 разных имён выходного пути (`output_path`, `output_pdf`, `output_dwg`, `output_annotated_dwg`, `output_revcloud_path`, `output_xlsx`, `export_report_xlsx`, `output_spec_dwg`, `output_zip_path`, `output_csv_path`, `output_json_path`, `output_dir`) не алиасятся в `normalizeToolArguments` — переданный моделью `output_path` тихо игнорируется и файл улетает в `%TEMP%`; `scale` в одних тулах строка `"1:100"`, в других число `100` (`"1:100".toDouble()` даёт `0.0`); `standard_profile` vs `standards_profile` (`ISO_5457` vs `ISO_GENERIC`); `old_file_path`/`new_file_path` не маппятся в `file_path_old`/`file_old`; `files[]` отвергает массив строк в строгих JSON Schema; 13 полей БД хоста (`plot_id`, `save_as_new_version`, `target_project_id`, `type_id`, `tree_leaf_name` и др.) засоряют схемы на ~35 КБ даже в standalone без кастомного хоста.
- Что сделать:
  1) Добавить полное двустороннее алиасирование всех выходных и входных путей (`output_path` работает в ЛЮБОМ пишущем инструменте!), `files[]` (`anyOf` строки и объекта + автонормализация), единый парсер масштаба `parseUniversalScaleDenominator` (`"1:100"`, `"2:1"`, `"100"`, `100`) во всех C++/C# точках и единый `standard_profile`/`standards_profile`.
  2) При `!AiHostRegistry::hasCustomHost()` динамически фильтровать из `openAiToolDefinitions*` поля загрузки в БД хоста (сохраняя 100% полей при подключённом кастомном хосте!).
  3) Добавить диагностику неизвестных аргументов верхнего уровня: если модель передала несуществующий ключ, не совпавший ни со схемой, ни с алиасами, возвращать понятную ошибку самоисправления с ближайшими валидными полями (Levenshtein), а не глотать параметр молча.
- DoD: тесты в `AiCoreWave3Tests` проверяют алиасы на всех группах тулов, парсинг масштабов, скрытие DMS-полей в standalone, сохранение их для mock-хоста и подсказку при опечатке в имени параметра.

#### W3-03 · Динамический системный промпт под активные группы, живой cookbook `get_domain_guide(topic=...)` и сохранение семантики в Economy / CLI
- Зависимости: W3-02.
- Файлы: `src/core/AiDomainGuide.*`, `src/core/AiAgentService.cpp`, `src/core/AiAgentToolSchemas.cpp`, `src/core/AiCliSubscriptionBackend.cpp`, `tests/tst_AiWave3Aci.cpp`.
- Корневые дефекты: `AiDomainGuide.cpp` рекламирует ~75 инструментов статическим текстом даже при `AiToolScope::Auto` (провоцируя вызовы неактивных тулов), содержит противоречие между цепочкой из 7 вызовов Twin и `build_project_package_from_twin`, требует смотреть Vision PNG от текстовых CLI-моделей; `get_domain_guide(topic='cad_script')` сломан (возвращает весь 14 КБ промпт без описания API `cad.*`); `AiCliSubscriptionBackend.cpp:72` стирает 100% описаний полей у тулов >550 байт; инструменты #75–83 в `AiAgentToolSchemas.cpp` содержат внутренние коды `ECO01`/`NAT02` и смешаны по языку.
- Что сделать:
  1) Сделать `AiDomainGuide` модульным и согласованным с активными группами инструментов и флагом `supportsVision`: краткий индекс активных и доступных для открытия групп (с точными ID групп для `enable_tool_group`/`request_tool_group`), без противоречий и внутренних шифров карточек.
  2) Реализовать настоящие предметно-нейтральные cookbook-разделы в `AiDomainGuide::guideByTopic`: `cad_script` (полный справочник `cad.*` + 2 минимальных рабочих примера), `dwg_edit`, `twin_3d`, `office_docs`, `engineering_calcs`, `mcp_workspace`.
  3) Улучшить `compactToolSchema` и сжатие схем в `AiCliSubscriptionBackend`: сохранять короткие микро-описания критичных полей (единицы измерения, `0-based`/`1-based`, формат `scale`, допустимые `enum` и `action`) вместо полного удаления всех `description`, и очистить схемы #75–83 от внутренних префиксов карточек.
- DoD: `get_domain_guide` по каждому топику отдаёт точный профильный справочник; compact/CLI-схемы сохраняют типы/enum/единицы и укладываются в бюджет токенов; текстовые модели не получают инструкций анализировать PNG.

#### W3-04 · Устранение Catch-22 итеративной правки + Виртуальный слой рабочей папки (`AiWorkspaceOverlay`) для `Autonomous` и `PlanStaging`
- Зависимости: W3-02.
- Файлы: `src/core/artifacts/AiDraftTransaction.*`, новый `src/core/artifacts/AiWorkspaceOverlay.*`, `src/core/AiFileBoundaryPolicy.*`, `src/core/AiDwgEngine.cpp`, `src/core/AiCadOfficeEngine.cpp`, `src/core/AiAgentService.cpp`, `src/ui/AiChatSessionPane.cpp`, `tests/tst_AiWave3Aci.cpp`.
- Корневые дефекты: `LoopGuard` запрещает пересборку чертежа с нуля и создание копий (`Plan_v2.dwg`), требуя точечной доработки через `modify_dwg_geometry`, но `AiFileBoundaryPolicy` и `OwnedDwgOutputTarget` отвергают запись в тот же `output_path` (`overwrite_source_forbidden` / `output_exists_forbidden`); в `PlanStaging` виртуальный маппинг черновиков работает только для `project_twin.json` и `plot_id`, поэтому цепочка `build("01_AR/Plan.dwg") -> inspect("01_AR/Plan.dwg") -> modify("01_AR/Plan.dwg") -> publish_dwg_album("01_AR")` в одном ходе падает с «файл не найден».
- Что сделать:
  1) Реализовать универсальный `AiWorkspaceOverlay` для всех типов файлов (`.dwg`, `.dxf`, `.ifc`, `.xlsx`, `.docx`, `.pdf`, `.json`, `.las`, `.ctb` и др.):
     - В `PlanStaging`: прозрачно маппить любой логический путь внутри прикреплённой папки на актуальный черновик в песочнице и для всех последующих чтений/инспекций/правок/пакетных сборок в рамках сессии, обновляя staged-действие без потери исходника на диске до нажатия Approve.
     - В `Autonomous`: разрешить безопасное транзакционное обновление файла по тому же пути (`file_path == output_path` или при опущенном `output_path` для правки файла внутри разрешённой рабочей папки) через запись во временный файл-кандидат → проверку целостности/эффекта → сохранение backup-копии для отката в `AiDraftTransaction` → атомарную подмену целевого файла. При `no_effective_changes`, ошибке или отмене исходный файл остаётся побайтово нетронутым (полное соблюдение инвариантов `A01`–`A06`!).
- DoD: сквозной тест `build -> inspect -> modify -> audit -> publish` по одному и тому же логическому пути проходит без ошибок и в `Autonomous`, и в `PlanStaging` (с побайтовой неизменностью диска до Approve и при нулевом эффекте/ошибке).

#### W3-05 · Единый агентный рантайм (`AiAgentRunner`), авто-активация групп, честный `LoopGuard` и самовосстановление `VerificationLedger`
- Зависимости: W3-03, W3-04.
- Файлы: `src/core/runtime/AiAgentRunner.*`, `src/core/runtime/AiToolCatalog.*`, `src/core/runtime/AiEditSelfVerificationGate.*`, `src/core/AiAgentService.*`, `src/core/AiEvalEngine.*`, `src/ui/AiChatSessionPane.*`, `tests/tst_AiAgentRuntime.cpp`, `tests/tst_AiWave3Aci.cpp`.
- Корневые дефекты: `AiToolCatalog` рассинхронизирован с `mergedProgressiveCoreTools` и не обрабатывает `request_tool_group`; `AiAgentRunner` слеп к `_vision_images`, падает фатально на первом же обрезанном JSON аргументов (`maxDegenerateRetries=0`), не имеет `AiWorkspaceOverlay` и вообще не используется в `AiEvalEngine` (`mUseCoreAgentRunner` — мёртвое поле); `AiToolLoopGuard` блокирует read-only аудит нескольких DWG на 7-м вызове `query_dwg_spatial`/`audit_dwg` и блокирует тул после 3 разных ошибок валидации; `AiTargetVerificationLedger` навсегда остаётся «отравленным» после первой неудачной попытки `tool#call_1`, даже если агент успешно исправился на следующем шаге.
- Что сделать:
  1) Синхронизировать `AiToolCatalog` с `AiAgentService`; при вызове валидного зарегистрированного инструмента из ещё не открытой группы в режиме `AiToolScope::Auto` автоматически активировать нужную группу на следующий ход и выполнять вызов (или возвращать точный ID группы), поддерживая и `enable_tool_group`, и `request_tool_group`.
  2) Добавить в `AiAgentRunner` проброс `_vision_images` (для Vision-моделей), ход самоисправления при битом JSON аргументов, детектор CoT-зацикливания и поддержку `AiWorkspaceOverlay`; перевести `AiEvalEngine` на реальное исполнение через `AiAgentRunner` (с сохранением совместимости публичного API).
  3) В `AiToolLoopGuard`: привязать счётчик пространственных запросов к конкретному файлу и не блокировать серию разных read-only проверок по разным файлам/режимам; считать `mConsecutiveErrorsOnTool` к жёсткой блокировке только при повторении однотипной ошибки без прогресса.
  4) В `AiTargetVerificationLedger` и `AiAgentRunner`: очищать/перекрывать ранние неуспешные записи по цели после её успешной верификации, а перед финальным завершением с непроверенной/нулевой правкой давать модели 1 явный корректирующий шаг с точным списком `failedChecks`.
- DoD: тесты подтверждают авто-открытие групп, самоисправление битого JSON и `rejected_zero_effect` за 1 ход, отсутствие ложной блокировки при аудите 10 чертежей подряд и единое поведение `AiAgentRunner` в `AiEvalEngine`.

#### W3-06 · Энергонезависимый реестр инженерных фактов при сжатии (`EngineeringFactsLedger`) и пишущие субагенты (`delegate_engineering_task`)
- Зависимости: W3-05.
- Файлы: `src/core/AiContextCompactor.*`, `src/core/runtime/AiContextBudgetManager.*`, `src/core/runtime/AiSpecialistDelegator.*`, `src/core/AiAgentToolSchemas.cpp`, `src/core/AiAgentService.cpp`, `tests/tst_AiWave3Aci.cpp`.
- Корневые дефекты: при сжатии контекста теряются hex-`handles`, координаты осей/стен, слои, габариты, имена листов Excel и индексы таблиц Word, регулярка `handleRe` в `AiContextBudgetManager.cpp:102` не матчит JSON `"handle":"1A4"`, файлы `aicore_spills` в `%TEMP%` заблокированы `AiFileBoundaryPolicy`, а `applySemanticSummary` запрещает перечитывать файлы; `AiSpecialistDelegator` работает только в режиме `ТОЛЬКО ЧТЕНИЕ`, жёстко привязан к 4 строительным ролям, требует готовый `project_twin.json` и вообще не доступен модели как инструмент.
- Что сделать:
  1) Реализовать структурированный `EngineeringFactsLedger` (авто-извлечение и закрепление при любом Tier-1/Tier-2/fallback сжатии: активные файлы и их SHA-256, оси/базы и единицы, габариты и листы DWG, последние рабочие `handles`, листы/диапазоны Excel, таблицы/секции Word, ключевые расчётные константы). Починить `handleRe` для JSON, убрать запрет на повторное точечное чтение после сжатия и дать безопасный инструмент `read_spilled_tool_output(spill_id, offset_chars, max_chars)` строго для spill-файлов текущей сессии.
  2) Расширить `AiSpecialistDelegator` и зарегистрировать универсальный инструмент `delegate_engineering_task` (предметно-нейтральный, работает БЕЗ обязательного `project_twin.json`): позволяет главному агенту делегировать изолированную подзадачу (анализ большого пакета, выпуск отдельного чертежа/таблицы/расчёта) субагенту с чистым окном контекста (`15–35k` токенов), ограниченным бюджетом шагов и контролируемой записью через `AiWorkspaceOverlay` / `AiDraftTransaction`.
- DoD: тест многоходовой сессии с принудительным сжатием подтверждает 100% сохранность `handles`/координат/диапазонов и чтение spill-вывода; тест `delegate_engineering_task` подтверждает выпуск артефакта субагентом в изолированном контексте с соблюдением границ папки и бюджета.

#### W3-07 · Полноценный универсальный MCP-сервер (`AiCoreCheck --mcp`) для внешних нейросетей и агентных IDE
- Зависимости: W3-05.
- Файлы: `cli/main.cpp`, `src/core/AiAgentService.*`, `tests/tst_AiWave3Aci.cpp`.
- Корневые дефекты: `AiCoreCheck --mcp` жёстко заперт под `AiRuntimeProfile::LocalPilot` в начале `main()`, не принимает рабочую папку и режим записи, не отдаёт срендеренные чертежи/страницы как MCP image-блоки и вываливает нефильтрованные схемы.
- Что сделать:
  1) Добавить флаги `--workspace <dir>` (можно несколько), `--mode <readonly|plan|autonomous>`, `--standards-profile <id>`, `--compact-tools`, `--local-pilot` (включать `LocalPilot` в `--mcp` только при явном `--local-pilot`, а по умолчанию строить строгий `AiToolExecutionContext` вокруг указанных `--workspace` папок).
  2) В `tools/call` конвертировать `_vision_images` результата инструмента в стандартные MCP-блоки `{ "type": "image", "data": "<base64>", "mimeType": "image/png" }` вместе с очищенным текстовым JSON, а также поддержать MCP `prompts/list` и `prompts/get` для разделов `AiDomainGuide`.
- DoD: интеграционный тест запускает `AiCoreCheck --mcp --workspace <tmp> --mode autonomous`, выполняет `initialize`, `tools/list`, строит и правит чертёж/документ через `tools/call`, получает `type: "image"` превью и получает отказ при попытке записи вне `<tmp>`.
- **[ВОРОТА CI после W3-07]:** дождаться полного зелёного Windows CI!

---

### ФАЗА 2: УНИВЕРСАЛЬНАЯ CAD-ЭРГОНОМИКА, STATEFUL-СЕССИИ И 50K+ ПРИМИТИВОВ

#### W3-08 · Универсальные координатные привязки и выражения (`CoordinateAnchorResolver`) во всём `dwg_core`
- Зависимости: W3-01.
- Файлы: `dwg_core/Core/CoordinateAnchorResolver.cs` (новый), `dwg_core/Builder/DwgBuilder.cs`, `dwg_core/Builder/PrimitiveBuilder.cs`, `dwg_core/Builder/DwgGeometryModifier.cs`, `dwg_core/Builder/Scripting/CadScriptEngine.cs`, `dwg_core/Tests/DwgCoreSelfTests.cs`.
- Корневые дефекты: `DwgBuilder.cs:194–241` вычисляет `xAxesMap`/`yAxesMap` и выбрасывает их; `PrimitiveBuilder.ParseXY` принимает только сырые числа `[x, y]`, заставляя нейросеть считать все миллиметры и тригонометрию в уме.
- Что сделать:
  1) Создать универсальный (не привязанный к зданиям!) резолвер координат и якорей `CoordinateAnchorResolver`, индексирующий именованные оси/базы (`spds_grid`, осевые линии с марками в существующем DWG, пользовательские `datums`), существующие объекты по `handle` и именованные зоны/блоки.
  2) Везде, где принимаются координаты точки или скаляра (`entities[]`, макросы, `modify_dwg_geometry`, `cad_script` `cad.pt(...)`), поддержать наряду с числами символьные привязки: `["@axis:2+125", "@axis:Б-200"]`, `"@handle:1A4.start"`, `"@handle:1A4.mid"`, `"@handle:1A4.end"`, `"@handle:1A4.center"`, `"@bbox:1A4.ne"`, `{"ref": "@handle:1A4.end", "dx": 250, "dy": 0}`.
- DoD: C# self-tests и C++ тесты проверяют построение и редактирование как строительной сетки, так и машиностроительной детали по осевым базам и якорям `@handle` без ручного пересчёта абсолютных координат.

#### W3-09 · Stateful-сессии `DwgEditSession` (`checkpoint`/`undo`/`redo`), кроссплатформенный демон и масштаб 50 000+ объектов
- Зависимости: W3-08.
- Файлы: `dwg_core/Core/DwgEditSession.cs`, `dwg_core/Core/DwgServerHost.cs`, `dwg_core/Spatial/SpatialIndexer.cs`, `dwg_core/DwgInspector.cs`, `src/core/AiDwgEngine.cpp`, `src/core/AiAgentToolSchemas.cpp`, `dwg_core/Tests/DwgCoreSelfTests.cs`.
- Корневые дефекты: `DwgEditSession` мёртв вне тестов; постоянный демон `AiDwgPersistentDaemon` в `AiDwgEngine.cpp` заблокирован под `#ifdef Q_OS_WIN`; `SpatialIndexer.cs:194` падает на >180k развёрнутых примитивов даже при запросе окна `1×1 м` (нет отсечения блоков/XRef по `bbox` при обходе и нет кэша R-tree); `DwgInspector.cs:350` вываливает тысячи `insert_handles`, но скрывает `model_extents` и координаты `(x, y)` у текстов/таблиц/выносок.
- Что сделать:
  1) Включить постоянный stdio-сервер `AiDwgCore --server` кроссплатформенно (Windows + Linux) и подключить `DwgEditSession` с операциями `checkpoint`, `undo`, `redo`, `session_history` в `modify_dwg_geometry` и кэшированием `SpatialIndexer` R-tree по SHA-256 документа.
  2) В `SpatialIndexer.CollectRecursive` добавить раннее отсечение (pruning) `Insert` и `XRef` по их мировым AABB относительно запрошенного окна `bbox`/`center+radius` до разворачивания вложенных примитивов, устранив падение 180k на локальных запросах к огромным чертежам.
  3) В `DwgInspector` добавить `model_extents: [minX, minY, maxX, maxY]`, координаты/габариты `[x, y]` / `bbox` для `texts[]`, `mleaders[]`, `tables[]`, ограничить `insert_handles` в режиме `view="chat"` (например 25 хендлов + `handles_truncated: true` и `total_count`), убрать дублирование `block_inserts` vs `attributed_blocks` в `chat`-режиме и компактно группировать тысячи XRef-слоёв.
- DoD: тест на синтетическом тяжёлом чертеже с вложенными массивами/блоками (>200 000 виртуальных примитивов) выполняет `query_dwg_spatial(bbox=...)` за миллисекунды без краша; работают `checkpoint -> modify -> undo -> redo`; `inspect_dwg` возвращает точные `model_extents` и координаты текстов без раздувания JSON.

#### W3-10 · Современный JS в `CadScriptInterpreter`, топологические макросы (`wall`/`opening`/`hatchAtPoint`), честный `TRIM`, `handle_remap` и правка `TableEntity`
- Зависимости: W3-09.
- Файлы: `dwg_core/Builder/Scripting/CadScriptInterpreter.cs`, `dwg_core/Builder/Scripting/CadScriptEngine.cs`, `dwg_core/Builder/DwgGeometryModifier.cs`, `dwg_core/Builder/DwgEditCommands2D.cs`, `dwg_core/Builder/PolylineEditing2D.cs`, `dwg_core/Core/DwgTableManager.cs`, `dwg_core/DwgEditor.cs`, `dwg_core/Tests/DwgCoreSelfTests.cs`.
- Корневые дефекты: самописный JS падает на `switch/case`, `do..while`, `?.`, `??`, побитовых операторах и деструктуризации; обещанные в документации `cad.wall`/`doorInWall`/`windowInWall`/`roomTag` и заливка по точке `hatchAtPoint` отсутствуют; `mleader` распадается на 5 несвязанных примитивов; `TRIM` в `DwgEditCommands2D.cs:659` инвертирован (`pick_point` оставляет кусок вместо удаления); `ReplaceWholeEntity` меняет `handle` внутри пачки `operations[]` без перемаппинга; `PolylineEditing2D` не подключён к `DwgGeometryModifier`; `Stretch` не тянет точки `Dimension`; нет редактирования ячеек существующих таблиц `TableEntity`.
- Что сделать:
  1) Расширить `CadScriptInterpreter` поддержкой `switch/case/default`, `do...while`, `?.`, `??`, побитовых операций (`&`, `|`, `^`, `~`, `<<`, `>>`) и деструктуризации массивов/объектов.
  2) Добавить в `CadScriptEngine` универсальные построения: `cad.doubleSegment` / `cad.wall` (с авто-подрезкой углов/Т-стыков), `cad.openingInWall` (`doorInWall` / `windowInWall`), `cad.zoneTag` / `cad.roomTag`, `cad.hatchAtPoint(x, y, pattern, scale)` (поиск минимального замкнутого планарного цикла вокруг точки) и нативный `MultiLeader`.
  3) В `DwgEditCommands2D` / `DwgGeometryModifier`: исправить `TRIM` по стандарту CAD (`pick_point` указывает отрезаемый участок; поддержать `trim_mode: "cut_picked" | "keep_picked"`), возвращать и автоматически пробрасывать `handle_remap` между шагами внутри одного `operations[]` батча, подключить операции вершин/булевых контуров из `PolylineEditing2D` (включая полилинии с дугами `bulge != 0`), обновлять выносные точки `Dimension` при `stretch`, и добавить операции чтения/редактирования ячеек и строк `TableEntity` (`edit_data_table` / `ReplaceText` внутри `TableEntity`).
- DoD: self-tests покрывают новый JS-синтаксис, `hatchAtPoint`, двухшаговый `trim`+`fillet` одной линии в одном батче с `handle_remap`, `stretch` вместе с ассоциативным размером и редактирование ячеек `TableEntity`.

#### W3-11 · Замкнутый самоконтроль и авто-ремонт геометрии (`DrawingQualityScorer`, `TopologyEngine`, `MepNetworkAnalyzer`)
- Зависимости: W3-10.
- Файлы: `dwg_core/Audit/DrawingQualityScorer.cs`, `dwg_core/Builder/AnnotationLayoutSolver.cs`, `dwg_core/Spatial/TopologyEngine.cs`, `dwg_core/Audit/DwgGeometryCleaner.cs`, `dwg_core/Spatial/MepNetworkAnalyzer.cs`, `dwg_core/Builder/AutoDimensionEngine.cs`, `dwg_core/Tests/DwgCoreSelfTests.cs`.
- Корневые дефекты: `DrawingQualityScorer` отключает проверку обрезки и центровки вьюпорта при `totalPaperViewports != 1` (на всех многолистовых и многовидовых чертежах!), игнорирует тексты размеров/выносок/атрибутов блоков и единицы `Meters`/`Inches` / мелкие детали `<450 мм`; `AnnotationLayoutSolver` скрывает `UnresolvedOverlaps`; `TopologyEngine` выбрасывает короткие простенки при >1200 сегментов и не сообщает координаты разрывов незамкнутых контуров; `SnapMicroGaps` не ловит Т-стыки; `MepNetworkAnalyzer` суммирует длину всего дерева сети вместо пути от корня до листа и режет `Viewport` при вставке таблицы.
- Что сделать:
  1) В `DrawingQualityScorer` и `AutoDimensionEngine`: проверять каждый `Viewport` на каждом листе PaperSpace независимо от их общего числа; масштабировать геометрические пороги по `INSUNITS` и габариту детали (чтобы детали 50 мм, планы в мм и генпланы в метрах оценивались и образмеривались одинаково точно); учитывать тексты `Dimension`, `MultiLeader` и атрибутов/геометрии `Insert`; передавать `activeProfile` в `DwgGeometryModifier`; возвращать `unresolved_overlaps[]` с вектором свободного смещения из `AnnotationLayoutSolver`.
  2) В `TopologyEngine` и `DwgGeometryCleaner`: убрать удаление коротких простенков, возвращать точные координаты щелей `open_gaps: [{p1, p2, gap_mm, handles}]` для незамкнутых зон и добавить Т-образную дотяжку конца отрезка к ребру (`snap_t_junctions`).
  3) В `MepNetworkAnalyzer`: считать накопленный расход от листьев к источнику и падение `ΔU`/`ΔP` строго по расчётным ветвям (корень → самый нагруженный/удалённый лист), выдавать координаты разрывов сети `disconnected_gaps[]` и корректно пересчитывать `ViewCenter`/масштаб вьюпорта при размещении ведомости на листе.
- DoD: тесты проверяют детекцию обрезанного вида на листе с 3 вьюпортами, авторазмеры детали 80×40 мм, координаты щели незамкнутого контура + автозамыкание Т-стыка и точный расчёт потерь разветвлённой сети из 4 веток.
- **[ВОРОТА CI после W3-11]:** дождаться полного зелёного Windows CI!

---

### ФАЗА 3: УНИВЕРСАЛЬНЫЙ ИНЖЕНЕРНЫЙ РЕШАТЕЛЬ, OFFICE И СВЕРКА

#### W3-12 · Детерминированная встроенная песочница инженерных расчётов (`AiEngineeringSolver` — скрипты, СЛАУ/матрицы, корни и контроль единиц СИ)
- Зависимости: W3-01.
- Файлы: `src/core/engineering/AiEngineeringSolver.{h,cpp}` (новый), `src/core/AiEngineeringTools.*`, `src/core/AiAgentToolSchemas.cpp`, `src/core/AiAgentService.cpp`, `tests/tst_AiEng.cpp`.
- Корневые дефекты: нейросеть ограничена 8 жёсткими шаблонами `AiCalcRegistry` и однострочным безразмерным `ExprParser` без переменных, массивов, матриц и решателей уравнений — любую нестандартную физику/механику/гидравлику/электротехнику модель вынуждена считать в токенах с риском ошибки на порядки (`мм` vs `м`, `кВт` vs `Вт`).
- Что сделать:
  1) Реализовать на чистом C++20 без внешних зависимостей полностью изолированный детерминированный вычислитель `AiEngineeringSolver` (жёсткий лимит шагов, памяти и времени <= 2000 мс, 0 доступа к ФС и сети), доступный через новый инструмент `solve_engineering_notebook` (и `engineering_calc(mode="notebook")`).
  2) Поддержать: многострочные переменные, функции, циклы/условия, векторы и матрицы, решение СЛАУ `solve_linear(A, b)` (метод Гаусса с выбором главного элемента — для стержневых систем/рам $K\cdot u = F$, узловых потенциалов, гидравлических контуров), численный поиск корней `solve_root(f, a, b)` (Брент/Ньютон — для уравнения Колбрука-Уайта, подбора сечений и нелинейных балансов), табличную агрегацию и **алгебру физических размерностей СИ** `[L, M, T, I, Theta, N]` (числа с единицами вроде `12.5_kN * 4200_mm` автоматически приводятся к СИ, конвертируются через `to("kN*m")`, а сложение несовместимых размерностей `10_kW + 5_MPa` мгновенно выдаёт точную ошибку размерности с номером строки!).
  3) Возвращать структурированный проверяемый протокол расчёта (`inputs`, `steps`, `results` со значениями и единицами, `assertions`, `markdown_report` для прямой вставки в Word/Excel).
- DoD: тесты в `AiCoreEngTests` решают: (а) статически неопределимую 2-пролётную раму/балку через `solve_linear`, (б) неявный коэффициент трения Колбрука-Уайта через `solve_root`, (в) ловят ошибку сложения несовместимых физических единиц и (г) обрывают бесконечный цикл по таймауту/лимиту операций.

#### W3-13 · Исправление нормативных расчётчиков `AiCalcRegistry` ($I_n \le I_z$, КЗ, воздуховоды, многопролётные балки) и подключение 6 модулей `src/core/engineering/*`
- Зависимости: W3-12.
- Файлы: `src/core/engineering/AiCalcRegistry.*`, `src/core/engineering/AiSpatialClashEngine.*`, `src/core/engineering/AiCrossSourceLinker.*`, `src/core/engineering/AiMepGraphExtractor.*`, `src/core/engineering/AiMepGraphCalcVerifier.*`, `src/core/engineering/AiIncrementalDisciplineRegister.*`, `src/core/engineering/AiBcfIssueExporter.*`, `src/core/engineering/AiIfcRevisionDiffer.*`, `src/core/AiBimEngine.*`, `src/core/AiAgentService.cpp`, `src/core/AiAgentToolSchemas.cpp`, `tests/tst_AiEng.cpp`.
- Корневые дефекты: в `AiCalcRegistry.cpp:1058` автомат `25 А` выбирается на кабель `2.5 мм²` с допустимым током `21 А` (нарушение $I_B \le I_n \le I_z$), нет учёта $X_0 \sin\varphi$, нагрева жилы и токов КЗ петли «фаза-нуль», нет расчёта воздуховодов, балка считает только шарнирный 1 пролёт; 6 готовых классов в `src/core/engineering/*` не подключены ни к одному инструменту агента.
- Что сделать:
  1) В `AiCalcRegistry`: строго соблюдать $I_B \le I_n \le I_z$ (при $I_n > I_z$ автоматически повышать сечение кабеля или снижать номинал с явным предупреждением), добавить реактанс $X_0$, температурную поправку и процедуру `short_circuit_phase_zero` ($I_{\text{кз}}^{(1)}$, $I_{\text{кз}}^{(3)}$, проверка кратности отсечки), добавить `duct_aerodynamics_sizing` (круглые и прямоугольные воздуховоды) и расширить балочный расчёт на консоль, защемление и многопролётные схемы.
  2) Подключить неиспользуемые движки `src/core/engineering/*` к реальным инструментам агента: 3D-проверку коллизий IFC (`AiSpatialClashEngine`) + выгрузку BCF (`AiBcfIssueExporter`) и геометрический diff перемещений (`AiIfcRevisionDiffer`) в `AiBimEngine` (`detect_ifc_clashes` / `diff_ifc_models`), а `AiMepGraphExtractor` + `AiMepGraphCalcVerifier` и `AiCrossSourceLinker` — в проверку инженерных сетей и кросс-источниковую сверку.
- DoD: регрессионные тесты подтверждают координацию `20 А -> кабель >= 25 А` ($I_n \le I_z$), расчёт КЗ, воздуховодов, нахождение 3D-пересечения трубы с балкой в IFC с экспортом `.bcfzip` и детекцию сдвига 3D-элемента в `diff_ifc_models`.

#### W3-14 · Подключение транзакционных движков Word (`OFF04–OFF09`), авто-пересчёта `<v>` формул Excel и `crop_rect` / Vision / OCR в PDF
- Зависимости: W3-01.
- Файлы: `src/core/AiWordProEngine.*`, `src/core/AiCadOfficeEngine.cpp`, `src/core/documents/*`, `src/core/AiExcelProEngine.*`, `src/core/AiAgentService.cpp`, `src/core/AiAgentToolSchemas.cpp`, `tests/tst_AiWave3Aci.cpp`.
- Корневые дефекты: 5 движков `OFF04–OFF09` (`AiWordEditEngine`, `AiWordStructureEditor`, `AiWordReviewEngine`, `AiWordTemplateGenerator`, `AiWordPackageMerger`) не подключены к тулам агента (старый `merge_word_documents` ломает смешанную ориентацию A4+A3, `setCellTextPreservingStyle` сносит поля/закладки внутри `<w:tc>`, таблицы штампов в `header*.xml`/`footer*.xml` недоступны по индексу, замена по разбитым `<w:proofErr>` ранам пропускается); `edit_excel_document` стирает `<v>` у всех формул без пересчёта (последующее чтение видит пустые ячейки `""`), а `AiExcelFormulaEvaluator` знает лишь 21 функцию; `execReadPdfPagesTool` игнорирует уже написанный `cropNormalizedRect` и не прикладывает Vision-рендеры.
- Что сделать:
  1) Маршрутизировать операции редактирования структуры таблиц, сохранения `<w:sectPr>` при слиянии документов, чтения/принятия/отклонения Track Changes и бережной замены текста в ячейках через модули `src/core/documents/AiWord*`; добавить адресацию таблиц и ячеек штампов внутри `header*.xml` / `footer*.xml` (`scope: "headers_footers"` / `footer_table_index`) в `inspect_word_structure` и `edit_word_document`, а также починить склейку текста через `<w:proofErr>` / `<w:bookmarkStart>`.
  2) Автоматически вычислять и записывать кэши `<v>` через `AiExcelFormulaEvaluator` при каждом `build_excel_pro`, `edit_excel_document` и `recalculate_excel_formulas` (даже при пустом `edits[]`!); расширить `AiExcelFormulaEvaluator` функциями `SUMIFS`, `COUNTIFS`, `AVERAGEIF(S)`, `VLOOKUP`, `HLOOKUP`, `XLOOKUP`, `INDEX`, `MATCH`, `CEILING`, `FLOOR`, `MROUND`, `SIN/COS/TAN/ATAN/PI`, `LN/LOG10/EXP`, `CONCAT`/`TEXT`/`LEFT`/`RIGHT`/`MID` и 3D-ссылками `Sheet1:Sheet3!D10`.
  3) В `read_pdf_pages` пробросить `crop_rect` (`[x,y,w,h]` в `0..1`), `rotation_degrees`, `include_vision_images`, 2D-реконструкцию табличных строк по координатам слов и кроссплатформенный fallback на CLI `tesseract` (при наличии в системе на Linux/Windows) с автовыбором языков вместо жёсткого форсирования русского на английских даташитах.
- DoD: тесты подтверждают заполнение пустых граф штампа в `footer1.xml`, слияние A4 книжного + A3 альбомного `.docx` без потери ориентации, непустое чтение формул `=VLOOKUP(...)` / `=SUMIFS(...)` сразу после `edit_excel_document` без установленного Excel и чтение вырезанного `crop_rect` штампа PDF.

#### W3-15 · Универсальная сверка комплектов (`AiReconciliationEngine` по атрибутам, гомоглифам и погонажу) + инструменты памяти и поиска по папке
- Зависимости: W3-13, W3-14.
- Файлы: `src/core/AiReconciliationEngine.*`, `src/core/AiDeliverableEngine.*`, `src/core/AiArchiveIndex.*`, `src/core/AiChangeRegisterService.*`, `src/core/runtime/AiProjectKnowledgeIndex.*`, `src/core/AiAgentService.cpp`, `src/core/AiAgentToolSchemas.cpp`, `tests/tst_AiWave3Aci.cpp`.
- Корневые дефекты: `AiReconciliationEngine` берёт ключ DWG только из имени блока (игнорируя атрибуты `MARK`/`TYPE`/`MODEL`/`DN`), не нормализует кириллические/латинские буквы-двойники (`ВВГнг(А)` vs `ВВГнг(A)`), из-за бага `coveredSpecKeys` (`L569/604`) прячет пропавшие строки спецификации из `only_in_spec`, не сверяет метры/площади (`м`, `м²`, `м³`), а `audit_project_consistency` обрезает Word на 40 000 символах; `AiArchiveIndex`, `AiProjectKnowledgeIndex` и `AiChangeRegisterService` недоступны модели в standalone.
- Что сделать:
  1) В `AiReconciliationEngine`: формировать ключ позиции из семантических атрибутов блока (`MARK`, `POS`, `TAG`, `TYPE`, `MODEL`, `CODE`, `DN`, `МАРКА`, `ПОЗ`, `ТИП`, `НАИМЕНОВАНИЕ`) с откатом к имени блока; добавить нормализацию кириллица↔латиница для букв-двойников в технических марках; устранить скрытие `only_in_spec` через `coveredSpecKeys`; поддержать сверку погонажа и площадей/объёмов (`м`, `м²`, `м³`) по полилиниям/штриховкам DWG и количествам IFC; читать таблицы спецификаций из `.docx` полностью без отсечки на 40k символов.
  2) Открыть модели в standalone-ядре инструменты `search_workspace_files` (быстрый локальный SQLite FTS5 поиск и индексация прикреплённых папок через `AiArchiveIndex`), `manage_project_knowledge` (`upsert`/`query`/`history` поверх `AiProjectKnowledgeIndex`) и `build_revision_change_register` (`AiChangeRegisterService` с включением замечаний DWG, формул Excel и нормативов).
- DoD: тест сверки ловит расхождение на 15 разных аппаратах одного УГО-блока с атрибутами `MARK` при смешанной кириллице/латинице, не теряет 7 неразмещённых клапанов в `only_in_spec`, сверяет погонаж кабеля в метрах и находит факты через `search_workspace_files`.
- **[ВОРОТА CI после W3-15]:** дождаться полного зелёного Windows CI!

---

### ФАЗА 4: УНИВЕРСАЛЬНЫЙ TWIN, НАТИВНЫЙ 3D CSG, ЧЕСТНЫЙ HLR И МАХОВИК EVAL

#### W3-16 · Предметно-независимый Project Twin (формулы параметров, полигональные зоны, стены/проёмы в `extract_twin_from_dwg` и недеструктивный `propagate_project_changes`)
- Зависимости: W3-12, W3-14.
- Файлы: `src/core/twin/*`, `dwg_core/Spatial/TwinDwgExtractor.cs`, `tests/tst_AiTwin.cpp`.
- Корневые дефекты: `parameters` и `constraints[]` в `AiBuildingIr` лежат мёртвым JSON без вычисления формул; комнаты ограничены прямоугольниками `AiRectMm`; `projectGenericNonAec` рисует любые не-строительные `nodes[]` рядом одинаковых коробок `1200×800`; `extract_twin_from_dwg` извлекает 0 стен и 0 дверей/окон; `propagate_project_changes` пропускает `ifc`/`pdf` и затирает реальные книги `.xlsx` и записки `.docx` двухстрочными заглушками!
- Что сделать:
  1) Подключить вычисление параметрических выражений в `parameters` и геометрическую проверку `constraints[]` (`distance`, `min_clearance`, `coincident`, `equal`, `parallel`) для любых доменов; поддержать произвольные полигональные контуры `polygon_mm` у зон/помещений и честную 2D-компоновку реальных габаритов/портов `nodes[]` в не-строительных доменах.
  2) В `TwinDwgExtractor.cs` и `AiTwinDwgExtractor.cpp`: восстанавливать стены (по параллельным парным линиям/полилиниям и слоям стен с определением толщины), двери (по дугам открывания 400..1500 мм и блокам дверей) и окна с привязкой к стенам и осям.
  3) В `AiProjectTwinSync::propagateProjectChanges`: запретить затирание существующих `.xlsx` и `.docx` заглушками — обновлять только привязанные именованные таблицы/ячейки/DOCPROPERTY-поля транзакционно (создавая базовый шаблон только если файла ещё нет), а также реально пересобирать устаревшие артефакты `ifc` (`AiIfcBuilder`) и `pdf` (`publish_dwg_album`)!
- DoD: `extract_twin_from_dwg -> build_ifc_from_twin` на существующем плане создаёт модель со стенами и проёмами; `propagate_project_changes` обновляет площади/нагрузки в существующих `.xlsx`/`.docx` с сохранением пользовательских листов/разделов и пересобирает `.ifc` и `.pdf` до статуса `IN_SYNC`.

#### W3-17 · Нативные 3D CSG булевы операции в `AiParametric3dEngine`, честный 3D→2D HLR (`AiIfc2dSlicer`) и проёмы перекрытий в `AiIfcBuilder`
- Зависимости: W3-01.
- Файлы: `src/core/engineering/AiParametric3dEngine.*`, `src/core/engineering/AiIfc2dSlicer.*`, `src/core/engineering/AiIfcBuilder.*`, `src/core/engineering/AiIfc3dSceneRenderer.*`, `tests/tst_AiEng.cpp`, `tests/tst_AiTwin.cpp`.
- Корневые дефекты: нативный `build_cad_3d(mode="build_parametric")` не имеет булевых операций `subtract`/`intersect` (нельзя сделать сквозное отверстие, цековку, паз или оболочку без внешнего FreeCAD/Python); `AiIfc2dSlicer` проецирует задние закрытые рёбра прямо поверх переднего плана без Hidden-Line Removal (HLR); `AiIfcBuilder` не вырезает шахты и лестничные проёмы в плитах `IFCSLAB`, строит `hip` крышу как `gable`, а `AiIfc3dSceneRenderer` режет проёмы только по мировым X/Y AABB (ломая стены под углом).
- Что сделать:
  1) Реализовать в `AiParametric3dEngine` на чистом C++20 замкнутые (watertight manifold) 3D-булевы операции над полигональными телами (`union`, `subtract`, `intersect` на базе BSP-дерева / точного разбиения граней) + удобные операции `hole` (сквозное/глухое/с фаской/цековкой), `shell` и линейный/круговой 3D-массив.
  2) В `AiIfc2dSlicer` реализовать честный геометрический 3D HLR (проверка перекрытия сегментов треугольниками переднего плана через BVH с разбиением частично перекрытых рёбер): видимые контуры выводить на сплошной слой видимых линий, а скрытые внутренние/задние рёбра (по флагу `include_hidden_lines`, по умолчанию `true` для деталей/узлов и `false` для фасадов) — на штриховой слой невидимых линий ЕСКД/ISO/ASME!
  3) В `AiIfcBuilder` и `AiIfc3dSceneRenderer`: вырезать `IfcOpeningElement` под лестничные и инженерные шахты в плитах `IFCSLAB`, реализовать настоящую 4-скатную вальмовую геометрию для `hip` крыши и корректное вырезание проёмов в стенах/плитах под произвольным углом в локальной СК элемента.
- DoD: тест `build_cad_3d(mode="build_parametric")` строит фланец со ступицей, центральным отверстием и 6 болтовыми отверстиями по кругу через `subtract` без внешних зависимостей, нарезает 3 вида DWG с корректным разделением видимых и штриховых скрытых линий HLR; тест `AiIfcBuilder` проверяет проём лестницы в плите перекрытия и геометрию вальмовой крыши.

#### W3-18 · Headless CLI-матрица оценки моделей, честный грейдинг без костылей, стресс-пакет `universal_engineering_hard` и авто-анализатор трейсов ACI
- Зависимости: W3-05, W3-11, W3-15, W3-17.
- Файлы: `src/core/AiEvalEngine.*`, `cli/main.cpp`, `tests/tst_AiWave3Aci.cpp`.
- Корневые дефекты: нет headless CLI-запуска `AiEvalEngine` по матрице моделей; в `AiEvalEngine.cpp:5889` стоит скрытый костыль автоподстановки `eval_out_%1.*` при пропущенном `output_*`, маскирующий реальные сбои тул-коллинга; многие грейдеры проверяют лишь подстроку в ZIP-байтах и ставят `passed=true` даже при `loopBreakerBlocks > 0`; нет стресс-пресета на «грязных» больших файлах и кросс-доменных задачах без подсказок имён инструментов.
- Что сделать:
  1) Добавить в `AiCoreCheck` команды `--eval-run` (`--preset` / `--cases`, `--profile-json`, `--repeats`, `--out`) и `--eval-analyze-traces <report.json>` для полностью консольного прогона живых и mock-моделей через единый `AiAgentRunner`.
  2) Убрать тихую подмену `eval_out_%1` по умолчанию (полагаясь на честную нормализацию `W3-02` и `AiWorkspaceOverlay` `W3-04`, фиксируя метрику `schema_recovery_notes`), учитывать `loopBreakerBlocks`/`parseErrors` в скоринге эффективности и усилить грейдеры проверкой реальных вычисленных значений `<v>` в Excel, структуры OOXML/штампов Word, необрезанности всех вьюпортов DWG и HLR/3D-валидности.
  3) Добавить встроенный универсальный стресс-пресет `universal_engineering_hard` (формулировки задач строго на естественном инженерном языке БЕЗ подсказок имён инструментов: хирургическая правка плотного DWG с XRef и таблицей, 3D-деталь с отверстиями/пазами → чертёж ЕСКД с разрезом/HLR, расчёт СЛАУ рамы + протокол в Word/Excel, расчёт ЭОМ с КЗ + сверка УГО-блоков со спецификацией, многошаговое каскадное изменение проекта в PlanStaging) и автоматический классификатор узких мест трейсов (`classifyAciBottlenecks` -> JSON + Markdown сводка по типам затыков).
- DoD: `AiCoreCheck --eval-run` и `classifyAciBottlenecks` покрыты автотестами на записанных/mock транспортах (позитивный прогон + классификация всех типов ошибок ACI), а финальный полный прогон верификации на Linux и Windows CI завершается с `0 failed, 0 skipped`.
- **[ФИНАЛЬНЫЕ ВОРОТА CI после W3-18]:** дождаться полного зелёного `EngiCore Windows CI`, обновить все статусы в `docs/GOAL_WAVE3_UNIVERSAL_ACI.md` и выдать итоговый технический отчёт по всем 18 карточкам и коммитам.
