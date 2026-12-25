cmake_minimum_required(VERSION 3.21)

project(SdkDmsHostSample
    VERSION 1.0.0
    DESCRIPTION "Out-of-tree corporate DMS host emulator built exclusively against binary AiCore SDK"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Sql Xml Pdf)
find_package(AiCore CONFIG REQUIRED)

set(SAMPLE_SOURCES
    main.cpp
    MockDmsHost.h
    MockDmsHost.cpp
)

if(TARGET AiCore::Ui)
    find_package(Qt6 REQUIRED COMPONENTS Widgets)
    list(APPEND SAMPLE_SOURCES dock_header_isolation_check.cpp)
endif()

add_executable(SdkDmsHostSample ${SAMPLE_SOURCES})

target_link_libraries(SdkDmsHostSample PRIVATE
    AiCore::Core
    Qt6::Core
    Qt6::Gui
    Qt6::Sql
)

if(TARGET AiCore::Ui)
    target_link_libraries(SdkDmsHostSample PRIVATE AiCore::Ui Qt6::Widgets)
    target_compile_definitions(SdkDmsHostSample PRIVATE AICORE_HAS_UI=1)
endif()

if(MSVC)
    target_compile_options(SdkDmsHostSample PRIVATE /Zc:__cplusplus /utf-8)
endif()
