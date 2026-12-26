# Goal Wave 5 · Stream 4: документация v1.0, демо-проекты, руководство SDK, релизный бандл (`W5-4-01 .. W5-4-05`)

Ветка: `goal/w5-docs-demos-and-v1-release` от `origin/main` `8d292a3`. Перед каждой карточкой перечитывать её требования из этого файла.

## Границы файлов потока

Разрешено редактировать и создавать:
- `README.md`, `README.en.md`, `docs/USER_QUICKSTART.md`, `docs/SDK_DMS_INTEGRATION_GUIDE.md`, `docs/RELEASE_NOTES_1.0.0.md`
- `docs/AGENT_BOARD.md`, `docs/VERIFICATION_AND_CI.md`, `docs/GOAL_W5_S4_RELEASE_DOCS.md`
- `examples/mech_reducer_eskd_iso/**`, `examples/mep_power_and_hvac/**`
- `tools/generate_demo_projects.ps1`, `tools/generate_demo_projects.sh`, `tools/package_release.ps1`
- `.github/workflows/release.yml`, `.github/workflows/ci-windows.yml`

Не трогать: `src/**`, `app/**`, `cli/**`, `dwg_core/**`, `tests/**`, `CMakeLists.txt`, `*.pri`, `*.pro`.

## Очередь карточек

| ID | Статус | Коммит | Зависимости | Задача и критерий приёмки |
|---|---|---|---|---|
| `W5-4-01` | `[x]` | см. журнал | — | `README.md`, `README.en.md`, `docs/USER_QUICKSTART.md`. Приёмка: нет устаревших предупреждений; флаги, пункты меню, имена файлов и команды найдены в коде. |
| `W5-4-02` | `[ ]` | — | — | `docs/SDK_DMS_INTEGRATION_GUIDE.md`. Приёмка: примеры C++ компилируются с заголовками SDK, ключи политик взяты из кода. |
| `W5-4-03` | `[x]` | см. журнал | — | `examples/mech_reducer_eskd_iso`, `examples/mep_power_and_hvac`. Приёмка: каждый вызов инструмента из промптов выполнен на собранном `AiCoreCheck --mcp`, числа в README получены движком. |
| `W5-4-04` | `[ ]` | — | `W5-4-01`, `W5-4-03` | Три демо и `QUICKSTART.md` в portable-архиве, их проверка в smoke-тесте; экшены на Node 24; `RELEASE_NOTES_1.0.0.md` в публикации релиза. |
| `W5-4-05` | `[ ]` | — | все | `docs/RELEASE_NOTES_1.0.0.md`, `docs/AGENT_BOARD.md`. **Ворота CI:** `verify_linux.sh --all`, зелёные `EngiCore Windows CI` и `EngiCore Release & Artifacts`. |

## Правила проверки

- Сигнатуры, флаги и пути сверяются с кодом ветки. Чего в коде нет, того нет и в документации.
- Инструменты вызываются через `AiCoreCheck --mcp`: это тот же путь проверки аргументов и политик, что и в чате.
- В `release.yml` на время ворот добавлена ветка потока; перед слиянием строку нужно убрать.

## Расхождения постановки с кодом

- Макроса `AICORE_VERIFY_ABI()` в репозитории нет. Есть функция `aiCoreVerifyHostAbi(AICORE_ABI_VERSION, &err)`; она и описана в руководстве.
- `AiFirstRunWizard` знает один демо-проект: `kDemoFolder = "house_2f_pilot"` (`app/AiFirstRunWizard.cpp`). Остальные два лежат рядом в `examples/`, но открываются через «Файл → Открыть рабочую папку…».
- В схеме `build_cad_3d` на `8d292a3` нет параметра `mates`, поэтому из чата и MCP он отклоняется как `unknown_argument`, хотя движок его поддерживает. Параметр открывает Поток W5-1 (`d9f23a0`).
- `examples/sdk_dms_host_sample/MockDmsHost.cpp` возвращает из `loadEnterpriseAdminPolicy()` ключи `dlpMaskingScope`, `allowAutonomousMode`, `auditLogEnabled`. Ядро читает `dlp_masking_scope`, `allow_autonomous_mode`, `audit_log_enabled` вместе с `force_audit_log`, поэтому политика примера не действует.
- `dwg_core/Builder/Macros/SchematicGenerator.cs` определяет число фаз и сечение по марке кабеля только с буквой «х» или «x». Запись «5×2,5» со знаком «×» молча считается однофазной: на листе 28,8 А вместо 9,6 А при оценке листа 100. В демо передаются `phases` и `section_mm2`. Нужна карточка владельцу `dwg_core`.
- `inspect_step_iges` в MCP вне `readonly` отклоняется как `external_process_forbidden`, хотя встроенный движок STEP внешних процессов не запускает. Эталонный STEP проверен прямым вызовом библиотеки.
- В продольном разрезе из 3D вал штрихуется, по ЕСКД он показывается нерассечённым. Оценка листа это не учитывает.

## Журнал

- Ветка создана от `8d292a3`.
- `W5-4-03`: 5 + 5 промптов. Цепочки инструментов выполнены через MCP на сборках `8d292a3` и `b48d0d1` (W5-1), отказов нет. `mates[]` проверен на W5-1, запасной вариант с `translate` на обеих. Эталонный STEP прочитан встроенным движком: 4 детали, 420×160×140 мм. Ответы языковой модели не проверялись.
- `W5-4-01`: README на двух языках и памятка. Подписи кнопок и меню сверены с `app/` и `src/ui/`, режимы `--mcp` проверены запуском: `readonly` отклоняет запись, `plan` оставляет черновик во временной папке, `autonomous` пишет в проект. После слияния W5-1 убрать из «Ограничений» обоих README пункты про `inspect_pdf_booklet` и `mates[]`.
