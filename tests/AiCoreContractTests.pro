# =============================================================================
# Standalone Shared Fixture & JSON Contract Test Suite for AiCore
# =============================================================================

QT += testlib core gui network sql xml pdf
QT -= widgets

TARGET = AiCoreContractTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)
include(AiTestFixtures.pri)

INCLUDEPATH += $$PWD/../src/core

SOURCES += tst_AiTestFixtures.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore

include(AiTestIsolation.pri)
