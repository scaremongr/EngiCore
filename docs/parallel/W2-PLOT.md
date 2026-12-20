# W2-PLOT · Печать настроенных DWG в PDF (`USER-001`, `USER-002`)

## База, зависимость и границы

- Ветка: `feat/w2-plot`
- Рабочее дерево: `C:\2_WORK\AiCore-W2-PLOT`
- Базовый коммит: `064d468540cd159ac5e3d0f69730df40cd0d2d6b` (`064d468`, **зависимость от принятой ветки `feat/w1-cad`**, так как `main` ещё на `9d8553d`).
- Принятая ветка `feat/w1-cad` (`C:\2_WORK\AiCore-W1-CAD`), `main`, `AiCore-CAD` и `VProject` не изменялись.
- Статус: **готово к независимой приёмке**.

## Коммиты реализации

- `d2bd419` — `W2-PLOT-01: honor PlotSettings scale/origin/rotation/margins/CTB and atomic PDF save`
- `109bbdc` — `W2-PLOT-02: add per-sheet plot protocol, strict mode, input_dir publish, and W2 tests`

## Изменённые файлы

- `dwg_core/DwgRenderer.cs` — добавлен `SheetPlotPlan`, `ResolvePlotPlan`, `ResolveSheetPlotStyle`, изолированная перегрузка `PlotStyleScope(bool, PlotStyleFile, bool)`, поддержка `plotClipBox` в `RenderLayoutToCanvas`, расширенный `DescribeLayoutPlotSettings` (`is_fit`, `centered`, `plot_origin_mm`, `margins_mm`), передача `contentRotationDeg`, `strict`, `style_search_paths`, `rotation_deg`, `plot_protocol[]` в `ExportVector`.
- `dwg_core/Rendering/PdfVectorCanvas.cs` — атомарная запись PDF через временный файл + `File.Replace`, параметр `contentRotationDeg` (`0/90/180/270°` CCW через матрицу `cm` с закрывающим `Q`).
- `dwg_core/Rendering/AlbumPublisher.cs` — пакетная публикация папки `input_dir`/`folder_path` (с `recursive`), сортировка по `TabOrder`, изолированный `PlotStyleScope` на каждый лист, проактивная проверка XRef, `strict: true`, частичные переопределения (`paper_format`/`scale`/`rotation_deg`/`plot_style`/`plot_style_path`), `plot_protocol[]` и дополнительные поля в `sheets[]` / `page_pdfs[]`.
- `src/core/AiDwgEngine.cpp` — поддержка `input_dir`/`folder_path` в `AiDwgEngine::publishDwgAlbum` (остальные параметры уже пробрасываются).
- `dwg_core/Tests/W2PlotTests.cs` и регистрация в `dwg_core/Tests/DwgCoreSelfTests.cs` — группа `w2_plot01_settings_scale_rot_ctb_strict_folder`.

## Результаты до → после (независимое измерение через PyMuPDF 2.2)

Допуски: размер страницы `±0.5 мм` (округление PDF pt → mm), длина контрольных отрезков и смещение `±0.5 мм`, толщина линии `±0.01 мм`, RGB `±0.02`.

| Сценарий | Ожидание | До (`064d468`) | После (`109bbdc`) |
| --- | --- | --- | --- |
| `Win_Scale_1_2` (`Window 400×300`, `1:2`, A3 `420×297`) | `50.0 мм`, слой `NOPLOT_TEST` скрыт | **`99.0 мм`** (принудительный fit) | **`50.0 мм`** `(120.0, 83.5)`, `NOPLOT_TEST` скрыт |
| `Win_Fit` (`Window 400×300`, `ScaledToFit`, A3) | `99.0 мм` | `99.0 мм` | `99.0 мм` (`is_fit: true`) |
| `Rot_0` / `Rot_90` (`PaperRotation`) | `210×297` / `297×210`, L-метка `(10,10)` | `210×297` / `297×210`, `(10,10)` | `210×297` / `297×210`, `(10,10)` |
| `Rot_180` (`PaperRotation.Degrees180`) | `210×297`, L-метка **`(200,287)`** `(-20,-40)` | **`(10,10)`** (без поворота) | **`(200.0, 287.0)`** `(-20, -40)` |
| `Rot_270` (`PaperRotation.Degrees270`) | `297×210`, L-метка **`(287,200)`** `(-20,-40)` | **`(10,10)`** (без поворота) | **`(287.0, 200.0)`** `(-20, -40)` |
| Явный `rotation_deg` `0/90/180/270` на A4 | поворот содержимого с обменом сторон для `90/270` | не поддерживалось | `0°:(10,10)`, `90°:(287,10)`, `180°:(200,287)`, `270°:(10,200)` |
| `Shift_25_15` (`PlotOriginX=25, PlotOriginY=15`) | отрезок `(20,20)` → **`(45.0, 35.0)`** | **`(20.0, 20.0)`** (игнорировался) | **`(45.0, 35.0)`** |
| `CTB_RedThick` (`red_thick.ctb`, ACI 1 → RGB `255,0,0`, `0.70 мм`) | `(1.0, 0.0, 0.0)`, **`0.70 мм`** | `(0.76, 0.11, 0.11)`, `0.50 мм` | **`(1.0, 0.0, 0.0)`, `0.70 мм`** (`ctb_file`) |
| `CTB_BlueThin` (`blue_thin.ctb`, ACI 1 → RGB `0,0,255`, `0.13 мм`) | `(0.0, 0.0, 1.0)`, **`0.13 мм`** | `(0.76, 0.11, 0.11)`, `0.50 мм` | **`(0.0, 0.0, 1.0)`, `0.13 мм`** (`ctb_file`, без утечки CTB с пред. листа) |
| `Custom_420x1200` | `420.0×1200.0 мм` | `420.0×1200.0 мм` | `420.0×1200.0 мм` |
| `Sheet_A1` / `Inch_Win` (`11×8.5"`, `1"=2 u`) | `841×594 мм` / `279.4×215.9 мм`, `upm=2/25.4` | не учитывался `unitFactor` в масштабе | проверено в `W2PlotTests` |
| Частичное переопределение `scale: "1:5"` на `Win_Scale_1_2` | сохраняет `Window` и A3, длина **`20.0 мм`** | сбрасывало `Window` | **`20.0 мм`**, `plot_settings_window`, `overrides_applied: ["scale"]` |
| `ModelSpace` с `PlotType.Window` | уважает настроенное окно и масштаб | игнорировалось | `plot_settings_window`, `upm=2.0` |
| `PlotType.LayoutInformation` + `scale:"1:100"` от `DwgBuilder` | не смешивает масштаб модели с листом `1:1` | (риск регрессии `M6 PDF->DWG`) | сохраняет `1:1`, пишет предупреждение |
| Отсутствующий `.ctb`, `.stb`, `PlotType.View` | `strict=true` блокирует; `strict=false` честно помечает | тихий fallback без статуса | `strict=true` блокирует без PDF; `strict=false` маркирует `missing_file_fallback_color` / `stb_unsupported` / `unsupported_plot_type` |
| Папка `input_dir`, `merged`/`per_layout`/`both`, битый DWG | пакетная публикация, отказ на битом файле | не было `input_dir` | проверено в `W2PlotTests` и через `AiCore.dll` |

## Ключевые исправления семантики AutoCAD

1. **`PlotFlags.UseStandardScale` vs `ScaledFit`:** в ACadSharp `ScaledFit` по умолчанию `0` (`ScaledToFit`). Фиксированный пользовательский масштаб определяется по `UseStandardScale == false` + `NumeratorScale > 0 && DenominatorScale > 0`.
2. **`PlotType.LayoutInformation`:** в AutoCAD опция «Fit to paper» для `Layout` отключена, поэтому лист всегда печатается в собственном масштабе бумаги (`1:1` мм при `1:1`), и переданный извне масштаб модели (как в `DwgBuilder.cs:777`) не подменяет масштаб `PaperSpace Layout`.
3. **Независимость таблиц стилей листов:** `PlotStyleScope(bool, PlotStyleFile, bool)` явно заменяет (или сбрасывает в `null`) `_activePlotStyle`, исключая утечку `.ctb` между страницами альбома.

## Проверки и команды

1. Полный прогон `verify.ps1 -Mode All` на `109bbdc` (после последовательной предсборки `--parallel 1` / `_CL_=/MP1` / `MSBUILDDISABLENODEREUSE=1`, т.к. первая параллельная сборка MSBuild упала с инфраструктурным `MSB4166` — уже отмеченным в `REPORT.md`):
   - `ok: true`, логи: `artifacts/verify/`, сводка: `artifacts/verify/summary.json`.
   - `cad_groups_passed: 124` (добавлена `w2_plot01_settings_scale_rot_ctb_strict_folder`).
   - `qtest_passed: 368`, `qtest_failed: 0`, `qtest_skipped: 0`, `qtest_blacklisted: 0`.
   - `mandatory_checked: 302`, `mandatory_missing: 0`.
   - `desktop_ctest`: 8/8, `headless_ctest`: 7/7.
2. Проверка `.NET Framework 4.8`:
   - `dotnet build dwg_core/AiDwgCore.csproj -c Release -f net48 --source "$env:USERPROFILE\.nuget\packages"` — 0 предупреждений, 0 ошибок.
   - `dwg_core\bin\Release\net48\AiDwgCore.exe --self-test` — exit 0.
3. Публичный маршрут `publish_dwg_album` и `inspect_dwg` через `probe.exe` (линкованный к `C:\2_WORK\AiCore-W2-PLOT\build_cmake\bin\Release\AiCore.dll` и `dwg_core\bin\Release\net8.0\AiDwgCore.exe`):
   - `JOB 1` (`output_mode: "both"`): `ok=True, total_pages=10, page_pdfs=10`.
   - `JOB 2` (`input_dir`): `ok=True, total_pages=10`.
   - `JOB 3` (`scale: "1:5"` на `Win_Scale_1_2`): `ok=True`, отрезок `20.0 мм`.
   - `JOB 4` (`strict: true` с реальным `red_thick.ctb`): `ok=True`.
   - `JOB 5` (`inspect_dwg`): `is_fit: false, centered: true, scale_numerator: 1, scale_denominator: 2, window_bounds: [0,0,400,300]`.
   - Независимая сверка PyMuPDF: `50.0 мм`, `(45.0, 35.0)`, `(1.0,0.0,0.0) 0.70 мм`, `(0.0,0.0,1.0) 0.13 мм`, `420.0×1200.0 мм`, `src_unchanged: True`.

## Проверка внешней среды (AutoCAD / Core Console)

- В `C:\Program Files\Autodesk` не найдены `accoreconsole.exe` и `acad.exe`.
- Обезличенные пользовательские DWG с эталонными PDF от AutoCAD на машине отсутствуют — внешнее сравнение с реальным выводом AutoCAD остаётся отдельной незакрытой задачей (все проверки выполнены аналитически на синтетических DWG + PyMuPDF + PdfPig).

## Остаточные ограничения и запросы интегратору

- **`.stb` (именованные стили печати):** файл разбирается, но сопоставление `PlotStyleName` объектов не реализовано (`stb_unsupported`, блокируется в `strict: true`).
- **`PlotType.View` / `LastScreenDisplay`:** не поддерживаются автономно (`unsupported_plot_type: true`, блокируется в `strict: true`).
- **PC3/PMP/SHX:** кастомные драйверы плоттера PC3/PMP не читаются; SHX-шрифты подменяются системным TrueType (`ISOCPEUR`/`Arial`).
- **`DwgBuilder.cs:777`:** продолжает передавать `scale: modelScale` в `ExportVector` (сейчас безопасно гасится в `ResolvePlotPlan` для `PaperSpace LayoutInformation`).
- **Запрос интегратору (схема `src/core/AiAgentToolSchemas.cpp`, `publish_dwg_album`):** при интеграции добавить описание необязательных обратно совместимых полей: `input_dir` / `folder_path`, `recursive`, `strict`, `style_search_paths`, `rotation_deg` (`0|90|180|270`).
- **Зависимость при слиянии:** ветка `feat/w2-plot` ответвлена от `064d468` (`feat/w1-cad`); интегрировать после или вместе с `feat/w1-cad`.
- **Следующие задачи:**
  1. Проверка на обезличенных реальных DWG с эталонными PDF из AutoCAD (сравнение толщин, шрифтов, XRef, полей плоттера).
  2. При появлении лицензии/хоста с AutoCAD Core Console — отдельный изолированный адаптер публикации через `accoreconsole.exe` с сохранением текущего автономного пути как fallback.
  3. Поддержка сопоставления `PlotStyleName` для таблиц `.stb`.
