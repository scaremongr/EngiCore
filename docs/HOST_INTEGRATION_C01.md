# Интеграция хоста, конфликт версий и R18 (C01)

Документ фиксирует границу подключения хост-системы документооборота через `IAiHostBridge` / `AiHostRevisionCoordinator` (`src/core/AiHostRevisionCoordinator.{h,cpp}`), правила R18 и перечень адаптаций для внешнего проекта VProject.

## 1. Контракт `AiHostRevisionCoordinator`

- **Выбор двух ревизий из хоста (`runFromHost`)**:
  - Для каждого `docId` запрашивает `IAiHostBridge::getDocumentInfo(docId, info)`.
  - Если документ отсутствует → фиксируется в `unavailableDocs` и как `missing` в снимке (`complete = false`).
  - Если `!info.canLoad` (отказ в правах доступа) → фиксируется в `accessDeniedDocs` и как `unreadable` в `unchecked_items` (`complete = false`).
  - Доступные документы выгружаются во временный каталог текущей операции (`QTemporaryDir`, автоматически очищается при выходе из `runFromHost`), вычисляется SHA-256 и фиксируется `AiHostSourceGuard` (`docId`, `versionInt`, `versionExt`, `fileVersionMax`, `sha256`).
  - Расчёт выполняется тем же `AiChangeRegisterService::run`, поэтому локальный режим (B06/B07) и режим хоста выдают идентичные замечания и ведомости.

- **Защита публикации R18 (`verifySourceGuards`, `publishWithVersionGuard`)**:
  1. При активном профиле `AiRuntimeProfile::LocalPilot` публикация/создание новой версии жёстко блокируется (`blockedByPolicy = true`, 0 вызовов хоста).
  2. Повторная доставка с уже применённым `idempotencyKey` возвращает `ok = true`, `deduplicatedReplay = true` без повторного вызова `createDocumentVersion` / `uploadDocument` (вторая запись не создаётся).
  3. Перед записью повторно проверяются метаданные (`versionInt`, `versionExt`, `fileVersionMax`) и фактический SHA-256 содержимого всех исходных документов. При любом расхождении возвращается `ok = false`, `rejectedStale = true` и 0 мутирующих вызовов хоста.

## 2. Необходимые адаптации VProject (выполняются отдельно в репозитории VProject)

Самостоятельный репозиторий `AiCore` не меняет исходники `VProject`. При подключении реального `VProjectHostBridge` на стороне VProject требуются следующие адаптации:
1. Детерминированная выгрузка конкретной исторической ревизии (`versionInt` / `versionExt` / `fileVersionMax`), а не только последней активной версии.
2. Передача `AiHostDocumentInfo::canLoad` до попытки выгрузки BLOB для корректного различения отказа доступа и отсутствия документа.
3. Хранение/проверка `expected_sha256` и токена идемпотентности (`idempotency_key`) в процедурах создания новой версии и загрузки документа (защита R18 на стороне БД/сервера).
4. Интеграционный стенд запуска `VProject` для подтверждения обмена без тестовых заглушек.

**Граница пилота:** до прохождения отдельного интеграционного прогона с живым `VProject` пилот ограничивается локальными каталогами (`AiCoreCheck` B06 / `AiEngineer` B07).

## 3. Интернационализация, профили стандартов и нейтральный контракт хоста (`GLOB01–GLOB05`)

Для встраивания `AiCore` / `AiDwgCore` в произвольные международные CAD/EDM/CDE-хосты (вне `VProject` и `RU_GOST`) введён расширяемый контракт профиля:

- **Методы `IAiHostBridge` (`src/core/AiHostBridge.h`)**:
  - `activeStandardsProfileId()` — возвращает активный идентификатор стандарта (`"RU_GOST"`, `"ISO_5457"`, `"ASME_Y14"`, `"UNIVERSAL"`, по умолчанию `"RU_GOST"`).
  - `activeLocaleLanguage()` — язык системного промпта по умолчанию (`"ru"`, `"en"`, по умолчанию `"ru"`).
  - `hostSystemPromptAddendum()` — необязательный 3-й слой промпта, специфичный для хост-системы (по умолчанию пусто).
  - `hiddenToolNamesForProfile(const QString &standardsProfileId)` — дополнительный набор имён инструментов, скрываемых хостом для выбранного профиля.
  - Регистрация хоста через `AiHostRegistry::setHost(...)` / `registerDefaultHostFactory(...)` инкрементирует поколение провайдеров, сбрасывая кэши `openAiToolDefinitions*`.
- **Трёхслойный системный промпт (`AiDomainGuide`)**:
  1. Нейтральный базовый слой (`coreSystemPromptLayer`) без упоминаний конкретного хоста и региональных регламентов (без `VProject` / `783/пр`).
  2. Слой стандарта оформления и нормоконтроля (`standardsSystemPromptLayer` для `RU_GOST`, `ISO_5457`, `ASME_Y14`, `UNIVERSAL`).
  3. Дополнение хоста (`hostSystemPromptAddendum()` или хост-гид `hasHostDomainGuide()`).
- **Профильная фильтрация инструментов (`AiAgentService`)**:
  - Вне `RU_GOST` (`ISO_5457`, `ASME_Y14`, `UNIVERSAL`) из `openAiToolDefinitions`, `openAiToolDefinitionsForProfile` и `openAiToolDefinitionsForGroups` исключаются РФ-специфичные инструменты (`generate_iul_docx`, `assemble_expertise_booklet`, `parse_expertise_remarks`, `build_expertise_response_docx`) плюс `host->hiddenToolNamesForProfile(...)`.
  - Внутренние таблицы метаданных `toolDefinitions()` и `AiToolAccessPolicy::coreToolDescriptors()` остаются полными для политики доступа.
- **Стандарты чертежей DWG (`AiDwgCore` / `AiDwgEngine`)**:
  - `build_dwg_drawing` и `audit_dwg` принимают нейтральный `sheet` (алиас `gost_sheet`) и параметр `standard_profile` (`"RU_GOST"`, `"ISO_5457"`, `"ASME_Y14"`, `"UNIVERSAL"` или JSON-объект профиля); неизвестное непустое строковое значение отклоняется с ошибкой.
  - Поддерживаются форматы `A4..A0`, `ANSI A..E` (`LETTER`, `TABLOID`, `LEDGER`) и `ARCH A..E`, координационные сетки зон ISO 5457 / ASME Y14.1, штампы ISO 7200 (угол 1-й проекции) и ASME Y14.1 (угол 3-й проекции), имперские размерные форматы (`12'-6 1/2"` и `2.375"`), а также нейтральный аудит и оценка качества (`DrawingQualityScorer`, `DwgAuditor`, `DwgDeepAuditor`).
