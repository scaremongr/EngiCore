# =============================================================================
# Regression tests of the 1.0.1 stabilization (AiCoreV101Tests)
# =============================================================================

QT += testlib core gui widgets network sql xml pdf

TARGET = AiCoreV101Tests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)
include(AiTestFixtures.pri)

DEFINES += AICORE_HAS_UI=1

INCLUDEPATH += $$PWD/../src/core $$PWD/../src/ui

SOURCES += tst_AiStabilization101.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore -lAiCoreUi

include(AiTestIsolation.pri)
