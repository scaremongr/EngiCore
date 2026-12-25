# =============================================================================
# AiCore Standalone Umbrella Project (qmake)
# Builds AiCore (headless core), AiCoreUi (QtWidgets UI), AiEngineer (desktop app),
# and standalone tests with ZERO dependency on VProject or any external database.
# =============================================================================

TEMPLATE = subdirs

SUBDIRS += core cli ui app tests wave3_tests llm_transport_tests

core.file        = src/core/AiCore.pro
cli.file         = cli/AiCoreCheck.pro
ui.file          = src/ui/AiCoreUi.pro
app.file         = app/AiEngineer.pro
tests.file       = tests/AiCoreTests.pro
wave3_tests.file = tests/AiCoreWave3Tests.pro
llm_transport_tests.file = tests/AiCoreLlmTransportTests.pro

cli.depends         = core
ui.depends          = core
app.depends         = core ui
tests.depends       = core ui cli
wave3_tests.depends = core ui cli
llm_transport_tests.depends = core
