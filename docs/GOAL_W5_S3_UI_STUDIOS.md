# AiCore / EngiCore · Волна 5, Поток 3: `AiChatSessionPane` Modular Decomposition & Interactive PDF/3D Diff Studios (`W5-3-01..W5-3-05`)

Энергонезависимая память автономного оркестратора `/goal` для ветки `goal/w5-ui-refactor-and-studios` (базовый коммит `origin/main` `14640e8`).
Перед стартом каждой карточки перечитывать её спецификацию с диска.

## Железная граница параллельной работы (Поток W5-3)

- **Разрешено редактировать/создавать ТОЛЬКО:**
  - `src/ui/AiChatSessionPane.h`, `src/ui/AiChatSessionPane.cpp` + модульные файлы реализации `src/ui/AiChatSessionPane*.cpp` (и при необходимости внутренний заголовок `src/ui/AiChatSessionPaneInternal.h`, синхронно зарегистрированный в `CMakeLists.txt` и `src/ui/AiCoreUi.pri`, без включения в `AiChatDockWidget.h`)
  - `src/ui/AiOfficeStudioWidget.h`, `src/ui/AiOfficeStudioWidget.cpp`
  - `src/ui/AiPlanReviewDialog.h`, `src/ui/AiPlanReviewDialog.cpp`
  - `src/ui/AiCoreUi.pri` + синхронное обновление списка `AICORE_UI_SOURCES` (и при необходимости `AICORE_UI_HEADERS`) в `CMakeLists.txt`
  - `tests/tst_AiDrawingUi.cpp`
  - `tools/verify.ps1` (ТОЛЬКО расширение списка `$uiSlots` при добавлении новых слотов `AiCoreUiTests`, если требуется в `W5-3-05`)
  - `docs/GOAL_W5_S3_UI_STUDIOS.md`
- **СТРОГО НЕ ТРОГАТЬ:**
  - `src/ui/AiChatDockWidget.{h,cpp}` (публичный заголовок заморожен SDK ABI-контрактом `S1-01`), `app/**`, `src/core/**`, `dwg_core/**`, `README*`, `.github/workflows/**`.

## Таблица очереди (`GOAL_QUEUE`)

| Порядок | ID | Статус | Коммит | Зависимости | Краткое название |
|---:|---|---|---|---|---|
| 1 | `W5-3-01` | `[x]` | `6add167` | — | Модульная декомпозиция `AiChatSessionPane.cpp` (16 325 строк → 4 единицы компиляции < 5 000 строк каждая) |
| 2 | `W5-3-02` | `[x]` | `c5e5acf` | `W5-3-01` | Очистка и унификация legacy-ветки цикла чата в `AiChatSessionPaneRunner.cpp` *(Ворота CI #1)* |
| 3 | `W5-3-03` | `[x]` | `ff171f6` | `W5-3-01` | Апгрейд вкладки PDF в `AiOfficeStudioWidget` (Redline-Diff PDF, экспорт таблиц PDF → `.xlsx`, векторный PDF → `.dxf`) |
| 4 | `W5-3-04` | `[x]` | `9272eef` | `W5-3-01` | Визуальное сравнение `Было → Стало` для `.pdf` и 3D-моделей (`.ifc`/`.step`/`.stl`/`.obj`) в `AiPlanReviewDialog` |
| 5 | `W5-3-05` | `[x]` | `18179f2` | `W5-3-03`, `W5-3-04` | Регрессионные UI-тесты в `AiCoreUiTests` (`tests/tst_AiDrawingUi.cpp`) и финальная сдача *(Финальные ворота CI)* |

---

## Спецификации карточек

### W5-3-01 · Модульная декомпозиция `AiChatSessionPane.cpp`
- **Цель:** без изменения публичного API `AiChatSessionPane` разбить 16 325-строчный монолит на 4 логические единицы компиляции `< 5 000` строк каждая:
  - `src/ui/AiChatSessionPane.cpp` — конструктор, построение UI, темы, настройки, управление сессией и пользовательский ввод;
  - `src/ui/AiChatSessionPaneRunner.cpp` — запуск и обработка событий `AiAgentRunner`, стриминг, телеметрия, `QUOTA01` CLI resume, обработка ошибок;
  - `src/ui/AiChatSessionPaneStaging.cpp` — `PlanStaging`, синхронизация `AiWorkspaceOverlay`, хост-действия СЭД, вызов `AiPlanReviewDialog` и 1-клик откат (`TurnFileRollbackJournal`);
  - `src/ui/AiChatSessionPaneArtifacts.cpp` — извлечение карточек файлов и превью инструментов, версионирование `v1/v2` в `mDeliverablesBar`, галерея изображений, экспорт диалога в Word/Markdown и контекстное открытие артефактов.
- Синхронно обновить `src/ui/AiCoreUi.pri` и `CMakeLists.txt` (`AICORE_UI_SOURCES` + `AICORE_UI_HEADERS` если заводится `AiChatSessionPaneInternal.h`).
- Проверить `AiCoreSdkTests` (`testDockWidgetPublicHeaderIsolation`), `AiCoreUiTests`, `AiCoreWave4Tests`, `AiCoreTests`.

### W5-3-02 · Очистка и унификация legacy-ветки цикла чата в `AiChatSessionPaneRunner.cpp`
- **Цель:** ревизия оставшихся старых веток не-`AiAgentRunner` цикла внутри `AiChatSessionPaneRunner.cpp`; устранение расходящихся дублей обработки `deliverables`, `TurnFileRollbackJournal` и `PlanStaging`; удаление реально недостижимого мёртвого кода при сохранении всех тестовых хуков для `AiCoreTests` и `AiCoreUiTests`.
- **Ворота CI #1:** `bash ./tools/verify_linux.sh --all`, push ветки и 100% зелёный `EngiCore Windows CI`.

### W5-3-03 · Апгрейд вкладки PDF в `AiOfficeStudioWidget`
- **Цель:** расширить вкладку PDF в `AiOfficeStudioWidget` с сохранением 100% обратной совместимости (`loadPdfFile`, `selectPdfPageIndex`, `pdfPageCount`, `pdfPageText`):
  - превью отрендеренной страницы PDF, распознанные поля штампа (`titleBlockFields`) и структурированные таблицы страницы (`structuredTables`) с кнопкой и методом `exportPdfTablesToExcel(outXlsxPath)` через `AiExcelProEngine::buildExcelPro`;
  - режим сравнения со второй ревизией PDF `comparePdfRevisions(oldPdf, newPdf, outDiffPdf)` через `AiPdfVisualDiffEngine` с показом списка изменённых листов/областей и наглядного красно-зелёного Redline-изображения прямо в студии;
  - кнопка и программный метод `convertPdfPageToDxf(pdfPath, pageNum, scaleDenom, outDxfPath)` через `AiPdfVectorExtractor`.

### W5-3-04 · Визуальное сравнение `Было → Стало` для PDF и 3D-моделей в `AiPlanReviewDialog`
- **Цель:** в `AiPlanReviewDialog`:
  - для staged-действий над `.pdf` (при наличии предыдущей версии файла): визуальный Redline-оверлей + бок-о-бок `Было → Стало` через `AiPdfVisualDiffEngine` с переключением изменённых страниц и сводкой `changedRegions`;
  - для staged-действий над 3D-файлами (`.ifc`, `.step`, `.stp`, `.stl`, `.obj`): бок-о-бок изометрические виды `Было` и `Стало` через `AiIfc3dScene::loadModelFile` + `render` (безопасно в `offscreen`, без OpenGL) + компактная таблица дельты компонентов (`Было тел / Стало тел`, габариты `ΔX × ΔY × ΔZ`, добавленные/удалённые имена компонентов).

### W5-3-05 · Регрессионные UI-тесты и финальная сдача
- **Цель:** добавить в `tests/tst_AiDrawingUi.cpp` offscreen-тесты на:
  - `AiOfficeStudioWidget`: `comparePdfRevisions`, `convertPdfPageToDxf`, `exportPdfTablesToExcel` на синтетических векторных PDF;
  - `AiPlanReviewDialog`: визуальный `Before → After` на паре ревизий `.pdf` и паре ревизий 3D-моделей (`.step` / `.stl`) с проверкой непустых превью и сводки дельт.
- Обновить `$uiSlots` в `tools/verify.ps1` (при необходимости), прогнать `bash ./tools/verify_linux.sh --all`, проверить `git diff --check`, запушить и дождаться 100% зелёного `EngiCore Windows CI`.

---

## Журнал выполнения

- **Старт:** ветка `goal/w5-ui-refactor-and-studios` создана от `origin/main` (`14640e8`).
- **`W5-3-01` (`6add167`):** `AiChatSessionPane.cpp` (16 325 строк) разбит на 4 чистые единицы компиляции `< 5 000` строк (`AiChatSessionPane.cpp` 4 475, `AiChatSessionPaneRunner.cpp` 4 726, `AiChatSessionPaneStaging.cpp` 3 938, `AiChatSessionPaneArtifacts.cpp` 3 339) + приватный `AiChatSessionPaneInternal.h` (220 строк, не включается в `AiChatDockWidget.h`). Паритет `CMakeLists.txt` ↔ `src/ui/AiCoreUi.pri` подтверждён.
- **`W5-3-02` (`c5e5acf`):** унифицированы `QUOTA01` CLI resume, учёт токенов/аудита, `TurnFileRollbackJournal`, диагностический фильтр рендеров, `deliverables`/`PlanStaging` и очистка стриминга между `AiProtectedChatTransport` и legacy-веткой в `AiChatSessionPaneRunner.cpp` (сохранены все тестовые хуки `AiCoreTests`/`AiCoreUiTests`). Пройден полный `verify_linux.sh --all` (15/15 CTest + `SdkDmsHostSample`).
- **`W5-3-03` (`ff171f6`):** вкладка PDF в `AiOfficeStudioWidget` расширена превью отрендеренной страницы, таблицей полей штампа (`titleBlockFields`), просмотром 2D-таблиц (`structuredTables`) + `exportPdfTablesToExcel` через `AiExcelProEngine::buildExcelPro`, сравнением ревизий `comparePdfRevisions` (Redline-Diff через `AiPdfVisualDiffEngine`) и конвертацией `convertPdfPageToDxf` (через `AiPdfVectorExtractor`).
- **`W5-3-04` (`9272eef`):** в `AiPlanReviewDialog` добавлено визуальное сравнение `Было → Стало` для `.pdf` (Redline-оверлей + бок-о-бок + переключение изменённых страниц + сводка `changedRegions`) и 3D-моделей `.ifc`/`.step`/`.stp`/`.stl`/`.obj` (программные изометрические виды `Было`/`Стало` без OpenGL + таблица дельт тел, `ΔX × ΔY × ΔZ` и добавленных/удалённых компонентов).
- **`W5-3-05` (`18179f2`):** добавлены offscreen-тесты `testW503OfficeStudioPdfRedlineVectorDxfAndTableExcelUi` и `testW504PlanReviewPdfRedlineAnd3dModelBeforeAfterUi` в `tests/tst_AiDrawingUi.cpp` и зарегистрированы в `$uiSlots` (`tools/verify.ps1`).
