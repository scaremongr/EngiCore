# AiCore · Фактический срез после пилота и сопоставление контрактов (F01)

Дата фиксации: `2026-12-16` · Базовый коммит: `7771222` (`main`, после завершения очередей `A01–C04` и `OFF01–OFF15`) · Версия выпуска: `1.0.0-pilot.1`.

## 1. Подтверждённые версии и состав среды

| Компонент | Фактическое значение в контрольном прогоне |
|---|---|
| Инструмент сборки C++ | CMake `3.28.1`, генератор `Visual Studio 17 2022` x64, C++20 |
| Qt | `6.10.1` MSVC 2022 x64 (`Core`, `Gui`, `Network`, `Sql`, `Xml`, `Pdf` с `/DELAYLOAD:Qt6Pdf.dll`; `Widgets` только в `Desktop`/`UI`) |
| Инструмент сборки C# | MSBuild `17.14.40`, `.NET Framework 4.8`, `ACadSharp 3.8.67`, `Newtonsoft.Json 13.0.3`, `PdfPig 0.1.9` |
| Исполняемые цели | `AiCore.dll`, `AiCoreUi.dll`, `AiEngineer.exe`, `AiCoreCheck.exe`, `AiDwgCore.exe`, `AiCoreTests.exe`, `AiCoreContractTests.exe` |
| Обязательные наборы | `A01–A09`, `B01–B07`, `C01–C04`, `OFF01–OFF15` |

Ключевые зафиксированные архитектурные решения (ADR):
- [OOXML_ZIP_DECISION.md](OOXML_ZIP_DECISION.md) — потоковый ZIP/DEFLATE читатель `AiOoxmlArchive` с лимитами частей/байтов/времени;
- [OFFICE_OOXML_ENGINE_DECISION.md](OFFICE_OOXML_ENGINE_DECISION.md) — выбор прямого контейнера OOXML `AiOoxmlPackage` с сохранением нетронутых частей;
- [OFFICE_CONVERSION_IMPORT_POLICY.md](OFFICE_CONVERSION_IMPORT_POLICY.md) — политика импорта `DOC`/`RTF`/`ODT` и изолированных профилей конвертации;
- [DWG_INSERTS_CONTRACT.md](DWG_INSERTS_CONTRACT.md) — версионированный контракт вставок DWG (`blocks[]`, `block_inserts[]`, Model/Paper/XRef);
- [HOST_INTEGRATION_C01.md](HOST_INTEGRATION_C01.md) — граница `IAiHostBridge`, перепроверка SHA-256/версии источника перед публикацией (R18) и идемпотентность.

## 2. Воспроизведение R12 и R10 без сети (профиль `LocalPilot`)

Автономный тест [`testF01PilotBaselineOfflineR12AndR10`](../tests/tst_AiCore.cpp) воспроизводит на чистых синтетических/фикстурных копиях через `AiChangeRegisterService::run` и CLI `AiCoreCheck.exe` без сети (`AiPrivacyShield::outboundCounters().totalNetworkAttempts() == 0`):

| Сценарий | Вход | Код выхода `AiCoreCheck` | Поля и итог | Замер времени / памяти |
|---|---|---|---|---|
| **R12** (расхождение ЭОМ) | `showcase_2_eom_schematic.dwg` (`EOM_BREAKER` = 4) + синтетический `EOM` XLSX (`EOM_BREAKER` = 9, ячейка `B2`) | `10` (проверено полностью, есть открытые замечания) | `complete=true`, `verification_status="verified"`, замечание `EOM_BREAKER`/`EOMBREAKER` (`current_dwg_qty=4`, `current_spec_qty=9`, `current_abs_diff=5`, адрес `B2`), созданы `register.json` и `register.xlsx`, `outbound_network_attempts=0`, исходники не изменены | `468–944 мс` (сервис + процесс `AiCoreCheck`), пиковый working set тестового процесса `19 408 КБ` изолированно / `93 040 КБ` в полном наборе QTest |
| **R10** (битая книга) | `broken.xlsx` (текст `"not a workbook"`) | `20` (частичная проверка / отказ чтения) | `complete=false`, `verification_status="partial"`, непустой `unchecked_items[]`, нет ложного статуса `ok`/`verified`, `outbound_network_attempts=0` | `21–23 мс` (сервис + процесс `AiCoreCheck`) |
| **Отмена** (`--cancel-file`) | R12-манифест + сигнальный файл отмены | `30` (`cancelled`) | `register.json` и `register.xlsx` не созданы | Мгновенный останов до расчёта |

## 3. Сопоставление контрактов `ARCHITECTURE.md` §2 с кодом A–C / Office

| Предложенный тип | Что уже есть в коде после A–C / Office | Что уже закрыто | Остаётся для `F02–F05` и других направлений |
|---|---|---|---|
| `RunContext` | `AiToolExecutionContext` (`AiToolAccessPolicy.h`), `AiRuntimeProfile`/`AiScopedRuntimeProfile` (`AiPrivacyShield.h`), `AiToolCancelScope` (`AiToolCancellation.h`) | Режимы доступа, принудительный `LocalPilot`, базовая отмена, запрет служебных ключей модели | **F03**: единый `AiRunContext` (`run_id`, `host`/`project`/`user`, строгий allowlist каналов, снимки политик, таймаут, повторная авторизация при resume, привязка к worker-потокам) |
| `DocumentRef` | `AiPackageDocumentEntry` (`AiPackageSnapshot.h`), `AiHostDocumentInfo` (`AiHostBridge.h`), `AiHostSourceGuard` (`AiHostRevisionCoordinator.h`) | Логический ID, `source_kind`, `revision`, `sha256`, `format`, проверка свежести (B04/C01) | **F02**: единый версионированный `AiDocumentRef` с адаптерами из `AiPackageDocumentEntry` и `AiHostSourceGuard` |
| `Locator` | `AiDwgEngine` (`layout`/`handle`), `AiWordDocumentModel` (`partPath`/`w14:paraId`), `AiExcelWorkbookModel` (`sheetId`/`cellAddress`), `AiPdfDocumentReader` (`pageNumber`/`normalizedRect`), `AiVolumeReleaseAssembler` | Все форматы уже возвращают детальные координаты на уровне движков | **F02**: единый типизированный `AiDocumentLocator` + инвалидация при смене версии/SHA-256 |
| `Quantity` | Поля `qty` и `unit` в `AiReconciliationEngine` (`шт`, `м`, `м2`, `м3`, `кг`), контроль `unit_mismatch` | Разделение штук и непрерывных величин в ЭОМ/спецификациях | Выносится на **INT** (единый каталог размерностей и контекст масштаба чертежа/листа) и **ENG** |
| `ToolDescriptor` | `AiToolDescriptor` (`AiToolAccessPolicy.h`) + JSON-схемы `AiAgentToolSchemas.cpp` | Таблица эффектов для >= 52 инструментов и скрытых устаревших имён | Поддерживать по мере роста; схемы версионируются и проверяются на границе в **F05** |
| `OperationResult` | Флаги `complete`, `incomplete`, `input_truncated`, `changes_truncated`, `comparison_scope`, `incomplete_reasons`, `unchecked_items` в A03/A04/B05 | Честная сигнализация неполноты и отказ выдавать `identical=true` при ошибке | **F02**: модель покрытия по областям (`coverage`: `complete`/`partial`/`failed`/`not_applicable` с причиной) + двусторонний адаптер со старыми ответами |
| `ChangeSet` | Пакетные операции в `AiWordEditEngine`, `AiWordStructureEditor`, `AiExcelFormulaEvaluator::applyTargetedEdits`, `DwgEditor`/`DwgGeometryModifier` | Проверка пересечений, атомарный откат в памяти/черновике до записи | Общая формализация с предикатами по ревизии развивается поверх `AiDraftTransaction` в **F04** и прикладных правках |
| `ArtifactRef` & `Approval` | `AiOwnedOutputTarget` (`AiFileBoundaryPolicy.h` + `AiDwgEngine.cpp`), `AiHostPublishRequest` и реестр идемпотентности (`AiHostRevisionCoordinator.h`) | Защита существующих путей, не-перезапись, проверка R18 перед публикацией | **F04**: общая транзакция черновика `AiDraftTransaction`, постоянный журнал состояний, привязка одобрения к хешу/назначению/сроку и восстановление после сбоя ответа хоста |

## 4. Открытые ограничения post-pilot (`C04` / F01)

Зафиксированы в [`tools/verify.ps1`](../tools/verify.ps1) (`unavailable_checks`) и [RELEASE_NOTES_1.0.0_PILOT.md](RELEASE_NOTES_1.0.0_PILOT.md):
1. Живая интеграция с базой данных `VProject` требует адаптаций на стороне хоста `VProject`; в автономном репозитории тестируется через `MockHostBridge`.
2. Полевые перекрёстные замеры двумя инженерами (C03) выполняются очно после поставки релиза.
3. Независимая проверка установки на второй чистой машине Windows (C04) выполняется внешним приёмщиком.
4. `LibreOffice` (`soffice.exe`) не установлен в базовом окружении сборки — конвертер штатно сообщает контролируемую деградацию `editor_unavailable`.
5. Облачные LLM, веб-инструменты и перезапись исходных файлов отключены в профиле `LocalPilot`.
