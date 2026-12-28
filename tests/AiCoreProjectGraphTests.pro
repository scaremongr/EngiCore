# =============================================================================
# Wave 6 Stream 1 QTest Suite: Project Semantic Graph, Incremental CI & ACI
# =============================================================================

QT += testlib core gui widgets network sql xml pdf

TARGET = AiCoreProjectGraphTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)
include(AiTestFixtures.pri)

DEFINES += AICORE_HAS_UI=1

INCLUDEPATH += $$PWD/../src/core $$PWD/../src/ui

SOURCES += tst_AiProjectGraphAndCi.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore -lAiCoreUi

include(AiTestIsolation.pri)
