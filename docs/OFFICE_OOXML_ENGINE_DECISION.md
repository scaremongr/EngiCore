# OFF01 · Решение по движку OOXML (Qt XML vs Open XML SDK) и матрица корпуса

- **Дата фиксации:** 2026-12-16
- **Связанные артефакты:** [AiOoxmlPackage.h](../src/core/documents/AiOoxmlPackage.h), [AiOoxmlPackage.cpp](../src/core/documents/AiOoxmlPackage.cpp), [AiTestFixtures.cpp](../tests/AiTestFixtures.cpp), [tst_AiTestFixtures.cpp](../tests/tst_AiTestFixtures.cpp)

## 1. Контекст и матрица проверки

Для задачи **OFF01** из [OFFICE.md](roadmap/OFFICE.md) сформирован детерминированный синтетический корпус из **24 валидных OOXML-документов** (`docx`, `docm`, `dotx`) и **4 негативных (сломанных) пакетов** (`buildOff01DocxMatrix` в `tests/AiTestFixtures.cpp`), плюс пары **R04–R06** из A02:

- Абзацы с `w14:paraId`, разбитые run и `proofErr`.
- Таблицы с `tblHeader`, `gridSpan`/`vMerge`, дублирующимися заголовками таблиц, вложенной таблицей, закладкой и внешней гиперссылкой (`05_nested_table_bookmark_hyperlink.docx`).
- Колонтитулы (`header1.xml`/`footer1.xml`), сноски (`footnotes.xml`/`endnotes.xml`), `mc:AlternateContent`, `<w:sdt>` и `docProps/custom.xml` (`DOCPROPERTY`), поля (`fldChar`/`instrText`/`fldSimple`), табуляции и разрывы.
- Отслеживаемые правки (`w:ins`/`w:del`), комментарии (`word/comments.xml`), встроенное изображение PNG, многоуровневая нумерация (`word/numbering.xml`), несколько секций (портрет/альбом A3), штамп ГОСТ (`build_gost_docx`), двуязычный UTF-8.
- Ограничения и особые режимы контейнера: `m:oMath` OMML, `word/charts/chart1.xml`, `word/embeddings/oleObject1.bin`, `22_macro_enabled.docm`, `23_template.dotx`, `24_digitally_signed.docx` (`_xmlsignatures/sig1.xml`).
- 4 негативных пакета: висячая связь, дублирующийся `Id` связи, часть без записи в `[Content_Types].xml`, битый XML в `word/document.xml`.

## 2. Замеры на одном оборудовании (Windows 10 x64, 16.12.2026)

| Критерий | Qt 6 XML (`AiOoxmlPackage`, C++20) | Open XML SDK `2.13.1` (.NET 4.8) |
|---|---|---|
| Холодный прогон по матрице | `160.6 ms` (генерация 24+4+6, аудит графа и XML 34 пакетов, 6 roundtrip-проверок SHA-256) | `130.5 ms` (`WordprocessingDocument.Open` 24 файлов); `+ 850.0 ms` (`OpenXmlValidator Office2016`) |
| Повторный (тёплый) прогон | `79.0–79.6 ms` (полный прогон тест-слота, включая генерацию) | `3.4 ms` (только `Open` без XSD-валидации) |
| Пиковая память процесса | `17.18–17.24 MB` | `53.59 MB` |
| Обнаружение 4 негативных пакетов | **4 / 4** (`[Content_Types]`, `.rels` Id/Target, XML) | **3 / 4** без ручного обхода `.rels` |
| Сохранность неизменённых частей (`05_*`) | **0 изменённых SHA-256** (байтовая точность распакованных частей) | **0 изменённых SHA-256** |
| Лицензия и поставка | Уже в `Qt 6.10.1` (`Qt6Core`/`Qt6Xml`, в одном процессе) | `MIT` (`DocumentFormat.OpenXml 2.13.1`), требует `.NET 4.8` и IPC |

### Доступность внешних редакторов на узле проверки

- `Microsoft Word` (`winword.exe`): установлен на узле сборки (интерактивный COM в автономном CI `verify.ps1` не запускается для детерминизма).
- `LibreOffice` (`soffice.exe`): **редактор недоступен** на узле сборки.

## 3. Принятое решение и запасной путь

1. **Основной путь чтения и точечной правки:** внутрипроцессный движок на **C++20 / Qt XML поверх общего контейнера [AiOoxmlPackage](../src/core/documents/AiOoxmlPackage.h)**.
   - Причины: единое выполнение в `AiCoreCheck`, `AiEngineer` и тестах без внешнего процесса, меньшее потребление памяти (`~17 MB`), побайтовое сохранение нетронутых частей по SHA-256 и встроенная проверка графа `[Content_Types].xml` + `*.rels` + целостности XML.
2. **Роль Open XML SDK (`DocumentFormat.OpenXml 2.13.1`, MIT):** сохранён как **опциональный оффлайновый инструмент глубокой XSD-валидации схем** (при разработке OFF01 `OpenXmlValidator` выявил пропуски `<w:tblPr/>` перед `<w:tblGrid/>` и пустой `<c:plotArea/>`) и запасной путь интеграции при будущей необходимости без жёсткой зависимости в `AiCore.dll`.
3. **Честные границы поддержки (без обещания универсальности):**
   - Части с макросами (`vbaProject.bin`), диаграммами (`/charts/`), SmartArt (`/diagrams/`), OLE/ActiveX (`/embeddings/`, `/activex/`) и формулами OMML (`m:oMath`) помечаются явными ограничениями и при правке других частей сохраняются как **непрозрачные** с проверкой по SHA-256.
   - Пакеты с электронной подписью (`_xmlsignatures/`) доступны только для чтения; запись новой копии со сбросом подписи запрещена без явного флага разрешения.
   - Откат в случае регрессии нового редактора: оригинал всегда остаётся нетронутым; `commitDraftToFile` перед фиксацией переоткрывает временный черновик и проверяет неизменённые части, удаляя только собственный `.aicore_ooxml_tmp_*` при любом сбое.
