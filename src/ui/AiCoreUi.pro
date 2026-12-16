# =============================================================================
# AiCoreUi Widget Library (Standalone qmake Project)
# =============================================================================

TARGET = AiCoreUi
TEMPLATE = lib

include(../../ai_core_common.pri)
include(AiCoreUi.pri)

LIBS += -lAiCore
