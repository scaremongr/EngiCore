# W7-2 · Журнал потока (Внешний GUI-контроллер и синтетический UI-стенд)

- **Ветка:** `w7/stream-2`
- **Worktree:** `D:/EngiCore-w7/w7-2`
- **Базовая ревизия:** `a4861ec` (`w7/integration`, интеграция W7-0 / W7-1 / W7-3 / W7-4)
- **Карточки:** `W7-2-01`, `W7-2-02`, `W7-2-03` (внешний контроллер Windows UI Automation и синтетический стенд PQA-02 / PQA-03)
- **Ограничения среды:** чистый Python 3.13.14 stdlib (0 внешних pip-пакетов) + Windows PowerShell 5.1 и системные сборки .NET (`UIAutomationClient`, `UIAutomationTypes`, `System.Windows.Forms`, `System.Drawing`).
- **Изоляция процессов:** контроллер взаимодействует строго по точному `-TargetPid` дочернего процесса, запущенного самим раннером, и всегда завершает дочерний PID в блоке `finally`. Сторонние окна и процессы пользователя не затрагиваются.
- **Границы владения:**
  - `docs/parallel/W7_STREAM2.md`
  - `qa/gui/uia_driver.ps1`
  - `qa/gui/synthetic_ui_fixture.ps1`
  - `qa/gui/run_gui_pqa.py`
  - Не изменены: `qa/contracts/*`, `tools/verify_product.ps1`, `src/ui/*`.

## Выполненные карточки и возможности контроллера

| Карточка | Статус | Ключевые артефакты и возможности |
|---|---|---|
| `W7-2-01` | Выполнено (harness) / Live EXE `BLOCKED` | `qa/gui/uia_driver.ps1` — внешний драйвер на базе .NET `UIAutomationClient`: `inspect` (поиск окна по точному `-TargetPid` с тайм-аутом, выгрузка дерева доступности `Name`, `ControlType`, `AutomationId`, `IsEnabled`, `IsOffscreen`, `BoundingRectangle`, снимок окна PNG через `PrintWindow` с резервом `CopyFromScreen`, фиксация разрешения экрана и DPI) и `click-and-verify` (поиск по `AutomationId`/`Name`, вызов `InvokePattern`, ожидание смены состояния с тайм-аутом, снимки до/после). |
| `W7-2-02` | Выполнено (harness) / Live EXE `BLOCKED` | `qa/gui/uia_driver.ps1` (`probe-latency`) + `qa/gui/synthetic_ui_fixture.ps1` + `qa/gui/run_gui_pqa.py` — независимый от Qt внешний замер отклика UI-потока (`SendMessageTimeout(WM_NULL)` + UIA-опрос с шагом 50 мс: `samples_ms`, `min/median/p95/max_latency_ms`, `stalls_over_350ms`, `stalls_over_600ms`, `process_alive`), проверка чувствительности на внесённой паузе 700 мс (`btnTriggerStall`), проверка чистого перезапуска процесса (завершение первого PID, запуск нового PID, проверка чистого состояния). |
| `W7-2-03` | Выполнено (harness) / Live EXE `BLOCKED` | Per-Monitor V2 DPI awareness в `uia_driver.ps1` (`window_dpi`, `system_dpi`, `effective_dpi`, `scale_percent` и фактические размеры снимков), проверка доступности кнопки возврата превью после скрытия (`PQA-03`: `IsEnabled=true`, `IsOffscreen=false`, смена текста `Hide Preview` -> `Restore Preview`), интеграция с `tools/verify_product.ps1` (возврат кода `2 = BLOCKED` при отсутствии собранного `AiEngineer.exe`, никогда не ложный `PASS`). |

## Покрытие DPI и доступности

- `uia_driver.ps1` включает `SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)` для получения точных физических координат окна и фактического масштаба монитора.
- В отчёте фиксируются: `screen` (`device_name`, `width`, `height`, `working_width`, `working_height`, `bits_per_pixel`), `dpi` (`window_dpi`, `system_dpi`, `effective_dpi`, `scale_percent`) и фактические размеры PNG-снимков с SHA-256.
- На текущем стенде зафиксировано: `3840x2160`, `system_dpi=144` (`150%`), размеры окна фикстуры `1290x810` px. Расширенная матрица `1366x768` / `1920x1080` при `100/125/150%` на живом `AiEngineer.exe` выполняется после сборки EXE.

## Команды и результаты проверок

1. Самопроверка внешнего GUI-контроллера на синтетической фикстуре (`--self-test`):
```bash
PYTHONDONTWRITEBYTECODE=1 python3 D:/EngiCore-w7/w7-2/qa/gui/run_gui_pqa.py --self-test --out-dir D:/EngiCore-w7/w7-2/artifacts/qa/gui_selftest
```
Результат: **exit code `0` (`PASS`)**:
- `inspect_and_dpi`: `PASS` (`17` элементов дерева доступности, найдены `btnTogglePreview`, `lblPreviewState`, `txtChatInput`, `btnTriggerStall`; экран `3840x2160`, `scale_percent=150%`, PNG `1290x810`).
- `pqa03_preview_hide_restore`: `PASS` (`Preview: Visible` -> `Preview: Hidden`, кнопка `Restore Preview` доступна `IsEnabled=true`, `IsOffscreen=false` -> восстановлено `Preview: Visible`, снимки до/после сохранены).
- `pqa02_normal_latency`: `PASS` (`21` замер, `min=0.28 ms`, `median=0.39 ms`, `p95=0.62 ms`, `max=8.06 ms < 350 ms`, `stalls_over_350ms=0`, `stalls_over_600ms=0`, `process_alive=true`).
- `pqa02_stall_sensitivity` (внесённая пауза `700 ms` в UI-потоке): `PASS` (`25` замеров, `p95=8.18 ms`, `max=713.14 ms >= 600 ms`, `stalls_over_350ms=1`, `stalls_over_600ms=1`, `click_verified=true`).
- `process_restart`: `PASS` (чистое завершение первого PID без принудительного kill, запуск свежего PID, подтверждено чистое состояние `Preview: Visible` и `Stalls: 0`).

2. Режим по умолчанию (как вызывается `tools/verify_product.ps1` без `--self-test` при отсутствии `AiEngineer.exe`):
```bash
PYTHONDONTWRITEBYTECODE=1 python3 D:/EngiCore-w7/w7-2/qa/gui/run_gui_pqa.py --out-dir D:/EngiCore-w7/w7-2/artifacts/qa/gui_blocked
```
Результат: **exit code `2` (`BLOCKED`)**:
- `BLOCKED: AiEngineer.exe not found (searched: D:\EngiCore-w7\w7-2\build_cmake\bin\Release\AiEngineer.exe); external GUI harness self-test PASS`
- Самопроверка контроллера сохранена в `ui/harness_selftest/`, итоговый отчёт `ui/gui_pqa_report.json` фиксирует `status: "BLOCKED"`.

## Явный статус блокера для живого `AiEngineer.exe`

- **Live `AiEngineer.exe` GUI run: `BLOCKED`** до сборки `AiEngineer.exe` или передачи пути через `--build-dir` / `--exe`.
- Когда `AiEngineer.exe` будет собран и передан в `run_gui_pqa.py` (напрямую или через `tools/verify_product.ps1 -Level Gui -BuildDir <path>`), раннер автоматически запустит его в изолированном `APPDATA` / `LOCALAPPDATA` / `AICORE_TELEMETRY_PATH`, выполнит `inspect`, `probe-latency` и проверку рестарта процесса.
