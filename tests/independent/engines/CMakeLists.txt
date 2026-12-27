# Independent engine audit: each tst_Audit*.cpp is one QTest binary linked to an already built AiCore.
# Expected values come from hand calculation, published standards or third-party software, never from AiCore itself.
#   cmake -S tests/independent/engines -B <dir> -G Ninja -DAICORE_SRC=<repo> -DAICORE_LIB=<libAiCore.so> [-DAUDIT_ONLY=Calc]
cmake_minimum_required(VERSION 3.21)
project(AiCoreEngineAudit LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(AICORE_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../../.." CACHE PATH "Repository root with src/core")
set(AICORE_LIB "" CACHE FILEPATH "Built AiCore library")
set(AUDIT_ONLY "" CACHE STRING "Build only tst_Audit<name>.cpp")
find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Sql Xml Pdf Widgets Test)
file(GLOB _tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tst_Audit*.cpp")
enable_testing()
foreach(_t IN LISTS _tests)
    get_filename_component(_n "${_t}" NAME_WE)
    if(AUDIT_ONLY AND NOT _n STREQUAL "tst_Audit${AUDIT_ONLY}")
        continue()
    endif()
    # The second file keeps the audit away from the settings of the person who runs it.
    add_executable(${_n} "${_t}" "${AICORE_SRC}/tests/AiTestIsolation.cpp")
    if(WIN32)
        target_link_libraries(${_n} PRIVATE advapi32)
    endif()
    if(MSVC)
        target_compile_options(${_n} PRIVATE /Zc:__cplusplus /utf-8 /bigobj /Od)
    endif()
    target_include_directories(${_n} PRIVATE "${AICORE_SRC}/src/core" "${AICORE_SRC}/src/core/engineering"
        "${AICORE_SRC}/src/core/documents" "${AICORE_SRC}/src/core/twin" "${AICORE_SRC}/src/core/runtime"
        "${AICORE_SRC}/src/core/contracts" "${AICORE_SRC}/src/core/artifacts")
    target_link_libraries(${_n} PRIVATE "${AICORE_LIB}" Qt6::Core Qt6::Gui Qt6::Network Qt6::Sql Qt6::Xml Qt6::Pdf Qt6::Test)
    if(_n STREQUAL "tst_AuditUi") # every window of the desktop program, app/ included
        file(GLOB _app "${AICORE_SRC}/app/Ai*.cpp" "${AICORE_SRC}/app/Ai*.h")
        target_sources(${_n} PRIVATE ${_app})
        target_include_directories(${_n} PRIVATE "${AICORE_SRC}/app" "${AICORE_SRC}/tests")
    endif()
    if(_n MATCHES "tst_Audit(Scenario|Ui)$") # the audits that run the user interface
        string(REPLACE "AiCore." "AiCoreUi." _ui "${AICORE_LIB}")
        target_include_directories(${_n} PRIVATE "${AICORE_SRC}/src/ui")
        target_link_libraries(${_n} PRIVATE "${_ui}" Qt6::Widgets)
    endif()
    add_test(NAME ${_n} COMMAND ${_n} -o -,txt)
endforeach()
