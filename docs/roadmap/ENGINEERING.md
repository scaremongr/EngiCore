# 6. BIM, пространственная координация и инженерные расчёты · ENG

[Программа](README.md) · [Общие контракты](ARCHITECTURE.md) · B03–B05, D08

**Демонстрация.** В двух версиях IFC найти перемещённый элемент, объяснить систему координат и расстояние, перейти к объекту и соответствующей позиции в DWG и XLSX. Для выбранной сети построить граф, показать недостающие параметры и повторить проверяемый расчёт по явному профилю. Когда геометрия или исходные параметры неполны, пользователь видит предел применимости результата.

## Что уже есть и что объединить

| Точка входа | Текущее назначение | Целевое изменение |
|---|---|---|
| [AiBimEngine.cpp](../../src/core/AiBimEngine.cpp), `parseIfcFile`, `extractPlacementOriginMeters`, `auditIfcModel`, `extractIfcBoq`, `diffIfcModels` | Чтение STEP, метаданные, ведомость и сравнение | Индекс экземпляров и отношений, нормализованные размещения, стабильные адреса в ревизии и диагностика |
| [IfcStepEngine.cs](../../dwg_core/Converters/IfcStepEngine.cs), `InspectIfc` и `ConvertIfcToDwg` | Второе представление IFC для конвертации | Потребитель согласованного контракта модели. Один владелец разрешения сущностей и преобразований |
| [ProjectCoordinator.cs](../../dwg_core/Spatial/ProjectCoordinator.cs), [TopologyEngine.cs](../../dwg_core/Spatial/TopologyEngine.cs), [RTree2D.cs](../../dwg_core/Spatial/RTree2D.cs) | Пространственный поиск и анализ чертежей | Отдельные режимы 2D-кандидатов и подтверждённых 3D-пересечений, локальные и общие координаты |
| [MepNetworkAnalyzer.cs](../../dwg_core/Spatial/MepNetworkAnalyzer.cs), [BoqTakeoffEngine.cs](../../dwg_core/Spatial/BoqTakeoffEngine.cs) | Извлечение сетей и количеств | Явные узлы, связи, происхождение каждой величины и правила включения |
| [AiEngineeringTools.cpp](../../src/core/AiEngineeringTools.cpp) | Выражения, преобразования, расчётные процедуры и ссылки на нормы | Версии расчётов, единицы INT01 и независимые контрольные задачи |

Идентификатор элемента включает ID файла и ревизии, локальный STEP ID и GlobalId при наличии. GlobalId служит кандидатом связи между ревизиями. При дубле, пропуске или объединении нескольких моделей требуется диагностика. Локальный номер строки STEP и handle в производном DWG не заменяют межревизионную идентичность.

## Два связанных, но раздельных контура

**Модель.** Индекс STEP → объект и отношения → локальное размещение → мировое положение → геометрия с заявленной точностью → связь с источниками → ведомость и замечания. Сохранять исходную систему координат, единицы, цепочку преобразований и локальное начало для устойчивых вычислений. Отличать высоту этажа от геометрии конкретного элемента.

**Расчёт.** Каждая функция регистрирует версию, входные размерности, обязательные параметры, допустимую область, единицы результата, источник методики и алгоритм округления. Значение связано с источником, допущением или ручным вводом. В протоколе видны применённая версия, промежуточные величины и ограничения. LLM помогает подобрать задачу и объяснить результат. Проверенные численные процедуры и квалифицированный инженер отвечают за утверждение методики и применимость.

## Задачи

| ID | Волна | После | Дни | Работа | Проверяемый результат |
|---|---:|---|---:|---|---|
| ENG01 | 1 | F01 | 4–7 | Создать минимальные синтетические IFC2x3 и IFC4 с отношениями, типами, свойствами, этажами и вложенными размещениями. Сравнить оба пути чтения, составить таблицу расхождений и форматов | **Готово** · [AiIfcModelIndex.h](../../src/core/engineering/AiIfcModelIndex.h), [IfcStepEngine.cs](../../dwg_core/Converters/IfcStepEngine.cs), `eng01_ifc_vs_mechanical_step_guard`, `testEng01SyntheticIfc2x3Ifc4ParitySchemaGuardAndDefects` |
| ENG02 | 1 | ENG01, F02, INT01 | 6–11 | Выбрать владельца индекса. Разбирать сущности с ограничением памяти, хранить отношения, единицы, свойства экземпляра и типа. Ввести отмену и выборку по ID. Трансформировать оси, повороты, вложенные размещения и отображения | **Готово** · [AiIfcModelIndex.h](../../src/core/engineering/AiIfcModelIndex.h), [AiIfcModelIndex.cpp](../../src/core/engineering/AiIfcModelIndex.cpp), [AiBimEngine.cpp](../../src/core/AiBimEngine.cpp), `testEng02IfcModelIndexTransformsCyclesCancellationAndResourceMetrics` |
| ENG03 | 1 | ENG02, B04 | 5–10 | Сравнение элементов, свойств, смены типа, этажа и положения. Разделить добавление, удаление, перемещение и изменение количества. Привязать замечание к обеим версиям | **Готово** · [AiIfcRevisionDiffer.h](../../src/core/engineering/AiIfcRevisionDiffer.h), [AiIfcRevisionDiffer.cpp](../../src/core/engineering/AiIfcRevisionDiffer.cpp), `testEng03IfcRevisionDiffRenumberingMoveDuplicatesAndDualAddresses` |
| ENG04 | 2 | ENG02, SDK04 | 8–15 | Прототип поставщика геометрии. Сравнить библиотеку и собственное подмножество представлений, отверстия, повторные вставки, проекции и стоимость поставки. Показать границы приближения для каждого элемента | **Готово** · [AiIfcGeometryProvider.h](../../src/core/engineering/AiIfcGeometryProvider.h), [AiIfcGeometryProvider.cpp](../../src/core/engineering/AiIfcGeometryProvider.cpp), `testEng04IfcGeometryExtrusionOpeningCutMappedReuseAndUnsupportedGuard` |
| ENG05 | 1 | INT01, F02 | 5–9 | Реестр расчётов. Первым вынести одну уже существующую функцию. Унифицировать источники напряжения и прочих параметров в двух реализациях, убрать противоречивые скрытые допущения. Согласовать параметры с инженером | **Готово** · [AiCalcRegistry.h](../../src/core/engineering/AiCalcRegistry.h), [EngineeringCalcProfile.cs](../../dwg_core/Core/EngineeringCalcProfile.cs), `eng05_unified_calc_profile_voltage`, `testEng05CalcRegistryUnifiedProfilesProvenanceAndIncompleteInputGuard` |
| ENG06 | 2 | ENG03, B03, OFF13 | 6–11 | Связать IFC, вставку блока, позицию XLSX и фрагмент PDF через явные ключи, словарь, подтверждённое соответствие и версию. Расширить B03 на несколько источников | **Готово** · [AiCrossSourceLinker.h](../../src/core/engineering/AiCrossSourceLinker.h), [AiCrossSourceLinker.cpp](../../src/core/engineering/AiCrossSourceLinker.cpp), `testEng06CrossSourceReconciliationProvenanceXrefDedupAndStaleCheck` |
| ENG07 | 2 | ENG04, CAD02 | 7–13 | Пространственная проверка на двух дисциплинах. Сначала кандидаты по границам, затем проверка по поддерживаемой геометрии, высоте и допуску. Показывать систему координат, тип контакта и область | **Готово** · [AiSpatialClashEngine.h](../../src/core/engineering/AiSpatialClashEngine.h), [AiSpatialClashEngine.cpp](../../src/core/engineering/AiSpatialClashEngine.cpp), `testEng07SpatialClash3DVsSeparatedZTouchUnknownElevationAndCoordMismatch` |
| ENG08 | 2 | ENG05, CAD03 | 6–11 | Извлечение инженерного графа. Привязки концов, переходы, ответвления, явные соединители, разрывы, двойные линии, компоненты связности. Разделить длину источника, проектную поправку и округление | **Готово** · [AiMepGraphExtractor.h](../../src/core/engineering/AiMepGraphExtractor.h), [AiMepGraphExtractor.cpp](../../src/core/engineering/AiMepGraphExtractor.cpp), `testEng08MepGraphExtractionCrossingGuardDoubleLineAndLengthBreakdown` |
| ENG09 | 2 | ENG08, INT03 | 6–12 | Подключить одну согласованную расчётную методику к графу. Учитывать область применимости, погрешность, недостающие параметры и версию нормативных данных. Исполнять локально и экспортировать проверяемый протокол | **Готово** · [AiMepGraphCalcVerifier.h](../../src/core/engineering/AiMepGraphCalcVerifier.h), [AiMepGraphCalcVerifier.cpp](../../src/core/engineering/AiMepGraphCalcVerifier.cpp), `testEng09MepGraphCalcVerificationToleranceNormFreshnessAndProtocol` |
| ENG10 | 3 | ENG06, ENG07, ENG09, OFF14 | 7–14 | Междисциплинарная ведомость с GlobalId, областью на чертеже, ячейкой и вычислением. Повторять только затронутые проверки. Сравнить инкрементальный и полный прогон | **Готово** · [AiIncrementalDisciplineRegister.h](../../src/core/engineering/AiIncrementalDisciplineRegister.h), [AiIncrementalDisciplineRegister.cpp](../../src/core/engineering/AiIncrementalDisciplineRegister.cpp), `testEng10IncrementalRegisterMatchesFullRunAndPreservesRemarks` |
| ENG11 | 3 | ENG10, INT08 | 6–12 | Адаптер проверок свойств и требований к информации, экспорт замечаний в согласованный внешний формат, например BCF. Уточнить поддерживаемые версии и перечень правил до реализации | Независимый просмотрщик открывает замечание у правильного элемента. Необработанное правило указано явно. Результат подтверждён на примере партнёра |

## Эталонные испытания

- **Координаты.** Сначала точка (1, 0, 0), затем поворот на 90° вокруг Z и перенос (10, 0, 0) в правой системе. Итог (10, 1, 0). Поменять порядок и убедиться, что тест различает результаты. Повторить с переводом мм в м, отражением и удалённым началом.
- **Идентичность.** Один GlobalId отсутствует, два совпадают, в новой ревизии изменились локальные номера. Стабильные связи сохраняются, сомнительные выдаются отдельно.
- **Количество.** Одна модель подключена как внешняя ссылка и отдельно как источник. Ведомость должна объяснять, какие экземпляры включены и почему.
- **Расчёт.** Взять согласованную таблицу нормальных, граничных, неполных и противоречивых входов. Задать допуск до запуска. Сопоставить с независимым источником и указать границы применения. Тестовые величины не являются проектными рекомендациями.

**Решение после прототипа.** Если согласованная 3D-библиотека не покрывает нужные объекты, продолжать сравнение свойств и количеств и выдавать кандидаты пересечений без окончательного заключения. Геометрию следующей категории оценивать по доле реальных пропусков.
