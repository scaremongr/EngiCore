# AiCore / EngiCore · Волна 4, Поток 2: Agent Core & UX (`S2-01..S2-06`)

Энергонезависимая память автономного оркестратора `/goal` для ветки `goal/w4-agent-core-and-ux`.
Перед стартом каждой карточки перечитывать её спецификацию с диска.

## Железная граница параллельной работы (Поток 2)

- **Разрешено редактировать/создавать ТОЛЬКО:**
  `src/ui/AiChatSessionPane.{h,cpp}`, `src/ui/AiPlanReviewDialog.{h,cpp}`, `src/core/runtime/*`, `src/core/artifacts/*`, `src/core/AiAgentService.{h,cpp}`, `src/core/AiAgentToolSchemas.cpp`, `src/core/AiDomainGuide.{h,cpp}`, `src/core/AiToolAccessPolicy.cpp`, `src/core/documents/*` (включая новый `AiNativeOfficeRenderer.{h,cpp}`), `src/core/AiWordProEngine.{h,cpp}`, `src/core/AiExcelProEngine.{h,cpp}`, `tests/tst_AiWave4Product.cpp`, `tests/AiCoreWave4Tests.pro`, `tests/tst_AiDrawingUi.cpp`, `docs/GOAL_W4_S2_AGENT_UX.md` (+ регистрация `AiNativeOfficeRenderer` и `AiCoreWave4Tests` в `CMakeLists.txt`, `src/core/AiCore.pri`, `AiCoreAll.pro`, `tools/verify.ps1`, `tools/verify_linux.sh`).
- **Запрещено трогать:**
  `src/core/AiCore_global.h`, `src/ui/AiCoreUi_global.h`, `src/core/AiHostBridge.*`, `src/ui/AiChatDockWidget.*`, `tools/package_*.ps1`, `.github/workflows/*`, `dwg_core/**`, `src/core/AiDwgEngine.*`, `src/core/AiReconciliationEngine.*`, `src/core/AiCadOfficeEngine.cpp`, `src/core/engineering/*`, `tests/tst_AiCore*.cpp`.

## Таблица очереди (`GOAL_QUEUE`)

| Порядок | ID | Статус | Коммит | Зависимости | Краткое название |
|---:|---|---|---|---|---|
| 1 | `S2-01` | `[x]` | `a88ee22` | — | Полный перевод живого чата `AiChatSessionPane` на единый `AiAgentRunner` + рабочий `delegate_engineering_task` в GUI |
| 2 | `S2-02` | `[x]` | `0cd3776` | `S2-01` | Консолидация `PlanStaging` между `AiAgentRunner`, `AiWorkspaceOverlay`, хост-действиями СЭД и `AiPlanReviewDialog` |
| 3 | `S2-03` | `[x]` | `32b0e9b` | `S2-01` | Очистка витрины инструментов до <=50 ортогональных + эталонная стыковка с внешними инструментами СЭД (`IAiToolProvider`) *(Ворота CI #1)* |
| 4 | `S2-04` | `[x]` | `00d2872` | `S2-01` | Автономный C++/Qt визуальный рендер `.docx` и `.xlsx` → PDF/PNG без MS Office / LibreOffice (`AiNativeOfficeRenderer`) |
| 5 | `S2-05` | `[x]` | `4903d36` | `S2-04` | Полное промышленное редактирование Word: колонки/слияния (`AiWordStructureEditor`), вставка иллюстраций и нативные формулы OMML (`<m:oMath>`) |
| 6 | `S2-06` | `[x]` | `(pending)` | `S2-02`, `S2-04`, `S2-05` | UX доверия инженера: визуальное сравнение «Было → Стало» в `AiPlanReviewDialog` и кнопка «↶ Откатить изменения хода» в чате *(Финальные ворота CI)* |

---

## Спецификации карточек

### S2-01 · Полный перевод живого чата `AiChatSessionPane` на единый `AiAgentRunner` + рабочий `delegate_engineering_task` в GUI
- Проблема: в `AiChatSessionPane.h:710` флаг `mForceCoreRunnerOnLiveChat` остался `false`, поэтому живой чат обходит `AiAgentRunner`, а вызов `delegate_engineering_task` из чата падает на `AiAgentService.cpp:4794`.
- Что сделать:
  1) Создать тестовый таргет `AiCoreWave4Tests` (`tests/tst_AiWave4Product.cpp` + `tests/AiCoreWave4Tests.pro`) во всех файлах сборки и `verify`.
  2) В `AiChatSessionPane.cpp` (`routeThroughCoreRunner` + `AiProtectedChatTransport`): прокидывать `ev.payload.value("vision_images").toArray()` в `extractToolVisualsAndFiles` (вместо пустого `QJsonArray()` на `L12337`), добавить `stream_reasoning_delta` и защиту от CoT-петель, синхронизировать `mTurnVerificationLedger` / `mLastDeliveryStatus` / `mLastDeliveryReason` по завершении хода и перенести `QUOTA01` stateful CLI-resume (`mCliSessionId` + дельта тулов) внутрь `AiProtectedChatTransport`.
  3) Включить `mForceCoreRunnerOnLiveChat = true` по умолчанию.
- DoD: в живом `AiChatSessionPane` по умолчанию работает `AiAgentRunner`, успешно исполняется `delegate_engineering_task`, проходят все слоты `AiCoreUiTests` и проверки честности доставки.

### S2-02 · Консолидация `PlanStaging` между `AiAgentRunner`, `AiWorkspaceOverlay`, хост-действиями СЭД и `AiPlanReviewDialog`
- Зависимости: `S2-01`.
- Что сделать:
  1) Научить `AiWorkspaceOverlay` отдавать дедуплицированный список финальных staged-изменений за ход (если агент за один ход создал и дважды доработал `Plan.dwg`, в плане должна быть 1 карточка с начальным и финальным состоянием, а не 3 черновика).
  2) В режиме `PlanStaging` при работе через `AiAgentRunner` автоматически синхронизировать как локальные staged-файлы `AiWorkspaceOverlay`, так и staged-загрузки документов СЭД (`plot_id` / `uploadDocument` / `createDocumentVersion` + кастомные write-инструменты `IAiToolProvider` с `buildHostPlanDiffRows`!) в `mStagedActions` и плашку согласования `AiChatSessionPane`, с атомарным применением при Approve и полной очисткой при Discard.
- DoD: автотесты проверяют многошаговую цепочку в Режиме Плана как для локальной папки, так и для mock-провайдера СЭД (`IAiToolProvider` + `plot_id`) с консолидацией карточек и чистым Approve/Discard.

### S2-03 · Очистка витрины инструментов с 92 до ~46 ортогональных + эталонная стыковка с внешними инструментами СЭД (`IAiToolProvider`)
- Зависимости: `S2-01`.
- Что сделать:
  1) Ввести `"hiddenAliasOf": "<canonical_tool>"` для дублирующихся инструментов AiCore (`request_tool_group` -> `enable_tool_group`; объединить дубли `run_engineering_calc`/`engineering_calc`/`solve_engineering_notebook` без потери возможностей; объединить дубли чтения PDF `read_pdf_pages`/`inspect_document_images` с `read_document_content`; скрыть устаревшие дубли `recalculate_excel_formulas`, `plan_project_team` и избыточные `diff_*` в пользу чистых канонических точек входа):
     - `executeTool`, `AiToolAccessPolicy` и `toolDefinitions()` сохраняют 100% поддержку ВСЕХ 92+ старых имён (ноль поломок тестов и старых интеграций!);
     - LLM-витрина (`openAiToolDefinitions*` и `MCP tools/list`) показывает `<= 50` кристально понятных канонических инструментов AiCore с 1 компактным JSON-примером в описании сложных тулов.
  2) Гарантировать первоклассную поддержку инструментов встраиваемой СЭД (`IAiToolProvider`): внешние инструменты СЭД автоматически проходят через динамическую нормализацию типов/алиасов (`id`/`doc_id` -> `plot_id`), подсказки опечаток параметров по `provider->toolDefinitions()`, авто-открытие групп `provider->toolGroups()` в `AiAgentRunner` и отображение в динамическом оглавлении `AiDomainGuide`!
- DoD: витрина базовых инструментов ужата до `<= 50` (экономия >=35% байт схем), все старые алиасы работают на 100%, а подключённый тестовый `IAiToolProvider` СЭД бесшовно авто-открывается, нормализуется и валидируется в `AiAgentRunner`.
- **[ВОРОТА CI #1 после S2-03]**: полный зелёный Windows CI!

### S2-04 · Автономный C++/Qt визуальный рендер `.docx` и `.xlsx` → PDF/PNG без установленного MS Office / LibreOffice (`AiNativeOfficeRenderer`)
- Зависимости: `S2-01`.
- Файлы: `src/core/documents/AiNativeOfficeRenderer.{h,cpp}`, `src/core/documents/AiOfficeConversionAdapter.{h,cpp}`, `src/core/documents/AiWordVisualPreviewEngine.cpp` (НЕ трогая `AiCadOfficeEngine.cpp` — подключать fallback внутри `AiOfficeConversionAdapter` и `AiWordVisualPreviewEngine`!).
- Что сделать:
  Реализовать чистый кроссплатформенный C++20/Qt (`QPdfWriter` + `QPainter`) рендерер `AiNativeOfficeRenderer` для `.docx` (страницы A4/A3 книжные и альбомные `<w:sectPr>`, рамки и штампы ГОСТ Форм 5/6 из колонтитулов, заголовки, таблицы с `colspan`/`rowspan`/цветами, встроенные картинки, подсветка Track Changes `w:ins`/`w:del`) и `.xlsx` (табличная сетка по `AiExcelWorkbookModel` с вычисленными `<v>`, `merges`, ширинами, рамками и ориентацией печати) и подключить его как надёжный встроенный fallback в `AiOfficeConversionAdapter` и `AiWordVisualPreviewEngine`, когда MS Office и LibreOffice отсутствуют.
- DoD: без MS Office и без LibreOffice конвертация `.docx`/`.xlsx` в PDF и постраничный визуальный diff `AiWordVisualPreviewEngine::renderCompare` создают качественные непустые страницы и точно подсвечивают изменившуюся ячейку/абзац.

### S2-05 · Полное промышленное редактирование Word: колонки и слияния ячеек (`AiWordStructureEditor`), вставка иллюстраций и нативные формулы OMML (`<m:oMath>`)
- Зависимости: `S2-04`.
- Файлы: `src/core/AiWordProEngine.{h,cpp}`, `src/core/documents/AiWordEditEngine.*`, `src/core/documents/AiWordStructureEditor.*`, `src/core/documents/AiWordTemplateGenerator.*`, `src/core/AiAgentToolSchemas.cpp`.
- Что сделать:
  1) Подключить `AiWordStructureEditor` в `edit_word_document` (`insert_table_column`, `delete_table_column`, `resize_table_columns`, `merge_table_cells`, `split_table_cell` с проверкой `validateTableGrid`).
  2) Подключить вставку и обновление изображений (`insert_image` / `replace_image`) в существующих `.docx` (чтобы агент мог вставлять PNG чертежей и графиков в пояснительную записку).
  3) Добавить генерацию настоящих редактируемых формул Word OMML (`<m:oMath>`) из инженерных/LaTeX выражений (`\frac`, `^`, `_`, `\sqrt`, греческие символы, `\sum`, `\le`, `\ge`, `\cdot`) и защиту существующих `<m:oMath>` при текстовых заменах через `AiWordEditEngine`.
- DoD: тест редактирует существующий `.docx` (добавляет колонку, объединяет ячейки, вставляет PNG-схему и OMML-формулу), проверяет валидность OOXML и визуальный рендер через `AiNativeOfficeRenderer`.

### S2-06 · UX доверия инженера: визуальное сравнение «Было → Стало» в `AiPlanReviewDialog` и кнопка «↶ Откатить изменения хода» в чате
- Зависимости: `S2-02`, `S2-04`, `S2-05`.
- Файлы: `src/ui/AiPlanReviewDialog.{h,cpp}`, `src/ui/AiChatSessionPane.{h,cpp}`, `src/core/artifacts/AiDraftTransaction.{h,cpp}`, `tests/tst_AiDrawingUi.cpp`, `tests/tst_AiWave4Product.cpp`.
- Что сделать:
  1) В `AiPlanReviewDialog`: показывать наглядное сравнение «Было → Стало» для всех типов карточек — визуальный diff страниц `.docx`/`.xlsx` (через `S2-04`), цветной геометрический diff для `.dwg`/`.dxf`, семантическую таблицу изменений для `project_twin.json` и табличный diff реквизитов для карточек СЭД (`buildHostPlanDiffRows`).
  2) В `AiChatSessionPane` + `AiDraftTransaction`: вести журнал файловых транзакций каждого хода (даже в `Autonomous` режиме!) и дать пользователю кнопку/действие **«↶ Откатить последние изменения файлов»**, которая за 1 клик побайтово восстанавливает изменённые файлы и удаляет вновь созданные за последний ход, добавляя системную пометку в историю диалога для модели.
  3) Проверить всю витрину через `AiToolCatalog::lintProviderSchemas` (0 замечаний для OpenAI/Anthropic/Gemini).
- DoD: UI-тесты подтверждают рендер «Было → Стало» в `AiPlanReviewDialog` без MS Office, побайтовый откат файловой правки в `Autonomous` режиме и 0 ошибок `lintProviderSchemas`.
- **[ФИНАЛЬНЫЕ ВОРОТА CI после S2-06]**: полный зелёный `EngiCore Windows CI`!
