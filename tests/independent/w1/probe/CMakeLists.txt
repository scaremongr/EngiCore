cmake_minimum_required(VERSION 3.22)
project(AiCoreW1IndependentProbe LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT DEFINED TARGET_ROOT OR "${TARGET_ROOT}" STREQUAL "")
    message(FATAL_ERROR "TARGET_ROOT must be specified explicitly.")
endif()
if(NOT DEFINED TARGET_BUILD_DIR OR "${TARGET_BUILD_DIR}" STREQUAL "")
    message(FATAL_ERROR "TARGET_BUILD_DIR must be specified explicitly.")
endif()

set(AICORE_LIB "${TARGET_BUILD_DIR}/lib/Release/AiCore.lib")
if(NOT EXISTS "${AICORE_LIB}")
    message(FATAL_ERROR "AiCore.lib not found at explicit path: ${AICORE_LIB}")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Xml Sql Pdf)

add_executable(w1_probe probe.cpp)
target_compile_options(w1_probe PRIVATE /utf-8 /Zc:__cplusplus)
target_include_directories(w1_probe PRIVATE "${TARGET_ROOT}/src/core")
target_link_libraries(w1_probe PRIVATE "${AICORE_LIB}" Qt6::Core Qt6::Gui Qt6::Network Qt6::Xml Qt6::Sql Qt6::Pdf)
