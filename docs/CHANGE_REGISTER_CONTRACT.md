# Контракт ведомости изменений и повторной проверки (B05)

Единое машинное представление `AiChangeRegisterService` (`schema_version: 1`) служит общим источником для выгрузки XLSX (`Сводка`, `Изменения_ревизий`, `Замечания`, `Непроверенные`), консольного инструмента `AiCoreCheck` (B06) и интерфейса `AiEngineer` (B07).

## 1. Структура JSON (`schema_version: 1`)

- `schema_version`: `1`
- `register_id`: детерминированный идентификатор запуска (`reg_<sha256_prefix>`)
- `generated_at_utc`: время формирования (ISO-8601 UTC)
- `complete` (`bool`), `incomplete` (`bool`), `stale` (`bool`), `verification_status` (`"verified"` | `"partial"` | `"stale"`)
- `counting_scope`: выбранная область подсчёта (`"model_only"` и др.)
- `summary`: счётчики:
  - `period_changes_count`, `remarks_total`, `open_remarks`, `new_remarks`, `recurring_remarks`, `closed_remarks`, `unknown_unconfirmed_remarks`, `unchecked_items_count`, `document_changes_count`, `ambiguous_pairs_count`
- `previous_snapshot`, `current_snapshot`, `pairing` (из `AiPackageSnapshot`, B04)
- `document_changes[]`: отличия между сопоставленными ревизиями файлов (`compare_document_versions`)
- `period_changes[]`: изменения количеств по позициям за период (`item_key`, `previous_dwg_qty`, `previous_spec_qty`, `current_dwg_qty`, `current_spec_qty`, `dwg_delta`, `spec_delta`, `change_kind`, `summary`)
- `remarks[]`: замечания со стабильным ключом `remark_key = "<rule_id>::<item_key>"`:
  - `remark_key`, `rule_id`, `item_key`, `item_label`
  - `lifecycle_state`: `"new"` | `"recurring"` | `"closed"` | `"unknown_unconfirmed"`
  - `verification_status`: `"verified"` | `"partial"` | `"unverified"`
  - `closed_confirmed` (`bool`)
  - `previous_state`, `current_state`, `previous_dwg_qty`, `previous_spec_qty`, `current_dwg_qty`, `current_spec_qty`, `current_abs_diff`
  - `sources` (`dwg_sources[]`, `spec_sources[]`), `justification`
- `unchecked_items[]`: непроверенные файлы, неоднозначные пары, неподтверждённые закрытия и устаревшие документы (`category`, `target`, `reason`, `status`)
- `stale_reasons[]`, `previous_audit_summary`, `current_audit_summary`

## 2. Матрица повторной проверки (4 контрольных сценария)

| Раньше DWG / XLSX | Сейчас DWG / XLSX | `period_changes` | Жизненный цикл замечания (`EOM_BREAKER`) |
|---|---|---|---|
| `4 / 4` | `9 / 4` | Изменение только DWG (`4 → 9`, `dwg_only_change`) | `new` (открытое расхождение на 5) |
| `4 / 4` | `9 / 9` | Согласованное изменение (`4 → 9` в обоих) | Нет открытого расхождения (`open_remarks == 0`) |
| `4 / 9` | `9 / 9` | Изменение DWG (`4 → 9`), расхождение устранено | `closed`, `verification_status = "verified"`, `closed_confirmed = true` |
| `4 / 9` | `9 / ошибка чтения` | `read_error_unknown` (`spec_qty = null`), файл в `unchecked_items[]` | `unknown_unconfirmed`, `verification_status = "unverified"`, `closed_confirmed = false` |

## 3. Экспорт XLSX и защита от формульной инъекции

- Листы XLSX генерируются строго из JSON-ведомости без собственных скрытых вычислений расхождений:
  1. `Сводка` — итоговый статус (`complete`, `stale`, `verification_status`, счётчики).
  2. `Изменения_ревизий` — изменения позиций и файлов за период.
  3. `Замечания` — замечания с `remark_key`, жизненным циклом, величинами, источниками и обоснованием.
  4. `Непроверенные` — отдельный лист со всеми непроверенными/устаревшими/неоднозначными позициями и неподтверждёнными закрытиями.
- Включается `prevent_formula_injection = true` (и `AiExcelProEngine::sanitizeLiteralCellText`): любая строковая ячейка отчёта, начинающаяся с `=`, `+`, `-`, `@`, `\t`, `\r`, экранируется и записывается строго как `t="inlineStr"` (никогда не превращается в исполняемый тег `<f>`).
