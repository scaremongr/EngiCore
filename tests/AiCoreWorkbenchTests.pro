# =============================================================================
# Workbench UI Test Suite (W4-S6: onboarding, live preview, universal 3D viewer)
# =============================================================================

QT += testlib core gui widgets network sql xml pdf

TARGET = AiCoreWorkbenchTests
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
    tst_AiWorkbenchUi.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore -lAiCoreUi
win32: LIBS += -luser32

include(AiTestIsolation.pri)
