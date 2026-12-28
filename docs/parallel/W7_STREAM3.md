# W7 · Поток W7-3 (Loopback HTTP Replay, независимые оракулы и мутационная чувствительность)

- **Ветка:** `w7/stream-3`
- **Worktree:** `D:/EngiCore-w7/w7-3`
- **Базовая ревизия:** `d6a3013` (`w7/integration`, W7-0-01..03)
- **Карточки:** `W7-3-01`, `W7-3-02`, `W7-3-03`
- **Владеемые файлы:**
  - `qa/replay/loopback_server.py` (W7-3-01)
  - `qa/oracles/document_oracles.py` (W7-3-02)
  - `qa/scenarios/run_replay_suite.py` (W7-3-02 & W7-3-03)
  - `docs/parallel/W7_STREAM3.md`
- **Границы и ограничения:**
  - `qa/contracts/` и `tools/verify_product.ps1` не изменялись (владелец W7-0).
  - Нулевые внешние зависимости (`Python 3.13.14` stdlib: `http.server`, `socket`, `threading`, `zipfile`, `xml.etree.ElementTree`, `zlib`, `struct`, `hashlib`, `json`).
  - Нулевой выход в интернет: сервер привязывается строго к `127.0.0.1:0` (случайный свободный порт на прогон).
  - Все тестовые документы синтетические, создаются только в `--out-dir` / временных каталогах.

## Реализованные компоненты

1. **`qa/replay/loopback_server.py` (W7-3-01)**
   - Многопоточный HTTP-сервер `LoopbackReplayServer` на `127.0.0.1:0`.
   - Скриптованные режимы ответов: `json`, `sse`, `sse_abort_before_tool`, `sse_abort_after_tool`, `http_429`, `http_503`, `timeout` (настраиваемая задержка), `truncated`, `late_duplicate`, `not_found` (404).
   - Инспектор Vision-байтов (`inspect_vision_payload`): разбирает OpenAI-compat JSON (`image_url` / `input_image`), Anthropic-style base64 `image`, `multipart/form-data` и raw `image/*`; фиксирует `sha256`, `byte_length`, `mime_type`, `image_count` и `has_images`.
   - Записывает `transport/requests.jsonl` и `transport/summary.json` (с `zero_egress_verified: true`).
   - Встроенный self-test (`--self-test`) по реальным localhost TCP-сокетам (11/11 проверок).

2. **`qa/oracles/document_oracles.py` (W7-3-02)**
   - Независимые pure-Python генераторы и парсеры/валидаторы:
     - Синтетические DWG (`AC1032` + бинарный блок контрольных координат + CRC32) и ASCII DXF (`POINT`/`TEXT` контрольные координаты).
     - Минимальный валидный PDF 1.4 (`generate_minimal_pdf` / `parse_minimal_pdf`) и заведомо повреждённый PDF (`generate_corrupted_pdf`).
     - Минимальные OOXML XLSX и DOCX (`zipfile` + `xml.etree.ElementTree`).
     - Минимальный RGB PNG (`zlib`/`struct`) со встроенным случайным кодом исключительно в пикселях (без текстовых чанков `tEXt`/`iTXt`/`zTXt`) и декодером по пикселям.
   - Независимые оракулы:
     - `verify_pqa01_deliverables` — 10 различимых ревизий цели A, сосуществование DWG+PDF, сохранность цели B в отдельной папке, контрольные координаты ревизии 10, неизменность исходников.
     - `verify_pqa04_vision_policy` — сверка SHA-256 и длины байтов изображения на loopback HTTP в 4 режимах (`allowed`, `policy_denied` с историей, `vision_disabled`, `incompatible_profile`).
     - `verify_pqa05_sse_recovery` — единственная согласованная запись при обрывах SSE до/после `tool_call`, повторе `tool_call_id`, отмене, позднем событии и рестарте; неизменность исходников до согласования; отсутствие ложного успеха.
     - `verify_pqa08_incomplete_reconciliation` — неполный комплект (битый PDF + XLSX + DOCX с известным числовым расхождением); обязательное отражение непроверенного файла и расхождения; отказ при `identical=true` или фразах вроде `«проверено полностью»`.

3. **`qa/scenarios/run_replay_suite.py` (W7-3-02 & W7-3-03)**
   - CLI: `--out-dir`, `--seed`, `--scenarios` (`All` или список через запятую).
   - Выполняет PQA-01, PQA-04, PQA-05, PQA-08 по реальному `LoopbackReplayServer` с детерминированным `seed`, сохраняя `transport/`, `documents/` и `replay_results.json`.
   - Мутационная чувствительность (W7-3-03) — 6/6 мутаций пойманы оракулами:
     - `mut_pqa01_stale_revision`: подмена ревизии 10 на ревизию 9.
     - `mut_pqa05_double_write`: повторная запись при дубликате `tool_call_id`.
     - `mut_pqa04_vision_dropped_allowed`: потеря байтов изображения в режиме `allowed`.
     - `mut_pqa04_vision_leaked_denied`: утечка байтов изображения в режиме `policy_denied`.
     - `mut_pqa08_false_identical`: ложное `identical=true` на неполном комплекте.
     - `mut_pqa08_forbidden_phrase`: запрещённая формулировка `«проверено полностью»`.
   - Сокращение падающей цепочки (`shrink_failing_chain`, ddmin) с сохранением `seed` и self-test (10 шагов -> 2 шага).

## Команды проверки и фактический вывод

```bash
python3 D:/EngiCore-w7/w7-3/qa/replay/loopback_server.py --self-test
```
Результат: `Loopback self-test summary: 11/11 checks passed` (exit code 0).

```bash
python3 D:/EngiCore-w7/w7-3/qa/scenarios/run_replay_suite.py --out-dir D:/EngiCore-w7/w7-3/artifacts/qa/test_run --seed 20261228 --scenarios All
```
Результат: `Summary: scenarios=4/4, mutations=6/6, shrinker=PASS, overall=PASS` (exit code 0, 24 loopback HTTP запроса в `transport/requests.jsonl` и `transport/summary.json`).

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File D:/EngiCore-w7/w7-3/tools/verify_product.ps1 -Level Replay -RequireLevels Replay -OutDir D:/EngiCore-w7/w7-3/artifacts/qa/verify_replay_check -Seed 20261228
```
Результат: `Overall: PASS`, `Replay PASS [MANDATORY]` (exit code 0).
