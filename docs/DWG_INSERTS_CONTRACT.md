# Контракт структурированных данных о вставках блоков DWG (`B01`)

Версия контракта: **`schema_version = 1`**, **`contract_version = 1`**.

Независимо проверяется на стороне C# (`AiDwgCore.Core.DwgInsertContract.ValidateInspectResult`) и на стороне C++ (`AiDeliverableEngine::validateDwgInspectPayloadForAudit`, `AiTestFixtures::validateDwgInspectJsonContract`).

## 1. Назначение и режимы вывода (`view`)

Разделяются два режима чтения:

1. **`view = "chat"`** (режим по умолчанию для интерактивного `inspect_dwg`):
   - Возвращает ограниченное по памяти/объёму представление (`page_size` по умолчанию `200`, `max_blocks` по умолчанию `200`).
   - Если данные усечены лимитом (`blocks_truncated`, `inserts_truncated`, `pagination.has_more`, `scan_limit_hit`, `!xrefs_resolved`), то `completeness.complete = false`.
2. **`view = "full"`** или операция **`op = "inspect_block_inserts"`**:
   - Используется расчётными и проверочными движками (`audit_project_consistency`, `AiDwgEngine::extractAllBlockInserts`).
   - Поддерживает постраничную выборку (`offset`, `page_size` по умолчанию `1000`, максимум `5000`) и явный предел сканирования (`max_scan_inserts` по умолчанию `50000`) для защиты памяти без тихого отбрасывания данных.

## 2. Основные поля результата

- **`schema_version`**, **`contract_version`**: целые числа (`1`).
- **`view`**: `"chat"` или `"full"`.
- **`source`**:
  - `file_path` (нормализованный абсолютный путь), `file_name`, `size_bytes`, `sha256` (SHA-256 HEX в нижнем регистре), `dwg_version`.
- **`blocks[]`** — агрегированные группы вставок (заменяет зависимость от парсинга строки `blocks_summary[].block_and_layer`):
  - `name`, `block_name` (раздельно от слоя), `layer`, `layout`, `space` (`"ModelSpace"` | `"PaperSpace"`), `is_paper_space` (bool), `is_xref` (bool), `xref_name` (string), `source_file` (string), `count` (int >= 1), `insert_handles` (string[]).
- **`block_inserts[]`** — постраничный список адресуемых вставок блоков (отсортирован детерминированно):
  - `insert_id` (стабильный ключ `<host|xref_chain>:<layout>:<handle>`), `handle` (HEX-дескриптор), `name`, `block_name`, `layer`, `layout`, `space` (`"ModelSpace"` | `"PaperSpace"`), `is_paper_space` (bool), `x`, `y`, `z`, `attributes` (key->value), `attribute_handles` (key->handle), `source_kind` (`"host"` | `"xref"`), `source_file`, `xref_name`, `xref_chain` (string[]).
- **`pagination`**:
  - `offset`, `page_size`, `total_inserts`, `returned_inserts`, `has_more`, `next_offset`.
- **`limits`**:
  - `max_blocks`, `max_inserts`, `page_size`, `max_scan_inserts`.
- **`completeness`**:
  - `complete` (bool — `true` только если получены все группы, все вставки, не сработал `scan_limit_hit` и все привязанные XRef успешно разрешены),
  - `blocks_complete`, `inserts_complete`, `xrefs_resolved`, `unresolved_xrefs` (string[]), `scan_limit_hit` (bool), `reasons` (string[]).

## 3. Обратная совместимость

Сохраняются все прежние поля `inspect`: `engine`, `dwg_version`, `units`, `total_entities`, `total_inserts`, `layouts`, `layers`, `xrefs`, `blocks_summary[]` (`block_and_layer`, `count`, `sample_attrs`), `attributed_blocks[]`, `texts[]`, `texts_truncated`, `mleaders`, `tables`, `overridden_dimensions`, `parser_warnings`.
