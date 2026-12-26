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
| `W5-1-03` | `[~]` | Открытие новых возможностей `Twin` и `OpenBIM IFC4` (двухлинейные стены, проёмы, `mech_assembly_v1`, вальмовые крыши, MEP `IfcFlowSegment`, `Qto_*`) + сквозной контрактный тест через `AiAgentService::executeTool` + **CI Gate #1** | В работе |
| `W5-1-04` | `[ ]` | Обновление `AiDomainGuide` (системный промпт + все 6 разделов `get_domain_guide`) под канонические инструменты и суперсилы Волны 4 + тест отсутствия скрытых алиасов в базовом промпте | — |
| `W5-1-05` | `[ ]` | Новый пресет бенчмарков `wave4_industrial` (4 сквозных кейса с детерминированными грейдерами и scripted-транспорт тестами) в `AiEvalEngine` | — |
| `W5-1-06` | `[ ]` | Финальная регрессия (`verify_linux.sh --all`, `0 failed, 0 skipped`, чистый `git diff --check`) и **CI Gate #2** (`EngiCore Windows CI`) | — |

## Журнал выполнения

- **Старт сессии:** создана ветка `goal/w5-aci-unification-and-eval` от `origin/main` (`8d292a3`), заведён бортовой журнал `docs/GOAL_W5_S1_ACI_EVAL.md`.
- **`W5-1-01` выполнен (`2fa73a4`):** `inspect_pdf_booklet` выведен в каноническую витрину (50 видимых / 42 скрытых, `convert_to_pdf` консолидирован под `publish_dwg_album`) со схемой Redline-Diff (`compare_with_path`, `output_diff_pdf`, `include_diff_images`, `max_diff_images`) и векторного PDF→DXF (`export_dxf_path`, `export_page`, `drawing_scale`, `dxf_layer_mode`, `overwrite_dest`), нормализацией алиасов (`output_path`, `file_path_old`/`file_path_new`, `scale`, `page`); `read_document_content` получил 2D PDF-таблицы и `title_block_fields` (`extract_tables`, `page_range`, `crop_rect`, `rotation_degrees`); `assemble_expertise_booklet`, `assemble_volume_release` и `audit_project_consistency` обновлены параметрами титула/оглавления/сквозной нумерации и 3-сторонней PDF-сверки; `compare_with_path`, `export_dxf_path`, `output_diff_pdf` зарегистрированы в `AiFileBoundaryPolicy`, `AiToolAccessPolicy`, `AiAgentService::isReadOnlyToolCall` и `AiWorkspaceOverlay`. Проверки: `AiCoreWave4Tests` (12/12), `AiCoreWave3Tests` (35/35), `AiCoreAgentTests` (16/16) — 0 failed, 0 skipped.
- **`W5-1-02` выполнен:** `build_cad_3d` получил полную схему `material`, `density_kg_m3`, `mates[]` (с нормализацией алиасов `concentric`→`coaxial`, `parallel`→`align_axes`), нативного `export_step` (`AiStepExchange` ISO-10303-21 STEP AP214), `section_axis`/`section_cut_m`/`section_name`/`title_block_form` (проброшены в `AiCadOfficeEngine::buildCad3d`) и исправленный компактный пример; `inspect_step_iges` получил нативный `convert_to_dxf`, `convert_to_dwg` в enum, и послабление `ExternalProcess` для явного нативного `.step`/`.stp` режима в `AiToolAccessPolicy` + запись в `AiWorkspaceOverlay`; `slice_ifc_to_dwg` пробросил `title_block_mass_text`/`title_block_material`/`title_block_form` (ANSI31 штриховка, осевые `IR_Осевые`, штамп ГОСТ 2.104 Форма 1 / ISO 7200); DWG-инструменты (`audit_dwg`, `build_dwg_drawing`, `modify_dwg_geometry`) получили `auto_zoom_issues`. Проверки: `AiCoreWave4Tests` (12/12), `AiCoreWave3Tests` (35/35), `AiCoreAgentTests` (16/16), `AiCoreEngTests` (33/33) — 0 failed, 0 skipped.
