# AiCore / EngiCore · Регламент автономного режима `/goal` и долгой последовательной работы

Документ описывает, как запускать длинную последовательную доработку проекта через `/goal` (локально или в облачном агенте) с опорой на автоматическую проверку **GitHub Actions Windows CI** (`.github/workflows/ci-windows.yml`).

---

## 1. Как работает конвейер последовательных задач

В одном длинном автономном прогоне агент **не делает всё в одну кучу**, а идёт строго по таблице очереди ниже — **одна карточка за шаг**:

1. Берёт первую невыполненную карточку `[ ]` с закрытыми зависимостями и переводит её в `[~]`.
2. Реализует код и регрессионные тесты строго в границах карточки (`CMakeLists.txt`, `src/core/AiCore.pri`, `src/ui/AiCoreUi.pri`, `dwg_core/AiDwgCore.csproj`, `tools/verify.ps1`).
3. Проверяет гигиену (`git diff --check`, отсутствие временных файлов `build_*`/`artifacts/`).
4. **Прогон верификации**:
   - **На Windows-машине (локальный `/goal`)**: сразу запускает
     ```powershell
     powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All -PackageSource "$env:USERPROFILE\.nuget\packages"
     ```
     (полный прогон C# + C++ Desktop + Headless занимает ~3–4 минуты). При падении чинит и повторяет до `0 failed, 0 skipped`.
   - **На облачном агенте (Linux + GitHub Actions)**: локально на Linux доступны лишь статические проверки / чтение кода (Qt 6.10 MSVC + `.NET Framework 4.8` собираются только на Windows-раннере GitHub). Поэтому агент:
     1) Делает атомарный коммит по карточке в ветку `goal/<stream>` (или `feat/<stream>` — в `.github/workflows/ci-windows.yml` push-триггер включён на `main`, `feat/**` и `goal/**`) и пушит (`git push origin <branch>`).
     2) Если в окружении агента настроен `gh` CLI (`gh run list` / `gh run watch --exit-status`), он **дожидается результата Windows CI** в реальном времени; при падении скачивает упавший шаг (`gh run view <id> --log-failed`), исправляет ошибку, коммитит и пушит снова.
     3) Когда CI зелёный (или на Windows прошёл `verify.ps1 -Mode All`), отмечает карточку `[x]` с хэшем коммита и **без остановки переходит к следующей карточке**.
5. **Правило предохранителя (Circuit Breaker)**:
   - Максимум **3 попытки** исправить одну и ту же ошибку сборки или теста в рамках одной карточки.
   - Если после 3 попыток карточка не проходит CI: пометить её `[!] BLOCKED (<причина и ссылка на run/лог>)`, откатить сломанный незакоммиченный дифф (или оставить в отдельной ветке), зафиксировать статус и либо перейти к следующей *независимой* карточке, либо остановиться с отчётом пользователю.
   - **В `main` попадают только коммиты, прошедшие зелёный `verify.ps1 -Mode All`.**

---

## 2. Последовательная очередь `/goal` (`GOAL_QUEUE`)

Правило чтения для агента: выполняй сверху вниз. Статус `[x]` — готово, `[~]` — в работе, `[ ]` — свободно, `[!]` — заблокировано.

| Порядок | ID | Статус | Зависимости | Задача и критерий приёмки (DoD) | Основные файлы |
|---:|---|---|---|---|---|
| 1 | `INT-P1` | `[ ]` | — | Влить облачную ветку `origin/feat/p1-agent-ui` (`c8f0fb7`: `UI01–UI03` — Agent-First окно, `AiWorkspaceExplorer`, доработки `AiCliSubscriptionBackend`, контекстные артефакты). Аккуратно объединить изменения в `AiChatSessionPane.*` и `tst_AiDrawingUi.cpp` поверх текущего `main` (`2cf88c1`), не потеряв сворачиваемую панель прикреплений, отложенное ревью плана, дедупликацию превью и сохранение в прикреплённые папки. Прогнать `-Mode All` (`0` failed/skipped). | `app/*`, `src/ui/*`, `src/core/AiCliSubscriptionBackend.*`, `tests/tst_AiDrawingUi.cpp`, `tools/verify.ps1` |
| 2 | `SYNC04-UI` | `[ ]` | `SYNC01` | Автоматически искать `project_twin.json` при прикреплении папки в `AiChatSessionPane` (`AiProjectTwinSync::findProjectTwinInFolder` + `generateProjectDigest`) и добавлять компактный дайджест (~1–2k токенов) + статус `check_project_sync` в контекст чата. Добавить тест в `tst_AiDrawingUi.cpp` и слот в `tools/verify.ps1`. | `src/ui/AiChatSessionPane.cpp`, `src/core/twin/AiProjectTwinSync.*`, `tests/tst_AiDrawingUi.cpp` |
| 3 | `SYNC05-CORE` | `[ ]` | `SYNC01–02` | Реализовать **Слой 1 — универсальный движок 2D-компоновки** (отраслево-нейтральный): `DatumGrid` (сетки осей/уровней/баз), `BoundaryElement` (контуры, толщины, штриховки), `ClearanceEnvelope` (общие зоны зазора/открывания), `DimensionChain` (вынос размерных цепей наружу ярусами без наложений), `AnnotationPlacer` (раскладка марок/выносок без пересечения с геометрией) и `SheetComposer` (автомасштаб и центрирование на листе над штампом). Покрыть тестами в `AiCoreTwinTests` и/или `AiDwgCore` self-test. | `src/core/twin/`, `dwg_core/Builder/`, `tests/tst_AiTwin.cpp` |
| 4 | `SYNC05-AEC` | `[ ]` | `SYNC05-CORE` | Реализовать **Слой 2 — доменный проектор `aec_building_v1`** (детерминированная генерация 2D-плана DWG из валидированного `project_twin.json` поверх Слоя 1) и подключить инструмент `build_dwg_from_twin` (или режим в `AiAgentService`). Обновить промт №1 в `examples/house_2f_pilot/00_Brief/01_prompts_playbook.md`, чтобы пилот дома строился через `project_twin.json` → `validate_project_twin` → `build_dwg_from_twin` (и добавить регрессионный тест без пересечений дверей и внутренних размерных цепей на плане). | `src/core/twin/`, `src/core/AiAgentService.cpp`, `dwg_core/Builder/`, `examples/house_2f_pilot/00_Brief/01_prompts_playbook.md` |
| 5 | `CADX01-2D` | `[ ]` | — | Для сценария точечного редактирования существующих чужих DWG (без `project_twin.json`): добавить в `DrawingQualityScorer` (`dwg_core`) универсальные 2D-инварианты — пересечение текстовых аннотаций с геометрией, размерные цепи внутри плотного контура при наличии свободного места снаружи, незамкнутые штриховки, пересечение дуговых зон открывания/зазоров (`ARC` 90° радиусом 400–1500 мм) со стенами/линиями, смещение вида к краю рамки листа. Покрыть `dwg_core` self-test + C++ тестом. | `dwg_core/`, `src/core/AiDwgEngine.cpp`, `tests/tst_AiCore.cpp` |
| 6 | `SYNC06` | `[ ]` | `SYNC02` | Обратный мост `extract_twin_from_dwg`: извлечение сетки осей (`datums`), замкнутых контуров/помещений, вставок блоков и таблиц из существующего DWG в частичный `project_twin.json` для увязки нескольких готовых листов через `check_project_sync`. Покрыть тестами в `tst_AiTwin.cpp`. | `dwg_core/`, `src/core/twin/`, `src/core/AiAgentService.cpp`, `tests/tst_AiTwin.cpp` |
| 7 | `SYNC03-APPLY` | `[ ]` | `SYNC02`, `SYNC05-AEC` | Завершить UI/DWG-хуки `SYNC03`: инструмент `propagate_project_changes` на базе `buildCascadePlan` с сохранением пользовательских слоёв (не-`IR_*`) через `AiDraftTransaction` и единым пакетом действий в Plan Review. | `src/core/twin/AiProjectTwinSync.*`, `src/core/artifacts/AiDraftTransaction.*`, `src/ui/AiChatSessionPane.cpp` |
| 8 | `GLOB01–GLOB05` | `[ ]` | — | Слоёный системный промпт, фильтрация инструментов по профилю стандарта/хоста (`RU_GOST`, `ISO`, `ASME`), форматы листов ISO 5457 / ASME Y14 в `dwg_core`. (См. `docs/roadmap/NEXT_GENERATION.md`). | `src/core/`, `src/core/intl/`, `dwg_core/Builder/` |
| 9 | `CADX02–CADX04` | `[ ]` | `SYNC05-AEC`, `INT-P1` | Полуавтоматическая генерация 2D-разрезов и 4 фасадов по `project_twin.json` + полировка интерактивного редактора чертежей в GUI. | `dwg_core/Builder/`, `src/ui/AiDrawingScene.*`, `src/ui/AiDrawingMarkupDialog.*` |
| 10 | `BIM3D01–BIM3D03` | `[ ]` | `SYNC01`, `ENG01–04` | Чистый C++20 `IfcBuilder` (экспорт `project_twin.json` в валидный IFC4), 2D-нарезка планов/разрезов из IFC и встроенный 3D-просмотрщик. | `src/core/AiBimEngine.*`, `src/core/engineering/`, `src/ui/` |

---

## 3. Где лучше запускать `/goal` и почему

1. **Для C++/Qt/C# задач (очередь выше) лучше запускать `/goal` локально на этой Windows-машине** (например, перед сном):
   - Локальный `verify.ps1 -Mode All` проходит за 3–4 минуты и даёт полный лог MSVC/Qt/CTest прямо в контекст агента без ожидания облачной очереди и без необходимости настраивать доступ облачного агента к GitHub Actions API.
   - Каждый успешный шаг коммитится и пушится в `main` — утром можно сразу открыть свежий `AiEngineer.exe` или посмотреть историю коммитов и отчёт в `docs/AUTONOMOUS_GOAL_PLAYBOOK.md`.
2. **Облачный агент в GitHub полезен для**:
   - Изолированных задач без завязки на локальный GUI (`SYNC05-CORE`, `CADX01-2D`, `GLOB01–GLOB05`) в ветке `goal/<name>`, где каждый push автоматически проверяется workflow `EngiCore Windows CI` (`.github/workflows/ci-windows.yml`).
   - Главное правило при облачной работе: если облачный агент не видит статус GitHub Actions сам (нет `gh` CLI в его песочнице), ставьте ему **1–2 карточки за запуск** в отдельной ветке `goal/<id>`, чтобы не наслоить 5 коммитов поверх первой сломанной сборки. А если `gh` CLI подключён — он может крутить цикл «код → commit → push → `gh run watch` → фикс или переход к следующей карточке» вплоть до конца очереди.

---

## 4. Готовый промт для запуска `/goal`

Скопируйте и отправьте после вызова `/goal`:

```text
Работай строго в автономном последовательном режиме по документу docs/AUTONOMOUS_GOAL_PLAYBOOK.md (раздел GOAL_QUEUE) и AGENTS.md.

Алгоритм на каждую карточку очереди сверху вниз (начиная с первой [ ] с выполненными зависимостями):
1. Переведи карточку в [~] в docs/AUTONOMOUS_GOAL_PLAYBOOK.md.
2. Реализуй изменения в строгих границах карточки, обнови CMakeLists.txt / *.pri / *.csproj и добавь регрессионные тесты (успех, ошибка входа, граничный случай) + слоты в tools/verify.ps1.
3. Проверь отсутствие блокирующих процессов AiEngineer.exe/AiDwgCore.exe, затем выполни полную проверку:
   powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All -PackageSource "$env:USERPROFILE\.nuget\packages"
   (Если ты работаешь в облачной Linux-среде с gh CLI — запушь ветку goal/... и дождись результата через gh run watch --exit-status; в main не мержи при красном CI.)
4. При ошибке исправь и перепроверь (не более 3 попыток на одну проблему; если за 3 попытки не исправлено — пометь карточку [!] BLOCKED с причиной и переходи к следующей независимой карточке или остановись с отчётом).
5. При 100% прохождении (0 failed, 0 skipped): проверь git diff --check, обнови статус карточки на [x] с коротким хэшем, сделай отдельный коммит с ID карточки и запушь в origin.
6. Не останавливайся между карточками — сразу бери следующую [ ] из GOAL_QUEUE, пока не закончится очередь или не упрёшься в [!] BLOCKED. В конце дай сводку по всем выполненным карточкам, коммитам и результатам проверок.
```
