# Сводка направления 3 · Office (`OFF01–OFF15`)

Статус: все 15 карточек завершены, проверены `verify.ps1 -Mode All` и зафиксированы отдельными коммитами в ветке `main` (статус отражён в [docs/roadmap/OFFICE.md](../roadmap/OFFICE.md)).

## Реализованные модули и коммиты

- **OFF01** (`5415762`): `src/core/documents/AiOoxmlPackage.{h,cpp}` — контейнер пакета OOXML, матрица 24 синтетических DOCX, валидатор графа связей и ADR (`docs/OFFICE_OOXML_ENGINE_DECISION.md`).
- **OFF02** (`3d2797f`): `src/core/documents/AiWordDocumentModel.{h,cpp}` — единая модель документа Word по частям пакета (включая `AlternateContent`, вложенные таблицы, сноски и локаторы).
- **OFF03** (`c306405`): `src/core/documents/AiWordSchemaAndIds.{h,cpp}` — согласование алиасов штампа/ИУЛ, расширение схемы ячеек таблиц и аллокатор уникальных OOXML ID `AiOoxmlIdAllocator`.
- **OFF04** (`97c6411`): `src/core/documents/AiWordEditEngine.{h,cpp}` — диапазонные замены текста через границы run, маскирование, правки в колонтитулах, защита от пересечений и атомарный откат.
- **OFF05** (`bdbd2b1`): `src/core/documents/AiWordStructureEditor.{h,cpp}` — адресные структурные правки блоков и таблиц по снимку (слияния, разбиения, валидация сетки `tblGrid`).
- **OFF06** (`e553953`): `src/core/documents/AiWordReviewEngine.{h,cpp}` — принятие/отклонение отслеживаемых правок, комментарии по подстрокам, ветки обсуждений и сохранность неподдерживаемых ревизий.
- **OFF07** (`b136979`): `src/core/documents/AiWordDiffRedlineEngine.{h,cpp}` — структурное сравнение версий Word, redline-документы (roundtrip R04–R06) и отчёт о несопоставимых изменениях.
- **OFF08** (`32c7168`): `src/core/documents/AiWordTemplateGenerator.{h,cpp}` — генератор шаблонов DOCX (многосекционность, нумерация, оглавление, ссылки, замена изображений) и политика покрытия сложных объектов (`docs/OFFICE_COMPLEX_OBJECTS_COVERAGE.md`).
- **OFF09** (`99666d4`): `src/core/documents/AiWordPackageMerger.{h,cpp}` — слияние пакетов Word с переназначением ID графа частей, различением DOCX/DOCM/DOTX/DOTM и предзаписным отказом при конфликтах.
- **OFF10** (`76fe237`): `src/core/documents/AiPdfDocumentReader.{h,cpp}` — чтение PDF с координатами с учётом поворота страниц, выбор диапазонов/фрагментов и дедупликация OCR на смешанных страницах.
- **OFF11** (`dfd89fe`): `src/core/documents/AiOfficeConversionAdapter.{h,cpp}` — изолированный адаптер конвертации с отдельными профилями, очередью конкурентности, очисткой по отмене/таймауту и политикой импорта (`docs/OFFICE_CONVERSION_IMPORT_POLICY.md`).
- **OFF12** (`298515f`): `src/core/documents/AiWordVisualPreviewEngine.{h,cpp}` — визуальный предпросмотр Word и асинхронное визуальное сравнение в `AiPlanReviewDialog` с защитой от устаревших поколений.
- **OFF13** (`d27770b`): `src/core/documents/AiExcelWorkbookModel.{h,cpp}` — модель книги Excel с разворачиванием общих формул, именованными диапазонами, графом зависимостей и защитой от циклов и внешних ссылок.
- **OFF14** (`61025c3`): `src/core/documents/AiExcelFormulaEvaluator.{h,cpp}` — безопасный локальный пересчёт формул Excel, выявление устаревшего кэша и точечные правки ячеек.
- **OFF15** (`702ba96`): `src/core/documents/AiVolumeReleaseAssembler.{h,cpp}` — воспроизводимый сборщик тома (DOCX + XLSX + PDF), сопоставление замечаний и целостная проверка выпуска.
