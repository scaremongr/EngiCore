# =============================================================================
# Standalone corporate DMS host sample built purely via prebuilt AiCore SDK
# Usage:
#   qmake SdkDmsHostSample.pro AICORE_SDK_DIR=<path/to/AiCoreSDK>
#   # Optional: set AICORE_NO_UI=1 for headless builds
# =============================================================================

TEMPLATE = app
TARGET = SdkDmsHostSample
CONFIG += console c++20
CONFIG -= app_bundle

_SDK_DIR = $$AICORE_SDK_DIR
isEmpty(_SDK_DIR): _SDK_DIR = $$(AICORE_SDK_DIR)
isEmpty(_SDK_DIR): error("AICORE_SDK_DIR must point to an unpacked AiCore SDK directory.")

include($$_SDK_DIR/aicore_sdk.pri)

HEADERS += MockDmsHost.h
SOURCES += \
    main.cpp \
    MockDmsHost.cpp

isEmpty(AICORE_NO_UI) {
    DEFINES += AICORE_HAS_UI=1
    SOURCES += dock_header_isolation_check.cpp
}
