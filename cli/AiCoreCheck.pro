# =============================================================================
# AiCoreCheck - Standalone Headless CLI Verification Tool (ZERO QtWidgets)
# =============================================================================

QT += core network sql xml pdf
QT -= gui widgets

TARGET = AiCoreCheck
TEMPLATE = app
CONFIG += console
CONFIG -= app_bundle

include(../ai_core_common.pri)

INCLUDEPATH += $$PWD/../src/core

SOURCES += main.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore
