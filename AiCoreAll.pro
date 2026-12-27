# =============================================================================
# AiCore Standalone Umbrella Project (qmake)
# Builds AiCore (headless core), AiCoreUi (QtWidgets UI), AiEngineer (desktop app),
# and standalone tests with ZERO dependency on VProject or any external database.
# =============================================================================

TEMPLATE = subdirs

SUBDIRS += core cli ui app tests wave3_tests sdk_tests llm_transport_tests pdf_excel_tests scan_cad_tests wave4_tests v101_tests workbench_tests system_solvers_tests project_graph_tests

core.file        = src/core/AiCore.pro
cli.file         = cli/AiCoreCheck.pro
ui.file          = src/ui/AiCoreUi.pro
app.file         = app/AiEngineer.pro
tests.file       = tests/AiCoreTests.pro
wave3_tests.file = tests/AiCoreWave3Tests.pro
sdk_tests.file   = tests/AiCoreSdkTests.pro
llm_transport_tests.file = tests/AiCoreLlmTransportTests.pro
pdf_excel_tests.file = tests/AiCorePdfExcelTests.pro
scan_cad_tests.file = tests/AiCoreScanCadTests.pro
wave4_tests.file = tests/AiCoreWave4Tests.pro
v101_tests.file = tests/AiCoreV101Tests.pro
workbench_tests.file = tests/AiCoreWorkbenchTests.pro
system_solvers_tests.file = tests/AiCoreSystemSolversTests.pro
project_graph_tests.file = tests/AiCoreProjectGraphTests.pro

cli.depends         = core
ui.depends          = core
app.depends         = core ui
tests.depends       = core ui cli
wave3_tests.depends = core ui cli
sdk_tests.depends   = core ui
llm_transport_tests.depends = core
pdf_excel_tests.depends = core
scan_cad_tests.depends = core
wave4_tests.depends = core ui cli
v101_tests.depends = core ui cli
workbench_tests.depends = core ui
system_solvers_tests.depends = core
project_graph_tests.depends = core ui cli
