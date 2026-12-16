# =============================================================================
# AiEngineer — Standalone Desktop Engineering AI Frontend (qmake)
# Completely independent of VProject: links ONLY AiCore + AiCoreUi + Qt6.
# =============================================================================

QT += core gui widgets

TARGET = AiEngineer
TEMPLATE = app
CONFIG -= console

include(../ai_core_common.pri)

INCLUDEPATH += $$PWD/../src/core $$PWD/../src/ui

HEADERS += \
    AiStandaloneHostBridge.h \
    AiWorkspaceExplorer.h \
    AiStandaloneMainWindow.h

SOURCES += \
    AiStandaloneHostBridge.cpp \
    AiWorkspaceExplorer.cpp \
    AiStandaloneMainWindow.cpp \
    main.cpp

LIBS += -lAiCore -lAiCoreUi
