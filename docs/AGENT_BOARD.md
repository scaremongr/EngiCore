# Назначения агентов

[Границы модулей](MODULE_OWNERSHIP.md) · [Рабочие деревья и интеграция](INTEGRATION.md) · [Промт для CAD](CAD_PROMPT.md) · [Регламент автономного `/goal`](AUTONOMOUS_GOAL_PLAYBOOK.md)

| Поток | Ветка и папка | Назначение | Статус |
| --- | --- | --- | --- |
| Основной (координатор) | `main` | Приёмка PR, интеграция общих контрактов (`CMakeLists.txt`, `*.pri`, `tst_AiCore.cpp`), общий план ([NEXT_GENERATION.md](roadmap/NEXT_GENERATION.md), [FUTURE_3D_BIM_SYNC.md](roadmap/FUTURE_3D_BIM_SYNC.md)). | Активен |
| P1 · Agent UI | `main` (слито `origin/feat/p1-agent-ui`, `c8f0fb7`) | Карточки `UI01–UI03` (`AiStandaloneMainWindow`, `AiWorkspaceExplorer`, `AiCliSubscriptionBackend`, `AiChatSessionPane`, `tst_AiDrawingUi`). | **Готово (`main`)** *(проверено `-Mode All`)* |
| P2 · Plot-PDF | `main` (`43b64bd`) | Карточки `PLOT01–PLOT04`: чтение `PlotSettings` в `dwg_core`, постраничный экспорт PDF и сшивка альбомов с закладками. | **Готово (`main`)** |
| P3 · Global Core | `main` (`9f70259`) | Карточки `GLOB01–GLOB05`: слоёный системный промпт, фильтрация инструментов под стандарт/хост, ISO 5457 / ASME Y14 в `dwg_core`, интеграция `VProject`. | **Готово (`main`)** |
| P4 · CAD Benchmarks | `main` (`0ea3dad`+) | Карточка `BENCH04` в `main`; `BENCH01–03` — сложные многовидовые/многолистовые CAD-тесты, пресет `cad_hard`. | `BENCH01–03` в Волне 2 `/goal` |
| P5 · GitHub Ops | `main` (`27c70dd`) | Карточки `OPS01–OPS02`: Windows CI (`verify.ps1`, push на `main`/`feat/**`/`goal/**`), PR-шаблон, регламент агентов и `/goal`. | **Готово (`main`)** |
| P6 · Building IR & Sync | `main` (слито `84e301d`) | Карточки `SYNC01–SYNC06` (кроме `SYNC05-MECH`): 2-слойный Twin, `AiLayout2dEngine`, проектор `aec_building_v1`, `extract_twin_from_dwg`, `propagate_project_changes`, дайджест в чате. | **Влито в `main`** *(`SYNC05-MECH` в Волне 2)* |
| P7 · Next-Gen 2D CAD | `main` (слито `84e301d`) | Карточки `CADX01–CADX04`: 2D-инварианты `DrawingQualityScorer`, проектор разрезов/фасадов, каталог блоков ГОСТ/ISO/ASME, полировка GUI-редактора. | **Влито в `main`** |
| P8 · 3D OpenBIM | `main` (слито `84e301d`) | Карточки `BIM3D01–BIM3D03`: чистый C++20 `IfcBuilder` (IFC4), 2D-слайсер (`IFC → DWG`), Vision-рендер и `AiIfc3dViewerWidget`. `BIM3D04` (STEP) — в Волне 2. | **Влито (`BIM3D01–03`)**; `BIM3D04` в Волне 2 |
| P9 & Wave 2 `/goal` | `goal/wave2-orch-bench` | Волна 2: `PORT01` (.NET 8 + SkiaSharp для `dwg_core`), `UI04-3D-TWIN`, `PILOT-E2E`, `SYNC05-MECH`, `ORCH01`, `ORCH02`, `BENCH01–03`, `ORCH03`, `BIM3D04` (см. [AUTONOMOUS_GOAL_PLAYBOOK.md](AUTONOMOUS_GOAL_PLAYBOOK.md)). | **Готово к запуску `/goal`** |
| *Архив:* CAD / Planning | `feature/cad`, `docs/platform-roadmap` | Завершены и влиты в `main`. | Завершён |

## Рекомендуемая параллельность для `EngiCore` (2–3 агента на волну)

Оптимальный баланс по лимитам и минимальным конфликтам — запускать **по 2–3 параллельных агента** в изолированных ветках / PR:
- **Волна 1A (2–3 агента без пересечения файлов):** `P1 · Agent UI` (`app/*`, `src/ui/*`) + `P6 · Building IR` (`src/core/twin/*`, `tests/tst_AiTwin.cpp`) + при необходимости `P3 · Global Core` (`AiDomainGuide.*`, `src/core/intl/*`, `dwg_core/Builder|Audit`).
- **Волна 1B / Волна 2 (после влития `P6`):** `P7 · Arch CAD Macros` + `P8 · 3D OpenBIM` + `P4 · CAD Benchmarks`.

> **Важно для облачных Linux-агентов GitHub:** сборка и тесты стека (`Qt 6.10.1 MSVC 2022` + `.NET Framework 4.8`) выполняются на **Windows**. Облачный Linux-агент готовит код и PR в своей ветке, а финальная проверка запускается через [Windows CI](.github/workflows/ci-windows.yml) или локальным Windows-интегратором (`verify.ps1 -Mode All`) перед влитием в `main`.

## Как узнать, кто чем занят

Перед стартом сверить `git worktree list`, `git branch -vv` и статус нужного дерева. Назначение в таблице не означает, что процесс запущен. Для других направлений предварительно договориться о владельце, границах, уникальной ветке и каталоге. Таблицу назначений обновляет координатор. Если два чата претендуют на один участок, до согласования продолжать только независимые задачи.

Каждый параллельный поток ведёт свою запись в `docs/parallel/<поток>.md` в собственной ветке. Для CAD это `docs/parallel/CAD.md`. Зафиксировать запись при старте, обновлять при смене карточки, блокировке и перед сдачей. Основную очередь и эту таблицу для каждого обновления не править.

- Ветка, рабочая папка, базовый коммит main и текущая карточка.
- Состояние (в работе, блокировка, готово к интеграции, принято), занятые модули и ожидаемые пересечения.
- Сделанные изменения, команды и результаты проверок, оставшиеся зависимости и следующий шаг.
- Запросы к другим потокам с примером и критериями приёмки.

Из основной папки последнюю сохранённую запись можно прочитать командой `git show feature/cad:docs/parallel/CAD.md` после её первого коммита. Для срочного согласования передать запрос через пользователя или координатора. Чаты не получают автоматических уведомлений от Git.
