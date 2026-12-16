# Сводка направления 3 · Office (`OFF01–OFF15`)

Статус: все 15 карточек завершены, проверены `verify.ps1 -Mode All` и зафиксированы отдельными коммитами в ветке `main` (статус отражён в [docs/roadmap/OFFICE.md](../roadmap/OFFICE.md)).

## Реализованные модули и коммиты

- **OFF01** (`3fc11c4`): `src/core/documents/AiOoxmlPackage.{h,cpp}` — контейнер пакета OOXML, матрица 24 синтетических DOCX, валидатор графа связей и ADR (`docs/OFFICE_OOXML_ENGINE_DECISION.md`).
- **OFF02** (`aa8c9a4`): `src/core/documents/AiWordDocumentModel.{h,cpp}` — единая модель документа Word по частям пакета (включая `AlternateContent`, вложенные таблицы, сноски и локаторы).
- **OFF03** (`de8ef84`): `src/core/documents/AiWordSchemaAndIds.{h,cpp}` — согласование алиасов штампа/ИУЛ, расширение схемы ячеек таблиц и аллокатор уникальных OOXML ID `AiOoxmlIdAllocator`.
- **OFF04** (`68341ac`): `src/core/documents/AiWordEditEngine.{h,cpp}` — диапазонные замены текста через границы run, маскирование, правки в колонтитулах, защита от пересечений и атомарный откат.
- **OFF05** (`054d460`): `src/core/documents/AiWordStructureEditor.{h,cpp}` — адресные структурные правки блоков и таблиц по снимку (слияния, разбиения, валидация сетки `tblGrid`).
- **OFF06** (`752e34b`): `src/core/documents/AiWordReviewEngine.{h,cpp}` — принятие/отклонение отслеживаемых правок, комментарии по подстрокам, ветки обсуждений и сохранность неподдерживаемых ревизий.
- **OFF07** (`7ff2945`): `src/core/documents/AiWordDiffRedlineEngine.{h,cpp}` — структурное сравнение версий Word, redline-документы (roundtrip R04–R06) и отчёт о несопоставимых изменениях.
- **OFF08** (`e45aa2c`): `src/core/documents/AiWordTemplateGenerator.{h,cpp}` — генератор шаблонов DOCX (многосекционность, нумерация, оглавление, ссылки, замена изображений) и политика покрытия сложных объектов (`docs/OFFICE_COMPLEX_OBJECTS_COVERAGE.md`).
- **OFF09** (`373a58c`): `src/core/documents/AiWordPackageMerger.{h,cpp}` — слияние пакетов Word с переназначением ID графа частей, различением DOCX/DOCM/DOTX/DOTM и предзаписным отказом при конфликтах.
- **OFF10** (`44d2016`): `src/core/documents/AiPdfDocumentReader.{h,cpp}` — чтение PDF с координатами с учётом поворота страниц, выбор диапазонов/фрагментов и дедупликация OCR на смешанных страницах.
- **OFF11** (`1d31c67`): `src/core/documents/AiOfficeConversionAdapter.{h,cpp}` — изолированный адаптер конвертации с отдельными профилями, очередью конкурентности, очисткой по отмене/таймауту и политикой импорта (`docs/OFFICE_CONVERSION_IMPORT_POLICY.md`).
- **OFF12** (`81cd529`): `src/core/documents/AiWordVisualPreviewEngine.{h,cpp}` — визуальный предпросмотр Word и асинхронное визуальное сравнение в `AiPlanReviewDialog` с защитой от устаревших поколений.
- **OFF13** (`c1a9264`): `src/core/documents/AiExcelWorkbookModel.{h,cpp}` — модель книги Excel с разворачиванием общих формул, именованными диапазонами, графом зависимостей и защитой от циклов и внешних ссылок.
- **OFF14** (`145c6be`): `src/core/documents/AiExcelFormulaEvaluator.{h,cpp}` — безопасный локальный пересчёт формул Excel, выявление устаревшего кэша и точечные правки ячеек.
- **OFF15** (`7771222`): `src/core/documents/AiVolumeReleaseAssembler.{h,cpp}` — воспроизводимый сборщик тома (DOCX + XLSX + PDF), сопоставление замечаний и целостная проверка выпуска.
