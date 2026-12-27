# =============================================================================
# Wave 5 Stream 2 Raster Scan-to-CAD & 3D Point-Cloud QTest Suite (AiCoreScanCadTests)
# =============================================================================

QT += testlib core gui network sql xml pdf

TARGET = AiCoreScanCadTests
TEMPLATE = app
CONFIG += console testcase
CONFIG -= app_bundle

include(../ai_core_common.pri)

INCLUDEPATH += $$PWD/../src/core

SOURCES += tst_AiScanAndPointCloud.cpp

!isEmpty(AICORE_LIB_DIR) {
    LIBS += -L$$AICORE_LIB_DIR
}
LIBS += -lAiCore

include(AiTestIsolation.pri)
