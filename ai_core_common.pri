# =============================================================================
# AiCore Standalone Common Build Configuration (qmake)
# Completely independent of any host application.
# =============================================================================

CONFIG += c++20
CONFIG += skip_target_version_ext

msvc {
    isEmpty(QMAKE_CXXFLAGS_CXX2A): QMAKE_CXXFLAGS += /std:c++20
    QMAKE_CXXFLAGS += /Zc:__cplusplus
    QMAKE_CXXFLAGS += /MP
    CONFIG += force_debug_info
}

AICORE_ROOT = $$PWD

CONFIG(debug, debug|release) {
    AICORE_BUILD_CFG = debug
} else {
    AICORE_BUILD_CFG = release
}

AICORE_OUT_LIB = $$AICORE_ROOT/build/lib/$$AICORE_BUILD_CFG
AICORE_OUT_BIN = $$AICORE_ROOT/build/bin/$$AICORE_BUILD_CFG

LIBPATH += $$AICORE_OUT_LIB

equals(TEMPLATE, app) {
    DESTDIR = $$AICORE_OUT_BIN
} else:equals(TEMPLATE, lib) {
    DESTDIR = $$AICORE_OUT_LIB
    !contains(CONFIG, staticlib): DLLDESTDIR = $$AICORE_OUT_BIN
}
