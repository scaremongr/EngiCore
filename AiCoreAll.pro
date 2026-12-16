# =============================================================================
# AiCore Standalone Umbrella Project (qmake)
# Builds AiCore (headless core), AiCoreUi (QtWidgets UI), AiEngineer (desktop app),
# and standalone tests with ZERO dependency on VProject or any external database.
# =============================================================================

TEMPLATE = subdirs

SUBDIRS += core ui app tests

core.file  = src/core/AiCore.pro
ui.file    = src/ui/AiCoreUi.pro
app.file   = app/AiEngineer.pro
tests.file = tests/AiCoreTests.pro

ui.depends    = core
app.depends   = core ui
tests.depends = core ui
