# Спецификация `Project Twin` / `Building IR v1` (`project_twin.json`)

Редакция от 17.12.2026. Опорный технический контракт для направлений [`P6` (Project Twin & Sync), `P7` (Arch 2D CAD) и `P8` (3D OpenBIM & 2D Slicing)](../roadmap/FUTURE_3D_BIM_SYNC.md). Живой пример двухэтажного дома по этой схеме — [`project_twin.example.json`](../../examples/house_2f_pilot/00_Brief/project_twin.example.json).

---

## 1. Двухслойная архитектура: Универсальное ядро + Доменные пакеты

Чтобы `EngiCore` не был прибит гвоздями только к зданиям (и мог одинаково работать со стройкой, машиностроением, транспортом, авиацией или электротехникой), формат `project_twin.json` (`schema_version: 1`) жёстко разделён на **2 слоя**:

### Слой 1 · Универсальное ядро (`AiProjectTwin` + `AiProjectTwinSync` в `src/core/twin/`)
Не знает про стены, окна, этажи или IFC. Хранит общие для любой инженерной отрасли сущности:

| Корневое поле | Тип | Обязательность | Универсальное назначение |
|---|---|---|---|
| `schema_version` | `int` | Обязательно (`1`) | Версия контракта двойника |
| `domain` | `string` | Обязательно | Идентификатор доменного пакета (`"aec_building_v1"`, `"mech_assembly_v1"`, `"generic"`) |
| `project` | `object` | Обязательно | `{ code, name, stage, units, standards_profile, metrics? }` |
| `parameters` | `object` | Опционально | Именованные параметры `{ name: { value, unit, formula?, description? } }` |
| `datums` | `object` | Обязательно | Опорная сетка/плоскости `{ x: DatumAxis[], y: DatumAxis[], z?: DatumAxis[] }` *(для зданий — оси `1–4`, `А–В` и уровни; для авто/авиа — станции `STA`, батоксы `BL`, ватерлинии `WL`)* |
| `nodes` | `array` | Опционально | Универсальное дерево узлов/сборки `[{ id, kind, parent_id?, host_id?, datum_ref?, props?, material?, layer? }]` |
| `constraints` | `array` | Опционально | Связи `[{ id, kind: "attached_to" \| "aligned_with" \| "fits_inside" \| "no_clash_with", source_id, target_id, params? }]` |
| `domain_data` | `object` | Опционально | Типизированный словарь выбранного домена (`domain`), интерпретируемый его плагином |
| `artifacts` | `array` | Опционально | Граф файлов `[{ logical_id, path, kind: "dwg" \| "ifc" \| "step" \| "xlsx" \| "docx" \| "pdf", depends_on: [...], source_ir_sha256?, file_sha256?, status }]` |

#### Интерфейс подключаемого домена `IAiTwinDomainPack` + `AiTwinDomainRegistry`
Ядро (`AiProjectTwin` / `AiProjectTwinSync`) делегирует отраслевую логику зарегистрированному плагину по `domain`:
- `QString domainId() const` — например `"aec_building_v1"`, `"mech_assembly_v1"`, `"generic"`;
- `bool validate(const AiProjectTwin &twin, QStringList &errorsOut, QStringList &warningsOut) const`;
- `QJsonArray computeDerivedDeltas(const AiProjectTwin &oldTwin, const AiProjectTwin &newTwin) const`;
- `QString formatDomainDigest(const AiProjectTwin &twin) const` — компактная доменная выжимка (~1–2k токенов).

Ядро **самостоятельно и без участия домена** выполняет: загрузку/сохранение, расчёт канонического SHA-256, универсальную валидацию (уникальность ID, монотонность `datums.x/y/z`, целостность `parent_id`/`host_id`, проверку отсутствия циклов в `artifacts[].depends_on`), универсальный `diff_project_twin`, `check_project_sync`, `sheet_overrides.json` и базовый дайджест для чата.

---

### Слой 2 · Первый встроенный пакет: `aec_building_v1` (`AiAecBuildingDomainPack`)
Регистрируется в `AiTwinDomainRegistry` по умолчанию для `domain == "aec_building_v1"` и работает со следующими данными:
- `datums.x`, `datums.y` — координационные оси; `datums.z` — уровни/отметки (`elevation_mm`, `meta.slab_thickness_mm`, `meta.clear_height_mm`).
- `domain_data`:
  - `wall_types`: `[{ id, thickness_mm, load_bearing, material, layer }]`;
  - `walls`: `[{ id, level, type, from: AxisAnchor, to: AxisAnchor, height_to_level? }]`, где `AxisAnchor = { axis_x, axis_y, dx_mm?, dy_mm? }`;
  - `openings`: `[{ id, mark, kind: "window" \| "door", host_wall_id, offset_mm, width_mm, height_mm, sill_mm, swing? }]`;
  - `shafts`: `[{ id, kind: "stair" \| "wet_mep", levels: [...], anchor: AxisAnchor, width_mm, depth_mm, meta? }]`;
  - `rooms`: `[{ id, number, name, level, bounds_mm, wall_ids?: [...], area_m2 }]`;
  - `roof`: `{ type: "gable" \| "hip" \| "flat", base_level, ridge_elevation_mm, slope_deg, overhang_mm, ridge_axis }`;
  - `mep`: `{ electrical_panels: [...], heating?: {...} }`.

#### Правило разрешения координат (`AxisAnchor → (X, Y)`)
- `X = datums.x[axis_x].coord_mm + (dx_mm ?? 0)`
- `Y = datums.y[axis_y].coord_mm + (dy_mm ?? 0)`

Любое изменение `datums.y["Б"]` или `datums.x["2"]` автоматически смещает привязанные стены, проёмы, помещения и трассы при компиляции 2D/3D.

---

## 2. Детерминированный валидатор (`validate_project_twin`)

Проверка выполняется в 2 шага: сначала **универсальные правила ядра**, затем **правила активного `IAiTwinDomainPack`**:

### Универсальные правила (все домены):
1. Уникальность всех `id` в `datums`, `nodes`, `constraints`, `artifacts` (без учёта регистра).
2. Монотонность координат в `datums.x[]`, `datums.y[]`, `datums.z[]` (строго возрастающие значения).
3. Целостность ссылок `parent_id`, `host_id`, `datum_ref`, `source_id`, `target_id`.
4. Ацикличность графа `artifacts[].depends_on` (топологическая проверка DAG).

### Доменные правила `aec_building_v1`:
5. Валидность `host_wall_id`, `level` (ссылка на `datums.z[].id`), `type` (ссылка на `wall_types[].id`), осей `axis_x/axis_y`.
6. Проёмы строго внутри длины стены-хоста (`0 < offset_mm` и `offset_mm + width_mm <= wall_length_mm`) с простенком/зазором между проёмами на одной стене `>= 100 мм`.
7. Сквозные шахты (`shafts`) согласованы по всем связанным уровням `levels[]` (лестничный проём не перерезается несущей стеной; инженерная шахта остаётся внутри габаритов здания).
8. Сверка площадей `rooms[].area_m2` с геометрией `bounds_mm` (допуск ≤ 5%) и согласованность нагрузок `mep`.

---

## 3. Семантический Diff (`diff_project_twin`) и контроль устаревания

`diff_project_twin(old_twin, new_twin)` вычисляет универсальную инженерную сводку (+ `derived_deltas` от доменного плагина):

```json
{
  "ok": true,
  "domain": "aec_building_v1",
  "has_changes": true,
  "old_ir_sha256": "...",
  "new_ir_sha256": "...",
  "parameters_changed": [],
  "datums_changed": [{ "axis": "y:Б", "from_mm": 4200, "to_mm": 4600 }],
  "nodes_added": [],
  "nodes_modified": ["wall:W1_AXIS_B", "opening:D_102"],
  "nodes_removed": [],
  "derived_deltas": [
    { "kind": "room_area", "id": "room:R103", "from": 32.6, "to": 35.1, "unit": "m2" }
  ],
  "stale_artifacts": [
    "01_AR/AR_01_Plan_1F.dwg",
    "01_AR/AR_02_Plan_2F.dwg",
    "03_MEP/EOM_01_Plan_and_Schematic.dwg",
    "04_Docs/BOQ_House_2F.xlsx",
    "04_Docs/PZ_House_2F.docx",
    "05_PDF/2026-IJS-01_Full_Album.pdf"
  ]
}
```

Все каскадные обновления выполняются только через `AiDraftTransaction` + окно согласования **Плана изменений**.

---

## 4. Неразрушающая работа с 2D-оформлением (`sheet_overrides.json`)

1. **Строгое разделение слоёв DWG:**
   - слои с префиксом **`IR_*`** принадлежат компилятору и перестраиваются детерминированно;
   - пользовательские слои без префикса `IR_` сохраняются без изменений.
2. **Файл переопределений аннотаций (`sheet_overrides.json`):** привязывается к устойчивым ID элементов двойника (`"dim:axis:1-2"`, `"tag:room:R103"`, `"callout:part:P1"`) и хранит ручные смещения/подписи на конкретном листе.

---

## 5. Архитектурное ограничение по 3D-стеку (`P8 · BIM3D01–04`) и проверка универсальности

- **Строительство (`aec_building_v1` → IFC4 + 2D DWG):** чистый C++20 в `src/core/engineering/` (`AiIfcBuilder` + 2D-слайсер) без тяжёлых внешних 3D-библиотек.
- **Машиностроение / Авто / Авиа (`mech_assembly_v1` / `aero_v1` → STEP/IGES + 2D DWG):** опциональный внешний адаптер поверх OpenCASCADE / FreeCAD headless, подключаемый под флагом и не ломающий базовую сборку.
- **Обязательный тест универсальности ядра (`tests/tst_AiTwin.cpp`):** проверяет одновременно и строительный пример (`aec_building_v1` — [`project_twin.example.json`](../../examples/house_2f_pilot/00_Brief/project_twin.example.json)), и минимальный машиностроительный/общий двойник (`mech_assembly_v1` с параметрами, плоскостями `datums`, узлами сборки `nodes` и графом `artifacts`), доказывая отсутствие жёсткой привязки ядра к домам.
