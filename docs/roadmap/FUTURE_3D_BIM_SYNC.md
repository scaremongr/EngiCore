# AiCore · Стратегический план развития: 3D, OpenBIM и синхронизация комплекта (`P6–P9`)

Редакция от 17.12.2026. Продолжение текущего этапа [NEXT_GENERATION.md (`P1–P5`)](NEXT_GENERATION.md). Документ фиксирует архитектурные шаги, необходимые для перехода от генерации разрозненных 2D-чертежей в отдельных чатах к **полноценному сквозному проектированию объектов** (уровня двухэтажного дома и выше) с единой моделью данных, синхронизацией изменений и генерацией 3D BIM.

Навигация: [PLAN.md](../PLAN.md) · [roadmap/README.md](README.md) · [NEXT_GENERATION.md (`P1–P5`)](NEXT_GENERATION.md) · [Спецификация `Building IR v1`](../specs/BUILDING_IR_V1.md) · [Пилотный пример дома](../../examples/house_2f_pilot/README.md)

---

## Обзор направлений (`P6–P9`)

| Поток | Цель | Ключевой эффект | Карточки | Рекомендуемый порядок |
|---|---|---|---:|---:|
| **P6 · Project Twin & Sync** | Единая параметрическая модель проекта (`project_twin.json`), граф зависимостей и каскадная синхронизация между документами | Изменение оси, площади или нагрузки автоматически находит устаревшие DWG/DOCX/XLSX и готовит согласованные правки | `SYNC01–SYNC04` | **1-й** *(база для всего)* |
| **P7 · Next-Gen 2D Arch CAD** | Умные стены/проёмы, лестницы, авто-проекции фасадов/разрезов и визуальный редактор в GUI | Сокращение длины `cad_script` в 3–5 раз и устранение ручных просчётов координат на разрезах | `CADX01–CADX04` | **2-й** |
| **P8 · 3D & OpenBIM Authoring** | Нативный генератор 3D IFC4 (`IfcBuilder`), 2D-нарезка планов/разрезов из 3D, встроенный 3D-вьюер и опциональный STEP-мост для КД | Настоящий 3D-источник истины вместо ручной увязки планов, разрезов и фасадов в 2D | `BIM3D01–BIM3D04` | **3-й** |
| **P9 · Calculations & Multi-Agent** | Инженерные калькуляторы (теплопотери, предварительный подбор сечений), оркестрация «команды дисциплин» и сквозной бенчмарк дома | ГИП-оркестратор параллельно ведёт АР/КР/ЭОМ/ОВ/ВОР поверх единого `project_twin.json` | `ORCH01–ORCH03` | **4-й** |

---

## Почему порядок `P6 → P7 → P8 → P9` критичен

1. **Без `P6` (`project_twin.json`)** даже идеальный 3D-генератор не сможет каскадно обновлять Excel ВОР, Word ПЗ и PDF-альбомы при правках и не передаст стабильный контекст между короткими чатами.
2. Схема **`project_twin.json`** сразу даёт **мгновенную отдачу для текущего 2D-стека (`dwg_core`)**, а на этапе **`P8`** становится входной параметрической моделью для генерации 3D OpenBIM (`IFC4`) без переписывания агентного ядра.
3. Интерактивный 2D-перехватчик/редактор (`P7`) и лёгкий 3D-просмотрщик (`P8`) опираются на уже существующие модули `AiDwgCore`, `AiIfcGeometryProvider` и `AiDraftTransaction`.

---

## Направление P6 · Единая модель проекта и автосинхронизация (`SYNC01–SYNC04`)

| ID | Карточка | Зависимости | Статус | Затрагиваемые модули |
|---|---|---|---|---|
| `SYNC01` | Формат `project_twin.json`: двухслойное ядро (`parameters`, `datums.x/y/z`, `nodes`, `constraints`, `domain_data`, `artifacts`) + пакет `aec_building_v1` | — | Готово (`feat/p6-building-ir`, двухслойное ядро + `aec_building_v1`) | `src/core/twin/AiProjectTwin.*`, `src/core/twin/AiAecBuildingDomainPack.*`, `AiAgentToolSchemas.cpp`, `AiToolAccessPolicy.cpp`, `AiAgentService.cpp`, `tests/tst_AiTwin.cpp` |
| `SYNC02` | Граф зависимостей артефактов (DAG `depends_on`) и контроль устаревания (SHA-256) | `SYNC01` | Готово (`feat/p6-building-ir`, отраслево-нейтральное ядро + доменный diff) | `src/core/twin/AiProjectTwinSync.*`, `src/core/twin/AiAecBuildingDomainPack.*`, `AiAgentToolSchemas.cpp`, `AiAgentService.cpp`, `tests/tst_AiTwin.cpp` |
| `SYNC03` | Каскадное распространение правок через `AiDraftTransaction` / Plan Review | `SYNC02`, `F04` | Ядро готово (`feat/p6-building-ir`); UI/DWG-хуки — далее | `src/core/twin/AiProjectTwinSync.*` (`sheet_overrides.json`, `buildCascadePlan`, `IR_*`), далее `src/core/artifacts/AiDraftTransaction.*`, `AiDwgEngine.cpp` |
| `SYNC04` | Авто-инжект компактного дайджеста проекта в новые чаты папки | `SYNC01` | Ядро готово (`feat/p6-building-ir`, базовый + `formatDomainDigest`); инжект в `AiChatSessionPane` — далее | `src/core/twin/AiProjectTwinSync.*` (`generateProjectDigest`, `findProjectTwinInFolder`), `AiAecBuildingDomainPack.*`, далее `src/ui/AiChatSessionPane.cpp` |

### Детализация `P6`
*(Двухслойный технический контракт — универсальное ядро `AiProjectTwin` + подключаемые доменные пакеты `IAiTwinDomainPack`, первым из которых идёт `aec_building_v1` с заделом под `mech_assembly_v1`/`aero_v1` — зафиксирован в [BUILDING_IR_V1.md](../specs/BUILDING_IR_V1.md) и примере [`project_twin.example.json`](../../examples/house_2f_pilot/00_Brief/project_twin.example.json).)*
- **`SYNC01` (`project_twin.json` + двухслойная модель):** версионируемый JSON-двойник рядом с проектом (`00_Brief/project_twin.json`), разделённый на отраслево-нейтральное ядро (`parameters`, `datums.x/y/z`, `nodes`, `constraints`, `artifacts`) и подключаемые пакеты (`domain_data` для `aec_building_v1` и будущих доменов). Новые инструменты `inspect_project_twin` / `update_project_twin` / `validate_project_twin`.
- **`SYNC02` (Граф зависимостей):** фиксация связей `project_twin.json → AR_01_Plan_1F.dwg → EOM_01.dwg (XRef) → BOQ.xlsx → PZ.docx → Album.pdf`. При изменении `project_twin.json` или родительского DWG инструмент `check_project_sync` мгновенно показывает точный список устаревших (stale) артефактов и конкретные затронутые узлы.
- **`SYNC03` (Управляемый каскад правок):** пакетный сценарий `propagate_project_changes`: формирует по затронутым файлам staging-диффы (перенос/обновление XRef-подосновы, пересчёт таблиц в XLSX/DOCX, перепубликация PDF), выносит единое окно согласования человеку и применяет только подтверждённые версии без поломки ручных доработок.
- **`SYNC04` (Кросс-чатная память проекта):** при создании нового чата в прикреплённой папке система автоматически подгружает компактный (~1–2k токенов) дайджест `project_twin.json` + статус синхронизации артефактов, убирая необходимость каждый раз перечитывать длинные ТЗ.

---

## Направление P7 · 2D-CAD нового поколения для архитектуры и конструктива (`CADX01–CADX04`)

| ID | Карточка | Зависимости | Статус | Затрагиваемые модули |
|---|---|---|---|---|
| `CADX01` | Высокоуровневые архитектурные макросы в `cad_script` | — | К работе | `dwg_core/Builder/CadScriptEngine.cs`, `dwg_core/Builder/Macros/` |
| `CADX02` | Полуавтоматическая генерация 2D-разрезов и фасадов по паспорту и планам | `SYNC01`, `CADX01` | К работе | `dwg_core/Builder/Macros/`, `src/core/AiDwgEngine.cpp` |
| `CADX03` | Параметрическая библиотека типовых CAD-блоков (ГОСТ / ISO / ASME) | `GLOB03` | К работе | `dwg_core/Builder/`, `src/core/intl/AiSymbolTemplateCatalog.*` |
| `CADX04` | Интерактивный редактор/аннотатор чертежей в GUI (слои, замеры, diff, pin-to-agent) | `UI01–UI02` | К работе | `src/ui/AiDrawingScene.*`, `src/ui/AiDrawingMarkupDialog.*` |

### Детализация `P7`
- **`CADX01`:** добавить в JS API `cad_script` предметные примитивы уровня BIM-в-2D:
  - `cad.wall(x1, y1, x2, y2, thickness, opts)` — многослойные стены с автоматической подрезкой углов/Т-стыков и штриховкой материала;
  - `cad.doorInWall(wallId, offset, width, swing)` и `cad.windowInWall(wallId, offset, width, sill)` — автоматический прорез стены, вставка четвертей, створок и дуг открывания;
  - `cad.staircase(bbox, floorsHeight, flights)` — расчёт и прорисовка ступеней, линий обрыва и стрелки подъёма;
  - `cad.roomTag(contourOrBbox, number, name)` — авторасчёт площади `м²` и вставка марки без наложений.
- **`CADX02`:** инструмент проекций `project_2d_elevations_and_sections` на основе `project_twin.json`: по отметкам этажей, окон и контуру кровли автоматически строит каркас разреза и четырёх фасадов в 2D DWG.

---

## Направление P8 · 3D и OpenBIM Authoring (`BIM3D01–BIM3D04`)

| ID | Карточка | Зависимости | Статус | Затрагиваемые модули |
|---|---|---|---|---|
| `BIM3D01` | Нативный генератор 3D IFC4 (`IfcBuilder`) из `project_twin.json` | `SYNC01`, `ENG01–04` | К работе | `src/core/AiBimEngine.*`, `src/core/engineering/` |
| `BIM3D02` | Авто-нарезка 2D DWG-планов, разрезов и фасадов из 3D IFC | `BIM3D01`, `CADX01` | К работе | `src/core/engineering/AiIfcGeometryProvider.*`, `dwg_core/Converters/` |
| `BIM3D03` | Встроенный 3D-просмотрщик IFC и мульти-ракурсный Vision-рендер для агента | `BIM3D01` | К работе | `src/ui/`, `src/core/AiBimEngine.*` |
| `BIM3D04` | Мост машиностроительного 3D (STEP/IGES через OpenCASCADE / FreeCAD headless) | `GLOB03` | Исследование / опция | `src/core/AiCadOfficeEngine.*`, внешний опциональный адаптер |

### Детализация `P8`
- **`BIM3D01` (`IfcBuilder`):** расширить существующий read-only парсер `AiBimEngine` модулем генерации валидного STEP Physical File (`IFC4`) **на чистом C++20 без тяжёлых внешних 3D-библиотек** (см. ограничение в [BUILDING_IR_V1.md](../specs/BUILDING_IR_V1.md)): `IfcProject → IfcSite → IfcBuilding → IfcBuildingStorey`, стены (`IfcWallStandardCase`/`IfcWall`), перекрытия (`IfcSlab`), проёмы с вырезами (`IfcOpeningElement` + `IfcRelVoidsElement`), окна/двери (`IfcWindow`/`IfcDoor`), лестницы (`IfcStair`), крыша (`IfcRoof`), зоны (`IfcSpace`) и базовые инженерные трассы (`IfcFlowSegment`). Результат сразу проходит встроенную входную проверку `audit_ifc_model` и 3D-коллизии `AiSpatialClashEngine`!
- **`BIM3D02` (3D → 2D-листы DWG):** вместо ручного перерисовывания разрезов/фасадов агент генерирует 3D-модель `.ifc`, а детерминированный слайсер режет её горизонтальными плоскостями на отметках этажей (`+1.2 м`, `+4.3 м`), вертикальными плоскостями разрезов и ортогональными видами фасадов — передавая чистые контуры в `dwg_core` для простановки осей, размеров и рамок ГОСТ/ISO/ASME.
- **`BIM3D03` (3D-контроль глазами):** рендер изометрии, разрезов и 4 фасадов в PNG для агента (`Vision` self-check) и интерактивное вращение/скрытие этажей пользователем прямо в интерфейсе `AiEngineer`.
- **`BIM3D04` (Механика / машиностроение):** для не-строительных задач (детали, узлы, корпуса) — выделить опциональный плагинный адаптер поверх OpenCASCADE / FreeCAD headless для экспорта 3D `.step` и снятия 3 видов + изометрии в DWG ЕСКД/ISO/ASME *(не утяжеляя базовую поставку ядра обязательными тяжёлыми C++-зависимостями)*.

---

## Направление P9 · Инженерные расчёты и мульти-агентная команда (`ORCH01–ORCH03`)

| ID | Карточка | Зависимости | Статус | Затрагиваемые модули |
|---|---|---|---|---|
| `ORCH01` | Расширение детерминированных расчётчиков (теплотехника, КР-прикидки, гидравлика ОВ/ВК) | `ENG05`, `ENG09` | К работе | `src/core/engineering/AiCalcRegistry.*`, `AiEngineeringTools.*` |
| `ORCH02` | Режим «Проектная команда»: оркестратор ГИП + изолированные агенты дисциплин | `SYNC01–04`, `AG11` | К работе | `src/core/runtime/AiSpecialistDelegator.*`, `src/ui/` |
| `ORCH03` | Сквозной эталонный бенчмарк `BENCH_HOUSE` («Вертикальный срез двухэтажного дома») | `ORCH02`, `BENCH03` | К работе | `src/core/AiEvalEngine.cpp`, `examples/house_2f_pilot/` |

### Детализация `P9`
- **`ORCH01`:** детерминированные расчёты в `AiCalcRegistry`: расчёт теплопотерь ограждений и мощности радиаторов, расчёт нагрузок и падения напряжения ЭОМ по группам, гидравлический подбор диаметров трубопроводов и **предварительный** инженерный подбор балок/стропил/фундамента с явной маркировкой границ применимости *(«предварительный подбор; требует проверки сертифицированным конструктором/МКЭ»)* и ссылкой на использованный норматив.
- **`ORCH02`:** запуск единой задачи уровня «спроектируй комплект по ТЗ» через декомпозицию: Оркестратор утверждает с человеком `project_twin.json`, затем в изолированных коротких контекстах (`15–35k` токенов каждый) запускает роли Архитектора (`АР`), Конструктора (`КР`), Инженера сетей (`ЭОМ/ОВ/ВК`) и Нормоконтролёра (`audit_project_consistency` + `publish_dwg_album` + `merge_pdf_files`), собирая единый релиз.
