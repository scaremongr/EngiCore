# W2-PLOT · Печать настроенных DWG в PDF (`USER-001`, `USER-002`)

## База, зависимость и границы

- Ветка: `feat/w2-plot`
- Рабочее дерево: `C:\2_WORK\AiCore-W2-PLOT`
- Базовый коммит: `064d468540cd159ac5e3d0f69730df40cd0d2d6b` (`064d468`, **зависимость от `feat/w1-cad`**, т.к. `main` ещё не содержит `064d468`).
- `feat/w1-cad`, `main`, чужие деревья, Office PDF merger, QA-стенд и общие сборочные файлы не изменялись.
- Статус: **готово к финальной приёмке W2-PLOT** (внешняя сверка с парой реального AutoCAD DWG/PDF остаётся отдельной открытой задачей).

## Коммиты реализации

- `d2bd419` — `W2-PLOT-01: honor PlotSettings scale/origin/rotation/margins/CTB and atomic PDF save`
- `109bbdc` — `W2-PLOT-02: add per-sheet plot protocol, strict mode, input_dir publish, and W2 tests`
- `be0de52` — `W2-PLOT-03: enforce boundary guard, atomic per-layout commit, PC3/SHX checks, and schemas`

## Заключительная итерация (`CAD-NEXT`)

### 1. Границы файлового доступа (`input_dir`, `folder_path`, `style_search_paths`, рекурсивный обход)

- `AiDwgEngine.cpp::publishDwgAlbum` теперь вызывает `forwardBoundaryArgsToDwgCore(args, req)` и отклоняет конфликтующие `input_dir` / `folder_path`.
- `AlbumPublisher.cs::PublishAlbum` и `DwgRenderer.cs` (`ExportVector`, `ResolvePlotPlan`, `ResolveSheetPlotStyle`, `FindStyleSheetFile`) проверяют `FileBoundaryGuard.IsReadAllowed(...)` для:
  - `input_dir` и `folder_path` до обращения к ФС;
  - каждого каталога в `style_search_paths[]`;
  - каждого обнаруженного `.dwg`/`.dxf` при обычном и рекурсивном (`recursive: true`) обходе;
  - каждого `drawings[].file_path`;
  - каждого найденного `.ctb`/`.stb` и `RasterImage`.
- **Предложение владельцу политики (`src/core/AiFileBoundaryPolicy.cpp`):** файл намеренно не изменялся в рамках зоны `W2-PLOT`. Сейчас `kTopReadKeys` содержит `"folder_path"`, но не содержит `"input_dir"` и массив `"style_search_paths"`. Рекомендуется добавить `"input_dir"` в `kTopReadKeys` и проверку элементов массива `"style_search_paths"` в C++-политике для двойного эшелона до запуска `AiDwgCore.exe`.

### 2. Атомарность при сбое последнего листа (`per_layout` и `both`)

- Постраничные PDF в `AlbumPublisher.cs` теперь пишутся во временные файлы `.aidwg_tmp_page_<guid>.pdf` и заменяют целевые (`File.Replace` / `File.Move`) **только после** успешного рендера всех листов, всех проверок `strict` и сохранения итогового `merged` PDF (в режиме `both`).
- При сбое последнего листа (включая `strict: true`) все временные файлы удаляются в `finally`, заранее существующие PDF и исходные DWG остаются байт-в-байт неизменными.

### 3. Строгий и обычный режимы для `PC3/PMP`, `SHX`, `STB`, `PlotType.View`, `XRef`, растров

- `DwgRenderer.cs::ResolvePlotPlan` дополнительно выявляет:
  - пользовательские `SystemPrinterName` с `.pc3`/`.pmp` → `pc3_unsupported:<name>`;
  - реально используемые на листе/в ModelSpace (при наличии viewport) текстовые стили с `.shx` (`Filename` / `BigFontFilename`) → `shx_substituted:<font>`.
- В `strict: true` блокируются все перечисленные случаи (`plot_style_missing`, `stb_unsupported`, `pc3_unsupported`, `shx_substituted`, `xref_*`, `raster_*`, `unsupported_plot_type`, `empty_output`) без записи частичных файлов.
- В `strict: false` предупреждения содержат имя конкретного листа, что было подменено/пропущено, и последствия (отличия полей, ширин строк, цветов/толщин).

### 4. Видимость в схемах (`Full` / `All` / `Compact`) и `Auto`-маршрутизация

- Обновлены **только** `publish_dwg_album` (`input_dir`, `folder_path`, `recursive`, `strict`, `style_search_paths`, `rotation_deg`, уточнения `respect_plot_settings` и `output_mode`) и `modify_dwg_geometry` (`clip_mode` в `operations.items.properties`) в `src/core/AiAgentToolSchemas.cpp`.
- Проверка через `AiCore.dll`:
  - `publish_dwg_album`: `defs=28, all=28, compact=28`, все 9 ключей присутствуют во всех трёх профилях.
  - `modify_dwg_geometry`: `clip_mode` присутствует в `defs`, `all` и `compact`.
- `Auto`-маршрутизация на запросе *«Напечатай все листы по сохранённым настройкам AutoCAD, собери PDF без изменения чертежей»*:
  - с расширением `['dwg']` → `groups=['dwg_analysis', 'expertise_pdf', 'dwg_edit']`, **`publish_dwg_album` видим**;
  - без расширения `[]` (и без слова «альбом») → `groups=['dwg_analysis', 'expertise_pdf']`, **`publish_dwg_album` не виден** (т.к. `AiAgentService.cpp:2427` проверяет «альбом», но не «напечатай»/«печат»/«распечат»).
  - **Запрос интегратору (`src/core/AiAgentService.cpp:2427`):** добавить `"напечатай"`, `"печат"`, `"распечат"`, `"plot"`, `"publish"` в список ключевых слов группы `dwg_edit` (файл не изменялся — вне зоны `W2-PLOT`).

### 5. Финальная проверка на чистом коммите `be0de52`

- `tools\verify.ps1 -Mode All` на чистом `be0de52` (`git_dirty: false`, последовательная предсборка `--parallel 1` / `_CL_=/MP1` / `MSBUILDDISABLENODEREUSE=1`): **`ok: true`**, `duration_sec: 330.435`, `cad_groups_passed: 124`, `qtest_passed: 368`, `failed: 0`, `skipped: 0`, `blacklisted: 0`, `mandatory_checked: 302`, `mandatory_missing: 0`, Desktop CTest 8/8, Headless CTest 7/7.
- `dotnet build dwg_core/AiDwgCore.csproj -c Release -f net48` + `--self-test`: 0 предупреждений, 0 ошибок, exit 0.
- Публичный маршрут `AiCore.dll` (`verify_cad_next.py`): запрещённый `input_dir` → `ok=False`, запрещённый `style_search_paths` → `ok=False`, конфликт `input_dir`/`folder_path` → `ok=False`, разрешённый `input_dir` → `ok=True`, 10 стр., независимо перечитанных PyMuPDF.
- **Граница внешней проверки:** обезличенной пользовательской пары `DWG + эталонный PDF от AutoCAD` на хосте по-прежнему нет, `accoreconsole.exe`/`acad.exe` в `C:\Program Files\Autodesk` отсутствуют; полный паритет с AutoCAD по синтетике не заявляется.
- `9a28e29` — `W2-PLOT: record independent PDF verification results and handoff notes`
- `be0de52` — `W2-PLOT-03: enforce boundary guard, atomic per-layout commit, PC3/SHX checks, and schemas`

## Изменённые файлы (всего за ветку)

- `dwg_core/DwgRenderer.cs` — `SheetPlotPlan`, `ResolvePlotPlan`, `ResolveSheetPlotStyle`, `PlotStyleScope(bool, PlotStyleFile, bool)`, `plotClipBox`, `DescribeLayoutPlotSettings`, проверки `FileBoundaryGuard` на `style_search_paths`, `.ctb`/`.stb` и `RasterImage`, диагностика `PC3/PMP` и ссылаемых `SHX`-шрифтов (с именем листа и последствиями), защита от подмешивания масштаба модели в `PaperSpace LayoutInformation`.
- `dwg_core/Rendering/PdfVectorCanvas.cs` — атомарное сохранение PDF (`File.Replace`), поворот содержимого `0/90/180/270°` CCW через матрицу `cm` с закрывающим `Q`.
- `dwg_core/Rendering/AlbumPublisher.cs` — `input_dir`/`folder_path` (отклонение конфликтующих значений, `recursive`), сортировка по `TabOrder`, `FileBoundaryGuard` на `input_dir`/`folder_path`, `style_search_paths[]`, каждый найденный при рекурсии файл и каждый `drawings[].file_path`; двухфазный атомарный коммит `per_layout` и `both` (временные `.aidwg_tmp_page_*.pdf` удаляются в `finally`, существующие PDF не повреждаются при сбое последнего листа); `strict: true`, частичные переопределения, `plot_protocol[]`.
- `src/core/AiDwgEngine.cpp` — нормализация `input_dir`/`folder_path` (с отклонением конфликта) и обязательный вызов `forwardBoundaryArgsToDwgCore(args, req)` в `publishDwgAlbum`.
- `src/core/AiAgentToolSchemas.cpp` — точечно обновлены **только** две схемы:
  - `publish_dwg_album`: `input_dir`, `folder_path`, `recursive`, `strict`, `style_search_paths`, `rotation_deg`, `drawings[]` item props (`paper_format`, `scale`, `rotation_deg`, `plot_style`, `plot_style_path`), уточнена семантика сохранения `PlotSettings` по умолчанию и атомарности.
  - `modify_dwg_geometry`: добавлен `clip_mode` (`'geometry'|'center'`, синоним `'by_center'`) в описание и item-схему `operations`.
- `dwg_core/Tests/W2PlotTests.cs` и регистрация в `dwg_core/Tests/DwgCoreSelfTests.cs` — 12 секций (`w2_plot01_settings_scale_rot_ctb_strict_folder`): форматы, масштабы `1:2`/`1:5`/`fit`, `Inches`, `PlotOrigin`, `NOPLOT`, два CTB в одном альбоме, `ModelSpace Window`, `strict`/нестрогий режимы для отсутствующего `.ctb`/`.stb`/`PlotType.View`/`PC3`/`SHX`, `input_dir` + `recursive`, битый DWG, атомарность сбоя последнего листа в `per_layout` и `both`, `FileBoundaryGuard`, `rotation_deg` `90°`/`270°`.

## Видимость схем и Auto-маршрутизация

- `publish_dwg_album` в `defs` (Full), `All` и `Compact`: **28/28/28** полей; все ключи (`input_dir`, `folder_path`, `recursive`, `strict`, `style_search_paths`, `rotation_deg`, `respect_plot_settings`, `layouts`, `output_mode`) присутствуют во всех трёх режимах.
- `modify_dwg_geometry` (`operations[].clip_mode`): присутствует в `defs` (Full), `All` и `Compact` (**`True/True/True`**).
- **Auto-маршрутизация** для запроса `«Напечатай все листы по сохранённым настройкам AutoCAD, собери PDF без изменения чертежей»`:
  - с `ext=['dwg']`: группы `['dwg_analysis', 'expertise_pdf', 'dwg_edit']` → **`publish_dwg_album_visible = True`**.
  - без расширения `ext=[]`: группы `['dwg_analysis', 'expertise_pdf']` → **`publish_dwg_album_visible = False`** (в `src/core/AiAgentService.cpp:2427` есть `"альбом"`, но нет `"напечатай"`/`"печат"`/`"распечат"`/`"plot"`/`"publish"`).

## Независимая проверка PDF (PyMuPDF 2.2)

Допуски: размер страницы `±0.5 мм`, длина/координаты `±0.5 мм`, толщина линии `±0.01 мм`, RGB `±0.02`.

| Сценарий | До (`064d468`) | После (`be0de52`) |
| --- | --- | --- |
| `Win_Scale_1_2` (`Window 400×300`, `1:2`, A3) | `99.0 мм` (fit) | **`50.0 мм`** `(120.0, 83.5)`, `NOPLOT_TEST` скрыт |
| `Win_Fit` (`ScaledToFit`, A3) | `99.0 мм` | **`99.0 мм`** (`is_fit: true`) |
| `Rot_0` / `Rot_90` (`PaperRotation`) | `210×297` / `297×210`, `(10,10)` | `210×297` / `297×210`, `(10,10)` |
| `Rot_180` / `Rot_270` (`PaperRotation`) | `(10,10)` (без поворота) | **`(200.0, 287.0)`** / **`(287.0, 200.0)`** `(-20,-40)` |
| Явный `rotation_deg` `0/90/180/270` (асимметричная L-метка) | не поддерживалось | `0°:(10,10)`, `90°:(287,10)`, `180°:(200,287)`, `270°:(10,200)` |
| `Shift_25_15` (`PlotOriginX=25, Y=15`) | `(20.0, 20.0)` | **`(45.0, 35.0)`** |
| `CTB_RedThick` / `CTB_BlueThin` (один альбом) | `(0.76,0.11,0.11) 0.50 мм` оба | **`(1.0,0.0,0.0) 0.70 мм`** / **`(0.0,0.0,1.0) 0.13 мм`** (`ctb_file`) |
| `Custom_420x1200` / `Inch_Win` | `420×1200` / без `unitFactor` | **`420×1200 мм`** / **`279.4×215.9 мм`**, `upm=2/25.4` |
| Частичный `scale: "1:5"` на `Win_Scale_1_2` | сбрасывало `Window` | **`20.0 мм`**, `plot_settings_window` сохранён |
| Сбой последнего листа (`per_layout` и `both`) | частичная запись уже выполненных листов | **0 частичных файлов, существующие PDF и DWG не изменены, temp очищены** |
| `PC3/PMP`, `SHX`, `.stb`, `PlotType.View`, отсутств. `.ctb`/XRef | тихий fallback / не проверялось | `strict: true` блокирует; `strict: false` пишет предупреждение с листом, подменой и последствиями |

## Границы и безопасность (публичный маршрут `AiCore.dll`)

- Запрещённый `input_dir`: `ok=False` (заблокировано `FileBoundaryGuard`).
- Запрещённый `style_search_paths`: `ok=False` (заблокировано `FileBoundaryGuard`).
- Конфликт `input_dir` и `folder_path`: `ok=False` (явный отказ).
- Разрешённый `input_dir`: `ok=True`, `10` страниц подтверждены PyMuPDF.
- Рекурсивный `input_dir` внутри разрешённого корня: `ok=True`, `18` страниц (проверено в `W2PlotTests`).

## Проверки и команды

1. `tools\verify.ps1 -Mode All` на **чистой версии `be0de52`** (после последовательной предсборки `--parallel 1` / `_CL_=/MP1` / `MSBUILDDISABLENODEREUSE=1`):
   - `ok: true`, **`git_dirty: false`**, длительность `330.435s`, сводка: `artifacts/verify/summary.json`.
   - `cad_groups_passed: 124`.
   - `qtest_passed: 368`, `qtest_failed: 0`, `qtest_skipped: 0`, `qtest_blacklisted: 0`.
   - `mandatory_checked: 302`, `mandatory_missing: 0`.
   - Desktop CTest 8/8, Headless CTest 7/7.
2. `dotnet build dwg_core/AiDwgCore.csproj -c Release -f net48` + `--self-test`: 0 предупреждений, 0 ошибок, exit 0.
3. `verify_cad_next.py` через `probe.exe` (`AiCore.dll` + `AiDwgCore.exe` `net8.0`): подтверждены схемы Full/All/Compact, Auto-маршрутизация, блокировка `FileBoundaryGuard` и вывод `ok_allowed.pdf` через PyMuPDF.

## Запросы владельцам общих файлов (без прямой правки)

1. **Владельцу `src/core/AiFileBoundaryPolicy.cpp`:** добавить `"input_dir"` в `kTopReadKeys` (рядом с `"folder_path"`) и проверять элементы массива `"style_search_paths"` как read-пути на стороне C++ (на стороне `AiDwgEngine` + `AiDwgCore` границы уже принудительно проверяются через `forwardBoundaryArgsToDwgCore` и `FileBoundaryGuard`).
2. **Владельцу `src/core/AiAgentService.cpp`:** в строке ~2427 для группы `dwg_edit` добавить ключевые слова `"напечатай"`, `"печат"`, `"распечат"`, `"plot"`, `"publish"`, чтобы запрос без расширения файла и без слова `"альбом"` сразу открывал `publish_dwg_album` в режиме `Auto`.

## Внешняя проверка и остаточные ограничения

- `accoreconsole.exe` / `acad.exe` на хосте отсутствуют; обезличенная пара реального DWG и эталонного AutoCAD PDF владельцем не предоставлена — **полный паритет с AutoCAD по синтетике не заявляется**.
- `.stb` (`PlotStyleName`), `PlotType.View`/`LastScreenDisplay`, бинарные конфиги `PC3/PMP` и рендеринг `SHX` остаются неподдержанными (явная маркировка и блокировка в `strict: true`).
- Ветка `feat/w2-plot` ответвлена от `064d468` (`feat/w1-cad`) и готова к приёмке вместе с/после `feat/w1-cad`.
