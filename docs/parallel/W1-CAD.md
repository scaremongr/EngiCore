# W1-CAD · Сохранность DWG и математика преобразований

## База и границы

- Ветка: `feat/w1-cad`
- Рабочее дерево: `C:\2_WORK\AiCore-W1-CAD`
- Базовый коммит `main`: `9d8553d705182c8f665d389f15b38a6feaca6bc8` (`9d8553d`)
- Основной репозиторий `C:\2_WORK\AiCore`, `AiCore-CAD`, `AiCore-audit-58f4252` (только чтение) и `VProject` не изменялись.
- Пакеты: `CAD-01`, `CAD-02`, `CAD-03`.
- Статус: **готово к независимой приёмке**.

## Коммиты реализации

- `4846479` — `CAD-01: verify saved DWG readback, reject critical writer warnings, atomic replace`
- `bb72373` — `CAD-02: exact 2D and OCS rotation for Ellipse, Arc, Circle, LwPolyline, and MText`
- `55a418d` — `CAD-03: exact Arc/Circle clip_to_polygon and explicit clip_mode center separation`

## Изменённые файлы

- `dwg_core/DwgHelpers.cs` — `IsCriticalWriterNotification`, `TryValidateEntityGeometry`, `SaveDocumentVerified`, проверка снимков листов (число и гистограмма типов объектов) до записи и после повторного чтения временного файла, атомарная замена `File.Replace` без предварительного удаления целевого файла.
- `dwg_core/Builder/ProceduralGeometry.cs` — `GetArbitraryAxisBasis` (AutoCAD Arbitrary Axis Algorithm), `ValidateCanRotateEntity2D`, явный точный поворот `Ellipse`, `Arc`, `Circle`, `LwPolyline` (включая `+Z`, `-Z` и наклонные нормали), `MText`, `TextEntity`, `Insert`.
- `dwg_core/Builder/DwgGeometryModifier.cs` — использование `SaveDocumentVerified` и возврат `save_verified: true`; preflight-валидация всех объектов перед поворотом; явный `clip_mode` (`"geometry"` по умолчанию / `"center"` / `"by_center"`); точное аналитическое отсечение `Circle` и `Arc` (`+Z` и `-Z`) против простого многоугольника; диагностированный отказ для неподдерживаемых в режиме `"geometry"` типов (`Ellipse`, `Polyline3D` и др.) и наклонных плоскостей.
- `src/core/AiDwgEngine.cpp` — защитная проверка `parser_warnings` на критические ошибки/потери записи (`Writer Error:`, `Invalid entity`, `dropped` и др.) и флага `save_verified` до коммита черновика.
- `dwg_core/Tests/W1CadTests.cs` и регистрация в `dwg_core/Tests/DwgCoreSelfTests.cs` — группы `w1_cad01_safe_write_verification`, `w1_cad02_rotation_matrix_and_ocs`, `w1_cad03_clip_arc_circle_and_modes`.

## Локализация дефекта и результаты до / после

### CAD-01 · Запись без скрытой потери объектов

- **Локализация по стадиям (`Ellipse.dwg`, поворот +90°, +270°, −90°, ACadSharp 3.8.67):**
  - До `ApplyTransform`: `C=(30,20,0), Major=(12,0,0), N=(0,0,1), Ratio=0.4`.
  - После `Ellipse.ApplyTransform(rot)` (дефект **ACadSharp 3.8.67**): `Major` остался `(12,0,0)`, `Normal` стал `(NaN, NaN, NaN)`, `Ratio` — `NaN` при ±90°/270° (на остальных углах `Major` не поворачивался, а при 1°/45°/−45° инвертировалась `Normal`).
  - На записи `DwgWriter` выдавал `Warning: Invalid entity ACadSharp.Entities.Ellipse with handle 71` и удалял сущность из файла.
  - После повторного чтения: `0` сущностей при прежнем `ok=true, complete=true`.
- **Поведение после `CAD-01` (до `CAD-02`):** поворот `Ellipse` на 90° блокировался на стадии `pre-write` с `EXIT=1`, диагностикой `invalid Ellipse (... N=NaN, Ratio=NaN)`, исходный и заранее существующий целевой файлы и кэш остались неизменными. Некритические предупреждения (например, метаданные) не считаются фатальными.

### CAD-02 · Повороты (5 типов × 13 углов + OCS)

- **До (`9d8553d`):** `41/65 OK` (`Ellipse: 1/13` — 9 `GEOMETRY`, 3 `LOST`; `Arc: 1/13` — 12 `ARC_ANGLES`, т.к. ACadSharp `Arc.ApplyTransform` вычитает угол вместо прибавления; `Circle: 13/13`, `Line: 13/13`, `Bulge: 13/13`). Также на наклонной нормали `(0.6,0,0.8)` ACadSharp искажал `Circle.Radius` (`12 → 4.32`), вершины `LwPolyline` и не поворачивал `MText.AlignmentPoint`.
- **После (`bb72373` / `55a418d`):**
  - Прямой прогон `AiDwgCore.exe`: **`65/65 OK`**.
  - Публичный `AiAgentService::executeTool("modify_dwg_geometry")` через `AiCore.dll`: **`65/65 OK`** (`save_verified=true`).
  - Копия эталона `audit/samples/Ellipse.dwg` (+90°): `ok=true, save_verified=true, src_unchanged=true`, `C=(-20,30,0), axis=(7.35e-16,12,0), ratio=0.4, normal=(0,0,1)`.
  - Контрольная дуга `(30,20), R=12, 0…180°` после `+90°`: центр `(-20,30)`, начало `(-20,42)` (`90°`), середина `(-32,30)` (`180°`), конец `(-20,18)` (`270°`), нормаль `+Z`.
  - Проверены смещённый центр вращения, обратный поворот (+37°/−37°), наклонная нормаль `(0.6,0,0.8)` для `Arc`/`Circle`/`Ellipse`/`LwPolyline`, нормаль `(0,0,−1)` для `Arc`, сохранность соседней контрольной сущности и отказ для неподдерживаемого наклонного `TextEntity` до изменения файла.

### CAD-03 · Отсечение `clip_to_polygon`

- **До (`9d8553d`):** из 112 вызовов `file=90, noop=18, rejected=4, src_unchanged=112/112`. Для `Arc` и `Circle` `(30,20), R=12` с границей `x≤27` оба объекта молча удалялись (`after_cnt=0`), для `Ellipse` и `Poly3D` возвращался тихий `noop=true`.
- **После (`55a418d`):**
  - Прямой прогон и публичный `modify_dwg_geometry` (`AiCore.dll`): **`total=112, file=90, noop=16, rejected=6, src_unchanged=112/112`**, **`0` дефектов**.
  - `Circle` `(30,20), R=12`, `x≤27`, `inside` → 1 `Arc`: `104.477512°…255.522488°` (`1.823477…4.459709 рад`), `R=12`, `N=+Z`.
  - `Arc` `(30,20), R=12, 0…180°`, `x≤27`, `inside` → 1 `Arc`: `104.477512°…180°` (`1.823477…3.141593 рад`), `R=12`, `N=+Z`.
  - `LineZ` `(10,10,8)→(50,10,21)`, `x≤27` → конец `(27, 10, 13.525)`.
  - Явный `clip_mode: "center"` (совместимость отбора по центру) проверен публично на `Circle`: `ok=true, deleted_count=1`.
  - `Bulge` (`offset` и `clip_to_polygon`), `Ellipse` (`clip_to_polygon` в `"geometry"`), `Poly3D` (`clip_to_polygon` в `"geometry"`), `break`, `invalid` — явный диагностированный отказ без создания/порчи файла.
  - В `W1CadTests.CheckClipToPolygon` дополнительно проверены `outside`, центр по обе стороны границы и на границе, внутреннее/внешнее касание, 4 пересечения (2 непересекающиеся дуги), отсутствие пересечений и неизвестный `clip_mode`.

## Команды и итоги проверок

1. Полный прогон `verify.ps1 -Mode All` на `55a418d` (с `$env:_CL_='/MP2'` и `-PackageSource "$env:USERPROFILE\.nuget\packages"`):
   - `ok: true`, длительность `893.396s`, логи: `artifacts/verify/`, сводка: `artifacts/verify/summary.json`.
   - `cad_groups_passed: 123` (`net8.0`, 0 предупреждений/ошибок; включая `w1_cad01_safe_write_verification`, `w1_cad02_rotation_matrix_and_ocs`, `w1_cad03_clip_arc_circle_and_modes`).
   - `qtest_passed: 368`, `qtest_failed: 0`, `qtest_skipped: 0`, `qtest_blacklisted: 0`.
   - `mandatory_checked: 302`, `mandatory_missing: 0`.
   - `desktop_ctest`: 8/8 (`AiCoreUiTests`: 32 passed, 0 failed, 0 skipped).
   - `headless_ctest`: 7/7.
   - Недоступные на хосте проверки (без изменений): live VProject DB, полевой тест C03, вторая машина C04, LibreOffice `soffice.exe`, внешние облачные LLM.
2. Отдельная проверка `.NET Framework 4.8`:
   - `dotnet build dwg_core/AiDwgCore.csproj -c Release -f net48 --source "$env:USERPROFILE\.nuget\packages"` — 0 предупреждений, 0 ошибок.
   - `dwg_core\bin\Release\net48\AiDwgCore.exe --self-test` — exit 0.
3. Публичный маршрут `modify_dwg_geometry` через `probe.exe` (копия в scratch, линкованная к `C:\2_WORK\AiCore-W1-CAD\build_cmake\bin\Release\AiCore.dll` и `dwg_core\bin\Release\net8.0\AiDwgCore.exe`):
   - `PUBLIC ANGLES: 65/65 OK`
   - `AUDIT SAMPLE Ellipse.dwg +90°: ok=True, save_verified=True, src_unchanged=True`
   - `PUBLIC CAD: total=112, file=90, noop=16, rejected=6, src_unchanged=112/112`
   - `PUBLIC clip_mode=center inside Circle: ok=True, deleted=1`

## Известные ограничения и запрос интегратору

- Общие файлы (`src/core/AiAgentToolSchemas.cpp`, доска, CI, `CMakeLists.txt`, `*.pri`, `dwg_core/AiDwgCore.csproj`, UI) не изменялись.
- **Запрос интегратору (необязательное улучшение документации схемы):** в `src/core/AiAgentToolSchemas.cpp` (описание `modify_dwg_geometry`, строка ~595) добавить параметр `clip_mode?:'geometry'|'center'` (синоним `'by_center'`) и указать, что геометрическое отсечение по умолчанию поддерживает `Line`, `LwPolyline` (без bulge), `Arc` и `Circle` (`±Z`), а для `Ellipse`/прочих типов требуется `clip_mode:'center'`.
- Геометрическое отсечение полилиний с `bulge`, `Ellipse`, `Polyline3D` и `Arc`/`Circle` с наклонной нормалью не поддерживается (возвращается явный отказ).
- Поворот `Insert`, `TextEntity`, `Hatch`, `Solid` с наклонной нормалью не поддерживается (preflight-отказ до изменения документа).
- В `SaveDocumentVerified` сверяются число и гистограмма типов объектов на каждом листе; при переназначении handle (например при экспорте DXF) валидация не даёт ложного отказа.
- Следующий шаг: независимая приёмка интегратором ветки `feat/w1-cad` и синхронизация схемы `modify_dwg_geometry`.
