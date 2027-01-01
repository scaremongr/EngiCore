# W9 · Запуск, оркестрация и передача

[Карточки, контракты, критерии](GOAL_W9_MULTIDISCIPLINE_HOUSE.md) · [Журнал прогресса](parallel/W9.md)

## Стартовое поручение

> Продолжай W9 с `W9-R0-01` по `docs/GOAL_W9_MULTIDISCIPLINE_HOUSE.md`. Сначала прочти `AGENTS.md` корня `vproject`, `docs/GOAL_W9_MULTIDISCIPLINE_HOUSE.md`, `docs/W9_ORCHESTRATOR.md` и `docs/parallel/W9.md`. Работай в отдельной ветке `w9/multidiscipline-house` (`ai_core`) и при необходимости `w9/vproject-house-lib` (`vproject`). Не трогай рабочую БД, пользовательские настройки и запущенный `VProject.exe`. Каждую карточку веди по схеме RED → GREEN → независимая проверка → отдельный коммит → запись в `docs/parallel/W9.md`. Начни с базового прогона `W9-R0-01`, чтобы зафиксировать честную точку отсчёта ДО изменений движка.

---

## Стратегия веток и изоляции

- **Базовая пара коммитов:** `ai_core` `d756345` (`main`) и `vproject` `e14a50cf3` (`ai-agent-integration`).
- **Ветки W9:**
  - `ai_core`: `w9/multidiscipline-house` (основная разработка IR, решателей, проекций, цикла агентов и Vision-ревью).
  - `vproject`: `w9/vproject-house-lib` (только когда подключаются адаптер библиотеки узлов хоста, UI-доска в сборке VProject или обновление gitlink/DLL).
- При параллельном запуске нескольких потоков выделять **отдельные worktree** и не запускать две сборки в одном каталоге.
- Не трогать `.vscode/` и `third_party/qcustomplot/`.

---

## Как разделить работу по потокам

| Поток | Владение файлами | Карточки | Зависимости |
|---|---|---|---|
| **S0 · Интегратор и эталон** | `examples/house_2f_w9/`, `AiEvalEngine.cpp` (кейс `w9_house_baseline`), `docs/parallel/W9.md`, итоговые прогоны | `W9-R0-01`, `W9-R4-02` | старт сразу |
| **S1 · Модель и патчи (IR)** | `src/core/twin/AiBuildingIr.*`, `AiProjectTwinSync.*`, `AiBcfIssueExporter.*`, схемы `apply_twin_patch` / `coordination_requests` | `W9-R1-01` → `W9-R1-02` → `W9-R1-03` | после `R0-01` |
| **S2 · 3D/2D Решатели** | `src/core/engineering/AiMepAutoRouter.*` (новый), `AiMepGraphCalcVerifier.*`, `AiIfcBuilder.*` (расширение КР после S1) | `W9-R2-01` | после `R1-02`, `R1-03` |
| **S3 · Проекции и библиотека** | `src/core/twin/AiTwinDwgProjector.*`, `AiAnnotationDeconflictor.*` (новый), `AiStandardLibraryRegistry.*` (новый), `resources/` | `W9-R2-02`, `W9-R2-03` | `R2-02` после `R1-03`/`R2-01`; `R2-03` можно параллельно `R2-01` |
| **S4 · Координатор и Vision-QA** | `src/core/runtime/AiSpecialistDelegator.*`, `AiRunCheckpointStore.*`, `AiSheetVisualReviewer.*` (новый) | `W9-R3-01` → `W9-R3-02` | после `R1-01`, `R2-01`, `R2-02` |
| **S5 · UI-доска и независимый QA** | `src/ui/` (опциональная панель разделов), `tests/`, `artifacts/qa/w9_*` | `W9-R3-03`, `W9-R4-01` | `R3-03` после `R3-01`; `R4-01` после `R3-02`/`R3-03` |

> **Правило единого владельца:** два потока никогда не правят одновременно `AiBuildingIr.*`, `AiAgentService.cpp`, `AiAgentToolSchemas.cpp` или `tst_AiCorePart3.cpp` (файлы >500 КБ редактировать только Python-скриптом с проверкой размера байт).

---

## Граф зависимостей

```mermaid
flowchart LR
    R0["W9-R0-01: Базовый дом ДО W9"] --> R11["W9-R1-01: Владение и apply_twin_patch"]
    R11 --> R12["W9-R1-02: coordination_requests / BCF"]
    R11 --> R13["W9-R1-03: КР в Building IR + IFC"]
    R12 --> R21["W9-R2-01: AiMepAutoRouter (3D)"]
    R13 --> R21
    R13 --> R23["W9-R2-03: Реестр типовых узлов"]
    R21 --> R22["W9-R2-02: Сети/КР на DWG (T4) + подписи"]
    R22 --> R31["W9-R3-01: Цикл увязки и чекпоинты"]
    R23 --> R31
    R31 --> R32["W9-R3-02: AiSheetVisualReviewer (Vision)"]
    R31 --> R33["W9-R3-03: Опциональная доска в UI"]
    R32 --> R41["W9-R4-01: Независимый QA (R0 vs W9)"]
    R33 --> R41
    R41 --> R42["W9-R4-02: Отчёт владельцу"]
```

---

## Команды проверки

```powershell
# 1. Базовый и регрессионный QA-гейт (всегда после UI / DWG / PDF / Office правок)
powershell -ExecutionPolicy Bypass -File c:\2_WORK\vproject\tools\run_user_qa.ps1 -Config Debug

# 2. Живой прогон эталонного дома (после добавления w9_house_baseline в AiEvalEngine)
powershell -ExecutionPolicy Bypass -File c:\2_WORK\vproject\tools\run_live_eval.ps1 -Cases w9_house_baseline -Provider codex_cli -SkipBuild

# 3. Точечный прогон twin / audit тестов в ai_core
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
- **Счётчики** (пройденные/пропущенные проверки, `hard_clashes`, `DrawingQualityScorer`, `maxStallMs` для UI);
- **Визуальный осмотр** (имена просмотренных PNG-листов и замечания, если есть);
- **Открытые риски** и следующую карточку.
