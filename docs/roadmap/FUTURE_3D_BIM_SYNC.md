# AiCore · Стратегический план развития: 3D, OpenBIM и синхронизация комплекта (`P6–P9`)

Редакция от 17.12.2026. Продолжение текущего этапа [NEXT_GENERATION.md (`P1–P5`)](NEXT_GENERATION.md). Документ фиксирует архитектурные шаги, необходимые для перехода от генерации разрозненных 2D-чертежей в отдельных чатах к **полноценному сквозному проектированию объектов** (уровня двухэтажного дома и выше) с единой моделью данных, синхронизацией изменений и генерацией 3D BIM.

Навигация: [PLAN.md](../PLAN.md) · [roadmap/README.md](README.md) · [NEXT_GENERATION.md (`P1–P5`)](NEXT_GENERATION.md) · [Спецификация `Building IR v1`](../specs/BUILDING_IR_V1.md) · [Пилотный пример дома](../../examples/house_2f_pilot/README.md)

---

## Обзор направлений (`P6–P9`)

| Поток | Цель | Ключевой эффект | Карточки | Рекомендуемый порядок |
|---|---|---|---:|---:|
| **P6 · Project Twin & Sync** | Единая 2-слойная модель проекта (`project_twin.json`), универсальный движок 2D-компоновки и синхронизация комплекта | Двухслойное ядро + генерация DWG из Twin (`aec_building_v1` и `mech_assembly_v1`), каскадные правки, `extract_twin_from_dwg` | `SYNC01–SYNC06` | **Выполнено** |
| **P7 · Next-Gen 2D Arch CAD** | Умные 2D-инварианты, авто-проекции фасадов/разрезов, каталог блоков ГОСТ/ISO/ASME и редактор в GUI | Универсальные 2D-инварианты в `DrawingQualityScorer`, 2D-проектор разрезов/фасадов и полировка редактора | `CADX01–CADX04` | **Выполнено** |
| **P8 · 3D & OpenBIM Authoring** | Нативный генератор 3D IFC4 (`IfcBuilder`), 2D-нарезка планов/разрезов из 3D, встроенный 3D-вьюер и опциональный STEP-мост | Нативный C++20 `IfcBuilder`, слайсер, Vision-рендер, `AiIfc3dViewerWidget` и STEP/IGES CLI-адаптер готовы | `BIM3D01–BIM3D04` | **Выполнено** |
| **P9 · Calculations & Multi-Agent** | Инженерные калькуляторы, оркестрация «команды дисциплин» и сквозной бенчмарк дома | Калькуляторы, режим «Проектная команда» и эталонный бенчмарк `BENCH_HOUSE` влиты в `main` | `ORCH01–ORCH03` | **Выполнено** |

---

## Почему порядок `P6 → P7 → P8 → P9` критичен

1. **Без `P6` (`project_twin.json`)** даже идеальный 3D-генератор не сможет каскадно обновлять Excel ВОР, Word ПЗ и PDF-альбомы при правках и не передаст стабильный контекст между короткими чатами.
2. Схема **`project_twin.json`** сразу даёт **мгновенную отдачу для текущего 2D-стека (`dwg_core`)**, а на этапе **`P8`** становится входной параметрической моделью для генерации 3D OpenBIM (`IFC4`) без переписывания агентного ядра.
3. Интерактивный 2D-перехватчик/редактор (`P7`) и лёгкий 3D-просмотрщик (`P8`) опираются на уже существующие модули `AiDwgCore`, `AiIfcGeometryProvider` и `AiDraftTransaction`.

---

## Направление P6 · Единая модель проекта, автосинхронизация и 2D-проекция (`SYNC01–SYNC06`)

| ID | Карточка | Зависимости | Статус | Затрагиваемые модули |
|---|---|---|---|---|
| `SYNC01` | Формат `project_twin.json` (2-слойное ядро + `IAiTwinDomainPack`, `aec_building_v1`, `door_swing_conflict`) | — | **Готово (`main`, `c99cade`)** | `src/core/twin/AiBuildingIr.*`, `AiTwinDomainPack.*`, `AiAgentToolSchemas.cpp`, `AiToolAccessPolicy.cpp`, `AiAgentService.cpp`, `tests/tst_AiTwin.cpp` |
| `SYNC02` | Граф зависимостей артефактов, семантический diff (включая `parameters`/`nodes`/`constraints`) и контроль устаревания (SHA-256) | `SYNC01` | **Готово (`main`, `c99cade`)** | `src/core/twin/AiProjectTwinSync.*`, `AiTwinDomainPack.*`, `AiAgentToolSchemas.cpp`, `AiAgentService.cpp`, `tests/tst_AiTwin.cpp` |
| `SYNC03` | Каскадное распространение правок через `AiDraftTransaction` / Plan Review (`propagate_project_changes`) | `SYNC02`, `F04` | **Готово (`main`, `d61bd6f`)** | `src/core/twin/AiProjectTwinSync.*`, `src/core/AiAgentService.cpp`, `src/ui/AiChatSessionPane.cpp` |
| `SYNC04` | Авто-инжект компактного дайджеста проекта в новые чаты прикреплённой папки | `SYNC01` | **Готово (`main`, `f2b3b6a`)** | `src/core/twin/AiProjectTwinSync.*`, `src/ui/AiChatSessionPane.cpp`, `tests/tst_AiDrawingUi.cpp` |
| `SYNC05` | Универсальный движок 2D-компоновки + доменные проекторы (`Layer 1`, `aec_building_v1` и `mech_assembly_v1`) | `SYNC01–SYNC02` | **Готово (`main`, `4e1d7c5`)** | `src/core/twin/AiLayout2dEngine.*`, `AiTwinDwgProjector.*`, `dwg_core/Builder/UniversalLayout2dRenderer.cs` |
| `SYNC06` | Обратный мост `extract_twin_from_dwg` для существующих DWG | `SYNC02` | **Готово (`main`, `35b10ec`)** | `dwg_core/Spatial/TwinDwgExtractor.cs`, `src/core/twin/AiTwinDwgExtractor.*`, `tests/tst_AiTwin.cpp` |

### Детализация `P6`
*(Двухслойный технический контракт — универсальное ядро `AiProjectTwin` + подключаемые доменные пакеты `IAiTwinDomainPack`, первым из которых идёт `aec_building_v1` с заделом под `mech_assembly_v1`/`aero_v1` — зафиксирован в [BUILDING_IR_V1.md](../specs/BUILDING_IR_V1.md) и примере [`project_twin.example.json`](../../examples/house_2f_pilot/00_Brief/project_twin.example.json).)*
- **`SYNC01` (`project_twin.json` + двухслойная модель):** версионируемый JSON-двойник рядом с проектом (`00_Brief/project_twin.json`), разделённый на отраслево-нейтральное ядро (`parameters`, `datums.x/y/z`, `nodes`, `constraints`, `artifacts`) и подключаемые пакеты (`domain_data` для `aec_building_v1` и будущих доменов), плюс семантический контроль конфликтов открывания дверей (`door_swing_conflict`). Новые инструменты `inspect_project_twin` / `validate_project_twin`.
- **`SYNC02` (Граф зависимостей):** фиксация связей `project_twin.json → AR_01_Plan_1F.dwg → EOM_01.dwg (XRef) → BOQ.xlsx → PZ.docx → Album.pdf`. При изменении `project_twin.json` или родительского DWG инструмент `check_project_sync` мгновенно показывает точный список устаревших (stale) артефактов и конкретные затронутые узлы.
- **`SYNC03` (Управляемый каскад правок):** пакетный сценарий `propagate_project_changes`: формирует по затронутым файлам staging-диффы (перенос/обновление XRef-подосновы, пересчёт таблиц в XLSX/DOCX, перепубликация PDF), выносит единое окно согласования человеку и применяет только подтверждённые версии без поломки ручных доработок.
- **`SYNC04` (Кросс-чатная память проекта):** при создании нового чата в прикреплённой папке система автоматически подгружает компактный (~1–2k токенов) дайджест `project_twin.json` + статус синхронизации артефактов, убирая необходимость каждый раз перечитывать длинные ТЗ.
- **`SYNC05` (Универсальный движок 2D-компоновки и доменные проекторы):** детерминированный генератор 2D DWG из валидированного `project_twin.json`, разделённый на два переиспользуемых слоя:
  - **Слой 1 — отраслево-нейтральный движок геометрии и оформления**: `DatumGrid` (сетки осей/уровней/баз), `BoundaryElement` (контуры, толщины, штриховки, вырезы), `ClearanceEnvelope` / `KeepOutZone` (универсальные зоны зазоров/открывания — одна математика для дверных полотен, створок электрощитов, люков обслуживания и хода подвижных рычагов), `DimensionChain` (автовынос размерных цепей наружу за габарит контура с ярусами без наложений), `AnnotationPlacer` (раскладка марок/выносок без пересечения с геометрией) и `SheetComposer` (автоподбор стандартного масштаба и центрирование вида на листе над штампом).
  - **Слой 2 — доменные проекторы (`IAiTwinProjection`)**: `aec_building_v1` транслирует стены, проёмы, лестницы, шахты, помещения и сети в примитивы Слоя 1 с учётом профиля стандарта (ГОСТ/СПДС, ISO, ASME); `mech_assembly_v1` транслирует валы, корпуса и крепёж в тот же движок размеров, зазоров и компоновки листа.
- **`SYNC06` (Обратный мост для готовых DWG без `project_twin.json`):** инструмент `extract_twin_from_dwg` извлекает координатную сетку (`datums`), замкнутые контуры помещений/зон, блоки и атрибуты из существующего стороннего DWG в частичный `project_twin.json`, чтобы кросс-листовая сверка (`check_project_sync`, `reconcile_package`) работала и на унаследованных чертежах.

---

## Направление P7 · 2D-CAD нового поколения для архитектуры и конструктива (`CADX01–CADX04`)

| ID | Карточка | Зависимости | Статус | Затрагиваемые модули |
|---|---|---|---|---|
| `CADX01` | Универсальные 2D-инварианты в `DrawingQualityScorer` и предметные макросы CAD | — | **Готово (`main`, `1d3f899`)** | `dwg_core/Audit/DrawingQualityScorer.cs`, `src/core/AiDwgEngine.cpp`, `dwg_core/Builder/Macros/` |
| `CADX02` | Генерация 2D-разрезов и фасадов по `project_twin.json` | `SYNC01`, `CADX01` | **Готово (`main`, `19f7f8f`)** | `dwg_core/Builder/Macros/`, `src/core/twin/AiTwinDwgProjector.*`, `src/core/AiDwgEngine.cpp` |
| `CADX03` | Параметрическая библиотека типовых CAD-блоков (ГОСТ / ISO / ASME) | `GLOB03` | **Готово (`main`, `1be4988`)** | `dwg_core/Builder/ParametricSymbolEngine.cs`, `src/core/intl/AiSymbolTemplateCatalog.*` |
| `CADX04` | Интерактивный редактор/аннотатор чертежей в GUI (`AiDrawingMarkupDialog`) | `UI01–UI02` | **Готово (`main`, `19f7f8f`)** | `src/ui/AiDrawingMarkupCanvas.*`, `src/ui/AiDrawingMarkupDialog.*`, `src/ui/AiDrawingMarkupModel.*` |

### Детализация `P7`
- **`CADX01`:** добавить в JS API `cad_script` предметные примитивы уровня BIM-в-2D:
  - `cad.wall(x1, y1, x2, y2, thickness, opts)` — многослойные стены с автоматической подрезкой углов/Т-стыков и штриховкой материала;
  - `cad.doorInWall(wallId, offset, width, swing)` и `cad.windowInWall(wallId, offset, width, sill)` — автоматический прорез стены, вставка четвертей, створок и дуг открывания;
  - `cad.staircase(bbox, floorsHeight, flights)` — расчёт и прорисовка ступеней, линий обрыва и стрелки подъёма;
  - `cad.roomTag(contourOrBbox, number, name)` — авторасчёт площади `м²` и вставка марки без наложений.
- **`CADX02`:** инструмент проекций `project_2d_elevations_and_sections` на основе `project_twin.json`: по отметкам этажей, окон и контуру кровли автоматически строит каркас разреза и четырёх фасадов в 2D DWG.
- **Редактирование существующих чужих DWG и универсальные 2D-инварианты (`DrawingQualityScorer`):** точечные правки готовых DWG без перегенерации идут через `inspect_dwg` + `modify_dwg_geometry` / `edit_dwg_attributes` / `replace_dwg_text` / `fix_dwg_layers` поверх `AiDraftTransaction` (с сохранением пользовательских слоёв и блоков). В `DrawingQualityScorer` добавляются универсальные (не привязанные к одному типу чертежа) 2D-инварианты: коллизии текста/марок с геометрией, наезд размерных цепей внутрь плотного контура, замкнутость штриховок, пересечение дуговых зон открывания/зазоров (`ARC` 90° радиусом 400–1500 мм) с отрезками стен/линий и попадание вида в рабочую область листа над штампом.

---

## Направление P8 · 3D и OpenBIM Authoring (`BIM3D01–BIM3D04`)

| ID | Карточка | Зависимости | Статус | Затрагиваемые модули |
|---|---|---|---|---|
| `BIM3D01` | Нативный генератор 3D IFC4 (`IfcBuilder`) из `project_twin.json` | `SYNC01`, `ENG01–04` | **Готово (`main`, `8853cc0`)** | `src/core/AiBimEngine.*`, `src/core/engineering/AiIfcBuilder.*` |
| `BIM3D02` | Авто-нарезка 2D DWG-планов, разрезов и фасадов из 3D IFC | `BIM3D01`, `CADX01` | **Готово (`main`, `8853cc0`)** | `src/core/engineering/AiIfc2dSlicer.*`, `src/core/AiBimEngine.*` |
| `BIM3D03` | Встроенный 3D-просмотрщик IFC и мульти-ракурсный Vision-рендер для агента | `BIM3D01` | **Готово (`main`, `15cd1ae`)** | `src/ui/AiIfc3dViewerWidget.*`, `src/core/engineering/AiIfc3dSceneRenderer.*` |
| `BIM3D04` | Мост машиностроительного 3D (STEP/IGES через OpenCASCADE / FreeCAD headless CLI) | `GLOB03`, `SYNC05-MECH` | **Готово (`main`, `ba1afeb`)** | `src/core/AiCadOfficeEngine.*`, `tests/tst_AiEng.cpp` |

### Детализация `P8`
- **`BIM3D01` (`IfcBuilder`):** расширить существующий read-only парсер `AiBimEngine` модулем генерации валидного STEP Physical File (`IFC4`) **на чистом C++20 без тяжёлых внешних 3D-библиотек** (см. ограничение в [BUILDING_IR_V1.md](../specs/BUILDING_IR_V1.md)): `IfcProject → IfcSite → IfcBuilding → IfcBuildingStorey`, стены (`IfcWallStandardCase`/`IfcWall`), перекрытия (`IfcSlab`), проёмы с вырезами (`IfcOpeningElement` + `IfcRelVoidsElement`), окна/двери (`IfcWindow`/`IfcDoor`), лестницы (`IfcStair`), крыша (`IfcRoof`), зоны (`IfcSpace`) и базовые инженерные трассы (`IfcFlowSegment`). Результат сразу проходит встроенную входную проверку `audit_ifc_model` и 3D-коллизии `AiSpatialClashEngine`!
- **`BIM3D02` (3D → 2D-листы DWG):** вместо ручного перерисовывания разрезов/фасадов агент генерирует 3D-модель `.ifc`, а детерминированный слайсер режет её горизонтальными плоскостями на отметках этажей (`+1.2 м`, `+4.3 м`), вертикальными плоскостями разрезов и ортогональными видами фасадов — передавая чистые контуры в `dwg_core` для простановки осей, размеров и рамок ГОСТ/ISO/ASME.
- **`BIM3D03` (3D-контроль глазами):** рендер изометрии, разрезов и 4 фасадов в PNG для агента (`Vision` self-check) и интерактивное вращение/скрытие этажей пользователем прямо в интерфейсе `AiEngineer`.
- **`BIM3D04` (Механика / машиностроение):** для не-строительных задач (детали, узлы, корпуса) — выделить опциональный плагинный адаптер поверх OpenCASCADE / FreeCAD headless для экспорта 3D `.step` и снятия 3 видов + изометрии в DWG ЕСКД/ISO/ASME *(не утяжеляя базовую поставку ядра обязательными тяжёлыми C++-зависимостями)*.

---

## Направление P9 · Инженерные расчёты и мульти-агентная команда (`ORCH01–ORCH03`)

| ID | Карточка | Зависимости | Статус | Затрагиваемые модули |
|---|---|---|---|---|
| `ORCH01` | Расширение детерминированных расчётчиков (теплотехника, КР-прикидки, гидравлика ОВ/ВК) | `ENG05`, `ENG09` | **Готово (`main`, `081b6c4`)** | `src/core/engineering/AiCalcRegistry.*`, `AiAgentToolSchemas.cpp`, `tests/tst_AiEng.cpp` |
| `ORCH02` | Режим «Проектная команда»: оркестратор ГИП + изолированные агенты дисциплин | `SYNC01–04`, `AG11` | **Готово (`main`, `918a0fd`)** | `src/core/runtime/AiSpecialistDelegator.*`, `src/ui/AiChatSessionPane.*`, `tests/tst_AiAgentRuntime.cpp` |
| `ORCH03` | Сквозной эталонный бенчмарк `BENCH_HOUSE` («Вертикальный срез двухэтажного дома») | `ORCH02`, `BENCH03` | **Готово (`main`, `03450f5`)** | `src/core/AiEvalEngine.cpp`, `examples/house_2f_pilot/`, `tests/tst_AiCore.cpp` |

### Детализация `P9`
- **`ORCH01`:** детерминированные расчёты в `AiCalcRegistry`: расчёт теплопотерь ограждений и мощности радиаторов, расчёт нагрузок и падения напряжения ЭОМ по группам, гидравлический подбор диаметров трубопроводов и **предварительный** инженерный подбор балок/стропил/фундамента с явной маркировкой границ применимости *(«предварительный подбор; требует проверки сертифицированным конструктором/МКЭ»)* и ссылкой на использованный норматив.
- **`ORCH02`:** запуск единой задачи уровня «спроектируй комплект по ТЗ» через декомпозицию: Оркестратор утверждает с человеком `project_twin.json`, затем в изолированных коротких контекстах (`15–35k` токенов каждый) запускает роли Архитектора (`АР`), Конструктора (`КР`), Инженера сетей (`ЭОМ/ОВ/ВК`) и Нормоконтролёра (`audit_project_consistency` + `publish_dwg_album` + `merge_pdf_files`), собирая единый релиз.
