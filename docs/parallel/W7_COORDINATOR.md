# W7 · Журнал координатора (W7-0)

Обновлено: 2026-12-28
Ветка интеграции: `w7/integration` (`D:/EngiCore-w7/integ`)
Базовая ревизия `main`: `277267f` (`origin/main`, расхождение `0 0`)
Режим запуска: **Режим B** (с учётом фактических блокеров окружения — см. ниже).

## W7-0-01 · Инвентаризация среды, веток и доступных уровней

### 1. Репозитории и ветки

| Репозиторий / линия | Фактический путь / URL | SHA / ветка | Статус |
|---|---|---|---|
| AiCore (GitHub `origin`) | `C:/1_WORK/EngiCore` (`https://github.com/scaremongr/EngiCore.git`) | `main` = `277267f` (`origin/main`, `0 0`) | Доступен, чистый |
| AiCore (GitLab `main` с Flight Recorder) | Не подключён на данной машине | Ожидалась `b333c33` (`621ed69`) | **BLOCKED**: отсутствуют `src/core/AiRuntimeTelemetry.*`, `src/core/AiSessionDeliverables.*`, `tests/fixtures/ux_regressions/ten_turn_deliverable_replay.json` и 4 базовых QTest |
| VProject (`ai-agent-integration`) | Отсутствует на данной машине | Ожидалась `9f126521` | **BLOCKED**: репозиторий хоста недоступен локально |

**Правило из `docs/W7_ORCHESTRATOR.md` §2:** не создавать заново компоненты из линии GitLab (`AiRuntimeTelemetry.*`, `AiSessionDeliverables.*`). Запросить ревизию GitLab / доступ к VProject у владельца и продолжить все независимые задачи.

### 2. Инструментарий и стенды на текущей машине

| Компонент | Фактическое наличие | Путь / версия |
|---|---|---|
| OS | Windows 11 | x64 |
| Qt | Доступен | `C:/Qt/6.9.1/msvc2022_64` (вместо 6.10.1 из примера) |
| CMake | Доступен | `/c/Program Files/CMake/bin/cmake` |
| .NET | Доступен | `/c/Program Files/dotnet/dotnet` |
| Python | Доступен | Python 3.13.14 (stdlib) |
| PowerShell | Доступен | Windows PowerShell 5.1 |
| PostgreSQL | **Доступен локально** | `C:/Program Files/PostgreSQL/12/bin/{initdb,pg_ctl,psql}.exe` (поддерживает изолированный одноразовый кластер на случайном порту) |
| Docker | Доступен | `/c/Program Files/Docker/Docker/resources/bin/docker` |
| Диск для worktree | `D:/EngiCore-w7/` | 377 ГБ свободно на `D:` (на `C:` 26 ГБ) |

### 3. Доступные и заблокированные уровни проверки

| Уровень | Статус | Примечание |
|---|---|---|
| `Contracts` (`qa/contracts/`) | Доступен | JSON-схемы, векторы отпечатка, позитивные/негативные примеры, валидатор |
| `Db` (PostgreSQL SQL & роли) | Доступен | Одноразовый локальный кластер PostgreSQL 12 (миграции A/B, TEL-09/12/16/19 SQL) |
| `Replay` (Loopback HTTP + сценарии/оракулы) | Доступен | `qa/replay/`, `qa/scenarios/`, `qa/oracles/` (PQA-01, 04, 05, 08) |
| `Evidence & AI QA` (`qa/evidence/`, `qa/analysis/`) | Доступен | Сборщик пакетов, CLI чтения/повтора, скрытый корпус дефектов |
| `QTest` (существующий набор `AiCore`) | Доступен (при сборке с Qt 6.9.1) | 4 базовых теста W7 из GitLab отсутствуют (BLOCKED) |
| `GUI` (внешний контроллер EXE) | Доступен после сборки `AiEngineer.exe` | Зависит от наличия собранного EXE (`W7-2`) |
| `AiCore Telemetry C++` (`W7-1-02..05`) | **BLOCKED** | Требуется ревизия GitLab `b333c33` с `AiRuntimeTelemetry.*` и `AiSessionDeliverables.*` |
| `VProject Host C++/UI` (`W7-5-02, 5-03, 5-05`) | **BLOCKED** | Требуется репозиторий VProject `ai-agent-integration` (`9f126521`) |
| `Live LLM Provider` | **NOT RUN** | Запрещено без отдельного разрешения/ключей |

## Журнал назначений (worktree, ветки, владельцы)

| Поток | Ветка | Worktree | База | Карточки | Статус |
|---|---|---|---|---|---|
| W7-0 · Координатор | `w7/integration` | `D:/EngiCore-w7/integ` | `277267f` | W7-0-01, W7-0-02, W7-0-03, W7-0-04, W7-0-05 | В работе |
| W7-1 + W7-5(SQL) · Исполнитель A | `w7/stream-1` | `D:/EngiCore-w7/w7-1` | `w7/integration` (после W7-0-02) | W7-1-01, W7-5-01 (SQL/PG), W7-5-04 (SQL/PG) | Назначено |
| W7-3 · Исполнитель B | `w7/stream-3` | `D:/EngiCore-w7/w7-3` | `w7/integration` (после W7-0-02) | W7-3-01, W7-3-02, W7-3-03 | Назначено |
| W7-4 · Исполнитель C | `w7/stream-4` | `D:/EngiCore-w7/w7-4` | `w7/integration` (после W7-0-02) | W7-4-01, W7-4-02, W7-4-03 (contract) | Назначено |
| W7-2 · Этап II | `w7/stream-2` | `D:/EngiCore-w7/w7-2` | `w7/integration` | W7-2-01, W7-2-02, W7-2-03 | Ожидает слота / сборки EXE |
