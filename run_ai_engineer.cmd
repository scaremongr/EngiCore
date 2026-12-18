@echo off
setlocal EnableExtensions EnableDelayedExpansion

rem ===========================================================================
rem AiEngineer (AiCore Standalone) Launcher
rem Auto-detects Qt6, built AiEngineer.exe (Release/Debug), and AiDwgCore.exe.
rem Supports dragging files or folders directly onto this .cmd in Explorer.
rem
rem Optional flags (before file/folder paths):
rem   --release   prefer Release build
rem   --debug     prefer Debug build
rem   --wait      wait for AiEngineer.exe to exit (useful for debugging)
rem ===========================================================================

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"

set "PREFER="
set "WAIT_EXIT=0"
set "APP_ARGS="

:parse_args
if "%~1"=="" goto :args_done
if /i "%~1"=="--release" (
    set "PREFER=release"
    shift
    goto :parse_args
)
if /i "%~1"=="--debug" (
    set "PREFER=debug"
    shift
    goto :parse_args
)
if /i "%~1"=="--wait" (
    set "WAIT_EXIT=1"
    shift
    goto :parse_args
)
if /i "%~1"=="--smoke-test" (
    set "WAIT_EXIT=1"
)
set "APP_ARGS=!APP_ARGS! "%~1""
shift
goto :parse_args
:args_done

rem --- 1. Locate Qt6 bin directory ---
set "QT_BIN_DIR="
if defined QT_BIN if exist "%QT_BIN%\Qt6Core.dll" set "QT_BIN_DIR=%QT_BIN%"
if not defined QT_BIN_DIR if defined qmake_x64_dir if exist "%qmake_x64_dir%\Qt6Core.dll" set "QT_BIN_DIR=%qmake_x64_dir%"
if not defined QT_BIN_DIR if exist "C:\Qt\6.10.1\msvc2022_64\bin\Qt6Core.dll" set "QT_BIN_DIR=C:\Qt\6.10.1\msvc2022_64\bin"
if not defined QT_BIN_DIR (
    for /d %%V in ("C:\Qt\6.*") do (
        for /d %%K in ("%%~fV\msvc*_64") do (
            if exist "%%~fK\bin\Qt6Core.dll" set "QT_BIN_DIR=%%~fK\bin"
        )
    )
)

if not defined QT_BIN_DIR (
    echo [AiEngineer] Qt6 bin directory not found ^(Qt6Core.dll missing^).
    echo Set QT_BIN environment variable, e.g.:
    echo   set QT_BIN=C:\Qt\6.10.1\msvc2022_64\bin
    pause
    exit /b 1
)

for %%P in ("%QT_BIN_DIR%\..") do set "QT_ROOT=%%~fP"
if exist "%QT_ROOT%\plugins" set "QT_PLUGIN_PATH=%QT_ROOT%\plugins"

rem --- 2. Locate built AiEngineer.exe ---
set "EXE_PATH="
if /i "%PREFER%"=="debug" (
    for %%F in (
        "%ROOT%\build\bin\debug\AiEngineer.exe"
        "%ROOT%\build_cmake\bin\Debug\AiEngineer.exe"
    ) do if not defined EXE_PATH if exist "%%~fF" set "EXE_PATH=%%~fF"
) else if /i "%PREFER%"=="release" (
    for %%F in (
        "%ROOT%\build_cmake\bin\Release\AiEngineer.exe"
        "%ROOT%\build\bin\release\AiEngineer.exe"
    ) do if not defined EXE_PATH if exist "%%~fF" set "EXE_PATH=%%~fF"
) else (
    for %%F in (
        "%ROOT%\build_cmake\bin\Release\AiEngineer.exe"
        "%ROOT%\build\bin\release\AiEngineer.exe"
        "%ROOT%\build_cmake\bin\Debug\AiEngineer.exe"
        "%ROOT%\build\bin\debug\AiEngineer.exe"
    ) do if not defined EXE_PATH if exist "%%~fF" set "EXE_PATH=%%~fF"
)

if not defined EXE_PATH (
    echo [AiEngineer] AiEngineer.exe not found. Build ai_core first:
    echo   qmake: qmake AiCoreAll.pro -r -spec win32-msvc ^&^& jom -j 8
    echo   CMake: cmake -S . -B build_cmake -DCMAKE_PREFIX_PATH="%QT_ROOT%" ^&^& cmake --build build_cmake --config Release
    pause
    exit /b 1
)

for %%D in ("%EXE_PATH%") do set "EXE_DIR=%%~dpD"

rem --- 3. Auto-locate AiDwgCore.exe if not already configured ---
if not defined AICORE_DWG_CORE (
    for %%C in (
        "%EXE_DIR%AiDwgCore\AiDwgCore.exe"
        "%ROOT%\dwg_core\bin\Release\net8.0\AiDwgCore.exe"
        "%ROOT%\dwg_core\bin\Release\net48\AiDwgCore.exe"
        "%ROOT%\dwg_core\bin\x64\Release\AiDwgCore.exe"
        "%ROOT%\dwg_core\bin\x64\Debug\AiDwgCore.exe"
        "%ROOT%\dwg_core\bin\Release\AiDwgCore.exe"
        "%ROOT%\dwg_core\bin\Debug\AiDwgCore.exe"
    ) do if not defined AICORE_DWG_CORE if exist "%%~fC" set "AICORE_DWG_CORE=%%~fC"
)

set "PATH=%EXE_DIR%;%QT_BIN_DIR%;%PATH%"

if "%WAIT_EXIT%"=="1" (
    "%EXE_PATH%" %APP_ARGS%
    exit /b !ERRORLEVEL!
) else (
    start "" "%EXE_PATH%" %APP_ARGS%
    exit /b 0
)
