# W7 · Поток 1 (`w7/stream-1`) — Аудит путей исполнения (W7-1-01) и SQL/PostgreSQL слой (W7-5-01 / W7-5-04)

## 1. Паспорт потока

| Поле | Значение |
|---|---|
| Ветка | `w7/stream-1` |
| Worktree | `D:/EngiCore-w7/w7-1` |
| Базовая ревизия | `d6a3013` (`w7/integration`, W7-0-01..03) |
| Владение файлами | `docs/parallel/W7_STREAM1.md`, `qa/db/migrations/001_w7_runtime_anomalies.sql`, `qa/db/migrations/002_w7_runtime_metrics_daily.sql`, `qa/db/migrations/ROLLBACK_AND_DISABLE.md`, `qa/db/test_pg_telemetry.py` |
| Неизменяемые области | `qa/contracts/`, `tools/verify_product.ps1` (W7-0); `src/core/AiRuntimeTelemetry.*`, `src/core/AiSessionDeliverables.*` (линия GitLab `b333c33`, правило §2 `W7_ORCHESTRATOR.md`) |

### Статус карточек потока

| Карточка | Статус | Примечание |
|---|---|---|
| `W7-1-01` | **DONE** | Полная карта путей исполнения, точек входа/выхода инструментов, разделения `runId`/`sessionId` и рисков двойного счёта/пропусков (см. §2 ниже) |
| `W7-1-02..05` | **BLOCKED** | Заблокированы до синхронизации ревизии GitLab `b333c33` (`src/core/AiRuntimeTelemetry.*`, `src/core/AiSessionDeliverables.*`). Новые заглушки не создавались |
| `W7-5-01` (SQL/PG) | **DONE** | Миграция A (`001_w7_runtime_anomalies.sql`), роли, проекции `v_ai_runtime_anomalies` / `v_ai_runtime_anomalies_export`, `fn_ai_ingest_runtime_anomaly_v1`, план отката (`ROLLBACK_AND_DISABLE.md`), проверки `TEL-09`, `TEL-12`, `TEL-16` на реальном одноразовом PostgreSQL 12 |
| `W7-5-04` (SQL/PG) | **DONE** | Миграция B (`002_w7_runtime_metrics_daily.sql`), журнал квитанций `ai_runtime_metrics_batches`, `v_ai_runtime_metrics_daily`, `fn_ai_ingest_runtime_metrics_v1`, проверки `TEL-12` (batch replay) и `TEL-19` на реальном одноразовом PostgreSQL 12 |

---

## 2. W7-1-01 · Кодовая карта путей исполнения и учёта попыток

Проверены исходники:
- `src/core/runtime/AiAgentRunner.h`, `src/core/runtime/AiAgentRunner.cpp`
- `src/core/runtime/AiParallelReadScheduler.h`, `src/core/runtime/AiParallelReadScheduler.cpp`
- `src/core/runtime/AiPlanStagingService.h`, `src/core/runtime/AiPlanStagingService.cpp`
- `src/core/runtime/AiRunContext.h`, `src/core/runtime/AiRunContext.cpp`
- `src/core/AiAgentService.cpp`, `src/core/artifacts/AiWorkspaceOverlay.cpp`, `src/core/AiSessionStore.cpp`
- `src/ui/AiChatSessionPane.h`, `src/ui/AiChatSessionPane.cpp`, `src/ui/AiChatSessionPaneRunner.cpp`, `src/ui/AiChatSessionPaneStaging.cpp`, `src/ui/AiChatSessionPaneArtifacts.cpp`

### 2.1. Выбор маршрута чата: Core Runner vs Legacy Path

В `AiChatSessionPane::sendChatCompletionRequest()` (`src/ui/AiChatSessionPaneRunner.cpp:1441`):
- Флаги по умолчанию в `src/ui/AiChatSessionPane.h:759-760`: `mUseCoreAgentRunner = true`, `mForceCoreRunnerOnLiveChat = true`.
- Решение маршрутизации (`src/ui/AiChatSessionPaneRunner.cpp:1530-1532`):
  ```cpp
  const bool routeThroughCoreRunner =
      mUseCoreAgentRunner && (mCustomCoreTransport != nullptr || mForceCoreRunnerOnLiveChat);
  ```
- **Обычный чат (`routeThroughCoreRunner == true`)**:
  - Создаёт новый `AiRunContext` (`AiChatSessionPaneRunner.cpp:1557-1561`) и экземпляр `AiAgentRunner` (`:1684`) с `AiProtectedChatTransport` (`:1597`, `:1598` для субагентов).
  - Цикл шагов ведёт `AiAgentRunner::pumpLoop()` (`src/core/runtime/AiAgentRunner.cpp:912`) → `AiAgentRunner::handleModelResponse()` (`:1222`).
  - Ответы транспорта приходят через Qt-сигнал `AiLlmClient::chatFinished` на объекте `mPane` (`AiChatSessionPaneRunner.cpp:294-329`), т. е. **на главном GUI-потоке**.
- **Legacy-путь (`routeThroughCoreRunner == false`)**:
  - Отправка через `mLlmClient->sendChat(...)` напрямую, разбор вызовов через очередь `mPendingToolCalls` и `AiChatSessionPane::runNextPendingToolCall()` (`AiChatSessionPaneRunner.cpp:2656..3035`), завершение каждого вызова через `finishSingleToolCall()` (`:3459`).

### 2.2. Точная карта всех точек входа и выхода выполнения инструментов

| # | Путь / режим | Файл и строки | Поток исполнения | Проходит через `AiAgentService::executeToolInternal`? | Точка выхода / фиксации |
|---|---|---|---|---|---|
| 1 | `AiAgentRunner` · `ask_user_options` | `src/core/runtime/AiAgentRunner.cpp:1628-1655` | Вызывающий (GUI в UI) | **Да** (`:1629` → `executeTool(runCtx)`) | `WaitingInput` (`:1645`) либо `finishExecutedToolRecord` (`:1653`) |
| 2 | `AiAgentRunner` · последовательный инструмент (direct) | `src/core/runtime/AiAgentRunner.cpp:1873` | Вызывающий (**GUI в UI, включая heavy-инструменты!**) | **Да** (`mDeps.toolService->executeTool(tc.name, execArgs, mRunCtx)`) | `finishExecutedToolRecord` (`:1919`) |
| 3 | `AiAgentRunner` · последовательный инструмент (через `AiWorkspaceOverlay`) | `src/core/runtime/AiAgentRunner.cpp:1871` → `src/core/artifacts/AiWorkspaceOverlay.cpp:821, 870` | Вызывающий (GUI в UI) | **Да** (`service.executeTool(...)` на `:870`) | `finishExecutedToolRecord` (`AiAgentRunner.cpp:1919`) |
| 4 | `AiAgentRunner` · `PlanStaging` interceptor | `src/ui/AiChatSessionPaneRunner.cpp:1602-1650` → `handleToolInPlanMode` (`:1648`) | GUI | **Частично**: черновики/песочница вызывают `mService->executeTool` внутри `AiChatSessionPaneStaging.cpp:2748, 2753, 2806, 2874, 2912, 2940, 3037, 3183`; чистое откладывание (`staged_for_review`) не вызывает `executeTool` | `AiAgentRunner.cpp:1849-1852` → `finishExecutedToolRecord` (`:1919`) |
| 5 | `AiAgentRunner` · делегирование (`delegate_specialist`, `delegate_engineering_task`) | `src/core/runtime/AiAgentRunner.cpp:1665-1794` → `delegateToSpecialist` (`:735`) | Вызывающий | **Нет** для самого `delegate_*`, но **Да** для дочерних инструментов внутреннего раннера | `finishExecutedToolRecord` (`:1919`) |
| 6 | `AiAgentRunner` · параллельные чтения (`tryExecuteParallelReadBatch`) | `src/core/runtime/AiAgentRunner.cpp:1622, 2203-2357` → `AiParallelReadScheduler::executePlan` (`src/core/runtime/AiParallelReadScheduler.cpp:27-240`) | `maxConcurrency==1` (`:48-76`) и `HostThread` (`:132-174`) — **вызывающий (GUI)**; `GeneralRead`/`CadQueue` (`:198-227`) — **рабочие `QThread`** | **Да** (`AiAgentRunner.cpp:2297`: `svc->executeTool(tName, execArgs, workerCtx)`) | `finishExecutedToolRecord` (`AiAgentRunner.cpp:2341`, строго в порядке `planIndex`) |
| 7 | `AiPlanStagingService::publishApproved` (Core Plan Mode) | `src/core/runtime/AiAgentRunner.cpp:553-632` → `src/core/runtime/AiPlanStagingService.cpp:264-375` | Вызывающий | **Зависит от `applyFn`** (`:340`); в `AiChatSessionPaneRunner.cpp` колбэк `rDeps.planApplyAction` сейчас не подключён | `AiPlanPublishOutcome` (`:369-374`) |
| 8 | UI Staging · применение подтверждённого плана (`applyStagedActions`) | `src/ui/AiChatSessionPaneStaging.cpp:3669, 3739-3776` | Heavy → `QThread` (`:3750-3770`); GUI/DB → GUI (`:3775`) | **НЕТ для heavy** (`:3754` вызывает `AiAgentService::executeBackgroundTool` напрямую!); **Да** для GUI/DB (`:3775`) | `finishStagedActionStep` (`:3766`, `:3776`, `:3779`) |
| 9 | Legacy Chat · короткий инструмент / AskBeforeWrite / Autonomous | `src/ui/AiChatSessionPaneRunner.cpp:2894, 3019, 3034` | GUI | **Да** (`mService->executeTool(...)`) | `finishSingleToolCall` (`:2895, 3019, 3034, 3459`) |
| 10 | Legacy Chat · `dispatchHeavyToolAsync` | `src/ui/AiChatSessionPaneRunner.cpp:2882, 2922, 2937, 2998, 3016, 3031` → `:3113-3250` | `QThread` (`:3208`) | **НЕТ** (`:3225` вызывает `AiAgentService::executeBackgroundTool` + `:3249` `finalizeBackgroundTool`!) | `finishSingleToolCall` (после `:3250`) |
| 11 | Legacy Chat · `dispatchAsyncDbTool` | `src/ui/AiChatSessionPaneRunner.cpp:2886` → `:3083-3111` | Асинхронный worker хоста (`:3095`) либо GUI fallback (`:3108`) | **НЕТ** при успешной отправке в `executeAsyncHostReadTool` (`:3095`); **Да** только при fallback (`:3108`) | `finishSingleToolCall` (`:3104`, `:3109`) |
| 12 | Прямые UI-клики по ссылкам | `src/ui/AiChatSessionPaneArtifacts.cpp:3198-3220` | GUI | **Да** (`mService->executeTool("open_ui_view" / "get_plot_details", ...)`) | Синхронный возврат (вне `AiAgentRunner`) |

### 2.3. Параллельные чтения (`AiParallelReadScheduler`)

- Условия входа (`AiAgentRunner.cpp:2205-2249`): `enableParallelReads && calls.size() >= 2`, отсутствие не-write `toolInterceptor` и `loopGuard`, все вызовы проходят `mCatalog->validateInvocation`, `mCycleGuard`, `evaluateToolAccess` (`allowed && isEffectivelyReadOnly && !UiInteraction`).
- Разделение полос (`AiAgentRunner.cpp:2277-2288`):
  - `CadQueue` (`ManagedLocalCad`) — ограничена `maxCadConcurrency`;
  - `HostThread` (`vproject_*` или `plot_*`) — выполняется синхронно на потоке вызывающего (`AiParallelReadScheduler.cpp:132-174`);
  - `GeneralRead` — пул потоков `QThread::create` (`:198-227`) с общим лимитом `maxConcurrency`.
- Порядок результатов детерминирован по `planIndex` (`AiParallelReadScheduler.cpp:36-38, 236-238`).
- При отмене `runCtx.isCancelled()` до старта задачи (`:60, 137, 182, 207`) `workFn` **не вызывается**, результат помечается `cancelled=true` (`durationMs=0`). В `AiAgentRunner.cpp:2341` для такой задачи всё равно вызывается `finishExecutedToolRecord` — при учёте метрик важно различать физическую отмену внутри `executeTool` и предпусковую отмену в планировщике.

### 2.4. Отмена (Cancellation)

| Точка отмены | Файл и строки | Что происходит |
|---|---|---|
| Кнопка «Стоп» в UI | `src/ui/AiChatSessionPaneRunner.cpp:404-468` | Вызывает `cancelActiveToolWorker()` (`:406`, ставит `mActiveToolCancelFlag=true`, инкрементирует `mActiveToolRunToken`), отменяет `mActiveProjectTeamCancelFlag` (`:408`), вызывает `mActiveCoreRunner->cancel(stateVersion)` (`:412`), вызывает `mLlmClient->abort()` (`:416`) |
| `AiAgentRunner::cancel()` | `src/core/runtime/AiAgentRunner.cpp:648-663` | Переход `Cancelling` (`:654`), `mRunCtx.cancel()` (`:655`, `cancelToken->store(true)`), `mDeps.transport->cancel()` (`:657`), переход `Cancelled` (`:661`) |
| `AiProtectedChatTransport::cancel()` | `src/ui/AiChatSessionPaneRunner.cpp:335-365` | Отключает Qt-сигналы, вызывает `mLlmClient->abort()` (`:348`), асинхронно доставляет синтетический `cancelResp` (`error="cancelled"`) через `QTimer::singleShot(0)` (`:358-363`) |
| Внутри `AiAgentRunner` после инструмента | `src/core/runtime/AiAgentRunner.cpp:1921` | `if (isTerminalState(mState)) return;` останавливает дальнейший цикл после завершения текущего инструмента |
| Внутри `AiParallelReadScheduler` | `src/core/runtime/AiParallelReadScheduler.cpp:60, 137, 182, 207` | Незапущенные задачи завершаются с `cancelled=true`; работающие потоки получают `AiScopedRunContext` (`:49, 153, 199`) и видят `AiToolCancellation::isCancelled()` |
| Внутри `dispatchHeavyToolAsync` | `src/ui/AiChatSessionPaneRunner.cpp:3214, 3232-3237` | `AiToolCancelScope(cancelFlag.get())`; при отмене поток чистит временные файлы и не вызывает `finishSingleToolCall` (риск: **пропущенная фиксация `cancelled`** в метриках, если не учитывать отмену прямо при выходе из worker!) |

### 2.5. Разделение `runId` и `sessionId` (и формат UUID)

1. **Жизненный цикл**:
   - `mCurrentSessionId` (`src/ui/AiChatSessionPane.cpp:2440, 2735, 2958`) живёт на протяжении всей чат-сессии (множество ходов). Формат из `AiSessionStore::generateSessionId()` (`src/core/AiSessionStore.cpp:403-407`): `yyyyMMdd_HHmmss_<6 hex>`.
   - `AiRunContext::runId` (`src/core/runtime/AiRunContext.cpp:28`) создаётся заново на каждый запуск `AiAgentRunner` (в `AiChatSessionPaneRunner.cpp:1557` — на каждый ход). Формат: `run_<16 hex>`.
   - Соотношение: `1 sessionId → N runId`.
2. **Обнаруженный дефект смешения в чекпоинте**:
   - В `AiAgentRunner::exportCheckpoint(const QString &sessionId)` (`src/core/runtime/AiAgentRunner.cpp:2414-2415`):
     ```cpp
     cp.runId = mRunCtx.runId;
     cp.sessionId = sessionId.isEmpty() ? mRunCtx.runId : sessionId;
     ```
     При пустом `sessionId` туда подставляется `mRunCtx.runId`. При реализации `W7-1-02..05` запрещено опираться на `cp.sessionId` или `mRunCtx.runId` напрямую для полей телеметрии.
3. **Несовместимость с `uuid` PostgreSQL v1**:
   - Ни `AiSessionStore::generateSessionId()`, ни `AiRunContext::runId` не являются RFC 4122 UUID.
   - По контракту `W7_RUNTIME_TELEMETRY.md` §3–§4 модуль телеметрии обязан выпускать собственные случайные RFC 4122 UUID для `process_id`, `session_id` и `run_id` (и оставлять `run_id = NULL` для GUI-событий вне достоверного запуска).

### 2.6. Верификация отсутствия пропусков и двойного счёта (рекомендации для W7-1-02..05)

1. **Единый источник истины для `unit = 'tool_attempt'` — только 3 листовых стока исполнения**:
   - **Сток A**: `AiAgentService::executeToolInternal(...)` (`src/core/AiAgentService.cpp:5173`) — **после** прохождения проверки допуска (`AiToolAccessDecision::allowed == true`).
   - **Сток B**: `AiAgentService::executeBackgroundTool(...)` (вызывается из `AiChatSessionPaneRunner.cpp:3225` и `AiChatSessionPaneStaging.cpp:3754`), включая ветку отмены `cancelFlag->load()` (`AiChatSessionPaneRunner.cpp:3232`).
   - **Сток C**: `AiHostRegistry::host()->executeAsyncHostReadTool(...)` (`AiChatSessionPaneRunner.cpp:3095`), только когда `dispatched == true` (при `dispatched == false` управление идёт в Сток A на `:3108`).
2. **Что НЕЛЬЗЯ считать повторно (защита от двойного счёта)**:
   - Не инкрементировать `tool_attempt` в `AiAgentRunner::finishExecutedToolRecord()` (`AiAgentRunner.cpp:2050`), так как инструменты уже прошли через Сток A (direct `:1873`, overlay `:1871→870`, parallel `:2297`, либо `PlanStaging` черновики `:1648→2806/3037/3183`).
   - Не инкрементировать `tool_attempt` в `AiWorkspaceOverlay::executeTool()` (`AiWorkspaceOverlay.cpp:821`), так как он делегирует в Сток A (`:870`).
   - Для `delegate_specialist` / `delegate_engineering_task` (`AiAgentRunner.cpp:1665-1794`) дочерний раннер сам проходит через Сток A; обёртка делегирования не должна дублировать счётчик физических попыток.
3. **Разделение `admission` и `tool_attempt`**:
   - Все предпусковые отказы (`AiRunContext::validate` на `AiAgentService.cpp:5085`, `AiToolCatalog::validateInvocation` на `AiAgentRunner.cpp:1797`, `AiCycleAndNoOpGuard` на `:1808`, `AiToolLoopGuard` на `:1812`, `evaluateToolAccess` на `AiAgentService.cpp:5179` и `AiChatSessionPaneRunner.cpp:2712`, отказ пользователя в `confirmToolCall` на `AiChatSessionPaneRunner.cpp:1636, 1665, 2915, 2926, 3010, 3025`) фиксировать строго как `unit = 'admission'` (`denied`), с `denied = 0` для `unit = 'tool_attempt'`.
4. **Важная находка для `gui_thread_heavy_tool` и `gui_stall`**:
   - При активном по умолчанию `routeThroughCoreRunner == true` (`AiChatSessionPane.h:759-760`) последовательные вызовы инструментов в `AiAgentRunner.cpp:1873` выполняются **синхронно на главном GUI-потоке** (в отличие от legacy-ветки `dispatchHeavyToolAsync`). Инструменты с `AiAgentService::isHeavyBackgroundTool(tc.name) == true` в этом маршруте будут закономерно срабатывать в детекторе `gui_thread_heavy_tool` (и при длительности ≥600 мс — `gui_stall`), что необходимо учитывать при разборе `TEL-15` и `PQA-02`.
