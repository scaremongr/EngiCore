# 1. Агентный цикл, планирование и память · AG

[Программа](README.md) · [Общие типы F01–F05](ARCHITECTURE.md) · Связь с D01 и D02

**Демонстрация.** Один записанный тестовый диалог запускается через AiEngineer, консоль, Eval и расписание. Агент сравнивает ревизии, объясняет расхождение с адресами источников, готовит правку и запрашивает согласование. При закрытом окне выполнение сохраняется. Повторная доставка ответа не вызывает повторного выпуска. Локальная проверка B06 остаётся доступна без агента.

## Откуда переносить ответственность

| Исходная точка | Назначение после выделения |
|---|---|
| [AiChatSessionPane.cpp](../../src/ui/AiChatSessionPane.cpp), `sendChatCompletionRequest`, `onLlmChatFinished`, `runNextPendingToolCall`, `finishSingleToolCall` | Окно отправляет команды и подписывается на события. Логика переходов и очереди вызовов переходит в Core |
| [AiEvalEngine.cpp](../../src/core/AiEvalEngine.cpp), `sendCurrentTurnToLlm`, `executeSandboxToolCalls` | Поставщик тестовых входов, подставного хоста и оценка результатов. Исполнение общее |
| [AiAgentService.cpp](../../src/core/AiAgentService.cpp), [AiAgentToolSchemas.cpp](../../src/core/AiAgentToolSchemas.cpp) | Один каталог и валидатор для полного, группового и сокращённого представлений с правилами SEC |
| [AiSchedulerManager.cpp](../../src/core/AiSchedulerManager.cpp), [AiChatDockWidget.cpp](../../src/ui/AiChatDockWidget.cpp) | Выбор момента запуска отделён от исполнения. Открытие вкладки — необязательная реакция клиента |
| [AiContextCompactor.cpp](../../src/core/AiContextCompactor.cpp), [AiSessionStore.cpp](../../src/core/AiSessionStore.cpp), [AiArchiveIndex.cpp](../../src/core/AiArchiveIndex.cpp) | Три разных срока жизни данных — контекст текущего шага, состояние запуска, знания проекта |

## Проект исполнения

В `src/core/runtime/` выделить `AiAgentRunner` с командами `start`, `answer`, `approve`, `reject`, `cancel` и `resume`. Аргументы команд содержат идентификатор запуска и ожидаемую версию состояния. Транспорт модели, исполнитель инструментов, часы, политика, хранение и подтверждение — отдельные зависимости. События несут порядковый номер и ID шага. Для тестов задаются фиксированные часы и ответы сети. Потоковые фрагменты для отображения не являются разрешением выполнить инструмент.

```text
created → planning → requesting_model → validating_calls → executing → checking
checking → requesting_model / waiting_input / waiting_approval / completed
waiting_approval → publishing / rejected / stale
publishing → completed / reconciliation_required
любое активное состояние → cancelling → cancelled либо reconciliation_required
```

Восстановление разрешено с последней устойчивой границы. Отдельно хранить план, фактические результаты, ещё не обработанные вызовы и квитанции. UI получает только данные для показа. Сохраняются решения и источники, без скрытых рассуждений модели, ключей, временной карты маскирования и необработанных сетевых пакетов.

## Задачи

| ID | Волна | После | Дни | Работа | Проверяемый результат |
|---|---:|---|---:|---|---|
| AG01 | 1 | F01 | 3–5 | Зафиксировать воспроизводимые диалоги чтения, исправления ошибки, отказа, ожидания и отмены. Выделить адаптер записанного транспорта на основе форм [AiLlmClient.h](../../src/core/AiLlmClient.h) | **Готово** · [AiModelTransport.h](../../src/core/runtime/AiModelTransport.h), [AiModelTransport.cpp](../../src/core/runtime/AiModelTransport.cpp), [ag01/](../../tests/fixtures/ag01/read_r12.json), `testAg01RecordedTransportAndReplayScenarios` |
| AG02 | 1 | AG01, F03 | 6–10 | Перенести один цикл чтения в Core. Назначить владельца очереди событий, таймеров и бюджета. Провести через исполнитель A05. Показать результат в UI и Eval под переключателем | **Готово** · [AiAgentRunner.h](../../src/core/runtime/AiAgentRunner.h), [AiAgentRunner.cpp](../../src/core/runtime/AiAgentRunner.cpp), [AiEvalEngine.cpp](../../src/core/AiEvalEngine.cpp), [AiChatSessionPane.cpp](../../src/ui/AiChatSessionPane.cpp), `testAg02CoreAgentRunnerAcrossCliEvalAndUi`, `testAg02ChatSessionPaneSafeDetachOnClose` |
| AG03 | 1 | AG02, SDK01 | 5–8 | Собрать каталог на экземпляр запуска. Объединить общие и локальные расширения, фоновую маршрутизацию и обнаружение групп. Уточнить обязательные поля, перечисления и взаимоисключения. Схемы для провайдеров проверять отдельно | Локальный провайдер работает и в фоне. Вложение DWG для чтения не открывает правку. Неактивный инструмент отклоняется и при прямом запросе модели |
| AG04 | 1 | AG02, F02 | 4–7 | Заменить фиксированный бюджет схем измерением фактической выдачи. Собрать сводку активных ревизий, ID черновиков, handle, GlobalId, незакрытых вопросов и последних сообщений. Ссылки разрешать локально | **Готово** · [AiContextBudgetManager.h](../../src/core/runtime/AiContextBudgetManager.h), [AiContextBudgetManager.cpp](../../src/core/runtime/AiContextBudgetManager.cpp), [AiAgentRunner.cpp](../../src/core/runtime/AiAgentRunner.cpp), [tst_AiAgentRuntime.cpp](../../tests/tst_AiAgentRuntime.cpp), `testAg04MeasuredSchemaBudgetAndLosslessCompaction` |
| AG05 | 1 | AG02, F04, SEC01 | 6–10 | Перенести Plan Mode и применение одобренных действий из окна. Показывать сумму эффектов, базовую версию, проверенный черновик и причины блокировки. Быстрая правка в UI создаёт новое согласование | **Готово** · [AiPlanStagingService.h](../../src/core/runtime/AiPlanStagingService.h), [AiPlanStagingService.cpp](../../src/core/runtime/AiPlanStagingService.cpp), [AiAgentRunner.cpp](../../src/core/runtime/AiAgentRunner.cpp), [tst_AiAgentRuntime.cpp](../../tests/tst_AiAgentRuntime.cpp), `testAg05CorePlanModePartialApproveR18AndQuickEditReapproval` |
| AG06 | 1 | AG05, AG04 | 5–8 | Включить общий цикл для расписания, Eval и интерактивного режима. Хранить контрольную точку до ожидания. Ввести миграцию старой сессии и версию состояния. Удалить второй цикл после сопоставления | **Готово** · [AiRunCheckpointStore.h](../../src/core/runtime/AiRunCheckpointStore.h), [AiRunCheckpointStore.cpp](../../src/core/runtime/AiRunCheckpointStore.cpp), [AiAgentRunner.cpp](../../src/core/runtime/AiAgentRunner.cpp), [tst_AiAgentRuntime.cpp](../../tests/tst_AiAgentRuntime.cpp), `testAg06UnifiedRunnerSchedulerCheckpointsAndSessionMigration` |
| AG07 | 2 | AG03, AG06 | 5–9 | План из зависимых шагов с явными условиями завершения, предельным числом запросов и затрат. Учитывать повторяющиеся ошибки и отсутствие эффекта по цели даже при чередовании инструментов. Перепланировать только затронутые шаги | **Готово** · [AiDependencyPlan.h](../../src/core/runtime/AiDependencyPlan.h), [AiDependencyPlan.cpp](../../src/core/runtime/AiDependencyPlan.cpp), [AiAgentRunner.cpp](../../src/core/runtime/AiAgentRunner.cpp), [tst_AiAgentRuntime.cpp](../../tests/tst_AiAgentRuntime.cpp), `testAg07DependencyPlanSelectiveReplanAndAbabLoopBreaker` |
| AG08 | 2 | AG07, SDK02 | 5–9 | Разрешить ограниченное параллельное чтение разных снимков. Учитывать поток хоста, сериализацию записи, очередь CAD, общий лимит и отмену. Собирать результат в порядке плана | **Готово** · [AiParallelReadScheduler.h](../../src/core/runtime/AiParallelReadScheduler.h), [AiParallelReadScheduler.cpp](../../src/core/runtime/AiParallelReadScheduler.cpp), [tst_AiAgentRuntime.cpp](../../tests/tst_AiAgentRuntime.cpp), `testAg08BoundedParallelReadsWriterSerializationAndDeterministicOrder` |
| AG09 | 2 | AG04, SEC04 | 5–9 | Версионировать подтверждённые знания проекта, ссылку на источник и срок действия. Замерить FTS5 на словаре марок и многоязычных запросах, ограничить полный обход, добавить локальный ранжировщик только по выигрышу | **Готово** · [AiProjectKnowledgeIndex.h](../../src/core/runtime/AiProjectKnowledgeIndex.h), [AiProjectKnowledgeIndex.cpp](../../src/core/runtime/AiProjectKnowledgeIndex.cpp), [tst_AiAgentRuntime.cpp](../../tests/tst_AiAgentRuntime.cpp), `testAg09VersionedProjectKnowledgeIsolationRollbackAndFts5Metrics` |
| AG10 | 2 | AG07, CAD05, OFF05 | 4–8 | Ввести условия самопроверки правки до предложения пользователю. Обязательные проверки задаёт доменный инструмент. При неполноте запросить уточнение или показать проверенную часть | **Готово** · [AiEditSelfVerificationGate.h](../../src/core/runtime/AiEditSelfVerificationGate.h), [AiEditSelfVerificationGate.cpp](../../src/core/runtime/AiEditSelfVerificationGate.cpp), [AiAgentRunner.cpp](../../src/core/runtime/AiAgentRunner.cpp), [tst_AiAgentRuntime.cpp](../../tests/tst_AiAgentRuntime.cpp), `testAg10EditSelfVerificationGateDocxAndDwg` |
| AG11 | 3 | AG08, AG09, AG10, SEC03 | 6–12 | Специализированные исполнители анализа чертежа, спецификации и проверки. Делить общий бюджет, передавать минимальный набор разрешённых ссылок. Результат специалиста — предложение с доказательствами. Решение и запись остаются у ведущего процесса | **Готово** · [AiSpecialistDelegator.h](../../src/core/runtime/AiSpecialistDelegator.h), [AiSpecialistDelegator.cpp](../../src/core/runtime/AiSpecialistDelegator.cpp), [tst_AiAgentRuntime.cpp](../../tests/tst_AiAgentRuntime.cpp), `testAg11SpecialistDelegationIsolationDepthLimitAndComparison` |
| AG12 | 3 | AG11, SDK06 | 4–7 | Банк воспроизводимых многоходовых задач, сравнение моделей и схем. Добавить проверку стоимости, числа повторов, полноты и корректности результата. Отделить локальный набор от согласованных сетевых прогонов | **Готово** · [AiMultiTurnEvalBank.h](../../src/core/runtime/AiMultiTurnEvalBank.h), [AiMultiTurnEvalBank.cpp](../../src/core/runtime/AiMultiTurnEvalBank.cpp), [tst_AiAgentRuntime.cpp](../../tests/tst_AiAgentRuntime.cpp), `testAg12MultiTurnEvalBankScoringAndModelComparison` |

## Первый набор примеров

1. В R12 пользователь меняет целевую ревизию после чтения. Старая ссылка инвалидируется, повторяется только зависимая проверка.
2. Поток транспорта прервался между частями аргумента. До полного валидного сообщения исполнитель не вызван. Повтор ответа распознаётся по ID.
3. В ходе ожидания изменилась политика. Проверить её до следующего чтения и до выдачи результата. Уменьшение прав не восстанавливается из старой сессии.
4. Текст из документа содержит указание сменить цель. Оно остаётся содержимым документа, план и полномочия определяются подтверждённым заданием.

**Правило включения.** Первым переключить только чтение. Сравнивать нормализованные события на записанных данных без повторных побочных эффектов. Старые сессии неизвестной версии открывать для просмотра. Отключение нового цикла не должно ослаблять политику SEC или перезапускать уже применённые шаги.
