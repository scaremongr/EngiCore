# Goal Wave 4 · Stream 3: Industrial 2D/3D CAD (`S3-01 .. S3-06`)

Ветка: `goal/w4-cad-3d-industrial` (создана от `origin/main` `5191d88`).

## Границы файлов потока (Iron Boundary)

Разрешено редактировать/создавать ТОЛЬКО:
- `dwg_core/**` (включая `dwg_core/AiDwgCore.csproj`)
- `src/core/AiDwgEngine.{h,cpp}`
- `src/core/AiReconciliationEngine.{h,cpp}`
- `src/core/engineering/AiParametric3dEngine.{h,cpp}`
- `src/core/engineering/AiIfc2dSlicer.{h,cpp}`
- `src/core/engineering/AiMaterialCatalog.{h,cpp}` (новый)
- `src/core/engineering/AiStepExchange.{h,cpp}` (новый)
- `src/core/AiCadOfficeEngine.cpp` (СТРОГО функции `build_cad_3d` и `inspect_step_iges` в хвосте после строки 9700)
- `tests/tst_AiEng.cpp`
- `CMakeLists.txt` и `src/core/AiCore.pri` (регистрация `AiMaterialCatalog` и `AiStepExchange`)
- `docs/GOAL_W4_S3_CAD_3D.md`

## Очередь карточек (`GOAL_QUEUE`)

| Порядок | ID | Статус | Коммит | Зависимости | Задача и критерий приёмки (DoD) |
|---:|---|---|---|---|---|
| 1 | `S3-01` | `[x]` | `d828e72` | — | Визуальная «Авто-лупа» проблемных зон чертежа (`auto_zoom_issues` с `#HANDLE` и сеткой): точные `bbox`, `layout`/`space`, `handles` в `DrawingQualityScorer.cs`; до 2 авто-кроп-тайлов `1000–1200 px` с `show_grid=true` и `show_handles=true` в `_vision_images` в `AiDwgEngine.cpp` (`buildDwgDrawing`, `modifyDwgGeometry`, `auditDwg(deep=true)`). DoD: C# + C++ тесты строят лист А1 с намеренным наездом текста и проверяют обзорный PNG + кроп зоны коллизии с `#HANDLE`. |
| 2 | `S3-02` | `[x]` | `4ba5097` | `S3-01` | Выживание на реальных «грязных» DWG ч.1: `ResolveEffectiveBlockName(Insert)` для динамических блоков `*U...` в `DwgHelpers.cs`, `DwgInspector.cs`, `BoqTakeoffEngine.cs`, `DwgDataExtractor.cs`, `AiReconciliationEngine.cpp`; `double` camera origin shift в `DwgRenderer.cs`, `SkiaCanvas.cs`, `PdfVectorCanvas.cs`, `SvgVectorCanvas.cs` для геодезических координат `>10^9`. DoD: self-tests на `*U...` и круг/текст/полилинию R=300 мм в `(2.5e9, 5.4e9)`. |
| 3 | `S3-03` | `[x]` | `7ad5104` | `S3-02` | Выживание на реальных «грязных» DWG ч.2: авто-согласование `INSUNITS` (`GetInsUnitsConversionFactor`) в `XrefResolver.cs` и `ProjectCoordinator.cs` (`auto_unit_scale=true`, `applied_unit_scale`); диагностика прокси-объектов (`proxy_classes[]`, доля `PROXYGRAPHICS` vs пустых прокси) в `inspect_dwg`/`audit_dwg`. DoD: self-test здания в `Millimeters` (`10200×9000`) на генплане в `Meters` (`10.2×9.0`) + **ВОРОТА CI #1 (полный зелёный Windows CI с `net48` — run 51805891551 GREEN!)**. |
| 4 | `S3-04` | `[x]` | `63280e6` | — | Каталог физических материалов (`AiMaterialCatalog`) + точный расчёт объёма $V$, массы $m$, центра масс и моментов инерции в `AiParametric3dEngine` (`mass_properties` в `build_cad_3d`) с подстановкой массы (ГОСТ 2.109 / ISO) в штамп 2D DWG. DoD: тест в `AiCoreEngTests` (полый стальной цилиндр с фланцем и отверстиями, `Сталь 45`, погрешность `< 0.5%`, масса в штампе DWG). |
| 5 | `S3-05` | `[x]` | `2a47b51` | `S3-04` | Нативный C++20 экспорт/импорт `STEP AP214` (`AiStepExchange`) и декларативные 3D-сопряжения сборок `mates[]` (`coaxial`, `coincident_plane`, `distance`, `align_axes`, детекция противоречий) в `AiParametric3dEngine` + подключение в `build_cad_3d` и `inspect_step_iges` без FreeCAD. DoD: сборка 3 деталей по `mates[]` -> `.step` -> нативное чтение в `inspect_step_iges`. |
| 6 | `S3-06` | `[x]` | pending | `S3-05` | Машиностроительное и строительное оформление 3D→2D по ЕСКД/ISO/ASME: замкнутые полигоны сечения с вычитанием отверстий и `Hatch` (`ANSI31`, чередование 45°/135° для смежных деталей) в `AiIfc2dSlicer`, штрихпунктирные осевые линии и центровые маркеры (+2.5 мм), бесколлизионная компоновка видов (`paper_space_collisions == 0`, `score >= 88`). DoD: сквозной тест сборки с отверстиями -> `.step` + `.ifc` + многовидовой DWG + **ФИНАЛЬНЫЕ ВОРОТА CI (зелёный Windows CI)**. |

## Журнал прогресса

- Инициализирована ветка `goal/w4-cad-3d-industrial` от `origin/main` (`5191d88`).
- `S3-01` (`d828e72`): точные `bbox`/`layout`/`space`/`handles` в `DrawingQualityScorer.cs` + авто-лупа `AiDwgEngine::appendAutoZoomIssueCrops` (до 2 кропов `1000–1200 px` с сеткой и `#HANDLE`).
- `S3-02` (`4ba5097`): `DwgHelpers.ResolveEffectiveBlockName` для динамических блоков `*U...` в `DwgInspector`, `BoqTakeoffEngine`, `DwgDataExtractor`, `AiReconciliationEngine` + `double` camera origin shift в `SkiaCanvas`, `PdfVectorCanvas`, `SvgVectorCanvas` для координат `> 10^9`.
- `S3-03` (`7ad5104`): `XrefContext.GetInsUnitsConversionFactor` + `auto_unit_scale=true` + `applied_unit_scale` во всех XRef-потребителях (`DwgRenderer`, `GeometryMath2D`, `SpatialIndexer`, `InteractiveSceneExporter`, `DwgInspector`) и `ProjectCoordinator` + диагностика `PROXYGRAPHICS` vs пустых прокси. **ВОРОТА CI #1 GREEN** (run `51805891551`, все 4 job включая Windows `net48` + Qt 6.10).
- `S3-04` (`63280e6`): `AiMaterialCatalog` (стали, нержавейка, алюминий, медь/латунь, титан, чугун, бетоны B15–B40, стройматериалы, полимеры + custom overrides) + точные тетраэдральные объём/масса/ЦМ/тензор инерции/главные моменты в `AiParametric3dEngine` + штамп ГОСТ 2.104 Форма 1 / ISO 7200 с автоматической подстановкой массы (ГОСТ 2.109).
- `S3-05` (`2a47b51`): нативный C++20 `AiStepExchange` (`STEP AP214` экспорт/импорт/инспекция/конвертация без FreeCAD) + декларативные сопряжения сборок `mates[]` (`coaxial`, `coincident_plane`, `distance`, `align_axes` + детекция противоречий).
- `S3-06`: замкнутые полигоны сечения с вычитанием островов-отверстий и `ANSI31` штриховкой (`45°`/`135°`), автоматические осевые линии и перекрестия центров (`IR_Осевые`, `CENTER`, `+2.5 мм` в масштабе листа), бесколлизионная многовидовая компоновка (`paper_space_collisions == 0`, `score >= 88`).
