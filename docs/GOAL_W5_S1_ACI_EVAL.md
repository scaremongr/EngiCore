# Wave 5 · Stream 1 (`W5-1`) — Full Wave-4 Engine ACI Schema Wiring, File-Boundary Policies, Cookbooks & Industrial Eval Suite

- **Ветка:** `goal/w5-aci-unification-and-eval`
- **Базовый коммит:** `8d292a3` (`origin/main`)
- **Зона владения файлами:**
  - `src/core/AiAgentToolSchemas.cpp`
  - `src/core/AiAgentService.h`, `src/core/AiAgentService.cpp`
  - `src/core/AiFileBoundaryPolicy.h`, `src/core/AiFileBoundaryPolicy.cpp`
  - `src/core/AiToolAccessPolicy.cpp`
  - `src/core/AiDomainGuide.h`, `src/core/AiDomainGuide.cpp`
  - `src/core/AiBimEngine.cpp`, `src/core/AiCadOfficeEngine.cpp` (точечная маршрутизация/проброс готовых вызовов)
  - `src/core/AiEvalEngine.h`, `src/core/AiEvalEngine.cpp`
  - `tests/tst_AiWave4Product.cpp`
  - `docs/GOAL_W5_S1_ACI_EVAL.md`

## Очередь карточек (`W5-1-01 .. W5-1-06`)

| ID | Статус | Задача | Коммит / Проверка |
|----|--------|--------|-------------------|
| `W5-1-01` | `[ ]` | Открытие `AiPdfVisualDiffEngine` (Redline-Diff), `AiPdfVectorExtractor` (PDF → DXF), 2D PDF-таблиц, титула/содержания/нумерации тома и PDF-сверки в канонической витрине и `AiFileBoundaryPolicy` / `AiToolAccessPolicy` / `AiWorkspaceOverlay` | — |
| `W5-1-02` | `[ ]` | Открытие нативного `STEP AP214` (`AiStepExchange`), `mates[]`, `AiMaterialCatalog`, разрезов ЕСКД/ISO, `auto_zoom_issues` в `build_cad_3d`, `inspect_step_iges`, `slice_ifc_to_dwg` и DWG-инструментах | — |
| `W5-1-03` | `[ ]` | Открытие новых возможностей `Twin` и `OpenBIM IFC4` (двухлинейные стены, проёмы, `mech_assembly_v1`, вальмовые крыши, MEP `IfcFlowSegment`, `Qto_*`) + сквозной контрактный тест через `AiAgentService::executeTool` + **CI Gate #1** | — |
| `W5-1-04` | `[ ]` | Обновление `AiDomainGuide` (системный промпт + все 6 разделов `get_domain_guide`) под канонические инструменты и суперсилы Волны 4 + тест отсутствия скрытых алиасов в базовом промпте | — |
| `W5-1-05` | `[ ]` | Новый пресет бенчмарков `wave4_industrial` (4 сквозных кейса с детерминированными грейдерами и scripted-транспорт тестами) в `AiEvalEngine` | — |
| `W5-1-06` | `[ ]` | Финальная регрессия (`verify_linux.sh --all`, `0 failed, 0 skipped`, чистый `git diff --check`) и **CI Gate #2** (`EngiCore Windows CI`) | — |

## Журнал выполнения

- **Старт сессии:** создана ветка `goal/w5-aci-unification-and-eval` от `origin/main` (`8d292a3`), заведён бортовой журнал `docs/GOAL_W5_S1_ACI_EVAL.md`.
