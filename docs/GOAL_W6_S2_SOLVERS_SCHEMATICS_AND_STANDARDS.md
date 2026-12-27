# Wave 6 · Stream 2 — System Solvers, Port Schematics & Org Standards

Branch: `goal/w6-system-solvers-schematics-and-org-standards`

## Card Status

| Card | Scope | Status | Verification |
|------|-------|--------|--------------|
| `W6-2-01` | `AiSystemSolvers` Part 1 (`frame_beam_2d_3d_fea`, `mechanical_tolerance_chain`) + ISO 286-1/2 + `AiCalcRegistry` wiring | DONE | `AiCoreSystemSolversTests`: 12 passed, 0 failed, 0 skipped; CMake/qmake parity OK |
| `W6-2-02` | `AiSystemSolvers` Part 2 (`hydraulic_duct_network_solver`, `electrical_distribution_tree`) | DONE | `AiCoreSystemSolversTests`: 17 passed, 0 failed, 0 skipped; Hardy-Cross + electrical tree + `schematic_graph` verified |
| `W6-2-03` | `PortSchematicEngine` in `AiDwgCore` (`schematic_graph` in `DwgBuilder.cs`, UGO catalog, Manhattan/A* router, self-tests) | DONE | `AiDwgCore` builds cleanly on `net8.0` & `net48` (0 warnings); `--self-test`: 152/152 groups passed (`w6_2_03_port_schematic_engine`: EOM 12-group + P&ID 15-element + pneumatic/custom block, `score>=80`, 0 collisions/overlaps) |
| `W6-2-04` | `DwgTemplateExtractor` (`--extract-template`) + `AiOrgTemplateExtractor` (DWG/DOCX/XLSX → `AiStandardsPackManager` + audit) | DONE | `AiDwgCore` (`net8.0` & `net48`): 153/153 self-tests; `AiCoreSystemSolversTests`: 18/18 passed (DWG+DOCX+XLSX → validated+activated pack → compliant & violating audit) |
| `W6-2-05` | End-to-end integration (Calc → DWG schematic → Org standard audit) + full verification & push | DONE | `AiCoreSystemSolversTests`: 21/21 passed; `AiDwgCore` (`net8.0` & `net48`): 0 warnings, 153/153 `--self-test` groups; all 15 non-UI QTest suites (335/335) + `AiEngineer --local-pilot --smoke-test` passed; CMake/qmake parity OK |

## Notes

- **W6-2-01**:
  - Implemented 2D (3 DOF/node) and 3D (6 DOF/node) Euler-Bernoulli direct stiffness FEA solver with static condensation for end-hinge releases, truss/frame/shaft support, rigid & elastic spring supports, nodal/uniform/trapezoidal/point/thermal loads, global equilibrium residual check ($\sum F = 0, \sum M = 0$), 21-point $N/Q_y/Q_z/M_x/M_y/M_z$ & deflection diagrams, iterative GOST/EN/AISC rolled-profile auto-selection, and direct `cad_diagrams` spec output for `build_dwg`.
  - Implemented linear tolerance chain solver (direct & inverse equal-precision, max-min & probabilistic RSS $3\sigma$) and full ISO 286-1/2 (ГОСТ 25346/25347) tabular fit calculator across `[1, 3150]` mm and `IT01..IT18`, `A..ZC`, `a..zc`.
  - Added `AiCalcStatus::Cancelled` and `AiToolCancellation::isCancelled()` checks.
- **W6-2-02**:
  - Implemented `hydraulic_duct_network_solver` (branched & looped pipe/duct networks, water/glycol/air, Darcy-Weisbach + Altshul + Hardy-Cross loop balancing, governing path & balancing valve $K_v$/orifice $\zeta$, pump/fan operating point).
  - Implemented `electrical_distribution_tree` (hierarchical bottom-up $P/Q/S/I_B/\cos\varphi$ with $k_d/k_s$, top-down cable/breaker sizing, cumulative $\Delta U\%$, IEC 60909 $I_{k3}/I_{k1}$, $I_B \le I_n \le I_z$ coordination, selectivity check, and direct `schematic_graph` output).
- **W6-2-03**:
  - Implemented `PortSchematicEngine` in `dwg_core/Builder/PortSchematicEngine.cs` (`net8.0` & `net48` compatible) wired to `"schematic_graph"` in `DwgBuilder.cs`.
  - Parametric UGO catalog with named ports across Electrical (GOST/IEC), HVAC/VK/P&ID (GOST/ISO 10628), Pneumatic/Hydraulic (ISO 1219), and custom `template_dwg_path` blocks with automatic boundary port detection.
  - Auto-layout (`bus_tree`, `top_down`, `left_right`), Hanan-grid Manhattan A* obstacle-avoiding router, crossing bridge arcs/gaps, junction dots, non-overlapping callouts, and auto equipment schedule.
- **W6-2-04**:
  - Implemented `DwgTemplateExtractor` (`--extract-template` CLI & `"extract_template"` op) and `AiDwgEngine::extractDwgTemplate`.
  - Implemented `AiOrgTemplateExtractor` extracting CAD (`.dwg`/`.dxf`), Word (`.docx` via `AiWordDocumentModel` + OOXML), and Excel (`.xlsx` via `AiExcelWorkbookModel` + OOXML) rules into SHA-256 verified `AiStandardsPackManager` packs (`validatePackDirectory` + `activateInitialSnapshot`) plus `auditAgainstOrgPack`.
- **W6-2-05**:
  - Wired `schematic_graph` and `cad_diagrams` direct pass-through in `AiDwgEngine::buildDwgDrawing` (zero manual JSON editing from `electrical_distribution_tree` and `frame_beam_2d_3d_fea` to DWG + PNG preview).
  - Full Linux verification across all targets (`build_linux`, `net8.0` & Windows `net48` CAD builds): 153/153 CAD self-test groups, 21/21 `AiCoreSystemSolversTests`, all 15 non-UI QTest binaries (335/335, 0 skipped), `AiEngineer --local-pilot --smoke-test` passed. (Two pre-existing UI tests on `origin/main` in untouched `src/ui/` — `AiCoreTests::testUserPerspectiveIteration4RemainingWidgets` and `AiCoreUiTests::testApp04KnowledgeBrowserFts5SearchHistoryAndRollbackUi` — are outside Stream 2 file boundaries.)
