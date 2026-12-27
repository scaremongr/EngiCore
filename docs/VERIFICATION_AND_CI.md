# Проверки, CI и выпуск

Какую проверку запускать локально, что делает CI и как выпускаются архивы.

## Что запускать

| Ситуация | Команда |
|---|---|
| Правка в `dwg_core`, Linux | `bash ./tools/verify_linux.sh --cad` |
| Правка в C++, Linux | `bash ./tools/verify_linux.sh --target AiCoreTests --test AiCoreTests:<слот>` |
| Правка в `dwg_core`, Windows | `verify.ps1 -Mode Cad` |
| Правка в C++, Windows | `cmake --build build_cmake --config Release --target <цель>`, затем нужный тест |
| Перед слиянием, Linux | `bash ./tools/verify_linux.sh --all`, затем `bash ./tools/verify_linux.sh --audit` |
| Перед релизом, Windows | `verify.ps1 -Mode All` |

После каждой правки достаточно точечной проверки. Полный прогон нужен перед слиянием и релизом.

## Linux: `tools/verify_linux.sh`

Нужны Qt 6 с модулем Qt PDF, .NET 8 SDK, CMake и Ninja. Список пакетов есть в [release.yml](../.github/workflows/release.yml).

| Параметр | Что делает |
|---|---|
| `--fast` | Сборка изменений, self-test CAD и выбранные тесты. Режим по умолчанию |
| `--cad` | Только `dwg_core` на .NET 8 |
| `--all` | Полная сборка, все наборы QTest, дымовой запуск и ctest |
| `--audit [имя]` | Независимые проверки движков на готовой сборке `build_linux`: все или одна, можно повторять. Описание в [docs/audit](audit/README.md) |
| `--headless` | Дополнительно проверяет ядро без UI |
| `--sdk-sample` | Устанавливает SDK во временную папку и собирает с ним `examples/sdk_dms_host_sample` |
| `--target <имя>`, `--test <набор[:слот]>` | Что собрать и запустить в `--fast`. Можно повторять |
| `--no-cad` | Пропускает `dwg_core` в `--fast` |
| `--no-ctest` | Не повторяет через ctest уже пройденные наборы |
| `--clean` | Удаляет папку сборки перед началом |

Сборка лежит в `build_linux`, журналы в `artifacts/verify`.

## GitHub Actions

**[EngiCore Windows CI](../.github/workflows/ci-windows.yml)** запускается при push в `main`, `feat/**`, `goal/**` и для PR в `main`:

| Задача | Что проверяет |
|---|---|
| Linux .NET 8 CAD Self-Test | Самопроверка `AiDwgCore` на Linux |
| Linux C++ / Qt6 & CAD Verification | `verify_linux.sh --all --no-ctest` |
| Hygiene & C# CAD Self-Test | Секреты и большие файлы в репозитории, `AiDwgCore` на .NET 8 и .NET Framework 4.8 |
| Full C++ / Qt 6.10 & CAD Verification | `verify.ps1 -Mode All`, архив SDK и сборка эмулятора СЭД по нему |

**[EngiCore Release & Artifacts](../.github/workflows/release.yml)** запускается при push в `main`, по тегу `v*.*.*` и вручную:

| Задача | Результат |
|---|---|
| Windows Portable, CLI/MCP & Split SDK Packages | Архивы приложения, CLI и SDK. Каждый проходит проверку в изолированном окружении |
| Linux Headless CLI/MCP & SDK Package | Архив для Linux |
| Checksums & Optional GitHub Release | `SHA256SUMS.txt`, текст выпуска и, если нужно, GitHub Release |

Проверка архива приложения убеждается, что в нём есть `QUICKSTART.md`, описание выпуска и три демо-проекта, а примера для разработчиков SDK нет.

## Как выпустить версию

1. Дождитесь зелёных прогонов обоих workflow на `main`.
2. Подготовьте `docs/RELEASE_NOTES_<версия>.md`. Если файла нет, возьмётся `docs/RELEASE_NOTES_1.0.0.md`.
3. Отправьте тег `v<версия>` или запустите workflow вручную с `publish_github_release: true`.

Описание выпуска станет текстом релиза и приложится к нему файлом. Если релиз с этим тегом уже есть, workflow обновит вложения, а написанный вручную текст не тронет.

---

# Подробности Windows-проверки и критерии этапа A (`A09`)

Раздел описывает `verify.ps1`, формат `summary.json` и границы готовности этапа A (**A01–A09**). Матрица R01–R18 ниже отражает состояние на выходе из этапа A.

## 1. Единая команда сборки и проверки

Запуск из корня репозитория (Windows PowerShell 5.1+, Visual Studio 2022 x64, Qt 6.10.1 MSVC x64 с модулями `Pdf`, `Test` и `Image Formats` (чтение TIFF), .NET Framework 4.8 Developer Pack):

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
