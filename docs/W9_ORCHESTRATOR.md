# W9 · Запуск, оркестрация и передача

[Карточки, контракты, критерии](GOAL_W9_COMPLEX_ENGINEERING_PLATFORM.md) · [Журнал прогресса](parallel/W9.md)

## Стартовое поручение

> Продолжай W9 с `W9-R0-01` по `docs/GOAL_W9_COMPLEX_ENGINEERING_PLATFORM.md`. Сначала прочти `AGENTS.md` корня `vproject`, `docs/GOAL_W9_COMPLEX_ENGINEERING_PLATFORM.md`, `docs/W9_ORCHESTRATOR.md` и `docs/parallel/W9.md`. Работай в отдельной ветке `w9/complex-engineering-core` (`ai_core`) и при необходимости `w9/vproject-component-lib` (`vproject`). Помни: ядро W9 должно быть **доменно-независимым** и работать **последовательно по стадиям по умолчанию (`max_concurrency = 1`)** с чистым контекстом из `project_twin.json`; выборочная параллельность — только опция для независимых листовых пакетов. `B1` (`aec_building_v1`) и `B2` (`mech_assembly_v1`) — два равноправных приёмочных бенчмарка универсальности. Не трогай рабочую БД, пользовательские настройки и запущенный `VProject.exe`. Каждую карточку веди по схеме RED → GREEN → независимая проверка → отдельный коммит → запись в `docs/parallel/W9.md`. Начни с базовых прогонов `W9-R0-01` (`B1` и `B2`), чтобы зафиксировать честную точку отсчёта ДО изменений движка.

### Standalone-режим (только `ai_core`, без `vproject`)

Если облачный агент работает **только с репозиторием `ai_core`** (например, через GitHub, без доступа к `vproject` и `agy`), добавь в стартовое поручение следующий абзац:

> Работаешь standalone только в репозитории `ai_core` (без доступа к `vproject` и `agy`). Вместо `vproject/AGENTS.md` и `tools/run_user_qa.ps1` используй корневой `AGENTS.md` и `tools/verify_linux.sh` (Linux) или `tools/verify.ps1` (Windows), обязательно поддерживая паритет `CMakeLists.txt` и `*.pri`. Интеграцию с библиотекой компонентов VProject в `W9-R2-03` реализуй на уровне контракта `IAiHostBridge` и mock-теста. При отсутствии живых ключей/`agy` выполняй `W9-R0-01` и `W9-R4-01` на детерминированных прогонах `B1`/`B2` и тестах `AiCoreTests`/`AiCoreUiTests`.

Что останется выполнить локально при интеграции в `vproject`:
1. Подключить реальный адаптер библиотеки компонентов хоста в `qt/AiLib` к новому методу `IAiHostBridge` (из `W9-R2-03`).
2. Прогнать интеграционные проверки уровня `vproject`: `tools/run_user_qa.ps1 -Config Debug` и `AiLibTests.exe` (анти-сиротство инструментов хоста), скопировать Debug DLL в `BUILDSd\bin64\exe\`.
3. Выполнить целевые живые прогоны `run_live_eval.ps1 -Provider agy` для `R0` и `R4` (если в облаке не было авторизованного `agy` / API-ключей).

---

## Стратегия веток и изоляции

- **Базовая пара коммитов:** `ai_core` `d04fa9d` (`main`) и `vproject` `69255d048` (`ai-agent-integration`).
- **Ветки W9:**
  - `ai_core`: `w9/complex-engineering-core` (ядро IR, `apply_twin_patch`, `interface_requests`, 3D/2D-решатели, библиотека компонентов, стадийный конвейер с чекпоинтами, визуальное ревью).
  - `vproject`: `w9/vproject-component-lib` (только когда подключается опциональный адаптер библиотеки компонентов хоста через `IAiHostBridge`, панель прогресса стадий в сборке VProject или обновление gitlink/DLL).
- При параллельном запуске нескольких потоков разработки выделять **отдельные worktree** и не запускать две сборки в одном каталоге.
- Не трогать `.vscode/` и `third_party/qcustomplot/`.

---

## Как разделить работу по потокам разработки

| Поток | Владение файлами | Карточки | Зависимости |
|---|---|---|---|
| **S0 · Интегратор и эталоны** | `examples/bench_b1_aec_house/`, `examples/bench_b2_mech_module/`, `AiEvalEngine.cpp`, `docs/parallel/W9.md`, итоговые срезы `R0`/`R4` | `W9-R0-01`, `W9-R4-02` | старт сразу |
| **S1 · Модель и контракты (IR)** | `src/core/twin/AiBuildingIr.*`, `AiProjectTwinSync.*`, `AiBcfIssueExporter.*`, схемы `apply_twin_patch` / `interface_requests` / `ports` / `constraints`, доменные проекции `aec_building_v1` & `mech_assembly_v1` | `W9-R1-01` → `W9-R1-02` → `W9-R1-03` | после `R0-01` |
| **S2 · 3D-маршрутизатор** | `src/core/engineering/AiSpatial3dRouter.*` (новый), `AiMepGraphCalcVerifier.*`, `AiIfcBuilder.*` / STEP AP214 экспортёр (после S1) | `W9-R2-01` | после `R1-02`, `R1-03` |
| **S3 · 2D-компоновка, проекции и библиотека** | `src/core/engineering/AiLayout2dEngine.*`, `src/core/twin/AiTwinDwgProjector.*`, `AiAnnotationDeconflictor.*` (новый), `AiComponentLibraryRegistry.*` (новый), `resources/` | `W9-R2-02`, `W9-R2-03` | `R2-02` после `R1-03`/`R2-01`; `R2-03` можно параллельно `R2-01` |
| **S4 · Стадийный конвейер и Visual-QA** | `src/core/runtime/AiSpecialistDelegator.*`, `AiRunCheckpointStore.*`, `AiArtifactVisualReviewer.*` (новый) | `W9-R3-01` → `W9-R3-02` | после `R1-01`, `R2-01`, `R2-02` |
| **S5 · UI-панель стадий и независимый QA** | `src/ui/` (опциональная доменно-независимая панель прогресса `work_packages`), `tests/`, `artifacts/qa/w9_*` | `W9-R3-03`, `W9-R4-01` | `R3-03` после `R3-01`; `R4-01` после `R3-02`/`R3-03` |

> **Правило единого владельца:** два потока разработки никогда не правят одновременно `AiBuildingIr.*`, `AiAgentService.cpp`, `AiAgentToolSchemas.cpp`, `AiEvalEngine.cpp` или `tst_AiCorePart3.cpp` (файлы >500 КБ редактировать только Python-скриптом с проверкой размера байт).

---

## Граф зависимостей

```mermaid
flowchart LR
    R0["W9-R0-01: База B1 (AEC) + B2 (Mech)"] --> R11["W9-R1-01: owner_scope + apply_twin_patch"]
    R11 --> R12["W9-R1-02: interface_requests + BCF"]
    R11 --> R13["W9-R1-03: 3D, ports, constraints + IFC4/STEP"]
    R12 --> R21["W9-R2-01: AiSpatial3dRouter (3D)"]
    R13 --> R21
    R13 --> R23["W9-R2-03: AiComponentLibraryRegistry"]
    R21 --> R22["W9-R2-02: Layout2d + DWG T4 + Deconflictor"]
    R22 --> R31["W9-R3-01: Стадийный конвейер (seq default) + чекпоинты"]
    R23 --> R31
    R31 --> R32["W9-R3-02: AiArtifactVisualReviewer (2D+3D)"]
    R31 --> R33["W9-R3-03: UI-панель стадий проекта"]
    R32 --> R41["W9-R4-01: Независимый QA (B1 + B2, R0 vs W9)"]
    R33 --> R41
    R41 --> R42["W9-R4-02: Отчёт: seq vs selective-parallel"]
```

---

## Команды проверки

```powershell
# 1. Базовый и регрессионный QA-гейт (всегда после UI / DWG / PDF / Office правок)
powershell -ExecutionPolicy Bypass -File c:\2_WORK\vproject\tools\run_user_qa.ps1 -Config Debug

# 2. Живые прогоны обоих приёмочных бенчмарков B1 (AEC) и B2 (Mech/Plant)
#    (после добавления кейсов в AiEvalEngine в рамках W9-R0-01)
powershell -ExecutionPolicy Bypass -File c:\2_WORK\vproject\tools\run_live_eval.ps1 -Cases w9_b1_aec_house -Provider agy -SkipBuild
powershell -ExecutionPolicy Bypass -File c:\2_WORK\vproject\tools\run_live_eval.ps1 -Cases w9_b2_mech_module -Provider agy -SkipBuild

# 3. Точечный прогон twin / audit / deliverables тестов в ai_core
$env:PATH = "C:\2_WORK\vproject\ai_core\build\bin\debug;C:\Qt\6.10.1\msvc2022_64\bin;$env:PATH"
$env:QT_QPA_PLATFORM = "offscreen"
$env:QT_QPA_FONTDIR = "C:\Windows\Fonts"
$env:AICORE_DWG_CORE = "C:\2_WORK\vproject\BUILDSd\bin64\exe\AiDwgCore\AiDwgCore.exe"
C:\2_WORK\vproject\ai_core\build\bin\debug\AiCoreTests.exe testQuota03ToolCatalogBudgetAndDigests testDeliverablesDistinctLocalRootsAndPqa01Restore

# 4. Анти-сиротский инвариант VProject + ai_core (после добавления новых инструментов)
$env:PATH = "C:\2_WORK\vproject\BUILDSd\bin64\exe;C:\Qt\6.10.1\msvc2022_64\bin;$env:PATH"
C:\2_WORK\vproject\qt\AiLibTests\debug\AiLibTests.exe testEngiCoreFullHostBridgeIntegration testFriendlyToolNamesCoverage
```

## Формат отчёта по каждой карточке

На выходе по каждой завершённой карточке в `docs/parallel/W9.md` фиксировать:
- **SHA** коммита (и gitlink, если обновлялся `vproject`);
- **RED → GREEN** (точная команда, результат до и после);
- **Счётчики по обоим бенчмаркам (`B1` и `B2`, если применимо)** (`hard_clashes`, нарушения `constraints[]`, `DrawingQualityScorer`, токены/время, `maxStallMs` для UI);
- **Визуальный осмотр** (имена просмотренных 2D PNG-листов / 3D-рендеров и замечания);
- **Открытые риски** и следующую карточку.
