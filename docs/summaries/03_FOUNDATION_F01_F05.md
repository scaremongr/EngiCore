# Сводка направления «Общая архитектура» (`F01–F05`)

Статус: все 5 карточек завершены, проверены `verify.ps1 -Mode All` (`EXIT 0`, 32 CAD-группы, 129 QTest passed на завершении `F05`) и зафиксированы отдельными коммитами в ветке `main` (отражено в [docs/roadmap/ARCHITECTURE.md](../roadmap/ARCHITECTURE.md)).

## Реализованные карточки и коммиты

- **F01** (`d8281d4`): зафиксирован поcт-пилотный базовый срез `docs/ARCHITECTURE_BASELINE_F01.md`, сверены контракты и офлайн-проверка R12/R10 (`testF01PilotBaselineOfflineR12AndR10`).
- **F02** (`979ee2d`): унифицированы контракты `AiDocumentRef`, `AiDocumentLocator`, `AiOperationResult` с покрытием по областям (`src/core/contracts/AiCoreContracts.{h,cpp}`, `AiContractValidator.{h,cpp}`) и адаптер обратной совместимости для B05/B06 (`testF02UnifiedContractsLocatorsCoverageAndB05B06`, `testF02ContractAdapterRoundtripAndR15R16`).
- **F03** (`975ef1b`): добавлен `AiRunContext` (`src/core/runtime/AiRunContext.{h,cpp}`), строгие белые списки каналов, повторная авторизация после паузы и изоляция выполнения в рабочих потоках (`docs/RUNTIME_CONTEXT_F03.md`, `testF03RunContextIsolationChannelsAndWorkerThread`).
- **F04** (`c83095c`): выделен общий `AiDraftTransaction` (`src/core/artifacts/AiDraftTransaction.{h,cpp}`) и постоянный журнал согласования/публикации с восстановлением после сбоев для DWG и XLSX (`testF04DraftTransactionDwgXlsxAndCrashRecovery`).
- **F05** (`c806e87`): добавлен набор совместимости протокола C++/C# (`AiDwgCore`), согласование версий протокола, эталонный JSON-клиент и анонимизированные метрики верификации (`testF05CppCSharpProtocolNegotiationAndRefClient`, `testF05ContractCompatibilitySchemasAndLegacyFixtures`).
