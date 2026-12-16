# Проверка границ, CI-контроль и критерии завершения этапа A (`A09`)

Документ описывает воспроизводимую команду проверки для чистой Windows-машины и Windows CI, формат машинно-читаемого отчёта `summary.json`, а также границы готовности на выходе из этапа A (**A01–A09**).

## 1. Единая команда сборки и проверки

Запуск из корня репозитория (Windows PowerShell 5.1+, Visual Studio 2022 x64, Qt 6.10.1 MSVC x64 с модулями `Pdf` и `Test`, .NET Framework 4.8 Developer Pack):

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All -PackageSource "$env:USERPROFILE\.nuget\packages"
```

Поддерживаемые параметры:

- `-Mode All | Desktop | Headless | Cad` — полный прогон (`All`: C# CAD + Desktop `ON` + Headless `OFF`).
- `-QtRoot <путь>` — путь к установке Qt (по умолчанию `C:\Qt\6.10.1\msvc2022_64`).
- `-PackageSource <путь>` — локальный кэш NuGet для воспроизводимой сборки без внешней сети.
- `-SummaryPath <путь>` — путь к JSON-итогу (по умолчанию `artifacts\verify\summary.json`).
- `-CleanBuild` — удаляет `build_cmake` и `build_headless` перед конфигурацией CMake.

Скрипт записывает лог каждого шага в `artifacts\verify\` и в блоке `finally` (как при успехе, так и при ошибке) формирует `artifacts\verify\summary.json` (`UTF-8` без BOM).

## 2. Машинно-читаемый итог (`summary.json`, `schema_version = 1`)

Схема валидируется функцией `AiTestFixtures::validateVerifySummaryJson` в `AiCoreContractTests`:

- `schema_version`: `1`
- `ok`: `true` только если `errors` пуст, `qtest_failed == 0`, `qtest_skipped == 0` и `mandatory_missing == 0`
- `mode`, `clean_build`, `started_at_utc`, `finished_at_utc`, `duration_sec`
- `versions`: `git_commit`, `git_short`, `git_branch`, `git_dirty`, `os`, `powershell`, `msbuild`, `cmake`, `qt_root`, `qt_version`
- `totals`: `cad_groups_passed`, `qtest_passed`, `qtest_failed`, `qtest_skipped`, `qtest_blacklisted`, `mandatory_checked`, `mandatory_missing`
- `steps`: массив этапов (`cad_build`, `cad_self_test`, `desktop_configure`, `desktop_build`, `desktop_ctest`, `desktop_qtest_core`, `desktop_qtest_contract`, `desktop_local_pilot_smoke`, `headless_*`) с `ok`, `duration_sec`, статистикой QTest, путём к логу и текстом ошибки
- `errors`: массив ошибок этапа
- `unavailable_checks`: явный перечень ещё недоступных на этапе A проверок

## 3. Защита от тихих пропусков обязательных проверок

`tools/verify.ps1` завершается с ошибкой, если:

1. `AiDwgCore --self-test` прошёл меньше 30 групп или не содержит `a06_file_boundaries`.
2. В `AiCoreTests` или `AiCoreContractTests` присутствует любой `SKIP`, `FAIL!`, `BFAIL`, `XFAIL` или отсутствует строка `Totals:`.
3. В логах отсутствует хотя бы один обязательный слот QTest (`R01–R13`, `R15–R17`, `A05–A08`, `testVerifySummaryJsonContract`, UI-виджеты в Desktop).
4. Desktop-приложение `AiEngineer.exe --local-pilot --smoke-test` (под `QT_QPA_PLATFORM=offscreen`) завершилось с ненулевым кодом.

## 4. Матрица покрытия R01–R18 на выходе этапа A

| ID | Статус на этапе A | Чем проверяется | Примечания и оговорки этапа A |
|---|---|---|---|
| **R01–R03** | Закрыто (A01, A06) | `testDwgOutputSafetyR01ToR03`, `testDwgOutputSafetyMocksCancelAndAcadFallback`, CAD `a01_edit_noop_and_overwrite_guard` | Сохранность исходного DWG, отмена и атомарный commit проверены синтетически |
| **R04–R06** | Закрыто в границах этапа A (A03, A07) | `testCompareDocumentVersionsR04ToR09AndR15`, `testA07OoxmlDocxXlsxReadingAndSafety` | Богатая модель блоков/колонтитулов DOCX выделена в направление **D03** |
| **R07–R09** | Закрыто в границах этапа A (A03, A07) | `testCompareDocumentVersionsR04ToR09AndR15`, `testDocxAndXlsxGeneratorsAndDeterminism` | Полное адресное чтение строк >80 и скрытых строк запланировано в **B02** |
| **R10–R13** | Промежуточная полнота A04 | `testCrossDocumentAuditR10ToR13AndR16` | R10 возвращает ошибку без `ok`; R11/R12 до **B03** честно помечают `cross_check` как невыполненную/неполную вместо ложного совпадения |
| **R14** | **Ещё недоступно** | — | Неоднозначность / выбор области подсчёта при похожих именах переносится в **B03** |
| **R15–R16** | Закрыто (A03, A04, A02) | `testCompareDocumentVersionsR04ToR09AndR15`, `testCrossDocumentAuditR10ToR13AndR16`, `testJsonContractAndR16Fixtures` | Явные контракты неполноты и невалидных версий DWG-ответа (`unknown_version`) |
| **R17** | Закрыто (A05, A06, A08) | `testToolAccessPolicyMatrixAndR17`, `testFileBoundaryPolicyAndOwnedCleanup`, `testA08LocalPilotProfileZeroOutboundAndRestore`, `testLocalPilotProfileAndOutboundBoundary` | Нулевой счётчик сетевых вызовов WinHTTP и нулевые выгрузки в хост в `LocalPilot` |
| **R18** | **Ещё недоступно** | — | Конфликт версий при повторном применении подтверждённого плана переносится в **C01** / **D02** |

## 5. Допуск к согласованным внутренним копиям

После завершения **A01–A09** переход на чтение согласованных внутренних копий документов допускается **только** при соблюдении всех условий:

1. Запуск ведётся в принудительном локальном профиле (`--local-pilot` / `AICORE_LOCAL_PILOT=1` / `AiRuntimeProfile::LocalPilot`).
2. Исходные каталоги переданы в `allowedReadRoots`, выходные ведомости — в отдельную рабочую папку (`workspaceOutputRoot`).
3. Облачная модель, веб-инструменты, MCP-мост, авторасписания и публикация в хост/БД отключены (этап B формирует локальную ведомость без замены исходников).
