# W8 · Решение владельца о переходе со стенда `test`

Дата: 30.12.2026 · Ветки: AiCore `w8/product-quality` · VProject `w8/vproject-quality`
Ограничение **`environment == "test"`** остаётся включённым в C++ (`AiModule.cpp`, `AiAdminDialog.cpp`) и SQL (`public.ai_quality_config`). До отдельного решения владельца сбор не включается на `pilot`/`prod`, службы/расписания ОС не устанавливаются, push/развёртывание не выполнялись.

## 1. Резюме приёмки (R1–R4)

Все карточки `W8-R1-01` → `W8-R4-01` выполнены на изолированных стендах `C:\2_WORK\AiCore-w8` и `C:\2_WORK\vproject-w8`, проверены циклами RED → GREEN и двумя независимыми QA-аудитами (`w8_independent_qa`, оба **`VERDICT: PASS`**).

| Этап | Коммиты (AiCore / VProject) | Ключевой результат | Независимое доказательство |
|---|---|---|---|
| **R1-01** | `1afee7b`, `b4e2045` / `636dd526` | Слит принятый W7 `4c953a1f` (0 конфликтов). Поднят `AICORE_ABI_VERSION = 2`, добавлены `aiCoreBuildRevision()`, `aiCoreUiAbiVersion()`, `aiCoreUiBuildRevision()`. CMake и qmake поставляют `AiQualityBar.h` и обе DLL одной ревизии | `AiCoreSdkTests` 9/9, `AiCoreUiTests` 5/5, `W7TelemetryTests` 11/11 (`coreRev == uiRev`) |
| **R1-02** | — / `97e67649` | Единый E2E через настоящий `AiModule` → `AiChatDockWidget` → `AiDbWorker` → PG12 → `watch.py` для обоих раннеров (`AgentRunner` и legacy), холодный старт до БД, позднее подключение без админки, запреты `feedback_enabled=false` и `prod`, негативный контроль `AICORE_W8_DISABLE_HOST_SINK_FOR_TEST=1` | `W7TelemetryTests` 12/12, PG12 `55441`, sentinel `v_ai_audit_log` не изменён |
| **R1-03** | `ff265fb`, `8c4b852` / `41d8a9df` | `ai_quality_config`, `actor_hash` (SHA-256 на сервере), защита от подмены чужой оценки (`conflict`), `rate_limit_per_min` (повтор `duplicate` лимит не тратит), окно дат `[UTC-31, UTC+1]`, `revision 1..32`, `fn_ai_quality_purge_expired_v1()`, `outcomes_disable_rollback.sql` без потери данных | `qa/quality` 19/19 OK; побайтовое совпадение SHA-256 с `vproject-w8/DATABASE/` |
| **R1-04** | `ba37405` / `5dcf3bd8` | Поколение контекста `contextGeneration()`, проверка `host/port/db/user` в `AiDbWorker`, счётчики потерь `AiFeedbackDeliveryStats`, `shutdownDrain(800)` при выходе без дискового буфера на общих ПК | `AiCoreUiTests` 5/5; `W7TelemetryTests` 13/13 (блокировка строки PG, `maxStallMs < 350`, переполнение >20, смена контекста, чужой порт) |
| **R2-01** | `513e100` / `5dcf3bd8` | Необязательные поля версий/раннера/операции/провайдера/проверки с совместимостью старого 8-полевого контракта, `v_ai_quality_dimensions_daily`, `v_ai_feedback_changed_days`, разделение 6 рядов в `monitor.summarize_runtime_and_quality`, запрет оценки машин без `allow_installation_id` и % обновления без реестра | `qa/quality` 31/31 OK, `v_ai_quality_dimensions_daily` подтверждено в PG12 |
| **R2-02** | `daaeb0c`, `d60a778`, `103adee` / — | Контрольные пары «технически ОК, инженерно неверно» / «верно» для `dwg_dxf`, `pdf`, `word`, `excel`, `markdown` (`unknown_no_reference` при отсутствии эталона, `partial` при неполной проверке) + 4 C++ сценария (10 переименований + перезапуск, скрытие/возврат превью, watchdog, Vision через `AiDwgCore.exe`) | `test_outcome_pairs.py` 10/10, `AiCoreUiTests` 3/3, `testVisionWiringAndUnifiedScenarios` 3/3 |
| **R2-03** | `0b47ce2` / — | Один снимок `REPEATABLE READ READ ONLY` + серверный курсор запоздалых правок, блокировка `.watch.lock`, контроль места (`--min-free-mb 50`), ротация истории (`--max-history-days 90`), атомарная публикация через `.staging_next` с `publish_manifest.json`, `малая выборка` (`rated < 10`), `--check-health` | `qa/quality` 38/38 OK (вкл. PG12 курсор, отзыв `SELECT`, восстановление staging) |
| **R3-01** | `47c5a24` / — | Изолированный `qa/quality/agent.py` (stdlib + `QaCliSession` + `w8_outcome_pairs`, ноль SQL/git/ключей), `NO_REPRODUCTION` для несопоставленных сигналов, правила + опциональный локальный HTTP, `qa_agent_report.json` и `review.md` | 18 кейсов `evaluate_corpus()`: `precision=1.0`, `recall=1.0`, `no_reproduction_accuracy=1.0`, `evidence_ref_resolution=1.0` (32/32), max `6/30` действий, `1508/15000` токенов |
| **R3-02** | — / `0ef07e2e` | Панель «Качество и отзывы (W8)» в `AiAdminDialog` Tab 4: параметризованные шаблоны SQL, 3 готовых вопроса с числителем и знаменателем, отказ доступа (`42501`), отмена, сброс при смене пользователя/БД, раздельный экспорт CSV/JSON без ID, Light/Dark & `760x540`/`1080x760` | `W7TelemetryTests` 14/14, `AiLibTests` 3/3, визуальный осмотр PNG |
| **R3-03** | `b509644` / — | Раздельный журнал `decisions.jsonl` + `defects.json`, связь сборок по `scenario_signature`, строгая машина состояний (блок самопроверки и закрытия по тишине 14 дн.), локальный предпросмотр трекера/уведомлений с `dedup_key` | `qa/quality` 51/51 OK |
| **R4-01** | `673235a` / (в `1c06d9c5d`) | Исправлен `QSettings(defaultFormat(), ...)` в `AiChatDockWidget.cpp` и `AiMarkdownViewer.cpp`, добавлен `qa/quality/test_w8_acceptance.py` (полный замкнутый цикл + матрица обрыва 4 связей), прогон `run_user_qa.ps1 -Config Debug -QualityPg12 -MultiDpi` и финальный независимый QA | `qa/quality` **52/52 OK**, `W7TelemetryTests` **14/14 OK**, `ui_audit_manifest.json` **93/93 PASS**, `indep_qa_r4_01` **`VERDICT: PASS`** |
| **R5-01** | `12fe841c` / — | Python-паритет для автономного режима (`monitor.py` R2-01 + `analyze_dimensions` + `local_runtime_rows`, `watch.py` локальный `runtime.html` + `dimensions.json`, `upload.py` `--dry-run`/`--incremental`/`--full`) | `qa/quality` **55/55 OK** |
| **R5-02** | `bc45da22`, `915dcea6` / — | Автономный монитор `AiStandaloneQualityMonitor` и UI `AiStandaloneQualityWidget` в `AiEngineer` (без PostgreSQL/Python: 4 вопроса, `purgeExpired()`, экспорт CSV/JSON/HTML без UUID, `QSettings::defaultFormat()` во всём `app/`) | `AiCoreSdkTests` **9/9**, `AiCoreUiTests` **37/37**, `AiCoreWorkbenchTests` **19/19**, `AiEngineer --smoke-test` exit `0` |
| **R5-03** | — / `1ae69d5d4` | Фильтр `qualityOperationCombo` (`operation_class`), полировка таблицы `qualityComplaintsTable` (устранены пустая зона заголовка на `1080x760` и скролл на `760x540`), интеграция `AiCoreWorkbenchTests` в `run_user_qa.ps1` | `W7TelemetryTests` **14/14**, `ui_audit_manifest.json` **93/93 PASS**, визуальный осмотр PNG |

## 2. Непроверенные сценарии и раскрытие инцидента стенда

### Не запускались по политике (`NOT_RUN_BY_POLICY`)
- Живой процесс `VProject.exe` против рабочей/пользовательской БД.
- Реальные веса локальной или внешней LLM-модели в `qa/quality/agent.py` (проверен только имитатор на `127.0.0.1` и недоступный порт).
- Установка фоновой службы или задачи планировщика ОС для `watch.py`.
- Живая отправка во внешний трекер задач или почту/мессенджер (реализован только локальный предпросмотр `preview_outbound`).
- POSIX-ветка блокировки `fcntl.flock` в `watch.py` (на Windows проверена `msvcrt.locking`).

### Небольшие неблокирующие замечания UI (по осмотру скриншотов)
- На `1080x760` в `AiAdminDialog` колонка `Выдача` шириной `100px` сокращает `answer / unverified` до `answer / unveri...` (полное значение видно в ответе на вопрос прямо над таблицей); пустая зона справа и скролл на `760x540` устранены в `W8-R5-03`.

### Прозрачное раскрытие инцидента `W8-R1-02`
Во время одного промежуточного диагностического запуска `W7TelemetryTests.exe` (до добавления `setTestSettingsIdentityForTest`) конструктор `QSettings(org, app)` на Windows проигнорировал `QSettings::setDefaultFormat(IniFormat)` (поведение Qt 6: 2-аргументный конструктор жёстко использует `NativeFormat`), прочитал пользовательский профиль HKCU и отправил 1 тестовый промпт наружу. Проблема немедленно устранена на обоих уровнях:
1. В `vproject-w8` добавлены `setTestSettingsIdentityForTest(...)` и жёсткий `QCOMPARE(pane->activeProfileId(), "corp_w8_local_llm")` перед любым запросом.
2. В `AiCore-w8` (`673235a`) все 5 вызовов `QSettings(org, app)` в `AiChatDockWidget.cpp` и `AiMarkdownViewer.cpp` переведены на `QSettings(QSettings::defaultFormat(), QSettings::UserScope, ...)`.

## 3. Матрица совместимости версий и ABI

| Компонент | Версия / ABI | Требования и ограничения |
|---|---|---|
| **AiCore.dll / AiCoreUi.dll** | SDK `1.0.0`, **`AICORE_ABI_VERSION = 2`** | Обе DLL должны поставляться из одной ревизии (`aiCoreBuildRevision() == aiCoreUiBuildRevision()`, `aiCoreUiAbiVersion() == aiCoreAbiVersion()`). Старые хосты ABI v1 получат ошибку `aiCoreVerifyHostAbi`. |
| **VProject (`AiLib.dll`)** | `w8/vproject-quality` | Сверяет ABI v2 и ревизию Core/UI при старте `AiModule`. Поддерживает 8-полевой и расширенный (17 полей) контракт. |
| **AiDwgCore** | .NET Framework 4.8 | Для E2E Vision (`testVisionWiringAndUnifiedScenarios`) требуется `AICORE_DWG_CORE`. |
| **PostgreSQL** | 12+ | Миграции W7 (`001`, `002`) и W8 (`2026-12-30-w8-quality-outcomes.sql`), роли владельца/отправителя/читателя разделены, `ai_audit_log` не затрагивается. |
| **Монитор и агент (Python)** | Python 3.10+, `psycopg2` (только `monitor.py`/`upload.py`) | `agent.py`, `decisions.py`, `w8_outcome_pairs.py` — только stdlib. |

## 4. Оценка объёма хранения (ретеншн 90 дней по умолчанию)

| Масштаб (активных инженеров) | Ответов/день (≈20/чел.) | Строк за 90 дней | Таблица + индекс PG (≈512 Б/строка) | Локальный каталог `watch.py` (90 дней) |
|---:|---:|---:|---:|---:|
| 50 | 1 000 | 90 000 | ≈ 46 МБ | ≤ 5 МБ |
| 200 | 4 000 | 360 000 | ≈ 184 МБ | ≤ 5 МБ |
| 1 000 | 20 000 | 1 800 000 | ≈ 920 МБ | ≤ 5 МБ |

Контроль диска в `watch.py`: по умолчанию `--min-free-mb 50`, `--max-history-days 90`. Очистка просроченных записей PG и лимитов частоты выполняется владельцем через `SELECT public.fn_ai_quality_purge_expired_v1();`.

## 5. Бюджет и границы безопасности QA-агента

- HTTP-запрос к модели — только `127.0.0.1`, максимум **1 попытка/сутки/каталог** (`budget/YYYY-MM-DD.lock`).
- Вход модели: не более **12** обезличенных сигналов (`reason`, `count`, `days`, `after_success`), максимум **5** проверок, **400** выходных токенов.
- Лимиты `QaCliSession`: ≤ **30** действий, ≤ **15 000** входных токенов, ≤ **2** повтора на гипотезу. Факт на контрольном корпусе из 18 кейсов: max `6` действий, `1 508` токенов, `1` повтор.
- Агент не имеет доступа к `psycopg2`, `git`, `subprocess`, ключам API, пользовательским путям, текстам ответов или документам.

## 6. Порядок остановки, отключения и отката

1. **Остановить сбор на клиентах**: в политике стенда установить `{"telemetry":{"enabled":true,"environment":"test","feedback_enabled":false}}` (или полностью `enabled: false`). При следующем обновлении политики `AiModule` отзывает `AiFeedbackReporter` и скрывает `AiQualityBar`.
2. **Остановить монитор**: прервать процесс `qa.quality.watch` (Ctrl+C). Внешний мониторинг `--check-health` зафиксирует `COLLECTOR_STOPPED` после истечения `--max-age-minutes` (по умолчанию 35 мин).
3. **Отозвать права и убрать API без потери данных**: от имени владельца схемы выполнить `DATABASE/2026-12-30-w8-quality-outcomes-rollback.sql` (`qa/quality/outcomes_disable_rollback.sql`). Скрипт переводит `ai_quality_config.feedback_enabled = false`, отзывает права и удаляет функцию `fn_ai_quality_feedback_v1` и 3 представления, сохраняя строки `public.ai_user_feedback` и не затрагивая `public.v_ai_audit_log`.
4. **Откат бинарников**: возвращать только согласованную пару хоста (`AiLib.dll`) и SDK (`AiCore.dll` + `AiCoreUi.dll` одного `ABI` и одной ревизии).
5. **Восстановление**: повторно применить `outcomes.sql`, выдать минимальные `GRANT`, и явно включить `UPDATE public.ai_quality_config SET feedback_enabled = true WHERE id = 1;` (после отката сбор остаётся fail-closed).

## 7. Что требуется от владельца для перехода к `pilot`

1. Подтвердить принятие `ABI v2` и согласованное развёртывание пары `AiCore` + `VProject` на ограниченной группе стенда/пилота.
2. Отдельно одобрить (при необходимости) миграцию на тестовый/пилотный сервер с указанием `org_id`, срока `retention_days` и расписания `fn_ai_quality_purge_expired_v1()`.
3. Отдельно разрешить запуск реальной локальной модели для QA-агента и/или адаптер внешнего трекера задач.
