# =============================================================================
# Standalone Core Agent Runtime Test Suite for AiCore (AG04-AG12, Zero Widgets)
# =============================================================================

QT += testlib core gui network sql xml pdf
QT -= widgets

TARGET = AiCoreAgentTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)
include(AiTestFixtures.pri)

INCLUDEPATH += $$PWD/../src/core

SOURCES += tst_AiAgentRuntime.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore

include(AiTestIsolation.pri)
