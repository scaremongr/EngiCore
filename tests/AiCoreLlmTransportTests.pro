# =============================================================================
# Standalone LLM Transport Contract Test Suite for AiCore (S4-01..S4-06, Zero Widgets)
# =============================================================================

QT += testlib core gui network sql xml pdf
QT -= widgets

TARGET = AiCoreLlmTransportTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)

INCLUDEPATH += $$PWD/../src/core

SOURCES += tst_AiLlmTransport.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore

include(AiTestIsolation.pri)
