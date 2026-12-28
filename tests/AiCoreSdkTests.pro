# =============================================================================
# AiCore SDK Isolation & ABI Contract QTest Suite (AiCoreSdkTests)
# =============================================================================

QT += testlib core gui network sql xml pdf

TARGET = AiCoreSdkTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)

isEmpty(AICORE_NO_UI) {
    QT += widgets
    DEFINES += AICORE_HAS_UI=1
    INCLUDEPATH += $$PWD/../src/ui
}

INCLUDEPATH += $$PWD/../src/core

SOURCES += tst_AiSdkIsolation.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore
isEmpty(AICORE_NO_UI): LIBS += -lAiCoreUi

include(AiTestIsolation.pri)
