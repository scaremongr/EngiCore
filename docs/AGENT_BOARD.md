# Назначения агентов

### W8 · Стенд качества результата

Прототип в отдельных ветках `w8/product-quality` и `w8/vproject-quality`. Следующему интегратору взять W8-R1-01. [Распределение работы](W8_ORCHESTRATOR.md) и [журнал](parallel/W8.md). Историческая запись W7 ниже не отражает состояние параллельных веток.

### W7 · Запланировано, исполнители ещё не назначены

[Оркестратор](W7_ORCHESTRATOR.md) · [этапы, владельцы и порядок включения](GOAL_W7_PRODUCT_QUALITY.md). Координатор начинает с W7-0-01. После фиксации единой базы и контрактов первая группа берёт W7-1-01, W7-2-01 и W7-3-01. Журналы и фактические назначения создаются при запуске.

[Границы модулей](MODULE_OWNERSHIP.md) · [Рабочие деревья и интеграция](INTEGRATION.md) · [Промт для CAD](CAD_PROMPT.md) · [Регламент автономного `/goal`](AUTONOMOUS_GOAL_PLAYBOOK.md)

### Волны 1 и 2: закрыты

| Поток | Ветка и папка | Назначение | Статус |
| --- | --- | --- | --- |
| Основной (координатор) | `main` | Приёмка PR, интеграция общих контрактов (`CMakeLists.txt`, `*.pri`, `tst_AiCore.cpp`), общий план ([NEXT_GENERATION.md](roadmap/NEXT_GENERATION.md), [FUTURE_3D_BIM_SYNC.md](roadmap/FUTURE_3D_BIM_SYNC.md)). | Активен |
| P1 · Agent UI | `main` (слито `origin/feat/p1-agent-ui`, `a2dfaf0`) | Карточки `UI01–UI03` (`AiStandaloneMainWindow`, `AiWorkspaceExplorer`, `AiCliSubscriptionBackend`, `AiChatSessionPane`, `tst_AiDrawingUi`). | **Готово (`main`)** *(проверено `-Mode All`)* |
| P2 · Plot-PDF | `main` (`3f58583`) | Карточки `PLOT01–PLOT04`: чтение `PlotSettings` в `dwg_core`, постраничный экспорт PDF и сшивка альбомов с закладками. | **Готово (`main`)** |
| P3 · Global Core | `main` (`75ab535`) | Карточки `GLOB01–GLOB05`: слоёный системный промпт, фильтрация инструментов под стандарт/хост, ISO 5457 / ASME Y14 в `dwg_core`, интеграция `VProject`. | **Готово (`main`)** |
| P4 · CAD Benchmarks | `main` (`1c0cee4`) | Карточки `BENCH01–BENCH04`: сложные многовидовые/многолистовые CAD-тесты, пресет `cad_hard`, трейс-оптимизация. | **Готово (`main`)** |
| P5 · GitHub Ops | `main` (`f36ee6a`) | Карточки `OPS01–OPS02`: Windows + Linux CI (`verify.ps1`, push на `main`/`feat/**`/`goal/**`), PR-шаблон, регламент агентов и `/goal`. | **Готово (`main`)** |
| P6 · Building IR & Sync | `main` (`1c0cee4`) | Карточки `SYNC01–SYNC06`: 2-слойный Twin, `AiLayout2dEngine`, проекторы `aec_building_v1` и `mech_assembly_v1`, `extract_twin_from_dwg`, `propagate_project_changes`, дайджест в чате. | **Готово (`main`)** |
| P7 · Next-Gen 2D CAD | `main` (`5645d7d`) | Карточки `CADX01–CADX04`: 2D-инварианты `DrawingQualityScorer`, проектор разрезов/фасадов, каталог блоков ГОСТ/ISO/ASME, полировка GUI-редактора. | **Готово (`main`)** |
| P8 · 3D OpenBIM | `main` (`1c0cee4`) | Карточки `BIM3D01–BIM3D04`: чистый C++20 `IfcBuilder` (IFC4), 2D-слайсер (`IFC → DWG`), Vision-рендер, `AiIfc3dViewerWidget` и опциональный STEP/IGES CLI-адаптер. | **Готово (`main`)** |
| P9 & Wave 2 `/goal` | `main` (слито `1c0cee4`) | Волна 2 полностью закрыта: `PORT01` (.NET 8/net48 + SkiaSharp + Linux CI), `UI04-3D-TWIN`, `PILOT-E2E`, `SYNC05-MECH`, `ORCH01`, `ORCH02`, `BENCH01–03`, `ORCH03`, `BIM3D04` (см. [AUTONOMOUS_GOAL_PLAYBOOK.md](AUTONOMOUS_GOAL_PLAYBOOK.md)). | **Готово (`main`)** |
| *Архив:* CAD / Planning | `feature/cad`, `docs/platform-roadmap` | Завершены и влиты в `main`. | Завершён |

### Волна 3 · Universal ACI: закрыта

Все карточки `W3-01–W3-18` выполнены и находятся в `main` (`1418a72`). Журнал: [GOAL_WAVE3_UNIVERSAL_ACI.md](GOAL_WAVE3_UNIVERSAL_ACI.md).

Итог: единый `AiAgentRunner`, MCP-сервер `AiCoreCheck --mcp`, сессии `DwgEditSession`, привязки по осям и `#HANDLE`, `AiEngineeringSolver`, универсальная сверка и Project Twin, булевы операции 3D, проверка на Linux.

### Волна 4: закрыта

Все шесть потоков влиты в `main`, интеграционные правки в `14640e8`.

| Поток | Ветка | Результат | Журнал |
| --- | --- | --- | --- |
| W4-1 · SDK и релизы | `goal/w4-sdk-and-releases` | Архивы `AiCore SDK`, `AiHostScopeGuard`, эмулятор СЭД, `release.yml` | [S1](GOAL_W4_S1_SDK_RELEASE.md) |
| W4-2 · Агент и UX | `goal/w4-agent-core-and-ux` | `AiAgentRunner` в живом чате, единый `PlanStaging`, рендер DOCX и XLSX, «Было → Стало» | [S2](GOAL_W4_S2_AGENT_UX.md) |
| W4-3 · CAD и 3D | `goal/w4-cad-3d-industrial` | Авто-лупа, динамические блоки, материалы, STEP AP214, разрезы из 3D | [S3](GOAL_W4_S3_CAD_3D.md) |
| W4-4 · Транспорт моделей | `goal/w4-llm-transport-and-cli-vision` | Подписи размышлений, изображения в CLI-подписках, устойчивость к ошибкам API | [S4](GOAL_W4_S4_LLM_TRANSPORT.md) |
| W4-5 · PDF и Excel | `goal/w4-pdf-excel-deliverables` | Таблицы PDF, Redline-Diff, PDF → DXF, формулы Excel, сборка томов | [S5](GOAL_W4_S5_PDF_EXCEL.md) |
| W4-6 · Приложение и BIM | `goal/w4-standalone-workbench-and-3d-bim` | Мастер первого запуска, живой предпросмотр, 3D-инспектор, DWG → Twin, IFC4 | [S6](GOAL_W4_S6_WORKBENCH_BIM.md) |

### Волна 5: ожидает слияния

Состояние на 2026-12-26. Статусы потоков 1–3 взяты из журналов в их ветках.

| Поток | Ветка | Назначение | Статус |
| --- | --- | --- | --- |
| W5-1 · Схемы инструментов | `goal/w5-aci-unification-and-eval` | Возможности Волны 4 в схемах чата и MCP, пресет `wave4_industrial` | Карточки закрыты, не слито |
| W5-2 · Сканы и облака точек | `goal/w5-raster-scan-to-cad-and-pointcloud` | Скан → DXF, планы и профили из LAS, PLY, XYZ | Карточки закрыты, не слито |
| W5-3 · Чат и студии | `goal/w5-ui-refactor-and-studios` | Разделение `AiChatSessionPane`, сравнение PDF и 3D | Карточки закрыты, не слито |
| W5-4 · Документация и релиз | `goal/w5-docs-demos-and-v1-release` | README, руководство по SDK, демо-проекты, архивы 1.0.0 | См. [журнал](GOAL_W5_S4_RELEASE_DOCS.md) |

После слияния W5-1 убрать из `README.md`, `README.en.md` и `docs/RELEASE_NOTES_1.0.0.md` ограничения про PDF и `mates[]`.

## Параллельная работа

- Запускайте 2–4 потока с непересекающимися файлами. Границы записывайте в журнал потока до первой правки.
- Общие файлы (`CMakeLists.txt`, `*.pri`, `*.pro`, `tools/verify*`) меняйте точечно, только для регистрации новых единиц.
- Сборка и тесты работают на Windows и Linux. На Linux запускайте `tools/verify_linux.sh`. Конфигурацию MSVC и .NET Framework 4.8 проверяет [Windows CI](../.github/workflows/ci-windows.yml).
- Команды и ворота CI описаны в [VERIFICATION_AND_CI.md](VERIFICATION_AND_CI.md).

## Как узнать, кто чем занят

Перед стартом сверить `git worktree list`, `git branch -vv` и статус нужного дерева. Назначение в таблице не означает, что процесс запущен. Для других направлений предварительно договориться о владельце, границах, уникальной ветке и каталоге. Таблицу назначений обновляет координатор. Если два чата претендуют на один участок, до согласования продолжать только независимые задачи.

Каждый параллельный поток ведёт свою запись в `docs/parallel/<поток>.md` в собственной ветке. Для CAD это `docs/parallel/CAD.md`. Зафиксировать запись при старте, обновлять при смене карточки, блокировке и перед сдачей. Основную очередь и эту таблицу для каждого обновления не править.

- Ветка, рабочая папка, базовый коммит main и текущая карточка.
- Состояние (в работе, блокировка, готово к интеграции, принято), занятые модули и ожидаемые пересечения.
- Сделанные изменения, команды и результаты проверок, оставшиеся зависимости и следующий шаг.
- Запросы к другим потокам с примером и критериями приёмки.

Из основной папки последнюю сохранённую запись можно прочитать командой `git show feature/cad:docs/parallel/CAD.md` после её первого коммита. Для срочного согласования передать запрос через пользователя или координатора. Чаты не получают автоматических уведомлений от Git.
