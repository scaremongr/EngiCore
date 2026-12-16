# Контракт снимка комплекта и сопоставления двух ревизий (B04)

Документ описывает формат снимка комплекта документации и правила сопоставления двух ревизий (`previous` и `current`), реализованные в модуле `AiPackageSnapshot` (`src/core/AiPackageSnapshot.{h,cpp}`).

## 1. Минимальный пример входа и выхода

### Вход (два набора файлов или записи манифеста + ручные привязки)
```json
{
  "previous": [
    {"logical_id": "eom_plan", "file_path": "C:/rev1/plan_eom.dwg", "revision": "Изм.0"},
    {"logical_id": "eom_spec", "file_path": "C:/rev1/spec.xlsx", "revision": "Изм.0"}
  ],
  "current": [
    {"logical_id": "eom_plan", "file_path": "C:/rev2/plan_eom_rev1.dwg", "revision": "Изм.1"},
    {"logical_id": "eom_spec", "file_path": "C:/rev2/spec.xlsx", "revision": "Изм.1"}
  ],
  "manual_bindings": [
    {"previous_key": "old_id_or_path", "current_key": "new_id_or_path", "reason": "Ручная привязка инженером"}
  ]
}
```

### Выход (`schema_version: 1`)
- Снимок (`AiPackageSnapshot`): `schema_version`, `snapshot_id`, `label`, `root_dir`, `captured_at_utc`, `complete`, `documents[]`, `duplicates[]`.
- Каждый документ (`AiPackageDocumentEntry`):
  - `logical_id`, `source_kind` (`local_file` | `host_document`), `plot_id`, `revision`
  - `file_path`, `relative_path`, `file_name`
  - `sha256`, `size_bytes`, `mtime_utc`
  - `format`, `role` (`drawing` | `specification` | `explanatory_note` | `pdf_booklet` | `bim_model` | `other`)
  - `read_status` (`ok` | `missing` | `unreadable` | `unsupported` | `changed_during_run`), `error`

## 2. Правила сопоставления двух комплектов

Имя файла само по себе **не** считается доказательством тождественности. Приоритет правил:

1. **Явные ручные привязки (`manual_bindings`)** — применяются первыми и воспроизводятся идентично при каждом повторном запуске.
2. **Уникальный `logical_id`** — совпадение логического идентификатора, если он уникален в каждом комплекте.
3. **Уникальный относительный путь (`relative_path`)** — нормализованный путь относительно корневого каталога комплекта (`/` в нижнем регистре), без ложного схлопывания одноимённых файлов из разных подпапок.
4. **Переименование по контрольной сумме (`sha256`)** — если документ не найден по ID/пути, но в противоположной ревизии есть единственный документ той же роли/формата с совпадающим SHA-256 → статус `renamed`.
5. **Одинаковые имена файлов в разных подпапках (`sec1/spec.xlsx`, `sec2/spec.xlsx`)**:
   - Фиксируются в `duplicates[]` внутри снимка и `ambiguous[]` при сопоставлении с плоским комплектом (`spec.xlsx`), не соединяются вслепую до ручной привязки.
6. **Добавленные / удалённые (`added[]`, `removed[]`)** — оставшиеся несопоставленные документы.

## 3. Обнаружение устаревания данных в ходе расчёта (`verifyFreshness`)

После завершения или перед утверждением расчёта `AiPackageSnapshot::verifyFreshness(...)` повторно проверяет существование, размер и SHA-256 каждого документа снимка. При изменении содержимого или исчезновении файла возвращается `stale = true`, `fresh = false`, списки `changed_documents[]` / `missing_documents[]` и причины устаревания расчёта.
