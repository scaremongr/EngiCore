# Границы параллельной работы

[Назначения](AGENT_BOARD.md) · [Интеграция](INTEGRATION.md) · [План CAD](roadmap/CAD.md)

| Область | Владелец (поток) | Как действовать при пересечении |
| --- | --- | --- |
| `app/*`, `src/ui/*` (главное окно, чат, настройки, UI диагностики) | `P1 · Agent UI` (`UI01–UI04`) | Не менять схемы инструментов и C#-парсер без согласования с `P2`/`P3`. |
| `dwg_core/Rendering/*`, `dwg_core/DwgRenderer.cs`, `PlotSettings` в `DwgInspector.cs` | `P2 · Plot-PDF` (`PLOT01–PLOT04`, в `main`) | Не пересекается с `P3` (`GostStandards`/`Builder`/`Audit`), если правки в `Rendering` изолированы. |
| `src/core/AiDomainGuide.*`, `AiHostBridge.*`, `src/core/intl/*`, `dwg_core/Builder/*`, `dwg_core/Audit/*` | `P3 · Global Core` (`GLOB01–GLOB05`) | Координировать с `P4`/`P6` порядок изменения `AiDwgEngine.cpp` и `AiAgentToolSchemas.cpp`. |
| `src/core/AiEvalEngine.cpp`, `src/core/AiEvalBenchmark.*`, наборы тест-фикстур CAD | `P4 · CAD Benchmarks` (`BENCH01–BENCH04`) | Новые кейсы добавлять отдельными блоками/хелперами; оптимизацию схем (`AiAgentToolSchemas.cpp`) синхронизировать с `P3`. |
| `.github/*`, `tools/*`, `.gitignore`, регламенты | `P5 · GitHub Ops` (`OPS01–OPS02`) | Общие правила для всех PR и worktree. |
| `src/core/twin/*`, `tests/tst_AiTwin.cpp`, `docs/specs/BUILDING_IR_V1.md` | `P6 · Building IR & Sync` (`SYNC01–SYNC04`) | Изолированный модуль и отдельный тест-таргет; в `AiAgentToolSchemas.cpp`/`AiAgentService.cpp` вносится минимальный регистрационный патч интегратором. |
| `src/core/engineering/AiIfcBuilder.*`, `tests/tst_AiEng.cpp` (новые 3D-секции) | `P8 · 3D OpenBIM` (`BIM3D01–BIM3D04`) | Чистый C++20 без обязательных тяжёлых внешних 3D-библиотек (см. `BUILDING_IR_V1.md`). |
| `CMakeLists.txt`, `src/core/*.pri`, `src/ui/*.pri`, `tests/tst_AiCore.cpp`, `src/core/AiAgentToolSchemas.cpp` | Координатор (`main`) | Новые направления по возможности выносят код в отдельный подкаталог и отдельный тест-таргет (как `src/core/twin/`), принося в общие файлы минимальный diff; конфликты при слиянии разрешает интегратор `main` по одному PR за раз. |

Границы относятся и к поведению кода. Даже изменение одного внутреннего метода может затронуть сериализацию, кэш, сохранность DWG или обработку ошибок. Перед изменением общей части указать карточку, файлы, старый и новый пример ответа, совместимость и тесты. Согласовать одного исполнителя и порядок включения. До решения можно готовить независимые тесты и реализацию за существующим интерфейсом.

Отдельные деревья изолируют файлы Git, но внешние процессы, временные пути и пользовательские настройки могут быть общими. Для каждого прогона использовать свои каталоги и копии данных, не завершать чужие процессы и не очищать общие кэши.
