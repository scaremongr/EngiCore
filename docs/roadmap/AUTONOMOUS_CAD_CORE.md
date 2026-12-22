# Автономное CAD-ядро AiDwgCore · План достижения полного покрытия (W1–W4)

> **Статус:** утверждён 22.12.2026; **Волны 1–3 (`W1-01..W3-03`), `W4-01` (и инфраструктура `W4-02`) и аудит/закалка на реальном внешнем корпусе реализованы и проверены (`142/142` self-tests + 19 реальных DXF/DWG + 5 реальных `.shx` шрифтов + проверка `AecObjects.dwg`)**.
>
> **Принцип:** максимальное покрытие реальных производственных чертежей DWG/DXF собственным открытым кодом `dwg_core` **без коммерческих CAD SDK**. Критерий готовности каждой карточки — не только синтетический тест, но и честная проверка визуального/текстового паритета с эталонным PDF из AutoCAD.

## 1. Честная матрица покрытия (baseline на 22.12.2026)

| Область | База до W1 | После W1 (цель) | После W2–W3 (цель) |
|---|---:|---:|---:|
| Инспекция чистых 2D DWG (блоки, слои, XRef, атрибуты, тексты) | ~80% | ~85% | ~95% |
| Автономная печать реальных DWG → PDF (шрифты, порядок, поля, вьюпорты) | ~50% | **~82%** | **~93%** |
| Сложные аннотации (`MText` rich runs, дроби `\S`, `.shx`, сложные `.lin`, `TableEntity`) | ~35% | **~80%** | **~92%** |
| Чтение и печать чертежей с прокси СПДС/Civil 3D (через `PROXYGRAPHICS`) | ~15% | ~20% | **~85%** |
| Права и режимы: PlanStaging (`run_autocad_script` как резерв) | Готово | Готово | Готово |

---

## 2. Волна 1 (W1) — Печать, текст, шрифты и визуальная точность

### Этап 1A (`ACORE-1A`) — Порядок отрисовки, прозрачность, штриховки, вьюпорты, `.stb`
- [x] **W1-01 · `DRAWORDER` (`SortEntitiesTable` / `ACAD_SORTENTS`)**: сортировка сущностей при рендере `ModelSpace`, `PaperSpace` и блоков по `SortEntitiesTable` — `Wipeout`, штриховки и заливки соблюдают Z-порядок AutoCAD.
- [x] **W1-02 · Прозрачность (`Transparency`)**: чтение `Entity.Transparency` (ByLayer / ByBlock / Alpha 0–90%) и проброс в `ICanvas2D`, `PdfVectorCanvas` (`/ExtGState` с `/ca`/`/CA`), `SkiaCanvas` (alpha-канал) и `SvgVectorCanvas` (`opacity`).
- [x] **W1-03 · Штриховки (`Hatch`)**: выборка границ `BoundaryPath.Ellipse` и `BoundaryPath.Spline` в `ExtractHatchPathPoints` и `GeometryMath2D.ComputeEntityBounds`, базовая поддержка `GradientColor` / градиентной заливки.
- [x] **W1-04 · Непрямоугольные видовые экраны (`Viewport.Boundary`)**: обрезка полигоном (`PushClipPolygon`) для `LwPolyline`, `Polyline2D`, `Circle`, `Ellipse`, `Spline` + фильтрация XRef-слоёв в `vp.FrozenLayers`.
- [x] **W1-05 · Именованные стили печати `.stb`**: сопоставление сущностей и слоёв по `PlotStyleName` (в т.ч. `ByLayer` / `Normal`) в `DwgPlotStyleTable` и `DwgRenderer`.

### Этап 1B (`ACORE-1B`) — Многосегментный `MText` (Rich Text)
- [x] **W1-06 · Рекурсивный парсер `MTextRichParser`**: стек групп `{...}`, по-фрагментные (per-run) шрифт (`\f`/`\F`), высота (`\H` абсолютная и `x`), цвет (`\C` ACI и `\c` RGB), ширина (`\W`), межбуквенный интервал (`\T`), наклон (`\Q`), подчёркивание (`\L`/`\l`), надчёркивание (`\O`/`\o`), зачёркивание (`\K`/`\k`), табуляции (`^I`/`\t`), выравнивание абзацев (`\p`), колонки.
- [x] **W1-07 · Дроби и допуски `\S...;`**: рендер горизонтальных (`/`), вертикальных/стековых (`^` — допуски ГОСТ `+0.02^-0.01`) и косых (`#`) дробей с авто-масштабированием числителя/знаменателя и выравниванием по базовой линии.
- [x] **W1-08 · Единый рендер Rich `MText` в PDF / SVG / PNG**: корректные переносы по `RectangleWidth` с учётом метрик шрифта каждого фрагмента, цветная заливка и отступ рамки background mask.

### Этап 1C (`ACORE-1C`) — Нативный парсер и векторный рендер `.shx`-шрифтов
- [x] **W1-09 · Бинарный парсер `ShxFontReader`**: форматы `AutoCAD-86 shapes 1.0/1.1`, `AutoCAD-86 unifont 1.0`, `AutoCAD-86 bigfont 1.0`; полный интерпретатор опкодов (`1..15`: pen down/up, scale div/mul, stack push/pop, subshapes, XY-смещения, поли-XY, octant/fractional/bulge дуги, 16-направленные векторы).
- [x] **W1-10 · Поиск и кэширование `.shx`**: каталог чертежа, `Fonts/`/`fonts/`/`Шрифты/`, каталоги AutoCAD, переменная окружения `AICORE_SHX_DIRS`; бесшовный fallback на multi-font TrueType при отсутствии файла `.shx` на диске.
- [x] **W1-11 · Векторный вывод и метрики SHX**: точное измерение ширин глифов (`TextMetrics` / `Fit` / переносы) и рендер векторными кривыми во все 3 бэкенда (`PdfVectorCanvas`, `SkiaCanvas`, `SvgVectorCanvas`).

---

## 3. Волна 2 (W2) — Сложные типы линий, пропущенные 2D-объекты, таблицы
- [x] **W2-01 · Сложные `.lin` с текстом и SHX-формами**: рендер `----Г----`, `----В1----`, `----К1----`, `--×--` вдоль линий, полилиний и дуг с ориентацией по касательной (`ComplexLinetypeRenderer.cs` + `NormalizeSegmentText` для UTF-16LE кириллицы в ACadSharp DWG).
- [x] **W2-02 · Пропущенные 2D-примитивы**: `MLine`, `PdfUnderlay`, `Point` (`PDMODE`/`PDSIZE`), `Tolerance` (рамки допусков формы), `Shape`, `Ray`/`XLine` (с обрезкой по границам листа), 2D-проекция `Face3D`/`PolyfaceMesh`/`PolygonMesh`/`Mesh`.
- [x] **W2-03 · Полноценный рендер `TableEntity` без кэшированного блока**: объединённые ячейки (`MergedCellRanges`), стили границ, заливка, индивидуальные шрифты, 9 выравниваний, `FlowDirection` и rich `MText`.

---

## 4. Волна 3 (W3) — Прокси-графика, аннотативность, поля
- [x] **W3-01 · Декодер бинарного потока `PROXYGRAPHICS` (`AcDbZombieEntity`)**: автономная отрисовка и расчёт границ резервной геометрии СПДС GraphiCS / nanoCAD СПДС / Civil 3D через `ProxyGraphicsRenderer.cs` (полилинии, полигоны, окружности/дуги, shell с отверстиями, mesh, лучи/прямые, тексты, стек трансформаций, clip и подсущностные стили). Внешний `AecObjects.dwg` проверен без сбоев, однако его `AEC_WALL` в `ACadSharp 3.8.67` читается как ранняя заглушка без `ProxyGeometries` и с нулевыми координатами (`RawData`).
- [x] **W3-02 · Аннотативность (`CANNOSCALE` / `ACDB_ANNOTATIONSCALES`)**: фильтрация видимости и масштабирование аннотативных объектов под масштаб каждого `Viewport` с учётом `ANNOALLVISIBLE` (`AnnotativeScaleContext.cs`); неаннотативные примитивы не затрагиваются.
- [x] **W3-03 · Вычисление динамических полей (`FIELD`)**: пересчёт системных, объектных и вложенных арифметических полей (`ACAD_FIELD`, `%<\AcVar ...>%`, `%<\AcObjProp ...>%`, `%<\AcExpr ...>%`, `%ct8[...]`, `%pr<N>`, `%ps[...]`, `%ds`, даты) через `DwgFieldEvaluator.cs` при отсутствии или устаревании кэша.

---

## 5. Волна 4 (W4) — Визуальный регресс-стенд (Golden Corpus)
- [x] **W4-01 · CLI-режим `--compare-pdf`**: оконный SSIM `8×8`, `ink_ssim`, `ink_iou`/`ink_iou_tol2px`, diff-карта PNG, сравнение текстовых слоёв (`recall`/`precision`/`F1`) и `bbox_drift_mm` (`PdfVisualComparer.cs`, гибридный растеризатор `pdftoppm`/`mutool`/`gs` + автономный fallback `PdfPig`+`SkiaSharp`, JSON-операция `compare_pdf`).
- [ ] **W4-02 · Приватный корпус 20–30 реальных DWG** (вне Git, по NDA): инфраструктура `--verify-corpus` (`GoldenCorpusRunner.cs`), обёртка `tools/verify_golden_corpus.ps1` и регламент `docs/GOLDEN_CORPUS.md` готовы и проверены; ожидает наполнения реальными NDA-файлами заказчика (АР, КЖ, ОВ, ВК, ЭОМ, генплан, СПДС, машиностроение).

---

## 6. Закалка по результатам аудита на реальных DXF/DWG и `.shx` (`hardening_01..05`)
- [x] **Текстовые коды и реальные `.shx`**: декодирование `\U+XXXX`, `%%nnn` (`127/128/129`, `176/177/216`), `^J`/`^M`/`^I`; обход `mt.PlainText` ACadSharp (который срезал `\` и оставлял `94U+00B0` в `sample_AC1032.dwg` -> теперь `94°`); исправлен баг `CleanMText` с `\p...;`; загрузка `.shx` без расширения (`azomix`, `azomix_i`, `iso3098`, `kst32b`, `test_shape`); кросс-фолбэк `Ø`↔`∅`; защита CP1251 от ложного `'?'`; точный `endOffset` для fractional arc.
- [x] **Штриховки `Hatch`**: комплементарные углы `2π - a` и защита непрерывности цепочки рёбер для CW-дуг (`clockwise_arcs_hatch.dxf`); дерево вложенности контуров для произвольного порядка и многоуровневых островов (`Normal`/`Outer`/`Ignore`); устранены двойной поворот и двойное масштабирование реальных `Pattern.Lines` (`hatch_issues.dxf`).
- [x] **`XCLIP` (`SPATIAL_FILTER`)**: восстановление матриц `group 40` (с учётом column-major `CSMath.Matrix4`) и флага отключения `group 71=0` при загрузке ASCII DXF (`PatchDxfSpatialFilters`), точная композиция `FromInsert * InverseInsertTransform * Inverse(InsertTransform)` (`xclip.dxf`: все 9 фильтров восстановлены, отключённый не режет).
- [x] **Реальные `PdfUnderlay` и `Ole2Frame`**: `PdfUnderlayRenderer.cs` рендерит настоящие векторы, растры и текст подложенного PDF с `CropBox`, `/Rotate`, `ClipBoundaryVertices`, `Monochrome`, `Fade` (рамка-заглушка оставлена только для отсутствующего файла); `Ole2Frame` учитывается в bounds, извлекает встроенные PNG/JPEG/BMP-превью либо рисует подписанную рамку.
- [x] **`MultiLeader`, поля `Viewport` и формулы `TableEntity`**: `DrawMultiLeaderEntity` поддерживает rich `MText`, `TextFrame`, `BlockContent` + `BlockAttributes`, `Spline`-выноски и цвет линий; `DwgFieldEvaluator` расширен `DWGNAME`/`DWGPREFIX`/`CLAYER`/`CANNOSCALEVALUE`/`LOGIN`, `Viewport.CustomScale`/`StandardScale`, атрибутами `Insert`, площадью/длиной `Polyline2D`/`3D`/`Spline`/`Hatch` и формулами таблиц (`=SUM`, `=AVERAGE`, `=COUNT`, `=MIN`, `=MAX`, арифметика по ячейкам).

---

## 7. Честные границы автономного ядра без коммерческих SDK
- Параметрическое **редактирование** проприетарных прокси-объектов (перестройка трасс Civil 3D / стен СПДС) и чтение проприетарных объектов без `PROXYGRAPHICS` (как `AEC_WALL` в `AecObjects.dwg`) без их плагинов невозможно — для чтения и печати служит `PROXYGRAPHICS` (W3-01), для редактирования сохраняется страховочный контур `run_autocad_script`.
- Булевы 3D-операции и рендер проприетарного формата ACIS/SAT (`3DSOLID`, `BODY`, `REGION`, `SURFACE`) внутри DWG не входят в область `dwg_core` (для 3D-моделирования используется `build_cad_3d`).
- Интерактивное редактирование параметров/видимости динамических блоков и пересохранение сложных DWG без потерь неподдерживаемых словарей ограничены возможностями `ACadSharp 3.8.67`.
- Сборка C++/Qt 6, `.NET Framework 4.8` и прогон на 20–30 приватных производственных DWG с эталонными PDF из AutoCAD (`DWG To PDF.pc3`) выполняются на Windows вне Linux VM.
