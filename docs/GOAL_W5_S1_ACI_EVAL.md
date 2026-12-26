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
| `W5-1-01` | `[x]` | Открытие `AiPdfVisualDiffEngine` (Redline-Diff), `AiPdfVectorExtractor` (PDF → DXF), 2D PDF-таблиц, титула/содержания/нумерации тома и PDF-сверки в канонической витрине и `AiFileBoundaryPolicy` / `AiToolAccessPolicy` / `AiWorkspaceOverlay` | `AiCoreWave4Tests` 12/12, `AiCoreWave3Tests` 35/35, `AiCoreAgentTests` 16/16 |
| `W5-1-02` | `[x]` | Открытие нативного `STEP AP214` (`AiStepExchange`), `mates[]`, `AiMaterialCatalog`, разрезов ЕСКД/ISO, `auto_zoom_issues` в `build_cad_3d`, `inspect_step_iges`, `slice_ifc_to_dwg` и DWG-инструментах | `AiCoreWave4Tests` 12/12, `AiCoreWave3Tests` 35/35, `AiCoreAgentTests` 16/16, `AiCoreEngTests` 33/33 |
| `W5-1-03` | `[x]` | Открытие новых возможностей `Twin` и `OpenBIM IFC4` (двухлинейные стены, проёмы, `mech_assembly_v1`, вальмовые крыши, MEP `IfcFlowSegment`, `Qto_*`) + сквозной контрактный тест через `AiAgentService::executeTool` + **CI Gate #1** | `d6128a9`; `verify_linux.sh --all` 15/15 PASS; **`EngiCore Windows CI` run `51955705634` GREEN (4/4 jobs)** |
| `W5-1-04` | `[x]` | Обновление `AiDomainGuide` (системный промпт + все 6 разделов `get_domain_guide`) под канонические инструменты и суперсилы Волны 4 + тест отсутствия скрытых алиасов в базовом промпте | `5fa4553`; `AiCoreWave4Tests` 14/14, `AiCoreWave3Tests` 35/35, `AiCoreIntlTests` 14/14, `AiCoreAgentTests` 16/16 |
| `W5-1-05` | `[x]` | Новый пресет бенчмарков `wave4_industrial` (4 сквозных кейса с детерминированными грейдерами и scripted-транспорт тестами) в `AiEvalEngine` | `444e618`; `AiCoreWave4Tests` 15/15, `AiCoreWave3Tests` 35/35, `AiCoreAgentTests` 16/16 |
| `W5-1-06` | `[x]` | Финальная регрессия (`verify_linux.sh --all`, `0 failed, 0 skipped`, чистый `git diff --check`) и **CI Gate #2** (`EngiCore Windows CI`) | `verify_linux.sh --all` 15/15 PASS (0 failed, 0 skipped); запуск CI Gate #2 |

## Журнал выполнения

- **Старт сессии:** создана ветка `goal/w5-aci-unification-and-eval` от `origin/main` (`8d292a3`), заведён бортовой журнал `docs/GOAL_W5_S1_ACI_EVAL.md`.
- **`W5-1-01` выполнен (`2fa73a4`):** `inspect_pdf_booklet` выведен в каноническую витрину (49 видимых в RU_GOST / 45 в UNIVERSAL, экономия 40.8%) со схемой Redline-Diff и векторного PDF→DXF, 2D PDF-таблицы в `read_document_content`, титул/оглавление/сквозная нумерация в `assemble_expertise_booklet` / `assemble_volume_release`, 3-сторонняя PDF-сверка в `audit_project_consistency`, регистрация путей в `AiFileBoundaryPolicy`, `AiToolAccessPolicy`, `AiAgentService::isReadOnlyToolCall` и `AiWorkspaceOverlay`.
- **`W5-1-02` выполнен (`d9f23a0`):** нативный `STEP AP214`, `mates[]` (+ алиасы `concentric`/`parallel`), `AiMaterialCatalog`, `section_*` и `title_block_*` в `build_cad_3d` и `slice_ifc_to_dwg`, нативный `convert_to_dxf` и ослабление `ExternalProcess` для явного нативного `.step`/`.stp` в `inspect_step_iges`, `auto_zoom_issues` в DWG-инструментах.
- **`W5-1-03` выполнен (`d6128a9`):** `extract_twin_from_dwg` получил `domain` (`aec_building_v1` | `mech_assembly_v1`), `stage`, `datum_dedupe_mm`; `build_ifc_from_twin` — `author`, `organization` и описание вальмовых крыш / MEP `IfcFlowSegment` / `Qto_*`; `save_project_twin` и `buildProjectTwinSchemaJson` обновлены под `hip` крыши, MEP flow-схему и `mech_assembly_v1`; `overrides_path` добавлен в `AiFileBoundaryPolicy` и `AiWorkspaceOverlay`; в `tests/tst_AiWave4Product.cpp` добавлен сквозной контрактный тест `testW501To03Wave4EnginesExecuteToolAutonomousPlanStagingAndBoundary`. **CI Gate #1 пройден на 100%:** `verify_linux.sh --all` 15/15 PASS + `EngiCore Windows CI` run `51955705634` (4/4 jobs GREEN: Hygiene & C# CAD, Linux .NET 8 CAD, Linux C++/Qt6, Full Windows C++/Qt 6.10 + SDK).
- **`W5-1-04` выполнен (`5fa4553`):** базовый системный промпт `AiDomainGuide` (compact/full, RU/EN, vision/text-only, все 4 профиля стандартов) полностью очищен от скрытых алиасов из `kHiddenAliasOf` (0 упоминаний), все 6 кукбуков (`office_docs`, `twin_3d`, `dwg_edit`, `cad_script`, `engineering_calcs`, `mcp_workspace` RU/EN) обновлены компактными рецептами Волны 4 (PDF→DXF, Redline-Diff, 1-вызовная сборка 3D с `mates[]`/`Steel_45`/`STEP AP214`/разрезом ЕСКД `ANSI31`, `delegate_engineering_task`). Добавлен автоматический тест `testW504DomainGuideZeroHiddenAliasesAndWave4Cookbooks`. Проверки: `AiCoreWave4Tests` 14/14, `AiCoreWave3Tests` 35/35, `AiCoreIntlTests` 14/14, `AiCoreAgentTests` 16/16 (0 failed, 0 skipped).
- **`W5-1-05` выполнен (`444e618`):** в `AiEvalEngine` добавлен пресет `wave4_industrial` с 4 сквозными промышленными кейсами (`w4_pdf_drawing_to_cad_and_reconcile`, `w4_pdf_revision_redline_audit`, `w4_mech_3d_step_mates_and_eskd_section`, `w4_brownfield_dwg_to_twin_and_ifc_mep`), захватом Wave-4 артефактов (`.step`, `.ifc`, `.dxf`, `diff_pdf_path`, `twin_path`, `vector_export.dxf_path`, `generated_files[]`) и детерминированными грейдерами через `AiStepExchange::inspectStepFile`, `AiDwgEngine::inspectDwg`, `AiPdfDocumentReader::readPdf`, `AiIfcModelIndex::loadFromFile` и `AiBimEngine::detectIfcClashes`. Также исправлены точные имена параметров в кукбуках `AiDomainGuide.cpp` (`dxf_layer_mode="color"`, `audit_project_consistency(files=[...])`, `build_cad_3d` `mates[].target/part/target_face/part_face`, `section_axis:"y"`, `title_block_form:1`). В `tests/tst_AiWave4Product.cpp` добавлен тест `testW505Wave4IndustrialEvalPresetScriptedReplayAndGraders`. Проверки: `AiCoreWave4Tests` 15/15, `AiCoreWave3Tests` 35/35, `AiCoreAgentTests` 16/16 (0 failed, 0 skipped).
- **`W5-1-06` выполнен:** финальный прогон `bash ./tools/verify_linux.sh --all` — **15/15 CTest + SdkDmsHostSample + AiEngineer smoke (0 failed, 0 skipped)**; `git diff --check` чист, границы владения файлами строго соблюдены (0 запрещённых файлов затронуто). Ветка отправлена в `origin` для **CI Gate #2** (`EngiCore Windows CI`).
