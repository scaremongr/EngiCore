# Контракт консольной проверки комплекта без UI (`AiCoreCheck`, B06)

`AiCoreCheck` — автономный консольный инструмент (zero `QtWidgets`, принудительный `AiRuntimeProfile::LocalPilot`, без LLM, сети, моста или планировщика) поверх `AiChangeRegisterService` (`B05`).

## 1. Интерфейс командной строки

```powershell
AiCoreCheck.exe --input <manifest.json> --out <output_dir> [--json-name register.json] [--xlsx-name register.xlsx] [--no-xlsx] [--cancel-file <path>]
```

- `--input <manifest.json>`: путь к JSON-манифесту комплекта.
- `--out <output_dir>`: каталог для сохранения ведомости JSON (`register.json` по умолчанию) и Excel (`register.xlsx`, если не задан `--no-xlsx`). При повторном запуске в новый каталог результаты изолированы.
- `--no-xlsx`: пропустить генерацию XLSX, сохранить только JSON.
- `--cancel-file <path>`: путь к сигнальному файлу отмены. Если файл существует до старта или появляется во время работы, расчёт прерывается с кодом `30` без записи принятых результатов в `--out`.

## 2. Схема входного манифеста (`schema_version: 1`)

### Минимальный полный пример
```json
{
  "schema_version": 1,
  "counting_scope": "model_only",
  "previous": {
    "label": "Изм. 0",
    "files": [
      {"logical_id": "eom_dwg", "file_path": "rev1/plan.dwg"},
      {"logical_id": "eom_spec", "file_path": "rev1/spec.xlsx"}
    ]
  },
  "current": {
    "label": "Изм. 1",
    "files": [
      {"logical_id": "eom_dwg", "file_path": "rev2/plan.dwg"},
      {"logical_id": "eom_spec", "file_path": "rev2/spec.xlsx"}
    ]
  },
  "manual_bindings": [],
  "project_dictionary": {}
}
```

### Пример неполного комплекта
```json
{
  "schema_version": 1,
  "previous": [{"file_path": "rev1/plan.dwg"}, {"file_path": "rev1/spec_9.xlsx"}],
  "current": [{"file_path": "rev2/plan.dwg"}, {"file_path": "rev2/broken_spec.xlsx"}]
}
```
Результат: формируются `register.json` (`complete: false`, список `unchecked_items`) и `register.xlsx` с заполненным листом `Непроверенные`, а процесс завершается с кодом `20`.

## 3. Коды завершения (Exit Codes)

| Код | Состояние | Поведение и выходные файлы |
|---|---|---|
| `0` | Полная проверка без открытых замечаний (`complete=true`, `open_remarks=0`, `stale=false`) | Пишутся `register.json` и `register.xlsx`, stdout JSON `status="passed"` |
| `10` | Полная проверка, обнаружены открытые расхождения/замечания (`complete=true`, `open_remarks>0`) | Пишутся `register.json` и `register.xlsx`, stdout JSON `status="remarks_open"` |
| `20` | Неполная или устаревшая проверка (`complete=false` / `stale=true` / ошибки чтения отдельных файлов / неоднозначные пары) | Пишутся `register.json` (с `unchecked_items`) и `register.xlsx` (лист `Непроверенные`), stdout JSON `status="incomplete"` |
| `30` | Операция отменена (`--cancel-file` или Ctrl+C) | Принятая ведомость в `--out` **не** создаётся |
| `2` | Ошибка параметров командной строки, невалидный JSON манифеста или критическая ошибка ввода-вывода | Выходные файлы не принимаются, stdout/stderr содержит ошибку |
