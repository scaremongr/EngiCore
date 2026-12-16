# =============================================================================
# Standalone QTest Suite for AiCore & AiCoreUi (ZERO VProject dependency)
# =============================================================================

QT += testlib core gui widgets network sql xml pdf

TARGET = AiCoreTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)
include(AiTestFixtures.pri)

DEFINES += AICORE_HAS_UI=1

INCLUDEPATH += $$PWD/../src/core $$PWD/../src/ui

SOURCES += tst_AiCore.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore -lAiCoreUi
