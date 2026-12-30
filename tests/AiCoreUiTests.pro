# =============================================================================
# Standalone UI Test Suite for AiCoreUi (CAD03 Qt OSNAP & Viewport Integration)
# =============================================================================

QT += testlib core gui widgets network sql xml pdf

TARGET = AiCoreUiTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)
include(AiTestFixtures.pri)

DEFINES += AICORE_HAS_UI=1

INCLUDEPATH += $$PWD/../src/core $$PWD/../src/ui $$PWD/../app

HEADERS += \
    ../app/AiStandaloneHostBridge.h \
    ../app/AiWorkspaceExplorer.h \
    ../app/AiFirstRunWizard.h \
    ../app/AiStandaloneQualityMonitor.h \
    ../app/AiStandaloneQualityWidget.h \
    ../app/AiStandaloneMainWindow.h

SOURCES += \
    ../app/AiStandaloneHostBridge.cpp \
    ../app/AiWorkspaceExplorer.cpp \
    ../app/AiFirstRunWizard.cpp \
    ../app/AiStandaloneQualityMonitor.cpp \
    ../app/AiStandaloneQualityWidget.cpp \
    ../app/AiStandaloneMainWindow.cpp \
    tst_AiDrawingUi.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore -lAiCoreUi
win32: LIBS += -luser32

include(AiTestIsolation.pri)
