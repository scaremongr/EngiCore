# AiCore / EngiCore · Волна 4, поток 4: отказоустойчивый LLM-транспорт (`S4-01..S4-06`)

Бортовой журнал ветки `goal/w4-llm-transport-and-cli-vision` (от `origin/main` `5191d88`).
Перед каждой карточкой перечитывайте её требования из этого файла.

## Границы владения

**Файлы потока:** `src/core/AiLlmClient.{h,cpp}`, `src/core/AiCliSubscriptionBackend.{h,cpp}`,
`src/core/runtime/AiModelTransport.{h,cpp}`, `tests/tst_AiLlmTransport.cpp`,
`tests/AiCoreLlmTransportTests.pro`, этот журнал. Точечная регистрация теста — в `CMakeLists.txt`,
`AiCoreAll.pro`, `tools/verify.ps1`, `tools/verify_linux.sh`.

**Не трогать:** `AiAgentService.*`, `AiAgentToolSchemas.cpp`, `AiAgentRunner.*`, `AiChatSessionPane.*`,
`AiChatDockWidget.*`, `AiCore_global.h`, `AiHostBridge.*`, `dwg_core/**`, `AiWord*`, `AiExcel*`, `AiPdf*`,
`app/**`, `tests/tst_AiCore*.cpp`.

## Протокол

1. Статусы: `[ ]` не начата, `[~]` в работе, `[x]` готова, `[!]` заблокирована (с причиной).
2. После карточки: `git diff --check`, паритет `CMakeLists.txt` ↔ `.pri`, `AiCoreLlmTransportTests`
   и `AiCoreAgentTests` через `tools/verify_linux.sh`.
3. Ворота CI: после `S4-03` и после `S4-06` — `verify_linux.sh --all`, push, зелёный `EngiCore Windows CI`.
4. На карточку минимум 3 офлайн-теста: успех, битый ответ провайдера, граничный многоходовый или
   потоковый сценарий. Временные файлы не остаются после запроса.

## Очередь

| ID | Статус | Коммит | Название |
|---|---|---|---|
| `S4-01` | `[x]` | `07ae86b` | Подписанные `thinking` / `redacted_thinking` Anthropic на многоходовых tool-вызовах |
| `S4-02` | `[x]` | — | `thought_signature` / `extra_content` в SSE и `reasoning_content` (Gemini, DeepSeek, OpenRouter) |
| `S4-03` | `[~]` | — | Vision PNG и надёжный разбор вызовов в CLI-подписках. **Ворота CI #1** |
| `S4-04` | `[ ]` | — | Адаптация параметров при HTTP 400 и обрезка по `max_tokens` |
| `S4-05` | `[ ]` | — | Gemini usage/кэш, idle-watchdog SSE, метаданные транспорта |
| `S4-06` | `[ ]` | — | Контрактный стенд: loopback HTTP/SSE и mock CLI. **Ворота CI #2** |

## Требования

### `S4-01` · Подписанные блоки Anthropic

**Дефект.** Парсеры JSON и SSE теряют `signature`, `signature_delta` и `redacted_thinking`, а сборщик истории
отправляет только `text` и `tool_use`. Второй ход после инструмента получает HTTP 400.

- Парсеры сохраняют упорядоченный массив `{type, thinking, signature}` / `{type, data}` в поле
  `_anthropic_thinking_blocks` внутри `rawAssistantMessage`.
- `convertOpenAiToAnthropicBody` возвращает блоки перед `text` и `tool_use` в исходном порядке. Блок без подписи
  не отправляется. Незавершённый tool-ход без подписанного блока отправляется без `thinking`.
- Проверка: JSON и SSE с побайтовой доставкой, затем второй ход с `tool_result`.

### `S4-02` · Расширения tool-call и reasoning

**Дефект.** `PendingTool` в SSE хранит только `{id, name, args}`; `_turn_reasoning` добавляет лишь часть вызывающих.

- SSE сохраняет `extra_content`, `thought_signature`, `provider_specific_fields`, вложенные объекты сливаются
  по индексам. Результат эквивалентен `parseOpenAiResponse`.
- Оба парсера кладут `_turn_reasoning` в `rawAssistantMessage`, если есть и вызовы, и рассуждение.
- `buildOpenAiChatBody` сохраняет `extra_content` для Gemini. `Off` даёт `none` только там, где модель это умеет.

### `S4-03` · CLI: зрение и разбор вызовов

**Дефект.** `image_url` вырезается из истории; разбор ловит только закрытый `<tool_call>`.

- Изображения текущего хода пишутся во временный каталог запроса (`0700` на POSIX) как `vision_turn_<N>_<K>.png`,
  каталог удаляется по завершении, отмене и в деструкторе.
- Codex получает `--image <path>`, Claude — `--add-dir`, Gemini — свой аналог; в промпте указан точный путь.
  Работает при `profile.supportsVision == true`.
- Разбор: незакрытый финальный тег, блоки ` ```tool_call ` и ` ```json `, литерал `</tool_call>` внутри строки JSON,
  висячие запятые, неэкранированный перенос строки.

### `S4-04` · Адаптация параметров и обрезка

- `max_tokens` Anthropic по умолчанию `8192` вместо `4096`.
- При HTTP 400 на `reasoning_effort`/`thinking`, `temperature`, `cache_control`, `stream_options` запрос повторяется
  без проблемного параметра; вывод запоминается для пары `baseUrl + model` на время жизни процесса.
- Обрезанный вызов помечается `truncatedByMaxTokens` и получает подсказку для самоисправления.
- Ответ, обрезанный посреди текста, дозапрашивается и склеивается.

### `S4-05` · Gemini, прокси, телеметрия

- Кэшированные токены Gemini (`cached_content_token_count`, `prompt_tokens_details.cached_tokens`), несколько
  изображений в одном tool-ходе, watchdog простоя SSE с настраиваемым таймаутом, не обрывающий долгое рассуждение.
- `AiModelTransport` хранит метаданные: fallback, `cachedTokens`, `truncatedByMaxTokens`, `cliVisionFilesCount`, TTFT.

### `S4-06` · Контрактный стенд

- `QTcpServer` на `127.0.0.1:0` и mock CLI: двухходовые сценарии Anthropic, Gemini и DeepSeek, откат при 400
  с памятью capability, доставка PNG и очистка каталога, watchdog и `abort()`.

## Журнал решений

- **Окружение.** Работа идёт в отдельном рабочем дереве: в основном лежат незакоммиченные правки потока 3.
- **`S4-01` · поколения Claude.** Начиная с Claude 4.7 API отвечает HTTP 400 на `budget_tokens`, поэтому для версий
  от 4.6 отправляется `thinking: {type: adaptive}` и `output_config.effort`, для прежних — `budget_tokens`.
  `Off` на моделях, где рассуждение не отключается, превращается в `effort: low`. `temperature` не отправляется
  моделям от 4.7 и вместе с рассуждением.
- **`S4-01` · незавершённый tool-ход.** Модели до 4.5 требуют, чтобы открытый ход начинался с подписанного блока.
  Если его нет, ход завершается без `thinking`, следующий вопрос пользователя снова идёт с ним. Адаптивные модели
  такого требования не имеют.
- **`S4-01` · порядок блоков.** Рядом с блоками хранится `_anthropic_block_layout`: при чередовании
  `thinking → text → thinking → tool_use` блоки возвращаются на исходные места. Поля с префиксом `_` не уходят
  в OpenAI-совместимые API.
- **`S4-01` · проверка.** До правки 5 из 6 новых тестов падали, после — все проходят.
- **`S4-02` · один разбор на два режима.** SSE собирает из фрагментов обычный объект ответа и передаёт его тому же
  коду, что и JSON. Параллельные вызовы Gemini и Ollama с одинаковым `index: 0` больше не склеиваются.
  Ошибка провайдера посреди потока — это ошибка запроса, а не готовый ответ.
- **`S4-02` · OpenRouter.** `reasoning_details` возвращаются без изменений в открытом tool-ходе: в них лежат подписи
  и зашифрованное рассуждение. Изображение листа после результата инструмента не закрывает ход.
- **`S4-02` · Gemini 3+.** Если вызов сделала другая модель и подписи нет, подставляется
  `skip_thought_signature_validator`. Значение взято по памяти, на текущей странице документации Google его найти
  не удалось; без подписи такой запрос отклоняется в любом случае.
- **`S4-02` · чужие поля.** `extra_content` и `provider_specific_fields` удаляются для OpenAI, DeepSeek, GigaChat
  и YandexGPT: они остаются в истории после смены модели.
- **`S4-02` · `Off`.** `none` — Gemini 2.5 Flash и GPT-5.1+, `minimal` — GPT-5, `low` — o-серия, Gemini 2.5 Pro и 3+.
  Моделям без рассуждения параметр не отправляется.
- **`S4-02` · проверка.** До правки падали все 7 новых тестов, после — проходят.
