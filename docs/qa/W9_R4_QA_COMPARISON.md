# W9-R4-01 · Итоговое сравнение `R0` vs `W9` на `B1` (`aec_building_v1`) и `B2` (`mech_assembly_v1`)

Базовая точка `R0`: `a38ed25` (`docs/qa/W9_R0_BASELINE.md`).
Итоговый прогон `W9`: ветка `w9/complex-engineering-core`, последовательный стадийный конвейер по умолчанию (`max_concurrency = 1`) с чистым сбросом контекста (`freshMessageCount = 0`), чекпоинтами и визуальной приёмкой `AiArtifactVisualReviewer`.
Окружение: standalone Linux (`AiDwgCore` net8.0 — 176 self-test groups, Qt 6.4.2 offscreen, `AiCoreTwinTests`).
Артефакты (в `.gitignore`): `artifacts/qa/w9_final/b1_aec/` и `artifacts/qa/w9_final/b2_mech/`.

## 1. Сравнение `B1` (`w9_b1_aec_house`, `aec_building_v1`)

| Метрика | `R0` (до W9) | `W9` (итог R4) | Изменение |
|---|---|---|---|
| Итог `AiEvalEngine` | **FAIL (3 / 5)** | **PASS (5 / 5)** | **+2 проверки (зелёный)** |
| `DrawingQualityScorer` (мин. по 11 DWG) | `97` (`paperCol = 0`) | **`100` (`paperCol = 0`)** | **+3 балла, 0 коллизий** |
| Сети / 3D-трассы на `VK_L1_Plan.dwg` (T4) | **`false`** (дефект T4) | **`true`** (`IR_Сети` / `IR_Трассы`, 2 трассы) | **T4 закрыт** |
| Конструктивные классы IFC4 (`Footing`/`Column`/`Beam`/`Member`) | **`0`** | **`5`** (`FTG-1`, `COL-1`, `BM-1`, `MBR-RAF-1`, `MBR-RAF-2`) | **+5 элементов** |
| `hard_clashes` / нарушения `constraints[]` | не проверялись | **`0` / `0`** | **верифицировано** |
| `interface_requests[]` (раунды / открытые остатки) | отсутствовали | `2` раунда, `1` запрос создан и **`resolved`**, открытых: **`0`** (+ MD и BCF 2.1) | **сквозной цикл** |
| `AiArtifactVisualReviewer` (2D + 3D PNG) | не выполнялось | **`4 / 4 PASS`** (`AR`, `KR`, `VK`, `BIM_iso_sw`) | **100% прохождение** |
| Инкрементальный перезапуск одной стадии (`pkg_docs`) | отсутствовал | **`1` пакет за `204 мс`** (вместо `28 593 мс`, 0 пересборок соседних/верхних стадий) | **~140× быстрее** |
| Комплект артефактов | 15 листов, 11 DWG, IFC4, 16-стр. PDF, XLSX, DOCX | 15 листов, 11 DWG, IFC4 (5 конструктивных), 16-стр. PDF, XLSX, DOCX, BCF 2.1, MD | **+BCF 2.1, MD, библиотека** |
| Время / шаги / оценочные токены (`max_concurrency = 1`) | `23 323 мс` / 1 прогон / — | `28 593 мс` / 9 исполнений (с координац. раундом 2) / `2 880` токенов / `0` retries | **полная координация** |

## 2. Сравнение `B2` (`w9_b2_mech_module`, `mech_assembly_v1`)

| Метрика | `R0` (до W9) | `W9` (итог R4) | Изменение |
|---|---|---|---|
| Итог `AiEvalEngine` | **FAIL (4 / 5)** | **PASS (5 / 5)** | **+1 проверка (зелёный)** |
| `DrawingQualityScorer` (`paperCol`) | `100` (`paperCol = 0`) | **`86` (`paperCol = 0`)** | **≥ 85, 0 коллизий** (настоящие 3D-виды + BOM) |
| Порты `ports[]` и 3D-трассы `routes_3d[]` | **`0` / `0`** | **`6` портов** (из `AiComponentLibraryRegistry`) / **`2` 3D-трассы** | **обход `BLK-1` (6 путевых точек)** |
| STEP AP214 (тела / масса) | `5` тел / `7309.47 кг` (без трасс и портов) | **`13` тел / `5637.20 кг`** (5 узлов + 6 портов + 2 3D-трубы) | **+8 тел (обвязка + порты)** |
| `hard_clashes` / нарушения 3D `constraints[]` | не проверялись | **`0` / `0`** (6 ограничений: `mounted_on`, `clearance`, `no_clash`) | **верифицировано** |
| Открытые `interface_requests[]` | отсутствовали | **`0`** | **чисто** |
| `AiArtifactVisualReviewer` (2D + 3D PNG) | не выполнялось | **`2 / 2 PASS`** (`MPM-01_SB.png`, `МПМ-01_Assembly_iso_sw.png`) | **100% прохождение** |
| Инкрементальный перезапуск одной стадии (`pkg_bom`) | отсутствовал | **`1` пакет за `60 мс`** (вместо `4 374 мс`, 0 пересборок остальных) | **~73× быстрее** |
| Время / шаги / оценочные токены (`max_concurrency = 1`) | `2 484 мс` / 1 прогон / — | `4 374 мс` / 4 исполнения / `1 120` токенов / `0` retries | **полный пакет DWG+STEP+PDF+BOM** |

## 3. Найденный и закрытый дефект ядра в ходе приёмки
- **`AiArtifactVisualReviewer` (`src/core/runtime/AiArtifactVisualReviewer.cpp`):** исходная выборка только одного пикселя `(0, 0)` с допуском `14` ошибочно классифицировала вертикальный студийный градиент 3D-рендеров `AiIfc3dSceneRenderer` (`(244,247,251) → (229,236,245)`, дельта `R = 15`) как `border_clipping`. Исправлено на выборку 4 углов с построчной интерполяцией фона (и fallback по большинству углов при обрезке угла). Добавлена регрессионная проверка в `testW9R302` (центрированный градиент → `PASS`, обрезанный край → `NEEDS_FIX`).

## 4. Визуальный осмотр PNG-рендеров (2D и 3D)

### `B1` (`artifacts/qa/w9_final/b1_aec/`)
- **`AR_01_Plan_1F.png`** — чистый план 1-го этажа АР (10200×9000 мм), рамка и штамп ГОСТ А3 не обрезаны, экспликация помещений на месте.
- **`KR_01_Plan_1F.png`** — конструктивный план с добавленными элементами и таблицей «Спецификация щитов и элементов» (включая библиотечный `PANEL-SH-1`).
- **`VK_L1_Plan.png`** — **T4 закрыт**: присутствуют линии трубопроводов (`IR_Сети`/`IR_Трассы`), узлы и сантехприбор, а также спецификация с `PANEL-SH-1`. Остаточные мелкие косметические замечания базовой линии: тесная посадка подписи комнат `105`/`102` и перенос `GRP_BUILDI\nNG` / `PANEL\n-SH-1` в узкой графе `Поз.`.
- **`renders_3d/2026-ИЖС-01_BIM_iso_sw.png`** — чистый 3D-рендер 2-этажного дома со студийным градиентом и свободными полями (без обрезки).

### `B2` (`artifacts/qa/w9_final/b2_mech/`)
- **`MPM-01_SB.png`** — радикальное улучшение относительно `R0`: вместо соосного шаблона редуктора сформированы настоящие **Главный вид** `(X, Z)` и **Вид слева** `(Y, Z)` с 3D-обвязкой, фланцевыми портами, непересекающимися выносками `1–5` и необрезанной спецификацией («Теплообменник кожухотрубный», «Насос центробежный DN50», «Стойка-фильтр опорная», «Бак буферный»). Мелкое косметическое замечание: в нижней размерной цепочке подписи `160` и `420` стоят вплотную (`16420`), `220`/`170` рядом с засечками.
- **`renders_3d/МПМ-01_Assembly_iso_sw.png` и `МПМ-01_Assembly_iso_ne.png`** — чистые 3D-изометрии сборки STEP AP214: рама (`FRM-1`), насос (`PMP-1`) с фланцевым портом, стойка-фильтр (`BLK-1`), теплообменник (`HEX-1`), буферный бак (`TNK-1`) с верхним штуцером, и **две 3D-трассы**, наглядно обходящие `BLK-1` по северному коридору `CORR_NORTH` без столкновений.

## 5. Отложенный полиш (не блокирует приёмку W9)
- `AiIfc3dScene::renderMultiViewPngs` (`src/core/engineering/AiIfc3dSceneRenderer.cpp:2441`) вызывает `loadFromIfcFile` вместо `loadModelFile`, поэтому для прямого рендера STEP в `W9-R4-01` использован `AiIfc3dScene::loadModelFile`. Переключение одной строкой можно вынести в W10.
- Косметическая ширина графы `Поз.` в таблице элементов на `VK`/`KR` и зазор подписей `160`/`420` на нижней цепочке `MPM-01_SB`.

## 6. Сводка регрессионных и независимых проверок

- **16 независимых аудитов (`bash tools/verify_linux.sh --audit`):** **PASSED — 2 045 passed, 0 failed, 4 skipped** (`Calc` 234/0, `Draw` 74/0, `Excel` 75/0, `Ifc` 88/0/1 skip, `Models` 100/0, `Pdf` 56/0/1 skip, `Recon` 98/0, `Robust` 152/0, `Safety` 219/0, `Scenario` 0/0/1 skip, `Sheets` 49/0, `Solvers` 269/0, `Step` 71/0, `Twin` 93/0, `Ui` 0/0/1 skip, `Word` 567/0).
- **Целевые QTest-наборы и паритет CMake ↔ `.pri`:**
  - `AiCoreTwinTests`: **41 passed, 0 failed, 0 skipped** (83,2 s)
  - `AiCoreWorkbenchTests`: **20 passed, 0 failed, 0 skipped** (15,1 s)
  - `AiCoreSdkTests`: **9 passed, 0 failed, 0 skipped** (233 ms)
  - `AiCoreEngTests`: **229 passed, 0 failed, 0 skipped** (22,4 s)
  - `AiCoreContractTests`: **18 passed, 0 failed, 0 skipped** (2,8 s)
  - `AiCoreAgentTests`: **16 passed, 0 failed, 0 skipped** (2,3 s)
  - `AiCoreSecurityTests`: **15 passed, 0 failed, 0 skipped** (449 ms)
  - `AiCoreTests:testOrch03BenchHouseVerticalSliceEvalAndScoring`: **3 passed, 0 failed, 0 skipped** (5,0 s)
- **Out-of-tree SDK / Smoke / Headless:**
  - `SdkDmsHostSample` (`--sdk-sample`): **ALL CHECKS PASSED (`abi=4, sdk=1.0.0`)**.
  - `AiEngineer --local-pilot --smoke-test`: код выхода **0**.
  - Headless (`AICORE_BUILD_UI=OFF`, `AiCore` + `AiCoreTwinTests:testW9R302ArtifactVisualReviewer2dAnd3dWithBoundedFixLoop`): **3 passed, 0 failed, 0 skipped** (150 ms); временный каталог `build_linux_headless` удалён.
- **Pre-existing отличия Linux offscreen (вне области W9, код не изменялся):**
  - `AiCoreTests` (**90 passed, 6 failed**): 5 проверок геометрии UI на нетронутых виджетах с разницей метрик шрифтов Linux в 3–6 px (`aiSettingsSetActiveBtn` 83 vs 86–87 px, `aiUndoTurnFilesBtn` 129 vs 132 px, `QHeaderView` `«Время (Выбр / База)»` 130 vs 136 px) и `testIteration8PromptsTelemetryAndAutocadHang` (ожидает вывод Windows AutoCAD `HAS_SUP=True`).
  - `AiCoreWave4Tests` (**14 passed, 1 failed**): `testW504DomainGuideZeroHiddenAliasesAndWave4Cookbooks` (`render_dwg_preview` в промпте — не затрагивался в ветке W9).
