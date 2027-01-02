# W9 · Итоговый отчёт владельцу

02.01.2027 · Ветка: `w9/complex-engineering-core` (standalone `ai_core`, базовый коммит `a38ed25`)
Ссылки: [План W9](GOAL_W9_COMPLEX_ENGINEERING_PLATFORM.md) · [Журнал карточек](parallel/W9.md) · [База R0](qa/W9_R0_BASELINE.md) · [Сравнение R0 vs W9](qa/W9_R4_QA_COMPARISON.md)

## 1. Главный вывод

**Универсальное доменно-независимое ядро W9 полностью реализовано и проверено на двух разнородных бенчмарках (`B1` `aec_building_v1` и `B2` `mech_assembly_v1`).** Все 12 карточек (`W9-R0-01`..`W9-R4-02`) выполнены по схеме RED → GREEN → независимая проверка → отдельный коммит → запись в журнале.

**Последовательный стадийный конвейер по умолчанию (`max_concurrency = 1`)** со сбросом контекста между стадиями (`freshMessageCount = 0`), чтением актуального `project_twin.json` и чекпоинтами `AiRunCheckpointStore` подтверждён как оптимальный рабочий режим: нулевые конфликты записи (`0` `stale_base_ir`), минимальный расход токенов и инкрементальный перезапуск одной стадии за **60–204 мс**. Выборочная параллельность (`max_concurrency > 1`) работает опционально на независимых листовых пакетах и оправдана только там, где выигрыш по времени перекрывает накладные расходы на повторное чтение модели.

## 2. Что доказано на обоих доменах (`R0` → `W9`)

| Показатель | `B1` (`aec_building_v1`): R0 → W9 | `B2` (`mech_assembly_v1`): R0 → W9 |
|---|---|---|
| Итог `AiEvalEngine` | `3/5 FAIL` → **`5/5 PASS`** | `4/5 FAIL` → **`5/5 PASS`** |
| `DrawingQualityScorer` (`paperCol = 0`) | `97` → **`100`** (11 DWG) | `100` → **`86`** (реальные 3D-виды ЕСКД + BOM) |
| Сети / 3D-трассы на чертеже | **T4 `false`** → **`true`** (`IR_Сети`/`IR_Трассы`) | `0/0` портов/трасс → **`6` портов / `2` 3D-трассы** |
| 3D-экспорт и конструктив | `0` классов → **`5` IFC4** (`Footing/Column/Beam/Member`) | `5` тел (`7309.47 кг`) → **`13` тел STEP AP214 (`5637.20 кг`)** |
| Коллизии / 3D-ограничения | не проверялись → **`0` / `0`** | не проверялись → **`0` / `0`** (6 ограничений) |
| `interface_requests[]` | отсутствовали → **`2` раунда, `0` открытых** (+ MD, BCF 2.1) | отсутствовали → **`0` открытых** |
| `AiArtifactVisualReviewer` (2D + 3D) | не выполнялось → **`4/4 PASS`** | не выполнялось → **`2/2 PASS`** |
| Перезапуск одной стадии | отсутствовал → **`1` пакет / `204 мс`** (вместо `28 593 мс`) | отсутствовал → **`1` пакет / `60 мс`** (вместо `4 374 мс`) |

Регрессии и независимые проверки:
- **16 независимых аудитов (`verify_linux.sh --audit`):** **`2 045 passed, 0 failed, 4 skipped`**.
- **Целевые QTest:** `AiCoreTwinTests` 42/42 (77.9 s), `AiCoreWorkbenchTests` 20/20, `AiCoreSdkTests` 9/9, `AiCoreEngTests` 229/229, `AiCoreContractTests` 18/18, `AiCoreAgentTests` 16/16, `AiCoreSecurityTests` 15/15, `AiCoreTests:testOrch03` 3/3.
- **SDK / Headless / UI-инварианты:** `AICORE_ABI_VERSION == 4`, `SdkDmsHostSample` PASSED (`abi=4, sdk=1.0.0`), `AiEngineer --local-pilot --smoke-test` (exit 0), headless (`AICORE_BUILD_UI=OFF`) `testW9R302` 3/3, `AiChatDockWidget.h` не затронут, паритет `CMakeLists.txt` ↔ `.pri` зелёный, витрина инструментов экономит `38.3%` (`>= 35.0%`).
- **Pre-existing отличия Linux offscreen (не W9):** `AiCoreTests` 90/96 (5 отличий метрик шрифтов Linux в 3–6 px на нетронутых виджетах + Windows AutoCAD `HAS_SUP=True`), `AiCoreWave4Tests` 14/15 (`render_dwg_preview`).

## 3. Сравнение: последовательно (`max_concurrency = 1`) vs выборочно-параллельно (`max_concurrency = 3`)

Замер выполнен детерминированным тестом `AiCoreTwinTests:testW9R402SequentialVsSelectiveParallelComparison` (`artifacts/qa/w9_final/seq_vs_parallel_metrics.json`) на обоих бенчмарках с причинной основой и 3 независимыми листовыми пакетами (~50 мс расчётной нагрузки на лист):

| Домен | Режим | Качество (`ok / valid / clashes / open`) | Оценочные токены (перерасход на retry) | Время `wall_clock_ms` | Повторы `stale_base_ir` |
|---|---|---|---|---|---|
| **`B1` (`aec_building_v1`)** | **seq (`max_concurrency = 1`)** | `true / true / 0 / 0` | **`8 459`** (`+0`) | `859 мс` | **`0`** |
| **`B1` (`aec_building_v1`)** | par (`max_concurrency = 3`) | `true / true / 0 / 0` | `9 757` (`+1 298`, **+15.3%**) | **`584 мс`** (**−32.0%**) | `2` |
| **`B2` (`mech_assembly_v1`)** | **seq (`max_concurrency = 1`)** | `true / true / 0 / 0` | **`1 214`** (`+0`) | `271 мс` | **`0`** |
| **`B2` (`mech_assembly_v1`)** | par (`max_concurrency = 3`) | `true / true / 0 / 0` | `1 409` (`+230`, **+16.1%**) | **`155 мс`** (**−42.8%**) | `2` |

Результаты листовых пакетов совпали побитово между обоими режимами (`B1`: `boq=12, thermal=16, bcf=1`; `B2`: `hydraulics=2, mass_cg=757, bom=11`).

**Интерпретация:** при записи нескольких параллельных листьев в один файл `project_twin.json` через оптимистичную блокировку каждый дополнительный лист в волне получает `stale_base_ir` и перечитывает дайджест модели (**+15–16% токенов**). В задачах, где LLM-время доминирует над CPU-расчётом, выигрыш от параллельности падает при росте числа раундов переделок.

## 4. Прагматичные границы для W10

**Где выборочная параллельность оправдана:**
1. **Read-only пакетная генерация и ревью:** рендер нескольких DWG/IFC/STEP-листов и прогон `AiArtifactVisualReviewer` без мутации `project_twin.json` (`0` `stale_base_ir`).
2. **Тяжёлые независимые листовые расчёты** (гидравлика, теплотехника, прочность, FEA/CFD, ВОР/BOM), пишущие результаты в отдельные файлы-артефакты и собираемые координатором одним финальным патчем.

**Где выгоднее сильный последовательный агент (`max_concurrency = 1`):**
1. Причинно-связанные стадии геометрии (архитектура/рама → конструкции/опоры → 3D-маршрутизация).
2. Цикл увязки `interface_requests[]` (проёмы, зазоры, коллизии между областями ответственности).
3. Любые пакеты с общим изменяемым разделом `project_twin.json`.

**Небольшие пункты полиша из QA, отложенные в W10:**
- Переключить `AiIfc3dScene::renderMultiViewPngs` (`src/core/engineering/AiIfc3dSceneRenderer.cpp:2441`) с `loadFromIfcFile` на `loadModelFile`, чтобы рендерить STEP/OBJ/STL напрямую.
- Расширить графу `Поз.` в таблице элементов на `VK`/`KR` и развести подписи `160`/`420` на нижней размерной цепочке `MPM-01_SB`.

## 5. Передача на локальную интеграцию в `vproject`

По контракту standalone-режима ([`docs/W9_ORCHESTRATOR.md`](W9_ORCHESTRATOR.md)) при переносе ветки `w9/complex-engineering-core` в `vproject` остаются 3 шага:
1. Подключить реальный адаптер библиотеки компонентов хоста в `qt/AiLib` к опциональным виртуальным хукам `IAiHostBridge` (`hasHostComponentLibrary`, `queryHostComponents`, `resolveHostComponent` из `W9-R2-03`).
2. Прогнать интеграционные проверки уровня `vproject`: `tools/run_user_qa.ps1 -Config Debug` и `AiLibTests.exe` (анти-сиротство инструментов хоста), скопировать Debug DLL в `BUILDSd\bin64\exe\`.
3. Выполнить целевые живые прогоны `tools/run_live_eval.ps1 -Cases w9_b1_aec_house -Provider agy -SkipBuild` и `w9_b2_mech_module` на авторизованной машине с `agy`/API-ключами.
