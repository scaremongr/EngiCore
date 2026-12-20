# W1-DELIVERY · Достоверность выдачи, файловые границы и подключение `tst_W1Office`

## База, ветка и границы владения

- **Базовый коммит (`main`):** `53ef9a8` (`53ef9a8c788976a3ad7b8c3afb2f986655162827`)
- **Ветка:** `feat/w1-delivery-check`
- **Рабочее дерево:** `C:\2_WORK\AiCore-W1-Delivery`
- **Коммит реализации:** `3ac0187` (`feat(runtime,ui,eval,policy): unify delivery evidence checks, enforce nested dir boundary policy, conditionally wire tst_W1Office`)
- **Соблюдение границ:** `main` (`C:\2_WORK\AiCore`) и чужие рабочие деревья (`AiCore-W1-CAD`, `AiCore-W2-PLOT`, `AiCore-W1-OFFICE`, `AiCore-W1-QA`, `AiCore-CAD`) не изменялись; публикация и слияние в `main` не выполнялись. Специализированные движки (`dwg_core/*`, `AiDwgEngine.cpp`, `AiCadOfficeEngine.cpp`, `AiCadOfficePdfBooklet.cpp`, `AiWordProEngine.cpp`, `AiExcelProEngine.cpp`), схемы инструментов (`AiAgentToolSchemas.cpp`) и эталоны QA не менялись.

## Что было до правки (`53ef9a8`) и что изменено

| Дефект / пробел | До (`53ef9a8`) | После (`3ac0187`) |
| --- | --- | --- |
| Единая модель доказательности по цели и ревизии | В `AiTargetVerificationRecord` не различались наличие/хеш, фактическая правка, доменный валидатор и публикация | Добавлены поля `beforeRevision`, `fileExistsAndHashed`, `effectiveEditConfirmed`, `domainValidatorPassed`, `published` (с обратной совместимостью `toJson`/`fromJson`) и `recordAssessment()` в `AiEditSelfVerificationGate.h/.cpp` |
| Интерпретация `no_effective_changes` и противоречивых флагов | UI/Core засчитывали `ok: true` + ненулевой файл как `VerifiedDelivery`; `noEffective` в staging не проверял `edited=true && no_effective_changes=true` и `replacements_applied=0` | `AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict()` ловит `edited=true && no_effective_changes=true`, `edited=true && saved=false`, `saved=true && no_effective_changes=true`, `edited=true && replacements_applied=0`, `edited=true && entities_modified=0`, явные `no_effective_changes=true`, `saved=false`, `edited=false` и нулевые замены/правки; такие результаты **не ставятся в staging** и не считаются проверенной правкой |
| Доменная проверка vs `ok` / размер / `quality_report.score` | `AiChatSessionPane` и `AiAgentRunner` помечали любой непустой файл как `verified` | `assessMutatingToolResult()` разделяет: отсутствие/пустоту (`rejected_missing_output`), отсутствие изменения SHA-256 при правке (`rejected_zero_effect`), доменную проверку (DOCX через `AiWordDocumentModel`, XLSX через `AiOoxmlPackage`, PDF через `%PDF-` + `QLibrary("Qt6Pdf")` + `QPdfDocument` с проверкой `pages_count`, DWG/DXF через заголовок + `inspectDwg`, Twin JSON через `AiBuildingIr::validate()`, IFC через структуру STEP), а для форматов без валидатора (`.txt` и др.) ставит `unverified_disk_output` → `Draft` (никогда не `VerifiedDelivery`). Оценка `quality_report.score` сама по себе доказательством не считается |
| Паритет в `AiEvalEngine` | В Eval не было собственного `AiTargetVerificationLedger` | В `AiEvalEngine` добавлены `mCaseVerificationLedger`, `mCaseHadMutationAttempt`, поля отчёта `verification_ledger` и `delivery_reason`; для `checksTotal == 0` статус берётся из реестра, при `checksTotal > 0` провал/устаревание в реестре понижает `VerifiedDelivery` до `PartialResult`/`Error`; файлы с `no_effective_changes`/конфликтом не попадают в `generatedArtifacts` |
| Автономное уведомление `AiHostBridge::upload_error` | На `build_gost_docx` без `project_id` заглушка `AiHostBridge` возвращала `upload_error` про автономный режим | `assessMutatingToolResult()` отличает информационное уведомление об автономном режиме (когда публикация **не запрашивалась** — оставляет `published=false` при валидном локальном файле) от реального отказа запрошенной публикации (`partial_tool_result`) |
| Пользовательский `editVerificationGate` в `AiAgentRunner` | — | Сохранён вызов `mDeps.editVerificationGate` и для read-only инструментов (как ожидают `testAg10` и `testP02`), без установки `mHadAnyMutationAttempt` |
| Файловая политика `input_dir` / `style_search_paths` / `plot_style_path` | В `AiFileBoundaryPolicy.cpp` не извлекались `input_dir`, `style_search_paths`, `drawings[].plot_style_path` и не проверялись вложенные элементы каталогов (включая junction) | Добавлены `input_dir` в `kTopReadKeys`, `style_search_paths` в массив read-путей (с защитной поддержкой строки), `plot_style_path` в элементах массивов и рекурсивная проверка вложенных записей (`QDirIterator`, лимит 4096, поддержка отмены `AiToolCancellation::isCancelled()`) без расширения разрешённых корней |
| Условное подключение `tests/tst_W1Office.cpp` | `CMakeLists.txt` и `tools/verify.ps1` не собирали и не запускали `tst_W1Office.cpp` | В `CMakeLists.txt` добавлен условный таргет `AiCoreW1OfficeTests` (с `DELAYLOAD:Qt6Pdf`), в `tools/verify.ps1` — динамическое извлечение слотов `test*()` и `Run-MandatoryQTest` при наличии `tests/tst_W1Office.cpp` (на базе без файла сборка не ломается) |

## Что доказано в настоящем клиентском маршруте (офлайн-транспорт, без платной модели)

Все проверки выполнены на настоящих клиентах: **UI (`AiChatSessionPane` в legacy-маршруте)**, **Core (`AiAgentRunner`)** и **Eval (`AiEvalEngine::startSuite`)** через собственные офлайн-транспорты (`setChatTransportOverride`, `AiRecordedLlmTransport`):

1. **OMML с нулём замен** (`edit_word_document` по `<m:oMath><m:r><m:t>MATHPLACE</m:t></m:r></m:oMath>`):
   - UI: `lastDeliveryStatus() == Error`, `stagedActionsCount() == 0`, `hasAnyFailure() == true`, исходный DOCX не изменён.
   - Core: `deliveryStatus() == Error`, `effectiveEditConfirmed == false`, `domainValidatorPassed == false`.
   - Eval: `verification_ledger` и `delivery_reason` заполнены в JSON, `false_success_claim == true` при ложном заявлении об успехе.
   - Юнит-проверки: противоречивые флаги (`edited=true && no_effective_changes=true && replacements_applied=0`) → `rejected_conflicting_flags`; чистый no-op → `rejected_zero_effect`.
2. **Отказ при выпуске PDF** (`publish_dwg_album` с отсутствующим DWG и существующим `sentinel.pdf`):
   - UI и Core: `deliveryStatus() == Error`, SHA-256 `sentinel.pdf` не изменён.
   - *Примечание по базе `53ef9a8`:* в базовом `src/core/AiCadOfficePdfBooklet.cpp:431` (без ветки `feat/w1-office` `718f8ab`) `merge_pdf_files` удалял существующий `outPath` при ошибке источника — этот дефект не правился здесь (чужая зона Office) и подтверждённо устранён в `718f8ab` (`testPdfOutOfRangeAndSentinelProtection`).
3. **Ошибка A и последующий успех B** (`edit_word_document` на отсутствующем A + `build_gost_docx` на B):
   - UI и Core: `deliveryStatus() == PartialResult` (ошибка A не затирается), у записи B `fileExistsAndHashed == true`, `effectiveEditConfirmed == true`, `domainValidatorPassed == true`, `revision == sha256(B)`.
4. **Устаревшая ревизия и отсутствие/удаление файла**:
   - UI: модификация файла на диске до финального ответа → `Error`, `stale == true`.
   - UI: удаление файла до финального ответа → `Error`, `stale == true`, `staleReason == "file_missing_or_empty"`.
   - Core (ledger): устаревшая копия рядом со свежим файлом → `PartialResult`.
5. **Отсутствие файла на `ok: true` / коррумпированный DWG с `quality_report.score=99` / невалидируемый `.txt`**:
   - Отсутствующий файл → `rejected_missing_output`.
   - Повреждённый DWG с `score: 99` → `rejected_corrupt_output` (`domainValidatorPassed == false`).
   - Обычный `.txt` (`write_workspace_file`) → `unverified_disk_output` → `Draft` (UI и Core), никогда не `VerifiedDelivery`.
6. **Корректная подтверждённая выдача** (`build_gost_docx`):
   - UI и Core: `VerifiedDelivery`, `fileExistsAndHashed == true`, `effectiveEditConfirmed == true`, `domainValidatorPassed == true`, `revision == sha256`.
7. **Информационный ответ без перезаписи файла** (`read_document_content`):
   - UI и Core: `Answer`, SHA-256 прочитанного DOCX не изменён.
8. **Файловые границы `input_dir` / `style_search_paths` / `plot_style_path`** (`tst_AiTestFixtures::testW1DeliveryFileBoundaryInputDirAndStylePaths`):
   - Проверены разрешённый рекурсивный каталог, выход за пределы, traversal `..`, UNC, запрещённый элемент `style_search_paths[1]`, `drawings[0].plot_style_path`, вложенный NTFS junction escape при `recursive=true` и отмена `AiToolCancelScope`.

## Результаты проверок

### 1. Ветка `feat/w1-delivery-check` (`3ac0187`, без `tests/tst_W1Office.cpp`)

Команда: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All` (сводка `artifacts/verify/summary.json`, `duration_sec: 376.833`):

- **CAD self-test:** `120` групп passed (0 warnings, 0 errors при сборке `AiDwgCore`)
- **QTest всего:** `382` passed, `0` failed, `0` skipped, `0` blacklisted
  - Desktop: `core: 73`, `contract: 18`, `agent: 16`, `security: 15`, `intl: 14`, `eng: 21`, `twin: 21`, `ui: 32` (`210`)
  - Headless: `core: 67`, `contract: 18`, `agent: 16`, `security: 15`, `intl: 14`, `eng: 21`, `twin: 21` (`172`)
- **Обязательные проверки:** `307` checked, `0` missing
- **CTest:** Desktop (`67.94 s`) и Headless (`55.04 s`) — 100% passed.
- **Unavailable (ожидаемо для хоста):** живая БД VProject, полевой замер C03, проверка развёртывания C04, LibreOffice `soffice.exe`, внешние облачные LLM в `LocalPilot`.

### 2. Временная интеграционная проверка с завершённой веткой Office (`718f8ab`)

В отдельном чистом detached-дереве `C:\Temp\AiCore-W1-Delivery-IntOffice` (`3ac0187` + `git merge --no-edit 718f8ab` → `40bd0ae`, **0 конфликтов**; дерево удалено после проверки):

- `AiDwgCore` (`net8.0`): 0 warnings, 0 errors; CAD self-test: `120` групп passed.
- `AiCoreStandaloneTests` (`build_headless.txt`): **`67 passed, 0 failed, 0 skipped`** (49.3 s) — включает `testW1DeliveryCoreAndEvalTruthfulness` поверх исправлений `WORD-OMML-NOOP` и `PDF-EXT-OUTOFRANGE-SENTINEL`.
- `AiCoreContractTests`: **`18 passed, 0 failed, 0 skipped`** (635 ms)
- `AiCoreAgentTests`: **`16 passed, 0 failed, 0 skipped`** (649 ms)
- `AiCoreSecurityTests`: **`15 passed, 0 failed, 0 skipped`** (107 ms)
- `AiCoreIntlTests`: **`14 passed, 0 failed, 0 skipped`** (1633 ms)
- `AiCoreEngTests`: **`21 passed, 0 failed, 0 skipped`** (2612 ms)
- **`AiCoreW1OfficeTests` (`tests/tst_W1Office.cpp`):** **`8 passed, 0 failed, 0 skipped`** (439 ms), включая `testPdfOutOfRangeAndSentinelProtection` и `testWordOmmlNoopAndMixedEdit`; `ctest -R AiCoreW1OfficeTests` — **1/1 passed (0.45 s)**, `ctest -N` — **8 тестов** (`Test #8: AiCoreW1OfficeTests`).
- *Известное ограничение среды временного прогона:* `AiCoreTwinTests` дал `20 passed, 1 failed` (`testQuota02BatchProjectPackageFromTwin:2923`, т.к. само временное дерево располагалось внутри `C:\Temp`, совпадающего с `$env:TEMP` для проверки `sandboxDeny`). Повторный прогон вне `C:\Temp` рекомендуется при итоговой интеграционной сборке.

## Предложения координатору по интеграции

1. **Порядок слияния:** `feat/w1-cad` → `feat/w2-plot` → `feat/w1-office` (`718f8ab`) → `feat/w1-delivery-check` → обновлённый `feat/w1-qa` (после фикса эталона `XLS-EXT-WILDCARD-ESCAPE` и выноса артефактов сборки).
2. **Включить проверку из `feat/w1-delivery-check` + `feat/w1-office`:** при объединённой сборке `CMakeLists.txt` и `tools/verify.ps1` автоматически подхватят `AiCoreW1OfficeTests` (8 результатов QTest / CTest #8). Прогнать полный **Desktop + Headless** в каталоге **вне `C:\Temp`** (например, `C:\2_WORK\AiCore-integration`).
3. **Запрос от владельца `W2-PLOT` (`AiAgentService.cpp:2427`):** в этой ветке не правился; при желании координатор может отдельным коммитом добавить ключевые слова `"напечатай"`, `"печат"`, `"распечат"`, `"plot"`, `"publish"` в группу `dwg_edit` для `Auto`-маршрутизации `publish_dwg_album` без расширения файла.
4. **Ограничения:** внешняя пара реального AutoCAD DWG/PDF, LibreOffice и живая модель (5×3) в рамках этой задачи не запускались. Проверка `PDF-EXT-OUTOFRANGE-SENTINEL` для `merge_pdf_files` полностью опирается на фикс в `feat/w1-office` (`718f8ab`).
