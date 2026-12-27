# =============================================================================
# Standalone Core Security Test Suite for AiCore (SEC01-SEC11)
# =============================================================================

QT += testlib core gui network sql xml pdf
QT -= widgets

TARGET = AiCoreSecurityTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)
include(AiTestFixtures.pri)

INCLUDEPATH += $$PWD/../src/core

SOURCES += tst_AiSecurity.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore

include(AiTestIsolation.pri)
