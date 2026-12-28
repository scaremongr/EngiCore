# Решение по чтению OOXML-контейнеров (.docx / .xlsx) — A07

## 1. Инвентаризация точек распаковки до исправления

До задачи **A07** все операции чтения и модификации OOXML в `src/core` обращались к единому методу `AiCadOfficeEngine::extractZipToDir`, который запускал внешние процессы оболочки (`System32\tar.exe` с резервным вызовом `powershell.exe` и `[System.IO.Compression.ZipFile]::ExtractToDirectory`):

1. `src/core/AiCadOfficeEngine.cpp` — `readDocumentContent` (ветка DOCX).
2. `src/core/AiCadOfficeEngine.cpp` — `readDocumentContent` (ветка XLSX).
3. `src/core/AiCadOfficeEngine.cpp` — `editWordDocument`.
4. `src/core/AiCadOfficeEngine.cpp` — `editExcelDocument`.
5. `src/core/AiCadOfficeEngine.cpp` — `buildGostDocx` (режим шаблона DOCX).
6. `src/core/AiWordProEngine.cpp` — `inspectWordStructure`.
7. `src/core/AiWordProEngine.cpp` — `mergeWordDocuments` (базовый документ).
8. `src/core/AiWordProEngine.cpp` — `mergeWordDocuments` (добавляемые документы).
9. `src/core/AiExcelProEngine.cpp` — `parseWorkbookFromXlsx` (используется в `inspectExcelStructure`, `auditExcelFormulas`, `readWorkbookForCompare`, `mergeExcelSpecs`).
10. `src/core/AiEvalEngine.cpp` — `unpackZipBytesForCheck`.

Дополнительно в ряде методов временные каталоги создавались строковым путём вручную без RAII-привязки к операции.

## 2. Рассмотренные варианты реализации

| Вариант | Плюсы | Минусы и причина выбора / отклонения |
|---|---|---|
| Внешние процессы `tar.exe` / `powershell.exe` | Использует системные утилиты | **Отклонён**: запуск внешних процессов, экранирование путей пользователя в командной строке PowerShell, отсутствие потоковых лимитов (число частей, байты, степень сжатия, таймаут), лишняя распаковка на диск при чтении |
| Приватный модуль `Qt6::ZlibPrivate` | Уже поставляется в `C:\Qt\...` | **Отклонён**: помечен как `internal_module` / `no_link`, заголовки и символы не являются публичным стабильным API Qt между версиями и конфигурациями |
| Внешние библиотеки (`libzip` / `QuaZip`) | Готовая библиотека | **Отклонён для этапа A**: требует отдельной бинарной поставки и согласования зависимостей одновременно для CMake и qmake на чистой Windows-машине |
| Встроенный модуль `AiOoxmlArchive` (`C++20` + потоковый RFC 1951 DEFLATE + ZIP/ZIP64) | Прозрачная лицензия репозитория AiCore, явная поставка в исходниках, полная поддержка CMake и qmake, ноль внешних зависимостей, прямое чтение частей в памяти без распаковки на диск | **Выбран**: даёт точный потоковый контроль лимитов, отмену через `AiToolCancellation`, защиту от Zip-Slip, символических ссылок, шифрования и неподдерживаемых методов сжатия |

## 3. Зафиксированная архитектура

- **Читатель контейнера**: [`AiOoxmlArchive`](../src/core/AiOoxmlArchive.h) ([реализация](../src/core/AiOoxmlArchive.cpp)) — потоковый разбор ZIP/ZIP64 и RFC 1951 (STORE=0, DEFLATE=8) с проверкой CRC-32, нормализацией путей внутри архива и блокировкой Zip-Slip (`../`, абсолютные пути, диски Windows, UNC), POSIX symlink-записей, шифрования и неизвестных методов сжатия.
- **Лимиты по умолчанию (`AiOoxmlLimits`)**:
  - `maxParts = 20000` (число записей в каталоге архива);
  - `maxEntryBytes = 256 MiB` (максимальный размер одной части);
  - `maxTotalBytes = 1 GiB` (суммарный объём распакованных частей за операцию);
  - `maxCompressionRatio = 200` (контроль zip-бомб после порога `ratioCheckMinBytes = 64 MiB`: белый рисунок или однородный лист в несколько мегабайт сжимается в сотни раз и в исправном файле);
  - `maxDurationMs = 120000` (ограничение по времени);
  - `maxArchiveFileBytes = 512 MiB`.
- **RAII-рабочий каталог**: `AiOoxmlWorkDir` поверх `QTemporaryDir` автоматически удаляет временный каталог при выходе из области видимости (включая ошибки и отмену).
- **Чтение без лишнего диска**: `AiCadOfficeEngine::readDocumentContent`, `AiExcelProEngine::parseWorkbookFromXlsx` и `AiEvalEngine` читают XML-части напрямую в память через `AiOoxmlArchive::readPart`; `extractZipToDir` полностью делегирует `AiOoxmlArchive::extractZipToDir` без запуска оболочки и без частичной публикации при сбое.
