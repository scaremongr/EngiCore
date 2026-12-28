# W7 · Журнал координатора (W7-0)

Обновлено: 2026-12-28
Ветка интеграции: `w7/integration` (`D:/EngiCore-w7/integ`)
Базовая ревизия `main`: `277267f` (`origin/main`, расхождение `0 0`, не изменялась)
Режим запуска: **Режим B** (с явным разделением проверенных и заблокированных уровней).

## W7-0-01 · Инвентаризация среды, веток и блокеров

| Репозиторий / линия | Фактический путь / URL | SHA / ветка | Статус |
|---|---|---|---|
| AiCore (GitHub `origin`) | `C:/1_WORK/EngiCore` (`https://github.com/scaremongr/EngiCore.git`) | `main` = `277267f` (`origin/main`, `0 0`) | Доступен, чистый |
| AiCore (GitLab `main` с Flight Recorder) | Не подключён на данной машине | Ожидалась `b333c33` (`621ed69`) | **BLOCKED**: отсутствуют `src/core/AiRuntimeTelemetry.*`, `src/core/AiSessionDeliverables.*`, `tests/fixtures/ux_regressions/ten_turn_deliverable_replay.json` и 4 базовых QTest |
| VProject (`ai-agent-integration`) | Отсутствует на данной машине | Ожидалась `9f126521` | **BLOCKED**: репозиторий хоста недоступен локально |

**Инструментарий:** Windows 11 x64, Qt `C:/Qt/6.9.1/msvc2022_64`, Visual Studio 18 Community, CMake, .NET, Python 3.13.14, PowerShell 5.1, PostgreSQL 12 (`C:/Program Files/PostgreSQL/12/bin/{initdb,pg_ctl,psql}.exe`), Docker.

## Интегрированные потоки (worktree, ветки, SHA)

| Поток | Ветка | Worktree | Финальный SHA | Карточки | Статус |
|---|---|---|---|---|---|
| W7-0 · Координатор | `w7/integration` | `D:/EngiCore-w7/integ` | текущая HEAD | W7-0-01, W7-0-02, W7-0-03, W7-0-04 (кандидат) | Интегрировано |
| W7-1 + W7-5(SQL) · Исполнитель A | `w7/stream-1` | `D:/EngiCore-w7/w7-1` | `e6ba05b` (слит `13f68a4`) | W7-1-01, W7-5-01 (SQL/PG), W7-5-04 (SQL/PG) | **PASS** (PG12 8/8) |
| W7-2 · Исполнитель B (этап II) | `w7/stream-2` | `D:/EngiCore-w7/w7-2` | `870d7a7` (слит `01770ce`) | W7-2-01..03 (внешний UIA-контроллер и фикстура) | **PASS** (harness) / **BLOCKED** (`AiEngineer.exe` не собран) |
| W7-3 · Исполнитель B (этап I) | `w7/stream-3` | `D:/EngiCore-w7/w7-3` | `80b0a69` (слит `6d267fa`) | W7-3-01, W7-3-02, W7-3-03 | **PASS** (4/4 PQA, 6/6 мутаций, 11/11 loopback) |
| W7-4 · Исполнитель C | `w7/stream-4` | `D:/EngiCore-w7/w7-4` | `5d745e5` (слит `a4861ec`) | W7-4-01, W7-4-02, W7-4-03 (контрактный корпус) | **PASS** (4/4 дефектов, 0 FP, 100% evidence_refs) |

## Состояние карточек очереди W7

| Карточка | Статус | Доказательство / причина блокировки |
|---|---|---|
| W7-0-01 | **DONE** | `docs/parallel/W7_COORDINATOR.md` |
| W7-0-02 | **DONE** | `qa/contracts/*`, `validate_contracts.py --self-test` PASS |
| W7-0-03 | **DONE** | `tools/verify_product.ps1` (позитивный и негативный шлюзы проверены) |
| W7-0-04 | **PARTIAL** | Кандидат `w7/integration` собран и проверен по `Contracts, Db, Replay, Evidence`; C++ QTest/EXE и CI-правила ожидают синхронизации GitLab `b333c33` |
| W7-0-05 | **BLOCKED** | Требуется пара сборок AiCore (с GitLab `b333c33`) + VProject (`9f126521`) |
| W7-1-01 | **DONE** | `docs/parallel/W7_STREAM1.md` (3 физических стока инструментов, GUI-поток для тяжёлых инструментов в Core Runner, формат `runId`/`sessionId`) |
| W7-1-02..05 | **BLOCKED** | Требуется ревизия GitLab `b333c33` с `src/core/AiRuntimeTelemetry.*` и `src/core/AiSessionDeliverables.*` (не переписывать с нуля по правилу `W7_ORCHESTRATOR.md` §2) |
| W7-2-01..03 | **PARTIAL** | Внешний UIA-контроллер (`qa/gui/uia_driver.ps1`, `run_gui_pqa.py`) проверен на Windows 11 (`3840x2160`, 150% DPI, PQA-03 hide/restore, PQA-02 latency `max=8.06ms` и детектор 700ms stall `713.14ms`, рестарт процесса); прогон против собранного `AiEngineer.exe` **BLOCKED** до сборки EXE |
| W7-3-01..03 | **DONE** | `qa/replay/loopback_server.py` (11/11), `qa/oracles/document_oracles.py`, `qa/scenarios/run_replay_suite.py` (4/4 PQA-01/04/05/08, 6/6 мутаций, shrinker 10→2) |
| W7-4-01..03 | **DONE (contract)** | `qa/evidence/packager.py` (5/5), `qa/analysis/qa_cli.py` (14/14 security/injection/budget), `eval_qa_agent.py` (4/4 скрытых дефектов, 0 FP, 100% `evidence_refs`); Live LLM QA — **NOT RUN** |
| W7-5-01, W7-5-04 (SQL/PG) | **DONE (SQL/PG)** | `qa/db/migrations/001_w7_runtime_anomalies.sql`, `002_w7_runtime_metrics_daily.sql`, `ROLLBACK_AND_DISABLE.md`, `test_pg_telemetry.py` — **8/8 PASS** на одноразовом кластере PostgreSQL 12 (TEL-09, 12, 16, 19, `ai_audit_log` не затронут) |
| W7-5-02, 5-03, 5-05 (VProject C++/UI) | **BLOCKED** | Требуется репозиторий VProject `ai-agent-integration` (`9f126521`) и интеграция с `AiCore` (GitLab `b333c33`) |

## Следующие разблокированные шаги после снятия блокеров

1. Подключить/синхронизировать ревизию GitLab `b333c33` (`AiRuntimeTelemetry.*`, `AiSessionDeliverables.*`, 4 базовых QTest) → разблокирует **W7-1-02..05**, сборку `AiCoreTests.exe` и `AiEngineer.exe`, прогон `qa/gui/run_gui_pqa.py --build-dir ...`.
2. Предоставить локальный клон VProject (`ai-agent-integration`, `9f126521`) → перенести проверенные миграции `001_w7_runtime_anomalies.sql` и `002_w7_runtime_metrics_daily.sql` в `DATABASE/`, реализовать `W7-5-02` (`AiModule.cpp`/`AiDbWorker`), `W7-5-03` (`AiAdminDialog`), `W7-5-05` (TEL-15/17/18/20, PQA-06/07) и закрыть **W7-0-05**.
