# =============================================================================
# AiEngineer — Standalone Desktop Engineering AI Frontend (qmake)
# Completely independent of VProject: links ONLY AiCore + AiCoreUi + Qt6.
# =============================================================================

QT += core gui widgets network pdf

TARGET = AiEngineer
TEMPLATE = app
CONFIG -= console

include(../ai_core_common.pri)

INCLUDEPATH += $$PWD/../src/core $$PWD/../src/ui

HEADERS += \
    AiStandaloneHostBridge.h \
    AiWorkspaceExplorer.h \
    AiFirstRunWizard.h \
    AiStandaloneQualityMonitor.h \
    AiStandaloneQualityWidget.h \
    AiStandaloneMainWindow.h

SOURCES += \
    AiStandaloneHostBridge.cpp \
    AiWorkspaceExplorer.cpp \
    AiFirstRunWizard.cpp \
    AiStandaloneQualityMonitor.cpp \
    AiStandaloneQualityWidget.cpp \
    AiStandaloneMainWindow.cpp \
    main.cpp

LIBS += -lAiCore -lAiCoreUi

msvc {
    LIBS += -ldelayimp -ladvapi32 -luser32
    CONFIG(debug, debug|release) {
        QMAKE_LFLAGS += /DELAYLOAD:Qt6Pdfd.dll
    } else {
        QMAKE_LFLAGS += /DELAYLOAD:Qt6Pdf.dll
    }
}
