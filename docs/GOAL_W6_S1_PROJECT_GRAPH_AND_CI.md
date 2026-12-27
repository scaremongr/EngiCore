# Wave 6 · Stream 1 (`W6-1`) — Project Semantic Graph, Incremental Engineering CI & ACI Self-Recovery

- **Ветка:** `goal/w6-project-graph-dms-ci-and-aci`
- **Базовый коммит:** `a4c177d` (`origin/main`)
- **Зона владения файлами:**
  - Новые файлы ядра:
    - `src/core/runtime/AiProjectSemanticGraph.{h,cpp}`
    - `src/core/runtime/AiIncrementalCheckRunner.{h,cpp}`
    - `src/core/runtime/AiAciRecoveryAdvisor.{h,cpp}`
  - Существующие файлы ядра/CLI/UI:
    - `src/core/AiAgentToolSchemas.cpp`
    - `src/core/AiAgentService.{h,cpp}`
    - `src/core/AiFileBoundaryPolicy.cpp`
    - `src/core/AiToolAccessPolicy.cpp`
    - `src/core/AiDomainGuide.cpp`
    - `src/core/runtime/AiMultiTurnEvalBank.{h,cpp}`
    - `src/core/AiEvalEngine.cpp`
    - `cli/main.cpp`
    - `src/ui/AiKnowledgeBrowserWidget.{h,cpp}`
    - `src/ui/AiChangeRegisterWidget.{h,cpp}`
  - Списки сборки и тесты:
    - `CMakeLists.txt`, `src/core/AiCore.pri`, `AiCoreAll.pro`
    - `tests/tst_AiProjectGraphAndCi.cpp`, `tests/AiCoreProjectGraphTests.pro`, `tests/tst_AiWave4Product.cpp`
  - Журнал прогресса: `docs/GOAL_W6_S1_PROJECT_GRAPH_AND_CI.md`

## Очередь карточек (`W6-1-01 .. W6-1-05`)

| ID | Статус | Задача | Коммит / Проверка |
|----|--------|--------|-------------------|
| `W6-1-01` | `[x]` | `AiProjectSemanticGraph`: инкрементальный SQLite + FTS5 индексер сущностей и связей комплекта (папка + СЭД `IAiHostBridge`, DWG/DXF, XLSX, DOCX, PDF, IFC/STEP, омоглифы) | `AiCoreProjectGraphTests` 5/5 PASS (736ms) |
| `W6-1-02` | `[x]` | Impact-анализ, поиск сирот/коллизий ревизий (`search`, `impact`, `health_and_revisions`) и 1 канонический инструмент `query_project_graph` (RU_GOST `<= 50`, savings `>= 35%`) | `AiCoreProjectGraphTests` 7/7, `AiCoreWave4Tests` S203 (`RU_GOST=50`, `UNIVERSAL=46`, savings `40.5%`) & W504, `AiCoreContractTests` PASS |
| `W6-1-03` | `[x]` | `AiIncrementalCheckRunner` и `AiCoreCheck --incremental` (`--changed-file`, `--graph-db`, `--junit-xml`, `--impact`) с 100% обратной совместимостью `CLI_CHECK_CONTRACT.md` | `AiCoreProjectGraphTests` 9/9, `AiCoreTests` B06 PASS |
| `W6-1-04` | `[x]` | `AiAciRecoveryAdvisor` (`recovery_hint` + `suggested_fix_args` в `AiAgentService`) + пресет `wave6_project_graph_aci` в `AiMultiTurnEvalBank` и `AiEvalEngine` | `AiCoreProjectGraphTests` 11/11 (5.25x tool call reduction), `AiCoreAgentTests` AG12 PASS |
| `W6-1-05` | `[ ]` | UI-вкладка «Граф комплекта» в `AiKnowledgeBrowserWidget`, режим инкрементальной проверки в `AiChangeRegisterWidget`, полный набор тестов `AiCoreProjectGraphTests` и финальная верификация | — |

## Журнал выполнения

- **Старт сессии:** создана ветка `goal/w6-project-graph-dms-ci-and-aci` от `origin/main` (`a4c177d`), заведён журнал прогресса.
- **`W6-1-01` выполнен (`12c82ad`):** реализован `AiProjectSemanticGraph` (SQLite + FTS5 с fallback на LIKE), инкрементальное кэширование по `(doc_key, size, mtime_ms|fileVersionMax, sha256)`, извлечение сущностей с точными локаторами из DWG/DXF, XLSX, DOCX, PDF, IFC, STEP и `project_twin.json`, омоглифная нормализация ключей (`А/A..Х/X`), ориентированные рёбра (`defines`, `references`, `quantifies_in_spec`, `xref_depends_on`, `supersedes_rev`, `located_on_axis_or_room`), поддержка `IAiHostBridge` и `AiToolCancellation`. Зарегистрированы `CMakeLists.txt`, `src/core/AiCore.pri`, `AiCoreAll.pro`, `tests/AiCoreProjectGraphTests.pro`. `AiCoreProjectGraphTests`: 5/5 PASS (0 failed, 0 skipped).
- **`W6-1-02` выполнен (`d497632`):** добавлены аналитические запросы `search`, `analyzeImpact` (1..N-hop граф влияния с конкретным чеклистом проверок) и `checkHealthAndRevisions` (битые ссылки, неразрешённые XRef, конфликты количеств/мощностей, рассинхрон `Изм.`). Зарегистрирован ровно 1 канонический read-only инструмент `query_project_graph` в `AiAgentToolSchemas.cpp` (с компактным JSON-примером), `AiAgentService.cpp`, `AiToolAccessPolicy.cpp`, `AiFileBoundaryPolicy.cpp` и `AiDomainGuide.cpp`. Проверено: `RU_GOST=50` (`<= 50`), `UNIVERSAL=46`, экономия `40.5%` (`>= 35%`), 0 lint-ошибок, `AiCoreProjectGraphTests` 7/7 PASS, `AiCoreWave4Tests` S203 & W504 PASS, `AiCoreContractTests` PASS.
- **`W6-1-03` выполнен (`5d1915b`):** реализован `AiIncrementalCheckRunner` (`src/core/runtime/AiIncrementalCheckRunner.{h,cpp}`) с автоопределением дельты по SQLite-графу или явным `changedFiles`, вычислением замыкания затронутого подграфа, детерминированными сверками строго по затронутым узлам, экспортом JUnit XML и Markdown-отчёта. В `cli/main.cpp` добавлены флаги `--incremental`, `--changed-file`, `--graph-db`, `--junit-xml`, `--impact` с сохранением 100% контракта `CLI_CHECK_CONTRACT.md`. `AiCoreProjectGraphTests`: 9/9 PASS; `AiCoreTests` B06: 3/3 PASS. Также исправлен fallback кэша графа на `QDir::tempPath()` при пустом `tempDataDir()`.
- **`W6-1-04` выполнен:** реализован `AiAciRecoveryAdvisor` (`src/core/runtime/AiAciRecoveryAdvisor.{h,cpp}`) для мгновенной детерминированной диагностики ошибок/пустых выдач (неверный лист Excel, пустой/отсутствующий слой DWG, опечатка в `file_path`, отсутствующий `handle`, 0 совпадений по марке, неверный формат масштаба/диапазона) с добавлением `recovery_hint` + `suggested_fix_args` в `AiAgentService::executeTool` и `finalizeBackgroundTool`. Добавлен многофайловый (10 файлов) пресет `wave6_project_graph_aci` в `AiMultiTurnEvalBank` и `AiEvalEngine`. Доказано на `AiRecordedLlmTransport` сокращение числа вызовов инструментов в **5.25x** (`4` vs `21`). `AiCoreProjectGraphTests`: 11/11 PASS; `AiCoreAgentTests` AG12: 3/3 PASS.
