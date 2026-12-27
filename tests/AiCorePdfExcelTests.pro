# =============================================================================
# Wave 4 Stream 5 PDF / Excel / Volume QTest Suite (AiCorePdfExcelTests)
# =============================================================================

QT += testlib core gui network sql xml pdf

TARGET = AiCorePdfExcelTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)

INCLUDEPATH += $$PWD/../src/core

SOURCES += tst_AiPdfExcelPro.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore

include(AiTestIsolation.pri)
