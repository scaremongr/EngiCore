# W9-R0-01 · Базовый срез `B1` (`aec_building_v1`) и `B2` (`mech_assembly_v1`) ДО изменений движка

Базовый коммит кода: `a38ed25` (`main` → ветка `w9/complex-engineering-core`).
Окружение: standalone Linux (`AiDwgCore` net8.0 — 176 self-test groups, Qt 6.4.2 offscreen, `AiCoreTwinTests`).
Артефакты (в `.gitignore`): `artifacts/qa/w9_baseline/b1_aec/` и `artifacts/qa/w9_baseline/b2_mech/`.

## Эталонные пакеты и eval-кейсы
- `examples/bench_b1_aec_house/` (`aec_building_v1`, `2026-ИЖС-01`): чистое ТЗ без `.json` и без имён инструментов.
- `examples/bench_b2_mech_module/` (`mech_assembly_v1`, `МПМ-01`): чистое ТЗ без `.json` и без имён инструментов.
- `AiEvalEngine`: добавлены кейсы `w9_b1_aec_house`, `w9_b2_mech_module` и пресет `w9_benchmarks` (существующий `bench_house` не изменён).

## Сводка базовых метрик (ДО изменений W9)

| Метрика | `B1` (`aec_building_v1`) | `B2` (`mech_assembly_v1`) |
|---|---|---|
| Итог `AiEvalEngine` | **FAIL (3 / 5)** | **FAIL (4 / 5)** |
| Время детерминированной генерации | `23 323 мс` | `2 484 мс` |
| Листы / артефакты | 15 листов (11 DWG, IFC4, 16-стр. PDF, XLSX, DOCX) | 1 DWG (`MPM-01_SB.dwg`), STEP AP214 (5 тел), XLSX |
| `DrawingQualityScorer` (мин. по листам) | `97` (`paper_space_collisions = 0`) | `100` (`paper_space_collisions = 0`) |
| Сети / 3D-трассы на профильном DWG | **`false`** (дефект **T4**: `P_B1_MAIN`, `P_K1_MAIN`, `T_SINK_1` отсутствуют на `VK_L1_Plan.dwg`) | **`false`** (`ports = 0`, `routes_3d = 0`) |
| Конструктивные классы в IFC4 (`Footing`/`Column`/`Beam`/`Member`) | **`0`** | Н/П |
| Валидация STEP AP214 | Н/П | `5` тел, `massKg = 7309.47` (упрощённые параллелепипеды/цилиндр без трубопроводной обвязки) |
| Коллизии / проверка 3D-ограничений | Не выполняется (`constraints` не проверяются) | Не выполняется (`ports`/`constraints` не поддерживаются) |
| Очередь `interface_requests[]` / `apply_twin_patch` | Отсутствует | Отсутствует |

## Визуальный осмотр базовых рендеров (PNG)

### `B1` (`artifacts/qa/w9_baseline/b1_aec/`)
- **`2026-ИЖС-01_BIM_iso_sw.png`** — чистый 3D-рендер 2-этажного дома с двускатной кровлей и окнами; конструктивные элементы (колонны/балки/фундамент/стропила) и инженерные сети в кадре отсутствуют.
- **`VK_L1_Plan.png`** — подтверждает дефект **T4**: на плане `2026-ИЖС-01-ВК` нет линий трубопроводов `P_B1_MAIN`/`P_K1_MAIN` и прибора `T_SINK_1`. Дополнительно заметны наложения подписей помещений (`«Санузел 1 эт.»` пересекает наружную стену, `«Холл 1 эт. + лестница»` накладывается на стену `Б` и лестницу), перенос `GRP_BUILDI\nNG` в таблице.

### `B2` (`artifacts/qa/w9_baseline/b2_mech/`)
- **`MPM-01_Skid_iso_sw.png`** — 3D-рендер пяти отдельных тел (рама, насос, теплообменник, ресивер, шкаф) без трубопроводной/кабельной обвязки и фланцевых портов.
- **`MPM-01_SB.png`** — критический архитектурный пробел текущего `AiMechAssemblyProjector`: скид `2400×1400×1600 мм` спроецирован по соосному шаблону редуктора (`4545,6 мм` по горизонтали), без вида сверху/сбоку по реальным 3D-координатам, без портов и 3D-трасс. Также заметно наложение вертикальных размерных текстов (`490 / 10 / 490`) и обрезка строки `«Теплообменник кожух...»` в спецификации.

## Команды воспроизведения
```bash
bash tools/verify_linux.sh --fast --no-cad --target AiCore --target AiCoreTwinTests \
  --test AiCoreTwinTests:testW9R001DualBenchmarkPackagesAndBaselineEval
```
