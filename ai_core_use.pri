# =============================================================================
# Drop-in qmake consumer helper for external projects using standalone AiCore
# Usage in consumer .pro:
#   include(path/to/ai_core/ai_core_use.pri)
#   # Optional: set AICORE_NO_UI = 1 before include() for headless / CLI apps.
#   # Optional: set AICORE_SDK_DIR (qmake var or env) to consume a prebuilt SDK.
# =============================================================================

_AICORE_USE_SDK_DIR = $$AICORE_SDK_DIR
isEmpty(_AICORE_USE_SDK_DIR): _AICORE_USE_SDK_DIR = $$(AICORE_SDK_DIR)

!isEmpty(_AICORE_USE_SDK_DIR):exists($$_AICORE_USE_SDK_DIR/aicore_sdk.pri) {
    include($$_AICORE_USE_SDK_DIR/aicore_sdk.pri)
} else {
    INCLUDEPATH += $$PWD/src/core
    isEmpty(AICORE_NO_UI): INCLUDEPATH += $$PWD/src/ui

    CONFIG(debug, debug|release) {
        LIBS += -L$$PWD/build/lib/debug -lAiCore
        isEmpty(AICORE_NO_UI): LIBS += -lAiCoreUi
    } else {
        LIBS += -L$$PWD/build/lib/release -lAiCore
        isEmpty(AICORE_NO_UI): LIBS += -lAiCoreUi
    }
}
