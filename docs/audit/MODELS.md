# Models audit: does EngiCore work with any LLM?

**Verdict: not universal yet.** It handles mainstream OpenAI-style cloud models well: normal tool calls, streaming, and temperature / max_tokens / reasoning rejections. It breaks with small local models, tool calls written as text, GigaChat tools, DeepSeek and Kimi thinking models after the second question, and small context windows.

**Final run: 45 passed, 55 failed (100 results).** 31 test slots fail; 21 of them are single-case and 10 have several rows. The failing set was identical in two consecutive runs; one slot (2 rows) was then added and the suite run once more.
- Test file, the only repo file I created: `C:\1_WORK\EngiCore-audit\tests\independent\engines\tst_AuditModels.cpp`. Nothing is committed and no product code was changed.
- All traffic went to a loopback mock. No real provider, key or user setting was used.
- "Confirmed" means our side was observed in the test. Server reactions are mocked from provider docs or server source.
- Agent-level slots use `AiAgentRunner` + `AiLiveLlmTransport`. The chat window uses `AiProtectedChatTransport` (`AiChatSessionPaneRunner.cpp:192`), which by reading passes errors through unchanged. The GUI itself was not run.

Paths below are relative to `C:\1_WORK\EngiCore-audit\src\core\` unless noted; LLM = `AiLlmClient.cpp`.

## 1. Defects

### Critical (silently wrong or incomplete result)
| id | Input | Engine result | Expected / source | Location | Slot |
|---|---|---|---|---|---|
| M1 | Answer ends with `content_filter`, Claude `model_context_window_exceeded`, or `length` when the user set an output limit | Run is `Completed`; nothing says the answer is cut | Mark as incomplete. OpenAI API reference; docs.claude.com handling-stop-reasons ("Treat the response as truncated") | LLM:1709; runner ignores the flag, `runtime/AiAgentRunner.cpp` handleModelResponse (891) | truncatedOrFilteredAnswerIsReportedByRunner (3) |
| M2 | Stream closes cleanly with no `finish_reason` or `[DONE]`, or sends `{"error":"text"}` | "Площадь помещения 12" accepted as complete | Error or truncated mark. OpenAI streaming reference | LLM:2473 (only network errors), 3622-3700 | cutStreamWithoutFinishIsNotCompleteAnswer (2) |
| M3 | Empty content + reasoning + `finish_reason=length` | Unfinished reasoning shown as the answer | No answer was produced | LLM:3579-3582 | reasoningCutByLimitIsNotShownAsAnswer |
| M4 | Ollama with default settings | App assumes 65,536 tokens; Ollama default is 4,096 below 24 GiB VRAM. Ollama then silently drops the oldest messages (from its source `server/prompt.go`, not run) | docs.ollama.com/context-length | LLM:2033 | contextWindowGuessIsNotAboveRealWindow(ollama-default) |

### Major
| id | Input | Engine result | Expected / source | Location | Slot |
|---|---|---|---|---|---|
| M5 | Tool call as text: Hermes `<tool_call>`, LM Studio `[TOOL_REQUEST]`, Mistral, Llama 3.1, JSON block | 0 calls; run `Completed`, no tool executed, raw call shown as the answer | lmstudio.ai/docs/developer/openai-compat/tools | LLM:3448-3608. A Hermes-form extractor exists (`AiCliSubscriptionBackend.cpp:1650`) but is used for CLI only | textToolCallIsExecutedNotShownAsAnswer (5), agentRunDoesNotCompleteWithRawToolCallText |
| M6 | DeepSeek or Kimi thinking model: a tool was used, then the user asks a second question | `reasoning_content` not returned; HTTP 400, 1 request, no recovery | api-docs.deepseek.com/guides/thinking_mode; platform.kimi.ai K2 thinking guide | LLM:2917, 2943 (`i > lastUserIdx`); 3595 also drops it from plain answers | deepSeekReasoning…, kimiReasoning…, serverRequiringReasoningIsAnswered (2) |
| M7 | GigaChat tool loop | Result sent as role `tool` + `tool_calls` | Role `function` with `name`, `function_call`. developers.sber.ru/docs/ru/gigachat/llms-full.txt | LLM:2887-3195 (only the declarations are converted, 3181) | gigaChatToolLoopUsesFunctionRole |
| M8 | Server rejects tools (Ollama, vLLM), system role (Gemma 2) or images (llama.cpp) | Run fails after 1 request | Retry without the feature. vLLM `serving_chat.py`, Gemma 2 template | LLM:902; `AiAgentRunner.cpp:946-972` | rejectedFeatureIsRetriedWithoutIt (4) |
| M9 | Context overflow error | Run fails after 1 request | The UI code promises compaction and retry | Recovery in `src\ui\AiChatSessionPaneRunner.cpp:2307-2343` is bypassed because live chats use the core runner (by reading) | contextOverflowIsRecoveredByLiveRunner |
| M10 | Window 4096 (normal, economy) or 8192 (normal) | ~9,700 / ~4,200 tokens sent anyway, no warning | Fit or warn | AiAgentRunner before the first request | requestFitsConfiguredWindow (3 of 8 fail) |
| M11 | Compaction | Adds a second system message | Qwen3.5 template: "System message must be at the beginning."; GigaChat allows one | `runtime/AiContextBudgetManager.cpp:~588` | compactedHistoryHasOneSystemMessage |
| M12 | Compaction when the request had an image | The engineer's request text disappears | The task must survive | same file, ~357 (reads string content only) | compactionKeepsUserRequestWithImage |
| M13 | Window guess by name | solar 500,000 (real 4,096; `contains("sol")`); gemma-2 32,768 or 128,000 (8,192); phi-3-4k 128,000 (4,096); gpt-4 128,000 (8,192); gpt-3.5-turbo 128,000 (16,385) | Model cards / configs | LLM:2033, 2049 | contextWindowGuessIsNotAboveRealWindow (6 more rows) |
| M14 | `/v1/models` of vLLM (`max_model_len`) and llama.cpp (`meta.n_ctx_train`) | Ignored, 32,768 shown | vLLM `protocol.py`, llama.cpp server README | LLM:2732-2781 | modelListReportsServerContextWindow (2) |
| M15 | Mistral reasoning (content is an array) | "Empty answer" error | docs.mistral.ai/capabilities/reasoning | LLM:3467, 3661, 3313 | mistralReasoningContentArrayIsRead |
| M16 | Text-only profile, or GigaChat, with an image in history | `image_url` still sent | Text only; GigaChat uses `attachments` | LLM:2887 | textOnlyProfileNeverSendsImages, gigaChatImagesAreNotSentAsImageUrl |
| M17 | DeepSeek preset uses `deepseek-chat` | Announced as discontinued 2026-07-24 | api-docs.deepseek.com/updates | LLM:2136 | presetModelsAreNotRetired |
| M18 | Chat moved to another provider: Kimi ids to Claude, OpenAI ids to Mistral | Invalid ids sent unchanged | Claude pattern `^[a-zA-Z0-9_-]+$`; Mistral-7B v0.3 template: 9 alphanumeric characters | LLM:3702, 2887 | foreignToolCallIdsAreValidForTarget (2) |

### Minor
| id | Finding | Location | Slot |
|---|---|---|---|
| M19 | `</think>` without an opening tag stays in the answer | LLM:3551 | thinkingWithoutOpeningTag… |
| M20 | llama.cpp and Gemini overflow wording not recognised | `AiContextCompactor.cpp:1750` | overflowWordingIsRecognised (2) |
| M21 | User window below 4096 replaced by 32,768 | LLM:2100 | userWindowBelow4kIsRespected |
| M22 | Ollama: "reasoning off" sent as `think`, which its OpenAI endpoint docs do not list; reasoning returned in the wrong field | LLM:3129, 2943 | ollamaReasoningOff…, ollamaReceivesReasoning… |
| M23 | No `include_usage` for Ollama, LM Studio/vLLM, custom servers, so token counts can be missing | LLM:3167 | localServersAreAskedForStreamUsage |
| M24 | Gemini per-minute 429 treated as permanent | LLM:1862 | geminiPerMinuteLimitIsRetried |
| M25 | Vision not detected for Qwen3.5, o3-2025-04-16, deepseek-flash | LLM:1991 | visionOfKnownMultimodalModels (3) |
| M26 | Two streamed calls, no ids, both index 0, are merged. Not silent: the arguments fail to parse. Robustness case, no provider source | LLM:594-674 | parallelCallsWithoutIdsStaySeparate |
| M27 | CLI ids restart at `cli_call_1` every answer. Harm after switching provider is suspected | `AiCliSubscriptionBackend.cpp:1655` | cliCallIdsAreUniqueAcrossTurns |

**Suspected, by reading only:**
- Gemma 3 / Mistral templates may reject non-alternating roles after compaction.
- Retry-After is capped at 30 s (LLM:1933).
- First-token limit is 300 s when streaming, which may be short for long prompts on a CPU; it can be changed only by env/option.
- The connection test never tries a tool call.
- Claude is always treated as 200k, so 1M models compact early.

## 2. Smallest sensible fixes
- **M1-M3:** treat every end reason except `stop`/`tool_calls`/`end_turn`/`stop_sequence` as incomplete, and also a missing one. Carry the flag through the runner and show "ответ неполный". Never promote reasoning to the answer when the reason is `length`.
- **M4, M13, M14, M21:** order of trust: user value (any size), server metadata, learned from an overflow error, then a cautious guess. Use 4096 for Ollama unless known. Match whole name parts, not `contains("sol")`.
- **M5:** when `tool_calls` is empty, run a text extractor extended with the four other forms. Accept only names from the offered tool list, so quoted examples are not executed.
- **M6:** for DeepSeek and Kimi, store and return reasoning for every assistant message while tools are sent. The existing test at `tests\tst_AiCore.cpp:2440` asserts the opposite and must change.
- **M7, M16, M18, M22:** one adapter step per provider just before sending (roles, images, ids, reasoning field).
- **M8, M9:** move recovery from the UI into AiAgentRunner: drop the rejected feature once, or compact once and retry. Without native tools, use the text protocol already used for CLI.
- **M10:** measure prompt + tools first; switch to economy and fewer tool groups, else stop with a clear message.
- **M11, M12:** append the digest to the first system message; read text parts of array content.
- **M15:** join `text` parts; send `thinking` parts to reasoning.
- **M17:** update the preset and migrate saved profiles.

## 3. Prompt size (system prompt + tool schemas)
Counted with the public Qwen3-8B tokenizer; other tokenizers will differ. Free space must still hold the chat, tool results and the answer.

| Mode | Tokens | Free at 4k | 8k | 16k | 32k |
|---|---|---|---|---|---|
| Normal, auto, base (14 tools) | 6,710 | none | 1,482 | 9,674 | 26,058 |
| Normal, auto, DWG (19) | 9,603 | none | none | 6,781 | 23,165 |
| Normal, all tools (49) | 37,288 | none | none | none | **none** |
| Economy, auto, base | 3,083 | 1,013 | 5,109 | 13,301 | 29,685 |
| Economy, auto, DWG | 4,056 | 40 | 4,136 | 12,328 | 28,712 |
| Economy, all tools | 14,382 | none | none | 2,002 | 18,386 |

Economy mode is a manual switch; I found no automatic switch for small windows. The product's own estimate (bytes / 3.2) is about 30% too high here, which is the safe side.

## 4. Compatibility matrix
"Tested" = mock run; "read" = code and docs only.

| Model class | Status | Evidence |
|---|---|---|
| OpenAI and compatible cloud | Works; cut or filtered answers not reported | Tool loop, 3 parameter fallbacks, 9 stream forms tested; M1 |
| Anthropic | Works for normal chat (existing tests); window-exceeded not reported; ids from other providers can be invalid | M1, M18 |
| Gemini | Mostly works; per-minute limit and overflow not recovered | M20, M24; schemas tested |
| OpenRouter | Works; per-model tool support not read | Window metadata, keep-alive comments tested; `supported_parameters` read |
| DeepSeek (thinking) | **Fails** on the next question after tool use; old preset model | M6, M17 |
| Kimi thinking | **Fails** the same way | M6 |
| Mistral | Reasoning models **fail**; id format after a provider switch is a risk | M15, M18 |
| GigaChat | Plain chat: read only. Tools and images do **not** follow the API | M7, M16 |
| YandexGPT | Not verified (folder/model handling only read) | - |
| Ollama, tool-capable | Degrades: silent loss of history at the default window | M4, M22, M23 |
| LM Studio / vLLM / llama.cpp, native tool parsing | Works if the window is set by hand to 16k+ | M10, M14 |
| Same, without a tool parser | **Fails**: raw call shown, or HTTP 400 | M5, M8 |
| No tools or no system role (Gemma 2) | **Fails** | M8 |
| 4k window | **Fails** in normal mode; economy has almost no room | M10 |
| 8k window | Economy only | M10 |
| CLI subscriptions | Not run, by the rules | M27 read/unit only |

## 5. Three changes that would most improve universality
1. **A capability record per server + model** (tools, system role, vision, window, reasoning rules), filled from server metadata and rejected requests, with recovery inside AiAgentRunner and text tool calls as the fallback. Covers M5, M8, M9, M14, M25.
2. **Real window handling:** trustworthy window size, automatic economy mode and smaller tool set, clear refusal when it cannot fit. Covers M4, M10, M13, M20, M21.
3. **Provider adapters plus honest completion status.** Covers M1-M3, M6, M7, M11, M12, M15, M16, M18, M22.

If only a few small fixes are possible first: M1-M3, M6 and M17.

## 6. Checked and correct (42 passing checks)
- 9 stream forms: CRLF, byte-by-byte UTF-8, comments, no `[DONE]`, usage-only chunk, no space after `data:`, plain JSON, and others.
- 9 argument forms: string, object, double-encoded, fenced, trailing comma, empty, null, truncated, garbage (the last two correctly flagged).
- 3 parameter fallbacks; Retry-After; mid-stream error objects; full tool loop; missing call ids (JSON and SSE).
- All 49 tool schemas avoid type arrays, `oneOf`, `$ref` and similar; 49 is below OpenAI's limit of 128.
- Overflow wording of OpenAI (2), Anthropic, Mistral, LM Studio; 5 window cases; OpenRouter window; 3 vision guesses.

The other 3 passes are test setup, cleanup and the size measurement.

## 7. Not checked
- Real providers, real local models and CLI programs (forbidden), so answer quality of small models is unknown.
- YandexGPT behaviour, the Windows-only HTTP path, real slow-server timeouts, the GUI.
- Unverified references: the exact DeepSeek 400 wording (the rule itself is documented); the Kimi wording is from a forum post; Groq rejecting `reasoning_content` (no source found).

## 8. Questions for the owner
1. What is the smallest supported window? 8k in economy mode looks realistic; 4k does not.
2. Should text tool calls that write files always need confirmation? I would say yes.
3. If a model cannot see images, should the run continue on OCR text with a note, or stop and ask?
