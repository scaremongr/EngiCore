# =============================================================================
# Wave 6 Stream 2 System Solvers, Port Schematics & Org Standards QTest Suite
# =============================================================================

QT += testlib core gui network sql xml pdf

TARGET = AiCoreSystemSolversTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)

INCLUDEPATH += $$PWD/../src/core

SOURCES += tst_AiSystemSolversAndSchematics.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore

include(AiTestIsolation.pri)
