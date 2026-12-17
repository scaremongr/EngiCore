# Спецификация `Building IR v1` (`project_twin.json`) и контракт синхронизации

Редакция от 17.12.2026. Опорный технический контракт для направлений [`P6` (Project Twin & Sync), `P7` (Arch 2D CAD) и `P8` (3D OpenBIM & 2D Slicing)](../roadmap/FUTURE_3D_BIM_SYNC.md). Живой пример полного двухэтажного дома по этой схеме — [`project_twin.example.json`](../../examples/house_2f_pilot/00_Brief/project_twin.example.json).

---

## 1. JSON-схема `project_twin.json` (`schema_version: 1`)

Модель описывает объект **топологически** (оси, уровни, `host_wall_id`, смещения вдоль стены), а не через дублирование сотен абсолютных 2D/3D-координат:

| Корневое поле | Тип | Обязательность | Назначение и ключевые поля |
|---|---|---|---|
| `schema_version` | `int` | Обязательно (`1`) | Версия контракта IR |
| `project` | `object` | Обязательно | `{ code, name, stage, units: "mm", standards_profile: "RU_GOST" \| "ISO_5457" \| "ASME_Y14", total_area_m2? }` |
| `grid` | `object` | Обязательно | `{ x: [{ id, coord_mm }], y: [{ id, coord_mm }] }` — возрастающие координаты в ModelSpace |
| `levels` | `array` | Обязательно | `[{ id, name, elevation_mm, slab_thickness_mm, clear_height_mm }]` |
| `wall_types` | `array` | Обязательно | `[{ id, thickness_mm, load_bearing, material, layer }]` |
| `walls` | `array` | Обязательно | `[{ id, level, type, from: AxisAnchor, to: AxisAnchor, height_to_level? }]`, где `AxisAnchor = { axis_x, axis_y, dx_mm?, dy_mm? }` |
| `openings` | `array` | Обязательно | `[{ id, mark, kind: "window" \| "door", host_wall_id, offset_mm, width_mm, height_mm, sill_mm, swing? }]` |
| `shafts` | `array` | Опционально | `[{ id, kind: "stair" \| "wet_mep", levels: [...], anchor: AxisAnchor, width_mm, depth_mm, meta? }]` — сквозные узлы через этажи |
| `rooms` | `array` | Обязательно | `[{ id, number, name, level, bounds_axes_or_mm, wall_ids?: [...], area_m2 }]` |
| `roof` | `object` | Опционально | `{ type: "gable" \| "hip" \| "flat", base_level, ridge_elevation_mm, slope_deg, overhang_mm, ridge_axis }` |
| `mep` | `object` | Опционально | `{ electrical_panels: [{ id, level, host_wall_id, offset_mm, voltage_v, cos_phi, groups: [...] }], heating?: {...} }` |
| `artifacts` | `array` | Опционально | `[{ logical_id, path, kind: "dwg" \| "ifc" \| "xlsx" \| "docx" \| "pdf", depends_on: [...], source_ir_sha256, file_sha256, status }]` |

### Правило разрешения координат (Resolver)
Для любой привязки `AxisAnchor { axis_x, axis_y, dx_mm, dy_mm }`:
- `X = grid.x[axis_x].coord_mm + (dx_mm ?? 0)`
- `Y = grid.y[axis_y].coord_mm + (dy_mm ?? 0)`

Любое изменение `grid.x["Б"]` или `grid.x["2"]` автоматически пересчитывает геометрию всех стен, проёмов, зон помещений и трасс в компиляторах 2D (`dwg_core`) и 3D (`IfcBuilder`).

---

## 2. Детерминированный валидатор (`validate_project_twin`)

Перед запуском компиляторов 3D IFC / 2D DWG / Docs движок **обязан** выполнить детерминированную проверку IR и вернуть структурированный список `errors[]` / `warnings[]`:

1. **Уникальность идентификаторов:** все `id` осей, уровней, стен, проёмов, шахт, помещений и щитов уникальны без учёта регистра.
2. **Монотонность сетки и уровней:** `grid.x[].coord_mm`, `grid.y[].coord_mm` и `levels[].elevation_mm` строго возрастают (шаг между осями `> 0`, высота этажа `>= 2000 мм`).
3. **Валидность ссылок (`host_wall_id`, `level`, `type`, `axis_x/y`):** ни один элемент не ссылается на несуществующую ось, уровень, тип стены или стену-хост.
4. **Проверка проёмов внутри стены (`0 < offset_mm` и `offset_mm + width_mm <= wall_length_mm`):** окно или дверь не могут выходить за торцы стены; сумма проёмов на одной стене не пересекается между собой (зазор минимум `100 мм` простенка, иначе `error`).
5. **Сквозная согласованность шахт (`shafts`):**
   - у лестничной шахты границы `anchor + [width_mm, depth_mm]` не должны перерезаться несущими стенами на перечисленных в `levels[]` этажах;
   - мокрая/инженерная шахта проверяется на попадание внутрь граничных габаритов мокрых помещений на каждом связанном уровне.
6. **Сверка площадей и нагрузок:** заявленная `area_m2` помещения не расходится более чем на `5%` от расчётной геометрии; суммарная установленная нагрузка групп щита ЭОМ согласована с кабелем/автоматом ввода.

---

## 3. Семантический Diff (`diff_project_twin`) и контроль устаревания

При изменении `project_twin.json` инструмент `diff_project_twin(old_twin, new_twin)` вычисляет не текстовый построчный diff, а **инженерную сводку**:

```json
{
  "ok": true,
  "has_changes": true,
  "old_ir_sha256": "...",
  "new_ir_sha256": "...",
  "axes_changed": [{ "axis": "y:Б", "from_mm": 4200, "to_mm": 4600 }],
  "levels_changed": [],
  "elements_modified": ["wall:W_B", "opening:D_102"],
  "derived_deltas": [
    { "kind": "room_area", "id": "room:103", "from": 32.6, "to": 35.1, "unit": "m2" }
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

Все каскадные обновления выполняются только через `AiDraftTransaction` + окно согласования **Плана изменений** (никогда не перезаписывают пользовательские файлы без подтверждения).

---

## 4. Неразрушающая работа с 2D-оформлением (`sheet_overrides.json`)

Чтобы ручная или агентная правка оформления на листах DWG **не терялась** при повторной компиляции из `Building IR`:

1. **Строгое разделение слоёв DWG:**
   - слои с префиксом **`IR_*`** (например, `IR_Стены`, `IR_Оси`, `IR_Проёмы`, `IR_Размеры`, `IR_Помещения`) полностью принадлежат компилятору и перестраиваются детерминированно;
   - пользовательские/дополнительные слои без префикса `IR_` (например, `USER_Заметки`, `Примечания_ГИП`) **сохраняются без изменений** при перекомпиляции.
2. **Файл переопределений аннотаций (`sheet_overrides.json`):**
   - привязывается к устойчивым семантическим ID из IR (`"dim:axis:1-2"`, `"tag:room:103"`, `"callout:stair:1"`);
   - хранит относительные сдвиги текста/размерной линии (`offset_dx_mm`, `offset_dy_mm`), переопределение подписи или скрытие (`hidden: true`) конкретно на указанном листе (`layout`).

---

## 5. Архитектурное ограничение по 3D-стеку (`P8 · BIM3D01–04`)

Чтобы сохранить быструю переносимую сборку (`Qt 6.10 MSVC + C++20` и `.NET 4.8`) без проблем лицензирования и гигабайтных зависимостей:
- **`BIM3D01` (`AiIfcBuilder`) и `BIM3D02` (2D-слайсер `IFC → DWG`)** реализуются на **чистом C++20** поверх уже существующего `src/core/engineering/` (прямая генерация валидного IFC4 STEP для прямоугольных/полигональных стен, проёмов, перекрытий, лестниц, двускатных/плоских крыш и ортогональных сечений).
- **`BIM3D04` (машиностроительные NURBS / STEP / IGES)** оформляется **строго опциональным** внешним CLI/плагинным адаптером (OpenCASCADE / FreeCAD headless), включаемым только при наличии в окружении.
