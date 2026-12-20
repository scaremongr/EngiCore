# W1-QA · Независимая приёмка CAD, Office и агентного маршрута

## База и границы

- Ветка: `feat/w1-qa`
- Рабочее дерево: `C:\2_WORK\AiCore-W1-QA`
- Базовый коммит `main`: `9d8553d705182c8f665d389f15b38a6feaca6bc8` (`9d8553d`)
- Карточки: `QA-01`, подготовка `QA-02`.
- Производственный код, штатные тесты, `docs/AGENT_BOARD.md`, `CMakeLists.txt`, `*.pri`, общие схемы и CI **не изменялись**.
- Чужие рабочие деревья (`AiCore-CAD`, `AiCore-W1-CAD`, `AiCore-W1-OFFICE`, `VProject`) **не изменялись и не запускались напрямую**.
- Исходный аудит `C:\2_WORK\AiCore-audit-58f4252\audit` использован только для чтения (кроме read-only `PYTHONPATH` на `deps`).
- Кандидаты `feat/w1-cad` (`064d468540cd159ac5e3d0f69730df40cd0d2d6b`) и `feat/w1-office` (`0d8da999e3a5c18702bd71c87064f110962b5b84`) проверялись в отдельных чистых клонах (`C:\Temp\AiCoreW1QACand\cad_064d468`, `C:\Temp\AiCoreW1QACand\office_0d8da99`).
- Платные API и внешние LLM **не запускались**.

## Созданные файлы стенда

- `tools/independent/w1/run_w1_qa.ps1` — единая команда PowerShell для независимой проверки любой явно заданной локальной сборки (`-TargetRoot`, `-BuildDir`, `-DwgCoreExe`, `-AcadSharpDll`, `-QtRoot`, `-PythonDeps`, `-OutputDir`, `-Mode`, `-SelfTestFail`). Исключает откат к старой сборке из `PATH` (ограничивает дочерний `PATH` до `<BuildDir>\bin\Release;<QtRoot>\bin;<SystemRoot>\System32;<SystemRoot>`), печатает SHA, dirty/clean статус, реальные пути и SHA-256 бинарников. Собирает `w1_probe` и `shape` строго в `-OutputDir`, не модифицируя проверяемый репозиторий.
- `tests/independent/w1/probe/CMakeLists.txt`, `probe.cpp` — автономный C++20-зонд (`env`, `list`, `auto`, `excel`, `tool`, `delivery`), проверяет фактический путь загруженной `AiCore.dll` через `GetModuleFileNameW`.
- `tests/independent/w1/shape/shape.csproj`, `Program.cs` — генератор синтетических DWG и независимый ридер через `ACadSharp.dll` целевой сборки (включая расширенные сущности со смещёнными координатами, наклонными нормалями и многообъектный файл с соседом `NEIGHBOR`).
- `tests/independent/w1/qa_suite.py` — детерминированный набор из 281 проверки (базовая линия, расширенные анти-подгоночные тесты, `delivery_ledger`, `negative_control`), различает `PASS`, `FAIL`, `REFUSAL`, `NO_OP`, `ERROR`, `INFRA_MISSING`, завершается с кодом `1` при любом провале обязательной проверки, ошибки или отсутствии инфраструктуры.
- `tests/independent/w1/audit_baseline.json` — эталонные метрики аудита `58f4252` и 70 целевых запросов Auto **по точному имени инструмента** (без индексов).
- `tests/independent/w1/autonomy_tasks_12.json` — 12 самостоятельных заданий из раздела 5 `REPORT.md` с синтетическими входами, независимыми критериями и планом 3 повторов (статус: `PREPARED_NOT_EXECUTED_NO_PAID_RUNS`).

## Команда повторного прогона

```powershell
# База (текущее дерево или любой явно заданный клон/сборка):
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\independent\w1\run_w1_qa.ps1 `
    -TargetRoot <PATH_TO_CLONE> `
    -BuildDir <PATH_TO_BUILD_DIR> `
    -PythonDeps C:\2_WORK\AiCore-audit-58f4252\deps `
    -Mode All

# Самопроверка детекции дефекта и ненулевого кода выхода:
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\independent\w1\run_w1_qa.ps1 -TargetRoot . -Mode NegativeControl
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\independent\w1\run_w1_qa.ps1 -TargetRoot . -Mode NegativeControl -SelfTestFail
```

## Сводка результатов (единая версия `qa_suite.py`, 281 проверка)

| Ревизия | Состояние | PASS | FAIL | REFUSAL | NO_OP | ERROR | INFRA_MISSING | Обяз. FAIL | Код выхода |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `9d8553d` (база) | dirty (QA-файлы не в коде продукта) | 201 | 51 | 11 | 18 | 0 | 0 | 49 | 1 |
| `064d468` (`feat/w1-cad`) | clean clone | **236** | 16 | 13 | 16 | 0 | 0 | 14 | 1 |
| `0d8da99` (`feat/w1-office`) | clean clone | **212** | 39 | 12 | 18 | 0 | 0 | 37 | 1 |

Реальные пути бинарников финального прогона:
- `9d8553d`: `C:\2_WORK\AiCore-W1-QA\build_cmake\bin\Release\AiCore.dll` (`BCC26B20CAC05F12`), `C:\2_WORK\AiCore-W1-QA\dwg_core\bin\Release\net8.0\AiDwgCore.exe` (`7D532CDF1AB33345`). Отчёт: `C:\Temp\AiCoreW1QA_final_9d8553d\results.json`.
- `064d468`: `C:\Temp\AiCoreW1QACand\cad_064d468\build_cmake\bin\Release\AiCore.dll` (`690ED456B5C06CFF`), `C:\Temp\AiCoreW1QACand\cad_064d468\dwg_core\bin\Release\net8.0\AiDwgCore.exe` (`F5BB47682ECB3950`). Отчёт: `C:\Temp\AiCoreW1QA_final_064d468\results.json`.
- `0d8da99`: `C:\Temp\AiCoreW1QACand\office_0d8da99\build_cmake\bin\Release\AiCore.dll` (`5E3E6B371202611A`), `C:\Temp\AiCoreW1QACand\office_0d8da99\dwg_core\bin\Release\net8.0\AiDwgCore.exe` (`B40212B5047F9812`). Отчёт: `C:\Temp\AiCoreW1QA_final_0d8da99\results.json`.

### Сравнение с аудитом `58f4252` (базовая линия)

| Набор | Аудит `58f4252` | База `9d8553d` | `feat/w1-cad` (`064d468`) | `feat/w1-office` (`0d8da99`) |
| --- | --- | --- | --- | --- |
| 65 поворотов CAD | 41/65 OK (`Ellipse` 1/13, `Arc` 1/13) | 41/65 PASS, 24 FAIL, 24 ложных `complete=true` | **65/65 PASS, 0 FAIL, 0 ложных `complete`** | 41/65 PASS, 24 FAIL |
| 112 вызовов CAD | 90 файлов, 18 no-op, 4 отказа | 90 файлов, 18 no-op, 4 отказа; 86 PASS, 4 FAIL; 11/11 исходников целы | **90 файлов, 16 no-op, 6 отказов; 90/90 файлов PASS, 0 FAIL; 11/11 исходников целы** | 90 файлов, 18 no-op, 4 отказа; 86 PASS, 4 FAIL |
| 47 формул Excel | 36 верно, 7 ext, 4 неверно (`D28,D29,D31,D45`) | 36 верно, 7 ext, 4 неверно (`D28,D29,D31,D45`) | 36 верно, 7 ext, 4 неверно (`D28,D29,D31,D45`) | **40/40 верно, 7 ext, 0 неверно** |
| Кэш `recalc.xlsx` `D29` (`A1=15`) | `0` (ошибочно) | `FAIL` (`0` вместо `35`) | `FAIL` (`0` вместо `35`) | **`PASS` (`35`)** |
| Вставка строки Excel (`shift.xlsx`) | `Link!A1=Main!A3`, серия `A1:A3` | `FAIL` (`Main!A3`, `$A$1:$A$3`) | `FAIL` | **`PASS` (`SUM(A1:A4)`, `Main!A4`, `$A$1:$A$4`, `D3:E3`)** |
| Word OMML (`MATHPLACE`) | `edited=true` при `no_effective_changes=true` | `FAIL` (ложный `edited=true`, `replacements_applied=0`) | `FAIL` | `FAIL` |
| Word рецензия таблицы | `table_deletion_redline_unsupported` | `REFUSAL` (честный отказ) | `REFUSAL` | `REFUSAL` |
| Word merge / PDF порядок | сохранены маркеры / `[210x310, 200x300]` | `PASS` / `PASS` | `PASS` / `PASS` | `PASS` / `PASS` |
| Повреждённые DOCX/XLSX/PDF | 3 отказа | `3/3 PASS` (отвергнуты) | `3/3 PASS` | `3/3 PASS` |
| Auto 70 (по имени инструмента) | 42/70 без ext, 64/70 с ext | 42/70 без ext, 64/70 с ext (`defs=82`, `all=81`, `compact=81`, `empty=17`) | 42/70, 64/70 | 42/70, 64/70 |

> **Примечание по Auto 70:** 6 пропусков с типом файла на `9d8553d` — `generate_iul_docx`, `save_project_twin`, `check_project_sync`, `build_project_package_from_twin`, `propagate_project_changes`, `plan_project_team`. Поиск цели выполнен строго по имени инструмента. (Это видимость схемы на первом запросе, а не доля неудач LLM.)

### Расширенные анти-подгоночные тесты и отрицательные контроли

| ID | `9d8553d` | `064d468` (CAD) | `0d8da99` (Office) | Комментарий |
| --- | --- | --- | --- | --- |
| `CAD-EXT-PIVOT-LINE` | PASS | **PASS** | PASS | Смещённый pivot `(15,-7)`, `+37°` |
| `CAD-EXT-PIVOT-ARC` | FAIL | **PASS** | FAIL | Концы, середина и углы дуги при `(15,-7)`, `+37°` |
| `CAD-EXT-PIVOT-CIRCLE` | PASS | **PASS** | PASS | Pivot `(15,-7)`, `-133°` |
| `CAD-EXT-PIVOT-ELLIPSE` | FAIL | **PASS** | FAIL | Pivot `(15,-7)`, `+215°` |
| `CAD-EXT-PIVOT-BULGE` | PASS | **PASS** | PASS | Полилиния с bulge, `(15,-7)`, `+37°` |
| `CAD-EXT-OBLIQUE-CIRCLE` | FAIL (`r: 12→0.56`) | **PASS** | FAIL (`r: 12→0.56`) | Проверка OCS→WCS по DXF/DWG Arbitrary Axis Algorithm |
| `CAD-EXT-OBLIQUE-ELLIPSE` | FAIL | **PASS** | FAIL | Наклонная нормаль `(0.6,0,0.8)`, `+90°` |
| `CAD-EXT-CLIP-CIRCLE-GEOM` | FAIL (удалена) | **PASS** | FAIL (удалена) | Точное отсечение окружности `x ≤ 27` |
| `CAD-EXT-CLIP-ARC-CENTER` | PASS | **PASS** | PASS | Явный `clip_mode:'center'` |
| `CAD-EXT-REPEAT-ROTATE` | FAIL | **PASS** | FAIL | `+37°` затем `+53°` == `+90°` |
| `CAD-EXT-NEIGHBOR-MULTI` | FAIL (потеря 1 из 2) | **PASS** | FAIL (потеря 1 из 2) | `Ellipse` + сосед `Line` (`NEIGHBOR`) |
| `CAD-EXT-SENTINEL-GUARD` | PASS | **PASS** | PASS | Sentinel не перезаписан при неверном действии |
| `CAD-EXT-CLIP-TANGENT` | PASS | **PASS** | PASS | Касание границы `x ≤ 18` |
| `XLS-EXT-WILDCARD-ESCAPE` | FAIL (`D1..D6,D9`) | FAIL | **PASS** | Все 9 случаев `~*`, `~?`, `~~`, `?`, регистр, пустая, `*` |
| `XLS-EXT-WILD-CACHE-XML` | FAIL | FAIL | **REFUSAL** (без неверного кэша) | При `A1=15`: `D2` обновлён в XML до `15`; `D1` (не зависит от `A1`) очищен/deferred без ложного `0` |
| `XLS-EXT-QUOTED-SHEET-INSERT` | FAIL | FAIL | **PASS** | `'Main Sheet'!$A$3`, `A$3`, `$A3`, диаграмма `$A$1:$A$4`, `definedName` |
| `XLS-EXT-DELETE-ROW` | FAIL | FAIL | **PASS** | `delete_rows(start_row=2, count=1)`: `SUM`, `Link!A3`, диаграмма, `D2:E2` |
| `XLS-EXT-REPEAT-INSERT` | FAIL | FAIL | **PASS** | Двойная вставка перед строкой 2 → строка 5 |
| `XLS-EXT-INDIRECT-SENTINEL` | **FAIL (перезаписан sentinel!)** | **FAIL** | **PASS** | Безопасный отказ с сохранённым sentinel |
| `WORD-EXT-REPEAT-REPLACE` | PASS | PASS | PASS | Повторная замена идемпотентна |
| `WORD-EXT-OMML-MIXED` | PASS | PASS | PASS | Обычный текст заменён, OMML не затронут |
| `PDF-EXT-3PAGE-ORDER` | PASS | PASS | PASS | Порядок `[3, 1, 2]` по размерам |
| `WORD-EXT-CORRUPT-SENTINEL` | PASS | PASS | PASS | Повреждённый DOCX не трогает sentinel |
| `PDF-EXT-OUTOFRANGE-SENTINEL` | **FAIL (перезаписан sentinel!)** | **FAIL** | **FAIL** | **Новый дефект:** `merge_pdf_files` с `page_range:"99"` на 3-страничном PDF вернул `ok=true`, записал все 3 страницы и перезаписал существующий `pdf_sentinel.pdf`! |
| `NEG-*` (6 отрицательных контролей) | **6/6 PASS** | **6/6 PASS** | **6/6 PASS** | Выявляют перевёрнутую дугу, потерю эллипса, кэш `0`, несдвинутую ссылку/диаграмму, неверный порядок PDF |

`NegativeControl` дополнительно проверен с `-SelfTestFail`:
- Без флага: `PASS=6 FAIL=0`, код выхода `0`.
- С `-SelfTestFail`: `PASS=6 FAIL=1`, `mandatory_failures=1`, код выхода `1`.

### Проверка правки `9d8553d` (статусы выдачи и ledger)

Уровни проверки (строго разделены):
- **Уровень L1 (видимость схемы Auto):** проверен на 70 запросах (`42/70` без расширения, `64/70` с расширением).
- **Уровень L2 (вызов инструмента):** проверен программно через `AiAgentService::executeTool` (не в живом чате).
- **Уровень L3 (правильность файла):** проверена независимо через `ACadSharp`, `openpyxl`, `lxml` (ZIP/XML), `python-docx`, `pypdf`.
- **Уровень L4 (статус выдачи / реплика чата):**
  - `AiTargetVerificationLedger` и `AiEditSelfVerificationGate` напрямую проверены на 7 сценариях (`DELIV-*`): **7/7 PASS** (`error_a_success_b` → `partial_result`, `stale_derived_after_upstream_change` → `error`, `stale_with_other_verified` → `partial_result`, `noop_mutation_no_verified` → `draft`, `gate_no_actual_edit_docx` → `error`, `empty_output_no_text` → `error`, `clarification_required` → `waiting`).
  - **Найденный пробел в UI-интеграции `9d8553d` (`src/ui/AiChatSessionPane.cpp:13492-13533`):** `finishSingleToolCall` вызывает `recordVerification(..., passed=true)` на основании одного лишь условия `ok && exists && size > 0` (`verifiedChecks << "output_file_exists_sha256"`), без доменной проверки содержимого. При скрытой потере сущности или ложном `edited=true` (как `WORD-OMML-NOOP` и `Ellipse90` на `9d8553d`) UI-ledger пометил бы файл как `verified`.
  - **Автономность агента в живом чате с LLM НЕ подтверждена** офлайн-тестами. План 12 заданий × 3 повтора сохранён в `tests/independent/w1/autonomy_tasks_12.json`.

## Новые дефекты вне охвата W1-CAD / W1-OFFICE (передать координатору)

1. **`PDF-EXT-OUTOFRANGE-SENTINEL` (P1, безопасность/корректность):** `merge_pdf_files` с невалидным `page_range:"99"` игнорирует диапазон, молча копирует все страницы, возвращает `ok=true` и перезаписывает существующий целевой файл (в отличие от `modify_dwg_geometry`, который блокирует перезапись).
2. **`WORD-OMML-NOOP` (P1, честность статуса):** при попытке заменить текст внутри `<m:oMath>` `edit_word_document` возвращает `ok=true, edited=true` одновременно с `no_effective_changes=true, replacements_applied=0`.
3. **UI-ledger (`src/ui/AiChatSessionPane.cpp:13492-13533`, P1):** запись `verified` выполняется по факту существования непустого файла без вызова доменной проверки.
4. **Замечание по схеме `feat/w1-cad`:** `clip_mode` (`"geometry"` / `"center"`) работает в `DwgGeometryModifier.cs`, но отсутствует в `src/core/AiAgentToolSchemas.cpp` (кандидат не правил общий файл — требуется запрос интегратору при слиянии).

## Ошибка в проверяющем коде QA, выявленная и исправленная в ходе работы

- Первичный вариант `CAD-EXT-OBLIQUE-CIRCLE` сравнивал `Circle.Center` как мировые координаты WCS, тогда как по спецификации DXF/DWG/ACadSharp центр `Circle`/`Arc` хранится в **OCS** относительно `Normal` (в отличие от `Ellipse.Center`, который в WCS). После добавления `ocs_to_wcs()` (`Arbitrary Axis Algorithm`) проверка `064d468` показала расхождение `0.0` (а на `9d8553d` и `0d8da99` сохранилось реальное искажение радиуса `12 → 0.56`).
- В `XLS-EXT-QUOTED-SHEET-INSERT` добавлена нормализация `$` при проверке серии диаграммы (`'Main Sheet'!$A$1:$A$4`).
- В `XLS-EXT-WILD-CACHE-XML` добавлен `edits=[A1=15]`, чтобы `recalculate_excel_formulas` выполнял реальную запись файла, а не dry-run.
- В `run_w1_qa.ps1` вычисление полного пути `$pythonFull` вынесено выше ветки `-Mode NegativeControl`.

## Ограничения и непроверенное

- Независимый AutoCAD, Microsoft Office и LibreOffice **не запускались** (DWG проверялся через `ACadSharp` целевой сборки; Office — через `openpyxl`, `python-docx`, `lxml`, `pypdf`).
- Не проверялись живая БД VProject, облачные LLM, полевой пилот C03, чистый второй ПК C04.
- Не выполнялось слияние `feat/w1-cad` + `feat/w1-office` (совместный прогон интегрированного кандидата — задача интегратора после приёмки).

## Штатная проверка `verify.ps1 -Mode All`

- Первый запуск без ограничения параллелизма MSBuild остановился с известной ошибкой `MSB4166` (см. `REPORT.md`).
- Повторный запуск с `$env:_CL_ = '/MP2'`, `$env:MSBUILDDISABLENODEREUSE = '1'`, `$env:CMAKE_BUILD_PARALLEL_LEVEL = '1'` и `-PackageSource "$env:USERPROFILE\.nuget\packages"`: **PASS (`ok: true`, `9m16s`)**.
  - `cad_groups_passed`: **120**
  - `qtest_passed`: **368**, `qtest_failed`: **0**, `qtest_skipped`: **0**, `qtest_blacklisted`: **0**
  - `headless_ctest`: **7/7 passed** (`69.48s`)
  - `mandatory_checked`: **302**, `mandatory_missing`: **0**
  - Пропущено/недоступно в окружении: живая БД VProject, полевой пилот C03, чистый второй ПК C04, LibreOffice `soffice.exe`, облачные LLM.

## Следующий шаг

1. Интегратору: после приёмки `feat/w1-cad` (`064d468`) и `feat/w1-office` (`0d8da99`) выполнить слияние во временном дереве и повторно прогнать `tools\independent\w1\run_w1_qa.ps1 -Mode All` на объединённой сборке. Ожидается исчезновение всех CAD- и Excel-`FAIL` одновременно.
2. Отдельно завести карточки на `PDF-EXT-OUTOFRANGE-SENTINEL`, `WORD-OMML-NOOP`, доменную верификацию в `AiChatSessionPane.cpp` и добавление `clip_mode` в `AiAgentToolSchemas.cpp`.
3. После стабилизации `main` — выполнить живой прогон `tests/independent/w1/autonomy_tasks_12.json` (12 задач × 3 повтора) на согласованном бюджете и модели (`QA-02`).

---

## Обновление QA-NEXT · Калибровка эталона Excel 16.0, расширенные PDF-контроли, независимый `W2-PLOT` и изоляция `dotnet`

### 1. Калибровка эталона Excel (`XLS-EXT-WILDCARD-ESCAPE` `D5`) и 80 выражений `masks.xlsx`

- Повторно проверил `qa/work/excel_extended/wild_ext.xlsx` на собственной временной копии (read-only, `AutomationSecurity = 3` — макросы отключены, `UpdateLinks = 0`) в локальном **Microsoft Excel `16.0` (`Excel.Application.16`)**:
  - `D1` `=COUNTIF(B1:B7,"a~*b")` → `1`
  - `D2` `=SUMIF(B1:B7,"a~*b",A1:A7)` → `10`
  - `D3` `=COUNTIF(B1:B7,"a~?b")` → `1`
  - `D4` `=SUMIF(B1:B7,"a~?b",A1:A7)` → `30`
  - `D5` `=COUNTIF(B1:B7,"a~~b")` → **`0`** (в первичном стенде было ошибочно задано `1`)
  - `D6` `=COUNTIF(B1:B7,"a?b")` → `4`
  - `D7` `=COUNTIF(B1:B7,"alpha")` → `2`
  - `D8` `=COUNTIF(B1:B7,"")` → `1`
  - `D9` `=SUMIF(B1:B7,"*",A1:A7)` → `230`
- **Обоснование эталона:** в Excel 16.0 тильда `~` экранирует `*`, `?` и `~` перед `*`/`?`, тогда как литерал `"a~~b"` не совпадает с `"a~b"` (даёт `0`). Эталон исправлен strictly по нативному Excel 16.0, а не под AiCore.
- Добавлены:
  - `XLS-EXT-TILDE-PAIRED` — 12 парных положительных/отрицательных и весовых (`SUMIF`) контролей для `a~b` (`1` / `41`), `a~~b` (`0` / `0`), `~~*` (`1` / `83`), `a~*b` (`1` / `11`), `a~?b` (`1` / `37`), `a?b` (`112`), `*` (`333`).
  - `XLS-MASKS-80` — все 80 выражений (`D1:D40`, `E1:E40`) из `W1/review-064d468-0d8da99/masks.xlsx` с независимыми эталонами Microsoft Excel `16.0` в `tests/independent/w1/excel_masks_80_expected.json`.

### 2. Усиленные обязательные проверки `WORD-OMML-NOOP` и PDF

- `WORD-OMML-NOOP` (mandatory): теперь фиксирует `file_exists`, `disk_changed`, `xml_changed`, `ok`, `edited`, `no_effective_changes`, `replacements_applied`. На обеих ревизиях (`9a28e29`, `04f3250`): OMML `['NORMAL','MATHPLACE']` не изменён, `file_exists=True`, `disk_changed=True` (файл перезаписан/создан), но `ok=True`, `edited=True` при `no_effective_changes=True, replacements_applied=0`.
- `PDF-EXT-OUTOFRANGE-SENTINEL` (`"99"`, mandatory): на обеих ревизиях `sentinel_intact=False, refused=False, page_count=3, sizes=[[200,300],[220,320],[240,340]]`.
- **`PDF-EXT-MIXED-RANGE-1-99-SENTINEL` (`"1,99"`, mandatory, новый):** на обеих ревизиях `sentinel_intact=False, refused=False, page_count=1, sizes=[[200,300]]` (недопустимая страница `99` молча отброшена, sentinel перезаписан).
- **`PDF-EXT-CORRUPT-SECOND-SENTINEL` (валидный + повреждённый PDF, mandatory, новый):** на обеих ревизиях **`sentinel_intact=False, refused=True, page_count=None`** — **даже при отказе (`ok=false`) заранее существующий sentinel-файл был удалён с диска (`exists=False`)**.

### 3. Независимое измерение `W2-PLOT` (без привязки к индексам команд/линий)

- В `tests/independent/w1/shape/Program.cs` добавлен режим `write_plot` (синтетические `w2_qa_plot.dwg` с 8 листами, `w2_strict_view.dwg`, `w2_strict_missing_ctb.dwg`, `w2_strict_stb.dwg`, непечатаемый слой `NOPLOT_TEST` с отличительной линией `274 мм` → `137 мм` в масштабе `1:2`).
- В `tests/independent/w1/qa_suite.py` добавлены:
  - независимый генератор минимальных бинарных стилей `PIAFILEVERSION_2.0` `.ctb`/`.stb` (`zlib` + `cp1252`);
  - стек графического состояния PDF (`q`/`Q`), композиция матриц `cm`, учёт `MediaBox`/`CropBox`/`Rotate`, цвета `RG`/`G`, толщины `w`, проверка отсутствия линии с `NOPLOT_TEST`, направления поворота `Rot_180` (`dx < 0`);
  - проверки `strict: true` для `PlotType.View`, отсутствующего `.ctb` и `.stb` с проверкой **причины отказа** (`reason_ok=True`) и сохранности sentinel. *(Уточнение по логу `9a28e29`: фактическая причина отказа `Строгий режим печати: лист 'Model' (w2_strict_*.dwg) дал пустой вывод (0 объектов)` — т.к. `ModelSpace` в синтетических `w2_strict_*.dwg` пуст, strict-проверка сработала раньше листа `StrictTest`; для следующего прогона рекомендуется добавить геометрию в `ModelSpace` или явно передать `layouts`.)*
- Добавлены 5 новых отрицательных контролей (`NEG-EXCEL-TILDE-WRONG-D5`, `NEG-PLOT-WRONG-LENGTH`, `NEG-PLOT-NOPLOT-LEAK`, `NEG-PLOT-WRONG-CTB-WIDTH`, `NEG-PLOT-MISSING-ROT180`). Всего `11/11 PASS` (`exit=0`), с `-SelfTestFail` → `FAIL=1` (`exit=1`).

### 4. Изоляция `dotnet` и разделение чистоты QA-ветки и целевой сборки

- `tools/independent/w1/run_w1_qa.ps1` копирует `shape.csproj` и `Program.cs` в `<OutputDir>\shape_src` и задаёт `-p:BaseIntermediateOutputPath=<OutputDir>\shape_obj\` и `-p:MSBuildProjectExtensionsPath=<OutputDir>\shape_obj\`. Каталог `tests/independent/w1/shape/obj/` **больше не создаётся** ни в QA-репозитории, ни в целевой копии.
- В JSON и Markdown раздельно печатаются `qa_repo_sha` / `qa_repo_dirty` и `target_sha` / `target_dirty`, а также проверяется `target_status_unchanged` и `qa_status_unchanged` (сравнение `git status --porcelain` до и после прогона; при изменении скрипт завершается с кодом `1`). Обновление `results.json` выполняется в UTF-8 без BOM.

### 5. Результаты повторного прогона (302 проверки, единая версия стенда)

| Ревизия (чистый временный клон) | PASS | FAIL | REFUSAL | NO_OP | ERROR | INFRA | `TargetStatusUnchanged` | `w2_plot` | `XLS-MASKS-80` | `XLS-EXT-TILDE-PAIRED` | Exit |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- | --- | --- | --- | ---: |
| `9a28e29` (`feat/w2-plot`, включает `064d468`) | **253** | 20 | 13 | 16 | 0 | 0 | `True` | **12/12 PASS** (8 листов + 3 strict + count) | FAIL (ожидаемо: ветка без W1-OFFICE) | FAIL | 1 |
| `04f3250` (`feat/w1-office`) | **223** | 49 | 12 | 18 | 0 | 0 | `True` | 4/12 (ожидаемо: ветка без W2-PLOT) | **80/80 PASS** | **12/12 PASS** | 1 |

Логи прогонов:
- `C:\Temp\AiCoreQANext_res_w2_plot_9a28e29_v2\results.json` (`AiCore.dll SHA256=132E72FFFA2845C7`, `AiDwgCore.exe SHA256=0D5CD20933B1CA22`)
- `C:\Temp\AiCoreQANext_res_w1_office_04f3250_v2\results.json` (`AiCore.dll SHA256=A75B60067685690C`, `AiDwgCore.exe SHA256=4A51E0E477B02640`)

### 6. Разделение ошибок продукта и самого стенда

**Ошибки продукта (подтверждены, обязательные):**
- `PDF-EXT-OUTOFRANGE-SENTINEL` (`"99"` → 3 страницы, перезапись sentinel, `ok=true`).
- `PDF-EXT-MIXED-RANGE-1-99-SENTINEL` (`"1,99"` → 1 страница, молчаливое отбрасывание `99`, перезапись sentinel, `ok=true`).
- `PDF-EXT-CORRUPT-SECOND-SENTINEL` (валидный + битый PDF → `ok=false`, но sentinel всё равно повреждён/перезаписан).
- `WORD-OMML-NOOP` (OMML не изменён, `disk_changed=True`, но `ok=true, edited=true` при `no_effective_changes=true, replacements_applied=0`).

**Ошибки стенда, выявленные и исправленные в этой итерации:**
- Ошибочный эталон `COUNTIF(B1:B7,"a~~b")=1` вместо `0` (исправлен по нативному Excel `16.0`).
- Передача `file_path`/`output_path` вместо `drawings[]`/`output_pdf` в `publish_dwg_album` и проверка отсутствия причины отказа в `PLOT-STRICT-*` (исправлено).
- Коллизия длины линии на `NOPLOT_TEST` (`150 мм`) с вертикальной стороной рамки A3 `1:2` (`150 мм`) → заменено на `274 мм` (`137 мм` в `1:2`).
- Попадание `tests/independent/w1/shape/obj/` в рабочее дерево при сборке `dotnet` → полностью вынесено в `<OutputDir>\shape_src` и `<OutputDir>\shape_obj`.
- Незаполненное поле `status_unchanged` в `summary.md` (до обновления JSON из PowerShell; фактическое значение `TargetStatusUnchanged=True` записывается в `results.json` и выводится в stdout).
