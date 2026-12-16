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
