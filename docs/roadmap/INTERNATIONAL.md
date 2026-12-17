# 5. Международная платформа · Единицы, правила и локализация

[Программа](README.md) · [Контракты](ARCHITECTURE.md) · B03, D07 и интерфейс D05

**Демонстрация.** Одна модель выпускается по двум утверждённым шаблонам, на двух языках и с разными единицами отображения. Переключение языка интерфейса не меняет расчёт, правила оформления или политику хранения. По сохранённому манифесту можно повторить выпуск старой ревизии.

## Что разделить

| Настройка | Что задаёт | Что не должна менять |
|---|---|---|
| Язык интерфейса и ответов | Переводы, подсказки, формат вывода дат, клавиатура, словари инструментов | Геометрию, права и численные входы |
| Локаль исходного документа | Разбор разделителей, единиц, кодировок, локальных заголовков | Профиль проекта и допуски без явного решения |
| `UnitCatalog` | Единицы, размерности, преобразования, неоднозначные обозначения | Печатный масштаб и местные проектные допущения |
| `StandardsPack` | Роли слоёв, бумагу, поля штампа, правила оформления, идентификаторы проверок | Право инициировать сеть или исполнять произвольный код |
| Профиль расчёта | Явные допущения, утверждённые таблицы и область применимости | Переписывать исходное значение, явно заданное инженером, без сообщения о конфликте |
| `DlpPack` | Категории и классификаторы для политики SEC | Ослаблять обязательные запреты организации |

Входные настройки сводить в неизменяемый снимок. Разрешение конфликтов описать для каждого типа данных. Для оформления применяются значение пакета, разрешённые уточнения организации и проекта. Явная единица самого документа имеет приоритет при чтении. Конфликт обязательных требований возвращает диагностику. Политика безопасности определяется только правилами SEC.

## Размещение и загрузка

Предлагаемый манифест в `packs/<id>/<version>/` содержит ID, семантическую версию пакета, совместимые версии схемы, исходный язык, список активов с хешами, зависимости, источники и условия поставки. Ключи внутри — устойчивые идентификаторы, например `DOC_CODE`, `SHEET_NUM` и `revision.date`. Отображаемые подписи и старые теги штампов — отдельные словари. Шаблон хранит ссылки на обязательные поля и правила размещения. Для закрытых активов допустим внешний управляемый каталог.

Проверка схемы и происхождения → разрешение зависимостей → проверка единиц и ссылок → фиксация версии и хешей → чтение C++ и передача необходимого подмножества в C# → запись манифеста результата. При недостающей обязательной версии выпуск останавливается. Локализация может показать исходную подпись с предупреждением. Подмена версии регламента по умолчанию недопустима.

## Задачи

| ID | Волна | После | Дни | Работа | Проверяемый результат |
|---|---:|---|---:|---|---|
| INT01 | 1 | F01 | 5–9 | Собрать общий словарь размерностей из [AiEngineeringTools.cpp](../../src/core/AiEngineeringTools.cpp), CAD и IFC. Разделить абсолютные и относительные температуры, длину, площадь, объём, расход, мощность и составные единицы. Задать однозначные ID для разных hp и ton | **Готово** · [AiUnitCatalog.h](../../src/core/intl/AiUnitCatalog.h), [UnitCatalog.cs](../../dwg_core/Core/UnitCatalog.cs), [AiEngineeringTools.cpp](../../src/core/AiEngineeringTools.cpp), `int01_unit_catalog_vectors`, `testInt01UnitCatalogParityAmbiguityTemperaturesAndFractionalFeet` |
| INT02 | 1 | F02, INT01 | 5–8 | Схема пакета, валидатор, каталог версий, локальные источники и отпечаток. Запретить исполняемые параметры в декларативном пакете. Обновление выполняется между запусками | **Готово** · [AiStandardsPackManager.h](../../src/core/intl/AiStandardsPackManager.h), [AiStandardsPackManager.cpp](../../src/core/intl/AiStandardsPackManager.cpp), `testInt02StandardsPackSchemaValidationSnapshotsAndNoExec` |
| INT03 | 1 | INT02, SEC01 | 4–8 | Отделить профиль языка, проектные стандарты, источники регламентов и категории DLP. Для ссылок на нормы хранить издателя, редакцию, дату проверки, область и источник. Отделить устаревший кэш от актуального заключения | **Готово** · [AiProfileSeparationGuard.h](../../src/core/intl/AiProfileSeparationGuard.h), [AiProfileSeparationGuard.cpp](../../src/core/intl/AiProfileSeparationGuard.cpp), `testInt03LanguageStandardsNormSourcesAndSec01ChannelIsolation` |
| INT04 | 1 | INT02, CAD01, OFF03 | 6–12 | Выделить совместимый профиль ГОСТ/СПДС из [GostStandards.cs](../../dwg_core/Core/GostStandards.cs), [GostSheetGenerator.cs](../../dwg_core/Builder/Macros/GostSheetGenerator.cs) и сборки DOCX. Поля штампов, слои, шкалы, листы, стили и штриховки. Связать старые поля через явные алиасы | **Готово** · [DrawingStandardProfile.cs](../../dwg_core/Core/DrawingStandardProfile.cs), [GostSheetGenerator.cs](../../dwg_core/Builder/Macros/GostSheetGenerator.cs), [AiDrawingProfile.h](../../src/core/intl/AiDrawingProfile.h), `int04_gost_profile_and_org_switch`, `testInt04GostSpdsProfileAliasesDwgAndDocxOrgSwitching` |
| INT05 | 1 | INT02 | 5–9 | Ввести локализацию основной цепочки через Qt-переводы и коды сообщений из C#. Отделить язык руководства [AiDomainGuide](../../src/core/AiDomainGuide.cpp), выбора инструментов, [веба](../../src/core/AiWebTools.cpp) и OCR. Русский и английский сценарии | **Готово** · [MessageCatalog.cs](../../dwg_core/Core/MessageCatalog.cs), [AiLocalizationCatalog.h](../../src/core/intl/AiLocalizationCatalog.h), [AiDomainGuide.cpp](../../src/core/AiDomainGuide.cpp), [AiWebTools.cpp](../../src/core/AiWebTools.cpp), `int05_message_codes_contract`, `testInt05LocalizationQtCsharpCodesBilingualRoutingNumbersAndOcr` |
| INT06 | 2 | INT04, INT05, ENG05 | 7–12 | Вынести локальные правила из аудита, ведомостей, MEP и сборки комплектов. Организовать подключаемую российскую выдачу ИУЛ и ответов на замечания через существующий провайдер | **Готово** (базовый слой правил и провайдера; привязка к реестру расчётов `ENG05` в треке ENG) · [AiRegionalRuleProvider.h](../../src/core/intl/AiRegionalRuleProvider.h), [AiRegionalRuleProvider.cpp](../../src/core/intl/AiRegionalRuleProvider.cpp), `testInt06NeutralRulesPluggableRussianProviderAndProfileIsolation` |
| INT07 | 2 | INT04, CAD11, OFF08 | 6–12 | Ввести каталог обозначений и шаблонов через интерфейс поставщика. Привязка по назначению и параметрам, контроль версии, единиц, якорей и условий использования. Импорт разрешённых DWT/DXF/DWG и DOCX с валидацией | **Готово** · [AiSymbolTemplateCatalog.h](../../src/core/intl/AiSymbolTemplateCatalog.h), [AiSymbolTemplateCatalog.cpp](../../src/core/intl/AiSymbolTemplateCatalog.cpp), `testInt07SymbolTemplateProviderRoleSwapImportValidationAndNoSilentFallback` |
| INT08 | 2 | INT06, INT07 | 8–15 | С партнёром выбрать один профиль вне текущей организации. Зафиксировать перечень реально поддержанных требований, листы, язык, проекцию, слои, коды, классификацию и шаблоны. Выбрать европейский или североамериканский сценарий по доступным эталонам | **Готово** (проверено на двух внутренних эталонных профилях без внешней сертификации) · [AiPilotProfileKit.h](../../src/core/intl/AiPilotProfileKit.h), [AiPilotProfileKit.cpp](../../src/core/intl/AiPilotProfileKit.cpp), `testInt08TwoInternalProfilesDeliverableSetAndNonCertificationManifest` |
| INT09 | 3 | INT08, CAD13, OFF12 | 6–11 | Расширить покрытие на сложные письменности, двунаправленный текст, вертикальные метрики и шрифты. Проверить старые кодировки, стили таблиц, переносы и PDF-поиск | **Готово** · [AiComplexScriptEngine.h](../../src/core/intl/AiComplexScriptEngine.h), [AiComplexScriptEngine.cpp](../../src/core/intl/AiComplexScriptEngine.cpp), `testInt09ComplexScriptsBidiCjkLegacyEncodingsFontFallbackAndDocxRoundtrip` |
| INT10 | 3 | INT08, SDK03 | 4–8 | Комплект разработчика профиля. Генератор пустого пакета, схема, проверка конфликтов, сравнение двух редакций и откат на локальную версию. Отдельно оценить второй рынок | **Готово** (SDK-пакетирование CMake `SDK03` в треке SDK) · [AiProfileSdkKit.h](../../src/core/intl/AiProfileSdkKit.h), [AiProfileSdkKit.cpp](../../src/core/intl/AiProfileSdkKit.cpp), `testInt10ProfileSdkScaffoldConflictDiffRollbackAndReproducibility` |

## Как выбирать первое международное расширение

1. Сохранить текущие ГОСТ-примеры в качестве проверки обратной совместимости. Разделить требования проекта, правила конкретного отдела и проверенные ссылки на издания стандартов.
2. Получить от партнёра разрешённые шаблон, комплект с замечаниями и описание приёмки. Рассматривать DIN, ISO, ASME, AIA как возможные источники конкретных правил разных уровней. Не объединять разные требования одной галочкой региона.
3. Сначала подтвердить простое отличие — лист, набор полей, единицу представления и правила слоя. Затем усложнить сценарий. Для классификаторов и библиотек условных обозначений отдельно подтвердить право использования и распространения.
4. При отсутствии партнёра закончить проверку механизма на двух внутренних профилях. Не записывать поддержку международного стандарта в свойства продукта до прохождения согласованных примеров.
