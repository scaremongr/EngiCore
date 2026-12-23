# Техническое задание: перевод `VProject` на бинарный `AiCore SDK`

- **Статус:** Черновик (ТЗ)
- **Дата:** 2026-12-23
- **Область:** `EngiCore (AiCore)` + `VProject`
- **Выбранный подход:** Вариант 1 — Prebuilt SDK (бинарники + `.lib` + `.pdb` + публичные `.h`)

---

## 1. Цель

Отвязать сборку `VProject` от исходников `AiCore`:

- `AiCore` (`AiCore.dll`, `AiCoreUi.dll`, `AiDwgCore`) собирается, тестируется и версионируется **исключительно в своём репозитории** (`EngiCore` / `AiCore`).
- `VProject` потребляет готовую версию **AiCore SDK** (бинарники + `.lib` + `.pdb` + публичные `.h`), без git-сабмодуля `ai_core` и без проектов-обёрток `qt/AiCore` и `qt/AiCoreUi`.

---

## 2. Состав и формат пакета `AiCore SDK`

### 2.1. Именование и версионирование

- Формат версии: SemVer `MAJOR.MINOR.PATCH` (например `1.2.0`, либо `1.2.0-rc.1`).
  - `PATCH` — бинарно-совместимые фиксы внутри `.cpp` (пересборка `AiLib` не обязательна, достаточно заменить `.dll` / `AiDwgCore`).
  - `MINOR` / `MAJOR` — изменения публичных `.h` / структур / vtable `IAiHostBridge` (требуют обновления SDK и пересборки `AiLib`).
- Имя архива:
  `AiCoreSDK-<version>-win64-msvc2022-qt6.10.1.zip`
  *(либо раздельные архивы `release` и `debug`, чтобы CI `VProject` не качал тяжёлые Debug-символы).*

### 2.2. Структура архива SDK

```text
AiCoreSDK-<version>/
├── sdk_manifest.json          # version, git_commit, abi (msvc, qt, cpp_std, net_tfm), sha256 всех файлов
├── aicore_sdk.pri             # drop-in qmake-файл для подключения из .pro потребителей
├── include/
│   ├── AiCore/                # публичные заголовки из ai_core/src/core (*.h, включая *_global.h)
│   └── AiCoreUi/              # публичные заголовки из ai_core/src/ui (*.h, включая *_global.h)
├── lib/
│   ├── release/
│   │   ├── AiCore.lib
│   │   ├── AiCoreUi.lib
│   │   ├── AiCore.pdb
│   │   └── AiCoreUi.pdb
│   └── debug/
│       ├── AiCore.lib
│       ├── AiCoreUi.lib
│       ├── AiCore.pdb
│       └── AiCoreUi.pdb
└── bin/
    ├── release/
    │   ├── AiCore.dll
    │   ├── AiCoreUi.dll
    │   └── AiDwgCore/         # AiDwgCore.exe + все .dll/.config зависимости
    └── debug/
        ├── AiCore.dll
        ├── AiCoreUi.dll
        └── AiDwgCore/         # Debug-сборка AiDwgCore (для локальной отладки)
```

### 2.3. Обязательные требования к ABI (критично для C++/Qt на Windows)

Чтобы SDK гарантированно стыковался с `VProject` без падений кучи и несовместимости символов, сборка SDK в `AiCore` должна фиксировать те же параметры, что заданы в `qt/common.pri` и `.gitlab-ci.yml` репозитория `VProject`:

1. **Архитектура и компилятор:** `x64`, MSVC 2022 (`vcvars64.bat`, toolset v143).
2. **Qt:** `Qt 6.10.1` (`msvc2022_64`), совпадение мажорной и минорной версии Qt с `VProject`.
3. **Стандарт C++:** `/std:c++20 /Zc:__cplusplus`.
4. **CRT:** строго `/MD` для `release`, строго `/MDd` для `debug`.
5. **Имена DLL без суффикса версии:** `AiCore.dll` / `AiCoreUi.dll` (`CONFIG += skip_target_version_ext`), сохраняя `VERSIONINFO` в ресурсах DLL.
6. **PDB в Release:** включать `/Zi` + `/DEBUG` (`force_debug_info`), чтобы `SYMBOLS/` в `VProject` продолжал получать полные символы для разбора дампов.
7. **Delay-load `Qt6Pdf.dll`:** сохранить существующее поведение линковки `AiCore.dll`/`AiCoreUi.dll`, совместимое с `packaging/windows/collect-client.ps1` в `VProject`.
8. **TargetFramework для `AiDwgCore`:** `net48` (как в `.gitlab-ci.yml` и `tools/build_aidwgcore.ps1`), чтобы клиентам не требовался отдельный .NET 8 Runtime.
9. **Защита от несовместимого SDK на этапе компиляции и запуска:** добавить в `AiCore_global.h` константы `AICORE_SDK_VERSION` / `AICORE_ABI_VERSION` (макросы + функция `aiCoreAbiVersion()`), чтобы `AiLib` проверял совпадение ABI на старте модуля.

---

## 3. Изменения на стороне репозитория `AiCore` (`EngiCore`)

1. **Явный список публичных заголовков:**
   - В `src/core/AiCore.pri` / `CMakeLists.txt` явно разделить `PUBLIC_HEADERS` (все заголовки, экспортирующие `AICORE_EXPORT` / `AICOREUI_EXPORT` и типы, на которые ссылается `AiLib` и тесты) и внутренние заголовки (если есть).
   - Убедиться, что публичные заголовки самодостаточны (не тянут внутренние `.h` вне `include/AiCore` и `include/AiCoreUi`).
2. **Скрипт сборки и упаковки SDK (`tools/package_sdk.ps1`):**
   - По аналогии с существующим `tools/package_release.ps1`, но собирает именно **SDK для встраивания** (без `windeployqt` — Qt-runtime поставляет сам `VProject`).
   - Параметры: `-Version`, `-Configs @('Release','Debug')`, `-QtRoot`, `-DwgFramework net48`, `-OutDir`, `-ZipPath`.
   - Выполняет:
     1. Сборку `AiCore` + `AiCoreUi` (Release и Debug).
     2. Сборку `AiDwgCore` (`net48`, Release и Debug).
     3. Прогон всех собственных тестов `AiCore` (`AiDwgCore --self-test`, `AiCoreTests`, `AiCoreSecurityTests`, `AiCoreContractTests`, `AiCoreAgentTests`, `AiCoreUiTests`) — **без зелёных тестов пакет не собирается**.
     4. Копирование артефактов в структуру из п. 2.2, генерацию `aicore_sdk.pri` (на основе `ai_core_use.pri`) и `sdk_manifest.json` с SHA-256.
     5. Упаковку в `.zip`.
3. **Публикация артефакта SDK (CI / релиз):**
   - Поскольку корпоративный GitLab имеет версию 11.x–12.1 (без встроенного Generic Package Registry), поддержать публикацию в один из уже используемых каналов (выбрать один на старте):
     - **Вариант A (проще всего для текущей инфраструктуры):** внутренний FTP `VP_DEPS_FTP` (`ftp://autobuild.dmt.msk/aicore-sdk/`, по аналогии с `libcrypto-3-x64.dll` в `.gitlab-ci.yml`) или сетевая папка сборочного сервера (`\\...\aicore-sdk\`).
     - **Вариант B:** артефакты CI-пайплайна GitLab (`jobs/artifacts/<tag>/download`) или GitHub Releases (если раннер имеет доступ).
   - Поддержать локальный режим разработчика: переменная окружения `AICORE_SDK_DIR` может указывать напрямую на локально собранный SDK (например, `C:\2_WORK\AiCore\artifacts\sdk-dev`).

---

## 4. Изменения на стороне репозитория `VProject`

### 4.1. Файл фиксации версии и скрипт подтягивания SDK

- Добавить в корень `vproject` файл **`aicore-sdk.json`** (под версионным контролем git):

  ```json
  {
    "version": "1.2.0",
    "url": "ftp://autobuild.dmt.msk/aicore-sdk/AiCoreSDK-1.2.0-win64-msvc2022-qt6.10.1.zip",
    "sha256": "<expected_sha256>"
  }
  ```

- Добавить скрипт **`tools/fetch_aicore_sdk.ps1`**:
  - Читает `aicore-sdk.json`.
  - Если в `third_party/AiCoreSDK/<version>/sdk_manifest.json` уже лежит валидная версия — выходит сразу (идемпотентность, кэширование).
  - Иначе скачивает архив (с поддержкой локального пути/кэша и переменной `AICORE_SDK_DIR`), проверяет `sha256`, распаковывает в `third_party/AiCoreSDK/<version>/` (сама папка `third_party/AiCoreSDK/` добавляется в `.gitignore`).
  - Разворачивает рантайм-файлы нужной конфигурации (`Release` / `Debug`):
    - `AiCore.dll`, `AiCoreUi.dll`, `AiDwgCore/*` → `BUILDS(d)/bin64/exe/`
    - `AiCore.lib`, `AiCoreUi.lib`, `AiCore.pdb`, `AiCoreUi.pdb` → `qt/LIBS64(d)/` (либо напрямую линкуется из `third_party/AiCoreSDK/<version>/lib/<cfg>`, а `.pdb` копируются в `SYMBOLS/`).

### 4.2. Удаление сабмодуля и сборных обёрток

1. Удалить git-сабмодуль `ai_core` (`.gitmodules`, запись в git index, папку `ai_core/`).
2. Удалить обёртки:
   - `qt/AiCore/AiCore.pro`
   - `qt/AiCoreUi/AiCoreUi.pro`
   - `tools/build_aidwgcore.ps1` (больше не нужен в `vproject`, т.к. `AiDwgCore` приходит готовым в SDK).
3. В `qt/VProjectAll.pro`:
   - Убрать `AiCore` и `AiCoreUi` из `SUBDIRS`.
   - Убрать `AiCoreUi.depends = AiCore`.
   - Изменить `AiLib.depends = GenWordDocLib Logger`.

### 4.3. Перевод `.pro`-проектов на SDK

Заменить прямые пути `../../ai_core/src/core` и `../../ai_core/src/ui` на подключение `aicore_sdk.pri` (через общий helper, например `qt/aicore_sdk_consumer.pri`, который резолвит `AICORE_SDK_DIR` или `third_party/AiCoreSDK/current`) в:

- `qt/AiLib/AiLib.pro`
- `qt/AiLibTests/AiLibTests.pro`
- `qt/AiDlpTests/AiDlpTests.pro`
- `qt/AiDrawingMarkupTests/AiDrawingMarkupTests.pro` (если он активен и использует заголовки `AiCore` — проверить и либо перевести на SDK, либо перенести в `AiCore`, если тестирует внутренности `AiCoreUi`).

### 4.4. Обновление CI и тестов `VProject`

1. В `.gitlab-ci.yml`:
   - Убрать `GIT_SUBMODULE_STRATEGY: recursive` и `GIT_CONFIG_PARAMETERS: "'submodule.recurse=false'"` (если других сабмодулей в `vproject` нет).
   - В `build-x64-psql` заменить шаг `tools\build_aidwgcore.ps1` на:
     `powershell -NoProfile -ExecutionPolicy Bypass -File tools\fetch_aicore_sdk.ps1 -Config Release`
   - Сохранить копирование `AiCore.pdb` / `AiCoreUi.pdb` в `SYMBOLS/` и наличие `AiCore.lib` / `AiCoreUi.lib` в артефактах (для стадии `unit_test`).
   - В `package-client-msi` поведение сохраняется: `packaging/windows/collect-client.ps1` уже забирает `AiCore.dll`, `AiCoreUi.dll`, `AiDwgCore/` и delay-load `Qt6Pdf.dll` из `BUILDS/bin64/exe`.
2. В `tools/run_ai_tests.ps1`:
   - Убрать шаг `[2/4] AiCore Standalone C++ QTest suite` (сборку `ai_core\cli` и `ai_core\tests` — они теперь прогоняются в CI репозитория `AiCore`).
   - Оставить и расширить прогон в `vproject`:
     1. Smoke-проверка `AiDwgCore.exe --self-test` из разложенного SDK (гарантирует целостность пакета в `BUILDS(d)`).
     2. `AiLibTests` (интеграционные тесты `AiLib` поверх SDK).
     3. `AiDlpTests` (тесты DLP + политики администрирования, добавить в общий скрипт).
     4. `tools/vproject_mcp/test_mcp_server.py`.

---

## 5. Сценарий работы разработчика после перехода

1. **Обычная разработка в `VProject` (не трогая `AiCore`):**
   - Клонирует `vproject` (без `--recursive`), запускает `tools\fetch_aicore_sdk.ps1 -Config Debug` (или это делает `qt/build_all.bat` / pre-build шаг) → собирает `VProject` в Qt Creator / `jom` как обычно.
2. **Одновременная доработка фичи на стыке `AiCore` + `VProject`:**
   - В `AiCore` правит код и прогоняет `tools\package_sdk.ps1 -Configs Debug -OutDir <путь>\artifacts\sdk-dev`.
   - Задаёт локально `AICORE_SDK_DIR=<путь>\artifacts\sdk-dev` — `VProject` мгновенно подхватывает свежие `.h`/`.lib`/`.dll`/`.pdb` без коммитов, пушей и перепаковки архивов.
3. **Релиз новой версии `AiCore` в `VProject`:**
   - В `AiCore` ставится git-тег `v1.x.y` → собирается и публикуется SDK-архив → в `vproject` обновляются 3 строки в `aicore-sdk.json` (`version`, `url`, `sha256`).

---

## 6. Критерии приёмки (Definition of Done)

1. В репозитории `vproject` отсутствует папка `ai_core`, `.gitmodules` не ссылается на `ai_core`, в `qt/VProjectAll.pro` нет `AiCore` и `AiCoreUi`.
2. Чистый `git clone` `vproject` + `tools/fetch_aicore_sdk.ps1` + полная сборка Release и Debug проходят с 0 ошибок.
3. `tools/run_ai_tests.ps1` проходит для `Debug` и `Release` (`AiDwgCore --self-test`, `AiLibTests`, `AiDlpTests`, `test_mcp_server.py`).
4. В `BUILDS/bin64/exe` и `BUILDSd/bin64/exe` присутствуют `AiCore.dll`, `AiCoreUi.dll`, `AiLib.dll`, `AiDwgCore\AiDwgCore.exe`; в `SYMBOLS/` попадают `AiCore.pdb` и `AiCoreUi.pdb`.
5. Джоба `package-client-msi` собирает валидный MSI/Setup с работающим AI-модулем и `AiDwgCore`.
6. Локальный override через `AICORE_SDK_DIR` позволяет отлаживать `AiCore` + `VProject` совместно с переходом по шагам отладчика в исходники `AiCore` (через `.pdb`).

---

## 7. Открытые решения перед реализацией

1. **Где хостим архивы SDK:** внутренний FTP (`ftp://autobuild.dmt.msk/aicore-sdk/`), сетевая шара или артефакты GitLab/GitHub?
2. **Один архив (Release + Debug вместе) или два раздельных (`-release.zip` и `-debug.zip`)?** *(Два раздельных заметно экономят трафик и место в CI, т.к. Release-пайплайну Debug не нужен.)*
3. **Судьба `qt/AiDrawingMarkupTests`:** перенести в `AiCore` или оставить в `vproject` поверх SDK?
