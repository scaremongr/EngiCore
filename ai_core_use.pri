# =============================================================================
# Drop-in qmake consumer helper for external projects using standalone AiCore
# Usage in consumer .pro:
#   include(path/to/ai_core/ai_core_use.pri)
#   # Optional: set AICORE_NO_UI = 1 before include() for headless / CLI apps.
# =============================================================================

INCLUDEPATH += $$PWD/src/core
isEmpty(AICORE_NO_UI): INCLUDEPATH += $$PWD/src/ui

CONFIG(debug, debug|release) {
    LIBS += -L$$PWD/build/lib/debug -lAiCore
    isEmpty(AICORE_NO_UI): LIBS += -lAiCoreUi
} else {
    LIBS += -L$$PWD/build/lib/release -lAiCore
    isEmpty(AICORE_NO_UI): LIBS += -lAiCoreUi
}
