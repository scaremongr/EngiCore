# Goal Wave 4 · Stream 5: PDF Intelligence, Vector PDF→DXF, Excel & Volume Deliverables (`S5-01 .. S5-06`)

Ветка: `goal/w4-pdf-excel-deliverables` от `origin/main` `5191d88`. Рабочее дерево: `C:\1_WORK\EngiCore-w4-s5` (основная папка занята Потоком 3, `EngiCore-w4-s4` — Потоком 4).

## Границы файлов потока

Разрешено:
- `src/core/documents/`: `AiPdfDocumentReader.*`, `AiPdfVisualDiffEngine.*` (новые), `AiPdfVectorExtractor.*` (новые), `AiVolumeReleaseAssembler.*`, `AiExcelFormulaEvaluator.*`, `AiExcelWorkbookModel.*`
- `src/core/`: `AiExcelProEngine.*`, `AiCadOfficePdfBooklet.cpp`, `AiDeliverableEngine.*`, `AiReconciliationEngine.*`
- `tests/tst_AiPdfExcelPro.cpp`, `tests/AiCorePdfExcelTests.pro` (новые)
- Регистрация: `CMakeLists.txt`, `src/core/AiCore.pri`, `AiCoreAll.pro`, `tools/verify.ps1`, `tools/verify_linux.sh`
- Этот журнал

Запрещено: `AiWord*`, `AiNativeOfficeRenderer*`, `AiAgentService.*`, `AiAgentToolSchemas.cpp`, `AiAgentRunner.*`, `src/ui/**`, `app/**`, `dwg_core/**`, `AiDwgEngine.*`, `AiLlmClient.*`, `AiCore_global.h`, `AiHostBridge.*`.

`AiReconciliationEngine.*` одновременно входит в границы Потока 3 (`S3-02` там уже изменил имена блоков). Правки Потока 5 в нём только добавляющие и лежат отдельными функциями, чтобы слияние было механическим.

## Очередь карточек

| Порядок | ID | Статус | Коммит | Зависимости | Задача |
|---:|---|---|---|---|---|
| 1 | `S5-01` | `[x]` | `eb40a24` | — | Доступность QtPdf без `QLibrary("Qt6Pdf")` и `VProject.exe`; 2D-реконструкция таблиц и штампа |
| 2 | `S5-02` | `[x]` | `8c3e7b6`, `4463d48` | `S5-01` | `AiPdfVisualDiffEngine`: сопоставление листов, `changed_regions`, Redline PNG/PDF |
| 3 | `S5-03` | `[x]` | `198b63b`, `e352588` | — | `AiPdfVectorExtractor`: вектор PDF → DXF R2000 + **ворота CI #1** |
| 4 | `S5-04` | `[x]` | `0c21755` | — | Именованные диапазоны, `Table1[Col]`, новые функции; сдвиг диапазонов при вставке/удалении строк |
| 5 | `S5-05` | `[x]` | `1b9b67b` | `S5-01` | Титул, ведомость содержания, сквозная нумерация; сверка с PDF-спецификациями |
| 6 | `S5-06` | `[x]` | `c7c3bff`, `e352588` | все | Сквозной пакет `AiCorePdfExcelTests` + **финальные ворота CI** |

## Спецификации

### S5-01
- Единый хелпер `AiPdfDocumentReader::ensurePdfRuntime(QString *err)`. Не-Windows: `Qt6::Pdf` связан на этапе сборки, проверка всегда успешна. Windows: проверяется delay-load библиотека; текст ошибки называет приложение хоста из `appIdentity().hostExecutableName` (поля `appName` в `AiHostAppIdentity` нет).
- Текст страницы делится на ячейки по индивидуальным прямоугольникам символов. Новая ячейка: зазор `dx > 1.3 * charWidth` или вертикальный скачок.
- `structuredTables`: колонки по X-кластерам, пустая ячейка сохраняется как `""` на своём месте. `titleBlockFields`: шифр, наименование, лист, листов, масштаб, стадия, организация (ГОСТ / ISO 7200 / ASME).
- `table_rows` сохраняется для старых потребителей.

### S5-02
- Листы сопоставляются по шифру листа, затем по сходству содержимого, затем по порядку. Вставка листа не сдвигает остальные пары.
- `changed_regions`: нормализованные координаты, мм, доля изменённых пикселей. Цвета: общее `#94A3B8`, удалено `#DC2626`, добавлено `#16A34A`.
- Вызов: `inspectPdfBooklet` с `compare_with_path`, `output_diff_pdf`, `include_diff_images`, `max_diff_images`. Существующий файл заменяется только при `overwrite_dest`.

### S5-03
- Чистый C++20: `xref` табличный и потоковый, `ObjStm`, `FlateDecode` с предикторами, Form XObject, `q/Q/cm`, пути, цвета, толщина, штрих, текст.
- Выход: DXF `AC1015`, а при кириллице и других не-ASCII символах `AC1021`: только с этой версии текст DXF хранится в UTF-8 (`\U+XXXX` в `AC1015` AiDwgCore не раскрывает). Единицы мм; `drawing_scale` умножает координаты модели. Скан без векторов: `is_raster_only_scan=true`, DXF не создаётся.
- Вызов: `inspectPdfBooklet` с `export_dxf_path`, `export_page`, `drawing_scale`, `dxf_layer_mode` (`kind`/`color`/`source`). Ответ: `vector_export`.

### S5-04
- `definedNames` (глобальные и `localSheetId`), `xl/tables/table*.xml`, структурированные ссылки, функции из карточки, двумерный `INDEX` со срезами.
- Вставка/удаление строк сдвигает `autoFilter`, `conditionalFormatting`, `dataValidations`, `table/@ref`. Диаграммы, рисунки и стили сохраняются.

### S5-05
- Титул и ведомость содержания (`RU_GOST`, `ISO_5457`, `ASME_Y14`, `UNIVERSAL`), сквозной номер страницы без растеризации; при недоступности векторного пути Qt-вариант с явным предупреждением.
- Вызов: `AiVolumeReleaseRequest::frontMatter`; для `AiDeliverableEngine::assembleExpertiseBooklet` — `title_page`, `table_of_contents`, `stamp_page_numbers`, `page_number_corner` (`top_left`/`top_right`/`bottom_left`/`bottom_right`), `standards_profile`, `organization`, `stage`, `chief_engineer`, `release_year`. Без этих параметров сборка тома работает по-прежнему.
- Номер добавляется к готовому PDF отдельным текстовым объектом, содержимое страниц не перекодируется. Титул считается, но не нумеруется. Угол по умолчанию: `RU_GOST` — правый верхний, остальные — правый нижний.
- Позиции спецификаций из `structuredTables` участвуют в сверке `DWG ↔ PDF` и `PDF ↔ Excel` (`cross_check.spec_source`, `cross_check_pdf_excel`). Если в комплекте есть Excel, PDF сверяется отдельно и к количествам Excel не прибавляется.

### S5-06
- Синтетические сквозные тесты без внешних файлов и MS Office, полный `verify_linux.sh --all`, зелёный Windows CI.

## Запросы на интеграцию (для владельцев запрещённых Потоку 5 файлов)

`AiAgentService::validateTopLevelArguments` отклоняет параметры, которых нет в схеме инструмента (`denial_code=unknown_argument`). Поэтому новые параметры доступны из C++, но **не доступны модели**, пока их не объявят. Менять нужно одним изменением, иначе появится запись файлов мимо политики:

1. `AiAgentToolSchemas.cpp`: объявить новые параметры `inspect_pdf_booklet` и `assemble_volume_release`.
2. `AiFileBoundaryPolicy.cpp`: `compare_with_path` — чтение; `output_diff_pdf`, `export_dxf_path` — запись.
3. `AiToolAccessPolicy.cpp`: `inspect_pdf_booklet` объявлен `ReadInput`; при заданных выходных путях добавлять `ExportFile | CreateTempFile`.
4. `AiAgentService.cpp` (`execAssembleVolumeReleaseTool`): передать новые поля в `AiVolumeReleaseRequest::frontMatter`; параметры `assembleExpertiseBooklet` из S5-05 объявить в схеме его инструмента.
5. `AiDwgEngine.cpp`: если `AICORE_DWG_CORE` указывает на незапускаемый файл, на Linux процесс завершается по `SIGPIPE` при записи в канал `--server` (наблюдалось в тесте; с `VPROJECT_AI_DWG_DISABLE_SERVER=1` возвращается обычная ошибка).

До этого движок сам проверяет `_allowed_read_roots`, `_allowed_write_roots`, `_block_network_paths` и не перезаписывает исходные файлы.

## Журнал

- Ветка и рабочее дерево созданы от `origin/main` `5191d88`.
- S5-01: на старых исходниках 4 из 6 тестов падали (строка таблицы в одной ячейке, нет штампа, `VProject.exe` в ошибке); после правки все проходят.
- S5-02: вставленный титул не сдвигает пары листов; изменённый размер и сдвинутый узел дают отдельные области.
- S5-03: габариты и длины по слоям проверены через `inspect_dwg` из AiDwgCore. Попутно исправлено положение текста на страницах с `/Rotate` и смещённым `MediaBox`: QtPdf 6.4 отдаёт там координаты без поворота, поведение версии определяется пробной страницей. В AutoCAD файлы не открывались: его нет на стенде.
- S5-04: на старых исходниках тестовая книга роняла процесс (имена, ссылающиеся друг на друга, давали бесконечную рекурсию); правка листа с `Table1`, `dataValidation` или условным форматированием отклонялась целиком. Теперь диапазоны сдвигаются, включая расширения `x14` и правила на других листах. Удаление заголовка, строки итогов или всех строк данных таблицы отклоняется.
- S5-04, ограничения: `A1:INDEX(...)`, `VALUE("12,5")` и другие зависящие от региональных настроек тексты получают статус `requires_external_recalc`. Имена с относительными ссылками считаются абсолютными. При вставке строк якоря рисунков и примечания ячеек остаются на прежних строках (как и раньше).
- S5-05: таблицы спецификаций с линиями сетки читаются по ячейкам, поэтому наименование в несколько строк остаётся одним значением. Попутно исправлено чтение Excel-спецификаций: заголовки «Ед.», «Кол», «Тип», «Код», «№» сравнивались через `QLatin1String` и никогда не распознавались; теперь единица измерения из колонки «Ед.» участвует в сверке.
- S5-05, ограничения: без `AiDwgCore` страницы тома сохраняются растром без текстового слоя (есть предупреждение). Основная надпись на листе содержания не строится. PDF с потоковой таблицей объектов нумеровать напрямую нельзя: файл тома, собранный движком, всегда в обычном формате. Спецификации на страницах без текстового слоя не читаются и перечисляются в `pages_without_text_layer`. Таблицы без линий сетки восстанавливаются по тексту, перенос наименования там определяется эвристикой.
- S5-06: выпущенный том с титулом, содержанием и номерами сам служит входом для остальных инструментов: сравнение ревизий, экспорт листа 1:50 в DXF, сверка вложенной спецификации с DWG и Excel. Всего в `AiCorePdfExcelTests` 21 сценарий.
- Ворота Linux: `AiCoreTests::testUserPerspectiveIteration3E2eExcelAndDarkTheme` время от времени зависает до тайм-аута 600 с. Причина не в Потоке 5: на чистом `origin/main` `5191d88` (Release, свободная машина) тест завис в 2 запусках из 8. Тест вызывает `openArtifactContextually(pdf)` и ждёт 50 мс; если превью готово раньше, модальный `AiImageViewerDialog::exec()` открывается внутри этого ожидания и закрыть его некому. Исправлять нужно в `tests/tst_AiCorePart3.cpp` или `src/ui/AiChatSessionPane.cpp`, оба файла вне границ потока.
- CI `51813763098` на `28d49da` упал. Windows (воспроизведено локально на Qt 6.10.1 MSVC): тест не линковался (`LNK1194`, данные из delay-load `Qt6Pdf.dll`), а после исправления линковки падали 5 из 23 проверок. Два дефекта движка: Redline PDF не сохранялся (`QPdfDocument::close()` не освобождает файл, `MoveFileEx` возвращает 32), а на страницах с `/Rotate` координаты текста поворачивались повторно (в Qt 6.10 `boundingRectangle()` имеет отрицательный размер). Linux-задание завершилось с кодом 134, как при тайм-ауте теста из предыдущей записи; журнал задания без входа в GitHub недоступен.
- После исправления, Windows Qt 6.10.1: `desktop` 11 наборов, 301 проверка; `headless` 10 наборов, 251 проверка; 0 ошибок, 0 пропусков; `--local-pilot --smoke-test` успешен.
- Повторный замер зависания при равных условиях: `origin/main` 6 из 10 запусков, ветка Потока 5 4 из 10. Без этого теста `AiCoreTests` на Linux: 88 проверок, 0 ошибок.
- `testCrossDocumentAuditR10ToR13AndR16` без образцов DWG (`AICORE_VERIFY_DWG_DIR` не задан) падает и на `origin/main`; официальные скрипты образцы задают.
- Ворота CI: `EngiCore Windows CI` `51818187102` на `e352588` зелёный, все 4 задания. Отдельного зелёного запуска сразу после S5-03 не было: ворота #1 закрыты этим же запуском.
- Локальный `verify_linux.sh --all` на `e352588` целиком не прошёл (код 134, зависающий тест окна). По частям на том же коммите: `AiCoreTests` без этого теста 88 из 88, остальные наборы 10 из 10, сам тест отдельно прошёл. Тест может снова уронить Linux-задание CI, пока его не исправит владелец `tests/tst_AiCorePart3.cpp` / `src/ui`.
