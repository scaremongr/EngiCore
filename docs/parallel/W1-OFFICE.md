# W1-OFFICE · Достоверность расчётов и структурных правок Excel

- **Поток:** `OFFICE` (пакеты `XLS-01`, `XLS-02`)
- **Ветка и рабочее дерево:** `feat/w1-office` · `C:\2_WORK\AiCore-W1-OFFICE`
- **Базовый SHA (`main`):** `9d8553d` (`9d8553d705182c8f665d389f15b38a6feaca6bc8`)
- **Статус:** Готово к независимой приёмке (локальные коммиты в `feat/w1-office`, без слияния в `main` и без публикации)
- **Коммиты реализации:**
  - `c07150b` — `XLS-01: implement Excel wildcard and escape criteria matching for COUNTIF/SUMIF`
  - `c3f9a7c` — `XLS-02: add unified Excel structural reference plan for cross-sheet, chart and definedName shifts`
  - `f9fd7fe` — `XLS-01/XLS-02: add isolated W1-OFFICE QTest checks`
- **Затронутые файлы:**
  - `src/core/documents/AiExcelFormulaEvaluator.cpp`
  - `src/core/documents/AiExcelWorkbookModel.h`
  - `src/core/documents/AiExcelWorkbookModel.cpp`
  - `src/core/AiExcelProEngine.cpp`
  - `src/core/AiCadOfficeEngine.cpp`
  - `tests/tst_W1Office.cpp` (автономный QTest без правок `tests/tst_AiCore.cpp` и `CMakeLists.txt`)
  - `docs/parallel/W1-OFFICE.md`
- **Вне рамок (не менялись):** Word, PDF, CAD, UI, runtime, Eval, CI, общие схемы, `CMakeLists.txt`, `*.pri`, `tests/tst_AiCore.cpp`, `docs/AGENT_BOARD.md`, `C:\2_WORK\AiCore-audit-58f4252`, `C:\2_WORK\AiCore-CAD`, `VProject`.

## Входы и воспроизведение

Синтетические книги собирались по сценариям аудита (`C:\2_WORK\AiCore-audit-58f4252\audit`, строго только чтение):
- `data/formulas.json` (47 формул), `src/office.py`: `Main!A1:A4 = [10, 20, 30, 40]`, `Main!B1:B4 = ["Alpha", "alpine", "Beta", "x"]`, лист `Data!A1 = "user"`, объединение `F2:G2`, диаграмма `BarChart` на `'Main'!$A$1:$A$4`.
- `src/more.py`: `shift.xlsx` (`Main!A1:A3 = [10, 20, 30]`, `Main!B4 = =SUM(A1:A3)`, объединение `D2:E2`, `Link!A1 = =Main!A3`, диаграмма на `'Main'!$A$1:$A$3`); операция `edit_excel_document` с `insert_rows: [{"sheet": "Main", "before_row": 2, "rows": [["11"]]}]`.
- Независимый контроль после записи выполнен через `openpyxl 3.1.5` (`data_only=True` и `data_only=False` до открытия программой с автопересчётом) и прямое чтение `zipfile` + `xml.etree.ElementTree`.
- Исходные книги и предварительно созданные чужие целевые файлы (sentinel) проверялись по SHA-256 до и после всех операций.

## Результаты до (`9d8553d`) и после (`f9fd7fe`)

### XLS-01 · Вычислитель (`COUNTIF` / `SUMIF` с масками)

| Проверка | Ожидание | До (`9d8553d`) | После (`c07150b`) |
| --- | --- | --- | --- |
| Прямой вычислитель, 47 проб | 40 `evaluated` OK, 7 `requires_external_recalc`, 0 расхождений | 36 OK, 7 `requires_external_recalc`, 4 неверных `0` | **40 OK, 7 `requires_external_recalc`, 0 расхождений** |
| `Main!D28` `COUNTIF(B1:B4,"Al*")` | `2` | `0` (`evaluated`) | **`2`** (`evaluated`) |
| `Main!D29` `SUMIF(B1:B4,"Al*",A1:A4)` | `30` | `0` (`evaluated`) | **`30`** (`evaluated`) |
| `Main!D31` `COUNTIF(B1:B4,"?eta")` | `1` | `0` (`evaluated`) | **`1`** (`evaluated`) |
| `Main!D45` `COUNTIF(B1:B4,"*")` | `4` | `0` (`evaluated`) | **`4`** (`evaluated`) |
| `recalculate_excel_formulas` (без правок) | Совпадение с прямым вычислителем | 4 неверных `0` | **Совпадает (`40` OK, `7` `requires_external_recalc`)** |
| `recalc.xlsx` после правки `A1 = 15` (число) | `D1 = 105`, `D29 = 35`, `D47 = null` | `D1 = 105`, `D29 = 0`, `D47 = null` | **`D1 = 105`, `D29 = 35`, `D47 = null`** |
| MCP `recalculate_excel_formulas` (`AiCoreCheck --mcp`) | `D28=2, D29=30, D31=1, D45=4` | `D28=0, D29=0, D31=0, D45=0` | **`D28=2, D29=30, D31=1, D45=4`** |
| Неподдерживаемые функции (`D32..D36, D46, D47`) | `requires_external_recalc`, `kind: "unknown"` | `requires_external_recalc` | **`requires_external_recalc` (ложный кэш не пишется; существующий устаревший `<v>` очищается)** |

Что реализовано в `AiExcelFormulaEvaluator.cpp`:
- Сегментный сопоставитель масок (`*`, `?`, экранирование `~*`, `~?`, `~~`, `~x`, хвостовой `~`, регистронезависимо для латиницы и кириллицы) со схлопыванием подряд идущих `*`, `indexOf` по первому литералу и лимитом операций (`kMaxWildcardOps = 2000000`, при превышении — `requires_external_recalc` с причиной `wildcard_too_complex`, без зависаний и ложного `0`).
- Точная семантика критериев `""`, `"="`, `"<>"`, числовых сравнений (`>`, `>=`, `<`, `<=` — только числовые ячейки; `=`/`<>` — с учётом числового текста и пустых ячеек), булевых строковых критериев, текстовых масок (не совпадение с числами, пустыми, bool и ошибками).
- Исправлена обработка промежуточного `*` (например `a*b`, `Al*a`, `п*т`, `a*?*b`, `a*??*b`), пойманная собственным adversarial-тестом (`"a*"*150 + "b"` на 5000 символах).
- В `readCellValue` добавлена защита от преобразования формульных кэшированных строк (`t="str"`) в числа и проверка `std::isfinite`.

### XLS-02 · Структурные ссылки при вставке/удалении строк

| Проверка | Ожидание | До (`9d8553d`) | После (`c3f9a7c`) |
| --- | --- | --- | --- |
| `Main!B5` (`shift.xlsx`, `insert_rows` перед стр. 2) | `=SUM(A1:A4)` | `=SUM(A1:A4)` | **`=SUM(A1:A4)`** |
| `Main` merge | `D3:E3` | `D3:E3` | **`D3:E3`** |
| `Link!A1` (AiAgentService и MCP) | `=Main!A4` (указывает на `30`) | `=Main!A3` (указывает на `20`) | **`=Main!A4`** |
| Диаграмма `xl/charts/chart1.xml` `<c:f>` (AiAgentService и MCP) | `'Main'!$A$1:$A$4` | `'Main'!$A$1:$A$3` | **`'Main'!$A$1:$A$4`** |
| Типы данных `A1:A4` | `10 (n), '11' (s), 20 (n), 30 (n)` | Сохранены | **Сохранены** |
| Исходники и sentinel при отказах | SHA-256 неизменен | Без pre-flight отказа | **SHA-256 неизменен** |

Что реализовано в `AiExcelWorkbookModel.*`, `AiExcelProEngine.cpp`, `AiCadOfficeEngine.cpp`:
- Добавлен единый план `AiExcelStructuralRefPlan` (`buildAndValidateFromArgs`, `rewriteFormulaForRowShift`, `expandSharedFormulasInWorksheet`, `applyExternalDependents`).
- Символьный лексер/переписчик формул без хрупкого regex-подсчёта кавычек: сохраняет строковые литералы (включая экранирование `""`), имена листов с пробелами, кириллицей и апострофами (`'It''s Data'!`), абсолютные и смешанные адреса (`$A$3`, `A$3`, `$A3`), диапазоны (в т.ч. `Main!A1:Main!A3` и целые строки `$1:$2`), оставляя целые столбцы (`$A:$B`) и внешние ссылки (`[Book.xlsx]...`) без сдвига.
- При удалении строк: одиночная ссылка на удалённую строку и полностью удалённый диапазон преобразуются в `#REF!` (вместо прежнего тихого сдвига на `A1`).
- Обновление зависимостей: локальные и межлистовые формулы всех листов, формулы `<c:f>` во всех диаграммах (с очисткой устаревших `<c:numCache>`/`<c:strCache>`/`<c:multiLvlStrCache>`), `<definedNames>` в `xl/workbook.xml` (с учётом `localSheetId`), разворачивание shared-формул (`t="shared"`), обновление `<autoFilter ref="...">`, очистка устаревшего `<v>` и cache-атрибута `t` на переписанных формулах.
- Безопасный отказ **до модификации и публикации** для неподдерживаемых зависимостей: PivotTable/pivotCache, Excel Table (`<tableParts>`), `conditionalFormatting` / `dataValidations` / `hyperlinks` / `rowBreaks` при пересечении со сдвигом, формулы `t="array"` / `t="dataTable"`, `INDIRECT(...)` / `OFFSET(...)`, 3D-ссылки (`First:Last!`), удаление заголовка `autoFilter`, полное обнуление серии диаграммы или области печати.
- Атомарная публикация в `AiCadOfficeEngine::editExcelDocument`: сборка во временный файл `.aicore_tmp_*.xlsx`, проверка валидности пакета через `AiOoxmlPackage::open` и наличия `xl/workbook.xml`, проверка отмены, безопасная замена целевого файла с резервным переименованием при ошибке.

## Расширенные проверки (после финальных правок)

- **Адаптация стенда аудита (`repro_w1_office.py`):** 47/47 формул (`40` OK, `7` `requires_external_recalc`, `0` расхождений), `recalc.xlsx` (`D1=105`, `D29=35`, `D47=null`), `shifted.xlsx` (AiAgentService + MCP), исходники и sentinel неизменны.
- **Набор граничных случаев (`verify_w1_edge_cases.py`):** `82 passed, 0 failed`:
  - `XLS-01`: `~*`, `a~*b`, `~?eta`, `~~*`, `~~`, `~t*`, `~~t*`, кириллица (`ПР*`, `п*т`), промежуточный `*` (`a*b`, `Al*a`, `a*?*b`, `a*??*b`), маски на числах (`1*`, `?`), `""`, `<>`, `<>20`, `<>Al*`, `>20`, `=10`, `A1:A60000` (`requires_external_recalc`), длинные маски (`0.029s` и `0.026s`), очистка устаревшего кэша `<v>999</v>` у `XLOOKUP`.
  - `XLS-02`: лист `'It''s Data'`, `$A$3`/`A$3`/`$A3`, строковый литерал с экранированными кавычками `""`, очистка кэша `Link!A1` и `<c:numCache>` диаграммы, `definedName` и `_xlnm.Print_Titles`, побайтовая сохранность постороннего листа `Other`, удаление строки (`B3=SUM(A1:A2)`, `Link!A1` → `A2`, `Link!A5` → `#REF!`), shared-формулы, отказы с неизменным sentinel для `INDIRECT`, `OFFSET`, 3D-ссылки, `Table`, `dataValidation`, `pivotCache`, удаления всей серии диаграммы.
- **Автономный QTest (`tests/tst_W1Office.cpp`):** `5 passed, 0 failed, 0 skipped, 0 blacklisted, 15ms` (запущен через внешний временный CMake-проект с привязкой к `build_headless/lib/Release/AiCore.lib`).
- **Полный прогон проекта:**
  ```powershell
  $env:_CL_ = '/MP2'
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All -PackageSource "$env:USERPROFILE\.nuget\packages"
  ```
  - Результат: **PASS (`ok: true`, `634.308s`)**
  - `cad_groups_passed`: **120**
  - `qtest_passed`: **368**, `qtest_failed`: **0**, `qtest_skipped`: **0**, `qtest_blacklisted`: **0**
    - Desktop: `core` 67, `contract` 17, `agent` 15, `security` 15, `intl` 14, `eng` 21, `twin` 21, `ui` 32, `desktop_ctest` passed.
    - Headless: `core` 63, `contract` 17, `agent` 15, `security` 15, `intl` 14, `eng` 21, `twin` 21, `headless_ctest` `7/7` passed (`55.10s`).
  - `mandatory_checked`: **302**, `mandatory_missing`: **0**.
  - Недоступные в окружении проверки (из `artifacts/verify/summary.json`): живая БД VProject, полевой пилот C03, чистый второй ПК C04, LibreOffice `soffice.exe`, облачные LLM.

## Ограничения и известные оговорки

- **Нативное открытие в Microsoft Excel и LibreOffice не проверялось** (приложения не запускались/не установлены; корректность подтверждена независимым чтением `openpyxl 3.1.5` и прямым разбором ZIP/XML).
- Поддержка новых семейств функций (`SUMIFS`, `COUNTIFS`, `XLOOKUP`, `VLOOKUP`, `INDEX` и др.) сознательно не входила в W1 (пакет `XLS-03`).
- `edit_excel_document` по-прежнему сохраняет строковое значение `"11"` из `insert_rows` как текст (`inlineStr`), а число `15` — как число (`n`); типизация определяется входным JSON (согласно контракту).
- Структурные правки столбцов (`insert_cols`/`delete_cols`), а также пересчёт ссылок внутри `conditionalFormatting`, `dataValidations`, `hyperlinks`, `rowBreaks`, `PivotTable` и Excel `Table` выполняются с безопасным отказом до публикации.

## Пересечения и запрос к интегратору

- Общие файлы (`CMakeLists.txt`, `src/core/AiCore.pri`, `tests/tst_AiCore.cpp`, `docs/AGENT_BOARD.md`) **не изменялись**.
- `tests/tst_AiCore.cpp` активно правился основным агентом (`58f4252`, `9d8553d`), поэтому новые тесты вынесены в изолированный файл `tests/tst_W1Office.cpp`.
- **Запрос интегратору (опционально при слиянии):** подключить `tests/tst_W1Office.cpp` как отдельный CTest-таргет в `CMakeLists.txt` (по аналогии с `AiCoreTwinTests`), например:
  ```cmake
  if(AICORE_BUILD_TESTS)
      add_executable(AiCoreW1OfficeTests tests/tst_W1Office.cpp)
      target_link_libraries(AiCoreW1OfficeTests PRIVATE AiCore Qt6::Core Qt6::Test Qt6::Xml)
      target_include_directories(AiCoreW1OfficeTests PRIVATE src/core src/core/documents)
      add_test(NAME AiCoreW1OfficeTests COMMAND AiCoreW1OfficeTests)
  endif()
  ```

## Следующий шаг

- Независимая приёмка ветки `feat/w1-office` по итогам доработки `XLS-01R` (см. ниже).
- После интеграции W1: переход к следующему пакету (`WORD-01` или `XLS-03` по решению координатора).

---

## Доработка XLS-01R (по независимой приёмке `0d8da99` с Excel 16.0)

- **Поручение:** `C:\2_WORK\AiCore-orchestration\W1\review-064d468-0d8da99\OFFICE-FIX.md`
- **База доработки:** `0d8da99`
- **Коммит кода и регрессий:** **`085d442`** (`085d44295cd9c764d856438db213107758609e96`) — `XLS-01R: match Excel 16.0 wildcard-mode tilde escaping rules`
- **Изменённые файлы:**
  - `src/core/documents/AiExcelFormulaEvaluator.cpp` (`parseWildcardPattern`, вызов из `matchesCriteria`)
  - `tests/tst_W1Office.cpp` (новый слот `testXls01rExcel16TildeAndWildcardModeSemantics`)

### Первопричина и проверенное правило Microsoft Excel 16.0

До правки `parseWildcardPattern` безусловно трактовал `~` как символ экранирования для любого следующего символа и оставлял одиночный хвостовой `~` литералом. На контрольной книге `masks.xlsx` (24 строки, 80 формул `D1:E40`) это давало **9 расхождений** с Excel 16.0 (`71/80`), все помечены `evaluated`:
- `D8`/`E8` `"a~~"`: было `1`/`6`, Excel `0`/`0`
- `D24`/`E24` `"~a"`: было `0`/`0`, Excel `1`/`22`
- `D26`/`E26` `"~~"`: было `1`/`15`, Excel `0`/`0`
- `D27`/`E27` `"a~~b"`: было `1`/`20`, Excel `0`/`0`
- `E28` `"a~b"`: было `18` (совпала строка `"ab"` вместо `"a~b"`), Excel `20`

Дополнительное прямое испытание синтетических копий в изолированном экземпляре Microsoft Excel 16.0 (`Visible=false`, `DisplayAlerts=false`, `AskToUpdateLinks=false`, `AutomationSecurity=3`) подтвердило точное правило:
1. **Literal mode:** если в строке критерия **нет** `*` и **нет** `?` (включая `~*` / `~?`), `~` **не** экранирует и сравнивается строго литерально (`"~a"`, `"~~"`, `"~~~"`, `"~~~~"`, `"a~b"`, `"a~~b"`, `"a~~"`, `"~ф"`, `"<>~a"`, `"<>~~"`, `"<>a~b"`, `"=a~b"`).
2. **Wildcard mode:** если в строке критерия **есть** `*` или `?` (включая `~*` / `~?`), `~` потребляет следующий символ как литерал (`"a~b*"` → `ab*`, `"a~~b*"` → `a~b*`, `"~a*"` → `a*`, `"~a~*"` → литерал `a*`, `"~~~*"` → литерал `~*`, `"~Ф*"` → `ф*`, `"~~?"` → `~?`, `"<>~*"` → исключает `*`).
3. **Хвостовой одиночный `~` в wildcard-режиме:** отбрасывается (`"a*~"` эквивалентно `"a*"`, `"*~"` эквивалентно `"*"`, `"~*~"` эквивалентно `"~*"`, `"a*b~"` эквивалентно `"a*b"`, `"a~*~"` ищет `"a*"`), тогда как `"a*~~"` и `"*~~"` дают литеральный `~` на конце.

### Результаты до и после `085d442`

| Проверка | До (`0d8da99`) | После (`085d442`) |
| --- | --- | --- |
| Копия `masks.xlsx` (`D1:E40`) vs Excel 16.0 (`audit/data/excel.json`) | `71/80`, **9 расхождений** | **`80/80`, 0 расхождений** |
| `tst_W1Office` (`testXls01rExcel16TildeAndWildcardModeSemantics`, 2 набора с разными весами и перестановкой строк) | **RED** (`5 passed, 1 failed`: `SUMIF('~a')` `got=2 want=22`, переставленный `got=6 want=66`) | **GREEN** (`6 passed, 0 failed, 0 skipped, 0 blacklisted, 23ms`) |
| Исходные 47 проб (`repro_w1_office.py after_xls01r`) | `40` OK, `7` `requires_external_recalc`, `0` расхождений | **`40` OK, `7` `requires_external_recalc`, `0` расхождений** |
| `recalc.xlsx` после правки `A1=15` | `D1=105`, `D29=35`, `D47=null` | **`D1=105`, `D29=35`, `D47=null`** |
| Целевой пересчёт копии `masks.xlsx` после правки `B20=200` (строка `"a~b"`) | неверная сумма | **`E28=200`, `E27=0`, `E24=22`, `E26=0`, `E8=0`, `E29=37`, `E1=457`, `E40=467`** (проверено `openpyxl data_only=True` до открытия в Excel) |
| `XLS-02` `shifted.xlsx` (AiAgentService и MCP) | `B5=SUM(A1:A4)`, `D3:E3`, `Link!A1=Main!A4`, `'Main'!$A$1:$A$4` | **Без регрессий (идентично)** |

### Различие строкового `"11"` и числа `11` при вставке строк (проверено в Excel 16.0)

Типизация `edit_excel_document` **не изменялась** и определяется входным JSON:
- `insert_rows` с `rows: [["11"]]` (`shifted_str.xlsx`): `A2` записана как текст (`inlineStr`, `IsText=True`), `B5 =SUM(A1:A4)` → **`60`**, `Link!A1 =Main!A4` → **`30`**, диаграмма `=SERIES(,,Main!$A$1:$A$4,1)`.
- `insert_rows` с `rows: [[11]]` (`shifted_num.xlsx`): `A2` записана как число (`n`, `IsText=False`), `B5 =SUM(A1:A4)` → **`71`**, `Link!A1 =Main!A4` → **`30`**, диаграмма `=SERIES(,,Main!$A$1:$A$4,1)`.

### Полная верификация на чистом коммите `085d442`

```powershell
$env:_CL_ = '/MP2'
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All -PackageSource "$env:USERPROFILE\.nuget\packages"
```
- **Результат:** `ok: true`, `git_dirty: false`, `git_commit: 085d44295cd9c764d856438db213107758609e96`, **`341.798s`**.
- `cad_groups_passed`: **`120`**
- `qtest_passed`: **`368`**, `qtest_failed`: **`0`**, `qtest_skipped`: **`0`**, `qtest_blacklisted`: **`0`**
- `headless_ctest`: **`7/7`** passed (`87.18s`), `desktop_ctest`: passed
- `mandatory_checked`: **`302`**, `mandatory_missing`: **`0`**

### Открытые ограничения

- Оригиналы в `C:\2_WORK\AiCore-orchestration\W1\review-064d468-0d8da99` и `C:\2_WORK\AiCore-audit-58f4252` не изменялись.
- Новые семейства функций (`SUMIFS`, `COUNTIFS`, `XLOOKUP`, `VLOOKUP`, `INDEX` и др.) остаются в `XLS-03` (вне W1).
- `tests/tst_W1Office.cpp` по-прежнему изолирован от `tests/tst_AiCore.cpp` и `CMakeLists.txt` (опциональный запрос интегратору выше актуален).
- LibreOffice `soffice.exe` не установлен; живая БД VProject, полевой пилот C03, второй ПК C04 и облачные LLM исключены из локального прогона.

---

## Исправление PDF-EXT-OUTOFRANGE-SENTINEL и WORD-OMML-NOOP (по QA `OFFICE-NEXT.md`)

- **Поручение:** `C:\2_WORK\AiCore-orchestration\review-8931ff6-9a28e29-04f3250-6facaf9\OFFICE-NEXT.md`
- **База продолжения:** `04f3250` (семантика Excel `XLS-01R` 80/80 на Excel 16.0 не изменялась и не откатывалась)
- **Коммиты реализации и тестов:**
  - `f42529f` — `PDF-EXT-OUTOFRANGE-SENTINEL: enforce strict page_range, reject errors without fallback, and publish atomically` (`dwg_core/Rendering/PdfMerger.cs`, `src/core/AiCadOfficePdfBooklet.cpp`)
  - `99da668` — `WORD-OMML-NOOP: return edited=false/saved=false on no-op without writing output and report skipped OMML` (`src/core/AiCadOfficeEngine.cpp`)
  - `ac6d472` — `test(OFFICE): add PDF out-of-range sentinel and Word OMML no-op regressions` (`tests/tst_W1Office.cpp`)

### P0 · `PDF-EXT-OUTOFRANGE-SENTINEL`

- **Первопричины:**
  1. `PdfMerger.ParsePageRangeOneBased` молча игнорировал невалидные/внедиапазонные токены, при пустом результате подставлял все страницы `1..pageCount`, а обратный диапазон `3-1` разворачивал в `1..3` и дедуплицировал повторы.
  2. `AiCadOfficeEngine::mergePdfFiles` при `ok=false` от `AiDwgCore` молча откатывался на `QPdfWriter(outPath)`, усекая существующий целевой файл, а при ошибке/повреждённом 2-м PDF вызывал `QFile::remove(outPath)` и удалял предсуществовавший sentinel-файл.
- **Семантика `page_range` (единообразно в C# `PdfMerger.cs` и C++ `parsePageRangeListStrict`):**
  - Пустой/пробельный или отсутствующий `page_range`: все страницы `1..pageCount`.
  - Разделители: `,` и `;` (пробелы вокруг чисел и `-` допускаются).
  - Смешанный порядок (`"3,1,2"`), обратный диапазон (`"3-1"` → `3,2,1`) и явные повторы (`"2,2,1"` → `2,2,1`) сохраняются точно как запрошено.
  - Невалидный синтаксис (`"abc"`, `"0"`, `"-1"`, `"1-"`, `","`, `"1 2"`) и любой выход за пределы документа (`"99"`, `"1,99"`, `"4-1"` на 3-стр. PDF) отклоняются с 1-based индексом источника (`Источник #N`) и причиной.
- **Сохранность файлов:** все источники и диапазоны проверяются до записи; при ошибке `AiDwgCore` возвращается ошибка без тихого отката на растровый `QPdfWriter`; запись идёт во временный соседний файл `.aipdf_tmp_*` с проверкой числа и размеров страниц после записи и атомарной заменой с backup-откатом (безопасно при `src == out` и при отмене).

### P1 · `WORD-OMML-NOOP`

- **Первопричина:** `AiCadOfficeEngine::editWordDocument` всегда собирал/записывал `outPath`, всегда выставлял `"edited": true` даже при `totalWordChanges == 0` (`no_effective_changes: true`, `replacements_applied: 0`), в pass-2 cross-run замены не проверял `repl == orig`, и не сообщал о совпадениях внутри защищённых OMML-формул (`<m:oMath>` / `<m:oMathPara>` / `<m:t>`).
- **Исправление:**
  - Границы защиты OMML **не ослаблены** (узлы `m:*` никогда не изменяются).
  - Добавлен read-only сканер `collectOmmlSkippedMatches` (с учётом `tagName() == "m:t"` при отключённом namespace-парсинге `QDomDocument`), заполняющий `omml_skipped_matches`, `skipped_omml_keys` и явное предупреждение.
  - В pass-2 cross-run замены добавлена проверка `if (repl == orig) continue;`.
  - При `totalWordChanges == 0`: **не** упаковывается и **не** пишется `outPath` (sentinel остаётся нетронутым), **не** вызывается `also_export_pdf`, **не** отправляется на загрузку/согласование; возвращается `ok: true`, `"edited": false`, `"saved": false`, `"no_effective_changes": true`, без поля `"output_path"` (совместимо с `AiChatSessionPane.cpp:6378` и `AiToolLoopGuard`).
  - При `totalWordChanges > 0` (обычная замена, смешанный документ с правкой вне OMML, нестроковые правки вроде `append_paragraphs`): атомарная запись через `.aicore_tmp_*.docx`, `"edited": true`, `"saved": true`, `"no_effective_changes": false`; при наличии пропущенных совпадений в OMML они явно перечислены в ответе и `warnings`.

### Результаты до (`04f3250`) и после (`ac6d472`)

- **`repro_pdf_word.py` (через `AiAgentService` + `pypdf` + ZIP/XML):**
  - До: **`9 passed, 18 failed`** — `99`, `0`, `abc`, `1,99`, `-1`, `1-`, `4-1`, `,`, `1 2` возвращали `ok: true` и перезаписывали sentinel; повреждённый 2-й PDF **удалял** sentinel; `3-1` разворачивался в `1,2,3`; `2,2,1` терял повтор; OMML-only / no-match / same-old-new возвращали `edited: true` и создавали файл; смешанный документ не сообщал о пропущенном OMML.
  - После: **`27 passed, 0 failed`** — все невалидные PDF-вызовы отклонены с `Источник #1`/`#2`, все sentinel и исходники сохранены побайтово, `3,1,2`/`3-1`/`2,2,1`/пробелы/отсутствующий/пустой диапазон и `src == out` проверены по размерам страниц через `pypdf`; OMML-only, no-match и same-old-new дают `edited: false, saved: false, no_effective_changes: true` без создания/изменения файла; смешанный документ сохраняет `UPDATED`, оставляет `MATHPLACE` и возвращает `omml_skipped_matches: 1`; `append_paragraphs` даёт `edited: true, paragraphs_added: 1`.
- **Изолированный `tests/tst_W1Office.cpp` (включая оба пути `merge_pdf_files`: `force_raster_merge: true` и `AiDwgCore` lossless, плюс OMML `.docx` через `AiOoxmlPackage`):**
  - **`8 passed, 0 failed, 0 skipped, 0 blacklisted, 539ms`**.
- **Полный `tools\verify.ps1 -Mode All` на чистом коммите `ac6d472`:**
  ```powershell
  $env:_CL_ = '/MP2'
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All -PackageSource "$env:USERPROFILE\.nuget\packages"
  ```
  - `ok: true`, `git_dirty: false`, `git_commit: ac6d4720a86b5443d875b049f71bd20665a34ea2`, **`338.902s`**
  - `cad_groups_passed`: **`120`**
  - `qtest_passed`: **`368`**, `qtest_failed`: **`0`**, `qtest_skipped`: **`0`**, `qtest_blacklisted`: **`0`**
  - `headless_ctest`: **`7/7`** (`74.52s`), `desktop_ctest`: passed
  - `mandatory_checked`: **`302`**, `mandatory_missing`: **`0`**

### Ограничения

- QA-стенд, `main`, UI, схемы, CI и сборочные файлы не изменялись.
- `tests/tst_W1Office.cpp` остаётся изолированным файлом (опциональный запрос интегратору выше актуален).
- LibreOffice `soffice.exe`, живая БД VProject, полевой пилот C03, второй ПК C04 и облачные LLM исключены из локального прогона.
- При невалидных диапазонах в растровом источнике (PNG/JPG/TIFF) проверяется `1..frameCount` (`1` для однокадровых PNG/JPG; `1..codec.FrameCount` в C# для многокадровых изображений).
