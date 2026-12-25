# AiCore / EngiCore · Регламент автономного режима `/goal` и долгой последовательной работы

Документ описывает, как запускать длинную последовательную доработку проекта через `/goal` (локально или в облачном агенте) с опорой на автоматическую проверку **GitHub Actions Windows CI** (`.github/workflows/ci-windows.yml`).

> **Активная очередь — Волна 3 (`W3-01..W3-18`):** полная спецификация, протокол суточного оркестратора, контрольные ворота CI и таблица статусов находятся в [docs/GOAL_WAVE3_UNIVERSAL_ACI.md](GOAL_WAVE3_UNIVERSAL_ACI.md) (ветка `goal/wave3-universal-aci`).

---

## 1. Как работает конвейер последовательных задач

В одном длинном автономном прогоне агент **не делает всё в одну кучу**, а идёт строго по таблице очереди ниже (`GOAL_QUEUE`) — **одна карточка за шаг**:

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
     1) Делает атомарный коммит по карточке в ветку `goal/<stream>` (например `goal/wave2-orch-bench` — в `.github/workflows/ci-windows.yml` push-триггер включён на `main`, `feat/**` и `goal/**`) и пушит (`git push origin <branch>`).
     2) Если в окружении агента настроен `gh` CLI (`gh run list` / `gh run watch --exit-status`), он **дожидается результата Windows CI** в реальном времени; при падении скачивает упавший шаг (`gh run view <id> --log-failed`), исправляет ошибку, коммитит и пушит снова.
     3) Когда CI зелёный (или на Windows прошёл `verify.ps1 -Mode All`), отмечает карточку `[x]` с хэшем коммита и **без остановки переходит к следующей карточке**.
5. **Правило предохранителя (Circuit Breaker)**:
   - Максимум **3 попытки** исправить одну и ту же ошибку сборки или теста в рамках одной карточки.
   - Если после 3 попыток карточка не проходит CI: пометить её `[!] BLOCKED (<причина и ссылка на run/лог>)`, откатить сломанный незакоммиченный дифф (или оставить в отдельной ветке), зафиксировать статус и либо перейти к следующей *независимой* карточке, либо остановиться с отчётом пользователю.
   - **В `main` попадают только коммиты, прошедшие зелёный `verify.ps1 -Mode All`.**

---

## 2. Последовательная очередь `/goal` — Волна 2 (`GOAL_QUEUE`)

Правило чтения для агента: выполняй сверху вниз. Статус `[x]` — готово, `[~]` — в работе, `[ ]` — свободно, `[!]` — заблокировано.

| Порядок | ID | Статус | Зависимости | Задача и критерий приёмки (DoD) | Основные файлы |
|---:|---|---|---|---|---|
| 1 | `PORT01` | `[x]` (`5852625`) | — | Кроссплатформенная миграция `dwg_core` с `.NET Framework 4.8` + `System.Drawing` (GDI+) на `.NET 8` (SDK-style csproj) + `SkiaSharp` (замена `GdiPlusCanvas.cs` и остальных 5 файлов с `System.Drawing`: `DwgRenderer.cs`, `DwgDiffer.cs`, `AlbumPublisher.cs`, `PdfMerger.cs`, `ProjectCoordinator.cs`) без потери качества PNG/PDF и совместимости `ACadSharp`. В `tools/verify.ps1` поддержать авто-сборку через `dotnet build -f net8.0` при наличии .NET 8 SDK с безопасным fallback на `net48` MSBuild (multi-targeting `net8.0;net48`), чтобы локальная Windows-сборка не сломалась без установленного .NET 8 SDK. В `.github/workflows/ci-windows.yml` добавить `actions/setup-dotnet@v4` (`8.0.x`) и быстрый Linux-джоб `ubuntu-latest` для сборки и прогона всех `109+` CAD self-test групп под Linux. *(Уточнение: также проверить оффлайн NuGet-кэш для `verify.ps1 -PackageSource` и работу локальных путей/кодировок.)* | `dwg_core/AiDwgCore.csproj`, `dwg_core/Rendering/`, `dwg_core/DwgRenderer.cs`, `dwg_core/Diff/DwgDiffer.cs`, `dwg_core/Spatial/ProjectCoordinator.cs`, `tools/verify.ps1`, `.github/workflows/ci-windows.yml` |
| 2 | `UI04-3D-TWIN` | `[x]` (`15cd1ae`) | `BIM3D03`, `SYNC04-UI` | Видимая интеграция 3D/Twin в Agent-First GUI `AiEngineer`: открытие `.ifc` файлов из проводника и карточек чата во встроенном `AiIfc3dViewerWidget` (с переключением этажей и изометрией), индикатор/кнопка статуса `Project Twin` и «Проверить синхронизацию» для прикреплённой папки, а также сохранение фильтров и визуальное A/B-сравнение PNG-рендеров в `AiEvalDialog` (`UI04`). Покрыть тестом в `tests/tst_AiDrawingUi.cpp` и слотом в `tools/verify.ps1`. | `app/AiStandaloneMainWindow.*`, `app/AiWorkspaceExplorer.*`, `src/ui/AiChatSessionPane.*`, `src/ui/AiIfc3dViewerWidget.*`, `src/ui/AiEvalDialog.*`, `tests/tst_AiDrawingUi.cpp`, `tools/verify.ps1` |
| 3 | `PILOT-E2E` | `[x]` (`6719864`) | `SYNC05-AEC`, `BIM3D01–BIM3D03`, `CADX02` | Полный сквозной сценарий пилота двухэтажного дома (`examples/house_2f_pilot/`): привести все 6 шагов в `examples/house_2f_pilot/00_Brief/01_prompts_playbook.md` к актуальному конвейеру (`build_dwg_from_twin`, `project_2d_elevations_and_sections`, `build_ifc_from_twin`, `slice_ifc_to_2d`, `propagate_project_changes`, `publish_dwg_album`) + добавить детерминированный E2E-тест в `tests/tst_AiTwin.cpp` (`project_twin.example.json` → AR1/AR2 DWG + Разрез/Фасад DWG + IFC4 + 3D PNG + `audit_ifc_model` + `DrawingQualityScorer >= 85` + `0` `door_swing_conflict` + `check_project_sync` `IN_SYNC`). | `examples/house_2f_pilot/00_Brief/01_prompts_playbook.md`, `tests/tst_AiTwin.cpp`, `tools/verify.ps1` |
| 4 | `SYNC05-MECH` | `[x]` (`4e1d7c5`) | `SYNC05-CORE` | Второй реальный отраслевой проектор **`mech_assembly_v1`** поверх универсального `AiLayout2dEngine` / `UniversalLayout2dRenderer`: детерминированная генерация 2D-чертежа сборочного узла/детали по ЕСКД/ISO/ASME (главный вид + вид сбоку/разрез, осевые линии, цепочки размеров, зоны зазоров `ClearanceEnvelope` и таблица спецификации), подтверждающая универсальность ядра. Покрыть тестами в `tests/tst_AiTwin.cpp` + `dwg_core/Tests/DwgCoreSelfTests.cs` + `tools/verify.ps1`. | `src/core/twin/AiTwinDwgProjector.*`, `src/core/twin/AiLayout2dEngine.*`, `dwg_core/Builder/`, `tests/tst_AiTwin.cpp`, `tools/verify.ps1` |
| 5 | `ORCH01` | `[x]` (`081b6c4`) | `ENG05`, `ENG09` | Детерминированные инженерные расчётчики в `AiCalcRegistry` + инструменты агента: расчёт теплопотерь ограждений и мощности радиаторов, нагрузок и падения напряжения ЭОМ по группам, гидравлический подбор диаметров ОВ/ВК и предварительный подбор сечений балок/стропил/фундамента с явной маркировкой границ применимости *(«предварительный подбор; требует проверки конструктором/МКЭ»)* и ссылкой на норматив. Покрыть тестами в `tests/tst_AiEng.cpp` + `tools/verify.ps1`. | `src/core/engineering/AiCalcRegistry.*`, `src/core/AiAgentToolSchemas.cpp`, `src/core/AiAgentService.cpp`, `tests/tst_AiEng.cpp`, `tools/verify.ps1` |
| 6 | `ORCH02` | `[x]` (`918a0fd`) | `SYNC01–04`, `AG11`, `ORCH01` | Режим «Проектная команда» в `AiSpecialistDelegator` + кнопка/сценарий запуска из `AiChatSessionPane`: ГИП-оркестратор декомпозирует задачу поверх общего `project_twin.json` и запускает изолированные короткие контексты субагентов дисциплин (`АР`, `КР`, `ЭОМ/ОВ/ВК`, `Нормоконтролёр`) с финальной сборкой результата. Покрыть тестами в `tests/tst_AiAgent.cpp` / `tests/tst_AiDrawingUi.cpp` + `tools/verify.ps1`. | `src/core/runtime/AiSpecialistDelegator.*`, `src/core/AiAgentService.*`, `src/ui/AiChatSessionPane.*`, `tests/tst_AiAgent.cpp`, `tools/verify.ps1` |
| 7 | `BENCH01–BENCH03` | `[x]` (`3a13618`) | `SYNC05-MECH`, `CADX01-2D` | Добавить в `AiEvalEngine` и UI Диагностики сложные CAD-бенчмарки: многовидовой сборочный узел `dwg_complex_assembly_multiview` (`BENCH01`), многолистовую хирургическую правку `dwg_complex_multilayout_surgical_edit` (`BENCH02`) и пресет `cad_hard` (`BENCH03`) для A/B-сравнения моделей и CLI-подписок. Покрыть тестами в `tests/tst_AiCore.cpp` + `src/ui/AiEvalDialog.*` + `tools/verify.ps1`. | `src/core/AiEvalEngine.*`, `src/ui/AiEvalDialog.*`, `tests/tst_AiCore.cpp`, `tools/verify.ps1` |
| 8 | `ORCH03` | `[x]` (`03450f5`) | `ORCH02`, `BENCH03`, `PILOT-E2E` | Сквозной эталонный бенчмарк `BENCH_HOUSE` («Вертикальный срез двухэтажного дома») в `AiEvalEngine`: объективная оценка комплекта (DWG + IFC + XLSX + DOCX + PDF + sync, 0 `door_swing_conflict`, `DrawingQualityScorer >= 85`). Покрыть тестами в `tests/tst_AiCore.cpp` + `tools/verify.ps1`. | `src/core/AiEvalEngine.*`, `examples/house_2f_pilot/`, `tests/tst_AiCore.cpp`, `tools/verify.ps1` |
| 9 | `BIM3D04` | `[x]` (`ba1afeb`) | `SYNC05-MECH`, `GLOB03` | Опциональный адаптер машиностроительного 3D (`STEP`/`IGES`) через внешний headless FreeCAD/OpenCASCADE CLI при наличии в системе — без обязательных тяжёлых C++-зависимостей, с честной диагностикой и чистым отказом при отсутствии адаптера. Покрыть mock-адаптером в `tests/tst_AiEng.cpp` + `tools/verify.ps1`. | `src/core/AiCadOfficeEngine.*`, `src/core/AiAgentToolSchemas.cpp`, `tests/tst_AiEng.cpp`, `tools/verify.ps1` |

---

## Архив: Волна 1 (завершена в `origin/goal/p6-p9-queue` `84e301d` и влита в `main`)

| Порядок | ID | Статус | Коммит ветки | Что выполнено |
|---:|---|---|---|---|
| 1 | `INT-P1` | `[x]` | `5d10bac` | Влитие `origin/feat/p1-agent-ui` (`UI01–UI03`), разрешение конфликтов в `AiChatSessionPane.*` и `tst_AiDrawingUi.cpp`. |
| 2 | `SYNC04-UI` | `[x]` | `f2b3b6a` | Авто-инжект компактного дайджеста `project_twin.json` и статуса синхронизации при прикреплении папки. |
| 3 | `SYNC05-CORE` | `[x]` | `22b7689` | Универсальный Слой 1 (`AiLayout2dEngine`, `UniversalLayout2dRenderer`: `DatumGrid`, `BoundaryElement`, `ClearanceEnvelope`, `DimensionChain`, `AnnotationPlacer`, `SheetComposer`). |
| 4 | `SYNC05-AEC` | `[x]` | `c994304` | Доменный проектор `aec_building_v1` (`AiTwinDwgProjector`) и инструмент `build_dwg_from_twin`. |
| 5 | `CADX01-2D` | `[x]` | `1d3f899` | Универсальные 2D-инварианты в `DrawingQualityScorer` и `AiDwgEngine` (наезд текста, размеры, дуги зазоров/дверей, штриховки, лист). |
| 6 | `SYNC06` | `[x]` | `35b10ec` | Обратный мост `extract_twin_from_dwg` (`TwinDwgExtractor` + `AiTwinDwgExtractor`) для унаследованных DWG. |
| 7 | `SYNC03-APPLY` | `[x]` | `d61bd6f` | `propagate_project_changes` на базе `buildCascadePlan` со слиянием `IR_*`, сохранением пользовательских слоёв через `AiDraftTransaction` и пакетным Plan Review. |
| 8 | `GLOB01–GLOB05` | `[x]` | `9f70259` | Слоёный системный промпт (`AiDomainGuide`), фильтрация инструментов по профилю, профили ISO 5457 / ASME Y14 в `dwg_core` и `HOST_INTEGRATION_C01.md`. |
| 9 | `CADX02–CADX04` | `[x]` | `19f7f8f` | Генератор 2D-разрезов/фасадов, каталог блоков ГОСТ/ISO/ASME и полировка интерактивного редактора чертежей `AiDrawingMarkupDialog`. |
| 10 | `BIM3D01–BIM3D03` | `[x]` | `7e1bbe7` | Чистый C++20 `AiIfcBuilder` (IFC4), 2D-слайсер `AiIfc2dSlicer`, мультиракурсный Vision-рендер `AiIfc3dSceneRenderer` и виджет `AiIfc3dViewerWidget`. |

---

## 3. Где лучше запускать `/goal` и почему

1. **Для C++/Qt/C# задач (очередь выше) быстрее всего запускать `/goal` локально на этой Windows-машине**:
   - Локальный `verify.ps1 -Mode All` проходит за 3–4 минуты и даёт полный лог MSVC/Qt/CTest прямо в контекст агента без ожидания облачной очереди.
   - Каждый успешный шаг коммитится и пушится в `main` — утром можно сразу открыть свежий `AiEngineer.exe`.
2. **В облачном агенте Antigravity (`goal/wave2-orch-bench`)**:
   - Используйте ветку **`goal/wave2-orch-bench`** (на `goal/**` в `.github/workflows/ci-windows.yml` автоматически запускается полный `EngiCore Windows CI`).
   - Как показал успешный ночной прогон Волны 1 (`10/10` карточек с зелёным Windows CI), цикл `commit → push → gh run watch --exit-status → gh run view --log-failed → фикс` отрабатывает полностью автономно, но занимает больше времени из-за ожиданий раннера (~10–15 мин на пуш).

---

## 4. Готовый промт для запуска `/goal` (Волна 2)

Выберите `/goal` из меню слеш-команд (`/` -> `goal`) в новом чистом чате и вставьте этот текст:

```text
Работай строго в автономном последовательном режиме по документу docs/AUTONOMOUS_GOAL_PLAYBOOK.md (раздел «Волна 2 — GOAL_QUEUE») и AGENTS.md.
В облачной среде работай в ветке goal/wave2-orch-bench (от origin/main) и не мержи в main без зелёного Windows CI.

Алгоритм на каждую карточку очереди сверху вниз (начиная с первой [ ] с выполненными зависимостями):
1. Переведи карточку в [~] в docs/AUTONOMOUS_GOAL_PLAYBOOK.md.
2. Реализуй изменения в строгих границах карточки, обнови CMakeLists.txt / *.pri / *.csproj и добавь регрессионные тесты (успех, ошибка входа, граничный случай) + обязательные слоты в tools/verify.ps1.
3. Проверь гигиену (git diff --check) и отсутствие незавершённых процессов AiEngineer.exe/AiDwgCore.exe, затем выполни полную проверку:
   - На Windows: powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All -PackageSource "$env:USERPROFILE\.nuget\packages"
   - На облачном агенте Linux: запушь ветку goal/wave2-orch-bench и дождись результата EngiCore Windows CI через gh run watch --exit-status (при падении читай gh run view <id> --log-failed и чини).
4. Не более 3 попыток на одну и ту же ошибку; если за 3 попытки не исправлено — пометь карточку [!] BLOCKED с причиной и переходи к следующей независимой карточке или остановись с отчётом.
5. При 100% прохождении (0 failed, 0 skipped): обнови статус карточки на [x] с коротким хэшем коммита, закоммить и запушь в origin/goal/wave2-orch-bench (или origin/main при локальном зелёном -Mode All).
6. Не останавливайся между карточками — сразу бери следующую [ ] из GOAL_QUEUE, пока не завершится вся Волна 2. В конце выдай полную сводку по карточкам, коммитам и результатам проверок.
```
