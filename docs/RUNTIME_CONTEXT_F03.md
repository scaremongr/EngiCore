# AiCore · Контекст запуска и границы владения зависимостями (F03)

Реализация: [`AiRunContext.h`](../src/core/runtime/AiRunContext.h), [`AiRunContext.cpp`](../src/core/runtime/AiRunContext.cpp), [`AiToolAccessPolicy.h`](../src/core/AiToolAccessPolicy.h), [`AiAgentService.h`](../src/core/AiAgentService.h), [`cli/main.cpp`](../cli/main.cpp).

## 1. Состав `AiRunContext` и инварианты безопасности

1. **Идентификация без полномочий:** `runId` — информационный идентификатор запуска (`run_<16hex>`). Подмена `run_id` или `_`-служебных полей в аргументах модели вырезается на уровне `AiToolAccessPolicy::stripReservedServiceArgs` и не даёт прав.
2. **Строгий allowlist каналов (`unknown_channel`):** допустимы только зарегистрированные каналы (`programmatic`, `trusted_api`, `interactive_chat`, `chat`, `cli_headless`, `eval`, `bridge`, `scheduler`, `plan_review`, `plan_apply`, `local_pilot`, `local_pilot_trusted`, `forced_local_pilot`, `readonly`, `test_harness`). Неизвестный или пустой канал получает отказ до создания артефактов или запуска инструментов.
3. **Пауза и повторная авторизация:** `markPaused(true)` переводит контекст в режим ожидания; до вызова `reauthorizeForResume(freshPolicy, ...)` любой инструмент отклоняется с кодом `run_reauth_required`. Повторная авторизация пересекает права через `intersectWith` и не может расширить исходные ограничения или обойти `LocalPilot`.
4. **Таймаут и независимая отмена:** каждый запуск владеет собственным `std::shared_ptr<std::atomic_bool> cancelToken` и необязательным лимитом `timeoutMs` (`run_timeout_exceeded`, `run_cancelled`). Отмена одного запуска не затрагивает соседние запуски.

## 2. Владение зависимостями между потоками

- `AiRunContext` содержит только чистые типы значений (`QString`, `AiToolExecutionContext`, `std::shared_ptr<std::atomic_bool>`) и **не наследует `QObject`**, поэтому безопасно передаётся в рабочие потоки (`QThread::create` / `std::thread`).
- `AiScopedRunContext` привязывает текущий `const AiRunContext *` и `AiToolCancelScope` через `thread_local` на время выполнения в вызывающем или рабочем потоке (`executeTool`, `prepareBackgroundTool`, `executeBackgroundTool` и `AiCoreCheck`).
- `AiAgentService`, виджеты `AiCoreUi` и провайдеры `IAiHostBridge`/`IAiToolProvider` не перемещаются в произвольные рабочие потоки: фоновый исполнитель получает только снимок аргументов `AiBackgroundToolTask` и копию `AiRunContext`.
