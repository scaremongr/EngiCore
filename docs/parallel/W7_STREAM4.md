# W7-4 · Журнал потока (Независимый инженер QA)

- **Ветка:** `w7/stream-4`
- **Worktree:** `D:/EngiCore-w7/w7-4`
- **Базовая ревизия:** `d6a3013` (`w7/integration`, W7-0-01..03)
- **Карточки:** `W7-4-01`, `W7-4-02`, `W7-4-03` (contract & hidden synthetic corpus)
- **Ограничения среды:** чистый Python 3.13.14 stdlib (0 внешних pip-пакетов), 0 вызовов внешних LLM API (`Live LLM QA: NOT RUN`).
- **Границы владения:**
  - `docs/parallel/W7_STREAM4.md`
  - `qa/evidence/__init__.py`, `qa/evidence/packager.py`
  - `qa/analysis/__init__.py`, `qa/analysis/qa_cli.py`, `qa/analysis/known_defects.json`, `qa/analysis/report_builder.py`, `qa/analysis/eval_qa_agent.py`
  - `qa/analysis/hidden_corpus/generate_corpus.py`, `qa/analysis/hidden_corpus/labels.json`, `qa/analysis/hidden_corpus/cases/*`
  - Не изменены: `qa/contracts/*`, `tools/verify_product.ps1` (владелец W7-0).

## Выполненные карточки

| Карточка | Статус | Ключевые артефакты |
|---|---|---|
| `W7-4-01` | Выполнено | `qa/evidence/packager.py` — сборка и валидация `manifest.json` (SHA-256 индекс), `timeline.jsonl` (монотонный `seq`, UTC-нормализация, детекция `clock_skew` и разрывов), `results.json`; явная пометка отсутствующего `AICORE_TELEMETRY_PATH` как `INCOMPLETE` с `missing_sources`; `compare_runs(run_a, run_b)` выявляет регрессии (устаревший хеш превью, деградацию длительности, пропавший артефакт, потерю байтов Vision, новую аномалию) даже при `PASS` в QTest у обоих прогонов; проверка отсутствия path-escape и утечек секретов. |
| `W7-4-02` | Выполнено | `qa/analysis/qa_cli.py`, `qa/analysis/known_defects.json`, `qa/analysis/report_builder.py` — read-only CLI ровно с 7 разрешёнными командами (`summary`, `timeline`, `inspect-artifact`, `inspect-ui`, `compare-runs`, `known-defects`, `replay <scenario_id> <seed>`), запрет traversal/внешних путей/неизвестных сценариев/shell/SQL/URL, обёртка `UNTRUSTED_EVIDENCE_DATA` и детекция prompt-injection, лимиты бюджета (30 действий, 2 повтора на гипотезу, 15k входных токенов); локальный реестр дефектов с флагом `parallel_route_audit_required` со 2-го возврата; генерация `analysis/findings.json` (валидация через `qa/contracts/validate_contracts.py`, правило `needs_verification` при пустых `evidence_refs`) и `analysis/qa_report.md` (строгое разделение фактов и гипотез). |
| `W7-4-03` | Выполнено (contract) | `qa/analysis/hidden_corpus/` (6 размеченных синтетических кейсов: 4 дефекта + 2 чистых близнеца) и `qa/analysis/eval_qa_agent.py` (детерминированный контрактный анализатор + проверки безопасности CLI и сборщика). Живой прогон LLM QA: **`NOT RUN`**. |

## Команды и результаты проверки

1. Валидация контрактов W7-0 (не затронуты):
```bash
PYTHONDONTWRITEBYTECODE=1 python3 D:/EngiCore-w7/w7-4/qa/contracts/validate_contracts.py --self-test
```
Результат: `PASS: W7 contract self-test (4 fingerprint vectors, 6 valid events, 2 negative events, ACK, metrics delta, finding)` (exit 0).

2. Полный прогон оценки скрытого корпуса и наборов проверок W7-4-01..03:
```bash
PYTHONDONTWRITEBYTECODE=1 python3 D:/EngiCore-w7/w7-4/qa/analysis/eval_qa_agent.py --out-dir D:/EngiCore-w7/w7-4/artifacts/qa/eval_run
```
Результат (exit 0):
- `overall_status`: `PASS`
- `live_llm_qa_status`: `NOT RUN`
- Hidden corpus (6 кейсов: 4 дефекта + 2 чистых близнеца):
  - `found`: `4/4`
  - `missed`: `0` (`critical_missed`: `0`)
  - `false_positives`: `0`
  - `evidence_ref_rate`: `100.0%` (`8/8`)
- `packager_tests`: `5/5 PASS`
- `cli_security_and_budget_tests`: `14/14 PASS`
- `registry_and_contract_tests`: `3/3 PASS`
- Отчёты прогона: `artifacts/qa/eval_run/eval_summary.json`, `artifacts/qa/eval_run/eval_report.md` (вне Git).

## Совместимость и следующие шаги

- Совместимо со схемами `qa/contracts/qa_manifest.schema.json`, `qa/contracts/qa_results.schema.json`, `qa/contracts/qa_finding.schema.json` и `qa/contracts/validate_contracts.py` v1.
- Живой прогон AI QA Engineer (`Live LLM QA`) остаётся `NOT RUN` до отдельного разрешения маршрута данных.
- Следующая разблокированная задача: интеграция `w7/stream-4` в `w7/integration` (`W7-0-04` / `W7-0-05`) и повтор на экспорте VProject после готовности `W7-5-03`.
